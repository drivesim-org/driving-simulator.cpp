// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/editor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>

#include "core/date.h"
#include "editor/tools/road.h"
#include "editor/tools/buslane.h"
#include "core/geom.h"
#include "editor/tools/area.h"
#include "editor/tools/attach.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/signal.h"
#include "patch/treemodel.h"  // (2.6.13 lane trees)
#include "platform/plat.h"
#include "spatial/grid.h"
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
  watchTiles();
  if (host_.patches) host_.patches->hiding = true;
  // (lane F, B3: the Collision layer – the lines of what collides – is shown when it is asked for)
  hidden_["collision"] = true;
}

Editor::~Editor() { *alive_ = false; }

void Editor::roadsCame(const WorldChange& came) {
  if (!host_.tiles || !host_.patches || !host_.map || host_.patches->netBase.empty()) return;
  // (what comes while the editor changes roads itself is its own doing: made anew there)
  if (roads_ && roads_->editing) return;
  std::vector<int> ids;
  // (lane A, R2: a road a patch made is one whose picture changed, too)
  const int made = host_.patches->firstEdge;
  const auto patched = [&](const Edge& e) {
    if ((host_.patches->netBase.count(e.id) || (made >= 0 && e.id >= made)) && std::find(ids.begin(), ids.end(), e.id) == ids.end()) ids.push_back(e.id);
  };
  for (const Edge* e : came.edges) patched(*e);
  // (a junction that is whole now: the patched roads at it can be meshed)
  for (const Node* n : came.nodes)
    for (const Arm* arm : n->arms) patched(*arm->edge);
  // (lane H, N7: a road where no tile is loaded is made anew when one of its tiles comes – not all of a town at once)
  std::erase_if(ids, [&](int id) {
    const Edge* e = host_.map->world.edges[id];
    if (!e || inPicture(*e)) return false;
    pictureLater_.insert(id);
    return true;
  });
  pictureOf(ids);
}

void Editor::pictureOf(const std::vector<int>& ids) {
  if (ids.empty() || !host_.patches || !host_.map) return;
  if (!roads_) makeRoads();
  // (lane A, R2: the roads patches took away at the junctions of these – what the tiles show of them is masked)
  if (!host_.patches->netGone.empty()) {
    std::set<int> ends;
    for (int id : ids)
      if (const Edge* e = host_.map->world.edges[id]) {
        ends.insert(e->a->id);
        ends.insert(e->b->id);
      }
    for (const auto& [id, was] : host_.patches->netGone)
      if (!host_.map->world.edges[id] && (ends.count(was.a) || ends.count(was.b))) roads_->gone(id, was);
  }
  roads_->adopt(ids, host_.patches->netBase);
  roads_->cover(ids);  // (lane A, R2: and where they lie now)
  roads_->after();
  maskBakedTiles();
}

void Editor::watchTiles() {
  if (!host_.tiles) return;
  // R1: a tile that comes (again) gets its part of the roads made anew
  std::shared_ptr<bool> alive = alive_;
  host_.tiles->onTile([this, alive](LoadedTile& tile, bool loaded) {
    if (*alive && loaded && roads_) roads_->tileCame(tile.key);
    // (lane H, N7: roads whose picture waited for this tile – made anew now, before anybody looks at it)
    if (*alive && loaded && !pictureLater_.empty()) pictureCame(tile.key);
    // (lane B: the buildings and the paint a patch takes away – after the roads' own mask of the paint)
    if (*alive && loaded && host_.patches) maskBaked(*host_.tiles, *host_.patches, tile, roads_.get());
  });
}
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
  std::optional<Thing> hit = pickThing(origin, dir, world(), f);
  if (adding && selected) {
    // with `adding` a tap adds the thing to what is selected, or takes it away again (what cannot be changed adds nothing)
    if (!hit || !hit->editable()) return selected.has_value();
    const auto same = [&](const Thing& t) { return patch::sameThing(t.ref, hit->ref); };
    if (same(*selected)) {
      if (!others.empty()) {
        selected = others.back();
        others.pop_back();
      } else {
        selected = std::nullopt;
      }
    } else if (const auto it = std::find_if(others.begin(), others.end(), same); it != others.end()) {
      others.erase(it);
    } else {
      others.push_back(*selected);
      selected = std::move(hit);
    }
    changed();
    return selected.has_value();
  }
  others.clear();
  // (lane C, S7: a tap onto the bare ground inside an area means the area)
  const std::optional<std::array<double, 2>> ground = hit && hit->kind == "ground" ? std::optional<std::array<double, 2>>({hit->x, hit->z}) : std::nullopt;
  const std::optional<Thing> met = hit;  // (lane B, R4)
  select(std::move(hit));
  if (ground) {
    const std::string area = areaAt((*ground)[0], (*ground)[1]);
    if (!area.empty()) selectArea(area);
  }
  if (met) tappedR4(*met);  // (lane B, R4: a path of the ground, a car of a parking area)
  // (lane C, S4: a tap into the middle of a junction with lights – or onto a crossing with a light – means the lights)
  if (selected && (selected->kind == "edge" || selected->kind == "node") && host_.map) {
    const int controller = signalNear(host_.map->world, selected->x, selected->z, 8);
    if (controller >= 0) selectSignal(controller);
  }
  return selected.has_value();
}

