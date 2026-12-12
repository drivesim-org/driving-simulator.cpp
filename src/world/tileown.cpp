// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Implementation of Tile v3 (`TILE_V3`) RLE triangle-ownership encoding, decoding,
 * validation, and mask compaction (`world/tileown.h`).
 *
 * Integrity invariant: `ownerRuns()` verifies both `own->size() % step == 0` and
 * `sum(run.count) * 3 == idx->size()` before accepting an `<layer>_own` section;
 * malformed or stale runs are discarded cleanly so callers fall back to v2 behavior.
 */
#include "world/tileown.h"

namespace fs {

std::string ownSection(std::string_view layer) { return std::string(layer) + "_own"; }

bool ownWide(std::string_view layer) { return layer == "bldg" || layer == "fdet"; }

/** Compress a per-triangle owner vector into RLE runs, splitting if a run would overflow `UINT32_MAX`. */
std::vector<OwnerRun> runsOf(const std::vector<uint64_t>& per) {
  std::vector<OwnerRun> out;
  for (const uint64_t o : per) {
    if (!out.empty() && out.back().owner == o && out.back().count < UINT32_MAX) out.back().count++;
    else out.push_back(OwnerRun{o, 1});
  }
  return out;
}

std::vector<uint64_t> perTriangle(const std::vector<OwnerRun>& runs) {
  std::vector<uint64_t> out;
  for (const OwnerRun& r : runs) out.insert(out.end(), r.count, r.owner);
  return out;
}

/** Serialize RLE runs into a flat `U32` `SectionArray` (2 u32s/run narrow, 3 u32s/run wide). */
SectionArray ownerSection(const std::vector<OwnerRun>& runs, bool wide) {
  std::vector<uint32_t> v;
  v.reserve(runs.size() * (wide ? 3 : 2));
  for (const OwnerRun& r : runs) {
    if (wide) v.push_back(static_cast<uint32_t>(r.owner >> 32));
    v.push_back(static_cast<uint32_t>(r.owner & 0xffffffffu));
    v.push_back(r.count);
  }
  return SectionArray(std::move(v));
}

/**
 * Decode and validate `<layer>_own` against `<layer>_idx` from an `UnpackedTile`.
 * Returns an empty vector if either section is missing, misaligned, or its triangle sum
 * does not match `idx->size() / 3`.
 */
std::vector<OwnerRun> ownerRuns(UnpackedTile& tile, std::string_view layer) {
  const SectionArray* own = tile.get(ownSection(layer));
  const SectionArray* idx = tile.get(std::string(layer) + "_idx");
  if (!own || !idx) return {};
  const size_t step = ownWide(layer) ? 3 : 2;
  const size_t n = own->size();
  if (n % step) return {};
  std::vector<OwnerRun> out;
  uint64_t total = 0;
  for (size_t i = 0; i + step <= n; i += step) {
    OwnerRun r;
    r.owner = step == 3 ? (static_cast<uint64_t>(own->at(i)) << 32) | static_cast<uint64_t>(own->at(i + 1)) : static_cast<uint64_t>(own->at(i));
    r.count = static_cast<uint32_t>(own->at(i + step - 1));
    total += r.count;
    out.push_back(r);
  }
  // (runs that are not of these triangles: none – the layer is read as v2 has it)
  if (total * 3 != idx->size()) return {};
  return out;
}

std::vector<OwnerRun> keptRuns(const std::vector<OwnerRun>& runs, const std::vector<bool>& kept) {
  std::vector<uint64_t> per = perTriangle(runs), out;
  for (size_t t = 0; t < per.size() && t < kept.size(); t++)
    if (kept[t]) out.push_back(per[t]);
  return runsOf(out);
}

}  // namespace fs
