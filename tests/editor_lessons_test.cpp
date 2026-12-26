// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Lessons and test places (G1, 2.5 – src/patch/content.*, src/editor/tools/lesson.*, src/ui/editor/lessons.*,
 * src/game/lessonextra.h, src/game/testplace.*; docs/EDITOR.md 5.8 "Lessons"):
 *
 *  - the registry: a lesson and a test place written and read back; of one id the later holds, a deleted one is
 *    none, what the applier says of them; a thing changed folds into one operation;
 *  - in the editor: a lesson made (its words cleaned, an id of its own), one without anything to do refused,
 *    renamed (written anew under its id), one of the game's own changed and switched off, deleted; a test place
 *    made, turned, made smaller (what no longer lies on it goes); the patch finished – and the same lessons read
 *    out of it in another set (what a player who is given the patch gets);
 *  - the kit: taps on the picture in the place's frame – a cone, a line by two taps, the start facing the goal,
 *    the goal box, a piece taken away – at every quarter turn;
 *  - the game: the lessons it offers (`lessonList`) with the patch's, one of its own changed or not offered, the
 *    words in the player's language or the author's (`lessonTitle`); a step "route:<id>" for a set route; the
 *    test place as the practice yard's layout, and its judge: into the box, the handbrake – done; over the edge
 *    of kerbs – failed; into a parked car – failed;
 *  - the screen: More → Lessons, New lesson, its sheet (title, kind, steps, the route, the vehicles, a translation),
 *    New test place here, its kit put by taps, Try it.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/lesson.h"
#include "editor_townmap.h"
#include "engine/engine.h"
#include "game/drills.h"
#include "game/lessonextra.h"
#include "game/routeextra.h"
#include "game/testplace.h"
#include "i18n/index.h"
#include "i18n/lessonwords.h"
#include "patch/content.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/editor/lessons.h"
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

std::shared_ptr<patch::PatchDoc> docOf(const std::string& id, std::vector<patch::Op> ops) {
  auto d = std::make_shared<patch::PatchDoc>();
  d->id = id;
  d->base.push_back(patch::Base{"", edtest::BUILT, ""});
  d->ops = std::move(ops);
  patch::describe(*d);
  return d;
}

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

/** the game reads the set's lessons as game_editor.cpp makes it do */
void hookTo(const std::shared_ptr<patch::PatchSet>& set) {
  const auto content = std::make_shared<patch::Content>();
  lessonHooks([set, content]() -> const patch::Content* {
    content->sync(*set);
    return content.get();
  });
}

void registry() {
  patch::LessonRule l = patch::newLesson("u-abc", "Round the block");
  l.intro = "Two junctions, then home.";
  l.words["de"] = {"Um den Block", ""};
  l.targets = {"rbl", "signals", "home"};
  l.route = "r-town";
  l.vehicles = {"car"};
  const patch::Op op = patch::lessonOp("c1", l);
  patch::LessonRule back;
  CHECK(patch::lessonOf(op.v, back) && back.id == "u-abc" && back.title == l.title && back.intro == l.intro && back.words["de"].first == "Um den Block" && back.targets == l.targets && back.route == "r-town" && back.vehicles == l.vehicles,
        "a lesson written and read back");
  patch::LessonRule bad = l;
  bad.targets = {};
  bad.route.clear();
  CHECK(!patch::lessonOf(patch::lessonOp("c2", bad).v, back), "a lesson on the road without steps is none");
  Json odd = op.v;
  {
    Json t = Json::makeArray();
    t.push(Json("rbl"));
    t.push(Json("teleport"));
    odd.set("targets", std::move(t));
  }
  CHECK(patch::lessonOf(odd, back) && back.targets == std::vector<std::string>{"rbl"}, "a step the game does not know is left out");

  patch::TestPlaceRule p = patch::newTestPlace("y-abc", "Yard", 100.123, 200);
  p.rot = 5;
  p.pieces.push_back({.k = "line", .u = -10, .w = -5, .u1 = 10, .w1 = -5});
  p.pieces.push_back({.k = "ramp", .u = -5, .w = 2, .u1 = 5, .w1 = 6, .h = 1});
  patch::TestPlaceRule pb;
  CHECK(patch::testPlaceOf(patch::testPlaceOp("c3", p).v, pb) && pb.id == "y-abc" && pb.x == 100.12 && pb.rot == 1 && pb.pieces.size() == 4 && pb.pieces[2].u1 == 10 && pb.pieces[3].h == 1 && pb.goal == p.goal,
        "a test place written and read back (quarter turns kept in 0…3, places in centimetres)");

  // two patches: of one id the later holds; one deleted is none; what the applier says
  patch::LessonRule second = l;
  second.title = "Round the block, again";
  patch::PatchSet set;
  set.add(docOf("p-lessons00000001", {patch::lessonOp("a1", l), patch::testPlaceOp("a2", p)}));
  set.add(docOf("p-lessons00000002", {patch::lessonOp("b1", second), patch::contentGone("yard", "p-lessons00000001:a2", p.x, p.z), patch::contentGone("lesson", "p-lessons00000009:zz", JS_NAN, JS_NAN)}), true);
  patch::Content c;
  c.sync(set);
  CHECK(c.lessons.size() == 1 && c.lessons[0].title == "Round the block, again" && c.lessons[0].mine && c.places.empty() && c.lesson("u-abc") && !c.place("y-abc"), "the later one holds, the deleted place is none");
  WorldChunkJson chunk;
  set.applyNet(chunk, "0_0");
  const patch::Loaded& b = *set.byId("p-lessons00000002");
  CHECK(set.byId("p-lessons00000001")->report[0].state == patch::OpState::Applied && set.byId("p-lessons00000001")->report[1].state == patch::OpState::Applied && b.report[1].state == patch::OpState::Applied && b.report[2].state == patch::OpState::Orphaned,
        "applied; a `del` of nothing is orphaned: %s", set.reportText().c_str());
  std::vector<patch::Op> ops = {patch::lessonOp("a1", l), patch::contentGone("lesson", "p-session00000001:a1", JS_NAN, JS_NAN), patch::lessonOp("a2", second)};
  patch::compact(ops);
  CHECK(ops.size() == 1 && ops[0].id == "a2", "written anew folds into one: %zu", ops.size());
}

