// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 14: "scripted rendering … show scripted scenes"; request 15: riding a line), without the
 * game:
 *
 *  - a scene script (src/editor/tools/scene.*): its camera steps follow each other, its actions keep their times;
 *    how long it is; what is wrong with it; written and read back; the self-contained document the movie tool
 *    takes, with the views and paths it uses;
 *  - the scene played (src/game/scenerun.*): which camera the picture has at a time – a view, a place on a path
 *    stretched over its step, the player's vehicle –, what becomes due between two pictures, the words over the
 *    picture fading in and out; how many pictures a movie has, their files' names, the ffmpeg line;
 *  - the panel "Scenes and movies" (src/ui/editor/scene.*) on the test town: a path through the saved views, its
 *    keys retimed, a scene made, steps added, moved, lengthened, the scene played (the host gets the document) and
 *    exported as a file;
 *  - riding a line by the clock (src/game/lineride.*): the courses of a line, the next trip from a stop and the
 *    moment the world is put to, where the ride is at a moment, its end, the way back, a day without trips.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/campath.h"
#include "editor/tools/scene.h"
#include "editor/tools/views.h"
#include "editor_townmap.h"
#include "engine/engine.h"
#include "game/lineride.h"
#include "game/movie.h"
#include "game/scenerun.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "sim/timetable.h"
#include "ui/editor/scene.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using dom::El;
using edtest::TownMap;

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

SceneStep step(const std::string& k, double d, const std::string& ref = "", const std::string& mode = "") {
  SceneStep s;
  s.k = k;
  s.d = d;
  s.ref = ref;
  s.mode = mode;
  return s;
}

SavedView viewAt(const std::string& id, double x) {
  SavedView v;
  v.id = id;
  v.name = "View " + id;
  v.pose = CamPose{x, 20, 0, 0.5, -0.3, 45};
  return v;
}

CamPath pathFrom(const std::string& id, double x0, double x1, double seconds) {
  CamPath p;
  p.id = id;
  p.name = "Path " + id;
  p.ease = "linear";
  CamKey a, b;
  a.t = 0;
  a.pose = CamPose{x0, 10, 0, 0, 0, 50};
  b.t = seconds;
  b.pose = CamPose{x1, 10, 0, 0, 0, 50};
  p.keys = {a, b};
  return p;
}

