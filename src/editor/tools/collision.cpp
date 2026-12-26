// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/collision.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

#include "core/geom.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "patch/assets.h"
#include "render/props.h"
#include "spatial/grid.h"
#include "world/parked.h"

namespace fs::ed {

namespace {

const double PI_C = 3.14159265358979323846;

double round2(double v) { return std::round(v * 100) / 100; }

std::string tileAt(double x, double z) { return tileKey(gridIndex(x, TILE), gridIndex(z, TILE)); }

bool onBuild(const patch::PatchSet& set, const patch::PatchDoc& d) {
  if (set.generated.empty()) return false;
  for (const patch::Base& b : d.base)
    if (b.generated == set.generated) return true;
  return false;
}

/** the tile's own walls (its file's `collSeg`: x1, z1, x2, z2, y each); null: none */
const std::vector<float>* fileWalls(LoadedTile& tile) {
  const SectionArray* a = tile.data.get("collSeg");
  return a && a->type == SectionType::F32 ? &a->f32 : nullptr;
}

bool sameWall(const float* a, const float* b) {
  const double near = 0.12;
  return std::abs(a[0] - b[0]) < near && std::abs(a[1] - b[1]) < near && std::abs(a[2] - b[2]) < near && std::abs(a[3] - b[3]) < near;
}

/** the walls a patch switched off, in the tile's own list (their places) – the switches in their order */
std::vector<size_t> wallsOff(const patch::PatchSet& set, LoadedTile& tile, std::vector<std::pair<size_t, bool>>* found = nullptr) {
  std::vector<size_t> off;
  const patch::TileCollision* c = set.collision(tile.key);
  if (!c) return off;
  for (size_t k = 0; k < c->walls.size(); k++) {
    const patch::TileCollision::Wall& w = c->walls[k];
    const bool same = w.patch >= 0 && static_cast<size_t>(w.patch) < set.patches.size() && onBuild(set, *set.patches[static_cast<size_t>(w.patch)].doc);
    const long i = findWall(tile, w.ref, same);
    if (found) found->push_back({k, i >= 0});
    if (i < 0) continue;
    const auto at = std::find(off.begin(), off.end(), static_cast<size_t>(i));
    if (w.on && at != off.end()) off.erase(at);
    else if (!w.on && at == off.end()) off.push_back(static_cast<size_t>(i));
  }
  return off;
}

/** the corners of a box round (x, z) turned by yaw: `l` along its facing, `w` across */
std::vector<double> boxCorners(double x, double z, double yaw, double l, double w) {
  const double fx = -std::sin(yaw), fz = -std::cos(yaw);
  const double rx = -fz, rz = fx;
  const double hl = l / 2, hw = w / 2;
  return {x + fx * hl + rx * hw, z + fz * hl + rz * hw, x + fx * hl - rx * hw, z + fz * hl - rz * hw,
          x - fx * hl - rx * hw, z - fz * hl - rz * hw, x - fx * hl + rx * hw, z - fz * hl + rz * hw};
}

std::vector<double> circle(double x, double z, double r, int n) {
  std::vector<double> out;
  for (int i = 0; i < n; i++) {
    const double a = 2 * PI_C * i / n;
    out.push_back(x + r * std::cos(a));
    out.push_back(z + r * std::sin(a));
  }
  return out;
}

double segDistance(double x, double z, double x1, double z1, double x2, double z2) {
  const double dx = x2 - x1, dz = z2 - z1, l2 = dx * dx + dz * dz;
  double t = l2 > 1e-12 ? ((x - x1) * dx + (z - z1) * dz) / l2 : 0;
  t = std::clamp(t, 0.0, 1.0);
  return std::hypot(x - (x1 + dx * t), z - (z1 + dz * t));
}

double outlineDistance(double x, double z, const std::vector<double>& p, bool closed) {
  double best = 1e300;
  const size_t n = p.size() / 2;
  for (size_t i = 0; i + (closed ? 0 : 1) < n; i++) {
    const size_t j = (i + 1) % n;
    best = std::min(best, segDistance(x, z, p[i * 2], p[i * 2 + 1], p[j * 2], p[j * 2 + 1]));
  }
  return best;
}

/** a building's outline now and whether it collides: by its ref (a new one by its name, the map's by its ring) */
bool buildingOff(const patch::PatchSet& set, LoadedTile& tile, const patch::Ref& ref) {
  const BuildingsOff off = buildingsWithoutCollision(set, tile);
  if (!ref.p.empty()) return std::find(off.made.begin(), off.made.end(), ref.p) != off.made.end();
  const long ring = findBuilding(tile, ref, true);
  return ring >= 0 && std::find(off.rings.begin(), off.rings.end(), static_cast<size_t>(ring)) != off.rings.end();
}

LoadedTile* tileOf(const PickWorld& w, const std::string& key) {
  if (!w.tiles) return nullptr;
  const auto it = w.tiles->tiles.find(key);
  return it == w.tiles->tiles.end() ? nullptr : it->second.get();
}

/** a `set` of the switch on a thing */
patch::Op switchOp(const patch::Ref& ref, bool on) {
  patch::Op o;
  o.op = "set";
  o.t = ref;
  o.v = Json::makeObject();
  o.v.set("col", Json(on ? 1 : 0));
  o.was = Json::makeObject();
  o.was.set("col", Json(on ? 0 : 1));
  return o;
}

}  // namespace

// --- what collides in a tile ------------------------------------------------------------------------------------

bool collisionOff(const patch::PatchSet* set, const std::string& tile, const std::string& kind, int32_t ed) {
  const patch::TileCollision* c = set ? set->collision(tile) : nullptr;
  if (!c) return false;
  if (kind == "sign") return c->signs.count(ed) > 0;
  if (kind == "object") return c->objects.count(ed) > 0;
  if (kind == "tree") return c->trees.count(ed) > 0;
  if (kind == "parked") return c->cars.count(ed) > 0;
  return false;
}

bool wallsWithCollision(const patch::PatchSet& set, LoadedTile& tile, const std::vector<float>& walls, std::vector<float>& out) {
  const std::vector<size_t> off = wallsOff(set, tile);
  const std::vector<float>* own = fileWalls(tile);
  if (off.empty() || !own) return false;
  out.clear();
  for (size_t i = 0; i + 4 < walls.size(); i += 5) {
    bool drop = false;
    for (const size_t k : off)
      if (k * 5 + 4 < own->size() && sameWall(&walls[i], &(*own)[k * 5])) drop = true;
    if (!drop) out.insert(out.end(), walls.begin() + static_cast<long>(i), walls.begin() + static_cast<long>(i + 5));
  }
  return true;
}

void shapePrims(const patch::TileCollision& c, std::vector<float>& walls, std::vector<double>& posts) {
  for (const patch::CollShape& s : c.shapes) {
    if (s.cyl) {
      posts.insert(posts.end(), {s.x, s.y, s.z, s.w / 2});
      continue;
    }
    const std::vector<double> p = boxCorners(s.x, s.z, s.yaw, s.l, s.w);
    for (size_t i = 0; i < 4; i++) {
      const size_t j = (i + 1) % 4;
      walls.insert(walls.end(), {static_cast<float>(p[i * 2]), static_cast<float>(p[i * 2 + 1]), static_cast<float>(p[j * 2]), static_cast<float>(p[j * 2 + 1]), static_cast<float>(s.y)});
    }
  }
}

void shapeTall(const patch::TileCollision& c, std::vector<double>& walls, std::vector<double>& posts) {
  for (const patch::CollShape& s : c.shapes) {
    const double y0 = s.y + std::max(0.0, s.up), y1 = y0 + std::max(0.05, s.h);
    if (s.cyl) {
      posts.insert(posts.end(), {s.x, s.z, s.w / 2, y0, y1});
      continue;
    }
    const std::vector<double> p = boxCorners(s.x, s.z, s.yaw, s.l, s.w);
    for (size_t i = 0; i < 4; i++) {
      const size_t j = (i + 1) % 4;
      walls.insert(walls.end(), {p[i * 2], p[i * 2 + 1], p[j * 2], p[j * 2 + 1], y0, y1});
    }
  }
}

std::vector<PlayerState> shapeBlocks(const patch::TileCollision& c) {
  std::vector<PlayerState> out;
  for (const patch::CollShape& s : c.shapes) {
    // (2.6: the traffic goes under what begins above it)
    if (s.up >= 2.5) continue;
    PlayerState b;
    b.x = s.x;
    b.y = s.y;
    b.z = s.z;
    b.yaw = s.yaw;
    b.speed = 0;
    b.length = s.cyl ? s.w : s.l;
    b.width = s.w;
    b.parked = true;
    out.push_back(b);
  }
  return out;
}

BuildingsOff buildingsWithoutCollision(const patch::PatchSet& set, const LoadedTile& tile) {
  BuildingsOff out;
  for (size_t pi = 0; pi < set.patches.size(); pi++) {
    const patch::PatchDoc& d = *set.patches[pi].doc;
    for (const patch::Op& o : d.ops) {
      if (o.op != "set" || o.t.k != "building" || !o.v.isObject() || !o.v.at("col").isNumber()) continue;
      const bool on = o.v.at("col").number != 0;
      if (!o.t.p.empty()) {
        const auto at = std::find(out.made.begin(), out.made.end(), o.t.p);
        if (on && at != out.made.end()) out.made.erase(at);
        else if (!on && at == out.made.end()) out.made.push_back(o.t.p);
        continue;
      }
      const std::vector<std::string> keys = bakedTiles(o.t);
      if (keys.empty() || keys[0] != tile.key) continue;
      const long ring = findBuilding(tile, o.t, onBuild(set, d));
      if (ring < 0) continue;
      const auto at = std::find(out.rings.begin(), out.rings.end(), static_cast<size_t>(ring));
      if (on && at != out.rings.end()) out.rings.erase(at);
      else if (!on && at == out.rings.end()) out.rings.push_back(static_cast<size_t>(ring));
    }
  }
  return out;
}

void reportCollision(patch::PatchSet& set, LoadedTile& tile) {
  const auto say = [&](size_t pi, size_t oi, bool ok, const char* why) {
    if (pi >= set.patches.size() || oi >= set.patches[pi].report.size()) return;
    patch::OpReport& r = set.patches[pi].report[oi];
    r.state = ok ? patch::OpState::Applied : patch::OpState::Orphaned;
    r.why = ok ? "" : why;
  };
  for (size_t pi = 0; pi < set.patches.size(); pi++) {
    const patch::PatchDoc& d = *set.patches[pi].doc;
    for (size_t oi = 0; oi < d.ops.size(); oi++) {
      const patch::Op& o = d.ops[oi];
      if (o.op != "set" || o.t.k != "building" || !patch::collisionOnly(o.v) || !o.t.p.empty()) continue;
      const std::vector<std::string> keys = bakedTiles(o.t);
      if (keys.empty() || keys[0] != tile.key) continue;
      say(pi, oi, findBuilding(tile, o.t, onBuild(set, d)) >= 0, "no such building is there");
    }
  }
  std::vector<std::pair<size_t, bool>> found;
  wallsOff(set, tile, &found);
  if (const patch::TileCollision* c = set.collision(tile.key))
    for (const auto& [k, ok] : found) say(static_cast<size_t>(c->walls[k].patch), static_cast<size_t>(c->walls[k].op), ok, "no such wall is there");
}

// --- the things of the editor ------------------------------------------------------------------------------------

Thing shapeThing(const patch::CollShape& s, const std::string& tile) {
  Thing t;
  t.kind = "collider";
  t.x = s.x;
  t.y = s.y;
  t.z = s.z;
  t.record = patch::shapeRecord(s);
  t.label = s.cyl ? "cyl" : "box";
  t.tile = tile;
  t.ref.k = "collider";
  t.ref.p = s.p;
  t.ref.tile = tile;
  t.ref.at = {round2(s.x), round2(s.z)};
  return t;
}

Thing wallThing(LoadedTile& tile, size_t i, const patch::PatchSet* set) {
  Thing t;
  t.kind = "wall";
  const std::vector<float>* own = fileWalls(tile);
  if (!own || i * 5 + 4 >= own->size()) return t;
  const float* w = &(*own)[i * 5];
  t.x = (w[0] + w[2]) / 2.0;
  t.z = (w[1] + w[3]) / 2.0;
  t.y = w[4];
  const double len = std::hypot(w[2] - w[0], w[3] - w[1]);
  bool on = true;
  if (set) {
    const std::vector<size_t> off = wallsOff(*set, tile);
    on = std::find(off.begin(), off.end(), i) == off.end();
  }
  t.record = Json::makeObject();
  t.record.set("col", Json(on ? 1 : 0));
  t.record.set("len", Json(round2(len)));
  t.tile = tile.key;
  t.ed = static_cast<int32_t>(i);
  t.ref.k = "wall";
  t.ref.tile = tile.key;
  t.ref.n = static_cast<int>(i);
  t.ref.at = {round2(t.x), round2(t.z)};
  t.ref.len = round2(len);
  return t;
}

long findWall(LoadedTile& tile, const patch::Ref& ref, bool sameBuild) {
  const std::vector<float>* own = fileWalls(tile);
  if (!own || ref.at.size() < 2) return -1;
  const size_t n = own->size() / 5;
  const auto mid = [&](size_t i, double& x, double& z, double& len) {
    const float* w = &(*own)[i * 5];
    x = (w[0] + w[2]) / 2.0;
    z = (w[1] + w[3]) / 2.0;
    len = std::hypot(w[2] - w[0], w[3] - w[1]);
  };
  if (sameBuild && ref.n >= 0 && static_cast<size_t>(ref.n) < n) {
    double x = 0, z = 0, len = 0;
    mid(static_cast<size_t>(ref.n), x, z, len);
    if (std::hypot(x - ref.at[0], z - ref.at[1]) < 0.5) return ref.n;
  }
  // (after a rebuild: the wall whose middle is within 1.5 m and whose length is within a quarter – one only)
  long best = -1;
  double bestD = 1e300, second = 1e300;
  for (size_t i = 0; i < n; i++) {
    double x = 0, z = 0, len = 0;
    mid(i, x, z, len);
    if (ref.len > 0 && std::abs(len - ref.len) > ref.len * 0.25 + 0.05) continue;
    const double d = std::hypot(x - ref.at[0], z - ref.at[1]);
    if (d > 1.5) continue;
    if (d < bestD) {
      second = bestD;
      bestD = d;
      best = static_cast<long>(i);
    } else if (d < second) {
      second = d;
    }
  }
  return best >= 0 && second - bestD < 0.02 ? -1 : best;
}

std::optional<Thing> findCollision(const patch::Ref& ref, const PickWorld& w) {
  if (!w.tiles || !w.patches) return std::nullopt;
  if (ref.k == "collider") {
    // (by the patch's name for it – in the tile its place says first)
    const std::string first = ref.at.size() >= 2 ? tileAt(ref.at[0], ref.at[1]) : ref.tile;
    for (int pass = 0; pass < 2; pass++)
      for (auto& entry : w.tiles->tiles) {
        if ((pass == 0) != (entry.first == first)) continue;
        if (const patch::TileCollision* c = w.patches->collision(entry.first))
          for (const patch::CollShape& s : c->shapes)
            if (s.p == ref.p) return shapeThing(s, entry.first);
      }
    return std::nullopt;
  }
  if (ref.k == "wall") {
    LoadedTile* tile = tileOf(w, ref.tile);
    if (!tile) return std::nullopt;
    const long i = findWall(*tile, ref, true);
    if (i < 0) return std::nullopt;
    return wallThing(*tile, static_cast<size_t>(i), w.patches);
  }
  return std::nullopt;
}

bool switchable(const Thing& t) {
  if (!t.editable()) return false;
  return t.kind == "sign" || t.kind == "object" || t.kind == "tree" || t.kind == "parked" || t.kind == "building" || t.kind == "wall";
}

bool hasCollision(const PickWorld& w, const Thing& t) {
  if (t.kind == "collider") return true;
  if (t.kind == "wall") return !(t.record.at("col").isNumber() && t.record.at("col").number == 0);
  if (t.kind == "building") {
    if (!w.patches) return true;
    const std::vector<std::string> keys = bakedTiles(t.ref);
    LoadedTile* tile = keys.empty() ? nullptr : tileOf(w, keys[0]);
    return !(tile && buildingOff(*w.patches, *tile, t.ref));
  }
  if (t.kind == "tree" || t.kind == "sign" || t.kind == "object" || t.kind == "parked") return !collisionOff(w.patches, t.tile, t.kind, t.ed);
  return false;
}

bool setCollision(Editor& ed, const std::vector<Thing>& things, bool on) {
  const PickWorld w = ed.world();
  Step s;
  s.label = on ? "ed.step.collisionOn" : "ed.step.collisionOff";
  for (const Thing& t : things) {
    if (!switchable(t) || hasCollision(w, t) == on) continue;
    s.ops.push_back(switchOp(t.ref, on));
  }
  if (s.ops.empty()) return false;
  s.what = std::to_string(s.ops.size());
  return ed.apply(std::move(s));
}

patch::CollShape shapeRound(const Thing& t, const PickWorld& w) {
  patch::CollShape s;
  s.x = round2(t.x);
  s.y = round2(t.y);
  s.z = round2(t.z);
  s.cyl = true;
  s.w = 0.5;
  s.l = 0.5;
  s.h = 1.2;
  const double yaw = t.record.at("yaw").isNumber() ? t.record.at("yaw").number : 0;
  if (t.kind == "sign") {
    s.w = s.l = 0.3;
    s.h = 3;
  } else if (t.kind == "tree") {
    s.w = s.l = 0.6;
    s.h = 4;
  } else if (t.kind == "object") {
    const std::string k = t.record.at("k").asStr();
    // (2.6, lane s: a thing drawn with an imported model stands in its model's bounds – it was given a post of 0.3 m)
    patch::CollShape box;
    TileObject o;
    o.k = k;
    o.x = t.x;
    o.y = t.y;
    o.z = t.z;
    if (t.record.at("yaw").isNumber()) o.yaw = t.record.at("yaw").number;
    if (t.record.at("a").isString()) o.a = t.record.at("a").str;
    if (t.record.at("s").isNumber()) o.s = t.record.at("s").number;
    if (patch::modelShape(o, box)) {
      s.cyl = false;
      s.x = round2(box.x);
      s.z = round2(box.z);
      s.l = round2(box.l);
      s.w = round2(box.w);
      s.h = round2(box.h);
      s.yaw = std::round(box.yaw * 10000) / 10000;
    } else if (k == "bench") {
      s.cyl = false;
      s.l = 0.7;
      s.w = 1.9;
      s.h = 0.9;
      s.yaw = yaw;
    } else {
      s.w = s.l = std::max(0.3, propPost(k) * 2 + 0.1);
      s.h = k == "lamp" ? 5 : k == "mirror" ? 2.5 : 1.1;
    }
  } else if (t.kind == "parked") {
    const int m = static_cast<int>(t.record.at("model").asNum());
    const ParkedModel& pm = m >= 0 && m < PARKED_MODEL_COUNT ? PARKED_MODELS[m] : PARKED_MODELS[1];
    s.cyl = false;
    s.l = round2(pm.len);
    s.w = round2(pm.wid);
    s.h = round2(pm.hgt);
    s.yaw = yaw;
  } else if (t.kind == "building" && w.tiles) {
    // the box of its outline, along its longest side
    std::vector<double> ring;
    const std::vector<std::string> keys = bakedTiles(t.ref);
    if (LoadedTile* tile = keys.empty() ? nullptr : tileOf(w, keys[0])) {
      if (w.patches)
        for (const Remade& m : standingRemade(*w.patches, *tile))
          if ((!t.ref.p.empty() && m.made == t.ref.p) || (t.ref.p.empty() && !m.fresh() && static_cast<long>(m.ring) == findBuilding(*tile, t.ref, true))) ring = m.spec.p;
      if (ring.empty() && t.ref.p.empty()) {
        const long r = findBuilding(*tile, t.ref, true);
        if (r >= 0) ring = buildingRing(*tile, static_cast<size_t>(r));
      }
    }
    if (ring.size() >= 6) {
      const size_t n = ring.size() / 2;
      double best = 0, dx = 1, dz = 0;
      for (size_t i = 0; i < n; i++) {
        const size_t j = (i + 1) % n;
        const double ex = ring[j * 2] - ring[i * 2], ez = ring[j * 2 + 1] - ring[i * 2 + 1];
        if (std::hypot(ex, ez) > best) {
          best = std::hypot(ex, ez);
          dx = ex / best;
          dz = ez / best;
        }
      }
      // along (dx, dz) and across it: the extents of the corners
      double a0 = 1e300, a1 = -1e300, b0 = 1e300, b1 = -1e300;
      for (size_t i = 0; i < n; i++) {
        const double a = ring[i * 2] * dx + ring[i * 2 + 1] * dz, b = ring[i * 2] * -dz + ring[i * 2 + 1] * dx;
        a0 = std::min(a0, a);
        a1 = std::max(a1, a);
        b0 = std::min(b0, b);
        b1 = std::max(b1, b);
      }
      const double am = (a0 + a1) / 2, bm = (b0 + b1) / 2;
      s.cyl = false;
      s.x = round2(am * dx - bm * dz);
      s.z = round2(am * dz + bm * dx);
      s.l = round2(a1 - a0);
      s.w = round2(b1 - b0);
      s.h = 6;
      // (facing along the long side: forward = (-sin yaw, -cos yaw))
      s.yaw = std::round(std::atan2(-dx, -dz) * 10000) / 10000;
    }
  } else if (t.kind == "wall") {
    s.cyl = false;
    s.l = std::max(0.2, t.record.at("len").asNum());
    s.w = 0.3;
    s.h = 1.2;
  }
  if (t.editable()) s.of = patch::refToJson(t.ref);
  return s;
}

// --- 2.6, lane s: a thing's own collision as a shape one can change ---

namespace {

/** Where the thing a shape was put round stands now – x, z, yaw –, for a thing of a tile's list (the others do not move). */
std::optional<std::array<double, 3>> poseOf(const PickWorld& w, const Json& of) {
  if (!of.isObject()) return std::nullopt;
  const patch::Ref r = patch::refFromJson(of);
  if (r.k != "sign" && r.k != "object" && r.k != "tree" && r.k != "parked") return std::nullopt;
  const std::optional<Thing> t = findThing(r, w);
  if (!t) return std::nullopt;
  return std::array<double, 3>{t->x, t->z, t->record.at("yaw").isNumber() ? t->record.at("yaw").number : 0.0};
}

/** Is a shape's `of` the thing (by what both refs say)? */
bool putRound(const patch::CollShape& s, const Thing& t) {
  if (!s.of.isObject() || !t.editable()) return false;
  return patch::sameThing(patch::refFromJson(s.of), t.ref);
}

}  // namespace

std::vector<Thing> shapesOf(const PickWorld& w, const Thing& t) {
  std::vector<Thing> out;
  if (!w.tiles || !w.patches || !t.editable()) return out;
  for (auto& entry : w.tiles->tiles) {
    const TileHeader& h = entry.second->header;
    // (a shape stands near its thing: its own tile and those beside it)
    if (std::abs(h.cx - t.x) > h.size / 2 + 120 || std::abs(h.cz - t.z) > h.size / 2 + 120) continue;
    if (const patch::TileCollision* c = w.patches->collision(entry.first))
      for (const patch::CollShape& s : c->shapes)
        if (putRound(s, t)) out.push_back(shapeThing(s, entry.first));
  }
  std::stable_sort(out.begin(), out.end(), [&](const Thing& a, const Thing& b) { return std::hypot(a.x - t.x, a.z - t.z) < std::hypot(b.x - t.x, b.z - t.z); });
  return out;
}

ThingCollision collisionOf(const PickWorld& w, const Thing& t) {
  ThingCollision c;
  for (const Thing& shape : shapesOf(w, t)) {
    patch::CollShape s;
    patch::shapeFrom(shape.record, s);
    c.shapes.push_back(s);
  }
  if (!c.shapes.empty()) {
    c.own = false;
    return c;
  }
  if (!switchable(t) || !hasCollision(w, t)) {
    c.none = true;
    return c;
  }
  c.shapes.push_back(shapeRound(t, w));
  return c;
}

bool editCollision(Editor& ed, const Thing& t) {
  const PickWorld w = ed.world();
  if (!ed.layerShown("collision")) ed.showLayer("collision", true);
  const std::vector<Thing> have = shapesOf(w, t);
  if (!have.empty()) {
    ed.others.clear();
    ed.select(have[0]);
    return true;
  }
  patch::CollShape s = shapeRound(t, w);
  if (!(s.x == s.x) || !(s.z == s.z)) return false;
  // (it follows the thing from now on: where the thing stands as the shape's place is said)
  if (const std::optional<std::array<double, 3>> pose = poseOf(w, s.of)) s.ofAt = {(*pose)[0], (*pose)[1], (*pose)[2]};
  patch::Op o;
  o.op = "add";
  o.k = "collider";
  o.id = ed.session.newThingId();
  s.p.clear();
  Json v = patch::shapeRecord(s);
  const double y = ed.standAt(s.x, s.z, s.y == s.y ? s.y : JS_NAN);
  if (y == y) v.set("y", Json(round2(y)));
  else v.object.erase("y");
  o.v = std::move(v);
  patch::Ref ref;
  ref.k = "collider";
  ref.p = ed.session.id + ":" + o.id;
  ref.at = {round2(s.x), round2(s.z)};
  ref.tile = tileAt(s.x, s.z);
  Step step;
  step.label = "ed.step.shapeAdd";
  // (the thing's own collision goes in the same step: one obstacle, the one in hand)
  if (switchable(t) && hasCollision(w, t)) step.ops.push_back(switchOp(t.ref, false));
  step.ops.push_back(std::move(o));
  return ed.apply(std::move(step), ref);
}

bool addShapeBeside(Editor& ed, const Thing& shape) {
  if (shape.kind != "collider") return false;
  patch::CollShape s;
  patch::shapeFrom(shape.record, s);
  // (beside it, across its width)
  const double rx = std::cos(s.yaw), rz = -std::sin(s.yaw);
  s.x = round2(s.x + rx * (s.w + 0.2));
  s.z = round2(s.z + rz * (s.w + 0.2));
  s.y = JS_NAN;
  // (its place is said for the thing as it stands now)
  s.ofAt.clear();
  if (const std::optional<std::array<double, 3>> pose = poseOf(ed.world(), s.of)) s.ofAt = {(*pose)[0], (*pose)[1], (*pose)[2]};
  return addShape(ed, s);
}

// --- 2.6, lane s: end ---

bool addShape(Editor& ed, patch::CollShape s) {
  if (!(s.x == s.x) || !(s.z == s.z)) return false;
  patch::Op o;
  o.op = "add";
  o.k = "collider";
  o.id = ed.session.newThingId();
  s.p.clear();
  Json v = patch::shapeRecord(s);
  // (its foot: where it stands – on a pavement a little above the terrain)
  const double y = ed.standAt(s.x, s.z, s.y == s.y ? s.y : JS_NAN);
  if (y == y) v.set("y", Json(round2(y)));
  else v.object.erase("y");
  o.v = std::move(v);
  patch::Ref ref;
  ref.k = "collider";
  ref.p = ed.session.id + ":" + o.id;
  ref.at = {round2(s.x), round2(s.z)};
  ref.tile = tileAt(s.x, s.z);
  Step step;
  step.label = "ed.step.shapeAdd";
  step.ops.push_back(std::move(o));
  return ed.apply(std::move(step), ref);
}

bool changeShape(Editor& ed, const Thing& shape, const Json& members, const std::string& label) {
  if (shape.kind != "collider" || !members.isObject()) return false;
  patch::CollShape now;
  patch::shapeFrom(shape.record, now);
  patch::CollShape next = now;
  patch::shapeFrom(members, next);
  // (2.6, lane s: a shape that followed its thing is where the record says – for the thing as it stands now: said so
  //  with the change, or the applier would move it once more)
  bool anchored = false;
  if (now.ofAt.size() >= 3)
    if (const std::optional<std::array<double, 3>> pose = poseOf(ed.world(), now.of);
        pose && (std::abs((*pose)[0] - now.ofAt[0]) > 0.005 || std::abs((*pose)[1] - now.ofAt[1]) > 0.005 || std::abs((*pose)[2] - now.ofAt[2]) > 1e-4)) {
      next.ofAt = {(*pose)[0], (*pose)[1], (*pose)[2]};
      anchored = true;
    }
  const Json was = patch::shapeRecord(now), after = patch::shapeRecord(next);
  Step step;
  step.label = label;
  patch::Ref select = shape.ref;
  if (tileAt(next.x, next.z) != tileAt(now.x, now.z)) {
    // (into another tile: taken away here, put there – each tile is patched by itself)
    patch::Op del;
    del.op = "del";
    del.t = shape.ref;
    patch::Op add;
    add.op = "add";
    add.k = "collider";
    add.id = ed.session.newThingId();
    add.v = after;
    add.v.object.erase("y");
    const double y = ed.standAt(next.x, next.z);
    if (y == y) add.v.set("y", Json(round2(y)));
    select.p = ed.session.id + ":" + add.id;
    select.at = {round2(next.x), round2(next.z)};
    select.tile = tileAt(next.x, next.z);
    step.ops = {std::move(del), std::move(add)};
  } else {
    patch::Op o;
    o.op = "set";
    o.t = shape.ref;
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    for (const auto& m : after.object) {
      if (m.first == "y") continue;
      const bool place = m.first == "x" || m.first == "z" || m.first == "yaw" || m.first == "ofAt";
      if (!(anchored && place) && (m.first == "ofAt" || patch::sameValue(m.second, was.at(m.first)))) continue;
      o.v.set(m.first, m.second);
      o.was.set(m.first, was.at(m.first));
    }
    if (o.v.object.empty()) return false;
    select.at = {round2(next.x), round2(next.z)};
    step.ops.push_back(std::move(o));
  }
  return ed.apply(std::move(step), select);
}

bool removeShape(Editor& ed, const Thing& shape) {
  if (shape.kind != "collider" || !shape.editable()) return false;
  patch::Op o;
  o.op = "del";
  o.t = shape.ref;
  Step step;
  step.label = "ed.step.shapeDelete";
  step.ops.push_back(std::move(o));
  ed.select(std::nullopt);
  return ed.apply(std::move(step));
}

// --- what the Collision layer shows ---------------------------------------------------------------------------------

std::vector<double> shapeOutline(const patch::CollShape& s) { return s.cyl ? circle(s.x, s.z, s.w / 2, 16) : boxCorners(s.x, s.z, s.yaw, s.l, s.w); }

std::vector<CollDraw> collisionNear(const PickWorld& w, double x, double z, double radius, size_t max) {
  std::vector<std::pair<double, CollDraw>> all;
  if (!w.tiles) return {};
  const auto put = [&](double d, CollDraw c) {
    if (d <= radius) all.emplace_back(d, std::move(c));
  };
  const auto post = [&](double px, double pz, double r, bool off) {
    CollDraw c;
    c.kind = "post";
    c.off = off;
    // (as large as it is, but never a dot)
    c.xz = circle(px, pz, std::max(r, 0.15), 10);
    put(std::hypot(px - x, pz - z), std::move(c));
  };
  for (auto& entry : w.tiles->tiles) {
    LoadedTile& tile = *entry.second;
    const TileHeader& h = tile.header;
    if (std::abs(h.cx - x) > h.size / 2 + radius || std::abs(h.cz - z) > h.size / 2 + radius) continue;
    const patch::TileCollision* c = w.patches ? w.patches->collision(tile.key) : nullptr;
    const auto off = [&](const std::string& kind, int32_t ed) { return collisionOff(w.patches, tile.key, kind, ed); };
    for (const SignPost& s : h.signs) post(s.x, s.z, 0.06, off("sign", s.ed));
    for (const TileObject& o : h.objects)
      if (const double r = propPost(o.k); r > 0) post(o.x, o.z, r, off("object", o.ed));
    if (const SectionArray* trees = tile.data.get("trees"))
      for (size_t i = 0; i * 5 + 4 < trees->f32.size(); i++) {
        const float* v = &trees->f32[i * 5];
        if (v[4] == 2) continue;
        post(v[0], v[2], v[4] == 3 ? 0.12 : 0.22, off("tree", i < tile.data.treeIds.size() ? tile.data.treeIds[i] : -1));
      }
    // the walls: the file's, with the parked cars as they stand now (a car without collision: its walls dashed)
    const std::vector<float>* own = fileWalls(tile);
    std::vector<float> walls = own ? *own : std::vector<float>();
    std::vector<float> offWalls;
    {
      const std::vector<ParkedCar>& cars = tile.data.parkedCars();
      std::vector<ParkedCar> kept;
      std::vector<int32_t> ids;
      for (size_t i = 0; i < cars.size(); i++) {
        const int32_t id = i < tile.data.carIds.size() ? tile.data.carIds[i] : static_cast<int32_t>(i);
        if (off("parked", id)) {
          const std::vector<float> cw = carWalls(cars[i]);
          offWalls.insert(offWalls.end(), cw.begin(), cw.end());
        } else {
          kept.push_back(cars[i]);
          ids.push_back(id);
        }
      }
      std::vector<float> patched;
      if (tile.base && patchCarWalls(own, tile.base->cars, kept, ids, patched)) walls = std::move(patched);
    }
    if (w.patches)
      for (const size_t i : wallsOff(*w.patches, tile)) {
        if (!own || i * 5 + 4 >= own->size()) continue;
        offWalls.insert(offWalls.end(), own->begin() + static_cast<long>(i * 5), own->begin() + static_cast<long>(i * 5 + 5));
        std::vector<float> keep;
        for (size_t k = 0; k + 4 < walls.size(); k += 5)
          if (!sameWall(&walls[k], &(*own)[i * 5])) keep.insert(keep.end(), walls.begin() + static_cast<long>(k), walls.begin() + static_cast<long>(k + 5));
        walls = std::move(keep);
      }
    const auto wall = [&](const float* v, bool isOff) {
      CollDraw d;
      d.kind = "wall";
      d.closed = false;
      d.off = isOff;
      d.xz = {v[0], v[1], v[2], v[3]};
      put(segDistance(x, z, v[0], v[1], v[2], v[3]), std::move(d));
    };
    for (size_t i = 0; i + 4 < walls.size(); i += 5) wall(&walls[i], false);
    for (size_t i = 0; i + 4 < offWalls.size(); i += 5) wall(&offWalls[i], true);
    // the buildings: the map's that stand, those made anew where they stand now
    {
      const BuildingsOff noColl = w.patches ? buildingsWithoutCollision(*w.patches, tile) : BuildingsOff();
      const BakedGone gone = w.patches ? bakedGone(*w.patches, tile) : BakedGone();
      const std::vector<Remade> remade = w.patches ? standingRemade(*w.patches, tile) : std::vector<Remade>();
      const auto ring = [&](std::vector<double> p, bool isOff) {
        if (p.size() < 6) return;
        CollDraw d;
        d.kind = "building";
        d.off = isOff;
        const double dist = pointInRing(x, z, p) ? 0 : outlineDistance(x, z, p, true);
        d.xz = std::move(p);
        put(dist, std::move(d));
      };
      for (size_t i = 0; i < buildingCount(tile); i++) {
        if (std::find(gone.rings.begin(), gone.rings.end(), i) != gone.rings.end()) continue;
        if (std::any_of(remade.begin(), remade.end(), [&](const Remade& m) { return !m.fresh() && m.ring == i; })) continue;
        ring(buildingRing(tile, i), std::find(noColl.rings.begin(), noColl.rings.end(), i) != noColl.rings.end());
      }
      for (const Remade& m : remade)
        ring(m.spec.p, m.fresh() ? std::find(noColl.made.begin(), noColl.made.end(), m.made) != noColl.made.end() : std::find(noColl.rings.begin(), noColl.rings.end(), m.ring) != noColl.rings.end());
    }
    // (2.6, lane s: a thing drawn with an imported model collides with its model's box – it was not drawn)
    for (const TileObject& o : h.objects) {
      patch::CollShape box;
      if (!patch::modelShape(o, box)) continue;
      CollDraw d;
      d.kind = "shape";
      d.off = off("object", o.ed);
      d.xz = shapeOutline(box);
      put(std::hypot(box.x - x, box.z - z), std::move(d));
    }
    if (c)
      for (const patch::CollShape& s : c->shapes) {
        CollDraw d;
        d.kind = "shape";
        d.own = true;
        d.xz = shapeOutline(s);
        put(std::hypot(s.x - x, s.z - z), std::move(d));
      }
  }
  std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<CollDraw> out;
  for (auto& [d, c] : all) {
    if (out.size() >= max) break;
    out.push_back(std::move(c));
  }
  return out;
}

std::optional<Thing> collisionAt(const PickWorld& w, double x, double z, double reach) {
  if (!w.tiles) return std::nullopt;
  std::optional<Thing> best;
  double bestD = reach;
  // a shape: inside it, or near its outline
  for (auto& entry : w.tiles->tiles) {
    const patch::TileCollision* c = w.patches ? w.patches->collision(entry.first) : nullptr;
    if (!c) continue;
    for (const patch::CollShape& s : c->shapes) {
      const std::vector<double> p = shapeOutline(s);
      const double d = pointInRing(x, z, p) ? 0 : outlineDistance(x, z, p, true);
      if (d <= bestD) {
        bestD = d;
        best = shapeThing(s, entry.first);
      }
    }
  }
  if (best) return best;
  // a wall of a tile (the file's – those of the parked cars are the cars')
  for (auto& entry : w.tiles->tiles) {
    LoadedTile& tile = *entry.second;
    const std::vector<float>* own = fileWalls(tile);
    if (!own) continue;
    const TileHeader& h = tile.header;
    if (std::abs(h.cx - x) > h.size / 2 + reach || std::abs(h.cz - z) > h.size / 2 + reach) continue;
    std::vector<float> carW;
    if (tile.base)
      for (const ParkedCar& car : tile.base->cars) {
        const std::vector<float> cw = carWalls(car);
        carW.insert(carW.end(), cw.begin(), cw.end());
      }
    for (size_t i = 0; i + 4 < own->size(); i += 5) {
      const float* v = &(*own)[i];
      bool ofCar = false;
      for (size_t k = 0; k + 4 < carW.size() && !ofCar; k += 5) ofCar = sameWall(v, &carW[k]);
      if (ofCar) continue;
      const double d = segDistance(x, z, v[0], v[1], v[2], v[3]);
      if (d <= bestD) {
        bestD = d;
        best = wallThing(tile, i / 5, w.patches);
      }
    }
  }
  return best;
}

}  // namespace fs::ed