void editing() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  hookTo(m.set);
  const size_t own = LESSONS.size();
  CHECK(lessonList().size() == own, "the game's own lessons: %zu", lessonList().size());

  patch::LessonRule l;
  l.title = "  My\tround ";
  l.kind = "route";
  CHECK(!ed.putLesson(l), "a lesson without steps is refused");
  l.targets = {"rbl", "home"};
  l.drills = {"parallel"};
  CHECK(ed.putLesson(l) && ed.content().lessons.size() == 1, "a lesson made");
  const patch::LessonRule made = ed.content().lessons[0];
  CHECK(made.title == "My round" && made.id.rfind("u-", 0) == 0 && made.id.size() == 12 && made.drills.empty() && made.p.rfind(ed.session.id + ":", 0) == 0, "its title cleaned, an id of its own, nothing of another kind: %s", made.id.c_str());
  CHECK(lessonList().size() == own + 1 && lessonById(made.id) && lessonById(made.id)->kind == "route" && lessonById(made.id)->targets.size() == 2 && customLesson(made.id) && !customLesson("rbl"), "the game offers it: %zu", lessonList().size());
  CHECK(lessonTitle(made.id, "en") == "My round" && lessonIntro(made.id, "en").empty() && lessonTitle("rbl", "en") == tr("lesson.rbl.title", "en"), "its words are its own; the game's are the game's");
  const LessonDef* before = lessonById(made.id);
  // renamed, with a translation and a set route first: the same lesson
  patch::LessonRule renamed = made;
  renamed.title = "Round the town";
  renamed.words["de"] = {"Durch die Stadt", "Erst die Route, dann rechts vor links."};
  renamed.route = "baunatal";
  CHECK(ed.putLesson(renamed) && ed.content().lessons.size() == 1 && ed.content().lessons[0].id == made.id && ed.content().lessons[0].p != made.p, "renamed: written anew under its id");
  const LessonDef* after = lessonById(made.id);
  CHECK(after && after->targets.size() == 3 && after->targets[0] == "route:baunatal" && after->route == "baunatal", "the route is its first step: %s", after && !after->targets.empty() ? after->targets[0].c_str() : "-");
  CHECK(before && before->id == made.id && before->targets.size() == 2, "a lesson that runs keeps what it was (the list before is kept)");
  CHECK(lessonTitle(made.id, "de") == "Durch die Stadt" && lessonIntro(made.id, "de") == "Erst die Route, dann rechts vor links." && lessonTitle(made.id, "fr") == "Round the town", "the player's language, else the author's");
  CHECK(!ed.putLesson(made), "the one written before is no more");

  // one of the game's own: changed, then switched off, then as in the game
  patch::LessonRule rbl;
  rbl.id = rbl.replaces = "rbl";
  rbl.kind = "route";
  rbl.targets = {"rbl", "rbl", "rbl", "home"};
  CHECK(ed.putLesson(rbl) && lessonList().size() == own + 1 && lessonById("rbl")->targets.size() == 4 && lessonTitle("rbl", "en") == tr("lesson.rbl.title", "en"), "one of the game's changed: its id, its title, the patch's steps");
  patch::LessonRule off;
  off.id = off.replaces = "motorway";
  off.off = true;
  CHECK(ed.putLesson(off) && lessonList().size() == own && !lessonById("motorway"), "one of the game's not offered");
  CHECK(ed.removeLesson(ed.content().lesson("motorway")->p) && lessonById("motorway"), "… and offered again");

  // a test place, and a lesson on it
  patch::TestPlaceRule p = patch::newTestPlace("", "  Field ", 250, 250);
  CHECK(ed.putTestPlace(p) && ed.content().places.size() == 1, "a test place made");
  const patch::TestPlaceRule place = ed.content().places[0];
  CHECK(place.id.rfind("y-", 0) == 0 && place.name == "Field" && place.pieces.size() == 2, "an id of its own, its name cleaned: %s", place.id.c_str());
  patch::TestPlaceRule smaller = place;
  smaller.len = 30;
  CHECK(!ed.putTestPlace(smaller), "made smaller than its goal box reaches: refused");
  smaller.goal = {5, 11, -1.5, 1.5};
  smaller.pieces.push_back({.k = "cone", .u = 14, .w = 0});
  smaller.rot = 1;
  CHECK(ed.putTestPlace(smaller) && ed.content().places.size() == 1 && ed.content().places[0].rot == 1 && ed.content().places[0].su == -9 && ed.content().places[0].pieces.size() == 3, "smaller and turned: the start back on it (%g)", ed.content().places[0].su);
  smaller.p = ed.content().places[0].p;
  smaller.len = 26;
  CHECK(ed.putTestPlace(smaller) && ed.content().places[0].pieces.size() == 2, "what no longer lies on it goes: %zu", ed.content().places[0].pieces.size());
  patch::LessonRule onPlace;
  onPlace.kind = "place";
  onPlace.title = "Into the box";
  CHECK(!ed.putLesson(onPlace), "a lesson on a test place needs the place");
  onPlace.yard = place.id;
  CHECK(ed.putLesson(onPlace), "a lesson on the test place");
  const patch::LessonRule* lp = nullptr;
  for (const patch::LessonRule& r : ed.content().lessons)
    if (r.kind == "place") lp = &r;
  const LessonDef* gameLp = lp ? lessonById(lp->id) : nullptr;
  CHECK(gameLp && gameLp->kind == "yard" && gameLp->drills && (*gameLp->drills)[0] == "place" && gameLp->yard == place.id && testPlaceById(place.id) && testPlaceById(place.id)->yard.len == 26,
        "the game has it as a yard lesson of the test place's task");

  // finished: the patch – and what another player gets out of it
  const std::optional<Finished> f = ed.finish("Lessons", false);
  CHECK(f && f->doc->ops.size() == 4, "the patch: two lessons, the change of the game's, the place (%zu)", f ? f->doc->ops.size() : 0);
  if (f) {
    // (the file the player is handed – downloaded, sent, imported by another)
    std::shared_ptr<patch::PatchDoc> again = std::make_shared<patch::PatchDoc>();
    std::string why;
    CHECK(patch::readPatch(f->file, *again, &why), "the file reads back: %s", why.c_str());
    patch::PatchSet other;
    other.add(again);
    patch::Content c;
    c.sync(other);
    CHECK(c.lessons.size() == 3 && c.places.size() == 1 && c.lesson(made.id) && c.lesson(made.id)->words.at("de").first == "Durch die Stadt" && !c.lesson(made.id)->mine, "another set given the file has the same lessons: %zu %zu", c.lessons.size(), c.places.size());
  }
  lessonHooks(nullptr);
  CHECK(lessonList().size() == own && !testPlaceById(place.id), "nobody says: the game's own");
  edtest::forgetDevice();
}

