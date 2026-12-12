// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/facade.ts @ v1.7.7
/**
 * Parametric building-facade attribute compression (`packFaces`, `unpackFaces`, `deriveFace`)
 * eliminating most per-vertex `bldg_a16` (`i16[4]` `[u, v, wallLen, wallHeight]`) payload bytes
 * from urban `.fsb` map tiles.
 *
 * Pipeline role & callers (3 source files + 1 test):
 * - Invoked during building mesh generation (`worldgen/buildings.cpp`) to replace dense
 *   `bldg_a16` sections with compact `bldg_run` (`u16`) + sparse fallback `bldg_uvx` (`i16`).
 * - Invoked lazily on tile load by `UnpackedTile::get("bldg_a16")` (`world/tilefmt.cpp`) to
 *   reconstruct the 4-component shader attribute array directly from quantized `bldg_pos`.
 *
 * Wire encoding & geometric invariants:
 * - Each `bldg_run` entry packs `(vertexCount << 3) | FaceRule` into one `u16` (`MAX_RUN = 8191`).
 * - Rule derivation computes polygon normal via Newell's method on dequantized `bldg_pos`
 *   (`POS_XZ_SCALE = 0.02 m`, `POS_Y_SCALE = 0.01 m`): flat roof (`FACE_ROOF_FLAT`), sloped roof
 *   (`FACE_ROOF_SLOPED`), wall (`FACE_WALL`), or ground-sunk wall (`FACE_WALL_SUNK`, adding
 *   `SINK = 1.6 m` back to base vertices before finding eave height `H`).
 * - `packFaces` groups connected triangles via Union-Find and accepts a rule only if every
 *   reconstructed attribute matches the target within `TOLERANCE = 2` quantized units (4 cm),
 *   otherwise falling back to `FACE_EXPLICIT` stored verbatim in `bldg_uvx`.
 */
#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace fs {

/** FACE */
enum FaceRule : int {
  /** the four numbers of each corner are stored */
  FACE_EXPLICIT = 0,
  /** a level roof: u east, v south */
  FACE_ROOF_FLAT = 1,
  /** a sloping roof: u level along it, v up the slope */
  FACE_ROOF_SLOPED = 2,
  /** a wall: u level along it, v up from its lowest corner */
  FACE_WALL = 3,
  /** a wall whose foot is sunk into the ground (SINK): v counts from where the foot was */
  FACE_WALL_SUNK = 4,
};

/** how far the map build sinks the foot of a wall that stands on the ground into it */
constexpr double SINK = 1.6;

/**
 * The numbers of the corners `first` … `first + n − 1` by a rule, written to
 * `out` (four per corner, at the corner's place in the list).  False if the
 * rule cannot be applied to this face.
 */
bool deriveFace(std::span<const int16_t> pos, size_t first, size_t n, int rule, std::span<int16_t> out);

struct PackedFaces {
  /** per run of corners: corners × 8 + rule */
  std::vector<uint16_t> run;
  /** the four numbers of each corner of the runs without a rule, in their order */
  std::vector<int16_t> uvx;
  /** how many corners were given a rule */
  int ruled = 0;
};

/**
 * For the map build: find the faces of a mesh (triangles that share corners
 * belong together; a face's corners follow each other in the list) and the
 * rule that gives each face's numbers `a16` (four per corner).
 */
PackedFaces packFaces(std::span<const int16_t> pos, std::span<const uint16_t> idx, std::span<const int16_t> a16);
PackedFaces packFaces(std::span<const int16_t> pos, std::span<const uint32_t> idx, std::span<const int16_t> a16);

/** For the game: the four numbers of every corner, from the runs of a tile (`uvx` null: the tile has none). */
std::vector<int16_t> unpackFaces(std::span<const int16_t> pos, std::span<const uint16_t> run, const std::vector<int16_t>* uvx);

}  // namespace fs
