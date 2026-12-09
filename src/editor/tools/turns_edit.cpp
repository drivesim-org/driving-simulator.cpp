// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The 2.3.0 leftovers of the road editor (docs/EDITOR.md 5.5; lane A): the changes of Editor for turn lanes, the
 * control of a junction, and a change over a stretch of a road – each one step of ordinary operations (editor/tools/
 * turns.h says what they write), made anew in the world as any change of a road or a junction is.
 */
#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

#include "core/geom.h"
#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/junction.h"
#include "editor/tools/turns.h"
#include "patch/format.h"
#include "patch/netops.h"

namespace fs::ed {

namespace {

double cm(double v) { return std::round(v * 100) / 100; }

Json one(const std::string& key, Json value) {
  Json o = Json::makeObject();
  o.set(key, std::move(value));
  return o;
}

const Node* selectedJunction(const std::optional<Thing>& selected, const MapLoader* map) {
  if (!selected || selected->kind != "node" || !map || !map->pieces || selected->ref.n < 0) return nullptr;
  const Node* n = map->world.nodes[selected->ref.n];
  return n && !n->stub ? n : nullptr;
}

/** a junction's arms as the record writes them, with roles and groups as given (−2: as they are) */
Json armsRecord(const Node& n, const std::vector<int>& roles, const std::vector<int>& groups) {
  Json out = Json::makeArray();
  for (size_t i = 0; i < n.arms.size(); i++) {
    const Arm& a = *n.arms[i];
    Json j = Json::makeObject();
    j.set("e", Json(a.edge->id));
    j.set("r", Json(i < roles.size() && roles[i] != -2 ? roles[i] : a.role));
    j.set("g", Json(i < groups.size() && groups[i] != -2 ? groups[i] : a.lamp));
    j.set("sl", Json(cm(a.stopRec)));
    // (2.4, N5: the arrow signals per turn stay while the arm keeps its light)
    if (a.turnLamps() && (i >= groups.size() || groups[i] == -2)) {
      Json tg = Json::makeArray();
      for (int t = 0; t < 3; t++) tg.push(Json(a.turnLamp[t]));
      j.set("tg", std::move(tg));
    }
    out.push(std::move(j));
  }
  return out;
}

/**
 * A road's ref for a part of it only – from `s0` to `s1` metres – as it is after a cut in the same step: its anchors
 * and length those of the part (a map whose refs are not taken by their numbers finds the part by its place; the
 * cut's other part has the same way's id).
 */
patch::Ref partRef(const patch::Ref& whole, const Edge& e, double s0, double s1) {
  patch::Ref r = whole;
  r.at.clear();
  PolySample p;
  for (double share : {0.25, 0.5, 0.75}) {
    samplePolyline(e.pl, s0 + (s1 - s0) * share, p);
    r.at.push_back(cm(p.x));
    r.at.push_back(cm(p.z));
  }
  r.len = cm(s1 - s0);
  return r;
}

std::vector<ArmJson> armsList(const Json& arms) {
  std::vector<ArmJson> out;
  for (const Json& j : arms.array) out.push_back(ArmJson{static_cast<int>(j.at("e").asNum()), static_cast<int>(j.at("r").asNum()), static_cast<int>(j.at("g").asNum()), j.at("sl").asNum()});
  return out;
}

}  // namespace

// --- turn lanes ---------------------------------------------------------------------------------------------------

bool Editor::setLaneTurns(int edge, bool fwd, int lane, int bits) {
  if (!host_.map || !host_.map->pieces || edge < 0) return false;
  const Edge* e = host_.map->world.edges[edge];
  if (!e) return false;
  const int lanes = fwd ? e->lanesF : e->lanesB;
  if (lane < 0 || lane >= lanes) return false;
  bits &= TURN_BIT_STRAIGHT | TURN_BIT_LEFT | TURN_BIT_RIGHT;
  const std::string& was = fwd ? e->turnF : e->turnB;
  const std::string now = withLaneTurns(was, lanes, lane, bits);
  if (now == was) return false;
  const char* key = fwd ? "tf" : "tb";
  return setRoadMembers(*e, one(key, Json(now)), one(key, Json(was)), "ed.step.lanes");
}

bool Editor::setArmLaneTurns(int arm, int lane, int bits) {
  const Node* n = selectedJunction(selected, host_.map.get());
  if (!n || arm < 0 || static_cast<size_t>(arm) >= n->arms.size()) return false;
  const Arm& a = *n->arms[static_cast<size_t>(arm)];
  if (!a.isApproach) return false;
  return setLaneTurns(a.edge->id, !a.out, lane, bits);
}

bool Editor::setUsualArrows(bool on) {
  const Node* n = selectedJunction(selected, host_.map.get());
  if (!n) return false;
  const World& w = host_.map->world;
  Step s;
  s.label = "ed.step.lanes";
  s.what = selected->label;
  for (const Arm* a : n->arms) {
    if (!a->isApproach) continue;
    const ArmLanes l = armLanes(*a);
    // (one lane goes wherever there is a way: arrows say nothing a driver does not see)
    const std::string now = on && l.lanes >= 2 ? usualTurns(l.lanes, armWays(w, *n, *a)) : "";
    if (now == l.spec) continue;
    patch::Op o;
    o.op = "set";
    o.t = roadRef(*a->edge);
    // (a road with both ends here: both its directions in one operation)
    for (patch::Op& had : s.ops)
      if (had.t.n == a->edge->id) {
        had.v.set(l.key, Json(now));
        had.was.set(l.key, Json(l.spec));
        o.op.clear();
      }
    if (o.op.empty()) continue;
    o.v = one(l.key, Json(now));
    o.was = one(l.key, Json(l.spec));
    s.ops.push_back(std::move(o));
  }
  if (s.ops.empty()) return false;
  return apply(std::move(s));
}

// --- the control of a junction ---------------------------------------------------------------------------------

bool Editor::setControl(const std::string& kind) {
  const Node* n = selectedJunction(selected, host_.map.get());
  if (!n || n->arms.size() < 3 || (kind != "signs" && kind != "rbl" && kind != "lights")) return false;
  const std::string now = controlOf(*n);
  if (now == kind || n->ctrl == CTRL_MERGE || n->ctrl == CTRL_ROUNDABOUT || n->ctrl == CTRL_MAP_END) return false;
  const bool lights = now == "lights";
  const int ctrlWas = n->dark ? static_cast<int>(CTRL_SIGNALS) : n->ctrl;
  const size_t count = n->arms.size();
  std::vector<int> roles(count, -2), groups(count, -2);
  int ctrl = ctrlWas;
  if (kind == "signs") {
    roles = priorityRoles(*n);
    ctrl = CTRL_SIGNS;
    if (lights) groups.assign(count, -1);
  } else if (kind == "rbl") {
    for (size_t i = 0; i < count; i++) roles[i] = n->arms[i]->isApproach ? static_cast<int>(ROLE_RBL) : static_cast<int>(ROLE_NONE);
    ctrl = CTRL_RBL;
    if (lights) groups.assign(count, -1);
  } else {
    // (when the lights are out the signs rule: a junction of right before left gets a road through)
    if (now == "rbl" || now.empty()) roles = priorityRoles(*n);
    groups = lightGroups(*n);
    ctrl = CTRL_SIGNALS;
  }
  // (the roles a junction's record keeps: an arm nobody comes on has none)
  for (size_t i = 0; i < count; i++)
    if (!n->arms[i]->isApproach) roles[i] = ROLE_NONE;
  Step s;
  s.label = "ed.step.control";
  s.what = selected->label;
  const patch::Ref node = selected->ref;
  if (kind == "lights") {
    patch::Op add;
    add.op = "add";
    add.k = "signal";
    add.id = session.newThingId();
    add.v = defaultController(*n, groups);
    add.v.set("node", patch::refToJson(junctionRef(*n)));
    s.ops.push_back(std::move(add));
  }
  patch::Op o;
  o.op = "set";
  o.t = node;
  const Json armsNow = armsRecord(*n, roles, groups);
  o.v = one("arms", armsNow);
  o.was = one("arms", armsRecord(*n, {}, {}));
  if (ctrl != ctrlWas) {
    o.v.set("t", Json(ctrl));
    o.was.set("t", Json(ctrlWas));
  }
  if (lights) {
    o.v.set("sc", Json(-1));
    o.was.set("sc", Json(n->sc));
  }
  s.ops.push_back(std::move(o));
  // the signs follow (lights: the signs stay as they are – they rule when the lights are out)
  if (kind != "lights")
    for (patch::Op& sign : junctionSignOps(*this, *n, armsList(armsNow))) {
      if (sign.op == "add") sign.id = session.newThingId();
      s.ops.push_back(std::move(sign));
    }
  return apply(std::move(s), node);
}

// --- a stretch of a road -----------------------------------------------------------------------------------------

bool Editor::changeStretch(double s0, double s1, const std::function<Json(const Thing& road)>& change) {
  if (!selected || selected->kind != "edge" || !others.empty() || !host_.map || !host_.map->pieces || selected->ref.n < 0) return false;
  const Edge* e = host_.map->world.edges[selected->ref.n];
  if (!e || e->a == e->b) return false;
  if (s0 > s1) std::swap(s0, s1);
  s0 = cm(std::max(0.0, s0));
  s1 = cm(std::min(e->len, s1));
  // (a cut within a metre of an end is the end; a stretch shorter than 2 m is none)
  const bool cut0 = s0 >= 1, cut1 = s1 <= e->len - 1;
  if (s1 - s0 < 2) return false;
  const Thing road = *selected;
  Json v = change(road);
  if (!v.isObject() || v.object.empty()) return false;
  Step s;
  s.label = "ed.step.stretch";
  s.what = road.label;
  const patch::Ref whole = roadRef(*e);
  patch::Ref target = whole;
  // (each cut names the part it cuts as that part is then: the near cut first on the whole road – it keeps the part
  // before it –, the far cut on the part after it, which a patch names by its own name)
  const auto split = [&](const patch::Ref& t, double at) {
    patch::Op o;
    o.op = "split";
    o.id = session.newThingId();
    o.t = t;
    o.v = one("s", Json(cm(at)));
    patch::Ref made;
    made.k = "edge";
    made.p = session.id + ":" + o.id;
    s.ops.push_back(std::move(o));
    return made;
  };
  if (cut0) {
    target = split(whole, s0);
    if (cut1) split(target, s1 - s0);
  } else if (cut1) {
    split(whole, s1);
    target = partRef(whole, *e, 0, s1);
  }
  patch::Op o;
  o.op = "set";
  o.t = target;
  o.v = v;
  o.was = Json::makeObject();
  for (const auto& m : v.object) o.was.set(m.first, patch::memberAt(road.record, m.first));
  s.ops.push_back(std::move(o));
  others.clear();
  // (the part between is made with the step: selected once the world has it – which may be before `apply` returns)
  pendingSelect_ = target;
  if (!apply(std::move(s), target)) {
    pendingSelect_ = patch::Ref();
    return false;
  }
  // (… then it is there already: found by the patch's name for it)
  if (!selected && host_.patches) {
    patch::Ref r = target;
    if (r.n < 0 && !r.p.empty()) r.n = host_.patches->madeNet("edge", r.p);
    if (r.n >= 0 && host_.map->world.edges[r.n]) reselect(r);
  }
  pendingSelect_ = selected ? patch::Ref() : target;
  return true;
}

bool Editor::trimWalksAt(bool atB) {
  if (!selected || selected->kind != "edge" || !others.empty() || !host_.map || selected->ref.n < 0) return false;
  const Edge* e = host_.map->world.edges[selected->ref.n];
  if (!e) return false;
  const Node* n = atB ? e->b : e->a;
  if (!n || n->stub || n->arms.size() < 3 || !(e->swL > 0 || e->swR > 0)) return false;
  const Arm* mine = nullptr;
  for (const Arm* a : n->arms)
    if (a->edge == e && a->out == !atB) mine = a;
  if (!mine) return false;
  // how far from the junction this road's pavements lie in the roads it meets: to the far edge of their pavements,
  // seen along this road (a road at a slant reaches further)
  double reach = 0;
  for (const Arm* b : n->arms) {
    if (b == mine) continue;
    const double sn = std::abs(mine->dx * b->dz - mine->dz * b->dx);
    if (sn < 0.2) continue;
    const double bHalf = b->edge->width / 2 + std::max(b->edge->swL, b->edge->swR);
    const double myHalf = e->width / 2 + std::max(e->swL, e->swR);
    const double cs = std::abs(mine->dx * b->dx + mine->dz * b->dz);
    reach = std::max(reach, bHalf / sn + myHalf * cs / sn);
  }
  reach = cm(std::min(reach, e->len / 2));
  const double cut = atB ? e->cutB : e->cutA;
  if (reach < cut + 1) return false;
  const double s0 = atB ? e->len - reach : 0, s1 = atB ? e->len : reach;
  return changeStretch(s0, s1, [](const Thing& road) {
    Json v = Json::makeObject();
    for (const char* k : {"sl", "sr"})
      if (patch::memberAt(road.record, k).asNum() > 0) v.set(k, Json(0));
    return v;
  });
}

}  // namespace fs::ed

