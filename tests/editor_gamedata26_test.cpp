// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The game's content, 2.6.0 (lane x – patch/content.h, editor/tools/content26.h, ui/editor/gamedata.h,
 * ui/editor/lessons.h; game/routeextra.h, game/lessonextra.h; docs/EDITOR.md 5.8, as built 2.6.0):
 *
 *  - a station's price as an offset ("3 ct above"): written by the sheet's +1, read by svc::priceAt – the one
 *    function the pump, the price sign and the big map ask – on top of the typical price; a set price still holds
 *    before it;
 *  - what a station sells: the sheet's switches, read back by svc::sellsAt (what the pump and the price sign show);
 *  - a route's description, "exam route" and its name in another language: in the record, and what the game's menu
 *    reads (routeNameOf in that language, routeKindOf);
 *  - a lesson's pass conditions: the fault kinds that fail it and how many faults it allows – in the record and in
 *    what the game asks (lessonPassOf);
 *  - every record read back the same.
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/content26.h"
#include "editor_townmap.h"
#include "game/lessonextra.h"
#include "game/routeextra.h"
#include "game/testplace.h"
#include "patch/content.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/editor/gamedata.h"
#include "ui/editor/lessons.h"
#include "ui/editor/texts.h"
#include "world/fixedprices.h"
#include "world/services.h"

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

std::string en(const std::string& key, const TrParams& params) { return text(key, "en", params); }

void records() {
  std::printf("  the records\n");
  patch::FuelPriceRule p;
  p.osm = "n1";
  p.x = 10;
  p.z = 20;
  p.off["e5"] = 0.03;
  p.sells = {"e5", "diesel"};
  const patch::Op po = patch::priceOp("a", p);
  CHECK(po.v.at("off").at("e5").asNum() == 0.03 && po.v.at("sells").array.size() == 2, "the price record: offset, what it sells");
  patch::RouteRule r;
  r.id = "my-route";
  r.kind = "exam";
  r.desc = "Rund um den Markt";
  r.words["fr"] = {"Autour du marché", "Un tour"};
  r.points = {{0, 0, "street"}, {100, 0, "street"}};
  const patch::Op ro = patch::routeOp("b", r);
  CHECK(ro.v.at("kind").asStr() == "exam" && ro.v.at("words").at("fr").at("name").asStr() == "Autour du marché", "the route record: kind, other languages");
  patch::LessonRule l;
  l.id = "u-abc";
  l.kind = "route";
  l.targets = {"rbl", "home"};
  l.fails = {"redLight", "nonsense"};
  l.most = 3;
  const patch::Op lo = patch::lessonOp("c", l);
  patch::LessonRule back;
  CHECK(patch::lessonOf(lo.v, back) && back.fails == std::vector<std::string>{"redLight"} && back.most == 3, "the lesson record: what fails it (a kind there is not is left out), how many faults");
  patch::LessonRule none;
  CHECK(patch::lessonOf(patch::lessonOp("d", [] {
                          patch::LessonRule x;
                          x.id = "u-def";
                          x.targets = {"rbl"};
                          return x;
                        }())
                            .v,
                        none) &&
            none.fails.empty() && none.most == -1,
        "without them: as the game judges");
}

