// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/crashinspector.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace fs {

using dom::El;
using dom::el;

namespace {

int pctInt(double v01) { return static_cast<int>(std::lround(std::clamp(v01, 0.0, 1.0) * 100.0)); }

std::string lerpHex(int r0, int g0, int b0, int r1, int g1, int b1, double t) {
  const double u = std::clamp(t, 0.0, 1.0);
  const int r = static_cast<int>(std::lround(r0 + (r1 - r0) * u));
  const int g = static_cast<int>(std::lround(g0 + (g1 - g0) * u));
  const int b = static_cast<int>(std::lround(b0 + (b1 - b0) * u));
  char buf[16];
  std::snprintf(buf, sizeof buf, "#%02x%02x%02x", std::clamp(r, 0, 255), std::clamp(g, 0, 255), std::clamp(b, 0, 255));
  return std::string(buf);
}

void setText(const El& node, const std::string& text) {
  if (node && node.textContent() != text) node.textContent(text);
}

std::string panelStyle() {
  return "position:absolute;right:14px;bottom:14px;width:min(440px,calc(100vw - 28px));"
         "max-height:calc(100vh - 28px);display:flex;flex-direction:column;gap:8px;"
         "padding:10px 12px;border-radius:14px;background:rgba(11,17,26,0.92);"
         "border:1px solid rgba(94,148,212,0.34);color:#e9f1fa;font-size:12px;"
         "box-shadow:0 14px 40px rgba(0,0,0,0.62);backdrop-filter:blur(8px);"
         "pointer-events:auto;overflow:hidden;z-index:20;";
}

std::string btnStyle(bool active = false) {
  return active ? "background:#2b7de9;color:#fff;border:1px solid #59a6ff;border-radius:6px;"
                  "padding:3px 7px;font-size:11px;font-weight:600;cursor:pointer;"
                : "background:rgba(255,255,255,0.06);color:#d6e4f5;border:1px solid rgba(130,168,214,0.28);"
                  "border-radius:6px;padding:3px 7px;font-size:11px;cursor:pointer;";
}

}  // namespace

std::string CrashInspectorPanel::colorForIntegrity(double integrity01) {
  const double i = std::clamp(integrity01, 0.0, 1.0);
  if (i >= 0.65) {
    // Amber-green -> Emerald green
    return lerpHex(236, 184, 38, 52, 211, 122, (i - 0.65) / 0.35);
  }
  if (i >= 0.30) {
    // Red-orange -> Amber
    return lerpHex(244, 86, 54, 236, 184, 38, (i - 0.30) / 0.35);
  }
  // Deep red -> bright crimson
  return lerpHex(198, 34, 34, 244, 86, 54, i / 0.30);
}

std::string CrashInspectorPanel::formatTimeMs(double sec, double baseSec) {
  const double rel = sec - baseSec;
  char buf[64];
  const long ms = static_cast<long>(std::llround(rel * 1000.0));
  const long msAbs = static_cast<long>(std::llround(sec * 1000.0));
  if (std::abs(baseSec) < 1e-6) {
    std::snprintf(buf, sizeof buf, "t = %+.3f s / %+ld ms", rel, msAbs);
  } else {
    std::snprintf(buf, sizeof buf, "t = %+.3f s (%ld ms)", rel, ms);
  }
  return std::string(buf);
}

CrashInspectorPanel::CrashInspectorPanel(const El& panelParent, CrashInspectorSession* session,
                                         std::function<std::string()> langFn)
    : parent_(panelParent), session_(session), lang_(std::move(langFn)) {
  buildDom();
  if (parent_) {
    parent_.append(root_);
  }
  refresh();
}

CrashInspectorPanel::~CrashInspectorPanel() {
  if (root_) root_.remove();
}

void CrashInspectorPanel::bindSession(CrashInspectorSession* session) {
  session_ = session;
  lastEventLogKey_.clear();
  lastMarkerCount_ = 999999;
  lastMarkerFrames_ = 999999;
  refresh();
}

