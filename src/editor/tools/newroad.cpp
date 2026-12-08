// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/newroad.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "core/geom.h"
#include "core/js.h"
#include "worldgen/tunnel.h"

namespace fs::ed {

namespace {
double r2(double v) { return std::round(v * 100) / 100; }
}  // namespace

const std::vector<std::string>& crossingModes() {
  static const auto* list = new std::vector<std::string>{"join", "over", "under"};
  return *list;
}

Json motorwayRecord(int lanes) {
  lanes = std::max(2, std::min(4, lanes));
  Json v = Json::makeObject();
  // (the map's A 44: two lanes of 3.75 m, hard strips of 1.5 m – w 10.5 –, no limit, EF_DUAL | EF_MARKED | EF_EDGE_LINES)
  v.set("c", Json(static_cast<int>(MOTORWAY)));
  v.set("n", Json(std::string()));
  v.set("lf", Json(lanes));
  v.set("lb", Json(0));
  v.set("lw", Json(3.75));
  v.set("mg", Json(1.5));
  v.set("w", Json(r2(3.75 * lanes + 2 * 1.5)));
  v.set("mf", Json(0));
  v.set("mb", Json(0));
  v.set("z", Json(0));
  v.set("s", Json(static_cast<int>(SURF_ASPHALT)));
  v.set("sl", Json(0));
  v.set("sr", Json(0));
  v.set("f", Json(static_cast<int>(EF_DUAL | EF_MARKED | EF_EDGE_LINES)));
  return v;
}

Json slipRoadRecord() {
  Json v = Json::makeObject();
  // (the map's slip roads: one lane of 3.75 m, hard strips of 0.75 m – w 5.25 –, 80 km/h, EF_LINK | EF_MARKED | EF_EDGE_LINES)
  v.set("c", Json(static_cast<int>(MOTORWAY_LINK)));
  v.set("n", Json(std::string()));
  v.set("lf", Json(1));
  v.set("lb", Json(0));
  v.set("lw", Json(3.75));
  v.set("mg", Json(0.75));
  v.set("w", Json(5.25));
  v.set("mf", Json(80));
  v.set("mb", Json(80));
  v.set("z", Json(0));
  v.set("s", Json(static_cast<int>(SURF_ASPHALT)));
  v.set("sl", Json(0));
  v.set("sr", Json(0));
  v.set("f", Json(static_cast<int>(EF_LINK | EF_MARKED | EF_EDGE_LINES)));
  return v;
}

double carriagewayOffset(int lanes) {
  lanes = std::max(2, std::min(4, lanes));
  return (3.75 * lanes + 2 * 1.5) / 2 + 2.0;
}

std::vector<double> offsetLine(const std::vector<double>& xz, double d) {
  const size_t n = xz.size() / 2;
  std::vector<double> out;
  out.reserve(xz.size());
  for (size_t i = 0; i < n; i++) {
    // the direction there: of the pieces before and after it (at a corner their mean – the mitre, not longer than 3×)
    double tx = 0, tz = 0;
    double ux = 0, uz = 0, vx = 0, vz = 0;
    if (i > 0) {
      ux = xz[i * 2] - xz[i * 2 - 2];
      uz = xz[i * 2 + 1] - xz[i * 2 - 1];
      const double l = std::hypot(ux, uz);
      if (l > 1e-9) {
        ux /= l;
        uz /= l;
      }
    }
    if (i + 1 < n) {
      vx = xz[i * 2 + 2] - xz[i * 2];
      vz = xz[i * 2 + 3] - xz[i * 2 + 1];
      const double l = std::hypot(vx, vz);
      if (l > 1e-9) {
        vx /= l;
        vz /= l;
      }
    }
    tx = ux + vx;
    tz = uz + vz;
    double l = std::hypot(tx, tz);
    if (l < 1e-9) {
      tx = i + 1 < n ? vx : ux;
      tz = i + 1 < n ? vz : uz;
      l = 1;
    }
    tx /= l;
    tz /= l;
    // (the left of a direction (tx, tz) is (tz, -tx): as the roads' sides – core/geom.h PolyProjection)
    const double cosHalf = (i > 0 && i + 1 < n) ? std::max(1.0 / 3, tx * vx + tz * vz) : 1;
    out.push_back(xz[i * 2] + tz * d / cosHalf);
    out.push_back(xz[i * 2 + 1] - tx * d / cosHalf);
  }
  return out;
}

std::vector<double> reversedLine(const std::vector<double>& xz) {
  std::vector<double> out;
  out.reserve(xz.size());
  for (size_t i = xz.size() / 2; i-- > 0;) {
    out.push_back(xz[i * 2]);
    out.push_back(xz[i * 2 + 1]);
  }
  return out;
}

std::vector<double> denseLine(const std::vector<double>& xz, double step) {
  std::vector<double> out;
  const size_t n = xz.size() / 2;
  for (size_t i = 0; i < n; i++) {
    if (i > 0) {
      const double ax = xz[i * 2 - 2], az = xz[i * 2 - 1], bx = xz[i * 2], bz = xz[i * 2 + 1];
      const double l = std::hypot(bx - ax, bz - az);
      const int k = static_cast<int>(std::ceil(l / step));
      for (int j = 1; j < k; j++) {
        out.push_back(r2(ax + (bx - ax) * j / k));
        out.push_back(r2(az + (bz - az) * j / k));
      }
    }
    out.push_back(xz[i * 2]);
    out.push_back(xz[i * 2 + 1]);
  }
  return out;
}

std::vector<double> denseLine3(const std::vector<double>& pts, double step) {
  std::vector<double> out;
  const size_t n = pts.size() / 3;
  for (size_t i = 0; i < n; i++) {
    if (i > 0) {
      const double* a = &pts[i * 3 - 3];
      const double* b = &pts[i * 3];
      const double l = std::hypot(b[0] - a[0], b[2] - a[2]);
      const int k = static_cast<int>(std::ceil(l / step));
      for (int j = 1; j < k; j++) {
        const double t = static_cast<double>(j) / k;
        out.insert(out.end(), {r2(a[0] + (b[0] - a[0]) * t), a[1] + (b[1] - a[1]) * t, r2(a[2] + (b[2] - a[2]) * t)});
      }
    }
    out.insert(out.end(), {pts[i * 3], pts[i * 3 + 1], pts[i * 3 + 2]});
  }
  return out;
}

std::vector<Crossed> crossingsAlong(const World& w, const Edge& e) {
  std::vector<Crossed> out;
  const std::vector<double>& p = e.pl.pts;
  std::set<int64_t> seen;
  for (size_t i = 0; i + 1 < p.size() / 3; i++) {
    const double ax = p[i * 3], az = p[i * 3 + 2], bx = p[i * 3 + 3], bz = p[i * 3 + 5];
    w.segmentsInBox(std::min(ax, bx) - 1, std::min(az, bz) - 1, std::max(ax, bx) + 1, std::max(az, bz) + 1, [&](Edge& o, int k) {
      if (&o == &e || o.a == e.a || o.a == e.b || o.b == e.a || o.b == e.b) return;
      if (!seen.insert(static_cast<int64_t>(o.id) * 4096 * 4096 + static_cast<int64_t>(i) * 4096 + k).second) return;
      const std::vector<double>& q = o.pl.pts;
      if (static_cast<size_t>(k) * 3 + 5 >= q.size()) return;
      const double cx = q[k * 3], cz = q[k * 3 + 2], dx = q[k * 3 + 3], dz = q[k * 3 + 5];
      const double rx = bx - ax, rz = bz - az, sx = dx - cx, sz = dz - cz;
      const double den = rx * sz - rz * sx;
      if (std::abs(den) < 1e-9) return;
      const double t = ((cx - ax) * sz - (cz - az) * sx) / den;
      const double u = ((cx - ax) * rz - (cz - az) * rx) / den;
      if (t < 0 || t > 1 || u < 0 || u > 1) return;
      Crossed c;
      c.along = e.pl.cum[i] + t * (e.pl.cum[i + 1] - e.pl.cum[i]);
      c.own = p[i * 3 + 1] + t * (p[i * 3 + 4] - p[i * 3 + 1]);
      c.y = q[k * 3 + 1] + u * (q[k * 3 + 4] - q[k * 3 + 1]);
      const double rl = std::hypot(rx, rz), sl = std::hypot(sx, sz);
      const double sine = rl > 1e-9 && sl > 1e-9 ? std::abs(den) / (rl * sl) : 1;
      c.half = (o.width / 2 + std::max(o.swL, o.swR)) / std::max(0.3, sine);
      c.tier = o.tier;
      c.layer = o.layer;
      out.push_back(c);
    });
  }
  std::sort(out.begin(), out.end(), [](const Crossed& a, const Crossed& b) { return a.along < b.along; });
  return out;
}

double headroomFor(double tier) { return tier >= 2 ? 5.4 : 3.6; }

double rampGrade(int cls) {
  // (motorways and their slip roads 4 %, main roads 6 %, the rest 8 %)
  if (cls <= TRUNK_LINK) return 0.04;
  if (cls <= SECONDARY_LINK) return 0.06;
  return 0.08;
}

double heightAlong(const std::vector<double>& at, const std::vector<double>& h, double s) {
  if (at.empty()) return 0;
  if (s <= at.front()) return h.front();
  for (size_t i = 0; i + 1 < at.size(); i++)
    if (s <= at[i + 1]) {
      const double d = at[i + 1] - at[i];
      return d > 1e-9 ? h[i] + (h[i + 1] - h[i]) * (s - at[i]) / d : h[i];
    }
  return h.back();
}

std::vector<double> gradeSeparated(const std::vector<double>& at, const std::vector<double>& base, const std::vector<Crossed>& crossed, bool over, double grade) {
  std::vector<double> h = base;
  for (const Crossed& c : crossed) {
    // the deck over (the road under) the crossed road's footprint, a few metres beyond it
    const double flat = c.half + 3;
    const double target = over ? c.y + headroomFor(c.tier) : c.y - (gen::TUNNEL_CLEAR + 0.8);
    for (size_t i = 0; i < at.size(); i++) {
      const double d = std::max(0.0, std::abs(at[i] - c.along) - flat);
      h[i] = over ? std::max(h[i], target - grade * d) : std::min(h[i], target + grade * d);
    }
  }
  return h;
}

std::vector<Stretch> structureStretches(const std::vector<double>& at, const std::vector<double>& heights, const std::vector<double>& ground, const std::vector<Crossed>& crossed, bool over) {
  std::vector<Stretch> out;
  if (at.size() < 2) return out;
  const double len = at.back();
  const auto clear = [&](size_t i) {
    const double g = std::isnan(ground[i]) ? heights[i] : ground[i];
    return over ? heights[i] - g > 1.0 : g - heights[i] >= gen::TUNNEL_CLEAR + gen::TUNNEL_COVER;
  };
  for (const Crossed& c : crossed) {
    double from = c.along - c.half - 2, to = c.along + c.half + 2;
    // as far as it stands clear (lies deep enough) either way
    size_t k = 0;
    while (k + 1 < at.size() && at[k + 1] <= c.along) k++;
    for (size_t i = k + 1; i-- > 0;) {
      if (at[i] > from) continue;
      if (!clear(i)) break;
      from = at[i];
    }
    for (size_t i = k; i < at.size(); i++) {
      if (at[i] < to) continue;
      if (!clear(i)) break;
      to = at[i];
    }
    from = std::max(from, 3.0);
    to = std::min(to, len - 3.0);
    if (to - from < 3) continue;
    // (overlapping ones are one)
    if (!out.empty() && from <= out.back().to + 3) out.back().to = std::max(out.back().to, to);
    else out.push_back({from, to, over ? static_cast<int>(EF_BRIDGE) : static_cast<int>(EF_TUNNEL)});
  }
  return out;
}

// --- the signs of a junction -----------------------------------------------------------------------------------------

SignPost postBeside(const World& w, const Edge& road, double s, int dir, const std::vector<std::string>& codes, int side, double extraOut) {
  s = std::max(0.5, std::min(road.len - 0.5, s));
  PolySample tmp;
  samplePolyline(road.pl, s, tmp);
  const bool urban = (road.flags & EF_URBAN) != 0;
  // lateral offset relative to the road's course: the driver's right is -dir
  const int lat = -dir * side;
  const double sw = lat > 0 ? road.swL : road.swR;
  const bool bridge = (road.flags & EF_BRIDGE) != 0;
  const double out = road.width / 2 + (sw > 0 ? std::min(0.55, sw * 0.4) : bridge ? 0.1 : 1.0) + extraOut;
  const double x = tmp.x + tmp.tz * out * lat;
  const double z = tmp.z - tmp.tx * out * lat;
  const double h = w.edgeY(road, s, x, z) + (sw > 0 ? KERB_H : bridge ? 0 : -0.15);
  // plates face the oncoming driver: facing vector = -travel direction
  const double fx = -tmp.tx * dir;
  const double fz = -tmp.tz * dir;
  const double yaw = std::atan2(-fx, -fz);
  SignPost sp;
  sp.x = jsRound(x * 100) / 100;
  sp.y = jsRound(h * 100) / 100;
  sp.z = jsRound(z * 100) / 100;
  sp.yaw = jsRound(yaw * 1000) / 1000;
  sp.s = codes;
  sp.h = urban ? 2.1 : 1.7;
  if (road.cls <= TRUNK_LINK) sp.big = 1;
  return sp;
}

std::vector<SignPost> junctionPosts(const World& w, const Node& node, const std::function<bool(const Edge&)>& mine, const std::function<bool(double x, double z, double yaw, const std::string& code)>& has) {
  std::vector<SignPost> posts;
  /**
   * Put a post beside `edge` at station `s` for traffic moving in direction `dir` (+1 = a→b) – signs.ts `post`:
   * merged with one at (almost) the same spot facing the same way (a town sign stands alone).  `role`: a sign of who
   * gives way to whom (put up on any road), else only on the roads `mine` says.
   */
  const auto post = [&](const Edge& edge, double s, int dir, std::vector<std::string> codes, int side, double extraOut, bool role) {
    if (codes.empty() || (!role && !mine(edge))) return;
    SignPost sp = postBeside(w, edge, s, dir, codes, side, extraOut);
    if (has) {
      std::vector<std::string> left;
      for (const std::string& c : codes)
        if (!has(sp.x, sp.z, sp.yaw, c)) left.push_back(c);
      if (left.empty()) return;
      sp.s = left;
      codes = left;
    }
    for (SignPost& p : posts) {
      if (std::abs(p.x - sp.x) < 2.2 && std::abs(p.z - sp.z) < 2.2 && std::abs(std::atan2(std::sin(p.yaw - sp.yaw), std::cos(p.yaw - sp.yaw))) < 0.5) {
        bool town = false;
        for (const std::string& c : p.s) town = town || c.rfind("310:", 0) == 0 || c.rfind("311:", 0) == 0;
        if (town) continue;
        for (const std::string& c : codes)
          if (std::find(p.s.begin(), p.s.end(), c) == p.s.end() && p.s.size() < 4) p.s.push_back(c);
        return;
      }
    }
    posts.push_back(std::move(sp));
  };
  /** station and travel direction for traffic approaching `arm.node` at distance d; the same for traffic leaving it */
  const auto approach = [](const Arm& arm, double d) { return arm.out ? std::pair<double, int>{d, -1} : std::pair<double, int>{arm.edge->len - d, 1}; };
  const auto depart = [](const Arm& arm, double d) { return arm.out ? std::pair<double, int>{d, 1} : std::pair<double, int>{arm.edge->len - d, -1}; };
  const auto limitOf = [](const Arm& arm, bool leaving) {
    const Edge& e = *arm.edge;
    // leaving on an out-arm = travelling a→b
    const bool forward = arm.out == leaving;
    return forward ? e.maxF : e.maxB;
  };
  const std::vector<Arm*>& arms = node.arms;

  // --- junctionSigns ---
  if (arms.size() >= 3) {
    bool anyYield = false;
    for (const Arm* a : arms) anyYield = anyYield || (a->isApproach && (a->role == ROLE_YIELD || a->role == ROLE_STOP));
    for (const Arm* armP : arms) {
      const Arm& arm = *armP;
      const Edge& e = *arm.edge;
      if (arm.isApproach) {
        const auto [s, dir] = approach(arm, arm.stopS + 1.2);
        if (arm.role == ROLE_STOP) {
          post(e, s, dir, {"206"}, 1, 0, true);
        } else if (arm.role == ROLE_YIELD) {
          if (node.ctrl == CTRL_ROUNDABOUT) post(e, s, dir, {"205", "215"}, 1, 0, true);
          else if (node.ctrl == CTRL_MERGE && e.cls <= TRUNK_LINK) {
            /* acceleration lanes carry no sign (§ 18 (3) StVO) */
          } else post(e, s, dir, {"205"}, 1, 0, true);
        } else if (arm.role == ROLE_PRIORITY && anyYield && node.ctrl != CTRL_ROUNDABOUT && node.ctrl != CTRL_MERGE) {
          // only where a signed side road joins; driveways and tracks need nothing
          const double d = std::min(e.len * 0.5, arm.cut + ((e.flags & EF_URBAN) ? 22 : 60));
          const auto [s2, dir2] = approach(arm, d);
          post(e, s2, dir2, {e.tier >= 3 ? "306" : "301"}, 1, 0, true);
        }
      }
      if (arm.isExit) {
        // signs greeting traffic that turns into this road
        const auto [s, dir] = depart(arm, arm.cut + 5);
        std::vector<const Arm*> others;
        for (const Arm* a : arms)
          if (a != armP && a->isApproach) others.push_back(a);
        bool fromPublic = false;
        for (const Arm* a : others) fromPublic = fromPublic || (a->edge->tier >= 2 && a->edge->access == ACCESS_YES);
        const auto anyOther = [&](const std::function<bool(const Edge&)>& f) {
          for (const Arm* a : others)
            if (f(*a->edge)) return true;
          return false;
        };
        std::vector<std::string> codes;
        if (e.zone == 7 && anyOther([](const Edge& o) { return o.zone != 7; })) codes.push_back("325.1");
        else if (e.zone == 30 && anyOther([](const Edge& o) { return o.zone != 30 && o.tier >= 2; })) codes.push_back("274.1");
        else if (e.zone == 20 && anyOther([](const Edge& o) { return o.zone != 20 && o.tier >= 2; })) codes.push_back("274.1-20");
        if (fromPublic && e.cls != SERVICE) {
          if (e.access == ACCESS_DESTINATION) codes.insert(codes.end(), {"250", "1020-30"});
          else if (e.access == ACCESS_AGRICULTURAL) codes.insert(codes.end(), {"260", "1026-38"});
          else if (e.access == ACCESS_PRIVATE && e.tier >= 1) codes.push_back("250");
        }
        if ((e.flags & EF_BICYCLE_ROAD) && anyOther([](const Edge& o) { return !(o.flags & EF_BICYCLE_ROAD); })) codes.push_back("244.1");
        if (e.cls == MOTORWAY_LINK && anyOther([](const Edge& o) { return o.cls > TRUNK_LINK; }) && arm.isExit && !arm.isApproach) {
          // only on-ramps (links that lead to the motorway)
          const Node& far = *(arm.out ? e.b : e.a);
          bool toMotorway = false, allLinks = true;
          for (const Arm* a : far.arms) {
            toMotorway = toMotorway || a->edge->cls == MOTORWAY;
            allLinks = allLinks && a->edge->cls <= MOTORWAY_LINK;
          }
          if (toMotorway || allLinks) codes.push_back("330.1");
        }
        // cul-de-sac
        const Node& far = *(arm.out ? e.b : e.a);
        if (far.arms.size() == 1 && far.ctrl != CTRL_MAP_END && e.len > 45 && e.tier >= 2 && e.access == ACCESS_YES) codes.push_back("357");
        if (!codes.empty()) post(e, s, dir, codes, 1, 0, false);
      }
      if (arm.isApproach) {
        // leaving a zone / traffic-calmed area towards the junction
        bool toOther7 = false, toOther30 = false, toOther20 = false;
        for (const Arm* a : arms) {
          if (a == armP || !a->isExit) continue;
          toOther7 = toOther7 || a->edge->zone != 7;
          toOther30 = toOther30 || (a->edge->zone != 30 && a->edge->tier >= 2);
          toOther20 = toOther20 || (a->edge->zone != 20 && a->edge->tier >= 2);
        }
        const auto [s, dir] = approach(arm, arm.cut + 3.5);
        if (e.zone == 7 && toOther7) post(e, s, dir, {"325.2"}, 1, 0.3, false);
        else if (e.zone == 30 && toOther30) post(e, s, dir, {"274.2"}, 1, 0.3, false);
        else if (e.zone == 20 && toOther20) post(e, s, dir, {"274.2-20"}, 1, 0.3, false);
      }
      // one-way streets: no entry at the far end
      if (!arm.isExit && arm.isApproach && e.tier >= 1 && !(e.flags & (EF_ROUNDABOUT | EF_LINK)) && e.cls > TRUNK_LINK && !(e.flags & EF_DUAL)) {
        const auto [s, dir] = depart(arm, arm.cut + 1.5);
        post(e, s, dir, {"267"}, 1, 0, false);
        post(e, s, dir, {"267"}, -1, 0, false);
      }
    }
  }

  // --- limitSigns: speed-limit signs after junctions and where the limit changes along a road ---
  for (const Arm* armP : arms) {
    const Arm& arm = *armP;
    if (!arm.isExit) continue;
    const Edge& e = *arm.edge;
    if (e.tier < 2 || e.zone > 0 || (e.flags & EF_ROUNDABOUT)) continue;
    const double limit = limitOf(arm, true);
    const bool urban = (e.flags & EF_URBAN) != 0;
    const bool motorway = e.cls == MOTORWAY;
    const double implicit = motorway ? 0 : urban ? 50 : 100;
    // the road we continue from: the most opposite approach arm
    const Arm* prev = nullptr;
    double bestAlign = -0.3;
    for (const Arm* a : arms) {
      if (a == armP || !a->isApproach) continue;
      const double align = -(a->dx * arm.dx + a->dz * arm.dz);
      if (align > bestAlign) {
        bestAlign = align;
        prev = a;
      }
    }
    const double prevLimit = prev ? limitOf(*prev, false) : implicit;
    const int prevZone = prev ? prev->edge->zone : 0;
    const auto [s, dir] = depart(arm, arm.cut + (motorway ? 40 : 14));
    const bool explicitLimit = limit != implicit;
    const std::string limitCode = "274-" + jsNumberText(limit);
    if (arms.size() >= 3) {
      // limits end at junctions unless repeated
      if (explicitLimit && limit > 0 && e.len > 60) post(e, s, dir, {limitCode}, 1, 0, false);
    } else if (limit != prevLimit || prevZone > 0) {
      if (explicitLimit && limit > 0) {
        post(e, s, dir, {limitCode}, 1, 0, false);
      } else if (!explicitLimit && prev && prevZone == 0) {
        const bool prevUrban = (prev->edge->flags & EF_URBAN) != 0;
        // a town sign already announces 50/100 at the boundary
        if (prevUrban == urban) post(e, s, dir, {urban && limit == 50 && prevLimit < 50 ? "274-50" : "282"}, 1, 0, false);
      }
    }
  }
  return posts;
}

}  // namespace fs::ed
