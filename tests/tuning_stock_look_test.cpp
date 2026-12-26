// SPDX-License-Identifier: AGPL-3.0-only
/**
 * How the player's car looks before anything is tuned, and what a crash does to what was tuned
 * (render/expvehicle.h, render/tuningkit.h, render/damage.h) – on the real VW Passat B5.5 model:
 *
 *  1. the roundel on the grille is the fine one of the boot lid, fitted to the grille (the model's own there is
 *     an eight-cornered blob), and the emblem tuning still finds it;
 *  2. the steering wheel is the one modelled for the car (steering_wheels/passat3bg.glb) without any tuning chosen,
 *     the instructor's is a copy of it, and both change when another wheel is chosen;
 *  3. arch flares, diffuser, exhaust and a badge of the tuning kit are crushed with the body in a crash.
 *
 * Needs the car models of the machine the game is made on (as racing_tuning_v4_test): elsewhere nothing to test.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "platform/native/native.h"
#include "render/car.h"
#include "render/carshapes.h"
#include "render/damage.h"
#include "render/expvehicle.h"
#include "render/partmodels.h"
#include "render/tuningkit.h"
#include "render/vehiclestream.h"
#include "physics/vehicle/health.h"
#include "sim/vehicle/tuning.h"

using namespace fs;

namespace {

int gPass = 0;
int gFail = 0;

#define CHECK(cond, fmt, ...)                                         \
  do {                                                                \
    if (cond) {                                                       \
      gPass++;                                                        \
      std::printf("  [PASS] " fmt "\n", ##__VA_ARGS__);               \
    } else {                                                          \
      gFail++;                                                        \
      std::printf("  [FAIL] " fmt "\n", ##__VA_ARGS__);               \
    }                                                                 \
  } while (0)

const char* ASSETS_DIR = "/home/user/Documents/driving-simulator.blend/docs/game_assets";

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

struct Box {
  Vector3 lo{1e9, 1e9, 1e9}, hi{-1e9, -1e9, -1e9};
  size_t verts = 0;
  size_t meshes = 0;
};
/** The meshes shown under `node`, measured in the frame of `frame`. */
Box boxOf(Object3D& node, Object3D& frame) {
  Box b;
  frame.updateMatrixWorld(true);
  const Matrix4 inv = frame.matrixWorld.clone().invert();
  node.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    for (const Object3D* c = &o; c && c != &node; c = c->parent)
      if (!c->visible) return;
    auto& m = static_cast<Mesh&>(o);
    const AttrPtr p = m.geometry ? m.geometry->getAttribute("position") : nullptr;
    if (!p) return;
    Matrix4 rel;
    rel.multiplyMatrices(inv, m.matrixWorld);
    Vector3 v;
    for (size_t i = 0; i < p->count(); i++) {
      v.set(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(rel);
      b.lo.min(v);
      b.hi.max(v);
    }
    b.verts += p->count();
    b.meshes++;
  });
  return b;
}

std::unique_ptr<PlayerCar> loadPassat() {
  auto car = std::make_unique<PlayerCar>(carModelDims("passat3bg"));
  car->exterior.syncExperimental("passat3bg", ModelLod::Full, 0xf4f4f0);
  for (int i = 0; i < 8; i++) plat::native::pump();
  car->exterior.syncExperimental("passat3bg", ModelLod::Full, 0xf4f4f0);
  return car;
}

/** The kit put on, and given time for a part's model to come. */
void applyKit(TuningKitRig& kit, PlayerCar& car, const TuningSpec& spec) {
  kit.apply(&car, spec);
  CarVisualState vs{};
  vs.wheelY = {0.32, 0.32, 0.32, 0.32};
  vs.wheelSteer = {0, 0, 0, 0};
  vs.wheelSpin = {0, 0, 0, 0};
  for (int i = 0; i < 40; i++) {
    plat::native::pump();
    kit.update(vs);
  }
}

