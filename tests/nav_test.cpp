// LINK: game sim render i18n audio input engine world core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Route guidance (game/nav.h): a destination plans a route, the hint names the next turn – left, right or
 * on along the road – and how far it is, arriving says so, clearing forgets the route; the destinations
 * of the lessons (findTarget) are of the kind asked for, reachable, and never one to avoid; and every
 * lesson has its title and introduction.  On a small town of streets on a grid (tests/town.h), without
 * the real map.
 *
 * The first draft's tests/nav_test.cpp, ported onto today's Navigator.  (The same on the real map – a
 * lesson destination from nearly every address – is game_address_test.cpp's; a tour followed to its end
 * is game_tour_test.cpp's and trips_test.cpp's; the truck's lessons are ce_test.cpp's, those of the
 * practice yard drills_test.cpp's.)
 */
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_set>
#include <vector>

#include "game/nav.h"
#include "i18n/index.h"
#include "i18n/lessonwords.h"
#include "tests/town.h"
#include "world/lanes.h"

using namespace fs;

namespace {

/** the lane of the street (i0, j0)–(i1, j1) that drives towards the grid point (i1, j1) */
Lane& towards(const Town& town, int i0, int j0, int i1, int j1) {
  const LaneGraph::EdgeLanes* el = town.lanes->edgeLanes[town.street(i0, j0, i1, j1)];
  assert(el);
  const double block = 100;
  for (const std::vector<Lane*>* side : {&el->fwd, &el->back})
    for (Lane* l : *side)
      if (std::fabs(l->to->x - i1 * block) < 1 && std::fabs(l->to->z - j1 * block) < 1) return *l;
  assert(false && "no lane that way");
  return *el->fwd[0];
}

Edge* streetEdge(const Town& town, int i0, int j0, int i1, int j1) { return town.lanes->edgeLanes[town.street(i0, j0, i1, j1)]->fwd[0]->edge; }

/** the point in the middle of a street */
std::pair<double, double> middle(const Edge& e) {
  const size_t mid = (e.pl.pts.size() / 3) / 2;
  return {e.pl.pts[mid * 3], e.pl.pts[mid * 3 + 2]};
}

}  // namespace

int main() {
  TownOptions o;
  o.cols = 4;
  o.rows = 4;
  const Town town = makeTown(o);
  World& world = *town.world;
  LaneGraph& graph = *town.lanes;

  // driving east on the street (0,1)–(1,1) towards the junction (1,1) – right before left, four arms.
  // (+x is east, +z south: turning from east into +z is a right turn)
  Lane& start = towards(town, 0, 1, 1, 1);
  assert(start.to->arms.size() == 4);

  // ---- setting a goal plans a route that ends on the goal; the hint names the turn and its distance
  struct Turn {
    const char* what;
    int i0, j0, i1, j1;
    const char* hint;
    int arrow;
  };
  const Turn turns[] = {
      {"right", 1, 1, 1, 2, "navRight", 1},
      {"left", 1, 0, 1, 1, "navLeft", -1},
      // (straight on through the junction is no manoeuvre: the hint says to follow the road)
      {"straight", 1, 1, 2, 1, "navFollow", 0},
  };
  for (const Turn& tc : turns) {
    Navigator nav(graph);
    Edge* goal = streetEdge(town, tc.i0, tc.j0, tc.i1, tc.j1);
    assert(nav.setGoal(goal, &start));
    assert(nav.busy() && nav.goal == goal);
    assert(nav.route && !nav.route->empty());
    assert(nav.route->back()->to->edge == goal);
    assert(!nav.routeLanes->empty() && nav.routeLanes->front() == &start);
    // 30 m before the end of the lane (the junction)
    const NavHint& h = nav.update(1.0 / 60, &start, start.len - 30, 30, 100);
    std::printf("  %s: %s, %.1f m, arrow %d\n", tc.what, h.what.c_str(), h.dist, h.arrow);
    assert(h.what == tc.hint);
    assert(h.arrow == tc.arrow);
    assert(!h.done);
    if (tc.arrow != 0) assert(std::fabs(h.dist - 30) < 1e-6);   // the turn is where the lane ends
    // the hint has a text in every language the game ships with built in
    assert(tr(h.what, "en") != h.what && tr(h.what, "de") != h.what);
  }

  // ---- arriving: on the goal road (or beyond its junction, wherever the monitor has the car) – done
  {
    Navigator nav(graph);
    Edge* goal = streetEdge(town, 1, 1, 1, 2);
    assert(nav.setGoal(goal, &start));
    const auto [gx, gz] = middle(*goal);
    // still on the way: not arrived
    assert(!nav.update(1.0 / 60, &start, 10, 20, 100).done);
    // on the goal road's lane
    Lane& on = towards(town, 1, 1, 1, 2);
    const NavHint& h = nav.update(1.0 / 60, &on, 20, gx, gz);
    assert(h.done && h.what == "routeDone" && h.dist == -1 && h.arrow == 0);
    // (the monitor still has the car in the lane it came from, but it stands on the goal road beyond the junction)
    Navigator nav2(graph);
    assert(nav2.setGoal(goal, &start));
    assert(nav2.update(1.0 / 60, &start, start.len, gx + 1, gz).done);

    // clearing drops the route
    nav.clear();
    assert(!nav.route && nav.goal == nullptr && nav.routeLanes->empty() && !nav.busy());
    assert(nav.update(1.0 / 60, &start, 10, 20, 100).what == "navFollow");
  }

  // ---- a goal set before the car's lane is known: the way is found once it is
  {
    Navigator nav(graph);
    Edge* goal = streetEdge(town, 1, 1, 1, 2);
    nav.setGoal(goal, nullptr);
    assert(nav.busy() && nav.goal == goal);
    nav.update(1.0 / 60, &start, start.len - 30, 30, 100);
    assert(nav.route && nav.route->back()->to->edge == goal);
    assert(nav.update(1.0 / 60, &start, start.len - 30, 30, 100).what == "navRight");
  }

  // ---- the destinations of the lessons
  {
    TownOptions big;
    big.cols = 8;
    big.rows = 8;
    const Town t = makeTown(big);
    Lane& from = towards(t, 0, 0, 1, 0);
    Edge* home = streetEdge(t, 0, 0, 1, 0);
    const std::unordered_set<Edge*> none;
    // 'home' is the road the drive began on
    assert(findTarget(*t.world, *t.lanes, "home", 0, 100, from, home, none) == home);
    // a right-before-left junction: a road leading away from one, a few hundred metres off, that can be reached
    std::unordered_set<Edge*> avoid;
    for (int k = 0; k < 4; k++) {
      Edge* e = findTarget(*t.world, *t.lanes, "rbl", 0, 100, from, home, avoid);
      assert(e);
      // an avoided road is never chosen
      assert(!avoid.count(e));
      assert(LaneGraph::drivable(*e, true));
      assert(junctionOfType(*e->a, "rbl") || junctionOfType(*e->b, "rbl"));
      const double d = std::min(std::hypot(e->a->x - 0, e->a->z - 100), std::hypot(e->b->x - 0, e->b->z - 100));
      assert(d > 250 && d < 2700);
      assert(!t.lanes->route(from, *e, false).empty());
      avoid.insert(e);
    }
    // kinds this town has none of: nothing (no lights, no roundabout, no country road, no motorway)
    for (const char* kind : {"signals", "roundabout", "rural", "motorway"}) assert(!findTarget(*t.world, *t.lanes, kind, 0, 100, from, home, none));
  }

  // ---- the lessons: each with its title and introduction, the routes ending at home
  {
    assert(LESSONS.size() >= 12);
    assert(LESSONS[0].id == "basics" && LESSONS[0].kind == "basics" && LESSONS[0].vehicle && *LESSONS[0].vehicle == "car");
    const auto lesson = [](const std::string& id) -> const LessonDef& {
      const auto it = std::find_if(LESSONS.begin(), LESSONS.end(), [&id](const LessonDef& l) { return l.id == id; });
      assert(it != LESSONS.end());
      return *it;
    };
    assert(lesson("rbl").kind == "route" && (lesson("rbl").targets == std::vector<TargetType>{"rbl", "rbl", "home"}));
    assert(lesson("exam").kind == "exam" && lesson("exam").targets.size() >= 5);
    // (today the car's test is the test of every class but CE, which has its own: 1.7.7's list, the draft had it for the car only)
    assert(lesson("exam").notFor && std::count(lesson("exam").notFor->begin(), lesson("exam").notFor->end(), "truck"));
    std::unordered_set<std::string> ids;
    for (const LessonDef& l : LESSONS) {
      assert(ids.insert(l.id).second);   // each once
      if (l.kind == "route" || l.kind == "exam") assert(!l.targets.empty() && l.targets.back() == "home");
      for (const char* lang : {"de", "en"}) {
        const std::string title = lessonTitle(l.id, lang);
        const std::string intro = lessonIntro(l.id, lang);
        if (title.empty() || title == "lesson." + l.id + ".title" || intro.empty() || intro == "lesson." + l.id + ".intro") std::fprintf(stderr, "lesson %s (%s): no text\n", l.id.c_str(), lang);
        assert(!title.empty() && title != "lesson." + l.id + ".title");
        assert(!intro.empty() && intro != "lesson." + l.id + ".intro");
      }
    }
    assert(lessonTitle("exam", "de") == "Prüfungsfahrt");
  }

  // ---- sanitizeWaysFor3d + Navigator::setWays deduplication & non-looping progression on saved routes
  {
    const RouteGraph g = routeGraphOf(graph);
    Lane& w0Lane = towards(town, 0, 1, 1, 1);
    Lane& w1Lane = towards(town, 1, 1, 2, 1);
    Lane& w2Lane = towards(town, 2, 1, 2, 2);
    const int w0 = wayOf(w0Lane);
    const int w1 = wayOf(w1Lane);
    const int w2 = wayOf(w2Lane);
    // Input with duplicate start way, synthetic out-of-range footpath way, and skipped gap
    const std::vector<int> dirty = {w0, w0, g.n + 42, w2, w2};
    const std::vector<int> clean = sanitizeWaysFor3d(g, dirty);
    assert(clean.size() >= 3);
    assert(clean.front() == w0 && clean.back() == w2);
    for (size_t i = 0; i < clean.size(); ++i) {
      assert(clean[i] >= 0 && clean[i] < g.n && g.len[static_cast<size_t>(clean[i])] > 0.0f);
      if (i > 0) assert(clean[i] != clean[i - 1]);
    }
    // Navigator::setWays must skip a duplicated leading `from` way instead of leaving `route` empty
    Navigator nav(graph);
    nav.net = &g;
    nav.setWays({w0, w1, w2}, w0Lane, true);
    assert(nav.route && nav.route->size() == 2);
    assert((*nav.route)[0]->from == &w0Lane && (*nav.route)[0]->to == &w1Lane);
    assert((*nav.route)[1]->from == &w1Lane && (*nav.route)[1]->to == &w2Lane);
  }

  std::printf("nav_test: ok\n");
  return 0;
}
