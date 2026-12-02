// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Snapping (docs/EDITOR.md 4.8; lane C, S6): what a place that is tapped or dragged in the editor
 * clings to – a junction, a corner of an outline, the middle or the edge of a road, a step of
 * the angle to the piece drawn before, a grid.  Each is a switch of one sheet; with none on, a
 * place is where the finger is.  (Things always stand on the ground: that is no switch.)
 */
#pragma once

#include <string>
#include <vector>

#include "world/world.h"

namespace fs::ed {

inline constexpr const char* SNAP_KEY = "fahrsim2.editor.snap";

struct SnapSettings {
  /** the grid's step in metres (0: off; 0.1, 0.5, 1) */
  double grid = 0;
  /** the middle lines of roads; the edges of their carriageways; the junctions */
  bool lines = false;
  bool edges = false;
  bool nodes = false;
  /** the corners of outlines (areas, the one being drawn) */
  bool corners = false;
  /** the step of the angle between the piece before and the new one, in degrees (0: off; 90, 15, 5) */
  double angle = 0;

  bool any() const { return grid > 0 || lines || edges || nodes || corners || angle > 0; }
  /** as kept on the device, and back (what is not understood: off) */
  std::string toText() const;
  static SnapSettings fromText(const std::string& text);
};

struct Snapped {
  double x = 0;
  double z = 0;
  /** what it clings to: '' nothing | 'node' | 'corner' | 'line' | 'edge' | 'angle' | 'grid' */
  const char* to = "";
};

/**
 * Where a place (x, z) is put with these settings.  `reach`: how near (m) something has to be to be clung to –
 * a finger's width on the ground.  `corners`: the corners of the outlines there are (x, z, …).  `before`: the
 * places of the line being drawn so far (x, z, …) – the angle's steps count from its last piece (from north
 * with one place only).  Of several things within reach the first of: a junction, a corner, a road's middle,
 * a road's edge; else the angle's step; else the grid.
 */
Snapped snapPlace(const World* world, const SnapSettings& s, double x, double z, double reach, const std::vector<double>& corners = {}, const std::vector<double>& before = {});

}  // namespace fs::ed
