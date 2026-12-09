// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What a building's walls and roof are drawn with (2.6.0 lane b; docs/EDITOR.md 4.8 "Materials and pictures"):
 *
 *  - **several materials on one house** (the user's request 11): a wall of its own style, colour or picture, storey
 *    bands of their own (the plinth, the ground storey, the storeys above, the gable) and a part beyond a line up the
 *    wall – `WallFacade::mat`, `band`, `split` (editor/tools/building.h).  The wall's triangles are cut at the bands'
 *    heights and at the line, each piece gets its style and colour (the shader takes them per corner, as ever) or its
 *    picture;
 *  - **a wall blank only where the neighbour stands** (`BuildingSpec::against`): cut at the ends of the stretch, the
 *    piece against the neighbour without the shader's windows;
 *  - **imported pictures** (the user's request 10 – "drawn on top of the stock textures, I see them at the edges"):
 *    a triangle that carries a picture is *taken out of* the building's mesh and drawn once, with the picture's
 *    material, at its own corners (before: the whole building in its stock look and copies 2 cm out along each
 *    face's normal over it – at every ridge, eave and corner the copies parted and the stock showed).  The roof's
 *    picture lies on what faces up, in metres level along each face and up its slope; the boards under eaves and the
 *    eaves' edge keep their plain colour; a gable is wall.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "editor/tools/building.h"
#include "worldgen/buildings.h"

namespace fs::ed {

/** (B4) the triangles that carry an imported picture: x, y, z per corner, u, v per corner (in pictures) */
struct Skin {
  std::vector<double> pos;
  std::vector<uint32_t> idx;
  std::vector<double> uv;
};

/**
 * A building's run of a tile's mesh (the triangles from index `i0` to the end) painted as its record says: its
 * walls cut into the pieces that are of another material, the triangles with a picture moved into `skins` (by the
 * picture's asset).  `base`: the building's foot; (ox, oz): where the roof's pictures count from.
 */
void paintBuilding(gen::BldgTile& t, size_t i0, const BuildingSpec& spec, double base, double ox, double oz, std::map<std::string, Skin>& skins);

/** is a wall of that length against its neighbours from end to end (then it is blank whole, as ever)? */
bool whollyAgainst(const std::vector<std::array<double, 2>>& stretches, double length);

}  // namespace fs::ed
