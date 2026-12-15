// SPDX-License-Identifier: AGPL-3.0-only
#include "game/crashinspector.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace fs {

namespace {

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

std::string fmtDouble(double v, int prec = 1) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.*f", prec, v);
  return std::string(buf);
}

std::string fmtMetric(double v, int prec, const char* unit) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.*f %s", prec, v, unit);
  return std::string(buf);
}

}  // namespace

CrashInspectorSession::CrashInspectorSession() = default;

const std::vector<CrashComponentInfo>& CrashInspectorSession::componentCatalog() {
  static const std::vector<CrashComponentInfo> kCatalog = {
      {CrashComponentId::WholeCar, "whole_car", "Whole Car", false},
      {CrashComponentId::Radiator, "radiator", "Radiator", true},
      {CrashComponentId::Engine, "engine", "Engine", true},
      {CrashComponentId::FrontBumper, "front_bumper", "Front Bumper", false},
      {CrashComponentId::Hood, "hood", "Hood", false},
      {CrashComponentId::FrameRails, "frame_rails", "Frame Rails", true},
      {CrashComponentId::FrontLeftFender, "front_left_fender", "Front Left Fender", false},
      {CrashComponentId::FrontRightFender, "front_right_fender", "Front Right Fender", false},
      {CrashComponentId::Doors, "doors", "Doors", false},
      {CrashComponentId::Roof, "roof", "Roof", false},
      {CrashComponentId::Trunk, "trunk", "Trunk", false},
      {CrashComponentId::RearBumper, "rear_bumper", "Rear Bumper", false},
      {CrashComponentId::Windscreen, "windscreen", "Windscreen", false},
      {CrashComponentId::SuspensionWheels, "suspension_wheels", "Suspension / Wheels", false},
      {CrashComponentId::Airbag, "airbag", "Airbag", false},
  };
  return kCatalog;
}

const CrashComponentInfo& CrashInspectorSession::componentInfo(CrashComponentId id) {
  const auto& cat = componentCatalog();
  const int idx = static_cast<int>(id);
  if (idx >= 0 && idx < static_cast<int>(cat.size())) return cat[static_cast<size_t>(idx)];
  return cat[0];
}

const char* CrashInspectorSession::componentLabel(CrashComponentId id) { return componentInfo(id).label; }
const char* CrashInspectorSession::componentKey(CrashComponentId id) { return componentInfo(id).key; }
bool CrashInspectorSession::isInternalComponent(CrashComponentId id) { return componentInfo(id).internal; }

const char* CrashInspectorSession::statusLabel(CrashComponentStatus st) {
  switch (st) {
    case CrashComponentStatus::Intact: return "Intact";
    case CrashComponentStatus::Deformed: return "Deformed";
    case CrashComponentStatus::Critical: return "Critical";
    case CrashComponentStatus::RupturedDetached: return "Ruptured / Detached";
  }
  return "Intact";
}

const char* CrashInspectorSession::severityKey(CrashEventSeverity sev) {
  switch (sev) {
    case CrashEventSeverity::Info: return "info";
    case CrashEventSeverity::Warning: return "warning";
    case CrashEventSeverity::Critical: return "critical";
  }
  return "info";
}

const std::vector<double>& CrashInspectorSession::playbackSpeedPills() {
  static const std::vector<double> kSpeeds = {0.05, 0.1, 0.25, 0.5, 1.0};
  return kSpeeds;
}

void CrashInspectorSession::setMaxFrames(size_t maxFrames) {
  maxFrames_ = std::clamp(maxFrames, size_t{16}, size_t{1200});
  while (frames_.size() > maxFrames_) frames_.pop_front();
  if (playhead_ >= static_cast<int>(frames_.size())) playhead_ = static_cast<int>(frames_.size()) - 1;
}

void CrashInspectorSession::clear() {
  frames_.clear();
  events_.clear();
  playhead_ = -1;
  clockSec_ = 0.0;
  peakImpactG_ = 0.0;
  prevSpeedMs_ = 0.0;
  hasPrevSpeed_ = false;
  recordedImpact_ = false;
  lastImpactSec_ = -1.0;
  autoFrozen_ = false;
  autoFreezeDeadlineSec_ = -1.0;
  recording_ = true;
  inspecting_ = false;
  playing_ = false;
  playbackAccumSec_ = 0.0;
  diff_ = FrameDiffState{};
  if (rig_) rig_->setInspectorView(false);
}

void CrashInspectorSession::startRecording(bool clearExisting) {
  if (inspecting_) {
    inspecting_ = false;
    if (rig_) rig_->setInspectorView(false);
  }
  if (clearExisting) {
    frames_.clear();
    events_.clear();
    playhead_ = -1;
    clockSec_ = 0.0;
    peakImpactG_ = 0.0;
    prevSpeedMs_ = 0.0;
    hasPrevSpeed_ = false;
    recordedImpact_ = false;
    lastImpactSec_ = -1.0;
    diff_ = FrameDiffState{};
  }
  autoFrozen_ = false;
  autoFreezeDeadlineSec_ = -1.0;
  recording_ = true;
  playing_ = false;
}

void CrashInspectorSession::freeze() {
  recording_ = false;
  autoFrozen_ = false;
  playing_ = false;
  if (!frames_.empty() && (playhead_ < 0 || playhead_ >= static_cast<int>(frames_.size()))) {
    playhead_ = static_cast<int>(frames_.size()) - 1;
  }
}

void CrashInspectorSession::setPlaying(bool playing) {
  if (frames_.empty()) {
    playing_ = false;
    return;
  }
  playing_ = playing;
  playbackAccumSec_ = 0.0;
  if (playing_ && playhead_ >= static_cast<int>(frames_.size()) - 1) {
    playhead_ = 0;
  }
}

void CrashInspectorSession::pushEvent(double timeSec, CrashComponentId comp, CrashEventSeverity sev,
                                      const std::string& desc) {
  CrashEvent ev;
  ev.timeSec = std::max(0.0, timeSec);
  ev.component = comp;
  ev.severity = sev;
  ev.componentLabel = componentLabel(comp);
  ev.description = desc;
  events_.push_back(std::move(ev));
  if (events_.size() > 240) {
    events_.erase(events_.begin(), events_.begin() + 40);
  }
}

bool CrashInspectorSession::record(const CrashInspectorRecordInput& in) {
  if (!recording_ || inspecting_ || !in.rig) return false;

  CrashFrameSnapshot snap;
  snap.timeSec = (in.explicitTimeSec >= 0.0) ? in.explicitTimeSec : clockSec_;
  if (in.explicitTimeSec >= 0.0) clockSec_ = in.explicitTimeSec;
  else clockSec_ += std::max(0.0, in.dtSec);

  snap.pos = {in.carPos.x, in.carPos.y, in.carPos.z};
  snap.quat = {in.carQuat.x, in.carQuat.y, in.carQuat.z, in.carQuat.w};
  snap.vel = {in.carVel.x, in.carVel.y, in.carVel.z};
  Euler eu;
  eu.setFromQuaternion(in.carQuat, Euler::YXZ);
  snap.yawRad = eu.y;
  snap.pitchRad = eu.x;
  snap.rollRad = eu.z;
  snap.speedKmh = in.carVel.length() * 3.6;

  in.rig->captureDamageState(snap.damage);
  if (in.health) {
    snap.health = *in.health;
  } else {
    snap.health.repairAll();
    in.rig->syncToHealth(snap.health);
  }
  snap.damage.windscreenCrack = std::max(snap.damage.windscreenCrack, snap.health.windscreenCrack);

  // Derive instantaneous impact G if caller did not provide one.
  double instG = in.impactG;
  if (instG < 0.0) {
    const double speedMs = in.carVel.length();
    if (in.localImpact && in.localImpact->speed > 1.8) {
      const double pulse = std::clamp(0.085 - clamp01((in.localImpact->speed - 28.0) / 55.0) * 0.032, 0.052, 0.085);
      instG = (in.localImpact->speed / pulse) / 9.81;
    } else if (hasPrevSpeed_ && in.dtSec > 1e-4) {
      const double decel = std::max(0.0, prevSpeedMs_ - speedMs) / in.dtSec;
      if (decel > 8.0) instG = decel / 9.81;
    } else if (snap.health.peakG > 0.0 && snap.damage.jbeam.cascade.maxNodeDisp > 0.002) {
      instG = snap.health.peakG;
    } else {
      instG = 0.0;
    }
    prevSpeedMs_ = speedMs;
    hasPrevSpeed_ = true;
  }
  snap.impactG = std::max(0.0, instG);
  if (snap.impactG > peakImpactG_) peakImpactG_ = snap.impactG;

  // Ring buffer push.
  if (frames_.size() >= maxFrames_) {
    frames_.pop_front();
  }
  frames_.push_back(std::move(snap));
  const CrashFrameSnapshot& stored = frames_.back();
  playhead_ = static_cast<int>(frames_.size()) - 1;

  detectEvents(stored, in);
  updateAutoFreeze();
  return true;
}

