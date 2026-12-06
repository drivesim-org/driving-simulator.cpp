// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2.2's playtest (issue #6), items 2, 3, 5 and 8 – the parts that need no map (the game's part with the real map:
 * game_playtest6b_test).  None of them is in 1.7.7.
 *
 *   2  The score ("Faults: 25 · Fault points: 108") in the HUD and in the pause panel: on hover – with a finger after a
 *      first tap – it says how long the drive has taken so far, and that a click plays the replay; a click (with a
 *      finger: the second tap) plays it.
 *   3  Watching something, the camera goes through the game's own modes – the seat, behind, the free camera – with the
 *      camera key, and with a button of the watch bar (44 px) that shows the mode.
 *   5  Watching somebody on foot: their own eyes are the "seat"; when they are freed the watching says they are gone
 *      (and does not take somebody else).
 *   8  The card of a road sign has a button to the big map where the sign stands (only where the place is known).
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "game/pointwatch.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/hud.h"
#include "ui/signinfo.h"
#include "world/world.h"

using namespace fs;

namespace {

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string css() {
  std::ifstream f("web/css/style.css");
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

}  // namespace

int main() {
  const std::string style = css();

  // ---- item 2: the score
  {
    assert(Hud::driveTimeText(0) == "0:00");
    assert(Hud::driveTimeText(754.9) == "12:34");
    assert(Hud::driveTimeText(3725) == "1:02:05");
    assert(Hud::driveTimeText(-3) == "0:00");

    WorldJson json;
    json.version = 1;
    json.meta.name = "Baunatal";
    json.meta.minX = -500;
    json.meta.minZ = -500;
    json.meta.maxX = 500;
    json.meta.maxZ = 500;
    json.meta.tileSize = 500;
    World world(std::move(json));
    Settings settings;
    settings.lang = "en";
    const dom::El root = dom::el("div");
    dom::body().append(root);
    Hud hud(root, settings, world);
    const dom::El canvas = dom::el("canvas");
    root.append(canvas);
    Input input(canvas, settings);
    hud.attachInput(input);
    hud.setHudVisible(true);
    const dom::El score = root.querySelector(".hud .score");
    assert(score && score.get("tagName") == "BUTTON");
    // (the HUD lets taps through to the picture – the score takes them)
    assert(has(style, ".hud .score { pointer-events: auto;"));

    int replays = 0;
    HudState s;
    s.speedKmh = 30;
    s.gear = "3";
    s.faults = 25;
    s.points = 108;
    s.driveSecs = 754;
    hud.update(s, 1);
    const dom::El more = score.querySelector(".score-more");
    assert(more);
    // (nothing recorded yet: the time, no replay; a click does nothing)
    // (the numbers in bold: <b>25</b>)
    const std::string now = score.querySelector(".score-now").get("innerHTML");
    std::fprintf(stderr, "score: \"%s\"\n", now.c_str());
    assert(has(now, "Faults") && has(now, "<b>25</b>") && has(now, "<b>108</b>"));
    assert(dom::native::text(more) == tr("score.time", "en", {{"time", "12:34"}}));
    score.click();
    assert(replays == 0);
    // a replay to watch: said, and a click plays it (keys and a mouse: at once)
    hud.onScoreReplay = [&replays] { replays++; };
    s.driveSecs = 755;
    hud.update(s, 2);
    std::fprintf(stderr, "score: \"%s\" – title \"%s\"\n", dom::native::text(more).c_str(), score.get("title").c_str());
    assert(has(dom::native::text(more), "12:35") && has(dom::native::text(more), tr("score.replay", "en")));
    assert(score.get("title") == dom::native::text(more));
    score.click();
    assert(replays == 1);
    // with a finger: the first tap shows the line (the hover a finger has not), the second plays the replay
    input.mode = "touch";
    hud.setInputMode("touch");
    hud.update(s, 3);
    assert(has(dom::native::text(more), tr("score.replayTap", "en")));
    score.click();
    assert(replays == 1 && score.hasClass("open"));
    score.click();
    assert(replays == 2 && !score.hasClass("open"));

    // the pause panel's score: the same
    input.mode = "keys";
    hud.setInputMode("keys");
    hud.update(s, 4);
    hud.onReplay = [&replays] { replays += 10; };
    hud.showPause();
    const dom::El ps = root.querySelector(".pause-score");
    assert(ps && ps.get("tagName") == "BUTTON");
    assert(has(dom::native::text(ps), "Faults: 25") && has(dom::native::text(ps), "12:35") && has(dom::native::text(ps), tr("score.replay", "en")));
    ps.click();
    assert(replays == 12);
    hud.setInputMode("touch");
    hud.showPause();
    const dom::El ps2 = root.querySelector(".pause-score");
    ps2.click();
    assert(replays == 12 && ps2.hasClass("open"));
    ps2.click();
    assert(replays == 22);
    // (a finger's target: 44 px high)
    assert(has(style, "button.pause-score {") && has(style, "min-height: 44px; text-align: start; cursor: pointer; display: grid;"));
    hud.hideOverlay();
  }

  // ---- items 3 and 5: the camera's modes while watching, somebody on foot
  {
    const dom::El hudEl = dom::el("div", "hud");
    dom::body().append(hudEl);
    int nextAsked = 0;
    bool there = true;
    WatchAt where{.x = 100, .y = 2, .z = -50, .yaw = 0.5};
    WatchTarget person;
    person.title = tr("watchPerson", "en");
    person.length = 0.5;
    person.seat = WatchSeat{.fwd = 0.22, .up = 1.62, .left = 0};
    person.get = [&]() -> std::optional<WatchAt> { return there ? std::optional<WatchAt>(where) : std::nullopt; };
    PointWatchHost host;
    host.hud = [hudEl] { return hudEl; };
    host.ui = dom::body();
    host.t = [](const std::string& k, const TrParams& p) { return tr(k, "en", p); };
    host.backText = [] { return tr("watchBack", "en"); };
    host.goneText = [] { return tr("watchPersonGone", "en"); };
    host.ground = [](double, double) { return 2.0; };
    host.back = [] {};
    PointWatcher* self = nullptr;
    host.nextView = [&nextAsked, &self] {
      nextAsked++;
      self->nextView();
    };
    PointWatcher w(person, host);
    self = &w;
    // the game's order: behind → free → the seat (their eyes) → behind
    assert(w.view == "chase");
    Controls c;
    c.lookZoom = 7;
    // the bar's camera button: the mode now, a finger's size, and a tap is the camera key
    dom::El cam = hudEl.querySelector(".watchbar .wb-cam");
    assert(cam && has(cam.get("title"), tr("viewChase", "en")));
    cam.click();
    assert(nextAsked == 1 && w.view == "free");
    w.step(0.016, c);
    cam = hudEl.querySelector(".watchbar .wb-cam");
    assert(has(cam.get("title"), tr("viewFree", "en")));
    assert(w.nextView() == "cockpit");
    w.step(0.016, c);
    assert(has(hudEl.querySelector(".watchbar .wb-cam").get("title"), tr("viewCockpit", "en")));
    // through their eyes: at the head, a little in front of the face, looking the way they walk
    Camera camera;
    w.camera(camera, c, 0.016);
    camera.updateMatrixWorld(true);
    const double fx = -std::sin(where.yaw), fz = -std::cos(where.yaw);
    std::fprintf(stderr, "eyes at (%.2f, %.2f, %.2f)\n", camera.position.x, camera.position.y, camera.position.z);
    assert(std::abs(camera.position.x - (where.x + fx * 0.22)) < 1e-9 && std::abs(camera.position.y - (where.y + 1.62)) < 1e-9 &&
           std::abs(camera.position.z - (where.z + fz * 0.22)) < 1e-9);
    Vector3 dir;
    camera.getWorldDirection(dir);
    assert(dir.x * fx + dir.z * fz > 0.99);
    assert(w.nextView() == "chase");
    // behind them: from close by (a person is small), looking at them
    w.camera(camera, c, 0.016);
    const double d = std::hypot(camera.position.x - where.x, camera.position.z - where.z);
    std::fprintf(stderr, "behind: %.1f m away\n", d);
    assert(d > 2 && d < 8);
    // freed (gone home, or their part of the world went): gone – said in the bar, the camera stays where it was
    there = false;
    w.step(0.016, c);
    assert(w.gone());
    assert(has(dom::native::text(hudEl.querySelector(".watchbar")), tr("watchPersonGone", "en")));
    assert(w.at.x == where.x && w.at.z == where.z);
    w.dispose();

    // something without a seat (a site of roadworks): behind ↔ free
    WatchTarget site;
    site.title = "Roadworks";
    site.length = 24;
    site.get = [&]() -> std::optional<WatchAt> { return where; };
    host.nextView = [] {};
    PointWatcher s2(site, host);
    assert(s2.nextView() == "free" && s2.nextView() == "chase" && s2.nextView() == "free");
    s2.dispose();
    // (the button: 44 px)
    assert(has(style, ".hud > .watchbar .btn.wb-cam {") && has(style, "min-width: 44px; min-height: 44px;"));
  }

  // ---- item 8: the sign's card leads to the big map
  {
    const dom::El parent = dom::el("div", "hud");
    dom::body().append(parent);
    SignInfoCard card(parent, nullptr);
    const auto t = [](const std::string& key, const TrParams& vars) { return tr(key, "en", vars); };
    const SignInfoText info = signInfoText("205", "Give way", t);
    // (where the sign stands is not known: no button)
    card.show(info, "Close", 1000);
    assert(card.shown() && !card.node.querySelector(".sign-info-map"));
    card.hide();
    int asked = 0;
    card.show(info, "Close", 2000, [&asked] { asked++; }, tr("signInfo.onMap", "en"));
    const dom::El go = card.node.querySelector(".sign-info-map");
    assert(go && has(dom::native::text(go), tr("signInfo.onMap", "en")));
    go.click();
    assert(asked == 1 && !card.shown());
    assert(has(style, ".hud .sign-info .sign-info-map {") && has(style, "min-height: 44px;"));
  }

  // the texts are there (built in: English and German – i18n_test checks every language)
  for (const char* lang : {"en", "de"})
    for (const char* key : {"score.time", "score.replay", "score.replayTap", "watchPerson", "watchPersonGone", "watchPersonHere", "signInfo.onMap"}) {
      const std::string text = tr(key, lang);
      assert(!text.empty() && text != key);
    }

  std::printf("playtest6b_test: ok\n");
  return 0;
}
