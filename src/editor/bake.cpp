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
#include "editor/tools/collision.h"
#include "editor/tools/railpicture.h"
#include "editor/tools/parking.h"
#include "editor/tools/roadregen.h"
#include "editor/tools/streetthings.h"
#include "patch/assets.h"  // (lane G, B4)
#include "engine/engine.h"
#include "render/tiles.h"
#include "world/buslines.h"
#include "spatial/far.h"
#include "spatial/grid.h"
#include "world/lanes.h"
#include "world/netdiff.h"
#include "world/netfile.h"
#include "world/netindex.h"
#include "world/parked.h"
#include "world/routegraph.h"
#include "world/routeoverlay.h"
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
/** (2.6.13 lane trees) an area wider than this (m) whose rule makes trees models is over the whole map: not baked */
constexpr double TREE_RULE_BAKE_SIDE = 20000;

/** the kinds of things whose records a bake writes into tiles and chunks */
bool netKind(const std::string& k) { return k == "edge" || k == "node" || k == "signal" || k == "crossing" || k == "calm" || k == "buildout" || k == "roadtext"; }
bool listKind(const std::string& k) { return k == "sign" || k == "object" || k == "tree" || k == "parked" || k == "car"; }

/** why stage 1 does not bake an operation ('' it does) */
std::string notBaked(const Op& o) {
  if (o.op == "hide") return "hide is the editor's own (a game does not apply it)";
  if (o.op == "content") return "game content (" + o.k + ") lives in patches only";
  // (2.6.x roads: the kerb radius and the wood edges' rule inside an area are baked – the junctions' corners into the
  //  chunks, the trees into the tiles' lists; a rule over the whole map stays: a bake writes the pieces it loads)
  if (o.op == "rule" && (o.k == "gen.kerbR" || o.k == "gen.woodEdge") && o.more.at("in").at("area").isString() && !o.more.at("in").at("area").str.empty()) return "";
  if (o.op == "rule") return "a world rule lives in patches only (one in an area: gen.kerbR and gen.woodEdge are baked)";
  if (o.op == "unweld") return "unweld: not done by this game's applier";
  if (o.op == "split" || o.op == "join" || o.op == "weld") return "";
  if (o.op == "raster") return "";
  if (o.op == "area") return "";
  // --- 2.6 lane g --- (a filling is baked as its things: the objects of its tiles, as the game has them – patch/fillset.h)
  if (o.op == "fill" || (o.op == "del" && o.t.k == "fill")) return "";
  // --- 2.6 lane g: end ---
  const std::string& k = o.op == "add" ? o.k : o.t.k;
  if (k == "collider") return "collision shapes: the tile format has no record of them (stage 1)";
  // (lane B, 2.4.0: buildings changed, moved, new – baked as the overlay makes them; N6: with their facade details (the
  //  tile's `fdet`), their pictures (`skin_*`, the assets in the part) and their collision switch (the outline kept, its
  //  sides skipped) – one whose picture's asset cannot go into the part stays whole in the rest: splitForBake)
  if (k == "building") return "";
  if (o.op == "set" && patch::collisionOnly(o.v)) return "a thing's collision switch: the tile format has no record of it (stage 1)";
  if (k == "wall") return o.op == "del" ? "" : "a wall's collision: stage 2 (N6)";
  if (k == "paint" || k == "path") return o.op == "del" ? "" : "only deleting baked paint and paths is baked";
  // (N6, rails: tracks, stops, the trams' lines and their timetables are baked – the region's files and the tiles' picture)
  if (k == "rail" || k == "stop" || k == "line") return "";
  if (k == "busline") return "";  // (2.6.x roads: the region's buslines.json.gz and the timetable's buses – BakeWorld::readBuses)
  if (k == "service" || k == "price") return "services and prices live in patches only";
  if (k == "far") return "the far view: stage 2 (N6)";
  if (k == "area") return o.op == "del" ? "" : "an area is changed by its own operation";
  if (k == "note" || k == "route" || k == "works" || k == "lesson" || k == "yard") return "game content (" + k + ") lives in patches only";
  // --- 2.6 lane c ---
  if (k == "view" || k == "campath" || k == "scene") return "views, camera paths and scenes (" + k + ") live in patches only";
  // --- end 2.6 lane c ---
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

/** a mesh's attribute as a tile file's section holds it (the mesh's own, which may hold more than the file: made at load) */
std::vector<double> attrNumbers(const AttrPtr& a) {
  std::vector<double> out;
  if (!a) return out;
  out.reserve(a->length());
  if (a->type == AttrType::I16)
    for (int16_t v : a->i16) out.push_back(v);
  else if (a->type == AttrType::U8)
    for (uint8_t v : a->u8) out.push_back(v);
  else if (a->type == AttrType::F32)
    for (float v : a->f32) out.push_back(v);
  else if (a->type == AttrType::U16)
    for (uint16_t v : a->u16) out.push_back(v);
  else if (a->type == AttrType::I8)
    for (int8_t v : a->i8) out.push_back(v);
  else if (a->type == AttrType::I32)
    for (int32_t v : a->i32) out.push_back(v);
  else if (a->type == AttrType::U32)
    for (uint32_t v : a->u32) out.push_back(v);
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
  // (N6: the details of the facades of buildings made anew are the tile's details; the pictures on them its skins)
  if (overlay == "fdet") return overlay;
  if (overlay.rfind("skin:", 0) == 0) {
    // Strip internal #s / #p<N> suffixes from road/ground overlay patches for bake compatibility.
    const size_t hash = overlay.find('#', 5);
    return hash == std::string::npos ? overlay : overlay.substr(0, hash);
  }
  // (the paint of parking areas is paint: the tile's own layer)
  if (overlay == "pmark") return "mark";
  // (N6, rails: the tracks drawn anew are structures, as the map's build draws rails – objects.ts)
  if (overlay == "rails") return "struct";
  // --- 2.6 lane n --- (a tunnel's lamps – 2.5.0's overlay "glow" – are written as structures: their boxes hang under the
  // roof in their light colour; a tile's file has no layer that shines by itself, so in a baked tunnel they are lit as
  // the walls are)
  if (overlay == "glow") return "struct";
  // --- lane n: end ---
  return "";
}

/** the attribute of a layer's mesh that holds its bytes per corner */
const char* byteAttr(const std::string& layer) { return layer == "struct" || layer == "fdet" ? "color" : layer == "bldg" ? "astyle" : layer.rfind("skin:", 0) == 0 ? "uv" : "amat"; }

/** (N6) the meshes of the tile's own details (render/facadedetail: one per square, in levels of detail) */
std::vector<std::shared_ptr<Mesh>> detailMeshes(const LoadedTile& tile) {
  std::vector<std::shared_ptr<Mesh>> out;
  if (!tile.detail) return out;
  for (const ObjectPtr& child : tile.detail->children) {
    const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child);
    if (!lod || lod->levels.empty()) continue;
    if (std::shared_ptr<Mesh> m = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object); m && m->geometry) out.push_back(std::move(m));
  }
  return out;
}

bool isOverlay(const LoadedTile& tile, const Object3D* o) {
  for (const auto& e : tile.overlays)
    if (e.second.get() == o) return true;
  return false;
}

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

// --- the far view (N6) ------------------------------------------------------------------------------------

