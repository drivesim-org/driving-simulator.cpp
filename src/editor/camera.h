// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim map-scale adapter over Progressive Engine's 4-mode `fs::worldedit::EditCamera`.
 */
#pragma once

#include "worldedit/camera.h"

namespace fs::ed {

class EditCamera : public fs::worldedit::EditCamera {
 public:
  EditCamera() {
    dist = 60.0;
    pitch = 0.9;
    minDist = MIN_DIST;
    maxDist = MAX_DIST;
  }
};

}  // namespace fs::ed
