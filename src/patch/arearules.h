// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The areas with rules of the patches in use (docs/EDITOR.md 3.3 `area`, 5.7; lane C, S7): an
 * outline on the ground and what holds inside it.  Rules that are attributes of roads (zone,
 * limit, built-up, lit, access, who may not use them) and of the tiles' lists (no trees) are
 * the applier's business (patch/apply.cpp) – they are in the records by the time anybody reads
 * them.  The others are asked for here, by place:
 *
 *   traffic   how much traffic there is where the player is, as a factor of the setting (0 … 2)
 *   people    … how many people on foot
 *
 * An area that a later operation deleted (`del` with a ref to it) is none.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "patch/apply.h"

namespace fs::patch {

struct AreaRule {
  /** "<patch id>:<the area's id>" – how a ref names it */
  std::string p;
  /** its outline: x, z, … (world metres), and the box round it */
  std::vector<double> ring;
  double x0 = 0, z0 = 0, x1 = 0, z1 = 0;
  /** its rules: an object ("zone": 30, "urban": true, "traffic": 0.5 …) */
  Json rule;
  /** of one of the player's own patches (or of the work in progress), not of the map's index */
  bool mine = false;

  bool contains(double x, double z) const;
};

/** Every area of the set's patches, in the order they apply – without those a later operation deleted. */
std::vector<AreaRule> areaRulesOf(const PatchSet& set);

/** The areas of a set, asked by place (made anew when the set changed: `sync`). */
class AreaRules {
 public:
  std::vector<AreaRule> list;

  /** Follows the set (cheap when nothing changed).  Returns whether the list was made anew. */
  bool sync(const PatchSet& set);
  /**
   * A factor by place: the value of the rule `name` of the last area round (x, z) that has one
   * (the later patch wins, as with every rule) – `otherwise` where none has.
   */
  double factor(const char* name, double x, double z, double otherwise = 1) const;

 private:
  uint64_t version_ = ~0ull;
};

/** The middle of an outline (the mean of its corners) and the area it encloses (m²). */
void ringMiddle(const std::vector<double>& ring, double& x, double& z);
double ringArea(const std::vector<double>& ring);

}  // namespace fs::patch
