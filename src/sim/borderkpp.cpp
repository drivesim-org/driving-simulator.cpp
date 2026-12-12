// SPDX-License-Identifier: AGPL-3.0-only
#include "sim/borderkpp.h"

#include <algorithm>
#include <cmath>

#include "sim/country_rules.h"

namespace fs {

namespace {

constexpr double PI_KPP = 3.14159265358979323846;
constexpr double DEG2RAD_KPP = PI_KPP / 180.0;

struct RealCheckpointSpec {
  const char* id;
  const char* name;
  const char* highway;
  const char* fromCountry;
  const char* toCountry;
  double lat;
  double lon;
  double bearingDeg;
  KppKind kind;
};

// 10 authentic European & Eurasian international border crossings.
constexpr RealCheckpointSpec REAL_CHECKPOINTS[10] = {
    {"de_pl_swiecko", "Swiecko / Frankfurt (Oder)", "A12 / A2 (E30)", "DE", "PL", 52.3136, 14.5594, 96.0, KppKind::SchengenSpotCheck},
    {"de_cz_breitenau", "Breitenau / Krasny Les", "A17 / D8 (E55)", "DE", "CZ", 50.7995, 13.9242, 152.0, KppKind::SchengenSpotCheck},
    {"de_at_walserberg", "Walserberg / Salzburg", "A8 / A1 (E52)", "DE", "AT", 47.7689, 12.9686, 108.0, KppKind::SchengenSpotCheck},
    {"de_ch_basel", "Basel / Weil am Rhein", "A5 / A2 (E35)", "DE", "CH", 47.5877, 7.6003, 180.0, KppKind::FullCustoms},
    {"de_fr_kehl", "Kehl / Strasbourg", "B28 / N4", "DE", "FR", 48.5736, 7.8015, 270.0, KppKind::SchengenFree},
    {"de_nl_elten", "Elten / Bergh", "A3 / A12 (E35)", "DE", "NL", 51.8825, 6.1436, 318.0, KppKind::SchengenFree},
    {"pl_by_terespol", "Terespol / Brest", "DK2 / M1 (E30)", "PL", "BY", 52.0752, 23.6279, 94.0, KppKind::FullCustoms},
    {"pl_ua_korczowa", "Korczowa / Krakovets", "A4 / M10 (E40)", "PL", "UA", 49.9562, 23.1165, 102.0, KppKind::FullCustoms},
    {"lt_by_medininkai", "Medininkai / Kamenny Log", "A3 / M7 (E28)", "LT", "BY", 54.5446, 25.6974, 126.0, KppKind::FullCustoms},
    {"by_ru_redki", "Redki / Krasnaya Gorka", "M1 (E30)", "BY", "RU", 54.6828, 30.9554, 72.0, KppKind::TransportControl},
};

}  // namespace

const char* kppLaneLabel(KppLaneRole role) {
  switch (role) {
    case KppLaneRole::EuCars:
      return "PKW / EU";
    case KppLaneRole::AllPassports:
      return "ALL PASSPORTS";
    case KppLaneRole::Bus:
      return "BUS";
    case KppLaneRole::TirTrucks:
      return "LKW / TIR / CUSTOMS";
  }
  return "LANE";
}

std::string kppCanopyBanner(const BorderCheckpoint& cp) {
  if (cp.fromCountry == "DE" && cp.toCountry == "CH") {
    return "ZOLL / DOUANE / CUSTOMS  |  DE - CH";
  }
  if (cp.fromCountry == "DE" && cp.toCountry == "PL") {
    return "ZOLL / GRANICA / CUSTOMS  |  DE - PL";
  }
  if (cp.fromCountry == "DE" && cp.toCountry == "FR") {
    return "ZOLL / DOUANE / SCHENGEN  |  DE - FR";
  }
  if (cp.fromCountry == "DE" && cp.toCountry == "NL") {
    return "ZOLL / DOUANE / SCHENGEN  |  DE - NL";
  }
  if (cp.fromCountry == "PL" && (cp.toCountry == "BY" || cp.toCountry == "UA")) {
    return "GRANICA / CUSTOMS / PASSPORT CONTROL  |  " + cp.fromCountry + " - " + cp.toCountry;
  }
  if (cp.fromCountry == "LT" && cp.toCountry == "BY") {
    return "MUITINE / CUSTOMS / PASSPORT CONTROL  |  LT - BY";
  }
  if (cp.fromCountry == "BY" && cp.toCountry == "RU") {
    return "CUSTOMS / TIR TRANSPORT CONTROL  |  BY - RU";
  }
  if (cp.kind == KppKind::SchengenFree) {
    return "SCHENGEN BORDER / ZOLL  |  " + cp.fromCountry + " - " + cp.toCountry;
  }
  return "ZOLL / CUSTOMS / PASSPORT CONTROL  |  " + cp.fromCountry + " - " + cp.toCountry;
}

double kppCompassToYaw(double bearingDeg) {
  double rad = -bearingDeg * DEG2RAD_KPP;
  while (rad > PI_KPP) rad -= 2.0 * PI_KPP;
  while (rad < -PI_KPP) rad += 2.0 * PI_KPP;
  return rad;
}

std::pair<double, double> kppWorldToLocal(const BorderCheckpoint& cp, double wx, double wz) {
  // Forward (-Z local): fx = -sin(yaw), fz = -cos(yaw)
  // Right   (+X local): rx =  cos(yaw), rz = -sin(yaw)
  const double sy = std::sin(cp.yaw);
  const double cy = std::cos(cp.yaw);
  const double fx = -sy;
  const double fz = -cy;
  const double rx = cy;
  const double rz = -sy;
  const double dx = wx - cp.x;
  const double dz = wz - cp.z;
  const double localX = dx * rx + dz * rz;
  const double localZ = -(dx * fx + dz * fz);
  return {localX, localZ};
}

std::pair<double, double> kppLocalToWorld(const BorderCheckpoint& cp, double localX, double localZ) {
  const double sy = std::sin(cp.yaw);
  const double cy = std::cos(cp.yaw);
  const double fx = -sy;
  const double fz = -cy;
  const double rx = cy;
  const double rz = -sy;
  const double wx = cp.x + rx * localX - fx * localZ;
  const double wz = cp.z + rz * localX - fz * localZ;
  return {wx, wz};
}

void BorderKppSystem::initDefaultLanes(BorderCheckpoint& cp) {
  constexpr std::array<KppLaneRole, 4> roles{
      KppLaneRole::EuCars,
      KppLaneRole::AllPassports,
      KppLaneRole::Bus,
      KppLaneRole::TirTrucks,
  };
  for (int i = 0; i < KppLayout::LANE_COUNT; i++) {
    KppLane& lane = cp.lanes[static_cast<size_t>(i)];
    lane = KppLane{};
    lane.index = i;
    lane.role = roles[static_cast<size_t>(i)];
    lane.localX = KppLayout::LANE_X[static_cast<size_t>(i)];
    lane.width = KppLayout::LANE_WIDTH[static_cast<size_t>(i)];

    switch (cp.kind) {
      case KppKind::SchengenFree:
        lane.status = KppLaneStatus::OpenPass;
        break;
      case KppKind::SchengenSpotCheck:
        // Lane 0 free-flow Schengen, Lane 1 active spot check, Lane 2 closed, Lane 3 freight spot check.
        if (i == 0) lane.status = KppLaneStatus::OpenPass;
        else if (i == 2) lane.status = KppLaneStatus::Closed;
        else lane.status = KppLaneStatus::InspectionRequired;
        break;
      case KppKind::FullCustoms:
      case KppKind::TransportControl:
        // Lanes 0, 1, 3 active customs inspection; Lane 2 (Bus) closed by default for clear Green/Red contrast
        // (and can be switched dynamically via setLaneStatus).
        if (i == 2) lane.status = KppLaneStatus::Closed;
        else lane.status = KppLaneStatus::InspectionRequired;
        break;
    }

    const double initAngle = (lane.status == KppLaneStatus::OpenPass) ? KppLayout::BARRIER_OPEN_DEG : 0.0;
    lane.barrierAngle = initAngle;
    lane.targetBarrierAngle = initAngle;
  }
}

BorderKppSystem::BorderKppSystem() {
  checkpoints_.reserve(11);
  for (const RealCheckpointSpec& spec : REAL_CHECKPOINTS) {
    BorderCheckpoint cp;
    cp.id = spec.id;
    cp.name = spec.name;
    cp.highway = spec.highway;
    cp.fromCountry = spec.fromCountry;
    cp.toCountry = spec.toCountry;
    cp.lat = spec.lat;
    cp.lon = spec.lon;
    const auto [wx, wz] = lccEurasiaLatLonToWorld(spec.lat, spec.lon);
    cp.x = wx;
    cp.y = 0.0;
    cp.z = wz;
    cp.yaw = kppCompassToYaw(spec.bearingDeg);
    cp.kind = spec.kind;
    cp.isDemo = false;
    cp.boothZ = KppLayout::BOOTH_Z;
    cp.barrierLineZ = KppLayout::BARRIER_Z;
    cp.clearExitZ = KppLayout::CLEAR_EXIT_Z;
    initDefaultLanes(cp);
    checkpoints_.push_back(std::move(cp));
  }
}

void BorderKppSystem::reproject(const WorldProjection& proj) {
  for (BorderCheckpoint& cp : checkpoints_) {
    if (cp.isDemo) continue;
    const auto [wx, wz] = proj.latLonToWorld(cp.lat, cp.lon);
    cp.x = wx;
    cp.z = wz;
  }
}

const BorderCheckpoint* BorderKppSystem::findById(std::string_view id) const {
  for (const BorderCheckpoint& cp : checkpoints_) {
    if (cp.id == id) return &cp;
  }
  return nullptr;
}

BorderCheckpoint* BorderKppSystem::findById(std::string_view id) {
  for (BorderCheckpoint& cp : checkpoints_) {
    if (cp.id == id) return &cp;
  }
  return nullptr;
}

int BorderKppSystem::placeDemoCheckpoint(double x, double y, double z, double yaw, std::string_view templateId,
                                         KppKind kindOverride) {
  removeDemoCheckpoints();

  BorderCheckpoint demo;
  demo.id = "kpp_demo";
  demo.name = "Swiecko / Frankfurt (Oder) [DEMO]";
  demo.highway = "A12 / A2 (E30)";
  demo.fromCountry = "DE";
  demo.toCountry = "PL";
  demo.kind = kindOverride;

  if (!templateId.empty()) {
    if (const BorderCheckpoint* tpl = findById(templateId)) {
      demo.name = tpl->name + " [DEMO]";
      demo.highway = tpl->highway;
      demo.fromCountry = tpl->fromCountry;
      demo.toCountry = tpl->toCountry;
    }
  }

  demo.x = x;
  demo.y = y;
  demo.z = z;
  demo.yaw = yaw;
  demo.isDemo = true;
  demo.boothZ = KppLayout::BOOTH_Z;
  demo.barrierLineZ = KppLayout::BARRIER_Z;
  demo.clearExitZ = KppLayout::CLEAR_EXIT_Z;
  initDefaultLanes(demo);

  checkpoints_.push_back(std::move(demo));
  return static_cast<int>(checkpoints_.size()) - 1;
}

void BorderKppSystem::removeDemoCheckpoints() {
  checkpoints_.erase(
      std::remove_if(checkpoints_.begin(), checkpoints_.end(), [](const BorderCheckpoint& cp) { return cp.isDemo; }),
      checkpoints_.end());
}

bool BorderKppSystem::setLaneStatus(size_t checkpointIndex, int laneIndex, KppLaneStatus status) {
  if (checkpointIndex >= checkpoints_.size()) return false;
  if (laneIndex < 0 || laneIndex >= KppLayout::LANE_COUNT) return false;
  KppLane& lane = checkpoints_[checkpointIndex].lanes[static_cast<size_t>(laneIndex)];
  lane.status = status;
  lane.barrierCleared = false;
  lane.inspectElapsed = 0.0;
  lane.targetBarrierAngle = (status == KppLaneStatus::OpenPass) ? KppLayout::BARRIER_OPEN_DEG : 0.0;
  if (status == KppLaneStatus::OpenPass) {
    lane.barrierAngle = KppLayout::BARRIER_OPEN_DEG;
  } else {
    lane.barrierAngle = 0.0;
  }
  return true;
}

void BorderKppSystem::resetTransientState() {
  for (BorderCheckpoint& cp : checkpoints_) {
    cp.playerInCorridor = false;
    cp.breachedThisTransit = false;
    cp.countryCrossedThisTransit = false;
    cp.clearedLaneIdx = -1;
    cp.prevLocalZ = 999.0;
    cp.prevFrontZ = 999.0;
    for (KppLane& lane : cp.lanes) {
      lane.barrierCleared = false;
      lane.inspectElapsed = 0.0;
      lane.alarmTimer = 0.0;
      lane.targetBarrierAngle = (lane.status == KppLaneStatus::OpenPass) ? KppLayout::BARRIER_OPEN_DEG : 0.0;
      lane.barrierAngle = lane.targetBarrierAngle;
    }
  }
  lastResult_ = KppStepResult{};
}

double BorderKppSystem::inspectionDurationFor(const BorderCheckpoint& cp, const KppVehicleInput& v) {
  if (cp.kind == KppKind::SchengenSpotCheck) {
    return v.isTruck ? 5.5 : 3.5;
  }
  if (v.isTruck) return 8.5;
  return 5.5;
}

bool BorderKppSystem::isWrongLaneForVehicle(KppLaneRole role, const KppVehicleInput& v) {
  if (v.isTruck) {
    return role != KppLaneRole::TirTrucks;
  }
  if (v.isBus) {
    return role == KppLaneRole::EuCars;
  }
  // Standard cars / vans should not enter the dedicated TIR heavy truck customs lane.
  if (v.isCar && role == KppLaneRole::TirTrucks) {
    return true;
  }
  return false;
}

double BorderKppSystem::approachAdvisoryKmh(double distToBooth, bool openPass) {
  if (distToBooth > 160.0) return 80.0;
  if (distToBooth > 90.0) return 60.0;
  if (distToBooth > 35.0) return 40.0;
  if (openPass) return 40.0;
  if (distToBooth > 8.0) return 20.0;
  return 0.0;
}

KppStepResult BorderKppSystem::update(double dt, const KppVehicleInput& vehicle) {
  const double safeDt = std::clamp(dt, 0.0, 0.25);
  KppStepResult res{};

  int nearestIdx = -1;
  double nearestDist = 1e9;

  for (size_t ci = 0; ci < checkpoints_.size(); ci++) {
    BorderCheckpoint& cp = checkpoints_[ci];
    const double d = std::hypot(vehicle.x - cp.x, vehicle.z - cp.z);

    // Step barrier kinematics and alarm timers for all checkpoints within streaming range.
    if (d <= KppLayout::STREAM_RADIUS_M) {
      for (KppLane& lane : cp.lanes) {
        if (lane.alarmTimer > 0.0) {
          lane.alarmTimer = std::max(0.0, lane.alarmTimer - safeDt);
        }
        if (lane.status == KppLaneStatus::OpenPass) {
          lane.targetBarrierAngle = KppLayout::BARRIER_OPEN_DEG;
        } else if (lane.status == KppLaneStatus::Closed) {
          lane.targetBarrierAngle = 0.0;
        } else {
          lane.targetBarrierAngle = lane.barrierCleared ? KppLayout::BARRIER_OPEN_DEG : 0.0;
        }
        const double maxStep = KppLayout::BARRIER_ANIM_DEG_PER_S * safeDt;
        const double delta = lane.targetBarrierAngle - lane.barrierAngle;
        if (std::abs(delta) <= maxStep) lane.barrierAngle = lane.targetBarrierAngle;
        else lane.barrierAngle += (delta > 0.0 ? maxStep : -maxStep);
      }
    }

    if (d < nearestDist) {
      nearestDist = d;
      nearestIdx = static_cast<int>(ci);
    }
  }

  if (nearestIdx < 0 || nearestDist > KppLayout::APPROACH_RANGE_M + 40.0) {
    lastResult_ = res;
    return res;
  }

  BorderCheckpoint& cp = checkpoints_[static_cast<size_t>(nearestIdx)];
  const auto [localX, localZ] = kppWorldToLocal(cp, vehicle.x, vehicle.z);

  const double sy = std::sin(cp.yaw);
  const double cy = std::cos(cp.yaw);
  const double fx = -sy;
  const double fz = -cy;

  // Vehicle alignment with the checkpoint travel direction (-Z local).
  const double vfx = -std::sin(vehicle.yaw);
  const double vfz = -std::cos(vehicle.yaw);
  const double align = vfx * fx + vfz * fz;
  const double frontZ = localZ - vehicle.frontOffset * std::max(0.0, align);
  const double rearZ = localZ + std::max(0.5, vehicle.length - vehicle.frontOffset) * std::max(0.0, align);

  const bool inCorridor = (std::abs(localX) <= 22.0) && (localZ <= KppLayout::APPROACH_RANGE_M) && (localZ >= -45.0);

  if (!inCorridor) {
    // Player has exited the corridor: reset transit flags and ensure barriers close cleanly.
    if (cp.playerInCorridor) {
      cp.playerInCorridor = false;
      cp.breachedThisTransit = false;
      cp.countryCrossedThisTransit = false;
      if (cp.clearedLaneIdx >= 0 && cp.clearedLaneIdx < KppLayout::LANE_COUNT) {
        KppLane& cl = cp.lanes[static_cast<size_t>(cp.clearedLaneIdx)];
        cl.barrierCleared = false;
        cl.inspectElapsed = 0.0;
      }
      cp.clearedLaneIdx = -1;
    }
    cp.prevLocalZ = localZ;
    cp.prevFrontZ = frontZ;
    lastResult_ = res;
    return res;
  }

  if (!cp.playerInCorridor) {
    cp.playerInCorridor = true;
    cp.breachedThisTransit = false;
    cp.countryCrossedThisTransit = false;
    cp.prevLocalZ = localZ;
    cp.prevFrontZ = frontZ;
  }

  res.nearCheckpoint = true;
  res.checkpointIndex = nearestIdx;
  res.distanceToBooth = localZ - cp.boothZ;
  res.checkpointName = cp.name;
  res.fromCountry = cp.fromCountry;
  res.toCountry = cp.toCountry;

  // Identify active lane when inside the approach funnel or plaza.
  int activeLane = -1;
  if (localZ <= 75.0 && localZ >= -26.0) {
    double bestLat = 1e9;
    for (int i = 0; i < KppLayout::LANE_COUNT; i++) {
      const KppLane& lane = cp.lanes[static_cast<size_t>(i)];
      const double lat = std::abs(localX - lane.localX);
      if (lat <= lane.width * 0.5 + 0.35 && lat < bestLat) {
        bestLat = lat;
        activeLane = i;
      }
    }
  }
  res.laneIndex = activeLane;

  // Auto-lower barrier after driving 18 m past the booth (localZ <= clearExitZ).
  if (cp.clearedLaneIdx >= 0 && cp.clearedLaneIdx < KppLayout::LANE_COUNT && localZ <= cp.clearExitZ) {
    KppLane& cl = cp.lanes[static_cast<size_t>(cp.clearedLaneIdx)];
    cl.barrierCleared = false;
    cl.inspectElapsed = 0.0;
    cl.targetBarrierAngle = (cl.status == KppLaneStatus::OpenPass) ? KppLayout::BARRIER_OPEN_DEG : 0.0;
    cp.clearedLaneIdx = -1;
  }

  // Country border handover once past the barrier line cleanly.
  if (!cp.countryCrossedThisTransit && localZ < -6.0 && align > 0.25) {
    cp.countryCrossedThisTransit = true;
    res.enteredNewCountry = true;
    res.newCountryIso = cp.toCountry;
  }

  // Evaluate lane-specific logic.
  const bool inOpenPass = (activeLane >= 0 && cp.lanes[static_cast<size_t>(activeLane)].status == KppLaneStatus::OpenPass);
  res.advisorySpeedKmh = (localZ > 0.0) ? approachAdvisoryKmh(localZ, inOpenPass) : (inOpenPass ? 40.0 : 20.0);

  if (activeLane >= 0) {
    KppLane& lane = cp.lanes[static_cast<size_t>(activeLane)];
    const bool wrong = isWrongLaneForVehicle(lane.role, vehicle);
    res.wrongLane = wrong;

    // Compliance checks: destination 24/7 daytime headlights and running/ready vehicle.
    const CountryRules& dstRules = countryRulesFor(cp.toCountry);
    res.lightsWarning = dstRules.daytimeLightsMandatory && !vehicle.lowBeam;
    res.engineWarning = !vehicle.engineRunning;

    // 1. Check illegal breach: driving into a RED X closed lane OR past a DOWN barrier (< 45 deg).
    const bool barrierDown = lane.barrierAngle < KppLayout::BARRIER_BREACH_DEG;
    const bool crossingBarrier = (frontZ <= cp.barrierLineZ + 0.25 && rearZ >= cp.barrierLineZ - 0.90) ||
                                 (cp.prevFrontZ > cp.barrierLineZ && frontZ <= cp.barrierLineZ);
    const bool pastBarrier = (localZ < cp.barrierLineZ - 0.15) || (frontZ < cp.barrierLineZ - 0.20);
    const bool enteredClosedBooth = (lane.status == KppLaneStatus::Closed) && (localZ < 2.0) && (localZ > -14.0) &&
                                    (std::abs(vehicle.speed) > 0.4 || pastBarrier);

    if ((barrierDown && (crossingBarrier || (pastBarrier && localZ > -16.0 && align > 0.2))) || enteredClosedBooth) {
      if (barrierDown && crossingBarrier) {
        res.barrierHit = true;
        res.barrierHitSpeed = std::max(std::abs(vehicle.speed), 3.0);
        // Push back along +Z local (= -forward world).
        res.hitNormalX = -fx;
        res.hitNormalZ = -fz;
      }
      if (!cp.breachedThisTransit) {
        cp.breachedThisTransit = true;
        res.justBreached = true;
        lane.alarmTimer = 12.0;
      }
      res.state = KppInspectionState::Breached;
      res.hudKey = "kpp.breach";
      cp.prevLocalZ = localZ;
      cp.prevFrontZ = frontZ;
      lastResult_ = res;
      return res;
    }

    // 2. OpenPass lane (Schengen free flow at 40 km/h).
    if (lane.status == KppLaneStatus::OpenPass) {
      res.advisorySpeedKmh = 40.0;
      if (localZ > 2.0) {
        res.state = KppInspectionState::Approaching;
        res.hudKey = wrong ? "kpp.wrongLane" : "kpp.approach";
      } else {
        res.state = KppInspectionState::Cleared;
        res.hudKey = "";
      }
      cp.prevLocalZ = localZ;
      cp.prevFrontZ = frontZ;
      lastResult_ = res;
      return res;
    }

    // 3. Closed lane warning while still approaching before breach.
    if (lane.status == KppLaneStatus::Closed) {
      res.advisorySpeedKmh = 0.0;
      res.state = KppInspectionState::StopPrompt;
      res.hudKey = "kpp.wrongLane";
      cp.prevLocalZ = localZ;
      cp.prevFrontZ = frontZ;
      lastResult_ = res;
      return res;
    }

    // 4. InspectionRequired lane.
    if (lane.barrierCleared) {
      res.state = KppInspectionState::Cleared;
      res.inspectProgress = 1.0;
      res.inspectRemainingS = 0.0;
      res.advisorySpeedKmh = 20.0;
      if (localZ > -10.0) res.hudKey = "kpp.cleared";
      cp.prevLocalZ = localZ;
      cp.prevFrontZ = frontZ;
      lastResult_ = res;
      return res;
    }

    // Wrong lane blocks inspection clearance (e.g. 40 t TIR truck in PKW car lane).
    if (wrong) {
      res.state = KppInspectionState::StopPrompt;
      res.advisorySpeedKmh = 0.0;
      res.hudKey = "kpp.wrongLane";
      lane.inspectElapsed = 0.0;
      cp.prevLocalZ = localZ;
      cp.prevFrontZ = frontZ;
      lastResult_ = res;
      return res;
    }

    // Stop zone within 3.5 m of booth window (localZ near 0, before the barrier at -4.6 m) and speed < 0.35 m/s.
    const bool inBoothZone = (localZ >= cp.boothZ - 2.0) && (localZ <= cp.boothZ + KppLayout::STOP_WINDOW_TOL);
    const bool stopped = std::abs(vehicle.speed) < KppLayout::STOP_SPEED_MAX;

    if (inBoothZone && stopped) {
      lane.inspectDuration = inspectionDurationFor(cp, vehicle);
      lane.inspectElapsed = std::min(lane.inspectDuration, lane.inspectElapsed + safeDt);
      res.inspectProgress = (lane.inspectDuration > 1e-6) ? std::clamp(lane.inspectElapsed / lane.inspectDuration, 0.0, 1.0) : 1.0;
      res.inspectRemainingS = std::max(0.0, lane.inspectDuration - lane.inspectElapsed);
      res.advisorySpeedKmh = 0.0;

      if (lane.inspectElapsed >= lane.inspectDuration - 1e-9) {
        lane.barrierCleared = true;
        lane.targetBarrierAngle = KppLayout::BARRIER_OPEN_DEG;
        cp.clearedLaneIdx = activeLane;
        res.justCleared = true;
        res.state = KppInspectionState::Cleared;
        res.inspectProgress = 1.0;
        res.inspectRemainingS = 0.0;
        res.hudKey = "kpp.cleared";
      } else {
        res.state = KppInspectionState::Inspecting;
        res.hudKey = "kpp.checking";
      }
    } else if (inBoothZone || (localZ > 0.0 && localZ <= 14.0)) {
      // Prompt driver to come to a complete stop beside the inspection booth.
      res.state = KppInspectionState::StopPrompt;
      res.advisorySpeedKmh = 0.0;
      res.hudKey = "kpp.stop";
    } else if (localZ > 14.0) {
      lane.inspectElapsed = 0.0;
      res.state = KppInspectionState::Approaching;
      res.hudKey = "kpp.approach";
    }
  } else if (localZ > 4.0) {
    // Still in the approach funnel before choosing a lane.
    res.state = KppInspectionState::Approaching;
    res.hudKey = "kpp.approach";
  }

  cp.prevLocalZ = localZ;
  cp.prevFrontZ = frontZ;
  lastResult_ = res;
  return res;
}

}  // namespace fs
