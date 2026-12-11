// SPDX-License-Identifier: AGPL-3.0-only
#include "game/game_placedpeds.h"

#include <algorithm>
#include <cmath>

#include "game/game.h"

namespace fs {

namespace {

constexpr int LOOK_WORKER_ID = 9017;
constexpr int LOOK_POLICE_ID = 9018;
constexpr double PI_VAL = 3.14159265358979323846;

double nextRand01(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return static_cast<double>(s & 0x00ffffffu) / static_cast<double>(0x01000000u);
}

int resolveLookId(int idx) {
  if (idx == 17) return LOOK_WORKER_ID;
  if (idx == 18) return LOOK_POLICE_ID;
  return std::clamp(idx, 0, 16);
}

/** Clamp (x, z) strictly inside the placed pedestrian's circular or oriented-rectangular zone. */
void clampToZone(const PlacedPedRuntime& rt, double& x, double& z) {
  const double dx = x - rt.homeX;
  const double dz = z - rt.homeZ;
  if (rt.spec.shape == "rect") {
    const double c = std::cos(-rt.homeYaw), s = std::sin(-rt.homeYaw);
    const double lx = std::clamp(dx * c - dz * s, -rt.spec.width * 0.5 + 0.25, rt.spec.width * 0.5 - 0.25);
    const double lz = std::clamp(dx * s + dz * c, -rt.spec.depth * 0.5 + 0.25, rt.spec.depth * 0.5 - 0.25);
    const double ci = std::cos(rt.homeYaw), si = std::sin(rt.homeYaw);
    x = rt.homeX + lx * ci - lz * si;
    z = rt.homeZ + lx * si + lz * ci;
  } else {
    const double maxR = std::max(0.25, rt.spec.radius - 0.25);
    const double d = std::hypot(dx, dz);
    if (d > maxR && d > 1e-6) {
      x = rt.homeX + dx * (maxR / d);
      z = rt.homeZ + dz * (maxR / d);
    }
  }
}

void pickZoneTarget(PlacedPedRuntime& rt) {
  if (rt.spec.shape == "rect") {
    const double hw = std::max(0.25, rt.spec.width * 0.5 - 0.35);
    const double hd = std::max(0.25, rt.spec.depth * 0.5 - 0.35);
    const double lx = (nextRand01(rt.rng) * 2.0 - 1.0) * hw;
    const double lz = (nextRand01(rt.rng) * 2.0 - 1.0) * hd;
    const double c = std::cos(rt.homeYaw), s = std::sin(rt.homeYaw);
    rt.targetX = rt.homeX + lx * c - lz * s;
    rt.targetZ = rt.homeZ + lx * s + lz * c;
  } else {
    const double maxR = std::max(0.25, rt.spec.radius - 0.35);
    const double a = nextRand01(rt.rng) * 2.0 * PI_VAL;
    const double r = maxR * std::sqrt(nextRand01(rt.rng));
    rt.targetX = rt.homeX + std::cos(a) * r;
    rt.targetZ = rt.homeZ + std::sin(a) * r;
  }
  clampToZone(rt, rt.targetX, rt.targetZ);
}

/** Apply one of the 14 expressive poses (including 3.0.0 vehicle-seated, crouched-in-van, peeking & cargo loading). */
void applyPoseAction(const std::string& pose, double now, double seedPhase, PersonPose& out) {
  if (pose == "sit") {
    out.sit = true;
    out.arms = std::array<double, 4>{0.35, 0.06, 0.35, 0.06};
  } else if (pose == "sit_car") {
    // Seated inside a vehicle (hands resting on lap/wheel, natural road scanning)
    out.sit = true;
    out.seatHeight = 0.42;
    out.arms = std::array<double, 4>{0.72, 0.08, 0.72, 0.08};
    out.head = 0.24 * std::sin(now * 0.75 + seedPhase);
  } else if (pose == "stand_van") {
    // Standing upright inside a high-roof Kastenwagen / trailer bay
    out.arms = std::array<double, 4>{0.24, 0.10, 0.24, 0.10};
    out.head = 0.28 * std::sin(now * 0.65 + seedPhase);
  } else if (pose == "crouch_van") {
    // Stooped / crouched inside a Kastenwagen cargo bay arranging goods
    const double w = std::sin(now * 2.4 + seedPhase);
    out.crouch = 0.52;
    out.arms = std::array<double, 4>{0.88 + 0.16 * w, 0.14, 0.82 - 0.16 * w, 0.14};
    out.headPitch = 0.22;
  } else if (pose == "peek_win") {
    // Bending knees & leaning torso down to peek inside a car window
    out.crouch = 0.36;
    out.lean = 0.34;
    out.headPitch = 0.28;
    out.head = 0.22 * std::sin(now * 0.9 + seedPhase);
    out.arms = std::array<double, 4>{0.62, 0.18, 0.62, 0.18};
  } else if (pose == "peek_hood") {
    // Leaning over an open car bonnet inspecting the engine bay
    const double w = std::sin(now * 1.9 + seedPhase);
    out.crouch = 0.22;
    out.lean = 0.44;
    out.headPitch = 0.42;
    out.head = 0.18 * std::sin(now * 0.7 + seedPhase);
    out.arms = std::array<double, 4>{0.96 + 0.14 * w, 0.12, 0.85, 0.16};
  } else if (pose == "load_cargo") {
    // Rhythmic bending/reaching to load/unload cargo in a trunk or van bay
    const double cyc = 0.5 + 0.5 * std::sin(now * 1.6 + seedPhase);
    out.crouch = 0.28 * cyc;
    out.lean = 0.24 * cyc;
    out.arms = std::array<double, 4>{1.05 + 0.28 * cyc, 0.16, 1.05 + 0.28 * cyc, 0.16};
    out.headPitch = 0.22 * cyc;
  } else if (pose == "wave") {
    const double w = std::sin(now * 6.5 + seedPhase);
    out.arms = std::array<double, 4>{2.35, 0.45 + 0.35 * w, 0.12, 0.06};
    out.head = 0.12 * std::sin(now * 2.1 + seedPhase);
  } else if (pose == "phone") {
    // Right hand raised to ear/face, slight head tilt
    out.arms = std::array<double, 4>{1.55, 0.22, 0.20, 0.05};
    out.head = -0.15 + 0.08 * std::sin(now * 1.4 + seedPhase);
  } else if (pose == "watch") {
    // Scanning side to side calmly (watching traffic or scenery)
    out.head = 0.58 * std::sin(now * 0.85 + seedPhase);
    out.arms = std::array<double, 4>{0.14, 0.08, 0.14, 0.08};
  } else if (pose == "work") {
    // Forward torso lean + rhythmic working hands
    const double w = std::sin(now * 3.2 + seedPhase);
    out.lean = 0.22;
    out.arms = std::array<double, 4>{0.95 + 0.18 * w, 0.12, 0.90 - 0.18 * w, 0.12};
  } else if (pose == "lean") {
    out.lean = -0.10;
    out.arms = std::array<double, 4>{0.35, 0.16, 0.35, 0.16};
    out.head = 0.22 * std::sin(now * 0.7 + seedPhase);
  } else if (pose == "umbrella") {
    out.umbrella = true;
  } else {
    // "stand": relaxed natural standing posture
    out.head = 0.18 * std::sin(now * 0.6 + seedPhase);
  }
}

}  // namespace

PlacedPedState::PlacedPedState() {
  people.wear(workerLook(LOOK_WORKER_ID, "yellow"));
  people.wear(roleLook(LOOK_POLICE_ID, 4, "police"));
}

PersonPose evaluatePlacedPed(PlacedPedRuntime& rt, double dt, double now, const std::function<double(double, double)>& heightAt) {
  const double h = std::isfinite(dt) && dt > 0.0 ? std::min(dt, 0.25) : 0.0;
  const double seedPhase = static_cast<double>(rt.spec.seed % 997u) * 0.017;

  PersonPose p;
  p.look = resolveLookId(rt.spec.look);
  p.walk = -1.0;

  if (rt.spec.mode == "pose") {
    p.x = rt.homeX;
    p.y = rt.homeY + rt.spec.yOffset;
    p.z = rt.homeZ;
    p.yaw = rt.homeYaw;
    applyPoseAction(rt.spec.pose, now, seedPhase, p);
    return p;
  }

  if (rt.spec.mode == "periodic") {
    p.x = rt.homeX;
    p.y = rt.homeY + rt.spec.yOffset;
    p.z = rt.homeZ;
    p.yaw = rt.homeYaw;
    const double cycle = std::max(1.0, rt.spec.interval + rt.spec.duration);
    const double phase = std::fmod(std::max(0.0, now) + seedPhase * 3.0, cycle);
    const bool inPose = phase < rt.spec.duration;
    if (inPose) {
      applyPoseAction(rt.spec.pose, now, seedPhase, p);
    } else {
      // Relaxed standing idle between periodic poses
      p.head = 0.22 * std::sin(now * 0.55 + seedPhase);
    }
    return p;
  }

  // 3.0.0: Scripted animation timeline (walks smoothly between local keyframes and performs each step's pose & yaw)
  if (rt.spec.mode == "timeline") {
    if (rt.spec.timeline.empty()) {
      p.x = rt.homeX;
      p.y = rt.homeY + rt.spec.yOffset;
      p.z = rt.homeZ;
      p.yaw = rt.homeYaw;
      applyPoseAction(rt.spec.pose, now, seedPhase, p);
      return p;
    }
    if (rt.tlStep >= rt.spec.timeline.size()) rt.tlStep = 0;
    const patch::PedTimelineStep& st = rt.spec.timeline[rt.tlStep];
    const double c = std::cos(rt.homeYaw), s = std::sin(rt.homeYaw);
    const double tx = rt.homeX + st.dx * c - st.dz * s;
    const double tz = rt.homeZ + st.dx * s + st.dz * c;
    const double goalYaw = wrapAngle(rt.homeYaw + st.dyaw);
    const double dx = tx - rt.x;
    const double dz = tz - rt.z;
    const double dist = std::hypot(dx, dz);
    bool moving = dist > 0.12;
    if (h > 0.0) {
      if (moving) {
        const double walkYaw = std::atan2(-dx, -dz);
        const double diff = wrapAngle(walkYaw - rt.yaw);
        rt.yaw = wrapAngle(rt.yaw + std::clamp(diff, -4.0 * h, 4.0 * h));
        const double step = std::min(dist, rt.spec.speed * h);
        rt.x += (dx / dist) * step;
        rt.z += (dz / dist) * step;
        rt.walked += step;
        if (dist - step <= 0.12) {
          rt.x = tx;
          rt.z = tz;
          moving = false;
        }
      } else {
        const double diff = wrapAngle(goalYaw - rt.yaw);
        rt.yaw = wrapAngle(rt.yaw + std::clamp(diff, -4.5 * h, 4.5 * h));
        rt.tlHold += h;
        if (rt.tlHold >= st.duration) {
          if (rt.tlStep + 1 < rt.spec.timeline.size()) {
            rt.tlStep++;
            rt.tlHold = 0.0;
          } else if (rt.spec.loop) {
            rt.tlStep = 0;
            rt.tlHold = 0.0;
          }
        }
      }
    }
    double y = rt.homeY;
    if (heightAt) {
      const double sampled = heightAt(rt.x, rt.z);
      if (std::isfinite(sampled)) y = sampled;
    }
    rt.y = y + rt.spec.yOffset;
    p.x = rt.x;
    p.y = rt.y;
    p.z = rt.z;
    p.yaw = rt.yaw;
    if (moving) {
      p.walk = rt.walked;
      if (st.pose == "umbrella") p.umbrella = true;
    } else {
      p.walk = -1.0;
      applyPoseAction(st.pose, now, seedPhase, p);
    }
    return p;
  }

  // "zone": autonomous bounded wander + periodic pause in chosen pose, strictly inside zone!
  if (h > 0.0) {
    if (rt.walking) {
      const double dx = rt.targetX - rt.x;
      const double dz = rt.targetZ - rt.z;
      const double dist = std::hypot(dx, dz);
      if (dist < 0.22) {
        rt.walking = false;
        rt.pauseTimer = rt.spec.duration * (0.65 + 0.70 * nextRand01(rt.rng));
      } else {
        const double wantYaw = std::atan2(-dx, -dz);
        const double diff = wrapAngle(wantYaw - rt.yaw);
        rt.yaw = wrapAngle(rt.yaw + std::clamp(diff, -3.5 * h, 3.5 * h));
        const double step = std::min(dist, rt.spec.speed * h);
        rt.x += (dx / dist) * step;
        rt.z += (dz / dist) * step;
        clampToZone(rt, rt.x, rt.z);
        rt.walked += step;
      }
    } else {
      rt.pauseTimer -= h;
      if (rt.pauseTimer <= 0.0) {
        pickZoneTarget(rt);
        rt.walking = true;
      }
    }
  }
  clampToZone(rt, rt.x, rt.z);
  double y = rt.homeY;
  if (heightAt) {
    const double sampled = heightAt(rt.x, rt.z);
    if (std::isfinite(sampled)) y = sampled;
  }
  rt.y = y;
  p.x = rt.x;
  p.y = rt.y;
  p.z = rt.z;
  p.yaw = rt.yaw;
  if (rt.walking) {
    p.walk = rt.walked;
    if (rt.spec.pose == "umbrella") p.umbrella = true;
  } else {
    p.walk = -1.0;
    applyPoseAction(rt.spec.pose, now, seedPhase, p);
  }
  return p;
}

PlacedPedState& placedPeds(Game& g) {
  if (!g.placedPeds) g.placedPeds = std::make_shared<PlacedPedState>();
  return *g.placedPeds;
}

void placedPedsTile(Game& g, LoadedTile& tile, bool loaded) {
  PlacedPedState& st = placedPeds(g);
  if (!loaded) {
    st.byTile.erase(tile.key);
    return;
  }
  std::vector<PlacedPedRuntime> list;
  for (size_t i = 0; i < tile.header.objects.size(); i++) {
    const TileObject& o = tile.header.objects[i];
    if (!patch::isPlacedPed(o)) continue;
    PlacedPedRuntime rt;
    rt.homeX = o.x;
    rt.homeY = objectY(o);
    rt.homeZ = o.z;
    rt.homeYaw = o.yaw.value_or(0.0);
    rt.spec = patch::placedPedFrom(o.p);
    rt.x = rt.homeX;
    rt.y = rt.homeY;
    rt.z = rt.homeZ;
    rt.yaw = rt.homeYaw;
    rt.rng = rt.spec.seed ^ static_cast<uint32_t>(i * 2654435761u + 17u);
    if (rt.rng == 0) rt.rng = 1;
    rt.pauseTimer = 0.5 + 2.0 * nextRand01(rt.rng);
    rt.walking = false;
    list.push_back(std::move(rt));
  }
  if (list.empty()) st.byTile.erase(tile.key);
  else st.byTile[tile.key] = std::move(list);
}

void placedPedsFrame(Game& g, double dt, double now) {
  if (!g.placedPeds) return;
  PlacedPedState& st = *g.placedPeds;
  if (!st.addedToScene && g.app.scene) {
    g.app.scene->add(st.people.group);
    st.addedToScene = true;
  }
  if (g.app.camera) st.people.view = g.app.camera.get();
  std::vector<PersonPose> poses;
  auto hFn = [&g](double x, double z) -> double {
    return g.app.tiles ? g.app.tiles->heightAt(x, z) : JS_NAN;
  };
  const double stepDt = (g.state == "drive" || g.state == "editor") ? dt : 0.0;
  for (auto& [key, list] : st.byTile) {
    for (PlacedPedRuntime& rt : list) {
      poses.push_back(evaluatePlacedPed(rt, stepDt, now, hFn));
    }
  }
  st.people.update(poses, now);
}

}  // namespace fs
