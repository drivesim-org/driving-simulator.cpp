// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/buildings.ts @ v1.7.7 (+17)
/**
 * @file buildings.cpp
 * @brief Implementation of LoD2 building meshing, footprint extrusion, palettes, and OSM deduplication.
 *
 * ### Shader Attribute Contract (`BldgTile::bldg`)
 * Every vertex carries 8 values (`attrs8`): 4 integer attributes `[style, r, g, b]` plus 4 float
 * facade coordinates `[u, v, wallLength, wallHeight]` (zeroed `L, H` on roof planes). The facade
 * shader uses `(u, v)` and `(L, H)` to place procedural window/door grids without stretching,
 * while walls listed in `BldgTile::bldgObs` skip procedural grids in favor of explicit `fdet`
 * triangles emitted by `emitWallDetail()`.
 *
 * ### Terrain Grounding
 * Both LoD2 ground-touching wall bases (`lo <= base + 0.4`, lowered by `SINK`) and extruded
 * footprint walls (`base - 1.6 m`) extend slightly below the nominal ground plane so buildings
 * sitting on sloped terrain never show gaps beneath their foundations.
 */
#include "worldgen/buildings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

#include "core/geom.h"
#include "core/js.h"
#include "world/facade.h"
#include "world/tilefmt.h"
#include "worldgen/earcut.h"

