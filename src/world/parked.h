// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/parked.ts @ v1.7.7
/**
 * Static roadside parked cars (`ParkedCar`, `packParked`/`unpackParked`, `parkedOutline`,
 * `carWalls`, `patchCarWalls`) serialized in `.fsb` tile sections `parked` and `parkedK`.
 *
 * Pipeline role & callers (10 source files + 3 tests):
 * - Generated along road parking strips by `worldgen/parking.h`, decoded lazily by
 *   `UnpackedTile::parkedCars()` (`world/tilefmt.h`), rendered as instanced meshes by
 *   `render/parked.cpp`, and modified by editor parking/collision/patch tools
 *   (`editor/tools/parking.cpp`, `collision.cpp`, `place3d.cpp`, `editor/bake.cpp`, `patch/parking.h`).
 *
 * Binary wire layout & collision-wall invariants:
 * - `parked` (`i16[4*N]`): `[dx / 0.02, dz / 0.02, dy / 0.01, wrap(yaw) / 1e-4]` relative
 *   to tile `(cx, cz, yBase)` (`POS_XZ_SCALE`, `POS_Y_SCALE`, `YAW_SCALE = 1e-4 rad`).
 * - `parkedK` (`u8[N]`): `(model << 4) | (colour & 0x0F)` indexing `PARKED_MODELS[4]` and
 *   `PARKED_COLOURS[12]`.
 * - `carWalls()` emits 4 vertical collision wall segments (`[x1, z1, x2, z2, y]`) inset by
 *   5 cm from the car footprint; `patchCarWalls()` diffs edited cars against base cars using
 *   a 12 cm endpoint tolerance to surgically strip removed/moved cars from tile wall buffers.
 */
#pragma once

#include <cstdint>
#include <vector>

namespace fs {

/** One kind of parked car: length, width, height (m). */
struct ParkedModel {
  const char* name;
  double len, wid, hgt;
};

/** The kinds of parked car. */
inline constexpr ParkedModel PARKED_MODELS[] = {
    {"small", 3.9, 1.72, 1.48},
    {"saloon", 4.55, 1.8, 1.45},
    {"estate", 4.75, 1.82, 1.5},
    {"van", 4.95, 1.95, 1.95},
};
inline constexpr int PARKED_MODEL_COUNT = 4;

/** Their colours (sRGB), white, black and silver the most. */
inline constexpr uint32_t PARKED_COLOURS[] = {0xe9e9e6, 0xeeeeea, 0x1c1d20, 0x26272b, 0x9ea2a6, 0xb6b9bc, 0x6c7075, 0x24375e, 0x7a1d1d, 0x2f4b37, 0x8c7b62, 0x3b5f8a};
inline constexpr int PARKED_COLOUR_COUNT = 12;

/** One parked car.  `yaw` as everywhere: 0 facing north, positive turning left. */
struct ParkedCar {
  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
  int model = 0;
  int colour = 0;
};

struct PackedParked {
  std::vector<int16_t> parked;
  std::vector<uint8_t> parkedK;
};

/** The cars of a tile as its two sections (positions relative to the tile centre and height base). */
PackedParked packParked(const std::vector<ParkedCar>& cars, double cx, double cz, double yBase);

/** The cars back from a tile's sections (none: an empty list). */
std::vector<ParkedCar> unpackParked(const std::vector<int16_t>* parked, const std::vector<uint8_t>* parkedK, double cx, double cz, double yBase);

/** The four corners of a car's outline on the ground (flat x, z), shrunk by `inset` all round. */
std::vector<double> parkedOutline(const ParkedCar& c, double inset = 0);

/** Collision walls of a car's outline: x1, z1, x2, z2, base height per side (tools/mapgen/parking.ts carWalls). */
std::vector<float> carWalls(const ParkedCar& c);

/**
 * 2.2 (the world editor): a tile's collision walls (x1, z1, x2, z2, y per wall) when its parked cars are no
 * longer those of its file – `base`, whose walls the map build put among them: the walls of the cars that
 * went (or stand elsewhere now) are taken out, those of the cars that came are added.  `ids`: one number per
 * car of `now` – its place in `base`, or below 0 for a car a patch put there.  False: nothing changed (`out`
 * is not written).
 */
bool patchCarWalls(const std::vector<float>* walls, const std::vector<ParkedCar>& base, const std::vector<ParkedCar>& now, const std::vector<int32_t>& ids, std::vector<float>& out);

}  // namespace fs
