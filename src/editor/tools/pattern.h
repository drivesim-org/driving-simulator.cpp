// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Patterns (docs/EDITOR.md 4.8 "Patterns", slice B5; lane F): many things at once from a few.
 *
 *  - **fill an area** with things – lamps, bollards, benches, bins, mirrors, signs, cars, trees, or what was copied
 *    (a group, a stamp): rows of a spacing turned any way, or scattered evenly; each place moved off its point by a
 *    share of the spacing (jitter); none on a road where that is asked – the wood of S3 (`fillTrees`) generalised;
 *  - **mirror** a selection across a line – the middle of the road they stand at, else the north–south line through
 *    their middle – in place, or as copies on the other side (a lamp's arm, a sign's face turned as a mirror turns
 *    them);
 *  - **copy a cross-section** of one road onto the other roads selected (lane A's strip model, editor/tools/section.h,
 *    through Editor::changeRoads – a road the other way round gets it turned);
 *  - **copy a facade** – windows, door and steps, balconies, shop front, the walls' style and colour – of one building
 *    onto the others selected;
 *  - **named stamps**: what is selected kept on the device under a name (`fahrsim2.editor.stamps`), put down again
 *    anywhere, turned.
 *
 * Everything is stored as its result – plain `add` / `set` / `del` operations – so every game applies it; each is
 * one step, undone as one.
 */
#pragma once

#include <array>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/object.h"

namespace fs::ed {

// --- fill an area ---------------------------------------------------------------------------------------------

struct FillSpec {
  /** what is put at each place: one thing or a group (a copy, a stamp) round the place */
  std::vector<Clip> clips;
  /** how far apart (m) */
  double spacing = 6;
  /** how far each place may lie off its point, as a share of the spacing (0 … 0.45) */
  double jitter = 0;
  /** rows (a grid turned by `turn`) – else scattered evenly, as a wood */
  bool rows = true;
  /** the rows' way and each thing's facing turned by so much (radians, counter-clockwise seen from above) */
  double turn = 0;
  /** the same seed gives the same places */
  uint32_t seed = 1;
  /** none on a road (its carriageway, its pavements) */
  bool offRoads = true;
};
/** The places a fill puts things at in an outline (x, z, …): the same for the same outline, spacing, layout and seed. */
std::vector<double> fillPlaces(const std::vector<double>& outline, double spacing, bool rows, double jitter, double turn, uint32_t seed);
/** An outline filled (one step).  Returns how many places got their things (0: none – no step). */
int fillArea(Editor& ed, const std::vector<double>& outline, const FillSpec& fill);
/** One thing of a kind to fill with: 'object:<k>' ('object:lamp' …), 'tree', 'sign', 'parked'. */
Clip fillClip(const std::string& what);

// --- mirror ---------------------------------------------------------------------------------------------------

/** The line to mirror across: a place on it and its way (x, z, dx, dz) – the middle of the road the things stand at (`road` true), else north–south through their middle. */
std::array<double, 4> mirrorAxis(const Editor& ed, const std::vector<Thing>& things, bool& road);
/** The things mirrored across the line through (ax, az) along (dx, dz): moved (`copy` false) or copied there.  One step; false: nothing to do. */
bool mirrorThings(Editor& ed, const std::vector<Thing>& things, double ax, double az, double dx, double dz, bool copy);

// --- copies of what one has onto others -----------------------------------------------------------------------

/** The cross-section of the road selected first onto the other roads selected (one step).  False: no other road, or all have it. */
bool copySection(Editor& ed);
/** The facade of a building (windows, door, steps, balconies, shop front, the walls' style and colour) onto others – one step; how many changed. */
int copyFacade(Editor& ed, const Thing& from, const std::vector<Thing>& to);

// --- stamps ---------------------------------------------------------------------------------------------------

/** where the stamps are kept on the device */
inline constexpr const char* STAMPS_KEY = "fahrsim2.editor.stamps";
struct Stamp {
  std::string name;
  std::vector<Clip> clips;
};
/** What is selected as a stamp's clips: the placed things and the collision shapes, round their middle. */
std::vector<Clip> stampClips(const std::vector<Thing>& things);
/** The stamps kept on the device, in the order they were made. */
std::vector<Stamp> stamps();
/** A stamp kept (one of the same name is replaced).  False: no name, nothing in it, or it could not be stored. */
bool saveStamp(const std::string& name, const std::vector<Clip>& clips);
bool deleteStamp(const std::string& name);

}  // namespace fs::ed
