// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor without the game (src/editor, src/ui/editor – docs/EDITOR.md 4, 5): on a small
 * made-up map – two tiles with a sign, a lamp and trees, one street in a chunk of the road
 * network – with the real tile manager and loader:
 *
 *  - the session: steps, undo and redo, kept as text and read again, the patch it becomes;
 *  - the camera's numbers; the texts in all 28 languages (the same keys, the same placeholders);
 *  - a ray meets the sign, the lamp, a tree, the road, the ground – each with the ref a patch names it by;
 *  - a member set, a thing moved (within its tile, into the next one), deleted, added, duplicated:
 *    the tile's lists are made anew and whoever listens to the tiles is told; undo brings back
 *    exactly what was there;
 *  - a road's limit: the road in the world is another road with the new limit, the lanes follow;
 *  - "Done": the patch as a file for the player, kept on the device, and applied again by a new
 *    tile manager and a new loader (the next start of the game);
 *  - the screen: the bar, the inspector of what is selected, a stepper pressed, the layers, the
 *    changes, the questions of Done and of leaving; a tap on the picture selects, a drag with
 *    "Move" on moves.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "editor/camera.h"
#include "editor/editor.h"
#include "editor/pick.h"
#include "editor/schema.h"
#include "editor/session.h"
#include "engine/engine.h"
#include "i18n/index.h"
#include "patch/attach.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "render/tiles.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "spatial/grid.h"
#include "world/lanes.h"
#include "world/loader.h"
#include "world/worldjson.h"

using namespace fs;
using namespace fs::ed;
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

const char* const BUILD = "2026-11-12T10:00:00.000Z";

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

/** one street of 200 m (from 100, 300 to 300, 300, at 50 m) in the chunk whose corner is the world's origin */
std::shared_ptr<MemoryFiles> mapFiles() {
  WorldChunkJson c;
  NodeJson a, b;
  a.x = 100;
  a.z = 300;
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
  e.q = packEdgePoints({100, 50, 300, 200, 50, 300, 300, 50, 300});
  e.lf = e.lb = 1;
  e.lw = 3;
  e.w = 6;
  e.mf = e.mb = 50;
  e.o = 700;
  c.edges = {{0, e}};
  const int cx = gridIndex(100, CHUNK), cz = gridIndex(300, CHUNK);
  MapIndexJson index;
  index.version = 2;
  index.meta.name = "test";
  index.meta.generated = BUILD;
  index.tiles = GridSet::of({}).toJSON();
  index.chunks = GridSet::of({{cx, cz}}).toJSON();
  index.nodes = 2;
  index.edges = 1;
  auto files = std::make_shared<MemoryFiles>();
  files->files["map.json"] = jsonText(index);
  files->files["w/" + std::to_string(cx) + "_" + std::to_string(cz) + ".json.gz"] = jsonText(c);
  return files;
}

const int IX = gridIndex(100, TILE), IZ = gridIndex(100, TILE);

/** a level tile at 50 m: `west` with a sign, a lamp and two trees; the one east of it bare */
Bytes tileBytes(bool west) {
  TileHeader h;
  h.v = 2;
  h.ix = west ? IX : IX + 1;
  h.iz = IZ;
  h.cx = gridStart(h.ix, TILE) + 250;
  h.cz = gridStart(h.iz, TILE) + 250;
  h.yBase = 50;
  h.size = 500;
  h.terrainN = 5;
  h.terrainMin = 50;
  h.terrainScale = 0.04;
  h.coverN = 2;
  SectionList sections;
  sections.emplace_back("hgt", SectionData(SectionArray(std::vector<uint16_t>(25, 0))));
  sections.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
  if (west) {
    SignPost s;
    s.x = 100;
    s.y = 50;
    s.z = 100;
    s.s = {"274-50"};
    s.h = 2.2;
    h.signs = {s};
    TileObject lamp;
    lamp.k = "lamp";
    lamp.x = 140;
    lamp.y = 50;
    lamp.z = 100;
    h.objects = {lamp};
    const auto q = [&](double v, double c) { return static_cast<int16_t>(std::round((v - c) / TREE_SCALE)); };
    sections.emplace_back("treeXZ", SectionData(SectionArray(std::vector<int16_t>{q(180, h.cx), q(100, h.cz), q(220, h.cx), q(100, h.cz)})));
    sections.emplace_back("treeHK", SectionData(SectionArray(std::vector<uint8_t>{50, 40, 0, 1})));
  }
  return packTile(h, sections);
}

Task<plat::Response> serveTile(std::string url) {
  plat::Response res;
  const std::string west = "tiles/" + tileKey(IX, IZ) + ".fsb", east = "tiles/" + tileKey(IX + 1, IZ) + ".fsb";
  if (url.find(west) != std::string::npos) res.body = tileBytes(true);
  else if (url.find(east) != std::string::npos) res.body = tileBytes(false);
  res.status = res.body.empty() ? 404 : 200;
  co_await plat::sleep(0);
  co_return res;
}