FarWork::FarWork(const FarGround& far, const TileGrid& grid, const std::vector<std::string>& around) : f(far), g(grid) {
  // the points within half a cell of the tiles (a building's corner counts for the point it is nearest to), in a tile
  // of the map (where none is, tools/build-far.ts filled the ground in from the nearest: that stays)
  if (f.cell <= 0 || g.size <= 0) return;
  const double half = f.cell / 2.0;
  for (const std::string& key : around) {
    const size_t bar = key.find('_');
    if (bar == std::string::npos) continue;
    const int ix = std::atoi(key.substr(0, bar).c_str()), iz = std::atoi(key.substr(bar + 1).c_str());
    const double x0 = g.x0 + ix * g.size, z0 = g.z0 + iz * g.size;
    const int i0 = std::max(0, static_cast<int>(std::ceil((x0 - half - f.minX) / f.cell))), i1 = std::min(f.w - 1, static_cast<int>(std::floor((x0 + g.size + half - f.minX) / f.cell)));
    const int j0 = std::max(0, static_cast<int>(std::ceil((z0 - half - f.minZ) / f.cell))), j1 = std::min(f.h - 1, static_cast<int>(std::floor((z0 + g.size + half - f.minZ) / f.cell)));
    for (int j = j0; j <= j1; j++)
      for (int i = i0; i <= i1; i++) {
        const double x = f.minX + static_cast<double>(i) * f.cell, z = f.minZ + static_cast<double>(j) * f.cell;
        const int ti = tileIndex(x, g.x0, g.size), tj = tileIndex(z, g.z0, g.size);
        if (g.has && !g.has(ti, tj)) continue;
        points.insert(static_cast<size_t>(j) * static_cast<size_t>(f.w) + static_cast<size_t>(i));
      }
  }
  for (const size_t k : points) {
    const double x = f.minX + static_cast<double>(k % static_cast<size_t>(f.w)) * f.cell, z = f.minZ + static_cast<double>(k / static_cast<size_t>(f.w)) * f.cell;
    for (const std::string& t : tilesInBox(g, {x - half - 1, z - half - 1, x + half + 1, z + half + 1})) needs.insert(t);
  }
}

void FarWork::tile(const TileHeader& hd, const std::vector<double>& hgt, const std::vector<double>& cov, const std::vector<double>& corners) {
  if (points.empty() || hgt.empty() || hd.terrainN < 2) return;
  const double x0 = hd.cx - hd.size / 2, z0 = hd.cz - hd.size / 2;
  // (tools/build-far.ts: the points inside the tile – one on its edge belongs to the tile it begins)
  const int i0 = std::max(0, static_cast<int>(std::ceil((x0 - f.minX) / f.cell))), i1 = std::min(f.w - 1, static_cast<int>(std::floor((x0 + hd.size - f.minX - 1e-6) / f.cell)));
  const int j0 = std::max(0, static_cast<int>(std::ceil((z0 - f.minZ) / f.cell))), j1 = std::min(f.h - 1, static_cast<int>(std::floor((z0 + hd.size - f.minZ - 1e-6) / f.cell)));
  for (int j = j0; j <= j1; j++)
    for (int i = i0; i <= i1; i++) {
      const size_t k = static_cast<size_t>(j) * static_cast<size_t>(f.w) + static_cast<size_t>(i);
      if (!points.count(k)) continue;
      const double x = f.minX + static_cast<double>(i) * f.cell, z = f.minZ + static_cast<double>(j) * f.cell;
      height[k] = tileGround(hd, hgt, x, z);
      int c = 0;
      if (hd.coverN > 0 && !cov.empty()) {
        const int cn = hd.coverN;
        const int ci = std::min(cn - 1, std::max(0, static_cast<int>(std::floor((x - x0) / hd.size * cn))));
        const int cj = std::min(cn - 1, std::max(0, static_cast<int>(std::floor((z - z0) / hd.size * cn))));
        const size_t at = static_cast<size_t>(cj) * static_cast<size_t>(cn) + static_cast<size_t>(ci);
        c = at < cov.size() ? static_cast<int>(cov[at]) : 0;
      }
      cover[k] = c;
    }
  // the buildings: every corner of their meshes, how high above the ground it is (in tile units: x, y, z per corner)
  for (size_t v = 0; v + 2 < corners.size(); v += 3) {
    const double x = hd.cx + corners[v] * POS_XZ_SCALE, y = hd.yBase + corners[v + 1] * POS_Y_SCALE, z = hd.cz + corners[v + 2] * POS_XZ_SCALE;
    const double above = y - tileGround(hd, hgt, x, z);
    if (above < 2) continue;
    const double i = std::round((x - f.minX) / f.cell), j = std::round((z - f.minZ) / f.cell);
    if (i < 0 || j < 0 || i >= f.w || j >= f.h) continue;
    const size_t k = static_cast<size_t>(j) * static_cast<size_t>(f.w) + static_cast<size_t>(i);
    if (!points.count(k)) continue;
    auto& b = built[k];
    b.first++;
    b.second += above;
  }
}

size_t FarWork::into(FarGround& out) const {
  size_t changed = 0;
  for (const size_t k : points) {
    const auto h = height.find(k);
    if (h == height.end() || k >= out.heights.size()) continue;
    const uint16_t v = quantised(h->second);
    const uint8_t c = static_cast<uint8_t>(cover.count(k) ? cover.at(k) : 0);
    if (out.heights[k] != v || (k < out.cover.size() && out.cover[k] != c)) changed++;
    out.heights[k] = v;
    if (k < out.cover.size()) out.cover[k] = c;
    if (out.buildings && k < out.buildings->size()) {
      const uint8_t b = buildingsAt(k);
      if ((*out.buildings)[k] != b) changed++;
      (*out.buildings)[k] = b;
    }
  }
  return changed;
}

uint16_t FarWork::quantised(double v) const {
  if (v != v || f.step <= 0) return static_cast<uint16_t>(FAR_NONE);
  return static_cast<uint16_t>(std::max(0.0, std::min(static_cast<double>(FAR_NONE - 1), std::round((v - f.base) / f.step))));
}

uint8_t FarWork::buildingsAt(size_t k) const {
  // (a few points – a shed, a bus shelter – are no houses)
  const auto b = built.find(k);
  if (b == built.end() || b->second.first < 12) return 0;
  return static_cast<uint8_t>(std::min(255.0, std::round(b->second.second / b->second.first * 2)));
}

std::vector<std::string> FarWork::lines(const FarGround* file, const std::set<std::string>& loaded) const {
  std::vector<std::string> out;
  const double half = f.cell / 2.0;
  for (const size_t k : points) {
    const double x = f.minX + static_cast<double>(k % static_cast<size_t>(f.w)) * f.cell, z = f.minZ + static_cast<double>(k / static_cast<size_t>(f.w)) * f.cell;
    // (only where every tile that counts for the point was there)
    bool all = true;
    for (const std::string& t : tilesInBox(g, {x - half - 1, z - half - 1, x + half + 1, z + half + 1})) all = all && loaded.count(t);
    if (!all) continue;
    std::string l = "far " + std::to_string(k) + " ";
    if (file) {
      if (k >= file->heights.size()) continue;
      l += std::to_string(file->heights[k]) + " " + std::to_string(k < file->cover.size() ? file->cover[k] : 0) + " " +
           std::to_string(file->buildings && k < file->buildings->size() ? (*file->buildings)[k] : 0);
    } else {
      const auto h = height.find(k);
      if (h == height.end()) continue;
      l += std::to_string(quantised(h->second)) + " " + std::to_string(cover.count(k) ? cover.at(k) : 0) + " " + std::to_string(f.buildings ? buildingsAt(k) : 0);
    }
    out.push_back(std::move(l));
  }
  return out;
}

