// SPDX-License-Identifier: AGPL-3.0-only
// An interchange from one tap (editor/tools/interchange.h – 2.5.0, lane z).
#include "editor/tools/interchange.h"

#include <algorithm>
#include <array>
#include <functional>
#include <cmath>
#include <optional>

#include "core/geom.h"
#include "editor/editor.h"
#include "editor/tools/newroad.h"

namespace fs::ed {

namespace {

bool isCarriageway(const Edge& e) { return e.cls == MOTORWAY && (e.lanesF == 0) != (e.lanesB == 0); }

/** may an interchange's slip road meet it (a road of the network one drives on, not a motorway's) */
bool isCrossRoad(const Edge& e) { return e.cls > MOTORWAY_LINK && e.cls <= RESIDENTIAL && e.a != e.b && (e.lanesF > 0 || e.lanesB > 0); }

/** the way a carriageway is driven at station s (unit x, z) */
std::array<double, 2> travel(const Edge& e, double s) {
  PolySample p;
  samplePolyline(e.pl, s, p);
  const double k = e.lanesF > 0 ? 1 : -1;
  return {p.tx * k, p.tz * k};
}

struct Hit {
  const Edge* m = nullptr;
  const Edge* r = nullptr;
  double x = 0, z = 0;
  /** the carriageway's way, the road's line there */
  std::array<double, 2> t{}, u{};
};

/** a place on a road that `ok` allows, within `within` m of (x, z) – its point there */
std::optional<std::array<double, 2>> roadPoint(const World& w, double x, double z, double within, const std::function<bool(const Edge&)>& ok) {
  std::optional<std::array<double, 2>> out;
  double best = within;
  w.edgesInBox(x - within - 20, z - within - 20, x + within + 20, z + within + 20, [&](const Edge& e) {
    if (!ok(e)) return;
    PolyProjection p;
    projectOnPolyline(e.pl, x, z, p);
    if (p.s < 6 || p.s > e.len - 6) return;
    const double d = std::sqrt(p.d2);
    if (d >= best) return;
    PolySample q;
    samplePolyline(e.pl, p.s, q);
    best = d;
    out = std::array<double, 2>{q.x, q.z};
  });
  return out;
}

/** a place along a carriageway: where, and the way it is driven there */
struct Along {
  double x = 0, z = 0, tx = 0, tz = 0;
};

/**
 * `dist` m along a carriageway from station `s` of `e` – the way it is driven (`ahead`) or back against it – over the
 * carriageways that go on from its junctions; none where it ends or runs onto a bridge or into a tunnel there.
 */
std::optional<Along> alongWay(const Edge& start, double s, bool ahead, double dist) {
  const Edge* e = &start;
  for (int hops = 0; hops < 40 && e; hops++) {
    const int k = (e->lanesF > 0 ? 1 : -1) * (ahead ? 1 : -1);
    const double target = s + k * dist;
    if (target >= 0 && target <= e->len) {
      if (e->flags & (EF_BRIDGE | EF_TUNNEL)) return std::nullopt;
      if (target < 6 || target > e->len - 6) {
        // (too near a junction to cut there: a little further)
        dist += 8;
        continue;
      }
      PolySample p;
      samplePolyline(e->pl, target, p);
      const std::array<double, 2> t = travel(*e, target);
      return Along{p.x, p.z, t[0], t[1]};
    }
    dist -= k > 0 ? e->len - s : s;
    const Node* n = k > 0 ? e->b : e->a;
    const Edge* next = nullptr;
    if (n)
      for (const Arm* arm : n->arms) {
        const Edge* c = arm->edge;
        if (!c || c == e || !isCarriageway(*c)) continue;
        const bool fwd = c->lanesF > 0;
        // (ahead: one that is driven away from the junction; back: one driven towards it)
        const bool fits = ahead ? (fwd ? c->a == n : c->b == n) : (fwd ? c->b == n : c->a == n);
        if (fits) next = c;
      }
    if (!next) return std::nullopt;
    e = next;
    const int kn = (e->lanesF > 0 ? 1 : -1) * (ahead ? 1 : -1);
    s = kn > 0 ? 0 : e->len;
  }
  return std::nullopt;
}

/** a cubic curve from p0 to p3, a point every `step` m or so (p0 first, p3 last) */
std::vector<double> curve(std::array<double, 2> p0, std::array<double, 2> p1, std::array<double, 2> p2, std::array<double, 2> p3, double step) {
  const double len = std::hypot(p1[0] - p0[0], p1[1] - p0[1]) + std::hypot(p2[0] - p1[0], p2[1] - p1[1]) + std::hypot(p3[0] - p2[0], p3[1] - p2[1]);
  const int n = std::max(4, static_cast<int>(std::ceil(len / step)));
  std::vector<double> out;
  for (int i = 0; i <= n; i++) {
    const double t = static_cast<double>(i) / n, a = 1 - t;
    for (int c = 0; c < 2; c++) out.push_back(std::round((a * a * a * p0[static_cast<size_t>(c)] + 3 * a * a * t * p1[static_cast<size_t>(c)] + 3 * a * t * t * p2[static_cast<size_t>(c)] + t * t * t * p3[static_cast<size_t>(c)]) * 100) / 100);
  }
  return out;
}

}  // namespace

InterchangePlan planInterchange(const World& w, double x, double z, double reach) {
  InterchangePlan plan;
  plan.why = "crossing";
  // where carriageways cross roads (in the plan – over or under them)
  std::vector<const Edge*> ways, roads;
  w.edgesInBox(x - reach - 60, z - reach - 60, x + reach + 60, z + reach + 60, [&](const Edge& e) {
    if (isCarriageway(e)) ways.push_back(&e);
    else if (isCrossRoad(e)) roads.push_back(&e);
  });
  std::vector<Hit> hits;
  for (const Edge* m : ways)
    for (const Edge* r : roads) {
      const std::vector<double>& a = m->pl.pts;
      const std::vector<double>& b = r->pl.pts;
      for (size_t i = 0; i + 5 < a.size(); i += 3)
        for (size_t k = 0; k + 5 < b.size(); k += 3) {
          const LineHit h = segSeg(a[i], a[i + 2], a[i + 3], a[i + 5], b[k], b[k + 2], b[k + 3], b[k + 5]);
          if (!h) continue;
          Hit hit;
          hit.m = m;
          hit.r = r;
          hit.x = a[i] + h.t * (a[i + 3] - a[i]);
          hit.z = a[i + 2] + h.t * (a[i + 5] - a[i + 2]);
          PolyProjection pm, pr;
          projectOnPolyline(m->pl, hit.x, hit.z, pm);
          projectOnPolyline(r->pl, hit.x, hit.z, pr);
          hit.t = travel(*m, pm.s);
          PolySample q;
          samplePolyline(r->pl, pr.s, q);
          hit.u = {q.tx, q.tz};
          hits.push_back(hit);
        }
    }
  // the one nearest the tap, and the other carriageway's crossing of the same road beside it
  const Hit* first = nullptr;
  double best = reach;
  for (const Hit& h : hits) {
    const double d = std::hypot(h.x - x, h.z - z);
    if (d < best) {
      best = d;
      first = &h;
    }
  }
  if (!first) return plan;
  const Hit* second = nullptr;
  best = 90;
  for (const Hit& h : hits) {
    if (h.m == first->m || h.t[0] * first->t[0] + h.t[1] * first->t[1] > -0.5 || std::abs(h.u[0] * first->u[0] + h.u[1] * first->u[1]) < 0.7) continue;
    const double d = std::hypot(h.x - first->x, h.z - first->z);
    if (d > 1 && d < best) {
      best = d;
      second = &h;
    }
  }
  if (!second) return plan;
  plan.x = (first->x + second->x) / 2;
  plan.z = (first->z + second->z) / 2;
  plan.why = "room";
  for (const Hit* side : {first, second}) {
    // outwards: from the motorway's middle to this carriageway; the road crossed that way
    double vx = side->x - plan.x, vz = side->z - plan.z;
    const double vl = std::hypot(vx, vz);
    vx /= vl;
    vz /= vl;
    const double us = side->u[0] * vx + side->u[1] * vz > 0 ? 1 : -1;
    const double ux = side->u[0] * us, uz = side->u[1] * us;
    const double tx = side->t[0], tz = side->t[1];
    // the junction on the road crossed: beside the motorway, on a stretch of it on the ground
    const auto groundRoad = [](const Edge& e) { return isCrossRoad(e) && !(e.flags & (EF_BRIDGE | EF_TUNNEL)); };
    std::optional<std::array<double, 2>> e;
    for (const double d : INTERCHANGE_BESIDE) {
      if (d < side->m->width / 2 + 25) continue;
      e = roadPoint(w, side->x + ux * d, side->z + uz * d, 8, groundRoad);
      if (e) break;
    }
    // where the slip roads leave and join the carriageway: along it (it may curve) before and after the crossing, on a
    // stretch of it on the ground – and the way it is driven there
    PolyProjection pm;
    projectOnPolyline(side->m->pl, side->x, side->z, pm);
    std::optional<Along> off, on;
    for (const double l : INTERCHANGE_ALONG) {
      off = alongWay(*side->m, pm.s, false, l);
      on = alongWay(*side->m, pm.s, true, l);
      if (off && on) break;
    }
    if (!e || !off || !on) {
      plan.sides.clear();
      return plan;
    }
    // off: from the carriageway, out to the side, onto the road crossed – then from there back onto the carriageway
    const std::array<double, 2> pOff{off->x, off->z}, pOn{on->x, on->z};
    const double lOff = std::hypot((*e)[0] - off->x, (*e)[1] - off->z);
    const double lOn = std::hypot(on->x - (*e)[0], on->z - (*e)[1]);
    // (outwards at each end: to the side of the carriageway away from the motorway's middle)
    const auto outward = [&](const Along& a) {
      double nx = a.tz, nz = -a.tx;
      if (nx * vx + nz * vz < 0) {
        nx = -nx;
        nz = -nz;
      }
      return std::array<double, 2>{nx, nz};
    };
    const std::array<double, 2> oOff = outward(*off), oOn = outward(*on);
    const std::vector<double> a = curve(pOff, {off->x + off->tx * lOff * 0.45 + oOff[0] * 4, off->z + off->tz * lOff * 0.45 + oOff[1] * 4}, {(*e)[0] - tx * lOff * 0.3, (*e)[1] - tz * lOff * 0.3}, *e, 10);
    const std::vector<double> b = curve(*e, {(*e)[0] + tx * lOn * 0.3, (*e)[1] + tz * lOn * 0.3}, {on->x - on->tx * lOn * 0.45 + oOn[0] * 4, on->z - on->tz * lOn * 0.45 + oOn[1] * 4}, pOn, 10);
    // (the point on the road crossed itself is left out: the line crosses it there, and is joined to it)
    std::vector<double> line(a.begin(), a.end() - 2);
    line.insert(line.end(), b.begin() + 2, b.end());
    plan.sides.push_back(std::move(line));
  }
  plan.ok = true;
  plan.why.clear();
  return plan;
}

bool Editor::makeInterchange(double x, double z, std::string* why) {
  if (!host_.map || !host_.map->pieces) return false;
  const InterchangePlan plan = planInterchange(host_.map->world, x, z);
  if (!plan.ok) {
    if (why) *why = plan.why;
    return false;
  }
  Step step;
  step.label = "ed.step.interchange";
  std::vector<patch::Ref> made;
  std::vector<SharedCut> cuts;
  const size_t at = step.ops.size();
  for (const std::vector<double>& side : plan.sides)
    if (!roadLine(step, side, slipRoadRecord(), "join", why, &made, &cuts)) return false;
  emitCuts(step, at, std::move(cuts));
  others.clear();
  select(std::nullopt);
  commit(std::move(step));
  changed();
  // (the signs of its junctions – 330.1 at the start of each slip road onto the motorway – into the same step)
  signNewRoads(session.cursor - 1, std::move(made)).detach();
  return true;
}

}  // namespace fs::ed