void kit() {
  for (int rot = 0; rot < 4; rot++) {
    patch::TestPlaceRule t = patch::newTestPlace("y-kit", "Kit", 1000, 2000);
    t.rot = rot;
    t.pieces.clear();
    std::vector<double> first;
    const std::array<double, 2> cone = placeToWorld(t, 5, 3);
    CHECK(placeTap(t, "cone", cone[0], cone[1], first) && t.pieces.size() == 1 && std::abs(t.pieces[0].u - 5) < 0.01 && std::abs(t.pieces[0].w - 3) < 0.01, "rot %d: a cone where tapped", rot);
    const std::array<double, 2> local = placeToLocal(t, cone[0], cone[1]);
    CHECK(std::abs(local[0] - 5) < 1e-9 && std::abs(local[1] - 3) < 1e-9, "rot %d: there and back", rot);
    const std::array<double, 2> a = placeToWorld(t, -20, -8), b = placeToWorld(t, 20, -8);
    CHECK(placeTap(t, "line", a[0], a[1], first) && first.size() == 2 && t.pieces.size() == 1 && placeTap(t, "line", b[0], b[1], first) && first.empty() && t.pieces.size() == 2 && t.pieces[1].u1 == 20, "rot %d: a line by two taps", rot);
    const std::array<double, 2> outside = placeToWorld(t, 0, 40);
    CHECK(!placeTap(t, "cone", outside[0], outside[1], first) && t.pieces.size() == 2, "rot %d: not on the place", rot);
    const std::array<double, 2> s = placeToWorld(t, -25, 0);
    CHECK(placeTap(t, "start", s[0], s[1], first) && t.su == -25 && std::abs(t.syaw - EAST) < 0.01, "rot %d: the start faces the goal (%g)", rot, t.syaw);
    const std::array<double, 2> g = placeToWorld(t, 0, -10);
    CHECK(placeTap(t, "goal", g[0], g[1], first) && t.goal[0] == -3 && t.goal[1] == 3 && t.goal[2] == -11.5 && t.goal[3] == -8.5, "rot %d: the goal box there (and on the place)", rot);
    CHECK(pieceNear(t, cone[0] + 0.5, cone[1], 3) == 0 && pieceNear(t, placeToWorld(t, 0, -8)[0], placeToWorld(t, 0, -8)[1], 3) == 1 && pieceNear(t, s[0], s[1], 1) < 0, "rot %d: the pieces near a tap", rot);
    // the outline in the world: the game's frame agrees
    TestPlace game = gameTestPlaceOf(t);
    const YardFrame frame(game.yard);
    const std::array<double, 2> w = frame.toWorld(5, 3);
    CHECK(std::abs(w[0] - cone[0]) < 1e-6 && std::abs(w[1] - cone[1]) < 1e-6 && std::abs(frame.yawToWorld(0.3) - placeYawToWorld(t, 0.3)) < 1e-9, "rot %d: the editor's frame is the game's", rot);
  }
}

