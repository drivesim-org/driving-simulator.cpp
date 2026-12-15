// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Baunatal Red-Zone All-Streets film preset:
 *
 *  - the route preset "baunatalRedZone" (game/routepresets.h + game/routeextra.h) exists, has a readable name and
 *    description, and plans on the real Baunatal map to a continuous, non-empty, multi-kilometre round trip that
 *    stays inside the red zone and passes through all seven red-zone sectors (Z1..Z7);
 *  - baunatalRedZoneMoviePreset() (game/movie.h + game/game_movie.cpp) builds a ready-to-play / ready-to-render
 *    fsscene v1 document that round-trips through readSceneDocument with no sceneProblems, starts at
 *    Theodor-Heuss-Allee 7 (801, 198) at 14:30 clear, 1920x1080 at 30 fps, with title + autopilot route drive +
 *    chase car camera;
 *  - the Movie Making panel (ui/editor/scene.cpp) offers the 1-click ".ed-c26-scene-preset-redzone" button that
 *    creates, saves, selects and opens the scene, with Play and Render Movie enabled and producing the document.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/scene.h"
#include "editor_townmap.h"
#include "engine/engine.h"
#include "game/movie.h"
#include "game/routeextra.h"
#include "game/routepresets.h"
#include "game/scenerun.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/json.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "ui/editor/scene.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "world/netfile.h"
#include "world/routegraph.h"
#include "world/types.h"

using namespace fs;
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

struct Zone {
  const char* name;
  double x0, x1, z0, z1;
};

