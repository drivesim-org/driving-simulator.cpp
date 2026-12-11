// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Editor UI for placeable pedestrians (2.8.0 – editor/tools/placedped.h, patch/placedped.h):
 * - "Add" -> "Person": next tap on ground/sidewalk places a person in fixed pose, periodic pose, or bounded zone;
 * - Inspector for any selected placed pedestrian: behaviour mode, pose, appearance look (0..18 incl. worker & police),
 *   periodic timing (interval & duration), bounded zone shape (circle/rect), radius/width/depth, walking speed;
 * - Viewport outline gizmo showing the exact bounded zone boundary when a zone pedestrian is selected.
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/placedped.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct PlacedPedHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  std::function<void(const std::string& words)> say;
};

class PlacedPedUi {
 public:
  explicit PlacedPedUi(PlacedPedHost host);

  /** '' none | 'place' (next tap drops a pedestrian with `nextSpec`) */
  std::string tool;
  patch::PlacedPedSpec nextSpec;
  double nextYaw = 0.0;

  void addTiles(const dom::El& grid, const std::function<void()>& close);
  void toolBar(const dom::El& into);
  bool tapped(double x, double y, double z);
  void extra(const dom::El& into, const Thing& thing);
  std::vector<ShellOutline> outlines() const;
  void cancel();

 private:
  PlacedPedHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
  void drawControls(const dom::El& into, const patch::PlacedPedSpec& spec, const std::function<void(const patch::PlacedPedSpec&)>& put) const;
};

}  // namespace fs::ed