void script() {
  ed::Scene s;
  s.id = "s-1";
  s.name = "Opening";
  s.width = 1921;
  s.height = 5000;
  s.fps = 29.97;
  SceneStep title = step("title", 3);
  title.t = 1;
  title.text = "Baunatal";
  title.sub = "A morning";
  SceneStep drive = step("drive", 0, "", "nonsense");
  drive.t = 4.26;
  drive.n = 99;
  SceneStep junk = step("explode", 1);
  s.steps = {title, step("view", 2, "v-a"), drive, step("path", 6.04, "c-a"), junk, step("car", 0.1, "", "upside"), step("ride", 20, "tram:4", "chase")};
  tidyScene(s);
  // the camera steps first, one after the other; then the actions by their times; what is no step is gone
  CHECK(s.steps.size() == 6 && s.steps[0].k == "view" && s.steps[0].t == 0 && s.steps[1].k == "path" && s.steps[1].t == 2 && s.steps[1].d == 6 && s.steps[2].k == "car" && s.steps[2].t == 8 && s.steps[2].d == 0.5 &&
            s.steps[2].mode == "chase" && s.steps[3].k == "ride" && s.steps[3].t == 8.5 && s.steps[3].mode == "chase" && s.steps[4].k == "title" && s.steps[5].k == "drive" && s.steps[5].t == 4.3 && s.steps[5].mode == "tour" &&
            s.steps[5].n == 50,
        "tidied: %zu steps", s.steps.size());
  CHECK(s.width == 1920 && s.height == 4320 && s.fps == 30, "a movie's size and rate within their bounds: %d × %d at %.0f", s.width, s.height, s.fps);
  {
    // any whole rate from 10 to 120, any even size within the bounds
    ed::Scene own = s;
    own.width = 1001;
    own.height = 563;
    own.fps = 48;
    tidyScene(own);
    ed::Scene low = s, high = s;
    low.fps = 3;
    high.fps = 999;
    tidyScene(low);
    tidyScene(high);
    CHECK(own.width == 1000 && own.height == 562 && own.fps == 48 && low.fps == 10 && high.fps == 120,
          "a size and rate of one's own: %d × %d at %.0f; the rate kept to %.0f … %.0f", own.width, own.height, own.fps, low.fps, high.fps);
  }
  CHECK(sceneDuration(s) == 28.5, "its length: %.1f s", sceneDuration(s));
  // what is wrong with it
  const std::vector<SavedView> views = {viewAt("v-a", 0)};
  const std::vector<CamPath> paths = {pathFrom("c-a", 0, 60, 3)};
  CHECK(sceneProblems(s, views, paths).empty(), "nothing wrong (%zu)", sceneProblems(s, views, paths).size());
  CHECK(sceneProblems(s, {}, paths) == std::vector<std::string>{"ed.c26.scene.bad.noView"} && sceneProblems(s, views, {}) == std::vector<std::string>{"ed.c26.scene.bad.noPath"}, "a view, a path that is not there");
  ed::Scene empty;
  empty.id = "s-2";
  CHECK(sceneProblems(empty, views, paths) == std::vector<std::string>{"ed.c26.scene.bad.empty"}, "no steps");
  empty.steps = {title};
  CHECK(sceneProblems(empty, views, paths) == std::vector<std::string>{"ed.c26.scene.bad.noCamera"}, "no camera step");
  empty.steps = {step("ride", 5), step("drive", 0, "", "route")};
  tidyScene(empty);
  CHECK(sceneProblems(empty, views, paths).size() == 2, "a ride without a line, a drive without a route");
  // written and read
  s.placed = true;
  s.x = 4265.127;
  s.z = -5927;
  s.yaw = 1.5;
  s.hour = 7.5;
  s.weather = "rain";
  ed::Scene got;
  CHECK(sceneOf(sceneJson(s), got) && sceneJson(got).stringify() == sceneJson(s).stringify(), "written and read back the same");
  CHECK(got.placed && got.x == 4265.13 && got.hour == 7.5 && got.weather == "rain" && got.steps.size() == 6 && got.steps[4].text == "Baunatal" && got.steps[4].sub == "A morning" && got.steps[3].ref == "tram:4", "its head and steps");
  CHECK(!sceneOf(Json(), got) && !sceneOf(Json::makeObject(), got), "what is no scene");
  // the document: the scene with the views and paths it names – and nothing else
  std::vector<SavedView> manyViews = {viewAt("v-a", 0), viewAt("v-unused", 50)};
  const Json doc = sceneDocument(s, manyViews, paths);
  CHECK(doc.at("fsscene").number == 1 && doc.at("views").array.size() == 1 && doc.at("paths").array.size() == 1, "the document has what the scene uses: %zu views, %zu paths", doc.at("views").array.size(), doc.at("paths").array.size());
  ed::Scene s2;
  std::vector<SavedView> v2;
  std::vector<CamPath> p2;
  std::string why;
  Json parsed;
  CHECK(Json::parse(doc.stringify(), parsed) && readSceneDocument(parsed, s2, v2, p2, &why) && s2.name == "Opening" && v2.size() == 1 && p2.size() == 1 && p2[0].keys.size() == 2, "the document read back (%s)", why.c_str());
  Json newer = parsed;
  newer.set("fsscene", Json(2));
  CHECK(!readSceneDocument(newer, s2, v2, p2, &why) && why.find("newer") != std::string::npos, "a newer document is refused: %s", why.c_str());
  Json lacking = sceneDocument(s, {}, paths);
  CHECK(!readSceneDocument(lacking, s2, v2, p2, &why) && why.find("noView") != std::string::npos, "a document without a view it names: %s", why.c_str());
  CHECK(!readSceneDocument(Json::makeObject(), s2, v2, p2, &why), "what is no document");
  // a traffic light's next phase: an action at a time of its own, at a place
  {
    ed::Scene sig = s;
    SceneStep light = step("signal", 9);
    light.t = 3.04;
    light.x = 812.345;
    light.z = -77.5;
    sig.steps.push_back(light);
    tidyScene(sig);
    ed::Scene back;
    const auto light_ = std::find_if(sig.steps.begin(), sig.steps.end(), [](const SceneStep& st) { return st.k == "signal"; });
    CHECK(sig.steps.size() == 7 && light_ != sig.steps.end() && light_->t == 3 && !cameraStep(light_->k), "the light's step is an action (%zu steps)", sig.steps.size());
    // (sorted among the actions by time: before the drive at 4.3)
    bool before = false;
    for (size_t i = 0; i + 1 < sig.steps.size(); i++) before = before || (sig.steps[i].k == "signal" && sig.steps[i + 1].k == "drive");
    CHECK(sceneOf(sceneJson(sig), back) && back.steps.size() == 7 && before, "written and read with its place");
    bool placed = false;
    for (const SceneStep& st : back.steps) placed = placed || (st.k == "signal" && st.x == 812.35 && st.z == -77.5 && st.t == 3);
    CHECK(placed, "its place read back");
    CHECK(sceneDuration(sig) == sceneDuration(s), "an action does not make the scene longer");
  }
  // a garage door: opens, shuts or goes the other way (anything else is "toggle"), at a place
  {
    ed::Scene d = s;
    SceneStep open = step("door", 9, "", "open");
    open.t = 2;
    open.x = 10.004;
    open.z = 20;
    SceneStep odd = step("door", 9, "", "explode");
    odd.t = 5;
    d.steps.push_back(open);
    d.steps.push_back(odd);
    tidyScene(d);
    ed::Scene back;
    int opens = 0, toggles = 0;
    CHECK(sceneOf(sceneJson(d), back), "a scene with doors read back");
    for (const SceneStep& st : back.steps) {
      if (st.k == "door" && st.mode == "open" && st.x == 10 && st.z == 20 && st.t == 2) opens++;
      if (st.k == "door" && st.mode == "toggle" && st.t == 5) toggles++;
    }
    CHECK(opens == 1 && toggles == 1 && sceneDuration(d) == sceneDuration(s), "the doors' steps: %d opening, %d toggling", opens, toggles);
  }
}

