// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/pick.h"

#include "editor/tools/junction.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "core/geom.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/collision.h"
#include "editor/tools/road.h"
#include "patch/assets.h"
#include "patch/object3d.h"
#include "render/props.h"
#include "ui/mapreport.h"
#include "spatial/grid.h"

namespace fs::ed {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }

/** the ref of a thing of a tile's list: by its place in the file's list, or by the patch that made it */
patch::Ref listRef(const char* kind, const std::string& tile, int32_t ed, double x, double z, const std::string& code, const patch::PatchSet* patches) {
  patch::Ref r;
  if (ed <= -2 && patches) r = patches->madeBy(ed);
  else if (ed >= 0) {
    r.k = kind;
    r.tile = tile;
    r.n = ed;
  } else {
    return r;
  }
  if (r.k.empty()) return patch::Ref();
  r.at = {round2(x), round2(z)};
  r.code = code;
  return r;
}

/** (lane F, B3) a thing without collision says so in its record ("col": 0) – a copy or a move takes it along */
void noteCollision(Thing& t, const patch::PatchSet* patches) {
  if (collisionOff(patches, t.tile, t.kind, t.ed)) t.record.set("col", Json(0));
}

template <class T>
Json jsonOf(const T& t) {
  Json j;
  Json::parse(jsonText(t), j);
  return j;
}

}  // namespace

double rayPostDistance(const Vector3& o, const Vector3& d, double x, double y, double z, double height, double& along) {
  // the closest points of the ray o + t·d (t ≥ 0) and the upright piece (x, y + s, z), 0 ≤ s ≤ height
  const double wx = o.x - x, wy = o.y - y, wz = o.z - z;
  const double b = d.y;   // d · up
  const double dd = wx * d.x + wy * d.y + wz * d.z;
  const double e = wy;
  const double den = 1 - b * b;
  double t = den > 1e-9 ? (b * e - dd) / den : -dd;
  if (t < 0) t = 0;
  double s = e + t * b;
  if (s < 0) s = 0;
  else if (s > height) s = height;
  // (the piece's point is fixed now: the ray's point nearest to it)
  t = -(wx * d.x + (wy - s) * d.y + wz * d.z);
  if (t < 0) t = 0;
  along = t;
  return std::hypot(wx + t * d.x, wy - s + t * d.y, wz + t * d.z);
}

Thing signThing(const LoadedTile& tile, size_t i, const patch::PatchSet* patches) {
  const SignPost& s = tile.header.signs[i];
  Thing t;
  t.kind = "sign";
  t.x = s.x;
  t.y = s.y;
  t.z = s.z;
  t.record = jsonOf(s);
  t.label = s.s.empty() ? std::string() : s.s[0];
  t.tile = tile.key;
  t.ed = s.ed;
  t.ref = listRef("sign", tile.key, s.ed, s.x, s.z, t.label, patches);
  noteCollision(t, patches);
  return t;
}

Thing objectThing(const LoadedTile& tile, size_t i, const patch::PatchSet* patches) {
  const TileObject& o = tile.header.objects[i];
  Thing t;
  t.kind = "object";
  t.x = o.x;
  t.y = o.y;
  t.z = o.z;
  t.record = jsonOf(o);
  t.label = o.k;
  t.tile = tile.key;
  t.ed = o.ed;
  t.ref = listRef("object", tile.key, o.ed, o.x, o.z, o.k, patches);
  noteCollision(t, patches);
  return t;
}

Thing treeThing(LoadedTile& tile, size_t i, const patch::PatchSet* patches) {
  Thing t;
  t.kind = "tree";
  const SectionArray* trees = tile.data.get("trees");
  if (!trees || i * 5 + 4 >= trees->f32.size()) return t;
  const float* v = &trees->f32[i * 5];
  t.x = v[0];
  t.y = v[1];
  t.z = v[2];
  t.record = Json::makeObject();
  t.record.set("x", Json(round2(v[0])));
  t.record.set("y", Json(round2(v[1])));
  t.record.set("z", Json(round2(v[2])));
  t.record.set("h", Json(round2(v[3])));
  t.record.set("kind", Json(v[4]));
  t.tile = tile.key;
  t.ed = i < tile.data.treeIds.size() ? tile.data.treeIds[i] : patch::ED_UNKNOWN;
  t.ref = listRef("tree", tile.key, t.ed, v[0], v[2], "", patches);
  noteCollision(t, patches);
  return t;
}