// --- a roundabout ------------------------------------------------------------------------------------------------

namespace fs::ed {

namespace {

/** the station on an arm's road where it is `r` metres (as the crow flies) from the junction – NaN: never */
double stationAt(const Arm& a, double r) {
  const Edge& e = *a.edge;
  const Node& n = *a.node;
  PolySample p;
  for (double d = 0.5; d < e.len - 0.5; d += 0.25) {
    samplePolyline(e.pl, a.out ? d : e.len - d, p);
    if (std::hypot(p.x - n.x, p.z - n.z) >= r) return a.out ? d : e.len - d;
  }
  return JS_NAN;
}

}  // namespace

bool Editor::makeRoundabout(std::string* why) {
  const auto no = [&](const char* w) {
    if (why) *why = w;
    return false;
  };
  const Node* n = selectedJunction(selected, host_.map.get());
  if (!n) return false;
  if (n->ctrl == CTRL_ROUNDABOUT) return no("already");
  if (n->arms.size() < 3) return no("arms");
  World& w = host_.map->world;
  // the ring's middle line: round the junction's middle, wide enough for its widest road
  double widest = 0;
  for (const Arm* a : n->arms) widest = std::max(widest, a->edge->width);
  const double r = cm(std::max(11.0, widest * 0.6 + 8));
  struct Cut {
    const Arm* arm;
    double s = 0;
    double x = 0, y = 0, z = 0;
    /** its angle round the middle, anticlockwise seen from above with north up */
    double psi = 0;
    patch::Ref node;
  };
  std::vector<Cut> cuts;
  const std::string chunk = patch::netChunkOf(n->x, n->z);
  for (const Arm* a : n->arms) {
    const Edge& e = *a->edge;
    if (e.a == e.b || (e.flags & (EF_BRIDGE | EF_TUNNEL))) return no("short");
    const double s = stationAt(*a, r);
    if (!(s == s) || std::min(s, e.len - s) < 1 || (a->out ? e.len - s : s) < 8) return no("short");
    Cut c;
    c.arm = a;
    c.s = cm(s);
    PolySample p;
    samplePolyline(e.pl, c.s, p);
    c.x = p.x;
    c.y = p.y;
    c.z = p.z;
    if (patch::netChunkOf(c.x, c.z) != chunk) return no("chunk");
    c.psi = std::atan2(-(c.z - n->z), c.x - n->x);
    cuts.push_back(c);
  }
  std::sort(cuts.begin(), cuts.end(), [](const Cut& p, const Cut& q) { return p.psi < q.psi; });
  for (size_t i = 0; i < cuts.size(); i++) {
    const Cut& p = cuts[i];
    const Cut& q = cuts[(i + 1) % cuts.size()];
    if (std::hypot(p.x - q.x, p.z - q.z) < 6) return no("close");
  }
  Step s;
  s.label = "ed.step.roundabout";
  s.what = selected->label;
  // each road cut at the ring; its part inside goes
  for (Cut& c : cuts) {
    const Edge& e = *c.arm->edge;
    patch::Op cut;
    cut.op = "split";
    cut.id = session.newThingId();
    cut.t = roadRef(e);
    cut.v = one("s", Json(c.s));
    c.node.k = "node";
    c.node.p = session.id + ":" + cut.id;
    c.node.at = {cm(c.x), cm(c.z)};
    patch::Op del;
    del.op = "del";
    if (c.arm->out) {
      // (the road keeps the part up to the cut: that is the one inside)
      del.t = partRef(roadRef(e), e, 0, c.s);
    } else {
      del.t.k = "edge";
      del.t.p = session.id + ":" + cut.id;
    }
    s.ops.push_back(std::move(cut));
    s.ops.push_back(std::move(del));
  }
  // the ring: one-way, anticlockwise, from each cut to the next
  const Edge* main = cuts[0].arm->edge;
  for (const Cut& c : cuts)
    if (c.arm->edge->tier > main->tier) main = c.arm->edge;
  const bool urban = (main->flags & EF_URBAN) != 0;
  for (size_t i = 0; i < cuts.size(); i++) {
    const Cut& p = cuts[i];
    const Cut& q = cuts[(i + 1) % cuts.size()];
    double to = q.psi;
    while (to <= p.psi) to += 2 * PI;
    Json line = Json::makeArray();
    const auto place = [&](double x, double y, double z) {
      line.push(Json(cm(x)));
      line.push(Json(cm(y)));
      line.push(Json(cm(z)));
    };
    place(p.x, p.y, p.z);
    const int steps = std::max(2, static_cast<int>(std::ceil((to - p.psi) / (PI / 18))));
    for (int k = 1; k < steps; k++) {
      const double a = p.psi + (to - p.psi) * k / steps;
      const double x = n->x + r * std::cos(a), z = n->z - r * std::sin(a);
      const double y = groundAt(x, z, n->y);
      place(x, y == y ? y : n->y, z);
    }
    place(q.x, q.y, q.z);
    Json v = Json::makeObject();
    v.set("c", Json(main->cls));
    v.set("n", Json(std::string()));
    v.set("lf", Json(1));
    v.set("lb", Json(0));
    v.set("lw", Json(4.5));
    v.set("w", Json(4.5));
    const double limit = urban ? 30 : 40;
    v.set("mf", Json(limit));
    v.set("mb", Json(limit));
    v.set("s", Json(static_cast<int>(SURF_ASPHALT)));
    // (on the outside – the right of who drives round – a pavement in a town; the island has none)
    v.set("sl", Json(0));
    v.set("sr", Json(urban ? 2.0 : 0.0));
    v.set("f", Json(EF_ROUNDABOUT | (main->flags & (EF_URBAN | EF_LIT))));
    v.set("p", std::move(line));
    v.set("a", patch::refToJson(p.node));
    v.set("b", patch::refToJson(q.node));
    patch::Op o;
    o.op = "add";
    o.k = "edge";
    o.id = session.newThingId();
    o.v = std::move(v);
    s.ops.push_back(std::move(o));
  }
  // --- 2.6 lane n --- (its central island: grass inside the ring, half a metre off the ring's inner edge)
  {
    patch::Op o;
    o.op = "area";
    o.id = session.newThingId();
    const double inner = r - 2.25 - 0.5;
    for (int k = 0; k < 24; k++) {
      const double a = k * 2 * PI / 24;
      o.p.push_back(cm(n->x + inner * std::cos(a)));
      o.p.push_back(cm(n->z + inner * std::sin(a)));
    }
    o.rule = one("cover", Json(std::string("grass")));
    s.ops.push_back(std::move(o));
  }
  // --- lane n: end ---
  // who comes in: give way (the applier's roles) – the signs say so, 205 over 215, on the right a few metres out
  for (const Cut& c : cuts) {
    const Arm& a = *c.arm;
    if (!a.isApproach) continue;
    const Edge& e = *a.edge;
    const bool forward = !a.out;
    const double into = r + 4;
    if (into > e.len - 2) continue;
    PolySample at;
    samplePolyline(e.pl, a.out ? into : e.len - into, at);
    const double dir = forward ? 1 : -1;
    const double nx = at.tz, nz = -at.tx;
    const double side = e.width / 2 + (a.out ? e.swR : e.swL) * 0.5 + 0.6;
    const double x = cm(at.x - dir * nx * side), z = cm(at.z - dir * nz * side);
    patch::Op o;
    o.op = "add";
    o.k = "sign";
    o.id = session.newThingId();
    o.v = Json::makeObject();
    o.v.set("x", Json(x));
    o.v.set("z", Json(z));
    const double y = standAt(x, z, at.y);
    if (y == y) o.v.set("y", Json(cm(y)));
    o.v.set("yaw", Json(std::round(std::atan2(dir * at.tx, dir * at.tz) * 10000) / 10000));
    o.v.set("h", Json(2.2));
    Json plates = Json::makeArray();
    plates.push(Json(std::string("205")));
    plates.push(Json(std::string("215")));
    o.v.set("s", std::move(plates));
    s.ops.push_back(std::move(o));
  }
  // (afterwards: the junction where the first road meets the ring – once the world has it)
  const patch::Ref first = cuts[0].node;
  others.clear();
  pendingSelect_ = first;
  if (!apply(std::move(s), first)) {
    pendingSelect_ = patch::Ref();
    return false;
  }
  if (!selected && host_.patches) {
    patch::Ref ref = first;
    ref.n = host_.patches->madeNet("node", first.p);
    if (ref.n >= 0 && w.nodes[ref.n]) selected = junctionThing(*w.nodes[ref.n], host_.patches.get());
  }
  pendingSelect_ = selected ? patch::Ref() : first;
  return true;
}

}  // namespace fs::ed

