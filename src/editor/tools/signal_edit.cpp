// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's side of traffic lights (docs/EDITOR.md 5.6; lane C, S4): a controller selected
 * as a thing, its record changed like any other record – one `set` on the controller per step –
 * and the change put into the world at once: the controller's record is read from its chunk's
 * file, every patch applied to it (the applier, as at load time), the world's copy replaced
 * (MapLoader::edit) and the host told, so that the running lights read their programme again.
 */
#include "editor/editor.h"

#include <algorithm>
#include <cmath>
#include <functional>

#include "editor/tools/signal.h"
#include "spatial/grid.h"
#include "world/worldjson.h"

namespace fs::ed {

bool Editor::selectSignal(int controller) {
  const World* w = host_.map ? &host_.map->world : nullptr;
  std::optional<Thing> t = w ? signalThing(*w, controller) : std::nullopt;
  if (!t) return false;
  select(std::move(t));
  return true;
}

bool Editor::selectSignalNear(double x, double z, double within) {
  const World* w = host_.map ? &host_.map->world : nullptr;
  return w && selectSignal(signalNear(*w, x, z, within));
}

bool Editor::setMembers(const Json& values, const std::string& label) {
  if (!selected || !selected->editable() || !values.isObject()) return false;
  const Thing t = *selected;
  if ((t.kind == "edge" || t.kind == "signal") && !(host_.map && host_.map->pieces)) return false;
  patch::Op o;
  o.op = "set";
  o.t = t.ref;
  o.v = Json::makeObject();
  o.was = Json::makeObject();
  for (const auto& m : values.object) {
    const Json& was = patch::memberAt(t.record, m.first);
    if (patch::sameValue(was, m.second)) continue;
    o.v.set(m.first, m.second);
    o.was.set(m.first, was);
  }
  if (o.v.object.empty()) return false;
  Step s;
  s.label = label.empty() ? std::string("ed.step.set") : label;
  s.what = t.label;
  s.ops = {o};
  const Json put = o.v;
  commit(std::move(s));
  if (t.kind == "edge" || t.kind == "signal") {
    // (shown at once as it will be: the world follows when the chunk's file has been read)
    for (const auto& m : put.object) patch::setMemberAt(selected->record, m.first, m.second);
  } else {
    reselect(t.ref);
  }
  changed();
  return true;
}

Task<void> Editor::applySignal(patch::Ref ref) {
  std::shared_ptr<bool> alive = alive_;
  if (!host_.map || ref.n < 0) co_return;
  netBusy++;
  // where its record is: in the chunk its place lies in – or, for a few, in that of one of its junctions or a
  // neighbour's (the map's files are cut by the junctions): looked for in that order
  double x = ref.at.size() >= 2 ? ref.at[0] : 0, z = ref.at.size() >= 2 ? ref.at[1] : 0;
  if (const SignalControllerJson* c = host_.map->world.signals[ref.n]) {
    x = c->x;
    z = c->z;
  }
  const int cx = gridIndex(x, CHUNK), cz = gridIndex(z, CHUNK);
  std::vector<std::string> keys = {tileKey(cx, cz)};
  const auto also = [&keys](const std::string& key) {
    if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
  };
  for (const Node* n : host_.map->world.nodes)
    if (n && n->sc == ref.n) also(tileKey(gridIndex(n->x, CHUNK), gridIndex(n->z, CHUNK)));
  for (int dz = -1; dz <= 1; dz++)
    for (int dx = -1; dx <= 1; dx++) also(tileKey(cx + dx, cz + dz));
  bool put = false;
  for (size_t k = 0; k < keys.size() && !put; k++) {
    const std::string key = keys[k];
    std::shared_ptr<const WorldChunkJson> base = co_await chunk(key);
    if (!*alive) co_return;
    if (!base) continue;
    WorldChunkJson patched = *base;
    host_.patches->applyNet(patched, key);
    // (2.3, lane A: as every patch leaves it – lights a patch made are in no chunk's own file)
    bool here = false;
    for (const auto& entry : patched.signals) here = here || entry.first == ref.n;
    if (!here) continue;
    WorldChunkJson change;
    for (auto& entry : patched.signals)
      if (entry.first == ref.n) change.signals.push_back(std::move(entry));
    if (!change.signals.empty()) {
      host_.map->edit(change);
      put = true;
    }
  }
  netBusy--;
  if (put && host_.signalChanged) host_.signalChanged(ref.n);
  if (selected && selected->kind == "signal" && selected->ref.n == ref.n) {
    const std::optional<Thing> now = signalThing(host_.map->world, ref.n);
    if (now) selected = now;
  }
  changed();
}

// --- 2.4 (N5): separate arrow signals per turn ----------------------------------------------------------------------

namespace {

/** a junction's arms as its record writes them, each arm's arrow signals as `turns` says (arm → straight, left, right) */
Json armsWithTurns(const Node& n, const std::function<void(size_t arm, std::vector<int>& tg)>& turns) {
  Json out = Json::makeArray();
  for (size_t i = 0; i < n.arms.size(); i++) {
    const ArmJson a = armRecord(*n.arms[i]);
    Json j = Json::makeObject();
    j.set("e", Json(a.e));
    j.set("r", Json(a.r));
    j.set("g", Json(a.g));
    j.set("sl", Json(std::round(a.sl * 100) / 100));
    std::vector<int> tg = a.tg ? *a.tg : std::vector<int>{-1, -1, -1};
    tg.resize(3, -1);
    if (turns) turns(i, tg);
    if (a.g >= 0 && (tg[0] >= 0 || tg[1] >= 0 || tg[2] >= 0)) {
      Json list = Json::makeArray();
      for (int g : tg) list.push(Json(g));
      j.set("tg", std::move(list));
    }
    out.push(std::move(j));
  }
  return out;
}

Json oneMember(const std::string& key, Json value) {
  Json o = Json::makeObject();
  o.set(key, std::move(value));
  return o;
}

}  // namespace

bool Editor::setTurnSignal(int node, int arm, int turn, bool on, double green) {
  if (!selected || selected->kind != "signal" || !host_.map || !host_.map->pieces || turn < 0 || turn > 2) return false;
  const World& w = host_.map->world;
  const Node* n = node >= 0 ? w.nodes[node] : nullptr;
  const int sc = selected->ref.n;
  if (!n || n->stub || n->sc != sc || sc < 0 || arm < 0 || static_cast<size_t>(arm) >= n->arms.size()) return false;
  const Arm& a = *n->arms[static_cast<size_t>(arm)];
  if (a.lamp < 0 || !a.isApproach || (a.turnLamp[turn] >= 0) == on) return false;
  if (on && !(turnsWithSignal(w, a) & (1 << turn))) return false;
  const Json& record = selected->record;
  const std::vector<Phase> phases = phasesOf(record);
  const int groups = groupsOf(record);
  if (phases.empty() || (record.at("ped").isBool() && record.at("ped").boolean)) return false;
  std::vector<Phase> now;
  int groupsNow = groups;
  int g = -1;
  if (on) {
    g = freeGroup(w, sc, phases, groups);
    now = withTurnGroup(phases, groups, a.lamp, g, green);
    groupsNow = std::max(groups, g + 1);
  } else {
    g = a.turnLamp[turn];
    // (another approach – or another turn – with the same light keeps it)
    bool shared = false;
    for (const Node* m : w.nodes) {
      if (!m || m->sc != sc) continue;
      for (const Arm* b : m->arms) {
        shared = shared || b->lamp == g;
        for (int t = 0; t < 3; t++) shared = shared || (b->turnLamp[t] == g && !(b == &a && t == turn));
      }
    }
    now = shared ? phases : withoutGroup(phases, groups, g);
    if (!shared && g == groups - 1) groupsNow = groups - 1;
  }
  Step s;
  s.label = on ? "ed.step.turnSignal" : "ed.step.turnSignalOff";
  s.what = selected->label;
  patch::Op c;
  c.op = "set";
  c.t = selected->ref;
  c.v = Json::makeObject();
  c.was = Json::makeObject();
  const auto put = [&](const char* key, Json value) {
    const Json& was = patch::memberAt(record, key);
    if (patch::sameValue(was, value)) return;
    c.v.set(key, std::move(value));
    c.was.set(key, was);
  };
  put("phases", phasesJson(now));
  put("groups", Json(groupsNow));
  // (the green-arrow plate: an arrow signal has none – the list, where there is one, as long as the groups)
  if (record.at("ga").isArray()) {
    std::vector<int> ga;
    for (const Json& e : record.at("ga").array) ga.push_back(static_cast<int>(e.asNum()));
    ga.resize(static_cast<size_t>(groupsNow), 0);
    if (on) ga[static_cast<size_t>(g)] = 1;
    Json list = Json::makeArray();
    for (int v : ga) list.push(Json(v));
    put("ga", std::move(list));
  }
  if (!c.v.object.empty()) s.ops.push_back(std::move(c));
  patch::Op o;
  o.op = "set";
  o.t = junctionRef(*n);
  o.v = oneMember("arms", armsWithTurns(*n, [&](size_t i, std::vector<int>& tg) {
    if (i == static_cast<size_t>(arm)) tg[static_cast<size_t>(turn)] = on ? g : -1;
  }));
  o.was = oneMember("arms", armsWithTurns(*n, nullptr));
  s.ops.push_back(std::move(o));
  // (the lights stay selected: `apply` lets go of the selection before it selects them anew)
  const patch::Ref lights = selected->ref;
  return apply(std::move(s), lights);
}

Task<bool> Editor::restoreSignal() {
  std::shared_ptr<bool> alive = alive_;
  if (!selected || selected->kind != "signal" || !host_.map) co_return false;
  const Thing t = *selected;
  const int cx = gridIndex(t.x, CHUNK), cz = gridIndex(t.z, CHUNK);
  std::vector<std::string> keys = {tileKey(cx, cz)};
  for (int dz = -1; dz <= 1; dz++)
    for (int dx = -1; dx <= 1; dx++)
      if (dx != 0 || dz != 0) keys.push_back(tileKey(cx + dx, cz + dz));
  for (const std::string& key : keys) {
    std::shared_ptr<const WorldChunkJson> base = co_await chunk(key);
    if (!*alive || !selected || selected->kind != "signal" || selected->ref.n != t.ref.n) co_return false;
    if (!base) continue;
    for (const auto& entry : base->signals) {
      if (entry.first != t.ref.n) continue;
      // everything the editor can change, as the map's file has it (what the file does not say goes)
      Json file;
      Json::parse(jsonText(entry.second), file);
      Json values = Json::makeObject();
      for (const char* k : {"phases", "off", "ped", "out", "nf", "nt", "ga", "groups"}) values.set(k, file.at(k));
      // (2.4, N5: the arrow signals per turn go with the programme the map's file has – the junctions' arms lose them in the same step)
      std::vector<const Node*> turns;
      for (const Node* n : host_.map->world.nodes) {
        if (!n || n->stub || n->sc != t.ref.n) continue;
        bool any = false;
        for (const Arm* a : n->arms) any = any || a->turnLamps();
        if (any) turns.push_back(n);
      }
      if (turns.empty()) co_return setMembers(values);
      Step s;
      s.label = "ed.step.set";
      s.what = t.label;
      patch::Op c;
      c.op = "set";
      c.t = t.ref;
      c.v = Json::makeObject();
      c.was = Json::makeObject();
      for (const auto& m : values.object) {
        const Json& was = patch::memberAt(t.record, m.first);
        if (patch::sameValue(was, m.second)) continue;
        c.v.set(m.first, m.second);
        c.was.set(m.first, was);
      }
      if (!c.v.object.empty()) s.ops.push_back(std::move(c));
      for (const Node* n : turns) {
        patch::Op o;
        o.op = "set";
        o.t = junctionRef(*n);
        o.v = oneMember("arms", armsWithTurns(*n, [](size_t, std::vector<int>& tg) { tg.assign(3, -1); }));
        o.was = oneMember("arms", armsWithTurns(*n, nullptr));
        s.ops.push_back(std::move(o));
      }
      co_return apply(std::move(s), t.ref);
    }
  }
  co_return false;
}

}  // namespace fs::ed
