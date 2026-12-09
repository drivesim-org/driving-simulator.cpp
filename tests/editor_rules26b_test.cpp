// SPDX-License-Identifier: AGPL-3.0-only
/**
 * World rules of 2.6.0's second pass (lane x – patch/worldrules.h; docs/EDITOR.md 5.8 "World-wide rules", as built
 * 2.6.0):
 *
 *  - `gen.laneW`: the lanes of a residential street of the usual width made 3.25 m wide – the record's lanes and its
 *    carriageway as much wider (what the road is meshed and its lanes are laid by), the road's record as read kept for
 *    the picture (netBase); a road whose lanes were mapped another width, and one of a class the rule does not hold
 *    for, keep theirs; the sheet's count of the roads it changes;
 *  - `traffic`: the share of the traffic on roads of a class (in town, out of town) – what the game's density asks;
 *  - both known to the format (in range, out of range).
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "patch/worldrules.h"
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

EdgeJson road(int cls, double lw, double z) {
  EdgeJson e;
  e.a = 0;
  e.b = 1;
  e.c = cls;
  e.q = packEdgePoints({0, 50, z, 100, 50, z, 200, 50, z});
  e.lf = e.lb = 1;
  e.lw = lw;
  e.w = 2 * lw + 0.5;
  e.mf = e.mb = 50;
  e.f = EF_URBAN;
  return e;
}

WorldRule rule(const std::string& key, double v, std::vector<int> cls = {}, int urban = -1) {
  WorldRule r;
  r.p = "p-test:" + key;
  r.key = key;
  r.v = v;
  r.in.cls = std::move(cls);
  r.in.urban = urban;
  return r;
}

void lanes() {
  std::printf("  lane widths\n");
  CHECK(ruleDef("gen.laneW") && ruleDef("traffic") && ruleUsual("gen.laneW", RESIDENTIAL, true) == CLASS_LANE_WIDTH[RESIDENTIAL] && ruleUsual("traffic", PRIMARY, false) == 1, "known, with their usual values");
  WorldRules rules;
  rules.list.push_back(rule("gen.laneW", 3.25, {RESIDENTIAL}));
  WorldChunkJson chunk;
  const double usual = CLASS_LANE_WIDTH[RESIDENTIAL];
  chunk.edges.emplace_back(10, road(RESIDENTIAL, usual, 0));
  chunk.edges.emplace_back(11, road(RESIDENTIAL, 3.0, 50));  // (mapped another width)
  chunk.edges.emplace_back(12, road(PRIMARY, CLASS_LANE_WIDTH[PRIMARY], 100));  // (a class the rule does not hold for)
  const double w10 = chunk.edges[0].second.w, w11 = chunk.edges[1].second.w, w12 = chunk.edges[2].second.w;
  std::unordered_map<int, EdgeJson> netBase;
  std::unordered_set<int> touched;
  const int n = applyRulesNet(rules, chunk, netBase, touched);
  const EdgeJson& a = chunk.edges[0].second;
  CHECK(n == 1 && touched.count(10) && netBase.count(10) && std::abs(netBase.at(10).lw - usual) < 1e-9, "one road changed, its record as read kept for the picture (%d)", n);
  CHECK(std::abs(a.lw - 3.25) < 1e-9 && std::abs(a.w - (w10 + 2 * (3.25 - usual))) < 0.011, "its lanes 3.25 m, the carriageway as much wider (%g → %g)", w10, a.w);
  CHECK(chunk.edges[1].second.lw == 3.0 && chunk.edges[1].second.w == w11 && chunk.edges[2].second.w == w12, "a mapped width and another class keep theirs");
}

void traffic() {
  std::printf("  traffic by class\n");
  WorldRules rules;
  rules.list.push_back(rule("traffic", 0.3, {RESIDENTIAL}, 1));
  rules.list.push_back(rule("traffic", 2, {PRIMARY}));
  CHECK(std::abs(rules.value("traffic", RESIDENTIAL, true, 0, 0) - 0.3) < 1e-9 && rules.value("traffic", RESIDENTIAL, false, 0, 0) == 1, "residential streets in town: 30 %%; out of town as set");
  CHECK(std::abs(rules.value("traffic", PRIMARY, false, 0, 0) - 2) < 1e-9 && rules.value("traffic", MOTORWAY, false, 0, 0) == 1, "main roads 200 %%; motorways as set");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  lanes();
  traffic();
  if (failures) {
    std::printf("editor_rules26b_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_rules26b_test: ok\n");
  return 0;
}