void run() {
  ed::Scene s;
  s.id = "s-1";
  s.name = "Run";
  SceneStep title = step("title", 2);
  title.t = 3;
  title.text = "Hello";
  SceneStep drive = step("drive", 0, "", "tour");
  drive.t = 2;
  drive.n = 3;
  SceneStep early = step("drive", 0, "", "to");
  early.t = 0;
  s.steps = {step("view", 2, "v-a"), step("path", 6, "c-a"), step("car", 2, "", "side"), step("replay", 4), title, drive, early};
  tidyScene(s);
  const SceneRun r(s, {viewAt("v-a", 7)}, {pathFrom("c-a", 0, 60, 3)});
  CHECK(r.duration == 14, "the run's length: %.1f", r.duration);
  // the camera at a time
  SceneShot shot = r.at(0);
  CHECK(shot.cam == "pose" && shot.pose.x == 7 && shot.pose.fov == 45 && shot.step && shot.step->k == "view", "at 0 s: the view (%s)", shot.cam.c_str());
  shot = r.at(1.99);
  CHECK(shot.cam == "pose" && shot.pose.x == 7, "still the view before 2 s");
  // (the path's own 3 s stretched over the step's 6 s: half way after 3 s of it)
  shot = r.at(5);
  CHECK(shot.cam == "pose" && std::abs(shot.pose.x - 30) < 1e-6 && std::abs(shot.into - 3) < 1e-9, "at 5 s: half way along the path (x %.2f)", shot.pose.x);
  shot = r.at(8);
  CHECK(shot.cam == "car" && shot.mode == "side", "at 8 s: beside the vehicle (%s %s)", shot.cam.c_str(), shot.mode.c_str());
  shot = r.at(11);
  CHECK(shot.cam == "replay", "at 11 s: the replay");
  shot = r.at(99);
  CHECK(shot.cam == "replay" && shot.into == 4, "after the end: the last camera step, at its end");
  // a path that looks at the vehicle says so
  CamPath watching = pathFrom("c-a", 0, 60, 3);
  watching.look.k = "car";
  CHECK(SceneRun(s, {viewAt("v-a", 7)}, {watching}).at(5).look == "car", "a path that looks at the vehicle");
  // the words over the picture: there from 3 s to 5 s, fading in and out
  CHECK(r.at(2.9).title.empty() && r.at(3.25).title == "Hello" && std::abs(r.at(3.25).titleAlpha - 0.5) < 1e-9 && r.at(4).titleAlpha == 1 && std::abs(r.at(4.75).titleAlpha - 0.5) < 1e-9 && r.at(5.1).title.empty(), "the title fades in and out");
  // what becomes due between two pictures: the actions, and the camera steps that begin something – each once
  const auto kinds = [](const std::vector<const SceneStep*>& list) {
    std::string out;
    for (const SceneStep* st : list) out += st->k + (st->mode.empty() ? "" : ":" + st->mode) + " ";
    return out;
  };
  CHECK(kinds(r.due(-1, 0)) == "drive:to ", "at the first picture: %s", kinds(r.due(-1, 0)).c_str());
  CHECK(kinds(r.due(0, 1.9)).empty() && kinds(r.due(1.9, 2.1)) == "drive:tour " && kinds(r.due(2.1, 3)) == "title ", "between pictures: %s| %s", kinds(r.due(1.9, 2.1)).c_str(), kinds(r.due(2.1, 3)).c_str());
  CHECK(kinds(r.due(7.9, 8.1)) == "car:side " && kinds(r.due(9.99, 10)) == "replay ", "the camera steps that begin something: %s| %s", kinds(r.due(7.9, 8.1)).c_str(), kinds(r.due(9.99, 10)).c_str());
  int seen = 0;
  for (double t = 0, last = -1; t <= 14; last = t, t += 1.0 / 30) seen += static_cast<int>(r.due(last, t).size());
  CHECK(seen == 5, "stepped at 30 pictures a second, %d steps became due (5: two drives, the title, the vehicle, the replay)", seen);

  // a movie's pictures
  CHECK(movieFrames(10, 30) == 300 && movieFrames(2, 24) == 48 && movieFrames(0.01, 30) == 1 && movieFrames(0, 30) == 0, "how many pictures a movie has");
  CHECK(movieFrameName(0) == "frame-000001.png" && movieFrameName(299) == "frame-000300.png", "their names: %s", movieFrameName(0).c_str());
  CHECK(ffmpegLine("out", 30) == "ffmpeg -framerate 30 -i out/frame-%06d.png -c:v libx264 -pix_fmt yuv420p -crf 18 movie.mp4", "the ffmpeg line: %s", ffmpegLine("out", 30).c_str());
  CHECK(movieEta(4, 100, 9000).empty() && movieEta(100, 100, 9000).empty() && movieEta(10, 100, 500).empty() && movieEta(10, 100, 5000) == "0:45" && movieEta(100, 9100, 100000) == "2:30:00",
        "how long the rest of a movie takes: '%s', '%s'", movieEta(10, 100, 5000).c_str(), movieEta(100, 9100, 100000).c_str());
  CHECK(std::string(MOVIE_SIZES[std::size(MOVIE_SIZES) - 1].name) == "8K" && MOVIE_SIZES[std::size(MOVIE_SIZES) - 1].width == MOVIE_MAX_W, "8K is the largest size offered");
  CHECK(movieMemoryMb(1920, 1080) < 150 && movieMemoryMb(2560, 1440) >= 150 && movieMemoryMb(3840, 2160) > 350, "what a size takes of memory: %.0f, %.0f, %.0f MB", movieMemoryMb(1920, 1080), movieMemoryMb(2560, 1440), movieMemoryMb(3840, 2160));
}

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

