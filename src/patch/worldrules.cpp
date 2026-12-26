// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/worldrules.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>

#include "core/geom.h"
#include "core/js.h"
#include "world/cover.h"
#include "world/cutsanew.h"
#include "spatial/grid.h"
#include "world/world.h"

namespace fs::patch {

namespace {

constexpr double USUAL_VERGE = 1.7;
constexpr double USUAL_VERGE_WALK = 0.5;
/** the length of the change where a road meets one of another width (ts:src/world/world.ts computeJunctionCuts: 2 m on each side) */
constexpr double USUAL_TAPER = 4;

double cm(double v) { return std::round(v * 100) / 100; }

double tierOf(int cls) { return cls >= 0 && cls < 15 ? CLASS_TIER[cls] : 0; }

/** the centre line of a record: x, y, z, … */
std::vector<double> pointsOf(const EdgeJson& e) { return e.q ? edgePoints(*e.q) : e.p; }

double lengthOf(const std::vector<double>& p) {
  double len = 0;
  for (size_t i = 3; i + 2 < p.size(); i += 3) len += std::hypot(p[i] - p[i - 3], p[i + 1] - p[i - 2], p[i + 2] - p[i - 1]);
  return len;
}

/** the place `s` metres along a line from its start (`fromEnd`: from its end), on the ground */
void along(const std::vector<double>& p, double s, bool fromEnd, double& x, double& z) {
  const size_t n = p.size() / 3;
  x = n ? p[fromEnd ? (n - 1) * 3 : 0] : 0;
  z = n ? p[fromEnd ? (n - 1) * 3 + 2 : 2] : 0;
  double run = 0;
  for (size_t k = 1; k < n; k++) {
    const size_t i = fromEnd ? n - 1 - k : k, j = fromEnd ? n - k : k - 1;
    const double seg = std::hypot(p[i * 3] - p[j * 3], p[i * 3 + 1] - p[j * 3 + 1], p[i * 3 + 2] - p[j * 3 + 2]);
    if (run + seg >= s && seg > 0) {
      const double t = (s - run) / seg;
      x = p[j * 3] + (p[i * 3] - p[j * 3]) * t;
      z = p[j * 3 + 2] + (p[i * 3 + 2] - p[j * 3 + 2]) * t;
      return;
    }
    run += seg;
    x = p[i * 3];
    z = p[i * 3 + 2];
  }
}

void middleOf(const std::vector<double>& p, double& x, double& z) { along(p, lengthOf(p) / 2, false, x, z); }

void middleOf(const Edge& e, double& x, double& z) {
  PolySample at;
  samplePolyline(e.pl, e.len / 2, at);
  x = at.x;
  z = at.z;
}

bool raised(const RoadSideJson* s) { return !s || !s->k || *s->k == KERB_RAISED; }

/** what holds for a road now: the rules in force, or the usual value */
double expected(const WorldRules& rules, std::string_view key, int cls, bool urban, double x, double z) { return rules.value(key, cls, urban, x, z); }

/** a joint of two roads of different width that meet nearly straight (ts:src/world/world.ts computeJunctionCuts, n == 2) */
struct Joint {
  double halfP, halfQ, swLP, swRP, swLQ, swRQ, angP, angQ;
  bool taper() const {
    const bool same = std::fabs(halfP - halfQ) < 0.05 && std::fabs(swLP - swRQ) < 0.05 && std::fabs(swRP - swLQ) < 0.05;
    const double bend = std::fabs(PI - wrap2Pi(angQ - angP));
    return !same && bend < 0.6;
  }
};

// --- 2.6.x roads: the kerb radius at junctions (gen.kerbR) ---
/** the corner's radius the map's build wants by the roads' classes (ts:src/world/world.ts desiredFilletRadius, before the pavements) */
double usualKerbR(double tier) { return tier >= 3 ? 8 : tier >= 2 ? 5.5 : tier >= 1 ? 3.5 : 3; }
/** which of a corner's two roads the rule's class is asked of: the lesser one (the build's radius goes by it) */
const EdgeJson& lesser(const EdgeJson& p, const EdgeJson& q) { return tierOf(p.c) <= tierOf(q.c) ? p : q; }

/**
 * A junction of a chunk with its corners as round as `want` (per corner; NaN: as the record has it) – worked out as
 * NetEdit::cutsOf does (a small world of the junction and its roads) with `cutsWithRadii`: its radii and its roads' cuts
 * (per arm, in the record's order).  False: it cannot be worked out here.
 */
bool radiiAnew(const NodeJson& nd, int n, const std::vector<const EdgeJson*>& roads, const std::vector<double>& want, CutsAnew& out) {
  WorldJson w;
  NodeJson centre = nd;
  centre.arms.clear();
  w.nodes.push_back(centre);
  for (size_t i = 0; i < nd.arms.size(); i++) {
    const EdgeJson* e = roads[i];
    if (!e || e->a == e->b) return false;
    EdgeJson c = *e;
    c.q.reset();
    c.p = pointsOf(*e);
    if (c.p.size() < 6) return false;
    const bool out = e->a == n;
    const int far = static_cast<int>(w.nodes.size());
    NodeJson fn;
    const size_t at = out ? c.p.size() - 3 : 0;
    fn.x = c.p[at];
    fn.y = c.p[at + 1];
    fn.z = c.p[at + 2];
    fn.arms = {ArmJson{static_cast<int>(i), ROLE_NONE, -1, 0}};
    w.nodes.push_back(fn);
    c.a = out ? 0 : far;
    c.b = out ? far : 0;
    c.ca = 0;
    c.cb = 0;
    c.x.clear();
    c.bn.clear();
    w.edges.push_back(std::move(c));
    w.nodes[0].arms.push_back(ArmJson{static_cast<int>(i), nd.arms[i].r, -1, nd.arms[i].sl});
  }
  try {
    World world(w);
    Node* node = world.nodes[0];
    if (!node || node->arms.size() != nd.arms.size()) return false;
    std::vector<double> wants(want.size());
    // (a corner no rule holds for: as round as the map has it – the build's radius, as far as there was room)
    for (size_t i = 0; i < want.size(); i++) wants[i] = want[i] == want[i] ? want[i] : i < nd.fr.size() ? nd.fr[i] : 0;
    out = cutsWithRadii(*node, wants);
    // (the cuts per arm: World keeps the record's order – each arm's road is the mini world's road of that place)
    for (size_t i = 0; i < node->arms.size(); i++)
      if (node->arms[i]->edge->id != static_cast<int>(i)) return false;
  } catch (...) {
    return false;
  }
  return out.cut.size() == nd.arms.size() && out.fr.size() == nd.arms.size();
}
// --- roads: end ---

}  // namespace

const std::vector<RuleDef>& ruleDefs() {
  static auto* defs = new std::vector<RuleDef>{
      {"gen.verge", 0, 6, 0.1, "m", true, false},     {"gen.vergeWalk", 0, 4, 0.1, "m", true, false}, {"gen.taper", 1, 80, 1, "m", true, false},
      {"gen.kerb", 0, 0.3, 0.01, "m", true, false},   {"gen.walk", 0.5, 8, 0.1, "m", true, false},    {"gen.lamps", 10, 150, 1, "m", false, true},
      {"limit", 0, 130, 10, "kmh", false, false},
      // (2.6 lane x: the height of the map's sign posts along the roads – the tiles' lists, as the lamps)
      {"gen.signH", 1.2, 4.5, 0.1, "m", false, true},
      // (2.6 lane x, second pass: the lanes' width – the carriageway as much wider or narrower; the traffic on roads of a
      //  class, as a share of the setting – the game's, read where a car comes into being)
      {"gen.laneW", 2, 5, 0.05, "m", true, false},
      {"traffic", 0, 3, 0.1, "share", false, false},
      // (2.6.x roads: the kerbs' radius at the corners of junctions – the corners and the roads' cuts worked out anew;
      //  the trees at wood edges as a share of the map's – the tiles' lists)
      {"gen.kerbR", 1, 25, 0.5, "m", true, false},
      {"gen.woodEdge", 0, 2, 0.1, "share", false, true},
  };
  return *defs;
}

const RuleDef* ruleDef(std::string_view key) {
  for (const RuleDef& d : ruleDefs())
    if (key == d.key) return &d;
  return nullptr;
}

double ruleUsual(std::string_view key, int cls, bool urban) {
  const double tier = tierOf(cls);
  if (key == "limit") {
    // (ts:tools/mapgen/roads.ts: the limit when none is signed)
    if (cls == MOTORWAY) return 0;
    if (cls == MOTORWAY_LINK) return 80;
    if (cls == TRACK || cls == SERVICE) return 30;
    if (cls == LIVING_STREET) return 7;
    return urban ? 50 : 100;
  }
  if (key == "gen.kerb") return KERB_HEIGHTS[KERB_RAISED];
  if (key == "gen.walk") return tier >= 3 ? 2.2 : 1.8;
  if (key == "gen.verge") return USUAL_VERGE;
  if (key == "gen.vergeWalk") return USUAL_VERGE_WALK;
  if (key == "gen.taper") return USUAL_TAPER;
  if (key == "gen.lamps") return tier >= 3 ? 34 : 40;
  if (key == "gen.signH") return USUAL_SIGN_HEIGHT;  // (2.6 lane x)
  if (key == "gen.laneW") return cls >= 0 && cls < 15 ? CLASS_LANE_WIDTH[cls] : JS_NAN;  // (2.6 lane x, second pass)
  if (key == "traffic") return 1;
  if (key == "gen.kerbR") return usualKerbR(tier);  // (2.6.x roads)
  if (key == "gen.woodEdge") return 1;
  return JS_NAN;
}

bool RuleScope::holds(int c, bool town, double x, double z) const {
  if (!cls.empty() && std::find(cls.begin(), cls.end(), c) == cls.end()) return false;
  if (urban >= 0 && (urban == 1) != town) return false;
  if (!area.empty()) return ring.size() >= 6 && pointInRing(x, z, ring);
  return true;
}

Json scopeJson(const RuleScope& s) {
  if (s.everywhere()) return Json();
  Json j = Json::makeObject();
  if (!s.cls.empty()) {
    Json list = Json::makeArray();
    for (int c : s.cls) list.push(Json(c));
    j.set("cls", std::move(list));
  }
  if (s.urban >= 0) j.set("urban", Json(s.urban));
  if (!s.area.empty()) j.set("area", Json(s.area));
  return j;
}

RuleScope scopeFrom(const Json& in) {
  RuleScope s;
  if (!in.isObject()) return s;
  if (in.at("cls").isArray())
    for (const Json& c : in.at("cls").array)
      if (c.isNumber()) s.cls.push_back(static_cast<int>(c.number));
  if (in.at("urban").isNumber()) s.urban = in.at("urban").number != 0 ? 1 : 0;
  if (in.at("urban").isBool()) s.urban = in.at("urban").boolean ? 1 : 0;
  if (in.at("area").isString()) s.area = in.at("area").str;
  return s;
}

bool WorldRules::has(std::string_view key) const {
  for (const WorldRule& r : list)
    if (r.key == key) return true;
  return false;
}

std::optional<double> WorldRules::at(std::string_view key, int cls, bool urban, double x, double z) const {
  for (size_t i = list.size(); i-- > 0;)
    if (list[i].key == key && list[i].in.holds(cls, urban, x, z)) return list[i].v;
  return std::nullopt;
}

double WorldRules::value(std::string_view key, int cls, bool urban, double x, double z) const {
  const std::optional<double> v = at(key, cls, urban, x, z);
  return v ? *v : ruleUsual(key, cls, urban);
}

// --- the records of a chunk ------------------------------------------------------------------------------------

int applyRulesNet(const WorldRules& rules, WorldChunkJson& chunk, std::unordered_map<int, EdgeJson>& netBase, std::unordered_set<int>& touched, TaperSeen* seen,
                  std::vector<int>* late) {
  if (rules.empty()) return 0;
  const bool limit = rules.has("limit"), kerb = rules.has("gen.kerb"), walk = rules.has("gen.walk"), verge = rules.has("gen.verge"),
             vergeWalk = rules.has("gen.vergeWalk"), taper = rules.has("gen.taper"), laneW = rules.has("gen.laneW") /* 2.6 lane x */,
             kerbR = rules.has("gen.kerbR") /* 2.6.x roads */;
  if (!(limit || kerb || walk || verge || vergeWalk || taper || laneW || kerbR)) return 0;
  // (the records as read: what the tiles' pictures show of a road whose picture a rule changes)
  std::unordered_map<int, EdgeJson> before;
  std::unordered_set<int> changed;
  const auto keep = [&](int id, const EdgeJson& e) {
    if (!before.count(id)) before.emplace(id, e);
  };
  std::unordered_map<int, size_t> edgeAt;
  for (size_t i = 0; i < chunk.edges.size(); i++) edgeAt[chunk.edges[i].first] = i;
  std::unordered_map<int, size_t> nodeAt;
  for (size_t i = 0; i < chunk.nodes.size(); i++) nodeAt[chunk.nodes[i].first] = i;
  std::unordered_map<size_t, std::vector<double>> lines;
  const auto line = [&](size_t i) -> const std::vector<double>& {
    auto it = lines.find(i);
    if (it == lines.end()) it = lines.emplace(i, pointsOf(chunk.edges[i].second)).first;
    return it->second;
  };
  std::unordered_set<int> shows;

  // the tapers first, on the joints as the map has them (a pavement made wider by a rule makes no joint)
  if (taper) {
    for (const auto& [nodeId, node] : chunk.nodes) {
      if (node.arms.size() != 2) continue;
      const auto pi = edgeAt.find(node.arms[0].e), qi = edgeAt.find(node.arms[1].e);
      if (pi == edgeAt.end() || qi == edgeAt.end() || pi->second == qi->second) continue;
      EdgeJson& P = chunk.edges[pi->second].second;
      EdgeJson& Q = chunk.edges[qi->second].second;
      if (P.a == P.b || Q.a == Q.b) continue;
      const bool pOut = P.a == nodeId, qOut = Q.a == nodeId;
      // (the arms' directions 8 m out, as computeArmDirection takes them)
      const std::vector<double>& lp = line(pi->second);
      const std::vector<double>& lq = line(qi->second);
      const double lenP = lengthOf(lp), lenQ = lengthOf(lq);
      double px = 0, pz = 0, qx = 0, qz = 0;
      along(lp, std::clamp(8.0, 0.5, std::max(0.5, lenP)), !pOut, px, pz);
      along(lq, std::clamp(8.0, 0.5, std::max(0.5, lenQ)), !qOut, qx, qz);
      Joint j{P.w / 2, Q.w / 2, pOut ? P.sl : P.sr, pOut ? P.sr : P.sl, qOut ? Q.sl : Q.sr, qOut ? Q.sr : Q.sl, angleOf(px - node.x, pz - node.z), angleOf(qx - node.x, qz - node.z)};
      if (!j.taper()) continue;
      // (where the other end is a dead end the road may be taken up to 80 %)
      const auto share = [&](const EdgeJson& e, bool out) {
        const auto other = nodeAt.find(out ? e.b : e.a);
        return other != nodeAt.end() && chunk.nodes[other->second].second.arms.size() <= 1 ? 0.8 : 0.45;
      };
      const double maxP = std::max(0.0, lenP * share(P, pOut)), maxQ = std::max(0.0, lenQ * share(Q, qOut));
      double& cutP = pOut ? P.ca : P.cb;
      double& cutQ = qOut ? Q.ca : Q.cb;
      // (only where the map has the usual taper)
      if (std::fabs(cutP - std::min(maxP, USUAL_TAPER / 2)) > 0.02 || std::fabs(cutQ - std::min(maxQ, USUAL_TAPER / 2)) > 0.02) continue;
      const EdgeJson& wider = P.w >= Q.w ? P : Q;
      const std::optional<double> v = rules.at("gen.taper", wider.c, (wider.f & EF_URBAN) != 0, node.x, node.z);
      if (!v || std::fabs(*v - USUAL_TAPER) < 0.01) continue;
      keep(node.arms[0].e, P);
      keep(node.arms[1].e, Q);
      cutP = cm(std::min(maxP, *v / 2));
      cutQ = cm(std::min(maxQ, *v / 2));
      for (int id : {node.arms[0].e, node.arms[1].e}) {
        changed.insert(id);
        shows.insert(id);
      }
      // (what the copies of these roads in the chunks of their other ends are to take: TaperSeen)
      const auto note = [&](int id, const EdgeJson& e, bool out, double cut) {
        if (seen) seen->cut[static_cast<long long>(id) * 2 + (out ? 0 : 1)] = cut;
        if (late && !nodeAt.count(out ? e.b : e.a)) late->push_back(id);
      };
      note(node.arms[0].e, P, pOut, cutP);
      note(node.arms[1].e, Q, qOut, cutQ);
    }
  }
  // --- 2.6.x roads --- (the corners of junctions of three roads and more as round as the rule says – each corner by
  // the lesser of its two roads; the build's radius where no rule holds; a mouth over a continuous pavement keeps its
  // flush corner – and the roads' cuts follow, as the build works them out)
  if (kerbR) {
    for (auto& [nodeId, node] : chunk.nodes) {
      const size_t n = node.arms.size();
      if (n < 3 || node.t == CTRL_ROUNDABOUT) continue;
      std::vector<EdgeJson*> roads;
      for (const ArmJson& a : node.arms) {
        const auto it = edgeAt.find(a.e);
        roads.push_back(it == edgeAt.end() ? nullptr : &chunk.edges[it->second].second);
      }
      if (std::find(roads.begin(), roads.end(), nullptr) != roads.end()) continue;
      std::vector<double> want(n, JS_NAN);
      bool any = false;
      for (size_t i = 0; i < n; i++) {
        const EdgeJson& p = *roads[i];
        const EdgeJson& q = *roads[(i + 1) % n];
        if (p.mk || q.mk) continue;
        const EdgeJson& by = lesser(p, q);
        const std::optional<double> v = rules.at("gen.kerbR", by.c, ((p.f | q.f) & EF_URBAN) != 0, node.x, node.z);
        if (!v) continue;
        want[i] = *v;
        any = true;
      }
      if (!any) continue;
      CutsAnew made;
      if (!radiiAnew(node, nodeId, std::vector<const EdgeJson*>(roads.begin(), roads.end()), want, made)) continue;
      bool differs = node.fr.size() != n;
      for (size_t i = 0; i < n && !differs; i++) {
        const EdgeJson& e = *roads[i];
        differs = std::fabs(node.fr[i] - made.fr[i]) >= 0.01 || std::fabs((e.a == nodeId ? e.ca : e.cb) - made.cut[i]) >= 0.01;
      }
      if (!differs) continue;
      node.fr = made.fr;
      for (size_t i = 0; i < n; i++) {
        EdgeJson& e = *roads[i];
        const int id = node.arms[i].e;
        keep(id, e);
        const bool atA = e.a == nodeId;
        (atA ? e.ca : e.cb) = made.cut[i];
        changed.insert(id);
        shows.insert(id);
        if (seen) seen->cut[static_cast<long long>(id) * 2 + (atA ? 0 : 1)] = made.cut[i];
        if (late && !nodeAt.count(atA ? e.b : e.a)) late->push_back(id);
      }
    }
  }
  // --- roads: end ---
  // the ends of roads whose joint lies in another chunk: as decided there (if that chunk was read before)
  if ((taper || kerbR) && seen && !seen->cut.empty())
    for (auto& [id, e] : chunk.edges)
      for (const bool atA : {true, false}) {
        if (nodeAt.count(atA ? e.a : e.b)) continue;
        const auto it = seen->cut.find(static_cast<long long>(id) * 2 + (atA ? 0 : 1));
        double& cut = atA ? e.ca : e.cb;
        if (it == seen->cut.end() || std::fabs(it->second - cut) < 0.005) continue;
        keep(id, e);
        cut = it->second;
        changed.insert(id);
        shows.insert(id);
      }

  for (size_t i = 0; i < chunk.edges.size(); i++) {
    const int id = chunk.edges[i].first;
    EdgeJson& e = chunk.edges[i].second;
    const std::vector<double>& p = line(i);
    if (p.size() < 6) continue;
    double mx = 0, mz = 0;
    middleOf(p, mx, mz);
    const bool urban = (e.f & EF_URBAN) != 0;
    const auto rule = [&](const char* key) { return rules.at(key, e.c, urban, mx, mz); };
    if (limit && e.z == 0 && e.mf == e.mb && std::fabs(e.mf - ruleUsual("limit", e.c, urban)) < 0.5) {
      const std::optional<double> v = rule("limit");
      if (v && std::fabs(*v - e.mf) >= 0.5) {
        keep(id, e);
        e.mf = e.mb = *v;
        changed.insert(id);
      }
    }
    // --- 2.6 lane x: the lanes as wide as the rule says, the carriageway as much wider (only where the lanes have the
    //     usual width of the road's class) ---
    if (laneW && e.lf + e.lb > 0 && e.c >= 0 && e.c < 15 && std::fabs(e.lw - CLASS_LANE_WIDTH[e.c]) < 0.01) {
      const std::optional<double> v = rule("gen.laneW");
      if (v && std::fabs(*v - e.lw) >= 0.01) {
        keep(id, e);
        e.w = cm(e.w + (e.lf + e.lb) * (*v - e.lw));
        e.lw = cm(*v);
        changed.insert(id);
        shows.insert(id);
      }
    }
    // --- 2.6 lane x: end ---
    for (int side : {1, -1}) {
      double& sw = side > 0 ? e.sl : e.sr;
      std::shared_ptr<const RoadSideJson>& xs = side > 0 ? e.xl : e.xr;
      if (sw > 0 && kerb && raised(xs.get()) && !(xs && xs->kh)) {
        const std::optional<double> v = rule("gen.kerb");
        if (v && std::fabs(*v - KERB_HEIGHTS[KERB_RAISED]) >= 0.0005) {
          keep(id, e);
          auto s = std::make_shared<RoadSideJson>(xs ? *xs : RoadSideJson());
          s->kh = cm(*v);
          xs = std::move(s);
          changed.insert(id);
          shows.insert(id);
        }
      }
      if (sw > 0 && walk) {
        const double outer = sideOuter(xs.get());
        const double now = sw - outer;
        if (std::fabs(now - ruleUsual("gen.walk", e.c, urban)) < 0.01) {
          const std::optional<double> v = rule("gen.walk");
          if (v && std::fabs(*v - now) >= 0.01) {
            keep(id, e);
            sw = cm(outer + *v);
            changed.insert(id);
            shows.insert(id);
          }
        }
      }
    }
    // (the verges: the picture only – the record stays)
    if ((verge || vergeWalk) && !(e.f & EF_BRIDGE)) {
      const bool bare = e.sl <= 0 || e.sr <= 0, walked = e.sl > 0 || e.sr > 0;
      std::optional<double> v;
      if (verge && bare && (v = rule("gen.verge")) && std::fabs(*v - USUAL_VERGE) >= 0.01) shows.insert(id);
      if (vergeWalk && walked && (v = rule("gen.vergeWalk")) && std::fabs(*v - USUAL_VERGE_WALK) >= 0.01) shows.insert(id);
      if (shows.count(id)) keep(id, e);
    }
  }
  for (int id : shows) {
    const auto it = before.find(id);
    if (it != before.end()) netBase.emplace(id, it->second);
  }
  for (int id : changed) touched.insert(id);
  std::unordered_set<int> all = changed;
  all.insert(shows.begin(), shows.end());
  return static_cast<int>(all.size());
}

// --- the lamps -----------------------------------------------------------------------------------------------------

bool lampsAlong(const Edge& e) { return (e.flags & EF_LIT) && (e.flags & EF_URBAN) && e.tier >= 2 && !(e.flags & (EF_BRIDGE | EF_TUNNEL)); }

namespace {

std::vector<std::array<double, 4>> lampsOf(const World& w, const Edge& e, double spacing, double cutA, double cutB, double half, double swL, double swR) {
  // (ts:tools/mapgen/objects.ts addLamps)
  std::vector<std::array<double, 4>> out;
  const double s0 = cutA + 6;
  const double s1 = e.len - cutB - 6;
  if (s1 - s0 < 10 || !(spacing > 1)) return out;
  const int id = e.id;
  const double first = s0 + hash01(id * 17 + 3) * jsMin(spacing, s1 - s0);
  const int side = hash01(id * 5 + 1) < 0.5 ? 1 : -1;
  PolySample tmp;
  for (double s = first; s < s1; s += spacing) {
    samplePolyline(e.pl, s, tmp);
    const double sw = side > 0 ? swL : swR;
    const double outDist = half + (sw > 0 ? jsMax(0.35, sw - 0.3) : 1.3);
    const double x = tmp.x + tmp.tz * outDist * side;
    const double z = tmp.z - tmp.tx * outDist * side;
    const double y = w.edgeY(e, s, x, z) + (sw > 0 ? KERB_H : -0.15);
    const double yaw = std::atan2(tmp.tz * side, -tmp.tx * side);
    out.push_back({cm(x), cm(y), cm(z), cm(yaw)});
  }
  return out;
}

}  // namespace

std::vector<std::array<double, 4>> lampPlaces(const World& w, const Edge& e, double spacing, double cutA, double cutB) {
  return lampsOf(w, e, spacing, cutA, cutB, e.width / 2, e.swL, e.swR);
}

int relayLamps(const WorldRules& rules, const World& w, const std::unordered_map<int, EdgeJson>& base, double cx, double cz, double size, std::vector<TileObject>& objects) {
  if (!rules.has("gen.lamps")) return 0;
  const double x0 = cx - size / 2, z0 = cz - size / 2, x1 = cx + size / 2, z1 = cz + size / 2;
  int came = 0;
  std::vector<const Edge*> roads;
  w.edgesInBox(x0 - 60, z0 - 60, x1 + 60, z1 + 60, [&](const Edge& e) { roads.push_back(&e); });
  std::sort(roads.begin(), roads.end(), [](const Edge* a, const Edge* b) { return a->id < b->id; });
  for (const Edge* road : roads) {
    const Edge& e = *road;
    if (!lampsAlong(e)) continue;
    double mx = 0, mz = 0;
    middleOf(e, mx, mz);
    const bool urban = (e.flags & EF_URBAN) != 0;
    const std::optional<double> v = rules.at("gen.lamps", e.cls, urban, mx, mz);
    const double usual = ruleUsual("gen.lamps", e.cls, urban);
    if (!v || std::fabs(*v - usual) < 0.01) continue;
    // where the map's build put them: by the road as the map's files have it
    const auto it = base.find(e.id);
    const std::vector<std::array<double, 4>> was =
        it != base.end() ? lampsOf(w, e, usual, it->second.ca, it->second.cb, it->second.w / 2, it->second.sl, it->second.sr) : lampsOf(w, e, usual, e.cutA, e.cutB, e.width / 2, e.swL, e.swR);
    for (const auto& at : was) {
      if (at[0] < x0 - 1 || at[0] > x1 + 1 || at[2] < z0 - 1 || at[2] > z1 + 1) continue;
      for (size_t i = 0; i < objects.size(); i++) {
        const TileObject& o = objects[i];
        if (o.k == "lamp" && o.ed >= 0 && std::hypot(o.x - at[0], o.z - at[2]) < 0.3) {
          objects.erase(objects.begin() + static_cast<long>(i));
          break;
        }
      }
    }
    for (const auto& at : lampPlaces(w, e, *v, e.cutA, e.cutB)) {
      if (at[0] < x0 || at[0] >= x1 || at[2] < z0 || at[2] >= z1) continue;
      TileObject o;
      o.k = "lamp";
      o.x = at[0];
      o.y = at[1];
      o.z = at[2];
      o.yaw = at[3];
      o.ed = -1;
      objects.push_back(std::move(o));
      came++;
    }
  }
  return came;
}

// --- 2.6 lane x: the height of the sign posts ---------------------------------------------------------------------

int relaySigns(const WorldRules& rules, const World& w, std::vector<SignPost>& signs) {
  if (!rules.has("gen.signH")) return 0;
  int changed = 0;
  for (SignPost& s : signs) {
    // (the map's own posts: one a patch put up, or the game itself, has the height it was given)
    if (s.ed < 0) continue;
    const Edge* road = nullptr;
    double best = SIGN_ROAD_REACH * SIGN_ROAD_REACH;
    w.edgesInBox(s.x - SIGN_ROAD_REACH, s.z - SIGN_ROAD_REACH, s.x + SIGN_ROAD_REACH, s.z + SIGN_ROAD_REACH, [&](const Edge& e) {
      if (e.lanesF + e.lanesB <= 0) return;
      PolyProjection pr;
      projectOnPolyline(e.pl, s.x, s.z, pr);
      if (pr.d2 < best - 1e-9 || (road && std::fabs(pr.d2 - best) <= 1e-9 && e.id < road->id)) {
        best = pr.d2;
        road = &e;
      }
    });
    if (!road) continue;
    double mx = 0, mz = 0;
    middleOf(*road, mx, mz);
    const std::optional<double> v = rules.at("gen.signH", road->cls, (road->flags & EF_URBAN) != 0, mx, mz);
    if (!v) continue;
    const double h = std::round(std::clamp(*v, 1.2, 4.5) * 100) / 100;
    if (std::fabs(s.h - h) < 0.005) continue;
    s.h = h;
    changed++;
  }
  return changed;
}

// --- 2.6.x roads: trees at wood edges ------------------------------------------------------------------------------

namespace {

/** a fixed draw in [0, 1) of a place (to the centimetre) and a salt: the same tree is always drawn the same */
double drawAt(double x, double z, uint64_t salt) {
  uint64_t h = static_cast<uint64_t>(static_cast<int64_t>(std::llround(x * 100))) * 0x9E3779B97F4A7C15ull ^
               static_cast<uint64_t>(static_cast<int64_t>(std::llround(z * 100))) * 0xC2B2AE3D27D4EB4Full ^ salt * 0x165667B19E3779F9ull;
  h ^= h >> 31;
  h *= 0xBF58476D1CE4E5B9ull;
  h ^= h >> 29;
  return static_cast<double>(h >> 11) / 9007199254740992.0;
}

}  // namespace

bool atWoodEdge(const std::function<int(double x, double z)>& cover, double x, double z) {
  if (cover(x, z) != COVER_FOREST) return false;
  for (const double r : {WOOD_EDGE_DEPTH / 3, WOOD_EDGE_DEPTH * 2 / 3, WOOD_EDGE_DEPTH})
    for (int k = 0; k < 8; k++) {
      const int c = cover(x + r * std::cos(k * PI / 4), z + r * std::sin(k * PI / 4));
      if (c >= 0 && c != COVER_FOREST) return true;
    }
  return false;
}

int relayWoodEdges(const WorldRules& rules, const std::function<int(double x, double z)>& cover, double cx, double cz, double size, std::vector<float>& trees,
                   std::vector<int32_t>& treeIds, const std::function<double(double x, double z)>& ground) {
  if (!rules.has("gen.woodEdge") || !cover) return 0;
  const size_t n = std::min(trees.size() / 5, treeIds.size());
  std::vector<float> out;
  std::vector<int32_t> ids;
  out.reserve(trees.size());
  ids.reserve(n);
  int changed = 0;
  const double half = size / 2;
  for (size_t i = 0; i < n; i++) {
    const double x = trees[i * 5], z = trees[i * 5 + 2];
    const std::optional<double> v = atWoodEdge(cover, x, z) ? rules.at("gen.woodEdge", -1, false, x, z) : std::nullopt;
    if (v && *v < 1 && drawAt(x, z, 1) >= *v) {
      changed++;
      continue;
    }
    out.insert(out.end(), trees.begin() + static_cast<long>(i * 5), trees.begin() + static_cast<long>(i * 5 + 5));
    ids.push_back(treeIds[i]);
    if (!v || *v <= 1 || drawAt(x, z, 2) >= *v - 1) continue;
    // (a younger neighbour, on the wood's ground or on open ground beside it – not on a road, a yard or water)
    const double a = drawAt(x, z, 3) * 2 * PI, d = 3 + 2 * drawAt(x, z, 4);
    const double nx = x + d * std::cos(a), nz = z + d * std::sin(a);
    if (std::fabs(nx - cx) > half || std::fabs(nz - cz) > half) continue;
    const int c = cover(nx, nz);
    if (c != COVER_FOREST && c != COVER_MEADOW && c != COVER_GRASS && c != COVER_SCRUB) continue;
    const double y = ground ? ground(nx, nz) : JS_NAN;
    out.push_back(static_cast<float>(nx));
    out.push_back(static_cast<float>(y == y ? y : trees[i * 5 + 1]));
    out.push_back(static_cast<float>(nz));
    out.push_back(static_cast<float>(trees[i * 5 + 3] * (0.7 + 0.2 * drawAt(x, z, 5))));
    out.push_back(trees[i * 5 + 4]);
    ids.push_back(-1);
    changed++;
  }
  if (changed == 0) return 0;
  trees = std::move(out);
  treeIds = std::move(ids);
  return changed;
}

// --- what a rule changes in the loaded world --------------------------------------------------------------------

std::vector<RulePlace> ruleEffect(const World& w, const WorldRules& rules, const WorldRule& r, bool reach) {
  std::vector<RulePlace> out;
  const RuleDef* def = ruleDef(r.key);
  if (!def) return out;
  const std::string& key = r.key;
  const auto put = [&](int edge, double x, double z, double was, double now, double tol) {
    if (reach || std::fabs(now - was) >= tol) out.push_back(RulePlace{edge, x, z, was, now});
  };
  if (key == "gen.taper") {
    for (const Node* n : w.allNodes) {
      if (!n || n->stub || n->arms.size() != 2) continue;
      const Arm& p = *n->arms[0];
      const Arm& q = *n->arms[1];
      if (p.edge == q.edge) continue;
      const auto dir = [&](const Arm& a) {
        PolySample at;
        samplePolyline(a.edge->pl, a.out ? std::clamp(8.0, 0.5, a.edge->len) : a.edge->len - std::clamp(8.0, 0.5, a.edge->len), at);
        return angleOf(at.x - n->x, at.z - n->z);
      };
      const Joint j{p.half, q.half, p.swL, p.swR, q.swL, q.swR, dir(p), dir(q)};
      if (!j.taper()) continue;
      const Edge& wider = p.edge->width >= q.edge->width ? *p.edge : *q.edge;
      const bool urban = (wider.flags & EF_URBAN) != 0;
      if (!r.in.holds(wider.cls, urban, n->x, n->z)) continue;
      const double now = expected(rules, key, wider.cls, urban, n->x, n->z);
      // (as the applier sees it in the chunk of the joint: the other end a dead end there – up to 80 % of the road)
      const auto chunkOf = [](const Node& m) { return std::pair<int, int>{gridIndex(m.x, CHUNK), gridIndex(m.z, CHUNK)}; };
      const auto maxCut = [&](const Arm& a) {
        const Node* other = a.out ? a.edge->b : a.edge->a;
        const bool dead = other && !other->stub && other->arms.size() <= 1 && chunkOf(*other) == chunkOf(*n);
        // (its length as the applier takes it: along the record's points, up and down too)
        return std::max(0.0, lengthOf(a.edge->pl.pts) * (dead ? 0.8 : 0.45));
      };
      // (only where the joint has the taper the rules give it – one shaped otherwise stays)
      if (!reach && (std::fabs(p.cut - std::min(maxCut(p), now / 2)) > 0.02 || std::fabs(q.cut - std::min(maxCut(q), now / 2)) > 0.02)) continue;
      if (reach) {
        put(p.edge->id, n->x, n->z, p.cut, p.cut, 0);
        put(q.edge->id, n->x, n->z, q.cut, q.cut, 0);
        continue;
      }
      // each arm whose cut changes: from its cut now to the one the rule gives it (a short road is cut no further than
      // its share)
      for (const Arm* a : {&p, &q}) put(a->edge->id, n->x, n->z, a->cut, cm(std::min(maxCut(*a), r.v / 2)), 0.01);
    }
    return out;
  }
  // --- 2.6.x roads --- (the kerb radius: each road at a corner whose radius the rule changes – at the junction)
  if (key == "gen.kerbR") {
    for (const Node* n : w.allNodes) {
      if (!n || n->stub || n->arms.size() < 3 || n->ctrl == CTRL_ROUNDABOUT) continue;
      const size_t k = n->arms.size();
      for (size_t i = 0; i < k; i++) {
        const Arm& a = *n->arms[i];
        const Arm& b = *n->arms[(i + 1) % k];
        if (a.edge->mouth || b.edge->mouth) continue;
        const Edge& by = a.edge->tier <= b.edge->tier ? *a.edge : *b.edge;
        const bool urban = ((a.edge->flags | b.edge->flags) & EF_URBAN) != 0;
        if (!r.in.holds(by.cls, urban, n->x, n->z)) continue;
        const double was = i < n->fr.size() ? n->fr[i] : 0;
        // (a corner without room for a round kerb stays as it is)
        if (!reach && (was <= 0 || std::fabs(was - r.v) < 0.01)) continue;
        put(a.edge->id, n->x, n->z, was, r.v, 0.01);
        put(b.edge->id, n->x, n->z, was, r.v, 0.01);
      }
    }
    return out;
  }
  // --- roads: end ---
  for (const Edge* e : w.allEdges) {
    if (!e || !e->a || !e->b) continue;
    const bool urban = (e->flags & EF_URBAN) != 0;
    double mx = 0, mz = 0;
    middleOf(*e, mx, mz);
    if (!r.in.holds(e->cls, urban, mx, mz)) continue;
    const double rule = expected(rules, key, e->cls, urban, mx, mz);
    if (key == "limit") {
      if (e->zone != 0 || e->maxF != e->maxB) continue;
      if (!reach && std::fabs(e->maxF - rule) >= 0.5) continue;
      put(e->id, mx, mz, e->maxF, r.v, 0.5);
    } else if (key == "gen.laneW") {  // (2.6 lane x)
      if (e->lanesF + e->lanesB <= 0) continue;
      if (!reach && std::fabs(e->laneW - rule) >= 0.01) continue;
      put(e->id, mx, mz, e->laneW, r.v, 0.01);
    } else if (key == "traffic") {  // (2.6 lane x: no road changes – the roads it holds for)
      if (e->lanesF + e->lanesB <= 0) continue;
      put(e->id, mx, mz, rule, r.v, 0.01);
    } else if (key == "gen.kerb" || key == "gen.walk") {
      bool any = false;
      double was = 0;
      for (int side : {1, -1}) {
        const double sw = side > 0 ? e->swL : e->swR;
        const RoadSideJson* xs = side > 0 ? e->xl.get() : e->xr.get();
        if (sw <= 0) continue;
        if (key == "gen.kerb") {
          if (!raised(xs)) continue;
          const double now = side > 0 ? e->kerbL : e->kerbR;
          if (!reach && std::fabs(now - rule) >= 0.005) continue;
          any = true;
          was = now;
        } else {
          const double now = sw - sideOuter(xs);
          if (!reach && std::fabs(now - rule) >= 0.01) continue;
          any = true;
          was = now;
        }
      }
      if (any) put(e->id, mx, mz, was, r.v, 0.005);
    } else if (key == "gen.verge" || key == "gen.vergeWalk") {
      if (e->flags & EF_BRIDGE) continue;
      const bool bare = e->swL <= 0 || e->swR <= 0, walked = e->swL > 0 || e->swR > 0;
      if (key == "gen.verge" ? !bare : !walked) continue;
      put(e->id, mx, mz, rule, r.v, 0.01);
    } else if (key == "gen.lamps") {
      if (!lampsAlong(*e) || e->len - e->cutA - e->cutB - 12 < 10) continue;
      put(e->id, mx, mz, rule, r.v, 0.01);
    } else if (key == "gen.signH") {
      // (2.6 lane x: every driven road may have posts beside it – its tiles are looked at)
      if (e->lanesF + e->lanesB <= 0) continue;
      put(e->id, mx, mz, rule, r.v, 0.005);
    }
  }
  return out;
}

}  // namespace fs::patch