bool CrashInspectorSession::record(const VehicleDamageRig& rig, const VehicleHealth& health, const Vector3& carPos,
                                   const Quaternion& carQuat, const Vector3& carVel, double dtSec, double impactG,
                                   double explicitTimeSec) {
  CrashInspectorRecordInput in;
  in.rig = &rig;
  in.health = &health;
  in.carPos = carPos;
  in.carQuat = carQuat;
  in.carVel = carVel;
  in.dtSec = dtSec;
  in.impactG = impactG;
  in.explicitTimeSec = explicitTimeSec;
  return record(in);
}

void CrashInspectorSession::notifyImpact(const LocalImpact& imp, double impactG) {
  if (imp.speed < 2.0) return;
  double g = impactG;
  if (g < 0.0) {
    const double pulse = std::clamp(0.085 - clamp01((imp.speed - 28.0) / 55.0) * 0.032, 0.052, 0.085);
    g = (imp.speed / pulse) / 9.81;
  }
  peakImpactG_ = std::max(peakImpactG_, g);
  recordedImpact_ = true;
  lastImpactSec_ = clockSec_;
  if (autoFreezeEnabled_) autoFreezeDeadlineSec_ = clockSec_ + autoFreezeDelaySec_;
  if (diff_.impactLogged && clockSec_ - lastImpactSec_ < 0.08) return;
  diff_.impactLogged = true;

  CrashComponentId comp = CrashComponentId::WholeCar;
  std::string desc;
  char buf[128];
  const double kmh = imp.speed * 3.6;
  if (imp.roof || imp.geometry == ImpactGeometry::RolloverRoof) {
    comp = CrashComponentId::Roof;
    std::snprintf(buf, sizeof buf, "Roof Rollover Impact (%.0f G)", g);
  } else if (imp.geometry == ImpactGeometry::RearEnd || imp.lz > 1.0) {
    comp = CrashComponentId::RearBumper;
    std::snprintf(buf, sizeof buf, "Rear Bumper Impact (%.0f G, %.0f km/h)", g, kmh);
  } else if (imp.geometry == ImpactGeometry::SideTBone || std::abs(imp.nx) > 0.72) {
    comp = CrashComponentId::Doors;
    std::snprintf(buf, sizeof buf, "Side Intrusion Impact (%.0f G, %.0f km/h)", g, kmh);
  } else if (imp.geometry == ImpactGeometry::RigidPole || imp.pole) {
    comp = CrashComponentId::FrontBumper;
    std::snprintf(buf, sizeof buf, "Rigid Pole Impact (%.0f G)", g);
  } else if (imp.geometry == ImpactGeometry::OffsetBarrier) {
    comp = CrashComponentId::FrontBumper;
    std::snprintf(buf, sizeof buf, "Offset Barrier Impact (%.0f G)", g);
  } else {
    comp = CrashComponentId::FrontBumper;
    std::snprintf(buf, sizeof buf, "Front Bumper Impact (%.0f G)", g);
  }
  desc = buf;
  // Avoid duplicating if same timestamp & component already recorded.
  if (!events_.empty() && events_.back().component == comp && std::abs(events_.back().timeSec - clockSec_) < 0.004 &&
      events_.back().severity == CrashEventSeverity::Critical) {
    return;
  }
  pushEvent(clockSec_, comp, CrashEventSeverity::Critical, desc);
}

