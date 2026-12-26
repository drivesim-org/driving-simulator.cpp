// SPDX-License-Identifier: AGPL-3.0-only
// LINK: patch world core platform geo
/**
 * World-wide rules (lane H, N7 – src/patch/worldrules, the applier's part; docs/EDITOR.md 5.8):
 *
 *  - the registry: the rules a game knows, their usual values (the map build's), where a rule holds, the later rule
 *    winning, a rule taken away, one of an unknown key or with a value it cannot have, one in an area;
 *  - the applier on a piece of network made by hand: with no rule – and with a rule of the usual value – nothing
 *    changes; each rule changes exactly what it says (limits of the class's usual value, raised kerbs, pavements of
 *    the usual width, the taper at a joint of two widths, the verges only in the picture) and nothing else; a road's
 *    own change in a patch wins over a rule;
 *  - the lamps: laid anew along a lit street at the rule's spacing, the other things of the tile stay;
 *  - what a rule would change in a loaded world (the editor's preview), and what it may reach.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "patch/apply.h"
#include "patch/worldrules.h"
#include "town.h"
#include "spatial/grid.h"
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

const char* const BUILT = "2026-11-20T08:00:00.000Z";

Op ruleOp(const std::string& id, const std::string& key, double v, const char* in = nullptr) {
  Op o;
  o.op = "rule";
  o.id = id;
  o.k = key;
  o.v = Json(v);
  if (in) {
    Json j;
    Json::parse(in, j);
    o.more.set("in", j);
  }
  return o;
}

Op gone(const std::string& p) {
  Op o;
  o.op = "del";
  o.t.k = "rule";
  o.t.p = p;
  return o;
}

std::shared_ptr<PatchDoc> docOf(const std::string& id, std::vector<Op> ops) {
  auto d = std::make_shared<PatchDoc>();
  d->id = id;
  d->base.push_back(Base{"", BUILT, ""});
  d->ops = std::move(ops);
  describe(*d);
  return d;
}

EdgeJson road(int a, int b, double ax, double az, double bx, double bz, int cls, bool urban, double w, double mf, double sw) {
  EdgeJson e;
  e.a = a;
  e.b = b;
  e.c = cls;
  for (int k = 0; k <= 5; k++) e.p.insert(e.p.end(), {ax + (bx - ax) * k / 5, 100, az + (bz - az) * k / 5});
  e.lf = 1;
  e.lb = 1;
  e.lw = w / 2;
  e.w = w;
  e.mf = e.mb = mf;
  e.f = urban ? static_cast<int>(EF_URBAN) : 0;
  e.sl = e.sr = sw;
  return e;
}

NodeJson node(double x, double z, std::vector<int> arms) {
  NodeJson n;
  n.x = x;
  n.y = 100;
  n.z = z;
  for (int e : arms) {
    ArmJson a;
    a.e = e;
    n.arms.push_back(a);
  }
  return n;
}

/**
 * A piece of network:  E0 a street in town (limit 50, pavements of 1.8 m) and E1 its continuation with a signed 30;
 * E2 a main road out of town without pavements; E3 a main road in town (pavements of 2.2 m, a lowered kerb on its
 * left, a verge of 1 m before its right pavement); E4 → E5 a main road out of town that has three lanes and then two,
 * meeting straight at node 7 (the usual taper: 2 m each).
 */