void Editor::select(std::optional<Thing> thing) {
  selected = std::move(thing);
  // (nothing selected: nothing beside it either; a tool that selects several sets `others` first)
  if (!selected) others.clear();
  changed();
}

void Editor::reselect(const patch::Ref& ref) {
  // (lane C, S4: a signal controller is found by its number)
  if (ref.k == "signal") {
    selected = host_.map ? signalThing(host_.map->world, ref.n) : std::nullopt;
    return;
  }
  // (lane C, S7: an area by the patch that made it)
  if (ref.k == "area") {
    selected = std::nullopt;
    for (const patch::AreaRule& a : areas())
      if (a.p == ref.p) selected = areaThing(a);
    if (selected) {
      const double y = groundAt(selected->x, selected->z, JS_NAN);
      selected->y = y == y ? y : 0;
    }
    return;
  }
  // (2.4, lane t: a piece of track, a stop, a line – patch/transit.h)
  if ((ref.k == "rail" || ref.k == "stop" || ref.k == "line" || ref.k == "busline" /* 2.5.0, lane z */) && host_.findMore) {
    selected = host_.findMore(ref);
    return;
  }
  selected = findThing(ref, world());
}

void Editor::reselectOthers() {
  std::vector<Thing> found;
  for (const Thing& t : others) {
    std::optional<Thing> now = findThing(t.ref, world());
    if (now) found.push_back(std::move(*now));
  }
  others = std::move(found);
}

std::vector<Thing> Editor::all() const {
  std::vector<Thing> out;
  if (!selected) return out;
  out.push_back(*selected);
  out.insert(out.end(), others.begin(), others.end());
  return out;
}

Json Editor::common(const std::string& key) const {
  if (!selected) return Json();
  const Json first = patch::memberAt(selected->record, key);
  for (const Thing& t : others)
    if (!patch::sameValue(patch::memberAt(t.record, key), first)) return Json();
  return first;
}

int Editor::selectConnected(bool street) {
  if (!selected || selected->kind != "edge" || !host_.map) return 0;
  const World& w = host_.map->world;
  int added = 0;
  // (from every road selected so far)
  const std::vector<Thing> from = all();
  for (const Thing& t : from) {
    const Edge* e = t.ref.n >= 0 ? w.edges[t.ref.n] : nullptr;
    if (!e) continue;
    for (const Edge* more : connectedRoads(*e, street)) {
      bool have = false;
      for (const Thing& s : all()) have = have || s.ref.n == more->id;
      if (have) continue;
      PolySample s;
      samplePolyline(more->pl, more->len / 2, s);
      others.push_back(edgeThing(*more, s.x, s.y, s.z));
      added++;
    }
  }
  if (added) changed();
  return added;
}

void Editor::sync() {
  if (!host_.patches) return;
  if (!session.empty()) {
    host_.patches->add(session.doc(false, host_.game), true);
    return;
  }
  // (lane C: a stored patch that was opened again and whose steps are all undone applies as it is kept)
  const patch::StoredPatch* kept = host_.store ? host_.store->byId(session.id) : nullptr;
  std::shared_ptr<patch::PatchDoc> doc = kept && kept->on && kept->region == host_.region ? host_.store->get(session.id) : nullptr;
  if (doc) host_.patches->add(std::move(doc), true);
  else host_.patches->remove(session.id);
}

void Editor::commit(Step step) {
  // (lane C, S6: made over a picture from the air – the operations name it, the patch lists it; a `del` traces nothing)
  if (tracing) {
    const std::vector<TraceSource> from = tracing();
    if (!from.empty()) {
      bool named = false;
      for (patch::Op& o : step.ops)
        if (o.src.empty() && o.op != "del" && o.op != "hide") {
          o.src = from[0].id;
          named = true;
        }
      if (named)
        for (const TraceSource& s : from) session.addSource(s.id, s.name, s.licence, s.derive);
    }
  }
  // (lane B, R4: a tool's own operations in this step)
  if (nextStep) {
    const std::function<void(Step&)> more = std::move(nextStep);
    nextStep = nullptr;
    more(step);
  }
  const std::vector<patch::Op> ops = step.ops;
  session.push(std::move(step));
  sync();
  regen(ops);
  // --- 2.6 lane p: what is fixed to the things changed goes with them – in the same step (undone with it) ---
  if (followers && session.cursor > 0) {
    std::vector<patch::Op> more = followers(ops);
    if (!more.empty()) {
      Step& made = session.steps[session.cursor - 1];
      made.ops.insert(made.ops.end(), more.begin(), more.end());
      session.save();
      sync();
      regen(more);
    }
  }
  // --- 2.6 lane p: end ---
}

