// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor's signs (slice S1 – docs/EDITOR.md 5.6), on the small map of editor_things.h:
 *
 *  - the signs the game adds itself (signs.json.gz): a plate edit on a post whose plates the game
 *    replaces holds (it was overridden when the tile was loaded), and a post the game adds can be
 *    selected, changed, taken away – also after the next start;
 *  - the catalogue: the 159 graphics and the signs the game draws, in groups, searched by number
 *    and by name; shields and boards with words of one's own are drawn;
 *  - a post's plates: one more, another one, their order, one less, the last one (the post goes),
 *    a back side – in the tile's list, in the picture (one pole, plates both ways), undone;
 *  - the rule a sign stands for: offered for the road it faces, and when taken the road in the
 *    world has it at once (the lanes follow);
 *  - the small things beside the road (a mirror …) and a parked car as things of the editor;
 *  - the screen: the plates as cards, the catalogue with its groups and its search, a sign that
 *    asks for words, the back side, the rule's button.
 */
#include <filesystem>
#include <fstream>

#include "editor/pick.h"
#include "editor/schema.h"
#include "editor/tools/object.h"
#include "editor/tools/sign.h"
#include "editor_things.h"
#include "engine/engine.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "render/props.h"
#include "render/signart.h"
#include "render/signs.h"
#include "ui/editor/shell.h"
#include "ui/editor/signs.h"
#include "ui/editor/texts.h"
#include "world/extrasigns.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

Json manifest() {
  std::ifstream in("web/signs/manifest.json");
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  Json j;
  Json::parse(text, j);
  return j;
}

/** what the game adds to the western tile: other plates for its speed limit, and a town's sign beside the street */
std::shared_ptr<ExtraSigns> extraSigns() {
  ExtraSignsJson json;
  json.v = 1;
  json.map = BUILD;
  ExtraPost night;
  night.x = 100.2;
  night.y = 50;
  night.z = 100.1;
  night.s = {"274-30", "1040-30:22:00-06:00"};
  night.h = 2.2;
  night.r = 1;
  ExtraPost town;
  town.x = 170;
  town.y = 50;
  town.z = 296;
  town.yaw = HALF_PI;
  town.s = {"310:Baunatal"};
  town.h = 1.8;
  json.tiles = {{tileKey(IX, IZ), {night, town}}};
  return std::make_shared<ExtraSigns>(json);
}

std::shared_ptr<patch::PatchSet> setWithExtras() {
  auto set = std::make_shared<patch::PatchSet>();
  const std::shared_ptr<ExtraSigns> extra = extraSigns();
  set->gameSigns = [extra](const std::string& key, std::vector<SignPost>& posts) { extra->mergeInto(key, posts); };
  return set;
}

const SignPost* postAt(LoadedTile& t, double x, double z) {
  for (const SignPost& s : t.header.signs)
    if (std::abs(s.x - x) < 0.5 && std::abs(s.z - z) < 0.5) return &s;
  return nullptr;
}

void gameSigns() {
  forgetDevice();
  patch::PatchStore store;
  {
    Place p(setWithExtras());
    Editor ed(p.host(&store));
    // the tile's speed limit has the plates the game gives it; the town's sign is there
    const SignPost* limit = postAt(p.west(), 100, 100);
    const SignPost* town = postAt(p.west(), 170, 296);
    CHECK(p.west().header.signs.size() == 3 && limit && limit->s.size() == 2 && limit->s[0] == "274-30" && limit->ed == 0, "the game's plates on the tile's post");
    CHECK(town && town->ed == ED_EXTRA_SIGN + 1 && town->s[0] == "310:Baunatal", "the game's own post, with its number");
    // a plate edit on the post the game replaces: it holds
    CHECK(ed.tap(above(100.1, 100.1), DOWN) && ed.selected->kind == "sign" && ed.selected->label == "274-30", "the post with the game's plates is selected");
    CHECK(ed.set("s", plates({"274-70"})), "its plates changed");
    limit = postAt(p.west(), 100, 100);
    CHECK(limit && limit->s.size() == 1 && limit->s[0] == "274-70", "the edit holds: %s", limit && !limit->s.empty() ? limit->s[0].c_str() : "?");
    CHECK(p.set->count(patch::OpState::Applied) == 1 && p.set->count(patch::OpState::Conflict) == 0, "applied, no conflict: %s", p.set->reportText().c_str());
    // the game's own post: selected, changed, taken away, brought back
    CHECK(ed.tap(above(170, 296.1), DOWN) && ed.selected->kind == "sign" && ed.selected->editable() && ed.selected->ref.n == ED_EXTRA_SIGN + 1, "the game's post can be changed");
    CHECK(ed.set("h", Json(2.5)) && postAt(p.west(), 170, 296)->h == 2.5, "its height");
    CHECK(signAddPlate(ed, "1053-36") && postAt(p.west(), 170, 296)->s.size() == 2, "a plate under it");
    CHECK(ed.remove() && !postAt(p.west(), 170, 296) && p.west().header.signs.size() == 2, "taken away");
    CHECK(ed.undo() && postAt(p.west(), 170, 296) && postAt(p.west(), 170, 296)->s.size() == 2, "and back");
    CHECK(ed.finish("signs").has_value() && store.list.size() == 1, "Done");
  }
  // the next start: the game adds its posts again, the patch changes them again
  {
    auto set = setWithExtras();
    store.addTo(*set, "");
    Place p(set);
    const SignPost* limit = postAt(p.west(), 100, 100);
    const SignPost* town = postAt(p.west(), 170, 296);
    CHECK(limit && limit->s.size() == 1 && limit->s[0] == "274-70", "the next start: the tile's post keeps the edit");
    CHECK(town && town->h == 2.5 && town->s.size() == 2 && town->s[1] == "1053-36", "… and the game's post too");
    CHECK(set->count(patch::OpState::Orphaned) == 0 && set->count(patch::OpState::Conflict) == 0, "nothing orphaned: %s", set->reportText().c_str());
  }
  // standing on the ground: only the game's posts are moved
  {
    std::vector<SignPost> posts(2);
    posts[0].y = 50;
    posts[0].ed = 0;
    posts[1].y = 50;
    posts[1].ed = ED_EXTRA_SIGN;
    ExtraSigns::stand(posts, [](double, double, double) { return 50.15; });
    CHECK(posts[0].y == 50 && posts[1].y == 50.15, "the game's post stands on the pavement");
  }
}

