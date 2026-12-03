// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The road tool, part one (docs/EDITOR.md 5.5, slice S2): what is an attribute of a road and
 * needs no new picture – its limits, its zone, the directions it is driven in and its lanes, who
 * may use it, built-up, lit, its name – as the inspector shows it and as a patch writes it.
 *
 * A road's record for the inspector has the map's own members ("mf", "lf", "z" …), single bits of
 * its flags as members of their own ("f&256": built-up – the applier knows such keys), and a few
 * that are worked out and stand for several at once:
 *
 *   dir     0 both directions · 1 one way a → b · 2 one way b → a
 *   closed  the same as "no&1"
 *
 * `roadChange` says which of the map's members a change of the inspector sets.
 */
#pragma once

#include <string>
#include <vector>

#include "platform/json.h"
#include "world/world.h"

namespace fs::ed {

/** What the inspector shows of a road, by member. */
Json roadRecord(const Edge& e);

/** … with the way the road runs (a → b) at a place, as "_dx", "_dz": the arrow the screen draws on it. */
void roadDirectionAt(Json& record, const Edge& e, double x, double z);

/**
 * The members of the map's record to set for one change in the inspector (an object; empty: nothing
 * changes, or the value cannot be).  A zone brings its limit, a direction taken away gives its lanes
 * to the other, lanes share the carriageway's width.
 */
Json roadChange(const Json& record, const std::string& key, const Json& value);

/** The record after such a change (the worked-out members follow). */
void roadChanged(Json& record, const Json& change);

/**
 * What a change of roads' widths (their carriageway, their pavements: `w`, `sl`, `sr`) does to the junctions
 * at their ends: the roads that meet there end elsewhere (EdgeJson.ca, cb), the corners are rounder or
 * sharper (NodeJson.fr) – as the map's build would have stored them (world/cutsanew.h).  `changes`: the
 * roads' numbers with what `roadChange` gave for each.  Only what differs from what the world has.
 */
struct CutChanges {
  struct Of {
    int id = 0;
    /** the members to set, and what they are now */
    Json v = Json::makeObject();
    Json was = Json::makeObject();
  };
  std::vector<Of> edges;
  std::vector<Of> nodes;
};
CutChanges junctionCutsFor(World& world, const std::vector<std::pair<int, Json>>& changes);

/**
 * The roads that belong to one: `street` false – on to the next real junction at both ends (through
 * joints where the road only changes its properties); true – every loaded road of the same name (or
 * number) that hangs together with it.  The road itself first.
 */
std::vector<const Edge*> connectedRoads(const Edge& from, bool street);

}  // namespace fs::ed
