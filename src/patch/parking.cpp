// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/parking.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "core/js.h"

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

/** how far a corner of a bay may lie beyond the outline: a field tapped by hand is no surveyor's (2.6, lane s) */
constexpr double SLACK = 0.35;

/** how far a place is from the outline's nearest side */
double toOutline(const std::vector<double>& ring, double x, double z) {
  double best = 1e18;
  const size_t n = ring.size() / 2;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double ax = ring[i * 2], az = ring[i * 2 + 1], bx = ring[j * 2], bz = ring[j * 2 + 1];
    const double t = projectOnSegment(x, z, ax, az, bx, bz);
    best = std::min(best, std::hypot(x - (ax + (bx - ax) * t), z - (az + (bz - az) * t)));
  }
  return best;
}

/** Does a bay lie in the outline – its middle inside, its corners inside or no more than a hand's breadth beyond a side? */
bool inside(const std::vector<double>& ring, const ParkBay& b) {
  if (!pointInRing(b.x, b.z, ring)) return false;
  const std::vector<double> c = b.corners();
  for (size_t i = 0; i + 1 < c.size(); i += 2)
    if (!pointInRing(c[i], c[i + 1], ring) && toOutline(ring, c[i], c[i + 1]) > SLACK) return false;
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
  // (2.6, lane s) the side the rows run along: a place on it (none where the rows were turned by hand)
  double edgeX = 0, edgeZ = 0;
  bool edge = false;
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
        edgeX = ring[i * 2];
        edgeZ = ring[i * 2 + 1];
        edge = true;
      }
    }
  }
  const double ux = std::cos(dir), uz = std::sin(dir);
  double vx = -uz, vz = ux;
  if (edge) {
    // (across the rows is into the field from that side: the field's middle lies on the side of larger v)
    double mx = 0, mz = 0;
    for (size_t i = 0; i < n; i++) {
      mx += ring[i * 2] / static_cast<double>(n);
      mz += ring[i * 2 + 1] / static_cast<double>(n);
    }
    if ((mx - edgeX) * vx + (mz - edgeZ) * vz < 0) {
      vx = -vx;
      vz = -vz;
    }
  }
  // (+1: larger v lies to the right of the way the rows run, seen from above with z towards the viewer)
  const double hand = ux * vz - uz * vx;
  const double edgeV = edge ? edgeX * vx + edgeZ * vz : JS_NAN;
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
  const int disabledAll = kind == BAY_CAR && pk.at("dis").isNumber() ? std::max(0, static_cast<int>(pk.at("dis").number)) : 0;
  struct Row {
    double v = 0;
    /** +1: its aisle lies towards larger v */
    int open = 1;
  };
  const double period = 2 * depthOf + aisle;
  // the bays of the rows that begin at `start` (across the rows), a row along the edge first
  const auto fill = [&](double start, int left) {
    std::vector<ParkBay> made;
    std::vector<Row> rows;
    double v = start;
    if (v + depthOf <= v1 + SLACK) rows.push_back({v, 1});
    v += depthOf + aisle;
    while (v + depthOf <= v1 + SLACK && rows.size() < 400) {
      rows.push_back({v, -1});
      if (v + 2 * depthOf <= v1 + SLACK) rows.push_back({v + depthOf, 1});
      v += period;
    }
    for (const Row& r : rows) {
      double u = u0;
      while (u < u1 && made.size() < 4000) {
        ParkBay b;
        b.kind = left > 0 ? BAY_DISABLED : kind;
        b.w = widthOf(b.kind);
        b.len = lenOf;
        double pitch, fu, fv;
        if (parallel) {
          // (one behind the other along the row; the car faces along it, it is driven into from the aisle's side)
          pitch = lenOf + 0.25;
          // (the kerb – the side away from the aisle – is on the car's right)
          fu = -r.open * hand;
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
          made.push_back(b);
          if (b.kind == BAY_DISABLED) left--;
          u += pitch;
        } else {
          // (it does not fit here: a little further on)
          u += 0.25;
        }
      }
    }
    return made;
  };
  // (2.6, lane s: the rows are fitted to the outline – the first row lies along the side the rows run by (`edgeV`), not
  //  along the box round the outline: a field whose far side is askew lost its whole first row, a small one every bay.
  //  Where the rows were turned, or that side is not the field's rim, the start that gives the most bays is taken –
  //  tried every half metre of one period, the first of equals: the same rule still gives the same bays everywhere.)
  if (edgeV == edgeV && edgeV - v0 < depthOf) out = fill(edgeV, disabledAll);
  if (out.empty() || !(edgeV == edgeV && edgeV - v0 < depthOf)) {
    const double span = std::min(period, std::max(0.0, v1 - v0));
    // (a large car park is laid from its rim as ever: the search is for fields a start decides)
    const int tries = v1 - v0 > 90 || u1 - u0 > 400 ? 1 : std::max(1, static_cast<int>(std::floor(span / 0.5)) + 1);
    for (int k = 0; k < tries; k++) {
      std::vector<ParkBay> made = fill(v0 + k * 0.5, disabledAll);
      if (made.size() > out.size()) out = std::move(made);
    }
  }
  return out;
}