void screen() {
  edtest::forgetDevice();
  plat::localStorage().removeItem("fs.ed.views");
  plat::native::savedFiles.clear();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  const El ui = dom::el("div"), canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 2, 0.1, 3000);
  std::unique_ptr<Shell> shell;
  std::unique_ptr<SceneUi> panel;
  std::string played;
  bool asMovie = false;
  int movieW = 0;
  std::vector<std::string> said;
  SceneUiHost sh;
  sh.editor = &ed;
  sh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  sh.redraw = [&] {
    if (shell) shell->refresh();
  };
  sh.say = [&](const std::string& w) { said.push_back(w); };
  sh.camera = [&]() -> EditCamera* { return shell ? &shell->view : nullptr; };
  sh.hourNow = [] { return 8.0; };
  sh.routes = [] { return std::vector<std::pair<std::string, std::string>>{{"ring", "Ring road"}}; };
  sh.lines = [] { return std::vector<SceneLine>{{"tram:4", "Druseltal", "Tram 4 → Druseltal"}}; };
  sh.encoder = [] { return std::string("webcodecs"); };
  sh.play = [&](const std::string& doc, bool movie, int w, int, double) {
    played = doc;
    asMovie = movie;
    movieW = w;
  };
  panel = std::make_unique<SceneUi>(sh);
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [](double, double) { return 100.0; };
  host.more.push_back(ShellMore{"movie", "ed.c26.scene.title", [&] { shell->openPanel("scenes"); }});
  host.panels["scenes"] = [&](const El& into) { panel->panel(into); };
  shell = std::make_unique<Shell>(host);
  shell->open(100, 100, 100);
  shell->frame(*camera);
  shell->openPanel("scenes");

  // no views yet: no path can be made of them
  CHECK(shell->panel.querySelector(".ed-c26-path-new") && shell->panel.querySelector(".ed-c26-path-new").disabled(), "a path needs two views");
  // three views, then: a path through them
  for (int i = 0; i < 3; i++) {
    shell->view.pan(0.2, 0.1 * i);
    saveView(ed, viewOfCamera(shell->view, "Stop " + std::to_string(i + 1)));
  }
  shell->refresh();
  shell->panel.querySelector(".ed-c26-path-new").click();
  std::vector<CamPath> paths = allPaths(ed);
  CHECK(paths.size() == 1 && paths[0].keys.size() == 3 && pathDuration(paths[0]) == 8 && paths[0].name == "Path 1" && panel->pathId == paths[0].id, "a path through the three views, 8 s (%zu)", paths.size());
  // its editor: the keys by their views' names, the time to the next longer, a key set to the camera, one added, the ease, what it looks at
  CHECK(shell->panel.querySelectorAll(".ed-c26-key").size() == 3 && wordsOf(shell->panel.querySelector(".ed-c26-key .ed-c26-view-title")) == "Stop 1", "its keys are listed: %s", wordsOf(shell->panel.querySelector(".ed-c26-key .ed-c26-view-title")).c_str());
  CHECK(wordsOf(shell->panel.querySelector(".ed-c26-key-time .ed-c26-value")) == "4 s", "the time to the next: %s", wordsOf(shell->panel.querySelector(".ed-c26-key-time .ed-c26-value")).c_str());
  shell->panel.querySelector(".ed-c26-key-time .ed-c26-more").click();
  shell->panel.querySelector(".ed-c26-key-time .ed-c26-more").click();
  paths = allPaths(ed);
  CHECK(paths[0].keys[1].t == 5 && paths[0].keys[2].t == 9, "the first piece a second longer: the keys at %.1f and %.1f s", paths[0].keys[1].t, paths[0].keys[2].t);
  shell->view.pan(0.4, 0.4);
  double eye[3];
  shell->view.eye(eye[0], eye[1], eye[2]);
  shell->panel.querySelectorAll(".ed-c26-key-set")[1].click();
  paths = allPaths(ed);
  CHECK(std::abs(paths[0].keys[1].pose.x - eye[0]) < 0.02 && paths[0].keys[1].view.empty() && wordsOf(shell->panel.querySelectorAll(".ed-c26-key .ed-c26-view-title")[1]) == "Keyframe 2", "the second key is where the camera stands");
  shell->panel.querySelector(".ed-c26-key-add").click();
  CHECK(allPaths(ed)[0].keys.size() == 4 && allPaths(ed)[0].keys[3].t == 13, "a key added at the end");
  shell->panel.querySelector(".ed-c26-ease [data-value=linear]").click();
  shell->panel.querySelector(".ed-c26-look [data-value=place]").click();
  paths = allPaths(ed);
  CHECK(paths[0].ease == "linear" && paths[0].look.k == "place" && std::abs(paths[0].look.x - shell->view.x) < 0.02, "even, and looking at the place the camera looks at");
  shell->panel.querySelectorAll(".ed-c26-key-delete")[3].click();
  CHECK(allPaths(ed)[0].keys.size() == 3, "a key deleted");
  // the preview flies the editor's camera along it
  const std::string pathId = paths[0].id;
  shell->panel.querySelector(".ed-c26-path-preview").click();
  CHECK(panel->previewing == pathId, "the preview runs");
  panel->frame(0.1);
  shell->view.eye(eye[0], eye[1], eye[2]);
  const CamPose at = samplePath(allPaths(ed)[0], 0.1);
  CHECK(shell->view.fly && std::hypot(eye[0] - at.x, eye[1] - at.y, eye[2] - at.z) < 0.02, "the camera is on the path");
  for (int i = 0; i < 200 && !panel->previewing.empty(); i++) panel->frame(0.1);
  CHECK(panel->previewing.empty() && std::abs(panel->previewT - 9) < 0.11, "the preview ends with the path (%.1f s)", panel->previewT);
  shell->panel.querySelector(".ed-c26-back").click();
  CHECK(panel->pathId.empty() && shell->panel.querySelector(".ed-c26-path[data-path=" + pathId + "]"), "back: the path is in the list");

  // a scene: made, its steps added
  El name = shell->panel.querySelector(".ed-c26-scene-name");
  name.value("Morning tour");
  dom::native::dispatch(name, "input");
  shell->panel.querySelector(".ed-c26-scene-new").click();
  std::vector<ed::Scene> scenes = allScenes(ed);
  CHECK(scenes.size() == 1 && scenes[0].name == "Morning tour" && panel->sceneId == scenes[0].id && scenes[0].steps.empty(), "a scene (%zu)", scenes.size());
  CHECK(shell->panel.querySelector(".ed-c26-scene-play").disabled() && shell->panel.querySelector(".ed-c26-bad"), "an empty scene cannot be played, and says why");
  const std::vector<SavedView> views = allViews(ed);
  shell->panel.querySelector(".ed-c26-add-view").click();
  CHECK(shell->panel.querySelectorAll(".ed-c26-add-one").size() == 3, "the views to choose from");
  shell->panel.querySelector(".ed-c26-add-one[data-ref=" + views[1].id + "]").click();
  shell->panel.querySelector(".ed-c26-add-path").click();
  shell->panel.querySelector(".ed-c26-add-one[data-ref=" + pathId + "]").click();
  shell->panel.querySelector(".ed-c26-add-car").click();
  shell->panel.querySelector(".ed-c26-add-one[data-ref=front]").click();
  shell->panel.querySelector(".ed-c26-add-ride").click();
  shell->panel.querySelector(".ed-c26-add-one").click();
  shell->panel.querySelector(".ed-c26-add-drive").click();
  shell->panel.querySelector(".ed-c26-add-one[data-ref=ring]").click();
  shell->panel.querySelector(".ed-c26-add-title").click();
  El titleText = shell->panel.querySelector(".ed-c26-title-text");
  titleText.value("Good morning");
  dom::native::dispatch(titleText, "input");
  shell->panel.querySelector(".ed-c26-add-one").click();
  scenes = allScenes(ed);
  const std::vector<SceneStep>& st = scenes[0].steps;
  CHECK(st.size() == 6 && st[0].k == "view" && st[0].ref == views[1].id && st[1].k == "path" && st[1].d == 9 && st[1].t == 4 && st[2].k == "car" && st[2].mode == "front" && st[3].k == "ride" && st[3].ref == "tram:4" &&
            st[3].text == "Druseltal" && st[3].d == 30 && st[4].k == "drive" && st[4].mode == "route" && st[4].ref == "ring" && st[5].k == "title" && st[5].text == "Good morning",
        "the six steps (%zu)", st.size());
  CHECK(wordsOf(shell->panel.querySelectorAll(".ed-c26-step .ed-c26-view-title")[3]) == "Ride line 4 to Druseltal" && wordsOf(shell->panel.querySelectorAll(".ed-c26-step .ed-c26-view-title")[4]) == "Autopilot: Ring road",
        "the steps say what they are: %s", wordsOf(shell->panel.querySelectorAll(".ed-c26-step .ed-c26-view-title")[3]).c_str());
  // a camera step up, a length, an action's time, a step deleted
  shell->panel.querySelector(".ed-c26-step[data-step='2'] .ed-c26-step-up").click();
  shell->panel.querySelector(".ed-c26-step[data-step='0'] .ed-c26-step-length .ed-c26-more").click();
  shell->panel.querySelector(".ed-c26-step[data-step='5'] .ed-c26-step-time .ed-c26-more").click();
  scenes = allScenes(ed);
  CHECK(scenes[0].steps[1].k == "car" && scenes[0].steps[2].k == "path" && scenes[0].steps[0].d == 4.5 && scenes[0].steps[1].t == 4.5 && scenes[0].steps[5].t == 0.5, "moved, lengthened, retimed");
  shell->panel.querySelector(".ed-c26-step[data-step='3'] .ed-c26-step-delete").click();
  CHECK(allScenes(ed)[0].steps.size() == 5 && sceneDuration(allScenes(ed)[0]) == 4.5 + 4 + 9, "the ride deleted: %.1f s", sceneDuration(allScenes(ed)[0]));
  // the movie's size, the start
  shell->panel.querySelector(".ed-c26-size [data-value='720p']").click();
  shell->panel.querySelector(".ed-c26-fps [data-value='60']").click();
  shell->panel.querySelector(".ed-c26-flag[data-flag=placed]").click();
  shell->panel.querySelector(".ed-c26-flag[data-flag=hour]").click();
  scenes = allScenes(ed);
  CHECK(scenes[0].width == 1280 && scenes[0].height == 720 && scenes[0].fps == 60 && scenes[0].placed && std::abs(scenes[0].x - shell->view.x) < 0.02 && scenes[0].hour == 8, "720p at 60, the vehicle put here, at 8 o'clock");
  // … and a size and rate of one's own, typed
  {
    const auto type = [&](const char* sel, const char* value) {
      El field = shell->panel.querySelector(sel);
      CHECK(static_cast<bool>(field), "no field %s", sel);
      if (!field) return;
      field.value(value);
      dom::native::dispatch(field, "change");
    };
    type(".ed-c26-own .ed-c26-w", "1000");
    type(".ed-c26-own .ed-c26-h", "562");
    type(".ed-c26-own .ed-c26-rate", "48");
    const auto typed = allScenes(ed);
    CHECK(typed[0].width == 1000 && typed[0].height == 562 && typed[0].fps == 48, "typed: %d × %d at %.0f", typed[0].width, typed[0].height, typed[0].fps);
    type(".ed-c26-own .ed-c26-rate", "500");
    type(".ed-c26-own .ed-c26-w", "99999");
    const auto kept = allScenes(ed);
    CHECK(kept[0].width == 7680 && kept[0].fps == 120 && shell->panel.querySelector(".ed-c26-own .ed-c26-rate").value() == "120", "kept within the bounds: %d wide at %.0f", kept[0].width, kept[0].fps);
    shell->panel.querySelector(".ed-c26-size [data-value='720p']").click();
    shell->panel.querySelector(".ed-c26-fps [data-value='60']").click();
  }
  shell->panel.querySelector(".ed-c26-size [data-value='4K']").click();
  CHECK(shell->panel.querySelector(".ed-c26-memory"), "a large size warns of the memory it takes");
  shell->panel.querySelector(".ed-c26-size [data-value='720p']").click();
  // played: the host gets the document with the view and the path the scene uses; as a movie: with its size
  shell->panel.querySelector(".ed-c26-scene-play").click();
  Json doc;
  ed::Scene s2;
  std::vector<SavedView> v2;
  std::vector<CamPath> p2;
  CHECK(!played.empty() && !asMovie && Json::parse(played, doc) && readSceneDocument(doc, s2, v2, p2) && v2.size() == 1 && v2[0].id == views[1].id && p2.size() == 1 && s2.steps.size() == 5, "played: the document (%zu bytes)", played.size());
  played.clear();
  shell->panel.querySelector(".ed-c26-scene-movie").click();
  CHECK(!played.empty() && asMovie && movieW == 1280, "rendered as a movie of 1280 wide");
  shell->panel.querySelector(".ed-c26-scene-export").click();
  CHECK(plat::native::savedFiles.size() == 1 && plat::native::savedFiles[0].name == "scene-Morning-tour.fsscene.json" && std::string(plat::native::savedFiles[0].bytes.begin(), plat::native::savedFiles[0].bytes.end()) == played,
        "exported: %s", plat::native::savedFiles.empty() ? "nothing" : plat::native::savedFiles[0].name.c_str());
  // a view the scene uses is deleted: it says so and cannot be played
  removeView(ed, views[1].id);
  shell->refresh();
  CHECK(shell->panel.querySelector(".ed-c26-bad") && wordsOf(shell->panel.querySelector(".ed-c26-bad")) == "A view of this scene was deleted." && shell->panel.querySelector(".ed-c26-scene-movie").disabled(), "a deleted view: %s",
        wordsOf(shell->panel.querySelector(".ed-c26-bad")).c_str());
  // every change was a step: the scene is in the patch, and there again when the map is loaded with it
  const std::optional<Finished> f = ed.finish("Scenes", false);
  CHECK(f.has_value(), "the patch is finished");
  shell->close();
  ui.remove();
  canvas.remove();
  {
    TownMap again(&store);
    CHECK(readScenes(*again.set).size() == 1 && readScenes(*again.set)[0].steps.size() == 5 && readPaths(*again.set).size() == 1 && readViews(*again.set).size() == 2, "loaded again: the scene, the path, the views");
    CHECK(again.set->count(patch::OpState::Unsupported) == 0 && again.set->count(patch::OpState::Orphaned) == 0, "the applier knows them: %s", again.set->reportText().c_str());
  }
  edtest::forgetDevice();
}

