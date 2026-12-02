// SPDX-License-Identifier: AGPL-3.0-only
// LINK: worldgen engine world core platform geo
/**
 * The road mesher brought into the game (src/worldgen/roadmesh.cpp, a translation of the original's
 * tools/mapgen/roadmesh.ts – docs/EDITOR.md R1) against the original's own output on a piece of the
 * real map: the roads and junctions within 700 m of the map's first start place (Baunatal) – each
 * road's surface with kerbs, pavements and verges, each junction, each road's markings, the
 * crossings, and all of it sorted into the tiles.  tools/diff/worldgen_road.ts prints the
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
#include "world/grid.h"
#include "world/world.h"
#include "world/worldjson.h"
#include "worldgen/meshacc.h"
#include "worldgen/roadmesh.h"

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

  int bad = 0, cut = 0;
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
    if (bad++ < 12) std::printf("line %zu:\n  port     %s\n  original %s\n", i + 1, have.c_str(), should.c_str());
  }
  std::printf("%zu lines, %zu the same to the letter, %d with a junction cut into other triangles (the same ground), %d different\n", lines.size(), exact, cut, bad);
  if (bad) {
    std::printf("worldgen_road_test: %d line(s) differ from the original's\n", bad);
    return 1;
  }
  std::puts("worldgen_road_test: ok");
  return 0;
}