void prices() {
  std::printf("  a station's offset and what it sells\n");
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  svc::fixedPriceHook() = [&ed](const std::string& osm, double x, double z, const std::string& fuel) { return ed.content().price(osm, x, z, fuel); };
  svc::priceOffsetHook() = [&ed](const std::string& osm, double x, double z, const std::string& fuel) { return ed.content().offset(osm, x, z, fuel); };
  svc::stationSellsHook() = [&ed](const std::string& osm, double x, double z) { return ed.content().sells(osm, x, z); };
  const double typical = [] {
    const auto keep = svc::priceOffsetHook();
    svc::priceOffsetHook() = nullptr;
    const double v = svc::priceAt("n42", 50.0, 50.0, "e5");
    svc::priceOffsetHook() = keep;
    return v;
  }();
  StationInfo station;
  station.osm = "n42";
  station.name = "Tanke";
  station.x = 50;
  station.z = 50;
  GameDataHost h;
  h.editor = &ed;
  h.t = en;
  h.stations = [&] {
    StationInfo s = station;
    s.fuels = svc::sellsAt(s.osm, s.x, s.z, {"e10", "e5", "diesel"});
    return std::vector<StationInfo>{s};
  };
  h.fuelName = [](const std::string& f) { return f; };
  h.price = [](const StationInfo& s, const std::string& fuel) { return svc::priceAt(s.osm, s.x, s.z, fuel); };
  h.number = [](double v, int digits) { return toFixed(v, digits); };
  h.allFuels = [] { return std::vector<std::string>{"e10", "e5", "diesel", "lpg"}; };
  GameDataPanel ui(h);
  ui.station = "n42";
  const auto sheet = [&] {
    El into = dom::el("div");
    ui.pricesPanel(into);
    return into;
  };
  El into = sheet();
  El more;
  for (const El& r : into.querySelectorAll(".ed-price-off"))
    if (r.dataset("fuel") == "e5") more = r.querySelector(".ed-price-off-more");
  CHECK(more && into.querySelectorAll(".ed-price-off").size() == 3, "a row of offset per fuel it sells");
  if (more) more.click();
  for (int i = 0; i < 2; i++) {
    into = sheet();
    for (const El& r : into.querySelectorAll(".ed-price-off"))
      if (r.dataset("fuel") == "e5") r.querySelector(".ed-price-off-more").click();
  }
  CHECK(std::abs(ed.content().offset("n42", 50, 50, "e5") - 0.03) < 1e-9, "three taps: 3 ct above (%g)", ed.content().offset("n42", 50, 50, "e5"));
  CHECK(std::abs(svc::priceAt("n42", 50.0, 50.0, "e5") - (typical + 0.03)) < 1e-6 && std::abs(svc::priceAt("n42", 50.0, 50.0, "diesel") - [] {
          const auto keep = svc::priceOffsetHook();
          svc::priceOffsetHook() = nullptr;
          const double v = svc::priceAt("n42", 50.0, 50.0, "diesel");
          svc::priceOffsetHook() = keep;
          return v;
        }()) < 1e-9,
        "what the pump and the sign ask: the typical price and 3 ct (%g / %g), diesel as before", svc::priceAt("n42", 50.0, 50.0, "e5"), typical);
  CHECK(ed.setFuelPrice("n42", 50, 50, "e5", 1.5) && svc::priceAt("n42", 50.0, 50.0, "e5") == 1.5, "a set price holds before the offset");
  CHECK(ed.setFuelPrice("n42", 50, 50, "e5", std::nullopt) && std::abs(svc::priceAt("n42", 50.0, 50.0, "e5") - (typical + 0.03)) < 1e-6, "as usual again: the offset is kept");
  // what it sells
  into = sheet();
  for (const El& b : into.querySelectorAll(".ed-price-sell"))
    if (b.dataset("fuel") == "lpg") b.click();
  CHECK(ed.content().sells("n42", 50, 50) && ed.content().sells("n42", 50, 50)->size() == 4 && svc::sellsAt("n42", 50, 50, {"e10"}).size() == 4, "LPG added: it sells four fuels now");
  into = sheet();
  for (const El& b : into.querySelectorAll(".ed-price-sell"))
    if (b.dataset("fuel") == "e10") b.click();
  const std::vector<std::string> now = svc::sellsAt("n42", 50, 50, {"e10"});
  CHECK(now.size() == 3 && std::find(now.begin(), now.end(), "e10") == now.end(), "E10 taken out");
  into = sheet();
  CHECK(into.querySelectorAll(".ed-price-off").size() == 3, "the sheet has a row per fuel it sells now");
  El usual = into.querySelector(".ed-price-sells-usual");
  if (usual) usual.click();
  CHECK(usual && !ed.content().sells("n42", 50, 50) && svc::sellsAt("n42", 50, 50, {"e10"}) == std::vector<std::string>{"e10"}, "as the map says again");
  CHECK(ed.undo() && ed.content().sells("n42", 50, 50), "undone");
  svc::fixedPriceHook() = nullptr;
  svc::priceOffsetHook() = nullptr;
  svc::stationSellsHook() = nullptr;
  edtest::forgetDevice();
}

