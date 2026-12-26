// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Lessons and test places in the game (G1, 2.5 – src/game/game_editor.cpp, src/game/testplace.*,
 * src/game/lessonextra.h, src/ui/editor/lessons.*; docs/EDITOR.md 5.8 "Lessons"), on the real map:
 *
 *  - in the editor: More → Lessons, "New test place here" on the map's open field (its practice yard), a cone put
 *    on it, "New lesson on this test place", its title typed; a test drive on the road with a set route first
 *    (an exam route); Done – the patch is kept on the device;
 *  - the game's lesson menu offers both (the menus' list, stageModes);
 *  - the lesson on the test place played to its end: the car at the place's start, the yard laid out and paved,
 *    then the car in the goal box with the handbrake on – the lesson is passed, the result shows the task, the
 *    lesson log has it;
 *  - the exam route begun: its first step is the set route, the way through its places is shown;
 *  - the game started again: the lessons and the test place are there as the map loads, nothing of the patch lost.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/lesson.h"
#include "game/drillplay.h"
#include "game/drills.h"
#include "game/exam/learnstore.h"
#include "game/game.h"
#include "game/lessonextra.h"
#include "game/nav.h"
#include "game/testplace.h"
#include "i18n/lessonwords.h"
#include "input/input.h"
#include "patch/content.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/vehicle/vehicle.h"
#include "ui/editor/shell.h"
#include "ui/hud.h"
#include "ui/stage.h"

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

void forgetDevice() {
  plat::localStorage().removeItem(ed::SESSION_KEY);
  patch::PatchStore store;
  while (!store.list.empty()) store.remove(store.list[0].id);
}

