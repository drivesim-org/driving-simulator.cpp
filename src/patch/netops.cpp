// SPDX-License-Identifier: AGPL-3.0-only
/** The structural operations of a patch on the road network (see netops.h). */
#include "patch/netops.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

#include "core/geom.h"
#include "patch/apply.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"
#include "world/world.h"
#include "world/worldjson.h"

namespace fs::patch {

namespace {

double r2(double v) { return std::round(v * 100) / 100; }

/** the stations of what is on a road: kept up to `cut` by the first part, the rest moved back by `cut` for the second */
template <class T, class Station>
void partStations(std::vector<T>& first, std::vector<T>& second, double cut, Station station) {
  std::vector<T> keep, rest;
  for (T& v : first) {
    double& s = station(v);
    if (s < cut) {
      keep.push_back(v);
    } else {
      s -= cut;
      rest.push_back(v);
    }
  }
  first = std::move(keep);
  second = std::move(rest);
}

/** a flat list of entries of `stride` numbers whose first is the station */
void partFlat(std::optional<std::vector<double>>& first, std::optional<std::vector<double>>& second, double cut, size_t stride) {
  second.reset();
  if (!first) return;
  std::vector<double> keep, rest;
  for (size_t i = 0; i + stride <= first->size(); i += stride) {
    if ((*first)[i] < cut) {
      keep.insert(keep.end(), first->begin() + static_cast<long>(i), first->begin() + static_cast<long>(i + stride));
    } else {
      rest.insert(rest.end(), first->begin() + static_cast<long>(i), first->begin() + static_cast<long>(i + stride));
      rest[rest.size() - stride] -= cut;
    }
  }
  first = keep.empty() ? std::nullopt : std::optional<std::vector<double>>(std::move(keep));
  if (!rest.empty()) second = std::move(rest);
}

/** the stations of a road moved on by `by` (the second road of two made one) */
void shiftStations(EdgeJson& e, double by) {
  for (EdgeCrossingJson& x : e.x) x.s += by;
  if (e.cm)
    for (size_t i = 0; i + 4 <= e.cm->size(); i += 4) (*e.cm)[i] += by;
  if (e.bo)
    for (size_t i = 0; i + 5 <= e.bo->size(); i += 5) (*e.bo)[i] += by;
  for (auto& t : e.rt) std::get<1>(t) += by;
  for (size_t i = 0; i + 3 <= e.zs.size(); i += 3) {
    e.zs[i] += by;
    e.zs[i + 1] += by;
  }
}

void appendFlat(std::optional<std::vector<double>>& into, const std::optional<std::vector<double>>& more) {
  if (!more || more->empty()) return;
  if (!into) into = std::vector<double>();
  into->insert(into->end(), more->begin(), more->end());
}

double lineLen(const std::vector<double>& p) { return makePolyline(p).len; }

/** an arm of junction `n` on road `e` – which end of it (a loop: the first arm is its start) */
bool armOut(const EdgeJson& e, int n) { return e.a == n; }

}  // namespace

std::string netChunkOf(double x, double z) { return tileKey(gridIndex(x, CHUNK), gridIndex(z, CHUNK)); }

std::vector<double> netLine(const EdgeJson& e) { return e.q ? edgePoints(*e.q) : e.p; }

void netSetLine(EdgeJson& e, std::vector<double> p) {
  for (double& v : p) v = r2(v);
  e.p = std::move(p);
  e.q.reset();
}

std::string netLineHash(const std::vector<double>& p) {
  // FNV-1a over the places in centimetres
  uint64_t h = 1469598103934665603ull;
  for (double v : p) {
    const int64_t cm = static_cast<int64_t>(std::llround(v * 100));
    for (int i = 0; i < 8; i++) {
      h ^= static_cast<uint64_t>((cm >> (i * 8)) & 0xff);
      h *= 1099511628211ull;
    }
  }
  char buf[24];
  std::snprintf(buf, sizeof buf, "h:%016llx", static_cast<unsigned long long>(h));
  return buf;
}

double netArmAngle(const EdgeJson& e, bool fromA) {
  const std::vector<double> p = netLine(e);
  const size_t n = p.size() / 3;
  if (n < 2) return 0;
  const double nx = fromA ? p[0] : p[(n - 1) * 3];
  const double nz = fromA ? p[2] : p[(n - 1) * 3 + 2];
  double acc = 0, px = nx, pz = nz;
  for (size_t k = 1; k < n; k++) {
    const size_t i = fromA ? k : n - 1 - k;
    const double qx = p[i * 3], qz = p[i * 3 + 2];
    const double l = std::hypot(qx - px, qz - pz);
    if (acc + l >= 8) {
      const double t = (8 - acc) / l;
      px += (qx - px) * t;
      pz += (qz - pz) * t;
      break;
    }
    acc += l;
    px = qx;
    pz = qz;
  }
  return angleOf(px - nx, pz - nz);
}

void netReverse(EdgeJson& e) {
  std::vector<double> p = netLine(e);
  std::vector<double> r;
  r.reserve(p.size());
  for (size_t i = p.size() / 3; i-- > 0;) r.insert(r.end(), {p[i * 3], p[i * 3 + 1], p[i * 3 + 2]});
  const double len = lineLen(r);
  netSetLine(e, std::move(r));
  std::swap(e.a, e.b);
  std::swap(e.lf, e.lb);
  std::swap(e.mf, e.mb);
  std::swap(e.sl, e.sr);
  std::swap(e.xl, e.xr);
  std::swap(e.ca, e.cb);
  std::swap(e.tf, e.tb);
  e.zz = ((e.zz & 1) ? 2 : 0) | ((e.zz & 2) ? 1 : 0);
  // (2.4, lane u: the bus lanes go with their directions)
  e.bl = (e.bl & ~(BL_FORWARD | BL_BACKWARD)) | ((e.bl & BL_FORWARD) ? BL_BACKWARD : 0) | ((e.bl & BL_BACKWARD) ? BL_FORWARD : 0);
  for (EdgeCrossingJson& x : e.x) x.s = r2(len - x.s);
  std::reverse(e.x.begin(), e.x.end());
  if (e.cm)
    for (size_t i = 0; i + 4 <= e.cm->size(); i += 4) (*e.cm)[i] = r2(len - (*e.cm)[i]);
  if (e.bo)
    for (size_t i = 0; i + 5 <= e.bo->size(); i += 5) {
      (*e.bo)[i] = r2(len - (*e.bo)[i]);
      (*e.bo)[i + 1] = -(*e.bo)[i + 1];
    }
  for (auto& t : e.rt) {
    std::get<1>(t) = r2(len - std::get<1>(t));
    std::get<2>(t) = -std::get<2>(t);
  }
  for (size_t i = 0; i + 3 <= e.zs.size(); i += 3) {
    const double from = e.zs[i], to = e.zs[i + 1];
    e.zs[i] = r2(len - to);
    e.zs[i + 1] = r2(len - from);
    const int side = static_cast<int>(e.zs[i + 2]);
    e.zs[i + 2] = ((side & 1) ? 2 : 0) | ((side & 2) ? 1 : 0);
  }
}

NetEdit::NetEdit(WorldChunkJson& c, std::string k, std::unordered_map<int, EdgeJson>* base, int firstEdge) : chunk(c), key(std::move(k)), base_(base), firstEdge_(firstEdge) {
  for (size_t i = 0; i < chunk.edges.size(); i++) edgeAt_[chunk.edges[i].first] = i;
  for (size_t i = 0; i < chunk.nodes.size(); i++) nodeAt_[chunk.nodes[i].first] = i;
}

EdgeJson* NetEdit::edge(int id) {
  const auto it = edgeAt_.find(id);
  return it == edgeAt_.end() ? nullptr : &chunk.edges[it->second].second;
}

NodeJson* NetEdit::node(int id) {
  const auto it = nodeAt_.find(id);
  return it == nodeAt_.end() ? nullptr : &chunk.nodes[it->second].second;
}

long NetEdit::edgeIndex(int id) const {
  const auto it = edgeAt_.find(id);
  return it == edgeAt_.end() ? -1 : static_cast<long>(it->second);
}

long NetEdit::nodeIndex(int id) const {
  const auto it = nodeAt_.find(id);
  return it == nodeAt_.end() ? -1 : static_cast<long>(it->second);
}

void NetEdit::remember(int id) {
  touchedEdges.insert(id);
  if (!base_ || id >= firstEdge_ || base_->count(id)) return;
  if (const EdgeJson* e = edge(id)) base_->emplace(id, *e);
}

void NetEdit::killEdge(int id) {
  const auto it = edgeAt_.find(id);
  if (it == edgeAt_.end()) return;
  deadEdges_.insert(it->second);
  edgeAt_.erase(it);
  touchedEdges.insert(id);
}

void NetEdit::killNode(int id) {
  const auto it = nodeAt_.find(id);
  if (it == nodeAt_.end()) return;
  deadNodes_.insert(it->second);
  nodeAt_.erase(it);
  touchedNodes.insert(id);
  rearm_.erase(id);
  reroles_.erase(id);
}

EdgeJson& NetEdit::newEdge(int id, EdgeJson rec) {
  // (one made again – the same operation in a chunk read anew – replaces what was made before)
  if (EdgeJson* have = edge(id)) {
    *have = std::move(rec);
    return *have;
  }
  chunk.edges.emplace_back(id, std::move(rec));
  edgeAt_[id] = chunk.edges.size() - 1;
  touchedEdges.insert(id);
  return chunk.edges.back().second;
}

NodeJson& NetEdit::newNode(int id, double x, double y, double z) {
  NodeJson n;
  n.x = r2(x);
  n.y = r2(y);
  n.z = r2(z);
  n.t = CTRL_NONE;
  if (NodeJson* have = node(id)) {
    *have = n;
  } else {
    chunk.nodes.emplace_back(id, n);
    nodeAt_[id] = chunk.nodes.size() - 1;
  }
  touchedNodes.insert(id);
  rearm_.insert(id);
  reroles_.insert(id);
  madeNodes_.insert(id);
  return *node(id);
}

void NetEdit::endsTo(int n, double x, double y, double z, int newId) {
  for (auto& [id, e] : chunk.edges) {
    if (!edgeAt_.count(id) || (e.a != n && e.b != n)) continue;
    remember(id);
    std::vector<double> p = netLine(e);
    if (p.size() < 6) continue;
    if (e.a == n) {
      p[0] = x;
      if (y == y) p[1] = y;
      p[2] = z;
    }
    if (e.b == n) {
      const size_t l = p.size() - 3;
      p[l] = x;
      if (y == y) p[l + 1] = y;
      p[l + 2] = z;
    }
    if (newId >= 0) {
      if (e.a == n) e.a = newId;
      if (e.b == n) e.b = newId;
    }
    netSetLine(e, std::move(p));
    // (the junction at the other end: its arm leaves it at another angle)
    for (int end : {e.a, e.b})
      if (node(end)) rearm_.insert(end);
  }
}

// --- the operations ---------------------------------------------------------------------------------------

std::string NetEdit::del(int e) {
  EdgeJson* r = edge(e);
  if (!r) return NOT_HERE;
  remember(e);
  goneBase[e] = base_ && base_->count(e) ? base_->at(e) : *r;
  const int a = r->a, b = r->b;
  killEdge(e);
  goneEdges.insert(e);
  for (int n : {a, b}) {
    NodeJson* nd = node(n);
    if (!nd) continue;
    for (size_t k = nd->arms.size(); k-- > 0;) {
      if (nd->arms[k].e != e) continue;
      nd->arms.erase(nd->arms.begin() + static_cast<long>(k));
      if (k < nd->fr.size()) nd->fr.erase(nd->fr.begin() + static_cast<long>(k));
    }
    touchedNodes.insert(n);
    if (nd->arms.empty()) {
      killNode(n);
    } else {
      rearm_.insert(n);
      reroles_.insert(n);
    }
  }
  // (a turn into it that was forbidden is no turn any more)
  for (auto& [id, x] : chunk.edges) {
    if (!edgeAt_.count(id)) continue;
    bool any = false;
    for (size_t i = 0; i + 1 < x.bn.size(); i += 2) any = any || x.bn[i + 1] == e;
    if (!any) continue;
    remember(id);
    std::vector<int> keep;
    for (size_t i = 0; i + 1 < x.bn.size(); i += 2)
      if (x.bn[i + 1] != e) keep.insert(keep.end(), {x.bn[i], x.bn[i + 1]});
    x.bn = std::move(keep);
  }
  return "";
}

std::string NetEdit::geom(int e, std::vector<double> p) {
  EdgeJson* r = edge(e);
  if (!r) return NOT_HERE;
  if (p.size() < 6 || p.size() % 3 != 0) return "a centre line of fewer than two places";
  const std::vector<double> old = netLine(*r);
  if (old.size() < 6) return "the road has no centre line";
  // (its ends stay at its junctions: a junction is moved by itself)
  const size_t l = p.size() - 3, ol = old.size() - 3;
  for (int i = 0; i < 3; i++) {
    p[static_cast<size_t>(i)] = old[static_cast<size_t>(i)];
    p[l + static_cast<size_t>(i)] = old[ol + static_cast<size_t>(i)];
  }
  remember(e);
  netSetLine(*r, std::move(p));
  for (int end : {r->a, r->b})
    if (node(end)) {
      rearm_.insert(end);
      touchedNodes.insert(end);
    }
  return "";
}

std::string NetEdit::move(int n, double oldX, double oldZ, double x, double y, double z) {
  if (!key.empty() && netChunkOf(oldX, oldZ) != netChunkOf(x, z)) return "a junction moved into another piece of the map";
  NodeJson* nd = node(n);
  bool any = nd != nullptr;
  for (const auto& [id, e] : chunk.edges) any = any || (edgeAt_.count(id) && (e.a == n || e.b == n));
  if (!any) return NOT_HERE;
  if (nd) {
    nd->x = r2(x);
    nd->z = r2(z);
    if (y == y) nd->y = r2(y);
    touchedNodes.insert(n);
    rearm_.insert(n);
  }
  endsTo(n, x, y, z);
  return "";
}

std::string NetEdit::split(int e, double s, int newNodeId, int newEdgeId) {
  EdgeJson* r = edge(e);
  if (!r) return NOT_HERE;
  if (r->a == r->b) return "a road that comes back to its own junction";
  const std::vector<double> pts = netLine(*r);
  const Polyline3 pl = makePolyline(pts);
  if (!(s > 0.5 && s < pl.len - 0.5)) return "the place is at an end of the road";
  PolySample at;
  samplePolyline(pl, s, at);
  const size_t last = pts.size() - 3;
  if (!key.empty()) {
    const std::string k = netChunkOf(at.x, at.z);
    if (k != netChunkOf(pts[0], pts[2]) && k != netChunkOf(pts[last], pts[last + 2])) return "cut where neither of its ends' pieces of the map is";
  }
  std::vector<double> one, two;
  const size_t n = pts.size() / 3;
  for (size_t i = 0; i < n; i++)
    if (pl.cum[i] < s - 0.01) one.insert(one.end(), {pts[i * 3], pts[i * 3 + 1], pts[i * 3 + 2]});
  one.insert(one.end(), {at.x, at.y, at.z});
  two.insert(two.end(), {at.x, at.y, at.z});
  for (size_t i = 0; i < n; i++)
    if (pl.cum[i] > s + 0.01) two.insert(two.end(), {pts[i * 3], pts[i * 3 + 1], pts[i * 3 + 2]});
  remember(e);
  const int b = r->b;
  EdgeJson second = *r;
  second.a = newNodeId;
  second.ca = 0;
  r->b = newNodeId;
  r->cb = 0;
  netSetLine(*r, std::move(one));
  netSetLine(second, std::move(two));
  partStations(r->x, second.x, s, [](EdgeCrossingJson& x) -> double& { return x.s; });
  partFlat(r->cm, second.cm, s, 4);
  partFlat(r->bo, second.bo, s, 5);
  partStations(r->rt, second.rt, s, [](std::tuple<std::string, double, int>& t) -> double& { return std::get<1>(t); });
  {
    // (a stretch of zigzags over the cut: each part has its share)
    std::vector<double> keep, rest;
    for (size_t i = 0; i + 3 <= r->zs.size(); i += 3) {
      const double from = r->zs[i], to = r->zs[i + 1], side = r->zs[i + 2];
      if (from < s) keep.insert(keep.end(), {from, std::min(to, s), side});
      if (to > s) rest.insert(rest.end(), {r2(std::max(from, s) - s), r2(to - s), side});
    }
    r->zs = std::move(keep);
    second.zs = std::move(rest);
  }
  // the turns forbidden at its far end go with the second part; those into it there lead into the second part
  std::vector<int> keepBn, moveBn;
  for (size_t i = 0; i + 1 < r->bn.size(); i += 2) (r->bn[i] == b ? moveBn : keepBn).insert((r->bn[i] == b ? moveBn : keepBn).end(), {r->bn[i], r->bn[i + 1]});
  r->bn = std::move(keepBn);
  second.bn = std::move(moveBn);
  for (auto& [id, x] : chunk.edges) {
    if (!edgeAt_.count(id) || id == e) continue;
    for (size_t i = 0; i + 1 < x.bn.size(); i += 2)
      if (x.bn[i] == b && x.bn[i + 1] == e) {
        remember(id);
        x.bn[i + 1] = newEdgeId;
      }
  }
  newEdge(newEdgeId, std::move(second));
  if (NodeJson* nb = node(b)) {
    for (ArmJson& arm : nb->arms)
      if (arm.e == e) arm.e = newEdgeId;
    touchedNodes.insert(b);
  }
  NodeJson& mid = newNode(newNodeId, at.x, at.y, at.z);
  mid.arms = {ArmJson{e, ROLE_NONE, -1, 0}, ArmJson{newEdgeId, ROLE_NONE, -1, 0}};
  return "";
}

std::string NetEdit::join(int n) {
  NodeJson* nd = node(n);
  if (!nd) return NOT_HERE;
  if (nd->arms.size() != 2) return "not a junction of two roads";
  const int e1 = nd->arms[0].e, e2 = nd->arms[1].e;
  if (e1 == e2) return "a road that comes back to its own junction";
  EdgeJson* r1 = edge(e1);
  EdgeJson* r2p = edge(e2);
  if (!r1 || !r2p) return "a road of the junction is not in its piece of the map";
  const int keep = std::min(e1, e2), drop = std::max(e1, e2);
  EdgeJson k = *edge(keep), d = *edge(drop);
  const bool turned = k.b != n;
  if (turned) netReverse(k);
  if (d.a != n) netReverse(d);
  if (k.b != n || d.a != n) return "a road of the junction is not in its piece of the map";
  if (k.a == d.b) return "both roads lead to the same junction";
  const std::vector<double> kl = netLine(k), dl = netLine(d);
  if (kl.size() < 6 || dl.size() < 6) return "a road has no centre line";
  if (!key.empty() && (netChunkOf(kl[0], kl[2]) != key || netChunkOf(dl[dl.size() - 3], dl[dl.size() - 1]) != key || netChunkOf(nd->x, nd->z) != key))
    return "roads that reach into other pieces of the map";
  remember(keep);
  remember(drop);
  goneBase[drop] = base_ && base_->count(drop) ? base_->at(drop) : d;
  const double klen = lineLen(kl);
  std::vector<double> line = kl;
  line.insert(line.end(), dl.begin() + 3, dl.end());
  EdgeJson merged = k;
  netSetLine(merged, std::move(line));
  merged.b = d.b;
  merged.cb = d.cb;
  shiftStations(d, klen);
  merged.x.insert(merged.x.end(), d.x.begin(), d.x.end());
  appendFlat(merged.cm, d.cm);
  appendFlat(merged.bo, d.bo);
  merged.rt.insert(merged.rt.end(), d.rt.begin(), d.rt.end());
  merged.zs.insert(merged.zs.end(), d.zs.begin(), d.zs.end());
  merged.bn.clear();
  for (size_t i = 0; i + 1 < k.bn.size(); i += 2)
    if (k.bn[i] != n) merged.bn.insert(merged.bn.end(), {k.bn[i], k.bn[i + 1] == drop ? keep : k.bn[i + 1]});
  for (size_t i = 0; i + 1 < d.bn.size(); i += 2)
    if (d.bn[i] != n) merged.bn.insert(merged.bn.end(), {d.bn[i], d.bn[i + 1] == drop ? keep : d.bn[i + 1]});
  if (turned) netReverse(merged);
  *edge(keep) = std::move(merged);
  killEdge(drop);
  goneEdges.insert(drop);
  killNode(n);
  const int far = d.b;
  if (NodeJson* fb = node(far)) {
    for (ArmJson& arm : fb->arms)
      if (arm.e == drop) arm.e = keep;
    touchedNodes.insert(far);
  }
  for (auto& [id, x] : chunk.edges) {
    if (!edgeAt_.count(id) || id == keep) continue;
    for (size_t i = 0; i + 1 < x.bn.size(); i += 2)
      if (x.bn[i + 1] == drop) {
        remember(id);
        x.bn[i + 1] = keep;
      }
  }
  return "";
}

std::string NetEdit::weld(int d, int k, double kx, double kz) {
  if (d == k) return "a junction cannot be made one with itself";
  NodeJson* nd = node(d);
  NodeJson* nk = node(k);
  double dx = JS_NAN, dz = JS_NAN;
  if (nd) {
    dx = nd->x;
    dz = nd->z;
  }
  for (const auto& [id, e] : chunk.edges) {
    if (dx == dx || !edgeAt_.count(id) || (e.a != d && e.b != d)) continue;
    const std::vector<double> p = netLine(e);
    if (p.size() < 6) continue;
    const size_t at = e.a == d ? 0 : p.size() - 3;
    dx = p[at];
    dz = p[at + 2];
  }
  if (!(dx == dx)) return NOT_HERE;
  if (nk) {
    kx = nk->x;
    kz = nk->z;
  }
  if (!key.empty() && netChunkOf(dx, dz) != netChunkOf(kx, kz)) return "junctions in two pieces of the map";
  // the roads between the two go
  std::vector<int> between;
  for (const auto& [id, e] : chunk.edges)
    if (edgeAt_.count(id) && ((e.a == d && e.b == k) || (e.a == k && e.b == d))) between.push_back(id);
  for (int id : between) {
    EdgeJson* r = edge(id);
    remember(id);
    goneBase[id] = base_ && base_->count(id) ? base_->at(id) : *r;
    killEdge(id);
    goneEdges.insert(id);
    for (NodeJson* x : {nd, nk}) {
      if (!x) continue;
      for (size_t i = x->arms.size(); i-- > 0;)
        if (x->arms[i].e == id) {
          x->arms.erase(x->arms.begin() + static_cast<long>(i));
          if (i < x->fr.size()) x->fr.erase(x->fr.begin() + static_cast<long>(i));
        }
    }
  }
  // the arms of `d` with what they were (who gives way, the light, the stop line)
  std::vector<ArmJson> arms = nd ? nd->arms : std::vector<ArmJson>();
  const double ky = nk ? nk->y : JS_NAN;
  endsTo(d, kx, ky, kz, k);
  for (auto& [id, x] : chunk.edges) {
    if (!edgeAt_.count(id)) continue;
    bool any = false;
    for (size_t i = 0; i + 1 < x.bn.size(); i += 2) any = any || x.bn[i] == d;
    if (!any) continue;
    remember(id);
    for (size_t i = 0; i + 1 < x.bn.size(); i += 2)
      if (x.bn[i] == d) x.bn[i] = k;
  }
  if (nd) killNode(d);
  if (nk) {
    nk = node(k);
    for (const ArmJson& arm : arms)
      if (edgeAt_.count(arm.e)) nk->arms.push_back(arm);
    // (a road of this chunk at `d` whose junction's record is not here: an arm of its own)
    for (const auto& [id, e] : chunk.edges) {
      if (!edgeAt_.count(id) || (e.a != k && e.b != k)) continue;
      size_t have = 0, want = (e.a == k ? 1 : 0) + (e.b == k ? 1 : 0);
      for (const ArmJson& arm : nk->arms) have += arm.e == id ? 1 : 0;
      for (; have < want; have++) nk->arms.push_back(ArmJson{id, ROLE_NONE, -1, 0});
    }
    touchedNodes.insert(k);
    rearm_.insert(k);
    reroles_.insert(k);
  }
  return "";
}

std::string NetEdit::add(int id, EdgeJson rec, int a, int b, bool newA, bool newB) {
  std::vector<double> p = netLine(rec);
  if (p.size() < 6 || p.size() % 3 != 0) return "a road of fewer than two places";
  if (a == b) return "a road from a junction back to itself";
  // (its ends are where the operation says – the editor puts them on the junctions: a chunk that does not hold a
  //  junction's record has to make the same road of it)
  const size_t l = p.size() - 3;
  rec.a = a;
  rec.b = b;
  rec.ca = 0;
  rec.cb = 0;
  netSetLine(rec, p);
  newEdge(id, std::move(rec));
  for (int end = 0; end < 2; end++) {
    const int n = end == 0 ? a : b;
    const bool made = end == 0 ? newA : newB;
    const size_t at = end == 0 ? 0 : l;
    if (made) {
      NodeJson& nn = newNode(n, p[at], p[at + 1], p[at + 2]);
      nn.arms = {ArmJson{id, ROLE_NONE, -1, 0}};
    } else if (NodeJson* nn = node(n)) {
      nn->arms.push_back(ArmJson{id, ROLE_NONE, -1, 0});
      touchedNodes.insert(n);
      rearm_.insert(n);
      reroles_.insert(n);
    }
  }
  return "";
}

// --- a junction whose roads changed ------------------------------------------------------------------------

void NetEdit::sortArms(int n) {
  NodeJson* nd = node(n);
  if (!nd) return;
  std::vector<std::pair<double, ArmJson>> list;
  std::vector<int> seen;
  for (const ArmJson& arm : nd->arms) {
    const EdgeJson* e = edge(arm.e);
    if (!e) continue;
    // (a loop: its first arm is its start)
    const bool out = e->a == n && !(e->b == n && std::find(seen.begin(), seen.end(), arm.e) != seen.end());
    seen.push_back(arm.e);
    list.emplace_back(netArmAngle(*e, out), arm);
  }
  std::stable_sort(list.begin(), list.end(), [](const auto& p, const auto& q) { return p.first < q.first; });
  nd->arms.clear();
  for (auto& [ang, arm] : list) nd->arms.push_back(arm);
  nd->fr.assign(nd->arms.size(), 0);
}

void NetEdit::rolesOf(int n) {
  NodeJson* nd = node(n);
  if (!nd || nd->t == CTRL_MAP_END) return;
  struct Info {
    size_t i = 0;
    const EdgeJson* e = nullptr;
    bool approach = false, exit = false;
    double tier = 0, ang = 0;
  };
  std::vector<Info> arms;
  for (size_t i = 0; i < nd->arms.size(); i++) {
    const EdgeJson* e = edge(nd->arms[i].e);
    if (!e) return;
    Info f;
    f.i = i;
    f.e = e;
    const bool out = armOut(*e, n);
    // (traffic arriving here comes along the road towards its end at this junction)
    f.approach = out ? e->lb > 0 : e->lf > 0;
    f.exit = out ? e->lf > 0 : e->lb > 0;
    f.tier = e->c >= 0 && e->c < 15 ? CLASS_TIER[e->c] : 0;
    f.ang = netArmAngle(*e, out);
    arms.push_back(f);
  }
  // (lights stay as their controller has them; a road added there has no light and gives way)
  if (nd->t == CTRL_SIGNALS) {
    for (Info& a : arms)
      if (nd->arms[a.i].r == ROLE_NONE && a.approach && nd->arms[a.i].g < 0) nd->arms[a.i].r = ROLE_YIELD;
    return;
  }
  // ts:tools/mapgen/control.ts, step 2 (roles) – without the signs OpenStreetMap maps
  if (arms.size() <= 2) {
    nd->t = CTRL_NONE;
    for (ArmJson& a : nd->arms) a.r = ROLE_NONE;
    return;
  }
  std::vector<const Info*> approaches, exits, pub;
  bool roundabout = false, allOneWay = true;
  double maxTier = -1e9;
  for (const Info& a : arms) {
    if (a.approach) approaches.push_back(&a);
    if (a.exit) exits.push_back(&a);
    roundabout = roundabout || (a.e->f & EF_ROUNDABOUT) != 0;
    allOneWay = allOneWay && (a.e->lb == 0 || a.e->lf == 0);
    maxTier = std::max(maxTier, a.tier);
  }
  const double pubTier = std::min(2.0, maxTier);
  for (const Info& a : arms)
    if (a.tier >= pubTier) pub.push_back(&a);
  std::map<size_t, int> role;
  if (roundabout) {
    nd->t = CTRL_ROUNDABOUT;
    for (const Info* a : approaches) role[a->i] = (a->e->f & EF_ROUNDABOUT) ? ROLE_PRIORITY : ROLE_YIELD;
  } else if (allOneWay && approaches.size() == 2 && exits.size() == 1 && maxTier >= 2.5) {
    nd->t = CTRL_MERGE;
    const Info* ex = exits[0];
    const auto score = [&](const Info* a) { return a->tier * 2 - std::cos(a->ang - ex->ang) * 1.5 - ((a->e->f & EF_LINK) ? 3 : 0); };
    const bool first = score(approaches[0]) >= score(approaches[1]);
    role[(first ? approaches[0] : approaches[1])->i] = ROLE_PRIORITY;
    role[(first ? approaches[1] : approaches[0])->i] = ROLE_YIELD;
  } else if (approaches.size() <= 1) {
    nd->t = allOneWay ? CTRL_MERGE : CTRL_SIGNS;
    for (const Info* a : approaches) role[a->i] = ROLE_PRIORITY;
  } else {
    for (const Info* a : approaches)
      if (a->tier < pubTier) role[a->i] = ROLE_MINOR;
    std::vector<const Info*> pubApproaches;
    for (const Info* a : pub)
      if (a->approach) pubApproaches.push_back(a);
    bool inZone = true, equal = true;
    for (const Info* a : pub) {
      inZone = inZone && (a->e->z >= 20 || a->e->c == RESIDENTIAL || a->e->c == LIVING_STREET);
      equal = equal && a->tier == pub[0]->tier;
    }
    if (pub.size() <= 2) {
      nd->t = CTRL_SIGNS;
      for (const Info* a : pubApproaches) role[a->i] = ROLE_PRIORITY;
    } else if ((equal && pub[0]->tier <= 2) || (inZone && maxTier <= 3)) {
      nd->t = CTRL_RBL;
      for (const Info* a : pubApproaches) role[a->i] = ROLE_RBL;
    } else {
      nd->t = CTRL_SIGNS;
      // the pair of arms that makes the best road through (pickPriorityPair)
      double best = -1e300;
      const Info* p = pub[0];
      const Info* q = pub[1];
      for (size_t i = 0; i < pub.size(); i++)
        for (size_t j = i + 1; j < pub.size(); j++) {
          const Info* a = pub[i];
          const Info* b = pub[j];
          double score = (a->tier + b->tier) * 1.0 - std::cos(a->ang - b->ang) * 2.5;
          if (!a->e->n.empty() && a->e->n == b->e->n) score += 1.5;
          if (!a->e->r.empty() && a->e->r == b->e->r) score += 1.5;
          if (!((a->approach && b->exit) || (b->approach && a->exit))) score -= 3;
          if (score > best) {
            best = score;
            p = a;
            q = b;
          }
        }
      for (const Info* a : pubApproaches) role[a->i] = a == p || a == q ? ROLE_PRIORITY : ROLE_YIELD;
    }
  }
  for (const Info& a : arms) {
    const auto it = role.find(a.i);
    nd->arms[a.i].r = a.approach ? (it != role.end() ? it->second : ROLE_PRIORITY) : ROLE_NONE;
  }
}

void NetEdit::keepSet(const std::string& kind, int id, const Json& v) {
  if (!v.isObject()) return;
  if (kind == "node") {
    if (rearm_.count(id) && v.at("fr").isArray()) {
      std::vector<double> fr;
      for (const Json& r : v.at("fr").array) fr.push_back(r.asNum());
      keptCorners_[id] = std::move(fr);
    }
    return;
  }
  const EdgeJson* e = edge(id);
  if (!e) return;
  if (v.at("ca").isNumber() && rearm_.count(e->a)) keptCuts_[{id, true}] = v.at("ca").number;
  if (v.at("cb").isNumber() && rearm_.count(e->b)) keptCuts_[{id, false}] = v.at("cb").number;
}

void NetEdit::cutsOf(int n) {
  NodeJson* nd = node(n);
  if (!nd || nd->arms.empty()) return;
  // a small world of the junction and its roads – each with a junction of its own at its far end – whose cuts are
  // worked out as the map's build does (computeAllCuts); this junction's are taken over
  WorldJson w;
  NodeJson centre = *nd;
  centre.arms.clear();
  w.nodes.push_back(centre);
  for (size_t i = 0; i < nd->arms.size(); i++) {
    const EdgeJson* e = edge(nd->arms[i].e);
    if (!e || e->a == e->b) return;
    EdgeJson c = *e;
    c.q.reset();
    c.p = netLine(*e);
    if (c.p.size() < 6) return;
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
    c.x.clear();
    c.bn.clear();
    w.edges.push_back(std::move(c));
    w.nodes[0].arms.push_back(ArmJson{static_cast<int>(i), nd->arms[i].r, -1, nd->arms[i].sl});
  }
  try {
    computeAllCuts(w);
  } catch (...) {
    return;
  }
  nd->fr = w.nodes[0].fr;
  for (size_t i = 0; i < nd->arms.size(); i++) {
    const int id = nd->arms[i].e;
    remember(id);
    EdgeJson* e = edge(id);
    const double cut = e->a == n ? w.edges[i].ca : w.edges[i].cb;
    if (e->a == n) e->ca = cut;
    else e->cb = cut;
    // (a road shorter than its cuts keeps a sliver: as the build does)
    const double len = lineLen(netLine(*e));
    if (e->ca + e->cb > len - 0.2 && e->ca + e->cb > 0) {
      const double k = std::max(0.0, len - 0.2) / (e->ca + e->cb);
      e->ca = std::floor(e->ca * k * 100) / 100;
      e->cb = std::floor(e->cb * k * 100) / 100;
    }
  }
}

void NetEdit::finish() {
  // what is not of this chunk: a junction made here whose place lies in another, a road none of whose junctions is here
  if (!key.empty()) {
    for (int n : madeNodes_)
      if (const NodeJson* nd = node(n); nd && netChunkOf(nd->x, nd->z) != key) killNode(n);
    for (int id : std::set<int>(touchedEdges)) {
      const EdgeJson* e = edge(id);
      if (e && !node(e->a) && !node(e->b)) killEdge(id);
    }
  }
  for (int n : std::set<int>(rearm_)) {
    NodeJson* nd = node(n);
    if (!nd) continue;
    // (an arm whose road is not here, or no longer ends here, is none)
    for (size_t i = nd->arms.size(); i-- > 0;) {
      const EdgeJson* e = edge(nd->arms[i].e);
      if (!e || (e->a != n && e->b != n)) nd->arms.erase(nd->arms.begin() + static_cast<long>(i));
    }
    if (nd->arms.empty()) {
      killNode(n);
      continue;
    }
    touchedNodes.insert(n);
    sortArms(n);
    if (reroles_.count(n)) rolesOf(n);
    cutsOf(n);
    // (2.4, lane e: what a later operation set of its corners and its roads' cuts stays)
    if (const auto k = keptCorners_.find(n); k != keptCorners_.end() && k->second.size() == nd->arms.size()) nd->fr = k->second;
    for (const ArmJson& a : nd->arms)
      if (EdgeJson* e = edge(a.e))
        for (const bool atA : {true, false})
          if ((atA ? e->a : e->b) == n)
            if (const auto c = keptCuts_.find({a.e, atA}); c != keptCuts_.end()) (atA ? e->ca : e->cb) = c->second;
  }
  rearm_.clear();
  reroles_.clear();
  keptCuts_.clear();
  keptCorners_.clear();
  if (deadEdges_.empty() && deadNodes_.empty()) return;
  std::vector<std::pair<int, EdgeJson>> edges;
  edges.reserve(chunk.edges.size());
  for (size_t i = 0; i < chunk.edges.size(); i++)
    if (!deadEdges_.count(i)) edges.push_back(std::move(chunk.edges[i]));
  std::vector<std::pair<int, NodeJson>> nodes;
  nodes.reserve(chunk.nodes.size());
  for (size_t i = 0; i < chunk.nodes.size(); i++)
    if (!deadNodes_.count(i)) nodes.push_back(std::move(chunk.nodes[i]));
  chunk.edges = std::move(edges);
  chunk.nodes = std::move(nodes);
  deadEdges_.clear();
  deadNodes_.clear();
  edgeAt_.clear();
  nodeAt_.clear();
  for (size_t i = 0; i < chunk.edges.size(); i++) edgeAt_[chunk.edges[i].first] = i;
  for (size_t i = 0; i < chunk.nodes.size(); i++) nodeAt_[chunk.nodes[i].first] = i;
}

}  // namespace fs::patch

