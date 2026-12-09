// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/attach.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "editor/tools/assist.h"
#include "editor/tools/baked.h"
#include "editor/tools/facade.h"
#include "editor/tools/place3d.h"
#include "patch/format.h"
#include "world/assets.h"

namespace fs::ed {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }
double round3(double v) { return std::round(v * 1000) / 1000; }

void ringMiddle(const std::vector<double>& p, double& cx, double& cz) {
  cx = cz = 0;
  const size_t n = p.size() / 2;
  for (size_t i = 0; i < n; i++) {
    cx += p[i * 2] / static_cast<double>(n);
    cz += p[i * 2 + 1] / static_cast<double>(n);
  }
}

/** the foot of a building: the lowest ground under its corners (NaN: none of them lies in a loaded tile) */
double footOf(const PickWorld& w, const std::vector<double>& p) {
  double foot = 1e300;
  if (w.tiles)
    for (size_t i = 0; i + 1 < p.size(); i += 2) {
      const double g = w.tiles->heightAt(p[i], p[i + 1]);
      if (g == g) foot = std::min(foot, g);
    }
  return foot < 1e299 ? foot : JS_NAN;
}

/** a place on a wall of an outline: everything of `h` but the building; false: no such wall */
bool fillWall(const PickWorld& w, const BuildingSpec& spec, int wall, double u, double v, WallHit& h) {
  const size_t n = spec.p.size() / 2;
  if (n < 3 || wall < 0 || static_cast<size_t>(wall) >= n) return false;
  const size_t i = static_cast<size_t>(wall), j = (i + 1) % n;
  h.wall = wall;
  h.walls = static_cast<int>(n);
  h.ax = spec.p[i * 2];
  h.az = spec.p[i * 2 + 1];
  h.bx = spec.p[j * 2];
  h.bz = spec.p[j * 2 + 1];
  h.len = std::hypot(h.bx - h.ax, h.bz - h.az);
  if (h.len < 1e-6) return false;
  const double tx = (h.bx - h.ax) / h.len, tz = (h.bz - h.az) / h.len;
  // out of the building: the side of the wall's middle that does not lie in the outline
  h.nx = tz;
  h.nz = -tx;
  const double mx = (h.ax + h.bx) / 2, mz = (h.az + h.bz) / 2;
  if (pointInRing(mx + h.nx * 0.05, mz + h.nz * 0.05, spec.p)) {
    h.nx = -h.nx;
    h.nz = -h.nz;
  }
  h.height = spec.h;
  const double foot = footOf(w, spec.p);
  h.foot = foot == foot ? foot : h.building.y;
  h.u = std::clamp(u, 0.0, h.len);
  h.v = std::max(0.0, v);
  h.x = h.ax + tx * h.u;
  h.z = h.az + tz * h.u;
  h.y = h.foot + h.v;
  h.storeyH = 2.9;
  h.storey = std::clamp(static_cast<int>(std::floor(h.v / h.storeyH + 1e-6)), 0, std::max(0, storeysOf(spec.h) - 1));
  h.yaw = std::atan2(h.nx, h.nz);
  return true;
}

/** an object's measures for standing against a wall: its width, its height, its back and its lowest point and middle (own metres, sized) */
struct Measures {
  double width = 0, height = 0, back = 0, low = 0, midX = 0;
};
Measures measuresOf(const TileObject& o) {
  const std::array<double, 6> b = shapeBounds(o);
  const std::array<double, 3> s = objectScale(o);
  Measures m;
  m.width = (b[3] - b[0]) * s[0];
  m.height = (b[4] - b[1]) * s[1];
  m.back = b[2] * s[2];
  m.low = b[1] * s[1];
  m.midX = (b[0] + b[3]) / 2 * s[0];
  return m;
}

Json anchorJson(const std::string& k, const patch::Ref& b, int wall, double u, double v, double d) {
  Json on = Json::makeObject();
  on.set("k", Json(k));
  on.set("b", patch::refToJson(b));
  on.set("w", Json(wall));
  on.set("u", Json(round3(u)));
  on.set("v", Json(round3(v)));
  on.set("d", Json(round3(d)));
  return on;
}