namespace fs::gen {

BldgTileSet::BldgTileSet(double minX_, double minZ_, double maxX, double maxZ, double size_)
    : minX(minX_), minZ(minZ_), size(size_), nx(static_cast<int>(std::round((maxX - minX_) / size_))), nz(static_cast<int>(std::round((maxZ - minZ_) / size_))) {}

BldgTile& BldgTileSet::at(double x, double z) {
  const int ix = std::max(0, std::min(nx - 1, static_cast<int>(std::floor((x - minX) / size))));
  const int iz = std::max(0, std::min(nz - 1, static_cast<int>(std::floor((z - minZ) / size))));
  const auto key = std::make_pair(ix, iz);
  const auto it = byKey_.find(key);
  if (it != byKey_.end()) return *it->second;
  tiles.push_back(std::make_unique<BldgTile>(ix, iz));
  byKey_[key] = tiles.back().get();
  return *tiles.back();
}

BldgTile* BldgTileSet::find(int ix, int iz) {
  const auto it = byKey_.find(std::make_pair(ix, iz));
  return it == byKey_.end() ? nullptr : it->second;
}

namespace {

const double INF = std::numeric_limits<double>::infinity();

constexpr RGB hex(int h) { return RGB{(h >> 16) & 255, (h >> 8) & 255, h & 255}; }
const std::vector<RGB> WALLS_HOUSE = {hex(0xf1ede3), hex(0xe9e1cf), hex(0xe6d8b8), hex(0xdbd1c1), hex(0xf4f0e7), hex(0xd2cabb), hex(0xe8dcc6), hex(0xded5c5),
                                      hex(0xcdbb9f), hex(0xeee7d6), hex(0xd9c9a9), hex(0xc9bdac), hex(0xe3d2c0), hex(0xf0e2c8), hex(0xd6dbd3), hex(0xc98f6b)};
const std::vector<RGB> WALLS_COMMERCIAL = {hex(0xd6d9db), hex(0xc3c7c9), hex(0xe0e0dc), hex(0xb9bdc1), hex(0xd0cdc4), hex(0xaeb4b8)};
const std::vector<RGB> WALLS_GARAGE = {hex(0xddd8cc), hex(0xcbc6ba), hex(0xe8e4da), hex(0xc0bcb2), hex(0xd6d0c4)};
const std::vector<RGB> WALLS_PUBLIC = {hex(0xe4ddcc), hex(0xd8cdb6), hex(0xcfc3ae), hex(0xbfa88c), hex(0xdcd6c8)};
const std::vector<RGB> ROOFS_TILE = {hex(0x8c4a36), hex(0x7a3f30), hex(0x9a5540), hex(0x70493f), hex(0x5c4b46), hex(0x4b4b4e), hex(0x6b3a2c), hex(0x844837), hex(0x57504c)};
const std::vector<RGB> ROOFS_FLAT = {hex(0x8a8a88), hex(0x777774), hex(0x9a9892), hex(0x6f706f)};
const std::vector<RGB> ROOFS_METAL = {hex(0x9aa0a4), hex(0x858b90), hex(0xb0b4b6), hex(0x767c80)};
/** roofs pitched too low for tiles: bitumen, sheet metal, gravel */
const std::vector<RGB> ROOFS_LOW = {hex(0x5d5e60), hex(0x6a6b6c), hex(0x55575a), hex(0x77706a), hex(0x6f706f)};
/** a roof whose steepest plane is flatter than this (the up-component of its normal above cos 15°) has no tiles */
const double LOW_PITCH_NY = 0.966;

const RGB& pick(const std::vector<RGB>& list, double seed) {
  const size_t n = list.size();
  return list[static_cast<size_t>(std::floor(hash01(seed) * static_cast<double>(n))) % n];
}

RGB shade(const RGB& c, double f) {
  return RGB{static_cast<int>(std::min(255.0, jsRound(c[0] * f))), static_cast<int>(std::min(255.0, jsRound(c[1] * f))), static_cast<int>(std::min(255.0, jsRound(c[2] * f)))};
}

using V3 = std::array<double, 3>;

/** Newell normal of a stride-3 polygon (not normalised). */
V3 newell(const std::vector<double>& p, size_t off, size_t n) {
  double nx = 0;
  double ny = 0;
  double nz = 0;
  for (size_t i = 0; i < n; i++) {
    const size_t a = off + i * 3;
    const size_t b = off + ((i + 1) % n) * 3;
    nx += (p[a + 1] - p[b + 1]) * (p[a + 2] + p[b + 2]);
    ny += (p[a + 2] - p[b + 2]) * (p[a] + p[b]);
    nz += (p[a] - p[b]) * (p[a + 1] + p[b + 1]);
  }
  return {nx, ny, nz};
}

/**
 * Projects a 3D planar polygon onto `(uAxis, vAxis)`, triangulates it via `earcut(flat, 2)`,
 * optionally sinks vertices at or below `lowerBelow` by `SINK` (from `world/facade.h`), and
 * emits oriented triangles into `tile.bldg`.
 */
template <class Attr>
int emit(BldgTile& tile, const std::vector<double>& pts, size_t off, size_t n, const V3& normal, const V3& uAxis, const V3& vAxis, Attr&& attr, double lowerBelow) {
  std::vector<double> flat;
  double uMin = INF;
  double vMin = INF;
  for (size_t i = 0; i < n; i++) {
    const size_t a = off + i * 3;
    const double u = pts[a] * uAxis[0] + pts[a + 1] * uAxis[1] + pts[a + 2] * uAxis[2];
    const double v = pts[a] * vAxis[0] + pts[a + 1] * vAxis[1] + pts[a + 2] * vAxis[2];
    flat.push_back(u);
    flat.push_back(v);
    if (u < uMin) uMin = u;
    if (v < vMin) vMin = v;
  }
  const std::vector<uint32_t> tris = earcut(flat, 2);
  if (tris.empty()) return 0;
  MeshAcc& m = tile.bldg;
  std::vector<uint32_t> idx;
  for (size_t i = 0; i < n; i++) {
    const size_t a = off + i * 3;
    double y = pts[a + 1];
    const std::vector<double> at = attr(flat[i * 2] - uMin, flat[i * 2 + 1] - vMin, y);
    if (y <= lowerBelow) y -= SINK;  // sink the foot of the wall into the ground
    idx.push_back(m.vert(pts[a], y, pts[a + 2], at));
  }
  for (size_t t = 0; t + 2 < tris.size(); t += 3) m.tri(idx[tris[t]], idx[tris[t + 1]], idx[tris[t + 2]], normal[0], normal[1], normal[2]);
  return static_cast<int>(tris.size() / 3);
}

bool startsWith(const std::string& s, const char* p) { return s.compare(0, std::strlen(p), p) == 0; }

/**
 * Maps an ALKIS building function string (`"<prefix>_<code>"`), footprint area (`m^2`), and
 * total height (`m`) to a `BS_WALL_*` shader style. Disambiguates small sheds (`< 14 m^2`) and
 * low garages (`< 52 m^2`, `< 3.9 m`) that cadastral data labels as generic residential.
 */
int styleFor(const std::string& fn, double area, double height) {
  // Number(fn.split('_')[1] ?? '0')
  double code = 0;
  {
    const size_t a = fn.find('_');
    if (a != std::string::npos) {
      const size_t b = fn.find('_', a + 1);
      code = jsNumber(fn.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1));
    }
  }
  if (startsWith(fn, "51009")) return BS_WALL_PLAIN;
  if (code == 3041 || code == 3043) return BS_WALL_CHURCH;
  if (code == 2460 || code == 2463) return BS_WALL_GARAGE;
  if (code == 2523 || code == 2513 || code == 9998) return BS_WALL_PLAIN;
  if (code >= 3000 && code < 4000) return BS_WALL_PUBLIC;
  if (code >= 2000 && code < 3000) return BS_WALL_COMMERCIAL;
  // The cadastre files nearly everything under "residential"; tell sheds and
  // garages apart by size.
  if (area < 14) return BS_WALL_PLAIN;
  if (area < 52 && height < 3.9) return BS_WALL_GARAGE;
  return BS_WALL_HOUSE;
}

/** The middle of a model's box (as addLod2Buildings finds it). */
XZ unitMiddle(const Lod2Unit& u) {
  double minX = INF;
  double maxX = -INF;
  double minZ = INF;
  double maxZ = -INF;
  for (const std::vector<double>& poly : u.polys) {
    for (size_t i = 1; i + 2 < poly.size(); i += 3) {
      minX = std::min(minX, poly[i]);
      maxX = std::max(maxX, poly[i]);
      minZ = std::min(minZ, poly[i + 2]);
      maxZ = std::max(maxZ, poly[i + 2]);
    }
  }
  return {(minX + maxX) / 2, (minZ + maxZ) / 2};
}

/** The up-component of the normal of a model's steepest roof plane (1: all flat). */
double steepestRoofNy(const std::vector<std::vector<double>>& polys) {
  double min = 1;
  for (const std::vector<double>& poly : polys) {
    if (poly.empty() || poly[0] != 1) continue;
    const size_t n = (poly.size() - 1) / 3;
    if (n < 3) continue;
    const V3 nrm = newell(poly, 1, n);
    const double l = std::hypot(nrm[0], nrm[1], nrm[2]);
    if (l < 1e-6) continue;
    const double ny = nrm[1] / l;
    if (ny > 0.3) min = std::min(min, ny);
  }
  return min;
}

std::vector<double> attrs8(int style, const RGB& c, double u, double v, double L, double H) {
  return {static_cast<double>(style), static_cast<double>(c[0]), static_cast<double>(c[1]), static_cast<double>(c[2]), u, v, L, H};
}

}  // namespace