void testGrilleRoundel() {
  std::printf("\n1. The roundel on the grille\n");
  auto car = loadPassat();
  ExpVehicleRig* rig = car->exterior.expRig();
  const std::shared_ptr<Group> front = rig->node("Grille_VW_Emblem_Pivot"), rear = rig->node("Trunk_VW_Emblem_Pivot");
  CHECK(front && rear, "the model has a roundel on the grille and one on the boot lid");
  if (!front || !rear) return;
  const Box f = boxOf(*front, *rig->holder), r = boxOf(*rear, *rig->holder);
  bool crudeLeft = false, fine = false;
  front->traverse([&](Object3D& o) {
    if (lower(o.name).find("merged_") != std::string::npos && o.type == ObjectType::Mesh) crudeLeft = true;
    if (o.name == "Front_VW_Emblem_Fine") fine = true;
  });
  CHECK(fine && !crudeLeft && f.verts == r.verts && f.meshes == r.meshes,
        "the grille's roundel is the boot lid's fine one (%zu points in %zu parts; the lid's: %zu in %zu)", f.verts, f.meshes, r.verts, r.meshes);
  const double w = f.hi.x - f.lo.x, h = f.hi.y - f.lo.y;
  // round, on the car's middle, on the nose, standing upright rather than lying flat, a little larger than the lid's
  CHECK(std::abs(0.5 * (f.lo.x + f.hi.x)) < 0.01 && f.hi.z < -1.5 && std::abs(w - h) < 0.012 && w > 0.11 && w < 0.17 && w > (r.hi.x - r.lo.x) &&
            (f.hi.z - f.lo.z) < 0.08,
        "it is round and sits on the grille (%.3f m wide, %.3f m high, %.3f m deep, at z %.2f)", w, h, f.hi.z - f.lo.z, f.lo.z);
  // the letters stand the right way up and are not mirrored: the lid's monogram is narrower at its foot than at its
  // head (a V over a W) – so must the grille's be, and the same on its left as on the lid's left as each is looked at
  {
    const auto shape = [&](Object3D& pivot, bool isFront) {
      // the monogram: the part with the fewest… the narrowest part
      double best = 1e9, top = 0, foot = 0;
      pivot.traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh) return;
        auto& m = static_cast<Mesh&>(o);
        const AttrPtr p = m.geometry ? m.geometry->getAttribute("position") : nullptr;
        if (!p) return;
        rig->holder->updateMatrixWorld(true);
        Matrix4 rel;
        rel.multiplyMatrices(rig->holder->matrixWorld.clone().invert(), m.matrixWorld);
        double x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9;
        std::vector<Vector3> pts;
        Vector3 v;
        for (size_t i = 0; i < p->count(); i++) {
          v.set(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(rel);
          pts.push_back(v);
          x0 = std::min(x0, v.x), x1 = std::max(x1, v.x), y0 = std::min(y0, v.y), y1 = std::max(y1, v.y);
        }
        if (x1 - x0 >= best) return;
        best = x1 - x0;
        // how wide it is in its top fifth and in its bottom fifth
        double t0 = 1e9, t1 = -1e9, b0 = 1e9, b1 = -1e9;
        for (const Vector3& q : pts) {
          const double u = (q.y - y0) / std::max(1e-9, y1 - y0);
          if (u > 0.8) t0 = std::min(t0, q.x), t1 = std::max(t1, q.x);
          if (u < 0.2) b0 = std::min(b0, q.x), b1 = std::max(b1, q.x);
        }
        top = t1 - t0;
        foot = b1 - b0;
      });
      (void)isFront;
      return std::pair<double, double>(top, foot);
    };
    const auto [rTop, rFoot] = shape(*rear, false);
    const auto [fTop, fFoot] = shape(*front, true);
    CHECK(rTop > 0 && fTop > 0 && (rTop > rFoot) == (fTop > fFoot) && std::abs(fTop / fFoot - rTop / rFoot) < 0.25,
          "its letters stand as the lid's do (top : foot width – lid %.3f : %.3f, grille %.3f : %.3f)", rTop, rFoot, fTop, fFoot);
  }
  // the emblem tuning finds the new roundel: matt black goes onto grille and lid alike
  {
    TuningKitRig kit;
    TuningSpec spec;
    spec.emblem.selectPreset("matte_black");
    applyKit(kit, *car, spec);
    size_t painted = 0, parts = 0;
    front->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      parts++;
      const auto& m = static_cast<const Mesh&>(o);
      if (m.material && lower(m.material->name).find("trunk_vw") == std::string::npos) painted++;
    });
    CHECK(kit.emblemRig().detectedStockBadges() >= f.meshes + r.meshes && parts == f.meshes && painted == parts,
          "the emblem tuning finds it: %zu badge parts found, %zu of the grille's %zu repainted", kit.emblemRig().detectedStockBadges(), painted, parts);
  }
}

/** The names of the materials of the meshes shown under a node. */
std::set<std::string> materialsShown(Object3D& node) {
  std::set<std::string> out;
  node.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    for (const Object3D* c = &o; c && c != &node; c = c->parent)
      if (!c->visible) return;
    const auto& m = static_cast<const Mesh&>(o);
    if (m.material) out.insert(m.material->name);
  });
  return out;
}

void testSteeringWheel() {
  std::printf("\n2. The steering wheel, the driver's and the instructor's\n");
  auto car = loadPassat();
  ExpVehicleRig* rig = car->exterior.expRig();
  const std::shared_ptr<Group> pivot = rig->node("SteeringWheel_Pivot");
  CHECK(static_cast<bool>(pivot), "the model has a steering wheel");
  if (!pivot) return;
  const std::set<std::string> own = materialsShown(*pivot);
  const uint64_t rev0 = rig->steeringWheelRev();

  TuningKitRig kit;
  applyKit(kit, *car, TuningSpec{});
  const auto mounted = [&]() -> std::string {
    for (const ObjectPtr& ch : pivot->children)
      if (ch->name.rfind("tuning:steering_wheel_", 0) == 0) return ch->name.substr(22);
    return "";
  };
  const std::set<std::string> stockNow = materialsShown(*pivot);
  CHECK(mounted() == "passat3bg" && kit.activePartCount() == 0 && TuningSpec{}.isStock(),
        "nothing tuned: the wheel modelled for the car is on (%s), and it is no tuning part (%zu parts)", mounted().c_str(), kit.activePartCount());
  {
    // (the wheel in the car's model and the one modelled apart are named alike, material by material: told apart by
    // where they hang)
    size_t ownHidden = 0, ownShown = 0;
    for (const ObjectPtr& ch : pivot->children) {
      if (lower(ch->name).find("steeringwheel") == std::string::npos) continue;
      (ch->visible ? ownShown : ownHidden)++;
    }
    CHECK(ownHidden > 0 && ownShown == 0 && !stockNow.empty(), "the model's own wheel is hidden behind it (%zu of its parts hidden, %zu shown)", ownHidden, ownShown);
  }
  const uint64_t rev1 = rig->steeringWheelRev();
  ObjectPtr dual = rig->cloneSteeringWheelMesh();
  (void)own;
  CHECK(rev1 > rev0 && dual && materialsShown(*dual) == stockNow && boxOf(*dual, *dual).meshes == boxOf(*pivot, *pivot).meshes, "the instructor's wheel is a copy of that one (%zu materials)", dual ? materialsShown(*dual).size() : 0);

  // another wheel chosen: the driver's and the instructor's change together
  TuningSpec bmw;
  bmw.steeringWheel = "e39";
  applyKit(kit, *car, bmw);
  const std::set<std::string> e39 = materialsShown(*pivot);
  dual = rig->cloneSteeringWheelMesh();
  CHECK(mounted() == "e39" && kit.activePartCount() == 1 && e39 != stockNow && rig->steeringWheelRev() > rev1 && dual && materialsShown(*dual) == e39,
        "the BMW's wheel chosen: on the column (%s), counted as a part, and the instructor's copy is the same", mounted().c_str());

  // the kit taken off again: the model's own wheel is back
  kit.apply(nullptr, TuningSpec{});
  CHECK(mounted().empty() && materialsShown(*pivot) == own, "without the kit the model's own wheel shows again");
}

