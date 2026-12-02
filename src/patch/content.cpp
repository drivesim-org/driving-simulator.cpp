// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/content.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace fs::patch {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }
double round3(double v) { return std::round(v * 1000) / 1000; }

}  // namespace

bool gameContentKind(const std::string& k) { return k == "price" || k == "route" || k == "works"; }

bool FuelPriceRule::of(const std::string& osmId, double sx, double sz) const {
  if (!osm.empty() && !osmId.empty()) return osm == osmId;
  return std::hypot(x - sx, z - sz) <= 40;
}

bool validRouteId(const std::string& id) {
  if (id.size() < 2 || id.size() > 40) return false;
  for (char c : id)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
  return true;
}

Op priceOp(const std::string& id, const FuelPriceRule& r) {
  Op o;
  o.op = "content";
  o.k = "price";
  o.id = id;
  o.v = Json::makeObject();
  if (!r.osm.empty()) o.v.set("osm", Json(r.osm));
  o.v.set("x", Json(round2(r.x)));
  o.v.set("z", Json(round2(r.z)));
  Json prices = Json::makeObject();
  for (const auto& [fuel, price] : r.prices) prices.set(fuel, Json(round3(price)));
  o.v.set("prices", std::move(prices));
  return o;
}

Op routeOp(const std::string& id, const RouteRule& r) {
  Op o;
  o.op = "content";
  o.k = "route";
  o.id = id;
  o.v = Json::makeObject();
  o.v.set("id", Json(r.id));
  if (!r.name.empty()) o.v.set("name", Json(r.name));
  if (!r.desc.empty()) o.v.set("desc", Json(r.desc));
  if (!r.replaces.empty()) o.v.set("replaces", Json(r.replaces));
  if (r.off) o.v.set("off", Json(true));
  Json points = Json::makeArray();
  for (const RoutePlace& p : r.points) {
    Json j = Json::makeObject();
    j.set("x", Json(round2(p.x)));
    j.set("z", Json(round2(p.z)));
    if (!p.road.empty() && p.road != "street") j.set("road", Json(p.road));
    points.push(std::move(j));
  }
  o.v.set("points", std::move(points));
  return o;
}

Op worksOp(const std::string& id, const WorksSite& s) {
  Op o;
  o.op = "content";
  o.k = "works";
  o.id = id;
  o.v = Json::makeObject();
  o.v.set("x", Json(round2(s.x)));
  o.v.set("z", Json(round2(s.z)));
  o.v.set("len", Json(round2(s.len)));
  return o;
}

Op contentGone(const std::string& kind, const std::string& p, double x, double z) {
  Op o;
  o.op = "del";
  o.t.k = kind;
  o.t.p = p;
  if (x == x && z == z) o.t.at = {round2(x), round2(z)};
  return o;
}

void readContent(const PatchSet& set, std::vector<FuelPriceRule>& prices, std::vector<RouteRule>& routes, std::vector<WorksSite>& works) {
  prices.clear();
  routes.clear();
  works.clear();
  std::unordered_set<std::string> gone;
  for (const Loaded& l : set.patches)
    for (const Op& o : l.doc->ops)
      if (o.op == "del" && gameContentKind(o.t.k) && !o.t.p.empty()) gone.insert(o.t.k + " " + o.t.p);
  for (const Loaded& l : set.patches) {
    for (const Op& o : l.doc->ops) {
      if (o.op != "content" || !gameContentKind(o.k) || !o.v.isObject()) continue;
      const std::string p = o.id.empty() ? std::string() : l.doc->id + ":" + o.id;
      if (!p.empty() && gone.count(o.k + " " + p)) continue;
      const Json& v = o.v;
      if (o.k == "price") {
        FuelPriceRule r;
        r.p = p;
        r.osm = v.at("osm").asStr();
        r.x = v.at("x").asNum();
        r.z = v.at("z").asNum();
        r.mine = l.mine;
        if (v.at("prices").isObject())
          for (const auto& m : v.at("prices").object)
            if (m.second.isNumber() && m.second.number > 0 && m.second.number < 100) r.prices[std::string(m.first)] = m.second.number;
        if (!(r.x == r.x) || !(r.z == r.z) || r.prices.empty()) continue;
        // (the later one of a station holds)
        std::erase_if(prices, [&](const FuelPriceRule& before) { return before.of(r.osm, r.x, r.z); });
        prices.push_back(std::move(r));
      } else if (o.k == "route") {
        RouteRule r;
        r.p = p;
        r.id = v.at("id").asStr();
        r.name = v.at("name").asStr();
        r.desc = v.at("desc").asStr();
        r.replaces = v.at("replaces").asStr();
        r.off = v.at("off").isBool() && v.at("off").boolean;
        r.mine = l.mine;
        if (v.at("points").isArray())
          for (const Json& j : v.at("points").array) {
            RoutePlace place;
            place.x = j.at("x").asNum();
            place.z = j.at("z").asNum();
            const std::string road = j.at("road").asStr();
            if (road == "motorway" || road == "rural") place.road = road;
            if (place.x == place.x && place.z == place.z) r.points.push_back(std::move(place));
          }
        if (!validRouteId(r.id) || (!r.off && r.points.size() < 2)) continue;
        std::erase_if(routes, [&](const RouteRule& before) { return before.id == r.id; });
        routes.push_back(std::move(r));
      } else {
        WorksSite s;
        s.p = p;
        s.x = v.at("x").asNum();
        s.z = v.at("z").asNum();
        s.len = v.at("len").isNumber() ? std::max(10.0, std::min(400.0, v.at("len").number)) : 30;
        s.mine = l.mine;
        if (!(s.x == s.x) || !(s.z == s.z)) continue;
        std::erase_if(works, [&](const WorksSite& before) { return std::hypot(before.x - s.x, before.z - s.z) < 1; });
        works.push_back(std::move(s));
      }
    }
  }
}

bool Content::sync(const PatchSet& set) {
  // (the list is also emptied without a count – when another map is opened: how many patches there are says so)
  const uint64_t now = set.version * 4096 + set.patches.size();
  if (seen_ == now) return false;
  seen_ = now;
  readContent(set, prices, routes, works);
  version++;
  return true;
}

const FuelPriceRule* Content::station(const std::string& osm, double x, double z) const {
  for (size_t i = prices.size(); i-- > 0;)
    if (prices[i].of(osm, x, z)) return &prices[i];
  return nullptr;
}

std::optional<double> Content::price(const std::string& osm, double x, double z, const std::string& fuel) const {
  const FuelPriceRule* r = station(osm, x, z);
  if (!r) return std::nullopt;
  const auto it = r->prices.find(fuel);
  return it == r->prices.end() ? std::nullopt : std::optional<double>(it->second);
}

const RouteRule* Content::route(const std::string& id) const {
  for (const RouteRule& r : routes)
    if (r.id == id) return &r;
  return nullptr;
}

const WorksSite* Content::worksNear(double x, double z, double within) const {
  const WorksSite* best = nullptr;
  double bestD = within;
  for (const WorksSite& s : works) {
    const double d = std::hypot(s.x - x, s.z - z);
    if (d <= bestD) {
      bestD = d;
      best = &s;
    }
  }
  return best;
}

}  // namespace fs::patch