void catalogue() {
  const Json m = manifest();
  if (!m.isObject()) {
    std::printf("  (no web/signs here: the catalogue is not looked at)\n");
    return;
  }
  const SignCatalogue cat(m);
  size_t pictures = 0;
  for (const SignEntry& e : cat.entries) pictures += e.picture ? 1 : 0;
  CHECK(pictures == 159 && cat.entries.size() > 300, "%zu signs, %zu with a graphic", cat.entries.size(), pictures);
  for (const SignGroup& g : signGroups()) CHECK(!cat.search("", g.id).empty() && text(g.label, "en") != g.label, "the group %s", g.id.c_str());
  const SignEntry* give = cat.find("205");
  CHECK(give && give->picture && give->group == "priority" && give->title.find("Vorfahrt") != std::string::npos && give->value == SignValue::None, "205");
  CHECK(cat.find("274-30") && cat.find("274-30")->group == "ban" && cat.find("101")->group == "danger" && cat.find("1020-30")->group == "plates" && cat.find("237")->group == "mandatory", "the groups");
  const SignEntry* shield = cat.find("405:49");
  CHECK(shield && shield->code == "405" && shield->value == SignValue::Text && shield->group == "guide" && !shield->picture && cat.title("405:49") == "Autobahnnummer: 49", "a shield: %s", cat.title("405:49").c_str());
  CHECK(cat.find("1040-30")->value == SignValue::Time && !cat.find("1040-30")->values.empty() && cat.find("262")->value == SignValue::Number && cat.find("310")->value == SignValue::Text, "what a plate shows");
  // searching: by number (those that begin with it first), by words of the name, in a group
  std::vector<const SignEntry*> found = cat.search("274");
  CHECK(found.size() >= 12 && found[0]->code.rfind("274", 0) == 0, "by number: %zu", found.size());
  found = cat.search("vorfahrt");
  bool has205 = false, has306 = false;
  for (const SignEntry* e : found) {
    has205 = has205 || e->code == "205";
    has306 = has306 || e->code == "306";
  }
  CHECK(has205 && has306, "by name");
  CHECK(cat.search("vorfahrt", "danger").size() < found.size() && cat.search("zzzz").empty() && cat.search("", "").size() == cat.entries.size(), "in a group; nothing; everything");
  CHECK(signCode("405", " 49 ") == "405:49" && signCode("430-20:x", "Kassel|12 km") == "430-20:Kassel|12 km" && signCode("205", "") == "205" && signPictureUrl("274-30:x") == "signs/svg/274-30.svg", "codes");
  // every sign without a graphic is one the game draws; the shields and boards have a plate
  const Canvas canvas(128, 128);
  const Ctx2D g = canvas.getContext2D();
  for (const SignEntry& e : cat.entries) {
    if (e.picture || e.code == "310" || e.code == "311") continue;
    CHECK(artAspect(e.code).has_value(), "%s has neither a graphic nor a drawing", e.code.c_str());
  }
  for (const char* code : {"401:7", "405:49", "406:12", "410:45", "437:Schulstraße", "385:Fulda", "448:Kassel-Süd|1000 m", "415-20:Kassel|12 km", "418-10:Baunatal", "419-20:Altenritte", "430-10:A 49", "432-20:Zentrum"})
    CHECK(g && drawSignArt(g, code, 4, 4, 120, 60) && artAspect(code).has_value(), "%s is drawn", code);
  CHECK(signSize("430-20:Kassel", 3.6, false).first == 1.5 && signSize("405:49", 1.45, false).first == 0.6, "their sizes");
}