void routes() {
  std::printf("  a route's description, kind and other languages\n");
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  patch::RouteRule r;
  r.name = "Runde";
  r.points = {{0, 0, "street"}, {200, 0, "street"}};
  CHECK(ed.putRoute(r) && ed.content().routes.size() == 1, "a route");
  GameDataHost h;
  h.editor = &ed;
  h.t = en;
  h.languages = [] { return std::vector<std::pair<std::string, std::string>>{{"de", "Deutsch"}, {"fr", "Français"}}; };
  GameDataPanel ui(h);
  const auto panel = [&] {
    El into = dom::el("div");
    ui.routesPanel(into);
    return into;
  };
  const auto type = [](const El& field, const std::string& words) {
    field.value(words);
    dom::Event e;
    e.type = "change";
    dom::native::dispatch(field, e);
  };
  El into = panel();
  CHECK(into.querySelector(".ed-route-desc") && into.querySelector(".ed-route-exam") && into.querySelector(".ed-route-lang"), "its card: a description, \"Exam route\", another language");
  type(into.querySelector(".ed-route-desc"), "Rund um den Markt");
  into = panel();
  into.querySelector(".ed-route-exam").click();
  into = panel();
  into.querySelector(".ed-route-lang-next").click();
  into = panel();
  type(into.querySelector(".ed-route-word-name"), "Autour du marché");
  const patch::RouteRule& now = ed.content().routes.back();
  CHECK(now.desc == "Rund um den Markt" && now.kind == "exam" && now.words.count("fr") && now.words.at("fr").first == "Autour du marché" && now.name == "Runde", "in the record");
  // what the game reads (as game_editor.cpp's hook hands it the patches' routes)
  CustomRoutes custom;
  custom.version = 1;
  CustomRoute c;
  c.preset.id = now.id;
  for (const patch::RoutePlace& p : now.points) c.preset.points.push_back(RoutePoint{.x = p.x, .z = p.z, .road = p.road});
  c.name = now.name;
  c.desc = now.desc;
  c.kind = now.kind;
  for (const auto& [lang, w] : now.words) c.words[lang] = w;
  custom.list.push_back(c);
  customRoutesHook() = [&custom] { return &custom; };
  CHECK(routeNameOf(now.id, "fr") && *routeNameOf(now.id, "fr") == "Autour du marché" && routeNameOf(now.id, "de") && *routeNameOf(now.id, "de") == "Runde" && routeKindOf(now.id) == "exam",
        "the menu: its name in French, in German its own; an exam route");
  customRoutesHook() = nullptr;
  edtest::forgetDevice();
}

void lessons() {
  std::printf("  a lesson's pass conditions\n");
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  patch::LessonRule l = patch::newLesson("u-passtest", "Streng");
  CHECK(ed.putLesson(l) && !ed.content().lessons.empty(), "a lesson");
  LessonsHost h;
  h.editor = &ed;
  h.t = en;
  h.faultName = [](const std::string& id) { return "fault " + id; };
  LessonsUi ui(h);
  ui.lesson = ed.content().lessons.back().id;
  const auto panel = [&] {
    El into = dom::el("div");
    ui.panel(into);
    return into;
  };
  El into = panel();
  CHECK(into.querySelectorAll(".ed-les-fail").size() == patch::LESSON_FAULTS.size() && into.querySelector(".ed-les-most"), "its sheet: the fault kinds, how many faults");
  for (const El& b : into.querySelectorAll(".ed-les-fail"))
    if (b.dataset("fault") == "redLight") b.click();
  into = panel();
  into.querySelector(".ed-les-most-more").click();
  into = panel();
  into.querySelector(".ed-les-most-more").click();
  const patch::LessonRule& now = ed.content().lessons.back();
  CHECK(now.fails == std::vector<std::string>{"redLight"} && now.most == 1, "in the record: red light fails it, one fault allowed (%d)", now.most);
  // what the game asks (as game_editor.cpp's hook hands it the patches' lessons)
  CustomLessons custom;
  custom.version = 1;
  custom.list.push_back(gameLessonOf(now));
  customLessonsHook() = [&custom] { return &custom; };
  const CustomLesson* pass = lessonPassOf(now.id);
  CHECK(pass && pass->fails == std::vector<std::string>{"redLight"} && pass->most == 1, "the game knows them");
  customLessonsHook() = nullptr;
  edtest::forgetDevice();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  records();
  prices();
  routes();
  lessons();
  if (failures) {
    std::printf("editor_gamedata26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_gamedata26_test: ok\n");
  return 0;
}
