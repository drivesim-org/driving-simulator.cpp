// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/object.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "core/geom.h"
#include "editor/schema.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "spatial/grid.h"

namespace fs::ed {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }

std::string tileOf(double x, double z) { return tileKey(gridIndex(x, TILE), gridIndex(z, TILE)); }

/** every placed thing of the loaded tiles: `visit(tile, kind 0 sign / 1 object / 2 tree / 3 car, index, x, y, z)` */
template <class Visit>
void eachPlaced(const PickWorld& w, const PickFilter& f, Visit&& visit) {
  if (!w.tiles) return;
  for (auto& entry : w.tiles->tiles) {
    LoadedTile& tile = *entry.second;
    const TileHeader& h = tile.header;
    if (f.signs)
      for (size_t i = 0; i < h.signs.size(); i++) visit(tile, 0, i, h.signs[i].x, h.signs[i].y, h.signs[i].z);
    if (f.objects)
      for (size_t i = 0; i < h.objects.size(); i++) visit(tile, 1, i, h.objects[i].x, h.objects[i].y, h.objects[i].z);
    if (f.trees)
      if (const SectionArray* trees = tile.data.get("trees"))
        for (size_t i = 0; i * 5 + 4 < trees->f32.size(); i++) visit(tile, 2, i, trees->f32[i * 5], trees->f32[i * 5 + 1], trees->f32[i * 5 + 2]);
    if (f.cars) {
      const std::vector<ParkedCar>& cars = tile.data.parkedCars();
      for (size_t i = 0; i < cars.size(); i++) visit(tile, 3, i, cars[i].x, cars[i].y, cars[i].z);
    }
  }
}

Thing thingOf(LoadedTile& tile, int kind, size_t i, const patch::PatchSet* patches) {
  return kind == 0 ? signThing(tile, i, patches) : kind == 1 ? objectThing(tile, i, patches) : kind == 3 ? carThing(tile, i, patches) : treeThing(tile, i, patches);
}

/** an `add` of a thing like `v` at a place (its height: where it stands there) */
patch::Op addOp(Editor& ed, const std::string& kind, Json v, double x, double z) {
  x = round2(x);
  z = round2(z);
  const double yRef = v.at("y").isNumber() ? v.at("y").number : JS_NAN;
  v.set("x", Json(x));
  v.set("z", Json(z));
  const double y = ed.standAt(x, z, yRef);
  if (y == y) v.set("y", Json(round2(y)));
  else v.object.erase("y");
  patch::Op o;
  o.op = "add";
  o.id = ed.session.newThingId();
  o.k = kind;
  o.v = std::move(v);
  return o;
}

bool has(const std::string& kind, const std::string& key) {
  for (const Property& p : propertiesOf(kind))
    if (p.key == key) return true;
  return false;
}

std::string countOf(size_t n) { return std::to_string(n); }

/** how far from a road things may stand to be repeated along it (m) */
const double ROAD_REACH = 40;
const double PI_ = 3.14159265358979323846;

}  // namespace

bool placedKind(const std::string& kind) { return kind == "sign" || kind == "object" || kind == "tree" || kind == "parked"; }

// --- what is selected -----------------------------------------------------------------------------------------

std::vector<Thing> chosen(const Editor& ed) {
  std::vector<Thing> out;
  const PickWorld w = ed.world();
  for (const Thing& t : ed.all()) {
    if (!t.editable()) {
      out.push_back(t);
      continue;
    }
    // (the tiles were made anew since it was taken: as it is now)
    if (std::optional<Thing> now = findThing(t.ref, w)) out.push_back(std::move(*now));
  }
  return out;
}

void choose(Editor& ed, std::vector<Thing> things, bool add) {
  std::vector<Thing> all = add ? ed.all() : std::vector<Thing>();
  for (Thing& t : things) {
    const bool have = std::any_of(all.begin(), all.end(), [&](const Thing& a) { return patch::sameThing(a.ref, t.ref); });
    if (!have) all.push_back(std::move(t));
  }
  ed.others.clear();
  if (all.empty()) {
    ed.select(std::nullopt);
    return;
  }
  Thing last = std::move(all.back());
  all.pop_back();
  ed.others = std::move(all);
  ed.select(std::move(last));
}

