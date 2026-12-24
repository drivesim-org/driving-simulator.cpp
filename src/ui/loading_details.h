// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim 3.0.0 — Rich loading screen state, telemetry ring buffer, driving-school
 * exam slideshow, subsystem breakdown, and DOM builder.
 *
 * Shared between `Hud` (ui/hud.cpp) and the standalone verification test
 * (tests/loading_screen_telemetry_test.cpp). Keep this header lightweight and
 * English/German only (no Cyrillic).
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#if defined(__linux__)
#include <unistd.h>
#endif

#include "game/releases.h"
#include "platform/dom.h"
#include "platform/plat.h"

namespace fs::loading {

/** Current release version string sourced directly from RELEASES so loading screens never drift. */
inline const std::string& appVersion() {
  static const std::string kFallback = "3.1.2";
  return RELEASES.empty() ? kFallback : RELEASES.front().version;
}

/** Eyebrow label shown on both Stage-2 map-boot and drive loading screens. */
inline std::string engineEyebrow() {
  return "FAHRSCHULE · DRIVING SCHOOL ENGINE " + appVersion();
}

/** Read current process RSS in MB from /proc/self/statm on Linux (or -1.0 where unavailable). */
inline double readProcessMemoryMb() {
#if defined(__linux__)
  std::FILE* f = std::fopen("/proc/self/statm", "r");
  if (!f) return -1.0;
  long sizePages = 0;
  long residentPages = 0;
  const int n = std::fscanf(f, "%ld %ld", &sizePages, &residentPages);
  std::fclose(f);
  (void)sizePages;
  const long pageSize = static_cast<long>(sysconf(_SC_PAGESIZE));
  if (n < 2 || residentPages <= 0 || pageSize <= 0) return -1.0;
  return (static_cast<double>(residentPages) * static_cast<double>(pageSize)) / (1024.0 * 1024.0);
#else
  return -1.0;
#endif
}

/** One full-bleed hero backdrop plus a rotating German driving-school tip. */
struct LoadingSlide {
  std::string image;       // path relative to web/index.html
  std::string location;    // photo caption (1:1 Baunatal landmark)
  std::string tipTitle;
  std::string tip;         // practical exam / Fahrschule guidance
};

/** Five showcase slides rendered in-engine from real Baunatal locations. */
inline const std::vector<LoadingSlide>& slides() {
  static const std::vector<LoadingSlide> kSlides = {
      {"assets/loading/slide_01_tha_fahrschule.jpg",
       "Theodor-Heuss-Allee 5–7 · Baunatal",
       "Spiegel · Blinker · Schulterblick",
       "Before every turn or lane change: check the mirrors, signal clearly, then glance over the shoulder before steering. An unchecked blind spot is an immediate fault in the practical exam."},
      {"assets/loading/slide_02_zob_tram_crossing.jpg",
       "Baunatal ZOB · Tram Crossing",
       "Tram priority & rail crossings",
       "Trams and rail vehicles have priority at every crossing. Never enter tracks unless your exit is clear, obey tram signals and barriers, and watch waiting pedestrians near the stop island."},
      {"assets/loading/slide_03_roundabout_exam.jpg",
       "Eastern Roundabout · Hotel Scirocco Baunatal",
       "Kreisverkehr discipline",
       "Yield to traffic already inside the roundabout, enter at a steady speed, stay in your lane, and only signal right as you pass the exit immediately before yours."},
      {"assets/loading/slide_04_cockpit_lesson.jpg",
       "Fahrschule Cockpit · VW Passat B5.5",
       "Halber Tacho & mirror rhythm",
       "Keep at least half your speedometer reading in metres behind the vehicle ahead (50 km/h → 25 m). Glance into the rear-view and side mirrors every 5–8 seconds."},
      {"assets/loading/slide_05_parking_maneuver.jpg",
       "Curb Parking · Theodor-Heuss-Allee",
       "Einparken & Rechts-vor-Links",
       "In 30 km/h zones and residential streets, yield to traffic approaching from the right. When parking at the curb, check the shoulder, align close to the curb, and secure the car with handbrake, gear and lights."},
  };
  return kSlides;
}

inline const LoadingSlide& slideAt(size_t index) {
  const auto& all = slides();
  return all.empty() ? all[0] : all[index % all.size()];
}

/** Deterministic automatic rotation: one slide every 9 seconds. */
inline size_t slideIndexForElapsed(double seconds) {
  const size_t n = slides().size();
  if (n <= 1 || !(seconds > 0.0)) return 0;
  const long slot = static_cast<long>(std::floor(seconds / 9.0));
  return static_cast<size_t>(slot) % n;
}

// --------------------------------------------------------------------------- subsystems

enum class StageId : int {
  Engine = 0,
  Terrain = 1,
  Roads = 2,
  Landmarks = 3,
  Vehicles = 4,
  Transit = 5,
};
inline constexpr size_t STAGE_COUNT = 6;

inline const char* stageKey(StageId id) {
  switch (id) {
    case StageId::Engine: return "engine";
    case StageId::Terrain: return "terrain";
    case StageId::Roads: return "roads";
    case StageId::Landmarks: return "landmarks";
    case StageId::Vehicles: return "vehicles";
    case StageId::Transit: return "transit";
  }
  return "engine";
}

inline const char* stageLabel(StageId id) {
  switch (id) {
    case StageId::Engine: return "Engine";
    case StageId::Terrain: return "Terrain / FSB";
    case StageId::Roads: return "Roads & Signs";
    case StageId::Landmarks: return "1:1 Landmarks";
    case StageId::Vehicles: return "3D Vehicles";
    case StageId::Transit: return "Live Transit";
  }
  return "Engine";
}

inline double stageWeight(StageId id) {
  switch (id) {
    case StageId::Engine: return 0.14;
    case StageId::Terrain: return 0.34;
    case StageId::Roads: return 0.20;
    case StageId::Landmarks: return 0.14;
    case StageId::Vehicles: return 0.10;
    case StageId::Transit: return 0.08;
  }
  return 0.0;
}

struct SubsystemChip {
  std::string key;
  std::string label;
  double share = 0.0;
  std::string detail;
  bool active = true;
  bool done = false;
};

inline double clamp01(double v) { return std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0; }

inline double aggregateWeightedShare(const std::vector<std::pair<StageId, double>>& shares) {
  double sumW = 0.0;
  double sum = 0.0;
  for (const auto& [id, share] : shares) {
    const double w = stageWeight(id);
    sumW += w;
    sum += w * clamp01(share);
  }
  return sumW > 1e-9 ? clamp01(sum / sumW) : 0.0;
}

// --------------------------------------------------------------------------- formatting

/** "00:03.4" — loading elapsed timer. */
inline std::string formatElapsed(double seconds) {
  const double s = (std::isfinite(seconds) && seconds > 0.0) ? seconds : 0.0;
  const long totalSec = static_cast<long>(std::floor(s));
  const long mins = totalSec / 60;
  const long secs = totalSec % 60;
  const long tenths = static_cast<long>(std::floor((s - static_cast<double>(totalSec)) * 10.0 + 1e-6)) % 10;
  char buf[32];
  std::snprintf(buf, sizeof buf, "%02ld:%02ld.%ld", mins, secs, tenths);
  return buf;
}

/** "+0.84s" — compact milestone log timestamp. */
inline std::string formatStamp(double seconds) {
  const double s = (std::isfinite(seconds) && seconds > 0.0) ? seconds : 0.0;
  char buf[32];
  if (s < 100.0) std::snprintf(buf, sizeof buf, "+%.2fs", s);
  else std::snprintf(buf, sizeof buf, "+%.1fs", s);
  return buf;
}

/** "4.8 MB/s" (or "—" when no network activity yet). */
inline std::string formatSpeedLine(double mbPerSec) {
  if (!std::isfinite(mbPerSec) || mbPerSec <= 0.0005) return "—";
  char buf[32];
  if (mbPerSec >= 10.0) std::snprintf(buf, sizeof buf, "%.1f MB/s", mbPerSec);
  else std::snprintf(buf, sizeof buf, "%.2f MB/s", mbPerSec);
  return buf;
}

struct LogEntry {
  double t = 0.0;
  std::string tag;
  std::string text;
};

/** "[+0.84s] [FSB] Decoded 12 FSB tiles (1.9 MB)" or "[+0.12s] Loading region map..." */
inline std::string formatLogLine(const LogEntry& e) {
  std::string line = "[" + formatStamp(e.t) + "] ";
  if (!e.tag.empty()) line += "[" + std::string(e.tag) + "] ";
  line += e.text;
  return line;
}

inline std::string formatStageBreakdown(const std::array<double, STAGE_COUNT>& stageMs) {
  std::string out;
  for (size_t i = 0; i < STAGE_COUNT; ++i) {
    if (!out.empty()) out += " · ";
    char buf[48];
    std::snprintf(buf, sizeof buf, "%s %.0f ms", stageLabel(static_cast<StageId>(i)), stageMs[i]);
    out += buf;
  }
  return out;
}

// --------------------------------------------------------------------------- live state

struct LoadingTelemetry {
  double elapsedSec = 0.0;
  double share = 0.0;
  double downloadedBytes = 0.0;
  double speedMbPerSec = 0.0;
  double cacheRatio = 0.0;
  int activeRequests = 0;
  double fps = 0.0;
  double rssMb = 0.0;
  double stageMs[STAGE_COUNT] = {};
  std::string gpu;
  std::string stageText;
  std::string diagnostics;
  int slideIndex = 0;
  std::vector<SubsystemChip> chips;
  std::vector<LogEntry> log;
};

/** Format a plain-text copyable debug report from a live `LoadingTelemetry` snapshot. */
inline std::string formatLoadingDebugReport(const LoadingTelemetry& t) {
  std::string out = "DriveSim " + appVersion() + " Loading Diagnostics\n";
  char hdr[192];
  std::snprintf(hdr, sizeof hdr, "Elapsed: %s | Progress: %.1f%% | Downloaded: %.2f MB | Speed: %s | Active reqs: %d | FPS: %.1f\n",
                formatElapsed(t.elapsedSec).c_str(), clamp01(t.share) * 100.0, t.downloadedBytes / 1e6,
                formatSpeedLine(t.speedMbPerSec).c_str(), t.activeRequests, t.fps);
  out += hdr;
  if (!t.stageText.empty()) out += "Stage: " + t.stageText + "\n";
  if (!t.gpu.empty()) out += "GPU: " + t.gpu + "\n";
  if (t.rssMb > 0.0) {
    char rbuf[48];
    std::snprintf(rbuf, sizeof rbuf, "RAM (RSS): %.0f MB\n", t.rssMb);
    out += rbuf;
  }
  out += "Subsystems:\n";
  for (const SubsystemChip& c : t.chips) {
    char cbuf[192];
    std::snprintf(cbuf, sizeof cbuf, "  - %s: %d%% (%s)\n", c.label.c_str(),
                  static_cast<int>(std::lround(clamp01(c.share) * 100.0)), c.detail.c_str());
    out += cbuf;
  }
  if (!t.diagnostics.empty()) {
    out += "Blockers / Queues:\n" + t.diagnostics;
    if (out.back() != '\n') out += '\n';
  }
  if (!t.log.empty()) {
    out += "Milestones:\n";
    for (const LogEntry& e : t.log) out += "  " + formatLogLine(e) + "\n";
  }
  return out;
}

/**
 * Tracks one loading run: monotonic clamped progress, subsystem percentages,
 * instantaneous MB/s throughput, cache-vs-network ratio, FPS estimate, stage
 * timing breakdown, and a bounded ring buffer of timestamped milestones.
 */
class LoadingState {
 public:
  static constexpr size_t MAX_LOG = 48;

