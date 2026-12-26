// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/actors.ts @ v1.7.7
#include "render/actors.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_set>

#include "core/geom.h"
#include "core/js.h"
#include "engine/geometries.h"
#include "render/carBody.h"
#include "render/carshapes.h"
#include "render/cyclist.h"
#include "render/expvehicle.h"
#include "render/vehicleparts.h"
#include "sim/vehicle/carmodels.h"
#include "sim/hooks.h"
#include "world/lanes.h"
#include "world/types.h"

namespace fs {

namespace {

CarDims dimsWith(double length, double height, double wheelbase, int tail) {
  CarDims d = COMPACT_DIMS;
  d.length = length;
  d.height = height;
  d.wheelbase = wheelbase;
  d.tail = tail;
  return d;
}
const CarDims ESTATE_DIMS = dimsWith(4.6, 1.5, 2.7, 1);
const CarDims SALOON_DIMS = dimsWith(4.45, 1.42, 2.68, 2);

const CarDims* const STYLES[] = {
    &COMPACT_DIMS,
    &ESTATE_DIMS,
    &SALOON_DIMS,
};

// --- 2.6 lane cars ---
/** the body a car of the traffic is drawn with: one of the three generic ones, or a real car's (sim/traffic.h CAR_MODEL_STYLE) */
const CarDims* dimsOfStyle(int style) {
  const int model = carModelOfStyle(style);
  if (const CarDims* d = model >= 0 ? carModelDims(model) : nullptr) return d;
  return STYLES[style >= 0 && style < 3 ? style : 0];
}
// --- lane cars: end ---

}  // namespace

std::string trafficCarAssetIdFor(int style, int64_t id) {
  const auto& allModels = carModels();
  const int modIdx = carModelOfStyle(style);
  if (modIdx >= 0 && static_cast<size_t>(modIdx) < allModels.size()) {
    return VehicleStream::carAssetId(allModels[static_cast<size_t>(modIdx)].id);
  }
  static const char* const COMPACT[] = {"golf4", "polo3", "corsab", "a3", "astrag", "lupo", "bora"};
  static const char* const ESTATE[] = {"golf4v", "a4avant", "t4", "sharan", "zafira", "astragc"};
  static const char* const SALOON[] = {"passat3bg", "passat3b", "e39", "w202", "w210", "vectrab", "a4"};
  const char* const* list = COMPACT;
  size_t count = std::size(COMPACT);
  if (style == 1) {
    list = ESTATE;
    count = std::size(ESTATE);
  } else if (style == 2) {
    list = SALOON;
    count = std::size(SALOON);
  }
  uint64_t h = static_cast<uint64_t>(id);
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdULL;
  h ^= h >> 33;
  const size_t pick = static_cast<size_t>(h % count);
  return VehicleStream::carAssetId(list[pick]);
}

namespace {

// --- 2.6 lane n ---
/** The sign on the roof of a taxi of the traffic (sim/traffic.h TrafficCar::taxi): a yellow box across the roof, `roof` metres up. */
ObjectPtr taxiSign(double roof) {
  const std::shared_ptr<Mesh> sign = make<Mesh>(boxGeometry(0.46, 0.14, 0.18), basic({.color = Color(0xffd400), .fog = true}));
  sign->name = "taxiSign";
  sign->position.set(0, roof + 0.07, 0.1);
  return sign;
}
// --- lane n: end ---

/** `c.drawn ?? c`: where a car is drawn – eased through the corners of its way (sim/smoothpose.ts), or where its way puts it */
struct DrawnAt {
  double x;
  double z;
  double yaw;
};
DrawnAt drawnOf(const TrafficCar& c) {
  if (c.drawn) return {c.drawn->x, c.drawn->z, c.drawn->yaw};
  return {c.x, c.z, c.yaw};
}

/** `c.drawn?.steer ?? 0` */
double steerOf(const TrafficCar& c) { return c.drawn && c.drawn->steer ? *c.drawn->steer : 0; }

/** Destroy/remove localized traffic collision damage rig from a pooled car model. */
void clearDamageRig(const std::shared_ptr<Group>& root) {
  if (!root) return;
  for (auto it = root->children.begin(); it != root->children.end();) {
    if (*it && (*it)->name == "trafficDamage") {
      (*it)->removeFromParent();
      it = root->children.begin();
    } else {
      ++it;
    }
  }
}

Object3D* ensureDamagePart(Group& rig, const std::string& name, const GeometryPtr& geo, const MaterialPtr& mat) {
  Object3D* found = rig.getObjectByName(name);
  if (found) return found;
  std::shared_ptr<Mesh> mesh = make<Mesh>(geo, mat);
  mesh->name = name;
  mesh->castShadow = true;
  rig.add(mesh);
  return mesh.get();
}

/**
 * Build/update localized vehicle crush overlay (crushed bumpers, buckled hood/trunk, caved side panels,
 * cracked windscreen and engine smoke) on a damaged AI traffic model.  Intact cars carry no overlay so
 * the original intact render tree stays exact.
 */
void applyTrafficDamage(const TrafficCar& c, const CarExterior& model, double time) {
  Group& root = *model.group;
  const TrafficCar::Damage& d = c.damage;
  const bool damaged = !d.isIntact() || d.hazardOn || d.smoking || d.disabled;
  if (!damaged) {
    clearDamageRig(model.group);
    return;
  }
  Object3D* existing = root.getObjectByName("trafficDamage");
  if (!existing) {
    const auto rig = make<Group>();
    rig->name = "trafficDamage";
    const CarShell& sh = model.shell;
    const double hw = sh.halfWidth;
    const double w = sh.zRear - sh.zFront;
    const double hoodLen = std::max(0.5, sh.zCowl - sh.zFront);
    const double trunkLen = std::max(0.4, sh.zRear - sh.zTail);
    Color dentColor(c.color);
    dentColor.multiplyScalar(0.58);
    const MaterialPtr dentMat = lambert({.color = dentColor});
    const MaterialPtr darkMat = lambert({.color = Color(0x1c1e21)});
    const MaterialPtr glassMat = phong({.color = Color(0x1a2630), .specular = Color(0x8aa4ba), .shininess = 120});
    ensureDamagePart(*rig, "dmgFrontBumper", boxGeometry(hw * 1.86, 0.24, 0.20), dentMat);
    ensureDamagePart(*rig, "dmgRearBumper", boxGeometry(hw * 1.86, 0.24, 0.20), dentMat);
    ensureDamagePart(*rig, "dmgHood", boxGeometry(hw * 1.42, 0.07, hoodLen * 0.92), dentMat);
    ensureDamagePart(*rig, "dmgTrunk", boxGeometry(hw * 1.36, 0.07, trunkLen * 0.85), dentMat);
    ensureDamagePart(*rig, "dmgSideL", boxGeometry(0.12, 0.52, w * 0.62), dentMat);
    ensureDamagePart(*rig, "dmgSideR", boxGeometry(0.12, 0.52, w * 0.62), dentMat);
    ensureDamagePart(*rig, "dmgWindscreen", boxGeometry(hw * 1.42, 0.04, hoodLen * 0.52), glassMat);
    ensureDamagePart(*rig, "dmgEngine", boxGeometry(hw * 0.92, 0.16, hoodLen * 0.52), darkMat);
    const MaterialPtr smokeMat = basic({.color = Color(0x3a3d40), .transparent = true, .opacity = 0.34, .depthWrite = false, .fog = true});
    for (int i = 0; i < 3; i++) {
      const std::string nm = "dmgSmoke" + std::to_string(i);
      ensureDamagePart(*rig, nm, boxGeometry(0.28 + i * 0.08, 0.30 + i * 0.08, 0.28 + i * 0.08), smokeMat);
    }
    root.add(rig);
    existing = rig.get();
  }
  Group& rig = static_cast<Group&>(*existing);
  const CarShell& sh = model.shell;
  const double hw = sh.halfWidth;
  const double frontCrush = clamp(d.front, 0.0, 1.5);
  const double rearCrush = clamp(d.rear, 0.0, 1.5);
  const double hoodCrush = clamp(std::max(d.hood, d.front * 0.55), 0.0, 1.5);
  const double leftCrush = clamp(d.left, 0.0, 1.5);
  const double rightCrush = clamp(d.right, 0.0, 1.5);
  const double glassDamage = clamp(std::max(d.windscreen, frontCrush * 0.35), 0.0, 1.2);
  const auto show = [&](const char* nm, bool on, const std::function<void(Object3D&)>& pose) {
    Object3D* o = rig.getObjectByName(nm);
    if (!o) return;
    o->visible = on;
    if (on) pose(*o);
  };
  show("dmgFrontBumper", frontCrush > 0.03, [&](Object3D& o) {
    o.position.set(clamp(d.impactLocalX * 0.35, -hw * 0.55, hw * 0.55), 0.34 - 0.05 * frontCrush, sh.zFront - 0.04 + 0.15 * frontCrush);
    o.rotation.set(0.16 * frontCrush, 0.06 * clamp(d.impactLocalX / jsMax(hw, 0.2), -1.0, 1.0), 0.08 * frontCrush);
    o.scale.set(1.0 + 0.08 * frontCrush, 1.0 - 0.22 * frontCrush, 1.0);
  });
  show("dmgRearBumper", rearCrush > 0.03, [&](Object3D& o) {
    o.position.set(clamp(d.impactLocalX * 0.25, -hw * 0.5, hw * 0.5), 0.42 - 0.04 * rearCrush, sh.zRear + 0.05 - 0.14 * rearCrush);
    o.rotation.set(-0.14 * rearCrush, 0.0, 0.06 * rearCrush);
    o.scale.set(1.0 + 0.06 * rearCrush, 1.0 - 0.18 * rearCrush, 1.0);
  });
  show("dmgHood", hoodCrush > 0.03, [&](Object3D& o) {
    const double hoodLen = std::max(0.5, sh.zCowl - sh.zFront);
    o.position.set(clamp(d.impactLocalX * 0.18, -hw * 0.35, hw * 0.35), sh.cowlY - 0.03 - 0.06 * hoodCrush, sh.zFront + hoodLen * 0.47 + 0.10 * frontCrush);
    o.rotation.set(-0.22 * hoodCrush, 0.05 * clamp(d.impactLocalX / jsMax(hw, 0.2), -1.0, 1.0), 0.07 * hoodCrush);
    o.scale.set(1.0 - 0.16 * hoodCrush, 1.0 + 0.35 * hoodCrush, 1.0 - 0.22 * hoodCrush);
  });
  show("dmgTrunk", rearCrush > 0.03, [&](Object3D& o) {
    const double trunkLen = std::max(0.4, sh.zRear - sh.zTail);
    o.position.set(0, sh.beltY + 0.04 - 0.05 * rearCrush, sh.zRear - trunkLen * 0.45 - 0.08 * rearCrush);
    o.rotation.set(0.18 * rearCrush, 0.0, 0.05 * rearCrush);
    o.scale.set(1.0 - 0.12 * rearCrush, 1.0 + 0.25 * rearCrush, 1.0);
  });
  show("dmgSideL", leftCrush > 0.03, [&](Object3D& o) {
    o.position.set(-hw + 0.03 - 0.11 * leftCrush, 0.56, clamp(d.impactLocalZ, -sh.zRear * 0.6, -sh.zFront * 0.55));
    o.rotation.set(0.0, 0.04 * leftCrush, -0.12 * leftCrush);
    o.scale.set(1.0, 1.0 - 0.18 * leftCrush, 1.0 - 0.12 * leftCrush);
  });
  show("dmgSideR", rightCrush > 0.03, [&](Object3D& o) {
    o.position.set(hw - 0.03 + 0.11 * rightCrush, 0.56, clamp(d.impactLocalZ, -sh.zRear * 0.6, -sh.zFront * 0.55));
    o.rotation.set(0.0, -0.04 * rightCrush, 0.12 * rightCrush);
    o.scale.set(1.0, 1.0 - 0.18 * rightCrush, 1.0 - 0.12 * rightCrush);
  });
  show("dmgWindscreen", glassDamage > 0.08, [&](Object3D& o) {
    const double hoodLen = std::max(0.5, sh.zCowl - sh.zFront);
    o.position.set(0, sh.cowlY + (sh.roofY - sh.cowlY) * 0.42, sh.zCowl - hoodLen * 0.14);
    o.rotation.set(-0.58, clamp(d.impactLocalX / jsMax(hw, 0.2), -1.0, 1.0) * 0.18, 0.06 * glassDamage);
    o.scale.set(1.0 - 0.08 * glassDamage, 1.0, 1.0);
  });
  show("dmgEngine", d.smoking || d.disabled, [&](Object3D& o) {
    const double hoodLen = std::max(0.5, sh.zCowl - sh.zFront);
    o.position.set(0, sh.cowlY - 0.20, sh.zFront + hoodLen * 0.45);
    o.rotation.set(0.12 * frontCrush, 0.0, 0.05);
  });
  for (int i = 0; i < 3; i++) {
    const std::string nm = "dmgSmoke" + std::to_string(i);
    show(nm.c_str(), d.smoking || d.disabled, [&](Object3D& o) {
      const double phase = std::fmod(time * (0.85 + i * 0.15) + i * 0.37, 1.0);
      const double hoodLen = std::max(0.5, sh.zCowl - sh.zFront);
      o.position.set(std::sin(time * 1.3 + i * 2.1) * 0.12, sh.cowlY + 0.18 + phase * 1.15, sh.zFront + hoodLen * 0.42 + phase * 0.35);
      const double s = 0.55 + phase * 1.25;
      o.scale.set(s, s * 1.15, s);
      o.rotation.set(phase * 0.7, time * 0.8 + i, phase * 0.4);
    });
  }
  // chassis settling & panel tilt from structural damage
  const double intensity = clamp(d.intensity, 0.0, 1.6);
  const double dmgPitch = 0.035 * rearCrush - 0.055 * frontCrush - 0.025 * hoodCrush;
  const double dmgRoll = 0.045 * (leftCrush - rightCrush);
  root.rotation.x += dmgPitch;
  root.rotation.z += dmgRoll;
  root.position.y -= 0.022 * intensity;
}

CarVisualState busStateAtRest() {
  CarVisualState s;
  s.speedKmh = 0;
  s.rpm = 800;
  s.gear = 1;
  s.indicator = 0;
  s.hazard = false;
  s.blinkOn = false;
  s.lowBeam = true;
  s.highBeam = false;
  s.handbrake = false;
  s.ignition = true;
  s.engineRunning = true;
  s.abs = false;
  s.seatbelt = true;
  s.fuel = 0.6;
  s.automatic = true;
  s.showGear = false;
  s.odometerKm = 0;
  s.steerWheel = 0;
  s.wheelSteer = {0, 0, 0, 0};
  s.wheelSpin = {0, 0, 0, 0};
  s.wheelY = {0.48, 0.48, 0.48, 0.48};
  s.clutch = 0;
  s.brake = 0;
  s.throttle = 0;
  s.handbrakeLever = 0;
  s.braking = false;
  s.reversing = false;
  return s;
}

}  // namespace

TrafficRenderer::TrafficRenderer()
    : people(std::make_unique<PeopleRenderer>(CROWD_MAX)),
      emergency_(std::make_unique<EmergencyFleet>()),
      busState_(busStateAtRest()) {
  group->name = "traffic";
  if (emergency_) group->add(emergency_->group);
  if (people) group->add(people->group);
}

// --- 2.6 lane perf ---
void TrafficRenderer::forgetCars() {
  for (auto& [id, m] : cars_.list) group->remove(m->group);
  cars_.list.clear();
  cars_.at.clear();
  carAssetCache_.clear();
  carShadowCache_.clear();
  pool_.clear();   // (2.6 lane cars: by their bodies)
}
// --- lane perf: end ---

void TrafficRenderer::update(const std::vector<TrafficCar*>& cars, const std::vector<Pedestrian*>& peds, double time, const std::vector<Cyclist*>& cyclists) {
  std::unordered_set<int64_t> seen;
  const bool blinkOn = std::fmod(std::floor(time * 3), 2) == 0;
  std::unordered_set<int64_t> seenB;
  // (the emergency vehicles have their own models: render/emergency.ts)
  if (emergency_) emergency_->update(cars, time, view);
  for (const TrafficCar* c : cars) {
    if (emKind(c->style) >= 0) continue;
    if (c->style == BUS_STYLE) {
      // a city bus: the lamps say where it is going (to the stop, out of it)
      seenB.insert(c->id);
      PlayerBus* b = buses_.get(c->id);
      if (!b) {
        std::unique_ptr<PlayerBus> made;
        if (!busPool_.empty()) {
          made = std::move(busPool_.back());
          busPool_.pop_back();
        } else made = std::make_unique<PlayerBus>();
        made->root->traverse([](Object3D& o) {
          if (o.type == ObjectType::Mesh || o.type == ObjectType::InstancedMesh) o.castShadow = true;
        });
        b = buses_.set(c->id, std::move(made));
        group->add(b->root);
      }
      // (where it is drawn: eased through the corners of its way – sim/smoothpose.ts)
      const DrawnAt d = drawnOf(*c);
      const double bInt = clamp(c->damage.intensity, 0.0, 1.5);
      const bool bHazard = c->damage.hazardOn || c->damage.disabled;
      b->root->position.set(d.x, c->y - 0.03 * bInt, d.z);
      b->root->rotation.set(c->pitch + 0.02 * c->damage.rear - 0.03 * c->damage.front, d.yaw - 0.45 * c->knockYaw, 0.035 * (c->damage.left - c->damage.right), Euler::YXZ);
      // its line and where it goes, on the displays (drawn anew only when they change)
      const BusOnLine* line = c->bus && c->bus->line ? &*c->bus->line : nullptr;
      b->setLine(line ? line->ref : std::string(), line ? line->to : std::string());
      CarVisualState& st = busState_;
      std::fill(st.wheelSpin.begin(), st.wheelSpin.end(), c->wheelSpin);
      // (its front wheels steered as it turns: sim/smoothpose.ts)
      st.wheelSteer[0] = st.wheelSteer[1] = steerOf(*c);
      st.hazard = bHazard;
      st.indicator = bHazard ? 0 : c->blinker;
      st.blinkOn = blinkOn;
      st.braking = c->braking || c->damage.disabled;
      st.speedKmh = c->v * 3.6;
      const double busDist = view ? std::hypot(d.x - view->position.x, d.z - view->position.z) : 35.0;
      b->setExpLod(VehicleStream::pickLod(busDist, false));
      b->setDoors(c->bus && c->bus->doors ? 1.0 : 0.0);
      b->update(st, 0, time);
      continue;
    }
    seen.insert(c->id);
    CarExterior* m = cars_.get(c->id);
    if (!m) {
      const CarDims* body = dimsOfStyle(c->style);   // (2.6 lane cars)
      std::vector<std::unique_ptr<CarExterior>>& pool = pool_[body];
      std::unique_ptr<CarExterior> made;
      if (!pool.empty()) {
        made = std::move(pool.back());
        pool.pop_back();
      } else made = std::make_unique<CarExterior>(c->color, CarExteriorOptions{.dims = body, .lettering = LETTERING, .merged = mergeTrafficCars, .far = trafficCarsFar});   // (2.6 lane perf; lane cars: the body of its style)
      // (2.1.3: the cars of the traffic carry the game's site too – 1.7.7's carried none; the ink follows the paint)
      made->setPaint(c->color);
      clearDamageRig(made->group);
      m = cars_.set(c->id, std::move(made));
      group->add(m->group);
      // --- 2.6 lane n --- (a taxi carries its sign; a model that carried one for another car loses it)
      ObjectPtr sign;
      for (const ObjectPtr& part : m->group->children)
        if (part && part->name == "taxiSign") sign = part;
      if (c->taxi && !sign) m->group->add(taxiSign(m->dims.height));
      else if (!c->taxi && sign) m->group->remove(sign);
      // --- lane n: end ---
    }
    const DrawnAt d = drawnOf(*c);
    m->group->position.set(d.x, c->y, d.z);
    m->group->rotation.set(c->pitch, d.yaw, 0, Euler::YXZ);
    const double dmgDist = view ? std::hypot(d.x - view->position.x, d.z - view->position.z) : 35.0;
    if (!view || dmgDist <= 140.0) {
      applyTrafficDamage(*c, *m, time);
    } else {
      clearDamageRig(m->group);
    }
    m->setPrimitive(primitive);
    const double dist = view ? std::hypot(d.x - view->position.x, d.z - view->position.z) : 35.0;
    // 2.7.0 / 3.0.0: experimental 3D street traffic with progressive distance LOD (never on primitive/low)
    if (!primitive && expvehicle::enabled()) {
      auto ait = carAssetCache_.find(c->id);
      if (ait == carAssetCache_.end()) {
        ait = carAssetCache_.emplace(c->id, trafficCarAssetIdFor(c->style, c->id)).first;
      }
      const ModelLod wantedLod = VehicleStream::pickLod(dist, false);
      const bool glbActive = m->syncExperimental(ait->second, wantedLod, c->color);
      // Never draw the old procedural boxy traffic body while the GLB fleet asset is loading:
      // hide the procedural children until the real GLB is active; fall back only if loading permanently failed.
      if (!glbActive) {
        const bool loadFailed = VehicleStream::get().failed(ait->second, wantedLod);
        const bool expFailedFallback = loadFailed && !m->experimentalActive();
        for (const ObjectPtr& ch : m->group->children) {
          if (!ch || (m->expRig() && ch == m->expRig()->holder)) continue;
          if (ch->name == "taxiSign" || ch->name == "trafficDamage" || ch->name == "car:primitive") continue;
          ch->visible = expFailedFallback;
        }
      }
    } else {
      if (m->experimentalActive()) m->syncExperimental("", ModelLod::Far);
      if (!primitive && m->expRig()) {
        // Restore procedural body if it was hidden while waiting for a GLB and experimental models were then turned off.
        for (const ObjectPtr& ch : m->group->children) {
          if (!ch || ch == m->expRig()->holder) continue;
          if (ch->name == "trafficDamage" || ch->name == "car:primitive") continue;
          ch->visible = true;
        }
      }
    }
    // Skip shadow casting on distant traffic cars (>70 m) to cut shadow-map draw calls in dense cities.
    if (view) {
      const bool wantShadow = dist <= 70.0;
      auto sit = carShadowCache_.find(c->id);
      if (sit == carShadowCache_.end() || sit->second != wantShadow) {
        carShadowCache_[c->id] = wantShadow;
        m->group->traverse([wantShadow](Object3D& o) {
          if (o.type == ObjectType::Mesh || o.type == ObjectType::InstancedMesh) o.castShadow = wantShadow;
        });
      }
    }
    // Skip wheel spin/steer updates on far cars (>85 m) where wheel rotation is sub-pixel.
    if (dist <= 85.0) {
      const double r = m->dims.wheelRadius;
      const double steer = steerOf(*c);
      m->setWheels({steer, steer, 0, 0}, {c->wheelSpin, c->wheelSpin, c->wheelSpin, c->wheelSpin}, {r, r, r, r});
    }
    const bool hazard = c->damage.hazardOn || c->damage.disabled;
    m->setLamps({.low = true,
                 .high = highOf ? highOf(c->id) : false,
                 .brake = c->braking || c->damage.disabled,
                 .reverse = false,
                 .left = blinkOn && (hazard || c->blinker < 0),
                 .right = blinkOn && (hazard || c->blinker > 0)});
    if (!c->damage.isIntact() || c->damage.hazardOn || c->damage.disabled) {
      const bool frontLampBroken = (c->damage.damagedPanels & (TrafficCar::TDP_FRONT_LAMP_L | TrafficCar::TDP_FRONT_LAMP_R)) != 0 && c->damage.front > 0.45;
      const bool rearLampBroken = (c->damage.damagedPanels & (TrafficCar::TDP_REAR_LAMP_L | TrafficCar::TDP_REAR_LAMP_R)) != 0 && c->damage.rear > 0.45;
      if (frontLampBroken) m->head->color.setHex(0x303236);
      if (rearLampBroken) m->tail->color.setHex(0x2c0909);
    }
  }
  for (auto it = cars_.list.begin(); it != cars_.list.end();) {
    if (seen.count(it->first)) {
      ++it;
      continue;
    }
    CarExterior& m = *it->second;
    group->remove(m.group);
    pool_[&m.dims].push_back(std::move(it->second));   // (2.6 lane cars: kept for the next car of its body)
    cars_.at.erase(it->first);
    carAssetCache_.erase(it->first);
    carShadowCache_.erase(it->first);
    it = cars_.list.erase(it);
  }
  for (auto it = buses_.list.begin(); it != buses_.list.end();) {
    if (seenB.count(it->first)) {
      ++it;
      continue;
    }
    group->remove(it->second->root);
    busPool_.push_back(std::move(it->second));
    buses_.at.erase(it->first);
    it = buses_.list.erase(it);
  }
  drawPeople(peds, time);
  std::unordered_set<int64_t> seenC;
  for (const Cyclist* c : cyclists) {
    seenC.insert(c->id);
    CyclistModel* m = cyclists_.get(c->id);
    if (!m) {
      std::unique_ptr<CyclistModel> made;
      if (!cyclistPool_.empty()) {
        made = std::move(cyclistPool_.back());
        cyclistPool_.pop_back();
      } else made = CyclistModel::create ? CyclistModel::create(c->colour) : makeCyclistModel(c->colour);
      made->setColour(c->colour);
      m = cyclists_.set(c->id, std::move(made));
      group->add(m->group);
    }
    m->group->position.set(c->x, c->y, c->z);
    m->group->rotation.y = c->yaw;
    m->pose(c->phase, c->roll, c->down > 0);
  }
  for (auto it = cyclists_.list.begin(); it != cyclists_.list.end();) {
    if (seenC.count(it->first)) {
      ++it;
      continue;
    }
    group->remove(it->second->group);
    cyclistPool_.push_back(std::move(it->second));
    cyclists_.at.erase(it->first);
    it = cyclists_.list.erase(it);
  }
}

void TrafficRenderer::drawPeople(const std::vector<Pedestrian*>& peds, double time) {
  Camera* cam = view;
  double cx = 0;
  double cz = 0;
  double fx = 0;
  double fz = 0;
  if (cam) {
    cx = cam->position.x;
    cz = cam->position.z;
    anchorX_ = std::isfinite(cx) ? std::round(cx / 500.0) * 500.0 : 0.0;
    anchorZ_ = std::isfinite(cz) ? std::round(cz / 500.0) * 500.0 : 0.0;
    if (people) people->setViewPos(cx, cz);
    cam->getWorldDirection(look_);
    const double h = std::hypot(look_.x, look_.z);
    const double l = h != 0 && h == h ? h : 1;
    fx = look_.x / l;
    fz = look_.z / l;
  } else if (!peds.empty()) {
    anchorX_ = std::isfinite(peds[0]->x) ? std::round(peds[0]->x / 500.0) * 500.0 : 0.0;
    anchorZ_ = std::isfinite(peds[0]->z) ? std::round(peds[0]->z / 500.0) * 500.0 : 0.0;
  }
  std::vector<PersonPose>& shown = shown_;
  shown.clear();
  for (const Pedestrian* p : peds) {
    if (cam) {
      const double dx = p->x - cx;
      const double dz = p->z - cz;
      const double d2 = dx * dx + dz * dz;
      if (d2 > 170 * 170 || (d2 > 45 * 45 && dx * fx + dz * fz < -0.2 * std::sqrt(d2))) continue;
    }
    PersonPose q;
    q.x = p->x;
    q.y = p->y;
    q.z = p->z;
    q.yaw = p->yaw;
    q.walk = p->phase >= 0 ? p->phase : -1;
    q.look = p->colour;
    q.head = p->head;
    q.startle = p->startle;
    q.lean = p->lean;
    q.umbrella = p->umbrella;
    shown.push_back(q);
  }
  if (people) people->update(shown, time);
}

namespace {

/** An arrow pointing along +X, 17 cm long (a lamp of an arrow light). */
GeometryPtr arrowShape() {
  Shape s;
  s.moveTo(-0.085, -0.022);
  s.lineTo(0.01, -0.022);
  s.lineTo(0.01, -0.062);
  s.lineTo(0.085, 0);
  s.lineTo(0.01, 0.062);
  s.lineTo(0.01, 0.022);
  s.lineTo(-0.085, 0.022);
  s.closePath();
  return shapeGeometry(s);
}

}  // namespace

SignalRenderer::SignalRenderer(const World& world, const SignalSystem* signals) {
  group->name = "signals";
  rebuild(world, signals);
}

void SignalRenderer::rebuild(const World& world, const SignalSystem* signals) {
  for (const std::shared_ptr<InstancedMesh>& m : {housing_, housing_ ? lamps_ : nullptr, arrowHousing_, arrowLamps_, turnHousing_, turnLamps_}) {
    if (!m) continue;
    group->remove(m);
    m->geometry->dispose();
    m->material->dispose();
    m->dispose();
  }
  for (const std::shared_ptr<InstancedMesh>& m : bucketMeshes_) {
    if (!m) continue;
    group->remove(m);
    m->dispose();
  }
  bucketMeshes_.clear();
  buckets_.clear();
  hiddenPoles_.clear();
  housing_ = nullptr;
  lamps_ = nullptr;
  arrowHousing_ = nullptr;
  arrowLamps_ = nullptr;
  turnHousing_ = nullptr;
  turnLamps_ = nullptr;
  heads_.clear();
  arrowHeads_.clear();
  turnHeads_.clear();
  std::vector<HeadSpot> turnSpots;
  poles.clear();
  PolySample tmp = newPolySample();
  std::vector<HeadSpot> placements;
  const auto place = [&](const Edge& edge, double s, double dir, int controller, int grp, double side, const Arm* arrow = nullptr) -> bool {
    samplePolyline(edge.pl, jsMax(0.2, jsMin(edge.len - 0.2, s)), tmp);
    const double lat = -dir * side;   // driver's right when side = 1
    const double sw = lat > 0 ? edge.swL : edge.swR;
    const double out = edge.width / 2 + (sw > 0 ? 0.55 : 0.9);
    const double x = tmp.x + tmp.tz * out * lat;
    const double z = tmp.z - tmp.tx * out * lat;
    // Never place a traffic signal pole inside another drivable carriageway (e.g. left repeater on
    // a narrow dual-carriageway divider landing in the opposite lanes, or inside a cross-street lane).
    bool inCarriageway = false;
    world.edgesInBox(x - 16.0, z - 16.0, x + 16.0, z + 16.0, [&](const Edge& other) {
      if (inCarriageway || &other == &edge) return;
      if (other.lanesF + other.lanesB <= 0 || other.layer != edge.layer) return;
      PolyProjection pr;
      projectOnPolyline(other.pl, x, z, pr);
      const double clear = (side < 0.0) ? (other.width * 0.5 + 0.50) : std::max(0.2, other.width * 0.5 - 0.15);
      if (pr.d2 < clear * clear) inCarriageway = true;
    });
    if (inCarriageway) return false;
    const double y = world.edgeY(edge, s, x, z) + (sw > 0 ? KERB_H : -0.1);
    const double fx = -tmp.tx * dir;
    const double fz = -tmp.tz * dir;
    placements.push_back({x, y, z, std::atan2(-fx, -fz), controller, grp, arrow});
    return true;
  };
  for (const Node* node : world.allNodes) {
    // (lights that are out of order stand there all the same – and flash)
    if (node->stub || (node->ctrl != CTRL_SIGNALS && !node->dark) || node->sc < 0) continue;
    for (const Arm* arm : node->arms) {
      if (arm->lamp < 0 || !arm->isApproach) continue;
      const Edge& e = *arm->edge;
      const double dir = arm->out ? -1 : 1;
      // the pole stands a little beyond the stop line so the first car can still see it
      const double d = jsMax(arm->cut + 0.3, arm->stopS - 2.6);
      const double s = arm->out ? d : e.len - d;
      const size_t before = placements.size();
      // (the arrow for turning right hangs beside the head at the right-hand kerb)
      place(e, s, dir, node->sc, arm->lamp, 1, signals && signals->arrows.has(arm) ? arm : nullptr);
      const int lanesIn = arm->out ? e.lanesB : e.lanesF;
      const bool both = lanesIn >= 2 || e.lanesF == 0 || e.lanesB == 0;
      if (both) place(e, s, dir, node->sc, arm->lamp, -1);
      // (2.4, N5: an arrow signal of its own for a turn – a head of three arrow lamps beside each main head of the
      // approach: the right turn's on its right, the left turn's on its left, straight on's left of that)
      const size_t heads = placements.size() - before;
      if (arm->turnLamps() && heads > 0) {
        for (size_t h = 0; h < heads; h++) {
          const HeadSpot main = placements[before + h];
          double left = 0.34;
          for (const int t : {TURN_RIGHT, TURN_LEFT, TURN_STRAIGHT}) {
            if (arm->turnLamp[t] < 0) continue;
            // (seen from the approaching car, its right is the head's local −X: (cos yaw, −sin yaw) is local +X)
            double side = -0.34;
            if (t != TURN_RIGHT) {
              side = left;
              left += 0.34;
            }
            HeadSpot spot = main;
            spot.x += side * std::cos(main.yaw);
            spot.z -= side * std::sin(main.yaw);
            spot.group = arm->turnLamp[t];
            spot.arrow = nullptr;
            spot.turn = t;
            turnSpots.push_back(spot);
          }
        }
      }
    }
  }
  for (const CrossingJson* c : world.crossings) {
    if (c->k != XING_SIGNAL || !c->sc) continue;
    const Edge& e = *world.edges[c->e];
    // crossings that belong to a junction are served by its heads
    const bool nearA = (e.a->ctrl == CTRL_SIGNALS || e.a->dark) && c->s < 40;
    const bool nearB = (e.b->ctrl == CTRL_SIGNALS || e.b->dark) && e.len - c->s < 40;
    if (nearA || nearB) continue;
    if (e.lanesF > 0) place(e, c->s + c->w / 2 + 0.8, 1, *c->sc, c->g.value_or(0), 1);
    if (e.lanesB > 0) place(e, c->s - c->w / 2 - 0.8, -1, *c->sc, c->g.value_or(0), 1);
  }

  spots = placements;
  spots.insert(spots.end(), turnSpots.begin(), turnSpots.end());
  const int n = static_cast<int>(placements.size());
  double sumX = 0.0, sumZ = 0.0;
  for (const HeadSpot& p : placements) {
    sumX += p.x;
    sumZ += p.z;
  }
  const double anchorX = n > 0 ? std::round((sumX / n) / 500.0) * 500.0 : 0.0;
  const double anchorZ = n > 0 ? std::round((sumZ / n) / 500.0) * 500.0 : 0.0;
  // For dense city networks (n > 64, e.g. Kassel with 1,500+ heads), use compact geometry and
  // 600 m distance- and frustum-culled spatial buckets while preserving the exact 2-mesh layout on small tests.
  const bool dense = n > 64;
  const GeometryPtr pole = cylinderGeometry(0.055, 0.065, 3.5, dense ? 6 : 8, 1, true);
  pole->translate(0, 1.75, 0);
  const GeometryPtr box = boxGeometry(0.3, 0.92, 0.22);
  box->translate(0, 3.0, 0.02);
  const GeometryPtr visor = boxGeometry(0.34, 0.03, 0.2);
  visor->translate(0, 3.47, -0.16);
  std::vector<GeometryPtr> parts;
  for (const GeometryPtr& indexed : {pole, box, visor}) {
    GeometryPtr g = indexed->toNonIndexed();
    g->deleteAttribute("uv");
    parts.push_back(g);
  }
  const GeometryPtr merged = mergeGeometries(parts, false);
  merged->computeVertexNormals();
  const GeometryPtr lampGeo = circleGeometry(0.095, dense ? 8 : 14);
  const MaterialPtr housingMat = lambert({.color = Color(0x1d2022)});
  const MaterialPtr lampMat = basic({.color = Color(0xffffff), .fog = true});
  Matrix4 m4;
  Quaternion q;
  const Vector3 up(0, 1, 0);
  Vector3 off;
  const Color dark(0x111111);
  if (!dense) {
    const std::shared_ptr<InstancedMesh> housing = make<InstancedMesh>(merged, housingMat, std::max(1, n));
    lamps_ = make<InstancedMesh>(lampGeo, lampMat, std::max(1, n * 3));
    housing->position.set(anchorX, 0.0, anchorZ);
    housing->updateMatrix();
    lamps_->position.set(anchorX, 0.0, anchorZ);
    lamps_->updateMatrix();
    for (int i = 0; i < n; i++) {
      const HeadSpot& p = placements[static_cast<size_t>(i)];
      // the head faces along its local -Z (same convention as sign plates)
      q.setFromAxisAngle(up, p.yaw);
      m4.compose(Vector3(p.x - anchorX, p.y - 0.25, p.z - anchorZ), q, Vector3(1, 1, 1));
      housing->setMatrixAt(i, m4);
      for (int k = 0; k < 3; k++) {
        off.set(0, 3.0 + 0.29 - k * 0.29 - 0.25, -0.095).applyQuaternion(q);
        // CircleGeometry faces +Z: turn it round to face -Z
        const Quaternion ql = q.clone().multiply(Quaternion().setFromAxisAngle(up, PI));
        m4.compose(Vector3(p.x - anchorX + off.x, p.y + off.y, p.z - anchorZ + off.z), ql, Vector3(1, 1, 1));
        lamps_->setMatrixAt(i * 3 + k, m4);
        lamps_->setColorAt(i * 3 + k, dark);
      }
      heads_.push_back({p.controller, p.group, i * 3, -1, lamps_.get(), -1});
      poles.insert(poles.end(), {p.x, p.y, p.z, 0.08});
    }
    housing->count = n;
    lamps_->count = n * 3;
    housing->instanceMatrix->needsUpdate();
    lamps_->instanceMatrix->needsUpdate();
    housing->frustumCulled = false;
    lamps_->frustumCulled = false;
    housing_ = housing;
    group->add(housing, lamps_);
  } else {
    constexpr double CELL = 600.0;
    std::map<std::pair<int, int>, std::vector<size_t>> cells;
    for (size_t i = 0; i < placements.size(); i++) {
      const int gx = static_cast<int>(std::floor(placements[i].x / CELL));
      const int gz = static_cast<int>(std::floor(placements[i].z / CELL));
      cells[{gx, gz}].push_back(i);
    }
    for (const auto& [cell, indices] : cells) {
      const int cnt = static_cast<int>(indices.size());
      double cx = 0.0, cz = 0.0;
      for (size_t idx : indices) {
        cx += placements[idx].x;
        cz += placements[idx].z;
      }
      cx /= cnt;
      cz /= cnt;
      double rMax = 6.0;
      for (size_t idx : indices) {
        const double d = std::hypot(placements[idx].x - cx, placements[idx].z - cz) + 6.0;
        if (d > rMax) rMax = d;
      }
      const double ax = std::round(cx / 500.0) * 500.0;
      const double az = std::round(cz / 500.0) * 500.0;
      const auto hMesh = make<InstancedMesh>(merged, housingMat, cnt);
      const auto lMesh = make<InstancedMesh>(lampGeo, lampMat, cnt * 3);
      hMesh->position.set(ax, 0.0, az);
      hMesh->updateMatrix();
      lMesh->position.set(ax, 0.0, az);
      lMesh->updateMatrix();
      const int bucketId = static_cast<int>(buckets_.size());
      std::vector<size_t> headIndices;
      headIndices.reserve(static_cast<size_t>(cnt));
      for (int i = 0; i < cnt; i++) {
        const HeadSpot& p = placements[indices[static_cast<size_t>(i)]];
        q.setFromAxisAngle(up, p.yaw);
        m4.compose(Vector3(p.x - ax, p.y - 0.25, p.z - az), q, Vector3(1, 1, 1));
        hMesh->setMatrixAt(i, m4);
        for (int k = 0; k < 3; k++) {
          off.set(0, 3.0 + 0.29 - k * 0.29 - 0.25, -0.095).applyQuaternion(q);
          const Quaternion ql = q.clone().multiply(Quaternion().setFromAxisAngle(up, PI));
          m4.compose(Vector3(p.x - ax + off.x, p.y + off.y, p.z - az + off.z), ql, Vector3(1, 1, 1));
          lMesh->setMatrixAt(i * 3 + k, m4);
          lMesh->setColorAt(i * 3 + k, dark);
        }
        headIndices.push_back(heads_.size());
        heads_.push_back({p.controller, p.group, i * 3, -1, lMesh.get(), bucketId});
        poles.insert(poles.end(), {p.x, p.y, p.z, 0.08});
      }
      hMesh->count = cnt;
      lMesh->count = cnt * 3;
      hMesh->instanceMatrix->needsUpdate();
      lMesh->instanceMatrix->needsUpdate();
      hMesh->frustumCulled = true;
      lMesh->frustumCulled = true;
      hMesh->computeBoundingSphere();
      lMesh->computeBoundingSphere();
      bucketMeshes_.push_back(hMesh);
      bucketMeshes_.push_back(lMesh);
      buckets_.push_back(Bucket{cx, cz, rMax, hMesh, lMesh, std::move(headIndices), true});
      group->add(hMesh, lMesh);
    }
  }

  // ---- 2.4 (N5): the heads of arrow signals per turn – the main head's box without a pole, three arrow lamps ----
  if (!turnSpots.empty()) {
    std::vector<GeometryPtr> boxParts;
    for (const GeometryPtr& indexed : {box, visor}) {
      GeometryPtr g = indexed->toNonIndexed();
      g->deleteAttribute("uv");
      boxParts.push_back(g);
    }
    const GeometryPtr head = mergeGeometries(boxParts, false);
    head->computeVertexNormals();
    const int count = static_cast<int>(turnSpots.size());
    const std::shared_ptr<InstancedMesh> turnHousing = make<InstancedMesh>(head, lambert({.color = Color(0x1d2022)}), count);
    // (the arrow a little larger than the green arrow's: it fills the lens of a full head)
    const GeometryPtr arrowLens = arrowShape();
    arrowLens->scale(1.1, 1.1, 1);
    const std::shared_ptr<InstancedMesh> turnLamps = make<InstancedMesh>(arrowLens, basic({.color = Color(0xffffff), .fog = true}), count * 3);
    turnHousing->position.set(anchorX, 0.0, anchorZ);
    turnHousing->updateMatrix();
    turnLamps->position.set(anchorX, 0.0, anchorZ);
    turnLamps->updateMatrix();
    const Vector3 ahead(0, 0, 1);
    for (int i = 0; i < count; i++) {
      const HeadSpot& p = turnSpots[static_cast<size_t>(i)];
      q.setFromAxisAngle(up, p.yaw);
      m4.compose(Vector3(p.x - anchorX, p.y - 0.25, p.z - anchorZ), q, Vector3(1, 1, 1));
      turnHousing->setMatrixAt(i, m4);
      // (the shape points along +X; turned round to face the car it points to the car's right – left: half a turn
      // more about its own axis, straight on: a quarter, up)
      const double spin = p.turn == TURN_LEFT ? PI : p.turn == TURN_STRAIGHT ? PI / 2 : 0;
      const Quaternion ql = q.clone().multiply(Quaternion().setFromAxisAngle(up, PI)).multiply(Quaternion().setFromAxisAngle(ahead, spin));
      for (int k = 0; k < 3; k++) {
        off.set(0, 3.0 + 0.29 - k * 0.29 - 0.25, -0.095).applyQuaternion(q);
        m4.compose(Vector3(p.x - anchorX + off.x, p.y + off.y, p.z - anchorZ + off.z), ql, Vector3(1, 1, 1));
        turnLamps->setMatrixAt(i * 3 + k, m4);
        turnLamps->setColorAt(i * 3 + k, dark);
      }
      turnHeads_.push_back({p.controller, p.group, i * 3, -1});
    }
    turnHousing->instanceMatrix->needsUpdate();
    turnLamps->instanceMatrix->needsUpdate();
    turnHousing->frustumCulled = false;
    turnLamps->frustumCulled = false;
    turnHousing_ = turnHousing;
    turnLamps_ = turnLamps;
    group->add(turnHousing, turnLamps);
  }

  // ---- the green arrows: a smaller head with two arrow lamps (amber, green) on the kerb side of the main one ----
  std::vector<HeadSpot> withArrow;
  for (const HeadSpot& p : placements)
    if (p.arrow) withArrow.push_back(p);
  if (withArrow.empty()) return;
  // (seen from the approaching car, to the right of the head is its local -X)
  const double SIDE = -0.34;
  const GeometryPtr smallBox = boxGeometry(0.3, 0.63, 0.22);
  smallBox->translate(SIDE, 2.855, 0.02);
  const GeometryPtr small = smallBox->toNonIndexed();
  small->deleteAttribute("uv");
  small->computeVertexNormals();
  const int arrows = static_cast<int>(withArrow.size());
  const std::shared_ptr<InstancedMesh> arrowHousing = make<InstancedMesh>(small, lambert({.color = Color(0x1d2022)}), arrows);
  const std::shared_ptr<InstancedMesh> arrowLamps = make<InstancedMesh>(arrowShape(), basic({.color = Color(0xffffff), .fog = true}), arrows * 2);
  arrowHousing->position.set(anchorX, 0.0, anchorZ);
  arrowHousing->updateMatrix();
  arrowLamps->position.set(anchorX, 0.0, anchorZ);
  arrowLamps->updateMatrix();
  const Quaternion turned = Quaternion().setFromAxisAngle(up, PI);
  for (int i = 0; i < arrows; i++) {
    const HeadSpot& p = withArrow[static_cast<size_t>(i)];
    q.setFromAxisAngle(up, p.yaw);
    m4.compose(Vector3(p.x - anchorX, p.y - 0.25, p.z - anchorZ), q, Vector3(1, 1, 1));
    arrowHousing->setMatrixAt(i, m4);
    // (the shape faces +Z and points along +X: turned round it faces the car and points to its right)
    const Quaternion ql = q.clone().multiply(turned);
    for (int k = 0; k < 2; k++) {
      off.set(SIDE, 3.0 - k * 0.29 - 0.25, -0.095).applyQuaternion(q);
      m4.compose(Vector3(p.x - anchorX + off.x, p.y + off.y, p.z - anchorZ + off.z), ql, Vector3(1, 1, 1));
      arrowLamps->setMatrixAt(i * 2 + k, m4);
      arrowLamps->setColorAt(i * 2 + k, dark);
    }
    arrowHeads_.push_back({p.arrow, i * 2, -9});
  }
  arrowHousing->instanceMatrix->needsUpdate();
  arrowLamps->instanceMatrix->needsUpdate();
  arrowHousing->frustumCulled = false;
  arrowLamps->frustumCulled = false;
  arrowHousing_ = arrowHousing;
  arrowLamps_ = arrowLamps;
  group->add(arrowHousing, arrowLamps);
}

void SignalRenderer::update(const SignalSystem& signals, double camX, double camZ) {
  if (!buckets_.empty() && std::isfinite(camX) && std::isfinite(camZ)) {
    constexpr double MAX_DIST = 650.0;
    for (Bucket& b : buckets_) {
      const double dx = b.cx - camX;
      const double dz = b.cz - camZ;
      const double lim = MAX_DIST + b.radius;
      const bool vis = (dx * dx + dz * dz) <= lim * lim;
      if (vis != b.visible) {
        b.visible = vis;
        if (b.housing) b.housing->visible = vis;
        if (b.lamps) b.lamps->visible = vis;
        if (vis) {
          for (size_t hi : b.headIndices) heads_[hi].state = -99;
        }
      }
    }
  }
  const Color red(0xff2a1a);
  const Color amber(0xffb000);
  const Color green(0x1aff6a);
  const Color dark(0x141414);
  bool changed = false;
  // (out of order: the amber lamp flashes, once a second)
  const bool flash = std::fmod(signals.time, 1) < 0.5;
  dirtyLamps_.clear();
  for (Head& h : heads_) {
    if (h.bucket >= 0 && !buckets_[static_cast<size_t>(h.bucket)].visible) continue;
    int st = signals.get(h.controller, h.group);
    if (st == SIG_FLASH && !flash) st = -1;
    if (st == SIG_GREEN_FLASH) st = signals.greenFlashLit(h.controller, h.group) ? SIG_GREEN : -1;
    if (st == h.state) continue;
    h.state = st;
    InstancedMesh* lm = h.mesh ? h.mesh : lamps_.get();
    if (!lm) continue;
    lm->setColorAt(h.lamp, st == SIG_RED || st == SIG_RED_AMBER ? red : dark);
    lm->setColorAt(h.lamp + 1, st == SIG_AMBER || st == SIG_RED_AMBER || st == SIG_FLASH ? amber : dark);
    lm->setColorAt(h.lamp + 2, st == SIG_GREEN ? green : dark);
    dirtyLamps_.push_back(lm);
  }
  if (!dirtyLamps_.empty()) {
    std::sort(dirtyLamps_.begin(), dirtyLamps_.end());
    dirtyLamps_.erase(std::unique(dirtyLamps_.begin(), dirtyLamps_.end()), dirtyLamps_.end());
    for (InstancedMesh* lm : dirtyLamps_)
      if (lm && lm->instanceColor) lm->instanceColor->needsUpdate();
  }
  // (2.4, N5: the arrow signals per turn, as the main heads)
  if (turnLamps_) {
    changed = false;
    for (Head& h : turnHeads_) {
      int st = signals.get(h.controller, h.group);
      if (st == SIG_FLASH && !flash) st = -1;
      if (st == SIG_GREEN_FLASH) st = signals.greenFlashLit(h.controller, h.group) ? SIG_GREEN : -1;
      if (st == h.state) continue;
      h.state = st;
      changed = true;
      turnLamps_->setColorAt(h.lamp, st == SIG_RED || st == SIG_RED_AMBER ? red : dark);
      turnLamps_->setColorAt(h.lamp + 1, st == SIG_AMBER || st == SIG_RED_AMBER || st == SIG_FLASH ? amber : dark);
      turnLamps_->setColorAt(h.lamp + 2, st == SIG_GREEN ? green : dark);
    }
    if (changed && turnLamps_->instanceColor) turnLamps_->instanceColor->needsUpdate();
  }
  if (!arrowLamps_) return;
  changed = false;
  for (ArrowHead& h : arrowHeads_) {
    const int st = signals.arrow(h.arm);
    if (st == h.state) continue;
    h.state = st;
    changed = true;
    arrowLamps_->setColorAt(h.lamp, st == SIG_AMBER ? amber : dark);
    arrowLamps_->setColorAt(h.lamp + 1, st == SIG_GREEN ? green : dark);
  }
  if (changed && arrowLamps_->instanceColor) arrowLamps_->instanceColor->needsUpdate();
}

int SignalRenderer::turnLampColour(size_t i, int k) const {
  if (!turnLamps_ || i >= turnHeads_.size()) return -1;
  Color c;
  turnLamps_->getColorAt(turnHeads_[i].lamp + k, c);
  return static_cast<int>(c.getHex());
}

bool SignalRenderer::hidePoleNear(double x, double z, double maxDist) {
  const double maxD2 = maxDist * maxDist;
  double bestD2 = maxD2;
  std::shared_ptr<InstancedMesh> bestHousing;
  std::shared_ptr<InstancedMesh> bestLamps;
  int bestIdx = -1;
  Matrix4 bestHMat;
  Matrix4 m;
  auto alreadyHidden = [&](const InstancedMesh* h, int idx) {
    for (const HiddenPole& hp : hiddenPoles_) {
      if (hp.housingIdx == idx && hp.housing.lock().get() == h) return true;
    }
    return false;
  };
  auto scanPair = [&](const std::shared_ptr<InstancedMesh>& hMesh, const std::shared_ptr<InstancedMesh>& lMesh) {
    if (!hMesh || !lMesh) return;
    const double ax = hMesh->position.x;
    const double az = hMesh->position.z;
    for (int i = 0; i < hMesh->count; ++i) {
      if (alreadyHidden(hMesh.get(), i)) continue;
      hMesh->getMatrixAt(i, m);
      const double ddx = (m.elements[12] + ax) - x;
      const double ddz = (m.elements[14] + az) - z;
      const double d2 = ddx * ddx + ddz * ddz;
      if (d2 <= bestD2) {
        bestD2 = d2;
        bestHousing = hMesh;
        bestLamps = lMesh;
        bestIdx = i;
        bestHMat = m;
      }
    }
  };
  if (housing_ && lamps_) {
    scanPair(housing_, lamps_);
  } else {
    for (const Bucket& b : buckets_) scanPair(b.housing, b.lamps);
  }
  if (!bestHousing || !bestLamps || bestIdx < 0) return false;
  HiddenPole rec;
  rec.housing = bestHousing;
  rec.lamps = bestLamps;
  rec.housingIdx = bestIdx;
  rec.savedHousing = bestHMat;
  const Matrix4 zero = Matrix4().makeScale(0, 0, 0);
  bestHousing->setMatrixAt(bestIdx, zero);
  bestHousing->instanceMatrix->needsUpdate();
  for (int k = 0; k < 3; ++k) {
    const int li = bestIdx * 3 + k;
    if (li < bestLamps->count) {
      bestLamps->getMatrixAt(li, rec.savedLamps[static_cast<size_t>(k)]);
      bestLamps->setMatrixAt(li, zero);
    }
  }
  bestLamps->instanceMatrix->needsUpdate();
  hiddenPoles_.push_back(std::move(rec));
  return true;
}

void SignalRenderer::restoreHiddenPoles() {
  for (const HiddenPole& hp : hiddenPoles_) {
    if (auto h = hp.housing.lock()) {
      h->setMatrixAt(hp.housingIdx, hp.savedHousing);
      h->instanceMatrix->needsUpdate();
    }
    if (auto l = hp.lamps.lock()) {
      for (int k = 0; k < 3; ++k) {
        const int li = hp.housingIdx * 3 + k;
        if (li < l->count) l->setMatrixAt(li, hp.savedLamps[static_cast<size_t>(k)]);
      }
      l->instanceMatrix->needsUpdate();
    }
  }
  hiddenPoles_.clear();
}

}  // namespace fs
