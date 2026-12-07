// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The 2.3.0 leftovers of the road editor (docs/EDITOR.md 5.5; lane A): the changes of Editor for turn lanes, the
 * control of a junction, and a change over a stretch of a road – each one step of ordinary operations (editor/tools/
 * turns.h says what they write), made anew in the world as any change of a road or a junction is.
 */
#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "editor/editor.h"
#include "editor/tools/junction.h"
#include "editor/tools/turns.h"
#include "patch/format.h"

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
    out.push(std::move(j));
  }
  return out;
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
  patch::Ref target = roadRef(*e);
  const patch::Ref whole = target;
  // (the far cut first: the road keeps the part before it, and the near cut is on that part)
  if (cut1) {
    patch::Op o;
    o.op = "split";
    o.id = session.newThingId();
    o.t = whole;
    o.v = one("s", Json(s1));
    s.ops.push_back(std::move(o));
  }
  if (cut0) {
    patch::Op o;
    o.op = "split";
    o.id = session.newThingId();
    o.t = whole;
    o.v = one("s", Json(s0));
    target = patch::Ref();
    target.k = "edge";
    target.p = session.id + ":" + o.id;
    s.ops.push_back(std::move(o));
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
