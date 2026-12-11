// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 2): Editor UI for placeable vehicles (k = "veh") with openable doors,
 * trailer tarp states, cargo placement (trunk / cabin / hood / roof / bed), and quick
 * placement of seated / standing-in-van / crouched-in-van / peeking people at a vehicle.
 */
#pragma once

#include <functional>
#include <string>

#include "editor/editor.h"
#include "editor/tools/placedveh.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

struct PlacedVehHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  std::function<void(const std::string& words)> say;
};

class PlacedVehUi {
 public:
  explicit PlacedVehUi(PlacedVehHost host);

  std::string tool;
  patch::PlacedVehSpec nextSpec;
  double nextYaw = 0.0;
  std::string cargoSlot = "trunk";
  std::string cargoKind = "box";

  void addTiles(const dom::El& grid, const std::function<void()>& close);
  void toolBar(const dom::El& into);
  bool tapped(double x, double y, double z);
  void extra(const dom::El& into, const Thing& thing);
  void cancel();

 private:
  PlacedVehHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
};

}  // namespace fs::ed
