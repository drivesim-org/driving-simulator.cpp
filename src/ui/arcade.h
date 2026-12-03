// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/arcade.ts @ v1.7.7
/**
 * The arcade panel: the world at another moment, and time that runs faster.
 *
 * The world follows the real clock – the trams and buses by their
 * timetables, the sun where it stands now.  Here the player sets another
 * day and hour to see a place as it will be then, and lets the time run
 * faster – while the autopilot drives or while driving oneself (the
 * timetables are not kept while it does; back at the real speed the world
 * is at the real time again).  "Now" puts everything back.  The game's
 * clock itself is game/clock.h.
 *
 * And the simulator's chores can be left out here: arcade driving (D and R
 * by the pedals, no handbrake, no stalling – game/arcadedrive.h) and the
 * road physics (every surface, in any weather, as dry asphalt).
 *
 * 2.1.3 (issue #2 item 6: the panel was missing from the port's pause menu): translated and wired;
 * beside the chores also the fuel simulation (settings fuelSim, issue #2 item 8 – not in 1.7.7).
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "i18n/index.h"
#include "platform/dom.h"

namespace fs {

struct ArcadeHost {
  /** a text of the game's language */
  std::function<std::string(const std::string& key, const TrParams& vars)> t;
  /** the language's locale (for the date) */
  std::function<std::string()> locale;
  /** the moment of the world, and whether it is the real one / one the player chose */
  std::function<double()> clockMs;
  std::function<bool()> real;
  std::function<bool()> travelled;
  /** how many times faster than real the time runs */
  std::function<double()> rate;
  /** set the world to a moment – none: back to the real time and speed */
  std::function<void(std::optional<double> ms)> setTime;
  std::function<void(double rate)> setRate;
  /** does the autopilot drive now? */
  std::function<bool()> autopilot;
  /** the seasons and weathers one may choose ([value, name]), the ones chosen, and choosing one */
  std::function<std::vector<std::pair<std::string, std::string>>()> seasons;
  std::function<std::string()> season;
  std::function<void(const std::string& v)> setSeason;
  std::function<std::vector<std::pair<std::string, std::string>>()> weathers;
  std::function<std::string()> weather;
  std::function<void(const std::string& v)> setWeather;
  /** arcade driving and the road physics switched off (settings arcadeDrive, evenRoads) */
  std::function<bool()> arcadeDrive;
  std::function<void(bool v)> setArcadeDrive;
  std::function<bool()> evenRoads;
  std::function<void(bool v)> setEvenRoads;
  /** 2.1.3: the fuel simulation (settings fuelSim) – empty: not offered */
  std::function<bool()> fuelSim;
  std::function<void(bool v)> setFuelSim;
  /** close the panel (back to the drive) */
  std::function<void()> close;
};

/** A datetime-local value of a moment (in the device's time zone): "2026-11-20T17:30". */
std::string localInput(double ms);

/** The moment of a datetime-local value (NaN if it is none). */
double fromLocalInput(const std::string& v);

/**
 * The moment of a quick choice: the day of `fromMs` (or `dayOffset` days
 * later) at an hour, in the device's time zone.
 */
double atHour(double fromMs, int hour, int dayOffset = 0);

/** The short form of the world's moment for the HUD: weekday, hour and minute (and the rate when faster). */
std::string clockBadge(double ms, double rate, const std::string& locale);

/** The panel's content (the HUD puts it in an overlay). */
dom::El arcadePanel(ArcadeHost& host);

}  // namespace fs