/** The body's skin (|x|) on the line along the car's cross axis through (y, z) on one side, or 0: over every mesh that is not the kit's. */
struct Skin {
  std::vector<float> tris;
  Skin(PlayerCar& car) {
    car.root->updateMatrixWorld(true);
    const Matrix4 inv = car.root->matrixWorld.clone().invert();
    car.root->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      for (const Object3D* c = &o; c; c = c->parent) {
        const std::string lo = lower(c->name);
        if (!c->visible || lo.find("tuning:") != std::string::npos || lo.find("wheel") != std::string::npos || lo.find("mirror") != std::string::npos ||
            lo.find("crew") != std::string::npos || lo.find("damage:") != std::string::npos)
          return;
      }
      auto& m = static_cast<Mesh&>(o);
      const AttrPtr p = m.geometry ? m.geometry->getAttribute("position") : nullptr;
      if (!p) return;
      const AttrPtr idx = m.geometry->index;
      Matrix4 rel;
      rel.multiplyMatrices(inv, m.matrixWorld);
      const size_t n = idx ? idx->count() : p->count();
      for (size_t k = 0; k + 2 < n; k += 3) {
        for (size_t j = 0; j < 3; j++) {
          const size_t vi = idx ? static_cast<size_t>(idx->getX(k + j)) : k + j;
          const Vector3 v = Vector3(p->getX(vi), p->getY(vi), p->getZ(vi)).applyMatrix4(rel);
          tris.push_back(static_cast<float>(v.x));
          tris.push_back(static_cast<float>(v.y));
          tris.push_back(static_cast<float>(v.z));
        }
      }
    });
  }
  double at(double side, double y, double z) const {
    double best = 0;
    for (size_t t = 0; t + 8 < tris.size(); t += 9) {
      if ((tris[t] + tris[t + 3] + tris[t + 6]) * side <= 0) continue;
      const double ay = tris[t + 1], az = tris[t + 2], by = tris[t + 4], bz = tris[t + 5], cy = tris[t + 7], cz = tris[t + 8];
      const double den = (by - ay) * (cz - az) - (cy - ay) * (bz - az);
      if (std::abs(den) < 1e-10) continue;
      const double u = ((y - ay) * (cz - az) - (cy - ay) * (z - az)) / den;
      const double v = ((by - ay) * (z - az) - (y - ay) * (bz - az)) / den;
      if (u < -1e-4 || v < -1e-4 || u + v > 1.0001) continue;
      best = std::max(best, std::abs(tris[t] + u * (tris[t + 3] - tris[t]) + v * (tris[t + 6] - tris[t])));
    }
    return best;
  }
};

void testArchFlaresLieOnTheWings() {
  std::printf("\n2b. The arch flares lie on the wings, the badges come off when unticked\n");
  auto car = loadPassat();
  ExpVehicleRig* rig = car->exterior.expRig();
  TuningKitRig kit;
  TuningSpec spec;
  spec.widebody = true;
  applyKit(kit, *car, spec);
  car->root->add(kit.root);
  const Skin skin(*car);
  // the four flares: the kit's meshes of 27 x 6 points; of each, the upper edge (every sixth point) – it must lie
  // on the wing or in it all the way round, not stand off it (seen from above: a gap between flare and wing)
  car->root->updateMatrixWorld(true);
  const Matrix4 inv = car->root->matrixWorld.clone().invert();
  int flares = 0, edge = 0, off = 0, unmeasured = 0;
  double worst = 0;
  kit.root->traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    auto& m = static_cast<Mesh&>(o);
    const AttrPtr p = m.geometry ? m.geometry->getAttribute("position") : nullptr;
    if (!p || p->count() != 27 * 6) return;
    flares++;
    Matrix4 rel;
    rel.multiplyMatrices(inv, m.matrixWorld);
    for (size_t i = 0; i < p->count(); i += 6) {
      const Vector3 v = Vector3(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(rel);
      const double body = skin.at(v.x, v.y, v.z);
      edge++;
      if (body < 0.3) {
        unmeasured++;   // (below a bumper's end there is no skin to lie on)
        continue;
      }
      const double gap = std::abs(v.x) - body;
      worst = std::max(worst, gap);
      if (gap > 0.004) off++;
    }
  });
  CHECK(flares == 4 && edge == 4 * 27 && off == 0 && unmeasured <= 4 * 6,
        "the upper edge of all %d arch flares lies on the wing or in it at %d of %d places (furthest off: %.1f mm; %d places with no skin behind)", flares,
        edge - off - unmeasured, edge - unmeasured, worst * 1000, unmeasured);

  // "front emblem" / "rear emblem" unticked: no badge at that end at all
  const std::shared_ptr<Group> front = rig->node("Grille_VW_Emblem_Pivot"), rear = rig->node("Trunk_VW_Emblem_Pivot");
  TuningSpec noFront;
  noFront.emblem.applyFront = false;
  applyKit(kit, *car, noFront);
  const size_t f1 = boxOf(*front, *rig->holder).meshes, r1 = boxOf(*rear, *rig->holder).meshes;
  TuningSpec noRear;
  noRear.emblem.applyRear = false;
  applyKit(kit, *car, noRear);
  const size_t f2 = boxOf(*front, *rig->holder).meshes, r2 = boxOf(*rear, *rig->holder).meshes;
  TuningSpec none;
  none.emblem.selectPreset("brand_audi");
  none.emblem.applyFront = none.emblem.applyRear = false;
  applyKit(kit, *car, none);
  const size_t f3 = boxOf(*front, *rig->holder).meshes, r3 = boxOf(*rear, *rig->holder).meshes;
  const size_t mounted = kit.emblemRig().mountedCount();
  applyKit(kit, *car, TuningSpec{});
  const size_t f4 = boxOf(*front, *rig->holder).meshes, r4 = boxOf(*rear, *rig->holder).meshes;
  CHECK(f1 == 0 && r1 > 0 && f2 > 0 && r2 == 0 && f3 == 0 && r3 == 0 && mounted == 0 && f4 > 0 && r4 > 0,
        "unticked, an end carries no badge (front off: %zu/%zu shown front/rear; rear off: %zu/%zu; both off with another make chosen: %zu/%zu, %zu put on); "
        "ticked again they are back (%zu/%zu)",
        f1, r1, f2, r2, f3, r3, mounted, f4, r4);
}

