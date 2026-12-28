// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/tour.ts @ v1.7.7 (upgraded in 3.0.1 with cluster-aware frontier bridges,
// street-group novelty, smart fresh-return leg, local side-loop splicing & parallel multi-start search)
#include "game/tour.h"

#include <algorithm>
#include <cmath>
#include <coroutine>
#include <cstdint>
#include <exception>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "core/geom.h"
#include "core/js.h"
#include "core/threadpool.h"
#include "platform/plat.h"
#include "world/lanes.h"
#include "world/types.h"

namespace fs {

namespace {

/**
 * `function*` of the original: something that runs to its next `yield` each time it is asked to go on
 * (`next()`), hands out what it yielded (`value()`), and in the end what it returned (`result()`).
 */
template <class Y, class R>
class Generator {
 public:
  struct promise_type {
    Y current{};
    std::optional<R> result;
    std::exception_ptr error;
    Generator get_return_object() { return Generator(std::coroutine_handle<promise_type>::from_promise(*this)); }
    std::suspend_always initial_suspend() noexcept { return {}; }
    std::suspend_always final_suspend() noexcept { return {}; }
    std::suspend_always yield_value(Y v) {
      current = std::move(v);
      return {};
    }
    void return_value(R v) { result = std::move(v); }
    void unhandled_exception() { error = std::current_exception(); }
  };

  explicit Generator(std::coroutine_handle<promise_type> h) : h_(h) {}
  Generator(Generator&& o) noexcept : h_(std::exchange(o.h_, {})) {}
  Generator(const Generator&) = delete;
  Generator& operator=(const Generator&) = delete;
  ~Generator() {
    if (h_) h_.destroy();
  }

  /** `!it.next().done`: on to the next yield – false: it has returned */
  bool next() {
    h_.resume();
    if (h_.promise().error) std::rethrow_exception(h_.promise().error);
    return !h_.done();
  }
  const Y& value() const { return h_.promise().current; }
  R& result() { return *h_.promise().result; }

 private:
  std::coroutine_handle<promise_type> h_;
};

/** small deterministic generator of numbers in 0 … 1 */
struct Rng32 {
  uint32_t a = 1;
  explicit Rng32(double seed) {
    a = jsUint32(seed);
    if (a == 0) a = 1;
  }
  double operator()() {
    a = a + 0x6d2b79f5u;
    uint32_t t = a;
    t = (t ^ (t >> 15)) * (t | 1u);
    t ^= t + (t ^ (t >> 7)) * (t | 61u);
    return static_cast<double>(t ^ (t >> 14)) / 4294967296.0;
  }
};

/** May a tour lead along this way? */
bool tourable(const RouteGraph& g, size_t w) {
  // 2.2 (editor): not along a road a patch shut to this kind of vehicle
  if (!g.no.empty() && (g.no[w] & routeFor.noUse) != 0) return false;
  return g.len[w] > 0 && (g.kind[w] & (RG_NO_ENTRY | RG_ACCESS_ONLY | RG_MINOR)) == 0;
}

enum class TourStrategy : uint8_t { Balanced = 0, Strict, Explore, Scenic };

TourStrategy parseStrategy(const std::string& mode) {
  if (mode == "strict") return TourStrategy::Strict;
  if (mode == "explore") return TourStrategy::Explore;
  if (mode == "scenic") return TourStrategy::Scenic;
  return TourStrategy::Balanced;
}

/** how much a walk is drawn to streets with few ways on, to staying near/far from start, turning bias, street variety, and lookahead depth */
struct Lean {
  double few = 0.5;
  double near = 0.35;
  double right = 0.05;
  double noise = 0.02;
  int depth = 6;
  double streetNovelty = 0.20;
  double turnVariety = 0.0;
};

/** Precomputed immutable graph context shared safely across parallel worker walks. */
struct TourContext {
  const RouteGraph* g = nullptr;
  size_t n = 0;
  size_t edges = 0;
  size_t start = 0;
  size_t goal = 0;
  double metres = 0;
  double sx = 0;
  double sz = 0;
  TourStrategy strat = TourStrategy::Balanced;
  std::vector<uint8_t> ok;
  std::vector<double> home;
  std::vector<uint8_t> fresh0;
  std::vector<float> worthOf;
  /** street group id per edge (0..groupCount-1, or -1 if unnamed/ungrouped) */
  std::vector<int32_t> groupOf;
  int32_t groupCount = 0;
  /** 3.0.3: optional per-way risk penalty (equivalent metres), safe-repeat edge mask, and turn-risk callback */
  std::vector<float> wayRiskOf;
  std::vector<uint8_t> freeRepeatOf;
  std::function<double(int, int, int)> turnRisk;
  double speedOverrideMs = 0;
  bool hasRisk = false;
  /** 3.1.8 / 3.2.0: dead-end / cul-de-sac routing support (U-turns strictly permitted at cul-de-sac tips only) */
  bool allowDeadEnds = false;
  /** 3.3.3: multi-day / zone coverage mode — prioritize fresh street coverage over repeat penalties. */
  bool maximizeCoverage = false;
  /** 3.3.4: repeat-penalty scale and penalty-free repeat share of the objective (configurable repeat policy). */
  double repeatWeight = 1.0;
  double repeatFreeShare = 0.0;
  /** 3.3.6: wanted road-type mix and the type of every edge (empty = no mix) */
  TourMix mix;
  std::vector<uint8_t> catOf;
  /** Per-way mask: 1 if `w` is a cul-de-sac tip with no allowed non-U-turn exit and a valid reversal (`w^1` allowed). */
  std::vector<uint8_t> isCulDeSacTip;
  /** Per-way mask: 1 if `g` already stores an explicit TURN_UTURN transition out of `w` to `w^1`. */
  std::vector<uint8_t> hasStoredUturn;
  /** Per-way mask: 1 if way `w` leads strictly into a dead-end tree branch (peeled inward direction). */
  std::vector<uint8_t> peeledWay;
  /** Per-edge mask: 1 if edge `e` lies on a dead-end tree spur (must be exited back along its opposite way). */
  std::vector<uint8_t> deadEndEdge;
  /** Per-way mask: 1 if inward dead-end way leads to `ctx.goal` (so `home[]` and return leg may enter it). */
  std::vector<uint8_t> goalInDeadEnd;
  /** True only when start->goal has no non-dead-end return path and must use a dead-end U-turn pocket to escape. */
  bool allowTransitDeadEndHome = false;

  double len(size_t w) const { return static_cast<double>(g->len[w]); }
  double across(size_t k) const { return static_cast<double>(g->across[k]); }
  double worth(size_t e) const { return static_cast<double>(worthOf[e]); }
  bool canTurn(size_t u, size_t k) const {
    if (g->turn[k] != TURN_UTURN) return true;
    return allowDeadEnds && u < isCulDeSacTip.size() && isCulDeSacTip[u] != 0;
  }
  /** True when `u` is a cul-de-sac tip whose `u -> u^1` turnaround is not stored in `g` (e.g. ends at a private/filtered road). */
  bool hasSyntheticUturn(size_t u) const {
    return allowDeadEnds && u < isCulDeSacTip.size() && isCulDeSacTip[u] != 0 &&
           u < hasStoredUturn.size() && hasStoredUturn[u] == 0 &&
           (u ^ 1) < n && ok[u ^ 1] != 0;
  }
  /** Across-junction distance from `u` to `v` (-1.0 if not a valid transition); supports synthetic cul-de-sac tip U-turns. */
  double turnAcross(size_t u, size_t v, bool allowUturn, bool* isUturnOut = nullptr, size_t* kOut = nullptr) const {
    size_t uturnK = std::numeric_limits<size_t>::max();
    for (size_t k = g->first[u]; k < g->first[u + 1]; ++k) {
      if (g->to[k] != v) continue;
      if (g->turn[k] != TURN_UTURN) {
        if (isUturnOut) *isUturnOut = false;
        if (kOut) *kOut = k;
        return across(k);
      }
      if (allowUturn && uturnK == std::numeric_limits<size_t>::max()) uturnK = k;
    }
    if (uturnK != std::numeric_limits<size_t>::max() && canTurn(u, uturnK)) {
      if (isUturnOut) *isUturnOut = true;
      if (kOut) *kOut = uturnK;
      return across(uturnK);
    }
    if (allowUturn && v == (u ^ 1) && hasSyntheticUturn(u)) {
      if (isUturnOut) *isUturnOut = true;
      if (kOut) *kOut = std::numeric_limits<size_t>::max();
      return 1.5;
    }
    if (isUturnOut) *isUturnOut = false;
    if (kOut) *kOut = std::numeric_limits<size_t>::max();
    return -1.0;
  }
  double risk(size_t fromW, size_t toW, size_t k) const {
    if (!hasRisk) return 0.0;
    double r = toW < wayRiskOf.size() ? static_cast<double>(wayRiskOf[toW]) : 0.0;
    if (turnRisk && k != std::numeric_limits<size_t>::max()) {
      r += std::max(0.0, turnRisk(static_cast<int>(fromW), static_cast<int>(toW), static_cast<int>(g->turn[k])));
    }
    return r;
  }
};

/** Scratch buffers kept per worker / single-threaded walk to avoid heap churn. */
struct WalkScratch {
  std::vector<double> dist;
  /** Physical metres accumulated during frontier bridge search (kept separate from risk-weighted `dist`). */
  std::vector<double> geomDist;
  std::vector<uint32_t> stamp;
  std::vector<int32_t> prev;
  std::vector<uint8_t> fresh;
  std::vector<uint8_t> visited;
  std::vector<uint32_t> groupSeen;
  std::vector<size_t> touched;
  MinHeap heap;
  uint32_t round = 0;
  uint32_t groupStamp = 0;

