// SPDX-License-Identifier: AGPL-3.0-only
#include "sim/semiauto.h"

#include <algorithm>
#include <cmath>

#include "sim/jsmath.h"
#include "world/types.h"

namespace fs {

namespace {

/** Follow active route first; in free drive prefer straightest outgoing connector (and non-u-turn). */
Connector* bestConnector(const Lane& lane, const std::vector<Connector*>& route) {
  for (Connector* c : route)
    if (c && c->from == &lane) return c;
  if (lane.out.empty()) return nullptr;
  if (lane.out.size() == 1) return lane.out[0];
  Connector* best = nullptr;
  double bestDot = -2.0;
  PolySample endSmp = newPolySample();
  lanePoint(lane, lane.len, endSmp);
  PolySample outSmp = newPolySample();
  for (Connector* c : lane.out) {
    if (!c || !c->to) continue;
    lanePoint(*c->to, std::min(4.0, c->to->len * 0.5), outSmp);
    double score = endSmp.tx * outSmp.tx + endSmp.tz * outSmp.tz;
    if (c->turn == TURN_STRAIGHT) score += 0.35;
    if (score > bestDot) {
      bestDot = score;
      best = c;
    }
  }
  return best;
}

}  // namespace

SemiAutopilot::SemiAutopilot(RuleMonitor& rules, Traffic* traffic) : rules_(rules), traffic_(traffic) {}

void SemiAutopilot::reset() {
  state_ = SemiAutoState{};
  smoothSteer_ = 0;
  smoothBrake_ = 0;
}

Connector* SemiAutopilot::pickOnward(const Lane& lane, const std::vector<Connector*>& route) { return bestConnector(lane, route); }

const SemiAutoState& SemiAutopilot::step(double dt, const Vehicle& v, const double* mpos, const std::vector<Connector*>& route,
                                         DriverInput& drive, const SemiAutoOptions& opts) {
  state_ = SemiAutoState{};
  if (dt <= 0) dt = 1.0 / 60.0;
  dt = std::min(dt, 0.1);

  const double speed = v.speed;
  // Do not interfere while reversing, parked, or almost stopped.
  if (drive.gear < 0 || drive.handbrake > 0.5 || speed < 0.8) {
    smoothSteer_ *= std::max(0.0, 1.0 - dt * 8.0);
    smoothBrake_ *= std::max(0.0, 1.0 - dt * 8.0);
    return state_;
  }

  Lane* const lane = rules_.laneNow();
  if (!lane || lane->len < 0.5) {
    smoothSteer_ *= std::max(0.0, 1.0 - dt * 6.0);
    smoothBrake_ *= std::max(0.0, 1.0 - dt * 6.0);
    return state_;
  }

  state_.active = true;
  const double grip = clamp(opts.grip, 0.35, 1.0);
  const double front = opts.front;
  const double laneS = clamp(rules_.laneFront() - front, 0.0, lane->len);
  const double rx = std::cos(v.yaw);
  const double rz = -std::sin(v.yaw);

  // ---------------------------------------------------------------------------
  // 1. Road & lane keeping (pure-pursuit lookahead + lateral road-edge guard)
  // ---------------------------------------------------------------------------
  const PolySample here = lanePoint(*lane, laneS, smp_);
  // Lane right vector: tangent (tx, tz) rotated +90 deg clockwise in (x, z) is (-tz, tx).
  const double lrx = -here.tz;
  const double lrz = here.tx;
  const double latOffset = (mpos[0] - here.x) * lrx + (mpos[2] - here.z) * lrz;
  state_.latOffset = latOffset;

  // Lookahead point along current lane -> onward connector -> next lane.
  const double lookDist = clamp(6.0 + speed * 0.68, 6.0, 34.0);
  double rem = laneS + lookDist;
  Lane* curLane = lane;
  Connector* curConn = nullptr;
  bool onLane = true;
  PolySample targetSmp = here;
  for (int hops = 0; hops < 6; hops++) {
    if (onLane) {
      if (!curLane) break;
      if (rem <= curLane->len) {
        targetSmp = lanePoint(*curLane, rem, smp_);
        break;
      }
      rem -= curLane->len;
      curConn = pickOnward(*curLane, route);
      if (!curConn) {
        targetSmp = lanePoint(*curLane, curLane->len, smp_);
        break;
      }
      onLane = false;
    } else {
      if (!curConn) break;
      if (rem <= curConn->len) {
        targetSmp = samplePolyline(curConn->pl, rem, smp_);
        break;
      }
      rem -= curConn->len;
      curLane = curConn->to;
      if (!curLane) {
        targetSmp = samplePolyline(curConn->pl, curConn->len, smp_);
        break;
      }
      onLane = true;
    }
  }

  const double dx = targetSmp.x - mpos[0];
  const double dz = targetSmp.z - mpos[2];
  const double localLat = dx * rx + dz * rz;  // + = target is to our right
  const double distSq = std::max(dx * dx + dz * dz, 1.0);
  const double curv = (2.0 * localLat) / distSq;
  const double maxWheel = std::max(0.25, v.spec.maxWheelAngle);
  const double ppSteer = std::atan(v.spec.wheelbase * curv) / maxWheel;
  // Stanley lateral-offset term gives responsive, smooth centering without high-speed oscillation.
  const double stanleySteer = std::atan2(-latOffset * 1.15, std::max(4.5, speed * 0.85)) / maxWheel;
  const double idealSteer = clamp(ppSteer + stanleySteer * 0.55, -1.0, 1.0);

  // Obey user steering:
  //  - If turn indicator is active, yield lane centering so lane changes & turns feel effortless.
  //  - Otherwise gently guide toward the road/lane center; fade centering smoothly when user steers deliberately,
  //    but reinforce when approaching the outer edge of the carriageway without an indicator.
  const double userSteer = drive.steer;
  const double absUser = std::abs(userSteer);
  const double halfLane = std::max(1.2, lane->width * 0.5);
  const bool indicating = opts.indicator != 0;
  double steerGain = 0.0;
  bool edgeGuard = false;
  if (!indicating && speed > 2.2) {
    // Base gentle lane-keeping gain: stronger when hands are mostly straight, fades smoothly under deliberate steering.
    const double baseYield = clamp(1.0 - std::max(0.0, absUser - 0.08) / 0.48, 0.0, 1.0);
    steerGain = 0.62 * baseYield;

    // Road-edge guard: if drifting close to or beyond the lane boundary and not strongly steering back inside,
    // ramp assist back up so the vehicle actively tries to remain on the road.
    const double edgeMargin = std::abs(latOffset) - (halfLane - 0.25);
    const bool driftingOut = (latOffset > 0 && idealSteer < -0.02) || (latOffset < 0 && idealSteer > 0.02);
    if (edgeMargin > 0.0 && driftingOut && absUser < 0.82) {
      const double edgeStrength = clamp(edgeMargin / 0.85, 0.0, 1.0);
      steerGain = std::max(steerGain, 0.45 + 0.45 * edgeStrength);
      edgeGuard = edgeStrength > 0.25;
    }
  }

  const double wantAssistSteer = (idealSteer - userSteer) * steerGain;
  const double steerAlpha = 1.0 - std::exp(-dt * 9.0);
  smoothSteer_ += (wantAssistSteer - smoothSteer_) * steerAlpha;
  // Cap maximum corrective torque so user can still steer firmly when needed.
  const double maxDelta = edgeGuard ? 0.68 : 0.48;
  const double appliedSteer = clamp(smoothSteer_, -maxDelta, maxDelta);
  if (std::abs(appliedSteer) > 0.015) {
    drive.steer = clamp(userSteer + appliedSteer, -1.0, 1.0);
    state_.steerAssist = appliedSteer;
    state_.reason = edgeGuard ? "edge" : "lane";
  }

  // ---------------------------------------------------------------------------
  // 2. Predictive curve, junction turn & forward obstacle safe-speed scan
  // ---------------------------------------------------------------------------
  constexpr double STEP = 5.0;
  constexpr int SPAN = 2;
  const double aLatMax = (opts.heavy ? 2.3 : 4.2) * grip;
  const double aBrakeMax = (opts.heavy ? 5.2 : 7.6) * grip;
  const double comfEase = (opts.heavy ? 1.5 : 2.1) * grip;
  const double reach = std::min(220.0, (speed * speed) / (2.0 * comfEase) + 45.0);
  const int maxSamples = std::min(48, static_cast<int>(std::ceil(reach / STEP)) + 2 * SPAN + 1);

  Lane* pLane = lane;
  Connector* pConn = nullptr;
  bool pOnLane = true;
  double s = laneS;
  int count = 0;
  double distWalked = 0.0;

  double worstReqDecel = 0.0;
  double limitingSafeSpeed = 1e9;
  std::string brakeReason;

  const auto considerCap = [&](double safeV, double distAhead, const char* why) {
    if (safeV < limitingSafeSpeed) limitingSafeSpeed = safeV;
    if (speed <= safeV + 0.3) return;
    const double d = std::max(1.5, distAhead);
    const double req = (speed * speed - safeV * safeV) / (2.0 * d);
    if (req > worstReqDecel) {
      worstReqDecel = req;
      brakeReason = why;
    }
  };

  while (count < maxSamples && (pLane || pConn)) {
    const double len = pOnLane ? pLane->len : pConn->len;
    if (s > len) {
      s -= len;
      if (pOnLane) {
        pConn = pickOnward(*pLane, route);
        // Sharp junction turn ahead: enforce comfortable junction entry speed.
        if (pConn && pConn->turn != TURN_STRAIGHT) {
          const double turnV = (opts.heavy ? 5.5 : 8.2) * std::sqrt(grip);
          considerCap(turnV, std::max(1.0, distWalked - 3.0), "curve");
        }
        pLane = nullptr;
      } else {
        pLane = pConn->to;
        pConn = nullptr;
      }
      pOnLane = !pOnLane;
      continue;
    }
    const PolySample sp = pOnLane ? lanePoint(*pLane, s, smp_) : samplePolyline(pConn->pl, s, smp_);
    sampleDir_[static_cast<size_t>(count * 2)] = static_cast<float>(sp.tx);
    sampleDir_[static_cast<size_t>(count * 2 + 1)] = static_cast<float>(sp.tz);
    count++;
    s += STEP;
    distWalked += STEP;
  }

  for (int i = SPAN; i + SPAN < count; i++) {
    const size_t a = static_cast<size_t>((i - SPAN) * 2);
    const size_t b = static_cast<size_t>((i + SPAN) * 2);
    const double dot = clamp(static_cast<double>(sampleDir_[a]) * static_cast<double>(sampleDir_[b]) +
                                 static_cast<double>(sampleDir_[a + 1]) * static_cast<double>(sampleDir_[b + 1]),
                             -1.0, 1.0);
    const double turnAngle = std::acos(dot);
    if (turnAngle < 0.045) continue;
    const double chord = 2.0 * SPAN * STEP;
    const double kappa = turnAngle / chord;
    const double vSafe = std::sqrt(aLatMax / std::max(kappa, 1e-4));
    const double dToBend = std::max(1.5, (i - SPAN) * STEP - 3.0);
    considerCap(vSafe, dToBend, "curve");
  }

  // Forward traffic / obstacle check (if traffic manager is attached)
  if (traffic_) {
    me_.x = mpos[0];
    me_.z = mpos[2];
    me_.yaw = v.yaw;
    me_.v = speed;
    me_.length = v.spec.length.value_or(4.5);
    me_.width = v.spec.width.value_or(1.8);
    me_.lane = lane;
    me_.s = laneS;
    me_.conn = pickOnward(*lane, route);
    const Traffic::Ahead ahead = traffic_->aheadOf(me_, std::min(120.0, reach));
    if (std::isfinite(ahead.gap) && ahead.gap < 110.0) {
      const double leadV = std::max(0.0, ahead.v);
      const double margin = 4.0 + speed * 0.45;
      const double stopDist = std::max(1.0, ahead.gap - margin);
      if (speed > leadV + 0.5) {
        const double req = (speed * speed - leadV * leadV) / (2.0 * stopDist);
        if (req > worstReqDecel) {
          worstReqDecel = req;
          limitingSafeSpeed = std::min(limitingSafeSpeed, leadV);
          brakeReason = "obstacle";
        }
      }
    }
  }

  state_.safeSpeed = limitingSafeSpeed;
  state_.reqDecel = worstReqDecel;

  // ---------------------------------------------------------------------------
  // 3. Proportional brake-assist coefficient & autonomous overspeed braking
  // ---------------------------------------------------------------------------
  // Required normalized braking force for the upcoming bend / obstacle (0..1).
  const double neededBrake = clamp(worstReqDecel / std::max(1.0, aBrakeMax), 0.0, 1.0);
  const double userBrake = drive.brake;
  double targetAutoBrake = 0.0;
  double brakeCoeff = 1.0;

  if (userBrake > 0.02 && worstReqDecel > 0.8) {
    // User is actively braking for an upcoming bend/hazard: scale braking proportionally to what is actually needed!
    if (neededBrake > userBrake) {
      const double urgency = clamp((worstReqDecel - 0.8) / (aBrakeMax * 0.65), 0.35, 1.0);
      const double assisted = clamp(userBrake + (neededBrake - userBrake) * urgency, userBrake, 1.0);
      brakeCoeff = assisted / std::max(0.02, userBrake);
      targetAutoBrake = assisted;
    } else {
      // User already applies enough braking: respect user command (slight proportional moderation only if light bend).
      brakeCoeff = clamp(neededBrake / std::max(0.02, userBrake), 0.65, 1.0);
      targetAutoBrake = userBrake;
    }
  } else if (worstReqDecel > 1.35) {
    // User is NOT braking (or still pressing gas) while approaching too fast for the bend/obstacle:
    // taper throttle smoothly first (1.35..1.85 m/s^2), then apply autonomous proportional braking (> 1.85 m/s^2)!
    const double throttleScale = clamp(1.0 - (worstReqDecel - 1.35) / 0.65, 0.0, 1.0);
    drive.throttle *= throttleScale;
    if (worstReqDecel > 1.85) {
      drive.throttle = 0.0;
      const double excessBrake = clamp((worstReqDecel - 1.55) / (aBrakeMax * 0.72), 0.10, 1.0);
      targetAutoBrake = std::max(neededBrake, excessBrake);
      brakeCoeff = 1.0 + targetAutoBrake;
      if (brakeReason.empty()) brakeReason = "overspeed";
    }
  }

  // Smooth brake actuation (fast onset on emergency, smooth release).
  const double rate = targetAutoBrake > smoothBrake_ ? 14.0 : 8.0;
  smoothBrake_ += (targetAutoBrake - smoothBrake_) * (1.0 - std::exp(-dt * rate));
  if (smoothBrake_ < 0.01 && targetAutoBrake == 0.0) smoothBrake_ = 0.0;

  state_.brakeCoeff = brakeCoeff;
  if (smoothBrake_ > userBrake + 0.01) {
    drive.brake = clamp(smoothBrake_, 0.0, 1.0);
    state_.brakeAssist = drive.brake;
    if (!brakeReason.empty()) state_.reason = brakeReason;
    // Prevent stalling a manual gearbox if autonomous braking slows down near idle.
    if (v.spec.transmission == "manual" && speed < 4.5 && v.rpm < 1150.0) drive.clutch = 1.0;
  } else if (userBrake > 0.02 && brakeCoeff > 1.05) {
    state_.brakeAssist = drive.brake;
    if (!brakeReason.empty()) state_.reason = brakeReason;
  }

  return state_;
}

}  // namespace fs