double buildingSeed(double cx, double cz) { return static_cast<double>(jsInt32(jsRound(cx * 13.7) * 73856093.0) ^ jsInt32(jsRound(cz * 17.3) * 19349663.0)); }

RGB paletteWall(int style, double seed, bool osm) {
  if (osm) return style == BS_WALL_HOUSE ? pick(WALLS_HOUSE, seed) : style == BS_WALL_COMMERCIAL ? pick(WALLS_COMMERCIAL, seed) : style == BS_WALL_PUBLIC || style == BS_WALL_CHURCH ? pick(WALLS_PUBLIC, seed) : pick(WALLS_GARAGE, seed);
  return style == BS_WALL_HOUSE || style == BS_WALL_BRICK ? pick(WALLS_HOUSE, seed) : style == BS_WALL_GARAGE || style == BS_WALL_PLAIN ? pick(WALLS_GARAGE, seed) : style == BS_WALL_COMMERCIAL ? pick(WALLS_COMMERCIAL, seed) : pick(WALLS_PUBLIC, seed);
}

RGB paletteRoof(const char* which, double seed) {
  const std::string w = which;
  return pick(w == "tile" ? ROOFS_TILE : w == "metal" ? ROOFS_METAL : w == "low" ? ROOFS_LOW : ROOFS_FLAT, seed + 7);
}

const std::vector<RGB>& palette(const std::string& w) {
  return w == "house" ? WALLS_HOUSE : w == "commercial" ? WALLS_COMMERCIAL : w == "garage" ? WALLS_GARAGE : w == "public" ? WALLS_PUBLIC : w == "tile" ? ROOFS_TILE : w == "metal" ? ROOFS_METAL : w == "low" ? ROOFS_LOW : ROOFS_FLAT;
}

/**
 * Meshes LoD2 building units into `ts`, skipping bridge models (`53001*`) and demolished IDs,
 * applying on-site overrides (`observed` vs `published` via `freshAt`), flattening flagged roofs,
 * downgrading low-pitch roofs (`ny > LOW_PITCH_NY`), emitting collision rings and directional-shaded
 * walls/roofs, and attaching matched `ObservedWall` geometry into `tile.fdet` + `tile.bldgObs`.
 */