namespace {

/** (N6) the corners a mesh's index uses (x, y, z each, in the tile's units) */
void usedCorners(const BufferAttribute& pos, const BufferAttribute* index, std::vector<double>& out) {
  std::vector<bool> used(pos.length() / 3, index == nullptr);
  if (index)
    for (size_t k = 0; k < index->length(); k++) {
      const size_t v = static_cast<size_t>(index->at(k));
      if (v < used.size()) used[v] = true;
    }
  for (size_t v = 0; v < used.size(); v++)
    if (used[v])
      for (size_t c = 0; c < 3; c++) out.push_back(pos.at(v * 3 + c));
}

/** (N6) the map's far view (none: it has none) */
Task<std::optional<FarGround>> readFarOf(MapFiles& files) {
  std::optional<Bytes> b = co_await files.bytes("far.bin.gz");
  if (!b) co_return std::nullopt;
  co_return parseFar(plat::isGzip(*b) ? plat::gunzip(*b) : *b);
}

/** (N6) a tile's file into the far view's work: its heights, cover and the buildings' corners its index uses */
void farOfFile(FarWork& work, const Bytes& file) {
  UnpackedTile t = unpackTile(plat::isGzip(file) ? plat::gunzip(file) : file);
  std::vector<double> corners;
  const SectionArray* pos = t.get("bldg_pos");
  const SectionArray* idx = t.get("bldg_idx");
  if (pos && idx) {
    std::vector<bool> used(pos->size() / 3, false);
    for (size_t k = 0; k < idx->size(); k++)
      if (const size_t v = static_cast<size_t>(idx->at(k)); v < used.size()) used[v] = true;
    for (size_t v = 0; v < used.size(); v++)
      if (used[v])
        for (size_t c = 0; c < 3; c++) corners.push_back(pos->at(v * 3 + c));
  }
  work.tile(t.header, numbers(t.get("hgt")), numbers(t.get("cov")), corners);
}

/** (N6) a loaded tile into the far view's work: as the game has it now – its rasters, the buildings drawn (its own as masked, those made anew) */
void farOfLoaded(FarWork& work, LoadedTile& tile) {
  std::vector<double> corners;
  for (const ObjectPtr& child : tile.group->children) {
    if (child->name != "bldg") continue;
    const auto m = std::dynamic_pointer_cast<Mesh>(child);
    if (!m || !m->geometry || !m->geometry->position()) continue;
    usedCorners(*m->geometry->position(), m->geometry->index.get(), corners);
  }
  const size_t cells = tile.header.coverN > 0 ? static_cast<size_t>(tile.header.coverN) * static_cast<size_t>(tile.header.coverN) : 0;
  std::vector<double> cov = numbers(tile.data.get("cov"), cells);
  const size_t n = tile.header.terrainN > 0 ? static_cast<size_t>(tile.header.terrainN) * static_cast<size_t>(tile.header.terrainN) : 0;
  work.tile(tile.header, numbers(tile.data.get("hgt"), n), cov, corners);
}

}  // namespace

// --- the world as the game opens it ----------------------------------------------------------------------

BakeWorld::~BakeWorld() {
  // (2.6.x roads: the buses' router – the overlay follows the net's graph, the lanes the world)
  busOverlay.reset();
  busGraph.reset();
  busLanes.reset();
  busNet.reset();
  // (the editor first: it listens to the tiles; the tracks' picture masks them)
  editor.reset();
  railPicture.reset();
  tiles.reset();
}

Task<std::shared_ptr<BakeWorld>> BakeWorld::open(std::shared_ptr<MapFiles> files, std::vector<std::shared_ptr<const PatchDoc>> patches) {
  auto w = std::make_shared<BakeWorld>();
  w->map = co_await MapLoader::open(std::move(files));
  w->set = std::make_shared<PatchSet>();
  // (as patch::attach does it – but with the patches given, not those the map's index lists)
  PatchSet& set = *w->set;
  set.generated = w->map->world.json.meta.generated;
  set.firstEdge = w->map->mapEdges > 0 || w->map->emptyBase ? w->map->mapEdges : -1;
  set.firstNode = w->map->mapNodes > 0 || w->map->emptyBase ? w->map->mapNodes : -1;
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
  // --- 2.6 lane n --- (what the game puts into the tiles' lists from the roads' records is baked as the game makes it:
  // the cars of the parking strips patches changed – lane s –, the lamps and trees along the roads they changed; the
  // net is read before the tiles here, so the lists are made once, with the roads as they are)
  {
    MapLoader* m = w->map.get();
    PatchSet* raw = w->set.get();
    raw->stripCars = [m, raw](double cx, double cz, double size, const std::vector<SignPost>& signs, const std::vector<TileObject>& objects, std::vector<ParkedCar>& cars,
                              std::vector<int32_t>& carIds) { stripCarsIntoTile(m->world, *raw, cx, cz, size, signs, objects, cars, carIds); };
    raw->streetThings = [m, raw](double cx, double cz, double size, std::vector<TileObject>& objects, std::vector<float>& trees, std::vector<int32_t>& treeIds) {
      streetThingsIntoTile(m->world, *raw, cx, cz, size, objects, trees, treeIds);
    };
  }
  // --- lane n: end ---
  // --- 2.6 lane t --- (the pictures the patches' areas put on the ground: drawn as the game draws them, and so
  // written – the triangles out of the tile's `ground`, into its `skin_*` with the buildings' pictures)
  w->tiles->setSurfaces(patch::surfacePictures(*s));
  // --- lane t: end ---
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
  // (N6, rails: a tile that comes gets its part of the tracks' picture – as the game's railEditTile)
  w->tiles->onTile([self](LoadedTile& t, bool loaded) {
    if (loaded && self->railPicture) self->railPicture->tileCame(t.key);
  });
  co_return w;
}

// --- (N6) rails, stops, lines -------------------------------------------------------------------------------

Task<void> BakeWorld::readTransit() {
  transitBase.rails = co_await map->rails();
  transitBase.stops = co_await map->stops();
  transitBase.lines = co_await map->lines();
  transitBase.timetable = co_await map->timetable();
  transit = patch::applyTransit(*set, transitBase);
}

// --- 2.6.x roads: the city buses' lines ---------------------------------------------------------------------

namespace {

/** a course of the whole map's network as a polyline (NetIndex::trace's path – as game/game_busedit.cpp) */
struct BusCourse {
  std::vector<double> pts;
  void moveTo(double x, double z) { lineTo(x, z); }
  void lineTo(double x, double z) {
    pts.push_back(x);
    pts.push_back(0);
    pts.push_back(z);
  }
};

}  // namespace

