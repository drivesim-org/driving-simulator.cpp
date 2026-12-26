// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/baked.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <unordered_set>

#include "core/geom.h"
#include "editor/tools/building.h"
#include "editor/tools/building_keep.h"
#include "editor/tools/collision.h"
#include "editor/tools/footpath.h"
#include "editor/tools/parking.h"
#include "editor/tools/roadregen.h"
#include "spatial/grid.h"

namespace fs::ed {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }

/** how near the middle of a triangle must be to an outline to be a wall on it (m): the mesh's corners are whole centimetres */
const double ON_OUTLINE = 0.3;
/** … and to another building's outline to be a wall the two share */
const double SHARED = 0.08;
/** (N6) how far a wall's measured detail (a balcony, steps) may stand out of its building's outline (m) */
const double DETAIL_REACH = 2.5;

/** (N6) the tile's own meshes of pictures on its buildings (a bake's: render/tiles.cpp addSkins) – not those made anew */
std::vector<std::string> ownSkins(const LoadedTile& tile) {
  std::vector<std::string> out;
  for (const ObjectPtr& child : tile.group->children) {
    if (child->name.rfind("skin:", 0) != 0) continue;
    bool overlay = false;
    for (const auto& o : tile.overlays) overlay = overlay || o.second.get() == child.get();
    if (!overlay) out.push_back(child->name);
  }
  return out;
}

struct Rings {
  const std::vector<float>* pts = nullptr;
  const std::vector<uint16_t>* cnt = nullptr;
  /** where each ring begins in `pts` (in numbers) */
  std::vector<size_t> start;
};

Rings ringsOf(const LoadedTile& tile) {
  Rings r;
  // (only read: the tile's lookup is not const)
  UnpackedTile& data = const_cast<LoadedTile&>(tile).data;
  const SectionArray* pts = data.get("collPts");
  const SectionArray* cnt = data.get("collCnt");
  if (!pts || !cnt) return r;
  r.pts = &pts->f32;
  r.cnt = &cnt->u16;
  size_t o = 0;
  for (const uint16_t n : cnt->u16) {
    r.start.push_back(o);
    o += static_cast<size_t>(n) * 2;
  }
  // (a list that says more corners than there are: not to be trusted)
  if (o > pts->f32.size()) r.start.clear();
  return r;
}

std::vector<double> ringAt(const Rings& r, size_t i) {
  std::vector<double> out;
  if (i >= r.start.size()) return out;
  const size_t n = (*r.cnt)[i];
  out.reserve(n * 2);
  for (size_t k = 0; k < n * 2; k++) out.push_back((*r.pts)[r.start[i] + k]);
  return out;
}

/** the middle of an outline's corners, and its girth */
void measure(const std::vector<double>& ring, double& cx, double& cz, double& girth) {
  cx = cz = girth = 0;
  const size_t n = ring.size() / 2;
  if (!n) return;
  for (size_t i = 0; i < n; i++) {
    cx += ring[i * 2];
    cz += ring[i * 2 + 1];
    const size_t j = (i + 1) % n;
    girth += std::hypot(ring[j * 2] - ring[i * 2], ring[j * 2 + 1] - ring[i * 2 + 1]);
  }
  cx /= static_cast<double>(n);
  cz /= static_cast<double>(n);
}

/** how far a place is from an outline's line */
double toOutline(double x, double z, const std::vector<double>& ring) {
  double best = 1e300;
  const size_t n = ring.size() / 2;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double ax = ring[i * 2], az = ring[i * 2 + 1], bx = ring[j * 2], bz = ring[j * 2 + 1];
    const double t = projectOnSegment(x, z, ax, az, bx, bz);
    best = std::min(best, std::hypot(x - (ax + (bx - ax) * t), z - (az + (bz - az) * t)));
  }
  return best;
}