void judge() {
  patch::TestPlaceRule t = patch::newTestPlace("y-j", "J", 0, 0);
  t.edge = "kerb";
  t.pieces.push_back({.k = "car", .u = 0, .w = 6});
  t.pieces.push_back({.k = "ramp", .u = -12, .w = -2, .u1 = -4, .w1 = 2, .h = 0.8});
  const TestPlace game = gameTestPlaceOf(t);
  const DrillLayout lay = testPlaceLayout(game);
  CHECK(lay.id == "place" && lay.boundary == "kerb" && lay.kerbs.size() == 4 && lay.lines.empty() && lay.cones.size() == 2 && lay.parked.size() == 1 && lay.hill && lay.goalMarked && lay.moves == -1, "the layout of the test place");
  CHECK(std::abs(hillRise(*lay.hill, -8, 0) - 0.8) < 1e-9 && hillRise(*lay.hill, -20, 0) == 0, "its ramp raises the ground");
  const auto run = [&] { return DrillJudge(lay, CAR_SHAPE, [] { return 0.5; }); };
  {
    DrillJudge j = run();
    DrillInput in;
    in.pose = lay.start;
    in.speed = 2;
    CHECK(j.update(in, 0.1).state == "run" && j.status.step == 0, "driving from the start");
    in.pose = Pose{21, 0, EAST};
    in.speed = 0;
    in.handbrake = true;
    for (int i = 0; i < 20; i++) j.update(in, 0.1);
    CHECK(j.status.state == "done" && j.status.step == 1 && !j.result().failed && j.result().text == "drill.place.name", "in the box with the handbrake on: done (%s)", j.status.state.c_str());
  }
  {
    DrillJudge j = run();
    DrillInput in;
    in.pose = Pose{0, 0, EAST};
    in.handbrake = true;
    for (int i = 0; i < 30; i++) j.update(in, 0.1);
    CHECK(j.status.state == "run", "standing outside the box is not done");
    in.pose = Pose{0, 13, EAST};
    in.speed = 1;
    in.handbrake = false;
    j.update(in, 0.1);
    CHECK(j.status.state == "failed", "over the kerb at its edge: failed");
  }
  {
    DrillJudge j = run();
    DrillInput in;
    in.pose = Pose{0, 5, EAST};
    in.speed = 1;
    j.update(in, 0.1);
    CHECK(j.status.state == "failed" && j.status.stop, "into the parked car: failed");
  }
}

