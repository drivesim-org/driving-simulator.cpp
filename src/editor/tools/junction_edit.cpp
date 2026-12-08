// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The junction view and the strip along a road (docs/EDITOR.md 5.5 (c), (d), slice R3; lane C): the changes of
 * Editor that they make – each one step of ordinary `set` operations on a junction's and its roads' records (and
 * the signs that follow a role), made anew in the world as any change of a road is (Editor::regen: a junction's
 * change queues the roads of its arms; their chunks are read with every patch applied and put into the world).
 */
#include <algorithm>
#include <cmath>

#include "editor/editor.h"
#include "editor/tools/junction.h"
#include "patch/netops.h"
#include "world/cutsanew.h"
#include "world/narrowing.h"
#include "world/roadfeatures.h"

namespace fs::ed {

namespace {

double cm2(double v) { return std::round(v * 100) / 100; }

Json obj1(const std::string& key, Json value) {
  Json o = Json::makeObject();
  o.set(key, std::move(value));
  return o;
}

/** the arms of a junction's record as the list a change writes */
std::vector<ArmJson> armsOf(const Node& n) {
  std::vector<ArmJson> out;
  for (const Arm* a : n.arms) out.push_back(armRecord(*a));
  return out;
}

Json armsJson(const std::vector<ArmJson>& arms) {
  Json out = Json::makeArray();
  for (const ArmJson& a : arms) {
    Json j = Json::makeObject();
    j.set("e", Json(a.e));
    j.set("r", Json(a.r));
    j.set("g", Json(a.g));
    j.set("sl", Json(cm2(a.sl)));
    // (2.4, N5: the arrow signals per turn stay with the arm's light)
    if (a.g >= 0 && a.tg) {
      Json tg = Json::makeArray();
      for (int g : *a.tg) tg.push(Json(g));
      j.set("tg", std::move(tg));
    }
    out.push(std::move(j));
  }
  return out;
}

Json numbers(const std::vector<double>& v) {
  Json out = Json::makeArray();
  for (double x : v) out.push(Json(cm2(x)));
  return out;
}

Json intList(const std::vector<int>& v) {
  Json out = Json::makeArray();
  for (int x : v) out.push(Json(x));
  return out;
}

/** the road's forbidden turns as the world has them (the order of its junctions' arms) */
std::vector<int> bansOf(const World& w, const Edge& e) {
  std::vector<int> out;
  for (const Node* n : {e.a, e.b}) {
    if (!n || n->stub || (n == e.b && e.a == e.b)) continue;
    for (const Arm* to : n->arms)
      if (to->edge && w.isBanned(e.id, n->id, to->edge->id)) out.insert(out.end(), {n->id, to->edge->id});
  }
  return out;
}

/** the room along a road for something on it: not in its junctions' areas */
double clampStation(const Edge& e, double s, double half) {
  const double lo = e.cutA + half + 0.5, hi = e.len - e.cutB - half - 0.5;
  if (lo > hi) return cm2(e.len / 2);
  return cm2(std::max(lo, std::min(hi, s)));
}

/** a crossing as its list keeps it */
Json crossingJson(double s, int kind, double w) {
  Json c = Json::makeObject();
  c.set("s", Json(cm2(s)));
  c.set("k", Json(kind));
  c.set("w", Json(w));
  c.set("isl", Json(false));
  return c;
}

void sortCrossings(Json& list) {
  std::stable_sort(list.array.begin(), list.array.end(), [](const Json& a, const Json& b) { return a.at("s").asNum() < b.at("s").asNum(); });
}

/** entries of `stride` numbers sorted by their first */
void sortEntries(std::vector<double>& v, size_t stride) {
  std::vector<std::vector<double>> rows;
  for (size_t i = 0; i + stride <= v.size(); i += stride) rows.emplace_back(v.begin() + static_cast<long>(i), v.begin() + static_cast<long>(i + stride));
  std::stable_sort(rows.begin(), rows.end(), [](const std::vector<double>& a, const std::vector<double>& b) { return a[0] < b[0]; });
  v.clear();
  for (const auto& r : rows) v.insert(v.end(), r.begin(), r.end());
}

std::vector<double> numbersOf(const Json& j) {
  std::vector<double> out;
  if (j.isArray())
    for (const Json& v : j.array) out.push_back(v.asNum());
  return out;
}

int calmKindOf(const std::string& kind) {
  if (kind == "table") return CALM_TABLE;
  if (kind == "bump") return CALM_BUMP;
  if (kind == "cushion") return CALM_CUSHION;
  return CALM_HUMP;
}

}  // namespace

bool Editor::selectJunction(int node) {
  if (!host_.map || node < 0) return false;
  const Node* n = host_.map->world.nodes[node];
  if (!n || n->stub) return false;
  others.clear();
  select(junctionThing(*n, host_.patches.get()));
  return true;
}

bool Editor::setRoadMembers(const Edge& e, Json v, Json was, const std::string& label) {
  if (!host_.map || !host_.map->pieces || !v.isObject() || v.object.size() == 0) return false;
  patch::Op o;
  o.op = "set";
  o.t = roadRef(e);
  o.v = std::move(v);
  o.was = std::move(was);
  Step s;
  s.label = label;
  s.what = !e.name.empty() ? e.name : e.ref;
  s.ops = {std::move(o)};
  return apply(std::move(s));
}

// --- the junction ----------------------------------------------------------------------------------------------------

namespace {

/** the junction selected (whole, loaded) */
const Node* junctionOf(const std::optional<Thing>& selected, const MapLoader* map) {
  if (!selected || selected->kind != "node" || !map || !map->pieces || selected->ref.n < 0) return nullptr;
  const Node* n = map->world.nodes[selected->ref.n];
  return n && !n->stub ? n : nullptr;
}

}  // namespace

bool Editor::setArmRole(int arm, int role) {
  const Node* n = junctionOf(selected, host_.map.get());
  if (!n || arm < 0 || static_cast<size_t>(arm) >= n->arms.size()) return false;
  if (role != ROLE_PRIORITY && role != ROLE_YIELD && role != ROLE_STOP && role != ROLE_RBL) return false;
  if (!n->arms[static_cast<size_t>(arm)]->isApproach || n->arms[static_cast<size_t>(arm)]->role == role) return false;
  const std::vector<ArmJson> was = armsOf(*n);
  std::vector<ArmJson> now = was;
  now[static_cast<size_t>(arm)].r = role;
  // (the other arms keep what they have: the player sets each – the control says whether any sign rules here)
  const int ctrlWas = n->dark ? static_cast<int>(CTRL_SIGNALS) : n->ctrl;
  const int ctrl = controlFor(ctrlWas, now, *n);
  patch::Op o;
  o.op = "set";
  o.t = selected->ref;
  o.v = obj1("arms", armsJson(now));
  o.was = obj1("arms", armsJson(was));
  if (ctrl != ctrlWas) {
    o.v.set("t", Json(ctrl));
    o.was.set("t", Json(ctrlWas));
  }
  Step s;
  s.label = "ed.step.role";
  s.what = selected->label;
  s.ops = {std::move(o)};
  // the signs follow (where the tiles of the place are loaded)
  for (patch::Op& sign : junctionSignOps(*this, *n, now)) {
    if (sign.op == "add") sign.id = session.newThingId();
    s.ops.push_back(std::move(sign));
  }
  return apply(std::move(s));
}

bool Editor::setTurnAllowed(int from, int to, bool allowed) {
  const Node* n = junctionOf(selected, host_.map.get());
  if (!n || from < 0 || to < 0 || static_cast<size_t>(from) >= n->arms.size() || static_cast<size_t>(to) >= n->arms.size()) return false;
  const World& w = host_.map->world;
  const Edge& e = *n->arms[static_cast<size_t>(from)]->edge;
  const int target = n->arms[static_cast<size_t>(to)]->edge->id;
  if (w.isBanned(e.id, n->id, target) == !allowed) return false;
  const std::vector<int> bn = bansOf(w, e);
  const std::vector<int> now = bansWith(bn, n->id, target, !allowed);
  const patch::Ref keep = selected->ref;
  // (no `was`: the world keeps the forbidden turns in another order than the record)
  Step s;
  patch::Op o;
  o.op = "set";
  o.t = roadRef(e);
  o.v = obj1("bn", intList(now));
  s.label = "ed.step.junction";
  s.what = selected->label;
  s.ops = {std::move(o)};
  return apply(std::move(s), keep);
}

bool Editor::setCornerRadius(int corner, double radius) {
  const Node* cn = junctionOf(selected, host_.map.get());
  if (!cn || corner < 0 || static_cast<size_t>(corner) >= cn->arms.size() || cn->arms.size() < 3) return false;
  Node& n = *host_.map->world.nodes[cn->id];
  radius = cm2(std::max(0.0, std::min(30.0, radius)));
  std::vector<double> want = n.fr;
  want.resize(n.arms.size(), 0);
  if (std::abs(want[static_cast<size_t>(corner)] - radius) < 0.005) return false;
  want[static_cast<size_t>(corner)] = radius;
  const CutsAnew anew = cutsWithRadii(n, want);
  bool changed = false;
  for (size_t i = 0; i < anew.fr.size() && i < n.fr.size(); i++) changed = changed || std::abs(anew.fr[i] - n.fr[i]) >= 0.005;
  if (!changed) return false;
  Step s;
  s.label = "ed.step.junction";
  s.what = selected->label;
  patch::Op o;
  o.op = "set";
  o.t = selected->ref;
  o.v = obj1("fr", numbers(anew.fr));
  o.was = obj1("fr", numbers(n.fr));
  s.ops.push_back(std::move(o));
  // where its roads end follows the corners
  for (size_t i = 0; i < n.arms.size() && i < anew.cut.size(); i++) {
    const Arm& a = *n.arms[i];
    const double was = a.out ? a.edge->cutA : a.edge->cutB;
    if (std::abs(anew.cut[i] - was) < 0.005) continue;
    patch::Op c;
    c.op = "set";
    c.t = roadRef(*a.edge);
    c.v = obj1(a.out ? "ca" : "cb", Json(anew.cut[i]));
    c.was = obj1(a.out ? "ca" : "cb", Json(cm2(was)));
    s.ops.push_back(std::move(c));
  }
  return apply(std::move(s));
}

bool Editor::setStopLine(int arm, double metres) {
  const Node* n = junctionOf(selected, host_.map.get());
  if (!n || arm < 0 || static_cast<size_t>(arm) >= n->arms.size()) return false;
  const Arm& a = *n->arms[static_cast<size_t>(arm)];
  // (at the rim or inside it: no line of its own – it lies at the rim)
  metres = cm2(std::max(0.0, std::min(a.edge->len * 0.45, metres)));
  if (metres <= a.cut + 0.05) metres = 0;
  if (std::abs(metres - a.stopRec) < 0.005) return false;
  const std::vector<ArmJson> was = armsOf(*n);
  std::vector<ArmJson> now = was;
  now[static_cast<size_t>(arm)].sl = metres;
  patch::Op o;
  o.op = "set";
  o.t = selected->ref;
  o.v = obj1("arms", armsJson(now));
  o.was = obj1("arms", armsJson(was));
  Step s;
  s.label = "ed.step.junction";
  s.what = selected->label;
  s.ops = {std::move(o)};
  return apply(std::move(s));
}

bool Editor::moveJunction(double x, double z) {
  const Node* n = junctionOf(selected, host_.map.get());
  if (!n) return false;
  x = cm2(x);
  z = cm2(z);
  if (std::hypot(x - n->x, z - n->z) < 0.05) return false;
  // (into another piece of the network it may not go: patch/netops.h)
  if (patch::netChunkOf(x, z) != patch::netChunkOf(n->x, n->z)) return false;
  patch::Op o;
  o.op = "set";
  o.t = selected->ref;
  o.v = Json::makeObject();
  o.v.set("x", Json(x));
  o.v.set("z", Json(z));
  o.was = Json::makeObject();
  o.was.set("x", Json(cm2(n->x)));
  o.was.set("z", Json(cm2(n->z)));
  Step s;
  s.label = "ed.step.move";
  s.what = selected->label;
  s.ops = {std::move(o)};
  // (found again where it is now)
  patch::Ref after = selected->ref;
  after.at = {x, z};
  return apply(std::move(s), after);
}

bool Editor::setArmCrossing(int arm, int kind) {
  const Node* n = junctionOf(selected, host_.map.get());
  if (!n || arm < 0 || static_cast<size_t>(arm) >= n->arms.size()) return false;
  if (kind != -1 && kind != XING_ZEBRA && kind != XING_UNMARKED) return false;
  const Arm& a = *n->arms[static_cast<size_t>(arm)];
  const Edge& e = *a.edge;
  const int at = armCrossing(a);
  const Json was = crossingsJson(e);
  Json now = was;
  if (at >= 0) {
    if (e.xings[static_cast<size_t>(at)].k == XING_SIGNAL) return false;
    if (kind < 0) now.array.erase(now.array.begin() + at);
    else if (e.xings[static_cast<size_t>(at)].k == kind) return false;
    else now.array[static_cast<size_t>(at)].set("k", Json(kind));
  } else {
    if (kind < 0) return false;
    // just beyond the junction's rim: 4 m wide, its middle 3 m out
    const double w = 4;
    const double fromNode = a.cut + 0.5 + w / 2;
    if (fromNode + w / 2 > e.len - (a.out ? e.cutB : e.cutA)) return false;
    now.push(crossingJson(a.out ? fromNode : e.len - fromNode, kind, w));
    sortCrossings(now);
  }
  const patch::Ref keep = selected->ref;
  patch::Op o;
  o.op = "set";
  o.t = roadRef(e);
  o.v = obj1("x", now);
  o.was = obj1("x", was);
  Step s;
  s.label = "ed.step.junction";
  s.what = selected->label;
  s.ops = {std::move(o)};
  return apply(std::move(s), keep);
}

// --- along the road ----------------------------------------------------------------------------------------------------

namespace {

const Edge* roadOf(const std::optional<Thing>& selected, const std::vector<Thing>& others, const MapLoader* map) {
  if (!selected || selected->kind != "edge" || !others.empty() || !map || !map->pieces || selected->ref.n < 0) return nullptr;
  return map->world.edges[selected->ref.n];
}

}  // namespace

bool Editor::addRoadFeature(const std::string& kind, double s, int side) {
  const Edge* e = roadOf(selected, others, host_.map.get());
  const std::string list = featureList(kind);
  if (!e || list.empty() || kind == "signal") return false;
  // (2.4, lane e: road texts, zigzags over a stretch, driveways – editor/tools/along_edit.cpp)
  if (list == "rt" || list == "zs" || list == "dw") {
    Json v, was;
    return alongChange(*e, "add", kind, -1, s, side, v, was) && setRoadMembers(*e, v, was, "ed.step.along");
  }
  if (list == "x") {
    if (e->lanesF + e->lanesB == 0) return false;
    const Json was = crossingsJson(*e);
    Json now = was;
    now.push(crossingJson(clampStation(*e, s, 2), kind == "zebra" ? XING_ZEBRA : XING_UNMARKED, 4));
    sortCrossings(now);
    return setRoadMembers(*e, obj1("x", now), obj1("x", was), "ed.step.along");
  }
  if (list == "cm") {
    const int k = calmKindOf(kind);
    const CalmDefault d = CALM_DEFAULTS[k];
    std::vector<double> v = e->calm ? *e->calm : std::vector<double>();
    v.insert(v.end(), {clampStation(*e, s, calmHalfLength(k, d.len)), static_cast<double>(k), d.len, d.h});
    sortEntries(v, CALM_STRIDE);
    return setRoadMembers(*e, obj1("cm", numbers(v)), obj1("cm", calmingJson(*e)), "ed.step.along");
  }
  // a build-out: 5 m long, as deep as the road allows, with a beacon on its nose
  std::vector<double> v = numbersOf(buildOutsJson(*e));
  v.insert(v.end(), {clampStation(*e, s, 2.5), static_cast<double>(side > 0 ? 1 : -1), 5, 0, static_cast<double>(BO_BEACON)});
  sortEntries(v, BO_STRIDE);
  return setRoadMembers(*e, obj1("bo", numbers(v)), Json::makeObject(), "ed.step.along");
}

bool Editor::moveRoadFeature(const std::string& kind, int index, double s) {
  const Edge* e = roadOf(selected, others, host_.map.get());
  const std::string list = featureList(kind);
  if (!e || list.empty() || index < 0) return false;
  if (list == "rt" || list == "zs" || list == "dw") {
    Json v, was;
    return alongChange(*e, "move", kind, index, s, 0, v, was) && setRoadMembers(*e, v, was, "ed.step.along");
  }
  if (list == "x") {
    if (static_cast<size_t>(index) >= e->xings.size()) return false;
    const Json was = crossingsJson(*e);
    Json now = was;
    const double to = clampStation(*e, s, e->xings[static_cast<size_t>(index)].w / 2);
    if (std::abs(to - e->xings[static_cast<size_t>(index)].s) < 0.005) return false;
    now.array[static_cast<size_t>(index)].set("s", Json(to));
    sortCrossings(now);
    return setRoadMembers(*e, obj1("x", now), obj1("x", was), "ed.step.along");
  }
  if (list == "cm") {
    if (!e->calm || static_cast<size_t>(index) * CALM_STRIDE + CALM_STRIDE > e->calm->size()) return false;
    std::vector<double> v = *e->calm;
    const size_t i = static_cast<size_t>(index) * CALM_STRIDE;
    const double to = clampStation(*e, s, calmHalfLength(v[i + 1], v[i + 2]));
    if (std::abs(to - v[i]) < 0.005) return false;
    v[i] = to;
    sortEntries(v, CALM_STRIDE);
    return setRoadMembers(*e, obj1("cm", numbers(v)), obj1("cm", calmingJson(*e)), "ed.step.along");
  }
  std::vector<double> v = numbersOf(buildOutsJson(*e));
  const size_t i = static_cast<size_t>(index) * BO_STRIDE;
  if (i + BO_STRIDE > v.size()) return false;
  const double to = clampStation(*e, s, v[i + 2] / 2);
  if (std::abs(to - v[i]) < 0.005) return false;
  v[i] = to;
  sortEntries(v, BO_STRIDE);
  return setRoadMembers(*e, obj1("bo", numbers(v)), Json::makeObject(), "ed.step.along");
}

bool Editor::removeRoadFeature(const std::string& kind, int index) {
  const Edge* e = roadOf(selected, others, host_.map.get());
  const std::string list = featureList(kind);
  if (!e || list.empty() || index < 0) return false;
  if (list == "rt" || list == "zs" || list == "dw") {
    Json v, was;
    return alongChange(*e, "del", kind, index, 0, 0, v, was) && setRoadMembers(*e, v, was, "ed.step.along");
  }
  if (list == "x") {
    if (static_cast<size_t>(index) >= e->xings.size() || e->xings[static_cast<size_t>(index)].k == XING_SIGNAL) return false;
    const Json was = crossingsJson(*e);
    Json now = was;
    now.array.erase(now.array.begin() + index);
    return setRoadMembers(*e, obj1("x", now), obj1("x", was), "ed.step.along");
  }
  if (list == "cm") {
    if (!e->calm || static_cast<size_t>(index) * CALM_STRIDE + CALM_STRIDE > e->calm->size()) return false;
    std::vector<double> v = *e->calm;
    v.erase(v.begin() + index * static_cast<long>(CALM_STRIDE), v.begin() + (index + 1) * static_cast<long>(CALM_STRIDE));
    return setRoadMembers(*e, obj1("cm", numbers(v)), obj1("cm", calmingJson(*e)), "ed.step.along");
  }
  std::vector<double> v = numbersOf(buildOutsJson(*e));
  const size_t i = static_cast<size_t>(index) * BO_STRIDE;
  if (i + BO_STRIDE > v.size()) return false;
  v.erase(v.begin() + static_cast<long>(i), v.begin() + static_cast<long>(i + BO_STRIDE));
  return setRoadMembers(*e, obj1("bo", numbers(v)), Json::makeObject(), "ed.step.along");
}

// --- 2.4 (lane e): a stretch's length along the road, a road text's words ---------------------------------------------

bool Editor::resizeRoadFeature(const std::string& kind, int index, double len) {
  const Edge* e = roadOf(selected, others, host_.map.get());
  if (!e || (kind != "zigzag" && kind != "driveway")) return false;
  Json v, was;
  return alongChange(*e, "size", kind, index, len, 0, v, was) && setRoadMembers(*e, v, was, "ed.step.along");
}

bool Editor::setRoadText(int index, const std::string& text, int dir) {
  const Edge* e = roadOf(selected, others, host_.map.get());
  if (!e) return false;
  Json v, was;
  return roadTextChange(*e, index, text, dir, v, was) && setRoadMembers(*e, v, was, "ed.step.along");
}

// --- 2.4 (lane e): the junction's cuts as knobs, a mouth over a continuous pavement, the width of a crossing ---------

bool Editor::setArmCut(int arm, double metres) {
  const Node* n = junctionOf(selected, host_.map.get());
  if (!n || arm < 0 || static_cast<size_t>(arm) >= n->arms.size()) return false;
  const Arm& a = *n->arms[static_cast<size_t>(arm)];
  const Edge& e = *a.edge;
  // (a road that comes back to the same junction has two arms there: which end is the arm's)
  const double other = a.out ? e.cutB : e.cutA;
  metres = cm2(std::max(0.5, std::min(metres, e.len - other - 1)));
  const double was = a.out ? e.cutA : e.cutB;
  if (std::abs(metres - was) < 0.005 || metres < 0.5) return false;
  const patch::Ref keep = selected->ref;
  patch::Op o;
  o.op = "set";
  o.t = roadRef(e);
  o.v = obj1(a.out ? "ca" : "cb", Json(metres));
  o.was = obj1(a.out ? "ca" : "cb", Json(cm2(was)));
  Step s;
  s.label = "ed.step.junction";
  s.what = selected->label;
  s.ops = {std::move(o)};
  return apply(std::move(s), keep);
}

bool Editor::setArmMouth(int arm, bool on) {
  const Node* n = junctionOf(selected, host_.map.get());
  if (!n || arm < 0 || static_cast<size_t>(arm) >= n->arms.size()) return false;
  const Edge& e = *n->arms[static_cast<size_t>(arm)]->edge;
  if ((e.mouth != 0) == on) return false;
  const patch::Ref keep = selected->ref;
  patch::Op o;
  o.op = "set";
  o.t = roadRef(e);
  o.v = obj1("mk", Json(on ? 1 : 0));
  o.was = obj1("mk", Json(e.mouth));
  Step s;
  s.label = "ed.step.junction";
  s.what = selected->label;
  s.ops = {std::move(o)};
  return apply(std::move(s), keep);
}

bool Editor::setArmCrossingWidth(int arm, double w) {
  const Node* n = junctionOf(selected, host_.map.get());
  if (!n || arm < 0 || static_cast<size_t>(arm) >= n->arms.size()) return false;
  const Arm& a = *n->arms[static_cast<size_t>(arm)];
  const Edge& e = *a.edge;
  const int at = armCrossing(a);
  if (at < 0 || e.xings[static_cast<size_t>(at)].k == XING_SIGNAL) return false;
  w = cm2(std::max(2.0, std::min(10.0, w)));
  if (std::abs(e.xings[static_cast<size_t>(at)].w - w) < 0.005) return false;
  const Json was = crossingsJson(e);
  Json now = was;
  now.array[static_cast<size_t>(at)].set("w", Json(w));
  const patch::Ref keep = selected->ref;
  patch::Op o;
  o.op = "set";
  o.t = roadRef(e);
  o.v = obj1("x", now);
  o.was = obj1("x", was);
  Step s;
  s.label = "ed.step.junction";
  s.what = selected->label;
  s.ops = {std::move(o)};
  return apply(std::move(s), keep);
}

}  // namespace fs::ed