// --- 2.6 lane n: a roundabout taken away ---------------------------------------------------------------------------

namespace fs::ed {

bool Editor::removeRoundabout(std::string* why) {
  const auto no = [&](const char* w) {
    if (why) *why = w;
    return false;
  };
  const Node* n = selectedJunction(selected, host_.map.get());
  if (!n) return false;
  // the ring: the junctions and roads reached over roads of a roundabout
  std::vector<const Node*> ring;
  std::set<const Edge*> roads;
  std::vector<const Node*> todo{n};
  std::set<const Node*> seen{n};
  while (!todo.empty()) {
    const Node* at = todo.back();
    todo.pop_back();
    int on = 0;
    for (const Arm* a : at->arms) {
      if (!a->edge || !(a->edge->flags & EF_ROUNDABOUT)) continue;
      on++;
      roads.insert(a->edge);
      for (const Node* far : {a->edge->a, a->edge->b})
        if (far && seen.insert(far).second) todo.push_back(far);
    }
    if (on == 0) return no("none");
    // (a ring closes: each of its junctions has two of its roads – one in, one on; a stub is the loaded part's edge)
    if (on != 2 || at->stub) return no("open");
    ring.push_back(at);
  }
  if (ring.size() < 2 || roads.size() < 2) return no("none");
  // its middle: the centre of its line
  double sx = 0, sz = 0, sl = 0, reach = 0;
  for (const Edge* e : roads) {
    PolySample p;
    for (double d = 0.5; d < e->len; d += 1) {
      samplePolyline(e->pl, d, p);
      sx += p.x;
      sz += p.z;
      sl += 1;
    }
  }
  if (sl < 3) return no("none");
  const double cx = cm(sx / sl), cz = cm(sz / sl);
  const std::string chunk = patch::netChunkOf(cx, cz);
  for (const Node* r : ring) {
    if (patch::netChunkOf(r->x, r->z) != chunk) return no("chunk");
    reach = std::max(reach, std::hypot(r->x - cx, r->z - cz));
  }
  // the junction that stays: the selected one, if it is on the ring (it is), else the first
  const Node* keep = n;
  const patch::Ref into = junctionRef(*keep);
  Step s;
  s.label = "ed.n26.step.unroundabout";
  s.what = selected->label;
  for (const Node* r : ring) {
    if (r == keep) continue;
    patch::Op o;
    o.op = "weld";
    o.t = junctionRef(*r);
    o.v = one("into", patch::refToJson(into));
    s.ops.push_back(std::move(o));
  }
  {
    patch::Op o;
    o.op = "set";
    o.t = into;
    o.v = Json::makeObject();
    o.v.set("x", Json(cx));
    o.v.set("z", Json(cz));
    o.was = Json::makeObject();
    o.was.set("x", Json(cm(keep->x)));
    o.was.set("z", Json(cm(keep->z)));
    s.ops.push_back(std::move(o));
  }
  // the posts that tell of the roundabout (215, and the 205 over it) round the ring go; other plates on them stay
  const PickWorld w = world();
  if (w.tiles)
    for (auto& entry : w.tiles->tiles) {
      const LoadedTile& tile = *entry.second;
      for (size_t k = 0; k < tile.header.signs.size(); k++) {
        const SignPost& p = tile.header.signs[k];
        if (std::hypot(p.x - cx, p.z - cz) > reach + 15) continue;
        bool round = false;
        for (const std::string& plate : p.s) round = round || plate.substr(0, plate.find(':')) == "215";
        if (!round) continue;
        const Thing post = signThing(tile, k, w.patches);
        if (!post.editable()) continue;
        Json rest = Json::makeArray();
        for (const std::string& plate : p.s) {
          const std::string base = plate.substr(0, plate.find(':'));
          if (base != "215" && base != "205") rest.push(Json(plate));
        }
        patch::Op o;
        o.t = post.ref;
        if (rest.array.empty()) {
          o.op = "del";
        } else {
          o.op = "set";
          o.v = one("s", std::move(rest));
          o.was = one("s", post.record.at("s"));
        }
        s.ops.push_back(std::move(o));
      }
    }
  // the central island (an area of grass – makeRoundabout's) inside the ring goes too
  for (const patch::AreaRule& a : areas()) {
    if (!a.rule.isObject() || a.rule.object.size() != 1 || !a.rule.at("cover").isString() || a.rule.at("cover").str != "grass") continue;
    bool inside = a.ring.size() >= 6;
    for (size_t i = 0; i + 1 < a.ring.size() && inside; i += 2) inside = std::hypot(a.ring[i] - cx, a.ring[i + 1] - cz) < reach;
    if (!inside) continue;
    patch::Op o;
    o.op = "del";
    o.t.k = "area";
    o.t.p = a.p;
    s.ops.push_back(std::move(o));
  }
  patch::Ref after = into;
  after.at = {cx, cz};
  others.clear();
  pendingSelect_ = after;
  if (!apply(std::move(s), after)) {
    pendingSelect_ = patch::Ref();
    return false;
  }
  if (!selected && host_.patches && !after.p.empty()) {
    after.n = host_.patches->madeNet("node", after.p);
    if (after.n >= 0 && host_.map->world.nodes[after.n]) selected = junctionThing(*host_.map->world.nodes[after.n], host_.patches.get());
  }
  pendingSelect_ = selected ? patch::Ref() : after;
  return true;
}

}  // namespace fs::ed
