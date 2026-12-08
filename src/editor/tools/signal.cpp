// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/signal.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/geom.h"
#include "editor/tools/turns.h"
#include "world/worldjson.h"

namespace fs::ed {

namespace {

const double PI = 3.14159265358979323846;
/** the vehicles have had red this long when the people get green (sim/signals.h PED_CLEAR) */
const double WALK_CLEAR = 1.5;

double round1(double v) { return std::round(v * 10) / 10; }

bool letterOk(char c) { return c == 'G' || c == 'A' || c == 'R' || c == 'Y' || c == 'O'; }

/** a phase's letters written out for every group */
std::string spelled(const Phase& p, int groups) {
  std::string out;
  for (int g = 0; g < groups; g++) out += letterAt(p, g);
  return out;
}

}  // namespace

const char* phaseKindName(PhaseKind k) {
  switch (k) {
    case PhaseKind::Green: return "green";
    case PhaseKind::Amber: return "amber";
    case PhaseKind::RedAmber: return "redAmber";
    case PhaseKind::AllRed: return "allRed";
  }
  return "";
}

PhaseKind phaseKind(const std::string& letters) {
  bool green = false, amber = false, redAmber = false;
  for (char c : letters) {
    green = green || c == 'G';
    amber = amber || c == 'A';
    redAmber = redAmber || c == 'Y';
  }
  // (a change is what it ends: amber ends a green; red and amber, alone, begins one)
  if (amber) return PhaseKind::Amber;
  if (redAmber) return PhaseKind::RedAmber;
  return green ? PhaseKind::Green : PhaseKind::AllRed;
}

char letterAt(const Phase& p, int g) {
  if (p.s.empty()) return 'R';
  const char c = p.s[static_cast<size_t>(std::min(g, static_cast<int>(p.s.size()) - 1))];
  return letterOk(c) ? c : 'R';
}

std::vector<Phase> phasesOf(const Json& record) {
  std::vector<Phase> out;
  const Json& list = record.at("phases");
  if (!list.isArray()) return out;
  for (const Json& e : list.array) {
    Phase p;
    p.d = e.at("d").asNum();
    if (!(p.d == p.d) || p.d < 0) p.d = 0;
    p.s = e.at("s").asStr();
    out.push_back(std::move(p));
  }
  return out;
}

Json phasesJson(const std::vector<Phase>& phases) {
  Json list = Json::makeArray();
  for (const Phase& p : phases) {
    Json e = Json::makeObject();
    e.set("d", Json(p.d));
    e.set("s", Json(p.s));
    list.push(std::move(e));
  }
  return list;
}

int groupsOf(const Json& record) {
  int n = record.at("groups").isNumber() ? static_cast<int>(record.at("groups").number) : 0;
  for (const Phase& p : phasesOf(record)) n = std::max(n, static_cast<int>(p.s.size()));
  return std::max(n, 0);
}

ProgrammeView viewProgramme(const Json& record) {
  ProgrammeView v;
  v.phases = phasesOf(record);
  v.groups = groupsOf(record);
  v.offset = record.at("off").asNum();
  if (!(v.offset == v.offset)) v.offset = 0;
  v.ped = record.at("ped").isBool() && record.at("ped").boolean;
  for (const Phase& p : v.phases) {
    v.cycle += p.d;
    v.kinds.push_back(phaseKind(spelled(p, v.groups)));
  }
  v.rows.resize(static_cast<size_t>(v.groups));
  v.green.assign(static_cast<size_t>(v.groups), 0);
  v.walk.assign(static_cast<size_t>(v.groups), 0);
  for (int g = 0; g < v.groups; g++) {
    std::vector<Run>& row = v.rows[static_cast<size_t>(g)];
    double at = 0;
    for (const Phase& p : v.phases) {
      const char c = letterAt(p, g);
      if (p.d > 0) {
        if (!row.empty() && row.back().state == c) row.back().len += p.d;
        else row.push_back(Run{at, p.d, c});
      }
      at += p.d;
      if (c == 'G') v.green[static_cast<size_t>(g)] += p.d;
    }
    // the people across this group's road walk while it is red – each stretch of red less the moment of clearance
    // (a red that runs over the end of the cycle is one stretch)
    double walk = 0;
    std::vector<double> reds;
    for (const Run& r : row)
      if (r.state == 'R') reds.push_back(r.len);
    if (row.size() > 1 && row.front().state == 'R' && row.back().state == 'R' && reds.size() > 1) {
      reds.front() += reds.back();
      reds.pop_back();
    }
    for (double r : reds) walk += std::max(0.0, r - WALK_CLEAR);
    v.walk[static_cast<size_t>(g)] = walk;
  }
  return v;
}

bool setPhaseDuration(std::vector<Phase>& phases, size_t k, double seconds) {
  if (k >= phases.size() || !(seconds == seconds)) return false;
  const double d = round1(std::max(PHASE_MIN, std::min(PHASE_MAX, seconds)));
  if (d == phases[k].d) return false;
  phases[k].d = d;
  return true;
}

bool setPhaseLetter(std::vector<Phase>& phases, size_t k, int group, char letter, int groups) {
  if (k >= phases.size() || group < 0 || group >= groups || !letterOk(letter)) return false;
  std::string s = spelled(phases[k], groups);
  if (s[static_cast<size_t>(group)] == letter) return false;
  s[static_cast<size_t>(group)] = letter;
  phases[k].s = s;
  return true;
}

bool cyclePhaseLetter(std::vector<Phase>& phases, size_t k, int group, int groups) {
  if (k >= phases.size() || group < 0 || group >= groups) return false;
  const char now = letterAt(phases[k], group);
  const char next = now == 'G' ? 'A' : now == 'A' ? 'R' : now == 'R' ? 'Y' : 'G';
  return setPhaseLetter(phases, k, group, next, groups);
}

bool movePhase(std::vector<Phase>& phases, size_t k, int by) {
  if (k >= phases.size() || (by != -1 && by != 1)) return false;
  if ((by < 0 && k == 0) || (by > 0 && k + 1 >= phases.size())) return false;
  std::swap(phases[k], phases[by < 0 ? k - 1 : k + 1]);
  return true;
}

bool addPhase(std::vector<Phase>& phases, size_t k) {
  if (phases.empty()) {
    phases.push_back(Phase{10, "R"});
    return true;
  }
  if (k >= phases.size() || phases.size() >= 64) return false;
  phases.insert(phases.begin() + static_cast<long>(k) + 1, phases[k]);
  return true;
}

bool removePhase(std::vector<Phase>& phases, size_t k) {
  if (k >= phases.size() || phases.size() <= 1) return false;
  phases.erase(phases.begin() + static_cast<long>(k));
  return true;
}

bool setKindDuration(std::vector<Phase>& phases, PhaseKind kind, double seconds) {
  bool any = false;
  for (size_t k = 0; k < phases.size(); k++)
    if (phaseKind(phases[k].s) == kind) any = setPhaseDuration(phases, k, seconds) || any;
  return any;
}

std::optional<double> kindDuration(const std::vector<Phase>& phases, PhaseKind kind) {
  std::optional<double> d;
  for (const Phase& p : phases) {
    if (phaseKind(p.s) != kind) continue;
    if (!d) d = p.d;
    else if (*d != p.d) return std::numeric_limits<double>::quiet_NaN();
  }
  return d;
}

std::vector<ProgrammeFinding> checkProgramme(const ProgrammeView& v) {
  std::vector<ProgrammeFinding> out;
  if (v.phases.empty() || v.cycle <= 0) {
    out.push_back(ProgrammeFinding{"empty", -1, -1});
    return out;
  }
  for (size_t k = 0; k < v.phases.size(); k++)
    if (v.kinds[k] == PhaseKind::Amber && v.phases[k].d < 3) out.push_back(ProgrammeFinding{"amberShort", -1, static_cast<int>(k)});
  for (int g = 0; g < v.groups; g++) {
    if (v.green[static_cast<size_t>(g)] <= 0) out.push_back(ProgrammeFinding{"neverGreen", g, -1});
    // green must end in amber: a phase of green followed (round the cycle) by red
    for (size_t k = 0; k < v.phases.size(); k++) {
      const Phase& next = v.phases[(k + 1) % v.phases.size()];
      if (v.phases.size() > 1 && letterAt(v.phases[k], g) == 'G' && letterAt(next, g) == 'R') {
        out.push_back(ProgrammeFinding{"noAmber", g, static_cast<int>(k)});
        break;
      }
    }
  }
  return out;
}

std::optional<Thing> signalThing(const World& world, int controller) {
  const SignalControllerJson* c = controller >= 0 ? world.signals[controller] : nullptr;
  if (!c) return std::nullopt;
  Thing t;
  t.kind = "signal";
  t.x = c->x;
  t.z = c->z;
  t.ref.k = "signal";
  t.ref.n = controller;
  t.ref.at = {std::round(c->x * 100) / 100, std::round(c->z * 100) / 100};
  Json::parse(jsonText(*c), t.record);
  // its name: the roads that meet there; its height: the junction's
  std::vector<std::string> names;
  bool placed = false;
  for (const Node* n : world.nodes) {
    if (!n || n->sc != controller) continue;
    if (!placed) {
      t.y = n->y;
      placed = true;
    }
    t.ref.osm.push_back(n->osm);
    for (const Arm* a : n->arms) {
      const std::string& name = !a->edge->name.empty() ? a->edge->name : a->edge->ref;
      if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end() && names.size() < 3) names.push_back(name);
    }
  }
  // (the light of a crossing for people on foot hangs on no junction: the road it stands on)
  if (!placed) {
    for (const Edge* e : world.edges) {
      if (!e) continue;
      for (const CrossingJson& x : e->xings) {
        if (!x.sc || *x.sc != controller) continue;
        PolySample at;
        samplePolyline(e->pl, x.s, at);
        t.y = at.y;
        placed = true;
        const std::string& name = !e->name.empty() ? e->name : e->ref;
        if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end() && names.size() < 3) names.push_back(name);
      }
    }
  }
  for (const std::string& n : names) t.label += (t.label.empty() ? "" : " / ") + n;
  t.ref.name = t.label;
  return t;
}

