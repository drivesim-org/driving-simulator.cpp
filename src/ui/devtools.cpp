// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Progressive Engine DevTools): 4-tab in-game developer & resource profiler overlay.
 */
#include "ui/devtools.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "core/js.h"
#include "core/jsonwrite.h"
#include "platform/canvas.h"
#include "platform/plat.h"

#if defined(__linux__)
#include <unistd.h>
#endif

namespace fs {

using dom::El;
using dom::el;

namespace {

constexpr size_t MAX_FRAME_HISTORY = 120;
constexpr size_t TOP_BUCKET_COUNT = 8;

const char* const DEVTOOLS_CSS = R"css(
#devtools-root {
  position: fixed;
  top: 12px;
  right: 12px;
  width: 356px;
  max-height: 88vh;
  overflow-y: auto;
  z-index: 9500;
  background: rgba(9, 14, 22, 0.92);
  color: #e2eaf4;
  border: 1px solid rgba(90, 170, 240, 0.35);
  border-radius: 10px;
  box-shadow: 0 12px 34px rgba(0, 0, 0, 0.55);
  font: 12px/1.35 system-ui, -apple-system, "Segoe UI", sans-serif;
  user-select: none;
}
#devtools-root[hidden] { display: none !important; }
#devtools-root .dt-head {
  display: flex; align-items: center; gap: 6px;
  padding: 8px 10px; border-bottom: 1px solid rgba(90, 170, 240, 0.22);
  background: rgba(16, 26, 42, 0.95); border-radius: 10px 10px 0 0;
}
#devtools-root .dt-title { font-weight: 700; font-size: 12.5px; color: #8fd3ff; flex: 1; }
#devtools-root .dt-fps {
  font-weight: 700; font-size: 11px; padding: 2px 6px; border-radius: 4px;
  background: rgba(40, 180, 120, 0.2); color: #5ce6a3; border: 1px solid rgba(90, 230, 165, 0.35);
}
#devtools-root .dt-fps.warn { background: rgba(240, 170, 30, 0.2); color: #ffc857; border-color: rgba(255, 200, 87, 0.4); }
#devtools-root .dt-fps.bad { background: rgba(240, 60, 60, 0.25); color: #ff7b7b; border-color: rgba(255, 120, 120, 0.45); }
#devtools-root .dt-icon-btn {
  background: rgba(255, 255, 255, 0.08); color: #cfe2f7; border: 1px solid rgba(255, 255, 255, 0.14);
  border-radius: 5px; padding: 2px 6px; font-size: 11px; cursor: pointer;
}
#devtools-root .dt-tabs {
  display: flex; gap: 4px; padding: 6px 8px; border-bottom: 1px solid rgba(90, 170, 240, 0.18);
  background: rgba(12, 20, 32, 0.92);
}
#devtools-root .dt-tab {
  flex: 1; background: rgba(255, 255, 255, 0.05); color: #a9bfd7; border: 1px solid rgba(255, 255, 255, 0.1);
  border-radius: 6px; padding: 4px 6px; font-size: 11px; font-weight: 600; cursor: pointer;
}
#devtools-root .dt-tab.active {
  background: rgba(45, 140, 235, 0.35); color: #ffffff; border-color: rgba(110, 195, 255, 0.7);
}
#devtools-root .dt-body { padding: 8px 10px 10px; }
#devtools-root .dt-page[hidden] { display: none !important; }
#devtools-root.collapsed .dt-tabs,
#devtools-root.collapsed .dt-body { display: none !important; }
#devtools-root .dt-section {
  margin-bottom: 8px; padding: 6px 8px; border-radius: 6px;
  background: rgba(20, 30, 46, 0.72); border: 1px solid rgba(90, 160, 230, 0.16);
}
#devtools-root .dt-sec-title {
  font-size: 10.5px; font-weight: 700; text-transform: uppercase; letter-spacing: 0.06em;
  color: #7fb7eb; margin-bottom: 5px;
}
#devtools-root .dt-line {
  display: flex; justify-content: space-between; align-items: center; gap: 8px; margin: 2px 0; font-size: 11.5px;
}
#devtools-root .dt-k { color: #9db4cc; }
#devtools-root .dt-v { color: #eef6ff; font-weight: 600; font-variant-numeric: tabular-nums; }
#devtools-root .dt-mono { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; font-size: 11px; }
#devtools-root .dt-spark {
  display: block; width: 100%; height: 68px; border-radius: 5px;
  background: #09111b; border: 1px solid rgba(90, 170, 240, 0.22); margin: 4px 0;
}
#devtools-root .dt-bar-row { display: flex; align-items: center; gap: 6px; margin: 3px 0; font-size: 11px; }
#devtools-root .dt-bar-label { width: 54px; color: #9db4cc; }
#devtools-root .dt-bar-track {
  flex: 1; height: 8px; border-radius: 4px; background: rgba(255, 255, 255, 0.08); overflow: hidden;
}
#devtools-root .dt-bar-fill { height: 100%; border-radius: 4px; background: #3ca8ff; }
#devtools-root .dt-bar-val { width: 56px; text-align: right; color: #dcebfa; font-variant-numeric: tabular-nums; }
#devtools-root .dt-check-row {
  display: flex; align-items: center; gap: 6px; padding: 2px 0; font-size: 11.5px; cursor: pointer;
}
#devtools-root .dt-check-row input[type="checkbox"] { margin: 0; accent-color: #42a8ff; }
#devtools-root .dt-btn-row { display: flex; flex-wrap: wrap; gap: 4px; margin: 4px 0; }
#devtools-root .dt-btn {
  background: rgba(255, 255, 255, 0.07); color: #d6e6f7; border: 1px solid rgba(255, 255, 255, 0.14);
  border-radius: 5px; padding: 3px 7px; font-size: 11px; cursor: pointer;
}
#devtools-root .dt-btn.active {
  background: rgba(45, 140, 235, 0.42); color: #ffffff; border-color: rgba(110, 195, 255, 0.8);
}
#devtools-root .dt-btn.primary { background: rgba(30, 130, 230, 0.35); border-color: rgba(90, 180, 255, 0.5); }
#devtools-root .dt-btn.danger { background: rgba(220, 65, 65, 0.28); border-color: rgba(255, 120, 120, 0.45); color: #ffd0d0; }
#devtools-root .dt-slider-row { display: flex; align-items: center; gap: 6px; margin: 4px 0; font-size: 11px; }
#devtools-root .dt-slider-row label { width: 86px; color: #9db4cc; }
#devtools-root .dt-slider-row input[type="range"] { flex: 1; height: 14px; }
#devtools-root .dt-slider-val { width: 44px; text-align: right; color: #eef6ff; font-variant-numeric: tabular-nums; }
#devtools-root .dt-buckets { margin-top: 4px; }
#devtools-root .dt-bucket-row {
  display: grid; grid-template-columns: 1fr auto auto; gap: 6px; font-size: 10.5px; padding: 1.5px 0;
  border-bottom: 1px solid rgba(255, 255, 255, 0.05);
}
#devtools-root .dt-bucket-name { color: #cfe2f7; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
#devtools-root .dt-bucket-num { color: #8ad4ff; font-variant-numeric: tabular-nums; }
#devtools-root .dt-bucket-tri { color: #ffd37a; font-variant-numeric: tabular-nums; width: 54px; text-align: right; }
#devtools-root .dt-status { font-size: 10.5px; color: #5ce6a3; margin-left: 6px; }
)css";

