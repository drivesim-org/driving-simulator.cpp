// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Validation (docs/EDITOR.md 4.8, slice R6; lane D) – the checks, their memory of what they saw, and the fixes.
 */
#include "editor/validate.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <optional>

#include "editor/tools/junction.h"
#include "editor/tools/road.h"
#include "editor/tools/section.h"
#include "editor/tools/sign.h"
#include "editor/tools/terrain.h"  // (lane C, R5)
#include "patch/assets.h"  // (2.6 lane x)
#include "editor/tools/baked.h"  // (2.6 lane x, second pass)
#include "editor/tools/building.h"  // (2.8.0: shiftBuilding algorithmic fix)
#include "editor/tools/signal.h"
#include "patch/arearules.h"
#include "patch/content.h"
#include "patch/garage.h"  // (2.6 lane x: lane g's garages)
#include "world/cutsanew.h"
#include "patch/netops.h"
#include "platform/plat.h"
#include "spatial/grid.h"

namespace fs::ed {

namespace {

// --- small helpers -------------------------------------------------------------------------------------------------

struct Fp {
  uint64_t h = 1469598103934665603ull;
  void add(uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); }
  void num(double d) {
    uint64_t b = 0;
    std::memcpy(&b, &d, sizeof b);
    add(b);
  }
  void str(const std::string& s) { add(std::hash<std::string>{}(s)); }
};

double vcm(double v) { return std::round(v * 100) / 100; }
/** down to a quarter of a metre */
double quarterDown(double v) { return std::floor(v * 4 + 1e-6) / 4; }

std::string nameOf(const Edge& e) { return !e.name.empty() ? e.name : e.ref; }

/** a road that is driven (a footway made of two pavements, a closed road: not) */
bool driven(const Edge& e) { return e.lanesF + e.lanesB > 0 && (e.no & NO_ALL) == 0 && e.width > 0.5 && e.a && e.b; }

std::string baseOf(const std::string& plate) { return plate.substr(0, plate.find(':')); }

/** a supplementary plate (Zusatzzeichen 1000 … 1099): what the post says holds only so far */
bool supplementary(const std::string& plate) {
  const std::string b = baseOf(plate);
  if (b.size() < 4 || b[0] != '1' || b[1] != '0') return false;
  for (size_t i = 0; i < 4; i++)
    if (b[i] < '0' || b[i] > '9') return false;
  return true;
}

double numberAfter(const std::string& s, size_t from) {
  if (from >= s.size()) return 0;
  double v = 0;
  bool any = false;
  for (size_t i = from; i < s.size() && s[i] >= '0' && s[i] <= '9'; i++) {
    v = v * 10 + (s[i] - '0');
    any = true;
  }
  return any ? v : 0;
}

/** the tiles' keys a box lies in */
std::vector<std::string> tileKeys(double minX, double minZ, double maxX, double maxZ) {
  std::vector<std::string> out;
  const int x0 = gridIndex(minX, TILE), x1 = gridIndex(maxX, TILE), z0 = gridIndex(minZ, TILE), z1 = gridIndex(maxZ, TILE);
  if (x1 - x0 > 8 || z1 - z0 > 8) return out;
  for (int ix = x0; ix <= x1; ix++)
    for (int iz = z0; iz <= z1; iz++) out.push_back(tileKey(ix, iz));
  return out;
}

/** the road a place stands at: the nearest centre line within `reach` on its level (null: none) */
const Edge* roadAt(const World& w, double x, double y, double z, double reach, const std::function<bool(const Edge&)>& may, PolyProjection& proj, PolySample& at) {
  const Edge* best = nullptr;
  double bestD2 = reach * reach;
  w.edgesInBox(x - reach, z - reach, x + reach, z + reach, [&](const Edge& e) {
    if (!may(e)) return;
    PolyProjection p;
    projectOnPolyline(e.pl, x, z, p);
    if (p.d2 >= bestD2) return;
    PolySample s;
    samplePolyline(e.pl, p.s, s);
    // (a road on another level – a bridge overhead – is not the one it stands at)
    if (y == y && std::abs(s.y - y) > 4) return;
    bestD2 = p.d2;
    best = &e;
    proj = p;
    at = s;
  });
  return best;
}

// --- fingerprints: what the checks read of a road, a junction, a tile ----------------------------------------------

uint64_t edgeFp(const Edge& e) {
  Fp f;
  f.add(reinterpret_cast<uintptr_t>(&e));
  f.add(static_cast<uint64_t>(e.id));
  for (double v : {e.len, e.width, e.laneW, e.margin, e.marginL, e.marginR, e.swL, e.swR, e.maxF, e.maxB, e.cutA, e.cutB}) f.num(v);
  for (int v : {e.lanesF, e.lanesB, e.layer, e.flags, e.no, e.zone, e.median, e.cls, e.a ? e.a->id : -1, e.b ? e.b->id : -1}) f.add(static_cast<uint64_t>(v));
  if (e.pl.pts.size() >= 6) {
    const size_t l = e.pl.pts.size() - 3;
    for (double v : {e.pl.pts[0], e.pl.pts[2], e.pl.pts[l], e.pl.pts[l + 2], static_cast<double>(e.pl.pts.size())}) f.num(v);
  }
  f.str(e.name);
  f.str(e.ref);
  return f.h;
}

uint64_t nodeFp(const World& w, const Node& n) {
  Fp f;
  f.add(reinterpret_cast<uintptr_t>(&n));
  for (double v : {n.x, n.z}) f.num(v);
  for (int v : {n.id, n.ctrl, n.sc, n.dark ? 1 : 0, n.stub ? 1 : 0}) f.add(static_cast<uint64_t>(v));
  for (const Arm* a : n.arms) {
    if (!a->edge) continue;
    for (int v : {a->edge->id, a->role, a->isApproach ? 1 : 0, a->isExit ? 1 : 0, a->out ? 1 : 0}) f.add(static_cast<uint64_t>(v));
    for (double v : {a->stopS, a->cut, a->swL, a->swR, a->edge->width}) f.num(v);
    for (const Arm* to : n.arms)
      if (to->edge && w.isBanned(a->edge->id, n.id, to->edge->id)) f.add(static_cast<uint64_t>(to->edge->id) * 31 + 7);
  }
  return f.h;
}

uint64_t tileFp(const LoadedTile& t) {
  Fp f;
  f.add(reinterpret_cast<uintptr_t>(&t));
  for (const SignPost& s : t.header.signs) {
    for (double v : {s.x, s.z, s.yaw}) f.num(v);
    f.add(static_cast<uint64_t>(s.ed));
    for (const std::string& p : s.s) f.str(p);
    if (s.b)
      for (const std::string& p : *s.b) f.str("b" + p);
  }
  for (const TileObject& o : t.header.objects) {
    for (double v : {o.x, o.z}) f.num(v);
    f.add(static_cast<uint64_t>(o.ed));
    f.str(o.k);
  }
  // (lane C, R5: its terrain's heights – the ground may lie above a road after a change)
  {
    double a = 0, b = 0;
    for (size_t i = 0; i < t.heights.size(); i++) {
      a += t.heights[i];
      b += t.heights[i] * static_cast<double>(i % 257 + 1);
    }
    f.num(a);
    f.num(b);
  }
  return f.h;
}

/** what makes a finding a finding (to see whether a check found anything new) */
std::string signature(const std::vector<Finding>& list) {
  std::string out;
  for (const Finding& f : list) {
    out += f.id + "|" + std::to_string(std::lround(f.x * 10)) + "," + std::to_string(std::lround(f.z * 10)) + "|" + std::to_string(std::lround(f.n * 100)) + "," + std::to_string(std::lround(f.m * 100)) + "|" + std::to_string(f.index);
    for (const std::string& x : f.fixes) out += "+" + x;
    out += ";";
  }
  return out;
}

int kindOrder(const std::string& kind) {
  const std::vector<std::string>& all = findingKinds();
  const auto it = std::find(all.begin(), all.end(), kind);
  return static_cast<int>(it - all.begin());
}

// --- the checks of a road ------------------------------------------------------------------------------------------

constexpr double STEP = 4;
// (the section model's sides are -1 left, +1 right of a → b; a finding's are +1 left, -1 right: `side(-f.side)`)

struct Run {
  int last = -10, len = 0, best = 0;
  double val = 0, bestVal = 0, sx = 0, sz = 0, bx = 0, bz = 0;
  int side2 = 0, bestSide2 = 0;
};

std::vector<Finding> checkEdge(const World& w, const Edge& e) {
  std::vector<Finding> out;
  if (!driven(e)) return out;
  const Json rec = roadRecord(e);
  const Section sec = sectionOf(rec);
  // --- lanes that do not fit in the carriageway, or do not fill it ---
  {
    const int lanes = std::max(1, e.lanesF + e.lanesB);
    const double need = e.laneW * lanes, room = sec.laneRoom;
    PolySample mid;
    samplePolyline(e.pl, e.len / 2, mid);
    Finding f;
    f.edge = e.id;
    f.road = nameOf(e);
    f.x = mid.x;
    f.z = mid.z;
    f.n = vcm(need);
    f.m = vcm(room);
    if (e.laneW > 0 && need > room + 0.5) {
      f.kind = "roadNarrow";
      // (lanes of less than 2.25 m: the road is too narrow, not the lanes too wide)
      f.fixes = room / lanes < 2.25 ? std::vector<std::string>{"widen", "shareLanes"} : std::vector<std::string>{"shareLanes", "widen"};
      f.sure = true;
    } else if (e.laneW > 0 && need < room - 1.5) {
      f.kind = "lanesWide";
      f.fixes = {"shareLanes"};
      f.sure = true;
    }
    if (!f.kind.empty()) {
      f.id = f.kind + ":" + std::to_string(e.id);
      out.push_back(std::move(f));
    }
  }
  // --- 2.8.0: excessively steep vertical grade (> 18% over >= 3 m) on multi-point road polylines ---
  if (e.pl.pts.size() >= 9 && e.len >= 6.0) {
    const size_t nv = e.pl.pts.size() / 3;
    const double y0 = e.pl.pts[1], y1 = e.pl.pts[(nv - 1) * 3 + 1];
    const double overallGrade = std::abs(y1 - y0) / std::max(1.0, e.len);
    double maxGrade = 0.0, sx = 0.0, sz = 0.0;
    for (size_t i = 0; i + 1 < nv; i++) {
      const double dx = e.pl.pts[(i + 1) * 3] - e.pl.pts[i * 3];
      const double dy = e.pl.pts[(i + 1) * 3 + 1] - e.pl.pts[i * 3 + 1];
      const double dz = e.pl.pts[(i + 1) * 3 + 2] - e.pl.pts[i * 3 + 2];
      const double ds = std::hypot(dx, dz);
      if (ds < 3.0) continue;
      const double grade = std::abs(dy) / ds;
      if (grade > maxGrade) {
        maxGrade = grade;
        sx = (e.pl.pts[i * 3] + e.pl.pts[(i + 1) * 3]) * 0.5;
        sz = (e.pl.pts[i * 3 + 2] + e.pl.pts[(i + 1) * 3 + 2]) * 0.5;
      }
    }
    if (maxGrade > 0.18 && overallGrade < maxGrade * 0.8) {
      Finding f;
      f.kind = "steepSlope";
      f.edge = e.id;
      f.road = nameOf(e);
      f.x = vcm(sx);
      f.z = vcm(sz);
      f.n = std::round(maxGrade * 100.0);
      f.m = std::round(overallGrade * 100.0);
      f.suggested = "smoothSlope";
      f.id = "steepSlope:" + std::to_string(e.id);
      out.push_back(std::move(f));
    }
  }
  // --- along the road: its pavements over another carriageway or pavement, another road on top of it ---
  const double hw = e.width / 2;
  const double reach = hw + std::max(e.swL, e.swR) + 16;
  std::vector<const Edge*> near;
  w.edgesInBox(e.minX - reach, e.minZ - reach, e.maxX + reach, e.maxZ + reach, [&](const Edge& b) {
    if (&b != &e && driven(b) && b.layer == e.layer && ((b.flags ^ e.flags) & (EF_BRIDGE | EF_TUNNEL)) == 0) near.push_back(&b);
  });
  if (near.empty()) return out;
  std::map<uint64_t, Run> runs;
  const auto hit = [&](uint64_t key, int i, double val, bool lowest, double x, double z, int side2) {
    Run& r = runs[key];
    if (r.last != i - 1) {
      r.len = 0;
      r.val = lowest ? 1e9 : -1e9;
      r.sx = r.sz = 0;
    }
    r.last = i;
    r.len++;
    r.val = lowest ? std::min(r.val, val) : std::max(r.val, val);
    r.sx += x;
    r.sz += z;
    r.side2 = side2;
    if (r.len > r.best) {
      r.best = r.len;
      r.bestVal = r.val;
      r.bx = r.sx / r.len;
      r.bz = r.sz / r.len;
      r.bestSide2 = side2;
    }
  };
  const double from = e.cutA + 3, to = e.len - e.cutB - 3;
  int i = 0;
  PolySample p, q;
  PolyProjection pr;
  for (double s = from; s <= to; s += STEP, i++) {
    samplePolyline(e.pl, s, p);
    const double nx = p.tz, nz = -p.tx;
    for (const Edge* bp : near) {
      const Edge& b = *bp;
      const double r = b.width / 2 + std::max(b.swL, b.swR) + hw + std::max(e.swL, e.swR) + 2;
      if (p.x < b.minX - r || p.x > b.maxX + r || p.z < b.minZ - r || p.z > b.maxZ + r) continue;
      // (at a junction they share, the corners are the junction's)
      bool skip = false;
      for (const Node* shared : {e.a, e.b})
        if (shared && (shared == b.a || shared == b.b) && std::hypot(p.x - shared->x, p.z - shared->z) < 15 + std::max({e.cutA, e.cutB, b.cutA, b.cutB})) skip = true;
      if (skip) continue;
      projectOnPolyline(b.pl, p.x, p.z, pr);
      if (pr.s < b.cutA + 1 || pr.s > b.len - b.cutB - 1) continue;
      samplePolyline(b.pl, pr.s, q);
      if (std::abs(q.y - p.y) > 3) continue;
      const double cosA = std::abs(p.tx * q.tx + p.tz * q.tz);
      if (cosA < 0.85) continue;
      const double oB = (q.x - p.x) * nx + (q.z - p.z) * nz;
      const double hwB = b.width / 2 / cosA;
      if (std::abs(oB) > reach + hwB + 10) continue;
      // a pavement of this road on the other's carriageway
      for (int sd : {1, -1}) {
        const double sw = sd > 0 ? e.swL : e.swR;
        if (sw < 0.3) continue;
        const double lo = sd > 0 ? hw : -(hw + sw), hi = sd > 0 ? hw + sw : -hw;
        const double ov = std::min(hi, oB + hwB) - std::max(lo, oB - hwB);
        if (ov <= 0.2) continue;
        const double fit = sd > 0 ? (oB - hwB) - hw : -hw - (oB + hwB);
        // (the carriageways themselves overlap: not a pavement's fault)
        if (fit < -0.3) continue;
        hit(static_cast<uint64_t>(b.id) * 8 + (sd > 0 ? 1 : 0), i, std::max(0.0, fit), true, p.x + nx * sd * (hw + sw / 2), p.z + nz * sd * (hw + sw / 2), 0);
      }
      // a pavement of this road on one of the other's (each pair once)
      if (e.id < b.id) {
        const int sd = oB > 0 ? 1 : -1;
        const double swE = sd > 0 ? e.swL : e.swR;
        const double lb = (p.x - q.x) * q.tz + (p.z - q.z) * -q.tx;
        const int sideB = lb > 0 ? 1 : -1;
        const double swB = sideB > 0 ? b.swL : b.swR;
        if (swE >= 0.3 && swB >= 0.3) {
          const double lo = sd > 0 ? hw : -(hw + swE), hi = sd > 0 ? hw + swE : -hw;
          const double blo = oB > 0 ? oB - hwB - swB / cosA : oB + hwB, bhi = oB > 0 ? oB - hwB : oB + hwB + swB / cosA;
          const double ov = std::min(hi, bhi) - std::max(lo, blo);
          if (ov > 0.2) hit(static_cast<uint64_t>(b.id) * 8 + 2 + (sd > 0 ? 1 : 0), i, ov, false, p.x + nx * sd * (hw + swE), p.z + nz * sd * (hw + swE), sideB);
        }
        // the other road on top of this one
        if (cosA > 0.95 && std::abs(oB) < std::max(1.0, std::min(e.width, b.width) / 2)) hit(static_cast<uint64_t>(b.id) * 8 + 4, i, std::abs(oB), true, (p.x + q.x) / 2, (p.z + q.z) / 2, 0);
      }
    }
  }
  for (const auto& [key, r] : runs) {
    if (r.best < 3) continue;
    const Edge* b = w.edges[static_cast<int64_t>(key / 8)];
    if (!b) continue;
    const int what = static_cast<int>(key % 8);
    Finding f;
    f.x = r.bx;
    f.z = r.bz;
    f.edge = e.id;
    f.other = b->id;
    f.road = nameOf(e);
    f.otherRoad = nameOf(*b);
    if (what < 2) {
      const int sd = what == 1 ? 1 : -1;
      const double walk = sec.side(-sd).walk;
      if (walk < 0.3) continue;
      const double outer = (sd > 0 ? e.swL : e.swR) - walk;
      f.kind = "walkOverRoad";
      f.side = sd;
      f.n = vcm(walk);
      f.m = quarterDown(r.bestVal - outer);
      f.fixes = f.m >= 1.0 && f.m < walk - 0.05 ? std::vector<std::string>{"narrowWalk", "dropWalk"} : std::vector<std::string>{"dropWalk"};
      f.sure = true;
      f.id = "walkOverRoad:" + std::to_string(e.id) + ":" + std::to_string(sd) + ":" + std::to_string(b->id);
    } else if (what < 4) {
      const int sd = what == 3 ? 1 : -1;
      const double walkE = sec.side(-sd).walk;
      const Section other = sectionOf(roadRecord(*b));
      const double walkB = other.side(-r.bestSide2).walk;
      if (walkE < 0.3 || walkB < 0.3) continue;
      const double cut = r.bestVal / 2 + 0.1;
      f.kind = "walkOverWalk";
      f.side = sd;
      f.otherSide = r.bestSide2;
      f.n = quarterDown(walkE - cut);
      f.m = quarterDown(walkB - cut);
      f.sure = f.n >= 1.0 && f.m >= 1.0;
      f.fixes = f.sure ? std::vector<std::string>{"shareWalks", "dropWalk"} : std::vector<std::string>{"dropWalk"};
      f.id = "walkOverWalk:" + std::to_string(e.id) + ":" + std::to_string(sd) + ":" + std::to_string(b->id);
    } else {
      // the shorter one is the one to go
      const bool thisGoes = e.len < b->len || (e.len == b->len && e.id > b->id);
      const Edge& goes = thisGoes ? e : *b;
      const Edge& stays = thisGoes ? *b : e;
      f.kind = "roadsOnTop";
      f.edge = goes.id;
      f.other = stays.id;
      f.road = nameOf(goes);
      f.otherRoad = nameOf(stays);
      f.n = vcm(r.best * STEP);
      f.fixes = {"delRoad"};
      f.suggested = "separateRoads";
      f.sure = false;
      f.id = "roadsOnTop:" + std::to_string(std::min(e.id, b->id)) + ":" + std::to_string(std::max(e.id, b->id));
    }
    out.push_back(std::move(f));
  }
  return out;
}

// --- the checks of a junction --------------------------------------------------------------------------------------

/** the posts by an arm that its traffic reads, within reach of its line: (tile, place in its list) */
void armPosts(const TileManager& tm, const Node& n, const Arm& arm, const std::function<void(const LoadedTile&, size_t)>& visit) {
  const Edge& e = *arm.edge;
  const bool forward = !arm.out;
  const double line = std::max(arm.stopS, arm.cut);
  const double r = line + 40;
  for (const std::string& key : tileKeys(n.x - r, n.z - r, n.x + r, n.z + r)) {
    const auto it = tm.tiles.find(key);
    if (it == tm.tiles.end()) continue;
    const LoadedTile& tile = *it->second;
    for (size_t k = 0; k < tile.header.signs.size(); k++) {
      const SignPost& p = tile.header.signs[k];
      if (std::abs(p.x - n.x) > r || std::abs(p.z - n.z) > r) continue;
      PolyProjection proj;
      projectOnPolyline(e.pl, p.x, p.z, proj);
      const double fromNode = arm.out ? proj.s : e.len - proj.s;
      if (fromNode > line + 30 || proj.d2 > (e.width / 2 + 6) * (e.width / 2 + 6)) continue;
      PolySample ps;
      samplePolyline(e.pl, proj.s, ps);
      if ((ps.tx * std::sin(p.yaw) + ps.tz * std::cos(p.yaw) > 0) != forward) continue;
      visit(tile, k);
    }
  }
}

bool priorityFamily(const std::string& plate) {
  const std::string b = baseOf(plate);
  return b == "205" || b == "206" || b == "301" || b == "306";
}

/** are the tiles round a junction loaded (its signs are known)? */
bool tilesAround(const TileManager& tm, const Node& n, double r) {
  for (const std::string& key : tileKeys(n.x - r, n.z - r, n.x + r, n.z + r))
    if (!tm.tiles.count(key)) return false;
  return true;
}

std::vector<Finding> checkNode(const World& w, const TileManager* tm, const Node& n) {
  std::vector<Finding> out;
  if (n.stub || n.arms.empty()) return out;
  std::vector<const Arm*> arms;
  for (const Arm* a : n.arms)
    if (a->edge && driven(*a->edge)) arms.push_back(a);
  const auto base = [&](const std::string& kind) {
    Finding f;
    f.kind = kind;
    f.node = n.id;
    f.x = n.x;
    f.z = n.z;
    return f;
  };
  // --- where a road goes on into another: kerbs and pavements that do not meet ---
  if (n.arms.size() == 2 && arms.size() == 2 && arms[0]->edge != arms[1]->edge) {
    const Arm& A = *arms[0];
    const Arm& B = *arms[1];
    const Edge& ea = *A.edge;
    const Edge& eb = *B.edge;
    const bool same = (!ea.name.empty() && ea.name == eb.name) || (ea.name.empty() && !ea.ref.empty() && ea.ref == eb.ref);
    // the one to be changed: the shorter (of two alike: the later)
    const bool aChanges = ea.len < eb.len || (ea.len == eb.len && ea.id > eb.id);
    if (ea.lanesF + ea.lanesB == eb.lanesF + eb.lanesB && std::abs(ea.width - eb.width) > 1.0) {
      Finding f = base("kerbJump");
      const Edge& t = aChanges ? ea : eb;
      const Edge& o = aChanges ? eb : ea;
      f.edge = t.id;
      f.other = o.id;
      f.road = nameOf(t);
      f.otherRoad = nameOf(o);
      f.n = vcm(std::abs(ea.width - eb.width) / 2);
      f.m = vcm(o.width);
      f.fixes = {"matchWidth"};
      f.sure = same;
      f.id = "kerbJump:" + std::to_string(n.id);
      out.push_back(std::move(f));
    }
    if (same) {
      // going through from A to B: on the left A's arm-right and B's arm-left, on the right A's arm-left and B's arm-right
      struct Pair {
        double a, b;
        int sideA, sideB;
      };
      const Pair pairs[2] = {{A.swR, B.swL, A.out ? -1 : 1, B.out ? 1 : -1}, {A.swL, B.swR, A.out ? 1 : -1, B.out ? -1 : 1}};
      for (int k = 0; k < 2; k++) {
        const Pair& pp = pairs[k];
        const bool aLacks = pp.a < 0.3 && pp.b >= 1.0, bLacks = pp.b < 0.3 && pp.a >= 1.0;
        if (!aLacks && !bLacks) continue;
        Finding f = base("walkGap");
        const Edge& t = aLacks ? ea : eb;
        const Edge& o = aLacks ? eb : ea;
        f.edge = t.id;
        f.other = o.id;
        f.road = nameOf(t);
        f.otherRoad = nameOf(o);
        f.side = aLacks ? pp.sideA : pp.sideB;
        f.n = vcm(aLacks ? pp.b : pp.a);
        f.fixes = {"carryWalk"};
        f.sure = true;
        f.id = "walkGap:" + std::to_string(n.id) + ":" + std::to_string(k);
        out.push_back(std::move(f));
      }
    }
  }
  // --- a junction that cannot be left, an arm from which every way on is forbidden ---
  if (!arms.empty()) {
    std::vector<const Arm*> in, outs;
    for (const Arm* a : arms) {
      if (a->isApproach) in.push_back(a);
      if (a->isExit) outs.push_back(a);
    }
    if (!in.empty() && outs.empty()) {
      Finding f = base("noWayOut");
      const Arm* pick = in[0];
      for (const Arm* a : in)
        if (a->edge->len < pick->edge->len) pick = a;
      f.edge = pick->edge->id;
      f.road = nameOf(*pick->edge);
      f.arm = pick->idx;
      f.fixes = {"twoWay"};
      f.sure = in.size() == 1;
      f.id = "noWayOut:" + std::to_string(n.id);
      out.push_back(std::move(f));
    } else if (!outs.empty() && arms.size() >= 2) {
      for (const Arm* a : in) {
        bool any = false;
        for (const Arm* x : outs)
          if (x != a && !w.isBanned(a->edge->id, n.id, x->edge->id)) any = true;
        if (any) continue;
        // (none – or only turning round: was anything forbidden at all?)
        bool banned = false;
        for (const Arm* x : outs)
          if (x != a && w.isBanned(a->edge->id, n.id, x->edge->id)) banned = true;
        if (!banned) continue;
        Finding f = base("noTurn");
        f.edge = a->edge->id;
        f.road = nameOf(*a->edge);
        f.arm = a->idx;
        f.fixes = {"allowTurns"};
        f.sure = true;
        f.id = "noTurn:" + std::to_string(n.id) + ":" + std::to_string(a->edge->id);
        out.push_back(std::move(f));
      }
    }
  }
  // --- a road that ends just short of another ---
  if (n.arms.size() == 1 && arms.size() == 1) {
    const Arm& arm = *arms[0];
    const Edge& e = *arm.edge;
    const Node* far = e.a == &n ? e.b : e.a;
    // the nearest junction to make it one with
    const Node* weld = nullptr;
    double bestN = 8;
    w.nodesInBox(n.x - 8, n.z - 8, n.x + 8, n.z + 8, [&](const Node& o) {
      if (&o == &n || &o == far || o.stub) return;
      if (patch::netChunkOf(o.x, o.z) != patch::netChunkOf(n.x, n.z)) return;
      const double d = std::hypot(o.x - n.x, o.z - n.z);
      if (d < bestN) {
        bestN = d;
        weld = &o;
      }
    });
    // the road it points at
    const Edge* road = nullptr;
    double bestGap = 5, at = 0;
    w.edgesInBox(n.x - 20, n.z - 20, n.x + 20, n.z + 20, [&](const Edge& b) {
      if (&b == &e || !driven(b) || b.layer != e.layer || b.a == &n || b.b == &n) return;
      PolyProjection p;
      projectOnPolyline(b.pl, n.x, n.z, p);
      if (p.s < 1 || p.s > b.len - 1) return;
      PolySample s;
      samplePolyline(b.pl, p.s, s);
      if (std::abs(s.y - n.y) > 3) return;
      const double d = std::sqrt(p.d2);
      const double gap = d - b.width / 2;
      if (gap > bestGap || gap < -b.width) return;
      // (it has to point at it: a road alongside is no road that ends short of it)
      if (d > 0.5) {
        const double vx = (s.x - n.x) / d, vz = (s.z - n.z) / d;
        if (vx * -arm.dx + vz * -arm.dz < 0.5) return;
      }
      bestGap = gap;
      road = &b;
      at = p.s;
    });
    if (road || weld) {
      Finding f = base("dangling");
      f.edge = e.id;
      f.road = nameOf(e);
      if (road) {
        f.other = road->id;
        f.otherRoad = nameOf(*road);
        f.m = vcm(at);
        PolySample s;
        samplePolyline(road->pl, at, s);
        f.toX = s.x;
        f.toZ = s.z;
        f.n = vcm(std::max(0.0, bestGap));
      }
      if (weld) {
        f.arm = weld->id;
        f.n = vcm(bestN);
        // (the junction is named by a road of it)
        if (!road)
          for (const Arm* a : weld->arms)
            if (a->edge && f.otherRoad.empty()) f.otherRoad = nameOf(*a->edge);
        f.fixes = {"weld"};
      } else if (patch::netChunkOf(f.toX, f.toZ) == patch::netChunkOf(n.x, n.z)) {
        f.fixes = {"joinRoad"};
      } else if (road) {
        f.suggested = "extendToRoad";
      }
      f.sure = !f.fixes.empty();
      f.id = "dangling:" + std::to_string(n.id);
      out.push_back(std::move(f));
    }
  }
  // --- the signs of a junction's right of way ---
  if (tm && n.arms.size() >= 3 && n.ctrl != CTRL_SIGNALS && n.ctrl != CTRL_ROUNDABOUT && !n.dark && n.sc < 0) {
    bool loaded = true;
    for (const Arm* a : arms) loaded = loaded && tilesAround(*tm, n, std::max(a->stopS, a->cut) + 40);
    if (loaded) {
      for (const Arm* a : arms) {
        if (!a->isApproach) continue;
        const std::string want = rolePlate(a->role);
        const bool rbl = a->role == ROLE_RBL;
        if (want.empty() && !rbl) continue;
        bool there = false;
        std::string wrong;
        armPosts(*tm, n, *a, [&](const LoadedTile& tile, size_t k) {
          for (const std::string& plate : tile.header.signs[k].s) {
            if (!priorityFamily(plate)) continue;
            if (!want.empty() && baseOf(plate) == want) there = true;
            else if (wrong.empty()) wrong = baseOf(plate);
          }
        });
        // (a road with priority is signed where it begins, not at every junction: a 306 missing is no fault)
        const bool missing = !there && (a->role == ROLE_YIELD || a->role == ROLE_STOP);
        if (!missing && wrong.empty()) continue;
        Finding f = base(missing ? "priorityMissing" : "priorityWrong");
        f.edge = a->edge->id;
        f.road = nameOf(*a->edge);
        f.arm = a->idx;
        f.code = missing ? want : wrong;
        f.fixes = {"prioritySigns"};
        f.sure = true;
        PolySample s;
        const double into = std::min(std::max(a->stopS, a->cut) + 2, a->edge->len / 2);
        samplePolyline(a->edge->pl, a->out ? into : a->edge->len - into, s);
        f.x = s.x;
        f.z = s.z;
        f.id = "priority:" + std::to_string(n.id) + ":" + std::to_string(a->edge->id);
        out.push_back(std::move(f));
      }
    }
  }
  return out;
}

// --- the checks of a tile's signs and things -----------------------------------------------------------------------

/** a thing standing on a road's carriageway (not at its junctions): where beside the road it would stand */
bool inCarriageway(const World& w, double x, double y, double z, Finding& f) {
  PolyProjection pr;
  PolySample at;
  const Edge* e = roadAt(w, x, y, z, 20, [](const Edge& b) { return driven(b); }, pr, at);
  if (!e) return false;
  if (std::abs(pr.off) >= e->width / 2 - 0.4 || pr.s < e->cutA + 1 || pr.s > e->len - e->cutB - 1) return false;
  const int sd = pr.off >= 0 ? 1 : -1;
  const double sw = sd > 0 ? e->swL : e->swR;
  const double to = sd * (e->width / 2 + (sw > 0.3 ? std::min(sw / 2, 1.0) : 0.6));
  f.edge = e->id;
  f.road = nameOf(*e);
  f.toX = at.x + at.tz * to;
  f.toZ = at.z - at.tx * to;
  return true;
}

std::vector<Finding> checkTile(const World& w, const LoadedTile& t) {
  std::vector<Finding> out;
  const auto thing = [&](const std::string& kind, const std::string& what, size_t k, int32_t ed, double x, double z) {
    Finding f;
    f.kind = kind;
    f.thing = what;
    f.tile = t.key;
    f.index = k;
    f.ed = ed;
    f.x = x;
    f.z = z;
    return f;
  };
  const std::string tag = ":" + t.key + ":";
  for (size_t k = 0; k < t.header.signs.size(); k++) {
    const SignPost& p = t.header.signs[k];
    const std::string id = tag + "s" + std::to_string(p.ed) + ":" + std::to_string(k);
    {
      Finding f = thing("inLane", "sign", k, p.ed, p.x, p.z);
      if (inCarriageway(w, p.x, p.y, p.z, f)) {
        f.code = p.s.empty() ? std::string() : p.s[0];
        f.fixes = {"moveOut", "delThing"};
        f.sure = true;
        f.id = "inLane" + id;
        out.push_back(std::move(f));
        continue;
      }
    }
    bool conditional = false;
    for (const std::string& plate : p.s) conditional = conditional || supplementary(plate);
    PolyProjection pr;
    PolySample at;
    const Edge* e = roadAt(w, p.x, p.y, p.z, 20, [](const Edge& b) { return driven(b); }, pr, at);
    if (!e) continue;
    const bool forward = at.tx * std::sin(p.yaw) + at.tz * std::cos(p.yaw) > 0;
    const int lanesDir = forward ? e->lanesF : e->lanesB;
    const double toExit = forward ? e->len - pr.s : pr.s, toEntry = forward ? pr.s : e->len - pr.s;
    const double limit = forward ? e->maxF : e->maxB;
    const bool oneWay = (e->lanesF > 0) != (e->lanesB > 0);
    const bool fwdAllowed = e->lanesF > 0;
    const double beside = std::abs(pr.off) - e->width / 2;
    for (size_t q = 0; q < p.s.size(); q++) {
      const std::string b = baseOf(p.s[q]);
      Finding f = thing("", "sign", k, p.ed, p.x, p.z);
      f.edge = e->id;
      f.road = nameOf(*e);
      f.plate = static_cast<int>(q);
      f.code = b;
      if (b.rfind("274-", 0) == 0 && numberAfter(b, 4) > 0) {
        // a limit read in a direction that is driven, inside the road (not one for the road after it)
        if (conditional || lanesDir == 0 || toExit < 25 || std::abs(limit - numberAfter(b, 4)) < 0.5) continue;
        f.kind = "limitSign";
        f.n = numberAfter(b, 4);
        f.m = limit;
        f.fixes = limit > 0 ? std::vector<std::string>{"signToRoad", "roadToSign", "delPlate"} : std::vector<std::string>{"roadToSign", "delPlate"};
        f.sure = limit > 0;
      } else if (b == "274.1" || b.rfind("274.1-", 0) == 0) {
        const double zone = b.size() > 6 && numberAfter(b, 6) > 0 ? numberAfter(b, 6) : 30;
        if (conditional || lanesDir == 0 || toExit < 25 || e->zone == static_cast<int>(zone) || std::abs(limit - zone) < 0.5) continue;
        f.kind = "zoneSign";
        f.n = zone;
        f.m = limit;
        f.fixes = {"roadToSign", "delPlate"};
        f.sure = false;
      } else if (b == "267") {
        // "no entry" at an end of a one-way street, read by who may drive in there
        if (!oneWay || conditional || std::min(toExit, toEntry) > 30 || beside > std::max(e->swL, e->swR) + 3) continue;
        if (forward != fwdAllowed) continue;
        f.kind = "noEntrySign";
        f.toX = p.x - 2 * pr.off * at.tz;
        f.toZ = p.z + 2 * pr.off * at.tx;
        f.fixes = {"turnSign", "delPlate"};
        f.sure = true;
      } else if (b == "220-10" || b == "220-20") {
        if (!oneWay || conditional) continue;
        const double vx = std::sin(p.yaw), vz = std::cos(p.yaw);
        const double along = (b == "220-10" ? -1 : 1) * (-vz * at.tx + vx * at.tz);
        if (std::abs(along) < 0.5 || (along > 0) == fwdAllowed) continue;
        f.kind = "arrowSign";
        f.fixes = {"swapArrow", "delPlate"};
        f.sure = true;
      } else {
        continue;
      }
      f.id = f.kind + tag + "s" + std::to_string(p.ed) + ":" + std::to_string(k) + ":" + std::to_string(q);
      out.push_back(std::move(f));
    }
  }
  for (size_t k = 0; k < t.header.objects.size(); k++) {
    const TileObject& o = t.header.objects[k];
    if (o.k == "bollard") continue;
    const std::string id = tag + "o" + std::to_string(o.ed) + ":" + std::to_string(k);
    if (o.k == "bus_stop") {
      PolyProjection pr;
      PolySample at;
      const Edge* e = roadAt(w, o.x, o.y, o.z, 60, [](const Edge& b) { return driven(b) && (b.no & NO_BUS) == 0; }, pr, at);
      if (!e) continue;
      const double off = std::sqrt(pr.d2) - e->width / 2;
      const int sd = pr.off >= 0 ? 1 : -1;
      const double sw = sd > 0 ? e->swL : e->swR;
      if (off >= -0.3 && off <= std::max(sw, 0.0) + 8) continue;
      Finding f = thing("stopOff", "object", k, o.ed, o.x, o.z);
      f.edge = e->id;
      f.road = nameOf(*e);
      f.code = o.p;
      f.n = vcm(std::max(0.0, off));
      const double to = sd * (e->width / 2 + std::max(0.6, std::min(sw, 3.0) / 2));
      f.toX = at.x + at.tz * to;
      f.toZ = at.z - at.tx * to;
      f.fixes = {"moveStop"};
      f.sure = off < 25;
      f.id = "stopOff" + id;
      out.push_back(std::move(f));
      continue;
    }
    Finding f = thing("inLane", "object", k, o.ed, o.x, o.z);
    if (!inCarriageway(w, o.x, o.y, o.z, f)) continue;
    f.code = o.k;
    f.fixes = {"moveOut", "delThing"};
    f.sure = true;
    f.id = "inLane" + id;
    out.push_back(std::move(f));
  }
  // --- lane C (R5): the terrain lying above a road (its carriageway or its pavement shows the grass through) ---
  {
    const double half = t.header.size / 2;
    w.edgesInBox(t.header.cx - half, t.header.cz - half, t.header.cx + half, t.header.cz + half, [&](const Edge& e) {
      double x = 0, z = 0;
      const double above = groundAboveRoad(w, t, e, x, z);
      if (above < GROUND_OVER_ROAD) return;
      Finding f;
      f.kind = "groundOverRoad";
      f.edge = e.id;
      f.road = nameOf(e);
      f.tile = t.key;
      f.x = x;
      f.z = z;
      f.n = vcm(above);
      f.fixes = {"sinkGround"};
      f.sure = true;
      f.id = "groundOverRoad:" + t.key + ":" + std::to_string(e.id);
      out.push_back(std::move(f));
    });
  }
  // --- lane C (R5): end ---
  return out;
}

// --- 2.6 lane x: checks of 2.6.0's things (docs/EDITOR.md 4.8 "validation", as built 2.6.0) -------------------------
//
//  anchorGone      a thing fixed to a wall (or standing on another thing) whose building or thing is not there
//                  any more – it hangs in the air where the wall was: "let it stand free" or delete it
//  stacked         a thing put exactly onto another of the same kind (a copy on its original: one is drawn, two
//                  collide and two are saved): delete the copy
//  thingsOverlap   a model whose middle stands inside another model's box (both on the ground, neither fixed to
//                  anything): move it out beside the other, or delete it
//  modelMissing    a thing drawn with an imported model that is not on this device (a patch from elsewhere without
//                  its assets): the stock thing is drawn in its place – delete it, or import the model again
//  pictureMissing  a thing with a picture on its model that is not on this device: take the picture off

/** what the checks below read of a tile beyond tileFp – and of the assets and patches, where the tile has such things */
uint64_t tileFp26(const PickWorld& pw, const LoadedTile& t) {
  Fp f;
  bool anchored = false, assets = false;
  for (const TileObject& o : t.header.objects) {
    if (o.yaw) f.num(*o.yaw);
    if (o.s) f.num(*o.s);
    if (o.op) {  // (second pass: a door that opens – how, and a garage's own words)
      f.str(o.op->k);
      f.num(o.op->by);
      f.str(o.p);
    }
    if (o.dy) f.num(*o.dy);
    if (o.a) {
      f.str(*o.a);
      assets = true;
    }
    if (o.tex) {
      f.str(o.tex->stringify());
      assets = true;
    }
    if (o.on) {
      anchored = true;
      f.str(o.on->k);
      f.add(static_cast<uint64_t>(o.on->w + 7));
      f.num(o.on->u);
      f.num(o.on->v);
      f.str(o.on->b.stringify());
    }
  }
  // (what a thing is fixed to may go by any patch; a model or a picture may arrive)
  if (anchored && pw.patches) f.add(pw.patches->version);
  if (assets) f.add(patch::Assets::get().version);
  return f.h;
}

/** is the asset here (its bytes on this device)? */
bool assetHere(const std::string& id) { return static_cast<bool>(patch::Assets::get().bytes(id)); }

std::vector<Finding> checkTile26(const PickWorld& pw, const LoadedTile& t) {
  std::vector<Finding> out;
  const auto& list = t.header.objects;
  const auto make = [&](const char* kind, size_t k) {
    const TileObject& o = list[k];
    Finding f;
    f.kind = kind;
    f.thing = "object";
    f.tile = t.key;
    f.index = k;
    f.ed = o.ed;
    f.x = o.x;
    f.z = o.z;
    f.code = o.k;
    f.id = std::string(kind) + ":" + t.key + ":o" + std::to_string(o.ed) + ":" + std::to_string(k);
    return f;
  };
  // the boxes of the things drawn with a model (found once)
  std::vector<std::optional<patch::CollShape>> boxes(list.size());
  for (size_t k = 0; k < list.size(); k++) {
    patch::CollShape box;
    if (list[k].a && patch::modelShape(list[k], box)) boxes[k] = box;
  }
  const auto inside = [](const patch::CollShape& b, double x, double z) {
    const double fx = -std::sin(b.yaw), fz = -std::cos(b.yaw);
    const double a = (x - b.x) * fx + (z - b.z) * fz, c = (x - b.x) * -fz + (z - b.z) * fx;
    return std::abs(a) < b.l / 2 && std::abs(c) < b.w / 2;
  };
  for (size_t k = 0; k < list.size(); k++) {
    const TileObject& o = list[k];
    // --- fixed to something that is gone ---
    if (o.on && pw.tiles) {
      const patch::Ref to = patch::refFromJson(o.on->b);
      // (only where the tile it would be in is loaded: a neighbour that has not come yet is no finding)
      const bool loaded = to.tile.empty() || pw.tiles->tiles.count(to.tile) > 0;
      bool there = true;
      if (to.empty()) there = false;
      else if (o.on->k == "wall") there = wallPlace(pw, to, o.on->w, o.on->u, o.on->v).has_value();
      else if (o.on->k == "top") there = findThing(to, pw).has_value();
      if (!there && (loaded || to.empty())) {
        Finding f = make("anchorGone", k);
        f.fixes = {"standFree", "delThing"};
        f.sure = true;
        out.push_back(std::move(f));
        continue;
      }
    }
    // --- its model, or a picture on it, is not on this device ---
    if (o.a && !assetHere(*o.a)) {
      Finding f = make("modelMissing", k);
      f.fixes = {"delThing"};
      f.suggested = "replacePlaceholder";
      out.push_back(std::move(f));
      continue;
    }
    // --- 2.8.0: unanchored object floating noticeably above or sunken below ground ---
    if (!o.on && o.dy && std::abs(*o.dy) > 0.25) {
      Finding f = make("floatingProp", k);
      f.n = vcm(*o.dy);
      f.suggested = "snapToGround";
      out.push_back(std::move(f));
    }
    if (o.tex && o.tex->isObject()) {
      bool missing = false;
      for (const auto& m : o.tex->object) {
        const std::string a = m.second.at("a").asStr();
        missing = missing || (!a.empty() && !assetHere(a));
      }
      if (missing) {
        Finding f = make("pictureMissing", k);
        f.fixes = {"dropPicture"};
        f.sure = true;
        out.push_back(std::move(f));
        continue;
      }
    }
    // --- on top of another one: the later of the two is the finding ---
    bool found = false;
    for (size_t j = 0; j < k && !found; j++) {
      const TileObject& p = list[j];
      const double d = std::hypot(o.x - p.x, o.z - p.z);
      const bool same = o.k == p.k && o.a == p.a && std::abs(objectY(o) - objectY(p)) < 0.1;
      if (same && d < 0.12) {
        Finding f = make("stacked", k);
        f.fixes = {"delThing"};
        f.sure = true;
        out.push_back(std::move(f));
        found = true;
        break;
      }
      // (two models on the ground, neither fixed to anything nor lifted: the middle of one inside the other's box)
      if (!boxes[k] || !boxes[j] || o.on || p.on || std::abs(o.dy.value_or(0)) > 0.05 || std::abs(p.dy.value_or(0)) > 0.05) continue;
      if (!inside(*boxes[j], boxes[k]->x, boxes[k]->z) && !inside(*boxes[k], boxes[j]->x, boxes[j]->z)) continue;
      Finding f = make("thingsOverlap", k);
      // out beside the other: along the line of the two middles (east, if they are one place), clear by a hand's width
      double ux = boxes[k]->x - boxes[j]->x, uz = boxes[k]->z - boxes[j]->z;
      const double ul = std::hypot(ux, uz);
      if (ul < 0.01) {
        ux = 1;
        uz = 0;
      } else {
        ux /= ul;
        uz /= ul;
      }
      const double reach = (std::hypot(boxes[j]->l, boxes[j]->w) + std::hypot(boxes[k]->l, boxes[k]->w)) / 2 + 0.1;
      f.toX = vcm(p.x + ux * reach);
      f.toZ = vcm(p.z + uz * reach);
      f.n = vcm(std::max(0.0, ul));
      f.fixes = {"moveApart", "delThing"};
      out.push_back(std::move(f));
      found = true;
    }
  }
  return out;
}

/**
 * The operations of the player's own patches in force – the work in progress above all – that the applier could not
 * place (the thing they are about is not there: OpState::Orphaned): findings of kind 'orphanOp', where the operation
 * says its thing was.  The fix takes the operation out of its patch (Editor::dropOps).
 */
std::vector<Finding> orphanFindings(const Editor& ed) {
  std::vector<Finding> out;
  const patch::PatchSet* set = ed.host().patches.get();
  if (!set) return out;
  for (const patch::Loaded& l : set->patches) {
    if (!l.doc || !(l.mine || l.doc->id == ed.session.id)) continue;
    for (size_t i = 0; i < l.doc->ops.size() && i < l.report.size(); i++) {
      if (l.report[i].state != patch::OpState::Orphaned) continue;
      const patch::Op& o = l.doc->ops[i];
      if (o.t.at.size() < 2) continue;
      Finding f;
      f.kind = "orphanOp";
      f.x = o.t.at[0];
      f.z = o.t.at[1];
      f.code = !o.t.k.empty() ? o.t.k : o.k;
      f.road = l.doc->title.empty() ? l.doc->id : l.doc->title;
      f.tile = l.doc->id;  // (the patch it is of)
      f.index = i;
      f.fixes = {"dropOp"};
      f.sure = true;
      f.id = "orphanOp:" + l.doc->id + ":" + std::to_string(i);
      out.push_back(std::move(f));
    }
  }
  return out;
}

/** the orphaned operations of these findings taken out of their patches (the later ones first: the places stay true); how many */
int dropOrphans(Editor& ed, std::vector<Finding> which) {
  std::sort(which.begin(), which.end(), [](const Finding& a, const Finding& b) { return a.tile != b.tile ? a.tile < b.tile : a.index > b.index; });
  int n = 0;
  for (const Finding& f : which) {
    if (f.kind != "orphanOp") continue;
    size_t at = 0;
    const size_t want = f.index;
    n += ed.dropOps(f.tile, [&](const patch::Op&) { return at++ == want; });
  }
  return n;
}

// --- 2.6 lane x (second pass): junctions' corners, buildings in roads, the lights' programmes, a door that cannot
//     open, the game's content and the areas' pictures (docs/EDITOR.md 4.8 "validation", as built 2.6.0) -----------
//
//  cornersCross        two kerb lines of one junction's corners cross (corners too round for the angle the roads
//                      meet at): both corners half as round
//  buildingInRoad      a building of the map standing 1.5 m and more inside a carriageway (a road moved or made
//                      wider under it): delete the building
//  signalConflict      the lights give green at once to two approaches whose ways cross: red for one of them where
//                      both have green (the one that keeps a green of its own)
//  signalNeverGreen    an approach's light is never green: green with a group whose ways cross none of its own
//  doorBlocked         a thing stands where a door that opens (TileObject::op – "swing", "up") swings out: move the
//                      thing out of the way, or delete it
//  routePlaceGone      a place of a set route with no road within 25 m any more: onto the nearest road, or left out
//  lessonRouteGone     a lesson drives first a set route there is not (any more): drive none
//  lessonYardGone      a lesson on a test place that is not there (any more): the map's practice yard
//  areaPictureMissing  an area's picture on the ground is not on this device: take the picture off

/** Do the stretches a–b and c–d cross (not only touch)?  Where: x, z. */
bool crossAt(double ax, double az, double bx, double bz, double cx, double cz, double dx, double dz, double& x, double& z) {
  const double ux = bx - ax, uz = bz - az, vx = dx - cx, vz = dz - cz;
  const double den = ux * vz - uz * vx;
  if (std::abs(den) < 1e-12) return false;
  const double t = ((cx - ax) * vz - (cz - az) * vx) / den, u = ((cx - ax) * uz - (cz - az) * ux) / den;
  if (t <= 1e-6 || t >= 1 - 1e-6 || u <= 1e-6 || u >= 1 - 1e-6) return false;
  x = ax + ux * t;
  z = az + uz * t;
  return true;
}

/** Do two lines (x, z, …) cross?  Where: the first crossing found. */
bool linesCross(const std::vector<double>& p, const std::vector<double>& q, double& x, double& z) {
  for (size_t i = 0; i + 3 < p.size(); i += 2)
    for (size_t j = 0; j + 3 < q.size(); j += 2)
      if (crossAt(p[i], p[i + 1], p[i + 2], p[i + 3], q[j], q[j + 1], q[j + 2], q[j + 3], x, z)) return true;
  return false;
}

/** the letter a group shows in a phase (a phase with fewer letters: its last one, as the lights read it) */
char letterOf(const SignalPhaseJson& p, int g) {
  if (p.s.empty()) return 'R';
  return static_cast<size_t>(g) < p.s.size() ? p.s[static_cast<size_t>(g)] : p.s.back();
}

/** the group of an approach's light (it stands there while the lights are out, too) */
int armGroup(const Arm& a) { return a.lamp >= 0 ? a.lamp : a.sg; }

/** do the ways of two approaches cross (the opposite approach's do not: its left turn gives way)? */
bool waysCross(const Arm& a, const Arm& b) { return a.dx * b.dx + a.dz * b.dz > -0.7; }

/** what the checks of checkNode26 read of a junction beyond nodeFp: its corners, its lights' programme */
uint64_t nodeFp26(const World& w, const Node& n) {
  Fp f;
  for (double r : n.fr) f.num(r);
  if (n.shape)
    for (const JunctionCorner& c : n.shape->corners) {
      // (its size, ends and middle: a corner made anew moves them – cheap enough to be looked at every scan)
      f.add(c.kerb.size());
      if (c.kerb.size() >= 2) {
        const size_t mid = (c.kerb.size() / 4) * 2;
        for (size_t i : {size_t{0}, size_t{1}, mid, mid + 1, c.kerb.size() - 2, c.kerb.size() - 1}) f.num(c.kerb[i]);
      }
    }
  for (const Arm* a : n.arms) f.add(static_cast<uint64_t>(armGroup(*a) + 3));
  if (const SignalControllerJson* c = n.sc >= 0 ? w.signals[n.sc] : nullptr) {
    f.add(c->ped ? 1 : 2);
    for (const SignalPhaseJson& p : c->phases) {
      f.num(p.d);
      f.str(p.s);
    }
  }
  return f.h;
}

std::vector<Finding> checkNode26(const World& w, const Node& n) {
  std::vector<Finding> out;
  if (n.stub || n.arms.empty()) return out;
  const std::string tag = std::to_string(n.id);
  // --- corners whose kerbs cross ---
  if (n.shape && n.arms.size() >= 3) {
    const auto& cs = n.shape->corners;
    for (size_t i = 0; i < cs.size() && i < n.arms.size(); i++)
      for (size_t j = i + 1; j < cs.size() && j < n.arms.size(); j++) {
        double x = 0, z = 0;
        if (!linesCross(cs[i].kerb, cs[j].kerb, x, z)) continue;
        Finding f;
        f.kind = "cornersCross";
        f.node = n.id;
        f.x = vcm(x);
        f.z = vcm(z);
        f.arm = static_cast<int>(i);
        f.plate = static_cast<int>(j);
        if (n.arms[i]->edge) f.road = nameOf(*n.arms[i]->edge);
        if (n.arms[(i + 1) % n.arms.size()]->edge) f.otherRoad = nameOf(*n.arms[(i + 1) % n.arms.size()]->edge);
        const double ri = i < n.fr.size() ? n.fr[i] : 0, rj = j < n.fr.size() ? n.fr[j] : 0;
        f.n = vcm(std::max(ri, rj));
        if (std::max(ri, rj) > 0.1) f.fixes = {"smallerCorners"};
        else f.suggested = "trimCornerWalks";
        f.id = "corners:" + tag + ":" + std::to_string(i) + ":" + std::to_string(j);
        out.push_back(std::move(f));
      }
  }
  // --- the lights' programme ---
  const SignalControllerJson* c = n.sc >= 0 ? w.signals[n.sc] : nullptr;
  if (!c || c->ped || c->phases.empty()) return out;
  std::vector<const Arm*> app;
  bool arrows = false;
  for (const Arm* a : n.arms) {
    arrows = arrows || a->turnLamps();
    if (a->edge && a->isApproach && armGroup(*a) >= 0) app.push_back(a);
  }
  // seconds of green of group g in a cycle (where `except` is not green too; -1: all)
  const auto greenOf = [&](int g, int except) {
    double s = 0;
    for (const SignalPhaseJson& p : c->phases)
      if (letterOf(p, g) == 'G' && (except < 0 || letterOf(p, except) != 'G')) s += p.d;
    return s;
  };
  const auto make = [&](const char* kind, const Arm& a) {
    Finding f;
    f.kind = kind;
    f.node = n.id;
    f.sc = n.sc;
    f.edge = a.edge->id;
    f.road = nameOf(*a.edge);
    f.arm = a.idx;
    PolySample s;
    const double into = std::min(std::max(a.stopS, a.cut) + 2, a.edge->len / 2);
    samplePolyline(a.edge->pl, a.out ? into : a.edge->len - into, s);
    f.x = vcm(s.x);
    f.z = vcm(s.z);
    return f;
  };
  std::vector<int> seen;
  for (const Arm* a : app) {
    const int g = armGroup(*a);
    if (std::find(seen.begin(), seen.end(), g) != seen.end()) continue;
    seen.push_back(g);
    if (greenOf(g, -1) > 0) continue;
    Finding f = make("signalNeverGreen", *a);
    f.n = g + 1;
    // a group that has green and whose ways cross none of this group's: its green can be this one's too
    for (const Arm* b : app) {
      const int h = armGroup(*b);
      if (h == g || greenOf(h, -1) <= 0) continue;
      bool clear = true;
      for (const Arm* x : app)
        for (const Arm* y : app)
          if (armGroup(*x) == g && armGroup(*y) == h && waysCross(*x, *y)) clear = false;
      if (!clear) continue;
      f.m = h + 1;
      f.otherRoad = nameOf(*b->edge);
      f.fixes = {"signalGreenWith"};
      f.sure = true;
      break;
    }
    if (f.fixes.empty()) f.suggested = "signalAddPhase";
    f.id = "sigNever:" + std::to_string(n.sc) + ":" + std::to_string(g);
    out.push_back(std::move(f));
  }
  if (arrows) return out;
  for (size_t i = 0; i < app.size(); i++)
    for (size_t j = i + 1; j < app.size(); j++) {
      const Arm& A = *app[i];
      const Arm& B = *app[j];
      const int ga = armGroup(A), gb = armGroup(B);
      if (ga == gb || !waysCross(A, B)) continue;
      bool together = false;
      for (const SignalPhaseJson& p : c->phases) together = together || (letterOf(p, ga) == 'G' && letterOf(p, gb) == 'G' && p.d > 0);
      if (!together) continue;
      Finding f = make("signalConflict", A);
      f.other = B.edge->id;
      f.otherRoad = nameOf(*B.edge);
      f.n = ga + 1;
      f.m = gb + 1;
      // red for the one that keeps a green of its own
      if (greenOf(gb, ga) > 0) f.index = static_cast<size_t>(gb);
      else if (greenOf(ga, gb) > 0) f.index = static_cast<size_t>(ga);
      else f.index = ~size_t(0);
      if (f.index != ~size_t(0)) f.fixes = {"signalSplit"};
      else f.suggested = "signalSeparate";
      f.id = "sigConflict:" + std::to_string(n.sc) + ":" + std::to_string(std::min(ga, gb)) + ":" + std::to_string(std::max(ga, gb));
      out.push_back(std::move(f));
    }
  return out;
}

/** a building of a tile standing in a carriageway (those the patches took away: not) */
std::vector<Finding> checkBuildings26(const PickWorld& pw, const LoadedTile& t) {
  std::vector<Finding> out;
  if (!pw.world) return out;
  const World& w = *pw.world;
  const size_t count = buildingCount(t);
  if (!count) return out;
  std::vector<size_t> gone;
  if (pw.patches) gone = bakedGone(*pw.patches, t).rings;
  const auto may = [](const Edge& e) { return driven(e) && e.layer == 0; };
  const double nan = std::numeric_limits<double>::quiet_NaN();
  for (size_t r = 0; r < count; r++) {
    if (std::find(gone.begin(), gone.end(), r) != gone.end()) continue;
    const std::vector<double> ring = buildingRing(t, r);
    if (ring.size() < 6) continue;
    double x0 = 1e18, z0 = 1e18, x1 = -1e18, z1 = -1e18, cx = 0, cz = 0;
    for (size_t i = 0; i + 1 < ring.size(); i += 2) {
      x0 = std::min(x0, ring[i]);
      x1 = std::max(x1, ring[i]);
      z0 = std::min(z0, ring[i + 1]);
      z1 = std::max(z1, ring[i + 1]);
      cx += ring[i];
      cz += ring[i + 1];
    }
    cx /= static_cast<double>(ring.size() / 2);
    cz /= static_cast<double>(ring.size() / 2);
    bool roads = false;
    w.edgesInBox(x0 - 15, z0 - 15, x1 + 15, z1 + 15, [&](const Edge& e) { roads = roads || may(e); });
    if (!roads) continue;
    const Edge* hit = nullptr;
    const auto in = [&](double x, double z) {
      PolyProjection pr;
      PolySample at;
      const Edge* e = roadAt(w, x, nan, z, 20, may, pr, at);
      if (!e || std::abs(pr.off) >= e->width / 2 - 1.5 || pr.s < e->cutA + 2 || pr.s > e->len - e->cutB - 2) return false;
      hit = e;
      return true;
    };
    int corners = 0;
    for (size_t i = 0; i + 1 < ring.size(); i += 2) corners += in(ring[i], ring[i + 1]) ? 1 : 0;
    const bool middle = in(cx, cz);
    if ((!middle && corners < 2) || !hit) continue;
    Finding f;
    f.kind = "buildingInRoad";
    f.thing = "building";
    f.tile = t.key;
    f.index = r;
    f.x = vcm(cx);
    f.z = vcm(cz);
    f.edge = hit->id;
    f.road = nameOf(*hit);
    f.fixes = {"delBuilding"};
    f.suggested = "shiftBuilding";
    f.id = "bldgRoad:" + t.key + ":" + std::to_string(r) + ":" + std::to_string(std::lround(cx)) + ":" + std::to_string(std::lround(cz));
    out.push_back(std::move(f));
  }
  return out;
}

/** things standing where a door that opens swings out (in front of it, as far as it reaches) */
std::vector<Finding> checkDoors26(const LoadedTile& t) {
  std::vector<Finding> out;
  const auto& list = t.header.objects;
  // the room each door needs in front of it: its middle, the way it swings out, how far, how wide, how high
  struct Zone {
    size_t k;
    double mx, mz, fx, fz, reach, half, top;
  };
  std::vector<Zone> zones;
  for (size_t k = 0; k < list.size(); k++) {
    const TileObject& o = list[k];
    if (!o.op) continue;
    const double yaw = o.yaw.value_or(0);
    const double fx = -std::sin(yaw), fz = -std::cos(yaw);
    // (lane g's garage: a door per bay in its front wall at −z of its own metres – up-and-over doors and two leaves
    //  swing out; sectional and roller doors go up inside it)
    if (patch::isGarage(o)) {
      const patch::GarageSpec g = patch::garageFrom(o.p);
      if (g.door != "up" && g.door != "leaves") continue;
      const double reach = g.door == "up" ? std::clamp(g.dh * 0.5, 0.6, 2.5) : std::clamp(g.dw / 2, 0.6, 3.0);
      const double s = o.s.value_or(1);
      for (int b = 0; b < g.n; b++) {
        // (its own metres to the world's: local −z is the way it looks)
        const double lx = patch::garageDoorX(g, b) * s, lz = (patch::garageFrontZ(g) - reach / 2) * s;
        zones.push_back(Zone{k, o.x + lx * std::cos(yaw) + lz * std::sin(yaw), o.z - lx * std::sin(yaw) + lz * std::cos(yaw), fx, fz, reach * s, g.dw / 2 * s, g.dh * s});
      }
      continue;
    }
    if (o.op->k != "swing" && o.op->k != "up") continue;
    patch::CollShape door;
    if (!patch::modelShape(o, door)) continue;
    const double dfx = -std::sin(door.yaw), dfz = -std::cos(door.yaw);
    const double reach = o.op->k == "up" ? std::clamp(door.w * 0.5, 0.6, 2.5) : std::clamp(door.w, 0.6, 3.0);
    zones.push_back(Zone{k, door.x + dfx * (door.l / 2 + reach / 2), door.z + dfz * (door.l / 2 + reach / 2), dfx, dfz, reach, door.w / 2, door.h});
  }
  for (const Zone& z : zones) {
    const TileObject& o = list[z.k];
    for (size_t j = 0; j < list.size(); j++) {
      const TileObject& p = list[j];
      if (j == z.k || p.on) continue;
      double px = p.x, pz = p.z, pad = 0.2;
      patch::CollShape pb;
      if (p.a && patch::modelShape(p, pb)) {
        px = pb.x;
        pz = pb.z;
        pad += std::min(pb.w, pb.l) / 2;
      }
      const double a = (px - z.mx) * z.fx + (pz - z.mz) * z.fz, c = (px - z.mx) * -z.fz + (pz - z.mz) * z.fx;
      if (std::abs(a) > z.reach / 2 + pad || std::abs(c) > z.half + pad) continue;
      // (hanging above where the door swings: no obstacle)
      if (objectY(p) > objectY(o) + z.top + 0.1) continue;
      Finding f;
      f.kind = "doorBlocked";
      f.thing = "object";
      f.tile = t.key;
      f.index = j;
      f.ed = p.ed;
      f.x = p.x;
      f.z = p.z;
      f.code = p.k;
      // out of the way: beyond its reach, along the way the door swings
      const double by = z.reach / 2 + pad + 0.1 - a;
      f.toX = vcm(p.x + z.fx * by);
      f.toZ = vcm(p.z + z.fz * by);
      f.n = vcm(z.reach);
      f.fixes = {"moveApart", "delThing"};
      f.id = "doorBlocked:" + t.key + ":o" + std::to_string(p.ed) + ":" + std::to_string(j) + ":" + std::to_string(z.k);
      // (one finding per thing and door: a thing before two bays of one garage is found once)
      bool had = false;
      for (const Finding& e : out) had = had || e.id == f.id;
      if (!had) out.push_back(std::move(f));
    }
  }
  return out;
}

/** the kinds whose findings are of the game's content or the areas (their fixes are the editor's own steps) */
bool contentFinding(const std::string& kind) { return kind == "routePlaceGone" || kind == "lessonRouteGone" || kind == "lessonYardGone" || kind == "areaPictureMissing"; }

std::vector<Finding> contentFindings26(const Editor& ed, const std::function<bool(const std::string&)>& gameRoute) {
  std::vector<Finding> out;
  const PickWorld pw = ed.world();
  const patch::Content& c = ed.content();
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const auto may = [](const Edge& e) { return driven(e); };
  // a set route's places: a road there (only where the map is loaded)
  if (pw.world && pw.tiles)
    for (const patch::RouteRule& r : c.routes) {
      if (r.points.size() < 2) continue;
      for (size_t i = 0; i < r.points.size(); i++) {
        const patch::RoutePlace& q = r.points[i];
        if (!pw.tiles->tiles.count(tileKey(gridIndex(q.x, TILE), gridIndex(q.z, TILE)))) continue;
        PolyProjection pr;
        PolySample at;
        if (roadAt(*pw.world, q.x, nan, q.z, 25, may, pr, at)) continue;
        Finding f;
        f.kind = "routePlaceGone";
        f.x = q.x;
        f.z = q.z;
        f.tile = r.p;
        f.code = r.id;
        f.road = !r.name.empty() ? r.name : r.id;
        f.index = i;
        f.n = static_cast<double>(i + 1);
        if (const Edge* e = roadAt(*pw.world, q.x, nan, q.z, 200, may, pr, at)) {
          f.toX = vcm(at.x);
          f.toZ = vcm(at.z);
          f.otherRoad = nameOf(*e);
          f.m = std::round(std::sqrt(pr.d2));
          f.fixes.push_back("routeToRoad");
          f.sure = true;
        }
        if (r.points.size() > 2) f.fixes.push_back("routeDropPlace");
        f.id = "routePlace:" + r.p + ":" + std::to_string(i);
        out.push_back(std::move(f));
      }
    }
  // a lesson's route and test place
  for (const patch::LessonRule& l : c.lessons) {
    if (l.off) continue;
    const std::string name = !l.title.empty() ? l.title : l.id;
    if ((l.kind == "route" || l.kind == "exam") && !l.route.empty() && gameRoute && !c.route(l.route) && !gameRoute(l.route)) {
      Finding f;
      f.kind = "lessonRouteGone";
      f.anywhere = true;
      f.tile = l.p;
      f.code = l.route;
      f.road = name;
      f.fixes = {"lessonNoRoute"};
      f.sure = true;
      f.id = "lessonRoute:" + l.p;
      out.push_back(std::move(f));
    }
    if ((l.kind == "yard" || l.kind == "place") && !l.yard.empty() && !c.place(l.yard)) {
      Finding f;
      f.kind = "lessonYardGone";
      f.anywhere = true;
      f.tile = l.p;
      f.code = l.yard;
      f.road = name;
      // (a lesson on a test place has none without one: suggest clearing its missing place so it can be retargeted)
      if (l.kind == "yard") f.fixes = {"lessonMapYard"};
      else f.suggested = "lessonClearPlace";
      f.sure = l.kind == "yard";
      f.id = "lessonYard:" + l.p;
      out.push_back(std::move(f));
    }
  }
  // an area's picture on the ground
  for (const patch::AreaRule& a : ed.areas()) {
    const Json& t = a.rule.at("tex");
    if (!t.isObject()) continue;
    const std::string asset = t.at("a").asStr();
    if (asset.empty() || assetHere(asset)) continue;
    Finding f;
    f.kind = "areaPictureMissing";
    f.x = vcm((a.x0 + a.x1) / 2);
    f.z = vcm((a.z0 + a.z1) / 2);
    f.tile = a.p;
    f.code = asset;
    f.fixes = {"dropAreaPicture"};
    f.sure = true;
    f.id = "areaPic:" + a.p;
    out.push_back(std::move(f));
  }
  return out;
}

/** a fix of the game's content or an area: the editor's own step for it */
bool contentFix(Editor& ed, const Finding& f, const std::string& fix) {
  if (fix == "routeToRoad" || fix == "routeDropPlace") {
    std::optional<patch::RouteRule> now;
    for (const patch::RouteRule& r : ed.content().routes)
      if (r.p == f.tile) now = r;
    if (!now || f.index >= now->points.size()) return false;
    if (fix == "routeToRoad") {
      now->points[f.index].x = f.toX;
      now->points[f.index].z = f.toZ;
    } else {
      if (now->points.size() <= 2) return false;
      now->points.erase(now->points.begin() + static_cast<std::ptrdiff_t>(f.index));
    }
    return ed.putRoute(*now);
  }
  if (fix == "lessonNoRoute" || fix == "lessonMapYard" || fix == "lessonClearPlace") {
    std::optional<patch::LessonRule> now;
    for (const patch::LessonRule& l : ed.content().lessons)
      if (l.p == f.tile) now = l;
    if (!now) return false;
    if (fix == "lessonNoRoute") {
      now->route.clear();
      if (now->targets.empty()) now->targets = {"rbl", "home"};
    } else {
      now->yard.clear();
    }
    return ed.putLesson(*now);
  }
  if (fix == "dropAreaPicture") {
    if (!ed.selectArea(f.tile) || !ed.selected) return false;
    const Json rule = ed.selected->record.at("rule");
    // (an area that was only the picture goes with it)
    const bool only = rule.isObject() && rule.object.size() == 1 && rule.has("tex");
    return only ? ed.removeArea() : ed.setAreaRule("tex", Json());
  }
  return false;
}

// --- 2.6 lane x: end ---

}  // namespace

