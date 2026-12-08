// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The wall view in a building's inspector (docs/EDITOR.md 5.8 "Facade", slice B2 – editor/tools/facade.h): the
 * chosen wall drawn flat in metres (its storeys, its gable, its windows, doors, balconies and shop fronts as the
 * building will have them), the wall chosen by the arrows or a tap on the building, what a tap on the drawing puts
 * (a window, a door, a balcony, a shop front) or takes away, and the wall's windows by rule: columns, storeys, size;
 * the steps up to its doors; the wall back to the building's rule.
 */
#pragma once

#include "platform/dom.h"

namespace fs::ed {

class Shell;

/** the wall view of the selected building, into its inspector */
void drawWallView(Shell& shell, const dom::El& box);

}  // namespace fs::ed