void refreshChosen(Editor& ed) {
  if (ed.others.empty()) return;
  const PickWorld w = ed.world();
  std::vector<Thing> now;
  for (const Thing& t : ed.others)
    if (std::optional<Thing> found = findThing(t.ref, w)) now.push_back(std::move(*found));
  ed.others = std::move(now);
}

// --- finding ------------------------------------------------------------------------------------------------

std::vector<Thing> thingsInside(const PickWorld& w, const PickFilter& filter, const std::function<bool(double x, double y, double z)>& inside, size_t max) {
  std::vector<Thing> out;
  eachPlaced(w, filter, [&](LoadedTile& tile, int kind, size_t i, double x, double y, double z) {
    if (out.size() >= max || !inside(x, y, z)) return;
    Thing t = thingOf(tile, kind, i, w.patches);
    if (t.editable()) out.push_back(std::move(t));
  });
  return out;
}

std::vector<Thing> thingsInArea(const PickWorld& w, const PickFilter& filter, const std::vector<double>& outline, size_t max) {
  if (outline.size() < 6) return {};
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  for (size_t i = 0; i + 1 < outline.size(); i += 2) {
    x0 = std::min(x0, outline[i]);
    x1 = std::max(x1, outline[i]);
    z0 = std::min(z0, outline[i + 1]);
    z1 = std::max(z1, outline[i + 1]);
  }
  return thingsInside(w, filter, [&](double x, double, double z) { return x >= x0 && x <= x1 && z >= z0 && z <= z1 && pointInRing(x, z, outline); }, max);
}

std::vector<Thing> thingsNear(const PickWorld& w, const PickFilter& filter, double x, double z, double radius, size_t max) {
  struct Found {
    double d;
    LoadedTile* tile;
    int kind;
    size_t i;
  };
  std::vector<Found> found;
  eachPlaced(w, filter, [&](LoadedTile& tile, int kind, size_t i, double tx, double, double tz) {
    const double d = std::hypot(tx - x, tz - z);
    if (d <= radius) found.push_back({d, &tile, kind, i});
  });
  // (B1: the buildings – the map's by their outlines' middles, those made anew and the new ones where they stand now;
  // not those hidden or deleted.  kind 4: a remade one (i: its place in `remade`), 5: one of the map's (i: its ring))
  std::vector<std::vector<Remade>> remade;
  if (filter.buildings && w.tiles && w.patches)
    for (auto& entry : w.tiles->tiles) {
      LoadedTile& tile = *entry.second;
      const double h = tile.header.size / 2 + radius + 60;
      if (std::abs(tile.header.cx - x) > h || std::abs(tile.header.cz - z) > h) continue;
      std::vector<Remade> made = standingRemade(*w.patches, tile);
      std::vector<size_t> away = bakedGone(*w.patches, tile).rings;
      for (const Remade& m : made)
        if (!m.fresh()) away.push_back(m.ring);
      const size_t count = buildingCount(tile);
      for (size_t i = 0; i < count; i++) {
        if (std::find(away.begin(), away.end(), i) != away.end()) continue;
        const std::vector<double> r = buildingRing(tile, i);
        if (r.size() < 6) continue;
        double cx = 0, cz = 0;
        for (size_t k = 0; k + 1 < r.size(); k += 2) {
          cx += r[k] / static_cast<double>(r.size() / 2);
          cz += r[k + 1] / static_cast<double>(r.size() / 2);
        }
        const double d = std::hypot(cx - x, cz - z);
        if (d <= radius) found.push_back({d, &tile, 5, i});
      }
      for (size_t i = 0; i < made.size(); i++) {
        double cx = 0, cz = 0;
        const std::vector<double>& r = made[i].spec.p;
        for (size_t k = 0; k + 1 < r.size(); k += 2) {
          cx += r[k] / static_cast<double>(r.size() / 2);
          cz += r[k + 1] / static_cast<double>(r.size() / 2);
        }
        const double d = std::hypot(cx - x, cz - z);
        if (d <= radius) found.push_back({d, &tile, 4, remade.size() * 100000 + i});
      }
      remade.push_back(std::move(made));
    }
  std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.d < b.d; });
  std::vector<Thing> out;
  for (const Found& f : found) {
    if (out.size() >= max) break;
    Thing t;
    if (f.kind == 4) {
      const Remade& m = remade[f.i / 100000][f.i % 100000];
      double cx = 0, cz = 0;
      for (size_t k = 0; k + 1 < m.spec.p.size(); k += 2) {
        cx += m.spec.p[k] / static_cast<double>(m.spec.p.size() / 2);
        cz += m.spec.p[k + 1] / static_cast<double>(m.spec.p.size() / 2);
      }
      const double gy = w.tiles->heightAt(cx, cz);
      t = remadeThing(*f.tile, m, gy == gy ? gy : f.tile->header.yBase);
    } else if (f.kind == 5) {
      const std::vector<double> r = buildingRing(*f.tile, f.i);
      double cx = 0, cz = 0;
      for (size_t k = 0; k + 1 < r.size(); k += 2) {
        cx += r[k] / static_cast<double>(r.size() / 2);
        cz += r[k + 1] / static_cast<double>(r.size() / 2);
      }
      const double gy = w.tiles->heightAt(cx, cz);
      t = buildingThing(*f.tile, f.i, cx, gy == gy ? gy : f.tile->header.yBase, cz);
    } else {
      t = thingOf(*f.tile, f.kind, f.i, w.patches);
    }
    if (t.editable()) out.push_back(std::move(t));
  }
  return out;
}

