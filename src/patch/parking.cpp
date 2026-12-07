// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/parking.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"

namespace fs::patch {

namespace {

constexpr double PI_ = 3.141592653589793;

/** a number from a text and a counter, the same everywhere (FNV-1a), in [0, 1) */
double hashShare(const std::string& p, size_t i, uint32_t salt) {
  uint32_t h = 2166136261u ^ salt;
  for (const char c : p) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
  for (int k = 0; k < 4; k++) h = (h ^ static_cast<uint8_t>((i >> (k * 8)) & 255)) * 16777619u;
  h ^= h >> 15;
  h *= 0x2c1b3c6du;
  h ^= h >> 12;
  return static_cast<double>(h % 100000u) / 100000.0;
}

/** the yaw of a car facing (fx, fz) */
double yawOf(double fx, double fz) { return std::atan2(-fx, -fz); }

bool inside(const std::vector<double>& ring, const ParkBay& b) {
  if (!pointInRing(b.x, b.z, ring)) return false;
  const std::vector<double> c = b.corners();
  for (size_t i = 0; i + 1 < c.size(); i += 2)
    if (!pointInRing(c[i], c[i + 1], ring)) return false;
  return true;
}

}  // namespace

std::vector<double> ParkBay::corners() const {
  const double fx = -std::sin(yaw), fz = -std::cos(yaw);
  const double rx = -fz, rz = fx;
  const double hl = len / 2, hw = w / 2;
  return {x + fx * hl - rx * hw, z + fz * hl - rz * hw, x + fx * hl + rx * hw, z + fz * hl + rz * hw,
          x - fx * hl + rx * hw, z - fz * hl + rz * hw, x - fx * hl - rx * hw, z - fz * hl - rz * hw};
}

bool isParking(const Json& rule) { return rule.isObject() && rule.at("parking").isObject(); }

int bayKind(const std::string& name) { return name == "bus" ? BAY_BUS : name == "disabled" ? BAY_DISABLED : BAY_CAR; }

const char* bayKindName(int kind) { return kind == BAY_BUS ? "bus" : kind == BAY_DISABLED ? "disabled" : "car"; }

std::vector<ParkBay> parkingBays(const std::vector<double>& ring, const Json& pk) {
  std::vector<ParkBay> out;
  const size_t n = ring.size() / 2;
  if (n < 3 || !pk.isObject()) return out;
  const int kind = bayKind(pk.at("kind").asStr());
  const double angle = pk.at("angle").isNumber() ? std::clamp(pk.at("angle").number, 0.0, 90.0) : 90.0;
  const bool parallel = angle < 1;
  // the way the rows run: as said, or along the longest side of the outline
  double dir = 0;
  if (pk.at("dir").isNumber()) {
    dir = pk.at("dir").number;
  } else {
    double best = -1;
    for (size_t i = 0; i < n; i++) {
      const size_t j = (i + 1) % n;
      const double dx = ring[j * 2] - ring[i * 2], dz = ring[j * 2 + 1] - ring[i * 2 + 1];
      if (std::hypot(dx, dz) > best + 1e-9) {
        best = std::hypot(dx, dz);
        dir = std::atan2(dz, dx);
      }
    }
  }
  const double ux = std::cos(dir), uz = std::sin(dir), vx = -uz, vz = ux;
  double u0 = 1e18, u1 = -1e18, v0 = 1e18, v1 = -1e18;
  for (size_t i = 0; i < n; i++) {
    const double u = ring[i * 2] * ux + ring[i * 2 + 1] * uz, v = ring[i * 2] * vx + ring[i * 2 + 1] * vz;
    u0 = std::min(u0, u);
    u1 = std::max(u1, u);
    v0 = std::min(v0, v);
    v1 = std::max(v1, v);
  }
  const auto at = [&](double u, double v, double& x, double& z) {
    x = u * ux + v * vx;
    z = u * uz + v * vz;
  };
  const double lenOf = kind == BAY_BUS ? 12.0 : parallel ? 5.75 : 5.0;
  const auto widthOf = [&](int k) { return k == BAY_CAR ? (parallel ? 2.0 : 2.5) : 3.5; };
  // --- a single bay: the outline is the bay ---
  if (pk.at("one").isBool() && pk.at("one").boolean) {
    ParkBay b;
    b.kind = kind;
    at((u0 + u1) / 2, (v0 + v1) / 2, b.x, b.z);
    const double eu = u1 - u0, ev = v1 - v0;
    b.w = std::min(eu, ev);
    b.len = std::max(eu, ev);
    // (the car faces along the longer side; it drives in from the side for a bay along a kerb – one longer than deep)
    if (eu >= ev) b.yaw = yawOf(ux, uz);
    else b.yaw = yawOf(-vx, -vz);
    b.open = b.len > 9 || b.w > 4.5 ? 0 : -1;
    out.push_back(b);
    return out;
  }
  // --- rows: one along the edge, then the aisle, then two back to back, the aisle … ---
  const double rad = angle * PI_ / 180;
  const double depthOf = parallel ? widthOf(kind) : angle > 89 ? lenOf : lenOf * std::sin(rad) + widthOf(kind) * std::cos(rad);
  const double aisle = (parallel ? 3.5 : angle > 89 ? 6.0 : 4.5) + (kind == BAY_BUS ? 1.5 : 0);
  int disabledLeft = kind == BAY_CAR && pk.at("dis").isNumber() ? std::max(0, static_cast<int>(pk.at("dis").number)) : 0;
  struct Row {
    double v = 0;
    /** +1: its aisle lies towards larger v */
    int open = 1;
  };
  std::vector<Row> rows;
  double v = v0;
  if (v + depthOf <= v1) rows.push_back({v, 1});
  v += depthOf + aisle;
  while (v + depthOf <= v1 + 1e-9 && rows.size() < 400) {
    rows.push_back({v, -1});
    if (v + 2 * depthOf <= v1 + 1e-9) rows.push_back({v + depthOf, 1});
    v += 2 * depthOf + aisle;
  }
  for (const Row& r : rows) {
    double u = u0 + 0.3;
    while (u < u1 && out.size() < 4000) {
      ParkBay b;
      b.kind = disabledLeft > 0 ? BAY_DISABLED : kind;
      b.w = widthOf(b.kind);
      b.len = lenOf;
      double pitch, fu, fv;
      if (parallel) {
        // (one behind the other along the row; the car faces along it, it is driven into from the aisle's side)
        pitch = lenOf + 0.25;
        fu = 1;
        fv = 0;
        b.open = 0;
      } else if (angle > 89) {
        pitch = b.w;
        fu = 0;
        fv = -r.open;
      } else {
        pitch = b.w / std::sin(rad);
        fu = std::cos(rad);
        fv = -r.open * std::sin(rad);
      }
      const double depth = parallel ? b.w : angle > 89 ? lenOf : lenOf * std::sin(rad) + b.w * std::cos(rad);
      // (the band's side away from the aisle is where the bay ends: a narrower one stands against it as well)
      const double vb = r.open > 0 ? r.v : r.v + depthOf;
      at(u + pitch / 2, vb + r.open * depth / 2, b.x, b.z);
      b.yaw = yawOf(fu * ux + fv * vx, fu * uz + fv * vz);
      if (inside(ring, b)) {
        out.push_back(b);
        if (b.kind == BAY_DISABLED) disabledLeft--;
        u += pitch;
      } else {
        // (it does not fit here: a little further on)
        u += 0.5;
      }
    }
  }
  return out;
}

bool bayTaken(const std::string& p, size_t i, const ParkBay& bay, double share) {
  // (no parked car of the game is a bus; fewer stand in the bays for the disabled)
  if (bay.kind == BAY_BUS) return false;
  if (bay.kind == BAY_DISABLED) share /= 3;
  return hashShare(p, i, 0x5eedu) < share;
}

bool parkingIntoTile(const std::string& p, const std::vector<double>& ring, const Json& pk, double cx, double cz, double size, std::vector<ParkedCar>& cars,
                     std::vector<int32_t>& carIds, std::vector<SignPost>& signs, const std::function<double(double x, double z)>& ground) {
  if (ring.size() < 6) return false;
  const double half = size / 2;
  double x0 = ring[0], x1 = ring[0], z0 = ring[1], z1 = ring[1];
  for (size_t i = 0; i + 1 < ring.size(); i += 2) {
    x0 = std::min(x0, ring[i]);
    x1 = std::max(x1, ring[i]);
    z0 = std::min(z0, ring[i + 1]);
    z1 = std::max(z1, ring[i + 1]);
  }
  if (x1 < cx - half - 2 || x0 > cx + half + 2 || z1 < cz - half - 2 || z0 > cz + half + 2) return false;
  const double share = pk.at("q").isNumber() ? std::clamp(pk.at("q").number, 0.0, 1.0) : 0.6;
  const std::vector<ParkBay> bays = parkingBays(ring, pk);
  const auto here = [&](double x, double z) { return x >= cx - half && x < cx + half && z >= cz - half && z < cz + half; };
  for (size_t i = carIds.size(); i < cars.size(); i++) carIds.push_back(static_cast<int32_t>(i));
  for (size_t i = 0; i < bays.size(); i++) {
    const ParkBay& b = bays[i];
    if (here(b.x, b.z) && bayTaken(p, i, b, share)) {
      ParkedCar c;
      c.x = std::round(b.x * 100) / 100;
      c.z = std::round(b.z * 100) / 100;
      const double y = ground ? ground(b.x, b.z) : 0;
      c.y = y == y ? y : 0;
      c.yaw = b.yaw;
      c.model = static_cast<int>(hashShare(p, i, 0xca5u) * PARKED_MODEL_COUNT) % PARKED_MODEL_COUNT;
      c.colour = static_cast<int>(hashShare(p, i, 0xc010u) * PARKED_COLOUR_COUNT) % PARKED_COLOUR_COUNT;
      cars.push_back(c);
      carIds.push_back(ED_PARKING);
    }
    if (b.kind == BAY_CAR) continue;
    // the sign of a disabled or bus bay: behind it, facing whoever comes to park (not where another bay is)
    const double fx = -std::sin(b.yaw), fz = -std::cos(b.yaw);
    double sx, sz;
    if (b.open == 0) {
      // (a bay along the row: beside it, on the side away from the aisle – its right as the car faces)
      sx = b.x - fz * (b.w / 2 + 0.3);
      sz = b.z + fx * (b.w / 2 + 0.3);
    } else {
      sx = b.x + fx * (b.len / 2 + 0.3);
      sz = b.z + fz * (b.len / 2 + 0.3);
    }
    if (!here(sx, sz)) continue;
    bool free = true;
    for (size_t k = 0; k < bays.size() && free; k++)
      if (k != i && std::abs(bays[k].x - sx) < 15 && std::abs(bays[k].z - sz) < 15 && pointInRing(sx, sz, bays[k].corners())) free = false;
    if (!free) continue;
    SignPost s;
    s.x = std::round(sx * 100) / 100;
    s.z = std::round(sz * 100) / 100;
    const double y = ground ? ground(sx, sz) : 0;
    s.y = y == y ? y : 0;
    s.yaw = b.open == 0 ? yawOf(fz, -fx) : b.yaw + PI_;
    s.s = {"314", b.kind == BAY_BUS ? "1010-57" : "1044-10"};
    s.h = 2.0;
    s.ed = ED_PARKING;
    signs.push_back(std::move(s));
  }
  return true;
}

}  // namespace fs::patch
