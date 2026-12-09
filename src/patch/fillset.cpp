// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/fillset.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/geom.h"

namespace fs::patch {

namespace {

double r2(double v) { return std::round(v * 100) / 100; }
double r4(double v) { return std::round(v * 10000) / 10000; }

Json numbers(std::initializer_list<double> list) {
  Json a = Json::makeArray();
  for (const double v : list) a.push(Json(v));
  return a;
}

double numAt(const Json& a, size_t i, double otherwise) { return a.isArray() && i < a.array.size() && a.array[i].isNumber() ? a.array[i].number : otherwise; }

/** the eight corners of a box */
std::array<Vec3, 8> corners(const ObjectBox& b) {
  std::array<Vec3, 8> out{};
  size_t n = 0;
  for (const double sx : {-1.0, 1.0})
    for (const double sy : {-1.0, 1.0})
      for (const double sz : {-1.0, 1.0}) {
        Vec3 p = b.c;
        for (size_t k = 0; k < 3; k++) p[k] += b.axis[0][k] * b.h[0] * sx + b.axis[1][k] * b.h[1] * sy + b.axis[2][k] * b.h[2] * sz;
        out[n++] = p;
      }
  return out;
}

/** is every corner of the box inside the outline, `gap` from its edge? */
bool insideOutline(const ObjectBox& b, const std::vector<double>& ring, double gap) {
  for (const Vec3& p : corners(b)) {
    if (!pointInRing(p[0], p[2], ring)) return false;
    if (gap <= 0) continue;
    for (size_t i = 0; i + 1 < ring.size(); i += 2) {
      const size_t j = (i + 2) % ring.size();
      const double t = projectOnSegment(p[0], p[2], ring[i], ring[i + 1], ring[j], ring[j + 1]);
      if (std::hypot(p[0] - (ring[i] + (ring[j] - ring[i]) * t), p[2] - (ring[i + 1] + (ring[j + 1] - ring[i + 1]) * t)) < gap - 1e-6) return false;
    }
  }
  return true;
}

/** does the place (x, z) lie over the box, seen from above? */
bool over(const ObjectBox& plan, double x, double z) {
  const double dx = x - plan.c[0], dz = z - plan.c[2];
  return std::abs(dx * plan.axis[0][0] + dz * plan.axis[0][2]) <= plan.h[0] && std::abs(dx * plan.axis[2][0] + dz * plan.axis[2][2]) <= plan.h[2];
}

}  // namespace

ObjectBox planBox(const ObjectBox& b) {
  ObjectBox out;
  double ux = b.axis[0][0], uz = b.axis[0][2];
  const double len = std::hypot(ux, uz);
  if (len < 1e-6) {
    ux = 1;
    uz = 0;
  } else {
    ux /= len;
    uz /= len;
  }
  out.axis = {Vec3{ux, 0, uz}, Vec3{0, 1, 0}, Vec3{-uz, 0, ux}};
  out.h = {b.reach(out.axis[0]), 1e5, b.reach(out.axis[2])};
  out.c = {b.c[0], 0, b.c[2]};
  return out;
}

Op fillOp(const FillSet& f, const std::string& id) {
  Op o;
  o.op = "fill";
  o.id = id;
  o.k = "object";
  for (const double v : f.outline) o.p.push_back(r2(v));
  Json v = Json::makeObject();
  double cx = 0, cz = 0;
  const size_t n = f.outline.size() / 2;
  for (size_t i = 0; i < n; i++) {
    cx += f.outline[i * 2];
    cz += f.outline[i * 2 + 1];
  }
  v.set("x", Json(r2(n ? cx / static_cast<double>(n) : 0)));
  v.set("z", Json(r2(n ? cz / static_cast<double>(n) : 0)));
  if (f.y == f.y) v.set("y", Json(r2(f.y)));
  if (f.h > 0) v.set("h", Json(r2(f.h)));
  Json set = Json::makeArray();
  for (const FillItem& it : f.items) {
    Json one = Json::makeObject();
    one.set("a", Json(it.a));
    if (std::abs(it.w - 1) > 1e-9) one.set("w", Json(r2(it.w)));
    Json b = Json::makeArray();
    for (const double c : it.box) b.push(Json(std::round(c * 1000) / 1000));
    one.set("b", std::move(b));
    set.push(std::move(one));
  }
  v.set("set", std::move(set));
  v.set("n", Json(f.count));
  v.set("seed", Json(static_cast<double>(f.seed)));
  v.set("yaw", numbers({r4(f.yaw0), r4(f.yaw1)}));
  if (f.tilt > 0) v.set("tilt", Json(r4(f.tilt)));
  v.set("s", numbers({r2(f.s0), r2(f.s1)}));
  v.set("on", Json(f.on));
  v.set("gap", Json(r2(f.gap)));
  if (!f.obstacles.empty()) {
    Json ob = Json::makeArray();
    for (const ObjectBox& b : f.obstacles) {
      const ObjectBox p = planBox(b);
      // (as an upright box: its middle, half its sizes along its own level axes, its turn)
      ob.push(numbers({r2(b.c[0]), r2((b.lo() + b.hi()) / 2), r2(b.c[2]), r2(p.h[0]), r2((b.hi() - b.lo()) / 2), r2(p.h[2]), r4(std::atan2(-p.axis[0][2], p.axis[0][0]))}));
    }
    v.set("ob", std::move(ob));
  }
  o.v = std::move(v);
  return o;
}

bool fillFrom(const Op& o, FillSet& out) {
  out = FillSet();
  if (o.op != "fill" || !o.v.isObject() || o.p.size() < 6) return false;
  out.outline = o.p;
  const Json& v = o.v;
  if (v.at("y").isNumber()) out.y = v.at("y").number;
  if (v.at("h").isNumber()) out.h = std::max(0.0, v.at("h").number);
  if (v.at("set").isArray())
    for (const Json& one : v.at("set").array) {
      FillItem it;
      it.a = one.at("a").asStr();
      if (it.a.empty()) continue;
      if (one.at("w").isNumber()) it.w = std::clamp(one.at("w").number, 0.0, 100.0);
      const Json& b = one.at("b");
      if (b.isArray() && b.array.size() == 6)
        for (size_t i = 0; i < 6; i++) it.box[i] = numAt(b, i, it.box[i]);
      if (!(it.box[3] > it.box[0]) || !(it.box[4] > it.box[1]) || !(it.box[5] > it.box[2])) continue;
      out.items.push_back(std::move(it));
    }
  if (out.items.empty()) return false;
  if (v.at("n").isNumber()) out.count = std::clamp(static_cast<int>(std::lround(v.at("n").number)), 0, FILL_MAX);
  if (v.at("seed").isNumber()) out.seed = static_cast<uint32_t>(std::fmod(std::abs(v.at("seed").number), 4294967296.0));
  out.yaw0 = numAt(v.at("yaw"), 0, 0);
  out.yaw1 = numAt(v.at("yaw"), 1, 6.2832);
  if (v.at("tilt").isNumber()) out.tilt = std::clamp(v.at("tilt").number, 0.0, 1.5708);
  out.s0 = std::clamp(numAt(v.at("s"), 0, 1), 0.05, 50.0);
  out.s1 = std::clamp(numAt(v.at("s"), 1, out.s0), out.s0, 50.0);
  const std::string on = v.at("on").asStr();
  out.on = on == "stack" || on == "tops" ? on : "floor";
  if (v.at("gap").isNumber()) out.gap = std::clamp(v.at("gap").number, 0.0, 20.0);
  if (v.at("ob").isArray())
    for (const Json& b : v.at("ob").array) {
      if (!b.isArray() || b.array.size() < 7) continue;
      ObjectBox box;
      box.c = {numAt(b, 0, 0), numAt(b, 1, 0), numAt(b, 2, 0)};
      box.h = {std::max(0.0, numAt(b, 3, 0)), std::max(0.0, numAt(b, 4, 0)), std::max(0.0, numAt(b, 5, 0))};
      box.axis = objectAxes(numAt(b, 6, 0));
      out.obstacles.push_back(box);
    }
  return true;
}

ObjectBox fillBox(const FillSet& f, const TileObject& o) {
  for (const FillItem& it : f.items)
    if (o.a && *o.a == it.a) return objectBox(o, nullptr, &it.box);
  return objectBox(o);
}

std::vector<TileObject> expandFill(const FillSet& f, const std::string& p, const std::function<double(double x, double z)>& ground) {
  std::vector<TileObject> out;
  if (f.items.empty() || f.outline.size() < 6 || f.count <= 0) return out;
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  for (size_t i = 0; i + 1 < f.outline.size(); i += 2) {
    x0 = std::min(x0, f.outline[i]);
    x1 = std::max(x1, f.outline[i]);
    z0 = std::min(z0, f.outline[i + 1]);
    z1 = std::max(z1, f.outline[i + 1]);
  }
  double weights = 0;
  for (const FillItem& it : f.items) weights += std::max(0.0, it.w);
  if (weights <= 0) return out;
  const int count = std::min(f.count, FILL_MAX);
  // what is there: the obstacles first, then what the filling put down – each as its box and its box seen from above
  struct There {
    ObjectBox box, plan;
    bool obstacle = false;
    /** the ball round it, and the circle round it seen from above: what is farther away than both reach is not looked at closer */
    double ball = 0, disc = 0;
  };
  const auto thereOf = [](const ObjectBox& b, const ObjectBox& plan, bool obstacle) {
    return There{b, plan, obstacle, std::sqrt(b.h[0] * b.h[0] + b.h[1] * b.h[1] + b.h[2] * b.h[2]), std::hypot(plan.h[0], plan.h[2])};
  };
  std::vector<There> there;
  for (const ObjectBox& b : f.obstacles) there.push_back(thereOf(b, planBox(b), true));
  const Vec3 clear{f.gap, 0, f.gap};
  Rng rng(f.seed ? f.seed : 1);
  const bool stack = f.on == "stack", tops = f.on == "tops";
  const double reach = f.gap * 1.5 + 1e-6;
  for (int tries = std::min(200000, count * 400); tries > 0 && static_cast<int>(out.size()) < count; tries--) {
    // (always the same draws a try, whatever becomes of it: the next try does not depend on why this one failed)
    const double pick = rng() * weights, rx = rng(), rz = rng(), ryaw = rng(), rs = rng(), rp = rng(), rr = rng();
    const FillItem* item = &f.items.back();
    double sum = 0;
    for (const FillItem& it : f.items) {
      sum += std::max(0.0, it.w);
      if (pick < sum) {
        item = &it;
        break;
      }
    }
    TileObject o;
    o.k = "model";
    o.a = item->a;
    o.x = r2(x0 + rx * (x1 - x0));
    o.z = r2(z0 + rz * (z1 - z0));
    o.yaw = r4(f.yaw0 + ryaw * (f.yaw1 - f.yaw0));
    const double s = r2(f.s0 + rs * (f.s1 - f.s0));
    if (std::abs(s - 1) > 0.004) o.s = s;
    if (f.tilt > 0) {
      o.pitch = r4((rp * 2 - 1) * f.tilt);
      o.roll = r4((rr * 2 - 1) * f.tilt);
    }
    double floor = f.y;
    if (floor != floor) floor = ground ? ground(o.x, o.z) : std::numeric_limits<double>::quiet_NaN();
    if (floor != floor) continue;
    o.y = r2(floor);
    ObjectBox box = objectBox(o, nullptr, &item->box);
    if (!insideOutline(box, f.outline, f.gap)) continue;
    // where it comes to rest: on the floor, or on the highest thing it stands over
    const ObjectBox plan = planBox(box);
    const double disc = std::hypot(plan.h[0], plan.h[2]);
    double base = o.y;
    bool carried = !tops, free = true;
    for (const There& t : there) {
      if (std::hypot(plan.c[0] - t.plan.c[0], plan.c[2] - t.plan.c[2]) > disc + t.disc + reach) continue;
      if (!boxesTooNear(plan, t.plan, clear)) continue;
      if (!stack && !(tops && t.obstacle)) {
        free = false;
        break;
      }
      // (stacked: only onto something its middle lies over – nothing hangs in the air beside its support)
      if (t.box.hi() > base) {
        base = t.box.hi();
        carried = over(t.plan, o.x, o.z);
      }
    }
    if (!free || !carried) continue;
    // (lifted so that its lowest point lies on what carries it)
    const double lift = std::ceil((base - box.lo()) * 100 - 1e-6) / 100;
    if (std::abs(lift) > 0.004) o.dy = lift;
    box = objectBox(o, nullptr, &item->box);
    if (f.h > 0 && box.hi() > f.y + f.h - f.gap && f.y == f.y) continue;
    bool near = false;
    const There now = thereOf(box, planBox(box), false);
    for (const There& t : there) {
      if (std::hypot(box.c[0] - t.box.c[0], box.c[1] - t.box.c[1], box.c[2] - t.box.c[2]) > now.ball + t.ball + reach) continue;
      if (boxesTooNear(box, t.box, clear)) {
        near = true;
        break;
      }
    }
    if (near) continue;
    o.f = p;
    there.push_back(now);
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::patch
