// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A fuel station's roof and the trees under it (game/serviceworld.cpp clearRoofs), on the small
 * map of editor_things.h: the tree under the roof is taken out of the tile – and the numbers the
 * world editor knows the trees by (UnpackedTile::treeIds) go with their trees.  With the numbers
 * left as they were, every later tree of such a tile carried its neighbour's number, and an edit
 * of one tree changed another (found on the real map: game_editor_things_test).
 */
#include <cmath>

#include "editor/pick.h"
#include "editor_things.h"
#include "engine/engine.h"
#include "game/serviceworld.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;

namespace {

/** a fuel station whose roof – of the building models – lies over the tree at 180, 100 */
std::string servicesFile() {
  Json roof = Json::makeObject();
  Json ring = Json::makeArray();
  for (double v : {170.0, 92.0, 190.0, 92.0, 190.0, 108.0, 170.0, 108.0}) ring.push(Json(v));
  roof.set("ring", ring);
  roof.set("y0", Json(50));
  roof.set("y1", Json(55.5));
  roof.set("src", Json("lod2"));
  Json roofs = Json::makeArray();
  roofs.push(roof);
  Json site = Json::makeObject();
  site.set("k", Json("fuel"));
  site.set("osm", Json("w1"));
  site.set("name", Json("Tankstelle"));
  site.set("x", Json(180));
  site.set("z", Json(100));
  site.set("roofs", roofs);
  Json sites = Json::makeArray();
  sites.push(site);
  Json file = Json::makeObject();
  file.set("v", Json(1));
  file.set("map", Json(BUILD));
  file.set("attribution", Json::makeArray());
  file.set("sites", sites);
  return jsonText(file);
}

std::vector<float> treesOf(LoadedTile& t) {
  const SectionArray* a = t.data.get("trees");
  return a ? a->f32 : std::vector<float>();
}

}  // namespace

int main() {
  forgetDevice();
  Place p;
  p.files->files["services.json.gz"] = servicesFile();
  const std::shared_ptr<Group> scene = make<Group>();
  ServiceHost host;
  host.scene = scene.get();
  host.map = p.map;
  ServiceWorld services(host);
  plat::native::wait(services.load());
  CHECK(services.sites().size() == 1 && services.sites()[0].roofs.size() == 1, "the station is read (%zu)", services.sites().size());
  // as the game does: the stations' code sees every tile that comes
  ServiceWorld* s = &services;
  p.tiles->onTile([s](LoadedTile& t, bool loaded) { s->tile(t, loaded); });

  LoadedTile& tile = p.west();
  CHECK(treesOf(tile).size() == 10 && tile.data.treeIds == std::vector<int32_t>({0, 1}), "two trees as the file has them, each with its number");
  services.tile(tile, true);
  const std::vector<float> trees = treesOf(tile);
  CHECK(trees.size() == 5 && std::abs(trees[0] - 220) < 0.1, "the tree under the roof is out (%zu left)", trees.size() / 5);
  CHECK(tile.data.treeIds == std::vector<int32_t>({1}), "its number went with it: the tree that stays is the file's second (%zu numbers, the first %d)", tile.data.treeIds.size(),
        tile.data.treeIds.empty() ? -9 : tile.data.treeIds[0]);
  const PickWorld w{p.tiles.get(), &p.map->world, p.set.get()};
  const Thing tree = treeThing(tile, 0, p.set.get());
  const std::optional<Thing> again = findThing(tree.ref, w);
  CHECK(tree.ref.n == 1 && again && std::abs(again->x - 220) < 0.1, "found again by its own number, where it stands");

  // an edit of the tree that stays changes that tree – the tile made anew, the roof cleared again
  {
    Editor ed(p.host(nullptr));
    CHECK(ed.tap(above(220, 100), DOWN) && ed.selected->kind == "tree" && std::abs(ed.selected->x - 220) < 0.1, "the tree beside the station is selected");
    const double h = ed.selected->record.at("h").asNum();
    CHECK(ed.set("h", Json(h + 5)), "its height changed");
    const std::vector<float> now = treesOf(p.west());
    CHECK(now.size() == 5 && std::abs(now[0] - 220) < 0.1 && std::abs(now[3] - (h + 5)) < 0.01, "that tree is higher, and still the only one (%zu trees, %.1f m – was %.1f)", now.size() / 5, now.size() >= 5 ? now[3] : 0.0, h);
    CHECK(p.west().data.treeIds == std::vector<int32_t>({1}), "numbered as before");
    CHECK(p.set->count(patch::OpState::Orphaned) == 0, "nothing lost: %s", p.set->reportText().c_str());
    CHECK(ed.undo() && std::abs(treesOf(p.west())[3] - h) < 0.01, "and back");
  }

  if (failures) {
    std::printf("service_roofs_test: %d failed\n", failures);
    return 1;
  }
  std::printf("service_roofs_test: ok\n");
  return 0;
}
