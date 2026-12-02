// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/editor.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "core/date.h"
#include "platform/plat.h"
#include "world/grid.h"
#include "world/worldjson.h"

namespace fs::ed {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }

std::string tileOf(double x, double z) { return tileKey(gridIndex(x, TILE), gridIndex(z, TILE)); }

Json object1(const std::string& key, const Json& value) {
  Json j = Json::makeObject();
  j.set(key, value);
  return j;
}

bool listKind(const std::string& k) { return k == "sign" || k == "object" || k == "tree" || k == "parked"; }

}  // namespace

Editor::Editor(EditorHost host)
    : session(host.region, host.map ? host.map->world.json.meta.generated : std::string(), host.map ? host.map->world.json.meta.patched : std::string()), host_(std::move(host)) {
  if (host_.patches) host_.patches->hiding = true;
}

Editor::~Editor() { *alive_ = false; }

// (lane B: what the session hides – "delete for now" – is gone while there is an editor: PatchSet::hiding)

PickWorld Editor::world() const { return PickWorld{host_.tiles, host_.map ? &host_.map->world : nullptr, host_.patches.get()}; }

void Editor::changed() {
  if (onChange) onChange();
}

double Editor::groundAt(double x, double z, double yRef) const {
  double y = host_.ground ? host_.ground(x, z, yRef) : JS_NAN;
  if (!(y == y) && host_.tiles) y = host_.tiles->heightAt(x, z);
  return y;
}

bool Editor::tap(const Vector3& origin, const Vector3& dir) {
  PickFilter f;
  f.signs = layerShown("signs");
  f.objects = layerShown("objects");
  f.trees = layerShown("trees");
  f.roads = layerShown("roads");
  f.buildings = layerShown("buildings");
  f.cars = layerShown("cars");
  // (lane B, until lane A's S2: with `adding` a tap adds the thing to what is selected, or takes it away again)
  if (adding && selected) {
    std::optional<Thing> met = pickThing(origin, dir, world(), f);
    if (!met || !met->editable()) return selected.has_value();
    const auto same = [&](const Thing& t) { return patch::sameThing(t.ref, met->ref); };
    if (same(*selected)) {
      if (!others.empty()) {
        selected = others.back();
        others.pop_back();
      } else selected = std::nullopt;
    } else if (const auto it = std::find_if(others.begin(), others.end(), same); it != others.end()) {
      others.erase(it);
    } else {
      others.push_back(*selected);
      selected = std::move(met);
    }
    changed();
    return selected.has_value();
  }
  others.clear();
  select(pickThing(origin, dir, world(), f));
  return selected.has_value();
}

void Editor::select(std::optional<Thing> thing) {
  selected = std::move(thing);
  changed();
}

void Editor::reselect(const patch::Ref& ref) {
  selected = findThing(ref, world());
}

void Editor::sync() {
  if (!host_.patches) return;
  if (session.empty()) host_.patches->remove(session.id);
  else host_.patches->add(session.doc(false, host_.game), true);
}

void Editor::commit(Step step) {
  const std::vector<patch::Op> ops = step.ops;
  session.push(std::move(step));
  sync();
  regen(ops);
}

void Editor::regen(const std::vector<patch::Op>& ops) {
  std::set<std::string> tiles;
  for (const patch::Op& o : ops) {
    const std::string& kind = !o.t.empty() ? o.t.k : o.k;
    if (listKind(kind)) {
      if (o.t.at.size() >= 2) tiles.insert(tileOf(o.t.at[0], o.t.at[1]));
      if (o.v.isObject() && o.v.at("x").isNumber() && o.v.at("z").isNumber()) tiles.insert(tileOf(o.v.at("x").number, o.v.at("z").number));
    } else if (kind == "edge") {
      netQueue_.push_back(o.t);
    }
  }
  if (host_.tiles)
    for (const std::string& key : tiles) host_.tiles->retile(key);
  if (!netQueue_.empty() && !netRunning_) regenNet().detach();
}