std::string likeness(const Thing& t) {
  // --- 2.6 lane p: two things drawn with different models are not alike, whatever kind they are ("model" for both) ---
  if (t.kind == "object" && t.record.at("a").isString() && !t.record.at("a").str.empty()) return t.label + ":" + t.record.at("a").str;
  // --- 2.6 lane p: end ---
  if (t.kind == "sign" || t.kind == "object") return t.label;
  if (t.kind == "tree") return "kind " + std::to_string(static_cast<int>(t.record.at("kind").asNum()));
  if (t.kind == "parked") return t.label;
  return std::string();
}

std::vector<Thing> thingsLike(const PickWorld& w, const Thing& like, double radius, size_t max) {
  PickFilter f;
  f.signs = like.kind == "sign";
  f.objects = like.kind == "object";
  f.trees = like.kind == "tree";
  f.cars = like.kind == "parked";
  const std::string what = likeness(like);
  std::vector<Thing> out;
  eachPlaced(w, f, [&](LoadedTile& tile, int kind, size_t i, double x, double, double z) {
    if (out.size() >= max || (radius > 0 && std::hypot(x - like.x, z - like.z) > radius)) return;
    // (a tree's kind is read from the list itself: a tile has thousands, and a Thing each would be slow)
    if (kind == 2) {
      const SectionArray* trees = tile.data.get("trees");
      if (static_cast<int>(trees->f32[i * 5 + 4]) != static_cast<int>(like.record.at("kind").asNum())) return;
    } else if (kind == 0) {
      const SignPost& s = tile.header.signs[i];
      if ((s.s.empty() ? std::string() : s.s[0]) != what) return;
    } else if (kind == 1) {
      // (2.6 lane p: by its kind here, by its model too in `likeness` below)
      if (tile.header.objects[i].k != like.label) return;
    }
    Thing t = thingOf(tile, kind, i, w.patches);
    if (t.editable() && likeness(t) == what) out.push_back(std::move(t));
  });
  return out;
}

// --- many at once ---------------------------------------------------------------------------------------------

namespace {

bool takeAway(Editor& ed, const std::vector<Thing>& things, const char* op, const char* label) {
  Step s;
  s.label = label;
  for (const Thing& t : things) {
    if (!t.editable() || !(placedKind(t.kind) || bakedKind(t.kind)) || s.ops.size() >= BULK_MAX) continue;
    patch::Op o;
    o.op = op;
    o.t = t.ref;
    s.ops.push_back(std::move(o));
  }
  if (s.ops.empty()) return false;
  s.what = s.ops.size() == 1 ? things[0].label : countOf(s.ops.size());
  // (several of one tile's list go by their numbers there: the later ones are found by their place once the
  // earlier ones are gone – the applier looks for the number first, which stays what it was)
  return ed.apply(std::move(s));
}

}  // namespace

