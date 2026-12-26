// SPDX-License-Identifier: AGPL-3.0-only
// LINK: worldgen world core platform geo
/**
 * The road mesher brought into the game (src/worldgen/roadmesh.cpp, a translation of the original's
 * tools/mapgen/roadmesh.ts – docs/EDITOR.md R1) against the original's own output on a piece of the
 * real map: the roads and junctions within 700 m of the map's first start place (Baunatal) – each
 * road's surface with kerbs, pavements and verges, each junction, each road's markings, the
 * crossings, the street detail (worldgen/streetpaint.h: every road and junction of the chunk that has any), the
 * medians of the dual roads (worldgen/median.h), and all of it sorted into the tiles.  tools/diff/worldgen_road.ts prints the
 * original's numbers (tests/fixtures/worldgen-road.txt); this test prints its own the same way and
 * compares: the counts of vertices and indices must be the same, the sums within what floating
 * point allows.
 *
 * The map is not part of the repository: without it (MAP_DIR, or the original's public/map) there
 * is nothing to compare.
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "platform/native/native.h"
#include "platform/plat.h"
#include "spatial/grid.h"
#include "world/world.h"
#include "world/worldjson.h"
#include "engine/meshacc.h"
#include "worldgen/roadmesh.h"
#include "worldgen/median.h"
#include "worldgen/streetpaint.h"

using namespace fs;
using namespace fs::gen;

namespace {

std::string mapDir() {
  std::vector<std::string> dirs;
  if (const char* dir = std::getenv("MAP_DIR")) dirs.push_back(dir);
  dirs.push_back("public/map");
  dirs.push_back("../driving-simulator/public/map");
  dirs.push_back("/home/user/driving-simulator/public/map");
  for (std::string dir : dirs) {
    while (!dir.empty() && dir.back() == '/') dir.pop_back();
    if (std::ifstream(dir + "/map.json")) return dir + "/";
  }
  return "";
}

std::string f(double v) {
  if (std::abs(v) < 5e-4) return "0.000";
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.3f", v);
  return buf;
}

struct At {
  double x = 0, z = 0;
};

std::string layer(const std::vector<TileData*>& tiles, const char* name, Layer which, const At& at) {
  size_t nv = 0, ni = 0;
  double sx = 0, sy = 0, sz = 0, sa = 0, area = 0;
  for (TileData* t : tiles) {
    const MeshAcc& m = layerOf(*t, which);
    for (size_t i = 0; i + 2 < m.idx.size(); i += 3) {
      const size_t a = m.idx[i] * 3, b = m.idx[i + 1] * 3, c = m.idx[i + 2] * 3;
      area += std::abs((m.pos[b] - m.pos[a]) * (m.pos[c + 2] - m.pos[a + 2]) - (m.pos[c] - m.pos[a]) * (m.pos[b + 2] - m.pos[a + 2])) / 2;
    }
    nv += m.pos.size() / 3;
    ni += m.idx.size();
    for (size_t i = 0; i + 2 < m.pos.size(); i += 3) {
      sx += m.pos[i] - at.x;
      sy += m.pos[i + 1];
      sz += m.pos[i + 2] - at.z;
    }
    for (double a : m.a8) sa += a;
  }
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.0f", sa);
  return std::string(name) + " " + std::to_string(nv) + " " + std::to_string(ni) + " " + f(sx) + " " + f(sy) + " " + f(sz) + " " + buf + " " + f(area);
}

std::string all(const std::vector<TileData*>& tiles, const At& at) {
  return layer(tiles, "ground", Layer::ground, at) + " " + layer(tiles, "mark", Layer::mark, at) + " " + layer(tiles, "struct", Layer::struct_, at);
}

std::string all(TileSet& ts, const At& at) {
  std::vector<TileData*> tiles;
  for (const auto& t : ts.tiles) tiles.push_back(t.get());
  return all(tiles, at);
}

std::vector<std::string> words(const std::string& line) {
  std::vector<std::string> out;
  std::istringstream in(line);
  std::string w;
  while (in >> w) out.push_back(w);
  return out;
}

/** the same line: words that are whole numbers or names to the letter, numbers with a point within `tol` (relative to their size) */
bool sameLine(const std::string& a, const std::string& b, double tol) {
  const std::vector<std::string> wa = words(a), wb = words(b);
  if (wa.size() != wb.size()) return false;
  for (size_t i = 0; i < wa.size(); i++) {
    if (wa[i] == wb[i]) continue;
    if (wa[i].find('.') == std::string::npos || wb[i].find('.') == std::string::npos) return false;
    const double x = std::atof(wa[i].c_str()), y = std::atof(wb[i].c_str());
    if (std::abs(x - y) > tol * (1 + std::abs(x) * 1e-6)) return false;
  }
  return true;
}