WorldChunkJson piece() {
  WorldChunkJson c;
  c.nodes = {{0, node(0, 0, {0, 3})}, {1, node(100, 0, {0, 1})}, {2, node(200, 0, {1})}, {3, node(0, 100, {2, 3})}, {4, node(100, 100, {2})},
             {6, node(0, 500, {4})},  {7, node(100, 500, {4, 5})}, {8, node(200, 500, {5})}};
  c.edges.emplace_back(0, road(0, 1, 0, 0, 100, 0, RESIDENTIAL, true, 5.5, 50, 1.8));
  c.edges.emplace_back(1, road(1, 2, 100, 0, 200, 0, RESIDENTIAL, true, 5.5, 30, 1.8));
  c.edges.emplace_back(2, road(3, 4, 0, 100, 100, 100, PRIMARY, false, 7, 100, 0));
  EdgeJson e3 = road(0, 3, 0, 0, 0, 100, PRIMARY, true, 7, 50, 2.2);
  auto left = std::make_shared<RoadSideJson>();
  left->k = KERB_LOWERED;
  e3.xl = left;
  auto right = std::make_shared<RoadSideJson>();
  right->v = 1.0;
  e3.xr = right;
  e3.sr = 3.2;
  c.edges.emplace_back(3, e3);
  EdgeJson e4 = road(6, 7, 0, 500, 100, 500, PRIMARY, false, 9.75, 100, 0);
  e4.lf = 2;
  e4.cb = 2;
  EdgeJson e5 = road(7, 8, 100, 500, 200, 500, PRIMARY, false, 6.5, 100, 0);
  e5.ca = 2;
  c.edges.emplace_back(4, e4);
  c.edges.emplace_back(5, e5);
  return c;
}

const EdgeJson& edgeOf(const WorldChunkJson& c, int id) {
  for (const auto& [n, e] : c.edges)
    if (n == id) return e;
  static EdgeJson none;
  return none;
}

/** the piece with these rules applied */
WorldChunkJson applied(std::vector<Op> ops, PatchSet* keep = nullptr) {
  PatchSet own;
  PatchSet& set = keep ? *keep : own;
  set.generated = BUILT;
  set.add(docOf("p-rules000000000001", std::move(ops)));
  WorldChunkJson c = piece();
  set.applyNet(c, "");
  return c;
}