bool styledOnce = false;

void ensureStyled() {
  if (styledOnce) return;
  styledOnce = true;
  const El st = el("style");
  st.textContent(DEVTOOLS_CSS);
  const El head = dom::querySelector("head");
  if (head) head.append(st);
  else dom::document().append(st);
}

void setText(const El& e, const std::string& text) {
  if (e && e.textContent() != text) e.textContent(text);
}

/** Parse range/input numeric value robustly across web and native DOM hosts. */
double readRangeValue(const El& input) {
  const std::string raw = input.value();
  if (!raw.empty()) {
    const double v = jsNumber(raw, false);
    if (std::isfinite(v)) return v;
  }
  const double n = input.valueAsNumber();
  return std::isfinite(n) ? n : 0.0;
}

std::string pct(uint64_t hits, uint64_t misses) {
  const uint64_t total = hits + misses;
  if (total == 0) return "0%";
  const double ratio = static_cast<double>(hits) / static_cast<double>(total) * 100.0;
  char buf[24];
  std::snprintf(buf, sizeof buf, "%.0f%%", ratio);
  return std::string(buf);
}

std::string fmtCount(double v) {
  char buf[32];
  if (std::abs(v) >= 1e6) std::snprintf(buf, sizeof buf, "%.2fM", v / 1e6);
  else if (std::abs(v) >= 1e4) std::snprintf(buf, sizeof buf, "%.1fk", v / 1e3);
  else std::snprintf(buf, sizeof buf, "%.0f", v);
  return std::string(buf);
}

}  // namespace

// ---------------------------------------------------------------------------
// DevToolsHost helpers
// ---------------------------------------------------------------------------

void DevToolsHost::captureFromRenderer(const Renderer& r) {
  calls = r.info.frameCalls();
  mainCalls = r.info.main.calls;
  shadowCalls = r.info.shadow.calls;
  offscreenCalls = r.info.offscreen.calls;
  triangles = r.info.frameTriangles();
  lines = r.info.lines;
  points = r.info.points;
  culled = r.info.culled;
  geometries = r.info.geometries;
  textures = r.info.textures;
  programs = r.info.programs;

  programBinds = r.perfStats.programBinds;
  programSkips = r.perfStats.programSkips;
  vaoBinds = r.perfStats.vaoBinds;
  vaoSkips = r.perfStats.vaoSkips;
  textureBinds = r.perfStats.textureBinds;
  textureSkips = r.perfStats.textureSkips;
  uniformCalls = r.perfStats.uniformCalls;
  uniformSkips = r.perfStats.uniformSkips;
}

// ---------------------------------------------------------------------------
// DevToolsPanel
// ---------------------------------------------------------------------------