std::vector<Lod2Foot> addLod2Buildings(std::vector<Lod2Unit>& units, BldgTileSet& ts, BuildingStats& stats, const Lod2Options& options) {
  static const std::map<std::string, std::vector<ObservedWall>> noFacades;
  static const std::set<std::string> noRemove;
  static const std::map<std::string, Observed> noneSeen;
  const std::map<std::string, std::vector<ObservedWall>>& facades = options.facades ? *options.facades : noFacades;
  const std::set<std::string>& remove = options.remove ? *options.remove : noRemove;
  const auto freshAt = [&](double x, double z) { return options.freshAt ? options.freshAt(x, z) : true; };
  // (what was seen on site replaces the palettes' guesses)
  const std::map<std::string, Observed>& observed = options.observed ? *options.observed : noneSeen;
  const std::map<std::string, Observed>& published = options.published ? *options.published : noneSeen;
  // (the footprints of all models read, also those built by the neighbouring area: where no OSM footprint is needed)
  std::vector<Lod2Foot> boxes;
  double seed = 1;
  const double endX = ts.minX + ts.nx * ts.size;
  const double endZ = ts.minZ + ts.nz * ts.size;
  for (Lod2Unit& u : units) {
    if (startsWith(u.fn, "53001")) continue;  // bridges: generated from the road network instead
    if (remove.count(u.id)) {
      const XZ mid = unitMiddle(u);
      if (freshAt(mid[0], mid[1])) continue;
    }
    double minX = INF;
    double maxX = -INF;
    double minZ = INF;
    double maxZ = -INF;
    double base = INF;
    double top = -INF;
    double area = 0;
    for (const std::vector<double>& poly : u.polys) {
      for (size_t i = 1; i + 2 < poly.size(); i += 3) {
        minX = std::min(minX, poly[i]);
        maxX = std::max(maxX, poly[i]);
        minZ = std::min(minZ, poly[i + 2]);
        maxZ = std::max(maxZ, poly[i + 2]);
        base = std::min(base, poly[i + 1]);
        top = std::max(top, poly[i + 1]);
      }
      if (!poly.empty() && poly[0] == 2) {
        std::vector<double> ring;
        for (size_t i = 1; i + 2 < poly.size(); i += 3) {
          ring.push_back(poly[i]);
          ring.push_back(poly[i + 2]);
        }
        area += std::abs(ringArea(ring));
      }
    }
    if (!std::isfinite(minX)) continue;
    std::vector<std::vector<double>> rings;
    for (const std::vector<double>& poly : u.polys) {
      if (poly.empty() || poly[0] != 2) continue;
      std::vector<double> ring;
      for (size_t i = 1; i + 2 < poly.size(); i += 3) {
        ring.push_back(poly[i]);
        ring.push_back(poly[i + 2]);
      }
      rings.push_back(std::move(ring));
    }
    boxes.push_back(Lod2Foot{minX, maxX, minZ, maxZ, std::move(rings)});
    if (area == 0) area = (maxX - minX) * (maxZ - minZ) * 0.7;
    const double cx = (minX + maxX) / 2;
    const double cz = (minZ + maxZ) / 2;
    // (a building belongs to the tile its middle lies in – only those of the area that is being built)
    if (cx < ts.minX || cx >= endX || cz < ts.minZ || cz >= endZ) continue;
    BldgTile& tile = ts.at(cx, cz);
    seed = buildingSeed(cx, cz);
    const bool fresh = freshAt(cx, cz);
    const Observed* seen = nullptr;
    {
      const std::map<std::string, Observed>& list = fresh ? observed : published;
      const auto it = list.find(u.id);
      if (it != list.end()) seen = &it->second;
    }
    // (a roof seen flat where the model has it sloped: cut off at the eaves)
    if (fresh && seen && seen->flat) flattenRoof(u.polys, seen->flatAt.value_or(0));
    const int style = seen && seen->style ? *seen->style : styleFor(u.fn, area, top - base);
    const RGB guessed = paletteWall(style, seed);
    const RGB wallCol = seen && seen->wall ? *seen->wall : guessed;
    const bool flatRoof = u.roof == "1000" || (fresh && seen && seen->flat);
    const bool industrial = style == BS_WALL_COMMERCIAL;
    // (a roof of low pitch – under 15° – is not tiled: bitumen, metal or gravel, grey to dark, as on a flat roof)
    const bool lowPitch = fresh && !flatRoof && !industrial && steepestRoofNy(u.polys) > LOW_PITCH_NY;
    const int roofStyle = seen && seen->roofStyle ? *seen->roofStyle : (flatRoof || lowPitch ? BS_ROOF_FLAT : industrial ? BS_ROOF_METAL : BS_ROOF_TILES);
    const RGB roofCol = seen && seen->roof ? *seen->roof : (flatRoof ? pick(ROOFS_FLAT, seed + 7) : lowPitch ? pick(ROOFS_LOW, seed + 7) : industrial ? pick(ROOFS_METAL, seed + 7) : pick(ROOFS_TILE, seed + 7));
    stats.lod2Units++;

    for (const std::vector<double>& poly : u.polys) {
      if (poly.empty()) continue;
      const double kind = poly[0];
      const size_t n = (poly.size() - 1) / 3;
      if (n < 3) continue;
      if (kind == 2) {
        // footprint → collision ring
        tile.collCnt.push_back(static_cast<uint32_t>(n));
        for (size_t i = 0; i < n; i++) {
          tile.collPts.push_back(poly[1 + i * 3]);
          tile.collPts.push_back(poly[3 + i * 3]);
        }
        stats.footprints++;
        continue;
      }
      const V3 nrm = newell(poly, 1, n);
      const double nl = std::hypot(nrm[0], nrm[1], nrm[2]);
      if (nl < 1e-6) continue;
      const double nx = nrm[0] / nl;
      const double ny = nrm[1] / nl;
      const double nz = nrm[2] / nl;
      if (kind == 1 && ny > 0.3) {
        V3 ua;
        V3 va;
        const bool sloped = ny < 0.985;
        if (!sloped) {
          ua = {1, 0, 0};
          va = {0, 0, 1};
        } else {
          const double hl = std::hypot(nx, nz);
          ua = {nz / hl, 0, -nx / hl};
          va = {ny * ua[2] - nz * ua[1], nz * ua[0] - nx * ua[2], nx * ua[1] - ny * ua[0]};
          if (va[1] < 0) va = {-va[0], -va[1], -va[2]};
        }
        const int rs = sloped ? roofStyle : roofStyle == BS_ROOF_TILES ? BS_ROOF_FLAT : roofStyle;
        const RGB col = sloped ? roofCol : roofStyle == BS_ROOF_TILES ? pick(ROOFS_FLAT, seed + 7) : roofCol;
        stats.triangles += emit(tile, poly, 1, n, {nx, ny, nz}, ua, va, [&](double uu, double vv, double) { return attrs8(rs, col, uu, vv, 0, 0); }, -INF);
      } else {
        // wall (or closure surface)
        double lo = INF;
        double hi = -INF;
        for (size_t i = 0; i < n; i++) {
          const double y = poly[2 + i * 3];
          lo = std::min(lo, y);
          hi = std::max(hi, y);
        }
        double eave = hi;
        for (size_t i = 0; i < n; i++) {
          const double y = poly[2 + i * 3];
          if (y > lo + 0.6 && y < eave) eave = y;
        }
        const double hl = std::hypot(nx, nz);
        if (hl < 1e-3) continue;
        const V3 ua{nz / hl, 0, -nx / hl};
        const V3 va{0, 1, 0};
        double uMin = INF;
        double uMax = -INF;
        for (size_t i = 0; i < n; i++) {
          const double uu = poly[1 + i * 3] * ua[0] + poly[3 + i * 3] * ua[2];
          uMin = std::min(uMin, uu);
          uMax = std::max(uMax, uu);
        }
        const double L = uMax - uMin;
        const double H = eave - lo;
        // slightly different tone per facade direction keeps boxy houses readable
        const RGB col = shade(wallCol, 0.94 + 0.08 * std::abs(nx));
        const int st = kind == 3 ? BS_WALL_PLAIN : style;
        // (a wall measured on site: its real windows, doors … as geometry, and no window grid of the shader's)
        const std::vector<ObservedWall>* measured = nullptr;
        if (kind == 0) {
          const auto it = facades.find(u.id);
          if (it != facades.end()) measured = &it->second;
        }
        const WallMatch hit = measured ? matchWall(poly.data(), 1, n, ua[0], ua[2], *measured) : WallMatch{};
        const size_t first = tile.bldg.count();
        stats.triangles += emit(tile, poly, 1, n, {nx, ny, nz}, ua, va, [&](double uu, double, double y) { return attrs8(st, col, uu, y - lo, L, H); }, lo <= base + 0.4 ? lo + 0.02 : -INF);
        if (hit.wall && tile.bldg.count() > first) {
          tile.bldgObs.push_back(static_cast<uint32_t>(first));
          tile.bldgObs.push_back(static_cast<uint32_t>(tile.bldg.count() - first));
          const double foot = hit.wall->base && std::isfinite(*hit.wall->base) ? *hit.wall->base : lo;
          stats.triangles += emitWallDetail(tile.fdet, *hit.wall, hit.A, hit.B, nx / hl, nz / hl, foot, hi, wallCol);
        }
      }
    }
  }
  return boxes;
}