void registry() {
  CHECK(ruleDefs().size() == 12 /* 2.6 lane x: gen.signH; second pass: gen.laneW, traffic; 2.6.x roads: gen.kerbR, gen.woodEdge */ && ruleDef("gen.laneW") && ruleDef("traffic") && ruleDef("gen.kerb") && ruleDef("limit") && !ruleDef("gen.nothing"), "the rules this game knows");
  CHECK(ruleUsual("limit", RESIDENTIAL, true) == 50 && ruleUsual("limit", RESIDENTIAL, false) == 100 && ruleUsual("limit", MOTORWAY, false) == 0 && ruleUsual("limit", MOTORWAY_LINK, false) == 80 &&
            ruleUsual("limit", SERVICE, true) == 30,
        "the usual limits of roads.ts");
  CHECK(ruleUsual("gen.kerb", RESIDENTIAL, true) == 0.12 && ruleUsual("gen.walk", PRIMARY, true) == 2.2 && ruleUsual("gen.walk", RESIDENTIAL, true) == 1.8 && ruleUsual("gen.verge", 0, false) == 1.7 &&
            ruleUsual("gen.vergeWalk", 0, false) == 0.5 && ruleUsual("gen.taper", 0, false) == 4 && ruleUsual("gen.lamps", PRIMARY, true) == 34 && ruleUsual("gen.lamps", RESIDENTIAL, true) == 40,
        "the map build's numbers");
  RuleScope s = scopeFrom(Json());
  CHECK(s.everywhere() && scopeJson(s).isNull() && s.holds(TRACK, false, 1e6, -1e6), "no `in`: everywhere");
  Json in;
  Json::parse("{\"cls\":[11,12],\"urban\":1}", in);
  s = scopeFrom(in);
  CHECK(s.holds(RESIDENTIAL, true, 0, 0) && !s.holds(RESIDENTIAL, false, 0, 0) && !s.holds(PRIMARY, true, 0, 0) && scopeJson(s).stringify() == in.stringify(), "classes, in town: %s",
        scopeJson(s).stringify().c_str());
  s.area = "p-x:1";
  s.ring = {0, 0, 10, 0, 10, 10, 0, 10};
  CHECK(s.holds(RESIDENTIAL, true, 5, 5) && !s.holds(RESIDENTIAL, true, 15, 5), "inside an area");

  PatchSet set;
  set.generated = BUILT;
  Op area;
  area.op = "area";
  area.id = "a1";
  area.p = {-10, -10, 50, -10, 50, 50, -10, 50};
  area.rule = Json::makeObject();
  set.add(docOf("p-rules000000000001", {ruleOp("1", "gen.kerb", 0.15), ruleOp("2", "gen.kerb", 0.08, "{\"urban\":1}"), ruleOp("3", "gen.nothing", 1), ruleOp("4", "gen.kerb", 7), area,
                                        ruleOp("5", "limit", 30, "{\"area\":\"p-rules000000000001:a1\"}"), ruleOp("6", "limit", 20, "{\"area\":\"p-rules000000000001:zz\"}")}));
  set.add(docOf("p-rules000000000002", {gone("p-rules000000000001:2"), gone("p-rules000000000001:9")}), true);
  const WorldRules& r = set.rules();
  CHECK(r.list.size() == 2 && r.list[0].key == "gen.kerb" && r.list[1].key == "limit" && r.list[1].in.ring.size() == 8, "two rules in force: %zu", r.list.size());
  CHECK(r.at("gen.kerb", RESIDENTIAL, true, 0, 0) == 0.15, "the rule taken away holds no more");
  CHECK(r.value("limit", RESIDENTIAL, true, 0, 0) == 30 && r.value("limit", RESIDENTIAL, true, 100, 0) == 50, "in the area 30, elsewhere the usual");
  const Loaded& one = set.patches[0];
  const Loaded& two = set.patches[1];
  CHECK(one.report[0].state == OpState::Applied && one.report[1].state == OpState::Obsolete && one.report[2].state == OpState::Unsupported && one.report[3].state == OpState::Unsupported &&
            one.report[5].state == OpState::Applied && one.report[6].state == OpState::Orphaned,
        "the report: %s", set.reportText().c_str());
  CHECK(two.report[0].state == OpState::Applied && two.report[1].state == OpState::Orphaned, "the `del`s: one found, one not");
  // the later rule wins where both hold
  PatchSet later;
  later.add(docOf("p-rules000000000003", {ruleOp("1", "gen.walk", 2.5), ruleOp("2", "gen.walk", 3, "{\"cls\":[11]}"), ruleOp("3", "gen.walk", 2, "{\"urban\":0}")}));
  const WorldRules& l = later.rules();
  CHECK(l.value("gen.walk", RESIDENTIAL, true, 0, 0) == 3 && l.value("gen.walk", PRIMARY, true, 0, 0) == 2.5 && l.value("gen.walk", RESIDENTIAL, false, 0, 0) == 2, "the later rule wins");
  // a rule made and taken away in one patch: nothing is left
  std::vector<Op> ops = {ruleOp("1", "gen.kerb", 0.2), gone("p-session00000001:1"), ruleOp("2", "limit", 30)};
  compact(ops);
  CHECK(ops.size() == 1 && ops[0].op == "rule" && ops[0].id == "2", "compacted: %zu", ops.size());
  // what the patch needs
  auto d = docOf("p-rules000000000004", {ruleOp("1", "gen.verge", 3), ruleOp("2", "gen.lamps", 20)});
  bool regen = false, attr = false;
  for (const std::string& n : d->needs) {
    regen = regen || n == "regen-road";
    attr = attr || n == "tile-attr";
  }
  CHECK(regen && attr, "a picture rule needs the roads made anew, the lamps the tiles' lists");
  // written and read again: the rule's `in` stays
  PatchDoc back;
  CHECK(parsePatch(patchText(*docOf("p-rules000000000005", {ruleOp("1", "limit", 30, "{\"cls\":[11],\"urban\":1}")})), back) && back.ops.size() == 1 && back.ops[0].op == "rule" &&
            back.ops[0].k == "limit" && back.ops[0].v.asNum() == 30 && scopeFrom(back.ops[0].more.at("in")).cls == std::vector<int>{11},
        "the file keeps the rule");
}

void nothingWithoutRules() {
  const std::string plain = jsonText(piece());
  PatchSet set;
  const WorldChunkJson none = applied({}, &set);
  CHECK(jsonText(none) == plain && set.netBase.empty() && set.netTouched.empty(), "no rule: nothing changes");
  // every rule at its usual value: nothing changes either
  PatchSet usual;
  const WorldChunkJson same = applied({ruleOp("1", "gen.kerb", 0.12), ruleOp("2", "gen.verge", 1.7), ruleOp("3", "gen.vergeWalk", 0.5), ruleOp("4", "gen.taper", 4), ruleOp("5", "limit", 50, "{\"urban\":1,\"cls\":[11]}"),
                                       ruleOp("6", "gen.walk", 1.8, "{\"cls\":[11]}"), ruleOp("7", "gen.walk", 2.2, "{\"cls\":[4]}"), ruleOp("8", "gen.lamps", 40)},
                                      &usual);
  CHECK(jsonText(same) == plain && usual.netBase.empty() && usual.netTouched.empty(), "rules of the usual values: nothing changes (%zu, %zu)", usual.netBase.size(), usual.netTouched.size());
}