const std::vector<std::string>& findingKinds() {
  static const auto* kinds = new std::vector<std::string>{"walkOverRoad", "walkOverWalk", "walkGap", "kerbJump", "roadNarrow", "lanesWide", "roadsOnTop", "steepSlope", "dangling", "noWayOut", "noTurn", "priorityMissing", "priorityWrong", "limitSign", "zoneSign", "noEntrySign", "arrowSign", "stopOff", "inLane", "groundOverRoad", "anchorGone", "stacked", "thingsOverlap", "floatingProp", "modelMissing", "pictureMissing", "orphanOp" /* 2.6 lane x */, "cornersCross", "buildingInRoad", "signalConflict", "signalNeverGreen", "doorBlocked", "routePlaceGone", "lessonRouteGone", "lessonYardGone", "areaPictureMissing" /* 2.6 lane x, second pass */};
  return *kinds;
}

// --- the validator -------------------------------------------------------------------------------------------------

Validator::Validator(const Editor& ed) : ed_(ed) {}

void Validator::reset() {
  edges_.clear();
  nodes_.clear();
  tiles_.clear();
  dirtyEdges_.clear();
  dirtyNodes_.clear();
  dirtyTiles_.clear();
  dirtyEdgeSet_.clear();
  dirtyNodeSet_.clear();
  dirtyTileSet_.clear();
  orphans_.clear();  // (2.6 lane x)
  contentDirty_ = true;
  stale_ = true;
}