/** the members that put an object on a wall at a place of it */
Json wallPose(Editor& ed, const Thing& t, const TileObject& o, const WallHit& at, double depth) {
  const Measures m = measuresOf(o);
  // its own z looks out of the wall, its own x then lies along it: (cos yaw, −sin yaw)
  const double yaw = at.yaw, ox = std::cos(yaw), oz = -std::sin(yaw);
  const double off = depth - m.back;
  const double x = round2(at.x + at.nx * off - ox * m.midX), z = round2(at.z + at.nz * off - oz * m.midX);
  const double ground = ed.standAt(x, z, t.y);
  const double base = ground == ground ? round2(ground) : (t.record.at("y").isNumber() ? t.record.at("y").number : t.y);
  Json v = Json::makeObject();
  v.set("x", Json(x));
  v.set("z", Json(z));
  v.set("yaw", Json(yaw));
  v.set("pitch", Json());
  v.set("roll", Json());
  const double dy = at.foot + at.v - m.low - base;
  v.set("dy", std::abs(dy) < 5e-4 ? Json() : Json(dy));
  v.set("on", anchorJson("wall", at.building.ref, at.wall, at.u, at.v, depth));
  return v;
}

/** … on top of a thing / on a roof: `top` the height it stands on, (cx, cz) what the offsets u, v count from */
Json topPose(Editor& ed, const Thing& t, const TileObject& o, const char* kind, const patch::Ref& under, double top, double cx, double cz, double u, double v) {
  const Measures m = measuresOf(o);
  const double x = round2(cx + u), z = round2(cz + v);
  const double ground = ed.standAt(x, z, t.y);
  const double base = ground == ground ? round2(ground) : (t.record.at("y").isNumber() ? t.record.at("y").number : t.y);
  Json j = Json::makeObject();
  j.set("x", Json(x));
  j.set("z", Json(z));
  const double dy = top - m.low - base;
  j.set("dy", std::abs(dy) < 5e-4 ? Json() : Json(dy));
  j.set("on", anchorJson(kind, under, -1, u, v, 0));
  return j;
}

/** where an object fixed to something is to be now, by its anchor (none: what it is fixed to is not there) */
std::optional<Json> poseByAnchor(Editor& ed, const Thing& t, const TileObject& o) {
  if (!o.on) return std::nullopt;
  const PickWorld w = ed.world();
  const patch::Ref b = patch::refFromJson(o.on->b);
  if (o.on->k == "wall") {
    const std::optional<WallHit> at = wallPlace(w, b, o.on->w, o.on->u, o.on->v);
    if (!at) return std::nullopt;
    return wallPose(ed, t, o, *at, o.on->d);
  }
  if (o.on->k == "roof") {
    const std::optional<BuildingSpec> spec = buildingSpecOf(w, b);
    if (!spec) return std::nullopt;
    const double foot = footOf(w, spec->p);
    if (foot != foot) return std::nullopt;
    double cx = 0, cz = 0;
    ringMiddle(spec->p, cx, cz);
    return topPose(ed, t, o, "roof", b, foot + spec->h, cx, cz, o.on->u, o.on->v);
  }
  if (o.on->k == "top") {
    const std::optional<Thing> under = findThing(b, w);
    const std::optional<patch::ObjectBox> box = under ? boxOf(*under) : std::nullopt;
    if (!box) return std::nullopt;
    return topPose(ed, t, o, "top", b, box->hi(), box->c[0], box->c[2], o.on->u, o.on->v);
  }
  return std::nullopt;
}

bool selectedObject(const Editor& ed) { return ed.selected && ed.selected->kind == "object" && ed.selected->editable(); }

}  // namespace

std::optional<std::array<double, 4>> wallRectOf(const TileObject& o) {
  if (!o.on || o.on->k != "wall" || o.on->w < 0) return std::nullopt;
  const Measures m = measuresOf(o);
  return std::array<double, 4>{o.on->u - m.width / 2, o.on->u + m.width / 2, o.on->v, o.on->v + m.height};
}