void CrashInspectorSession::detectEvents(const CrashFrameSnapshot& frame, const CrashInspectorRecordInput& in) {
  const double t = frame.timeSec;
  const JBeamCascade& cas = frame.damage.jbeam.cascade;
  const VehicleHealth& h = frame.health;

  // 1. Impact start detection
  const bool hasCrush = (cas.maxCrushCm > 0.35 || frame.damage.maxVertexDisp > 0.0015 || h.totalDamage > 0.004 || h.peakG > 0.5);
  const bool hasExplicitImpact = in.localImpact && in.localImpact->speed >= 2.0;
  const bool bigCrushJump = diff_.initialized && ((!hasExplicitImpact && diff_.brokenBeamsSeen == 0 && cas.buckledBeams >= 2 && frame.impactG > 5.0));

  if ((hasExplicitImpact || bigCrushJump || (frame.impactG > 5.0 && hasCrush)) && !diff_.impactLogged) {
    diff_.impactLogged = true;
    recordedImpact_ = true;
    lastImpactSec_ = t;
    if (autoFreezeEnabled_) autoFreezeDeadlineSec_ = t + autoFreezeDelaySec_;
    const double gVal = frame.impactG > 0.5 ? frame.impactG : std::max(h.peakG, 1.0);
    CrashComponentId comp = CrashComponentId::FrontBumper;
    std::string desc;
    char buf[128];
    if (in.localImpact) {
      const LocalImpact& li = *in.localImpact;
      const double kmh = li.speed * 3.6;
      if (li.roof || li.geometry == ImpactGeometry::RolloverRoof) {
        comp = CrashComponentId::Roof;
        std::snprintf(buf, sizeof buf, "Roof Rollover Impact (%.0f G)", gVal);
      } else if (li.geometry == ImpactGeometry::RearEnd || li.lz > 1.0) {
        comp = CrashComponentId::RearBumper;
        std::snprintf(buf, sizeof buf, "Rear Bumper Impact (%.0f G, %.0f km/h)", gVal, kmh);
      } else if (li.geometry == ImpactGeometry::SideTBone || std::abs(li.nx) > 0.72) {
        comp = CrashComponentId::Doors;
        std::snprintf(buf, sizeof buf, "Side Impact (%.0f G, %.0f km/h)", gVal, kmh);
      } else if (li.geometry == ImpactGeometry::RigidPole || li.pole) {
        comp = CrashComponentId::FrontBumper;
        std::snprintf(buf, sizeof buf, "Rigid Pole Impact (%.0f G)", gVal);
      } else if (li.geometry == ImpactGeometry::OffsetBarrier) {
        comp = CrashComponentId::FrontBumper;
        std::snprintf(buf, sizeof buf, "Offset Barrier Impact (%.0f G)", gVal);
      } else {
        comp = CrashComponentId::FrontBumper;
        std::snprintf(buf, sizeof buf, "Front Bumper Impact (%.0f G)", gVal);
      }
    } else {
      const auto& jn = frame.damage.jbeam.nodes;
      const double frontZ = std::max({jn[JB_F_BUMP_C].pos.z - jn[JB_F_BUMP_C].restPos.z,
                                      jn[JB_F_BUMP_CL].pos.z - jn[JB_F_BUMP_CL].restPos.z,
                                      jn[JB_F_BUMP_CR].pos.z - jn[JB_F_BUMP_CR].restPos.z});
      const double rearZ = std::max({jn[JB_R_BUMP_C].restPos.z - jn[JB_R_BUMP_C].pos.z,
                                     jn[JB_R_BUMP_L].restPos.z - jn[JB_R_BUMP_L].pos.z,
                                     jn[JB_R_BUMP_R].restPos.z - jn[JB_R_BUMP_R].pos.z});
      const double sideX = std::max(std::abs(jn[JB_MID_BELT_L].pos.x - jn[JB_MID_BELT_L].restPos.x),
                                    std::abs(jn[JB_MID_BELT_R].pos.x - jn[JB_MID_BELT_R].restPos.x));
      if (rearZ > frontZ * 1.15 && rearZ > 0.03) {
        comp = CrashComponentId::RearBumper;
        std::snprintf(buf, sizeof buf, "Rear Bumper Impact (%.0f G)", gVal);
      } else if (sideX > frontZ * 1.15 && sideX > 0.03) {
        comp = CrashComponentId::Doors;
        std::snprintf(buf, sizeof buf, "Side Impact (%.0f G)", gVal);
      } else {
        comp = CrashComponentId::FrontBumper;
        std::snprintf(buf, sizeof buf, "Front Bumper Impact (%.0f G)", gVal);
      }
    }
    pushEvent(t, comp, CrashEventSeverity::Critical, buf);
  } else if (hasCrush && !diff_.impactLogged && diff_.initialized) {
    diff_.impactLogged = true;
    recordedImpact_ = true;
    lastImpactSec_ = t;
    if (autoFreezeEnabled_) autoFreezeDeadlineSec_ = t + autoFreezeDelaySec_;
  }

  // 2. Radiator damage & rupture
  if (cas.radiatorRuptured && !diff_.radiatorRuptured) {
    diff_.radiatorRuptured = true;
    pushEvent(t, CrashComponentId::Radiator, CrashEventSeverity::Critical, "Radiator Ruptured");
  } else if (!cas.radiatorRuptured && !diff_.coolantLeakLogged && h.fluidLeakCoolant && h.radiatorHealth < 0.55) {
    diff_.coolantLeakLogged = true;
    pushEvent(t, CrashComponentId::Radiator, CrashEventSeverity::Warning, "Coolant Leak Detected");
  }
  if (cas.radiatorDamage > diff_.radiatorPeakDamage + 0.08 && cas.radiatorDamage >= 0.12 && !cas.radiatorRuptured &&
      !diff_.radiatorRuptured && !diff_.coolantLeakLogged && cas.radiatorDamage < 0.36) {
    diff_.radiatorPeakDamage = cas.radiatorDamage;
    pushEvent(t, CrashComponentId::Radiator, CrashEventSeverity::Warning, "Radiator Damaged");
  } else {
    diff_.radiatorPeakDamage = std::max(diff_.radiatorPeakDamage, cas.radiatorDamage);
  }

  // 3. Oil pan / engine critical
  if (cas.oilPanRuptured && !diff_.oilPanRuptured) {
    diff_.oilPanRuptured = true;
    pushEvent(t, CrashComponentId::Engine, CrashEventSeverity::Critical, "Oil Pan Ruptured");
  }
  if (h.engineHealth < 0.35 && !diff_.engineCriticalLogged) {
    diff_.engineCriticalLogged = true;
    pushEvent(t, CrashComponentId::Engine, CrashEventSeverity::Critical, "Engine Critical Damage");
  }

  // 4. Hood tent / panels (Deformed / Dangling / Detached)
  if (cas.hoodTentLift > 0.04 && !diff_.hoodTentLogged) {
    diff_.hoodTentLogged = true;
    pushEvent(t, CrashComponentId::Hood, CrashEventSeverity::Warning, "Hood Buckled");
  }
  struct PanelWatch {
    PanelSlot slot;
    CrashComponentId comp;
    const char* name;
  };
  static constexpr PanelWatch kPanels[] = {
      {PanelSlot::Hood, CrashComponentId::Hood, "Hood"},
      {PanelSlot::Trunk, CrashComponentId::Trunk, "Trunk"},
      {PanelSlot::DoorFL, CrashComponentId::Doors, "Front Left Door"},
      {PanelSlot::DoorFR, CrashComponentId::Doors, "Front Right Door"},
      {PanelSlot::DoorRL, CrashComponentId::Doors, "Rear Left Door"},
      {PanelSlot::DoorRR, CrashComponentId::Doors, "Rear Right Door"},
      {PanelSlot::FrontBumper, CrashComponentId::FrontBumper, "Front Bumper"},
      {PanelSlot::RearBumper, CrashComponentId::RearBumper, "Rear Bumper"},
  };
  for (const PanelWatch& pw : kPanels) {
    const size_t idx = static_cast<size_t>(pw.slot);
    const PanelStage cur = frame.damage.panels[idx].stage;
    const PanelStage prev = diff_.initialized ? diff_.panelStage[idx] : PanelStage::Intact;
    if (cur > prev) {
      if (cur == PanelStage::Dangling) {
        pushEvent(t, pw.comp, CrashEventSeverity::Warning, std::string(pw.name) + " Dangling");
      } else if (cur == PanelStage::Detached) {
        pushEvent(t, pw.comp, CrashEventSeverity::Critical, std::string(pw.name) + " Detached");
      }
    }
    diff_.panelStage[idx] = cur;
  }

  // 5. Frame rail buckling & beam fractures
  if (cas.buckledBeams >= 4 && !diff_.frameBuckledLogged) {
    diff_.frameBuckledLogged = true;
    pushEvent(t, CrashComponentId::FrameRails, CrashEventSeverity::Warning, "Frame Rails Buckling");
  }
  if (cas.brokenBeams > diff_.brokenBeamsSeen) {
    const int delta = cas.brokenBeams - diff_.brokenBeamsSeen;
    diff_.brokenBeamsSeen = cas.brokenBeams;
    pushEvent(t, CrashComponentId::FrameRails, CrashEventSeverity::Critical,
              "Frame Beam Fractured (" + std::to_string(delta) + " broken, " + std::to_string(cas.brokenBeams) + " total)");
  }
  diff_.buckledBeamsSeen = cas.buckledBeams;

  // 6. SRS Airbag deployment
  if (frame.damage.airbagDeployed && !diff_.airbagDeployed) {
    diff_.airbagDeployed = true;
    pushEvent(t, CrashComponentId::Airbag, CrashEventSeverity::Warning, "Airbag Deployed");
  }

  // 7. Windscreen crack / shatter
  const double win = std::max(frame.damage.windscreenCrack, h.windscreenCrack);
  if (win > 0.22 && !diff_.windscreenCracked) {
    diff_.windscreenCracked = true;
    pushEvent(t, CrashComponentId::Windscreen, CrashEventSeverity::Warning, "Windscreen Cracked");
  }
  if (win > 0.72 && !diff_.windscreenShattered) {
    diff_.windscreenShattered = true;
    pushEvent(t, CrashComponentId::Windscreen, CrashEventSeverity::Critical, "Windscreen Shattered");
  }

  // 8. Wheels sheared
  static constexpr const char* kCornerNames[4] = {"FL", "FR", "RL", "RR"};
  for (int c = 0; c < 4; c++) {
    const size_t idx = static_cast<size_t>(c);
    const bool sheared = frame.damage.detachedWheels[idx] || cas.wheelSheared[idx];
    if (sheared && !diff_.wheelSheared[idx]) {
      diff_.wheelSheared[idx] = true;
      pushEvent(t, CrashComponentId::SuspensionWheels, CrashEventSeverity::Critical,
                std::string("Wheel ") + kCornerNames[c] + " Sheared");
    }
  }

  // 9. Corner lamp kill
  for (int c = 0; c < 4; c++) {
    const size_t idx = static_cast<size_t>(c);
    if (cas.lampState[idx] == LampDamageState::Killed && diff_.lampState[idx] != LampDamageState::Killed) {
      diff_.lampState[idx] = LampDamageState::Killed;
      pushEvent(t, c < 2 ? CrashComponentId::FrontBumper : CrashComponentId::RearBumper, CrashEventSeverity::Info,
                std::string(c < 2 ? "Headlight " : "Taillight ") + kCornerNames[c] + " Shattered");
    } else if (cas.lampState[idx] == LampDamageState::Flickering && diff_.lampState[idx] == LampDamageState::Intact) {
      diff_.lampState[idx] = LampDamageState::Flickering;
    }
  }

  // 10. Cabin crush
  if (frame.damage.cabinCrushed && !diff_.cabinCrushed) {
    diff_.cabinCrushed = true;
    pushEvent(t, CrashComponentId::Roof, CrashEventSeverity::Critical, "Safety Cell / Cabin Crushed");
  }

  diff_.initialized = true;
}