void limits() {
  PatchSet set;
  const WorldChunkJson c = applied({ruleOp("1", "limit", 30, "{\"cls\":[11],\"urban\":1}"), ruleOp("2", "limit", 80, "{\"urban\":0}")}, &set);
  CHECK(edgeOf(c, 0).mf == 30 && edgeOf(c, 0).mb == 30, "the street in town: 30 (%g)", edgeOf(c, 0).mf);
  CHECK(edgeOf(c, 1).mf == 30, "the signed 30 stays");
  CHECK(edgeOf(c, 2).mf == 80 && edgeOf(c, 4).mf == 80 && edgeOf(c, 5).mf == 80, "the roads out of town: 80");
  CHECK(edgeOf(c, 3).mf == 50, "the main road in town is no residential street: 50");
  CHECK(set.netTouched.count(0) && set.netTouched.count(2) && !set.netTouched.count(1) && !set.netTouched.count(3) && set.netBase.empty(), "the roads changed; no picture changes");
  // a road's own limit in a patch wins over the rule
  Op own;
  own.op = "set";
  own.t.k = "edge";
  own.t.n = 0;
  own.v = Json::makeObject();
  own.v.set("mf", Json(40));
  own.v.set("mb", Json(40));
  const WorldChunkJson o = applied({ruleOp("1", "limit", 30, "{\"cls\":[11]}"), own});
  CHECK(edgeOf(o, 0).mf == 40, "the road's own change wins: %g", edgeOf(o, 0).mf);
}

void kerbs() {
  PatchSet set;
  const WorldChunkJson c = applied({ruleOp("1", "gen.kerb", 0.16)}, &set);
  const EdgeJson& e0 = edgeOf(c, 0);
  CHECK(e0.xl && e0.xl->kh && *e0.xl->kh == 0.16 && e0.xr && e0.xr->kh && kerbHeight(e0.xr.get()) == 0.16, "the street's raised kerbs: 0.16");
  const EdgeJson& e3 = edgeOf(c, 3);
  CHECK(e3.xl && !e3.xl->kh && kerbHeight(e3.xl.get()) == KERB_HEIGHTS[KERB_LOWERED], "the lowered kerb stays");
  CHECK(e3.xr && e3.xr->kh && *e3.xr->kh == 0.16 && e3.xr->v == 1.0, "the raised one beside a verge: 0.16, its verge kept");
  CHECK(!edgeOf(c, 2).xl && !edgeOf(c, 2).xr, "a road without pavements has no kerb to change");
  CHECK(set.netBase.count(0) && set.netBase.count(3) && !set.netBase.count(2) && !set.netBase[0].xl, "the picture of the kerbed roads is made anew (their records as read kept)");
  // the world takes the height: the physics' kerb
  WorldJson wj;
  wj.nodes.resize(9);
  for (const auto& [id, n] : c.nodes) wj.nodes[static_cast<size_t>(id)] = n;
  for (const auto& [id, e] : c.edges) wj.edges.push_back(e);
  World w(wj);
  CHECK(w.edges[0] && std::fabs(w.edges[0]->kerbL - 0.16) < 1e-9 && std::fabs(w.edges[3]->kerbL - KERB_HEIGHTS[KERB_LOWERED]) < 1e-9, "the world's kerbs: %g", w.edges[0] ? w.edges[0]->kerbL : -1);
  // a side's record keeps the height through a file
  RoadSideJson s;
  s.kh = 0.16;
  RoadSideJson back;
  CHECK(jsonParse(jsonText(s), back) && back.kh && *back.kh == 0.16 && !sideIsPlain(&back), "`kh` in a record's file");
}