void testTunedPartsCrush() {
  std::printf("\n3. What was tuned is crushed with the body\n");
  auto car = loadPassat();
  TuningKitRig kit;
  TuningSpec spec;
  spec.widebody = true;
  spec.diffuser = true;
  spec.exhaust = "quad_w8";
  spec.spoiler = "gt_wing";
  spec.emblem.selectPreset("brand_audi");
  applyKit(kit, *car, spec);
  car->root->add(kit.root);

  // the kit's meshes with their points in the car's frame, before and after
  struct Part {
    Mesh* mesh;
    std::string name;
    std::vector<Vector3> pts;
  };
  const auto snapshot = [&]() {
    std::vector<Part> out;
    car->root->updateMatrixWorld(true);
    const Matrix4 inv = car->root->matrixWorld.clone().invert();
    car->root->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      std::string path;
      for (const Object3D* c = &o; c; c = c->parent) path = c->name + "/" + path;
      if (path.find("tuning:") == std::string::npos || path.find("sportWheel") != std::string::npos || path.find("steering") != std::string::npos) return;
      auto& m = static_cast<Mesh&>(o);
      const AttrPtr p = m.geometry ? m.geometry->getAttribute("position") : nullptr;
      if (!p) return;
      Part part{&m, path, {}};
      Matrix4 rel;
      rel.multiplyMatrices(inv, m.matrixWorld);
      for (size_t i = 0; i < p->count(); i++) part.pts.push_back(Vector3(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(rel));
      out.push_back(std::move(part));
    });
    return out;
  };

  VehicleHealth h;
  VehicleDamageRig dmg;
  dmg.attachTo(car.get(), 4.70, 1.75, 1.46);
  const auto hit = [&](const LocalImpact& imp) {
    h.applyImpact(imp, 4.70, 1.75, 1.46);
    dmg.onImpact(imp, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0xf4f4f0);
    double now = 0;
    for (int i = 0; i < 300; i++) {
      now += 0.005;
      dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
    }
  };
  // (a first light touch makes the rig take its copies of the geometry; from then on a mesh's points are comparable)
  hit(LocalImpact{.lx = 0, .ly = 0.5, .lz = -2.3, .nx = 0, .ny = 0, .nz = 1, .speed = 2.4, .impulse = 1520 * 2.4, .geometry = ImpactGeometry::FlatWall});
  dmg.repair();
  hit(LocalImpact{.lx = 0, .ly = 0.5, .lz = -2.3, .nx = 0, .ny = 0, .nz = 1, .speed = 2.4, .impulse = 1520 * 2.4, .geometry = ImpactGeometry::FlatWall});
  const std::vector<Part> before = snapshot();
  CHECK(before.size() >= 8, "the kit hung %zu meshes on the car", before.size());

  const auto movedIn = [&](const std::vector<Part>& was, bool frontEnd, size_t& still, size_t& total, std::string& worst) {
    const std::vector<Part> now = snapshot();
    still = total = 0;
    for (const Part& a : was) {
      const auto it = std::find_if(now.begin(), now.end(), [&](const Part& b) { return b.mesh == a.mesh; });
      if (it == now.end() || it->pts.size() != a.pts.size()) continue;
      size_t inZone = 0;
      double most = 0;
      for (size_t i = 0; i < a.pts.size(); i++) {
        if (frontEnd ? a.pts[i].z > -1.75 : a.pts[i].z < 1.75) continue;
        inZone++;
        most = std::max(most, a.pts[i].distanceTo(it->pts[i]));
      }
      if (inZone < 4) continue;
      total++;
      if (most < 0.04) {
        still++;
        worst = a.name;
      }
    }
  };
  size_t still = 0, total = 0;
  std::string worst;
  hit(LocalImpact{.lx = 0, .ly = 0.5, .lz = -2.3, .nx = 0, .ny = 0, .nz = 1, .speed = 20.0, .impulse = 1520 * 20.0, .geometry = ImpactGeometry::FlatWall});
  movedIn(before, true, still, total, worst);
  CHECK(total >= 3 && still == 0, "72 km/h into a wall: all %zu tuned meshes at the nose are crushed with it (%zu left standing%s%s)", total, still,
        still ? ": " : "", worst.c_str());

  dmg.repair();
  const std::vector<Part> again = snapshot();
  hit(LocalImpact{.lx = 0, .ly = 0.5, .lz = 2.3, .nx = 0, .ny = 0, .nz = -1, .speed = 20.0, .impulse = 1520 * 20.0, .geometry = ImpactGeometry::RearEnd});
  movedIn(again, false, still, total, worst);
  CHECK(total >= 6 && still == 0, "72 km/h from behind: all %zu tuned meshes at the tail (diffuser, exhaust, wing) are crushed with it (%zu left standing%s%s)",
        total, still, still ? ": " : "", worst.c_str());

  // a repair puts the tuned parts back as they were built
  dmg.repair();
  const std::vector<Part> mended = snapshot();
  double off = 0;
  for (const Part& a : again) {
    const auto it = std::find_if(mended.begin(), mended.end(), [&](const Part& b) { return b.mesh == a.mesh; });
    if (it == mended.end() || it->pts.size() != a.pts.size()) continue;
    for (size_t i = 0; i < a.pts.size(); i++) off = std::max(off, a.pts[i].distanceTo(it->pts[i]));
  }
  CHECK(off < 1e-6, "a repair puts every tuned part back (%.1e m off)", off);
}