  void begin(int /*runId*/, double nowMs, const std::string& initialStage) {
    active_ = true;
    startMs_ = nowMs;
    nowMs_ = nowMs;
    prevTickMs_ = nowMs;
    shownShare_ = 0.0;
    fpsEst_ = 0.0;
    fpsExternal_ = 0.0;
    rssMb_ = 0.0;
    currentStage_ = initialStage;
    downloadedBytes_ = 0.0;
    speedMb_ = 0.0;
    cacheRatio_ = 0.0;
    activeRequests_ = 0;
    manualSlide_ = false;
    slideCursor_ = 0;
    activeStage_ = static_cast<size_t>(StageId::Engine);
    stageMs_.fill(0.0);
    stageEnterMs_.fill(nowMs);
    stageOpen_.fill(false);
    stageOpen_[activeStage_] = true;
    stageEnterMs_[activeStage_] = nowMs;
    log_.clear();
    chips_.clear();
    for (size_t i = 0; i < STAGE_COUNT; ++i) {
      const StageId id = static_cast<StageId>(i);
      chips_.push_back(SubsystemChip{stageKey(id), stageLabel(id), 0.0, "Waiting…", i == 0, false});
    }
    gpu_.clear();
    diagnostics_.clear();
    logEntry("INIT", initialStage.empty() ? std::string("Loading…") : initialStage, 0.0);
  }