void screen() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  hookTo(m.set);
  const El ui = dom::el("div"), canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 2, 0.1, 3000);
  std::unique_ptr<Shell> shell;
  std::unique_ptr<LessonsUi> lessons;
  std::string played;
  LessonsHost lh;
  lh.editor = &ed;
  lh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  lh.redraw = [&] {
    if (!lessons->tool.empty()) shell->openPanel("");
    else if (lessons->reopen) {
      lessons->reopen = false;
      shell->openPanel("lessons");
    } else shell->refresh();
  };
  lh.goTo = [&](double x, double z) { shell->lookAt(x, z); };
  lh.center = [&] { return shell->focus(); };
  lh.ownLessons = [] { return std::vector<std::pair<std::string, std::string>>{{"rbl", "Right before left"}, {"motorway", "Motorway"}}; };
  lh.ownLesson = [](const std::string& id) {
    patch::LessonRule r;
    r.kind = "route";
    r.targets = {id, "home"};
    return r;
  };
  lh.routes = [] { return std::vector<std::pair<std::string, std::string>>{{"baunatal", "Baunatal"}}; };
  lh.drillName = [](const std::string& id) { return id; };
  lh.vehicleName = [](const std::string& k) { return k; };
  lh.taskName = [](const std::string& id) { return id; };
  lh.languages = [] { return std::vector<std::pair<std::string, std::string>>{{"de", "Deutsch"}, {"en", "English"}}; };
  lh.play = [&](const std::string& id) { played = id; };
  lessons = std::make_unique<LessonsUi>(lh);
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [](double, double) { return 50.0; };
  host.more.push_back(ShellMore{"lesson", "ed.les.title", [&] { shell->openPanel("lessons"); }});
  host.panels["lessons"] = [&](const El& into) { lessons->panel(into); };
  host.placeTap = [&](double x, double y, double z) { return lessons->tapped(x, y, z); };
  host.toolBar = [&](const El& into) { lessons->toolBar(into); };
  host.outlines = [&] { return lessons->outlines(); };
  shell = std::make_unique<Shell>(host);
  shell->open(150, 50, 150);
  shell->view.setTop(true);
  shell->frame(*camera);
  const auto more = [&](const char* key) {
    shell->moreBtn.click();
    const El entry = shell->panel.querySelector(std::string(".ed-more-entry[data-more=\"") + key + "\"]");
    if (entry) entry.click();
    return static_cast<bool>(entry);
  };
  const auto q = [&](const std::string& sel) { return shell->panel.querySelector(sel); };

  CHECK(more("ed.les.title") && wordsOf(q("h3")) == "Lessons" && shell->panel.querySelectorAll(".ed-les-own").size() == 2, "More → Lessons: the list, with the game's own");
  q(".ed-les-new").click();
  CHECK(ed.content().lessons.size() == 1 && lessons->lesson == ed.content().lessons[0].id && q(".ed-les-name") && q(".ed-les-name").value() == "My lesson 1", "New lesson: its sheet opens (%s)", q(".ed-les-name") ? q(".ed-les-name").value().c_str() : "-");
  const std::string id = lessons->lesson;
  q(".ed-les-name").value("Evening round");
  dom::Event change;
  change.type = "change";
  dom::native::dispatch(q(".ed-les-name"), change);
  CHECK(ed.content().lesson(id)->title == "Evening round" && lessonTitle(id, "en") == "Evening round", "its title typed");
  CHECK(shell->panel.querySelectorAll(".ed-les-step").size() == 2, "two steps to begin with");
  q(".ed-les-addstep[data-target=\"roundabout\"]").click();
  CHECK(ed.content().lesson(id)->targets.size() == 3 && ed.content().lesson(id)->targets[2] == "roundabout" && wordsOf(shell->panel.querySelectorAll(".ed-les-step")[2]) == "3 · Roundabout", "a step added: %s",
        shell->panel.querySelectorAll(".ed-les-step").size() > 2 ? wordsOf(shell->panel.querySelectorAll(".ed-les-step")[2]).c_str() : "-");
  shell->panel.querySelectorAll(".ed-les-step")[0].click();
  CHECK(ed.content().lesson(id)->targets.size() == 2 && ed.content().lesson(id)->targets[0] == "home", "a step taken out");
  q(".ed-les-route[data-route=\"baunatal\"]").click();
  q(".ed-les-kind[data-kind=\"exam\"]").click();
  q(".ed-les-vehicle[data-vehicle=\"bus\"]").click();
  CHECK(ed.content().lesson(id)->route == "baunatal" && ed.content().lesson(id)->kind == "exam" && ed.content().lesson(id)->vehicles == std::vector<std::string>{"bus"} && q(".ed-les-vehicle[data-vehicle=\"bus\"]").matches(".on"), "an exam route, for the bus");
  q(".ed-les-word-title").value("Abendrunde");
  dom::native::dispatch(q(".ed-les-word-title"), change);
  CHECK(lessonTitle(id, "de") == "Abendrunde" && q(".ed-les-word[data-lang=\"de\"]"), "a translation into German");
  q(".ed-les-play").click();
  CHECK(played == id, "Try it: the lesson begins");
  q(".ed-les-back").click();
  CHECK(lessons->lesson.empty() && shell->panel.querySelector(".ed-les[data-lesson=\"" + id + "\"]"), "back in the list: the lesson is listed");

  // a test place here, its kit by taps
  q(".ed-les-newplace").click();
  CHECK(ed.content().places.size() == 1 && lessons->place == ed.content().places[0].id && q(".ed-les-kit"), "New test place here: its sheet");
  const patch::TestPlaceRule p0 = ed.content().places[0];
  CHECK(std::abs(p0.x - 150) < 0.01 && std::abs(p0.z - 150) < 0.01, "where the view looks: %g %g", p0.x, p0.z);
  q(".ed-les-piece[data-piece=\"cone\"]").click();
  CHECK(lessons->tool == "cone" && shell->panel.hidden() && !shell->tool.hidden(), "a piece armed: the picture is free, the bar says what to do");
  const std::array<double, 2> at = placeToWorld(p0, 10, 4);
  CHECK(host.placeTap(at[0], 50, at[1]) && ed.content().places[0].pieces.size() == 3, "a tap: a cone");
  const std::array<double, 2> far = placeToWorld(p0, 0, 80);
  CHECK(host.placeTap(far[0], 50, far[1]) && ed.content().places[0].pieces.size() == 3 && wordsOf(shell->tool).find("not on the test place") != std::string::npos, "off the place: said so");
  shell->tool.querySelector(".ed-tool-finish").click();
  CHECK(lessons->tool.empty() && !shell->panel.hidden() && q(".ed-les-kit"), "Finish: the sheet again");
  q(".ed-les-length .ed-les-more").click();
  CHECK(ed.content().places[0].len == p0.len + 5, "longer by 5 m");
  q(".ed-les-placelesson").click();
  const patch::LessonRule* onPlace = ed.content().lesson(lessons->lesson);
  CHECK(onPlace && onPlace->kind == "place" && onPlace->yard == p0.id && q(".ed-les-yard[data-yard=\"" + p0.id + "\"]").matches(".on"), "a lesson on this test place");
  // the game's own changed from the list
  q(".ed-les-back").click();
  shell->panel.querySelector(".ed-les-own[data-own=\"motorway\"] .ed-les-change").click();
  CHECK(lessons->lesson == "motorway" && ed.content().lesson("motorway") && ed.content().lesson("motorway")->replaces == "motorway" && ed.content().lesson("motorway")->targets[0] == "motorway", "one of the game's changed: its sheet");
  q(".ed-les-back").click();
  shell->panel.querySelector(".ed-les-own[data-own=\"rbl\"] .ed-les-offered").click();
  CHECK(ed.content().lesson("rbl") && ed.content().lesson("rbl")->off && !lessonById("rbl"), "one switched off");
  lessonHooks(nullptr);
  lessons.reset();
  shell.reset();
  ui.remove();
  canvas.remove();
  edtest::forgetDevice();
}

}  // namespace

int main() {
  registry();
  editing();
  kit();
  judge();
  screen();
  if (failures) {
    std::printf("editor_lessons_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_lessons_test: ok\n");
  return 0;
}