/** Extract a named mesh's root-local vertices and normals. */
struct MeshSnapshot {
  std::shared_ptr<Mesh> mesh;
  std::vector<Vector3> pts;
  std::vector<Vector3> norms;
  std::vector<float> uv;
};
MeshSnapshot findNamedMesh(const std::shared_ptr<Group>& root, const std::string& name) {
  MeshSnapshot out;
  if (!root) return out;
  root->updateMatrixWorld(true);
  const Matrix4 inv = root->matrixWorld.clone().invert();
  root->traverse([&](Object3D& o) {
    if (out.mesh || o.type != ObjectType::Mesh) return;
    if (o.name != name) return;
    auto m = std::dynamic_pointer_cast<Mesh>(o.shared_from_this());
    if (!m || !m->geometry) return;
    out.mesh = m;
    const AttrPtr p = m->geometry->getAttribute("position");
    const AttrPtr n = m->geometry->getAttribute("normal");
    const AttrPtr uv = m->geometry->getAttribute("uv");
    if (!p) return;
    Matrix4 rel;
    rel.multiplyMatrices(inv, m->matrixWorld);
    out.pts.reserve(p->count());
    for (size_t i = 0; i < p->count(); ++i) {
      Vector3 v(p->getX(i), p->getY(i), p->getZ(i));
      v.applyMatrix4(rel);
      out.pts.push_back(v);
    }
    if (n && n->count() == p->count()) {
      out.norms.reserve(n->count());
      // For identity/rigid transform of the mesh root, local normals apply directly.
      Matrix3 nm = Matrix3().getNormalMatrix(rel);
      for (size_t i = 0; i < n->count(); ++i) {
        Vector3 v(n->getX(i), n->getY(i), n->getZ(i));
        v.applyMatrix3(nm).normalize();
        out.norms.push_back(v);
      }
    }
    if (uv && uv->count() == p->count()) {
      out.uv.reserve(uv->count() * 2);
      for (size_t i = 0; i < uv->count(); ++i) {
        out.uv.push_back(static_cast<float>(uv->getX(i)));
        out.uv.push_back(static_cast<float>(uv->getY(i)));
      }
    }
  });
  return out;
}

