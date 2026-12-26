// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/hud.ts @ v1.7.7
/** The Hud: its overlays' plumbing, the loading screen, and the display while driving. */
#include "sim/semiauto.h"
#include "ui/hud.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "core/js.h"
#include "game/netstats.h"
#include "i18n/unicode.h"
#include "i18n/violations.h"
#include "input/input.h"
#include "platform/glhost.h"
#include "platform/plat.h"
#include "ui/learn.h"
#include "sim/signals.h"
#include "ui/healthpanel.h"
#include "ui/hud_parts.h"
#include "ui/minimap.h"

namespace fs {

using dom::El;
using dom::el;

static const std::unordered_map<std::string, std::string> ICON = {
    {"yield", "<svg viewBox=\"0 0 100 90\"><path d=\"M3 3h94L50 87z\" fill=\"#d0141e\"/><path d=\"M20 13h60L50 67z\" fill=\"#fff\"/></svg>"},
    {"stop",
     "<svg viewBox=\"0 0 100 100\"><path d=\"M30 2h40l28 28v40L70 98H30L2 70V30z\" fill=\"#d0141e\" stroke=\"#fff\" stroke-width=\"4\"/><text x=\"50\" y=\"62\" text-anchor=\"middle\" font-size=\"30\" font-weight=\"800\" fill=\"#fff\" "
     "font-family=\"sans-serif\">STOP</text></svg>"},
    {"priority", "<svg viewBox=\"0 0 100 100\"><path d=\"M50 3l47 47-47 47L3 50z\" fill=\"#fff\" stroke=\"#222\" stroke-width=\"2\"/><path d=\"M50 20l30 30-30 30-30-30z\" fill=\"#f6c817\"/></svg>"},
    {"rbl", "<svg viewBox=\"0 0 100 90\"><path d=\"M50 3l47 84H3z\" fill=\"#d0141e\"/><path d=\"M50 22l31 55H19z\" fill=\"#fff\"/><path d=\"M38 70l24-26M62 70L38 44\" stroke=\"#111\" stroke-width=\"7\"/></svg>"},
    {"minor", "<svg viewBox=\"0 0 100 90\"><path d=\"M3 3h94L50 87z\" fill=\"#888\"/><path d=\"M20 13h60L50 67z\" fill=\"#fff\"/></svg>"},
    {"roundabout",
     "<svg viewBox=\"0 0 100 100\"><circle cx=\"50\" cy=\"50\" r=\"47\" fill=\"#1b5fa8\" stroke=\"#fff\" stroke-width=\"3\"/><path d=\"M50 22a28 28 0 1 1-26 18\" fill=\"none\" stroke=\"#fff\" stroke-width=\"9\"/><path d=\"M14 36l12 12 "
     "8-18z\" fill=\"#fff\"/></svg>"},
};

/** `ICON[key] ?? ''` */
static std::string iconOf(const std::string& key) {
  const auto it = ICON.find(key);
  return it == ICON.end() ? std::string() : it->second;
}

/** 3.0.0: true when `s` is a valid #rrggbb or #rgb canvas colour. */
static bool hudPaintValid(const std::string& s) {
  if (s.size() != 7 && s.size() != 4) return false;
  if (s[0] != '#') return false;
  for (size_t i = 1; i < s.size(); i++) {
    const char ch = s[i];
    const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    if (!hex) return false;
  }
  return true;
}

/** 3.0.0: paint colour or a vivid fallback picked by index (for legacy snapshots without paint). */
static std::string hudPaintColor(const std::string& paint, size_t idx) {
  if (hudPaintValid(paint)) return paint;
  static const char* const FALLBACK[] = {"#38b6ff", "#ff5a36", "#4cd964", "#ffb020", "#b06cff", "#ff4fa8"};
  return FALLBACK[idx % (sizeof(FALLBACK) / sizeof(FALLBACK[0]))];
}

/** 3.0.0: truncate a nickname to `maxChars` UTF-8 code points (adds ".." when clipped). */
static std::string hudClipName(const std::string& name, size_t maxChars) {
  size_t chars = 0, i = 0;
  while (i < name.size()) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    const size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (chars >= maxChars) return name.substr(0, i) + "..";
    i += std::min(len, name.size() - i);
    chars++;
  }
  return name;
}

/** 3.0.0: "350 m" / "1.2 km" for off-radar minimap pointers. */
static std::string hudDistText(double metres) {
  if (!std::isfinite(metres) || metres < 0) return "";
  if (metres < 1000.0) return std::to_string(std::max(1L, std::lround(metres))) + " m";
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.1f km", metres / 1000.0);
  return buf;
}

namespace hudParts {

El html(const char* tag, const std::string& cls, const std::string& markup) {
  El e = el(tag, cls);
  if (!markup.empty()) e.innerHTML(markup);
  return e;
}

El title(std::string_view lang) { return html("h1", "", gameNameHtml(lang)); }

TrParams params(const ViolationData& data) {
  TrParams p;
  for (const auto& [name, value] : data) {
    if (const double* number = std::get_if<double>(&value)) p.add(TrParam(name, *number));
    else p.add(TrParam(name, std::get<std::string>(value)));
  }
  return p;
}

std::vector<std::string> words(const std::string& text) {
  // (`text.split(/\s+/).filter(Boolean)`: at the blanks of every script)
  std::vector<std::string> out;
  const std::u16string wide = i18n::toUtf16(text);
  std::u16string part;
  auto flush = [&] {
    if (!part.empty()) out.push_back(i18n::fromUtf16(part));
    part.clear();
  };
  for (const char16_t c : wide) {
    const bool space = c == u' ' || (c >= 0x09 && c <= 0x0d) || c == 0x00a0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
    if (space) flush();
    else part += c;
  }
  flush();
  return out;
}

}  // namespace hudParts

using hudParts::html;

Hud::Hud(const El& root, Settings& settings, World& world)
    : root(root),
      settings(settings),
      world(world),
      // (everything buildHud makes is declared before `hud`: it is there when this runs)
      hud(buildHud()),
      layout(hud, [this](const std::string& k) { return t(k); }, [this](const std::string& text) { message(text); }) {
  this->root.append(hud);
  setHudVisible(false);
  syncViewButtons();
  // 2.1.3: the card of a sign's meaning, among the HUD's parts (it keeps clear of them)
  signCard = std::make_unique<SignInfoCard>(hud, [](const std::string& code) { return signPicture(code, plat::locationBase() + "signs/", 56); });
}

// --- v223/b (issue #6 item 2): the score – how long the drive has taken, and its replay ---
std::string Hud::driveTimeText(double secs) {
  const long total = static_cast<long>(std::floor(std::max(0.0, secs)));
  const long h = total / 3600, m = total / 60 % 60, sec = total % 60;
  const auto two = [](long v) { return (v < 10 ? "0" : "") + std::to_string(v); };
  return h > 0 ? std::to_string(h) + ":" + two(m) + ":" + two(sec) : std::to_string(m) + ":" + two(sec);
}

std::string Hud::scoreTip(double driveSecs, bool replay) const {
  std::string out = driveSecs >= 0 ? t("score.time", {{"time", driveTimeText(driveSecs)}}) : "";
  // (with a finger the line shows after a first tap: the second plays the replay)
  if (replay) out += (out.empty() ? "" : "\n") + ("⏪ " + t(mode == "touch" ? "score.replayTap" : "score.replay"));
  return out;
}

void Hud::scoreTapped(const dom::El& box, const std::function<void()>& go) {
  // (no pointer that hovers – a finger: the first tap shows what the hover would; the second plays the replay)
  if (mode == "touch" && !box.hasClass("open")) {
    box.addClass("open");
    return;
  }
  box.removeClass("open");
  if (go) {
    // (a copy: it may end what holds it)
    const std::function<void()> fn = go;
    fn();
  }
}
// --- end v223/b ---

void Hud::showSignInfo(const SignInfoText& info, std::function<void()> onMap) {
  // (v223/b, issue #6 item 8: `onMap` – the card leads to the big map, where the sign stands)
  if (signCard) signCard->show(info, t("realityClose"), plat::nowMs(), std::move(onMap), t("signInfo.onMap"));
}

Hud::~Hud() = default;

std::string Hud::t(std::string_view key, const TrParams& p) const { return tr(key, lang(), p); }

Hud::T Hud::tFn() const {
  return [this](const std::string& key, const TrParams& vars) { return t(key, vars); };
}

void Hud::gearbox(std::optional<Transmission> v) {
  _gearbox = std::move(v);
  // (a clutch pedal where there is a manual gearbox to use it on)
  // (none in the tram)
  if (clutchPedal) clutchPedal.hidden(railNow || (_gearbox ? *_gearbox : settings.transmission) != "manual");
}

void Hud::showRail() {
  // (the port's: 1.7.7 shows the car's lamps, gears and buttons in the tram too – issue #1, items 2, 7, 8)
  lampBelt.hidden(railNow);
  if (hlampsBox) hlampsBox.hidden(railNow || !last || !last->health);
  dashRpmBox.hidden(railNow);
  for (const El& b : notForRail) b.hidden(railNow);
  for (const El& b : onlyForRail) b.hidden(!railNow);
  if (dashG) {
    dashG.toggleClass("rail-rev-tap", railNow);
    dashG.title(railNow ? t("tbTramReverse") : "");
  }
  if (starterBtn && engineOffBtn && railNow) {
    starterBtn.hidden(true);
    engineOffBtn.hidden(true);
  }
  gearbox(_gearbox);
}

/** The full-screen button beside the ⋯ button: per the setting and the browser's Fullscreen API (issue #4 item 3). */
void Hud::refreshFsButton() {
  if (!fsBtn) return;
  fsBtn.hidden(!settings.fullscreenButton || !dom::root().flag("requestFullscreen"));
}

/**
 * Font size at which a word ("walk", "none" – in any language and script)
 * fits into the speed-limit roundel: it may wrap at spaces, the widest word
 * must fit the width and the lines the height.
 */
