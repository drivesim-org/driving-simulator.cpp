// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Progressive Engine DevTools): 4-tab in-game developer & resource profiler overlay.
 *
 * Tabs:
 *  1. Profiler & Resources: live FPS, 120-frame sparkline <canvas> (16.6/33.3 ms targets,
 *     min/avg/p99 ms), per-pass CPU timing bars (sim/visuals/scene/mirrors/render/other/total),
 *     GPU counters (main/shadow/offscreen draw calls, triangles, lines, culled, geometries,
 *     textures, programs), PerfStats cache hit rates, Top-8 `renderer.info.byName` buckets,
 *     world resource counters (tiles, GLB landmarks, traffic, pedestrians, rail), RSS MB, and
 *     "Copy JSON Snapshot".
 *  2. Hitboxes & Physics 3D: master + per-layer toggles (`DebugDrawFlags`) + X-Ray mode.
 *  3. Lighting, Shaders & Textures: `RenderDebugMode` buttons, Shadows/Fog/ToneMapping/
 *     NormalMaps/FlatLighting checkboxes, Exposure & RenderScale sliders, Sun Elevation/
 *     Azimuth sliders with Auto reset.
 *  4. Subsystem Kill-Switches: 12 render toggles, 8 logic/sim toggles, "Step +1 Frame",
 *     time scale pills (0.1x..2x), and "Reset All".
 *
 * Decoupled from Game via `DevToolsHost` (telemetry input) and `DevToolsToggles` (POD output).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "engine/renderer.h"
#include "engine/shaders.h"
#include "platform/dom.h"
#include "engine/debugdraw.h"

namespace fs {

/** Live telemetry snapshot fed into `DevToolsPanel::update()`. */
struct DevToolsHost {
  // Frame timing
  double fps = 0.0;
  double frameMs = 0.0;
  double simMs = 0.0;
  double visualsMs = 0.0;
  double sceneMs = 0.0;
  double mirrorsMs = 0.0;
  double renderMs = 0.0;
  double otherMs = 0.0;
  double totalMs = 0.0;

  // Renderer::Info counters
  int calls = 0;
  int mainCalls = 0;
  int shadowCalls = 0;
  int offscreenCalls = 0;
  int triangles = 0;
  int lines = 0;
  int points = 0;
  int culled = 0;
  int geometries = 0;
  int textures = 0;
  int programs = 0;

  // Renderer::PerfStats cache counters
  uint64_t programBinds = 0;
  uint64_t programSkips = 0;
  uint64_t vaoBinds = 0;
  uint64_t vaoSkips = 0;
  uint64_t textureBinds = 0;
  uint64_t textureSkips = 0;
  uint64_t uniformCalls = 0;
  uint64_t uniformSkips = 0;

  // Top `renderer.info.byName` draw-call & triangle buckets (optional)
  struct Bucket {
    std::string name;
    int calls = 0;
    int triangles = 0;
  };
  std::vector<Bucket> byName;

  // World & scene counters
  int tilesLoaded = 0;
  int landmarksLoaded = 0;
  int trafficCars = 0;
  int pedestrians = 0;
  int railVehicles = 0;

  // Process resident set size in MB (< 0: read from /proc/self/statm on Linux)
  double rssMb = -1.0;

  /** Populate GPU / PerfStats counters from a live `Renderer`. */
  void captureFromRenderer(const Renderer& renderer);
};

/** POD toggle/output state read by Game every frame and fed directly to Renderer/DebugDraw. */
struct DevToolsToggles {
  // --- Tab 2: 3D Debug Draw ---
  bool dbgMaster = false;
  bool dbgVehicleObb = true;
  bool dbgJBeam = true;
  bool dbgTraffic = true;
  bool dbgPedestrians = true;
  bool dbgScenery = true;
  bool dbgRoadLines = true;
  bool dbgSunLight = true;
  bool dbgXray = false;

  // --- Tab 3: Lighting, Shaders & Textures ---
  RenderDebugMode debugMode = RenderDebugMode::Off;
  bool shadows = true;
  bool fog = true;
  bool toneMapping = true;
  bool normalMaps = true;
  bool flatLighting = false;
  double exposure = 0.85;
  double renderScale = 1.0;
  bool sunAuto = true;
  double sunElevationDeg = 52.0;
  double sunAzimuthDeg = 215.0;

