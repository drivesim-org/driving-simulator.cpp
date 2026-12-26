// LINK: render engine sim world game core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The lights of the night and the road (2.2.2's playtest, issue #6 – none of it in 1.7.7 but the headlights):
 *
 *   item 7  – the player's headlights light the road on every graphics level: the pool of light of the weak levels
 *             (no shadows) and the two spotlights of the others both make the road ahead brighter at night;
 *   item 6  – the street lights come on at night: their glass glows warm and, but on "very low", their light lies on
 *             the road below them;
 *   item 10 – a tyre that slides leaves a dark mark on the road, in bounded memory, which stays and then fades;
 *   item 12 – on a wet road ("No mercy" in the rain) a lamp is mirrored as a bright streak towards the eye, and what
 *             the headlights light shines in it.
 *
 * Pictures are drawn natively (OpenGL ES; skipped where there is none) and compared by their brightness.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "game/settings.h"
#include "platform/glhost.h"
#include "render/headlights.h"
#include "render/materials.h"
#include "render/props.h"
#include "render/season.h"
#include "engine/skidmarks.h"
#include "render/tiles.h"
#include "render/weather.h"

using namespace fs;

namespace {
int fails = 0;
#define CHECK(cond, ...)                               \
  do {                                                 \
    if (!(cond)) {                                     \
      std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      std::printf(__VA_ARGS__);                        \
      std::printf("\n");                               \
      fails++;                                         \
    }                                                  \
  } while (0)

const int W = 240, H = 180;

/** the mean brightness (0 … 255) of a part of the picture: x0 … x1, y0 … y1 as shares of it, y from the top */
int shots = 0;
double brightness(Renderer& r, double x0, double x1, double y0, double y1) {
  // (FS_TEST_PNG=dir: every picture measured, as a file there)
  if (const char* dir = std::getenv("FS_TEST_PNG")) plat::gl::savePng(std::string(dir) + "/night" + std::to_string(shots++) + ".png", W, H);
  std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
  r.readPixels(0, 0, W, H, px.data());
  double sum = 0;
  int n = 0;
  for (int y = static_cast<int>(y0 * H); y < static_cast<int>(y1 * H); y++)
    for (int x = static_cast<int>(x0 * W); x < static_cast<int>(x1 * W); x++) {
      // (the picture's rows start at the bottom)
      const size_t i = (static_cast<size_t>(H - 1 - y) * W + static_cast<size_t>(x)) * 4;
      sum += (px[i] + px[i + 1] + px[i + 2]) / 3.0;
      n++;
    }
  return n ? sum / n : 0;
}

/** the brightest pixel of the picture (0 … 255) */
double peak(Renderer& r) {
  std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
  r.readPixels(0, 0, W, H, px.data());
  double best = 0;
  for (size_t i = 0; i < px.size(); i += 4) best = std::max(best, (px[i] + px[i + 1] + px[i + 2]) / 3.0);
  return best;
}

/** a flat grey road of 200 × 200 m at y = 0 (with vertex colours and normals, for the ground's own material too) */
std::shared_ptr<Mesh> road(const MaterialPtr& material) {
  auto g = planeGeometry(200, 200, 20, 20);
  g->rotateX(-PI / 2);
  const size_t n = g->getAttribute("position")->count();
  g->setAttribute("color", attr(std::vector<float>(n * 3, 0.45f), 3));
  auto m = make<Mesh>(g, material);
  m->receiveShadow = true;
  return m;
}

/** a night scene: the sky's last light only */
std::shared_ptr<Scene> night() {
  auto scene = make<Scene>();
  scene->background = Color(0x000000);
  scene->add(hemisphereLight(Color(0x404860), Color(0x101010), 0.08));
  return scene;
}

}  // namespace

