// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.3 (T1): patches baked into a modified part (editor/bake.h, tools/dev/fs_bake; docs/BAKE.md) – on the small
 * made-up map of tests/editor_things.h (a street, a tile with signs, trees, parked cars, two houses and paint).
 *
 *  - which operations stage 1 bakes, and how an area's rules asked by place and a thing's collision switch are split off;
 *  - a patch with a bit of everything baked: what is baked and what stays (an overlay patch beside the part, with the
 *    numbers of the tiles' lists taken out of its refs), the tiles and chunks written, the tile that nothing changed
 *    left out, a new layer of the tile (its ground made anew where it had none), the cover raster;
 *  - **the proof**: the map with the patch as the overlay and the map with the part (and the rest as the overlay)
 *    are the same world – the network, the lists, the triangles of every layer, the collisions, the rasters;
 *  - the map with the part opened as the game opens it: the newest part, its records and tiles;
 *  - a second bake over the first: the new part holds the first one's tiles too, says which part it was baked over and
 *    which patches it holds – proven the same way.
 */
#include <fstream>

#include "editor/bake.h"
#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor_things.h"
#include "patch/assets.h"
#include "patch/attach.h"
#include "patch/terrain.h"
#include "world/mappart.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;

namespace {

std::shared_ptr<patch::PatchDoc> patchOf(const std::string& id, const std::string& ops) {
  auto d = std::make_shared<patch::PatchDoc>();
  std::string why;
  const std::string text = R"({"fspatch":1,"id":")" + id + R"(","title":"bake )" + id + R"(","base":[{"region":"","generated":")" + BUILD + R"("}],"ops":[)" + ops + "]}";
  if (!patch::parsePatch(text, *d, &why)) std::printf("FAIL the patch %s: %s\n", id.c_str(), why.c_str());
  return d;
}

/** the made-up map as files of a folder: its index names both tiles, which lie beside it */
std::shared_ptr<MemoryFiles> folder() {
  built = true;
  std::shared_ptr<MemoryFiles> files = mapFiles();
  MapIndexJson index;
  jsonParse(files->files["map.json"], index);
  index.tiles = GridSet::of({{IX, IZ}, {IX + 1, IZ}}).toJSON();
  files->files["map.json"] = jsonText(index);
  for (const bool west : {true, false}) {
    const Bytes b = tileBytes(west);
    files->files[tilePath(tileKey(west ? IX : IX + 1, IZ))] = std::string(b.begin(), b.end());
  }
  return files;
}

std::string at(const BakeResult& r, bool left) {
  std::string s;
  for (const BakeOp& o : left ? r.left : r.baked) s += (s.empty() ? "" : " ") + std::to_string(o.op);
  return s;
}

}  // namespace

int main() {
  const std::string WEST = tileKey(IX, IZ), EAST = tileKey(IX + 1, IZ);
  // --- which operations stage 1 bakes ---
  {
    std::shared_ptr<patch::PatchDoc> d = patchOf("p-split001", R"({"op":"area","id":"a","p":[0,0,10,0,10,10],"rule":{"zone":30,"traffic":0.5,"people":0}},
      {"op":"area","id":"b","p":[0,0,10,0,10,10],"rule":{"traffic":2}},
      {"op":"set","t":{"k":"sign","n":1},"v":{"h":2,"col":0},"was":{"h":1,"col":1}},
      {"op":"set","t":{"k":"tree","n":1},"v":{"col":0}},
      {"op":"content","id":"n","k":"note","v":{"x":1,"z":2,"text":"x"}},
      {"op":"set","t":{"k":"building","n":1},"v":{"h":9}},
      {"op":"del","t":{"k":"building","n":1}},
      {"op":"hide","t":{"k":"sign","n":0}},
      {"op":"split","id":"s","t":{"k":"edge","n":0},"v":{"s":5}},
      {"op":"add","id":"c","k":"collider","v":{"x":1,"z":1}})");
    patch::PatchDoc baked, rest;
    std::vector<size_t> bi, ri;
    std::vector<std::string> why;
    splitForBake(*d, baked, bi, rest, ri, why);
    // (2.4.0, lane B: a building changed is baked too – tests/bake_buildings_test.cpp)
    CHECK(bi == (std::vector<size_t>{0, 2, 5, 6, 8}), "baked: the area's zone, the sign's height, the building changed and deleted, the split (%zu)", bi.size());
    CHECK(ri == (std::vector<size_t>{0, 1, 2, 3, 4, 7, 9}) && why.size() == ri.size(), "left: the rest (%zu)", ri.size());
    CHECK(baked.ops[0].rule.object.size() == 1 && baked.ops[0].rule.at("zone").asNum() == 30 && rest.ops[0].rule.object.size() == 2 && rest.ops[0].rule.has("traffic"),
          "the area split by its rules");
    CHECK(baked.ops[1].v.object.size() == 1 && baked.ops[1].v.has("h") && !baked.ops[1].was.has("col") && rest.ops[2].v.object.size() == 1 && rest.ops[2].v.has("col"),
          "the sign's change and its collision switch apart");
  }

  std::shared_ptr<MemoryFiles> files = folder();
  // the refs of a house and of the paint, as the editor makes them
  patch::Ref house, paint;
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t && buildingCount(*t) == 2, "the tile with its houses");
    if (t) house = buildingThing(*t, 1, 255, 56, 155).ref;
    paint = paintThing(160, 50, 300, 1.5).ref;
  }
  const std::string K = "\"" + WEST + "\"";
  std::shared_ptr<patch::PatchDoc> p1 = patchOf("p-bake0001", R"({"op":"set","t":{"k":"edge","n":0,"osm":[700,9000,9001]},"v":{"mf":30,"sl":2.5},"was":{"mf":50,"sl":0}},
    {"op":"add","id":"s1","k":"sign","v":{"x":150,"z":280,"yaw":1.5,"s":["274-30"],"h":2.2}},
    {"op":"del","t":{"k":"sign","tile":)" + K + R"(,"n":0,"at":[[100,100]],"code":"274-50"}},
    {"op":"add","id":"t1","k":"tree","v":{"x":200,"z":150,"h":12,"kind":1}},
    {"op":"add","id":"c1","k":"parked","v":{"x":230,"z":305,"yaw":1.5708,"model":0,"colour":1}},
    {"op":"set","t":{"k":"parked","tile":)" + K + R"(,"n":0,"at":[[200,305]]},"v":{"colour":5},"was":{"colour":2}},
    {"op":"area","id":"a1","p":[60,60,140,60,140,140,60,140],"rule":{"cover":"bare","traffic":0.5}},
    {"op":"content","id":"n1","k":"note","v":{"x":200,"z":200,"text":"look here"}},
    {"op":"add","id":"k1","k":"collider","v":{"x":120,"z":200,"shape":"box","w":2,"l":2,"h":1}},
    {"op":"hide","t":{"k":"sign","tile":)" + K + R"(,"n":1,"at":[[150,296]],"code":"205"}},
    {"op":"set","t":{"k":"sign","tile":)" + K + R"(,"n":1,"at":[[150,296]],"code":"205"},"v":{"h":2.6,"col":0},"was":{"h":2.2,"col":1}},
    {"op":"set","t":{"k":"sign","tile":)" + K + R"(,"at":[[400,450]],"code":"306"},"v":{"h":3},"was":{"h":2}})");
  {
    patch::Op del;
    del.op = "del";
    del.t = house;
    p1->ops.push_back(del);
    del.t = paint;
    p1->ops.push_back(del);
    // (R5) the ground of the tile's north-west corner two metres down – below the grid's lowest height
    patch::HeightPatch hp;
    hp.tile = WEST;
    hp.w = hp.h = 2;
    hp.cm = {-200, -200, -200, -100};
    p1->ops.push_back(patch::heightOp(hp));
  }
  std::vector<std::shared_ptr<const patch::PatchDoc>> one{p1};
  BakeOptions o1;
  o1.n = 1;
  o1.title = "first";
  const BakeResult r1 = plat::native::wait(bake(files, one, o1));
  CHECK(r1.ok, "baked (%s)", r1.error.c_str());
  CHECK(at(r1, false) == "0 1 2 3 4 5 6 10 12 13 14", "the operations baked: %s", at(r1, false).c_str());
  CHECK(at(r1, true) == "6 7 8 9 10 11", "the operations left: %s", at(r1, true).c_str());
  for (const BakeOp& o : r1.left) std::printf("  left %zu %s: %s\n", o.op, o.what.c_str(), o.why.c_str());
  for (const std::string& n : r1.notes) std::printf("  note: %s\n", n.c_str());
  CHECK(r1.tilesWritten == std::vector<std::string>{WEST}, "the west tile written, the east one (nothing changed there) not (%zu)", r1.tilesWritten.size());
  CHECK(r1.chunksWritten.size() == 1 && r1.entry.maps.size() == 1 && r1.entry.maps[0] == "w/" + r1.chunksWritten[0] + ".json.gz", "the street's chunk written");
  CHECK(r1.entry.n == 1 && r1.entry.file == "parts/1.tar" && r1.entry.type == "modified" && r1.entry.tiles == std::vector<std::string>{WEST} && r1.entry.patches == std::vector<std::string>{"p-bake0001"},
        "its entry for the index");
  CHECK(r1.info.edges == std::vector<int>{0} && r1.info.gone.empty() && !r1.info.structure && r1.info.edgesCount == 1 && r1.info.nodes == 2, "what it says of the network");
  CHECK(r1.rest.size() == 1 && r1.rest[0]->id == "p-bake0001-rest" && r1.rest[0]->ops.size() == 6, "the rest: one patch of six operations (%zu)", r1.rest.empty() ? 0 : r1.rest[0]->ops.size());
  if (r1.rest.size() == 1 && r1.rest[0]->ops.size() == 6) {
    const patch::PatchDoc& rest = *r1.rest[0];
    CHECK(rest.ops[0].op == "area" && rest.ops[0].rule.object.size() == 1 && rest.ops[0].rule.has("traffic"), "the area's traffic stays");
    CHECK(rest.ops[3].op == "hide" && rest.ops[3].t.n == -1 && rest.ops[4].t.n == -1 && rest.ops[4].v.object.size() == 1 && rest.ops[4].v.has("col"),
          "the sign's switch stays, named by its place only");
    CHECK(rest.more.at("bakeRest").at("patch").asStr() == "p-bake0001" && rest.more.at("bakeRest").at("part").asNum() == 1, "the rest says where it comes from");
  }
  // the part as a tar, read back
  {
    std::shared_ptr<MapPart> part = MapPart::fromBytes(1, "parts/1.tar", r1.tar());
    CHECK(part && part->hasTile(WEST) && part->maps().size() == 1 && part->bake.patches == std::vector<std::string>{"p-bake0001"}, "the tar");
  }
  // the proof: the same world
  {
    size_t shots = 0;
    const std::string diff = plat::native::wait(proveBake(files, one, r1, &shots));
    CHECK(diff.empty() && shots == 2, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
  }
  // the map with the part, as the game opens it (the newest part, nothing as the overlay)
  std::shared_ptr<MapFiles> withOne = filesWithPart(files, r1);
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(withOne, {}));
    CHECK(w->map->part && w->map->part->n == 1, "the part is read");
    plat::native::wait(w->loadAround(200, 300, 500));
    const Edge* e = w->map->world.edges[0];
    CHECK(e && e->maxF == 30 && e->swL == 2.5, "the street as the patch made it");
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t, "the west tile");
    if (t) {
      std::string plates;
      for (const SignPost& s : t->header.signs) plates += s.s[0] + " ";
      CHECK(plates == "205 274-30 ", "its signs: %s", plates.c_str());
      CHECK(t->data.get("trees") && t->data.get("trees")->f32.size() == 15, "three trees");
      CHECK(t->data.parkedCars().size() == 3 && t->data.parkedCars()[0].colour == 5, "three cars, the first of another colour");
      CHECK(buildingCount(*t) == 1, "one house");
      CHECK(t->cover[0] != 0, "the cover of the area");
      CHECK(t->header.terrainMin < 48.01 && std::abs(t->heights[0] - 48) < 0.05 && std::abs(t->heights[24] - 50) < 0.05, "the ground lowered (%.2f, %.2f)", t->header.terrainMin, t->heights[0]);
      CHECK(t->overlays.empty() && t->fullIndex.empty(), "nothing made anew, nothing masked: it is all in the tile");
    }
  }
  // a second bake over the first: a sign in the east tile
  std::shared_ptr<patch::PatchDoc> p2 = patchOf("p-bake0002", R"({"op":"add","id":"s","k":"sign","v":{"x":600,"z":100,"yaw":0,"s":["206"],"h":2}})");
  std::vector<std::shared_ptr<const patch::PatchDoc>> two{p2};
  BakeOptions o2;
  o2.n = 2;
  const BakeResult r2 = plat::native::wait(bake(withOne, two, o2));
  CHECK(r2.ok && r2.tilesWritten == std::vector<std::string>{EAST} && r2.rest.empty(), "the second bake: the east tile");
  CHECK(r2.entry.tiles == (std::vector<std::string>{WEST, EAST}) || r2.entry.tiles == (std::vector<std::string>{EAST, WEST}), "it holds the first one's tile too");
  CHECK(r2.entry.maps.size() == 1 && r2.info.over == 1 && r2.info.patches == (std::vector<std::string>{"p-bake0001", "p-bake0002"}) && r2.info.edges == std::vector<int>{0},
        "what it was baked over");
  {
    const std::string diff = plat::native::wait(proveBake(withOne, two, r2));
    CHECK(diff.empty(), "the second part is the first with the second patch:\n%s", diff.c_str());
  }
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(filesWithPart(withOne, r2), {}));
    CHECK(w->map->part && w->map->part->n == 2, "the newest part is read");
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t && t->header.signs.size() == 2 && buildingCount(*t) == 1, "the west tile as the first bake made it");
    t = plat::native::wait(w->loadTile(EAST));
    CHECK(t && t->header.signs.size() == 1 && t->header.signs[0].s[0] == "206", "the east tile with its sign");
  }
  // --- (B4, lane G) a model imported into the library and put down: its bytes beside the tiles in the part, made
  // known to a game that opens the map with the part (patch::attach) ---
  {
    std::ifstream f("tests/fixtures/assets/crate.glb", std::ios::binary);
    const Bytes glb((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    patch::AssetMeta m;
    m.kind = "model";
    m.name = "crate";
    m.mime = "model/gltf-binary";
    m.box = {-0.5, 0, -0.5, 0.5, 1.5, 0.5};
    m.triangles = 24;
    m.licence.spdx = "CC0-1.0";
    m.licence.own = true;
    const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(m, glb, false);
    CHECK(kept.has_value(), "the crate kept");
    if (kept) {
      const std::string id = kept->id;
      std::shared_ptr<patch::PatchDoc> p3 = patchOf("p-bake0003", R"({"op":"add","id":"m","k":"object","v":{"k":"model","a":")" + id + R"(","s":2,"x":120,"z":80,"yaw":0}})");
      patch::describe(*p3);
      patch::bundleAssets(*p3);
      CHECK(p3->sections.size() == 1, "the patch carries the crate");
      // (the bake knows the asset only from the patch's file)
      patch::Assets::get().clear();
      std::shared_ptr<MapFiles> withTwo = filesWithPart(withOne, r2);
      BakeOptions o3;
      o3.n = 3;
      const BakeResult r3 = plat::native::wait(bake(withTwo, {p3}, o3));
      CHECK(r3.ok && r3.tilesWritten == std::vector<std::string>{WEST} && r3.rest.empty(), "the third bake: the model in the west tile");
      bool inTar = false;
      for (const TarFile& t : r3.files) inTar = inTar || (t.path == "assets/" + id && t.data == glb);
      CHECK(inTar, "the crate's bytes in the part");
      std::shared_ptr<MapPart> part = MapPart::fromBytes(3, "parts/3.tar", r3.tar());
      CHECK(part && part->manifest.at("assets").isArray() && part->manifest.at("assets").array.size() == 1 && part->manifest.at("assets").array[0].at("in").asStr() == "part:assets/" + id,
            "listed in its manifest");
      const std::string diff = plat::native::wait(proveBake(withTwo, {p3}, r3));
      CHECK(diff.empty(), "proven:\n%s", diff.c_str());
      // a game that opens the map: the newest part, its asset known
      auto set = std::make_shared<patch::PatchSet>();
      auto loader = plat::native::wait(MapLoader::open(filesWithPart(withTwo, r3)));
      CHECK(loader->part && loader->part->n == 3, "the part is read");
      plat::native::wait(patch::attach(loader, set));
      CHECK(patch::Assets::get().bytes(id) && *patch::Assets::get().bytes(id) == glb && patch::Assets::get().mine().empty(), "the game has the crate (not as the player's)");
      std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(filesWithPart(withTwo, r3), {}));
      LoadedTile* t = plat::native::wait(w->loadTile(WEST));
      bool model = false;
      if (t)
        for (const TileObject& o : t->header.objects) model = model || (o.k == "model" && o.a == id && o.s == 2.0);
      CHECK(model, "the model in the baked tile, with its size");
    }
  }
  // --- (lane H) a taper rule at a joint whose road reaches into the next chunk: the rule is not baked (it lives in the
  //     patch left beside the part); the map with the part has the taper on the road whichever chunk comes first; and
  //     the proof would see a part whose two copies of a road differ ---
  {
    // A 100 m west of the border of two chunks, the joint N 100 m east of it and B 300 m east.  E0 A → N, three lanes;
    // E1 N → B, two.
    const int cw = gridIndex(100, CHUNK), cz = gridIndex(300, CHUNK);
    const double X = gridStart(cw + 1, CHUNK);
    const std::string KW = tileKey(cw, cz), KE = tileKey(cw + 1, cz);
    WorldChunkJson c0, c1;
    const auto nodeAt = [](double x, std::vector<int> arms) {
      NodeJson n;
      n.x = x;
      n.z = 300;
      n.y = 50;
      for (int e : arms) {
        n.arms.push_back(ArmJson{e, ROLE_NONE, -1, 0});
        n.fr.push_back(0);
      }
      return n;
    };
    const auto road = [](int a, int b, double x0, double x1, double w, int lanesF) {
      EdgeJson e;
      e.a = a;
      e.b = b;
      e.c = PRIMARY;
      e.q = packEdgePoints({x0, 50, 300, (x0 + x1) / 2, 50, 300, x1, 50, 300});
      e.lf = lanesF;
      e.lb = 1;
      e.lw = 3.25;
      e.w = w;
      e.mf = e.mb = 100;
      return e;
    };
    EdgeJson e0 = road(0, 1, X - 100, X + 100, 9.75, 2), e1 = road(1, 2, X + 100, X + 300, 6.5, 1);
    e0.cb = 2;
    e1.ca = 2;
    c0.nodes = {{0, nodeAt(X - 100, {0})}};
    c0.edges = {{0, e0}};
    c1.nodes = {{1, nodeAt(X + 100, {0, 1})}, {2, nodeAt(X + 300, {1})}};
    c1.edges = {{0, e0}, {1, e1}};
    MapIndexJson index;
    index.version = 2;
    index.meta.name = "two chunks";
    index.meta.generated = BUILD;
    index.tiles = GridSet::of({}).toJSON();
    index.chunks = GridSet::of({{cw, cz}, {cw + 1, cz}}).toJSON();
    index.nodes = 3;
    index.edges = 2;
    auto two = std::make_shared<MemoryFiles>();
    two->files["map.json"] = jsonText(index);
    two->files["w/" + KW + ".json.gz"] = jsonText(c0);
    two->files["w/" + KE + ".json.gz"] = jsonText(c1);
    const std::string x0 = std::to_string(X + 150), x1 = std::to_string(X + 350);
    std::shared_ptr<patch::PatchDoc> p = patchOf("p-taper001", R"({"op":"area","id":"a","p":[)" + x0 + ",250," + x1 + ",250," + x1 + ",350," + x0 + R"(,350],"rule":{"zone":30}},
      {"op":"rule","id":"r","k":"gen.taper","v":30})");
    BakeOptions o;
    o.n = 1;
    o.file = "parts/1.tar";
    const BakeResult r = plat::native::wait(bake(two, {p}, o));
    CHECK(r.ok && at(r, true) == "1" && r.rest.size() == 1, "the area's zone baked, the taper rule left beside the part: baked '%s', left '%s'", at(r, false).c_str(), at(r, true).c_str());
    const std::string diff = plat::native::wait(proveBake(two, {p}, r));
    CHECK(diff.empty(), "proven:\n%s", diff.c_str());
    // the map with the part, the rest beside it: the chunk without the joint first – and the other way round
    for (const bool westFirst : {true, false}) {
      std::vector<std::shared_ptr<const patch::PatchDoc>> rest(r.rest.begin(), r.rest.end());
      std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(filesWithPart(two, r), rest));
      plat::native::wait(w->loadAround(westFirst ? X - 100 : X + 300, 300, 50));
      plat::native::wait(w->loadAround(westFirst ? X + 300 : X - 100, 300, 50));
      plat::native::wait(plat::sleep(5));
      const Edge* a = w->map->world.edges[0];
      const Edge* b = w->map->world.edges[1];
      CHECK(a && b && std::abs(a->cutB - 15) < 0.01 && std::abs(b->cutA - 15) < 0.01, "%s first: 15 m of taper on both roads (%g, %g)", westFirst ? "the chunk without the joint" : "the joint's chunk",
            a ? a->cutB : -1, b ? b->cutA : -1);
    }
    // a part whose two copies of a road differ (as a taper baked in the joint's chunk alone would make it): the proof sees it
    BakeResult bad = r;
    for (TarFile& t : bad.files)
      if (t.path == "w/" + KE + ".json.gz") {
        WorldChunkJson c;
        if (!parseWorldChunkJson(jsonTextOf(plat::gunzip(t.data)), c)) continue;
        for (auto& [id, e] : c.edges)
          if (id == 0) e.cb = 15;
        const std::string text = jsonText(c);
        t.data = gzipBytes(Bytes(text.begin(), text.end()));
      }
    const bool hasEast = std::find(bad.chunksWritten.begin(), bad.chunksWritten.end(), KE) != bad.chunksWritten.end();
    const std::string caught = plat::native::wait(proveBake(two, {p}, bad));
    CHECK(hasEast && caught.find("its copies in the chunks " + std::min(KW, KE) + " and " + std::max(KW, KE) + " differ") != std::string::npos, "the proof sees the copies differ:\n%s", caught.c_str());
  }
  if (failures) {
    std::printf("bake_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("bake_test: ok");
  return 0;
}