void Validator::dirtyEdge(int id) {
  if (dirtyEdgeSet_.insert(id).second) dirtyEdges_.push_back(id);
}
void Validator::dirtyNode(int id) {
  if (dirtyNodeSet_.insert(id).second) dirtyNodes_.push_back(id);
}
void Validator::dirtyTile(const std::string& key) {
  if (dirtyTileSet_.insert(key).second) dirtyTiles_.push_back(key);
}

void Validator::touchBox(double minX, double minZ, double maxX, double maxZ, double pad) {
  const PickWorld pw = ed_.world();
  minX -= pad;
  minZ -= pad;
  maxX += pad;
  maxZ += pad;
  if (pw.world) {
    pw.world->edgesInBox(minX, minZ, maxX, maxZ, [&](const Edge& e) {
      dirtyEdge(e.id);
      for (const Node* n : {e.a, e.b})
        if (n) dirtyNode(n->id);
    });
    pw.world->nodesInBox(minX, minZ, maxX, maxZ, [&](const Node& n) { dirtyNode(n.id); });
  }
  // (a junction whose finding reads what lies round it: a road that ends short of another)
  for (const auto& [id, x, z] : nodeFound_)
    if (x >= minX && x <= maxX && z >= minZ && z <= maxZ) dirtyNode(id);
  if (pw.tiles)
    for (const std::string& key : tileKeys(minX, minZ, maxX, maxZ))
      if (pw.tiles->tiles.count(key)) dirtyTile(key);
}

