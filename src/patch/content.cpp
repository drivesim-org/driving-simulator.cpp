// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/content.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace fs::patch {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }
double round3(double v) { return std::round(v * 1000) / 1000; }

}  // namespace

bool gameContentKind(const std::string& k) { return k == "price" || k == "route" || k == "works" || k == "lesson" || k == "yard"; }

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
  // (2.6 lane x: an offset from the price it would have; what it sells)
  if (!r.off.empty()) {
    Json off = Json::makeObject();
    for (const auto& [fuel, by] : r.off) off.set(fuel, Json(round3(by)));
    o.v.set("off", std::move(off));
  }
  if (!r.sells.empty()) {
    Json sells = Json::makeArray();
    for (const std::string& f : r.sells) sells.push(Json(f));
    o.v.set("sells", std::move(sells));
  }
  // (2.6.x lane editor: the price sign moved)
  if (r.sign) {
    Json sign = Json::makeArray();
    sign.push(Json(round2((*r.sign)[0])));
    sign.push(Json(round2((*r.sign)[1])));
    sign.push(Json(round3((*r.sign)[2])));
    o.v.set("sign", std::move(sign));
  }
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
  // (2.6 lane x: its kind, its name and description in other languages)
  if (!r.kind.empty()) o.v.set("kind", Json(r.kind));
  if (!r.words.empty()) {
    Json words = Json::makeObject();
    for (const auto& [lang, w] : r.words) {
      Json one = Json::makeObject();
      if (!w.first.empty()) one.set("name", Json(w.first));
      if (!w.second.empty()) one.set("desc", Json(w.second));
      words.set(lang, std::move(one));
    }
    o.v.set("words", std::move(words));
  }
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
        // (2.6 lane x)
        if (v.at("off").isObject())
          for (const auto& m : v.at("off").object)
            if (m.second.isNumber() && std::abs(m.second.number) > 1e-9 && std::abs(m.second.number) < 5) r.off[std::string(m.first)] = m.second.number;
        if (v.at("sells").isArray())
          for (const Json& f : v.at("sells").array)
            if (!f.asStr().empty() && f.asStr().size() < 20) r.sells.push_back(f.asStr());
        // (2.6.x lane editor: the price sign moved – within 150 m of the station's middle)
        if (v.at("sign").isArray() && v.at("sign").array.size() == 3) {
          const auto& a = v.at("sign").array;
          const double sx = a[0].asNum(), sz = a[1].asNum(), syaw = a[2].asNum();
          if (sx == sx && sz == sz && syaw == syaw && std::hypot(sx - r.x, sz - r.z) < 150) r.sign = std::array<double, 3>{sx, sz, syaw};
        }
        if (!(r.x == r.x) || !(r.z == r.z) || (r.prices.empty() && r.off.empty() && r.sells.empty() && !r.sign)) continue;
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
        // (2.6 lane x)
        if (v.at("kind").asStr() == "tour" || v.at("kind").asStr() == "exam") r.kind = v.at("kind").asStr();
        if (v.at("words").isObject())
          for (const auto& m : v.at("words").object)
            if (m.second.isObject() && (!m.second.at("name").asStr().empty() || !m.second.at("desc").asStr().empty())) r.words[std::string(m.first)] = {m.second.at("name").asStr(), m.second.at("desc").asStr()};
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
      } else if (o.k == "works") {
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
  readLessons(set, lessons, places);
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

// --- 2.6 lane x ---
double Content::offset(const std::string& osm, double x, double z, const std::string& fuel) const {
  const FuelPriceRule* r = station(osm, x, z);
  if (!r) return 0;
  const auto it = r->off.find(fuel);
  return it == r->off.end() ? 0 : it->second;
}

std::optional<std::vector<std::string>> Content::sells(const std::string& osm, double x, double z) const {
  const FuelPriceRule* r = station(osm, x, z);
  if (!r || r->sells.empty()) return std::nullopt;
  return r->sells;
}
// --- 2.6 lane x: end ---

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

// --- 2.5, G1: lessons and test places -------------------------------------------------------------------

namespace {

bool oneOf(const std::vector<std::string>& list, const std::string& x) { return std::find(list.begin(), list.end(), x) != list.end(); }

Json words(const std::vector<std::string>& list) {
  Json a = Json::makeArray();
  for (const std::string& s : list) a.push(Json(s));
  return a;
}

std::vector<std::string> wordsOf(const Json& a, const std::vector<std::string>* allowed, size_t max) {
  std::vector<std::string> out;
  if (!a.isArray()) return out;
  for (const Json& j : a.array) {
    if (!j.isString() || out.size() >= max) continue;
    if (allowed && !oneOf(*allowed, j.str)) continue;
    out.push_back(j.str);
  }
  return out;
}

double num(const Json& v, const char* key, double fallback) {
  const Json& j = v.at(key);
  return j.isNumber() && std::isfinite(j.number) ? j.number : fallback;
}

}  // namespace

bool validContentId(const std::string& id) { return validRouteId(id); }

LessonRule newLesson(const std::string& id, const std::string& title) {
  LessonRule r;
  r.id = id;
  r.title = title;
  r.kind = "route";
  r.targets = {"rbl", "home"};
  return r;
}

TestPlaceRule newTestPlace(const std::string& id, const std::string& name, double x, double z) {
  TestPlaceRule r;
  r.id = id;
  r.name = name;
  r.x = round2(x);
  r.z = round2(z);
  r.len = 60;
  r.wid = 24;
  // in at the west end facing east (game/drills.h EAST), the box at the east end, a gate of cones half-way
  r.su = -22;
  r.sw = 0;
  r.syaw = -3.141592653589793 / 2;
  r.goal = {18, 24, -1.5, 1.5};
  for (double w : {-3.5, 3.5}) r.pieces.push_back(YardPiece{.k = "cone", .u = 0, .w = w});
  return r;
}

Op lessonOp(const std::string& id, const LessonRule& r) {
  Op o;
  o.op = "content";
  o.k = "lesson";
  o.id = id;
  o.v = Json::makeObject();
  o.v.set("id", Json(r.id));
  if (!r.title.empty()) o.v.set("title", Json(r.title));
  if (!r.intro.empty()) o.v.set("intro", Json(r.intro));
  if (!r.words.empty()) {
    Json w = Json::makeObject();
    for (const auto& [lang, tw] : r.words) {
      Json one = Json::makeObject();
      if (!tw.first.empty()) one.set("title", Json(tw.first));
      if (!tw.second.empty()) one.set("intro", Json(tw.second));
      w.set(lang, std::move(one));
    }
    o.v.set("words", std::move(w));
  }
  o.v.set("kind", Json(r.kind));
  if (!r.targets.empty()) o.v.set("targets", words(r.targets));
  if (!r.route.empty()) o.v.set("route", Json(r.route));
  if (!r.drills.empty()) o.v.set("drills", words(r.drills));
  if (!r.tasks.empty()) o.v.set("tasks", words(r.tasks));
  if (!r.yard.empty()) o.v.set("yard", Json(r.yard));
  if (!r.vehicles.empty()) o.v.set("vehicles", words(r.vehicles));
  if (!r.replaces.empty()) o.v.set("replaces", Json(r.replaces));
  if (r.off) o.v.set("off", Json(true));
  // (2.6 lane x: when it is failed)
  if (!r.fails.empty()) o.v.set("fails", words(r.fails));
  if (r.most >= 0) o.v.set("most", Json(r.most));
  // (2.6.x lane editor: its own route)
  if (r.way.size() >= 2) {
    Json way = Json::makeArray();
    for (const RoutePlace& p : r.way) {
      Json j = Json::makeObject();
      j.set("x", Json(round2(p.x)));
      j.set("z", Json(round2(p.z)));
      if (!p.road.empty() && p.road != "street") j.set("road", Json(p.road));
      way.push(std::move(j));
    }
    o.v.set("way", std::move(way));
  }
  return o;
}

bool lessonOf(const Json& v, LessonRule& r) {
  if (!v.isObject()) return false;
  r.id = v.at("id").asStr();
  r.title = v.at("title").asStr();
  r.intro = v.at("intro").asStr();
  r.words.clear();
  if (v.at("words").isObject())
    for (const auto& [lang, one] : v.at("words").object)
      if (one.isObject() && lang.size() >= 2 && lang.size() <= 8) r.words[std::string(lang)] = {one.at("title").asStr(), one.at("intro").asStr()};
  r.kind = v.at("kind").asStr();
  if (r.kind != "route" && r.kind != "exam" && r.kind != "yard" && r.kind != "place") r.kind = "route";
  r.targets = wordsOf(v.at("targets"), &LESSON_TARGETS, 12);
  r.route = v.at("route").asStr();
  if (!r.route.empty() && !validRouteId(r.route)) r.route.clear();
  r.drills = wordsOf(v.at("drills"), &LESSON_DRILLS, 8);
  r.tasks = wordsOf(v.at("tasks"), &LESSON_TASKS, 3);
  r.yard = v.at("yard").asStr();
  if (!r.yard.empty() && !validContentId(r.yard)) r.yard.clear();
  r.vehicles = wordsOf(v.at("vehicles"), nullptr, 16);
  r.replaces = v.at("replaces").asStr();
  r.off = v.at("off").isBool() && v.at("off").boolean;
  // (2.6 lane x: when it is failed)
  r.fails = wordsOf(v.at("fails"), &LESSON_FAULTS, 40);
  r.most = v.at("most").isNumber() && v.at("most").number >= 0 ? static_cast<int>(std::min(99.0, std::floor(v.at("most").number))) : -1;
  // (2.6.x lane editor: its own route)
  r.way.clear();
  if (v.at("way").isArray())
    for (const Json& j : v.at("way").array) {
      RoutePlace place;
      place.x = j.at("x").asNum();
      place.z = j.at("z").asNum();
      const std::string road = j.at("road").asStr();
      if (road == "motorway" || road == "rural") place.road = road;
      if (place.x == place.x && place.z == place.z && r.way.size() < 40) r.way.push_back(std::move(place));
    }
  if (r.way.size() < 2) r.way.clear();
  if (!validContentId(r.id)) return false;
  if (r.off) return !r.replaces.empty();
  // (a lesson must have something to do)
  if (r.kind == "route" || r.kind == "exam") return !r.targets.empty() || !r.route.empty() || !r.way.empty();
  if (r.kind == "yard") return !r.drills.empty() || (!r.tasks.empty() && r.yard.empty());
  return !r.yard.empty();
}

Op testPlaceOp(const std::string& id, const TestPlaceRule& r) {
  Op o;
  o.op = "content";
  o.k = "yard";
  o.id = id;
  o.v = Json::makeObject();
  o.v.set("id", Json(r.id));
  if (!r.name.empty()) o.v.set("name", Json(r.name));
  o.v.set("x", Json(round2(r.x)));
  o.v.set("z", Json(round2(r.z)));
  o.v.set("rot", Json(((r.rot % 4) + 4) % 4));
  o.v.set("len", Json(round2(r.len)));
  o.v.set("wid", Json(round2(r.wid)));
  o.v.set("edge", Json(r.edge));
  Json start = Json::makeObject();
  start.set("u", Json(round2(r.su)));
  start.set("w", Json(round2(r.sw)));
  start.set("yaw", Json(round3(r.syaw)));
  o.v.set("start", std::move(start));
  Json goal = Json::makeArray();
  for (double g : r.goal) goal.push(Json(round2(g)));
  o.v.set("goal", std::move(goal));
  Json pieces = Json::makeArray();
  for (const YardPiece& pc : r.pieces) {
    Json j = Json::makeObject();
    j.set("k", Json(pc.k));
    j.set("u", Json(round2(pc.u)));
    j.set("w", Json(round2(pc.w)));
    if (pc.k == "line" || pc.k == "kerb" || pc.k == "ramp") {
      j.set("u1", Json(round2(pc.u1)));
      j.set("w1", Json(round2(pc.w1)));
    }
    if (pc.k == "car") j.set("yaw", Json(round3(pc.yaw)));
    if (pc.k == "ramp") j.set("h", Json(round2(pc.h)));
    pieces.push(std::move(j));
  }
  o.v.set("pieces", std::move(pieces));
  return o;
}

bool testPlaceOf(const Json& v, TestPlaceRule& r) {
  if (!v.isObject()) return false;
  r.id = v.at("id").asStr();
  r.name = v.at("name").asStr();
  r.x = num(v, "x", std::numeric_limits<double>::quiet_NaN());
  r.z = num(v, "z", std::numeric_limits<double>::quiet_NaN());
  r.rot = static_cast<int>(num(v, "rot", 0));
  r.rot = ((r.rot % 4) + 4) % 4;
  r.len = std::max(20.0, std::min(300.0, num(v, "len", 60)));
  r.wid = std::max(10.0, std::min(200.0, num(v, "wid", 24)));
  r.edge = v.at("edge").asStr() == "kerb" ? "kerb" : "line";
  const Json& s = v.at("start");
  r.su = num(s, "u", -r.len / 2 + 8);
  r.sw = num(s, "w", 0);
  r.syaw = num(s, "yaw", -3.141592653589793 / 2);
  r.goal = {0, 0, 0, 0};
  if (v.at("goal").isArray() && v.at("goal").array.size() == 4)
    for (size_t i = 0; i < 4; i++) r.goal[i] = v.at("goal").array[i].asNum();
  r.pieces.clear();
  if (v.at("pieces").isArray())
    for (const Json& j : v.at("pieces").array) {
      YardPiece pc;
      pc.k = j.at("k").asStr();
      if (pc.k != "cone" && pc.k != "line" && pc.k != "kerb" && pc.k != "car" && pc.k != "ramp") continue;
      pc.u = num(j, "u", std::numeric_limits<double>::quiet_NaN());
      pc.w = num(j, "w", std::numeric_limits<double>::quiet_NaN());
      pc.u1 = num(j, "u1", pc.u);
      pc.w1 = num(j, "w1", pc.w);
      pc.yaw = num(j, "yaw", 0);
      pc.h = std::max(0.1, std::min(3.0, num(j, "h", 1)));
      if (!(pc.u == pc.u) || !(pc.w == pc.w) || r.pieces.size() >= 200) continue;
      r.pieces.push_back(pc);
    }
  for (double g : r.goal)
    if (!(g == g)) return false;
  return validContentId(r.id) && r.x == r.x && r.z == r.z && r.goal[1] > r.goal[0] && r.goal[3] > r.goal[2];
}

void readLessons(const PatchSet& set, std::vector<LessonRule>& lessons, std::vector<TestPlaceRule>& places) {
  lessons.clear();
  places.clear();
  std::unordered_set<std::string> gone;
  for (const Loaded& l : set.patches)
    for (const Op& o : l.doc->ops)
      if (o.op == "del" && (o.t.k == "lesson" || o.t.k == "yard") && !o.t.p.empty()) gone.insert(o.t.k + " " + o.t.p);
  for (const Loaded& l : set.patches)
    for (const Op& o : l.doc->ops) {
      if (o.op != "content" || (o.k != "lesson" && o.k != "yard")) continue;
      const std::string p = o.id.empty() ? std::string() : l.doc->id + ":" + o.id;
      if (!p.empty() && gone.count(o.k + " " + p)) continue;
      if (o.k == "lesson") {
        LessonRule r;
        if (!lessonOf(o.v, r)) continue;
        r.p = p;
        r.mine = l.mine;
        std::erase_if(lessons, [&](const LessonRule& before) { return before.id == r.id; });
        lessons.push_back(std::move(r));
      } else {
        TestPlaceRule r;
        if (!testPlaceOf(o.v, r)) continue;
        r.p = p;
        r.mine = l.mine;
        std::erase_if(places, [&](const TestPlaceRule& before) { return before.id == r.id; });
        places.push_back(std::move(r));
      }
    }
}

const LessonRule* Content::lesson(const std::string& id) const {
  for (const LessonRule& r : lessons)
    if (r.id == id) return &r;
  return nullptr;
}

const TestPlaceRule* Content::place(const std::string& id) const {
  for (const TestPlaceRule& r : places)
    if (r.id == id) return &r;
  return nullptr;
}
// --- 2.5, G1: end ---

}  // namespace fs::patch