// (lane B)
Thing carThing(LoadedTile& tile, size_t i, const patch::PatchSet* patches) {
  Thing t;
  t.kind = "parked";
  const std::vector<ParkedCar>& cars = tile.data.parkedCars();
  if (i >= cars.size()) return t;
  const ParkedCar& c = cars[i];
  t.x = c.x;
  t.y = c.y;
  t.z = c.z;
  t.record = Json::makeObject();
  t.record.set("x", Json(round2(c.x)));
  t.record.set("y", Json(round2(c.y)));
  t.record.set("z", Json(round2(c.z)));
  t.record.set("yaw", Json(std::round(c.yaw * 10000) / 10000));
  t.record.set("model", Json(c.model));
  t.record.set("colour", Json(c.colour));
  t.label = PARKED_MODELS[std::clamp(c.model, 0, PARKED_MODEL_COUNT - 1)].name;
  t.tile = tile.key;
  t.ed = i < tile.data.carIds.size() ? tile.data.carIds[i] : patch::ED_UNKNOWN;
  t.ref = listRef("parked", tile.key, t.ed, c.x, c.z, "", patches);
  noteCollision(t, patches);
  return t;
}

Thing edgeThing(const Edge& e, double x, double y, double z) {
  Thing t;
  t.kind = "edge";
  t.x = x;
  t.y = y;
  t.z = z;
  t.label = !e.name.empty() ? e.name : e.ref;
  t.ref.k = "edge";
  t.ref.n = e.id;
  t.ref.osm = {e.osm, e.a ? e.a->osm : 0, e.b ? e.b->osm : 0};
  PolySample s;
  for (double share : {0.25, 0.5, 0.75}) {
    samplePolyline(e.pl, e.len * share, s);
    t.ref.at.push_back(round2(s.x));
    t.ref.at.push_back(round2(s.z));
  }
  t.ref.len = e.len;
  t.ref.cls = e.cls;
  t.ref.name = e.name;
  // (the members the inspector changes: editor/tools/road.h)
  t.record = roadRecord(e);
  roadDirectionAt(t.record, e, x, z);
  return t;
}

