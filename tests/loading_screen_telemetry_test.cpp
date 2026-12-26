// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim 3.0.0 — Rich loading screen telemetry, slideshow, subsystem chips, and
 * debug drawer verification test.
 *
 * Covers:
 *  1. Live netstats telemetry (throughput EMA, decay, reset, cache-hit ratio, formatSpeed).
 *  2. LoadingState monotonic progress, milestone log ring buffer, stage timing breakdown,
 *     subsystem chips, slide rotation, and manual slide advance.
 *  3. Full loading DOM builder + snapshot updater (slides, captions, chips, progress,
 *     collapsible telemetry drawer toggle, GPU/FPS/RAM/queue/cache/stage readouts, log).
 *  4. Hud integration (showLoading, setLoadingProgress, setLoadingSubsystem, setLoadingStage,
 *     setLoadingTelemetry, setFps, loadingStuck, hideOverlay).
 *  5. Static asset & web wiring checks: all 5 Baunatal showcase JPEGs present, 1920x1080,
 *     baseline SOF0, non-black; web/index.html links css/loading.css; loading.css defines
 *     all loading_details.h classes.
 */
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "game/netstats.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "ui/hud.h"
#include "ui/loading_details.h"
#include "spatial/grid.h"
#include "world/loader.h"
#include "world/world.h"

using namespace fs;

