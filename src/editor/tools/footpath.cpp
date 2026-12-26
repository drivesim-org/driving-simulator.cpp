// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/footpath.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "core/geom.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"
#include "world/types.h"
#include "world/xsection.h"

namespace fs::ed {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }

/** the triangles of the ground of the loaded tiles near a place that are of a path's material and not on a road – asked by place */
struct GroundTris {
  /** a, b, c (x, z each) and the material */
  std::vector<std::array<double, 6>> tri;
  std::vector<int> mat;
  std::unordered_map<int64_t, std::vector<int>> cells;
  static constexpr double CELL = 4;

  static int64_t cellKey(int i, int j) { return (static_cast<int64_t>(i) << 32) ^ static_cast<int64_t>(static_cast<uint32_t>(j)); }

  void add(const std::array<double, 6>& t, int m) {
    const int id = static_cast<int>(tri.size());
    tri.push_back(t);
    mat.push_back(m);
    const double x0 = std::min({t[0], t[2], t[4]}), x1 = std::max({t[0], t[2], t[4]});
    const double z0 = std::min({t[1], t[3], t[5]}), z1 = std::max({t[1], t[3], t[5]});
    for (int i = static_cast<int>(std::floor(x0 / CELL)); i <= static_cast<int>(std::floor(x1 / CELL)); i++)
      for (int j = static_cast<int>(std::floor(z0 / CELL)); j <= static_cast<int>(std::floor(z1 / CELL)); j++) cells[cellKey(i, j)].push_back(id);
  }

  /** the material of the path's triangle at a place (-1: none) */
  int at(double x, double z) const {
    const auto it = cells.find(cellKey(static_cast<int>(std::floor(x / CELL)), static_cast<int>(std::floor(z / CELL))));
    if (it == cells.end()) return -1;
    for (const int id : it->second) {
      const auto& t = tri[static_cast<size_t>(id)];
      const double d1 = (x - t[2]) * (t[1] - t[3]) - (t[0] - t[2]) * (z - t[3]);
      const double d2 = (x - t[4]) * (t[3] - t[5]) - (t[2] - t[4]) * (z - t[5]);
      const double d3 = (x - t[0]) * (t[5] - t[1]) - (t[4] - t[0]) * (z - t[1]);
      const bool neg = d1 < 0 || d2 < 0 || d3 < 0, pos = d1 > 0 || d2 > 0 || d3 > 0;
      if (!(neg && pos)) return mat[static_cast<size_t>(id)];
    }
    return -1;
  }
};

/** every triangle of a tile's own ground mesh as it is drawn now: world x, z of its corners, its middle's height, its material */
template <class F>
void forGround(const LoadedTile& tile, bool whole, F&& f) {
  std::shared_ptr<Mesh> mesh;
  for (const ObjectPtr& child : tile.group->children) {
    if (child->name != "ground") continue;
    bool overlay = false;
    for (const auto& o : tile.overlays) overlay = overlay || o.second.get() == child.get();
    if (!overlay) mesh = std::dynamic_pointer_cast<Mesh>(child);
  }
  if (!mesh || !mesh->geometry || !mesh->geometry->position()) return;
  const BufferGeometry& g = *mesh->geometry;
  AttrPtr index = g.index;
  if (whole)
    for (const auto& e : tile.fullIndex)
      if (e.first == "ground") index = e.second;
  const AttrPtr mat = g.getAttribute("amat");
  if (!index || !mat) return;
  const BufferAttribute& p = *g.position();
  const TileHeader& h = tile.header;
  const size_t n = index->length() / 3;
  for (size_t t = 0; t < n; t++) {
    const size_t a = static_cast<size_t>(index->at(t * 3)), b = static_cast<size_t>(index->at(t * 3 + 1)), c = static_cast<size_t>(index->at(t * 3 + 2));
    const int m = static_cast<int>(mat->at(a));
    if (!pathGroundMaterial(m)) continue;
    const std::array<double, 6> xz = {h.cx + p.at(a * 3) * POS_XZ_SCALE, h.cz + p.at(a * 3 + 2) * POS_XZ_SCALE, h.cx + p.at(b * 3) * POS_XZ_SCALE,
                                      h.cz + p.at(b * 3 + 2) * POS_XZ_SCALE, h.cx + p.at(c * 3) * POS_XZ_SCALE, h.cz + p.at(c * 3 + 2) * POS_XZ_SCALE};
    const double y = h.yBase + (p.at(a * 3 + 1) + p.at(b * 3 + 1) + p.at(c * 3 + 1)) / 3 * POS_Y_SCALE;
    // (its middle exactly as TileManager::mask works it out – the mask is asked by it)
    const double mx = h.cx + (p.at(a * 3) + p.at(b * 3) + p.at(c * 3)) / 3 * POS_XZ_SCALE, mz = h.cz + (p.at(a * 3 + 2) + p.at(b * 3 + 2) + p.at(c * 3 + 2)) / 3 * POS_XZ_SCALE;
    f(xz, y, m, mx, mz);
  }
}