int main() {
  if (!plat::gl::createContext("render_nightlights_test", W, H)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  auto camera = perspectiveCamera(55, static_cast<double>(W) / H, 0.1, 1000);
  // (behind the car and above it, looking along the road ahead: −z)
  camera->position.set(0, 2.6, 6);
  camera->lookAt(0, 0, -18);
  camera->updateMatrixWorld();

  // ---- item 7: the headlights, on every graphics level ----
  {
    for (const bool cheap : {true, false}) {
      auto scene = night();
      scene->add(road(lambert({.color = Color(0x808080)})));
      auto car = make<Group>();
      scene->add(car);
      PlayerLights lights(scene);
      const auto shot = [&](bool on) {
        lights.update({.dark = 1, .root = car.get(), .front = 2.2, .height = 0.68, .low = on, .high = false, .cheap = cheap});
        scene->updateMatrixWorld(true);
        renderer.render(*scene, *camera);
        // the road some 8 … 30 m ahead
        return brightness(renderer, 0.3, 0.7, 0.45, 0.8);
      };
      const double off = shot(false), on = shot(true);
      std::printf("headlights (%s): the road ahead %.1f without, %.1f with them\n", cheap ? "pool of light: no shadows" : "spotlights", off, on);
      CHECK(on > off + 12, "the headlights (%s) do not light the road: %.1f → %.1f", cheap ? "pool" : "spotlights", off, on);
    }
  }

  // ---- item 6: the street lights at night ----
  {
    auto scene = night();
    scene->add(road(lambert({.color = Color(0x808080)})));
    LoadedTile tile;
    tile.key = "0_0";
    tile.header.size = 400;
    // (a lamp beside the road 25 m ahead, its arm reaching over it: the arm runs along −z of the lamp, turned to −x)
    tile.header.objects.push_back(TileObject{.k = "lamp", .x = 4.5, .y = 0, .z = -25, .yaw = PI / 2, .p = ""});
    tile.group = make<Group>();
    scene->add(tile.group);
    PropRenderer props;
    props.add(tile);
    const auto shot = [&](double dark, bool pools) {
      props.setNight(dark, pools);
      scene->updateMatrixWorld(true);
      renderer.render(*scene, *camera);
      return brightness(renderer, 0.3, 0.7, 0.42, 0.62);
    };
    const double day = shot(0, true), lit = shot(1, true), dim = shot(1, false);
    std::printf("street light: the road below it %.1f off, %.1f on, %.1f on without its pool (very low)\n", day, lit, dim);
    CHECK(lit > day + 10, "the street light's light does not lie on the road at night: %.1f → %.1f", day, lit);
    CHECK(dim < lit - 8, "\"very low\" still draws the street light's pool: %.1f vs %.1f", dim, lit);
    CHECK(props.lampsOn() > 0.99, "the lamps are not on at night (%.2f)", props.lampsOn());
    const std::vector<Vector3> near = props.lampsNear(0, 0, 4, 100);
    CHECK(near.size() == 1 && std::abs(near[0].y - 7.12) < 0.05 && std::abs(near[0].x - 3.2) < 0.05, "the lamp's head is not where it glows (%zu)", near.size());
    // (its glass glows: look up at it from 6 m off)
    camera->position.set(3.2, 2, -19);
    camera->lookAt(3.2, 7.1, -25);
    camera->updateMatrixWorld();
    props.setNight(1, true);
    renderer.render(*scene, *camera);
    const double glass = peak(renderer);
    props.setNight(0, true);
    renderer.render(*scene, *camera);
    const double glassDay = peak(renderer);
    std::printf("street light: its glass at most %.1f by night, %.1f by day (in the night's light)\n", glass, glassDay);
    CHECK(glass > glassDay + 40, "the lamp's glass does not glow at night: %.1f vs %.1f", glass, glassDay);
    camera->position.set(0, 2.6, 6);
    camera->lookAt(0, 0, -18);
    camera->updateMatrixWorld();
  }

  // ---- item 10: skid marks ----
  {
    auto scene = make<Scene>();
    scene->background = Color(0x000000);
    scene->add(hemisphereLight(Color(0xffffff), Color(0x808080), 2.5));
    scene->add(road(lambert({.color = Color(0xa0a0a0)})));
    SkidMarks marks;
    scene->add(marks.mesh);
    std::array<WheelState, 4> wheels{};
    double t = 0;
    // a car sliding ahead from 2 m in front of the camera's foot to 30 m ahead, all four tyres beyond their grip
    const auto slide = [&](double from, double to, double skid) {
      for (double z = from; z > to; z -= 0.25) {
        t += 1.0 / 60;
        for (int i = 0; i < 4; i++) {
          WheelState& w = wheels[static_cast<size_t>(i)];
          w.contact = true;
          w.skid = skid;
          w.hx = i % 2 == 0 ? -0.78 : 0.78;
          w.hz = z + (i < 2 ? -1.3 : 1.3);
          w.hy = 0.3;
        }
        marks.update(t, {.wheels = &wheels, .wheelRadius = 0.3, .width = 0.2, .slipRatioPeak = 0.1, .speed = 15}, nullptr);
      }
    };
    renderer.render(*scene, *camera);
    const double clean = brightness(renderer, 0.42, 0.58, 0.55, 0.85);
    slide(2, -30, 0.9);
    const int laid = marks.count();
    renderer.render(*scene, *camera);
    const double marked = brightness(renderer, 0.42, 0.58, 0.55, 0.85);
    std::printf("skid marks: %d pieces; the road %.1f clean, %.1f with them\n", laid, clean, marked);
    CHECK(laid > 200, "a slide of 32 m left only %d pieces of skid marks", laid);
    {
      // the mark ends under the tyre – not up to a piece's length behind it
      const std::vector<float>& p = marks.mesh->geometry->getAttribute("position")->f32;
      double front = 1e9;
      for (int k = 0; k < laid * 4; k++) front = std::min(front, static_cast<double>(p[static_cast<size_t>(k) * 3 + 2]));
      CHECK(std::abs(front - wheels[0].hz) < 0.04, "the skid mark ends %.2f m behind the front wheel", front - wheels[0].hz);
    }
    CHECK(marked < clean - 8, "the skid marks are not seen on the road: %.1f → %.1f", clean, marked);
    // a tyre that rolls leaves nothing
    slide(-30, -60, 0.02);
    CHECK(marks.count() == laid, "a rolling tyre left marks (%d → %d)", laid, marks.count());
    // bounded: a long drift never takes more than CAPACITY pieces
    for (int k = 0; k < 6; k++) slide(400, 0, 1);
    CHECK(marks.count() <= SkidMarks::CAPACITY, "%d pieces, more than the %d kept", marks.count(), SkidMarks::CAPACITY);
    // they stay a while, then fade away
    marks.update(t + marks.hold * 0.9, {}, nullptr);
    CHECK(marks.count() > 0, "the marks were gone within %.0f s", marks.hold);
    marks.update(t + marks.hold + marks.fade + 1, {}, nullptr);
    CHECK(marks.count() == 0, "the marks never faded (%d left)", marks.count());
    // what makes rubber: a slide, or hard braking with the wheel past its peak slip; not a wheel in the air
    WheelState w;
    w.contact = true;
    w.slipRatio = -0.3;
    CHECK(SkidMarks::strength(w, 0.1, 20) > 0.3, "a wheel locked under hard braking leaves no rubber (%.2f)", SkidMarks::strength(w, 0.1, 20));
    w.slipRatio = -0.05;
    CHECK(SkidMarks::strength(w, 0.1, 20) == 0, "a gently braking wheel leaves rubber");
    w.contact = false;
    w.skid = 1;
    CHECK(SkidMarks::strength(w, 0.1, 20) == 0, "a wheel in the air leaves rubber");
  }

  // ---- item 12: the lights in the wet road ----
  {
    auto scene = night();
    WeatherRenderer weather(1);
    SeasonLook season;
    MaterialPtr ground = makeGroundMaterial(false);
    season.patch(*ground, "ground");
    weather.addWetness(*ground);
    CHECK(ground->patch && ground->patch->key.find("|fs-glint") != std::string::npos, "the wet road has no lights in it (%s)", ground->patch ? ground->patch->key.c_str() : "no patch");
    scene->add(road(ground));
    // (the sky mirrored at night: nearly black)
    weather.uFsWetSky->value = Color(0x06070a);
    // a street lamp 40 m ahead, 7 m up, a little to the left: mirrored, a streak on the road between it and the eye
    const std::vector<WeatherRenderer::Glint> lamp = {{Vector3(-1.5, 7, -40), Color(0xffd9a0), 1}};
    const auto shot = [&](double wet, bool lit) {
      weather.uFsWet->value = wet;
      weather.setGlints(lit ? lamp : std::vector<WeatherRenderer::Glint>{}, 1);
      renderer.render(*scene, *camera);
      return brightness(renderer, 0.4, 0.52, 0.42, 0.75);
    };
    const double dry = shot(0, true), wetDark = shot(1, false), wetLit = shot(1, true);
    std::printf("wet road: below the lamp %.1f dry, %.1f wet without it, %.1f wet with its mirror image\n", dry, wetDark, wetLit);
    CHECK(wetLit > wetDark + 6, "the lamp is not mirrored in the wet road: %.1f → %.1f", wetDark, wetLit);
    CHECK(wetLit > dry + 4, "the lamp shines in the dry road (%.1f) as much as in the wet one (%.1f)", dry, wetLit);
    // the headlights' light shines in the wet road: brighter than on the same road dry, where the beam falls
    auto car = make<Group>();
    scene->add(car);
    PlayerLights lights(scene);
    lights.update({.dark = 1, .root = car.get(), .front = 2.2, .height = 0.68, .low = true, .high = false, .cheap = false});
    scene->updateMatrixWorld(true);
    const auto beam = [&](double wet) {
      weather.uFsWet->value = wet;
      weather.setGlints({}, 1);
      renderer.render(*scene, *camera);
      return brightness(renderer, 0.3, 0.7, 0.5, 0.8);
    };
    const double beamDry = beam(0), beamWet = beam(1);
    std::printf("wet road: in the dipped beam %.1f dry, %.1f wet\n", beamDry, beamWet);
    CHECK(beamWet > beamDry + 3, "the headlights' light is lost in the wet road: %.1f dry, %.1f wet", beamDry, beamWet);
  }

  // ---- item 4: "very low", below "low" ----
  {
    const Graphics* v = GRAPHICS_PRESETS.find("verylow");
    const Graphics& l = GRAPHICS_PRESETS.low;
    CHECK(v != nullptr, "there is no preset \"verylow\"");
    if (v) {
      CHECK(v->shadows == "off" && !v->facades && !v->water && !v->weatherFx && !v->vehicleDetail && v->farView == 0, "\"very low\" draws more than plain things");
      CHECK(v->viewDistance < l.viewDistance && v->propDensity < l.propDensity, "\"very low\" is not below \"low\" (view %.0f m, trees %.2f)", v->viewDistance, v->propDensity);
      CHECK(std::find(VIEW_DISTANCES.begin(), VIEW_DISTANCES.end(), v->viewDistance) != VIEW_DISTANCES.end(), "its view distance is not one the settings offer");
    }
    CHECK(lowGraphics("verylow") && lowGraphics("low") && !lowGraphics("medium"), "\"very low\" does not count as a weak device's preset");
    CHECK(VERY_LOW.pixelCap == 1 && VERY_LOW.render3d < 0.75 && VERY_LOW.traffic < 1, "\"very low\" does not take the resolutions and the traffic down");
    CHECK(WEATHER_PARTICLES("verylow") < WEATHER_PARTICLES("low"), "\"very low\" draws as much rain as \"low\"");
  }

  if (fails) {
    std::printf("%d failed\n", fails);
    return 1;
  }
  std::printf("render_nightlights: ok\n");
  return 0;
}
