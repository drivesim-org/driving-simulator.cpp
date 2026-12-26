// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Implementation of procedural blank/rolling-hills maps (`world/newmap.h`): deterministic
 * 3-octave value-noise terrain (`newMapGround`), tile/far synthesis (`newMapTile`, `newMapFar`),
 * virtual `MapFiles` / tile fetcher (`NewMapFiles`, `newMapTileFetch`), rectangular/merged
 * map sizing (`makeNewMapOf`, `mergeNewMaps`), and `localStorage` catalog persistence.
 */
#include "world/newmap.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>

#include "core/date.h"
#include "world/cover.h"
#include "spatial/grid.h"
#include "world/netfile.h"
#include "world/tilefmt.h"

namespace fs {

namespace {

/** the terrain's grid: 101 × 101 points 5 m apart (as the real map's), its steps 4 cm; the cover in 2 m cells */
constexpr int TERRAIN_N = 101;
constexpr double TERRAIN_SCALE = 0.04;
constexpr int COVER_N = 250;

std::string isoNow() {
  const DateFields f = utcFields(plat::dateMs());
  char buf[40];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02dZ", f.year, f.month + 1, f.date, f.hours, f.minutes, f.seconds);
  return buf;
}

/** (not the game's seeded stream – core/random.h – which tests and replays depend on) */
std::mt19937_64& idStream() {
  static std::mt19937_64 gen{(static_cast<uint64_t>(std::random_device{}()) << 32) ^ std::random_device{}() ^ static_cast<uint64_t>(plat::dateMs())};
  return gen;
}

/** a number in [-1, 1] for a point of the lattice (the same everywhere) */
double lattice(int i, int j, int seed) {
  uint32_t h = static_cast<uint32_t>(i) * 374761393u + static_cast<uint32_t>(j) * 668265263u + static_cast<uint32_t>(seed) * 2246822519u;
  h = (h ^ (h >> 13)) * 1274126177u;
  h ^= h >> 16;
  return (h & 0xffffff) / static_cast<double>(0x7fffff) - 1;
}

/** value noise: smooth between the lattice's points, `cell` metres apart */
double noise(double x, double z, double cell, int seed) {
  const double fx = x / cell, fz = z / cell;
  const int i = static_cast<int>(std::floor(fx)), j = static_cast<int>(std::floor(fz));
  const double tx = fx - i, tz = fz - j;
  const double sx = tx * tx * (3 - 2 * tx), sz = tz * tz * (3 - 2 * tz);
  const double a = lattice(i, j, seed), b = lattice(i + 1, j, seed), c = lattice(i, j + 1, seed), d = lattice(i + 1, j + 1, seed);
  return a + (b - a) * sx + (c - a) * sz + (a - b - c + d) * sx * sz;
}

bool offered(int size) {
  return std::find(std::begin(NEW_MAP_SIZES), std::end(NEW_MAP_SIZES), size) != std::end(NEW_MAP_SIZES);
}

class NewMapFiles : public MapFiles {
 public:
  explicit NewMapFiles(NewMapSpec m) : m_(std::move(m)) {}

  Task<std::optional<Bytes>> bytes(std::string path) override {
    if (path == "map.json") {
      const std::string text = newMapIndex(m_).stringify();
      co_return Bytes(text.begin(), text.end());
    }
    if (path == "net.bin.gz") co_return newMapEmptyNet();
    // (2.5.0, lane z: the far view – the land round the square up to the horizon)
    if (path == "far.bin.gz") co_return packFar(newMapFar(m_));
    // (a chunk of the square: empty – the patches put the roads in; one outside it is not there)
    if (path.rfind("w/", 0) == 0) co_return newMapEmptyChunk();
    if (path.rfind("tiles/", 0) == 0) {
      const size_t dot = path.find(".fsb");
      int ix = 0, iz = 0;
      if (dot != std::string::npos && std::sscanf(path.c_str() + 6, "%d_%d", &ix, &iz) == 2) {
        for (const auto& [tx, tz] : newMapTiles(m_))
          if (tx == ix && tz == iz) co_return newMapTile(m_, ix, iz);
      }
    }
    co_return std::nullopt;
  }

