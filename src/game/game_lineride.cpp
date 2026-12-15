// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 15): "Ride this line" in the game – game/lineride.h says which trip and which moment;
 * here the world's clock is put there, the vehicle is watched (game/spectate.h), and the strip of the ride is
 * drawn: the next stop, a step to the stop before or after, the list of the stops (a tap rides on from there),
 * the speed, and at the last stop the way back.
 */
#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

#include "game/c26.h"
#include "game/clock.h"
#include "game/game.h"
#include "game/lineride.h"
#include "game/spectate.h"
#include "i18n/index.h"
#include "input/input.h"
#include "platform/dom.h"
#include "ui/hud.h"
#include "render/tiles.h"
#include "ui/transitmap.h"

namespace fs {

namespace {

using dom::el;

/** the lines that are the line of a request (both directions), as the list of lines groups them – and the line's colour */
std::vector<int> linesOf(TransitSource& src, const TransitKind& kind, int line, std::string* colour = nullptr) {
  for (const LineListEntry& e : lineList(src, [](const TransitKind& k, int, const std::string& ref, const std::string& own) { return lineColour(k, ref, own.empty() ? std::vector<std::string>{} : std::vector<std::string>{own}); }))
    if (e.kind == kind && std::find(e.variants.begin(), e.variants.end(), line) != e.variants.end()) {
      if (colour) *colour = e.colour;
      return e.variants;
    }
  return {line};
}

/** the course of a ride on the corner map: the line's pieces one after the other, and where the trip's stops stand */
void courseOf(TransitSource& src, LineRide& r) {
  auto course = std::make_shared<std::vector<float>>();
  for (const TransitCourse& c : transitLineCourses(src, r.req.kind, r.req.line))
    if (c && c->size() >= 4) {
      // (a NaN pair between pieces: the map lifts the pen there)
      if (!course->empty()) course->insert(course->end(), {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()});
      course->insert(course->end(), c->begin(), c->end());
    }
  r.course = course;
  r.stops = std::make_shared<const std::vector<std::array<double, 2>>>(r.leg.pattern ? patternStopSpots(src, *r.leg.pattern) : std::vector<std::array<double, 2>>{});
  if (r.colour.empty()) r.colour = r.req.kind == "tram" ? "#e3000f" : "#1f6fd1";
}

/** the ride is over for good: its strip goes, the world's clock is what it was */
void finishRide(Game& game) {
  if (!game.c26 || !game.c26->ride) return;
  std::unique_ptr<LineRide> r = std::move(game.c26->ride);
  if (r->strip) r->strip.remove();
  if (gameClock.rate() != 1) gameClock.setRate(1);
  if (r->clockWasReal && !gameClock.real()) {
    gameClock.reset();
    game.clockJumped();
  }
  // (ridden from a line's sheet in the editor: back into the editor where it was)
  if (game.c26->rideFromEditor) {
    game.c26->rideFromEditor = false;
    if (game.state == "drive" && game.canEdit()) {
      const std::array<double, 2> at = game.c26->rideEditorAt;
      const double gy = game.app.tiles->heightAt(at[0], at[1]);
      game.enterEditor(at[0], std::isnan(gy) ? game.mpos[1] : gy, at[1]);
    }
  }
}

void skipTo(Game& game, int stop) {
  LineRide* r = game.c26 ? game.c26->ride.get() : nullptr;
  if (!r || !r->leg.pattern) return;
  const int n = static_cast<int>(r->leg.pattern->stops.size());
  // (from the last stop there is nowhere to ride to: the one before it at most)
  const int k = std::clamp(stop, 0, n - 2);
  gameClock.set(r->leg.momentAt(k));
  game.clockJumped();
  r->over = false;
  r->drawn.clear();
  game.camSnap = true;
}

void drawStrip(Game& game) {
  LineRide& r = *game.c26->ride;
  const TimetablePattern& p = *r.leg.pattern;
  const std::string lang = game.settings.lang;
  const int n = static_cast<int>(p.stops.size());
  const std::string key = std::to_string(r.at.from) + "|" + std::to_string(r.at.to) + "|" + (r.at.standing ? "s" : "r") + "|" + std::to_string(static_cast<int>(std::ceil(std::max(0.0, r.at.until) / 60))) + "|" +
                          (r.over ? "o" : "") + "|" + (r.listOpen ? "l" : "") + "|" + std::to_string(r.speed) + "|" + lang;
  if (r.strip && key == r.drawn) return;
  r.drawn = key;
  if (!r.strip) {
    r.strip = el("div", "c26-ride");
    game.ui.append(r.strip);
  }
  const dom::El s = r.strip;
  s.replaceChildren();
  Game* g = &game;
  const auto button = [](const std::string& cls, const std::string& words, const std::string& title, std::function<void()> run) {
    const dom::El b = el("button", "btn " + cls, words);
    b.type("button");
    if (!title.empty()) {
      b.title(title);
      b.setAttribute("aria-label", title);
    }
    b.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
    b.onclick([run = std::move(run)](dom::Event& e) {
      e.stopPropagation();
      // (a copy: what it does may draw the strip anew, and this button goes)
      const std::function<void()> fn = run;
      fn();
    });
    return b;
  };
  const auto stopName = [&p](int k) { return k >= 0 && static_cast<size_t>(k) < p.stops.size() ? p.stops[static_cast<size_t>(k)] : std::string(); };
  const dom::El words = el("div", "c26-ride-words");
  words.setAttribute("role", "status");
  if (r.over) {
    words.append(el("b", "", tr("cam.ride.end", lang, {{"stop", stopName(n - 1)}})));
    s.append(words);
    const dom::El row = el("div", "c26-ride-row");
    TransitSource* src = game.transitData();
    const Timetable* tt = src ? src->timetable() : nullptr;
    const TimetablePattern* back = tt ? wayBack(*tt, r.leg.kind, r.lines, p) : nullptr;
    if (back) {
      row.append(button("c26-ride-back", tr("cam.ride.wayBack", lang, {{"to", !back->to.empty() ? back->to : back->stops.back()}}), "", [g, back] {
        LineRide* ride = g->c26 ? g->c26->ride.get() : nullptr;
        TransitSource* source = g->transitData();
        const Timetable* table = source ? source->timetable() : nullptr;
        if (!ride || !table) return;
        LineRideRequest next = ride->req;
        next.pattern = back;
        next.line = rideLineOf(*table, next.kind, ride->lines, back);
        next.from = 0;
        if (g->watcher) next.view = g->watcher->view == "free" ? "chase" : g->watcher->view;
        if (next.line >= 0) g->rideLine(next);
      }));
    }
    row.append(button("ghost c26-ride-again", tr("cam.ride.again", lang), "", [g] {
                 if (g->c26 && g->c26->ride) skipTo(*g, g->c26->ride->leg.from);
               }),
               button("ghost c26-ride-leave", tr("watchBack", lang), "", [g] { g->endLineRide(); }));
    s.append(row);
    return;
  }
  const double mins = std::ceil(std::max(0.0, r.at.until) / 60);
  words.append(el("b", "", r.at.standing ? tr("transitAt", lang, {{"stop", stopName(r.at.from)}}) : tr("transitNext", lang, {{"stop", stopName(r.at.to)}, {"min", mins}})),
               el("small", "", tr("cam.ride.count", lang, {{"n", static_cast<double>(r.at.to + 1)}, {"m", static_cast<double>(n)}})));
  s.append(words);
  const dom::El row = el("div", "c26-ride-row");
  const dom::El prev = button("ghost c26-ride-prev", "‹", tr("cam.ride.prev", lang), [g] {
    if (g->c26 && g->c26->ride) skipTo(*g, g->c26->ride->at.from - (g->c26->ride->at.standing ? 1 : 0));
  });
  prev.disabled(r.at.from <= 0 && r.at.standing);
  const dom::El next = button("ghost c26-ride-next", "›", tr("cam.ride.next", lang), [g] {
    if (g->c26 && g->c26->ride) skipTo(*g, g->c26->ride->at.to);
  });
  next.disabled(r.at.to >= n - 1);
  const dom::El list = button(std::string("ghost c26-ride-stops") + (r.listOpen ? " on" : ""), tr("cam.ride.stops", lang), "", [g] {
    if (LineRide* ride = g->c26 ? g->c26->ride.get() : nullptr) {
      ride->listOpen = !ride->listOpen;
      ride->drawn.clear();
    }
  });
  list.setAttribute("aria-expanded", r.listOpen ? "true" : "false");
  row.append(prev, next, list);
  for (const double sp : RIDE_SPEEDS) {
    const bool on = r.speed == sp;
    const dom::El b = button(std::string(on ? "" : "ghost ") + "c26-ride-speed", "×" + std::to_string(static_cast<int>(sp)), tr("cam.ride.speed", lang, {{"n", sp}}), [g, sp] {
      if (LineRide* ride = g->c26 ? g->c26->ride.get() : nullptr) {
        ride->speed = sp;
        gameClock.setRate(sp);
        ride->drawn.clear();
      }
    });
    b.setAttribute("aria-pressed", on ? "true" : "false");
    b.dataset("speed", std::to_string(static_cast<int>(sp)));
    row.append(b);
  }
  s.append(row);
  if (r.listOpen) {
    const dom::El ul = el("div", "c26-ride-list");
    for (int k = 0; k < n; k++) {
      const bool here = k == (r.at.standing ? r.at.from : r.at.to);
      const dom::El b = button(std::string(here ? "" : "ghost ") + "c26-ride-stop", stopName(k), "", [g, k] {
        if (LineRide* ride = g->c26 ? g->c26->ride.get() : nullptr) {
          ride->listOpen = false;
          skipTo(*g, k);
        }
      });
      b.dataset("stop", std::to_string(k));
      // (nowhere to ride to from the last one)
      b.disabled(k == n - 1);
      ul.append(b);
    }
    s.append(ul);
  }
}

}  // namespace

bool Game::rideLine(const LineRideRequest& req) {
  if (state == "map" && mapFrom == "menu") {
    // from the main menu: a free drive begins, and the ride with it once the vehicle is placed (as startWatch)
    closeMap();
    const Settings::LastStart ls = settings.lastStart;
    begin("free", ls.spawn, true, ls.address ? &*ls.address : nullptr);
    const LineRideRequest r = req;
    afterPlace = [this, r] { rideLine(r); };
    return true;
  }
  TransitSource* src = transitData();
  const Timetable* tt = src ? src->timetable() : nullptr;
  if (!src || !tt || lesson || replay || (state != "map" && state != "drive" && state != "pause")) return false;
  C26& lc = laneC();
  // (a ride after a ride – the way back: the clock to go back to is the one before the first)
  const bool wasReal = lc.ride ? lc.ride->clockWasReal : gameClock.real();
  const std::optional<RideLeg> leg = planRide(*tt, req, gameNow());
  if (!leg) return false;
  if (lc.ride && lc.ride->strip) lc.ride->strip.remove();
  lc.ride = std::make_unique<LineRide>();
  LineRide& r = *lc.ride;
  r.req = req;
  r.req.pattern = leg->pattern;
  r.lines = linesOf(*src, req.kind, req.line, &r.colour);
  r.leg = *leg;
  courseOf(*src, r);
  r.clockWasReal = wasReal;
  if (gameClock.rate() != 1) gameClock.setRate(1);
  // the world at the moment the trip stands at the stop: its vehicle is there at once
  gameClock.set(leg->momentAt(req.from));
  clockJumped();
  startWatch(leg->watch);
  if (!watcher) {
    finishRide(*this);
    return false;
  }
  watcher->rideSeat = true;
  watcher->view = req.view == "chase" || req.view == "cockpit" ? req.view : "passenger";
  input->resetLook(watcher->view == "chase", false);
  r.at = rideAt(r.leg, gameNow());
  drawStrip(*this);
  return true;
}

bool Game::clockToLine(const LineRideRequest& req) {
  if (state == "map" && mapFrom == "menu") {
    // from the main menu: a free drive begins, the clock is set once the vehicle is placed (as rideLine)
    closeMap();
    const Settings::LastStart ls = settings.lastStart;
    begin("free", ls.spawn, true, ls.address ? &*ls.address : nullptr);
    const LineRideRequest r = req;
    afterPlace = [this, r] { clockToLine(r); };
    return true;
  }
  TransitSource* src = transitData();
  const Timetable* tt = src ? src->timetable() : nullptr;
  if (!src || !tt || lesson || replay || (state != "map" && state != "drive" && state != "pause")) {
    if (hud) hud->message(tr("cam.ride.none", settings.lang));
    return false;
  }
  const std::optional<RideLeg> leg = planRide(*tt, req, gameNow());
  if (!leg) {
    if (hud) hud->message(tr("cam.ride.none", settings.lang));
    return false;
  }
  if (gameClock.rate() != 1) gameClock.setRate(1);
  // (half a minute before it leaves: the vehicle is on its way to the stop, or standing at it)
  const double moment = leg->momentAt(req.from);
  gameClock.set(moment - 30000);
  clockJumped();
  if (state == "map") {
    // (close straight to live drive even when opened from pause so the jumped clock, sun and toast are active)
    mapFrom = "drive";
    closeMap();
  } else if (state == "pause") {
    resume();
  }
  // (service time in Europe/Berlin: matches timetable departures regardless of host timezone)
  const ServiceTime st = serviceTime(moment);
  const int sec = ((static_cast<int>(std::floor(st.s)) % 86400) + 86400) % 86400;
  char hhmm[16];
  std::snprintf(hhmm, sizeof hhmm, "%02d:%02d", sec / 3600, (sec % 3600) / 60);
  const std::string stop = req.pattern && req.from >= 0 && static_cast<size_t>(req.from) < req.pattern->stops.size()
                               ? req.pattern->stops[static_cast<size_t>(req.from)]
                               : std::string();
  if (hud) hud->message(tr("cam.ride.clockSet", settings.lang, {{"time", std::string(hhmm)}, {"ref", req.ref}, {"stop", stop}}));
  return true;
}

void Game::endLineRide() {
  if (!c26 || !c26->ride) return;
  // (endWatch ends the ride with the watching: game_watch.cpp)
  if (watcher) endWatch();
  finishRide(*this);
}

void rideStep(Game& game, double dt) {
  if (!game.c26 || !game.c26->ride) return;
  // (the watching ended – "back", the vehicle taken over: the ride with it)
  if (!game.watcher) {
    finishRide(game);
    return;
  }
  LineRide& r = *game.c26->ride;
  r.at = rideAt(r.leg, gameNow());
  if (r.at.over && !r.over) {
    r.over = true;
    r.listOpen = false;
    if (gameClock.rate() != 1) gameClock.setRate(1);
    r.speed = 1;
  }
  drawStrip(game);
}

}  // namespace fs
