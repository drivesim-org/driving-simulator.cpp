// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/building_paint.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "editor/tools/building_keep.h"

namespace fs::ed {

namespace {

/** a corner of a piece of wall: where it is, its facade numbers, how far along its side of the outline it lies */
struct Corner {
  double x = 0, y = 0, z = 0;
  std::array<double, 4> a{};
  double u = 0;
};
using Piece = std::vector<Corner>;

Corner between(const Corner& p, const Corner& q, double t) {
  Corner r;
  r.x = p.x + (q.x - p.x) * t;
  r.y = p.y + (q.y - p.y) * t;
  r.z = p.z + (q.z - p.z) * t;
  for (size_t k = 0; k < 4; k++) r.a[k] = p.a[k] + (q.a[k] - p.a[k]) * t;
  r.u = p.u + (q.u - p.u) * t;
  return r;
}

/** a piece cut along a line: `up` false – at `at` metres along the wall; true – at the height `at` */
void cut(const Piece& in, bool up, double at, Piece& lo, Piece& hi) {
  const auto value = [&](const Corner& c) {
    const double v = (up ? c.y : c.u) - at;
    return std::abs(v) < 1e-6 ? 0.0 : v;
  };
  for (size_t i = 0; i < in.size(); i++) {
    const Corner& c = in[i];
    const Corner& d = in[(i + 1) % in.size()];
    const double vc = value(c), vd = value(d);
    if (vc <= 0) lo.push_back(c);
    if (vc >= 0) hi.push_back(c);
    if ((vc < 0 && vd > 0) || (vc > 0 && vd < 0)) {
      const Corner mid = between(c, d, vc / (vc - vd));
      lo.push_back(mid);
      hi.push_back(mid);
    }
  }
}

/** twice a piece's area (0: a line, a point) */
double area2(const Piece& p) {
  double ax = 0, ay = 0, az = 0;
  for (size_t k = 1; k + 1 < p.size(); k++) {
    const double ux = p[k].x - p[0].x, uy = p[k].y - p[0].y, uz = p[k].z - p[0].z, vx = p[k + 1].x - p[0].x, vy = p[k + 1].y - p[0].y, vz = p[k + 1].z - p[0].z;
    ax += uy * vz - uz * vy;
    ay += uz * vx - ux * vz;
    az += ux * vy - uy * vx;
  }
  return std::sqrt(ax * ax + ay * ay + az * az);
}

int byteOf(double v) { return static_cast<int>(std::clamp(std::round(v), 0.0, 255.0)); }

}  // namespace

bool whollyAgainst(const std::vector<std::array<double, 2>>& stretches, double length) {
  for (const auto& s : stretches)
    if (s[0] <= 0.3 && s[1] >= length - 0.3) return true;
  return false;
}

void paintBuilding(gen::BldgTile& t, size_t i0, const BuildingSpec& spec, double base, double ox, double oz, std::map<std::string, Skin>& skins) {
  gen::MeshAcc& m = t.bldg;
  if (i0 >= m.idx.size()) return;
  bool any = !spec.wt.empty() || !spec.rt.empty() || spec.painted();
  if (!spec.keep)
    for (const auto& a : spec.against) any = any || !a.second.empty();
  if (!any) return;
  const size_t n = spec.p.size() / 2;
  const std::vector<long> walls = wallsOfTriangles(m, i0, spec.p);
  const double tm = std::max(0.25, spec.tm);
  std::vector<double> length(n, 0);
  for (size_t w = 0; w < n; w++) {
    const size_t j = (w + 1) % n;
    length[w] = std::hypot(spec.p[j * 2] - spec.p[w * 2], spec.p[j * 2 + 1] - spec.p[w * 2 + 1]);
  }
  const auto along = [&](size_t w, double x, double z) {
    const size_t j = (w + 1) % n;
    return ((x - spec.p[w * 2]) * (spec.p[j * 2] - spec.p[w * 2]) + (z - spec.p[w * 2 + 1]) * (spec.p[j * 2 + 1] - spec.p[w * 2 + 1])) / std::max(1e-9, length[w]);
  };
  const auto picture = [&](const std::string& id, const std::array<std::array<double, 3>, 3>& p, const std::array<std::array<double, 2>, 3>& uv) {
    Skin& sk = skins[id];
    const uint32_t first = static_cast<uint32_t>(sk.pos.size() / 3);
    for (size_t k = 0; k < 3; k++) {
      sk.pos.insert(sk.pos.end(), {p[k][0], p[k][1], p[k][2]});
      sk.uv.insert(sk.uv.end(), {uv[k][0], uv[k][1]});
      sk.idx.push_back(first + static_cast<uint32_t>(k));
    }
  };
  // (the run's triangles as they were: the mesh grows while they are gone through)
  const std::vector<uint32_t> run(m.idx.begin() + static_cast<long>(i0), m.idx.end());
  std::vector<uint32_t> out;
  out.reserve(run.size());
  for (size_t ti = 0; ti * 3 + 2 < run.size(); ti++) {
    const uint32_t v[3] = {run[ti * 3], run[ti * 3 + 1], run[ti * 3 + 2]};
    const int st = static_cast<int>(m.a8[v[0] * 4]);
    std::array<std::array<double, 3>, 3> p{};
    for (size_t k = 0; k < 3; k++)
      for (size_t c = 0; c < 3; c++) p[k][c] = m.pos[v[k] * 3 + c];
    const double ax = p[1][0] - p[0][0], ay = p[1][1] - p[0][1], az = p[1][2] - p[0][2], bx = p[2][0] - p[0][0], by = p[2][1] - p[0][1], bz = p[2][2] - p[0][2];
    double nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
    const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len < 1e-12) continue;
    nx /= len;
    ny /= len;
    nz /= len;
    if (st % 16 >= 8) {
      // --- a roof's: its picture on what faces up – level along the face (u) and up its slope (v); the boards under
      // the eaves and their edge stay plain ---
      if (spec.rt.empty() || ny <= 0.3) {
        out.insert(out.end(), {v[0], v[1], v[2]});
        continue;
      }
      const double hl = std::hypot(nx, nz);
      // (level along it: up × n; a level face: east)
      const double e1x = hl > 1e-6 ? nz / hl : 1, e1z = hl > 1e-6 ? -nx / hl : 0;
      // (up the slope: n × e1)
      const double e2x = ny * e1z, e2y = nz * e1x - nx * e1z, e2z = -ny * e1x;
      std::array<std::array<double, 2>, 3> uv{};
      for (size_t k = 0; k < 3; k++) {
        const double dx = p[k][0] - ox, dy = p[k][1] - base, dz = p[k][2] - oz;
        uv[k] = {(dx * e1x + dz * e1z) / tm, (dx * e2x + dy * e2y + dz * e2z) / tm};
      }
      picture(spec.rt, p, uv);
      continue;
    }
    // --- a wall's ---
    const long w = walls[ti];
    const WallFacade* f = nullptr;
    if (w >= 0)
      if (const auto it = spec.fw.find(static_cast<size_t>(w)); it != spec.fw.end() && it->second.painted()) f = &it->second;
    const std::vector<std::array<double, 2>>* blank = nullptr;
    if (w >= 0 && !spec.keep)
      if (const auto it = spec.against.find(static_cast<size_t>(w)); it != spec.against.end() && !it->second.empty() && !whollyAgainst(it->second, length[static_cast<size_t>(w)])) blank = &it->second;
    const double foot = base + (w >= 0 && spec.kept && static_cast<size_t>(w) < spec.kept->foot.size() ? spec.kept->foot[static_cast<size_t>(w)] : 0);
    if (!f && !blank) {
      // (the building's own material: only a picture changes what is drawn)
      if (spec.wt.empty() || spec.wt == "-") {
        out.insert(out.end(), {v[0], v[1], v[2]});
        continue;
      }
      std::array<std::array<double, 2>, 3> uv{};
      for (size_t k = 0; k < 3; k++) uv[k] = {m.a16[v[k] * 4] / tm, (p[k][1] - foot) / tm};
      picture(spec.wt, p, uv);
      continue;
    }
    const size_t wall = static_cast<size_t>(w);
    const double H = wallHeight(spec, wall);
    Piece whole;
    for (size_t k = 0; k < 3; k++) {
      Corner c;
      c.x = p[k][0];
      c.y = p[k][1];
      c.z = p[k][2];
      for (size_t q = 0; q < 4; q++) c.a[q] = m.a16[v[k] * 4 + q];
      c.u = along(wall, c.x, c.z);
      whole.push_back(c);
    }
    std::vector<Piece> pieces{whole};
    const auto cutAll = [&](bool up, double at) {
      std::vector<Piece> next;
      for (const Piece& piece : pieces) {
        Piece lo, hi;
        cut(piece, up, at, lo, hi);
        if (lo.size() >= 3 && area2(lo) > 1e-6) next.push_back(std::move(lo));
        if (hi.size() >= 3 && area2(hi) > 1e-6) next.push_back(std::move(hi));
      }
      pieces = std::move(next);
    };
    if (f) {
      const bool bands = !f->band[BAND_PLINTH].empty() || !f->band[BAND_GROUND].empty() || !f->band[BAND_UPPER].empty() || !f->band[BAND_GABLE].empty();
      if (f->split >= 0 && !f->beyond.empty()) cutAll(false, f->split);
      if (!f->band[BAND_PLINTH].empty()) cutAll(true, foot + std::clamp(f->plinth, 0.1, 2.0));
      if (bands && H > 2.9 + 0.3) cutAll(true, foot + 2.9);
      if (bands) cutAll(true, foot + H);
    }
    if (blank)
      for (const auto& s : *blank) {
        if (s[0] > 0.3) cutAll(false, s[0]);
        if (s[1] < length[wall] - 0.3) cutAll(false, s[1]);
      }
    const std::array<double, 3> was{m.a8[v[0] * 4 + 1], m.a8[v[0] * 4 + 2], m.a8[v[0] * 4 + 3]};
    for (const Piece& piece : pieces) {
      double u = 0, y = 0;
      for (const Corner& c : piece) {
        u += c.u / static_cast<double>(piece.size());
        y += c.y / static_cast<double>(piece.size());
      }
      const WallMaterial mat = wallMaterialAt(spec, wall, u, wallBandAt(f, y - foot, H));
      bool against = st >= 16;
      if (blank)
        for (const auto& s : *blank) against = against || (u > s[0] && u < s[1]);
      if (!mat.wt.empty()) {
        for (size_t k = 1; k + 1 < piece.size(); k++) {
          const Corner* c[3] = {&piece[0], &piece[k], &piece[k + 1]};
          std::array<std::array<double, 3>, 3> q{};
          std::array<std::array<double, 2>, 3> uv{};
          for (size_t i = 0; i < 3; i++) {
            q[i] = {c[i]->x, c[i]->y, c[i]->z};
            uv[i] = {c[i]->a[0] / tm, (c[i]->y - foot) / tm};
          }
          picture(mat.wt, q, uv);
        }
        continue;
      }
      // (the building's own colour stays as the wall had it – lighter or darker by the way it faces; another colour
      // is shaded as the map's build shades walls)
      std::array<double, 3> colour = was;
      if (mat.wc != spec.wc)
        if (const std::optional<gen::RGB> c = gen::rgbOf(mat.wc)) {
          const double shade = 0.94 + 0.08 * std::abs(nx);
          colour = {static_cast<double>(byteOf((*c)[0] * shade)), static_cast<double>(byteOf((*c)[1] * shade)), static_cast<double>(byteOf((*c)[2] * shade))};
        }
      const double style = (mat.st >= 0 ? mat.st % 8 : st % 16) + (against ? 16 : 0);
      std::vector<uint32_t> made;
      for (const Corner& c : piece) made.push_back(m.vert(c.x, c.y, c.z, {style, colour[0], colour[1], colour[2], c.a[0], c.a[1], c.a[2], c.a[3]}));
      // (the cuts keep the corners' order: wound as the wall was)
      for (size_t k = 1; k + 1 < made.size(); k++) out.insert(out.end(), {made[0], made[k], made[k + 1]});
    }
  }
  m.idx.resize(i0);
  m.idx.insert(m.idx.end(), out.begin(), out.end());
}

}  // namespace fs::ed