int signalNear(const World& world, double x, double z, double within) {
  int best = -1;
  double bestD = within;
  for (const Node* n : world.nodes) {
    if (!n || n->sc < 0 || !world.signals[n->sc]) continue;
    const double d = std::hypot(n->x - x, n->z - z);
    if (d <= bestD) {
      bestD = d;
      best = n->sc;
    }
  }
  // … or of a crossing with a light of its own
  for (const Edge* e : world.edges) {
    if (!e) continue;
    for (const CrossingJson& xing : e->xings) {
      const int sc = xing.sc ? *xing.sc : -1;
      if (sc < 0 || !world.signals[sc]) continue;
      PolySample at;
      samplePolyline(e->pl, xing.s, at);
      const double d = std::hypot(at.x - x, at.z - z);
      if (d <= bestD) {
        bestD = d;
        best = sc;
      }
    }
  }
  return best;
}

std::vector<SignalArm> signalArms(const World& world, int controller) {
  std::vector<SignalArm> out;
  for (const Node* n : world.nodes) {
    if (!n || n->sc != controller) continue;
    for (const Arm* a : n->arms) {
      if (a->lamp < 0) continue;
      SignalArm s;
      s.group = a->lamp;
      s.road = !a->edge->name.empty() ? a->edge->name : a->edge->ref;
      // (x east, z south: north is −z; clockwise from north)
      double deg = std::atan2(a->dx, -a->dz) * 180 / PI;
      if (deg < 0) deg += 360;
      s.bearing = deg;
      s.node = n->id;
      s.arm = a->idx;
      // (2.4, N5: its arrow signals, each a row of its own)
      for (int t = 0; t < 3; t++) {
        if (a->turnLamp[t] < 0) continue;
        SignalArm turn = s;
        turn.group = a->turnLamp[t];
        turn.turn = t;
        out.push_back(std::move(turn));
      }
      out.push_back(std::move(s));
    }
  }
  // (a crossing's light: the road's two directions)
  if (out.empty()) {
    for (const Edge* e : world.edges) {
      if (!e) continue;
      for (const CrossingJson& xing : e->xings) {
        if (!xing.sc || *xing.sc != controller) continue;
        PolySample at;
        samplePolyline(e->pl, xing.s, at);
        for (const double way : {1.0, -1.0}) {
          SignalArm s;
          s.group = xing.g ? *xing.g : 0;
          s.road = !e->name.empty() ? e->name : e->ref;
          double deg = std::atan2(at.tx * way, -at.tz * way) * 180 / PI;
          if (deg < 0) deg += 360;
          s.bearing = deg;
          out.push_back(std::move(s));
        }
      }
    }
  }
  std::sort(out.begin(), out.end(), [](const SignalArm& a, const SignalArm& b) { return a.group != b.group ? a.group < b.group : a.bearing != b.bearing ? a.bearing < b.bearing : a.turn < b.turn; });
  return out;
}

