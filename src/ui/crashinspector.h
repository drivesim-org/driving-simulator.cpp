// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim 3.0.0 — Interactive DOM Panel for the Frame-by-Frame & Per-Component
 * Crash-Test Destruction Inspector.
 *
 * Docked as a sleek dark-glass floating panel inside `#ui` without touching `hud.h`:
 *   - Transport bar: |< Start, < -1 frame, Play/Pause, > +1 frame, >| End,
 *     and slow-motion speed pills (0.05x, 0.1x, 0.25x, 0.5x, 1x);
 *   - Timeline scrubber (`0 .. frameCount-1`) with millisecond readout
 *     (`t = +0.142 s / 142 ms`) and clickable colored event tick markers;
 *   - Component selector strip (Whole Car, Radiator, Engine, Front Bumper, Hood,
 *     Frame Rails, Front Left/Right Fender, Doors, Roof, Trunk, Rear Bumper,
 *     Windscreen, Suspension/Wheels, Airbag) with live integrity % color bars;
 *   - View toggles: X-Ray Shell, JBeam Stress Cage, Focus Component Camera,
 *     and Close (F5);
 *   - Live component telemetry card and scrollable millisecond damage event log.
 */
#pragma once

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "game/crashinspector.h"
#include "platform/dom.h"

namespace fs {

class CrashInspectorPanel {
 public:
  std::function<void()> onClose;

  explicit CrashInspectorPanel(const dom::El& panelParent, CrashInspectorSession* session = nullptr,
                               std::function<std::string()> langFn = nullptr);
  CrashInspectorPanel(const CrashInspectorPanel&) = delete;
  CrashInspectorPanel& operator=(const CrashInspectorPanel&) = delete;
  ~CrashInspectorPanel();

  /** Bind or replace the underlying inspector session. */
  void bindSession(CrashInspectorSession* session);
  CrashInspectorSession* session() const { return session_; }

  bool isOpen() const { return open_; }
  void setOpen(bool open);
  void toggle() { setOpen(!open_); }

  /** Step playback by `dtSec` when visible and playing, then repaint dynamic fields. */
  void update(double dtSec);

  /** Force a full DOM sync from `session_`. */
  void refresh();

  /** Pure color helper for integrity (0..1): green -> amber -> red hex string. */
  static std::string colorForIntegrity(double integrity01);

  /** Exact millisecond clock format: `t = +0.142 s / 142 ms`. */
  static std::string formatTimeMs(double sec, double baseSec = 0.0);

  /** DOM root elements & controls (useful for tests & inspection). */
  dom::El rootEl() const { return root_; }
  dom::El sliderEl() const { return slider_; }
  dom::El timeEl() const { return timeEl_; }
  dom::El playBtn() const { return playBtn_; }
  dom::El prevBtn() const { return prevBtn_; }
  dom::El nextBtn() const { return nextBtn_; }
  dom::El startBtn() const { return startBtn_; }
  dom::El endBtn() const { return endBtn_; }
  dom::El closeBtn() const { return closeBtn_; }
  dom::El xrayBtn() const { return xrayBtn_; }
  dom::El cageBtn() const { return cageBtn_; }
  dom::El focusBtn() const { return focusBtn_; }
  dom::El telemetryEl() const { return telemetryEl_; }
  dom::El eventLogEl() const { return eventLogEl_; }

 private:
  struct CompPill {
    CrashComponentId id = CrashComponentId::WholeCar;
    dom::El btn;
    dom::El barFill;
    dom::El pctLabel;
  };

  struct SpeedPill {
    double speed = 1.0;
    dom::El btn;
  };

  void buildDom();
  void applySessionAction(bool resyncRig);
  void renderTimeline();
  void renderMarkers();
  void renderTimeAndSlider();
  void renderComponentPills();
  void renderTelemetry();
  void renderEventLog();
  void renderTogglesAndSpeed();
  void renderPlayButton();

  dom::El parent_;
  CrashInspectorSession* session_ = nullptr;
  std::function<std::string()> lang_;
  bool open_ = false;

  dom::El root_;
  dom::El slider_;
  dom::El timeEl_;
  dom::El speedBadge_;
  dom::El playBtn_;
  dom::El prevBtn_;
  dom::El nextBtn_;
  dom::El startBtn_;
  dom::El endBtn_;
  dom::El closeBtn_;
  dom::El xrayBtn_;
  dom::El cageBtn_;
  dom::El focusBtn_;
  dom::El markersHost_;
  dom::El trackLine_;
  dom::El telemetryEl_;
  dom::El telemetryTitleEl_;
  dom::El telemetryStatusEl_;
  dom::El telemetryBodyEl_;
  dom::El eventLogEl_;

  std::vector<CompPill> compPills_;
  std::vector<SpeedPill> speedPills_;
  std::vector<dom::El> markerEls_;
  std::string lastEventLogKey_;
  size_t lastMarkerCount_ = 999999;
  size_t lastMarkerFrames_ = 999999;
  double lastMarkerT0_ = -1e9;
  double lastMarkerT1_ = -1e9;
};

}  // namespace fs