DevToolsPanel::DevToolsPanel(const El& parent) {
  ensureStyled();

  // Sparkline canvas (owned Canvas wrapper around DOM canvas element)
  sparkCanvas_ = Canvas(280, 68);
  sparkCanvasEl_ = sparkCanvas_.el();
  sparkCanvasEl_.className("dt-spark");
  sparkCanvasEl_.width(280);
  sparkCanvasEl_.height(68);
  sparkCtx_ = sparkCanvas_.getContext2D();

  // Root container
  root_ = el("div");
  root_.id("devtools-root");
  root_.hidden(true);
  root_.style("position", "fixed");
  root_.style("top", "12px");
  root_.style("right", "12px");
  root_.style("width", "356px");
  root_.style("zIndex", "9500");

  // Header
  header_ = el("div", "dt-head");
  titleEl_ = el("span", "dt-title", "DevTools");
  fpsBadge_ = el("span", "dt-fps dt-mono", "-- FPS");
  collapseBtn_ = el("button", "dt-icon-btn", "-");
  collapseBtn_.type("button");
  collapseBtn_.title("Collapse / Expand");
  collapseBtn_.onclick([this] { setCollapsed(!collapsed_); });
  closeBtn_ = el("button", "dt-icon-btn", "x");
  closeBtn_.type("button");
  closeBtn_.title("Close (F11)");
  closeBtn_.onclick([this] { setOpen(false); });
  header_.append(titleEl_, fpsBadge_, collapseBtn_, closeBtn_);

  // Tabs bar
  tabsBar_ = el("div", "dt-tabs");
  const char* const tabNames[4] = {"Profiler", "Hitboxes", "Lighting", "Kill-Switches"};
  for (int i = 0; i < 4; i++) {
    El b = el("button", "dt-tab", tabNames[i]);
    b.type("button");
    b.dataset("tab", std::to_string(i));
    b.onclick([this, i] { setTab(i); });
    tabButtons_.push_back(b);
    tabsBar_.append(b);
  }

  // Body + 4 pages
  body_ = el("div", "dt-body");
  for (int i = 0; i < 4; i++) {
    El p = el("div", "dt-page");
    p.dataset("page", std::to_string(i));
    p.hidden(i != 0);
    tabPages_.push_back(p);
    body_.append(p);
  }

  // =========================================================================
  // TAB 1 — Profiler & Resources
  // =========================================================================
  {
    El& page = tabPages_[0];

    // Live summary strip
    El topSec = el("div", "dt-section");
    El topHead = el("div", "dt-sec-title", "Frame Timing & Sparkline (120f)");
    El lineFps = el("div", "dt-line");
    lineFps.append(el("span", "dt-k", "FPS / Frame"));
    statFps_ = el("span", "dt-v dt-mono", "-- / -- ms");
    lineFps.append(statFps_);
    El lineStats = el("div", "dt-line");
    lineStats.append(el("span", "dt-k", "min / avg / p99"));
    statMinAvgP99_ = el("span", "dt-v dt-mono", "-- / -- / -- ms");
    lineStats.append(statMinAvgP99_);
    topSec.append(topHead, lineFps, lineStats, sparkCanvasEl_);
    page.append(topSec);

    // Per-pass CPU timing bars
    El passSec = el("div", "dt-section");
    passSec.append(el("div", "dt-sec-title", "Per-Pass CPU Timing"));
    barSim_ = makeMetricBar(passSec, "sim", "#3ca8ff");
    barVisuals_ = makeMetricBar(passSec, "visuals", "#5ad4b8");
    barScene_ = makeMetricBar(passSec, "scene", "#9d7cff");
    barMirrors_ = makeMetricBar(passSec, "mirrors", "#ffb84a");
    barRender_ = makeMetricBar(passSec, "render", "#ff6b8a");
    barOther_ = makeMetricBar(passSec, "other", "#93a8bd");
    barTotal_ = makeMetricBar(passSec, "total", "#62e2ff");
    page.append(passSec);

    // GPU / Renderer resources
    El gpuSec = el("div", "dt-section");
    gpuSec.append(el("div", "dt-sec-title", "GPU & Renderer Resources"));
    El gCalls = el("div", "dt-line");
    gCalls.append(el("span", "dt-k", "Draw Calls (main/shadow/off)"));
    statCalls_ = el("span", "dt-v dt-mono", "0 (0/0/0)");
    gCalls.append(statCalls_);
    El gTris = el("div", "dt-line");
    gTris.append(el("span", "dt-k", "Triangles / Lines"));
    statTris_ = el("span", "dt-v dt-mono", "0 / 0");
    gTris.append(statTris_);
    gpuSummaryEl_ = el("div", "dt-line");
    gpuSummaryEl_.append(el("span", "dt-k", "Geometry / Textures / Programs"), el("span", "dt-v dt-mono", "0 / 0 / 0"));
    gpuDetailEl_ = el("div", "dt-line");
    gpuDetailEl_.append(el("span", "dt-k", "Culled / Points"), el("span", "dt-v dt-mono", "0 / 0"));
    cacheSummaryEl_ = el("div", "dt-line dt-mono");
    cacheSummaryEl_.style("flexWrap", "wrap");
    cacheSummaryEl_.style("color", "#8ab6df");
    cacheSummaryEl_.textContent("Cache skips: prog 0% · VAO 0% · tex 0% · uni 0%");
    gpuSec.append(gCalls, gTris, gpuSummaryEl_, gpuDetailEl_, cacheSummaryEl_);

    // Top-8 byName buckets
    El bktTitle = el("div", "dt-sec-title", "Top 8 Draw Buckets (byName)");
    bktTitle.style("marginTop", "6px");
    El bktHead = el("div", "dt-bucket-row");
    bktHead.append(el("span", "dt-k", "Bucket"), el("span", "dt-k", "Calls"), el("span", "dt-k", "Tris"));
    bucketsEl_ = el("div", "dt-buckets");
    bucketsEl_.append(bktHead);
    gpuSec.append(bktTitle, bucketsEl_);
    page.append(gpuSec);

    // World & Memory
    El worldSec = el("div", "dt-section");
    worldSec.append(el("div", "dt-sec-title", "World & Memory"));
    worldCountsEl_ = el("div", "dt-line dt-mono", "tiles 0 · landmarks 0 · traffic 0 · peds 0 · rail 0");
    memoryEl_ = el("div", "dt-line");
    memoryEl_.append(el("span", "dt-k", "Process RSS"), el("span", "dt-v dt-mono", "n/a"));
    El btnRow = el("div", "dt-btn-row");
    copyJsonBtn_ = el("button", "dt-btn primary", "Copy JSON Snapshot");
    copyJsonBtn_.type("button");
    copyJsonBtn_.onclick([this] {
      clipSnapshot();
      if (!lastSnapshot_.empty()) plat::copyText(lastSnapshot_);
      setText(copyStatusEl_, "Captured (" + std::to_string(lastSnapshot_.size()) + " B)");
    });
    copyStatusEl_ = el("span", "dt-status", "");
    btnRow.append(copyJsonBtn_, copyStatusEl_);
    worldSec.append(worldCountsEl_, memoryEl_, btnRow);
    page.append(worldSec);
  }

  // =========================================================================
  // TAB 2 — Hitboxes & Physics 3D
  // =========================================================================
  {
    El& page = tabPages_[1];
    El sec = el("div", "dt-section");
    sec.append(el("div", "dt-sec-title", "3D Debug Draw Layers"));
    rowDbgMaster_ = makeCheckRow(sec, "dbgMaster", "Enable 3D Debug Draw", toggles_.dbgMaster, [this](bool v) {
      toggles_.dbgMaster = v;
      refreshTab2Dom();
    });
    rowDbgVehicle_ = makeCheckRow(sec, "dbgVehicleObb", "Vehicle OBB & Wheels", toggles_.dbgVehicleObb, [this](bool v) {
      toggles_.dbgVehicleObb = v;
      refreshTab2Dom();
    });
    rowDbgJBeam_ = makeCheckRow(sec, "dbgJBeam", "JBeam Stress Cage", toggles_.dbgJBeam, [this](bool v) {
      toggles_.dbgJBeam = v;
      refreshTab2Dom();
    });
    rowDbgTraffic_ = makeCheckRow(sec, "dbgTraffic", "Traffic Hitboxes", toggles_.dbgTraffic, [this](bool v) {
      toggles_.dbgTraffic = v;
      refreshTab2Dom();
    });
    rowDbgPeds_ = makeCheckRow(sec, "dbgPedestrians", "Pedestrian Cylinders", toggles_.dbgPedestrians, [this](bool v) {
      toggles_.dbgPedestrians = v;
      refreshTab2Dom();
    });
    rowDbgScenery_ = makeCheckRow(sec, "dbgScenery", "Scenery Colliders", toggles_.dbgScenery, [this](bool v) {
      toggles_.dbgScenery = v;
      refreshTab2Dom();
    });
    rowDbgRoads_ = makeCheckRow(sec, "dbgRoadLines", "Road / Track Lines", toggles_.dbgRoadLines, [this](bool v) {
      toggles_.dbgRoadLines = v;
      refreshTab2Dom();
    });
    rowDbgSun_ = makeCheckRow(sec, "dbgSunLight", "Sun Light Direction", toggles_.dbgSunLight, [this](bool v) {
      toggles_.dbgSunLight = v;
      refreshTab2Dom();
    });
    rowDbgXray_ = makeCheckRow(sec, "dbgXray", "X-Ray Through Walls (no depthTest)", toggles_.dbgXray, [this](bool v) {
      toggles_.dbgXray = v;
      refreshTab2Dom();
    });
    dbgStatsEl_ = el("div", "dt-line dt-mono");
    dbgStatsEl_.style("marginTop", "6px");
    dbgStatsEl_.style("color", "#8ab6df");
    sec.append(dbgStatsEl_);
    page.append(sec);
  }

  // =========================================================================
  // TAB 3 — Lighting, Shaders & Textures
  // =========================================================================
  {
    El& page = tabPages_[2];

    El modeSec = el("div", "dt-section");
    modeSec.append(el("div", "dt-sec-title", "Render Debug Mode"));
    El modeRow = el("div", "dt-btn-row");
    struct ModeDef {
      RenderDebugMode mode;
      const char* label;
      const char* key;
    };
    const ModeDef modes[] = {
        {RenderDebugMode::Off, "Lit", "off"},
        {RenderDebugMode::Wireframe, "Wireframe", "wireframe"},
        {RenderDebugMode::UnlitAlbedo, "Unlit Albedo", "unlit"},
        {RenderDebugMode::Normals, "Normals", "normals"},
        {RenderDebugMode::RoughnessMetal, "Roughness/Metal", "roughmetal"},
        {RenderDebugMode::Depth, "Depth", "depth"},
        {RenderDebugMode::Overdraw, "Overdraw", "overdraw"},
    };
    for (const auto& md : modes) {
      El btn = el("button", "dt-btn", md.label);
      btn.type("button");
      btn.dataset("mode", md.key);
      btn.onclick([this, m = md.mode] {
        toggles_.debugMode = m;
        for (const ModeBtn& mb : modeButtons_) mb.btn.toggleClass("active", mb.mode == toggles_.debugMode);
      });
      modeButtons_.push_back({md.mode, btn});
      modeRow.append(btn);
    }
    modeSec.append(modeRow);
    page.append(modeSec);

    El chkSec = el("div", "dt-section");
    chkSec.append(el("div", "dt-sec-title", "Lighting & Maps"));
    rowShadows_ = makeCheckRow(chkSec, "shadows", "Shadows", toggles_.shadows, [this](bool v) { toggles_.shadows = v; });
    rowFog_ = makeCheckRow(chkSec, "fog", "Fog", toggles_.fog, [this](bool v) { toggles_.fog = v; });
    rowToneMap_ = makeCheckRow(chkSec, "toneMapping", "Tone Mapping", toggles_.toneMapping, [this](bool v) { toggles_.toneMapping = v; });
    rowNormalMaps_ = makeCheckRow(chkSec, "normalMaps", "Normal Maps", toggles_.normalMaps, [this](bool v) { toggles_.normalMaps = v; });
    rowFlatLight_ = makeCheckRow(chkSec, "flatLighting", "Flat Lighting", toggles_.flatLighting, [this](bool v) { toggles_.flatLighting = v; });
    page.append(chkSec);

    El sliderSec = el("div", "dt-section");
    sliderSec.append(el("div", "dt-sec-title", "Exposure, Resolution & Sun"));

    // Exposure slider (0.2..2.5)
    {
      El row = el("div", "dt-slider-row");
      row.append(el("label", "", "Exposure"));
      exposureSlider_ = el("input");
      exposureSlider_.type("range");
      exposureSlider_.dataset("key", "exposure");
      exposureSlider_.set("min", "0.2");
      exposureSlider_.set("max", "2.5");
      exposureSlider_.set("step", "0.05");
      exposureSlider_.value(jsStr(toggles_.exposure));
      exposureVal_ = el("span", "dt-slider-val", fmt(toggles_.exposure, 2));
      exposureSlider_.oninput([this] {
        toggles_.exposure = std::clamp(readRangeValue(exposureSlider_), 0.2, 2.5);
        setText(exposureVal_, fmt(toggles_.exposure, 2));
      });
      row.append(exposureSlider_, exposureVal_);
      sliderSec.append(row);
    }

    // Render Scale slider (0.25..1.5)
    {
      El row = el("div", "dt-slider-row");
      row.append(el("label", "", "Render Scale"));
      renderScaleSlider_ = el("input");
      renderScaleSlider_.type("range");
      renderScaleSlider_.dataset("key", "renderScale");
      renderScaleSlider_.set("min", "0.25");
      renderScaleSlider_.set("max", "1.5");
      renderScaleSlider_.set("step", "0.05");
      renderScaleSlider_.value(jsStr(toggles_.renderScale));
      renderScaleVal_ = el("span", "dt-slider-val", fmt(toggles_.renderScale, 2));
      renderScaleSlider_.oninput([this] {
        toggles_.renderScale = std::clamp(readRangeValue(renderScaleSlider_), 0.25, 1.5);
        setText(renderScaleVal_, fmt(toggles_.renderScale, 2));
        if (onRenderScaleChanged) onRenderScaleChanged(toggles_.renderScale);
      });
      row.append(renderScaleSlider_, renderScaleVal_);
      sliderSec.append(row);
    }

    // Sun Elevation slider (-5..85) + Auto reset
    {
      El row = el("div", "dt-slider-row");
      row.append(el("label", "", "Sun Elevation"));
      sunElevSlider_ = el("input");
      sunElevSlider_.type("range");
      sunElevSlider_.dataset("key", "sunElevation");
      sunElevSlider_.set("min", "-5");
      sunElevSlider_.set("max", "85");
      sunElevSlider_.set("step", "1");
      sunElevSlider_.value(jsStr(toggles_.sunElevationDeg));
      sunElevVal_ = el("span", "dt-slider-val", fmt(toggles_.sunElevationDeg, 0) + "\xC2\xB0");
      sunAutoBtn_ = el("button", "dt-btn", "Auto");
      sunAutoBtn_.type("button");
      sunAutoBtn_.dataset("key", "sunAuto");
      sunAutoBtn_.onclick([this] {
        toggles_.sunAuto = true;
        if (onSunAutoChanged) onSunAutoChanged(true);
        if (onSunChanged) onSunChanged(toggles_.sunElevationDeg, toggles_.sunAzimuthDeg);
      });
      sunAutoBtn_.toggleClass("active", toggles_.sunAuto);
      sunElevSlider_.oninput([this] {
        toggles_.sunElevationDeg = std::clamp(readRangeValue(sunElevSlider_), -5.0, 85.0);
        toggles_.sunAuto = false;
        sunAutoBtn_.toggleClass("active", false);
        setText(sunElevVal_, fmt(toggles_.sunElevationDeg, 0) + "\xC2\xB0");
        if (onSunAutoChanged) onSunAutoChanged(false);
        if (onSunChanged) onSunChanged(toggles_.sunElevationDeg, toggles_.sunAzimuthDeg);
      });
      row.append(sunElevSlider_, sunElevVal_, sunAutoBtn_);
      sliderSec.append(row);
    }

    // Sun Azimuth slider (0..360)
    {
      El row = el("div", "dt-slider-row");
      row.append(el("label", "", "Sun Azimuth"));
      sunAzimSlider_ = el("input");
      sunAzimSlider_.type("range");
      sunAzimSlider_.dataset("key", "sunAzimuth");
      sunAzimSlider_.set("min", "0");
      sunAzimSlider_.set("max", "360");
      sunAzimSlider_.set("step", "1");
      sunAzimSlider_.value(jsStr(toggles_.sunAzimuthDeg));
      sunAzimVal_ = el("span", "dt-slider-val", fmt(toggles_.sunAzimuthDeg, 0) + "\xC2\xB0");
      sunAzimSlider_.oninput([this] {
        toggles_.sunAzimuthDeg = std::clamp(readRangeValue(sunAzimSlider_), 0.0, 360.0);
        toggles_.sunAuto = false;
        sunAutoBtn_.toggleClass("active", false);
        setText(sunAzimVal_, fmt(toggles_.sunAzimuthDeg, 0) + "\xC2\xB0");
        if (onSunAutoChanged) onSunAutoChanged(false);
        if (onSunChanged) onSunChanged(toggles_.sunElevationDeg, toggles_.sunAzimuthDeg);
      });
      row.append(sunAzimSlider_, sunAzimVal_);
      sliderSec.append(row);
    }
    page.append(sliderSec);
  }

  // =========================================================================
  // TAB 4 — Subsystem Kill-Switches (Logic & Render)
  // =========================================================================
  {
    El& page = tabPages_[3];

    // Render kill-switches
    El rSec = el("div", "dt-section");
    rSec.append(el("div", "dt-sec-title", "Render Kill-Switches"));
    auto addRenderCheck = [this, &rSec](const char* key, const char* label, bool* ptr) {
      renderChecks_.push_back({ptr, makeCheckRow(rSec, key, label, *ptr, [this, ptr](bool v) {
                               *ptr = v;
                               refreshTab4Dom();
                             })});
    };
    addRenderCheck("renderTerrain", "Terrain / Tiles", &toggles_.renderTerrain);
    addRenderCheck("renderLandmarks", "Landmarks (GLB)", &toggles_.renderLandmarks);
    addRenderCheck("renderProps", "Props & Signs", &toggles_.renderProps);
    addRenderCheck("renderTrees", "Trees", &toggles_.renderTrees);
    addRenderCheck("renderGrass", "Grass", &toggles_.renderGrass);
    addRenderCheck("renderTrafficVehicles", "Traffic Vehicles", &toggles_.renderTrafficVehicles);
    addRenderCheck("renderPedestrians", "Pedestrians", &toggles_.renderPedestrians);
    addRenderCheck("renderRail", "Rail / Trams", &toggles_.renderRail);
    addRenderCheck("renderSkyWeather", "Sky & Weather", &toggles_.renderSkyWeather);
    addRenderCheck("renderMirrors", "Mirrors", &toggles_.renderMirrors);
    addRenderCheck("renderFarTerrain", "Far Terrain", &toggles_.renderFarTerrain);
    addRenderCheck("renderFx", "Particles / FX", &toggles_.renderFx);
    page.append(rSec);

    // Logic / Sim kill-switches
    El sSec = el("div", "dt-section");
    sSec.append(el("div", "dt-sec-title", "Logic & Simulation Kill-Switches"));
    auto addSimCheck = [this, &sSec](const char* key, const char* label, bool* ptr) {
      simChecks_.push_back({ptr, makeCheckRow(sSec, key, label, *ptr, [this, ptr](bool v) {
                             *ptr = v;
                             refreshTab4Dom();
                           })});
    };
    addSimCheck("simVehiclePhysics", "Vehicle Physics", &toggles_.simVehiclePhysics);
    addSimCheck("simTraffic", "Traffic AI", &toggles_.simTraffic);
    addSimCheck("simPedestrians", "Pedestrian AI", &toggles_.simPedestrians);
    addSimCheck("simRail", "Rail / Tram Sim", &toggles_.simRail);
    addSimCheck("simSignals", "Traffic Signals", &toggles_.simSignals);
    addSimCheck("simRules", "Rules & Violations", &toggles_.simRules);
    addSimCheck("simJBeam", "JBeam & Damage", &toggles_.simJBeam);
    addSimCheck("simAudio", "Audio", &toggles_.simAudio);

    // Step +1 Frame
    El stepRow = el("div", "dt-btn-row");
    stepRow.style("marginTop", "6px");
    stepBtn_ = el("button", "dt-btn primary", "Step +1 Frame");
    stepBtn_.type("button");
    stepBtn_.dataset("key", "stepFrame");
    stepBtn_.onclick([this] {
      singleStepPending_ = true;
      singleStepCount_++;
      refreshTab4Dom();
    });
    stepBadge_ = el("span", "dt-status dt-mono", "steps: 0");
    stepRow.append(stepBtn_, stepBadge_);
    sSec.append(stepRow);

    // Time Scale pills
    El tsTitle = el("div", "dt-sec-title", "Time Scale");
    tsTitle.style("marginTop", "6px");
    sSec.append(tsTitle);
    El tsRow = el("div", "dt-btn-row");
    struct ScaleDef {
      double scale;
      const char* label;
    };
    const ScaleDef scales[] = {{0.1, "0.1x"}, {0.25, "0.25x"}, {0.5, "0.5x"}, {1.0, "1x"}, {2.0, "2x"}};
    for (const auto& sd : scales) {
      El b = el("button", "dt-btn dt-scale-pill", sd.label);
      b.type("button");
      b.dataset("scale", jsStr(sd.scale));
      b.onclick([this, sc = sd.scale] {
        toggles_.timeScale = sc;
        for (const ScalePill& sp : timeScalePills_) sp.btn.toggleClass("active", std::abs(sp.scale - toggles_.timeScale) < 1e-6);
        refreshTab4Dom();
      });
      timeScalePills_.push_back({sd.scale, b});
      tsRow.append(b);
    }
    sSec.append(tsRow);

    // Reset All
    El resetRow = el("div", "dt-btn-row");
    resetRow.style("marginTop", "6px");
    resetAllBtn_ = el("button", "dt-btn danger", "Reset All");
    resetAllBtn_.type("button");
    resetAllBtn_.dataset("key", "resetAll");
    resetAllBtn_.onclick([this] {
      resetAll();
      if (onResetAll) onResetAll();
    });
    resetRow.append(resetAllBtn_);
    sSec.append(resetRow);
    page.append(sSec);
  }

  root_.append(header_, tabsBar_, body_);
  parent.append(root_);

  syncControlsFromToggles();
  syncTabVisibility();
  refreshTab2Dom();
  refreshTab4Dom();

  // F11 hotkey
  keyDownId_ = dom::window().on("keydown", [this](dom::Event& e) {
    if (e.code == "F11") {
      e.preventDefault();
      toggle();
    }
  });
}

