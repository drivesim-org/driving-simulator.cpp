// SPDX-License-Identifier: AGPL-3.0-only
// 2.5 (the world editor, G3): the overlap page's model – see mapplan.h.
#include "editor/mapplan.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "world/tilefmt.h"

namespace fs::ed {

namespace {

/** which chosen region keeps the left and the right of the line (indices into `chosen`; -1 none) */
std::pair<int, int> lineSides(const MapPlanner& p) {
  if (p.line.size() < 4 || p.chosen.size() < 2) return {-1, -1};
  std::vector<double> leftShare(p.chosen.size(), 0);
  for (size_t c = 0; c < p.chosen.size(); c++) {
    const PlanRegion& r = p.regions[static_cast<size_t>(p.chosen[c])];
    int left = 0, all = 0;
    const auto count = [&](double x, double z) {
      all++;
      if (patch::sideOfLine(p.line, x, z) > 0) left++;
    };
    if (r.loaded && !r.failed && r.tileCount > 0) {
      for (int z = r.tiles.z0; z < r.tiles.z0 + r.tiles.h; z++)
        for (int x = r.tiles.x0; x < r.tiles.x0 + r.tiles.w; x++)
          if (r.tiles.has(x, z)) count(gridStart(x, TILE) + TILE / 2, gridStart(z, TILE) + TILE / 2);
    } else {
      count((r.box[0] + r.box[2]) / 2, (r.box[1] + r.box[3]) / 2);
    }
    leftShare[c] = all ? static_cast<double>(left) / all : 0.5;
  }
  int l = 0, rr = 0;
  for (size_t c = 1; c < leftShare.size(); c++) {
    if (leftShare[c] > leftShare[static_cast<size_t>(l)]) l = static_cast<int>(c);
    if (leftShare[c] < leftShare[static_cast<size_t>(rr)]) rr = static_cast<int>(c);
  }
  if (l == rr) return {-1, -1};
  return {l, rr};
}

std::string slug(const std::string& s) {
  std::string out;
  for (const char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out += c;
    else if (c >= 'A' && c <= 'Z') out += static_cast<char>(c - 'A' + 'a');
    else if (!out.empty() && out.back() != '-') out += '-';
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  return out.empty() ? "map" : out;
}

}  // namespace

void MapPlanner::setRegions(const std::vector<Region>& list) {
  regions.clear();
  chosen.clear();
  byHand.clear();
  line.clear();
  for (const Region& r : list) {
    PlanRegion p;
    p.id = r.id;
    p.name = r.name;
    p.map = r.map.empty() ? (r.id.empty() ? std::string("map.json") : regionMapPath(r.id)) : r.map;
    p.box = r.box;
    regions.push_back(std::move(p));
  }
}

void MapPlanner::loaded(int region, const MapIndexJson& index) {
  if (region < 0 || static_cast<size_t>(region) >= regions.size()) return;
  PlanRegion& r = regions[static_cast<size_t>(region)];
  r.loaded = true;
  r.failed = false;
  r.tiles = GridSet::from(index.tiles);
  r.tileCount = r.tiles.count();
  r.generated = index.meta.generated;
}

void MapPlanner::loadFailed(int region) {
  if (region < 0 || static_cast<size_t>(region) >= regions.size()) return;
  regions[static_cast<size_t>(region)].loaded = true;
  regions[static_cast<size_t>(region)].failed = true;
}

bool MapPlanner::toggle(int region) {
  if (region < 0 || static_cast<size_t>(region) >= regions.size()) return false;
  byHand.clear();
  const auto it = std::find(chosen.begin(), chosen.end(), region);
  if (it != chosen.end()) {
    chosen.erase(it);
    return true;
  }
  if (chosen.size() >= MAX_CHOSEN) return false;
  chosen.push_back(region);
  return true;
}

int MapPlanner::regionAt(double x, double z) const {
  int best = -1;
  double area = 1e300;
  for (size_t i = 0; i < regions.size(); i++) {
    const auto& b = regions[i].box;
    if (x < b[0] || x > b[2] || z < b[1] || z > b[3]) continue;
    const double a = (b[2] - b[0]) * (b[3] - b[1]);
    if (a < area) {
      area = a;
      best = static_cast<int>(i);
    }
  }
  return best;
}

int MapPlanner::slotOf(int region) const {
  const auto it = std::find(chosen.begin(), chosen.end(), region);
  return it == chosen.end() ? -1 : static_cast<int>(std::distance(chosen.begin(), it));
}

std::vector<PlanOverlap> MapPlanner::overlaps() const {
  std::vector<PlanOverlap> out;
  for (size_t a = 0; a < chosen.size(); a++)
    for (size_t b = a + 1; b < chosen.size(); b++) {
      const PlanRegion& ra = regions[static_cast<size_t>(chosen[a])];
      const PlanRegion& rb = regions[static_cast<size_t>(chosen[b])];
      PlanOverlap o;
      o.a = static_cast<int>(a);
      o.b = static_cast<int>(b);
      if (ra.loaded && rb.loaded && !ra.failed && !rb.failed) {
        o.exact = true;
        o.tiles = static_cast<int>(patch::sharedTiles(ra.tiles.toJSON(), rb.tiles.toJSON()).size());
      } else {
        const double w = std::min(ra.box[2], rb.box[2]) - std::max(ra.box[0], rb.box[0]);
        const double h = std::min(ra.box[3], rb.box[3]) - std::max(ra.box[1], rb.box[1]);
        o.tiles = w > 0 && h > 0 ? static_cast<int>(std::floor(w / TILE) * std::floor(h / TILE)) : 0;
      }
      if (o.tiles > 0) out.push_back(o);
    }
  return out;
}

std::vector<std::pair<int, int>> MapPlanner::boxOverlaps() const {
  std::vector<std::pair<int, int>> out;
  for (size_t a = 0; a < regions.size(); a++)
    for (size_t b = a + 1; b < regions.size(); b++) {
      const auto& p = regions[a].box;
      const auto& q = regions[b].box;
      if (std::min(p[2], q[2]) - std::max(p[0], q[0]) >= TILE && std::min(p[3], q[3]) - std::max(p[1], q[1]) >= TILE) out.emplace_back(static_cast<int>(a), static_cast<int>(b));
    }
  return out;
}

std::vector<int> MapPlanner::holders(int ix, int iz) const {
  std::vector<int> out;
  const double cx = gridStart(ix, TILE) + TILE / 2, cz = gridStart(iz, TILE) + TILE / 2;
  for (size_t c = 0; c < chosen.size(); c++) {
    const PlanRegion& r = regions[static_cast<size_t>(chosen[c])];
    const bool has = r.loaded && !r.failed ? r.tiles.has(ix, iz) : (cx >= r.box[0] && cx <= r.box[2] && cz >= r.box[1] && cz <= r.box[3]);
    if (has) out.push_back(static_cast<int>(c));
  }
  return out;
}

int MapPlanner::ownerOf(int ix, int iz) const {
  const std::vector<int> cands = holders(ix, iz);
  if (cands.empty()) return -1;
  if (cands.size() == 1) return cands[0];
  const auto has = [&](int c) { return std::find(cands.begin(), cands.end(), c) != cands.end(); };
  if (const auto it = byHand.find(tileKey(ix, iz)); it != byHand.end() && has(it->second)) return it->second;
  const auto [left, right] = lineSides(*this);
  if (left >= 0) {
    const int s = patch::sideOfLine(line, gridStart(ix, TILE) + TILE / 2, gridStart(iz, TILE) + TILE / 2);
    if (s > 0 && has(left)) return left;
    if (s < 0 && has(right)) return right;
  }
  int o = cands[0];
  for (const int c : cands) {
    const PlanRegion& rc = regions[static_cast<size_t>(chosen[static_cast<size_t>(c)])];
    const PlanRegion& ro = regions[static_cast<size_t>(chosen[static_cast<size_t>(o)])];
    if (keep == "newer" && rc.generated > ro.generated) o = c;
    if (keep == "larger" && rc.tileCount > ro.tileCount) o = c;
  }
  return o;
}

void MapPlanner::tap(double x, double z) {
  if (tool == "line") {
    line.push_back(std::round(x));
    line.push_back(std::round(z));
    return;
  }
  if (tool == "hand") {
    const int ix = gridIndex(x, TILE), iz = gridIndex(z, TILE);
    const std::vector<int> cands = holders(ix, iz);
    if (cands.size() < 2) return;
    // the next region that holds it, after the one that keeps it now
    const int now = ownerOf(ix, iz);
    const auto it = std::find(cands.begin(), cands.end(), now);
    const int next = it == cands.end() || it + 1 == cands.end() ? cands[0] : *(it + 1);
    byHand[tileKey(ix, iz)] = next;
    return;
  }
  const int r = regionAt(x, z);
  if (r >= 0) toggle(r);
}

bool MapPlanner::canCombine() const {
  if (chosen.size() < 2) return false;
  for (const int c : chosen)
    if (!regions[static_cast<size_t>(c)].loaded || regions[static_cast<size_t>(c)].failed) return false;
  return true;
}

bool MapPlanner::canSplit() const { return chosen.size() == 1 && line.size() >= 4; }

patch::MapPlan MapPlanner::combinePlan() const {
  patch::MapPlan p;
  p.op = "combine";
  std::string name, id;
  for (const int c : chosen) {
    const PlanRegion& r = regions[static_cast<size_t>(c)];
    p.inputs.push_back(r.id);
    p.paths.push_back(r.map);
    name += (name.empty() ? "" : " + ") + r.name;
    id += (id.empty() ? "" : "-") + slug(r.id.empty() ? r.name : r.id);
  }
  p.name = name;
  p.id = id;
  p.keep = keep;
  p.byHand = byHand;
  const auto [left, right] = lineSides(*this);
  if (left >= 0) p.lines.push_back(patch::PlanLine{line, left, right});
  return p;
}

patch::MapPlan MapPlanner::splitPlan() const {
  patch::MapPlan p;
  p.op = "split";
  if (chosen.empty()) return p;
  const PlanRegion& r = regions[static_cast<size_t>(chosen[0])];
  p.inputs = {r.id};
  p.paths = {r.map};
  p.name = r.name;
  p.id = slug(r.id.empty() ? r.name : r.id);
  p.lines.push_back(patch::PlanLine{line, 0, 0});
  return p;
}

std::string MapPlanner::fileName(const patch::MapPlan& plan) { return (plan.id.empty() ? std::string("map") : plan.id) + "." + plan.op + ".fsmapplan.json"; }

std::string MapPlanner::command(const patch::MapPlan& plan) {
  return "maptool --plan " + fileName(plan) + " --root map-assets -o map-assets/regions/" + (plan.id.empty() ? std::string("map") : plan.id);
}

}  // namespace fs::ed
