// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/turns.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "core/js.h"
#include "world/lanes.h"

namespace fs::ed {

namespace {

std::vector<std::string> entries(const std::string& spec) {
  std::vector<std::string> out;
  size_t from = 0;
  while (true) {
    const size_t bar = spec.find('|', from);
    out.push_back(spec.substr(from, bar == std::string::npos ? std::string::npos : bar - from));
    if (bar == std::string::npos) break;
    from = bar + 1;
  }
  return out;
}

/** the bits of one entry, as the lane graph reads it (world/lanes.cpp parseTurns) – but "none" and nothing: 0 */
int bitsOf(const std::string& p) {
  if (p.empty() || p == "none") return 0;
  const auto has = [&](const char* word) { return p.find(word) != std::string::npos; };
  int m = 0;
  if (has("through") || has("merge")) m |= TURN_BIT_STRAIGHT;
  if (has("left") && !has("merge")) m |= TURN_BIT_LEFT;
  if (has("right") && !has("merge")) m |= TURN_BIT_RIGHT;
  if (has("reverse")) m |= TURN_BIT_LEFT;
  return m;
}

/** the turn from arm `a` into arm `b`, as the lane graph names it */
int turnOf(const Arm& a, const Arm& b) {
  const double inAng = angleOf(-a.dx, -a.dz);
  const double d = wrapAngle(angleOf(b.dx, b.dz) - inAng);
  const double ad = std::fabs(d);
  return ad <= 0.62 ? TURN_STRAIGHT : ad > 2.8 ? TURN_UTURN : d > 0 ? TURN_LEFT : TURN_RIGHT;
}

double edgeMax(const Edge& e) { return std::max(e.maxF, e.maxB); }

}  // namespace

std::vector<int> laneTurns(const std::string& spec, int lanes) {
  std::vector<int> out(static_cast<size_t>(std::max(0, lanes)), 0);
  if (spec.empty() || lanes <= 0) return out;
  const std::vector<std::string> parts = entries(spec);
  if (static_cast<int>(parts.size()) != lanes) return out;
  for (int i = 0; i < lanes; i++) out[static_cast<size_t>(i)] = bitsOf(parts[static_cast<size_t>(i)]);
  return out;
}

std::string turnWords(int bits) {
  std::string out;
  const auto add = [&](const char* w) { out += (out.empty() ? "" : ";") + std::string(w); };
  if (bits & TURN_BIT_LEFT) add("left");
  if (bits & TURN_BIT_STRAIGHT) add("through");
  if (bits & TURN_BIT_RIGHT) add("right");
  return out.empty() ? "none" : out;
}

std::string withLaneTurns(const std::string& spec, int lanes, int lane, int bits) {
  if (lanes <= 0 || lane < 0 || lane >= lanes) return spec;
  std::vector<std::string> parts = entries(spec);
  if (spec.empty() || static_cast<int>(parts.size()) != lanes) parts.assign(static_cast<size_t>(lanes), "none");
  // (an entry whose arrows are the same as the ones wanted keeps its words – "slight_left" stays)
  if (bitsOf(parts[static_cast<size_t>(lane)]) != bits || bits == 0) parts[static_cast<size_t>(lane)] = turnWords(bits);
  bool any = false;
  for (const std::string& p : parts) any = any || bitsOf(p) != 0;
  if (!any) return "";
  std::string out;
  for (size_t i = 0; i < parts.size(); i++) out += (i ? "|" : "") + parts[i];
  return out;
}

std::string usualTurns(int lanes, int ways) {
  if (lanes <= 0 || ways == 0) return "";
  std::vector<int> bits(static_cast<size_t>(lanes), ways & TURN_BIT_STRAIGHT);
  if (lanes == 1) bits[0] = ways;
  else {
    // (three lanes or more: the left one only left)
    if (lanes >= 3 && (ways & TURN_BIT_LEFT)) bits[0] = TURN_BIT_LEFT;
    else bits[0] |= ways & TURN_BIT_LEFT;
    bits[static_cast<size_t>(lanes - 1)] |= ways & TURN_BIT_RIGHT;
    // (no way straight on: the lanes between go where the outer ones do)
    for (int i = 1; i + 1 < lanes; i++)
      if (!bits[static_cast<size_t>(i)]) bits[static_cast<size_t>(i)] = ways & (TURN_BIT_LEFT | TURN_BIT_RIGHT);
    if (!bits[0]) bits[0] = ways;
    if (!bits[static_cast<size_t>(lanes - 1)]) bits[static_cast<size_t>(lanes - 1)] = ways;
  }
  std::string out;
  for (int i = 0; i < lanes; i++) out += (i ? "|" : "") + turnWords(bits[static_cast<size_t>(i)]);
  return out;
}

ArmLanes armLanes(const Arm& arm) {
  ArmLanes l;
  // (who comes on an arm whose road leaves the junction drives it b → a)
  l.key = arm.out ? "tb" : "tf";
  l.lanes = arm.out ? arm.edge->lanesB : arm.edge->lanesF;
  l.spec = arm.out ? arm.edge->turnB : arm.edge->turnF;
  return l;
}

int armWays(const World& w, const Node& n, const Arm& from) {
  int ways = 0;
  for (const Arm* to : n.arms) {
    if (to == &from || !to->isExit) continue;
    if (w.isBanned(from.edge->id, n.id, to->edge->id)) continue;
    const int t = turnOf(from, *to);
    ways |= t == TURN_STRAIGHT ? TURN_BIT_STRAIGHT : t == TURN_RIGHT ? TURN_BIT_RIGHT : TURN_BIT_LEFT;
  }
  return ways;
}

const std::vector<std::string>& controlKinds() {
  static const std::vector<std::string> list = {"signs", "rbl", "lights", "roundabout"};
  return list;
}

std::string controlOf(const Node& n) {
  if (n.ctrl == CTRL_SIGNALS || n.dark || (n.sc >= 0 && n.ctrl != CTRL_SIGNS && n.ctrl != CTRL_RBL)) return n.sc >= 0 ? "lights" : "";
  if (n.ctrl == CTRL_RBL) return "rbl";
  if (n.ctrl == CTRL_SIGNS) return "signs";
  if (n.ctrl == CTRL_ROUNDABOUT) return "roundabout";
  return "";
}

std::vector<int> priorityRoles(const Node& n) {
  std::vector<int> roles(n.arms.size(), ROLE_NONE);
  double maxTier = -1e9;
  for (const Arm* a : n.arms) maxTier = std::max(maxTier, a->edge->tier);
  const double pubTier = std::min(2.0, maxTier);
  std::vector<const Arm*> pub;
  for (const Arm* a : n.arms)
    if (a->edge->tier >= pubTier) pub.push_back(a);
  const Arm* p = pub.size() > 0 ? pub[0] : nullptr;
  const Arm* q = pub.size() > 1 ? pub[1] : nullptr;
  double best = -1e300;
  for (size_t i = 0; i < pub.size(); i++)
    for (size_t j = i + 1; j < pub.size(); j++) {
      const Arm* a = pub[i];
      const Arm* b = pub[j];
      double score = (a->edge->tier + b->edge->tier) * 1.0 - std::cos(a->ang - b->ang) * 2.5;
      if (!a->edge->name.empty() && a->edge->name == b->edge->name) score += 1.5;
      if (!a->edge->ref.empty() && a->edge->ref == b->edge->ref) score += 1.5;
      if (!((a->isApproach && b->isExit) || (b->isApproach && a->isExit))) score -= 3;
      if (score > best) {
        best = score;
        p = a;
        q = b;
      }
    }
  for (size_t i = 0; i < n.arms.size(); i++) {
    const Arm* a = n.arms[i];
    if (!a->isApproach) continue;
    roles[i] = a == p || a == q ? ROLE_PRIORITY : ROLE_YIELD;
  }
  return roles;
}

std::vector<int> lightGroups(const Node& n) {
  std::vector<int> g(n.arms.size(), -1);
  const Arm* ref = nullptr;
  for (const Arm* a : n.arms)
    if (a->isApproach && (!ref || a->edge->tier > ref->edge->tier)) ref = a;
  if (!ref) return g;
  for (size_t i = 0; i < n.arms.size(); i++) {
    const Arm* a = n.arms[i];
    if (!a->isApproach) continue;
    g[i] = std::abs(std::sin(a->ang - ref->ang)) < 0.64 ? 0 : 1;
  }
  return g;
}

Json defaultController(const Node& n, const std::vector<int>& groups) {
  bool cross = false, mainFast = false;
  for (size_t i = 0; i < n.arms.size() && i < groups.size(); i++) {
    if (groups[i] == 1) cross = true;
    if (groups[i] == 0 && edgeMax(*n.arms[i]->edge) >= 70) mainFast = true;
  }
  const double amber = mainFast ? 4 : 3;
  const auto phase = [](double d, const char* s) {
    Json p = Json::makeObject();
    p.set("d", Json(d));
    p.set("s", Json(std::string(s)));
    return p;
  };
  Json phases = Json::makeArray();
  if (cross) {
    for (const Json& p : {phase(28, "GR"), phase(amber, "AR"), phase(1, "RR"), phase(1, "RY"), phase(18, "RG"), phase(3, "RA"), phase(1, "RR"), phase(1, "YR")}) phases.push(p);
  } else {
    for (const Json& p : {phase(42, "G"), phase(amber, "A"), phase(12, "R"), phase(1, "Y")}) phases.push(p);
  }
  Json c = Json::makeObject();
  c.set("x", Json(std::round(n.x * 10) / 10));
  c.set("z", Json(std::round(n.z * 10) / 10));
  c.set("groups", Json(cross ? 2 : 1));
  c.set("phases", std::move(phases));
  c.set("off", Json(std::round(hash01(std::round(n.x * 7 + n.z * 13)) * 50)));
  return c;
}

}  // namespace fs::ed