void Editor::regen(const std::vector<patch::Op>& ops) {
  std::set<std::string> tiles;
  // (lane B) the tiles whose baked picture an operation changes: a building or paint hidden, deleted, brought back
  std::set<std::string> baked;
  for (const patch::Op& o : ops) {
    const std::string& kind = !o.t.empty() ? o.t.k : o.k;
    // --- lane A (R2): a change of the network's structure – the roads and junctions round it are made anew too ---
    {
      const bool moves = o.op == "set" && kind == "node" && o.v.isObject() && (o.v.at("x").isNumber() || o.v.at("z").isNumber());
      const bool structure = moves || (kind == "edge" && (o.op == "del" || o.op == "geom" || o.op == "split" || o.op == "add")) || (kind == "node" && (o.op == "join" || o.op == "weld"));
      if (structure) {
        netWide_ = true;
        netShows_ = true;
        if (!o.t.empty()) netWideRefs_.push_back(o.t);
        const auto place = [this](const std::vector<double>& at, size_t i) {
          if (i + 1 < at.size()) netPlaces_.push_back({at[i], at[i + 1]});
        };
        for (size_t i = 0; i + 1 < o.t.at.size(); i += 2) place(o.t.at, i);
        if (o.op == "weld") {
          const patch::Ref into = patch::refFromJson(o.v.at("into"));
          netWideRefs_.push_back(into);
          place(into.at, 0);
        }
        // (what the operation makes, by the patch's name for it)
        const std::string made = session.id + ":" + o.id;
        if (o.op == "split" || o.op == "add") {
          patch::Ref r;
          r.k = "edge";
          r.p = made;
          netWideRefs_.push_back(r);
          r.k = "node";
          if (o.op == "split") netWideRefs_.push_back(r);
          for (const char* end : {".a", ".b"}) {
            r.p = made + end;
            if (o.op == "add") netWideRefs_.push_back(r);
          }
        }
        if (o.op == "add" && o.v.at("p").isArray() && o.v.at("p").array.size() >= 6) {
          const std::vector<Json>& p = o.v.at("p").array;
          netPlaces_.push_back({p[0].asNum(), p[2].asNum()});
          netPlaces_.push_back({p[p.size() - 3].asNum(), p[p.size() - 1].asNum()});
        }
        if (moves) netPlaces_.push_back({o.v.at("x").isNumber() ? o.v.at("x").number : o.t.at.size() >= 2 ? o.t.at[0] : 0, o.v.at("z").isNumber() ? o.v.at("z").number : o.t.at.size() >= 2 ? o.t.at[1] : 0});
        continue;
      }
    }
    // --- lane A (R2): end ---
    // --- lane H (N7): a world rule came or went – every road it may reach is made anew (editor/tools/rules_edit.cpp) ---
    if (o.op == "rule" || (o.op == "del" && kind == "rule")) {
      ruleCameOrWent(o, tiles);
      continue;
    }
    // --- lane H: end ---
    // --- lane C (R3): a junction's record changed (its arms' roles, stop lines, corners): it comes with the roads of its arms ---
    if (kind == "node" && o.op == "set" && host_.map) {
      const World& w = host_.map->world;
      const Node* n = o.t.n >= 0 ? w.nodes[o.t.n] : nullptr;
      if (n && !n->stub)
        for (const Arm* a : n->arms) {
          patch::Ref r;
          r.k = "edge";
          r.n = a->edge->id;
          netQueue_.push_back(r);
        }
      netShows_ = true;
      continue;
    }
    // --- lane C (R3): end ---
    // (lane C, R5: a tile's heights – the tile is made anew: its terrain, and what stands on its ground)
    if (o.op == "raster" && !o.t.tile.empty()) {
      tiles.insert(o.t.tile);
      continue;
    }
    if (bakedKind(kind))
      // (lane B, B1: a new building is listed in the tile its record names)
      for (const std::string& key : o.op == "add" && o.v.at("tile").isString() ? std::vector<std::string>{o.v.at("tile").str} : bakedTiles(o.t)) {
        baked.insert(key);
        // (a building deleted for good – or back again – is another outline for the collisions: the tile is told anew)
        // (B1: one made anew – or new – has a new outline too)
        if ((o.op == "del" || o.op == "set" || o.op == "add") && kind == "building") tiles.insert(key);
      }
    // (lane F, B3: a collision shape, a wall's collision – the tile is told anew: the collisions are made with it)
    if (kind == "collider" || kind == "wall") {
      if (!o.t.tile.empty()) tiles.insert(o.t.tile);
      if (o.t.at.size() >= 2) tiles.insert(tileOf(o.t.at[0], o.t.at[1]));
      if (o.v.isObject() && o.v.at("x").isNumber() && o.v.at("z").isNumber()) tiles.insert(tileOf(o.v.at("x").number, o.v.at("z").number));
    }
    // --- 2.6 lane g --- (a filling, or one taken away: every tile its outline reaches into – patch/fillset.h; a `del` names the outline's corners in its ref)
    if (o.op == "fill" || kind == "fill") {
      const std::vector<double>& ring = o.op == "fill" ? o.p : o.t.at;
      double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
      for (size_t i = 0; i + 1 < ring.size(); i += 2) {
        x0 = std::min(x0, ring[i]);
        x1 = std::max(x1, ring[i]);
        z0 = std::min(z0, ring[i + 1]);
        z1 = std::max(z1, ring[i + 1]);
      }
      if (x1 >= x0 && (x1 - x0) * (z1 - z0) < 64.0 * TILE * TILE)
        for (int ix = gridIndex(x0, TILE); ix <= gridIndex(x1, TILE); ix++)
          for (int iz = gridIndex(z0, TILE); iz <= gridIndex(z1, TILE); iz++) tiles.insert(tileKey(ix, iz));
      continue;
    }
    // --- 2.6 lane g: end ---
    if (listKind(kind)) {
      if (o.t.at.size() >= 2) tiles.insert(tileOf(o.t.at[0], o.t.at[1]));
      if (o.v.isObject() && o.v.at("x").isNumber() && o.v.at("z").isNumber()) tiles.insert(tileOf(o.v.at("x").number, o.v.at("z").number));
    } else if (kind == "edge") {
      netQueue_.push_back(o.t);
      if (o.v.isObject())
        for (const auto& m : o.v.object) netShows_ = netShows_ || roadMemberShows(m.first);
    } else if (kind == "signal") {
      // (lane C, S4)
      applySignal(o.t).detach();
    }
    // (lane C, S7) game content: a station's prices are on its price sign – its model is made anew with its tile;
    // a road-works site is the business of the road it lies on
    if (kind == "price" || kind == "works") {
      double px = JS_NAN, pz = JS_NAN;
      if (o.op == "content" && o.v.isObject()) {
        px = o.v.at("x").asNum();
        pz = o.v.at("z").asNum();
      } else if (o.t.at.size() >= 2) {
        px = o.t.at[0];
        pz = o.t.at[1];
      }
      if (px == px && pz == pz) {
        if (kind == "price") tiles.insert(tileOf(px, pz));
        // --- 2.6.x lane editor: a price sign moved into another tile – that tile is made anew too ---
        if (kind == "price" && o.op == "content" && o.v.at("sign").isArray() && o.v.at("sign").array.size() == 3) {
          const double sx = o.v.at("sign").array[0].asNum(), sz = o.v.at("sign").array[1].asNum();
          if (sx == sx && sz == sz) tiles.insert(tileOf(sx, sz));
        }
        // --- 2.6.x lane editor: end ---
        else queueRoadAt(px, pz);
      }
    }
    // (lane C, S7) an area made, or taken away: the roads its rules reach, and the tiles it takes trees from
    if (o.op == "area" || (o.op == "del" && kind == "area")) {
      std::vector<double> ring = o.p;
      Json rule = o.rule;  // (2.6.13 lane trees)
      if (o.op == "del" && host_.patches) {
        // (its outline: the operation that made it is still in its patch)
        const size_t colon = o.t.p.rfind(':');
        const patch::Loaded* l = colon == std::string::npos ? nullptr : host_.patches->byId(o.t.p.substr(0, colon));
        if (l)
          for (const patch::Op& made : l->doc->ops)
            if (made.op == "area" && made.id == o.t.p.substr(colon + 1)) ring = made.p, rule = made.rule;
        if (ring.empty() && o.t.p.rfind(session.id + ":", 0) == 0)
          for (const Step& s : session.steps)
            for (const patch::Op& made : s.ops)
              if (made.op == "area" && session.id + ":" + made.id == o.t.p) ring = made.p, rule = made.rule;
      }
      // --- 2.6.13 lane trees: an area that only makes trees models (patch/treemodel.h) touches no road – its loaded
      //     tiles are made anew, however large it is (the whole map: every tile as it loads) ---
      if (ring.size() >= 6 && patch::onlyTreeRule(rule)) {
        double x0 = ring[0], x1 = ring[0], z0 = ring[1], z1 = ring[1];
        for (size_t i = 0; i + 1 < ring.size(); i += 2) {
          x0 = std::min(x0, ring[i]);
          x1 = std::max(x1, ring[i]);
          z0 = std::min(z0, ring[i + 1]);
          z1 = std::max(z1, ring[i + 1]);
        }
        if (host_.tiles)
          for (const auto& [key, tile] : host_.tiles->tiles) {
            const double half = tile->header.size / 2;
            if (tile->header.cx + half >= x0 && tile->header.cx - half <= x1 && tile->header.cz + half >= z0 && tile->header.cz - half <= z1) tiles.insert(key);
          }
        continue;
      }
      // --- lane trees: end ---
      if (ring.size() >= 6 && host_.map) {
        for (const int id : roadsIn(host_.map->world, ring)) {
          patch::Ref r;
          r.k = "edge";
          r.n = id;
          netQueue_.push_back(std::move(r));
        }
        // (… and the lights in it: an area may say how often they are out of order)
        const World& w = host_.map->world;
        for (size_t i = 0; i < w.signals.size(); i++) {
          const SignalControllerJson* c = w.signals[static_cast<int64_t>(i)];
          if (!c || !pointInRing(c->x, c->z, ring)) continue;
          patch::Ref r;
          r.k = "signal";
          r.n = static_cast<int>(i);
          r.at = {c->x, c->z};
          applySignal(std::move(r)).detach();
        }
        double x0 = ring[0], x1 = ring[0], z0 = ring[1], z1 = ring[1];
        for (size_t i = 0; i + 1 < ring.size(); i += 2) {
          x0 = std::min(x0, ring[i]);
          x1 = std::max(x1, ring[i]);
          z0 = std::min(z0, ring[i + 1]);
          z1 = std::max(z1, ring[i + 1]);
        }
        // (at most a few hundred tiles: a larger area shows on the tiles as they load)
        if ((x1 - x0) / TILE * ((z1 - z0) / TILE) < 400)
          for (int ix = gridIndex(x0, TILE); ix <= gridIndex(x1, TILE); ix++)
            for (int iz = gridIndex(z0, TILE); iz <= gridIndex(z1, TILE); iz++) tiles.insert(tileKey(ix, iz));
      }
    }
  }
  if (host_.tiles)
    for (const std::string& key : tiles) host_.tiles->retile(key);
  if (host_.tiles && host_.patches)
    for (const std::string& key : baked)
      if (const auto it = host_.tiles->tiles.find(key); it != host_.tiles->tiles.end()) {
        if (roads_) roads_->repaint(key);  // (lane A: the roads' paint made anew, too)
        maskBaked(*host_.tiles, *host_.patches, *it->second, roads_.get(), true);
      }
  if ((!netQueue_.empty() || netWide_) && !netRunning_) regenNet().detach();
  // (lane H, N7: what world rules reach – a piece of the map at a time: editor/tools/rules_edit.cpp)
  if (!ruleQueue_.empty() && !ruleRunning_) regenRules().detach();
}

