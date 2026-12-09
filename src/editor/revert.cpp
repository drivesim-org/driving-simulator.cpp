// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 lane x (docs/EDITOR.md 5.4, F3's "per-change revert"): one change of the session taken back from the middle
 * of the list.  Undo computes nothing – the cursor moves and what the step touched is made anew from the map's own
 * records – and so does this: the step leaves the changes in force and is put where the undone ones are kept, so
 * "Redo" brings it back.  What cannot stay without it (a later change of the same thing records what it saw of it
 * in `was`; a change of a thing it made has nothing to be about) goes with it.
 */
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "editor/editor.h"

namespace fs::ed {

namespace {

/** what a step is about, as far as another step may build on it */
struct Touch {
  /** the things: a patch's own by their name, the map's by kind and number (in a tile's list: with the tile) */
  std::set<std::string> things;
  /** lists of tiles a thing was taken out of or put into (the others' places in the list may be counted from it) */
  std::set<std::string> lists;
  /** lists it has things of */
  std::set<std::string> inLists;
  /** it changes how the roads hang together (cut, joined, welded, drawn, deleted, reshaped) / it is about roads at all */
  bool netShape = false;
  bool net = false;
};

bool ofNet(const std::string& kind) { return kind == "edge" || kind == "node" || kind == "signal"; }

Touch touchOf(const Step& step, const std::string& session) {
  Touch t;
  for (const patch::Op& o : step.ops) {
    const patch::Ref& r = o.t;
    // (what it makes: named by the patch and the operation's id – Session::madeRef)
    if (!o.id.empty()) t.things.insert("p|" + session + ":" + o.id);
    const std::string kind = !r.k.empty() ? r.k : o.k;
    if (ofNet(kind)) {
      t.net = true;
      if (o.op != "set") t.netShape = true;
    }
    if (o.op == "raster") t.things.insert("raster|" + r.tile);
    if (o.op == "rule" || o.op == "content" || o.op == "area") t.things.insert(o.op + "|" + o.k + "|" + (r.p.empty() ? o.id : r.p));
    if (r.empty()) continue;
    if (!r.p.empty()) {
      t.things.insert("p|" + r.p);
    } else if (!r.tile.empty()) {
      t.things.insert(r.k + "|" + r.tile + "|" + std::to_string(r.n));
      t.inLists.insert(r.k + "|" + r.tile);
      if (o.op == "del" || o.op == "hide") t.lists.insert(r.k + "|" + r.tile);
    } else {
      std::string key = r.k + "|" + std::to_string(r.n);
      // (no number: by where it is, to the decimetre)
      if (r.n < 0)
        for (const double v : r.at) key += "|" + std::to_string(static_cast<long long>(std::llround(v * 10)));
      t.things.insert(key);
    }
  }
  return t;
}

bool meets(const std::set<std::string>& a, const std::set<std::string>& b) {
  for (const std::string& k : a)
    if (b.count(k)) return true;
  return false;
}

/** does a later step (`b`) build on an earlier one (`a`)? */
bool buildsOn(const Touch& b, const Touch& a) {
  if (meets(a.things, b.things)) return true;
  if (a.netShape && b.net) return true;
  if (a.net && b.netShape) return true;
  return meets(a.lists, b.inLists);
}

}  // namespace

std::vector<size_t> Editor::stepFollowers(size_t step) const {
  std::vector<size_t> out;
  if (step >= session.cursor) return out;
  std::vector<Touch> gone{touchOf(session.steps[step], session.id)};
  for (size_t j = step + 1; j < session.cursor; j++) {
    const Touch t = touchOf(session.steps[j], session.id);
    bool on = false;
    for (const Touch& g : gone) on = on || buildsOn(t, g);
    if (!on) continue;
    out.push_back(j);
    gone.push_back(t);
  }
  return out;
}

bool Editor::revertStep(size_t step) {
  if (step >= session.cursor) return false;
  std::vector<size_t> go = stepFollowers(step);
  go.insert(go.begin(), step);
  std::vector<Step> taken;
  for (size_t k = go.size(); k-- > 0;) {
    taken.insert(taken.begin(), std::move(session.steps[go[k]]));
    session.steps.erase(session.steps.begin() + static_cast<std::ptrdiff_t>(go[k]));
  }
  std::vector<patch::Op> ops;
  for (const Step& s : taken) ops.insert(ops.end(), s.ops.begin(), s.ops.end());
  session.cursor -= taken.size();
  // (kept where the undone steps are: "Redo" does them again, the first taken first)
  session.steps.insert(session.steps.begin() + static_cast<std::ptrdiff_t>(session.cursor), std::make_move_iterator(taken.begin()), std::make_move_iterator(taken.end()));
  session.save();
  const std::optional<patch::Ref> was = selected && selected->editable() ? std::optional<patch::Ref>(selected->ref) : std::nullopt;
  sync();
  regen(ops);
  selected = std::nullopt;
  if (was) reselect(*was);
  reselectOthers();
  changed();
  return true;
}

}  // namespace fs::ed