void platesAndRules() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const auto give = [&]() -> const SignPost* { return postAt(p.west(), 150, 296); };
  CHECK(ed.tap(above(150, 296.1), DOWN) && ed.selected->kind == "sign" && ed.selected->label == "205", "the give-way sign");
  CHECK(!signRuleOffer(ed), "it stands for no rule the road keeps");
  // --- its plates ---
  CHECK(signAddPlate(ed, "1004-30:100") && give()->s.size() == 2 && give()->s[1] == "1004-30:100", "a plate under it");
  CHECK(signAddPlate(ed, "101", 0) && give()->s[0] == "101" && give()->s[1] == "205", "one above it");
  CHECK(signMovePlate(ed, 0, 1) && give()->s[0] == "205" && give()->s[1] == "101" && !signMovePlate(ed, 0, -1) && !signMovePlate(ed, 2, 1), "moved down; no further than the ends");
  CHECK(signReplacePlate(ed, 1, "274-30") && give()->s[1] == "274-30" && !signReplacePlate(ed, 1, "274-30") && !signReplacePlate(ed, 7, "101"), "replaced");
  CHECK(signPlates(ed) == (std::vector<std::string>{"205", "274-30", "1004-30:100"}), "the plates as the editor says them");
  // --- a back side ---
  CHECK(!signIsTwoSided(ed) && signTwoSided(ed, true) && signIsTwoSided(ed) && give()->b && give()->b->size() == 3, "two sides: the back as the front");
  CHECK(signReplacePlate(ed, 0, "206", true) && signRemovePlate(ed, 2, true) && signRemovePlate(ed, 1, true) && *give()->b == std::vector<std::string>{"206"}, "the back changed by itself");
  CHECK(give()->s.size() == 3 && ed.selected->record.at("b").isArray(), "the front is as it was");
  {
    // in the picture: one pole, three plates one way and one the other way (each with its bare back outside the pole)
    SignRenderer signs("signs/", 1);
    const std::shared_ptr<Group> group = signs.build({*give()}, 0, 0, 0);
    size_t poles = 0, corners = 0;
    for (const ObjectPtr& child : group->children) {
      if (child->type == ObjectType::InstancedMesh) poles += static_cast<size_t>(static_cast<InstancedMesh&>(*child).count);
      else if (child->name == "signs") corners = static_cast<Mesh&>(*child).geometry->position()->count();
    }
    CHECK(poles == 1 && corners == 4 * 8, "one pole, %zu corners", corners);
    signs.release(*group);
  }
  CHECK(signRemovePlate(ed, 0, true) && !signIsTwoSided(ed) && !give()->b, "the last plate of the back: one side again");
  CHECK(ed.undo() && give()->b && ed.redo() && !give()->b, "undone and done again");
  // --- the rule it stands for ---
  std::optional<SignRule> rule = signRuleOffer(ed);
  CHECK(rule && rule->kind == "limit" && rule->number == 30 && rule->roadName == "Schulstraße" && rule->road.n == 0 && rule->v.at("mf").number == 30 && rule->was.at("mf").number == 50 && !rule->v.has("mb"),
        "30 for who drives from a to b");
  if (rule) {
    const size_t steps = ed.session.cursor;
    CHECK(signApplyRule(ed, *rule) && ed.session.cursor == steps + 1 && ed.selected && ed.selected->kind == "sign", "the road is told; the sign stays selected");
    plat::native::wait(ed.settled());
    const Edge* road = p.map->world.edges[0];
    CHECK(road && road->maxF == 30 && road->maxB == 50, "the road in the world: %.0f / %.0f", road ? road->maxF : -1, road ? road->maxB : -1);
    CHECK(!signRuleOffer(ed), "nothing left to offer");
    CHECK(ed.undo(), "undone");
    plat::native::wait(ed.settled());
    CHECK(p.map->world.edges[0]->maxF == 50 && signRuleOffer(ed), "the road is as it was, the offer is back");
  }
  // turned round: the same sign speaks to the traffic the other way
  CHECK(ed.set("yaw", Json(-HALF_PI)), "turned round");
  rule = signRuleOffer(ed);
  CHECK(rule && rule->v.at("mb").number == 30 && !rule->v.has("mf"), "30 for who drives from b to a");
  // a zone, the built-up area
  CHECK(ed.set("s", plates({"274.1"})), "a zone's sign");
  rule = signRuleOffer(ed);
  CHECK(rule && rule->kind == "zone" && rule->v.at("z").number == 30 && rule->v.at("mf").number == 30 && rule->v.at("mb").number == 30, "zone 30");
  CHECK(ed.set("s", plates({"310:Baunatal"})), "a town's sign");
  rule = signRuleOffer(ed);
  CHECK(rule && rule->kind == "urban" && rule->v.at("f").number == EF_URBAN && rule->was.at("f").number == 0, "inside the built-up area");
  if (rule) {
    CHECK(signApplyRule(ed, *rule), "taken");
    plat::native::wait(ed.settled());
    CHECK((p.map->world.edges[0]->flags & EF_URBAN) != 0 && !signRuleOffer(ed), "the road is in town");
  }
  std::string kind;
  CHECK(signMeaning("325.1", true, &kind) && kind == "walk" && !signMeaning("205", true) && !signMeaning("101", false), "what a plate means");
  // the last plate of the front taken away: the post goes
  const size_t posts = p.west().header.signs.size();
  CHECK(signRemovePlate(ed, 0) && p.west().header.signs.size() == posts - 1 && !ed.selected, "the last plate: the post is gone");
  CHECK(ed.undo() && p.west().header.signs.size() == posts, "and back");

  // --- the small things beside the road, a parked car ---
  Json mirror = Json::makeObject();
  mirror.set("k", Json("mirror"));
  CHECK(ed.add("object", 120, 296, mirror) && ed.selected && ed.selected->kind == "object" && ed.selected->label == "mirror", "a mirror placed");
  CHECK(ed.session.steps[ed.session.cursor - 1].what == "object:mirror" && text(kindLabel("object:mirror"), "en") == "Traffic mirror", "by its name in the list of changes");
  {
    PropRenderer props;
    props.add(p.west());
    bool drawn = false;
    for (const ObjectPtr& part : p.west().group->children.back()->children) drawn = drawn || part->name == "objects:mirror";
    CHECK(drawn && propHeight("mirror") > 2 && propPost("mirror") > 0 && propPost("bench") > 0, "it is drawn, and stands in the way");
    props.remove(p.west());
  }
  CHECK(ed.set("k", Json("bench")) && ed.selected->label == "bench" && p.west().header.objects.back().k == "bench", "replaced by a bench in its place");
  CHECK(propertiesOf("object").size() == 2 && propertiesOf("object")[0].options.size() == propKinds().size() && propertiesOf("parked").size() == 3 && propertiesOf("parked")[2].options.size() == 12, "their properties");
  for (const std::string& k : propKinds()) CHECK(text("ed.object." + k, "en") != "ed.object." + k, "no text for %s", k.c_str());
  // a car parked at the kerb: selected, of another colour, taken away – its walls with it
  CHECK(p.west().data.parkedCars().size() == 2 && p.west().base && p.west().base->cars.size() == 2, "two cars are parked there");
  CHECK(ed.tap(above(200, 305), DOWN) && ed.selected->kind == "parked" && ed.selected->label == "saloon" && ed.selected->ref.k == "parked" && ed.selected->ref.n == 0, "a parked car: %s", ed.selected ? ed.selected->kind.c_str() : "nothing");
  CHECK(ed.set("colour", Json(8)) && p.west().data.parkedCars()[0].colour == 8, "red now");
  std::vector<float> walls;
  const std::vector<float>* fileWalls = &p.west().data.get("collSeg")->f32;
  CHECK(fileWalls->size() == 9 * 5 && !patchCarWalls(fileWalls, p.west().base->cars, p.west().data.parkedCars(), p.west().data.carIds, walls), "a colour moves no wall");
  CHECK(ed.remove() && p.west().data.parkedCars().size() == 1 && p.west().data.carIds[0] == 1, "taken away");
  CHECK(patchCarWalls(fileWalls, p.west().base->cars, p.west().data.parkedCars(), p.west().data.carIds, walls) && walls.size() == 5 * 5 && walls[0] == 50, "its four walls are gone, the fence stays");
  Json van = Json::makeObject();
  van.set("model", Json(3));
  van.set("yaw", Json(0.5));
  CHECK(ed.add("parked", 260, 320, van) && ed.selected && ed.selected->kind == "parked" && !ed.selected->ref.p.empty() && ed.selected->label == "van", "a van parked for good");
  CHECK(patchCarWalls(fileWalls, p.west().base->cars, p.west().data.parkedCars(), p.west().data.carIds, walls) && walls.size() == 9 * 5, "with walls of its own");
  CHECK(ed.moveTo(262, 322) && std::abs(p.west().data.parkedCars().back().x - 262) < 0.01 && ed.selected->kind == "parked", "moved");
  CHECK(ed.undo() && ed.undo() && ed.undo() && p.west().data.parkedCars().size() == 2 && p.west().data.parkedCars()[0].colour == 8, "undone: both cars are parked again");
  CHECK(!ed.layerShown("cars") == false && layerList().size() == 7, "the cars are a layer");
}

