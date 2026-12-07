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

#include "editor/tools/signal.h"
#include "world/grid.h"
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
      for (const char* k : {"phases", "off", "ped", "out", "nf", "nt", "ga"}) values.set(k, file.at(k));
      co_return setMembers(values);
    }
  }
  co_return false;
}

}  // namespace fs::ed
