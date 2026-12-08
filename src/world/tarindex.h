// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/tarindex.ts @ v1.7.7
/**
 * Where the files of a tar archive lie in it – found while the archive
 * streams past, without holding more of it than one header.
 *
 * A map pack (world/mappack.h) is the map.tar of a release, a gigabyte or
 * more, loaded by hand from a file.  It is stored as it comes, byte for byte;
 * all the game needs besides is which file begins where and how long it is.
 * TarIndexer is told every piece of the stream in turn (push) and reports
 * every regular file in it (onEntry): its path, the place of its first byte
 * counted from `base`, and its size.
 *
 * It reads what tar programs write: the old format and ustar (names with a
 * prefix), GNU long names (type L) and pax headers (type x: path, size).
 * Paths lose a leading "./" and the "map/" folder the release packs the map
 * in: "map/tiles/270_458.fsb" is found as "tiles/270_458.fsb".
 *
 * (world/mappart.h has the port's whole-archive reader, readTar, for the small parts of a map.)
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs {

struct TarIndexEntry {
  /** the path of the file within the map ("map.json", "tiles/270_458.fsb") */
  std::string path;
  /** where its first byte lies: `base` plus its place in the archive */
  double offset = 0;
  double size = 0;
};

class TarError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

/** A path as the game asks for it: no "./", no leading slash, no "map/" folder. */
std::string mapPath(const std::string& name);

class TarIndexer {
 public:
  explicit TarIndexer(std::function<void(const TarIndexEntry&)> onEntry, double base = 0);

  /** the place of the next byte pushed: `base` plus what came before */
  double pos = 0;
  /** the archive's end was seen (what comes after it is ignored) */
  bool ended = false;
  /** how many files were reported */
  int count = 0;

  /** the next piece of the stream (throws TarError when it is no tar) */
  void push(const uint8_t* chunk, size_t length);
  void push(const std::vector<uint8_t>& chunk) { push(chunk.data(), chunk.size()); }
  /** The stream is over: was the archive whole?  (throws TarError when not) */
  void finish();

 private:
  std::function<void(const TarIndexEntry&)> onEntry_;
  std::array<uint8_t, 512> header_{};
  size_t have_ = 0;
  /** bytes of the current entry (with its padding) still to come */
  double skip_ = 0;
  /** a long name or pax header being read: its bytes, how many of them are wanted */
  std::optional<std::vector<uint8_t>> meta_;
  size_t metaHave_ = 0;
  char metaKind_ = 0;
  std::optional<std::string> longName_, paxPath_;
  std::optional<double> paxSize_;

  void readHeader();
  void endMeta();
};

}  // namespace fs