std::string wordsOf(const El& e) { return e.textContent(); }

void screen() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const El ui = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const auto camera = perspectiveCamera(60, 2, 0.1, 3000);
  camera->position.set(150, 80, 336);
  camera->lookAt(150, 50, 296);
  camera->updateMatrixWorld();
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [&p](double x, double z) { return p.tiles->heightAt(x, z); };
  Shell shell(host);
  shell.open(150, 50, 296);
  shell.signs->catalogue = SignCatalogue(manifest());
  CHECK(ed.tap(above(150, 296.1), DOWN), "the give-way sign selected");
  // the post: one card with the sign's picture and name, "add", the back side
  std::vector<El> cards = shell.inspector.querySelectorAll(".ed-plate-card");
  CHECK(cards.size() == 1 && wordsOf(cards[0]).find("Vorfahrt") != std::string::npos && cards[0].querySelector("img") && cards[0].querySelector("img").getAttribute("src").find("signs/svg/205.svg") != std::string::npos,
        "the plate as a card: %s", cards.empty() ? "" : wordsOf(cards[0]).c_str());
  CHECK(shell.inspector.querySelectorAll(".ed-row").size() == 4 && shell.inspector.querySelector(".ed-line"), "the rows of before stay: %zu", shell.inspector.querySelectorAll(".ed-row").size());
  // "add a plate": the catalogue, its groups, the search
  shell.inspector.querySelector(".ed-plate-add").click();
  CHECK(shell.signs->choosing && wordsOf(shell.inspector).find("Choose a sign") != std::string::npos && shell.inspector.querySelectorAll(".ed-sign-groups .ed-btn").size() == 8, "the catalogue is open");
  CHECK(shell.inspector.querySelectorAll(".ed-sign").size() == 48 && wordsOf(shell.inspector).find("narrow the search") != std::string::npos, "the first signs of all");
  for (const El& chip : shell.inspector.querySelectorAll(".ed-sign-groups .ed-btn"))
    if (chip.dataset("group") == "priority") chip.click();
  std::vector<El> shown = shell.inspector.querySelectorAll(".ed-sign");
  CHECK(shell.signs->group == "priority" && !shown.empty() && shown.size() < 48 && shown[0].dataset("code") == "201-50", "the group of priority: %zu", shown.size());
  {
    const El search = shell.inspector.querySelector(".ed-sign-search");
    search.value("274-3");
    dom::Event input;
    input.type = "input";
    dom::native::dispatch(search, input);
    CHECK(shell.inspector.querySelectorAll(".ed-sign").empty() && wordsOf(shell.inspector).find("No sign found") != std::string::npos, "not in this group");
    for (const El& chip : shell.inspector.querySelectorAll(".ed-sign-groups .ed-btn"))
      if (chip.dataset("group").empty()) chip.click();
    shown = shell.inspector.querySelectorAll(".ed-sign");
    CHECK(shown.size() == 1 && shown[0].dataset("code") == "274-30" && shell.inspector.querySelector(".ed-sign-search").value() == "274-3", "in all of them: the 30");
    if (!shown.empty()) shown[0].click();
  }
  CHECK(!shell.signs->choosing && postAt(p.west(), 150, 296)->s.size() == 2 && postAt(p.west(), 150, 296)->s[1] == "274-30", "taken: under the give-way sign");
  cards = shell.inspector.querySelectorAll(".ed-plate-card");
  CHECK(cards.size() == 2 && shell.signs->recent.size() == 1 && shell.signs->recent[0] == "274-30", "two cards now");
  // the rule: offered in words, taken with a press
  const El offer = shell.inspector.querySelector(".ed-rule-apply");
  CHECK(offer && wordsOf(offer) == "Set the speed limit of Schulstraße to 30 km/h", "the rule's button: %s", offer ? wordsOf(offer).c_str() : "none");
  if (offer) offer.click();
  plat::native::wait(ed.settled());
  CHECK(p.map->world.edges[0]->maxF == 30 && !shell.inspector.querySelector(".ed-rule-apply"), "the road has it, the button is gone");
  // a card pressed: replaced by a shield that asks for its number
  shell.inspector.querySelectorAll(".ed-plate-card")[1].click();
  shell.signs->query.clear();
  shell.refresh();
  CHECK(shell.inspector.querySelectorAll(".ed-sign-groups .ed-btn").size() == 9, "the signs used last are a group now");
  for (const El& chip : shell.inspector.querySelectorAll(".ed-sign-groups .ed-btn"))
    if (chip.dataset("group") == "guide") chip.click();
  for (const El& sign : shell.inspector.querySelectorAll(".ed-sign"))
    if (sign.dataset("code") == "405") {
      CHECK(sign.querySelector("canvas"), "drawn by the game: a canvas");
      sign.click();
      break;
    }
  El value = shell.inspector.querySelector(".ed-sign-value input");
  CHECK(shell.signs->choosing && value && wordsOf(shell.inspector).find("Autobahnnummer") != std::string::npos && shell.inspector.querySelectorAll(".ed-sign-value input").size() == 1, "it asks for its number");
  if (value) {
    value.value("49");
    shell.inspector.querySelector(".ed-sign-value .ed-btn").click();
  }
  CHECK(postAt(p.west(), 150, 296)->s[1] == "405:49" && !shell.signs->choosing, "the motorway's number: %s", postAt(p.west(), 150, 296)->s[1].c_str());
  // a time from the chips
  shell.inspector.querySelector(".ed-plate-add").click();
  shell.signs->group = "plates";
  shell.signs->query = "1040-30";
  shell.refresh();
  shown = shell.inspector.querySelectorAll(".ed-sign");
  CHECK(shown.size() == 1, "the time panel found");
  if (!shown.empty()) shown[0].click();
  std::vector<El> chips = shell.inspector.querySelectorAll(".ed-choices .ed-choice");
  CHECK(chips.size() == 4 && wordsOf(chips[0]) == "22:00-06:00", "times to choose from");
  if (!chips.empty()) chips[0].click();
  CHECK(postAt(p.west(), 150, 296)->s.size() == 3 && postAt(p.west(), 150, 296)->s[2] == "1040-30:22:00-06:00", "22–6 h under it");
  // up, away, the back side
  std::vector<El> rows = shell.inspector.querySelectorAll(".ed-plate");
  CHECK(rows.size() == 3 && rows[0].querySelectorAll(".ed-step")[0].disabled() && rows[2].querySelectorAll(".ed-step")[1].disabled(), "the ends cannot go further");
  rows[2].querySelectorAll(".ed-step")[0].click();
  CHECK(postAt(p.west(), 150, 296)->s[1] == "1040-30:22:00-06:00", "moved up");
  shell.inspector.querySelectorAll(".ed-plate")[1].querySelectorAll(".ed-step")[2].click();
  CHECK(postAt(p.west(), 150, 296)->s.size() == 2, "taken away");
  shell.inspector.querySelector(".ed-line .ed-btn").click();
  CHECK(postAt(p.west(), 150, 296)->b && shell.inspector.querySelectorAll(".ed-plates").size() == 2 && wordsOf(shell.inspector).find("Back") != std::string::npos, "two sides, each with its plates");
  // a car: its colours as patches, its models by name
  CHECK(ed.tap(above(200, 305), DOWN) && wordsOf(shell.inspector).find("Parked car") != std::string::npos && shell.inspector.querySelectorAll(".ed-swatch").size() == 12, "a car's inspector");
  shell.inspector.querySelectorAll(".ed-swatch")[8].click();
  CHECK(p.west().data.parkedCars()[0].colour == 8 && shell.inspector.querySelectorAll(".ed-swatch")[8].matches(".on"), "another colour");
  shell.close();
}