void pavements() {
  PatchSet set;
  const WorldChunkJson c = applied({ruleOp("1", "gen.walk", 2.5)}, &set);
  CHECK(edgeOf(c, 0).sl == 2.5 && edgeOf(c, 0).sr == 2.5 && edgeOf(c, 1).sl == 2.5, "the streets' pavements of the usual 1.8: 2.5");
  CHECK(edgeOf(c, 3).sl == 2.5 && edgeOf(c, 3).sr == 3.5, "the main road's of 2.2: 2.5 (behind its verge of 1 m: 3.5 in all – %g)", edgeOf(c, 3).sr);
  CHECK(edgeOf(c, 2).sl == 0 && edgeOf(c, 2).sr == 0, "no pavement: none comes");
  CHECK(set.netBase.count(0) && set.netBase[0].sl == 1.8, "made anew, as read kept");
  // only those of a class, and a pavement mapped with another width stays
  WorldChunkJson only = applied({ruleOp("1", "gen.walk", 3, "{\"cls\":[4]}")});
  CHECK(edgeOf(only, 0).sl == 1.8 && edgeOf(only, 3).sl == 3, "only the main road's");
  PatchSet odd;
  odd.add(docOf("p-rules000000000009", {ruleOp("1", "gen.walk", 3)}));
  WorldChunkJson p = piece();
  for (auto& [id, e] : p.edges)
    if (id == 0) e.sl = 2.75;
  odd.applyNet(p, "");
  CHECK(edgeOf(p, 0).sl == 2.75 && edgeOf(p, 0).sr == 3, "a pavement mapped 2.75 m wide stays, the other one gets 3 m");
}

void tapers() {
  PatchSet set;
  const WorldChunkJson c = applied({ruleOp("1", "gen.taper", 30)}, &set);
  CHECK(edgeOf(c, 4).cb == 15 && edgeOf(c, 5).ca == 15, "three lanes to two: 15 m on each side (%g, %g)", edgeOf(c, 4).cb, edgeOf(c, 5).ca);
  CHECK(edgeOf(c, 4).ca == 0 && edgeOf(c, 5).cb == 0, "their other ends stay");
  CHECK(edgeOf(c, 0).cb == 0 && edgeOf(c, 1).ca == 0, "a joint of the same width has no taper");
  CHECK(edgeOf(c, 0).ca == 0 && edgeOf(c, 3).ca == 0, "a corner is no taper");
  CHECK(set.netBase.count(4) && set.netBase.count(5) && set.netBase.size() == 2, "the two roads are made anew");
  // as long as the roads let it: at most 80 % of a road whose other end is a dead end
  const WorldChunkJson longer = applied({ruleOp("1", "gen.taper", 80, "{\"urban\":0}")});
  CHECK(edgeOf(longer, 4).cb == 40 && edgeOf(longer, 5).ca == 40, "80 m: 40 on each side");
  const WorldChunkJson town = applied({ruleOp("1", "gen.taper", 30, "{\"urban\":1}")});
  CHECK(edgeOf(town, 4).cb == 2, "a rule for the towns leaves the country road alone");
}

/**
 * The joint at node 7 in one chunk (E4's end b, E5, nodes 7 and 8), E4's other end in another (node 6, and E4 once
 * more): the copy of E4 in the other chunk takes the taper too – read after the joint's chunk from what was decided
 * there, read before it put in anew from the joint's chunk (PatchSet::taperLate).
 */