namespace {

std::string readTextFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::vector<uint8_t> readBytes(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool hasSubstr(const std::string& s, const std::string& needle) {
  return s.find(needle) != std::string::npos;
}

/** Parse JPEG SOF marker and dimensions from raw bytes; returns false if missing or progressive SOF2. */
bool inspectBaselineJpeg(const std::vector<uint8_t>& raw, bool& isProgressive, int& width, int& height) {
  isProgressive = false;
  width = 0;
  height = 0;
  if (raw.size() < 4 || raw[0] != 0xFF || raw[1] != 0xD8) return false;
  size_t i = 2;
  while (i + 3 < raw.size()) {
    while (i < raw.size() && raw[i] != 0xFF) i++;
    while (i < raw.size() && raw[i] == 0xFF) i++;
    if (i >= raw.size()) break;
    const uint8_t marker = raw[i++];
    if (marker == 0xD9 || marker == 0xDA) break;
    if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
    if (i + 2 > raw.size()) break;
    const size_t segLen = (static_cast<size_t>(raw[i]) << 8) | raw[i + 1];
    if (segLen < 2 || i + segLen > raw.size()) break;
    if (marker == 0xC0) {
      if (segLen >= 7) {
        height = (raw[i + 3] << 8) | raw[i + 4];
        width = (raw[i + 5] << 8) | raw[i + 6];
      }
      return true;
    }
    if (marker == 0xC2) {
      isProgressive = true;
      if (segLen >= 7) {
        height = (raw[i + 3] << 8) | raw[i + 4];
        width = (raw[i + 5] << 8) | raw[i + 6];
      }
      return false;
    }
    i += segLen;
  }
  return false;
}

void testNetstats() {
  netTelemetryReset();
  NetTelemetry t0 = netTelemetrySnapshot();
  assert(t0.bytes == 0.0);
  assert(t0.speedMbPerSec == 0.0);
  assert(t0.activeRequests == 0);
  assert(t0.cacheRatio == 0.0);
  assert(formatSpeed(0.0) == "—");
  assert(formatSpeed(-1.0) == "—");
  assert(formatSpeed(NAN) == "—");
  assert(formatSpeed(0.0002) == "—");
  assert(formatSpeed(4.82) == "4.82 MB/s");
  assert(formatSpeed(12.34) == "12.3 MB/s");

  // Establish baseline at t=1000ms, then stream 2 MB in 200 ms (10 MB/s).
  netTelemetrySample(5'000'000.0, 1000.0, 3);
  NetTelemetry t1 = netTelemetrySnapshot();
  assert(t1.bytes == 5'000'000.0);
  assert(t1.speedMbPerSec == 0.0);
  assert(t1.activeRequests == 3);

  netTelemetrySample(7'000'000.0, 1200.0, 2);
  NetTelemetry t2 = netTelemetrySnapshot();
  assert(t2.activeRequests == 2);
  assert(t2.speedMbPerSec > 9.0 && t2.speedMbPerSec < 11.0);

  // Idle window decays throughput quickly.
  netTelemetrySample(7'000'000.0, 1800.0, 0);
  NetTelemetry t3 = netTelemetrySnapshot();
  assert(t3.speedMbPerSec < t2.speedMbPerSec * 0.6);
  assert(t3.activeRequests == 0);

  // Cache hit ratio.
  netTelemetryReset();
  netTelemetryRecordCache(true);
  netTelemetryRecordCache(true);
  netTelemetryRecordCache(true);
  netTelemetryRecordCache(false);
  NetTelemetry tc = netTelemetrySnapshot();
  assert(tc.cacheHits == 3.0 && tc.cacheMisses == 1.0);
  assert(std::abs(tc.cacheRatio - 0.75) < 1e-9);

  // Clock/byte regression resets baseline instead of producing NaN.
  netTelemetrySample(100'000.0, 200.0, 1);
  NetTelemetry tr = netTelemetrySnapshot();
  assert(std::isfinite(tr.speedMbPerSec));
}

void testLoadingState() {
  using namespace fs::loading;
  assert(slides().size() == 5);
  assert(slideIndexForElapsed(-5.0) == 0);
  assert(slideIndexForElapsed(0.0) == 0);
  assert(slideIndexForElapsed(8.9) == 0);
  assert(slideIndexForElapsed(9.0) == 1);
  assert(slideIndexForElapsed(18.5) == 2);
  assert(slideIndexForElapsed(36.0) == 4);
  assert(slideIndexForElapsed(45.0) == 0);
  assert(&slideAt(2) == &slides()[2]);
  assert(&slideAt(7) == &slides()[2]);
  assert(slideAt(7).image == slides()[2].image);

  // Weighted stage aggregation.
  const double full = aggregateWeightedShare({
      {StageId::Engine, 1.0}, {StageId::Terrain, 1.0}, {StageId::Roads, 1.0},
      {StageId::Landmarks, 1.0}, {StageId::Vehicles, 1.0}, {StageId::Transit, 1.0},
  });
  assert(std::abs(full - 1.0) < 1e-9);
  const double half = aggregateWeightedShare({{StageId::Engine, 0.5}, {StageId::Terrain, 0.5}});
  assert(std::abs(half - 0.5) < 1e-9);

  // Formatting helpers.
  assert(formatElapsed(3.45) == "00:03.4");
  assert(formatElapsed(63.2) == "01:03.2");
  assert(formatStamp(0.84) == "+0.84s");
  assert(formatStamp(120.5) == "+120.5s");
  assert(formatSpeedLine(0.0) == "—");
  assert(formatSpeedLine(4.82) == "4.82 MB/s");
  assert(formatLogLine({0.84, "FSB", "Decoded 12 FSB tiles"}) == "[+0.84s] [FSB] Decoded 12 FSB tiles");

  LoadingState st;
  st.begin(1, 1000.0, "Loading tiles…");
  assert(st.chips().size() == STAGE_COUNT);
  assert(st.logEntries().size() == 1);
  assert(st.currentStage() == "Loading tiles…");

  // Monotonic clamped progress + milestone logs.
  st.setRawShare(0.30, 1200.0);
  assert(std::abs(st.shownShare() - 0.30) < 1e-9);
  st.setRawShare(0.10, 1300.0);  // regresses -> must stay at 0.30
  assert(std::abs(st.shownShare() - 0.30) < 1e-9);
  st.setRawShare(1.40, 1500.0);  // clamps to 1.0
  assert(std::abs(st.shownShare() - 1.0) < 1e-9);

  bool saw25 = false, saw50 = false, saw100 = false;
  for (const LogEntry& e : st.logEntries()) {
    if (hasSubstr(e.text, "25%")) saw25 = true;
    if (hasSubstr(e.text, "50%")) saw50 = true;
    if (hasSubstr(e.text, "100%")) saw100 = true;
  }
  assert(saw25 && saw50 && saw100);

  // Ring buffer cap at MAX_LOG.
  for (size_t i = 0; i < LoadingState::MAX_LOG + 20; ++i) {
    st.log("TEST", "milestone #" + std::to_string(i), 1500.0 + static_cast<double>(i) * 10.0);
  }
  assert(st.logEntries().size() == LoadingState::MAX_LOG);

  // Subsystem updates & completion.
  st.setSubsystem("terrain", 0.5, "FSB tiles 10/20", 1600.0);
  st.setSubsystem("terrain", 1.0, "FSB tiles 20/20", 1700.0);
  bool terrainDone = false;
  for (const SubsystemChip& c : st.chips()) {
    if (c.key == "terrain") {
      terrainDone = c.done && !c.active && std::abs(c.share - 1.0) < 1e-9 && c.detail == "FSB tiles 20/20";
    }
  }
  assert(terrainDone);

  // Stage timing breakdown.
  st.beginStage(StageId::Engine, "Booting engine", 2000.0);
  st.beginStage(StageId::Terrain, "Decoding FSB tiles", 2400.0);
  st.beginStage(StageId::Roads, "Building road graph", 2900.0);
  st.tick(3100.0);
  LoadingTelemetry snap = st.snapshot();
  assert(snap.stageMs[static_cast<size_t>(StageId::Engine)] >= 390.0);
  assert(snap.stageMs[static_cast<size_t>(StageId::Terrain)] >= 490.0);
  assert(snap.stageMs[static_cast<size_t>(StageId::Roads)] >= 195.0);
  assert(formatStageBreakdown({140, 340, 200, 110, 80, 60}).find("Terrain / FSB 340 ms") != std::string::npos);

  // Runtime telemetry and slide rotation.
  st.setNet(12'400'000.0, 6.5, 4, 0.72);
  st.setRuntimeTelemetry("Mesa llvmpipe", 59.4, 812.0);
  st.tick(2900.0 + 9000.0);  // 9s elapsed -> slide index 1
  LoadingTelemetry snap2 = st.snapshot();
  assert(snap2.slideIndex == 1);
  assert(snap2.activeRequests == 4);
  assert(std::abs(snap2.cacheRatio - 0.72) < 1e-9);
  assert(std::lround(snap2.fps) == 59);
  assert(std::lround(snap2.rssMb) == 812);
  st.advanceSlide();
  assert(st.slideCursor() == 2);
}

void testLoadingDom() {
  using namespace fs::loading;
  const dom::El root = dom::el("div");
  dom::body().append(root);

  dom::El overlayNode;
  LoadingDom d = buildLoadingDom(false, "Loading Baunatal tiles…", &overlayNode);
  root.append(overlayNode);
  assert(d.overlay && d.overlay.isConnected());
  assert(d.overlay.hasClass("loading-screen"));
  assert(!d.overlay.hasClass("debug-open"));
  assert(d.slideImgs.size() == 5);
  assert(d.slideImgs[0].hasClass("is-active"));
  assert(!d.slideImgs[1].hasClass("is-active"));
  assert(d.chips.querySelectorAll(".load-chip").size() == STAGE_COUNT);
  assert(d.drawer.hidden() == true);

  // Toggle drawer open via click.
  d.toggleBtn.click();
  assert(d.drawer.hidden() == false);
  assert(d.drawer.hasClass("open"));
  assert(*d.drawerOpen == true);
  assert(d.overlay.hasClass("debug-open"));
  assert(d.toggleBtn.getAttribute("aria-expanded") == "true");

  // Apply snapshot and verify all live readouts populate.
  LoadingState st;
  st.begin(1, 1000.0, "Loading Baunatal tiles…");
  st.tick(2500.0);
  st.setRawShare(0.64, 2500.0);
  st.setNet(12'400'000.0, 6.5, 5, 0.75);
  st.setRuntimeTelemetry("llvmpipe", 58.0, 910.0);
  st.setSubsystem("engine", 1.0, "Runtime ready", 2500.0);
  st.setSubsystem("terrain", 0.50, "FSB tiles 10/20", 2500.0);
  st.beginStage(StageId::Terrain, "Decoding FSB tiles", 2500.0);
  st.tick(9000.0);  // elapsed 8s -> slide 0; then force slide change
  st.advanceSlide();
  applyLoadingSnapshot(d, st.snapshot());

  assert(d.pct.textContent() == "64 %");
  assert(d.elapsed.textContent() == "00:08.0");
  assert(hasSubstr(d.bytes.textContent(), "12.4 MB"));
  assert(hasSubstr(d.bytes.textContent(), "6.50 MB/s"));
  assert(d.slideImgs[1].hasClass("is-active"));
  assert(!d.slideImgs[0].hasClass("is-active"));
  assert(d.captionLoc.textContent() == slides()[1].location);
  assert(d.tipTitle.textContent() == slides()[1].tipTitle);
  assert(d.tip.textContent() == slides()[1].tip);

  const auto chips = d.chips.querySelectorAll(".load-chip");
  assert(chips.size() == STAGE_COUNT);
  const dom::El engChip = d.chips.querySelector("[data-key=\"engine\"]");
  const dom::El terChip = d.chips.querySelector("[data-key=\"terrain\"]");
  assert(engChip.hasClass("done"));
  assert(terChip.hasClass("active"));
  assert(hasSubstr(terChip.querySelector(".load-chip-detail").textContent(), "FSB tiles 10/20"));

  assert(d.fpsVal.textContent() == "58 FPS");
  assert(d.gpuVal.textContent() == "llvmpipe");
  assert(d.ramVal.textContent() == "910 MB");
  assert(hasSubstr(d.netVal.textContent(), "5 active"));
  assert(hasSubstr(d.cacheVal.textContent(), "75 % cache"));
  assert(hasSubstr(d.stagesVal.textContent(), "Terrain / FSB"));
  assert(d.logBox.querySelectorAll(".load-log-line").size() >= 3);

  // Stuck notice renders and clears cleanly.
  int clicked = 0;
  setLoadingStuckDom(d, "Tiles did not answer", {{"Keep waiting", [&clicked] { clicked++; }}});
  const dom::El stuckBtn = d.overlay.querySelector(".load-stuck button");
  assert(static_cast<bool>(stuckBtn));
  stuckBtn.click();
  assert(clicked == 1);
  setLoadingStuckDom(d, "", {});
  assert(!static_cast<bool>(d.overlay.querySelector(".load-stuck")));
}

void testHudIntegration() {
  plat::native::manualClock(true);
  WorldJson json;
  json.version = 1;
  json.meta.name = "Baunatal";
  json.meta.minX = -500;
  json.meta.minZ = -500;
  json.meta.maxX = 500;
  json.meta.maxZ = 500;
  json.meta.tileSize = 500;
  World world(std::move(json));
  Settings settings;
  settings.lang = "en";
  settings.menuStyle = "classic";
  settings.devMap = true;

  const dom::El root = dom::el("div");
  dom::body().append(root);
  Hud hud(root, settings, world);

  assert(!hud.loadingActive());
  hud.showLoading("Loading region…");
  assert(hud.loadingActive());
  assert(hud.menuOpen());
  assert(root.querySelector(".overlay.loading-screen"));
  assert(root.querySelectorAll(".load-slide").size() == 5);

  plat::native::bytesDownloaded = 2'000'000.0;
  plat::native::advance(300);
  hud.setLoadingProgress(0.42);
  plat::native::bytesDownloaded = 4'000'000.0;
  plat::native::advance(200);
  hud.setLoadingSubsystem("terrain", 0.75, "FSB tiles 15/20");
  hud.setLoadingStage("Streaming FSB tile 401/399…");
  hud.setLoadingTelemetry("TestGPU", 60.0, 3, 0.80);
  hud.setLoadingDiagnostics("Roads (3/4, work batches=12):\n  w/50_49.json.gz: fetching 3.2s (attempt 1/4)\n");
  hud.setLoadingProgress(0.55);

  const std::string rep = hud.loadingReport();
  const std::string curVer = RELEASES.front().version;
  assert(hasSubstr(rep, "DriveSim " + curVer + " Loading Diagnostics"));
  assert(hasSubstr(root.querySelector(".overlay .load-eyebrow").textContent(), curVer));
  assert(hasSubstr(rep, "w/50_49.json.gz: fetching 3.2s"));
  hud.openLoadingDrawer();
  assert(static_cast<bool>(root.querySelector(".overlay .load-diag")));
  assert(hasSubstr(root.querySelector(".overlay .load-diag").textContent(), "w/50_49.json.gz"));
  assert(static_cast<bool>(root.querySelector(".overlay .load-copy-btn")));

  const dom::El pct = root.querySelector(".overlay .load-pct");
  assert(pct.textContent() == "55 %");
  const dom::El stage = root.querySelector(".overlay .load-stage");
  assert(stage.textContent() == "Streaming FSB tile 401/399…");
  assert(static_cast<bool>(root.querySelector(".overlay .load-telemetry-toggle")));

  int act = 0;
  hud.loadingStuck("Stalled", {{"Retry", [&act] { act++; }}});
  const dom::El btn = root.querySelector(".overlay .load-stuck button");
  assert(static_cast<bool>(btn));
  btn.click();
  assert(act == 1);
  hud.loadingStuck("", {});
  assert(!static_cast<bool>(root.querySelector(".overlay .load-stuck")));

  hud.hideOverlay();
  assert(!hud.loadingActive());
  assert(!hud.menuOpen());
}

void testAssetsAndWebWiring() {
  using namespace fs::loading;
  const std::string html = readTextFile("web/index.html");
  assert(!html.empty());
  assert(hasSubstr(html, "css/loading.css"));
  assert(hasSubstr(html, "reg.active"));
  assert(hasSubstr(html, "unhandledrejection"));
  assert(hasSubstr(html, "__fsBootStage"));
  assert(hasSubstr(html, "loadingDebug"));

  const std::string sw = readTextFile("web/sw.js");
  assert(!sw.empty());
  assert(hasSubstr(sw, "req.mode === 'navigate'"));
  assert(hasSubstr(sw, "url.origin !== self.location.origin"));

  const std::string css = readTextFile("web/css/loading.css");
  assert(!css.empty());
  for (const char* token : {"loading-screen", "load-bg", "load-slide", "load-scrim", "load-top",
                            "load-card", "load-stage", "load-subsystems", "load-chip", "load-caption",
                            "load-slide-dots", "load-drawer", "load-dstat", "load-log", "load-stuck",
                            "load-diag", "load-copy-btn", "boot-diag", "map-boot-screen"}) {
    assert(hasSubstr(css, token));
  }

  for (const LoadingSlide& sl : slides()) {
    assert(!sl.image.empty());
    assert(!sl.location.empty());
    assert(!sl.tipTitle.empty());
    assert(!sl.tip.empty());
    const std::string path = "web/" + sl.image;
    const std::vector<uint8_t> bytes = readBytes(path);
    assert(bytes.size() > 20'000);  // non-trivial rendered JPEG
    bool progressive = false;
    int w = 0, h = 0;
    const bool sof0 = inspectBaselineJpeg(bytes, progressive, w, h);
    assert(!progressive);
    assert(sof0);
    assert(w == 1920 && h == 1080);
  }
}

void testMapLoaderDiagnosticsAndResilience() {
  struct StubMapFiles : MapFiles {
    std::string mapJson;
    std::string chunkJson;
    bool failChunk = true;
    int chunkCalls = 0;

    Task<std::optional<Bytes>> bytes(std::string path) override {
      if (path == "map.json") {
        co_return Bytes(mapJson.begin(), mapJson.end());
      }
      if (path == "w/50_49.json.gz") {
        chunkCalls++;
        if (failChunk) throw std::runtime_error("w/50_49.json.gz: timeout or network error");
        co_return Bytes(chunkJson.begin(), chunkJson.end());
      }
      co_return std::nullopt;
    }
  };

  auto files = std::make_shared<StubMapFiles>();
  GridSet cg(50, 49, 1, 1);
  cg.add(50, 49);
  const GridBits cb = cg.toJSON();
  files->mapJson = "{\"version\":2,\"meta\":{\"name\":\"Test\",\"tileSize\":500},\"tiles\":{\"x0\":0,\"z0\":0,\"w\":1,\"h\":1,\"bits\":\"AA==\"},"
                   "\"chunks\":{\"x0\":50,\"z0\":49,\"w\":1,\"h\":1,\"bits\":\"" + cb.bits + "\"},\"nodes\":2,\"edges\":1}";
  files->chunkJson = "{\"nodes\":[[0,{\"x\":10,\"z\":-10}],[1,{\"x\":30,\"z\":-10}]],"
                     "\"edges\":[[0,{\"a\":0,\"b\":1,\"pts\":[10,0,-10,30,0,-10],\"w\":6}]],\"signals\":[]}";

  std::shared_ptr<MapLoader> loader = plat::native::wait(MapLoader::open(files));
  assert(loader && loader->pieces);

  // Attach a throwing listener to verify addWork() never leaks pending_ or wedges ready().
  int listenerCalls = 0;
  loader->listen(MapListener{.added = [&listenerCalls](const WorldChange&) {
                               listenerCalls++;
                               throw std::runtime_error("simulated listener failure");
                             },
                             .removed = nullptr});

  // 1) Initial fetch fails -> diagnostics reports exact chunk error, retry() clears backoff immediately.
  loader->update(500.0, -500.0, 20.0);
  plat::native::pump();
  const MapLoader::ChunkDiag dFail = loader->diagnostics(500.0, -500.0, 1500.0);
  assert(dFail.total == 1 && dFail.ready == 0 && dFail.failed == 1);
  assert(!dFail.pendingLines.empty() && hasSubstr(dFail.pendingLines[0], "w/50_49.json.gz"));
  assert(hasSubstr(dFail.pendingLines[0], "timeout or network error"));
  assert(!loader->ready(500.0, -500.0, 1500.0));

  // 2) After retry() + network recovery, chunk loads and finishes ready() despite the throwing listener.
  files->failChunk = false;
  loader->retry();
  loader->update(500.0, -500.0, 20.0);
  plat::native::pump();
  for (int i = 0; i < 8 && !loader->ready(500.0, -500.0, 1500.0); ++i) {
    loader->update(500.0, -500.0, 20.0);
    plat::native::pump();
  }
  assert(files->chunkCalls == 2);
  assert(listenerCalls > 0);
  assert(loader->ready(500.0, -500.0, 1500.0));
  assert(std::abs(loader->progress(500.0, -500.0, 1500.0) - 1.0) < 1e-9);
  const MapLoader::ChunkDiag dOk = loader->diagnostics(500.0, -500.0, 1500.0);
  assert(dOk.total == 1 && dOk.ready == 1 && dOk.pendingLines.empty());
}

}  // namespace

int main() {
  testNetstats();
  testLoadingState();
  testLoadingDom();
  testHudIntegration();
  testAssetsAndWebWiring();
  testMapLoaderDiagnosticsAndResilience();
  std::printf("loading_screen_telemetry_test: ok\n");
  return 0;
}
