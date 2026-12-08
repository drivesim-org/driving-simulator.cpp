// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/photoviewer.ts @ v1.7.7
#include "ui/photoviewer.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "core/js.h"
#include "platform/plat.h"
#include "platform/sensors.h"
#include "ui/closex.h"

namespace fs {

using dom::El;
using dom::el;


PhotoViewer::PhotoViewer(ViewerOptions o) : o_(std::move(o)) {
  node = el("div", "overlay net-viewer");
  stage_ = el("div", "net-viewer-stage");
  const El bar = el("div", "net-viewer-bar");
  const El cap = el("div", "net-viewer-cap", o_.caption);
  statusNode_ = el("div", "net-viewer-status", "…");
  stage_.append(statusNode_);
  std::weak_ptr<bool> alive = alive_;
  const El x = closeX(o_.closeLabel, [this, alive] {
    if (!alive.lock()) return;
    std::function<void()> back = o_.onClose;
    close();
    if (back) back();
  });
  // pointers: a drag looks round (or moves the photo), two fingers zoom
  struct Pointers {
    std::map<int, std::pair<double, double>> pts;
    double pinch = 0;
  };
  auto ps = std::make_shared<Pointers>();
  const El stage = stage_;
  stage_.on("pointerdown", [ps, stage](dom::Event& e) {
    stage.setPointerCapture(e.pointerId);
    ps->pts[e.pointerId] = {e.clientX, e.clientY};
    if (ps->pts.size() == 2) {
      const auto a = ps->pts.begin()->second, b = std::next(ps->pts.begin())->second;
      ps->pinch = std::hypot(a.first - b.first, a.second - b.second);
    }
  });
  stage_.on("pointermove", [this, ps, stage](dom::Event& e) {
    auto it = ps->pts.find(e.pointerId);
    if (it == ps->pts.end()) return;
    const double dx = e.clientX - it->second.first;
    const double dy = e.clientY - it->second.second;
    it->second = {e.clientX, e.clientY};
    if (ps->pts.size() == 2) {
      const auto a = ps->pts.begin()->second, b = std::next(ps->pts.begin())->second;
      const double d = std::hypot(a.first - b.first, a.second - b.second);
      if (ps->pinch > 0 && d > 0) zoomBy(d / ps->pinch);
      ps->pinch = d;
    } else if (sphere_) {
      sphere_->drag(dx, dy, stage.clientHeight());
      if (gyro_.on) gyro_.a0 = JS_NAN;
    } else if (view_.k > 1) {
      view_.x += dx;
      view_.y += dy;
      applyPhoto();
    }
  });
  const auto up = [ps](dom::Event& e) {
    ps->pts.erase(e.pointerId);
    ps->pinch = 0;
  };
  stage_.on("pointerup", up);
  stage_.on("pointercancel", up);
  stage_.on(
      "wheel",
      [this](dom::Event& e) {
        e.preventDefault();
        zoomBy(std::exp(-e.deltaY * 0.0015));
      },
      {.passive = false});
  if (o_.pano) {
    sphere_ = std::make_unique<PanoramaView>();
    node.addClass("pano");
    const bool mobile = plat::matchMedia("(pointer: coarse)");
    const int maxWidth = std::min(o_.maxTexture, mobile ? 4096 : 8192);
    [](PhotoViewer* self, std::weak_ptr<bool> alive, std::string url, int maxWidth) -> Task<void> {
      const bool ok = co_await self->sphere_->show(url, maxWidth);
      if (!alive.lock()) co_return;
      self->loaded(ok);
    }(this, alive, o_.url, maxWidth)
                                                              .detach();
    if (plat::hasDeviceOrientation()) {
      const El g = el("button", "btn ghost small", o_.gyroLabel);
      g.type("button");
      g.onclick([this, alive, g] {
        if (alive.lock()) setGyro(!gyro_.on, g);
      });
      bar.append(g);
    }
  } else {
    photo_ = el("img", "net-viewer-photo");
    photo_.setAttribute("alt", o_.caption);
    photo_.setAttribute("decoding", "async");
    photo_.setAttribute("draggable", "false");
    photo_.on("load", [this, alive] {
      if (alive.lock()) loaded(true);
    });
    photo_.on("error", [this, alive] {
      if (alive.lock()) loaded(false);
    });
    photo_.src(o_.url);
    stage_.append(photo_);
  }
  if (o_.onDelete) {
    const El del = el("button", "btn ghost small warn", o_.deleteLabel);
    del.type("button");
    std::function<void()> go = o_.onDelete;
    del.onclick([go] { go(); });
    bar.append(del);
  }
  node.append(stage_, x, cap, bar);
}

PhotoViewer::~PhotoViewer() {
  *alive_ = false;
  close();
}

void PhotoViewer::loaded(bool ok) {
  if (closed_) return;
  status_ = ok ? "shown" : "failed";
  if (!ok) {
    statusNode_.textContent("⚠");
    return;
  }
  statusNode_.remove();
  if (sphere_) {
    // (the middle of the picture where it looks; the player looks north at first, if its direction is known)
    if (std::isfinite(o_.heading)) sphere_->yaw = -o_.heading * DEG;
    covered_ = true;
    if (o_.cover) o_.cover(true);
  }
}

void PhotoViewer::close() {
  if (closed_) return;
  closed_ = true;
  if (orientListener_) dom::window().off("deviceorientation", orientListener_);
  orientListener_ = 0;
  if (sphere_) sphere_->dispose();
  if (covered_ && o_.cover) o_.cover(false);
  covered_ = false;
  node.remove();
}

void PhotoViewer::applyPhoto() {
  if (photo_) photo_.style("transform", "translate(" + jsStr(view_.x) + "px, " + jsStr(view_.y) + "px) scale(" + jsStr(view_.k) + ")");
}

void PhotoViewer::zoomBy(double f) {
  if (sphere_) sphere_->fov = std::max(25.0, std::min(100.0, sphere_->fov / f));
  else {
    view_.k = std::max(1.0, std::min(8.0, view_.k * f));
    if (view_.k == 1) view_.x = view_.y = 0;
    applyPhoto();
  }
}

void PhotoViewer::setGyro(bool on, El button) {
  if (!on) {
    gyro_.on = false;
    if (orientListener_) dom::window().off("deviceorientation", orientListener_);
    orientListener_ = 0;
    button.toggleClass("on", false);
    return;
  }
  [](PhotoViewer* self, std::weak_ptr<bool> alive, El button) -> Task<void> {
    if (plat::deviceOrientationAsks()) {
      std::string answer;
      try {
        answer = co_await plat::requestDeviceOrientationPermission();
      } catch (...) {
        answer = "";
      }
      if (!alive.lock() || answer != "granted") co_return;
    }
    if (self->closed_ || self->gyro_.on) co_return;
    self->gyro_ = Gyro{true, JS_NAN, 0, 90};
    self->orientListener_ = dom::window().on("deviceorientation", [self](dom::Event& e) {
      if (!self->gyro_.on || !e.hasOrientation) return;
      if (!self->sphere_) return;
      if (std::isnan(self->gyro_.a0)) self->gyro_.a0 = e.alpha + self->sphere_->yaw / DEG;
      self->gyro_.a = e.alpha;
      self->gyro_.b = e.beta;
    });
    button.toggleClass("on", true);
  }(this, alive_, button)
                                                           .detach();
}

void PhotoViewer::render(Renderer& renderer, const El& canvas) {
  if (closed_ || !sphere_ || !sphere_->active()) return;
  const Gyro& g = gyro_;
  if (g.on && !std::isnan(g.a0)) {
    // (alpha: the compass turn – turning left raises it; beta: 90° held upright)
    sphere_->yaw = -(g.a - g.a0) * DEG;
    sphere_->pitch = std::max(-85 * DEG, std::min(85 * DEG, (g.b - 90) * DEG));
  }
  const dom::Rect r = stage_.getBoundingClientRect();
  const dom::Rect c = canvas.getBoundingClientRect();
  sphere_->render(renderer, {r.left - c.left, r.top - c.top, r.width, r.height});
}

}  // namespace fs