DevToolsPanel::~DevToolsPanel() {
  if (keyDownId_) {
    dom::window().off("keydown", keyDownId_);
    keyDownId_ = 0;
  }
}

void DevToolsPanel::setOpen(bool on) {
  open_ = on;
  root_.hidden(!open_);
  forceDomDirty_ = true;
  if (open_) refreshTab2Dom();
}

void DevToolsPanel::setCollapsed(bool collapsed) {
  collapsed_ = collapsed;
  root_.toggleClass("collapsed", collapsed_);
  collapseBtn_.textContent(collapsed_ ? "+" : "-");
}

void DevToolsPanel::setTab(int tab) {
  activeTab_ = std::clamp(tab, 0, 3);
  syncTabVisibility();
  forceDomDirty_ = true;
}

void DevToolsPanel::syncTabVisibility() {
  for (int i = 0; i < 4; i++) {
    tabButtons_[static_cast<size_t>(i)].toggleClass("active", i == activeTab_);
    tabPages_[static_cast<size_t>(i)].hidden(i != activeTab_);
  }
}

void DevToolsPanel::syncControlsFromToggles() {
  // Tab 2
  rowDbgMaster_.box.checked(toggles_.dbgMaster);
  rowDbgVehicle_.box.checked(toggles_.dbgVehicleObb);
  rowDbgJBeam_.box.checked(toggles_.dbgJBeam);
  rowDbgTraffic_.box.checked(toggles_.dbgTraffic);
  rowDbgPeds_.box.checked(toggles_.dbgPedestrians);
  rowDbgScenery_.box.checked(toggles_.dbgScenery);
  rowDbgRoads_.box.checked(toggles_.dbgRoadLines);
  rowDbgSun_.box.checked(toggles_.dbgSunLight);
  rowDbgXray_.box.checked(toggles_.dbgXray);

  // Tab 3
  for (const ModeBtn& mb : modeButtons_) mb.btn.toggleClass("active", mb.mode == toggles_.debugMode);
  rowShadows_.box.checked(toggles_.shadows);
  rowFog_.box.checked(toggles_.fog);
  rowToneMap_.box.checked(toggles_.toneMapping);
  rowNormalMaps_.box.checked(toggles_.normalMaps);
  rowFlatLight_.box.checked(toggles_.flatLighting);

  exposureSlider_.value(jsStr(toggles_.exposure));
  setText(exposureVal_, fmt(toggles_.exposure, 2));
  renderScaleSlider_.value(jsStr(toggles_.renderScale));
  setText(renderScaleVal_, fmt(toggles_.renderScale, 2));
  sunElevSlider_.value(jsStr(toggles_.sunElevationDeg));
  setText(sunElevVal_, fmt(toggles_.sunElevationDeg, 0) + "\xC2\xB0");
  sunAutoBtn_.toggleClass("active", toggles_.sunAuto);
  sunAzimSlider_.value(jsStr(toggles_.sunAzimuthDeg));
  setText(sunAzimVal_, fmt(toggles_.sunAzimuthDeg, 0) + "\xC2\xB0");

  // Tab 4
  for (auto& [ptr, row] : renderChecks_) row.box.checked(*ptr);
  for (auto& [ptr, row] : simChecks_) row.box.checked(*ptr);
  for (const ScalePill& sp : timeScalePills_) sp.btn.toggleClass("active", std::abs(sp.scale - toggles_.timeScale) < 1e-6);
  refreshTab4Dom();
}