// --- 2.4 (N5): separate arrow signals per turn -------------------------------------------------------------------

std::vector<Phase> withTurnGroup(const std::vector<Phase>& phases, int groups, int own, int into, double green) {
  std::vector<Phase> out;
  if (into < 0 || into > groups) into = groups;
  const int all = std::max(groups, into + 1);
  for (const Phase& p : phases) {
    std::string s2 = spelled(p, all);
    s2[static_cast<size_t>(into)] = 'R';
    out.push_back(Phase{p.d, s2});
  }
  if (out.empty() || own < 0 || own >= groups || own == into) return out;
  // where the approach's own green begins: its red and amber (or its green, without one) after a phase without it
  const size_t n = out.size();
  size_t at = n;
  for (const char want : {'Y', 'G'}) {
    for (size_t k = 0; k < n && at == n; k++)
      if (letterAt(out[k], own) == want && letterAt(out[(k + n - 1) % n], own) != want && letterAt(out[(k + n - 1) % n], own) != 'Y') at = k;
    if (at != n) break;
  }
  if (at == n) at = 0;
  // everybody else as in the phase before – at a junction of the map's build, red for all – the new group through its sequence
  std::string before = out[(at + n - 1) % n].s;
  for (int g = 0; g < all; g++) {
    char& c = before[static_cast<size_t>(g)];
    // (nobody else may have green beside it: what had is red, what was going to is too)
    if (c != 'O') c = 'R';
  }
  const auto phase = [&](double d, char mine) {
    Phase p{d, before};
    p.s[static_cast<size_t>(into)] = mine;
    return p;
  };
  const std::vector<Phase> block = {phase(1, 'Y'), phase(round1(std::max(PHASE_MIN, green)), 'G'), phase(3, 'A'), phase(2, 'R')};
  out.insert(out.begin() + static_cast<std::ptrdiff_t>(at), block.begin(), block.end());
  return out;
}