/** Douglas–Peucker on x, z, … */
void simplify(const std::vector<double>& in, double tol, std::vector<double>& out) {
  const size_t n = in.size() / 2;
  if (n <= 2) {
    out = in;
    return;
  }
  std::vector<bool> keep(n, false);
  keep[0] = keep[n - 1] = true;
  std::vector<std::pair<size_t, size_t>> stack = {{0, n - 1}};
  while (!stack.empty()) {
    const auto [a, b] = stack.back();
    stack.pop_back();
    double best = -1;
    size_t at = a;
    for (size_t i = a + 1; i < b; i++) {
      const double t = projectOnSegment(in[i * 2], in[i * 2 + 1], in[a * 2], in[a * 2 + 1], in[b * 2], in[b * 2 + 1]);
      const double px = in[a * 2] + (in[b * 2] - in[a * 2]) * t, pz = in[a * 2 + 1] + (in[b * 2 + 1] - in[a * 2 + 1]) * t;
      const double d = std::hypot(in[i * 2] - px, in[i * 2 + 1] - pz);
      if (d > best) {
        best = d;
        at = i;
      }
    }
    if (best > tol) {
      keep[at] = true;
      stack.push_back({a, at});
      stack.push_back({at, b});
    }
  }
  out.clear();
  for (size_t i = 0; i < n; i++)
    if (keep[i]) out.insert(out.end(), {in[i * 2], in[i * 2 + 1]});
}

}  // namespace

bool pathGroundMaterial(int m) {
  return m == GM_PATH || m == GM_PAVING || m == GM_SETT || m == GM_ASPHALT_OLD || m == GM_CONCRETE || m == GM_GRAVEL || m == GM_DIRT;
}

double BakedPath::length() const {
  double l = 0;
  for (size_t i = 2; i + 1 < line.size(); i += 2) l += std::hypot(line[i] - line[i - 2], line[i + 1] - line[i - 1]);
  return l;
}