void leavingWall(Editor& ed, const Thing& t) {
  if (t.kind != "object" || !t.record.at("on").isObject()) return;
  const TileObject o = objectOf(t);
  const std::optional<std::array<double, 4>> r = wallRectOf(o);
  if (!r) return;
  const std::optional<patch::Op> back = unblankFacadeOp(ed, patch::refFromJson(o.on->b), static_cast<size_t>(o.on->w), (*r)[0], (*r)[1], (*r)[2], (*r)[3]);
  if (!back) return;
  // (beside what another tool put there for the same step)
  const std::function<void(Step&)> before = ed.nextStep;
  const patch::Op op = *back;
  ed.nextStep = [before, op](Step& step) {
    if (before) before(step);
    step.ops.push_back(op);
  };
}

std::optional<BuildingSpec> buildingSpecOf(const PickWorld& w, const patch::Ref& ref) {
  if (ref.k != "building" || !w.tiles) return std::nullopt;
  const std::vector<std::string> keys = bakedTiles(ref);
  if (keys.empty()) return std::nullopt;
  const auto it = w.tiles->tiles.find(keys[0]);
  if (it == w.tiles->tiles.end()) return std::nullopt;
  const LoadedTile& tile = *it->second;
  std::vector<Remade> remade;
  if (w.patches) remade = remadeBuildings(*w.patches, tile);
  // (a new one: by the name its patch gives it)
  if (!ref.p.empty()) {
    for (const Remade& m : remade)
      if (m.made == ref.p) return m.spec;
    return std::nullopt;
  }
  const long ring = findBuilding(tile, ref, true);
  if (ring < 0) return std::nullopt;
  for (const Remade& m : remade)
    if (m.ring == static_cast<size_t>(ring)) return m.spec;
  return measureBuilding(tile, static_cast<size_t>(ring));
}

std::optional<WallHit> wallPlace(const PickWorld& w, const patch::Ref& building, int wall, double u, double v) {
  const std::optional<BuildingSpec> spec = buildingSpecOf(w, building);
  if (!spec) return std::nullopt;
  WallHit h;
  if (std::optional<Thing> t = findThing(building, w)) h.building = std::move(*t);
  else {
    h.building.kind = "building";
    h.building.ref = building;
  }
  if (!fillWall(w, *spec, wall, u, v, h)) return std::nullopt;
  return h;
}

std::optional<WallHit> wallNear(const PickWorld& w, const Thing& building, double x, double y, double z) {
  if (building.kind != "building" || !building.editable()) return std::nullopt;
  const std::optional<BuildingSpec> spec = buildingSpecOf(w, building.ref);
  size_t wall = 0;
  double u = 0;
  if (!spec || !nearestWall(*spec, x, z, wall, u)) return std::nullopt;
  WallHit h;
  h.building = building;
  const double foot = footOf(w, spec->p);
  if (!fillWall(w, *spec, static_cast<int>(wall), u, y - (foot == foot ? foot : building.y), h)) return std::nullopt;
  return h;
}

std::optional<WallHit> pickWall(const Vector3& origin, const Vector3& dir, const PickWorld& w, double max) {
  PickFilter f;
  f.signs = f.objects = f.trees = f.roads = f.cars = false;
  const std::optional<Thing> t = pickThing(origin, dir, w, f, max);
  if (!t || t->kind != "building" || !t->editable()) return std::nullopt;
  return wallNear(w, *t, t->x, t->y, t->z);
}

std::vector<Thing> attachedTo(const PickWorld& w, const patch::Ref& ref) {
  std::vector<Thing> out;
  if (!w.tiles || ref.empty()) return out;
  for (auto& entry : w.tiles->tiles) {
    const LoadedTile& tile = *entry.second;
    for (size_t i = 0; i < tile.header.objects.size(); i++) {
      const TileObject& o = tile.header.objects[i];
      if (!o.on || !o.on->b.isObject()) continue;
      if (!patch::sameThing(patch::refFromJson(o.on->b), ref)) continue;
      Thing t = objectThing(tile, i, w.patches);
      if (t.editable()) out.push_back(std::move(t));
    }
  }
  return out;
}