struct Box {
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  void take(const std::vector<double>& ring, double pad) {
    for (size_t i = 0; i + 1 < ring.size(); i += 2) {
      x0 = std::min(x0, ring[i] - pad);
      x1 = std::max(x1, ring[i] + pad);
      z0 = std::min(z0, ring[i + 1] - pad);
      z1 = std::max(z1, ring[i + 1] + pad);
    }
  }
  bool has(double x, double z) const { return x >= x0 && x <= x1 && z >= z0 && z <= z1; }
};

bool sameBuild(const patch::PatchSet& set, const patch::PatchDoc& d) {
  if (set.generated.empty()) return false;
  for (const patch::Base& b : d.base)
    if (b.generated == set.generated) return true;
  return false;
}

bool inTile(const LoadedTile& tile, const patch::Ref& ref) {
  for (const std::string& key : bakedTiles(ref))
    if (key == tile.key) return true;
  return false;
}

/**
 * The operations that take baked things of this tile away, in their order: `visit(patch, op, state)` may say what
 * became of each (`state`: where to write it, null for an operation that is not reported – `hide`).
 */
template <class Set, class Visit>
void eachBakedOp(Set& set, const LoadedTile& tile, Visit&& visit) {
  for (size_t pi = 0; pi < set.patches.size(); pi++) {
    const patch::PatchDoc& d = *set.patches[pi].doc;
    for (size_t oi = 0; oi < d.ops.size(); oi++) {
      const patch::Op& o = d.ops[oi];
      if (o.op != "del" && !(o.op == "hide" && set.hiding)) continue;
      if (!bakedKind(o.t.k) || !inTile(tile, o.t)) continue;
      // (B1: a building a patch added is not the map's – editor/tools/building.h takes it away)
      if (o.t.k == "building" && !o.t.p.empty()) continue;
      visit(pi, oi, o, sameBuild(set, d));
    }
  }
}

BakedGone goneOf(const patch::PatchSet& set, const LoadedTile& tile, std::vector<std::array<size_t, 3>>* found) {
  BakedGone out;
  eachBakedOp(set, tile, [&](size_t pi, size_t oi, const patch::Op& o, bool same) {
    const bool forGood = o.op == "del";
    bool ok = false;
    if (o.t.k == "paint") {
      if (o.t.at.size() >= 2 && o.t.len > 0) {
        out.paint.push_back({o.t.at[0], o.t.at[1], o.t.len});
        ok = true;
      }
    } else if (o.t.k == "path") {
      // (R4: a path of the ground – its strip)
      if (o.t.at.size() >= 4 && o.t.len > 0) {
        out.paths.push_back(o.t);
        ok = true;
      }
    } else {
      const long ring = findBuilding(tile, o.t, same);
      if (ring >= 0) {
        ok = true;
        const auto had = std::find(out.rings.begin(), out.rings.end(), static_cast<size_t>(ring));
        if (had == out.rings.end()) {
          out.rings.push_back(static_cast<size_t>(ring));
          out.ringsForGood.push_back(forGood);
        } else if (forGood) {
          out.ringsForGood[static_cast<size_t>(had - out.rings.begin())] = true;
        }
      }
    }
    if (found && forGood) found->push_back({pi, oi, ok ? size_t{1} : size_t{0}});
  });
  return out;
}

}  // namespace

bool bakedKind(const std::string& kind) { return kind == "building" || kind == "paint" || kind == "path"; }

std::vector<std::string> bakedTiles(const patch::Ref& ref) {
  std::vector<std::string> out;
  if (ref.k == "building") {
    // (its outline is listed in one tile – said by the ref; else the tile its middle lies in)
    if (!ref.tile.empty()) out.push_back(ref.tile);
    else if (ref.at.size() >= 2) out.push_back(tileKey(gridIndex(ref.at[0], TILE), gridIndex(ref.at[1], TILE)));
  } else if (ref.k == "path") {
    out = pathTiles(ref);
  } else if (ref.k == "paint" && ref.at.size() >= 2) {
    const double r = std::clamp(ref.len, 0.0, 100.0);
    const int ix = gridIndex(ref.at[0], TILE), iz = gridIndex(ref.at[1], TILE);
    out.push_back(tileKey(ix, iz));
    for (int jx = gridIndex(ref.at[0] - r, TILE); jx <= gridIndex(ref.at[0] + r, TILE); jx++)
      for (int jz = gridIndex(ref.at[1] - r, TILE); jz <= gridIndex(ref.at[1] + r, TILE); jz++)
        if (jx != ix || jz != iz) out.push_back(tileKey(jx, jz));
  }
  return out;
}

