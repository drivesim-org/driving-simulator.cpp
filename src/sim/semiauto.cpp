// SPDX-License-Identifier: AGPL-3.0-only
#include "sim/semiauto.h"

#include <algorithm>
#include <cmath>

#include "core/jsmath.h"
#include "world/types.h"
#include "world/world.h"

namespace fs {

namespace {

double computeConnectorLateral(const Lane& lane, const Connector& c) {
  if (!c.to) return 0.0;
  PolySample endSmp = newPolySample();
  lanePoint(lane, lane.len, endSmp);
  const double lrx = -endSmp.tz;
  const double lrz = endSmp.tx;

  PolySample outSmp = newPolySample();
  if (c.len > 2.5) samplePolyline(c.pl, std::min(c.len, 12.0), outSmp);
  else lanePoint(*c.to, std::min(c.to->len, 10.0), outSmp);

  PolySample nextSmp = newPolySample();
  lanePoint(*c.to, std::min(c.to->len, 10.0), nextSmp);

  const double latDir1 = outSmp.tx * lrx + outSmp.tz * lrz;
  const double latDir2 = nextSmp.tx * lrx + nextSmp.tz * lrz;
  const double dx = nextSmp.x - endSmp.x;
  const double dz = nextSmp.z - endSmp.z;
  const double len = std::max(4.0, std::hypot(dx, dz));
  const double latDisp = (dx * lrx + dz * lrz) / len;
  return latDir1 * 0.35 + latDir2 * 0.35 + latDisp * 0.30;
}

/** True when connector `c` diverges toward `side` (+1 right, -1 left), including shallow highway off-ramps. */
bool isBranchOnSide(const Lane& lane, const Connector& c, int side) {
  if (side == 0 || !c.to || c.turn == TURN_UTURN) return false;
  if (side > 0 && c.turn == TURN_RIGHT) return true;
  if (side < 0 && c.turn == TURN_LEFT) return true;
  if (lane.out.size() > 1) {
    const double lat = computeConnectorLateral(lane, c);
    if (side > 0 && lat > 0.09) return true;
    if (side < 0 && lat < -0.09) return true;
  }
  return false;
}

/** Follow turn-signal / exit intent first, then active route, else straightest non-U-turn continuation. */
Connector* bestConnector(const Lane& lane, const std::vector<Connector*>& route, int indicator, int exitBias, bool* matchedBranch) {
  if (matchedBranch) *matchedBranch = false;
  if (lane.out.empty()) return nullptr;

  const int wantSide = indicator != 0 ? indicator : exitBias;
  if (wantSide != 0) {
    Connector* chosen = nullptr;
    double bestScore = -1e9;
    for (Connector* c : lane.out) {
      if (!c || !c->to || c->turn == TURN_UTURN) continue;
      if (!isBranchOnSide(lane, *c, wantSide)) continue;
      const double lat = computeConnectorLateral(lane, *c);
      const bool explicitTurn = (wantSide > 0 && c->turn == TURN_RIGHT) || (wantSide < 0 && c->turn == TURN_LEFT);
      // Prefer explicit right/left turns, otherwise the branch diverging furthest to that side (e.g. motorway off-ramp).
      const double score = (explicitTurn ? 2.0 : 0.0) + wantSide * lat;
      if (score > bestScore) {
        bestScore = score;
        chosen = c;
      }
    }
    if (chosen) {
      if (matchedBranch) *matchedBranch = true;
      return chosen;
    }
  }

  for (Connector* c : route)
    if (c && c->from == &lane) return c;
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
    if (c->turn == TURN_UTURN) score -= 2.0;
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
  smoothThrottle_ = 0;
  smoothCenterBias_ = 0;
  rareNudgeActive_ = false;
}

double SemiAutopilot::connectorLateral(const Lane& lane, const Connector& c) { return computeConnectorLateral(lane, c); }

Connector* SemiAutopilot::pickOnward(const Lane& lane, const std::vector<Connector*>& route, int indicator, int exitBias, bool* matchedBranch) {
  return bestConnector(lane, route, indicator, exitBias, matchedBranch);
}

Lane* SemiAutopilot::adjacentLane(const Lane& lane, int side) const {
  if (!lane.edge || side == 0) return nullptr;
  const LaneGraph::EdgeLanes* el = rules_.graph.edgeLanes[lane.edge->id];
  if (!el) return nullptr;
  const std::vector<Lane*>& list = lane.dir > 0 ? el->fwd : el->back;
  // Lanes in EdgeLanes are ordered right -> left (idx 0 = rightmost).
  const int targetIdx = lane.idx - side;
  if (targetIdx < 0 || static_cast<size_t>(targetIdx) >= list.size()) return nullptr;
  Lane* adj = list[static_cast<size_t>(targetIdx)];
  if (!adj || (adj->bus && !rules_.graph.onBusLanes())) return nullptr;
  return adj;
}

const SemiAutoState& SemiAutopilot::step(double dt, const Vehicle& v, const double* mpos, const std::vector<Connector*>& route,
                                         DriverInput& drive, const SemiAutoOptions& opts) {
  state_ = SemiAutoState{};
  if (dt <= 0) dt = 1.0 / 60.0;
  dt = std::min(dt, 0.1);

  const double speed = v.speed;
  Lane* const lane = rules_.laneNow();
  if (!lane || lane->len < 0.5) {
    smoothSteer_ *= std::max(0.0, 1.0 - dt * 6.0);
    smoothBrake_ *= std::max(0.0, 1.0 - dt * 6.0);
    smoothThrottle_ *= std::max(0.0, 1.0 - dt * 6.0);
    smoothCenterBias_ *= std::max(0.0, 1.0 - dt * 6.0);
    rareNudgeActive_ = false;
    return state_;
  }

  // 2.7.3: Decode configurable assistance profile (`minimal` .. `nearFull`) and rules
  const int lvl = opts.level == "minimal" ? 0 : (opts.level == "strong" ? 2 : (opts.level == "nearFull" ? 3 : 1));
  const bool freeSpeed = opts.speedRule == "free";
  const bool city50Rule = opts.speedRule == "city50";
  const bool allowCenter = opts.laneRule == "center";
  const bool thrSmooth = opts.throttleMode == "smooth";
  const bool thrRare = opts.throttleMode == "rare";
  const bool thrOff = !thrSmooth && !thrRare;

  const double front = opts.front;
  const double laneS = clamp(rules_.laneFront() - front, 0.0, lane->len);
  const double userSteer = drive.steer;
  const double absUser = std::abs(userSteer);
  const int indicator = opts.indicator;
  const bool indicating = indicator != 0;

  // ---------------------------------------------------------------------------
  // 1. Road geometry, adjacent lanes, lane-center vs carriageway-center, & exit intent
  // ---------------------------------------------------------------------------
  const PolySample here = lanePoint(*lane, laneS, smp_);
  // Lane right vector: tangent (tx, tz) rotated +90 deg clockwise in (x, z) is (-tz, tx).
  const double lrx = -here.tz;
  const double lrz = here.tx;
  const double latOffset = (mpos[0] - here.x) * lrx + (mpos[2] - here.z) * lrz;
  state_.latOffset = latOffset;
  state_.laneWidth = std::max(2.2, lane->width);

  const bool hasAdjRight = adjacentLane(*lane, +1) != nullptr;
  const bool hasAdjLeft = adjacentLane(*lane, -1) != nullptr;
  state_.hasAdjLeft = hasAdjLeft;
  state_.hasAdjRight = hasAdjRight;

  // 2.7.3: Optional carriageway-center allowance on quiet, narrow two-way non-motorway roads
  // (smoothly tucks back into own right lane whenever oncoming traffic approaches within 70 m or road is slippery!)
  const double preGrip = clamp(opts.grip, 0.35, 1.0);
  double targetCenterBias = 0.0;
  if (allowCenter && preGrip >= 0.75 && !indicating && !hasAdjLeft && lane->edge) {
    const Edge& e = *lane->edge;
    const bool isTwoWay = e.lanesF > 0 && e.lanesB > 0;
    const bool isFastOrDivided = (e.cls == MOTORWAY || e.cls == MOTORWAY_LINK || e.cls == TRUNK || (e.flags & EF_DUAL) != 0);
    if (isTwoWay && !isFastOrDivided && (!std::isfinite(lane->limit) || lane->limit <= 28.5)) {
      bool oncomingNear = false;
      if (traffic_) {
        for (const TrafficCar* tc : traffic_->cars) {
          if (!tc || !tc->lane) continue;
          const double dtx = tc->x - mpos[0];
          const double dtz = tc->z - mpos[2];
          const double fwdDist = dtx * here.tx + dtz * here.tz;
          if (fwdDist < -5.0 || fwdDist > 75.0) continue;
          const double latDist = std::abs(dtx * lrx + dtz * lrz);
          if (latDist > 5.0) continue;
          // Heading opposite to our lane tangent
          const double tcFx = -std::sin(tc->yaw);
          const double tcFz = -std::cos(tc->yaw);
          if (tcFx * here.tx + tcFz * here.tz < -0.3) {
            oncomingNear = true;
            break;
          }
        }
      }
      if (!oncomingNear) {
        // Shift left toward carriageway center (limited gently to ~35% of lane width)
        targetCenterBias = -std::min(lane->width * 0.36, 1.15);
      }
    }
  }
  smoothCenterBias_ += (targetCenterBias - smoothCenterBias_) * (1.0 - std::exp(-dt * 4.0));
  if (std::abs(smoothCenterBias_) < 0.02 && targetCenterBias == 0.0) smoothCenterBias_ = 0.0;
  state_.centerBiased = std::abs(smoothCenterBias_) > 0.12;
  const double effLatOffset = latOffset - smoothCenterBias_;

  // Scan slightly ahead (up to 65 m) to detect whether a valid exit/turn branches off to the left or right.
  double distRightExit = 1e9;
  double distLeftExit = 1e9;
  {
    Lane* probe = lane;
    double d = std::max(0.0, probe->len - laneS);
    for (int hop = 0; hop < 3 && probe && d <= 85.0; hop++) {
      for (Connector* c : probe->out) {
        if (!c) continue;
        if (distRightExit > 1e8 && isBranchOnSide(*probe, *c, +1)) distRightExit = d;
        if (distLeftExit > 1e8 && isBranchOnSide(*probe, *c, -1)) distLeftExit = d;
      }
      Connector* straight = bestConnector(*probe, route, 0, 0, nullptr);
      if (!straight || !straight->to) break;
      d += straight->len + straight->to->len;
      probe = straight->to;
    }
  }

  // Detect deliberate un-signaled exit intent (e.g. steering onto a motorway off-ramp right ahead):
  // never fight the driver back onto the main carriageway when a real exit branch exists on that side!
  int exitBias = 0;
  if (!indicating) {
    if (distRightExit < 65.0 && (userSteer > 0.06 || latOffset > 0.45)) exitBias = +1;
    else if (distLeftExit < 65.0 && (userSteer < -0.06 || latOffset < -0.45)) exitBias = -1;
  }

  // 2.7.2: Populate planned world-space trajectory ahead (and optional straight alt branch on forks)
  // even while standing/creeping so the 3D road guide & schematic radar always show semi-autopilot's intent!
  {
    constexpr double VIS_STEP = 2.5;
    constexpr double VIS_RANGE = 75.0;
    state_.planPath.reserve(34);
    Lane* vLane = lane;
    Connector* vConn = nullptr;
    bool vOnLane = true;
    bool vTookBranch = false;
    double vs = laneS;
    double vWalk = 0.0;
    int vHops = 0;
    while (vWalk <= VIS_RANGE && vHops < 48 && (vLane || vConn)) {
      vHops++;
      const double len = vOnLane ? vLane->len : vConn->len;
      if (vs > len) {
        vs -= len;
        if (vOnLane) {
          bool matched = false;
          vConn = pickOnward(*vLane, route, vTookBranch ? 0 : indicator, vTookBranch ? 0 : exitBias, &matched);
          if (vConn && (matched || vConn->turn == TURN_LEFT || vConn->turn == TURN_RIGHT)) {
            const int bSide = (matched && (indicator != 0 || exitBias != 0))
                                  ? (indicator != 0 ? indicator : exitBias)
                                  : (vConn->turn == TURN_RIGHT ? +1 : (vConn->turn == TURN_LEFT ? -1 : 0));
            if (bSide != 0 && state_.targetBranch == 0) {
              state_.targetBranch = bSide;
              state_.distToBranch = vWalk;
              // Sample the alternative straight continuation at the fork for the schematic radar
              Connector* altConn = bestConnector(*vLane, route, 0, 0, nullptr);
              if (altConn && altConn != vConn) {
                Lane* aLane = nullptr;
                Connector* aConn = altConn;
                bool aOnLane = false;
                double as = 0.0;
                double aWalk = 0.0;
                state_.altPath.push_back({lanePoint(*vLane, vLane->len, smp_).x, smp_.z});
                for (int ah = 0; ah < 22 && aWalk <= 40.0 && (aLane || aConn); ah++) {
                  const double alen = aOnLane ? aLane->len : aConn->len;
                  if (as > alen) {
                    as -= alen;
                    if (aOnLane) {
                      aConn = bestConnector(*aLane, route, 0, 0, nullptr);
                      aLane = nullptr;
                    } else {
                      aLane = aConn->to;
                      aConn = nullptr;
                    }
                    aOnLane = !aOnLane;
                    continue;
                  }
                  const PolySample asp = aOnLane ? lanePoint(*aLane, as, smp_) : samplePolyline(aConn->pl, as, smp_);
                  state_.altPath.push_back({asp.x, asp.z});
                  as += VIS_STEP;
                  aWalk += VIS_STEP;
                }
              }
            }
            if (matched) vTookBranch = true;
          }
          vLane = nullptr;
        } else {
          vLane = vConn->to;
          vConn = nullptr;
        }
        vOnLane = !vOnLane;
        continue;
      }
      const PolySample vsp = vOnLane ? lanePoint(*vLane, vs, smp_) : samplePolyline(vConn->pl, vs, smp_);
      const double vrx = -vsp.tz, vrz = vsp.tx;
      const double biasVis = (vOnLane && vLane == lane) ? smoothCenterBias_ : 0.0;
      state_.planPath.push_back({vsp.x + vrx * biasVis, vsp.z + vrz * biasVis});
      vs += VIS_STEP;
      vWalk += VIS_STEP;
    }
  }

  // Do not interfere while reversing or parked. In `nearFull` with throttle modulation enabled, allow smooth launch from standstill.
  const bool allowNearFullLaunch = (lvl >= 3 && !thrOff && drive.brake < 0.05 && drive.gear >= 0 && drive.handbrake <= 0.5);
  const double minActiveSpeed = allowNearFullLaunch ? -0.1 : (lvl >= 2 ? 0.35 : 0.8);
  if (drive.gear < 0 || drive.handbrake > 0.5 || speed < minActiveSpeed) {
    smoothSteer_ *= std::max(0.0, 1.0 - dt * 8.0);
    smoothBrake_ *= std::max(0.0, 1.0 - dt * 8.0);
    smoothThrottle_ *= std::max(0.0, 1.0 - dt * 8.0);
    return state_;
  }

  state_.active = true;
  const double grip = clamp(opts.grip, 0.35, 1.0);
  const double rx = std::cos(v.yaw);
  const double rz = -std::sin(v.yaw);

  // Lookahead point along current lane -> onward connector -> next lane.
  // Scales smoothly with speed so motorway cruising is rock-steady and never twitchy.
  double lookDist = clamp(7.0 + speed * 0.85, 7.0, 48.0);
  const double distSignaledExit = indicator > 0 ? distRightExit : (indicator < 0 ? distLeftExit : 1e9);
  const bool hasAdjOnSignal = indicator > 0 ? hasAdjRight : (indicator < 0 ? hasAdjLeft : false);
  if (indicating && !hasAdjOnSignal && distSignaledExit < lookDist + 10.0) {
    // Reach well into the signaled exit/turn branch so gentle exit guidance aligns cleanly onto the ramp.
    lookDist = std::max(lookDist, distSignaledExit + 20.0);
  }
  double rem = laneS + lookDist;
  Lane* curLane = lane;
  Connector* curConn = nullptr;
  bool onLane = true;
  bool tookSignaledTurn = false;
  bool lookaheadMatchedTurn = false;
  PolySample targetSmp = here;
  for (int hops = 0; hops < 6; hops++) {
    if (onLane) {
      if (!curLane) break;
      if (rem <= curLane->len) {
        targetSmp = lanePoint(*curLane, rem, smp_);
        break;
      }
      rem -= curLane->len;
      bool matched = false;
      curConn = pickOnward(*curLane, route, tookSignaledTurn ? 0 : indicator, tookSignaledTurn ? 0 : exitBias, &matched);
      if (matched) {
        tookSignaledTurn = true;
        lookaheadMatchedTurn = true;
      }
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

  const double targetBiasX = (onLane && curLane == lane) ? (-targetSmp.tz * smoothCenterBias_) : 0.0;
  const double targetBiasZ = (onLane && curLane == lane) ? (targetSmp.tx * smoothCenterBias_) : 0.0;
  const double dx = (targetSmp.x + targetBiasX) - mpos[0];
  const double dz = (targetSmp.z + targetBiasZ) - mpos[2];
  const double localLat = dx * rx + dz * rz;  // + = target is to our right
  const double distSq = std::max(dx * dx + dz * dz, 1.0);
  const double curv = (2.0 * localLat) / distSq;
  const double maxWheel = std::max(0.25, v.spec.maxWheelAngle);
  const double ppSteer = std::atan(v.spec.wheelbase * curv) / maxWheel;
  // Speed-damped Stanley lateral-offset term gives calm, non-oscillatory centering at all speeds.
  const double stanleySteer = std::atan2(-effLatOffset * 1.12, std::max(5.0, speed * 0.95)) / maxWheel;
  const double idealSteer = clamp(ppSteer + stanleySteer * 0.55, -1.0, 1.0);

  // Per-level steering authority profile (`minimal` .. `nearFull`)
  static constexpr double kBaseGain[4] = {0.30, 0.62, 0.84, 0.96};
  static constexpr double kTurnGain[4] = {0.35, 0.65, 0.85, 0.95};
  static constexpr double kMaxDelta[4] = {0.24, 0.42, 0.68, 0.92};
  static constexpr double kEdgeDelta[4] = {0.36, 0.60, 0.78, 0.95};
  static constexpr double kYieldSpan[4] = {0.26, 0.42, 0.54, 0.70};
  static constexpr double kAutoBrakeMin[4] = {2.10, 1.25, 0.90, 0.65};

  const double halfLane = std::max(1.2, lane->width * 0.5);
  double steerGain = 0.0;
  bool edgeGuard = false;
  bool turnAssist = false;

  if (indicating) {
    if (!hasAdjOnSignal && lookaheadMatchedTurn && distSignaledExit < lookDist + 6.0 && absUser < 0.08 && speed > 1.5) {
      // Driver blinked for the first turn / exit from the turning lane with hands neutral: gently guide into the exit!
      steerGain = kTurnGain[lvl];
      turnAssist = true;
    }
  } else if (speed > (lvl >= 2 ? 0.8 : 2.2)) {
    const int driftSide = effLatOffset >= 0 ? +1 : -1;
    const bool validAdjacentOnDrift = driftSide > 0 ? hasAdjRight : hasAdjLeft;
    const bool validExitOnDrift = (driftSide > 0 ? distRightExit : distLeftExit) < 65.0;
    const bool deliberateToValidSide = (userSteer > 0.06 && (hasAdjRight || distRightExit < 65.0)) ||
                                       (userSteer < -0.06 && (hasAdjLeft || distLeftExit < 65.0));

    if (exitBias != 0) {
      // Driver is actively steering onto a highway off-ramp/exit: yield centering cleanly instead of fighting back!
      steerGain = 0.0;
    } else if (deliberateToValidSide) {
      // Driver is deliberately changing to a valid adjacent lane or preparing to exit: fade centering rapidly.
      steerGain = 0.16 * clamp(1.0 - absUser / 0.25, 0.0, 1.0);
    } else {
      // Base lane-keeping gain scaled by assistance level, fading smoothly under deliberate driver steering.
      const double baseYield = clamp(1.0 - std::max(0.0, absUser - 0.07) / kYieldSpan[lvl], 0.0, 1.0);
      steerGain = kBaseGain[lvl] * baseYield;

      // Road-edge guard: ONLY against real outer carriageway edges (no adjacent same-direction lane and no valid exit)!
      if (!validAdjacentOnDrift && !validExitOnDrift) {
        const double edgeMargin = std::abs(effLatOffset) - (halfLane - 0.25);
        const bool driftingOut = (effLatOffset > 0 && idealSteer < -0.02) || (effLatOffset < 0 && idealSteer > 0.02);
        if (edgeMargin > 0.0 && driftingOut && absUser < 0.80) {
          const double edgeStrength = clamp(edgeMargin / 0.85, 0.0, 1.0);
          steerGain = std::max(steerGain, (lvl == 0 ? 0.30 : 0.46) + 0.44 * edgeStrength);
          edgeGuard = edgeStrength > 0.25;
        }
      }
    }
  }

  // Speed-aware authority & slew-rate limiting: prevents twitchy or risky high-speed swerves on motorways.
  const double speedAuthority = clamp((lvl >= 3 ? 22.0 : 14.0) / std::max(14.0, speed), lvl >= 2 ? 0.32 : 0.22, 1.0);
  const double maxDelta = (edgeGuard ? kEdgeDelta[lvl] : (turnAssist ? std::max(kMaxDelta[lvl], 0.55) : kMaxDelta[lvl])) * speedAuthority;
  const double wantAssistSteer = clamp((idealSteer - userSteer) * steerGain, -maxDelta, maxDelta);
  const double steerAlpha = 1.0 - std::exp(-dt * (edgeGuard ? 9.5 : 8.0));
  const double nextSteer = smoothSteer_ + (wantAssistSteer - smoothSteer_) * steerAlpha;
  const double maxStep = (edgeGuard ? 2.4 : (lvl >= 2 ? 1.9 : 1.4)) * dt;
  smoothSteer_ += clamp(nextSteer - smoothSteer_, -maxStep, maxStep);
  const double appliedSteer = clamp(smoothSteer_, -maxDelta, maxDelta);
  if (std::abs(appliedSteer) > 0.004) {
    drive.steer = clamp(userSteer + appliedSteer, -1.0, 1.0);
    state_.steerAssist = appliedSteer;
    state_.reason = edgeGuard ? "edge" : (turnAssist ? "turn" : "lane");
  }

  // ---------------------------------------------------------------------------
  // 2. Speed-aware predictive curve, junction turn, speed-limit & obstacle scan
  // ---------------------------------------------------------------------------
  constexpr double STEP = 3.0;
  constexpr int SPAN_SHORT = 2;  // 12 m chord: catches tight 90° turns, roundabouts & sharp off-ramps
  constexpr int SPAN_LONG = 4;   // 24 m chord: catches smooth high-speed bends cleanly
  // Calm, conservative lateral acceleration envelope that tightens slightly at high motorway speeds.
  const double hiSpeedCalm = clamp(1.0 - std::max(0.0, speed - 20.0) / 85.0, 0.76, 1.0);
  const double aLatMax = (opts.heavy ? 1.85 : 2.85) * grip * hiSpeedCalm;
  const double aBrakeMax = (opts.heavy ? 4.8 : 7.2) * grip;
  const double comfEase = (opts.heavy ? 1.25 : 1.75) * grip;
  const double reach = std::min(275.0, (speed * speed) / (2.0 * comfEase) + 55.0);
  const int maxSamples = std::min(96, static_cast<int>(std::ceil(reach / STEP)) + 2 * SPAN_LONG + 1);

  Lane* pLane = lane;
  Connector* pConn = nullptr;
  bool pOnLane = true;
  bool scanTookTurn = false;
  double s = laneS;
  int count = 0;
  double distWalked = 0.0;

  double worstReqDecel = 0.0;
  double limitingSafeSpeed = 1e9;
  std::string brakeReason;

  const auto considerCap = [&](double safeV, double distAhead, const char* why) {
    if (safeV < limitingSafeSpeed) limitingSafeSpeed = safeV;
    if (speed <= safeV + 0.25) return;
    const double d = std::max(1.5, distAhead);
    const double req = (speed * speed - safeV * safeV) / (2.0 * d);
    if (req > worstReqDecel) {
      worstReqDecel = req;
      brakeReason = why;
    }
  };

  // Classify road environment (city street vs country road vs motorway / Autobahn acceleration lane)
  const bool edgeUrban = lane->edge && ((lane->edge->flags & EF_URBAN) != 0 || lane->edge->cls == RESIDENTIAL || lane->edge->cls == LIVING_STREET);
  const bool edgeMotorway = lane->edge && (lane->edge->cls == MOTORWAY || lane->edge->cls == MOTORWAY_LINK || lane->edge->cls == TRUNK || lane->edge->cls == TRUNK_LINK);
  bool mergingToFast = edgeMotorway;
  if (!mergingToFast) {
    Connector* nxt = pickOnward(*lane, route, indicator, exitBias, nullptr);
    if (nxt && nxt->to && nxt->to->edge) {
      const int ncls = nxt->to->edge->cls;
      if (ncls == MOTORWAY || ncls == TRUNK || (std::isfinite(nxt->to->limit) && nxt->to->limit >= 27.5)) mergingToFast = true;
    }
  }
  const bool isMotorwayContext = mergingToFast || (std::isfinite(lane->limit) && lane->limit >= 28.5) || (!std::isfinite(lane->limit) && !edgeUrban);
  const bool isTownContext = !isMotorwayContext && (edgeUrban || (std::isfinite(lane->limit) && lane->limit <= 16.7));

  // Effective speed-limit rule (`limit` | `city50` | `free`), honoring dynamic RuleMonitor country/wet/time limits
  double effectiveRuleLimit = 1e9;
  if (!freeSpeed) {
    if (std::isfinite(lane->limit) && lane->limit > 2.0) effectiveRuleLimit = lane->limit;
    if (rules_.context.onRoad && rules_.context.limit > 5.0) {
      effectiveRuleLimit = std::min(effectiveRuleLimit, rules_.context.limit / 3.6);
    }
    if (city50Rule && isTownContext) {
      effectiveRuleLimit = std::min(effectiveRuleLimit, 50.0 / 3.6);
    }
  }

  // Enforce current road speed limit according to configured rule (`free` skips straight-road speed caps!)
  if (!freeSpeed && std::isfinite(effectiveRuleLimit) && effectiveRuleLimit < 1e8) {
    const double allowance = city50Rule ? 0.35 : (lvl >= 2 ? 0.8 : 2.5);
    const double softLimit = effectiveRuleLimit + allowance;
    const double triggerPad = city50Rule ? 0.45 : (lvl >= 2 ? 1.0 : 2.5);
    if (speed > softLimit + triggerPad) {
      considerCap(softLimit, city50Rule ? 18.0 : 28.0, "limit");
    }
  }

  while (count < maxSamples && (pLane || pConn)) {
    const double len = pOnLane ? pLane->len : pConn->len;
    if (s > len) {
      s -= len;
      if (pOnLane) {
        bool matched = false;
        pConn = pickOnward(*pLane, route, scanTookTurn ? 0 : indicator, scanTookTurn ? 0 : exitBias, &matched);
        if (matched) scanTookTurn = true;
        // Junction turn or off-ramp fork ahead: enforce calm, safe entry speed well in advance!
        if (pConn) {
          if (pConn->turn == TURN_UTURN) {
            const double uV = (opts.heavy ? 3.2 : 4.2) * std::sqrt(grip);
            considerCap(uV, std::max(1.0, distWalked - 3.5), "curve");
          } else if (pConn->turn != TURN_STRAIGHT) {
            const double turnV = (opts.heavy ? 4.4 : 6.1) * std::sqrt(grip);
            considerCap(turnV, std::max(1.0, distWalked - 4.0), "curve");
          } else if (matched) {
            // Shallow highway off-ramp / diverging exit branch: moderate speed smoothly for ramp entry
            const double rampLimit = (pConn->to && std::isfinite(pConn->to->limit)) ? pConn->to->limit : 16.5;
            const double rampV = std::min(rampLimit, (opts.heavy ? 11.5 : 15.5) * std::sqrt(grip));
            considerCap(rampV, std::max(1.0, distWalked - 4.0), "curve");
          }
        }
        pLane = nullptr;
      } else {
        pLane = pConn->to;
        if (!freeSpeed && pLane && std::isfinite(pLane->limit) && pLane->limit > 2.0 && speed > pLane->limit + (city50Rule ? 1.0 : 3.0)) {
          // Upcoming lower speed-limit zone (e.g. off-ramp or town entrance): start slowing smoothly before entering!
          considerCap(pLane->limit + (city50Rule ? 0.4 : 1.5), std::max(1.5, distWalked - 2.0), "limit");
        }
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

  // Multi-scale curvature scan: both tight short-radius bends (12 m chord) and sweeping motorway curves (24 m chord).
  for (const int span : {SPAN_SHORT, SPAN_LONG}) {
    const double chord = 2.0 * span * STEP;
    for (int i = span; i + span < count; i++) {
      const size_t a = static_cast<size_t>((i - span) * 2);
      const size_t b = static_cast<size_t>((i + span) * 2);
      const double dot = clamp(static_cast<double>(sampleDir_[a]) * static_cast<double>(sampleDir_[b]) +
                                   static_cast<double>(sampleDir_[a + 1]) * static_cast<double>(sampleDir_[b + 1]),
                               -1.0, 1.0);
      const double turnAngle = std::acos(dot);
      if (turnAngle < 0.032) continue;
      const double kappa = turnAngle / chord;
      const double vSafe = std::sqrt(aLatMax / std::max(kappa, 1e-4));
      const double dToBend = std::max(1.5, (i - span) * STEP - 4.0);
      considerCap(vSafe, dToBend, "curve");
    }
  }

  // 3.0.0: Red-light, amber-dilemma, and STOP-sign protection from live RuleMonitor junction context.
  if (rules_.context.junction) {
    const RuleContext::Junction& j = *rules_.context.junction;
    if (j.dist > 0.3 && j.dist < reach) {
      const double stopDist = std::max(1.2, j.dist - 1.8);
      const bool redPhase = !j.dark && (j.signal == SIG_RED || j.signal == SIG_RED_AMBER);
      const bool greenRightArrow = j.arrow == SIG_GREEN && indicator > 0;
      if (redPhase && !greenRightArrow && lvl >= 1) {
        considerCap(0.0, stopDist, "signal");
      } else if (!j.dark && j.signal == SIG_AMBER && lvl >= 2) {
        // Dilemma zone: brake calmly only if comfortable deceleration suffices; never slam brakes right at the stop line.
        const double amberReq = (speed * speed) / (2.0 * stopDist);
        if (amberReq <= aBrakeMax * 0.55) {
          considerCap(0.0, stopDist, "signal");
        }
      } else if (!freeSpeed && lvl >= 2 && j.role == ROLE_STOP && (j.dark || j.signal < 0) && j.dist < 50.0 && speed > 0.6) {
        considerCap(0.0, std::max(1.2, j.dist - 1.5), "signal");
      }
    }
  }

  // Forward traffic / obstacle check with grip-scaled safe headway (1.10 s + 5.0 m dry, widening on rain/snow/ice).
  if (traffic_) {
    me_.x = mpos[0];
    me_.z = mpos[2];
    me_.yaw = v.yaw;
    me_.v = speed;
    me_.length = v.spec.length.value_or(4.5);
    me_.width = v.spec.width.value_or(1.8);
    me_.lane = lane;
    me_.s = laneS;
    me_.conn = pickOnward(*lane, route, indicator, exitBias, nullptr);
    const Traffic::Ahead ahead = traffic_->aheadOf(me_, std::min(160.0, reach));
    if (std::isfinite(ahead.gap) && ahead.gap < 150.0) {
      state_.leadGap = ahead.gap;
      const double leadV = std::max(0.0, ahead.v);
      const double gripInv = 1.0 / std::sqrt(grip);
      const double margin = 5.0 * gripInv + speed * (1.10 * gripInv);
      const double stopDist = std::max(1.2, ahead.gap - margin);
      if (speed > leadV + 0.4) {
        const double req = (speed * speed - leadV * leadV) / (2.0 * stopDist);
        if (req > worstReqDecel) {
          worstReqDecel = req;
          limitingSafeSpeed = std::min(limitingSafeSpeed, leadV);
          brakeReason = "obstacle";
        }
      } else if (ahead.gap < margin * 0.85 && speed > 2.5) {
        // Too close to a vehicle ahead even at matched speed: ease off throttle gently to rebuild safe gap.
        const double gapReq = clamp((margin - ahead.gap) / std::max(2.0, margin) * 1.8, 0.0, 1.8);
        if (gapReq > worstReqDecel) {
          worstReqDecel = gapReq;
          limitingSafeSpeed = std::min(limitingSafeSpeed, std::max(0.0, leadV - 1.0));
          brakeReason = "obstacle";
        }
      }
    }
  }

  state_.safeSpeed = limitingSafeSpeed;
  state_.reqDecel = worstReqDecel;

  // Compute effective cruise target speed for HUD telemetry & human-like throttle modulation
  const double defaultCruise = isMotorwayContext ? 36.11 : (isTownContext ? 13.89 : 25.0);
  double cruiseTarget = std::min(limitingSafeSpeed, std::isfinite(effectiveRuleLimit) && effectiveRuleLimit < 1e8 ? effectiveRuleLimit : defaultCruise);
  if (freeSpeed) {
    cruiseTarget = std::min(limitingSafeSpeed, std::max(speed, defaultCruise));
  }
  state_.targetSpeed = cruiseTarget;

  // ---------------------------------------------------------------------------
  // 3. Human-like throttle / RPM modulation (`smooth` | `rare` | `off`)
  // ---------------------------------------------------------------------------
  const double userThrottle = drive.throttle;
  const double userBrake = drive.brake;
  if (!thrOff && userBrake < 0.02 && worstReqDecel < 0.70 && drive.gear >= 0) {
    // Context-aware proportional pedal envelope:
    //  - In town: calm, civil partial throttle (never floors/redlines in town!)
    //  - Rural road: moderate proportional throttle
    //  - Motorway / Autobahn acceleration slip road: strong progressive throttle to merge cleanly
    const double gripThrCap = clamp(0.55 + 0.45 * grip, 0.70, 1.0);
    const double maxCtxThr = (isMotorwayContext ? 0.86 : (isTownContext ? 0.36 : 0.58)) * gripThrCap;
    const double speedDeficit = cruiseTarget - speed;

    if (thrSmooth) {
      // Smooth human-like modulation proportional to actual acceleration need
      const double denom = isMotorwayContext ? 12.0 : (isTownContext ? 6.5 : 9.0);
      double wantAutoThr = 0.0;
      if (lvl >= 2 && speedDeficit > 0.35) {
        // Strong / Near-full actively holds cruise speed with gentle proportional pedal
        wantAutoThr = clamp(speedDeficit / denom, 0.0, maxCtxThr);
        if (speedDeficit < 2.2) wantAutoThr *= clamp(speedDeficit / 2.2, 0.25, 1.0);
      } else if (lvl == 1 && speed > 1.5 && userThrottle > 0.02 && speedDeficit > 0.2) {
        // Balanced: shapes digital keyboard input into realistic proportional human throttle
        wantAutoThr = clamp(std::min(userThrottle, maxCtxThr), 0.0, maxCtxThr);
      }

      const double thrRate = wantAutoThr > smoothThrottle_ ? (isMotorwayContext ? 4.5 : 3.2) : 7.5;
      smoothThrottle_ += (wantAutoThr - smoothThrottle_) * (1.0 - std::exp(-dt * thrRate));
      if (smoothThrottle_ < 0.01 && wantAutoThr == 0.0) smoothThrottle_ = 0.0;

      // Shape raw digital full-throttle in town / rural zones when not in `free` speed rule & not minimal assist
      if (userThrottle > 0.02) {
        if (!freeSpeed && lvl >= 1) {
          const double shapedCap = isMotorwayContext ? 0.90 : (isTownContext ? 0.40 : 0.64);
          const double shaped = std::min(userThrottle, shapedCap);
          drive.throttle = std::max(shaped, lvl >= 2 ? smoothThrottle_ : 0.0);
        } else {
          drive.throttle = std::max(userThrottle, lvl >= 2 ? smoothThrottle_ : 0.0);
        }
      } else if (lvl >= 2 && smoothThrottle_ > 0.015) {
        drive.throttle = smoothThrottle_;
      }
      state_.throttleAssist = drive.throttle;
    } else if (thrRare) {
      // Rare / sparse gentle throttle nudges: coasts mostly, only nudges briefly when dropping >14% below target
      const double lowThresh = cruiseTarget * 0.86;
      const double hiThresh = cruiseTarget * 0.97;
      if (lvl >= 1 && speed > 1.2) {
        if (speed < lowThresh) rareNudgeActive_ = true;
        else if (speed >= hiThresh) rareNudgeActive_ = false;
      } else {
        rareNudgeActive_ = false;
      }
      const double wantRare = (rareNudgeActive_ && userThrottle < 0.02) ? (isTownContext ? 0.22 : (isMotorwayContext ? 0.44 : 0.30)) : 0.0;
      smoothThrottle_ += (wantRare - smoothThrottle_) * (1.0 - std::exp(-dt * 4.0));
      if (smoothThrottle_ > 0.015 && userThrottle < 0.02) {
        drive.throttle = smoothThrottle_;
        state_.throttleAssist = drive.throttle;
      }
    }
  } else {
    smoothThrottle_ *= std::max(0.0, 1.0 - dt * 10.0);
    rareNudgeActive_ = false;
  }

  // ---------------------------------------------------------------------------
  // 4. Calm early throttle taper, proportional brake-assist & autonomous braking
  // ---------------------------------------------------------------------------
  const double neededBrake = clamp(worstReqDecel / std::max(1.0, aBrakeMax), 0.0, 1.0);
  double targetAutoBrake = 0.0;
  double brakeCoeff = 1.0;

  const double gripBrakeScale = clamp(0.45 + 0.55 * grip, 0.60, 1.0);
  const double autoBrakeMin = kAutoBrakeMin[lvl] * gripBrakeScale;
  const double taperMin = std::max(0.35, autoBrakeMin - 0.40 * gripBrakeScale);

  if (userBrake > 0.02 && worstReqDecel > 0.65) {
    // User is actively braking for an upcoming bend/hazard: scale braking proportionally to what is actually needed!
    if (neededBrake > userBrake) {
      const double urgency = clamp((worstReqDecel - 0.65) / (aBrakeMax * 0.58), 0.35, 1.0);
      const double assisted = clamp(userBrake + (neededBrake - userBrake) * urgency, userBrake, 1.0);
      brakeCoeff = assisted / std::max(0.02, userBrake);
      targetAutoBrake = assisted;
    } else {
      brakeCoeff = clamp(neededBrake / std::max(0.02, userBrake), 0.65, 1.0);
      targetAutoBrake = userBrake;
    }
  } else if (worstReqDecel > taperMin) {
    // Approaching a bend, speed-limit drop, or obstacle too fast:
    // taper throttle early and smoothly, then apply proportional autonomous braking above `autoBrakeMin`.
    const double throttleScale = clamp(1.0 - (worstReqDecel - taperMin) / std::max(0.35, autoBrakeMin - taperMin + 0.15), 0.0, 1.0);
    drive.throttle *= throttleScale;
    if (worstReqDecel > autoBrakeMin) {
      drive.throttle = 0.0;
      const double excessBrake = clamp((worstReqDecel - (autoBrakeMin - 0.20)) / (aBrakeMax * 0.68), 0.12, 1.0);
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