WallHit snapOnWall(const PickWorld& w, WallHit hit, double width, double height, const WallSnap& snap, const patch::Ref& self) {
  const std::optional<BuildingSpec> spec = buildingSpecOf(w, hit.building.ref);
  double u = hit.u, v = hit.v;
  // the nearest of the places offered, within reach
  const auto cling = [&](double& value, const std::vector<double>& to) {
    double best = snap.reach, at = value;
    for (const double c : to)
      if (std::abs(c - value) <= best) {
        best = std::abs(c - value);
        at = c;
      }
    value = at;
  };
  std::vector<double> us, vs;
  if (snap.storeys) {
    const int storeys = spec ? std::max(1, storeysOf(spec->h)) : 1;
    for (int k = 0; k < storeys; k++) {
      vs.push_back(k * hit.storeyH);
      vs.push_back(k * hit.storeyH + 0.9);
    }
  }
  if (snap.grid && spec) {
    us.push_back(hit.len / 2);
    const WallLayout layout = wallLayout(*spec, static_cast<size_t>(hit.wall), hit.len, hit.height);
    for (const std::array<double, 4>& win : layout.w.windows) us.push_back((win[0] + win[2]) / 2);
    for (const std::array<double, 4>& door : layout.w.doors) us.push_back((door[0] + door[2]) / 2);
  }
  if (snap.others)
    for (const Thing& other : attachedTo(w, hit.building.ref)) {
      if (!self.empty() && patch::sameThing(other.ref, self)) continue;
      const TileObject o = objectOf(other);
      if (!o.on || o.on->k != "wall" || o.on->w != hit.wall) continue;
      const std::array<double, 6> b = shapeBounds(o);
      const std::array<double, 3> s = objectScale(o);
      const double ow = (b[3] - b[0]) * s[0], oh = (b[4] - b[1]) * s[1];
      // its middle (one above the other), and side by side: edge on edge
      us.push_back(o.on->u);
      us.push_back(o.on->u + ow / 2 + width / 2);
      us.push_back(o.on->u - ow / 2 - width / 2);
      // level with it: foot on foot, top on top; and standing on it
      vs.push_back(o.on->v);
      vs.push_back(o.on->v + oh - height);
      vs.push_back(o.on->v + oh);
    }
  cling(u, us);
  cling(v, vs);
  // it stays on the wall
  if (width <= hit.len) u = std::clamp(u, width / 2, hit.len - width / 2);
  v = std::max(0.0, v);
  if (height <= hit.height) v = std::min(v, hit.height - height);
  WallHit out = hit;
  if (spec) {
    Thing building = hit.building;
    if (fillWall(w, *spec, hit.wall, u, v, out)) out.building = std::move(building);
    else out = hit;
  }
  return out;
}

bool attachToWall(Editor& ed, const WallHit& at, double depth) {
  if (!selectedObject(ed) || at.wall < 0 || at.building.ref.empty()) return false;
  const Thing t = *ed.selected;
  const size_t before = ed.session.cursor;
  // (Editor::place brings back the window it hid where it was – `leavingWall`)
  if (!ed.place(wallPose(ed, t, objectOf(t), at, depth), "ed.p26.step.place")) return false;
  // the house's own window behind it is not drawn (the placing aid's switch): lane b's operation, worked out from the
  // building as it is now – a step of its own, made one with the step above (undone together)
  if (assistOf(ed).blank && ed.selected && ed.selected->kind == "object") {
    const patch::Ref self = ed.selected->ref;
    const TileObject now = objectOf(*ed.selected);
    const std::optional<std::array<double, 4>> r = wallRectOf(now);
    if (r && blankFacadeAt(ed, at.building.ref, static_cast<size_t>(at.wall), (*r)[0], (*r)[1], (*r)[2], (*r)[3])) {
      Session& s = ed.session;
      if (s.cursor == before + 2 && s.steps.size() == s.cursor) {
        Step blank = std::move(s.steps.back());
        s.steps.pop_back();
        Step& made = s.steps.back();
        made.ops.insert(made.ops.end(), blank.ops.begin(), blank.ops.end());
        s.cursor = s.steps.size();
        s.save();
      }
      ed.others.clear();
      ed.select(findThing(self, ed.world()));
    }
  }
  return true;
}

