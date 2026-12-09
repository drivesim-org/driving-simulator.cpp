// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The picture of a garage (2.6, lane g – patch/garage.h; docs/EDITOR.md 5.8.2): floor, walls with the doors' openings,
 * the walls between the bays, a roof (flat, one slope, a gable), a lamp under each bay's ceiling, and the doors – each
 * its own parts, put where they are when the door is so far open (`pose`): an up-and-over door's panel tips up under
 * the lintel, a sectional door's sections run up and back under the ceiling, a roller door's curtain goes up into its
 * box, two leaves swing out.  Walls and doors in their colours, or with a picture (a texture asset, lane t's).
 *
 * And for any model that opens (TileObject::op): where its object stands when it is so far open (`poseOpening`).
 *
 * (New in 2.6: there is no file of the original.)
 */
#pragma once

#include <memory>
#include <vector>

#include "engine/engine.h"
#include "patch/garage.h"
#include "world/tilefmt.h"

namespace fs {

class GarageModel {
 public:
  /** at the thing's place, turned and sized as it is; add it to the scene */
  const std::shared_ptr<Group> root = make<Group>();
  const patch::GarageSpec spec;

  explicit GarageModel(const TileObject& o);

  /** how many doors it has */
  int doors() const { return static_cast<int>(doors_.size()); }
  /** Door `bay` shown `v` open (0 shut … 1 open). */
  void pose(int bay, double v);
  /** how far open a door was last shown */
  double shown(int bay) const { return bay >= 0 && bay < doors() ? doors_[static_cast<size_t>(bay)].v : 0; }
  /** where the lower edge of door `bay`'s panel is now, in the world (for tests: the door seen moving) */
  Vector3 doorEdge(int bay);

 private:
  struct Door {
    /** the moving parts (a panel; four sections; a curtain; two leaves) */
    std::vector<std::shared_ptr<Group>> parts;
    double v = -1;
  };
  std::vector<Door> doors_;
};

/** Where a thing that opens stands when it is `v` open (0 … 1): its place, turn and size put into `node` (the object drawn for it). */
void poseOpening(Object3D& node, const TileObject& o, double v);
/** … the thing as a record that far open – its place and yaw moved (for its box in the collisions; a turn round an axis that is not upright: unchanged). */
TileObject openedObject(const TileObject& o, double v);

}  // namespace fs
