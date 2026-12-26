// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A new map of any size and shape, anywhere, and maps merged (2.6.0, lane x – world/newmap.h, editor/mapshare.h,
 * ui/editor/newmap.h; docs/EDITOR.md 5.9 "New map", as built 2.6.0):
 *
 *  - a map 3 km wide and 1.5 km deep with its middle at (6000, −2250): its tiles and chunks are those of that box,
 *    map.json says it, the far view reaches round it, a place on it and one beside it; read back from its record the
 *    same (and a record of 2.5 – a square at (0, 0) – as before);
 *  - "This map": wider by half a kilometre, its middle where the view looks – kept, the start still on it;
 *  - another player's map merged: the box round both, the other's patch kept under this map's region (its base this
 *    map's, so it applies), the same file merged again replaces itself; a file of no map is refused.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/mapshare.h"
#include "patch/content.h"
#include "patch/format.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "ui/editor/newmap.h"
#include "ui/editor/texts.h"
#include "spatial/grid.h"
#include "world/newmap.h"

using namespace fs;
using dom::El;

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

void clean() {
  for (const NewMapSpec& m : listNewMaps()) removeNewMap(m.id);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
}

void shape() {
  std::printf("  any size and shape, anywhere\n");
  const NewMapSpec m = makeNewMapOf("Box", 3, 1.5, 6000, -2250, "flat", "meadow", "middle");
  CHECK(m.w == 3 && m.d == 1.5 && m.cx == 6000 && m.cz == -2250 && newMapHalfX(m) == 1500 && newMapHalfZ(m) == 750 && m.startX == 6000 && m.startZ == -2250, "the box and its start");
  const std::vector<std::pair<int, int>> tiles = newMapTiles(m);
  CHECK(tiles.size() == 6 * 3, "its tiles: 6 × 3 (%zu)", tiles.size());
  bool inside = true;
  for (const auto& [ix, iz] : tiles) inside = inside && gridStart(ix, TILE) >= 6000 - 1500 && gridStart(ix, TILE) < 6000 + 1500 && gridStart(iz, TILE) >= -2250 - 750 && gridStart(iz, TILE) < -2250 + 750;
  CHECK(inside, "all in the box");
  const Json index = newMapIndex(m);
  CHECK(index.at("meta").at("minX").asNum() == 4500 && index.at("meta").at("maxX").asNum() == 7500 && index.at("meta").at("minZ").asNum() == -3000 && index.at("meta").at("maxZ").asNum() == -1500, "map.json says it");
  const FarGround far = newMapFar(m);
  CHECK(far.minX <= 4500 - NEW_MAP_FAR && far.minX + far.w * far.cell >= 7500 + NEW_MAP_FAR && far.minZ <= -3000 - NEW_MAP_FAR && far.minZ + far.h * far.cell >= -1500 + NEW_MAP_FAR, "the far view reaches round it");
  CHECK(onNewMap(m, 7400, -1600) && !onNewMap(m, 7600, -2250) && !onNewMap(m, 0, 0), "a place on it, beside it");
  NewMapSpec back;
  CHECK(newMapFromJson(newMapJson(m), back) && back.w == 3 && back.d == 1.5 && back.cx == 6000 && back.cz == -2250 && back.startX == 6000, "read back the same");
  const NewMapSpec old = makeNewMap("Old", 2, "flat", "meadow", "middle");
  const Json oj = newMapJson(old);
  CHECK(!oj.has("w") && !oj.has("cx") && newMapFromJson(oj, back) && back.w == 0 && newMapHalfX(back) == 1000 && newMapTiles(back).size() == 16, "a square at (0, 0) is written and read as 2.5 did");
  CHECK(makeNewMapOf("Plain", 2, 2, 0, 0, "flat", "meadow", "middle").w == 0, "made as a square of an offered size at (0, 0): as 2.5");
}

