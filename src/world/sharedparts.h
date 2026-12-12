// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Offline admin/tooling reader and index generator for shared `map-assets` tar archives
 * (`SharedParts`, `SharedPartsFiles`, `assetsIndexEntry`, `partRangeIndex`, `enterRegionPart`).
 *
 * Pipeline role & callers:
 * - Used by `tools/dev/fs_bake.cpp` (`--assets`) and `tools/dev/maptool.cpp` when cutting,
 *   combining, or baking regional maps whose base tiles reside in shared `map-assets/N.tar`
 *   archives rather than inside the region folder itself.
 * - Complements runtime HTTP-Range tile streaming (`world/regiontiles.h`) by generating the
 *   matching `parts/N.json` byte-range index (`partRangeIndex`) and registering newly baked
 *   parts into `map-assets/index.json` and `regions.json` (`enterRegionPart`).
 *
 * Resolution & streaming invariants:
 * - `SharedParts::tile(key)` walks `holders_[key]` from newest part to oldest, lazily
 *   indexing each referenced `.tar` once in 1 MiB streaming chunks via `TarIndexer` (so multi-GB
 *   checkouts never load whole tars into memory) and reading only the exact tile byte slice.
 * - `assetsIndexEntry()` intentionally omits `"maps"` so legacy v1.7.7 clients do not mistake
 *   region-scoped network chunks for site-root map files.
 */
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "platform/json.h"
#include "platform/plat.h"
#include "world/loader.h"

namespace fs {

/** Where a file of a tar lies (bytes from the archive's start). */
struct SharedEntry {
  double offset = 0;
  double size = 0;
};

class SharedParts {
 public:
  /** A part's file by its name in the index ("62.tar"): its entries (path → place; null: the part is not there), and bytes of it. */
  using ListFn = std::function<std::optional<std::map<std::string, SharedEntry>>(const std::string& file)>;
  using ReadFn = std::function<std::optional<Bytes>(const std::string& file, double offset, double size)>;

  /** `index`: map-assets' index.json (`files`: n, file, type, tiles) */
  SharedParts(const Json& index, ListFn list, ReadFn read);

  /** The tile as stored in the newest part that holds it (and is there) – gzipped as the parts keep them; null: none. */
  std::optional<Bytes> tile(const std::string& key);
  /** the parts the index names, oldest first: number and file */
  const std::vector<std::pair<int, std::string>>& files() const { return files_; }
  /** the newest number of the index (its `latest`, or the largest n) */
  int latest() const { return latest_; }
  /** how many tiles were answered, and how many asked for that no part (there) holds */
  int found = 0;
  int missing = 0;

 private:
  std::vector<std::pair<int, std::string>> files_;
  /** tile key → the parts (index into files_) that hold it, oldest first */
  std::map<std::string, std::vector<size_t>> holders_;
  std::map<size_t, std::optional<std::map<std::string, SharedEntry>>> entries_;
  ListFn list_;
  ReadFn read_;
  int latest_ = 0;
};

#ifndef __EMSCRIPTEN__
/** map-assets as a folder: DIR/index.json and the tars beside it (null and why: no index there). */
std::shared_ptr<SharedParts> sharedPartsOnDisk(const std::string& dir, std::string* why = nullptr);
#endif
/** The same out of tars held in memory (by their file name) – for tests. */
std::shared_ptr<SharedParts> sharedPartsInMemory(const Json& index, std::map<std::string, Bytes> tars);

/** A map's files where a tile its folder does not have is had out of the shared parts. */
class SharedPartsFiles : public MapFiles {
 public:
  SharedPartsFiles(std::shared_ptr<MapFiles> base, std::shared_ptr<SharedParts> parts) : base_(std::move(base)), parts_(std::move(parts)) {}
  Task<std::optional<Bytes>> bytes(std::string path) override;

 private:
  std::shared_ptr<MapFiles> base_;
  std::shared_ptr<SharedParts> parts_;
};

/** The entries of a tar's bytes (plain files; long names and pax headers as world/tarindex.h reads them). */
std::map<std::string, SharedEntry> tarEntries(const Bytes& tar);

/**
 * A part made for a region (fs_bake --assets) as map-assets' `index.json` lists it: `{n, file, type, codec, tiles,
 * region}` – the tiles it holds (1.7.7 takes the newest part that holds a tile).  Its other files (the region's chunks,
 * the net diff) are NOT listed under `maps`: 1.7.7 serves a part's `maps` to the site's own map by their path, and a
 * region's `w/50_49.json.gz` is not the site's – the region's map.json lists the part for them (docs/BAKE.md).
 */
Json assetsIndexEntry(int n, const std::string& file, const std::string& type, const std::vector<std::string>& tiles, const std::string& region);
/** The byte-range index of a part (`parts/N.json` of the site, as tools/build-part-index.mjs writes it): {file, bytes, type, codec, tiles: {key: [first byte, length]}}. */
Json partRangeIndex(const Bytes& tar, const std::string& file, const std::string& type);
/**
 * map-assets' index with the entry put in (one of the same n replaced) and `latest` its n; regions.json with the
 * region's `tiles` given the file (once).  False (and why) when either is not what it should be.
 */
bool enterRegionPart(Json& index, Json& regions, const Json& entry, const std::string& region, std::string* why = nullptr);

}  // namespace fs