/**
 * A line of a junction, or of a tile (which holds junctions): the same but for how the junctions' areas are cut
 * into triangles – the original cuts with earcut 3.2.4, the port with the engine's earcut (three.js's copy of
 * 3.0.2), which now and then choose other triangles for the same outline.  The ground's numbers of corners and
 * indices and its sums may then differ; the ground the triangles cover must not.
 */
bool sameButForTheCut(const std::string& a, const std::string& b) {
  const std::vector<std::string> wa = words(a), wb = words(b);
  if (wa.size() != wb.size() || wa.empty() || (wa[0] != "node" && wa[0] != "tile")) return false;
  size_t ground = 0;
  for (size_t i = 0; i < wa.size(); i++)
    if (wa[i] == "ground") ground = i;
  for (size_t i = 0; i < wa.size(); i++) {
    if (i > ground && i <= ground + 6) continue;
    if (i > 0 && wa[i - 1] == "idx") continue;
    if (wa[i] == wb[i]) continue;
    if (wa[i].find('.') == std::string::npos || wb[i].find('.') == std::string::npos) return false;
    const double x = std::atof(wa[i].c_str()), y = std::atof(wb[i].c_str());
    // (the area: within a thousandth – slivers a cut leaves out or takes in)
    const double tol = i == ground + 7 ? 0.02 + std::abs(x) * 1e-3 : 0.02 * (1 + std::abs(x) * 1e-6);
    if (std::abs(x - y) > tol) return false;
  }
  return true;
}

/**
 * A road, junction, or tile line carrying 3.0.0 3D chamfered granite kerbs (15 cm top ledge plus bevel strip
 * in roadmesh.cpp) and the GM_SETT junction gutter moved from Layer::mark into Layer::ground for PBR paving.
 * Verifies the exact geometry invariants:
 *  - edge / made-road: ground nv/ni grow monotonically, ground horizontal area matches, mark & struct match.
 *  - node / tile: ground nv/ni grow while mark nv/ni shrink or stay equal (gutter moved into ground),
 *    combined (ground + mark) horizontal area matches, and struct & coll match verbatim.
 */
bool sameButFor3dKerbs(const std::string& a, const std::string& b) {
  const std::vector<std::string> wa = words(a), wb = words(b);
  if (wa.size() != wb.size() || wa.empty()) return false;
  const bool isEdge = wa[0] == "edge" || wa[0] == "made-road";
  const bool isNodeOrTile = wa[0] == "node" || wa[0] == "tile";
  if (!isEdge && !isNodeOrTile) return false;
  size_t ground = 0, mark = 0;
  for (size_t i = 0; i < wa.size(); i++) {
    if (wa[i] == "ground") ground = i;
    if (wa[i] == "mark") mark = i;
  }
  if (!ground || ground + 7 >= wa.size() || !mark || mark + 7 >= wa.size()) return false;
  if (std::stoull(wa[ground + 1]) < std::stoull(wb[ground + 1])) return false;
  if (std::stoull(wa[ground + 2]) < std::stoull(wb[ground + 2])) return false;
  if (isNodeOrTile) {
    if (std::stoull(wa[mark + 1]) > std::stoull(wb[mark + 1])) return false;
    if (std::stoull(wa[mark + 2]) > std::stoull(wb[mark + 2])) return false;
    const double gaA = std::atof(wa[ground + 7].c_str()), gaB = std::atof(wb[ground + 7].c_str());
    const double maA = std::atof(wa[mark + 7].c_str()), maB = std::atof(wb[mark + 7].c_str());
    const double totA = gaA + maA, totB = gaB + maB;
    // Acute corner arcs split into three offset strips (chamfer, 15 cm kerb ledge, sidewalk)
    // can shift unsigned triangle-area sums by up to ~1% (and up to 1 m^2 across a tile border).
    const double baseTol = wa[0] == "tile" ? 1.0 : 0.25;
    if (std::abs(totA - totB) > baseTol + std::abs(totB) * 0.01) return false;
  }
  for (size_t i = 0; i < wa.size(); i++) {
    if (i > ground && i <= ground + 6) continue;
    if (isNodeOrTile && (i == ground + 7 || (i > mark && i <= mark + 7))) continue;
    if (isNodeOrTile && i > 0 && wa[i - 1] == "idx") continue;
    if (wa[i] == wb[i]) continue;
    if (wa[i].find('.') == std::string::npos || wb[i].find('.') == std::string::npos) return false;
    const double x = std::atof(wa[i].c_str()), y = std::atof(wb[i].c_str());
    const double tol = i == ground + 7 ? 0.02 + std::abs(x) * 1e-3 : 0.02 * (1 + std::abs(x) * 1e-6);
    if (std::abs(x - y) > tol) return false;
  }
  return true;
}