void Validator::invalidateFinding(const Finding& f) {
  const PickWorld pw = ed_.world();
  if (!pw.world) {
    stale_ = true;
    return;
  }
  // content and orphaned operations live outside the spatial fingerprints: rescan them on the next update
  if (f.anywhere || contentFinding(f.kind) || f.kind == "orphanOp") {
    contentDirty_ = true;
    stale_ = true;
    if (!f.tile.empty() && pw.tiles && pw.tiles->tiles.count(f.tile)) dirtyTile(f.tile);
    taintDirty();
    return;
  }
  double x0 = f.x, x1 = f.x, z0 = f.z, z1 = f.z;
  bool any = false;
  const auto addEdge = [&](int id) {
    if (id < 0) return;
    dirtyEdge(id);
    if (const Edge* e = pw.world->edges[id]) {
      x0 = std::min(x0, e->minX);
      x1 = std::max(x1, e->maxX);
      z0 = std::min(z0, e->minZ);
      z1 = std::max(z1, e->maxZ);
      for (const Node* n : {e->a, e->b})
        if (n) dirtyNode(n->id);
      any = true;
    }
  };
  addEdge(f.edge);
  addEdge(f.other);
  if (f.node >= 0) {
    if (const Node* n = pw.world->nodes[f.node]) {
      dirtyNode(n->id);
      x0 = std::min(x0, n->x);
      x1 = std::max(x1, n->x);
      z0 = std::min(z0, n->z);
      z1 = std::max(z1, n->z);
      any = true;
    }
  }
  if (f.sc >= 0) {
    // a controller's programme is shared by every junction with that controller
    for (const Node* n : pw.world->allNodes)
      if (n && n->sc == f.sc) {
        dirtyNode(n->id);
        any = true;
      }
  }
  if (!f.tile.empty()) {
    if (pw.tiles && pw.tiles->tiles.count(f.tile)) dirtyTile(f.tile);
    if (pw.tiles) {
      const auto it = pw.tiles->tiles.find(f.tile);
      if (it != pw.tiles->tiles.end() && it->second) {
        const LoadedTile& t = *it->second;
        const double half = t.header.size / 2;
        x0 = std::min(x0, t.header.cx - half);
        x1 = std::max(x1, t.header.cx + half);
        z0 = std::min(z0, t.header.cz - half);
        z1 = std::max(z1, t.header.cz + half);
        any = true;
      }
    }
  }
  if (f.thing == "building" && !f.tile.empty() && pw.tiles) {
    const auto it = pw.tiles->tiles.find(f.tile);
    if (it != pw.tiles->tiles.end() && it->second) {
      const LoadedTile& t = *it->second;
      const double half = t.header.size / 2;
      x0 = std::min(x0, t.header.cx - half);
      x1 = std::max(x1, t.header.cx + half);
      z0 = std::min(z0, t.header.cz - half);
      z1 = std::max(z1, t.header.cz + half);
      any = true;
    }
  }
  // a road or junction check reads its neighbours and the tiles round it: invalidate the neighbourhood too
  if (any) touchBox(x0, z0, x1, z1, 60);
  else touchBox(f.x, f.z, f.x, f.z, 60);
  if (!f.tile.empty() && pw.tiles && pw.tiles->tiles.count(f.tile)) dirtyTile(f.tile);
  taintDirty();
}