bool attachToWallSnapped(Editor& ed, const WallHit& at, double depth, const WallSnap& snap) {
  if (!selectedObject(ed)) return false;
  const Measures m = measuresOf(objectOf(*ed.selected));
  // (the place tapped is where its middle goes: its lowest point half its height below)
  WallHit want = at;
  want.v = std::max(0.0, at.v - m.height / 2);
  return attachToWall(ed, snapOnWall(ed.world(), want, m.width, m.height, snap, ed.selected->ref), depth);
}

namespace {

/** a thing's record with other members of its place, as the object it would be (`y`: the ground at its place then) */
TileObject withMembers(Editor& ed, const Thing& t, const Json& members) {
  Json rec = t.record;
  for (const auto& m : members.object) {
    if (m.second.isNull()) rec.object.erase(m.first);
    else rec.set(m.first, m.second);
  }
  const double y = ed.standAt(rec.at("x").asNum(), rec.at("z").asNum(), t.y);
  if (y == y) rec.set("y", Json(round2(y)));
  Thing as = t;
  as.record = std::move(rec);
  return objectOf(as);
}

}  // namespace

std::optional<TileObject> previewOnWall(Editor& ed, const Thing& t, const WallHit& at, double depth, const WallSnap& snap) {
  if (t.kind != "object" || at.wall < 0 || at.building.ref.empty()) return std::nullopt;
  const TileObject o = objectOf(t);
  const Measures m = measuresOf(o);
  WallHit want = at;
  want.v = std::max(0.0, at.v - m.height / 2);
  return withMembers(ed, t, wallPose(ed, t, o, snapOnWall(ed.world(), want, m.width, m.height, snap, t.ref), depth));
}

TileObject previewAt(Editor& ed, const Thing& t, double x, double z) {
  Json v = Json::makeObject();
  v.set("x", Json(round2(x)));
  v.set("z", Json(round2(z)));
  v.set("on", Json());
  return withMembers(ed, t, v);
}

bool placeOnWall(Editor& ed, const std::string& asset, const WallHit& at, double size, double depth, const WallSnap& snap) {
  if (at.wall < 0 || at.building.ref.empty()) return false;
  const size_t before = ed.session.cursor;
  // put down half a metre before the wall (where it says: the assistant is not asked), then fixed to it
  Json v = Json::makeObject();
  v.set("k", Json("model"));
  v.set("a", Json(asset));
  v.set("yaw", Json(std::round(at.yaw * 10000) / 10000));
  if (std::abs(size - 1) > 1e-9) v.set("s", Json(round2(std::clamp(size, 0.05, 50.0))));
  const patch::AssetMeta* m = patch::Assets::get().meta(asset);
  if (!m || m->kind != "model" || !ed.addAt("object", at.x + at.nx * 0.5, at.z + at.nz * 0.5, std::move(v), false)) return false;
  if (!attachToWallSnapped(ed, at, depth, snap)) return true;
  // the two steps are one: undone together
  Session& s = ed.session;
  if (s.cursor == before + 2 && s.steps.size() == s.cursor) {
    Step fixed = std::move(s.steps.back());
    s.steps.pop_back();
    Step& made = s.steps.back();
    made.ops.insert(made.ops.end(), fixed.ops.begin(), fixed.ops.end());
    s.cursor = s.steps.size();
    s.save();
  }
  return true;
}