void testWidebodyFlareDeformation() {
  std::printf("\n4. Widebody flares deform coherently with the fenders & wheels widen\n");
  auto car = loadPassat();
  ExpVehicleRig* rig = car->exterior.expRig();
  TuningKitRig kit;
  TuningSpec spec;
  spec.widebody = true;
  spec.lowProfile = false;  // stock wheels must also widen for a widebody kit
  applyKit(kit, *car, spec);
  car->root->add(kit.root);

  // Widebody flare naming & revision tag
  const auto fl = findNamedMesh(kit.root, "tuning:widebody_flare_FL");
  const auto fr = findNamedMesh(kit.root, "tuning:widebody_flare_FR");
  const auto rl = findNamedMesh(kit.root, "tuning:widebody_flare_RL");
  const auto rr = findNamedMesh(kit.root, "tuning:widebody_flare_RR");
  CHECK(static_cast<bool>(fl.mesh) && static_cast<bool>(fr.mesh) && static_cast<bool>(rl.mesh) && static_cast<bool>(rr.mesh),
        "all 4 widebody flares carry deterministic names (FL=%zu, FR=%zu, RL=%zu, RR=%zu verts)",
        fl.pts.size(), fr.pts.size(), rl.pts.size(), rr.pts.size());
  CHECK(kit.rebuildRev() > 0 && kit.root->name.rfind("tuning:kit:", 0) == 0,
        "kit root carries revision tag '%s' (rev=%llu)", kit.root->name.c_str(), static_cast<unsigned long long>(kit.rebuildRev()));
  const uint64_t rev0 = kit.rebuildRev();

  // Stock wheels widened on GLB pivots when widebody is active even without lowProfile
  const auto pFL = rig->node("Wheel_SteerPivot_FL");
  const auto pFR = rig->node("Wheel_SteerPivot_FR");
  const double restFL = -0.7575, restFR = 0.7575;
  CHECK(pFL && pFR && std::abs(pFL->position.x - (restFL - 0.044)) < 1e-3 &&
            std::abs(pFR->position.x - (restFR + 0.044)) < 1e-3,
        "widebody widens stock wheels even without lowProfile (FL x=%.4f, FR x=%.4f)",
        pFL ? pFL->position.x : 0.0, pFR ? pFR->position.x : 0.0);

  // Impact 72 km/h on left 40% offset barrier: front-left flare must crumple hard at heel AND arch apex.
  VehicleHealth h;
  VehicleDamageRig dmg;
  dmg.attachTo(car.get(), 4.70, 1.75, 1.46);
  const auto stepHit = [&](const LocalImpact& imp, int steps = 300) {
    h.applyImpact(imp, 4.70, 1.75, 1.46);
    dmg.onImpact(imp, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0xf4f4f0);
    double now = 0.0;
    for (int i = 0; i < steps; i++) {
      now += 0.005;
      dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
    }
  };
  // Light first touch initialises mesh copies + conformal windscreen without significant crush
  stepHit(LocalImpact{.lx = -0.80, .ly = 0.50, .lz = -2.30, .nx = 0.0, .ny = 0.0, .nz = 1.0, .speed = 2.4, .impulse = 1520 * 2.4, .geometry = ImpactGeometry::FlatWall}, 60);
  dmg.repair();
  const auto flBefore = findNamedMesh(kit.root, "tuning:widebody_flare_FL");
  const auto rrBefore = findNamedMesh(kit.root, "tuning:widebody_flare_RR");
  const double wheelZ = -1.3515;
  double apexDisp = 0.0, heelDisp = 0.0, maxDisp = 0.0;
  // (heel = front foot z < wheelZ - 0.35; apex = around z ~ wheelZ, y near arch top)
  LocalImpact offsetHit{.lx = -0.62, .ly = 0.55, .lz = -2.30, .nx = 0.0, .ny = 0.0, .nz = 1.0, .speed = 20.0,
                        .impulse = 1520 * 20.0, .geometry = ImpactGeometry::OffsetBarrier, .contactWidth = 0.75};
  stepHit(offsetHit, 300);
  const auto flAfter = findNamedMesh(kit.root, "tuning:widebody_flare_FL");
  const auto rrAfter = findNamedMesh(kit.root, "tuning:widebody_flare_RR");
  double rrMoved = 0.0;
  if (flBefore.pts.size() == flAfter.pts.size()) {
    for (size_t i = 0; i < flBefore.pts.size(); ++i) {
      const Vector3& r = flBefore.pts[i];
      const double d = r.distanceTo(flAfter.pts[i]);
      maxDisp = std::max(maxDisp, d);
      if (std::abs(r.z - wheelZ) < 0.28) apexDisp = std::max(apexDisp, d);
      if (r.z < wheelZ - 0.35) heelDisp = std::max(heelDisp, d);
    }
  }
  if (rrBefore.pts.size() == rrAfter.pts.size()) {
    for (size_t i = 0; i < rrBefore.pts.size(); ++i) rrMoved = std::max(rrMoved, rrBefore.pts[i].distanceTo(rrAfter.pts[i]));
  }
  CHECK(maxDisp > 0.05 && apexDisp > 0.04 && heelDisp > 0.04,
        "left offset crash crushes front-left flare coherently (max=%.3f m, arch apex=%.3f m, heel=%.3f m)",
        maxDisp, apexDisp, heelDisp);
  CHECK(rrMoved < 0.02, "opposite-side (RL/RR) rear flare stays intact on this hit (moved %.4f m)", rrMoved);

  // Rebuild kit (rev increments, old weak_ptrs expire) -> VehicleDamageRig must re-capture and crush the new flare!
  applyKit(kit, *car, spec);
  car->root->add(kit.root);
  CHECK(kit.rebuildRev() > rev0 && pFL && std::abs(pFL->position.x - (restFL - 0.044)) < 1e-3,
        "rebuild() increments revision (%llu -> %llu) without accumulating wheel pivot shift (FL x=%.4f)",
        static_cast<unsigned long long>(rev0), static_cast<unsigned long long>(kit.rebuildRev()), pFL ? pFL->position.x : 0.0);
  dmg.repair();
  const auto flFresh = findNamedMesh(kit.root, "tuning:widebody_flare_FL");
  stepHit(LocalImpact{.lx = -0.60, .ly = 0.55, .lz = -2.30, .nx = 0.0, .ny = 0.0, .nz = 1.0, .speed = 20.0, .impulse = 1520 * 20.0,
                      .geometry = ImpactGeometry::OffsetBarrier, .contactWidth = 0.75}, 300);
  const auto flFreshAfter = findNamedMesh(kit.root, "tuning:widebody_flare_FL");
  double rebuiltDisp = 0.0;
  if (flFresh.pts.size() == flFreshAfter.pts.size()) {
    for (size_t i = 0; i < flFresh.pts.size(); ++i) rebuiltDisp = std::max(rebuiltDisp, flFresh.pts[i].distanceTo(flFreshAfter.pts[i]));
  }
  CHECK(rebuiltDisp > 0.05, "after kit rebuild & repair, new left flare meshes are re-captured and crushed (max=%.3f m)", rebuiltDisp);

  // Removing the kit restores stock wheel pivots & track
  kit.apply(nullptr, TuningSpec{});
  CHECK(pFL && std::abs(pFL->position.x - restFL) < 1e-4 && pFR && std::abs(pFR->position.x - restFR) < 1e-4,
        "removing the kit restores stock wheel pivot X (FL=%.4f, FR=%.4f)",
        pFL ? pFL->position.x : 0.0, pFR ? pFR->position.x : 0.0);

  // Procedural vehicle: widebody also widens stock wheels without lowProfile
  {
    PlayerCar procCar;
    TuningKitRig procKit;
    procKit.apply(&procCar, spec);
    const double baseX = procCar.exterior.dims.track * 0.5;
    CHECK(procCar.exterior.wheels.size() >= 4 && std::abs(procCar.exterior.wheels[0]->position.x - (-baseX - 0.044)) < 1e-4 &&
              std::abs(procCar.exterior.wheels[1]->position.x - (baseX + 0.044)) < 1e-4,
          "procedural widebody pushes stock wheels outward by 44 mm (FL=%.4f, FR=%.4f)",
          procCar.exterior.wheels[0]->position.x, procCar.exterior.wheels[1]->position.x);
    procKit.apply(nullptr, TuningSpec{});
    CHECK(std::abs(procCar.exterior.wheels[0]->position.x - (-baseX)) < 1e-4,
          "procedural kit removal restores stock wheel track (FL=%.4f)", procCar.exterior.wheels[0]->position.x);
  }
}

