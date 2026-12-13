// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.x: pictures of the player's car after a crash test, without a browser (headless EGL, as tuning_shot): boots
 * the game with the given query, turns the car to a heading with free ground, runs the crash test and looks at the
 * wreck from several sides.  Writes OUT-front.png, OUT-side.png, OUT-rear.png, OUT-top.png and OUT-low.png, and
 * says which meshes of the car the damage moved and which it left as they were.
 *
 *   tools/t.sh crash_shot OUT QUERY [OBSTACLE] [KMH] [WxH]      (FS_SHOT_TUNING='sp=gt_wing;wb=1': with that tuning on)
 *     e.g. crash_shot /tmp/wall '?start=free&vehicle=car' concreteWall 70
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "game/game.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/damage.h"
#include "render/expvehicle.h"

using namespace fs;

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "crash_shot OUT QUERY [OBSTACLE] [KMH] [WxH]\n");
    return 2;
  }
  const std::string out = argv[1], query = argv[2];
  const std::string obstacle = argc > 3 ? argv[3] : "concreteWall";
  const double kmh = argc > 4 ? std::atof(argv[4]) : 70;
  int W = 1280, H = 800;
  if (argc > 5) std::sscanf(argv[5], "%dx%d", &W, &H);

  std::setvbuf(stdout, nullptr, _IONBF, 0);
  plat::native::mount(plat::locationBase() + "map/", "/home/user/driving-simulator/public/map/");
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("crash_shot", W, H)) {
    std::fprintf(stderr, "no OpenGL ES here\n");
    return 1;
  }
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams(query)));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  std::printf("state %s\n", game.state.c_str());
  if (game.state != "drive" || !game.vehicle) return 1;
  // (the Blender GLB models, as on High and above – FS_SHOT_EXP=0: the car built in code)
  const char* expEnv = std::getenv("FS_SHOT_EXP");
  game.settings.experimentalModels = !(expEnv && std::string(expEnv) == "0");
  game.settings.experimentalModelsSet = true;
  if (const char* q = std::getenv("FS_SHOT_QUALITY")) game.settings.quality = q;
  game.applySettings();
  for (int i = 0; i < 60 * 6; i++) picture();
  // (the free drive holds the car until the driver has given gas once)
  game.input->press("KeyW", true);
  for (int i = 0; i < 45; i++) picture();
  game.input->press("KeyW", false);
  game.input->press("KeyS", true);
  for (int i = 0; i < 240 && std::abs(game.vehicle->speed) > 0.05; i++) picture();
  game.input->press("KeyS", false);

  // (FS_SHOT_TUNING: a tuning put on first – the Settings' compact string, e.g. 'sp=gt_wing;wb=1;dif=1')
  if (const char* tune = std::getenv("FS_SHOT_TUNING"); tune && *tune) {
    game.settings.tuning = tune;
    game.applyPlayerTuning();
    for (int i = 0; i < 60 * 3; i++) picture();
  }

  CrashTestConfig cfg;
  cfg.obstacle = obstacle;
  cfg.vehicleSpeedKmh = kmh;
  cfg.obstacleSpeedKmh = kmh;
  const CrashTestPlan plan = crashTestPlan(cfg);
  {
    std::array<double, 3> at{};
    game.vehicle->getModelPosition(at.data());
    const double yaw0 = game.vehicle->yaw;
    bool found = false;
    for (int k = 0; k < 16 && !found; k++) {
      game.vehicle->teleport(at[0], at[1] + 0.05, at[2], yaw0 + k * (2 * M_PI / 16));
      game.vehicle->resetDrivetrain(true);
      for (int i = 0; i < 20; i++) picture();
      found = game.crashTestBlockedAt(plan) < 0;
    }
    std::printf("free ground: %s\n", found ? "found" : "none (something of the town will be hit first)");
  }

  PlayerCar* pc = game.playerCar();
  if (!pc) {
    std::fprintf(stderr, "no player car\n");
    return 1;
  }
  std::printf("GLB model: %s\n", pc->exterior.expRig() && pc->exterior.expRig()->active() ? pc->exterior.expRig()->assetId().c_str() : "(none: the car built in code)");

  // every mesh of the car as it is before the hit
  struct Before {
    std::string path;
    std::string material;
    size_t verts = 0;
    std::vector<float> pos;
    bool visible = true;
  };
  std::map<const Mesh*, Before> before;
  const auto pathOf = [&](const Object3D& o) {
    std::string p;
    for (const Object3D* c = &o; c && c != pc->root.get(); c = c->parent) p = (c->name.empty() ? "?" : c->name) + (p.empty() ? "" : "/" + p);
    return p;
  };
  const auto shown = [&](const Object3D& o) {
    for (const Object3D* c = &o; c; c = c->parent)
      if (!c->visible) return false;
    return true;
  };
  const auto snapshot = [&](std::map<const Mesh*, Before>& into) {
    pc->root->updateMatrixWorld(true);
    const Matrix4 inv = pc->root->matrixWorld.clone().invert();
    pc->root->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      auto& m = static_cast<Mesh&>(o);
      if (!m.geometry) return;
      const AttrPtr p = m.geometry->getAttribute("position");
      if (!p) return;
      Before b;
      b.path = pathOf(o);
      b.material = m.material ? m.material->name : (m.materials.empty() ? "" : m.materials[0]->name + "+");
      b.verts = p->count();
      b.visible = shown(o);
      Matrix4 rel;
      rel.multiplyMatrices(inv, m.matrixWorld);
      Vector3 v;
      b.pos.reserve(b.verts * 3);
      for (size_t i = 0; i < b.verts; i++) {
        v.set(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(rel);
        b.pos.push_back(static_cast<float>(v.x));
        b.pos.push_back(static_cast<float>(v.y));
        b.pos.push_back(static_cast<float>(v.z));
      }
      into[&m] = std::move(b);
    });
  };
  snapshot(before);

  game.startCrashTest(cfg);
  for (int i = 0; i < 1200 && !game.crashTest->impacted && !(i > 60 && std::abs(game.vehicle->speed) < 0.3); i++) picture();
  for (int i = 0; i < 240; i++) picture();
  std::printf("impacted %d, crush %.0f cm, deformed meshes %zu\n", game.crashTest->impacted ? 1 : 0, game.vehicleHealth.maxCrushCm,
              game.damageRig ? game.damageRig->deformedMeshCount() : 0);

  // which meshes in the crushed part of the car moved, and which stayed as they were
  {
    std::map<const Mesh*, Before> after;
    snapshot(after);
    const double len = game.vehicle->spec.length.value_or(4.6);
    const bool rearHit = obstacle == "rearEnd";
    struct Row {
      std::string text;
      double moved;
      size_t inZone;
    };
    std::vector<Row> still, moved;
    for (const auto& [mesh, a] : after) {
      if (!a.visible) continue;
      const auto it = before.find(mesh);
      // how much of the mesh lies in the crushed end of the car, and how far that part went
      size_t inZone = 0;
      double most = 0;
      const bool same = it != before.end() && it->second.verts == a.verts;
      for (size_t i = 0; i < a.verts; i++) {
        const double z = same ? it->second.pos[i * 3 + 2] : a.pos[i * 3 + 2];
        const bool zone = rearHit ? z > len * 0.5 - 0.9 : z < -len * 0.5 + 0.9;
        if (!zone) continue;
        inZone++;
        if (same) {
          const double dx = a.pos[i * 3] - it->second.pos[i * 3], dy = a.pos[i * 3 + 1] - it->second.pos[i * 3 + 1], dz = a.pos[i * 3 + 2] - it->second.pos[i * 3 + 2];
          most = std::max(most, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
      }
      if (inZone < 8) continue;
      char buf[400];
      std::snprintf(buf, sizeof buf, "%-9s %6zu verts in the zone (of %6zu)  mat %-28s %s", same ? "" : "(new)", inZone, a.verts, a.material.c_str(), a.path.c_str());
      (same && most < 0.02 ? still : moved).push_back(Row{buf, most, inZone});
    }
    std::sort(still.begin(), still.end(), [](const Row& x, const Row& y) { return x.inZone > y.inZone; });
    std::printf("\nNOT moved by the damage although in the crushed end (%zu meshes):\n", still.size());
    for (const Row& r : still) std::printf("  %.3f m %s\n", r.moved, r.text.c_str());
    std::printf("\nmoved (%zu meshes; the largest):\n", moved.size());
    std::sort(moved.begin(), moved.end(), [](const Row& x, const Row& y) { return x.inZone > y.inZone; });
    for (size_t i = 0; i < moved.size() && i < 25; i++) std::printf("  %.3f m %s\n", moved[i].moved, moved[i].text.c_str());
  }

  pc->root->updateMatrixWorld(true);
  struct View {
    const char* name;
    double dx, dy, dz, aimY, aimZ;
  };
  const View views[] = {
      {"front", -2.6, 1.5, -4.6, 0.6, -1.2}, {"side", -5.2, 1.2, -0.8, 0.6, -0.8}, {"rear", 2.6, 1.5, 4.8, 0.6, 1.2},
      {"top", -0.4, 5.5, -2.6, 0.4, -1.4},   {"low", -2.2, 0.35, -3.6, 0.45, -1.4},
  };
  for (const View& vw : views) {
    const Vector3 cam = Vector3(vw.dx, vw.dy, vw.dz).applyMatrix4(pc->root->matrixWorld);
    const Vector3 aim = Vector3(0, vw.aimY, vw.aimZ).applyMatrix4(pc->root->matrixWorld);
    game.cameraMode = "dev";
    game.free.pos.copy(cam);
    const double ox = cam.x - aim.x, oz = cam.z - aim.z;
    game.free.yaw = std::atan2(ox, oz);
    game.free.pitch = -std::atan2(cam.y - aim.y, std::hypot(ox, oz));
    for (int i = 0; i < 4; i++) picture();
    const std::string file = out + "-" + vw.name + ".png";
    std::printf("%s: %s\n", file.c_str(), plat::gl::savePng(file, game.app.renderer.bufferWidth(), game.app.renderer.bufferHeight()) ? "written" : "NOT written");
  }
  return 0;
}