bool slideOnWall(Editor& ed, double du, double dv) {
  if (!selectedObject(ed)) return false;
  const TileObject o = objectOf(*ed.selected);
  if (!o.on || o.on->k != "wall") return false;
  const std::optional<WallHit> at = wallPlace(ed.world(), patch::refFromJson(o.on->b), o.on->w, o.on->u + du, o.on->v + dv);
  return at && attachToWall(ed, *at, o.on->d);
}

bool setWallDepth(Editor& ed, double depth) {
  if (!selectedObject(ed)) return false;
  const TileObject o = objectOf(*ed.selected);
  if (!o.on || o.on->k != "wall") return false;
  const std::optional<WallHit> at = wallPlace(ed.world(), patch::refFromJson(o.on->b), o.on->w, o.on->u, o.on->v);
  return at && attachToWall(ed, *at, std::clamp(depth, -2.0, 5.0));
}

bool attachOnTop(Editor& ed, const Thing& under) {
  if (!selectedObject(ed) || !under.editable() || patch::sameThing(under.ref, ed.selected->ref)) return false;
  const std::optional<patch::ObjectBox> box = boxOf(under);
  if (!box) return false;
  const Thing t = *ed.selected;
  // (where it is, if that is over the thing; else over its middle)
  double u = t.x - box->c[0], v = t.z - box->c[2];
  if (std::abs(u) > box->reach({1, 0, 0}) || std::abs(v) > box->reach({0, 0, 1})) u = v = 0;
  return ed.place(topPose(ed, t, objectOf(t), "top", under.ref, box->hi(), box->c[0], box->c[2], u, v), "ed.p26.step.place");
}

bool attachToRoof(Editor& ed, const Thing& building, double x, double z) {
  if (!selectedObject(ed) || building.kind != "building" || !building.editable()) return false;
  const PickWorld w = ed.world();
  const std::optional<BuildingSpec> spec = buildingSpecOf(w, building.ref);
  if (!spec) return false;
  const double foot = footOf(w, spec->p);
  if (foot != foot) return false;
  double cx = 0, cz = 0;
  ringMiddle(spec->p, cx, cz);
  const Thing t = *ed.selected;
  return ed.place(topPose(ed, t, objectOf(t), "roof", building.ref, foot + spec->h, cx, cz, x - cx, z - cz), "ed.p26.step.place");
}

bool detach(Editor& ed, bool toGround) {
  if (!selectedObject(ed)) return false;
  Json v = Json::makeObject();
  v.set("on", Json());
  if (toGround) {
    v.set("dy", Json());
    v.set("pitch", Json());
    v.set("roll", Json());
  }
  return ed.place(v, toGround ? "ed.p26.step.place" : "ed.p26.step.place");
}

std::vector<patch::Op> followOps(Editor& ed, const std::vector<patch::Op>& ops) {
  std::vector<patch::Op> out;
  const PickWorld w = ed.world();
  if (!w.tiles) return out;
  // what moved: a building whose outline or height was set, an object that got another place
  std::vector<const patch::Op*> moved;
  for (const patch::Op& o : ops) {
    if (o.op != "set" || !o.v.isObject()) continue;
    if (o.t.k == "building" && (o.v.has("p") || o.v.has("h"))) moved.push_back(&o);
    else if (o.t.k == "object" && (o.v.has("x") || o.v.has("z") || o.v.has("dy") || o.v.has("s") || o.v.has("sy"))) moved.push_back(&o);
  }
  if (moved.empty()) return out;
  for (const patch::Op* m : moved)
    for (const Thing& t : attachedTo(w, m->t)) {
      // (not a thing the step moves itself: it was put where it is)
      if (std::any_of(ops.begin(), ops.end(), [&](const patch::Op& o) { return patch::sameThing(o.t, t.ref); })) continue;
      const std::optional<Json> pose = poseByAnchor(ed, t, objectOf(t));
      if (!pose) continue;
      for (patch::Op& o : placeOps(ed, t, *pose)) out.push_back(std::move(o));
    }
  return out;
}

void installAttach(Editor& ed) {
  Editor* e = &ed;
  ed.followers = [e](const std::vector<patch::Op>& ops) { return followOps(*e, ops); };
}

}  // namespace fs::ed
