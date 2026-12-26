// SPDX-License-Identifier: AGPL-3.0-only
// LINK: patch world core platform geo
/**
 * A patch listed in a map's index reaches the world as the map loads (docs/EDITOR.md 3.6):
 * map.json "patches" → patch::attach → MapLoader::patchChunk → World.  One that is switched
 * off, one that is not there and one that is broken are left out; the player's own apply
 * after the map's.
 */
#include <cassert>
#include <cstdio>
#include <map>
#include <memory>
#include <string>

#include "patch/attach.h"
#include "platform/native/native.h"
#include "spatial/grid.h"
#include "world/loader.h"
#include "world/worldjson.h"

using namespace fs;
using namespace fs::patch;

namespace {

class MemoryFiles : public MapFiles {
 public:
  std::map<std::string, std::string> files;
  Task<std::optional<Bytes>> bytes(std::string path) override {
    std::optional<Bytes> data;
    auto f = files.find(path);
    if (f != files.end()) data = Bytes(f->second.begin(), f->second.end());
    Resolver<std::optional<Bytes>> r;
    plat::soon([r, data = std::move(data)]() mutable { r.resolve(std::move(data)); });
    return r.task();
  }
};

/** one street of 200 m between two junctions, in the chunk whose corner is the world's origin */
std::shared_ptr<MemoryFiles> mapFiles(const std::string& patches) {
  WorldChunkJson c;
  NodeJson a, b;
  a.x = 100;
  a.z = 100;
  a.y = 50;
  a.o = 9000;
  b = a;
  b.x = 300;
  b.o = 9001;
  a.arms = {ArmJson{0, ROLE_NONE, -1, 0}};
  b.arms = {ArmJson{0, ROLE_NONE, -1, 0}};
  a.fr = {0};
  b.fr = {0};
  c.nodes = {{0, a}, {1, b}};
  EdgeJson e;
  e.a = 0;
  e.b = 1;
  e.c = RESIDENTIAL;
  e.n = "Schulstraße";
  e.p = {100, 50, 100, 200, 50, 100, 300, 50, 100};
  e.lf = e.lb = 1;
  e.lw = 3;
  e.w = 6;
  e.mf = e.mb = 50;
  e.o = 700;
  c.edges = {{0, e}};
  const int cx = gridIndex(100, CHUNK), cz = gridIndex(100, CHUNK);
  MapIndexJson index;
  index.version = 2;
  index.meta.name = "test";
  index.meta.generated = "2026-11-12T10:00:00.000Z";
  index.tiles = GridSet::of({}).toJSON();
  index.chunks = GridSet::of({{cx, cz}}).toJSON();
  index.nodes = 2;
  index.edges = 1;
  auto files = std::make_shared<MemoryFiles>();
  std::string text = jsonText(index);
  // (the list of patches as an admin writes it into the file)
  text.insert(text.size() - 1, ",\"patches\":" + patches);
  files->files["map.json"] = text;
  files->files["w/" + std::to_string(cx) + "_" + std::to_string(cz) + ".json.gz"] = jsonText(c);
  return files;
}

std::string patchOf(const char* id, const char* key, double v, double was) {
  return std::string("{\"fspatch\":1,\"id\":\"") + id + "\",\"title\":\"limit\",\"base\":[{\"region\":\"\",\"generated\":\"another build\"}],\"ops\":[" +
         "{\"op\":\"set\",\"t\":{\"k\":\"edge\",\"n\":5,\"osm\":[700,9000,9001],\"at\":[[150,100],[200,100],[250,100]],\"len\":200,\"cls\":11},\"v\":{\"" + key + "\":" + jsNumberText(v) +
         "},\"was\":{\"" + key + "\":" + jsNumberText(was) + "}}]}";
}

Task<void> listedPatchesReachTheWorld() {
  auto files = mapFiles(R"([{"file":"patches/p-listed01.fspatch.json","id":"p-listed01","title":"limit","on":true},
    {"file":"patches/p-listed02.fspatch.json","id":"p-listed02","on":false},
    {"file":"patches/p-missing1.fspatch.json","id":"p-missing1"},
    {"file":"patches/p-broken01.fspatch.json","id":"p-broken01"},
    {"file":"patches/p-listed03.fspatch","id":"p-listed03"}])");
  files->files["patches/p-listed01.fspatch.json"] = patchOf("p-listed01", "mf", 30, 50);
  files->files["patches/p-listed02.fspatch.json"] = patchOf("p-listed02", "mf", 10, 50);
  files->files["patches/p-broken01.fspatch.json"] = "{\"fspatch\": 99}";
  // (the container form, with a section it does not need)
  {
    PatchDoc d;
    assert(parsePatch(patchOf("p-listed03", "sl", 2, 0), d));
    d.sections.emplace_back("asset:x", Bytes{1, 2, 3});
    const Bytes packed = packPatch(d);
    files->files["patches/p-listed03.fspatch"] = std::string(packed.begin(), packed.end());
  }
  std::shared_ptr<MapLoader> map = co_await MapLoader::open(files);
  assert(map->listedPatches().size() == 5 && map->listedPatches()[1].on == false && map->listedPatches()[0].title == "limit");
  auto set = std::make_shared<PatchSet>();
  // the player's own patch, put in before the map is opened: it applies after the map's (and finds 30 where it saw 50)
  {
    auto own = std::make_shared<PatchDoc>();
    assert(parsePatch(patchOf("p-myown001", "mb", 20, 50), *own));
    set->add(own, true);
  }
  co_await attach(map, set);
  assert(set->generated == "2026-11-12T10:00:00.000Z");
  assert(set->patches.size() == 3 && set->patches[0].doc->id == "p-listed01" && set->patches[1].doc->id == "p-listed03" && set->patches[2].doc->id == "p-myown001" && set->patches[2].mine);
  co_await map->loadAll();
  const Edge* e = map->world.edges[0];
  assert(e && e->name == "Schulstraße");
  assert(e->maxF == 30 && e->maxB == 20 && e->swL == 2 && e->swR == 0 && e->lanesF == 1);
  assert(set->count(OpState::Applied) == 3 && set->count(OpState::Orphaned) == 0);

  // without any patch the map is as it was
  auto plain = mapFiles("[]");
  std::shared_ptr<MapLoader> bare = co_await MapLoader::open(plain);
  auto none = std::make_shared<PatchSet>();
  co_await attach(bare, none);
  co_await bare->loadAll();
  assert(bare->world.edges[0]->maxF == 50 && bare->world.edges[0]->swL == 0 && none->empty());
}

}  // namespace

int main() {
  plat::native::wait(listedPatchesReachTheWorld());
  std::puts("patch_load_test: ok");
  return 0;
}