void CrashInspectorPanel::buildDom() {
  root_ = el("div", "crash-inspector-panel");
  root_.id("crashInspectorPanel");
  root_.setAttribute("style", panelStyle());
  root_.hidden(true);

  // 1. Header bar
  El header = el("div", "ci-head");
  header.setAttribute("style", "display:flex;align-items:center;justify-content:space-between;gap:8px;");
  El titleWrap = el("div", "ci-title-wrap");
  titleWrap.setAttribute("style", "display:flex;align-items:baseline;gap:8px;min-width:0;");
  El title = el("b", "ci-title", "CRASH INSPECTOR");
  title.setAttribute("style", "font-size:13px;letter-spacing:0.06em;color:#7cc0ff;white-space:nowrap;");
  speedBadge_ = el("span", "ci-speed-badge", "0.10x");
  speedBadge_.setAttribute("style", "font-size:11px;color:#9fb9d6;background:rgba(255,255,255,0.06);"
                                    "padding:1px 6px;border-radius:5px;font-variant-numeric:tabular-nums;");
  titleWrap.append(title, speedBadge_);

  closeBtn_ = el("button", "ci-close", "Close (F5)");
  closeBtn_.type("button");
  closeBtn_.setAttribute("data-action", "close");
  closeBtn_.setAttribute("style", btnStyle(false));
  closeBtn_.onclick([this] {
    setOpen(false);
    if (onClose) onClose();
  });
  header.append(titleWrap, closeBtn_);

  // 2. Transport controls + speed pills
  El transport = el("div", "ci-transport");
  transport.setAttribute("style", "display:flex;align-items:center;justify-content:space-between;gap:6px;flex-wrap:wrap;");
  El btns = el("div", "ci-transport-btns");
  btns.setAttribute("style", "display:flex;align-items:center;gap:4px;");

  startBtn_ = el("button", "ci-btn ci-start", "|<");
  startBtn_.type("button");
  startBtn_.title("Jump to start (frame 0)");
  startBtn_.setAttribute("data-action", "start");
  startBtn_.setAttribute("style", btnStyle(false));
  startBtn_.onclick([this] {
    if (!session_) return;
    session_->goToStart();
    applySessionAction(true);
  });

  prevBtn_ = el("button", "ci-btn ci-prev", "<");
  prevBtn_.type("button");
  prevBtn_.title("Previous frame (-1)");
  prevBtn_.setAttribute("data-action", "prev");
  prevBtn_.setAttribute("style", btnStyle(false));
  prevBtn_.onclick([this] {
    if (!session_) return;
    session_->stepFrame(-1);
    applySessionAction(true);
  });

  playBtn_ = el("button", "ci-btn ci-play", "\xE2\x96\xB6");
  playBtn_.type("button");
  playBtn_.title("Play / Pause timeline");
  playBtn_.setAttribute("data-action", "play");
  playBtn_.setAttribute("style", btnStyle(true));
  playBtn_.onclick([this] {
    if (!session_) return;
    session_->setPlaying(!session_->isPlaying());
    applySessionAction(false);
  });

  nextBtn_ = el("button", "ci-btn ci-next", ">");
  nextBtn_.type("button");
  nextBtn_.title("Next frame (+1)");
  nextBtn_.setAttribute("data-action", "next");
  nextBtn_.setAttribute("style", btnStyle(false));
  nextBtn_.onclick([this] {
    if (!session_) return;
    session_->stepFrame(+1);
    applySessionAction(true);
  });

  endBtn_ = el("button", "ci-btn ci-end", ">|");
  endBtn_.type("button");
  endBtn_.title("Jump to end (last recorded frame)");
  endBtn_.setAttribute("data-action", "end");
  endBtn_.setAttribute("style", btnStyle(false));
  endBtn_.onclick([this] {
    if (!session_) return;
    session_->goToEnd();
    applySessionAction(true);
  });
  btns.append(startBtn_, prevBtn_, playBtn_, nextBtn_, endBtn_);

  El speeds = el("div", "ci-speeds");
  speeds.setAttribute("style", "display:flex;align-items:center;gap:3px;");
  for (double spd : CrashInspectorSession::playbackSpeedPills()) {
    char label[24];
    if (spd == 0.05) std::snprintf(label, sizeof label, "0.05x");
    else if (spd == 0.1) std::snprintf(label, sizeof label, "0.1x");
    else if (spd == 0.25) std::snprintf(label, sizeof label, "0.25x");
    else if (spd == 0.5) std::snprintf(label, sizeof label, "0.5x");
    else std::snprintf(label, sizeof label, "1x");
    El sp = el("button", "ci-speed-btn", label);
    sp.type("button");
    sp.dataset("speed", label);
    sp.setAttribute("style", btnStyle(false));
    sp.onclick([this, spd] {
      if (!session_) return;
      session_->setPlaybackSpeed(spd);
      applySessionAction(false);
    });
    speedPills_.push_back({spd, sp});
    speeds.append(sp);
  }
  transport.append(btns, speeds);

  // 3. Timeline range slider + event markers + millisecond clock
  El timelineBox = el("div", "ci-timeline-box");
  timelineBox.setAttribute("style", "display:flex;flex-direction:column;gap:4px;");
  El topRow = el("div", "ci-timeline-top");
  topRow.setAttribute("style", "display:flex;align-items:center;justify-content:space-between;gap:8px;");
  timeEl_ = el("span", "ci-time-readout", "t = +0.000 s / +0 ms");
  timeEl_.setAttribute("style", "font-variant-numeric:tabular-nums;color:#cfe4fa;font-weight:600;font-size:12px;");
  El frameLbl = el("span", "ci-frame-readout", "frame 0 / 0");
  frameLbl.id("crashInspectorFrameReadout");
  frameLbl.setAttribute("style", "font-variant-numeric:tabular-nums;color:#8ea8c6;font-size:11px;");
  timeEl_.setAttribute("data-frame-label-node", "1");
  topRow.append(timeEl_, frameLbl);
  // Store frameLbl reference indirectly via data lookup in renderTimeAndSlider
  topRow.dataset("frameLabelHost", "1");

  El trackWrap = el("div", "ci-track-wrap");
  trackWrap.setAttribute("style", "position:relative;height:28px;display:flex;align-items:center;");
  trackLine_ = el("div", "ci-track-line");
  trackLine_.setAttribute("style", "position:absolute;left:0;right:0;top:13px;height:3px;border-radius:2px;"
                                   "background:rgba(255,255,255,0.16);pointer-events:none;");
  markersHost_ = el("div", "ci-markers");
  markersHost_.setAttribute("style", "position:absolute;left:0;right:0;top:0;height:28px;pointer-events:none;");
  slider_ = el("input", "ci-slider");
  slider_.id("crashInspectorSlider");
  slider_.type("range");
  slider_.set("min", "0");
  slider_.set("max", "0");
  slider_.set("step", "1");
  slider_.value("0");
  slider_.setAttribute("data-control", "scrubber");
  slider_.setAttribute("aria-label", "Crash inspector frame timeline");
  slider_.setAttribute("style", "position:relative;z-index:2;width:100%;margin:0;accent-color:#3b9eff;height:28px;"
                                "background:transparent;cursor:pointer;");
  auto onScrub = [this] {
    if (!session_) return;
    const int f = static_cast<int>(std::lround(slider_.valueAsNumber()));
    session_->scrubToFrame(f);
    applySessionAction(true);
  };
  slider_.oninput(onScrub);
  slider_.onchange(onScrub);
  trackWrap.append(trackLine_, markersHost_, slider_);
  timelineBox.append(topRow, trackWrap);

  // 4. Component selector grid with live integrity % bars
  El compGrid = el("div", "ci-components");
  compGrid.id("crashInspectorComponents");
  compGrid.setAttribute("style", "display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:4px;"
                                 "max-height:118px;overflow-y:auto;padding-right:2px;");
  for (const CrashComponentInfo& info : CrashInspectorSession::componentCatalog()) {
    El pill = el("button", "ci-comp-pill");
    pill.type("button");
    pill.dataset("component", info.key);
    pill.dataset("componentId", std::to_string(static_cast<int>(info.id)));
    pill.setAttribute("style", "display:flex;flex-direction:column;gap:2px;padding:4px 6px;"
                               "border-radius:6px;background:rgba(255,255,255,0.045);"
                               "border:1px solid rgba(126,162,204,0.20);color:#dce9f8;"
                               "cursor:pointer;text-align:left;min-width:0;");
    El row = el("div", "ci-comp-row");
    row.setAttribute("style", "display:flex;justify-content:space-between;align-items:center;gap:4px;");
    El lbl = el("span", "", info.label);
    lbl.setAttribute("style", "font-size:11px;font-weight:500;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;");
    El pct = el("span", "ci-comp-pct", "100%");
    pct.setAttribute("style", "font-size:10.5px;font-weight:700;font-variant-numeric:tabular-nums;color:#34d37a;");
    row.append(lbl, pct);
    El bar = el("div", "ci-comp-bar");
    bar.setAttribute("style", "height:3px;background:rgba(255,255,255,0.10);border-radius:2px;overflow:hidden;");
    El fill = el("div", "ci-comp-bar-fill");
    fill.setAttribute("style", "height:100%;width:100%;background:#34d37a;");
    bar.append(fill);
    pill.append(row, bar);
    pill.onclick([this, id = info.id] {
      if (!session_) return;
      session_->selectComponent(id);
      applySessionAction(true);
    });
    compPills_.push_back({info.id, pill, fill, pct});
    compGrid.append(pill);
  }

  // 5. View toggles row
  El toggles = el("div", "ci-toggles");
  toggles.setAttribute("style", "display:flex;align-items:center;gap:6px;flex-wrap:wrap;");
  xrayBtn_ = el("button", "ci-toggle ci-toggle-xray", "X-Ray Shell");
  xrayBtn_.type("button");
  xrayBtn_.dataset("toggle", "xray");
  xrayBtn_.setAttribute("style", btnStyle(true));
  xrayBtn_.onclick([this] {
    if (!session_) return;
    session_->toggleXrayShell();
    applySessionAction(true);
  });
  cageBtn_ = el("button", "ci-toggle ci-toggle-cage", "JBeam Stress Cage");
  cageBtn_.type("button");
  cageBtn_.dataset("toggle", "jbeam_cage");
  cageBtn_.setAttribute("style", btnStyle(true));
  cageBtn_.onclick([this] {
    if (!session_) return;
    session_->toggleShowJBeamCage();
    applySessionAction(true);
  });
  focusBtn_ = el("button", "ci-toggle ci-toggle-focus", "Focus Component Camera");
  focusBtn_.type("button");
  focusBtn_.dataset("toggle", "focus_camera");
  focusBtn_.setAttribute("style", btnStyle(true));
  focusBtn_.onclick([this] {
    if (!session_) return;
    session_->toggleFocusCamera();
    applySessionAction(false);
  });
  toggles.append(xrayBtn_, cageBtn_, focusBtn_);

  // 6. Live component telemetry card
  telemetryEl_ = el("div", "ci-telemetry");
  telemetryEl_.id("crashInspectorTelemetry");
  telemetryEl_.setAttribute("style", "background:rgba(255,255,255,0.045);border:1px solid rgba(126,162,204,0.22);"
                                     "border-radius:8px;padding:6px 8px;display:flex;flex-direction:column;gap:4px;");
  El tHead = el("div", "ci-telemetry-head");
  tHead.setAttribute("style", "display:flex;justify-content:space-between;align-items:center;gap:6px;");
  telemetryTitleEl_ = el("b", "ci-telemetry-title", "Whole Car");
  telemetryTitleEl_.setAttribute("style", "font-size:12px;color:#eef5ff;");
  telemetryStatusEl_ = el("span", "ci-telemetry-status", "Intact");
  telemetryStatusEl_.setAttribute("style", "font-size:10.5px;font-weight:700;padding:1px 6px;border-radius:4px;"
                                           "background:rgba(52,211,122,0.18);color:#52e395;");
  tHead.append(telemetryTitleEl_, telemetryStatusEl_);
  telemetryBodyEl_ = el("div", "ci-telemetry-body");
  telemetryBodyEl_.setAttribute("style", "display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:3px 8px;font-size:11px;");
  telemetryEl_.append(tHead, telemetryBodyEl_);

  // 7. Scrollable millisecond damage event log
  El logWrap = el("div", "ci-event-log-wrap");
  logWrap.setAttribute("style", "display:flex;flex-direction:column;gap:3px;min-height:54px;");
  El logTitle = el("div", "ci-event-log-title", "IMPACT / DAMAGE EVENT LOG");
  logTitle.setAttribute("style", "font-size:10px;letter-spacing:0.06em;color:#7d9bbd;font-weight:700;");
  eventLogEl_ = el("div", "ci-event-log");
  eventLogEl_.id("crashInspectorEventLog");
  eventLogEl_.setAttribute("style", "display:flex;flex-direction:column;gap:2px;max-height:86px;overflow-y:auto;"
                                    "padding:4px 6px;border-radius:6px;background:rgba(5,10,17,0.72);"
                                    "border:1px solid rgba(110,150,198,0.20);font-size:11px;");
  logWrap.append(logTitle, eventLogEl_);

  root_.append(header, transport, timelineBox, compGrid, toggles, telemetryEl_, logWrap);
}