void CrashInspectorSession::updateAutoFreeze() {
  if (!recording_ || !autoFreezeEnabled_ || autoFreezeDeadlineSec_ < 0.0 || frames_.empty()) return;
  if (frames_.back().timeSec >= autoFreezeDeadlineSec_) {
    recording_ = false;
    autoFrozen_ = true;
    playhead_ = static_cast<int>(frames_.size()) - 1;
  }
}

const CrashFrameSnapshot* CrashInspectorSession::currentFrame() const {
  if (frames_.empty() || playhead_ < 0 || playhead_ >= static_cast<int>(frames_.size())) return nullptr;
  return &frames_[static_cast<size_t>(playhead_)];
}

const CrashFrameSnapshot& CrashInspectorSession::frameAt(size_t idx) const {
  const size_t clamped = std::min(idx, frames_.empty() ? size_t{0} : frames_.size() - 1);
  return frames_[clamped];
}

double CrashInspectorSession::durationSec() const {
  if (frames_.size() < 2) return 0.0;
  return std::max(0.0, frames_.back().timeSec - frames_.front().timeSec);
}

double CrashInspectorSession::currentTimeSec() const {
  const CrashFrameSnapshot* f = currentFrame();
  return f ? f->timeSec : 0.0;
}

int CrashInspectorSession::impactFrameIndex() const {
  if (frames_.empty()) return -1;
  if (lastImpactSec_ >= 0.0) {
    const int idx = frameIndexForTime(lastImpactSec_);
    if (idx >= 0) return idx;
  }
  // Fallback: peak impact G or first non-zero crush frame.
  int bestIdx = -1;
  double bestG = 0.0;
  for (size_t i = 0; i < frames_.size(); i++) {
    if (frames_[i].impactG > bestG) {
      bestG = frames_[i].impactG;
      bestIdx = static_cast<int>(i);
    }
  }
  return bestIdx >= 0 ? bestIdx : playhead_;
}

int CrashInspectorSession::frameIndexForTime(double timeSec) const {
  if (frames_.empty()) return -1;
  if (timeSec <= frames_.front().timeSec) return 0;
  if (timeSec >= frames_.back().timeSec) return static_cast<int>(frames_.size()) - 1;
  int best = 0;
  double bestDiff = 1e9;
  for (int i = 0; i < static_cast<int>(frames_.size()); i++) {
    const double d = std::abs(frames_[static_cast<size_t>(i)].timeSec - timeSec);
    if (d < bestDiff) {
      bestDiff = d;
      best = i;
    }
  }
  return best;
}

const VehicleHealth& CrashInspectorSession::scrubbedHealth() const {
  static const VehicleHealth kDefaultHealth = [] {
    VehicleHealth h;
    h.repairAll();
    return h;
  }();
  const CrashFrameSnapshot* f = currentFrame();
  return f ? f->health : kDefaultHealth;
}

void CrashInspectorSession::enterInspectMode(VehicleDamageRig* rigIn) {
  if (rigIn) rig_ = rigIn;
  inspecting_ = true;
  recording_ = false;
  playing_ = false;
  if (!frames_.empty() && (playhead_ < 0 || playhead_ >= static_cast<int>(frames_.size()))) {
    playhead_ = static_cast<int>(frames_.size()) - 1;
  }
  applyPlayheadToRig();
}

void CrashInspectorSession::exitInspectMode(VehicleDamageRig* rigIn) {
  inspecting_ = false;
  playing_ = false;
  VehicleDamageRig* targetRig = rigIn ? rigIn : rig_;
  if (targetRig) targetRig->setInspectorView(false);
}

void CrashInspectorSession::applyPlayheadToRig(VehicleDamageRig* rigIn) {
  VehicleDamageRig* targetRig = rigIn ? rigIn : rig_;
  if (!targetRig) return;
  const CrashFrameSnapshot* f = currentFrame();
  if (!f) {
    targetRig->setInspectorView(inspecting_, selectedComponent_, xrayShell_, showJBeamCage_);
    return;
  }
  targetRig->applyDamageState(f->damage, true);
  const CrashComponentAnalysis an = analyzeCurrent(selectedComponent_);
  cameraTargetLocal_ = an.focusLocalPos;
  cameraTargetDistance_ = (selectedComponent_ == CrashComponentId::WholeCar) ? 5.4 : 2.2;
  targetRig->setInspectorView(inspecting_, selectedComponent_, xrayShell_, showJBeamCage_);
  targetRig->setInspectorHighlight(an.integrity01);
}

void CrashInspectorSession::scrubToFrame(int index, VehicleDamageRig* rigIn) {
  if (frames_.empty()) return;
  playing_ = false;
  playhead_ = std::clamp(index, 0, static_cast<int>(frames_.size()) - 1);
  applyPlayheadToRig(rigIn);
}

void CrashInspectorSession::scrubToTime(double timeSec, VehicleDamageRig* rigIn) {
  const int idx = frameIndexForTime(timeSec);
  if (idx >= 0) scrubToFrame(idx, rigIn);
}

void CrashInspectorSession::stepFrame(int delta, VehicleDamageRig* rigIn) {
  if (frames_.empty()) return;
  playing_ = false;
  const int cur = (playhead_ < 0) ? static_cast<int>(frames_.size()) - 1 : playhead_;
  scrubToFrame(cur + delta, rigIn);
}

void CrashInspectorSession::goToStart(VehicleDamageRig* rigIn) { scrubToFrame(0, rigIn); }
void CrashInspectorSession::goToEnd(VehicleDamageRig* rigIn) {
  if (frames_.empty()) return;
  scrubToFrame(static_cast<int>(frames_.size()) - 1, rigIn);
}

void CrashInspectorSession::stepPlayback(double dtSec, VehicleDamageRig* rigIn) {
  if (!playing_ || frames_.size() < 2 || dtSec <= 0.0) return;
  playbackAccumSec_ += dtSec * playbackSpeed_;
  const int last = static_cast<int>(frames_.size()) - 1;
  if (playhead_ < 0) playhead_ = 0;
  while (playhead_ < last && playbackAccumSec_ > 0.0) {
    const double dtFrame = (playhead_ + 1 < static_cast<int>(frames_.size()))
                               ? std::max(1e-4, frames_[static_cast<size_t>(playhead_ + 1)].timeSec -
                                                    frames_[static_cast<size_t>(playhead_)].timeSec)
                               : (1.0 / 60.0);
    if (playbackAccumSec_ + 1e-9 < dtFrame) break;
    playbackAccumSec_ -= dtFrame;
    playhead_++;
  }
  if (playhead_ >= last) {
    playhead_ = last;
    if (inspecting_) applyPlayheadToRig(rigIn);
    return;
  }
  applyPlayheadToRig(rigIn);
}

void CrashInspectorSession::selectComponent(CrashComponentId id, VehicleDamageRig* rigIn) {
  selectedComponent_ = id;
  // Internal components (Radiator, Engine, Frame Rails) auto-enable the ghost X-ray outer
  // shell so they are visible inside the engine bay; whole car / exterior panels default opaque.
  xrayShell_ = isInternalComponent(id);
  if (inspecting_) {
    applyPlayheadToRig(rigIn);
  } else if (!frames_.empty()) {
    const CrashComponentAnalysis an = analyzeCurrent(id);
    cameraTargetLocal_ = an.focusLocalPos;
    cameraTargetDistance_ = (id == CrashComponentId::WholeCar) ? 5.4 : 2.2;
  }
}

void CrashInspectorSession::setXrayShell(bool on, VehicleDamageRig* rigIn) {
  xrayShell_ = on;
  if (inspecting_) applyPlayheadToRig(rigIn);
}

void CrashInspectorSession::toggleXrayShell(VehicleDamageRig* rigIn) { setXrayShell(!xrayShell_, rigIn); }

void CrashInspectorSession::setShowJBeamCage(bool on, VehicleDamageRig* rigIn) {
  showJBeamCage_ = on;
  if (inspecting_) applyPlayheadToRig(rigIn);
}

