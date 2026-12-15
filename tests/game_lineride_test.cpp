// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 15: "from public transport list, on-click i want to see route on map and be able to look
 * (at full) way of selected route in 3D world (like attach camera to bus)"), in the game on the real map:
 *
 *   a free drive; the big map opened, a tram line chosen from its list of lines: its course is on the map and its
 *   card is up – the courses to choose from, the stop to begin at, the view, "Ride this line";
 *   the ride: the map shuts, the world's clock stands at the trip's time at the first stop, the camera is in a
 *   passenger's seat of the tram, the strip names the next stop; "next stop" rides on from there; at ×4 the tram is
 *   ridden to its last stop – it is found among the trams nearly all the way, the camera stays with it, the stops
 *   go by in their order; at the end the strip offers the way back and "again" instead of dropping the camera
 *   somewhere; "back to my vehicle" ends it: the clock, the camera and the player's vehicle are as before.
 *
 * It needs the real map (with its timetables) and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/rail.h"
#include "game/c26.h"
#include "game/clock.h"
#include "game/game.h"
#include "game/lineride.h"
#include "game/railedit.h"
#include "game/spectate.h"
#include "game/transitsource.h"
#include "i18n/index.h"
#include "patch/transit.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "sim/rail.h"
#include "sim/timetable.h"
#include "ui/bigmap.h"
#include "ui/editor/shell.h"
#include "ui/transitmap.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

/** A small timetable with one tram line and one stop place, for the stop popup's clock button. */
class PopupSource : public TransitSource {
 public:
  Timetable tt;
  Stops stops_{StopsJson{1, {"Baunatal"}, {{"Markt", 0, STOP_FLAG_BUS, 0.0, 0.0}}, {}, {}}};
  PopupSource() {
    tt.lines.resize(1);
    tt.lines[0] = std::make_unique<TimetableLine>();
    TimetableLine& line = *tt.lines[0];
    line.kind = "tram";
    line.index = 0;
    line.ref = "4";
    line.colour = "#f08100";
    line.patterns.resize(1);
    TimetablePattern& p = line.patterns[0];
    p.line = &line;
    p.stops = {"Depot", "Markt", "Rathaus"};
    p.dep = {0, 100, 200};
    p.arr = {0, 90, 190};
    p.lineStops = {0, 1, 2};
    p.places = {0, 0, 0};
    p.to = "Rathaus";
    p.dests = {"Rathaus", "Rathaus", "Rathaus"};
    p.starts[static_cast<size_t>(DAY_WEEKDAY)] = {8 * 3600};
    tt.placeCalls[0].push_back(StopCall{&p, 1});
  }
  const Timetable* timetable() override { return &tt; }
  ServiceTime now() override { return weekTime(3, 8 * 3600 - 120); }
  const LineJson* tramLine(int) override { return nullptr; }
  std::optional<Spot> tramSpot(int, const std::pair<int, double>&, const std::pair<int, double>&, double) override { return std::nullopt; }
  TransitCourse tramCourse(int) override { return nullptr; }
  BusLines* busLines() override { return nullptr; }
  TransitCourse wayCourse(int) override { return nullptr; }
  Stops* stops() override { return &stops_; }
};

