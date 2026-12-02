// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/road.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "core/geom.h"
#include "patch/format.h"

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
  for (int bit : {EF_URBAN, EF_LIT, EF_SOLID_CENTER, EF_MARKED, EF_EDGE_LINES}) r.set("f&" + std::to_string(bit), Json((e.flags & bit) != 0 ? 1 : 0));
  for (int bit : {NO_ALL, NO_MOTOR, NO_HGV, NO_BUS, NO_BICYCLE, NO_PEDESTRIAN}) r.set("no&" + std::to_string(bit), Json((e.no & bit) != 0 ? 1 : 0));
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
  for (const auto& m : change.object) record.set(m.first, m.second);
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

}  // namespace fs::ed