Task<std::shared_ptr<const WorldChunkJson>> Editor::chunk(std::string key) {
  for (const auto& c : chunks_)
    if (c.first == key) co_return c.second;
  std::shared_ptr<bool> alive = alive_;
  std::shared_ptr<MapLoader> map = host_.map;
  std::optional<Bytes> bytes = co_await map->file("w/" + key + ".json.gz");
  if (!*alive || !bytes) co_return nullptr;
  auto parsed = std::make_shared<WorldChunkJson>();
  if (!parseWorldChunkJson(jsonTextOf(*bytes), *parsed)) co_return nullptr;
  if (chunks_.size() >= 3) chunks_.erase(chunks_.begin());
  chunks_.emplace_back(key, parsed);
  co_return parsed;
}

Task<void> Editor::regenNet() {
  std::shared_ptr<bool> alive = alive_;
  netRunning_ = true;
  while (*alive && !netQueue_.empty()) {
    // every road asked about so far, once
    std::vector<int> ids;
    for (const patch::Ref& r : netQueue_)
      if (r.n >= 0 && std::find(ids.begin(), ids.end(), r.n) == ids.end()) ids.push_back(r.n);
    netQueue_.clear();
    netBusy++;
    World& world = host_.map->world;
    WorldChunkJson put;
    // the chunks these roads are in (a road is in the chunk of each of its ends), each read once
    std::vector<std::string> keys;
    for (int id : ids) {
      const Edge* e = world.edges[id];
      if (!e) continue;
      for (const Node* n : {e->a, e->b}) {
        const std::string key = tileKey(gridIndex(n->x, CHUNK), gridIndex(n->z, CHUNK));
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
      }
    }
    for (const std::string& key : keys) {
      std::shared_ptr<const WorldChunkJson> base = co_await chunk(key);
      if (!*alive) co_return;
      if (!base) continue;
      // the chunk as every patch leaves it – exactly what the loader would add
      WorldChunkJson patched = *base;
      host_.patches->applyNet(patched, key);
      for (int id : ids) {
        const Edge* e = world.edges[id];
        if (!e) continue;
        const auto has = [&](int edge) {
          for (const auto& entry : put.edges)
            if (entry.first == edge) return true;
          return false;
        };
        if (!has(id))
          for (auto& entry : patched.edges)
            if (entry.first == id) put.edges.push_back(std::move(entry));
        for (const Node* n : {e->a, e->b}) {
          bool have = false;
          for (const auto& entry : put.nodes) have = have || entry.first == n->id;
          if (have || n->stub) continue;
          for (auto& entry : patched.nodes)
            if (entry.first == n->id) put.nodes.push_back(std::move(entry));
        }
      }
    }
    if (!put.edges.empty()) {
      host_.map->edit(put);
      if (host_.netChanged) host_.netChanged();
    }
    netBusy--;
    // (the road selected is another object now)
    if (selected && selected->kind == "edge") reselect(patch::Ref(selected->ref));
    changed();
  }
  netRunning_ = false;
}

Task<void> Editor::settled() {
  while (netRunning_ || !netQueue_.empty()) co_await plat::sleep(1);
}

bool Editor::set(const std::string& key, const Json& value) {
  if (!selected || !selected->editable()) return false;
  const Thing t = *selected;
  const Json& was = patch::memberAt(t.record, key);
  if (patch::sameValue(was, value)) return false;
  // (a road is changed through its chunk's file: a map in one piece has none)
  if (t.kind == "edge" && !(host_.map && host_.map->pieces)) return false;
  patch::Op o;
  o.op = "set";
  o.t = t.ref;
  o.v = object1(key, value);
  o.was = object1(key, was);
  Step s;
  s.label = "ed.step.set";
  s.what = t.label;
  s.ops = {o};
  commit(std::move(s));
  if (t.kind == "edge") {
    // (shown at once as it will be: the road itself follows when its chunk has been read)
    patch::setMemberAt(selected->record, key, value);
  } else {
    reselect(t.ref);
  }
  changed();
  return true;
}