void CrashInspectorPanel::setOpen(bool open) {
  open_ = open;
  if (!root_) return;
  root_.hidden(!open_);
  if (open_) {
    if (session_ && !session_->isInspecting() && !session_->empty()) {
      session_->enterInspectMode();
    }
    refresh();
  } else if (session_ && session_->isInspecting()) {
    session_->exitInspectMode();
  }
}

void CrashInspectorPanel::applySessionAction(bool resyncRig) {
  if (!session_) return;
  if (resyncRig && session_->isInspecting()) {
    session_->applyPlayheadToRig();
  }
  refresh();
}

void CrashInspectorPanel::update(double dtSec) {
  if (!open_ || !session_) return;
  if (session_->isPlaying()) {
    session_->stepPlayback(dtSec);
  }
  refresh();
}

void CrashInspectorPanel::refresh() {
  if (!session_) return;
  renderTimeAndSlider();
  renderMarkers();
  renderPlayButton();
  renderTogglesAndSpeed();
  renderComponentPills();
  renderTelemetry();
  renderEventLog();
}

void CrashInspectorPanel::renderTimeAndSlider() {
  if (!session_) return;
  const int count = static_cast<int>(session_->frameCount());
  const int maxIdx = std::max(0, count - 1);
  slider_.set("max", std::to_string(maxIdx));
  const int curIdx = std::clamp(session_->playhead(), 0, maxIdx);
  slider_.value(std::to_string(curIdx));

  const double base = session_->empty() ? 0.0 : session_->frameAt(0).timeSec;
  const double curT = session_->empty() ? 0.0 : session_->currentTimeSec();
  setText(timeEl_, formatTimeMs(curT, base));

  // Update sibling frame readout node if present.
  if (El top = timeEl_.parentElement()) {
    if (El fr = top.querySelector(".ci-frame-readout")) {
      setText(fr, "frame " + std::to_string(count > 0 ? curIdx : 0) + " / " + std::to_string(count > 0 ? maxIdx : 0) +
                       "  (" + std::to_string(count) + " rec)");
    }
  }
  // Move subtle progress overlay on track line using gradient.
  if (trackLine_ && maxIdx > 0) {
    const int pct = static_cast<int>(std::lround((static_cast<double>(curIdx) / maxIdx) * 100.0));
    trackLine_.style("background", "linear-gradient(90deg, #3b9eff " + std::to_string(pct) + "%, rgba(255,255,255,0.16) " +
                                       std::to_string(pct) + "%)");
  }
}