  /** Switch the currently timing stage without changing the displayed stage line. */
  void setTimingStage(StageId id, double nowMs = -1.0) {
    if (!active_) return;
    if (nowMs >= 0.0) tick(nowMs);
    const size_t idx = static_cast<size_t>(id);
    if (idx >= STAGE_COUNT) return;
    accumulateStageTime();
    for (size_t i = 0; i < STAGE_COUNT; ++i) stageOpen_[i] = false;
    activeStage_ = idx;
    stageOpen_[idx] = true;
    stageEnterMs_[idx] = nowMs_;
  }

  /** Switch the currently timing stage (closes the previous stage's clock). */
  void beginStage(StageId id, const std::string& stage, double nowMs = -1.0) {
    if (!active_) return;
    if (nowMs >= 0.0) tick(nowMs);
    const size_t idx = static_cast<size_t>(id);
    if (idx >= STAGE_COUNT) return;
    accumulateStageTime();
    for (size_t i = 0; i < STAGE_COUNT; ++i) stageOpen_[i] = false;
    activeStage_ = idx;
    stageOpen_[idx] = true;
    stageEnterMs_[idx] = nowMs_;
    if (!stage.empty() && stage != currentStage_) {
      currentStage_ = stage;
      logEntry("STAGE", stage, elapsedSec());
    }
  }