void rides() {
  // a tram line of two courses (out and back) and a short one that runs on Saturdays only
  Timetable tt;
  tt.lines.resize(3);
  tt.lines[1] = std::make_unique<TimetableLine>();
  TimetableLine& line = *tt.lines[1];
  line.kind = "tram";
  line.index = 1;
  line.ref = "4";
  line.patterns.resize(3);
  const auto fill = [&line](TimetablePattern& p, std::vector<std::string> stops, std::vector<double> weekday, std::vector<double> saturday) {
    p.line = &line;
    p.stops = std::move(stops);
    for (size_t i = 0; i < p.stops.size(); i++) {
      // (two minutes from stop to stop, twenty seconds at each)
      p.arr.push_back(i * 120.0);
      p.dep.push_back(i * 120.0 + (i + 1 < p.stops.size() ? 20 : 0));
      p.lineStops.push_back(static_cast<int>(i));
      p.places.push_back(-1);
    }
    p.dep[0] = 0;
    p.to = p.stops.back();
    p.starts[static_cast<size_t>(DAY_WEEKDAY)] = std::move(weekday);
    p.starts[static_cast<size_t>(DAY_SATURDAY)] = std::move(saturday);
  };
  fill(line.patterns[0], {"Depot", "Markt", "Rathaus", "Park", "Druseltal"}, {21600, 39000, 40200, 41400}, {36000});
  fill(line.patterns[1], {"Druseltal", "Park", "Rathaus", "Markt", "Depot"}, {22000, 40000}, {});
  fill(line.patterns[2], {"Markt", "Rathaus"}, {}, {30000});
  const std::vector<int> lines = {1};
  const std::vector<const TimetablePattern*> courses = ridePatterns(tt, "tram", lines);
  CHECK(courses.size() == 3 && courses[0]->stops.size() == 5 && courses[2] == &line.patterns[2] && ridePatterns(tt, "bus", lines).empty() && ridePatterns(tt, "tram", {0, 2}).empty(), "the courses of the line, the longest first (%zu)", courses.size());
  CHECK(rideLineOf(tt, "tram", lines, &line.patterns[1]) == 1 && rideLineOf(tt, "tram", {2}, &line.patterns[1]) == -1, "the line a course belongs to");

  // Wednesday 9 December 2026, 11:00 in Kassel (39 600 s after midnight): from the third stop of the way out
  const double wednesday = 1796810400000.0;
  const ServiceTime st = serviceTime(wednesday);
  CHECK(st.day == DAY_WEEKDAY && std::abs(st.s - 39600) < 1, "the test's moment: day type %d, %.0f s", st.day, st.s);
  LineRideRequest req{"tram", 1, "4", "#00954b", &line.patterns[0], 2, "passenger"};
  std::optional<RideLeg> leg = planRide(tt, req, wednesday);
  // (it leaves the third stop 260 s after its start: the 10:50 trip left there at 10:54:20 – the next is the 11:10 one)
  CHECK(leg && leg->t0 == 40200 && leg->pattern == &line.patterns[0] && leg->watch.dest == "Druseltal" && leg->watch.t0 == 40200 && leg->watch.trip == tripName("tram", 1, line.patterns[0], 40200) && leg->watch.kind == "tram",
        "the next trip from the third stop: the one of %.0f", leg ? leg->t0 : -1);
  if (!leg) return;
  CHECK(std::abs(leg->midnightMs - (wednesday - 39600000.0)) < 1000, "its midnight");
  // the world's moment at the stop: standing there, a few seconds before it leaves
  const double at2 = leg->momentAt(2);
  RideAt where = rideAt(*leg, at2);
  CHECK(std::abs((at2 - leg->midnightMs) / 1000 - (40200 + 254)) < 1e-6 && where.from == 2 && where.to == 3 && where.standing && std::abs(where.until - 6) < 1e-6 && !where.over, "at the stop: standing at %d, %.0f s to go", where.from, where.until);
  // (the first stop: just after it left – a trip is under way from its departure on)
  where = rideAt(*leg, leg->momentAt(0));
  CHECK(where.from == 0 && where.to == 1 && !where.standing && std::abs(where.until - 119.5) < 1e-6, "from the first stop: on its way, %.1f s to the next", where.until);
  where = rideAt(*leg, at2 + 60000);
  CHECK(where.from == 2 && where.to == 3 && !where.standing && std::abs(where.until - 46) < 1e-6, "a minute on: on the way to the fourth stop");
  where = rideAt(*leg, leg->endMs() - 1000);
  CHECK(where.from == 3 && where.to == 4 && !where.over, "a second before the end");
  where = rideAt(*leg, leg->endMs());
  CHECK(where.over && where.from == 4 && where.to == 4 && std::abs(leg->endMs() - leg->midnightMs - (40200 + 480) * 1000.0) < 1e-6, "at the last stop it is over");
  // the last trip of the day gone: the day's first (the ride is of the line)
  CHECK(planRide(tt, req, wednesday + 3600000.0 * 5) && planRide(tt, req, wednesday + 3600000.0 * 5)->t0 == 21600, "after the last trip: the day's first");
  // from the last stop there is nowhere to ride; a course is asked by itself where none is named
  LineRideRequest none = req;
  none.from = 4;
  CHECK(!planRide(tt, none, wednesday), "from the last stop: no ride");
  LineRideRequest any{"tram", 1, "4", "", nullptr, 0, "chase"};
  CHECK(planRide(tt, any, wednesday) && planRide(tt, any, wednesday)->pattern->stops.size() == 5, "no course named: the longest");
  // a Saturday-only course on a Wednesday: the world goes on to Saturday morning
  LineRideRequest sat{"tram", 1, "4", "", &line.patterns[2], 0, "passenger"};
  leg = planRide(tt, sat, wednesday);
  CHECK(leg && leg->t0 == 30000 && std::abs(leg->midnightMs - (wednesday - 39600000.0 + 3 * 86400000.0)) < 1000 && serviceTime(leg->momentAt(0)).day == DAY_SATURDAY, "a Saturday's course: the world goes on %.1f days",
        leg ? (leg->midnightMs - (wednesday - 39600000.0)) / 86400000.0 : -1);
  // the way back: the course that begins where this one ends
  CHECK(wayBack(tt, "tram", lines, line.patterns[0]) == &line.patterns[1] && wayBack(tt, "tram", lines, line.patterns[1]) == &line.patterns[0] && wayBack(tt, "tram", lines, line.patterns[2]) == nullptr, "the way back");
}

}  // namespace

int main() {
  script();
  run();
  screen();
  rides();
  if (failures) {
    std::printf("scene_script_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("scene_script_test: ok\n");
  return 0;
}
