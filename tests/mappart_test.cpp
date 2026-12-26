// SPDX-License-Identifier: AGPL-3.0-only
// LINK: world core platform geo
/**
 * 2.3 (T1): a map's parts (world/mappart.h; docs/BAKE.md).
 *
 *  - tars written and read again (long names, empty files), gzip both ways;
 *  - the kinds of parts and the one chosen: the newest modified by default, `base` none, a number that one,
 *    `unstable` the newest test build;
 *  - a part read: its manifest (codecs, what fs_bake says), its tiles and map files, codecs it cannot decode;
 *  - a map whose index lists parts: the chunk of the chosen part reaches the world (before the patches), the counts
 *    of roads and junctions it says, the net diff over the map's net, its tiles served to the tile manager's fetch;
 *    a part that is missing or broken is left out.
 */
#include <cassert>
#include <cstdio>
#include <map>
#include <memory>
#include <string>

#include "platform/native/native.h"
#include "spatial/grid.h"
#include "world/loader.h"
#include "world/mappart.h"
#include "world/netdiff.h"
#include "world/netfile.h"
#include "world/tilefmt.h"
#include "world/worldjson.h"

using namespace fs;

namespace {

class MemoryFiles : public MapFiles {
 public:
  std::map<std::string, Bytes> files;
  int asked = 0;
  Task<std::optional<Bytes>> bytes(std::string path) override {
    asked++;
    std::optional<Bytes> data;
    auto f = files.find(path);
    if (f != files.end()) data = plat::isGzip(f->second) ? plat::gunzip(f->second) : f->second;
    Resolver<std::optional<Bytes>> r;
    plat::soon([r, data = std::move(data)]() mutable { r.resolve(std::move(data)); });
    return r.task();
  }
};

Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }

WorldChunkJson street(const std::string& name) {
  WorldChunkJson c;
  NodeJson a, b;
  a.x = 100;
  a.z = 100;
  a.y = 50;
  b = a;
  b.x = 300;
  a.arms = {ArmJson{0, ROLE_NONE, -1, 0}};
  b.arms = {ArmJson{0, ROLE_NONE, -1, 0}};
  a.fr = {0};
  b.fr = {0};
  c.nodes = {{0, a}, {1, b}};
  EdgeJson e;
  e.a = 0;
  e.b = 1;
  e.c = RESIDENTIAL;
  e.n = name;
  e.p = {100, 50, 100, 200, 50, 100, 300, 50, 100};
  e.lf = e.lb = 1;
  e.lw = 3;
  e.w = 6;
  e.mf = e.mb = 50;
  c.edges = {{0, e}};
  return c;
}

NetData net(uint8_t speed) {
  NetData d;
  d.nodeX = {100, 300};
  d.nodeZ = {100, 100};
  d.edgeA = {0};
  d.edgeB = {1};
  d.edgeLen = {200};
  d.edgeCls = {static_cast<uint8_t>(RESIDENTIAL)};
  d.wayKind = {0, 0};
  d.waySpeed = {speed, speed};
  d.first = {0, 0, 0};
  d.polyFirst = {0, 0};
  return d;
}

const std::string CHUNK_PATH = "w/" + std::to_string(gridIndex(100, CHUNK)) + "_" + std::to_string(gridIndex(100, CHUNK)) + ".json.gz";
const std::string TILE_KEY = tileKey(gridIndex(100, TILE), gridIndex(100, TILE));

/** a part: the street under another name, the tile's bytes, the net with another speed as a diff, what fs_bake says */
Bytes partBytes(const std::string& name, uint8_t speed, int edges) {
  const std::string chunk = jsonText(street(name));
  Json manifest;
  assert(Json::parse(R"({"type":"modified","tiles":{")" + TILE_KEY + R"(":"gzip"},"maps":{")" + CHUNK_PATH +
                         R"(":"gzip","net.bin.gz":"identity"},"bake":{"generated":"g1","patches":["p-test0001"],"edges":[0],"gone":[],"edgeCount":)" +
                         std::to_string(edges) + R"(,"nodes":7,"structure":true}})",
                     manifest));
  const std::string m = manifest.stringify();
  return writeTar({TarFile{"manifest.json", text(m)}, TarFile{TILE_KEY, gzipBytes(text("tile of " + name))}, TarFile{CHUNK_PATH, gzipBytes(text(chunk))},
                   TarFile{"net.bin.gz", packNetDiff(netDiff(net(50), net(speed)))}});
}