/** Analytical VW Passat B5 GP roof surface (body_surface.py) for verifying conformal windscreen fit. */
double passatFritsch(const std::vector<double>& xs, const std::vector<double>& ys, double x) {
  const size_t n = xs.size();
  if (x <= xs.front()) return ys.front();
  if (x >= xs.back()) return ys.back();
  size_t i = 0;
  for (size_t k = 0; k + 1 < n; ++k) {
    if (xs[k] <= x && x <= xs[k + 1]) {
      i = k;
      break;
    }
  }
  const double h = std::max(1e-9, xs[i + 1] - xs[i]);
  const double t = (x - xs[i]) / h;
  auto slope = [&](size_t idx) {
    if (idx == 0) return (ys[1] - ys[0]) / std::max(1e-9, xs[1] - xs[0]);
    if (idx == n - 1) return (ys[n - 1] - ys[n - 2]) / std::max(1e-9, xs[n - 1] - xs[n - 2]);
    const double d0 = (ys[idx] - ys[idx - 1]) / std::max(1e-9, xs[idx] - xs[idx - 1]);
    const double d1 = (ys[idx + 1] - ys[idx]) / std::max(1e-9, xs[idx + 1] - xs[idx]);
    if (d0 * d1 <= 0) return 0.0;
    return 2.0 * d0 * d1 / (d0 + d1);
  };
  const double m0 = slope(i) * h, m1 = slope(i + 1) * h;
  const double t2 = t * t, t3 = t2 * t;
  return (2 * t3 - 3 * t2 + 1) * ys[i] + (t3 - 2 * t2 + t) * m0 + (-2 * t3 + 3 * t2) * ys[i + 1] + (t3 - t2) * m1;
}
double passatEvalRoofZ(double x, double yf) {
  static const std::vector<double> YG = {-1.620, -1.420, -1.200, -0.950, -0.700, -0.320, 0.050, 0.420, 0.865};
  static const std::vector<double> ZC = {0.968, 1.106, 1.248, 1.364, 1.430, 1.454, 1.426, 1.242, 0.926};
  static const std::vector<double> ZR = {0.946, 1.080, 1.220, 1.338, 1.406, 1.432, 1.402, 1.216, 0.900};
  static const std::vector<double> XR = {0.772, 0.728, 0.674, 0.618, 0.594, 0.584, 0.594, 0.664, 0.778};
  const double xr = passatFritsch(YG, XR, yf);
  const double zr = passatFritsch(YG, ZR, yf);
  const double zc = passatFritsch(YG, ZC, yf);
  const double u = std::min(std::abs(x) / std::max(0.05, xr), 1.15);
  return zc - (zc - zr) * (u * u);
}