void Validator::taintDirty() {
  // Manual invalidation bypasses the scan that normally refreshes the fingerprint memos; mark the
  // invalidated entries so a later rescan (for example after undo) never skips them as unchanged.
  for (int id : dirtyEdges_)
    if (auto it = edges_.find(id); it != edges_.end()) it->second.fp = ~0ull;
  for (int id : dirtyNodes_)
    if (auto it = nodes_.find(id); it != nodes_.end()) it->second.fp = ~0ull;
  for (const std::string& key : dirtyTiles_)
    if (auto it = tiles_.find(key); it != tiles_.end()) it->second.fp = ~0ull;
}

void Validator::scan() {
  const PickWorld pw = ed_.world();
  if (!pw.world) {
    if (!edges_.empty() || !nodes_.empty() || !tiles_.empty()) {
      reset();
      stale_ = true;
    }
    return;
  }
  const World& w = *pw.world;
  // (the first time everything is to be checked: no neighbours need to be found)
  const bool first = edges_.empty() && nodes_.empty();
  // roads
  {
    std::unordered_set<int> seen;
    for (const Edge* e : w.allEdges) {
      seen.insert(e->id);
      const uint64_t fp = edgeFp(*e);
      auto it = edges_.find(e->id);
      if (it != edges_.end() && it->second.fp == fp) continue;
      if (it != edges_.end()) touchBox(it->second.minX, it->second.minZ, it->second.maxX, it->second.maxZ, 30);
      Memo& m = edges_[e->id];
      m.fp = fp;
      m.minX = e->minX;
      m.minZ = e->minZ;
      m.maxX = e->maxX;
      m.maxZ = e->maxZ;
      if (!first) touchBox(e->minX, e->minZ, e->maxX, e->maxZ, 30);
      dirtyEdge(e->id);
    }
    std::vector<int> gone;
    for (const auto& [id, m] : edges_)
      if (!seen.count(id)) gone.push_back(id);
    for (int id : gone) {
      const Memo m = edges_[id];
      if (!m.found.empty()) stale_ = true;
      edges_.erase(id);
      touchBox(m.minX, m.minZ, m.maxX, m.maxZ, 30);
    }
  }
  // junctions
  {
    std::unordered_set<int> seen;
    for (const Node* n : w.allNodes) {
      seen.insert(n->id);
      const uint64_t fp = nodeFp(w, *n) ^ (nodeFp26(w, *n) * 1099511628211ull);  // (2.6 lane x, second pass)
      auto it = nodes_.find(n->id);
      if (it != nodes_.end() && it->second.fp == fp) continue;
      Memo& m = nodes_[n->id];
      m.fp = fp;
      m.minX = m.maxX = n->x;
      m.minZ = m.maxZ = n->z;
      dirtyNode(n->id);
    }
    std::vector<int> gone;
    for (const auto& [id, m] : nodes_)
      if (!seen.count(id)) gone.push_back(id);
    for (int id : gone) {
      if (!nodes_[id].found.empty()) stale_ = true;
      nodes_.erase(id);
    }
  }
  // (2.6 lane x, second pass: per tile, what the patches' operations take away of its buildings – a building in a
  //  road deleted is a change of its tile)
  if (pw.patches && pw.patches->version != goneOf_) {
    goneOf_ = pw.patches->version;
    buildingsGone_.clear();
    for (const patch::Loaded& l : pw.patches->patches) {
      if (!l.doc) continue;
      for (const patch::Op& o : l.doc->ops) {
        if ((o.op != "del" && o.op != "hide") || o.t.k != "building") continue;
        for (const std::string& key : bakedTiles(o.t)) {
          Fp g;
          g.add(buildingsGone_[key]);
          g.add(static_cast<uint64_t>(o.t.n + 11));
          g.str(o.op);
          g.str(l.doc->id);
          buildingsGone_[key] = g.h;
        }
      }
    }
  }
  // tiles
  if (pw.tiles) {
    std::unordered_set<std::string> seen;
    for (const auto& [key, tp] : pw.tiles->tiles) {
      if (!tp) continue;
      seen.insert(key);
      uint64_t fp = tileFp(*tp) ^ (tileFp26(pw, *tp) * 1099511628211ull);  // (2.6 lane x)
      if (const auto gone = buildingsGone_.find(key); gone != buildingsGone_.end()) fp ^= gone->second * 6364136223846793005ull;
      auto it = tiles_.find(key);
      if (it != tiles_.end() && it->second.fp == fp) continue;
      Memo& m = tiles_[key];
      m.fp = fp;
      m.minX = gridStart(tp->header.ix, TILE);
      m.minZ = gridStart(tp->header.iz, TILE);
      m.maxX = m.minX + TILE;
      m.maxZ = m.minZ + TILE;
      dirtyTile(key);
      if (first) continue;
      // (the signs of the junctions there)
      w.nodesInBox(m.minX - 40, m.minZ - 40, m.maxX + 40, m.maxZ + 40, [&](const Node& n) { dirtyNode(n.id); });
    }
    std::vector<std::string> gone;
    for (const auto& [key, m] : tiles_)
      if (!seen.count(key)) gone.push_back(key);
    for (const std::string& key : gone) {
      const Memo m = tiles_[key];
      if (!m.found.empty()) stale_ = true;
      tiles_.erase(key);
      w.nodesInBox(m.minX - 40, m.minZ - 40, m.maxX + 40, m.maxZ + 40, [&](const Node& n) { dirtyNode(n.id); });
    }
  }
}