std::optional<BakedPath> bakedPathAt(const TileManager& tiles, World* world, double x, double z) {
  // the triangles of paths round the place (a path is followed up to 400 m: the tiles within that reach) – first only
  // those right there (a tap on the bare ground asks this, and is mostly on none)
  const auto gather = [&](GroundTris& g, double reach) {
    for (const auto& entry : tiles.tiles) {
      const LoadedTile& tile = *entry.second;
      const double half = tile.header.size / 2;
      if (std::abs(tile.header.cx - x) > half + reach || std::abs(tile.header.cz - z) > half + reach) continue;
      forGround(tile, false, [&](const std::array<double, 6>& t, double y, int m, double mx, double mz) {
        if (std::abs(mx - x) > reach || std::abs(mz - z) > reach) return;
        // (the strip of a road – its pavement, a paved verge, a gutter – is the road's)
        if (world) {
          SurfaceHit hit;
          if (world->surfaceAt(mx, mz, y + 0.5, hit) && hit.edge && std::abs(hit.y - y) < 1) return;
        }
        g.add(t, m);
      });
    }
  };
  {
    GroundTris near;
    gather(near, 12);
    if (near.at(x, z) < 0) return std::nullopt;
  }
  GroundTris g;
  gather(g, 420);
  const int mat = g.at(x, z);
  if (mat < 0) return std::nullopt;
  const auto here = [&](double px, double pz) { return g.at(px, pz) == mat; };
  // the way it runs at the place: along the longest side of the triangles there
  double dx = 0, dz = 0;
  {
    double best = 0;
    for (size_t i = 0; i < g.tri.size(); i++) {
      if (g.mat[i] != mat) continue;
      const auto& t = g.tri[i];
      if (std::abs(t[0] - x) > 6 || std::abs(t[1] - z) > 6) continue;
      for (int k = 0; k < 3; k++) {
        const int l = (k + 1) % 3;
        const double ex = t[l * 2] - t[k * 2], ez = t[l * 2 + 1] - t[k * 2 + 1];
        const double len = std::hypot(ex, ez);
        if (len > best) {
          best = len;
          dx = ex / len;
          dz = ez / len;
        }
      }
    }
    if (best <= 0) return std::nullopt;
  }
  // across the strip at a place: its middle and its width (none: the place is not on it)
  const auto across = [&](double cx, double cz, double ux, double uz, double& mx, double& mz, double& w) {
    if (!here(cx, cz)) return false;
    const double nx = -uz, nz = ux;
    double lo = 0, hi = 0;
    while (hi < 8 && here(cx + nx * (hi + 0.1), cz + nz * (hi + 0.1))) hi += 0.1;
    while (lo > -8 && here(cx + nx * (lo - 0.1), cz + nz * (lo - 0.1))) lo -= 0.1;
    w = hi - lo + 0.1;
    mx = cx + nx * (hi + lo) / 2;
    mz = cz + nz * (hi + lo) / 2;
    return w >= 0.5 && w <= 9;
  };
  // (the way it runs is better known across the strip: the shortest way over it)
  {
    double bestW = 1e9, bx = dx, bz = dz;
    for (int k = 0; k < 36; k++) {
      const double a = k * 3.141592653589793 / 36, ux = std::cos(a), uz = std::sin(a);
      double mx, mz, w;
      if (across(x, z, ux, uz, mx, mz, w) && w < bestW) {
        bestW = w;
        bx = ux;
        bz = uz;
      }
    }
    dx = bx;
    dz = bz;
  }
  double sx, sz, sw;
  if (!across(x, z, dx, dz, sx, sz, sw)) return std::nullopt;
  std::vector<double> widths = {sw};
  // follow it one way from the start: steps of 1.5 m, bending up to 45° each, each place put into the strip's middle
  const auto walk = [&](double ux, double uz) {
    std::vector<double> pts;
    double cx = sx, cz = sz;
    for (int step = 0; step < 270; step++) {
      bool found = false;
      for (const double turn : {0.0, 0.26, -0.26, 0.52, -0.52, 0.79, -0.79}) {
        const double c = std::cos(turn), s = std::sin(turn);
        const double vx = ux * c - uz * s, vz = ux * s + uz * c;
        double mx, mz, w;
        if (!across(cx + vx * 1.5, cz + vz * 1.5, vx, vz, mx, mz, w)) continue;
        const double l = std::hypot(mx - cx, mz - cz);
        if (l < 0.5) continue;
        ux = (mx - cx) / l;
        uz = (mz - cz) / l;
        cx = mx;
        cz = mz;
        widths.push_back(w);
        found = true;
        break;
      }
      if (!found) break;
      pts.insert(pts.end(), {cx, cz});
      // (round in a ring: back at the start)
      if (step > 6 && std::hypot(cx - sx, cz - sz) < 1.2) break;
    }
    // the end of the strip itself, beyond the last middle
    double e = 0;
    while (e < 1.5 && here(cx + ux * (e + 0.1), cz + uz * (e + 0.1))) e += 0.1;
    if (e > 0.05) pts.insert(pts.end(), {cx + ux * e, cz + uz * e});
    return pts;
  };
  const std::vector<double> fore = walk(dx, dz), back = walk(-dx, -dz);
  std::vector<double> line;
  for (size_t i = back.size(); i >= 2; i -= 2) line.insert(line.end(), {back[i - 2], back[i - 1]});
  line.insert(line.end(), {sx, sz});
  line.insert(line.end(), fore.begin(), fore.end());
  BakedPath out;
  simplify(line, 0.2, out.line);
  for (double& v : out.line) v = round2(v);
  std::sort(widths.begin(), widths.end());
  out.width = std::round(widths[widths.size() / 2] * 10) / 10;
  out.material = mat;
  if (out.line.size() < 4 || out.length() < 1) return std::nullopt;
  return out;
}

