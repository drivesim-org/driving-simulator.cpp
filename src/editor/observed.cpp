// SPDX-License-Identifier: AGPL-3.0-only
/** A patch as the facts lists of the map's build (see observed.h; docs/EDITOR.md 3.5). */
#include "editor/observed.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <set>

#include "editor/tools/building.h"
#include "patch/terrain.h"
#include "world/types.h"

namespace fs::ed {

namespace {

using patch::Op;

double r2(double v) { return std::round(v * 100) / 100; }

Json point(double x, double z) {
  Json p = Json::makeArray();
  p.push(Json(r2(x)));
  p.push(Json(r2(z)));
  return p;
}

std::string idText(int64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "%lld", static_cast<long long>(v));
  return b;
}

/** a number of the map's records as OpenStreetMap writes it ("50", "2.5") */
std::string tagNumber(double v) {
  char b[32];
  std::snprintf(b, sizeof b, "%g", r2(v));
  return b;
}

/** a road's members as OpenStreetMap's tags; what has none goes into `rest` */
Json roadTags(const Json& v, std::vector<std::string>& rest) {
  Json tags = Json::makeObject();
  const auto num = [&](const char* k) { return v.at(k).asNum(); };
  for (const auto& [key0, value] : v.object) {
    const std::string key(key0);
    if (key == "n") tags.set("name", value.asStr().empty() ? Json() : Json(value.asStr()));
    else if (key == "r") tags.set("ref", value.asStr().empty() ? Json() : Json(value.asStr()));
    else if (key == "mf" || key == "mb") {
      // (one tag for both ways only: which way the OSM way runs is not known here)
      if (!v.has("mf") || !v.has("mb") || num("mf") != num("mb")) {
        rest.push_back(key + " (a limit for one direction: the way's direction is not known here)");
        continue;
      }
      if (key == "mf") tags.set("maxspeed", num("mf") > 0 ? Json(tagNumber(num("mf"))) : Json("none"));
    } else if (key == "z") {
      const int z = static_cast<int>(value.asNum());
      // (tools/mapgen/roads.ts reads zone:maxspeed: DE:30, DE:20, …living_street)
      if (z == 30 || z == 20) tags.set("zone:maxspeed", Json("DE:" + std::to_string(z)));
      else if (z == 7) tags.set("zone:maxspeed", Json("DE:living_street"));
      else if (z == 0) tags.set("zone:maxspeed", Json());
      else {
        tags.set("zone:maxspeed", Json());
        tags.set("maxspeed", Json(std::to_string(z)));
      }
    } else if (key == "lf" || key == "lb") {
      if (!v.has("lf") || !v.has("lb")) {
        rest.push_back(key + " (the lanes of one direction: the way's direction is not known here)");
        continue;
      }
      if (key == "lf") {
        tags.set("lanes", Json(std::to_string(static_cast<int>(num("lf") + num("lb")))));
        if (num("lf") == 0 || num("lb") == 0) rest.push_back("lf/lb (one way: which way is not known here – only the lanes are said)");
      }
    } else if (key == "w") tags.set("width", Json(tagNumber(value.asNum())));
    else if (key == "ac") {
      const int ac = static_cast<int>(value.asNum());
      tags.set("motor_vehicle", ac == ACCESS_DESTINATION ? Json("destination") : ac == ACCESS_PRIVATE ? Json("private") : ac == ACCESS_AGRICULTURAL ? Json("agricultural") : Json());
    } else if (key.rfind("no&", 0) == 0) {
      const int bit = std::atoi(key.c_str() + 3);
      const bool on = value.asNum() != 0;
      const char* tag = bit == NO_ALL ? "access" : bit == NO_MOTOR ? "motor_vehicle" : bit == NO_HGV ? "hgv" : bit == NO_BUS ? "bus" : bit == NO_BICYCLE ? "bicycle" : bit == NO_PEDESTRIAN ? "foot" : nullptr;
      if (!tag) rest.push_back(key);
      else tags.set(tag, on ? Json("no") : Json());
    } else if (key == "f&16") tags.set("lit", Json(value.asNum() != 0 ? "yes" : "no"));
    else rest.push_back(key);
  }
  return tags;
}

/** the map's names of the building styles as the facts list says them (tools/mapgen/observed.ts MATERIALS, ROOF_MATERIALS) */
const char* wallMaterial(int st) { return st == BS_WALL_BRICK ? "brick" : st == BS_WALL_HOUSE ? "render" : st == BS_WALL_PLAIN ? "plain" : nullptr; }
const char* roofMaterial(int rs) { return rs == BS_ROOF_TILES ? "tiles" : rs == BS_ROOF_FLAT ? "flat" : rs == BS_ROOF_METAL ? "metal" : nullptr; }

/** the list's three roof forms: the editor's others as the nearest of them, the form itself beside it */
std::string listRoof(const std::string& roof) {
  if (roof == "gable" || roof == "pent") return "gable";
  if (roof == "hip" || roof == "halfhip" || roof == "mansard" || roof == "pyramid") return "hip";
  return "flat";
}

Json addOf(const std::string& id, const BuildingSpec& s, const std::string& note) {
  Json a = Json::makeObject();
  a.set("id", Json(id));
  Json pts = Json::makeArray();
  for (size_t i = 0; i + 1 < s.p.size(); i += 2) pts.push(point(s.p[i], s.p[i + 1]));
  a.set("pts", std::move(pts));
  a.set("height", Json(r2(s.h)));
  a.set("roof", Json(listRoof(s.roof)));
  if (listRoof(s.roof) != s.roof) a.set("roofForm", Json(s.roof));
  if (s.roof != "flat" && s.r > 0) a.set("ridge", Json(r2(s.r)));
  if (!s.wc.empty()) a.set("wall", Json(s.wc));
  if (!s.rc.empty()) a.set("roofColour", Json(s.rc));
  if (const char* m = roofMaterial(s.rs)) a.set("roofMaterial", Json(m));
  if (const char* m = wallMaterial(s.st)) a.set("material", Json(m));
  if (s.ov > 0) a.set("eaves", Json(r2(s.ov)));
  a.set("note", Json(note));
  return a;
}

/** the walls of a house with their details, as the editor lays them out (the measured walls' form: tools/mapgen/facadedetail.ts) */
Json facadeOf(const std::string& id, const BuildingSpec& s) {
  Json b = Json::makeObject();
  b.set("id", Json(id));
  Json walls = Json::makeArray();
  const size_t n = s.p.size() / 2;
  const auto box = [](const std::vector<std::array<double, 4>>& v) {
    Json out = Json::makeArray();
    for (const auto& q : v) {
      Json e = Json::makeArray();
      for (const double x : q) e.push(Json(r2(x)));
      out.push(std::move(e));
    }
    return out;
  };
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double ax = s.p[i * 2], az = s.p[i * 2 + 1], bx = s.p[j * 2], bz = s.p[j * 2 + 1];
    const double len = std::hypot(bx - ax, bz - az);
    if (len < 0.5) continue;
    const WallLayout l = wallLayout(s, i, len, s.h);
    if (l.w.windows.empty() && l.w.doors.empty() && l.w.balconies.empty() && l.w.shopfront.empty()) continue;
    Json w = Json::makeObject();
    w.set("a", point(ax, az));
    w.set("b", point(bx, bz));
    w.set("windows", box(l.w.windows));
    w.set("doors", box(l.w.doors));
    if (!l.w.shopfront.empty()) w.set("shopfront", box(l.w.shopfront));
    if (!l.w.balconies.empty()) w.set("balconies", box(l.w.balconies));
    walls.push(std::move(w));
  }
  b.set("walls", std::move(walls));
  return b;
}

