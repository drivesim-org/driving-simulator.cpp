// SPDX-License-Identifier: AGPL-3.0-only
#include "game/offlineareas.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_set>

#include "core/date.h"
#include "core/js.h"
#include "geo/utm.h"
#include "platform/json.h"
#include "spatial/mappack.h"

namespace fs {

namespace {

constexpr size_t EST_TRANSIT_BYTES = 420u * 1024u;
constexpr size_t EST_S2_TILE_BYTES = 20u * 1024u;
constexpr size_t EST_DOP_JPEG_BYTES = 68u * 1024u;
constexpr size_t EST_DOP_PNG_BYTES = 145u * 1024u;

std::string nowIsoUtcOffline() {
  const DateFields f = utcFields(plat::dateMs());
  char buf[40];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02dZ",
                f.year, f.month + 1, f.date, f.hours, f.minutes, f.seconds);
  return buf;
}

std::string makeOfflineAreaId() {
  static uint64_t seq = 0;
  return "oa-" + toRadix(static_cast<int64_t>(plat::dateMs()), 36) + "-" + std::to_string(++seq);
}

size_t estimateSatTileBytes(const AerialTile& t) {
  if (t.src == &S2_SOURCE) return EST_S2_TILE_BYTES;
  return t.png ? EST_DOP_PNG_BYTES : EST_DOP_JPEG_BYTES;
}

std::string satBlobKey(const std::string& key) {
  return std::string(OFFLINE_AERIAL_PREFIX) + key;
}

Json savedAreaToJson(const SavedOfflineArea& a) {
  Json o = Json::makeObject();
  o.set("id", a.id);
  o.set("name", a.name);
  o.set("mapName", a.mapName);
  o.set("packId", a.packId);
  o.set("minX", a.bounds.minX);
  o.set("minZ", a.bounds.minZ);
  o.set("maxX", a.bounds.maxX);
  o.set("maxZ", a.bounds.maxZ);
  o.set("areaKm2", a.areaKm2);
  o.set("totalBytes", static_cast<double>(a.totalBytes));
  o.set("mapBytes", static_cast<double>(a.mapBytes));
  o.set("satBytes", static_cast<double>(a.satBytes));
  o.set("mapTileCount", static_cast<double>(a.mapTileCount));
  o.set("chunkCount", static_cast<double>(a.chunkCount));
  o.set("satTileCount", static_cast<double>(a.satTileCount));
  o.set("includeMapAndRouting", a.includeMapAndRouting);
  o.set("includeTransit", a.includeTransit);
  o.set("satTier", a.satTier);
  o.set("savedAtIso", a.savedAtIso);
  o.set("updatedAtIso", a.updatedAtIso);
  Json sk = Json::makeArray();
  for (const std::string& k : a.satKeys) sk.push(k);
  o.set("satKeys", std::move(sk));
  return o;
}

std::optional<SavedOfflineArea> savedAreaFromJson(const Json& o) {
  if (!o.isObject() || !o.at("id").isString() || o.at("id").str.empty()) return std::nullopt;
  SavedOfflineArea a;
  a.id = o.at("id").str;
  a.name = o.at("name").asStr();
  a.mapName = o.at("mapName").asStr();
  a.packId = o.at("packId").asStr();
  a.bounds.minX = o.at("minX").asNum();
  a.bounds.minZ = o.at("minZ").asNum();
  a.bounds.maxX = o.at("maxX").asNum();
  a.bounds.maxZ = o.at("maxZ").asNum();
  a.bounds.normalize();
  a.areaKm2 = o.at("areaKm2").asNum();
  if (a.areaKm2 <= 0.0) a.areaKm2 = a.bounds.areaKm2();
  a.totalBytes = static_cast<size_t>(std::max(0.0, o.at("totalBytes").asNum()));
  a.mapBytes = static_cast<size_t>(std::max(0.0, o.at("mapBytes").asNum()));
  a.satBytes = static_cast<size_t>(std::max(0.0, o.at("satBytes").asNum()));
  a.mapTileCount = static_cast<size_t>(std::max(0.0, o.at("mapTileCount").asNum()));
  a.chunkCount = static_cast<size_t>(std::max(0.0, o.at("chunkCount").asNum()));
  a.satTileCount = static_cast<size_t>(std::max(0.0, o.at("satTileCount").asNum()));
  a.includeMapAndRouting = o.at("includeMapAndRouting").isBool() ? o.at("includeMapAndRouting").boolean : true;
  a.includeTransit = o.at("includeTransit").isBool() ? o.at("includeTransit").boolean : true;
  a.satTier = std::clamp(static_cast<int>(o.at("satTier").asNum()), 0, 3);
  a.savedAtIso = o.at("savedAtIso").asStr();
  a.updatedAtIso = o.at("updatedAtIso").asStr();
  if (a.updatedAtIso.empty()) a.updatedAtIso = a.savedAtIso;
  if (o.at("satKeys").isArray()) {
    for (const Json& k : o.at("satKeys").array) {
      if (k.isString() && !k.str.empty()) a.satKeys.push_back(k.str);
    }
  }
  return a;
}

Task<std::optional<Bytes>> defaultFetchSatTile(const AerialTile&, const std::string& url) {
  plat::Request req;
  req.url = url;
  req.anonymous = true;
  req.timeoutMs = 12000.0;
  const plat::Response res = co_await plat::within(plat::fetch(std::move(req)), 12000.0);
  if (!res.ok() || res.body.empty()) co_return std::nullopt;
  co_return res.body;
}

}  // namespace