double Hud::fitRoundel(const std::string& text) {
  const double WIDTH = 43;
  const double HEIGHT = 38;
  if (!ruler) {
    // (`document.createElement('canvas')`: a canvas as the page makes it)
    rulerCanvas = Canvas(300, 150);
    ruler = rulerCanvas.getContext2D();
  }
  const Ctx2D& c = ruler;
  if (!c) return 11;
  std::string family = roundel.computedStyle("font-family");
  if (family.empty()) family = "sans-serif";
  const std::vector<std::string> words = hudParts::words(text);
  for (int px = 13; px > 7; px--) {
    c.font("800 " + std::to_string(px) + "px " + family);
    const double space = c.measureText(" ").width;
    int lines = 1;
    double line = 0;
    double widest = 0;
    for (const std::string& w : words) {
      const double width = c.measureText(w).width;
      widest = std::max(widest, width);
      if (line > 0 && line + space + width > WIDTH) {
        lines++;
        line = width;
      } else line += (line > 0 ? space : 0) + width;
    }
    if (widest <= WIDTH && lines * px * 1.1 <= HEIGHT) return px;
  }
  return 7;
}

// ---------------------------------------------------------------- overlays
void Hud::setRunways(std::vector<RunwayChoice> list) {
  runways = std::move(list);
  const VehicleDef* def = VEHICLES.find(settings.vehicle);
  // (a copy: drawing the menu again puts another `menuRedraw` in its place)
  const std::function<void()> redraw = menuRedraw;
  if (redraw && def && def->kind == "plane") redraw();
}

void Hud::setTramStops(std::vector<TramStopChoice> list) {
  tramStops = std::move(list);
  const VehicleDef* def = VEHICLES.find(settings.vehicle);
  const std::function<void()> redraw = menuRedraw;
  if (redraw && def && def->kind == "tram") redraw();
}

void Hud::showPanel(const El& node) { setOverlay(node); }

void Hud::syncViewButtons() {
  const bool hasOverlay = (static_cast<bool>(overlay) && overlay.isConnected()) || (hud && hud.style("display") == "none");
  root.toggleClass("has-overlay", hasOverlay);
  root.toggleClass("touch-ui", mode == "touch");
  if (view) {
    const bool hudOff = root.hasClass("hud-off");
    view->node.hidden(hasOverlay || (mode == "touch" && !hudOff));
  }
}

void Hud::setOverlay(const El& node) {
  menuRedraw = nullptr;
  overlay.remove();
  overlay = node;
  if (node) root.append(node);
  syncViewButtons();
}

void Hud::showLoading(const std::string& text) {
  loadShown = 0;
  loadingRun++;
  loadStartMs = plat::nowMs();
  loadLastBytes = downloaded();
  loadLastSampleMs = loadStartMs;
  loadingGpu = plat::gl::rendererName();
  loadingFps = 0.0;
  loadingActiveReq = 0;
  loadingCacheRatio = 0.0;
  loadingStageExplicit = false;
  loadingExplicitSubsystems.clear();
  netTelemetryReset();
  netTelemetrySample(loadLastBytes, loadStartMs, 0);
  loadingState.begin(loadingRun, loadStartMs, text.empty() ? std::string("Loading…") : text);
  El overlayNode;
  loadingDom = loading::buildLoadingDom(settings.devMap, text, &overlayNode);
  setOverlay(overlayNode);
  loadingBar = LoadingBar{loadingDom.bar, loadingDom.pct};
  refreshLoadingDom();
}

void Hud::refreshLoadingDom() {
  if (!loadingDom.overlay || !loadingDom.overlay.isConnected()) return;
  loadingState.tick(plat::nowMs());
  loadingState.setRuntimeTelemetry(loadingGpu, loadingFps, loading::readProcessMemoryMb());
  loading::applyLoadingSnapshot(loadingDom, loadingState.snapshot());
}

void Hud::setLoadingProgress(double share) {
  if (!loadingDom.overlay || !loadingDom.overlay.isConnected()) return;
  const double now = plat::nowMs();
  // (the share is put together from the roads and the tiles, which come at their own pace: it is shown only ever growing)
  loadShown = std::max(loadShown, std::max(0.0, std::min(1.0, share)));
  loadingState.setRawShare(share, now);

  const double bytes = downloaded();
  netTelemetrySample(bytes, now, loadingActiveReq);
  const NetTelemetry nt = netTelemetrySnapshot();
  const double shownBytes = std::max(bytes, nt.bytes);
  const double cache = loadingCacheRatio > 0.0 ? loadingCacheRatio : nt.cacheRatio;
  loadingState.setNet(shownBytes, nt.speedMbPerSec, loadingActiveReq > 0 ? loadingActiveReq : nt.activeRequests, cache);

  // Derive fallback subsystem chips from overall monotonic share ONLY for chips not explicitly
  // updated with real counters by the caller via setLoadingSubsystem().
  const double p = loadShown;
  auto clamp01 = [](double v) { return std::max(0.0, std::min(1.0, v)); };
  const double engineShare = p > 0.0 ? 1.0 : 0.0;
  const double terrainShare = clamp01(p / 0.68);
  const double roadsShare = clamp01((p - 0.12) / 0.72);
  const double lmShare = clamp01((p - 0.28) / 0.66);
  const double vehShare = clamp01((p - 0.45) / 0.55);
  const double transitShare = clamp01((p - 0.62) / 0.38);
  auto setIfImplicit = [&](const char* key, double sh, const std::string& det) {
    if (!loadingExplicitSubsystems.count(key)) loadingState.setSubsystem(key, sh, det);
  };
  setIfImplicit("engine", engineShare, engineShare >= 1.0 ? "Runtime ready" : "Booting engine");
  setIfImplicit("terrain", terrainShare,
                terrainShare >= 1.0 ? "FSB tiles 20/20" : ("FSB tiles " + std::to_string(static_cast<int>(std::lround(terrainShare * 20.0))) + "/20"));
  setIfImplicit("roads", roadsShare, roadsShare >= 1.0 ? "Road graph & signs ready" : "Streaming lanes & signs");
  setIfImplicit("landmarks", lmShare,
                lmShare >= 1.0 ? "Landmarks 16/16" : ("Landmarks " + std::to_string(static_cast<int>(std::lround(lmShare * 16.0))) + "/16"));
  setIfImplicit("vehicles", vehShare,
                vehShare >= 1.0 ? "Models 3/3" : ("Models " + std::to_string(static_cast<int>(std::lround(vehShare * 3.0))) + "/3"));
  setIfImplicit("transit", transitShare, transitShare >= 1.0 ? "Live transit ready" : "Connecting live transit");

  if (!loadingStageExplicit) {
    if (p >= 1.0) loadingState.setCurrentStage("Ready — entering the city", now);
    else if (p >= 0.70) loadingState.setCurrentStage("Loading 1:1 landmarks & 3D vehicles…", now);
    else if (p >= 0.35) loadingState.setCurrentStage("Streaming road graph & FSB terrain tiles…", now);
  }
  loadingState.setTimingStage(p < 0.35 ? loading::StageId::Terrain : (p < 0.70 ? loading::StageId::Roads : loading::StageId::Landmarks));
  refreshLoadingDom();
}

void Hud::setLoadingSubsystem(const std::string& key, double share, const std::string& detail) {
  if (!loadingDom.overlay || !loadingDom.overlay.isConnected()) return;
  loadingExplicitSubsystems.insert(key);
  loadingState.setSubsystem(key, share, detail, plat::nowMs());
  refreshLoadingDom();
}

void Hud::setLoadingStage(const std::string& stage) {
  if (!loadingDom.overlay || !loadingDom.overlay.isConnected()) return;
  loadingStageExplicit = true;
  loadingState.setCurrentStage(stage, plat::nowMs());
  refreshLoadingDom();
}

void Hud::setLoadingTelemetry(const std::string& gpu, double fps, int activeRequests, double cacheRatio) {
  if (!gpu.empty()) loadingGpu = gpu;
  if (fps > 0.0) loadingFps = fps;
  if (activeRequests >= 0) loadingActiveReq = activeRequests;
  if (cacheRatio >= 0.0) loadingCacheRatio = std::max(0.0, std::min(1.0, cacheRatio));
  refreshLoadingDom();
}

void Hud::setLoadingDiagnostics(const std::string& diag) {
  if (!loadingDom.overlay || !loadingDom.overlay.isConnected()) return;
  loadingState.setDiagnostics(diag);
  refreshLoadingDom();
}

std::string Hud::loadingReport() const {
  return loading::formatLoadingDebugReport(loadingState.snapshot());
}

void Hud::openLoadingDrawer() {
  if (!loadingDom.overlay || !loadingDom.overlay.isConnected() || !loadingDom.drawer) return;
  loadingDom.drawer.hidden(false);
  if (loadingDom.drawerOpen) *loadingDom.drawerOpen = true;
  loadingDom.overlay.addClass("debug-open");
  loadingDom.drawer.addClass("open");
  if (loadingDom.toggleBtn) {
    loadingDom.toggleBtn.addClass("on");
    loadingDom.toggleBtn.setAttribute("aria-expanded", "true");
    loadingDom.toggleBtn.textContent("Telemetry / Details ▾");
  }
  refreshLoadingDom();
}

void Hud::loadingStuck(const std::string& text, const std::vector<std::pair<std::string, std::function<void()>>>& actions) {
  if (loadingDom.overlay && loadingDom.overlay.isConnected()) {
    loading::setLoadingStuckDom(loadingDom, text, actions);
    return;
  }
  if (!loadingBar || !loadingBar->bar.isConnected()) return;
  const El panel = loadingBar->bar.parentElement();
  if (El old = panel.querySelector(".load-stuck")) old.remove();
  if (text.empty()) return;
  El box = el("div", "load-stuck");
  box.append(el("p", "", text));
  El row = el("div", "buttons");
  for (const auto& [label, act] : actions) {
    El b = el("button", "btn ghost", label);
    b.type("button");
    const std::function<void()> go = act;
    b.onclick([go] { go(); });
    row.append(b);
  }
  box.append(row);
  panel.append(box);
}

