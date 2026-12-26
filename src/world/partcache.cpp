// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/partcache.ts, src/world/tileversions.ts @ v1.7.7
/**
 * Implementation of `PartIndex` tile-version queries (`versionsOfTile`), pluggable `PartSource`
 * fetchers (`siteSource`, `repoSource`, `sourceFor`), and `PartCache` single-flight downloading
 * and memory-budget LRU eviction (`keep()`).
 */
#include "world/partcache.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

#include "spatial/mappack.h"

namespace fs {

// ------------------------------------------------------------------ the index (tileversions.ts)

std::optional<PartIndex> parseIndex(const Json& json) {
  if (!json.isObject() || !json.at("files").isArray()) return std::nullopt;
  PartIndex idx;
  idx.files = parseParts(json.at("files"));
  const Json& latest = json.at("latest");
  idx.latest = latest.isNumber() && std::isfinite(latest.number) ? static_cast<int>(latest.number) : idx.files.empty() ? 0 : idx.files.back().n;
  return idx;
}

std::set<std::string> versionedTiles(const PartIndex& index) {
  std::set<std::string> out;
  for (const PartEntry& f : index.files) out.insert(f.tiles.begin(), f.tiles.end());
  return out;
}

std::vector<const PartEntry*> ofKind(const PartIndex& index, const std::string& kind) {
  std::vector<const PartEntry*> out;
  for (const PartEntry& f : index.files)
    if (f.type == kind) out.push_back(&f);
  return out;
}

const PartEntry* latestOf(const PartIndex& index, const std::string& kind) {
  const std::vector<const PartEntry*> list = ofKind(index, kind);
  return list.empty() ? nullptr : list.back();
}

std::vector<TileVersion> versionsOfTile(const PartIndex& index, const std::string& tile, int loadedN) {
  const auto holds = [&tile](const PartEntry& f) { return std::find(f.tiles.begin(), f.tiles.end(), tile) != f.tiles.end(); };
  std::vector<TileVersion> out;
  for (const char* kind : {"base", "modified", "unstable"}) {
    for (const PartEntry* f : ofKind(index, kind)) {
      if (!holds(*f)) continue;
      const std::string k = kind;
      out.push_back({f->n, f->type, f->n == loadedN, k == "base" ? "base" : k + " " + std::to_string(f->n)});
    }
  }
  // the two derived slots, as choices beside the parts they stand for
  if (const PartEntry* m = latestOf(index, "modified"); m && holds(*m)) out.push_back({m->n, m->type, loadedN == m->n, "modified-latest-stable"});
  if (const PartEntry* u = latestOf(index, "unstable"); u && holds(*u)) out.push_back({u->n, u->type, loadedN == u->n, "unstable-latest"});
  return out;
}

// ------------------------------------------------------------------ where the bytes come from

namespace {

/**
 * Fetch a part's bytes, reporting how much of it has come (the share the
 * loading bar shows).  The size is the response's content-length, when the
 * server says it (raw.githubusercontent does); without it the share is -1.
 */
Task<std::optional<Bytes>> fetchBytes(std::string url, std::function<void(double)> onProgress, std::function<Task<plat::Response>(plat::Request)> fetch) {
  plat::Request q;
  q.url = std::move(url);
  if (onProgress)
    q.progress = [onProgress](double got, double total) {
      if (got > 0) onProgress(total > 0 ? got / total : -1);
    };
  const plat::Response res = fetch ? co_await fetch(std::move(q)) : co_await plat::fetch(std::move(q));
  if (!res.ok()) co_return std::nullopt;
  if (onProgress) onProgress(1);
  co_return res.body;
}

}  // namespace

PartSource siteSource(std::string base, std::function<void(double)> onProgress, std::function<Task<plat::Response>(plat::Request)> fetch) {
  return [base, onProgress, fetch](std::string file) { return fetchBytes(base + "map-assets/" + file, onProgress, fetch); };
}

PartSource repoSource(std::string repo, std::string ref, std::string dir, std::function<void(double)> onProgress, std::function<Task<plat::Response>(plat::Request)> fetch) {
  while (!dir.empty() && dir.back() == '/') dir.pop_back();
  const std::string base = "https://raw.githubusercontent.com/" + repo + "/" + ref + "/" + dir + "/";
  return [base, onProgress, fetch](std::string file) { return fetchBytes(base + file, onProgress, fetch); };
}

PartSource sourceFor(const std::string& method, const PartCacheOptions& opts, const std::string& siteBase) {
  if (method == "repo") return repoSource(opts.repo.empty() ? "drivesim-org/driving-simulator.ts" : opts.repo, opts.ref.empty() ? "main" : opts.ref, opts.dir.empty() ? "map-assets" : opts.dir, opts.onProgress);
  if (method == "pack") {
    // the stored map pack answers map files through mapFetch; a part is one of them
    std::string page = plat::locationBase();
    if (const size_t slash = page.rfind('/'); slash != std::string::npos) page = page.substr(0, slash + 1);
    return siteSource(page, opts.onProgress, [](plat::Request q) { return mapFetch(std::move(q)); });
  }
  return siteSource(siteBase, opts.onProgress);
}

// ------------------------------------------------------------------ the cache

PartCache::PartCache(PartCacheOptions opts, PartSource source) : opts_(std::move(opts)), source_(std::move(source)) {}

Task<std::optional<PartIndex>> PartCache::getIndex(double ttlMs) {
  if (index_ && plat::nowMs() - indexAt_ < ttlMs) co_return index_;
  const std::shared_ptr<bool> alive = alive_;
  const std::optional<Bytes> bytes = co_await source_("index.json");
  if (!*alive) co_return std::nullopt;
  if (!bytes) co_return index_;
  Json json;
  // (an index that is not readable: keep what was known)
  if (Json::parse(std::string(bytes->begin(), bytes->end()), json))
    if (std::optional<PartIndex> idx = parseIndex(json)) {
      index_ = std::move(idx);
      indexAt_ = plat::nowMs();
    }
  co_return index_;
}

Task<std::shared_ptr<MapPart>> PartCache::part(int n) {
  if (auto it = held_.find(n); it != held_.end()) {
    it->second.usedAt = ++clock_;
    co_return it->second.part;
  }
  if (auto it = loading_.find(n); it != loading_.end()) {
    const std::shared_ptr<Task<std::shared_ptr<MapPart>>> inflight = it->second;
    co_return co_await *inflight;
  }
  const std::shared_ptr<bool> alive = alive_;
  const std::optional<PartIndex> idx = co_await getIndex();
  if (!*alive || !idx) co_return nullptr;
  const auto f = std::find_if(idx->files.begin(), idx->files.end(), [n](const PartEntry& e) { return e.n == n; });
  if (f == idx->files.end()) co_return nullptr;
  // (asked twice meanwhile: one download)
  if (auto it = loading_.find(n); it != loading_.end()) {
    const std::shared_ptr<Task<std::shared_ptr<MapPart>>> inflight = it->second;
    co_return co_await *inflight;
  }
  auto job = std::make_shared<Task<std::shared_ptr<MapPart>>>(load(n, f->file));
  loading_[n] = job;
  co_return co_await *job;
}

Task<std::shared_ptr<MapPart>> PartCache::load(int n, std::string file) {
  const std::shared_ptr<bool> alive = alive_;
  if (opts_.onProgress) opts_.onProgress(0);
  std::optional<Bytes> bytes = co_await source_(file);
  if (!*alive) co_return nullptr;
  loading_.erase(n);
  if (!bytes) {
    if (opts_.onProgress) opts_.onProgress(-1);
    if (opts_.onDone) opts_.onDone();
    co_return nullptr;
  }
  std::shared_ptr<MapPart> part = MapPart::fromBytes(n, file, std::move(*bytes));
  if (!part) {
    plat::warn("[parts] " + file + ": not a tar archive");
    if (opts_.onProgress) opts_.onProgress(-1);
    if (opts_.onDone) opts_.onDone();
    co_return nullptr;
  }
  keep(n, part);
  // (the bytes are all there: the bar is full)
  if (opts_.onProgress) opts_.onProgress(1);
  if (opts_.onDone) opts_.onDone();
  co_return part;
}

Task<std::optional<PartCache::Got>> PartCache::tile(std::string key, std::optional<int> prefer) {
  const std::shared_ptr<bool> alive = alive_;
  const std::optional<PartIndex> idx = co_await getIndex();
  if (!*alive || !idx) co_return std::nullopt;
  // the parts that hold this tile, newest last; the preferred one wins
  std::vector<int> holders;
  for (const PartEntry& f : idx->files)
    if (std::find(f.tiles.begin(), f.tiles.end(), key) != f.tiles.end()) holders.push_back(f.n);
  if (holders.empty()) co_return std::nullopt;
  const int want = prefer && std::find(holders.begin(), holders.end(), *prefer) != holders.end() ? *prefer : holders.back();
  const std::shared_ptr<MapPart> part = co_await this->part(want);
  if (!*alive || !part) co_return std::nullopt;
  std::optional<Bytes> bytes = part->file(key);
  if (!bytes) bytes = part->file(tilePath(key));
  if (!bytes) co_return std::nullopt;
  co_return Got{want, std::move(*bytes)};
}

Task<std::optional<PartCache::Got>> PartCache::mapFile(std::string path, std::optional<int> prefer) {
  const std::shared_ptr<bool> alive = alive_;
  const std::optional<PartIndex> idx = co_await getIndex();
  if (!*alive || !idx) co_return std::nullopt;
  std::vector<int> holders;
  for (const PartEntry& f : idx->files)
    if (std::find(f.maps.begin(), f.maps.end(), path) != f.maps.end()) holders.push_back(f.n);
  if (holders.empty()) co_return std::nullopt;
  const int want = prefer && std::find(holders.begin(), holders.end(), *prefer) != holders.end() ? *prefer : holders.back();
  const std::shared_ptr<MapPart> part = co_await this->part(want);
  if (!*alive || !part) co_return std::nullopt;
  std::optional<Bytes> bytes = part->stored(path);
  if (!bytes) co_return std::nullopt;
  co_return Got{want, std::move(*bytes)};
}

std::vector<int> PartCache::heldParts() const {
  std::vector<int> out;
  for (const auto& [n, h] : held_) out.push_back(n);
  return out;
}

/**
 * Insert `part` into `held_` stamped with `++clock_` and evict the least-recently-used cached
 * parts (strictly excluding `n` itself) until `bytes_ <= budgetMb * 1 MiB` or only `n` remains.
 */
void PartCache::keep(int n, std::shared_ptr<MapPart> part) {
  if (held_.count(n)) return;
  bytes_ += static_cast<double>(part->byteLength());
  held_[n] = Held{std::move(part), ++clock_};
  const double budget = opts_.budgetMb * 1024 * 1024;
  while (bytes_ > budget && held_.size() > 1) {
    // the one used least recently, never the one just added
    int oldest = 0;
    bool found = false;
    double oldestAt = std::numeric_limits<double>::infinity();
    for (const auto& [k, v] : held_) {
      if (k == n) continue;
      if (v.usedAt < oldestAt) {
        oldestAt = v.usedAt;
        oldest = k;
        found = true;
      }
    }
    if (!found) break;
    bytes_ -= static_cast<double>(held_[oldest].part->byteLength());
    held_.erase(oldest);
  }
}

void PartCache::clear() {
  held_.clear();
  bytes_ = 0;
}

}  // namespace fs