std::vector<AerialTile> collectOfflineSatTiles(const RegionExportSource& src, const RegionExportBounds& rawBounds,
                                               int satTier, size_t maxTiles, bool* wasCapped) {
  if (wasCapped) *wasCapped = false;
  RegionExportBounds b = rawBounds;
  b.normalize();
  const int tier = std::clamp(satTier, 0, 3);
  if (tier <= OFFLINE_SAT_OFF || !b.valid() || maxTiles == 0) return {};

  const double e0 = b.minX + src.meta.originE;
  const double e1 = b.maxX + src.meta.originE;
  const double n0 = src.meta.originN - b.maxZ;
  const double n1 = src.meta.originN - b.minZ;

  double south = 90.0, north = -90.0, west = 180.0, east = -180.0;
  for (double fx : {0.0, 0.5, 1.0}) {
    for (double fy : {0.0, 0.5, 1.0}) {
      const auto [lat, lon] = utm32ToLatLon(e0 + (e1 - e0) * fx, n0 + (n1 - n0) * fy);
      south = std::min(south, lat);
      north = std::max(north, lat);
      west = std::min(west, lon);
      east = std::max(east, lon);
    }
  }
  south = std::max(south, -85.0);
  north = std::min(north, 85.0);
  west = std::max(west, -180.0);
  east = std::min(east, 180.0);

  std::vector<AerialTile> out;
  std::unordered_set<std::string> seen;
  const auto pushList = [&](const std::vector<AerialTile>& tiles) {
    for (const AerialTile& t : tiles) {
      const std::string k = aerialKey(t);
      if (!seen.insert(k).second) continue;
      if (out.size() >= maxTiles) {
        if (wasCapped) *wasCapped = true;
        return;
      }
      out.push_back(t);
    }
  };

  // Coarse-to-fine ordering guarantees complete overview coverage even when large boxes reach maxTiles.
  std::vector<int> s2Zooms = {10, 11, 12};
  std::vector<int> dopLevels = {6, 5};
  if (tier >= OFFLINE_SAT_DETAILED) {
    s2Zooms.push_back(13);
    dopLevels.push_back(4);
    dopLevels.push_back(3);
  }
  if (tier >= OFFLINE_SAT_HD) {
    s2Zooms.push_back(14);
    dopLevels.push_back(2);
  }

  if (north > south && east > west) {
    for (int z : s2Zooms) {
      pushList(s2Tiles(z, south, west, north, east));
      if (out.size() >= maxTiles) break;
    }
  }
  for (int lvl : dopLevels) {
    if (out.size() >= maxTiles) break;
    pushList(aerialStateTiles(lvl, e0, n0, e1, n1));
  }
  return out;
}