// --- lane B: baked things taken away; operations taken out again ---

void Editor::maskBakedTiles() {
  if (!host_.tiles || !host_.patches) return;
  // (lane A: the roads' paint made anew leaves out what is taken away, too)
  if (roads_)
    for (const std::string& key : roads_->tilesTouched()) roads_->repaint(key);
  for (auto& entry : host_.tiles->tiles) maskBaked(*host_.tiles, *host_.patches, *entry.second, roads_.get());
}

// --- lane A (R1): the regenerator of the roads' picture, told which paint patches take away ---
void Editor::makeRoads() {
  roads_ = std::make_unique<RoadRegen>(host_.tiles, host_.map->world);
  // (lane H, N7: the verges as the world rules have them)
  roads_->verges = [this](const Edge& e) { return ruleVerges(e); };
  roads_->walls = host_.roadWalls;  // (2.4, lane x: the walls of bridges and tunnels made anew, for the collisions)
  // (lane B, R4: the roads and junctions a patch made – their footprints go with them)
  if (host_.patches) {
    roads_->firstEdge = host_.patches->firstEdge;
    roads_->firstNode = host_.patches->firstNode;
  }
  roads_->paintGone = [this](const std::string& key) {
    std::vector<std::array<double, 3>> out;
    if (!host_.tiles || !host_.patches) return out;
    const auto it = host_.tiles->tiles.find(key);
    if (it != host_.tiles->tiles.end()) out = bakedGone(*host_.patches, *it->second).paint;
    return out;
  };
}
// --- lane A: end ---