/** the street in two pieces that meet at 200 m: road 0 from 100 to 200, road 1 from 200 to 300 – 50 km/h both ways */
std::shared_ptr<MemoryFiles> twoRoads() {
  WorldChunkJson c;
  NodeJson a, m, b;
  a.x = 100;
  a.z = 300;
  a.y = 50;
  a.o = 9000;
  m = a;
  m.x = 200;
  m.o = 9001;
  b = a;
  b.x = 300;
  b.o = 9002;
  a.arms = {ArmJson{0, ROLE_NONE, -1, 0}};
  m.arms = {ArmJson{0, ROLE_NONE, -1, 0}, ArmJson{1, ROLE_NONE, -1, 0}};
  b.arms = {ArmJson{1, ROLE_NONE, -1, 0}};
  a.fr = {0};
  m.fr = {0, 0};
  b.fr = {0};
  c.nodes = {{0, a}, {1, m}, {2, b}};
  EdgeJson e;
  e.a = 0;
  e.b = 1;
  e.c = RESIDENTIAL;
  e.n = "Schulstraße";
  e.q = packEdgePoints({100, 50, 300, 150, 50, 300, 200, 50, 300});
  e.lf = e.lb = 1;
  e.lw = 3;
  e.w = 6;
  e.mf = e.mb = 50;
  e.o = 700;
  EdgeJson f = e;
  f.a = 1;
  f.b = 2;
  f.q = packEdgePoints({200, 50, 300, 250, 50, 300, 300, 50, 300});
  f.o = 701;
  c.edges = {{0, e}, {1, f}};
  const int cx = gridIndex(100, CHUNK), cz = gridIndex(300, CHUNK);
  MapIndexJson index;
  index.version = 2;
  index.meta.name = "test";
  index.meta.generated = BUILD;
  index.tiles = GridSet::of({}).toJSON();
  index.chunks = GridSet::of({{cx, cz}}).toJSON();
  index.nodes = 3;
  index.edges = 2;
  auto files = std::make_shared<MemoryFiles>();
  files->files["map.json"] = jsonText(index);
  files->files["w/" + std::to_string(cx) + "_" + std::to_string(cz) + ".json.gz"] = jsonText(c);
  return files;
}

