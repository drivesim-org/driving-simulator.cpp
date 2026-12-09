// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane perf, docs/PERF-RESEARCH.md §0, issue #8 item 11): a vehicle's parts merged by what draws them.
 *
 * A vehicle is built as it always was – a Group with one Mesh per part (body, glass, lamps, plates …), the parts
 * that move (wheels, doors, wipers) in Groups of their own.  `mergeParts` then folds the group's own meshes that
 * draw alike – the same material, render order, shadow flags – into one mesh each: a traffic car's ~29 draws become
 * ~19 (the wheels stay as they are: they turn).  The picture is the same (tests/perf_bench_realmap_test.cpp
 * compares it).  How a new vehicle declares its parts: docs/VEHICLE-PARTS.md.
 *
 * What is merged: the direct children of the group that are plain meshes (not instanced, no children of their
 * own, one material, the whole geometry drawn, no `onBeforeRender`) and not marked `userData["dynamic"] = 1`
 * (a part the game moves, hides, recolours on its own or finds by name).  Each mesh's own place (position,
 * rotation, scale) is baked into the merged geometry; attributes not all parts have are left out (a part without
 * `uv` and one with it: the merged one has none – so a part whose material reads a texture must not be merged
 * with one that has no `uv`, which `mergeParts` checks).
 *
 * The merged geometries are made once per `key` (the kind of vehicle: its measures and options) and shared by
 * every vehicle of that kind, as the parts' own geometries were.
 */
#pragma once

#include <string>

#include "engine/engine.h"

namespace fs {

/** what `mergeParts` did: meshes before and after */
struct MergedParts {
  int before = 0;
  int after = 0;
};

/**
 * Fold the group's own meshes that draw alike into one each (see above).  `key`: the kind of vehicle – the same key
 * must always come with the same parts in the same order (the materials may differ: a car's own paint).
 * Empty key: nothing is cached.
 */
MergedParts mergeParts(Group& group, const std::string& key);

/** 2.6 lane perf: traffic cars are merged (false: drawn part by part, as before 2.6.x – for comparisons) */
extern bool mergeTrafficCars;

}  // namespace fs
