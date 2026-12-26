// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.x (maps lane – docs/MAPCUT.md "Lines over a seam", "Tiles of map-assets"; docs/BAKE.md "A region of map-assets"):
 *
 *  - a bus line over the seam of a town of 6 × 3 junctions (x = 0 the edge of two tiles): cut into its west and east
 *    half, each half keeps the line on its side – shortened to its stops there, the road cut at the seam its last (first)
 *    way, its timetable calling at those stops (`post` / `pre`, the trips leaving the first kept stop when they did);
 *    the halves put together again – the two halves are one line again, its timetable both halves' trips;
 *  - a tram line shortened to the tracks that stay, its timetable with it (the pure functions);
 *  - map-assets' parts read as a region's tiles: the newest part that holds a tile, a missing one counted; a map whose
 *    tiles are only in the parts cut with them copied into the result;
 *  - a part made for a region entered in map-assets: its index.json entry, its byte-range index (the bytes of each
 *    tile where it says), the region's `tiles` in regions.json.
 */
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/geom.h"
#include "patch/mapcut.h"
#include "patch/mapcutlines.h"
#include "platform/native/native.h"
#include "tests/town.h"
#include "spatial/far.h"
#include "world/loader.h"
#include "world/mappart.h"
#include "world/sharedparts.h"
#include "world/tilefmt.h"
#include "world/worldjson.h"

using namespace fs;

namespace {

int failures = 0;

#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL " #cond ": "); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    } else {                           \
      std::printf("ok   ");            \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
    }                                  \
  } while (0)

class Mem : public MapFiles {
 public:
  std::map<std::string, Bytes> files;
  Task<std::optional<Bytes>> bytes(std::string path) override {
    const auto it = files.find(path);
    if (it == files.end()) co_return std::nullopt;
    Bytes b = it->second;
    if (plat::isGzip(b)) b = plat::gunzip(b);
    co_return b;
  }
};

Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }
std::string textOf(const Bytes& b) { return std::string(b.begin(), b.end()); }

const double SHIFT = -250;
const char* const BUILT = "2026-11-30T08:00:00.000Z";

/** the first row's street from column c to c + 1, driven eastwards: its way */
int eastWay(const Town& town, int c) {
  const int e = town.street(c, 0, c + 1, 0);
  const EdgeJson& r = town.json.edges[static_cast<size_t>(e)];
  return e * 2 + (town.json.nodes[static_cast<size_t>(r.a)].x < town.json.nodes[static_cast<size_t>(r.b)].x ? 0 : 1);
}

