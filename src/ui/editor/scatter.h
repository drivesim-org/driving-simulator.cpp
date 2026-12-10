// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The screens of bulk filling (2.6, lane g – docs/EDITOR.md 5.8.2 "Random from a set"; the model: editor/tools/scatter.h):
 *
 *  - the panel "Random from a set" (in "More", from a garage's sheet, from "Fill an area"): the set – the models of
 *    the library ticked, each with how often it is drawn; "all of the library", "only Poly Haven's"; the way to Poly
 *    Haven for more –, how many, on the floor / stacked / on the tops of what stands there, random turn, tilt and
 *    size, the air between, "another roll";
 *  - a garage's sheet: "Fill this garage";
 *  - "Add" → "Fill an area" → "Random from a set": the outline drawn is filled (a scrapyard, a market);
 *  - the sheet of a thing that is one of a filling: how many it has, "Roll again", "Make them single things",
 *    "Remove the filling".
 */
#pragma once

#include <memory>

#include <functional>
#include <string>
#include <vector>

#include "core/task.h"
#include "editor/editor.h"
#include "editor/tools/scatter.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

struct ScatterHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  std::function<void(const std::string& words)> say;
  std::function<void(const std::string& name)> openPanel;
  // --- 2.6.x lane editor: a Poly Haven category as the set ---
  /** a phone (smaller pictures, a smaller budget) */
  std::function<bool()> phone;
  /** a category's models fetched (null: Poly Haven – editor/tools/polyhaven.h; a test hands its own): the ids kept in the library */
  std::function<Task<std::vector<std::string>>(std::string category, std::function<void(size_t i, size_t n, const std::string& name)> progress)> category;
  // --- 2.6.x lane editor: end ---
};

class ScatterUi {
 public:
  explicit ScatterUi(ScatterHost host);

  /** the panel "Random from a set" */
  void panel(const dom::El& into);
  /** in the panel of "Fill an area" while "Random from a set" is chosen: what the set is, and the way to its panel */
  void areaTool(const dom::El& into);
  /** an outline was drawn for "Random from a set": filled (false: nothing fits, or no model is chosen – said in the hint line) */
  bool fillOutline(const std::vector<double>& outline);
  /** Under the inspector of one thing: "Fill this garage"; "one of a filling" and what can be done with it. */
  void extra(const dom::El& into, const Thing& thing);
  // --- 2.6.x lane editor: a Poly Haven category used as the set at once – its models fetched (those in the library
  //     already taken as they are) and made the set ---
  std::vector<std::pair<std::string, int>> categories;
  std::string categoriesWhy;
  bool categoryBusy = false;
  std::string categoryStatus;
  Task<void> loadCategories();
  Task<bool> useCategory(std::string category);
  // --- 2.6.x lane editor: end ---

 private:
  ScatterHost host;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);  // (2.6.x lane editor)
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
  void say(const std::string& words) const {
    if (host.say) host.say(words);
  }
  /** the choice with only the models the library still has */
  ScatterChoice choice() const;
  void put(const ScatterChoice& c) const;
  /** "Fill this garage" and what came of it */
  void garageButton(const dom::El& into, const Thing& garage);
};

}  // namespace fs::ed