const SignPost* postWith(LoadedTile& t, const std::string& plate, double z) {
  for (const SignPost& s : t.header.signs)
    if (!s.s.empty() && s.s[0] == plate && std::abs(s.z - z) < 0.05) return &s;
  return nullptr;
}

/** a one-way sign says what the road is to be: its lanes follow */
void oneWay() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  // the post beside the street is read by who drives along the street's course: "no entry" for them
  CHECK(ed.tap(above(150, 296.1), DOWN) && signReplacePlate(ed, 0, "267"), "no entry, read along the street");
  std::optional<SignRule> rule = signRuleOffer(ed);
  CHECK(rule && rule->kind == "oneway" && rule->v.at("lf").asNum() == 0 && rule->roadName == "Schulstraße", "offered: one way, against the street's course");
  CHECK(rule && signApplyRule(ed, *rule), "taken");
  plat::native::wait(ed.settled());
  CHECK(p.map->world.edges[0]->lanesF == 0 && p.map->world.edges[0]->lanesB == 1 && !signRuleOffer(ed), "the street is one way now, nothing more to offer");
  CHECK(ed.undo() && ed.undo(), "undone");
  plat::native::wait(ed.settled());
  CHECK(p.map->world.edges[0]->lanesF == 1, "two ways again");
  // the one-way arrow, seen from the street: the plate is read by who looks north, its arrow points right – east, the street's course
  CHECK(ed.tap(above(150, 296.1), DOWN) && ed.set("yaw", Json(3.1416)) && signReplacePlate(ed, 0, "220-20"), "the arrow of a one-way street, pointing along it");
  rule = signRuleOffer(ed);
  CHECK(rule && rule->kind == "oneway" && rule->v.at("lb").asNum() == 0, "offered: one way along the street's course");
}

