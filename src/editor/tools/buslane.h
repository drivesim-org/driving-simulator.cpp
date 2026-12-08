// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4 (lane u): bus lanes in the editor (docs/EDITOR.md 5.5 "as built (2.4.0, lane u)").  A road's bus lanes are a
 * member of its record (`bl`, world/types.h BusLaneBits) that the section strip sets (editor/tools/section.h: a
 * lane's "bus", "bt", "bc", "br"; the presets "busLanes", "busStreet").  What goes with them into the same step: the
 * sign at the start of each bus lane – Zeichen 245, and under it "Taxi frei" (1026-30) and "Radverkehr frei"
 * (1022-10) as the record says – put up, its plates changed, or taken away with the bus lane.
 */
#pragma once

#include <vector>

#include "patch/format.h"
#include "platform/json.h"

namespace fs {
struct Edge;
}

namespace fs::ed {

class Editor;

/** The plates of a bus lane's sign for these bits: "245", then the plates of whom else it lets on. */
std::vector<std::string> busLanePlates(int bl);

/**
 * The operations that make the signs at the starts of a road's bus lanes what `bl` says when the road's lanes are
 * `lf` / `lb` (a sign found within 40 m of a lane's start, read by who drives it, with a 245: its plates changed or
 * taken away; none: a post put up 3 m into the lane on the right of who drives it).  Only where the tiles are loaded.
 */
std::vector<patch::Op> busLaneSignOps(const Editor& ed, const Edge& e, int bl, int lf, int lb);

}  // namespace fs::ed
