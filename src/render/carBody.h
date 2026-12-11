// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Procedural car body: a lofted compact hatchback shell built from a handful
 * of cross-section parameters.  No model files – the same builder makes the
 * player's driving-school car and the traffic cars.
 *
 * Car frame: origin on the ground under the middle of the wheelbase,
 * +X right, +Y up, -Z forward (so the bonnet points to -Z).
 *
 * Origin: src/render/carBody.ts @ v1.7.7
 */
#pragma once

#include <array>
#include <functional>
#include <vector>

#include "engine/engine.h"

namespace fs {

// --- 2.6 lane cars ---
/**
 * The shape of a body beyond its measures – where the windscreen and the roof begin and end, the heights of
 * the belt line, the bonnet and the boot, how upright the flanks are, and the lamps on its flat nose and tail
 * faces.  The defaults are the shape every body had before (the driving-school compact, the traffic's estate and
 * saloon): a CarDims without a shape is built exactly as it was.  The real cars of issue #9 have their own
 * (render/carshapes.h).  Heights in metres above the ground, lengths along the car.
 */
struct BodyShape {
  /** names the shape (part of the shell cache's key); empty for the default */
  const char* id = "";
  /** belt line (window sills) as a share of the height */
  double belt = 0.655;
  /** foot of the windscreen behind the front axle, and how far the windscreen reaches back to the roof */
  double cowl = 0.36;
  double screen = 0.74;
  /** the roof's rear edge and the top of the tail (where the rear window meets it) behind the rear axle; NaN: the tail's own rule */
  double roofRear = __builtin_nan("");
  double tailTop = __builtin_nan("");
  /** the boot's (the tail's) top above the belt line; NaN: the tail's own rule (saloon 4 cm, else 2 cm) */
  double bootRise = __builtin_nan("");
  /** heights of the nose's top: at its tip, 9 cm and 36 cm behind it, and over the front axle */
  double nose0 = 0.66;
  double nose1 = 0.72;
  double nose2 = 0.785;
  double bonnet = 0.88;
  /** half widths of the flat nose and tail faces (share of the half width); the tail face's top below the boot's */
  double noseW = 0.8;
  double tailW = 0.72;
  double tailDrop = 0.2;
  /** the widest crease of the flanks along the cabin; the roof's width (scales its share of the width) */
  double crease = 0.63;
  double roofW = 1;
  /** a lamp on a flat end face: its width and height, its middle's distance from the centre line (share of the half width) and height */
  struct Lamp {
    double w = 0;
    double h = 0;
    double x = 0;
    double y = 0;
  };
  /** the lamps and the grille on the flat end faces (true), or the generic boxes as before (false) */
  bool faceLamps = false;
  Lamp head;
  Lamp blink;
  Lamp tail;
  Lamp tailBlink;
  Lamp reverse;
  Lamp grille;
  /** the heights the lettering strips span on the nose and on the tail */
  double letterFront[2] = {0.455, 0.625};
  double letterRear[2] = {0.435, 0.595};
  /** 3.0.0: right rear door is a sliding cargo/van door (pops out +X then slides back +Z along rail) */
  bool slidingRightDoor = false;
};
// --- lane cars: end ---

struct CarDims {
  double length = 0;
  double width = 0;
  double height = 0;
  double wheelbase = 0;
  double track = 0;
  double wheelRadius = 0;
  double tyreWidth = 0;
  double frontOverhang = 0;
  /** 0 = hatchback, 1 = estate/van-like long roof, 2 = saloon boot */
  int tail = 0;
  /** (2.6 lane cars) the body's own shape; null: the default (BodyShape{}) */
  const BodyShape* shape = nullptr;
};

inline const CarDims COMPACT_DIMS = {
    .length = 4.28,
    .width = 1.79,
    .height = 1.46,
    .wheelbase = 2.63,
    .track = 1.54,
    .wheelRadius = 0.316,
    .tyreWidth = 0.205,
    .frontOverhang = 0.88,
    .tail = 0,
};

struct CarShell {
  GeometryPtr paint;
  GeometryPtr glass;
  GeometryPtr trim;
  /** inward-facing copy of the opaque shell below the windows: floor, flanks, bulkheads */
  GeometryPtr lining;
  /** the same for the roof and the pillars between the windows */
  GeometryPtr headliner;
  /** A pillars along the windscreen edges: the faces seen from outside (body colour) … */
  GeometryPtr pillars;
  /** … and their trim towards the cabin */
  GeometryPtr pillarTrim;
  /** z of front and rear axle, bumper tips, cabin landmarks */
  double zFront = 0;
  double zRear = 0;
  double zAxleF = 0;
  double zAxleR = 0;
  double zCowl = 0;
  double zRoofFront = 0;
  double zRoofRear = 0;
  /** middle of the B pillar and where the rear window meets the boot */
  double zPillarB = 0;
  double zTail = 0;
  double halfWidth = 0;
  double beltY = 0;
  double roofY = 0;
  /** height of the windscreen's lower edge at its corners and in the middle */
  double cowlY = 0;
  double cowlCrownY = 0;
  /** right-hand outline [x, y] of the flat nose and tail faces (the bumpers), bottom → top */
  std::vector<std::array<double, 2>> noseOutline;
  std::vector<std::array<double, 2>> tailOutline;
};

/** `[number, number, number]` */
using Vec3 = std::array<double, 3>;

/**
 * Collects the triangles of a hand-built part (pillar, dashboard, seat …) and
 * shades it: smooth where neighbouring faces meet at a shallow angle, a sharp
 * edge where they do not.  Rounded shapes can then be drawn with few triangles
 * without looking faceted.
 */
class Sculpt {
 public:
  /** Corners counter-clockwise as seen from the visible side. */
  Sculpt& tri(const Vec3& a, const Vec3& b, const Vec3& c);

  Sculpt& quad(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d);

  /**
   * Skin over closed rings (each ring the same number of points), visible from
   * outside – or from inside with `inward` (a recess) –, optionally with the
   * two ends closed.
   */
  Sculpt& tube(const std::vector<std::vector<Vec3>>& rings, bool capStart = false, bool capEnd = false, bool inward = false);

  /** Skin over open rows of points; `facing` is a direction its visible side looks to. */
  Sculpt& sheet(const std::vector<std::vector<Vec3>>& rows, const Vec3& facing);

  /** A flat polygon as a fan around its middle, looking towards `facing`. */
  Sculpt& fan(const std::vector<Vec3>& ring, const Vec3& facing);

  /** Non-indexed geometry with normals; faces meeting at more than `creaseDeg` keep a sharp edge. */
  GeometryPtr build(double creaseDeg = 40) const;

 private:
  std::vector<double> p_;
};

/**
 * The outline of a body across the car at z, as its shell is built: the
 * right-hand points [x, y] from the middle of the floor out over the sill,
 * the flank, the belt line and the edge of the roof (or of the bonnet and
 * the boot) to the middle of the top – for what is fixed to the surface
 * (render/cardetail.ts).  Straight between the points; the left side is the
 * mirror image.
 */
std::function<std::vector<std::array<double, 2>>(double z)> bodyProfile(const CarDims& d);

CarShell buildCarShell(const CarDims& d);

/** what buildWheel answers */
struct WheelGeometry {
  GeometryPtr tyre;
  GeometryPtr rim;
};

/** A wheel lying along the X axis (rotate about X to spin). */
WheelGeometry buildWheel(const CarDims& d);

}  // namespace fs
