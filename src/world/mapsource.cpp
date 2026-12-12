// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Implementation of `MapSource` (`world/mapsource.h`) and its internal `MacroMapFiles`
 * `MapFiles` adapter.
 *
 * Key transformations:
 * - `buildSyntheticMapJson()` synthesizes a standard `MapIndexJson` from a `MacroWorldManifest`,
 *   expanding each available 16 km macro-cell bit into its `MACRO_CHUNKS x MACRO_CHUNKS` (4x4)
 *   4 km chunk bits so `MapLoader` streams continental road networks with zero special cases.
 * - `openSeamlessWorld()` resolves relative manifest and shard `baseUrl`s against `worldJsonUrl`'s
 *   directory and guards against SPA/CDN HTML error fallbacks (`contentType.find("text/html")`).
 */
#include "world/mapsource.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>
#include <vector>

#include "world/tilefmt.h"
#include "world/worldjson.h"

namespace fs {

namespace {

std::string tileKeyFromUrl(const std::string& url) {
  std::string path = url.substr(0, url.find_first_of("?#"));
  const size_t at = path.rfind("tiles/");
  if (at == std::string::npos) return "";
  const size_t from = at + 6;
  size_t dot = path.find(".fsb", from);
  if (dot == std::string::npos) return "";
  return path.substr(from, dot - from);
}

bool parseChunkPath(const std::string& path, int& cx, int& cz) {
  if (path.rfind("w/", 0) != 0) return false;
  const size_t dot = path.find('.', 2);
  if (dot == std::string::npos || dot <= 2) return false;
  return parseTileKey(std::string_view(path.data() + 2, dot - 2), cx, cz);
}

std::string directoryOfUrl(const std::string& url) {
  const size_t q = url.find_first_of("?#");
  const std::string clean = q == std::string::npos ? url : url.substr(0, q);
  const size_t slash = clean.rfind('/');
  if (slash == std::string::npos) return "";
  return clean.substr(0, slash + 1);
}

/**
 * Synthesize a virtual `map.json` (`MapIndexJson`) for `MapLoader` from a seamless
 * `MacroWorldManifest`: derives world bounds from `manifest.cells` if absent, seeds a fallback
 * spawn from `majorPlaces[0]` or map center, and expands each 16 km macro-cell bit into a
 * 4 x 4 block of 4 km road-network chunk bits (`MACRO_CHUNKS = 4`).
 */
Bytes buildSyntheticMapJson(const MacroWorldManifest& manifest) {
  MapIndexJson idx;
  idx.version = std::max(2, manifest.version);
  idx.meta = manifest.meta;
  if (idx.meta.name.empty()) idx.meta.name = manifest.name.empty() ? "Germany Seamless" : manifest.name;
  if (idx.meta.tileSize <= 0.0) idx.meta.tileSize = TILE;
  if (idx.meta.originE == 0.0 && idx.meta.originN == 0.0) {
    idx.meta.originE = 528000.0;
    idx.meta.originN = 5678000.0;
  }
  if (idx.meta.minX == 0.0 && idx.meta.maxX == 0.0 && manifest.cells.w > 0 && manifest.cells.h > 0) {
    idx.meta.minX = macroStart(manifest.cells.x0);
    idx.meta.maxX = macroStart(manifest.cells.x0 + manifest.cells.w);
    idx.meta.minZ = macroStart(manifest.cells.z0);
    idx.meta.maxZ = macroStart(manifest.cells.z0 + manifest.cells.h);
  }
  idx.places = manifest.majorPlaces;
  idx.spawns = manifest.spawns;
  if (idx.spawns.empty() && !manifest.majorPlaces.empty()) {
    SpawnJson sp;
    sp.name = manifest.majorPlaces[0].name;
    sp.x = manifest.majorPlaces[0].x;
    sp.z = manifest.majorPlaces[0].z;
    sp.kind = "street";
    idx.spawns.push_back(std::move(sp));
  }
  if (idx.spawns.empty() && manifest.cells.w > 0 && manifest.cells.h > 0) {
    SpawnJson sp;
    sp.name = idx.meta.name;
    sp.x = 0.5 * (idx.meta.minX + idx.meta.maxX);
    sp.z = 0.5 * (idx.meta.minZ + idx.meta.maxZ);
    sp.kind = "street";
    idx.spawns.push_back(std::move(sp));
  }

  // Expand available 16 km macro-cells into 4 x 4 = 16 chunk bits (4 km chunks) so MapLoader can stream road chunks.
  if (manifest.cells.w > 0 && manifest.cells.h > 0) {
    const int cx0 = manifest.cells.x0 * MACRO_CHUNKS;
    const int cz0 = manifest.cells.z0 * MACRO_CHUNKS;
    const int cw = manifest.cells.w * MACRO_CHUNKS;
    const int ch = manifest.cells.h * MACRO_CHUNKS;
    GridSet chunkGrid(cx0, cz0, cw, ch);
    for (int mz = manifest.cells.z0; mz < manifest.cells.z0 + manifest.cells.h; mz++) {
      for (int mx = manifest.cells.x0; mx < manifest.cells.x0 + manifest.cells.w; mx++) {
        if (!manifest.cells.has(mx, mz)) continue;
        for (int dz = 0; dz < MACRO_CHUNKS; dz++) {
          for (int dx = 0; dx < MACRO_CHUNKS; dx++) {
            chunkGrid.add(mx * MACRO_CHUNKS + dx, mz * MACRO_CHUNKS + dz);
          }
        }
      }
    }
    idx.chunks = chunkGrid.toJSON();
  }

  const std::string text = jsonText(idx);
  return Bytes(text.begin(), text.end());
}

/**
 * `MapFiles` implementation backed by `MacroWorldManager`:
 * - `"map.json"` -> synthesized `MapIndexJson` via `buildSyntheticMapJson()`.
 * - `"w/<cx>_<cz>.json.gz"` -> routed to the enclosing macro-cell via `mgr->chunkUrl(cx, cz)`.
 * - Any other relative asset -> fetched at `mgr->baseUrl() + path` and auto-gunzipped.
 */
class MacroMapFiles : public MapFiles {
 public:
  MacroMapFiles(MapSource* owner, std::shared_ptr<bool> alive) : owner_(owner), alive_(std::move(alive)) {}