bool Validator::update(double budgetMs, bool rescan) {
  const uint64_t before = version_;
  if (rescan) scan();
  // (2.6 lane x: the operations the applier could not place – looked at with every rescan: the reports are written
  //  as tiles and roads are made)
  if (rescan || contentDirty_) {
    contentDirty_ = false;
    std::vector<Finding> now = orphanFindings(ed_);
    if (signature(now) != signature(orphans_)) stale_ = true;
    orphans_ = std::move(now);
    // (second pass: the game's content and the areas' pictures)
    std::vector<Finding> content = contentFindings26(ed_, gameRoute);
    if (signature(content) != signature(content_)) stale_ = true;
    content_ = std::move(content);
  }
  const PickWorld pw = ed_.world();
  const double start = plat::nowMs();
  int k = 0;
  const auto put = [&](Memo& m, std::vector<Finding> found) {
    if (signature(found) != signature(m.found)) stale_ = true;
    m.found = std::move(found);
  };
  while (busy() && pw.world) {
    if ((++k & 7) == 0 && plat::nowMs() - start > budgetMs) break;
    if (!dirtyEdges_.empty()) {
      const int id = dirtyEdges_.front();
      dirtyEdges_.pop_front();
      dirtyEdgeSet_.erase(id);
      const Edge* e = pw.world->edges[id];
      auto it = edges_.find(id);
      if (!e || it == edges_.end()) continue;
      put(it->second, checkEdge(*pw.world, *e));
    } else if (!dirtyNodes_.empty()) {
      const int id = dirtyNodes_.front();
      dirtyNodes_.pop_front();
      dirtyNodeSet_.erase(id);
      const Node* n = pw.world->nodes[id];
      auto it = nodes_.find(id);
      if (!n || it == nodes_.end()) continue;
      std::vector<Finding> found = checkNode(*pw.world, pw.tiles, *n);
      for (Finding& f : checkNode26(*pw.world, *n)) found.push_back(std::move(f));  // (2.6 lane x, second pass)
      put(it->second, std::move(found));
    } else {
      const std::string key = dirtyTiles_.front();
      dirtyTiles_.pop_front();
      dirtyTileSet_.erase(key);
      auto it = tiles_.find(key);
      if (!pw.tiles || it == tiles_.end()) continue;
      const auto tile = pw.tiles->tiles.find(key);
      if (tile == pw.tiles->tiles.end() || !tile->second) continue;
      std::vector<Finding> found = checkTile(*pw.world, *tile->second);
      // (2.6 lane x: the checks of 2.6.0's things)
      for (Finding& f : checkTile26(pw, *tile->second)) found.push_back(std::move(f));
      for (Finding& f : checkDoors26(*tile->second)) found.push_back(std::move(f));  // (second pass)
      for (Finding& f : checkBuildings26(pw, *tile->second)) found.push_back(std::move(f));
      put(it->second, std::move(found));
    }
  }
  if (stale_) rebuild();
  return version_ != before;
}

void Validator::rebuild() {
  list_.clear();
  for (const auto* memos : {&edges_, &nodes_})
    for (const auto& [id, m] : *memos) list_.insert(list_.end(), m.found.begin(), m.found.end());
  for (const auto& [key, m] : tiles_) list_.insert(list_.end(), m.found.begin(), m.found.end());
  list_.insert(list_.end(), orphans_.begin(), orphans_.end());  // (2.6 lane x)
  list_.insert(list_.end(), content_.begin(), content_.end());
  nodeFound_.clear();
  for (const auto& [id, m] : nodes_)
    if (!m.found.empty()) nodeFound_.push_back({id, m.minX, m.minZ});
  std::sort(list_.begin(), list_.end(), [](const Finding& a, const Finding& b) {
    const int ka = kindOrder(a.kind), kb = kindOrder(b.kind);
    if (ka != kb) return ka < kb;
    return a.id < b.id;
  });
  // (2.6 lane x, second pass: a controller of several junctions finds the same at each – kept once)
  list_.erase(std::unique(list_.begin(), list_.end(), [](const Finding& a, const Finding& b) { return a.id == b.id; }), list_.end());
  stale_ = false;
  version_++;
}

