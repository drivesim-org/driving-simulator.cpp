// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/mappack.ts @ v1.7.7
/**
 * Map packs: a map loaded by hand from files and kept in the browser.
 *
 * The map the site serves is the one it was built with.  A bigger or another
 * one can be had as files of a release on GitHub (map.tar, or its parts
 * map.tar.00, map.tar.01, …, perhaps with tiles-patch.tar and small files
 * such as timetable.json.gz beside it) – but a page cannot fetch those
 * itself (GitHub sends them without CORS headers), so the player downloads
 * them and picks them here.
 *
 * They are stored as they come, in pieces of a few megabytes, in the device's
 * store for large files (plat::blobs – IndexedDB in the browser, which every
 * browser has, phones too, and which keeps big blobs on disk): the archives'
 * bytes one after the other, and an index of where each file of the map lies
 * in them (world/tarindex.h reads it while the bytes stream past – nothing near
 * the size of the map is ever held in memory).  The parts of a split archive
 * are put together in the order of their numbers; archives picked besides
 * (tiles-patch.tar) come after the map and win where they hold the same file;
 * any other file is a file of the map by its own name.  .gz archives are
 * inflated on the way in.
 *
 * The game reads the chosen pack in place of the site's map (game/app.cpp: the map's
 * files and the tiles): addresses under the map folder are answered from it,
 * everything else from the network.  A file the pack does not have is "not there"
 * (404), not one of the site's map – that would belong to another map.
 *
 * (The port's: the pieces are exactly PIECE bytes each – the last one less – so a file's bytes are found
 * by arithmetic; the developer mode's delivery of tiles from map parts, useTileSource/siteBytes of the
 * original, belongs to the tile versions of world/mappart.h.)
 */
#pragma once

#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "core/task.h"
#include "platform/plat.h"

namespace fs {

/** what is known of a stored map */
struct PackInfo {
  std::string id;
  /** the names of the files it was made of (shortened) */
  std::string name;
  /** bytes stored */
  double size = 0;
  /** files of the map in it */
  double files = 0;
  /** when it was stored (ISO) */
  std::string stored;
  /** the map's own name and build (map.json meta), if it says */
  std::optional<std::string> map;
  int pieces = 0;
};

/** why a map could not be stored: an i18n key of the reason (mapPack.err.*), and what was said besides */
class MapPackError : public std::runtime_error {
 public:
  const std::string key;
  explicit MapPackError(const std::string& key_, const std::string& detail = "") : std::runtime_error(detail.empty() ? key_ : detail), key(key_) {}
};

/** the size of a stored piece */
constexpr double PACK_PIECE = 8 << 20;

/** The maps stored in this device, the newest first. */
Task<std::vector<PackInfo>> listMapPacks();
/** Remove a stored map (and give its space back). */
Task<void> removeMapPack(std::string id);
/** How much this site keeps in the device, and may keep (bytes) – none if the device does not say. */
Task<std::optional<plat::StorageRoom>> storageEstimate();

/** A stored map, opened: its files by path. */
class MapPack {
 public:
  const PackInfo info;
  MapPack(PackInfo info, std::map<std::string, std::pair<double, double>> index);

  bool has(const std::string& path) const { return index_.count(path) > 0; }
  /** a file of the map (still as stored: gzip stays gzip), or none */
  Task<std::optional<Bytes>> file(std::string path);

 private:
  std::map<std::string, std::pair<double, double>> index_;
  /** the pieces read last (a tile is a few kilobytes of one: the piece is kept for the next) */
  std::list<std::pair<int, std::shared_ptr<const Bytes>>> recent_;
  Task<std::shared_ptr<const Bytes>> piece(int n);
};

/** Open a stored map – none if there is no such one (any more). */
Task<std::shared_ptr<MapPack>> openMapPack(std::string id);

/** The stored map the game reads now, if it reads one. */
std::shared_ptr<MapPack> activeMapPack();
/**
 * Read the map under `base` (the address of the site's map folder) from the
 * stored map `id` from now on – or from the network ('' or a map that is not
 * there any more: then false).
 */
Task<bool> useMapPack(std::string id, std::string base);
/** The address of the map folder the active pack answers for ('' none). */
const std::string& activeMapPackBase();
/**
 * fetch – but a file of the map from the stored map while one is in use (200 with its bytes,
 * 404 when the pack has not got it); every other address from the network.
 */
Task<plat::Response> mapFetch(plat::Request request);

// ------------------------------------------------------------------ storing

/** How the picked files are taken: archives (a split one as its parts in order) and loose files. */
struct PackSource {
  /** 'tar' | 'file' */
  std::string kind;
  std::vector<plat::ChosenFile> files;
  /** a loose file: its path in the map */
  std::string path;
  bool gzip = false;
};

/** Sort the picked files into what is to be read, in order. */
std::vector<PackSource> packSources(const std::vector<plat::ChosenFile>& files);
/** Do the parts of a split archive follow each other without a gap (00, 01, 02, …)?  The name of the one missing. */
std::optional<std::string> missingPart(const std::vector<PackSource>& sources);

/**
 * Store a map from the picked files.  `progress(read, total)` in bytes of the
 * files; `cancelled` is looked at between pieces.  Throws a MapPackError (with the
 * key of its reason) when it cannot.
 */
Task<PackInfo> importMapPack(std::vector<plat::ChosenFile> files, std::function<void(double read, double total)> progress,
                             std::shared_ptr<bool> cancelled = nullptr);

}  // namespace fs
