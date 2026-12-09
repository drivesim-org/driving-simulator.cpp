// SPDX-License-Identifier: AGPL-3.0-only
/**
 * New roads' signs, bridges and tunnels in the editor (docs/EDITOR.md 7.3 N1, N2; 2.4, lane x) – the steps.  The
 * new road itself and the motorway are lane A's road tool (roadnet_edit.cpp `roadLine`, `addRoadWith`); what is
 * worked out before the operations are written is editor/tools/newroad.h.
 *
 *  - The **signs** of a new road's junctions are put up once the world has the road (its junctions' roles, cuts and
 *    stop lines are the applier's – patch/netops.cpp `rolesOf`): into the step that made the road, so that one undo
 *    takes both.
 *  - A **bridge or tunnel made of a road** (`makeStructure`): its line gets a point every 5 m, the stretch spans
 *    straight between its ends, lifted over (lowered under) the roads it crosses as far as they need, the road
 *    beyond ramps to it; then it is cut at both ends of the stretch (lane A's `changeStretch`) and the part between
 *    gets the flag and the layer of a bridge (1) or a tunnel (−1).
 *  - **The deck and the ramps as handles** (`liftStructure`, `setRamps`): the structure's road higher or lower, the
 *    junctions of two roads at its ends with it, the roads beyond ramped to it over the ramps' length.
 */
#include <algorithm>
#include <cmath>
#include <set>

#include "core/geom.h"
#include "editor/editor.h"
#include "editor/tools/newroad.h"
#include "patch/netops.h"
#include "platform/plat.h"
#include "worldgen/tunnel.h"