/** a map as the game holds it: the loader with its patches, the tiles, the lanes that follow the roads */
struct Place {
  std::shared_ptr<MemoryFiles> files = mapFiles();
  std::shared_ptr<MapLoader> map;
  std::shared_ptr<patch::PatchSet> set = std::make_shared<patch::PatchSet>();
  std::unique_ptr<TileManager> tiles;
  std::unique_ptr<LaneGraph> lanes;
  /** what the tiles' listeners were told: "+key" came, "-key" went */
  std::vector<std::string> told;

  explicit Place(const patch::PatchStore* store = nullptr) {
    map = plat::native::wait(MapLoader::open(files));
    if (store) store->addTo(*set, "");
    plat::native::wait(patch::attach(map, set));
    lanes = std::make_unique<LaneGraph>(map->world);
    LaneGraph* l = lanes.get();
    map->listen(MapListener{[l](const WorldChange& c) {
                              for (Edge* e : c.edges) l->addEdge(*e);
                              for (Node* n : c.nodes) l->completeNode(*n);
                            },
                            [l](const WorldChange& c) {
                              for (Node* n : c.nodes) l->removeNode(*n);
                              for (Edge* e : c.edges) l->removeEdge(*e);
                            }});
    plat::native::wait(map->loadAll());
    TileGrid grid;
    grid.x0 = -GRID_OFFSET;
    grid.z0 = -GRID_OFFSET;
    grid.size = TILE;
    grid.has = [](int ix, int iz) { return iz == IZ && (ix == IX || ix == IX + 1); };
    tiles = std::make_unique<TileManager>(grid, "http://test/map/");
    tiles->fetch = serveTile;
    tiles->viewRadius = 300;
    std::shared_ptr<patch::PatchSet> s = set;
    tiles->patchTile = [s](UnpackedTile& t) { s->applyTile(t); };
    tiles->onTile([this](LoadedTile& t, bool loaded) { told.push_back((loaded ? "+" : "-") + t.key); });
    for (int i = 0; i < 200 && tiles->tiles.size() < 2; i++) {
      tiles->update(250, 100);
      plat::native::wait(plat::sleep(1));
    }
    assert(tiles->tiles.size() == 2);
    told.clear();
  }

  LoadedTile& west() { return *tiles->tiles.at(tileKey(IX, IZ)); }
  LoadedTile& east() { return *tiles->tiles.at(tileKey(IX + 1, IZ)); }
  size_t trees(LoadedTile& t) {
    const SectionArray* a = t.data.get("trees");
    return a ? a->f32.size() / 5 : 0;
  }
  /** the west tile's lists as text (to see that they are what they were) */
  std::string lists() {
    LoadedTile& t = west();
    std::string out = jsonText(t.header.signs) + jsonText(t.header.objects);
    if (const SectionArray* a = t.data.get("trees"))
      for (float v : a->f32) out += " " + jsNumberText(static_cast<double>(v));
    return out;
  }
  EditorHost host(patch::PatchStore* store) {
    EditorHost h;
    h.tiles = tiles.get();
    h.map = map;
    h.patches = set;
    h.store = store;
    h.game = "2.2.0-test";
    return h;
  }
};

const Vector3 DOWN(0, -1, 0);
Vector3 above(double x, double z) { return Vector3(x, 90, z); }

