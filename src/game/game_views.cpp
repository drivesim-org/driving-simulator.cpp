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

#include "editor/editor.h"
#include "editor/tools/scene.h"
#include "editor/tools/views.h"
#include "game/c26.h"
#include "game/clock.h"
#include "game/game.h"
#include "game/routeextra.h"
#include "game/routepresets.h"
#include "i18n/index.h"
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
    sh.encoder = [] { return plat::movie::encoder(); };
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
        ok = renderMovie(job, &why);
      } else ok = playScene(doc, &why);
      c.sceneFromEditor = ok;
      if (!ok) hud->message(why);
    };
    lc.scenes = std::make_shared<ed::SceneUi>(std::move(sh));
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