  /** Explicitly record millisecond duration of a stage (e.g. from external profiler). */
  void addStageMs(StageId id, double ms) {
    const size_t idx = static_cast<size_t>(id);
    if (idx < STAGE_COUNT && std::isfinite(ms) && ms > 0.0) stageMs_[idx] += ms;
  }

  /** Advance clock and estimate frame cadence from update interval. */
  void tick(double nowMs) {
    if (!active_) return;
    if (nowMs >= nowMs_) {
      const double dtMs = nowMs - prevTickMs_;
      if (dtMs >= 2.0 && dtMs <= 500.0) {
        const double inst = 1000.0 / dtMs;
        fpsEst_ = fpsEst_ <= 0.0 ? inst : (0.85 * fpsEst_ + 0.15 * inst);
      }
      prevTickMs_ = nowMs;
      nowMs_ = nowMs;
    }
    accumulateStageTime();
  }

  /** Monotonic clamped progress update; logs 25% milestones and stage transitions. */
  void setRawShare(double rawShare, double nowMs) {
    if (!active_) return;
    tick(nowMs);
    const double clamped = clamp01(rawShare);
    const double next = std::max(shownShare_, clamped);
    const double pct = next * 100.0;
    if (next > shownShare_ + 1e-6) {
      const double prevPct = shownShare_ * 100.0;
      shownShare_ = next;
      for (const double mark : {10.0, 25.0, 50.0, 75.0, 90.0, 100.0}) {
        if (prevPct < mark && pct >= mark - 1e-6) {
          char buf[64];
          std::snprintf(buf, sizeof buf, "Progress %d%% (%.1f MB)", static_cast<int>(std::lround(mark)), downloadedBytes_ / 1e6);
          logEntry("LOAD", buf, elapsedSec());
        }
      }
    }
  }

  /** Update one subsystem chip (0..1 share) and emit a log line when its detail changes. */
  void setSubsystem(const std::string& key, double share, const std::string& detail, double nowMs = -1.0) {
    if (!active_) return;
    if (nowMs >= 0.0) tick(nowMs);
    const double sh = clamp01(share);
    for (SubsystemChip& c : chips_) {
      if (c.key != key) continue;
      const std::string prev = c.detail;
      const bool wasDone = c.done;
      c.share = sh;
      if (!detail.empty()) c.detail = detail;
      c.done = sh >= 0.999;
      c.active = !c.done;
      if (!wasDone && c.done && prev != c.detail) {
        logEntry("DONE", c.label + ": " + c.detail, elapsedSec());
      } else if (prev != c.detail && c.done) {
        // keep quiet on same completion
      }
      return;
    }
  }

  void setCurrentStage(const std::string& stage, double nowMs = -1.0) {
    if (!active_ || stage == currentStage_) return;
    if (nowMs >= 0.0) tick(nowMs);
    currentStage_ = stage;
    logEntry("STAGE", stage, elapsedSec());
  }

  void log(const std::string& tag, const std::string& text, double nowMs = -1.0) {
    if (!active_) return;
    if (nowMs >= 0.0) tick(nowMs);
    logEntry(tag, text, elapsedSec());
  }

  void setNet(double bytes, double speedMbPerSec, int activeRequests, double cacheRatio) {
    downloadedBytes_ = std::max(0.0, bytes);
    speedMb_ = std::max(0.0, speedMbPerSec);
    activeRequests_ = std::max(0, activeRequests);
    cacheRatio_ = clamp01(cacheRatio);
  }