void CrashInspectorPanel::renderMarkers() {
  if (!session_) return;
  const size_t fCount = session_->frameCount();
  const size_t eCount = session_->events().size();
  const double t0 = fCount > 0 ? session_->frameAt(0).timeSec : 0.0;
  const double t1 = fCount > 0 ? session_->frameAt(fCount - 1).timeSec : 0.0;
  if (fCount == lastMarkerFrames_ && eCount == lastMarkerCount_ &&
      std::abs(t0 - lastMarkerT0_) < 1e-9 && std::abs(t1 - lastMarkerT1_) < 1e-9)
    return;
  lastMarkerFrames_ = fCount;
  lastMarkerCount_ = eCount;
  lastMarkerT0_ = t0;
  lastMarkerT1_ = t1;

  markersHost_.replaceChildren();
  markerEls_.clear();
  if (fCount == 0) return;

  const double span = std::max(1e-4, t1 - t0);

  for (const CrashEvent& ev : session_->events()) {
    const double frac = std::clamp((ev.timeSec - t0) / span, 0.0, 1.0);
    El m = el("button", "ci-marker ci-marker-" + std::string(CrashInspectorSession::severityKey(ev.severity)));
    m.type("button");
    const char* col = ev.severity == CrashEventSeverity::Critical ? "#ff4b3a"
                      : (ev.severity == CrashEventSeverity::Warning ? "#f5b82e" : "#5ab8ff");
    m.title(formatTimeMs(ev.timeSec, t0) + " — " + ev.description);
    m.setAttribute("aria-label", ev.description);
    m.setAttribute("data-event-time", std::to_string(ev.timeSec));
    const int pctPos = static_cast<int>(std::lround(frac * 1000.0));
    m.style("position", "absolute");
    m.style("left", std::to_string(frac * 100.0) + "%");
    m.style("top", "2px");
    m.style("width", "10px");
    m.style("height", "10px");
    m.style("margin-left", "-5px");
    m.style("padding", "0");
    m.style("border", "0");
    m.style("border-radius", "50%");
    m.style("background", col);
    m.style("box-shadow", "0 0 0 1px rgba(0,0,0,0.65)");
    m.style("pointer-events", "auto");
    m.style("cursor", "pointer");
    m.style("z-index", "3");
    m.dataset("pos", std::to_string(pctPos));
    const double at = ev.timeSec;
    m.onclick([this, at] {
      if (!session_) return;
      session_->scrubToTime(at);
      applySessionAction(true);
    });
    markersHost_.append(m);
    markerEls_.push_back(m);
  }
}