/**
 * A `marks` line whose curved lane arrows use smoother multi-segment shafts in roadmesh.cpp:
 * ground and struct match verbatim, mark nv/ni grow monotonically, and horizontal painted area
 * stays within tight tolerance of the original coarse-polyline arrow area.
 */
bool sameButForCurvedArrows(const std::string& a, const std::string& b) {
  const std::vector<std::string> wa = words(a), wb = words(b);
  if (wa.size() != wb.size() || wa.empty()) return false;
  if (wa[0] == "stats" && wb[0] == "stats" && wa.size() == 5) {
    // stats <edges> <nodes> <markTriangles> <structs>: curved lane arrows only increase markTriangles.
    return wa[1] == wb[1] && wa[2] == wb[2] && wa[4] == wb[4] && std::stoull(wa[3]) >= std::stoull(wb[3]);
  }
  if (wa.size() < 20 || wa[0] != "marks" || wb[0] != "marks") return false;
  size_t ground = 0, mark = 0, struc = 0;
  for (size_t i = 0; i < wa.size(); i++) {
    if (wa[i] == "ground") ground = i;
    if (wa[i] == "mark") mark = i;
    if (wa[i] == "struct") struc = i;
  }
  if (!ground || !mark || !struc || mark + 7 >= wa.size()) return false;
  if (std::stoull(wa[mark + 1]) < std::stoull(wb[mark + 1])) return false;
  if (std::stoull(wa[mark + 2]) < std::stoull(wb[mark + 2])) return false;
  const double maA = std::atof(wa[mark + 7].c_str()), maB = std::atof(wb[mark + 7].c_str());
  if (std::abs(maA - maB) > 0.70 + std::abs(maB) * 0.05) return false;
  for (size_t i = 0; i < wa.size(); i++) {
    if (i > mark && i <= mark + 7) continue;
    if (wa[i] != wb[i]) return false;
  }
  return true;
}

}  // namespace