/** the other direction of the pair: the road has the rule, the signs are put up */
void roadSigns() {
  forgetDevice();
  patch::PatchStore store;
  Place p(nullptr, twoRoads());
  Editor ed(p.host(&store));
  const double PI = 3.14159265358979323846;
  CHECK(ed.tap(above(250, 300), DOWN) && ed.selected->kind == "edge" && ed.selected->ref.n == 1, "the second piece of the street");
  CHECK(!roadSignOffer(ed), "nothing was changed: nothing is offered");
  CHECK(ed.set("mf", Json(30)), "30 km/h along it");
  plat::native::wait(ed.settled());
  CHECK(p.map->world.edges[1]->maxF == 30, "the road has it");
  std::optional<RoadSigns> offer = roadSignOffer(ed);
  CHECK(offer && offer->ops.size() == 1 && offer->ops[0].op == "add" && offer->ops[0].v.at("s").array[0].asStr() == "274-30", "one sign is offered: 30 where the piece begins");
  if (offer && !offer->ops.empty()) {
    const Json& v = offer->ops[0].v;
    CHECK(v.at("x").number > 200 && v.at("x").number < 215 && std::abs(v.at("z").number - 304) < 0.01 && std::abs(v.at("yaw").number - PI / 2) < 0.001, "on the right of who comes, a few metres in: %.1f, %.1f", v.at("x").number,
          v.at("z").number);
  }
  const size_t before = p.west().header.signs.size();
  CHECK(placeRoadSigns(ed) == 1 && p.west().header.signs.size() == before + 1 && postWith(p.west(), "274-30", 304) && ed.selected && ed.selected->kind == "edge", "put up – the road stays selected");
  CHECK(!roadSignOffer(ed), "it stands: nothing more is offered");
  // the other way too: who leaves the piece into the first one is told 50 again there
  CHECK(ed.set("mb", Json(30)), "30 against its course too");
  plat::native::wait(ed.settled());
  offer = roadSignOffer(ed);
  CHECK(offer && offer->ops.size() == 1 && offer->ops[0].v.at("s").array[0].asStr() == "274-50" && offer->ops[0].v.at("x").number < 200 && std::abs(offer->ops[0].v.at("z").number - 296) < 0.01 &&
            std::abs(offer->ops[0].v.at("yaw").number + PI / 2) < 0.001,
        "the road that goes on gets its 50 again (nobody comes into the piece from its dead end)");
  CHECK(placeRoadSigns(ed) == 1 && postWith(p.west(), "274-50", 296), "put up");
  // another speed: the post that says 30 there gets the new plate – no second post
  CHECK(ed.set("mf", Json(20)), "20 km/h along it");
  plat::native::wait(ed.settled());
  offer = roadSignOffer(ed);
  CHECK(offer && offer->ops.size() == 1 && offer->ops[0].op == "set" && offer->ops[0].v.at("s").array[0].asStr() == "274-20", "the post that is there is changed");
  const size_t posts = p.west().header.signs.size();
  CHECK(placeRoadSigns(ed) == 1 && p.west().header.signs.size() == posts && postWith(p.west(), "274-20", 304) && !postWith(p.west(), "274-30", 304), "its plate says 20 now");
  CHECK(ed.undo() && postWith(p.west(), "274-30", 304), "one step");
  ed.redo();
  // the screen: the road's inspector offers it; several posts get another plate at once
  const El ui = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const auto camera = perspectiveCamera(60, 2, 0.1, 3000);
  camera->position.set(150, 80, 336);
  camera->lookAt(150, 50, 296);
  camera->updateMatrixWorld();
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [&p](double x, double z) { return p.tiles->heightAt(x, z); };
  Shell shell(host);
  shell.open(150, 50, 296);
  shell.signs->catalogue = SignCatalogue(manifest());
  CHECK(ed.tap(above(250, 300), DOWN) && ed.set("mf", Json(10)), "10 km/h");
  plat::native::wait(ed.settled());
  shell.refresh();
  El button = shell.inspector.querySelector(".ed-road-signs-apply");
  CHECK(button && wordsOf(button) == "Put up the signs for this: 1", "the road's inspector offers the signs: %s", button ? wordsOf(button).c_str() : "none");
  if (button) button.click();
  CHECK(postWith(p.west(), "274-10", 304) && !shell.inspector.querySelector(".ed-road-signs-apply"), "put up, the offer is gone");
  // the two posts that say 50 (the tile's own far from the road, the one put up): 60 on both
  {
    std::vector<Thing> fifty;
    for (Thing& t : thingsNear(ed.world(), {}, 200, 200, 1000))
      if (t.kind == "sign" && t.label == "274-50") fifty.push_back(std::move(t));
    CHECK(fifty.size() == 2, "two posts say 50 (%zu)", fifty.size());
    choose(ed, fifty);
    shell.refresh();
    El plate;
    for (const El& row : shell.inspector.querySelectorAll(".ed-row"))
      if (row.dataset("key") == "plates") plate = row.querySelector(".ed-btn");
    CHECK(plate && wordsOf(plate) == "274-50" && wordsOf(shell.inspector).find("Replace a plate on all of them") != std::string::npos, "the inspector of several posts names their plates");
    // (the browser look, round 2: the numbers alone – now each with its picture)
    CHECK(plate && plate.querySelector(".ed-sign-pic"), "each plate with its picture");
    if (plate) plate.click();
    CHECK(shell.signs->choosing && shell.signs->replacing == "274-50" && wordsOf(shell.inspector).find("Replace 274-50 with") != std::string::npos, "the catalogue asks by what");
    const size_t steps = ed.session.cursor;
    shell.signs->take("274-60");
    CHECK(!shell.signs->choosing && ed.session.cursor == steps + 1 && postWith(p.west(), "274-60", 296) && postWith(p.west(), "274-60", 100) && !postWith(p.west(), "274-50", 296), "60 on both, one step");
  }
  shell.close();
}

void words() {
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) return;
  // the texts of this slice, in every language: there, and not left in English where the language has a word of its own
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(putTexts(l.code, json), "%s", l.code.c_str());
    for (const char* key : {"ed.signs.title", "ed.signs.add", "ed.signs.twoSided", "ed.rule.limit", "ed.object.mirror", "ed.kind.parked", "ed.layer.cars"}) {
      const std::string own = text(key, l.code);
      CHECK(own != key && (l.code == "en" || own != text(key, "en")), "%s: %s is not translated", l.code.c_str(), key);
    }
    CHECK(text("ed.rule.limit", l.code).find("{road}") != std::string::npos && text("ed.rule.limit", l.code).find("{n}") != std::string::npos, "%s: the rule's placeholders", l.code.c_str());
  }
}

}  // namespace

int main() {
  gameSigns();
  catalogue();
  platesAndRules();
  screen();
  oneWay();
  roadSigns();
  words();
  if (failures) {
    std::printf("editor_signs_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_signs_test: ok");
  return 0;
}
