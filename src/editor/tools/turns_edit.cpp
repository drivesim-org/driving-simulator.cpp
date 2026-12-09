// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The 2.3.0 leftovers of the road editor (docs/EDITOR.md 5.5; lane A): the changes of Editor for turn lanes, the
 * control of a junction, and a change over a stretch of a road – each one step of ordinary operations (editor/tools/
 * turns.h says what they write), made anew in the world as any change of a road or a junction is.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <string>
#include <utility>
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

// --- 2.6.x roads --- (a ring of two lanes; a splitter island's length from the ring's outer edge to the fork, how far
// each half's middle lies from the road's line at the ring, a half's width)
constexpr double RB_TWO_LANES_W = 8.0, RB_SPLITTER_LEN = 16, RB_SPLITTER_OFF = 3.25, RB_SPLITTER_LANE = 3.5;
/** (a ring of two lanes: the way in has two lanes of 3.25 m – both lanes of the ring are entered –, the halves lie further apart) */
constexpr double RB_SPLITTER_OFF2 = 5.0, RB_SPLITTER_LANE2 = 3.25;
// --- roads: end ---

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

bool Editor::makeRoundabout(std::string* why) { return makeRoundabout(1, false, why); }

// --- 2.6.x roads: two lanes on the ring, splitter islands (docs/EDITOR.md 5.5 "As built (2.6.x, roads)") ---
bool Editor::makeRoundabout(int lanes, bool splitters, std::string* why) {
  const auto no = [&](const char* w) {
    if (why) *why = w;
    return false;
  };
  const Node* n = selectedJunction(selected, host_.map.get());
  if (!n) return false;
  if (n->ctrl == CTRL_ROUNDABOUT) return no("already");
  if (n->arms.size() < 3) return no("arms");
  lanes = std::clamp(lanes, 1, 2);
  World& w = host_.map->world;
  // the ring: its width by its lanes; its middle line round the junction's middle, wide enough for its widest road
  const double ringW = lanes == 2 ? RB_TWO_LANES_W : 4.5;
  double widest = 0;
  for (const Arm* a : n->arms) widest = std::max(widest, a->edge->width);
  const double r = cm(std::max(lanes == 2 ? 14.0 : 11.0, widest * 0.6 + 8 + (ringW - 4.5) / 2));
  // where an arm with a splitter island is cut (the fork), how far its two halves lie from its line at the ring
  const double forkAt = r + ringW / 2 + RB_SPLITTER_LEN;
  struct Cut {
    const Arm* arm;
    double s = 0;
    double x = 0, y = 0, z = 0;
    /** its angle round the middle, anticlockwise seen from above with north up */
    double psi = 0;
    patch::Ref node;
    /** a splitter island: the road is cut at the fork, its halves meet the ring either side of psi */
    bool split = false;
  };
  /** a place on an arm's line `d` metres from the junction: where, which way is out, the side the way in keeps to */
  struct Frame {
    double x = 0, y = 0, z = 0, ux = 0, uz = 0;
    /** the way in's right (the entry's side): (uz, −ux) */
    double rx = 0, rz = 0;
  };
  const auto frameAt = [&](const Arm& a, double d) {
    Frame f;
    const double s = stationAt(a, d);
    const Edge& e = *a.edge;
    PolySample p;
    samplePolyline(e.pl, s == s ? s : (a.out ? e.len : 0), p);
    f.x = p.x;
    f.y = p.y;
    f.z = p.z;
    f.ux = a.out ? p.tx : -p.tx;
    f.uz = a.out ? p.tz : -p.tz;
    f.rx = f.uz;
    f.rz = -f.ux;
    return f;
  };
  std::vector<Cut> cuts;
  const std::string chunk = patch::netChunkOf(n->x, n->z);
  for (const Arm* a : n->arms) {
    const Edge& e = *a->edge;
    if (e.a == e.b || (e.flags & (EF_BRIDGE | EF_TUNNEL))) return no("short");
    Cut c;
    c.arm = a;
    // (a splitter island on a road driven both ways that is long enough for it; else the ring cuts it as before)
    c.split = splitters && e.lanesF > 0 && e.lanesB > 0;
    double s = stationAt(*a, c.split ? forkAt : r);
    if (c.split && (!(s == s) || std::min(s, e.len - s) < 1 || (a->out ? e.len - s : s) < 8)) {
      c.split = false;
      s = stationAt(*a, r);
    }
    if (!(s == s) || std::min(s, e.len - s) < 1 || (a->out ? e.len - s : s) < 8) return no("short");
    c.s = cm(s);
    PolySample p;
    samplePolyline(e.pl, c.s, p);
    c.x = p.x;
    c.y = p.y;
    c.z = p.z;
    if (patch::netChunkOf(c.x, c.z) != chunk) return no("chunk");
    const Frame at = frameAt(*a, r);
    c.psi = std::atan2(-(at.z - n->z), at.x - n->x);
    cuts.push_back(c);
  }
  std::sort(cuts.begin(), cuts.end(), [](const Cut& p, const Cut& q) { return p.psi < q.psi; });
  // the places where roads meet the ring, anticlockwise: a road's cut, or a splitter's exit (before) and entry (after)
  struct RingPlace {
    double psi = 0;
    double x = 0, y = 0, z = 0;
    patch::Ref node;
    /** the cut it belongs to, and 0 its cut / 1 the exit / 2 the entry of a splitter island */
    size_t cut = 0;
    int kind = 0;
  };
  const double splitOff = lanes == 2 ? RB_SPLITTER_OFF2 : RB_SPLITTER_OFF;
  /** the way in's width (two lanes on a ring of two), the way out's */
  const double inW = lanes == 2 ? 2 * RB_SPLITTER_LANE2 : RB_SPLITTER_LANE, outW = RB_SPLITTER_LANE;
  const double half = splitOff / r;
  std::vector<RingPlace> places;
  for (size_t i = 0; i < cuts.size(); i++) {
    const Cut& c = cuts[i];
    if (!c.split) {
      places.push_back(RingPlace{c.psi, c.x, c.y, c.z, c.node, i, 0});
      continue;
    }
    for (int k : {1, 2}) {
      RingPlace p;
      p.psi = c.psi + (k == 1 ? -half : half);
      p.x = n->x + r * std::cos(p.psi);
      p.z = n->z - r * std::sin(p.psi);
      const double y = groundAt(p.x, p.z, n->y);
      p.y = y == y ? y : n->y;
      p.cut = i;
      p.kind = k;
      places.push_back(p);
    }
  }
  std::stable_sort(places.begin(), places.end(), [](const RingPlace& p, const RingPlace& q) { return p.psi < q.psi; });
  for (size_t i = 0; i < places.size(); i++) {
    const RingPlace& p = places[i];
    const RingPlace& q = places[(i + 1) % places.size()];
    if (std::hypot(p.x - q.x, p.z - q.z) < 6) return no("close");
    // (a splitter's two halves meet the ring next to each other, the exit first)
    if (p.kind == 1 && (q.kind != 2 || q.cut != p.cut)) return no("close");
  }
  Step s;
  s.label = "ed.step.roundabout";
  s.what = selected->label;
  // each road cut at the ring (or at its fork); its part inside goes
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
  for (RingPlace& p : places)
    if (p.kind == 0) p.node = cuts[p.cut].node;
  // the ring: one-way, anticlockwise, from each place to the next (a splitter's places are junctions the ring makes)
  const Edge* main = cuts[0].arm->edge;
  for (const Cut& c : cuts)
    if (c.arm->edge->tier > main->tier) main = c.arm->edge;
  const bool urban = (main->flags & EF_URBAN) != 0;
  const double limit = urban ? 30 : 40;
  const auto line3 = [](Json& line, double x, double y, double z) {
    line.push(Json(cm(x)));
    line.push(Json(cm(y)));
    line.push(Json(cm(z)));
  };
  for (size_t i = 0; i < places.size(); i++) {
    RingPlace& p = places[i];
    RingPlace& q = places[(i + 1) % places.size()];
    double to = q.psi;
    while (to <= p.psi) to += 2 * PI;
    Json line = Json::makeArray();
    line3(line, p.x, p.y, p.z);
    const int steps = std::max(2, static_cast<int>(std::ceil((to - p.psi) / (PI / 18))));
    for (int k = 1; k < steps; k++) {
      const double a = p.psi + (to - p.psi) * k / steps;
      const double x = n->x + r * std::cos(a), z = n->z - r * std::sin(a);
      const double y = groundAt(x, z, n->y);
      line3(line, x, y == y ? y : n->y, z);
    }
    line3(line, q.x, q.y, q.z);
    Json v = Json::makeObject();
    v.set("c", Json(main->cls));
    v.set("n", Json(std::string()));
    v.set("lf", Json(lanes));
    v.set("lb", Json(0));
    v.set("lw", Json(ringW / lanes));
    v.set("w", Json(ringW));
    v.set("mf", Json(limit));
    v.set("mb", Json(limit));
    v.set("s", Json(static_cast<int>(SURF_ASPHALT)));
    // (on the outside – the right of who drives round – a pavement in a town; the island has none)
    v.set("sl", Json(0));
    v.set("sr", Json(urban ? 2.0 : 0.0));
    v.set("f", Json(EF_ROUNDABOUT | (main->flags & (EF_URBAN | EF_LIT))));
    v.set("p", std::move(line));
    patch::Op o;
    o.op = "add";
    o.k = "edge";
    o.id = session.newThingId();
    // (a place the ring makes: the junction at this road's end, named after it)
    const bool newA = p.node.empty(), newB = q.node.empty() && &q != &p;
    v.set("a", newA ? Json() : patch::refToJson(p.node));
    if (newA) {
      p.node.k = "node";
      p.node.p = session.id + ":" + o.id + ".a";
      p.node.at = {cm(p.x), cm(p.z)};
    }
    v.set("b", newB ? Json() : patch::refToJson(q.node));
    if (newB) {
      q.node.k = "node";
      q.node.p = session.id + ":" + o.id + ".b";
      q.node.at = {cm(q.x), cm(q.z)};
    }
    o.v = std::move(v);
    s.ops.push_back(std::move(o));
  }
  // --- 2.6 lane n --- (its central island: grass inside the ring, half a metre off the ring's inner edge)
  {
    patch::Op o;
    o.op = "area";
    o.id = session.newThingId();
    const double inner = r - ringW / 2 - 0.5;
    for (int k = 0; k < 24; k++) {
      const double a = k * 2 * PI / 24;
      o.p.push_back(cm(n->x + inner * std::cos(a)));
      o.p.push_back(cm(n->z + inner * std::sin(a)));
    }
    o.rule = one("cover", Json(std::string("grass")));
    s.ops.push_back(std::move(o));
  }
  // --- lane n: end ---
  // a post: plates, where, facing who comes in along u
  const auto post = [&](double x, double z, double yRef, double ux, double uz, double h, std::initializer_list<const char*> codes) {
    patch::Op o;
    o.op = "add";
    o.k = "sign";
    o.id = session.newThingId();
    o.v = Json::makeObject();
    o.v.set("x", Json(cm(x)));
    o.v.set("z", Json(cm(z)));
    const double y = standAt(cm(x), cm(z), yRef);
    if (y == y) o.v.set("y", Json(cm(y)));
    o.v.set("yaw", Json(std::round(std::atan2(-ux, -uz) * 10000) / 10000));
    o.v.set("h", Json(h));
    Json plates = Json::makeArray();
    for (const char* c : codes) plates.push(Json(std::string(c)));
    o.v.set("s", std::move(plates));
    s.ops.push_back(std::move(o));
  };
  // (2.6.x roads) the splitter islands: each arm's two halves – one-way, the way in on the right of who comes in –
  // from its fork to the ring, the island between them (grass, kerbed by the roads' edges) with 222 at its nose
  for (size_t i = 0; i < cuts.size(); i++) {
    const Cut& c = cuts[i];
    if (!c.split) continue;
    const Arm& a = *c.arm;
    const Edge& e = *a.edge;
    const RingPlace* exit = nullptr;
    const RingPlace* entry = nullptr;
    for (const RingPlace& p : places)
      if (p.cut == i) (p.kind == 1 ? exit : entry) = &p;
    if (!exit || !entry) continue;
    const bool walk = (e.swL > 0 || e.swR > 0);
    for (int side : {1, -1}) {
      // the way in (side 1: its right of who comes in) from the fork to the ring, the way out back
      Json line = Json::makeArray();
      std::vector<std::array<double, 3>> pts;
      pts.push_back({c.x, c.y, c.z});
      for (const auto& [d, share] : {std::pair{forkAt - 6, 0.7}, std::pair{r + ringW / 2 + 4, 0.92}, std::pair{r + ringW / 2 + 0.5, 1.0}}) {
        const Frame f = frameAt(a, d);
        const double off = splitOff * share * side;
        const double x = f.x + f.rx * off, z = f.z + f.rz * off;
        const double y = groundAt(x, z, f.y);
        pts.push_back({x, y == y ? y : f.y, z});
      }
      const RingPlace& end = side == 1 ? *entry : *exit;
      pts.push_back({end.x, end.y, end.z});
      if (side == -1) std::reverse(pts.begin(), pts.end());
      for (const auto& q : pts) line3(line, q[0], q[1], q[2]);
      Json v = Json::makeObject();
      v.set("c", Json(e.cls));
      v.set("n", Json(e.name));
      // (the way in: as many lanes as the ring – side 1; the way out: one)
      const int halfLanes = side == 1 ? lanes : 1;
      const double halfW = side == 1 ? inW : outW;
      v.set("lf", Json(halfLanes));
      v.set("lb", Json(0));
      v.set("lw", Json(halfW / halfLanes));
      v.set("w", Json(halfW));
      v.set("mf", Json(limit));
      v.set("mb", Json(limit));
      v.set("s", Json(static_cast<int>(SURF_ASPHALT)));
      // (the island's side has no pavement; the outer side has one where the road had)
      v.set("sl", Json(0));
      v.set("sr", Json(walk ? 2.0 : 0.0));
      v.set("f", Json(e.flags & (EF_URBAN | EF_LIT)));
      v.set("p", std::move(line));
      v.set("a", patch::refToJson(side == 1 ? c.node : exit->node));
      v.set("b", patch::refToJson(side == 1 ? entry->node : c.node));
      patch::Op o;
      o.op = "add";
      o.k = "edge";
      o.id = session.newThingId();
      o.v = std::move(v);
      s.ops.push_back(std::move(o));
    }
    // the island: from its nose to the ring's outer edge, clear of both halves (0.35 m from the wider one's edge – the
    // halves' lines run out from the fork as `bend` has them)
    const auto bend = [&](double d) {
      const std::array<std::pair<double, double>, 4> at{std::pair{forkAt, 0.0}, std::pair{forkAt - 6, 0.7}, std::pair{r + ringW / 2 + 4, 0.92}, std::pair{r + ringW / 2 + 0.5, 1.0}};
      for (size_t k = 0; k + 1 < at.size(); k++)
        if (d <= at[k].first && d >= at[k + 1].first) return splitOff * (at[k].second + (at[k + 1].second - at[k].second) * (at[k].first - d) / (at[k].first - at[k + 1].first));
      return splitOff;
    };
    const double clear = std::max(inW, outW) / 2 + 0.35;
    const double base = r + ringW / 2 + 0.9;
    double nose = forkAt;
    while (nose > base + 2 && bend(nose) < clear + 0.05) nose -= 0.25;
    {
      patch::Op o;
      o.op = "area";
      o.id = session.newThingId();
      std::vector<std::pair<double, double>> shape{{nose, 0}};
      for (double d = nose - 1; d > base; d -= 2) shape.push_back({d, std::min(1.2, bend(d) - clear)});
      shape.push_back({base, std::min(1.2, bend(base) - clear)});
      for (size_t k = shape.size(); k-- > 1;) shape.push_back({shape[k].first, -shape[k].second});
      for (const auto& [d, off] : shape) {
        const Frame f = frameAt(a, d);
        o.p.push_back(cm(f.x + f.rx * off));
        o.p.push_back(cm(f.z + f.rz * off));
      }
      o.rule = one("cover", Json(std::string("grass")));
      s.ops.push_back(std::move(o));
    }
    // 222 (keep right) at its nose
    {
      const Frame f = frameAt(a, nose - 0.8);
      post(f.x, f.z, f.y, f.ux, f.uz, 1.45, {"222"});
    }
  }
  // who comes in: give way (the applier's roles) – the signs say so, 205 over 215, on the right a few metres out
  for (const Cut& c : cuts) {
    const Arm& a = *c.arm;
    if (!a.isApproach) continue;
    const Edge& e = *a.edge;
    const double into = r + ringW / 2 + 1.75;
    if (into > e.len - 2) continue;
    const Frame f = frameAt(a, into);
    const double side = c.split ? splitOff + inW / 2 + ((e.swL > 0 || e.swR > 0) ? 1.0 : 0.6)
                                : e.width / 2 + (a.out ? e.swR : e.swL) * 0.5 + 0.6;
    post(f.x + f.rx * side, f.z + f.rz * side, f.y, f.ux, f.uz, 2.2, {"205", "215"});
  }
  // (afterwards: the junction where the first road meets the ring – once the world has it)
  const patch::Ref first = places[0].node;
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
  // --- 2.6.x roads --- (splitter islands: a road's fork whose two one-way halves both meet the ring goes with it –
  // welded into the middle, the halves between it and the ring go as the ring's roads do)
  std::vector<const Node*> forks;
  {
    const std::set<const Node*> onRing(ring.begin(), ring.end());
    const auto oneWay = [](const Edge* e) { return e && (e->lanesF == 0 || e->lanesB == 0) && !(e->flags & EF_ROUNDABOUT); };
    for (const Node* r : ring)
      for (const Arm* a : r->arms) {
        if (!oneWay(a->edge)) continue;
        const Node* x = a->edge->a == r ? a->edge->b : a->edge->a;
        if (!x || onRing.count(x) || x->stub || x->arms.size() != 3 || std::find(forks.begin(), forks.end(), x) != forks.end()) continue;
        int halves = 0;
        for (const Arm* b : x->arms) {
          const Node* y = b->edge && b->edge->a == x ? b->edge->b : b->edge ? b->edge->a : nullptr;
          halves += oneWay(b->edge) && onRing.count(y) ? 1 : 0;
        }
        if (halves != 2 || patch::netChunkOf(x->x, x->z) != chunk) continue;
        forks.push_back(x);
        reach = std::max(reach, std::hypot(x->x - cx, x->z - cz));
      }
  }
  // --- roads: end ---
  // the junction that stays: the selected one, if it is on the ring (it is), else the first
  const Node* keep = n;
  const patch::Ref into = junctionRef(*keep);
  Step s;
  s.label = "ed.n26.step.unroundabout";
  s.what = selected->label;
  std::vector<const Node*> welded = ring;
  welded.insert(welded.end(), forks.begin(), forks.end());  // (2.6.x roads)
  for (const Node* r : welded) {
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
        // (2.6.x roads: 222 on a splitter island's nose, near its fork)
        bool nose = false;
        for (const Node* x : forks) nose = nose || std::hypot(p.x - x->x, p.z - x->z) < 9;
        for (const std::string& plate : p.s) round = round || (nose && plate.substr(0, plate.find(':')) == "222");
        if (!round) continue;
        const Thing post = signThing(tile, k, w.patches);
        if (!post.editable()) continue;
        Json rest = Json::makeArray();
        for (const std::string& plate : p.s) {
          const std::string base = plate.substr(0, plate.find(':'));
          if (base != "215" && base != "205" && base != "222") rest.push(Json(plate));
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
