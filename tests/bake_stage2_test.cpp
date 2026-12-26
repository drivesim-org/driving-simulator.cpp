// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4.0 (N6, bake stage 2 – editor/bake.h, docs/BAKE.md): on the small made-up map of tests/editor_things.h with the
 * houses' measured facade details (`detailed`: a window on each house's northern wall, a balcony out of the eastern
 * one's southern wall, the eastern house's walls marked as having them) and a far view over its two tiles:
 *
 *  - the game draws a tile's own details (render/facadedetail, as 1.7.7 does): the triangles, the walls marked so that
 *    the shader draws no windows there, hidden with the facades and built when they are switched on;
 *  - the eastern house moved and given a door: its own details are masked (the balcony that stands 1.2 m out of its
 *    wall too), the western house's stay;
 *  - the bake of it, of the western house's collision switched off and of a new house with an imported picture on its
 *    walls and roof: everything baked – the details into the tile's `fdet` (masked and made anew), the picture into
 *    its `skin_*` with the asset in the part, the switched-off house's outline kept with its sides skipped, the far
 *    view's points round the tile worked out anew – and the proof: the map with the part is the map with the patch;
 *  - a house with a picture whose asset is not free (only its address goes with the patch): left whole in the rest;
 *  - (N6, rails) on the map with two tram tracks (their rails in the tile's structures), a stop and a line with its
 *    timetable: one track cut and a new one branching off there (a switch), the other track taken away, a new stop by
 *    the new track and a new line to it every 10 minutes – baked: the part holds the region's tracks, stops, lines and
 *    timetables as the patch makes them, the new track's rails and bed in the tile's structures, the taken track's
 *    rails masked out of them; the proof; the map with the part has the switch, and the line runs over it.
 */
#include <cmath>

#include "editor/bake.h"
#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor_things.h"
#include "patch/assets.h"
#include "render/facadedetail.h"
#include "patch/transit.h"
#include "spatial/far.h"
#include "world/mappart.h"
#include "world/worldjson.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;

namespace {

std::shared_ptr<patch::PatchDoc> emptyPatch(const std::string& id) {
  auto d = std::make_shared<patch::PatchDoc>();
  std::string why;
  const std::string text = R"({"fspatch":1,"id":")" + id + R"(","title":"bake )" + id + R"(","base":[{"region":"","generated":")" + BUILD + R"("}],"ops":[]})";
  if (!patch::parsePatch(text, *d, &why)) std::printf("FAIL the patch %s: %s\n", id.c_str(), why.c_str());
  return d;
}

/** the far view's grid: from 100 m west and north of the western tile, every 100 m over both tiles, the ground 50 m high, no buildings known */
FarGround farGrid() {
  FarGround f;
  f.minX = static_cast<int>(gridStart(IX, TILE)) - 100;
  f.minZ = static_cast<int>(gridStart(IZ, TILE)) - 100;
  f.cell = 100;
  f.w = 13;
  f.h = 8;
  f.base = 0;
  f.step = 0.05;
  f.heights.assign(static_cast<size_t>(f.w * f.h), 1000);
  f.cover.assign(static_cast<size_t>(f.w * f.h), 0);
  f.buildings = std::vector<uint8_t>(static_cast<size_t>(f.w * f.h), 0);
  return f;
}

/** the made-up map as files of a folder: its index names both tiles, which lie beside it with their details, and its far view */
std::shared_ptr<MemoryFiles> folder() {
  built = true;
  detailed = true;
  std::shared_ptr<MemoryFiles> files = mapFiles();
  MapIndexJson index;
  jsonParse(files->files["map.json"], index);
  index.tiles = GridSet::of({{IX, IZ}, {IX + 1, IZ}}).toJSON();
  files->files["map.json"] = jsonText(index);
  for (const bool west : {true, false}) {
    const Bytes b = tileBytes(west);
    files->files[tilePath(tileKey(west ? IX : IX + 1, IZ))] = std::string(b.begin(), b.end());
  }
  const Bytes far = gzipBytes(packFar(farGrid()));
  files->files["far.bin.gz"] = std::string(far.begin(), far.end());
  return files;
}

std::string list(const std::vector<BakeOp>& ops) {
  std::string s;
  for (const BakeOp& o : ops) s += (s.empty() ? "" : " ") + std::to_string(o.op);
  return s;
}

/** the triangles of a tile's own details as they are drawn */
size_t detailTriangles(const LoadedTile& t) {
  size_t n = 0;
  if (t.detail)
    t.detail->traverse([&](Object3D& o) {
      if (o.type == ObjectType::Mesh && static_cast<Mesh&>(o).geometry && static_cast<Mesh&>(o).geometry->index) n += static_cast<Mesh&>(o).geometry->index->length() / 3;
    });
  return n;
}

bool hasOverlay(const LoadedTile& t, const std::string& layer) {
  for (const auto& o : t.overlays)
    if (o.first == layer && o.second->geometry && o.second->geometry->index && o.second->geometry->index->length() > 0) return true;
  return false;
}

std::shared_ptr<Mesh> ownMeshNamed(const LoadedTile& t, const std::string& name) {
  for (const ObjectPtr& c : t.group->children) {
    if (c->name != name) continue;
    bool overlay = false;
    for (const auto& o : t.overlays) overlay = overlay || o.second.get() == c.get();
    if (!overlay) return std::dynamic_pointer_cast<Mesh>(c);
  }
  return nullptr;
}

std::string keepPicture(const std::string& name, const std::string& spdx, uint8_t salt) {
  patch::AssetMeta m;
  m.kind = "texture";
  m.name = name;
  m.mime = "image/png";
  m.w = m.h = 4;
  m.tile = 2;
  m.licence.spdx = spdx;
  m.licence.author = "tests";
  m.licence.own = spdx == "CC0-1.0";
  m.licence.source = "https://example.org/" + name;
  std::FILE* f = std::fopen("tests/fixtures/assets/brick.png", "rb");
  Bytes bytes;
  if (f) {
    int c;
    while ((c = std::fgetc(f)) != EOF) bytes.push_back(static_cast<uint8_t>(c));
    std::fclose(f);
  }
  bytes.push_back(salt);
  std::string why;
  const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(m, bytes, true, &why);
  CHECK(kept.has_value(), "the picture %s kept (%s)", name.c_str(), why.c_str());
  return kept ? kept->id : "";
}

patch::Op newHouse(const std::string& id, double x, const std::string& picture) {
  BuildingSpec n;
  n.p = {x, 200, x + 14, 200, x + 14, 210, x, 210};
  n.h = storeysHeight(2);
  n.r = 3;
  n.roof = "gable";
  n.rs = BS_ROOF_TILES;
  n.rc = "#7a4b3a";
  patch::Op a;
  a.op = "add";
  a.id = id;
  a.k = "building";
  a.v = specRecord(n);
  a.v.set("tile", Json(tileKey(IX, IZ)));
  a.v.set("wt", Json(picture));
  a.v.set("rt", Json(picture));
  return a;
}

/** a straight track from (x0, z0) to (x1, z1) on the western tile, the rails' tops at 50.125 m, a point every 5 m */
RailJson straightTrack(double x0, double z0, double x1, double z1) {
  RailJson r;
  r.k = RAIL_TRAM;
  r.e = 1;
  const double len = std::hypot(x1 - x0, z1 - z0);
  const int n = static_cast<int>(std::ceil(len / 5));
  for (int i = 0; i <= n; i++) r.p.insert(r.p.end(), {x0 + (x1 - x0) * i / n, 50.125, z0 + (z1 - z0) * i / n});
  return r;
}

/** (N6, rails) the made-up map with its western tile alone, with the tracks' rails in it, and the region's tracks, stops, line and timetable */
std::shared_ptr<MemoryFiles> railFolder() {
  built = false;
  detailed = false;
  railed = true;
  std::shared_ptr<MemoryFiles> files = mapFiles();
  MapIndexJson index;
  jsonParse(files->files["map.json"], index);
  index.tiles = GridSet::of({{IX, IZ}}).toJSON();
  files->files["map.json"] = jsonText(index);
  const Bytes b = tileBytes(true);
  railed = false;
  files->files[tilePath(tileKey(IX, IZ))] = std::string(b.begin(), b.end());
  RailsFileJson rails;
  rails.rails = {straightTrack(60, 230, 460, 230), straightTrack(60, 400, 460, 400)};
  rails.rails[0].st = {40, 380};
  rails.rails[0].sn = {"Schule", "Ende"};
  rails.rails[0].ss = {1, 1};
  files->files["rails.json.gz"] = jsonText(rails);
  StopsJson stops;
  stops.towns = {"Testdorf"};
  stops.places = {{"Schule", 0, STOP_FLAG_TRAM, 100, 234}, {"Ende", 0, STOP_FLAG_TRAM, 440, 234}};
  stops.poles = {{0, 100, 234, STOP_FLAG_TRAM | STOP_FLAG_SHELTER}, {1, 440, 234, STOP_FLAG_TRAM}};
  files->files["stops.json.gz"] = jsonText(stops);
  LinesJson lines;
  LineJson l;
  l.ref = "1";
  l.from = "Schule";
  l.to = "Ende";
  l.paths = {{0, 1}};
  l.stops = {{0, 40}, {0, 380}};
  lines.lines.push_back(l);
  files->files["lines.json.gz"] = jsonText(lines);
  TimetableJson tt;
  tt.version = 2;
  tt.stops = {"Schule", "Ende"};
  TimetableLineJson tl;
  tl.line = 0;
  tl.ref = "1";
  TimetablePatternJson pat;
  pat.s = {0, 1};
  pat.j = {0, 1};
  pat.d = {0, 70};
  pat.to = "Ende";
  pat.t[0] = {21600, 22200};
  tl.patterns.push_back(pat);
  tt.lines.push_back(tl);
  files->files["timetable.json.gz"] = jsonText(tt);
  return files;
}

patch::Ref railAt(int n, double x0, double z0, double x1, double z1) {
  patch::Ref r;
  r.k = "rail";
  r.n = n;
  r.at = {x0, z0, (x0 + x1) / 2, (z0 + z1) / 2, x1, z1};
  return r;
}

Json numbersJson(std::initializer_list<double> v) {
  Json a = Json::makeArray();
  for (const double x : v) a.push(Json(x));
  return a;
}

/** the triangles of a tile's own mesh of a layer as drawn */
size_t ownTriangles(const LoadedTile& t, const std::string& layer) {
  const std::shared_ptr<Mesh> m = ownMeshNamed(t, layer);
  return m && m->geometry && m->geometry->index ? m->geometry->index->length() / 3 : 0;
}

size_t overlayTriangles(const LoadedTile& t, const std::string& layer) {
  size_t n = 0;
  for (const auto& o : t.overlays)
    if (o.first == layer && o.second->geometry && o.second->geometry->index) n += o.second->geometry->index->length() / 3;
  return n;
}

/** (N6, rails) a branch track with a switch, a stop and a line baked */
void railsBaked() {
  const std::string WEST = tileKey(IX, IZ);
  std::shared_ptr<MemoryFiles> files = railFolder();
  std::shared_ptr<patch::PatchDoc> p = emptyPatch("p-stage2r");
  {
    patch::Op cut;  // 0: the first track cut 200 m along (at x 260)
    cut.op = "split";
    cut.id = "1";
    cut.t = railAt(0, 60, 230, 460, 230);
    cut.v = Json::makeObject();
    cut.v.set("s", Json(200));
    p->ops.push_back(cut);
    patch::Op add;  // 1: a new track from the cut, bending away south-east: the switch
    add.op = "add";
    add.id = "2";
    add.k = "rail";
    add.v = Json::makeObject();
    add.v.set("k", Json(static_cast<int>(RAIL_TRAM)));
    add.v.set("e", Json(1));
    add.v.set("p", numbersJson({260, 50.125, 230, 270, 50.125, 230.3, 300, 50.125, 238, 340, 50.125, 258, 380, 50.125, 280, 420, 50.125, 298}));
    p->ops.push_back(add);
    patch::Op del;  // 2: the second track taken away
    del.op = "del";
    del.t = railAt(1, 60, 400, 460, 400);
    p->ops.push_back(del);
    patch::Op stop;  // 3: a stop beside the new track, with a shelter and a bench
    stop.op = "add";
    stop.id = "3";
    stop.k = "stop";
    stop.v = Json::makeObject();
    stop.v.set("name", Json("Wiese"));
    stop.v.set("kind", Json(STOP_FLAG_TRAM));
    stop.v.set("x", Json(383));
    stop.v.set("z", Json(276));
    Json pole = numbersJson({383, 276, static_cast<double>(STOP_FLAG_TRAM | STOP_FLAG_SHELTER | STOP_FLAG_BENCH)});
    Json poles = Json::makeArray();
    poles.push(std::move(pole));
    stop.v.set("poles", std::move(poles));
    p->ops.push_back(stop);
    patch::Op line;  // 4: a line from Schule to the new stop, every 10 minutes from 6 to 20 o'clock
    line.op = "add";
    line.id = "4";
    line.k = "line";
    line.v = Json::makeObject();
    line.v.set("ref", Json("E1"));
    line.v.set("name", Json("E1"));
    line.v.set("colour", Json("#0069b4"));
    line.v.set("kind", Json(0));
    line.v.set("calls", patch::callsJson({{100, 230, "Schule"}, {380, 280, "Wiese"}}));
    line.v.set("tt", patch::headwayJson({{21600, 72000, 10}, {0, 0, 0}, {0, 0, 0}}));
    p->ops.push_back(line);
  }
  std::vector<std::shared_ptr<const patch::PatchDoc>> one{p};
  // the overlay: the new track drawn into the tile, the second track's rails masked
  size_t drawnTris = 0, ownBefore = 0, ownMasked = 0;
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, one));
    plat::native::wait(w->readTransit());
    CHECK(w->transit.edited && w->transit.rails && w->transit.rails->size() == 3 && w->transit.hidden.size() == 1 && w->transit.drawn.size() == 1,
          "the patch's tracks: three pieces (%zu), one drawn anew, one of the map's taken away", w->transit.rails ? w->transit.rails->size() : 0);
    plat::native::wait(w->loadAround(260, 260, 600));
    plat::native::wait(w->drawTransit());
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t != nullptr, "the tile");
    if (t) {
      drawnTris = overlayTriangles(*t, "rails");
      ownMasked = ownTriangles(*t, "struct");
      for (const auto& f : t->fullIndex)
        if (f.first == "struct") ownBefore = f.second->length() / 3;
    }
    CHECK(drawnTris > 100 && ownBefore == 10 && ownMasked == 6, "the new track drawn (%zu triangles), the taken track's rails masked out of the structures (%zu of %zu)", drawnTris, ownMasked, ownBefore);
  }
  BakeOptions o1;
  o1.n = 1;
  const BakeResult r = plat::native::wait(bake(files, one, o1));
  CHECK(r.ok, "baked (%s)", r.error.c_str());
  for (const BakeOp& o : r.left) std::printf("  left %zu %s: %s\n", o.op, o.what.c_str(), o.why.c_str());
  for (const std::string& n : r.notes) std::printf("  note: %s\n", n.c_str());
  CHECK(list(r.baked) == "0 1 2 3 4" && r.left.empty() && r.rest.empty(), "the tracks, the stop and the line baked (%s | %s)", list(r.baked).c_str(), list(r.left).c_str());
  std::string written;
  for (const std::string& f : r.transitWritten) written += f + " ";
  CHECK(written == "rails.json.gz stops.json.gz lines.json.gz timetable.json.gz " && r.entry.maps.size() >= 4, "the region's files in the part: %s", written.c_str());
  CHECK(std::find(r.tilesWritten.begin(), r.tilesWritten.end(), WEST) != r.tilesWritten.end(), "the tile written");
  {
    size_t shots = 0;
    const std::string diff = plat::native::wait(proveBake(files, one, r, &shots));
    CHECK(diff.empty() && shots == 1, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
  }
  // the map with the part: everything is the map's own now
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(filesWithPart(files, r), {}));
    plat::native::wait(w->readTransit());
    const std::vector<RailJson>* rails = w->railsNow();
    const LinesJson* lines = w->linesNow();
    const StopsJson* stops = w->stopsNow();
    const TimetableJson* tt = w->timetableNow();
    CHECK(!w->transit.edited && rails && rails->size() == 3, "the part's tracks: three pieces (%zu), nothing to apply", rails ? rails->size() : 0);
    int branch = -1;
    if (rails)
      for (size_t i = 0; i < rails->size(); i++)
        if (std::abs((*rails)[i].p[0] - 260) < 0.01 && std::abs((*rails)[i].p[2] - 230) < 0.01 && (*rails)[i].p.size() == 18) branch = static_cast<int>(i);
    CHECK(branch >= 0 && (*rails)[static_cast<size_t>(branch)].a.size() == 2, "the new track, and the switch: three pieces join at its start");
    CHECK(stops && stops->places.size() == 3 && std::get<0>(stops->places[2]) == "Wiese", "the new stop place");
    const LineJson* e1 = nullptr;
    if (lines)
      for (const LineJson& l : lines->lines)
        if (l.ref == "E1") e1 = &l;
    bool overBranch = false;
    if (e1)
      for (const auto& [piece, dir] : e1->paths) overBranch = overBranch || piece == branch;
    CHECK(lines && lines->lines.size() == 2 && e1 && e1->stops.size() == 2 && overBranch, "the line E1 with its two stops runs over the new track");
    bool timed = false;
    if (tt)
      for (const TimetableLineJson& l : tt->lines) timed = timed || (l.ref == "E1" && !l.patterns.empty() && l.patterns[0].t[0].size() > 50);
    CHECK(timed, "its timetable: every 10 minutes");
    const LineJson* l1 = lines && !lines->lines.empty() ? &lines->lines[0] : nullptr;
    CHECK(l1 && l1->ref == "1" && l1->paths.size() == 2 && l1->stops.size() == 2, "line 1 runs the two parts of its cut track");
    // (a tram from Schule runs over the switch onto the new track)
    if (rails && branch >= 0 && e1) {
      const std::optional<patch::RailWay> way = patch::railWay(*rails, e1->stops[0].first, e1->stops[0].second, 1, branch, 100);
      CHECK(way && way->seq.back().first == branch, "a way from Schule over the switch onto the new track");
    }
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t && t->overlays.empty() && t->fullIndex.empty(), "nothing made anew, nothing masked: it is all in the tile");
    if (t) CHECK(ownTriangles(*t, "struct") == 6 + drawnTris, "the tile's structures: the rails that stay, the fence and the new track (%zu = 6 + %zu)", ownTriangles(*t, "struct"), drawnTris);
  }
}

}  // namespace