/**
 * Flattens a model's roof in place by clamping every non-footprint vertex at or above `eave - 0.05 m`
 * to `eave + (ridge - eave) * at`, cleanly collapsing sloped roof facets and triangular gables.
 */
void flattenRoof(std::vector<std::vector<double>>& polys, double at) {
  double eave = INF;
  double ridge = -INF;
  for (const std::vector<double>& poly : polys) {
    if (poly.empty() || poly[0] != 1) continue;
    for (size_t i = 2; i < poly.size(); i += 3) {
      eave = std::min(eave, poly[i]);
      ridge = std::max(ridge, poly[i]);
    }
  }
  if (!std::isfinite(eave)) return;
  const double level = eave + (ridge - eave) * at;
  for (std::vector<double>& poly : polys) {
    if (poly.empty() || poly[0] == 2) continue;
    for (size_t i = 2; i < poly.size(); i += 3)
      if (poly[i] >= eave - 0.05) poly[i] = level;
  }
}

/**
 * Derives wall height, ridge rise, and `BS_WALL_*` style from OSM tags (`building`,
 * `building:levels`, `height`, `roof:shape`) and footprint area when no LoD2 model exists.
 */
FallbackHeights fallbackHeights(const std::map<std::string, std::string>& tags, double area) {
  const auto tag = [&](const char* k) -> const std::string* {
    const auto it = tags.find(k);
    return it == tags.end() ? nullptr : &it->second;
  };
  const std::string b = tag("building") ? *tag("building") : "";
  const double levels = tag("building:levels") ? jsNumber(*tag("building:levels")) : JS_NAN;
  const double h = jsNumber(tag("height") ? *tag("height") : "", false);
  const auto is = [&](std::initializer_list<const char*> list) {
    for (const char* v : list)
      if (b == v) return true;
    return false;
  };
  int style = BS_WALL_HOUSE;
  double wall = 5.8;
  double ridge = 3.2;
  if (is({"garage", "garages", "carport"})) {
    style = BS_WALL_GARAGE;
    wall = 2.6;
    ridge = 0;
  } else if (is({"shed", "hut", "roof", "greenhouse", "kiosk", "service", "transformer_tower"})) {
    style = BS_WALL_PLAIN;
    wall = 2.5;
    ridge = 0;
  } else if (is({"industrial", "warehouse", "commercial", "retail", "supermarket", "office", "hangar"})) {
    style = BS_WALL_COMMERCIAL;
    wall = 7.5;
    ridge = 0;
  } else if (is({"church", "chapel", "cathedral"})) {
    style = BS_WALL_CHURCH;
    wall = 10;
    ridge = 5;
  } else if (is({"school", "kindergarten", "hospital", "public", "civic", "university", "fire_station"})) {
    style = BS_WALL_PUBLIC;
    wall = 7;
    ridge = 0;
  } else if (is({"barn", "farm_auxiliary", "stable", "cowshed"})) {
    style = BS_WALL_PLAIN;
    wall = 5;
    ridge = 3;
  } else if (b == "apartments") {
    wall = 11;
    ridge = 2.5;
  } else if (b == "yes" && area < 45) {
    style = area < 14 ? BS_WALL_PLAIN : BS_WALL_GARAGE;
    wall = 2.6;
    ridge = 0;
  }
  if (std::isfinite(levels) && levels > 0) wall = levels * 2.9 + 0.4;
  if (std::isfinite(h) && h > 1) wall = std::max(2.2, h - ridge);
  if (tag("roof:shape") && *tag("roof:shape") == "flat") ridge = 0;
  return {wall, ridge, style};
}

/**
 * Extrudes a counter-clockwise XZ footprint ring into grounded walls (`base - 1.6 m` to `base + wall`),
 * optional rectangular gable or hip roof planes (ridge capped at `0.5 * shortSide * 0.78`, hip
 * inset by `min(shortSide / 2, len / 2)`), or an earcut flat roof lid, plus its 2D collision ring.
 */