std::string what(size_t i, const Op& o) {
  const std::string k = o.op == "add" || o.op == "content" || o.op == "rule" ? o.k : o.t.k;
  return "op " + std::to_string(i) + " " + o.op + (k.empty() ? "" : " " + k);
}

}  // namespace

ObservedFiles toObserved(const patch::PatchDoc& doc, const ObservedMap& map) {
  ObservedFiles out;
  Json ways = Json::makeObject(), nodes = Json::makeObject();
  Json newWays = Json::makeArray();
  Json adds = Json::makeArray(), removeAt = Json::makeArray(), facades = Json::makeArray(), trees = Json::makeArray(), terrain = Json::makeArray();
  const std::string source = doc.id + (doc.title.empty() ? "" : " (" + doc.title + ")");
  const auto left = [&](size_t i, const Op& o, const std::string& why) { out.left.push_back(what(i, o) + ": " + why); };
  // the buildings: every operation on one, in order – a building is said whole (the editor's first change writes every member)
  struct House {
    size_t first = 0;
    bool fresh = false, gone = false, whole = false;
    BuildingSpec spec;
    std::vector<double> at;
    std::string id;
    std::vector<size_t> ops;
  };
  std::map<std::string, House> houses;
  std::vector<std::string> order;
  for (size_t i = 0; i < doc.ops.size(); i++) {
    const Op& o = doc.ops[i];
    if (o.op == "hide") continue;
    const bool isHouse = (o.op == "add" && o.k == "building") || o.t.k == "building";
    if (isHouse) {
      const std::string key = o.op == "add" ? "p:" + doc.id + ":" + o.id : !o.t.p.empty() ? "p:" + o.t.p : "b:" + o.t.tile + ":" + std::to_string(o.t.n);
      auto [it, fresh] = houses.emplace(key, House());
      House& h = it->second;
      if (fresh) {
        h.first = i;
        order.push_back(key);
        h.at = o.t.at;
        h.id = o.op == "add" ? doc.id + ":" + o.id : !o.t.p.empty() ? o.t.p : doc.id + ":" + std::to_string(i);
      }
      h.ops.push_back(i);
      if (o.op == "add") {
        h.fresh = h.whole = true;
        specMembers(h.spec, o.v);
      } else if (o.op == "set" && o.v.isObject()) {
        if (o.v.has("p")) h.whole = true;
        specMembers(h.spec, o.v);
      } else if (o.op == "del") {
        h.gone = true;
      } else {
        left(i, o, "not known to the export");
      }
      continue;
    }
    if (o.op == "set" && o.t.k == "edge") {
      if (o.t.osm.empty() || o.t.osm[0] <= 0) {
        left(i, o, o.t.p.empty() ? "the road has no OpenStreetMap way" : "a road a patch made: the map's build makes roads from OpenStreetMap only");
        continue;
      }
      std::vector<std::string> rest;
      const Json tags = roadTags(o.v, rest);
      const std::string way = idText(o.t.osm[0]);
      Json entry = ways.at(way).isObject() ? ways.at(way) : Json::makeObject();
      Json had = entry.at("tags").isObject() ? entry.at("tags") : Json::makeObject();
      bool took = false;
      for (const auto& [k, v] : tags.object) {
        // (a way cut into several roads: their changes have to agree)
        if (had.has(k) && had.at(k).stringify() != v.stringify()) rest.push_back(std::string(k) + " (the way's roads were given different values)");
        else {
          had.set(k, v);
          took = true;
        }
      }
      if (!had.object.empty()) {
        entry.set("tags", std::move(had));
        ways.set(way, std::move(entry));
      }
      if (took) out.exported++;
      for (const std::string& r : rest) left(i, o, "member " + r + " has no tag in the list");
      continue;
    }
    if (o.op == "set" && o.t.k == "node" && o.v.isObject() && (o.v.has("x") || o.v.has("z"))) {
      if (o.t.osm.empty() || o.t.osm[0] <= 0 || !o.was.isObject() || !o.was.has("x") || !o.was.has("z")) {
        left(i, o, "a junction moved: its OpenStreetMap node or where it was is not known");
        continue;
      }
      const double dx = o.v.has("x") ? o.v.at("x").asNum() - o.was.at("x").asNum() : 0, dz = o.v.has("z") ? o.v.at("z").asNum() - o.was.at("z").asNum() : 0;
      nodes.set(idText(o.t.osm[0]), point(dx, dz));
      out.exported++;
      continue;
    }
    if (o.op == "add" && o.k == "tree") {
      Json t = Json::makeObject();
      t.set("x", Json(r2(o.v.at("x").asNum())));
      t.set("z", Json(r2(o.v.at("z").asNum())));
      t.set("h", Json(r2(o.v.at("h").isNumber() ? o.v.at("h").asNum() : 10)));
      trees.push(std::move(t));
      out.exported++;
      continue;
    }
    if (patch::isHeightOp(o)) {
      patch::HeightPatch hp;
      std::string why;
      const std::optional<TileHeader> hd = map.header ? map.header(o.t.tile) : std::nullopt;
      if (!patch::heightOf(o, hp, &why) || hp.empty() || !hd || hd->terrainN < 2) {
        left(i, o, why.empty() ? "the tile's grid of heights is not known" : why);
        continue;
      }
      const double step = hd->size / (hd->terrainN - 1);
      const double x0 = hd->cx - hd->size / 2 + hp.i * step, z0 = hd->cz - hd->size / 2 + hp.j * step;
      Json t = Json::makeObject();
      t.set("at", point(x0, z0));
      t.set("step", Json(r2(step)));
      t.set("w", Json(hp.w));
      t.set("h", Json(hp.h));
      Json cm = Json::makeArray();
      for (const int16_t v : hp.cm) cm.push(Json(static_cast<double>(v)));
      t.set("cm", std::move(cm));
      t.set("note", Json(source + ", tile " + hp.tile));
      terrain.push(std::move(t));
      out.exported++;
      continue;
    }
    // (N6, rails) a new track: a way of the railway in observed-roads.json `newWays` (tools/mapgen/observedroads.ts) – read
    // with the map's OpenStreetMap ways, so the build's tracks (tools/mapgen/rails.ts) and their rails (objects.ts) have
    // it; with `connect` each end joins the nearest node of a railway within 3 m, or a piece of one (a node put in there:
    // the switch – the build cuts its tracks where they join)
    if (o.op == "add" && o.k == "rail") {
      std::vector<double> p = o.p;
      if (p.empty() && o.v.at("p").isArray())
        for (const Json& n : o.v.at("p").array) p.push_back(n.asNum());
      if (p.size() < 6) {
        left(i, o, "a track without two places");
        continue;
      }
      if (o.v.at("deck").isArray() && !o.v.at("deck").array.empty()) {
        left(i, o, "a track on a bridge of its own: the list's new ways carry no bridge stretches (keep the patch, or map the bridge in OpenStreetMap)");
        continue;
      }
      const int kind = o.v.at("k").isNumber() ? static_cast<int>(o.v.at("k").number) : RAIL_TRAM;
      Json tags = Json::makeObject();
      tags.set("railway", Json(kind == RAIL_TRAIN ? "rail" : kind == RAIL_LIGHT ? "light_rail" : "tram"));
      if (o.v.at("e").isNumber()) tags.set("electrified", Json(o.v.at("e").number != 0 ? "contact_line" : "no"));
      Json pts = Json::makeArray();
      for (size_t k = 0; k + 2 < p.size(); k += 3) pts.push(point(p[k], p[k + 2]));
      Json w = Json::makeObject();
      w.set("id", Json("obs-" + doc.id + "-" + o.id));
      w.set("tags", std::move(tags));
      w.set("pts", std::move(pts));
      w.set("connect", Json(true));
      w.set("note", Json(source + ": a new track"));
      newWays.push(std::move(w));
      out.exported++;
      continue;
    }
    // (a cut of a track: the build cuts its tracks itself where another joins – nothing to say)
    if (o.op == "split" && o.t.k == "rail") {
      out.exported++;
      continue;
    }
    // what the lists cannot say
    std::string why;
    if (o.op == "content" || o.op == "rule") why = "game content and world rules live in patches";
    else if (o.t.k == "rail") why = "a track of the map changed or taken away: the tracks' files do not know its OpenStreetMap way (map the change there, or keep the patch)";
    else if (o.k == "stop" || o.t.k == "stop" || o.k == "line" || o.t.k == "line")
      why = "stops and lines: the map's build reads them from OpenStreetMap's data directly (tools/build-stops.ts, build-lines.ts) – map them there, or keep the patch";
    else if (o.op == "geom" || o.op == "split" || o.op == "join" || o.op == "weld" || o.op == "unweld" || (o.op == "add" && o.k == "edge") || (o.op == "del" && (o.t.k == "edge" || o.t.k == "node")))
      why = "the network's structure: the map's build makes it from OpenStreetMap ways (map the change there, or keep the patch)";
    else if (o.op == "del" && o.t.k == "tree") why = "the list of trees has no removal (keep the patch)";
    else if (o.op == "area") why = "an area's rules (keep the patch)";
    else why = "the lists have no record of it (keep the patch)";
    left(i, o, why);
  }
  for (const std::string& key : order) {
    House& h = houses[key];
    const Op& o = doc.ops[h.first];
    if (h.gone) {
      if (!h.fresh) {
        Json r = Json::makeObject();
        if (h.at.size() >= 2) r.set("at", point(h.at[0], h.at[1]));
        r.set("note", Json(source + ": taken away"));
        if (h.at.size() >= 2) {
          removeAt.push(std::move(r));
          out.exported++;
        } else left(h.first, o, "a building without its place");
      }
      continue;
    }
    // --- 2.6 lane b --- (a building of the map kept as it is – editor/tools/building_keep.h: the lists would take the
    // measured model away and add the map's extrusion of its outline in its place; what was added to it stays in the patch)
    if (h.spec.keep && !h.fresh) {
      for (const size_t i : h.ops) left(i, doc.ops[i], "a building of the map kept as measured: what was added to it (details, materials, pictures) has no record in the lists (keep the patch, or bake it)");
      continue;
    }
    // --- 2.6 lane b: end ---
    if (!h.whole || h.spec.p.size() < 6) {
      for (const size_t i : h.ops) left(i, doc.ops[i], "the building is not said whole (its outline is missing)");
      continue;
    }
    if (!h.fresh) {
      if (h.at.size() < 2) {
        for (const size_t i : h.ops) left(i, doc.ops[i], "a building without its place");
        continue;
      }
      Json r = Json::makeObject();
      r.set("at", point(h.at[0], h.at[1]));
      r.set("note", Json(source + ": made anew as " + h.id));
      removeAt.push(std::move(r));
    }
    adds.push(addOf(h.id, h.spec, source));
    if (h.spec.detailed()) facades.push(facadeOf(h.id, h.spec));
    if (!h.spec.wt.empty() || !h.spec.rt.empty()) left(h.first, o, "an imported picture on it: the lists keep facts, no pictures (keep the patch)");
    out.exported += h.ops.size();
  }
  const auto about = [](Json& j, const char* text) { j.set("about", Json(text)); };
  if (!ways.object.empty() || !nodes.object.empty() || !newWays.array.empty()) {
    Json j = Json::makeObject();
    about(j, "Exported from world editor patches (patchtool to-observed): tags by OSM way id, node shifts by OSM node id, new ways (tracks) with their ends joined to the network.");
    if (!ways.object.empty()) j.set("ways", std::move(ways));
    if (!nodes.object.empty()) j.set("nodes", std::move(nodes));
    if (!newWays.array.empty()) j.set("newWays", std::move(newWays));
    out.files.emplace_back("observed-roads.json", std::move(j));
  }
  if (!adds.array.empty() || !removeAt.array.empty()) {
    Json j = Json::makeObject();
    about(j, "Exported from world editor patches (patchtool to-observed): add - houses with their whole outline (world x, z), height to the eaves, roof flat|gable|hip (roofForm: the editor's own form), ridge, colours, materials; removeAt - the map's houses whose outline holds the place (the tiles do not know the models' identifiers).");
    j.set("buildings", Json::makeArray());
    if (!adds.array.empty()) j.set("add", std::move(adds));
    if (!removeAt.array.empty()) j.set("removeAt", std::move(removeAt));
    out.files.emplace_back("observed-buildings.json", std::move(j));
  }
  if (!facades.array.empty()) {
    Json j = Json::makeObject();
    about(j, "Exported from world editor patches (patchtool to-observed): the walls of the houses added (by their id in observed-buildings.json add), as the editor lays them out - a, b in world metres, u along a->b, v up from the foot; windows/doors/shopfront [u0, v0, u1, v1], balconies [u0, u1, v, depth].");
    j.set("buildings", std::move(facades));
    out.files.emplace_back("observed-facades.json", std::move(j));
  }
  if (!trees.array.empty()) {
    Json j = Json::makeObject();
    about(j, "Exported from world editor patches (patchtool to-observed): trees put in - world metres and height.");
    j.set("trees", std::move(trees));
    out.files.emplace_back("observed-trees.json", std::move(j));
  }
  if (!terrain.array.empty()) {
    Json j = Json::makeObject();
    about(j, "Changes of the ground's heights (world editor patches, patchtool to-observed; read by tools/mapgen/observedterrain.ts): per rectangle its first point at = [x, z] world metres, the points step metres apart, w columns east and h rows south, and cm the change of each point in centimetres, row by row - added to the ground the build works out there (between the points: interpolated; outside the rectangle: nothing).");
    j.set("changes", std::move(terrain));
    out.files.emplace_back("observed-terrain.json", std::move(j));
  }
  return out;
}