 private:
  NewMapSpec m_;
};

}  // namespace

Json newMapJson(const NewMapSpec& m) {
  Json j = Json::makeObject();
  j.set("id", m.id);
  j.set("name", m.name);
  j.set("size", m.size);
  j.set("ground", m.ground);
  j.set("cover", m.cover);
  j.set("seed", m.seed);
  Json start = Json::makeArray();
  start.push(std::round(m.startX * 100) / 100);
  start.push(std::round(m.startZ * 100) / 100);
  start.push(std::round(m.startYaw * 1000) / 1000);
  j.set("start", std::move(start));
  j.set("created", m.created);
  // (2.6 lane x: a map of another size or shape, or not at (0, 0))
  if (m.w > 0) j.set("w", m.w);
  if (m.d > 0) j.set("d", m.d);
  if (m.cx != 0) j.set("cx", m.cx);
  if (m.cz != 0) j.set("cz", m.cz);
  return j;
}

bool newMapFromJson(const Json& j, NewMapSpec& out) {
  if (!j.isObject() || !j.at("id").isString() || j.at("id").str.empty() || j.at("id").str.size() > 40) return false;
  NewMapSpec m;
  m.id = j.at("id").str;
  for (const char c : m.id)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
  m.name = j.at("name").asStr();
  m.size = static_cast<int>(j.at("size").asNum());
  // (2.6 lane x: any width and depth, a middle anywhere – `size` then only says what a 2.5 game takes)
  const auto km = [](const Json& v) { return v.isNumber() && v.number >= NEW_MAP_MIN_KM && v.number <= NEW_MAP_MAX_KM ? std::round(v.number * 2) / 2 : 0.0; };
  m.w = km(j.at("w"));
  m.d = km(j.at("d"));
  const auto at = [](const Json& v) { return v.isNumber() && std::abs(v.number) < 2e6 ? std::round(v.number) : 0.0; };
  m.cx = at(j.at("cx"));
  m.cz = at(j.at("cz"));
  if (!offered(m.size) && !(m.w > 0 && m.d > 0)) return false;
  if (!offered(m.size)) m.size = 2;
  m.ground = j.at("ground").asStr() == "hills" ? "hills" : "flat";
  const std::string cover = j.at("cover").asStr();
  m.cover = cover == "farmland" || cover == "grass" ? cover : "meadow";
  m.seed = static_cast<int>(j.at("seed").asNum());
  const Json& start = j.at("start");
  if (start.isArray() && start.array.size() >= 2) {
    m.startX = start.array[0].asNum();
    m.startZ = start.array[1].asNum();
    m.startYaw = start.array.size() > 2 ? start.array[2].asNum() : 0;
  }
  if (!onNewMap(m, m.startX, m.startZ)) {
    m.startX = m.cx;
    m.startZ = m.cz;
  }
  if (!std::isfinite(m.startYaw)) m.startYaw = 0;
  m.created = j.at("created").asStr();
  if (m.created.empty()) m.created = "2026-01-01T00:00:00Z";
  out = std::move(m);
  return true;
}

NewMapSpec makeNewMap(const std::string& name, int sizeKm, const std::string& ground, const std::string& cover, const std::string& start) {
  NewMapSpec m;
  static const char* const ABC = "abcdefghijklmnopqrstuvwxyz0123456789";
  m.id = "m-";
  for (int i = 0; i < 16; i++) m.id += ABC[idStream()() % 36];
  m.name = name;
  m.size = offered(sizeKm) ? sizeKm : 2;
  m.ground = ground == "hills" ? "hills" : "flat";
  m.cover = cover == "farmland" || cover == "grass" ? cover : "meadow";
  m.seed = static_cast<int>(idStream()() % 1000000) + 1;
  if (start == "edge") {
    // (near the south edge, facing north – into the map)
    m.startZ = newMapHalf(m) - 60;
    m.startYaw = 0;
  }
  m.created = isoNow();
  return m;
}

// --- 2.6 lane x: any size and shape, anywhere; maps merged ---
NewMapSpec makeNewMapOf(const std::string& name, double wKm, double dKm, double cx, double cz, const std::string& ground, const std::string& cover, const std::string& start) {
  const auto km = [](double v) { return std::clamp(std::round((v == v ? v : 2) * 2) / 2, NEW_MAP_MIN_KM, NEW_MAP_MAX_KM); };
  const double w = km(wKm), d = km(dKm);
  // (a square of an offered size at (0, 0) is written as a 2.5 game reads it)
  const bool plain = w == d && offered(static_cast<int>(w)) && std::floor(w) == w && cx == 0 && cz == 0;
  NewMapSpec m = makeNewMap(name, plain ? static_cast<int>(w) : 2, ground, cover, start);
  if (plain) return m;
  m.w = w;
  m.d = d;
  m.cx = std::round(cx == cx ? cx : 0);
  m.cz = std::round(cz == cz ? cz : 0);
  m.startX = m.cx;
  m.startZ = start == "edge" ? m.cz + newMapHalfZ(m) - 60 : m.cz;
  return m;
}

NewMapSpec mergeNewMaps(const NewMapSpec& a, const NewMapSpec& b) {
  NewMapSpec m = a;
  const double x0 = std::min(a.cx - newMapHalfX(a), b.cx - newMapHalfX(b)), x1 = std::max(a.cx + newMapHalfX(a), b.cx + newMapHalfX(b));
  const double z0 = std::min(a.cz - newMapHalfZ(a), b.cz - newMapHalfZ(b)), z1 = std::max(a.cz + newMapHalfZ(a), b.cz + newMapHalfZ(b));
  // (to the half kilometre, the box round both – as large as a map may be)
  m.w = std::clamp(std::ceil((x1 - x0) / 500) / 2, NEW_MAP_MIN_KM, NEW_MAP_MAX_KM);
  m.d = std::clamp(std::ceil((z1 - z0) / 500) / 2, NEW_MAP_MIN_KM, NEW_MAP_MAX_KM);
  m.cx = std::round((x0 + x1) / 2);
  m.cz = std::round((z0 + z1) / 2);
  if (!onNewMap(m, m.startX, m.startZ)) {
    m.startX = m.cx;
    m.startZ = m.cz;
  }
  return m;
}
// --- 2.6 lane x: end ---

std::string newMapRegion(const std::string& id) { return "new:" + id; }

std::string newMapOfRegion(const std::string& region) { return region.rfind("new:", 0) == 0 ? region.substr(4) : ""; }

std::vector<std::pair<int, int>> newMapTiles(const NewMapSpec& m) {
  std::vector<std::pair<int, int>> out;
  // (2.6 lane x: the box round its middle, as wide and deep as it is)
  const double hx = newMapHalfX(m), hz = newMapHalfZ(m);
  for (int iz = gridIndex(m.cz - hz, TILE); iz <= gridIndex(m.cz + hz - 1, TILE); iz++)
    for (int ix = gridIndex(m.cx - hx, TILE); ix <= gridIndex(m.cx + hx - 1, TILE); ix++) out.emplace_back(ix, iz);
  return out;
}

std::vector<std::pair<int, int>> newMapChunks(const NewMapSpec& m) {
  std::vector<std::pair<int, int>> out;
  const double hx = newMapHalfX(m), hz = newMapHalfZ(m);
  for (int cz = gridIndex(m.cz - hz, CHUNK); cz <= gridIndex(m.cz + hz - 1, CHUNK); cz++)
    for (int cx = gridIndex(m.cx - hx, CHUNK); cx <= gridIndex(m.cx + hx - 1, CHUNK); cx++) out.emplace_back(cx, cz);
  return out;
}

double newMapGround(const NewMapSpec& m, double x, double z) {
  if (m.ground != "hills") return NEW_MAP_GROUND;
  // (three heights of hills: long swells, hills, and a little unevenness)
  const double h = noise(x, z, 520, m.seed) * 0.62 + noise(x + 1733, z - 911, 190, m.seed + 1) * 0.28 + noise(x - 377, z + 2213, 70, m.seed + 2) * 0.1;
  return NEW_MAP_GROUND + h * NEW_MAP_HILLS;
}

int newMapCover(const NewMapSpec& m) { return m.cover == "farmland" ? COVER_FARMLAND : m.cover == "grass" ? COVER_GRASS : COVER_MEADOW; }

Json newMapIndex(const NewMapSpec& m) {
  const double hx = newMapHalfX(m), hz = newMapHalfZ(m);  // (2.6 lane x)
  Json j = Json::makeObject();
  j.set("version", 2);
  j.set("base", "empty");
  Json meta = Json::makeObject();
  meta.set("name", m.name);
  meta.set("generated", m.created);
  meta.set("patched", "");
  meta.set("minX", m.cx - hx);
  meta.set("maxX", m.cx + hx);
  meta.set("minZ", m.cz - hz);
  meta.set("maxZ", m.cz + hz);
  meta.set("tileSize", TILE);
  meta.set("originE", 0);
  meta.set("originN", 0);
  meta.set("attribution", Json::makeArray());
  j.set("meta", std::move(meta));
  Json spawns = Json::makeArray();
  Json start = Json::makeObject();
  start.set("name", m.name);
  start.set("x", m.startX);
  start.set("z", m.startZ);
  start.set("yaw", m.startYaw);
  start.set("kind", "street");
  spawns.push(std::move(start));
  j.set("spawns", std::move(spawns));
  j.set("places", Json::makeArray());
  const auto bits = [](const std::vector<std::pair<int, int>>& squares) {
    const GridBits g = GridSet::of(squares).toJSON();
    Json o = Json::makeObject();
    o.set("x0", g.x0);
    o.set("z0", g.z0);
    o.set("w", g.w);
    o.set("h", g.h);
    o.set("bits", g.bits);
    return o;
  };
  j.set("tiles", bits(newMapTiles(m)));
  j.set("chunks", bits(newMapChunks(m)));
  j.set("nodes", 0);
  j.set("edges", 0);
  return j;
}

/**
 * Synthesize one 500 m `FSB1` v2 tile (`hgt` 101x101 u16 @ 4 cm + `cov` 250x250 u8).
 * Quantizes every sample against global sea-level steps (`std::floor(lo / TERRAIN_SCALE)`)
 * so shared border vertices between neighboring tiles decode to identical metre heights.
 */
Bytes newMapTile(const NewMapSpec& m, int ix, int iz) {
  TileHeader h;
  h.v = 2;
  h.ix = ix;
  h.iz = iz;
  h.size = TILE;
  h.cx = gridStart(ix, TILE) + TILE / 2;
  h.cz = gridStart(iz, TILE) + TILE / 2;
  h.terrainN = TERRAIN_N;
  h.terrainScale = TERRAIN_SCALE;
  h.coverN = COVER_N;
  h.clr = 1;
  const double step = TILE / (TERRAIN_N - 1);
  std::vector<double> raw(static_cast<size_t>(TERRAIN_N) * TERRAIN_N);
  double lo = 1e9, hi = -1e9;
  for (int j = 0; j < TERRAIN_N; j++)
    for (int i = 0; i < TERRAIN_N; i++) {
      const double v = newMapGround(m, h.cx - TILE / 2 + i * step, h.cz - TILE / 2 + j * step);
      raw[static_cast<size_t>(j) * TERRAIN_N + i] = v;
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
  // (in whole steps from sea level, as the map's build does: a point has the same height in the tile beside it)
  const double minSteps = std::floor(lo / TERRAIN_SCALE);
  h.terrainMin = std::round(minSteps * TERRAIN_SCALE * 100) / 100;
  h.yBase = std::round((lo + hi) / 2);
  std::vector<uint16_t> hgt(raw.size());
  for (size_t k = 0; k < raw.size(); k++) hgt[k] = static_cast<uint16_t>(std::clamp(std::round(raw[k] / TERRAIN_SCALE) - minSteps, 0.0, 65535.0));
  std::vector<uint8_t> cov(static_cast<size_t>(COVER_N) * COVER_N, static_cast<uint8_t>(newMapCover(m)));
  SectionList sections;
  sections.emplace_back("hgt", SectionArray(std::move(hgt)));
  sections.emplace_back("cov", SectionArray(std::move(cov)));
  return packTile(h, sections);
}

/**
 * Synthesize the `FarGround` coarse horizon grid (`FAR_CELL` spacing, `0.05 m` vertical step)
 * spanning the playable rectangle plus an `NEW_MAP_FAR` (8 km) surrounding skirt that rises
 * smoothly into distant forested/farmland hills (up to `+90 m`) toward the horizon.
 */
FarGround newMapFar(const NewMapSpec& m) {
  // (2.6 lane x: round the box, wherever it lies)
  const double hx = newMapHalfX(m), hz = newMapHalfZ(m);
  FarGround f;
  f.cell = static_cast<int>(FAR_CELL);
  f.minX = static_cast<int>(std::floor((m.cx - hx - NEW_MAP_FAR) / FAR_CELL) * FAR_CELL);
  f.minZ = static_cast<int>(std::floor((m.cz - hz - NEW_MAP_FAR) / FAR_CELL) * FAR_CELL);
  f.w = static_cast<int>(std::ceil((m.cx + hx + NEW_MAP_FAR - f.minX) / FAR_CELL)) + 1;
  f.h = static_cast<int>(std::ceil((m.cz + hz + NEW_MAP_FAR - f.minZ) / FAR_CELL)) + 1;
  f.base = NEW_MAP_GROUND - NEW_MAP_HILLS - 20;
  f.step = 0.05;
  f.heights.resize(static_cast<size_t>(f.w) * static_cast<size_t>(f.h));
  f.cover.resize(f.heights.size());
  const int own = newMapCover(m);
  const auto smooth = [](double e0, double e1, double v) {
    const double t = std::clamp((v - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3 - 2 * t);
  };
  for (int j = 0; j < f.h; j++)
    for (int i = 0; i < f.w; i++) {
      const double x = f.minX + i * f.cell, z = f.minZ + j * f.cell;
      // how far beyond the square's edge (0 inside it)
      const double out = std::max({0.0, std::abs(x - m.cx) - hx, std::abs(z - m.cz) - hz});
      double y = newMapGround(m, x, z);
      if (out > 0) {
        // hills that rise slowly towards the horizon, higher and lower along it – and smaller ones nearer
        const double swell = (noise(x, z, 2200, m.seed + 7) + 1) / 2;
        y += smooth(0, 6000, out) * NEW_MAP_FAR_HILLS * (0.35 + 0.65 * swell) + smooth(0, 1200, out) * noise(x, z, 650, m.seed + 8) * 14;
      }
      const size_t k = static_cast<size_t>(j) * static_cast<size_t>(f.w) + static_cast<size_t>(i);
      f.heights[k] = static_cast<uint16_t>(std::clamp(std::round((y - f.base) / f.step), 0.0, static_cast<double>(FAR_NONE - 1)));
      // the map's own cover in it and near it; further out woods on the hills, fields and meadows between
      int cover = own;
      if (out > 300) {
        const double wood = noise(x, z, 1100, m.seed + 9) + smooth(1500, 6000, out) * 0.35;
        cover = wood > 0.3 ? COVER_FOREST : noise(x, z, 500, m.seed + 10) > 0 ? COVER_FARMLAND : COVER_MEADOW;
      }
      f.cover[k] = static_cast<uint8_t>(cover);
    }
  return f;
}

Bytes newMapEmptyChunk() {
  static const std::string text = "{\"v\":1,\"nodes\":[],\"edges\":[],\"signals\":[]}";
  return Bytes(text.begin(), text.end());
}

Bytes newMapEmptyNet() {
  NetData none;
  none.first = {0};
  none.polyFirst = {0};
  return packNet(none);
}

std::shared_ptr<MapFiles> newMapFiles(const NewMapSpec& m) { return std::make_shared<NewMapFiles>(m); }

Task<plat::Response> newMapTileFetch(NewMapSpec m, std::string url) {
  const size_t at = url.rfind("tiles/");
  const size_t dot = url.find(".fsb", at == std::string::npos ? 0 : at);
  if (at == std::string::npos || dot == std::string::npos) co_return co_await plat::fetch(std::move(url));
  plat::Response res;
  int ix = 0, iz = 0;
  if (std::sscanf(url.c_str() + at + 6, "%d_%d", &ix, &iz) == 2)
    for (const auto& [tx, tz] : newMapTiles(m))
      if (tx == ix && tz == iz) {
        res.status = 200;
        res.contentType = "application/octet-stream";
        res.body = newMapTile(m, ix, iz);
        co_return res;
      }
  // (a tile outside the square: not there)
  res.status = 404;
  co_return res;
}

// --- the device's list ---

std::vector<NewMapSpec> listNewMaps() {
  std::vector<NewMapSpec> out;
  const std::optional<std::string> text = plat::localStorage().getItem(NEW_MAPS_KEY);
  Json j;
  if (!text || !Json::parse(*text, j) || !j.isArray()) return out;
  for (const Json& e : j.array) {
    NewMapSpec m;
    if (newMapFromJson(e, m)) out.push_back(std::move(m));
  }
  return out;
}

std::optional<NewMapSpec> newMapById(const std::string& id) {
  for (NewMapSpec& m : listNewMaps())
    if (m.id == id) return std::move(m);
  return std::nullopt;
}

namespace {
bool saveList(const std::vector<NewMapSpec>& list) {
  Json j = Json::makeArray();
  for (const NewMapSpec& m : list) j.push(newMapJson(m));
  return plat::localStorage().setItem(NEW_MAPS_KEY, j.stringify());
}
}  // namespace

bool saveNewMap(const NewMapSpec& m) {
  std::vector<NewMapSpec> list = listNewMaps();
  bool replaced = false;
  for (NewMapSpec& e : list)
    if (e.id == m.id) {
      e = m;
      replaced = true;
    }
  // (the newest first)
  if (!replaced) list.insert(list.begin(), m);
  return saveList(list);
}

void removeNewMap(const std::string& id) {
  std::vector<NewMapSpec> list = listNewMaps();
  std::erase_if(list, [&](const NewMapSpec& m) { return m.id == id; });
  saveList(list);
  if (activeNewMap() == id) setActiveNewMap("");
}

std::string activeNewMap() {
  const std::string id = plat::localStorage().getItem(NEW_MAP_ACTIVE_KEY).value_or("");
  return id.empty() || !newMapById(id) ? "" : id;
}

void setActiveNewMap(const std::string& id) {
  if (id.empty()) plat::localStorage().removeItem(NEW_MAP_ACTIVE_KEY);
  else plat::localStorage().setItem(NEW_MAP_ACTIVE_KEY, id);
}

void setEditAfterLoad(bool on) {
  if (on) plat::localStorage().setItem(NEW_MAP_EDIT_KEY, "1");
  else plat::localStorage().removeItem(NEW_MAP_EDIT_KEY);
}

bool takeEditAfterLoad() {
  const bool on = plat::localStorage().getItem(NEW_MAP_EDIT_KEY).value_or("") == "1";
  if (on) plat::localStorage().removeItem(NEW_MAP_EDIT_KEY);
  return on;
}

}  // namespace fs