namespace fs::ed {

namespace {
double rnd2(double v) { return std::round(v * 100) / 100; }
double smooth(double t) {
  t = std::max(0.0, std::min(1.0, t));
  return t * t * (3 - 2 * t);
}
/** the stations (metres along) of a line's points */
std::vector<double> stationsOf(const std::vector<double>& pts) {
  std::vector<double> at;
  double run = 0;
  for (size_t i = 0; i + 2 < pts.size(); i += 3) {
    if (i > 0) run += std::hypot(pts[i] - pts[i - 3], pts[i + 2] - pts[i - 1]);
    at.push_back(run);
  }
  return at;
}
}  // namespace

// --- the signs of new roads --------------------------------------------------------------------------------------

Task<void> Editor::signNewRoads(size_t index, std::vector<patch::Ref> made) {
  if (made.empty() || !host_.patches || !host_.map) co_return;
  std::shared_ptr<bool> alive = alive_;
  signsPending_++;
  // (the roads are on their way into the world: their chunks are read)
  while (netRunning_ || !netQueue_.empty() || netWide_ || netBusy > 0) {
    co_await plat::sleep(1);
    if (!*alive) co_return;
  }
  signsPending_--;
  // (undone meanwhile, or another step made: the signs are not put up)
  if (session.cursor != index + 1 || index >= session.steps.size()) co_return;
  const World& w = host_.map->world;
  std::set<int> mine;
  std::set<int> nodes;
  for (const patch::Ref& r : made) {
    const int id = host_.patches->madeNet("edge", r.p);
    const Edge* e = id >= 0 ? w.edges[id] : nullptr;
    if (!e) continue;
    mine.insert(id);
    nodes.insert(e->a->id);
    nodes.insert(e->b->id);
  }
  // (a plate of that code standing there already, facing the same way – in the tiles loaded – is not put up again)
  const auto has = [&](double x, double z, double yaw, const std::string& code) {
    if (!host_.tiles) return false;
    for (const auto& entry : host_.tiles->tiles)
      for (const SignPost& p : entry.second->header.signs) {
        if (std::abs(p.x - x) > 30 || std::abs(p.z - z) > 30 || std::hypot(p.x - x, p.z - z) > 30) continue;
        if (std::abs(std::atan2(std::sin(p.yaw - yaw), std::cos(p.yaw - yaw))) > 0.6) continue;
        for (const std::string& c : p.s)
          if (c == code) return true;
      }
    return false;
  };
  std::vector<patch::Op> ops;
  for (const int id : nodes) {
    const Node* n = w.nodes[id];
    if (!n || n->stub) continue;
    for (const SignPost& p : junctionPosts(w, *n, [&](const Edge& e) { return mine.count(e.id) > 0; }, has)) {
      patch::Op o;
      o.op = "add";
      o.k = "sign";
      o.id = session.newThingId();
      o.v = Json::makeObject();
      o.v.set("x", Json(p.x));
      o.v.set("y", Json(p.y));
      o.v.set("z", Json(p.z));
      o.v.set("yaw", Json(p.yaw));
      o.v.set("h", Json(p.h));
      Json plates = Json::makeArray();
      for (const std::string& c : p.s) plates.push(Json(c));
      o.v.set("s", std::move(plates));
      if (p.big) o.v.set("big", Json(1));
      ops.push_back(std::move(o));
    }
  }
  if (ops.empty()) co_return;
  Step& step = session.steps[index];
  step.ops.insert(step.ops.end(), ops.begin(), ops.end());
  session.save();
  sync();
  regen(ops);
  changed();
}

// --- bridges and tunnels -----------------------------------------------------------------------------------------

double Editor::clearanceOf(const Edge& e) const {
  if (!host_.map) return JS_NAN;
  const bool bridge = (e.flags & EF_BRIDGE) != 0;
  double least = JS_NAN;
  for (const Crossed& c : crossingsAlong(host_.map->world, e)) {
    // (a bridge: the roads under it; a tunnel: those over it)
    if (bridge ? c.layer >= e.layer : c.layer <= e.layer) continue;
    const double room = bridge ? c.own - c.y : c.y - c.own;
    if (!(least == least) || room < least) least = room;
  }
  return least;
}

// --- 2.6.x maps lane ---
double rampHeight(double want, double own, double natural, double d, double ramp) {
  const double L = std::max(ramp, 1.0);
  if (d >= L) return own;
  const double half = L / 2;
  const double target = natural + (own - natural) * smooth((d - half) / half);
  return want + (target - want) * smooth(d / L);
}
// --- maps lane: end ---

void Editor::structureOps(const Edge& e, const std::vector<double>& heights, double ramp, Step& step) {
  const World& w = host_.map->world;
  std::vector<double> line = denseLine3(e.pl.pts, 5);
  if (heights.size() != line.size() / 3) return;
  const std::vector<double> at = stationsOf(line);
  const double len = at.back();
  const int cls = e.cls;
  std::vector<double> h = heights;
  const auto terrain = [&](double x, double z, double fallback) {
    const double g = host_.tiles ? host_.tiles->heightAt(x, z) : JS_NAN;
    return g == g ? g : fallback;
  };
  std::vector<patch::Op> moves, geoms;
  for (int end = 0; end < 2; end++) {
    const Node* n = end == 0 ? e.a : e.b;
    if (!n) continue;
    const double want = end == 0 ? h.front() : h.back();
    const double by = want - n->y;
    const double L = ramp > 0 ? ramp : std::max(20.0, std::abs(by) / rampGrade(cls));
    const Edge* beyond = nullptr;
    if (!n->stub && n->arms.size() == 2)
      for (const Arm* a : n->arms)
        if (a->edge != &e) beyond = a->edge;
    if (std::abs(by) < 0.01) continue;
    if (!beyond || beyond == &e) {
      // (a junction of more roads, or the road's end: it stays where it is – the structure's road ramps to it itself)
      for (size_t i = 0; i < h.size(); i++) {
        const double d = end == 0 ? at[i] : len - at[i];
        h[i] = n->y + (h[i] - n->y) * smooth(d / L);
      }
      continue;
    }
    // the junction of two roads goes with the structure (its height), the road beyond ramps to it
    patch::Op m;
    m.op = "set";
    m.t = junctionRef(*n);
    m.v = Json::makeObject();
    m.v.set("x", Json(rnd2(n->x)));
    m.v.set("y", Json(rnd2(want)));
    m.v.set("z", Json(rnd2(n->z)));
    m.was = Json::makeObject();
    m.was.set("x", Json(rnd2(n->x)));
    m.was.set("y", Json(rnd2(n->y)));
    m.was.set("z", Json(rnd2(n->z)));
    moves.push_back(std::move(m));
    std::vector<double> other = denseLine3(beyond->pl.pts, 5);
    const std::vector<double> oat = stationsOf(other);
    const bool fromA = beyond->a == n;
    const double olen = oat.empty() ? 0 : oat.back();
    // (the road beyond keeps its far end: a ramp longer than it ends there)
    const double ramp = std::min(L, olen);
    for (size_t i = 0; i < oat.size(); i++) {
      const double d = fromA ? oat[i] : olen - oat[i];
      // (from the junction's new height to what the road beyond would have of itself – the ground, where the
      // structure was one already: its own heights)
      const double natural = (beyond->flags & (EF_BRIDGE | EF_TUNNEL)) ? other[i * 3 + 1] : terrain(other[i * 3], other[i * 3 + 2], other[i * 3 + 1]);
      // (2.6.x maps lane: was the ground up to the ramp's end and its own heights from there – a step where the road
      // already ramped to another structure, which threw a car off the road at speed: game_newroads_test)
      other[i * 3 + 1] = rnd2(rampHeight(want, other[i * 3 + 1], natural, d, ramp));
    }
    patch::Op g;
    g.op = "geom";
    g.t = roadRef(*beyond);
    g.p = std::move(other);
    geoms.push_back(std::move(g));
  }
  for (size_t i = 0; i < h.size(); i++) line[i * 3 + 1] = rnd2(h[i]);
  patch::Op g;
  g.op = "geom";
  g.t = roadRef(e);
  g.p = std::move(line);
  geoms.insert(geoms.begin(), std::move(g));
  (void)w;
  // (the junctions first: the roads' ends follow them – then the lines, whose ends stay at their junctions)
  step.ops.insert(step.ops.end(), moves.begin(), moves.end());
  step.ops.insert(step.ops.end(), geoms.begin(), geoms.end());
}

bool Editor::makeStructure(const std::string& kind, double s0, double s1, std::string* why) {
  if (!selected || selected->kind != "edge" || !others.empty() || !host_.map || !host_.map->pieces || selected->ref.n < 0) return false;
  const Edge* e = host_.map->world.edges[selected->ref.n];
  if (!e || e->a == e->b) return false;
  const bool bridge = kind == "bridge";
  if (!bridge && kind != "tunnel") return false;
  if (e->flags & (EF_BRIDGE | EF_TUNNEL)) {
    if (why) *why = "already";
    return false;
  }
  if (s0 > s1) std::swap(s0, s1);
  s0 = std::max(0.0, s0);
  s1 = std::min(e->len, s1);
  if (s1 - s0 < 6) {
    if (why) *why = "short";
    return false;
  }
  // the heights: the stretch spans straight between its ends (a deck, a tube) – over (under) the roads it crosses
  // with their headroom, the road ramps to it
  const std::vector<double> line = denseLine3(e->pl.pts, 5);
  const std::vector<double> at = stationsOf(line);
  std::vector<double> h(at.size());
  for (size_t i = 0; i < at.size(); i++) h[i] = line[i * 3 + 1];
  const double y0 = heightAlong(at, h, s0), y1 = heightAlong(at, h, s1);
  for (size_t i = 0; i < at.size(); i++)
    if (at[i] > s0 && at[i] < s1) h[i] = y0 + (y1 - y0) * (at[i] - s0) / (s1 - s0);
  std::vector<Crossed> crossed;
  for (const Crossed& c : crossingsAlong(host_.map->world, *e))
    if (c.along > s0 && c.along < s1) crossed.push_back(c);
  h = gradeSeparated(at, h, crossed, bridge, rampGrade(e->cls));
  // (its ends stay at their junctions: what the structure needs beyond them, the handles give)
  h.front() = line[1];
  h.back() = line[line.size() - 2];
  Step pre;
  structureOps(*e, h, rampMetres, pre);
  // the geometry first – then the cuts and the flag (lane A's stretch: one step, the part between selected)
  std::vector<patch::Op> first = std::move(pre.ops);
  nextStep = [first](Step& step) {
    step.ops.insert(step.ops.begin(), first.begin(), first.end());
    step.label = "ed.step.structure";
  };
  const bool ok = changeStretch(s0, s1, [bridge](const Thing&) {
    Json v = Json::makeObject();
    v.set(bridge ? "f&1" : "f&2", Json(1));
    v.set("ly", Json(bridge ? 1 : -1));
    return v;
  });
  nextStep = nullptr;
  return ok;
}

bool Editor::liftStructure(double by) {
  if (!selected || selected->kind != "edge" || !others.empty() || !host_.map || !host_.map->pieces || selected->ref.n < 0) return false;
  const Edge* e = host_.map->world.edges[selected->ref.n];
  if (!e || !(e->flags & (EF_BRIDGE | EF_TUNNEL)) || std::abs(by) < 0.01) return false;
  const std::vector<double> line = denseLine3(e->pl.pts, 5);
  std::vector<double> h;
  for (size_t i = 1; i < line.size(); i += 3) h.push_back(line[i] + by);
  Step step;
  step.label = "ed.step.structureLift";
  step.what = selected->label;
  structureOps(*e, h, rampMetres, step);
  if (step.ops.empty()) return false;
  return apply(std::move(step), selected->ref);
}

bool Editor::setRamps(double metres) {
  rampMetres = std::max(0.0, metres);
  if (!selected || selected->kind != "edge" || !others.empty() || !host_.map || !host_.map->pieces || selected->ref.n < 0) return false;
  const Edge* e = host_.map->world.edges[selected->ref.n];
  if (!e || !(e->flags & (EF_BRIDGE | EF_TUNNEL)) || rampMetres <= 0) return false;
  const std::vector<double> line = denseLine3(e->pl.pts, 5);
  std::vector<double> h;
  for (size_t i = 1; i < line.size(); i += 3) h.push_back(line[i]);
  // (the ends where they are: the roads beyond ramp anew – a junction of two roads is "moved" to its own height)
  Step step;
  step.label = "ed.step.structureRamps";
  step.what = selected->label;
  const World& w = host_.map->world;
  for (int end = 0; end < 2; end++) {
    const Node* n = end == 0 ? e->a : e->b;
    if (!n || n->stub || n->arms.size() != 2) continue;
    for (const Arm* a : n->arms) {
      const Edge* beyond = a->edge;
      if (beyond == e) continue;
      std::vector<double> other = denseLine3(beyond->pl.pts, 5);
      const std::vector<double> oat = stationsOf(other);
      const bool fromA = beyond->a == n;
      const double olen = oat.empty() ? 0 : oat.back();
      const double ramp = std::max(1.0, std::min(rampMetres, olen));
      for (size_t i = 0; i < oat.size(); i++) {
        const double d = fromA ? oat[i] : olen - oat[i];
        const double g = host_.tiles ? host_.tiles->heightAt(other[i * 3], other[i * 3 + 2]) : JS_NAN;
        const double natural = g == g && !(beyond->flags & (EF_BRIDGE | EF_TUNNEL)) ? g : other[i * 3 + 1];
        // (beyond the ramp the road lies on the ground again – up to its last ten metres: its far end stays where it is)
        const double settled = natural + (other[i * 3 + 1] - natural) * smooth((d - (olen - 10)) / 10);
        other[i * 3 + 1] = rnd2(d >= ramp ? settled : n->y + (settled - n->y) * smooth(d / ramp));
      }
      patch::Op o;
      o.op = "geom";
      o.t = roadRef(*beyond);
      o.p = std::move(other);
      step.ops.push_back(std::move(o));
    }
  }
  (void)w;
  if (step.ops.empty()) return false;
  return apply(std::move(step), selected->ref);
}

bool Editor::clearBeneath(std::string* why) {
  if (!selected || selected->kind != "edge" || !host_.map || selected->ref.n < 0) return false;
  const Edge* e = host_.map->world.edges[selected->ref.n];
  if (!e || !(e->flags & (EF_BRIDGE | EF_TUNNEL))) return false;
  const bool bridge = (e->flags & EF_BRIDGE) != 0;
  double need = 0;
  for (const Crossed& c : crossingsAlong(host_.map->world, *e)) {
    if (bridge ? c.layer >= e->layer : c.layer <= e->layer) continue;
    // (elevation.ts: the headroom of the road beneath; under a road, the tube's and the road's deck above it)
    const double room = bridge ? c.own - c.y : c.y - c.own;
    const double want = bridge ? headroomFor(c.tier) : gen::TUNNEL_CLEAR + 0.8;
    need = std::max(need, want - room);
  }
  if (need <= 0.05) {
    if (why) *why = "clear";
    return false;
  }
  return liftStructure(bridge ? rnd2(need + 0.05) : -rnd2(need + 0.05));
}

bool Editor::removeStructure() {
  if (!selected || selected->kind != "edge" || !others.empty() || !host_.map || !host_.map->pieces || selected->ref.n < 0) return false;
  const Edge* e = host_.map->world.edges[selected->ref.n];
  if (!e || !(e->flags & (EF_BRIDGE | EF_TUNNEL))) return false;
  const bool bridge = (e->flags & EF_BRIDGE) != 0;
  // back on the ground: its heights the terrain's (where it is known), its ends with it
  const std::vector<double> line = denseLine3(e->pl.pts, 5);
  std::vector<double> h;
  for (size_t i = 0; i + 2 < line.size(); i += 3) {
    const double g = host_.tiles ? host_.tiles->heightAt(line[i], line[i + 2]) : JS_NAN;
    h.push_back(g == g ? g : line[i + 1]);
  }
  Step step;
  step.label = "ed.step.structureGone";
  step.what = selected->label;
  structureOps(*e, h, rampMetres, step);
  patch::Op o;
  o.op = "set";
  o.t = roadRef(*e);
  o.v = Json::makeObject();
  o.v.set(bridge ? "f&1" : "f&2", Json(0));
  o.v.set("ly", Json(0));
  o.was = Json::makeObject();
  o.was.set(bridge ? "f&1" : "f&2", Json(1));
  o.was.set("ly", Json(e->layer));
  step.ops.push_back(std::move(o));
  return apply(std::move(step), selected->ref);
}

}  // namespace fs::ed
