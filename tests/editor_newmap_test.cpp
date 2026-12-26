// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (lane nm – docs/EDITOR.md 7.3 G2): a new map, without a map or a graphics context.
 *
 *  - the map's numbers written and read back; its tiles and chunks; its ground (flat, hills: the same for the same
 *    seed, within their range, the same height on both sides of a tile's border);
 *  - the loader opens it as it opens a real map (map.json "base": "empty"): its tiles and chunks, no roads, a network
 *    of none that the planner can read; patches number their roads from 0 on it;
 *  - the device's list, the map played, "open the editor after the load";
 *  - shared: its patches and the work in progress as one file that carries the map, opened again on another device;
 *  - the menu's "New map": a name, 4 km, hills, made – kept, chosen, the game reloaded with the editor to open;
 *  - the editor's "This map": the start put where the view looks, the map saved as a file.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/mapshare.h"
#include "editor/session.h"
#include "patch/apply.h"
#include "patch/attach.h"
#include "patch/content.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "ui/editor/newmap.h"
#include "ui/editor/texts.h"
#include "ui/newmap.h"
#include "spatial/grid.h"
#include "world/loader.h"
#include "world/netfile.h"
#include "world/newmap.h"
#include "world/tilefmt.h"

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
  plat::localStorage().removeItem(NEW_MAPS_KEY);
  plat::localStorage().removeItem(NEW_MAP_ACTIVE_KEY);
  plat::localStorage().removeItem(NEW_MAP_EDIT_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::native::savedFiles.clear();
}

void numbers() {
  const NewMapSpec m = makeNewMap("Testland", 2, "hills", "farmland", "edge");
  CHECK(m.id.size() == 18 && m.id.rfind("m-", 0) == 0, "an id (%s)", m.id.c_str());
  CHECK(m.startZ > 900 && m.startZ < 1000 && m.startX == 0 && m.startYaw == 0, "the start near the south edge, facing north (%.0f)", m.startZ);
  NewMapSpec back;
  CHECK(newMapFromJson(newMapJson(m), back) && back.id == m.id && back.name == "Testland" && back.size == 2 && back.ground == "hills" && back.cover == "farmland" && back.seed == m.seed &&
            back.startZ == m.startZ && back.created == m.created,
        "written and read back");
  Json odd = newMapJson(m);
  odd.set("size", 3);
  CHECK(!newMapFromJson(odd, back), "a size not offered is no map");
  odd = newMapJson(m);
  odd.set("id", "../x");
  CHECK(!newMapFromJson(odd, back), "an id with other signs is none");
  CHECK(newMapRegion(m.id) == "new:" + m.id && newMapOfRegion(newMapRegion(m.id)) == m.id && newMapOfRegion("kassel").empty(), "its region");
  // tiles and chunks
  CHECK(newMapTiles(m).size() == 16, "2 km: 16 tiles (%zu)", newMapTiles(m).size());
  NewMapSpec small = m, big = m;
  small.size = 1;
  big.size = 4;
  CHECK(newMapTiles(small).size() == 4 && newMapTiles(big).size() == 64, "1 km: 4 tiles, 4 km: 64");
  CHECK(newMapChunks(big).size() == 4, "4 km: the 4 chunks round the middle (%zu)", newMapChunks(big).size());
  // the ground
  NewMapSpec flat = m;
  flat.ground = "flat";
  CHECK(newMapGround(flat, 123, -456) == NEW_MAP_GROUND, "flat ground at one height");
  double lo = 1e9, hi = -1e9;
  for (double x = -1000; x < 1000; x += 37)
    for (double z = -1000; z < 1000; z += 41) {
      const double h = newMapGround(m, x, z);
      lo = std::min(lo, h);
      hi = std::max(hi, h);
    }
  std::printf("hills of seed %d: %.1f … %.1f m\n", m.seed, lo, hi);
  CHECK(lo >= NEW_MAP_GROUND - NEW_MAP_HILLS && hi <= NEW_MAP_GROUND + NEW_MAP_HILLS && hi - lo > 6, "hills within their range, and hills (%.1f … %.1f)", lo, hi);
  NewMapSpec other = m;
  other.seed = m.seed + 7;
  CHECK(newMapGround(m, 300, 300) == newMapGround(back, 300, 300) && newMapGround(m, 300, 300) != newMapGround(other, 300, 300), "the same seed, the same hills");
  // a tile: its heights as the ground, the border shared with the tile beside it
  const auto [ix, iz] = newMapTiles(m)[5];
  UnpackedTile t = unpackTile(newMapTile(m, ix, iz));
  UnpackedTile east = unpackTile(newMapTile(m, ix + 1, iz));
  CHECK(t.header.ix == ix && t.header.iz == iz && t.header.terrainN == 101 && t.header.coverN == 250 && t.header.signs.empty() && t.header.objects.empty(), "a tile of bare ground");
  const SectionArray* hgt = t.get("hgt");
  const SectionArray* hgtE = east.get("hgt");
  const SectionArray* cov = t.get("cov");
  CHECK(hgt && hgtE && cov && cov->u8.size() == 250 * 250 && cov->u8[777] == 1, "heights and the cover (fields)");
  if (hgt && hgtE) {
    const double x = t.header.cx + 82.5, z = t.header.cz - 101;
    const double g = tileGround(t.header, hgt->u16, x, z);
    CHECK(std::abs(g - newMapGround(m, x, z)) < 0.3, "the tile's ground is the map's (%.2f, %.2f)", g, newMapGround(m, x, z));
    const double bx = t.header.cx + 250, bz = t.header.cz + 33;
    const double a = tileGround(t.header, hgt->u16, bx - 0.001, bz), b = tileGround(east.header, hgtE->u16, bx + 0.001, bz);
    CHECK(std::abs(a - b) < 0.02, "the same height on both sides of the border (%.3f, %.3f)", a, b);
  }
  // a network of no roads
  const NetData none = unpackNet(newMapEmptyNet());
  CHECK(none.edgeA.empty() && none.first.size() == 1 && none.polyFirst.size() == 1, "a network of no roads is read");
  const RouteGraph g = routeGraphOfNet(none);
  CHECK(g.n == 0, "… and planned on");
}

