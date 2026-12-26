// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim movie presets layered over Progressive Engine's generic movie tiler (`engine/movie.h`).
 */
#pragma once

#include <string>

#include "engine/movie.h"

namespace fs {

/**
 * 1-click film preset: "Baunatal Red-Zone Tour" – a ready-to-play / ready-to-render `fsscene` v1 document
 * driving the whole Baunatal red-zone all-streets tour (route "baunatalRedZone") on autopilot with a chase camera,
 * starting at Theodor-Heuss-Allee 7 (801, 198) at 14:30 in clear weather, 1920x1080 at 30 fps.
 */
std::string baunatalRedZoneMoviePreset(int width = 1920, int height = 1080, double fps = 30);

/**
 * 1-click FPV acrobatic drone film preset: "Baunatal Red-Zone FPV Drone Film" -
 * a ready-to-play / ready-to-render `fsscene` v1 document driving a 6-DOF one-take
 * flight across all seven Baunatal sectors (implementation in fpv_drone_script.cpp).
 */
std::string baunatalFpvDroneMoviePreset(int width = 1920, int height = 1080, double fps = 60);

}  // namespace fs