Task<void> BakeWorld::readBuses() {
  // (the stop places the game counts the lines' file on: the map's own file's – a part with stops baked says how many)
  busPlaces = transitBase.stops ? static_cast<int>(transitBase.stops->places.size()) : 0;
  if (map->part && map->part->bake.places > 0) busPlaces = map->part->bake.places;
  busBase.lines = co_await loadBusLinesJson(map.get(), busPlaces);
  busBase.stops = transit.edited && transit.stops ? transit.stops : transitBase.stops;
  bool any = false;
  for (const patch::Loaded& l : set->patches)
    for (const Op& o : l.doc->ops) any = any || patch::busKind(o.op == "add" ? o.k : o.t.k);
  if (!any) co_return;
  // the router: as the game's – the whole map's network with the roads patches changed, else the loaded world's
  World& world = map->world;
  busLanes = std::make_unique<LaneGraph>(world);
  std::shared_ptr<const NetData> net;
  try {
    net = co_await map->net();
  } catch (...) {
    net = nullptr;
  }
  RouteGraph* graph = nullptr;
  if (net) {
    busNet = std::make_shared<NetIndex>(net);
    busOverlay = std::make_unique<RouteOverlay>(busNet->graph);
    if (map->part)
      for (const int id : map->part->bake.gone) busOverlay->closeEdge(id);
    for (const Edge* e : world.allEdges)
      if (set->netTouched.count(e->id)) busOverlay->follow(*busLanes, *e);
    for (const auto& entry : set->netGone)
      if (!world.edges[entry.first]) busOverlay->closeEdge(entry.first);
    busOverlay->flush();
    graph = &busNet->graph;
  } else {
    busGraph = std::make_unique<RouteGraph>(routeGraphOf(*busLanes));
    graph = busGraph.get();
  }
  MapLoader* m = map.get();
  NetIndex* index = busNet.get();
  const auto spotOf = [m, index](double x, double z) -> std::optional<patch::RoadSpotAt> {
    SurfaceHit hit;
    if (m->ready(x, z, 40) && m->world.nearestRoad(x, z, 30, 0, hit) && hit.edge) {
      PolyProjection p;
      projectOnPolyline(hit.edge->pl, x, z, p);
      return patch::RoadSpotAt{hit.edge->id, p.s, hit.edge->len};
    }
    if (!index) return std::nullopt;
    const std::optional<NetSpot> s = index->nearest(x, z, 30);
    if (!s) return std::nullopt;
    BusCourse c;
    index->trace(s->edge, c);
    const Polyline3 pl = makePolyline(std::move(c.pts));
    PolyProjection p;
    projectOnPolyline(pl, x, z, p);
    return patch::RoadSpotAt{s->edge, p.s, pl.len};
  };
  const patch::BusRouter router = [graph, spotOf](const std::vector<patch::LineCall>& calls) -> std::optional<patch::BusRoute> {
    std::vector<patch::RoadSpotAt> at;
    for (const patch::LineCall& c : calls) {
      const std::optional<patch::RoadSpotAt> s = spotOf(c.x, c.z);
      if (!s) return std::nullopt;
      at.push_back(*s);
    }
    return patch::routeOverWays(*graph, at);
  };
  buses = patch::applyBusLines(*set, busBase, router);
  // (a map without a lines' file of its own: the file the bake writes names the map's build and its stop places, as the
  //  game checks it – BusLines::fits)
  if (buses.edited && buses.lines && buses.lines->map.empty()) {
    auto file = std::make_shared<BusLinesJson>(*buses.lines);
    file->map = world.json.meta.generated;
    file->places = busPlaces;
    if (file->v == 0) file->v = 1;
    buses.lines = std::move(file);
  }
}

std::shared_ptr<const BusLinesJson> BakeWorld::busLinesNow() const { return buses.edited && buses.lines ? buses.lines : busBase.lines; }

std::shared_ptr<const TimetableJson> BakeWorld::timetableWithBuses() const {
  const TimetableJson* tt = timetableNow();
  bool headways = false;
  for (size_t i = 0; i < buses.headways.size(); i++) headways = headways || (!buses.headways[i].empty() && i < buses.metres.size() && !buses.metres[i].empty());
  if (!headways) return tt ? std::make_shared<const TimetableJson>(*tt) : nullptr;
  auto out = tt ? std::make_shared<TimetableJson>(*tt) : std::make_shared<TimetableJson>();
  if (!tt) out->version = 2;
  patch::addBusHeadways(*out, buses);
  return out;
}

// --- roads: end ---

const std::vector<RailJson>* BakeWorld::railsNow() const { return transit.edited && transit.rails ? transit.rails.get() : transitBase.rails.get(); }
const StopsJson* BakeWorld::stopsNow() const { return transit.edited ? transit.stops.get() : transitBase.stops.get(); }
const LinesJson* BakeWorld::linesNow() const { return transit.edited ? transit.lines.get() : transitBase.lines.get(); }
const TimetableJson* BakeWorld::timetableNow() const { return transit.edited ? transit.timetable.get() : transitBase.timetable.get(); }

std::vector<double> BakeWorld::transitBox() const {
  std::vector<double> box{1e300, 1e300, -1e300, -1e300};
  const auto take = [&](const std::vector<double>& p) {
    for (size_t i = 0; i + 2 < p.size(); i += 3) {
      box[0] = std::min(box[0], p[i]);
      box[1] = std::min(box[1], p[i + 2]);
      box[2] = std::max(box[2], p[i]);
      box[3] = std::max(box[3], p[i + 2]);
    }
  };
  if (transit.edited && transit.rails)
    for (const int i : transit.drawn)
      if (i >= 0 && static_cast<size_t>(i) < transit.rails->size()) take((*transit.rails)[static_cast<size_t>(i)].p);
  if (transit.edited)
    for (const std::vector<double>& p : transit.hidden) take(p);
  if (!(box[0] <= box[2])) box.clear();
  return box;
}