size_t buildingCount(const LoadedTile& tile) { return ringsOf(tile).start.size(); }

std::vector<double> buildingRing(const LoadedTile& tile, size_t ring) { return ringAt(ringsOf(tile), ring); }

Thing buildingThing(const LoadedTile& tile, size_t ring, double x, double y, double z) {
  Thing t;
  t.kind = "building";
  t.x = x;
  t.y = y;
  t.z = z;
  const std::vector<double> outline = buildingRing(tile, ring);
  if (outline.size() < 6) return t;
  double cx = 0, cz = 0, girth = 0;
  measure(outline, cx, cz, girth);
  t.tile = tile.key;
  t.ref.k = "building";
  t.ref.tile = tile.key;
  t.ref.n = static_cast<int>(ring);
  t.ref.at = {round2(cx), round2(cz)};
  t.ref.len = std::round(girth * 10) / 10;
  t.record = Json::makeObject();
  t.record.set("x", Json(round2(cx)));
  t.record.set("z", Json(round2(cz)));
  Json p = Json::makeArray();
  for (const double v : outline) p.push(Json(round2(v)));
  t.record.set("p", std::move(p));
  return t;
}

long buildingAt(const LoadedTile& tile, double x, double z, double reach, const std::vector<size_t>& skip) {
  const Rings r = ringsOf(tile);
  long best = -1;
  double bestD = reach;
  for (size_t i = 0; i < r.start.size(); i++) {
    if (std::find(skip.begin(), skip.end(), i) != skip.end()) continue;
    const std::vector<double> ring = ringAt(r, i);
    if (ring.size() < 6) continue;
    Box box;
    box.take(ring, reach);
    if (!box.has(x, z)) continue;
    // (inside an outline: that building – a yard's wall inside another outline is rare enough)
    if (pointInRing(x, z, ring)) {
      const double d = -1 - toOutline(x, z, ring);
      // (of two outlines that hold the place, the one whose line is nearer: the smaller, inner one)
      if (best < 0 || bestD >= 0 || d > bestD) {
        best = static_cast<long>(i);
        bestD = d;
      }
      continue;
    }
    if (bestD < 0) continue;
    const double d = toOutline(x, z, ring);
    if (d < bestD) {
      best = static_cast<long>(i);
      bestD = d;
    }
  }
  return best;
}

long findBuilding(const LoadedTile& tile, const patch::Ref& ref, bool same) {
  if (ref.k != "building" || ref.at.size() < 2) return -1;
  const Rings r = ringsOf(tile);
  const auto fits = [&](size_t i, double& far) {
    const std::vector<double> ring = ringAt(r, i);
    if (ring.size() < 6) return false;
    double cx = 0, cz = 0, girth = 0;
    measure(ring, cx, cz, girth);
    far = std::hypot(cx - ref.at[0], cz - ref.at[1]);
    return far <= 3 && (ref.len <= 0 || std::abs(girth - ref.len) <= 0.25 * ref.len);
  };
  double far = 0;
  // its number, where the patch was made on this build and the outline there is the one meant
  if (same && ref.n >= 0 && static_cast<size_t>(ref.n) < r.start.size() && (ref.tile.empty() || ref.tile == tile.key) && fits(static_cast<size_t>(ref.n), far) && far < 0.5) return ref.n;
  // by its place and size
  long best = -1;
  double bestFar = 1e300;
  int near = 0;
  for (size_t i = 0; i < r.start.size(); i++) {
    if (!fits(i, far)) continue;
    if (far < 0.5) near++;
    if (far < bestFar) {
      bestFar = far;
      best = static_cast<long>(i);
    }
  }
  // (two outlines with the same middle and girth: not to be guessed)
  if (near > 1) return -2;
  return best;
}

