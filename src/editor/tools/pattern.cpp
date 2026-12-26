// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/pattern.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/collision.h"
#include "editor/tools/section.h"
#include "platform/plat.h"
#include "spatial/grid.h"

namespace fs::ed {

namespace {

double r2(double v) { return std::round(v * 100) / 100; }

std::string tileHere(double x, double z) { return tileKey(gridIndex(x, TILE), gridIndex(z, TILE)); }

/** a kind that can be put down as a copy */
bool copyable(const std::string& kind) { return placedKind(kind) || kind == "collider"; }

/** an `add` of a thing of `kind` like `v` at a place, standing where things stand there */
patch::Op addAt(Editor& ed, const std::string& kind, Json v, double x, double z) {
  x = r2(x);
  z = r2(z);
  const double yRef = v.at("y").isNumber() ? v.at("y").number : JS_NAN;
  v.set("x", Json(x));
  v.set("z", Json(z));
  const double y = ed.standAt(x, z, yRef);
  if (y == y) v.set("y", Json(r2(y)));
  else v.object.erase("y");
  // (a shape's name and the thing it was put round are not copied)
  if (kind == "collider") v.object.erase("of");
  patch::Op o;
  o.op = "add";
  o.id = ed.session.newThingId();
  o.k = kind;
  o.v = std::move(v);
  return o;
}

/** turned the way a yaw turns: counter-clockwise seen from above, with z to the south */
void turnBy(double dx, double dz, double turn, double& ox, double& oz) {
  const double c = std::cos(turn), s = std::sin(turn);
  ox = dx * c + dz * s;
  oz = -dx * s + dz * c;
}

Json clipJson(const Clip& c) {
  Json j = Json::makeObject();
  j.set("k", Json(c.kind));
  j.set("v", c.v);
  j.set("dx", Json(r2(c.dx)));
  j.set("dz", Json(r2(c.dz)));
  return j;
}

Clip clipFrom(const Json& j) {
  Clip c;
  c.kind = j.at("k").asStr();
  c.v = j.at("v");
  c.dx = j.at("dx").isNumber() ? j.at("dx").number : 0;
  c.dz = j.at("dz").isNumber() ? j.at("dz").number : 0;
  return c;
}

/** the middle of the things that can be copied */
bool middle(const std::vector<Thing>& things, double& x, double& z) {
  x = z = 0;
  size_t n = 0;
  for (const Thing& t : things)
    if (copyable(t.kind) && t.editable()) {
      x += t.x;
      z += t.z;
      n++;
    }
  if (!n) return false;
  x /= static_cast<double>(n);
  z /= static_cast<double>(n);
  return true;
}

/** a building's spec now, and whether a patch made it anew already (as building.cpp's `selectedBuilding`) */
bool buildingSpecOf(const Editor& ed, const Thing& t, BuildingSpec& spec, bool& remade) {
  if (t.kind != "building" || !t.editable() || !ed.host().tiles || !ed.host().patches) return false;
  const std::vector<std::string> keys = bakedTiles(t.ref);
  if (keys.empty()) return false;
  const auto it = ed.host().tiles->tiles.find(keys[0]);
  if (it == ed.host().tiles->tiles.end()) return false;
  const LoadedTile& tile = *it->second;
  remade = false;
  if (!t.ref.p.empty()) {
    for (const Remade& m : remadeBuildings(*ed.host().patches, tile))
      if (m.made == t.ref.p) {
        spec = m.spec;
        remade = true;
        return true;
      }
    return false;
  }
  const long ring = findBuilding(tile, t.ref, true);
  if (ring < 0) return false;
  for (const Remade& m : remadeBuildings(*ed.host().patches, tile))
    if (m.ring == static_cast<size_t>(ring)) {
      spec = m.spec;
      remade = true;
    }
  if (!remade) spec = measureBuilding(tile, static_cast<size_t>(ring));
  return true;
}

double wallLength(const BuildingSpec& s, size_t wall) {
  const size_t n = s.p.size() / 2;
  if (n < 2) return 0;
  const size_t i = wall % n, j = (i + 1) % n;
  return std::hypot(s.p[j * 2] - s.p[i * 2], s.p[j * 2 + 1] - s.p[i * 2 + 1]);
}

/** a detail on a wall (wall, along, width, …) put on the same wall of another outline, as far along it in share */
std::optional<std::array<double, 4>> onWall(const BuildingSpec& from, const BuildingSpec& to, const std::optional<std::array<double, 4>>& d) {
  if (!d) return std::nullopt;
  const size_t nf = from.p.size() / 2, nt = to.p.size() / 2;
  if (nf < 3 || nt < 3) return std::nullopt;
  std::array<double, 4> out = *d;
  const size_t wall = static_cast<size_t>(std::max(0.0, (*d)[0])) % nt;
  const double lf = wallLength(from, static_cast<size_t>(std::max(0.0, (*d)[0]))), lt = wallLength(to, wall);
  if (lt < (*d)[2] + 0.2) return std::nullopt;
  const double share = lf > 0 ? (*d)[1] / lf : 0.5;
  out[0] = static_cast<double>(wall);
  out[1] = r2(std::clamp(share * lt, (*d)[2] / 2 + 0.1, lt - (*d)[2] / 2 - 0.1));
  return out;
}

}  // namespace

// --- fill an area ---------------------------------------------------------------------------------------------

std::vector<double> fillPlaces(const std::vector<double>& outline, double spacing, bool rows, double jitter, double turn, uint32_t seed) {
  if (outline.size() < 6 || spacing < 0.5) return {};
  if (!rows) return treePlaces(outline, spacing, seed);
  jitter = std::clamp(jitter, 0.0, 0.45);
  // the outline seen in the rows' own frame (turned back by `turn` round its first corner): a grid there
  const double ox = outline[0], oz = outline[1];
  std::vector<double> local;
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  for (size_t i = 0; i + 1 < outline.size(); i += 2) {
    double lx = 0, lz = 0;
    turnBy(outline[i] - ox, outline[i + 1] - oz, -turn, lx, lz);
    local.insert(local.end(), {lx, lz});
    x0 = std::min(x0, lx);
    x1 = std::max(x1, lx);
    z0 = std::min(z0, lz);
    z1 = std::max(z1, lz);
  }
  // (the grid centred in the outline's box: the rows lie evenly from edge to edge)
  const double sx = x0 + std::fmod(x1 - x0, spacing) / 2, sz = z0 + std::fmod(z1 - z0, spacing) / 2;
  Rng rng(seed ? seed : 1);
  std::vector<double> out;
  for (double z = sz; z <= z1 + 1e-9; z += spacing)
    for (double x = sx; x <= x1 + 1e-9; x += spacing) {
      const double jx = jitter > 0 ? (rng() * 2 - 1) * jitter * spacing : 0, jz = jitter > 0 ? (rng() * 2 - 1) * jitter * spacing : 0;
      const double lx = x + jx, lz = z + jz;
      if (!pointInRing(lx, lz, local)) continue;
      double wx = 0, wz = 0;
      turnBy(lx, lz, turn, wx, wz);
      out.push_back(r2(ox + wx));
      out.push_back(r2(oz + wz));
      if (out.size() / 2 >= BULK_MAX) return out;
    }
  return out;
}

Clip fillClip(const std::string& what) {
  Clip c;
  c.v = Json::makeObject();
  if (what.rfind("object:", 0) == 0) {
    c.kind = "object";
    c.v.set("k", Json(what.substr(7)));
  } else if (what == "tree") {
    c.kind = "tree";
    c.v.set("h", Json(10));
    c.v.set("kind", Json(0));
  } else if (what == "parked") {
    c.kind = "parked";
    c.v.set("model", Json(1));
    c.v.set("colour", Json(0));
  } else {
    c.kind = what;
  }
  return c;
}

int fillArea(Editor& ed, const std::vector<double>& outline, const FillSpec& fill) {
  if (fill.clips.empty()) return 0;
  const std::vector<double> places = fillPlaces(outline, fill.spacing, fill.rows, fill.jitter, fill.turn, fill.seed);
  if (places.empty()) return 0;
  const PickWorld w = ed.world();
  Step s;
  s.label = "ed.step.fill";
  SurfaceHit hit;
  int made = 0;
  for (size_t p = 0; p + 1 < places.size() && s.ops.size() + fill.clips.size() <= BULK_MAX; p += 2) {
    const double x = places[p], z = places[p + 1];
    const double y = ed.standAt(x, z);
    // (none on a road: its carriageway, its pavements)
    if (fill.offRoads && w.world && y == y && w.world->surfaceAt(x, z, y + 1.5, hit) && hit.zone != 2) continue;
    for (const Clip& clip : fill.clips) {
      Json v = clip.v;
      double dx = 0, dz = 0;
      turnBy(clip.dx, clip.dz, fill.turn, dx, dz);
      if (fill.turn != 0 && (v.at("yaw").isNumber() || clip.kind == "object" || clip.kind == "sign" || clip.kind == "parked" || clip.kind == "collider"))
        v.set("yaw", Json(std::round(((v.at("yaw").isNumber() ? v.at("yaw").number : 0) + fill.turn) * 10000) / 10000));
      s.ops.push_back(addAt(ed, clip.kind, std::move(v), x + dx, z + dz));
    }
    made++;
  }
  if (s.ops.empty()) return 0;
  s.what = std::to_string(made);
  return ed.apply(std::move(s)) ? made : 0;
}

// --- mirror ---------------------------------------------------------------------------------------------------

std::array<double, 4> mirrorAxis(const Editor& ed, const std::vector<Thing>& things, bool& road) {
  road = false;
  double cx = 0, cz = 0;
  if (!middle(things, cx, cz)) return {0, 0, 0, 1};
  const PickWorld w = ed.world();
  if (w.world) {
    const double reach = 40;
    const Edge* best = nullptr;
    PolyProjection bestP;
    bestP.d2 = reach * reach;
    PolyProjection proj;
    w.world->edgesInBox(cx - reach, cz - reach, cx + reach, cz + reach, [&](const Edge& e) {
      projectOnPolyline(e.pl, cx, cz, proj);
      if (proj.d2 < bestP.d2) {
        bestP = proj;
        best = &e;
      }
    });
    if (best) {
      PolySample at;
      samplePolyline(best->pl, bestP.s, at);
      const double l = std::hypot(at.tx, at.tz);
      if (l > 1e-9) {
        road = true;
        return {at.x, at.z, at.tx / l, at.tz / l};
      }
    }
  }
  return {cx, cz, 0, 1};
}

bool mirrorThings(Editor& ed, const std::vector<Thing>& things, double ax, double az, double dx, double dz, bool copy) {
  const double l = std::hypot(dx, dz);
  if (l < 1e-9) return false;
  dx /= l;
  dz /= l;
  Step s;
  s.label = copy ? "ed.step.mirrorCopy" : "ed.step.mirror";
  int n = 0;
  for (const Thing& t : things) {
    if (!t.editable() || !copyable(t.kind) || s.ops.size() + 2 > BULK_MAX) continue;
    // the place across the line
    const double px = t.x - ax, pz = t.z - az;
    const double along = px * dx + pz * dz;
    const double x = r2(ax + 2 * along * dx - px), z = r2(az + 2 * along * dz - pz);
    Json v = t.record;
    // the facing mirrored: forward (-sin yaw, -cos yaw) reflected in the line
    if (v.at("yaw").isNumber() || t.kind == "object" || t.kind == "sign" || t.kind == "parked" || t.kind == "collider") {
      const double yaw = v.at("yaw").isNumber() ? v.at("yaw").number : 0;
      const double fx = -std::sin(yaw), fz = -std::cos(yaw);
      const double fa = fx * dx + fz * dz;
      const double mx = 2 * fa * dx - fx, mz = 2 * fa * dz - fz;
      const double yawM = std::atan2(-mx, -mz);
      v.set("yaw", Json(std::round(yawM * 10000) / 10000));
    }
    if (std::hypot(x - t.x, z - t.z) < 0.01 && !copy && patch::sameValue(v.at("yaw"), t.record.at("yaw"))) continue;
    if (copy) {
      s.ops.push_back(addAt(ed, t.kind, std::move(v), x, z));
    } else if (tileHere(x, z) == tileHere(t.x, t.z)) {
      patch::Op o;
      o.op = "set";
      o.t = t.ref;
      o.v = Json::makeObject();
      o.was = Json::makeObject();
      const double y = ed.standAt(x, z, t.y);
      Json put = Json::makeObject();
      put.set("x", Json(x));
      put.set("z", Json(z));
      if (y == y) put.set("y", Json(r2(y)));
      if (v.at("yaw").isNumber()) put.set("yaw", v.at("yaw"));
      for (const auto& m : put.object)
        if (!patch::sameValue(m.second, t.record.at(m.first))) {
          o.v.set(m.first, m.second);
          o.was.set(m.first, t.record.at(m.first));
        }
      if (o.v.object.empty()) continue;
      s.ops.push_back(std::move(o));
    } else {
      // (into another tile: gone from this one, new in that one)
      patch::Op del;
      del.op = "del";
      del.t = t.ref;
      s.ops.push_back(std::move(del));
      s.ops.push_back(addAt(ed, t.kind, std::move(v), x, z));
    }
    n++;
  }
  if (s.ops.empty()) return false;
  s.what = std::to_string(n);
  // (moved: nothing stays selected that may be another thing now)
  if (!copy) {
    ed.others.clear();
    ed.select(std::nullopt);
  }
  return ed.apply(std::move(s));
}

// --- copies of what one has onto others -----------------------------------------------------------------------

bool copySection(Editor& ed) {
  if (!ed.selected || ed.selected->kind != "edge" || ed.others.empty()) return false;
  const PickWorld w = ed.world();
  const Thing from = *ed.selected;
  const Section s = sectionOf(from.record);
  // the way the first road runs, to know which of the others run the other way round
  double fx = 0, fz = 0;
  const auto wayOf = [&](const Thing& road, double& x, double& z) {
    x = z = 0;
    const Edge* e = w.world && road.ref.n >= 0 ? w.world->edges[road.ref.n] : nullptr;
    if (!e || e->len <= 0) return false;
    PolyProjection p;
    projectOnPolyline(e->pl, road.x, road.z, p);
    PolySample at;
    samplePolyline(e->pl, p.s, at);
    x = at.tx;
    z = at.tz;
    return true;
  };
  wayOf(from, fx, fz);
  return ed.changeRoads([&](const Thing& road) {
    if (patch::sameThing(road.ref, from.ref)) return Json::makeObject();
    double rx = 0, rz = 0;
    // (side by side: the other road's course at its own place; a road the other way round gets the section turned)
    const bool against = wayOf(road, rx, rz) && rx * fx + rz * fz < 0;
    return sectionChange(road.record, against ? turned(s) : s);
  });
}

int copyFacade(Editor& ed, const Thing& from, const std::vector<Thing>& to) {
  BuildingSpec src;
  bool srcRemade = false;
  if (!buildingSpecOf(ed, from, src, srcRemade)) return 0;
  Step step;
  step.label = "ed.step.facadeCopy";
  int n = 0;
  for (const Thing& t : to) {
    if (t.kind != "building" || patch::sameThing(t.ref, from.ref)) continue;
    BuildingSpec spec;
    bool remade = false;
    if (!buildingSpecOf(ed, t, spec, remade)) continue;
    BuildingSpec next = spec;
    // --- 2.6 lane b --- (a building of the map changed for the first time stays the map's own: building_keep.h)
    if (!remade) next.keep = true;
    // --- 2.6 lane b: end ---
    next.win = src.win;
    next.st = src.st;
    next.wc = src.wc;
    next.rs = src.rs;
    next.rc = src.rc;
    next.steps = src.steps;
    next.door = onWall(src, spec, src.door);
    next.balc = onWall(src, spec, src.balc);
    next.shop = onWall(src, spec, src.shop);
    // (lane B, B2 2.4.0: the walls' own facades – each onto the wall of the same place in the outline, at the same share of its length)
    next.fw.clear();
    {
      const size_t ns = src.p.size() / 2, nt = spec.p.size() / 2;
      const auto len = [](const std::vector<double>& p, size_t i) {
        const size_t n = p.size() / 2, j = (i + 1) % n;
        return std::hypot(p[j * 2] - p[i * 2], p[j * 2 + 1] - p[i * 2 + 1]);
      };
      for (const auto& [wall, f] : src.fw) {
        if (wall >= ns || wall >= nt) continue;
        const double k = len(spec.p, wall) / std::max(0.1, len(src.p, wall));
        WallFacade g = f;
        for (auto& q : g.one) q[0] *= k;
        for (auto& q : g.doors) q[0] *= k;
        for (auto& q : g.balc) q[0] *= k;
        for (auto& q : g.shops) q[0] *= k;
        // --- 2.6 lane b --- (the wall's materials come along whole; its line at the same share of the length)
        if (g.split >= 0) g.split *= k;
        // --- 2.6 lane b: end ---
        next.fw[wall] = std::move(g);
      }
    }
    // (a door or a balcony needs windows beside it: the rule of the facade, or the usual one)
    // --- 2.6 lane b --- (walls that are only painted need none; a kept building's walls have the map's windows)
    bool laid = false;
    for (const auto& w : next.fw) laid = laid || w.second.detailed();
    if (!next.win && !next.keep && (next.door || next.balc || next.shop || laid)) next.win = defaultWindows();
    // --- 2.6 lane b: end ---
    const Json now = specRecord(spec), after = specRecord(next);
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    bool any = false;
    for (const auto& m : after.object) {
      const bool differs = m.second.stringify() != now.at(m.first).stringify();
      any = any || (differs && !(m.first == "keep" && !remade));  // (2.6 lane b: kept is no change by itself)
      // (the first change of one of the map's says the whole building)
      if (!remade || differs) {
        o.v.set(m.first, m.second);
        o.was.set(m.first, now.at(m.first));
      }
    }
    // (lane B, 2.4.0: a member it had and has no more – its walls' own facades – is written as none)
    for (const auto& m : now.object) {
      if (after.has(m.first) || m.second.isNull()) continue;
      any = true;
      o.v.set(m.first, Json());
      o.was.set(m.first, m.second);
    }
    if (!any) continue;
    step.ops.push_back(std::move(o));
    n++;
  }
  if (step.ops.empty()) return 0;
  step.what = std::to_string(n);
  return ed.apply(std::move(step)) ? n : 0;
}

// --- stamps ---------------------------------------------------------------------------------------------------

std::vector<Clip> stampClips(const std::vector<Thing>& things) {
  std::vector<Clip> out;
  double cx = 0, cz = 0;
  if (!middle(things, cx, cz)) return out;
  for (const Thing& t : things) {
    if (!t.editable() || !copyable(t.kind)) continue;
    Clip c;
    c.kind = t.kind;
    c.v = t.record;
    c.v.object.erase("x");
    c.v.object.erase("z");
    c.v.object.erase("of");
    c.dx = r2(t.x - cx);
    c.dz = r2(t.z - cz);
    out.push_back(std::move(c));
  }
  return out;
}

std::vector<Stamp> stamps() {
  std::vector<Stamp> out;
  const std::optional<std::string> text = plat::localStorage().getItem(STAMPS_KEY);
  Json j;
  if (!text || !Json::parse(*text, j) || !j.isArray()) return out;
  for (const Json& s : j.array) {
    Stamp st;
    st.name = s.at("name").asStr();
    if (s.at("clips").isArray())
      for (const Json& c : s.at("clips").array) st.clips.push_back(clipFrom(c));
    if (!st.name.empty() && !st.clips.empty()) out.push_back(std::move(st));
  }
  return out;
}

namespace {
bool keepStamps(const std::vector<Stamp>& all) {
  Json j = Json::makeArray();
  for (const Stamp& s : all) {
    Json one = Json::makeObject();
    one.set("name", Json(s.name));
    Json clips = Json::makeArray();
    for (const Clip& c : s.clips) clips.push(clipJson(c));
    one.set("clips", std::move(clips));
    j.push(std::move(one));
  }
  return plat::localStorage().setItem(STAMPS_KEY, j.stringify());
}
}  // namespace

bool saveStamp(const std::string& name, const std::vector<Clip>& clips) {
  if (name.empty() || clips.empty() || clips.size() > BULK_MAX) return false;
  std::vector<Stamp> all = stamps();
  std::erase_if(all, [&](const Stamp& s) { return s.name == name; });
  all.push_back(Stamp{name.substr(0, 60), clips});
  return keepStamps(all);
}

bool deleteStamp(const std::string& name) {
  std::vector<Stamp> all = stamps();
  const size_t before = all.size();
  std::erase_if(all, [&](const Stamp& s) { return s.name == name; });
  return all.size() != before && keepStamps(all);
}

}  // namespace fs::ed
