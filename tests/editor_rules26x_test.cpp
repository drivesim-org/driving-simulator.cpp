// SPDX-License-Identifier: AGPL-3.0-only
/**
 * World rules of the roads lane (2.6.x – patch/worldrules.h; docs/EDITOR.md 5.8 "World-wide rules", as built 2.6.x):
 *
 *  - `gen.kerbR`: a junction of four roads in a chunk – the corners whose lesser road the rule holds for get its
 *    radius, the roads' cuts follow (as the build works them out); a corner of two main roads the rule does not hold
 *    for, and the corners beside a mouth over a continuous pavement, keep the record's; the roads' records as read are
 *    kept for the picture; the cuts are told to the other chunk (TaperSeen);
 *  - `gen.woodEdge`: a tile's trees – those at a wood's edge (forest within 15 m of a meadow) thinned to none with 0,
 *    a younger neighbour beside each with 2 (not editable: id −1), as they are with 1, and where the rule's scope
 *    names road classes not at all; the trees deep in the wood and on the meadow never;
 *  - the editor: the junction of the test town made rounder by a rule (`Editor::addRule`), live in the world; the
 *    rules' sheet shows a card for each, the wood rule's note in place of a count of roads.
 */
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "patch/worldrules.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "town.h"
#include "townplace.h"
#include "ui/editor/rules.h"
#include "ui/editor/texts.h"
#include "world/cover.h"
#include "world/types.h"
#include "world/world.h"
#include "world/worldjson.h"

using namespace fs;
using namespace fs::patch;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

WorldRule rule(const std::string& key, double v, std::vector<int> cls = {}) {
  WorldRule r;
  r.p = "p-test:" + key;
  r.key = key;
  r.v = v;
  r.in.cls = std::move(cls);
  return r;
}

/** a road from the junction 0 at (0, 0) out to (dx, dz) · 100 m, to a junction of its own (not in the chunk) */
EdgeJson arm(int cls, double dx, double dz, int far) {
  EdgeJson e;
  e.a = 0;
  e.b = far;
  e.c = cls;
  e.p = {0, 50, 0, dx * 50, 50, dz * 50, dx * 100, 50, dz * 100};
  e.lf = e.lb = 1;
  e.lw = 3;
  e.w = 6.5;
  e.sl = e.sr = 2;
  e.mf = e.mb = 50;
  e.f = EF_URBAN;
  e.ca = 6;
  return e;
}

void kerbRadius() {
  std::printf("  kerb radius\n");
  CHECK(ruleDef("gen.kerbR") && ruleUsual("gen.kerbR", PRIMARY, true) == 8 && ruleUsual("gen.kerbR", RESIDENTIAL, true) == 5.5, "known, with the build's radii (%g, %g)",
        ruleUsual("gen.kerbR", PRIMARY, true), ruleUsual("gen.kerbR", RESIDENTIAL, true));
  WorldChunkJson chunk;
  // (counter-clockwise seen from above, north up: east, north, west, south – two main roads east and north)
  chunk.edges.emplace_back(10, arm(PRIMARY, 1, 0, 1));
  chunk.edges.emplace_back(11, arm(PRIMARY, 0, -1, 2));
  chunk.edges.emplace_back(12, arm(RESIDENTIAL, -1, 0, 3));
  chunk.edges.emplace_back(13, arm(RESIDENTIAL, 0, 1, 4));
  NodeJson n;
  n.x = 0;
  n.y = 50;
  n.z = 0;
  for (int e : {10, 11, 12, 13}) {
    ArmJson a;
    a.e = e;
    n.arms.push_back(a);
  }
  n.fr = {8, 5.5, 5.5, 5.5};
  chunk.nodes.emplace_back(0, n);
  WorldChunkJson withMouth = chunk;
  WorldRules rules;
  rules.list.push_back(rule("gen.kerbR", 12, {RESIDENTIAL}));
  std::unordered_map<int, EdgeJson> netBase;
  std::unordered_set<int> touched;
  TaperSeen seen;
  std::vector<int> late;
  const int changed = applyRulesNet(rules, chunk, netBase, touched, &seen, &late);
  const NodeJson& got = chunk.nodes[0].second;
  CHECK(changed == 4 && got.fr.size() == 4, "the junction's four roads changed (%d)", changed);
  if (got.fr.size() == 4) {
    CHECK(std::abs(got.fr[0] - 8) < 0.01, "the corner of the two main roads keeps its radius (%.2f)", got.fr[0]);
    for (size_t i = 1; i < 4; i++) CHECK(std::abs(got.fr[i] - 12) < 0.01, "corner %zu: 12 m (%.2f)", i, got.fr[i]);
  }
  CHECK(chunk.edges[2].second.ca > 10 && chunk.edges[3].second.ca > 10, "the side streets end further out (%.2f, %.2f)", chunk.edges[2].second.ca, chunk.edges[3].second.ca);
  CHECK(netBase.count(12) && std::abs(netBase.at(12).ca - 6) < 1e-9 && touched.count(13), "the records as read kept for the picture");
  CHECK(seen.cut.count(12LL * 2) && late.size() == 4, "the cuts told to the chunks of the roads' other ends (%zu)", late.size());
  // a mouth over a continuous pavement (the south road): its two corners stay
  withMouth.edges[3].second.mk = 1;
  std::unordered_map<int, EdgeJson> nb2;
  std::unordered_set<int> t2;
  applyRulesNet(rules, withMouth, nb2, t2);
  const NodeJson& m = withMouth.nodes[0].second;
  CHECK(m.fr.size() == 4 && std::abs(m.fr[1] - 12) < 0.01 && std::abs(m.fr[2] - 5.5) < 0.01 && std::abs(m.fr[3] - 5.5) < 0.01, "beside a mouth the corners stay (%.2f %.2f %.2f)",
        m.fr.size() == 4 ? m.fr[1] : 0, m.fr.size() == 4 ? m.fr[2] : 0, m.fr.size() == 4 ? m.fr[3] : 0);
  // the rule at the build's radius changes nothing it would not have
  WorldChunkJson same;
  same.edges = chunk.edges;
  same.nodes = chunk.nodes;
  std::unordered_map<int, EdgeJson> nb3;
  std::unordered_set<int> t3;
  CHECK(applyRulesNet(rules, same, nb3, t3) == 0, "applied again: nothing more to do");
}

