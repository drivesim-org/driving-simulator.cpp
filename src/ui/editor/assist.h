// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The sheet of assisted placing (2.6, lane p – docs/EDITOR.md 5.8.1; the model: editor/tools/assist.h), beside
 * "Snapping" in the panel "More":
 *
 *  - on, or "free" (a thing stands exactly where it is put);
 *  - the distance kept to the neighbours along X, Y (up) and Z – each with − / + and typed;
 *  - walls count as neighbours; a model tapped onto a wall is fixed to it;
 *  - under a placed thing's inspector: what it touches or stands too near to (drawn red on the picture, with its own
 *    footprint), and "Next free place".
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/assist.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct AssistHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  std::function<void(const std::string& words)> say;
};

class AssistUi {
 public:
  explicit AssistUi(AssistHost host);

  /** the panel "Placing" */
  void panel(const dom::El& into);
  /** under the inspector of one placed thing: what is in its way, "Next free place" */
  void extra(const dom::El& into, const Thing& thing);
  /** the footprints of the selected thing and of what is in its way, red (none: it stands free) */
  std::vector<ShellOutline> outlines() const;
  /** While the selected thing is dragged: would it stand too near to something at (x, z)?  (The shell draws its ghost red there.) */
  bool blockedAt(double x, double z) const;

 private:
  AssistHost host;
  /** what is in the selected thing's way, as last worked out – and for what */
  mutable std::string foundFor_;
  mutable InTheWay found_;
  mutable std::vector<ShellOutline> drawn_;
  /** the place last asked for by `blockedAt` (to a decimetre), and the answer */
  mutable std::string askedFor_;
  mutable bool asked_ = false;
  const InTheWay& inTheWay() const;
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
};

}  // namespace fs::ed
