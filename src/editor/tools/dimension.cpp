// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/dimension.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "editor/tools/baked.h"
#include "spatial/grid.h"

namespace fs::ed {

namespace {

/** the foot of the perpendicular from (x, z) onto the stretch a–b; its distance */
double footOn(double x, double z, double ax, double az, double bx, double bz, double& fx, double& fz) {
  const double ux = bx - ax, uz = bz - az, l2 = ux * ux + uz * uz;
  const double t = l2 > 1e-12 ? std::clamp(((x - ax) * ux + (z - az) * uz) / l2, 0.0, 1.0) : 0.0;
  fx = ax + ux * t;
  fz = az + uz * t;
  return std::hypot(x - fx, z - fz);
}

double cm(double v) { return std::round(v * 100) / 100; }

}  // namespace

bool dimensionKind(const std::string& kind) { return kind == "sign" || kind == "object" || kind == "tree"; }

std::vector<Dimension> thingDimensions(const Editor& ed, const Thing& t) {
  std::vector<Dimension> out;
  if (!dimensionKind(t.kind)) return out;
  const PickWorld pw = ed.world();
  const double x = t.x, z = t.z, r = DIMENSION_REACH;
  // --- the kerb: the edge of the nearest road's carriageway (a road on another level – a bridge – is not meant) ---
  if (pw.world) {
    Dimension best;
    double bestD = r;
    pw.world->edgesInBox(x - r - 15, z - r - 15, x + r + 15, z + r + 15, [&](const Edge& e) {
      if (e.lanesF + e.lanesB <= 0 || e.width < 0.5 || e.layer != 0) return;
      PolyProjection pr;
      projectOnPolyline(e.pl, x, z, pr);
      if (pr.s <= 0.01 || pr.s >= e.len - 0.01) return;
      PolySample at;
      samplePolyline(e.pl, pr.s, at);
      if (t.y == t.y && std::abs(at.y - t.y) > 4) return;
      const double d = std::abs(std::abs(pr.off) - e.width / 2);
      if (d >= bestD) return;
      const double sd = pr.off >= 0 ? 1 : -1;
      bestD = d;
      best.kind = "kerb";
      best.x2 = at.x + at.tz * sd * e.width / 2;
      best.z2 = at.z - at.tx * sd * e.width / 2;
      best.what = !e.name.empty() ? e.name : e.ref;
    });
    if (!best.kind.empty()) {
      best.x1 = x;
      best.z1 = z;
      best.metres = cm(bestD);
      out.push_back(best);
    }
  }
  if (!pw.tiles) return out;
  const int x0 = gridIndex(x - r, TILE), x1 = gridIndex(x + r, TILE), z0 = gridIndex(z - r, TILE), z1 = gridIndex(z + r, TILE);
  // --- the wall of a building (not of one the patches took away; not for a thing fixed to a wall: it is on it) ---
  if (!t.record.at("on").isObject()) {
    Dimension best;
    double bestD = r;
    for (int ix = x0; ix <= x1; ix++)
      for (int iz = z0; iz <= z1; iz++) {
        const auto it = pw.tiles->tiles.find(tileKey(ix, iz));
        if (it == pw.tiles->tiles.end() || !it->second) continue;
        const LoadedTile& tile = *it->second;
        const size_t n = buildingCount(tile);
        if (!n) continue;
        const std::vector<size_t> gone = pw.patches ? bakedGone(*pw.patches, tile).rings : std::vector<size_t>();
        for (size_t k = 0; k < n; k++) {
          if (std::find(gone.begin(), gone.end(), k) != gone.end()) continue;
          const std::vector<double> ring = buildingRing(tile, k);
          const size_t m = ring.size() / 2;
          for (size_t i = 0; i < m && m >= 3; i++) {
            const size_t j = (i + 1) % m;
            double fx = 0, fz = 0;
            const double d = footOn(x, z, ring[i * 2], ring[i * 2 + 1], ring[j * 2], ring[j * 2 + 1], fx, fz);
            if (d >= bestD) continue;
            bestD = d;
            best.kind = "wall";
            best.x2 = fx;
            best.z2 = fz;
          }
        }
      }
    if (!best.kind.empty()) {
      best.x1 = x;
      best.z1 = z;
      best.metres = cm(bestD);
      out.push_back(best);
    }
  }
  // --- the nearest other sign or thing ---
  {
    Dimension best;
    double bestD = r;
    const auto consider = [&](const std::string& key, const std::string& kind, int32_t ed, double ox, double oz, const std::string& what) {
      const bool self = kind == t.kind && key == t.tile && ((t.ed != patch::ED_UNKNOWN && ed == t.ed) || std::hypot(ox - x, oz - z) < 0.01);
      if (self) return;
      const double d = std::hypot(ox - x, oz - z);
      if (d >= bestD || d < 0.01) return;
      bestD = d;
      best.kind = "thing";
      best.x2 = ox;
      best.z2 = oz;
      best.what = what;
    };
    for (int ix = x0; ix <= x1; ix++)
      for (int iz = z0; iz <= z1; iz++) {
        const std::string key = tileKey(ix, iz);
        const auto it = pw.tiles->tiles.find(key);
        if (it == pw.tiles->tiles.end() || !it->second) continue;
        for (const SignPost& s : it->second->header.signs) consider(key, "sign", s.ed, s.x, s.z, "sign");
        for (const TileObject& o : it->second->header.objects) consider(key, "object", o.ed, o.x, o.z, o.k);
      }
    if (!best.kind.empty()) {
      best.x1 = x;
      best.z1 = z;
      best.metres = cm(bestD);
      out.push_back(best);
    }
  }
  return out;
}

bool setDimension(Editor& ed, const Dimension& d, double metres) {
  if (!ed.selected || !dimensionKind(ed.selected->kind)) return false;
  metres = cm(std::clamp(metres, 0.0, 100.0));
  if (std::abs(metres - d.metres) < 0.005) return false;
  // (along the line from the place it is measured to, through the thing; a thing standing on that place: no way to go)
  const double ux = d.x1 - d.x2, uz = d.z1 - d.z2, l = std::hypot(ux, uz);
  if (l < 0.005) return false;
  return ed.moveTo(d.x2 + ux / l * metres, d.z2 + uz / l * metres);
}

}  // namespace fs::ed