std::optional<Thing> pickThing(const Vector3& origin, const Vector3& dir, const PickWorld& w, const PickFilter& filter, double max) {
  if (!w.tiles) return std::nullopt;
  // what the meshes and the ground say first: nothing behind them can be meant
  const std::optional<MapSpot> spot = pickMapSpot(origin, dir, w.tiles->group.get(), [&](double x, double z) { return w.tiles->heightAt(x, z); }, max);
  const double wall = spot ? std::hypot(spot->x - origin.x, spot->y - origin.y, spot->z - origin.z) : max;
  // the things with a place of their own: the one whose shape the ray passes nearest (within its thickness), in front of the wall
  LoadedTile* bestTile = nullptr;
  int bestKind = -1;
  size_t bestAt = 0;
  double bestScore = 1e300;
  const auto offer = [&](LoadedTile& tile, int kind, size_t i, double x, double y, double z, double height, double radius) {
    double along = 0;
    const double d = rayPostDistance(origin, dir, x, y, z, height, along);
    // (a finger is not a needle: a little more than the shape, growing with the distance)
    const double reach = radius + along * 0.012;
    if (d > reach || along > wall + 1.5) return;
    const double score = along + d * 4;
    if (score < bestScore) {
      bestScore = score;
      bestTile = &tile;
      bestKind = kind;
      bestAt = i;
    }
  };
  for (auto& entry : w.tiles->tiles) {
    LoadedTile& tile = *entry.second;
    const TileHeader& h = tile.header;
    // (a tile the ray does not come near)
    double along = 0;
    if (rayPostDistance(origin, dir, h.cx, origin.y, h.cz, 0, along) > h.size && std::hypot(h.cx - origin.x, h.cz - origin.z) > h.size) continue;
    if (filter.signs)
      for (size_t i = 0; i < h.signs.size(); i++) offer(tile, 0, i, h.signs[i].x, h.signs[i].y, h.signs[i].z, h.signs[i].h + 0.9 * static_cast<double>(std::max<size_t>(1, h.signs[i].s.size())), 0.4);
    if (filter.objects)
      for (size_t i = 0; i < h.objects.size(); i++) {
        // --- 2.6 lane p: a model is met where its box is – lifted, tipped, sized (patch/object3d.h); a small thing as a post from where it stands ---
        const TileObject& o = h.objects[i];
        // (2.7.0 lane trees: replaced trees are picked under filter.trees by their trunk, not by their crown box)
        if (patch::isTreeModel(o)) continue;
        if (patch::hasModel(o) || o.k == "garage" || o.k == "ped") {  // (2.6 lane g / 2.8.0: garage & placed pedestrian met by their box)
          patch::ObjectBox box = patch::objectBox(o);
          // (a finger is not a needle: a thin model – a window flat on a wall – is met a hand's width round it)
          const double far = std::hypot(box.c[0] - origin.x, box.c[1] - origin.y, box.c[2] - origin.z);
          for (double& half : box.h) half = std::max(half, 0.12) + far * 0.006;
          const double t = patch::rayBox({origin.x, origin.y, origin.z}, {dir.x, dir.y, dir.z}, box);
          if (t >= 0 && t <= wall + 1.5 && t < bestScore) {
            bestScore = t;
            bestTile = &tile;
            bestKind = 1;
            bestAt = i;
          }
          continue;
        }
        offer(tile, 1, i, o.x, objectY(o), o.z, propHeight(o.k) * objectScale(o)[1], 0.35);
        // --- 2.6 lane p: end ---
      }
    if (filter.cars) {
      // (lane B: a car is met like a thick, low post)
      const std::vector<ParkedCar>& cars = tile.data.parkedCars();
      for (size_t i = 0; i < cars.size(); i++) offer(tile, 3, i, cars[i].x, cars[i].y, cars[i].z, 1.4, 1.1);
    }
    if (filter.trees) {
      const SectionArray* trees = tile.data.get("trees");
      if (trees)
        for (size_t i = 0; i * 5 + 4 < trees->f32.size(); i++) {
          const float* v = &trees->f32[i * 5];
          offer(tile, 2, i, v[0], v[1], v[2], v[3], std::max(0.5, v[3] * 0.18));
        }
      // (2.7.0 lane trees: replaced tree models are picked under filter.trees by their trunk post, just like stock trees)
      for (size_t i = 0; i < h.objects.size(); i++) {
        const TileObject& o = h.objects[i];
        int tk = 0;
        double th = 0;
        if (!patch::treeOf(o, tk, th)) continue;
        offer(tile, 1, i, o.x, objectY(o), o.z, th, std::max(0.5, th * 0.18));
      }
    }
  }
  if (bestTile) {
    Thing t = bestKind == 0   ? signThing(*bestTile, bestAt, w.patches)
              : bestKind == 1 ? objectThing(*bestTile, bestAt, w.patches)
              : bestKind == 3 ? carThing(*bestTile, bestAt, w.patches)
                              : treeThing(*bestTile, bestAt, w.patches);
    return t;
  }
  if (!spot) return std::nullopt;
  if (spot->hit == "building") {
    if (!filter.buildings) return std::nullopt;
    // (lane B: which building – the outline the tile keeps of it; it can be hidden and deleted: editor/tools/baked.h)
    // (the tile the place lies in first; a building at a tile's rim may be listed in the tile beside it)
    // (B1: a building made anew – by its new outline, in whichever tile names it)
    // (… and a new one a patch adds, by its outline; of two, the one whose outline holds the place, else the nearer)
    std::map<std::string, std::vector<size_t>> away;
    if (w.patches) {
      const LoadedTile* bestTile2 = nullptr;
      Remade best;
      double bestD = 0.8;
      for (auto& entry : w.tiles->tiles) {
        const LoadedTile& tile = *entry.second;
        if (std::abs(spot->x - tile.header.cx) > tile.header.size / 2 + 250 || std::abs(spot->z - tile.header.cz) > tile.header.size / 2 + 250) continue;
        const std::vector<Remade> remade = standingRemade(*w.patches, tile);
        // (the map's outlines of those changed or taken away are no buildings any more: a tap near where one stood
        // is not it – B1, "picking a building reliably")
        std::vector<size_t>& skip = away[tile.key];
        for (const Remade& m : remade)
          if (!m.fresh()) skip.push_back(m.ring);
        for (const size_t g : bakedGone(*w.patches, tile).rings) skip.push_back(g);
        if (const long i = remadeAt(remade, spot->x, spot->z, bestD); i >= 0) {
          const Remade& m = remade[static_cast<size_t>(i)];
          const double d = pointInRing(spot->x, spot->z, m.spec.p) ? -1 : 0.5;
          if (!bestTile2 || d < bestD) {
            bestTile2 = &tile;
            best = m;
            bestD = d;
          }
        }
      }
      if (bestTile2) {
        Thing t = remadeThing(*bestTile2, best, spot->y);
        t.x = spot->x;
        t.y = spot->y;
        t.z = spot->z;
        return t;
      }
    }
    {
      const std::string here = tileKey(gridIndex(spot->x, TILE), gridIndex(spot->z, TILE));
      for (const bool own : {true, false})
        for (auto& entry : w.tiles->tiles) {
          const LoadedTile& tile = *entry.second;
          if ((tile.key == here) != own) continue;
          if (!own && (std::abs(spot->x - tile.header.cx) > tile.header.size / 2 + 60 || std::abs(spot->z - tile.header.cz) > tile.header.size / 2 + 60)) continue;
          const auto skip = away.find(tile.key);
          if (const long ring = buildingAt(tile, spot->x, spot->z, 1.5, skip == away.end() ? std::vector<size_t>{} : skip->second); ring >= 0)
            return buildingThing(tile, static_cast<size_t>(ring), spot->x, spot->y, spot->z);
        }
    }
    Thing t;
    t.kind = "building";
    t.x = spot->x;
    t.y = spot->y;
    t.z = spot->z;
    return t;
  }
  if (w.world && filter.roads) {
    SurfaceHit hit;
    if (w.world->surfaceAt(spot->x, spot->z, spot->y + 0.5, hit) && hit.edge) {
      // (lane C, R3: inside the area of a junction of three roads or more – the junction)
      if (hit.node && !hit.node->stub && hit.node->arms.size() >= 3) return junctionThing(*hit.node, w.patches);
      return edgeThing(*hit.edge, spot->x, spot->y, spot->z);
    }
  }
  Thing t;
  t.kind = "ground";
  t.x = spot->x;
  t.y = spot->y;
  t.z = spot->z;
  return t;
}

