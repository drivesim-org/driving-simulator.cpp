// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c: the editor's panels of this lane in the game – "Views" (request 4: saved camera positions and
 * their pictures; ui/editor/views.h) and "Scenes and movies" (request 14; ui/editor/scene.h) – and what they ask
 * of the game: a picture of what the camera shows as a PNG file (the drawing buffer read back after the picture
 * is drawn – in the browser too –, platform/pngwrite.h), the world put to an hour, a scene played from the editor.
 */
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>

#include "editor/editor.h"
#include "editor/tools/busline.h"
#include "editor/tools/rail.h"
#include "editor/tools/scene.h"
#include "editor/tools/signal.h"
#include "editor/tools/views.h"
#include "game/c26.h"
#include "game/clock.h"
#include "game/game.h"
#include "game/lineride.h"
#include "game/railedit.h"
#include "game/routeextra.h"
#include "game/routepresets.h"
#include "i18n/index.h"
#include "patch/busedit.h"
#include "patch/transit.h"
#include "platform/movie.h"
#include "platform/plat.h"
#include "platform/pngwrite.h"
#include "render/tiles.h"
#include "ui/editor/icons.h"
#include "ui/editor/scene.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "ui/editor/views.h"
#include "ui/transitmap.h"

namespace fs {

namespace {

/** the world's hour of the day now (0 … 24) */
double hourOfWorld() {
  const DateFields f = plat::localFields(gameNow());
  return f.hours + f.minutes / 60.0 + f.seconds / 3600.0;
}

}  // namespace

namespace {

/** The ride of a line just drawn or changed in the editor (its sheet's "Ride this line"): its longest course with trips, from the first stop (none: the line has no trips). */
std::optional<LineRideRequest> editedLineRide(Game& game, const TransitKind& kind, const std::string& ref) {
  TransitSource* src = game.transitData();
  const Timetable* tt = src ? src->timetable() : nullptr;
  if (!src || !tt || ref.empty()) return std::nullopt;
  // (the line as the list of lines has it – both directions; its longest course with trips, from its first stop)
  for (const LineListEntry& e : lineList(*src, [](const TransitKind& k, int, const std::string& r, const std::string& own) { return lineColour(k, r, own.empty() ? std::vector<std::string>{} : std::vector<std::string>{own}); })) {
    if (e.kind != kind || e.ref != ref) continue;
    const std::vector<const TimetablePattern*> ps = ridePatterns(*tt, e.kind, e.variants);
    if (ps.empty()) continue;
    const int line = rideLineOf(*tt, e.kind, e.variants, ps[0]);
    if (line < 0) continue;
    LineRideRequest r;
    r.kind = e.kind;
    r.line = line;
    r.ref = e.ref;
    r.colour = e.colour;
    r.pattern = ps[0];
    r.from = 0;
    r.view = "passenger";
    return r;
  }
  return std::nullopt;
}

}  // namespace

void Game::editorLaneC(ed::ShellHost& shell) {
  C26& lc = laneC();
  const auto words = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
  const auto redraw = [this] {
    if (editorShell) editorShell->refresh();
  };
  const auto say = [this](const std::string& w) {
    if (editorShell) editorShell->say(w);
  };
  const auto setHour = [this](double hour) {
    const double now = gameNow();
    const DateFields f = plat::localFields(now);
    settings.daylight = "clock";
    gameClock.set(now + ((hour - f.hours) * 3600.0 - f.minutes * 60.0 - f.seconds) * 1000);
    clockJumped();
  };
  {
    ed::ViewsHost vh;
    vh.editor = editor.get();
    vh.t = words;
    vh.redraw = redraw;
    vh.camera = [this]() -> ed::EditCamera* { return editorShell ? &editorShell->view : nullptr; };
    vh.shoot = [this](const ed::SavedView* view, std::function<void(Bytes png)> done) {
      C26::Shot& s = laneC().shot;
      // (one at a time: a picture asked for while one is being made is not made)
      if (s.on) {
        if (done) done({});
        return;
      }
      s.on = true;
      s.view = view ? std::optional<ed::SavedView>(*view) : std::nullopt;
      s.done = std::move(done);
      s.waited = 0;
    };
    vh.hourNow = [] { return hourOfWorld(); };
    vh.setHour = setHour;
    vh.overlay = [this] { return ui; };
    vh.driveRoad = [this] {
      ed::EditCamera* cam = editorShell ? &editorShell->view : nullptr;
      if (!cam || !app.world) return false;
      C26& c = laneC();
      c.roadCourse = ed::laneCourse(*app.world, cam->x, cam->z, cam->yaw);
      c.roadAt = c.roadCourse.empty() ? -1 : 0;
      if (c.roadAt < 0) return false;
      cam->setMode("walk");
      return true;
    };
    vh.stopRoad = [this] {
      laneC().roadAt = -1;
      laneC().roadCourse.clear();
    };
    vh.drivingRoad = [this] { return c26 && c26->roadAt >= 0; };
    vh.say = say;
    lc.views = std::make_shared<ed::ViewsUi>(std::move(vh));
  }
  {
    ed::SceneUiHost sh;
    sh.editor = editor.get();
    sh.t = words;
    sh.redraw = redraw;
    sh.say = say;
    sh.camera = [this]() -> ed::EditCamera* { return editorShell ? &editorShell->view : nullptr; };
    sh.hourNow = [] { return hourOfWorld(); };
    sh.routes = [this] {
      std::vector<std::pair<std::string, std::string>> out;
      for (const RoutePreset& r : routePresets()) {
        const std::string* own = routeNameOf(r.id);
        out.emplace_back(r.id, own ? *own : tr("routes." + r.id + ".name", settings.lang));
      }
      return out;
    };
    sh.lines = [this] {
      std::vector<ed::SceneLine> out;
      TransitSource* src = transitData();
      const Timetable* tt = src ? src->timetable() : nullptr;
      if (!src || !tt) return out;
      for (const LineListEntry& e : lineList(*src, [](const TransitKind&, int, const std::string&, const std::string& own) { return own; })) {
        // (only what can be ridden: a line with a timetable)
        for (const TimetablePattern* p : ridePatterns(*tt, e.kind, e.variants)) {
          ed::SceneLine l;
          l.ref = e.kind + ":" + e.ref;
          l.to = !p->to.empty() ? p->to : p->stops.back();
          l.label = tr(e.kind == "tram" ? "transitTram" : "transitBus", settings.lang) + " " + e.ref + " → " + l.to;
          if (std::find_if(out.begin(), out.end(), [&l](const ed::SceneLine& o) { return o.ref == l.ref && o.to == l.to; }) == out.end()) out.push_back(std::move(l));
          if (out.size() >= 80) return out;
        }
      }
      return out;
    };
    // (a computer has no movie encoder in the program: the pictures go into a folder, numbered, and ffmpeg makes the video)
    sh.encoder = [] {
      const std::string enc = plat::movie::encoder();
#ifndef __EMSCRIPTEN__
      if (enc.empty()) return std::string("png");
#endif
      return enc;
    };
    sh.signalNear = [this](double x, double z) { return app.world && ed::signalNear(*app.world, x, z, 60) >= 0; };
    sh.play = [this](const std::string& doc, bool movie, int width, int height, double fps) {
      // out of the editor (the world must run), then the scene – and back into the editor when it is over
      leaveEditor("");
      C26& c = laneC();
      std::string why;
      bool ok = false;
      if (movie) {
        MovieJob job;
        job.scene = doc;
        job.width = width;
        job.height = height;
        job.fps = fps;
#ifndef __EMSCRIPTEN__
        if (plat::movie::encoder().empty()) {
          // into a folder of its own beside what the game saves: $FS_SAVE_DIR, else the user's Videos, else here
          std::string base;
          if (const char* dir = std::getenv("FS_SAVE_DIR"); dir && *dir) base = dir;
          else if (const char* home = std::getenv("HOME"); home && *home) base = std::string(home) + "/Videos";
          else base = ".";
          char stamp[32];
          const DateFields f = plat::localFields(plat::dateMs());
          std::snprintf(stamp, sizeof stamp, "%04d%02d%02d-%02d%02d%02d", static_cast<int>(f.year), static_cast<int>(f.month) + 1, static_cast<int>(f.day),
                        static_cast<int>(f.hours), static_cast<int>(f.minutes), static_cast<int>(f.seconds));
          job.out = base + "/drivesim-movie-" + stamp;
          const std::string out = job.out;
          const double rate = fps;
          job.finished = [this, out, rate](bool done, const std::string& what) {
            if (done) hud->message(out, ffmpegLine(out, rate));
            else hud->message(tr("movie.failed", settings.lang), what);
          };
        }
#endif
        ok = renderMovie(job, &why);
      } else ok = playScene(doc, &why);
      c.sceneFromEditor = ok;
      if (!ok) hud->message(why);
    };
    lc.scenes = std::make_shared<ed::SceneUi>(std::move(sh));
  }
  // a line's sheet in "Rails, stops and lines" (a tram's, a bus's): "Ride this line" – the edited line checked end to end
  {
    const auto rideButton = [this](const dom::El& into, const TransitKind& kind, const std::string& ref) {
      std::optional<LineRideRequest> req = editedLineRide(*this, kind, ref);
      const dom::El box = dom::el("div", "ed-c26-ride");
      const dom::El b = ed::iconButton("ed-wide ed-c26-ride-go", "play", tr("cam.ride.go", settings.lang), "", [this, kind, ref] {
        const std::optional<LineRideRequest> r = editedLineRide(*this, kind, ref);
        if (!r || !editorShell) return;
        const std::array<double, 2> at = editorShell->focus();
        leaveEditor("");
        C26& c = laneC();
        if (rideLine(*r)) {
          c.rideFromEditor = true;
          c.rideEditorAt = at;
          return;
        }
        // (it could not begin: back where it was asked)
        const double gy = app.tiles->heightAt(at[0], at[1]);
        if (state == "drive" && canEdit()) enterEditor(at[0], std::isnan(gy) ? mpos[1] : gy, at[1]);
        if (editorShell) editorShell->say(tr("cam.ride.none", settings.lang));
      });
      b.disabled(!req);
      box.append(b);
      box.append(dom::el("small", "ed-muted", req ? tr("cam.ride.hint", settings.lang) : ed::text("ed.c26.ride.needTimes", settings.lang, {})));
      into.append(box);
    };
    auto& insp = shell.inspectors;
    if (const auto tram = insp.find("line"); tram != insp.end()) {
      const auto before = tram->second;
      tram->second = [this, before, rideButton](const dom::El& into, const ed::Thing& thing) {
        before(into, thing);
        ed::RailEditor* re = railEditor(*this);
        if (!re) return;
        const patch::TransitResult& r = re->now();
        const int line = patch::findLine(r, thing.ref);
        if (line >= 0 && r.lines && line < static_cast<int>(r.lines->lines.size())) rideButton(into, "tram", r.lines->lines[static_cast<size_t>(line)].ref);
      };
    }
    if (const auto bus = insp.find("busline"); bus != insp.end()) {
      const auto before = bus->second;
      bus->second = [this, before, rideButton](const dom::El& into, const ed::Thing& thing) {
        before(into, thing);
        ed::BusLineEditor* be = busEditor(*this);
        if (!be) return;
        const patch::BusResult& r = be->now();
        const int line = patch::findBusLine(r, thing.ref);
        if (line >= 0 && r.lines && line < static_cast<int>(r.lines->lines.size())) rideButton(into, "bus", r.lines->lines[static_cast<size_t>(line)].ref);
      };
    }
  }
  shell.more.push_back(ed::ShellMore{"camera", "ed.c26.views.title", [this] { editorShell->openPanel("views"); }});
  shell.more.push_back(ed::ShellMore{"movie", "ed.c26.scene.title", [this] { editorShell->openPanel("scenes"); }});
  shell.panels["views"] = [this](const dom::El& into) { laneC().views->panel(into); };
  shell.panels["scenes"] = [this](const dom::El& into) { laneC().scenes->panel(into); };
  // the bar: a camera beside the findings – the views are a tap away (the request: "save camera position")
  const std::function<dom::El()> before = shell.barExtra;
  shell.barExtra = [this, before] {
    const dom::El both = dom::el("span", "ed-c26-bar");
    if (before) both.append(before());
    const bool open = editorShell && editorShell->openedPanel() == "views";
    both.append(laneC().views->barButton(
        [this] {
          if (editorShell) editorShell->openPanel(editorShell->openedPanel() == "views" ? "" : "views");
        },
        open));
    return both;
  };
}

void Game::afterPicture(double dt) {
  if (!c26) return;
  C26& lc = *c26;
  // ---- a view's picture: once the camera stands there and the world round it is loaded
  if (lc.shot.on && state == "edit" && editorShell) {
    C26::Shot& s = lc.shot;
    if (s.waited == 0 && s.view) ed::cameraToView(editorShell->view, *s.view);
    s.waited++;
    const int least = s.view ? 6 : 2;
    if ((s.waited >= least && app.tiles->settled()) || s.waited > 60 * 30) {
      const int w = app.renderer.bufferWidth(), h = app.renderer.bufferHeight();
      Bytes png;
      if (w > 0 && h > 0) {
        std::vector<uint8_t> px(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        app.renderer.readPixels(0, 0, w, h, px.data());
        png = encodePng(px.data(), w, h, true);
      }
      s.on = false;
      const std::function<void(Bytes)> done = std::move(s.done);
      s.done = nullptr;
      if (done) done(std::move(png));
    }
  } else if (lc.shot.on && state != "edit") {
    // (the editor was left meanwhile: no picture)
    lc.shot.on = false;
    const std::function<void(Bytes)> done = std::move(lc.shot.done);
    lc.shot.done = nullptr;
    if (done) done({});
  }
  // ---- a movie's picture (game_movie.cpp)
  movieAfterPicture(*this, dt);
}

}  // namespace fs