std::vector<char> baysTaken(const std::string& p, const std::vector<ParkBay>& bays, double share) {
  std::vector<char> taken(bays.size(), 0);
  share = std::clamp(share, 0.0, 1.0);
  // (no parked car of the game is a bus; fewer stand in the bays for the disabled)
  for (const int kind : {BAY_CAR, BAY_DISABLED}) {
    std::vector<std::pair<double, size_t>> order;
    for (size_t i = 0; i < bays.size(); i++)
      if (bays[i].kind == kind) order.push_back({hashShare(p, i, 0x5eedu), i});
    if (order.empty()) continue;
    const double part = kind == BAY_DISABLED ? share / 3 : share;
    size_t n = static_cast<size_t>(std::lround(part * static_cast<double>(order.size())));
    // (cars were asked for: at least one stands there, however few the bays)
    if (kind == BAY_CAR && share > 0 && n == 0) n = 1;
    // (a single bay is taken or free as its share says: it may well be the one the player is to park in)
    if (order.size() == 1) n = order[0].first < part ? 1 : 0;
    std::sort(order.begin(), order.end());
    for (size_t k = 0; k < n && k < order.size(); k++) taken[order[k].second] = 1;
  }
  return taken;
}

// --- 2.6 fix: cars not in each other, nor in a tree, a bush or a thing ---
namespace {

/** a car's box on the ground, a little room round it: half its width, half its length */
constexpr double CAR_HALF_W = 0.95, CAR_HALF_L = 2.35;

/** do two cars' boxes (middles, yaws) overlap?  (separating axes: each box's two) */
bool carsOverlap(double ax, double az, double ayaw, double bx, double bz, double byaw) {
  const double dx = bx - ax, dz = bz - az;
  if (dx * dx + dz * dz > 4 * (CAR_HALF_W * CAR_HALF_W + CAR_HALF_L * CAR_HALF_L)) return false;
  const double axes[4][2] = {{std::sin(ayaw), std::cos(ayaw)}, {std::cos(ayaw), -std::sin(ayaw)}, {std::sin(byaw), std::cos(byaw)}, {std::cos(byaw), -std::sin(byaw)}};
  const auto reach = [](double yaw, double nx, double nz) {
    const double lx = std::sin(yaw), lz = std::cos(yaw), wx = std::cos(yaw), wz = -std::sin(yaw);
    return CAR_HALF_L * std::abs(lx * nx + lz * nz) + CAR_HALF_W * std::abs(wx * nx + wz * nz);
  };
  for (const auto& n : axes)
    if (std::abs(dx * n[0] + dz * n[1]) > reach(ayaw, n[0], n[1]) + reach(byaw, n[0], n[1])) return false;
  return true;
}

/** is a point within a car's box, with `room` round it? */
bool inCar(double x, double z, double yaw, double px, double pz, double room) {
  const double dx = px - x, dz = pz - z;
  const double along = dx * std::sin(yaw) + dz * std::cos(yaw), across = dx * std::cos(yaw) - dz * std::sin(yaw);
  return std::abs(along) < CAR_HALF_L + room && std::abs(across) < CAR_HALF_W + room;
}

}  // namespace

bool carBlocked(double x, double z, double yaw, const std::vector<ParkedCar>& cars, const std::vector<float>* trees, const std::vector<TileObject>* objects) {
  for (const ParkedCar& c : cars)
    if (carsOverlap(x, z, yaw, c.x, c.z, c.yaw)) return true;
  // (a tree's trunk with its crown's lowest branches, a bush: half a metre round its middle)
  if (trees)
    for (size_t i = 0; i + 4 < trees->size(); i += 5)
      if (inCar(x, z, yaw, (*trees)[i], (*trees)[i + 2], 0.5)) return true;
  // (a lamp, a bench, a bin …, a model put there – not one fixed to a wall up high)
  if (objects)
    for (const TileObject& o : *objects)
      if ((!o.on || o.on->k != "wall") && inCar(x, z, yaw, o.x, o.z, 0.3)) return true;
  return false;
}
// --- 2.6 fix: end ---

bool parkingIntoTile(const std::string& p, const std::vector<double>& ring, const Json& pk, double cx, double cz, double size, std::vector<ParkedCar>& cars,
                     std::vector<int32_t>& carIds, std::vector<SignPost>& signs, const std::function<double(double x, double z)>& ground,
                     const std::vector<float>* trees, const std::vector<TileObject>* objects) {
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
  const std::vector<char> taken = baysTaken(p, bays, share);
  const auto here = [&](double x, double z) { return x >= cx - half && x < cx + half && z >= cz - half && z < cz + half; };
  for (size_t i = carIds.size(); i < cars.size(); i++) carIds.push_back(static_cast<int32_t>(i));
  for (size_t i = 0; i < bays.size(); i++) {
    const ParkBay& b = bays[i];
    // (2.6 fix: not where it would stand in another car – of this field or of the map –, a tree, a bush or a thing)
    if (here(b.x, b.z) && taken[i] && !carBlocked(b.x, b.z, b.yaw, cars, trees, objects)) {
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