OfflineAreaEstimate estimateOfflineArea(const RegionExportSource& src, const OfflineAreaOptions& opt) {
  OfflineAreaEstimate est;
  RegionExportBounds b = opt.bounds;
  b.normalize();
  est.areaKm2 = b.areaKm2();

  if (opt.includeMapAndRouting) {
    RegionExportSpec spec;
    spec.bounds = b;
    spec.label = opt.name;
    spec.maxTiles = std::max<size_t>(64, opt.maxMapTiles);
    spec.maxBytes = std::max<size_t>(16u * 1024u * 1024u, opt.maxTotalBytes);
    spec.includeChunks = true;
    spec.includeExtras = opt.includeTransit;
    est.mapEst = estimateRegionExport(src, spec);
    est.mapTileCount = est.mapEst.tileCount;
    est.chunkCount = est.mapEst.chunkCount;
    if (!est.mapEst.empty) {
      est.mapBytes = est.mapEst.estimatedBytes;
      if (opt.includeTransit) est.transitBytes = EST_TRANSIT_BYTES;
    }
  }

  if (opt.satTier > OFFLINE_SAT_OFF) {
    bool capped = false;
    const std::vector<AerialTile> satTiles = collectOfflineSatTiles(src, b, opt.satTier, opt.maxSatTiles, &capped);
    est.satTileCount = satTiles.size();
    est.satCapped = capped;
    for (const AerialTile& t : satTiles) est.satBytes += estimateSatTileBytes(t);
  }

  est.totalBytes = est.mapBytes + est.transitBytes + est.satBytes;
  const bool hasMap = opt.includeMapAndRouting && !est.mapEst.empty;
  const bool hasSat = est.satTileCount > 0;
  est.empty = !hasMap && !hasSat;
  est.exceedsLimit =
      (opt.includeMapAndRouting && (est.mapEst.exceedsTileLimit || est.mapEst.exceedsByteLimit)) ||
      (est.totalBytes > opt.maxTotalBytes);
  return est;
}

std::string suggestOfflineAreaName(const RegionExportSource& src, const RegionExportBounds& rawBounds) {
  RegionExportBounds b = rawBounds;
  b.normalize();
  const double mx = 0.5 * (b.minX + b.maxX);
  const double mz = 0.5 * (b.minZ + b.maxZ);

  const PlaceJson* bestInside = nullptr;
  double bestInsideScore = -1e18;
  const PlaceJson* bestNear = nullptr;
  double bestNearDist = 1e18;

  for (const PlaceJson& p : src.places) {
    if (p.name.empty()) continue;
    const double d = std::hypot(p.x - mx, p.z - mz);
    if (b.contains(p.x, p.z, 250.0)) {
      const double rank = (p.kind == "city" ? 4.0 : p.kind == "town" ? 3.0 : p.kind == "village" ? 2.0 : 1.0);
      const double score = rank * 10000.0 - d;
      if (score > bestInsideScore) {
        bestInsideScore = score;
        bestInside = &p;
      }
    }
    if (d < bestNearDist) {
      bestNearDist = d;
      bestNear = &p;
    }
  }
  if (bestInside) return bestInside->name;
  if (bestNear && bestNearDist < 12000.0) return bestNear->name;
  if (!src.meta.name.empty()) return src.meta.name;
  char buf[48];
  std::snprintf(buf, sizeof buf, "Area %.1fx%.1f km", b.widthM() / 1000.0, b.heightM() / 1000.0);
  return buf;
}

std::vector<SavedOfflineArea> loadOfflineAreas() {
  std::vector<SavedOfflineArea> out;
  const std::optional<std::string> raw = plat::localStorage().getItem(OFFLINE_AREAS_KEY);
  if (!raw || raw->empty()) return out;
  Json arr;
  if (!Json::parse(*raw, arr) || !arr.isArray()) return out;
  for (const Json& el : arr.array) {
    if (std::optional<SavedOfflineArea> a = savedAreaFromJson(el)) {
      out.push_back(std::move(*a));
    }
  }
  return out;
}

void saveOfflineAreas(const std::vector<SavedOfflineArea>& areas) {
  Json arr = Json::makeArray();
  for (const SavedOfflineArea& a : areas) arr.push(savedAreaToJson(a));
  plat::localStorage().setItem(OFFLINE_AREAS_KEY, arr.stringify());
}

size_t totalOfflineAreasBytes(const std::vector<SavedOfflineArea>& areas) {
  size_t total = 0;
  for (const SavedOfflineArea& a : areas) total += a.totalBytes;
  return total;
}