void Hud::setMenuLoading(std::optional<double> share) {
  const El e = root.querySelector(".cm-loading");
  if (!e) return;
  // (only ever growing while the place loads; null: done – the next place counts from 0)
  menuShown = !share ? 0 : std::max(menuShown, std::max(0.0, std::min(1.0, *share)));
  const std::string text = !share ? "" : t("loadingTiles") + " " + jsStr(jsRound(menuShown * 100)) + " % · " + formatBytes(downloaded(), localeOf(lang()));
  if (e.textContent() != text) e.textContent(text);
}

void Hud::showError(const std::string& text) {
  El o = el("div", "overlay solid");
  El p = el("div", "panel narrow");
  p.append(hudParts::title(lang()), el("p", "", text));
  o.append(p);
  setOverlay(o);
}

void Hud::hideOverlay() { setOverlay(El()); }

// --------------------------------------------------------------------- HUD
El Hud::buildHud() {
  El h = el("div", "hud");
  navBox = el("div", "nav");
  navArrow = el("div", "arrow", "↑");
  El text = el("div", "text");
  navText = el("b");
  navSub = el("small");
  navMeta = el("em");
  navExtra = el("small", "next");
  text.append(navText, navSub, navMeta, navExtra);
  // tap / click: pause menu with the settings (there is no Esc key on a phone)
  El burger = el("span", "burger", "☰");
  navBox.append(navArrow, text, burger);
  navBox.title(t("menuHint"));
  navBox.onclick([this] { onPause(); });
  El assist = el("div", "assist");
  prio = el("div", "prio");
  zone = el("div", "zone");
  roundel = el("div", "roundel");
  assist.append(prio, zone, roundel);
  // 2.1.3 (issue #2 item 10): a tap on one of these signs says what it means
  for (El* e : {&prio, &zone, &roundel}) e->addClass("signtap");
  prio.onclick([this] {
    if (prioSign) onSignInfo(*prioSign);
  });
  zone.onclick([this] {
    if (zoneSign) onSignInfo(*zoneSign);
  });
  roundel.onclick([this] {
    if (limitSign) onSignInfo(*limitSign);
  });
  dash = el("div", "dash");
  indL = el("span", "ind", "◀");
  dashV = el("span", "v", "0");
  dashG = el("span", "g", "N");
  dashG.onclick([this] {
    if (!railNow || !input) return;
    input->press("KeyR", true);
    input->press("KeyR", false);
  });
  El rpm = el("span", "rpm");
  dashRpm = el("i");
  rpm.append(dashRpm);
  dashRpmBox = rpm;
  indR = el("span", "ind", "▶");
  // a tap on an arrow: the hazard lights off when they flash – otherwise that indicator on or off
  auto tapInd = [this](const std::string& code) {
    Input* i = input;
    if (!i) return;
    const std::string k = last && last->hazard ? "KeyX" : code;
    i->press(k, true);
    i->press(k, false);
  };
  indL.onclick([tapInd] { tapInd("KeyZ"); });
  indR.onclick([tapInd] { tapInd("KeyC"); });
  // warning lamps as in an instrument cluster: parking brake and seat belt
  lampBrake = html(
      "span", "lamp",
      "<svg viewBox=\"0 0 34 24\" aria-hidden=\"true\"><circle cx=\"17\" cy=\"12\" r=\"7.6\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2.2\"/><path d=\"M6 4.2a11.5 11.5 0 0 0 0 15.6M28 4.2a11.5 11.5 0 0 1 0 15.6\" fill=\"none\" "
      "stroke=\"currentColor\" stroke-width=\"2.2\" stroke-linecap=\"round\"/><text x=\"17\" y=\"16\" text-anchor=\"middle\" font-size=\"10.5\" font-weight=\"800\" font-family=\"sans-serif\" fill=\"currentColor\">P</text></svg>");
  lampBelt = html("span", "lamp",
                  "<svg viewBox=\"0 0 24 24\" aria-hidden=\"true\"><circle cx=\"12\" cy=\"5\" r=\"3.2\" fill=\"currentColor\"/><path d=\"M6 22v-6.5a6 6 0 0 1 12 0V22\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2.3\"/><path d=\"M7.2 11.2 17 "
                  "21\" stroke=\"currentColor\" stroke-width=\"2.3\" stroke-linecap=\"round\"/></svg>");
  dash.append(indL, lampBrake, dashV, el("span", "u", "km/h"), dashG, rpm, lampBelt, indR);
  fuelGauge = std::make_unique<FuelGauge>(t("hud.fuel"), t("hud.fuelLow"), t("hud.fuelUseOn"), t("hud.fuelUseOff"));
  dash.insertBefore(fuelGauge->el, lampBelt);
  // 3.0.0: 6 dynamic automotive warning lamps (coolant, oil, brake wear/fade, MIL engine, TPMS/tyre, SRS airbag)
  hlampsBox = el("span", "hlamps");
  hlampsBox.hidden(true);
  auto makeHlamp = [this](const char* cls, const char* svg, const char* tipKey) {
    El l = html("span", std::string("hlamp ") + cls, svg);
    l.setAttribute("role", "button");
    l.title(t(tipKey));
    l.setAttribute("aria-label", t(tipKey));
    l.onclick([this](dom::Event& e) {
      e.stopPropagation();
      hudParts::run(onHealth);
    });
    hlampsBox.append(l);
    return l;
  };
  hlampCoolant = makeHlamp("hlamp-coolant", HealthLampIcons::coolantSvg(), "health.lamp.coolant");
  hlampOil = makeHlamp("hlamp-oil", HealthLampIcons::oilSvg(), "health.lamp.oil");
  hlampBrake = makeHlamp("hlamp-brake", HealthLampIcons::brakeSvg(), "health.lamp.brake");
  hlampEngine = makeHlamp("hlamp-engine", HealthLampIcons::engineSvg(), "health.lamp.engine");
  hlampTyre = makeHlamp("hlamp-tyre", HealthLampIcons::tyreSvg(), "health.lamp.tyre");
  hlampAirbag = makeHlamp("hlamp-airbag", HealthLampIcons::airbagSvg(), "health.lamp.airbag");
  dash.insertBefore(hlampsBox, lampBelt);
  tip = el("div", "tip");
  El map = el("div", "map");
  mapCanvas = Canvas(el("canvas"));
  mapCanvas.width(220);
  mapCanvas.height(220);
  // tap / click on the map: the whole map, full screen (the real photographs are in the pause menu and on the F key)
  map.append(mapCanvas.el());
  map.title(t("mapTitle"));
  map.onclick([this] { onMap(); });
  // … as does its button
  El expand = html("button", "expand",
                   "<svg viewBox=\"0 0 24 24\" aria-hidden=\"true\"><path fill=\"none\" stroke=\"currentColor\" stroke-width=\"2.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" d=\"M14 4h6v6M10 20H4v-6M20 4l-7 7M4 20l7-7\"/></svg>");
  expand.type("button");
  expand.title(t("mapTitle"));
  expand.setAttribute("aria-label", t("mapTitle"));
  expand.onclick([this](dom::Event& e) {
    e.stopPropagation();
    onMap();
  });
  map.append(expand);
  const WorldMetaJson& meta = world.json.meta;
  mini = std::make_unique<MiniMap>(map, mapCanvas,
                                   MiniMapHost{
                                       .backLabel = [this] { return t("miniBack"); },
                                       .moveLabel = [this] { return t("miniMove"); },
                                       .photos = [this] { return this->settings.reality.aerial; },
                                       .meta = {.originE = meta.originE, .originN = meta.originN, .minX = meta.minX, .maxX = meta.maxX, .minZ = meta.minZ, .maxZ = meta.maxZ},
                                   });
  mapBox = map;
  // (v223/b: a button – the drive's time on hover, its replay on a click)
  score = el("button", "score");
  score.type("button");
  scoreNow = el("span", "score-now");
  scoreMore = el("span", "score-more");
  score.append(scoreNow, scoreMore);
  score.onclick([this] { scoreTapped(score, onScoreReplay); });
  keysBox = el("div", "keyhelp");
  // the upper left corner: the street-name block and, under it, things to choose from while standing
  El side = el("div", "side");
  choiceBox = el("div", "choices");
  choiceBox.hidden(true);
  // (on a touch screen the list would lie over the steering and the pedals: there it is a sheet
  // that this button opens, and that is closed again to drive on)
  choiceBtn = el("button", "choose");
  choiceBtn.type("button");
  choiceBtn.hidden(true);
  choiceBtn.onclick([this](dom::Event& e) {
    e.stopPropagation();
    choiceBox.addClass("open");
  });
  side.append(navBox, choiceBtn, choiceBox);
  // how many pictures a second (only if the settings ask for it): out of the way, in the upper right corner
  fpsBox = el("div", "fps");
  clockBox = el("button", "clock-badge");
  clockBox.type("button");
  clockBox.hidden(true);
  clockBox.onclick([this] { onArcade(); });
  wreckBtn = el("button", "btn new-vehicle");
  wreckBtn.type("button");
  wreckBtn.hidden(true);
  wreckBtn.onclick([this] { onNewVehicle(); });
  // 3.0.0: in-drive multiplayer quick-emote bar (hidden until a session is active)
  onlineBar = el("div", "online-quickchat");
  onlineBar.hidden(true);
  onlineBar.style("position", "fixed");
  onlineBar.style("left", "50%");
  onlineBar.style("bottom", "18px");
  onlineBar.style("transform", "translateX(-50%)");
  onlineBar.style("display", "none");
  onlineBar.style("gap", "6px");
  onlineBar.style("flexWrap", "wrap");
  onlineBar.style("justifyContent", "center");
  onlineBar.style("pointerEvents", "auto");
  onlineBar.style("zIndex", "12");
  for (const char* emote : {"Hi!", "Follow me!", "Drift!", "Race?", "Nice!", "Wait up!"}) {
    const std::string etext(emote);
    El b = el("button", "btn ghost small online-emote", etext);
    b.type("button");
    b.onclick([this, etext](dom::Event& e) {
      e.stopPropagation();
      if (onOnlineEmote) {
        const std::function<void(const std::string&)> fn = onOnlineEmote;
        fn(etext);
      }
    });
    onlineBar.append(b);
  }
  // 3.0.0: live racing / drift leaderboard card (top-right, hidden when not racing)
  raceBoard = el("div", "race-board");
  raceBoard.hidden(true);
  raceBoard.style("position", "fixed");
  raceBoard.style("top", "12px");
  raceBoard.style("right", "14px");
  raceBoard.style("minWidth", "185px");
  raceBoard.style("maxWidth", "255px");
  raceBoard.style("padding", "8px 10px");
  raceBoard.style("borderRadius", "10px");
  raceBoard.style("border", "1.5px solid rgba(54,184,255,0.45)");
  raceBoard.style("background", "rgba(10,16,26,0.82)");
  raceBoard.style("boxShadow", "0 6px 18px rgba(0,0,0,0.42)");
  raceBoard.style("color", "#e8f2ff");
  raceBoard.style("fontSize", "12px");
  raceBoard.style("lineHeight", "1.35");
  raceBoard.style("pointerEvents", "none");
  raceBoard.style("zIndex", "12");
  raceBoard.style("display", "none");
  // 2.7.0: semi-autopilot live status badge (click toggles semi-autopilot via F7 handler)
  semiAutoBox = el("button", "clock-badge semi-auto-badge");
  semiAutoBox.type("button");
  semiAutoBox.hidden(true);
  semiAutoBox.style("top", "54px");
  semiAutoBox.style("right", "14px");
  semiAutoBox.onclick([this] {
    settings.semiAutopilot = !settings.semiAutopilot;
    saveSettings(settings);
    hudParts::run(onSettingsChanged);
    message(t(settings.semiAutopilot ? "semiAutoOn" : "semiAutoOff"));
  });
  // 2.7.2: zoomed translucent schematic ADAS trajectory radar docked below the semi-autopilot pill
  semiAutoRadarBox = el("div", "semi-auto-radar");
  semiAutoRadarBox.hidden(true);
  semiAutoRadarBox.style("position", "fixed");
  semiAutoRadarBox.style("top", "90px");
  semiAutoRadarBox.style("right", "14px");
  semiAutoRadarBox.style("width", "136px");
  semiAutoRadarBox.style("height", "152px");
  semiAutoRadarBox.style("border-radius", "10px");
  semiAutoRadarBox.style("border", "1.5px solid rgba(54,184,255,0.45)");
  semiAutoRadarBox.style("background", "rgba(10,16,26,0.78)");
  semiAutoRadarBox.style("box-shadow", "0 6px 18px rgba(0,0,0,0.42)");
  semiAutoRadarBox.style("pointer-events", "none");
  semiAutoRadarBox.style("overflow", "hidden");
  semiAutoRadarCanvas = Canvas(el("canvas"));
  semiAutoRadarCanvas.width(136);
  semiAutoRadarCanvas.height(152);
  semiAutoRadarBox.append(semiAutoRadarCanvas.el());
  // 2.7.0: live 3D engine & gearbox cutaway PiP frame (sits flush over the WebGL/GLES corner viewport)
  drivetrainBox = el("div", "drivetrain-pip");
  drivetrainBox.hidden(true);
  drivetrainBox.style("position", "fixed");
  drivetrainBox.style("pointer-events", "auto");
  drivetrainBox.style("border", "1.5px solid rgba(110,185,255,0.55)");
  drivetrainBox.style("border-radius", "8px");
  drivetrainBox.style("box-shadow", "0 6px 20px rgba(0,0,0,0.45)");
  drivetrainBox.style("box-sizing", "border-box");
  drivetrainBox.style("cursor", "pointer");
  drivetrainBox.style("background", "transparent");
  drivetrainCap = el("div", "drivetrain-cap");
  drivetrainCap.style("position", "absolute");
  drivetrainCap.style("left", "0");
  drivetrainCap.style("right", "0");
  drivetrainCap.style("top", "0");
  drivetrainCap.style("padding", "3px 8px");
  drivetrainCap.style("font-size", "11px");
  drivetrainCap.style("font-weight", "600");
  drivetrainCap.style("color", "#e8f2ff");
  drivetrainCap.style("background", "linear-gradient(180deg, rgba(10,16,26,0.88), rgba(10,16,26,0.35))");
  drivetrainCap.style("border-radius", "7px 7px 0 0");
  drivetrainCap.style("white-space", "nowrap");
  drivetrainCap.style("overflow", "hidden");
  drivetrainCap.style("text-overflow", "ellipsis");
  drivetrainBox.append(drivetrainCap);
  drivetrainBox.onclick([this] {
    const std::string& cur = settings.drivetrainView;
    settings.drivetrainView = cur == "shift" ? "always" : cur == "always" ? "never" : "shift";
    saveSettings(settings);
    hudParts::run(onSettingsChanged);
    message(t(settings.drivetrainView == "always" ? "drivetrainAlways" : settings.drivetrainView == "never" ? "drivetrainNever" : "drivetrainShift"));
  });
  // (while the autopilot drives by itself: a stop to take over)
  fpsBox.hidden(true);
  h.append(side, assist, dash, tip, map, score, keysBox, fpsBox, clockBox, semiAutoBox, semiAutoRadarBox, drivetrainBox, wreckBtn, onlineBar, raceBoard);
  // full screen and hiding the display, in the top middle (ui/viewbuttons.ts)
  if (!view) {
    view = viewButtons(root, [this](const std::string& k) { return t(k); }, [this] { syncViewButtons(); });
    root.append(view->node);
    syncViewButtons();
  }
  return h;
}

