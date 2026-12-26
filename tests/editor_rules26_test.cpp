// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world rule "gen.signH" (2.6.0, lane x – patch/worldrules.h, docs/EDITOR.md 4.13 "world-wide rules: sign
 * heights"): how high the map's sign posts beside the roads stand.
 *
 *  - the rule as the game knows it: its range, its usual value;
 *  - `relaySigns`: the posts of a tile's list within 20 m of a driven road the rule holds for get its height; a post
 *    far from any road, one a patch put up (`ed` below 0) and – a rule for another class of road – all of them stay;
 *  - the applier does it when a tile's lists are read, before the patches' own operations: a height set by hand wins;
 *  - in the editor, on the small map of editor_things.h: the rule made – the give-way sign beside the street stands
 *    3 m high in the tile's list (what the signs are drawn from), the limit sign far from any road as it was;
 *    undone: as the map has it; the rule's words in every language.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor_things.h"
#include "i18n/index.h"
#include "patch/apply.h"
#include "patch/store.h"
#include "patch/worldrules.h"
#include "platform/native/native.h"
#include "ui/editor/texts.h"
#include "spatial/grid.h"
#include "world/world.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;

namespace {

std::shared_ptr<patch::PatchDoc> ruleDoc(const std::string& id, double v, const char* in = nullptr) {
  auto d = std::make_shared<patch::PatchDoc>();
  d->id = id;
  d->title = "Sign heights";
  d->created = "2026-12-09T12:00:00Z";
  d->game = "2.6.0";
  d->licence = "CC0-1.0";
  patch::Op o;
  o.op = "rule";
  o.id = "1";
  o.k = "gen.signH";
  o.v = Json(v);
  if (in) {
    Json scope;
    Json::parse(in, scope);
    o.more = Json::makeObject();
    o.more.set("in", scope);
  }
  d->ops.push_back(o);
  patch::describe(*d);
  return d;
}

SignPost post(double x, double z, double h, int32_t ed) {
  SignPost s;
  s.x = x;
  s.y = 50;
  s.z = z;
  s.h = h;
  s.s = {"205"};
  s.ed = ed;
  return s;
}

void rule() {
  std::printf("  the rule and the posts of a tile's list\n");
  const patch::RuleDef* def = patch::ruleDef("gen.signH");
  CHECK(def && def->min == 1.2 && def->max == 4.5 && def->lists && !def->shows && std::string(def->unit) == "m", "the game knows the rule");
  CHECK(patch::ruleUsual("gen.signH", RESIDENTIAL, true) == 2.2, "usually 2.2 m");
  Place p;
  const World& w = p.map->world;
  // (the one street runs along z = 300 from x = 100 to 300, a residential street)
  const std::vector<SignPost> list = {post(150, 296, 2.2, 0), post(100, 100, 2.2, 1), post(200, 304, 2.0, -5), post(250, 318, 2.4, 2), post(250, 322, 2.4, 3)};
  patch::PatchSet none;
  std::vector<SignPost> same = list;
  CHECK(patch::relaySigns(none.rules(), w, same) == 0 && same[0].h == 2.2, "no rule: as the map has them");
  patch::PatchSet set;
  set.add(ruleDoc("p-signh000000001", 3));
  std::vector<SignPost> now = list;
  const int changed = patch::relaySigns(set.rules(), w, now);
  CHECK(changed == 2 && now[0].h == 3 && now[3].h == 3, "the two posts of the map within 20 m of the street stand 3 m high (%d changed)", changed);
  CHECK(now[1].h == 2.2 && now[2].h == 2.0 && now[4].h == 2.4, "one far from any road, one a patch put up and one 22 m off stay");
  CHECK(patch::relaySigns(set.rules(), w, now) == 0, "again: nothing more to change");
  // a rule for another class of road reaches none of them; one for this class all
  patch::PatchSet primary;
  primary.add(ruleDoc("p-signh000000002", 3, "{\"cls\":[4]}"));
  std::vector<SignPost> other = list;
  CHECK(patch::relaySigns(primary.rules(), w, other) == 0, "a rule for main roads: this street's posts stay");
  // out of range: held to the rule's limits when it is read
  patch::PatchSet tall;
  tall.add(ruleDoc("p-signh000000003", 4.5));
  std::vector<SignPost> high = list;
  CHECK(patch::relaySigns(tall.rules(), w, high) == 2 && high[0].h == 4.5, "the most: 4.5 m");

  // the applier, when a tile's lists are read: the rule first, then the patch's own change of one post
  patch::PatchSet applying;
  applying.add(ruleDoc("p-signh000000004", 3));
  applying.rulesWorld = [&w]() -> const World* { return &w; };
  std::vector<SignPost> signs = {post(150, 296, 2.2, 0), post(100, 100, 2.2, 0)};
  std::vector<TileObject> objects;
  std::vector<float> trees;
  std::vector<int32_t> treeIds;
  applying.applyLists(tileKey(IX, IZ), gridStart(IX, TILE) + 250, gridStart(IZ, TILE) + 250, 500, signs, objects, trees, treeIds, [](double, double) { return 50.0; });
  CHECK(signs.size() == 2 && signs[0].h == 3 && signs[1].h == 2.2, "applyLists: the post beside the street 3 m, the other as it was (%g / %g)", signs[0].h, signs[1].h);
}

void editor() {
  std::printf("  in the editor\n");
  forgetDevice();
  patch::PatchStore store;
  Place p;
  // (the game gives the applier its world: Game::attachPatches)
  World* world = &p.map->world;
  p.set->rulesWorld = [world]() -> const World* { return world; };
  Editor ed(p.host(&store));
  const auto heightAt = [&](double x, double z) {
    for (const SignPost& s : p.west().header.signs)
      if (std::hypot(s.x - x, s.z - z) < 0.5) return s.h;
    return -1.0;
  };
  const double give = heightAt(150, 296), limit = heightAt(100, 100);
  CHECK(give > 0 && limit > 0 && give != 3, "the map's two signs (%g m, %g m)", give, limit);
  CHECK(!ed.addRule("gen.signH", 9, {}) && !ed.addRule("gen.signH", 0.5, {}), "a height out of the rule's range is refused");
  CHECK(!ed.rulePreview("gen.signH", 3, {}).empty(), "the preview marks the street");
  CHECK(ed.addRule("gen.signH", 3, {}) && ed.session.cursor == 1, "the rule made: one step");
  plat::native::wait(ed.settled());
  for (int i = 0; i < 50; i++) plat::native::wait(plat::sleep(1));
  CHECK(heightAt(150, 296) == 3, "the give-way sign beside the street stands 3 m high in the tile's list (%g)", heightAt(150, 296));
  CHECK(heightAt(100, 100) == limit, "the limit sign far from any road as it was (%g)", heightAt(100, 100));
  // a height set by hand wins over the rule
  CHECK(ed.tap(above(150.2, 296.1), DOWN) && ed.selected->kind == "sign" && ed.set("h", Json(2.5)), "the sign's own height set by hand");
  plat::native::wait(ed.settled());
  CHECK(heightAt(150, 296) == 2.5, "by hand wins (%g)", heightAt(150, 296));
  CHECK(ed.undo() && ed.undo(), "both undone");
  plat::native::wait(ed.settled());
  for (int i = 0; i < 50; i++) plat::native::wait(plat::sleep(1));
  CHECK(heightAt(150, 296) == give, "undone: as the map has it (%g)", heightAt(150, 296));
  forgetDevice();
}

void words() {
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) return;
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(putTexts(l.code, json), "the texts of %s", l.code.c_str());
    for (const char* key : {"ed.rules.k.gen.signH", "ed.rules.hint.gen.signH"})
      CHECK(text(key, l.code) != key && (l.code == "en" || text(key, l.code) != text(key, "en")), "%s: %s is not translated", l.code.c_str(), key);
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  rule();
  editor();
  words();
  if (failures) {
    std::printf("editor_rules26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_rules26_test: ok\n");
  return 0;
}