void CrashInspectorPanel::renderPlayButton() {
  if (!session_) return;
  const bool playing = session_->isPlaying();
  setText(playBtn_, playing ? "\xE2\x8F\xB8" : "\xE2\x96\xB6");
  playBtn_.style("background", playing ? "#1e8b52" : "#2b7de9");
}

void CrashInspectorPanel::renderTogglesAndSpeed() {
  if (!session_) return;
  xrayBtn_.setAttribute("style", btnStyle(session_->xrayShell()));
  xrayBtn_.setAttribute("aria-pressed", session_->xrayShell() ? "true" : "false");
  cageBtn_.setAttribute("style", btnStyle(session_->showJBeamCage()));
  cageBtn_.setAttribute("aria-pressed", session_->showJBeamCage() ? "true" : "false");
  focusBtn_.setAttribute("style", btnStyle(session_->focusCamera()));
  focusBtn_.setAttribute("aria-pressed", session_->focusCamera() ? "true" : "false");

  char spdBuf[24];
  const double spd = session_->playbackSpeed();
  if (spd == 0.05) std::snprintf(spdBuf, sizeof spdBuf, "0.05x");
  else if (spd == 0.1) std::snprintf(spdBuf, sizeof spdBuf, "0.1x");
  else if (spd == 0.25) std::snprintf(spdBuf, sizeof spdBuf, "0.25x");
  else if (spd == 0.5) std::snprintf(spdBuf, sizeof spdBuf, "0.5x");
  else std::snprintf(spdBuf, sizeof spdBuf, "%.2gx", spd);
  setText(speedBadge_, spdBuf);

  for (SpeedPill& sp : speedPills_) {
    sp.btn.setAttribute("style", btnStyle(std::abs(sp.speed - spd) < 1e-4));
    sp.btn.setAttribute("aria-pressed", std::abs(sp.speed - spd) < 1e-4 ? "true" : "false");
  }
}

