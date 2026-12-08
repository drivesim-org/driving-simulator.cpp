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
 * Signal groups are per approach, and (2.4, N5) per turn where an approach has an arrow signal of its
 * own: a further group of the same list – nothing here counts on a group being an approach.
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
  /** 2.4 (N5): an arrow signal of its own – the turn it is for (0 straight on, 1 left, 2 right), -1 the approach's main light; `arm` its place in the junction's list */
  int turn = -1;
  int arm = -1;
};
/** (with the arrow signals per turn: an approach with one is listed once more for each, with its group and turn) */
std::vector<SignalArm> signalArms(const World& world, int controller);

// --- 2.4 (N5): separate arrow signals per turn ---------------------------------------------------------------------
/**
 * An approach may have an arrow signal of its own for a turn (left, right, straight on): a further group of its
 * controller, `tg` of the arm in the junction's record (ArmJson.tg – the group for straight on, left, right; −1 the
 * arm's own `g`).  Who turns there goes by that light only – the traffic, the autopilot, the rule monitor –, and
 * where it is never green together with the group of a way it crosses, nobody has to give way there
 * (world/lanes.cpp `yields`).
 *
 * `withTurnGroup`: the programme with such a group – number `into`: `groups` adds one, a smaller one is a group
 * nobody uses (`freeGroup`) – red in every phase
 * there is, and a phase of its own put in before the approach's own group `own` begins its green – red and amber
 * 1 s, green `green` s, amber 3 s, red for all 2 s, everybody else red then (as in the phase before, which at a
 * junction the map's build made is red for all).  The phases' letters are spelled out for every group.
 * `withoutGroup`: group `g` taken away – the last group: its letters go; another one: it is red everywhere (unused –
 * `freeGroup` finds it for the next arrow, the groups of the others keep their numbers) –, and the phases that are
 * then red for all after one that is red for all too are left out (so the cycle is what it was before the arrow).
 */
std::vector<Phase> withTurnGroup(const std::vector<Phase>& phases, int groups, int own, int into, double green = 8);
std::vector<Phase> withoutGroup(const std::vector<Phase>& phases, int groups, int g);
/** The group an arrow signal can take at a controller: one no approach and no crossing uses and that is red in every phase, else `groups` (a new one). */
int freeGroup(const World& world, int controller, const std::vector<Phase>& phases, int groups);
/** The turns an approach can have an arrow signal for (bits 1 << TURN: straight on, left, right – editor/tools/turns.h TURN_BIT_*): the ways there are from it (`armWays`), at a junction with lights of more than two arms. */
int turnsWithSignal(const World& world, const Arm& arm);

}  // namespace fs::ed