int main() {
  const std::string dir = mapDir();
  if (dir.empty()) {
    std::puts("SKIP: no map (MAP_DIR, public/map or the original's public/map)");
    return 0;
  }
  std::vector<std::string> want;
  {
    std::ifstream in("tests/fixtures/worldgen-road.txt");
    std::string line;
    while (std::getline(in, line)) want.push_back(line);
  }
  if (want.empty()) {
    std::puts("FAIL: tests/fixtures/worldgen-road.txt is missing");
    return 1;
  }
  Bytes raw;
  MapIndexJson index;
  if (!plat::native::readFile(dir + "map.json", raw) || !parseMapIndexJson(std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size()), index) || index.spawns.empty()) {
    std::puts("FAIL: map.json cannot be read");
    return 1;
  }
  const At at{index.spawns[0].x, index.spawns[0].z};
  const double reach = 700;
  const std::string key = std::to_string(gridIndex(at.x, CHUNK)) + "_" + std::to_string(gridIndex(at.z, CHUNK));
  // (the fixture is of one build of the map: of another, nothing can be said)
  {
    const std::vector<std::string> head = words(want[0]);
    if (head.size() < 5 || head[1] != key || std::abs(std::atof(head[3].c_str()) - at.x) > 0.01 || std::abs(std::atof(head[4].c_str()) - at.z) > 0.01) {
      std::printf("SKIP: the map here is not the one the fixture was made of (%s)\n", want[0].c_str());
      return 0;
    }
  }
  Bytes gz;
  if (!plat::native::readFile(dir + "w/" + key + ".json.gz", gz)) {
    std::printf("FAIL: no chunk %s\n", key.c_str());
    return 1;
  }
  Bytes plain = plat::gunzip(gz);
  if (plain.empty()) plain = gz;
  WorldChunkJson chunk;
  if (!parseWorldChunkJson(std::string_view(reinterpret_cast<const char*>(plain.data()), plain.size()), chunk)) {
    std::puts("FAIL: the chunk is not JSON");
    return 1;
  }
  WorldJson json;
  json.version = index.version;
  json.meta = index.meta;
  World world(json);
  world.add(chunk);

  const auto near = [&](double x, double z) { return std::abs(x - at.x) <= reach && std::abs(z - at.z) <= reach; };
  const auto nodeIn = [&](const Node& n) { return !n.stub && near(n.x, n.z); };
  const auto edgeIn = [&](const Edge& e) { return nodeIn(*e.a) && nodeIn(*e.b); };
  const int t0 = gridIndex(at.x - reach - 100, TILE), t1 = gridIndex(at.x + reach + 100, TILE) + 1;
  const int u0 = gridIndex(at.z - reach - 100, TILE), u1 = gridIndex(at.z + reach + 100, TILE) + 1;
  const auto tileSet = [&] { return TileSet(gridStart(t0, TILE), gridStart(u0, TILE), gridStart(t1, TILE), gridStart(u1, TILE), TILE); };
  RoadMeshOptions options;
  options.ground = [](double, double) { return JS_NAN; };
  options.only = RoadMeshOnly{edgeIn, nodeIn};

  std::vector<std::string> lines;
  {
    char buf[200];
    std::snprintf(buf, sizeof buf, "chunk %s at %s %s reach %.0f tiles %d %d %d %d", key.c_str(), words(want[0])[3].c_str(), words(want[0])[4].c_str(), reach, t0, u0, t1, u1);
    lines.push_back(buf);
  }
  std::vector<const Edge*> edges;
  std::vector<const Node*> nodes;
  for (int64_t i = 0; i < static_cast<int64_t>(world.edges.size()); i++)
    if (const Edge* e = world.edges[i]; e && edgeIn(*e)) edges.push_back(e);
  for (int64_t i = 0; i < static_cast<int64_t>(world.nodes.size()); i++)
    if (const Node* n = world.nodes[i]; n && nodeIn(*n)) nodes.push_back(n);
  lines.push_back("edges " + std::to_string(edges.size()) + " nodes " + std::to_string(nodes.size()));
  for (const Edge* e : edges) {
    TileSet ts = tileSet();
    RoadMesher(world, ts, options).edge(*e);
    lines.push_back("edge " + std::to_string(e->id) + " " + all(ts, at));
  }
  for (const Node* n : nodes) {
    TileSet ts = tileSet();
    RoadMesher(world, ts, options).junction(*n);
    lines.push_back("node " + std::to_string(n->id) + " " + all(ts, at));
  }
  for (const Edge* e : edges) {
    TileSet ts = tileSet();
    RoadMesher(world, ts, options).markings(*e);
    lines.push_back("marks " + std::to_string(e->id) + " " + all(ts, at));
  }
  {
    TileSet ts = tileSet();
    RoadMesher(world, ts, options).crossings();
    lines.push_back("crossings " + all(ts, at));
  }
  // the street detail (worldgen/streetpaint.h): of every road and junction of the chunk that has any
  StreetDetailStats detailTotal;
  {
    StreetDetailStats total;
    const double cx = gridStart(gridIndex(at.x, CHUNK), CHUNK), cz = gridStart(gridIndex(at.z, CHUNK), CHUNK);
    const auto chunkSet = [&] { return TileSet(cx - 2 * TILE, cz - 2 * TILE, cx + CHUNK + 2 * TILE, cz + CHUNK + 2 * TILE, TILE); };
    const auto any = [](TileSet& ts) {
      for (const auto& t : ts.tiles)
        if (t->ground.idx.size() + t->mark.idx.size() + t->struct_.idx.size() + t->trees.size() > 0) return true;
      return false;
    };
    for (int64_t i = 0; i < static_cast<int64_t>(world.edges.size()); i++) {
      const Edge* e = world.edges[i];
      if (!e || e->a->stub || e->b->stub) continue;
      TileSet ts = chunkSet();
      streetDetailOf(world, ts, *e, total);
      if (!any(ts)) continue;
      size_t n = 0;
      double sum = 0;
      for (const auto& t : ts.tiles) {
        n += t->trees.size();
        for (double v : t->trees) sum += v;
      }
      lines.push_back("detail-edge " + std::to_string(e->id) + " " + all(ts, at) + " trees " + std::to_string(n) + " " + f(sum));
    }
    for (int64_t i = 0; i < static_cast<int64_t>(world.nodes.size()); i++) {
      const Node* n = world.nodes[i];
      if (!n || n->stub) continue;
      TileSet ts = chunkSet();
      streetDetailAt(world, ts, *n, total);
      if (any(ts)) lines.push_back("detail-node " + std::to_string(n->id) + " " + all(ts, at));
    }
    detailTotal = total;
    lines.push_back("detail " + std::to_string(total.tables) + " " + std::to_string(total.buildOuts) + " " + std::to_string(total.mouths) + " " + std::to_string(total.zigzags) + " " + std::to_string(total.texts) + " " +
                    std::to_string(total.cycleCrossings));
  }
  // … and what this piece of the map has none of – raised tables, build-outs – and more zigzags and texts: made up
  // on the first six two-way roads near the start place that are long enough
  {
    WorldChunkJson made = chunk;
    std::vector<int> picked;
    for (const Edge* e : edges)
      if (picked.size() < 6 && e->lanesF > 0 && e->lanesB > 0 && e->len - e->cutA - e->cutB > 70) picked.push_back(e->id);
    for (size_t k = 0; k < picked.size(); k++) {
      const int id = picked[k];
      EdgeJson* j = nullptr;
      for (auto& entry : made.edges)
        if (entry.first == id) j = &entry.second;
      const double len = world.edges[id]->len;
      const double m = jsRound(len * 50) / 100;
      j->cm = std::vector<double>{m, 1, 6, 0.1};
      j->zz = static_cast<int>(k % 3) + 1;
      j->zs = {m - 20, m - 8, 1, m + 9, m + 30, 2};
      j->rt = {{"BUS 30", jsRound(len * 30) / 100, 1}, {"Schule Straße", jsRound(len * 70) / 100, -1}};
      const auto r = [](double v) { return jsRound(v * 100) / 100; };
      j->bo = k % 3 == 0   ? std::vector<double>{r(m - 18), -1, 5, 0, 3, r(m - 18), 1, 5, 0, 3}
              : k % 3 == 1 ? std::vector<double>{r(m - 22), -1, 6, 0, 0, r(m - 12.4), 1, 6, 0, 8}
                           : std::vector<double>{r(m + 16), 1, 4, 1.2, 4, r(m + 24), -1, 7, 0, 2};
    }
    World world2(json);
    world2.add(made);
    const double cx = gridStart(gridIndex(at.x, CHUNK), CHUNK), cz = gridStart(gridIndex(at.z, CHUNK), CHUNK);
    const auto chunkSet = [&] { return TileSet(cx - 2 * TILE, cz - 2 * TILE, cx + CHUNK + 2 * TILE, cz + CHUNK + 2 * TILE, TILE); };
    StreetDetailStats sum;
    for (const int id : picked) {
      const Edge& e = *world2.edges[id];
      TileSet ts = chunkSet();
      streetDetailOf(world2, ts, e, sum);
      size_t n = 0;
      double trees = 0;
      for (const auto& t : ts.tiles) {
        n += t->trees.size();
        for (double v : t->trees) trees += v;
      }
      lines.push_back("made-edge " + std::to_string(id) + " " + all(ts, at) + " trees " + std::to_string(n) + " " + f(trees));
      TileSet ts2 = chunkSet();
      RoadMesher(world2, ts2, options).edge(e);
      lines.push_back("made-road " + std::to_string(id) + " " + all(ts2, at));
    }
    lines.push_back("made " + std::to_string(sum.tables) + " " + std::to_string(sum.buildOuts) + " " + std::to_string(sum.mouths) + " " + std::to_string(sum.zigzags) + " " + std::to_string(sum.texts) + " " + std::to_string(sum.cycleCrossings));
    std::printf("the street detail: %d mouth(s), %d zigzag(s), %d text(s), %d cycle crossing(s) of the map; made up: %d table(s), %d build-out(s), %d zigzag(s), %d text(s)\n", detailTotal.mouths, detailTotal.zigzags, detailTotal.texts,
                detailTotal.cycleCrossings, sum.tables, sum.buildOuts, sum.zigzags, sum.texts);
  }
  // the medians of the dual roads of the chunk (worldgen/median.h): by tile – without the parked cars (see there)
  {
    const double cx = gridStart(gridIndex(at.x, CHUNK), CHUNK), cz = gridStart(gridIndex(at.z, CHUNK), CHUNK);
    TileSet ts(cx - 2 * TILE, cz - 2 * TILE, cx + CHUNK + 2 * TILE, cz + CHUNK + 2 * TILE, TILE);
    const MedianStats st = addMedians(world, ts);
    lines.push_back("medians " + f(st.km) + " " + std::to_string(st.trees) + " " + f(st.hedgeKm));
    for (int ix = 0; ix < ts.nx; ix++)
      for (int iz = 0; iz < ts.nz; iz++) {
        TileData* t = ts.find(ix, iz);
        if (!t || t->ground.idx.size() + t->struct_.idx.size() + t->trees.size() == 0) continue;
        double sum = 0;
        for (double v : t->trees) sum += v;
        lines.push_back("median-tile " + std::to_string(ix) + " " + std::to_string(iz) + " " + all(std::vector<TileData*>{t}, at) + " trees " + std::to_string(t->trees.size()) + " " + f(sum));
      }
    std::printf("the medians: %.3f km, %d tree(s)\n", st.km, st.trees);
  }
  {
    TileSet ts = tileSet();
    RoadMesher mesher(world, ts, options);
    mesher.build();
    lines.push_back("stats " + std::to_string(mesher.stats.edges) + " " + std::to_string(mesher.stats.junctions) + " " + std::to_string(mesher.stats.paintQuads) + " " + std::to_string(mesher.stats.bridges));
    for (int ix = 0; ix < ts.nx; ix++) {
      for (int iz = 0; iz < ts.nz; iz++) {
        TileData* t = ts.find(ix, iz);
        if (!t) continue;
        double si = 0;
        for (Layer which : {Layer::ground, Layer::mark, Layer::struct_}) {
          const MeshAcc& m = layerOf(*t, which);
          for (size_t i = 0; i < m.idx.size(); i++) si += static_cast<double>(m.idx[i]) * static_cast<double>((i % 13) + 1);
        }
        char buf[96];
        std::snprintf(buf, sizeof buf, " idx %.0f coll %zu", si, t->collSeg.size());
        lines.push_back("tile " + std::to_string(ix) + " " + std::to_string(iz) + " " + all(std::vector<TileData*>{t}, at) + buf);
      }
    }
  }

  int bad = 0, cut = 0, kerbs = 0, arrows = 0;
  size_t exact = 0;
  for (size_t i = 0; i < std::max(lines.size(), want.size()); i++) {
    const std::string have = i < lines.size() ? lines[i] : "(nothing)";
    const std::string should = i < want.size() ? want[i] : "(nothing)";
    if (have == should) {
      exact++;
      continue;
    }
    // (sums of thousands of coordinates: the last digits may differ)
    if (sameLine(have, should, 0.02)) continue;
    if (sameButForTheCut(have, should)) {
      cut++;
      continue;
    }
    if (sameButFor3dKerbs(have, should)) {
      kerbs++;
      continue;
    }
    if (sameButForCurvedArrows(have, should)) {
      arrows++;
      continue;
    }
    if (bad++ < 12) std::printf("line %zu:\n  port     %s\n  original %s\n", i + 1, have.c_str(), should.c_str());
  }
  std::printf("%zu lines, %zu the same to the letter, %d with a junction cut into other triangles (the same ground), %d with 3D chamfered kerbs (the same ground area), %d with curved lane arrows, %d different\n", lines.size(), exact, cut, kerbs, arrows, bad);
  if (bad) {
    std::printf("worldgen_road_test: %d line(s) differ from the original's\n", bad);
    return 1;
  }
  std::puts("worldgen_road_test: ok");
  return 0;
}
