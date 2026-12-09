// SPDX-License-Identifier: AGPL-3.0-only
/**
 * An object's place in 3D (2.6, lane p – docs/EDITOR.md 5.8.1): what its record says – x, y (the ground), z, `dy` above
 * it, `yaw`, `pitch`, `roll` (Euler YXZ: turned, then tipped forwards, then sideways), `s` and `sx` / `sy` / `sz` – as
 * the box it fills in the world.  One piece of arithmetic for the picture (render/props.cpp), the collisions
 * (patch/assets.h `modelShape`), the editor's pick and its assisted placing (editor/tools/assist.h).
 */
#pragma once

#include <array>

#include "world/tilefmt.h"

namespace fs::patch {

using Vec3 = std::array<double, 3>;

/** A box in the world, turned any way. */
struct ObjectBox {
  /** its middle */
  Vec3 c{0, 0, 0};
  /** half its size along its own x, y, z axes */
  Vec3 h{0, 0, 0};
  /** its own axes in the world (unit vectors) */
  std::array<Vec3, 3> axis{Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
  /** the lowest and the highest height it reaches */
  double lo() const;
  double hi() const;
  /** half of what it covers along a direction of the world (a unit vector) */
  double reach(const Vec3& dir) const;
};

/** The axes of a thing turned by yaw, pitch and roll (radians): where its own x, y, z point in the world. */
std::array<Vec3, 3> objectAxes(double yaw, double pitch = 0, double roll = 0);

/**
 * The bounds of an object's shape in its own metres, not sized: min x, y, z, max x, y, z.  A thing drawn with a model
 * the game knows: the model's; else `fallback` (a prop's shape – the caller knows it; none: half a metre square, a
 * metre high).
 */
std::array<double, 6> objectBounds(const TileObject& o, const std::array<double, 6>* fallback = nullptr);

/** The box an object fills in the world – its bounds (`bounds`: these instead) sized, turned and put at its place and height. */
ObjectBox objectBox(const TileObject& o, const std::array<double, 6>* fallback = nullptr, const std::array<double, 6>* bounds = nullptr);

/** A place of the object's own metres (not sized) in the world. */
Vec3 objectPoint(const TileObject& o, const Vec3& own);

/**
 * Do two boxes come nearer to each other than the clearances – `clear` metres along the world's x, y (up), z (0: they
 * may touch, not overlap)?  (The separating-axis test on boxes grown by half the clearance each.)
 */
bool boxesTooNear(const ObjectBox& a, const ObjectBox& b, const Vec3& clear = {0, 0, 0});

/** Where a ray (origin, unit direction) enters a box: the distance along it (negative: it misses, or the box lies behind). */
double rayBox(const Vec3& origin, const Vec3& dir, const ObjectBox& box);

}  // namespace fs::patch