void forgetDevice() {
  plat::localStorage().removeItem(SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
}

void sessionAndCamera() {
  forgetDevice();
  Session s("", BUILD);
  CHECK(patch::validPatchId(s.id) && s.empty() && !s.canUndo() && !s.canRedo(), "a new session is empty");
  patch::Ref sign;
  sign.k = "sign";
  sign.tile = "400_400";
  sign.n = 3;
  sign.at = {10, 20};
  const auto set = [&](double v, double was) {
    patch::Op o;
    o.op = "set";
    o.t = sign;
    o.v = Json::makeObject();
    o.v.set("h", Json(v));
    o.was = Json::makeObject();
    o.was.set("h", Json(was));
    Step st;
    st.label = "ed.step.set";
    st.what = "306";
    st.ops = {o};
    return st;
  };
  s.push(set(2.5, 2.2));
  s.push(set(3, 2.5));
  CHECK(s.cursor == 2 && s.canUndo() && !s.canRedo() && s.ops().size() == 2, "two steps");
  // the patch: compacted it is one operation that remembers the first value seen
  {
    const auto doc = s.doc(true, "2.2.0");
    CHECK(doc->ops.size() == 1 && doc->ops[0].v.at("h").number == 3 && doc->ops[0].was.at("h").number == 2.2, "compacted: one set from 2.2 to 3");
    CHECK(doc->id == s.id && doc->base.size() == 1 && doc->base[0].generated == BUILD && doc->licence == "CC0-1.0" && doc->game == "2.2.0", "the patch names its map");
    CHECK(doc->needs.size() == 1 && doc->needs[0] == "tile-attr" && doc->tiles.size() == 1, "the patch says what it needs and where it acts");
    CHECK(s.doc(false)->ops.size() == 2, "as made: two operations");
  }
  const Step* undone = s.undo();
  CHECK(undone && undone->ops[0].v.at("h").number == 3 && s.cursor == 1 && s.canRedo(), "undo: the last step");
  // kept on the device after every step: another session of the same map reads it
  {
    Session again("", BUILD);
    CHECK(again.restore() && again.id == s.id && again.steps.size() == 2 && again.cursor == 1, "the session is read again as it was left");
    CHECK(again.steps[1].ops[0].t.tile == "400_400" && again.steps[1].ops[0].t.n == 3 && again.steps[0].what == "306", "with its operations");
    Session other("", "another build");
    CHECK(!other.restore() && other.empty(), "a session of another build of the map is not this map's");
    Session elsewhere("bremen", BUILD);
    CHECK(!elsewhere.restore(), "nor one of another region");
  }
  s.push(set(4, 2.5));
  CHECK(s.steps.size() == 2 && !s.canRedo() && s.ops()[1].v.at("h").number == 4, "a new step: what was undone is gone");
  CHECK(s.newThingId() != s.newThingId() && s.madeRef("tree", "a7").p == s.id + ":a7", "ids of what it adds");
  Session::forget();
  Session none("", BUILD);
  CHECK(!none.restore(), "forgotten");

  // the camera: looking north from the south, 100 m away, 45° down
  EditCamera c;
  c.x = 0;
  c.y = 10;
  c.z = 0;
  c.dist = 100;
  c.yaw = 0;
  c.pitch = 3.14159265358979 / 4;
  double ex, ey, ez;
  c.eye(ex, ey, ez);
  CHECK(std::abs(ex) < 1e-9 && std::abs(ey - 10 - 70.71) < 0.01 && std::abs(ez - 70.71) < 0.01, "the eye stands south of the place and above it: %.2f %.2f %.2f", ex, ey, ez);
  c.pan(0, 0.1);
  CHECK(c.z < -1 && std::abs(c.x) < 1e-9, "the picture dragged down: the place looked at moves north (%.2f)", c.z);
  c.pan(0.1, 0);
  CHECK(c.x < -1, "dragged to the right: the place moves west (%.2f)", c.x);
  c.zoom(0.5);
  CHECK(c.dist == 50, "zoomed in");
  c.zoom(1e-6);
  CHECK(c.dist == EditCamera::MIN_DIST, "not nearer than the least distance");
  const double yaw = c.yaw;
  c.drag(0.1, 0.1, 2);
  CHECK(c.yaw != yaw && c.pitch > 3.14159265358979 / 4, "a drag turns round the place and tilts");
  c.setTop(true);
  c.eye(ex, ey, ez);
  CHECK(std::hypot(ex - c.x, ez - c.z) < 0.02 * c.dist && c.fov() == 30, "from above: the eye stands over the place");
  c.settle([](double, double) { return 77.0; });
  CHECK(c.y == 77, "the place keeps to the ground");
  c.lookAt(100, 50, 100, 100, 80, 140);
  CHECK(std::abs(c.yaw) < 1e-6 && std::abs(c.dist - 50) < 1e-6 && c.x == 100, "begun from where a camera stood: looking north from 50 m");
}

void texts() {
  CHECK(text("ed.done", "en") == "Done" && text("ed.count", "en", {{"n", 3}}) == "Changes: 3", "English is part of the program");
  CHECK(text("ed.nothing.like.it", "en") == "ed.nothing.like.it", "a key that is none comes back as it is");
  CHECK(text("ed.done", "fr") == "Done" && !haveTexts("fr"), "a language that has not arrived: English");
  const std::vector<std::string>& keys = textKeys();
  CHECK(keys.size() >= 60, "%zu texts", keys.size());
  // every property, kind, layer and step has its text
  std::vector<std::string> used = {"ed.step.set", "ed.step.move", "ed.step.delete", "ed.step.add", "ed.step.earlier", "ed.none"};
  for (const char* kind : {"sign", "object", "tree", "edge", "building", "ground"}) used.push_back(kindLabel(kind));
  for (const LayerInfo& l : layerList()) used.push_back(l.label);
  for (const char* kind : {"sign", "object", "tree", "edge"})
    for (const Property& p : propertiesOf(kind)) {
      used.push_back(p.label);
      for (const PropOption& o : p.options)
        if (!o.plain) used.push_back(o.label);
    }
  for (const std::string& k : used) CHECK(text(k, "en") != k, "no text for %s", k.c_str());
  CHECK(propertiesOf("building").empty() && propertiesOf("sign").size() == 4 && propertiesOf("edge").size() == 23, "the tables of properties");
  // the files of all 28 languages: the same keys, something for each, the placeholders of English
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) {
    std::printf("  (no web/lang/editor here: the languages' files are not looked at)\n");
    return;
  }
  CHECK(LANGS.size() == 28, "%zu languages", LANGS.size());
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(!json.empty() && putTexts(l.code, json), "web/lang/editor/%s.json cannot be read", l.code.c_str());
    for (const std::string& k : keys) {
      const std::string own = text(k, l.code);
      CHECK(!own.empty() && own != k, "%s: no text for %s", l.code.c_str(), k.c_str());
      for (const char* hole : {"{n}", "{what}", "{file}"})
        CHECK((own.find(hole) != std::string::npos) == (text(k, "en").find(hole) != std::string::npos), "%s: %s and its placeholder %s", l.code.c_str(), k.c_str(), hole);
    }
  }
  CHECK(text("ed.done", "de") == "Fertig" && text("ed.count", "de", {{"n", 2}}) == "Änderungen: 2" && text("ed.kind.tree", "fr") == "Arbre", "the words of a language once it is there");
}

