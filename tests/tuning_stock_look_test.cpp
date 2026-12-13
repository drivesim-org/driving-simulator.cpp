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
#include "sim/vehicle/health.h"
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
  testTunedPartsCrush();
  std::printf("\nSummary: %d passed, %d failed\n", gPass, gFail);
  return gFail == 0 ? 0 : 1;
}