void extrude(BldgTileSet& ts, const std::vector<double>& ring, const Extrusion& o, BuildingStats& stats) {
  const size_t n = ring.size() / 2;
  double cx = 0;
  double cz = 0;
  for (size_t i = 0; i < n; i++) {
    cx += ring[i * 2];
    cz += ring[i * 2 + 1];
  }
  cx /= static_cast<double>(n);
  cz /= static_cast<double>(n);
  const double base = o.base, wall = o.wall, seed = o.seed;
  const int style = o.style;
  const RGB& wallCol = o.wallCol;
  BldgTile& tile = ts.at(cx, cz);
  MeshAcc& m = tile.bldg;
  const double yTop = base + wall;

  // gable or hip roof only for plain rectangles; everything else gets a flat lid
  int ridgeAxis = -1;
  if (o.roof != RoofShape::flat && o.ridge > 0 && n == 4) {
    const double l0 = std::hypot(ring[2] - ring[0], ring[3] - ring[1]);
    const double l1 = std::hypot(ring[4] - ring[2], ring[5] - ring[3]);
    ridgeAxis = l0 >= l1 ? 0 : 1;  // ridge runs parallel to the longer pair of sides
    // (the editor's: the way the ridge runs, chosen)
    if (o.ridgeAxis && (*o.ridgeAxis == 0 || *o.ridgeAxis == 1)) ridgeAxis = *o.ridgeAxis;
  }
  double shortSide = n == 4 ? std::min(std::hypot(ring[2] - ring[0], ring[3] - ring[1]), std::hypot(ring[4] - ring[2], ring[5] - ring[3])) : 0;
  // (a ridge chosen along the shorter sides: the roof's slopes span the longer ones)
  if (n == 4 && o.ridgeAxis && ridgeAxis >= 0) shortSide = ridgeAxis == 0 ? std::hypot(ring[4] - ring[2], ring[5] - ring[3]) : std::hypot(ring[2] - ring[0], ring[3] - ring[1]);
  const double ridgeH = ridgeAxis >= 0 ? std::min(o.ridge, 0.5 * shortSide * 0.78) : 0;
  const bool gable = ridgeAxis >= 0 && o.roof == RoofShape::gable;

  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double ax = ring[i * 2];
    const double az = ring[i * 2 + 1];
    const double bx = ring[j * 2];
    const double bz = ring[j * 2 + 1];
    const double L = std::hypot(bx - ax, bz - az);
    if (L < 0.05) continue;
    // outward normal of a CCW ring (north-up) is to the right of a→b
    const double nx = -(bz - az) / L;
    const double nz = (bx - ax) / L;
    const RGB col = shade(wallCol, 0.94 + 0.08 * std::abs(nx));
    const auto at = [&](double u, double v) { return attrs8(style, col, u, v, L, wall); };
    const uint32_t v0 = m.vert(ax, base - 1.6, az, at(0, 0));
    const uint32_t v1 = m.vert(bx, base - 1.6, bz, at(L, 0));
    const uint32_t v2 = m.vert(bx, yTop, bz, at(L, wall));
    const uint32_t v3 = m.vert(ax, yTop, az, at(0, wall));
    m.quad(v0, v1, v2, v3, nx, 0, nz);
    stats.triangles += 2;
    if (gable && static_cast<int>(i % 2) != ridgeAxis) {
      // gable end
      const uint32_t g = m.vert((ax + bx) / 2, yTop + ridgeH, (az + bz) / 2, at(L / 2, wall + ridgeH));
      m.tri(v3, v2, g, nx, 0, nz);
      stats.triangles++;
    }
  }
  const RGB roofCol = o.roofCol ? *o.roofCol : (ridgeAxis >= 0 ? pick(ROOFS_TILE, seed + 7) : style == BS_WALL_COMMERCIAL ? pick(ROOFS_METAL, seed + 7) : pick(ROOFS_FLAT, seed + 7));
  if (ridgeAxis >= 0) {
    // the ridge between the middles of the gable ends – on a hip roof shortened by half the width at each end
    const auto mid = [&](size_t i) -> XZ { return {(ring[i * 2] + ring[((i + 1) % 4) * 2]) / 2, (ring[i * 2 + 1] + ring[((i + 1) % 4) * 2 + 1]) / 2}; };
    const XZ gA = mid(ridgeAxis == 0 ? 1 : 0);
    const XZ gB = mid(ridgeAxis == 0 ? 3 : 2);
    XZ rA = gA;
    XZ rB = gB;
    if (o.roof == RoofShape::hip) {
      const double len = std::hypot(gB[0] - gA[0], gB[1] - gA[1]);
      const double t = len > 1e-6 ? std::min(shortSide / 2, len / 2) / len : 0;
      rA = {gA[0] + (gB[0] - gA[0]) * t, gA[1] + (gB[1] - gA[1]) * t};
      rB = {gB[0] + (gA[0] - gB[0]) * t, gB[1] + (gA[1] - gB[1]) * t};
    }
    // ridge end nearest to a corner
    const auto near = [&](double px, double pz) -> XZ { return std::hypot(px - gA[0], pz - gA[1]) < std::hypot(px - gB[0], pz - gB[1]) ? rA : rB; };
    const int rs = o.roofStyle.value_or(BS_ROOF_TILES);
    for (size_t i = 0; i < 4; i++) {
      const size_t j = (i + 1) % 4;
      const double ax = ring[i * 2];
      const double az = ring[i * 2 + 1];
      const double bx = ring[j * 2];
      const double bz = ring[j * 2 + 1];
      const double L = std::hypot(bx - ax, bz - az);
      const XZ ra = near(ax, az);
      const XZ rb = near(bx, bz);
      const double slope = std::hypot((ra[0] + rb[0]) / 2 - (ax + bx) / 2, (ra[1] + rb[1]) / 2 - (az + bz) / 2, ridgeH);
      const auto at = [&](double u, double v) { return attrs8(rs, roofCol, u, v, 0, 0); };
      if (static_cast<int>(i % 2) == ridgeAxis) {
        // two roof planes between the eaves (sides parallel to the ridge) and the ridge line
        const uint32_t v0 = m.vert(ax, yTop, az, at(0, 0));
        const uint32_t v1 = m.vert(bx, yTop, bz, at(L, 0));
        const uint32_t v2 = m.vert(rb[0], yTop + ridgeH, rb[1], at(L, slope));
        const uint32_t v3 = m.vert(ra[0], yTop + ridgeH, ra[1], at(0, slope));
        m.quad(v0, v1, v2, v3, 0, 1, 0);
        stats.triangles += 2;
      } else if (o.roof == RoofShape::hip) {
        // the hipped end
        const uint32_t v0 = m.vert(ax, yTop, az, at(0, 0));
        const uint32_t v1 = m.vert(bx, yTop, bz, at(L, 0));
        const uint32_t v2 = m.vert(ra[0], yTop + ridgeH, ra[1], at(L / 2, slope));
        m.tri(v0, v1, v2, 0, 1, 0);
        stats.triangles++;
      }
    }
  } else {
    const std::vector<uint32_t> tris = earcut(ring, 2);
    std::vector<uint32_t> idx;
    const int rs = o.roofStyle.value_or(style == BS_WALL_COMMERCIAL ? BS_ROOF_METAL : BS_ROOF_FLAT);
    for (size_t i = 0; i < n; i++) idx.push_back(m.vert(ring[i * 2], yTop, ring[i * 2 + 1], attrs8(rs, roofCol, ring[i * 2] - cx, ring[i * 2 + 1] - cz, 0, 0)));
    for (size_t t = 0; t + 2 < tris.size(); t += 3) m.tri(idx[tris[t]], idx[tris[t + 1]], idx[tris[t + 2]], 0, 1, 0);
    stats.triangles += static_cast<int>(tris.size() / 3);
  }
  tile.collCnt.push_back(static_cast<uint32_t>(n));
  for (size_t i = 0; i < n; i++) {
    tile.collPts.push_back(ring[i * 2]);
    tile.collPts.push_back(ring[i * 2 + 1]);
  }
  stats.footprints++;
}