bool offered(const std::string& id, bool hasYard) {
  for (const StageMode& m : stageModes("car", hasYard))
    if (m.id == id) return true;
  return false;
}

}  // namespace

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_editor_lessons_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();

  std::string placeLesson, examLesson, placeId;
  {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    dom::native::setRect(ui, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 60;
      game.frame(now);
    };
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
    if (game.state != "drive") return 1;
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    game.settings.editorSave = "device";
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];
    World& world = *game.app.world;
    const bool hasYard = world.json.yard.has_value();
    // (the test place on the open field the map's build chose for its practice yard – else beside the car)
    const double fieldX = hasYard ? world.json.yard->x : carX, fieldZ = hasYard ? world.json.yard->z : carZ;

    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit", "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 30; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    const auto more = [&](const char* key) {
      shell.moreBtn.click();
      for (const dom::El& e : shell.panel.querySelectorAll(".ed-more-entry"))
        if (e.dataset("more") == key) {
          e.click();
          return true;
        }
      return false;
    };
    const auto q = [&](const std::string& sel) { return shell.panel.querySelector(sel); };
    dom::Event change;
    change.type = "change";

    CHECK(more("ed.les.title") && q(".ed-les-new") && q(".ed-les-newplace"), "More → Lessons");
    shell.lookAt(fieldX, fieldZ);
    for (int i = 0; i < 10; i++) picture();
    q(".ed-les-newplace").click();
    CHECK(ed.content().places.size() == 1 && q(".ed-les-kit"), "a test place on the field: its sheet");
    if (ed.content().places.empty()) return 1;
    const patch::TestPlaceRule place = ed.content().places[0];
    placeId = place.id;
    CHECK(std::hypot(place.x - fieldX, place.z - fieldZ) < 1, "where the view looks: %.1f %.1f (the field %.1f %.1f)", place.x, place.z, fieldX, fieldZ);
    // a cone by a tap on the picture's place
    q(".ed-les-piece[data-piece=\"cone\"]").click();
    const std::array<double, 2> conePlace = ed::placeToWorld(place, 8, -6);
    CHECK(shell.tool && !shell.tool.hidden(), "the kit's tool is armed");
    const ed::ShellHost& sh = shell.hostOf();
    CHECK(sh.placeTap && sh.placeTap(conePlace[0], game.app.tiles->heightAt(conePlace[0], conePlace[1]), conePlace[1]) && ed.content().places[0].pieces.size() == 3, "a tap: one more cone (%zu)", ed.content().places[0].pieces.size());
    shell.tool.querySelector(".ed-tool-finish").click();
    q(".ed-les-placelesson").click();
    CHECK(q(".ed-les-name") && ed.content().lessons.size() == 1, "a lesson on this test place: its sheet");
    if (ed.content().lessons.empty()) return 1;
    placeLesson = ed.content().lessons[0].id;
    q(".ed-les-name").value("Into the box");
    dom::native::dispatch(q(".ed-les-name"), change);
    CHECK(ed.content().lesson(placeLesson) && ed.content().lesson(placeLesson)->title == "Into the box" && ed.content().lesson(placeLesson)->kind == "place", "its title typed");
    // an exam route: a test drive with the game's set route first
    q(".ed-les-back").click();
    q(".ed-les-new").click();
    examLesson = game.editor->content().lessons.back().id;
    for (const patch::LessonRule& r : ed.content().lessons)
      if (r.id != placeLesson) examLesson = r.id;
    q(".ed-les-kind[data-kind=\"exam\"]").click();
    const std::vector<dom::El> routes = shell.panel.querySelectorAll(".ed-les-route[data-route]");
    CHECK(!routes.empty(), "the set routes are offered");
    if (!routes.empty()) routes[0].click();
    const patch::LessonRule* exam = ed.content().lesson(examLesson);
    CHECK(exam && exam->kind == "exam" && !exam->route.empty() && exam->targets.size() == 2, "a test drive with a set route first, then two steps");

    // Done
    shell.doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive");
    const std::shared_ptr<patch::PatchDoc> doc = game.patchStore->list.empty() ? nullptr : game.patchStore->get(game.patchStore->list[0].id);
    int content = 0;
    if (doc)
      for (const patch::Op& o : doc->ops) content += o.op == "content";
    CHECK(doc && content == 3, "the patch holds the two lessons and the test place: %d", content);

    // the menu offers them
    CHECK(offered(placeLesson, hasYard) && offered(examLesson, hasYard) && lessonTitle(placeLesson, "en") == "Into the box", "the lesson menu offers both");

    // the lesson on the test place, played to its end
    game.begin(placeLesson, 0, true);
    for (int i = 0; i < 3000 && (game.state != "drive" || !game.drill); i++) picture();
    CHECK(game.state == "drive" && game.drill && game.lesson && game.lesson->id == placeLesson && game.lessonYard, "the lesson runs on the test place (%s)", game.state.c_str());
    if (game.state == "drive" && game.drill && game.lessonYard) {
      for (int i = 0; i < 120; i++) picture();
      const YardFrame& f = game.lessonYard->frame;
      game.vehicle->getModelPosition(game.mpos.data());
      const std::array<double, 2> start = f.toWorld(place.su, place.sw);
      CHECK(std::hypot(game.mpos[0] - start[0], game.mpos[2] - start[1]) < 3, "the car stands at the place's start: %.1f m off", std::hypot(game.mpos[0] - start[0], game.mpos[2] - start[1]));
      CHECK(game.drill->paved(start[0], start[1]) && game.drill->layout().id == "place" && game.drill->layout().cones.size() == 3, "the place is laid out and paved, with its cones");
      // into the box, standing, the handbrake on
      const std::array<double, 2> goal = f.toWorld((place.goal[0] + place.goal[1]) / 2, (place.goal[2] + place.goal[3]) / 2);
      const double yaw = f.yawToWorld(EAST);
      game.vehicle->teleport(goal[0], game.app.tiles->heightAt(goal[0], goal[1]) + 0.05, goal[1], yaw);
      game.input->c.handbrake = 1;
      for (int i = 0; i < 1200 && game.state != "result"; i++) {
        game.input->c.throttle = 0;
        picture();
      }
      CHECK(game.state == "result" && game.lastResult && game.lastResult->passed && game.lastResult->title == "Into the box" && game.lastResult->extra, "the lesson is passed (%s)", game.state.c_str());
      CHECK(game.drill && game.drill->results.size() == 1 && !game.drill->results[0].failed && game.drill->results[0].text == "drill.place.name", "its task, as it went");
      const LearnData learned = loadLearn();
      CHECK(learned.lessons.find(placeLesson) != nullptr, "the lesson log has it");
      if (game.lastResult && game.lastResult->extra) std::printf("the result: %s\n", game.lastResult->extra.textContent().c_str());
    }

    // the exam route begun: the set route is its first step
    game.toMenu();
    for (int i = 0; i < 60; i++) picture();
    game.begin(examLesson, 0, true);
    for (int i = 0; i < 6000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive" && game.lesson && game.lesson->id == examLesson && game.lesson->targets.size() == 3 && game.lesson->targets[0].rfind("route:", 0) == 0, "the test drive runs: %s", game.state.c_str());
    for (int i = 0; i < 6000 && game.state == "drive" && !game.nav->busy(); i++) picture();
    CHECK(game.nav->busy() && game.targetIdx == 0 && game.rules->strict, "the way through the route's places is shown (step %d)", game.targetIdx);
  }

  // the game started again: everything as the map loads
  if (!failures) {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 60;
      game.frame(now);
    };
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    CHECK(lessonById(placeLesson) && lessonById(examLesson) && testPlaceById(placeId) && testPlaceById(placeId)->pieces.size() == 3 && lessonTitle(placeLesson, "en") == "Into the box", "the lessons and the test place are there");
    CHECK(offered(placeLesson, game.app.world->json.yard.has_value()), "and offered");
    std::printf("%s", game.app.patches->reportText().c_str());
    CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "nothing of the patch is lost");
    game.settings.editorSave = "download+server";
  }
  forgetDevice();
  if (failures) {
    std::printf("game_editor_lessons_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor_lessons_test: ok");
  return 0;
}
