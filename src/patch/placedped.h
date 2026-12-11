// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Placed pedestrians in the editor (2.8.0): an object of kind 'ped' whose member `p` encodes
 * appearance (`look`), behaviour mode (`pose` fixed | `periodic` timed | `zone` bounded area),
 * pose name (`stand` | `sit` | `wave` | `phone` | `watch` | `work` | `lean` | `umbrella`),
 * periodic timing (`iv`, `dur`), and bounded-zone geometry (`shape`, `zr`, `zw`, `zd`, `spd`, `seed`).
 *
 * Uses the exact same TileObject serialization, undo/redo, cross-tile move, pick, and compaction
 * pipeline as garages (patch/garage.h) with zero schema churn.
 */
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "world/tilefmt.h"

namespace fs::patch {

struct PlacedPedSpec {
  /** appearance index: 0..16 civilian European looks, 17 worker (hi-vis), 18 police */
  int look = 0;
  /** 'pose' (always holds pose) | 'periodic' (enters pose periodically) | 'zone' (stays within bounded zone) */
  std::string mode = "pose";
  /** 'stand' | 'sit' | 'wave' | 'phone' | 'watch' | 'work' | 'lean' | 'umbrella' */
  std::string pose = "stand";
  /** periodic mode: seconds between pose episodes (3..60) and duration of each pose (1..30) */
  double interval = 12.0;
  double duration = 5.0;
  /** zone mode: 'circle' (radius `radius`) | 'rect' (`width` × `depth`) */
  std::string shape = "circle";
  double radius = 4.0;
  double width = 6.0;
  double depth = 4.0;
  /** walking speed inside zone (m/s, 0.5..2.0) */
  double speed = 1.15;
  /** deterministic phase / wander seed */
  uint32_t seed = 1;
};

inline bool isPlacedPed(const TileObject& o) { return o.k == "ped"; }

/** Parse `TileObject::p` ("look=3;mode=zone;pose=phone;zr=5;..."). Missing/invalid fields default safely. */
PlacedPedSpec placedPedFrom(const std::string& p);
/** Format compact `key=val;` string (omitting defaults). */
std::string placedPedText(const PlacedPedSpec& s);

const std::vector<std::string>& placedPedModes();
const std::vector<std::string>& placedPedPoses();
const std::vector<std::string>& placedPedShapes();

/** Local axis-aligned bounds for picking & clearance checks (min x,y,z, max x,y,z). */
std::array<double, 6> placedPedBounds(const PlacedPedSpec& s);

/** World-space XZ outline ring (x0,z0,x1,z1,...) of the bounded zone for editor visualization. */
std::vector<double> placedPedZoneOutline(double x, double z, double yaw, const PlacedPedSpec& s);

}  // namespace fs::patch