void tapersAcross() {
  const auto split = [](bool joint) {
    const WorldChunkJson all = piece();
    WorldChunkJson c;
    for (const auto& n : all.nodes)
      if (joint ? (n.first == 7 || n.first == 8) : n.first == 6) c.nodes.push_back(n);
    for (const auto& e : all.edges)
      if (e.first == 4 || (joint && e.first == 5)) c.edges.push_back(e);
    return c;
  };
  const auto fresh = [](PatchSet& set) {
    set.generated = BUILT;
    set.add(docOf("p-rules000000000001", {ruleOp("1", "gen.taper", 30)}));
  };
  {
    PatchSet set;
    fresh(set);
    WorldChunkJson k2 = split(true), k1 = split(false);
    set.applyNet(k2, "0_0");
    CHECK(edgeOf(k2, 4).cb == 15 && edgeOf(k2, 5).ca == 15, "the joint's chunk: 15 m on each side");
    CHECK(set.taperLate.count(4) && set.taperLate.at(4).cb == 15 && !set.taperLate.count(5), "E4 reaches into another chunk, E5 does not");
    set.applyNet(k1, "-1_0");
    CHECK(edgeOf(k1, 4).cb == 15 && edgeOf(k1, 4).ca == 0, "the other chunk read later: its E4 has the taper too (%g)", edgeOf(k1, 4).cb);
    CHECK(set.netBase.count(4) && set.netBase.at(4).cb == 2, "… and is made anew from the record as read");
  }
  {
    PatchSet set;
    fresh(set);
    WorldChunkJson k1 = split(false), k2 = split(true);
    set.applyNet(k1, "-1_0");
    CHECK(edgeOf(k1, 4).cb == 2, "read first, the other chunk knows nothing of the joint");
    set.applyNet(k2, "0_0");
    CHECK(set.taperLate.count(4) && set.taperLate.at(4).cb == 15, "the joint's chunk hands its E4 over (to be put in anew)");
  }
}

void verges() {
  PatchSet set;
  const std::string plain = jsonText(piece());
  const WorldChunkJson c = applied({ruleOp("1", "gen.verge", 3)}, &set);
  CHECK(jsonText(c) == plain, "the records stay");
  CHECK(set.netBase.count(2) && set.netBase.count(4) && set.netBase.count(5) && !set.netBase.count(0) && !set.netBase.count(3), "the roads without a pavement are made anew: %zu", set.netBase.size());
  PatchSet walked;
  applied({ruleOp("1", "gen.vergeWalk", 1.2)}, &walked);
  CHECK(walked.netBase.count(0) && walked.netBase.count(3) && !walked.netBase.count(2), "behind a pavement: the roads with one");
  const WorldRules& r = set.rules();
  CHECK(r.value("gen.verge", PRIMARY, false, 0, 0) == 3 && r.value("gen.vergeWalk", PRIMARY, false, 0, 0) == 0.5, "the mesher's numbers");
}

/** a town of lit streets with pavements; the world as the game has it */
struct LitTown {
  Town town = makeTown([] {
    TownOptions o;
    o.cols = 3;
    o.rows = 2;
    o.pavement = 1.8;
    return o;
  }());
  std::unique_ptr<World> world;
  LitTown() {
    WorldJson j = town.json;
    for (EdgeJson& e : j.edges) e.f |= EF_LIT;
    world = std::make_unique<World>(j);
  }
};