Json mergeObserved(const std::string& name, const Json& had, const Json& add) {
  Json out = had.isObject() ? had : Json::makeObject();
  for (const auto& [k0, v] : add.object) {
    const std::string k(k0);
    if (k == "about" && out.has("about")) continue;
    if (v.isObject() && (k == "ways" || k == "nodes")) {
      Json m = out.at(k).isObject() ? out.at(k) : Json::makeObject();
      for (const auto& [id, e] : v.object) {
        if (k == "ways" && m.at(id).isObject() && e.isObject()) {
          // (a way's tags member by member)
          Json way = m.at(id);
          Json tags = way.at("tags").isObject() ? way.at("tags") : Json::makeObject();
          for (const auto& [t, tv] : e.at("tags").object) tags.set(t, tv);
          way.set("tags", std::move(tags));
          for (const auto& [mk, mv] : e.object)
            if (mk != "tags") way.set(mk, mv);
          m.set(id, std::move(way));
        } else m.set(id, e);
      }
      out.set(k, std::move(m));
      continue;
    }
    if (v.isArray()) {
      Json list = out.at(k).isArray() ? out.at(k) : Json::makeArray();
      for (const Json& e : v.array) {
        bool replaced = false;
        if (e.at("id").isString())
          for (Json& x : list.array)
            if (x.at("id").isString() && x.at("id").str == e.at("id").str) {
              x = e;
              replaced = true;
            }
        if (!replaced) list.push(e);
      }
      out.set(k, std::move(list));
      continue;
    }
    out.set(k, v);
  }
  (void)name;
  return out;
}

}  // namespace fs::ed
