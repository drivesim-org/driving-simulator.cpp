// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The network's structure in the editor (docs/EDITOR.md 5.5, slice R2; lane A): roads taken away, given another
 * centre line, cut in two, joined, junctions made one – as steps of the session (the applier's operations of
 * patch/netops.h) – and how such a step reaches the world: not only the roads it names change, but the junctions
 * at their ends and the roads that meet there (their arms, cuts, who gives way), and a road may be new or gone.
 * So the chunks of all of them are read, patched, and what they say now is put into the world, what they no longer
 * hold taken out of it (MapLoader::edit); the picture of all of it is made anew (RoadRegen).
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <optional>
#include <map>
#include <set>
#include <unordered_map>

#include "core/geom.h"
#include "editor/editor.h"
#include "editor/tools/newroad.h"
#include "patch/netops.h"
#include "platform/plat.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"
#include "world/worldjson.h"
#include "worldgen/elevation.h"

namespace fs::ed {

namespace {
double rnd2(double v) { return std::round(v * 100) / 100; }

/** the way a one-way road is driven: 1 from a to b, -1 from b to a, 0 both ways (or none) */
int oneWayOf(const Edge& e) {
  if (e.lanesF > 0 && e.lanesB == 0) return 1;
  if (e.lanesB > 0 && e.lanesF == 0) return -1;
  return 0;
}

/** a side of a road's cross-section as the record's member (null: nothing said) */
Json sideJson(const std::shared_ptr<const RoadSideJson>& side) {
  if (!side) return Json();
  Json j;
  Json::parse(jsonText(*side), j);
  return j;
}
}  // namespace

patch::Ref Editor::roadRef(const Edge& e) const {
  patch::Ref r;
  r.k = "edge";
  r.n = e.id;
  r.osm = {e.osm, e.a ? e.a->osm : 0, e.b ? e.b->osm : 0};
  PolySample s;
  for (double share : {0.25, 0.5, 0.75}) {
    samplePolyline(e.pl, e.len * share, s);
    r.at.push_back(rnd2(s.x));
    r.at.push_back(rnd2(s.z));
  }
  r.len = rnd2(e.len);
  r.cls = e.cls;
  r.name = e.name;
  if (host_.patches && host_.patches->firstEdge >= 0 && e.id >= host_.patches->firstEdge) {
    const patch::Ref made = host_.patches->madeNetRef("edge", e.id);
    if (!made.empty()) r.p = made.p;
  }
  return r;
}

patch::Ref Editor::junctionRef(const Node& n) const {
  patch::Ref r;
  r.k = "node";
  r.n = n.id;
  if (n.osm) r.osm = {n.osm};
  r.at = {rnd2(n.x), rnd2(n.z)};
  if (host_.patches && host_.patches->firstNode >= 0 && n.id >= host_.patches->firstNode) {
    const patch::Ref made = host_.patches->madeNetRef("node", n.id);
    if (!made.empty()) r.p = made.p;
  }
  return r;
}

bool Editor::deleteRoads() {
  if (!selected || selected->kind != "edge" || !host_.map || !host_.map->pieces) return false;
  const World& w = host_.map->world;
  Step step;
  step.label = "ed.step.delRoad";
  step.what = selected->label;
  for (const Thing& t : all()) {
    const Edge* e = t.ref.n >= 0 ? w.edges[t.ref.n] : nullptr;
    if (!e) continue;
    patch::Op o;
    o.op = "del";
    o.t = roadRef(*e);
    step.ops.push_back(std::move(o));
  }
  if (step.ops.empty()) return false;
  commit(std::move(step));
  selected = std::nullopt;
  others.clear();
  changed();
  return true;
}

bool Editor::reshapeRoad(std::vector<double> line) {
  if (!selected || selected->kind != "edge" || !host_.map || !host_.map->pieces || line.size() < 6 || line.size() % 3 != 0) return false;
  const Edge* e = selected->ref.n >= 0 ? host_.map->world.edges[selected->ref.n] : nullptr;
  if (!e) return false;
  for (double& v : line) v = rnd2(v);
  patch::Op o;
  o.op = "geom";
  o.t = roadRef(*e);
  o.p = std::move(line);
  o.was = Json(patch::netLineHash(e->pl.pts));
  Step step;
  step.label = "ed.step.reshape";
  step.what = selected->label;
  step.ops.push_back(std::move(o));
  const patch::Ref keep = selected->ref;
  others.clear();
  return apply(std::move(step), keep);
}

bool Editor::splitRoad(double x, double z) {
  if (!selected || selected->kind != "edge" || !host_.map || !host_.map->pieces) return false;
  const Edge* e = selected->ref.n >= 0 ? host_.map->world.edges[selected->ref.n] : nullptr;
  if (!e || e->a == e->b) return false;
  PolyProjection at;
  projectOnPolyline(e->pl, x, z, at);
  // (not at an end: there is a junction already)
  if (at.s < 1 || at.s > e->len - 1) return false;
  patch::Op o;
  o.op = "split";
  o.id = session.newThingId();
  o.t = roadRef(*e);
  o.v = Json::makeObject();
  o.v.set("s", Json(rnd2(at.s)));
  Step step;
  step.label = "ed.step.split";
  step.what = selected->label;
  step.ops.push_back(std::move(o));
  const patch::Ref keep = selected->ref;
  others.clear();
  return apply(std::move(step), keep);
}

bool Editor::joinAt(int node) {
  if (!host_.map || !host_.map->pieces) return false;
  const Node* n = host_.map->world.nodes[node];
  if (!n || n->stub || n->arms.size() != 2 || n->arms[0]->edge == n->arms[1]->edge) return false;
  const Edge* one = n->arms[0]->edge;
  const Edge* two = n->arms[1]->edge;
  // (two roads that lead to the same junction would be one that comes back to itself)
  const Node* far1 = one->a == n ? one->b : one->a;
  const Node* far2 = two->a == n ? two->b : two->a;
  if (far1 == far2) return false;
  patch::Op o;
  o.op = "join";
  o.t = junctionRef(*n);
  Step step;
  step.label = "ed.step.join";
  step.what = !one->name.empty() ? one->name : one->ref;
  step.ops.push_back(std::move(o));
  // (the road that stays: the one of the lower number – the applier's rule)
  const Edge* kept = one->id < two->id ? one : two;
  const patch::Ref keep = roadRef(*kept);
  others.clear();
  return apply(std::move(step), keep);
}

int Editor::weldCandidate(int node, double within) const {
  if (!host_.map) return -1;
  const World& w = host_.map->world;
  const Node* n = w.nodes[node];
  if (!n || n->stub) return -1;
  int best = -1;
  double bestD = within;
  w.nodesInBox(n->x - within, n->z - within, n->x + within, n->z + within, [&](const Node& o) {
    if (o.id == n->id || o.stub) return;
    // (in another piece of the map: the applier cannot make them one)
    if (patch::netChunkOf(o.x, o.z) != patch::netChunkOf(n->x, n->z)) return;
    const double d = std::hypot(o.x - n->x, o.z - n->z);
    if (d < bestD) {
      bestD = d;
      best = o.id;
    }
  });
  return best;
}

bool Editor::weldNodes(int from, int into) {
  if (!host_.map || !host_.map->pieces || from == into) return false;
  const World& w = host_.map->world;
  const Node* d = w.nodes[from];
  const Node* k = w.nodes[into];
  if (!d || !k || d->stub || k->stub) return false;
  if (patch::netChunkOf(d->x, d->z) != patch::netChunkOf(k->x, k->z)) return false;
  patch::Op o;
  o.op = "weld";
  o.t = junctionRef(*d);
  o.v = Json::makeObject();
  o.v.set("into", patch::refToJson(junctionRef(*k)));
  Step step;
  step.label = "ed.step.weld";
  step.ops.push_back(std::move(o));
  const std::optional<patch::Ref> keep = selected && selected->kind == "edge" ? std::optional<patch::Ref>(selected->ref) : std::nullopt;
  others.clear();
  return apply(std::move(step), keep ? *keep : patch::Ref());
}

// --- "Make one road of both directions": a dual road's carriageways become one road -------------------------------

int Editor::carriagewayPartner(int edge) const {
  if (!host_.map) return -1;
  const World& w = host_.map->world;
  const Edge* e = w.edges[edge];
  if (!e || !oneWayOf(*e) || e->len < 1) return -1;
  const int d = oneWayOf(*e);
  const double tx = (e->b->x - e->a->x) * d, tz = (e->b->z - e->a->z) * d;
  const double tl = std::hypot(tx, tz);
  if (tl < 1) return -1;
  int best = -1;
  double bestD = 40;
  w.edgesInBox(e->minX - 40, e->minZ - 40, e->maxX + 40, e->maxZ + 40, [&](Edge& o) {
    if (&o == e || !oneWayOf(o) || o.len < 1) return;
    const int od = oneWayOf(o);
    const double ox = (o.b->x - o.a->x) * od, oz = (o.b->z - o.a->z) * od;
    const double ol = std::hypot(ox, oz);
    // (driven the other way)
    if (ol < 1 || (ox * tx + oz * tz) / (ol * tl) > -0.6) return;
    // alongside it, on its left as it is driven (the median lies between): the places along the other one
    double sum = 0;
    int n = 0;
    PolySample p;
    PolyProjection at;
    for (double share : {0.1, 0.3, 0.5, 0.7, 0.9}) {
      samplePolyline(o.pl, o.len * share, p);
      projectOnPolyline(e->pl, p.x, p.z, at);
      if (at.s <= 0.5 || at.s >= e->len - 0.5) continue;
      sum += at.off * d;
      n++;
    }
    if (n < 2) return;
    const double mean = sum / n;
    if (mean < 1.5 || mean >= bestD) return;
    bestD = mean;
    best = o.id;
  });
  return best;
}

bool Editor::mergeCarriageways(std::string* why) {
  if (!selected || selected->kind != "edge" || !host_.map || !host_.map->pieces) return false;
  const World& w = host_.map->world;
  const Edge* e1 = selected->ref.n >= 0 ? w.edges[selected->ref.n] : nullptr;
  if (!e1) return false;
  const int pid = carriagewayPartner(e1->id);
  if (pid < 0) {
    if (why) *why = "partner";
    return false;
  }
  const Edge* e2 = w.edges[pid];
  const Node* A = e1->a;
  const Node* B = e1->b;
  const auto dist = [](const Node* p, const Node* q) { return std::hypot(p->x - q->x, p->z - q->z); };
  const Node* P = dist(e2->a, A) <= dist(e2->b, A) ? e2->a : e2->b;
  const Node* Q = P == e2->a ? e2->b : e2->a;
  // (the two have to end at the same cross roads – a stretch between the same two junctions on both sides)
  if (dist(P, A) > 45 || dist(Q, B) > 45 || P == B || Q == A || A->stub || B->stub || P->stub || Q->stub || patch::netChunkOf(A->x, A->z) != patch::netChunkOf(P->x, P->z) ||
      patch::netChunkOf(B->x, B->z) != patch::netChunkOf(Q->x, Q->z)) {
    if (why) *why = "ends";
    return false;
  }
  const double ax = (A->x + P->x) / 2, ay = (A->y + P->y) / 2, az = (A->z + P->z) / 2;
  const double bx = (B->x + Q->x) / 2, by = (B->y + Q->y) / 2, bz = (B->z + Q->z) / 2;
  // the middle line: each place of the one paired with the place as far along the other (from the same end)
  const int n = std::max(2, std::min(60, static_cast<int>(std::ceil(std::max(e1->len, e2->len) / 10)) + 1));
  std::vector<double> line;
  for (int i = 0; i < n; i++) {
    const double share = static_cast<double>(i) / (n - 1);
    PolySample p1, p2;
    samplePolyline(e1->pl, e1->len * share, p1);
    samplePolyline(e2->pl, e2->len * (P == e2->a ? share : 1 - share), p2);
    line.insert(line.end(), {rnd2((p1.x + p2.x) / 2), rnd2((p1.y + p2.y) / 2), rnd2((p1.z + p2.z) / 2)});
  }
  line[0] = rnd2(ax);
  line[1] = rnd2(ay);
  line[2] = rnd2(az);
  line[line.size() - 3] = rnd2(bx);
  line[line.size() - 2] = rnd2(by);
  line[line.size() - 1] = rnd2(bz);
  Step step;
  step.label = "ed.step.merge";
  step.what = selected->label;
  const auto op = [&](const char* name, patch::Ref t) -> patch::Op& {
    patch::Op o;
    o.op = name;
    o.t = std::move(t);
    step.ops.push_back(std::move(o));
    return step.ops.back();
  };
  // the other carriageway goes
  op("del", roadRef(*e2));
  // the junctions at the road's ends to the middle; the other's junctions made one with them (their side roads move over)
  const auto middle = [&](const Node* keep, const Node* other, double x, double y, double z) {
    if (keep != other) {
      patch::Op& o = op("set", junctionRef(*keep));
      o.v = Json::makeObject();
      o.v.set("x", Json(rnd2(x)));
      o.v.set("y", Json(rnd2(y)));
      o.v.set("z", Json(rnd2(z)));
      o.was = Json::makeObject();
      o.was.set("x", Json(rnd2(keep->x)));
      o.was.set("y", Json(rnd2(keep->y)));
      o.was.set("z", Json(rnd2(keep->z)));
    }
    // (a junction of nothing but the other carriageway goes with it)
    if (keep != other && other->arms.size() > 1) {
      patch::Ref into = junctionRef(*keep);
      into.at = {rnd2(x), rnd2(z)};
      patch::Op& o = op("weld", junctionRef(*other));
      o.v = Json::makeObject();
      o.v.set("into", patch::refToJson(into));
    }
  };
  middle(A, P, ax, ay, az);
  middle(B, Q, bx, by, bz);
  // the road in the middle
  {
    patch::Op& o = op("geom", roadRef(*e1));
    o.p = line;
  }
  // … with the lanes of both, as wide as both, the outer side of each; no median
  const int d1 = oneWayOf(*e1), d2 = oneWayOf(*e2);
  const int n1 = d1 > 0 ? e1->lanesF : e1->lanesB, n2 = d2 > 0 ? e2->lanesF : e2->lanesB;
  const double lim2 = d2 > 0 ? e2->maxF : e2->maxB;
  const double sw2 = d2 > 0 ? e2->swR : e2->swL;
  const Json side2 = sideJson(d2 > 0 ? e2->xr : e2->xl);
  Json v = Json::makeObject(), was = Json::makeObject();
  const auto put = [&](const char* key, Json now, Json then) {
    v.set(key, std::move(now));
    was.set(key, std::move(then));
  };
  put("lf", Json(d1 > 0 ? n1 : n2), Json(e1->lanesF));
  put("lb", Json(d1 > 0 ? n2 : n1), Json(e1->lanesB));
  put("w", Json(rnd2(e1->width + e2->width)), Json(e1->width));
  put("lw", Json(rnd2((e1->laneW * n1 + e2->laneW * n2) / std::max(1, n1 + n2))), Json(e1->laneW));
  put(d1 > 0 ? "mb" : "mf", Json(lim2), Json(d1 > 0 ? e1->maxB : e1->maxF));
  put(d1 > 0 ? "sl" : "sr", Json(sw2), Json(d1 > 0 ? e1->swL : e1->swR));
  put(d1 > 0 ? "xl" : "xr", side2, sideJson(d1 > 0 ? e1->xl : e1->xr));
  put("md", Json(0), Json(e1->median));
  put("f&1024", Json(0), Json((e1->flags & EF_DUAL) ? 1 : 0));
  {
    patch::Op& o = op("set", roadRef(*e1));
    o.v = std::move(v);
    o.was = std::move(was);
  }
  const patch::Ref keep = selected->ref;
  others.clear();
  return apply(std::move(step), keep);
}

// --- a new road ----------------------------------------------------------------------------------------------------

const std::vector<std::string>& Editor::roadKinds() {
  static const auto* kinds = new std::vector<std::string>{"street", "main", "oneway", "living", "service", "track", "footway", "path", "motorway", "ramp"};
  return *kinds;
}

namespace {

/** a new road's record by its kind (in a town: pavements, lit, 50 km/h) */
Json newRoadRecord(const std::string& kind, bool urban) {
  Json v = Json::makeObject();
  int c = RESIDENTIAL, lf = 1, lb = 1, z = 0, surf = SURF_ASPHALT, no = 0, f = urban ? (EF_URBAN | EF_LIT) : 0;
  double lw = 2.75, walk = urban ? 1.8 : 0, limit = urban ? 50 : 100;
  if (kind == "main") {
    c = TERTIARY;
    lw = 3.25;
    walk = urban ? 2 : 0;
    f |= EF_MARKED | EF_EDGE_LINES;
  } else if (kind == "oneway") {
    lb = 0;
    lw = 3.5;
  } else if (kind == "living") {
    c = LIVING_STREET;
    lw = 2.6;
    z = 7;
    limit = 7;
    walk = 0;
    surf = SURF_PAVING;
  } else if (kind == "service") {
    c = SERVICE;
    lw = 2;
    walk = 0;
    limit = 30;
    f |= EF_MINOR_SERVICE;
  } else if (kind == "track") {
    c = TRACK;
    lw = 1.5;
    walk = 0;
    limit = 30;
    surf = SURF_GRAVEL;
    f &= ~EF_LIT;
  } else if (kind == "footway" || kind == "path") {
    // a way for people on foot, nothing that drives may use it: a strip of a carriageway between two pavements level
    // with it – the people on foot walk the pavements of roads (sim/pedestrians.cpp), so they walk this one
    c = TRACK;
    lw = 0.25;
    const double half = kind == "footway" ? 1.2 : 0.9;  // (people walk a pavement from 0.9 m on: MIN_PAVEMENT)
    limit = 10;
    surf = kind == "footway" ? SURF_PAVING : SURF_DIRT;
    no = NO_ALL;
    if (kind == "path") f &= ~EF_LIT;
    Json side = Json::makeObject();
    side.set("k", Json(KERB_FLUSH));
    side.set("g", Json(0));
    side.set("el", Json(0));
    side.set("wm", Json(static_cast<int>(kind == "footway" ? GM_PAVING : GM_PATH)));
    v.set("xl", side);
    v.set("xr", side);
    walk = half;
  }
  v.set("c", Json(c));
  v.set("n", Json(std::string()));
  v.set("lf", Json(lf));
  v.set("lb", Json(lb));
  v.set("lw", Json(lw));
  v.set("w", Json(rnd2(lw * (lf + lb))));
  v.set("mf", Json(limit));
  v.set("mb", Json(limit));
  v.set("z", Json(z));
  v.set("s", Json(surf));
  v.set("sl", Json(walk));
  v.set("sr", Json(walk));
  v.set("f", Json(f));
  if (no) v.set("no", Json(no));
  return v;
}

/** where two pieces (a → b, c → d) cross: the share along each; false: they do not */
bool crossing(double ax, double az, double bx, double bz, double cx, double cz, double dx, double dz, double& t, double& u) {
  const double rx = bx - ax, rz = bz - az, sx = dx - cx, sz = dz - cz;
  const double den = rx * sz - rz * sx;
  if (std::abs(den) < 1e-9) return false;
  t = ((cx - ax) * sz - (cz - az) * sx) / den;
  u = ((cx - ax) * rz - (cz - az) * rx) / den;
  // (2.4, lane x: a piece that ends exactly on the road crossed meets it – the next one, which begins there, does not)
  return t >= 0 && t < 1 && u >= 0 && u <= 1;
}

}  // namespace

bool Editor::addRoad(const std::vector<double>& xz, const std::string& kind, std::string* why) {
  // (2.4, lane x – N1: a motorway passes over the roads it crosses; the others join them)
  return addRoadWith(xz, kind, kind == "motorway" ? "over" : "join", why);
}

bool Editor::addRoadWith(const std::vector<double>& xz, const std::string& kind, const std::string& mode, std::string* why) {
  if (!host_.map || !host_.map->pieces || xz.size() < 4 || xz.size() % 2 != 0) return false;
  World& w = host_.map->world;
  Step step;
  step.label = "ed.step.newRoad";
  std::vector<patch::Ref> made;
  if (kind == "motorway") {
    // (2.4, lane x – N1: two carriageways, one each way, each on its side of the line drawn – driven on the right)
    step.label = "ed.step.newMotorway";
    const double off = carriagewayOffset(motorwayLanes);
    const Json record = motorwayRecord(motorwayLanes);
    if (!roadLine(step, offsetLine(xz, -off), record, mode, why, &made) || !roadLine(step, reversedLine(offsetLine(xz, off)), record, mode, why, &made)) return false;
  } else {
    bool urban = false;
    if (kind != "ramp") {
      double best = 60;
      w.edgesInBox(xz[0] - 60, xz[1] - 60, xz[0] + 60, xz[1] + 60, [&](Edge& e) {
        PolyProjection p;
        projectOnPolyline(e.pl, xz[0], xz[1], p);
        const double d = std::sqrt(p.d2);
        if (d < best) {
          best = d;
          urban = (e.flags & EF_URBAN) != 0;
        }
      });
    }
    const Json record = kind == "ramp" ? slipRoadRecord() : newRoadRecord(kind, urban);
    if (!roadLine(step, xz, record, mode, why, &made)) return false;
  }
  others.clear();
  select(std::nullopt);
  commit(std::move(step));
  changed();
  // (2.4, lane x: the signs of its junctions, once the world has them – into the same step)
  signNewRoads(session.cursor - 1, std::move(made)).detach();
  return true;
}

bool Editor::roadLine(Step& step, std::vector<double> xz, const Json& record, const std::string& mode, std::string* why, std::vector<patch::Ref>* made, std::vector<SharedCut>* shared) {
  if (!host_.map || !host_.map->pieces || xz.size() < 4 || xz.size() % 2 != 0) return false;
  World& w = host_.map->world;
  // (2.4, lane x – N1: over or under the roads it crosses – a point every 5 m, for the ramps' heights)
  const bool join = mode != "over" && mode != "under";
  const bool over = mode == "over";
  if (!join) xz = denseLine(xz, 5);
  // (2.4, lane x: where the ground's height is not known – no tile there –, that of the junction nearest)
  const auto groundOr = [&](double x, double z) {
    const double y = groundAt(x, z, JS_NAN);
    if (y == y) return y;
    double best = 1e300, h = 0;
    w.nodesInBox(x - 400, z - 400, x + 400, z + 400, [&](const Node& n) {
      const double d = std::hypot(n.x - x, n.z - z);
      if (d < best) {
        best = d;
        h = n.y;
      }
    });
    return h;
  };
  // the places drawn, with the ground's height, and how far along each lies
  std::vector<double> pts, at;
  double run = 0;
  for (size_t i = 0; i + 1 < xz.size(); i += 2) {
    if (!pts.empty() && std::hypot(xz[i] - pts[pts.size() - 3], xz[i + 1] - pts[pts.size() - 1]) < 0.5) continue;
    if (!pts.empty()) run += std::hypot(xz[i] - pts[pts.size() - 3], xz[i + 1] - pts[pts.size() - 1]);
    pts.insert(pts.end(), {xz[i], groundOr(xz[i], xz[i + 1]), xz[i + 1]});
    at.push_back(run);
  }
  if (pts.size() < 6 || run < 3) {
    if (why) *why = "short";
    return false;
  }
  // a junction of the new road: one there is, a road cut there, or a new end
  struct Joint {
    double along = 0;
    double x = 0, y = 0, z = 0;
    int node = -1;
    /** a road cut here: its number and the station */
    int edge = -1;
    double s = 0;
    patch::Ref ref;
    /** (2.4, lane x) a joint between two stretches of the new road itself (a bridge begins): a junction of two roads */
    bool plain = false;
  };
  const auto nodeNear = [&](double x, double z, double within) -> int {
    int best = -1;
    double bestD = within;
    const auto near = [&](const Node& n) {
      if (n.stub) return;
      const double d = std::hypot(n.x - x, n.z - z);
      if (d < bestD) {
        bestD = d;
        best = n.id;
      }
    };
    w.nodesInBox(x - within, z - within, x + within, z + within, near);
    // (2.4, lane x: a dead end or a junction of two roads without an area is in no box of junctions – the roads' ends)
    w.edgesInBox(x - within, z - within, x + within, z + within, [&](const Edge& e) {
      if (e.a) near(*e.a);
      if (e.b) near(*e.b);
    });
    return best;
  };
  const auto joint = [&](double along, double x, double z, bool end) -> Joint {
    Joint j;
    j.along = along;
    j.x = x;
    j.z = z;
    j.y = groundOr(x, z);
    const int n = nodeNear(x, z, 8);
    if (n >= 0) {
      // (the road ends where the junction is)
      const Node& nd = *w.nodes[n];
      j.node = n;
      j.x = nd.x;
      j.y = nd.y;
      j.z = nd.z;
      return j;
    }
    if (!end) return j;
    // on a road's carriageway (not at its ends): it is cut there
    double bestD = 1e9;
    w.edgesInBox(x - 20, z - 20, x + 20, z + 20, [&](Edge& e) {
      if (e.flags & (EF_BRIDGE | EF_TUNNEL)) return;
      PolyProjection p;
      projectOnPolyline(e.pl, x, z, p);
      if (p.s < 3 || p.s > e.len - 3 || std::abs(p.off) > e.width / 2 + 1.5 || std::abs(p.off) >= bestD) return;
      bestD = std::abs(p.off);
      j.edge = e.id;
      j.s = p.s;
    });
    if (j.edge >= 0) {
      PolySample p;
      samplePolyline(w.edges[j.edge]->pl, j.s, p);
      j.x = p.x;
      j.y = p.y;
      j.z = p.z;
    }
    return j;
  };
  std::vector<Joint> joints;
  joints.push_back(joint(0, pts[0], pts[2], true));
  // every road it crosses on its way (not a bridge or a tunnel: they pass over or under) – joined there, or (2.4, lane
  // x) passed over or under
  std::vector<Crossed> crossed;
  for (size_t i = 0; i + 1 < at.size(); i++) {
    const double ax = pts[i * 3], az = pts[i * 3 + 2], bx = pts[i * 3 + 3], bz = pts[i * 3 + 5];
    std::set<int64_t> seen;
    w.segmentsInBox(std::min(ax, bx) - 1, std::min(az, bz) - 1, std::max(ax, bx) + 1, std::max(az, bz) + 1, [&](Edge& e, int k) {
      if (!seen.insert(static_cast<int64_t>(e.id) * 4096 + k).second || (e.flags & (EF_BRIDGE | EF_TUNNEL))) return;
      const std::vector<double>& q = e.pl.pts;
      if (static_cast<size_t>(k) * 3 + 5 >= q.size()) return;
      double t = 0, u = 0;
      if (!crossing(ax, az, bx, bz, q[k * 3], q[k * 3 + 2], q[k * 3 + 3], q[k * 3 + 5], t, u)) return;
      const double along = at[i] + t * (at[i + 1] - at[i]);
      // (at the ends of the new road the ends' own joints decide)
      if (along < 4 || along > run - 4) return;
      const double sx = q[k * 3] + u * (q[k * 3 + 3] - q[k * 3]), sz = q[k * 3 + 2] + u * (q[k * 3 + 5] - q[k * 3 + 2]);
      const double s = e.pl.cum[static_cast<size_t>(k)] + u * (e.pl.cum[static_cast<size_t>(k) + 1] - e.pl.cum[static_cast<size_t>(k)]);
      PolySample p;
      samplePolyline(e.pl, s, p);
      if (!join) {
        // (how much of the new road the crossed one covers: its width with its pavements, at the angle they meet)
        const double dx = bx - ax, dz = bz - az, dl = std::hypot(dx, dz);
        const double sine = dl > 1e-9 ? std::abs((dx * p.tz - dz * p.tx) / dl) : 1;
        crossed.push_back({along, p.y, (e.width / 2 + std::max(e.swL, e.swR)) / std::max(0.3, sine), e.tier});
        return;
      }
      Joint j;
      j.along = along;
      j.x = sx;
      j.z = sz;
      j.y = p.y;
      // (near an end of the road crossed: its junction)
      const Node* end = s < 4 && !e.a->stub ? e.a : s > e.len - 4 && !e.b->stub ? e.b : nullptr;
      if (end) {
        j.node = end->id;
        j.x = end->x;
        j.y = end->y;
        j.z = end->z;
      } else {
        j.edge = e.id;
        j.s = s;
      }
      joints.push_back(j);
    });
  }
  joints.push_back(joint(run, pts[pts.size() - 3], pts[pts.size() - 1], true));
  std::sort(joints.begin() + 1, joints.end() - 1, [](const Joint& p, const Joint& q) { return p.along < q.along; });
  std::sort(crossed.begin(), crossed.end(), [](const Crossed& p, const Crossed& q) { return p.along < q.along; });
  // (two joints at one junction: one)
  for (size_t i = joints.size(); i-- > 1;)
    if ((joints[i].node >= 0 && joints[i].node == joints[i - 1].node) || std::abs(joints[i].along - joints[i - 1].along) < 2) {
      if (i == joints.size() - 1) joints.erase(joints.begin() + static_cast<long>(i - 1));
      else joints.erase(joints.begin() + static_cast<long>(i));
    }
  if (joints.size() < 2 || (joints.size() == 2 && joints[0].node >= 0 && joints[0].node == joints[1].node)) {
    if (why) *why = "short";
    return false;
  }
  // --- 2.4, lane x (N1): the heights the map's build gives a road (worldgen/elevation – tools/mapgen/elevation.ts):
  // the terrain, smoothed along the road; the junctions and roads it meets keep theirs ---
  std::vector<double> heights(at.size());
  {
    const int cls = static_cast<int>(record.at("c").asNum());
    const int flags = static_cast<int>(record.at("f").asNum());
    double fallback = 0;
    for (const Joint& j : joints) fallback += j.y / static_cast<double>(joints.size());
    const auto terrain = [&](double x, double z) {
      const double g = host_.tiles ? host_.tiles->heightAt(x, z) : JS_NAN;
      return g == g ? g : JS_NAN;
    };
    gen::ElevGraph g;
    for (const Joint& j : joints) g.nodes.push_back({j.x, j.z, j.y, 0, 0});
    size_t k = 0;
    for (size_t i = 0; i + 1 < joints.size(); i++) {
      gen::ElevEdge e;
      e.a = static_cast<int>(i);
      e.b = static_cast<int>(i + 1);
      e.c = cls;
      e.f = flags & ~(EF_BRIDGE | EF_TUNNEL);
      e.p = {joints[i].x, joints[i].y, joints[i].z};
      while (k < at.size() && at[k] <= joints[i].along + 0.5) k++;
      for (; k < at.size() && at[k] < joints[i + 1].along - 0.5; k++) e.p.insert(e.p.end(), {pts[k * 3], pts[k * 3 + 1], pts[k * 3 + 2]});
      e.p.insert(e.p.end(), {joints[i + 1].x, joints[i + 1].y, joints[i + 1].z});
      g.edges.push_back(std::move(e));
    }
    gen::ElevationPins pins;
    pins.node = [&](int i) -> std::optional<double> {
      const Joint& j = joints[static_cast<size_t>(i)];
      if (j.node >= 0 || j.edge >= 0) return j.y;
      return std::nullopt;
    };
    gen::solveElevation(
        g,
        [&](double x, double z, double r) {
          double sum = 0;
          int n = 0;
          for (const auto& d : {std::array<double, 2>{0, 0}, {r, 0}, {-r, 0}, {0, r}, {0, -r}}) {
            const double h = terrain(x + d[0], z + d[1]);
            if (h == h) {
              sum += h;
              n++;
            }
          }
          return n > 0 ? sum / n : fallback;
        },
        &pins);
    // (back onto the places drawn: each point's height from the piece it lies on)
    for (size_t i = 0; i < joints.size(); i++) joints[i].y = g.nodes[i].y;
    std::vector<double> sAt, sH;
    for (size_t i = 0; i < g.edges.size(); i++) {
      const std::vector<double>& p = g.edges[i].p;
      double along = joints[i].along;
      for (size_t q = 0; q + 2 < p.size(); q += 3) {
        if (q > 0) along += std::hypot(p[q] - p[q - 3], p[q + 2] - p[q - 1]);
        sAt.push_back(along);
        sH.push_back(p[q + 1]);
      }
    }
    for (size_t i = 0; i < at.size(); i++) heights[i] = heightAlong(sAt, sH, at[i]);
    // over or under the roads crossed: the deck clears them, ramps either side; the stretches that stand clear of the
    // ground (lie under it) become bridges (tunnels) – each a road of its own, the joints between them junctions of two
    if (!join && !crossed.empty()) {
      std::vector<double> ground(at.size());
      for (size_t i = 0; i < at.size(); i++) ground[i] = terrain(pts[i * 3], pts[i * 3 + 2]);
      heights = gradeSeparated(at, heights, crossed, over, rampGrade(cls));
      // (the ends stay where their junctions are)
      heights.front() = joints.front().y;
      heights.back() = joints.back().y;
      for (const Stretch& st : structureStretches(at, heights, ground, crossed, over))
        for (const double s : {st.from, st.to}) {
          Joint j;
          j.along = s;
          j.plain = true;
          PolySample ps;
          const Polyline3 pl = makePolyline(pts);
          samplePolyline(pl, s, ps);
          j.x = rnd2(ps.x);
          j.z = rnd2(ps.z);
          j.y = heightAlong(at, heights, s);
          joints.insert(joints.end() - 1, j);
        }
      std::sort(joints.begin() + 1, joints.end() - 1, [](const Joint& p, const Joint& q) { return p.along < q.along; });
    }
  }
  // (what each stretch between two joints is: on the ground, a bridge, a tunnel)
  const auto stretchKind = [&](double mid) {
    if (join || crossed.empty()) return 0;
    for (size_t i = 0; i + 1 < joints.size(); i++)
      if (joints[i].plain && joints[i + 1].plain && mid > joints[i].along && mid < joints[i + 1].along) {
        // (plain joints come in pairs: from, to of a structure)
        size_t before = 0;
        for (size_t q = 0; q <= i; q++) before += joints[q].plain ? 1 : 0;
        if (before % 2 == 1) return over ? static_cast<int>(EF_BRIDGE) : static_cast<int>(EF_TUNNEL);
      }
    return 0;
  };
  // --- lane x: end ---
  // the cuts of the roads it meets – of each road by its stations from the start, the later ones of the part after the cut before
  std::map<int, std::vector<size_t>> cuts;
  for (size_t i = 0; i < joints.size(); i++)
    if (joints[i].edge >= 0 && joints[i].node < 0) cuts[joints[i].edge].push_back(i);
  // (2.5.0, lane z: the cuts of several lines of one step – an interchange's slip roads cut the same road – are made
  //  together by `emitCuts`: here only their names)
  if (shared) {
    for (auto& [edge, list] : cuts)
      for (size_t i : list) {
        SharedCut c;
        c.edge = edge;
        c.s = joints[i].s;
        c.id = session.newThingId();
        joints[i].ref.k = "node";
        joints[i].ref.p = session.id + ":" + c.id;
        joints[i].ref.at = {rnd2(joints[i].x), rnd2(joints[i].z)};
        shared->push_back(std::move(c));
      }
    cuts.clear();
  }
  for (auto& [edge, list] : cuts) {
    std::sort(list.begin(), list.end(), [&](size_t p, size_t q) { return joints[p].s < joints[q].s; });
    patch::Ref target = roadRef(*w.edges[edge]);
    double from = 0;
    for (size_t i : list) {
      patch::Op o;
      o.op = "split";
      o.id = session.newThingId();
      o.t = target;
      o.v = Json::makeObject();
      o.v.set("s", Json(rnd2(joints[i].s - from)));
      from = joints[i].s;
      // (the junction made there, and the part after it – what the next cut of this road cuts)
      joints[i].ref.k = "node";
      joints[i].ref.p = session.id + ":" + o.id;
      joints[i].ref.at = {rnd2(joints[i].x), rnd2(joints[i].z)};
      target = patch::Ref();
      target.k = "edge";
      target.p = session.id + ":" + o.id;
      target.at = joints[i].ref.at;
      step.ops.push_back(std::move(o));
    }
  }
  for (Joint& j : joints)
    if (j.node >= 0) j.ref = junctionRef(*w.nodes[j.node]);
  // the pieces between the junctions
  patch::Ref madeEnd;
  for (size_t i = 0; i + 1 < joints.size(); i++) {
    const Joint& p = joints[i];
    const Joint& q = joints[i + 1];
    Json line = Json::makeArray();
    const auto putPlace = [&](double x, double y, double z) {
      line.push(Json(rnd2(x)));
      line.push(Json(rnd2(y)));
      line.push(Json(rnd2(z)));
    };
    putPlace(p.x, p.y, p.z);
    for (size_t k = 0; k < at.size(); k++)
      if (at[k] > p.along + 0.5 && at[k] < q.along - 0.5) putPlace(pts[k * 3], heights[k], pts[k * 3 + 2]);
    putPlace(q.x, q.y, q.z);
    patch::Op o;
    o.op = "add";
    o.k = "edge";
    o.id = session.newThingId();
    o.v = record;
    // (2.4, lane x: a bridge, a tunnel – the map's layer of such a road)
    const int kind = stretchKind((p.along + q.along) / 2);
    if (kind != 0) {
      o.v.set("f", Json(static_cast<int>(record.at("f").asNum()) | kind));
      o.v.set("ly", Json(kind == EF_BRIDGE ? 1 : -1));
    }
    o.v.set("p", std::move(line));
    // (a joint between two of its own stretches: the junction the piece before made at its end)
    const patch::Ref a = p.plain ? madeEnd : p.ref;
    o.v.set("a", a.empty() ? Json() : patch::refToJson(a));
    o.v.set("b", q.plain || q.ref.empty() ? Json() : patch::refToJson(q.ref));
    madeEnd = patch::Ref();
    if (q.plain) {
      madeEnd.k = "node";
      madeEnd.p = session.id + ":" + o.id + ".b";
      madeEnd.at = {rnd2(q.x), rnd2(q.z)};
    }
    if (made) {
      patch::Ref r;
      r.k = "edge";
      r.p = session.id + ":" + o.id;
      made->push_back(std::move(r));
    }
    step.ops.push_back(std::move(o));
  }
  return true;
}

// (2.5.0, lane z) the cuts several lines of a step collected – each road's by its stations, the later ones of the part
// after the cut before, as roadLine makes its own
void Editor::emitCuts(Step& step, size_t at, std::vector<SharedCut> cuts) {
  if (!host_.map) return;
  World& w = host_.map->world;
  std::sort(cuts.begin(), cuts.end(), [](const SharedCut& p, const SharedCut& q) { return p.edge != q.edge ? p.edge < q.edge : p.s < q.s; });
  std::vector<patch::Op> ops;
  for (size_t i = 0; i < cuts.size();) {
    const int edge = cuts[i].edge;
    if (!w.edges[edge]) {
      i++;
      continue;
    }
    patch::Ref target = roadRef(*w.edges[edge]);
    double from = 0;
    for (; i < cuts.size() && cuts[i].edge == edge; i++) {
      patch::Op o;
      o.op = "split";
      o.id = cuts[i].id;
      o.t = target;
      o.v = Json::makeObject();
      o.v.set("s", Json(rnd2(cuts[i].s - from)));
      from = cuts[i].s;
      PolySample p;
      samplePolyline(w.edges[edge]->pl, cuts[i].s, p);
      target = patch::Ref();
      target.k = "edge";
      target.p = session.id + ":" + o.id;
      target.at = {rnd2(p.x), rnd2(p.z)};
      ops.push_back(std::move(o));
    }
  }
  step.ops.insert(step.ops.begin() + static_cast<long>(std::min(at, step.ops.size())), std::make_move_iterator(ops.begin()), std::make_move_iterator(ops.end()));
}

// --- how a change of the structure reaches the world ---------------------------------------------------------

Task<void> Editor::regenWide(std::vector<int> ids, bool shows) {
  std::shared_ptr<bool> alive = alive_;
  netBusy++;
  World& world = host_.map->world;
  patch::PatchSet& set = *host_.patches;
  const std::vector<patch::Ref> refs = std::move(netWideRefs_);
  const std::vector<std::array<double, 2>> places = std::move(netPlaces_);
  netWideRefs_.clear();
  netPlaces_.clear();
  netWide_ = false;
  std::set<int> edges(ids.begin(), ids.end()), nodes;
  for (const patch::Ref& r : refs) {
    // (the editor names roads by their numbers in this build; those a patch made by the patch's name)
    const int n = !r.p.empty() ? set.madeNet(r.k, r.p) : r.n;
    if (n < 0) continue;
    (r.k == "node" ? nodes : edges).insert(n);
  }
  // what patches made and make no more (the new roads of a step undone) – they go
  if (set.firstEdge >= 0)
    for (int64_t i = set.firstEdge; i < static_cast<int64_t>(world.edges.size()); i++)
      if (world.edges[i] && set.madeNetRef("edge", static_cast<int>(i)).empty()) edges.insert(static_cast<int>(i));
  if (set.firstNode >= 0)
    for (int64_t i = set.firstNode; i < static_cast<int64_t>(world.nodes.size()); i++)
      if (world.nodes[i] && set.madeNetRef("node", static_cast<int>(i)).empty()) nodes.insert(static_cast<int>(i));
  // the junctions at the roads' ends, and the roads that meet there – as the world has them now
  for (int id : edges)
    if (const Edge* e = world.edges[id]) {
      nodes.insert(e->a->id);
      nodes.insert(e->b->id);
    }
  std::set<int> wide = edges;
  for (int n : nodes)
    if (const Node* nd = world.nodes[n])
      for (const Arm* a : nd->arms) wide.insert(a->edge->id);
  // the chunks they are in: of each junction, and of the places the operations name
  std::vector<std::string> keys;
  const auto addKey = [&](double x, double z) {
    const std::string k = patch::netChunkOf(x, z);
    if (std::find(keys.begin(), keys.end(), k) == keys.end()) keys.push_back(k);
  };
  for (int n : nodes)
    if (const Node* nd = world.nodes[n]) addKey(nd->x, nd->z);
  for (int id : wide)
    if (const Edge* e = world.edges[id]) {
      addKey(e->a->x, e->a->z);
      addKey(e->b->x, e->b->z);
    }
  for (const auto& p : places) addKey(p[0], p[1]);
  // … as every patch leaves them: exactly what the loader would add
  std::vector<WorldChunkJson> patched;
  for (const std::string& key : keys) {
    std::shared_ptr<const WorldChunkJson> base = co_await chunk(key);
    if (!*alive) co_return;
    if (!base) continue;
    patched.push_back(*base);
    set.applyNet(patched.back(), key);
  }
  std::unordered_map<int, const EdgeJson*> pe;
  std::unordered_map<int, const NodeJson*> pn;
  for (const WorldChunkJson& c : patched) {
    for (const auto& [id, e] : c.edges) pe.emplace(id, &e);
    for (const auto& [id, n] : c.nodes) pn.emplace(id, &n);
  }
  // … and as they are going to be: the junctions of the roads now, and the roads at those
  for (int id : std::set<int>(wide)) {
    const auto it = pe.find(id);
    if (it == pe.end() || !edges.count(id)) continue;
    nodes.insert(it->second->a);
    nodes.insert(it->second->b);
  }
  for (int n : nodes) {
    const auto it = pn.find(n);
    if (it != pn.end())
      for (const ArmJson& a : it->second->arms) wide.insert(a.e);
  }
  // (every junction a road put in ends at now: its record names the road as it is – a road given back by an undone
  //  join ends at a junction whose record the world has without it)
  for (int id : wide) {
    const auto it = pe.find(id);
    if (it == pe.end()) continue;
    nodes.insert(it->second->a);
    nodes.insert(it->second->b);
  }
  WorldChunkJson put;
  std::vector<int> drop, now;
  for (int id : wide) {
    const auto it = pe.find(id);
    if (it != pe.end()) {
      put.edges.emplace_back(id, *it->second);
      if (!world.edges[id]) now.push_back(id);
    } else if (world.edges[id]) {
      drop.push_back(id);
    }
  }
  for (int n : nodes) {
    const auto it = pn.find(n);
    const Node* have = world.nodes[n];
    // (a junction at the rim of what is loaded stays the end of its roads)
    if (it != pn.end() && !(have && have->stub)) put.nodes.emplace_back(n, *it->second);
  }
  if (!put.edges.empty() || !drop.empty() || !put.nodes.empty()) {
    std::vector<int> before;
    for (int id : wide)
      if (world.edges[id]) before.push_back(id);
    if (shows && host_.tiles) {
      if (!roads_) makeRoads();
      roads_->before(before);
    }
    if (roads_) roads_->editing = true;
    host_.map->edit(put, drop);
    if (roads_) roads_->editing = false;
    if (shows && roads_) {
      // (the new roads: where they lie now – the junctions at their ends were marked before)
      std::vector<int> fresh;
      for (int id : now)
        if (world.edges[id]) fresh.push_back(id);
      roads_->before(fresh);
      // (where the roads that changed lie now: what the tiles have there is under them – a median, a path)
      std::vector<int> changedNow;
      for (const auto& entry : put.edges)
        if (edges.count(entry.first)) changedNow.push_back(entry.first);
      for (int id : drop) changedNow.push_back(id);
      roads_->cover(changedNow);
      roads_->after();
      maskBakedTiles();
    }
    if (host_.netChanged) host_.netChanged();
  }
  netBusy--;
  // (2.3, lane A: what the step made, now that the world has it)
  if (!selected && !pendingSelect_.empty()) {
    patch::Ref r = pendingSelect_;
    if (r.n < 0 && !r.p.empty() && host_.patches) r.n = host_.patches->madeNet(r.k, r.p);
    reselect(r);
    pendingSelect_ = patch::Ref();
  }
  if (selected && selected->kind == "edge") {
    reselect(patch::Ref(selected->ref));
    reselectOthers();
    if (!selected && !others.empty()) {
      selected = others.back();
      others.pop_back();
    }
  }
  changed();
}

}  // namespace fs::ed