int Editor::dropOps(const std::string& patchId, const std::function<bool(const patch::Op&)>& which) {
  std::vector<patch::Op> gone;
  const auto take = [&](std::vector<patch::Op>& ops) {
    for (size_t k = 0; k < ops.size();) {
      if (which(ops[k])) {
        gone.push_back(std::move(ops[k]));
        ops.erase(ops.begin() + static_cast<long>(k));
      } else {
        k++;
      }
    }
  };
  if (patchId.empty() || (patchId == session.id && !session.empty())) {
    // the work in progress: out of the steps in force (a step that is empty then is none)
    for (size_t i = 0; i < session.cursor;) {
      take(session.steps[i].ops);
      if (session.steps[i].ops.empty()) {
        session.steps.erase(session.steps.begin() + static_cast<long>(i));
        session.cursor--;
      } else {
        i++;
      }
    }
    if (gone.empty()) return 0;
    session.save();
    sync();
  } else {
    // a finished patch: kept anew without them, and applied so
    const patch::StoredPatch* kept = host_.store ? host_.store->byId(patchId) : nullptr;
    const std::shared_ptr<patch::PatchDoc> doc = kept ? host_.store->get(patchId) : nullptr;
    if (!doc) return 0;
    const std::string region = kept->region;
    take(doc->ops);
    if (gone.empty() || !host_.store->put(*doc, region)) return 0;
    if (host_.patches && host_.patches->byId(patchId)) {
      host_.patches->add(doc, true);
      // (the work in progress applies after every finished patch – it does: `add` puts the patch where it was)
    }
  }
  const std::optional<patch::Ref> was = selected && selected->editable() ? std::optional<patch::Ref>(selected->ref) : std::nullopt;
  regen(gone);
  if (was) {
    selected = std::nullopt;
    reselect(*was);
  }
  reselectOthers();
  changed();
  return static_cast<int>(gone.size());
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
  // (lane H: six – the world rules go through the pieces round the viewer, two or three at a time)
  if (chunks_.size() >= 6) chunks_.erase(chunks_.begin());
  chunks_.emplace_back(key, parsed);
  co_return parsed;
}