Task<void> BakeWorld::drawTransit() {
  if (!transit.edited || !transit.rails || (transit.drawn.empty() && transit.hidden.empty())) co_return;
  // the ground under the pieces drawn anew, as the game has it (the piers of a bridge of their own stand on it): their
  // tiles read one by one first – the picture is made at once, the game makes it with the tiles round the player there
  const TileGrid g = map->tiles;
  auto ground = std::make_shared<std::map<std::string, std::pair<TileHeader, std::vector<double>>>>();
  std::set<std::string> keys;
  for (const int i : transit.drawn) {
    if (i < 0 || static_cast<size_t>(i) >= transit.rails->size()) continue;
    const std::vector<double>& p = (*transit.rails)[static_cast<size_t>(i)].p;
    for (size_t k = 0; k + 2 < p.size(); k += 3) keys.insert(tileKey(tileIndex(p[k], g.x0, g.size), tileIndex(p[k + 2], g.z0, g.size)));
  }
  for (const std::string& key : keys) {
    LoadedTile* t = co_await loadTile(key);
    if (!t || t->header.terrainN < 2 || t->heights.size() < static_cast<size_t>(t->header.terrainN) * static_cast<size_t>(t->header.terrainN)) continue;
    // (the tile's heights are in metres: read them as such)
    TileHeader h = t->header;
    h.terrainMin = 0;
    h.terrainScale = 1;
    (*ground)[key] = {h, std::vector<double>(t->heights.begin(), t->heights.end())};
  }
  World* world = &map->world;
  railPicture = std::make_unique<RailPicture>(
      *tiles,
      [ground, g](double x, double z) {
        const auto it = ground->find(tileKey(tileIndex(x, g.x0, g.size), tileIndex(z, g.z0, g.size)));
        return it == ground->end() ? JS_NAN : tileGround(it->second.first, it->second.second, x, z);
      },
      // (as game/game_railedit.cpp asks: on a carriageway at that height)
      [world](double x, double z, double y) {
        SurfaceHit hit;
        return world->surfaceAt(x, z, y + 1.2, hit) && hit.zone == 0 && std::abs(hit.y - y) < 1.2;
      });
  railPicture->set(transit);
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

std::optional<Bytes> bakedTile(const LoadedTile& tile0, const Bytes& file, const PatchSet& set, std::string* why, const RoadRegen* roads) {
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
  // (the layers whose meshes are written: the header says so, so the load does not do its own work on them again)
  std::vector<std::string> meshesBaked;
  const LoadedTile::Base* base = tile.base.get();
  // (2.6 lane n: the tile's walls as they are written, where the cars' outlines changed them)
  std::vector<float> wallsNow;
  bool wallsSet = false;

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
      if (patchCarWalls(seg && seg->type == SectionType::F32 ? &seg->f32 : nullptr, base->cars, cars, tile.data.carIds, walls)) {
        replace("collSeg", SectionData(SectionArray(walls)));
        wallsNow = walls;
        wallsSet = true;
      }
      changed = true;
    }
  }
  // --- 2.6 lane n --- (the hedges of the medians made anew: the tile's own line of a hedge that is gone or made anew
  // out of its walls, the lines of those that stand there now in – as the game collides with them, game.cpp)
  const SectionArray* segNow = tile.data.get("collSeg");
  if (roads && (wallsSet || !segNow || segNow->type == SectionType::F32)) {
    if (!wallsSet && segNow) wallsNow = segNow->f32;
    std::vector<float> kept;
    for (size_t i = 0; i + 4 < wallsNow.size(); i += 5) {
      const float* q = wallsNow.data() + i;
      if (roads->hedgeMasked((q[0] + q[2]) / 2.0, q[4] + 0.4, (q[1] + q[3]) / 2.0)) continue;
      kept.insert(kept.end(), q, q + 5);
    }
    const bool went = kept.size() != wallsNow.size();
    const std::vector<double>* more = roads->furnitureWallsOf(tile.key);
    if (more)
      for (const double v : *more) kept.push_back(static_cast<float>(v));
    if (went || more) {
      replace("collSeg", SectionData(SectionArray(kept)));
      changed = true;
    }
  }
  // --- lane n: end ---
  // the collision rings without the buildings deleted for good
  {
    std::vector<float> pts;
    std::vector<uint16_t> cnt;
    std::vector<uint8_t> skip;
    // (N6: a building whose collision is switched off keeps its outline, its sides skipped – where the game reads the
    //  skipped sides: in a tile whose header says nothing stands in a lane, game.cpp onTile; else it goes)
    if (bakedRings(set, tile, pts, cnt, skip, h.clr && *h.clr)) {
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
  for (const std::string layer : {"ground", "mark", "struct", "bldg", "fdet"}) {
    bool masked = false;
    for (const auto& f : tile.fullIndex) masked = masked || f.first == layer || (layer == "fdet" && f.first.rfind("fdet#", 0) == 0);
    std::vector<std::shared_ptr<Mesh>> extra;
    for (const auto& o : tile.overlays)
      if (fileLayer(o.first) == layer && o.second && o.second->geometry && o.second->geometry->index && o.second->geometry->index->length() > 0) extra.push_back(o.second);
    if (!masked && extra.empty()) continue;
    std::shared_ptr<Mesh> own = ownMesh(tile, layer);
    const SectionArray* fpos = u.get(layer + "_pos");
    const SectionArray* fa8 = u.get(layer + "_a8");
    std::vector<double> pos = numbers(fpos), a8 = numbers(fa8), idx;
    const size_t filePos0 = pos.size(), fileA80 = a8.size();
    if (own && own->geometry && own->geometry->index) {
      const BufferAttribute& i = *own->geometry->index;
      idx.reserve(i.length());
      for (size_t k = 0; k < i.length(); k++) idx.push_back(i.at(k));
    }
    // (a tile's own mesh may hold more than its file: the load's own work on it – the kerb caps `enhanceGroundKerbs`
    //  adds (render/tiles.cpp) – lives in the mesh's positions and materials only.  The part holds what is drawn, so
    //  they go with the index that names them: an index over the file's own vertices would point past its end)
    if (own && own->geometry) {
      if (const AttrPtr mp = own->geometry->position(); mp && static_cast<size_t>(mp->count()) * 3 > pos.size()) pos = attrNumbers(mp);
      if (const AttrPtr ma = own->geometry->getAttribute(byteAttr(layer)); ma && ma->itemSize == 1 && static_cast<size_t>(ma->count()) > a8.size()) a8 = attrNumbers(ma);
    }
    // (N6: the tile's own details are its squares' meshes, all on the corners of `fdet_pos`)
    if (layer == "fdet")
      for (const std::shared_ptr<Mesh>& m : detailMeshes(tile))
        if (m->geometry->index)
          for (size_t k = 0; k < m->geometry->index->length(); k++) idx.push_back(m->geometry->index->at(k));
    for (const std::shared_ptr<Mesh>& m : extra) {
      const BufferGeometry& g = *m->geometry;
      const AttrPtr p = g.getAttribute("position"), a = g.getAttribute(byteAttr(layer));
      const double first = static_cast<double>(pos.size() / 3);
      if (!p || !a) continue;
      for (size_t k = 0; k < p->length(); k++) pos.push_back(p->at(k));
      for (size_t k = 0; k < a->length(); k++) a8.push_back(a->at(k));
      for (size_t k = 0; k < g.index->length(); k++) idx.push_back(first + g.index->at(k));
    }
    // (also when only the mesh's own work on it added vertices: its index names them, so they go into the tile too)
    if (!extra.empty() || pos.size() != filePos0 || a8.size() != fileA80) {
      replace(layer + "_pos", coded(layer + "_pos", typed(fpos ? fpos->type : SectionType::I16, pos)));
      replace(layer + "_a8", coded(layer + "_a8", typed(SectionType::U8, a8)));
      if (layer == "bldg" && !extra.empty()) {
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
    meshesBaked.push_back(layer);
    changed = true;
    // --- 2.6.x maps lane (G6): a layer written anew has no owner runs of the file any more – they named its old triangles
    // (world/tileown.h; a bake that writes them is the next step of 7.3's plan) ---
    drop.insert(layer + "_own");
    // --- maps lane: end ---
  }
  // (N6) the pictures on the buildings: the tile's own (masked) and those made anew, each asset's triangles a run of
  // `skin_idx` – the corners each one uses, with their u, v (render/tiles.cpp addSkins reads them)
  {
    std::map<std::string, std::vector<std::shared_ptr<Mesh>>> skins;
    bool any = false;
    for (const ObjectPtr& child : tile.group->children) {
      if (child->name.rfind("skin:", 0) != 0) continue;
      const bool overlay = isOverlay(tile, child.get());
      any = any || overlay;
      std::string id = child->name.substr(5);
      if (const size_t hash = id.find('#'); hash != std::string::npos) id.resize(hash);
      if (const auto m = std::dynamic_pointer_cast<Mesh>(child); m && m->geometry && m->geometry->index) skins[id].push_back(m);
    }
    for (const auto& f : tile.fullIndex) any = any || f.first.rfind("skin:", 0) == 0;
    if (any) {
      std::vector<double> pos, uv, idx, run;
      Json ids = Json::makeArray();
      for (const auto& [id, meshes] : skins) {
        const size_t first = idx.size();
        for (const std::shared_ptr<Mesh>& m : meshes) {
          const BufferGeometry& g = *m->geometry;
          const AttrPtr p = g.getAttribute("position"), t = g.getAttribute("uv");
          if (!p || !t) continue;
          const bool customTransform =
              std::abs(m->position.x - h.cx) > 1e-6 || std::abs(m->position.y - h.yBase) > 1e-6 || std::abs(m->position.z - h.cz) > 1e-6 ||
              std::abs(m->scale.x - POS_XZ_SCALE) > 1e-9 || std::abs(m->scale.y - POS_Y_SCALE) > 1e-9 || std::abs(m->scale.z - POS_XZ_SCALE) > 1e-9;
          std::map<size_t, size_t> corner;
          for (size_t k = 0; k < g.index->length(); k++) {
            const size_t v = static_cast<size_t>(g.index->at(k));
            auto [it, fresh] = corner.emplace(v, pos.size() / 3);
            if (fresh) {
              if (customTransform) {
                pos.push_back(((m->position.x - h.cx) + p->at(v * 3 + 0) * m->scale.x) / POS_XZ_SCALE);
                pos.push_back(((m->position.y - h.yBase) + p->at(v * 3 + 1) * m->scale.y) / POS_Y_SCALE);
                pos.push_back(((m->position.z - h.cz) + p->at(v * 3 + 2) * m->scale.z) / POS_XZ_SCALE);
              } else {
                for (size_t c = 0; c < 3; c++) pos.push_back(p->at(v * 3 + c));
              }
              for (size_t c = 0; c < 2; c++) uv.push_back(t->at(v * 2 + c));
            }
            idx.push_back(static_cast<double>(it->second));
          }
        }
        if (idx.size() == first) continue;
        ids.push(Json(id));
        run.push_back(static_cast<double>(first));
        run.push_back(static_cast<double>(idx.size() - first));
      }
      if (ids.array.empty()) {
        header.object.erase("skins");
        for (const char* old : {"skin_pos", "skin_uv", "skin_idx", "skin_run"}) drop.insert(old);
      } else {
        header.set("skins", std::move(ids));
        replace("skin_pos", SectionData(typed(SectionType::I16, pos)));
        replace("skin_uv", SectionData(typed(SectionType::F32, uv)));
        replace("skin_idx", SectionData(typed(SectionType::U32, idx)));
        replace("skin_run", SectionData(typed(SectionType::U32, run)));
      }
      changed = true;
    }
  }
  if (!meshesBaked.empty()) {
    Json baked = Json::makeArray();
    // (what the tile already says of it: a part written anew from a part keeps the layers the last bake wrote)
    const Json& had = header.at("meshes");
    if (had.isArray())
      for (const Json& e : had.array)
        if (std::find(meshesBaked.begin(), meshesBaked.end(), e.asStr()) == meshesBaked.end()) baked.push(e);
    for (const std::string& l : meshesBaked) baked.push(l);
    header.set("meshes", std::move(baked));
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

/**
 * (N6) does an operation give its building what the bake cannot write: a picture whose asset cannot go into the part
 * (only one the patch carries – "in": "asset:<id>", a free licence – goes beside its tiles; patch/assets.h)?  Facade
 * details, pictures and the collision switch are baked otherwise (2.4.0, N6).
 */
bool buildingHeld(const PatchDoc& doc, const Op& o) {
  if (!o.v.isObject()) return false;
  for (const char* k : {"wt", "rt"}) {
    const Json& id = o.v.at(k);
    if (!id.isString() || id.str.empty()) continue;
    bool carried = false;
    if (doc.assets.isArray())
      for (const Json& j : doc.assets.array) carried = carried || (j.at("id").asStr() == id.str && j.at("in").asStr() == "asset:" + id.str);
    if (!carried) return true;
  }
  return false;
}

}  // namespace

void splitForBake(const PatchDoc& doc, PatchDoc& baked, std::vector<size_t>& bakedIndex, PatchDoc& rest, std::vector<size_t>& restIndex, std::vector<std::string>& restWhy) {
  baked = doc;
  rest = doc;
  baked.ops.clear();
  rest.ops.clear();
  // (lane B, 2.4.0: a building is baked whole or not at all – N6: one with a picture the part cannot carry stays an overlay)
  std::set<std::string> held;
  for (const Op& o : doc.ops)
    if (const std::string key = buildingKey(doc, o); !key.empty() && buildingHeld(doc, o)) held.insert(key);
  for (size_t i = 0; i < doc.ops.size(); i++) {
    const Op& o = doc.ops[i];
    if (const std::string key = buildingKey(doc, o); !key.empty() && held.count(key)) {
      rest.ops.push_back(o);
      restIndex.push_back(i);
      restWhy.push_back("a building with a picture whose asset the patch does not carry (not free, or only an address): it cannot go into the part");
      continue;
    }
    if (o.op == "area" && o.rule.isObject()) {
      // an area: its rules asked by place stay; the others (attributes of roads, cover, parking, no trees) are baked
      Op a = o, b = o;
      a.rule = Json::makeObject();
      b.rule = Json::makeObject();
      // (2.6.13 lane trees: the trees an area makes models are baked into its tiles' lists – unless it is the whole map:
      //  a bake writes the pieces it loads, so such a rule stays in the patch, as a world rule over the whole map does)
      double ax0 = 1e300, az0 = 1e300, ax1 = -1e300, az1 = -1e300;
      for (size_t k = 0; k + 1 < o.p.size(); k += 2) {
        ax0 = std::min(ax0, o.p[k]);
        ax1 = std::max(ax1, o.p[k]);
        az0 = std::min(az0, o.p[k + 1]);
        az1 = std::max(az1, o.p[k + 1]);
      }
      const bool wholeMap = ax1 - ax0 > TREE_RULE_BAKE_SIDE || az1 - az0 > TREE_RULE_BAKE_SIDE;
      for (const auto& [k, v] : o.rule.object) (byPlace(k) || (k == "treeModel" && wholeMap) ? b.rule : a.rule).set(k, v);
      if (!a.rule.object.empty()) {
        baked.ops.push_back(std::move(a));
        bakedIndex.push_back(i);
      }
      if (!b.rule.object.empty()) {
        const bool trees = b.rule.has("treeModel");
        rest.ops.push_back(std::move(b));
        restIndex.push_back(i);
        restWhy.push_back(trees ? "trees made models over the whole map: a bake writes the pieces it loads" : "an area's rules asked by place (traffic, people) live in patches only");
      }
      continue;
    }
    if (o.op == "set" && o.t.k != "building" && o.v.isObject() && o.v.has("col") && o.v.object.size() > 1 && notBaked(o).empty()) {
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
  // (N6, rails: what the patches make of the tracks, stops and lines – and where the tracks drawn anew or taken away lie)
  co_await w->readTransit();
  if (const std::vector<double> tb = w->transitBox(); tb.size() == 4) {
    box[0] = std::min(box[0], tb[0]);
    box[1] = std::min(box[1], tb[1]);
    box[2] = std::max(box[2], tb[2]);
    box[3] = std::max(box[3], tb[3]);
  }
  const bool anywhere = box[0] <= box[2];
  if (anywhere) r.box = box;
  std::set<std::string> keys;
  if (anywhere) {
    // the network round everything the patches touch – far enough that the junctions at its edge are whole
    const double cx = (box[0] + box[2]) / 2, cz = (box[1] + box[3]) / 2;
    const double radius = std::hypot(box[2] - box[0], box[3] - box[1]) / 2 + 600;
    co_await w->loadAround(cx, cz, radius);
    // (N6, rails: the tracks' picture, into each tile as it comes)
    co_await w->drawTransit();
    // the tiles: where the patches act (and a margin for the corners of the junctions and the footprints of the roads
    // made anew), and every tile the roads made anew reach into
    const double m = 300;
    for (const std::string& k : tilesInBox(w->map->tiles, {box[0] - m, box[1] - m, box[2] + m, box[3] + m})) keys.insert(k);
    if (const RoadRegen* roads = w->editor->roadRegen())
      for (const std::string& k : roads->tilesTouched()) keys.insert(k);
  }
  co_await w->readBuses();  // (2.6.x roads: the buses' lines, routed over the roads as the game has them)
  std::map<std::string, Bytes> tilesOut;
  for (const std::string& key : keys) {
    LoadedTile* tile = co_await w->loadTile(key);
    if (!tile) continue;
    // (B3/N6: what became of the collision switches of the tile's buildings – the game reports it in onTile)
    reportCollision(*w->set, *tile);
    std::optional<Bytes> file = co_await w->tileFile(key);
    if (!file) continue;
    std::string why;
    std::optional<Bytes> baked = bakedTile(*tile, *file, *w->set, &why, w->editor->roadRegen());  // (2.6 lane n: with the hedges' walls)
    if (!why.empty()) r.notes.push_back("tile " + key + ": " + why);
    if (baked) tilesOut[key] = gzipBytes(*baked);
  }
  // (N6) the far view round the tiles written, worked out from them as the map's build works it out from all of them
  std::map<std::string, Bytes> farOut;
  if (!tilesOut.empty()) {
    std::optional<FarGround> far = co_await readFarOf(*w->map->files());
    if (far && far->cell > 0) {
      std::vector<std::string> written;
      for (const auto& [key, b] : tilesOut) written.push_back(key);
      FarWork work(*far, w->map->tiles, written);
      for (const std::string& key : work.needs) {
        const auto it = tilesOut.find(key);
        std::optional<Bytes> b = it != tilesOut.end() ? std::optional<Bytes>(it->second) : co_await w->tileFile(key);
        if (b) farOfFile(work, *b);
      }
      FarGround now = *far;
      r.farChanged = work.into(now);
      if (r.farChanged > 0) farOut["far.bin.gz"] = gzipBytes(packFar(now));
    }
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
      // (N6, rails: the part's tracks are numbered anew – a piece is found by its ends and middle; stop places and lines
      //  keep their numbers)
      if (t.k == "rail") t.n = -1;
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
  std::map<std::string, Bytes> mapsOut = std::move(farOut);
  for (const auto& [key, text] : w->chunkNow) {
    mapsOut["w/" + key + ".json.gz"] = gzipBytes(Bytes(text.begin(), text.end()));
    r.chunksWritten.push_back(key);
  }
  for (const auto& [key, b] : tilesOut) r.tilesWritten.push_back(key);
  // (N6, rails) the region's tracks, stops, lines and timetables as the patches have them – those that differ from the
  // map's (with the part baked over)
  if (w->transit.edited) {
    const patch::TransitBase& was = w->transitBase;
    const patch::TransitResult& now = w->transit;
    const auto put = [&](const std::string& path, const std::string& text, const std::string& before) {
      if (text == before) return;
      mapsOut[path] = gzipBytes(Bytes(text.begin(), text.end()));
      r.transitWritten.push_back(path);
    };
    if (now.rails) {
      RailsFileJson a, b;
      a.rails = *now.rails;
      if (was.rails) b.rails = *was.rails;
      put("rails.json.gz", jsonText(a), was.rails ? jsonText(b) : std::string());
    }
    if (now.stops) put("stops.json.gz", jsonText(*now.stops), was.stops ? jsonText(*was.stops) : std::string());
    if (now.lines) put("lines.json.gz", jsonText(*now.lines), was.lines ? jsonText(*was.lines) : std::string());
    if (now.timetable) put("timetable.json.gz", jsonText(*now.timetable), was.timetable ? jsonText(*was.timetable) : std::string());
    if (!now.broken.empty()) r.notes.push_back(std::to_string(now.broken.size()) + " line(s) of the trams have no way over the tracks with the patches: they run no more (as in a game with the patches)");
    if (!now.drawn.empty() || !now.hidden.empty())
      r.notes.push_back("tracks: " + std::to_string(now.drawn.size()) + " drawn into the tiles, " + std::to_string(now.hidden.size()) + " of the map's taken out of them");
  }
  // --- 2.6.x roads --- (the city buses' lines as the patches have them, routed as the game routes them; the buses of
  // their headways in the timetable – a game with the part and without the patch runs the same buses)
  if (w->buses.edited) {
    const auto put = [&](const std::string& path, const std::string& text, const std::string& before) {
      if (text == before) return;
      mapsOut[path] = gzipBytes(Bytes(text.begin(), text.end()));
      if (std::find(r.transitWritten.begin(), r.transitWritten.end(), path) == r.transitWritten.end()) r.transitWritten.push_back(path);
    };
    if (const std::shared_ptr<const BusLinesJson> now = w->busLinesNow()) put("buslines.json.gz", jsonText(*now), w->busBase.lines ? jsonText(*w->busBase.lines) : std::string());
    const TimetableJson* was = w->timetableNow();
    if (const std::shared_ptr<const TimetableJson> tt = w->timetableWithBuses()) put("timetable.json.gz", jsonText(*tt), was ? jsonText(*was) : std::string());
    if (!w->buses.broken.empty()) r.notes.push_back(std::to_string(w->buses.broken.size()) + " line(s) of the buses have no way over the roads with the patches: they run no more (as in a game with the patches)");
  }
  // --- roads: end ---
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
  // (N6, rails: stop places put in are numbered after the map's own – the city buses' lines count on those)
  if (info.places <= 0 && w->transitBase.stops && w->transit.edited && w->transit.stops && w->transit.stops->places.size() != w->transitBase.stops->places.size())
    info.places = static_cast<int>(w->transitBase.stops->places.size());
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
  // (a picture's u, v are fractions: to a thousandth)
  const double scale = layer.rfind("skin:", 0) == 0 ? 1000 : 1;
  const auto corner = [&](size_t v) {
    uint64_t h = 1469598103934665603ull;
    for (size_t k = 0; k < 3; k++) h = mix(h, static_cast<uint64_t>(static_cast<int64_t>(std::llround(p->at(v * 3 + k)))));
    for (size_t k = 0; k < per; k++) h = mix(h, static_cast<uint64_t>(std::llround(a->at(v * per + k) * scale)));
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
    if (isOverlay(tile, child.get())) layer = fileLayer(layer).empty() ? layer : fileLayer(layer);
    if (layer != "ground" && layer != "mark" && layer != "struct" && layer != "bldg" && layer != "fdet" && layer.rfind("skin:", 0) != 0) continue;
    triangles(*m->geometry, layer, tris[layer]);
  }
  // (N6: the tile's own details, as the game draws them – render/facadedetail)
  for (const std::shared_ptr<Mesh>& m : detailMeshes(tile)) triangles(*m->geometry, "fdet", tris["fdet"]);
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
      if (const SectionArray* k = tile.data.get("collSkip"); k && k->type == SectionType::U8) skip = k->u8;
    }
    // (each ring by the sides that are in the way – a side skipped is none – in a tile whose header says nothing of
    //  it stands in a lane; else, as the game takes them then, every side: game.cpp onTile)
    const bool skips = h.clr && *h.clr;
    size_t o = 0;
    for (const uint16_t n : cnt) {
      std::string ring = "ring";
      bool some = false;
      for (size_t i = 0; i < n && o + i * 2 + 1 < pts.size(); i++) {
        const size_t side = o / 2 + i;
        if (skips && (side >> 3) < skip.size() && (skip[side >> 3] & (1 << (side & 7))) != 0) {
          ring += " -";
          continue;
        }
        ring += fmt(" %.2f", pts[o + i * 2]) + fmt(",%.2f", pts[o + i * 2 + 1]);
        some = true;
      }
      o += static_cast<size_t>(n) * 2;
      if (some) l.push_back(ring);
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

Task<WorldShot> shootWorld(BakeWorld& w, std::vector<std::string> keys, std::vector<std::string> farAround, FarFrom farFrom) {
  WorldShot s;
  for (const Edge* e : w.map->world.allEdges) s.net.push_back(edgeLine(*e));
  for (const Node* n : w.map->world.allNodes) s.net.push_back("node " + std::to_string(n->id) + " " + jsonText(w.map->world.nodeRecord(*n)));
  std::sort(s.net.begin(), s.net.end());
  std::optional<FarGround> far;
  if (farFrom != FarFrom::None && !farAround.empty()) far = co_await readFarOf(*w.map->files());
  std::unique_ptr<FarWork> work;
  if (far) work = std::make_unique<FarWork>(*far, w.map->tiles, farAround);
  std::set<std::string> loaded;
  for (const std::string& key : keys) {
    LoadedTile* tile = co_await w.loadTile(key);
    if (!tile) continue;
    s.tiles[key] = tileLines(*tile, *w.set);
    loaded.insert(key);
    if (work && farFrom == FarFrom::Tiles && work->needs.count(key)) farOfLoaded(*work, *tile);
  }
  // (a tile the map does not have counts as there)
  if (work)
    for (const std::string& t : work->needs)
      if (!loaded.count(t) && !(co_await w.map->files()->bytes(tilePath(t)))) loaded.insert(t);
  if (work) s.far = work->lines(farFrom == FarFrom::File ? &*far : nullptr, loaded);
  std::sort(s.far.begin(), s.far.end());
  // (N6, rails) the files the game builds its trams from – each entry of each list a line
  const auto entries = [&](const std::string& file, const std::string& text) {
    Json j;
    if (!Json::parse(text, j) || !j.isObject()) {
      s.transit.push_back(file + " " + text);
      return;
    }
    for (const auto& [k, v] : j.object) {
      const std::string name = file + "." + std::string(k);
      if (v.isArray())
        for (size_t i = 0; i < v.array.size(); i++) s.transit.push_back(name + " " + std::to_string(i) + " " + v.array[i].stringify());
      else s.transit.push_back(name + " " + v.stringify());
    }
  };
  if (const std::vector<RailJson>* rails = w.railsNow()) {
    RailsFileJson f;
    f.rails = *rails;
    entries("rails", jsonText(f));
  }
  if (const StopsJson* st = w.stopsNow()) entries("stops", jsonText(*st));
  if (const LinesJson* li = w.linesNow()) entries("lines", jsonText(*li));
  // (2.6.x roads: with the buses' lines, and the timetable with their buses)
  if (const std::shared_ptr<const TimetableJson> tt = w.timetableWithBuses()) entries("timetable", jsonText(*tt));
  if (const std::shared_ptr<const BusLinesJson> bl = w.busLinesNow()) entries("buslines", jsonText(*bl));
  std::sort(s.transit.begin(), s.transit.end());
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
  lines("far view", a.far, b.far);
  lines("transit", a.transit, b.transit);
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
  // (where the bake looked: the patches' box and the tracks they draw or take away – N6, rails)
  const std::vector<double> box = result.box.size() == 4 ? result.box : patchesBox(patches);
  if (box.empty() && result.transitWritten.empty()) co_return "";
  const bool anywhere = !box.empty();
  const double cx = anywhere ? (box[0] + box[2]) / 2 : 0, cz = anywhere ? (box[1] + box[3]) / 2 : 0;
  const double radius = anywhere ? std::hypot(box[2] - box[0], box[3] - box[1]) / 2 + 600 : 0;
  std::vector<std::string> keys;
  WorldShot a, b;
  {
    // the map as it was, the patches as the overlay
    std::shared_ptr<BakeWorld> w = co_await BakeWorld::open(files, patches);
    co_await w->readTransit();
    if (anywhere) {
      co_await w->loadAround(cx, cz, radius);
      co_await w->drawTransit();
      std::set<std::string> k(result.tilesWritten.begin(), result.tilesWritten.end());
      for (const std::string& t : tilesInBox(w->map->tiles, {box[0] - 300, box[1] - 300, box[2] + 300, box[3] + 300})) k.insert(t);
      keys.assign(k.begin(), k.end());
    }
    co_await w->readBuses();  // (2.6.x roads)
    a = co_await shootWorld(*w, keys);
  }
  if (result.farChanged > 0) {
    // (N6) the far view: the part's is what the map's build would work out from its tiles – the tiles with what was
    // baked, not with what stays an overlay (the far view does not follow overlays)
    std::vector<std::shared_ptr<const PatchDoc>> baked;
    for (const auto& d : patches) {
      auto b = std::make_shared<PatchDoc>();
      PatchDoc rest;
      std::vector<size_t> bi, ri;
      std::vector<std::string> why;
      splitForBake(*d, *b, bi, rest, ri, why);
      baked.push_back(std::move(b));
    }
    std::shared_ptr<BakeWorld> w = co_await BakeWorld::open(files, baked);
    co_await w->loadAround(cx, cz, radius);
    a.far = (co_await shootWorld(*w, keys, result.tilesWritten, FarFrom::Tiles)).far;
  }
  {
    // the map with the part, what was left as the overlay
    std::vector<std::shared_ptr<const PatchDoc>> rest(result.rest.begin(), result.rest.end());
    std::shared_ptr<BakeWorld> w = co_await BakeWorld::open(filesWithPart(files, result), rest);
    co_await w->readTransit();
    if (anywhere) {
      co_await w->loadAround(cx, cz, radius);
      co_await w->drawTransit();
    }
    co_await w->readBuses();  // (2.6.x roads)
    b = co_await shootWorld(*w, keys, result.farChanged > 0 ? result.tilesWritten : std::vector<std::string>(), FarFrom::File);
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
