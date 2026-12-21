// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/loader.ts @ v1.7.7
/**
 * Implementation of `MapLoader` (`world/loader.h`): `map.json` / `world.json` bootstrap,
 * optional `MapPart` overlay wrapping (`PartFiles`), nearest-first chunk scheduling (`around`),
 * exponential-backoff chunk fetching (`fetchChunk`), frame-budgeted edge/node ingestion
 * (`addWork`), far-chunk eviction (`update`), and cached single-flight region asset loaders.
 */
#include "world/loader.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>

#include "core/geom.h"
#include "world/mappart.h"

namespace fs {

namespace {

/**
 * How many roads / junctions are added in one go: a step of a few
 * milliseconds, so that a frame of the game in which a piece of the network
 * arrives is not held up noticeably (a junction costs several times a road:
 * its area and every path through it are worked out).
 */
const size_t EDGE_BATCH = 40;
const size_t NODE_BATCH = 12;
/** how often a chunk is asked for before the game goes on without it */
const int TRIES = 4;

/** `text.replace(/\D/g, '').slice(0, 14)` */
std::string digits14(const std::string& text) {
  std::string out;
  for (char c : text) {
    if (c >= '0' && c <= '9') out += c;
    if (out.size() == 14) break;
  }
  return out;
}

std::string chunkKey(int cx, int cz) { return std::to_string(cx) + "_" + std::to_string(cz); }

}  // namespace

std::string_view jsonTextOf(const Bytes& buf) {
  std::string_view text(reinterpret_cast<const char*>(buf.data()), buf.size());
  if (text.size() >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) text.remove_prefix(3);
  return text;
}

MapLoader::MapLoader(std::shared_ptr<MapFiles> files, std::unique_ptr<World> world__, TileGrid tiles_, std::optional<GridSet> chunks)
    : world(*world__),
      tiles(std::move(tiles_)),
      pieces(chunks.has_value()),
      // (a patch of tiles changes the address of every tile: a browser does not keep showing the ones it had)
      version(digits14(world__->json.meta.generated) + digits14(world__->json.meta.patched)),
      world_(std::move(world__)),
      files_(std::move(files)),
      chunks_(std::move(chunks)) {}

/**
 * Open a map from `files`: probes `map.json` (chunked regional/new map) first, wrapping
 * `files` in `PartFiles` if `"parts"` is declared and a part is selected; falls back to
 * monolithic `world.json` otherwise.
 *
 * ID-allocation invariant: sets `mapNodes`/`mapEdges` from `map.json` (adding
 * `PATCHED_MAP_MARGIN = 4096` if `meta.patched` is non-empty, and taking `max()` with
 * `part->bake`) so editor-created roads never collide with post-build patched IDs.
 */
Task<std::shared_ptr<MapLoader>> MapLoader::open(std::shared_ptr<MapFiles> files, WorldOptions opts) {
  // --- 2.3 (T1): the index read once – as a record, and as JSON where it lists parts (world/mappart.h) ---
  std::optional<MapIndexJson> index;
  std::shared_ptr<MapPart> part;
  bool emptyBase = false;
  if (std::optional<Bytes> raw = co_await files->bytes("map.json")) {
    const std::string_view text = jsonTextOf(*raw);
    index.emplace();
    if (!jsonParse(text, *index)) throw std::runtime_error("map.json is not JSON");
    Json whole;
    // (2.5, lane nm – G2: a map made from nothing in the editor, world/newmap.h)
    if (text.find("\"base\"") != std::string_view::npos && Json::parse(text, whole)) emptyBase = whole.at("base").isString() && whole.at("base").str == "empty";
    if (text.find("\"parts\"") != std::string_view::npos && Json::parse(text, whole) && whole.at("parts").isArray()) {
      part = co_await openMapPart(files, std::move(whole), partChoice());
      // (every file the part holds comes from it from now on: chunks, tiles, the net as a diff over the map's own)
      if (part) files = std::make_shared<PartFiles>(files, part);
    }
  }
  // --- 2.3 (T1): end ---
  if (index) {
    WorldJson json;
    json.version = index->version;
    json.meta = index->meta;
    json.places = std::move(index->places);
    json.spawns = std::move(index->spawns);
    if (index->yard) json.yard = index->yard;
    json.patches = std::move(index->patches);
    auto tileSet = std::make_shared<const GridSet>(GridSet::from(index->tiles));
    TileGrid grid;
    grid.x0 = -GRID_OFFSET;
    grid.z0 = -GRID_OFFSET;
    grid.size = TILE;
    grid.has = [tileSet](int ix, int iz) { return tileSet->has(ix, iz); };
    auto loader = std::make_shared<MapLoader>(files, std::make_unique<World>(std::move(json), std::move(opts)), std::move(grid), GridSet::from(index->chunks));
    loader->mapNodes = index->nodes;
    loader->mapEdges = index->edges;
    loader->emptyBase = emptyBase;  // (2.5, lane nm)
    // (2.4, lane x: a map patched after it was built – 1.7.7's map patch, meta.patched – has roads and junctions its
    // map.json does not count: Nordhessen's chunks w/50_49, w/50_50 and its net.bin go to road 285 497 and junction
    // 237 620, map.json says 285 494 and 237 615.  What patches make is numbered after a margin then – else a new road
    // took the number of one of the map's and joined its junctions, and the planner's network turned into it)
    if (!index->meta.patched.empty()) {
      loader->mapNodes += PATCHED_MAP_MARGIN;
      loader->mapEdges += PATCHED_MAP_MARGIN;
    }
    // (2.3, T1: a part baked with new roads or junctions says how many there are with it – a patch's are numbered after them)
    if (part) {
      loader->part = part;
      loader->mapNodes = std::max(loader->mapNodes, part->bake.nodes);
      loader->mapEdges = std::max(loader->mapEdges, part->bake.edgesCount);
    }
    co_return loader;
  }
  std::optional<WorldJson> json = co_await readJson<WorldJson>(files, "world.json");
  // (the map is not part of the repository: `npm run map:fetch` gets it, see docs/MAP_DATA.md)
  if (!json) throw std::runtime_error("The map is missing (public/map/map.json). Fetch it with: npm run map:fetch");
  auto have = std::make_shared<const std::unordered_set<std::string>>(json->tiles.begin(), json->tiles.end());
  TileGrid grid;
  grid.x0 = json->meta.minX;
  grid.z0 = json->meta.minZ;
  grid.size = json->meta.tileSize;
  grid.has = [have](int ix, int iz) { return have->count(std::to_string(ix) + "_" + std::to_string(iz)) > 0; };
  const int nodeCount = static_cast<int>(json->nodes.size()), edgeCount = static_cast<int>(json->edges.size());
  auto loader = std::make_shared<MapLoader>(files, std::make_unique<World>(std::move(*json), std::move(opts)), std::move(grid), std::nullopt);
  loader->mapNodes = nodeCount;
  loader->mapEdges = edgeCount;
  co_return loader;
}

void MapLoader::listen(MapListener l) { listeners_.push_back(std::move(l)); }

bool MapLoader::isLoaded(const std::string& key) const {
  for (const auto& entry : loaded_)
    if (entry.first == key) return true;
  return false;
}

/**
 * List existing 4 km chunk keys overlapping the circle of `radius` metres around `(x, z)`,
 * sorted nearest-first by distance from `(x, z)` to each chunk's closest boundary point so
 * the chunk directly under the camera or vehicle always loads before corner chunks.
 */
std::vector<std::string> MapLoader::around(double x, double z, double radius) const {
  std::vector<std::pair<double, std::string>> ranked;
  if (!chunks_) return {};
  for (int cx = gridIndex(x - radius, CHUNK); cx <= gridIndex(x + radius, CHUNK); cx++) {
    for (int cz = gridIndex(z - radius, CHUNK); cz <= gridIndex(z + radius, CHUNK); cz++) {
      if (!chunks_->has(cx, cz)) continue;
      // (the point of the chunk nearest to the place)
      const double nx = jsMax(gridStart(cx, CHUNK), jsMin(gridStart(cx + 1, CHUNK), x));
      const double nz = jsMax(gridStart(cz, CHUNK), jsMin(gridStart(cz + 1, CHUNK), z));
      const double d = jsHypot(nx - x, nz - z);
      if (d <= radius) ranked.emplace_back(d, chunkKey(cx, cz));
    }
  }
  // 3.0.0: load the chunk directly under the viewer/watched bus FIRST instead of far corner chunks
  std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<std::string> out;
  out.reserve(ranked.size());
  for (auto& [d, k] : ranked) out.push_back(std::move(k));
  return out;
}

double MapLoader::progress(double x, double z, double radius) {
  int n = 0;
  double have = 0.0;
  for (const std::string& key : around(x, z, radius)) {
    n++;
    if (gaveUp(key)) {
      have += 1.0;
    } else if (isLoaded(key)) {
      const auto p = pending_.find(key);
      if (p == pending_.end() || p->second <= 0) {
        have += 1.0;
      } else {
        const auto totIt = pendingTotal_.find(key);
        const int tot = (totIt != pendingTotal_.end() && totIt->second > 0) ? totIt->second : p->second;
        const int done = std::max(0, tot - p->second);
        // Smooth fractional credit during multi-batch ingestion so large chunks report live progress.
        have += std::clamp(static_cast<double>(done) / static_cast<double>(tot), 0.0, 0.99);
      }
    }
  }
  return n > 0 ? have / static_cast<double>(n) : 1.0;
}

bool MapLoader::ready(double x, double z, double radius) {
  for (const std::string& key : around(x, z, radius)) {
    if (gaveUp(key)) continue;
    if (!isLoaded(key) || pending_.count(key)) return false;
  }
  return true;
}

MapLoader::ChunkDiag MapLoader::diagnostics(double x, double z, double radius) const {
  ChunkDiag d;
  d.workBatches = static_cast<int>(work_.size());
  const double now = plat::nowMs();
  std::string firstActive;
  for (const std::string& key : around(x, z, radius)) {
    d.total++;
    const auto failIt = failed_.find(key);
    const bool gu = failIt != failed_.end() && failIt->second.n >= TRIES;
    if (gu) {
      d.ready++;
      d.gaveUp++;
      char buf[160];
      std::snprintf(buf, sizeof buf, "w/%s.json.gz: gave up after %d tries (%s)", key.c_str(), failIt->second.n,
                    failIt->second.lastError.empty() ? "error" : failIt->second.lastError.c_str());
      d.pendingLines.push_back(buf);
      continue;
    }
    if (isLoaded(key)) {
      const auto pendIt = pending_.find(key);
      if (pendIt == pending_.end() || pendIt->second <= 0) {
        d.ready++;
      } else {
        d.ingesting++;
        const auto totIt = pendingTotal_.find(key);
        const int tot = (totIt != pendingTotal_.end() && totIt->second > 0) ? totIt->second : pendIt->second;
        const int done = std::max(0, tot - pendIt->second);
        char buf[160];
        std::snprintf(buf, sizeof buf, "w/%s.json.gz: ingesting %d/%d batches", key.c_str(), done, tot);
        d.pendingLines.push_back(buf);
        if (firstActive.empty()) {
          std::snprintf(buf, sizeof buf, "parsing %s (%d/%d)", key.c_str(), done, tot);
          firstActive = buf;
        }
      }
      continue;
    }
    if (fetching_.count(key)) {
      d.fetching++;
      const auto sinceIt = fetchingSince_.find(key);
      const double ageS = sinceIt != fetchingSince_.end() ? std::max(0.0, (now - sinceIt->second) / 1000.0) : 0.0;
      const int attempt = (failIt != failed_.end() ? failIt->second.n : 0) + 1;
      char buf[200];
      if (failIt != failed_.end() && !failIt->second.lastError.empty()) {
        std::snprintf(buf, sizeof buf, "w/%s.json.gz: fetching %.1fs (attempt %d/%d, prev: %s)", key.c_str(), ageS, attempt, TRIES,
                      failIt->second.lastError.c_str());
      } else {
        std::snprintf(buf, sizeof buf, "w/%s.json.gz: fetching %.1fs (attempt %d/%d)", key.c_str(), ageS, attempt, TRIES);
      }
      d.pendingLines.push_back(buf);
      if (firstActive.empty()) {
        std::snprintf(buf, sizeof buf, "fetching %s (%.1fs)", key.c_str(), ageS);
        firstActive = buf;
      }
      continue;
    }
    if (failIt != failed_.end()) {
      d.failed++;
      const double waitMs = std::max(0.0, 1500.0 * std::pow(2.0, failIt->second.n - 1) - (now - failIt->second.at));
      char buf[200];
      std::snprintf(buf, sizeof buf, "w/%s.json.gz: failed %d/%d (%s, retry in %.1fs)", key.c_str(), failIt->second.n, TRIES,
                    failIt->second.lastError.empty() ? "error" : failIt->second.lastError.c_str(), waitMs / 1000.0);
      d.pendingLines.push_back(buf);
      if (firstActive.empty()) {
        std::snprintf(buf, sizeof buf, "retrying %s (%d/%d)", key.c_str(), failIt->second.n, TRIES);
        firstActive = buf;
      }
      continue;
    }
    d.pendingLines.push_back("w/" + key + ".json.gz: queued");
    if (firstActive.empty()) firstActive = "queued " + key;
  }
  if (d.total == 0 || d.ready >= d.total) {
    d.chipDetail = "Road graph & signs ready";
  } else {
    d.chipDetail = "Chunks " + std::to_string(d.ready) + "/" + std::to_string(d.total);
    if (!firstActive.empty()) d.chipDetail += " · " + firstActive;
  }
  return d;
}

void MapLoader::retry() {
  failed_.clear();
}

bool MapLoader::gaveUp(const std::string& key) const {
  auto f = failed_.find(key);
  return (f == failed_.end() ? 0 : f->second.n) >= TRIES;
}

bool MapLoader::mayFetch(const std::string& key) const {
  auto f = failed_.find(key);
  return f == failed_.end() || (f->second.n < TRIES && plat::nowMs() - f->second.at > 1500 * std::pow(2, f->second.n - 1));
}

/**
 * Fetch and parse one 4 km chunk `w/<key>.json.gz`, run optional `patchChunk` editor hook,
 * and split its contents into `work_` batches: all edges first (40/batch, attaching signals
 * to batch 0) followed by all nodes (12/batch) so every junction's incident edges exist in
 * `World` before `completeNode()` builds its `JunctionShape`.
 */
Task<void> MapLoader::fetchChunk(std::string key) {
  // (the loader lives on while a chunk is on its way)
  std::shared_ptr<MapLoader> self = shared_from_this();
  fetching_.insert(key);
  fetchingSince_[key] = plat::nowMs();
  std::string failure;
  bool failedNow = false;
  try {
    std::optional<WorldChunkJson> chunk = co_await readJson<WorldChunkJson>(files_, "w/" + key + ".json.gz");
    if (!chunk) throw std::runtime_error("not there");
    failed_.erase(key);
    // (2.2: the editor's patches)
    if (patchChunk) patchChunk(key, *chunk);
    // roads first (in portions), then the junctions: a junction needs all its roads
    std::vector<int> nodeIds;
    nodeIds.reserve(chunk->nodes.size());
    for (const auto& n : chunk->nodes) nodeIds.push_back(n.first);
    bool known = false;
    for (auto& entry : loaded_) {
      if (entry.first == key) {
        entry.second = std::move(nodeIds);
        known = true;
        break;
      }
    }
    if (!known) loaded_.emplace_back(key, std::move(nodeIds));
    int parts = 0;
    for (size_t i = 0; i < chunk->edges.size(); i += EDGE_BATCH) {
      Work w;
      w.key = key;
      const size_t end = std::min(chunk->edges.size(), i + EDGE_BATCH);
      w.part.edges.assign(std::make_move_iterator(chunk->edges.begin() + static_cast<long>(i)), std::make_move_iterator(chunk->edges.begin() + static_cast<long>(end)));
      if (i == 0) w.part.signals = std::move(chunk->signals);
      work_.push_back(std::move(w));
      parts++;
    }
    for (size_t i = 0; i < chunk->nodes.size(); i += NODE_BATCH) {
      Work w;
      w.key = key;
      const size_t end = std::min(chunk->nodes.size(), i + NODE_BATCH);
      w.part.nodes.assign(std::make_move_iterator(chunk->nodes.begin() + static_cast<long>(i)), std::make_move_iterator(chunk->nodes.begin() + static_cast<long>(end)));
      work_.push_back(std::move(w));
      parts++;
    }
    if (parts > 0) {
      pending_[key] += parts;
      pendingTotal_[key] += parts;
    }
  } catch (const std::exception& err) {
    failedNow = true;
    failure = err.what();
  } catch (...) {
    failedNow = true;
    failure = "unknown error";
  }
  if (failedNow) {
    plat::warn("chunk of the road network failed " + key + " " + failure);
    Failed& f = failed_[key];
    f.n = f.n + 1;
    f.at = plat::nowMs();
    f.lastError = failure;
  }
  fetching_.erase(key);
  fetchingSince_.erase(key);
}

void MapLoader::addWork(double budgetMs) {
  const double until = plat::nowMs() + budgetMs;
  while (!work_.empty()) {
    Work w = std::move(work_.front());
    work_.pop_front();
    // (a chunk that was dropped again before it was all in)
    if (isLoaded(w.key)) {
      WorldChange change;
      bool addedOk = false;
      try {
        change = world.add(w.part);
        addedOk = true;
      } catch (const std::exception& err) {
        plat::error("[map] world.add failed on chunk " + w.key + ": " + err.what());
      } catch (...) {
        plat::error("[map] world.add failed on chunk " + w.key + ": unknown error");
      }
      if (addedOk && (!change.edges.empty() || !change.nodes.empty())) {
        for (const MapListener& l : listeners_) {
          if (!l.added) continue;
          try {
            l.added(change);
          } catch (const std::exception& err) {
            plat::error("[map] listener failed on chunk " + w.key + ": " + err.what());
          } catch (...) {
            plat::error("[map] listener failed on chunk " + w.key + ": unknown error");
          }
        }
      }
    }
    // Always decrement pending_ for the popped work batch so an exception can never wedge ready().
    auto p = pending_.find(w.key);
    const int left = (p == pending_.end() ? 1 : p->second) - 1;
    if (left > 0) {
      pending_[w.key] = left;
    } else {
      pending_.erase(w.key);
      pendingTotal_.erase(w.key);
    }
    if (plat::nowMs() >= until) break;
  }
  // Self-heal invariant: if no work items remain, no chunk may stay marked pending forever.
  if (work_.empty() && !pending_.empty()) {
    plat::warn("[map] clearing orphaned pending chunk entries (" + std::to_string(pending_.size()) + ")");
    pending_.clear();
    pendingTotal_.clear();
  }
}

WorldChange MapLoader::edit(const WorldChunkJson& put, const std::vector<int>& dropEdges) {
  const WorldChange gone = world.replaceBegin(put, dropEdges);
  if (!gone.edges.empty() || !gone.nodes.empty()) {
    for (const MapListener& l : listeners_)
      if (l.removed) l.removed(gone);
  }
  const WorldChange came = world.replaceEnd();
  if (!came.edges.empty() || !came.nodes.empty()) {
    for (const MapListener& l : listeners_)
      if (l.added) l.added(came);
  }
  return came;
}

/**
 * Per-frame streaming tick:
 * 1. Launches up to 3 concurrent `fetchChunk()` tasks for missing chunks within `loadRadius`.
 * 2. If parsed batches await in `work_`, ingests them via `addWork(budgetMs)`.
 * 3. Otherwise scans `loaded_` oldest-first and evicts at most one non-pending chunk whose
 *    closest point exceeds `keepRadius`, notifying listeners via `l.removed(change)`.
 */
void MapLoader::update(double x, double z, double budgetMs) {
  if (!chunks_) return;
  for (const std::string& key : around(x, z, loadRadius)) {
    if (!isLoaded(key) && !fetching_.count(key) && mayFetch(key) && fetching_.size() < 4) fetchChunk(key).detach();
  }
  if (!work_.empty()) addWork(budgetMs);
  else {
    if (!pending_.empty()) {
      plat::warn("[map] clearing orphaned pending chunk entries (" + std::to_string(pending_.size()) + ")");
      pending_.clear();
      pendingTotal_.clear();
    }
    // far behind: away with it (one chunk per call)
    for (size_t i = 0; i < loaded_.size(); i++) {
      const std::string& key = loaded_[i].first;
      if (pending_.count(key)) continue;
      const size_t bar = key.find('_');
      const int cx = static_cast<int>(jsNumber(key.substr(0, bar)));
      const int cz = static_cast<int>(jsNumber(bar == std::string::npos ? std::string() : key.substr(bar + 1)));
      const double nx = jsMax(gridStart(cx, CHUNK), jsMin(gridStart(cx + 1, CHUNK), x));
      const double nz = jsMax(gridStart(cz, CHUNK), jsMin(gridStart(cz + 1, CHUNK), z));
      if (jsHypot(nx - x, nz - z) <= keepRadius) continue;
      const std::vector<int> nodes = std::move(loaded_[i].second);
      loaded_.erase(loaded_.begin() + static_cast<long>(i));
      const WorldChange change = world.remove(nodes);
      if (!change.edges.empty() || !change.nodes.empty()) {
        for (const MapListener& l : listeners_)
          if (l.removed) l.removed(change);
      }
      break;
    }
  }
}

Task<void> MapLoader::loadAround(double x, double z, double radius) {
  if (!chunks_) co_return;
  std::shared_ptr<MapLoader> self = shared_from_this();
  std::vector<std::string> keys;
  for (const std::string& k : around(x, z, radius))
    if (!isLoaded(k) && mayFetch(k)) keys.push_back(k);
  std::vector<Task<void>> fetches;
  for (const std::string& k : keys)
    if (!fetching_.count(k)) fetches.push_back(fetchChunk(k));
  co_await whenAll(std::move(fetches));
  while (!fetching_.empty()) co_await plat::sleep(5);
  addWork(JS_INF);
}

Task<void> MapLoader::loadAll() {
  if (!chunks_) co_return;
  std::shared_ptr<MapLoader> self = shared_from_this();
  for (int cz = chunks_->z0; cz < chunks_->z0 + chunks_->h; cz++) {
    for (int cx = chunks_->x0; cx < chunks_->x0 + chunks_->w; cx++) {
      const std::string key = chunkKey(cx, cz);
      if (chunks_->has(cx, cz) && !isLoaded(key)) co_await fetchChunk(key);
    }
  }
  addWork(JS_INF);
}

Task<std::shared_ptr<const NetData>> MapLoader::readNet() {
  std::shared_ptr<MapLoader> self = shared_from_this();
  std::optional<Bytes> buf = co_await files_->bytes("net.bin.gz");
  if (!buf) co_return nullptr;
  co_return std::make_shared<const NetData>(unpackNet(std::move(*buf)));
}

const Task<std::shared_ptr<const NetData>>& MapLoader::net() {
  if (!netData_.valid()) netData_ = pieces ? readNet() : resolved(std::shared_ptr<const NetData>());
  return netData_;
}

Task<std::shared_ptr<const std::vector<RailJson>>> MapLoader::readRails() {
  std::shared_ptr<MapLoader> self = shared_from_this();
  std::optional<RailsFileJson> r = co_await readJson<RailsFileJson>(files_, "rails.json.gz");
  co_return std::make_shared<const std::vector<RailJson>>(r ? std::move(r->rails) : std::vector<RailJson>());
}

const Task<std::shared_ptr<const std::vector<RailJson>>>& MapLoader::rails() {
  if (!railData_.valid()) railData_ = pieces ? readRails() : resolved(std::make_shared<const std::vector<RailJson>>(world.json.rails));
  return railData_;
}

template <class T>
Task<std::shared_ptr<const T>> MapLoader::readOptional(std::string path) {
  std::shared_ptr<MapLoader> self = shared_from_this();
  std::shared_ptr<const T> out;
  // (`.catch(() => null)`: a file that cannot be read is a file that is not there)
  try {
    std::optional<T> v = co_await readJson<T>(files_, path);
    if (v) out = std::make_shared<const T>(std::move(*v));
  } catch (...) {
    out = nullptr;
  }
  co_return out;
}

const Task<std::shared_ptr<const StopsJson>>& MapLoader::stops() {
  if (!stopData_.valid()) stopData_ = pieces ? readOptional<StopsJson>("stops.json.gz") : resolved(std::shared_ptr<const StopsJson>());
  return stopData_;
}

Task<std::shared_ptr<const Bytes>> MapLoader::readFar() {
  std::shared_ptr<MapLoader> self = shared_from_this();
  std::shared_ptr<const Bytes> out;
  try {
    std::optional<Bytes> buf = co_await files_->bytes("far.bin.gz");
    if (buf) out = std::make_shared<const Bytes>(std::move(*buf));
  } catch (...) {
    out = nullptr;
  }
  co_return out;
}

const Task<std::shared_ptr<const Bytes>>& MapLoader::far() {
  if (!farData_.valid()) farData_ = pieces ? readFar() : resolved(std::shared_ptr<const Bytes>());
  return farData_;
}

const Task<std::shared_ptr<const LinesJson>>& MapLoader::lines() {
  if (!lineData_.valid()) lineData_ = pieces ? readOptional<LinesJson>("lines.json.gz") : resolved(std::shared_ptr<const LinesJson>());
  return lineData_;
}

const Task<std::shared_ptr<const TimetableJson>>& MapLoader::timetable() {
  if (!timetableData_.valid()) timetableData_ = pieces ? readOptional<TimetableJson>("timetable.json.gz") : resolved(std::shared_ptr<const TimetableJson>());
  return timetableData_;
}

const Task<std::shared_ptr<const AirJson>>& MapLoader::air() {
  if (!airData_.valid()) airData_ = pieces ? readOptional<AirJson>("air.json.gz") : resolved(std::shared_ptr<const AirJson>());
  return airData_;
}

}  // namespace fs
