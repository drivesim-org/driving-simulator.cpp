// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The map's own buildings kept (docs/EDITOR.md 4.8 "Buildings kept as they are", 2.6.0 lane b; the user's request 7:
 * "I can not add a door to an existing house"): until 2.6.0 every change of a building of the map made it anew by the
 * map's extrusion of its outline – its measured roof became a gable, a hip or a lid, its measured details went.  A
 * building whose record says `keep` stays what the tile has of it:
 *
 *  - its triangles are found in the tile's own mesh "bldg" (`bakedOwners`: those in its outline or on it; of a wall on
 *    a line it shares with a neighbour the one that faces out of it; and the roof's triangles that hang on those – an
 *    overhang, its boards and its edge, however far out), with their styles, colours and facade numbers, and its
 *    measured details in the tile's "fdet";
 *  - they are drawn again as they are, or – where the record's outline is the measured one moved, turned or made
 *    longer or wider, its `h` and `r` other heights – carried along (`raiseKept`): every corner by the outline's own
 *    map, the walls stretched to the new eaves, the roof above them to the new ridge, the facade numbers with them (so
 *    the shader lays the windows out to the new sizes);
 *  - what is added – doors, windows, balconies, shop fronts (the wall's details as geometry, among the windows the map
 *    draws there: `KeptWalls::windows`), other materials and pictures (editor/tools/building_paint.h) – goes onto
 *    these walls.
 *
 * The tile's own triangles of such a building are masked (editor/tools/baked.h `maskBaked` asks `bakedFaces`), the
 * kept ones are part of the tile's overlays like those of a building made anew – so a bake writes them as it finds them.
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "editor/tools/building.h"
#include "render/tiles.h"
#include "worldgen/buildings.h"

namespace fs::ed {

/**
 * Whose a triangle of a tile's own building mesh is: per triangle of the whole index the place in `rings` (outlines of
 * the tile by their numbers) of its building, -1: none of them.  `style` (four per corner: the mesh's "astyle"; null:
 * a mesh of pictures – what does not stand upright is roof).
 */
std::vector<int> bakedOwners(const LoadedTile& tile, const BufferAttribute& pos, const BufferAttribute& idx, const BufferAttribute* style, const std::vector<size_t>& rings);

/** what a mask knows a triangle by: its middle (world metres, to the millimetre) and the way it faces */
uint64_t faceKey(double x, double y, double z, double nx, double ny, double nz);

/**
 * The triangles of the tile's own mesh of a layer ("bldg", or the "skin:<asset>" of a bake) that are those buildings',
 * as `faceKey`s – what `TileManager::maskFaces` is to take out.
 */
std::unordered_set<uint64_t> bakedFaces(const LoadedTile& tile, const std::string& layer, const std::vector<size_t>& rings);

/** A building as the tile has it: corners in world metres with their four bytes and four facade numbers (metres), triangles; its measured details. */
struct BakedHouse {
  std::vector<double> pos, a8, a16;
  std::vector<uint32_t> idx;
  /** the details: three corners a triangle, r, g, b per corner */
  std::vector<double> dpos, dcol;
  bool any() const { return !idx.empty(); }
};
/** … of each of `rings` (one pass over the tile's mesh) */
std::vector<BakedHouse> bakedHouses(const LoadedTile& tile, const std::vector<size_t>& rings);

/**
 * Is an outline the measured one moved, turned, made longer or wider – every corner within 6 cm of where one map of
 * the plane puts the measured corner?  Then the building can be kept in that shape.
 */
bool keepFits(const std::vector<double>& measured, const std::vector<double>& now);

/**
 * A kept building raised into `ts` (the tile of its outline's middle): the tile's own triangles of it, carried to the
 * record's outline and heights, its walls and roof in other styles and colours where the record says others than were
 * measured, the details of its walls that have any of their own (`BuildingSpec::detailedWall`) as geometry – the
 * measured details the tile has of it stay, but for those where something new lies.  `spec.kept` is filled.  False,
 * nothing raised: the tile has no triangles of it, or its outline is no longer the measured one's shape – it is to be
 * made anew.  `base`: its foot (the lowest ground at its corners).
 */
bool raiseKept(const LoadedTile& tile, size_t ring, const BakedHouse& house, BuildingSpec& spec, const std::function<double(double x, double z)>& ground, gen::BldgTileSet& ts, double* base = nullptr);

/** What a kept building's walls are in the map (null: it cannot be kept) – for the wall view, before anything is drawn. */
std::shared_ptr<const KeptWalls> keptWallsOf(const LoadedTile& tile, size_t ring, const BuildingSpec& spec, const std::function<double(double x, double z)>& ground);

/**
 * Per triangle of a building's run of a mesh (indices `i0` … the end): the wall of the outline it is part of – the
 * side its middle lies on (to 35 cm) that it faces out of; -1: a roof's, or a wall on none of the sides (a dormer's
 * cheek, a wall round a yard).
 */
std::vector<long> wallsOfTriangles(const gen::MeshAcc& m, size_t i0, const std::vector<double>& ring);

}  // namespace fs::ed