void Hud::setChoices(const std::vector<Choice>& items, std::function<void(const std::string& id)> pick, bool asked) {
  choicePick = std::move(pick);
  std::string key;
  if (!items.empty()) {
    key = lang() + "|";
    for (size_t i = 0; i < items.size(); i++) key += (i ? "," : "") + items[i].id;
  }
  // (`asked`: it is the driver's turn to do something on foot – the sheet of a touch screen opens by itself)
  if (asked && !choiceAsked && !items.empty()) choiceBox.addClass("open");
  choiceAsked = asked && !items.empty();
  if (key == choiceKey) return;
  choiceKey = key;
  choiceBox.replaceChildren();
  choiceBox.hidden(items.empty());
  choiceBtn.hidden(items.empty());
  choiceBtn.textContent(t("ce.choose", {{"n", items.size()}}));
  if (items.empty()) choiceBox.removeClass("open");
  for (const Choice& it : items) {
    El b = el("button");
    b.type("button");
    b.textContent(it.label);
    b.onclick([this, id = it.id](dom::Event& e) {
      e.stopPropagation();
      // (a copy: what is picked may set other things to choose from)
      const std::function<void(const std::string&)> chosen = choicePick;
      chosen(id);
    });
    choiceBox.append(b);
  }
  if (!items.empty()) {
    El back = el("button", "back", t("ce.backToSeat"));
    back.type("button");
    back.onclick([this](dom::Event& e) {
      e.stopPropagation();
      choiceBox.removeClass("open");
    });
    choiceBox.append(back);
  }
}

void Hud::setHudVisible(bool v) {
  hud.style("display", v ? "" : "none");
  syncViewButtons();
}

void Hud::toast(const Violation& v) { toast(v, v.severity == "hint" ? 5.5 : 8); }

void Hud::toast(const Violation& v, double seconds) {
  notices.add(violationTitle(v.id, lang(), hudParts::params(v.data)), violationWhy(v.id, lang()), t(v.severity) + " · " + violationRef(v.id, lang()), v.severity, seconds, plat::nowMs());
}

void Hud::message(const std::string& title, const std::string& sub) { notices.add(title, sub, "", "hint", 6, plat::nowMs()); }

void Hud::clearNotices() { notices.clear(); }

void Hud::setClock(const std::optional<std::string>& text) {
  if (!clockBox) return;
  clockBox.hidden(!text);
  if (text && clockText != "⏱ " + *text) {
    clockText = "⏱ " + *text;
    clockBox.textContent(clockText);
    clockBox.setAttribute("aria-label", t("arcadeTitle") + ": " + *text);
  }
}

void Hud::setWipers(const std::optional<std::string>& mode) {
  if (!dash) return;
  if (!lampWipers) {
    lampWipers = html(
        "span", "lamp wipers",
        "<svg viewBox=\"0 0 30 24\" aria-hidden=\"true\"><path d=\"M3 15a12 12 0 0 1 24 0z\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\"/><path d=\"M15 15 7.5 6.5\" "
        "stroke=\"currentColor\" stroke-width=\"2.4\" stroke-linecap=\"round\"/><text x=\"15\" y=\"23.5\" text-anchor=\"middle\" font-size=\"8.5\" font-weight=\"800\" "
        "font-family=\"sans-serif\" fill=\"currentColor\"></text></svg>");
    // (green as a switched-on lamp; the class's display would beat the hidden attribute)
    lampWipers.style("color", "#4fd06a");
    lampWipers.style("opacity", "1");
    dash.insertBefore(lampWipers, lampBelt);
  }
  const bool show = mode && *mode != "off";
  const std::string display = show ? "" : "none";
  if (lampWipers.style("display") != display) lampWipers.style("display", display);
  const std::string label = mode && *mode == "intermittent" ? "int" : mode && *mode == "fast" ? "2" : "1";
  El text = lampWipers.querySelector("text");
  if (show && text && text.textContent() != label) {
    text.textContent(label);
    lampWipers.title(t("tbWipers") + ": " + t("wipers." + *mode));
  }
}

void Hud::setWrecked(bool on) {
  if (!wreckBtn) return;
  wreckBtn.hidden(!on);
  wreckBtn.textContent("🚗 " + t("newVehicle"));
}

void Hud::setOnlineActive(bool on) {
  if (!onlineBar) return;
  onlineBarShown = on;
  onlineBar.hidden(!on);
  onlineBar.style("display", on ? "flex" : "none");
}