void loader() {
  const NewMapSpec m = makeNewMap("Loaded", 1, "flat", "meadow", "middle");
  const std::shared_ptr<MapLoader> map = plat::native::wait(MapLoader::open(newMapFiles(m)));
  CHECK(map && map->emptyBase && map->pieces && map->mapEdges == 0 && map->mapNodes == 0, "opened as a map in pieces, made from nothing");
  if (!map) return;
  CHECK(map->world.json.meta.name == "Loaded" && map->world.json.meta.generated == m.created && map->world.json.spawns.size() == 1, "its name, build and start");
  CHECK(map->tiles.has(gridIndex(10, TILE), gridIndex(-10, TILE)) && !map->tiles.has(gridIndex(800, TILE), gridIndex(0, TILE)), "its tiles: the square, nothing outside");
  plat::native::wait(map->loadAround(0, 0, 1000));
  CHECK(map->ready(0, 0, 1000) && map->world.allEdges.empty(), "its chunks come, without roads");
  const std::shared_ptr<const NetData> net = plat::native::wait(map->net());
  CHECK(net && net->edgeA.empty(), "its network: none");
  const std::optional<Bytes> tile = plat::native::wait(map->file("tiles/" + tileKey(gridIndex(-10, TILE), gridIndex(-10, TILE)) + ".fsb"));
  CHECK(tile && !tile->empty(), "a tile from its files");
  const plat::Response r = plat::native::wait(newMapTileFetch(m, "http://x/map/tiles/" + tileKey(gridIndex(10, TILE), gridIndex(10, TILE)) + ".fsb?v=1"));
  const plat::Response out = plat::native::wait(newMapTileFetch(m, "http://x/map/tiles/" + tileKey(gridIndex(3000, TILE), gridIndex(10, TILE)) + ".fsb"));
  CHECK(r.ok() && !r.body.empty() && out.status == 404, "the tiles' fetch: one of the map made, one outside not there");
  auto set = std::make_shared<patch::PatchSet>();
  plat::native::wait(patch::attach(map, set));
  CHECK(set->firstEdge == 0 && set->firstNode == 0, "a patch's first road and junction are 0 on it");
}