Thing pathThing(const BakedPath& path, double x, double y, double z) {
  Thing t;
  t.kind = "path";
  t.x = x;
  t.y = y;
  t.z = z;
  t.ref.k = "path";
  t.ref.at = path.line;
  t.ref.len = path.width;
  t.ref.code = std::to_string(path.material);
  t.record = Json::makeObject();
  t.record.set("w", Json(path.width));
  t.record.set("len", Json(std::round(path.length())));
  t.record.set("mat", Json(path.material));
  return t;
}

BakedPath pathOfRef(const patch::Ref& ref) {
  BakedPath p;
  p.line = ref.at;
  p.width = ref.len;
  p.material = ref.code.empty() ? -1 : std::atoi(ref.code.c_str());
  return p;
}

std::vector<std::string> pathTiles(const patch::Ref& ref) {
  std::vector<std::string> out;
  if (ref.at.size() < 4) return out;
  double x0 = ref.at[0], x1 = ref.at[0], z0 = ref.at[1], z1 = ref.at[1];
  for (size_t i = 0; i + 1 < ref.at.size(); i += 2) {
    x0 = std::min(x0, ref.at[i]);
    x1 = std::max(x1, ref.at[i]);
    z0 = std::min(z0, ref.at[i + 1]);
    z1 = std::max(z1, ref.at[i + 1]);
  }
  const double m = ref.len / 2 + 1;
  for (int ix = gridIndex(x0 - m, TILE); ix <= gridIndex(x1 + m, TILE); ix++)
    for (int iz = gridIndex(z0 - m, TILE); iz <= gridIndex(z1 + m, TILE); iz++) out.push_back(tileKey(ix, iz));
  return out;
}

bool inPathStrip(const patch::Ref& ref, double x, double z, int mat) {
  if (ref.at.size() < 4 || (!ref.code.empty() && mat != std::atoi(ref.code.c_str()))) return false;
  const double reach = ref.len / 2 + 0.35;
  const size_t n = ref.at.size() / 2;
  for (size_t i = 0; i + 1 < n; i++) {
    const double ax = ref.at[i * 2], az = ref.at[i * 2 + 1], bx = ref.at[i * 2 + 2], bz = ref.at[i * 2 + 3];
    if (x < std::min(ax, bx) - reach || x > std::max(ax, bx) + reach || z < std::min(az, bz) - reach || z > std::max(az, bz) + reach) continue;
    const double ex = bx - ax, ez = bz - az, l2 = ex * ex + ez * ez;
    if (l2 <= 0) continue;
    const double t = ((x - ax) * ex + (z - az) * ez) / l2;
    // (not beyond its ends: the pavement it meets there is the road's)
    const double l = std::sqrt(l2);
    if ((i == 0 && t * l < -0.2) || (i + 2 == n && (t - 1) * l > 0.2)) continue;
    const double tc = std::clamp(t, 0.0, 1.0);
    if (std::hypot(x - (ax + ex * tc), z - (az + ez * tc)) <= reach) return true;
  }
  return false;
}

std::vector<std::array<double, 2>> pathTrianglesGone(const LoadedTile& tile, const std::vector<patch::Ref>& paths) {
  std::vector<std::array<double, 2>> out;
  if (paths.empty()) return out;
  forGround(tile, true, [&](const std::array<double, 6>&, double, int m, double mx, double mz) {
    for (const patch::Ref& r : paths)
      if (inPathStrip(r, mx, mz, m)) {
        out.push_back({mx, mz});
        return;
      }
  });
  return out;
}

int surfaceOfGround(int m) {
  switch (m) {
    case GM_ASPHALT:
    case GM_ASPHALT_OLD: return SURF_ASPHALT;
    case GM_CONCRETE: return SURF_CONCRETE;
    case GM_SETT: return SURF_SETT;
    case GM_GRAVEL: return SURF_GRAVEL;
    case GM_DIRT:
    case GM_PATH: return SURF_DIRT;
    default: return SURF_PAVING;
  }
}