void editing() {
  forgetDevice();
  plat::native::savedFiles.clear();
  patch::PatchStore store;
  Place p;
  const std::string before = p.lists();
  const std::string key = tileKey(IX, IZ);
  Editor ed(p.host(&store));
  int changes = 0;
  ed.onChange = [&changes] { changes++; };

  // --- what a ray meets ---
  CHECK(ed.tap(above(100.2, 100.1), DOWN) && ed.selected->kind == "sign", "the sign: %s", ed.selected ? ed.selected->kind.c_str() : "nothing");
  CHECK(ed.selected->ref.k == "sign" && ed.selected->ref.tile == key && ed.selected->ref.n == 0 && ed.selected->ref.code == "274-50" && ed.selected->label == "274-50", "its ref");
  CHECK(ed.selected->record.at("h").number == 2.2 && ed.selected->editable() && changes == 1, "its record");
  CHECK(ed.tap(above(140, 100.2), DOWN) && ed.selected->kind == "object" && ed.selected->label == "lamp" && ed.selected->ref.n == 0, "the lamp");
  CHECK(ed.tap(above(220.3, 100), DOWN) && ed.selected->kind == "tree" && ed.selected->ref.n == 1 && ed.selected->record.at("h").number == 8, "the second tree");
  CHECK(ed.tap(above(200, 300.5), DOWN) && ed.selected->kind == "edge" && ed.selected->label == "Schulstraße", "the road: %s", ed.selected ? ed.selected->kind.c_str() : "nothing");
  CHECK(ed.selected->ref.n == 0 && ed.selected->ref.osm.size() == 3 && ed.selected->ref.osm[0] == 700 && ed.selected->ref.osm[2] == 9001 && ed.selected->ref.at.size() == 6 && ed.selected->record.at("mf").number == 50,
        "its ref and record");
  CHECK(ed.tap(above(400, 400), DOWN) && ed.selected->kind == "ground" && !ed.selected->editable(), "the ground");
  CHECK(!ed.set("h", Json(3)) && !ed.remove() && ed.session.empty(), "what cannot be changed is not changed");
  // from the side, at the height of the plates: the sign, not the ground behind it
  CHECK(ed.tap(Vector3(100, 52.5, 130), Vector3(0, 0, -1)) && ed.selected->kind == "sign", "the sign seen from the side");

  // --- a member set ---
  Json plates = Json::makeArray();
  plates.push(Json("274-30"));
  plates.push(Json("1040-30"));
  CHECK(ed.set("s", plates), "the plates set");
  CHECK(p.west().header.signs[0].s.size() == 2 && p.west().header.signs[0].s[0] == "274-30" && p.west().header.signs[0].ed == 0, "the tile's sign has them");
  CHECK(p.told.size() == 2 && p.told[0] == "-" + key && p.told[1] == "+" + key, "the tile went and came for whoever listens");
  CHECK(ed.selected && ed.selected->label == "274-30" && ed.session.cursor == 1 && p.set->byId(ed.session.id) && p.set->byId(ed.session.id)->mine, "the selection follows; the session is a patch of the set");
  CHECK(!ed.set("s", plates), "the same value again is no step");

  // --- moved within its tile, then into the next ---
  CHECK(ed.moveTo(110, 96), "moved");
  CHECK(p.west().header.signs[0].x == 110 && p.west().header.signs[0].z == 96 && p.west().header.signs[0].y == 50 && ed.selected->x == 110, "it stands there, on the ground");
  const double east = gridStart(IX + 1, TILE) + 40;
  CHECK(ed.moveTo(east, 96), "moved into the next tile");
  CHECK(p.west().header.signs.empty() && p.east().header.signs.size() == 1 && p.east().header.signs[0].x == east && p.east().header.signs[0].ed <= -2, "gone from the one, new in the other");
  CHECK(ed.selected && ed.selected->kind == "sign" && !ed.selected->ref.p.empty() && ed.selected->tile == tileKey(IX + 1, IZ), "still selected, as a thing the patch made");
  CHECK(ed.set("h", Json(3)) && p.east().header.signs[0].h == 3 && p.east().header.signs[0].s.size() == 2, "and changed there");
  CHECK(ed.undo() && ed.undo(), "undone twice");
  CHECK(p.east().header.signs.empty() && p.west().header.signs.size() == 1 && p.west().header.signs[0].x == 110 && ed.selected && ed.selected->ref.n == 0, "back in its tile, selected");
  CHECK(ed.redo() && p.east().header.signs.size() == 1 && ed.session.canRedo(), "done again");
  CHECK(ed.undo() && ed.undo() && ed.undo() && !ed.session.canUndo() && !ed.undo(), "everything undone");
  CHECK(p.lists() == before && !p.set->byId(ed.session.id), "the lists are what they were; no patch of the session is left");

  // --- deleted, added, duplicated ---
  ed.tap(above(140, 100.2), DOWN);
  CHECK(ed.remove() && p.west().header.objects.empty() && !ed.selected, "the lamp deleted");
  CHECK(ed.add("tree", 60, 60) && p.trees(p.west()) == 3 && ed.selected && ed.selected->kind == "tree" && ed.selected->record.at("h").number == 10 && ed.selected->y == 50, "a tree planted");
  CHECK(ed.duplicate() && p.trees(p.west()) == 4 && ed.selected->x == 63, "another one beside it");
  CHECK(ed.add("object", 70, 70) && p.west().header.objects.size() == 1 && p.west().header.objects[0].k == "lamp" && p.west().header.objects[0].ed <= -2, "a lamp put up");
  CHECK(ed.add("sign", 80, 80) && p.west().header.signs.size() == 2 && p.west().header.signs[1].s[0] == "101", "a sign put up");
  CHECK(!ed.add("building", 1, 1), "no such kind to add");
  ed.tap(above(180, 100), DOWN);
  CHECK(ed.selected && ed.selected->kind == "tree" && ed.set("kind", Json(1)) && ed.set("h", Json(14)), "the first tree: another kind, taller");
  {
    const SectionArray* trees = p.west().data.get("trees");
    CHECK(trees->f32[3] == 14 && trees->f32[4] == 1 && trees->f32[8] == 8, "the tile's trees say so");
  }

  // --- the layers ---
  int hidden = 0;
  CHECK(ed.layerShown("trees"), "shown at first");
  ed.showLayer("trees", false);
  CHECK(!ed.layerShown("trees") && !ed.selected, "trees hidden: the tree is no longer selected");
  CHECK(ed.tap(above(180, 100), DOWN) && ed.selected->kind == "ground", "what is hidden is not met");
  ed.showLayer("trees", true);
  CHECK(ed.tap(above(180, 100), DOWN) && ed.selected->kind == "tree", "shown again: met again");
  (void)hidden;

  // --- a road's limit: through its chunk's file, the applier and the loader ---
  ed.tap(above(200, 300.5), DOWN);
  const Edge* road = p.map->world.edges[0];
  const size_t lanesBefore = p.lanes->lanes.count();
  CHECK(ed.set("mf", Json(30)) && ed.selected->record.at("mf").number == 30, "the limit set");
  plat::native::wait(ed.settled());
  const Edge* now = p.map->world.edges[0];
  CHECK(now && now->maxF == 30 && now->maxB == 50 && now->name == "Schulstraße", "the road has it: %.0f", now ? now->maxF : -1);
  CHECK(p.lanes->lanes.count() == lanesBefore && p.lanes->edgeLanes[0] && p.lanes->edgeLanes[0]->fwd.size() == 1 && p.lanes->edgeLanes[0]->fwd[0]->edge == now, "the lanes are the new road's");
  (void)road;
  CHECK(ed.selected && ed.selected->kind == "edge" && ed.selected->record.at("mf").number == 30, "still selected");
  CHECK(ed.set("z", Json(30)), "a zone");
  plat::native::wait(ed.settled());
  CHECK(p.map->world.edges[0]->zone == 30 && p.map->world.edges[0]->maxF == 30, "the zone on the road");
  CHECK(ed.undo() && ed.undo(), "both undone");
  plat::native::wait(ed.settled());
  CHECK(p.map->world.edges[0]->maxF == 50 && p.map->world.edges[0]->zone == 0, "the road as it was");
  CHECK(ed.redo(), "the limit again");
  plat::native::wait(ed.settled());
  CHECK(p.map->world.edges[0]->maxF == 30, "30 again");

  // --- the session is kept: another editor on the same map goes on with it ---
  const std::string sessionId = ed.session.id;
  const size_t steps = ed.session.cursor;
  {
    Place again;
    Editor other(again.host(nullptr));
    CHECK(other.restore() && other.session.id == sessionId && other.session.cursor == steps && other.session.canRedo(), "the session read again: %zu steps", other.session.cursor);
  }

  // --- Done ---
  const std::string west = p.lists();
  const std::optional<Finished> done = ed.finish("Trees at the school");
  CHECK(done && done->stored && done->saved, "done");
  if (!done) return;
  CHECK(done->doc->id == sessionId && done->doc->title == "Trees at the school" && done->doc->licence == "CC0-1.0" && done->doc->game == "2.2.0-test", "the patch");
  // compacted: the lamp deleted, three things added (the tree's copy among them), the tree changed once, the limit
  CHECK(done->doc->ops.size() == 7, "%zu operations", done->doc->ops.size());
  CHECK(done->fileName.rfind("fahrsim-map-", 0) == 0 && done->fileName.size() > 30 && done->fileName.find(".fspatch.json") != std::string::npos, "the file's name: %s", done->fileName.c_str());
  CHECK(plat::native::savedFiles.size() == 1 && plat::native::savedFiles[0].name == done->fileName && plat::native::savedFiles[0].mime == "application/json", "handed to the player as a file");
  {
    patch::PatchDoc read;
    std::string why;
    CHECK(patch::readPatch(plat::native::savedFiles[0].bytes, read, &why) && read.id == sessionId && read.ops.size() == 7 && read.base[0].generated == BUILD, "the file is the patch: %s", why.c_str());
  }
  CHECK(store.list.size() == 1 && store.list[0].id == sessionId && store.list[0].ops == 7 && store.list[0].on && store.get(sessionId), "kept on the device");
  CHECK(ed.session.empty() && ed.session.id != sessionId && !ed.finish(), "a new session begins; nothing to finish in it");
  CHECK(p.set->byId(sessionId) && p.set->byId(sessionId)->mine && p.lists() == west, "the patch stays in force");
  {
    Session none("", BUILD);
    CHECK(!none.restore(), "no session in progress is kept any more");
  }

  // --- the next start: the device's patches, a new loader, new tiles ---
  {
    patch::PatchStore device;
    CHECK(device.list.size() == 1, "the device has the patch");
    Place next(&device);
    CHECK(next.set->patches.size() == 1 && next.set->patches[0].mine, "it is one of the map's patches");
    CHECK(next.lists() == west, "the tile's lists are the edited ones");
    CHECK(next.map->world.edges[0]->maxF == 30, "the road has its limit");
    CHECK(next.set->count(patch::OpState::Applied) == 7 && next.set->count(patch::OpState::Orphaned) == 0, "every operation applied: %s", next.set->reportText().c_str());
    // switched off, it is not applied
    device.setOn(sessionId, false);
    Place without(&device);
    CHECK(without.lists() == before && without.map->world.edges[0]->maxF == 50, "switched off: the map as it is");
    CHECK(device.remove(sessionId) && device.list.empty() && !device.get(sessionId), "deleted from the device");
  }
}