bool removeThings(Editor& ed, const std::vector<Thing>& things) { return takeAway(ed, things, "del", things.size() == 1 ? "ed.step.delete" : "ed.step.deleteMany"); }

bool hideThings(Editor& ed, const std::vector<Thing>& things) { return takeAway(ed, things, "hide", "ed.step.hide"); }

// --- hidden for now: the list ----------------------------------------------------------------------------------

std::vector<HiddenThing> hiddenThings(const Editor& ed) {
  std::vector<HiddenThing> out;
  const patch::PatchSet* set = ed.host().patches.get();
  if (!set) return out;
  for (size_t pi = set->patches.size(); pi-- > 0;) {
    const patch::Loaded& l = set->patches[pi];
    // (only the player's own can be changed: the work in progress and the patches kept on the device)
    if (!l.mine) continue;
    for (size_t oi = l.doc->ops.size(); oi-- > 0;) {
      const patch::Op& o = l.doc->ops[oi];
      if (o.op != "hide" || o.t.empty()) continue;
      HiddenThing h;
      h.patch = l.doc->id;
      h.ref = o.t;
      h.x = o.t.at.size() >= 2 ? o.t.at[0] : JS_NAN;
      h.z = o.t.at.size() >= 2 ? o.t.at[1] : JS_NAN;
      out.push_back(std::move(h));
    }
  }
  return out;
}

int showHidden(Editor& ed, const std::vector<HiddenThing>& things) {
  // (patch by patch: each is kept anew once)
  std::vector<std::string> ids;
  for (const HiddenThing& h : things)
    if (std::find(ids.begin(), ids.end(), h.patch) == ids.end()) ids.push_back(h.patch);
  int back = 0;
  for (const std::string& id : ids)
    back += ed.dropOps(id, [&](const patch::Op& o) {
      if (o.op != "hide") return false;
      for (const HiddenThing& h : things)
        if (h.patch == id && patch::sameThing(o.t, h.ref)) return true;
      return false;
    });
  return back;
}

bool deleteHidden(Editor& ed, const std::vector<HiddenThing>& things) {
  if (things.empty() || !showHidden(ed, things)) return false;
  Step s;
  s.label = things.size() == 1 ? "ed.step.delete" : "ed.step.deleteMany";
  for (const HiddenThing& h : things) {
    if (s.ops.size() >= BULK_MAX) break;
    patch::Op o;
    o.op = "del";
    o.t = h.ref;
    s.ops.push_back(std::move(o));
  }
  s.what = s.ops.size() == 1 ? (things[0].ref.code.empty() ? things[0].ref.k : things[0].ref.code) : countOf(s.ops.size());
  return ed.apply(std::move(s));
}

bool setThings(Editor& ed, const std::vector<Thing>& things, const std::string& key, const Json& value, bool by) {
  Step s;
  s.label = "ed.step.setMany";
  for (const Thing& t : things) {
    if (!t.editable() || !has(t.kind, key) || s.ops.size() >= BULK_MAX) continue;
    const Json& was = patch::memberAt(t.record, key);
    Json to = value;
    if (by) {
      if (!value.isNumber()) continue;
      to = Json(std::round(((was.isNumber() ? was.number : 0) + value.number) * 10000) / 10000);
    }
    if (patch::sameValue(was, to)) continue;
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = Json::makeObject();
    o.v.set(key, to);
    o.was = Json::makeObject();
    o.was.set(key, was);
    s.ops.push_back(std::move(o));
  }
  if (s.ops.empty()) return false;
  s.what = countOf(s.ops.size());
  return ed.apply(std::move(s));
}