Task<void> Editor::regenNet() {
  std::shared_ptr<bool> alive = alive_;
  netRunning_ = true;
  while (*alive && (!netQueue_.empty() || netWide_)) {
    // every road asked about so far, once
    std::vector<int> ids;
    for (const patch::Ref& r : netQueue_)
      if (r.n >= 0 && std::find(ids.begin(), ids.end(), r.n) == ids.end()) ids.push_back(r.n);
    netQueue_.clear();
    const bool shows = netShows_;
    netShows_ = false;
    // (lane A, R2: the structure changed – the roads round it as well: editor/tools/roadnet_edit.cpp)
    if (netWide_) {
      co_await regenWide(std::move(ids), shows);
      if (!*alive) co_return;
      continue;
    }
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
            if (entry.first == n->id) {
              // --- 2.3, lane A: the lights of a junction come with it (a patch may have made them: editor/tools/turns.h) ---
              const int sc = entry.second.sc;
              bool haveSc = sc < 0;
              for (const auto& s : put.signals) haveSc = haveSc || s.first == sc;
              if (!haveSc)
                for (const auto& s : patched.signals)
                  if (s.first == sc) put.signals.push_back(s);
              // --- 2.3, lane A: end ---
              put.nodes.push_back(std::move(entry));
            }
        }
      }
    }
    // (lane H, N7: a road a world rule tapered at a joint in another of these chunks – that chunk's record of it)
    if (!host_.patches->taperLate.empty())
      for (auto& [id, rec] : put.edges)
        if (const auto it = host_.patches->taperLate.find(id); it != host_.patches->taperLate.end()) {
          rec = it->second;
          host_.patches->taperLate.erase(it);
        }
    if (!put.edges.empty()) {
      // R1: what of the tiles' picture these roads are, noted before they change – and made anew after
      if (shows && host_.tiles) {
        if (!roads_) makeRoads();
        roads_->before(ids);
      }
      if (roads_) roads_->editing = true;
      host_.map->edit(put);
      if (roads_) roads_->editing = false;
      // (2.3, lane A: lights that came with their junction run as their record says – new ones, or written anew)
      if (host_.signalChanged)
        for (const auto& sig : put.signals) host_.signalChanged(sig.first);
      if (shows && roads_) {
        roads_->after();
        // (lane B: the paint a patch takes away stays away where the roads were made anew)
        maskBakedTiles();
      }
      if (host_.netChanged) host_.netChanged();
    }
    netBusy--;
    // (the road selected is another object now)
    // (lane C, R3: … and so is the junction selected)
    if (selected && selected->kind == "node") reselect(patch::Ref(selected->ref));
    if (selected && selected->kind == "edge") {
      // (found again with the others; a road that is not there any more leaves the selection)
      reselect(patch::Ref(selected->ref));
      reselectOthers();
      if (!selected && !others.empty()) {
        selected = others.back();
        others.pop_back();
      }
    }
    changed();
  }
  netRunning_ = false;
}

Task<void> Editor::settled() {
  // (2.4, lane x: and the signs of new roads that wait for them)
  while (netRunning_ || !netQueue_.empty() || netWide_ || netBusy > 0 || ruleRunning_ || !ruleQueue_.empty() || signsPending_ > 0) co_await plat::sleep(1);
}

bool Editor::set(const std::string& key, const Json& value) {
  if (!selected || !selected->editable()) return false;
  if (selected->kind == "edge") return setRoads(key, value);
  if (!others.empty()) return setAll(key, value);
  const Thing t = *selected;
  const Json& was = patch::memberAt(t.record, key);
  if (patch::sameValue(was, value)) return false;
  // (lights are changed through their chunk's file: a map in one piece has none)
  if (t.kind == "signal" && !(host_.map && host_.map->pieces)) return false;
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
  if (t.kind == "signal") {
    // (shown at once as it will be: the lights themselves follow when their chunk has been read)
    patch::setMemberAt(selected->record, key, value);
  } else {
    reselect(t.ref);
  }
  changed();
  return true;
}

bool Editor::setAll(const std::string& key, const Json& value) {
  // S2: the same member of every thing selected – one step, one operation each
  Step s;
  s.label = "ed.step.setMany";
  for (const Thing& t : all()) {
    const Json& was = patch::memberAt(t.record, key);
    if (!t.editable() || patch::sameValue(was, value)) continue;
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = object1(key, value);
    o.was = object1(key, was);
    s.ops.push_back(std::move(o));
  }
  if (s.ops.empty()) return false;
  s.what = std::to_string(s.ops.size());
  const patch::Ref first = selected->ref;
  commit(std::move(s));
  reselect(first);
  reselectOthers();
  changed();
  return true;
}

bool Editor::setRoads(const std::string& key, const Json& value) { return changeRoads([&](const Thing& t) { return roadChange(t.record, key, value); }); }