void CrashInspectorPanel::renderComponentPills() {
  if (!session_) return;
  const CrashComponentId sel = session_->selectedComponent();
  for (CompPill& cp : compPills_) {
    const CrashComponentAnalysis an = session_->analyzeCurrent(cp.id);
    const std::string col = colorForIntegrity(an.integrity01);
    const bool isSel = (cp.id == sel);
    cp.btn.setAttribute("style",
                        std::string(isSel ? "background:rgba(43,125,233,0.28);border:1px solid #59a6ff;"
                                          : "background:rgba(255,255,255,0.045);border:1px solid rgba(126,162,204,0.20);") +
                            "display:flex;flex-direction:column;gap:2px;padding:4px 6px;border-radius:6px;"
                            "color:#dce9f8;cursor:pointer;text-align:left;min-width:0;");
    cp.btn.setAttribute("aria-pressed", isSel ? "true" : "false");
    setText(cp.pctLabel, std::to_string(pctInt(an.integrity01)) + "%");
    cp.pctLabel.style("color", col);
    cp.barFill.style("width", std::to_string(pctInt(an.integrity01)) + "%");
    cp.barFill.style("background", col);
  }
}

void CrashInspectorPanel::renderTelemetry() {
  if (!session_) return;
  const CrashComponentAnalysis an = session_->analyzeCurrentSelected();
  setText(telemetryTitleEl_, an.componentName);

  const std::string col = colorForIntegrity(an.integrity01);
  setText(telemetryStatusEl_, an.statusLabel + " · " + std::to_string(pctInt(an.integrity01)) + "%");
  telemetryStatusEl_.style("color", col);
  telemetryStatusEl_.style("background", "rgba(0,0,0,0.35)");

  telemetryBodyEl_.replaceChildren();
  auto addCell = [&](const std::string& label, const std::string& value) {
    El cell = el("div", "ci-metric-cell");
    cell.setAttribute("style", "display:flex;justify-content:space-between;gap:4px;min-width:0;");
    El lb = el("span", "ci-metric-lbl", label);
    lb.setAttribute("style", "color:#89a4c4;font-size:10.5px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;");
    El val = el("span", "ci-metric-val", value);
    val.setAttribute("style", "color:#e8f2ff;font-weight:600;font-size:10.5px;font-variant-numeric:tabular-nums;white-space:nowrap;");
    cell.append(lb, val);
    telemetryBodyEl_.append(cell);
  };
  addCell("Deformation", std::to_string(static_cast<long>(std::lround(an.deformationMm))) + " mm");
  addCell("Beams B / B", std::to_string(an.brokenBeams) + " / " + std::to_string(an.buckledBeams));
  for (const auto& kv : an.metrics) {
    addCell(kv.first, kv.second);
  }
}