void device() {
  clean();
  CHECK(listNewMaps().empty() && activeNewMap().empty(), "none at first");
  const NewMapSpec a = makeNewMap("A", 1, "flat", "meadow", "middle");
  const NewMapSpec b = makeNewMap("B", 4, "hills", "grass", "edge");
  CHECK(saveNewMap(a) && saveNewMap(b), "kept");
  const std::vector<NewMapSpec> list = listNewMaps();
  CHECK(list.size() == 2 && list[0].id == b.id, "the newest first");
  setActiveNewMap("m-notthere0000000");
  CHECK(activeNewMap().empty(), "a map not in the list is not played");
  setActiveNewMap(a.id);
  CHECK(activeNewMap() == a.id, "played");
  NewMapSpec renamed = a;
  renamed.name = "A2";
  saveNewMap(renamed);
  CHECK(listNewMaps().size() == 2 && newMapById(a.id)->name == "A2", "kept again under its id");
  setEditAfterLoad(true);
  CHECK(takeEditAfterLoad() && !takeEditAfterLoad(), "the editor after the load: said once");
  removeNewMap(a.id);
  CHECK(listNewMaps().size() == 1 && activeNewMap().empty(), "taken away – and not played any more");
}

std::shared_ptr<patch::PatchDoc> lessonPatch(const std::string& id, const std::string& region, const std::string& generated, const std::string& title) {
  auto d = std::make_shared<patch::PatchDoc>();
  d->id = id;
  d->base.push_back(patch::Base{region, generated, ""});
  patch::LessonRule l = patch::newLesson("u-" + id.substr(2, 6), title);
  l.targets = {"rbl", "home"};
  d->ops.push_back(patch::lessonOp("a1", l));
  patch::describe(*d);
  return d;
}

void sharing() {
  clean();
  const NewMapSpec m = makeNewMap("Shared", 2, "hills", "meadow", "middle");
  saveNewMap(m);
  patch::PatchStore store;
  CHECK(store.put(*lessonPatch("p-first00000001", newMapRegion(m.id), m.created, "One"), newMapRegion(m.id)), "a first patch kept");
  CHECK(store.put(*lessonPatch("p-second0000001", newMapRegion(m.id), m.created, "Two"), newMapRegion(m.id)), "a second");
  CHECK(store.put(*lessonPatch("p-elsewhere0001", "", "2026-11-12T00:00:00Z", "Elsewhere"), ""), "one of another map");
  store.setOn("p-second0000001", true);
  const std::shared_ptr<patch::PatchDoc> work = lessonPatch("p-work00000001", newMapRegion(m.id), m.created, "Three");
  const std::shared_ptr<patch::PatchDoc> doc = ed::newMapShare(m, store, work, "2.5.0");
  CHECK(doc && doc->id == ed::newMapShareId(m) && patch::validPatchId(doc->id), "the map's patch (%s)", doc ? doc->id.c_str() : "");
  if (!doc) return;
  CHECK(doc->ops.size() == 3, "its two patches and the work in progress (%zu)", doc->ops.size());
  CHECK(doc->title == "Shared" && doc->base.size() == 1 && doc->base[0].region == newMapRegion(m.id) && doc->base[0].generated == m.created, "named as the map, made on it");
  const std::optional<NewMapSpec> carried = ed::newMapOf(*doc);
  CHECK(carried && carried->id == m.id && carried->seed == m.seed && carried->size == 2, "it carries the map");
  CHECK(ed::newMapFileName(m, *doc) == "fahrsim-map-Shared.fspatch.json", "its file's name (%s)", ed::newMapFileName(m, *doc).c_str());
  const Bytes file = ed::newMapFile(m, *doc);
  // (an ordinary patch is no map)
  CHECK(!ed::newMapOf(*lessonPatch("p-plain00000001", "", "", "x")), "a plain patch carries none");
  // another device: nothing there
  clean();
  patch::PatchStore there;
  std::string why;
  const std::string id = ed::importNewMap(file, there, &why);
  CHECK(id == m.id, "opened there (%s)", why.c_str());
  const std::optional<NewMapSpec> again = newMapById(m.id);
  CHECK(again && again->name == "Shared" && again->seed == m.seed, "the same map");
  int ops = 0, kept = 0;
  for (const patch::StoredPatch& p : there.list)
    if (p.region == newMapRegion(m.id)) {
      kept++;
      ops += p.ops;
      CHECK(p.on, "its patch is on");
    }
  CHECK(kept == 1 && ops == 3, "its patch kept under the map's region (%d, %d ops)", kept, ops);
  // applied as the map's own patches are
  patch::PatchSet set;
  there.addTo(set, newMapRegion(m.id));
  patch::Content c;
  c.sync(set);
  CHECK(c.lessons.size() == 3, "its three lessons are there (%zu)", c.lessons.size());
  CHECK(ed::importNewMap(patch::patchFile(*lessonPatch("p-plain00000001", "", "", "x")), there, &why).empty() && why == "not-map", "a plain patch is not opened as a map");
  CHECK(ed::importNewMap(Bytes{'n', 'o'}, there, &why).empty() && why == "not-patch", "nor anything else");
  // taken away with all it has
  ed::Session s(newMapRegion(m.id), m.created);
  s.title = "w";
  s.save();
  ed::removeNewMapAll(m.id, there);
  bool left = false;
  for (const patch::StoredPatch& p : there.list) left = left || p.region == newMapRegion(m.id);
  CHECK(!newMapById(m.id) && !left && !plat::localStorage().getItem(ed::SESSION_KEY), "deleted: the map, its patches, its work in progress");
}