Thing paintThing(double x, double y, double z, double radius) {
  Thing t;
  t.kind = "paint";
  t.x = x;
  t.y = y;
  t.z = z;
  t.tile = tileKey(gridIndex(x, TILE), gridIndex(z, TILE));
  t.ref.k = "paint";
  t.ref.at = {round2(x), round2(z)};
  t.ref.len = std::round(radius * 10) / 10;
  t.record = Json::makeObject();
  t.record.set("x", Json(round2(x)));
  t.record.set("z", Json(round2(z)));
  t.record.set("r", Json(t.ref.len));
  return t;
}

BakedGone bakedGone(const patch::PatchSet& set, const LoadedTile& tile) { return goneOf(set, tile, nullptr); }

bool bakedIsGone(const patch::PatchSet& set, const LoadedTile& tile, const patch::Ref& ref) {
  bool gone = false;
  if (ref.k == "paint" || ref.k == "path") {
    eachBakedOp(set, tile, [&](size_t, size_t, const patch::Op& o, bool) { gone = gone || patch::sameThing(o.t, ref); });
    return gone;
  }
  const long ring = findBuilding(tile, ref, true);
  if (ring < 0) return false;
  const BakedGone all = bakedGone(set, tile);
  return std::find(all.rings.begin(), all.rings.end(), static_cast<size_t>(ring)) != all.rings.end();
}

