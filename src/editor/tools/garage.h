// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Garages in the editor (2.6, lane g – docs/EDITOR.md 5.8.2; the record: patch/garage.h): a garage put down as a
 * thing – single, double or a row, its sizes, roof, door, colours and pictures, and whether its doors are open when
 * the game starts –, changed afterwards (one step each: its `p` and `op`), and a garage's door alone put on the wall
 * of a house (lane p's wall pick: it stands against the wall and opens like any other).
 */
#pragma once

#include <string>

#include "editor/editor.h"
#include "editor/pick.h"
#include "patch/garage.h"

namespace fs::ed {

/** where the garage tool's choices are kept with the editor (Editor::toolState) */
inline constexpr const char* GARAGE_STATE = "g.garage";

/** What the next garage put down is like. */
struct GarageChoice {
  patch::GarageSpec spec;
  /** its doors open when the game starts */
  bool open = false;
  /** turned by so much (degrees, counter-clockwise seen from above; 0: the doors look north) */
  double turn = 0;
};
GarageChoice garageChoice(const Editor& ed);
void setGarageChoice(Editor& ed, const GarageChoice& c);

/** Is the thing a garage (an object of kind 'garage')? */
bool garageThing(const Thing& t);
/** What a garage is like, and whether its doors are open when the game starts. */
patch::GarageSpec garageOf(const Thing& t);
bool garageOpen(const Thing& t);

/** The record of a new garage (k, p, op, yaw). */
Json garageRecord(const patch::GarageSpec& g, bool open, double yaw);
/** A garage put down at a place (its middle), turned (radians) – one step; selected afterwards. */
bool placeGarage(Editor& ed, const patch::GarageSpec& g, bool open, double x, double z, double yaw);
/** A garage's door alone on a wall of a house, at the wall's foot where the wall was met – one step; selected afterwards. */
bool placeGarageDoor(Editor& ed, patch::GarageSpec g, bool open, const WallHit& wall);
/** The selected garage becomes like this (one step: its `p` and its `op`).  False: no garage selected, or it is like this. */
bool setGarage(Editor& ed, const patch::GarageSpec& g, bool open);
/** The outline of a garage's inside on the ground (x, z, …: four corners), its floor's height and the room's height – what "fill this garage" fills. */
std::vector<double> garageRoom(const Thing& t, double& floor, double& height);

// --- 2.6.x lane editor: a garage of the map (a building with the garage's painted walls) made a real one ---
/** Is the selected thing a building of the map painted as a garage (its walls' style)? */
bool paintedGarage(const Editor& ed);
/**
 * The selected painted garage made real – one step: the building goes, a garage (as "Add" → Garage puts one) stands
 * on its footprint – as long and deep as it, its bays as many as fit along its long side (3 m each, at most six), as
 * high as its walls, its colour – the doors on the long side that faces the nearest road, shut.  False: not one.
 */
bool makeGarageReal(Editor& ed);
// --- 2.6.x lane editor: end ---

}  // namespace fs::ed