std::string tKey(const std::string& key, const TrParams&) { return key; }

/** a choice of the sheet tapped (by its value) */
void choose(const El& root, const std::string& row, const std::string& value) {
  for (const El& b : root.querySelectorAll("." + row + " button"))
    if (b.dataset("value") == value) {
      b.click();
      return;
    }
  CHECK(false, "no choice %s in %s", value.c_str(), row.c_str());
}

void menu() {
  clean();
  const El root = dom::el("div");
  dom::body().append(root);
  int reloads = 0, shown = 0, backs = 0;
  NewMapMenu m;
  m.t = tKey;
  m.show = [&](const El& page) {
    root.replaceChildren();
    root.append(page);
    shown++;
  };
  m.back = [&] { backs++; };
  m.reload = [&] { reloads++; };
  m.game = "2.5.0";
  root.append(newMapSection(m));
  CHECK(root.querySelector(".newmap-new") && !root.querySelector(".newmap-site") && root.querySelectorAll(".newmap-map").size() == 0, "the section: New map, open a file – no maps yet");
  root.querySelector(".newmap-new").click();
  CHECK(shown == 1 && root.querySelector(".newmap-sheet"), "the sheet");
  const El name = root.querySelector(".newmap-name");
  CHECK(name && name.value() == "newMap.unnamed", "a name proposed");
  name.value("Hilltown");
  dom::native::dispatch(name, "input");
  choose(root, "newmap-size", "4");
  choose(root, "newmap-ground", "hills");
  choose(root, "newmap-cover", "grass");
  choose(root, "newmap-start", "edge");
  CHECK(root.querySelector(".newmap-size .on") && root.querySelector(".newmap-size .on").dataset("value") == "4", "4 km chosen");
  CHECK(root.querySelector(".newmap-name").value() == "Hilltown", "the name kept while the sheet is drawn anew");
  root.querySelector(".newmap-make").click();
  const std::vector<NewMapSpec> list = listNewMaps();
  CHECK(list.size() == 1 && list[0].name == "Hilltown" && list[0].size == 4 && list[0].ground == "hills" && list[0].cover == "grass" && list[0].startZ > 1900, "made as chosen");
  CHECK(!list.empty() && activeNewMap() == list[0].id && reloads == 1, "chosen, and the game loaded anew");
  CHECK(takeEditAfterLoad(), "… with the editor to open");
  if (list.empty()) return;
  // the menu again: the map, and the way back to the site's
  root.replaceChildren();
  root.append(newMapSection(m));
  CHECK(root.querySelectorAll(".newmap-map").size() == 1 && root.querySelector(".newmap-site"), "the map listed, and the site's map to go back to");
  root.querySelector(".newmap-map").click();
  CHECK(root.querySelector(".newmap-page"), "its page");
  root.querySelector(".newmap-save").click();
  CHECK(plat::native::savedFiles.size() == 1 && plat::native::savedFiles[0].name == "fahrsim-map-Hilltown.fspatch.json", "saved as a file (%s)", plat::native::savedFiles.empty() ? "" : plat::native::savedFiles[0].name.c_str());
  root.querySelector(".newmap-play").click();
  CHECK(backs == 1 && reloads == 1, "played already: back to the menu");
  root.replaceChildren();
  root.append(newMapSection(m));
  root.querySelector(".newmap-site").click();
  CHECK(activeNewMap().empty() && reloads == 2, "back to the site's map");
  // a map file opened from the menu
  const Bytes file = plat::native::savedFiles.empty() ? Bytes{} : plat::native::savedFiles[0].bytes;
  {
    patch::PatchStore s;
    ed::removeNewMapAll(list[0].id, s);
  }
  plat::native::filesToPick.emplace_back("fahrsim-map-Hilltown.fspatch.json", file);
  std::string said = "-";
  openNewMapFile(m, [&](const std::string& msg) { said = msg; });
  for (int i = 0; i < 20; i++) plat::native::pump();
  CHECK(said.empty() && activeNewMap() == list[0].id && reloads == 3, "a map file opened and played (%s)", said.c_str());
  root.remove();
}

