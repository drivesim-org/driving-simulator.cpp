// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7 (applyDevMap, checkForNewerParts, onTileVersion, tileVersionsFrame, loadedPartOf)
/**
 * 2.4 (lane p): the developer mode's map parts (settings: devMap) – the cache of map-assets'
 * parts (world/partcache.h) built from the settings, the tiles it holds served before the site's,
 * the index read once (which tiles ever had a version; is there a newer part than the site's), the
 * corner label on such a tile and a version chosen from it.
 *
 * (the port's) The tiles come from the parts through the TileManager's fetch (1.7.7: useTileSource
 * under mapFetch); the map's other files of a part (its network chunks, its net diff) are the map's
 * own parts' business here (world/mappart.h, read as the map opens) – the developer's cache serves
 * tiles.  A region's tiles come out of its parts by byte range anyway (App::regionTiles: 1.7.7's
 * regionParts).  A version loaded "now" is fetched and held, as in 1.7.7; the tile shown follows it
 * when the tile is loaded again.
 */
#include <algorithm>

#include "game/game.h"
#include "i18n/index.h"
#include "render/tiles.h"
#include "ui/hud.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"

namespace fs {

namespace {

/** "…/tiles/412_398.fsb?v=…" → "412_398" ("" when the address is not a tile's) */
std::string tileOfUrl(const std::string& url) {
  const size_t at = url.rfind("tiles/");
  if (at == std::string::npos) return "";
  const size_t from = at + 6, dot = url.find(".fsb", from);
  return dot == std::string::npos ? "" : url.substr(from, dot - from);
}

}  // namespace

void Game::applyDevMap() {
  const Settings& s = settings;
  TileManager* tiles = app.tiles.get();
  // (the fetch the App gave this TileManager: what the parts do not hold comes from there)
  if (tiles && devTilesOf != tiles) {
    devTilesOf = tiles;
    devBaseFetch = tiles->fetch;
    devMapKey = "";
  }
  if (!s.devMap) {
    if (parts || !devMapKey.empty()) {
      parts.reset();
      partIndex.reset();
      versioned.clear();
      labelTile = "";
      pendingParts->clear();
      devMapKey = "";
      // (the tiles come from the site again, as always)
      if (tiles) tiles->fetch = devBaseFetch;
    }
    hud->setTileVersions("", {});
    hud->hideAssetProgress();
    return;
  }
  // (the cache is made anew only when its settings change: a part already held is not fetched again)
  const std::string key = s.devMapFetch + "|" + s.devMapRepo + "|" + jsStr(s.devMapRam);
  if (key == devMapKey && parts) return;
  devMapKey = key;
  PartCacheOptions opts;
  opts.fetch = s.devMapFetch;
  opts.repo = s.devMapRepo;
  opts.budgetMb = s.devMapRam;
  Hud* h = hud.get();
  opts.onProgress = [this, h](double share) {
    if (share == 0) h->showAssetProgress(tr("devMap.part", settings.lang));
    else if (share > 0) h->setAssetProgress(share);
  };
  opts.onDone = [h] { h->hideAssetProgress(); };
  auto cache = std::make_shared<PartCache>(opts, sourceFor(s.devMapFetch, opts, app.baseUrl));
  parts = cache;
  partIndex.reset();
  versioned.clear();
  labelTile = "";
  // (a tile a part holds comes from it – the newest, or the one chosen for next time; the site's file is the fallback)
  if (tiles) {
    std::function<Task<plat::Response>(std::string)> base = devBaseFetch;
    std::shared_ptr<std::map<std::string, int>> pending = pendingParts;
    tiles->fetch = [cache, base, pending](std::string url) -> Task<plat::Response> {
      const std::string tile = tileOfUrl(url);
      if (!tile.empty()) {
        std::optional<int> prefer;
        if (auto it = pending->find(tile); it != pending->end()) prefer = it->second;
        std::optional<PartCache::Got> got = co_await cache->tile(tile, prefer);
        if (got) {
          plat::Response r;
          r.status = 200;
          r.body = std::move(got->bytes);
          co_return r;
        }
      }
      co_return base ? co_await base(std::move(url)) : co_await plat::fetch(std::move(url));
    };
  }
  // the index says what exists: which tiles ever had a version, and the update check reads it too
  [](Game* self, std::shared_ptr<PartCache> cache) -> Task<void> {
    const std::optional<PartIndex> idx = co_await cache->getIndex(0);
    // (the cache was made anew or switched off meanwhile: nothing of this one)
    if (!idx || self->parts != cache) co_return;
    self->partIndex = idx;
    self->versioned = versionedTiles(*idx);
    self->labelTile = "";
    self->checkForNewerParts(*idx);
  }(this, cache)
      .detach();
}

void Game::checkForNewerParts(const PartIndex& idx) {
  const int newest = idx.latest;
  const auto here = std::find_if(idx.files.begin(), idx.files.end(), [newest](const PartEntry& f) { return f.n == newest; });
  if (here == idx.files.end()) return;
  // (the site's own tiles are the "base"; a part newer than that is news)
  if (here->type == "base") return;
  hud->message(tr("devMap.newer", settings.lang, {{"n", static_cast<double>(newest)}, {"type", here->type}}), "");
}

void Game::onTileVersion(const std::string& tile, int part, const std::string& when) {
  if (!parts) return;
  if (when == "next") {
    // remembered: the next time the player drives into this tile's region, that part is
    // preferred over the newest (the choice is one per tile)
    (*pendingParts)[tile] = part;
    hud->message(tr("devMap.next", settings.lang), "");
    return;
  }
  [](Game* self, std::shared_ptr<PartCache> cache, std::string tile, int part) -> Task<void> {
    const std::optional<PartCache::Got> got = co_await cache->tile(tile, part);
    if (self->parts != cache) co_return;
    if (got) self->hud->message(tr("devMap.loadedNow", self->settings.lang, {{"n", static_cast<double>(got->part)}}), "");
    else self->hud->message(tr("devMap.couldNot", self->settings.lang), "");
  }(this, parts, tile, part)
      .detach();
}

void Game::tileVersionsFrame() {
  if (!settings.devMap || !parts || !partIndex) {
    if (!labelTile.empty() || hud->tileLabelFor() != "") hud->setTileVersions("", {});
    labelTile = "";
    return;
  }
  const std::string key = tileKey(gridIndex(mpos[0], TILE), gridIndex(mpos[2], TILE));
  if (key == labelTile) return;
  labelTile = key;
  if (!versioned.count(key)) {
    hud->setTileVersions("", {});
    return;
  }
  // the loaded part of this tile: whichever the cache would pick now
  const int loaded = loadedPartOf(key);
  std::vector<Hud::TileVersionItem> list;
  for (const TileVersion& v : versionsOfTile(*partIndex, key, loaded)) list.push_back({v.label, v.loaded, v.n});
  hud->setTileVersions(key, list);
}

int Game::loadedPartOf(const std::string& key) const {
  if (!parts || !partIndex) return 0;
  std::vector<int> holders;
  for (const PartEntry& f : partIndex->files)
    if (std::find(f.tiles.begin(), f.tiles.end(), key) != f.tiles.end()) holders.push_back(f.n);
  const std::vector<int> held = parts->heldParts();
  for (auto it = holders.rbegin(); it != holders.rend(); ++it)
    if (std::find(held.begin(), held.end(), *it) != held.end()) return *it;
  return 0;
}

}  // namespace fs
