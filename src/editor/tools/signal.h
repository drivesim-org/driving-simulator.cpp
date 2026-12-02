// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Traffic lights in the editor (docs/EDITOR.md 5.6; lane C, S4): the programme of a controller
 * as the editor shows and changes it.
 *
 * A programme is what the map's files hold (SignalControllerJson): a list of phases, each with a
 * duration and one letter per signal group – G green, A amber, R red, Y red and amber, O off –,
 * an offset against the neighbours' clocks, and whether it is the light of a pedestrian crossing
 * that rests on the vehicles' green until its button is pressed.  The people's lights at a
 * junction follow the vehicles' (green while the vehicles they cross have had red for a moment),
 * so "the pedestrians' time" is the red of the vehicles' group.
 *
 * Everything here works on the record as JSON (the patch's language): a change is a new value of
 * `phases` (or of another member), written by the editor as one `set` on the controller.
 *
 * Signal groups are per approach today.  Separate arrow signals per turn (slice N5) will be
 * further groups of the same list – nothing here counts on a group being an approach.
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "editor/pick.h"
#include "platform/json.h"
#include "world/world.h"

namespace fs::ed {

/** What a phase is, by its letters: a main phase (somebody has green), a change (amber / red and amber), red for all. */
enum class PhaseKind { Green, Amber, RedAmber, AllRed };

struct Phase {
  double d = 0;
  /** one letter per group (a phase with fewer letters: the last one counts for the rest, as the lights read it) */
  std::string s;
};

/** the kind's name as the texts and the page's classes have it: 'green' | 'amber' | 'redAmber' | 'allRed' */
const char* phaseKindName(PhaseKind k);
PhaseKind phaseKind(const std::string& letters);

/** The phases of a controller's record, and back as the value of its `phases`. */
std::vector<Phase> phasesOf(const Json& record);
Json phasesJson(const std::vector<Phase>& phases);
/** how many groups the record has (at least as many as its longest phase names) */
int groupsOf(const Json& record);
/** the letter group `g` shows in a phase */
char letterAt(const Phase& p, int g);

/** A stretch of one colour in a group's row of the timeline. */
struct Run {
  double from = 0;
  double len = 0;
  char state = 'R';
};

struct ProgrammeView {
  double cycle = 0;
  double offset = 0;
  int groups = 0;
  bool ped = false;
  std::vector<Phase> phases;
  std::vector<PhaseKind> kinds;
  /** per group: its row (neighbouring phases of one colour are one run; not joined across the end of the cycle) */
  std::vector<std::vector<Run>> rows;
  /** per group: seconds of green in a cycle, and seconds the people crossing its road have green (its red less the moment of clearance) */
  std::vector<double> green;
  std::vector<double> walk;
};
ProgrammeView viewProgramme(const Json& record);

// --- changes: each one makes the list what it is to be (false: nothing to change, or not possible) ---
/** the shortest and longest a phase may be (s) */
inline constexpr double PHASE_MIN = 1;
inline constexpr double PHASE_MAX = 240;
bool setPhaseDuration(std::vector<Phase>& phases, size_t k, double seconds);
/** the next letter for a group in a phase: G → A → R → Y → G (`off`: also O) */
bool cyclePhaseLetter(std::vector<Phase>& phases, size_t k, int group, int groups);
bool setPhaseLetter(std::vector<Phase>& phases, size_t k, int group, char letter, int groups);
/** up (-1) or down (+1) in the order */
bool movePhase(std::vector<Phase>& phases, size_t k, int by);
/** a copy of phase `k` behind it */
bool addPhase(std::vector<Phase>& phases, size_t k);
bool removePhase(std::vector<Phase>& phases, size_t k);
/** Every phase of a kind gets this duration (amber, red and amber, red for all: the times between the main phases). */
bool setKindDuration(std::vector<Phase>& phases, PhaseKind kind, double seconds);
/** The duration the phases of a kind have: none of that kind → empty; not all the same → NaN. */
std::optional<double> kindDuration(const std::vector<Phase>& phases, PhaseKind kind);

/** What is wrong with a programme (each an editor text `ed.sig.find.<what>`; group and phase where it is about one, else -1). */
struct ProgrammeFinding {
  /** 'amberShort' | 'neverGreen' | 'noAmber' | 'empty' */
  std::string what;
  int group = -1;
  int phase = -1;
};
std::vector<ProgrammeFinding> checkProgramme(const ProgrammeView& v);

// --- the lights as a thing of the editor ---
/** The controller of that number as a Thing (kind 'signal'); none: it is not loaded. */
std::optional<Thing> signalThing(const World& world, int controller);
/** The controller of the junction with lights nearest to a place (within `within` metres); -1: none. */
int signalNear(const World& world, double x, double z, double within = 30);

/** An approach of a controller: its group, the road it comes on, and the compass bearing (degrees, 0 north, clockwise) from the junction out along it. */
struct SignalArm {
  int group = -1;
  std::string road;
  double bearing = 0;
  int node = -1;
};
std::vector<SignalArm> signalArms(const World& world, int controller);

}  // namespace fs::ed
