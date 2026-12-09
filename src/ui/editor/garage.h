// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The screens of garages and of things that open (2.6, lane g – docs/EDITOR.md 5.8.2; the models: editor/tools/garage.h,
 * openable.h):
 *
 *  - "Add" → "Garage": the next tap on the ground puts one down – single, double or a row –; its bar asks the one
 *    thing that matters before it stands: are its doors open or shut when the game starts, and turns it; "More
 *    choices" opens the sheet with everything (bays, door, roof, sizes, colours, pictures);
 *  - "Add" → "Garage door on a wall": the next tap on a house's wall puts a door there that opens like a garage's;
 *  - the sheet of a selected garage: the same choices, each a step; "Fill this garage" (ui/editor/scatter.h);
 *  - the sheet of a selected model: "It opens" – how (a door hinged left or right, sliding, a barrier, going up), how
 *    far, how long, open at the start.
 */
#pragma once

#include <functional>
#include <string>

#include "editor/editor.h"
#include "editor/tools/garage.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

struct GarageHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  std::function<void(const std::string& words)> say;
  std::function<void(const std::string& name)> openPanel;
};

class GarageUi {
 public:
  explicit GarageUi(GarageHost host);

  /** the tool that takes the next tap: '' none | 'place' (a garage there) | 'door' (a garage's door on the wall tapped) */
  std::string tool;

  /** The tiles of "Add" (`close`: the panel is shut first). */
  void addTiles(const dom::El& grid, const std::function<void()>& close);
  /** The armed tool's bar: what a tap does, open or shut, turned, more choices, cancel. */
  void toolBar(const dom::El& into);
  /** A tap on the ground while 'place' is armed (true: it was taken). */
  bool tapped(double x, double y, double z);
  /** A tap by its ray while 'door' is armed: the wall it meets gets the door (true: it was taken). */
  bool rayTapped(const Vector3& origin, const Vector3& dir);
  /** The panel "Garage": what the next garage is like. */
  void panel(const dom::El& into);
  /** Under the inspector of one thing: a garage's choices; a model's "It opens". */
  void extra(const dom::El& into, const Thing& thing);
  void cancel();

 private:
  GarageHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
  /** the rows of a garage's choices; `put`: what a change does with the garage as it is then */
  void choices(const dom::El& into, const patch::GarageSpec& g, bool open, const std::function<void(const patch::GarageSpec&, bool)>& put) const;
  void opens(const dom::El& into, const Thing& thing);
};

}  // namespace fs::ed