/** a town of 6 × 3 junctions over x = 0 (columns at −250 … 250), a tile on each side; along its first row bus line 7 with six stops, three on each side */
std::shared_ptr<Mem> townMap(Town& town) {
  TownOptions o;
  o.cols = 6;
  o.rows = 3;
  o.block = 100;
  o.pavement = 2;
  town = makeTown(o);
  WorldJson& j = town.json;
  for (NodeJson& n : j.nodes) {
    n.x += SHIFT;
    n.z += 100;
  }
  for (EdgeJson& e : j.edges)
    for (size_t k = 0; k + 2 < e.p.size(); k += 3) {
      e.p[k] += SHIFT;
      e.p[k + 2] += 100;
    }
  auto files = std::make_shared<Mem>();
  std::map<std::string, WorldChunkJson> chunks;
  const auto keyOf = [](double x, double z) { return tileKey(gridIndex(x, CHUNK), gridIndex(z, CHUNK)); };
  for (size_t i = 0; i < j.nodes.size(); i++) chunks[keyOf(j.nodes[i].x, j.nodes[i].z)].nodes.emplace_back(static_cast<int>(i), j.nodes[i]);
  for (size_t i = 0; i < j.edges.size(); i++) {
    const EdgeJson& e = j.edges[i];
    const std::string ka = keyOf(j.nodes[static_cast<size_t>(e.a)].x, j.nodes[static_cast<size_t>(e.a)].z);
    const std::string kb = keyOf(j.nodes[static_cast<size_t>(e.b)].x, j.nodes[static_cast<size_t>(e.b)].z);
    chunks[ka].edges.emplace_back(static_cast<int>(i), e);
    if (kb != ka) chunks[kb].edges.emplace_back(static_cast<int>(i), e);
  }
  std::vector<std::pair<int, int>> cells;
  for (const auto& [key, c] : chunks) {
    files->files["w/" + key + ".json.gz"] = gzipBytes(text(jsonText(c)));
    cells.emplace_back(std::atoi(key.c_str()), std::atoi(key.c_str() + key.find('_') + 1));
  }
  MapIndexJson index;
  index.meta.name = "Grenzstadt";
  index.meta.generated = BUILT;
  index.meta.minX = -500;
  index.meta.maxX = 500;
  index.meta.minZ = 0;
  index.meta.maxZ = 500;
  index.meta.tileSize = TILE;
  index.meta.originE = 528000;
  index.meta.originN = 5678000;
  index.meta.attribution = {"test"};
  const int tw = gridIndex(-1, TILE), te = gridIndex(1, TILE), tz = gridIndex(150, TILE);
  index.tiles = GridSet::of({{tw, tz}, {te, tz}}).toJSON();
  index.chunks = GridSet::of(cells).toJSON();
  index.nodes = static_cast<int>(j.nodes.size());
  index.edges = static_cast<int>(j.edges.size());
  files->files["map.json"] = text(jsonText(index));
  files->files[tilePath(tileKey(tw, tz))] = text("the west tile");
  files->files[tilePath(tileKey(te, tz))] = text("the east tile");
  // six stops along the first row (z 100: the stops' places just beside it), three each side of the seam
  files->files["stops.json.gz"] = gzipBytes(text(
      R"({"v":1,"towns":["Grenzstadt"],"places":[["A",0,128,-200,96],["B",0,128,-100,96],["C",0,128,-20,96],["D",0,128,20,96],["E",0,128,100,96],["F",0,128,200,96]],)"
      R"("poles":[[0,-200,96,128],[1,-100,96,128],[2,-20,96,128],[3,20,96,128],[4,100,96,128],[5,200,96,128]],"platforms":[]})"));
  std::vector<int> ways;
  for (int c = 0; c < 5; c++) ways.push_back(eastWay(town, c));
  std::string w;
  int prev = 0;
  for (const int v : ways) {
    w += (w.empty() ? "" : ",") + std::to_string(v - prev);
    prev = v;
  }
  // (each stop: its place, the way, metres along it eastwards – the third street runs from x −50 to 50)
  files->files["buslines.json.gz"] = gzipBytes(text(std::string(R"({"v":1,"map":")") + BUILT + R"(","places":6,"lines":[{"ref":"7","name":"Bus 7","from":"A","to":"F","operator":"","colour":"","kind":0,"osm":77,"w":[)" + w +
                                                    R"(],"st":[0,0,50,1,1,50,2,2,30,3,2,70,4,3,50,5,4,50]}]})"));
  // its timetable: a minute between the stops, trips at 6:00 and 6:10 on working days
  files->files["timetable.json.gz"] = gzipBytes(text(std::string(R"({"v":2,"stops":[],"lines":[],"bus":{"map":")") + BUILT +
                                                     R"(","places":6,"stops":[[0,"A"],[5,"F"]],"dests":["F"],"lines":[{"line":0,"ref":"7","osm":77,"s":[0,1,2,3,4,5],"patterns":[{"j":[0,1,1,1,1,1],"d":[0,60,60,60,60,60],"to":[0,0],"t":[[21600,600],[],[]]}]}]}})"));
  return files;
}

std::shared_ptr<Mem> filesOf(const patch::MapCutResult& r) {
  auto m = std::make_shared<Mem>();
  m->files = r.files;
  return m;
}

patch::MapCutResult cut(std::vector<std::shared_ptr<MapFiles>> maps, patch::MapPlan plan, bool shared = false) {
  std::vector<patch::MapInput> in;
  for (size_t i = 0; i < maps.size(); i++) in.push_back(patch::MapInput{maps[i], "map " + std::to_string(i)});
  patch::MapCutOptions o;
  o.generated = "2026-12-09T10:00:00.000Z";
  o.sharedTiles = shared;
  patch::MapCutResult r = plat::native::wait(patch::cutMaps(in, plan, o));
  if (!r.ok) std::printf("  (the work failed: %s)\n", r.error.c_str());
  for (const std::string& n : r.notes) std::printf("  note: %s\n", n.c_str());
  return r;
}

patch::MapPlan segmentBox(double x0, double x1) {
  patch::MapPlan p;
  p.op = "segment";
  p.inputs = {""};
  p.box = std::array<double, 4>{x0, 0, x1, 500};
  return p;
}

Json docOf(const patch::MapCutResult& r, const std::string& path) {
  Json j;
  const auto it = r.files.find(path);
  if (it != r.files.end()) Json::parse(jsonTextOf(plat::gunzip(it->second)), j);
  return j;
}

std::vector<double> numsOf(const Json& j) {
  std::vector<double> out;
  for (const Json& v : j.array) out.push_back(v.asNum());
  return out;
}