namespace {

/** The mean of a ring's corners. */
XZ ringMiddle(const std::vector<double>& ring) {
  const size_t n = ring.size() / 2;
  double cx = 0;
  double cz = 0;
  for (size_t i = 0; i < n; i++) {
    cx += ring[i * 2];
    cz += ring[i * 2 + 1];
  }
  return {cx / static_cast<double>(n), cz / static_cast<double>(n)};
}

/** The places in a footprint that tell whether another footprint covers it: its middle and its corners pulled a third towards it. */
std::vector<double> probes(const std::vector<double>& ring) {
  const size_t n = ring.size() / 2;
  const XZ c = ringMiddle(ring);
  const double cx = c[0], cz = c[1];
  std::vector<double> out;
  if (pointInRing(cx, cz, ring)) out = {cx, cz};
  for (size_t i = 0; i < n; i++) {
    out.push_back(ring[i * 2] + (cx - ring[i * 2]) / 3);
    out.push_back(ring[i * 2 + 1] + (cz - ring[i * 2 + 1]) / 3);
  }
  return out;
}

/**
 * Coarse `64 m` spatial hash grid of 2D footprint polygons used to test whether an OSM building
 * overlaps any LoD2 model or aerial `ObservedAdd` via `probes()` point-in-polygon checks.
 */
class FootIndex {
 public:
  void add(const std::vector<double>& ring) {
    double minX = INF;
    double maxX = -INF;
    double minZ = INF;
    double maxZ = -INF;
    for (size_t i = 0; i + 1 < ring.size(); i += 2) {
      minX = std::min(minX, ring[i]);
      maxX = std::max(maxX, ring[i]);
      minZ = std::min(minZ, ring[i + 1]);
      maxZ = std::max(maxZ, ring[i + 1]);
    }
    rings_.push_back(ring);
    const size_t at = rings_.size() - 1;
    for (double a = std::floor(minX / CELL); a <= std::floor(maxX / CELL); a++)
      for (double b = std::floor(minZ / CELL); b <= std::floor(maxZ / CELL); b++) cells_[{static_cast<long>(a), static_cast<long>(b)}].push_back(at);
  }

  /** Does a footprint of the index cover any of the probe points of `ring`? */
  bool covers(const std::vector<double>& ring) const {
    const std::vector<double> p = probes(ring);
    for (size_t i = 0; i + 1 < p.size(); i += 2) {
      const auto it = cells_.find({static_cast<long>(std::floor(p[i] / CELL)), static_cast<long>(std::floor(p[i + 1] / CELL))});
      if (it == cells_.end()) continue;
      for (const size_t r : it->second)
        if (pointInRing(p[i], p[i + 1], rings_[r])) return true;
    }
    return false;
  }

 private:
  static constexpr double CELL = 64;
  std::vector<std::vector<double>> rings_;
  std::map<std::pair<long, long>, std::vector<size_t>> cells_;
};

}  // namespace

double ccw(std::vector<double>& ring) {
  const size_t n = ring.size() / 2;
  const double area = ringArea(ring);
  if (area < 0) {
    for (size_t i = 0, j = n - 1; i < j; i++, j--) {
      std::swap(ring[i * 2], ring[j * 2]);
      std::swap(ring[i * 2 + 1], ring[j * 2 + 1]);
    }
  }
  return std::abs(area);
}

