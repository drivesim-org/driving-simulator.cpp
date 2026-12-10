// SPDX-License-Identifier: AGPL-3.0-only
#include "game/testplace.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include "game/routeextra.h"
#include "i18n/lessonwords.h"

namespace fs {

CustomLesson gameLessonOf(const patch::LessonRule& r) {
  CustomLesson c;
  c.replaces = r.replaces;
  c.off = r.off;
  c.title = r.title;
  c.intro = r.intro;
  c.words = r.words;
  c.fails = r.fails;  // (2.6 lane x: when it is failed)
  c.most = r.most;
  LessonDef& d = c.def;
  d.id = r.id;
  // (a test place's lesson is a yard lesson of one task – its own: drillplay's "place")
  d.kind = r.kind == "place" ? "yard" : r.kind;
  d.route = r.route;
  d.yard = r.yard;
  // --- 2.6.x lane editor: its own route, driven first (before a set route it also names – it takes that one's place) ---
  if (r.way.size() >= 2 && (r.kind == "route" || r.kind == "exam")) {
    c.way.id = lessonRouteId(r.id);
    for (const patch::RoutePlace& p : r.way) c.way.points.push_back(RoutePoint{.x = p.x, .z = p.z, .road = p.road.empty() ? std::string("street") : p.road});
    d.route = c.way.id;
  }
  // --- 2.6.x lane editor: end ---
  if (!d.route.empty()) d.targets.push_back("route:" + d.route);
  for (const std::string& t : r.targets) d.targets.push_back(t);
  if (r.kind == "place") d.drills = std::vector<std::string>{"place"};
  else if (r.kind == "yard") {
    if (!r.drills.empty()) d.drills = r.drills;
    if (!r.tasks.empty() && r.yard.empty()) d.tasks = r.tasks;
  }
  if (!r.vehicles.empty()) d.vehicles = r.vehicles;
  // (the basic tasks are the car's; the tasks of class CE the truck's with its trailer)
  else if (d.kind == "yard") d.vehicles = d.tasks ? std::vector<VehicleKind>{"truck", "semi"} : std::vector<VehicleKind>{"car", "carTrailer", "lightTruck", "minibus"};
  return c;
}

TestPlace gameTestPlaceOf(const patch::TestPlaceRule& r) {
  TestPlace p;
  p.id = r.id;
  p.name = r.name;
  p.yard.x = r.x;
  p.yard.z = r.z;
  p.yard.len = r.len;
  p.yard.wid = r.wid;
  p.yard.rot = r.rot;
  p.edge = r.edge;
  p.su = r.su;
  p.sw = r.sw;
  p.syaw = r.syaw;
  p.goal = r.goal;
  for (const patch::YardPiece& pc : r.pieces) p.pieces.push_back(TestPlacePiece{.k = pc.k, .u = pc.u, .w = pc.w, .u1 = pc.u1, .w1 = pc.w1, .yaw = pc.yaw, .h = pc.h});
  return p;
}

void lessonHooks(std::function<const patch::Content*()> read) {
  if (!read) {
    customLessonsHook() = nullptr;
    lessonWordsHook() = nullptr;
    lessonRouteHook() = nullptr;  // (2.6.x lane editor)
    return;
  }
  const auto lessons = std::make_shared<CustomLessons>();
  const auto seen = std::make_shared<uint64_t>(~0ull);
  customLessonsHook() = [read, lessons, seen]() -> const CustomLessons* {
    const patch::Content* c = read();
    if (!c) return nullptr;
    if (*seen != c->version) {
      *seen = c->version;
      lessons->version++;
      lessons->list.clear();
      lessons->places.clear();
      for (const patch::LessonRule& r : c->lessons) lessons->list.push_back(gameLessonOf(r));
      for (const patch::TestPlaceRule& r : c->places) lessons->places.push_back(gameTestPlaceOf(r));
    }
    return lessons.get();
  };
  lessonWordsHook() = [](const std::string& id, const std::string& lang, bool intro) { return lessonWordOf(id, lang, intro); };
  // --- 2.6.x lane editor: a lesson's own route, found by its id ---
  lessonRouteHook() = [](const std::string& id) -> const RoutePreset* {
    const CustomLessons* all = customLessonsHook() ? customLessonsHook()() : nullptr;
    if (!all) return nullptr;
    for (const CustomLesson& c : all->list)
      if (c.way.id == id && c.way.points.size() >= 2) return &c.way;
    return nullptr;
  };
  // --- 2.6.x lane editor: end ---
}

DrillLayout testPlaceLayout(const TestPlace& p) {
  DrillLayout L;
  L.id = "place";
  const double hl = p.yard.len / 2, hw = p.yard.wid / 2;
  const Rect all = {-hl, hl, -hw, hw};
  L.allowed = {all};
  L.boundary = p.edge == "kerb" ? "kerb" : "line";
  const std::vector<std::array<double, 4>> rim = {{all.u0, all.w0, all.u1, all.w0}, {all.u1, all.w0, all.u1, all.w1}, {all.u1, all.w1, all.u0, all.w1}, {all.u0, all.w1, all.u0, all.w0}};
  for (const std::array<double, 4>& e : rim) (L.boundary == "kerb" ? L.kerbs : L.lines).push_back(e);
  for (const TestPlacePiece& pc : p.pieces) {
    if (pc.k == "cone") L.cones.push_back({pc.u, pc.w});
    else if (pc.k == "line") L.lines.push_back({pc.u, pc.w, pc.u1, pc.w1});
    else if (pc.k == "kerb") L.kerbs.push_back({pc.u, pc.w, pc.u1, pc.w1});
    else if (pc.k == "car") {
      Box b;
      b.x = pc.u;
      b.z = pc.w;
      b.yaw = pc.yaw;
      b.hl = 2.2;
      b.hw = 0.9;
      L.parked.push_back(b);
    } else if (pc.k == "ramp" && !L.hill) {
      // up at 10 % (the hill start's slope) – or steeper where the ramp is short – level on top, down again
      const double a = std::min(pc.u, pc.u1), b = std::max(pc.u, pc.u1);
      const double up = std::min((b - a) / 3, pc.h / 0.1);
      Hill h;
      h.u0 = a;
      h.u1 = a + up;
      h.u2 = b - up;
      h.u3 = b;
      h.w0 = std::min(pc.w, pc.w1);
      h.w1 = std::max(pc.w, pc.w1);
      h.h = pc.h;
      h.side = 1.5;
      if (h.u3 - h.u0 > 1 && h.w1 > h.w0) L.hill = h;
    }
  }
  L.start = Pose{p.su, p.sw, p.syaw};
  L.goal = Rect{p.goal[0], p.goal[1], p.goal[2], p.goal[3]};
  L.goalMarked = true;
  L.steps = {"placeGo", "placeStop"};
  // (the moves are not counted: the way is the player's own)
  L.moves = -1;
  L.par = 30 + std::hypot((p.goal[0] + p.goal[1]) / 2 - p.su, (p.goal[2] + p.goal[3]) / 2 - p.sw) / 2;
  L.zoom = 0;
  return L;
}

}  // namespace fs
