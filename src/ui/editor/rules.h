// SPDX-License-Identifier: AGPL-3.0-only
/**
 * World rules on the screen (docs/EDITOR.md 5.8 "World-wide rules"; slice N7, lane H): "World rules" of the panel
 * "More" – one card per rule (the verges, the taper where a lane ends, kerbs, pavements, lamps, the limit without a
 * sign), each with the usual value and the rules in force (their value one step more or less at a tap, taken away),
 * and "New rule": the value (− / +), where it holds (everywhere, in or out of town, road classes, an area), and
 * before it is applied how many roads it changes in the loaded part of the map – marked on the picture.
 */
#pragma once

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct RulesHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew */
  std::function<void()> redraw;
  /** look at a place */
  std::function<void(double x, double z)> goTo;
};

/** The classes of roads a rule can be given for, as the sheet groups them: a name ("residential") and the classes (a road and its links). */
struct RuleClassGroup {
  const char* name;
  std::vector<int> cls;
};
const std::vector<RuleClassGroup>& ruleClassGroups();

/** A rule's value as words: "0.15 m", "30 km/h", "No limit" (`t` gives the texts). */
std::string ruleValueText(const std::string& key, double v, const std::function<std::string(const std::string&, const TrParams&)>& t);

class RulesUi {
 public:
  explicit RulesUi(RulesHost host);

  /** the rule being made: its key ('' none), value, where it holds */
  std::string draftKey;
  double draftValue = 0;
  patch::RuleScope draftScope;
  /** what it changes (worked out when the draft changes) */
  std::vector<patch::RulePlace> places;

  /** "New rule" of a kind: the draft begins with the usual value. */
  void begin(const std::string& key);
  void cancel();
  /** The draft's value one step more (+1) or less (-1); its scope changed. */
  void step(int by);
  void setUrban(int urban);
  void toggleClass(const std::string& group);
  void setArea(const std::string& p);
  /** The draft becomes a rule (one step).  False: it could not be made. */
  bool apply();

  /** The panel "World rules". */
  void panel(const dom::El& into);
  /** The marks over the picture: where the draft changes something. */
  std::vector<ShellOutline> outlines() const;
  /** The words for where a rule holds ("In town · Residential street · Area 2"). */
  std::string scopeText(const patch::RuleScope& s) const;

 private:
  const RulesHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  void preview();
};

}  // namespace fs::ed