  explicit WalkScratch(size_t n, size_t edges, size_t groups)
      : dist(n), geomDist(n), stamp(n, 0), prev(n, -1), fresh(edges), visited(edges), groupSeen(groups, 0), heap(4096) {}
};

/** Find connector index from way `u` to way `v`; prefers non-U-turn, falls back to U-turn when `allowUturn` is true. */
size_t findTurn(const RouteGraph& g, size_t u, size_t v, bool allowUturn = false) {
  size_t uturnK = std::numeric_limits<size_t>::max();
  for (size_t k = g.first[u]; k < g.first[u + 1]; k++) {
    if (g.to[k] != v) continue;
    if (g.turn[k] != TURN_UTURN) return k;
    if (allowUturn && uturnK == std::numeric_limits<size_t>::max()) uturnK = k;
  }
  return uturnK;
}

/** Recompute exact TourPlan metrics (length, fresh, again, valued, uniqueEdges, uniqueStreets, uniqueShare, estSeconds, turnarounds) from `ways`. */
TourPlan evaluatePlan(const TourContext& ctx, std::vector<int> ways) {
  TourPlan out;
  const RouteGraph& g = *ctx.g;
  std::vector<uint8_t> fresh = ctx.fresh0;
  std::vector<uint8_t> deadEndFirstSeen(ctx.edges, 0);
  std::vector<uint8_t> deadEndExitCredited(ctx.edges, 0);
  std::unordered_set<int32_t> seenGroups;
  size_t cur = ctx.start;
  double used = 0;
  double gain = 0;
  double valued = 0;
  double estSec = 0;
  double riskTotal = 0;
  double safeRep = 0;
  int majorCross = 0;
  int uniqueEdges = 0;
  int unnamedFresh = 0;
  int turnarounds = 0;
  const bool mixOn = ctx.mix.on && !ctx.catOf.empty();
  double mixM[3] = {0, 0, 0};
  double mixPosSum[3] = {0, 0, 0};
  for (int wi : ways) {
    const size_t v = static_cast<size_t>(wi);
    bool isUturn = false;
    size_t k = std::numeric_limits<size_t>::max();
    const double tac = ctx.turnAcross(cur, v, ctx.allowDeadEnds, &isUturn, &k);
    if (!isUturn && (cur >> 1) == (v >> 1) && cur != v) isUturn = true;
    const double ac = tac >= 0.0 ? tac : 0.0;
    const double lv = ctx.len(v);
    used += ac + lv;
    if (mixOn && (v >> 1) < ctx.catOf.size()) {
      const size_t cat = ctx.catOf[v >> 1];
      mixM[cat] += lv;
      mixPosSum[cat] += lv * (used - 0.5 * lv);
    }
    double segSec = 0.0;
    if (ctx.speedOverrideMs > 0.2) {
      segSec = (lv + ac) / ctx.speedOverrideMs;
    } else {
      segSec = (v < g.secs.size() && g.secs[v] > 0.0f) ? static_cast<double>(g.secs[v]) * 1.15 : lv / 11.0;
      segSec += ac / 8.0;
    }
    estSec += segSec;
    if (isUturn) {
      estSec += 8.0;
      turnarounds++;
      if (cur < g.x1.size() && cur < g.z1.size()) {
        const double dx = static_cast<double>(g.x1[cur]) - static_cast<double>(g.x0[cur]);
        const double dz = static_cast<double>(g.z1[cur]) - static_cast<double>(g.z0[cur]);
        const double dl = std::hypot(dx, dz);
        TurnaroundPoint tp;
        tp.x = static_cast<double>(g.x1[cur]);
        tp.z = static_cast<double>(g.z1[cur]);
        if (dl > 1e-4) {
          tp.dirX = dx / dl;
          tp.dirZ = dz / dl;
        }
        out.turnarounds.push_back(tp);
      }
    } else if (k != std::numeric_limits<size_t>::max() && g.turn[k] != TURN_STRAIGHT) {
      estSec += 2.5;
    }
    if (ctx.hasRisk) {
      const double tr = (ctx.turnRisk && k != std::numeric_limits<size_t>::max())
                            ? std::max(0.0, ctx.turnRisk(static_cast<int>(cur), static_cast<int>(v), static_cast<int>(g.turn[k])))
                            : 0.0;
      const double wr = v < ctx.wayRiskOf.size() ? static_cast<double>(ctx.wayRiskOf[v]) : 0.0;
      riskTotal += tr + wr;
      if (tr >= 80.0) majorCross++;
    }
    const size_t e = v >> 1;
    if (fresh[e]) {
      gain += lv;
      valued += lv * ctx.worth(e);
      fresh[e] = 0;
      uniqueEdges++;
      if (ctx.allowDeadEnds && e < ctx.deadEndEdge.size() && ctx.deadEndEdge[e]) {
        deadEndFirstSeen[e] = 1;
      }
      const int32_t grp = ctx.groupCount > 0 ? ctx.groupOf[e] : -1;
      if (grp >= 0) seenGroups.insert(grp);
      else unnamedFresh++;
    } else if (e < ctx.freeRepeatOf.size() && ctx.freeRepeatOf[e]) {
      safeRep += lv;
    } else if (ctx.allowDeadEnds && e < deadEndFirstSeen.size() && deadEndFirstSeen[e] && !deadEndExitCredited[e]) {
      // One-time unavoidable return leg out of a newly covered dead-end spur counts 100% as excused repeat so
      // Strict uniqueness mode always rewards covering every cul-de-sac without penalty.
      deadEndExitCredited[e] = 1;
      safeRep += lv;
    }
    cur = v;
  }
  out.ways = std::move(ways);
  out.metres = used;
  out.fresh = gain;
  out.again = std::max(0.0, used - gain);
  out.valued = valued;
  out.uniqueEdges = uniqueEdges;
  out.uniqueStreets = static_cast<int>(seenGroups.size()) + unnamedFresh;
  out.uniqueShare = used > 0 ? std::clamp(gain / used, 0.0, 1.0) : 0.0;
  out.estSeconds = estSec;
  out.riskScore = riskTotal;
  out.majorCrossings = majorCross;
  out.safeRepeatMetres = safeRep;
  out.turnaroundCount = turnarounds;
  if (mixOn) {
    for (int c = 0; c < 3; ++c) {
      out.mixM[c] = mixM[c];
      out.mixPos[c] = (mixM[c] > 0.0 && used > 1.0) ? std::clamp(mixPosSum[c] / (mixM[c] * used), 0.0, 1.0) : -1.0;
    }
  }
  return out;
}

/** Objective score used to compare candidate tours under the selected strategy. */
double tourObjectiveCore(const TourPlan& p, TourStrategy strat, bool maximizeCoverage = false, double repeatWeight = 1.0,
                         double repeatFreeShare = 0.0) {
  // Repeat policy: only the repeats beyond the penalty-free share of the tour count, scaled by the weight.
  const double freeM = std::clamp(repeatFreeShare, 0.0, 0.6) * std::max(0.0, p.metres);
  const double penAgain = std::max(0.0, p.again - p.safeRepeatMetres - freeM) * std::clamp(repeatWeight, 0.0, 6.0);
  const double riskPen = p.riskScore * 0.45;
  if (maximizeCoverage) {
    // In multi-day / City 50 km zone coverage, gathering scattered remaining streets must always beat
    // returning early on a short zero-fresh loop, while still preferring lower repeat & risk among comparable plans.
    const double cappedRisk = std::min(p.valued * 0.35 + 220.0, riskPen);
    const double repWeight = (strat == TourStrategy::Strict) ? 0.22 : 0.12;
    return p.valued * 1.45 - repWeight * penAgain + p.uniqueShare * 280.0 - cappedRisk;
  }
  switch (strat) {
    case TourStrategy::Strict:
      return p.valued - 1.35 * penAgain + p.uniqueShare * 140.0 - riskPen;
    case TourStrategy::Explore:
      return p.valued + static_cast<double>(p.uniqueStreets) * 18.0 - 0.25 * penAgain - riskPen;
    case TourStrategy::Scenic:
      return p.valued + static_cast<double>(p.uniqueStreets) * 10.0 - 0.30 * penAgain - riskPen;
    case TourStrategy::Balanced:
    default:
      return p.valued - 0.12 * penAgain - riskPen;
  }
}

/** 3.3.6: How far a tour is from the wanted road-type mix, in objective units (0 = exactly as wanted). */
double mixPenalty(const TourPlan& p, const TourMix& m) {
  if (!m.on || p.metres < 50.0) return 0.0;
  double dev = 0.0;
  for (int c = 0; c < 3; ++c) dev += std::fabs(p.mixM[c] / p.metres - m.target[c]);
  dev *= 0.5;
  double pen = m.weight * 2.4 * dev * p.metres;
  for (int c = 0; c < 3; ++c) {
    if (m.place[c] < 0.0 || p.mixPos[c] < 0.0) continue;
    pen += m.weight * 0.9 * std::fabs(p.mixPos[c] - m.place[c]) * std::min(p.mixM[c], m.target[c] * p.metres);
  }
  return pen;
}

double tourObjective(const TourPlan& p, TourStrategy strat, bool maximizeCoverage = false, double repeatWeight = 1.0,
                     double repeatFreeShare = 0.0, const TourMix* mix = nullptr) {
  double s = tourObjectiveCore(p, strat, maximizeCoverage, repeatWeight, repeatFreeShare);
  if (mix && mix->on) s -= mixPenalty(p, *mix);
  return s;
}

bool betterPlan(const TourPlan& a, const TourPlan& b, TourStrategy strat, bool maximizeCoverage = false, double repeatWeight = 1.0,
                double repeatFreeShare = 0.0, const TourMix* mix = nullptr) {
  if (maximizeCoverage) {
    if (a.fresh >= 10.0 && b.fresh < 5.0) return true;
    if (b.fresh >= 10.0 && a.fresh < 5.0) return false;
  }
  const double sa = tourObjective(a, strat, maximizeCoverage, repeatWeight, repeatFreeShare, mix);
  const double sb = tourObjective(b, strat, maximizeCoverage, repeatWeight, repeatFreeShare, mix);
  if (sa > sb + 1.0) return true;
  if (sb > sa + 1.0) return false;
  return a.metres < b.metres;
}

/** Quick 2-hop estimate of fresh street value accessible starting from `entry` (used by cluster-aware bridge search). */
double quickClusterValue(const TourContext& ctx, const std::vector<uint8_t>& fresh, size_t entry, double remainAfter) {
  const RouteGraph& g = *ctx.g;
  double best1 = 0;
  int deg1 = 0;
  const size_t entryEdge = entry >> 1;
  for (size_t k = g.first[entry]; k < g.first[entry + 1]; k++) {
    const size_t u = g.to[k];
    if (!ctx.ok[u] || !ctx.canTurn(entry, k)) continue;
    const size_t ue = u >> 1;
    if (ue == entryEdge || !fresh[ue]) continue;
    const double c1 = ctx.across(k) + ctx.len(u);
    if (c1 + ctx.home[u] > remainAfter) continue;
    deg1++;
    double val = ctx.len(u) * ctx.worth(ue);
    double best2 = 0;
    for (size_t k2 = g.first[u]; k2 < g.first[u + 1]; k2++) {
      const size_t u2 = g.to[k2];
      if (!ctx.ok[u2] || !ctx.canTurn(u, k2)) continue;
      const size_t u2e = u2 >> 1;
      if (u2e == entryEdge || u2e == ue || !fresh[u2e]) continue;
      const double c2 = c1 + ctx.across(k2) + ctx.len(u2);
      if (c2 + ctx.home[u2] > remainAfter) continue;
      best2 = std::max(best2, ctx.len(u2) * ctx.worth(u2e));
    }
    best1 = std::max(best1, val + best2);
  }
  return best1 + static_cast<double>(deg1) * 35.0;
}

/**
 * 3.2.0: Strictly turn-valid Eulerian DFS sweeper over an entire attached branching dead-end subtree.
 * Enters `entryW` from `curW` (non-U-turn), recursively sweeps all uncovered child dead-end branches
 * (with rollback if any asymmetric junction cannot legally rejoin the parent's return leg), U-turns
 * cleanly at cul-de-sac tips (stored or synthetic), and exits via `entryW ^ 1`.
 */
bool sweepDeadEndTree(
    const TourContext& ctx,
    size_t curW,
    size_t entryW,
    std::vector<uint8_t>& fresh,
    double availM,
    double minWorth,
    std::vector<int>& outSeq,
    double& outLen) {
  outSeq.clear();
  outLen = 0.0;
  if (!ctx.allowDeadEnds || availM < 8.0) return false;
  if (entryW >= ctx.n || !ctx.ok[entryW] || !ctx.ok[entryW ^ 1]) return false;
  if (entryW >= ctx.peeledWay.size() || !ctx.peeledWay[entryW]) return false;
  if (ctx.turnAcross(curW, entryW, false) < 0.0) return false;

  const RouteGraph& g = *ctx.g;
  std::vector<size_t> visitedEdges;
  visitedEdges.reserve(16);
  constexpr size_t MAX_TREE_EDGES = 128;

  auto dfs = [&](auto&& self, size_t fromW, size_t w) -> bool {
    const size_t e = w >> 1;
    const size_t opp = w ^ 1;
    if (e >= ctx.edges || !ctx.ok[w] || !ctx.ok[opp]) return false;
    if (visitedEdges.size() >= MAX_TREE_EDGES) return false;
    const double enterAc = ctx.turnAcross(fromW, w, false);
    if (enterAc < 0.0) return false;
    const double needMin = enterAc + ctx.len(w) + ctx.len(opp) + 3.0;
    if (outLen + needMin > availM) return false;

    const bool wasFresh = fresh[e] != 0;
    if (wasFresh) {
      fresh[e] = 0;
      visitedEdges.push_back(e);
    }
    outSeq.push_back(static_cast<int>(w));
    outLen += enterAc + ctx.len(w);

    // Gather child dead-end branches attached at the far end of `w`.
    std::vector<size_t> children;
    for (size_t k = g.first[w]; k < g.first[w + 1]; ++k) {
      if (g.turn[k] == TURN_UTURN) continue;
      const size_t cv = g.to[k];
      if (!ctx.ok[cv] || !ctx.ok[cv ^ 1]) continue;
      const size_t ce = cv >> 1;
      if (ce == e || !fresh[ce]) continue;
      if (cv >= ctx.peeledWay.size() || !ctx.peeledWay[cv]) continue;
      if (ctx.worth(ce) < minWorth) continue;
      children.push_back(cv);
    }

    size_t prevW = w;
    for (size_t cv : children) {
      if (!fresh[cv >> 1]) continue;
      if (ctx.turnAcross(prevW, cv, false) < 0.0) continue;
      const size_t snapSeq = outSeq.size();
      const double snapLen = outLen;
      const size_t snapVis = visitedEdges.size();
      if (self(self, prevW, cv) && ctx.turnAcross(cv ^ 1, opp, true) >= 0.0) {
        prevW = cv ^ 1;
      } else {
        for (size_t vi = snapVis; vi < visitedEdges.size(); ++vi) fresh[visitedEdges[vi]] = 1;
        visitedEdges.resize(snapVis);
        outSeq.resize(snapSeq);
        outLen = snapLen;
      }
    }

    const double exitAc = ctx.turnAcross(prevW, opp, true);
    if (exitAc < 0.0 || outLen + exitAc + ctx.len(opp) > availM) return false;
    outSeq.push_back(static_cast<int>(opp));
    outLen += exitAc + ctx.len(opp);
    return true;
  };

  if (!dfs(dfs, curW, entryW) || visitedEdges.empty()) {
    for (size_t e : visitedEdges) fresh[e] = 1;
    outSeq.clear();
    outLen = 0.0;
    return false;
  }
  return true;
}

/** Cluster-aware frontier bridge: evaluates up to K reachable fresh entries and picks the best value/bridge-cost trade-off. */
std::optional<std::vector<size_t>> toBestFreshCluster(const TourContext& ctx, WalkScratch& sc, size_t from, double left) {
  const RouteGraph& g = *ctx.g;
  sc.round++;
  sc.heap.clear();
  sc.dist[from] = 0;
  sc.geomDist[from] = 0;
  sc.stamp[from] = sc.round;
  sc.prev[from] = -1;
  sc.heap.push(static_cast<uint32_t>(from), 0);

  constexpr int MAX_CANDS = 24;
  size_t bestWay = std::numeric_limits<size_t>::max();
  double bestScore = -JS_INF;
  size_t bestPrimaryWay = std::numeric_limits<size_t>::max();
  double bestPrimaryScore = -JS_INF;
  double firstGeom = JS_INF;
  int found = 0;
  const double bridgeWeight = ctx.strat == TourStrategy::Strict ? 2.2 : ctx.strat == TourStrategy::Explore ? 0.9 : 1.2;

  auto relax = [&](size_t w, size_t v, double geom, double extraPen) {
    const double ng = sc.geomDist[w] + geom;
    // Compare strictly against physical metres (`ng + home[v] <= left`) so cyclist-safety risk never falsely prunes reachable streets!
    if (ng + ctx.home[v] > left) return;
    const double nd = sc.dist[w] + geom + extraPen;
    if (sc.stamp[v] != sc.round || nd < sc.dist[v]) {
      sc.stamp[v] = sc.round;
      sc.dist[v] = nd;
      sc.geomDist[v] = ng;
      sc.prev[v] = static_cast<int32_t>(w);
      sc.heap.push(static_cast<uint32_t>(v), nd);
    }
  };

  while (sc.heap.size > 0) {
    const double key = sc.heap.topKey();
    const size_t w = sc.heap.pop();
    if (key > sc.dist[w]) continue;
    const double gDist = sc.geomDist[w];
    if (found > 0 && gDist > firstGeom * 2.2 + 300.0) break;
    if (w != from && sc.fresh[w >> 1]) {
      if (found == 0) firstGeom = gDist;
      const double bridgeCost = std::max(0.0, gDist - ctx.len(w));
      const double ew = ctx.worth(w >> 1);
      const double ownVal = ctx.len(w) * ew;
      const double clVal = quickClusterValue(ctx, sc.fresh, w, left - gDist);
      const double groupBonus = (ctx.groupCount > 0 && ctx.groupOf[w >> 1] >= 0 && sc.groupSeen[static_cast<size_t>(ctx.groupOf[w >> 1])] != sc.groupStamp) ? 55.0 : 0.0;
      const double score = (ownVal + clVal + groupBonus) / (bridgeCost * bridgeWeight + 65.0);
      if (score > bestScore) {
        bestScore = score;
        bestWay = w;
      }
      if (ew >= 1.5 && score > bestPrimaryScore) {
        bestPrimaryScore = score;
        bestPrimaryWay = w;
      }
      if (++found >= MAX_CANDS) break;
      continue;
    }
    const bool blockDeadEndUturn =
        ctx.allowDeadEnds && !ctx.allowTransitDeadEndHome &&
        w < ctx.peeledWay.size() && ctx.peeledWay[w] != 0 &&
        (from >= ctx.peeledWay.size() || ctx.peeledWay[from] == 0);
    for (size_t k = g.first[w]; k < g.first[w + 1]; k++) {
      const size_t v = g.to[k];
      if (!ctx.ok[v] || !ctx.canTurn(w, k)) continue;
      if (blockDeadEndUturn && g.turn[k] == TURN_UTURN) continue;
      const double geom = ctx.across(k) + ctx.len(v);
      const double uturnPen = (g.turn[k] == TURN_UTURN) ? 18.0 : 0.0;
      relax(w, v, geom, uturnPen + ctx.risk(w, v, k));
    }
    if (!blockDeadEndUturn && ctx.hasSyntheticUturn(w)) {
      const size_t v = w ^ 1;
      const double geom = 1.5 + ctx.len(v);
      relax(w, v, geom, 18.0 + ctx.risk(w, v, std::numeric_limits<size_t>::max()));
    }
  }
  const size_t pickWay = bestPrimaryWay != std::numeric_limits<size_t>::max() ? bestPrimaryWay : bestWay;
  if (pickWay == std::numeric_limits<size_t>::max()) return std::nullopt;
  std::vector<size_t> path;
  for (size_t v = pickWay; v != from; v = static_cast<size_t>(sc.prev[v])) path.push_back(v);
  std::reverse(path.begin(), path.end());
  return path;
}

/**
 * Post-construction local improvement on a valid chained tour:
 *  1. Prune zero-fresh repeated sub-loops (i -> ... -> j where ways[i] == ways[j] and no fresh edges inside).
 *  2. Splice short unvisited side-street loops (depth 2..6) at consecutive junctions while total length <= target metres.
 */
TourPlan optimizeTour(const TourContext& ctx, TourPlan plan) {
  if (plan.ways.size() < 2) return plan;
  const RouteGraph& g = *ctx.g;

  // --- Pass 1: prune redundant zero-fresh sub-loops ---
  {
    std::vector<uint8_t> isFreshStep(plan.ways.size(), 0);
    std::vector<uint8_t> seen = ctx.fresh0;
    for (size_t i = 0; i < plan.ways.size(); i++) {
      const size_t e = static_cast<size_t>(plan.ways[i]) >> 1;
      if (seen[e]) {
        isFreshStep[i] = 1;
        seen[e] = 0;
      }
    }
    bool changed = true;
    while (changed && plan.ways.size() >= 3) {
      changed = false;
      std::unordered_map<int, size_t> lastAt;
      for (size_t i = 0; i < plan.ways.size(); i++) {
        const int w = plan.ways[i];
        auto it = lastAt.find(w);
        if (it != lastAt.end()) {
          const size_t a = it->second;
          // Check if sub-loop (a+1 .. i) contains zero fresh edges and does not remove the goal end.
          bool anyFresh = false;
          for (size_t k = a + 1; k <= i; k++)
            if (isFreshStep[k]) {
              anyFresh = true;
              break;
            }
          if (!anyFresh && i < plan.ways.size() - 1) {
            plan.ways.erase(plan.ways.begin() + static_cast<long>(a + 1), plan.ways.begin() + static_cast<long>(i + 1));
            isFreshStep.erase(isFreshStep.begin() + static_cast<long>(a + 1), isFreshStep.begin() + static_cast<long>(i + 1));
            changed = true;
            break;
          }
        }
        lastAt[w] = i;
      }
    }
    plan = evaluatePlan(ctx, std::move(plan.ways));
  }

  // --- Pass 2: splice short unvisited side-street detours when budget remains ---
  double slack = ctx.metres - plan.metres;
  if (slack < 12.0 || plan.ways.size() < 2) return plan;

  std::vector<uint8_t> fresh = ctx.fresh0;
  for (int wi : plan.ways) fresh[static_cast<size_t>(wi) >> 1] = 0;

  const int maxSplices = ctx.maximizeCoverage ? 128 : 48;
  constexpr int MAX_DEPTH = 6;
  struct Node {
    size_t w;
    int parent;
    double addedLen;
    double freshVal;
    int depth;
  };
  std::vector<Node> q;
  q.reserve(96);

  int splices = 0;
  for (size_t idx = 0; idx < plan.ways.size() && splices < maxSplices && slack >= 25.0; idx++) {
    const size_t u = idx == 0 ? ctx.start : static_cast<size_t>(plan.ways[idx - 1]);
    const size_t target = static_cast<size_t>(plan.ways[idx]);
    const double directAcross = ctx.turnAcross(u, target, ctx.allowDeadEnds);
    if (directAcross < 0.0) continue;

    // Bounded BFS from u to target through unused fresh ways (no U-turns, added distance <= slack).
    q.clear();
    std::unordered_set<size_t> visitedWay;
    for (size_t k = g.first[u]; k < g.first[u + 1]; k++) {
      const size_t v = g.to[k];
      if (v == target || !ctx.ok[v] || g.turn[k] == TURN_UTURN) continue;
      if (!fresh[v >> 1]) continue;
      const double add = ctx.across(k) + ctx.len(v) - directAcross;
      if (add > slack) continue;
      q.push_back(Node{v, -1, add, ctx.len(v) * ctx.worth(v >> 1), 1});
      visitedWay.insert(v);
    }
    int bestEnd = -1;
    double bestGain = 20.0;
    double bestAdd = 0.0;
    for (size_t qi = 0; qi < q.size() && q.size() < 160; qi++) {
      const Node cur = q[qi];
      // Check if cur connects directly to `target` (non-U-turn).
      const size_t toTarget = findTurn(g, cur.w, target, false);
      if (toTarget != std::numeric_limits<size_t>::max()) {
        const double totalAdd = cur.addedLen + ctx.across(toTarget);
        if (totalAdd <= slack && cur.freshVal > bestGain) {
          bestGain = cur.freshVal;
          bestEnd = static_cast<int>(qi);
          bestAdd = totalAdd;
        }
      }
      if (cur.depth >= MAX_DEPTH) continue;
      for (size_t k = g.first[cur.w]; k < g.first[cur.w + 1]; k++) {
        const size_t v = g.to[k];
        if (v == target || !ctx.ok[v] || g.turn[k] == TURN_UTURN) continue;
        if (!fresh[v >> 1] || visitedWay.count(v)) continue;
        // Avoid reusing an edge already on this candidate detour path.
        bool edgeUsed = false;
        for (int p = static_cast<int>(qi); p >= 0; p = q[static_cast<size_t>(p)].parent)
          if ((q[static_cast<size_t>(p)].w >> 1) == (v >> 1)) {
            edgeUsed = true;
            break;
          }
        if (edgeUsed) continue;
        const double add = cur.addedLen + ctx.across(k) + ctx.len(v);
        if (add > slack) continue;
        visitedWay.insert(v);
        q.push_back(Node{v, static_cast<int>(qi), add, cur.freshVal + ctx.len(v) * ctx.worth(v >> 1), cur.depth + 1});
      }
    }
    if (bestEnd >= 0) {
      std::vector<int> detour;
      for (int p = bestEnd; p >= 0; p = q[static_cast<size_t>(p)].parent) detour.push_back(static_cast<int>(q[static_cast<size_t>(p)].w));
      std::reverse(detour.begin(), detour.end());
      for (int dw : detour) fresh[static_cast<size_t>(dw) >> 1] = 0;
      plan.ways.insert(plan.ways.begin() + static_cast<long>(idx), detour.begin(), detour.end());
      slack -= bestAdd;
      idx += detour.size();
      splices++;
    }
  }

  // --- Pass 2b (3.1.8 / 3.2.0): when allowDeadEnds is enabled, Eulerian-DFS splice entire branching cul-de-sac trees ---
  if (ctx.allowDeadEnds && slack >= 10.0) {
    constexpr int MAX_SPUR_SPLICES = 256;
    int spurSplices = 0;
    std::vector<int> spurSeq;
    for (size_t idx = 0; idx < plan.ways.size() && spurSplices < MAX_SPUR_SPLICES && slack >= 10.0; idx++) {
      const size_t u = idx == 0 ? ctx.start : static_cast<size_t>(plan.ways[idx - 1]);
      const size_t target = static_cast<size_t>(plan.ways[idx]);
      const double directAcross = ctx.turnAcross(u, target, true);
      if (directAcross < 0.0) continue;

      for (size_t k = g.first[u]; k < g.first[u + 1] && spurSplices < MAX_SPUR_SPLICES && slack >= 10.0; ++k) {
        if (g.turn[k] == TURN_UTURN) continue;
        const size_t v = g.to[k];
        if (v == target || !ctx.ok[v] || !ctx.ok[v ^ 1]) continue;
        const size_t ve = v >> 1;
        if (!fresh[ve] || v >= ctx.peeledWay.size() || !ctx.peeledWay[v]) continue;
        const double outAc = ctx.turnAcross(v ^ 1, target, false);
        if (outAc < 0.0) continue;
        double treeLen = 0.0;
        const double maxTreeAvail = slack + directAcross - outAc;
        if (maxTreeAvail < 8.0) continue;
        if (sweepDeadEndTree(ctx, u, v, fresh, maxTreeAvail, 0.05, spurSeq, treeLen)) {
          const double delta = treeLen + outAc - directAcross;
          if (delta <= slack + 1e-3 && !spurSeq.empty()) {
            plan.ways.insert(plan.ways.begin() + static_cast<long>(idx), spurSeq.begin(), spurSeq.end());
            slack = std::max(0.0, slack - std::max(0.0, delta));
            idx += spurSeq.size();
            splices++;
            spurSplices++;
            break;
          } else {
            for (int sw : spurSeq) fresh[static_cast<size_t>(sw) >> 1] = 1;
          }
        }
      }
    }
  }
  if (splices > 0) plan = evaluatePlan(ctx, std::move(plan.ways));
  return plan;
}

/** Run a single deterministic candidate walk synchronously (safe to call from any worker thread). */
TourPlan runWalkSync(const TourContext& ctx, WalkScratch& sc, Rng32& rand, const Lean& lean) {
  const RouteGraph& g = *ctx.g;
  sc.fresh = ctx.fresh0;
  std::fill(sc.visited.begin(), sc.visited.end(), 0);
  sc.visited[ctx.start >> 1] = 1;
  sc.groupStamp++;
  if (ctx.groupCount > 0 && ctx.groupOf[ctx.start >> 1] >= 0) sc.groupSeen[static_cast<size_t>(ctx.groupOf[ctx.start >> 1])] = sc.groupStamp;

  std::vector<int> ways;
  double used = 0;
  size_t w = ctx.start;
  sc.touched.clear();

  const auto onward = [&](size_t v, double left, int depth) {
    double got = 0;
    size_t cur = v;
    for (int step = 0; step < depth; step++) {
      std::ptrdiff_t best = -1;
      double bl = 0;
      size_t bk = 0;
      for (size_t k = g.first[cur]; k < g.first[cur + 1]; k++) {
        const size_t u = g.to[k];
        if (!ctx.ok[u] || !sc.fresh[u >> 1] || !ctx.canTurn(cur, k)) continue;
        const double cost = ctx.across(k) + ctx.len(u);
        if (cost + ctx.home[u] > left) continue;
        double val = ctx.len(u) * ctx.worth(u >> 1);
        if (ctx.groupCount > 0) {
          const int32_t grp = ctx.groupOf[u >> 1];
          if (grp >= 0 && sc.groupSeen[static_cast<size_t>(grp)] != sc.groupStamp) val *= 1.15;
        }
        if (val > bl) {
          bl = val;
          best = static_cast<std::ptrdiff_t>(u);
          bk = k;
        }
      }
      if (best < 0) break;
      got += bl;
      left -= ctx.across(bk) + ctx.len(static_cast<size_t>(best));
      sc.fresh[static_cast<size_t>(best) >> 1] = 0;
      sc.touched.push_back(static_cast<size_t>(best) >> 1);
      cur = static_cast<size_t>(best);
    }
    for (size_t e : sc.touched) sc.fresh[e] = 1;
    sc.touched.clear();
    return got;
  };

  const auto take = [&](size_t v, double cost) {
    ways.push_back(static_cast<int>(v));
    used += cost;
    const size_t e = v >> 1;
    sc.visited[e] = 1;
    if (sc.fresh[e]) sc.fresh[e] = 0;
    if (ctx.groupCount > 0 && ctx.groupOf[e] >= 0) sc.groupSeen[static_cast<size_t>(ctx.groupOf[e])] = sc.groupStamp;
    w = v;
  };

  // 3.2.0: Inline Eulerian dead-end tree sweep whenever we pass the attachment junction of an uncovered cul-de-sac tree!
  std::vector<int> deSeq;
  const auto sweepAttachedDeadEnds = [&](double minWorth) -> bool {
    if (!ctx.allowDeadEnds) return false;
    bool didAny = false;
    for (int iter = 0; iter < 16; ++iter) {
      const double avail = ctx.metres - used - ctx.home[w] - 8.0;
      if (avail < 10.0) break;
      size_t cand = std::numeric_limits<size_t>::max();
      for (size_t k = g.first[w]; k < g.first[w + 1]; ++k) {
        if (g.turn[k] == TURN_UTURN) continue;
        const size_t v = g.to[k];
        if (!ctx.ok[v] || !ctx.ok[v ^ 1]) continue;
        const size_t ve = v >> 1;
        if (!sc.fresh[ve] || v >= ctx.peeledWay.size() || !ctx.peeledWay[v]) continue;
        if (ctx.worth(ve) < minWorth) continue;
        if (!std::isfinite(ctx.home[v ^ 1])) continue;
        cand = v;
        break;
      }
      if (cand == std::numeric_limits<size_t>::max()) break;
      double treeLen = 0.0;
      if (!sweepDeadEndTree(ctx, w, cand, sc.fresh, avail, minWorth, deSeq, treeLen)) break;
      if (used + treeLen + ctx.home[static_cast<size_t>(deSeq.back())] > ctx.metres) {
        for (int sw : deSeq) sc.fresh[static_cast<size_t>(sw) >> 1] = 1;
        break;
      }
      for (int sw : deSeq) {
        const size_t sv = static_cast<size_t>(sw);
        ways.push_back(sw);
        const size_t se = sv >> 1;
        sc.visited[se] = 1;
        sc.fresh[se] = 0;
        if (ctx.groupCount > 0 && ctx.groupOf[se] >= 0) sc.groupSeen[static_cast<size_t>(ctx.groupOf[se])] = sc.groupStamp;
      }
      used += treeLen;
      w = static_cast<size_t>(deSeq.back());
      didAny = true;
    }
    return didAny;
  };

  for (int guard = 0; guard < 400000; guard++) {
    if (ctx.allowDeadEnds && sweepAttachedDeadEnds(1.5)) continue;
    const double left = ctx.metres - used;
    std::ptrdiff_t best = -1;
    double bestCost = 0;
    double bestScore = -JS_INF;
    for (size_t k = g.first[w]; k < g.first[w + 1]; k++) {
      const size_t v = g.to[k];
      if (!ctx.ok[v] || !sc.fresh[v >> 1] || !ctx.canTurn(w, k)) continue;
      const double cost = ctx.across(k) + ctx.len(v);
      if (cost + ctx.home[v] > left) continue;
      double exits = 0;
      for (size_t k2 = g.first[v]; k2 < g.first[v + 1]; k2++)
        if (ctx.ok[g.to[k2]] && sc.fresh[g.to[k2] >> 1] && ctx.canTurn(v, k2) && (g.to[k2] >> 1) != (v >> 1)) exits++;
      sc.fresh[v >> 1] = 0;
      const double ahead = onward(v, left - cost, lean.depth);
      sc.fresh[v >> 1] = 1;
      const double far = jsHypot(static_cast<double>(g.x1[v]) - ctx.sx, static_cast<double>(g.z1[v]) - ctx.sz);
      double score = (ctx.len(v) * ctx.worth(v >> 1) + ahead) / (cost + ahead + 1.0) + lean.few / (1.0 + exits) -
                     (lean.near * far) / std::max(400.0, ctx.metres * 0.25) + (g.turn[k] == TURN_RIGHT ? lean.right : 0.0) + rand() * lean.noise;
      // Street-group novelty bonus: prefer discovering a genuinely new named street over staying on segments of the same road.
      if (ctx.groupCount > 0 && lean.streetNovelty > 0) {
        const int32_t grp = ctx.groupOf[v >> 1];
        if (grp >= 0 && sc.groupSeen[static_cast<size_t>(grp)] != sc.groupStamp) score += lean.streetNovelty;
      }
      // Strict mode avoids stepping into 0-exit bottlenecks early unless close to finishing (relaxed for intentional cul-de-sacs).
      const bool isIntendedDeadEnd = ctx.allowDeadEnds && v < ctx.peeledWay.size() && ctx.peeledWay[v] != 0;
      if (ctx.strat == TourStrategy::Strict && exits == 0 && !isIntendedDeadEnd && v != ctx.goal && left - cost > ctx.home[v] + 150.0) score -= 0.45;
      if (isIntendedDeadEnd) score += 0.06;
      // Scenic mode rewards gentle turn variety and non-arterial streets.
      if (lean.turnVariety > 0 && g.turn[k] != TURN_STRAIGHT) score += lean.turnVariety;
      // 3.0.3: Risk-aware penalty (e.g. cyclist safety avoiding multi-lane arterial crossings).
      if (ctx.hasRisk) score -= ctx.risk(w, v, k) / 140.0;
      if (score > bestScore) {
        bestScore = score;
        best = static_cast<std::ptrdiff_t>(v);
        bestCost = cost;
      }
    }
    if (best >= 0) {
      take(static_cast<size_t>(best), bestCost);
      continue;
    }
    if (ctx.allowDeadEnds && sweepAttachedDeadEnds(0.5)) continue;
    const std::optional<std::vector<size_t>> path = toBestFreshCluster(ctx, sc, w, left);
    if (path) {
      for (size_t v : *path) {
        const double tac = ctx.turnAcross(w, v, ctx.allowDeadEnds);
        const double cost = ctx.len(v) + (tac >= 0.0 ? tac : 0.0);
        take(v, cost);
      }
      continue;
    }
    break;
  }

  // --- smart return leg to goal: prefer unvisited / unrepeated ways that still fit within target length ---
  // Enforce strict progress toward `ctx.goal` (once away from the degenerate `w == ctx.goal && ways.empty()` state)
  // so `ctx.hasRisk` penalties (e.g. arterial/known-edge risk near home) can never trap the return leg in a loop.
  std::unordered_set<size_t> returnVisited;
  for (int guard = 0; guard < 100000 && !(w == ctx.goal && !ways.empty() && ctx.home[w] == 0 && used > 0); guard++) {
    if (w == ctx.goal && !ways.empty()) break;
    const double left = ctx.metres - used;
    const bool alreadyLooping = (returnVisited.count(w) > 0);
    returnVisited.insert(w);

    double minHome = JS_INF;
    std::ptrdiff_t shortestNext = -1;
    double shortestCost = 0;
    bool hasCloser = false;
    auto considerHomeEdge = [&](size_t v, double ac) {
      if (!std::isfinite(ctx.home[v])) return;
      const double cost = ac + ctx.len(v);
      const double d = cost + ctx.home[v];
      if (d < minHome) {
        minHome = d;
        shortestNext = static_cast<std::ptrdiff_t>(v);
        shortestCost = cost;
      }
      if (v == ctx.goal || ctx.home[v] < ctx.home[w] - 1e-3) hasCloser = true;
    };
    const bool wOnMain = !ctx.allowDeadEnds || w >= ctx.peeledWay.size() || ctx.peeledWay[w] == 0;
    for (size_t k = g.first[w]; k < g.first[w + 1]; k++) {
      const size_t v = g.to[k];
      if (!ctx.ok[v] || !ctx.canTurn(w, k)) continue;
      if (ctx.allowDeadEnds && !ctx.allowTransitDeadEndHome && wOnMain &&
          v < ctx.peeledWay.size() && ctx.peeledWay[v] != 0 &&
          (v >= ctx.goalInDeadEnd.size() || ctx.goalInDeadEnd[v] == 0)) {
        continue;
      }
      considerHomeEdge(v, ctx.across(k));
    }
    if (ctx.hasSyntheticUturn(w)) considerHomeEdge(w ^ 1, 1.5);
    if (shortestNext < 0) break;

    if (alreadyLooping) {
      take(static_cast<size_t>(shortestNext), shortestCost);
      continue;
    }

    std::ptrdiff_t best = -1;
    double bestCost = 0;
    double bestRank = JS_INF;
    auto considerRankEdge = [&](size_t v, double ac, size_t k) {
      const double cost = ac + ctx.len(v);
      const double totalToGoal = cost + ctx.home[v];
      if (!std::isfinite(totalToGoal)) return;
      const bool closer = (v == ctx.goal || ctx.home[v] < ctx.home[w] - 1e-3);
      if (hasCloser && !closer) return;
      double rank = totalToGoal;
      if (ctx.hasRisk) rank += std::min(ctx.risk(w, v, k), 350.0);
      if (totalToGoal <= left && closer && totalToGoal <= minHome + 260.0) {
        if (sc.fresh[v >> 1]) rank -= std::min(160.0, ctx.len(v) * 0.65);
        else if (!sc.visited[v >> 1]) rank -= std::min(70.0, ctx.len(v) * 0.30);
      }
      if (rank < bestRank) {
        bestRank = rank;
        best = static_cast<std::ptrdiff_t>(v);
        bestCost = cost;
      }
    };
    for (size_t k = g.first[w]; k < g.first[w + 1]; k++) {
      const size_t v = g.to[k];
      if (!ctx.ok[v] || !ctx.canTurn(w, k)) continue;
      if (ctx.allowDeadEnds && !ctx.allowTransitDeadEndHome && wOnMain &&
          v < ctx.peeledWay.size() && ctx.peeledWay[v] != 0 &&
          (v >= ctx.goalInDeadEnd.size() || ctx.goalInDeadEnd[v] == 0)) {
        continue;
      }
      considerRankEdge(v, ctx.across(k), k);
    }
    if (ctx.hasSyntheticUturn(w)) considerRankEdge(w ^ 1, 1.5, std::numeric_limits<size_t>::max());
    if (best < 0) {
      best = shortestNext;
      bestCost = shortestCost;
    }
    take(static_cast<size_t>(best), bestCost);
    if (ctx.allowDeadEnds && w != ctx.goal && !alreadyLooping) sweepAttachedDeadEnds(0.5);
  }
  return evaluatePlan(ctx, std::move(ways));
}

Lean makeLean(int i, Rng32& rand, TourStrategy strat) {
  if (i == 0) {
    switch (strat) {
      case TourStrategy::Strict:
        return Lean{.few = 0.75, .near = 0.25, .right = 0.04, .noise = 0.015, .depth = 8, .streetNovelty = 0.28, .turnVariety = 0.0};
      case TourStrategy::Explore:
        return Lean{.few = 0.35, .near = -0.25, .right = 0.02, .noise = 0.03, .depth = 7, .streetNovelty = 0.45, .turnVariety = 0.04};
      case TourStrategy::Scenic:
        return Lean{.few = 0.45, .near = 0.10, .right = 0.0, .noise = 0.04, .depth = 7, .streetNovelty = 0.32, .turnVariety = 0.16};
      case TourStrategy::Balanced:
      default:
        return Lean{.few = 0.5, .near = 0.35, .right = 0.05, .noise = 0.02, .depth = 6, .streetNovelty = 0.20, .turnVariety = 0.0};
    }
  }
  Lean l;
  l.few = rand() * 1.25;
  l.near = strat == TourStrategy::Explore ? (rand() * 0.9 - 0.55) : (rand() * 0.95 - (strat == TourStrategy::Scenic ? 0.25 : 0.0));
  l.right = rand() * 0.2 - 0.05;
  l.noise = 0.02 + rand() * 0.25;
  l.depth = 3 + static_cast<int>(std::floor(rand() * 8));
  l.streetNovelty = strat == TourStrategy::Explore ? (0.25 + rand() * 0.45) : (0.10 + rand() * 0.30);
  l.turnVariety = strat == TourStrategy::Scenic ? (0.08 + rand() * 0.18) : 0.0;
  return l;
}

/** The planning itself: it stops now and then to say how far it is (a share of 0 … 1). */
Generator<double, std::optional<TourPlan>> planner(const RouteGraph& g, int startWay, int goalWay, double metres, const TourOptions& opt) {
  TourContext ctx;
  ctx.g = &g;
  ctx.n = static_cast<size_t>(g.n);
  ctx.edges = ctx.n >> 1;
  ctx.start = static_cast<size_t>(startWay);
  ctx.goal = static_cast<size_t>(goalWay);
  ctx.metres = metres;
  ctx.strat = parseStrategy(opt.mode);
  ctx.speedOverrideMs = opt.speedOverrideMs;
  ctx.turnRisk = opt.turnRisk;
  ctx.allowDeadEnds = opt.allowDeadEnds;
  ctx.maximizeCoverage = opt.maximizeCoverage;
  ctx.repeatWeight = std::clamp(opt.repeatWeight, 0.0, 6.0);
  ctx.repeatFreeShare = std::clamp(opt.repeatFreeShare, 0.0, 0.6);
  if (opt.mix.on && opt.mixCategory) {
    ctx.mix = opt.mix;
    ctx.catOf.assign(ctx.edges, 2);
    for (size_t e = 0; e < ctx.edges; e++) ctx.catOf[e] = static_cast<uint8_t>(std::clamp(opt.mixCategory(static_cast<int>(e)), 0, 2));
  }
  const auto wayAllowed = [&](size_t w) -> bool {
    if (opt.allow) return g.len[w] > 0 && opt.allow(static_cast<int>(w));
    return tourable(g, w);
  };
  ctx.ok.assign(ctx.n, 0);
  for (size_t w = 0; w < ctx.n; w++) ctx.ok[w] = wayAllowed(w) && !(opt.avoid && opt.avoid(static_cast<int>(w))) ? 1 : 0;
  if (opt.wayRisk) {
    ctx.wayRiskOf.assign(ctx.n, 0.0f);
    for (size_t w = 0; w < ctx.n; w++) {
      const double r = std::max(0.0, opt.wayRisk(static_cast<int>(w)));
      ctx.wayRiskOf[w] = static_cast<float>(r);
      if (r > 0.0) ctx.hasRisk = true;
    }
  }
  if (ctx.turnRisk) ctx.hasRisk = true;
  if (opt.freeRepeat) {
    ctx.freeRepeatOf.assign(ctx.edges, 0);
    for (size_t e = 0; e < ctx.edges; e++) ctx.freeRepeatOf[e] = opt.freeRepeat(static_cast<int>(e)) ? 1 : 0;
  }

  // A tour may begin and end where a tour does not otherwise lead – on a car park, in a yard, on a
  // private road, in a traffic-calmed street: the ways from the start out to the streets, and from
  // the streets in to the end, may be driven (they are not what the tour is after).
  const auto open = [&](size_t first, bool forward) {
    std::vector<size_t> stack = {first};
    std::unordered_set<size_t> seen = {first};
    while (!stack.empty()) {
      const size_t w = stack.back();
      stack.pop_back();
      if (w != first && wayAllowed(w)) continue;
      if (g.len[w] > 0) ctx.ok[w] = 1;
      if (forward) {
        for (size_t k = g.first[w]; k < g.first[w + 1]; k++) {
          const size_t v = g.to[k];
          if ((ctx.allowDeadEnds || g.turn[k] != TURN_UTURN) && !seen.count(v) && g.len[v] > 0 && seen.size() < 400) {
            seen.insert(v);
            stack.push_back(v);
          }
        }
      } else {
        for (size_t p = g.firstIn[w]; p < g.firstIn[w + 1]; p++) {
          const size_t v = g.from[p];
          if ((ctx.allowDeadEnds || g.turn[g.inTurn[p]] != TURN_UTURN) && !seen.count(v) && g.len[v] > 0 && seen.size() < 400) {
            seen.insert(v);
            stack.push_back(v);
          }
        }
      }
    }
  };
  open(ctx.start, true);
  open(ctx.goal, false);
  ctx.ok[ctx.goal] = g.len[ctx.goal] > 0 ? 1 : 0;

  // --- what is new: every road once, whichever way it is driven; motorways are not what a tour is for ---
  // Computed BEFORE dead-end pruning & home distances so already-covered cul-de-sacs are closed and never
  // reused on subsequent days as cheap U-turn turnaround pockets!
  ctx.fresh0.assign(ctx.edges, 0);
  ctx.worthOf.assign(ctx.edges, 1.0f);
  if (opt.streetGroup) {
    ctx.groupOf.assign(ctx.edges, -1);
    std::unordered_map<int, int32_t> remap;
    for (size_t e = 0; e < ctx.edges; e++) {
      const int raw = opt.streetGroup(static_cast<int>(e));
      if (raw >= 0) {
        auto it = remap.find(raw);
        if (it == remap.end()) {
          const int32_t id = ctx.groupCount++;
          remap.emplace(raw, id);
          ctx.groupOf[e] = id;
        } else {
          ctx.groupOf[e] = it->second;
        }
      }
    }
  }
  for (size_t e = 0; e < ctx.edges; e++) {
    const std::ptrdiff_t w = wayAllowed(e * 2) ? static_cast<std::ptrdiff_t>(e * 2) : wayAllowed(e * 2 + 1) ? static_cast<std::ptrdiff_t>(e * 2 + 1) : -1;
    if (w < 0) continue;
    if (!opt.allow && g.cls[static_cast<size_t>(w)] <= TRUNK_LINK) continue;
    if (opt.known && opt.known(static_cast<int>(e))) continue;
    if (opt.like) ctx.worthOf[e] = static_cast<float>(jsMax(0, opt.like(static_cast<int>(e))));
    if (ctx.strat == TourStrategy::Scenic) {
      const int c = g.cls[static_cast<size_t>(w)];
      if (c >= SECONDARY && c <= RESIDENTIAL) ctx.worthOf[e] *= 1.35f;
      else if (c == PRIMARY || c == PRIMARY_LINK) ctx.worthOf[e] *= 0.65f;
    }
    if (ctx.worth(e) < 0.05) continue;
    ctx.fresh0[e] = 1;
  }
  ctx.fresh0[ctx.start >> 1] = 0;
  ctx.sx = static_cast<double>(g.x1[ctx.start]);
  ctx.sz = static_cast<double>(g.z1[ctx.start]);

  // 3.1.8 / 3.2.0 / 3.3.1: Identify true cul-de-sac tips & dead-end tree spurs when `allowDeadEnds` is enabled.
  // A way `w` is a cul-de-sac tip iff it has ZERO allowed non-U-turn continuations and its reverse way `w^1` is allowed
  // (covers both stored TURN_UTURN tips AND dead-ends terminating at private driveways / filtered highways!).
  // Peeling outward from cul-de-sac tips marks all inward dead-end ways (`peeledWay`) and spur edges in O(N + M),
  // then prunes dead-end subtrees that are already 100% covered (and contain neither start nor goal) so subsequent
  // multi-day routes never dip into already-covered cul-de-sacs just to make a cheap U-turn.
  const std::vector<uint8_t> origOk = ctx.ok;
  auto buildDeadEndInfo = [&]() -> std::vector<size_t> {
    ctx.isCulDeSacTip.assign(ctx.n, 0);
    ctx.hasStoredUturn.assign(ctx.n, 0);
    ctx.peeledWay.assign(ctx.n, 0);
    ctx.deadEndEdge.assign(ctx.edges, 0);
    std::vector<int> nonUturnOut(ctx.n, 0);
    std::vector<size_t> peelQ;
    peelQ.reserve(ctx.n / 8 + 16);
    for (size_t w = 0; w < ctx.n; ++w) {
      if (!ctx.ok[w] && w != ctx.start) continue;
      int outCnt = 0;
      bool hasUturn = false;
      for (size_t k = g.first[w]; k < g.first[w + 1]; ++k) {
        const size_t v = g.to[k];
        if (!ctx.ok[v]) continue;
        if (g.turn[k] == TURN_UTURN) {
          if (v == (w ^ 1)) hasUturn = true;
        } else {
          outCnt++;
        }
      }
      nonUturnOut[w] = outCnt;
      const bool oppOk = ((w ^ 1) < ctx.n && ctx.ok[w ^ 1] != 0 && g.len[w ^ 1] > 0.0f);
      if (outCnt == 0 && (hasUturn || oppOk)) {
        ctx.isCulDeSacTip[w] = 1;
        ctx.hasStoredUturn[w] = hasUturn ? 1 : 0;
        ctx.peeledWay[w] = 1;
        ctx.deadEndEdge[w >> 1] = 1;
        peelQ.push_back(w);
      }
    }
    // Peel back multi-segment & branching dead-end trees: if every non-U-turn exit of `u` leads only into dead-end ways,
    // `u` is also part of the dead-end spur tree!
    for (size_t qi = 0; qi < peelQ.size(); ++qi) {
      const size_t w = peelQ[qi];
      for (size_t p = g.firstIn[w]; p < g.firstIn[w + 1]; ++p) {
        const size_t u = g.from[p];
        const size_t k = g.inTurn[p];
        if (g.turn[k] == TURN_UTURN || ctx.peeledWay[u] || !ctx.ok[u]) continue;
        if (--nonUturnOut[u] == 0) {
          ctx.peeledWay[u] = 1;
          ctx.deadEndEdge[u >> 1] = 1;
          peelQ.push_back(u);
        }
      }
    }
    return peelQ;
  };

  if (ctx.allowDeadEnds) {
    std::vector<size_t> peelQ = buildDeadEndInfo();
    std::vector<uint8_t> keepDeadEndWay(ctx.n, 0);
    ctx.goalInDeadEnd.assign(ctx.n, 0);
    const size_t startE = ctx.start >> 1;
    const size_t goalE = ctx.goal >> 1;
    for (size_t w : peelQ) {
      const size_t e = w >> 1;
      bool keep = (ctx.fresh0[e] != 0) || (e == startE) || (e == goalE);
      bool hasGoal = (e == goalE);
      for (size_t k = g.first[w]; k < g.first[w + 1]; ++k) {
        if (g.turn[k] == TURN_UTURN) continue;
        const size_t v = g.to[k];
        if (!ctx.ok[v]) continue;
        if (keepDeadEndWay[v]) keep = true;
        if (ctx.goalInDeadEnd[v]) hasGoal = true;
      }
      if (keep) keepDeadEndWay[w] = 1;
      if (hasGoal) ctx.goalInDeadEnd[w] = 1;
    }
    bool prunedAny = false;
    for (size_t w : peelQ) {
      if (!keepDeadEndWay[w]) {
        ctx.ok[w] = 0;
        if ((w ^ 1) < ctx.n && (w ^ 1) != ctx.start && (w ^ 1) != ctx.goal) ctx.ok[w ^ 1] = 0;
        prunedAny = true;
      }
    }
    if (prunedAny) {
      peelQ = buildDeadEndInfo();
      ctx.goalInDeadEnd.assign(ctx.n, 0);
      for (size_t w : peelQ) {
        bool hasGoal = ((w >> 1) == goalE);
        for (size_t k = g.first[w]; k < g.first[w + 1]; ++k) {
          if (g.turn[k] == TURN_UTURN) continue;
          const size_t v = g.to[k];
          if (ctx.ok[v] && ctx.goalInDeadEnd[v]) hasGoal = true;
        }
        if (hasGoal) ctx.goalInDeadEnd[w] = 1;
      }
    }
  }

  // --- how far it is from the end of each way to the end of the tour (metres) ---
  // Main roads never dip into non-goal dead-end cul-de-sacs merely as a U-turn shortcut; if start->goal is
  // genuinely unreachable without a dead-end U-turn (trapped one-way start), fall back automatically.
  auto computeHome = [&](bool allowTransitDeadEnd) {
    ctx.home.assign(ctx.n, JS_INF);
    MinHeap heap(4096);
    ctx.home[ctx.goal] = 0;
    heap.push(static_cast<uint32_t>(ctx.goal), 0);
    while (heap.size > 0) {
      const double key = heap.topKey();
      const size_t w = heap.pop();
      if (key > ctx.home[w]) continue;
      for (size_t p = g.firstIn[w]; p < g.firstIn[w + 1]; p++) {
        const size_t v = g.from[p];
        const size_t k = g.inTurn[p];
        if (!ctx.canTurn(v, k) || (!ctx.ok[v] && v != ctx.start)) continue;
        if (!allowTransitDeadEnd && ctx.allowDeadEnds &&
            ctx.peeledWay[w] && !ctx.goalInDeadEnd[w] && !ctx.peeledWay[v]) {
          continue;
        }
        const double nd = ctx.home[w] + ctx.across(k) + ctx.len(w);
        if (nd < ctx.home[v]) {
          ctx.home[v] = nd;
          heap.push(static_cast<uint32_t>(v), nd);
        }
      }
      if (ctx.allowDeadEnds) {
        const size_t tipW = w ^ 1;
        if (ctx.hasSyntheticUturn(tipW) && (ctx.ok[tipW] || tipW == ctx.start)) {
          const double nd = ctx.home[w] + 1.5 + ctx.len(w);
          if (nd < ctx.home[tipW]) {
            ctx.home[tipW] = nd;
            heap.push(static_cast<uint32_t>(tipW), nd);
          }
        }
      }
    }
  };
  computeHome(false);
  if (!std::isfinite(ctx.home[ctx.start]) && ctx.allowDeadEnds) {
    ctx.ok = origOk;
    buildDeadEndInfo();
    ctx.goalInDeadEnd.assign(ctx.n, 0);
    ctx.allowTransitDeadEndHome = true;
    computeHome(true);
  }
  co_yield 0.1;
  if (!std::isfinite(ctx.home[ctx.start])) co_return std::nullopt;

  const double baseSeed = opt.seed.value_or(1);
  const double budgetMs = opt.budgetMs.value_or(350);
  const double t0 = plat::dateMs();
  const double until = t0 + budgetMs;

  std::optional<TourPlan> bestPlan;
  // Walk 0 runs deterministically on the calling thread first (guarantees identical results for budgetMs == 0).
  {
    WalkScratch sc(ctx.n, ctx.edges, static_cast<size_t>(std::max<int32_t>(1, ctx.groupCount)));
    Rng32 r0(baseSeed);
    const Lean l0 = makeLean(0, r0, ctx.strat);
    TourPlan plan = runWalkSync(ctx, sc, r0, l0);
    if (!plan.ways.empty() && static_cast<size_t>(plan.ways.back()) == ctx.goal) {
      plan = optimizeTour(ctx, std::move(plan));
      bestPlan = std::move(plan);
    }
    co_yield 0.35;
  }

  if (budgetMs > 0 && plat::dateMs() <= until) {
    const int workers = ThreadPool::get().workers();
    const bool usePool = workers > 0 && !ThreadPool::inWorkerThread();
    constexpr int MAX_WALKS = 480;
    const int batchSize = usePool ? std::min(16, std::max(2, workers * 2)) : 1;
    WalkScratch singleScratch(usePool ? 0 : ctx.n, usePool ? 0 : ctx.edges, usePool ? 0 : static_cast<size_t>(std::max<int32_t>(1, ctx.groupCount)));
    for (int i = 1; i < MAX_WALKS && plat::dateMs() <= until; i += batchSize) {
      const int count = std::min(batchSize, MAX_WALKS - i);
      std::vector<std::optional<TourPlan>> batch(static_cast<size_t>(count));
      if (usePool && count > 1) {
        ThreadPool::get().parallelFor(
            static_cast<size_t>(count),
            [&](size_t idx) {
              const int walkIdx = i + static_cast<int>(idx);
              WalkScratch sc(ctx.n, ctx.edges, static_cast<size_t>(std::max<int32_t>(1, ctx.groupCount)));
              Rng32 r(baseSeed + static_cast<double>(walkIdx) * 7919.0);
              const Lean lean = makeLean(walkIdx, r, ctx.strat);
              TourPlan p = runWalkSync(ctx, sc, r, lean);
              if (!p.ways.empty() && static_cast<size_t>(p.ways.back()) == ctx.goal) batch[idx] = std::move(p);
            },
            1);
      } else {
        for (int b = 0; b < count; b++) {
          const int walkIdx = i + b;
          Rng32 r(baseSeed + static_cast<double>(walkIdx) * 7919.0);
          const Lean lean = makeLean(walkIdx, r, ctx.strat);
          TourPlan p = runWalkSync(ctx, singleScratch, r, lean);
          if (!p.ways.empty() && static_cast<size_t>(p.ways.back()) == ctx.goal) batch[static_cast<size_t>(b)] = std::move(p);
        }
      }
      // Deterministic reduction in ascending walk index order; locally optimize each new champion.
      for (int b = 0; b < count; b++) {
        if (!batch[static_cast<size_t>(b)]) continue;
        TourPlan& cand = *batch[static_cast<size_t>(b)];
        const TourMix* mixP = ctx.mix.on ? &ctx.mix : nullptr;
        if (!bestPlan || betterPlan(cand, *bestPlan, ctx.strat, ctx.maximizeCoverage, ctx.repeatWeight, ctx.repeatFreeShare, mixP) ||
            tourObjective(cand, ctx.strat, ctx.maximizeCoverage, ctx.repeatWeight, ctx.repeatFreeShare, mixP) >
                tourObjective(*bestPlan, ctx.strat, ctx.maximizeCoverage, ctx.repeatWeight, ctx.repeatFreeShare, mixP) - 120.0) {
          TourPlan optCand = optimizeTour(ctx, std::move(cand));
          if (!bestPlan || betterPlan(optCand, *bestPlan, ctx.strat, ctx.maximizeCoverage, ctx.repeatWeight, ctx.repeatFreeShare, mixP)) bestPlan = std::move(optCand);
        }
      }
      const double share = 0.35 + 0.62 * std::min(1.0, (plat::dateMs() - t0) / std::max(budgetMs, 1.0));
      co_yield share;
    }
  }

  // (nowhere to go from the start but by turning round: no tour)
  if (bestPlan && !bestPlan->ways.empty()) co_return bestPlan;
  co_return std::nullopt;
}

}  // namespace

std::optional<TourPlan> planTour(const RouteGraph& g, int start, int goal, double metres, const TourOptions& opt) {
  Generator<double, std::optional<TourPlan>> it = planner(g, start, goal, metres, opt);
  while (it.next()) {
  }
  return std::move(it.result());
}

Task<std::optional<TourPlan>> planTourInSlices(const RouteGraph& g, int start, int goal, double metres, TourSliceOptions opt) {
  Generator<double, std::optional<TourPlan>> it = planner(g, start, goal, metres, opt);
  const double slice = opt.sliceMs.value_or(30);
  double t0 = plat::nowMs();
  bool more = it.next();
  while (more) {
    if (plat::nowMs() - t0 > slice) {
      if (opt.progress) opt.progress(it.value());
      co_await plat::sleep(0);
      t0 = plat::nowMs();
    }
    more = it.next();
  }
  if (opt.progress) opt.progress(1);
  co_return std::move(it.result());
}

}  // namespace fs