void DevToolsPanel::resetAll() {
  toggles_.resetToDefaults();
  singleStepPending_ = false;
  singleStepCount_ = 0;
  copyStatusEl_.textContent("");
  syncControlsFromToggles();
  refreshTab2Dom();
  refreshTab4Dom();
  forceDomDirty_ = true;
}

bool DevToolsPanel::consumeSingleStep() {
  if (!singleStepPending_) return false;
  singleStepPending_ = false;
  return true;
}

void DevToolsPanel::syncRenderer(Renderer& renderer) {
  renderer.debug = toggles_.renderDebugFlags();
  renderer.toneMapping = toggles_.toneMapping;
  renderer.toneMappingExposure = toggles_.exposure;
  renderer.shadowMap.enabled = toggles_.shadows;
}

void DevToolsPanel::update(const DevToolsHost& hostIn, double now, bool force) {
  DevToolsHost host = hostIn;
  if (host.rssMb < 0.0) host.rssMb = readProcessRssMb();
  lastRssMb_ = host.rssMb;

  // Record rolling 120-frame history (only finite positive frame intervals)
  const double sampleMs = host.frameMs > 0.0 && std::isfinite(host.frameMs)
                              ? host.frameMs
                              : (host.fps > 0.01 ? 1000.0 / host.fps : 0.0);
  if (sampleMs > 0.0) {
    frameHistory_.push_back(sampleMs);
    if (frameHistory_.size() > MAX_FRAME_HISTORY) frameHistory_.erase(frameHistory_.begin());
    std::vector<double> sorted = frameHistory_;
    std::sort(sorted.begin(), sorted.end());
    sparkMinMs_ = sorted.front();
    sparkP99Ms_ = sorted[std::min(sorted.size() - 1, static_cast<size_t>(std::floor(0.99 * static_cast<double>(sorted.size() - 1))))];
    double sum = 0.0;
    for (double v : sorted) sum += v;
    sparkAvgMs_ = sum / static_cast<double>(sorted.size());
  }

  // Top-8 buckets sorted by draw calls descending, then triangles descending
  topBuckets_ = host.byName;
  std::sort(topBuckets_.begin(), topBuckets_.end(), [](const DevToolsHost::Bucket& a, const DevToolsHost::Bucket& b) {
    if (a.calls != b.calls) return a.calls > b.calls;
    if (a.triangles != b.triangles) return a.triangles > b.triangles;
    return a.name < b.name;
  });
  if (topBuckets_.size() > TOP_BUCKET_COUNT) topBuckets_.resize(TOP_BUCKET_COUNT);

  lastSnapshot_ = buildSnapshotJson(host);

  // Repaint sparkline & DOM when open
  if (!open_) return;

  // Update header FPS badge every frame (cheap text check)
  setText(fpsBadge_, fmt(host.fps, 0) + " FPS");
  fpsBadge_.toggleClass("warn", host.fps > 0.0 && host.fps < 50.0 && host.fps >= 28.0);
  fpsBadge_.toggleClass("bad", host.fps > 0.0 && host.fps < 28.0);

  // Throttle detailed DOM updates unless force or tab switch
  const bool due = force || forceDomDirty_ || (now - lastDomAt_ >= 0.2);
  if (!due) return;
  lastDomAt_ = now;
  forceDomDirty_ = false;

  refreshProfilerDom(host);
  if (now - lastSparkAt_ >= 0.08 || force) {
    lastSparkAt_ = now;
    drawSparkline();
  }
}