void woodEdges() {
  std::printf("  wood edges\n");
  CHECK(ruleDef("gen.woodEdge") && ruleDef("gen.woodEdge")->lists && ruleUsual("gen.woodEdge", -1, false) == 1, "known: a rule of the tiles' lists, usually 1");
  // a tile 200 m across round (100, 100): forest west of x = 100, meadow east of it
  const std::function<int(double, double)> cover = [](double x, double z) -> int {
    if (x < 0 || z < 0 || x >= 200 || z >= 200) return -1;
    return x < 100 ? COVER_FOREST : COVER_MEADOW;
  };
  const auto ground = [](double, double) { return 51.0; };
  const std::vector<float> base{40, 50, 100, 18, 1, 95, 50, 100, 16, 1, 92, 50, 60, 15, 2, 150, 50, 100, 9, 3};
  CHECK(!atWoodEdge(cover, 40, 100) && atWoodEdge(cover, 95, 100) && atWoodEdge(cover, 92, 60) && !atWoodEdge(cover, 150, 100), "the two trees near the meadow are at the edge");
  const auto run = [&](double v, std::vector<int> cls, std::vector<float>& trees, std::vector<int32_t>& ids) {
    WorldRules rules;
    rules.list.push_back(rule("gen.woodEdge", v, std::move(cls)));
    trees = base;
    ids = {0, 1, 2, 3};
    return relayWoodEdges(rules, cover, 100, 100, 200, trees, ids, ground);
  };
  std::vector<float> trees;
  std::vector<int32_t> ids;
  CHECK(run(0, {}, trees, ids) == 2 && ids == std::vector<int32_t>({0, 3}), "none: the edge's trees go, the wood's and the meadow's stay (%zu left)", ids.size());
  CHECK(run(1, {}, trees, ids) == 0 && trees == base, "as the map has them: nothing changes");
  const int more = run(2, {}, trees, ids);
  int young = 0;
  for (size_t i = 0; i < ids.size(); i++)
    if (ids[i] == -1) {
      young++;
      CHECK(trees[i * 5 + 1] == 51 && trees[i * 5 + 3] < 16 && trees[i * 5 + 4] >= 1, "a younger tree on the ground (%.1f m)", trees[i * 5 + 3]);
    }
  CHECK(more == young && young >= 1 && ids.size() == 4 + static_cast<size_t>(young), "twice: a younger neighbour beside the edge's trees (%d)", young);
  CHECK(run(0, {RESIDENTIAL}, trees, ids) == 0, "a scope of road classes holds for no wood");
}

void live() {
  std::printf("  live in the editor\n");
  plat::localStorage().removeItem(ed::SESSION_KEY);
  Place p;
  const int id = p.town.node(1, 1);
  const Node* n = p.world().nodes[id];
  CHECK(n && n->arms.size() == 4, "the town's middle junction");
  if (!n) return;
  std::vector<double> before = n->fr;
  patch::RuleScope everywhere;
  CHECK(p.ed->addRule("gen.kerbR", 14, everywhere), "a rule: 14 m");
  for (int k = 0; k < 5; k++) p.settle();
  n = p.world().nodes[id];
  int rounder = 0;
  for (size_t i = 0; n && i < n->fr.size(); i++) rounder += n->fr[i] > (i < before.size() ? before[i] : 0) + 1 ? 1 : 0;
  CHECK(rounder >= 2, "the junction's corners rounder in the world (%d of %zu)", rounder, n ? n->fr.size() : 0);
  // the sheet: a card each, the wood rule's note
  ed::RulesHost h;
  h.editor = p.ed.get();
  h.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
  ed::RulesUi ui(h);
  const dom::El into = dom::el("div");
  dom::body().append(into);
  ui.panel(into);
  CHECK(into.querySelector(".ed-rule[data-rule=\"gen.kerbR\"]") && into.querySelector(".ed-rule[data-rule=\"gen.woodEdge\"]"), "a card for each rule");
  ui.begin("gen.woodEdge");
  into.replaceChildren();
  ui.panel(into);
  const dom::El note = into.querySelector(".ed-rule-woods");
  CHECK(note && dom::native::text(note).find("Changes no road") != std::string::npos && !into.querySelector(".ed-rule-changes:not(.ed-rule-woods)"), "the wood rule's note in place of a count of roads");
  CHECK(ui.draftValue == 1, "it begins with the usual share (%g)", ui.draftValue);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  kerbRadius();
  woodEdges();
  live();
  if (failures) {
    std::printf("editor_rules26x_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_rules26x_test: ok\n");
  return 0;
}
