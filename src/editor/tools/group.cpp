// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/group.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "core/geom.h"
#include "editor/tools/attach.h"
#include "editor/tools/building.h"
#include "editor/tools/collision.h"
#include "editor/tools/object.h"
#include "editor/tools/place3d.h"
#include "spatial/grid.h"

namespace fs::ed {

namespace {

const double GROUP_PI = 3.14159265358979323846;

double round2(double v) { return std::round(v * 100) / 100; }

std::string tileOf(double x, double z) { return tileKey(gridIndex(x, TILE), gridIndex(z, TILE)); }

bool placedThing(const Thing& t) { return t.kind == "sign" || t.kind == "object" || t.kind == "tree" || t.kind == "parked"; }

/** the things a step of several can move: placed things, the patches' collision shapes, buildings */
bool movable(const Thing& t) { return t.editable() && (placedThing(t) || t.kind == "collider" || t.kind == "building"); }

/** where a thing counts as being, for the middle of several: a building at its outline's middle */
std::array<double, 2> placeOf(const Thing& t) {
  if (t.kind == "building" && t.record.at("x").isNumber() && t.record.at("z").isNumber()) return {t.record.at("x").number, t.record.at("z").number};
  return {t.x, t.z};
}

/**
 * The operations that put a thing elsewhere: `map` takes a place (x, z) to its new one, `turn` (radians) is added to
 * its yaw; `more`: other members for an object (dy, s …).  A thing fixed to something stands free unless what it is
 * fixed to goes too (`together`).
 */
std::vector<patch::Op> movedOps(Editor& ed, const Thing& t, const std::function<std::array<double, 2>(double x, double z)>& map, double turn, Json more, bool together) {
  std::vector<patch::Op> out;
  if (placedThing(t)) {
    const std::array<double, 2> to = map(t.x, t.z);
    if (!more.isObject()) more = Json::makeObject();
    more.set("x", Json(to[0]));
    more.set("z", Json(to[1]));
    if (std::abs(turn) > 1e-9 && t.kind != "tree") more.set("yaw", Json((t.record.at("yaw").isNumber() ? t.record.at("yaw").number : 0) + turn));
    if (t.record.at("on").isObject() && !together) more.set("on", Json());
    return placeOps(ed, t, more);
  }
  if (t.kind == "collider") {
    const std::array<double, 2> to = map(t.x, t.z);
    const double x = round2(to[0]), z = round2(to[1]);
    // (a shape stays in its tile: one that would leave it is not moved)
    if (tileOf(x, z) != tileOf(t.x, t.z)) return out;
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    const auto put = [&](const char* key, double value) {
      if (t.record.at(key).isNumber() && std::abs(t.record.at(key).number - value) < 1e-9) return;
      o.v.set(key, Json(value));
      o.was.set(key, t.record.at(key));
    };
    put("x", x);
    put("z", z);
    if (std::abs(turn) > 1e-9) put("yaw", std::round(((t.record.at("yaw").isNumber() ? t.record.at("yaw").number : 0) + turn) * 10000) / 10000);
    if (!o.v.object.empty()) out.push_back(std::move(o));
    return out;
  }
  if (t.kind == "building") {
    const std::optional<BuildingSpec> spec = buildingSpecOf(ed.world(), t.ref);
    if (!spec || spec->p.size() < 6) return out;
    BuildingSpec next = *spec;
    for (size_t i = 0; i + 1 < next.p.size(); i += 2) {
      const std::array<double, 2> to = map(next.p[i], next.p[i + 1]);
      next.p[i] = round2(to[0]);
      next.p[i + 1] = round2(to[1]);
    }
    if (next.p == spec->p) return out;
    // (as the first change of a building does: the whole building is said, so the patch does not depend on the measuring)
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = specRecord(next);
    o.was = specRecord(*spec);
    out.push_back(std::move(o));
  }
  return out;
}

bool applyMoved(Editor& ed, const std::vector<Thing>& things, const char* label, const std::function<std::array<double, 2>(double x, double z)>& map, double turn,
                const std::function<Json(const Thing&)>& more) {
  Step step;
  step.label = label;
  size_t n = 0;
  for (const Thing& t : things) {
    if (!movable(t) || step.ops.size() + 2 > BULK_MAX) continue;
    // (what it is fixed to goes too: it stays fixed – the follower finds it where it belongs anyway)
    bool together = false;
    if (t.record.at("on").isObject()) {
      const patch::Ref b = patch::refFromJson(t.record.at("on").at("b"));
      together = std::any_of(things.begin(), things.end(), [&](const Thing& o) { return patch::sameThing(o.ref, b); });
    }
    std::vector<patch::Op> ops = movedOps(ed, t, map, turn, more ? more(t) : Json(), together);
    if (ops.empty()) continue;
    n++;
    for (patch::Op& o : ops) step.ops.push_back(std::move(o));
  }
  if (step.ops.empty()) return false;
  step.what = std::to_string(n);
  const bool ok = ed.apply(std::move(step));
  if (ok) refreshChosen(ed);
  return ok;
}

}  // namespace

std::array<double, 3> middleOf(const std::vector<Thing>& things) {
  std::array<double, 3> c{0, 0, 0};
  size_t n = 0;
  for (const Thing& t : things) {
    if (!movable(t)) continue;
    const std::array<double, 2> at = placeOf(t);
    c[0] += at[0];
    c[1] += t.y + (t.record.at("dy").isNumber() ? t.record.at("dy").number : 0);
    c[2] += at[1];
    n++;
  }
  if (n)
    for (double& v : c) v /= static_cast<double>(n);
  return c;
}

bool offsetThings(Editor& ed, const std::vector<Thing>& things, double dx, double dy, double dz) {
  if (std::hypot(dx, dz) < 0.005 && std::abs(dy) < 0.0005) return false;
  return applyMoved(
      ed, things, "ed.p26.step.together", [&](double x, double z) { return std::array<double, 2>{x + dx, z + dz}; }, 0, [&](const Thing& t) {
        Json more = Json::makeObject();
        if (t.kind == "object" && std::abs(dy) >= 0.0005) {
          const double to = (t.record.at("dy").isNumber() ? t.record.at("dy").number : 0) + dy;
          more.set("dy", std::abs(to) < 5e-4 ? Json() : Json(to));
        }
        return more;
      });
}

bool turnThings(Editor& ed, const std::vector<Thing>& things, double degrees) {
  if (std::abs(degrees) < 1e-6) return false;
  const std::array<double, 3> c = middleOf(things);
  const double a = degrees * GROUP_PI / 180, cs = std::cos(a), sn = std::sin(a);
  // (anticlockwise seen from above – x east, z south –, as a building is turned and as a yaw counts)
  return applyMoved(
      ed, things, "ed.p26.step.together",
      [&](double x, double z) {
        const double rx = x - c[0], rz = z - c[2];
        return std::array<double, 2>{c[0] + rx * cs + rz * sn, c[2] - rx * sn + rz * cs};
      },
      a, nullptr);
}

bool scaleThings(Editor& ed, const std::vector<Thing>& things, double factor) {
  if (!(factor > 0) || std::abs(factor - 1) < 1e-6) return false;
  const std::array<double, 3> c = middleOf(things);
  return applyMoved(
      ed, things, "ed.p26.step.together", [&](double x, double z) { return std::array<double, 2>{c[0] + (x - c[0]) * factor, c[2] + (z - c[2]) * factor}; }, 0, [&](const Thing& t) {
        Json more = Json::makeObject();
        if (t.kind != "object") return more;
        // (a model grows; a thing of the game's own shapes keeps its size unless it was sized already)
        const bool model = t.record.at("a").isString() || t.record.at("k").asStr() == "model";
        const double s = t.record.at("s").isNumber() && t.record.at("s").number > 0 ? t.record.at("s").number : 1;
        if (model || t.record.at("s").isNumber()) more.set("s", Json(std::clamp(s * factor, 0.05, 50.0)));
        if (t.record.at("dy").isNumber()) more.set("dy", Json(t.record.at("dy").number * factor));
        return more;
      });
}

std::string groupOf(const Thing& t) { return t.kind == "object" && t.record.at("g").isString() ? t.record.at("g").str : std::string(); }

std::vector<Thing> groupMembers(const PickWorld& w, const std::string& name) {
  std::vector<Thing> out;
  if (!w.tiles || name.empty()) return out;
  for (auto& entry : w.tiles->tiles) {
    const LoadedTile& tile = *entry.second;
    for (size_t i = 0; i < tile.header.objects.size(); i++) {
      if (tile.header.objects[i].g.value_or("") != name) continue;
      Thing t = objectThing(tile, i, w.patches);
      if (t.editable()) out.push_back(std::move(t));
    }
  }
  return out;
}

std::string freeGroupName(const PickWorld& w, const std::string& word) {
  std::set<std::string> have;
  if (w.tiles)
    for (auto& entry : w.tiles->tiles)
      for (const TileObject& o : entry.second->header.objects)
        if (o.g) have.insert(*o.g);
  for (int n = 1;; n++) {
    const std::string name = word + " " + std::to_string(n);
    if (!have.count(name)) return name;
  }
}

bool nameGroup(Editor& ed, const std::vector<Thing>& things, const std::string& name) {
  Step step;
  step.label = name.empty() ? "ed.p26.step.ungroup" : "ed.p26.step.group";
  for (const Thing& t : things) {
    if (!t.editable() || t.kind != "object" || groupOf(t) == name) continue;
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = Json::makeObject();
    o.v.set("g", name.empty() ? Json() : Json(name.substr(0, 60)));
    o.was = Json::makeObject();
    o.was.set("g", t.record.at("g"));
    step.ops.push_back(std::move(o));
  }
  if (step.ops.empty()) return false;
  step.what = name.empty() ? std::to_string(step.ops.size()) : name;
  const bool ok = ed.apply(std::move(step));
  if (ok) refreshChosen(ed);
  return ok;
}

bool selectGroup(Editor& ed) {
  if (!ed.selected || !ed.others.empty()) return false;
  const std::string name = groupOf(*ed.selected);
  if (name.empty()) return false;
  const Thing first = *ed.selected;
  std::vector<Thing> rest;
  for (Thing& t : groupMembers(ed.world(), name))
    if (!patch::sameThing(t.ref, first.ref)) rest.push_back(std::move(t));
  if (rest.empty()) return false;
  ed.others = std::move(rest);
  if (ed.onChange) ed.onChange();
  return true;
}

std::vector<Thing> solidsInside(const PickWorld& w, double x, double z, double radius, const std::function<bool(double x, double y, double z)>& inside, size_t max) {
  std::vector<Thing> out;
  if (!w.tiles || !inside) return out;
  // the buildings by their middles (thingsNear knows which stand now)
  PickFilter f;
  f.signs = f.objects = f.trees = f.cars = f.roads = false;
  for (Thing& t : thingsNear(w, f, x, z, radius, 400)) {
    if (out.size() >= max) break;
    const std::array<double, 2> at = placeOf(t);
    if (t.kind == "building" && inside(at[0], t.y, at[1])) out.push_back(std::move(t));
  }
  // the patches' own boxes and posts
  if (w.patches)
    for (auto& entry : w.tiles->tiles) {
      const patch::TileCollision* c = w.patches->collision(entry.first);
      if (!c) continue;
      for (const patch::CollShape& s : c->shapes)
        if (out.size() < max && std::hypot(s.x - x, s.z - z) <= radius && inside(s.x, s.y, s.z)) out.push_back(shapeThing(s, entry.first));
    }
  return out;
}

std::vector<Thing> solidsInArea(const PickWorld& w, const std::vector<double>& outline, size_t max) {
  if (outline.size() < 6) return {};
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  for (size_t i = 0; i + 1 < outline.size(); i += 2) {
    x0 = std::min(x0, outline[i]);
    x1 = std::max(x1, outline[i]);
    z0 = std::min(z0, outline[i + 1]);
    z1 = std::max(z1, outline[i + 1]);
  }
  return solidsInside(w, (x0 + x1) / 2, (z0 + z1) / 2, std::hypot(x1 - x0, z1 - z0) / 2 + 1, [&](double x, double, double z) { return pointInRing(x, z, outline); }, max);
}

}  // namespace fs::ed
