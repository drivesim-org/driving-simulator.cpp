// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/roadregen.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <optional>

#include "core/js.h"
#include "patch/format.h"
#include "patch/netops.h"
#include "spatial/grid.h"
#include "world/narrowing.h"
#include "worldgen/median.h"
#include "worldgen/roadmesh.h"
#include "worldgen/roadside.h"
#include "worldgen/tunnel.h"

namespace fs::ed {

namespace {

/** how far a road's picture reaches beyond its pavement (the skirt down to the ground), and a little more */
const double SKIRT_WALK = 0.5, SKIRT_PLAIN = 1.7, SLACK = 0.2;

/** how far a place is from the outline of a ring (x, z, …) */
double ringDistance(const std::vector<double>& ring, double x, double z) {
  double best = 1e300;
  const size_t n = ring.size() / 2;
  for (size_t i = 0; i < n; i++) {
    const double ax = ring[i * 2], az = ring[i * 2 + 1];
    const double bx = ring[((i + 1) % n) * 2], bz = ring[((i + 1) % n) * 2 + 1];
    const double dx = bx - ax, dz = bz - az;
    const double l2 = dx * dx + dz * dz;
    const double t = l2 > 0 ? std::clamp(((x - ax) * dx + (z - az) * dz) / l2, 0.0, 1.0) : 0;
    best = std::min(best, std::hypot(ax + dx * t - x, az + dz * t - z));
  }
  return best;
}

/** (2.6 lane n) the beds of a record's build-outs (`bo`: station, side, length, depth wanted, flags), a little more than each */
std::vector<std::array<double, 4>> bedsOf(const EdgeJson& was) {
  std::vector<std::array<double, 4>> beds;
  if (!was.bo) return beds;
  const std::vector<double>& bo = *was.bo;
  for (size_t i = 0; i + BO_STRIDE <= bo.size(); i += BO_STRIDE)
    beds.push_back({bo[i] - bo[i + 2] / 2 - 0.3, bo[i] + bo[i + 2] / 2 + 0.3, bo[i + 1] > 0 ? 1.0 : -1.0, (bo[i + 3] > 0 ? bo[i + 3] : BUILD_OUT_DEPTH) + 0.3});
  return beds;
}

}  // namespace

bool roadMemberShows(const std::string& key) { return patch::roadMemberShows(key); }

RoadRegen::RoadRegen(TileManager* tiles, World& world) : tiles_(tiles), world_(world) {}

void RoadRegen::before(const std::vector<int>& edges) { mark(edges, nullptr); }

void RoadRegen::adopt(const std::vector<int>& edges, const std::unordered_map<int, EdgeJson>& base) { mark(edges, &base); }

// --- lane A (R2): a road that is gone – what the tiles show of it is masked, nothing is made of it ---
void RoadRegen::gone(int id, const EdgeJson& was) {
  indexed_ = false;
  edges_.insert(id);
  if (roadFeet_.count(id)) return;
  const std::vector<double> line = patch::netLine(was);
  if (line.size() < 6) return;
  RoadFoot f;
  f.pl = makePolyline(line);
  f.s0 = -0.05;
  f.s1 = f.pl.len + 0.05;
  f.left = was.w / 2 + was.sl + (was.sl > 0 ? SKIRT_WALK : SKIRT_PLAIN) + SLACK;
  f.right = was.w / 2 + was.sr + (was.sr > 0 ? SKIRT_WALK : SKIRT_PLAIN) + SLACK;
  // (2.6 lane n: what stood on it goes with it)
  f.half = was.w / 2;
  f.median = was.md;
  f.deck = (was.f & (EF_BRIDGE | EF_TUNNEL)) != 0;
  f.beds = bedsOf(was);
  const double pad = std::max(f.left, f.right);
  f.minX = f.minZ = 1e300;
  f.maxX = f.maxZ = -1e300;
  for (size_t i = 0; i + 2 < line.size(); i += 3) {
    f.minX = std::min(f.minX, line[i] - pad);
    f.maxX = std::max(f.maxX, line[i] + pad);
    f.minZ = std::min(f.minZ, line[i + 2] - pad);
    f.maxZ = std::max(f.maxZ, line[i + 2] + pad);
  }
  roadFeet_.emplace(id, std::move(f));
}

void RoadRegen::cover(const std::vector<int>& edges) {
  indexed_ = false;
  for (int id : edges) {
    const int key = -(id + 1);
    roadFeet_.erase(key);
    const Edge* e = world_.edges[id];
    if (!e || e->pl.pts.size() < 6) continue;
    RoadFoot f;
    f.pl = e->pl;
    f.s0 = -0.05;
    f.s1 = e->len + 0.05;
    f.left = e->width / 2 + e->swL + (e->swL > 0 ? SKIRT_WALK : SKIRT_PLAIN) + SLACK;
    f.right = e->width / 2 + e->swR + (e->swR > 0 ? SKIRT_WALK : SKIRT_PLAIN) + SLACK;
    const double pad = std::max(f.left, f.right);
    f.minX = f.minZ = 1e300;
    f.maxX = f.maxZ = -1e300;
    for (size_t i = 0; i + 2 < e->pl.pts.size(); i += 3) {
      f.minX = std::min(f.minX, e->pl.pts[i] - pad);
      f.maxX = std::max(f.maxX, e->pl.pts[i] + pad);
      f.minZ = std::min(f.minZ, e->pl.pts[i + 2] - pad);
      f.maxZ = std::max(f.maxZ, e->pl.pts[i + 2] + pad);
    }
    roadFeet_.emplace(key, std::move(f));
  }
}
// --- lane A (R2): end ---

void RoadRegen::mark(const std::vector<int>& edges, const std::unordered_map<int, EdgeJson>* base) {
  indexed_ = false;
  // (the record the map has of a road, where a patch changed its picture before it came)
  const auto then = [&](const Edge& e) -> const EdgeJson* {
    if (!base) return nullptr;
    const auto it = base->find(e.id);
    return it == base->end() ? nullptr : &it->second;
  };
  const auto markRoad = [&](const Edge& e) {
    edges_.insert(e.id);
    if (roadFeet_.count(e.id)) return;
    const EdgeJson* was = then(e);
    const double half = std::max(e.width, was ? was->w : 0.0) / 2;
    const double swL = std::max(e.swL, was ? was->sl : 0.0), swR = std::max(e.swR, was ? was->sr : 0.0);
    RoadFoot f;
    f.pl = e.pl;
    f.s0 = e.cutA - 0.05;
    f.s1 = e.len - e.cutB + 0.05;
    // (lane A, R2: a road the map's files have with another centre line or other ends – reshaped, cut, joined, its
    //  junction made one with another: the tiles show it where the files have it, all the way to its junctions)
    if (was) {
      const std::vector<double> line = patch::netLine(*was);
      bool same = line.size() == e.pl.pts.size();
      for (size_t i = 0; same && i < line.size(); i++) same = std::abs(line[i] - e.pl.pts[i]) < 0.02;
      if (!same && line.size() >= 6) {
        f.pl = makePolyline(line);
        f.s0 = -0.05;
        f.s1 = f.pl.len + 0.05;
      }
    }
    f.left = half + swL + (swL > 0 ? SKIRT_WALK : SKIRT_PLAIN) + SLACK;
    f.right = half + swR + (swR > 0 ? SKIRT_WALK : SKIRT_PLAIN) + SLACK;
    // (2.6 lane n: what the tiles show standing on it – by the record the map's files have, else by the road as it still is)
    f.half = (was ? was->w : e.width) / 2;
    f.median = e.median | (was ? was->md : 0);
    f.deck = ((e.flags | (was ? was->f : 0)) & (EF_BRIDGE | EF_TUNNEL)) != 0;
    if (was) {
      f.beds = bedsOf(*was);
    } else if (e.narrow) {
      for (const Narrowing& n : *e.narrow) f.beds.push_back({n.s0 - 0.3, n.s1 + 0.3, static_cast<double>(n.side), n.depth + 0.3});
    }
    const double pad = std::max(f.left, f.right);
    f.minX = f.minZ = 1e300;
    f.maxX = f.maxZ = -1e300;
    for (size_t i = 0; i + 2 < e.pl.pts.size(); i += 3) {
      f.minX = std::min(f.minX, e.pl.pts[i] - pad);
      f.maxX = std::max(f.maxX, e.pl.pts[i] + pad);
      f.minZ = std::min(f.minZ, e.pl.pts[i + 2] - pad);
      f.maxZ = std::max(f.maxZ, e.pl.pts[i + 2] + pad);
    }
    roadFeet_.emplace(e.id, std::move(f));
  };
  for (int id : edges) {
    const Edge* e = world_.edges[id];
    if (!e) continue;
    markRoad(*e);
    for (const Node* n : {e->a, e->b}) {
      if (!n || n->stub) continue;
      nodes_.insert(n->id);
      for (const Arm* arm : n->arms) markRoad(*arm->edge);
      if (nodeFeet_.count(n->id) || !n->shape) continue;
      NodeFoot f;
      f.ring = n->shape->ring;
      double walk = 0;
      for (const JunctionCorner& c : n->shape->corners) walk = std::max(walk, std::max(c.swA, c.swB));
      // (a junction of roads that were wider, or had pavements, in the map's files: that much further)
      double wider = 0;
      for (const Arm* arm : n->arms) {
        const EdgeJson* was = then(*arm->edge);
        if (!was) continue;
        walk = std::max(walk, std::max(was->sl, was->sr));
        wider = std::max(wider, (was->w - arm->edge->width) / 2);
      }
      f.reach = (walk > 0.05 ? walk + SKIRT_WALK : SKIRT_PLAIN) + SLACK + wider;
      f.minX = f.minZ = 1e300;
      f.maxX = f.maxZ = -1e300;
      for (size_t i = 0; i + 1 < f.ring.size(); i += 2) {
        f.minX = std::min(f.minX, f.ring[i] - f.reach);
        f.maxX = std::max(f.maxX, f.ring[i] + f.reach);
        f.minZ = std::min(f.minZ, f.ring[i + 1] - f.reach);
        f.maxZ = std::max(f.maxZ, f.ring[i + 1] + f.reach);
      }
      nodeFeet_.emplace(n->id, std::move(f));
    }
  }
}

bool RoadRegen::bridgeMasked(double x, double z) const {
  PolyProjection at;
  for (const int id : bridgeRoads_) {
    const auto it = roadFeet_.find(id);
    if (it == roadFeet_.end()) continue;
    const RoadFoot& f = it->second;
    // (the deck's sides and parapets stand at its edge: a little beyond the road's footprint)
    const double more = 1.5;
    if (x < f.minX - more || x > f.maxX + more || z < f.minZ - more || z > f.maxZ + more) continue;
    projectOnPolyline(f.pl, x, z, at);
    if (at.s < f.s0 - more || at.s > f.s1 + more) continue;
    if (at.off <= f.left + more && -at.off <= f.right + more) return true;
  }
  return false;
}

namespace {
/** the grid of the footprints' index (metres) */
const double CELL = 32;
long long cellKey(int ix, int iz) { return (static_cast<long long>(ix) << 32) ^ static_cast<unsigned>(iz); }
}  // namespace

void RoadRegen::index() const {
  roadCells_.clear();
  nodeCells_.clear();
  const auto put = [](auto& cells, const auto* f) {
    const int x0 = static_cast<int>(std::floor(f->minX / CELL)), x1 = static_cast<int>(std::floor(f->maxX / CELL));
    const int z0 = static_cast<int>(std::floor(f->minZ / CELL)), z1 = static_cast<int>(std::floor(f->maxZ / CELL));
    for (int ix = x0; ix <= x1; ix++)
      for (int iz = z0; iz <= z1; iz++) cells[cellKey(ix, iz)].push_back(f);
  };
  for (const auto& entry : roadFeet_) put(roadCells_, &entry.second);
  for (const auto& entry : nodeFeet_) put(nodeCells_, &entry.second);
  indexed_ = true;
}

bool RoadRegen::masked(double x, double z) const {
  if (!indexed_) index();
  const long long key = cellKey(static_cast<int>(std::floor(x / CELL)), static_cast<int>(std::floor(z / CELL)));
  PolyProjection at;
  if (const auto it = roadCells_.find(key); it != roadCells_.end())
    for (const RoadFoot* p : it->second) {
      const RoadFoot& f = *p;
      if (x < f.minX || x > f.maxX || z < f.minZ || z > f.maxZ) continue;
      projectOnPolyline(f.pl, x, z, at);
      if (at.s < f.s0 || at.s > f.s1) continue;
      if (at.off <= f.left && -at.off <= f.right && at.d2 <= std::max(f.left, f.right) * std::max(f.left, f.right)) return true;
    }
  if (const auto it = nodeCells_.find(key); it != nodeCells_.end())
    for (const NodeFoot* p : it->second) {
      const NodeFoot& f = *p;
      if (x < f.minX || x > f.maxX || z < f.minZ || z > f.maxZ) continue;
      if (pointInRing(x, z, f.ring) || ringDistance(f.ring, x, z) <= f.reach) return true;
    }
  return false;
}

void RoadRegen::after() {
  // (lane B, R4: what a patch made and is gone again masks nothing any more)
  if (forgetGone() && edges_.empty() && nodes_.empty()) {
    clear();
    return;
  }
  if (edges_.empty() && nodes_.empty()) return;
  // the tiles everything lies in: the footprints then and the roads now
  double minX = 1e300, minZ = 1e300, maxX = -1e300, maxZ = -1e300;
  const auto grow = [&](double x0, double z0, double x1, double z1) {
    minX = std::min(minX, x0);
    minZ = std::min(minZ, z0);
    maxX = std::max(maxX, x1);
    maxZ = std::max(maxZ, z1);
  };
  for (const auto& f : roadFeet_) grow(f.second.minX, f.second.minZ, f.second.maxX, f.second.maxZ);
  for (const auto& f : nodeFeet_) grow(f.second.minX, f.second.minZ, f.second.maxX, f.second.maxZ);
  for (int id : edges_) {
    const Edge* e = world_.edges[id];
    if (!e) continue;
    const double pad = e->width / 2 + std::max(e->swL, e->swR) + 3;
    for (size_t i = 0; i + 2 < e->pl.pts.size(); i += 3) grow(e->pl.pts[i] - pad, e->pl.pts[i + 2] - pad, e->pl.pts[i] + pad, e->pl.pts[i + 2] + pad);
  }
  gx0_ = gridIndex(minX, TILE);
  gz0_ = gridIndex(minZ, TILE);
  const int gx1 = gridIndex(maxX, TILE) + 1, gz1 = gridIndex(maxZ, TILE) + 1;
  made_ = std::make_unique<gen::TileSet>(gridStart(gx0_, TILE), gridStart(gz0_, TILE), gridStart(gx1, TILE), gridStart(gz1, TILE), TILE);
  gen::RoadMeshOptions opt;
  if (tiles_) opt.ground = [this](double x, double z) { return tiles_->heightAt(x, z); };
  opt.verges = verges;  // (lane H, N7)
  gen::RoadMesher mesher(world_, *made_, std::move(opt));
  // (in the order of the map's build: the roads, the junctions, the markings, the crossings)
  // a road is meshed where both its junctions are whole – at the rim of what is loaded its ends are not known
  const auto whole = [](const Edge& e) { return e.a && e.b && !e.a->stub && !e.b->stub; };
  for (int id : edges_)
    if (const Edge* e = world_.edges[id]; e && whole(*e)) mesher.edge(*e);
  for (int id : nodes_)
    if (const Node* n = world_.nodes[id]; n && !n->stub) mesher.junction(*n);
  for (int id : edges_)
    if (const Edge* e = world_.edges[id]; e && whole(*e)) mesher.markings(*e);
  for (int id : edges_)
    if (const Edge* e = world_.edges[id]; e && whole(*e)) mesher.crossingsOf(*e);
  // --- 2.6 lane n --- (the structures the mesher made so far are the bridges' – drawn from `bridges_`; what comes into
  // them from here on stands on the roads: the build-outs' shrubs and beacons, the medians' hedges and their walls)
  for (const auto& t : made_->tiles) {
    t->struct_.pos.clear();
    t->struct_.a8.clear();
    t->struct_.a16.clear();
    t->struct_.idx.clear();
    t->struct_.own.clear();  // (2.6.x maps lane, G6)
    t->collSeg.clear();
    t->trees.clear();
  }
  // --- lane n: end ---
  // … and the street detail (worldgen/streetpaint.h): teeth of tables, build-outs, zigzags, texts; mouths, cycle crossings
  gen::StreetDetailStats& detail = detail_;
  detail = gen::StreetDetailStats();
  for (int id : edges_)
    if (const Edge* e = world_.edges[id]; e && whole(*e)) gen::streetDetailOf(world_, *made_, *e, detail);
  for (int id : nodes_)
    if (const Node* n = world_.nodes[id]; n && !n->stub) gen::streetDetailAt(world_, *made_, *n, detail);
  // … and the medians of the dual roads among them (worldgen/median.h; their trees and cars are the tiles' lists')
  gen::MedianStats medians;
  for (int id : edges_)
    if (const Edge* e = world_.edges[id]; e && whole(*e)) gen::medianOf(world_, *made_, *e, medians);
  // --- 2.6 lane n --- (the tree bulbs of the parking strips: their beds; the trees of all of it are the tiles' lists' –
  // editor/tools/streetthings.h –, and where a median has or had a hedge the tiles' own is masked out: how far it reaches)
  for (int id : edges_)
    if (const Edge* e = world_.edges[id]; e && whole(*e)) gen::treeBulbsOf(world_, *made_, *e);
  hedgeReach_.clear();
  for (int id : edges_) {
    const Edge* e = world_.edges[id];
    const auto foot = roadFeet_.find(id);
    if (!e || !whole(*e) || foot == roadFeet_.end() || (e->lanesF > 0 && e->lanesB > 0)) continue;
    if (!((foot->second.median | e->median) & MEDIAN_HEDGE)) continue;
    // (as the median's generator looks across: every 4 m between the cuts)
    HedgeBand band;
    band.side = gen::medianSide(*e);
    band.s0 = e->cutA + 1;
    band.s1 = e->len - e->cutB - 1;
    if (band.s1 - band.s0 < 4) continue;
    const int n = static_cast<int>(std::max(1.0, std::ceil((band.s1 - band.s0) / 4)));
    bool any = false;
    for (int i = 0; i <= n; i++) {
      const std::optional<gen::MedianCut> c = gen::lookAcross(world_, *e, band.s0 + ((band.s1 - band.s0) * i) / n);
      band.mid.push_back(c ? (c->g0 + c->g1) / 2 : JS_NAN);
      any = any || c.has_value();
    }
    if (any) hedgeReach_[id] = std::move(band);
  }
  // --- lane n: end ---
  // the bridges' structures by themselves (the mesher puts the road's surface beside them: not used)
  bridges_ = std::make_unique<gen::TileSet>(gridStart(gx0_, TILE), gridStart(gz0_, TILE), gridStart(gx1, TILE), gridStart(gz1, TILE), TILE);
  {
    gen::RoadMeshOptions bopt;
    if (tiles_) bopt.ground = [this](double x, double z) { return tiles_->heightAt(x, z); };
    gen::RoadMesher bm(world_, *bridges_, std::move(bopt));
    bridgeRoads_.clear();
    for (int id : edges_)
      if (const Edge* e = world_.edges[id]; e && whole(*e) && (e->flags & EF_BRIDGE)) {
        bm.edge(*e);
        bridgeRoads_.insert(id);
      }
  }
  // --- 2.4, lane x (N2): roads below the ground – cuttings and tunnels: their walls, tubes and portals with the
  // bridges' structures, the terrain opened over them (worldgen/tunnel.h) ---
  openRoads_.clear();
  tunnels_ = gen::TunnelStats();
  if (tiles_) {
    const auto ground = [this](double x, double z) { return tiles_->heightAt(x, z); };
    for (int id : edges_)
      if (const Edge* e = world_.edges[id]; e && whole(*e) && ((e->flags & EF_TUNNEL) || gen::belowGround(*e, ground))) {
        gen::tunnelOf(*e, *bridges_, ground, tunnels_);
        openRoads_.insert(id);
      }
  }
  // --- lane x: end ---
  // into the tiles: those that hold something now, and those that held something before
  std::set<std::string> now;
  for (int ix = gx0_; ix < gx1; ix++)
    for (int iz = gz0_; iz < gz1; iz++) now.insert(tileKey(ix, iz));
  std::set<std::string> all = touched_;
  all.insert(now.begin(), now.end());
  touched_ = now;
  for (const std::string& key : all) apply(key);
}

void RoadRegen::apply(const std::string& key) {
  if (!tiles_ || !tiles_->tiles.count(key)) return;
  const size_t bar = key.find('_');
  const int ix = std::atoi(key.substr(0, bar).c_str()), iz = std::atoi(key.substr(bar + 1).c_str());
  gen::TileData* t = made_ && touched_.count(key) ? made_->find(ix - gx0_, iz - gz0_) : nullptr;
  static const std::vector<double> none;
  static const std::vector<uint32_t> noIdx;
  // (the overlays of before away first: the mask is of the tile's own mesh – the only one of its name then)
  tiles_->overlay(key, "ground", none, noIdx, none);
  tiles_->overlay(key, "mark", none, noIdx, none);
  // the baked triangles of what was made anew: out (all of them back where nothing is made anew any more)
  const double x0 = gridStart(ix, TILE), z0 = gridStart(iz, TILE);
  bool any = false;
  for (const auto& f : roadFeet_) any = any || !(f.second.maxX < x0 || f.second.minX > x0 + TILE || f.second.maxZ < z0 || f.second.minZ > z0 + TILE);
  for (const auto& f : nodeFeet_) any = any || !(f.second.maxX < x0 || f.second.minX > x0 + TILE || f.second.maxZ < z0 || f.second.minZ > z0 + TILE);
  if (any) {
    const auto gone = [this](double x, double, double z) { return masked(x, z); };
    tiles_->mask(key, "ground", gone);
    tiles_->mask(key, "mark", gone);
  } else {
    tiles_->mask(key, "ground", nullptr);
    tiles_->mask(key, "mark", nullptr);
  }
  if (t) {
    tiles_->overlay(key, "ground", t->ground.pos, t->ground.idx, t->ground.a8);
    putPaint(key, t);
  }
  // the bridges: the tiles' own structures out in their footprints, those made anew in
  gen::TileData* b = bridges_ && touched_.count(key) ? bridges_->find(ix - gx0_, iz - gz0_) : nullptr;
  tiles_->overlay(key, "struct", none, noIdx, none);
  // --- 2.6 lane n --- (with them what stands on the roads made anew: hedges, shrubs, beacons – the tiles' own out, those made anew in)
  if (any || !bridgeRoads_.empty()) tiles_->mask(key, "struct", [this](double x, double y, double z) { return bridgeMasked(x, z) || furnitureMasked(x, y, z); });
  else tiles_->mask(key, "struct", nullptr);
  const bool furniture = t && !t->struct_.idx.empty();
  if (b && furniture) {
    std::vector<double> pos = b->struct_.pos, a8 = b->struct_.a8;
    std::vector<uint32_t> idx = b->struct_.idx;
    const uint32_t first = static_cast<uint32_t>(b->struct_.pos.size() / 3);
    pos.insert(pos.end(), t->struct_.pos.begin(), t->struct_.pos.end());
    a8.insert(a8.end(), t->struct_.a8.begin(), t->struct_.a8.end());
    for (const uint32_t i : t->struct_.idx) idx.push_back(first + i);
    tiles_->overlay(key, "struct", pos, idx, a8);
  } else if (furniture) {
    tiles_->overlay(key, "struct", t->struct_.pos, t->struct_.idx, t->struct_.a8);
  } else if (b) {
    tiles_->overlay(key, "struct", b->struct_.pos, b->struct_.idx, b->struct_.a8);
  }
  // --- lane n: end ---
  // (2.5.0, lane z: the lamps of the tunnels made anew – shining by themselves)
  if (b) tiles_->overlay(key, "glow", b->glow.pos, b->glow.idx, b->glow.a8);
  else tiles_->overlay(key, "glow", none, noIdx, none);
  // (2.4, lane x – N2: the walls of the bridges and tunnels made anew stop a car as the map's own do)
  // (2.6 lane n: … and the hedges of the medians made anew)
  if (walls) {
    if (b && !b->collSeg.empty() && t && !t->collSeg.empty()) {
      std::vector<double> both = b->collSeg;
      both.insert(both.end(), t->collSeg.begin(), t->collSeg.end());
      walls(key, &both);
    } else if (t && !t->collSeg.empty()) {
      walls(key, &t->collSeg);
    } else {
      walls(key, b && !b->collSeg.empty() ? &b->collSeg : nullptr);
    }
  }
  // (2.4, lane x – N2: the terrain opened over the roads below the ground)
  if (!openRoads_.empty()) tiles_->mask(key, "terrain", [this](double x, double y, double z) { return terrainOpened(x, y, z); });
  else tiles_->mask(key, "terrain", nullptr);
}

// --- 2.6 lane n ---
bool RoadRegen::furnitureMasked(double x, double y, double z) const {
  if (!indexed_) index();
  const auto it = roadCells_.find(cellKey(static_cast<int>(std::floor(x / CELL)), static_cast<int>(std::floor(z / CELL))));
  // (no road's footprint in the cell: the median of a wide dual road may still lie there)
  if (it == roadCells_.end()) return hedgeMasked(x, y, z);
  PolyProjection at;
  PolySample on;
  for (const RoadFoot* p : it->second) {
    const RoadFoot& f = *p;
    if (f.deck || f.beds.empty() || x < f.minX || x > f.maxX || z < f.minZ || z > f.maxZ) continue;
    projectOnPolyline(f.pl, x, z, at);
    // on a build-out's bed: its shrub, its beacon
    for (const std::array<double, 4>& bed : f.beds) {
      if (at.s < bed[0] || at.s > bed[1]) continue;
      const double off = at.off * bed[2];
      if (off < f.half - bed[3] || off > f.half + 0.15) continue;
      samplePolyline(f.pl, std::clamp(at.s, 0.0, f.pl.len), on);
      if (y >= on.y - 0.4 && y <= on.y + 2.5) return true;
    }
  }
  return hedgeMasked(x, y, z);
}

bool RoadRegen::hedgeMasked(double x, double y, double z) const {
  PolyProjection at;
  PolySample on;
  // where the hedge stands in the median of a carriageway (the footprints of `cover` have none: negative keys)
  for (const auto& [id, band] : hedgeReach_) {
    const auto foot = roadFeet_.find(id);
    if (foot == roadFeet_.end() || band.mid.empty()) continue;
    const RoadFoot& f = foot->second;
    const double pad = 62;
    if (x < f.minX - pad || x > f.maxX + pad || z < f.minZ - pad || z > f.maxZ + pad) continue;
    projectOnPolyline(f.pl, x, z, at);
    if (at.s < band.s0 - 0.5 || at.s > band.s1 + 0.5) continue;
    const double share = std::clamp((at.s - band.s0) / (band.s1 - band.s0), 0.0, 1.0);
    const double mid = band.mid[std::min(band.mid.size() - 1, static_cast<size_t>(std::lround(share * static_cast<double>(band.mid.size() - 1))))];
    // (the hedge is 0.9 m wide: that and a little more, either side of the median's middle)
    if (!(mid == mid) || std::abs(at.off * band.side - mid) > 0.8) continue;
    samplePolyline(f.pl, std::clamp(at.s, 0.0, f.pl.len), on);
    if (y >= on.y - 0.6 && y <= on.y + 2.0) return true;
  }
  return false;
}

const gen::TileData* RoadRegen::furnitureOf(const std::string& key) const {
  if (!made_ || !touched_.count(key)) return nullptr;
  const size_t bar = key.find('_');
  if (bar == std::string::npos) return nullptr;
  return made_->find(std::atoi(key.substr(0, bar).c_str()) - gx0_, std::atoi(key.substr(bar + 1).c_str()) - gz0_);
}

size_t RoadRegen::furnitureTriangles(const std::string& key) const {
  const gen::TileData* t = furnitureOf(key);
  return t ? t->struct_.idx.size() / 3 : 0;
}

const std::vector<double>* RoadRegen::furnitureWallsOf(const std::string& key) const {
  const gen::TileData* t = furnitureOf(key);
  return t && !t->collSeg.empty() ? &t->collSeg : nullptr;
}

size_t RoadRegen::furnitureWalls(const std::string& key) const {
  const gen::TileData* t = furnitureOf(key);
  return t ? t->collSeg.size() / 5 : 0;
}
// --- lane n: end ---

// --- 2.4, lane x (N2) ---
bool RoadRegen::terrainOpened(double x, double y, double z) const {
  const auto ground = [this](double gx, double gz) { return tiles_ ? tiles_->heightAt(gx, gz) : JS_NAN; };
  for (int id : openRoads_)
    if (const Edge* e = world_.edges[id]; e && gen::terrainOpen(*e, x, y, z, ground)) return true;
  return false;
}
// --- lane x: end ---

void RoadRegen::putPaint(const std::string& key, const gen::TileData* t) {
  static const std::vector<double> none;
  static const std::vector<uint32_t> noIdx;
  if (!t) {
    tiles_->overlay(key, "mark", none, noIdx, none);
    return;
  }
  const std::vector<std::array<double, 3>> gone = paintGone ? paintGone(key) : std::vector<std::array<double, 3>>{};
  if (gone.empty()) {
    tiles_->overlay(key, "mark", t->mark.pos, t->mark.idx, t->mark.a8);
    return;
  }
  // (a triangle goes by its middle – as the baked paint's mask takes it: editor/tools/baked.cpp)
  std::vector<uint32_t> idx;
  const std::vector<double>& p = t->mark.pos;
  for (size_t k = 0; k + 2 < t->mark.idx.size(); k += 3) {
    double x = 0, z = 0;
    for (size_t c = 0; c < 3; c++) {
      x += p[t->mark.idx[k + c] * 3] / 3;
      z += p[t->mark.idx[k + c] * 3 + 2] / 3;
    }
    bool out = false;
    for (const auto& g : gone) out = out || std::hypot(x - g[0], z - g[1]) <= g[2];
    if (!out) idx.insert(idx.end(), t->mark.idx.begin() + static_cast<long>(k), t->mark.idx.begin() + static_cast<long>(k) + 3);
  }
  tiles_->overlay(key, "mark", t->mark.pos, idx, t->mark.a8);
}

void RoadRegen::repaint(const std::string& key) {
  if (!tiles_ || !tiles_->tiles.count(key) || !touched_.count(key) || !made_) return;
  const size_t bar = key.find('_');
  const int ix = std::atoi(key.substr(0, bar).c_str()), iz = std::atoi(key.substr(bar + 1).c_str());
  putPaint(key, made_->find(ix - gx0_, iz - gz0_));
}

void RoadRegen::tileCame(const std::string& key) {
  if (touched_.count(key)) apply(key);
}

// --- lane B (R4, for lane A): the mask follows the roads as they are now ---
bool RoadRegen::forgetGone() {
  indexed_ = false;
  bool any = false;
  for (auto it = roadFeet_.begin(); it != roadFeet_.end();) {
    // (`cover`'s footprints are under −(number + 1): where a road lies now – gone with it)
    const int id = it->first >= 0 ? it->first : -(it->first + 1);
    const bool made = it->first < 0 || (firstEdge >= 0 && id >= firstEdge);
    if (made && !world_.edges[id]) {
      if (it->first >= 0) edges_.erase(id);
      it = roadFeet_.erase(it);
      any = true;
    } else {
      ++it;
    }
  }
  for (auto it = edges_.begin(); it != edges_.end();) {
    if (firstEdge >= 0 && *it >= firstEdge && !world_.edges[*it] && !roadFeet_.count(*it)) {
      it = edges_.erase(it);
      any = true;
    } else {
      ++it;
    }
  }
  if (firstNode >= 0)
    for (auto it = nodes_.begin(); it != nodes_.end();) {
      const Node* n = world_.nodes[*it];
      if (*it >= firstNode && (!n || n->stub)) {
        nodeFeet_.erase(*it);
        it = nodes_.erase(it);
        any = true;
      } else {
        ++it;
      }
    }
  return any;
}
// --- lane B (R4): end ---

void RoadRegen::clear() {
  edges_.clear();
  nodes_.clear();
  indexed_ = false;
  roadFeet_.clear();
  nodeFeet_.clear();
  made_.reset();
  bridges_.reset();
  bridgeRoads_.clear();
  openRoads_.clear();  // (2.4, lane x)
  hedgeReach_.clear();  // (2.6 lane n)
  const std::set<std::string> all = touched_;
  touched_.clear();
  for (const std::string& key : all) apply(key);
}

}  // namespace fs::ed