void Hud::setFps(double fps, double tris) {
  if (fps > 0.0) {
    loadingFps = fps;
    if (loadingDom.overlay && loadingDom.overlay.isConnected()) refreshLoadingDom();
  }
  const bool show = fps >= 0 && settings.showFps;
  if (fpsBox.hidden() == show) fpsBox.hidden(!show);
  if (!show) return;
  // (the count of triangles beside it: "60 FPS · 625000 tri", whole numbers only)
  std::string text = (fps < 10 ? toFixed(fps, 1) : jsStr(jsRound(fps))) + " FPS";
  if (tris >= 0) text += " · " + jsStr(jsRound(tris)) + " tri";
  if (fpsText != text) {
    fpsText = text;
    fpsBox.textContent(text);
  }
}

void Hud::update(const HudState& s, double now) {
  layout.tick(now);
  if (now - lastDom > 0.09) {
    lastDom = now;
    const bool rules = settings.hudRules;
    // navigation box
    const std::string arrow = s.navArrow < 0 ? "↰" : s.navArrow > 0 ? "↱" : "↑";
    const std::shared_ptr<const Notice> note = notices.current(plat::nowMs());
    // an instruction of several lines is set smaller than a street name
    const bool isLong = !note && i18n::utf16Length(s.navText) > 64;
    if (isLong != navLong) {
      navLong = isLong;
      navText.toggleClass("long", isLong);
    }
    if (note) {
      // a fault or hint takes the place of the street name (red: serious, yellow: minor)
      if (note != noticeShown) {
        noticeShown = note;
        navBox.className("nav alert " + noticeColour(*note));
        navText.textContent(note->title);
        navSub.textContent(note->why);
        navMeta.textContent(note->meta);
      }
      // an announced turn stays readable underneath
      navArrow.textContent(s.navActive ? arrow : "!");
      navExtra.textContent(s.navActive ? arrow + " " + s.navText : "");
    } else {
      if (noticeShown) {
        noticeShown = nullptr;
        navBox.className("nav");
        navMeta.textContent("");
        navExtra.textContent("");
      }
      navArrow.textContent(arrow);
      navText.textContent(!s.navText.empty() ? s.navText : gameName(lang()));
      navSub.textContent(s.navSub);
    }
    // speed limit
    if (rules && s.limit >= 0) {
      roundel.style("display", "");
      const bool none = s.limit == 0;
      // (2.2.0, issue #3 item 9: the class name written anew keeps "signtap" – without it the browser let a tap through)
      roundel.className(std::string("roundel signtap") + (roundel.hasClass("has-sign") ? " has-sign" : "") + (none ? " none" : "") + (!none && s.speedKmh > s.limit + 6 ? " over" : ""));
      const std::string word = none ? t("limitNone") : s.zone == 7 ? t("walk") : "";
      const std::string shown = !word.empty() ? word : jsStr(s.limit);
      if (shown != roundelText) {
        roundelText = shown;
        roundel.textContent(shown);
        roundel.style("fontSize", !word.empty() ? jsStr(fitRoundel(word)) + "px" : "");
      }
      zone.style("display", s.zone == 30 || s.zone == 20 || !s.limitWhen.empty() ? "" : "none");
      zone.textContent(!s.limitWhen.empty() ? s.limitWhen : "ZONE");
    } else {
      roundel.style("display", "none");
      zone.style("display", "none");
    }
    // right of way at the next junction
    std::string key;
    if (rules && s.junction && s.junction->dist < 120) {
      const RuleContext::Junction& j = *s.junction;
      // (a light – with the state of the green arrow beside it, where there is one)
      if (j.signal >= 0) key = j.arrow > -2 ? "sig" + std::to_string(j.signal) + "a" + std::to_string(j.arrow) : "sig" + std::to_string(j.signal);
      else if (j.ctrl == CTRL_ROUNDABOUT && j.role != ROLE_PRIORITY) key = "roundabout";
      else if (j.role == ROLE_STOP) key = "stop";
      else if (j.role == ROLE_YIELD) key = "yield";
      else if (j.role == ROLE_RBL) key = "rbl";
      else if (j.role == ROLE_MINOR) key = "minor";
      else if (j.role == ROLE_PRIORITY && j.ctrl == CTRL_SIGNS) key = "priority";
      // the lights are out of order: a flashing amber, and beside it the sign that counts
      if (j.dark) key = "out:" + key;
    }
    // 2.1.3: the signs a tap explains (ui/signinfo.h)
    prioSign = prioSignCode(key);
    limitSign = rules && s.limit >= 0 ? limitSignCode(s.limit, s.zone) : std::nullopt;
    zoneSign = rules && s.limit >= 0 && s.limitWhen.empty() ? zoneSignCode(s.zone) : std::nullopt;
    prio.toggleClass("has-sign", prioSign.has_value());
    zone.toggleClass("has-sign", zoneSign.has_value());
    roundel.toggleClass("has-sign", limitSign.has_value());
    if (signCard) signCard->tick(plat::nowMs());
    if (key != lastPrio) {
      lastPrio = key;
      if (startsWith(key, "sig")) {
        const std::vector<std::string> parts = split(key.substr(3), "a");
        const int st = static_cast<int>(jsNumber(parts[0]));
        auto lamp = [](bool on, const std::string& c) {
          return "<circle cx=\"30\" cy=\"" + std::string(c == "#ff2a1a" ? "16" : c == "#ffb000" ? "44" : "72") + "\" r=\"11\" fill=\"" + (on ? c : "#2a2a2a") + "\"/>";
        };
        const std::string head = "<rect x=\"8\" y=\"1\" width=\"44\" height=\"86\" rx=\"8\" fill=\"#111\" stroke=\"#666\"/>" + lamp(st == SIG_RED || st == SIG_RED_AMBER, "#ff2a1a") +
                                 lamp(st == SIG_AMBER || st == SIG_RED_AMBER, "#ffb000") + lamp(st == SIG_GREEN, "#1aff6a");
        if (parts.size() < 2) prio.innerHTML("<svg viewBox=\"0 0 60 88\">" + head + "</svg>");
        else {
          // the green arrow: a second, smaller head on the right with an amber and a green arrow
          const int a = static_cast<int>(jsNumber(parts[1]));
          auto point = [](bool on, const std::string& c, double y) {
            return "<circle cx=\"80\" cy=\"" + jsStr(y) + "\" r=\"11\" fill=\"#1c1c1c\"/><path d=\"M71 " + jsStr(y - 3) + "h9v-6l10 9-10 9v-6h-9z\" fill=\"" + (on ? c : "#3a3a3a") + "\"/>";
          };
          prio.innerHTML("<svg viewBox=\"0 0 104 88\">" + head + "<rect x=\"58\" y=\"29\" width=\"44\" height=\"58\" rx=\"8\" fill=\"#111\" stroke=\"#666\"/>" + point(a == SIG_AMBER, "#ffb000", 44) + point(a == SIG_GREEN, "#1aff6a", 72) +
                         "</svg>");
        }
      } else if (startsWith(key, "out:")) {
        std::string sign = iconOf(key.substr(4));
        const std::string light =
            "<svg viewBox=\"0 0 60 88\" style=\"width:26px;height:38px\"><rect x=\"8\" y=\"1\" width=\"44\" height=\"86\" rx=\"8\" fill=\"#111\" stroke=\"#666\"/><circle cx=\"30\" cy=\"16\" r=\"11\" fill=\"#2a2a2a\"/><circle cx=\"30\" cy=\"44\" "
            "r=\"11\" fill=\"#ffb000\"><animate attributeName=\"opacity\" values=\"1;1;0.12;0.12\" keyTimes=\"0;0.5;0.5;1\" dur=\"1s\" repeatCount=\"indefinite\"/></circle><circle cx=\"30\" cy=\"72\" r=\"11\" fill=\"#2a2a2a\"/></svg>";
        const size_t at = sign.find("<svg ");
        if (at != std::string::npos) sign.replace(at, 5, "<svg style=\"width:38px;height:38px\" ");
        prio.innerHTML(light + sign);
      } else prio.innerHTML(!key.empty() ? iconOf(key) : "");
    }
    // dashboard strip: outside views (the cockpit has real instruments) – and on a
    // phone, where the instruments are too small to read
    const bool showDash = !s.onFoot && (s.showDash || mode == "touch");
    dash.style("display", showDash ? "" : "none");
    // (the key reminder keeps clear of the strip)
    hud.toggleClass("dashon", showDash);
    if (showDash) {
      dashV.textContent(jsStr(jsRound(std::abs(s.speedKmh))));
      dashG.textContent(s.gear);
      dashG.toggleClass("rev", s.rail && s.tramReverse);
      dashRpm.style("width", toFixed(std::min(100.0, (s.rpm / (s.rpmMax && *s.rpmMax != 0 ? *s.rpmMax : 7000)) * 100), 0) + "%");
      indL.className(std::string("ind") + (s.blinkOn && (s.hazard || s.indicator < 0) ? " on" : ""));
      indR.className(std::string("ind") + (s.blinkOn && (s.hazard || s.indicator > 0) ? " on" : ""));
      // lit while the handbrake is on; large and flashing when the car is driven against it
      lampBrake.className(std::string("lamp") + (s.handbrake ? " on" : "") + (s.handbrakeWarn ? " warn" : ""));
      lampBrake.title(s.handbrake ? t("tbHandbrake") : "");
      lampBelt.className(std::string("lamp") + (s.seatbelt ? "" : " on"));
      fuelGauge->update(s.fuel, s.fuelLow, s.fuelSim);
      const bool showHealthLamps = !s.rail && s.health != nullptr;
      if (showHealthLamps) {
        const HealthLampStates hl = evaluateHealthLamps(*s.health);
        const bool anyActive = hl.coolant != LampLevel::Off || hl.oil != LampLevel::Off || hl.brake != LampLevel::Off || hl.engine != LampLevel::Off || hl.tyre != LampLevel::Off ||
                               hl.airbag != LampLevel::Off;
        // On compact touch HUDs, hide the health lamp strip unless at least one warning is active so it never overlaps the brake pedal.
        hlampsBox.hidden(mode == "touch" && !anyActive);
        auto applyHlamp = [this](const El& elLamp, const char* baseCls, LampLevel lvl, const char* tipKey) {
          std::string cls = std::string("hlamp ") + baseCls;
          if (lvl == LampLevel::Amber) cls += " amber";
          else if (lvl == LampLevel::Red) cls += " red";
          else if (lvl == LampLevel::Critical) cls += " red urgent";
          if (elLamp.className() != cls) elLamp.className(cls);
          const std::string tip = t(tipKey) + " (" + t("health.title") + ")";
          if (elLamp.title() != tip) elLamp.title(tip);
        };
        applyHlamp(hlampCoolant, "hlamp-coolant", hl.coolant, "health.lamp.coolant");
        applyHlamp(hlampOil, "hlamp-oil", hl.oil, "health.lamp.oil");
        applyHlamp(hlampBrake, "hlamp-brake", hl.brake, "health.lamp.brake");
        applyHlamp(hlampEngine, "hlamp-engine", hl.engine, "health.lamp.engine");
        applyHlamp(hlampTyre, "hlamp-tyre", hl.tyre, "health.lamp.tyre");
        applyHlamp(hlampAirbag, "hlamp-airbag", hl.airbag, "health.lamp.airbag");
      } else {
        hlampsBox.hidden(true);
      }
    }
    tip.style("display", !s.tip.empty() ? "" : "none");
    if (s.tip != tipText) {
      tipText = s.tip;
      tip.textContent(s.tip);
    }
    tipAction = s.tipAction;
    tip.toggleClass("tap", mode == "touch" && !s.tipAction.empty());
    // ("back to the road" is easy to miss: it pulses – still, with reduced motion – ui/style.css)
    tip.toggleClass("urgent", s.tipAction == "KeyT");
    // (while the autopilot drives by itself: a stop to take over – hidden again once it does not)
    if (autoStopItem) autoStopItem.hidden(!s.autopilotDriving);
    if (semiAutoBox) {
      semiAutoBox.hidden(s.semiAutoText.empty());
      if (s.semiAutoText != semiAutoShown) {
        semiAutoShown = s.semiAutoText;
        semiAutoBox.textContent(s.semiAutoText);
      }
      semiAutoBox.style("background", s.semiAutoActive ? "rgba(25,130,85,0.88)" : "rgba(20,30,44,0.72)");
    }
    if (semiAutoRadarBox) {
      const bool showRadar = !s.semiAutoText.empty() && s.semiAutoState && !s.semiAutoState->planPath.empty();
      semiAutoRadarBox.hidden(!showRadar);
      if (showRadar) {
        const double nowMs = plat::nowMs();
        if (semiAutoRadarDrawnAt < 0 || nowMs - semiAutoRadarDrawnAt >= 48.0) {
          semiAutoRadarDrawnAt = nowMs;
          drawSemiAutoRadar(s);
        }
      }
    }
    if (drivetrainBox) {
      drivetrainBox.hidden(!s.drivetrainVisible);
      if (s.drivetrainVisible) {
        drivetrainBox.style("right", std::to_string(s.drivetrainRight) + "px");
        drivetrainBox.style("bottom", std::to_string(s.drivetrainBottom) + "px");
        drivetrainBox.style("width", std::to_string(s.drivetrainW) + "px");
        drivetrainBox.style("height", std::to_string(s.drivetrainH) + "px");
        if (s.drivetrainText != drivetrainShown) {
          drivetrainShown = s.drivetrainText;
          drivetrainCap.textContent(s.drivetrainText);
        }
      }
    }
    const std::string scoreNow = t("faults") + ": <b>" + std::to_string(s.faults) + "</b> · " + t("points") + ": <b>" + std::to_string(s.points) + "</b>";
    if (scoreNow != scoreText) {
      scoreText = scoreNow;
      this->scoreNow.innerHTML(scoreNow);
    }
    // (v223/b: the drive's time – each second – and whether a click plays the replay)
    const std::string more = scoreTip(s.driveSecs, onScoreReplay != nullptr);
    if (more != scoreMoreText) {
      scoreMoreText = more;
      scoreMore.textContent(more);
      score.title(more);
      score.toggleClass("can-replay", onScoreReplay != nullptr);
    }
    last = s;
    // the tram: no seat belt, engine speed, gears, ignition … (HudState::rail); "Turn around" greyed out where it cannot be done
    if (s.rail != railNow) {
      railNow = s.rail;
      showRail();
    }
    if (s.turnable != turnableNow && turnBtn) {
      turnableNow = s.turnable;
      turnBtn.disabled(!s.turnable);
    }
    // 3.0.0: in-drive multiplayer quick-emote bar visibility
    if (s.onlineActive != onlineBarShown) setOnlineActive(s.onlineActive);
    // 3.0.0: live racing / drift leaderboard card
    if (raceBoard) {
      const bool showRace = s.raceActive && !s.raceStandings.empty();
      raceBoard.hidden(!showRace);
      raceBoard.style("display", showRace ? "block" : "none");
      if (showRace) {
        std::string key = s.raceDrift ? "D|" : "C|";
        for (size_t i = 0; i < s.raceStandings.size(); i++) {
          const HudState::RaceStandingItem& r = s.raceStandings[i];
          key += std::to_string(i) + ":" + r.name + ":" + (r.isPlayer ? "1" : "0") + ":" + (r.isRemote ? "1" : "0") + ":" + std::to_string(r.lap) + ":" +
                 toFixed(r.metric, 1) + ":" + r.deltaText + ";";
        }
        if (key != raceBoardKey) {
          raceBoardKey = key;
          raceBoard.replaceChildren();
          El head = el("div", "race-board-head");
          head.style("fontSize", "11px");
          head.style("fontWeight", "700");
          head.style("letterSpacing", "0.04em");
          head.style("color", "#7fd4ff");
          head.style("marginBottom", "4px");
          head.textContent(s.raceDrift ? "DRIFT STANDINGS" : "RACE STANDINGS");
          raceBoard.append(head);
          const size_t rows = std::min<size_t>(s.raceStandings.size(), 8);
          for (size_t i = 0; i < rows; i++) {
            const HudState::RaceStandingItem& r = s.raceStandings[i];
            El rowEl = el("div", r.isPlayer ? "race-row me" : "race-row");
            rowEl.style("display", "flex");
            rowEl.style("justifyContent", "space-between");
            rowEl.style("gap", "8px");
            rowEl.style("padding", "1px 0");
            rowEl.style("fontWeight", r.isPlayer ? "700" : "500");
            rowEl.style("color", r.isPlayer ? "#ffe266" : r.isRemote ? "#9fe0ff" : "#e8f2ff");
            std::string left = std::to_string(i + 1) + ". " + hudClipName(r.name.empty() ? std::string("?") : r.name, 13);
            std::string right;
            if (s.raceDrift) right = std::to_string(static_cast<long long>(std::lround(r.metric))) + " pts";
            else right = "L" + std::to_string(std::max(1, r.lap));
            if (!r.deltaText.empty()) right += " " + r.deltaText;
            rowEl.append(el("span", "", left), el("span", "", right));
            raceBoard.append(rowEl);
          }
        }
      }
    }
    if (mode == "touch") {
      // the buttons show what is switched on
      auto on = [this](const std::string& code, bool v) {
        const auto it = lit.find(code);
        if (it != lit.end()) it->second.toggleClass("on", v);
      };
      on("KeyZ", s.blinkOn && (s.hazard || s.indicator < 0));
      on("KeyC", s.blinkOn && (s.hazard || s.indicator > 0));
      on("Space", s.handbrake);
      on("KeyB", s.seatbelt);
      on("KeyI", s.engineOn);
      if (starterBtn && engineOffBtn && !s.rail) {
        starterBtn.hidden(s.engineOn);
        engineOffBtn.hidden(!s.engineOn);
      }
      on("KeyL", s.lights);
      on("KeyX", s.hazard);
      // 3.1.6: highlight always-visible tram reverse (R) & doors controls on mobile touchscreens
      if (tramRevBtn) {
        tramRevBtn.toggleClass("on", s.rail && s.tramReverse);
        tramRevBtn.setAttribute("aria-pressed", (s.rail && s.tramReverse) ? "true" : "false");
        const std::string revTxt = (s.rail && s.tramReverse) ? "R ◀" : "R";
        if (tramRevBtn.textContent() != revTxt) tramRevBtn.textContent(revTxt);
      }
      if (tramRevMoreBtn) tramRevMoreBtn.toggleClass("on", s.rail && s.tramReverse);
      if (tramDoorsBtn) {
        tramDoorsBtn.toggleClass("on", s.rail && s.tramDoorsOpen);
        tramDoorsBtn.setAttribute("aria-pressed", (s.rail && s.tramDoorsOpen) ? "true" : "false");
      }
      if (tramDoorsMoreBtn) tramDoorsMoreBtn.toggleClass("on", s.rail && s.tramDoorsOpen);
    } else {
      // key reminder: while standing or crawling, out of the way once the car is rolling
      const bool want = settings.keyHints && !s.onFoot && !s.noKeyHints && std::abs(s.speedKmh) < 12;
      keysBox.toggleClass("show", want);
      const std::string keyNow = lang() + ":" + (_gearbox ? *_gearbox : settings.transmission);
      if (want && keyNow != keysFor) {
        keysFor = keyNow;
        keysBox.replaceChildren();
        keysBox.append(keyReminder());
      }
    }
  }
  if (now - lastMap > 0.12) {
    lastMap = now;
    // (the map on the vehicle's own screen instead of in the corner: see `screen`)
    mapBox.toggleClass("onscreen", screen.has_value());
    if (screen) {
      drawMap(s, screen->canvas, screen->zoom);
      // (a copy: the game may put the map elsewhere while it is told)
      const std::function<void()> drawn = screen->drawn;
      drawn();
    } else drawMap(s, mapCanvas);
  }
}

