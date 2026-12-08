// SPDX-License-Identifier: AGPL-3.0-only
/**
 * New roads, motorways, bridges and tunnels on the screen (docs/EDITOR.md 7.3 N1, N2; 2.4, lane x):
 *
 *  - in the bar of "New road", beside its kinds (a motorway and a slip road among them): how many lanes each
 *    carriageway of a motorway has (2 · 3 · 4), and how the road meets the roads it crosses – a junction, a bridge
 *    over them, a tunnel under them (a motorway: over, unless chosen otherwise);
 *  - in a road's sheet: "Make a bridge here" / "Make a tunnel here" (around the road it crosses nearest to where the
 *    road was tapped, else 30 m round that place); on a bridge or tunnel: the height of its deck (the depth of its
 *    road) and the length of its ramps as − / + handles, the room over the roads crossed, "Give the crossing roads
 *    their headroom" and "No bridge here" / "No tunnel here".
 */
#pragma once

#include <functional>
#include <string>

#include "editor/editor.h"
#include "platform/dom.h"
#include "ui/editor/roadnet.h"

namespace fs::ed {

/** How a new road of this kind meets the roads it crosses when nothing was chosen ('' chosen): a motorway over them, the others at junctions. */
std::string crossingFor(const std::string& kind, const std::string& chosen);

/** The bar's choices while a new road is drawn: a motorway's lanes, how it meets the roads it crosses. */
void newRoadChoices(const dom::El& into, const RoadNetHost& host, const std::string& kind, std::string& crossing, const std::function<void()>& again);

/** The words of the bar while a new road is drawn (the hint – how it meets the roads it crosses). */
std::string newRoadHint(const RoadNetHost& host, const std::string& kind, const std::string& crossing);

/** A road's rows for bridges and tunnels (under its other rows); `message`: what the last action said. */
void structureRows(const dom::El& into, const RoadNetHost& host, const Thing& thing, std::string& message);

}  // namespace fs::ed