  // --- Tab 4: Render subsystem kill-switches (true = enabled) ---
  bool renderTerrain = true;
  bool renderLandmarks = true;
  bool renderProps = true;
  bool renderTrees = true;
  bool renderGrass = true;
  bool renderTrafficVehicles = true;
  bool renderPedestrians = true;
  bool renderRail = true;
  bool renderSkyWeather = true;
  bool renderMirrors = true;
  bool renderFarTerrain = true;
  bool renderFx = true;

  // --- Tab 4: Logic / Sim subsystem kill-switches (true = enabled) ---
  bool simVehiclePhysics = true;
  bool simTraffic = true;
  bool simPedestrians = true;
  bool simRail = true;
  bool simSignals = true;
  bool simRules = true;
  bool simJBeam = true;
  bool simAudio = true;
  double timeScale = 1.0;

  bool anyRenderDisabled() const {
    return !renderTerrain || !renderLandmarks || !renderProps || !renderTrees || !renderGrass || !renderTrafficVehicles ||
           !renderPedestrians || !renderRail || !renderSkyWeather || !renderMirrors || !renderFarTerrain || !renderFx;
  }

  bool anySimDisabled() const {
    return !simVehiclePhysics || !simTraffic || !simPedestrians || !simRail || !simSignals || !simRules || !simJBeam || !simAudio;
  }

  DebugDrawFlags debugDrawFlags() const {
    DebugDrawFlags f;
    f.master = dbgMaster;
    f.vehicleObb = dbgVehicleObb;
    f.jBeam = dbgJBeam;
    f.traffic = dbgTraffic;
    f.pedestrians = dbgPedestrians;
    f.scenery = dbgScenery;
    f.roadLines = dbgRoadLines;
    f.sunLight = dbgSunLight;
    f.xray = dbgXray;
    return f;
  }

  RenderDebugFlags renderDebugFlags() const {
    RenderDebugFlags f;
    f.mode = debugMode;
    f.disableNormalMaps = !normalMaps;
    f.disableFog = !fog;
    f.disableShadows = !shadows;
    f.flatLighting = flatLighting;
    return f;
  }

  /** Reset every toggle, debug mode, slider and kill-switch to stock defaults. */
  void resetToDefaults() { *this = DevToolsToggles{}; }
};

/** Compact 4-tab collapsible developer overlay (toggleable via F11 or API). */
class DevToolsPanel {
 public:
  /** Optional callbacks for Game to react immediately to renderer-level changes. */
  std::function<void(double)> onRenderScaleChanged;
  std::function<void(bool)> onSunAutoChanged;
  std::function<void(double, double)> onSunChanged;
  std::function<void()> onResetAll;

  explicit DevToolsPanel(const dom::El& parent);
  DevToolsPanel(const DevToolsPanel&) = delete;
  DevToolsPanel& operator=(const DevToolsPanel&) = delete;
  ~DevToolsPanel();

  // --- Visibility & tab state ---
  const dom::El& root() const { return root_; }
  bool isOpen() const { return open_; }
  void setOpen(bool on);
  void toggle() { setOpen(!open_); }
  bool isCollapsed() const { return collapsed_; }
  void setCollapsed(bool collapsed);
  int activeTab() const { return activeTab_; }
  void setTab(int tab);

  // --- Output POD state ---
  const DevToolsToggles& toggles() const { return toggles_; }
  DevToolsToggles& toggles() { return toggles_; }

  /** Reset all toggles to defaults and sync all DOM controls. */
  void resetAll();

  /** True once after "Step +1 Frame" was pressed (for frozen vehicle physics). */
  bool consumeSingleStep();
  /** Programmatically request a single simulation step. */
  void requestSingleStep() { singleStepPending_ = true; }
  int singleStepCount() const { return singleStepCount_; }

  /** Sync renderer debug/lighting flags from `toggles_`. */
  void syncRenderer(Renderer& renderer);

  /** Update live telemetry (throttled DOM writes; forces refresh right after tab/open changes). */
  void update(const DevToolsHost& host, double now, bool force = false);

  /** Current snapshot JSON captured by the latest update (also copied by the Copy button). */
  const std::string& lastSnapshotJson() const { return lastSnapshot_; }
  std::string buildSnapshotJson(const DevToolsHost& host) const;