// --- the applier's part (PatchSet, patch/apply.h) ----------------------------------------------------------

namespace fs::patch {

namespace {
/** the first number of the lights patches make (2.3, lane A) */
int madeSignalsFrom(int mapNodes) { return std::max(4096, mapNodes / 50); }

std::string madeKey(const PatchDoc& d, const Op& o, size_t index) { return d.id + ":" + (o.id.empty() ? "#" + std::to_string(index) : o.id); }
}  // namespace

void PatchSet::numberNet() {
  netMadeIds_.clear();
  if (firstEdge < 0 || firstNode < 0) return;
  int edges = firstEdge, nodes = firstNode;
  // (2.3, lane A: lights a patch makes – numbers after every controller the map can have: a map has far fewer lights
  // than junctions – the map of northern Hesse 911 for 237 615 –, and the same number in every chunk)
  int signals = madeSignalsFrom(firstNode);
  for (const Loaded& l : patches) {
    const PatchDoc& d = *l.doc;
    for (size_t oi = 0; oi < d.ops.size(); oi++) {
      const Op& o = d.ops[oi];
      const std::string p = madeKey(d, o, oi);
      if (o.op == "split" && o.t.k == "edge") {
        netMadeIds_["n:" + p] = nodes++;
        netMadeIds_["e:" + p] = edges++;
      } else if (o.op == "add" && o.k == "edge") {
        netMadeIds_["e:" + p] = edges++;
        if (!o.v.at("a").isObject()) netMadeIds_["n:" + p + ".a"] = nodes++;
        if (!o.v.at("b").isObject()) netMadeIds_["n:" + p + ".b"] = nodes++;
      } else if (o.op == "add" && o.k == "signal") {
        netMadeIds_["s:" + p] = signals++;
      }
    }
  }
}

int PatchSet::madeNet(const std::string& kind, const std::string& p) {
  index();
  const auto it = netMadeIds_.find((kind == "node" ? "n:" : kind == "signal" ? "s:" : "e:") + p);
  return it == netMadeIds_.end() ? -1 : it->second;
}

Ref PatchSet::madeNetRef(const std::string& kind, int n) {
  index();
  Ref r;
  const std::string prefix = kind == "node" ? "n:" : kind == "signal" ? "s:" : "e:";
  for (const auto& [k, id] : netMadeIds_)
    if (id == n && k.rfind(prefix, 0) == 0) {
      r.k = kind;
      r.p = k.substr(2);
    }
  return r;
}

void PatchSet::applyStructure(NetEdit& ne, const At& at, const PatchDoc& d, const Op& o, bool here, const std::function<int(const Ref&)>& edgeOf, const std::function<int(const Ref&)>& nodeOf) {
  const std::string p = madeKey(d, o, static_cast<size_t>(at.op));
  const auto made = [&](const std::string& k) {
    const auto it = netMadeIds_.find(k);
    return it == netMadeIds_.end() ? -1 : it->second;
  };
  std::string r;
  bool conflict = false;
  std::string why;
  // --- 2.3, lane A: lights for a junction (editor/tools/turns.h) – the controller comes into the chunk of its junction ---
  if (o.op == "add" && o.k == "signal") {
    const int id = made("s:" + p);
    if (id < 0) {
      mark(at, OpState::Unsupported, "the map does not say how many junctions it has");
      return;
    }
    const int n = nodeOf(refFromJson(o.v.at("node")));
    NodeJson* nd = n >= 0 ? ne.node(n) : nullptr;
    if (!nd) {
      if (here) mark(at, OpState::Orphaned, "no such junction is there");
      return;
    }
    SignalControllerJson rec;
    {
      Json v = o.v;
      if (v.isObject()) v.object.erase("node");
      jsonParse(v.stringify(), rec);
    }
    bool have = false;
    for (auto& entry : ne.chunk.signals)
      if (entry.first == id) {
        entry.second = rec;
        have = true;
      }
    if (!have) ne.chunk.signals.emplace_back(id, std::move(rec));
    nd->sc = id;
    mark(at, OpState::Applied);
    return;
  }
  // --- 2.3, lane A: end ---
  if (o.op == "add") {
    const int id = made("e:" + p);
    if (id < 0) {
      mark(at, OpState::Unsupported, "the map does not say how many roads it has");
      return;
    }
    EdgeJson rec;
    {
      Json v = o.v;
      if (v.isObject()) {
        v.object.erase("a");
        v.object.erase("b");
      }
      jsonParse(v.stringify(), rec);
    }
    const bool newA = !o.v.at("a").isObject(), newB = !o.v.at("b").isObject();
    const int a = newA ? made("n:" + p + ".a") : nodeOf(refFromJson(o.v.at("a")));
    const int b = newB ? made("n:" + p + ".b") : nodeOf(refFromJson(o.v.at("b")));
    if (a < 0 || b < 0) {
      // (a junction it is to end at is not known here: it is not of this chunk, or it is gone)
      if ((a >= 0 && ne.node(a)) || (b >= 0 && ne.node(b))) mark(at, OpState::Orphaned, "a junction the new road ends at is not there");
      return;
    }
    r = ne.add(id, std::move(rec), a, b, newA, newB);
  } else if (o.t.k == "edge") {
    const int e = edgeOf(o.t);
    if (e < 0) {
      if (here) mark(at, OpState::Orphaned, e == -2 ? "more than one road there could be meant" : "no such road is there");
      return;
    }
    if (o.op == "del") {
      r = ne.del(e);
    } else if (o.op == "geom") {
      if (o.was.isString() && ne.edge(e) && o.was.str != netLineHash(netLine(*ne.edge(e)))) {
        conflict = true;
        why = "the centre line is not the one it was when edited";
      }
      r = ne.geom(e, o.p);
    } else if (o.op == "split") {
      const int nn = made("n:" + p), ne2 = made("e:" + p);
      if (nn < 0 || ne2 < 0) {
        mark(at, OpState::Unsupported, "the map does not say how many roads it has");
        return;
      }
      r = ne.split(e, o.v.at("s").asNum(), nn, ne2);
    } else {
      mark(at, OpState::Unsupported, "this game cannot apply '" + o.op + "' to a road");
      return;
    }
  } else if (o.t.k == "node") {
    const int n = nodeOf(o.t);
    if (n < 0) {
      if (here) mark(at, OpState::Orphaned, "no such junction is there");
      return;
    }
    if (o.op == "join") {
      r = ne.join(n);
    } else if (o.op == "weld") {
      const Ref into = refFromJson(o.v.at("into"));
      const int k = nodeOf(into);
      if (k < 0 || into.at.size() < 2) {
        if (ne.node(n)) mark(at, OpState::Orphaned, "the junction it is to be made one with is not there");
        return;
      }
      r = ne.weld(n, k, into.at[0], into.at[1]);
    } else {
      mark(at, OpState::Unsupported, "this game cannot apply '" + o.op + "' to a junction");
      return;
    }
  } else {
    mark(at, OpState::Unsupported, "this game cannot apply '" + o.op + "' to '" + o.t.k + "'");
    return;
  }
  if (r == NetEdit::NOT_HERE) {
    if (here) mark(at, OpState::Orphaned, o.t.k == "node" ? "no such junction is there" : "no such road is there");
    return;
  }
  if (!r.empty()) {
    mark(at, OpState::Unsupported, r);
    return;
  }
  mark(at, conflict ? OpState::Conflict : OpState::Applied, why);
}

}  // namespace fs::patch
