// SPDX-License-Identifier: AGPL-3.0-only
#include "world/mapexport.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <unordered_set>

#include "geo/utm.h"
#include "world/mappart.h"
#include "world/worldjson.h"

namespace fs {

namespace {

constexpr size_t TAR_BLOCK = 512;
constexpr size_t DEFAULT_TILE_BYTES = 96u * 1024u;
constexpr size_t DEFAULT_CHUNK_BYTES = 220u * 1024u;
constexpr size_t BASE_ARCHIVE_OVERHEAD = 48u * 1024u;
constexpr size_t MAX_ENUM_CELLS = 250000u;

void writeOctal(uint8_t* dst, size_t width, uint64_t val) {
  if (width == 0) return;
  std::string s(width - 1, '0');
  for (size_t i = width - 1; i-- > 0 && val > 0; val >>= 3) {
    s[i] = static_cast<char>('0' + (val & 7u));
  }
  std::memcpy(dst, s.data(), width - 1);
  dst[width - 1] = 0;
}

void writeSizeField(uint8_t* dst, size_t width, uint64_t val) {
  // Standard 11-digit octal fits up to 8 GiB - 1; fall back to GNU base-256 for larger payloads.
  if (val < (1ULL << 33)) {
    writeOctal(dst, width, val);
    return;
  }
  std::memset(dst, 0, width);
  dst[0] = 0x80;
  for (size_t i = width; i-- > 1; val >>= 8) {
    dst[i] = static_cast<uint8_t>(val & 0xffu);
  }
}

std::string normalizeTarPath(const std::string& raw) {
  std::string p = raw;
  for (char& c : p) {
    if (c == '\\') c = '/';
  }
  while (p.size() >= 2 && p[0] == '.' && p[1] == '/') p.erase(0, 2);
  while (!p.empty() && p[0] == '/') p.erase(0, 1);
  return p;
}

bool endsWithStr(std::string_view s, std::string_view suf) {
  return s.size() >= suf.size() && s.substr(s.size() - suf.size()) == suf;
}

std::string formatAreaTag(const RegionExportBounds& b) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.1fx%.1f km", b.widthM() / 1000.0, b.heightM() / 1000.0);
  return std::string(buf);
}

std::string slugify(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool prevDash = true;
  for (unsigned char uc : text) {
    if (std::isalnum(uc)) {
      out.push_back(static_cast<char>(std::tolower(uc)));
      prevDash = false;
    } else if (!prevDash) {
      out.push_back('-');
      prevDash = true;
    }
    if (out.size() >= 48) break;
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  return out.empty() ? "region" : out;
}

size_t paddedTarEntryBytes(size_t payloadBytes) {
  const size_t padded = ((payloadBytes + TAR_BLOCK - 1) / TAR_BLOCK) * TAR_BLOCK;
  return TAR_BLOCK + padded;
}

RegionExportBounds resolveBounds(const RegionExportSource& src, const RegionExportSpec& spec) {
  if (!spec.useLatLon) {
    RegionExportBounds b = spec.bounds;
    b.normalize();
    return b;
  }
  const auto proj = [&](double lat, double lon) -> std::pair<double, double> {
    if (src.latLonToWorld) return src.latLonToWorld(lat, lon);
    return latLonToWorld(lat, lon);
  };
  const double lat0 = std::min(spec.minLat, spec.maxLat);
  const double lat1 = std::max(spec.minLat, spec.maxLat);
  const double lon0 = std::min(spec.minLon, spec.maxLon);
  const double lon1 = std::max(spec.minLon, spec.maxLon);
  const std::pair<double, double> corners[4] = {
      proj(lat0, lon0),
      proj(lat0, lon1),
      proj(lat1, lon0),
      proj(lat1, lon1),
  };
  RegionExportBounds b;
  b.minX = b.maxX = corners[0].first;
  b.minZ = b.maxZ = corners[0].second;
  for (int i = 1; i < 4; i++) {
    b.minX = std::min(b.minX, corners[i].first);
    b.maxX = std::max(b.maxX, corners[i].first);
    b.minZ = std::min(b.minZ, corners[i].second);
    b.maxZ = std::max(b.maxZ, corners[i].second);
  }
  b.normalize();
  return b;
}

}  // namespace

// -----------------------------------------------------------------------------
// TarWriter
// -----------------------------------------------------------------------------

void TarWriter::appendHeader(const std::string& rawPath, size_t size, char typeflag, uint64_t mtime, uint32_t mode) {
  std::string path = rawPath;
  std::string name = path;
  std::string prefix;

  if (typeflag == '0' && path.size() > 100) {
    bool splitOk = false;
    // Try POSIX ustar prefix (<=155) + '/' + name (<=100)
    const size_t maxCut = std::min<size_t>(path.size() - 1, 155);
    for (size_t cut = maxCut; cut > 0; cut--) {
      if (path[cut] == '/' && cut <= 155 && (path.size() - cut - 1) <= 100 && (path.size() - cut - 1) > 0) {
        prefix = path.substr(0, cut);
        name = path.substr(cut + 1);
        splitOk = true;
        break;
      }
    }
    if (!splitOk) {
      // Fallback: GNU LongLink ('L') metadata block followed by truncated header name
      Bytes longPayload(path.begin(), path.end());
      longPayload.push_back(0);
      const std::string longLinkName = std::string("././") + '@' + "LongLink";
      appendHeader(longLinkName, longPayload.size(), 'L', 0, 0644);
      buf_.insert(buf_.end(), longPayload.begin(), longPayload.end());
      const size_t rem = longPayload.size() % TAR_BLOCK;
      if (rem != 0) buf_.insert(buf_.end(), TAR_BLOCK - rem, 0);
      name = path.substr(0, 100);
      prefix.clear();
    }
  }

  uint8_t h[TAR_BLOCK];
  std::memset(h, 0, sizeof h);
  std::memcpy(h + 0, name.data(), std::min<size_t>(name.size(), 100));
  writeOctal(h + 100, 8, mode & 07777u);
  writeOctal(h + 108, 8, 0);
  writeOctal(h + 116, 8, 0);
  writeSizeField(h + 124, 12, static_cast<uint64_t>(size));
  writeOctal(h + 136, 12, mtime);
  // Checksum placeholder: 8 ASCII spaces while computing unsigned byte sum
  std::memset(h + 148, ' ', 8);
  h[156] = static_cast<uint8_t>(typeflag);
  // POSIX ustar magic ("ustar\0") + version ("00")
  std::memcpy(h + 257, "ustar", 6);
  h[263] = '0';
  h[264] = '0';
  std::memcpy(h + 265, "drivesim", 8);
  std::memcpy(h + 297, "drivesim", 8);
  if (!prefix.empty()) {
    std::memcpy(h + 345, prefix.data(), std::min<size_t>(prefix.size(), 155));
  }

  uint32_t sum = 0;
  for (size_t i = 0; i < TAR_BLOCK; i++) sum += h[i];
  // Standard ustar checksum format: 6 octal digits, NUL, space
  char chk[8];
  std::snprintf(chk, sizeof chk, "%06o", sum);
  std::memcpy(h + 148, chk, 6);
  h[154] = 0;
  h[155] = ' ';

  buf_.insert(buf_.end(), h, h + TAR_BLOCK);
}

void TarWriter::addFile(const std::string& path, const uint8_t* data, size_t size, uint64_t mtime, uint32_t mode) {
  if (finished_) return;
  const std::string clean = normalizeTarPath(path);
  if (clean.empty()) return;
  appendHeader(clean, size, '0', mtime, mode);
  if (size > 0 && data != nullptr) {
    buf_.insert(buf_.end(), data, data + size);
  }
  const size_t rem = size % TAR_BLOCK;
  if (rem != 0) buf_.insert(buf_.end(), TAR_BLOCK - rem, 0);
  count_++;
}

Bytes TarWriter::finish() {
  if (!finished_) {
    buf_.insert(buf_.end(), TAR_BLOCK * 2, 0);
    finished_ = true;
  }
  return std::move(buf_);
}

// -----------------------------------------------------------------------------
// RegionExportBounds & Estimation
// -----------------------------------------------------------------------------

void RegionExportBounds::normalize() {
  if (minX > maxX) std::swap(minX, maxX);
  if (minZ > maxZ) std::swap(minZ, maxZ);
}

bool RegionExportBounds::valid() const {
  return std::isfinite(minX) && std::isfinite(maxX) && std::isfinite(minZ) && std::isfinite(maxZ) &&
         maxX > minX && maxZ > minZ;
}

std::string exportTarFilename(const std::string& mapName, const std::string& label) {
  std::string basis = !label.empty() ? label : mapName;
  if (!mapName.empty() && !label.empty() && label.find(mapName) == std::string::npos) {
    basis = mapName + "-" + label;
  }
  return "drivesim-offline-" + slugify(basis) + ".tar";
}

RegionExportEstimate estimateRegionExport(const RegionExportSource& src, const RegionExportSpec& spec) {
  RegionExportEstimate est;
  est.bounds = resolveBounds(src, spec);
  if (!est.bounds.valid()) return est;
  est.areaKm2 = est.bounds.areaKm2();

  const double tileSize = src.tileGrid.size > 0.0 ? src.tileGrid.size : TILE;
  const double x0 = src.tileGrid.size > 0.0 ? src.tileGrid.x0 : -GRID_OFFSET;
  const double z0 = src.tileGrid.size > 0.0 ? src.tileGrid.z0 : -GRID_OFFSET;

  const double eps = 1e-6;
  const double fx0 = std::floor((est.bounds.minX - x0) / tileSize);
  const double fx1 = std::floor((std::max(est.bounds.minX, est.bounds.maxX - eps) - x0) / tileSize);
  const double fz0 = std::floor((est.bounds.minZ - z0) / tileSize);
  const double fz1 = std::floor((std::max(est.bounds.minZ, est.bounds.maxZ - eps) - z0) / tileSize);

  const double nx = fx1 - fx0 + 1.0;
  const double nz = fz1 - fz0 + 1.0;
  if (!(nx > 0.0 && nz > 0.0)) return est;
  if (nx * nz > static_cast<double>(MAX_ENUM_CELLS)) {
    est.tileCount = static_cast<size_t>(std::min(nx * nz, 1e9));
    est.estimatedBytes = est.tileCount * paddedTarEntryBytes(DEFAULT_TILE_BYTES);
    est.empty = false;
    est.exceedsTileLimit = true;
    est.exceedsByteLimit = est.estimatedBytes > spec.maxBytes;
    return est;
  }

  const int ix0 = static_cast<int>(fx0);
  const int ix1 = static_cast<int>(fx1);
  const int iz0 = static_cast<int>(fz0);
  const int iz1 = static_cast<int>(fz1);

  size_t tileBytes = 0;
  for (int iz = iz0; iz <= iz1; iz++) {
    for (int ix = ix0; ix <= ix1; ix++) {
      if (src.tileGrid.has && !src.tileGrid.has(ix, iz)) continue;
      est.tiles.emplace_back(ix, iz);
      size_t sz = DEFAULT_TILE_BYTES;
      if (src.tileBytesEstimate) {
        const std::string key = std::to_string(ix) + "_" + std::to_string(iz);
        if (std::optional<size_t> exact = src.tileBytesEstimate(key)) sz = *exact;
      }
      tileBytes += paddedTarEntryBytes(sz);
    }
  }
  est.tileCount = est.tiles.size();

  if (spec.includeChunks && !est.tiles.empty()) {
    std::set<std::pair<int, int>> chunkSet;
    if (src.chunkGrid) {
      const int cx0 = gridIndex(est.bounds.minX, CHUNK);
      const int cx1 = gridIndex(std::max(est.bounds.minX, est.bounds.maxX - eps), CHUNK);
      const int cz0 = gridIndex(est.bounds.minZ, CHUNK);
      const int cz1 = gridIndex(std::max(est.bounds.minZ, est.bounds.maxZ - eps), CHUNK);
      if (cx0 <= cx1 && cz0 <= cz1 &&
          static_cast<double>(cx1 - cx0 + 1) * static_cast<double>(cz1 - cz0 + 1) <= 10000.0) {
        for (int cz = cz0; cz <= cz1; cz++) {
          for (int cx = cx0; cx <= cx1; cx++) {
            if (src.chunkGrid->has(cx, cz)) chunkSet.emplace(cx, cz);
          }
        }
      }
    } else {
      for (const auto& [ix, iz] : est.tiles) {
        const double midX = x0 + (static_cast<double>(ix) + 0.5) * tileSize;
        const double midZ = z0 + (static_cast<double>(iz) + 0.5) * tileSize;
        chunkSet.emplace(gridIndex(midX, CHUNK), gridIndex(midZ, CHUNK));
      }
    }
    est.chunks.assign(chunkSet.begin(), chunkSet.end());
  }
  est.chunkCount = est.chunks.size();

  est.empty = est.tileCount == 0;
  est.estimatedBytes = est.empty ? 0u : (BASE_ARCHIVE_OVERHEAD + tileBytes + est.chunkCount * paddedTarEntryBytes(DEFAULT_CHUNK_BYTES));
  est.exceedsTileLimit = (spec.maxTiles > 0 && est.tileCount > spec.maxTiles);
  est.exceedsByteLimit = (spec.maxBytes > 0 && est.estimatedBytes > spec.maxBytes);
  return est;
}

// -----------------------------------------------------------------------------
// Asynchronous Offline `.tar` Region Export
// -----------------------------------------------------------------------------

Task<Bytes> exportMapRegionTar(const RegionExportSource& src, const RegionExportSpec& spec, ExportProgressFn progress,
                               std::shared_ptr<bool> cancelled, RegionExportStats* stats) {
  RegionExportStats localStats;
  RegionExportStats& st = stats ? *stats : localStats;
  st = RegionExportStats{};

  const RegionExportEstimate est = estimateRegionExport(src, spec);
  const std::string areaTag = !spec.label.empty() ? spec.label : formatAreaTag(est.bounds);
  st.filename = exportTarFilename(src.meta.name, areaTag);
  st.tilesRequested = est.tileCount;

  if (est.empty) {
    st.error = "No map tiles overlap the selected area.";
    co_return Bytes{};
  }
  if (est.exceedsTileLimit) {
    st.error = "Selected area exceeds the maximum tile limit.";
    co_return Bytes{};
  }
  if (est.exceedsByteLimit) {
    st.error = "Selected area exceeds the maximum offline archive size limit.";
    co_return Bytes{};
  }
  if (!src.fetchTile) {
    st.error = "No tile source is available for export.";
    co_return Bytes{};
  }

  static const std::vector<std::string> OPTIONAL_EXTRAS = {
      "timetable.json.gz",
      "stops.json.gz",
      "rails.json.gz",
      "lines.json.gz",
      "buslines.json.gz",
      "air.json.gz",
      "far.bin.gz",
  };

  const size_t extraSteps = (spec.includeExtras && src.fetchMapFile) ? OPTIONAL_EXTRAS.size() : 0;
  const size_t chunkSteps = (spec.includeChunks && src.fetchMapFile) ? est.chunks.size() : 0;
  const size_t totalSteps = est.tiles.size() + chunkSteps + extraSteps;
  size_t doneSteps = 0;
  size_t runningBytes = BASE_ARCHIVE_OVERHEAD;

  struct PackedItem {
    std::string path;
    Bytes bytes;
  };
  std::vector<PackedItem> packedTiles;
  packedTiles.reserve(est.tiles.size());
  std::vector<std::pair<int, int>> writtenTiles;
  writtenTiles.reserve(est.tiles.size());

  // 1. Fetch all overlapping 500 m `.fsb` tiles (preserving exact raw/gzipped tile bytes)
  for (const auto& [ix, iz] : est.tiles) {
    if (cancelled && *cancelled) {
      st.cancelled = true;
      st.error = "Export cancelled.";
      co_return Bytes{};
    }
    const std::string key = std::to_string(ix) + "_" + std::to_string(iz);
    std::optional<Bytes> raw = co_await src.fetchTile(key);
    doneSteps++;
    if (raw && !raw->empty()) {
      const size_t entryCost = paddedTarEntryBytes(raw->size());
      if (spec.maxBytes > 0 && runningBytes + entryCost > spec.maxBytes) {
        st.error = "Offline export exceeded maximum archive size cap.";
        co_return Bytes{};
      }
      runningBytes += entryCost;
      packedTiles.push_back({"tiles/" + key + ".fsb", std::move(*raw)});
      writtenTiles.emplace_back(ix, iz);
    }
    if (progress) progress(doneSteps, totalSteps, runningBytes);
  }

  if (writtenTiles.empty()) {
    st.error = "Failed to fetch any tiles in the selected area.";
    co_return Bytes{};
  }

  // 2. Fetch overlapping 4 km road-network chunks (`w/<cx>_<cz>.json.gz`)
  std::vector<PackedItem> packedChunks;
  std::vector<std::pair<int, int>> writtenChunks;
  if (spec.includeChunks && src.fetchMapFile) {
    packedChunks.reserve(est.chunks.size());
    writtenChunks.reserve(est.chunks.size());
    for (const auto& [cx, cz] : est.chunks) {
      if (cancelled && *cancelled) {
        st.cancelled = true;
        st.error = "Export cancelled.";
        co_return Bytes{};
      }
      const std::string path = "w/" + std::to_string(cx) + "_" + std::to_string(cz) + ".json.gz";
      std::optional<Bytes> raw = co_await src.fetchMapFile(path);
      doneSteps++;
      if (raw && !raw->empty()) {
        Bytes stored = (!plat::isGzip(*raw) && endsWithStr(path, ".gz")) ? gzipBytes(*raw) : std::move(*raw);
        const size_t entryCost = paddedTarEntryBytes(stored.size());
        if (spec.maxBytes == 0 || runningBytes + entryCost <= spec.maxBytes) {
          runningBytes += entryCost;
          packedChunks.push_back({path, std::move(stored)});
          writtenChunks.emplace_back(cx, cz);
        }
      }
      if (progress) progress(doneSteps, totalSteps, runningBytes);
    }
  }

  // 3. Fetch optional region-level transit/timetable assets when available and within byte budget
  std::vector<PackedItem> packedExtras;
  if (spec.includeExtras && src.fetchMapFile) {
    for (const std::string& extraPath : OPTIONAL_EXTRAS) {
      if (cancelled && *cancelled) {
        st.cancelled = true;
        st.error = "Export cancelled.";
        co_return Bytes{};
      }
      std::optional<Bytes> raw = co_await src.fetchMapFile(extraPath);
      doneSteps++;
      if (raw && !raw->empty()) {
        Bytes stored = (!plat::isGzip(*raw) && endsWithStr(extraPath, ".gz")) ? gzipBytes(*raw) : std::move(*raw);
        const size_t entryCost = paddedTarEntryBytes(stored.size());
        if (spec.maxBytes == 0 || runningBytes + entryCost <= spec.maxBytes) {
          runningBytes += entryCost;
          packedExtras.push_back({extraPath, std::move(stored)});
        }
      }
      if (progress) progress(doneSteps, totalSteps, runningBytes);
    }
  }

  // 4. Synthesize trimmed `map.json` (`MapIndexJson`) preserving projection, filtered spawns & tight tile/chunk grids
  MapIndexJson idx;
  idx.version = 2;
  idx.meta = src.meta;
  const std::string baseName = src.meta.name.empty() ? "DriveSim Map" : src.meta.name;
  idx.meta.name = baseName + " (" + areaTag + ")";
  idx.meta.minX = est.bounds.minX;
  idx.meta.maxX = est.bounds.maxX;
  idx.meta.minZ = est.bounds.minZ;
  idx.meta.maxZ = est.bounds.maxZ;
  if (idx.meta.tileSize <= 0.0) idx.meta.tileSize = src.tileGrid.size > 0.0 ? src.tileGrid.size : TILE;

  for (const PlaceJson& p : src.places) {
    if (est.bounds.contains(p.x, p.z, 250.0)) idx.places.push_back(p);
  }
  for (const SpawnJson& sp : src.spawns) {
    if (est.bounds.contains(sp.x, sp.z, 0.0)) idx.spawns.push_back(sp);
  }
  if (idx.spawns.empty()) {
    const double midX = 0.5 * (est.bounds.minX + est.bounds.maxX);
    const double midZ = 0.5 * (est.bounds.minZ + est.bounds.maxZ);
    std::optional<SpawnJson> snapped;
    if (src.snapCenterSpawn) {
      snapped = src.snapCenterSpawn(midX, midZ);
      if (snapped && !est.bounds.contains(snapped->x, snapped->z, 0.0)) snapped.reset();
    }
    if (snapped) {
      if (snapped->name.empty()) snapped->name = areaTag;
      idx.spawns.push_back(std::move(*snapped));
    } else {
      SpawnJson center;
      center.name = areaTag;
      center.x = midX;
      center.z = midZ;
      center.yaw = 0.0;
      center.kind = "street";
      center.rough = true;
      idx.spawns.push_back(std::move(center));
    }
  }
  if (src.yard && est.bounds.contains(src.yard->x, src.yard->z, 0.0)) {
    idx.yard = src.yard;
  }

  idx.tiles = GridSet::of(writtenTiles).toJSON();
  if (!writtenChunks.empty()) {
    idx.chunks = GridSet::of(writtenChunks).toJSON();
  } else {
    // Keep a valid empty chunk grid anchored at the bbox chunk corner
    const int cx0 = gridIndex(est.bounds.minX, CHUNK);
    const int cz0 = gridIndex(est.bounds.minZ, CHUNK);
    idx.chunks = GridSet(cx0, cz0, 0, 0).toJSON();
  }
  idx.nodes = src.mapNodes;
  idx.edges = src.mapEdges;

  const std::string mapJsonText = jsonText(idx);
  const uint64_t mtime = static_cast<uint64_t>(std::max(0.0, plat::dateMs() / 1000.0));

  // 5. Assemble final POSIX ustar archive (`map.json` first, then tiles, chunks, extras)
  TarWriter writer;
  writer.addTextFile("map.json", mapJsonText, mtime);
  for (const PackedItem& item : packedTiles) writer.addFile(item.path, item.bytes, mtime);
  for (const PackedItem& item : packedChunks) writer.addFile(item.path, item.bytes, mtime);
  for (const PackedItem& item : packedExtras) writer.addFile(item.path, item.bytes, mtime);

  Bytes archive = writer.finish();
  st.tilesWritten = writtenTiles.size();
  st.chunksWritten = writtenChunks.size();
  st.extrasWritten = packedExtras.size();
  st.totalBytes = archive.size();
  if (progress) progress(totalSteps, totalSteps, archive.size());
  co_return archive;
}

}  // namespace fs
