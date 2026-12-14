// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.x: a picture of the player's car with a tuning, without a browser (headless EGL, as game_shot): boots the game
 * with the given query, puts the tuning on (the Settings' compact string, e.g. 'sp=gt_wing;exh=quad_w8'), opens the
 * boot when asked, and looks at the car from a place given in the car's own space (+Z behind it, +Y up, +X its
 * right… as the tuning kit builds).
 *
 *   tools/t.sh tuning_shot out.png QUERY TUNING [boot 0|1] [DX DY DZ] [AIMY] [WxH]
 *     e.g. tuning_shot /tmp/a.png '?start=free&vehicle=car' 'sp=gt_wing;exh=dual_sport' 1 1.2 1.1 4.5
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "game/game.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/expvehicle.h"
#include "render/carBody.h"
#include "render/tuningkit.h"

using namespace fs;

int main(int argc, char** argv) {
  if (argc < 4) {
    std::fprintf(stderr, "tuning_shot OUT.png QUERY TUNING [boot 0|1] [DX DY DZ] [AIMY] [WxH]\n");
    return 2;
  }
  const std::string out = argv[1], query = argv[2], tuning = argv[3];
  const bool boot = argc > 4 && std::atoi(argv[4]) != 0;
  const double dx = argc > 7 ? std::atof(argv[5]) : 1.4, dy = argc > 7 ? std::atof(argv[6]) : 1.1, dz = argc > 7 ? std::atof(argv[7]) : 4.6;
  const double aimY = argc > 8 ? std::atof(argv[8]) : 0.6;
  int W = 1280, H = 800;
  if (argc > 9) std::sscanf(argv[9], "%dx%d", &W, &H);

  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // (the map as game_shot reads it)
  plat::native::mount(plat::locationBase() + "map/", "/home/user/driving-simulator/public/map/");
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"de"});
  if (!plat::gl::createContext("tuning_shot", W, H)) {
    std::fprintf(stderr, "no OpenGL ES here\n");
    return 1;
  }
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams(query)));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 30;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  std::printf("state %s\n", game.state.c_str());
  // (the Blender GLB models, as on High and above)
  game.settings.experimentalModels = true;
  game.settings.experimentalModelsSet = true;
  if (const char* q = std::getenv("FS_SHOT_QUALITY")) game.settings.quality = q;
  game.applySettings();
  // (the car's GLB comes in lazily: some seconds of the world first – then the tuning, as from the Garage menu)
  for (int i = 0; i < 30 * 8; i++) picture();
  game.settings.tuning = tuning;
  game.applyPlayerTuning();
  std::printf("tuning applied\n");
  if (boot) game.opens.openings.set("boot", true);
  for (int i = 0; i < 30 * 3; i++) picture();

  // (FS_SHOT_LINE='500|Baunatal': the player's bus on that line – its destination display)
  if (const char* line = std::getenv("FS_SHOT_LINE")) {
    const std::string l = line;
    const size_t bar = l.find('|');
    game.busLineRef = l.substr(0, bar);
    game.busLineTo = bar == std::string::npos ? "" : l.substr(bar + 1);
    for (int i = 0; i < 30 * 4; i++) picture();
  }
  VehicleModel* pc = &game.model();
  PlayerCar* car = game.playerCar();
  pc->root->updateMatrixWorld(true);
  const Vector3 cam = Vector3(dx, dy, dz).applyMatrix4(pc->root->matrixWorld);
  // (FS_SHOT_AIM=x,y,z: the point looked at, in the car's own space – for a look into the cabin or at the nose)
  Vector3 aimLocal(0, aimY, 0.0);
  if (const char* a = std::getenv("FS_SHOT_AIM")) std::sscanf(a, "%lf,%lf,%lf", &aimLocal.x, &aimLocal.y, &aimLocal.z);
  const Vector3 aim = aimLocal.applyMatrix4(pc->root->matrixWorld);
  // (FS_SHOT_CAM=cockpit: from the driver's seat – the steering wheel)
  if (const char* c = std::getenv("FS_SHOT_CAM"); c && std::string(c) == "cockpit") {
    game.cameraMode = "cockpit";
  } else {
    game.cameraMode = "dev";
    game.free.pos.copy(cam);
    const double ox = cam.x - aim.x, oz = cam.z - aim.z;
    game.free.yaw = std::atan2(ox, oz);
    game.free.pitch = -std::atan2(cam.y - aim.y, std::hypot(ox, oz));
  }
  for (int i = 0; i < 4; i++) picture();
  pc->root->traverse([](Object3D& o) {
    if (o.name.rfind("tuning:spoiler", 0) == 0 || o.name.rfind("tuning:emblem", 0) == 0 || o.name.rfind("tuning:steering", 0) == 0)
      std::printf("  %s under %s\n", o.name.c_str(), o.parent ? o.parent->name.c_str() : "-");
  });
  // (FS_SHOT_WHEELS=1: where the physics has the four wheels, in the model's own space – beside FS_SHOT_FIND=tire)
  if (std::getenv("FS_SHOT_WHEELS") && game.vehicle) {
    const Matrix4 inv = pc->root->matrixWorld.clone().invert();
    for (const WheelState& w : game.vehicle->wheels) {
      const Vector3 l = Vector3(w.hx, w.hy, w.hz).applyMatrix4(inv);
      std::printf("  physics wheel at %.3f, %.3f, %.3f\n", l.x, l.y, l.z);
    }
  }
  // (FS_SHOT_FIND=text: the car's meshes whose path or material has that text in it, with where they are)
  if (const char* find = std::getenv("FS_SHOT_FIND"); find && *find) {
    const std::string want = find;
    const auto lower = [](std::string t) {
      for (char& ch : t) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      return t;
    };
    const Matrix4 inv = pc->root->matrixWorld.clone().invert();
    pc->root->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      auto& m = static_cast<Mesh&>(o);
      std::string path;
      for (const Object3D* c = &o; c && c != pc->root.get(); c = c->parent) path = (c->name.empty() ? "?" : c->name) + (path.empty() ? "" : "/" + path);
      const std::string mat = m.material ? m.material->name : "";
      if (lower(path).find(want) == std::string::npos && lower(mat).find(want) == std::string::npos) return;
      const AttrPtr p = m.geometry ? m.geometry->getAttribute("position") : nullptr;
      Vector3 lo(1e9, 1e9, 1e9), hi(-1e9, -1e9, -1e9), v;
      Matrix4 rel;
      rel.multiplyMatrices(inv, m.matrixWorld);
      for (size_t i = 0; p && i < p->count(); i++) {
        v.set(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(rel);
        lo.min(v);
        hi.max(v);
      }
      std::printf("  mesh %s  mat %s  %zu verts  %s  x %.3f..%.3f y %.3f..%.3f z %.3f..%.3f\n", path.c_str(), mat.c_str(), p ? p->count() : 0,
                  o.visible ? "" : "(hidden)", lo.x, hi.x, lo.y, hi.y, lo.z, hi.z);
    });
  }
  if (ExpVehicleRig* rig = car ? car->exterior.expRig() : nullptr) {
    const std::shared_ptr<Group> lid = rig->trunkPivot();
    std::printf("  trunk pivot %s\n", lid ? lid->name.c_str() : "(none)");
  }
  if (game.tuningKit) std::printf("tuning parts %zu (%s)\n", game.tuningKit->activePartCount(), game.tuningKit->current().serialize().c_str());
  std::printf("%s: %s\n", out.c_str(), plat::gl::savePng(out, game.app.renderer.bufferWidth(), game.app.renderer.bufferHeight()) ? "written" : "NOT written");
  return 0;
}
