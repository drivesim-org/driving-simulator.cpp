// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 15: "from public transport list, on-click i want to see route on map and be able to look
 * (at full) way of selected route in 3D world (like attach camera to bus)"): riding a line.
 *
 * The big map's list of lines draws a line's course and stops at a tap (ui/transitmap.h).  "Ride this line" then
 * puts the camera on a vehicle of that line for its whole course: the world's clock is set to the moment the next
 * trip of the course chosen stands at the stop chosen (no waiting at the stop – the timetable's vehicle is there at
 * once), and the vehicle is watched as any vehicle of the timetables is (game/spectate.h's Watcher): the world
 * loads round it, the traffic comes and goes.  A strip shows the stops and the next one; the ride can skip to any
 * stop (the clock is set to the trip's time there), run at ×1, ×2 or ×4, be seen from a passenger's seat, the
 * driver's or from behind; at the last stop it does not fall back to the timetable: the way back and "again" are
 * offered.
 *
 * This file is the part free of the game: which courses a line has, which trip is the next one, what moment the
 * world is put to, where the ride is by the clock.  The game's part is game_lineride.cpp.
 */
#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "sim/timetable.h"
#include "ui/transitmap.h"

namespace fs {

/** The courses of a line that can be ridden – the patterns of its timetable with two stops or more and a trip on some day –, the longest first. */
std::vector<const TimetablePattern*> ridePatterns(const Timetable& tt, const TransitKind& kind, const std::vector<int>& lines);
/** The line (its place in its own list) a pattern belongs to (−1: none of these). */
int rideLineOf(const Timetable& tt, const TransitKind& kind, const std::vector<int>& lines, const TimetablePattern* pattern);

/** One ride: a trip of a course, and the world's moment at which its vehicle stands at the stop the ride begins at. */
struct RideLeg {
  TransitKind kind;
  int line = 0;
  const TimetablePattern* pattern = nullptr;
  /** when the trip leaves its first stop (s after the midnight of `midnightMs`) */
  double t0 = 0;
  /** the midnight its times count from (ms since 1970) */
  double midnightMs = 0;
  /** the stop it begins at */
  int from = 0;
  WatchRequest watch;

  /** The world's moment (ms) at which the trip stands at stop `k` – a little before it leaves there. */
  double momentAt(int k) const;
  /** … at which it has arrived at its last stop. */
  double endMs() const;
};

/**
 * The ride a request asks for at a moment of the world: the next trip of the course that leaves the stop at or
 * after it – on that day's timetable; if none is left today, the day's first.  None: the course has no trip on a
 * day like that one, or no such stop.
 */
std::optional<RideLeg> planRide(const Timetable& tt, const LineRideRequest& r, double nowMs);

/** Where a ride is at a moment: the stop it stands at or left last, the next one, whether it stands, seconds until it leaves or arrives, whether it is over. */
struct RideAt {
  int from = 0;
  int to = 0;
  bool standing = false;
  double until = 0;
  bool over = false;
};
RideAt rideAt(const RideLeg& leg, double nowMs);

/** The course back: of the line's courses the one that begins where this one ends (best: and ends where it begins).  Null: none. */
const TimetablePattern* wayBack(const Timetable& tt, const TransitKind& kind, const std::vector<int>& lines, const TimetablePattern& pattern);

/** the speeds a ride offers */
inline const std::vector<double> RIDE_SPEEDS = {1, 2, 4};

/** What the game keeps of a ride (game_lineride.cpp). */
struct LineRide {
  LineRideRequest req;
  /** the lines that are this line (both directions): where the way back is looked for */
  std::vector<int> lines;
  RideLeg leg;
  RideAt at;
  double speed = 1;
  /** the world's clock was the real one before the ride */
  bool clockWasReal = true;
  bool over = false;
  /** the strip, and whether its list of stops is open */
  dom::El strip;
  bool listOpen = false;
  /** what the strip shows (drawn anew when it changes) */
  std::string drawn;
  double lookedAt = -1;
  /** the line's course on the corner map (x, z, … of its pieces one after the other), its colour, where the trip's stops stand */
  std::shared_ptr<const std::vector<float>> course;
  std::string colour;
  std::shared_ptr<const std::vector<std::array<double, 2>>> stops;
};

}  // namespace fs
