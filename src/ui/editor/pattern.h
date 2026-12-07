// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The screens of patterns (docs/EDITOR.md 4.8 "Patterns", slice B5; lane F – the model: editor/tools/pattern.h).
 * Filling an area is the area tool of "Add" (ui/editor/library.h: "Wood in an area" and "Fill an area"); here:
 *
 *  - in the inspector of several things: mirror them across the road (or the north–south line) – in place, or as
 *    copies on the other side; keep them as a named stamp; a building's facade onto the other buildings selected;
 *  - for one thing: keep it as a stamp;
 *  - several roads selected: the cross-section of the one selected first onto the others;
 *  - "Add": the stamps kept on the device, each put down where one taps (turned in the copy's bar); "Stamps" in
 *    "More": the list, each put down or deleted.
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/object.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

struct PatternHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  /** the copy's tool armed with these (put down where one taps, turned in its bar) */
  std::function<void(const std::vector<Clip>& clips)> paste;
  /** words in the hint line */
  std::function<void(const std::string& words)> say;
};

class PatternsUi {
 public:
  explicit PatternsUi(PatternHost host);

  /** the name being typed for a new stamp (the input shown: `naming`) */
  bool naming = false;

  void many(const dom::El& into, const std::vector<Thing>& things);
  void one(const dom::El& into);
  /** under a road's inspector while several roads are selected */
  void roadExtra(const dom::El& into, const Thing& thing);
  void addTiles(const dom::El& grid, const std::function<void()>& close);
  /** the panel "Stamps" */
  void panel(const dom::El& into);

 private:
  PatternHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
  /** "Keep as a stamp": a name, then kept */
  void stampRow(const dom::El& into, const std::vector<Thing>& things);
};

}  // namespace fs::ed