std::shared_ptr<MemoryFiles> mapFiles(const std::string& parts) {
  MapIndexJson index;
  index.version = 2;
  index.meta.name = "test";
  index.meta.generated = "g1";
  index.tiles = GridSet::of({{gridIndex(100, TILE), gridIndex(100, TILE)}}).toJSON();
  index.chunks = GridSet::of({{gridIndex(100, CHUNK), gridIndex(100, CHUNK)}}).toJSON();
  index.nodes = 2;
  index.edges = 1;
  std::string t = jsonText(index);
  t.insert(t.size() - 1, ",\"parts\":" + parts);
  auto files = std::make_shared<MemoryFiles>();
  files->files["map.json"] = text(t);
  files->files[CHUNK_PATH] = text(jsonText(street("Schulstraße")));
  files->files["net.bin.gz"] = packNet(net(50));
  files->files[tilePath(TILE_KEY)] = text("the map's own tile");
  files->files["parts/1.tar"] = partBytes("Erste", 30, 3);
  files->files["parts/2.tar"] = partBytes("Zweite", 20, 5);
  files->files["parts/3.tar"] = partBytes("Dritte", 10, 9);
  return files;
}

const char* const PARTS = R"([{"n":2,"file":"parts/2.tar","type":"modified","tiles":["x"],"maps":[]},
  {"n":1,"file":"parts/1.tar","type":"stable"},{"n":3,"file":"parts/3.tar","type":"unstable"}])";

Task<void> mapWithParts() {
  // the default: the newest modified one (2)
  setPartChoice("");
  {
    std::shared_ptr<MapLoader> map = co_await MapLoader::open(mapFiles(PARTS));
    assert(map->part && map->part->n == 2 && map->part->type == "modified");
    assert(map->mapEdges == 5 && map->mapNodes == 7 && map->part->bake.edges == std::vector<int>{0} && map->part->bake.structure);
    co_await map->loadAll();
    assert(map->world.edges[0] && map->world.edges[0]->name == "Zweite");
    std::shared_ptr<const NetData> n = co_await map->net();
    assert(n && n->waySpeed[0] == 20 && n->waySpeed[1] == 20);
    // the tiles: the part's for those it holds, the map's (by `next`) for the others
    int nexts = 0;
    auto fetch = partTileFetch(map->part, [&nexts](std::string url) -> Task<plat::Response> {
      nexts++;
      plat::Response r;
      r.status = 404;
      co_return r;
    });
    plat::Response r = co_await fetch("https://x/map/" + tilePath(TILE_KEY) + "?v=1");
    assert(r.ok() && r.text() == "tile of Zweite" && nexts == 0);
    r = co_await fetch("https://x/map/tiles/1_1.fsb");
    assert(!r.ok() && nexts == 1);
    // (the loader's files: the tile from the part too)
    std::optional<Bytes> t = co_await map->files()->bytes(tilePath(TILE_KEY));
    assert(t && std::string(t->begin(), t->end()) == "tile of Zweite");
  }
  // a number: that one; base: none; unstable: the newest test build
  setPartChoice("1");
  {
    std::shared_ptr<MapLoader> map = co_await MapLoader::open(mapFiles(PARTS));
    assert(map->part && map->part->n == 1 && map->mapEdges == 3);
    co_await map->loadAll();
    assert(map->world.edges[0]->name == "Erste");
  }
  setPartChoice("base");
  {
    std::shared_ptr<MapLoader> map = co_await MapLoader::open(mapFiles(PARTS));
    assert(!map->part && map->mapEdges == 1);
    co_await map->loadAll();
    assert(map->world.edges[0]->name == "Schulstraße");
    std::shared_ptr<const NetData> n = co_await map->net();
    assert(n && n->waySpeed[0] == 50);
  }
  setPartChoice("unstable");
  {
    std::shared_ptr<MapLoader> map = co_await MapLoader::open(mapFiles(PARTS));
    assert(map->part && map->part->n == 3);
  }
  setPartChoice("");
  // a part that is not there, or not a tar: the map without it
  {
    auto files = mapFiles(R"([{"n":4,"file":"parts/4.tar"}])");
    std::shared_ptr<MapLoader> map = co_await MapLoader::open(files);
    assert(!map->part);
    files->files["parts/4.tar"] = text("not a tar at all");
    map = co_await MapLoader::open(files);
    assert(!map->part);
    co_await map->loadAll();
    assert(map->world.edges[0]->name == "Schulstraße");
  }
  // a net diff made against another network: the map's own net
  {
    auto files = mapFiles(PARTS);
    NetData other = net(50);
    other.edgeA = {0, 1};
    other.edgeB = {1, 0};
    other.edgeLen = {200, 200};
    other.edgeCls = {1, 1};
    other.wayKind = {0, 0, 0, 0};
    other.waySpeed = {50, 50, 50, 50};
    other.first = {0, 0, 0, 0, 0};
    other.polyFirst = {0, 0, 0};
    files->files["net.bin.gz"] = packNet(other);
    std::shared_ptr<MapLoader> map = co_await MapLoader::open(files);
    std::shared_ptr<const NetData> n = co_await map->net();
    assert(n && n->edgeA.size() == 2 && n->waySpeed[0] == 50);
  }
  // a map without parts reads its index as before
  {
    std::shared_ptr<MapLoader> map = co_await MapLoader::open(mapFiles("[]"));
    assert(!map->part && map->mapEdges == 1);
  }
}

}  // namespace