void maskBaked(TileManager& tiles, patch::PatchSet& set, LoadedTile& tile, const RoadRegen* roads, bool all) {
  std::vector<std::array<size_t, 3>> found;
  const BakedGone gone = goneOf(set, tile, &found);
  for (const auto& f : found) {
    patch::OpReport& r = set.patches[f[0]].report[f[1]];
    r.state = f[2] ? patch::OpState::Applied : patch::OpState::Orphaned;
    r.why = f[2] ? "" : "no such building is there";
  }
  // --- the buildings: those taken away, and (B1) those made anew – the baked ones out, the new ones in as an overlay ---
  std::vector<Remade> remade = remadeBuildings(set, tile, true);
  std::erase_if(remade, [&](const Remade& m) { return std::find(gone.rings.begin(), gone.rings.end(), m.ring) != gone.rings.end(); });
  std::vector<size_t> masked = gone.rings;
  for (const Remade& m : remade)
    if (!m.fresh()) masked.push_back(m.ring);
  bool hadOverlay = false;
  for (const auto& o : tile.overlays) hadOverlay = hadOverlay || o.first == "bldg";
  if (!remade.empty() || hadOverlay) overlayRemade(tiles, tile, remade, [&tiles](double x, double z) { return tiles.heightAt(x, z); }, &set);
  if (!masked.empty()) {
    const Rings r = ringsOf(tile);
    std::vector<std::vector<double>> out, others;
    Box box;
    for (size_t i = 0; i < r.start.size(); i++) {
      const bool is = std::find(masked.begin(), masked.end(), i) != masked.end();
      if (is) {
        out.push_back(ringAt(r, i));
        box.take(out.back(), ON_OUTLINE);
      }
    }
    // (the outlines that stay and come near: a wall on one of them is that building's too)
    for (size_t i = 0; i < r.start.size(); i++) {
      if (std::find(masked.begin(), masked.end(), i) != masked.end()) continue;
      std::vector<double> ring = ringAt(r, i);
      Box b;
      b.take(ring, 0);
      if (b.x1 < box.x0 || b.x0 > box.x1 || b.z1 < box.z0 || b.z0 > box.z1) continue;
      others.push_back(std::move(ring));
    }
    // (2.6.0: whose a triangle is, is asked of the mesh once – editor/tools/building_keep.h `bakedOwners`: what lies in
    // an outline or on it, of a wall on a line two buildings share the one that faces out of this one (the neighbour's
    // faces into it and stays – B1: so a house made anew in its place has no old wall with old windows in the same
    // place as its own), and the roof's triangles that hang out over the outline – eaves, their boards, their edge:
    // before, those further out than ON_OUTLINE stayed in the air when the house was changed)
    const std::unordered_set<uint64_t> mine = bakedFaces(tile, "bldg", masked);
    const std::function<bool(double, double, double, double, double, double)> wall = [&mine](double x, double y, double z, double nx, double ny, double nz) {
      return mine.count(faceKey(x, y, z, nx, ny, nz)) > 0;
    };
    tiles.maskFaces(tile.key, "bldg", wall);
    // --- 2.4 (N6): the buildings' measured details (the tile's own `fdet`, which the game draws now) and the pictures a
    // bake put on them (`skin:<asset>` of the tile's own) go with them.  A detail stands out of its wall (a balcony,
    // steps, a shop's sill – up to DETAIL_REACH): it is the building's whose outline is the nearest to it. ---
    Box near = box;
    near.x0 -= DETAIL_REACH;
    near.z0 -= DETAIL_REACH;
    near.x1 += DETAIL_REACH;
    near.z1 += DETAIL_REACH;
    std::vector<std::vector<double>> around;
    for (size_t i = 0; i < r.start.size(); i++) {
      if (std::find(masked.begin(), masked.end(), i) != masked.end()) continue;
      std::vector<double> ring = ringAt(r, i);
      Box b;
      b.take(ring, 0);
      if (b.x1 < near.x0 || b.x0 > near.x1 || b.z1 < near.z0 || b.z0 > near.z1) continue;
      around.push_back(std::move(ring));
    }
    const auto distance = [](double x, double z, const std::vector<double>& ring) { return pointInRing(x, z, ring) ? 0.0 : toOutline(x, z, ring); };
    tiles.maskFaces(tile.key, "fdet", [&](double x, double, double z, double, double, double) {
      if (!near.has(x, z)) return false;
      double mine = 1e300;
      for (const std::vector<double>& ring : out) mine = std::min(mine, distance(x, z, ring));
      if (mine > DETAIL_REACH) return false;
      for (const std::vector<double>& ring : around)
        if (distance(x, z, ring) < mine) return false;
      return true;
    });
    for (const std::string& layer : ownSkins(tile)) {
      const std::unordered_set<uint64_t> theirs = bakedFaces(tile, layer, masked);
      tiles.maskFaces(tile.key, layer, [&theirs](double x, double y, double z, double nx, double ny, double nz) { return theirs.count(faceKey(x, y, z, nx, ny, nz)) > 0; });
    }
  } else if (all) {
    tiles.mask(tile.key, "bldg", nullptr);
    tiles.mask(tile.key, "fdet", nullptr);
    for (const std::string& layer : ownSkins(tile)) tiles.mask(tile.key, layer, nullptr);
  }
  // --- the paint (the roads made anew have the paint of their old footprints masked: both hold) ---
  if (!gone.paint.empty()) {
    tiles.mask(tile.key, "mark", [&](double x, double, double z) {
      for (const auto& p : gone.paint)
        if (std::abs(x - p[0]) <= p[2] && std::abs(z - p[1]) <= p[2] && std::hypot(x - p[0], z - p[1]) <= p[2]) return true;
      return roads && roads->masked(x, z);
    });
  } else if (all) {
    if (roads && roads->tilesTouched().count(tile.key)) tiles.mask(tile.key, "mark", [&](double x, double, double z) { return roads->masked(x, z); });
    else tiles.mask(tile.key, "mark", nullptr);
  }
  // --- R4: the paths of the ground taken away – their triangles of the tile's ground (the roads made anew have theirs
  // masked there too: both hold) – and the paint of the parking areas ---
  const std::vector<std::array<double, 2>> paths = pathTrianglesGone(tile, gone.paths);
  if (!paths.empty()) {
    const auto key = [](double x, double z) { return (static_cast<int64_t>(std::llround(x * 1000)) * 73856093) ^ static_cast<int64_t>(std::llround(z * 1000)); };
    std::unordered_set<int64_t> out;
    for (const auto& p : paths) out.insert(key(p[0], p[1]));
    tiles.mask(tile.key, "ground", [&](double x, double, double z) { return out.count(key(x, z)) > 0 || (roads && roads->masked(x, z)); });
  } else if (all || !gone.paths.empty()) {
    if (roads && roads->tilesTouched().count(tile.key)) tiles.mask(tile.key, "ground", [&](double x, double, double z) { return roads->masked(x, z); });
    else tiles.mask(tile.key, "ground", nullptr);
  }
  paintParking(tiles, set, tile);
}