  void setRuntimeTelemetry(const std::string& gpu, double fps, double rssMb = -1.0) {
    gpu_ = gpu;
    fpsExternal_ = fps;
    if (rssMb >= 0.0 && std::isfinite(rssMb)) rssMb_ = rssMb;
  }

  void setDiagnostics(const std::string& diag) { diagnostics_ = diag; }
  const std::string& diagnostics() const { return diagnostics_; }

  void advanceSlide() {
    const size_t base = slideCursor();
    manualSlide_ = true;
    slideCursor_ = (base + 1) % slides().size();
  }

  double nowMs() const { return nowMs_; }
  double elapsedSec() const { return nowMs_ >= startMs_ ? (nowMs_ - startMs_) / 1000.0 : 0.0; }
  double shownShare() const { return shownShare_; }
  size_t slideCursor() const {
    const size_t n = slides().size();
    if (n == 0) return 0;
    if (manualSlide_) return slideCursor_ % n;
    return slideIndexForElapsed(elapsedSec());
  }
  const std::vector<LogEntry>& logEntries() const { return log_; }
  const std::vector<SubsystemChip>& chips() const { return chips_; }
  const std::string& currentStage() const { return currentStage_; }

  LoadingTelemetry snapshot() const {
    LoadingTelemetry t;
    t.elapsedSec = elapsedSec();
    t.share = shownShare_;
    t.downloadedBytes = downloadedBytes_;
    t.speedMbPerSec = speedMb_;
    t.cacheRatio = cacheRatio_;
    t.activeRequests = activeRequests_;
    t.fps = (fpsExternal_ > 0.0) ? fpsExternal_ : fpsEst_;
    t.rssMb = rssMb_;
    for (size_t i = 0; i < STAGE_COUNT; ++i) t.stageMs[i] = stageMs_[i];
    t.gpu = gpu_;
    t.stageText = currentStage_;
    t.diagnostics = diagnostics_;
    t.slideIndex = static_cast<int>(slideCursor());
    t.chips = chips_;
    t.log = log_;
    return t;
  }

 private:
  void logEntry(const std::string& tag, const std::string& text, double t) {
    if (log_.size() >= MAX_LOG) {
      log_.erase(log_.begin());
    }
    log_.push_back(LogEntry{t, tag, text});
  }

  void accumulateStageTime() {
    if (activeStage_ >= STAGE_COUNT || !stageOpen_[activeStage_]) return;
    if (nowMs_ < stageEnterMs_[activeStage_]) return;
    const double dt = nowMs_ - stageEnterMs_[activeStage_];
    if (dt > 0.0) stageMs_[activeStage_] += dt;
    stageEnterMs_[activeStage_] = nowMs_;
  }

