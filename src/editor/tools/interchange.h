// SPDX-License-Identifier: AGPL-3.0-only
/**
 * An interchange from one tap (docs/EDITOR.md 5.5 "as built (2.5.0, lane z)"): where a motorway's two carriageways
 * cross a road, a **diamond** – on each side a slip road leaves the carriageway before the crossing, meets the road
 * crossed at a junction beside the motorway, and goes on from that junction back onto the carriageway after the
 * crossing.  Each side is drawn as one line (Editor::roadLine, slip roads, joining what it meets): its start and end
 * cut the carriageway (a diverge and a merge – the applier's roles), its middle the road crossed (a junction with
 * four arms).
 */
#pragma once

#include <string>
#include <vector>

#include "world/world.h"

namespace fs::ed {

struct InterchangePlan {
  bool ok = false;
  /** 'crossing' | 'room' when not */
  std::string why;
  /** where the motorway's middle crosses the road */
  double x = 0, z = 0;
  /** the two sides' lines (x, z, …), each from the carriageway before the crossing over the road crossed back onto it */
  std::vector<std::vector<double>> sides;
  // --- 2.6.x roads: shapes beyond the diamond ---
  /**
   * the loops (x, z, …): a half cloverleaf has on each side the loop from the road crossed onto the carriageway (in the
   * quarter before the crossing), a cloverleaf also the loop from the carriageway onto the road crossed (in the quarter
   * after it) – each turning right through three quarters of a circle, joining the road crossed beside the motorway
   */
  std::vector<std::vector<double>> loops;
  // --- roads: end ---
};

// --- 2.6.x roads ---
/** an interchange's shape: the diamond (2.5.0), a half cloverleaf, a cloverleaf */
enum class InterchangeShape { Diamond = 0, HalfClover = 1, Clover = 2 };
/** the loops' radii that are tried (m), and their limit (km/h) */
inline constexpr double INTERCHANGE_LOOP_R[] = {32, 40, 50};
inline constexpr double INTERCHANGE_LOOP_LIMIT = 40;
// --- roads: end ---

/** The motorway crossing nearest (x, z) within `reach` m – none: `why` 'crossing'.  (2.6.x roads: of a shape – 'room' where its loops do not fit.) */
InterchangePlan planInterchange(const World& w, double x, double z, double reach = 120, InterchangeShape shape = InterchangeShape::Diamond);

/** How far before (after) the crossing the slip roads leave (join) the carriageway, and how far beside it they meet the road crossed, that are tried (m). */
inline constexpr double INTERCHANGE_ALONG[] = {260, 320, 400};
inline constexpr double INTERCHANGE_BESIDE[] = {45, 60, 80, 110, 150, 190, 230};

}  // namespace fs::ed
