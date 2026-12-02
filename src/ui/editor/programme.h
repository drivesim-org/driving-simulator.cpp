// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The traffic lights' programme in the inspector (docs/EDITOR.md 5.6; lane C, S4): for a selected
 * controller, a timeline – one row per signal group, the cycle drawn to scale in the lights' own
 * colours, a mark where the programme stands now – and under it everything that can be changed:
 * the offset, the times between the main phases (amber, red and amber, red for all), every
 * phase's duration, what each group shows in it, the order of the phases, the pedestrians'
 * button, the green-arrow plate of each group, how often the lights are out of order, the hours
 * they are switched off, and "restore the map's programme".  Each change is one step of the
 * editor and is seen at once: the lights of the world follow.
 *
 * Built from rows of big buttons (no canvas, no keyboard): the timeline is flex boxes whose
 * widths are the seconds.
 */
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "editor/editor.h"
#include "editor/tools/signal.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

struct ProgrammeHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** where a controller's programme stands: seconds into its cycle (NaN: not known) */
  std::function<double(int controller)> cycleTime;
  /** do the lights of the world run while the editor is open?  (null: no switch is shown) */
  std::function<bool()> running;
  std::function<void(bool on)> setRunning;
};

class ProgrammePanel {
 public:
  explicit ProgrammePanel(ProgrammeHost host);

  /** The inspector's body for a selected controller (the shell has put the heading there). */
  void draw(const dom::El& into, const Thing& signal);
  /** Every picture: the mark of "now" on the timeline. */
  void tick();

  /** the mark, and the controller shown (-1: none) – for the tests */
  dom::El cursor;
  int controller = -1;

 private:
  const ProgrammeHost host;
  double cycle = 0;

  std::string t(const std::string& key, const TrParams& params = {}) const;
  /** the phases changed by `change` (if it changes anything) become the controller's */
  void edit(const Thing& signal, const std::function<bool(std::vector<Phase>&)>& change);
  dom::El strip(const ProgrammeView& v, const Thing& signal);
  dom::El stepper(const std::string& label, const std::string& value, std::function<void()> less, std::function<void()> more, const std::string& cls);
};

}  // namespace fs::ed