  bool active_ = false;
  double startMs_ = 0.0;
  double nowMs_ = 0.0;
  double prevTickMs_ = 0.0;
  double shownShare_ = 0.0;
  double fpsEst_ = 0.0;
  double fpsExternal_ = 0.0;
  double rssMb_ = 0.0;
  double downloadedBytes_ = 0.0;
  double speedMb_ = 0.0;
  double cacheRatio_ = 0.0;
  int activeRequests_ = 0;
  bool manualSlide_ = false;
  size_t slideCursor_ = 0;
  std::array<double, STAGE_COUNT> stageMs_{};
  std::array<double, STAGE_COUNT> stageEnterMs_{};
  std::array<bool, STAGE_COUNT> stageOpen_{};
  size_t activeStage_ = 0;
  std::string currentStage_;
  std::string gpu_;
  std::string diagnostics_;
  std::vector<SubsystemChip> chips_;
  std::vector<LogEntry> log_;
};

// --------------------------------------------------------------------------- DOM builder

struct LoadingDom {
  dom::El overlay;
  dom::El bg;
  std::vector<dom::El> slideImgs;
  dom::El card;
  dom::El stage;
  dom::El bar;
  dom::El pct;
  dom::El elapsed;
  dom::El bytes;
  dom::El chips;
  dom::El captionLoc;
  dom::El tip;
  dom::El tipTitle;
  dom::El slideDots;
  dom::El toggleBtn;
  dom::El drawer;
  dom::El drawerStats;
  dom::El diagBox;
  dom::El copyBtn;
  dom::El logBox;
  dom::El gpuVal;
  dom::El ramVal;
  dom::El fpsVal;
  dom::El netVal;
  dom::El cacheVal;
  dom::El stagesVal;
  dom::El stuckBox;
  std::shared_ptr<bool> drawerOpen;
  std::shared_ptr<std::string> lastReport;
};

/** Build the complete full-bleed loading screen DOM tree. */
inline LoadingDom buildLoadingDom(bool debugOpen, const std::string& initialText, dom::El* outOverlay = nullptr) {
  using dom::El;
  using dom::el;
  LoadingDom d;
  d.drawerOpen = std::make_shared<bool>(debugOpen);
  d.lastReport = std::make_shared<std::string>();

  El overlay = el("div", std::string("overlay loading-screen") + (debugOpen ? " debug-open" : ""));
  d.overlay = overlay;
  if (outOverlay) *outOverlay = overlay;

  // Full-bleed background slideshow with dark readable vignette scrim.
  El bg = el("div", "load-bg");
  d.bg = bg;
  const auto& allSlides = slides();
  for (size_t i = 0; i < allSlides.size(); ++i) {
    El img = el("img", std::string("load-slide") + (i == 0 ? " is-active" : ""));
    img.setAttribute("src", allSlides[i].image);
    img.setAttribute("alt", allSlides[i].location);
    img.setAttribute("draggable", "false");
    bg.append(img);
    d.slideImgs.push_back(img);
  }
  bg.append(el("div", "load-scrim"));
  overlay.append(bg);

  // Top brand bar + subtle telemetry toggle.
  El top = el("div", "load-top");
  El brand = el("div", "load-brand");
  El h1 = el("h1");
  h1.innerHTML("DriveSim <span>Your Streets</span>");
  brand.append(el("span", "load-eyebrow", engineEyebrow()), h1);
  El toggle = el("button", std::string("btn ghost load-telemetry-toggle") + (debugOpen ? " on" : ""));
  toggle.type("button");
  toggle.textContent(debugOpen ? "Telemetry / Details ▾" : "Telemetry / Details ▸");
  toggle.setAttribute("aria-expanded", debugOpen ? "true" : "false");
  top.append(brand, toggle);
  overlay.append(top);
  d.toggleBtn = toggle;

  // Central-ish main loading card (anchored lower-left with cinematic composition).
  El content = el("div", "load-content");
  El card = el("div", "load-card");
  d.card = card;

  El stage = el("p", "load-stage", initialText.empty() ? "Loading…" : initialText);
  d.stage = stage;

  El progressWrap = el("div", "load-progress-wrap");
  El bar = el("div", "progress known");
  bar.append(el("i"));
  progressWrap.append(bar);
  d.bar = bar;

  El statsRow = el("div", "load-stats-row");
  El pct = el("b", "load-pct", "0 %");
  El elapsed = el("span", "load-elapsed", "00:00.0");
  El bytes = el("span", "load-bytes", "0 kB · —");
  statsRow.append(pct, elapsed, bytes);
  d.pct = pct;
  d.elapsed = elapsed;
  d.bytes = bytes;

  El chips = el("div", "load-subsystems");
  d.chips = chips;
  for (size_t i = 0; i < STAGE_COUNT; ++i) {
    const StageId id = static_cast<StageId>(i);
    El chip = el("div", "load-chip");
    chip.dataset("key", stageKey(id));
    chip.append(el("span", "load-chip-dot"), el("b", "load-chip-label", stageLabel(id)), el("small", "load-chip-detail", "Waiting…"));
    chips.append(chip);
  }

  El caption = el("div", "load-caption");
  El tipTitle = el("span", "load-tip-title", allSlides.empty() ? "" : allSlides[0].tipTitle);
  El captionLoc = el("small", "load-caption-loc", allSlides.empty() ? "" : allSlides[0].location);
  El tip = el("p", "load-tip", allSlides.empty() ? "" : allSlides[0].tip);
  caption.append(tipTitle, captionLoc, tip);
  d.tipTitle = tipTitle;
  d.captionLoc = captionLoc;
  d.tip = tip;

  El dots = el("div", "load-slide-dots");
  for (size_t i = 0; i < allSlides.size(); ++i) {
    El dot = el("span", std::string("load-slide-dot") + (i == 0 ? " is-active" : ""));
    dots.append(dot);
  }
  d.slideDots = dots;

  card.append(stage, progressWrap, statsRow, chips, caption);
  content.append(card);
  overlay.append(content);

  // Expandable developer / telemetry drawer.
  El drawer = el("div", std::string("load-drawer") + (debugOpen ? " open" : ""));
  if (!debugOpen) drawer.hidden(true);
  d.drawer = drawer;
  El dHeadRow = el("div", "load-drawer-head-row");
  dHeadRow.append(el("div", "load-drawer-head", "LIVE LOADING TELEMETRY & DIAGNOSTICS"));
  El copyBtn = el("button", "btn ghost load-copy-btn", "Copy report");
  copyBtn.type("button");
  d.copyBtn = copyBtn;
  dHeadRow.append(copyBtn);
  El grid = el("div", "load-drawer-stats");
  auto addStat = [&grid](const char* label, const char* initial, El& outVal) {
    El cell = el("div", "load-dstat");
    cell.append(el("small", "", label));
    El val = el("b", "", initial);
    cell.append(val);
    grid.append(cell);
    outVal = val;
  };
  addStat("FPS", "—", d.fpsVal);
  addStat("GPU Renderer", "—", d.gpuVal);
  addStat("RAM (RSS)", "—", d.ramVal);
  addStat("Network Queue", "0 active", d.netVal);
  addStat("Cache vs Network", "0 % cache", d.cacheVal);
  addStat("Stage Breakdown", "—", d.stagesVal);
  d.drawerStats = grid;
  El diagBox = el("pre", "load-diag", "All queues healthy");
  d.diagBox = diagBox;
  El logBox = el("div", "load-log");
  d.logBox = logBox;
  drawer.append(dHeadRow, grid, el("div", "load-drawer-sub", "ACTIVE QUEUES & BLOCKERS"), diagBox,
                el("div", "load-drawer-sub", "MILESTONE LOG (RING BUFFER)"), logBox);
  overlay.append(drawer);

  const std::shared_ptr<std::string> reportRef = d.lastReport;
  copyBtn.onclick([copyBtn, reportRef]() mutable {
    if (reportRef && !reportRef->empty()) {
      plat::copyText(*reportRef);
      plat::log(*reportRef);
      copyBtn.textContent("Copied!");
      plat::setTimeout([copyBtn]() mutable {
        if (copyBtn && copyBtn.isConnected()) copyBtn.textContent("Copy report");
      }, 1800);
    }
  });

  // Wire toggle button (toggles drawer visibility directly on captured Els).
  const std::shared_ptr<bool> openState = d.drawerOpen;
  toggle.onclick([overlay, drawer, toggle, openState]() mutable {
    const bool open = !drawer.hidden();
    drawer.hidden(open);
    if (openState) *openState = !open;
    overlay.toggleClass("debug-open", !open);
    drawer.toggleClass("open", !open);
    toggle.toggleClass("on", !open);
    toggle.setAttribute("aria-expanded", open ? "false" : "true");
    toggle.textContent(open ? "Telemetry / Details ▸" : "Telemetry / Details ▾");
  });

  return d;
}

inline void applyLoadingSnapshot(const LoadingDom& d, const LoadingTelemetry& t) {
  if (!d.overlay) return;
  // Active slide + Ken Burns reset on change.
  const size_t n = d.slideImgs.size();
  const size_t slideIdx = n > 0 ? (static_cast<size_t>(std::max(0, t.slideIndex)) % n) : 0;
  for (size_t i = 0; i < n; ++i) {
    const bool on = (i == slideIdx);
    if (d.slideImgs[i].hasClass("is-active") != on) {
      d.slideImgs[i].toggleClass("is-active", on);
    }
  }
  if (slideIdx < slides().size()) {
    const LoadingSlide& sl = slides()[slideIdx];
    if (d.captionLoc.textContent() != sl.location) d.captionLoc.textContent(sl.location);
    if (d.tipTitle.textContent() != sl.tipTitle) d.tipTitle.textContent(sl.tipTitle);
    if (d.tip.textContent() != sl.tip) d.tip.textContent(sl.tip);
  }
  if (d.slideDots) {
    const auto dots = d.slideDots.querySelectorAll(".load-slide-dot");
    for (size_t i = 0; i < dots.size(); ++i) dots[i].toggleClass("is-active", i == slideIdx);
  }

  // Progress bar, percent, elapsed, bytes/speed.
  const int pctInt = static_cast<int>(std::lround(clamp01(t.share) * 100.0));
  const std::string pctStr = std::to_string(pctInt) + " %";
  d.bar.addClass("known");
  if (const auto fill = d.bar.firstElementChild()) fill.style("width", std::to_string(pctInt) + "%");
  if (d.pct.textContent() != pctStr) d.pct.textContent(pctStr);
  const std::string elStr = formatElapsed(t.elapsedSec);
  if (d.elapsed.textContent() != elStr) d.elapsed.textContent(elStr);
  char bbuf[96];
  const double mb = t.downloadedBytes / 1e6;
  if (mb >= 1.0) std::snprintf(bbuf, sizeof bbuf, "%.1f MB · %s", mb, formatSpeedLine(t.speedMbPerSec).c_str());
  else std::snprintf(bbuf, sizeof bbuf, "%.0f kB · %s", t.downloadedBytes / 1e3, formatSpeedLine(t.speedMbPerSec).c_str());
  if (d.bytes.textContent() != bbuf) d.bytes.textContent(bbuf);

  if (!t.stageText.empty() && d.stage.textContent() != t.stageText) d.stage.textContent(t.stageText);

  // Subsystem chips.
  const auto chipEls = d.chips.querySelectorAll(".load-chip");
  for (size_t i = 0; i < chipEls.size(); ++i) {
    const dom::El chip = chipEls[i];
    const std::string key = chip.dataset("key");
    const SubsystemChip* info = nullptr;
    for (const SubsystemChip& c : t.chips) {
      if (c.key == key) {
        info = &c;
        break;
      }
    }
    if (!info) continue;
    chip.toggleClass("done", info->done);
    chip.toggleClass("active", info->active && info->share > 0.0);
    const std::string det = info->done ? info->detail : (info->detail + " · " + std::to_string(static_cast<int>(std::lround(info->share * 100.0))) + "%");
    const dom::El detEl = chip.querySelector(".load-chip-detail");
    if (detEl && detEl.textContent() != det) detEl.textContent(det);
  }

  // Debug drawer stats + live blockers + milestone log (shared flag follows manual toggle).
  if (d.lastReport) *d.lastReport = formatLoadingDebugReport(t);
  if (d.drawerOpen && *d.drawerOpen) {
    const std::string fpsStr = t.fps > 0.0 ? std::to_string(static_cast<int>(std::lround(t.fps))) + " FPS" : "—";
    if (d.fpsVal.textContent() != fpsStr) d.fpsVal.textContent(fpsStr);
    const std::string gpuStr = t.gpu.empty() ? "—" : t.gpu;
    if (d.gpuVal.textContent() != gpuStr) d.gpuVal.textContent(gpuStr);
    const std::string ramStr = t.rssMb > 0.0 ? std::to_string(static_cast<int>(std::lround(t.rssMb))) + " MB" : "—";
    if (d.ramVal && d.ramVal.textContent() != ramStr) d.ramVal.textContent(ramStr);
    const std::string netStr = std::to_string(t.activeRequests) + " active · " + formatSpeedLine(t.speedMbPerSec);
    if (d.netVal.textContent() != netStr) d.netVal.textContent(netStr);
    char cbuf[64];
    std::snprintf(cbuf, sizeof cbuf, "%.0f %% cache / %.0f %% net", t.cacheRatio * 100.0, (1.0 - t.cacheRatio) * 100.0);
    if (d.cacheVal.textContent() != cbuf) d.cacheVal.textContent(cbuf);
    std::array<double, STAGE_COUNT> ms{};
    for (size_t i = 0; i < STAGE_COUNT; ++i) ms[i] = t.stageMs[i];
    const std::string stagesStr = formatStageBreakdown(ms);
    if (d.stagesVal.textContent() != stagesStr) d.stagesVal.textContent(stagesStr);
    const std::string diagStr = t.diagnostics.empty() ? std::string("All queues healthy") : t.diagnostics;
    if (d.diagBox && d.diagBox.textContent() != diagStr) d.diagBox.textContent(diagStr);
    d.logBox.replaceChildren();
    for (const LogEntry& entry : t.log) {
      d.logBox.append(dom::el("div", "load-log-line", formatLogLine(entry)));
    }
  }
}

inline void setLoadingStuckDom(LoadingDom& d, const std::string& text,
                               const std::vector<std::pair<std::string, std::function<void()>>>& actions) {
  if (!d.card) return;
  if (d.stuckBox) {
    d.stuckBox.remove();
    d.stuckBox = {};
  }
  if (text.empty()) return;
  dom::El box = dom::el("div", "load-stuck");
  box.append(dom::el("p", "", text));
  dom::El row = dom::el("div", "buttons");
  for (const auto& [label, act] : actions) {
    dom::El b = dom::el("button", "btn ghost", label);
    b.type("button");
    const std::function<void()> go = act;
    b.onclick([go] { go(); });
    row.append(b);
  }
  box.append(row);
  d.card.append(box);
  d.stuckBox = box;
}

}  // namespace fs::loading