std::vector<const Finding*> Validator::near(double x, double z, double r) const {
  std::vector<std::pair<double, const Finding*>> by;
  for (const Finding& f : list_) {
    const double d = f.anywhere ? 0 : std::hypot(f.x - x, f.z - z);  // (2.6 lane x: what has no place is near everywhere)
    if (d <= r) by.emplace_back(d, &f);
  }
  std::stable_sort(by.begin(), by.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<const Finding*> out;
  for (const auto& p : by) out.push_back(p.second);
  return out;
}

std::vector<const Finding*> Validator::ofRoad(int edge) const {
  std::vector<const Finding*> out;
  for (const Finding& f : list_)
    if (edge >= 0 && (f.edge == edge || f.other == edge)) out.push_back(&f);
  return out;
}

std::vector<const Finding*> Validator::ofThing(const Thing& t) const {
  std::vector<const Finding*> out;
  if (t.kind == "edge") return ofRoad(t.ref.n);
  for (const Finding& f : list_) {
    if (t.kind == "node" && f.node >= 0 && f.node == t.ref.n) out.push_back(&f);
    else if ((t.kind == "sign" || t.kind == "object") && f.thing == t.kind && f.tile == t.tile && f.ed == t.ed && t.ed != patch::ED_UNKNOWN) out.push_back(&f);
    // (2.6 lane x, second pass: the lights, a building)
    else if (t.kind == "signal" && f.sc >= 0 && f.sc == t.ref.n) out.push_back(&f);
    else if (t.kind == "building" && f.thing == "building" && f.tile == t.ref.tile && static_cast<int>(f.index) == t.ref.n) out.push_back(&f);
  }
  return out;
}

const Finding* Validator::find(const std::string& id) const {
  for (const Finding& f : list_)
    if (f.id == id) return &f;
  return nullptr;
}

// --- the fixes -----------------------------------------------------------------------------------------------------

namespace {

/** What a batch of fixes does: changes of roads' members (gathered per road), changes of things, of the network's structure. */
class Batch {
 public:
  explicit Batch(Editor& ed) : ed_(ed) {}

  World* world() const { return ed_.world().world; }

  /** the record of a road as the changes so far leave it */
  Json& record(const Edge& e) { return road(e).rec; }
  void change(const Edge& e, const Json& change) {
    Road& r = road(e);
    for (const auto& m : change.object) r.change.set(m.first, m.second);
    roadChanged(r.rec, change);
  }
  /** a thing already changed in this batch (a key of its own) */
  bool touch(const std::string& key) { return !touched_.insert(key).second; }
  std::vector<patch::Op> things, structure;
  /** (lane C, R5) the roads the ground is to be sunk under */
  std::vector<int> sinkRoads;

  Step finish(const std::string& label, const std::string& what) {
    Step s;
    s.label = label;
    s.what = what;
    World* w = world();
    std::vector<std::pair<int, Json>> changes;
    for (Road& r : roads_) {
      if (r.change.object.empty()) continue;
      patch::Op o;
      o.op = "set";
      o.t = ed_.roadRef(*r.e);
      o.v = r.change;
      o.was = Json::makeObject();
      for (const auto& m : r.change.object)
        if (m.first != "bn") o.was.set(m.first, patch::memberAt(r.base, m.first));
      s.ops.push_back(std::move(o));
      changes.emplace_back(r.e->id, r.change);
    }
    // wider or narrower roads move the corners of the junctions at their ends (as Editor::changeRoads)
    if (w && !changes.empty()) {
      const CutChanges cuts = junctionCutsFor(*w, changes);
      for (const CutChanges::Of& of : cuts.edges) {
        patch::Op* own = nullptr;
        for (patch::Op& o : s.ops)
          if (o.t.k == "edge" && o.t.n == of.id) own = &o;
        if (!own) {
          const Edge* e = w->edges[of.id];
          if (!e) continue;
          patch::Op o;
          o.op = "set";
          o.t = ed_.roadRef(*e);
          o.v = Json::makeObject();
          o.was = Json::makeObject();
          s.ops.push_back(std::move(o));
          own = &s.ops.back();
        }
        for (const auto& m : of.v.object) own->v.set(m.first, m.second);
        for (const auto& m : of.was.object) own->was.set(m.first, m.second);
      }
      for (const CutChanges::Of& of : cuts.nodes) {
        const Node* n = w->nodes[of.id];
        if (!n) continue;
        patch::Op o;
        o.op = "set";
        o.t = ed_.junctionRef(*n);
        o.v = of.v;
        o.was = of.was;
        s.ops.push_back(std::move(o));
      }
    }
    for (patch::Op& o : things) s.ops.push_back(std::move(o));
    for (patch::Op& o : structure) s.ops.push_back(std::move(o));
    // (lane C, R5: the ground sunk under roads – worked out on the loaded tiles, which are left as they were: the
    //  step, once in force, changes them)
    if (w && !sinkRoads.empty() && ed_.world().tiles) {
      std::vector<const Edge*> roads;
      for (int id : sinkRoads)
        if (const Edge* e = w->edges[id]) roads.push_back(e);
      TerrainChange change(ed_.world().tiles);
      sinkUnder(*ed_.world().tiles, *w, roads, change);
      for (patch::Op& o : change.ops()) s.ops.push_back(std::move(o));
      change.revert();
    }
    return s;
  }

 private:
  struct Road {
    const Edge* e;
    Json base, rec, change;
  };
  Editor& ed_;
  std::vector<Road> roads_;
  std::unordered_set<std::string> touched_;
  Road& road(const Edge& e) {
    for (Road& r : roads_)
      if (r.e == &e) return r;
    const Json rec = roadRecord(e);
    roads_.push_back(Road{&e, rec, rec, Json::makeObject()});
    return roads_.back();
  }
};

/** the thing of a tile's list a finding is about, as it is now (found by its `ed` if the list moved) */
std::optional<Thing> thingOf(const Editor& ed, const Finding& f) {
  const PickWorld pw = ed.world();
  if (!pw.tiles || f.thing.empty()) return std::nullopt;
  const auto it = pw.tiles->tiles.find(f.tile);
  if (it == pw.tiles->tiles.end() || !it->second) return std::nullopt;
  const LoadedTile& tile = *it->second;
  if (f.thing == "sign") {
    const auto& list = tile.header.signs;
    size_t k = f.index;
    if (k >= list.size() || list[k].ed != f.ed) {
      k = list.size();
      for (size_t i = 0; i < list.size(); i++)
        if (list[i].ed == f.ed) k = i;
    }
    if (k >= list.size()) return std::nullopt;
    Thing t = signThing(tile, k, pw.patches);
    if (!t.editable()) return std::nullopt;
    return t;
  }
  const auto& list = tile.header.objects;
  size_t k = f.index;
  if (k >= list.size() || list[k].ed != f.ed) {
    k = list.size();
    for (size_t i = 0; i < list.size(); i++)
      if (list[i].ed == f.ed) k = i;
  }
  if (k >= list.size()) return std::nullopt;
  Thing t = objectThing(tile, k, pw.patches);
  if (!t.editable()) return std::nullopt;
  return t;
}

/** a thing of a tile's list moved (and turned): as Editor::moveTo writes it – into another tile, gone and new */
void moveOps(Editor& ed, const Thing& t, double x, double z, std::optional<double> yaw, std::vector<patch::Op>& out) {
  x = vcm(x);
  z = vcm(z);
  const double y = ed.standAt(x, z, t.y);
  if (tileKey(gridIndex(x, TILE), gridIndex(z, TILE)) == tileKey(gridIndex(t.x, TILE), gridIndex(t.z, TILE))) {
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    o.v.set("x", Json(x));
    o.v.set("z", Json(z));
    o.was.set("x", t.record.at("x"));
    o.was.set("z", t.record.at("z"));
    if (y == y) {
      o.v.set("y", Json(vcm(y)));
      o.was.set("y", t.record.at("y"));
    }
    if (yaw) {
      o.v.set("yaw", Json(*yaw));
      o.was.set("yaw", t.record.at("yaw"));
    }
    out.push_back(std::move(o));
    return;
  }
  patch::Op del;
  del.op = "del";
  del.t = t.ref;
  patch::Op add;
  add.op = "add";
  add.id = ed.session.newThingId();
  add.k = t.kind;
  add.v = t.record;
  add.v.set("x", Json(x));
  add.v.set("z", Json(z));
  if (y == y) add.v.set("y", Json(vcm(y)));
  if (yaw) add.v.set("yaw", Json(*yaw));
  out.push_back(std::move(del));
  out.push_back(std::move(add));
}

/** a post's plates set (none left on either side: the post goes) */
void platesOps(const Thing& t, const Json& plates, std::vector<patch::Op>& out) {
  patch::Op o;
  o.t = t.ref;
  const Json& back = t.record.at("b");
  if (plates.array.empty() && !(back.isArray() && !back.array.empty())) {
    o.op = "del";
  } else {
    o.op = "set";
    o.v = Json::makeObject();
    o.v.set("s", plates);
    o.was = Json::makeObject();
    o.was.set("s", t.record.at("s"));
  }
  out.push_back(std::move(o));
}

/** the signs an arm of a junction wants for its role (as junctionSignOps for that one arm; a 306 is not put up where none stands) */
void armSignOps(Editor& ed, const Node& n, const Arm& arm, std::vector<patch::Op>& out) {
  const PickWorld pw = ed.world();
  if (!pw.tiles) return;
  const Edge& e = *arm.edge;
  const bool forward = !arm.out;
  const std::string want = rolePlate(arm.role);
  const double line = std::max(arm.stopS, arm.cut);
  bool there = false;
  std::vector<std::pair<Thing, size_t>> family;
  armPosts(*pw.tiles, n, arm, [&](const LoadedTile& tile, size_t k) {
    const SignPost& p = tile.header.signs[k];
    for (size_t q = 0; q < p.s.size(); q++) {
      if (!priorityFamily(p.s[q])) continue;
      if (!want.empty() && baseOf(p.s[q]) == want) there = true;
      else family.emplace_back(signThing(tile, k, pw.patches), q);
    }
  });
  for (const auto& [post, q] : family) {
    if (!post.editable()) continue;
    const Json plates = post.record.at("s");
    if (!plates.isArray() || q >= plates.array.size()) continue;
    Json now = plates;
    if (!want.empty() && !there) {
      now.array[q] = Json(want);
      there = true;
    } else {
      now.array.erase(now.array.begin() + static_cast<long>(q));
    }
    platesOps(post, now, out);
  }
  if (want.empty() || there || arm.role == ROLE_PRIORITY) return;
  // a new post: on the right of who comes, 2 m before the line
  const double into = std::min(line + 2, e.len / 2);
  const double s = arm.out ? into : e.len - into;
  PolySample at;
  samplePolyline(e.pl, s, at);
  const double dir = forward ? 1 : -1;
  const double nx = at.tz, nz = -at.tx;
  const double side = e.width / 2 + (arm.out ? e.swR : e.swL) * 0.5 + 0.6;
  const double x = vcm(at.x - dir * nx * side), z = vcm(at.z - dir * nz * side);
  patch::Op o;
  o.op = "add";
  o.k = "sign";
  o.id = ed.session.newThingId();
  o.v = Json::makeObject();
  o.v.set("x", Json(x));
  o.v.set("z", Json(z));
  const double y = ed.standAt(x, z, at.y);
  if (y == y) o.v.set("y", Json(vcm(y)));
  o.v.set("yaw", Json(std::round(std::atan2(dir * at.tx, dir * at.tz) * 10000) / 10000));
  o.v.set("h", Json(2.2));
  Json plates = Json::makeArray();
  plates.push(Json(want));
  o.v.set("s", std::move(plates));
  out.push_back(std::move(o));
}

/** the road's forbidden turns as the world has them, without those over one junction */
Json bansWithout(const World& w, const Edge& e, int via) {
  Json out = Json::makeArray();
  for (const Node* n : {e.a, e.b}) {
    if (!n || n->stub || n->id == via || (n == e.b && e.a == e.b)) continue;
    for (const Arm* to : n->arms)
      if (to->edge && w.isBanned(e.id, n->id, to->edge->id)) {
        out.push(Json(n->id));
        out.push(Json(to->edge->id));
      }
  }
  return out;
}

/** one fix of a finding into the batch; false: it cannot be made (now) */
bool addFix(Editor& ed, Batch& b, const Finding& f, const std::string& fix) {
  World* w = b.world();
  if (!w) return false;
  const Edge* e = f.edge >= 0 ? w->edges[f.edge] : nullptr;
  const Edge* other = f.other >= 0 ? w->edges[f.other] : nullptr;
  const Node* n = f.node >= 0 ? w->nodes[f.node] : nullptr;
  const auto sectionFix = [&](const Edge& road, const std::function<bool(Section&)>& how) {
    if (b.touch("road:" + std::to_string(road.id) + ":" + fix + ":" + std::to_string(f.side))) return false;
    const Json& rec = b.record(road);
    Section s = sectionOf(rec);
    if (!how(s)) return false;
    const Json change = sectionChange(rec, s);
    if (!change.isObject() || change.object.empty()) return false;
    b.change(road, change);
    return true;
  };
  // (lane C, R5: the ground under the road lowered – made when the batch is finished, all roads at once)
  if (fix == "sinkGround") {
    if (!e || b.touch("sink:" + std::to_string(e->id))) return false;
    b.sinkRoads.push_back(e->id);
    return true;
  }
  if (fix == "narrowWalk" || fix == "dropWalk") {
    if (!e || f.side == 0) return false;
    const double to = fix == "dropWalk" ? 0 : f.m;
    return sectionFix(*e, [&](Section& s) {
      if (s.side(-f.side).walk <= to + 0.01) return false;
      s.side(-f.side).walk = to;
      return true;
    });
  }
  if (fix == "shareWalks") {
    if (!e || !other || f.side == 0 || f.otherSide == 0) return false;
    const bool one = sectionFix(*e, [&](Section& s) {
      if (s.side(-f.side).walk <= f.n + 0.01) return false;
      s.side(-f.side).walk = f.n;
      return true;
    });
    const bool two = sectionFix(*other, [&](Section& s) {
      if (s.side(-f.otherSide).walk <= f.m + 0.01) return false;
      s.side(-f.otherSide).walk = f.m;
      return true;
    });
    return one || two;
  }
  if (fix == "carryWalk") {
    if (!e || f.side == 0) return false;
    return sectionFix(*e, [&](Section& s) {
      if (s.side(-f.side).walk >= f.n - 0.01) return false;
      s.side(-f.side).walk = f.n;
      return true;
    });
  }
  if (fix == "shareLanes") {
    if (!e) return false;
    // (the section as the record has it: its lanes' width follows from the room they have)
    return sectionFix(*e, [](Section&) { return true; });
  }
  if (fix == "widen") {
    if (!e) return false;
    const int lanes = std::max(1, e->lanesF + e->lanesB);
    return sectionFix(*e, [&](Section& s) {
      s.laneRoom = vcm(e->laneW * lanes);
      return true;
    });
  }
  if (fix == "matchWidth") {
    if (!e || !other) return false;
    const double by = other->width - e->width;
    return sectionFix(*e, [&](Section& s) {
      if (s.laneRoom + by < 2) return false;
      s.laneRoom = vcm(s.laneRoom + by);
      return true;
    });
  }
  if (fix == "twoWay") {
    if (!e || b.touch("road:" + std::to_string(e->id) + ":dir")) return false;
    const Json change = roadChange(b.record(*e), "dir", Json(0));
    if (!change.isObject() || change.object.empty()) return false;
    b.change(*e, change);
    return true;
  }
  if (fix == "allowTurns") {
    if (!e || !n || b.touch("road:" + std::to_string(e->id) + ":bn")) return false;
    Json change = Json::makeObject();
    change.set("bn", bansWithout(*w, *e, n->id));
    b.change(*e, change);
    return true;
  }
  if (fix == "delRoad") {
    if (!e || b.touch("net:" + std::to_string(e->id))) return false;
    patch::Op o;
    o.op = "del";
    o.t = ed.roadRef(*e);
    b.structure.push_back(std::move(o));
    return true;
  }
  if (fix == "weld") {
    const Node* into = f.arm >= 0 ? w->nodes[f.arm] : nullptr;
    if (!n || !into || into->stub || b.touch("net:n" + std::to_string(n->id)) || b.touch("net:n" + std::to_string(into->id))) return false;
    patch::Op o;
    o.op = "weld";
    o.t = ed.junctionRef(*n);
    o.v = Json::makeObject();
    o.v.set("into", patch::refToJson(ed.junctionRef(*into)));
    b.structure.push_back(std::move(o));
    return true;
  }
  if (fix == "joinRoad") {
    if (!n || !other || b.touch("net:n" + std::to_string(n->id)) || b.touch("net:" + std::to_string(other->id))) return false;
    if (f.m < 1 || f.m > other->len - 1) return false;
    patch::Op cut;
    cut.op = "split";
    cut.id = ed.session.newThingId();
    cut.t = ed.roadRef(*other);
    cut.v = Json::makeObject();
    cut.v.set("s", Json(vcm(f.m)));
    patch::Ref made;
    made.k = "node";
    made.p = ed.session.id + ":" + cut.id;
    made.at = {vcm(f.toX), vcm(f.toZ)};
    patch::Op weld;
    weld.op = "weld";
    weld.t = ed.junctionRef(*n);
    weld.v = Json::makeObject();
    weld.v.set("into", patch::refToJson(made));
    b.structure.push_back(std::move(cut));
    b.structure.push_back(std::move(weld));
    return true;
  }
  if (fix == "prioritySigns") {
    if (!n || f.arm < 0 || static_cast<size_t>(f.arm) >= n->arms.size() || b.touch("arm:" + std::to_string(n->id) + ":" + std::to_string(f.arm))) return false;
    const size_t before = b.things.size();
    armSignOps(ed, *n, *n->arms[static_cast<size_t>(f.arm)], b.things);
    return b.things.size() > before;
  }
  if (fix == "roadToSign") {
    if (!e) return false;
    const std::optional<Thing> t = thingOf(ed, f);
    if (!t) return false;
    PolyProjection pr;
    projectOnPolyline(e->pl, t->x, t->z, pr);
    PolySample at;
    samplePolyline(e->pl, pr.s, at);
    const double yaw = t->record.at("yaw").asNum();
    const bool forward = at.tx * std::sin(yaw) + at.tz * std::cos(yaw) > 0;
    const std::optional<Json> says = signMeaning(f.code, forward);
    if (!says || b.touch("road:" + std::to_string(e->id) + ":limit")) return false;
    Json change = Json::makeObject();
    for (const auto& m : says->object)
      if (!patch::sameValue(patch::memberAt(b.record(*e), m.first), m.second)) change.set(m.first, m.second);
    if (change.object.empty()) return false;
    b.change(*e, change);
    return true;
  }
  // --- 2.6 lane x, second pass: a junction's corners half as round; the lights' programme; a building deleted ---
  if (fix == "smallerCorners") {
    if (!n || n->stub || n->arms.size() < 3 || b.touch("corners:" + std::to_string(n->id))) return false;
    Node& nn = *w->nodes[n->id];
    std::vector<double> want = nn.fr;
    want.resize(nn.arms.size(), 0);
    bool any = false;
    for (const int c : {f.arm, f.plate})
      if (c >= 0 && static_cast<size_t>(c) < want.size() && want[static_cast<size_t>(c)] > 0.1) {
        want[static_cast<size_t>(c)] = std::floor(want[static_cast<size_t>(c)] * 50) / 100;
        any = true;
      }
    if (!any) return false;
    const CutsAnew anew = cutsWithRadii(nn, want);
    const auto numbers = [](const std::vector<double>& v) {
      Json a = Json::makeArray();
      for (double x : v) a.push(Json(vcm(x)));
      return a;
    };
    patch::Op o;
    o.op = "set";
    o.t = ed.junctionRef(nn);
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    o.v.set("fr", numbers(anew.fr));
    o.was.set("fr", numbers(nn.fr));
    b.things.push_back(std::move(o));
    // (where its roads end follows the corners)
    for (size_t i = 0; i < nn.arms.size() && i < anew.cut.size(); i++) {
      const Arm& a = *nn.arms[i];
      const double was = a.out ? a.edge->cutA : a.edge->cutB;
      if (std::abs(anew.cut[i] - was) < 0.005) continue;
      patch::Op c;
      c.op = "set";
      c.t = ed.roadRef(*a.edge);
      c.v = Json::makeObject();
      c.was = Json::makeObject();
      c.v.set(a.out ? "ca" : "cb", Json(anew.cut[i]));
      c.was.set(a.out ? "ca" : "cb", Json(vcm(was)));
      b.things.push_back(std::move(c));
    }
    return true;
  }
  if (fix == "signalSplit" || fix == "signalGreenWith") {
    if (f.sc < 0 || b.touch("signal:" + std::to_string(f.sc))) return false;
    const std::optional<Thing> lights = signalThing(*w, f.sc);
    if (!lights) return false;
    std::vector<Phase> phases = phasesOf(lights->record);
    const int groups = groupsOf(lights->record);
    const int g = static_cast<int>(f.n) - 1, h = static_cast<int>(f.m) - 1;
    if (g < 0 || h < 0) return false;
    bool changed = false;
    for (size_t k = 0; k < phases.size(); k++) {
      if (fix == "signalSplit") {
        const int red = static_cast<int>(f.index), other = red == g ? h : g;
        if (letterAt(phases[k], red) == 'G' && letterAt(phases[k], other) == 'G') changed = setPhaseLetter(phases, k, red, 'R', groups) || changed;
      } else {
        changed = setPhaseLetter(phases, k, g, letterAt(phases[k], h), groups) || changed;
      }
    }
    if (!changed) return false;
    patch::Op o;
    o.op = "set";
    o.t = lights->ref;
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    o.v.set("phases", phasesJson(phases));
    o.was.set("phases", lights->record.at("phases"));
    b.things.push_back(std::move(o));
    return true;
  }
  if (fix == "delBuilding") {
    const std::optional<Thing> house = findingThing(ed, f);
    if (!house || house->kind != "building" || b.touch("building:" + f.tile + ":" + std::to_string(f.index))) return false;
    patch::Op o;
    o.op = "del";
    o.t = house->ref;
    b.things.push_back(std::move(o));
    return true;
  }
  // --- 2.8.0: algorithmic suggested fixes (all undoable in a single editor step) ---
  if (fix == "signalAddPhase") {
    if (f.sc < 0 || b.touch("signal:" + std::to_string(f.sc))) return false;
    const std::optional<Thing> lights = signalThing(*w, f.sc);
    if (!lights) return false;
    std::vector<Phase> phases = phasesOf(lights->record);
    const int groups = std::max(groupsOf(lights->record), static_cast<int>(f.n));
    const int g = static_cast<int>(f.n) - 1;
    if (g < 0 || groups <= 0) return false;
    const auto makeStr = [&](char ch) {
      std::string s(static_cast<size_t>(groups), 'R');
      s[static_cast<size_t>(g)] = ch;
      return s;
    };
    phases.push_back(Phase{1.0, makeStr('Y')});
    phases.push_back(Phase{12.0, makeStr('G')});
    phases.push_back(Phase{3.0, makeStr('A')});
    phases.push_back(Phase{2.0, std::string(static_cast<size_t>(groups), 'R')});
    patch::Op o;
    o.op = "set";
    o.t = lights->ref;
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    o.v.set("phases", phasesJson(phases));
    o.was.set("phases", lights->record.at("phases"));
    b.things.push_back(std::move(o));
    return true;
  }
  if (fix == "signalSeparate") {
    if (f.sc < 0 || b.touch("signal:" + std::to_string(f.sc))) return false;
    const std::optional<Thing> lights = signalThing(*w, f.sc);
    if (!lights) return false;
    const std::vector<Phase> oldPhases = phasesOf(lights->record);
    const int groups = std::max(groupsOf(lights->record), static_cast<int>(std::max(f.n, f.m)));
    const int ga = static_cast<int>(f.n) - 1, gb = static_cast<int>(f.m) - 1;
    if (ga < 0 || gb < 0 || ga == gb || groups <= 0) return false;
    std::vector<Phase> next;
    bool splitAny = false;
    for (const Phase& p : oldPhases) {
      if (letterAt(p, ga) == 'G' && letterAt(p, gb) == 'G' && p.d > 0) {
        splitAny = true;
        const double half = std::max(6.0, std::round(p.d * 0.5));
        std::string sA = p.s;
        if (static_cast<int>(sA.size()) < groups) sA.resize(static_cast<size_t>(groups), sA.empty() ? 'R' : sA.back());
        std::string sB = sA;
        sA[static_cast<size_t>(gb)] = 'R';
        sB[static_cast<size_t>(ga)] = 'R';
        std::string sAamb = sA;
        sAamb[static_cast<size_t>(ga)] = 'A';
        std::string sAllR(static_cast<size_t>(groups), 'R');
        std::string sBprep = sAllR;
        sBprep[static_cast<size_t>(gb)] = 'Y';
        std::string sBamb = sB;
        sBamb[static_cast<size_t>(gb)] = 'A';
        next.push_back(Phase{half, sA});
        next.push_back(Phase{3.0, sAamb});
        next.push_back(Phase{2.0, sAllR});
        next.push_back(Phase{1.0, sBprep});
        next.push_back(Phase{half, sB});
        next.push_back(Phase{3.0, sBamb});
        next.push_back(Phase{2.0, sAllR});
      } else {
        next.push_back(p);
      }
    }
    if (!splitAny) return false;
    patch::Op o;
    o.op = "set";
    o.t = lights->ref;
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    o.v.set("phases", phasesJson(next));
    o.was.set("phases", lights->record.at("phases"));
    b.things.push_back(std::move(o));
    return true;
  }
  if (fix == "trimCornerWalks") {
    if (!n || n->stub || n->arms.size() < 3 || b.touch("corners:" + std::to_string(n->id))) return false;
    Node& nn = *w->nodes[n->id];
    bool any = false;
    // Trim sidewalks along the two intersecting corner sectors to give kerb lines clearance
    for (const int c : {f.arm, f.plate}) {
      if (c < 0 || static_cast<size_t>(c) >= nn.arms.size()) continue;
      const Arm& a0 = *nn.arms[static_cast<size_t>(c)];
      const Arm& a1 = *nn.arms[(static_cast<size_t>(c) + 1) % nn.arms.size()];
      if (a0.edge) {
        const int side = a0.out ? -1 : 1;
        any = sectionFix(*a0.edge, [&](Section& s) {
          if (s.side(-side).walk <= 0.05) return false;
          s.side(-side).walk = 0.0;
          return true;
        }) || any;
      }
      if (a1.edge) {
        const int side = a1.out ? 1 : -1;
        any = sectionFix(*a1.edge, [&](Section& s) {
          if (s.side(-side).walk <= 0.05) return false;
          s.side(-side).walk = 0.0;
          return true;
        }) || any;
      }
    }
    // Also ensure both corner radii are zeroed cleanly
    std::vector<double> want = nn.fr;
    want.resize(nn.arms.size(), 0);
    bool frChanged = false;
    for (const int c : {f.arm, f.plate})
      if (c >= 0 && static_cast<size_t>(c) < want.size() && want[static_cast<size_t>(c)] > 0.01) {
        want[static_cast<size_t>(c)] = 0.0;
        frChanged = true;
      }
    if (frChanged) {
      const CutsAnew anew = cutsWithRadii(nn, want);
      const auto numbers = [](const std::vector<double>& v) {
        Json a = Json::makeArray();
        for (double x : v) a.push(Json(vcm(x)));
        return a;
      };
      patch::Op o;
      o.op = "set";
      o.t = ed.junctionRef(nn);
      o.v = Json::makeObject();
      o.was = Json::makeObject();
      o.v.set("fr", numbers(anew.fr));
      o.was.set("fr", numbers(nn.fr));
      b.things.push_back(std::move(o));
      any = true;
    }
    return any;
  }
  if (fix == "extendToRoad") {
    if (!e || !n || b.touch("geom:" + std::to_string(e->id))) return false;
    std::vector<double> line = e->pl.pts;
    if (line.size() < 6 || line.size() % 3 != 0) return false;
    const double ty = ed.standAt(f.toX, f.toZ, n->y);
    if (e->a == n) {
      line.insert(line.begin(), {vcm(f.toX), vcm(std::isfinite(ty) ? ty : n->y), vcm(f.toZ)});
    } else if (e->b == n) {
      line.push_back(vcm(f.toX));
      line.push_back(vcm(std::isfinite(ty) ? ty : n->y));
      line.push_back(vcm(f.toZ));
    } else {
      return false;
    }
    patch::Op o;
    o.op = "geom";
    o.t = ed.roadRef(*e);
    o.p = std::move(line);
    o.was = Json(patch::netLineHash(e->pl.pts));
    b.things.push_back(std::move(o));
    return true;
  }
  if (fix == "separateRoads") {
    if (!e || !other || b.touch("geom:" + std::to_string(e->id))) return false;
    std::vector<double> line = e->pl.pts;
    if (line.size() < 6 || line.size() % 3 != 0) return false;
    const size_t nv = line.size() / 3;
    // Compute mean lateral push vector away from `other`
    const double clearDist = (e->width + other->width) * 0.5 + std::max(e->swL, e->swR) + 0.5;
    double sumNx = 0.0, sumNz = 0.0;
    for (size_t i = 0; i < nv; i++) {
      PolyProjection pr;
      projectOnPolyline(other->pl, line[i * 3], line[i * 3 + 2], pr);
      PolySample at;
      samplePolyline(other->pl, pr.s, at);
      const double rx = -at.tz, rz = at.tx;
      const double sgn = pr.off >= 0 ? 1.0 : -1.0;
      sumNx += rx * sgn;
      sumNz += rz * sgn;
    }
    double nl = std::hypot(sumNx, sumNz);
    if (nl < 1e-4) {
      PolySample mid;
      samplePolyline(e->pl, e->len * 0.5, mid);
      sumNx = -mid.tz;
      sumNz = mid.tx;
      nl = std::hypot(sumNx, sumNz);
    }
    if (nl < 1e-4) return false;
    sumNx /= nl;
    sumNz /= nl;
    // If the road has only 2 vertices, subdivide first so endpoints stay cleanly anchored if attached to junctions
    const bool pinA = e->a && e->a->arms.size() > 1;
    const bool pinB = e->b && e->b->arms.size() > 1;
    if (nv == 2 && (pinA || pinB)) {
      const double mx = (line[0] + line[3]) * 0.5, my = (line[1] + line[4]) * 0.5, mz = (line[2] + line[5]) * 0.5;
      line = {line[0], line[1], line[2], mx, my, mz, line[3], line[4], line[5]};
    }
    const size_t n2 = line.size() / 3;
    bool moved = false;
    for (size_t i = 0; i < n2; i++) {
      if ((i == 0 && pinA) || (i + 1 == n2 && pinB)) continue;
      line[i * 3] = vcm(line[i * 3] + sumNx * clearDist);
      line[i * 3 + 2] = vcm(line[i * 3 + 2] + sumNz * clearDist);
      const double y = ed.standAt(line[i * 3], line[i * 3 + 2], line[i * 3 + 1]);
      if (std::isfinite(y)) line[i * 3 + 1] = vcm(y);
      moved = true;
    }
    if (!moved) return false;
    patch::Op o;
    o.op = "geom";
    o.t = ed.roadRef(*e);
    o.p = std::move(line);
    o.was = Json(patch::netLineHash(e->pl.pts));
    b.things.push_back(std::move(o));
    return true;
  }
  if (fix == "smoothSlope") {
    if (!e || b.touch("geom:" + std::to_string(e->id))) return false;
    std::vector<double> line = e->pl.pts;
    if (line.size() < 9 || line.size() % 3 != 0) return false;
    const size_t nv = line.size() / 3;
    std::vector<double> cum(nv, 0.0);
    for (size_t i = 1; i < nv; i++) {
      cum[i] = cum[i - 1] + std::hypot(line[i * 3] - line[(i - 1) * 3], line[i * 3 + 2] - line[(i - 1) * 3 + 2]);
    }
    const double total = cum.back();
    if (total < 1.0) return false;
    const double y0 = line[1], y1 = line[(nv - 1) * 3 + 1];
    for (size_t i = 1; i + 1 < nv; i++) {
      const double t = cum[i] / total;
      line[i * 3 + 1] = vcm(y0 + (y1 - y0) * t);
    }
    patch::Op o;
    o.op = "geom";
    o.t = ed.roadRef(*e);
    o.p = std::move(line);
    o.was = Json(patch::netLineHash(e->pl.pts));
    b.things.push_back(std::move(o));
    return true;
  }
  if (fix == "shiftBuilding") {
    const std::optional<Thing> house = findingThing(ed, f);
    if (!house || house->kind != "building" || !e || b.touch("building:" + f.tile + ":" + std::to_string(f.index))) return false;
    const std::optional<BuildingSpec> spec = buildingOf(ed, house->ref);
    if (!spec || spec->p.size() < 6) return false;
    // Project centroid onto intruding road and shift footprint cleanly past its carriageway + pavement
    PolyProjection pr;
    projectOnPolyline(e->pl, f.x, f.z, pr);
    PolySample at;
    samplePolyline(e->pl, pr.s, at);
    const double sgn = pr.off >= 0 ? 1.0 : -1.0;
    const double nx = -at.tz * sgn, nz = at.tx * sgn;
    double maxBack = 0.0;
    for (size_t i = 0; i + 1 < spec->p.size(); i += 2) {
      const double proj = (spec->p[i] - at.x) * nx + (spec->p[i + 1] - at.z) * nz;
      maxBack = std::max(maxBack, -proj);
    }
    const double sw = sgn > 0 ? e->swL : e->swR;
    const double shift = maxBack + e->width * 0.5 + sw + 1.0;
    Json pts = Json::makeArray();
    for (size_t i = 0; i + 1 < spec->p.size(); i += 2) {
      pts.push(Json(vcm(spec->p[i] + nx * shift)));
      pts.push(Json(vcm(spec->p[i + 1] + nz * shift)));
    }
    Json mem = Json::makeObject();
    mem.set("p", std::move(pts));
    const std::optional<patch::Op> op = buildingChangeOp(ed, house->ref, mem);
    if (!op) return false;
    b.things.push_back(*op);
    return true;
  }
  // --- 2.6 lane x: end ---
  // --- the things of the tiles' lists ---
  const std::optional<Thing> t = thingOf(ed, f);
  if (!t || b.touch("thing:" + f.thing + ":" + f.tile + ":" + std::to_string(f.ed))) return false;
  if (fix == "signToRoad" || fix == "swapArrow" || fix == "delPlate") {
    const Json plates = t->record.at("s");
    if (!plates.isArray() || f.plate < 0 || static_cast<size_t>(f.plate) >= plates.array.size()) return false;
    Json now = plates;
    const std::string was = plates.array[static_cast<size_t>(f.plate)].asStr();
    if (fix == "delPlate") {
      now.array.erase(now.array.begin() + f.plate);
    } else if (fix == "swapArrow") {
      now.array[static_cast<size_t>(f.plate)] = Json(std::string(baseOf(was) == "220-10" ? "220-20" : "220-10"));
    } else {
      if (f.m <= 0) return false;
      now.array[static_cast<size_t>(f.plate)] = Json("274-" + std::to_string(static_cast<int>(std::lround(f.m))));
    }
    platesOps(*t, now, b.things);
    return true;
  }
  if (fix == "turnSign") {
    const double yaw = t->record.at("yaw").asNum() + 3.141592653589793;
    const double turned = std::round(std::atan2(std::sin(yaw), std::cos(yaw)) * 10000) / 10000;
    moveOps(ed, *t, f.toX, f.toZ, turned, b.things);
    return true;
  }
  if (fix == "moveOut" || fix == "moveStop" || fix == "moveApart" /* 2.6 lane x */) {
    moveOps(ed, *t, f.toX, f.toZ, std::nullopt, b.things);
    return true;
  }
  // --- 2.6 lane x: a thing let go of what it was fixed to; a picture taken off its model ---
  if (fix == "standFree" || fix == "dropPicture") {
    const char* member = fix == "standFree" ? "on" : "tex";
    if (t->record.at(member).isNull()) return false;
    patch::Op o;
    o.op = "set";
    o.t = t->ref;
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    o.v.set(member, Json());
    o.was.set(member, t->record.at(member));
    b.things.push_back(std::move(o));
    return true;
  }
  // --- 2.6 lane x: end ---
  if (fix == "snapToGround") {
    patch::Op o;
    o.op = "set";
    o.t = t->ref;
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    o.v.set("dy", Json(0.0));
    o.was.set("dy", t->record.at("dy"));
    b.things.push_back(std::move(o));
    return true;
  }
  if (fix == "replacePlaceholder") {
    patch::Op o;
    o.op = "set";
    o.t = t->ref;
    o.v = Json::makeObject();
    o.was = Json::makeObject();
    o.v.set("k", Json("bollard"));
    o.v.set("a", Json());
    o.was.set("k", t->record.at("k"));
    o.was.set("a", t->record.at("a"));
    b.things.push_back(std::move(o));
    return true;
  }
  if (fix == "delThing") {
    patch::Op o;
    o.op = "del";
    o.t = t->ref;
    b.things.push_back(std::move(o));
    return true;
  }
  return false;
}

}  // namespace

std::optional<Thing> findingThing(const Editor& ed, const Finding& f) {
  const PickWorld pw = ed.world();
  if (!pw.world) return std::nullopt;
  // --- 2.6 lane x, second pass: the lights; a building; a junction's corners ---
  if (f.sc >= 0) return signalThing(*pw.world, f.sc);
  if (f.thing == "building") {
    if (!pw.tiles) return std::nullopt;
    const auto it = pw.tiles->tiles.find(f.tile);
    if (it == pw.tiles->tiles.end() || !it->second || buildingRing(*it->second, f.index).size() < 6) return std::nullopt;
    if (pw.patches && bakedIsGone(*pw.patches, *it->second, buildingThing(*it->second, f.index, f.x, 0, f.z).ref)) return std::nullopt;
    return buildingThing(*it->second, f.index, f.x, pw.tiles->heightAt(f.x, f.z), f.z);
  }
  if (f.kind == "cornersCross" && f.node >= 0) {
    const Node* n = pw.world->nodes[f.node];
    if (n && !n->stub) return junctionThing(*n, pw.patches);
    return std::nullopt;
  }
  if (contentFinding(f.kind)) return std::nullopt;
  // --- 2.6 lane x: end ---
  if (!f.thing.empty()) return thingOf(ed, f);
  const bool junction = f.kind == "noWayOut" || f.kind == "noTurn" || f.kind == "priorityMissing" || f.kind == "priorityWrong";
  if (junction && f.node >= 0) {
    const Node* n = pw.world->nodes[f.node];
    if (n && !n->stub) return junctionThing(*n, pw.patches);
  }
  const Edge* e = f.edge >= 0 ? pw.world->edges[f.edge] : nullptr;
  if (!e) return std::nullopt;
  PolyProjection pr;
  projectOnPolyline(e->pl, f.x, f.z, pr);
  PolySample at;
  samplePolyline(e->pl, pr.s, at);
  return edgeThing(*e, at.x, at.y, at.z);
}

Step fixStep(Editor& ed, const Finding& f, const std::string& fix) {
  const std::string which = !fix.empty() ? fix : (!f.fixes.empty() ? f.fixes[0] : f.suggested);
  const bool allowed = !which.empty() && (std::find(f.fixes.begin(), f.fixes.end(), which) != f.fixes.end() || which == f.suggested);
  Batch b(ed);
  if (!allowed || !addFix(ed, b, f, which)) return Step();
  return b.finish("ed.step.fix", !f.road.empty() ? f.road : f.code);
}

bool fixFinding(Editor& ed, const Finding& f, const std::string& fix) {
  // (2.6 lane x: an operation nothing is left of to apply to is taken out of its patch – no step: there is nothing to undo)
  if (f.kind == "orphanOp") return (fix.empty() || fix == "dropOp") && dropOrphans(ed, {f}) > 0;
  // (second pass: a route, a lesson, an area – the editor's own step for each)
  if (contentFinding(f.kind)) {
    const std::string which = !fix.empty() ? fix : (!f.fixes.empty() ? f.fixes[0] : f.suggested);
    const bool allowed = !which.empty() && (std::find(f.fixes.begin(), f.fixes.end(), which) != f.fixes.end() || which == f.suggested);
    return allowed && contentFix(ed, f, which);
  }
  Step s = fixStep(ed, f, fix);
  if (s.ops.empty()) return false;
  // (what is selected afterwards: the road or the junction it was about, where it is still there)
  patch::Ref keep;
  const World* w = ed.world().world;
  const bool structure = std::any_of(s.ops.begin(), s.ops.end(), [](const patch::Op& o) { return o.op == "del" || o.op == "weld" || o.op == "split"; });
  if (w && !structure) {
    if (f.thing.empty() && f.edge >= 0 && w->edges[f.edge]) keep = ed.roadRef(*w->edges[f.edge]);
    else if (f.thing.empty() && f.node >= 0 && w->nodes[f.node]) keep = ed.junctionRef(*w->nodes[f.node]);
  }
  ed.others.clear();
  if (structure) ed.select(std::nullopt);
  return ed.apply(std::move(s), keep);
}

int fixAll(Editor& ed, const std::vector<const Finding*>& findings) {
  // (2.6 lane x: the orphaned operations first, by themselves – they are no step)
  std::vector<Finding> orphans;
  for (const Finding* f : findings)
    if (f && f->kind == "orphanOp") orphans.push_back(*f);
  std::vector<Finding> rest;
  std::vector<Finding> content;  // (second pass: each its own step)
  for (const Finding* f : findings) {
    if (!f || f->kind == "orphanOp") continue;
    if (!contentFinding(f->kind)) rest.push_back(*f);
    else if (f->sure && !f->fixes.empty()) content.push_back(*f);
  }
  int dropped = orphans.empty() ? 0 : dropOrphans(ed, orphans);
  for (const Finding& f : content) dropped += contentFix(ed, f, f.fixes[0]) ? 1 : 0;
  Batch b(ed);
  int n = 0;
  for (const Finding& f : rest)
    if (f.sure && !f.fixes.empty() && addFix(ed, b, f, f.fixes[0])) n++;
  if (!n) return dropped;
  Step s = b.finish("ed.step.fixAll", std::to_string(n));
  if (s.ops.empty()) return dropped;
  ed.others.clear();
  ed.select(std::nullopt);
  return (ed.apply(std::move(s)) ? n : 0) + dropped;
}

int trySuggestedAll(Editor& ed, const std::vector<const Finding*>& findings) {
  std::vector<Finding> rest;
  std::vector<Finding> content;
  for (const Finding* f : findings) {
    if (!f || f->suggested.empty()) continue;
    if (contentFinding(f->kind)) content.push_back(*f);
    else rest.push_back(*f);
  }
  int done = 0;
  for (const Finding& f : content) done += contentFix(ed, f, f.suggested) ? 1 : 0;
  Batch b(ed);
  int n = 0;
  for (const Finding& f : rest)
    if (addFix(ed, b, f, f.suggested)) n++;
  if (!n) return done;
  Step s = b.finish("ed.step.fixSuggested", std::to_string(n));
  if (s.ops.empty()) return done;
  ed.others.clear();
  ed.select(std::nullopt);
  return (ed.apply(std::move(s)) ? n : 0) + done;
}

struct FixBatch::Impl {
  Editor& ed;
  Batch batch;
  std::vector<Finding> orphans;
  std::vector<std::pair<Finding, std::string>> content;
  int addedN = 0;

  explicit Impl(Editor& e) : ed(e), batch(e) {}
};

FixBatch::FixBatch(Editor& ed) : impl_(std::make_unique<Impl>(ed)) {}
FixBatch::~FixBatch() = default;

bool FixBatch::add(const Finding& f, const std::string& fix) {
  const std::string which = !fix.empty() ? fix : (!f.fixes.empty() ? f.fixes[0] : f.suggested);
  const bool allowed = !which.empty() && (std::find(f.fixes.begin(), f.fixes.end(), which) != f.fixes.end() || which == f.suggested);
  if (!allowed) return false;
  if (f.kind == "orphanOp") {
    if (which != "dropOp") return false;
    impl_->orphans.push_back(f);
    return true;
  }
  if (contentFinding(f.kind)) {
    impl_->content.emplace_back(f, which);
    return true;
  }
  if (!addFix(impl_->ed, impl_->batch, f, which)) return false;
  impl_->addedN++;
  return true;
}

int FixBatch::apply(const std::string& label) {
  if (!impl_) return 0;
  Editor& ed = impl_->ed;
  int done = 0;
  if (!impl_->orphans.empty()) {
    done += dropOrphans(ed, impl_->orphans);
    impl_->orphans.clear();
  }
  for (const auto& [f, which] : impl_->content) done += contentFix(ed, f, which) ? 1 : 0;
  impl_->content.clear();
  const int n = impl_->addedN;
  impl_->addedN = 0;
  if (!n) return done;
  Step s = impl_->batch.finish(label, std::to_string(n));
  if (s.ops.empty()) return done;
  ed.others.clear();
  ed.select(std::nullopt);
  return (ed.apply(std::move(s)) ? n : 0) + done;
}

int FixBatch::added() const { return impl_ ? impl_->addedN : 0; }
bool FixBatch::empty() const { return !impl_ || (impl_->orphans.empty() && impl_->content.empty() && impl_->addedN == 0); }

}  // namespace fs::ed
