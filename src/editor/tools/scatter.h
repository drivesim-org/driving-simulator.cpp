// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Bulk filling in the editor (2.6, lane g – docs/EDITOR.md 5.8.2 "Random from a set"; the operation: patch/fillset.h):
 * a set of models – chosen in the library, or every model that came from Poly Haven –, each with a weight; how many;
 * random turn, tilt and size; on the floor, stacked, or on the tops of what stands there; the air between them; a
 * seed.  Into a volume: the inside of a garage ("fill this garage"), or an outline drawn on the ground (a scrapyard,
 * a market).  One step with one operation `fill`; rolled again (another seed), made into single things, taken away.
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"
#include "patch/fillset.h"

namespace fs::ed {

/** where the choices are kept with the editor (Editor::toolState) */
inline constexpr const char* SCATTER_STATE = "g.scatter";

/** What the next filling is like. */
struct ScatterChoice {
  /** the models (assets) and how often each is drawn (1 … 9) */
  std::vector<std::pair<std::string, int>> models;
  int count = 40;
  /** turned at random within so many degrees (360: any way; 0: all as imported) */
  double turn = 360;
  /** tipped at random by up to so many degrees */
  double tilt = 0;
  /** sized at random between … and … */
  double sizeFrom = 1;
  double sizeTo = 1;
  /** 'floor' | 'stack' | 'tops' (as it comes: stacked – a garage is to be full) */
  std::string on = "stack";
  /** the air between two things, and to the walls (m) */
  double gap = 0.05;
  uint32_t seed = 1;
};
ScatterChoice scatterChoice(const Editor& ed);
void setScatterChoice(Editor& ed, const ScatterChoice& c);
/** The models of the device's library, the newest first; `polyhaven`: only those that came from Poly Haven. */
std::vector<std::string> libraryModels(bool polyhaven = false);

/**
 * The filling a choice makes of a volume: the outline (x, z, …), its floor (NaN: the ground) and height (0: open);
 * what stands in it now are its obstacles (not `but`, and nothing of the filling `ofFill`).  Models the game does
 * not know are left out.
 */
patch::FillSet fillSetOf(const Editor& ed, const ScatterChoice& c, const std::vector<double>& outline, double floor, double height, const patch::Ref& but = patch::Ref(),
                         const std::string& ofFill = "");
/** A volume filled (one step, one operation).  How many things it makes (0: none fits, or no model chosen – no step). */
int scatter(Editor& ed, const ScatterChoice& c, const std::vector<double>& outline, double floor = JS_NAN, double height = 0, const patch::Ref& but = patch::Ref());
/** "Fill this garage": its inside, on its floor, under its ceiling. */
int fillGarage(Editor& ed, const Thing& garage, const ScatterChoice& c);

/** The filling a thing is one of ('' none: TileObject::f). */
std::string fillOf(const Thing& t);
/** The operation that made a filling (none: its patch is not in use). */
std::optional<patch::Op> fillOpOf(const Editor& ed, const std::string& fill);
/** The things of a filling as they are in the loaded tiles now. */
std::vector<Thing> fillThings(const Editor& ed, const std::string& fill);
/** Rolled again: the same filling with another seed (one step: the old one goes, a new one comes).  How many things now (0: nothing done). */
int rerollFill(Editor& ed, const std::string& fill);
/** Made into single things: the filling goes, each of its things stays as a thing of its own (one step).  How many. */
int splitFill(Editor& ed, const std::string& fill);
/** Taken away with all its things (one step). */
bool removeFill(Editor& ed, const std::string& fill);

}  // namespace fs::ed
