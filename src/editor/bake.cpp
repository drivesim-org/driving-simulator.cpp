// SPDX-License-Identifier: AGPL-3.0-only
/** Patches baked into a modified part of the map (see bake.h; docs/BAKE.md). */
#include "editor/bake.h"

#include "patch/attach.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iterator>
#include <map>
#include <set>
#include <unordered_set>
#include <utility>

#include "editor/editor.h"
#include "editor/tools/baked.h"
#include "editor/tools/roadregen.h"
#include "patch/assets.h"  // (lane G, B4)
#include "engine/engine.h"
#include "render/tiles.h"
#include "world/grid.h"
#include "world/netdiff.h"
#include "world/netfile.h"
#include "world/parked.h"
#include "world/routegraph.h"
#include "world/tilefmt.h"
#include "world/types.h"
#include "world/world.h"
#include "world/worldjson.h"

namespace fs::ed {

namespace {

using patch::Op;
using patch::OpState;
using patch::PatchDoc;
using patch::PatchSet;

/** the rules of an area that are asked by place while playing (patch/arearules.h) – nothing of the map's files holds them */
bool byPlace(std::string_view key) { return key == "traffic" || key == "people"; }

/** the kinds of things whose records a bake writes into tiles and chunks */
bool netKind(const std::string& k) { return k == "edge" || k == "node" || k == "signal" || k == "crossing" || k == "calm" || k == "buildout" || k == "roadtext"; }
bool listKind(const std::string& k) { return k == "sign" || k == "object" || k == "tree" || k == "parked" || k == "car"; }

/** why stage 1 does not bake an operation ('' it does) */
std::string notBaked(const Op& o) {
  if (o.op == "hide") return "hide is the editor's own (a game does not apply it)";
  if (o.op == "content") return "game content (" + o.k + ") lives in patches only";
  if (o.op == "rule") return "a world rule lives in patches only";
  if (o.op == "unweld") return "unweld: not done by this game's applier";
  if (o.op == "split" || o.op == "join" || o.op == "weld") return "";
  if (o.op == "raster") return "";
  if (o.op == "area") return "";
  const std::string& k = o.op == "add" ? o.k : o.t.k;
  if (k == "collider") return "collision shapes: the tile format has no record of them (stage 1)";
  if (o.op == "set" && patch::collisionOnly(o.v)) return "a thing's collision switch: the tile format has no record of it (stage 1)";
  // (lane B, 2.4.0: buildings changed, moved, new – baked as the overlay makes them; those with facade details, pictures
  //  or a collision switch stay whole in the rest – splitForBake)
  if (k == "building") return "";
  if (k == "wall") return o.op == "del" ? "" : "a wall's collision: stage 2 (N6)";
  if (k == "paint" || k == "path") return o.op == "del" ? "" : "only deleting baked paint and paths is baked";
  if (k == "rail" || k == "stop" || k == "line" || k == "busline") return "rails, stops and lines: stage 2 (N6)";
  if (k == "service" || k == "price") return "services and prices live in patches only";
  if (k == "far") return "the far view: stage 2 (N6)";
  if (k == "area") return o.op == "del" ? "" : "an area is changed by its own operation";
  if (k == "note" || k == "route" || k == "works" || k == "lesson" || k == "yard" || k == "event") return "game content (" + k + ") lives in patches only";
  if (netKind(k) || listKind(k)) return "";
  return "not known to stage 1 of the bake (" + o.op + " " + k + ")";
}

std::string opWhat(const Op& o) {
  std::string k = o.op == "add" || o.op == "rule" || o.op == "content" ? o.k : o.t.k;
  if (o.op == "area") {
    std::string keys;
    if (o.rule.isObject())
      for (const auto& m : o.rule.object) keys += (keys.empty() ? "" : ",") + m.first;
    k = keys;
  }
  return o.op + (k.empty() ? "" : " " + k) + (o.id.empty() ? "" : " #" + o.id);
}

std::string restId(const std::string& id) {
  std::string r = id + "-rest";
  if (r.size() > 40) r = id.substr(0, 35) + "-rest";
  return r;
}

/** a section of whole numbers of a type from numbers */
SectionArray typed(SectionType t, const std::vector<double>& v) {
  SectionArray a(t, v.size());
  for (size_t i = 0; i < v.size(); i++) {
    const double x = std::round(v[i]);
    switch (t) {
      case SectionType::U8: a.u8[i] = static_cast<uint8_t>(std::clamp(x, 0.0, 255.0)); break;
      case SectionType::I8: a.i8[i] = static_cast<int8_t>(std::clamp(x, -128.0, 127.0)); break;
      case SectionType::U16: a.u16[i] = static_cast<uint16_t>(std::clamp(x, 0.0, 65535.0)); break;
      case SectionType::I16: a.i16[i] = static_cast<int16_t>(std::clamp(x, -32768.0, 32767.0)); break;
      case SectionType::U32: a.u32[i] = static_cast<uint32_t>(std::max(0.0, x)); break;
      case SectionType::I32: a.i32[i] = static_cast<int32_t>(x); break;
      case SectionType::F32: a.f32[i] = static_cast<float>(v[i]); break;
    }
  }
  return a;
}

std::vector<double> numbers(const SectionArray* a, size_t n = SIZE_MAX) {
  std::vector<double> out;
  if (!a) return out;
  n = std::min(n, a->size());
  out.reserve(n);
  for (size_t i = 0; i < n; i++) out.push_back(a->at(i));
  return out;
}

/** the tile's own mesh of a layer (not one made anew) and the meshes made anew that belong to it */
std::shared_ptr<Mesh> ownMesh(const LoadedTile& tile, const std::string& layer) {
  std::shared_ptr<Mesh> own;
  for (const ObjectPtr& child : tile.group->children) {
    if (child->name != layer) continue;
    bool overlay = false;
    for (const auto& o : tile.overlays) overlay = overlay || o.second.get() == child.get();
    if (!overlay) own = std::dynamic_pointer_cast<Mesh>(child);
  }
  return own;
}

/** the layer of the tile's file a mesh made anew goes into ('' none: it cannot be written into a tile's file) */
std::string fileLayer(const std::string& overlay) {
  // (lane B, 2.4.0: the buildings made anew are buildings of the tile)
  if (overlay == "ground" || overlay == "mark" || overlay == "struct" || overlay == "bldg") return overlay;
  // (the paint of parking areas is paint: the tile's own layer)
  if (overlay == "pmark") return "mark";
  return "";
}

/** the attribute of a layer's mesh that holds its bytes per corner */
const char* byteAttr(const std::string& layer) { return layer == "struct" ? "color" : layer == "bldg" ? "astyle" : "amat"; }

uint64_t mix(uint64_t h, uint64_t v) {
  h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
  return h * 0x100000001b3ull;
}

std::string fmt(const char* f, double v) {
  char b[48];
  std::snprintf(b, sizeof b, f, v);
  return b;
}

}  // namespace

// --- the world as the game opens it ----------------------------------------------------------------------

BakeWorld::~BakeWorld() {
  // (the editor first: it listens to the tiles)
  editor.reset();
  tiles.reset();
}

Task<std::shared_ptr<BakeWorld>> BakeWorld::open(std::shared_ptr<MapFiles> files, std::vector<std::shared_ptr<const PatchDoc>> patches) {
  auto w = std::make_shared<BakeWorld>();
  w->map = co_await MapLoader::open(std::move(files));
  w->set = std::make_shared<PatchSet>();
  // (as patch::attach does it – but with the patches given, not those the map's index lists)
  PatchSet& set = *w->set;
  set.generated = w->map->world.json.meta.generated;
  set.firstEdge = w->map->mapEdges > 0 ? w->map->mapEdges : -1;
  set.firstNode = w->map->mapNodes > 0 ? w->map->mapNodes : -1;
  for (std::shared_ptr<const PatchDoc>& d : patches) set.add(std::move(d));
  set.resetReport();
  set.version++;
  BakeWorld* self = w.get();
  std::shared_ptr<PatchSet> s = w->set;
  w->map->patchChunk = [self, s](const std::string& key, WorldChunkJson& chunk) {
    const std::string before = jsonText(chunk);
    s->applyNet(chunk, key);
    std::string now = jsonText(chunk);
    if (now != before) self->chunkNow[key] = std::move(now);
    else self->chunkNow.erase(key);
  };
  patch::watchLateTapers(w->map, s);  // (lane H, N7)
  w->tiles = std::make_unique<TileManager>(w->map->tiles, "map/", w->map->version);
  std::shared_ptr<MapFiles> f = w->map->files();
  w->tiles->fetch = [f](std::string url) -> Task<plat::Response> {
    plat::Response res;
    const std::string key = tileKeyOfPath(url);
    std::optional<Bytes> b;
    if (!key.empty()) b = co_await f->bytes(tilePath(key));
    res.status = b ? 200 : 404;
    if (b) res.body = std::move(*b);
    co_return res;
  };
  w->tiles->patchTile = [s](UnpackedTile& t) { s->applyTile(t); };
  // (one tile at a time)
  w->tiles->viewRadius = 1;
  EditorHost host;
  host.tiles = w->tiles.get();
  host.map = w->map;
  host.patches = w->set;
  host.game = "fs_bake";
  w->editor = std::make_unique<Editor>(std::move(host));
  // (a game leaves `hide` alone – the editor's own "delete for now")
  set.hiding = false;
  Editor* ed = w->editor.get();
  w->map->listen(MapListener{[ed](const WorldChange& c) { ed->roadsCame(c); }, [](const WorldChange&) {}});
  co_return w;
}

Task<void> BakeWorld::loadAround(double x, double z, double radius) {
  co_await map->loadAround(x, z, radius);
  // (lane H: a road a world rule tapered at a joint of a chunk that came after its other one is put in anew a moment
  //  later – patch::watchLateTapers)
  co_await plat::sleep(1);
}

Task<LoadedTile*> BakeWorld::loadTile(std::string key) {
  const size_t bar = key.find('_');
  if (bar == std::string::npos) co_return nullptr;
  const int ix = std::atoi(key.substr(0, bar).c_str()), iz = std::atoi(key.substr(bar + 1).c_str());
  if (!map->tiles.has || !map->tiles.has(ix, iz)) co_return nullptr;
  const double x = map->tiles.x0 + (ix + 0.5) * map->tiles.size, z = map->tiles.z0 + (iz + 0.5) * map->tiles.size;
  for (int i = 0; i < 4000; i++) {
    tiles->update(x, z);
    const auto it = tiles->tiles.find(key);
    if (it != tiles->tiles.end()) co_return it->second.get();
    if (tiles->lost(x, z)) co_return nullptr;
    co_await plat::sleep(1);
  }
  co_return nullptr;
}

Task<std::optional<Bytes>> BakeWorld::tileFile(std::string key) { co_return co_await map->files()->bytes(tilePath(key)); }

std::vector<std::string> tilesInBox(const TileGrid& g, const std::vector<double>& box) {
  std::vector<std::string> out;
  if (box.size() < 4 || !(box[0] <= box[2]) || !(box[1] <= box[3]) || g.size <= 0) return out;
  const int i0 = tileIndex(box[0], g.x0, g.size), i1 = tileIndex(box[2], g.x0, g.size);
  const int j0 = tileIndex(box[1], g.z0, g.size), j1 = tileIndex(box[3], g.z0, g.size);
  for (int j = j0; j <= j1; j++)
    for (int i = i0; i <= i1; i++)
      if (!g.has || g.has(i, j)) out.push_back(tileKey(i, j));
  return out;
}

// --- a tile written down --------------------------------------------------------------------------------

std::optional<Bytes> bakedTile(const LoadedTile& tile0, const Bytes& file, const PatchSet& set, std::string* why) {
  // (the tile's lookups are not const: they make what follows from its sections when first asked)
  LoadedTile& tile = const_cast<LoadedTile&>(tile0);
  UnpackedSections u = unpackSections(file);
  Json header;
  if (!Json::parse(u.headerText(), header) || !header.isObject()) {
    if (why) *why = "its header is not JSON";
    return std::nullopt;
  }
  const TileHeader& h = tile.header;
  std::vector<std::pair<std::string, SectionData>> put;
  std::set<std::string> drop;
  const auto replace = [&](const std::string& name, SectionData d) {
    for (auto& p : put)
      if (p.first == name) {
        p.second = std::move(d);
        return;
      }
    put.emplace_back(name, std::move(d));
  };
  // (in the coding the file has it in, where there is one)
  const auto coded = [&](const std::string& name, const SectionArray& a) -> SectionData {
    const SectionInfo* info = u.sections.find(name);
    if (info && info->c != CODING_RAW && a.type != SectionType::F32) return SectionData(encodeSection(a, info->c, info->s));
    return SectionData(a);
  };
  bool changed = false;
  const LoadedTile::Base* base = tile.base.get();

  // the lists: signs and objects in the header, trees, parked cars (and the walls of their outlines)
  if (base) {
    const std::string signs = jsonText(tile.header.signs), objects = jsonText(tile.header.objects);
    if (signs != jsonText(base->signs)) {
      Json j;
      Json::parse(signs, j);
      header.set("signs", std::move(j));
      changed = true;
    }
    if (objects != jsonText(base->objects)) {
      Json j;
      Json::parse(objects, j);
      header.set("objects", std::move(j));
      changed = true;
    }
    const SectionArray* trees = tile.data.get("trees");
    const std::vector<float> now = trees ? trees->f32 : std::vector<float>();
    if (now != base->trees) {
      // (as plain numbers – x, y, z, height, kind per tree: what UnpackedTile::get("trees") reads as it is)
      replace("trees", SectionData(SectionArray(now)));
      for (const char* old : {"treeXZ", "treeQ", "treeHK"}) drop.insert(old);
      changed = true;
    }
    std::vector<ParkedCar>& cars = tile.data.parkedCars();
    const PackedParked a = packParked(cars, h.cx, h.cz, h.yBase), b = packParked(base->cars, h.cx, h.cz, h.yBase);
    if (a.parked != b.parked || a.parkedK != b.parkedK) {
      replace("parked", coded("parked", SectionArray(a.parked)));
      replace("parkedK", coded("parkedK", SectionArray(a.parkedK)));
      const SectionArray* seg = tile.data.get("collSeg");
      std::vector<float> walls;
      if (patchCarWalls(seg && seg->type == SectionType::F32 ? &seg->f32 : nullptr, base->cars, cars, tile.data.carIds, walls)) replace("collSeg", SectionData(SectionArray(walls)));
      changed = true;
    }
  }
  // the collision rings without the buildings deleted for good
  {
    std::vector<float> pts;
    std::vector<uint16_t> cnt;
    std::vector<uint8_t> skip;
    if (bakedRings(set, tile, pts, cnt, skip)) {
      const SectionArray* q = u.get("collQ");
      std::vector<double> v(pts.size());
      for (size_t i = 0; i + 1 < pts.size(); i += 2) {
        v[i] = (pts[i] - h.cx) / RING_SCALE;
        v[i + 1] = (pts[i + 1] - h.cz) / RING_SCALE;
      }
      replace("collQ", coded("collQ", typed(q ? q->type : SectionType::I16, v)));
      replace("collCnt", coded("collCnt", SectionArray(cnt)));
      replace("collSkip", coded("collSkip", SectionArray(skip)));
      changed = true;
    }
  }
  // the rasters as the applier left them (it keeps the file's own behind them while they differ)
  for (const auto& [name, n] : {std::pair<const char*, int>{"hgt", h.terrainN}, {"cov", h.coverN}, {"cedge", h.coverN}}) {
    const size_t cells = n > 0 ? static_cast<size_t>(n) * static_cast<size_t>(n) : 0;
    const SectionArray* now = tile.data.get(name);
    const SectionArray* was = u.get(name);
    if (!now || !was || cells == 0 || now->size() < cells || now->type != was->type) continue;
    const std::vector<double> a = numbers(now, cells), b = numbers(was, cells);
    if (a == b) continue;
    replace(name, coded(name, typed(now->type, a)));
    changed = true;
  }
  // (R5: heights moved below the file's lowest move the grid's lowest height down)
  if (header.at("terrainMin").isNumber() && std::abs(header.at("terrainMin").number - h.terrainMin) > 1e-9) {
    header.set("terrainMin", h.terrainMin);
    changed = true;
  }
  // the meshes: what is drawn of the tile's own (its masked index) and what was made anew, appended
  std::vector<std::string> made;
  for (const auto& o : tile.overlays)
    if (o.second && o.second->geometry && o.second->geometry->index && o.second->geometry->index->length() > 0) made.push_back(o.first);
  for (const std::string& m : made)
    if (fileLayer(m).empty() && why) *why += (why->empty() ? "" : "; ") + ("the layer '" + m + "' made anew cannot be written into a tile (stage 2)");
  for (const std::string layer : {"ground", "mark", "struct", "bldg"}) {
    bool masked = false;
    for (const auto& f : tile.fullIndex) masked = masked || f.first == layer;
    std::vector<std::shared_ptr<Mesh>> extra;
    for (const auto& o : tile.overlays)
      if (fileLayer(o.first) == layer && o.second && o.second->geometry && o.second->geometry->index && o.second->geometry->index->length() > 0) extra.push_back(o.second);
    if (!masked && extra.empty()) continue;
    std::shared_ptr<Mesh> own = ownMesh(tile, layer);
    const SectionArray* fpos = u.get(layer + "_pos");
    const SectionArray* fa8 = u.get(layer + "_a8");
    std::vector<double> pos = numbers(fpos), a8 = numbers(fa8), idx;
    if (own && own->geometry && own->geometry->index) {
      const BufferAttribute& i = *own->geometry->index;
      idx.reserve(i.length());
      for (size_t k = 0; k < i.length(); k++) idx.push_back(i.at(k));
    }
    for (const std::shared_ptr<Mesh>& m : extra) {
      const BufferGeometry& g = *m->geometry;
      const AttrPtr p = g.getAttribute("position"), a = g.getAttribute(byteAttr(layer));
      const double first = static_cast<double>(pos.size() / 3);
      if (!p || !a) continue;
      for (size_t k = 0; k < p->length(); k++) pos.push_back(p->at(k));
      for (size_t k = 0; k < a->length(); k++) a8.push_back(a->at(k));
      for (size_t k = 0; k < g.index->length(); k++) idx.push_back(first + g.index->at(k));
    }
    if (!extra.empty()) {
      replace(layer + "_pos", coded(layer + "_pos", typed(fpos ? fpos->type : SectionType::I16, pos)));
      replace(layer + "_a8", coded(layer + "_a8", typed(SectionType::U8, a8)));
      if (layer == "bldg") {
        // (lane B, 2.4.0: the facades' numbers of every corner, the tile's and those made anew, as a section of their own –
        //  a tile that has `bldg_a16` is read with it instead of working them out from the faces' runs: tilefmt.cpp)
        std::vector<double> uvd;
        const AttrPtr ownUvd = own && own->geometry ? own->geometry->getAttribute("auvd") : nullptr;
        const size_t ownCorners = numbers(fpos).size() / 3;
        for (size_t k = 0; k < ownCorners * 4; k++) uvd.push_back(ownUvd && k < ownUvd->length() ? ownUvd->at(k) : 0);
        for (const std::shared_ptr<Mesh>& m : extra) {
          const AttrPtr a = m->geometry->getAttribute("auvd");
          const AttrPtr p = m->geometry->getAttribute("position");
          if (!a || !p) continue;
          for (size_t k = 0; k < p->length() / 3 * 4; k++) uvd.push_back(k < a->length() ? a->at(k) : 0);
        }
        replace("bldg_a16", SectionData(typed(SectionType::I16, uvd)));
      }
    }
    replace(layer + "_idx", coded(layer + "_idx", typed(pos.size() / 3 <= 65536 ? SectionType::U16 : SectionType::U32, idx)));
    changed = true;
  }
  if (!changed) return std::nullopt;
  // the file again: its sections in their order, with what changed in their places, then the new ones
  SectionList out;
  std::set<std::string> done;
  for (const auto& [name, info] : u.sections) {
    if (drop.count(name)) continue;
    const auto it = std::find_if(put.begin(), put.end(), [&](const auto& p) { return p.first == name; });
    if (it != put.end()) {
      out.emplace_back(name, it->second);
      done.insert(name);
      continue;
    }
    const SectionArray* a = u.get(name);
    if (!a) continue;
    out.emplace_back(name, info.c != CODING_RAW && a->type != SectionType::F32 ? SectionData(encodeSection(*a, info.c, info.s)) : SectionData(*a));
  }
  for (const auto& p : put)
    if (!done.count(p.first)) out.emplace_back(p.first, p.second);
  header.object.erase("sections");
  return packSections(header, out);
}

// --- which operations are baked -------------------------------------------------------------------------

namespace {

/** (lane B, 2.4.0) which building an operation is about ('' none): a new one by its patch's name, one of the map's by its tile and ring */
std::string buildingKey(const PatchDoc& doc, const Op& o) {
  if (o.op == "add" && o.k == "building") return "p:" + doc.id + ":" + o.id;
  if (o.t.k != "building") return "";
  if (!o.t.p.empty()) return "p:" + o.t.p;
  return "b:" + o.t.tile + ":" + std::to_string(o.t.n) + ":" + (o.t.at.size() >= 2 ? jsNumberText(std::round(o.t.at[0])) + "," + jsNumberText(std::round(o.t.at[1])) : "");
}

/** does an operation give its building what stage 2 has to bake: facade details (a mesh the tile's file cannot draw yet), pictures, a collision switch? */
bool buildingHeld(const Op& o) {
  if (!o.v.isObject()) return false;
  for (const char* k : {"win", "door", "balc", "shop", "fw", "col"})
    if (o.v.has(k) && !o.v.at(k).isNull()) return true;
  for (const char* k : {"wt", "rt"})
    if (o.v.at(k).isString() && !o.v.at(k).str.empty()) return true;
  return false;
}

}  // namespace

void splitForBake(const PatchDoc& doc, PatchDoc& baked, std::vector<size_t>& bakedIndex, PatchDoc& rest, std::vector<size_t>& restIndex, std::vector<std::string>& restWhy) {
  baked = doc;
  rest = doc;
  baked.ops.clear();
  rest.ops.clear();
  // (lane B, 2.4.0: a building is baked whole or not at all – one with facade details, pictures or a collision switch stays an overlay)
  std::set<std::string> held;
  for (const Op& o : doc.ops)
    if (const std::string key = buildingKey(doc, o); !key.empty() && buildingHeld(o)) held.insert(key);
  for (size_t i = 0; i < doc.ops.size(); i++) {
    const Op& o = doc.ops[i];
    if (const std::string key = buildingKey(doc, o); !key.empty() && held.count(key)) {
      rest.ops.push_back(o);
      restIndex.push_back(i);
      restWhy.push_back("a building with facade details, imported pictures or a collision switch: stage 2 (N6)");
      continue;
    }
    if (o.op == "area" && o.rule.isObject()) {
      // an area: its rules asked by place stay; the others (attributes of roads, cover, parking, no trees) are baked
      Op a = o, b = o;
      a.rule = Json::makeObject();
      b.rule = Json::makeObject();
      for (const auto& [k, v] : o.rule.object) (byPlace(k) ? b.rule : a.rule).set(k, v);
      if (!a.rule.object.empty()) {
        baked.ops.push_back(std::move(a));
        bakedIndex.push_back(i);
      }
      if (!b.rule.object.empty()) {
        rest.ops.push_back(std::move(b));
        restIndex.push_back(i);
        restWhy.push_back("an area's rules asked by place (traffic, people) live in patches only");
      }
      continue;
    }
    if (o.op == "set" && o.v.isObject() && o.v.has("col") && o.v.object.size() > 1 && notBaked(o).empty()) {
      // a thing changed and its collision switched: the change is baked, the switch stays
      Op a = o, b = o;
      a.v.object.erase("col");
      if (a.was.isObject()) a.was.object.erase("col");
      b.v = Json::makeObject();
      b.v.set("col", o.v.at("col"));
      b.was = Json::makeObject();
      if (o.was.isObject() && o.was.has("col")) b.was.set("col", o.was.at("col"));
      baked.ops.push_back(std::move(a));
      bakedIndex.push_back(i);
      rest.ops.push_back(std::move(b));
      restIndex.push_back(i);
      restWhy.push_back("a thing's collision switch: the tile format has no record of it (stage 1)");
      continue;
    }
    // (a deleted area goes in both: its baked rules and those asked by place)
    if (o.op == "del" && o.t.k == "area") {
      baked.ops.push_back(o);
      bakedIndex.push_back(i);
      rest.ops.push_back(o);
      restIndex.push_back(i);
      restWhy.push_back("the area it deletes may have rules asked by place");
      continue;
    }
    const std::string why = notBaked(o);
    if (why.empty()) {
      baked.ops.push_back(o);
      bakedIndex.push_back(i);
    } else {
      rest.ops.push_back(o);
      restIndex.push_back(i);
      restWhy.push_back(why);
    }
  }
}

// --- the bake --------------------------------------------------------------------------------------------

Task<BakeResult> bake(std::shared_ptr<MapFiles> files, std::vector<std::shared_ptr<const PatchDoc>> patches, BakeOptions options) {
  BakeResult r;
  struct Split {
    std::shared_ptr<const PatchDoc> doc;
    std::shared_ptr<PatchDoc> baked = std::make_shared<PatchDoc>();
    std::shared_ptr<PatchDoc> rest = std::make_shared<PatchDoc>();
    std::vector<size_t> bi, ri;
    std::vector<std::string> rwhy;
  };
  std::vector<Split> splits;
  std::vector<std::shared_ptr<const PatchDoc>> bakeDocs;
  std::vector<double> box{1e300, 1e300, -1e300, -1e300};
  for (const auto& d : patches) {
    Split s;
    s.doc = d;
    splitForBake(*d, *s.baked, s.bi, *s.rest, s.ri, s.rwhy);
    PatchDoc described = *s.baked;
    patch::describe(described);
    if (described.box.size() == 4) {
      box[0] = std::min(box[0], described.box[0]);
      box[1] = std::min(box[1], described.box[1]);
      box[2] = std::max(box[2], described.box[2]);
      box[3] = std::max(box[3], described.box[3]);
    }
    bakeDocs.push_back(s.baked);
    splits.push_back(std::move(s));
  }
  std::shared_ptr<BakeWorld> w;
  std::string openError;
  try {
    w = co_await BakeWorld::open(files, bakeDocs);
  } catch (const std::exception& e) {
    openError = e.what();
  }
  if (!w) {
    r.error = "the map could not be opened: " + openError;
    co_return r;
  }
  if (!w->map->pieces) {
    r.error = "the map is in one piece (world.json): parts are for maps in pieces";
    co_return r;
  }
  const bool anywhere = box[0] <= box[2];
  std::set<std::string> keys;
  if (anywhere) {
    // the network round everything the patches touch – far enough that the junctions at its edge are whole
    const double cx = (box[0] + box[2]) / 2, cz = (box[1] + box[3]) / 2;
    const double radius = std::hypot(box[2] - box[0], box[3] - box[1]) / 2 + 600;
    co_await w->loadAround(cx, cz, radius);
    // the tiles: where the patches act (and a margin for the corners of the junctions and the footprints of the roads
    // made anew), and every tile the roads made anew reach into
    const double m = 300;
    for (const std::string& k : tilesInBox(w->map->tiles, {box[0] - m, box[1] - m, box[2] + m, box[3] + m})) keys.insert(k);
    if (const RoadRegen* roads = w->editor->roadRegen())
      for (const std::string& k : roads->tilesTouched()) keys.insert(k);
  }
  std::map<std::string, Bytes> tilesOut;
  for (const std::string& key : keys) {
    LoadedTile* tile = co_await w->loadTile(key);
    if (!tile) continue;
    std::optional<Bytes> file = co_await w->tileFile(key);
    if (!file) continue;
    std::string why;
    std::optional<Bytes> baked = bakedTile(*tile, *file, *w->set, &why);
    if (!why.empty()) r.notes.push_back("tile " + key + ": " + why);
    if (baked) tilesOut[key] = gzipBytes(*baked);
  }
  // what became of every operation: applied (also over another value, or already so) – baked; the others stay
  for (size_t p = 0; p < splits.size(); p++) {
    Split& s = splits[p];
    const patch::Loaded* l = w->set->byId(s.baked->id);
    std::vector<std::pair<size_t, std::string>> left;
    for (size_t i = 0; i < s.baked->ops.size(); i++) {
      const OpState st = l && i < l->report.size() ? l->report[i].state : OpState::Pending;
      const Op& o = s.baked->ops[i];
      if (st == OpState::Applied || st == OpState::Obsolete || st == OpState::Conflict) {
        r.baked.push_back(BakeOp{s.doc->id, s.bi[i], opWhat(o), st == OpState::Applied ? "" : patch::opStateName(st)});
        continue;
      }
      const std::string reason = st == OpState::Pending ? "its target was not met where the bake looked" : std::string(patch::opStateName(st)) + (l && i < l->report.size() && !l->report[i].why.empty() ? ": " + l->report[i].why : "");
      left.emplace_back(i, reason);
    }
    // the rest: in the patch's own order
    std::vector<std::pair<size_t, std::pair<Op, std::string>>> rest;
    for (size_t i = 0; i < s.rest->ops.size(); i++) rest.push_back({s.ri[i], {s.rest->ops[i], s.rwhy[i]}});
    for (const auto& [i, reason] : left) rest.push_back({s.bi[i], {s.baked->ops[i], reason}});
    std::stable_sort(rest.begin(), rest.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (rest.empty()) continue;
    auto doc = std::make_shared<PatchDoc>(*s.doc);
    doc->id = restId(s.doc->id);
    doc->title = s.doc->title + " (not baked)";
    doc->ops.clear();
    // (what the rest names by a number of the tiles' lists is renumbered by the bake – it is found by its place;
    //  what it names of the things the baked operations made is a thing of the map now)
    std::set<std::string> restIds;
    for (const auto& e : rest)
      if (!e.second.first.id.empty()) restIds.insert(e.second.first.id);
    for (auto& [i, entry] : rest) {
      Op o = entry.first;
      patch::Ref& t = o.t;
      if (t.k == "sign" || t.k == "object" || t.k == "tree" || t.k == "parked" || t.k == "car" || t.k == "building") t.n = -1;
      const std::string own = s.doc->id + ":";
      if (!t.p.empty() && t.p.rfind(own, 0) == 0) {
        const std::string local = t.p.substr(own.size());
        const std::string opId = local.substr(0, local.find('.'));
        if (restIds.count(opId)) {
          t.p = doc->id + ":" + local;
        } else if (t.k == "edge" || t.k == "node") {
          t.n = w->set->madeNet(t.k, t.p);
          t.p.clear();
        } else {
          t.p.clear();
          if (t.at.empty()) r.notes.push_back(s.doc->id + " op " + std::to_string(i) + ": it names a thing the bake made, which it can find only by its place – and it has none");
        }
      }
      r.left.push_back(BakeOp{s.doc->id, i, opWhat(entry.first), entry.second});
      doc->ops.push_back(std::move(o));
    }
    Json more = doc->more.isObject() ? doc->more : Json::makeObject();
    Json from = Json::makeObject();
    from.set("patch", s.doc->id);
    from.set("part", options.n);
    more.set("bakeRest", std::move(from));
    doc->more = std::move(more);
    patch::describe(*doc);
    r.rest.push_back(std::move(doc));
  }
  // the chunks as applyNet made them
  std::map<std::string, Bytes> mapsOut;
  for (const auto& [key, text] : w->chunkNow) {
    mapsOut["w/" + key + ".json.gz"] = gzipBytes(Bytes(text.begin(), text.end()));
    r.chunksWritten.push_back(key);
  }
  for (const auto& [key, b] : tilesOut) r.tilesWritten.push_back(key);
  // what the planner knows of the roads that changed: a diff over the map's own net
  BakeInfo info;
  std::shared_ptr<const MapPart> over = w->map->part;
  if (over && over->manifest.isObject() && over->manifest.has("bake")) info = over->bake;
  info.generated = w->map->world.json.meta.generated;
  info.over = over ? over->n : 0;
  for (const auto& s : splits)
    if (std::find(info.patches.begin(), info.patches.end(), s.doc->id) == info.patches.end()) info.patches.push_back(s.doc->id);
  std::set<int> edges(info.edges.begin(), info.edges.end()), gone(info.gone.begin(), info.gone.end());
  for (const int id : w->set->netTouched) edges.insert(id);
  for (const auto& entry : w->set->netGone) gone.insert(entry.first);
  // (a road made and taken away again is none)
  for (const int id : gone) edges.erase(id);
  bool structural = false;
  for (const auto& s : splits)
    for (const Op& o : s.baked->ops)
      structural = structural || o.op == "geom" || o.op == "split" || o.op == "join" || o.op == "weld" || (o.op == "add" && o.k == "edge") ||
                   (o.op == "del" && (o.t.k == "edge" || o.t.k == "node")) || (o.op == "set" && o.t.k == "node" && o.v.isObject() && (o.v.has("x") || o.v.has("z")));
  info.structure = info.structure || structural || !gone.empty();
  // (the roads and junctions patches made are numbered after the map's own: the part says how many there are with them)
  int maxEdge = w->map->mapEdges, maxNode = w->map->mapNodes;
  if (structural) {
    for (const int id : edges)
      if (id >= w->map->mapEdges) maxEdge = std::max(maxEdge, id + 1);
    for (const Node* n : w->map->world.allNodes)
      if (n->id >= w->map->mapNodes) maxNode = std::max(maxNode, n->id + 1);
  }
  info.edges.assign(edges.begin(), edges.end());
  info.gone.assign(gone.begin(), gone.end());
  info.edgesCount = maxEdge;
  info.nodes = maxNode;
  {
    std::shared_ptr<MapFiles> baseFiles = w->map->files();
    if (const auto* pf = dynamic_cast<const PartFiles*>(baseFiles.get())) baseFiles = pf->base();
    std::optional<Bytes> baseNet = co_await baseFiles->bytes("net.bin.gz");
    std::optional<Bytes> nowNet = baseNet && over ? co_await w->map->files()->bytes("net.bin.gz") : baseNet;
    if (baseNet && nowNet && !edges.empty()) {
      try {
        const NetData base = unpackNet(*baseNet);
        NetData now = unpackNet(*nowNet);
        const size_t count = now.edgeCls.size();
        for (const int id : edges) {
          const Edge* e = id >= 0 && static_cast<size_t>(id) < count ? w->map->world.edges[id] : nullptr;
          if (!e || now.wayKind.size() < count * 2 || now.waySpeed.size() < count * 2) continue;
          // (tools/build-graph.ts – and, as the game's route overlay reads it, closed to everything is no entry)
          int kind = 0;
          if (e->access == ACCESS_PRIVATE || e->access == ACCESS_AGRICULTURAL || (e->no & NO_ALL) != 0) kind |= RG_NO_ENTRY;
          if (e->access == ACCESS_DESTINATION || (e->flags & EF_MINOR_SERVICE) != 0) kind |= RG_ACCESS_ONLY;
          if (e->tier < 2) kind |= RG_MINOR;
          if (e->laneW < 2.4) kind |= RG_NARROW;
          if (e->flags & EF_URBAN) kind |= RG_URBAN;
          if (e->flags & EF_ROUNDABOUT) kind |= RG_ROUNDABOUT;
          const size_t i = static_cast<size_t>(id);
          now.wayKind[i * 2] = static_cast<uint8_t>(kind | (e->b && e->b->ctrl == CTRL_MAP_END ? RG_TO_MAP_END : 0));
          now.wayKind[i * 2 + 1] = static_cast<uint8_t>(kind | (e->a && e->a->ctrl == CTRL_MAP_END ? RG_TO_MAP_END : 0));
          now.waySpeed[i * 2] = static_cast<uint8_t>(e->lanesF > 0 ? std::min(250.0, e->maxF > 0 ? e->maxF : 130.0) : 0);
          now.waySpeed[i * 2 + 1] = static_cast<uint8_t>(e->lanesB > 0 ? std::min(250.0, e->maxB > 0 ? e->maxB : 130.0) : 0);
          now.edgeCls[i] = static_cast<uint8_t>(e->cls);
        }
        const NetDiff diff = netDiff(base, now);
        if (!diff.set.entries.empty()) {
          mapsOut["net.bin.gz"] = packNetDiff(diff);
          r.netDiff = true;
        }
      } catch (const std::exception& e) {
        r.notes.push_back(std::string("the net diff could not be made: ") + e.what());
      }
    }
    if (info.structure)
      r.notes.push_back("the network's structure changed (roads made, moved or taken away): the route planner follows those roads where they are loaded; far away it plans on the map's own net until the map is built again");
  }
  // what the part baked over holds and this one did not write anew: taken over as it is stored
  std::map<std::string, std::string> codecs;
  std::vector<TarFile> entries;
  for (const auto& [key, bytes] : tilesOut) {
    entries.push_back(TarFile{key, bytes});
    codecs[key] = "gzip";
  }
  if (over) {
    for (const std::string& key : over->tiles())
      if (!tilesOut.count(key)) {
        std::string codec;
        if (std::optional<Bytes> b = over->stored(key, &codec)) {
          entries.push_back(TarFile{key, std::move(*b)});
          codecs[key] = codec.empty() ? (plat::isGzip(entries.back().data) ? "gzip" : "identity") : codec;
        }
      }
  }
  std::vector<std::string> tileKeys;
  for (const TarFile& f : entries) tileKeys.push_back(f.path);
  std::map<std::string, std::string> mapCodecs;
  for (const auto& [path, bytes] : mapsOut) {
    entries.push_back(TarFile{path, bytes});
    mapCodecs[path] = path == "net.bin.gz" ? "identity" : "gzip";
  }
  if (over)
    for (const std::string& path : over->maps())
      if (!mapsOut.count(path)) {
        std::string codec;
        if (std::optional<Bytes> b = over->stored(path, &codec)) {
          entries.push_back(TarFile{path, std::move(*b)});
          mapCodecs[path] = codec.empty() ? (plat::isGzip(entries.back().data) ? "gzip" : "identity") : codec;
        }
      }
  // --- B4 (lane G): the imported assets the baked things are drawn with go beside the tiles, in the part
  // ("assets/<id>"), listed in its manifest's "assets" with "in": "part:assets/<id>" (patch::attach makes them
  // known when the part is the map's); those of the part baked over are taken over ---
  Json assetList = Json::makeArray();
  {
    std::set<std::string> have;
    const auto take = [&](Json meta, Bytes bytes) {
      const std::string id = meta.at("id").asStr();
      if (id.empty() || have.count(id) || bytes.empty()) return;
      have.insert(id);
      const std::string path = "assets/" + id;
      meta.set("in", Json("part:" + path));
      entries.push_back(TarFile{path, std::move(bytes)});
      assetList.push(std::move(meta));
    };
    for (const auto& s : splits) {
      const std::vector<std::string> ids = patch::assetsNamed(*s.baked);
      for (const std::string& id : ids) {
        if (!s.doc->assets.isArray()) continue;
        for (const Json& j : s.doc->assets.array) {
          if (j.at("id").asStr() != id || j.at("in").asStr() != "asset:" + id) continue;
          Bytes bytes;
          for (const auto& [name, b] : s.doc->sections)
            if (name == "asset:" + id) bytes = b;
          if (bytes.empty())
            if (std::shared_ptr<const Bytes> known = patch::Assets::get().bytes(id)) bytes = *known;
          take(j, std::move(bytes));
        }
      }
    }
    if (over && over->manifest.at("assets").isArray())
      for (const Json& j : over->manifest.at("assets").array) {
        const std::string in = j.at("in").asStr();
        if (in.rfind("part:", 0) != 0) continue;
        if (std::optional<Bytes> b = over->stored(in.substr(5))) take(j, std::move(*b));
      }
  }
  Json manifest = Json::makeObject();
  manifest.set("type", parsePartType(options.type));
  if (!assetList.array.empty()) manifest.set("assets", std::move(assetList));
  Json tiles = Json::makeObject(), maps = Json::makeObject();
  for (const auto& [k, c] : codecs) tiles.set(k, c);
  for (const auto& [k, c] : mapCodecs) maps.set(k, c);
  manifest.set("tiles", std::move(tiles));
  manifest.set("maps", std::move(maps));
  manifest.set("bake", bakeInfoJson(info));
  const std::string text = manifest.stringify();
  entries.insert(entries.begin(), TarFile{"manifest.json", Bytes(text.begin(), text.end())});
  r.files = std::move(entries);
  r.info = info;
  r.entry.n = options.n;
  r.entry.file = options.file.empty() ? "parts/" + std::to_string(options.n) + ".tar" : options.file;
  r.entry.type = parsePartType(options.type);
  r.entry.title = options.title;
  r.entry.tiles = tileKeys;
  std::sort(r.entry.tiles.begin(), r.entry.tiles.end());
  for (const auto& [k, c] : mapCodecs) r.entry.maps.push_back(k);
  r.entry.patches = info.patches;
  r.ok = true;
  co_return r;
}

// --- the proof ----------------------------------------------------------------------------------------------

namespace {

std::string edgeLine(const Edge& e) {
  std::string s = "edge " + std::to_string(e.id) + " " + std::to_string(e.a ? e.a->id : -1) + "-" + std::to_string(e.b ? e.b->id : -1) + " c" + std::to_string(e.cls) + " '" +
                  e.name + "' '" + e.ref + "' l" + std::to_string(e.lanesF) + "/" + std::to_string(e.lanesB) + fmt(" lw%.2f", e.laneW) + fmt(" w%.2f", e.width) +
                  fmt(" m%.2f", e.margin) + fmt(" sw%.2f", e.swL) + fmt("/%.2f", e.swR) + fmt(" v%.1f", e.maxF) + fmt("/%.1f", e.maxB) + " z" + std::to_string(e.zone) +
                  " s" + std::to_string(e.surf) + " f" + std::to_string(e.flags) + " ac" + std::to_string(e.access) + " no" + std::to_string(e.no) +
                  fmt(" rw%.2f", e.works) + fmt(" cut%.2f", e.cutA) + fmt("/%.2f", e.cutB) + " ly" + std::to_string(e.layer) + " t" + e.turnF + "/" + e.turnB +
                  " o" + std::to_string(e.osm) + " x" + std::to_string(e.xings.size());
  for (size_t i = 0; i < e.pl.pts.size(); i++) s += fmt(i % 3 == 0 ? " %.2f" : ",%.2f", e.pl.pts[i]);
  if (e.xl) s += " L" + jsonText(*e.xl);
  if (e.xr) s += " R" + jsonText(*e.xr);
  return s;
}

/** the triangles of a layer as drawn: one hash each (corners in the tile's units and their bytes), sorted */
void triangles(const BufferGeometry& g, const std::string& layer, std::vector<uint64_t>& out) {
  const AttrPtr p = g.getAttribute("position"), a = g.getAttribute(byteAttr(layer)), ix = g.index;
  if (!p || !ix) return;
  const size_t per = a ? static_cast<size_t>(a->itemSize) : 0;
  const auto corner = [&](size_t v) {
    uint64_t h = 1469598103934665603ull;
    for (size_t k = 0; k < 3; k++) h = mix(h, static_cast<uint64_t>(static_cast<int64_t>(std::llround(p->at(v * 3 + k)))));
    for (size_t k = 0; k < per; k++) h = mix(h, static_cast<uint64_t>(std::llround(a->at(v * per + k))));
    return h;
  };
  for (size_t t = 0; t + 2 < ix->length(); t += 3) {
    uint64_t c[3] = {corner(static_cast<size_t>(ix->at(t))), corner(static_cast<size_t>(ix->at(t + 1))), corner(static_cast<size_t>(ix->at(t + 2)))};
    // (the same triangle whichever corner comes first – the winding kept)
    const size_t m = c[0] <= c[1] && c[0] <= c[2] ? 0 : c[1] <= c[2] ? 1 : 2;
    uint64_t h = 7;
    for (size_t k = 0; k < 3; k++) h = mix(h, c[(m + k) % 3]);
    out.push_back(h);
  }
}

std::vector<std::string> tileLines(LoadedTile& tile, const PatchSet& set) {
  std::vector<std::string> out;
  const TileHeader& h = tile.header;
  std::vector<std::string> l;
  for (const SignPost& s : tile.header.signs) l.push_back("sign " + jsonText(s));
  for (const TileObject& o : tile.header.objects) l.push_back("object " + jsonText(o));
  if (const SectionArray* t = tile.data.get("trees"))
    for (size_t i = 0; i + 4 < t->f32.size(); i += 5)
      l.push_back("tree" + fmt(" %.2f", t->f32[i]) + fmt(" %.2f", t->f32[i + 1]) + fmt(" %.2f", t->f32[i + 2]) + fmt(" %.2f", t->f32[i + 3]) + fmt(" %.0f", t->f32[i + 4]));
  const PackedParked cars = packParked(tile.data.parkedCars(), h.cx, h.cz, h.yBase);
  for (size_t i = 0; i < cars.parkedK.size(); i++) {
    std::string c = "car " + std::to_string(cars.parkedK[i]);
    const size_t per = cars.parkedK.empty() ? 0 : cars.parked.size() / cars.parkedK.size();
    for (size_t k = 0; k < per; k++) c += " " + std::to_string(cars.parked[i * per + k]);
    l.push_back(c);
  }
  // the meshes: the tile's own as drawn, the ones made anew with them (a parking area's paint is paint)
  std::map<std::string, std::vector<uint64_t>> tris;
  for (const ObjectPtr& child : tile.group->children) {
    const auto m = std::dynamic_pointer_cast<Mesh>(child);
    if (!m || !m->geometry) continue;
    std::string layer = child->name;
    bool overlay = false;
    for (const auto& o : tile.overlays) overlay = overlay || o.second.get() == child.get();
    if (overlay) layer = fileLayer(layer).empty() ? layer : fileLayer(layer);
    if (layer != "ground" && layer != "mark" && layer != "struct" && layer != "bldg" && layer != "fdet") continue;
    triangles(*m->geometry, layer, tris[layer]);
  }
  for (auto& [layer, v] : tris) {
    // (a layer with nothing left to draw is one the tile does not have)
    if (v.empty()) continue;
    std::sort(v.begin(), v.end());
    uint64_t hsh = 3;
    for (const uint64_t x : v) hsh = mix(hsh, x);
    out.push_back("mesh " + layer + " " + std::to_string(v.size()) + " triangles, " + std::to_string(hsh));
  }
  // collisions: the buildings' rings as the game takes them, the walls with the parked cars' as they are now
  {
    std::vector<float> pts;
    std::vector<uint16_t> cnt;
    std::vector<uint8_t> skip;
    if (!bakedRings(set, tile, pts, cnt, skip)) {
      if (const SectionArray* p = tile.data.get("collPts")) pts = p->f32;
      if (const SectionArray* c = tile.data.get("collCnt")) cnt = c->u16;
    }
    size_t o = 0;
    for (const uint16_t n : cnt) {
      std::string ring = "ring";
      for (size_t k = 0; k < static_cast<size_t>(n) * 2 && o + k < pts.size(); k++) ring += fmt(" %.2f", pts[o + k]);
      o += static_cast<size_t>(n) * 2;
      l.push_back(ring);
    }
    const SectionArray* seg = tile.data.get("collSeg");
    std::vector<float> walls = seg && seg->type == SectionType::F32 ? seg->f32 : std::vector<float>();
    std::vector<float> patched;
    if (tile.base && patchCarWalls(seg && seg->type == SectionType::F32 ? &seg->f32 : nullptr, tile.base->cars, tile.data.parkedCars(), tile.data.carIds, patched)) walls = patched;
    for (size_t i = 0; i + 4 < walls.size(); i += 5)
      l.push_back("wall" + fmt(" %.2f", walls[i]) + fmt(" %.2f", walls[i + 1]) + fmt(" %.2f", walls[i + 2]) + fmt(" %.2f", walls[i + 3]) + fmt(" %.2f", walls[i + 4]));
  }
  // the rasters
  {
    uint64_t hh = 5, hc = 5, he = 5;
    for (const float v : tile.heights) hh = mix(hh, static_cast<uint64_t>(std::llround(v * 100)));
    // (the applier keeps the file's raster behind the cells while it differs: only the cells count)
    const size_t cells = static_cast<size_t>(std::max(0, h.coverN)) * static_cast<size_t>(std::max(0, h.coverN));
    for (size_t i = 0; i < cells && i < tile.cover.size(); i++) hc = mix(hc, tile.cover[i]);
    if (const SectionArray* e = tile.data.get("cedge"))
      for (size_t i = 0; i < cells && i < e->size(); i++) he = mix(he, static_cast<uint64_t>(e->at(i)));
    l.push_back("heights " + std::to_string(hh));
    l.push_back("cover " + std::to_string(hc) + " " + std::to_string(he));
  }
  std::sort(l.begin(), l.end());
  out.insert(out.end(), l.begin(), l.end());
  return out;
}

}  // namespace

Task<WorldShot> shootWorld(BakeWorld& w, std::vector<std::string> keys) {
  WorldShot s;
  for (const Edge* e : w.map->world.allEdges) s.net.push_back(edgeLine(*e));
  for (const Node* n : w.map->world.allNodes) s.net.push_back("node " + std::to_string(n->id) + " " + jsonText(w.map->world.nodeRecord(*n)));
  std::sort(s.net.begin(), s.net.end());
  for (const std::string& key : keys) {
    LoadedTile* tile = co_await w.loadTile(key);
    if (!tile) continue;
    s.tiles[key] = tileLines(*tile, *w.set);
  }
  co_return s;
}

std::string shotDiff(const WorldShot& a, const WorldShot& b, size_t max) {
  std::string out;
  size_t n = 0;
  const auto lines = [&](const std::string& where, const std::vector<std::string>& x, const std::vector<std::string>& y) {
    std::vector<std::string> onlyX, onlyY;
    std::set_difference(x.begin(), x.end(), y.begin(), y.end(), std::back_inserter(onlyX));
    std::set_difference(y.begin(), y.end(), x.begin(), x.end(), std::back_inserter(onlyY));
    for (const std::string& l : onlyX)
      if (n++ < max) out += where + " only in the first: " + l.substr(0, 300) + "\n";
    for (const std::string& l : onlyY)
      if (n++ < max) out += where + " only in the second: " + l.substr(0, 300) + "\n";
  };
  lines("network", a.net, b.net);
  std::set<std::string> keys;
  for (const auto& e : a.tiles) keys.insert(e.first);
  for (const auto& e : b.tiles) keys.insert(e.first);
  static const std::vector<std::string> none;
  for (const std::string& k : keys) {
    const auto x = a.tiles.find(k), y = b.tiles.find(k);
    std::vector<std::string> xs = x == a.tiles.end() ? none : x->second, ys = y == b.tiles.end() ? none : y->second;
    std::sort(xs.begin(), xs.end());
    std::sort(ys.begin(), ys.end());
    lines("tile " + k, xs, ys);
  }
  if (n > max) out += "… " + std::to_string(n - max) + " more\n";
  return out;
}

// --- the map with the part, the box, the proof ------------------------------------------------------------

namespace {

class WithPart : public MapFiles {
 public:
  WithPart(std::shared_ptr<MapFiles> base, PartEntry entry, Bytes tar) : base_(std::move(base)), entry_(std::move(entry)), tar_(std::move(tar)) {}
  Task<std::optional<Bytes>> bytes(std::string path) override {
    if (path == entry_.file) co_return tar_;
    std::optional<Bytes> b = co_await base_->bytes(path);
    if (path != "map.json" || !b) co_return b;
    Json index;
    if (!Json::parse(jsonTextOf(*b), index) || !index.isObject()) co_return b;
    Json parts = index.at("parts").isArray() ? index.at("parts") : Json::makeArray();
    std::erase_if(parts.array, [&](const Json& e) { return e.at("n").asNum() == entry_.n; });
    parts.push(partEntryJson(entry_));
    index.set("parts", std::move(parts));
    const std::string text = index.stringify();
    co_return Bytes(text.begin(), text.end());
  }

 private:
  std::shared_ptr<MapFiles> base_;
  PartEntry entry_;
  Bytes tar_;
};

}  // namespace

std::shared_ptr<MapFiles> filesWithPart(std::shared_ptr<MapFiles> files, const BakeResult& result) { return std::make_shared<WithPart>(std::move(files), result.entry, result.tar()); }

std::vector<double> patchesBox(const std::vector<std::shared_ptr<const PatchDoc>>& patches) {
  std::vector<double> box{1e300, 1e300, -1e300, -1e300};
  for (const auto& d : patches) {
    PatchDoc described = *d;
    patch::describe(described);
    if (described.box.size() != 4) continue;
    box[0] = std::min(box[0], described.box[0]);
    box[1] = std::min(box[1], described.box[1]);
    box[2] = std::max(box[2], described.box[2]);
    box[3] = std::max(box[3], described.box[3]);
  }
  if (!(box[0] <= box[2])) box.clear();
  return box;
}

Task<std::string> proveBake(std::shared_ptr<MapFiles> files, std::vector<std::shared_ptr<const PatchDoc>> patches, const BakeResult& result, size_t* shots) {
  if (!result.ok) co_return "the bake did not succeed: " + result.error;
  const std::vector<double> box = patchesBox(patches);
  if (box.empty()) co_return "";
  const double cx = (box[0] + box[2]) / 2, cz = (box[1] + box[3]) / 2;
  const double radius = std::hypot(box[2] - box[0], box[3] - box[1]) / 2 + 600;
  std::vector<std::string> keys;
  WorldShot a, b;
  {
    // the map as it was, the patches as the overlay
    std::shared_ptr<BakeWorld> w = co_await BakeWorld::open(files, patches);
    co_await w->loadAround(cx, cz, radius);
    std::set<std::string> k(result.tilesWritten.begin(), result.tilesWritten.end());
    for (const std::string& t : tilesInBox(w->map->tiles, {box[0] - 300, box[1] - 300, box[2] + 300, box[3] + 300})) k.insert(t);
    keys.assign(k.begin(), k.end());
    a = co_await shootWorld(*w, keys);
  }
  {
    // the map with the part, what was left as the overlay
    std::vector<std::shared_ptr<const PatchDoc>> rest(result.rest.begin(), result.rest.end());
    std::shared_ptr<BakeWorld> w = co_await BakeWorld::open(filesWithPart(files, result), rest);
    co_await w->loadAround(cx, cz, radius);
    b = co_await shootWorld(*w, keys);
    // a road is in the chunk of each of its ends: the copies the part wrote are the same as their other copies –
    // whichever chunk a game reads first, it gets the same road (lane H: a taper decided at a joint of one chunk)
    std::set<std::string> chunks(result.chunksWritten.begin(), result.chunksWritten.end());
    for (const std::string& key : result.chunksWritten)
      if (const std::optional<Bytes> bytes = co_await w->map->files()->bytes("w/" + key + ".json.gz")) {
        WorldChunkJson c;
        if (!parseWorldChunkJson(jsonTextOf(*bytes), c)) continue;
        for (const auto& [id, e] : c.edges)
          for (const int end : {e.a, e.b})
            if (const Node* n = w->map->world.nodes[end]) chunks.insert(tileKey(gridIndex(n->x, CHUNK), gridIndex(n->z, CHUNK)));
      }
    std::map<int, std::pair<std::string, std::string>> copies;
    std::set<int> written;
    for (const std::string& key : chunks) {
      const std::optional<Bytes> bytes = co_await w->map->files()->bytes("w/" + key + ".json.gz");
      WorldChunkJson c;
      if (!bytes || !parseWorldChunkJson(jsonTextOf(*bytes), c)) continue;
      const bool ours = std::find(result.chunksWritten.begin(), result.chunksWritten.end(), key) != result.chunksWritten.end();
      for (const auto& [id, e] : c.edges) {
        if (ours) written.insert(id);
        const std::string text = jsonText(e);
        const auto it = copies.find(id);
        if (it == copies.end()) copies.emplace(id, std::make_pair(key, text));
        else if (it->second.second != text && (ours || written.count(id)))
          b.net.push_back("edge " + std::to_string(id) + ": its copies in the chunks " + it->second.first + " and " + key + " differ");
      }
    }
    std::sort(b.net.begin(), b.net.end());
  }
  if (shots) *shots = a.tiles.size();
  if (a.tiles.size() != b.tiles.size()) co_return "not the same tiles came: " + std::to_string(a.tiles.size()) + " and " + std::to_string(b.tiles.size()) + "\n" + shotDiff(a, b);
  co_return shotDiff(a, b);
}

}  // namespace fs::ed