  // Sparkline / profiler introspection (used by tests and diagnostics)
  double sparklineMinMs() const { return sparkMinMs_; }
  double sparklineAvgMs() const { return sparkAvgMs_; }
  double sparklineP99Ms() const { return sparkP99Ms_; }
  size_t sparklineSamples() const { return frameHistory_.size(); }
  int sparklineDrawCalls() const { return sparkDrawCalls_; }
  const std::vector<DevToolsHost::Bucket>& topBuckets() const { return topBuckets_; }
  double currentRssMb() const { return lastRssMb_; }

  /** Read process RSS in MB from /proc/self/statm (Linux) or return -1.0 if unavailable. */
  static double readProcessRssMb();

 private:
  struct MetricPair {
    dom::El value;
    dom::El barFill;
    dom::El text;
  };

  struct CheckRow {
    dom::El box;
    dom::El label;
    dom::El input;
  };

  struct ModeBtn {
    RenderDebugMode mode;
    dom::El btn;
  };

  struct ScalePill {
    double scale;
    dom::El btn;
  };

  dom::El root_;
  dom::El header_;
  dom::El titleEl_;
  dom::El fpsBadge_;
  dom::El collapseBtn_;
  dom::El closeBtn_;
  dom::El tabsBar_;
  std::vector<dom::El> tabButtons_;
  std::vector<dom::El> tabPages_;
  dom::El body_;

  DevToolsToggles toggles_;
  bool open_ = false;
  bool collapsed_ = false;
  int activeTab_ = 0;
  bool singleStepPending_ = false;
  int singleStepCount_ = 0;
  int keyDownId_ = 0;
  int sparkDrawCalls_ = 0;
  bool forceDomDirty_ = true;
  double lastDomAt_ = -1e9;
  double lastSparkAt_ = -1e9;

  // Telemetry history & computed stats
  std::vector<double> frameHistory_;
  double sparkMinMs_ = 0.0;
  double sparkAvgMs_ = 0.0;
  double sparkP99Ms_ = 0.0;
  double lastRssMb_ = -1.0;
  std::string lastSnapshot_;
  std::vector<DevToolsHost::Bucket> topBuckets_;

  // Tab 1 DOM
  dom::El statFps_, statMinAvgP99_, statCalls_, statTris_;
  dom::El sparkCanvasEl_;
  Canvas sparkCanvas_;
  Ctx2D sparkCtx_;
  MetricPair barSim_, barVisuals_, barScene_, barMirrors_, barRender_, barOther_, barTotal_;
  dom::El gpuSummaryEl_, gpuDetailEl_, cacheSummaryEl_;
  dom::El bucketsEl_;
  std::vector<dom::El> bucketRows_;
  dom::El worldCountsEl_, memoryEl_;
  dom::El copyJsonBtn_, copyStatusEl_;

  // Tab 2 DOM
  CheckRow rowDbgMaster_, rowDbgVehicle_, rowDbgJBeam_, rowDbgTraffic_, rowDbgPeds_, rowDbgScenery_, rowDbgRoads_, rowDbgSun_, rowDbgXray_;
  dom::El dbgStatsEl_;

  // Tab 3 DOM
  std::vector<ModeBtn> modeButtons_;
  CheckRow rowShadows_, rowFog_, rowToneMap_, rowNormalMaps_, rowFlatLight_;
  dom::El exposureSlider_, exposureVal_;
  dom::El renderScaleSlider_, renderScaleVal_;
  dom::El sunElevSlider_, sunElevVal_, sunAutoBtn_;
  dom::El sunAzimSlider_, sunAzimVal_;

  // Tab 4 DOM
  std::vector<std::pair<bool*, CheckRow>> renderChecks_;
  std::vector<std::pair<bool*, CheckRow>> simChecks_;
  dom::El stepBtn_, stepBadge_;
  std::vector<ScalePill> timeScalePills_;
  dom::El resetAllBtn_;

  // DOM builders & sync helpers
  void buildStyle();
  dom::El makeLabel(const std::string& text, const char* cls = "");
  static CheckRow makeCheckRow(const dom::El& parent, const std::string& key, const std::string& labelText, bool checked,
                               std::function<void(bool)> onChange);
  MetricPair makeMetricBar(const dom::El& parent, const std::string& label, const std::string& color);
  void syncControlsFromToggles();
  void syncTabVisibility();
  void refreshProfilerDom(const DevToolsHost& host);
  void refreshTab2Dom();
  void refreshTab4Dom();
  void drawSparkline();
  void clipSnapshot();
  static std::string fmt(double v, int digits = 1);
};

}  // namespace fs