void DevToolsPanel::refreshProfilerDom(const DevToolsHost& host) {
  setText(statFps_, fmt(host.fps, 1) + " / " + fmt(host.frameMs, 2) + " ms");
  setText(statMinAvgP99_, frameHistory_.empty() ? "-- / -- / -- ms"
                                                : fmt(sparkMinMs_, 1) + " / " + fmt(sparkAvgMs_, 1) + " / " + fmt(sparkP99Ms_, 1) + " ms");

  // Per-pass CPU timing bars scaled to max(33.3 ms, total)
  const double denom = std::max(33.3, std::max(host.totalMs, 1.0));
  auto setBar = [&](const MetricPair& m, double ms, const char* unit) {
    const double r = std::clamp(ms / denom, 0.0, 1.0);
    m.barFill.style("width", fmt(r * 100.0, 1) + "%");
    setText(m.text, fmt(ms, 2) + unit);
  };
  setBar(barSim_, host.simMs, " ms");
  setBar(barVisuals_, host.visualsMs, " ms");
  setBar(barScene_, host.sceneMs, " ms");
  setBar(barMirrors_, host.mirrorsMs, " ms");
  setBar(barRender_, host.renderMs, " ms");
  setBar(barOther_, host.otherMs, " ms");
  setBar(barTotal_, host.totalMs, " ms");

  // GPU / Renderer resource rows
  setText(statCalls_, std::to_string(host.calls) + " (" + std::to_string(host.mainCalls) + "/" + std::to_string(host.shadowCalls) + "/" +
                           std::to_string(host.offscreenCalls) + ")");
  setText(statTris_, fmtCount(host.triangles) + " / " + fmtCount(host.lines));

  // Geometry / Textures / Programs line (2nd child is value)
  setText(gpuSummaryEl_.child(1), std::to_string(host.geometries) + " / " + std::to_string(host.textures) + " / " + std::to_string(host.programs));
  setText(gpuDetailEl_.child(1), fmtCount(host.culled) + " / " + fmtCount(host.points));

  setText(cacheSummaryEl_, "Cache skips: prog " + pct(host.programSkips, host.programBinds) + " · VAO " + pct(host.vaoSkips, host.vaoBinds) +
                               " · tex " + pct(host.textureSkips, host.textureBinds) + " · uni " + pct(host.uniformSkips, host.uniformCalls));

  // Top-8 buckets DOM rows (index 0 is the header row inside bucketsEl_)
  const size_t wantRows = topBuckets_.empty() ? 1 : topBuckets_.size();
  while (bucketsEl_.childElementCount() < static_cast<int>(1 + wantRows)) {
    El row = el("div", "dt-bucket-row");
    row.append(el("span", "dt-bucket-name"), el("span", "dt-bucket-num"), el("span", "dt-bucket-tri"));
    bucketsEl_.append(row);
    bucketRows_.push_back(row);
  }
  while (bucketRows_.size() > wantRows) {
    bucketRows_.back().remove();
    bucketRows_.pop_back();
  }
  if (topBuckets_.empty()) {
    setText(bucketRows_[0].child(0), "(no buckets)");
    setText(bucketRows_[0].child(1), "0");
    setText(bucketRows_[0].child(2), "0");
  } else {
    for (size_t i = 0; i < topBuckets_.size(); i++) {
      const auto& b = topBuckets_[i];
      setText(bucketRows_[i].child(0), b.name);
      setText(bucketRows_[i].child(1), std::to_string(b.calls));
      setText(bucketRows_[i].child(2), fmtCount(b.triangles));
    }
  }

  // World & Memory
  setText(worldCountsEl_, "tiles " + std::to_string(host.tilesLoaded) + " · landmarks " + std::to_string(host.landmarksLoaded) + " · traffic " +
                              std::to_string(host.trafficCars) + " · peds " + std::to_string(host.pedestrians) + " · rail " +
                              std::to_string(host.railVehicles));
  setText(memoryEl_.child(1), host.rssMb >= 0.0 ? fmt(host.rssMb, 1) + " MB" : "n/a");
}