void CrashInspectorSession::toggleShowJBeamCage(VehicleDamageRig* rigIn) { setShowJBeamCage(!showJBeamCage_, rigIn); }

CrashComponentAnalysis CrashInspectorSession::analyzeComponent(const CrashFrameSnapshot& frame, CrashComponentId id) const {
  CrashComponentAnalysis out;
  out.component = id;
  out.componentName = componentLabel(id);

  const DamageRigSnapshot& dmg = frame.damage;
  const JBeamStateSnapshot& jb = dmg.jbeam;
  const JBeamCascade& cas = jb.cascade;
  const VehicleHealth& h = frame.health;
  const auto& nodes = jb.nodes;
  const auto& beams = jb.beams;

  auto nodeDisp = [&](int idNode) -> double {
    const size_t idx = static_cast<size_t>(std::clamp(idNode, 0, JB_NODE_COUNT - 1));
    return nodes[idx].pos.distanceTo(nodes[idx].restPos);
  };
  auto nodePos = [&](int idNode) -> Vector3 {
    return nodes[static_cast<size_t>(std::clamp(idNode, 0, JB_NODE_COUNT - 1))].pos;
  };

  // Helper: count broken/buckled beams touching a set of nodes.
  auto countBeamsForNodes = [&](const std::vector<int>& ids, int& outBroken, int& outBuckled) {
    outBroken = 0;
    outBuckled = 0;
    for (const JBeamBeamState& bm : beams) {
      bool touches = false;
      for (int nid : ids) {
        if (bm.a == nid || bm.b == nid) {
          touches = true;
          break;
        }
      }
      if (!touches) continue;
      if (bm.broken) outBroken++;
      else if (bm.buckled) outBuckled++;
    }
  };

  auto finalizeStatus = [&](bool detachedOrRuptured, double integrity, bool critical) {
    out.integrity01 = clamp01(integrity);
    out.integrityPct = std::round(out.integrity01 * 1000.0) * 0.1;
    if (detachedOrRuptured) out.status = CrashComponentStatus::RupturedDetached;
    else if (critical || out.integrity01 < 0.45) out.status = CrashComponentStatus::Critical;
    else if (out.integrity01 < 0.92 || out.deformationMm > 12.0 || out.brokenBeams > 0 || out.buckledBeams > 0)
      out.status = CrashComponentStatus::Deformed;
    else out.status = CrashComponentStatus::Intact;
    out.statusLabel = statusLabel(out.status);
  };

  switch (id) {
    case CrashComponentId::WholeCar: {
      int broken = 0, buckled = 0;
      for (const JBeamBeamState& bm : beams) {
        if (bm.broken) broken++;
        else if (bm.buckled) buckled++;
      }
      out.brokenBeams = broken;
      out.buckledBeams = buckled;
      out.deformationMm = cas.maxCrushCm * 10.0;
      const double integ = clamp01(1.0 - (cas.maxNodeDisp * 0.42 + cas.buckledBeams * 0.012 +
                                          cas.brokenBeams * 0.055 + (1.0 - h.engineHealth) * 0.18));
      out.focusLocalPos.set(0.0, dmg.yMin + dmg.height * 0.45, 0.0);
      const int detachedPanels = [&] {
        int c = 0;
        for (const PanelStateSnapshot& p : dmg.panels)
          if (p.stage == PanelStage::Detached) c++;
        return c;
      }();
      const bool wrecked = (integ < 0.12 || dmg.cabinCrushed || detachedPanels >= 5);
      finalizeStatus(dmg.cabinCrushed && integ < 0.20, integ, wrecked);
      out.metrics.push_back({"Overall Integrity", fmtDouble(out.integrityPct, 0) + "%"});
      out.metrics.push_back({"Peak Crush", fmtMetric(cas.maxCrushCm, 1, "cm")});
      out.metrics.push_back({"Speed", fmtMetric(frame.speedKmh, 0, "km/h")});
      out.metrics.push_back({"Instant / Peak G", fmtDouble(frame.impactG, 1) + " G / " + fmtDouble(h.peakG, 1) + " G"});
      out.metrics.push_back({"Beams Broken / Buckled", std::to_string(broken) + " / " + std::to_string(buckled)});
      out.metrics.push_back({"Panels Detached", std::to_string(detachedPanels) + " / 10"});
      out.metrics.push_back({"Coolant / Oil Leak", std::string(h.fluidLeakCoolant ? "YES" : "NO") + " / " +
                                                     std::string(h.fluidLeakOil ? "YES" : "NO")});
      break;
    }

    case CrashComponentId::Radiator: {
      const std::vector<int> ids = {JB_F_CORE_L, JB_F_CORE_C, JB_F_CORE_R, JB_F_BUMP_C};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double coreDisp = std::max({nodeDisp(JB_F_CORE_L), nodeDisp(JB_F_CORE_C), nodeDisp(JB_F_CORE_R)});
      out.deformationMm = coreDisp * 1000.0;
      const double radDmg = clamp01(std::max({cas.radiatorDamage, 1.0 - h.radiatorHealth, (1.0 - h.fanHealth) * 0.85}));
      const double integ = clamp01(1.0 - radDmg);
      const Vector3 corePos = nodePos(JB_F_CORE_C);
      out.focusLocalPos.set(corePos.x, dmg.yMin + std::max(0.30, corePos.y), corePos.z + 0.04);
      const bool ruptured = cas.radiatorRuptured || h.fluidLeakCoolant || h.radiatorHealth < 0.35;
      finalizeStatus(ruptured, integ, radDmg > 0.55);
      out.metrics.push_back({"Radiator Health", fmtDouble(clamp01(h.radiatorHealth) * 100.0, 0) + "%"});
      out.metrics.push_back({"Cooling Fan", fmtDouble(clamp01(h.fanHealth) * 100.0, 0) + "%"});
      out.metrics.push_back({"Coolant Level", fmtDouble(clamp01(h.coolantLevel) * 100.0, 0) + "%"});
      out.metrics.push_back({"Core Support Crush", fmtMetric(coreDisp * 100.0, 1, "cm")});
      out.metrics.push_back({"Rupture State", ruptured ? "RUPTURED" : "SEALED"});
      out.metrics.push_back({"JBeam Core Disp", fmtMetric(out.deformationMm, 1, "mm")});
      break;
    }

    case CrashComponentId::Engine: {
      const std::vector<int> ids = {JB_F_ENG_C, JB_F_CORE_C, JB_F_RAIL_L, JB_F_RAIL_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double engDisp = nodeDisp(JB_F_ENG_C);
      out.deformationMm = std::max(engDisp, nodeDisp(JB_F_CORE_C) * 0.6) * 1000.0;
      const double engDmg = clamp01(std::max({1.0 - h.engineHealth, 1.0 - h.oilPanHealth,
                                              cas.oilPanDamage * 0.8, (1.0 - h.oilLevel) * 0.9}));
      const double integ = clamp01(1.0 - engDmg);
      const Vector3 engPos = nodePos(JB_F_ENG_C);
      out.focusLocalPos.set(engPos.x, dmg.yMin + std::max(0.42, engPos.y + 0.14), engPos.z + 0.12);
      const bool ruptured = cas.oilPanRuptured || h.fluidLeakOil || h.engineHealth < 0.22;
      finalizeStatus(ruptured, integ, engDmg > 0.50);
      out.metrics.push_back({"Engine Health", fmtDouble(clamp01(h.engineHealth) * 100.0, 0) + "%"});
      out.metrics.push_back({"Oil Pan Health", fmtDouble(clamp01(h.oilPanHealth) * 100.0, 0) + "%"});
      out.metrics.push_back({"Oil Level", fmtDouble(clamp01(h.oilLevel) * 100.0, 0) + "%"});
      out.metrics.push_back({"Oil Temp", fmtMetric(h.oilTemp, 0, "C")});
      out.metrics.push_back({"Engine Cradle Push", fmtMetric(engDisp * 100.0, 1, "cm")});
      out.metrics.push_back({"Oil Pan", ruptured ? "RUPTURED" : (h.oilPanHealth < 0.65 ? "LEAKING" : "INTACT")});
      break;
    }

    case CrashComponentId::FrontBumper: {
      const std::vector<int> ids = {JB_F_BUMP_L, JB_F_BUMP_CL, JB_F_BUMP_C, JB_F_BUMP_CR, JB_F_BUMP_R,
                                    JB_F_CORE_L, JB_F_CORE_C, JB_F_CORE_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double disp = std::max({nodeDisp(JB_F_BUMP_L), nodeDisp(JB_F_BUMP_CL), nodeDisp(JB_F_BUMP_C),
                                    nodeDisp(JB_F_BUMP_CR), nodeDisp(JB_F_BUMP_R)});
      out.deformationMm = disp * 1000.0;
      const PanelStateSnapshot& fb = dmg.panels[static_cast<size_t>(PanelSlot::FrontBumper)];
      const double zoneCrush = std::max({h.zoneCrush[0], h.zoneCrush[1], h.zoneCrush[2]});
      const double dmg01 = clamp01(std::max({fb.damage, zoneCrush * 0.85, disp * 1.1}));
      const double integ = clamp01(1.0 - dmg01);
      const Vector3 bp = nodePos(JB_F_BUMP_C);
      out.focusLocalPos.set(bp.x, dmg.yMin + std::max(0.28, bp.y), bp.z - 0.05);
      finalizeStatus(fb.stage == PanelStage::Detached, integ, fb.stage == PanelStage::Dangling || dmg01 > 0.65);
      out.metrics.push_back({"Panel Stage", fb.stage == PanelStage::Detached ? "Detached"
                                : (fb.stage == PanelStage::Dangling ? "Dangling"
                                : (fb.stage == PanelStage::Deformed ? "Deformed" : "Intact"))});
      out.metrics.push_back({"Panel Damage", fmtDouble(clamp01(fb.damage) * 100.0, 0) + "%"});
      out.metrics.push_back({"Center Push-in", fmtMetric(std::max(0.0, nodePos(JB_F_BUMP_C).z - nodes[JB_F_BUMP_C].restPos.z) * 100.0, 1, "cm")});
      out.metrics.push_back({"Zone Crush FC", fmtDouble(clamp01(h.zoneCrush[1]) * 100.0, 0) + "%"});
      out.metrics.push_back({"Headlamp FL / FR", std::string(cas.lampState[0] == LampDamageState::Killed ? "DEAD" : (cas.lampState[0] == LampDamageState::Flickering ? "FLICK" : "OK")) + " / " +
                                                  std::string(cas.lampState[1] == LampDamageState::Killed ? "DEAD" : (cas.lampState[1] == LampDamageState::Flickering ? "FLICK" : "OK"))});
      break;
    }

    case CrashComponentId::Hood: {
      const std::vector<int> ids = {JB_HOOD_MID, JB_F_CORE_L, JB_F_CORE_C, JB_F_CORE_R, JB_COWL_L, JB_COWL_C, JB_COWL_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double disp = std::max(nodeDisp(JB_HOOD_MID), nodeDisp(JB_F_CORE_C) * 0.7);
      out.deformationMm = std::max(disp * 1000.0, cas.hoodTentLift * 1000.0);
      const PanelStateSnapshot& hp = dmg.panels[static_cast<size_t>(PanelSlot::Hood)];
      const double dmg01 = clamp01(std::max({hp.damage, cas.hoodTentLift * 1.4, disp * 0.9}));
      const double integ = clamp01(1.0 - dmg01);
      const Vector3 hm = nodePos(JB_HOOD_MID);
      out.focusLocalPos.set(hm.x, hm.y + 0.09, hm.z);
      finalizeStatus(hp.stage == PanelStage::Detached, integ, hp.stage == PanelStage::Dangling || dmg01 > 0.65);
      out.metrics.push_back({"V-Tent Lift", fmtMetric(cas.hoodTentLift * 100.0, 1, "cm")});
      out.metrics.push_back({"Panel Stage", hp.stage == PanelStage::Detached ? "Detached"
                                : (hp.stage == PanelStage::Dangling ? "Dangling"
                                : (hp.stage == PanelStage::Deformed ? "Deformed" : "Intact"))});
      out.metrics.push_back({"Hinge Angle", fmtMetric(hp.angle * 57.2958, 1, "deg")});
      out.metrics.push_back({"Twist Roll", fmtMetric(hp.twistRoll * 57.2958, 1, "deg")});
      out.metrics.push_back({"Node Displacement", fmtMetric(out.deformationMm, 1, "mm")});
      break;
    }

    case CrashComponentId::FrameRails: {
      const std::vector<int> ids = {JB_F_RAIL_L, JB_F_RAIL_R, JB_FW_SILL_L, JB_FW_SILL_R, JB_MID_SILL_L, JB_MID_SILL_R,
                                    JB_R_RAIL_L, JB_R_RAIL_R, JB_F_CORE_L, JB_F_CORE_C, JB_F_CORE_R,
                                    JB_F_BUMP_CL, JB_F_BUMP_CR, JB_R_BUMP_L, JB_R_BUMP_C, JB_R_BUMP_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double disp = std::max({nodeDisp(JB_F_RAIL_L), nodeDisp(JB_F_RAIL_R), nodeDisp(JB_R_RAIL_L), nodeDisp(JB_R_RAIL_R)});
      out.deformationMm = disp * 1000.0;
      const double dmg01 = clamp01(disp * 0.95 + out.buckledBeams * 0.022 + out.brokenBeams * 0.11);
      const double integ = clamp01(1.0 - dmg01);
      const Vector3 rl = nodePos(JB_F_RAIL_L);
      const Vector3 rr = nodePos(JB_F_RAIL_R);
      out.focusLocalPos.set((rl.x + rr.x) * 0.5, (rl.y + rr.y) * 0.5 + 0.05, (rl.z + rr.z) * 0.5);
      finalizeStatus(cas.brokenBeams >= 4 && disp > 0.6, integ, disp > 0.45 || out.brokenBeams >= 2);
      out.metrics.push_back({"Front Rail L / R", fmtMetric(nodeDisp(JB_F_RAIL_L) * 100.0, 1, "cm") + " / " +
                                                   fmtMetric(nodeDisp(JB_F_RAIL_R) * 100.0, 1, "cm")});
      out.metrics.push_back({"Rear Rail L / R", fmtMetric(nodeDisp(JB_R_RAIL_L) * 100.0, 1, "cm") + " / " +
                                                  fmtMetric(nodeDisp(JB_R_RAIL_R) * 100.0, 1, "cm")});
      out.metrics.push_back({"Axial Euler Buckling", std::to_string(cas.buckledBeams) + " beams"});
      out.metrics.push_back({"Fractured Beams", std::to_string(cas.brokenBeams) + " total"});
      out.metrics.push_back({"Firewall Push", fmtMetric(nodeDisp(JB_FW_TUNNEL) * 100.0, 1, "cm")});
      break;
    }

    case CrashComponentId::FrontLeftFender: {
      const std::vector<int> ids = {JB_F_STRUT_L, JB_F_CORE_L, JB_F_BUMP_L, JB_F_BUMP_CL, JB_COWL_L};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double disp = std::max({nodeDisp(JB_F_STRUT_L), nodeDisp(JB_F_CORE_L), nodeDisp(JB_F_BUMP_L)});
      out.deformationMm = disp * 1000.0;
      const double dmg01 = clamp01(std::max(h.zoneCrush[0], disp * 1.05));
      const double integ = clamp01(1.0 - dmg01);
      const Vector3 sp = nodePos(JB_F_STRUT_L);
      out.focusLocalPos.set(sp.x - 0.06, sp.y + 0.02, sp.z - 0.18);
      finalizeStatus(false, integ, dmg01 > 0.72);
      out.metrics.push_back({"Crush Zone FL", fmtDouble(clamp01(h.zoneCrush[0]) * 100.0, 0) + "%"});
      out.metrics.push_back({"Strut Tower Disp", fmtMetric(nodeDisp(JB_F_STRUT_L) * 100.0, 1, "cm")});
      out.metrics.push_back({"Outer Corner Push", fmtMetric(nodeDisp(JB_F_BUMP_L) * 100.0, 1, "cm")});
      out.metrics.push_back({"Headlamp FL", cas.lampState[0] == LampDamageState::Killed ? "SHATTERED" : (cas.lampState[0] == LampDamageState::Flickering ? "FLICKERING" : "INTACT")});
      break;
    }

    case CrashComponentId::FrontRightFender: {
      const std::vector<int> ids = {JB_F_STRUT_R, JB_F_CORE_R, JB_F_BUMP_R, JB_F_BUMP_CR, JB_COWL_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double disp = std::max({nodeDisp(JB_F_STRUT_R), nodeDisp(JB_F_CORE_R), nodeDisp(JB_F_BUMP_R)});
      out.deformationMm = disp * 1000.0;
      const double dmg01 = clamp01(std::max(h.zoneCrush[2], disp * 1.05));
      const double integ = clamp01(1.0 - dmg01);
      const Vector3 sp = nodePos(JB_F_STRUT_R);
      out.focusLocalPos.set(sp.x + 0.06, sp.y + 0.02, sp.z - 0.18);
      finalizeStatus(false, integ, dmg01 > 0.72);
      out.metrics.push_back({"Crush Zone FR", fmtDouble(clamp01(h.zoneCrush[2]) * 100.0, 0) + "%"});
      out.metrics.push_back({"Strut Tower Disp", fmtMetric(nodeDisp(JB_F_STRUT_R) * 100.0, 1, "cm")});
      out.metrics.push_back({"Outer Corner Push", fmtMetric(nodeDisp(JB_F_BUMP_R) * 100.0, 1, "cm")});
      out.metrics.push_back({"Headlamp FR", cas.lampState[1] == LampDamageState::Killed ? "SHATTERED" : (cas.lampState[1] == LampDamageState::Flickering ? "FLICKERING" : "INTACT")});
      break;
    }

    case CrashComponentId::Doors: {
      const std::vector<int> ids = {JB_COWL_L, JB_COWL_R, JB_MID_BELT_L, JB_MID_BELT_R, JB_MID_SILL_L, JB_MID_SILL_R,
                                    JB_R_STRUT_L, JB_R_STRUT_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double disp = std::max({nodeDisp(JB_MID_BELT_L), nodeDisp(JB_MID_BELT_R), nodeDisp(JB_COWL_L), nodeDisp(JB_COWL_R)});
      out.deformationMm = disp * 1000.0;
      double maxPanelDmg = 0.0;
      bool anyDetached = false;
      const PanelSlot doorSlots[4] = {PanelSlot::DoorFL, PanelSlot::DoorFR, PanelSlot::DoorRL, PanelSlot::DoorRR};
      for (PanelSlot s : doorSlots) {
        const PanelStateSnapshot& dp = dmg.panels[static_cast<size_t>(s)];
        maxPanelDmg = std::max(maxPanelDmg, dp.damage);
        if (dp.stage == PanelStage::Detached) anyDetached = true;
      }
      const double dmg01 = clamp01(std::max({maxPanelDmg, (h.zoneCrush[3] + h.zoneCrush[4]) * 0.75, disp * 1.0}));
      const double integ = clamp01(1.0 - dmg01);
      const Vector3 bl = nodePos(JB_MID_BELT_L);
      const Vector3 br = nodePos(JB_MID_BELT_R);
      const double sideSign = nodeDisp(JB_MID_BELT_L) >= nodeDisp(JB_MID_BELT_R) ? -1.0 : 1.0;
      out.focusLocalPos.set(sideSign * (dmg.width * 0.5 + 0.06), (bl.y + br.y) * 0.5, (bl.z + br.z) * 0.5);
      finalizeStatus(anyDetached, integ, maxPanelDmg > 0.65 || anyDetached);
      out.metrics.push_back({"Door FL / FR", std::to_string(static_cast<int>(dmg.panels[static_cast<size_t>(PanelSlot::DoorFL)].stage)) + " / " +
                                                std::to_string(static_cast<int>(dmg.panels[static_cast<size_t>(PanelSlot::DoorFR)].stage))});
      out.metrics.push_back({"Door RL / RR", std::to_string(static_cast<int>(dmg.panels[static_cast<size_t>(PanelSlot::DoorRL)].stage)) + " / " +
                                                std::to_string(static_cast<int>(dmg.panels[static_cast<size_t>(PanelSlot::DoorRR)].stage))});
      out.metrics.push_back({"Beltline Intrusion", fmtMetric(disp * 100.0, 1, "cm")});
      out.metrics.push_back({"Side Zones L / R", fmtDouble(clamp01(h.zoneCrush[3]) * 100.0, 0) + "% / " + fmtDouble(clamp01(h.zoneCrush[4]) * 100.0, 0) + "%"});
      break;
    }

    case CrashComponentId::Roof: {
      const std::vector<int> ids = {JB_ROOF_A_L, JB_ROOF_A_C, JB_ROOF_A_R, JB_ROOF_B_L, JB_ROOF_B_R, JB_ROOF_C_L, JB_ROOF_C_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      double disp = 0.0;
      for (int nid : ids) disp = std::max(disp, nodeDisp(nid));
      out.deformationMm = disp * 1000.0;
      const double dmg01 = clamp01(std::max(h.zoneCrush[8], disp * 1.25));
      const double integ = clamp01(1.0 - dmg01);
      const Vector3 ac = nodePos(JB_ROOF_A_C);
      const Vector3 bc = Vector3((nodePos(JB_ROOF_B_L).x + nodePos(JB_ROOF_B_R).x) * 0.5,
                                 (nodePos(JB_ROOF_B_L).y + nodePos(JB_ROOF_B_R).y) * 0.5, nodePos(JB_ROOF_B_L).z);
      out.focusLocalPos.set(0.0, (ac.y + bc.y) * 0.5, (ac.z + bc.z) * 0.5);
      finalizeStatus(dmg.cabinCrushed, integ, disp > 0.22 || dmg.cabinCrushed);
      out.metrics.push_back({"Roof Zone Crush", fmtDouble(clamp01(h.zoneCrush[8]) * 100.0, 0) + "%"});
      out.metrics.push_back({"Max Roof Deflection", fmtMetric(disp * 100.0, 1, "cm")});
      out.metrics.push_back({"A / B / C Beams Broken", std::to_string(out.brokenBeams)});
      out.metrics.push_back({"Cabin Crushed", dmg.cabinCrushed ? "YES" : "NO"});
      break;
    }

    case CrashComponentId::Trunk: {
      const std::vector<int> ids = {JB_TRUNK_L, JB_TRUNK_C, JB_TRUNK_R, JB_R_DECK_C, JB_R_BUMP_C, JB_R_RAIL_L, JB_R_RAIL_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double disp = std::max({nodeDisp(JB_TRUNK_C), nodeDisp(JB_TRUNK_L), nodeDisp(JB_TRUNK_R), nodeDisp(JB_R_DECK_C)});
      out.deformationMm = disp * 1000.0;
      const PanelStateSnapshot& tp = dmg.panels[static_cast<size_t>(PanelSlot::Trunk)];
      const double dmg01 = clamp01(std::max({tp.damage, h.zoneCrush[6] * 0.85, disp * 1.2}));
      const double integ = clamp01(1.0 - dmg01);
      const Vector3 tc = nodePos(JB_TRUNK_C);
      out.focusLocalPos.set(tc.x, tc.y + 0.04, tc.z - 0.06);
      finalizeStatus(tp.stage == PanelStage::Detached, integ, tp.stage == PanelStage::Dangling || dmg01 > 0.65);
      out.metrics.push_back({"Trunk Stage", tp.stage == PanelStage::Detached ? "Detached"
                                  : (tp.stage == PanelStage::Dangling ? "Dangling"
                                  : (tp.stage == PanelStage::Deformed ? "Deformed" : "Intact"))});
      out.metrics.push_back({"Trunk Deck Push", fmtMetric(disp * 100.0, 1, "cm")});
      out.metrics.push_back({"Zone Crush RC", fmtDouble(clamp01(h.zoneCrush[6]) * 100.0, 0) + "%"});
      break;
    }

    case CrashComponentId::RearBumper: {
      const std::vector<int> ids = {JB_R_BUMP_L, JB_R_BUMP_C, JB_R_BUMP_R, JB_R_RAIL_L, JB_R_RAIL_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double disp = std::max({nodeDisp(JB_R_BUMP_L), nodeDisp(JB_R_BUMP_C), nodeDisp(JB_R_BUMP_R)});
      out.deformationMm = disp * 1000.0;
      const PanelStateSnapshot& rb = dmg.panels[static_cast<size_t>(PanelSlot::RearBumper)];
      const double dmg01 = clamp01(std::max({rb.damage, h.zoneCrush[6] * 0.80, disp * 1.15}));
      const double integ = clamp01(1.0 - dmg01);
      const Vector3 bp = nodePos(JB_R_BUMP_C);
      out.focusLocalPos.set(bp.x, dmg.yMin + std::max(0.28, bp.y), bp.z + 0.05);
      finalizeStatus(rb.stage == PanelStage::Detached, integ, rb.stage == PanelStage::Dangling || dmg01 > 0.65);
      out.metrics.push_back({"Rear Bumper Stage", rb.stage == PanelStage::Detached ? "Detached"
                                      : (rb.stage == PanelStage::Dangling ? "Dangling"
                                      : (rb.stage == PanelStage::Deformed ? "Deformed" : "Intact"))});
      out.metrics.push_back({"Rear Push-in", fmtMetric(disp * 100.0, 1, "cm")});
      out.metrics.push_back({"Taillamps RL / RR", std::string(cas.lampState[2] == LampDamageState::Killed ? "DEAD" : "OK") + " / " +
                                                      std::string(cas.lampState[3] == LampDamageState::Killed ? "DEAD" : "OK")});
      break;
    }

    case CrashComponentId::Windscreen: {
      const std::vector<int> ids = {JB_COWL_L, JB_COWL_C, JB_COWL_R, JB_ROOF_A_L, JB_ROOF_A_C, JB_ROOF_A_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double disp = std::max({nodeDisp(JB_COWL_C), nodeDisp(JB_ROOF_A_C)});
      out.deformationMm = disp * 1000.0;
      const double crack = clamp01(std::max(h.windscreenCrack, dmg.windscreenCrack));
      const double dmg01 = clamp01(std::max(crack, disp * 1.2));
      const double integ = clamp01(1.0 - dmg01);
      const Vector3 cc = nodePos(JB_COWL_C);
      const Vector3 ac = nodePos(JB_ROOF_A_C);
      out.focusLocalPos.set(0.0, (cc.y + ac.y) * 0.5, (cc.z + ac.z) * 0.5);
      finalizeStatus(crack >= 0.78, integ, crack > 0.45 || disp > 0.18);
      out.metrics.push_back({"Crack Severity", fmtDouble(crack * 100.0, 0) + "%"});
      out.metrics.push_back({"Glass State", crack > 0.72 ? "SHATTERED" : (crack > 0.22 ? "CRACKED" : "CLEAR")});
      out.metrics.push_back({"Cowl Push-back", fmtMetric(nodeDisp(JB_COWL_C) * 100.0, 1, "cm")});
      out.metrics.push_back({"Header Drop", fmtMetric(-std::min(0.0, nodePos(JB_ROOF_A_C).y - nodes[JB_ROOF_A_C].restPos.y) * 100.0, 1, "cm")});
      break;
    }

    case CrashComponentId::SuspensionWheels: {
      const std::vector<int> ids = {JB_F_RAIL_L, JB_F_RAIL_R, JB_R_RAIL_L, JB_R_RAIL_R,
                                    JB_F_STRUT_L, JB_F_STRUT_R, JB_R_STRUT_L, JB_R_STRUT_R};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      double disp = 0.0;
      for (int nid : ids) disp = std::max(disp, nodeDisp(nid));
      out.deformationMm = disp * 1000.0;
      double maxWheelDmg = 0.0;
      int detachedCount = 0;
      int blownCount = 0;
      double worstCamber = 0.0, worstToe = 0.0;
      for (int c = 0; c < 4; c++) {
        const size_t idx = static_cast<size_t>(c);
        const double wd = clamp01(std::max({cas.wheelDamage[idx], h.suspBend[idx], h.wheelDamage[idx]}));
        maxWheelDmg = std::max(maxWheelDmg, wd);
        if (dmg.detachedWheels[idx] || cas.wheelSheared[idx] || h.wheelDetached[idx]) detachedCount++;
        if (h.tyreBlown[idx]) blownCount++;
        worstCamber = std::max(worstCamber, std::abs(cas.wheelCamberRad[idx]));
        worstToe = std::max(worstToe, std::abs(cas.wheelToeRad[idx]));
      }
      const double dmg01 = clamp01(std::max({maxWheelDmg, detachedCount > 0 ? 0.92 : 0.0, disp * 0.8}));
      const double integ = clamp01(1.0 - dmg01);
      const bool detached = detachedCount > 0;
      const int worstCorner = std::max_element(cas.wheelDamage.begin(), cas.wheelDamage.end()) - cas.wheelDamage.begin();
      const double sx = (worstCorner % 2 == 0) ? -1.0 : 1.0;
      const double sz = (worstCorner < 2) ? (dmg.zFront + dmg.length * 0.21) : (dmg.zRear - dmg.length * 0.21);
      out.focusLocalPos.set(sx * (dmg.width * 0.48), dmg.yMin + 0.34, sz);
      finalizeStatus(detached, integ, maxWheelDmg > 0.68);
      out.metrics.push_back({"Wheels Detached", std::to_string(detachedCount) + " / 4"});
      out.metrics.push_back({"Tyres Blown", std::to_string(blownCount) + " / 4"});
      out.metrics.push_back({"Max Camber", fmtMetric(worstCamber * 57.2958, 1, "deg")});
      out.metrics.push_back({"Max Toe", fmtMetric(worstToe * 57.2958, 1, "deg")});
      out.metrics.push_back({"FL/Fr/RL/RR Damage", fmtDouble(cas.wheelDamage[0] * 100.0, 0) + "% / " +
                                                      fmtDouble(cas.wheelDamage[1] * 100.0, 0) + "% / " +
                                                      fmtDouble(cas.wheelDamage[2] * 100.0, 0) + "% / " +
                                                      fmtDouble(cas.wheelDamage[3] * 100.0, 0) + "%"});
      break;
    }

    case CrashComponentId::Airbag: {
      const std::vector<int> ids = {JB_COWL_L, JB_COWL_C, JB_COWL_R, JB_FW_TUNNEL};
      countBeamsForNodes(ids, out.brokenBeams, out.buckledBeams);
      const double disp = nodeDisp(JB_COWL_L);
      out.deformationMm = disp * 1000.0;
      const bool deployed = dmg.airbagDeployed || h.airbagDeployed;
      const double dmg01 = deployed ? clamp01(std::max(0.72, disp * 1.6)) : clamp01(disp * 0.6);
      const double integ = deployed ? 0.0 : clamp01(1.0 - dmg01 * 0.5);
      const Vector3 cc = nodePos(JB_COWL_L);
      out.focusLocalPos.set(-dmg.width * 0.20, dmg.yMin + dmg.height * 0.57, cc.z + dmg.length * 0.42);
      finalizeStatus(false, integ, deployed);
      out.metrics.push_back({"SRS Airbag", deployed ? "DEPLOYED" : "STOWED"});
      out.metrics.push_back({"Inflation Scale", fmtDouble(dmg.airbagInflate, 2)});
      out.metrics.push_back({"Trigger Threshold", "> 35 km/h frontal"});
      out.metrics.push_back({"Bulkhead Intrusion", fmtMetric(disp * 100.0, 1, "cm")});
      break;
    }

    default:
      finalizeStatus(false, 1.0, false);
      break;
  }

  return out;
}

CrashComponentAnalysis CrashInspectorSession::analyzeCurrent(CrashComponentId id) const {
  const CrashFrameSnapshot* f = currentFrame();
  if (f) return analyzeComponent(*f, id);
  return analyzeComponent(CrashFrameSnapshot{}, id);
}

}  // namespace fs