void Hud::drawMap(const HudState& s, const Canvas& c, double zoom) {
  const Ctx2D g = c.getContext2D();
  if (!g) return;
  const double W = c.width();
  const double Hh = c.height();
  // (as many pixels per metre on a wide screen as in the round map of 220 px – fewer where a screen asks to show more)
  const double scale = 0.42 * (Hh / 220) * zoom;
  const double range = std::max(W, Hh) / 2 / scale + 20;
  const double cy = Hh / 2 + 28 * (Hh / 220);
  g.setTransform(1, 0, 0, 1, 0, 0);
  g.fillStyle("#1c2630");
  g.fillRect(0, 0, W, Hh);
  // heading up: rotate so that the car's forward (-sin yaw, -cos yaw) points to -y
  g.translate(W / 2, cy);
  g.rotate(s.yaw);
  g.scale(scale, scale);
  // (the middle: the vehicle – or where the map was dragged to, to look round)
  const std::array<double, 2> middle = mini->centre(s.x, s.z, s.yaw, scale, c == mapCanvas);
  const double mx = middle[0];
  const double mz = middle[1];
  g.translate(-mx, -mz);
  g.lineCap("round");
  g.lineJoin("round");
  // the aerial photographs under the roads (unless switched off): the roads over them only hinted at
  const bool photo = mini->photos(g, mx, mz, range, scale);
  g.globalAlpha(photo ? 0.5 : 1);
  // (a road's line: its points handed over in one piece)
  std::vector<double> xy;
  auto line = [&g, &xy](const Edge& e) {
    const std::vector<double>& p = e.pl.pts;
    xy.clear();
    for (size_t i = 0; i + 2 < p.size(); i += 3) {
      xy.push_back(p[i]);
      xy.push_back(p[i + 2]);
    }
    g.beginPath();
    g.polyline(xy);
    g.stroke();
  };
  auto draw = [&](const char* color, double minTier, double maxTier, double extra) {
    g.strokeStyle(color);
    world.edgesInBox(mx - range, mz - range, mx + range, mz + range, [&](const Edge& e) {
      if (e.tier < minTier || e.tier > maxTier) return;
      g.lineWidth(e.width + extra);
      line(e);
    });
  };
  draw("#55606b", 0, 1.5, 0);
  draw("#aab4bd", 2, 2.9, 1);
  draw("#f1f3f5", 3, 5.5, 2);
  draw("#f5b942", 6, 9, 3);
  g.globalAlpha(1);
  // (the port's, 2.1.3) the place the autopilot flies to: the course line to it, the circle it will fly round it
  if (s.flyTarget) {
    const double tx = (*s.flyTarget)[0], tz = (*s.flyTarget)[1];
    g.strokeStyle("#ff4af0");
    g.lineWidth(3 / scale);
    g.beginPath();
    g.moveTo(s.x, s.z);
    g.lineTo(tx, tz);
    g.stroke();
    if (s.flyRadius > 0) {
      g.lineWidth(2 / scale);
      g.beginPath();
      g.arc(tx, tz, s.flyRadius, 0, 2 * M_PI);
      g.stroke();
    }
    g.fillStyle("#ff4af0");
    g.beginPath();
    g.arc(tx, tz, 6 / scale, 0, 2 * M_PI);
    g.fill();
  }
  if (backboneRouteLine.size() >= 4) {
    g.strokeStyle("#22a6f2");
    g.globalAlpha(0.85);
    g.lineWidth(6 / scale);
    g.beginPath();
    bool pen = false;
    for (size_t i = 0; i + 1 < backboneRouteLine.size(); i += 2) {
      const double x = backboneRouteLine[i];
      const double z = backboneRouteLine[i + 1];
      if (!std::isfinite(x) || !std::isfinite(z)) {
        pen = false;
        continue;
      }
      if (pen) g.lineTo(x, z);
      else g.moveTo(x, z);
      pen = true;
    }
    g.stroke();
    g.globalAlpha(1);
  }
  if (!routeLanes.empty()) {
    g.strokeStyle("#3d8bff");
    g.lineWidth(7);
    for (const Lane* lane : routeLanes) {
      const Edge& e = *lane->edge;
      if (e.maxX < mx - range || e.minX > mx + range || e.maxZ < mz - range || e.minZ > mz + range) continue;
      line(e);
    }
  }
  // --- 2.6 lane c: the course of the line ridden, its stops (the next one larger) ---
  if (s.rideCourse && s.rideCourse->size() >= 4) {
    const std::vector<float>& c = *s.rideCourse;
    g.strokeStyle(s.rideColour.empty() ? "#1f6fd1" : s.rideColour);
    g.globalAlpha(0.85);
    g.lineWidth(6 / scale);
    g.beginPath();
    bool pen = false;
    for (size_t i = 0; i + 1 < c.size(); i += 2) {
      if (!std::isfinite(c[i]) || !std::isfinite(c[i + 1])) {
        pen = false;
        continue;
      }
      if (pen) g.lineTo(c[i], c[i + 1]);
      else g.moveTo(c[i], c[i + 1]);
      pen = true;
    }
    g.stroke();
    g.globalAlpha(1);
  }
  if (s.rideStops) {
    for (size_t k = 0; k < s.rideStops->size(); k++) {
      const std::array<double, 2>& p = (*s.rideStops)[k];
      if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || std::abs(p[0] - mx) > range || std::abs(p[1] - mz) > range) continue;
      const bool next = static_cast<int>(k) == s.rideNext;
      g.fillStyle(next ? "#ffcc00" : "#ffffff");
      g.strokeStyle(s.rideColour.empty() ? "#1f6fd1" : s.rideColour);
      g.lineWidth((next ? 3 : 2) / scale);
      g.beginPath();
      g.arc(p[0], p[1], (next ? 7 : 4.5) / scale, 0, 2 * M_PI);
      g.fill();
      g.stroke();
    }
  }
  // --- end 2.6 lane c ---
  // 3.0.0: remote players on the minimap (paint-coloured arrows + nicknames) and off-radar border chevrons
  g.setTransform(1, 0, 0, 1, 0, 0);
  {
    const double markCx = W / 2.0;
    const double markCy = Hh / 2.0;
    const double radarR = std::min(W, Hh) * 0.48;
    const double edgeR = radarR - 4.0;
    const double cs = std::cos(s.yaw);
    const double sn = std::sin(s.yaw);
    for (size_t i = 0; i < s.remotePlayers.size(); i++) {
      const HudState::RemotePlayer& rp = s.remotePlayers[i];
      if (!std::isfinite(rp.x) || !std::isfinite(rp.z)) continue;
      const std::string col = hudPaintColor(rp.paint, i);
      const double dx = rp.x - mx;
      const double dz = rp.z - mz;
      const double sx = W / 2.0 + (dx * cs - dz * sn) * scale;
      const double sy = cy + (dx * sn + dz * cs) * scale;
      const double dist = std::hypot(rp.x - s.x, rp.z - s.z);
      const double fromCenter = std::hypot(sx - markCx, sy - markCy);
      if (fromCenter <= radarR - 2.0) {
        // Inside the radar: crisp directional car arrow in the player's paint colour + white halo
        g.save();
        g.translate(sx, sy);
        g.rotate(s.yaw - rp.yaw);
        g.fillStyle(col);
        g.strokeStyle("rgba(10, 16, 24, 0.95)");
        g.lineWidth(3.0);
        g.beginPath();
        g.moveTo(0, -7.5);
        g.lineTo(4.8, 5.8);
        g.lineTo(0, 2.8);
        g.lineTo(-4.8, 5.8);
        g.closePath();
        g.fill();
        g.stroke();
        g.strokeStyle("#ffffff");
        g.lineWidth(1.4);
        g.beginPath();
        g.moveTo(0, -7.5);
        g.lineTo(4.8, 5.8);
        g.lineTo(0, 2.8);
        g.lineTo(-4.8, 5.8);
        g.closePath();
        g.stroke();
        g.restore();
        if (!rp.name.empty() && dist < 500.0) {
          const std::string nm = hudClipName(rp.name, 9);
          g.save();
          g.font("700 9px system-ui, sans-serif");
          g.textAlign("left");
          g.textBaseline("middle");
          g.lineWidth(2.6);
          g.strokeStyle("rgba(8, 14, 22, 0.92)");
          g.strokeText(nm, sx + 6.0, sy - 5.0);
          g.fillStyle("#ffffff");
          g.fillText(nm, sx + 6.0, sy - 5.0);
          g.restore();
        }
      } else {
        // Off the edge of the minimap: directional border chevron + live distance label
        double ux = sx - markCx;
        double uy = sy - markCy;
        const double len = std::hypot(ux, uy);
        if (len < 1e-3) {
          ux = 0;
          uy = -1;
        } else {
          ux /= len;
          uy /= len;
        }
        const double px = markCx + ux * edgeR;
        const double py = markCy + uy * edgeR;
        const double ang = std::atan2(uy, ux);
        g.save();
        g.translate(px, py);
        g.rotate(ang);
        g.fillStyle(col);
        g.strokeStyle("#ffffff");
        g.lineWidth(1.8);
        g.beginPath();
        g.moveTo(7.5, 0);
        g.lineTo(-4.5, -5.2);
        g.lineTo(-1.5, 0);
        g.lineTo(-4.5, 5.2);
        g.closePath();
        g.fill();
        g.stroke();
        g.restore();
        const std::string label = hudDistText(dist);
        if (!label.empty()) {
          const double lx = markCx + ux * (edgeR - 17.0);
          const double ly = markCy + uy * (edgeR - 17.0);
          g.save();
          g.font("700 9px system-ui, sans-serif");
          g.textAlign("center");
          g.textBaseline("middle");
          g.lineWidth(2.6);
          g.strokeStyle("rgba(8, 14, 22, 0.94)");
          g.strokeText(label, lx, ly);
          g.fillStyle("#ffffff");
          g.fillText(label, lx, ly);
          g.restore();
        }
        if (!rp.name.empty()) {
          const std::string nm = hudClipName(rp.name, 8);
          const double nx = markCx + ux * std::max(4.0, edgeR - 30.0);
          const double ny = markCy + uy * std::max(4.0, edgeR - 30.0);
          g.save();
          g.font("700 9px system-ui, sans-serif");
          g.textAlign("center");
          g.textBaseline("middle");
          g.lineWidth(2.6);
          g.strokeStyle("rgba(8, 14, 22, 0.94)");
          g.strokeText(nm, nx, ny);
          g.fillStyle(col);
          g.fillText(nm, nx, ny);
          g.restore();
        }
      }
    }
  }
  // the car (off the middle while the map is looked round on)
  g.setTransform(1, 0, 0, 1, 0, 0);
  const double cs = std::cos(s.yaw);
  const double sn = std::sin(s.yaw);
  g.translate(W / 2 + ((s.x - mx) * cs - (s.z - mz) * sn) * scale, cy + ((s.x - mx) * sn + (s.z - mz) * cs) * scale);
  g.scale(Hh / 220, Hh / 220);
  g.fillStyle("#ffcc00");
  g.strokeStyle("#111");
  g.lineWidth(2);
  g.beginPath();
  g.moveTo(0, -11);
  g.lineTo(7, 8);
  g.lineTo(0, 4);
  g.lineTo(-7, 8);
  g.closePath();
  g.fill();
  g.stroke();
}

