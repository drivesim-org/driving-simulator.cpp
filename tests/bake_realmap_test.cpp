// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.3 (T1) on the real map: a patch baked into a part (editor/bake.h – what tools/dev/fs_bake does) is the same world
 * as the patch applied as an overlay (docs/BAKE.md "the proof").
 *
 * Round the first place the game starts at: a street's limit and pavement (its picture made anew: ground and paint
 * masked and meshed again), another street's limit, a sign put up and one of the tile's taken away, a tree planted,
 * the ground of a square made bare, a house deleted; (N6) a house made anew with a door and a balcony, another's collision
 * switched off, the far view round the tiles worked out anew.  Baked in memory (the map's folder is only read); then the map
 * with the patch as the overlay and the map with the part are compared – the network round the place, and the lists,
 * triangles of every layer, collisions and rasters of every tile the part holds and round it.  The net diff carries the
 * new limits for the planner.
 *
 * (N6, rails) In Baunatal, by line 5 of the trams: its track cut 40 m after one of its stops and a new track branching
 * off there (the switch), a stop beside the new track and a new line from the line's stop to it, every 5 minutes –
 * baked into a part of its own: the region's tracks, stops, lines and timetables in the part, the new track's rails in
 * the tiles' structures; the proof; and the map with the part has the switch, the stop and the line running over it.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/bake.h"
#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "game_realmap.h"
#include "patch/format.h"
#include "patch/terrain.h"
#include "patch/transit.h"
#include "platform/native/native.h"
#include "render/tiles.h"
#include "world/mapfiles.h"
#include "world/mappart.h"
#include "world/netdiff.h"
#include "world/world.h"

using namespace fs;
using namespace fs::ed;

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

/** an edge's ref as the editor writes it: its number, its OSM ids, the anchors at a quarter, half and three quarters */
patch::Ref edgeRef(const Edge& e) {
  patch::Ref r;
  r.k = "edge";
  r.n = e.id;
  r.osm = {e.osm, e.a ? e.a->osm : 0, e.b ? e.b->osm : 0};
  const std::vector<double>& p = e.pl.pts;
  const size_t n = p.size() / 3;
  for (const double f : {0.25, 0.5, 0.75}) {
    const size_t i = std::min(n - 1, static_cast<size_t>(std::floor(f * static_cast<double>(n - 1) + 0.5)));
    r.at.push_back(p[i * 3]);
    r.at.push_back(p[i * 3 + 2]);
  }
  r.len = e.len;
  r.cls = e.cls;
  r.name = e.name;
  return r;
}

patch::Op setOp(const patch::Ref& t, const char* key, double v, double was) {
  patch::Op o;
  o.op = "set";
  o.t = t;
  o.v = Json::makeObject();
  o.v.set(key, v);
  o.was = Json::makeObject();
  o.was.set(key, was);
  return o;
}

}  // namespace