bool replacePlate(Editor& ed, const std::vector<Thing>& things, const std::string& from, const std::string& to) {
  Step s;
  s.label = "ed.step.setMany";
  for (const Thing& t : things) {
    if (!t.editable() || t.kind != "sign" || !t.record.at("s").isArray()) continue;
    Json plates = t.record.at("s");
    bool any = false;
    for (Json& p : plates.array)
      if (p.asStr() == from) {
        p = Json(to);
        any = true;
      }
    if (!any) continue;
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = Json::makeObject();
    o.v.set("s", plates);
    o.was = Json::makeObject();
    o.was.set("s", t.record.at("s"));
    s.ops.push_back(std::move(o));
  }
  if (s.ops.empty()) return false;
  s.what = countOf(s.ops.size());
  return ed.apply(std::move(s));
}

bool moveThings(Editor& ed, const std::vector<Thing>& things, double dx, double dz) {
  if (std::hypot(dx, dz) < 0.01) return false;
  Step s;
  s.label = "ed.step.moveMany";
  for (const Thing& t : things) {
    if (!t.editable() || !placedKind(t.kind) || s.ops.size() + 2 > BULK_MAX) continue;
    const double x = round2(t.x + dx), z = round2(t.z + dz);
    const double y = ed.standAt(x, z, t.y);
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
      s.ops.push_back(std::move(o));
    } else {
      // into another tile: gone from this one, new in that one
      patch::Op del;
      del.op = "del";
      del.t = t.ref;
      s.ops.push_back(std::move(del));
      s.ops.push_back(addOp(ed, t.kind, t.record, x, z));
    }
  }
  if (s.ops.empty()) return false;
  s.what = countOf(things.size());
  return ed.apply(std::move(s));
}

// --- copies -------------------------------------------------------------------------------------------------

std::vector<Clip> copyThings(const std::vector<Thing>& things) {
  std::vector<Clip> out;
  double cx = 0, cz = 0;
  size_t n = 0;
  for (const Thing& t : things)
    if (placedKind(t.kind)) {
      cx += t.x;
      cz += t.z;
      n++;
    }
  if (!n) return out;
  cx /= static_cast<double>(n);
  cz /= static_cast<double>(n);
  for (const Thing& t : things) {
    if (!placedKind(t.kind)) continue;
    Clip c;
    c.kind = t.kind;
    c.v = t.record;
    c.v.object.erase("x");
    c.v.object.erase("z");
    c.dx = t.x - cx;
    c.dz = t.z - cz;
    out.push_back(std::move(c));
  }
  return out;
}

namespace {

/** the copies of `clips` round each of the places (x, z, …), as one step */
bool putCopies(Editor& ed, const std::vector<Clip>& clips, const std::vector<double>& places, double turnAll, const char* label, const std::vector<double>* turns = nullptr) {
  Step s;
  s.label = label;
  for (size_t p = 0; p + 1 < places.size(); p += 2) {
    // (`turns`: each place turned by its own angle – along a road that bends)
    const double turn = turns && p / 2 < turns->size() ? (*turns)[p / 2] : turnAll;
    const double c = std::cos(turn), sn = std::sin(turn);
    for (const Clip& clip : clips) {
      if (s.ops.size() >= BULK_MAX) break;
      Json v = clip.v;
      // (turned the way a yaw turns: counter-clockwise seen from above, with z to the south)
      const double dx = clip.dx * c + clip.dz * sn, dz = -clip.dx * sn + clip.dz * c;
      if (turn != 0 && (v.at("yaw").isNumber() || has(clip.kind, "yaw"))) v.set("yaw", Json(std::round(((v.at("yaw").isNumber() ? v.at("yaw").number : 0) + turn) * 10000) / 10000));
      s.ops.push_back(addOp(ed, clip.kind, std::move(v), places[p] + dx, places[p + 1] + dz));
    }
  }
  if (s.ops.empty()) return false;
  s.what = countOf(s.ops.size());
  const patch::Ref last = ed.session.madeRef(s.ops.back().k, s.ops.back().id);
  return ed.apply(std::move(s), last);
}

void middleOf(const std::vector<Thing>& things, double& x, double& z) {
  x = z = 0;
  size_t n = 0;
  for (const Thing& t : things)
    if (placedKind(t.kind)) {
      x += t.x;
      z += t.z;
      n++;
    }
  if (n) {
    x /= static_cast<double>(n);
    z /= static_cast<double>(n);
  }
}

}  // namespace

