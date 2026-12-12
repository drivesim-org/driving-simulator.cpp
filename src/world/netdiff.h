// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/netdiff.ts @ v1.7.7
/**
 * Compact JSON value-only patch (`NetDiff`) and structural fingerprint verifier for
 * `net.bin.gz` (`world/netfile.h`).
 *
 * Pipeline role & callers (4 source files + 3 tests):
 * - Written into map parts by `editor/bake.cpp` when edits modify only road attributes
 *   (speed limits, `RG` flags, turn types, junction `across` distances, road classes) without
 *   adding/removing/splitting edges, shrinking a ~10 MB `net.bin` update to ~2 KB.
 * - Applied transparently by `PartFiles::bytes("net.bin.gz")` (`world/mappart.cpp`) and
 *   inspected by `tools/dev/world_dump.cpp`.
 *
 * Wire format & structural-safety invariant:
 * - JSON document: `{ "v": 1, "kind": "netdiff", "edges": E, "hash": "<hex>", "set": { "<section>": [[idx, val], ...] } }`.
 * - Permitted mutable value sections: `"wayKind"`, `"waySpeed"`, `"turn"`, `"across"`, `"edgeCls"`.
 * - `fingerprint()` hashes lengths and strided samples (`max(1, size/4096)`) of the 5 structural
 *   arrays (`edgeA`, `edgeB`, `first`, `to`, `polyFirst`) with 32-bit FNV-1a. `applyNetDiff()`
 *   refuses any diff whose edge count or fingerprint disagrees with `base`, and validates every
 *   index before committing mutations so partial/corrupt diffs never corrupt `NetData`.
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "world/netfile.h"

namespace fs {

/** A list of (index, value) pairs – the changed entries of one array. */
using NetChanges = std::vector<std::pair<double, double>>;

/**
 * The changed entries per array (`Changes`): of the arrays whose *values* a correction may
 * change (never their length or order) – wayKind, waySpeed, turn, across, edgeCls –, in the
 * order they were put in.
 */
struct Changes {
  std::vector<std::pair<std::string, NetChanges>> entries;
  /** `set[name]`: null if the array has no changes */
  const NetChanges* find(std::string_view name) const;
  /** `set[name] = pairs` */
  void set(std::string_view name, NetChanges pairs);
};

/** A network diff as it is stored in a part. */
struct NetDiff {
  int v = 1;
  std::string kind = "netdiff";
  /** the number of edges of the net it was made against */
  double edges = 0;
  /** a fingerprint of the structure (see fingerprint) – must match the base to apply */
  std::string hash;
  /** the changed entries, per array */
  Changes set;
};

/** A small string hash of the structure: lengths + a rolling sum of the positional arrays. */
std::string fingerprint(const NetData& d);

/** Is `diff` made against the structure of `base`? */
bool matchesFingerprint(const NetData& base, const NetDiff& diff);

/**
 * The diff of `neu` against `base`: only the entries of the value sections
 * that differ.  Structural differences are not expressible this way – the
 * caller compares `fingerprint` first and ships the whole file instead.
 * (Throws std::runtime_error where an array changed its length.)
 */
NetDiff netDiff(const NetData& base, const NetData& neu);

/**
 * The net of `base` with `diff` applied: a copy of every section, the value
 * sections overwritten at the changed indices.  Throws (std::runtime_error) when the diff was made
 * against another structure (never applies values to the wrong roads).
 *
 * (`base` is taken by value: hand it over with std::move where the old network is not needed any more –
 * it is tens of megabytes.)
 */
NetData applyNetDiff(NetData base, const NetDiff& diff);

/** Pack a diff for a part (the bytes a part stores). */
std::vector<uint8_t> packNetDiff(const NetDiff& diff);

/** Read a diff out of a part's bytes; null when it is not one. */
std::optional<NetDiff> unpackNetDiff(const std::vector<uint8_t>& bytes);

}  // namespace fs
