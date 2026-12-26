// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 14: "show scripted scenes"): a scene script played in the game (game/scenerun.h says
 * what the picture is at a time; this file puts the camera there and does what is due).
 *
 *  - The camera at a view, on a path or on the player's vehicle is the game's "dev" camera put there every picture:
 *    the world loads round it (Game::focus), the vehicle stays in the picture.  "cockpit" is the driver's seat as
 *    the game has it; a ride is the watcher's camera (game_lineride.cpp); a replay the replay's.
 *  - Words over the picture are a plate in front of the camera, drawn into the picture itself – a movie has them.
 *  - "drive": the autopilot (the demonstration drive of game_trips.cpp) – a round tour, to a place, a set route.
 *
 * The traffic and the people live round the player's vehicle: a flight far from it shows the streets without
 * them.  While a movie renders the clock that steps the scene is the movie's (game_movie.cpp): every picture is
 * one step of 1 / fps.
 */
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "editor/tools/scene.h"
#include "editor/tools/signal.h"
#include "engine/geometries.h"
#include "game/c26.h"
#include "game/clock.h"
#include "game/game.h"
#include "game/game_openables.h"
#include "game/lineride.h"
#include "game/scenerun.h"
#include "i18n/index.h"
#include "input/input.h"
#include "platform/canvas.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/signals.h"
#include "physics/vehicle/vehicle.h"
#include "ui/editor/scene.h"
#include "ui/editor/shell.h"
#include "ui/editor/views.h"
#include "ui/hud.h"
#include "ui/transitmap.h"

