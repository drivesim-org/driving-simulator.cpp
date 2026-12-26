// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 10): Vehicle tuning & factory engine swap system.
 *
 * Supports authentic VW Passat B5 GP W8 4.0L 4MOTION swaps (275 PS / 370 N·m) and
 * W8 Bi-Turbo (460 PS), Stage 1/2/3 ECU/turbo remaps, rear spoiler & diffuser aero
 * downforce (real Cl·A in Vehicle::step), widebody fender flares (+track), low-profile
 * sport tyres (+grip), lowered/stiffened coilover suspension, big brakes, large sport /
 * quad exhausts, and custom paint.
 */
#pragma once

#include <string>
#include <vector>

#include "physics/vehicle/types.h"

namespace fs {

/** 3.0.0: Persistent `plat::blobs()` keys for user-uploaded custom 2D/3D emblems. */
inline constexpr const char* EMBLEM_BLOB_2D = "tuning/emblem_custom_2d";
inline constexpr const char* EMBLEM_BLOB_3D = "tuning/emblem_custom_3d";

/** 3.0.0: Custom vehicle front/rear emblem style presets + arbitrary 2D/3D uploads. */
enum class EmblemStyle {
  Stock = 0,
  MatteBlack,
  Oversized,
  BrandAudi,
  BrandBmw,
  BrandMercedes,
  BrandOpel,
  BrandPorsche,
  BrandSkoda,
  DriveSim,
  Custom2D,
  Custom3D,
};

const char* emblemStyleName(EmblemStyle style);
EmblemStyle parseEmblemStyle(const std::string& name);

/** 3.0.0: Complete front/rear emblem customization state (persisted in Settings JSON & TuningSpec). */
struct EmblemTuning {
  /** 'stock' | 'matte_black' | 'oversized' | 'brand_audi' | 'brand_bmw' | 'brand_mercedes' |
   *  'brand_opel' | 'brand_porsche' | 'brand_skoda' | 'drivesim' | 'custom_2d' | 'custom_3d' */
  std::string preset = "stock";
  /** 'chrome' | 'matte_black' | 'gloss_black' | 'gold' | 'body_color' */
  std::string finish = "chrome";
  /** uniform emblem radius scale (0.5 .. 2.5, default 1.0, auto-1.45 when 'oversized' chosen) */
  float scale = 1.0f;
  /** Z-extrusion depth multiplier (0.5 .. 2.5, default 1.0) */
  float depth = 1.0f;
  /** in-plane rotation in degrees (-180 .. +180, default 0) */
  float yawDeg = 0.0f;
  /** vertical mount offset in metres (-0.12 .. +0.12, default 0) */
  float offsetY = 0.0f;
  bool applyFront = true;
  bool applyRear = true;
  /** Persisted upload metadata (actual file bytes live in `plat::blobs()` under EMBLEM_BLOB_2D/3D). */
  std::string custom2dName;
  std::string custom2dMime;
  std::string custom3dName;

  EmblemStyle style() const { return parseEmblemStyle(preset); }
  bool isStock() const;
  void clamp();
  /** Switch preset with sensible automatic finish/scale defaults ('oversized' -> 1.45x, 'matte_black' -> matte_black). */
  void selectPreset(const std::string& nextPreset);
  bool operator==(const EmblemTuning&) const = default;
};

struct TuningSpec {
  /** 'stock' | 'w8_40' | 'stage1' | 'stage2' | 'stage3' | 'w8_biturbo' */
  std::string engine = "stock";
  /** 'none' | 'lip' | 'gt_wing' */
  std::string spoiler = "none";
  /** widebody arch flares + side skirts + wider track */
  bool widebody = false;
  /** low-profile sport tyres + 18" deep-dish alloys + higher lateral/longitudinal grip */
  bool lowProfile = false;
  /** rear aerodynamic venturi diffuser (+downforce, -drag) */
  bool diffuser = false;
  /** 'stock' | 'big_single' | 'dual_sport' | 'quad_w8' */
  std::string exhaust = "stock";
  /** coilover ride-height adjustment in millimetres (-50 lowered .. +30 raised) */
  double rideHeightMm = 0.0;
  /** drilled big-brake kit (+32% brake torque) */
  bool sportBrakes = false;
  /** custom exterior paint hex (-1 = keep factory/vehicle paint) */
  int paint = -1;
  /** 3.0.0: custom front/rear vehicle emblem & badge tuning */
  EmblemTuning emblem;
  /** 3.0.x: the steering wheel – 'stock' (the car's own) or another car's (`tuningSteeringWheels()`) */
  std::string steeringWheel = "stock";
  /** 3.0.x: front / rear bumper – 'stock' or an alternative bumper model (`tuningBumpers()`). */
  std::string bumperFront = "stock";
  std::string bumperRear = "stock";
  /** 3.0.x: 3D instrument cluster ('stock' OEM Highline default, 'sport_r36', 'digital_cockpit', 'motorsport_race'). */
  std::string cluster = "stock";

  bool isStock() const;
  std::string serialize() const;
  static TuningSpec parse(const std::string& text);
  bool operator==(const TuningSpec&) const = default;
};

const std::vector<std::string>& tuningEngines();
const std::vector<std::string>& tuningSpoilers();
const std::vector<std::string>& tuningExhausts();
const std::vector<std::string>& tuningEmblemPresets();
const std::vector<std::string>& tuningEmblemFinishes();

/** 3.0.x: a steering wheel to swap in: its model's id (game_assets/steering_wheels/<id>.glb) and the car it is from */
struct SteeringWheelOption {
  const char* id;
  const char* car;
};
/** 'stock' first, then the wheels modelled for the game's other cars. */
const std::vector<SteeringWheelOption>& tuningSteeringWheels();
bool isTuningSteeringWheel(const std::string& id);
/** 3.0.x: the bumpers available to swap in ('stock', 'sport_rline', 'gt_aero', 'drift_bash'). */
const std::vector<std::string>& tuningBumpers();
/** 3.0.x: 3D instrument clusters available to mount ('stock', 'sport_r36', 'digital_cockpit', 'motorsport_race'). */
const std::vector<std::string>& tuningClusters();

/** 3.0.x: static PDC sensor & fitting metadata for each bumper in `tuningBumpers()`. */
struct TuningBumperInfo {
  const char* id;
  int frontPdcSensors;
  int rearPdcSensors;
  bool fogLights;
  bool intercooler;
  bool towStrap;
};
const std::vector<TuningBumperInfo>& tuningBumperInfo();
const TuningBumperInfo* findTuningBumperInfo(const std::string& id);

/** 3.0.x: static dial scale, rev limit & ShiftLED metadata for each cluster in `tuningClusters()`. */
struct TuningClusterInfo {
  const char* id;
  double maxSpeedKmh;
  double maxRpm;
  int shiftLeds;
  bool digitalScreen;
};
const std::vector<TuningClusterInfo>& tuningClusterInfo();
const TuningClusterInfo* findTuningClusterInfo(const std::string& id);

/** Return a tuned copy of `base` applying all active engine, aero, suspension, tyre, brake & AWD upgrades. */
VehicleSpec applyTuning(const VehicleSpec& base, const TuningSpec& t);

/** Peak output in PS (metric hp) of `spec` (useful for Garage UI readout & tests). */
double peakPowerPs(const VehicleSpec& spec);

}  // namespace fs