void CrashInspectorPanel::renderEventLog() {
  if (!session_) return;
  const auto& evs = session_->events();
  const double base = session_->empty() ? 0.0 : session_->frameAt(0).timeSec;
  const int curIdx = session_->playhead();
  const double curTime = session_->empty() ? 0.0 : session_->currentTimeSec();
  std::ostringstream keyStream;
  keyStream << evs.size() << '|' << (curIdx >= 0 ? static_cast<int>(std::llround(curTime * 1000.0)) : -1);
  const std::string key = keyStream.str();
  if (key == lastEventLogKey_) return;
  lastEventLogKey_ = key;

  eventLogEl_.replaceChildren();
  if (evs.empty()) {
    El empty = el("div", "ci-event-empty", "No impact events recorded yet.");
    empty.setAttribute("style", "color:#738aa6;font-style:italic;font-size:11px;padding:2px;");
    eventLogEl_.append(empty);
    return;
  }
  for (const CrashEvent& ev : evs) {
    const bool reached = ev.timeSec <= curTime + 1e-4;
    const std::string col = ev.severity == CrashEventSeverity::Critical ? "#ff6352"
                            : (ev.severity == CrashEventSeverity::Warning ? "#f6c13d" : "#79c1ff");
    El row = el("button", "ci-event-row ci-event-" + std::string(CrashInspectorSession::severityKey(ev.severity)));
    row.type("button");
    row.setAttribute("data-event-time", std::to_string(ev.timeSec));
    row.setAttribute("style", "display:flex;align-items:center;gap:6px;width:100%;padding:2px 4px;"
                              "border:0;border-radius:4px;background:transparent;color:#dce8f6;"
                              "text-align:left;cursor:pointer;font-size:11px;");
    if (!reached) row.style("opacity", "0.48");
    const long ms = static_cast<long>(std::llround((ev.timeSec - base) * 1000.0));
    char tBuf[24];
    std::snprintf(tBuf, sizeof tBuf, "%+ld ms", ms);
    El tm = el("span", "ci-event-time", tBuf);
    tm.setAttribute("style", "color:#8fb6e0;font-variant-numeric:tabular-nums;min-width:54px;font-weight:600;");
    El dot = el("span", "ci-event-dot");
    dot.setAttribute("style", "width:6px;height:6px;border-radius:50%;background:" + col + ";flex:none;");
    El desc = el("span", "ci-event-desc", ev.description);
    desc.setAttribute("style", "overflow:hidden;text-overflow:ellipsis;white-space:nowrap;flex:1;color:" + col + ";");
    row.append(tm, dot, desc);
    const double at = ev.timeSec;
    row.onclick([this, at] {
      if (!session_) return;
      session_->scrubToTime(at);
      applySessionAction(true);
    });
    eventLogEl_.append(row);
  }
}

}  // namespace fs
