// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/reality/testpano.ts @ v1.7.7
/**
 * A drawn 360° panorama with a compass rose, for checking the panorama viewer
 * without any real picture (`?reality=test`): the letter in the middle of the
 * view must be the direction the car faces.
 */
#pragma once

#include <optional>

#include "platform/plat.h"

namespace fs {

/** The picture as a file the player might have chosen (a JPEG; none: no 2D canvas, or it could not be encoded). */
std::optional<plat::ChosenFile> makeTestPanorama(double lat, double lon, double heading);

}  // namespace fs