/**
 * Extrudes OSM fallback buildings and aerial `ObservedAdd` outlines into `ts`.
 *
 * Indexes LoD2 footprints and `edits.add` into `FootIndex` grids first so OSM ways overlapping
 * either source (or lying inside `municipality` when no LoD2 footprints are provided) are skipped.
 * Ground base height is taken as the minimum `terrain()` sample across the footprint corners so
 * no wall corner floats on a slope.
 */
void addOsmBuildings(const std::vector<OsmBuildingWay>& ways, BldgTileSet& ts, const std::function<double(double x, double z)>& terrain, const std::function<bool(double x, double z)>& inWorld,
                     const std::vector<std::vector<double>>& municipality, BuildingStats& stats, const OsmOptions& options) {
  const ObservedEdits& edits = options.edits;
  const auto& keep = options.keep;
  const auto insideMunicipality = [&](double x, double z) {
    bool inside = false;
    for (const std::vector<double>& ring : municipality)
      if (pointInRing(x, z, ring)) inside = !inside;
    return inside;
  };
  FootIndex models;
  if (options.lod2)
    for (const Lod2Foot& f : *options.lod2)
      for (const std::vector<double>& r : f.rings) models.add(r);
  // (the buildings to add go first: an OSM footprint where one is added is the same building)
  FootIndex added;
  struct Add {
    const ObservedAdd* a;
    std::vector<double> ring;
    double area;
  };
  std::vector<Add> adds;
  for (const ObservedAdd& a : edits.add) {
    std::vector<double> ring;
    for (const XZ& p : a.pts) {
      ring.push_back(p[0]);
      ring.push_back(p[1]);
    }
    const double area = ccw(ring);
    if (area < 1) continue;
    if (keep) {
      const XZ mid = ringMiddle(ring);
      if (!keep(mid[0], mid[1])) continue;
    }
    added.add(ring);
    adds.push_back({&a, std::move(ring), area});
  }
  for (const OsmBuildingWay& w : ways) {
    const auto tag = [&](const char* k) -> std::string {
      const auto it = w.tags.find(k);
      return it == w.tags.end() ? std::string() : it->second;
    };
    if (tag("building").empty() || !(w.closed && w.coords.size() / 2 >= 4)) continue;
    if (tag("building") == "no" || tag("location") == "underground") continue;
    if (edits.remove.count("w" + std::to_string(w.id))) continue;
    std::vector<double> ring = w.coords;
    ring.resize(ring.size() - 2);
    const size_t n = ring.size() / 2;
    if (n < 3) continue;
    const XZ mid = ringMiddle(ring);
    const double cx = mid[0], cz = mid[1];
    if (!inWorld(cx, cz)) continue;
    if (keep && !keep(cx, cz)) continue;
    // counter-clockwise ring (seen from above) so that edge normals point outwards
    const double area = ccw(ring);
    if (area < 4) continue;
    if (insideMunicipality(cx, cz) && (!options.lod2 || models.covers(ring))) continue;
    if (added.covers(ring)) continue;
    const FallbackHeights fh = fallbackHeights(w.tags, area);
    double base = INF;
    for (size_t i = 0; i < n; i++) base = jsMin(base, terrain(ring[i * 2], ring[i * 2 + 1]));
    if (!std::isfinite(base)) continue;
    const double seed = buildingSeed(cx, cz);
    const RGB wallCol = paletteWall(fh.style, seed, true);
    Extrusion o;
    o.base = base;
    o.wall = fh.wall;
    o.ridge = fh.ridge;
    o.roof = fh.ridge > 0 ? RoofShape::gable : RoofShape::flat;
    o.style = fh.style;
    o.wallCol = wallCol;
    o.seed = seed;
    extrude(ts, ring, o, stats);
    stats.osmFallback++;
  }
  for (const Add& add : adds) {
    const ObservedAdd& a = *add.a;
    const std::vector<double>& ring = add.ring;
    const double area = add.area;
    const size_t n = ring.size() / 2;
    const XZ mid = ringMiddle(ring);
    const double cx = mid[0], cz = mid[1];
    if (!inWorld(cx, cz)) continue;
    double base = INF;
    for (size_t i = 0; i < n; i++) base = jsMin(base, terrain(ring[i * 2], ring[i * 2 + 1]));
    if (!std::isfinite(base)) continue;
    const double seed = buildingSeed(cx, cz);
    const int style = a.height < 3.6 ? (area < 14 ? BS_WALL_PLAIN : BS_WALL_GARAGE) : a.roof == RoofShape::flat && area > 150 ? BS_WALL_COMMERCIAL : BS_WALL_HOUSE;
    const RGB wallCol = a.wall ? *a.wall : (style == BS_WALL_HOUSE ? paletteWall(BS_WALL_HOUSE, seed, true) : style == BS_WALL_COMMERCIAL ? paletteWall(BS_WALL_COMMERCIAL, seed, true) : paletteWall(BS_WALL_GARAGE, seed, true));
    const double ridge = a.roof == RoofShape::flat ? 0 : a.ridge.value_or(3.5);
    Extrusion o;
    o.base = base;
    o.wall = a.height;
    o.ridge = ridge;
    o.roof = a.roof;
    o.style = style;
    o.wallCol = wallCol;
    o.roofCol = a.roofColour;
    o.roofStyle = a.roofStyle ? a.roofStyle : (a.roof == RoofShape::flat ? std::optional<int>(BS_ROOF_FLAT) : std::nullopt);
    o.seed = seed;
    extrude(ts, ring, o, stats);
    stats.osmFallback++;
  }
}

}  // namespace fs::gen
