// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/transit.ts @ v1.7.7
#include "render/transit.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "core/geom.h"
#include "core/js.h"
#include "engine/geometries.h"
#include "render/stopmodels.h"
#include "render/stopspot.h"
#include "sim/rail.h"
#include "sim/signals.h"
#include "sim/stopboards.h"
#include "game/clock.h"
#include "sim/traffic.h"
#include "world/stops.h"
#include "world/types.h"
#include "world/world.h"

namespace fs {

namespace {

PolySample tmp;
SurfaceHit hit = newSurfaceHit();

struct EndpointRef {
  int path = -1;
  int end = 0;
};

int endpointId(int path, int end) { return path * 2 + end; }

int findRoot(std::vector<int>& parent, int a) {
  while (parent[static_cast<size_t>(a)] != a) {
    parent[static_cast<size_t>(a)] = parent[static_cast<size_t>(parent[static_cast<size_t>(a)])];
    a = parent[static_cast<size_t>(a)];
  }
  return a;
}

void uniteRoot(std::vector<int>& parent, int a, int b) {
  a = findRoot(parent, a);
  b = findRoot(parent, b);
  if (a != b) parent[static_cast<size_t>(b)] = a;
}

}  // namespace

void smoothRailNetwork(RailNetwork& net, double nearTolerance, double nearDeltaY) {
  const int nPaths = static_cast<int>(net.paths.size());
  if (nPaths <= 0) return;
  // ---- 1. unify heights at declared junction links and near-coincident track ends
  std::vector<int> parent(static_cast<size_t>(nPaths) * 2);
  for (size_t i = 0; i < parent.size(); i++) parent[i] = static_cast<int>(i);
  const auto pathHasGeometry = [&](int path) {
    return path >= 0 && path < nPaths && net.paths[static_cast<size_t>(path)].pts.size() >= 6;
  };
  for (int i = 0; i < nPaths; i++) {
    const RailPath& p = net.paths[static_cast<size_t>(i)];
    if (p.pts.size() < 6) continue;
    for (int end = 0; end < 2; end++) {
      const std::vector<int>& links = end == 0 ? p.a : p.b;
      for (int link : links) {
        const int qi = link >> 1;
        const int qe = link & 1;
        if (pathHasGeometry(qi)) uniteRoot(parent, endpointId(i, end), endpointId(qi, qe));
      }
    }
  }
  struct EndPoint {
    int id;
    double x, y, z;
  };
  std::vector<EndPoint> endpoints;
  endpoints.reserve(static_cast<size_t>(nPaths) * 2);
  const double cell = std::max(0.5, nearTolerance);
  std::unordered_map<int64_t, std::vector<int>> grid;
  const auto cellKey = [](int64_t cx, int64_t cz) { return (cx + (int64_t{1} << 24)) * (int64_t{1} << 27) + (cz + (int64_t{1} << 24)); };
  for (int i = 0; i < nPaths; i++) {
    const RailPath& p = net.paths[static_cast<size_t>(i)];
    const int m = static_cast<int>(p.pts.size() / 3);
    if (m < 2) continue;
    for (int end = 0; end < 2; end++) {
      const size_t j = end == 0 ? 0 : static_cast<size_t>((m - 1) * 3);
      const int id = endpointId(i, end);
      EndPoint ep{id, p.pts[j], p.pts[j + 1], p.pts[j + 2]};
      const int idx = static_cast<int>(endpoints.size());
      endpoints.push_back(ep);
      const int64_t cx = static_cast<int64_t>(std::floor(ep.x / cell));
      const int64_t cz = static_cast<int64_t>(std::floor(ep.z / cell));
      grid[cellKey(cx, cz)].push_back(idx);
    }
  }
  for (size_t a = 0; a < endpoints.size(); a++) {
    const EndPoint& ea = endpoints[a];
    const int64_t cx = static_cast<int64_t>(std::floor(ea.x / cell));
    const int64_t cz = static_cast<int64_t>(std::floor(ea.z / cell));
    for (int64_t dx = -1; dx <= 1; dx++) {
      for (int64_t dz = -1; dz <= 1; dz++) {
        auto it = grid.find(cellKey(cx + dx, cz + dz));
        if (it == grid.end()) continue;
        for (int bIdx : it->second) {
          if (bIdx <= static_cast<int>(a)) continue;
          const EndPoint& eb = endpoints[static_cast<size_t>(bIdx)];
          if (std::hypot(ea.x - eb.x, ea.z - eb.z) <= nearTolerance && std::abs(ea.y - eb.y) <= nearDeltaY)
            uniteRoot(parent, ea.id, eb.id);
        }
      }
    }
  }
  std::unordered_map<int, std::pair<double, int>> means;
  for (const EndPoint& ep : endpoints) {
    const int root = findRoot(parent, ep.id);
    auto& acc = means[root];
    acc.first += ep.y;
    acc.second += 1;
  }
  std::vector<bool> wildPath(static_cast<size_t>(nPaths), false);
  // Paths whose raw profile has an unphysical vertical step (> 12 m between adjacent samples) are left untouched
  // beyond the endpoint unification: smoothing them across the full map would distort real grades elsewhere.
  for (int i = 0; i < nPaths; i++) {
    const RailPath& p = net.paths[static_cast<size_t>(i)];
    const size_t m = p.pts.size() / 3;
    if (m < 3) continue;
    for (size_t k = 1; k < m; k++) {
      if (std::abs(p.pts[k * 3 + 1] - p.pts[(k - 1) * 3 + 1]) > 12.0) {
        wildPath[static_cast<size_t>(i)] = true;
        break;
      }
    }
  }
  // Every joined or near-coincident endpoint is pinned at its unified height so curves cannot drift apart again.
  std::vector<bool> pinnedStart(static_cast<size_t>(nPaths), false);
  std::vector<bool> pinnedEnd(static_cast<size_t>(nPaths), false);
  for (const EndPoint& ep : endpoints) {
    const int root = findRoot(parent, ep.id);
    const double meanY = means[root].first / std::max(1, means[root].second);
    const int pi = ep.id >> 1;
    const int e = ep.id & 1;
    RailPath& p = net.paths[static_cast<size_t>(pi)];
    const size_t m = p.pts.size() / 3;
    p.pts[(e == 0 ? 0 : (m - 1) * 3) + 1] = meanY;
    (e == 0 ? pinnedStart[static_cast<size_t>(pi)] : pinnedEnd[static_cast<size_t>(pi)]) = true;
  }
  // ---- 2. constrained diffusion along each path (pinned seam endpoints), damping vertical kinks
  constexpr int ITERATIONS = 25;
  constexpr double ALPHA = 0.35;
  for (int it = 0; it < ITERATIONS; it++) {
    for (int i = 0; i < nPaths; i++) {
      RailPath& p = net.paths[static_cast<size_t>(i)];
      const size_t m = p.pts.size() / 3;
      if (m < 3 || wildPath[static_cast<size_t>(i)]) continue;
      std::vector<double> next(m);
      for (size_t k = 0; k < m; k++) next[k] = p.pts[k * 3 + 1];
      for (size_t k = 1; k + 1 < m; k++) {
        const double y0 = p.pts[(k - 1) * 3 + 1];
        const double y1 = p.pts[k * 3 + 1];
        const double y2 = p.pts[(k + 1) * 3 + 1];
        next[k] = y1 + ALPHA * 0.5 * (y0 - 2.0 * y1 + y2);
      }
      if (!pinnedStart[static_cast<size_t>(i)]) next[0] = p.pts[1] + ALPHA * 0.5 * (p.pts[4] - p.pts[1]);
      if (!pinnedEnd[static_cast<size_t>(i)]) next[m - 1] = p.pts[(m - 1) * 3 + 1] + ALPHA * 0.5 * (p.pts[(m - 2) * 3 + 1] - p.pts[(m - 1) * 3 + 1]);
      for (size_t k = 0; k < m; k++) p.pts[k * 3 + 1] = next[k];
    }
  }
}

RailSeamStats railSeamStats(const RailNetwork& net, double nearTolerance, double nearDeltaY) {
  RailSeamStats out;
  const int nPaths = static_cast<int>(net.paths.size());
  out.paths = nPaths;
  const auto pathHasGeometry = [&](int path) {
    return path >= 0 && path < nPaths && net.paths[static_cast<size_t>(path)].pts.size() >= 6;
  };
  const auto endPos = [&](int path, int end, int coord) -> double {
    const RailPath& p = net.paths[static_cast<size_t>(path)];
    const size_t m = p.pts.size() / 3;
    return p.pts[(end == 0 ? 0 : (m - 1) * 3) + static_cast<size_t>(coord)];
  };
  const auto endY = [&](int path, int end) { return endPos(path, end, 1); };
  for (int i = 0; i < nPaths; i++) {
    const RailPath& p = net.paths[static_cast<size_t>(i)];
    if (p.pts.size() < 6) continue;
    for (int end = 0; end < 2; end++) {
      for (int link : end == 0 ? p.a : p.b) {
        const int qi = link >> 1;
        const int qe = link & 1;
        if (!pathHasGeometry(qi)) continue;
        out.maxLinkedSeamDelta = std::max(out.maxLinkedSeamDelta, std::abs(endY(i, end) - endY(qi, qe)));
        out.linkedSeams++;
      }
    }
  }
  out.maxSeamDelta = out.maxLinkedSeamDelta;
  struct EndPoint {
    int path, end;
    double x, y, z;
  };
  std::vector<EndPoint> endpoints;
  const double cell = std::max(0.5, nearTolerance);
  std::unordered_map<int64_t, std::vector<int>> grid;
  const auto cellKey = [](int64_t cx, int64_t cz) { return (cx + (int64_t{1} << 24)) * (int64_t{1} << 27) + (cz + (int64_t{1} << 24)); };
  for (int i = 0; i < nPaths; i++) {
    const RailPath& p = net.paths[static_cast<size_t>(i)];
    if (p.pts.size() < 6) continue;
    for (int end = 0; end < 2; end++) {
      EndPoint ep{i, end, endPos(i, end, 0), endPos(i, end, 1), endPos(i, end, 2)};
      const int idx = static_cast<int>(endpoints.size());
      endpoints.push_back(ep);
      grid[cellKey(static_cast<int64_t>(std::floor(ep.x / cell)), static_cast<int64_t>(std::floor(ep.z / cell)))].push_back(idx);
    }
  }
  for (size_t a = 0; a < endpoints.size(); a++) {
    const EndPoint& ea = endpoints[a];
    const int64_t cx = static_cast<int64_t>(std::floor(ea.x / cell));
    const int64_t cz = static_cast<int64_t>(std::floor(ea.z / cell));
    for (int64_t dx = -1; dx <= 1; dx++) {
      for (int64_t dz = -1; dz <= 1; dz++) {
        auto it = grid.find(cellKey(cx + dx, cz + dz));
        if (it == grid.end()) continue;
        for (int bIdx : it->second) {
          if (bIdx <= static_cast<int>(a)) continue;
          const EndPoint& eb = endpoints[static_cast<size_t>(bIdx)];
          if (ea.path == eb.path) continue;
          if (std::hypot(ea.x - eb.x, ea.z - eb.z) <= nearTolerance && std::abs(ea.y - eb.y) <= nearDeltaY) {
            out.maxNearSeamDelta = std::max(out.maxNearSeamDelta, std::abs(ea.y - eb.y));
            out.nearSeams++;
          }
        }
      }
    }
  }
  out.maxSeamDelta = std::max(out.maxLinkedSeamDelta, out.maxNearSeamDelta);
  for (int i = 0; i < nPaths; i++) {
    const RailPath& p = net.paths[static_cast<size_t>(i)];
    const size_t m = p.pts.size() / 3;
    if (m < 2) continue;
    double prevGrade = 0.0;
    bool hasPrev = false;
    for (size_t k = 1; k < m; k++) {
      const double dy = p.pts[k * 3 + 1] - p.pts[(k - 1) * 3 + 1];
      const double ds = std::hypot(p.pts[k * 3] - p.pts[(k - 1) * 3], p.pts[k * 3 + 2] - p.pts[(k - 1) * 3 + 2]);
      out.maxVertexStep = std::max(out.maxVertexStep, std::abs(dy));
      const double grade = dy / std::max(ds, 0.05);
      if (hasPrev) out.maxGradeJump = std::max(out.maxGradeJump, std::abs(grade - prevGrade));
      prevGrade = grade;
      hasPrev = true;
    }
  }
  return out;
}

double clampBusStopOffset(const Edge& edge, double lateralOffset) {
  const double limit = std::max(0.0, edge.width * 0.5 - 0.15);
  return std::clamp(lateralOffset, -limit, limit);
}

bool busStopOnAsphalt(World& world, double x, double z, double yRef, const std::function<bool(double, double)>& clearedBay,
                      const std::function<bool(double, double)>& insideCustomGround) {
  if (clearedBay && clearedBay(x, z)) return true;
  if (insideCustomGround && insideCustomGround(x, z)) return false;
  SurfaceHit sh = newSurfaceHit();
  return world.surfaceAt(x, z, yRef, sh) && sh.zone == 0;
}

TransitScene::TransitScene(World& world_, std::function<double(double, double, double)> ground_) : world(world_), ground(std::move(ground_)) {
  now = [] { return serviceTime(gameNow()); };
  group->name = "public transport";
  group->add(people.group);
}

TransitScene::~TransitScene() {
  for (auto& [id, v] : places) dropPlace(v);
  for (auto& [i, t] : tracks) dropTrack(t);
  if (mergedWire_) {
    group->remove(mergedWire_);
    if (mergedWire_->geometry) mergedWire_->geometry->dispose();
    mergedWire_.reset();
  }
  if (mergedMasts_) {
    group->remove(mergedMasts_);
    mergedMasts_->dispose();
    mergedMasts_.reset();
  }
}

void TransitScene::setStops(const Stops* s) {
  stops = s;
  rebuildStops();
}

void TransitScene::rebuildStops() {
  for (auto& [id, v] : places) dropPlace(v);
  places.clear();
  placeIds_.clear();
  // Drop any poses left by the previous stops so no stale seated/standing person lingers
  // until the next update() rebuilds the stops (e.g. right after landmark stopMasks activate).
  poses.clear();
  people.update(poses, 0);
  scanDirty_ = true;
}

void TransitScene::onTile(double cx, double cz, double size) {
  const double half = size * 0.5 + 45.0;
  bool dropped = false;
  for (auto it = places.begin(); it != places.end();) {
    const StopPlace* p = it->second.place;
    if (p && std::abs(p->x - cx) <= half && std::abs(p->z - cz) <= half) {
      placeIds_.erase(it->first);
      dropPlace(it->second);
      it = places.erase(it);
      dropped = true;
    } else {
      ++it;
    }
  }
  if (dropped) {
    poses.clear();
    people.update(poses, 0);
  }
  scanDirty_ = true;
}

void TransitScene::refreshStops() { rebuildStops(); }

void TransitScene::setTimetable(const Timetable* tt) {
  if (tt == timetable) return;
  timetable = tt;
  for (auto& [id, v] : places) dropPlace(v);
  places.clear();
  placeIds_.clear();
  poses.clear();
  people.update(poses, 0);
  scanDirty_ = true;
}

void TransitScene::setRail(const RailTraffic* r) {
  if (r == rail) return;
  rail = r;
  // the rectangle round each piece (to see quickly which are near)
  boxes.clear();
  if (rail)
    for (const RailPath& p : rail->net.paths) {
      double x0 = INFINITY;
      double z0 = INFINITY;
      double x1 = -INFINITY;
      double z1 = -INFINITY;
      for (size_t k = 0; k < p.pts.size(); k += 3) {
        x0 = std::min(x0, p.pts[k]);
        x1 = std::max(x1, p.pts[k]);
        z0 = std::min(z0, p.pts[k + 2]);
        z1 = std::max(z1, p.pts[k + 2]);
      }
      boxes.push_back({x0, z0, x1, z1});
    }
  for (auto& [i, t] : tracks) dropTrack(t);
  tracks.clear();
  trackIds_.clear();
  tracksDirty_ = true;
  scanDirty_ = true;
}

void TransitScene::update(double x, double z, double time, double dt, const SignalSystem& signals, const std::vector<const TrafficCar*>& buses) {
  if (!group->visible) return;
  // Pass viewer position to stop passengers so distant stops (>58 m) never spawn full 3D articulated human rigs.
  people.setViewPos(x, z);
  int budget = 1;
  // the departure displays: those near enough to be read awake, counting down
  updateBoards(x, z, time);
  const double sdx = x - lastScanX_;
  const double sdz = z - lastScanZ_;
  const bool rescan = scanDirty_ || (sdx * sdx + sdz * sdz > 64.0);
  bool stillPending = false;
  // ---- the stops
  if (stops && rescan) {
    std::unordered_set<int> want;
    for (const StopPlace* p : stops->near(x, z, radius, near)) {
      if (std::hypot(p->x - x, p->z - z) > radius) continue;
      want.insert(p->id);
      if (!placeIds_.contains(p->id)) {
        // Require the terrain tile under the stop and its poles to be loaded before building so
        // shelters, poles and waiting people never fall back to road-only elevation and float.
        bool ready = (!terrainReady || terrainReady(p->x, p->z)) && std::isfinite(ground(p->x, p->z, 400));
        if (ready && terrainReady) {
          for (const StopPole& pole : p->poles) {
            if (!terrainReady(pole.x, pole.z)) {
              ready = false;
              break;
            }
          }
        }
        if (budget > 0 && ready) {
          places.emplace_back(p->id, buildPlace(*p, time));
          placeIds_.insert(p->id);
          budget--;
        } else {
          stillPending = true;
        }
      }
    }
    for (auto it = places.begin(); it != places.end();) {
      if (want.contains(it->first)) {
        ++it;
        continue;
      }
      placeIds_.erase(it->first);
      dropPlace(it->second);
      it = places.erase(it);
    }
  }
  // ---- the tracks: the overhead line and its masts, the tram signals
  if (rail && !rail->net.paths.empty()) {
    bool tracksPending = false;
    if (rescan) {
      int trackBudget = 16;
      std::unordered_set<int> want;
      const std::vector<RailPath>& list = rail->net.paths;
      for (size_t i = 0; i < list.size(); i++) {
        const RailPath& p = list[i];
        if (p.kind == RAIL_TRAIN) continue;
        // (near: its rectangle within reach)
        if (i >= boxes.size()) continue;
        const std::array<double, 4>& b = boxes[i];
        if (x < b[0] - trackRadius || x > b[2] + trackRadius || z < b[1] - trackRadius || z > b[3] + trackRadius) continue;
        const int id = static_cast<int>(i);
        want.insert(id);
        if (!trackIds_.contains(id)) {
          if (trackBudget > 0) {
            tracks.emplace_back(id, buildTrack(id));
            trackIds_.insert(id);
            tracksDirty_ = true;
            trackBudget--;
          } else {
            tracksPending = true;
            stillPending = true;
          }
        }
      }
      for (auto it = tracks.begin(); it != tracks.end();) {
        if (want.contains(it->first)) {
          ++it;
          continue;
        }
        trackIds_.erase(it->first);
        dropTrack(it->second);
        it = tracks.erase(it);
        tracksDirty_ = true;
      }
    }
    if (tracksDirty_ && (!tracksPending || ++tracksDirtyFrames_ >= 8)) rebuildMergedTracks(x, z);
    // the tram signals: what the light of the trams' approach shows
    for (auto& [ti, t] : tracks) {
      for (const TrackView::Signal& s : t.signals) {
        const int st = signals.get(s.sc, s.group);
        const TramAspect a = st == SIG_FLASH ? TramAspect::Dark : st == SIG_GREEN ? TramAspect::F1 : st == SIG_AMBER || st == SIG_RED_AMBER ? TramAspect::F4 : TramAspect::F0;
        if (s.head->aspect() != a) s.head->set(a);
      }
      // the switch signals: the way the switch is set for the tram that comes up to it (straight on while none does)
      for (const TrackView::Switch& w : t.switches) {
        int turn = 0;
        for (const std::unique_ptr<RailVehicle>& v : rail->vehicles) {
          if (v->path != w.path || v->dir != w.dir) continue;
          const RailPath& p = rail->net.paths[static_cast<size_t>(w.path)];
          const double left = w.dir > 0 ? p.len - v->s : v->s;
          if (left > 150) continue;
          const std::optional<PathDir> next = !v->plan.empty() ? std::optional<PathDir>(v->plan[0]) : rail->lineNext(*v, w.path, w.dir);
          const TrackView::Way* way = nullptr;
          if (next)
            for (const TrackView::Way& x : w.ways)
              if (x.path == next->path && x.dir == next->dir) {
                way = &x;
                break;
              }
          turn = way ? way->turn : 0;
          break;
        }
        const SwitchAspect a = turn > 0 ? SwitchAspect::W3 : turn < 0 ? SwitchAspect::W2 : SwitchAspect::W1;
        if (w.head->aspect() != a) w.head->set(a);
      }
    }
  } else if (tracksDirty_) {
    rebuildMergedTracks(x, z);
  }
  if (rescan) {
    lastScanX_ = x;
    lastScanZ_ = z;
    scanDirty_ = stillPending;
  }
  // ---- the people
  movePeople(time, dt, buses);
}

void TransitScene::setPrimitive(bool on) {
  if (on == primitive_) return;
  primitive_ = on;
  radius = on ? 160.0 : 320.0;
  trackRadius = on ? 220.0 : 420.0;
  for (auto& [id, p] : places) dropPlace(p);
  places.clear();
  placeIds_.clear();
  poses.clear();
  people.update(poses, 0);
  scanDirty_ = true;
}

namespace {

/** The real lines calling at a stop (sorted unique refs, e.g. "2", "5", "51"), for the printed timetable case. */
std::vector<std::string> servingLineRefs(const Timetable* tt, const StopPlace& place) {
  std::vector<std::string> refs;
  if (!tt) return refs;
  const BoardPlace bp{place.id, place.name, place.town, place.x, place.z, true};
  if (!servedAt(*tt, bp)) return refs;
  std::vector<StopCall> calls;
  if (!tt->placeCalls.empty()) {
    auto it = tt->placeCalls.find(place.id);
    if (it != tt->placeCalls.end()) calls = it->second;
  }
  if (calls.empty()) {
    auto it = tt->calls.find(place.name);
    if (it != tt->calls.end())
      for (const StopCall& c : it->second) {
        if (!c.pattern || c.k < 0 || c.k >= static_cast<int>(c.pattern->places.size())) continue;
        const int pl = c.pattern->places[static_cast<size_t>(c.k)];
        if (pl >= 0 && !sameStopPlace(*tt, pl, place.id, place.name, place.town, place.x, place.z, true)) continue;
        calls.push_back(c);
      }
  }
  for (const StopCall& c : calls) {
    if (!c.pattern || !c.pattern->line) continue;
    const std::string& ref = c.pattern->line->ref;
    if (!ref.empty() && std::find(refs.begin(), refs.end(), ref) == refs.end()) refs.push_back(ref);
  }
  std::sort(refs.begin(), refs.end());
  return refs;
}

}  // namespace

TransitScene::PlaceView TransitScene::buildPlace(const StopPlace& place, double time) {
  PlaceView view;
  view.place = &place;
  view.root = make<Group>();
  view.root->name = "stop " + place.name;
  view.nextArrival = time + 10;
  if (primitive_) {
    // 3.0.0 primitive preset: one minimal yellow/green stop post per pole, zero shelters or canvas boards
    static MaterialPtr postMat = lambert({.color = Color(0x555a60)});
    static MaterialPtr signMat = lambert({.color = Color(0xe8c420)});
    static GeometryPtr postGeo = boxGeometry(0.10, 2.3, 0.10);
    static GeometryPtr signGeo = boxGeometry(0.42, 0.42, 0.08);
    for (const StopPole& pole : place.poles) {
      const double y = ground(pole.x, pole.z, 400);
      if (!std::isfinite(y)) continue;
      const StopSpot spot = stopSpot(world, pole.x, pole.z, y, pole.flags);
      if (skipStopFurniture && (skipStopFurniture(pole.x, pole.z) || skipStopFurniture(spot.x, spot.z))) continue;
      const double yaw = spot.edge ? spot.yaw : faceRoad(pole.x, pole.z);
      auto g = make<Group>();
      auto post = make<Mesh>(postGeo, postMat);
      post->position.set(0, 1.15, 0);
      auto head = make<Mesh>(signGeo, signMat);
      head->position.set(0, 2.45, 0);
      g->add(post);
      g->add(head);
      g->position.set(spot.x, groundOr(spot.x, spot.z, y + 2, y), spot.z);
      g->rotation.y = yaw;
      view.root->add(g);
    }
    group->add(view.root);
    return view;
  }
  const bool tram = (place.kind & STOP_FLAG_TRAM) != 0;
  // (does a tram or bus of the timetables call here? then it gets departure displays)
  const bool served = timetable != nullptr && servedAt(*timetable, BoardPlace{place.id, place.name, place.town, place.x, place.z, true});
  const std::shared_ptr<Group> statics = make<Group>();
  for (const StopPole& pole : place.poles) {
    const double y = ground(pole.x, pole.z, 400);
    if (!std::isfinite(y)) continue;
    // beside the carriageway, on the side the bus stops at, facing the road: behind the kerb, the parked cars
    // and the cycle track – wherever the pole was mapped, on the road's centre line or between two carriageways too (stopspot.ts)
    const StopSpot spot = stopSpot(world, pole.x, pole.z, y, pole.flags);
    const double yaw = spot.edge ? spot.yaw : faceRoad(pole.x, pole.z);
    const double fx = -std::sin(yaw);
    const double fz = -std::cos(yaw);
    // along the kerb: to the right of the way it faces
    const double ax = std::cos(yaw);
    const double az = -std::sin(yaw);
    const auto at0 = [&](double along, double back) -> std::array<double, 2> { return {spot.x + ax * along - fx * back, spot.z + az * along - fz * back}; };
    // (where a junction's corner or another road reaches it: shelter, bench, board and the waiting people go back until none of it stands in the way)
    const auto onCarriageway = [&](double px, double pz) { return inTheWay(world, px, pz, y + 2); };
    double extra = 0;
    for (double sh = 0; sh <= 8; sh += 0.5) {
      bool clear = true;
      for (const double along : {-2.6, -0.9, 0.0, 2.6, 4.6}) {
        for (const double back : {0.4, 1.6, 2.8}) {
          const auto [px, pz] = at0(along, back + sh);
          if (onCarriageway(px, pz)) clear = false;
        }
      }
      if (clear) {
        extra = sh;
        break;
      }
    }
    const auto at = [&](double along, double back) { return at0(along, back + extra); };
    const auto put = [&](const ObjectPtr& o, double along, double back, double turn = 0) {
      const auto [px, pz] = at(along, back);
      o->position.set(px, groundOr(px, pz, y + 2, y), pz);
      o->rotation.y = yaw + turn;
      statics->add(o);
      view.placed.emplace_back(o->name, std::array<double, 3>{o->position.x, o->position.y, o->position.z});
    };
    const StopKind kind = pole.flags & STOP_FLAG_TRAM ? (pole.flags & STOP_FLAG_BUS ? StopKind::Both : StopKind::Tram) : StopKind::Bus;
    const bool customHub = skipStopFurniture && (skipStopFurniture(pole.x, pole.z) || skipStopFurniture(spot.x, spot.z));
    if (!customHub) {
      // (the tiles already show the sign of a stop mapped on the road itself)
      if (!(pole.flags & STOP_FLAG_ON_ROAD)) {
        const std::shared_ptr<Group> sign = stopSign(kind, place.name, servingLineRefs(timetable, place));
        const auto [sx, sz] = spot.moved || extra > 0 ? at(0, 0) : std::array<double, 2>{pole.x, pole.z};
        sign->position.set(sx, groundOr(sx, sz, y + 2, y), sz);
        sign->rotation.y = yaw;
        view.root->add(sign);
        view.signs.push_back(sign);
        view.placed.emplace_back(sign->name, std::array<double, 3>{sign->position.x, sign->position.y, sign->position.z});
      }
      if (pole.flags & STOP_FLAG_SHELTER) {
        const double w = 3.6;
        const auto [px, pz] = at(2.6, 1.6);
        const double yc = groundOr(px, pz, y + 2, y);
        // Anchor horizontal shelter to the lower ground contact across its footprint so downhill legs never hover on slopes.
        const auto [lx, lz] = at(2.6 - w * 0.45, 1.6);
        const auto [rx, rz] = at(2.6 + w * 0.45, 1.6);
        const auto [bx, bz] = at(2.6, 2.3);
        const double yMin = std::min({yc, groundOr(lx, lz, y + 2, yc), groundOr(rx, rz, y + 2, yc), groundOr(bx, bz, y + 2, yc)});
        const double shelterY = std::max(yc - 0.35, yMin);
        auto sh = shelter(w);
        sh->position.set(px, shelterY, pz);
        sh->rotation.y = yaw;
        statics->add(sh);
        view.placed.emplace_back(sh->name, std::array<double, 3>{sh->position.x, sh->position.y, sh->position.z});
        for (const auto& [sx, sz] : shelterSeats(w)) {
          const auto [spx, spz] = at(2.6 + sx, 1.6 + sz);
          view.seats.push_back(Spot{spx, spz, yaw, shelterY});
        }
      } else if (pole.flags & STOP_FLAG_BENCH) {
        const auto [bpx, bpz] = at(-1.8, 1.4);
        const double benchY = groundOr(bpx, bpz, y + 2, y);
        put(bench(), -1.8, 1.4);
        for (const auto& [sx, sz] : benchSeats()) {
          const auto [spx, spz] = at(-1.8 + sx, 1.4 + sz);
          view.seats.push_back(Spot{spx, spz, yaw, benchY});
        }
      }
      if (pole.flags & STOP_FLAG_BIN) put(bin(), 0.9, 0.5);
      // --- 2.6 lane n --- (tactile paving along the kerb where the doors open; the stop's own lamp behind those waiting)
      if (pole.flags & STOP_FLAG_TACTILE) put(tactilePaving(), 1.2, 0.3);
      if (pole.flags & STOP_FLAG_LIT) put(stopLamp(), -2.7, 1.9);
      // --- lane n: end ---
    }
    {
      // the departure display: a board where the map has one, at a shelter and at the trams' stops, a small one at a simple pole (stopboards.ts) – asleep until the camera comes near
      // Inside a custom GLB stop hub / custom shelter (skipStopFurniture / stopMasks) the landmark owns the
      // shelter, bench and board: never stand a native DFI pole through the custom bench.
      const DisplaySize display = customHub ? std::string() : displayAt(pole.flags, place.kind, served);
      if (!display.empty()) {
        // Set back 1.15 m from the kerb (clear of bus mirrors, aligned with shelter/bench) and orient screens
        // along the pavement (yaw + pi/2) like German KVG/NVV DFI masts so approaching passengers read them head-on.
        const auto [px, pz] = at(-0.9, 1.15);
        // (a landmark's hub takes the shelter, the sign and the platform – not the display: a hub's model has only a
        //  painted board, and the departures are the timetable's, now)
        const bool skipBoard = false;
        const bool dupBoard = std::any_of(view.boards.begin(), view.boards.end(),
                                          [&](const std::unique_ptr<DepartureBoard>& eb) { return std::hypot(eb->group->position.x - px, eb->group->position.z - pz) < 12.0; });
        if (!skipBoard && !dupBoard) {
          auto b = std::make_unique<DepartureBoard>(true, display == "board" ? BoardSize::Board : BoardSize::Small, false);
          b->group->position.set(px, groundOr(px, pz, y + 2, y), pz);
          b->group->rotation.y = yaw + PI_ * 0.5;
          view.root->add(b->group);
          view.placed.emplace_back(b->group->name, std::array<double, 3>{b->group->position.x, b->group->position.y, b->group->position.z});
          view.boards.push_back(std::move(b));
        }
      }
    }
    // Waiting spots along the kerb. Inside a masked custom hub / custom shelter zone the landmark owns
    // the bench and pavement: filter out spots that fall on a masked bus bay / carriageway and keep
    // only clear pavement spots (clamped to the kerb spot if all would be filtered), so people never
    // wait in the road but the stop stays usable.
    const auto clearPavement = [&](double px, double pz) {
      SurfaceHit sh = newSurfaceHit();
      if (!world.surfaceAt(px, pz, y + 2, sh)) return true;
      if (sh.zone == 0) return false;
      if (sh.zone != 1 || !sh.edge) return true;
      return std::abs(sh.off) >= clearOf(*sh.edge, sh.off >= 0 ? 1 : -1) - 0.05;
    };
    for (int k = -2; k <= 2; k++) {
      const auto [px, pz] = at(k * 1.1, 1.2 + (k & 1) * 0.5);
      if (customHub && !clearPavement(px, pz)) continue;
      view.spots.push_back(Spot{px, pz, yaw, groundOr(px, pz, y + 2, y)});
    }
    if (customHub && view.spots.empty()) {
      for (double back : {1.2, 0.8, 0.4, 2.0, 2.8}) {
        const auto [px, pz] = at(0.0, back);
        if (!clearPavement(px, pz)) continue;
        view.spots.push_back(Spot{px, pz, yaw, groundOr(px, pz, y + 2, y)});
        break;
      }
    }
  }
  // platforms drawn on the map
  for (const StopPlatform& pf : place.platforms) {
    if (pf.area || pf.pts.size() < 4) continue;
    std::vector<std::array<double, 3>> pts;
    for (size_t i = 0; i < pf.pts.size(); i += 2) pts.push_back({pf.pts[i], ground(pf.pts[i], pf.pts[i + 1], 400), pf.pts[i + 1]});
    if (std::any_of(pts.begin(), pts.end(), [](const std::array<double, 3>& p) { return !std::isfinite(p[1]); })) continue;
    // its edge is on the side of the track or road: towards the nearest carriageway from its middle
    const size_t half = pts.size() / 2;
    const std::array<double, 3>& mid = pts[half];
    const std::array<double, 3>& nxt = pts[std::min(pts.size() - 1, half + 1)];
    const std::array<double, 3>& prv = pts[half > 0 ? half - 1 : 0];
    const double dx = nxt[0] - prv[0];
    const double dz = nxt[2] - prv[2];
    const double yaw = faceRoad(mid[0], mid[2]);
    // (right of the line's direction is (−dz, dx) … in the world frame (x east, z south): (−dz, dx) points right)
    const int side = -std::sin(yaw) * -dz + -std::cos(yaw) * dx > 0 ? 1 : -1;
    const double width = pf.width > 0.8 ? std::min(pf.width, 5.0) : tram ? 2.6 : 2;
    const bool customPlat = skipStopFurniture && skipStopFurniture(mid[0], mid[2]);
    if (!customPlat) {
      const std::shared_ptr<Mesh> m = platform(pts, width, tram ? 0.24 : 0.16, side);
      statics->add(m);
      view.placed.emplace_back(m->name, std::array<double, 3>{mid[0], mid[1], mid[2]});
    }
    for (size_t i = 1; i < pts.size(); i += 2) {
      if (customPlat) {
        SurfaceHit sh = newSurfaceHit();
        if (world.surfaceAt(pts[i][0], pts[i][2], pts[i][1] + 2, sh) && sh.zone == 0) continue;
      }
      view.spots.push_back(Spot{pts[i][0], pts[i][2], yaw});
    }
  }
  // the tram's stops: the board where its front stops, and a platform beside the track where the map draws none
  if (tram && rail) addTramStops(view, *statics, served);
  if (!statics->children.empty()) view.root->add(mergeStatic(*statics));
  group->add(view.root);
  // the people already there
  const int n = static_cast<int>(std::floor(hash01(static_cast<double>(place.id) * 7919 + std::floor(time / 600)) * (tram ? 7 : 4)));
  for (int i = 0; i < n; i++) arrive(view, i, time, true);
  return view;
}

void TransitScene::addTramStops(PlaceView& view, Group& statics, bool served) {
  if (!rail) return;
  const StopPlace& place = *view.place;
  const RailNetwork& net = rail->net;
  RailSample smp;
  const bool hasPlatform = std::any_of(place.platforms.begin(), place.platforms.end(), [](const StopPlatform& p) { return !p.area; });
  std::unordered_set<std::string> seen;
  for (int i = 0; i < 8; i++) {
    const std::vector<double>& list = net.near(place.x + (i % 3) * 60 - 60, place.z + std::floor(i / 3.0) * 60 - 60);
    for (size_t k = 0; k < list.size(); k += 2) {
      const int path = static_cast<int>(list[k]);
      const RailPath& p = net.paths[static_cast<size_t>(path)];
      for (size_t si = 0; si < p.stops.size(); si++) {
        const double mark = p.stops[si];
        const std::string key = std::to_string(path) + ":" + jsStr(mark);
        if (p.stopNames[si] != place.name || seen.contains(key)) continue;
        seen.insert(key);
        net.sample(path, mark, smp);
        if (std::hypot(smp.x - place.x, smp.z - place.z) > 250) continue;
        // which way the trams run here (as the piece is drawn, or against it), and the side of the platform
        const int dir = p.way != 0 ? p.way : 1;
        const int side = p.stopSides[si] != 0 ? p.stopSides[si] * dir : 1;
        // right of the way of travel: (−tz, tx)·dir
        const double rx = -smp.tz * dir;
        const double rz = smp.tx * dir;
        const bool customTram = skipStopFurniture && skipStopFurniture(smp.x, smp.z);
        // (a landmark's hub has its own Sh 7 and platform – the departure display stays the stop's: it is live)
        if (customTram && served) addTramBoard(view, path, mark, dir, side);
        if (!customTram) {
          const std::shared_ptr<Group> board = stopBoard();
          board->position.set(smp.x + rx * side * 1.85, smp.y - 0.1, smp.z + rz * side * 1.85);
          board->rotation.y = std::atan2(smp.tx * dir, smp.tz * dir);
          statics.add(board);
          view.placed.emplace_back(board->name, std::array<double, 3>{board->position.x, board->position.y, board->position.z});
          if (served) addTramBoard(view, path, mark, dir, side);
        }
        if (hasPlatform) continue;
        // a platform along the 32 m behind the mark – not where the track runs in the road (people get on from the pavement there)
        std::vector<std::array<double, 3>> pts;
        int onRoad = 0;
        for (double d = -30; d <= 2; d += 4) {
          net.sample(path, std::max(0.0, std::min(p.len, mark + d * dir)), smp);
          const double ox = smp.x + -smp.tz * dir * side * 2.75;
          const double oz = smp.z + smp.tx * dir * side * 2.75;
          if (world.surfaceAt(ox, oz, smp.y + 2, hit) && hit.zone == 0) onRoad++;
          pts.push_back({ox, smp.y - 0.1, oz});
        }
        if (onRoad > 1 || pts.size() < 3) continue;
        // (the points run the way the trams do; a platform on their right has its edge – the track – on its left)
        if (!customTram) {
          const std::shared_ptr<Mesh> pm = platform(pts, 2.5, 0.24, side > 0 ? -1 : 1);
          statics.add(pm);
          view.placed.emplace_back(pm->name, pts[pts.size() / 2]);
        }
        if (!customTram)
          for (size_t q = 1; q < pts.size(); q += 2)
            view.spots.push_back(Spot{pts[q][0] - -smp.tz * dir * side * 0.6, pts[q][2] - smp.tx * dir * side * 0.6, std::atan2(-smp.tz * dir * side, smp.tx * dir * side)});
      }
    }
  }
}

double TransitScene::groundOr(double x, double z, double yRef, double orY) const {
  const double y = ground(x, z, yRef);
  return std::isfinite(y) ? y : orY;
}

double TransitScene::faceRoad(double x, double z) const {
  if (world.nearestRoad(x, z, 40, 0, hit) && hit.edge) {
    samplePolyline(hit.edge->pl, hit.s, tmp);
    const double dx = tmp.x - x;
    const double dz = tmp.z - z;
    if (std::hypot(dx, dz) > 0.3) return std::atan2(-dx, -dz);
  }
  return 0;
}

void TransitScene::addTramBoard(PlaceView& view, int path, double mark, int dir, int side) {
  if (!rail) return;
  const RailPath& p = rail->net.paths[static_cast<size_t>(path)];
  RailSample smp;
  rail->net.sample(path, std::max(0.0, std::min(p.len, mark - 14 * dir)), smp);
  const double rx = -smp.tz * dir * side;
  const double rz = smp.tx * dir * side;
  // Place near the rear edge of the tram platform (3.55 m) instead of blocking the middle of the 2.5 m walkway,
  // and skip if a pole board already covers this platform (inside a landmark's hub too: its model's board is painted).
  for (const double off : {3.55, 4.8}) {
    const double x = smp.x + rx * off;
    const double z = smp.z + rz * off;
    if (world.surfaceAt(x, z, smp.y + 2, hit) && hit.zone == 0) continue;
    if (inTheWay(world, x, z, smp.y + 2)) continue;
    const bool dupBoard = std::any_of(view.boards.begin(), view.boards.end(),
                                      [&](const std::unique_ptr<DepartureBoard>& eb) { return std::hypot(eb->group->position.x - x, eb->group->position.z - z) < 22.0; });
    if (dupBoard) return;
    auto b = std::make_unique<DepartureBoard>(true, BoardSize::Board, false);
    b->group->position.set(x, groundOr(x, z, smp.y + 2, smp.y - 0.1), z);
    b->group->rotation.y = std::atan2(smp.tx * dir, smp.tz * dir);
    view.root->add(b->group);
    view.placed.emplace_back(b->group->name, std::array<double, 3>{b->group->position.x, b->group->position.y, b->group->position.z});
    view.boards.push_back(std::move(b));
    return;
  }
}

std::optional<std::array<double, 2>> TransitScene::boardNear(double x, double z, double r) {
  std::optional<std::array<double, 2>> best;
  double bd = r;
  for (auto& [id, view] : places) {
    for (const std::unique_ptr<DepartureBoard>& b : view.boards) {
      Vector3 p;
      b->group->getWorldPosition(p);
      const double d = std::hypot(p.x - x, p.z - z);
      if (d < bd) {
        bd = d;
        best = std::array<double, 2>{p.x, p.z};
      }
    }
  }
  return best;
}

void TransitScene::updateBoards(double x, double z, double time) {
  const ServiceTime at = now();
  const double minute = std::floor(at.s / 60);
  const bool refresh = time - boardsAt > 20 || time < boardsAt || minute != boardMinute;
  if (refresh) {
    boardsAt = time;
    boardMinute = minute;
  }
  // [2.2.3 issue #6 item 1] (the trips of the vehicles under way: asked once for all the displays refreshed now)
  std::optional<std::vector<LiveTrip>> live;
  for (auto& [id, v] : places) {
    std::optional<std::vector<DepartureRow>> rows;
    for (const std::unique_ptr<DepartureBoard>& b : v.boards) {
      const bool isNear = std::hypot(b->group->position.x - x, b->group->position.z - z) < (b->size == BoardSize::Board ? 130 : 80);
      if (!isNear) {
        if (b->awake()) b->wake(false);
        continue;
      }
      if (b->awake() && !refresh) continue;
      if (!live) live = liveTrips ? liveTrips() : std::vector<LiveTrip>{};
      if (!rows) rows = departures(*v.place, time, at, *live);
      // (what it shows is given before it wakes: drawn once)
      b->set(*rows, clockText(at.s));
      b->wake(true);
    }
  }
}

std::vector<DepartureRow> TransitScene::departures(const StopPlace& place, double time, const ServiceTime& at, const std::vector<LiveTrip>& live) {
  (void)time;
  if (!timetable) return {};
  std::vector<DepartureRow> out;
  // [2.2.3 issue #6 item 1] the trams and buses of the game as they really run, the timetable's other trips as it has them.
  // The stop is always asked about by place id plus name/town/coordinates: a same-name stop in another town
  // (e.g. Vellmar Stadtmitte vs Baunatal Stadtmitte) never leaks onto this display.
  if (const std::optional<std::vector<BoardRow>> got =
          liveBoardRows(*timetable, BoardPlace{place.id, place.name, place.town, place.x, place.z, true}, at, live))
    for (const BoardRow& r : *got) {
      DepartureRow d{r.line, r.destination, static_cast<double>(r.minutes), r.at.empty() ? std::nullopt : std::optional<std::string>(r.at)};
      d.late = r.late;
      out.push_back(std::move(d));
    }
  return out;
}

void TransitScene::dropPlace(PlaceView& v) {
  for (const ObjectPtr& s : v.signs) releaseModel(*s);
  for (const std::unique_ptr<DepartureBoard>& b : v.boards) b->dispose();
  // (the geometries that are the stop's own go with it: they are held by nothing else)
  group->remove(v.root);
}

TransitScene::TrackView TransitScene::buildTrack(int i) {
  const RailPath& p = rail->net.paths[static_cast<size_t>(i)];
  TrackView view;
  view.root = make<Group>();
  view.root->name = "track " + std::to_string(i);
  const size_t n = p.pts.size() / 3;
  // a wire where the map says so – and on the tracks of the trams where it does not say (they all have one)
  // Batched across all active tracks into one merged LineSegments + one merged catenary-mast mesh.
  const bool wired = p.wire == 1 || (p.wire == -1 && p.kind == RAIL_TRAM);
  if (wired && n >= 2) {
    view.wired = true;
    view.wireMessenger = n < 60;
    view.wirePts.resize(n * 3);
    for (size_t k = 0; k < n; k++) {
      view.wirePts[k * 3] = static_cast<float>(p.pts[k * 3]);
      view.wirePts[k * 3 + 1] = static_cast<float>(p.pts[k * 3 + 1] + CONTACT_WIRE_HEIGHT);
      view.wirePts[k * 3 + 2] = static_cast<float>(p.pts[k * 3 + 2]);
    }
    // masts every 35 m on the right of the piece's direction – not in the road (there the wire hangs from span wires)
    RailSample smp;
    for (double s = 12 + (i % 7) * 3; s < p.len - 6; s += 35) {
      rail->net.sample(i, s, smp);
      const double mx = smp.x - smp.tz * 2.6;
      const double mz = smp.z + smp.tx * 2.6;
      if (world.surfaceAt(mx, mz, smp.y + 2, hit) && hit.zone == 0) continue;
      // (where the tile beside the track is not loaded yet: at the track's height)
      view.masts.push_back(TrackView::MastSpot{mx, groundOr(mx, mz, smp.y + 2, smp.y), mz, std::atan2(smp.tx, smp.tz)});
    }
  }
  // the switch signals (W 1–W 3): a few metres before a switch at an end of the piece, on the right
  RailSample end;
  for (const int dir : p.way == 0 ? std::vector<int>{1, -1} : std::vector<int>{p.way}) {
    const std::vector<RailNetwork::Way> ways = rail->net.waysOn(i, dir, {RAIL_TRAM, RAIL_LIGHT});
    if (ways.size() < 2 || p.len < 10) continue;
    rail->net.sample(i, dir > 0 ? p.len : 0, end);
    const double hx = end.tx * dir;
    const double hz = end.tz * dir;
    std::vector<TrackView::Way> branches;
    for (const RailNetwork::Way& w : ways) {
      const RailPath& q = rail->net.paths[static_cast<size_t>(w.path)];
      const int m = static_cast<int>(q.cum.size());
      const int i0 = w.dir > 0 ? 0 : m - 1;
      const int i1 = w.dir > 0 ? std::min(m - 1, 3) : std::max(0, m - 4);
      const double dx = q.pts[static_cast<size_t>(i1) * 3] - q.pts[static_cast<size_t>(i0) * 3];
      const double dz = q.pts[static_cast<size_t>(i1) * 3 + 2] - q.pts[static_cast<size_t>(i0) * 3 + 2];
      // (+ to the left of the way it runs)
      const double a = std::atan2(-(hx * dz - hz * dx), hx * dx + hz * dz);
      branches.push_back(TrackView::Way{w.path, w.dir, std::abs(a) < 0.06 ? 0 : (a > 0 ? 1 : a < 0 ? -1 : 0)});
    }
    // (the straightest of them counts as straight on)
    TrackView::Way* straightest = &branches[0];
    for (TrackView::Way& w : branches)
      if (std::abs(w.turn) < std::abs(straightest->turn)) straightest = &w;
    if (straightest->turn != 0 && std::all_of(branches.begin(), branches.end(), [](const TrackView::Way& b) { return b.turn != 0; })) straightest->turn = 0;
    RailSample at;
    rail->net.sample(i, dir > 0 ? std::max(0.0, p.len - 8) : std::min(p.len, 8.0), at);
    const std::shared_ptr<SwitchSignal> head = std::make_shared<SwitchSignal>(true);
    head->group->position.set(at.x - at.tz * dir * 1.75, at.y - 0.1, at.z + at.tx * dir * 1.75);
    head->group->rotation.y = std::atan2(at.tx * dir, at.tz * dir);
    view.root->add(head->group);
    view.switches.push_back(TrackView::Switch{head, i, dir, std::move(branches)});
  }
  // the tram signals: where the track enters a junction with lights, a head on the right a few metres before
  RailSample smp;
  for (const int dir : p.way == 0 ? std::vector<int>{1, -1} : std::vector<int>{p.way}) {
    bool inside = false;
    for (size_t k = 0; k < n; k++) {
      const double s = dir > 0 ? p.cum[k] : p.len - p.cum[n - 1 - k];
      rail->net.sample(i, s, smp);
      const Node* node = world.surfaceAt(smp.x, smp.z, smp.y + 1, hit) ? hit.node : nullptr;
      const bool lit = node && node->ctrl == CTRL_SIGNALS && node->sc >= 0;
      if (lit && !inside && node) {
        // the arm the tram comes in on: the one pointing back the way it comes
        const double hx = smp.tx * dir;
        const double hz = smp.tz * dir;
        int best = -1;
        double bestDot = 0.3;
        for (size_t ai = 0; ai < node->arms.size(); ai++) {
          const Arm& arm = *node->arms[ai];
          const double dot = -(arm.dx * hx + arm.dz * hz);
          if (dot > bestDot && arm.sg >= 0) {
            bestDot = dot;
            best = static_cast<int>(ai);
          }
        }
        if (best >= 0) {
          const double back = std::max(0.0, std::min(p.len, s - dir * 4));
          rail->net.sample(i, back, smp);
          const double rx = -smp.tz * dir;
          const double rz = smp.tx * dir;
          const std::shared_ptr<TramSignal> head = std::make_shared<TramSignal>(true);
          head->group->position.set(smp.x + rx * 1.9, smp.y - 0.1, smp.z + rz * 1.9);
          head->group->rotation.y = std::atan2(smp.tx * dir, smp.tz * dir);
          view.root->add(head->group);
          view.signals.push_back(TrackView::Signal{head, node->sc, node->arms[static_cast<size_t>(best)]->sg});
        }
      }
      inside = lit;
    }
  }
  group->add(view.root);
  return view;
}

void TransitScene::dropTrack(TrackView& t) { group->remove(t.root); }

void TransitScene::rebuildMergedTracks(double x, double z) {
  tracksDirty_ = false;
  tracksDirtyFrames_ = 0;
  if (mergedWire_) {
    group->remove(mergedWire_);
    if (mergedWire_->geometry) mergedWire_->geometry->dispose();
    mergedWire_.reset();
  }
  if (mergedMasts_) {
    group->remove(mergedMasts_);
    mergedMasts_->dispose();
    mergedMasts_.reset();
  }
  if (tracks.empty()) return;
  const double ox = std::isfinite(x) ? std::round(x / 500.0) * 500.0 : 0.0;
  const double oz = std::isfinite(z) ? std::round(z / 500.0) * 500.0 : 0.0;
  std::vector<float> segs;
  std::vector<TrackView::MastSpot> allMasts;
  for (const auto& [ti, t] : tracks) {
    if (t.wired && t.wirePts.size() >= 6) {
      appendContactWireSegments(t.wirePts, t.wireMessenger, ox, 0.0, oz, segs);
    }
    allMasts.insert(allMasts.end(), t.masts.begin(), t.masts.end());
  }
  if (!segs.empty()) {
    const GeometryPtr g = make<BufferGeometry>();
    g->setAttribute("position", attr(std::move(segs), 3));
    g->computeBoundingSphere();
    mergedWire_ = make<LineSegments>(g, contactWireMaterial());
    mergedWire_->position.set(ox, 0.0, oz);
    mergedWire_->castShadow = false;
    mergedWire_->name = "overhead line";
    group->add(mergedWire_);
  }
  if (!allMasts.empty()) {
    const std::shared_ptr<Group> proto = catenaryMast(2.6);
    GeometryPtr mastGeo;
    MaterialPtr mastMat;
    if (proto && !proto->children.empty() && proto->children[0]->type == ObjectType::Mesh) {
      const auto& pm = static_cast<const Mesh&>(*proto->children[0]);
      mastGeo = pm.geometry;
      mastMat = pm.material;
    }
    if (mastGeo && mastMat) {
      const int cnt = static_cast<int>(allMasts.size());
      mergedMasts_ = make<InstancedMesh>(mastGeo, mastMat, cnt);
      mergedMasts_->position.set(ox, 0.0, oz);
      mergedMasts_->castShadow = false;
      mergedMasts_->receiveShadow = true;
      mergedMasts_->frustumCulled = true;
      mergedMasts_->name = "overhead line masts";
      Matrix4 m4;
      Quaternion q;
      const Vector3 up(0, 1, 0);
      const Vector3 one(1, 1, 1);
      for (int i = 0; i < cnt; i++) {
        const TrackView::MastSpot& ms = allMasts[static_cast<size_t>(i)];
        q.setFromAxisAngle(up, ms.yaw);
        m4.compose(Vector3(ms.x - ox, ms.y, ms.z - oz), q, one);
        mergedMasts_->setMatrixAt(i, m4);
      }
      mergedMasts_->count = cnt;
      mergedMasts_->instanceMatrix->needsUpdate();
      mergedMasts_->computeBoundingSphere();
      group->add(mergedMasts_);
    }
  }
}

bool TransitScene::join(double x, double y, double z, int look) {
  PlaceView* v = nullptr;
  double bd = 35;
  for (auto& [id, pv] : places) {
    for (const Spot& s : pv.spots) {
      const double d = std::hypot(s.x - x, s.z - z);
      if (d < bd) {
        bd = d;
        v = &pv;
      }
    }
  }
  if (!v || v->spots.empty()) return false;
  int waiting = 0;
  for (const Waiter& p : v->people)
    if (p.state != Waiter::Board) waiting++;
  if (waiting >= 12) return false;
  const Spot* seat = nullptr;
  if (!v->seats.empty() && hash01(look + 11) < 0.45) {
    for (const Spot& s : v->seats) {
      const bool taken = std::any_of(v->people.begin(), v->people.end(), [&](const Waiter& p) { return (p.sit || p.seat) && std::hypot(p.tx - s.x, p.tz - s.z) < 0.3; });
      if (!taken) {
        seat = &s;
        break;
      }
    }
  }
  const Spot& spot = seat ? *seat : v->spots[static_cast<size_t>(std::floor(hash01(look + 13) * static_cast<double>(v->spots.size())))];
  const double jitter = seat ? 0 : (hash01(look + 7) - 0.5) * 1.2;
  const double tx = spot.x + std::cos(spot.yaw) * jitter;
  const double tz = spot.z - std::sin(spot.yaw) * jitter;
  Waiter w;
  w.x = x;
  w.y = y;
  w.z = z;
  w.yaw = std::atan2(-(tx - x), -(tz - z));
  w.look = look;
  w.sit = false;
  w.seat = seat != nullptr;
  w.walk = -1;
  w.state = Waiter::Leave;
  w.tx = tx;
  w.tz = tz;
  w.speed = 1.25;
  v->people.push_back(w);
  return true;
}

void TransitScene::arrive(PlaceView& v, int i, double time, bool already) {
  const int look = static_cast<int>(std::floor(hash01(static_cast<double>(v.place->id) * 104729 + i * 31.0 + std::floor(time)) * 100000));
  const Spot* seat = nullptr;
  if (!v.seats.empty() && hash01(look) < 0.4) {
    for (const Spot& s : v.seats) {
      const bool taken = std::any_of(v.people.begin(), v.people.end(), [&](const Waiter& p) { return p.sit && std::hypot(p.x - s.x, p.z - s.z) < 0.3; });
      if (!taken) {
        seat = &s;
        break;
      }
    }
  }
  const Spot* spot = seat ? seat : v.spots.empty() ? nullptr : &v.spots[static_cast<size_t>(look) % std::max<size_t>(1, v.spots.size())];
  if (!spot) return;
  const double jitter = seat ? 0 : (hash01(look + 7) - 0.5) * 1.2;
  const double x = spot->x + std::cos(spot->yaw) * jitter;
  const double z = spot->z - std::sin(spot->yaw) * jitter;
  Waiter w;
  w.x = x;
  const double refY = std::isfinite(spot->y) ? spot->y : ground(v.place->x, v.place->z, 400);
  w.y = seat && std::isfinite(spot->y) ? spot->y : groundOr(x, z, std::isfinite(refY) ? refY + 1.5 : 400.0, refY);
  w.z = z;
  w.yaw = spot->yaw + (seat ? 0 : (hash01(look + 3) - 0.5) * 0.8);
  w.look = look;
  w.sit = seat != nullptr;
  w.walk = -1;
  w.state = Waiter::Wait;
  w.tx = x;
  w.tz = z;
  w.speed = 1.2 + hash01(look + 5) * 0.3;
  if (!already) {
    // walking up from a little way off
    const double a = hash01(look + 9) * PI * 2;
    w.x += std::cos(a) * 18;
    w.z += std::sin(a) * 18;
    w.sit = false;
    w.walk = -1;
    w.state = Waiter::Leave;
    // (on the way to the stop: "leave" with the stop as its goal, then waiting)
    w.tx = x;
    w.tz = z;
  }
  v.people.push_back(w);
}

std::vector<TransitScene::Door> TransitScene::openDoors(const PlaceView& v, const std::vector<const TrafficCar*>& buses) const {
  std::vector<Door> out;
  const double px = v.place->x;
  const double pz = v.place->z;
  if (rail) {
    for (const std::unique_ptr<RailVehicle>& rv : rail->vehicles) {
      // (any tram with its doors open – the player's one too: the people waiting get on it as well)
      if (rv->doors < 0.9 || std::abs(rv->speed) > 0.05) continue;
      const RailCar& c0 = rv->cars[0];
      if (std::hypot(c0.x - px, c0.z - pz) > 120) continue;
      // 3.0.0: trams normally open right-side doors only; allow left/both only if the stop platform is strictly on the left/both or explicitly set on the tram
      int sideMode = rv->doorSide;
      if (sideMode == 1 && !v.spots.empty()) {
        const double rx = std::cos(c0.yaw), rz = -std::sin(c0.yaw);
        int rightCount = 0, leftCount = 0;
        for (const Spot& sp : v.spots) {
          const double d = (sp.x - c0.x) * rx + (sp.z - c0.z) * rz;
          if (d > 0.6) rightCount++;
          else if (d < -0.6) leftCount++;
        }
        if (leftCount > 0 && rightCount == 0) sideMode = -1;
      }
      for (const auto& [dx, dz] : tramDoors(*rv, sideMode)) out.push_back(Door{static_cast<double>(rv->id) * 16 + static_cast<double>(out.size()), dx, dz});
    }
  }
  for (const TrafficCar* b : buses) {
    if (!b->bus || !b->bus->doors || std::hypot(b->x - px, b->z - pz) > 22) continue;
    // the front door: at the front on the right
    const double fx = -std::sin(b->yaw);
    const double fz = -std::cos(b->yaw);
    const double rx = std::cos(b->yaw);
    const double rz = -std::sin(b->yaw);
    out.push_back(Door{1e6 + static_cast<double>(b->id), b->x + fx * (b->length / 2 - 1.3) + rx * (b->width / 2 + 0.4),
                       b->z + fz * (b->length / 2 - 1.3) + rz * (b->width / 2 + 0.4)});
  }
  return out;
}

std::vector<std::array<double, 2>> TransitScene::tramDoors(const RailVehicle& rv, int sideMode) const {
  std::vector<std::array<double, 2>> out;
  const std::vector<CarRole>& roles = carLayout(*rv.consist);
  for (size_t i = 0; i < rv.cars.size(); i++) {
    const RailCar& c = rv.cars[i];
    const double s = std::sin(c.yaw);
    const double co = std::cos(c.yaw);
    for (const double along : {-0.25, 0.25}) {
      for (const double side : {-1.0, 1.0}) {
        if (sideMode > 0 && side < 0) continue;
        if (sideMode < 0 && side > 0) continue;
        const double a = along * roles[i].len;
        const double r = side * (rv.consist->width / 2 + 0.35);
        out.push_back({c.x - s * a + co * r, c.z - co * a - s * r});
      }
    }
  }
  return out;
}

void TransitScene::movePeople(double time, double dt, const std::vector<const TrafficCar*>& buses) {
  poses.clear();
  // Fast pre-check: skip per-stop door queries & vector allocations when no tram or bus has open doors.
  bool anyOpenDoor = false;
  if (rail) {
    for (const std::unique_ptr<RailVehicle>& rv : rail->vehicles) {
      if (rv->doors >= 0.9 && std::abs(rv->speed) <= 0.05) {
        anyOpenDoor = true;
        break;
      }
    }
  }
  if (!anyOpenDoor) {
    for (const TrafficCar* b : buses) {
      if (b->bus && b->bus->doors) {
        anyOpenDoor = true;
        break;
      }
    }
  }
  static const std::vector<Door> noDoors;
  for (auto& [id, v] : places) {
    const std::vector<Door> foundDoors = anyOpenDoor ? openDoors(v, buses) : noDoors;
    const std::vector<Door>& doors = anyOpenDoor ? foundDoors : noDoors;
    if (!doors.empty()) {
      // the doors are open: those waiting go to the nearest one, and a few get off
      for (const Door& d : doors) {
        if (v.served.contains(d.id)) continue;
        v.served.insert(d.id);
        if (hash01(d.id + std::floor(time)) < 0.35) {
          const int look = static_cast<int>(std::floor(hash01(d.id * 3 + time) * 100000));
          const double a = hash01(look) * PI * 2;
          const double y = groundOr(d.x, d.z, 400, ground(v.place->x, v.place->z, 400));
          // (one of the town's people on foot from here on – or away from the stop)
          if (!(onAlight && onAlight(d.x, y, d.z, look))) {
            Waiter w;
            w.x = d.x;
            w.y = y;
            w.z = d.z;
            w.yaw = 0;
            w.look = look;
            w.sit = false;
            w.walk = -1;
            w.state = Waiter::Leave;
            w.tx = d.x + std::cos(a) * 25;
            w.tz = d.z + std::sin(a) * 25;
            w.speed = 1.3;
            v.people.push_back(w);
          }
        }
      }
      for (Waiter& p : v.people) {
        if (p.state != Waiter::Wait) continue;
        const Door* best = &doors[0];
        double bd = std::numeric_limits<double>::infinity();
        for (const Door& d : doors) {
          const double dd = std::hypot(d.x - p.x, d.z - p.z);
          if (dd < bd) {
            bd = dd;
            best = &d;
          }
        }
        if (bd > 60) continue;
        p.state = Waiter::Board;
        p.sit = false;
        p.tx = best->x;
        p.tz = best->z;
        p.walk = -1;
      }
    } else if (!v.served.empty()) v.served.clear();
    // now and then somebody new comes to wait
    if (time > v.nextArrival) {
      v.nextArrival = time + 15 + hash01(v.place->id + time) * 40;
      const auto waitingNow = std::count_if(v.people.begin(), v.people.end(), [](const Waiter& p) { return p.state == Waiter::Wait; });
      if (waitingNow < 8) arrive(v, static_cast<int>(v.people.size()) + static_cast<int>(std::floor(time)), time, false);
    }
    for (int i = static_cast<int>(v.people.size()) - 1; i >= 0; i--) {
      Waiter& p = v.people[static_cast<size_t>(i)];
      // Never sit on empty air or a curb if the stop's procedural bench/shelter is absent or was removed.
      if (p.seat) {
        bool seatExists = false;
        for (const Spot& st : v.seats) {
          if (std::hypot(st.x - p.tx, st.z - p.tz) < 0.6) {
            seatExists = true;
            break;
          }
        }
        if (!seatExists) {
          p.seat = false;
          p.sit = false;
        }
      }
      if (p.state != Waiter::Wait) {
        const double dx = p.tx - p.x;
        const double dz = p.tz - p.z;
        const double d = std::hypot(dx, dz);
        const double step = p.speed * dt;
        if (d <= step + 0.05) {
          if (p.state == Waiter::Board) {
            // in through the door
            v.people.erase(v.people.begin() + i);
            continue;
          }
          // arrived where they were going: at the stop (to wait) – or gone round the corner
          const bool atStop = std::any_of(v.spots.begin(), v.spots.end(), [&](const Spot& s) { return std::hypot(s.x - p.x, s.z - p.z) < 3; });
          if (atStop) {
            p.state = Waiter::Wait;
            p.walk = -1;
            p.yaw = !v.spots.empty() ? v.spots[0].yaw : p.yaw;
            bool seatExists = false;
            double seatY = std::numeric_limits<double>::quiet_NaN();
            if (p.seat) {
              for (const Spot& st : v.seats) {
                if (std::hypot(st.x - p.tx, st.z - p.tz) < 0.6) {
                  seatExists = true;
                  seatY = st.y;
                  break;
                }
              }
            }
            p.sit = seatExists;
            if (!seatExists) p.seat = false;
            if (p.sit && std::isfinite(seatY)) p.y = seatY;
            else p.y = groundOr(p.x, p.z, p.y + 1.5, p.y);
          } else {
            v.people.erase(v.people.begin() + i);
            continue;
          }
        } else {
          p.x += (dx / d) * step;
          p.z += (dz / d) * step;
          p.yaw = std::atan2(-dx, -dz);
          p.walk = (p.walk < 0 ? 0.0 : p.walk) + step;
          p.y = groundOr(p.x, p.z, p.y + 1.5, p.y);
        }
      } else {
        // Keep waiting passengers glued to live terrain/landmark ground (or their bench seat height).
        if (p.sit) {
          for (const Spot& st : v.seats) {
            if (std::hypot(st.x - p.x, st.z - p.z) < 0.6 && std::isfinite(st.y)) {
              p.y = st.y;
              break;
            }
          }
        } else {
          p.y = groundOr(p.x, p.z, p.y + 1.5, p.y);
        }
      }
      PersonPose pose;
      pose.x = p.x;
      pose.y = p.y;
      pose.z = p.z;
      pose.yaw = p.yaw;
      pose.walk = p.walk;
      pose.look = p.look;
      pose.sit = p.sit;
      if (rain && rain() > 0.2 && !p.sit && p.state != Waiter::Board) pose.umbrella = true;
      poses.push_back(pose);
    }
  }
  people.update(poses, time);
}

std::vector<TransitScene::BuiltStop> TransitScene::built() const {
  std::vector<BuiltStop> out;
  for (const auto& [id, v] : places) {
    BuiltStop b{id, v.place->name, {}, {}};
    for (const auto& [name, at] : v.placed) {
      b.models.push_back(name);
      b.at.push_back(at);
    }
    out.push_back(std::move(b));
  }
  return out;
}

int TransitScene::wiresBuilt() const {
  int n = 0;
  for (const auto& [i, t] : tracks)
    if (t.wired) n++;
  return n;
}

int TransitScene::signalsBuilt() const {
  int n = 0;
  for (const auto& [i, t] : tracks) n += static_cast<int>(t.signals.size() + t.switches.size());
  return n;
}

int TransitScene::peopleAt(int placeId) const {
  for (const auto& [id, v] : places)
    if (id == placeId) return static_cast<int>(v.people.size());
  return 0;
}

}  // namespace fs