void DevToolsPanel::refreshTab2Dom() {
  const DebugDrawFlags f = toggles_.debugDrawFlags();
  if (f.master) {
    int active = (f.vehicleObb ? 1 : 0) + (f.jBeam ? 1 : 0) + (f.traffic ? 1 : 0) + (f.pedestrians ? 1 : 0) + (f.scenery ? 1 : 0) +
                 (f.roadLines ? 1 : 0) + (f.sunLight ? 1 : 0);
    setText(dbgStatsEl_, std::string("Active layers: ") + std::to_string(active) + (f.xray ? " (X-Ray)" : ""));
  } else {
    setText(dbgStatsEl_, "3D debug draw paused (0 draw calls)");
  }
}

void DevToolsPanel::refreshTab4Dom() {
  int disabledRender = 0;
  for (const auto& [ptr, row] : renderChecks_) {
    if (!*ptr) disabledRender++;
  }
  int disabledSim = 0;
  for (const auto& [ptr, row] : simChecks_) {
    if (!*ptr) disabledSim++;
  }
  setText(stepBadge_, "steps: " + std::to_string(singleStepCount_) + " · off R:" + std::to_string(disabledRender) + " S:" + std::to_string(disabledSim));
  stepBtn_.toggleClass("primary", !toggles_.simVehiclePhysics);
}

void DevToolsPanel::drawSparkline() {
  if (!sparkCtx_) return;
  const int W = 280, H = 68;
  const double padL = 4.0, padR = 4.0, padT = 6.0, padB = 4.0;
  const double plotW = W - padL - padR;
  const double plotH = H - padT - padB;
  const double maxScaleMs = 60.0;   // fixed 0..60 ms vertical scale

  sparkCtx_.fillStyle("#09111b");
  sparkCtx_.fillRect(0, 0, W, H);

  // Target horizontal lines: 16.6 ms (green) and 33.3 ms (amber)
  auto yFor = [&](double ms) { return padT + plotH * (1.0 - std::clamp(ms / maxScaleMs, 0.0, 1.0)); };
  const double y60 = yFor(16.6);
  const double y30 = yFor(33.3);

  sparkCtx_.strokeStyle("#1f6c4a");
  sparkCtx_.lineWidth(1.0);
  sparkCtx_.beginPath();
  sparkCtx_.moveTo(padL, y60);
  sparkCtx_.lineTo(W - padR, y60);
  sparkCtx_.stroke();

  sparkCtx_.strokeStyle("#7c5b1a");
  sparkCtx_.beginPath();
  sparkCtx_.moveTo(padL, y30);
  sparkCtx_.lineTo(W - padR, y30);
  sparkCtx_.stroke();

  if (!frameHistory_.empty()) {
    const size_t n = frameHistory_.size();
    const double barW = std::max(1.0, plotW / static_cast<double>(MAX_FRAME_HISTORY));
    for (size_t i = 0; i < n; i++) {
      const double ms = frameHistory_[i];
      const double frac = std::clamp(ms / maxScaleMs, 0.02, 1.0);
      const double bh = plotH * frac;
      const double x = padL + plotW - static_cast<double>(n - i) * barW;
      const double y = padT + plotH - bh;
      if (ms <= 18.0) sparkCtx_.fillStyle("#38d98d");
      else if (ms <= 35.0) sparkCtx_.fillStyle("#ffc247");
      else sparkCtx_.fillStyle("#ff5468");
      sparkCtx_.fillRect(x, y, std::max(1.0, barW - 0.4), bh);
    }
  }
  sparkDrawCalls_++;
}

