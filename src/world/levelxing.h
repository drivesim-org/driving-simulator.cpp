// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/levelxing.ts @ v1.7.7
/**
 * Railway & tramway level-crossing equipment resolver (`taggedAt`, `equipmentFor`) following
 * German EBO and StVO section 19 right-of-way conventions.
 *
 * Pipeline role & callers:
 * - Queried by `sim/levelcrossing.h` whenever a `CrossingJson` of kind `XING_RAIL` or
 *   `XING_TRAM` is instantiated to decide whether barriers (`none`/`half`/`full`), signals
 *   (`none`/`yellowRed` Lichtzeichen / `blink` legacy Blinklicht), and bells are rendered
 *   and animated, or whether only a St Andrew's cross (Zeichen 201) governs the crossing.
 *
 * Matching & fallback heuristics:
 * - Matches `(x, z)` against `LEVEL_CROSSING_DATA` via a 100 m spatial hash within `reach = 8 m`.
 * - Signalized tram crossings (`control == 's' && !rail`) defer entirely to the junction's
 *   road traffic lights (`none`/`none`/no bell).
 * - When untagged, railway crossings on roads with `tier >= 3` (tertiary+) default to half
 *   barriers + `yellowRed` + bell; `tier >= 2` (residential/unclassified) default to `blink` +
 *   bell; minor tracks/service roads and tram crossings default to St Andrew's cross only.
 */
#pragma once

#include <optional>
#include <string>

namespace fs {

/** 'none' | 'half' | 'full' */
using Barrier = std::string;
/** the yellow and then red lights of today, the red flashing light of older crossings, or none: 'none' | 'yellowRed' | 'blink' */
using LightKind = std::string;

struct Equipment {
  Barrier barrier = "none";
  LightKind light = "none";
  bool bell = false;
  /** a crossing of a railway (else of a tramway) */
  bool rail = false;
  /** whether the tags of the map said what it has (else it is guessed from the road) */
  bool mapped = false;
};

/** What the map says of a crossing (letters as in levelcrossings.data.h). */
struct XingTags {
  char barrier = '-';
  char light = '-';
  char bell = '-';
  char control = '-';
};

/** The tags of the map for the crossing at (x, z): the nearest record within `reach` metres, or none. */
std::optional<XingTags> taggedAt(double x, double z, double reach = 8);

/**
 * What the crossing at (x, z) is equipped with: a crossing of a railway
 * (`rail`) or of a tramway, on a road of priority tier `tier`
 * (CLASS_TIER) – the map's tags where it has them, else a guess.
 */
Equipment equipmentFor(double x, double z, bool rail, double tier, const std::optional<XingTags>& tags);
inline Equipment equipmentFor(double x, double z, bool rail, double tier) { return equipmentFor(x, z, rail, tier, taggedAt(x, z)); }

}  // namespace fs