void Hud::drawSemiAutoRadar(const HudState& s) {
  if (!s.semiAutoState || s.semiAutoState->planPath.empty()) return;
  const SemiAutoState& st = *s.semiAutoState;
  const Ctx2D g = semiAutoRadarCanvas.getContext2D();
  if (!g) return;
  const double W = semiAutoRadarCanvas.width();
  const double H = semiAutoRadarCanvas.height();
  g.setTransform(1, 0, 0, 1, 0, 0);
  g.clearRect(0, 0, W, H);

  // Subtle dark-glass ADAS background grid
  g.fillStyle("rgba(10,16,26,0.90)");
  g.fillRect(0, 0, W, H);
  const double egoX = W * 0.5;
  const double egoY = H - 34.0;
  // Scale: 1 m -> 1.85 px (shows ~58 m ahead, ±36 m width)
  const double pxPerM = 1.95;

  // World -> ego-relative heading-up (fwd = -sin(yaw), -cos(yaw); right = cos(yaw), -sin(yaw))
  const double fx = -std::sin(s.yaw), fz = -std::cos(s.yaw);
  const double rx = std::cos(s.yaw), rz = -std::sin(s.yaw);
  const auto toRadar = [&](double wx, double wz) -> std::array<double, 2> {
    const double dx = wx - s.x;
    const double dz = wz - s.z;
    const double rightM = dx * rx + dz * rz;
    const double fwdM = dx * fx + dz * fz;
    return {egoX + rightM * pxPerM, egoY - fwdM * pxPerM};
  };

  // Faint distance rings (20 m, 40 m)
  g.strokeStyle("rgba(140,175,215,0.14)");
  g.lineWidth(1);
  for (const double rm : {20.0, 40.0}) {
    g.beginPath();
    g.arc(egoX, egoY, rm * pxPerM, M_PI, 2.0 * M_PI);
    g.stroke();
  }

  // Pick live semantic accent color matching the 3D in-world ribbon
  const char* accent = "#22e59b";
  const char* accentFill = "rgba(34,229,155,0.22)";
  if (st.brakeAssist > 0.25 || st.reason == "obstacle" || st.reason == "overspeed") {
    accent = "#ff453a";
    accentFill = "rgba(255,69,58,0.25)";
  } else if (st.brakeAssist > 0.04 || st.reason == "curve" || st.reason == "limit" || st.reason == "edge") {
    accent = "#ffb320";
    accentFill = "rgba(255,179,32,0.24)";
  } else if (st.targetBranch != 0 || st.reason == "turn") {
    accent = "#36b8ff";
    accentFill = "rgba(54,184,255,0.24)";
  }

  // Draw road corridor & left/right lane markings along planned path
  const double halfLane = std::clamp(st.laneWidth * 0.5, 1.2, 2.2);
  if (st.planPath.size() >= 2) {
    // Soft road surface under planned path
    g.strokeStyle("rgba(95,112,134,0.34)");
    g.lineWidth(std::max(10.0, st.laneWidth * pxPerM * 1.15));
    g.lineCap("round");
    g.lineJoin("round");
    g.beginPath();
    for (size_t i = 0; i < st.planPath.size(); i++) {
      const auto p = toRadar(st.planPath[i][0], st.planPath[i][1]);
      if (i == 0) g.moveTo(p[0], p[1]);
      else g.lineTo(p[0], p[1]);
    }
    g.stroke();

    // Alternative straight continuation at forks/exits (muted grey so the chosen exit stands out)
    if (st.altPath.size() >= 2) {
      g.strokeStyle("rgba(155,170,190,0.42)");
      g.lineWidth(3.0);
      g.beginPath();
      for (size_t i = 0; i < st.altPath.size(); i++) {
        const auto p = toRadar(st.altPath[i][0], st.altPath[i][1]);
        if (i == 0) g.moveTo(p[0], p[1]);
        else g.lineTo(p[0], p[1]);
      }
      g.stroke();
    }

    // Left & right lane boundary guides (solid outer edge vs segmented adjacent lane divider)
    for (const int side : {-1, 1}) {
      const bool hasAdj = side < 0 ? st.hasAdjLeft : st.hasAdjRight;
      g.strokeStyle(hasAdj ? "rgba(180,205,235,0.42)" : "rgba(235,242,250,0.68)");
      g.lineWidth(hasAdj ? 1.0 : 1.5);
      for (size_t i = 0; i + 1 < st.planPath.size(); i++) {
        if (hasAdj && (i % 2 == 1)) continue;
        const double x0 = st.planPath[i][0], z0 = st.planPath[i][1];
        const double x1 = st.planPath[i + 1][0], z1 = st.planPath[i + 1][1];
        double tx = x1 - x0, tz = z1 - z0;
        const double l = std::hypot(tx, tz);
        if (l < 1e-4) continue;
        tx /= l;
        tz /= l;
        const double nx = -tz * side * halfLane, nz = tx * side * halfLane;
        const auto a = toRadar(x0 + nx, z0 + nz);
        const auto b = toRadar(x1 + nx, z1 + nz);
        g.beginPath();
        g.moveTo(a[0], a[1]);
        g.lineTo(b[0], b[1]);
        g.stroke();
      }
    }

    // Highlighted glowing planned trajectory ribbon
    g.strokeStyle(accentFill);
    g.lineWidth(std::max(6.0, st.laneWidth * pxPerM * 0.65));
    g.beginPath();
    for (size_t i = 0; i < st.planPath.size(); i++) {
      const auto p = toRadar(st.planPath[i][0], st.planPath[i][1]);
      if (i == 0) g.moveTo(p[0], p[1]);
      else g.lineTo(p[0], p[1]);
    }
    g.stroke();

    g.strokeStyle(accent);
    g.lineWidth(2.6);
    g.beginPath();
    for (size_t i = 0; i < st.planPath.size(); i++) {
      const auto p = toRadar(st.planPath[i][0], st.planPath[i][1]);
      if (i == 0) g.moveTo(p[0], p[1]);
      else g.lineTo(p[0], p[1]);
    }
    g.stroke();

    // Directional arrowhead at tip of visible trajectory (~28 m ahead or end of path)
    const size_t tipIdx = std::min(st.planPath.size() - 1, static_cast<size_t>(11));
    if (tipIdx >= 1) {
      const auto a = toRadar(st.planPath[tipIdx - 1][0], st.planPath[tipIdx - 1][1]);
      const auto b = toRadar(st.planPath[tipIdx][0], st.planPath[tipIdx][1]);
      const double ang = std::atan2(b[1] - a[1], b[0] - a[0]);
      g.fillStyle(accent);
      g.beginPath();
      g.moveTo(b[0] + std::cos(ang) * 5.0, b[1] + std::sin(ang) * 5.0);
      g.lineTo(b[0] + std::cos(ang + 2.4) * 6.0, b[1] + std::sin(ang + 2.4) * 6.0);
      g.lineTo(b[0] + std::cos(ang - 2.4) * 6.0, b[1] + std::sin(ang - 2.4) * 6.0);
      g.closePath();
      g.fill();
    }
  }

  // Detected lead vehicle marker along planned lane
  if (std::isfinite(st.leadGap) && st.leadGap > 1.0 && st.leadGap < 56.0 && !st.planPath.empty()) {
    const size_t li = std::min(st.planPath.size() - 1, static_cast<size_t>(std::lround(st.leadGap / 2.5)));
    const auto lp = toRadar(st.planPath[li][0], st.planPath[li][1]);
    g.fillStyle(st.reason == "obstacle" ? "#ff453a" : "#ffba30");
    g.fillRect(lp[0] - 4.5, lp[1] - 6.0, 9.0, 12.0);
  }

  // Ego car marker at bottom center + subtle steering assist bar
  g.fillStyle("#ffffff");
  g.strokeStyle(accent);
  g.lineWidth(1.5);
  g.fillRect(egoX - 5.0, egoY - 8.5, 10.0, 17.0);
  g.strokeRect(egoX - 5.0, egoY - 8.5, 10.0, 17.0);
  if (std::abs(st.steerAssist) > 0.02) {
    const double barW = std::clamp(st.steerAssist * 34.0, -28.0, 28.0);
    g.fillStyle(accent);
    g.fillRect(barW >= 0 ? egoX : egoX + barW, egoY + 12.0, std::abs(barW), 3.0);
  }

  // Crisp footer strip with turn arrow & target safe speed / status
  g.fillStyle("rgba(6,10,18,0.88)");
  g.fillRect(0, H - 20.0, W, 20.0);
  g.font("700 11px system-ui, sans-serif");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(accent);
  std::string caption = st.targetBranch < 0 ? "↰ " : st.targetBranch > 0 ? "↱ " : "↑ ";
  if (std::isfinite(st.safeSpeed) && st.safeSpeed < 45.0 && (st.brakeAssist > 0.04 || st.reqDecel > 0.7)) {
    caption += std::to_string(static_cast<int>(std::lround(st.safeSpeed * 3.6))) + " km/h";
  } else if (st.reason == "edge") {
    caption += "EDGE";
  } else if (st.reason == "obstacle") {
    caption += "GAP";
  } else if (st.targetBranch != 0) {
    caption += std::to_string(static_cast<int>(std::max<long>(5L, std::lround(st.distToBranch)))) + " m";
  } else {
    caption += st.active ? "LANE" : "READY";
  }
  g.fillText(caption, W * 0.5, H - 10.0);
}

}  // namespace fs