void lamps() {
  LitTown t;
  const World& w = *t.world;
  const Edge& e = *w.edges[0];
  CHECK(lampsAlong(e), "a lit street in town has lamps");
  const std::vector<std::array<double, 4>> was = lampPlaces(w, e, 40, e.cutA, e.cutB);
  const std::vector<std::array<double, 4>> now = lampPlaces(w, e, 20, e.cutA, e.cutB);
  CHECK(!was.empty() && now.size() > was.size(), "closer together, more of them: %zu → %zu", was.size(), now.size());
  // the tile as the map has it: the street's lamps, a bench
  const double cx = 50, cz = 0, size = 400;
  std::vector<TileObject> objects;
  for (const Edge* road : w.allEdges)
    for (const auto& at : lampPlaces(w, *road, 40, road->cutA, road->cutB)) {
      TileObject o;
      o.k = "lamp";
      o.x = at[0];
      o.y = at[1];
      o.z = at[2];
      o.yaw = at[3];
      objects.push_back(o);
    }
  const size_t mapLamps = objects.size();
  TileObject bench;
  bench.k = "bench";
  bench.x = 50;
  bench.z = 5;
  objects.push_back(bench);
  for (size_t i = 0; i < objects.size(); i++) objects[i].ed = static_cast<int32_t>(i);
  PatchSet none;
  std::vector<TileObject> same = objects;
  CHECK(relayLamps(none.rules(), w, {}, cx, cz, size, same) == 0 && same.size() == objects.size(), "no rule: the lamps stay");
  PatchSet set;
  set.add(docOf("p-rules000000000010", {ruleOp("1", "gen.lamps", 20, "{\"cls\":[11]}")}));
  std::vector<TileObject> relaid = objects;
  const int came = relayLamps(set.rules(), w, {}, cx, cz, size, relaid);
  int lampsNow = 0, own = 0, benches = 0;
  for (const TileObject& o : relaid) {
    if (o.k == "lamp") lampsNow++;
    if (o.k == "lamp" && o.ed >= 0) own++;
    if (o.k == "bench") benches++;
  }
  size_t expect = 0;
  for (const Edge* road : w.allEdges)
    for (const auto& at : lampPlaces(w, *road, 20, road->cutA, road->cutB))
      if (at[0] >= cx - size / 2 && at[0] < cx + size / 2 && at[2] >= cz - size / 2 && at[2] < cz + size / 2) expect++;
  CHECK(own == 0 && benches == 1 && came == lampsNow && static_cast<size_t>(came) == expect && expect > mapLamps, "the map's %zu lamps went, %d came (%zu expected), the bench stays", mapLamps, came, expect);
  // the editor lays them again on the lists it keeps: the same
  std::vector<TileObject> again = objects;
  CHECK(relayLamps(set.rules(), w, {}, cx, cz, size, again) == came && again.size() == relaid.size(), "the same again");
  // the applier does it when a tile's lists are read, with the world it is given
  PatchSet applying;
  applying.add(docOf("p-rules000000000011", {ruleOp("1", "gen.lamps", 20)}));
  applying.rulesWorld = [&w]() -> const World* { return &w; };
  std::vector<SignPost> signs;
  std::vector<TileObject> listed = objects;
  std::vector<float> trees;
  std::vector<int32_t> treeIds;
  applying.applyLists(tileKey(gridIndex(cx, TILE), gridIndex(cz, TILE)), cx, cz, size, signs, listed, trees, treeIds, [](double, double) { return 100.0; });
  int listedLamps = 0;
  for (const TileObject& o : listed) listedLamps += o.k == "lamp" && o.ed < 0;
  CHECK(listedLamps == came, "applyLists lays them: %d", listedLamps);
}

void preview() {
  LitTown t;
  const World& w = *t.world;
  PatchSet set;
  WorldRule r;
  r.key = "limit";
  r.v = 30;
  r.in.cls = {RESIDENTIAL};
  const std::vector<RulePlace> places = ruleEffect(w, set.rules(), r);
  CHECK(places.size() == t.town.json.edges.size() && places[0].was == 50 && places[0].now == 30, "every street of the town: %zu", places.size());
  r.v = 50;
  CHECK(ruleEffect(w, set.rules(), r).empty() && ruleEffect(w, set.rules(), r, true).size() == places.size(), "the usual value changes nothing – but may reach them all");
  r.in.urban = 0;
  r.v = 30;
  CHECK(ruleEffect(w, set.rules(), r).empty(), "none out of town");
  // with a rule in force, the preview starts from it
  set.add(docOf("p-rules000000000012", {ruleOp("1", "gen.walk", 2.5)}));
  WorldRule walk;
  walk.key = "gen.walk";
  walk.v = 2.5;
  CHECK(ruleEffect(w, set.rules(), walk).empty(), "the same as the rule in force: nothing (the world has 1.8 – it was not read with the rule)");
  walk.v = 3;
  CHECK(ruleEffect(w, PatchSet().rules(), walk).size() == places.size(), "every pavement of the usual width");
  WorldRule lamp;
  lamp.key = "gen.lamps";
  lamp.v = 25;
  CHECK(ruleEffect(w, PatchSet().rules(), lamp).size() == places.size(), "every lit street");
  WorldRule verge;
  verge.key = "gen.verge";
  verge.v = 2;
  CHECK(ruleEffect(w, PatchSet().rules(), verge).empty(), "every street has its pavements: no bare side");
}

}  // namespace

int main() {
  registry();
  nothingWithoutRules();
  limits();
  kerbs();
  pavements();
  tapers();
  tapersAcross();
  verges();
  lamps();
  preview();
  if (failures) {
    std::printf("%d failures\n", failures);
    return 1;
  }
  std::printf("patch_rules_test: all passed\n");
  return 0;
}