int main() {
  // --- tar ---
  {
    const std::string longName = "w/" + std::string(120, 'a') + "/b.json.gz";
    const std::vector<TarFile> in{{"manifest.json", text("{}")}, {"412_398", Bytes(513, 7)}, {"empty", {}}, {longName, text("long")}};
    const Bytes tar = writeTar(in);
    assert(tar.size() % 512 == 0);
    const std::vector<TarEntry> out = readTar(tar);
    assert(out.size() == 4);
    for (size_t i = 0; i < 4; i++) {
      assert(out[i].path == in[i].path && out[i].size == in[i].data.size());
      assert(Bytes(tar.begin() + static_cast<long>(out[i].offset), tar.begin() + static_cast<long>(out[i].offset + out[i].size)) == in[i].data);
    }
    assert(readTar(text("no tar")).empty());
    const Bytes plain = text(std::string(10000, 'x') + "the end");
    const Bytes gz = gzipBytes(plain);
    assert(plat::isGzip(gz) && gz.size() < plain.size() / 10 && plat::gunzip(gz) == plain);
  }
  // --- kinds and the choice ---
  {
    assert(parsePartType("base") == "base" && parsePartType("Original") == "base" && parsePartType("dev") == "unstable" && parsePartType("") == "modified" &&
           parsePartType("whatever") == "modified");
    Json j;
    assert(Json::parse(PARTS, j));
    const std::vector<PartEntry> parts = parseParts(j);
    assert(parts.size() == 3 && parts[0].n == 1 && parts[0].type == "modified" && parts[1].n == 2 && parts[2].type == "unstable" && parts[1].tiles == std::vector<std::string>{"x"});
    assert(choosePart(parts, "")->n == 2 && choosePart(parts, "modified")->n == 2 && !choosePart(parts, "base") && choosePart(parts, "1")->n == 1 &&
           choosePart(parts, "3")->n == 3 && choosePart(parts, "unstable")->n == 3 && choosePart(parts, "7")->n == 2);
    assert(!choosePart({}, ""));
    PartEntry e = parts[1];
    e.patches = {"p-a"};
    const std::vector<PartEntry> again = parseParts(Json::parse("[" + partEntryJson(e).stringify() + "]", j) ? j : Json());
    assert(again.size() == 1 && again[0].n == 2 && again[0].file == "parts/2.tar" && again[0].patches == e.patches);
  }
  // --- a part read ---
  {
    std::shared_ptr<MapPart> p = MapPart::fromBytes(2, "parts/2.tar", partBytes("Zweite", 20, 5));
    assert(p && p->type == "modified" && p->tiles() == std::vector<std::string>{TILE_KEY} && p->maps().size() == 2 && p->hasMap(CHUNK_PATH) && p->hasMap("net.bin.gz"));
    assert(p->hasTile(TILE_KEY) && !p->hasTile("1_1") && p->bake.patches == std::vector<std::string>{"p-test0001"} && p->bake.edgesCount == 5);
    std::optional<Bytes> t = p->file(TILE_KEY);
    assert(t && std::string(t->begin(), t->end()) == "tile of Zweite");
    std::string codec;
    assert(p->stored(TILE_KEY, &codec) && codec == "gzip" && plat::isGzip(*p->stored(TILE_KEY)));
    assert(!p->file("nothing"));
    // without a manifest: tiles and map files by their names, codecs by their bytes
    std::shared_ptr<MapPart> q = MapPart::fromBytes(5, "x.tar", writeTar({{TILE_KEY, gzipBytes(text("t"))}, {CHUNK_PATH, text("{}")}, {"far.bin.gz", text("f")}}));
    assert(q && q->type == "modified" && q->tiles() == std::vector<std::string>{TILE_KEY} && q->maps().size() == 2 && q->file(TILE_KEY) == text("t"));
    // a codec this game cannot decode
    std::shared_ptr<MapPart> z = MapPart::fromBytes(6, "z.tar", writeTar({{"manifest.json", text(R"({"tiles":{"1_1":"lzma2"}})")}, {"1_1", text("xx")}}));
    assert(z && z->hasTile("1_1") && !z->file("1_1"));
    assert(!MapPart::fromBytes(7, "none", text("plain")));
    assert(tileKeyOfPath("https://a/b/tiles/412_398.fsb?v=2") == "412_398" && tileKeyOfPath("w/1_1.json.gz").empty());
    BakeInfo b;
    b.generated = "g";
    b.over = 3;
    b.patches = {"p-1", "p-2"};
    b.edges = {4, 9};
    b.gone = {2};
    b.nodes = 11;
    b.edgesCount = 12;
    b.structure = true;
    const BakeInfo c = bakeInfoOf(bakeInfoJson(b));
    assert(c.generated == "g" && c.over == 3 && c.patches == b.patches && c.edges == b.edges && c.gone == b.gone && c.nodes == 11 && c.edgesCount == 12 && c.structure);
  }
  plat::native::wait(mapWithParts());
  std::puts("mappart_test: ok");
  return 0;
}