/** the names of a line's stops (its `st` places looked up in the map's stops) */
std::string stopNames(const patch::MapCutResult& r, const Json& line) {
  const Json stops = docOf(r, "stops.json.gz");
  std::string out;
  const std::vector<double> st = numsOf(line.at("st"));
  for (size_t q = 0; q + 2 < st.size(); q += 3) out += stops.at("places").array[static_cast<size_t>(st[q])].array[0].asStr();
  return out;
}

}  // namespace

int main() {
  Town town;
  std::shared_ptr<Mem> base = townMap(town);

  // ---- cut at the seam: each half keeps its part of the line
  const patch::MapCutResult west = cut({base}, segmentBox(-500, 0));
  const patch::MapCutResult east = cut({base}, segmentBox(0, 500));
  CHECK(west.ok && east.ok && west.cut == 3 && east.cut == 3, "both halves cut, three streets each (%d, %d)", west.cut, east.cut);
  {
    const Json bus = docOf(west, "buslines.json.gz");
    CHECK(bus.at("lines").array.size() == 1, "the west keeps line 7 (%zu)", bus.at("lines").array.size());
    if (!bus.at("lines").array.empty()) {
      const Json& l = bus.at("lines").array[0];
      CHECK(stopNames(west, l) == "ABC" && l.at("from").asStr() == "A" && l.at("to").asStr() == "C", "shortened to its stops A, B, C (%s, to %s)", stopNames(west, l).c_str(), l.at("to").asStr().c_str());
      const std::vector<int> ways = patch::busWays(l);
      CHECK(ways.size() == 3, "on the three roads west of the seam, the last one cut (%zu)", ways.size());
      const std::vector<double> st = numsOf(l.at("st"));
      CHECK(st.size() == 9 && st[7] == 2 && std::fabs(st[8] - 30) < 0.01, "C on the cut road, 30 m along it");
      CHECK(west.linesShortened == 1, "one line shortened (%d)", west.linesShortened);
    }
    const Json tt = docOf(west, "timetable.json.gz");
    const std::vector<Json>& lines = tt.at("bus").at("lines").array;
    CHECK(lines.size() == 1, "its timetable kept (%zu)", lines.size());
    if (!lines.empty()) {
      const Json& p = lines[0].at("patterns").array[0];
      CHECK(lines[0].at("s").array.size() == 3 && numsOf(p.at("j")) == (std::vector<double>{0, 1, 1}) && numsOf(p.at("d")) == (std::vector<double>{0, 60, 60}),
            "calling at the three stops a minute apart");
      CHECK(p.at("post").asNum() == 1 && !p.has("pre") && p.at("t").array[0].array[0].asNum() == 21600, "going on beyond the map, leaving A at 6:00");
    }
  }
  {
    const Json bus = docOf(east, "buslines.json.gz");
    CHECK(bus.at("lines").array.size() == 1, "the east keeps line 7 too (%zu)", bus.at("lines").array.size());
    if (!bus.at("lines").array.empty()) {
      const Json& l = bus.at("lines").array[0];
      const std::vector<double> st = numsOf(l.at("st"));
      CHECK(stopNames(east, l) == "DEF" && st.size() == 9 && st[1] == 0 && std::fabs(st[2] - 20) < 0.1, "its stops D, E, F – D 20 m along the road cut at the seam (%s, %.1f)", stopNames(east, l).c_str(),
            st.size() > 2 ? st[2] : -1.0);
    }
    const Json tt = docOf(east, "timetable.json.gz");
    const std::vector<Json>& lines = tt.at("bus").at("lines").array;
    CHECK(lines.size() == 1, "its timetable kept (%zu)", lines.size());
    if (!lines.empty()) {
      const Json& p = lines[0].at("patterns").array[0];
      CHECK(p.at("pre").asNum() == 1 && !p.has("post") && p.at("t").array[0].array[0].asNum() == 21600 + 180, "coming from further back, leaving D three minutes after 6:00 (%.0f)",
            p.at("t").array[0].array[0].asNum());
    }
  }

  // ---- put together again: one line
  {
    patch::MapPlan both;
    both.op = "combine";
    both.inputs = {"west", "east"};
    const patch::MapCutResult joined = cut({filesOf(west), filesOf(east)}, both);
    CHECK(joined.ok && joined.stitched == 3, "the halves combined, three seams stitched (%d)", joined.stitched);
    const Json bus = docOf(joined, "buslines.json.gz");
    CHECK(bus.at("lines").array.size() == 1 && joined.linesJoined == 1, "line 7 is one line again (%zu, %d joined)", bus.at("lines").array.size(), joined.linesJoined);
    if (!bus.at("lines").array.empty()) {
      const Json& l = bus.at("lines").array[0];
      CHECK(stopNames(joined, l) == "ABCDEF" && l.at("from").asStr() == "A" && l.at("to").asStr() == "F", "its six stops from A to F (%s)", stopNames(joined, l).c_str());
      // the ways follow on: each arrives where the next leaves
      const std::vector<int> ways = patch::busWays(l);
      Json chunkNodes;
      std::map<int, std::pair<int, int>> ends;
      for (const auto& [path, bytes] : joined.files) {
        if (!path.starts_with("w/")) continue;
        WorldChunkJson c;
        if (jsonParse(jsonTextOf(plat::gunzip(bytes)), c))
          for (const auto& [id, e] : c.edges) ends[id] = {e.a, e.b};
      }
      bool chained = ways.size() == 6;
      for (size_t k = 0; chained && k + 1 < ways.size(); k++) {
        const auto a = ends[ways[k] / 2], b = ends[ways[k + 1] / 2];
        chained = ((ways[k] & 1) ? a.first : a.second) == ((ways[k + 1] & 1) ? b.second : b.first);
      }
      CHECK(chained, "six ways, one after the other over the seam (%zu)", ways.size());
    }
    const Json tt = docOf(joined, "timetable.json.gz");
    const std::vector<Json>& lines = tt.at("bus").at("lines").array;
    CHECK(lines.size() == 1 && lines[0].at("s").array.size() == 6 && lines[0].at("patterns").array.size() == 2, "one timetable: six stops, the trips of both halves");
    if (lines.size() == 1 && lines[0].at("patterns").array.size() == 2) {
      const Json& second = lines[0].at("patterns").array[1];
      CHECK(second.at("j").array[0].asNum() == 3, "the east's trips call at D, E, F – the line's fourth stop on");
    }
  }

  // ---- a tram line shortened (the pure functions)
  {
    Json line;
    Json::parse(R"({"ref":"5","name":"Tram 5","from":"P","to":"S","colour":"","kind":0,"paths":[[0,0],[1,0],[2,0],[3,0]],"stops":[[0,10],[1,10],[2,10],[3,10]]})", line);
    const auto rail = [](int r) { return r == 3 ? -1 : r + 10; };
    const std::optional<std::vector<int>> out = patch::shortenTramLine(line, rail);
    CHECK(out && *out == (std::vector<int>{0, 1, 2, -1}) && line.at("paths").array.size() == 3 && line.at("stops").array[2].array[0].asNum() == 12, "a tram line kept on its three tracks that stay");
    Json entry;
    Json::parse(R"({"line":0,"ref":"5","patterns":[{"s":[4,5,6,7],"j":[0,1,2,3],"d":[0,90,180,270],"to":"S","t":[[3600,7200],[],[]]},{"s":[7,6],"j":[3,2],"d":[0,90],"to":"P","t":[[100],[],[]]}]})", entry);
    CHECK(out && patch::shortenTramTimetable(entry, *out) && entry.at("patterns").array.size() == 1, "its timetable: the way back with one stop left goes");
    const Json& p = entry.at("patterns").array[0];
    CHECK(numsOf(p.at("j")) == (std::vector<double>{0, 1, 2}) && numsOf(p.at("d")) == (std::vector<double>{0, 90, 180}) && p.at("post").asNum() == 1, "three stops, goes on beyond");
    Json front;
    Json::parse(R"({"patterns":[{"s":[4,5,6,7],"j":[0,1,2,3],"d":[0,90,180,270],"to":"S","t":[[3600],[],[]]}]})", front);
    CHECK(patch::shortenTramTimetable(front, {-1, 0, 1, 2}) && front.at("patterns").array[0].at("t").array[0].array[0].asNum() == 3690 &&
              numsOf(front.at("patterns").array[0].at("d")) == (std::vector<double>{0, 90, 180}) && front.at("patterns").array[0].at("pre").asNum() == 1,
          "its first stop gone: the trips leave the second 90 s later, from further back");
  }

  // ---- map-assets' parts: a region's tiles
  const int tw = gridIndex(-1, TILE), te = gridIndex(1, TILE), tz = gridIndex(150, TILE);
  const std::string kw = tileKey(tw, tz), ke = tileKey(te, tz);
  {
    const Bytes p1 = writeTar({TarFile{kw, gzipBytes(text("west, base"))}, TarFile{ke, gzipBytes(text("east, base"))}});
    const Bytes p2 = writeTar({TarFile{ke, gzipBytes(text("east, newer"))}});
    Json index;
    Json::parse(R"({"latest":3,"files":[{"n":1,"file":"1.tar","type":"base","codec":"gzip","tiles":[")" + kw + R"(",")" + ke + R"("]},{"n":2,"file":"2.tar","type":"base","codec":"gzip","tiles":[")" + ke +
                    R"("]},{"n":3,"file":"3.tar","type":"base","tiles":["9_9"]}]})",
                index);
    auto parts = sharedPartsInMemory(index, {{"1.tar", p1}, {"2.tar", p2}});
    const std::optional<Bytes> w = parts->tile(kw), e = parts->tile(ke), none = parts->tile("9_9");
    CHECK(w && textOf(plat::gunzip(*w)) == "west, base" && e && textOf(plat::gunzip(*e)) == "east, newer" && !none && parts->found == 2 && parts->missing == 1,
          "a tile out of the newest part that holds it; one whose part is not there is missing");
    CHECK(parts->latest() == 3, "the index's latest part (%d)", parts->latest());

    // a map whose tiles are only in the parts: cut with them copied
    auto region = std::make_shared<Mem>();
    region->files = base->files;
    region->files.erase(tilePath(kw));
    region->files.erase(tilePath(ke));
    const patch::MapCutResult listed = cut({region}, segmentBox(-500, 0), true);
    CHECK(listed.tilesShared == 1 && !listed.files.count(tilePath(kw)), "without the parts the tile is listed as shared (%d)", listed.tilesShared);
    auto withParts = std::make_shared<SharedPartsFiles>(region, sharedPartsInMemory(index, {{"1.tar", p1}, {"2.tar", p2}}));
    const patch::MapCutResult copied = cut({withParts}, segmentBox(0, 500), true);
    const auto it = copied.files.find(tilePath(ke));
    CHECK(copied.tilesShared == 0 && copied.tiles == 1 && it != copied.files.end() && textOf(plat::gunzip(it->second)) == "east, newer", "with them it is copied into the map: the newest version (%d shared)",
          copied.tilesShared);
  }

  // ---- a part made for a region, entered in map-assets
  {
    const Bytes tar = writeTar({TarFile{"manifest.json", text(R"({"type":"modified","tiles":{")" + kw + R"(":"gzip"},"maps":{}})")}, TarFile{kw, gzipBytes(text("west, baked"))}});
    const Json range = partRangeIndex(tar, "regions/grenz/parts/2.tar", "modified");
    const Json& at = range.at("tiles").at(kw);
    CHECK(range.at("file").asStr() == "regions/grenz/parts/2.tar" && range.at("bytes").asNum() == static_cast<double>(tar.size()) && range.at("tiles").object.size() == 1,
          "its byte-range index: the file, its length, its one tile (not the manifest)");
    if (at.isArray() && at.array.size() == 2) {
      const Bytes slice(tar.begin() + static_cast<long>(at.array[0].asNum()), tar.begin() + static_cast<long>(at.array[0].asNum() + at.array[1].asNum()));
      CHECK(textOf(plat::gunzip(slice)) == "west, baked", "the tile's bytes where the index says");
    }
    Json index, regions;
    Json::parse(R"({"latest":406,"files":[{"n":406,"file":"406.tar","type":"base","tiles":[]}]})", index);
    Json::parse(R"({"latest":"grenz","regions":[{"id":"grenz","name":"Grenzstadt","box":[-500,0,500,500],"map":"regions/grenz/map.json","tiles":["406.tar"]}]})", regions);
    const Json entry = assetsIndexEntry(407, "regions/grenz/parts/2.tar", "modified", {kw}, "grenz");
    std::string why;
    CHECK(enterRegionPart(index, regions, entry, "grenz", &why), "entered (%s)", why.c_str());
    CHECK(index.at("latest").asNum() == 407 && index.at("files").array.size() == 2 && index.at("files").array[1].at("tiles").array[0].asStr() == kw && !index.at("files").array[1].has("maps"),
          "index.json: part 407 with its tile, no map files (1.7.7 would give them to the site's map)");
    const std::vector<Json>& t = regions.at("regions").array[0].at("tiles").array;
    CHECK(t.size() == 2 && t[1].asStr() == "regions/grenz/parts/2.tar", "regions.json: the region's parts and this one");
    CHECK(enterRegionPart(index, regions, entry, "grenz") && index.at("files").array.size() == 2 && regions.at("regions").array[0].at("tiles").array.size() == 2, "entered twice: still once");
    CHECK(!enterRegionPart(index, regions, entry, "nowhere", &why), "no such region: not entered (%s)", why.c_str());
  }

  if (failures) {
    std::printf("mapcut_lines_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("mapcut_lines_test: ok");
  return 0;
}
