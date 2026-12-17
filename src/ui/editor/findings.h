// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The findings of the validation on the editor's screen (docs/EDITOR.md 4.8 "validation", slice R6; lane D):
 *
 *  - a button in the bar with the number of findings there are in the loaded map pieces – it opens the panel;
 *  - the panel "Findings": those near the place looked at (or all), the nearest first, each in a few words with how
 *    far away it is, "Go there" (the view goes to it and what it is about is selected) and its fixes, the one-tap fix
 *    first; "Fix all here" – every finding near by whose fix is sure, in one step;
 *  - in the inspector of a road, a junction, a sign or a thing: its findings with their fixes, and on a road "Fix all
 *    on this road";
 *  - a mark over the picture where each finding near by is.
 *
 * The validation runs a little every picture (Validator::update with a few milliseconds), on what changed only.
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "editor/editor.h"
#include "editor/validate.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct FindingsHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew */
  std::function<void()> redraw;
  /** look at a place; where the view looks now */
  std::function<void(double x, double z)> goTo;
  std::function<std::array<double, 2>()> center;
  /** the panel "Findings" opened (or shut, if it is open) */
  std::function<void()> openPanel;
};

/** How far round the place looked at the panel and "Fix all here" reach (m). */
inline constexpr double FINDINGS_NEAR = 300;

class FindingsUi {
 public:
  explicit FindingsUi(FindingsHost host);
  ~FindingsUi();

  Validator validator;
  /** the panel lists all loaded findings, not only those near by */
  bool everywhere = false;

  /** Every picture: the findings brought up to date a little; the screen is drawn anew when their number changed. */
  void tick(double nowMs);
  /** The button of the bar: its icon and the number of findings. */
  dom::El barButton();
  /** The panel "Findings". */
  void panel(const dom::El& into);
  /** More for the inspector of a thing: its findings and their fixes. */
  void inspector(const dom::El& into, const Thing& thing);
  /** The marks of the findings near the place looked at. */
  std::vector<ShellOutline> outlines() const;

  /** A finding in a few words; a fix's name. */
  std::string describe(const Finding& f) const;
  std::string fixName(const Finding& f, const std::string& fix) const;
  /** The view goes to a finding and what it is about is selected. */
  void go(const Finding& f);
  /** A fix made (one step); "fix all" of some; (2.8.0) try all algorithmic suggestions in one undoable step. */
  bool fix(const Finding& f, const std::string& fix);
  int fixAll(const std::vector<const Finding*>& list);
  int trySuggestedAll(const std::vector<const Finding*>& list);

  /** Feedback of the last fix action ('' none). */
  const std::string& noticeText() const { return notice; }
  /** Is a frame-sliced batch fix running? */
  bool batchActive() const { return pending.active; }
  size_t batchDoneCount() const { return pending.done; }
  size_t batchTotalCount() const { return pending.total; }
  /** The corner progress bar widget (an empty element before the first batch). */
  dom::El progressWidget() const { return progress; }

 private:
  struct PendingBatch {
    bool active = false;
    std::string label;
    std::vector<std::pair<Finding, std::string>> items;
    std::vector<Finding> applied;
    size_t index = 0, done = 0, total = 0;
    std::unique_ptr<FixBatch> batch;
  };
  const FindingsHost host;
  double lastScan = -1e9, lastDrawn = -1e9;
  uint64_t seenPatches = ~0ull, drawnVersion = ~0ull;
  size_t seenCursor = ~size_t(0), seenSteps = ~size_t(0);
  size_t drawnCount = ~size_t(0);
  std::string notice;
  PendingBatch pending;
  dom::El progress, progressCount, progressTitle, progressFill;
  dom::El toast;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  dom::El card(const Finding& f, bool distance);
  void showNotice();
  void ensureProgress();
  void renderProgress();
  void startBatch(std::vector<std::pair<Finding, std::string>> items, const std::string& label);
  void stepBatch();
  void finishBatch();
  int runBatchNow(std::vector<std::pair<Finding, std::string>> items, const std::string& label);
  void attachWidget(dom::El& widget);
};

}  // namespace fs::ed
