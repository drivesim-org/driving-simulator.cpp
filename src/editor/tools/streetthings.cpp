// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/streetthings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>

#include "core/geom.h"
#include "patch/netops.h"
#include "patch/worldrules.h"
#include "world/grid.h"
#include "world/xsection.h"
#include "worldgen/median.h"
#include "worldgen/meshacc.h"
#include "worldgen/roadside.h"
#include "worldgen/streetpaint.h"

namespace fs::ed {

namespace {

bool whole(const Edge& e) { return e.a && e.b && !e.a->stub && !e.b->stub && e.pl.pts.size() >= 6; }

bool truthy(const std::optional<int>& v) { return v && *v != 0; }
bool positive(const std::optional<double>& v) { return v && *v > 0; }

struct Box {
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
};
Box boxOf(const std::vector<double>& pts) {
  Box b;
  for (size_t i = 0; i + 2 < pts.size(); i += 3) {
    b.x0 = std::min(b.x0, pts[i]);
    b.x1 = std::max(b.x1, pts[i]);
    b.z0 = std::min(b.z0, pts[i + 2]);
    b.z1 = std::max(b.z1, pts[i + 2]);
  }
  return b;
}

bool hasBuildOuts(const EdgeJson& j) { return j.bo && !j.bo->empty(); }
bool hasBuildOuts(const Edge& e) { return e.narrow && !e.narrow->empty(); }

void dropTree(std::vector<float>& trees, std::vector<int32_t>& ids, size_t i) {
  trees.erase(trees.begin() + static_cast<long>(i * 5), trees.begin() + static_cast<long>(i * 5 + 5));
  if (i < ids.size()) ids.erase(ids.begin() + static_cast<long>(i));
}

std::string sideText(const RoadSideJson* s) {
  if (!s) return "-";
  char buf[96];
  std::snprintf(buf, sizeof buf, "%d/%.2f/%d/%.1f/%.2f/%d", truthy(s->vt) ? 1 : 0, s->v ? *s->v : 0.0, s->p ? *s->p : 0, s->pt ? *s->pt : 0.0, s->pw ? *s->pw : 0.0, s->po ? *s->po : 0);
  return buf;
}

}  // namespace

bool streetLampsThen(const EdgeJson& was) {
  static const int tiers = 15;
  const bool street = was.c >= 0 && was.c < tiers && CLASS_TIER[was.c] >= 2;
  return (was.f & EF_LIT) && (was.f & EF_URBAN) && street && !(was.f & (EF_BRIDGE | EF_TUNNEL));
}

bool streetLampsNow(const Edge& e, const EdgeJson* was) {
  if (!(e.flags & EF_LIT) || (e.flags & (EF_BRIDGE | EF_TUNNEL))) return false;
  if (patch::lampsAlong(e)) return true;
  // (a road a patch made lit: its lamps come wherever it runs)
  return was && !(was->f & EF_LIT);
}

std::vector<double> streetTreesOf(World& w, const Edge& e) {
  std::vector<double> out;
  if (!whole(e)) return out;
  const bool verge = (e.xl && truthy(e.xl->vt)) || (e.xr && truthy(e.xr->vt));
  const bool bulbs = (e.xl && positive(e.xl->pt)) || (e.xr && positive(e.xr->pt));
  const bool median = (e.median & MEDIAN_TREES) != 0;
  if (!verge && !bulbs && !median && !hasBuildOuts(e)) return out;
  const Box b = boxOf(e.pl.pts);
  // (one tile round all of it: the trees only are asked for)
  const double pad = 120, size = std::max(b.x1 - b.x0, b.z1 - b.z0) + 2 * pad;
  gen::TileSet ts(b.x0 - pad, b.z0 - pad, b.x0 - pad + size, b.z0 - pad + size, size);
  if (hasBuildOuts(e)) {
    gen::StreetDetailStats stats;
    gen::streetDetailOf(w, ts, e, stats);
  }
  if (median) {
    gen::MedianStats stats;
    gen::medianOf(w, ts, e, stats);
  }
  if (verge) gen::vergeTreesOf(w, ts, e);
  if (bulbs) gen::treeBulbsOf(w, ts, e);
  for (const auto& t : ts.tiles) out.insert(out.end(), t->trees.begin(), t->trees.end());
  return out;
}

std::string streetSignature(const Edge& e, const EdgeJson* was) {
  char buf[160];
  std::snprintf(buf, sizeof buf, "%d|%d|%zu|%.2f|%.2f|%.2f|%.1f|%.1f|%.1f|", streetLampsNow(e, was) ? 1 : 0, e.median, e.narrow ? e.narrow->size() : static_cast<size_t>(0), e.width, e.swL, e.swR,
                e.cutA, e.cutB, e.len);
  std::string sig = buf;
  if (e.narrow)
    for (const Narrowing& n : *e.narrow) {
      std::snprintf(buf, sizeof buf, "%.1f:%.1f:%d:%.2f:%d,", n.s0, n.s1, n.side, n.depth, n.flags);
      sig += buf;
    }
  return sig + sideText(e.xl.get()) + "|" + sideText(e.xr.get()) + (whole(e) ? "|w" : "|-");
}

StreetThingsStats streetThingsIntoTile(World& w, patch::PatchSet& set, double cx, double cz, double size, std::vector<TileObject>& objects, std::vector<float>& trees,
                                       std::vector<int32_t>& treeIds) {
  StreetThingsStats stats;
  const double half = size / 2;
  const double x0 = cx - half, z0 = cz - half, x1 = cx + half, z1 = cz + half;
  treeIds.resize(trees.size() / 5, patch::ED_UNKNOWN);
  const auto near = [&](const Edge& e, double pad) {
    const Box b = boxOf(e.pl.pts);
    return !(b.x1 + pad < x0 || b.x0 - pad > x1 || b.z1 + pad < z0 || b.z0 - pad > z1);
  };
  PolyProjection pr;
  PolySample on;

  // --- the lamps: the roads whose "lit" a patch changed (and those whose picture it changed: they may have been made lit before)
  const auto lamps = [&](int id, const EdgeJson& was) {
    const Edge* road = w.edges[id];
    if (!road || road->pl.pts.size() < 6) return;
    const Edge& e = *road;
    const bool then = streetLampsThen(was), now = streetLampsNow(e, &was);
    if (then == now || !near(e, 30)) return;
    if (then) {
      // the map's own along it go: those that stand beside it between its junctions
      const double reach = std::max(e.width, was.w) / 2 + std::max(std::max(e.swL, e.swR), std::max(was.sl, was.sr)) + 1.6;
      for (size_t i = objects.size(); i-- > 0;) {
        const TileObject& o = objects[i];
        if (o.k != "lamp" || o.ed < 0) continue;
        projectOnPolyline(e.pl, o.x, o.z, pr);
        if (pr.s < e.cutA + 3 || pr.s > e.len - e.cutB - 3 || std::abs(pr.off) > reach || pr.d2 > reach * reach) continue;
        samplePolyline(e.pl, pr.s, on);
        if (std::abs(on.y - o.y) > 3) continue;
        objects.erase(objects.begin() + static_cast<long>(i));
        stats.lampsGone++;
      }
      return;
    }
    const bool urban = (e.flags & EF_URBAN) != 0;
    const std::vector<double>& p = e.pl.pts;
    const size_t mid = (p.size() / 3 / 2) * 3;
    const std::optional<double> ruled = set.rules().at("gen.lamps", e.cls, urban, p[mid], p[mid + 2]);
    double spacing = ruled ? *ruled : patch::ruleUsual("gen.lamps", e.cls, urban);
    if (!(spacing > 1)) spacing = 35;
    for (const auto& at : patch::lampPlaces(w, e, spacing, e.cutA, e.cutB)) {
      if (at[0] < x0 || at[0] >= x1 || at[2] < z0 || at[2] >= z1) continue;
      bool taken = false;
      for (const TileObject& o : objects) taken = taken || (o.k == "lamp" && std::hypot(o.x - at[0], o.z - at[2]) < 0.5);
      if (taken) continue;
      TileObject o;
      o.k = "lamp";
      o.x = at[0];
      o.y = at[1];
      o.z = at[2];
      o.yaw = at[3];
      o.ed = patch::ED_UNKNOWN;
      objects.push_back(std::move(o));
      stats.lampsCame++;
    }
  };
  for (const auto& [id, was] : set.streetBase) lamps(id, was);
  for (const auto& [id, was] : set.netBase)
    if (!set.streetBase.count(id)) lamps(id, was);

  // --- the trees: the roads whose picture a patch changed
  for (const auto& [id, was] : set.netBase) {
    const Edge* road = w.edges[id];
    if (!road || !whole(*road)) continue;
    const Edge& e = *road;
    const auto sideOf = [](const EdgeJson& j, int side) { return side > 0 ? j.xl.get() : j.xr.get(); };
    const bool bedsThen = hasBuildOuts(was), bedsNow = hasBuildOuts(e);
    const bool medianThen = (was.md & MEDIAN_TREES) != 0, medianNow = (e.median & MEDIAN_TREES) != 0;
    bool sides = false;
    for (const int side : {1, -1}) {
      const RoadSideJson* a = sideOf(was, side);
      const RoadSideJson* b = side > 0 ? e.xl.get() : e.xr.get();
      sides = sides || (a && (truthy(a->vt) || positive(a->pt))) || (b && (truthy(b->vt) || positive(b->pt)));
    }
    if (!bedsThen && !bedsNow && !medianThen && !medianNow && !sides) continue;
    if (!near(e, 70)) continue;
    // the map's own that stood where the build planted them for the road as its files have it: out
    const double halfThen = was.w / 2;
    SideLayout layThen[2] = {sideLayout(halfThen, was.sl, was.xl.get()), sideLayout(halfThen, was.sr, was.xr.get())};
    for (size_t i = trees.size() / 5; i-- > 0;) {
      if (i < treeIds.size() && treeIds[i] < 0) continue;
      const double tx = trees[i * 5], ty = trees[i * 5 + 1], tz = trees[i * 5 + 2];
      projectOnPolyline(e.pl, tx, tz, pr);
      if (pr.s < 0.2 || pr.s > e.len - 0.2 || pr.d2 > 70.0 * 70.0) continue;
      samplePolyline(e.pl, pr.s, on);
      if (std::abs(on.y - ty) > 3) continue;
      const int side = pr.off >= 0 ? 1 : -1;
      const double off = std::abs(pr.off);
      const RoadSideJson* xs = sideOf(was, side);
      const SideLayout& lay = layThen[side > 0 ? 0 : 1];
      bool out = false;
      // in a build-out's bed: on the carriageway
      if (bedsThen && off < halfThen - 0.05) out = true;
      // in a bulb of the parking strip
      if (!out && xs && positive(xs->pt) && lay.park && off >= (*lay.park)[0] - 0.3 && off <= (*lay.park)[1] + 0.3) out = true;
      // in the verge
      if (!out && xs && truthy(xs->vt) && lay.verge && off >= (*lay.verge)[0] - 0.3 && off <= (*lay.verge)[1] + 0.3) out = true;
      // in the median
      if (!out && medianThen && side == gen::medianSide(e) && off > halfThen)
        if (const std::optional<gen::MedianCut> c = gen::lookAcross(w, e, pr.s)) out = off >= c->g0 - 0.3 && off <= c->g1 + 0.3;
      if (!out) continue;
      dropTree(trees, treeIds, i);
      stats.treesGone++;
    }
    // the generators' for the road as it is now: in
    const std::vector<double> made = streetTreesOf(w, e);
    for (size_t i = 0; i + 4 < made.size(); i += 5) {
      if (made[i] < x0 || made[i] >= x1 || made[i + 2] < z0 || made[i + 2] >= z1) continue;
      for (size_t k = 0; k < 5; k++) trees.push_back(static_cast<float>(made[i + k]));
      treeIds.push_back(patch::ED_UNKNOWN);
      stats.treesCame++;
    }
  }
  return stats;
}

std::vector<std::string> StreetWatch::stale(const World& w, const patch::PatchSet& set) {
  std::vector<std::string> keys;
  const auto tilesOf = [&](const Seen& s) {
    if (!(s.x1 >= s.x0) || !(s.z1 >= s.z0) || (s.x1 - s.x0) > 20 * TILE || (s.z1 - s.z0) > 20 * TILE) return;
    for (int ix = gridIndex(s.x0 - 20, TILE); ix <= gridIndex(s.x1 + 20, TILE); ix++)
      for (int iz = gridIndex(s.z0 - 20, TILE); iz <= gridIndex(s.z1 + 20, TILE); iz++) {
        const std::string key = tileKey(ix, iz);
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
      }
  };
  std::unordered_map<int, Seen> now;
  const auto look = [&](int id, const EdgeJson& was) {
    if (now.count(id)) return;
    const Edge* e = w.edges[id];
    const Box b = boxOf(e ? e->pl.pts : patch::netLine(was));
    // (a road that has not arrived: the tiles' lists took it as "nothing to do" – whatever it is when it comes is a change)
    bool needs = false;
    if (e) {
      needs = streetLampsThen(was) != streetLampsNow(*e, &was) || hasBuildOuts(was) || hasBuildOuts(*e) || ((was.md | e->median) & (MEDIAN_TREES | MEDIAN_HEDGE)) != 0;
      for (const RoadSideJson* x : {was.xl.get(), was.xr.get(), e->xl.get(), e->xr.get()}) needs = needs || (x && (truthy(x->vt) || positive(x->pt)));
    }
    now[id] = Seen{needs ? streetSignature(*e, &was) : std::string("-"), b.x0, b.z0, b.x1, b.z1};
    if (!seen_.count(id)) seen_[id] = Seen{"-", b.x0, b.z0, b.x1, b.z1};
  };
  for (const auto& [id, was] : set.streetBase) look(id, was);
  for (const auto& [id, was] : set.netBase) look(id, was);
  for (auto& [id, seen] : seen_) {
    const auto n = now.find(id);
    if (n == now.end() || n->second.sig == seen.sig) continue;
    tilesOf(seen);
    tilesOf(n->second);
    seen = n->second;
  }
  return keys;
}

}  // namespace fs::ed
