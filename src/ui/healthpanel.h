// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0: Vehicle Component Wear, Thermal & Structural Diagnostics GUI.
 *
 * Provides:
 *  - Canonical warning-lamp threshold evaluator & automotive ISO SVG icons
 *    shared between the main HUD dashboard strip (`ui/hud.{h,cpp}`) and the
 *    full diagnostics panel;
 *  - Dedicated interactive "Vehicle Health & Workshop" panel with live top-down
 *    SVG component blueprint (4 tyres, 4 brakes, 4 suspension corners, 9 body
 *    crush zones, windscreen cracks, exterior lamps, under-hood leaks, SRS
 *    airbag, steering pull), powertrain/fluid/clutch/dirt telemetry cards, and
 *    per-subsystem + full workshop repair actions;
 *  - Compact toggleable corner Mini-HUD widget (OFF by default) displaying live
 *    4-corner tyre/brake bars and coolant/oil temperatures.
 */
#pragma once

#include <functional>
#include <string>

#include "i18n/index.h"
#include "platform/dom.h"
#include "physics/vehicle/health.h"

namespace fs {

/** Severity state for an automotive dashboard warning lamp. */
enum class LampLevel : uint8_t {
  Off = 0,
  Amber = 1,
  Red = 2,
  Critical = 3,
};

/** Evaluated live states of all 6 vehicle-health dashboard warning lamps. */
struct HealthLampStates {
  LampLevel coolant = LampLevel::Off;
  LampLevel oil = LampLevel::Off;
  LampLevel brake = LampLevel::Off;
  LampLevel engine = LampLevel::Off;
  LampLevel tyre = LampLevel::Off;
  LampLevel airbag = LampLevel::Off;

  bool anyWarning() const {
    return coolant != LampLevel::Off || oil != LampLevel::Off || brake != LampLevel::Off || engine != LampLevel::Off || tyre != LampLevel::Off || airbag != LampLevel::Off;
  }

  int activeCount() const {
    return (coolant != LampLevel::Off ? 1 : 0) + (oil != LampLevel::Off ? 1 : 0) + (brake != LampLevel::Off ? 1 : 0) + (engine != LampLevel::Off ? 1 : 0) +
           (tyre != LampLevel::Off ? 1 : 0) + (airbag != LampLevel::Off ? 1 : 0);
  }
};

/** Evaluate all 6 instrument-cluster warning lamps from live `VehicleHealth`. */
HealthLampStates evaluateHealthLamps(const VehicleHealth& h);

/** Shared automotive ISO-style SVG icons (`currentColor`) for the 6 dashboard warning lamps. */
struct HealthLampIcons {
  static const char* coolantSvg();
  static const char* oilSvg();
  static const char* brakeSvg();
  static const char* engineSvg();
  static const char* tyreSvg();
  static const char* airbagSvg();
};

/** Live telemetry snapshot fed into `HealthPanel::update()`. */
struct HealthTelemetry {
  VehicleHealth health;
  double dirt = 0.0;
  bool manualTransmission = true;
  std::string vehicleName;
  bool drivingVehicle = true;
  /** Active effective damage & destruction mode ('off' | 'wear' | 'realistic'). */
  std::string damageMode = "wear";
};

/** Workshop repair callbacks wired by `Game`. */
struct HealthRepairActions {
  std::function<void()> repairTyres;
  std::function<void()> repairBrakes;
  std::function<void()> repairClutch;
  std::function<void()> repairCoolingAndOil;
  std::function<void()> repairBodyAndSuspension;
  std::function<void()> repairAll;
};

/** Localized labels passed to the pure top-down SVG blueprint generator. */
struct HealthDiagramLabels {
  std::string front = "FRONT";
  std::string rear = "REAR";
  std::string tyre = "Tyre";
  std::string brake = "Brake";
  std::string susp = "Susp.";
  std::string ok = "OK";
  std::string blown = "BLOWN";
  std::string detached = "DETACHED";
  std::string fade = "FADE";
  std::string bent = "BENT";
  std::string pullLeft = "Steer pull left";
  std::string pullRight = "Steer pull right";
  std::string leak = "LEAK";
};

class HealthPanel {
 public:
  HealthRepairActions actions;
  std::function<void()> onClose;

  /**
   * Mounts the interactive diagnostics modal under `panelParent` (typically `#ui`)
   * and the compact toggleable Mini-HUD widget under `hudParent` (typically `.hud`).
   */
  HealthPanel(const dom::El& panelParent, const dom::El& hudParent, std::function<std::string()> langFn);
  HealthPanel(const HealthPanel&) = delete;
  HealthPanel& operator=(const HealthPanel&) = delete;
  ~HealthPanel();