  Task<std::optional<Bytes>> bytes(std::string path) override {
    if (!*alive_ || !owner_ || !owner_->macroWorld()) co_return std::nullopt;
    MacroWorldManager* mgr = owner_->macroWorld();
    if (path == "map.json") {
      co_return buildSyntheticMapJson(mgr->manifest());
    }
    plat::Request req;
    int cx = 0, cz = 0;
    if (parseChunkPath(path, cx, cz)) {
      req.url = mgr->chunkUrl(cx, cz);
    } else {
      req.url = mgr->baseUrl() + path;
    }
    plat::Response res = co_await mgr->fetchRaw(std::move(req));
    if (!*alive_) co_return std::nullopt;
    if (!res.ok() || res.contentType.find("text/html") != std::string::npos) co_return std::nullopt;
    if (plat::isGzip(res.body)) {
      Bytes plain = plat::gunzip(res.body);
      if (!plain.empty()) co_return plain;
    }
    co_return std::move(res.body);
  }

 private:
  MapSource* owner_ = nullptr;
  std::shared_ptr<bool> alive_;
};

}  // namespace

MapSource::~MapSource() { *alive_ = false; }

Task<plat::Response> MapSource::doFetch(plat::Request req) {
  if (fetch) co_return co_await fetch(std::move(req));
  co_return co_await plat::fetch(std::move(req));
}

void MapSource::setMacroWorld(std::unique_ptr<MacroWorldManager> mgr) {
  macroWorld_ = std::move(mgr);
  backbone_.reset();
  backboneTask_ = Task<std::shared_ptr<const BackboneGraph>>();
  if (macroWorld_ && !macroWorld_->fetch && fetch) {
    macroWorld_->fetch = fetch;
  }
}

std::string MapSource::seamlessWorldUrlFor(const Region& region) {
  if (!region.worldUrl.empty()) {
    if (region.worldUrl.find("://") != std::string::npos) return region.worldUrl;
    return std::string(MAP_ASSETS_HF_URL) + region.worldUrl;
  }
  return std::string(MAP_ASSETS_HF_URL) + "world.json";
}

Task<bool> MapSource::openSeamlessWorld(std::string worldJsonUrl) {
  const std::shared_ptr<bool> alive = alive_;
  plat::Request req;
  req.url = worldJsonUrl;
  req.cache = "no-cache";
  plat::Response res = co_await doFetch(std::move(req));
  if (!*alive) co_return false;
  if (!res.ok() || res.contentType.find("text/html") != std::string::npos) co_return false;

  Bytes body = plat::isGzip(res.body) ? plat::gunzip(res.body) : std::move(res.body);
  const std::string_view text(reinterpret_cast<const char*>(body.data()), body.size());
  Json doc;
  if (!Json::parse(text, doc)) co_return false;
  std::optional<MacroWorldManifest> manifest = parseMacroWorldManifest(doc);
  if (!manifest) co_return false;

  // If the manifest or any shard provided a relative baseUrl, resolve it relative to worldJsonUrl's directory.
  const std::string dir = directoryOfUrl(worldJsonUrl);
  const auto resolveRelBase = [&](std::string& url, const std::string& raw) {
    if (!raw.empty() && raw.find("://") == std::string::npos && !dir.empty()) {
      std::string joined = dir + raw;
      if (joined.back() != '/') joined.push_back('/');
      url = std::move(joined);
    }
  };
  resolveRelBase(manifest->baseUrl, doc.at("baseUrl").asStr());
  const Json& shardsDoc = doc.at("shards");
  if (shardsDoc.isArray()) {
    size_t si = 0;
    for (const Json& sj : shardsDoc.array) {
      if (!sj.isObject() || si >= manifest->shards.size()) continue;
      resolveRelBase(manifest->shards[si].baseUrl, sj.at("baseUrl").asStr());
      si++;
    }
  }

  auto mgr = std::make_unique<MacroWorldManager>(std::move(*manifest));
  if (fetch) mgr->fetch = fetch;
  setMacroWorld(std::move(mgr));
  co_return true;
}

void MapSource::update(double camX, double camZ) {
  if (macroWorld_) macroWorld_->update(camX, camZ);
}

bool MapSource::hasTile(int ix, int iz) const {
  if (macroWorld_) {
    const auto [mx, mz] = macroOfTile(ix, iz);
    if (!macroWorld_->hasCell(mx, mz)) return false;
    if (macroWorld_->isCellReady(mx, mz)) return macroWorld_->locateTile(ix, iz).has_value();
    if (macroWorld_->isCellMissing(mx, mz)) return false;
    return true;
  }
  if (regionTiles_) return regionTiles_->has(tileKey(ix, iz));
  return false;
}

Task<plat::Response> MapSource::tile(std::string key) {
  if (macroWorld_) co_return co_await macroWorld_->fetchTile(std::move(key));
  if (regionTiles_) co_return co_await regionTiles_->fetch(std::move(key));
  plat::Response none;
  none.status = 404;
  co_return none;
}

std::function<Task<plat::Response>(std::string url)> MapSource::tileFetcher() {
  const std::shared_ptr<bool> alive = alive_;
  MapSource* self = this;
  return [self, alive](std::string url) -> Task<plat::Response> {
    return [](MapSource* s, std::shared_ptr<bool> ok, std::string u) -> Task<plat::Response> {
      if (!*ok) {
        plat::Response gone;
        gone.status = 404;
        co_return gone;
      }
      const std::string key = tileKeyFromUrl(u);
      if (!key.empty()) co_return co_await s->tile(key);
      plat::Request req;
      req.url = std::move(u);
      co_return co_await s->doFetch(std::move(req));
    }(self, alive, std::move(url));
  };
}

TileGrid MapSource::tileGrid() const {
  const std::shared_ptr<bool> alive = alive_;
  const MapSource* self = this;
  TileGrid grid;
  grid.x0 = -GRID_OFFSET;
  grid.z0 = -GRID_OFFSET;
  grid.size = TILE;
  grid.has = [self, alive](int ix, int iz) { return *alive && self->hasTile(ix, iz); };
  return grid;
}

std::shared_ptr<MapFiles> MapSource::mapFiles() {
  return std::make_shared<MacroMapFiles>(this, alive_);
}

Task<std::shared_ptr<const BackboneGraph>> MapSource::loadBackbone() {
  if (backbone_) co_return backbone_;
  if (!macroWorld_ || macroWorld_->manifest().backbone.empty()) co_return nullptr;
  if (backboneTask_.valid()) {
    const Task<std::shared_ptr<const BackboneGraph>> existing = backboneTask_;
    co_return co_await existing;
  }
  backboneTask_ = [](MapSource* self, std::shared_ptr<bool> alive) -> Task<std::shared_ptr<const BackboneGraph>> {
    if (!*alive || !self->macroWorld_) co_return nullptr;
    std::optional<Bytes> raw = co_await self->macroWorld_->fetchBackboneBytes();
    if (!*alive || !raw) co_return nullptr;
    std::optional<BackboneGraph> decoded = decodeBackbone(*raw);
    if (!decoded) {
      plat::warn("[seamless] failed to decode backbone.bbn");
      co_return nullptr;
    }
    auto ptr = std::make_shared<const BackboneGraph>(std::move(*decoded));
    self->backbone_ = ptr;
    co_return ptr;
  }(this, alive_);
  const Task<std::shared_ptr<const BackboneGraph>> task = backboneTask_;
  co_return co_await task;
}

WorldProjection MapSource::projection() const {
  if (macroWorld_) return macroWorld_->projection();
  return WorldProjection{};
}

std::pair<double, double> MapSource::latLonToWorld(double latDeg, double lonDeg) const {
  return projection().latLonToWorld(latDeg, lonDeg);
}

std::pair<double, double> MapSource::worldToLatLon(double x, double z) const {
  return projection().worldToLatLon(x, z);
}

std::string MapSource::countryAt(double x, double z) const {
  if (macroWorld_) return macroWorld_->countryAt(x, z);
  return "DE";
}

double MapSource::bytesFetched() const {
  if (macroWorld_) return macroWorld_->bytesFetched;
  if (regionTiles_) return regionTiles_->bytesFetched;
  return 0.0;
}

}  // namespace fs