std::optional<Bytes> realNet() {
  std::vector<std::string> dirs;
  if (const char* dir = std::getenv("MAP_DIR")) dirs.push_back(dir);
  dirs.push_back("../driving-simulator/public/map");
  dirs.push_back("/home/user/driving-simulator/public/map");
  for (const std::string& dir : dirs) {
    std::ifstream f(dir + "/net.bin.gz", std::ios::binary);
    if (!f) continue;
    Bytes gz((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return plat::gunzip(gz);
  }
  return std::nullopt;
}

void routeCheck() {
  const RoutePreset* p = routePreset("baunatalRedZone");
  CHECK(p != nullptr, "routePreset(\"baunatalRedZone\") is missing");
  if (!p) return;
  CHECK(p->id == "baunatalRedZone", "id '%s'", p->id.c_str());
  CHECK(p->points.size() >= 25, "the tour has %zu waypoints", p->points.size());
  CHECK(presetOfMode("route:baunatalRedZone") == p, "presetOfMode does not find it");
  const std::string* name = routeNameOf("baunatalRedZone", "en");
  const std::string* desc = routeDescOf("baunatalRedZone", "en");
  CHECK(name && !name->empty() && name->find("Baunatal") != std::string::npos, "name '%s'", name ? name->c_str() : "none");
  CHECK(desc && !desc->empty() && desc->size() > 40, "desc '%s'", desc ? desc->c_str() : "none");
  // the six built-in menu routes are untouched; this is a film preset of its own
  CHECK(ROUTE_PRESETS.size() == 6, "ROUTE_PRESETS has %zu entries", ROUTE_PRESETS.size());

  const std::optional<Bytes> file = realNet();
  if (!file) {
    std::printf("  (no real map: route planning check skipped)\n");
    return;
  }
  const NetData net = unpackNet(*file);
  const RouteGraph g = routeGraphOfNet(net);
  const std::vector<uint8_t> main = mainWays(g);
  const std::vector<int> first = snapPoint(g, p->points[0], main);
  CHECK(!first.empty(), "the first waypoint does not snap onto a road");
  if (first.empty()) return;
  const int start = first[0];
  const std::optional<PresetPlan> plan = planPreset(g, start, *p, main);
  CHECK(plan.has_value(), "planPreset failed");
  if (!plan) return;
  CHECK(plan->metres > 15000 && plan->metres < 30000, "route length %.0f m", plan->metres);
  CHECK(plan->ways.size() > 300, "%zu ways", plan->ways.size());
  CHECK(plan->at.size() == p->points.size() + 1, "at is %zu for %zu points", plan->at.size(), p->points.size());

  // continuous: each way begins where the one before ends; no private roads; returns to its start edge
  size_t prev = static_cast<size_t>(start);
  int broken = 0;
  for (int way : plan->ways) {
    const size_t w = static_cast<size_t>(way);
    bool joined = false;
    for (size_t k = g.first[prev]; k < g.first[prev + 1]; k++)
      if (g.to[k] == w) joined = true;
    if (!joined) broken++;
    CHECK((g.kind[w] & RG_NO_ENTRY) == 0, "way %d is a no-entry road", way);
    prev = w;
  }
  CHECK(broken == 0, "%d ways are not joined to their predecessor", broken);
  CHECK(!plan->ways.empty() && (plan->ways.back() >> 1) == (start >> 1), "the route does not return to its start road");

  // polyline bounds inside the calibrated Baunatal red zone, and coverage of all seven sectors Z1..Z7
  const std::vector<float> line = routeLine(g, start, plan->ways, [&net](int e) { return netPolyline(net, e); });
  CHECK(line.size() >= 4 * (plan->ways.size() + 1), "routeLine: %zu floats for %zu ways", line.size(), plan->ways.size());
  double minx = 1e9, maxx = -1e9, minz = 1e9, maxz = -1e9;
  for (size_t i = 0; i + 1 < line.size(); i += 2) {
    minx = std::min(minx, static_cast<double>(line[i]));
    maxx = std::max(maxx, static_cast<double>(line[i]));
    minz = std::min(minz, static_cast<double>(line[i + 1]));
    maxz = std::max(maxz, static_cast<double>(line[i + 1]));
  }
  CHECK(minx >= -480 && maxx <= 1280 && minz >= -840 && maxz <= 360, "route bounds x=[%.0f, %.0f] z=[%.0f, %.0f] leave the red zone", minx, maxx, minz, maxz);
  CHECK(minx >= -456.7 && maxx <= 1252.0 && minz >= -815.0 && maxz <= 337.2, "route bounds x=[%.0f, %.0f] z=[%.0f, %.0f] outside calibrated red zone", minx, maxx, minz, maxz);

  // Z7 Theodor-Heuss-Allee south loop, Z6 Lindenhof/Rudolf-Diesel, Z5 ZOB/City-Parkhaus,
  // Z4/UF1 Altenbauna/Europaplatz, Z2 Stadtpark/Altenritter, Z1/UF3 West Ring/Parkstadion, Z3/UF2 Friedrich-Ebert-Allee
  const Zone zones[] = {
      {"Z7", 520, 1100, 120, 320},
      {"Z6", 400, 650, -260, 300},
      {"Z5", 600, 1080, -380, 220},
      {"Z4/UF1", 800, 1260, -700, -200},
      {"Z2", 430, 1050, -810, -430},
      {"Z1/UF3", -460, 100, -810, -250},
      {"Z3/UF2", 100, 850, -440, -60},
  };
  std::printf("  baunatalRedZone: %.0f m, %zu ways, %zu waypoints, bounds x=[%.0f, %.0f] z=[%.0f, %.0f]\n", plan->metres, plan->ways.size(), p->points.size(), minx, maxx, minz, maxz);
  for (const Zone& z : zones) {
    int hits = 0;
    for (size_t i = 0; i + 1 < line.size(); i += 2) {
      const double x = line[i], zz = line[i + 1];
      if (x >= z.x0 && x <= z.x1 && zz >= z.z0 && zz <= z.z1) hits++;
    }
    std::printf("    %-7s (x %5.0f..%5.0f, z %5.0f..%5.0f): %d route vertices\n", z.name, z.x0, z.x1, z.z0, z.z1, hits);
    CHECK(hits >= 5, "sector %s has only %d route vertices", z.name, hits);
  }
}

void sceneDocumentCheck() {
  const std::string text = baunatalRedZoneMoviePreset();
  Json doc;
  CHECK(Json::parse(text, doc), "the preset is not JSON");
  if (doc.isNull()) return;
  CHECK(doc.at("fsscene").number == 1, "fsscene version %g", doc.at("fsscene").number);
  ed::Scene s;
  std::vector<ed::SavedView> views;
  std::vector<ed::CamPath> paths;
  std::string why;
  const bool read = ed::readSceneDocument(doc, s, views, paths, &why);
  CHECK(read, "readSceneDocument: %s", why.c_str());
  if (!read) return;
  const std::vector<std::string> problems = ed::sceneProblems(s, views, paths);
  CHECK(problems.empty(), "%zu sceneProblems (%s)", problems.size(), problems.empty() ? "" : problems[0].c_str());
  CHECK(s.name == "Baunatal Red-Zone Tour", "name '%s'", s.name.c_str());
  CHECK(s.placed && std::abs(s.x - 801.0) < 0.01 && std::abs(s.z - 198.0) < 0.01, "start (%.2f, %.2f) placed %d", s.x, s.z, s.placed ? 1 : 0);
  CHECK(std::abs(s.hour - 14.5) < 0.01 && s.weather == "clear", "hour %.1f weather '%s'", s.hour, s.weather.c_str());
  CHECK(s.width == 1920 && s.height == 1080 && s.fps == 30, "movie %d x %d @ %.0f fps", s.width, s.height, s.fps);
  CHECK(std::abs(ed::sceneDuration(s) - 240.0) < 0.01, "duration %.1f s", ed::sceneDuration(s));
  CHECK(movieFrames(ed::sceneDuration(s), s.fps) == 7200, "%d frames", movieFrames(ed::sceneDuration(s), s.fps));
  const ed::SceneStep* title = nullptr;
  const ed::SceneStep* drive = nullptr;
  const ed::SceneStep* car = nullptr;
  for (const ed::SceneStep& st : s.steps) {
    if (st.k == "title") title = &st;
    if (st.k == "drive") drive = &st;
    if (st.k == "car") car = &st;
  }
  CHECK(title && title->text == "Baunatal Red-Zone Tour" && title->sub == "All Streets \xC2\xB7 DriveSim 3.0.0" && std::abs(title->t) < 0.001 && std::abs(title->d - 4.0) < 0.001 && title->text == "Baunatal Red-Zone Tour" && std::abs(title->d - 4.0) < 0.001,
        "the title step");
  CHECK(drive && drive->mode == "route" && drive->ref == "baunatalRedZone" && std::abs(drive->t) < 0.001, "the drive step: mode '%s' ref '%s' t %.1f", drive ? drive->mode.c_str() : "?", drive ? drive->ref.c_str() : "?", drive ? drive->t : -1);
  CHECK(car && car->mode == "chase" && std::abs(car->d - 240.0) < 0.001 && std::abs(car->t) < 0.001, "the chase camera step: mode '%s' d %.1f t %.1f", car ? car->mode.c_str() : "?", car ? car->d : -1, car ? car->t : -1);
}

void panelCheck() {
  edtest::forgetDevice();
  dom::native::reset();
  plat::localStorage().removeItem("fs.ed.views");
  plat::native::savedFiles.clear();
  patch::PatchStore store;
  TownMap m;
  ed::Editor ed(m.host(&store));
  const El ui = dom::el("div"), canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 2, 0.1, 3000);
  std::unique_ptr<ed::Shell> shell;
  std::unique_ptr<ed::SceneUi> panel;
  std::string played;
  bool asMovie = false;
  int movieW = 0;
  ed::SceneUiHost sh;
  sh.editor = &ed;
  sh.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
  sh.redraw = [&] {
    if (shell) shell->refresh();
  };
  sh.say = [](const std::string&) {};
  sh.camera = [&]() -> ed::EditCamera* { return shell ? &shell->view : nullptr; };
  sh.hourNow = [] { return 8.0; };
  sh.routes = [] { return std::vector<std::pair<std::string, std::string>>{{"baunatalRedZone", "Baunatal Red-Zone All-Streets Tour"}}; };
  sh.encoder = [] { return std::string("webcodecs"); };
  sh.play = [&](const std::string& doc, bool movie, int w, int, double) {
    played = doc;
    asMovie = movie;
    movieW = w;
  };
  panel = std::make_unique<ed::SceneUi>(sh);
  ed::ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [](double, double) { return 100.0; };
  host.more.push_back(ed::ShellMore{"movie", "ed.c26.scene.title", [&] { shell->openPanel("scenes"); }});
  host.panels["scenes"] = [&](const El& into) { panel->panel(into); };
  shell = std::make_unique<ed::Shell>(host);
  shell->open(100, 100, 100);
  shell->frame(*camera);
  shell->openPanel("scenes");

  const El preset = shell->panel.querySelector(".ed-c26-scene-preset-redzone");
  CHECK(static_cast<bool>(preset), "the 1-click Baunatal red-zone preset button is missing");
  if (!preset) return;
  CHECK(preset.textContent().find("Baunatal Red-Zone Film") != std::string::npos, "button text '%s'", preset.textContent().c_str());
  preset.click();
  CHECK(!panel->sceneId.empty(), "clicking the preset did not open a scene");
  const std::vector<ed::Scene> scenes = ed::allScenes(ed);
  CHECK(scenes.size() == 1 && scenes[0].name == "Baunatal Red-Zone Tour" && panel->sceneId == scenes[0].id, "%zu scenes (%s)", scenes.size(), scenes.empty() ? "none" : scenes[0].name.c_str());
  if (!scenes.empty()) {
    const ed::Scene& s = scenes[0];
    CHECK(s.placed && std::abs(s.x - 801) < 0.01 && std::abs(s.z - 198) < 0.01 && std::abs(s.hour - 14.5) < 0.01 && s.weather == "clear" && s.width == 1920 && s.height == 1080 && s.fps == 30,
          "the preset's scene head: placed %d (%.1f, %.1f) hour %.1f weather '%s' %dx%d@%.0f", s.placed ? 1 : 0, s.x, s.z, s.hour, s.weather.c_str(), s.width, s.height, s.fps);
    bool hasTitle = false, hasDrive = false, hasChase = false;
    for (const ed::SceneStep& st : s.steps) {
      if (st.k == "title" && st.text == "Baunatal Red-Zone Tour" && st.sub == "All Streets \xC2\xB7 DriveSim 3.0.0" && std::abs(st.d - 4.0) < 0.001) hasTitle = true;
      if (st.k == "drive" && st.mode == "route" && st.ref == "baunatalRedZone") hasDrive = true;
      if (st.k == "car" && st.mode == "chase" && std::abs(st.d - 240.0) < 0.001) hasChase = true;
    }
    CHECK(hasTitle && hasDrive && hasChase, "the preset's steps: title %d drive %d chase %d", hasTitle ? 1 : 0, hasDrive ? 1 : 0, hasChase ? 1 : 0);
  }
  const El playBtn = shell->panel.querySelector(".ed-c26-scene-play");
  const El movieBtn = shell->panel.querySelector(".ed-c26-scene-movie");
  const El exportBtn = shell->panel.querySelector(".ed-c26-scene-export");
  CHECK(playBtn && !playBtn.disabled() && movieBtn && !movieBtn.disabled() && exportBtn && !exportBtn.disabled(), "Play / Render Movie / Export are not all enabled");
  CHECK(!shell->panel.querySelector(".ed-c26-bad"), "the preset scene reports a problem");
  if (playBtn && movieBtn) {
    playBtn.click();
    Json doc;
    ed::Scene round;
    std::vector<ed::SavedView> vs;
    std::vector<ed::CamPath> ps;
    CHECK(!played.empty() && !asMovie && Json::parse(played, doc) && ed::readSceneDocument(doc, round, vs, ps) && round.name == "Baunatal Red-Zone Tour",
          "Play did not produce a valid scene document (%zu bytes)", played.size());
    played.clear();
    movieBtn.click();
    CHECK(!played.empty() && asMovie && movieW == 1920, "Render Movie did not start with 1920 width (movie %d, w %d)", asMovie ? 1 : 0, movieW);
  }
  shell->close();
  ui.remove();
  canvas.remove();
  edtest::forgetDevice();
}

}  // namespace

int main() {
  routeCheck();
  sceneDocumentCheck();
  panelCheck();
  if (failures) {
    std::printf("baunatal_movie_preset_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("baunatal_movie_preset_test: ok\n");
  return 0;
}