Json footpathMembers(double width, int material) {
  // a strip in the middle as narrow as the road's record lets it be, the pavements (walked from 0.9 m on) the rest
  width = std::clamp(width, 2.0, 12.0);
  const double lw = 0.1;
  const double side = std::max(0.9, std::round((width - 2 * lw) / 2 * 100) / 100);
  Json v = Json::makeObject();
  v.set("lw", Json(lw));
  v.set("w", Json(2 * lw));
  v.set("sl", Json(side));
  v.set("sr", Json(side));
  v.set("s", Json(surfaceOfGround(material)));
  v.set("xl.wm", Json(material));
  v.set("xr.wm", Json(material));
  return v;
}

bool isFootpath(const Edge& e) { return (e.no & NO_ALL) != 0 && e.cls == TRACK && e.xl && e.xl->k && *e.xl->k == KERB_FLUSH && e.swL > 0 && e.swR > 0; }

double footpathWidth(const Edge& e) { return std::round((e.width + e.swL + e.swR) * 10) / 10; }

int footpathMaterial(const Edge& e) { return e.xl && e.xl->wm ? *e.xl->wm : GM_PAVING; }

std::vector<double> strokeOutline(const std::vector<double>& stroke, double width) {
  const double half = std::max(0.25, width / 2);
  // the places of the stroke at least a quarter of the brush apart
  std::vector<double> p;
  for (size_t i = 0; i + 1 < stroke.size(); i += 2) {
    if (!p.empty() && std::hypot(stroke[i] - p[p.size() - 2], stroke[i + 1] - p[p.size() - 1]) < half / 2) continue;
    p.insert(p.end(), {stroke[i], stroke[i + 1]});
  }
  const size_t n = p.size() / 2;
  std::vector<double> out;
  if (n == 0) return out;
  constexpr double PI_ = 3.141592653589793;
  if (n == 1) {
    // a dab: a round spot (at least the 4 m² an area needs)
    const double r = std::max(half, 1.2);
    for (int k = 0; k < 12; k++) out.insert(out.end(), {round2(p[0] + std::cos(k * PI_ / 6) * r), round2(p[1] + std::sin(k * PI_ / 6) * r)});
    return out;
  }
  // each side: the places put out by half the width, square to the way there (the mean of the pieces before and after)
  std::vector<double> left, right;
  std::vector<double> dirs;
  for (size_t i = 0; i < n; i++) {
    const size_t a = i == 0 ? 0 : i - 1, b = i + 1 < n ? i + 1 : n - 1;
    double tx = p[b * 2] - p[a * 2], tz = p[b * 2 + 1] - p[a * 2 + 1];
    const double l = std::hypot(tx, tz);
    tx = l > 0 ? tx / l : 1;
    tz = l > 0 ? tz / l : 0;
    dirs.insert(dirs.end(), {tx, tz});
    left.insert(left.end(), {p[i * 2] - tz * half, p[i * 2 + 1] + tx * half});
    right.insert(right.end(), {p[i * 2] + tz * half, p[i * 2 + 1] - tx * half});
  }
  // (on the inner side of a tight bend the places go backwards: those are left out)
  const auto forwardOnly = [&](const std::vector<double>& side) {
    std::vector<double> kept = {side[0], side[1]};
    for (size_t i = 1; i < n; i++) {
      const double ex = side[i * 2] - kept[kept.size() - 2], ez = side[i * 2 + 1] - kept[kept.size() - 1];
      if (ex * dirs[i * 2] + ez * dirs[i * 2 + 1] <= 0.05 && i + 1 < n) continue;
      kept.insert(kept.end(), {side[i * 2], side[i * 2 + 1]});
    }
    return kept;
  };
  const std::vector<double> l = forwardOnly(left), r = forwardOnly(right);
  out = l;
  // the round end at the last place, the right side back, the round end at the first
  const auto cap = [&](size_t i, double sign) {
    const double tx = dirs[i * 2] * sign, tz = dirs[i * 2 + 1] * sign;
    const double a0 = std::atan2(tx, -tz);
    for (int k = 1; k < 6; k++) {
      // (from its left, round the front, to its right)
      const double a = a0 + PI_ / 2 - k * PI_ / 6;
      out.insert(out.end(), {p[i * 2] + std::sin(a) * half, p[i * 2 + 1] - std::cos(a) * half});
    }
  };
  cap(n - 1, 1);
  for (size_t i = r.size(); i >= 2; i -= 2) out.insert(out.end(), {r[i - 2], r[i - 1]});
  cap(0, -1);
  for (double& v : out) v = round2(v);
  return out;
}

}  // namespace fs::ed
