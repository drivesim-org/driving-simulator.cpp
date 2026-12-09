// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/section.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "patch/format.h"
#include "world/types.h"
#include "world/xsection.h"

namespace fs::ed {

namespace {

double r2(double v) { return std::round(v * 100) / 100; }

double numOr(const Json& j, double fallback) { return j.isNumber() ? j.number : fallback; }

int intOf(const Json& x, const char* key) { return static_cast<int>(numOr(x.at(key), 0)); }

/** the side as world/xsection.h reads it */
RoadSideJson sideJsonOf(const Json& x) {
  RoadSideJson s;
  const auto i = [&](const char* k, std::optional<int>& to) {
    if (x.at(k).isNumber()) to = static_cast<int>(x.at(k).number);
  };
  const auto d = [&](const char* k, std::optional<double>& to) {
    if (x.at(k).isNumber()) to = x.at(k).number;
  };
  i("p", s.p);
  i("po", s.po);
  d("pw", s.pw);
  i("c", s.c);
  d("cw", s.cw);
  d("v", s.v);
  i("k", s.k);
  return s;
}

double innerOf(const SectionSide& side) {
  const RoadSideJson s = sideJsonOf(side.x);
  return sideInner(&s);
}
double outerOf(const SectionSide& side) {
  const RoadSideJson s = sideJsonOf(side.x);
  return sideOuter(&s);
}

void erase(Json& x, std::initializer_list<const char*> keys) {
  for (const char* k : keys) x.object.erase(k);
}

/** the parking strip lies on the road (on its side of the kerb) */
bool parkOnRoad(int p) { return p == PARK_LANE || p == PARK_STREET_SIDE || p == PARK_SHOULDER; }

const double WALK_MIN = 0.3;

struct Range {
  double lo, hi;
};
Range rangeOf(const std::string& kind) {
  if (kind == "lane") return {2.0, 5.0};
  if (kind == "strip") return {0, 3};
  if (kind == "cycle") return {0.75, 3};
  if (kind == "track") return {1, 4};
  if (kind == "park") return {1.5, 7};
  if (kind == "verge") return {0.25, 15};
  if (kind == "walk") return {0.5, 12};
  return {0, 0};
}

}  // namespace

Section sectionOf(const Json& record) {
  Section s;
  s.lf = static_cast<int>(numOr(record.at("lf"), 1));
  s.lb = static_cast<int>(numOr(record.at("lb"), 1));
  s.mg = numOr(record.at("mg"), 0);
  s.md = static_cast<int>(numOr(record.at("md"), 0));
  s.bl = static_cast<int>(numOr(record.at("bl"), 0));
  if (record.at("xl").isObject()) s.l.x = record.at("xl");
  if (record.at("xr").isObject()) s.r.x = record.at("xr");
  const double w = numOr(record.at("w"), 0);
  s.laneRoom = w - 2 * s.mg - innerOf(s.l) - innerOf(s.r);
  // (a record whose margins leave the lanes nothing: as wide as its lanes say)
  if (!(s.laneRoom > 0.5)) s.laneRoom = numOr(record.at("lw"), 3) * std::max(1, s.lf + s.lb);
  s.l.walk = std::max(0.0, r2(numOr(record.at("sl"), 0) - outerOf(s.l)));
  s.r.walk = std::max(0.0, r2(numOr(record.at("sr"), 0) - outerOf(s.r)));
  return s;
}

double carriagewayOf(const Section& s) { return s.laneRoom + 2 * s.mg + innerOf(s.l) + innerOf(s.r); }

double totalOf(const Section& s) { return carriagewayOf(s) + outerOf(s.l) + s.l.walk + outerOf(s.r) + s.r.walk; }

Json sectionChange(const Json& record, const Section& to) {
  Json change = Json::makeObject();
  const auto put = [&](const std::string& key, const Json& value) {
    const Json& now = patch::memberAt(record, key);
    // (a member the record does not have is 0 / none)
    if (patch::sameValue(now, value) || (now.isNull() && value.isNumber() && value.number == 0 && key.find('.') == std::string::npos)) return;
    change.set(key, value);
  };
  const int n = std::max(1, to.lf + to.lb);
  put("lf", Json(to.lf));
  put("lb", Json(to.lb));
  put("w", Json(r2(carriagewayOf(to))));
  put("lw", Json(r2(to.laneRoom / n)));
  put("mg", Json(r2(to.mg)));
  put("md", Json(to.md));
  // (2.4, lane u: a bus lane only where its direction has two lanes)
  {
    int bl = to.bl;
    if (to.lf < 2) bl &= ~BL_FORWARD;
    if (to.lb < 2) bl &= ~BL_BACKWARD;
    if (!(bl & (BL_FORWARD | BL_BACKWARD))) bl = 0;
    put("bl", Json(bl));
  }
  put("sl", Json(r2(outerOf(to.l) + to.l.walk)));
  put("sr", Json(r2(outerOf(to.r) + to.r.walk)));
  // (lanes whose number changed lose their arrows; a direction that is new drives at the other's limit)
  const int lf = static_cast<int>(numOr(record.at("lf"), 1)), lb = static_cast<int>(numOr(record.at("lb"), 1));
  if (to.lf != lf) put("tf", Json(""));
  if (to.lb != lb) put("tb", Json(""));
  if (lf == 0 && to.lf > 0 && record.at("mb").isNumber()) put("mf", record.at("mb"));
  if (lb == 0 && to.lb > 0 && record.at("mf").isNumber()) put("mb", record.at("mf"));
  for (const auto& [name, side] : {std::pair<const char*, const SectionSide*>{"xl", &to.l}, {"xr", &to.r}}) {
    const Json& was = record.at(name);
    std::set<std::string> keys;
    if (was.isObject())
      for (const auto& m : was.object) keys.insert(m.first);
    for (const auto& m : side->x.object) keys.insert(m.first);
    for (const std::string& k : keys) {
      const Json* v = side->x.object.find(k);
      const Json& before = was.isObject() ? was.at(k) : Json();
      const Json now = v ? *v : Json();
      if (patch::sameValue(before, now)) continue;
      change.set(std::string(name) + "." + k, now);
    }
  }
  return change;
}

std::vector<Band> bandsOf(const Section& s) {
  std::vector<Band> out;
  // the median on the side of the other carriageway: on the left of a road driven a → b
  const bool oneWay = (s.lf > 0) != (s.lb > 0);
  const int medianSide = s.md != 0 && oneWay ? (s.lf > 0 ? -1 : 1) : 0;
  const auto outside = [&](int side) {
    // from the far edge in
    std::vector<Band> b;
    const SectionSide& x = s.side(side);
    const int p = intOf(x.x, "p"), c = intOf(x.x, "c");
    const RoadSideJson rs = sideJsonOf(x.x);
    if (medianSide == side) b.push_back({"median", side, 0});
    if (x.walk > WALK_MIN) b.push_back({"walk", side, x.walk});
    if (c == CYCLE_TRACK) b.push_back({"track", side, numOr(x.x.at("cw"), 1.6)});
    if (numOr(x.x.at("v"), 0) > 0) b.push_back({"verge", side, x.x.at("v").number});
    if (p == PARK_ON_KERB || p == PARK_HALF_ON_KERB) b.push_back({"park", side, parkWidth(&rs)});
    if (outerOf(x) + x.walk > 0) b.push_back({"kerb", side, 0});
    if (p != PARK_NONE && parkOnRoad(p)) b.push_back({"park", side, parkWidth(&rs)});
    if (c == CYCLE_LANE) b.push_back({"cycle", side, numOr(x.x.at("cw"), 1.5)});
    if (s.mg > 0) b.push_back({"strip", side, s.mg});
    const int lanes = side < 0 ? s.lb : s.lf;
    for (int i = lanes - 1; i >= 0; i--) b.push_back({"lane", side, s.laneWidth(), i});
    return b;
  };
  out = outside(-1);
  std::vector<Band> right = outside(1);
  out.insert(out.end(), right.rbegin(), right.rend());
  return out;
}

bool setBandWidth(Section& s, const std::string& kind, int side, double w) {
  const Range range = rangeOf(kind);
  if (range.hi <= 0) return false;
  w = r2(std::clamp(w, range.lo, range.hi));
  SectionSide& x = s.side(side);
  if (kind == "lane") {
    const int n = std::max(1, s.lf + s.lb);
    if (std::abs(s.laneWidth() - w) < 0.005) return false;
    s.laneRoom = w * n;
    return true;
  }
  if (kind == "strip") {
    if (std::abs(s.mg - w) < 0.005) return false;
    s.mg = w;
    return true;
  }
  if (kind == "walk") {
    if (std::abs(x.walk - w) < 0.005) return false;
    x.walk = w;
    return true;
  }
  const char* key = kind == "cycle" || kind == "track" ? "cw" : kind == "park" ? "pw" : kind == "verge" ? "v" : nullptr;
  if (!key) return false;
  const int c = intOf(x.x, "c");
  if ((kind == "cycle" && c != CYCLE_LANE) || (kind == "track" && c != CYCLE_TRACK) || (kind == "park" && intOf(x.x, "p") == PARK_NONE) || (kind == "verge" && !(numOr(x.x.at("v"), 0) > 0)))
    return false;
  const RoadSideJson rs = sideJsonOf(x.x);
  const double now = kind == "cycle" ? numOr(x.x.at("cw"), 1.5) : kind == "track" ? numOr(x.x.at("cw"), 1.6) : kind == "park" ? parkWidth(&rs) : x.x.at("v").number;
  if (std::abs(now - w) < 0.005) return false;
  x.x.set(key, Json(w));
  return true;
}

bool addBand(Section& s, const std::string& kind, int side) {
  SectionSide& x = s.side(side);
  if (kind == "lane") {
    int& lanes = side < 0 ? s.lb : s.lf;
    if (lanes >= 6) return false;
    const double lw = s.laneWidth();
    lanes++;
    s.laneRoom += lw;
    return true;
  }
  if (kind == "strip") {
    if (s.mg > 0) return false;
    s.mg = 0.5;
    return true;
  }
  if (kind == "walk") {
    if (x.walk > WALK_MIN) return false;
    x.walk = 2;
    return true;
  }
  if (kind == "verge") {
    if (numOr(x.x.at("v"), 0) > 0) return false;
    x.x.set("v", Json(1.0));
    return true;
  }
  if (kind == "cycle" || kind == "track") {
    const int want = kind == "cycle" ? CYCLE_LANE : CYCLE_TRACK;
    if (intOf(x.x, "c") == want) return false;
    erase(x.x, {"c", "cw", "ca", "cr", "cs"});
    x.x.set("c", Json(want));
    return true;
  }
  if (kind == "park") {
    if (intOf(x.x, "p") != PARK_NONE) return false;
    erase(x.x, {"po", "pw", "pm", "pq", "pt"});
    x.x.set("p", Json(PARK_LANE));
    return true;
  }
  return false;
}

bool removeBand(Section& s, const std::string& kind, int side) {
  SectionSide& x = s.side(side);
  if (kind == "lane") {
    int& lanes = side < 0 ? s.lb : s.lf;
    if (lanes <= 0 || s.lf + s.lb <= 1) return false;
    const double lw = s.laneWidth();
    lanes--;
    s.laneRoom -= lw;
    return true;
  }
  if (kind == "strip") {
    if (!(s.mg > 0)) return false;
    s.mg = 0;
    return true;
  }
  if (kind == "walk") {
    if (!(x.walk > 0)) return false;
    x.walk = 0;
    return true;
  }
  if (kind == "verge") {
    if (!(numOr(x.x.at("v"), 0) > 0)) return false;
    erase(x.x, {"v", "vp", "vt"});
    return true;
  }
  if (kind == "cycle" || kind == "track") {
    if (intOf(x.x, "c") != (kind == "cycle" ? CYCLE_LANE : CYCLE_TRACK)) return false;
    erase(x.x, {"c", "cw", "ca", "cr", "cs"});
    return true;
  }
  if (kind == "park") {
    if (intOf(x.x, "p") == PARK_NONE) return false;
    erase(x.x, {"p", "po", "pw", "pm", "pq", "pt"});
    return true;
  }
  return false;
}

std::vector<std::string> addable(const Section& s, int side) {
  std::vector<std::string> out;
  const SectionSide& x = s.side(side);
  if (x.walk <= WALK_MIN) out.push_back("walk");
  if (!(numOr(x.x.at("v"), 0) > 0)) out.push_back("verge");
  if (intOf(x.x, "c") == CYCLE_NONE) out.insert(out.end(), {"cycle", "track"});
  if (intOf(x.x, "p") == PARK_NONE) out.push_back("park");
  if (!(s.mg > 0)) out.push_back("strip");
  if ((side < 0 ? s.lb : s.lf) < 6) out.push_back("lane");
  return out;
}

namespace {
/** 2.4 (lane u): the bit of a lane's bus choices */
int busBit(const std::string& key, int side) {
  if (key == "bus") return side < 0 ? BL_BACKWARD : BL_FORWARD;
  if (key == "bt") return BL_TAXI;
  if (key == "bc") return BL_BICYCLE;
  if (key == "br") return BL_RED;
  return 0;
}
}  // namespace

int bandOption(const Section& s, const std::string& kind, int side, const std::string& key) {
  if (kind == "median") return s.md;
  // --- 2.6 lane n --- (a bus lane's times: 0 always, BL_PEAK, BL_DAY)
  if (kind == "lane" && key == "bw") return s.bl & (BL_PEAK | BL_DAY);
  // --- lane n: end ---
  if (kind == "lane") return (s.bl & busBit(key, side)) != 0 ? 1 : 0;
  // --- 2.6 lane n --- (a parking strip's share of cars in per cent, −1: as usual; its tree bulbs every so many metres, 0: none)
  if (kind == "park" && key == "pq") {
    const Json& q = s.side(side).x.at("pq");
    return q.isNumber() ? static_cast<int>(std::lround(std::clamp(q.number, 0.0, 1.0) * 100)) : -1;
  }
  if (kind == "park" && key == "pt") return static_cast<int>(std::lround(std::max(0.0, numOr(s.side(side).x.at("pt"), 0))));
  // --- lane n: end ---
  return intOf(s.side(side).x, key.c_str());
}

bool setBandOption(Section& s, const std::string& kind, int side, const std::string& key, int value) {
  if (kind == "median") {
    if (key != "md" || value <= 0) return false;
    const int to = s.md ^ value;
    // (a median is something: the last of what it holds stays)
    if (to == 0) return false;
    s.md = to;
    return true;
  }
  // --- 2.6 lane n --- (when a road's bus lanes hold: always, the rush hours, by day)
  if (kind == "lane" && key == "bw") {
    if (!(s.bl & (BL_FORWARD | BL_BACKWARD)) || (value != 0 && value != BL_PEAK && value != BL_DAY)) return false;
    const int to = (s.bl & ~(BL_PEAK | BL_DAY)) | value;
    if (to == s.bl) return false;
    s.bl = to;
    return true;
  }
  // --- lane n: end ---
  if (kind == "lane") {
    // --- 2.4 (lane u): bus lanes ---
    const int bit = busBit(key, side);
    if (!bit) return false;
    if (key == "bus" && (side < 0 ? s.lb : s.lf) < 2) return false;
    // (taxis, cyclists, red: of a road that has a bus lane)
    if (key != "bus" && !(s.bl & (BL_FORWARD | BL_BACKWARD))) return false;
    const int to = value ? (s.bl | bit) : (s.bl & ~bit);
    if (to == s.bl) return false;
    s.bl = (to & (BL_FORWARD | BL_BACKWARD)) != 0 ? to : 0;
    return true;
  }
  Json& x = s.side(side).x;
  // --- 2.6 lane n --- (a parking strip: its bays marked with lines, the share of bays a car stands in, a tree bulb every so many metres)
  if (kind == "park" && intOf(x, "p") != PARK_NONE && (key == "pm" || key == "pq" || key == "pt")) {
    if (bandOption(s, kind, side, key) == (key == "pt" ? std::max(0, value) : key == "pm" ? (value != 0 ? 1 : 0) : std::clamp(value, -1, 100))) return false;
    if (key == "pm") {
      // (lines are painted on the road: not where the cars stand on the pavement)
      if (value != 0 && intOf(x, "p") == PARK_ON_KERB) return false;
      if (value != 0) x.set("pm", Json(1));
      else x.object.erase("pm");
    } else if (key == "pq") {
      if (value < 0) x.object.erase("pq");
      else x.set("pq", Json(std::min(value, 100) / 100.0));
    } else {
      if (value <= 0) x.object.erase("pt");
      else x.set("pt", Json(static_cast<double>(std::clamp(value, 8, 80))));
    }
    return true;
  }
  // --- lane n: end ---
  const bool ok = (kind == "kerb" && key == "k" && value >= 0 && value <= 2) ||
                  (kind == "park" && intOf(x, "p") != PARK_NONE && ((key == "p" && value >= 1 && value <= 5) || (key == "po" && value >= 0 && value <= 2))) ||
                  (kind == "cycle" && intOf(x, "c") == CYCLE_LANE && (key == "ca" || key == "cr")) || (kind == "track" && intOf(x, "c") == CYCLE_TRACK && key == "cs") ||
                  (kind == "verge" && numOr(x.at("v"), 0) > 0 && (key == "vp" || key == "vt"));
  if (!ok || intOf(x, key.c_str()) == value) return false;
  // (0 is what an absent member says – except where the parking stands)
  if (value == 0 && key != "p") x.object.erase(key);
  else x.set(key, Json(value));
  // (the cars standing otherwise: the strip as deep as they need)
  if (key == "po") x.object.erase("pw");
  return true;
}

const std::vector<std::string>& sectionPresets() {
  // (2.4: the motorway's carriageway, a living street, a pedestrian zone, a track)
  static const std::vector<std::string> list = {"town", "parking", "cycle", "rural", "twoEach", "oneWay", "motorway", "living", "pedestrian", "track",
                                                // (2.4, lane u: two lanes each way, the outer ones bus lanes; a street for buses only)
                                                "busLanes", "busStreet",
                                                // (2.5.0, lane z: a 2+1 road – Editor::makeTwoPlusOne)
                                                "twoPlusOne"};
  return list;
}

Section presetSection(const std::string& name, const Section& now) {
  Section p;
  p.md = now.md;
  // (what stands behind the pavement, and what it is made of, stay)
  for (const auto& [from, to] : {std::pair<const SectionSide*, SectionSide*>{&now.l, &p.l}, {&now.r, &p.r}})
    for (const char* k : {"ft", "fh", "fo", "wm"})
      if (from->x.object.find(k)) to->x.set(k, from->x.at(k));
  const auto lanes = [&](int f, int b, double lw) {
    p.lf = f;
    p.lb = b;
    p.laneRoom = lw * (f + b);
  };
  if (name == "town") {
    lanes(1, 1, 3.0);
    p.l.walk = p.r.walk = 2.0;
  } else if (name == "parking") {
    lanes(1, 1, 2.75);
    p.l.walk = p.r.walk = 2.0;
    p.l.x.set("p", Json(PARK_LANE));
    p.r.x.set("p", Json(PARK_LANE));
  } else if (name == "cycle") {
    lanes(1, 1, 3.25);
    p.l.walk = p.r.walk = 2.5;
    for (SectionSide* x : {&p.l, &p.r}) {
      x->x.set("c", Json(CYCLE_LANE));
      x->x.set("cw", Json(1.75));
    }
  } else if (name == "rural") {
    lanes(1, 1, 3.0);
    p.mg = 0.25;
  } else if (name == "twoEach") {
    lanes(2, 2, 3.25);
    p.l.walk = p.r.walk = 2.5;
  } else if (name == "oneWay") {
    // (the way it is driven now: a road driven b → a stays so)
    const bool back = now.lf == 0 && now.lb > 0;
    lanes(back ? 0 : 1, back ? 1 : 0, 3.5);
    p.l.walk = p.r.walk = 2.0;
    // (the cars on the right as it is driven)
    (back ? p.l : p.r).x.set("p", Json(PARK_LANE));
  } else if (name == "motorway") {
    // --- 2.4 (lane e): one carriageway of a motorway – three lanes the way it is driven, hard strips, no kerbs ---
    const bool back = now.lf == 0 && now.lb > 0;
    lanes(back ? 0 : 3, back ? 3 : 0, 3.75);
    p.mg = 0.75;
  } else if (name == "living" || name == "pedestrian") {
    // one surface from wall to wall: the kerbs flush, no lines (a pedestrian zone wider on foot, the lanes for who delivers)
    const bool zone = name == "pedestrian";
    lanes(1, 1, zone ? 2.25 : 2.75);
    p.l.walk = p.r.walk = zone ? 3.5 : 1.5;
    p.l.x.set("k", Json(KERB_FLUSH));
    p.r.x.set("k", Json(KERB_FLUSH));
  } else if (name == "track") {
    // a field or forest track: one narrow way for both directions, nothing beside it
    lanes(1, 1, 1.5);
    // --- lane e: end ---
  } else if (name == "busLanes") {
    // --- 2.4 (lane u): a main road in town with a bus lane each way (Zeichen 245), pavements ---
    lanes(2, 2, 3.25);
    p.l.walk = p.r.walk = 2.5;
    p.bl = BL_FORWARD | BL_BACKWARD;
  } else if (name == "busStreet") {
    // a street for buses only: one lane each way, pavements (who else may not – the flags)
    lanes(1, 1, 3.25);
    p.l.walk = p.r.walk = 2.5;
    // --- lane u: end ---
  } else if (name == "twoPlusOne") {
    // --- 2.5.0 (lane z): a stretch of a 2+1 road – three lanes of 3.5 m, the overtaking lane forwards, hard strips of 0.5 m ---
    lanes(2, 1, 3.5);
    p.mg = 0.5;
  } else {
    return now;
  }
  return p;
}

Json presetFlags(const std::string& name) {
  Json f = Json::makeObject();
  const bool marked = name == "cycle" || name == "rural" || name == "twoEach" || name == "motorway" || name == "busLanes" || name == "busStreet" || name == "twoPlusOne";
  f.set("f&64", Json(marked ? 1 : 0));
  f.set("f&128", Json(name == "rural" || name == "motorway" || name == "twoPlusOne" ? 1 : 0));
  // (2.5.0, lane z: a stretch of a 2+1 road – no overtaking over the double line; another preset: no longer one)
  f.set("f&8192", Json(name == "twoPlusOne" ? 1 : 0));
  if (name == "twoPlusOne") {
    f.set("f&32", Json(1));
    f.set("s", Json(static_cast<int>(SURF_ASPHALT)));
  }
  // (2.4, lane e: what makes a living street, a pedestrian zone, a track, a motorway – the zone and its limit, who may not drive there, the surface)
  if (name == "living") {
    f.set("z", Json(7));
    f.set("mf", Json(7));
    f.set("mb", Json(7));
  }
  if (name == "living" || name == "pedestrian") f.set("s", Json(static_cast<int>(SURF_PAVING)));
  if (name == "pedestrian") f.set("no&2", Json(1));
  if (name == "track") f.set("s", Json(static_cast<int>(SURF_GRAVEL)));
  if (name == "motorway") f.set("s", Json(static_cast<int>(SURF_ASPHALT)));
  // (2.4, lane u: a street for buses only – and no longer, once another preset is chosen)
  f.set("no&64", Json(name == "busStreet" ? 1 : 0));
  if (name == "busLanes" || name == "busStreet") f.set("s", Json(static_cast<int>(SURF_ASPHALT)));
  return f;
}

bool removeWalks(Section& s, int side) {
  bool any = false;
  for (int sd : {-1, 1}) {
    if (side != 0 && sd != side) continue;
    SectionSide& x = s.side(sd);
    if (!(x.walk > 0) && !(outerOf(x) > 0)) continue;
    any = true;
    x.walk = 0;
    erase(x.x, {"v", "vp", "vt"});
    if (intOf(x.x, "c") == CYCLE_TRACK) erase(x.x, {"c", "cw", "ca", "cr", "cs"});
    const int p = intOf(x.x, "p");
    if (p == PARK_ON_KERB || p == PARK_HALF_ON_KERB) erase(x.x, {"p", "po", "pw", "pm", "pq", "pt"});
  }
  return any;
}

void swapSides(Section& s) { std::swap(s.l, s.r); }

void mirrorSide(Section& s, int from) {
  if (from < 0) s.r = s.l;
  else s.l = s.r;
}

Section turned(const Section& s) {
  Section t = s;
  std::swap(t.l, t.r);
  std::swap(t.lf, t.lb);
  // (2.4, lane u: the bus lanes go with their directions)
  t.bl = (s.bl & ~(BL_FORWARD | BL_BACKWARD)) | ((s.bl & BL_FORWARD) ? BL_BACKWARD : 0) | ((s.bl & BL_BACKWARD) ? BL_FORWARD : 0);
  return t;
}

}  // namespace fs::ed
