// LINK: game patch sim render engine world core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What every picture needs (src/game/app): the camera as the original makes it, the sky with its sun,
 * its hemisphere light and its fog in the scene, the picture's size following the canvas (or the
 * window) and the window's "resize", and one picture drawn – the sky in it.  No map is opened here.
 * (The checks of the first draft's app_test, on today's App.)
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "engine/engine.h"
#include "game/app.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"

using namespace fs;

namespace {

bool near(double a, double b, double eps = 1e-9) { return std::fabs(a - b) <= eps; }

bool inScene(const Scene& scene, const Object3D* o) {
  for (const ObjectPtr& c : scene.children)
    if (c.get() == o) return true;
  return false;
}

}  // namespace

int main() {
  plat::native::setViewport(800, 600, 2);
  const bool gl = plat::gl::createContext("app_test", 800, 600);
  const dom::El canvas = dom::el("canvas");
  dom::body().append(canvas);
  dom::native::setRect(canvas, {0, 0, 800, 600});
  App app(canvas);

  // the camera as the original puts it: 60° up and down, from 8 cm to 4.5 km; at most 1.5 real pixels to a CSS pixel
  assert(app.camera->fov == 60 && app.camera->near == 0.08 && app.camera->far == 4500);
  assert(app.pixelRatioCap == 1.5 && app.renderScale == 1);
  assert(app.baseUrl.size() >= 4 && app.baseUrl.substr(app.baseUrl.size() - 4) == "map/");
  // the scene holds the sky's dome, its sun (and what the sun aims at) and the hemisphere light; its fog is the sky's
  assert(app.scene->fog == app.sky.fog);
  assert(inScene(*app.scene, app.sky.dome.get()) && inScene(*app.scene, app.sky.sun.get()) && inScene(*app.scene, app.sky.sun->target.get()) &&
         inScene(*app.scene, app.sky.hemi.get()));
  // the picture's colours as the original's: ACES tone mapping, exposure 0.85; the sun may cast shadows
  assert(app.renderer.toneMapping && near(app.renderer.toneMappingExposure, 0.85) && app.renderer.shadowMap.enabled);

  // the picture is as large as the canvas, the camera of its shape; a screen of 2 real pixels to one: 1.5 of them
  Vector2 size;
  assert(near(app.camera->aspect, 800.0 / 600.0));
  assert(app.renderer.getSize(size).equals(Vector2(800, 600)) && near(app.renderer.getPixelRatio(), 1.5));
  // the canvas grew: the window's "resize" tells the app
  dom::native::setRect(canvas, {0, 0, 1000, 500});
  dom::native::dispatch(dom::window(), "resize");
  assert(near(app.camera->aspect, 2) && app.renderer.getSize(size).equals(Vector2(1000, 500)));
  // a canvas of no size (not laid out yet): the window's size instead
  dom::native::setRect(canvas, {0, 0, 0, 0});
  plat::native::setViewport(640, 320, 1);
  app.resize();
  assert(near(app.camera->aspect, 2) && app.renderer.getSize(size).equals(Vector2(640, 320)) && near(app.renderer.getPixelRatio(), 1));
  // a part of the picture drawn by itself (a mirror, a panorama), then "the whole picture" again as they restore it –
  // and the sharpness changed (the settings' 3D resolution): the whole of the new picture, not the old one's corner
  {
    Vector4 vp;
    app.renderer.setViewport(10, 10, 100, 50);
    app.renderer.setViewport(0, 0, 640, 320);
    app.renderScale = 0.5;
    app.resize();
    assert(app.renderer.bufferWidth() == 320 && app.renderer.getCurrentViewport(vp).z == 320 && vp.w == 160);
    app.renderer.setViewport(0, 0, 640, 320);
    app.renderScale = 1;
    app.resize();
    assert(app.renderer.bufferWidth() == 640 && app.renderer.getCurrentViewport(vp).z == 640 && vp.w == 320);
  }
  // a window of no size either: nothing is divided by zero – the camera's shape stays a number, the picture at least a pixel
  plat::native::setViewport(0, 0, 1);
  app.resize();
  assert(std::isfinite(app.camera->aspect) && app.renderer.bufferWidth() >= 1 && app.renderer.bufferHeight() >= 1);
  for (const double e : app.camera->projectionMatrix.elements) assert(!std::isnan(e));
  // … and a picture again once there is a window
  dom::native::setRect(canvas, {0, 0, 800, 600});
  app.resize();
  assert(near(app.camera->aspect, 800.0 / 600.0));

  // one picture: the sun aims at the focus, the dome sits on the camera – and it is drawn, the sky's colour on the screen
  app.camera->position.set(0, 2, 0);
  app.camera->lookAt(0, 2, -10);
  app.render(Vector3(5, 0, -5));
  assert(app.sky.sun->target->position.equals(Vector3(5, 0, -5)) && app.sky.dome->position.equals(app.camera->position));
  if (!gl) {
    std::printf("app: all checks passed (no OpenGL ES here: nothing drawn)\n");
    return 0;
  }
  assert(app.renderer.info.calls >= 1);
  const int w = app.renderer.bufferWidth(), h = app.renderer.bufferHeight();
  std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
  app.renderer.readPixels(0, 0, w, h, px.data());
  // (the top of the picture – the bottom row first – looks up at the sky above the horizon: blue, not the black cleared to)
  const size_t top = (static_cast<size_t>(h - 2) * w + w / 2) * 4;
  std::printf("  the sky at the top of the picture: %d %d %d\n", px[top], px[top + 1], px[top + 2]);
  assert(px[top + 2] > 60 && px[top + 2] > px[top]);

  std::printf("app: all checks passed\n");
  return 0;
}