int main() {
  const std::string dir = realMapDir();
  if (dir.empty()) {
    std::puts("bake_realmap_test: SKIP (no map)");
    return 0;
  }
  std::shared_ptr<MapFiles> files = diskFiles(dir);
  // the map as it is: the place, a street there with pavements, another one, the tile of the first
  auto doc = std::make_shared<patch::PatchDoc>();
  doc->id = "p-bakereal01";
  doc->title = "bake on the real map";
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
    const World& world = w->map->world;
    doc->base.push_back(patch::Base{"", world.json.meta.generated, world.json.meta.patched});
    double x = 0, z = 0;
    if (!world.json.spawns.empty()) {
      x = world.json.spawns[0].x;
      z = world.json.spawns[0].z;
    } else if (!world.json.places.empty()) {
      x = world.json.places[0].x;
      z = world.json.places[0].z;
    }
    plat::native::wait(w->loadAround(x, z, 800));
    // the nearest streets of a town with a lane each way
    std::vector<std::pair<double, const Edge*>> near;
    for (const Edge* e : world.allEdges) {
      if (e->cls != RESIDENTIAL || e->lanesF != 1 || e->lanesB != 1 || e->len < 60 || e->len > 300 || e->pl.pts.size() < 6 || e->layer != 0) continue;
      const size_t m = e->pl.pts.size() / 6 * 3;
      near.push_back({std::hypot(e->pl.pts[m] - x, e->pl.pts[m + 2] - z), e});
    }
    std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first || (a.first == b.first && a.second->id < b.second->id); });
    CHECK(near.size() >= 2, "two streets near the place (%zu)", near.size());
    if (near.size() < 2) return 1;
    const Edge& e = *near[0].second;
    const Edge& f = *near[1].second;
    std::printf("  streets %d '%s' (%.0f m) and %d '%s', at %.0f, %.0f\n", e.id, e.name.c_str(), e.len, f.id, f.name.c_str(), x, z);
    const patch::Ref re = edgeRef(e);
    patch::Op a = setOp(re, "mf", e.maxF == 30 ? 20 : 30, e.maxF);
    a.v.set("sl", e.swL + 1.5);
    a.was.set("sl", e.swL);
    doc->ops.push_back(a);
    doc->ops.push_back(setOp(edgeRef(f), "mf", f.maxF == 20 ? 10 : 20, f.maxF));
    // the middle of the first street, and its tile
    const double mx = re.at[2], mz = re.at[3];
    const std::string key = tileKey(tileIndex(mx, w->map->tiles.x0, w->map->tiles.size), tileIndex(mz, w->map->tiles.z0, w->map->tiles.size));
    LoadedTile* t = plat::native::wait(w->loadTile(key));
    CHECK(t, "the tile %s", key.c_str());
    if (!t) return 1;
    patch::Op sign;
    sign.op = "add";
    sign.id = "1";
    sign.k = "sign";
    sign.v = Json::makeObject();
    sign.v.set("x", std::round((mx + 9) * 100) / 100);
    sign.v.set("z", std::round((mz + 9) * 100) / 100);
    sign.v.set("yaw", 0.5);
    Json plates = Json::makeArray();
    plates.push("274-30");
    sign.v.set("s", std::move(plates));
    sign.v.set("h", 2.2);
    doc->ops.push_back(sign);
    if (!t->header.signs.empty()) {
      const SignPost& s = t->header.signs[0];
      patch::Op del;
      del.op = "del";
      del.t.k = "sign";
      del.t.tile = key;
      del.t.n = 0;
      del.t.at = {s.x, s.z};
      del.t.code = s.s.empty() ? "" : s.s[0];
      doc->ops.push_back(del);
    }
    patch::Op tree;
    tree.op = "add";
    tree.id = "2";
    tree.k = "tree";
    tree.v = Json::makeObject();
    tree.v.set("x", std::round((mx - 12) * 100) / 100);
    tree.v.set("z", std::round((mz + 14) * 100) / 100);
    tree.v.set("h", 11);
    tree.v.set("kind", 1);
    doc->ops.push_back(tree);
    patch::Op area;
    area.op = "area";
    area.id = "3";
    area.p = {mx + 20, mz + 20, mx + 50, mz + 20, mx + 50, mz + 50, mx + 20, mz + 50};
    for (double& v : area.p) v = std::round(v * 100) / 100;
    area.rule = Json::makeObject();
    area.rule.set("cover", "bare");
    doc->ops.push_back(area);
    if (buildingCount(*t) > 0) {
      const std::vector<double> ring = buildingRing(*t, 0);
      patch::Op del;
      del.op = "del";
      del.t = buildingThing(*t, 0, ring[0], 0, ring[1]).ref;
      doc->ops.push_back(del);
    }
    // (N6) a house made anew higher with a door and a balcony, another's collision switched off: baked whole
    if (buildingCount(*t) > 2) {
      const std::vector<double> ring = buildingRing(*t, 1);
      BuildingSpec s;
      s.p = plainRing(ring);
      for (double& v : s.p) v = std::round(v * 100) / 100;
      s.h = storeysHeight(3);
      s.door = std::array<double, 4>{0, 1.5, 1, 2.1};
      s.balc = std::array<double, 4>{0, 2.5, 1.5, 1};
      patch::Op set;
      set.op = "set";
      set.t = buildingThing(*t, 1, ring[0], 0, ring[1]).ref;
      set.v = specRecord(s);
      if (s.p.size() >= 6) doc->ops.push_back(set);
      const std::vector<double> other = buildingRing(*t, 2);
      patch::Op col;
      col.op = "set";
      col.t = buildingThing(*t, 2, other[0], 0, other[1]).ref;
      col.v = Json::makeObject();
      col.v.set("col", 0);
      col.was = Json::makeObject();
      col.was.set("col", 1);
      doc->ops.push_back(col);
    }
    // (R5) a hollow in the ground beside the street: a metre and a half down
    {
      const TileHeader& h = t->header;
      const double step = h.size / (h.terrainN - 1);
      patch::HeightPatch hp;
      hp.tile = key;
      hp.i = std::clamp(static_cast<int>(std::floor((mx + 35 - (h.cx - h.size / 2)) / step)), 0, h.terrainN - 4);
      hp.j = std::clamp(static_cast<int>(std::floor((mz + 35 - (h.cz - h.size / 2)) / step)), 0, h.terrainN - 4);
      hp.w = hp.h = 3;
      hp.cm = {-50, -100, -50, -100, -150, -100, -50, -100, -50};
      doc->ops.push_back(patch::heightOp(hp));
    }
    std::printf("  %zu operations in tile %s (%zu signs, %zu houses)\n", doc->ops.size(), key.c_str(), t->header.signs.size(), buildingCount(*t));
  }
  patch::describe(*doc);
  std::vector<std::shared_ptr<const patch::PatchDoc>> patches{doc};
  BakeOptions options;
  options.n = 1;
  const BakeResult r = plat::native::wait(bake(files, patches, options));
  CHECK(r.ok, "baked (%s)", r.error.c_str());
  for (const BakeOp& o : r.left) std::printf("  left %s op %zu %s: %s\n", o.patch.c_str(), o.op, o.what.c_str(), o.why.c_str());
  for (const std::string& n : r.notes) std::printf("  note: %s\n", n.c_str());
  CHECK(r.left.empty() && r.rest.empty() && r.baked.size() == doc->ops.size(), "every operation baked (%zu of %zu)", r.baked.size(), doc->ops.size());
  CHECK(!r.tilesWritten.empty() && !r.chunksWritten.empty(), "tiles (%zu) and chunks (%zu) written", r.tilesWritten.size(), r.chunksWritten.size());
  CHECK(r.netDiff, "the new limits as a diff over the net");
  CHECK(r.info.edges.size() >= 2 && !r.info.structure && r.info.gone.empty(), "the roads changed, no structure (%zu changed, %zu gone, %d roads, %d junctions)", r.info.edges.size(),
        r.info.gone.size(), r.info.edgesCount, r.info.nodes);
  std::printf("  the part: %zu tiles, %zu map files, %zu bytes; %zu values of the far view\n", r.entry.tiles.size(), r.entry.maps.size(), r.tar().size(), r.farChanged);
  CHECK(r.farChanged > 0 && std::find(r.entry.maps.begin(), r.entry.maps.end(), "far.bin.gz") != r.entry.maps.end(), "(N6) the far view round the tiles written, in the part");
  // the net the game reads with the part: the limits
  {
    std::shared_ptr<MapLoader> map = plat::native::wait(MapLoader::open(filesWithPart(files, r)));
    CHECK(map->part && map->part->n == 1, "the part chosen");
    std::shared_ptr<const NetData> net = plat::native::wait(map->net());
    const int e = doc->ops[0].t.n;
    CHECK(net && net->waySpeed[static_cast<size_t>(e) * 2] == static_cast<uint8_t>(doc->ops[0].v.at("mf").number), "the planner's speed of the first street");
  }
  size_t shots = 0;
  const std::string diff = plat::native::wait(proveBake(files, patches, r, &shots));
  CHECK(diff.empty() && shots > 0, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
  // --- (N6, rails) a branch track with a switch, a stop and a line, near line 5 in Baunatal ---
  {
    auto rd = std::make_shared<patch::PatchDoc>();
    rd->id = "p-bakereal02";
    rd->title = "a branch of line 5";
    rd->base = doc->base;
    size_t piecesBefore = 0;
    double startX = 0, startZ = 0;
    {
      std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
      plat::native::wait(w->readTransit());
      const std::vector<RailJson>* rails = w->railsNow();
      const LinesJson* lines = w->linesNow();
      CHECK(rails && lines && !rails->empty(), "the map's tracks and lines");
      if (!rails || !lines) return 1;
      piecesBefore = rails->size();
      int line5 = -1;
      for (size_t i = 0; i < lines->lines.size(); i++)
        if (lines->lines[i].ref == "5" && lines->lines[i].to.rfind("Baunatal", 0) == 0) line5 = static_cast<int>(i);
      CHECK(line5 >= 0, "line 5 to Baunatal");
      if (line5 < 0) return 1;
      const LineJson& l5 = lines->lines[static_cast<size_t>(line5)];
      // (its stop nearest the place between Waldmannstraße and Mattenberg Siedlung, not its last)
      size_t k = 0;
      double best = 1e18;
      for (size_t i = 0; i + 1 < l5.stops.size(); i++) {
        const RailJson& r = (*rails)[static_cast<size_t>(l5.stops[i].first)];
        double c = 0, x = r.p[0], z = r.p[2];
        for (size_t j = 3; j + 2 < r.p.size() && c < l5.stops[i].second; j += 3) {
          c += std::hypot(r.p[j] - r.p[j - 3], r.p[j + 2] - r.p[j - 1]);
          x = r.p[j];
          z = r.p[j + 2];
        }
        const double d = std::hypot(x - 2470, z + 1860);
        if (d < best) {
          best = d;
          k = i;
        }
      }
      const int piece = l5.stops[k].first;
      const double stopS = l5.stops[k].second;
      int dir = 1;
      for (const auto& [pp, d] : l5.paths)
        if (pp == piece) dir = d;
      const std::vector<double>& pa = (*rails)[static_cast<size_t>(piece)].p;
      std::vector<double> cum(pa.size() / 3, 0);
      for (size_t i = 1; i < cum.size(); i++) cum[i] = cum[i - 1] + std::hypot(pa[i * 3] - pa[i * 3 - 3], pa[i * 3 + 2] - pa[i * 3 - 1]);
      const auto along = [&](double s) {
        for (size_t i = 1; i < cum.size(); i++)
          if (cum[i] >= s || i + 1 == cum.size()) {
            const double l = cum[i] - cum[i - 1], t = l > 0 ? std::clamp((s - cum[i - 1]) / l, 0.0, 1.0) : 0;
            return std::array<double, 5>{pa[i * 3 - 3] + (pa[i * 3] - pa[i * 3 - 3]) * t, pa[i * 3 - 2] + (pa[i * 3 + 1] - pa[i * 3 - 2]) * t, pa[i * 3 - 1] + (pa[i * 3 + 2] - pa[i * 3 - 1]) * t,
                                         (pa[i * 3] - pa[i * 3 - 3]) / l, (pa[i * 3 + 2] - pa[i * 3 - 1]) / l};
          }
        return std::array<double, 5>{pa[0], pa[1], pa[2], 1, 0};
      };
      const double sS = std::clamp(stopS + dir * 40.0, 8.0, cum.back() - 8);
      const std::array<double, 5> S = along(sS), A = along(stopS);
      std::string nameA = "Haltestelle";
      const RailJson& ra = (*rails)[static_cast<size_t>(piece)];
      for (size_t i = 0; i < ra.st.size() && i < ra.sn.size(); i++)
        if (std::abs(ra.st[i] - stopS) < 1 && !ra.sn[i].empty()) nameA = ra.sn[i];
      std::printf("  line 5's stop %s at %.0f %.0f (%.0f m from the place); the switch on piece %d at %.0f m\n", nameA.c_str(), A[0], A[2], best, piece, sS);
      const auto r2 = [](double v) { return std::round(v * 100) / 100; };
      patch::Op cut;
      cut.op = "split";
      cut.id = "1";
      cut.t.k = "rail";
      cut.t.n = piece;
      {
        const std::array<double, 5> m = along(cum.back() / 2);
        cut.t.at = {pa[0], pa[2], m[0], m[2], pa[pa.size() - 3], pa[pa.size() - 1]};
      }
      cut.v = Json::makeObject();
      cut.v.set("s", sS);
      rd->ops.push_back(cut);
      // the new track: 10 m on along the line's way (the switch's guide), then bending away by 35° over 120 m
      double tx = S[3] * dir, tz = S[4] * dir, x = S[0], z = S[2];
      Json p = Json::makeArray();
      std::vector<double> pts;
      const auto put = [&](double px, double pz) {
        for (const double v : {r2(px), r2(S[1]), r2(pz)}) {
          p.push(Json(v));
          pts.push_back(v);
        }
      };
      put(x, z);
      startX = pts[0];
      startZ = pts[2];
      x += tx * 10;
      z += tz * 10;
      put(x, z);
      const double turn = 35.0 * M_PI / 180 / 12;
      for (int i = 0; i < 12; i++) {
        const double c = std::cos(turn), sn = std::sin(turn);
        const double nx = tx * c - tz * sn, nz = tx * sn + tz * c;
        tx = nx;
        tz = nz;
        x += tx * 10;
        z += tz * 10;
        put(x, z);
      }
      patch::Op add;
      add.op = "add";
      add.id = "2";
      add.k = "rail";
      add.v = Json::makeObject();
      add.v.set("k", static_cast<int>(RAIL_TRAM));
      add.v.set("e", 1);
      add.v.set("p", std::move(p));
      rd->ops.push_back(add);
      // a stop 15 m before its end, 3 m beside it; a line from line 5's stop to it, every 5 minutes the whole day
      const size_t n = pts.size() / 3;
      const double bx = pts[(n - 2) * 3] + (pts[(n - 1) * 3] - pts[(n - 2) * 3]) / 2, bz = pts[(n - 2) * 3 + 2] + (pts[(n - 1) * 3 + 2] - pts[(n - 2) * 3 + 2]) / 2;
      patch::Op stop;
      stop.op = "add";
      stop.id = "3";
      stop.k = "stop";
      stop.v = Json::makeObject();
      stop.v.set("name", "Neue Haltestelle");
      stop.v.set("kind", STOP_FLAG_TRAM);
      stop.v.set("x", r2(bx - tz * 3));
      stop.v.set("z", r2(bz + tx * 3));
      Json pole = Json::makeArray();
      for (const double v : {r2(bx - tz * 3), r2(bz + tx * 3), static_cast<double>(STOP_FLAG_TRAM | STOP_FLAG_SHELTER | STOP_FLAG_BENCH)}) pole.push(Json(v));
      Json poles = Json::makeArray();
      poles.push(std::move(pole));
      stop.v.set("poles", std::move(poles));
      rd->ops.push_back(stop);
      patch::Op line;
      line.op = "add";
      line.id = "4";
      line.k = "line";
      line.v = Json::makeObject();
      line.v.set("ref", "E1");
      line.v.set("name", "E1");
      line.v.set("colour", "#0069b4");
      line.v.set("kind", 0);
      line.v.set("calls", patch::callsJson({{r2(A[0]), r2(A[2]), nameA}, {r2(bx), r2(bz), "Neue Haltestelle"}}));
      line.v.set("tt", patch::headwayJson({{0, 86400 - 600, 5}, {0, 86400 - 600, 5}, {0, 86400 - 600, 5}}));
      rd->ops.push_back(line);
    }
    patch::describe(*rd);
    std::vector<std::shared_ptr<const patch::PatchDoc>> railPatches{rd};
    BakeOptions ro;
    ro.n = 1;
    const BakeResult rr = plat::native::wait(bake(files, railPatches, ro));
    CHECK(rr.ok, "(rails) baked (%s)", rr.error.c_str());
    for (const BakeOp& o : rr.left) std::printf("  (rails) left op %zu %s: %s\n", o.op, o.what.c_str(), o.why.c_str());
    for (const std::string& n : rr.notes) std::printf("  (rails) note: %s\n", n.c_str());
    CHECK(rr.left.empty() && rr.rest.empty() && rr.baked.size() == rd->ops.size(), "(rails) every operation baked (%zu of %zu)", rr.baked.size(), rd->ops.size());
    CHECK(rr.transitWritten.size() == 4 && !rr.tilesWritten.empty(), "(rails) the region's four files (%zu) and the tiles of the track (%zu) in the part", rr.transitWritten.size(), rr.tilesWritten.size());
    size_t railShots = 0;
    const std::string railDiff = plat::native::wait(proveBake(files, railPatches, rr, &railShots));
    CHECK(railDiff.empty() && railShots > 0, "(rails) the map with the part is the map with the patch (%zu tiles):\n%s", railShots, railDiff.c_str());
    {
      std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(filesWithPart(files, rr), {}));
      plat::native::wait(w->readTransit());
      const std::vector<RailJson>* rails = w->railsNow();
      const LinesJson* lines = w->linesNow();
      CHECK(w->map->part && !w->transit.edited && rails && rails->size() == piecesBefore + 2, "(rails) the part's tracks: the cut and the new piece (%zu, the map's %zu)", rails ? rails->size() : 0, piecesBefore);
      int branch = -1;
      if (rails)
        for (size_t i = 0; i < rails->size(); i++)
          if ((*rails)[i].p.size() == 14 * 3 && std::abs((*rails)[i].p[0] - startX) < 0.01 && std::abs((*rails)[i].p[2] - startZ) < 0.01) branch = static_cast<int>(i);
      CHECK(branch >= 0 && (*rails)[static_cast<size_t>(branch)].a.size() == 2, "(rails) the switch: three pieces join where the new track begins");
      const LineJson* e1 = nullptr;
      if (lines)
        for (const LineJson& l : lines->lines)
          if (l.ref == "E1") e1 = &l;
      bool over = false;
      if (e1)
        for (const auto& [pp, d] : e1->paths) over = over || pp == branch;
      CHECK(e1 && e1->stops.size() == 2 && over, "(rails) the line E1 runs over the new track to the new stop");
      const StopsJson* stops = w->stopsNow();
      bool placed = false;
      if (stops)
        for (const auto& pl : stops->places) placed = placed || std::get<0>(pl) == "Neue Haltestelle";
      CHECK(placed, "(rails) the new stop place");
    }
  }
  if (failures) {
    std::printf("bake_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("bake_realmap_test: ok (%zu tiles compared)\n", shots);
  return 0;
}