void editorPanel() {
  clean();
  const NewMapSpec m = makeNewMap("Panel", 2, "flat", "meadow", "middle");
  saveNewMap(m);
  std::array<double, 2> view{120, -80};
  int changed = 0;
  ed::NewMapUiHost h;
  h.t = [](const std::string& key, const TrParams& p) { return ed::text(key, "en", p); };
  h.id = m.id;
  h.center = [&] { return view; };
  h.viewYaw = [] { return 1.5; };
  h.changed = [&](const NewMapSpec&) { changed++; };
  h.share = [&](const NewMapSpec& spec) {
    patch::PatchStore store;
    return ed::newMapShare(spec, store, lessonPatch("p-work00000002", newMapRegion(spec.id), spec.created, "W"), "2.5.0");
  };
  ed::NewMapUi ui(h);
  const El into = dom::el("div");
  ui.panel(into);
  CHECK(into.querySelector(".ed-nm-name") && into.querySelector(".ed-nm-name").value() == "Panel", "its name");
  CHECK(into.querySelector(".ed-nm-about") && into.querySelector(".ed-nm-about").textContent().find("2 km") != std::string::npos, "its size (%s)", into.querySelector(".ed-nm-about") ? into.querySelector(".ed-nm-about").textContent().c_str() : "");
  CHECK(!into.querySelector(".ed-nm-send"), "no server: no sending");
  CHECK(ui.startHere() && changed == 1, "the start put where the view looks");
  const std::optional<NewMapSpec> now = newMapById(m.id);
  CHECK(now && now->startX == 120 && now->startZ == -80 && now->startYaw == 1.5, "… kept with the map");
  view = {5000, 0};
  CHECK(!ui.startHere() && newMapById(m.id)->startX == 120, "not outside the map");
  const std::shared_ptr<patch::PatchDoc> doc = ui.saveFile();
  CHECK(doc && doc->ops.size() == 1 && plat::native::savedFiles.size() == 1, "saved as a file, with the work in progress");
  const El name = into.querySelector(".ed-nm-name");
  name.value("Panel two");
  dom::native::dispatch(name, "change");
  CHECK(newMapById(m.id)->name == "Panel two" && changed == 2, "renamed");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  numbers();
  loader();
  device();
  sharing();
  menu();
  editorPanel();
  clean();
  if (failures) {
    std::printf("editor_newmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_newmap_test: ok");
  return 0;
}