void sheet() {
  std::printf("  This map: size and middle\n");
  clean();
  const NewMapSpec m = makeNewMapOf("Box", 2, 1, 0, 0, "flat", "meadow", "middle");
  CHECK(saveNewMap(m), "kept");
  ed::NewMapUiHost h;
  h.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
  h.id = m.id;
  std::array<double, 2> at{700, 300};
  h.center = [&] { return at; };
  int changed = 0;
  h.changed = [&](const NewMapSpec&) { changed++; };
  ed::NewMapUi ui(h);
  El into = dom::el("div");
  ui.panel(into);
  El more;
  for (const El& r : into.querySelectorAll(".ed-nm-dim"))
    if (r.dataset("dim") == "w") more = r.querySelector(".ed-nm-more");
  CHECK(more && into.querySelectorAll(".ed-nm-dim").size() == 2 && into.querySelector(".ed-nm-middle"), "its width and depth, its middle");
  if (more) more.click();
  CHECK(newMapById(m.id) && newMapById(m.id)->w == 2.5 && changed == 1 && ui.message.find("opened again") != std::string::npos, "half a kilometre wider – taken at the next load (%s)", ui.message.c_str());
  into = dom::el("div");
  ui.panel(into);
  into.querySelector(".ed-nm-middle").click();
  const std::optional<NewMapSpec> now = newMapById(m.id);
  CHECK(now && now->cx == 700 && now->cz == 300 && onNewMap(*now, now->startX, now->startZ), "its middle where the view looks; the start on it");
  clean();
}

patch::PatchDoc mapDoc(const NewMapSpec& m, const std::string& title) {
  patch::PatchDoc d;
  d.id = ed::newMapShareId(m);
  d.title = title;
  d.created = "2026-12-09T12:00:00Z";
  d.game = "2.6.0";
  d.licence = "CC0-1.0";
  d.base.push_back(patch::Base{newMapRegion(m.id), m.created, ""});
  patch::LessonRule l = patch::newLesson("u-" + m.id.substr(2, 6), title);
  d.ops.push_back(patch::lessonOp("a1", l));
  d.more = Json::makeObject();
  d.more.set("map", newMapJson(m));
  patch::describe(d);
  return d;
}

void merge() {
  std::printf("  maps merged\n");
  clean();
  const NewMapSpec mine = makeNewMapOf("Mine", 2, 2, 0, 0, "flat", "meadow", "middle");
  const NewMapSpec theirs = makeNewMapOf("Theirs", 2, 2, 2000, 0, "hills", "grass", "middle");
  saveNewMap(mine);
  patch::PatchStore store;
  const Bytes file = patch::patchFile(mapDoc(theirs, "Theirs"));
  std::string why;
  const std::optional<NewMapSpec> merged = ed::mergeNewMapFile(mine, file, store, &why);
  CHECK(merged && merged->id == mine.id && merged->name == "Mine" && merged->w == 4 && merged->d == 2 && merged->cx == 1000 && merged->cz == 0, "the box round both (%s)", why.c_str());
  CHECK(newMapById(mine.id) && newMapById(mine.id)->w == 4, "kept on the device");
  size_t kept = 0;
  for (const patch::StoredPatch& p : store.list) kept += p.region == newMapRegion(mine.id) && p.id.rfind("merged-", 0) == 0 ? 1 : 0;
  CHECK(kept == 1, "their patch under this map's region");
  for (const patch::StoredPatch& p : store.list)
    if (p.id.rfind("merged-", 0) == 0) {
      const std::shared_ptr<patch::PatchDoc> d = store.get(p.id);
      CHECK(d && d->base.size() == 1 && d->base[0].region == newMapRegion(mine.id) && d->ops.size() == 1 && !d->more.has("map"), "its base this map's, their lesson in it, no map of its own");
    }
  CHECK(ed::mergeNewMapFile(*newMapById(mine.id), file, store, &why), "the same file again");
  kept = 0;
  for (const patch::StoredPatch& p : store.list) kept += p.id.rfind("merged-", 0) == 0 ? 1 : 0;
  CHECK(kept == 1, "replaces itself");
  CHECK(!ed::mergeNewMapFile(mine, patch::patchFile(mapDoc(mine, "Mine")), store, &why) && why == "same", "this map itself: refused");
  patch::PatchDoc plain = mapDoc(theirs, "x");
  plain.more = Json::makeObject();
  CHECK(!ed::mergeNewMapFile(mine, patch::patchFile(plain), store, &why) && why == "not-map", "a patch of no map: refused");
  clean();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  shape();
  sheet();
  merge();
  if (failures) {
    std::printf("editor_newmap26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_newmap26_test: ok\n");
  return 0;
}