bool pasteThings(Editor& ed, const std::vector<Clip>& clips, double x, double z, double turn) { return putCopies(ed, clips, {x, z}, turn, "ed.step.paste"); }

int repeatAlong(Editor& ed, const std::vector<Thing>& things, double x, double z, double spacing) {
  const std::vector<Clip> clips = copyThings(things);
  if (clips.empty() || spacing < 0.5) return 0;
  double cx = 0, cz = 0;
  middleOf(things, cx, cz);
  const double len = std::hypot(x - cx, z - cz);
  const int n = static_cast<int>(std::floor(len / spacing + 1e-6));
  if (n < 1) return 0;
  std::vector<double> places;
  for (int i = 1; i <= n && places.size() / 2 * clips.size() < BULK_MAX; i++) {
    places.push_back(cx + (x - cx) / len * spacing * i);
    places.push_back(cz + (z - cz) / len * spacing * i);
  }
  const int rows = static_cast<int>(places.size() / 2);
  return putCopies(ed, clips, places, 0, "ed.step.repeat") ? rows : 0;
}

namespace {
int alongRoad(Editor& ed, const std::vector<Thing>& things, double spacing, int side, const double* to);
}

int repeatAlongRoad(Editor& ed, const std::vector<Thing>& things, double spacing, int side) { return alongRoad(ed, things, spacing, side, nullptr); }

int repeatAlongRoad(Editor& ed, const std::vector<Thing>& things, double spacing, int side, double toX, double toZ) {
  const double to[2] = {toX, toZ};
  return alongRoad(ed, things, spacing, side, to);
}

namespace {

int alongRoad(Editor& ed, const std::vector<Thing>& things, double spacing, int side, const double* to) {
  const std::vector<Clip> clips = copyThings(things);
  const PickWorld w = ed.world();
  if (clips.empty() || spacing < 0.5 || !w.world) return 0;
  double cx = 0, cz = 0, cy = 0;
  middleOf(things, cx, cz);
  for (const Thing& t : things)
    if (placedKind(t.kind)) {
      cy = t.y;
      break;
    }
  // the road they stand at: the nearest centre line within reach, on their level
  const Edge* road = nullptr;
  PolyProjection best;
  best.d2 = ROAD_REACH * ROAD_REACH;
  PolyProjection proj;
  w.world->edgesInBox(cx - ROAD_REACH, cz - ROAD_REACH, cx + ROAD_REACH, cz + ROAD_REACH, [&](const Edge& e) {
    projectOnPolyline(e.pl, cx, cz, proj);
    PolySample at;
    samplePolyline(e.pl, proj.s, at);
    if (std::abs(at.y - cy) > 4) return;
    if (proj.d2 < best.d2) {
      best = proj;
      road = &e;
    }
  });
  if (!road) return 0;
  PolySample here;
  samplePolyline(road->pl, best.s, here);
  // (how far left of the road's course they stand)
  const double off = (cx - here.x) * here.tz + (cz - here.z) * -here.tx;
  const double yaw0 = std::atan2(here.tx, here.tz);
  // every `spacing` metres from where they stand, both ways, as far as the road goes between its junctions
  double s0 = road->cutA + 0.5, s1 = road->len - road->cutB - 0.5;
  // (… or one way, as far as the place tapped lies along the road)
  if (to) {
    PolyProjection end;
    projectOnPolyline(road->pl, to[0], to[1], end);
    if (end.s >= best.s) s0 = best.s + 0.01, s1 = std::min(s1, end.s + 0.01);
    else s1 = best.s - 0.01, s0 = std::max(s0, end.s - 0.01);
  }
  std::vector<double> places, turns;
  for (int k = 1; places.size() / 2 * clips.size() < BULK_MAX; k++) {
    bool any = false;
    for (const int dir : {1, -1}) {
      const double s = best.s + dir * k * spacing;
      if (s < s0 || s > s1) continue;
      any = true;
      PolySample at;
      samplePolyline(road->pl, s, at);
      const bool across = side == 1 || (side == 2 && k % 2 == 1);
      const double d = across ? -off : off;
      places.push_back(at.x + at.tz * d);
      places.push_back(at.z - at.tx * d);
      // (turned with the road; on the other side turned round, to face the road as before)
      turns.push_back(std::atan2(at.tx, at.tz) - yaw0 + (across ? PI_ : 0));
    }
    if (!any) break;
  }
  const int made = static_cast<int>(places.size() / 2);
  if (!made) return 0;
  return putCopies(ed, clips, places, 0, "ed.step.repeat", &turns) ? made : 0;
}

}  // namespace

