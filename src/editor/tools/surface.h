// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 5): a picture on any surface – "I want asphalt to have a texture from polyhaven".
 *
 * A picture on the ground is an **area with the rule `tex`** (`{"a": asset, "m": metres one picture covers, "r": its
 * turn in degrees, "on": which surfaces, "of": what it was made for, "l": the line it runs along}`; patch/assets.h):
 * inside the area's outline the triangles of the ground's mesh whose material the part names are drawn with the
 * picture **instead of** their own material (render/tiles.h `setSurfaces` – the same triangles, so nothing of the
 * stock surface shows), and for the part 'ground' a mesh of the picture is laid on the terrain.  So it is in force
 * wherever areas are: in the editor at once, in a game played with the patch, and in a bake (the triangles go from
 * the tile's `ground` into its `skin_*`).
 *
 *  - a **road**: the area is its footprint between its junctions (out to its pavements and a little beyond), the
 *    part says what of it – 'road' the carriageway (and bays), 'walk' its pavements and cycle tracks, 'kerb',
 *    'verge', 'all'; the picture runs along the road (v its station, u across);
 *  - a **junction**: its outline, grown to its corners' pavements; 'road', 'walk', 'all';
 *  - an **area** the player drew (a parking area, a yard, any outline): the area itself carries the `tex` – 'ground'
 *    (the terrain inside), 'all' (every paved surface inside: a parking area's, a path's), 'both';
 *  - a **thing drawn with an imported model**: per material of the model, its record's `tex` (`{"<material>" | "*":
 *    {a, m, r}}` – TileObject::tex; render/assetmodels.h draws the instance with the picture in place of that
 *    material's own).
 *
 * A building's walls and roof take a picture through lane B's record (`wt`, `rt` – editor/tools/asset.h
 * setBuildingPicture); the Surface row of the screen offers all of them in one place (ui/editor/surface.h).
 *
 * (New in 2.6: there is no file of the original.)
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "patch/assets.h"

namespace fs::ed {

/** The picture that lies on a part of a thing now. */
struct SurfaceNow {
  /** the area that carries it ("<patch>:<id>"; '' the thing's own record) */
  std::string area;
  std::string asset;
  /** metres one picture covers (0: the asset's own), its turn in degrees */
  double m = 0;
  double r = 0;
  /** (2.8.0) normalized UV sub-crop offset [0..1) and draped fragment flag */
  double uo = 0;
  double vo = 0;
  bool patch = false;
};

/**
 * The parts of a thing a picture can lie on: a road 'road', 'walk', 'kerb', 'verge', 'all' (those it has); a
 * junction 'road', 'walk', 'all'; an area 'ground', 'all', 'both'; a thing with an imported model: its model's
 * materials by their names ("m:<name>", or "m:*" for all of them).  Empty: none (a building: asset.h).
 */
std::vector<std::string> surfaceParts(const Editor& ed, const Thing& thing);
/** What `tex.of` says for a part of a road or a junction ("edge:<number>:<part>"; '' for the others). */
std::string surfaceKey(const Thing& thing, const std::string& part);
std::optional<SurfaceNow> surfaceNow(const Editor& ed, const Thing& thing, const std::string& part);
/** The outline the picture of a road's or junction's part gets (x, z, …; empty: none), and the line it runs along. */
std::vector<double> surfaceOutline(const Editor& ed, const Thing& thing, const std::string& part, std::vector<double>* along = nullptr);
/**
 * A picture on a part of a thing ('' takes it away); `metres` 0: the asset's own size; `turn` in degrees.  One step
 * of the session; the thing stays selected.  False: nothing to do, or it cannot be (no such part, not a picture).
 */
bool setSurface(Editor& ed, const Thing& thing, const std::string& part, const std::string& asset, double metres = 0, double turn = 0);
/** A picture on an outline of its own (x, z, …): an area made for it ('ground', 'all', 'both'), selected afterwards. */
bool addSurface(Editor& ed, const std::vector<double>& outline, const std::string& on, const std::string& asset, double metres = 0, double turn = 0);
/** (2.8.0) A draped sub-rect texture patch (down to 10×10 cm, e.g. a 40×40 cm crop from a 50×50 m texture) at normalized UV offset (uo, vo). */
bool addSurfacePatch(Editor& ed, const std::vector<double>& outline, const std::string& asset, double metres = 0, double turn = 0, double uo = 0, double vo = 0);
/** (2.8.0) Scatter `count` distinct randomly-cropped sub-rect patches of size `side × side` around (x, z) in one undoable step. */
int scatterSurfacePatches(Editor& ed, double x, double z, double side, int count, double spread, const std::string& asset, double metres = 0, uint32_t seed = 1);
/** (2.8.0) Reroll the random UV crop (uo, vo) of the texture on `thing` / `part`. */
bool rerollSurfaceCrop(Editor& ed, const Thing& thing, const std::string& part, uint32_t seed);
/** A square of `side` metres round a place, as an outline (down to 0.10 m / 10 cm). */
std::vector<double> surfaceSquare(double x, double z, double side);
/** (2.8.0) A rotated rectangle `w × d` metres round (x, z), turned by `yawRad`. */
std::vector<double> surfaceRect(double x, double z, double w, double d, double yawRad = 0);

}  // namespace fs::ed
