// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Dimension lines on the editor's screen (2.6.0, lane x – the model: editor/tools/dimension.h):
 *
 *  - while a sign or a thing is selected: a line from it to the kerb, the wall and the other thing nearest to it, each
 *    with its length, drawn over the picture (dashed, thin – the middle of the screen stays the picture's);
 *  - its sheet: "Distances" – a row per line, the distance typed (the phone's number keyboard) or stepped by −/+
 *    (10 cm): the thing moves along the line; a switch to hide the lines (kept on the device).
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/dimension.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct DimensionsHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew */
  std::function<void()> redraw;
};

/** the device's key: the distances of what is selected are not drawn ("0") */
inline constexpr const char* DIMENSIONS_KEY = "fahrsim2.editor.dims.show";

class DimensionsUi {
 public:
  explicit DimensionsUi(DimensionsHost host);

  /** the lines are drawn while a thing is selected */
  bool show = true;

  /** The rows of the sheet of a selected thing. */
  void extra(const dom::El& into, const Thing& thing);
  /** The lines of the selected thing with their lengths. */
  std::vector<ShellOutline> outlines() const;
  /** what a line is to, in a few words ("To the kerb of …") */
  std::string name(const Dimension& d) const;

 private:
  const DimensionsHost host;
  /** the lines of the thing selected last (found anew when it moved or something else is selected) */
  mutable std::string seenKey;
  mutable std::vector<Dimension> seen;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  const std::vector<Dimension>& now() const;
};

}  // namespace fs::ed