int main() {
  forgetDevice();
  const std::string WEST = tileKey(IX, IZ);
  std::shared_ptr<MemoryFiles> files = folder();
  patch::Ref east, west;
  // --- the game draws the tile's own details ---
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t && buildingCount(*t) == 2, "the tile with its houses");
    if (!t) return 1;
    west = buildingThing(*t, 0, 245, 56, 155).ref;
    east = buildingThing(*t, 1, 255, 56, 155).ref;
    CHECK(detailTriangles(*t) == 6 && t->detail && t->detail->visible, "its details drawn: two windows and a balcony (%zu triangles)", detailTriangles(*t));
    const std::shared_ptr<Mesh> b = ownMeshNamed(*t, "bldg");
    const AttrPtr st = b && b->geometry ? b->geometry->getAttribute("astyle") : nullptr;
    CHECK(st && st->at(24 * 4) >= OBSERVED && st->at(39 * 4) >= OBSERVED && st->at(4 * 4) < OBSERVED && st->at(20 * 4) < OBSERVED,
          "the eastern house's walls marked as having their details (no windows of the shader's), not the western's nor the roofs");
    w->tiles->setFacades(false);
    CHECK(!t->detail->visible, "plain buildings: no details");
  }
  {
    // a tile that comes while the facades are off has none built – until they are switched on
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
    w->tiles->setFacades(false);
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t && !t->detailBuilt && !t->detail, "the tile with plain buildings: no details built");
    w->tiles->setFacades(true);
    CHECK(t && t->detailBuilt && detailTriangles(*t) == 6 && t->detail->visible, "facades on: built and drawn (%zu)", t ? detailTriangles(*t) : 0);
  }
  // --- the patch: the eastern house moved and given a door, the western house's collision off, a new house with a picture ---
  const std::string brick = keepPicture("brick", "CC0-1.0", 1);
  std::shared_ptr<patch::PatchDoc> p = emptyPatch("p-stage2a");
  {
    BuildingSpec s;
    s.p = {270, 150, 280, 150, 280, 160, 270, 160};
    s.h = 9;
    s.roof = "flat";
    s.st = BS_WALL_HOUSE;
    s.wc = "#e9e1cf";
    s.rs = BS_ROOF_FLAT;
    s.rc = "#808080";
    s.door = std::array<double, 4>{0, 5, 1, 2.1};
    patch::Op o;
    o.op = "set";
    o.t = east;
    o.v = specRecord(s);
    p->ops.push_back(o);
    patch::Op c;
    c.op = "set";
    c.t = west;
    c.v = Json::makeObject();
    c.v.set("col", Json(0));
    c.was = Json::makeObject();
    c.was.set("col", Json(1));
    p->ops.push_back(c);
    p->ops.push_back(newHouse("1", 300, brick));
    patch::listAssets(*p);
  }
  CHECK(p->assets.isArray() && p->assets.array.size() == 1 && p->assets.array[0].at("in").asStr() == "asset:" + brick, "the patch carries the picture");
  std::vector<std::shared_ptr<const patch::PatchDoc>> one{p};
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, one));
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t && detailTriangles(*t) == 2, "the moved house's own details masked, the balcony too – the western house's window stays (%zu)", t ? detailTriangles(*t) : 0);
    CHECK(t && hasOverlay(*t, "fdet") && hasOverlay(*t, "skin:" + brick), "the moved house's door and the new house's picture made anew");
  }
  // --- the bake ---
  BakeOptions o1;
  o1.n = 1;
  const BakeResult r = plat::native::wait(bake(files, one, o1));
  CHECK(r.ok, "baked (%s)", r.error.c_str());
  for (const BakeOp& o : r.left) std::printf("  left %zu %s: %s\n", o.op, o.what.c_str(), o.why.c_str());
  CHECK(list(r.baked) == "0 1 2" && r.left.empty() && r.rest.empty(), "all three baked, nothing left (%s | %s)", list(r.baked).c_str(), list(r.left).c_str());
  CHECK(r.farChanged > 0 && std::find(r.entry.maps.begin(), r.entry.maps.end(), "far.bin.gz") != r.entry.maps.end(), "the far view in the part (%zu values)", r.farChanged);
  bool assetIn = false;
  for (const TarFile& f : r.files) assetIn = assetIn || f.path == "assets/" + brick;
  CHECK(assetIn, "the picture beside the tiles");
  {
    size_t shots = 0;
    const std::string diff = plat::native::wait(proveBake(files, one, r, &shots));
    CHECK(diff.empty() && shots == 2, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
  }
  {
    std::shared_ptr<MapFiles> withPart = filesWithPart(files, r);
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(withPart, {}));
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t, "the west tile of the part");
    if (t) {
      CHECK(t->overlays.empty() && t->fullIndex.empty(), "nothing made anew, nothing masked: it is all in the tile (%zu, %zu)", t->overlays.size(), t->fullIndex.size());
      CHECK(detailTriangles(*t) > 2, "the western window and the moved house's door are the tile's own details (%zu)", detailTriangles(*t));
      CHECK(t->header.skins && t->header.skins->size() == 1 && (*t->header.skins)[0] == brick && ownMeshNamed(*t, "skin:" + brick), "the picture is the tile's own");
      CHECK(buildingCount(*t) == 3, "three outlines: the western house's kept, the moved one, the new one (%zu)", buildingCount(*t));
      const SectionArray* skip = t->data.get("collSkip");
      CHECK(skip && skip->size() >= 1 && (static_cast<int>(skip->at(0)) & 15) == 15, "the western house's sides skipped: out of the collisions, still known by its outline");
    }
    // (read as the game reads it: through the part – world/mappart.h PartFiles)
    const std::optional<Bytes> farBytes = plat::native::wait(w->map->files()->bytes("far.bin.gz"));
    const std::optional<FarGround> far = farBytes ? parseFar(plat::isGzip(*farBytes) ? plat::gunzip(*farBytes) : *farBytes) : std::nullopt;
    size_t built = 0;
    if (far && far->buildings)
      for (const uint8_t v : *far->buildings) built += v > 0 ? 1 : 0;
    CHECK(far && far->w == 13 && far->h == 8 && built > 0, "the part's far view knows the houses now (%zu points)", built);
  }
  // --- a picture that cannot go into the part: that house stays an overlay ---
  const std::string closed = keepPicture("shop", "LicenseRef-not-free", 2);
  std::shared_ptr<patch::PatchDoc> q = emptyPatch("p-stage2b");
  q->ops.push_back(p->ops[1]);
  q->ops.push_back(newHouse("1", 330, closed));
  patch::listAssets(*q);
  std::vector<std::shared_ptr<const patch::PatchDoc>> two{q};
  const BakeResult r2 = plat::native::wait(bake(files, two, o1));
  CHECK(r2.ok && list(r2.baked) == "0" && list(r2.left) == "1", "the house with the closed picture left (%s | %s)", list(r2.baked).c_str(), list(r2.left).c_str());
  CHECK(!r2.left.empty() && r2.left[0].why.find("picture") != std::string::npos, "and why: %s", r2.left.empty() ? "" : r2.left[0].why.c_str());
  {
    const std::string diff = plat::native::wait(proveBake(files, two, r2));
    CHECK(diff.empty(), "the map with the part and the rest is the map with the patch:\n%s", diff.c_str());
  }
  // --- (N6, rails) ---
  railsBaked();
  if (tmap::failures) {
    std::printf("bake_stage2_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("bake_stage2_test: ok");
  return 0;
}