  bool isOpen() const { return open_; }
  void setOpen(bool open);
  void toggle() { setOpen(!open_); }

  bool miniHudEnabled() const { return miniHudOn_; }
  void setMiniHudEnabled(bool on);

  /** Update live telemetry (throttled when open or when Mini-HUD is active). */
  void update(const HealthTelemetry& telemetry, double now);

  /** Force an immediate DOM & SVG repaint (e.g. right after opening or workshop repair). */
  void forceRefresh(const HealthTelemetry& telemetry);

  /** Pure telemetry color helpers (green -> yellow -> orange -> red). */
  static std::string colorForHealth(double health01);
  static std::string colorForDamage(double damage01);
  static std::string colorForTemp(double tempC, double warnC, double critC);

  /** Pure top-down automotive SVG blueprint builder (works in both plutosvg and browsers). */
  static std::string buildDiagramSvg(const VehicleHealth& h, const HealthDiagramLabels& labels);

  /** DOM root elements (for tests & layout inspection). */
  dom::El backdropEl() const { return backdrop_; }
  dom::El miniEl() const { return miniRoot_; }

 private:
  struct MetricRow {
    dom::El root;
    dom::El label;
    dom::El value;
    dom::El barFill;
  };

  struct LampPill {
    dom::El box;
    dom::El label;
    dom::El status;
  };

  struct MiniCorner {
    dom::El box;
    dom::El tyreFill;
    dom::El brakeFill;
    dom::El tag;
  };

  std::function<std::string()> lang_;
  bool open_ = false;
  bool miniHudOn_ = false;
  double lastDom_ = -1e9;
  std::string lastLang_;
  std::string lastSvg_;
  HealthTelemetry lastTelemetry_;
  bool hasTelemetry_ = false;

  // Full panel DOM
  dom::El backdrop_;
  dom::El panel_;
  dom::El titleEl_;
  dom::El subtitleEl_;
  dom::El integrityPill_;
  dom::El alertPill_;
  dom::El modePill_;
  dom::El miniToggleBtn_;
  dom::El repairAllHeaderBtn_;
  dom::El closeBtn_;

  LampPill lampCoolant_;
  LampPill lampOil_;
  LampPill lampBrake_;
  LampPill lampEngine_;
  LampPill lampTyre_;
  LampPill lampAirbag_;

  dom::El diagramTitle_;
  dom::El diagramBox_;
  dom::El legendOk_;
  dom::El legendWarn_;
  dom::El legendCrit_;

  // Right-column telemetry cards
  dom::El engineCardTitle_;
  dom::El engineBadge_;
  MetricRow rowEngineHealth_;
  MetricRow rowEngineTorque_;

  dom::El coolingCardTitle_;
  dom::El coolingBadge_;
  MetricRow rowCoolantTemp_;
  MetricRow rowCoolantLevel_;
  MetricRow rowRadiator_;
  MetricRow rowFan_;

  dom::El oilCardTitle_;
  dom::El oilBadge_;
  MetricRow rowOilLevel_;
  MetricRow rowOilQuality_;
  MetricRow rowOilTemp_;
  MetricRow rowOilPan_;

  dom::El clutchCardTitle_;
  dom::El clutchBadge_;
  MetricRow rowClutchLife_;
  MetricRow rowClutchTemp_;

  dom::El bodyCardTitle_;
  dom::El bodyBadge_;
  MetricRow rowBodyDamage_;
  MetricRow rowBodyDirt_;
  MetricRow rowWindscreen_;
  dom::El bodyMeta_;

  // Workshop repair footer
  dom::El workshopTitle_;
  dom::El btnRepairTyres_;
  dom::El btnRepairBrakes_;
  dom::El btnRepairClutch_;
  dom::El btnRepairCoolingOil_;
  dom::El btnRepairBodySusp_;
  dom::El btnRepairAll_;

  // Compact Mini-HUD widget
  dom::El miniRoot_;
  dom::El miniTitle_;
  std::array<MiniCorner, 4> miniCorners_;
  dom::El miniCoolant_;
  dom::El miniOil_;

  std::string t(const std::string& key, const TrParams& p = {}) const;
  MetricRow makeMetricRow(const dom::El& parent);
  LampPill makeLampPill(const dom::El& parent, const char* svg);
  void applyLanguage();
  void renderPanel(const HealthTelemetry& telemetry);
  void renderMiniHud(const HealthTelemetry& telemetry);
};

}  // namespace fs
