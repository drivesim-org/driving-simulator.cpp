// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/selbox.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/tools/collision.h"
#include "patch/apply.h"

namespace fs::ed {

namespace {

const double SEL_PI = 3.14159265358979323846;

std::vector<double> ringOf(double x, double z, double r, int n) {
  std::vector<double> out;
  for (int i = 0; i < n; i++) {
    const double a = 2 * SEL_PI * i / n;
    out.push_back(x + r * std::cos(a));
    out.push_back(z + r * std::sin(a));
  }
  return out;
}

}  // namespace

std::optional<SelBox> selectionBox(const Editor& ed, const Thing& t) {
  if (t.kind != "sign" && t.kind != "object" && t.kind != "tree" && t.kind != "parked" && t.kind != "building" && t.kind != "collider") return std::nullopt;
  SelBox b;
  if (t.kind == "collider") {
    // (a shape of the Collision layer: as it collides – from its foot to its top)
    patch::CollShape s;
    s.x = t.x;
    s.y = t.y;
    s.z = t.z;
    patch::shapeFrom(t.record, s);
    b.xz = s.cyl ? ringOf(s.x, s.z, s.w / 2, 12) : shapeOutline(s);
    b.y0 = t.y + s.up;
    b.y1 = b.y0 + s.h;
    return b;
  }
  patch::CollShape s = shapeRound(t, ed.world());
  double y0 = t.y, h = s.h;
  if (t.kind == "tree") {
    // (the whole tree, not its trunk: as high as it is, about as wide as its crown)
    const double th = t.record.at("h").isNumber() ? t.record.at("h").number : 8;
    h = std::max(1.0, th);
    s.cyl = true;
    s.w = std::max(1.2, th * 0.45);
  } else if (t.kind == "sign") {
    const double sh = t.record.at("h").isNumber() ? t.record.at("h").number : 2.2;
    h = std::max(1.0, sh + 0.9);
    s.cyl = true;
    s.w = 0.8;
  } else if (t.kind == "object") {
    // (2.6, lane p: lifted off the ground)
    if (t.record.at("dy").isNumber()) y0 += t.record.at("dy").number;
  } else if (t.kind == "building") {
    // (as high as its walls are where it was met)
    const std::optional<WallHit> wall = wallNear(ed.world(), t, t.x, t.y, t.z);
    if (wall && wall->height > 0.5) {
      h = wall->height;
      y0 = wall->foot;
    }
    if (s.cyl) return std::nullopt;  // (its outline is not known: no box to draw)
  }
  if (!(h > 0) || !(y0 == y0)) return std::nullopt;
  b.xz = s.cyl ? ringOf(s.x, s.z, std::max(0.15, s.w / 2), 12) : shapeOutline(s);
  b.y0 = y0;
  b.y1 = y0 + h;
  return b;
}

std::string selectionPath(const SelBox& box, const Camera& cam, const dom::Rect& canvas, const dom::Rect& ui) {
  const size_t n = box.xz.size() / 2;
  if (n < 3) return std::string();
  // every corner at the foot and at the top, as the page's pixels
  std::vector<std::string> foot, top;
  for (const double y : {box.y0, box.y1}) {
    std::vector<std::string>& into = y == box.y0 && foot.empty() ? foot : top;
    for (size_t i = 0; i < n; i++) {
      Vector3 p(box.xz[i * 2], y, box.xz[i * 2 + 1]);
      project(p, cam);
      if (!(p.z < 1) || !(std::abs(p.x) < 40) || !(std::abs(p.y) < 40)) return std::string();
      into.push_back(jsNumberText(std::round((canvas.left - ui.left + ((p.x + 1) / 2) * canvas.width) * 10) / 10) + "," +
                     jsNumberText(std::round((canvas.top - ui.top + ((1 - p.y) / 2) * canvas.height) * 10) / 10));
    }
  }
  if (foot.size() != n || top.size() != n) return std::string();
  std::string d;
  for (const std::vector<std::string>* ring : {&foot, &top}) {
    for (size_t i = 0; i < n; i++) d += (i == 0 ? "M" : "L") + (*ring)[i] + " ";
    d += "Z ";
  }
  // the uprights: every corner of a box, four round a cylinder
  const size_t every = n > 4 ? n / 4 : 1;
  for (size_t i = 0; i < n; i += every) d += "M" + foot[i] + " L" + top[i] + " ";
  if (!d.empty()) d.pop_back();
  return d;
}

}  // namespace fs::ed
