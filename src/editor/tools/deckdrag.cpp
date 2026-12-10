// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/deckdrag.h"

#include <algorithm>
#include <cmath>

#include "editor/editor.h"
#include "world/world.h"

namespace fs::ed {

bool deckGrab(const Edge& e, const Vector3& o, const Vector3& dir, DeckDrag& out, double reach) {
  const std::vector<double>& p = e.pl.pts;
  const double dl = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
  if (p.size() < 6 || dl < 1e-12) return false;
  const double ux = dir.x / dl, uy = dir.y / dl, uz = dir.z / dl;
  double best = reach;
  bool found = false;
  for (size_t i = 0; i + 5 < p.size(); i += 3) {
    // the nearest points of the ray (o + t u, t ≥ 0) and the piece (a + s v, 0 ≤ s ≤ 1)
    const double ax = p[i], ay = p[i + 1], az = p[i + 2];
    const double vx = p[i + 3] - ax, vy = p[i + 4] - ay, vz = p[i + 5] - az;
    const double wx = o.x - ax, wy = o.y - ay, wz = o.z - az;
    const double b = ux * vx + uy * vy + uz * vz, c = vx * vx + vy * vy + vz * vz;
    const double d = ux * wx + uy * wy + uz * wz, f = vx * wx + vy * wy + vz * wz;
    const double den = c - b * b;  // (|u| = 1)
    double s = den > 1e-9 ? (f - b * d) / den : 0;
    s = std::clamp(s, 0.0, 1.0);
    double t = b * s - d;
    if (t < 0) {
      t = 0;
      s = c > 1e-12 ? std::clamp(-f / c, 0.0, 1.0) : 0;
    }
    const double px = ax + vx * s, py = ay + vy * s, pz = az + vz * s;
    const double qx = o.x + ux * t, qy = o.y + uy * t, qz = o.z + uz * t;
    const double dist = std::sqrt((px - qx) * (px - qx) + (py - qy) * (py - qy) + (pz - qz) * (pz - qz));
    if (dist <= best) {
      best = dist;
      found = true;
      out.at = {px, py, pz};
    }
  }
  if (!found) return false;
  // (the upright plane faces the camera: the ray's way over the ground, turned back)
  const double hl = std::hypot(ux, uz);
  out.facing = hl > 1e-6 ? std::array<double, 2>{-ux / hl, -uz / hl} : std::array<double, 2>{0, 1};
  out.edge = e.id;
  out.by = 0;
  return true;
}

double deckLift(const DeckDrag& g, const Vector3& o, const Vector3& dir) {
  const double nx = g.facing[0], nz = g.facing[1];
  const double dn = dir.x * nx + dir.z * nz;
  // (a ray along the plane meets it nowhere: the lift stays)
  if (std::abs(dn) < 1e-9) return g.by;
  const double t = ((g.at[0] - o.x) * nx + (g.at[2] - o.z) * nz) / dn;
  if (t <= 0) return g.by;
  const double y = o.y + dir.y * t;
  const double by = std::round((y - g.at[1]) / DECK_STEP) * DECK_STEP;
  return std::clamp(by, -30.0, 30.0);
}

bool deckDragged(Editor& ed, DeckDrag& d, int phase, const Vector3& origin, const Vector3& dir, const std::function<void(double by)>& say) {
  if (phase == 0) {
    d = DeckDrag{};
    if (!ed.selected || ed.selected->kind != "edge" || ed.selected->ref.n < 0 || !ed.others.empty() || !ed.host().map) return false;
    const World& w = ed.host().map->world;
    if (ed.selected->ref.n >= static_cast<int>(w.edges.size())) return false;
    const Edge* e = w.edges[ed.selected->ref.n];
    if (!e || !(e->flags & (EF_BRIDGE | EF_TUNNEL))) return false;
    return deckGrab(*e, origin, dir, d);
  }
  if (d.edge < 0) return false;
  if (phase == 1) {
    const double by = deckLift(d, origin, dir);
    if (by != d.by && say) say(by);
    d.by = by;
    return true;
  }
  const double by = d.by;
  d = DeckDrag{};
  // (lifted: the deck goes by what was pulled – one step of the editor; broken off: nothing)
  if (phase == 2 && std::abs(by) >= DECK_STEP) return ed.liftStructure(by);
  return phase == 2 || phase == 3;
}

}  // namespace fs::ed