bool Editor::changeRoads(const std::function<Json(const Thing& road)>& by) {
  // (a road is changed through its chunk's file: a map in one piece has none)
  if (!(host_.map && host_.map->pieces) || !selected) return false;
  Step s;
  std::vector<std::pair<int, Json>> changes;
  const std::vector<Thing> roads = all();
  for (const Thing& t : roads) {
    Json change = t.editable() && t.kind == "edge" ? by(t) : Json::makeObject();
    if (!change.isObject()) change = Json::makeObject();
    if (change.object.size() > 0) {
      patch::Op o;
      o.op = "set";
      o.t = t.ref;
      o.was = Json::makeObject();
      for (const auto& m : change.object) o.was.set(m.first, patch::memberAt(t.record, m.first));
      o.v = change;
      s.ops.push_back(std::move(o));
    }
    changes.emplace_back(t.ref.n, std::move(change));
  }
  if (s.ops.empty()) return false;
  // --- lane A (R1): wider or narrower roads move the corners of the junctions at their ends: where the roads that
  // meet there end, and how round the corners are, go into the same step (editor/tools/road.h `junctionCutsFor`) ---
  {
    World& world = host_.map->world;
    const CutChanges cuts = junctionCutsFor(world, changes);
    for (const CutChanges::Of& of : cuts.edges) {
      patch::Op* own = nullptr;
      for (patch::Op& o : s.ops)
        if (o.t.k == "edge" && o.t.n == of.id) own = &o;
      if (!own) {
        const Edge* e = world.edges[of.id];
        if (!e) continue;
        PolySample mid;
        samplePolyline(e->pl, e->len / 2, mid);
        patch::Op o;
        o.op = "set";
        o.t = edgeThing(*e, mid.x, mid.y, mid.z).ref;
        o.v = Json::makeObject();
        o.was = Json::makeObject();
        s.ops.push_back(std::move(o));
        own = &s.ops.back();
      }
      for (const auto& m : of.v.object) own->v.set(m.first, m.second);
      for (const auto& m : of.was.object) own->was.set(m.first, m.second);
    }
    for (const CutChanges::Of& of : cuts.nodes) {
      const Node* n = world.nodes[of.id];
      if (!n) continue;
      patch::Op o;
      o.op = "set";
      o.t.k = "node";
      o.t.n = n->id;
      o.t.osm = {n->osm};
      o.t.at = {round2(n->x), round2(n->z)};
      o.v = of.v;
      o.was = of.was;
      s.ops.push_back(std::move(o));
    }
  }
  // --- lane A: end ---
  // --- 2.4 (lane u): a road whose bus lanes change – the signs at their starts follow (editor/tools/buslane.h) ---
  {
    World& world = host_.map->world;
    for (const auto& [id, change] : changes) {
      const Edge* e = id >= 0 ? world.edges[id] : nullptr;
      if (!e || !change.isObject()) continue;
      const Json* bl = change.object.find("bl");
      const Json* lf = change.object.find("lf");
      const Json* lb = change.object.find("lb");
      if (!bl && !((lf || lb) && e->busLanes)) continue;
      for (patch::Op& sign : busLaneSignOps(*this, *e, bl ? static_cast<int>(bl->asNum()) : e->busLanes, lf ? static_cast<int>(lf->asNum()) : e->lanesF, lb ? static_cast<int>(lb->asNum()) : e->lanesB)) {
        if (sign.op == "add") sign.id = session.newThingId();
        s.ops.push_back(std::move(sign));
      }
    }
  }
  // --- lane u: end ---
  s.label = roads.size() > 1 ? "ed.step.setMany" : "ed.step.set";
  s.what = roads.size() > 1 ? std::to_string(s.ops.size()) : selected->label;
  commit(std::move(s));
  // (shown at once as they will be: the roads themselves follow when their chunks have been read)
  const auto show = [&](Thing& t) {
    for (const auto& ch : changes)
      if (ch.first == t.ref.n) roadChanged(t.record, ch.second);
  };
  if (selected) show(*selected);
  for (Thing& t : others) show(t);
  changed();
  return true;
}

bool Editor::moveTo(double x, double z) {
  // (lane B, B1: a building is moved by its outline – editor/tools/building.h)
  if (selected && selected->kind == "building" && selected->editable()) return moveBuilding(*this, round2(x) - selected->x, round2(z) - selected->z);
  // (lane C, R3: a junction – the ends of its roads go with it)
  if (selected && selected->kind == "node" && selected->editable()) return moveJunction(x, z);
  if (!selected || !selected->editable() || !listKind(selected->kind)) return false;
  const Thing t = *selected;
  x = round2(x);
  z = round2(z);
  // --- 2.6 lane p: assisted placing – the nearest place that keeps its distance from the others ---
  if (placeAssist) {
    Json rec = t.record;
    rec.set("x", Json(x));
    rec.set("z", Json(z));
    if (!placeAssist(t.kind, rec, t.ref)) return false;
    x = round2(rec.at("x").asNum());
    z = round2(rec.at("z").asNum());
  }
  // --- 2.6 lane p: end ---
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
  leavingWall(*this, *selected);  // (2.6 lane p: the house's own window behind a thing fixed to its wall is drawn again)
  commit(std::move(s));
  selected = std::nullopt;
  others.clear();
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
  // --- 2.6 lane p: assisted placing ---
  if (placeAssist) {
    if (!placeAssist(kind, v, patch::Ref())) return false;
    x = round2(v.at("x").asNum());
    z = round2(v.at("z").asNum());
    v.set("x", Json(x));
    v.set("z", Json(z));
  }
  // --- 2.6 lane p: end ---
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

// --- 2.6 lane p: placing in 3D ---
bool Editor::addAt(const std::string& kind, double x, double z, Json v, bool assist) {
  if (assist || !placeAssist) return add(kind, x, z, std::move(v));
  // (where it says, whatever stands there: the assistant is asked nothing this once)
  auto keep = std::move(placeAssist);
  placeAssist = nullptr;
  const bool ok = add(kind, x, z, std::move(v));
  placeAssist = std::move(keep);
  return ok;
}

bool Editor::place(const Json& v, const std::string& label, bool assist) {
  if (!selected || !selected->editable() || !listKind(selected->kind) || !v.isObject()) return false;
  const Thing t = *selected;
  const auto rounded = [](const std::string& key, const Json& value) {
    if (!value.isNumber()) return value;
    if (key == "x" || key == "z") return Json(std::round(value.number * 100) / 100);
    if (key == "yaw" || key == "pitch" || key == "roll") return Json(std::round(value.number * 10000) / 10000);
    return Json(std::round(value.number * 1000) / 1000);
  };
  Json rec = t.record;
  Json set = Json::makeObject(), was = Json::makeObject();
  const auto put = [&](const std::string& key, const Json& value) {
    const Json val = rounded(key, value);
    if (val.stringify() == rec.at(key).stringify()) return;
    // (back to what it was before this call: no change of that member)
    if (!was.has(key)) was.set(key, rec.at(key));
    set.set(key, val);
    if (val.isNull()) rec.object.erase(key);
    else rec.set(key, val);
  };
  for (const auto& m : v.object) {
    const std::string key(m.first);
    if (key == "y" || key == "k" || key == "a") continue;
    const bool plain = key == "x" || key == "z" || (key == "yaw" && t.kind != "tree");
    if (!plain && t.kind != "object") continue;
    put(key, m.second);
  }
  if (assist && placeAssist) {
    Json asked = rec;
    if (!placeAssist(t.kind, asked, t.ref)) return false;
    for (const char* key : {"x", "z", "dy"})
      if (asked.at(key).isNumber()) put(key, asked.at(key));
  }
  // (members put and put back)
  std::vector<std::string> same;
  for (const auto& m : set.object)
    if (m.second.stringify() == was.at(m.first).stringify()) same.push_back(std::string(m.first));
  for (const std::string& key : same) {
    set.object.erase(key);
    was.object.erase(key);
  }
  if (set.object.empty()) return false;
  const double x = rec.at("x").asNum(), z = rec.at("z").asNum();
  const bool moved = set.has("x") || set.has("z");
  Step s;
  s.label = label;
  s.what = t.label;
  patch::Ref after = t.ref;
  if (moved) {
    const double y = groundAt(x, z, t.y);
    if (y == y) {
      rec.set("y", Json(round2(y)));
      if (rec.at("y").stringify() != t.record.at("y").stringify()) {
        set.set("y", rec.at("y"));
        was.set("y", t.record.at("y"));
      }
    }
  }
  // (2.6 lane p: a thing fixed to a wall that leaves its place there – moved on it, taken off it: the window it hid is drawn again)
  if (set.has("on")) leavingWall(*this, t);
  if (!moved || tileOf(x, z) == tileOf(t.x, t.z)) {
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = std::move(set);
    o.was = std::move(was);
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
    add.v = rec;
    s.ops = {del, add};
    after = session.madeRef(t.kind, add.id);
  }
  commit(std::move(s));
  reselect(after);
  changed();
  return true;
}
// --- 2.6 lane p: end ---

// --- lane B ---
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
  reselectOthers();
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
  reselectOthers();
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
    if (layer == id) {
      selected = std::nullopt;
      others.clear();
    }
  }
  changed();
}

