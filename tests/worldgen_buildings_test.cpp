// SPDX-License-Identifier: AGPL-3.0-only
// LINK: worldgen world core platform
/**
 * The building mesher brought into the game (src/worldgen/buildings.cpp and facadedetail.cpp, a
 * translation of the original's tools/mapgen/buildings.ts and facadedetail.ts – docs/EDITOR.md B1)
 * against the original's own output for a piece of the real map: the 227 buildings within 140 m of
 * a place in Baunatal, as models (every wall and roof polygon, with what was seen on site, roofs
 * made flat, models left out, walls with measured windows, doors, balconies, shop fronts and
 * plinths) and as footprints raised to buildings (OpenStreetMap kinds and heights, the buildings
 * added from the aerial pictures, gable, hip and flat roofs).
 *
 * tools/diff/worldgen_buildings.ts takes the piece out of the map's tiles, runs the original's
 * mesher on it and writes both what the mesher was given (tests/fixtures/worldgen-buildings-in.txt.gz)
 * and what it made, as numbers (tests/fixtures/worldgen-buildings.txt).  This test gives the port
 * the same and prints its numbers the same way: the counts of corners, indices, triangles, rings
 * must be the same, the sums within what floating point allows.  It needs no map.
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "core/js.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "spatial/grid.h"
#include "worldgen/buildings.h"

using namespace fs;
using namespace fs::gen;

namespace {

std::string f3(double v) {
  if (std::abs(v) < 5e-4) return "0.000";
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.3f", v);
  return buf;
}

std::string whole(double v) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.0f", v);
  return buf;
}

std::vector<std::string> words(const std::string& line) {
  std::vector<std::string> out;
  std::istringstream in(line);
  std::string w;
  while (in >> w) out.push_back(w);
  return out;
}

double num(const std::string& w) { return w == "nan" ? JS_NAN : jsNumber(w); }

std::optional<double> opt(const std::string& w) {
  if (w == "-") return std::nullopt;
  return num(w);
}

std::optional<RGB> rgb(const std::string& w) {
  if (w == "-") return std::nullopt;
  const std::vector<std::string> p = split(w, ",");
  if (p.size() != 3) return std::nullopt;
  return RGB{static_cast<int>(num(p[0])), static_cast<int>(num(p[1])), static_cast<int>(num(p[2]))};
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

struct At {
  double x = 0, z = 0;
};

std::string mesh(const std::vector<BldgTile*>& list, bool fdet, const At& at) {
  size_t nv = 0, ni = 0;
  double sx = 0, sy = 0, sz = 0, s8 = 0, s16 = 0, level = 0, upright = 0;
  for (BldgTile* t : list) {
    const MeshAcc& m = fdet ? t->fdet : t->bldg;
    for (size_t i = 0; i + 2 < m.idx.size(); i += 3) {
      const size_t a = m.idx[i] * 3, b = m.idx[i + 1] * 3, c = m.idx[i + 2] * 3;
      const double ux = m.pos[b] - m.pos[a], uy = m.pos[b + 1] - m.pos[a + 1], uz = m.pos[b + 2] - m.pos[a + 2];
      const double vx = m.pos[c] - m.pos[a], vy = m.pos[c + 1] - m.pos[a + 1], vz = m.pos[c + 2] - m.pos[a + 2];
      level += (uz * vx - ux * vz) / 2;
      upright += std::hypot(uy * vz - uz * vy, ux * vy - uy * vx) / 2;
    }
    nv += m.pos.size() / 3;
    ni += m.idx.size();
    for (size_t i = 0; i + 2 < m.pos.size(); i += 3) {
      sx += m.pos[i] - at.x;
      sy += m.pos[i + 1];
      sz += m.pos[i + 2] - at.z;
    }
    for (double a : m.a8) s8 += a;
    for (double a : m.a16) s16 += a;
  }
  return std::string(fdet ? "fdet" : "bldg") + " " + std::to_string(nv) + " " + std::to_string(ni) + " " + f3(sx) + " " + f3(sy) + " " + f3(sz) + " " + whole(s8) + " " + f3(s16) + " " + f3(level) + " " + f3(upright);
}

std::string rest(const std::vector<BldgTile*>& list, const At& at) {
  size_t obs = 0, rings = 0, corners = 0;
  double so = 0, sp = 0;
  for (BldgTile* t : list) {
    obs += t->bldgObs.size() / 2;
    for (size_t i = 0; i < t->bldgObs.size(); i++) so += static_cast<double>(t->bldgObs[i]) * static_cast<double>((i % 7) + 1);
    rings += t->collCnt.size();
    for (uint32_t n : t->collCnt) corners += n;
    for (size_t i = 0; i + 1 < t->collPts.size(); i += 2) sp += t->collPts[i] - at.x + (t->collPts[i + 1] - at.z) * 2;
  }
  return "obs " + std::to_string(obs) + " " + whole(so) + " rings " + std::to_string(rings) + " " + std::to_string(corners) + " " + f3(sp);
}

std::vector<BldgTile*> listOf(BldgTileSet& ts) {
  std::vector<BldgTile*> out;
  for (const auto& t : ts.tiles) out.push_back(t.get());
  return out;
}

std::string all(BldgTileSet& ts, const At& at) {
  const std::vector<BldgTile*> list = listOf(ts);
  return mesh(list, false, at) + " " + mesh(list, true, at) + " " + rest(list, at);
}

std::string stat(const BuildingStats& s) { return "stats " + std::to_string(s.lod2Units) + " " + std::to_string(s.osmFallback) + " " + std::to_string(s.triangles) + " " + std::to_string(s.footprints); }

void perTile(BldgTileSet& ts, const At& at, std::vector<std::string>& out) {
  for (int ix = 0; ix < ts.nx; ix++) {
    for (int iz = 0; iz < ts.nz; iz++) {
      BldgTile* t = ts.find(ix, iz);
      if (!t) continue;
      double si = 0;
      for (const MeshAcc* m : {&t->bldg, &t->fdet})
        for (size_t i = 0; i < m->idx.size(); i++) si += static_cast<double>(m->idx[i]) * static_cast<double>((i % 13) + 1);
      const std::vector<BldgTile*> one{t};
      out.push_back("tile " + std::to_string(ix) + " " + std::to_string(iz) + " " + mesh(one, false, at) + " " + mesh(one, true, at) + " " + rest(one, at) + " idx " + whole(si));
    }
  }
}

}  // namespace

int main() {
  std::vector<std::string> want;
  {
    std::ifstream in("tests/fixtures/worldgen-buildings.txt");
    std::string line;
    while (std::getline(in, line)) want.push_back(line);
  }
  Bytes gz;
  if (want.empty() || !plat::native::readFile("tests/fixtures/worldgen-buildings-in.txt.gz", gz)) {
    std::puts("FAIL: tests/fixtures/worldgen-buildings.txt or worldgen-buildings-in.txt.gz is missing");
    return 1;
  }
  const Bytes plain = plat::gunzip(gz);
  const std::string text(reinterpret_cast<const char*>(plain.data()), plain.size());

  // ---- what the original's mesher was given ----
  At at;
  double reach = 0, stale = 0;
  std::string generated;
  std::vector<Lod2Unit> units;
  std::map<std::string, Observed> seen, published;
  std::set<std::string> remove;
  std::map<std::string, std::vector<ObservedWall>> facades;
  ObservedWall* wall = nullptr;
  std::vector<OsmBuildingWay> ways;
  ObservedEdits edits;
  std::map<std::pair<double, double>, double> ground;
  std::vector<std::vector<double>> municipality;
  {
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
      const std::vector<std::string> w = words(line);
      if (w.empty()) continue;
      const std::string& k = w[0];
      const auto rest4 = [&](size_t from) { return std::array<double, 4>{num(w[from]), num(w[from + 1]), num(w[from + 2]), num(w[from + 3])}; };
      if (k == "piece") {
        at = {num(w[2]), num(w[3])};
        reach = num(w[5]);
        generated = w[7];
        stale = num(w[9]);
      } else if (k == "unit") {
        units.push_back(Lod2Unit{w[1], w[2], w[3], {}});
      } else if (k == "poly") {
        std::vector<double> p;
        for (size_t i = 1; i < w.size(); i++) p.push_back(num(w[i]));
        units.back().polys.push_back(std::move(p));
      } else if (k == "seen" || k == "published") {
        Observed o;
        o.wall = rgb(w[2]);
        o.roof = rgb(w[3]);
        if (const auto s = opt(w[4])) o.style = static_cast<int>(*s);
        o.flat = w[5] == "1";
        o.flatAt = opt(w[6]);
        if (const auto s = opt(w[7])) o.roofStyle = static_cast<int>(*s);
        (k == "seen" ? seen : published)[w[1]] = o;
      } else if (k == "remove") {
        remove.insert(w[1]);
      } else if (k == "wall") {
        std::vector<ObservedWall>& list = facades[w[1]];
        list.push_back(ObservedWall{});
        wall = &list.back();
        wall->a = {num(w[2]), num(w[3])};
        wall->b = {num(w[4]), num(w[5])};
        wall->base = opt(w[6]);
        if (w[7] != "-") wall->plinth = ObservedPlinth{num(w[7]), w[8] == "-" ? "" : w[8]};
      } else if (k == "window") {
        wall->windows.push_back(rest4(1));
      } else if (k == "door") {
        wall->doors.push_back(rest4(1));
      } else if (k == "balcony") {
        wall->balconies.push_back(rest4(1));
      } else if (k == "shopfront") {
        wall->shopfront.push_back(rest4(1));
      } else if (k == "way") {
        OsmBuildingWay way;
        way.id = static_cast<int64_t>(num(w[1]));
        way.closed = w[2] == "1";
        for (size_t i = 3; i < w.size(); i++) {
          const size_t eq = w[i].find('=');
          way.tags[w[i].substr(0, eq)] = w[i].substr(eq + 1);
        }
        ways.push_back(std::move(way));
      } else if (k == "coords") {
        for (size_t i = 1; i < w.size(); i++) ways.back().coords.push_back(num(w[i]));
      } else if (k == "add") {
        ObservedAdd a;
        a.id = w[1];
        a.height = num(w[2]);
        a.roof = w[3] == "gable" ? RoofShape::gable : w[3] == "hip" ? RoofShape::hip : RoofShape::flat;
        a.ridge = opt(w[4]);
        a.wall = rgb(w[5]);
        a.roofColour = rgb(w[6]);
        if (const auto s = opt(w[7])) a.roofStyle = static_cast<int>(*s);
        for (size_t i = 8; i + 1 < w.size(); i += 2) a.pts.push_back({num(w[i]), num(w[i + 1])});
        edits.add.push_back(std::move(a));
      } else if (k == "gone") {
        edits.remove.insert(w[1]);
      } else if (k == "ground") {
        ground[{num(w[1]), num(w[2])}] = num(w[3]);
      } else if (k == "municipality") {
        std::vector<double> ring;
        for (size_t i = 1; i < w.size(); i++) ring.push_back(num(w[i]));
        municipality.push_back(std::move(ring));
      }
    }
  }
  // the original's walls are kept in a list that does not move: so are these now (the pointers above are only for reading in)
  const auto terrain = [&](double x, double z) {
    const auto it = ground.find({x, z});
    return it == ground.end() ? JS_NAN : it->second;
  };
  const auto inBox = [&](double x, double z) { return std::abs(x - at.x) <= reach && std::abs(z - at.z) <= reach; };
  const auto inWorld = [&](double x, double z) { return inBox(x, z) && !(std::abs(x - at.x) < 12 && std::abs(z - at.z) < 12); };
  const auto freshAt = [&](double x, double) { return x < stale; };
  const auto keep = [&](double, double z) { return z > at.z - reach * 0.7; };

  const int t0 = gridIndex(at.x - reach - 100, TILE), t1 = gridIndex(at.x + reach + 100, TILE) + 1;
  const int u0 = gridIndex(at.z - reach - 100, TILE), u1 = gridIndex(at.z + reach + 100, TILE) + 1;
  const auto tileSet = [&] { return BldgTileSet(gridStart(t0, TILE), gridStart(u0, TILE), gridStart(t1, TILE), gridStart(u1, TILE), TILE); };
  Lod2Options lo;
  lo.facades = &facades;
  lo.remove = &remove;
  lo.freshAt = freshAt;
  lo.observed = &seen;
  lo.published = &published;

  // ---- what the port's mesher makes of it ----
  std::vector<std::string> lines;
  {
    const std::vector<std::string> head = words(want[0]);
    lines.push_back("piece at " + head[2] + " " + head[3] + " reach " + head[5] + " generated " + generated + " tiles " + std::to_string(t0) + " " + std::to_string(u0) + " " + std::to_string(t1) + " " + std::to_string(u1));
    size_t walls = 0;
    for (const auto& f : facades) walls += f.second.size();
    lines.push_back("units " + std::to_string(units.size()) + " ways " + std::to_string(ways.size()) + " adds " + std::to_string(edits.add.size()) + " walls " + std::to_string(walls) + " faces-left-out " + words(want[1]).back());
  }
  for (const Lod2Unit& u : units) {
    BldgTileSet ts = tileSet();
    BuildingStats stats;
    std::vector<Lod2Unit> one{u};
    const std::vector<Lod2Foot> feet = addLod2Buildings(one, ts, stats, lo);
    lines.push_back("unit " + u.id + " " + stat(stats) + " feet " + std::to_string(feet.size()) + " " + all(ts, at));
  }
  std::vector<Lod2Foot> lod2;
  {
    BldgTileSet ts = tileSet();
    BuildingStats stats;
    std::vector<Lod2Unit> copy = units;
    lod2 = addLod2Buildings(copy, ts, stats, lo);
    size_t rings = 0;
    double box = 0;
    for (const Lod2Foot& f : lod2) {
      rings += f.rings.size();
      box += f.minX + f.maxX - 2 * at.x + f.minZ + f.maxZ - 2 * at.z;
    }
    lines.push_back("models " + stat(stats) + " feet " + std::to_string(lod2.size()) + " " + std::to_string(rings) + " " + f3(box));
    perTile(ts, at, lines);
  }
  std::vector<Lod2Foot> sparse;
  for (size_t i = 0; i < lod2.size(); i++)
    if (i % 5 != 2) sparse.push_back(lod2[i]);
  for (const OsmBuildingWay& w : ways) {
    const std::vector<OsmBuildingWay> one{w};
    BldgTileSet ts = tileSet();
    BuildingStats stats;
    OsmOptions o;
    o.lod2 = &sparse;
    o.edits.remove = edits.remove;
    addOsmBuildings(one, ts, terrain, inWorld, municipality, stats, o);
    BldgTileSet ts2 = tileSet();
    BuildingStats stats2;
    addOsmBuildings(one, ts2, terrain, inWorld, {}, stats2, OsmOptions{});
    lines.push_back("way " + std::to_string(w.id) + " " + stat(stats) + " " + all(ts, at) + " alone " + stat(stats2) + " " + all(ts2, at));
  }
  for (const ObservedAdd& a : edits.add) {
    BldgTileSet ts = tileSet();
    BuildingStats stats;
    OsmOptions o;
    o.lod2 = &sparse;
    o.edits.add = {a};
    addOsmBuildings({}, ts, terrain, inWorld, municipality, stats, o);
    lines.push_back("add " + a.id + " " + stat(stats) + " " + all(ts, at));
  }
  for (int pass = 0; pass < 3; pass++) {
    BldgTileSet ts = tileSet();
    BuildingStats stats;
    OsmOptions o;
    o.lod2 = pass == 1 ? nullptr : &sparse;
    o.edits = edits;
    if (pass == 2) o.keep = keep;
    addOsmBuildings(ways, ts, terrain, inWorld, municipality, stats, o);
    lines.push_back(std::string(pass == 0 ? "footprints" : pass == 1 ? "footprints-no-models" : "footprints-kept") + " " + stat(stats));
    perTile(ts, at, lines);
  }

  int bad = 0;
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
    if (bad++ < 12) std::printf("line %zu:\n  port     %s\n  original %s\n", i + 1, have.c_str(), should.c_str());
  }
  std::printf("%zu lines, %zu the same to the letter, %d different\n", lines.size(), exact, bad);
  if (bad) {
    std::printf("worldgen_buildings_test: %d line(s) differ from the original's\n", bad);
    return 1;
  }
  std::puts("worldgen_buildings_test: ok");
  return 0;
}
