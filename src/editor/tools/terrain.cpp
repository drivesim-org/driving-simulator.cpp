// SPDX-License-Identifier: AGPL-3.0-only
/** The ground shaped – the editor's side of slice R5 (see terrain.h; lane C). */
#include "editor/tools/terrain.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "core/geom.h"
#include "patch/netops.h"
#include "patch/terrain.h"
#include "render/terrainedit.h"
#include "spatial/grid.h"
#include "world/types.h"

namespace fs::ed {

namespace {

constexpr double PI_ = 3.141592653589793;

double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
double smooth01(double t) {
  t = clamp01(t);
  return t * t * (3 - 2 * t);
}
double rnd2(double v) { return std::round(v * 100) / 100; }

/** value noise of a seed at (x, z) in cells of one: −1 … 1, smooth */
double hash01(int seed, int i, int j) {
  uint32_t h = static_cast<uint32_t>(seed) * 374761393u + static_cast<uint32_t>(i) * 668265263u + static_cast<uint32_t>(j) * 2246822519u;
  h = (h ^ (h >> 13)) * 1274126177u;
  h ^= h >> 16;
  return (h & 0xffffff) / static_cast<double>(0xffffff);
}
double noise(int seed, double x, double z) {
  const double fx = std::floor(x), fz = std::floor(z);
  const int i = static_cast<int>(fx), j = static_cast<int>(fz);
  const double tx = smooth01(x - fx), tz = smooth01(z - fz);
  const double a = hash01(seed, i, j), b = hash01(seed, i + 1, j), c = hash01(seed, i, j + 1), d = hash01(seed, i + 1, j + 1);
  return ((a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * tz) * 2 - 1;
}

/** how far a place lies from a road's centre line, sideways or beyond its end; the station and the side's reach */
struct Beside {
  double s = 0;
  double lat = 1e300;
  double reach = 0;
  double off = 0;
};
Beside besideRoad(const Edge& e, double x, double z) {
  Beside b;
  if (e.pl.pts.size() < 6) return b;
  PolyProjection pr;
  projectOnPolyline(e.pl, x, z, pr);
  b.s = pr.s;
  b.off = pr.off;
  b.lat = std::sqrt(std::max(pr.d2, pr.off * pr.off));
  b.reach = e.width / 2 + std::max(0.0, pr.off >= 0 ? e.swL : e.swR);
  return b;
}

/** the distance of a place from a ring's edge (0 inside) */
double ringDistance(const std::vector<double>& ring, double x, double z) {
  if (ring.size() < 6) return 1e300;
  if (pointInRing(x, z, ring)) return 0;
  double best = 1e300;
  const size_t c = ring.size() / 2;
  for (size_t i = 0; i < c; i++) {
    const size_t k = (i + 1) % c;
    const double ax = ring[i * 2], az = ring[i * 2 + 1], bx = ring[k * 2], bz = ring[k * 2 + 1];
    const double dx = bx - ax, dz = bz - az, l2 = dx * dx + dz * dz;
    const double t = l2 > 0 ? clamp01(((x - ax) * dx + (z - az) * dz) / l2) : 0;
    best = std::min(best, std::hypot(x - ax - dx * t, z - az - dz * t));
  }
  return best;
}

bool keeps(const Edge& e) { return (e.flags & (EF_BRIDGE | EF_TUNNEL)) == 0 && e.pl.pts.size() >= 6; }

/** the loaded tile a place lies in */
LoadedTile* tileAtPlace(TileManager& tiles, double x, double z) {
  const auto it = tiles.tiles.find(tileKey(gridIndex(x, TILE), gridIndex(z, TILE)));
  return it == tiles.tiles.end() || !it->second ? nullptr : it->second.get();
}

}  // namespace

// --- the brushes and forms ---------------------------------------------------------------------------------------

double brushFalloff(double d, double radius) {
  if (!(radius > 0) || d >= radius) return 0;
  const double t = d / radius;
  return (1 - t * t) * (1 - t * t);
}

double brushDelta(const TerrainBrush& b, double d, double y, double around, double keep) {
  const double f = brushFalloff(d, b.radius) * clamp01(keep);
  if (f <= 0) return 0;
  if (b.tool == "raise") return b.strength * f;
  if (b.tool == "lower") return -b.strength * f;
  const double share = clamp01(b.strength);
  if (b.tool == "flatten") return b.height == b.height ? (b.height - y) * share * f : 0;
  if (b.tool == "smooth") return around == around ? (around - y) * share * f : 0;
  return 0;
}

double mountainAt(const std::string& form, double dx, double dz, double radius, double peak, int seed) {
  if (!(radius > 0)) return 0;
  const double r = std::hypot(dx, dz);
  if (r >= radius) return 0;
  const double t = r / radius;
  if (form == "cone") {
    // straight flanks, a soft foot
    return peak * (1 - t) * (t > 0.8 ? smooth01((1 - t) / 0.2) : 1);
  }
  // a dome: cos² of the distance
  double h = peak * std::pow(std::cos(t * PI_ / 2), 2);
  if (form == "rugged") {
    // value noise, stronger on the flanks than at the top and nothing at the foot (the same for every seed's game)
    const double a = std::atan2(dz, dx);
    const double n1 = noise(seed, dx / (radius * 0.35) + 17.3, dz / (radius * 0.35) - 5.1);
    const double n2 = noise(seed + 7, dx / (radius * 0.12) - 3.7, dz / (radius * 0.12) + 9.4);
    const double ridges = noise(seed + 13, std::cos(a) * 3 + 11, std::sin(a) * 3 - 4);
    h *= 1 + 0.25 * ridges * smooth01(t * 2.5);
    h += peak * (0.12 * n1 + 0.05 * n2) * std::sin(t * PI_);
    h = std::max(0.0, h);
  }
  return h;
}

double ringDepth(const std::vector<double>& ring) {
  if (ring.size() < 6) return 0;
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  for (size_t i = 0; i + 1 < ring.size(); i += 2) {
    x0 = std::min(x0, ring[i]);
    x1 = std::max(x1, ring[i]);
    z0 = std::min(z0, ring[i + 1]);
    z1 = std::max(z1, ring[i + 1]);
  }
  double best = 0;
  const int k = 24;
  for (int j = 0; j <= k; j++)
    for (int i = 0; i <= k; i++) {
      const double x = x0 + (x1 - x0) * i / k, z = z0 + (z1 - z0) * j / k;
      if (!pointInRing(x, z, ring)) continue;
      // (the distance to the edge from inside)
      double d = 1e300;
      const size_t c = ring.size() / 2;
      for (size_t a = 0; a < c; a++) {
        const size_t b = (a + 1) % c;
        const double ax = ring[a * 2], az = ring[a * 2 + 1], dx = ring[b * 2] - ax, dz = ring[b * 2 + 1] - az, l2 = dx * dx + dz * dz;
        const double t = l2 > 0 ? clamp01(((x - ax) * dx + (z - az) * dz) / l2) : 0;
        d = std::min(d, std::hypot(x - ax - dx * t, z - az - dz * t));
      }
      best = std::max(best, d);
    }
  return best;
}

double outlineHillAt(const std::vector<double>& ring, double x, double z, double peak, double depth) {
  if (ring.size() < 6 || !(depth > 0) || !pointInRing(x, z, ring)) return 0;
  double d = 1e300;
  const size_t c = ring.size() / 2;
  for (size_t a = 0; a < c; a++) {
    const size_t b = (a + 1) % c;
    const double ax = ring[a * 2], az = ring[a * 2 + 1], dx = ring[b * 2] - ax, dz = ring[b * 2 + 1] - az, l2 = dx * dx + dz * dz;
    const double t = l2 > 0 ? clamp01(((x - ax) * dx + (z - az) * dz) / l2) : 0;
    d = std::min(d, std::hypot(x - ax - dx * t, z - az - dz * t));
  }
  return peak * smooth01(d / depth);
}

double rampAt(double ax, double az, double ha, double bx, double bz, double hb, double width, double blend, double x, double z, double& height) {
  const double dx = bx - ax, dz = bz - az, l = std::hypot(dx, dz);
  if (!(l > 0.5)) return 0;
  const double ux = dx / l, uz = dz / l;
  const double along = (x - ax) * ux + (z - az) * uz, side = std::abs(-(x - ax) * uz + (z - az) * ux);
  const double u = clamp01(along / l);
  height = ha + (hb - ha) * u;
  const double beyond = along < 0 ? -along : along > l ? along - l : 0;
  const double out = std::max(side - width / 2, 0.0) + beyond;
  return blend > 0 ? 1 - smooth01(out / blend) : out <= 0 ? 1 : 0;
}

// --- what keeps the roads ------------------------------------------------------------------------------------------

RoadKeep::RoadKeep(const World* w, double minX, double minZ, double maxX, double maxZ, std::unordered_set<int> follow, bool followAll) {
  if (!w) return;
  const double pad = KEEP_BLEND + 12;
  w->edgesInBox(minX - pad, minZ - pad, maxX + pad, maxZ + pad, [&](const Edge& e) {
    if (e.pl.pts.size() < 6) return;
    roads.push_back(&e);
    if (followAll || follow.count(e.id) || !keeps(e)) return;
    keep_.push_back(&e);
  });
  if (followAll) return;
  w->nodesInBox(minX - pad, minZ - pad, maxX + pad, maxZ + pad, [&](const Node& n) {
    if (!n.shape || n.shape->ring.size() < 6) return;
    // (a junction all of whose roads follow goes with them)
    bool kept = n.arms.empty();
    for (const Arm* a : n.arms) kept = kept || (a->edge && !follow.count(a->edge->id) && keeps(*a->edge));
    if (kept) nodes_.push_back(&n);
  });
}

double RoadKeep::weight(double x, double z) const {
  double w = 1;
  for (const Edge* e : keep_) {
    if (x < e->minX - KEEP_BLEND - 12 || x > e->maxX + KEEP_BLEND + 12 || z < e->minZ - KEEP_BLEND - 12 || z > e->maxZ + KEEP_BLEND + 12) continue;
    const Beside b = besideRoad(*e, x, z);
    w = std::min(w, clamp01((b.lat - b.reach - 0.5) / KEEP_BLEND));
    if (w <= 0) return 0;
  }
  for (const Node* n : nodes_) {
    // (the junction's area and the pavements round its corners)
    const double d = ringDistance(n->shape->ring, x, z);
    w = std::min(w, clamp01((d - 3) / KEEP_BLEND));
    if (w <= 0) return 0;
  }
  // --- 2.6 lane n --- (the houses: none of the change under them and a metre round their walls)
  for (const House& h : houses_) {
    if (x < h.minX - KEEP_BLEND - 1 || x > h.maxX + KEEP_BLEND + 1 || z < h.minZ - KEEP_BLEND - 1 || z > h.maxZ + KEEP_BLEND + 1) continue;
    w = std::min(w, clamp01((ringDistance(h.ring, x, z) - 1) / KEEP_BLEND));
    if (w <= 0) return 0;
  }
  // --- lane n: end ---
  return w;
}

// --- 2.6 lane n ---
void RoadKeep::keepRing(const std::vector<double>& ring) {
  if (ring.size() < 6) return;
  House h;
  h.ring = ring;
  h.minX = h.minZ = 1e300;
  h.maxX = h.maxZ = -1e300;
  for (size_t i = 0; i + 1 < ring.size(); i += 2) {
    h.minX = std::min(h.minX, ring[i]);
    h.maxX = std::max(h.maxX, ring[i]);
    h.minZ = std::min(h.minZ, ring[i + 1]);
    h.maxZ = std::max(h.maxZ, ring[i + 1]);
  }
  houses_.push_back(std::move(h));
}

size_t RoadKeep::keepHouses(const TileManager* tiles, double minX, double minZ, double maxX, double maxZ) {
  if (!tiles) return 0;
  const double pad = KEEP_BLEND + 1;
  size_t came = 0;
  for (const auto& entry : tiles->tiles) {
    if (!entry.second) continue;
    LoadedTile& t = *entry.second;
    const TileHeader& hd = t.header;
    if (hd.cx + hd.size / 2 + 60 < minX || hd.cx - hd.size / 2 - 60 > maxX || hd.cz + hd.size / 2 + 60 < minZ || hd.cz - hd.size / 2 - 60 > maxZ) continue;
    const SectionArray* pts = t.data.get("collPts");
    const SectionArray* cnt = t.data.get("collCnt");
    if (!pts || !cnt || pts->type != SectionType::F32 || cnt->type != SectionType::U16) continue;
    size_t at = 0;
    for (const uint16_t c : cnt->u16) {
      if (at + static_cast<size_t>(c) * 2 > pts->f32.size()) break;
      std::vector<double> ring;
      double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
      for (size_t i = 0; i < c; i++) {
        const double px = pts->f32[at + i * 2], pz = pts->f32[at + i * 2 + 1];
        ring.push_back(px);
        ring.push_back(pz);
        x0 = std::min(x0, px);
        x1 = std::max(x1, px);
        z0 = std::min(z0, pz);
        z1 = std::max(z1, pz);
      }
      at += static_cast<size_t>(c) * 2;
      if (c < 3 || x1 + pad < minX || x0 - pad > maxX || z1 + pad < minZ || z0 - pad > maxZ) continue;
      keepRing(ring);
      came++;
    }
  }
  return came;
}
// --- lane n: end ---

// --- a change of the ground ------------------------------------------------------------------------------------------

int TerrainChange::change(double minX, double minZ, double maxX, double maxZ, const std::function<double(double x, double z, double y)>& delta) {
  if (!tiles_ || !(minX <= maxX) || !(minZ <= maxZ)) return 0;
  struct Point {
    LoadedTile* tile;
    size_t k;
    float d;
  };
  std::vector<Point> points;
  for (int ix = gridIndex(minX, TILE); ix <= gridIndex(maxX, TILE); ix++)
    for (int iz = gridIndex(minZ, TILE); iz <= gridIndex(maxZ, TILE); iz++) {
      const auto it = tiles_->tiles.find(tileKey(ix, iz));
      if (it == tiles_->tiles.end() || !it->second) continue;
      LoadedTile& t = *it->second;
      const TileHeader& h = t.header;
      const int n = h.terrainN;
      if (n < 2 || t.heights.size() != static_cast<size_t>(n) * static_cast<size_t>(n)) continue;
      const double step = h.size / (n - 1), x0 = h.cx - h.size / 2, z0 = h.cz - h.size / 2;
      const int i0 = std::max(0, static_cast<int>(std::ceil((minX - x0) / step))), i1 = std::min(n - 1, static_cast<int>(std::floor((maxX - x0) / step)));
      const int j0 = std::max(0, static_cast<int>(std::ceil((minZ - z0) / step))), j1 = std::min(n - 1, static_cast<int>(std::floor((maxZ - z0) / step)));
      for (int j = j0; j <= j1; j++)
        for (int i = i0; i <= i1; i++) {
          const size_t k = static_cast<size_t>(j * n + i);
          const double d = delta(x0 + i * step, z0 + j * step, t.heights[k]);
          if (d == d && std::abs(d) >= 1e-4) points.push_back({&t, k, static_cast<float>(std::clamp(d, -300.0, 300.0))});
        }
    }
  if (points.empty()) return 0;
  // (then all of them changed: a point on the edge of two tiles was asked of both before either changed)
  struct Touched {
    int i0 = 1 << 20, j0 = 1 << 20, i1 = -1, j1 = -1;
  };
  std::map<LoadedTile*, Touched> touched;
  for (const Point& p : points) {
    LoadedTile& t = *p.tile;
    const TileHeader& h = t.header;
    Grid& g = grids_[t.key];
    if (g.d.empty()) {
      g.n = h.terrainN;
      g.cx = h.cx;
      g.cz = h.cz;
      g.size = h.size;
      g.d.assign(t.heights.size(), 0.0f);
      g.before = t.heights;
    }
    g.d[p.k] += p.d;
    t.heights[p.k] += p.d;
    const int i = static_cast<int>(p.k % static_cast<size_t>(g.n)), j = static_cast<int>(p.k / static_cast<size_t>(g.n));
    Touched& r = touched[&t];
    r.i0 = std::min(r.i0, i);
    r.i1 = std::max(r.i1, i);
    r.j0 = std::min(r.j0, j);
    r.j1 = std::max(r.j1, j);
    const double step = g.size / (g.n - 1), x = g.cx - g.size / 2 + i * step, z = g.cz - g.size / 2 + j * step;
    minX_ = std::min(minX_, x);
    maxX_ = std::max(maxX_, x);
    minZ_ = std::min(minZ_, z);
    maxZ_ = std::max(maxZ_, z);
  }
  for (const auto& [t, r] : touched) refreshTerrainMesh(*t, r.i0, r.j0, r.i1, r.j1);
  return static_cast<int>(points.size());
}

double TerrainChange::at(double x, double z) const {
  double best = 0;
  bool found = false;
  for (const auto& [key, g] : grids_) {
    if (x < g.cx - g.size / 2 - 1e-6 || x > g.cx + g.size / 2 + 1e-6 || z < g.cz - g.size / 2 - 1e-6 || z > g.cz + g.size / 2 + 1e-6) continue;
    const double v = patch::gridHeight(g.d, g.n, g.cx, g.cz, g.size, x, z);
    if (!found || std::abs(v) > std::abs(best)) best = v;
    found = true;
  }
  return best;
}

std::vector<double> TerrainChange::box() const {
  if (minX_ > maxX_) return {};
  return {minX_, minZ_, maxX_, maxZ_};
}

void TerrainChange::revert() {
  if (!tiles_) return;
  for (const auto& [key, g] : grids_) {
    const auto it = tiles_->tiles.find(key);
    if (it == tiles_->tiles.end() || !it->second || it->second->heights.size() != g.before.size()) continue;
    it->second->heights = g.before;
    refreshTerrainMesh(*it->second);
  }
  grids_.clear();
  minX_ = minZ_ = 1e300;
  maxX_ = maxZ_ = -1e300;
}

std::vector<patch::Op> TerrainChange::ops() const {
  std::vector<patch::Op> out;
  for (const auto& [key, g] : grids_) {
    const patch::HeightPatch p = patch::heightPatchOf(key, g.n, g.d);
    if (!p.empty()) out.push_back(patch::heightOp(p));
  }
  return out;
}

std::vector<std::string> TerrainChange::tiles() const {
  std::vector<std::string> out;
  for (const auto& [key, g] : grids_) out.push_back(key);
  return out;
}

// --- the ground and the roads ----------------------------------------------------------------------------------------

double terrainHeight(TileManager& tiles, double x, double z) { return tiles.heightAt(x, z); }

double terrainChangeAt(TileManager& tiles, double x, double z) {
  LoadedTile* t = tileAtPlace(tiles, x, z);
  if (!t) return 0;
  const TileHeader& h = t->header;
  const std::vector<float> file = fileHeights(*t);
  const double now = patch::gridHeight(t->heights, h.terrainN, h.cx, h.cz, h.size, x, z), was = patch::gridHeight(file, h.terrainN, h.cx, h.cz, h.size, x, z);
  return now == now && was == was ? now - was : 0;
}

double roadSurfaceAt(const World& w, const Edge& e, double s, double off) {
  PolySample at;
  samplePolyline(e.pl, std::clamp(s, 0.0, e.len), at);
  const double o = std::clamp(off, -e.width / 2, e.width / 2);
  const double x = at.x - at.tz * o, z = at.z + at.tx * o;
  return w.edgeY(e, std::clamp(s, 0.0, e.len), x, z);
}

double groundAboveRoad(const World& w, const LoadedTile& tile, const Edge& e, double& x, double& z) {
  if (!keeps(e) || e.len < 1) return 0;
  const TileHeader& h = tile.header;
  const int n = h.terrainN;
  if (n < 2 || tile.heights.size() != static_cast<size_t>(n) * static_cast<size_t>(n)) return 0;
  const double half = h.size / 2;
  double worst = 0;
  const double s0 = std::min(e.cutA, e.len / 2), s1 = std::max(e.len - e.cutB, e.len / 2);
  const int steps = std::max(1, static_cast<int>(std::ceil((s1 - s0) / 2.5)));
  const double reachL = e.width / 2 + std::max(0.0, e.swL) - 0.3, reachR = e.width / 2 + std::max(0.0, e.swR) - 0.3;
  for (int k = 0; k <= steps; k++) {
    const double s = s0 + (s1 - s0) * k / steps;
    PolySample at;
    samplePolyline(e.pl, s, at);
    if (at.x < h.cx - half - 20 || at.x > h.cx + half + 20 || at.z < h.cz - half - 20 || at.z > h.cz + half + 20) continue;
    for (const double off : {-reachR, -e.width / 4, 0.0, e.width / 4, reachL}) {
      const double px = at.x - at.tz * off, pz = at.z + at.tx * off;
      if (px < h.cx - half || px >= h.cx + half || pz < h.cz - half || pz >= h.cz + half) continue;
      const double g = patch::gridHeight(tile.heights, n, h.cx, h.cz, h.size, px, pz);
      const double road = w.edgeY(e, s, at.x - at.tz * std::clamp(off, -e.width / 2, e.width / 2), at.z + at.tx * std::clamp(off, -e.width / 2, e.width / 2));
      if (g == g && road == road && g - road > worst) {
        worst = g - road;
        x = px;
        z = pz;
      }
    }
  }
  return worst;
}

bool sinkUnder(TileManager& tiles, const World& w, const std::vector<const Edge*>& roads, TerrainChange& change) {
  bool any = false;
  for (const Edge* e : roads) {
    if (!e || !keeps(*e)) continue;
    const double pad = e->width / 2 + std::max(e->swL, e->swR) + 15;
    any = change.change(e->minX - pad, e->minZ - pad, e->maxX + pad, e->maxZ + pad, [&](double x, double z, double y) -> double {
            const Beside b = besideRoad(*e, x, z);
            // (the grid's step: within one step beyond the pavement the ground stays below the road too – the
            //  triangles between a point there and one on the road would otherwise rise over the pavement's edge)
            LoadedTile* t = tileAtPlace(tiles, x, z);
            const double step = t && t->header.terrainN > 1 ? t->header.size / (t->header.terrainN - 1) : 5;
            if (b.lat > b.reach + step + 10) return 0;
            const double road = roadSurfaceAt(w, *e, b.s, b.off);
            const double aim = road - SINK_CLEARANCE + std::max(0.0, b.lat - b.reach - step);
            // (within a quantisation step of the grid – 4 cm – it lies there already)
            return y > aim + 0.02 ? aim - y : 0;
          }) > 0 ||
          any;
  }
  return any;
}

double followShift(TileManager& tiles, const Edge& e, double s) {
  PolySample at;
  samplePolyline(e.pl, std::clamp(s, 0.0, e.len), at);
  const double outL = e.width / 2 + std::max(0.0, e.swL) + KEEP_BLEND + 1, outR = e.width / 2 + std::max(0.0, e.swR) + KEEP_BLEND + 1;
  double sum = 0;
  int n = 0;
  for (const double off : {outL, -outR}) {
    const double x = at.x - at.tz * off, z = at.z + at.tx * off;
    if (!tileAtPlace(tiles, x, z)) continue;
    sum += terrainChangeAt(tiles, x, z);
    n++;
  }
  if (!n) return 0;
  return sum / n - terrainChangeAt(tiles, at.x, at.z);
}

std::vector<patch::Op> followOps(const Editor& ed, const std::vector<const Edge*>& roads, const std::function<double(double x, double z)>& shift) {
  std::vector<patch::Op> nodes, lines;
  std::set<int> seen;
  for (const Edge* e : roads) {
    if (!e || e->pl.pts.size() < 6) continue;
    std::vector<double> p = e->pl.pts;
    bool moved = false;
    for (size_t i = 0; i + 2 < p.size(); i += 3) {
      const double d = shift(p[i], p[i + 2]);
      if (std::abs(d) >= 0.01) moved = true;
      p[i] = rnd2(p[i]);
      p[i + 1] = rnd2(p[i + 1] + d);
      p[i + 2] = rnd2(p[i + 2]);
    }
    if (!moved) continue;
    for (const Node* n : {e->a, e->b}) {
      if (!n || n->stub || !seen.insert(n->id).second) continue;
      const double d = shift(n->x, n->z);
      if (std::abs(d) < 0.01) continue;
      patch::Op o;
      o.op = "set";
      o.t = ed.junctionRef(*n);
      o.v = Json::makeObject();
      o.v.set("x", Json(rnd2(n->x)));
      o.v.set("y", Json(rnd2(n->y + d)));
      o.v.set("z", Json(rnd2(n->z)));
      o.was = Json::makeObject();
      o.was.set("x", Json(rnd2(n->x)));
      o.was.set("y", Json(rnd2(n->y)));
      o.was.set("z", Json(rnd2(n->z)));
      nodes.push_back(std::move(o));
    }
    patch::Op o;
    o.op = "geom";
    o.t = ed.roadRef(*e);
    o.p = std::move(p);
    o.was = Json(patch::netLineHash(e->pl.pts));
    lines.push_back(std::move(o));
  }
  nodes.insert(nodes.end(), std::make_move_iterator(lines.begin()), std::make_move_iterator(lines.end()));
  return nodes;
}

std::vector<const Edge*> selectedRoads(const Editor& ed) {
  std::vector<const Edge*> out;
  const World* w = ed.world().world;
  if (!w) return out;
  for (const Thing& t : ed.all())
    if (t.kind == "edge" && t.ref.n >= 0)
      if (const Edge* e = w->edges[t.ref.n]) out.push_back(e);
  return out;
}

bool commitTerrain(Editor& ed, const TerrainChange& change, const std::vector<const Edge*>& follow) {
  Step step;
  step.label = "ed.step.terrain";
  step.ops = change.ops();
  if (step.ops.empty()) return false;
  if (!follow.empty()) {
    std::vector<patch::Op> more = followOps(ed, follow, [&](double x, double z) { return change.at(x, z); });
    step.ops.insert(step.ops.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
  }
  return ed.apply(std::move(step));
}

bool sinkUnderSelected(Editor& ed) {
  const PickWorld pw = ed.world();
  const std::vector<const Edge*> roads = selectedRoads(ed);
  if (!pw.world || !pw.tiles || roads.empty()) return false;
  TerrainChange change(pw.tiles);
  if (!sinkUnder(*pw.tiles, *pw.world, roads, change)) return false;
  Step step;
  step.label = "ed.step.sink";
  step.what = roads.size() == 1 ? (!roads[0]->name.empty() ? roads[0]->name : roads[0]->ref) : std::to_string(roads.size());
  step.ops = change.ops();
  if (step.ops.empty() || !ed.apply(std::move(step))) {
    change.revert();
    return false;
  }
  return true;
}

bool followSelected(Editor& ed) {
  const PickWorld pw = ed.world();
  const std::vector<const Edge*> roads = selectedRoads(ed);
  if (!pw.world || !pw.tiles || roads.empty()) return false;
  TileManager& tiles = *pw.tiles;
  // what each road should rise or fall by, along it
  struct Along {
    const Edge* e;
    std::vector<double> shift;
    double step;
  };
  std::vector<Along> along;
  for (const Edge* e : roads) {
    if (!keeps(*e)) continue;
    Along a{e, {}, 2.5};
    const int k = std::max(1, static_cast<int>(std::ceil(e->len / a.step)));
    a.step = e->len / k;
    bool any = false;
    for (int i = 0; i <= k; i++) {
      a.shift.push_back(followShift(tiles, *e, i * a.step));
      any = any || std::abs(a.shift.back()) >= 0.01;
    }
    if (any) along.push_back(std::move(a));
  }
  if (along.empty()) return false;
  const auto shiftOf = [](const Along& a, double s) {
    const double f = std::clamp(s / a.step, 0.0, static_cast<double>(a.shift.size() - 1));
    const size_t i = static_cast<size_t>(std::floor(f));
    const size_t j = std::min(i + 1, a.shift.size() - 1);
    return a.shift[i] + (a.shift[j] - a.shift[i]) * (f - static_cast<double>(i));
  };
  // the ground under them goes with them (fading out where it had the change in full)
  TerrainChange change(pw.tiles);
  for (const Along& a : along) {
    const Edge& e = *a.e;
    const double pad = e.width / 2 + std::max(e.swL, e.swR) + KEEP_BLEND + 2;
    change.change(e.minX - pad, e.minZ - pad, e.maxX + pad, e.maxZ + pad, [&](double x, double z, double) -> double {
      const Beside b = besideRoad(e, x, z);
      const double w = 1 - clamp01((b.lat - b.reach - 0.5) / KEEP_BLEND);
      return w > 0 ? shiftOf(a, b.s) * w : 0;
    });
  }
  Step step;
  step.label = "ed.step.follow";
  step.what = roads.size() == 1 ? (!roads[0]->name.empty() ? roads[0]->name : roads[0]->ref) : std::to_string(roads.size());
  step.ops = change.ops();
  std::vector<const Edge*> moved;
  for (const Along& a : along) moved.push_back(a.e);
  std::vector<patch::Op> lines = followOps(ed, moved, [&](double x, double z) {
    // (the road nearest the place says how much)
    double best = 1e300, d = 0;
    for (const Along& a : along) {
      const Beside b = besideRoad(*a.e, x, z);
      if (b.lat < best) {
        best = b.lat;
        d = shiftOf(a, b.s);
      }
    }
    return d;
  });
  step.ops.insert(step.ops.end(), std::make_move_iterator(lines.begin()), std::make_move_iterator(lines.end()));
  if (step.ops.empty() || !ed.apply(std::move(step))) {
    change.revert();
    return false;
  }
  return true;
}

}  // namespace fs::ed