int repeatGrid(Editor& ed, const std::vector<Thing>& things, int columns, int rows, double dx, double dz, double turn) {
  const std::vector<Clip> clips = copyThings(things);
  if (clips.empty() || columns < 1 || rows < 1 || columns * rows < 2) return 0;
  double cx = 0, cz = 0;
  middleOf(things, cx, cz);
  const double c = std::cos(turn), sn = std::sin(turn);
  std::vector<double> places;
  for (int r = 0; r < rows; r++)
    for (int col = 0; col < columns; col++) {
      if ((r == 0 && col == 0) || (places.size() / 2 + 1) * clips.size() > BULK_MAX) continue;
      const double ox = col * dx, oz = r * dz;
      places.push_back(cx + ox * c + oz * sn);
      places.push_back(cz - ox * sn + oz * c);
    }
  const int made = static_cast<int>(places.size() / 2);
  return putCopies(ed, clips, places, 0, "ed.step.repeat") ? made : 0;
}

// --- trees --------------------------------------------------------------------------------------------------

std::vector<double> treePlaces(const std::vector<double>& outline, double spacing, uint32_t seed) {
  std::vector<double> out;
  if (outline.size() < 6 || spacing < 1) return out;
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  for (size_t i = 0; i + 1 < outline.size(); i += 2) {
    x0 = std::min(x0, outline[i]);
    x1 = std::max(x1, outline[i]);
    z0 = std::min(z0, outline[i + 1]);
    z1 = std::max(z1, outline[i + 1]);
  }
  // a grid of the spacing, each tree somewhere in the middle half of its cell: evenly scattered, and no two
  // nearer than half the spacing
  Rng rng(seed ? seed : 1);
  for (double z = z0; z < z1; z += spacing) {
    for (double x = x0; x < x1; x += spacing) {
      const double px = x + spacing * (0.25 + 0.5 * rng());
      const double pz = z + spacing * (0.25 + 0.5 * rng());
      if (out.size() / 2 >= BULK_MAX) return out;
      if (pointInRing(px, pz, outline)) {
        out.push_back(round2(px));
        out.push_back(round2(pz));
      }
    }
  }
  return out;
}

int fillTrees(Editor& ed, const std::vector<double>& outline, const TreeFill& fill) {
  const std::vector<double> places = treePlaces(outline, fill.spacing, fill.seed);
  if (places.empty() || fill.kinds.empty()) return 0;
  const PickWorld w = ed.world();
  Rng rng((fill.seed ? fill.seed : 1) * 2654435761u + 7);
  Step s;
  s.label = "ed.step.plant";
  SurfaceHit hit;
  for (size_t i = 0; i + 1 < places.size(); i += 2) {
    const double kindAt = rng(), tall = rng();
    const double x = places[i], z = places[i + 1];
    const double y = ed.standAt(x, z);
    // (no tree in a road: its carriageway, its pavements)
    if (fill.offRoads && w.world && y == y && w.world->surfaceAt(x, z, y + 1.5, hit) && hit.zone != 2) continue;
    const int kind = fill.kinds[std::min(fill.kinds.size() - 1, static_cast<size_t>(kindAt * static_cast<double>(fill.kinds.size())))];
    Json v = Json::makeObject();
    // (a shrub is a shrub however high the wood)
    v.set("h", Json(kind == 2 ? std::round(2 + 2 * tall) : std::round(fill.low + (fill.high - fill.low) * tall)));
    v.set("kind", Json(kind));
    s.ops.push_back(addOp(ed, "tree", std::move(v), x, z));
  }
  if (s.ops.empty()) return 0;
  const int n = static_cast<int>(s.ops.size());
  s.what = countOf(s.ops.size());
  return ed.apply(std::move(s)) ? n : 0;
}

}  // namespace fs::ed
