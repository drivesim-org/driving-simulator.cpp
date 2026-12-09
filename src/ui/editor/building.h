// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The inspector of a building (docs/EDITOR.md 5.8, slice B1 – editor/tools/building.h): move it (a drag),
 * turn it, make it longer or shorter, wider or narrower, give it more or fewer storeys or another height,
 * pull a corner of its outline (a tap where the corner is to be: the nearest one goes there) – each one step
 * that makes the building anew; then hide for now and delete (ThingsUi::drawBaked).
 */
#pragma once

#include <string>

#include "platform/dom.h"

namespace fs::ed {

class Shell;

/** the building selected in the shell: what can be changed of it, into the inspector */
void drawBuildingInspector(Shell& shell, const dom::El& inspector);

/**
 * (2.6.0, the user's request 7 – "I can not add a door to an existing house, or I do not know how") The inspector of a
 * building opens with "Add to this house": a door, a window, a balcony, steps, a garage's door, a shop front – one
 * pressed arms the tool "b26:<what>", and the tap that follows on the house's wall puts it where the wall was met
 * (the ray of the tap against the walls of its outline: the wall, how far along it, how high).  `houseTap` is that tap
 * (ThingsUi::tapAt passes it on); "pick" only shows the wall in the wall view, "split" draws the wall's line there.
 */
void houseTap(Shell& shell, const std::string& what, double cx, double cy);
/** the hint line while such a tool is armed */
std::string houseTapHint(const Shell& shell, const std::string& what);

}  // namespace fs::ed
