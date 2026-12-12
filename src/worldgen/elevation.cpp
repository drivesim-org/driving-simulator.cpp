// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/elevation.ts @ v1.7.7 (+17)
/**
 * Implementation of coupled SOR road-elevation smoothing, 2-round bridge/underpass vertical
 * clearance enforcement (`solveElevation`), and eigendecomposed junction-plane slope fitting
 * (`fitJunctionPlane`, `worldgen/elevation.h`).
 */
#include "worldgen/elevation.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <utility>

#include "core/js.h"
#include "world/types.h"

namespace fs::gen {

namespace {
bool structural(int f) { return (f & (EF_BRIDGE | EF_TUNNEL)) != 0; }
double r2(double v) { return jsRound(v * 100) / 100; }
}  // namespace

/**
 * Solve 3D elevations (`edge.p[i*3 + 1]`, `node.y`) and junction plane gradients (`node.gx`,
 * `node.gz`) across `graph`:
 * 1. Tile-sorted DEM sampling (`1 km` bucket order) with `1.5 m -> 6 m` radius fallback.
 * 2. Linear system assembly (`H[i] = c0[i] + sum w * H[nbr]`), structural zero-data masking,
 *    8..26 m embankment approach fading, and optional `ElevationPins` hard Dirichlet constraints.
 * 3. Initial SOR solve: 1500 sweeps (`omega = 1.8`) on free structural nodes/samples, 70
 *    alternating-direction full sweeps (`omega = 1.5`), and 12 Gauss-Seidel settling sweeps (`1.0`).
 * 4. Two rounds of 60 m-grid crossing detection enforcing `5.4 m` / `3.6 m` deck clearance
 *    via pin constraints (`dip <= 1.6 m` when `dipBelow`, else full deck lift) + re-solve.
 * 5. Write back centimetre-rounded elevations and fit each junction's regularized plane slope.
 */
ElevationReport solveElevation(ElevGraph& graph, const HeightAvg& heightAvg, const ElevationPins* pin, bool dipBelow) {
  std::vector<ElevNode>& nodes = graph.nodes;
  std::vector<ElevEdge>& edges = graph.edges;
  const size_t E = edges.size();
  const size_t NN = nodes.size();
  std::vector<double> nodeH(NN), nodeRaw(NN), nodeLam(NN);
  std::vector<uint8_t> nodeFree(NN);  // 1 = no data term (bridge/tunnel)
  std::vector<std::vector<double>> eh(E), eraw(E), elam(E), eseg(E);

  // which nodes touch only structures → they float too
  std::vector<int> nodeStruct(NN), nodeDeg(NN);
  for (const ElevEdge& e : edges) {
    nodeDeg[static_cast<size_t>(e.a)]++;
    nodeDeg[static_cast<size_t>(e.b)]++;
    if (structural(e.f)) {
      nodeStruct[static_cast<size_t>(e.a)]++;
      nodeStruct[static_cast<size_t>(e.b)]++;
    }
  }

  const auto lamFor = [](int cls, double spacing) {
    const double L = cls <= TRUNK_LINK ? 22 : (cls >= 0 && cls < 15 ? CLASS_TIER[cls] : 0) >= 3 ? 13 : 9;
    const double r = L / std::max(spacing, 0.5);
    return 1 / (1 + 2 * r * r);
  };

  // The terrain under every node and every point of every road – asked for tile by tile: the
  // model of a whole region is read piece by piece, and roads come in no particular order.
  size_t points = NN;
  for (const ElevEdge& e : edges) points += e.p.size() / 3;
  std::vector<double> sx(points), sz(points);
  for (size_t i = 0; i < NN; i++) {
    sx[i] = nodes[i].x;
    sz[i] = nodes[i].z;
  }
  std::vector<size_t> edgeFirst(E);
  for (size_t k = 0, at = NN; k < E; k++) {
    edgeFirst[k] = at;
    const std::vector<double>& p = edges[k].p;
    for (size_t i = 0; i + 2 < p.size(); i += 3, at++) {
      sx[at] = p[i];
      sz[at] = p[i + 2];
    }
  }
  std::vector<double> sampled(points);
  {
    std::vector<size_t> order(points);
    std::vector<double> tile(points);
    for (size_t i = 0; i < points; i++) {
      order[i] = i;
      tile[i] = std::floor(sx[i] / 1000) * 100000 + std::floor(sz[i] / 1000);
    }
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return tile[a] < tile[b]; });
    for (size_t j = 0; j < points; j++) {
      const size_t i = order[j];
      double h = heightAvg(sx[i], sz[i], 1.5);
      if (std::isnan(h)) h = heightAvg(sx[i], sz[i], 6);
      sampled[i] = h;
    }
  }

  for (size_t i = 0; i < NN; i++) {
    const double h = sampled[i];
    nodeRaw[i] = std::isnan(h) ? 200 : h;
    nodeH[i] = nodeRaw[i];
    // Abutment nodes float as well: OSM bridge ends are rarely exactly on the
    // abutment, and the terrain model there already shows the slope below.
    nodeFree[i] = nodeDeg[i] >= 2 && nodeStruct[i] > 0 ? 1 : 0;
    nodeLam[i] = nodeFree[i] ? 0 : 0.25;
  }

  for (size_t k = 0; k < E; k++) {
    const ElevEdge& e = edges[k];
    const size_t n = e.p.size() / 3;
    std::vector<double> h(n), raw(n), lam(n), seg(n);
    const bool free = structural(e.f);
    for (size_t i = 0; i < n; i++) {
      const double x = e.p[i * 3];
      const double z = e.p[i * 3 + 2];
      raw[i] = sampled[edgeFirst[k] + i];
      if (i > 0) seg[i] = std::hypot(x - e.p[i * 3 - 3], z - e.p[i * 3 - 1]);
    }
    // fill gaps (points just outside coverage)
    for (size_t i = 0; i < n; i++)
      if (std::isnan(raw[i])) raw[i] = i > 0 ? raw[i - 1] : nodeRaw[static_cast<size_t>(e.a)];
    for (size_t i = 0; i < n; i++) {
      h[i] = raw[i];
      if (free) {
        lam[i] = 0;
      } else {
        const double sp = i == 0 ? (n > 1 ? seg[1] : 0) : i == n - 1 ? seg[n - 1] : (seg[i] + seg[i + 1]) / 2;
        lam[i] = lamFor(e.c, sp);
      }
    }
    // Approaches: close to a structure the terrain model shows the embankment
    // slope rather than the road, so the data term fades out there and the
    // deck is spanned between the embankments further back.
    if (!free) {
      const auto fade = [&](bool fromStart) {
        double acc = 0;
        for (size_t j = 0; j < n; j++) {
          const size_t i = fromStart ? j : n - 1 - j;
          if (j > 0) acc += seg[fromStart ? i : i + 1];
          if (acc > 26) break;
          const double t = std::max(0.0, std::min(1.0, (acc - 8) / 18));
          lam[i] *= t * t * (3 - 2 * t);
        }
      };
      if (nodeStruct[static_cast<size_t>(e.a)] > 0 && nodeDeg[static_cast<size_t>(e.a)] >= 2) fade(true);
      if (nodeStruct[static_cast<size_t>(e.b)] > 0 && nodeDeg[static_cast<size_t>(e.b)] >= 2) fade(false);
    }
    eh[k] = std::move(h);
    eraw[k] = std::move(raw);
    elam[k] = std::move(lam);
    eseg[k] = std::move(seg);
  }

  // adjacency for node updates: [edge, isA]
  std::vector<std::vector<std::pair<size_t, bool>>> inc(NN);
  for (size_t k = 0; k < E; k++) {
    inc[static_cast<size_t>(edges[k].a)].emplace_back(k, true);
    inc[static_cast<size_t>(edges[k].b)].emplace_back(k, false);
  }

  // ---- flat system: H[i] = c0[i] + Σ w·H[neighbour] ------------------------
  // Samples 0..N-1 are the graph nodes, then all interior edge points.
  const size_t N = NN;
  std::vector<size_t> base(E);  // global index of interior point 1 of edge k is base[k]
  size_t total = N;
  for (size_t k = 0; k < E; k++) {
    base[k] = total;
    total += eh[k].size() > 2 ? eh[k].size() - 2 : 0;
  }
  const auto gi = [&](size_t k, size_t i) -> size_t {
    const size_t n = eh[k].size();
    return i == 0 ? static_cast<size_t>(edges[k].a) : i == n - 1 ? static_cast<size_t>(edges[k].b) : base[k] + i - 1;
  };
  std::vector<double> H(total), c0(total), c1(total), c2(total);
  std::vector<size_t> L(total), R(total);
  std::vector<uint8_t> isFree(total);
  // CSR neighbour lists for nodes
  std::vector<size_t> nStart(N + 1);
  for (size_t i = 0; i < N; i++) nStart[i + 1] = nStart[i] + inc[i].size();
  std::vector<size_t> nIdx(nStart[N]);
  std::vector<double> nW(nStart[N]);
  std::vector<double> nC0(N);

  const auto assemble = [&] {
    for (size_t k = 0; k < E; k++) {
      const std::vector<double>& lam = elam[k];
      const std::vector<double>& raw = eraw[k];
      const std::vector<double>& seg = eseg[k];
      const size_t n = eh[k].size();
      const bool free = structural(edges[k].f);
      for (size_t i = 1; i + 1 < n; i++) {
        const size_t g = base[k] + i - 1;
        const double w1 = 1 / std::max(seg[i], 0.2);
        const double w2 = 1 / std::max(seg[i + 1], 0.2);
        const double a = w1 / (w1 + w2);
        c0[g] = lam[i] * raw[i];
        c1[g] = (1 - lam[i]) * a;
        c2[g] = (1 - lam[i]) * (1 - a);
        L[g] = gi(k, i - 1);
        R[g] = gi(k, i + 1);
        isFree[g] = free && lam[i] < 1 ? 1 : 0;
      }
    }
    for (size_t i = 0; i < N; i++) {
      const auto& list = inc[i];
      double sw = 0;
      size_t p = nStart[i];
      for (const auto& [k, isA] : list) {
        const size_t n = eh[k].size();
        const double d = isA ? (n > 1 ? eseg[k][1] : 0) : eseg[k][n - 1];
        const int c = edges[k].c;
        const double w = ((c >= 0 && c < 15 ? CLASS_TIER[c] : 0) + 1) / std::max(d, 0.2);
        nIdx[p] = gi(k, isA ? 1 : n - 2);
        nW[p] = w;
        sw += w;
        p++;
      }
      const double lam = list.size() == 1 ? std::max(nodeLam[i], 0.3) : nodeLam[i];
      for (size_t q = nStart[i]; q < nStart[i + 1]; q++) nW[q] *= (1 - lam) / (sw != 0 ? sw : 1);
      nC0[i] = lam * nodeRaw[i];
      isFree[i] = nodeFree[i];
    }
  };
  const auto load = [&] {
    for (size_t i = 0; i < N; i++) H[i] = nodeH[i];
    for (size_t k = 0; k < E; k++)
      for (size_t i = 1; i + 1 < eh[k].size(); i++) H[base[k] + i - 1] = eh[k][i];
  };
  const auto store = [&] {
    for (size_t i = 0; i < N; i++) nodeH[i] = H[i];
    for (size_t k = 0; k < E; k++) {
      std::vector<double>& h = eh[k];
      const size_t n = h.size();
      if (n == 0) continue;
      h[0] = H[static_cast<size_t>(edges[k].a)];
      h[n - 1] = H[static_cast<size_t>(edges[k].b)];
      for (size_t i = 1; i + 1 < n; i++) h[i] = H[base[k] + i - 1];
    }
  };
  std::vector<size_t> freeList;
  const auto collectFree = [&] {
    freeList.clear();
    for (size_t g = 0; g < total; g++)
      if (isFree[g]) freeList.push_back(g);
  };
  const auto update = [&](size_t g, double omega) {
    double t;
    if (g < N) {
      t = nC0[g];
      for (size_t q = nStart[g]; q < nStart[g + 1]; q++) t += nW[q] * H[nIdx[q]];
    } else {
      t = c0[g] + c1[g] * H[L[g]] + c2[g] * H[R[g]];
    }
    H[g] += (t - H[g]) * omega;
  };
  /** Gauss–Seidel sweep with over-relaxation, alternating direction. */
  const auto sweepAll = [&](double omega, bool reverse) {
    for (size_t s = 0; s < total; s++) {
      const size_t g = reverse ? total - 1 - s : s;
      if (g < N && nStart[g] == nStart[g + 1]) continue;
      update(g, omega);
    }
  };
  const auto sweepFree = [&](double omega) {
    for (const size_t g : freeList) update(g, omega);
  };
  // (given heights: held where they are – each sweep finds them already there)
  std::vector<std::pair<size_t, double>> pinNodes, pinPoints;
  if (pin) {
    for (size_t i = 0; i < N && pin->node; i++) {
      const std::optional<double> v = pin->node(static_cast<int>(i));
      if (v) pinNodes.emplace_back(i, *v);
    }
    for (size_t k = 0; k < E && pin->edge; k++) {
      const std::vector<double>* ys = pin->edge(static_cast<int>(k));
      if (!ys || ys->size() != eh[k].size()) continue;
      for (size_t i = 1; i + 1 < ys->size(); i++) pinPoints.emplace_back(base[k] + i - 1, (*ys)[i]);
    }
  }
  const auto holdPins = [&] {
    for (const auto& [i, v] : pinNodes) {
      for (size_t q = nStart[i]; q < nStart[i + 1]; q++) nW[q] = 0;
      nC0[i] = v;
      isFree[i] = 0;
    }
    for (const auto& [g, v] : pinPoints) {
      c0[g] = v;
      c1[g] = 0;
      c2[g] = 0;
      isFree[g] = 0;
    }
  };
  const auto loadPins = [&] {
    for (const auto& [i, v] : pinNodes) H[i] = v;
    for (const auto& [g, v] : pinPoints) H[g] = v;
  };
  const auto solve = [&](int structIters, int fullIters) {
    assemble();
    if (pin) holdPins();
    collectFree();
    load();
    if (pin) loadPins();
    for (int it = 0; it < structIters; it++) sweepFree(1.8);
    for (int it = 0; it < fullIters; it++) sweepAll(1.5, (it & 1) == 1);
    for (int it = 0; it < 12; it++) sweepAll(1.0, (it & 1) == 1);
    store();
  };
  solve(1500, 70);

  // ---- grade separation: make sure decks clear what passes beneath ---------
  struct SegRef {
    size_t k = 0;
    size_t i = 0;
  };
  const double cell = 60;
  std::map<int64_t, std::vector<SegRef>> grid;
  const auto keyOf = [](int64_t ix, int64_t iz) { return (ix + 4096) * 8192 + (iz + 4096); };
  for (size_t k = 0; k < E; k++) {
    const ElevEdge& e = edges[k];
    const size_t n = e.p.size() / 3;
    for (size_t i = 0; i + 1 < n; i++) {
      const double x0 = std::min(e.p[i * 3], e.p[i * 3 + 3]);
      const double x1 = std::max(e.p[i * 3], e.p[i * 3 + 3]);
      const double z0 = std::min(e.p[i * 3 + 2], e.p[i * 3 + 5]);
      const double z1 = std::max(e.p[i * 3 + 2], e.p[i * 3 + 5]);
      for (int64_t ix = static_cast<int64_t>(std::floor(x0 / cell)); ix <= static_cast<int64_t>(std::floor(x1 / cell)); ix++)
        for (int64_t iz = static_cast<int64_t>(std::floor(z0 / cell)); iz <= static_cast<int64_t>(std::floor(z1 / cell)); iz++) grid[keyOf(ix, iz)].push_back({k, i});
    }
  }

  ElevationReport report;
  struct Pin {
    size_t k = 0;
    size_t i = 0;
    double y = 0;
    /** true = raise at least to y, false = lower at most to y */
    bool up = false;
  };
  const auto findConflicts = [&] {
    std::vector<Pin> pins;
    for (size_t k = 0; k < E; k++) {
      const ElevEdge& e = edges[k];
      if (!(e.f & EF_BRIDGE)) continue;
      const size_t n = e.p.size() / 3;
      for (size_t i = 0; i + 1 < n; i++) {
        const double ax = e.p[i * 3];
        const double az = e.p[i * 3 + 2];
        const double bx = e.p[i * 3 + 3];
        const double bz = e.p[i * 3 + 5];
        std::set<int64_t> seen;
        for (int64_t ix = static_cast<int64_t>(std::floor(std::min(ax, bx) / cell)); ix <= static_cast<int64_t>(std::floor(std::max(ax, bx) / cell)); ix++) {
          for (int64_t iz = static_cast<int64_t>(std::floor(std::min(az, bz) / cell)); iz <= static_cast<int64_t>(std::floor(std::max(az, bz) / cell)); iz++) {
            const auto cellIt = grid.find(keyOf(ix, iz));
            if (cellIt == grid.end()) continue;
            for (const SegRef& o : cellIt->second) {
              if (o.k == k) continue;
              const ElevEdge& f = edges[o.k];
              if (f.a == e.a || f.a == e.b || f.b == e.a || f.b == e.b) continue;
              // (the original: `(f.ly ?? 0) >= (e.ly ?? 1)` – a record's layer is always there here)
              if (f.ly >= e.ly) continue;  // not below us
              const int64_t id = static_cast<int64_t>(o.k) * 4096 + static_cast<int64_t>(o.i);
              if (!seen.insert(id).second) continue;
              const double cx = f.p[o.i * 3];
              const double cz = f.p[o.i * 3 + 2];
              const double dx = f.p[o.i * 3 + 3];
              const double dz = f.p[o.i * 3 + 5];
              const double den = (bx - ax) * (dz - cz) - (bz - az) * (dx - cx);
              if (std::abs(den) < 1e-9) continue;
              const double t = ((cx - ax) * (dz - cz) - (cz - az) * (dx - cx)) / den;
              const double u = ((cx - ax) * (bz - az) - (cz - az) * (bx - ax)) / den;
              if (t < 0 || t > 1 || u < 0 || u > 1) continue;
              const double deck = eh[k][i] + (eh[k][i + 1] - eh[k][i]) * t;
              const double below = eh[o.k][o.i] + (eh[o.k][o.i + 1] - eh[o.k][o.i]) * u;
              // headroom the lower road needs (deck surface to road surface, incl. structure depth)
              const double need = (f.c >= 0 && f.c < 15 ? CLASS_TIER[f.c] : 0) >= 2 ? 5.4 : 3.6;
              const double deficit = need - (deck - below);
              if (deficit <= 0.05) continue;
              // dip the lower road first (underpasses usually are dips), raise the deck for the rest
              const double dip = dipBelow ? std::min(deficit, 1.6) : 0;
              if (dip > 0) pins.push_back({o.k, u < 0.5 ? o.i : o.i + 1, below - dip, false});
              if (deficit - dip > 0.05) pins.push_back({k, t < 0.5 ? i : i + 1, deck + (deficit - dip), true});
            }
          }
        }
      }
    }
    return pins;
  };
  for (int round = 0; round < 2; round++) {
    const std::vector<Pin> pins = findConflicts();
    if (round == 0) report.lowClearances = static_cast<int>(std::count_if(pins.begin(), pins.end(), [](const Pin& p) { return !p.up; }));
    if (pins.empty()) break;
    for (const Pin& p : pins) {
      const size_t n = eh[p.k].size();
      if (n < 3) continue;
      const size_t i = std::min(n - 2, std::max<size_t>(1, p.i));
      const double prev = elam[p.k][i] == 1 ? eraw[p.k][i] : p.up ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
      eraw[p.k][i] = p.up ? std::max(p.y, prev) : std::min(p.y, prev);
      elam[p.k][i] = 1;
      eh[p.k][i] = eraw[p.k][i];
      // let the neighbours of a dip follow the pin instead of the terrain
      if (!p.up) {
        for (size_t d = 1; d <= 3; d++)
          for (const long j : {static_cast<long>(i) - static_cast<long>(d), static_cast<long>(i + d)})
            if (j > 0 && j < static_cast<long>(n) - 1 && elam[p.k][static_cast<size_t>(j)] < 1) elam[p.k][static_cast<size_t>(j)] *= 0.25;
      }
      if (round == 0) report.fixedClearances++;
    }
    solve(1500, 40);
  }

  // ---- write back, junction planes, report ---------------------------------
  for (size_t k = 0; k < E; k++) {
    ElevEdge& e = edges[k];
    const std::vector<double>& h = eh[k];
    const std::vector<double>& seg = eseg[k];
    bool steep = false;
    for (size_t i = 0; i < h.size(); i++) {
      e.p[i * 3 + 1] = r2(h[i]);
      if (i > 0 && seg[i] > 1.5) {
        const double g = std::abs(h[i] - h[i - 1]) / seg[i];
        if (g > report.maxGrade) report.maxGrade = g;
        if (g > 0.2) steep = true;
      }
    }
    if (steep) report.steepEdges++;
  }
  for (size_t i = 0; i < NN; i++) {
    ElevNode& node = nodes[i];
    node.y = r2(nodeH[i]);
    // the plane through the arms' slopes near the node
    std::vector<PlaneArm> arms;
    for (const auto& [k, isA] : inc[i]) {
      const ElevEdge& e = edges[k];
      const std::vector<double>& h = eh[k];
      const long n = static_cast<long>(h.size());
      // walk ~10 m along the arm
      double acc = 0;
      long j = isA ? 0 : n - 1;
      const long step = isA ? 1 : -1;
      while (acc < 10 && j + step >= 0 && j + step < n) {
        j += step;
        acc += eseg[k][static_cast<size_t>(isA ? j : j + 1)];
      }
      if (acc < 0.5) continue;
      const double dx = e.p[static_cast<size_t>(j) * 3] - node.x;
      const double dz = e.p[static_cast<size_t>(j) * 3 + 2] - node.z;
      const double d = std::hypot(dx, dz);
      if (d < 0.5) continue;
      arms.push_back({dx / d, dz / d, (h[static_cast<size_t>(j)] - nodeH[i]) / d, (e.c >= 0 && e.c < 15 ? CLASS_TIER[e.c] : 0) + 1});
    }
    const std::array<double, 2> g = fitJunctionPlane(arms);
    if (std::abs(g[0]) > 5e-4 || std::abs(g[1]) > 5e-4) {
      node.gx = jsRound(g[0] * 1e4) / 1e4;
      node.gz = jsRound(g[1] * 1e4) / 1e4;
    }
  }
  return report;
}