bool Editor::moveTo(double x, double z) {
  if (!selected || !selected->editable() || !listKind(selected->kind)) return false;
  const Thing t = *selected;
  x = round2(x);
  z = round2(z);
  if (std::hypot(x - t.x, z - t.z) < 0.01) return false;
  const double y = groundAt(x, z, t.y);
  Step s;
  s.label = "ed.step.move";
  s.what = t.label;
  patch::Ref after = t.ref;
  if (tileOf(x, z) == tileOf(t.x, t.z)) {
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = Json::makeObject();
    o.v.set("x", Json(x));
    o.v.set("z", Json(z));
    o.was = Json::makeObject();
    o.was.set("x", t.record.at("x"));
    o.was.set("z", t.record.at("z"));
    if (y == y) {
      o.v.set("y", Json(round2(y)));
      o.was.set("y", t.record.at("y"));
    }
    s.ops = {o};
  } else {
    // into another tile: gone from this one, new in that one
    patch::Op del;
    del.op = "del";
    del.t = t.ref;
    patch::Op add;
    add.op = "add";
    add.id = session.newThingId();
    add.k = t.kind;
    add.v = t.record;
    add.v.set("x", Json(x));
    add.v.set("z", Json(z));
    if (y == y) add.v.set("y", Json(round2(y)));
    s.ops = {del, add};
    after = session.madeRef(t.kind, add.id);
  }
  commit(std::move(s));
  reselect(after);
  changed();
  return true;
}

bool Editor::remove() {
  if (!selected || !selected->editable() || !listKind(selected->kind)) return false;
  patch::Op o;
  o.op = "del";
  o.t = selected->ref;
  Step s;
  s.label = "ed.step.delete";
  s.what = selected->label;
  s.ops = {o};
  commit(std::move(s));
  selected = std::nullopt;
  changed();
  return true;
}

bool Editor::add(const std::string& kind, double x, double z, Json v) {
  if (!listKind(kind)) return false;
  x = round2(x);
  z = round2(z);
  if (!v.isObject()) v = Json::makeObject();
  // (the usual ones where nothing is said: a sign that warns, a street lamp, a tree of ten metres)
  if (kind == "sign") {
    if (!v.has("s")) {
      Json plates = Json::makeArray();
      plates.push(Json("101"));
      v.set("s", std::move(plates));
    }
    if (!v.has("h")) v.set("h", Json(2.2));
    if (!v.has("yaw")) v.set("yaw", Json(0));
  } else if (kind == "object") {
    if (!v.has("k")) v.set("k", Json("lamp"));
  } else if (kind == "parked") {
    // (lane B: a saloon in silver, looking north)
    if (!v.has("model")) v.set("model", Json(1));
    if (!v.has("colour")) v.set("colour", Json(4));
    if (!v.has("yaw")) v.set("yaw", Json(0));
  } else {
    if (!v.has("h")) v.set("h", Json(10));
    if (!v.has("kind")) v.set("kind", Json(0));
  }
  v.set("x", Json(x));
  v.set("z", Json(z));
  const double y = groundAt(x, z, v.at("y").isNumber() ? v.at("y").number : JS_NAN);
  if (y == y) v.set("y", Json(round2(y)));
  patch::Op o;
  o.op = "add";
  o.id = session.newThingId();
  o.k = kind;
  o.v = std::move(v);
  Step s;
  s.label = "ed.step.add";
  s.what = kind == "object" ? "object:" + o.v.at("k").asStr() : kind;
  s.ops = {o};
  const patch::Ref made = session.madeRef(kind, o.id);
  commit(std::move(s));
  reselect(made);
  changed();
  return true;
}

bool Editor::duplicate() {
  if (!selected || !listKind(selected->kind)) return false;
  Json v = selected->record;
  v.object.erase("y");
  return add(selected->kind, selected->x + 3, selected->z + 3, std::move(v));
}

