// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2.0 (issue #3 item 9): a road sign of the HUD tapped says what it means (2.1.3, issue #2 item 10) – in the
 * browser, too.  The HUD lets the fingers through to the picture (style.css: `.hud > * { pointer-events: none }`,
 * inherited by the signs); a sign takes a tap only with the classes `signtap` and `has-sign`
 * (`.hud .signtap.has-sign { pointer-events: auto }`).  2.1.3's roundel of the speed limit lost `signtap` on every
 * frame (its class name is written anew with "none"/"over"), so a tap on it went through to the picture: nothing
 * happened.  game_menus_test only called the HUD's handler, never through the element.
 *
 * Here, frame after frame, on a phone and with keys: the roundel, the zone sign and the sign of the right of way keep
 * both classes while they show a sign, a click on each asks for its card, and the stylesheet still has the rule.
 * Not in 1.7.7 (its HUD signs take no taps).
 */
#include <cassert>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "input/input.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/hud.h"
#include "world/world.h"

using namespace fs;

namespace {

HudState drive(double limit, int zone, bool junction) {
  HudState s;
  s.speedKmh = 38;
  s.gear = "3";
  s.navText = "Kirchbaunaer Straße";
  s.showDash = true;
  s.limit = limit;
  s.zone = zone;
  if (junction) {
    RuleContext::Junction j;
    j.dist = 60;
    j.role = ROLE_YIELD;
    s.junction = j;
  }
  return s;
}

/** takes a tap in the browser: both classes of the stylesheet's rule, and shown */
bool tappable(const dom::El& e) {
  const bool ok = e.hasClass("signtap") && e.hasClass("has-sign") && e.style("display") != "none" && !e.hidden();
  if (!ok) std::fprintf(stderr, "not tappable: class \"%s\", display \"%s\", hidden %d\n", e.className().c_str(), e.style("display").c_str(), e.hidden() ? 1 : 0);
  return ok;
}

}  // namespace

int main() {
  // the stylesheet: the HUD lets taps through, a sign with both classes takes them
  {
    std::ifstream f("web/css/style.css");
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string css = ss.str();
    assert(css.find(".hud > * { pointer-events: none; }") != std::string::npos);
    assert(css.find(".hud .signtap.has-sign { pointer-events: auto;") != std::string::npos);
  }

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
  settings.hudRules = true;
  const dom::El root = dom::el("div");
  dom::body().append(root);
  Hud hud(root, settings, world);
  const dom::El canvas = dom::el("canvas");
  root.append(canvas);
  Input input(canvas, settings);
  hud.attachInput(input);
  hud.setHudVisible(true);
  std::vector<std::string> asked;
  hud.onSignInfo = [&asked](const std::string& code) { asked.push_back(code); };
  const dom::El roundel = root.querySelector(".hud .assist .roundel");
  const dom::El zone = root.querySelector(".hud .assist .zone");
  const dom::El prio = root.querySelector(".hud .assist .prio");
  assert(roundel && zone && prio);

  for (const char* mode : {"keys", "touch"}) {
    input.mode = mode;
    hud.setInputMode(mode);
    double now = 1;
    // a few frames: the roundel is written anew on each (too fast: "over"; no limit: "none")
    for (const double kmh : {38.0, 70.0, 38.0}) {
      HudState s = drive(50, 30, true);
      s.speedKmh = kmh;
      hud.update(s, now += 0.6);
      std::fprintf(stderr, "%s, %.0f km/h: roundel \"%s\", zone \"%s\", prio \"%s\"\n", mode, kmh, roundel.className().c_str(), zone.className().c_str(), prio.className().c_str());
      assert(tappable(roundel));
      assert(tappable(zone));
      assert(tappable(prio));
    }
    asked.clear();
    roundel.click();
    zone.click();
    prio.click();
    assert(asked.size() == 3);
    assert(asked[0] == *hud.limitSign && asked[1] == *hud.zoneSign && asked[2] == *hud.prioSign);
    // no limit on the road (the roundel says so): its sign is there all the same
    hud.update(drive(0, 0, false), now += 0.6);
    std::fprintf(stderr, "%s, no limit: roundel \"%s\"\n", mode, roundel.className().c_str());
    if (hud.limitSign) assert(tappable(roundel));
    else assert(!roundel.hasClass("has-sign"));
    assert(!prio.hasClass("has-sign"));
  }

  std::printf("hudsigntap_test: ok\n");
  return 0;
}
