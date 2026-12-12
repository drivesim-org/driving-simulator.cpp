// SPDX-License-Identifier: AGPL-3.0-only
#include "world/macroworld.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>

namespace fs {

namespace {

std::string normalizeBaseUrl(std::string url) {
  if (url.empty()) return std::string(MAP_ASSETS_HF_URL);
  if (url.back() != '/') url.push_back('/');
  return url;
}

inline void writeU16LE(Bytes& out, uint16_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

inline void writeU32LE(Bytes& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

inline uint16_t readU16LE(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readU32LE(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t zigZagEncode(int32_t v) {
  return (static_cast<uint64_t>(static_cast<int64_t>(v)) << 1) ^ static_cast<uint64_t>(static_cast<int64_t>(v) >> 63);
}

inline int32_t zigZagDecode(uint64_t u) {
  return static_cast<int32_t>((u >> 1) ^ (~(u & 1u) + 1u));
}

}  // namespace

std::string macroCellKey(int mx, int mz) {
  return std::to_string(mx) + "_" + std::to_string(mz);
}

bool parseTileKey(std::string_view key, int& ix, int& iz) {
  const size_t sep = key.find('_');
  if (sep == std::string_view::npos || sep == 0 || sep + 1 >= key.size()) return false;
  int x = 0, z = 0;
  const auto r1 = std::from_chars(key.data(), key.data() + sep, x);
  if (r1.ec != std::errc{} || r1.ptr != key.data() + sep) return false;
  const auto r2 = std::from_chars(key.data() + sep + 1, key.data() + key.size(), z);
  if (r2.ec != std::errc{} || r2.ptr != key.data() + key.size()) return false;
  ix = x;
  iz = z;
  return true;
}

int64_t macroGlobalId(int mx, int mz, uint32_t localId) {
  const int bx = mx + MACRO_ID_BIAS;
  const int bz = mz + MACRO_ID_BIAS;
  if (bx >= 0 && bx < MACRO_ID_STRIDE && bz >= 0 && bz < MACRO_ID_STRIDE && localId <= MACRO_LOCAL_MASK) {
    const uint64_t cellSlot = static_cast<uint64_t>(bz) * static_cast<uint64_t>(MACRO_ID_STRIDE) + static_cast<uint64_t>(bx);
    return static_cast<int64_t>((cellSlot << MACRO_LOCAL_SHIFT) | static_cast<uint64_t>(localId));
  }
  // Extended fallback outside the primary 8,192 x 8,192 km frame: guaranteed disjoint from [0 .. 2^34).
  constexpr uint64_t PRIMARY_LIMIT = uint64_t{MACRO_ID_STRIDE * MACRO_ID_STRIDE} << MACRO_LOCAL_SHIFT;
  const uint64_t zx = zigZagEncode(mx) & 0xFFFFu;
  const uint64_t zz = zigZagEncode(mz) & 0xFFFFu;
  return static_cast<int64_t>(PRIMARY_LIMIT + ((zz << 32) | (zx << 16) | static_cast<uint64_t>(localId & MACRO_LOCAL_MASK)));
}

bool decodeMacroGlobalId(int64_t globalId, int& mx, int& mz, uint32_t& localId) {
  if (globalId < 0) return false;
  const uint64_t u = static_cast<uint64_t>(globalId);
  constexpr uint64_t PRIMARY_LIMIT = uint64_t{MACRO_ID_STRIDE * MACRO_ID_STRIDE} << MACRO_LOCAL_SHIFT;
  if (u < PRIMARY_LIMIT) {
    localId = static_cast<uint32_t>(u & MACRO_LOCAL_MASK);
    const uint64_t cellSlot = u >> MACRO_LOCAL_SHIFT;
    mx = static_cast<int>(cellSlot % static_cast<uint64_t>(MACRO_ID_STRIDE)) - MACRO_ID_BIAS;
    mz = static_cast<int>(cellSlot / static_cast<uint64_t>(MACRO_ID_STRIDE)) - MACRO_ID_BIAS;
    return true;
  }
  const uint64_t ext = u - PRIMARY_LIMIT;
  localId = static_cast<uint32_t>(ext & MACRO_LOCAL_MASK);
  mx = zigZagDecode((ext >> 16) & 0xFFFFu);
  mz = zigZagDecode((ext >> 32) & 0xFFFFu);
  return true;
}

std::optional<MacroWorldManifest> parseMacroWorldManifest(const Json& json) {
  if (!json.isObject()) return std::nullopt;
  const Json& cellsJson = json.at("cells");
  const Json& shardsJson = json.at("shards");
  if (!cellsJson.isObject() && !shardsJson.isArray()) return std::nullopt;

  const auto numOr = [](const Json& j, double fallback) -> double { return j.isNumber() ? j.number : fallback; };
  const auto strOr = [](const Json& j, const char* fallback) -> std::string { return j.isString() ? j.str : std::string(fallback); };
  const auto boolOr = [](const Json& j, bool fallback) -> bool { return j.isBool() ? j.boolean : fallback; };

  auto parseGridBitsObj = [&](const Json& obj, GridSet& out) -> bool {
    if (!obj.isObject()) return false;
    GridBits bits;
    bits.x0 = static_cast<int>(numOr(obj.at("x0"), 0.0));
    bits.z0 = static_cast<int>(numOr(obj.at("z0"), 0.0));
    bits.w = static_cast<int>(numOr(obj.at("w"), 0.0));
    bits.h = static_cast<int>(numOr(obj.at("h"), 0.0));
    bits.bits = obj.at("bits").asStr();
    if (bits.w < 0 || bits.h < 0) return false;
    out = GridSet::from(bits);
    return true;
  };

  MacroWorldManifest m;
  if (cellsJson.isObject()) {
    if (!parseGridBitsObj(cellsJson, m.cells)) return std::nullopt;
  }

  m.version = static_cast<int>(numOr(json.at("version"), 1.0));
  m.name = json.at("name").asStr();
  const std::string projStr = json.at("projection").asStr();
  m.projection = projStr.empty() ? std::string("utm32n") : std::string(projectionName(parseProjection(projStr)));
  const std::string defCountry = json.at("defaultCountry").asStr();
  if (!defCountry.empty()) m.defaultCountry = defCountry;
  m.baseUrl = normalizeBaseUrl(json.at("baseUrl").asStr());
  const std::string idxName = json.at("tileIndex").asStr();
  if (!idxName.empty()) m.tileIndex = idxName;
  const std::string bb = json.at("backbone").asStr();
  if (!bb.empty()) m.backbone = bb;

  if (shardsJson.isArray()) {
    std::vector<std::pair<int, int>> unionCells;
    if (m.cells.w > 0 && m.cells.h > 0) {
      for (int mz = m.cells.z0; mz < m.cells.z0 + m.cells.h; mz++) {
        for (int mx = m.cells.x0; mx < m.cells.x0 + m.cells.w; mx++) {
          if (m.cells.has(mx, mz)) unionCells.emplace_back(mx, mz);
        }
      }
    }
    const bool buildUnion = !cellsJson.isObject();
    for (const Json& sj : shardsJson.array) {
      if (!sj.isObject()) continue;
      MacroShard sh;
      sh.id = sj.at("id").asStr();
      const std::string sb = sj.at("baseUrl").asStr();
      sh.baseUrl = sb.empty() ? m.baseUrl : normalizeBaseUrl(sb);
      sh.country = sj.at("country").asStr();
      const Json& sc = sj.at("cells");
      if (sc.isObject()) {
        if (!parseGridBitsObj(sc, sh.cells)) return std::nullopt;
        if (buildUnion) {
          for (int mz = sh.cells.z0; mz < sh.cells.z0 + sh.cells.h; mz++) {
            for (int mx = sh.cells.x0; mx < sh.cells.x0 + sh.cells.w; mx++) {
              if (sh.cells.has(mx, mz)) unionCells.emplace_back(mx, mz);
            }
          }
        }
      }
      const Json& bnd = sj.at("bounds");
      if (bnd.isArray() && bnd.array.size() == 4) {
        sh.hasBounds = true;
        sh.minMx = static_cast<int>(numOr(bnd.array[0], 0.0));
        sh.minMz = static_cast<int>(numOr(bnd.array[1], 0.0));
        sh.maxMx = static_cast<int>(numOr(bnd.array[2], 0.0));
        sh.maxMz = static_cast<int>(numOr(bnd.array[3], 0.0));
      }
      if (!sh.baseUrl.empty()) m.shards.push_back(std::move(sh));
    }
    if (buildUnion && !unionCells.empty()) {
      m.cells = GridSet::of(unionCells);
    }
  }

  const Json& countriesJ = json.at("countries");
  if (countriesJ.isObject()) {
    for (const auto& [cellKey, val] : countriesJ.object) {
      if (val.isString() && !val.str.empty()) {
        m.cellCountries[cellKey] = val.str;
      }
    }
  }

  const Json& metaJ = json.at("meta");
  if (metaJ.isObject()) {
    m.meta.name = metaJ.at("name").asStr();
    m.meta.generated = metaJ.at("generated").asStr();
    m.meta.minX = numOr(metaJ.at("minX"), 0.0);
    m.meta.maxX = numOr(metaJ.at("maxX"), 0.0);
    m.meta.minZ = numOr(metaJ.at("minZ"), 0.0);
    m.meta.maxZ = numOr(metaJ.at("maxZ"), 0.0);
    m.meta.tileSize = numOr(metaJ.at("tileSize"), TILE);
    m.meta.originE = numOr(metaJ.at("originE"), 528000.0);
    m.meta.originN = numOr(metaJ.at("originN"), 5678000.0);
  }

  const Json& placesJ = json.at("majorPlaces").isArray() ? json.at("majorPlaces") : json.at("places");
  if (placesJ.isArray()) {
    for (const Json& p : placesJ.array) {
      if (!p.isObject()) continue;
      PlaceJson pj;
      pj.name = p.at("name").asStr();
      if (pj.name.empty()) continue;
      pj.x = numOr(p.at("x"), 0.0);
      pj.z = numOr(p.at("z"), 0.0);
      pj.kind = p.at("kind").asStr();
      m.majorPlaces.push_back(std::move(pj));
    }
  }

  const Json& spawnsJ = json.at("spawns");
  if (spawnsJ.isArray()) {
    for (const Json& s : spawnsJ.array) {
      if (!s.isObject()) continue;
      SpawnJson sj;
      sj.name = s.at("name").asStr();
      sj.x = numOr(s.at("x"), 0.0);
      sj.z = numOr(s.at("z"), 0.0);
      sj.yaw = numOr(s.at("yaw"), 0.0);
      sj.kind = strOr(s.at("kind"), "street");
      sj.rough = boolOr(s.at("rough"), false);
      sj.g = s.at("g").asStr();
      m.spawns.push_back(std::move(sj));
    }
  }

  return m;
}

std::optional<MacroWorldManifest> parseMacroWorldManifestText(std::string_view text) {
  Json doc;
  if (!Json::parse(text, doc)) return std::nullopt;
  return parseMacroWorldManifest(doc);
}

const MacroTileRecord* MacroTileIndex::find(uint16_t localIdx) const {
  auto it = std::lower_bound(records.begin(), records.end(), localIdx,
                             [](const MacroTileRecord& r, uint16_t k) { return r.localIdx < k; });
  if (it != records.end() && it->localIdx == localIdx) return &*it;
  return nullptr;
}

const MacroTileRecord* MacroTileIndex::findLocal(int tx, int tz) const {
  if (tx < 0 || tx >= MACRO_TILES || tz < 0 || tz >= MACRO_TILES) return nullptr;
  return find(static_cast<uint16_t>(tz * MACRO_TILES + tx));
}

Bytes encodeMacroTileIndex(const std::vector<MacroTileRecord>& input) {
  std::vector<MacroTileRecord> sorted;
  sorted.reserve(input.size());
  for (const MacroTileRecord& r : input) {
    if (r.localIdx < static_cast<uint16_t>(MACRO_TILES * MACRO_TILES)) sorted.push_back(r);
  }
  std::stable_sort(sorted.begin(), sorted.end(),
                   [](const MacroTileRecord& a, const MacroTileRecord& b) { return a.localIdx < b.localIdx; });
  // Deduplicate keeping the last record for any duplicate localIdx.
  if (sorted.size() > 1) {
    size_t write = 0;
    for (size_t read = 0; read < sorted.size(); read++) {
      if (read + 1 < sorted.size() && sorted[read].localIdx == sorted[read + 1].localIdx) continue;
      sorted[write++] = sorted[read];
    }
    sorted.resize(write);
  }
  const uint16_t count = static_cast<uint16_t>(std::min<size_t>(sorted.size(), 65535u));
  Bytes out;
  out.reserve(8 + static_cast<size_t>(count) * 10u);
  out.push_back('M');
  out.push_back('T');
  out.push_back('I');
  out.push_back('1');
  writeU16LE(out, count);
  writeU16LE(out, 0u);
  for (size_t i = 0; i < count; i++) {
    writeU16LE(out, sorted[i].localIdx);
    writeU32LE(out, sorted[i].offset);
    writeU32LE(out, sorted[i].size);
  }
  return out;
}

std::optional<MacroTileIndex> decodeMacroTileIndex(const Bytes& bytes) {
  if (bytes.size() < 8) return std::nullopt;
  if (bytes[0] != 'M' || bytes[1] != 'T' || bytes[2] != 'I' || bytes[3] != '1') return std::nullopt;
  const uint16_t count = readU16LE(bytes.data() + 4);
  const size_t expected = 8u + static_cast<size_t>(count) * 10u;
  if (bytes.size() < expected) return std::nullopt;

  MacroTileIndex idx;
  idx.records.resize(count);
  bool needSort = false;
  for (size_t i = 0; i < count; i++) {
    const uint8_t* p = bytes.data() + 8u + i * 10u;
    MacroTileRecord r;
    r.localIdx = readU16LE(p);
    r.offset = readU32LE(p + 2);
    r.size = readU32LE(p + 6);
    if (r.localIdx >= static_cast<uint16_t>(MACRO_TILES * MACRO_TILES)) return std::nullopt;
    if (i > 0 && r.localIdx < idx.records[i - 1].localIdx) needSort = true;
    idx.records[i] = r;
  }
  if (needSort) {
    std::sort(idx.records.begin(), idx.records.end(),
              [](const MacroTileRecord& a, const MacroTileRecord& b) { return a.localIdx < b.localIdx; });
  }
  return idx;
}

MacroWorldManager::MacroWorldManager(MacroWorldManifest manifest) : manifest_(std::move(manifest)) {
  manifest_.baseUrl = normalizeBaseUrl(std::move(manifest_.baseUrl));
  for (MacroShard& sh : manifest_.shards) {
    sh.baseUrl = sh.baseUrl.empty() ? manifest_.baseUrl : normalizeBaseUrl(std::move(sh.baseUrl));
  }
}

MacroWorldManager::~MacroWorldManager() { *alive_ = false; }

const MacroShard* MacroWorldManager::shardForCell(int mx, int mz) const {
  for (const MacroShard& sh : manifest_.shards) {
    if (sh.contains(mx, mz)) return &sh;
  }
  return nullptr;
}

const std::string& MacroWorldManager::baseUrlForCell(int mx, int mz) const {
  if (const MacroShard* sh = shardForCell(mx, mz); sh && !sh->baseUrl.empty()) {
    return sh->baseUrl;
  }
  return manifest_.baseUrl;
}

std::string MacroWorldManager::countryOfCell(int mx, int mz) const {
  if (const auto it = manifest_.cellCountries.find(macroCellKey(mx, mz)); it != manifest_.cellCountries.end() && !it->second.empty()) {
    return it->second;
  }
  if (const MacroShard* sh = shardForCell(mx, mz); sh && !sh->country.empty()) {
    return sh->country;
  }
  return manifest_.defaultCountry.empty() ? std::string("DE") : manifest_.defaultCountry;
}

std::string MacroWorldManager::countryAt(double x, double z) const {
  return countryOfCell(macroIndex(x), macroIndex(z));
}

std::string MacroWorldManager::cellPrefix(int mx, int mz) const {
  return baseUrlForCell(mx, mz) + "m/" + macroCellKey(mx, mz) + "/";
}

std::string MacroWorldManager::tileIndexUrl(int mx, int mz) const {
  return cellPrefix(mx, mz) + (manifest_.tileIndex.empty() ? std::string("tiles.idx") : manifest_.tileIndex);
}

std::string MacroWorldManager::tileTarUrl(int mx, int mz) const {
  return cellPrefix(mx, mz) + "tiles.tar";
}

std::string MacroWorldManager::farUrl(int mx, int mz) const {
  return cellPrefix(mx, mz) + "far.bin.gz";
}

std::string MacroWorldManager::chunkUrl(int cx, int cz) const {
  const auto [mx, mz] = macroOfChunk(cx, cz);
  return cellPrefix(mx, mz) + "w/" + std::to_string(cx) + "_" + std::to_string(cz) + ".json.gz";
}

std::string MacroWorldManager::metaUrl(int mx, int mz) const {
  return cellPrefix(mx, mz) + "meta.json";
}

std::string MacroWorldManager::backboneUrl() const {
  return manifest_.baseUrl + manifest_.backbone;
}

Task<plat::Response> MacroWorldManager::doFetch(plat::Request req) {
  if (fetch) co_return co_await fetch(std::move(req));
  co_return co_await plat::fetch(std::move(req));
}

Task<plat::Response> MacroWorldManager::fetchRaw(plat::Request req) {
  co_return co_await doFetch(std::move(req));
}

Task<std::optional<Bytes>> MacroWorldManager::fetchBackboneBytes() {
  if (manifest_.backbone.empty()) co_return std::nullopt;
  plat::Request req;
  req.url = backboneUrl();
  plat::Response res = co_await doFetch(std::move(req));
  if (!res.ok()) co_return std::nullopt;
  bytesFetched += static_cast<double>(res.body.size());
  if (plat::isGzip(res.body)) co_return plat::gunzip(res.body);
  co_return std::move(res.body);
}

void MacroWorldManager::touchCell(CellState& st) {
  st.lastTouch = ++lruClock_;
}

size_t MacroWorldManager::cellIndexBytes() const {
  size_t total = 0;
  for (const auto& [k, c] : cells_) {
    total += sizeof(CellState) + k.capacity() + c.index.records.capacity() * sizeof(MacroTileRecord);
  }
  return total;
}

void MacroWorldManager::pruneCache() {
  const size_t idxBytes = cellIndexBytes();
  const size_t tileBudget = maxCacheBytes > idxBytes ? (maxCacheBytes - idxBytes) : 0u;
  while (cachedTileBytes_ > tileBudget && !tileCacheLru_.empty()) {
    const auto& victim = tileCacheLru_.back();
    cachedTileBytes_ -= victim.data.size();
    tileCacheMap_.erase(victim.key);
    tileCacheLru_.pop_back();
    evictedTiles++;
  }
}

void MacroWorldManager::clearCache() {
  tileCacheMap_.clear();
  tileCacheLru_.clear();
  cachedTileBytes_ = 0;
}

void MacroWorldManager::cacheTileInsert(const std::string& tileKey, const Bytes& data) {
  if (maxCacheBytes == 0 || data.empty()) return;
  auto existing = tileCacheMap_.find(tileKey);
  if (existing != tileCacheMap_.end()) {
    cachedTileBytes_ -= existing->second->data.size();
    tileCacheLru_.erase(existing->second);
    tileCacheMap_.erase(existing);
  }
  const size_t idxBytes = cellIndexBytes();
  if (data.size() + idxBytes > maxCacheBytes) {
    pruneCache();
    return;
  }
  tileCacheLru_.push_front(CachedTile{tileKey, data});
  tileCacheMap_[tileKey] = tileCacheLru_.begin();
  cachedTileBytes_ += data.size();
  pruneCache();
}

void MacroWorldManager::enforceCellCap(int protectMx, int protectMz, bool hasProtect) {
  const size_t minWindow = static_cast<size_t>((2 * std::max(0, loadRadius) + 1) * (2 * std::max(0, loadRadius) + 1));
  const size_t cap = std::max(maxActiveCells, minWindow);
  while (cells_.size() > cap) {
    auto victim = cells_.end();
    uint64_t oldestTouch = std::numeric_limits<uint64_t>::max();
    for (auto it = cells_.begin(); it != cells_.end(); ++it) {
      if (hasProtect) {
        const int d = std::max(std::abs(it->second.mx - protectMx), std::abs(it->second.mz - protectMz));
        if (d <= loadRadius) continue;
      }
      if (it->second.lastTouch < oldestTouch) {
        oldestTouch = it->second.lastTouch;
        victim = it;
      }
    }
    if (victim == cells_.end()) break;
    cells_.erase(victim);
    evictedCells++;
  }
  pruneCache();
}

void MacroWorldManager::clearOfflineFailures() {
  for (auto it = cells_.begin(); it != cells_.end();) {
    if (it->second.status == CellState::Status::Offline) {
      it = cells_.erase(it);
    } else {
      ++it;
    }
  }
}

Task<bool> MacroWorldManager::loadCellIndex(int mx, int mz, std::string key) {
  const std::shared_ptr<bool> alive = alive_;
  plat::Request req;
  req.url = tileIndexUrl(mx, mz);
  plat::Response res = co_await doFetch(std::move(req));
  if (!*alive) co_return false;
  // Transparently fall back between tiles.mti and tiles.idx only when the primary returns HTTP 404.
  if (!res.ok() && res.status == 404) {
    const std::string primary = manifest_.tileIndex.empty() ? std::string("tiles.idx") : manifest_.tileIndex;
    const std::string alt = (primary == "tiles.mti") ? std::string("tiles.idx") : std::string("tiles.mti");
    plat::Request altReq;
    altReq.url = cellPrefix(mx, mz) + alt;
    plat::Response altRes = co_await doFetch(std::move(altReq));
    if (!*alive) co_return false;
    if (altRes.ok() || altRes.status != 404) res = std::move(altRes);
  }
  auto it = cells_.find(key);
  if (it == cells_.end()) co_return false;  // cell was evicted while in flight
  if (it->second.status == CellState::Status::Ready) co_return true;
  if (!res.ok()) {
    if (res.status == 404 || res.status == 410) {
      it->second.status = CellState::Status::Missing;
    } else {
      // Transient offline / network / 5xx error: keep recoverable with exponential backoff.
      it->second.status = CellState::Status::Offline;
      it->second.failCount++;
      const double backoff = std::min(offlineRetryMaxMs, offlineRetryBaseMs * std::pow(2.0, std::min(6, it->second.failCount - 1)));
      it->second.retryAfterMs = plat::nowMs() + backoff;
    }
    co_return false;
  }
  bytesFetched += static_cast<double>(res.body.size());
  Bytes payload = plat::isGzip(res.body) ? plat::gunzip(res.body) : std::move(res.body);
  std::optional<MacroTileIndex> decoded = decodeMacroTileIndex(payload);
  if (!decoded) {
    it->second.status = CellState::Status::Missing;
    co_return false;
  }
  it->second.index = std::move(*decoded);
  it->second.status = CellState::Status::Ready;
  it->second.failCount = 0;
  it->second.retryAfterMs = 0.0;
  touchCell(it->second);
  pruneCache();
  co_return true;
}

void MacroWorldManager::update(double camX, double camZ) {
  update(camX, camZ, 0.0, 0.0);
}

void MacroWorldManager::update(double camX, double camZ, double velX, double velZ) {
  const int camMx = macroIndex(camX);
  const int camMz = macroIndex(camZ);
  if (camMx == std::numeric_limits<int>::min() || camMz == std::numeric_limits<int>::min()) return;

  // Compute velocity lookahead target cell when driving fast (>= 25 m/s = 90 km/h, e.g. 200 km/h Autobahn).
  const double speed = std::isfinite(velX) && std::isfinite(velZ) ? std::hypot(velX, velZ) : 0.0;
  int leadMx = camMx;
  int leadMz = camMz;
  bool hasLead = false;
  if (speed >= 25.0) {
    // Project up to 360 s ahead (~20 km at 200 km/h), clamped to <= 2 macro-cells from camera.
    const double leadDist = std::min(MACRO_SIZE * 1.5, speed * 360.0);
    const double ux = velX / speed;
    const double uz = velZ / speed;
    leadMx = std::clamp(macroIndex(camX + ux * leadDist), camMx - 2, camMx + 2);
    leadMz = std::clamp(macroIndex(camZ + uz * leadDist), camMz - 2, camMz + 2);
    hasLead = (leadMx != camMx || leadMz != camMz);
  }

  const int evict = std::max(loadRadius, evictRadius);
  for (auto it = cells_.begin(); it != cells_.end();) {
    const int dCam = std::max(std::abs(it->second.mx - camMx), std::abs(it->second.mz - camMz));
    const int dLead = hasLead ? std::max(std::abs(it->second.mx - leadMx), std::abs(it->second.mz - leadMz)) : dCam;
    if (dCam > evict && dLead > loadRadius) {
      it = cells_.erase(it);
      evictedCells++;
    } else {
      ++it;
    }
  }

  const double nowMs = plat::nowMs();
  const auto requestCell = [&](int mx, int mz) {
    if (!manifest_.cells.has(mx, mz)) return;
    const std::string key = macroCellKey(mx, mz);
    auto it = cells_.find(key);
    if (it != cells_.end()) {
      touchCell(it->second);
      if (it->second.status == CellState::Status::Offline && nowMs >= it->second.retryAfterMs) {
        it->second.status = CellState::Status::Loading;
        it->second.loadTask = loadCellIndex(mx, mz, key);
        it->second.loadTask.detach();
      }
      return;
    }
    CellState st;
    st.mx = mx;
    st.mz = mz;
    st.status = CellState::Status::Loading;
    touchCell(st);
    auto [inserted, ok] = cells_.emplace(key, std::move(st));
    inserted->second.loadTask = loadCellIndex(mx, mz, key);
    inserted->second.loadTask.detach();
  };

  for (int dz = -loadRadius; dz <= loadRadius; dz++) {
    for (int dx = -loadRadius; dx <= loadRadius; dx++) {
      requestCell(camMx + dx, camMz + dz);
    }
  }
  if (hasLead) {
    // Prefetch 1-cell corridor around velocity lookahead point so border crossings never stall.
    for (int dz = -1; dz <= 1; dz++) {
      for (int dx = -1; dx <= 1; dx++) {
        requestCell(leadMx + dx, leadMz + dz);
      }
    }
  }

  enforceCellCap(camMx, camMz, true);
}

Task<bool> MacroWorldManager::ensureCell(int mx, int mz) {
  if (!manifest_.cells.has(mx, mz)) co_return false;
  const std::string key = macroCellKey(mx, mz);
  auto it = cells_.find(key);
  if (it != cells_.end()) {
    touchCell(it->second);
    if (it->second.status == CellState::Status::Ready) co_return true;
    if (it->second.status == CellState::Status::Missing) co_return false;
    if (it->second.status == CellState::Status::Offline) {
      if (plat::nowMs() < it->second.retryAfterMs) co_return false;
      it->second.status = CellState::Status::Loading;
    } else if (it->second.loadTask.valid()) {
      const Task<bool> inflight = it->second.loadTask;
      co_return co_await inflight;
    }
  } else {
    CellState st;
    st.mx = mx;
    st.mz = mz;
    st.status = CellState::Status::Loading;
    touchCell(st);
    auto [inserted, ok] = cells_.emplace(key, std::move(st));
    it = inserted;
    enforceCellCap(mx, mz, true);
    it = cells_.find(key);
    if (it == cells_.end()) co_return false;
  }
  it->second.loadTask = loadCellIndex(mx, mz, key);
  const Task<bool> task = it->second.loadTask;
  co_return co_await task;
}

bool MacroWorldManager::isCellActive(int mx, int mz) const {
  return cells_.count(macroCellKey(mx, mz)) > 0;
}

bool MacroWorldManager::isCellReady(int mx, int mz) const {
  auto it = cells_.find(macroCellKey(mx, mz));
  return it != cells_.end() && it->second.status == CellState::Status::Ready;
}

bool MacroWorldManager::isCellMissing(int mx, int mz) const {
  auto it = cells_.find(macroCellKey(mx, mz));
  return it != cells_.end() && it->second.status == CellState::Status::Missing;
}

bool MacroWorldManager::isCellOffline(int mx, int mz) const {
  auto it = cells_.find(macroCellKey(mx, mz));
  return it != cells_.end() && it->second.status == CellState::Status::Offline;
}

size_t MacroWorldManager::readyCellCount() const {
  size_t n = 0;
  for (const auto& [k, c] : cells_)
    if (c.status == CellState::Status::Ready) n++;
  return n;
}

std::vector<std::pair<int, int>> MacroWorldManager::activeCells() const {
  std::vector<std::pair<int, int>> out;
  out.reserve(cells_.size());
  for (const auto& [k, c] : cells_) out.emplace_back(c.mx, c.mz);
  std::sort(out.begin(), out.end());
  return out;
}

std::optional<MacroWorldManager::TileLocation> MacroWorldManager::locateTile(int ix, int iz) const {
  const auto [mx, mz] = macroOfTile(ix, iz);
  auto it = cells_.find(macroCellKey(mx, mz));
  if (it == cells_.end() || it->second.status != CellState::Status::Ready) return std::nullopt;
  const uint16_t localIdx = macroLocalTileIdx(ix, iz);
  const MacroTileRecord* rec = it->second.index.find(localIdx);
  if (!rec || rec->size == 0) return std::nullopt;

  TileLocation loc;
  loc.mx = mx;
  loc.mz = mz;
  loc.localIdx = localIdx;
  loc.offset = rec->offset;
  loc.size = rec->size;
  loc.tarUrl = tileTarUrl(mx, mz);
  loc.rangeHeader = "bytes=" + std::to_string(rec->offset) + "-" + std::to_string(static_cast<uint64_t>(rec->offset) + rec->size - 1u);
  return loc;
}

std::optional<MacroWorldManager::TileLocation> MacroWorldManager::locateTile(std::string_view tileKey) const {
  int ix = 0, iz = 0;
  if (!parseTileKey(tileKey, ix, iz)) return std::nullopt;
  return locateTile(ix, iz);
}

Task<plat::Response> MacroWorldManager::fetchOfflineOrError(std::string tileKey, int errStatus) {
  const std::shared_ptr<bool> alive = alive_;
  if (offlineFallback) {
    std::optional<Bytes> local = co_await offlineFallback(tileKey);
    if (*alive && local && !local->empty()) {
      offlineFallbacks++;
      cacheTileInsert(tileKey, *local);
      plat::Response fb;
      fb.status = 200;
      fb.body = std::move(*local);
      co_return fb;
    }
  }
  plat::Response fail;
  fail.status = errStatus;
  co_return fail;
}

Task<plat::Response> MacroWorldManager::fetchTile(std::string tileKey) {
  int ix = 0, iz = 0;
  if (!parseTileKey(tileKey, ix, iz)) {
    plat::Response bad;
    bad.status = 404;
    co_return bad;
  }

  // 1. O(1) LRU tile cache hit (instant zero-RTT, works seamlessly even while offline).
  if (auto hit = tileCacheMap_.find(tileKey); hit != tileCacheMap_.end()) {
    tileCacheLru_.splice(tileCacheLru_.begin(), tileCacheLru_, hit->second);
    cacheHits++;
    plat::Response cached;
    cached.status = 200;
    cached.body = hit->second->data;
    co_return cached;
  }
  cacheMisses++;

  const std::shared_ptr<bool> alive = alive_;
  const auto [mx, mz] = macroOfTile(ix, iz);
  bool cellOk = isCellReady(mx, mz);
  if (!cellOk) {
    cellOk = co_await ensureCell(mx, mz);
    if (!*alive) {
      plat::Response gone;
      gone.status = 0;
      co_return gone;
    }
  }

  if (!cellOk) {
    if (isCellOffline(mx, mz)) {
      co_return co_await fetchOfflineOrError(std::move(tileKey), 503);
    }
    plat::Response none;
    none.status = 404;
    co_return none;
  }

  const std::optional<TileLocation> loc = locateTile(ix, iz);
  if (!loc) {
    plat::Response none;
    none.status = 404;
    co_return none;
  }

  plat::Request req;
  req.url = loc->tarUrl;
  req.headers.emplace_back("Range", loc->rangeHeader);
  plat::Response res = co_await doFetch(std::move(req));
  if (!*alive) {
    plat::Response gone;
    gone.status = 0;
    co_return gone;
  }
  if (res.status == 206) {
    res.status = 200;
  } else if (res.status == 200 && res.body.size() > loc->size) {
    const uint64_t end = static_cast<uint64_t>(loc->offset) + loc->size;
    if (res.body.size() >= end) {
      Bytes slice(res.body.begin() + static_cast<ptrdiff_t>(loc->offset),
                  res.body.begin() + static_cast<ptrdiff_t>(end));
      res.body = std::move(slice);
    } else {
      res.status = 0;
    }
  }
  if (res.ok()) {
    bytesFetched += static_cast<double>(res.body.size());
    cacheTileInsert(tileKey, res.body);
    co_return res;
  }
  if (res.status == 0 || res.status >= 500) {
    co_return co_await fetchOfflineOrError(std::move(tileKey), res.status);
  }
  co_return res;
}

}  // namespace fs