void stopPopupClock() {
  PopupSource src;
  int calls = 0;
  LineRideRequest seen;
  bool have = false;
  TransitMapHost h;
  h.lang = [] { return std::string("en"); };
  h.source = [&]() -> TransitSource* { return &src; };
  h.canWatch = [] { return false; };
  h.watch = [](const WatchRequest&) {};
  h.clockTo = [&](const LineRideRequest& r) {
    calls++;
    seen = r;
    have = true;
  };
  h.redraw = [] {};
  TransitLayer layer(h);
  const dom::El ui = dom::el("div", "bm-ui");
  const dom::El bottom = dom::el("div", "bm-bottom");
  ui.append(bottom);
  layer.attach(ui, bottom);
  Canvas canvas(400, 300);
  Ctx2D g = canvas.getContext2D();
  layer.draw(g, 400, 300, 1.0, 0, 0);
  CHECK(layer.tap(200, 150), "a tap on the stop opens its popup");
  const std::vector<dom::El> clocks = layer.popup().querySelectorAll(".bm-dep-clock");
  CHECK(clocks.size() == 1, "the stop popup offers %zu clock buttons", clocks.size());
  if (!clocks.empty()) {
    CHECK(clocks[0].title() == tr("cam.ride.clock", "en"), "the stop clock button says what it does: '%s'", clocks[0].title().c_str());
    clocks[0].click();
    CHECK(calls == 1 && have && seen.kind == "tram" && seen.line == 0 && seen.ref == "4" && seen.pattern == &src.tt.lines[0]->patterns[0] && seen.from == 1 && seen.view == "passenger",
          "the stop clock button asks the game for the next departure from that stop (calls %d, from %d)", calls, seen.from);
  }
  layer.detach();
}

}  // namespace

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_lineride_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  // (the clock is the test's – Wednesday 9 December 2026, 11:00 in Kassel: a picture is a fifteenth of a second)
  const double step = 1000.0 / 15;
  plat::native::manualClock(true, 1796810400000.0);
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&traffic=20&quality=low")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    plat::native::advance(step);
    now += step;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;
  const double carX = game.mpos[0], carZ = game.mpos[2];
  const std::string wasView = game.cameraMode;

  // the timetables and the lines
  TransitSource* src = game.transitData();
  for (int i = 0; i < 15 * 120 && !(src && src->timetable() && src->tramLineCount() > 0); i++) {
    picture();
    src = game.transitData();
  }
  const Timetable* tt = src ? src->timetable() : nullptr;
  CHECK(tt != nullptr, "this map has no timetables");
  if (!tt) return 1;
  // a tram line with a course of five stops or more – the shortest such course (the ride is to its end)
  const std::vector<LineListEntry> list = lineList(*src, [](const TransitKind&, int, const std::string&, const std::string& own) { return own.empty() ? std::string("#888") : own; });
  std::optional<LineListEntry> chosen;
  const TimetablePattern* course = nullptr;
  for (const LineListEntry& e : list) {
    if (e.kind != "tram") continue;
    // (what the card offers: of each destination the longest course, four at most – of those the shortest ride)
    std::vector<const TimetablePattern*> offered;
    for (const TimetablePattern* p : ridePatterns(*tt, e.kind, e.variants)) {
      const std::string to = !p->to.empty() ? p->to : p->stops.back();
      bool have = false;
      for (const TimetablePattern* q : offered) have = have || (!q->to.empty() ? q->to : q->stops.back()) == to;
      if (!have && offered.size() < 4) offered.push_back(p);
    }
    for (const TimetablePattern* p : offered) {
      if (p->stops.size() < 5 || p->starts[static_cast<size_t>(DAY_WEEKDAY)].empty()) continue;
      if (!course || p->arr.back() < course->arr.back()) {
        course = p;
        chosen = e;
      }
    }
  }
  CHECK(course != nullptr, "no tram line with a timetable among %zu lines", list.size());
  if (!course || !chosen) return 1;
  int stops = static_cast<int>(course->stops.size());
  std::printf("tram %s: %s → %s, %d stops, %.0f minutes\n", chosen->ref.c_str(), course->stops.front().c_str(), course->stops.back().c_str(), stops, course->arr.back() / 60);

  // ---- the big map: the line chosen from the list – its course, its card
  game.openMap();
  for (int i = 0; i < 10; i++) picture();
  CHECK(game.state == "map" && game.bigMap && game.bigMap->transitLayer(), "the map is not open (%s)", game.state.c_str());
  if (!game.bigMap || !game.bigMap->transitLayer()) return 1;
  TransitLayer& layer = *game.bigMap->transitLayer();
  layer.chooseLine(*chosen);
  CHECK(layer.lineShown(chosen->kind, chosen->index) && !layer.shownStops().empty(), "the line's course and stops are not on the map");
  const dom::El card = layer.popup();
  CHECK(layer.lineCardOpen() && card && !card.hidden() && card.querySelector(".bm-card-ride"), "the line's card is not up");
  if (!card || !card.querySelector(".bm-card-ride")) return 1;
  const std::vector<dom::El> dirs = card.querySelectorAll(".bm-card-dirs button");
  CHECK(!dirs.empty() && dirs.size() <= 4 && card.querySelectorAll(".bm-card-views button").size() == 3 && card.querySelector(".bm-card-views button[data-view=passenger]").getAttribute("aria-pressed") == "true",
        "the card offers %zu courses and three views, the passenger's chosen", dirs.size());
  // the course to ride: the one towards its last stop
  const std::string towards = "→ " + (!course->to.empty() ? course->to : course->stops.back());
  for (const dom::El& b : card.querySelectorAll(".bm-card-dirs button"))
    if (b.textContent() == towards && b.getAttribute("aria-pressed") != "true") {
      b.click();
      break;
    }
  CHECK(layer.popup().querySelector(".bm-card-stop").textContent().rfind(course->stops[0], 0) == 0, "the card begins at the first stop: %s", layer.popup().querySelector(".bm-card-stop").textContent().c_str());
  // (one stop on and back: the stop to begin at can be chosen)
  layer.popup().querySelector(".bm-card-more").click();
  CHECK(layer.popup().querySelector(".bm-card-stop").textContent().rfind(course->stops[1], 0) == 0, "the next stop to begin at: %s", layer.popup().querySelector(".bm-card-stop").textContent().c_str());
  layer.popup().querySelector(".bm-card-less").click();
  CHECK(!layer.popup().querySelector(".bm-card-ride").disabled(), "\"Ride this line\" cannot be pressed in a free drive");
  CHECK(static_cast<bool>(layer.popup().querySelector(".bm-card-clock")), "the card does not offer to set the clock to the line's next departure");
  layer.popup().querySelector(".bm-card-ride").click();

  // ---- the ride begins
  CHECK(game.state == "drive" && game.watcher && game.c26 && game.c26->ride, "the ride does not begin (%s)", game.state.c_str());
  if (!game.c26 || !game.c26->ride || !game.watcher) return 1;
  const LineRideRequest asked = game.c26->ride->req;
  {
    const LineRide& r = *game.c26->ride;
    CHECK(r.leg.pattern == course, "the card's course is not the one ridden (%zu stops, not %d)", r.leg.pattern ? r.leg.pattern->stops.size() : 0, stops);
    // (whatever the card chose is what the rest looks at)
    course = r.leg.pattern;
    stops = static_cast<int>(course->stops.size());
    CHECK(r.leg.pattern == course && r.leg.from == 0 && game.watcher->view == "passenger" && game.watcher->rideSeat && !gameClock.real(), "the ride: from stop %d, seen from %s", r.leg.from, game.watcher->view.c_str());
    CHECK(std::abs(gameNow() - r.leg.momentAt(0)) < 2000, "the world's clock is %.0f s from the trip's time at the stop", (gameNow() - r.leg.momentAt(0)) / 1000);
    const dom::El strip = game.ui.querySelector(".c26-ride");
    CHECK(strip && strip.querySelector(".c26-ride-next") && strip.querySelectorAll(".c26-ride-speed").size() == 3 && strip.querySelector(".c26-ride-words b").textContent().find(course->stops[1]) != std::string::npos,
          "the strip names the next stop: %s", strip ? strip.querySelector(".c26-ride-words").textContent().c_str() : "no strip");
  }
  const auto tramOf = [&]() -> const RailVehicle* {
    const std::string trip = game.c26->ride->leg.watch.trip;
    for (const auto& v : game.rail->vehicles)
      if (v->trip == trip) return v.get();
    return nullptr;
  };
  // the tram comes (the world round its stop loads), the camera sits in it
  int waited = 0;
  for (; waited < 15 * 90 && !tramOf(); waited++) picture();
  CHECK(tramOf() != nullptr, "the tram of the trip never came (%d pictures)", waited);
  for (int i = 0; i < 30; i++) picture();
  if (const RailVehicle* tram = tramOf()) {
    const Vector3& cam = game.app.camera->position;
    const double off = std::hypot(cam.x - tram->cars[0].x, cam.z - tram->cars[0].z), up = cam.y - tram->cars[0].y;
    CHECK(off < 12 && up > 1 && up < 4, "the camera is not in the tram: %.1f m from its first car, %.1f m above its floor", off, up);
  }
  // the course on the corner map: the line's course along which the tram runs, the trip's stops on it
  if (const RailVehicle* tram = tramOf()) {
    const LineRide& r = *game.c26->ride;
    CHECK(r.course && r.course->size() >= 4 && !r.colour.empty() && r.stops && static_cast<int>(r.stops->size()) == stops, "the ride's course for the corner map: %zu numbers, %zu stops of %d, colour '%s'",
          r.course ? r.course->size() : 0, r.stops ? r.stops->size() : 0, stops, r.colour.c_str());
    double closest = 1e9;
    if (r.course)
      for (size_t i = 0; i + 1 < r.course->size(); i += 2)
        if (std::isfinite((*r.course)[i])) closest = std::min(closest, std::hypot((*r.course)[i] - tram->cars[0].x, (*r.course)[i + 1] - tram->cars[0].z));
    int known = 0;
    if (r.stops)
      for (const auto& p : *r.stops) known += std::isfinite(p[0]) ? 1 : 0;
    CHECK(closest < 25 && known * 2 >= stops, "the tram is %.0f m from the course drawn; %d of %d stops placed", closest, known, stops);
    if (r.stops && std::isfinite((*r.stops)[0][0])) {
      const double d0 = std::hypot((*r.stops)[0][0] - tram->cars[0].x, (*r.stops)[0][1] - tram->cars[0].z);
      CHECK(d0 < 80, "the first stop is drawn %.0f m from the tram standing there", d0);
    }
  }
  // "next stop": the ride goes on from there
  {
    const int before = game.c26->ride->at.to;
    game.ui.querySelector(".c26-ride .c26-ride-next").click();
    picture();
    const RideAt at = game.c26->ride->at;
    // (standing there – or, where the timetable gives the stop no time, just leaving it)
    CHECK(at.from == before, "\"next stop\" rides on from stop %d: now at %d, standing %d", before, at.from, at.standing ? 1 : 0);
  }
  // the list of stops opens and shuts
  game.ui.querySelector(".c26-ride .c26-ride-stops").click();
  picture();
  CHECK(static_cast<int>(game.ui.querySelectorAll(".c26-ride .c26-ride-stop").size()) == stops, "the list has %zu stops of %d", game.ui.querySelectorAll(".c26-ride .c26-ride-stop").size(), stops);
  game.ui.querySelector(".c26-ride .c26-ride-stops").click();
  picture();
  // ×4, to the end
  game.ui.querySelector(".c26-ride .c26-ride-speed[data-speed='4']").click();
  picture();
  CHECK(gameClock.rate() == 4 && game.c26->ride->speed == 4, "the ride runs at ×%.0f", gameClock.rate());
  int frames = 0, missing = 0, far = 0, backwards = 0, lastTo = game.c26->ride->at.to, reached = lastTo;
  const double began = gameNow();
  for (; frames < 15 * 60 * 25 && game.c26->ride && !game.c26->ride->over && game.watcher; frames++) {
    picture();
    if (!game.c26->ride) break;
    const RideAt at = game.c26->ride->at;
    if (at.to < lastTo) backwards++;
    lastTo = at.to;
    reached = std::max(reached, at.to);
    const RailVehicle* tram = tramOf();
    if (!tram) {
      missing++;
      continue;
    }
    const Vector3& cam = game.app.camera->position;
    if (std::hypot(cam.x - tram->cars[0].x, cam.z - tram->cars[0].z) > 15) far++;
  }
  const double rode = (gameNow() - began) / 1000;
  std::printf("ridden: %d pictures, %.0f s of the world's time (%.1f times the pictures'), to stop %d of %d; the tram missing in %d pictures, the camera away from it in %d\n", frames, rode,
              rode / std::max(1.0, frames / 15.0), reached + 1, stops, missing, far);
  CHECK(game.c26->ride && game.c26->ride->over && reached == stops - 1, "the ride did not reach the last stop (stop %d of %d)", reached + 1, stops);
  CHECK(backwards == 0, "the stops went backwards %d times", backwards);
  CHECK(rode / std::max(1.0, frames / 15.0) > 3, "×4 ran at ×%.1f", rode / std::max(1.0, frames / 15.0));
  CHECK(missing < frames / 10 + 30 && far < frames / 20 + 15, "the tram was missing in %d, the camera away from it in %d of %d pictures", missing, far, frames);
  if (!game.c26->ride) return 1;
  // the end: no drop to somewhere – the way back or again, the camera still with the line
  picture();
  {
    const dom::El strip = game.ui.querySelector(".c26-ride");
    CHECK(strip && strip.querySelector(".c26-ride-again") && strip.querySelector(".c26-ride-leave") && strip.querySelector(".c26-ride-words b").textContent().find(course->stops.back()) != std::string::npos && game.watcher &&
              gameClock.rate() == 1,
          "the end of the line: %s", strip ? strip.textContent().c_str() : "no strip");
    const TimetablePattern* back = wayBack(*tt, chosen->kind, game.c26->ride->lines, *course);
    CHECK((back != nullptr) == static_cast<bool>(strip.querySelector(".c26-ride-back")), "the way back is %s, its button %s", back ? "there" : "none", strip.querySelector(".c26-ride-back") ? "there" : "not");
    // the way back begins a ride of its own, from its first stop
    if (back && strip.querySelector(".c26-ride-back")) {
      strip.querySelector(".c26-ride-back").click();
      picture();
      CHECK(game.c26->ride && game.c26->ride->leg.pattern == back && !game.c26->ride->over && game.c26->ride->at.from == 0 && game.watcher, "the way back does not begin");
    }
  }
  // "back to my vehicle" (the watch bar's): the ride ends with the watching
  game.endWatch();
  for (int i = 0; i < 5; i++) picture();
  CHECK(!game.c26->ride && !game.watcher && !game.ui.querySelector(".c26-ride") && gameClock.real() && gameClock.rate() == 1, "the ride is not over");
  CHECK(game.state == "drive" && game.cameraMode == wasView && std::hypot(game.mpos[0] - carX, game.mpos[2] - carZ) < 3, "the player's vehicle is not where it was (%.1f m off)", std::hypot(game.mpos[0] - carX, game.mpos[2] - carZ));

  // ---- only the clock: the world at the line's next departure from the stop, the player in their own vehicle
  if (game.state == "drive") {
    const double before = gameNow();
    const bool set = game.clockToLine(asked);
    for (int i = 0; i < 5; i++) picture();
    const Timetable* table = game.transitData() ? game.transitData()->timetable() : nullptr;
    const std::optional<RideLeg> leg = table ? planRide(*table, asked, before) : std::nullopt;
    CHECK(set && leg && !game.watcher && game.state == "drive" && !gameClock.real(), "the clock was not set to the line's departure (%s)", game.state.c_str());
    if (leg) {
      const double early = leg->momentAt(asked.from) - gameNow();
      CHECK(early > 20000 && early < 31000, "the world's clock is %.0f s before the departure, not half a minute", early / 1000);
    }
  } else {
    CHECK(false, "not back in the drive for the clock (%s)", game.state.c_str());
  }

  // ---- pause -> map -> "Set clock to its next departure" closes straight into live drive with the jumped clock and toast
  if (game.state == "drive") {
    game.pause();
    CHECK(game.state == "pause", "the pause opens (%s)", game.state.c_str());
    game.openMap();
    for (int i = 0; i < 10; i++) picture();
    CHECK(game.state == "map" && game.mapFrom == "pause" && game.bigMap, "the map opened from pause (%s, from %s)", game.state.c_str(), game.mapFrom.c_str());
    const double beforeMap = gameNow();
    const bool setMap = game.clockToLine(asked);
    for (int i = 0; i < 6; i++) picture();
    const Timetable* table2 = game.transitData() ? game.transitData()->timetable() : nullptr;
    const std::optional<RideLeg> leg2 = table2 ? planRide(*table2, asked, beforeMap) : std::nullopt;
    CHECK(setMap && leg2 && !game.watcher && game.state == "drive" && !gameClock.real() && game.hud->hudShown(), "pause -> map clock jump leaves state '%s' (set=%d)", game.state.c_str(), setMap ? 1 : 0);
    CHECK(!game.ui.querySelector(".panel.pause"), "the pause overlay is still up after the clock jump");
    if (leg2) {
      const double early = leg2->momentAt(asked.from) - gameNow();
      CHECK(early > 20000 && early < 31000, "pause -> map: the world's clock is %.0f s before the departure, not half a minute", early / 1000);
      // the announced time is Europe/Berlin service time (matches the timetable, not the host timezone)
      const ServiceTime st = serviceTime(leg2->momentAt(asked.from));
      const int sec = ((static_cast<int>(std::floor(st.s)) % 86400) + 86400) % 86400;
      char hhmm[16];
      std::snprintf(hhmm, sizeof hhmm, "%02d:%02d", sec / 3600, (sec % 3600) / 60);
      const std::shared_ptr<const Notice> note = game.hud->noticeNow();
      CHECK(note && note->title.find(hhmm) != std::string::npos && note->title.find(asked.ref) != std::string::npos, "the toast names the Berlin departure %s: '%s'", hhmm,
            note ? note->title.c_str() : "none");
      const dom::El navText = game.ui.querySelector(".hud .nav b");
      CHECK(navText && navText.textContent().find(hhmm) != std::string::npos, "the HUD toast shows %s: '%s'", hhmm, navText ? navText.textContent().c_str() : "none");
    }
    // ---- failure feedback: no ride from the last stop -> returns false and shows the hint toast
    LineRideRequest bad = asked;
    bad.from = static_cast<int>(bad.pattern->stops.size()) - 1;
    const bool setBad = game.clockToLine(bad);
    for (int i = 0; i < 5; i++) picture();
    const std::shared_ptr<const Notice> failNote = game.hud->noticeNow();
    CHECK(!setBad && game.state == "drive" && failNote && failNote->title == tr("cam.ride.none", "en"), "the failed clock jump says why: '%s'", failNote ? failNote->title.c_str() : "none");
  } else {
    CHECK(false, "not in the drive for the pause -> map clock test (%s)", game.state.c_str());
  }

  gameClock.reset();
  game.clockJumped();
  for (int i = 0; i < 5; i++) picture();

  // ---- from the editor: the line's sheet in "Rails, stops and lines" – its timetable changed, then "Ride this line"
  {
    std::printf("- the editor: a line's sheet, its timetable changed, ridden\n");
    game.enterEditor(game.mpos[0], game.mpos[1], game.mpos[2]);
    for (int i = 0; i < 20; i++) picture();
    CHECK(game.state == "edit" && game.editor && game.editorShell, "the editor is open (%s)", game.state.c_str());
    ed::RailEditor* re = game.state == "edit" ? railEditor(game) : nullptr;
    CHECK(re != nullptr, "the editor's rails, stops and lines");
    if (!re || !game.editorShell) return 1;
    ed::Shell& shell = *game.editorShell;
    CHECK(re->setHeadway(chosen->index, patch::Headway{5 * 3600, 23 * 3600, 7}), "the line's timetable: every 7 minutes");
    game.editor->selected = re->lineThing(chosen->index);
    // (the timetables are read again with the change)
    dom::El go;
    for (int i = 0; i < 15 * 60; i++) {
      picture();
      shell.refresh();
      go = shell.inspector.querySelector(".ed-c26-ride-go");
      if (go && !go.disabled()) break;
    }
    CHECK(go && !go.disabled(), "the line's sheet offers \"Ride this line\" (%s)", go ? "disabled" : "missing");
    if (!go || go.disabled()) return 1;
    go.click();
    for (int i = 0; i < 5; i++) picture();
    CHECK(game.state == "drive" && game.c26->ride && game.watcher && game.c26->rideFromEditor && game.c26->ride->leg.from == 0,
          "the ride from the editor does not begin (%s)", game.state.c_str());
    if (game.c26->ride) {
      const TimetablePattern* p = game.c26->ride->leg.pattern;
      CHECK(p && p->stops.size() >= 2 && game.c26->ride->req.kind == "tram" && game.c26->ride->req.ref == chosen->ref, "the line ridden: %s", game.c26->ride->req.ref.c_str());
      // (every 7 minutes now: the next trip leaves the first stop within them)
      const std::optional<RideLeg> next = planRide(*game.transitData()->timetable(), game.c26->ride->req, gameNow());
      CHECK(next.has_value(), "the edited line has trips to ride");
    }
    // the ride ended: back in the editor where it was asked
    game.endLineRide();
    for (int i = 0; i < 10; i++) picture();
    CHECK(!game.c26->ride && !game.c26->rideFromEditor && game.state == "edit", "back in the editor after the ride (%s)", game.state.c_str());
  }

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  stopPopupClock();
  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_lineride: ok\n");
  return 0;
}