void testWindscreenShatter3D() {
  std::printf("\n5. Conformal 3D laminated windscreen shatter alignment & deformation\n");
  // --- A. Real Passat B5 GP GLB ---
  {
    auto car = loadPassat();
    VehicleHealth h;
    VehicleDamageRig dmg;
    dmg.attachTo(car.get(), 4.70, 1.75, 1.46);
    const LocalImpact light{.lx = 0.0, .ly = 0.5, .lz = -2.3, .nx = 0, .ny = 0, .nz = 1, .speed = 2.4, .impulse = 1520 * 2.4,
                            .geometry = ImpactGeometry::FlatWall};
    h.applyImpact(light, 4.70, 1.75, 1.46);
    dmg.onImpact(light, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0xf4f4f0);
    for (int i = 0; i < 30; i++) dmg.step(h, Vector3(), Quaternion(), 0.005, i * 0.005, [](double, double) { return 0.0; });
    dmg.repair();
    const auto ws = findNamedMesh(car->root, "damage:windscreenCrack");
    CHECK(static_cast<bool>(ws.mesh) && ws.pts.size() > 20, "Passat GLB has conformal 3D windscreen mesh (%zu vertices)", ws.pts.size());
    if (ws.mesh && ws.pts.size() > 20) {
      // Check flat fallback is replaced: z span must be a real raked 3D surface, with top strictly behind bottom (+Z).
      double minZ = 1e9, maxZ = -1e9, minY = 1e9, maxY = -1e9, maxX = 0.0;
      for (const Vector3& p : ws.pts) {
        minZ = std::min(minZ, p.z);
        maxZ = std::max(maxZ, p.z);
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
        maxX = std::max(maxX, std::abs(p.x));
      }
      double topZ = 0, botZ = 0, topN = 0, botN = 0;
      for (const Vector3& p : ws.pts) {
        if (p.y > maxY - 0.15 * std::max(0.1, maxY - minY)) {
          topZ += p.z;
          topN += 1;
        } else if (p.y < minY + 0.15 * std::max(0.1, maxY - minY)) {
          botZ += p.z;
          botN += 1;
        }
      }
      topZ /= std::max(1.0, topN);
      botZ /= std::max(1.0, botN);
      CHECK(maxZ - minZ > 0.45 && topZ > botZ + 0.45,
            "Passat windscreen is raked 3D (z span %.3f m, topRowZ %.3f > botRowZ %.3f)", maxZ - minZ, topZ, botZ);
      CHECK(maxX > 0.45 && maxX < 0.85, "Passat windscreen width fits the A-pillar aperture (halfW %.3f m)", maxX);
      // Normals point outward/up-forward
      double meanNy = 0, meanNz = 0;
      for (const Vector3& n : ws.norms) { meanNy += n.y; meanNz += n.z; }
      const double invN = 1.0 / std::max<size_t>(1, ws.norms.size());
      meanNy *= invN;
      meanNz *= invN;
      CHECK(meanNy > 0.25 && meanNz < -0.20, "Passat windscreen normals point up-forward (mean n=(%.2f, %.2f))", meanNy, meanNz);
      // Fit accuracy against the analytic Passat roof surface
      const double yoff = 0.0131508;
      double maxErr = 0.0, rms = 0.0;
      for (const Vector3& p : ws.pts) {
        const double e = p.y - (passatEvalRoofZ(p.x, -p.z) + yoff);
        maxErr = std::max(maxErr, std::abs(e));
        rms += e * e;
      }
      rms = std::sqrt(rms / ws.pts.size());
      CHECK(maxErr < 0.015, "conformal Passat windscreen lies within %.1f mm of the sculpted glass surface (rms %.1f mm)",
            maxErr * 1000.0, rms * 1000.0);

      // Frontal 72 km/h crash: shattered windscreen visibly buckles in 3D with cowl/A-pillars
      LocalImpact crash{.lx = 0.0, .ly = 0.52, .lz = -2.30, .nx = 0.0, .ny = 0.0, .nz = 1.0, .speed = 20.0,
                        .impulse = 1520.0 * 20.0, .geometry = ImpactGeometry::FlatWall};
      h.applyImpact(crash, 4.70, 1.75, 1.46);
      dmg.onImpact(crash, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -20.0), 0xf4f4f0);
      double now = 0.0;
      for (int i = 0; i < 300; i++) {
        now += 0.005;
        dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
      }
      const auto wsAfter = findNamedMesh(car->root, "damage:windscreenCrack");
      double maxMove = 0.0;
      if (wsAfter.pts.size() == ws.pts.size()) {
        for (size_t i = 0; i < ws.pts.size(); ++i) maxMove = std::max(maxMove, ws.pts[i].distanceTo(wsAfter.pts[i]));
      }
      CHECK(maxMove > 0.02 && wsAfter.mesh && wsAfter.mesh->visible && wsAfter.mesh->material && wsAfter.mesh->material->opacity > 0.2,
            "72 km/h frontal crash buckles conformal windscreen in 3D (max %.3f m) & shows fracture overlay (opacity %.2f)",
            maxMove, wsAfter.mesh && wsAfter.mesh->material ? wsAfter.mesh->material->opacity : 0.0);
      dmg.repair();
      const auto wsRepaired = findNamedMesh(car->root, "damage:windscreenCrack");
      double repairErr = 0.0;
      if (wsRepaired.pts.size() == ws.pts.size()) {
        for (size_t i = 0; i < ws.pts.size(); ++i) repairErr = std::max(repairErr, ws.pts[i].distanceTo(wsRepaired.pts[i]));
      }
      CHECK(repairErr < 1e-5, "repair restores conformal windscreen rest geometry (%.1e m off)", repairErr);
    }
  }

  // --- B. Procedural PlayerCar (CarShell glass) ---
  {
    PlayerCar car;
    VehicleHealth h;
    VehicleDamageRig dmg;
    dmg.attachTo(&car, 4.68, 1.76, 1.46);
    const LocalImpact light{.lx = 0.0, .ly = 0.5, .lz = -2.3, .nx = 0, .ny = 0, .nz = 1, .speed = 2.4, .impulse = 1520 * 2.4,
                            .geometry = ImpactGeometry::FlatWall};
    h.applyImpact(light, 4.68, 1.76, 1.46);
    dmg.onImpact(light, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0xf4f4f0);
    for (int i = 0; i < 30; i++) dmg.step(h, Vector3(), Quaternion(), 0.005, i * 0.005, [](double, double) { return 0.0; });
    dmg.repair();
    const auto ws = findNamedMesh(car.root, "damage:windscreenCrack");
    const CarShell& sh = car.exterior.shell;
    CHECK(static_cast<bool>(ws.mesh) && ws.pts.size() > 40, "procedural car has conformal 3D windscreen mesh (%zu vertices)", ws.pts.size());
    if (ws.mesh && ws.pts.size() > 20) {
      double topZ = 0, botZ = 0, topN = 0, botN = 0, minY = 1e9, maxY = -1e9;
      for (const Vector3& p : ws.pts) {
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
      }
      const double ySpan = std::max(0.1, maxY - minY);
      for (const Vector3& p : ws.pts) {
        if (p.y > maxY - 0.15 * ySpan) { topZ += p.z; topN += 1; }
        else if (p.y < minY + 0.15 * ySpan) { botZ += p.z; botN += 1; }
      }
      topZ /= std::max(1.0, topN);
      botZ /= std::max(1.0, botN);
      CHECK(topZ > botZ + 0.45 && botZ < sh.zCowl + 0.10 && topZ > sh.zRoofFront - 0.15,
            "procedural windscreen spans cowl (z=%.2f) to roof front (z=%.2f): topRowZ %.3f > botRowZ %.3f",
            sh.zCowl, sh.zRoofFront, topZ, botZ);
      double meanNy = 0, meanNz = 0;
      for (const Vector3& n : ws.norms) { meanNy += n.y; meanNz += n.z; }
      meanNy /= std::max<size_t>(1, ws.norms.size());
      meanNz /= std::max<size_t>(1, ws.norms.size());
      CHECK(meanNy > 0.25 && meanNz < -0.10, "procedural windscreen normals point up-forward (mean n=(%.2f, %.2f))", meanNy, meanNz);
    }
  }
}

}  // namespace

int main() {
  std::printf("=== The car before any tuning, and tuned parts in a crash ===\n");
  if (!std::filesystem::exists(std::string(ASSETS_DIR) + "/passat3bg_lod0.glb")) {
    std::printf("SKIP: no car models at %s\n", ASSETS_DIR);
    return 0;
  }
  // (the part models lie in the repository: web/game_assets – wherever the test is run from)
  const std::string parts = (std::filesystem::path(__FILE__).parent_path().parent_path() / "web" / "game_assets").string();
  if (!std::filesystem::exists(parts + "/steering_wheels/passat3bg.glb")) {
    std::printf("SKIP: no part models at %s\n", parts.c_str());
    return 0;
  }
  setenv("FS_EXPERIMENTAL_ASSETS", parts.c_str(), 1);
  plat::native::manualClock(true);
  expvehicle::setEnabled(true);
  VehicleStream::setLodBias(0);
  VehicleStream::get().setLocalDir(ASSETS_DIR);

  testGrilleRoundel();
  testSteeringWheel();
  testArchFlaresLieOnTheWings();
  testTunedPartsCrush();
  testWidebodyFlareDeformation();
  testWindscreenShatter3D();
  std::printf("\nSummary: %d passed, %d failed\n", gPass, gFail);
  return gFail == 0 ? 0 : 1;
}
