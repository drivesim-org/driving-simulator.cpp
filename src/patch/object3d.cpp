// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/object3d.h"

#include <algorithm>
#include <cmath>

#include "patch/garage.h"
#include "patch/placedped.h"  // (2.6 lane g)
#include "patch/placedveh.h"  // (3.0.0 Pillar 2)
#include "world/assets.h"

namespace fs::patch {

namespace {

double dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }

}  // namespace

double ObjectBox::reach(const Vec3& dir) const { return h[0] * std::abs(dot(axis[0], dir)) + h[1] * std::abs(dot(axis[1], dir)) + h[2] * std::abs(dot(axis[2], dir)); }
double ObjectBox::lo() const { return c[1] - reach({0, 1, 0}); }
double ObjectBox::hi() const { return c[1] + reach({0, 1, 0}); }

std::array<Vec3, 3> objectAxes(double yaw, double pitch, double roll) {
  // R = Ry(yaw) · Rx(pitch) · Rz(roll) – the engine's Euler order YXZ; the columns are the thing's own axes
  const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch), cr = std::cos(roll), sr = std::sin(roll);
  // Rx · Rz
  const double m[3][3] = {{cr, -sr, 0}, {cp * sr, cp * cr, -sp}, {sp * sr, sp * cr, cp}};
  // Ry · (Rx · Rz): row 0 = cy·m0 + sy·m2, row 1 = m1, row 2 = −sy·m0 + cy·m2
  double r[3][3];
  for (int j = 0; j < 3; j++) {
    r[0][j] = cy * m[0][j] + sy * m[2][j];
    r[1][j] = m[1][j];
    r[2][j] = -sy * m[0][j] + cy * m[2][j];
  }
  return {Vec3{r[0][0], r[1][0], r[2][0]}, Vec3{r[0][1], r[1][1], r[2][1]}, Vec3{r[0][2], r[1][2], r[2][2]}};
}

std::array<double, 6> objectBounds(const TileObject& o, const std::array<double, 6>* fallback) {
  // --- 2.6 lane g --- (a garage fills the box its record says: patch/garage.h)
  if (isGarage(o) && !hasModel(o)) return garageBounds(garageFrom(o.p));
  if (isPlacedPed(o) && !hasModel(o)) return placedPedBounds(placedPedFrom(o.p));
  if (isPlacedVeh(o) && !hasModel(o)) return placedVehBounds(placedVehFrom(o.p));
  // --- 2.6 lane g: end ---
  if (fallback && !hasModel(o)) return *fallback;
  if (hasModel(o)) {
    const AssetMeta* m = o.a ? Assets::get().meta(*o.a) : nullptr;
    if (m && m->kind == "model") return m->box;
    // (a model not known here: the stand-in, a metre each way on the ground)
    return {-0.5, 0, -0.5, 0.5, 1, 0.5};
  }
  return {-0.25, 0, -0.25, 0.25, 1, 0.25};
}

Vec3 objectPoint(const TileObject& o, const Vec3& own) {
  const std::array<double, 3> s = objectScale(o);
  const std::array<Vec3, 3> ax = objectAxes(o.yaw.value_or(0), o.pitch.value_or(0), o.roll.value_or(0));
  Vec3 p{o.x, objectY(o), o.z};
  for (int i = 0; i < 3; i++)
    for (int k = 0; k < 3; k++) p[static_cast<size_t>(k)] += ax[static_cast<size_t>(i)][static_cast<size_t>(k)] * own[static_cast<size_t>(i)] * s[static_cast<size_t>(i)];
  return p;
}

ObjectBox objectBox(const TileObject& o, const std::array<double, 6>* fallback, const std::array<double, 6>* bounds) {
  const std::array<double, 6> b = bounds ? *bounds : objectBounds(o, fallback);
  const std::array<double, 3> s = objectScale(o);
  ObjectBox box;
  box.axis = objectAxes(o.yaw.value_or(0), o.pitch.value_or(0), o.roll.value_or(0));
  for (size_t i = 0; i < 3; i++) box.h[i] = std::max(0.0, (b[i + 3] - b[i]) / 2 * s[i]);
  box.c = objectPoint(o, {(b[0] + b[3]) / 2, (b[1] + b[4]) / 2, (b[2] + b[5]) / 2});
  return box;
}

bool boxesTooNear(const ObjectBox& a, const ObjectBox& b, const Vec3& clear) {
  const Vec3 d{b.c[0] - a.c[0], b.c[1] - a.c[1], b.c[2] - a.c[2]};
  // (the clearance along an axis: how much of the world's x / y / z clearances lies along it)
  const auto gap = [&](const Vec3& l) { return std::abs(l[0]) * clear[0] + std::abs(l[1]) * clear[1] + std::abs(l[2]) * clear[2]; };
  const auto apart = [&](Vec3 l) {
    const double len = std::sqrt(dot(l, l));
    if (len < 1e-9) return false;
    for (double& v : l) v /= len;
    return std::abs(dot(d, l)) >= a.reach(l) + b.reach(l) + gap(l) - 1e-9;
  };
  for (size_t i = 0; i < 3; i++)
    if (apart(a.axis[i]) || apart(b.axis[i])) return false;
  // (the world's own axes: the clearances are said along them)
  if (apart({1, 0, 0}) || apart({0, 1, 0}) || apart({0, 0, 1})) return false;
  for (size_t i = 0; i < 3; i++)
    for (size_t j = 0; j < 3; j++)
      if (apart(cross(a.axis[i], b.axis[j]))) return false;
  return true;
}

double rayBox(const Vec3& origin, const Vec3& dir, const ObjectBox& box) {
  const Vec3 rel{origin[0] - box.c[0], origin[1] - box.c[1], origin[2] - box.c[2]};
  double t0 = 0, t1 = 1e300;
  for (size_t i = 0; i < 3; i++) {
    const double o = dot(rel, box.axis[i]), d = dot(dir, box.axis[i]);
    if (std::abs(d) < 1e-12) {
      if (std::abs(o) > box.h[i]) return -1;
      continue;
    }
    double a = (-box.h[i] - o) / d, b = (box.h[i] - o) / d;
    if (a > b) std::swap(a, b);
    t0 = std::max(t0, a);
    t1 = std::min(t1, b);
    if (t0 > t1) return -1;
  }
  return t0;
}

}  // namespace fs::patch
