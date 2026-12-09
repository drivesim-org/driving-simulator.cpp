// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/road.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "core/geom.h"
#include "patch/format.h"
#include "world/cutsanew.h"
#include "world/worldjson.h"
#include "world/xsection.h"

namespace fs::ed {

namespace {

double num(const Json& record, const char* key) { return record.at(key).asNum(); }

int direction(double lf, double lb) { return lf > 0 && lb > 0 ? 0 : lb > 0 ? 2 : 1; }

/** the width of each lane when `n` of them share the carriageway (what the map's build gives a road: tools/mapgen/roads.ts) */
double laneWidth(const Json& record, double n) {
  const double room = num(record, "w") - num(record, "_in");
  if (n <= 0 || !(room > 0)) return num(record, "lw");
  return std::round(room / n * 100) / 100;
}

void put(Json& change, const Json& record, const char* key, const Json& value) {
  if (!patch::sameValue(record.at(key), value)) change.set(key, value);
}

/** lanes per direction, with what follows from them: the lanes' width, and no arrows where their number changed */
void lanes(Json& change, const Json& record, double lf, double lb) {
  put(change, record, "lf", Json(lf));
  put(change, record, "lb", Json(lb));
  put(change, record, "lw", Json(laneWidth(record, lf + lb)));
  if (lf != num(record, "lf")) put(change, record, "tf", Json(""));
  if (lb != num(record, "lb")) put(change, record, "tb", Json(""));
}

/** (R2) a side of the cross-section as the record's member (an object: empty where nothing is said) */
Json sideRecord(const std::shared_ptr<const RoadSideJson>& side) {
  Json j = Json::makeObject();
  if (side) Json::parse(jsonText(*side), j);
  if (!j.isObject()) j = Json::makeObject();
  return j;
}

/** (R2) what of the carriageway is not lanes, by the record's own members */
double marginsOf(const Json& record) {
  double in = 0;
  for (const char* k : {"xl", "xr"}) {
    const Json& x = record.at(k);
    RoadSideJson s;
    if (x.isObject()) {
      if (x.at("p").isNumber()) s.p = static_cast<int>(x.at("p").number);
      if (x.at("po").isNumber()) s.po = static_cast<int>(x.at("po").number);
      if (x.at("pw").isNumber()) s.pw = x.at("pw").number;
      if (x.at("c").isNumber()) s.c = static_cast<int>(x.at("c").number);
      if (x.at("cw").isNumber()) s.cw = x.at("cw").number;
    }
    in += sideInner(&s);
  }
  return in + 2 * (record.at("mg").isNumber() ? record.at("mg").number : 0);
}

}  // namespace

Json roadRecord(const Edge& e) {
  Json r = Json::makeObject();
  r.set("n", Json(e.name));
  r.set("r", Json(e.ref));
  r.set("c", Json(e.cls));
  r.set("mf", Json(e.maxF));
  r.set("mb", Json(e.maxB));
  r.set("z", Json(e.zone));
  r.set("ac", Json(e.access));
  r.set("rw", Json(e.works));
  r.set("lf", Json(e.lanesF));
  r.set("lb", Json(e.lanesB));
  r.set("lw", Json(std::round(e.laneW * 100) / 100));
  r.set("w", Json(std::round(e.width * 100) / 100));
  r.set("sl", Json(std::round(e.swL * 100) / 100));
  r.set("sr", Json(std::round(e.swR * 100) / 100));
  r.set("tf", Json(e.turnF));
  r.set("tb", Json(e.turnB));
  // (what of the carriageway is not lanes: the hard strips, cycle lanes, parking – for sharing out the rest)
  r.set("_in", Json(std::round((e.marginL + e.marginR) * 100) / 100));
  // (R2: the rest of the cross-section – editor/tools/section.h)
  r.set("mg", Json(std::round(e.margin * 100) / 100));
  r.set("md", Json(e.median));
  r.set("xl", sideRecord(e.xl));
  r.set("xr", sideRecord(e.xr));
  for (int bit : {EF_URBAN, EF_LIT, EF_SOLID_CENTER, EF_MARKED, EF_EDGE_LINES, EF_SOLID_LANES, EF_PASSING}) r.set("f&" + std::to_string(bit), Json((e.flags & bit) != 0 ? 1 : 0));
  // (2.4, lane u: its bus lanes – editor/tools/section.h – and "buses only")
  r.set("bl", Json(e.busLanes));
  for (int bit : {NO_ALL, NO_MOTOR, NO_HGV, NO_BUS, NO_BICYCLE, NO_PEDESTRIAN, NO_NOT_BUS}) r.set("no&" + std::to_string(bit), Json((e.no & bit) != 0 ? 1 : 0));
  r.set("dir", Json(direction(e.lanesF, e.lanesB)));
  r.set("closed", Json((e.no & NO_ALL) != 0 ? 1 : 0));
  return r;
}

void roadDirectionAt(Json& record, const Edge& e, double x, double z) {
  PolyProjection at;
  projectOnPolyline(e.pl, x, z, at);
  PolySample s;
  samplePolyline(e.pl, at.s, s);
  record.set("_dx", Json(s.tx));
  record.set("_dz", Json(s.tz));
}

Json roadChange(const Json& record, const std::string& key, const Json& value) {
  Json change = Json::makeObject();
  const double lf = num(record, "lf"), lb = num(record, "lb");
  if (key == "dir") {
    const int to = static_cast<int>(value.asNum());
    const int now = direction(lf, lb);
    if (to == now || to < 0 || to > 2) return change;
    const double mf = num(record, "mf"), mb = num(record, "mb");
    if (to == 0) {
      // both directions again: the lanes shared out, the limit of the one direction for both
      const double n = std::max(2.0, lf + lb);
      const double f = now == 1 ? std::ceil(n / 2) : std::floor(n / 2);
      lanes(change, record, f, n - f);
      put(change, record, now == 1 ? "mb" : "mf", Json(now == 1 ? mf : mb));
    } else {
      // one way: the lanes of the busier direction (a street of one lane each way becomes one lane)
      const double n = std::max(1.0, std::max(lf, lb));
      lanes(change, record, to == 1 ? n : 0, to == 1 ? 0 : n);
      // (the limit that held in the direction that stays – or, turned round, the other's)
      const double limit = now == 0 ? (to == 1 ? mf : mb) : (now == 1 ? mf : mb);
      put(change, record, to == 1 ? "mf" : "mb", Json(limit));
      if (now != 0) {
        // turned round: the arrows on its lanes go with them
        put(change, record, to == 1 ? "tf" : "tb", record.at(to == 1 ? "tb" : "tf"));
        put(change, record, to == 1 ? "tb" : "tf", Json(""));
      }
    }
    return change;
  }
  if (key == "lf" || key == "lb") {
    const double n = std::round(value.asNum());
    const double f = key == "lf" ? n : lf, b = key == "lb" ? n : lb;
    // (a road nobody can drive on is a closed road, not one without lanes)
    if (n < 0 || n > 6 || f + b < 1) return change;
    lanes(change, record, f, b);
    // (a direction that is new drives at the other's limit)
    if (key == "lf" && lf == 0 && n > 0) put(change, record, "mf", record.at("mb"));
    if (key == "lb" && lb == 0 && n > 0) put(change, record, "mb", record.at("mf"));
    return change;
  }
  if (key == "z") {
    const double zone = value.asNum();
    const double was = num(record, "z");
    if (zone == was) return change;
    change.set("z", Json(zone));
    if (zone > 0) {
      put(change, record, "mf", Json(zone));
      put(change, record, "mb", Json(zone));
    } else {
      // out of the zone: the limit of the place where the zone's own still stands
      const double usual = num(record, "f&256") != 0 ? 50 : 100;
      if (num(record, "mf") == was) put(change, record, "mf", Json(usual));
      if (num(record, "mb") == was) put(change, record, "mb", Json(usual));
    }
    return change;
  }
  if (key == "w") {
    // the carriageway from kerb to kerb: its lanes share what the strips beside them leave
    const double w = std::round(value.asNum() * 100) / 100;
    const double room = w - num(record, "_in");
    if (!(room >= 2.2) || w > 40) return change;
    put(change, record, "w", Json(w));
    put(change, record, "lw", Json(std::round(room / std::max(1.0, lf + lb) * 100) / 100));
    return change;
  }
  if (key == "sl" || key == "sr") {
    // (a pavement narrower than a kerbstone and a slab is none)
    double w = std::round(value.asNum() * 100) / 100;
    if (w < 0.5) w = w > num(record, key.c_str()) ? 0.5 : 0;
    if (w > 12) return change;
    put(change, record, key.c_str(), Json(w));
    return change;
  }
  if (key == "closed") {
    put(change, record, "no&1", Json(value.asNum() != 0 ? 1 : 0));
    return change;
  }
  if (key == "mf" || key == "mb") {
    put(change, record, key.c_str(), Json(std::max(0.0, value.asNum())));
    return change;
  }
  if (key.empty() || key[0] == '_' || !record.has(key)) return change;
  put(change, record, key.c_str(), value);
  return change;
}

void roadChanged(Json& record, const Json& change) {
  if (!change.isObject()) return;
  // (a member of a side: "xl.p" – null takes it away)
  for (const auto& m : change.object) patch::setMemberAt(record, m.first, m.second);
  record.set("_in", Json(std::round(marginsOf(record) * 100) / 100));
  record.set("dir", Json(direction(num(record, "lf"), num(record, "lb"))));
  record.set("closed", record.at("no&1"));
}

std::vector<const Edge*> connectedRoads(const Edge& from, bool street) {
  std::vector<const Edge*> out = {&from};
  std::unordered_set<const Edge*> seen = {&from};
  const auto same = [&](const Edge& e) {
    if (!from.name.empty()) return e.name == from.name;
    if (!from.ref.empty()) return e.name.empty() && e.ref == from.ref;
    return false;
  };
  if (street) {
    // every road of the name that hangs together with it
    if (from.name.empty() && from.ref.empty()) return out;
    for (size_t i = 0; i < out.size(); i++) {
      for (const Node* n : {out[i]->a, out[i]->b}) {
        if (!n) continue;
        for (const Arm* arm : n->arms) {
          const Edge* e = arm->edge;
          if (!e || seen.count(e) || !same(*e)) continue;
          seen.insert(e);
          out.push_back(e);
        }
      }
    }
    return out;
  }
  // on through the joints: a junction of two roads is only where the road's record changes
  for (const Node* start : {from.a, from.b}) {
    const Node* n = start;
    const Edge* e = &from;
    while (n && !n->stub && n->arms.size() == 2) {
      const Edge* next = n->arms[0]->edge == e ? n->arms[1]->edge : n->arms[0]->edge;
      if (!next || seen.count(next)) break;
      seen.insert(next);
      out.push_back(next);
      n = next->a == n ? next->b : next->a;
      e = next;
    }
  }
  return out;
}

CutChanges junctionCutsFor(World& world, const std::vector<std::pair<int, Json>>& changes) {
  CutChanges out;
  // the roads as wide as they are going to be, and the junctions at their ends
  std::vector<RoadWidths> widths;
  std::vector<Node*> nodes;
  for (const auto& ch : changes) {
    const Json& c = ch.second;
    if (!c.isObject() || (c.at("w").isNull() && c.at("sl").isNull() && c.at("sr").isNull())) continue;
    const Edge* e = world.edges[ch.first];
    if (!e) continue;
    widths.push_back({e, c.at("w").isNumber() ? c.at("w").number : e->width, c.at("sl").isNumber() ? c.at("sl").number : e->swL, c.at("sr").isNumber() ? c.at("sr").number : e->swR});
    for (Node* n : {e->a, e->b})
      if (n && !n->stub && std::find(nodes.begin(), nodes.end(), n) == nodes.end()) nodes.push_back(n);
  }
  if (nodes.empty()) return out;
  const auto cm = [](double v) { return std::round(v * 100) / 100; };
  // every road of these junctions: where it ends at a and at b – as it does now, then as the junctions say anew
  struct Ends {
    const Edge* e = nullptr;
    double ca = 0, cb = 0;
  };
  std::vector<Ends> ends;
  const auto endsOf = [&](const Edge* e) -> Ends& {
    for (Ends& x : ends)
      if (x.e == e) return x;
    ends.push_back({e, e->cutA, e->cutB});
    return ends.back();
  };
  for (Node* n : nodes) {
    const CutsAnew anew = cutsAnew(*n, widths);
    for (size_t i = 0; i < n->arms.size(); i++) {
      const Arm& arm = *n->arms[i];
      Ends& x = endsOf(arm.edge);
      (arm.out ? x.ca : x.cb) = anew.cut[i];
    }
    bool same = anew.fr.size() == n->fr.size();
    for (size_t i = 0; same && i < anew.fr.size(); i++) same = std::abs(anew.fr[i] - n->fr[i]) < 0.005;
    if (same) continue;
    CutChanges::Of of;
    of.id = n->id;
    Json now = Json::makeArray(), was = Json::makeArray();
    for (double r : anew.fr) now.array.push_back(Json(r));
    for (double r : n->fr) was.array.push_back(Json(cm(r)));
    of.v.set("fr", std::move(now));
    of.was.set("fr", std::move(was));
    out.nodes.push_back(std::move(of));
  }
  for (Ends& x : ends) {
    // (an edge shorter than the sum of its cuts keeps a sliver of ribbon – as `computeAllCuts` leaves it)
    if (x.ca + x.cb > x.e->len - 0.2) {
      const double k = std::max(0.0, x.e->len - 0.2) / (x.ca + x.cb);
      x.ca = std::floor(x.ca * k * 100) / 100;
      x.cb = std::floor(x.cb * k * 100) / 100;
    }
    CutChanges::Of of;
    of.id = x.e->id;
    if (std::abs(x.ca - x.e->cutA) >= 0.005) {
      of.v.set("ca", Json(x.ca));
      of.was.set("ca", Json(cm(x.e->cutA)));
    }
    if (std::abs(x.cb - x.e->cutB) >= 0.005) {
      of.v.set("cb", Json(x.cb));
      of.was.set("cb", Json(cm(x.e->cutB)));
    }
    if (of.v.object.size() > 0) out.edges.push_back(std::move(of));
  }
  return out;
}

}  // namespace fs::ed