std::optional<Finished> Editor::finish(const std::string& title, bool download) {
  if (session.empty()) return std::nullopt;
  const DateFields now = plat::localFields(plat::dateMs());
  char day[16];
  std::snprintf(day, sizeof day, "%04d%02d%02d", now.year, now.month + 1, now.date);
  session.title = !title.empty() ? title : !session.title.empty() ? session.title : std::string("Edit ") + day;
  Finished f;
  f.doc = session.doc(true, host_.game);
  if (host_.author) f.doc->author = host_.author();
  f.file = patch::patchFile(*f.doc);
  f.fileName = "fahrsim-" + (host_.region.empty() ? std::string("map") : host_.region) + "-" + day + "-" + f.doc->id.substr(2, 6) + patch::patchFileEnding(*f.doc);
  if (host_.store) f.stored = host_.store->put(*f.doc, host_.region);
  if (download) f.saved = plat::saveFile(f.fileName, patch::patchFileEnding(*f.doc) == ".fspatch.json" ? "application/json" : "application/octet-stream", f.file);
  // from now on it is one of the player's patches like the others (the same id: it takes the session's place)
  if (host_.patches) {
    // (lane C: the world stays as it is – the session's operations are in force already –, and what the applier said
    // of them goes over to the finished patch's, thing by thing, for the patch manager)
    std::vector<std::pair<patch::Op, patch::OpState>> said;
    if (const patch::Loaded* was = host_.patches->byId(session.id))
      for (size_t i = 0; i < was->report.size() && i < was->doc->ops.size(); i++) said.emplace_back(was->doc->ops[i], was->report[i].state);
    host_.patches->add(f.doc, true);
    for (patch::Loaded& now : host_.patches->patches) {
      if (now.doc != f.doc) continue;
      for (size_t i = 0; i < now.report.size(); i++) {
        const patch::Op& o = now.doc->ops[i];
        patch::OpState state = patch::OpState::Pending;
        for (const auto& [b, st] : said) {
          const bool same = !o.t.empty() ? (!b.t.empty() && patch::sameThing(o.t, b.t)) || (o.t.p == session.id + ":" + b.id && !b.id.empty()) : (!o.id.empty() && o.id == b.id);
          if (!same || st == patch::OpState::Pending) continue;
          // (the least good word about the thing counts: not found before a conflict before applied)
          const auto rank = [](patch::OpState x) { return x == patch::OpState::Orphaned ? 4 : x == patch::OpState::Unsupported ? 3 : x == patch::OpState::Conflict ? 2 : x == patch::OpState::Applied ? 1 : 0; };
          if (state == patch::OpState::Pending || rank(st) > rank(state)) state = st;
        }
        now.report[i].state = state;
      }
    }
  }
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