namespace {
/** how steep the plane of a junction may be, and how far it may tilt a road sideways for the sake of a lesser road joining it */
constexpr double PLANE_MAX = 0.14;
constexpr double TILT_MAX = 0.04;
}  // namespace

/**
 * Regularized weighted least-squares fit of junction plane gradient `(gx, gz)` from incident
 * arm directions/slopes (`arms`, weighted by `tier + 1`).
 *
 * Diagonalizes the 2x2 normal matrix `A + 1e-3*I` into eigenvalues `l1 >= l2` along principal
 * axis `v`: zeros cross-slope when `l2/l1 < 0.12` (collinear/T-like arms), clamps cross-slope
 * to `+/- TILT_MAX (4%)` when `l2/l1 < 0.6`, and caps total slope magnitude at `PLANE_MAX (14%)`.
 */
std::array<double, 2> fitJunctionPlane(const std::vector<PlaneArm>& arms) {
  double a11 = 1e-3;
  double a12 = 0;
  double a22 = 1e-3;
  double b1 = 0;
  double b2 = 0;
  for (const PlaneArm& a : arms) {
    a11 += a.w * a.ux * a.ux;
    a12 += a.w * a.ux * a.uz;
    a22 += a.w * a.uz * a.uz;
    b1 += a.w * a.m * a.ux;
    b2 += a.w * a.m * a.uz;
  }
  // along the direction the arms say most about (v), and across it
  const double half = (a11 + a22) / 2;
  const double disc = std::sqrt(std::max(0.0, half * half - (a11 * a22 - a12 * a12)));
  const double l1 = half + disc;
  const double l2 = half - disc;
  double vx = l1 - a22;
  double vz = a12;
  if (std::abs(vx) + std::abs(vz) < 1e-9) {
    vx = a12;
    vz = l1 - a11;
  }
  const double vl = std::hypot(vx, vz);
  if (vl < 1e-9) {
    // (no direction stands out: arms all round, or none)
    vx = 1;
    vz = 0;
  } else {
    vx /= vl;
    vz /= vl;
  }
  const double along = (b1 * vx + b2 * vz) / l1;
  double across = l2 > 1e-6 ? (-b1 * vz + b2 * vx) / l2 : 0;
  const double say = l2 / l1;
  if (say < 0.12) across = 0;
  else if (say < 0.6) across = std::max(-TILT_MAX, std::min(TILT_MAX, across));
  double gx = along * vx - across * vz;
  double gz = along * vz + across * vx;
  const double gl = std::hypot(gx, gz);
  if (gl > PLANE_MAX) {
    gx *= PLANE_MAX / gl;
    gz *= PLANE_MAX / gl;
  }
  return {gx, gz};
}

}  // namespace fs::gen
