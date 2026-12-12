// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Implementation of `cutsAnew()` (`world/cutsanew.h`): temporarily substitutes proposed
 * `RoadWidths` onto `node.arms`, delegates to `computeJunctionCuts()`, records centimetre-
 * rounded cuts and fillet radii, and restores the original `Arm` structs and `node.fr`.
 */
#include "world/cutsanew.h"

#include "core/js.h"

namespace fs {

CutsAnew cutsAnew(Node& node, const std::vector<RoadWidths>& as) {
  // (the junction's own arms are worked on, and put back as they were)
  std::vector<Arm> kept;
  kept.reserve(node.arms.size());
  for (const Arm* arm : node.arms) kept.push_back(*arm);
  const std::vector<double> fr = node.fr;
  for (Arm* arm : node.arms) {
    for (const RoadWidths& w : as) {
      if (w.edge != arm->edge) continue;
      arm->half = w.width / 2;
      arm->swL = arm->out ? w.swL : w.swR;
      arm->swR = arm->out ? w.swR : w.swL;
    }
  }
  computeJunctionCuts(node);
  CutsAnew out;
  for (const Arm* arm : node.arms) out.cut.push_back(jsRound(arm->cut * 100) / 100);
  for (double r : node.fr) out.fr.push_back(jsRound(r * 100) / 100);
  for (size_t i = 0; i < kept.size(); i++) *node.arms[i] = kept[i];
  node.fr = fr;
  return out;
}

}  // namespace fs