bool bakedRings(const patch::PatchSet& set, const LoadedTile& tile, std::vector<float>& pts, std::vector<uint16_t>& cnt, std::vector<uint8_t>& skip, bool keepSwitchedOff) {
  const BakedGone gone = bakedGone(set, tile);
  bool any = false;
  for (const bool g : gone.ringsForGood) any = any || g;
  // (B1: a building made anew has its new outline in place of the old one – unless it is taken away)
  std::vector<Remade> remade = remadeBuildings(set, tile);
  std::erase_if(remade, [&](const Remade& m) { return std::find(gone.rings.begin(), gone.rings.end(), m.ring) != gone.rings.end(); });
  // (lane F, B3: a building whose collision is switched off is out of the collisions as one deleted)
  const BuildingsOff noColl = buildingsWithoutCollision(set, tile);
  const auto collOff = [&](const Remade& m) {
    return m.fresh() ? std::find(noColl.made.begin(), noColl.made.end(), m.made) != noColl.made.end() : std::find(noColl.rings.begin(), noColl.rings.end(), m.ring) != noColl.rings.end();
  };
  if (!any && remade.empty() && noColl.empty()) return false;
  const Rings r = ringsOf(tile);
  const SectionArray* had = const_cast<LoadedTile&>(tile).data.get("collSkip");
  pts.clear();
  cnt.clear();
  std::vector<bool> sides;
  size_t side = 0;
  for (size_t i = 0; i < r.start.size(); i++) {
    const size_t n = (*r.cnt)[i];
    const auto at = std::find(gone.rings.begin(), gone.rings.end(), i);
    const bool off = std::find(noColl.rings.begin(), noColl.rings.end(), i) != noColl.rings.end();  // (lane F, B3)
    const bool away = (at != gone.rings.end() && gone.ringsForGood[static_cast<size_t>(at - gone.rings.begin())]) ||
                      std::any_of(remade.begin(), remade.end(), [&](const Remade& m) { return m.ring == i; }) || (off && !keepSwitchedOff);
    if (!away) {
      cnt.push_back(static_cast<uint16_t>(n));
      for (size_t k = 0; k < n * 2; k++) pts.push_back((*r.pts)[r.start[i] + k]);
      for (size_t k = 0; k < n; k++) sides.push_back(off || (had ? ((side + k) >> 3) < had->u8.size() && (had->u8[(side + k) >> 3] & (1 << ((side + k) & 7))) != 0 : false));
    }
    side += n;
  }
  for (const Remade& m : remade) {
    const bool off = collOff(m);
    if (m.spec.p.size() < 6 || (off && !keepSwitchedOff)) continue;
    cnt.push_back(static_cast<uint16_t>(m.spec.p.size() / 2));
    for (const double v : m.spec.p) pts.push_back(static_cast<float>(v));
    for (size_t k = 0; k < m.spec.p.size() / 2; k++) sides.push_back(off);
  }
  skip.assign((sides.size() + 7) / 8, 0);
  for (size_t i = 0; i < sides.size(); i++)
    if (sides[i]) skip[i >> 3] |= static_cast<uint8_t>(1 << (i & 7));
  return true;
}

}  // namespace fs::ed