std::optional<Thing> findThing(const patch::Ref& ref, const PickWorld& w) {
  if (ref.empty() || !w.tiles) return std::nullopt;
  // (lane F, B3: a collision shape, a wall of a tile)
  if (ref.k == "collider" || ref.k == "wall") return findCollision(ref, w);
  if (ref.k == "edge") {
    if (!w.world) return std::nullopt;
    const Edge* e = ref.n >= 0 ? w.world->edges[ref.n] : nullptr;
    if (!e) return std::nullopt;
    PolySample s;
    samplePolyline(e->pl, e->len / 2, s);
    return edgeThing(*e, s.x, s.y, s.z);
  }
  // (lane C, R3: a junction by its number – one a patch made by its place)
  if (ref.k == "node") {
    if (!w.world) return std::nullopt;
    const Node* n = ref.n >= 0 ? w.world->nodes[ref.n] : nullptr;
    if ((!n || n->stub) && ref.at.size() >= 2) {
      n = nullptr;
      double best = 3;
      w.world->nodesInBox(ref.at[0] - 3, ref.at[1] - 3, ref.at[0] + 3, ref.at[1] + 3, [&](const Node& o) {
        const double d = std::hypot(o.x - ref.at[0], o.z - ref.at[1]);
        if (!o.stub && d <= best) {
          best = d;
          n = &o;
        }
      });
    }
    if (!n || n->stub) return std::nullopt;
    return junctionThing(*n, w.patches);
  }
  // (lane B, B1: a new building a patch added – by the patch's name for it, in the tile that lists it)
  if (ref.k == "building" && !ref.p.empty()) {
    if (!w.patches) return std::nullopt;
    for (auto& entry : w.tiles->tiles) {
      if (!ref.tile.empty() && entry.first != ref.tile) continue;
      for (const Remade& m : remadeBuildings(*w.patches, *entry.second))
        if (m.made == ref.p) {
          double cx = 0, cz = 0;
          const size_t n = m.spec.p.size() / 2;
          for (size_t i = 0; i < n; i++) {
            cx += m.spec.p[i * 2] / static_cast<double>(n);
            cz += m.spec.p[i * 2 + 1] / static_cast<double>(n);
          }
          const double gy = w.tiles->heightAt(cx, cz);
          return newBuildingThing(*entry.second, m, gy == gy ? gy : 0);
        }
    }
    return std::nullopt;
  }
  // (lane B: a building or a patch of road paint – there unless an operation in use takes it away)
  if (bakedKind(ref.k)) {
    if (ref.at.size() < 2) return std::nullopt;
    const std::vector<std::string> keys = bakedTiles(ref);
    const auto it = keys.empty() ? w.tiles->tiles.end() : w.tiles->tiles.find(keys[0]);
    if (it == w.tiles->tiles.end()) return std::nullopt;
    LoadedTile& tile = *it->second;
    if (w.patches && bakedIsGone(*w.patches, tile, ref)) return std::nullopt;
    const double y = w.tiles->heightAt(ref.at[0], ref.at[1]);
    if (ref.k == "paint") return paintThing(ref.at[0], y, ref.at[1], ref.len);
    const long ring = findBuilding(tile, ref, true);
    if (ring < 0) return std::nullopt;
    // (B1: one made anew stands where its new outline is)
    if (w.patches)
      for (const Remade& m : remadeBuildings(*w.patches, tile))
        if (m.ring == static_cast<size_t>(ring) && m.spec.p.size() >= 6) {
          double cx = 0, cz = 0;
          const size_t n = m.spec.p.size() / 2;
          for (size_t i = 0; i < n; i++) {
            cx += m.spec.p[i * 2] / static_cast<double>(n);
            cz += m.spec.p[i * 2 + 1] / static_cast<double>(n);
          }
          const double gy = w.tiles->heightAt(cx, cz);
          return buildingThing(tile, static_cast<size_t>(ring), cx, gy == gy ? gy : y, cz);
        }
    return buildingThing(tile, static_cast<size_t>(ring), ref.at[0], y, ref.at[1]);
  }
  for (auto& entry : w.tiles->tiles) {
    LoadedTile& tile = *entry.second;
    if (ref.p.empty() && !ref.tile.empty() && ref.tile != tile.key) continue;
    const auto same = [&](int32_t ed) {
      if (!ref.p.empty()) return ed <= -2 && w.patches && w.patches->madeBy(ed).p == ref.p;
      return ed >= 0 && ed == ref.n;
    };
    if (ref.k == "sign") {
      for (size_t i = 0; i < tile.header.signs.size(); i++)
        if (same(tile.header.signs[i].ed)) return signThing(tile, i, w.patches);
    } else if (ref.k == "object") {
      for (size_t i = 0; i < tile.header.objects.size(); i++)
        if (same(tile.header.objects[i].ed)) return objectThing(tile, i, w.patches);
    } else if (ref.k == "parked") {
      tile.data.parkedCars();
      for (size_t i = 0; i < tile.data.carIds.size(); i++)
        if (same(tile.data.carIds[i])) return carThing(tile, i, w.patches);
    } else if (ref.k == "tree") {
      for (size_t i = 0; i < tile.data.treeIds.size(); i++)
        if (same(tile.data.treeIds[i])) return treeThing(tile, i, w.patches);
    }
  }
  return std::nullopt;
}

}  // namespace fs::ed