namespace fs {

namespace {

using dom::el;

/** the plate's picture: the words in white with a dark edge, a second line smaller under them */
void drawTitle(const Canvas& c, const std::string& title, const std::string& sub) {
  const Ctx2D x = c.getContext2D();
  x.clearRect(0, 0, 1536, 384);
  x.textAlign("center");
  x.textBaseline("middle");
  x.lineJoin("round");
  const auto line = [&x](const std::string& words, const char* font, double y, double edge) {
    if (words.empty()) return;
    x.font(font);
    x.lineWidth(edge);
    x.strokeStyle("rgba(0,0,0,0.75)");
    x.strokeText(words, 768, y);
    x.fillStyle("#ffffff");
    x.fillText(words, 768, y, 1480);
  };
  line(title, "700 112px \"Segoe UI\", \"Helvetica Neue\", Arial, sans-serif", sub.empty() ? 192 : 140, 14);
  line(sub, "500 60px \"Segoe UI\", \"Helvetica Neue\", Arial, sans-serif", 280, 9);
}

/** the line a "ride" step names ("tram:4", towards `to`): what to ride (none: the map has no such line with a timetable) */
std::optional<LineRideRequest> rideOf(Game& game, const ed::SceneStep& st) {
  TransitSource* src = game.transitData();
  const Timetable* tt = src ? src->timetable() : nullptr;
  if (!src || !tt) return std::nullopt;
  const size_t colon = st.ref.find(':');
  const std::string kind = colon == std::string::npos ? std::string("tram") : st.ref.substr(0, colon);
  const std::string ref = colon == std::string::npos ? st.ref : st.ref.substr(colon + 1);
  for (const LineListEntry& e : lineList(*src, [](const TransitKind&, int, const std::string&, const std::string& own) { return own; })) {
    if (e.kind != kind || e.ref != ref) continue;
    const std::vector<const TimetablePattern*> courses = ridePatterns(*tt, e.kind, e.variants);
    if (courses.empty()) continue;
    const TimetablePattern* course = nullptr;
    for (const TimetablePattern* p : courses)
      if (!course && !st.text.empty() && (p->to == st.text || p->stops.back() == st.text)) course = p;
    if (!course && !st.text.empty()) continue;
    if (!course) course = courses.front();
    LineRideRequest r;
    r.kind = e.kind;
    r.line = rideLineOf(*tt, e.kind, e.variants, course);
    r.ref = e.ref;
    r.colour = e.colour;
    r.pattern = course;
    r.from = 0;
    r.view = st.mode == "chase" ? "chase" : "passenger";
    if (r.line >= 0) return r;
  }
  return std::nullopt;
}

void act(Game& game, const ed::SceneStep& st) {
  Game::C26& lc = game.laneC();
  if (st.k == "drive") {
    if (st.mode == "route") {
      lc.presetByItself = true;
      game.startPreset(st.ref);
      lc.presetByItself = false;
    } else if (st.mode == "to") {
      if (const std::optional<SpawnJson> spot = game.roadSpot(st.x, st.z, "", 300)) game.startTrip({*spot}, false, nullptr);
    } else {
      [](Game* self, double km) -> Task<void> {
        const std::optional<TourPreview> tour = co_await self->planTour(km * 1000, std::nullopt);
        if (tour && self->c26 && self->c26->scene) self->startTrip({}, false, &*tour);
      }(&game, static_cast<double>(st.n)).detach();
    }
  } else if (st.k == "ride") {
    if (const std::optional<LineRideRequest> r = rideOf(game, st)) game.rideLine(*r);
  } else if (st.k == "door") {
    // (lane g's call: the thing that opens nearest the place, 12 m at most)
    openablesToggleAt(game, st.x, st.z, st.mode == "open" ? std::optional<bool>(true) : st.mode == "shut" ? std::optional<bool>(false) : std::nullopt);
  } else if (st.k == "signal") {
    // the light nearest the place (60 m at most) goes on to the end of the phase that runs (as a tap on its timer)
    const int controller = game.app.world ? ed::signalNear(*game.app.world, st.x, st.z, 60) : -1;
    // (an amber, a clearance or a phase that has only just begun cannot be cut short: it is tried again until it can)
    if (controller >= 0 && game.signals && !game.signals->skip(controller)) lc.signalAsks.emplace_back(controller, 0);
  } else if (st.k == "replay") {
    if (game.state == "drive") game.pause();
    if (game.state == "pause") game.startReplay();
    if (game.replay) {
      game.replay->seek(game.replay->start());
      game.replay->playing = true;
    }
  }
}

/** a camera step is over: what it began ends */
void leave(Game& game, const ed::SceneStep* st) {
  if (!st) return;
  if (st->k == "replay" && game.state == "replay") {
    game.endReplay();
    if (game.state == "pause") game.resume();
    game.hud->setHudVisible(false);
  }
  if (st->k == "ride") game.endLineRide();
}

}  // namespace

bool Game::playScene(const std::string& json, std::string* why) {
  const auto no = [why](const std::string& w) {
    if (why) *why = w;
    return false;
  };
  Json doc;
  if (!Json::parse(json, doc)) return no("the scene is not JSON");
  ed::Scene scene;
  std::vector<ed::SavedView> views;
  std::vector<ed::CamPath> paths;
  std::string bad;
  if (!ed::readSceneDocument(doc, scene, views, paths, &bad)) return no(bad);
  if (state == "pause") resume();
  if (state != "drive" || lesson || !vehicle) return no("a scene plays in a free drive");
  stopScene();
  C26& lc = laneC();
  lc.sceneView = cameraMode;
  lc.sceneClockReal = gameClock.real();
  lc.sceneAt = -1;
  lc.sceneStep = nullptr;
  // the start: the vehicle put there, the hour, the weather
  if (scene.placed && !walker && !aircraft && !tram) {
    const std::optional<Spot> spot = freeSpot(scene.x, scene.z, scene.yaw, 0);
    if (spot && std::isfinite(spot->y)) {
      putOnRoad(*spot);
      camSnap = true;
    }
  }
  if (scene.hour >= 0) {
    const double now = gameNow();
    const DateFields f = plat::localFields(now);
    settings.daylight = "clock";
    gameClock.set(now + ((scene.hour - f.hours) * 3600.0 - f.minutes * 60.0 - f.seconds) * 1000);
    clockJumped();
  }
  if (!scene.weather.empty() && scene.weather != settings.weather) {
    settings.weather = scene.weather;
    applySettings();
  }
  lc.scene = std::make_unique<SceneRun>(std::move(scene), std::move(views), std::move(paths));
  hud->setHudVisible(false);
  sceneBarDraw(*this);
  return true;
}

void Game::stopScene() {
  if (!c26 || !c26->scene) return;
  C26& lc = *c26;
  leave(*this, lc.sceneStep);
  lc.sceneStep = nullptr;
  lc.scene = nullptr;
  lc.sceneAt = -1;
  lc.signalAsks.clear();
  if (lc.titlePlate) lc.titlePlate->visible = false;
  lc.titleShown.clear();
  if (lc.sceneBar) lc.sceneBar.remove();
  lc.sceneBar = dom::El();
  if (cameraMode == "dev" || cameraMode == "cockpit") cameraMode = lc.sceneView.empty() || lc.sceneView == "dev" ? "chase" : lc.sceneView;
  input->resetLook(cameraMode == "chase", cameraMode == "free");
  camSnap = true;
  if (demo && demo->active) endDemo("");
  if (state == "drive") hud->setHudVisible(true);
  const bool back = lc.sceneFromEditor;
  lc.sceneFromEditor = false;
  const std::function<void()> ended = lc.sceneEnded;
  if (ended) ended();
  // (begun from the editor's panel: back into the editor, where the camera was)
  if (back && state == "drive" && canEdit()) {
    const std::array<double, 2> at = editorShell ? editorShell->focus() : std::array<double, 2>{mpos[0], mpos[2]};
    const double gy = app.tiles->heightAt(at[0], at[1]);
    enterEditor(at[0], std::isnan(gy) ? mpos[1] : gy, at[1]);
    if (editorShell) editorShell->openPanel("scenes");
  }
}

void Game::laneCStep(double dt) {
  if (!c26) return;
  C26& lc = *c26;
  // a path's preview in the editor
  if (state == "edit" && lc.scenes) lc.scenes->frame(dt);
  // the drive-check camera along a road, at its limit: the eye at a driver's height in the right-hand lane
  if (lc.roadAt >= 0) {
    double x = 0, y = 0, z = 0, yaw = 0, speed = 0;
    if (state == "edit" && editorShell && ed::laneCourseAt(lc.roadCourse, lc.roadAt, x, y, z, yaw, speed)) {
      editorShell->view.setEye(x, y + 1.2, z, yaw, 0.04);
      lc.roadAt += speed * std::clamp(dt, 0.0, 0.25);
    } else {
      lc.roadAt = -1;
      lc.roadCourse.clear();
      if (editorShell) editorShell->refresh();
    }
  }
  // (the editor was left while a view's last picture lay over the live one: it goes)
  if (state != "edit" && lc.views && !lc.views->comparing.empty()) lc.views->compare("");
  if (lc.ride) rideStep(*this, dt);
  if (!lc.scene) return;
  SceneRun& run = *lc.scene;
  // (the scene's clock runs with the world: not while the game is paused or the map is open)
  const bool running = state == "drive" || state == "replay";
  const double from = lc.sceneAt;
  // (a movie's picture n is exactly n / fps of the scene – not a sum of steps, whose rounding would put a cut one
  //  picture earlier in one render than in the next)
  if (lc.movie.on && lc.movie.how != "recorder") run.t = lc.movie.frame / lc.movie.job.fps;
  else if (running && from >= 0) run.t += std::clamp(dt, 0.0, 0.25);
  const SceneShot shot = run.at(run.t);
  if (shot.step != lc.sceneStep) {
    leave(*this, lc.sceneStep);
    lc.sceneStep = shot.step;
  }
  if (running) {
    // (the lights asked to go on that could not yet: again, for 20 s of pictures at most)
    std::erase_if(lc.signalAsks, [this](std::pair<int, int>& a) { return !signals || signals->skip(a.first) || ++a.second > 1200; });
    for (const ed::SceneStep* st : run.due(from, run.t)) act(*this, *st);
    lc.sceneAt = run.t;
  }
  sceneBarDraw(*this);
  // (a movie ends by its count of pictures – game_movie.cpp; a scene only played ends with its clock)
  if (run.ended() && !lc.movie.on) stopScene();
}

bool Game::laneCamera(Camera& cam, double dt) {
  if (!c26 || !c26->scene) return false;
  const SceneShot shot = c26->scene->at(c26->scene->t);
  ed::CamPose pose;
  if (shot.cam == "pose") {
    pose = shot.pose;
    if (shot.look == "car") ed::lookAtPoint(pose, mpos[0], mpos[1] + 1.1, mpos[2]);
    if (shot.look == "ride" && watcher) ed::lookAtPoint(pose, watcher->at.x, watcher->at.y + 1.8, watcher->at.z);
  } else if (shot.cam == "car" && vehicle && shot.mode != "cockpit") {
    const double yaw = vehicle->yaw;
    // (forward is (−sin yaw, −cos yaw); to the left (−cos yaw, sin yaw))
    const double fx = -std::sin(yaw), fz = -std::cos(yaw), lx = -std::cos(yaw), lz = std::sin(yaw);
    const double reach = def->long_ ? 2.2 : 1;
    if (shot.mode == "side") {
      pose.x = mpos[0] + lx * 7.5 * reach + fx * 1.5;
      pose.z = mpos[2] + lz * 7.5 * reach + fz * 1.5;
      pose.y = mpos[1] + 1.6;
    } else if (shot.mode == "front") {
      pose.x = mpos[0] + fx * 9 * reach + lx * 2;
      pose.z = mpos[2] + fz * 9 * reach + lz * 2;
      pose.y = mpos[1] + 1.4;
    } else {
      pose.x = mpos[0] - fx * 8.5 * reach;
      pose.z = mpos[2] - fz * 8.5 * reach;
      pose.y = mpos[1] + 3.2 * reach;
    }
    const double gy = app.tiles->heightAt(pose.x, pose.z);
    if (!std::isnan(gy)) pose.y = std::max(pose.y, gy + 0.6);
    pose.fov = 55;
    ed::lookAtPoint(pose, mpos[0], mpos[1] + (def->long_ ? 1.8 : 1.1), mpos[2]);
  } else {
    if (shot.cam == "car" && cameraMode != "cockpit") {
      cameraMode = "cockpit";
      input->resetLook(false, false);
    }
    return false;
  }
  // the developer's camera stands there: the world loads round it, the game's own camera chain draws from it
  cameraMode = "dev";
  free.pos.set(pose.x, pose.y, pose.z);
  free.yaw = pose.yaw;
  free.pitch = pose.pitch;
  free.useQuaternion = false;
  free.hasFocus = false;
  devFov = pose.fov;
  return false;
}

void scenePlate(Game& game) {
  if (!game.c26) return;
  Game::C26& lc = *game.c26;
  const SceneShot shot = lc.scene ? lc.scene->at(lc.scene->t) : SceneShot();
  if (shot.title.empty() || shot.titleAlpha <= 0) {
    if (lc.titlePlate) lc.titlePlate->visible = false;
    return;
  }
  const std::string key = shot.title + "\n" + shot.sub;
  if (!lc.titlePlate) {
    MaterialPtr m = basic();
    m->transparent = true;
    m->depthTest = false;
    m->depthWrite = false;
    m->fog = false;
    m->toneMapped = false;
    lc.titlePlate = make<Mesh>(planeGeometry(1, 0.25), m);
    lc.titlePlate->name = "scene title";
    lc.titlePlate->renderOrder = 1000;
    lc.titlePlate->frustumCulled = false;
    game.app.scene->add(lc.titlePlate);
  }
  Mesh& plate = *lc.titlePlate;
  if (key != lc.titleShown) {
    lc.titleShown = key;
    if (!lc.titleCanvas) {
      lc.titleCanvas = std::make_unique<Canvas>(1536, 384);
      lc.titleTexture = canvasTexture(*lc.titleCanvas);
      lc.titleTexture->srgb = true;
      plate.material->map = lc.titleTexture;
      plate.material->needsUpdate();
    }
    drawTitle(*lc.titleCanvas, shot.title, shot.sub);
    lc.titleTexture->needsUpdate();
  }
  plate.material->opacity = shot.titleAlpha;
  // in front of the camera, in the lower third, three quarters of the picture wide
  Camera& cam = *game.app.camera;
  const double d = std::max(1.0, cam.near * 4);
  const double high = 2 * d * std::tan(cam.fov * 3.14159265358979 / 360);
  const double wide = high * cam.aspect * 0.76;
  plate.scale.set(wide, wide, 1);
  plate.quaternion.copy(cam.quaternion);
  plate.position.copy(Vector3(0, -high * 0.27, -d).applyQuaternion(cam.quaternion)).add(cam.position);
  plate.visible = true;
  plate.updateMatrixWorld(true);
}

void sceneBarDraw(Game& game) {
  if (!game.c26 || !game.c26->scene) return;
  Game::C26& lc = *game.c26;
  const SceneRun& run = *lc.scene;
  const std::string lang = game.settings.lang;
  if (!lc.sceneBar) {
    lc.sceneBar = el("div", "c26-scenebar");
    lc.sceneBar.setAttribute("role", "status");
    const dom::El words = el("span", "c26-scenebar-words");
    const dom::El stop = el("button", "btn ghost c26-scenebar-stop", tr("movie.stop", lang));
    stop.type("button");
    Game* g = &game;
    stop.onclick([g](dom::Event& e) {
      e.stopPropagation();
      if (g->c26 && g->c26->movie.on) g->cancelMovie();
      else g->stopScene();
    });
    lc.sceneBar.append(words, stop);
    game.ui.append(lc.sceneBar);
  }
  std::string text;
  if (lc.movie.on) {
    const std::string eta = movieEta(lc.movie.frame, lc.movie.total, plat::dateMs() - lc.movie.began);
    text = eta.empty() ? tr("movie.progress", lang, {{"n", static_cast<double>(lc.movie.frame)}, {"m", static_cast<double>(lc.movie.total)}})
                       : tr("movie.eta", lang, {{"n", static_cast<double>(lc.movie.frame)}, {"m", static_cast<double>(lc.movie.total)}, {"eta", eta}});
  }
  else text = tr("movie.playing", lang, {{"name", run.scene.name}, {"s", std::floor(run.t)}, {"of", std::ceil(run.duration)}});
  const dom::El words = lc.sceneBar.firstElementChild();
  if (words && words.textContent() != text) words.textContent(text);
}

}  // namespace fs