// --- lane B ---
std::vector<Thing> Editor::all() const {
  std::vector<Thing> out;
  if (selected) out.push_back(*selected);
  out.insert(out.end(), others.begin(), others.end());
  return out;
}

bool Editor::apply(Step step, const patch::Ref& select) {
  if (step.ops.empty()) return false;
  for (const patch::Op& o : step.ops)
    if (o.t.k == "edge" && !(host_.map && host_.map->pieces)) return false;
  const std::optional<patch::Ref> was = selected && selected->editable() ? std::optional<patch::Ref>(selected->ref) : std::nullopt;
  commit(std::move(step));
  if (!select.empty()) {
    selected = std::nullopt;
    reselect(select);
  } else if (was) {
    selected = std::nullopt;
    reselect(*was);
  }
  changed();
  return true;
}
// --- end lane B ---

bool Editor::undo() {
  const Step* step = session.undo();
  if (!step) return false;
  const std::vector<patch::Op> ops = step->ops;
  const std::optional<patch::Ref> was = selected && selected->editable() ? std::optional<patch::Ref>(selected->ref) : std::nullopt;
  sync();
  regen(ops);
  // (what was selected, as it is now – or the thing the step was about, if that is back)
  selected = std::nullopt;
  if (was) reselect(*was);
  if (!selected)
    for (const patch::Op& o : ops)
      if (!selected && !o.t.empty()) reselect(o.t);
  changed();
  return true;
}

bool Editor::redo() {
  const Step* step = session.redo();
  if (!step) return false;
  const std::vector<patch::Op> ops = step->ops;
  const std::optional<patch::Ref> was = selected && selected->editable() ? std::optional<patch::Ref>(selected->ref) : std::nullopt;
  sync();
  regen(ops);
  selected = std::nullopt;
  if (was) reselect(*was);
  changed();
  return true;
}

bool Editor::layerShown(const std::string& id) const {
  const auto it = hidden_.find(id);
  return it == hidden_.end() || !it->second;
}

void Editor::showLayer(const std::string& id, bool on) {
  hidden_[id] = !on;
  if (host_.showLayer) host_.showLayer(id, on);
  // (what is hidden is not selected)
  if (!on && selected) {
    const std::string& k = selected->kind;
    const std::string layer = k == "sign" ? "signs" : k == "object" ? "objects" : k == "tree" ? "trees" : k == "parked" ? "cars" : k == "edge" ? "roads" : k == "building" ? "buildings" : "";
    if (layer == id) selected = std::nullopt;
  }
  changed();
}

std::optional<Finished> Editor::finish(const std::string& title) {
  if (session.empty()) return std::nullopt;
  const DateFields now = plat::localFields(plat::dateMs());
  char day[16];
  std::snprintf(day, sizeof day, "%04d%02d%02d", now.year, now.month + 1, now.date);
  session.title = !title.empty() ? title : std::string("Edit ") + day;
  Finished f;
  f.doc = session.doc(true, host_.game);
  f.file = patch::patchFile(*f.doc);
  f.fileName = "fahrsim-" + (host_.region.empty() ? std::string("map") : host_.region) + "-" + day + "-" + f.doc->id.substr(2, 6) + patch::patchFileEnding(*f.doc);
  if (host_.store) f.stored = host_.store->put(*f.doc, host_.region);
  f.saved = plat::saveFile(f.fileName, f.doc->sections.empty() ? "application/json" : "application/octet-stream", f.file);
  // from now on it is one of the player's patches like the others (the same id: it takes the session's place)
  if (host_.patches) host_.patches->add(f.doc, true);
  Session::forget();
  session = Session(host_.region, session.generated, session.patched);
  changed();
  return f;
}

bool Editor::restore() {
  if (!session.restore() || session.empty()) return !session.empty();
  sync();
  changed();
  return true;
}

}  // namespace fs::ed
