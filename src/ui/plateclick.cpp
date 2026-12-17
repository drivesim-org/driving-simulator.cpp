// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/plateclick.h"

#include <cmath>

#include "platform/plat.h"

namespace fs {

PlateClickPicker::PlateClickPicker(PlateClickHost host) : host_(std::move(host)) {
  const dom::ListenOptions cap{.capture = true, .passive = false, .once = false};
  winDownId_ = dom::window().on("pointerdown", [this](dom::Event& e) {
    if (host_.allowed && !host_.allowed()) {
      downs_.clear();
      multi_ = false;
      return;
    }
    if (e.pointerType == "mouse" && e.button != 0) return;
    if (!downs_.empty()) multi_ = true;
    else multi_ = false;
    Down d;
    d.x = e.clientX;
    d.y = e.clientY;
    d.t = plat::nowMs();
    d.button = e.button;
    d.allowed = targetIsScene(e.target());
    downs_[e.pointerId] = d;
    setHover(false);
  }, cap);
  const auto up = [this](dom::Event& e, bool cancel) {
    const auto it = downs_.find(e.pointerId);
    if (it == downs_.end()) return;
    const Down d = it->second;
    downs_.erase(it);
    if (cancel) {
      if (downs_.empty()) multi_ = false;
      return;
    }
    // A second finger turns a tap into a pinch / gesture: never open the editor.
    if (multi_ || !downs_.empty()) return;
    multi_ = false;
    if (!d.allowed) return;
    if (plat::nowMs() - d.t > host_.maxTapMs) return;
    if (std::hypot(e.clientX - d.x, e.clientY - d.y) > host_.maxMovePx) return;
    plate::PlateHit hit;
    if (!pickAt(e.clientX, e.clientY, &hit)) return;
    if (host_.tapped) host_.tapped(e.clientX, e.clientY, hit);
  };
  winUpId_ = dom::window().on("pointerup", [this, up](dom::Event& e) { up(e, false); }, cap);
  winCancelId_ = dom::window().on("pointercancel", [this, up](dom::Event& e) { up(e, true); }, cap);
  winMoveId_ = dom::window().on("pointermove", [this](dom::Event& e) {
    if (!downs_.empty()) return;
    const dom::El target = e.target();
    if (!targetIsScene(target)) {
      updateHover(-1e9, -1e9);
      return;
    }
    updateHover(e.clientX, e.clientY);
  }, cap);
}

PlateClickPicker::~PlateClickPicker() {
  if (winDownId_) dom::window().off("pointerdown", winDownId_, true);
  if (winUpId_) dom::window().off("pointerup", winUpId_, true);
  if (winCancelId_) dom::window().off("pointercancel", winCancelId_, true);
  if (winMoveId_) dom::window().off("pointermove", winMoveId_, true);
}

bool PlateClickPicker::targetIsScene(const dom::El& target) const {
  if (!target) return false;
  if (host_.canvas && (target == host_.canvas || host_.canvas.contains(target))) return true;
  const dom::El swipe = target.closest(".st-swipe");
  return static_cast<bool>(swipe) && swipe.matches(".st-swipe");
}

bool PlateClickPicker::pickAt(double cx, double cy, plate::PlateHit* out) {
  if (host_.allowed && !host_.allowed()) return false;
  if (!host_.root || !host_.camera) return false;
  Object3D* root = host_.root();
  if (!root || !root->visible) return false;
  dom::Rect r;
  if (host_.canvas) r = host_.canvas.getBoundingClientRect();
  double w = r.width, h = r.height, left = r.left, top = r.top;
  if (w <= 0.0 || h <= 0.0) {
    w = std::max(1.0, static_cast<double>(plat::innerWidth()));
    h = std::max(1.0, static_cast<double>(plat::innerHeight()));
    left = 0.0;
    top = 0.0;
  }
  const double nx = ((cx - left) / w) * 2.0 - 1.0;
  const double ny = -((cy - top) / h) * 2.0 + 1.0;
  host_.camera->updateMatrixWorld(true);
  const plate::PlateHit hit = plate::pickPlateNdc(*root, *host_.camera, Vector2(nx, ny));
  if (hit.hit && out) *out = hit;
  return hit.hit;
}

void PlateClickPicker::setHover(bool on) {
  if (hover_ == on) return;
  hover_ = on;
  if (host_.hovered) host_.hovered(on);
}

void PlateClickPicker::updateHover(double cx, double cy) {
  if (cx < -1e8 || (host_.allowed && !host_.allowed())) {
    setHover(false);
    return;
  }
  plate::PlateHit hit;
  setHover(pickAt(cx, cy, &hit));
}

}  // namespace fs