std::string wordsOf(const El& e) { return e.textContent(); }

void screen() {
  forgetDevice();
  plat::native::savedFiles.clear();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const El ui = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const auto camera = perspectiveCamera(60, 2, 0.1, 3000);
  camera->position.set(100, 80, 140);
  camera->lookAt(100, 50, 100);
  camera->updateMatrixWorld();
  std::vector<std::string> left;
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [&p](double x, double z) { return p.tiles->heightAt(x, z); };
  host.leave = [&left](const std::string& saved) { left.push_back(saved); };
  Shell shell(host);
  const El root = ui.querySelector(".ed-root");
  CHECK(root && root.hidden() && !shell.shown(), "made, not shown");
  shell.open(100, 50, 100);
  CHECK(shell.shown() && !root.hidden() && shell.focus()[0] == 100 && shell.focus()[1] == 100, "opened at the place");
  CHECK(shell.undoBtn.disabled() && shell.redoBtn.disabled() && shell.doneBtn.disabled() && wordsOf(shell.count) == "World editor", "the bar of an empty session");
  CHECK(shell.inspector.hidden() && wordsOf(shell.hint) == "Tap a thing to select it" && shell.leaveBtn.getAttribute("aria-label") == "Leave the editor", "nothing selected");
  // the camera is the editor's: it looks at the place
  shell.frame(*camera);
  {
    Vector3 at(100, 50, 100);
    at.project(*camera);
    CHECK(std::abs(at.x) < 0.01 && std::abs(at.y) < 0.01 && at.z < 1, "the place is in the middle of the picture: %.3f %.3f", at.x, at.y);
  }
  // (the fingers land on the editor's own layer over the picture)
  const El layer = ui.querySelector(".ed-touch");
  CHECK(layer && layer == shell.touch, "the layer that takes the fingers");
  const auto pointer = [&layer](const char* type, double x, double y, int id = 3) {
    dom::Event e;
    e.type = type;
    e.clientX = x;
    e.clientY = y;
    e.pointerId = id;
    e.pointerType = "touch";
    dom::native::dispatch(layer, e);
  };
  // a tap in the middle of the picture: the sign that stands there
  pointer("pointerdown", 400, 200);
  pointer("pointerup", 400, 200);
  CHECK(ed.selected && ed.selected->kind == "sign", "a tap selects: %s", ed.selected ? ed.selected->kind.c_str() : "nothing");
  CHECK(!shell.inspector.hidden() && wordsOf(shell.inspector).find("Road sign") != std::string::npos && wordsOf(shell.inspector).find("274-50") != std::string::npos, "the inspector shows it");
  shell.frame(*camera);
  CHECK(!shell.mark.hidden(), "the mark is on it");
  // its properties: the plates as a line of text, the facing, the mounting height with a stepper
  const std::vector<El> rows = shell.inspector.querySelectorAll(".ed-row");
  CHECK(rows.size() == 4 && rows[0].dataset("key") == "s" && rows[2].dataset("key") == "h", "%zu rows", rows.size());
  if (rows.size() == 4) {
    CHECK(rows[0].querySelector("input").value() == "274-50" && wordsOf(rows[2].querySelector("output")) == "2.2 m", "the values: %s", wordsOf(rows[2].querySelector("output")).c_str());
    rows[2].querySelectorAll(".ed-step")[1].click();
    CHECK(p.west().header.signs[0].h == 2.3, "+ pressed: 10 cm higher (%.2f)", p.west().header.signs[0].h);
    // (the inspector was drawn anew: the rows are other elements now)
    const El out = shell.inspector.querySelectorAll(".ed-row")[2].querySelector("output");
    CHECK(wordsOf(out) == "2.3 m" && !shell.undoBtn.disabled() && !shell.doneBtn.disabled() && wordsOf(shell.count) == "Changes: 1", "the screen follows: %s", wordsOf(shell.count).c_str());
    // the plates typed
    const El input = shell.inspector.querySelector(".ed-row input");
    input.value("274-30, 1040-30");
    dom::Event change;
    change.type = "change";
    dom::native::dispatch(input, change);
    CHECK(p.west().header.signs[0].s.size() == 2 && p.west().header.signs[0].s[1] == "1040-30", "the plates typed in");
    // turned by 15°
    shell.inspector.querySelectorAll(".ed-row")[1].querySelectorAll(".ed-step")[0].click();
    CHECK(std::abs(p.west().header.signs[0].yaw - 15 * 3.14159265358979 / 180) < 1e-3, "turned: %.4f", p.west().header.signs[0].yaw);
  }
  shell.undoBtn.click();
  CHECK(p.west().header.signs[0].yaw == 0 && !shell.redoBtn.disabled(), "↶: the turn undone");
  shell.redoBtn.click();
  CHECK(p.west().header.signs[0].yaw != 0 && shell.redoBtn.disabled(), "↷: done again");

  // "Move", then a drag: the sign goes where the finger lets go
  El move = shell.inspector.querySelector(".ed-actions .ed-btn");
  move.click();
  CHECK(shell.moving && wordsOf(shell.hint) == "Drag the thing to its new place", "Move is on");
  const double yawBefore = shell.view.yaw;
  pointer("pointerdown", 400, 200);
  pointer("pointermove", 430, 200);
  pointer("pointermove", 460, 205);
  pointer("pointerup", 460, 205);
  CHECK(!shell.moving && p.west().header.signs[0].x > 101 && std::abs(p.west().header.signs[0].z - 100) < 3, "the sign went with the finger: %.2f %.2f", p.west().header.signs[0].x, p.west().header.signs[0].z);
  CHECK(shell.view.yaw == yawBefore, "the view did not turn meanwhile");
  // without "Move" a drag turns the view and selects nothing else
  pointer("pointerdown", 300, 200);
  pointer("pointermove", 360, 200);
  pointer("pointerup", 360, 200);
  CHECK(shell.view.yaw != yawBefore && ed.selected && ed.selected->kind == "sign", "a drag turns the view");
  // two fingers apart: nearer
  const double dist = shell.view.dist;
  pointer("pointerdown", 380, 200, 5);
  pointer("pointerdown", 420, 200, 6);
  pointer("pointermove", 460, 200, 6);
  pointer("pointerup", 460, 200, 6);
  pointer("pointerup", 380, 200, 5);
  CHECK(shell.view.dist < dist, "pinched open: zoomed in (%.1f → %.1f)", dist, shell.view.dist);
  // from above
  shell.viewBtn.click();
  CHECK(shell.view.top, "the view from above");
  shell.viewBtn.click();

  // the panels: add, layers, changes
  shell.addBtn.click();
  // (since S3: every kind the game can place – a sign, the five small things, a tree, a car, a wood)
  CHECK(!shell.panel.hidden() && shell.panel.querySelectorAll(".ed-btn").size() == 11 /* lane F: and "Fill an area" */ && shell.panel.querySelectorAll(".ed-btn")[6].dataset("kind") == "tree" && shell.panel.querySelectorAll(".ed-btn")[8].dataset("kind") == "building", "add: the kinds (a new house among them)");
  const size_t treesBefore = p.trees(p.west()) + p.trees(p.east());
  shell.panel.querySelectorAll(".ed-btn")[6].click();
  CHECK(p.trees(p.west()) + p.trees(p.east()) == treesBefore + 1 && ed.selected && ed.selected->kind == "tree" && shell.panel.hidden(), "a tree where the view looks");
  CHECK(wordsOf(shell.inspector).find("Kind of tree") != std::string::npos && shell.inspector.querySelectorAll(".ed-choice").size() == 4, "its inspector: four kinds of tree");
  shell.inspector.querySelectorAll(".ed-choice")[1].click();
  CHECK(ed.selected->record.at("kind").number == 1 && shell.inspector.querySelectorAll(".ed-choice")[1].matches(".on"), "a conifer now");
  shell.layersBtn.click();
  std::vector<El> layers = shell.panel.querySelectorAll(".ed-check");
  // (lane F, B3: the Collision layer is the seventh – off until asked for)
  CHECK(layers.size() == 7 && layers[2].dataset("layer") == "trees" && layers[2].getAttribute("aria-pressed") == "true" && layers[6].dataset("layer") == "collision" && layers[6].getAttribute("aria-pressed") == "false", "the layers");
  if (layers.size() == 7) layers[2].click();
  CHECK(!ed.layerShown("trees") && !ed.selected && shell.inspector.hidden(), "trees hidden");
  layers = shell.panel.querySelectorAll(".ed-check");
  if (layers.size() == 7) {
    CHECK(layers[2].getAttribute("aria-pressed") == "false", "the panel says so");
    layers[2].click();
  }
  shell.changesBtn.click();
  {
    // (2.6 lane x: a row is what the change was and its "Take back" – the words are the first)
    const std::vector<El> steps = shell.panel.querySelectorAll(".ed-steps li .ed-step-what");
    CHECK(steps.size() == ed.session.cursor && steps.size() >= 5 && wordsOf(steps[0]) == "Changed: 274-50" && wordsOf(steps.back()).find("Changed") == 0, "the changes listed: %zu", steps.size());
    bool added = false;
    for (const El& s : steps) added = added || wordsOf(s) == "Added: Tree";
    CHECK(added, "the tree among them, by its name");
  }
  shell.changesBtn.click();
  CHECK(shell.panel.hidden(), "the panel shut again");

  // leaving with changes: asked first
  shell.leaveBtn.click();
  CHECK(!shell.dialog.hidden() && left.empty() && wordsOf(shell.dialog).find("Leave the editor?") != std::string::npos, "leaving is asked about");
  shell.dialog.querySelectorAll(".ed-btn")[0].click();
  CHECK(shell.dialog.hidden() && left.empty(), "keep editing");
  // Done: the question, a name, saved – and the editor is left
  shell.doneBtn.click();
  CHECK(!shell.dialog.hidden() && wordsOf(shell.dialog).find("become a patch file") != std::string::npos, "Done asks");
  shell.dialog.querySelector("input").value("School street");
  shell.dialog.querySelectorAll(".ed-btn")[1].click();
  CHECK(left.size() == 1 && left[0].find("Saved: fahrsim-map-") == 0, "saved and left: %s", left.empty() ? "" : left[0].c_str());
  CHECK(plat::native::savedFiles.size() == 1 && store.list.size() == 1 && store.list[0].title == "School street", "the patch is a file and is kept");
  shell.close();
  CHECK(!shell.shown() && root.hidden(), "closed");
  // opened again with nothing changed: ✕ leaves at once
  shell.open(100, 50, 100);
  shell.leaveBtn.click();
  CHECK(left.size() == 2 && left[1].empty(), "nothing changed: left without a question");
}

}  // namespace

int main() {
  sessionAndCamera();
  texts();
  editing();
  screen();
  if (failures) {
    std::printf("editor_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_test: ok");
  return 0;
}