Task<std::optional<Bytes>> lookupOfflineAerialTile(std::string key) {
  if (key.empty()) co_return std::nullopt;
  co_return co_await plat::blobs().get(satBlobKey(key));
}

void installOfflineAerialCacheHook() {
  if (!getOfflineAerialLookup()) {
    setOfflineAerialLookup([](std::string key) { return lookupOfflineAerialTile(std::move(key)); });
  }
}

Task<OfflineAreaSaveResult> downloadAndSaveOfflineArea(const RegionExportSource& src, const OfflineAreaOptions& opt,
                                                       OfflineAreaProgressFn progress,
                                                       std::shared_ptr<bool> cancelled,
                                                       const std::string& replaceAreaId,
                                                       OfflineAreaSatFetchFn fetchSat) {
  OfflineAreaSaveResult out;
  RegionExportBounds bounds = opt.bounds;
  bounds.normalize();
  if (!bounds.valid()) {
    out.error = "invalid selection bounds";
    co_return out;
  }

  OfflineAreaOptions normOpt = opt;
  normOpt.bounds = bounds;
  if (normOpt.name.empty()) normOpt.name = suggestOfflineAreaName(src, bounds);
  const OfflineAreaEstimate est = estimateOfflineArea(src, normOpt);
  if (est.empty) {
    out.error = "nothing selected to download";
    co_return out;
  }
  if (est.exceedsLimit) {
    out.error = "selection exceeds offline area size limit";
    co_return out;
  }

  plat::persistStorage();
  installOfflineAerialCacheHook();

  const std::vector<AerialTile> satTiles =
      (normOpt.satTier > OFFLINE_SAT_OFF)
          ? collectOfflineSatTiles(src, bounds, normOpt.satTier, normOpt.maxSatTiles)
          : std::vector<AerialTile>{};
  const size_t mapWorkTotal = (normOpt.includeMapAndRouting && !est.mapEst.empty)
                                  ? std::max<size_t>(1, est.mapTileCount + est.chunkCount)
                                  : 0;
  const size_t totalSteps = std::max<size_t>(1, mapWorkTotal + satTiles.size());
  size_t accumBytes = 0;

  SavedOfflineArea area;
  area.id = replaceAreaId.empty() ? makeOfflineAreaId() : replaceAreaId;
  area.name = normOpt.name;
  area.mapName = src.meta.name;
  area.bounds = bounds;
  area.areaKm2 = bounds.areaKm2();
  area.includeMapAndRouting = normOpt.includeMapAndRouting && !est.mapEst.empty;
  area.includeTransit = normOpt.includeTransit && area.includeMapAndRouting;
  area.satTier = std::clamp(normOpt.satTier, 0, 3);
  area.savedAtIso = nowIsoUtcOffline();
  area.updatedAtIso = area.savedAtIso;

  // Stage 1: Download & persist 3D map tiles, routing chunks, and transit files as an on-device MapPack.
  if (area.includeMapAndRouting) {
    RegionExportSpec spec;
    spec.bounds = bounds;
    spec.label = area.name;
    spec.maxTiles = std::max<size_t>(64, normOpt.maxMapTiles);
    spec.maxBytes = std::max<size_t>(16u * 1024u * 1024u, normOpt.maxTotalBytes);
    spec.includeChunks = true;
    spec.includeExtras = normOpt.includeTransit;

    RegionExportStats stats;
    Bytes archive = co_await exportMapRegionTar(
        src, spec,
        [&](size_t done, size_t /*total*/, size_t bytes) {
          if (progress) progress("map", std::min(done, mapWorkTotal), totalSteps, bytes);
        },
        cancelled, &stats);
    if (stats.cancelled || (cancelled && *cancelled)) {
      out.cancelled = true;
      co_return out;
    }
    if (archive.empty()) {
      out.error = stats.error.empty() ? "map export failed" : stats.error;
      co_return out;
    }

    if (progress) progress("store", mapWorkTotal, totalSteps, archive.size());
    try {
      const PackInfo info = co_await importMapPackFromTarBytes(
          area.name + ".tar", archive, nullptr, cancelled);
      area.packId = info.id;
      area.mapBytes = archive.size();
      area.mapTileCount = stats.tilesWritten;
      area.chunkCount = stats.chunksWritten;
      accumBytes += archive.size();
      out.tarArchive = std::move(archive);
    } catch (const MapPackError& e) {
      if (e.key == "mapPack.err.cancelled") {
        out.cancelled = true;
      } else {
        out.error = e.what();
      }
      co_return out;
    } catch (const std::exception& e) {
      out.error = e.what();
      co_return out;
    }
  }

  // Stage 2: Cache satellite/aerial tiles directly into `plat::blobs()` under `offline-aerial/<key>`.
  if (!satTiles.empty()) {
    const OfflineAreaSatFetchFn fetcher = fetchSat ? fetchSat : OfflineAreaSatFetchFn(defaultFetchSatTile);
    size_t satDone = 0;
    for (const AerialTile& t : satTiles) {
      if (cancelled && *cancelled) {
        if (!area.packId.empty()) co_await removeMapPack(area.packId);
        out.cancelled = true;
        co_return out;
      }
      const std::string key = aerialKey(t);
      const std::string bkey = satBlobKey(key);
      // Skip network download if this exact tile is already cached on device
      std::optional<Bytes> existing = co_await plat::blobs().get(bkey);
      if (existing && !existing->empty()) {
        area.satBytes += existing->size();
        accumBytes += existing->size();
        area.satKeys.push_back(key);
      } else {
        std::optional<Bytes> data = co_await fetcher(t, aerialUrl(t));
        if (data && !data->empty()) {
          const size_t sz = data->size();
          const bool okPut = co_await plat::blobs().put(bkey, std::move(*data));
          if (okPut) {
            area.satBytes += sz;
            accumBytes += sz;
            area.satKeys.push_back(key);
          }
        }
      }
      satDone++;
      if (progress) progress("sat", mapWorkTotal + satDone, totalSteps, accumBytes);
    }
    area.satTileCount = area.satKeys.size();
  }

  area.totalBytes = area.mapBytes + area.satBytes;
  if (area.packId.empty() && area.satTileCount == 0) {
    out.error = "no offline tiles could be downloaded";
    co_return out;
  }

  // Commit into Saved Offline Areas catalog (and clean up replaced area blobs if updating).
  std::vector<SavedOfflineArea> list = loadOfflineAreas();
  std::optional<SavedOfflineArea> prev;
  if (!replaceAreaId.empty()) {
    for (auto it = list.begin(); it != list.end(); ++it) {
      if (it->id == replaceAreaId) {
        prev = *it;
        area.savedAtIso = it->savedAtIso.empty() ? area.updatedAtIso : it->savedAtIso;
        list.erase(it);
        break;
      }
    }
  }
  list.insert(list.begin(), area);
  saveOfflineAreas(list);

  // Clean up old replaced pack + any obsolete satellite tiles not referenced by any remaining area.
  if (prev) {
    if (!prev->packId.empty() && prev->packId != area.packId) {
      co_await removeMapPack(prev->packId);
    }
    std::unordered_set<std::string> stillUsed;
    for (const SavedOfflineArea& a : list) {
      for (const std::string& k : a.satKeys) stillUsed.insert(k);
    }
    for (const std::string& oldK : prev->satKeys) {
      if (!stillUsed.count(oldK)) co_await plat::blobs().remove(satBlobKey(oldK));
    }
  }

  out.ok = true;
  out.area = std::move(area);
  co_return out;
}

Task<bool> deleteOfflineArea(std::string areaId) {
  std::vector<SavedOfflineArea> list = loadOfflineAreas();
  std::optional<SavedOfflineArea> target;
  for (auto it = list.begin(); it != list.end(); ++it) {
    if (it->id == areaId) {
      target = *it;
      list.erase(it);
      break;
    }
  }
  if (!target) co_return false;

  saveOfflineAreas(list);

  if (!target->packId.empty()) {
    co_await removeMapPack(target->packId);
  }
  std::unordered_set<std::string> stillUsed;
  for (const SavedOfflineArea& a : list) {
    for (const std::string& k : a.satKeys) stillUsed.insert(k);
  }
  for (const std::string& k : target->satKeys) {
    if (!stillUsed.count(k)) co_await plat::blobs().remove(satBlobKey(k));
  }
  co_return true;
}

Task<Bytes> exportSavedOfflineAreaTar(const SavedOfflineArea& area) {
  if (area.packId.empty()) co_return Bytes{};
  co_return co_await readMapPackRawTar(area.packId);
}

}  // namespace fs