std::string DevToolsPanel::buildSnapshotJson(const DevToolsHost& host) const {
  JsonOut o;
  o.beginObject();
  o.key("fps");
  o.number(host.fps);
  o.key("frameMs");
  o.number(host.frameMs);
  o.key("timingMs");
  o.beginObject();
  o.key("sim");
  o.number(host.simMs);
  o.key("visuals");
  o.number(host.visualsMs);
  o.key("scene");
  o.number(host.sceneMs);
  o.key("mirrors");
  o.number(host.mirrorsMs);
  o.key("render");
  o.number(host.renderMs);
  o.key("other");
  o.number(host.otherMs);
  o.key("total");
  o.number(host.totalMs);
  o.key("min");
  o.number(sparkMinMs_);
  o.key("avg");
  o.number(sparkAvgMs_);
  o.key("p99");
  o.number(sparkP99Ms_);
  o.endObject();
  o.key("gpu");
  o.beginObject();
  o.key("calls");
  o.number(host.calls);
  o.key("mainCalls");
  o.number(host.mainCalls);
  o.key("shadowCalls");
  o.number(host.shadowCalls);
  o.key("offscreenCalls");
  o.number(host.offscreenCalls);
  o.key("triangles");
  o.number(host.triangles);
  o.key("lines");
  o.number(host.lines);
  o.key("culled");
  o.number(host.culled);
  o.key("geometries");
  o.number(host.geometries);
  o.key("textures");
  o.number(host.textures);
  o.key("programs");
  o.number(host.programs);
  o.key("cacheSkipsPct");
  o.beginObject();
  auto ratio = [](uint64_t skips, uint64_t binds) -> double {
    const uint64_t t = skips + binds;
    return t > 0 ? static_cast<double>(skips) / static_cast<double>(t) * 100.0 : 0.0;
  };
  o.key("program");
  o.number(ratio(host.programSkips, host.programBinds));
  o.key("vao");
  o.number(ratio(host.vaoSkips, host.vaoBinds));
  o.key("texture");
  o.number(ratio(host.textureSkips, host.textureBinds));
  o.key("uniform");
  o.number(ratio(host.uniformSkips, host.uniformCalls));
  o.endObject();
  o.endObject();
  o.key("world");
  o.beginObject();
  o.key("tiles");
  o.number(host.tilesLoaded);
  o.key("landmarks");
  o.number(host.landmarksLoaded);
  o.key("traffic");
  o.number(host.trafficCars);
  o.key("pedestrians");
  o.number(host.pedestrians);
  o.key("rail");
  o.number(host.railVehicles);
  o.key("rssMb");
  o.number(lastRssMb_);
  o.endObject();
  o.key("byName");
  o.beginArray();
  for (const auto& b : topBuckets_) {
    o.beginObject();
    o.key("name");
    o.string(b.name);
    o.key("calls");
    o.number(b.calls);
    o.key("triangles");
    o.number(b.triangles);
    o.endObject();
  }
  o.endArray();
  o.key("toggles");
  o.beginObject();
  o.key("debugMode");
  o.number(static_cast<int>(toggles_.debugMode));
  o.key("dbgMaster");
  o.boolean(toggles_.dbgMaster);
  o.key("shadows");
  o.boolean(toggles_.shadows);
  o.key("fog");
  o.boolean(toggles_.fog);
  o.key("toneMapping");
  o.boolean(toggles_.toneMapping);
  o.key("normalMaps");
  o.boolean(toggles_.normalMaps);
  o.key("flatLighting");
  o.boolean(toggles_.flatLighting);
  o.key("timeScale");
  o.number(toggles_.timeScale);
  o.endObject();
  o.endObject();
  return o.text();
}

void DevToolsPanel::clipSnapshot() {
  if (lastSnapshot_.empty()) {
    DevToolsHost emptyHost;
    emptyHost.rssMb = lastRssMb_;
    lastSnapshot_ = buildSnapshotJson(emptyHost);
  }
}

// ---------------------------------------------------------------------------
// DOM builders & formatting
// ---------------------------------------------------------------------------

dom::El DevToolsPanel::makeLabel(const std::string& text, const char* cls) { return el("span", cls, text); }

DevToolsPanel::CheckRow DevToolsPanel::makeCheckRow(const El& parent, const std::string& key, const std::string& labelText, bool checked,
                                                    std::function<void(bool)> onChange) {
  El row = el("label", "dt-check-row");
  El box = el("input", "dt-check");
  box.type("checkbox");
  box.dataset("key", key);
  box.checked(checked);
  El lbl = el("span", "", labelText);
  row.append(box, lbl);
  parent.append(row);
  box.onchange([box, onChange = std::move(onChange)] { onChange(box.checked()); });
  return CheckRow{box, lbl, box};
}

DevToolsPanel::MetricPair DevToolsPanel::makeMetricBar(const El& parent, const std::string& label, const std::string& color) {
  El row = el("div", "dt-bar-row");
  El lbl = el("span", "dt-bar-label", label);
  El track = el("div", "dt-bar-track");
  El fill = el("div", "dt-bar-fill");
  fill.style("background", color);
  fill.style("width", "0%");
  track.append(fill);
  El val = el("span", "dt-bar-val", "0.00 ms");
  row.append(lbl, track, val);
  parent.append(row);
  return MetricPair{val, fill, val};
}

std::string DevToolsPanel::fmt(double v, int digits) {
  if (!std::isfinite(v)) return "--";
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.*f", digits, v);
  return std::string(buf);
}

double DevToolsPanel::readProcessRssMb() {
#if defined(__linux__)
  std::FILE* f = std::fopen("/proc/self/statm", "r");
  if (!f) return -1.0;
  long sizePages = 0, residentPages = 0;
  const int n = std::fscanf(f, "%ld %ld", &sizePages, &residentPages);
  std::fclose(f);
  (void)sizePages;
  if (n < 2 || residentPages <= 0) return -1.0;
  const long pageSize = sysconf(_SC_PAGESIZE);
  if (pageSize <= 0) return -1.0;
  return (static_cast<double>(residentPages) * static_cast<double>(pageSize)) / (1024.0 * 1024.0);
#else
  return -1.0;
#endif
}

}  // namespace fs
