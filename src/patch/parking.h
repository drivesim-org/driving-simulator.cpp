// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Parking areas and single bays (docs/EDITOR.md 5.8 "Parking"; lane B, slice R4).
 *
 * A parking area is an `area` operation whose rule has `parking` – an object:
 *
 *   {"kind": "car" | "bus" | "disabled",   what the bays are for (absent: car)
 *    "angle": 90 | 60 | 0,                  side by side, at an angle, one behind the other along the rows (absent: 90)
 *    "dir": radians,                        the way the rows run (absent: along the longest side of the outline)
 *    "dis": n,                              bays for the disabled among those of a car park (absent: none)
 *    "q": 0 … 1,                            the share of the bays a car stands in (absent: 0.6)
 *    "lines": false,                        no lines painted (absent: painted)
 *    "one": true}                           a single bay: the outline is the bay itself
 *
 * The outline is filled with rows of bays as they fit – a row along the outline's longest side, then the aisle, then
 * two rows back to back, an aisle … –, so the same rule gives the same bays in every game; a rebuilt map does not
 * move them.  (2.6: a bay's corner may lie a hand's breadth beyond the outline, the rows begin at the side they run
 * along – or, where they were turned, where the most bays fit: a small or skewed field tapped by hand gets its bays.)  What the game makes of them: the ground inside is asphalt (the tiles' cover raster, as the map's own
 * car parks are), the bays' lines and the pictograms of disabled and bus bays are painted (editor/tools/
 * parkingmarks.h), cars stand in a share of them – parked cars of the tiles' lists, with their collision walls –
 * and a disabled or bus bay has its sign (314 with 1044-10 / 1010-57).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "platform/json.h"
#include "world/parked.h"
#include "world/tilefmt.h"

namespace fs::patch {

/** the `ed` of the cars and signs a parking area puts into a tile: not to be changed one by one (as patch/apply.h ED_UNKNOWN) */
inline constexpr int32_t ED_PARKING = -1;

/** what a bay is for */
inline constexpr int BAY_CAR = 0, BAY_BUS = 1, BAY_DISABLED = 2;

/** One bay: its middle, the way a car in it faces (yaw: 0 north, + to the left), its width and length (m), what it is for. */
struct ParkBay {
  double x = 0;
  double z = 0;
  double yaw = 0;
  double w = 2.5;
  double len = 5;
  int kind = BAY_CAR;
  /** the side of the bay a car drives in by: +1 its front edge lies in the way the car faces … −1 behind it (a bay along the row: 0) */
  int open = -1;
  /** the four corners on the ground (x, z, …): front left, front right, back right, back left, as the car faces */
  std::vector<double> corners() const;
};

/** Is an area's rule a parking area (or a single bay)? */
bool isParking(const Json& rule);
/** BAY_CAR … for "car" | "bus" | "disabled" */
int bayKind(const std::string& name);
const char* bayKindName(int kind);

/** The bays of a parking area: its outline (x, z, …) and its rule's `parking` object. */
std::vector<ParkBay> parkingBays(const std::vector<double>& ring, const Json& parking);

/**
 * In which bays of the area `p` ("<patch id>:<its id>") a car stands – one flag per bay, the same in every game:
 * the share's part of the car bays (rounded; at least one where any were asked for), a third of that of the bays
 * for the disabled, none of the bus bays.
 */
std::vector<char> baysTaken(const std::string& p, const std::vector<ParkBay>& bays, double share);

/**
 * What a parking area puts into a tile's lists: the cars in its bays and the signs of its disabled and bus bays
 * whose middle lies in the tile (cx, cz the tile's middle, `size` its side).  The things it adds are not the
 * patch's to change one by one: their `ed` is -1 (a car's number in `carIds` too).  `ground(x, z)`: the terrain.
 * Returns whether anything of the area lies in the tile.
 */
bool parkingIntoTile(const std::string& p, const std::vector<double>& ring, const Json& parking, double cx, double cz, double size, std::vector<ParkedCar>& cars,
                     std::vector<int32_t>& carIds, std::vector<SignPost>& signs, const std::function<double(double x, double z)>& ground,
                     const std::vector<float>* trees = nullptr, const std::vector<TileObject>* objects = nullptr);
/**
 * (2.6 fix – the look check saw two cars of a field in each other and one in a tree) Would a car standing at (x, z)
 * facing `yaw` overlap another car of `cars` (each as a car's box), a tree or bush of `trees` (x, y, z, … five
 * numbers a tree) or a thing of `objects`?  The cars a parking area puts down are left out where it would.
 */
bool carBlocked(double x, double z, double yaw, const std::vector<ParkedCar>& cars, const std::vector<float>* trees, const std::vector<TileObject>* objects);

}  // namespace fs::patch