std::vector<Phase> withoutGroup(const std::vector<Phase>& phases, int groups, int g) {
  std::vector<Phase> out;
  if (g < 0 || g >= groups) {
    for (const Phase& p : phases) out.push_back(Phase{p.d, spelled(p, groups)});
    return out;
  }
  const bool last = g == groups - 1;
  for (const Phase& p : phases) {
    std::string s2 = spelled(p, groups);
    if (last) s2.erase(static_cast<size_t>(g), 1);
    else s2[static_cast<size_t>(g)] = 'R';
    out.push_back(Phase{p.d, s2});
  }
  // (red for all after red for all: the time of the arrow – left out)
  const auto allRed = [](const std::string& s2) { return s2.find_first_not_of("R") == std::string::npos; };
  std::vector<Phase> joined;
  for (const Phase& p : out) {
    if (!joined.empty() && allRed(p.s) && allRed(joined.back().s)) continue;
    joined.push_back(p);
  }
  // (… also round the end of the cycle)
  while (joined.size() > 1 && allRed(joined.back().s) && allRed(joined.front().s)) joined.pop_back();
  return joined;
}

int freeGroup(const World& world, int controller, const std::vector<Phase>& phases, int groups) {
  std::vector<char> used(static_cast<size_t>(std::max(groups, 0)), 0);
  const auto use = [&](int g) {
    if (g >= 0 && g < groups) used[static_cast<size_t>(g)] = 1;
  };
  for (const Node* n : world.nodes) {
    if (!n || n->sc != controller) continue;
    for (const Arm* a : n->arms) {
      use(a->lamp);
      for (int t = 0; t < 4; t++) use(a->turnLamp[t]);
    }
  }
  for (const Edge* e : world.edges) {
    if (!e) continue;
    for (const CrossingJson& x : e->xings)
      if (x.sc && *x.sc == controller) use(x.g.value_or(0));
  }
  for (int g = 0; g < groups; g++) {
    if (used[static_cast<size_t>(g)]) continue;
    bool red = true;
    for (const Phase& p : phases) red = red && letterAt(p, g) == 'R';
    if (red) return g;
  }
  return groups;
}

int turnsWithSignal(const World& world, const Arm& arm) {
  const Node* n = arm.node;
  if (!n || n->stub || n->sc < 0 || arm.lamp < 0 || !arm.isApproach || n->arms.size() < 3) return 0;
  return armWays(world, *n, arm) & (TURN_BIT_STRAIGHT | TURN_BIT_LEFT | TURN_BIT_RIGHT);
}

}  // namespace fs::ed
