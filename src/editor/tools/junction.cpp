// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/junction.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "editor/editor.h"
#include "world/narrowing.h"
#include "world/roadfeatures.h"
#include "world/worldjson.h"

namespace fs::ed {

namespace {

double cm2(double v) { return std::round(v * 100) / 100; }

Json parsed(const std::string& text) {
  Json j;
  Json::parse(text, j);
  return j;
}

/** the plates of the priority family: what a post at an arm says of who gives way */
bool priorityPlate(const std::string& plate) {
  const std::string base = plate.substr(0, plate.find(':'));
  return base == "205" || base == "206" || base == "301" || base == "306";
}

}  // namespace

Thing junctionThing(const Node& n, const patch::PatchSet* patches) {
  Thing t;
  t.kind = "node";
  t.x = n.x;
  t.y = n.y;
  t.z = n.z;
  t.ref.k = "node";
  t.ref.n = n.id;
  if (n.osm) t.ref.osm = {n.osm};
  t.ref.at = {cm2(n.x), cm2(n.z)};
  if (patches && patches->firstNode >= 0 && n.id >= patches->firstNode) {
    // (madeNetRef keeps what it found: not const)
    const patch::Ref made = const_cast<patch::PatchSet*>(patches)->madeNetRef("node", n.id);
    if (!made.empty()) t.ref.p = made.p;
  }
  // its record as the world has it (the members a change writes: `arms`, `fr`, `t`, `x`, `z`)
  NodeJson rec;
  rec.x = n.x;
  rec.y = n.y;
  rec.z = n.z;
  rec.gx = n.gx;
  rec.gz = n.gz;
  rec.t = n.dark ? static_cast<int>(CTRL_SIGNALS) : n.ctrl;
  rec.sc = n.sc;
  rec.fr = n.fr;
  rec.tc = n.tc;
  rec.o = n.osm;
  for (const Arm* a : n.arms) rec.arms.push_back(ArmJson{a->edge->id, a->role, a->lamp, a->stopRec});
  t.record = parsed(jsonText(rec));
  t.record.set("x", Json(cm2(n.x)));
  t.record.set("z", Json(cm2(n.z)));
  // a few words: the names of its roads
  std::vector<std::string> names;
  for (const Arm* a : n.arms) {
    const std::string name = armName(*a);
    if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
  }
  for (size_t i = 0; i < names.size() && i < 2; i++) t.label += (i ? " / " : "") + names[i];
  return t;
}

std::string armName(const Arm& arm) {
  if (!arm.edge) return "";
  return !arm.edge->name.empty() ? arm.edge->name : arm.edge->ref;
}

int controlFor(int ctrl, const std::vector<ArmJson>& arms, const Node& n) {
  if (ctrl == CTRL_SIGNALS || ctrl == CTRL_ROUNDABOUT || ctrl == CTRL_MERGE || ctrl == CTRL_MAP_END) return ctrl;
  bool any = false, rbl = true;
  for (size_t i = 0; i < arms.size() && i < n.arms.size(); i++) {
    if (!n.arms[i]->isApproach) continue;
    const int r = arms[i].r;
    if (r == ROLE_PRIORITY || r == ROLE_YIELD || r == ROLE_STOP) rbl = false;
    if (r == ROLE_PRIORITY || r == ROLE_YIELD || r == ROLE_STOP || r == ROLE_RBL) any = true;
  }
  if (!any) return ctrl;
  return rbl ? static_cast<int>(CTRL_RBL) : static_cast<int>(CTRL_SIGNS);
}

bool turnBanned(const World& w, const Node& n, int from, int to) {
  if (from < 0 || to < 0 || static_cast<size_t>(from) >= n.arms.size() || static_cast<size_t>(to) >= n.arms.size()) return false;
  return w.isBanned(n.arms[static_cast<size_t>(from)]->edge->id, n.id, n.arms[static_cast<size_t>(to)]->edge->id);
}

std::vector<int> bansWith(const std::vector<int>& bn, int via, int to, bool banned) {
  std::vector<int> out;
  bool there = false;
  for (size_t i = 0; i + 1 < bn.size(); i += 2) {
    if (bn[i] == via && bn[i + 1] == to) {
      there = true;
      if (!banned) continue;
    }
    out.push_back(bn[i]);
    out.push_back(bn[i + 1]);
  }
  if (banned && !there) {
    out.push_back(via);
    out.push_back(to);
  }
  return out;
}

std::string rolePlate(int role) {
  switch (role) {
    case ROLE_PRIORITY:
      return "306";
    case ROLE_YIELD:
      return "205";
    case ROLE_STOP:
      return "206";
    default:
      return "";
  }
}

std::vector<patch::Op> junctionSignOps(const Editor& ed, const Node& n, const std::vector<ArmJson>& arms) {
  std::vector<patch::Op> out;
  const PickWorld w = ed.world();
  if (!w.tiles || w.tiles->tiles.empty() || n.ctrl == CTRL_SIGNALS || n.ctrl == CTRL_ROUNDABOUT) return out;
  for (size_t i = 0; i < n.arms.size() && i < arms.size(); i++) {
    const Arm& arm = *n.arms[i];
    if (!arm.isApproach || !arm.edge) continue;
    const Edge& e = *arm.edge;
    // who comes on this arm drives towards the junction: along the road's course if it ends here
    const bool forward = !arm.out;
    const std::string want = rolePlate(arms[i].r);
    const double line = std::max(arm.stopS, arm.cut);
    // the posts at this arm that are read by who comes, within 30 m of the line
    bool there = false;
    std::vector<std::pair<Thing, size_t>> family;
    for (auto& entry : w.tiles->tiles) {
      const LoadedTile& tile = *entry.second;
      for (size_t k = 0; k < tile.header.signs.size(); k++) {
        const SignPost& p = tile.header.signs[k];
        if (std::abs(p.x - n.x) > line + 40 || std::abs(p.z - n.z) > line + 40) continue;
        PolyProjection proj;
        projectOnPolyline(e.pl, p.x, p.z, proj);
        const double fromNode = arm.out ? proj.s : e.len - proj.s;
        if (fromNode > line + 30 || proj.d2 > (e.width / 2 + 6) * (e.width / 2 + 6)) continue;
        PolySample ps;
        samplePolyline(e.pl, proj.s, ps);
        if ((ps.tx * std::sin(p.yaw) + ps.tz * std::cos(p.yaw) > 0) != forward) continue;
        for (size_t q = 0; q < p.s.size(); q++) {
          if (!priorityPlate(p.s[q])) continue;
          if (!want.empty() && p.s[q].substr(0, p.s[q].find(':')) == want) there = true;
          else family.emplace_back(signThing(tile, k, w.patches), q);
        }
      }
    }
    // a plate that says otherwise: replaced by the one wanted, or taken away (the post with it, if it is its only one)
    for (const auto& [post, q] : family) {
      if (!post.editable()) continue;
      const Json plates = post.record.at("s");
      if (!plates.isArray() || q >= plates.array.size()) continue;
      patch::Op o;
      if (!want.empty() && !there) {
        Json now = plates;
        now.array[q] = Json(want);
        o.op = "set";
        o.t = post.ref;
        o.v = Json::makeObject();
        o.v.set("s", std::move(now));
        o.was = Json::makeObject();
        o.was.set("s", plates);
        there = true;
      } else if (plates.array.size() <= 1) {
        o.op = "del";
        o.t = post.ref;
      } else {
        Json now = plates;
        now.array.erase(now.array.begin() + static_cast<long>(q));
        o.op = "set";
        o.t = post.ref;
        o.v = Json::makeObject();
        o.v.set("s", std::move(now));
        o.was = Json::makeObject();
        o.was.set("s", plates);
      }
      out.push_back(std::move(o));
    }
    if (want.empty() || there) continue;
    // a new post: on the right of who comes, 2 m before the line
    const double into = std::min(line + 2, e.len / 2);
    const double s = arm.out ? into : e.len - into;
    PolySample at;
    samplePolyline(e.pl, s, at);
    const double dir = forward ? 1 : -1;
    const double nx = at.tz, nz = -at.tx;
    const double side = e.width / 2 + (arm.out ? e.swR : e.swL) * 0.5 + 0.6;
    const double x = cm2(at.x - dir * nx * side), z = cm2(at.z - dir * nz * side);
    patch::Op o;
    o.op = "add";
    o.k = "sign";
    o.v = Json::makeObject();
    o.v.set("x", Json(x));
    o.v.set("z", Json(z));
    const double y = ed.standAt(x, z, at.y);
    if (y == y) o.v.set("y", Json(cm2(y)));
    o.v.set("yaw", Json(std::round(std::atan2(dir * at.tx, dir * at.tz) * 10000) / 10000));
    o.v.set("h", Json(2.2));
    Json plates = Json::makeArray();
    plates.push(Json(want));
    o.v.set("s", std::move(plates));
    out.push_back(std::move(o));
  }
  return out;
}

std::vector<RoadFeature> roadFeatures(const Edge& e) {
  std::vector<RoadFeature> out;
  for (size_t i = 0; i < e.xings.size(); i++) {
    const CrossingJson& c = e.xings[i];
    if (c.k != XING_ZEBRA && c.k != XING_UNMARKED && c.k != XING_SIGNAL) continue;
    out.push_back({c.k == XING_ZEBRA ? "zebra" : c.k == XING_SIGNAL ? "signal" : "crossing", static_cast<int>(i), c.s, 0});
  }
  if (e.calm) {
    static const char* const KINDS[5] = {"", "table", "hump", "bump", "cushion"};
    const std::vector<double>& c = *e.calm;
    for (size_t i = 0; i + CALM_STRIDE <= c.size(); i += CALM_STRIDE) {
      const int k = static_cast<int>(c[i + 1]);
      out.push_back({k >= 1 && k <= 4 ? KINDS[k] : "hump", static_cast<int>(i / CALM_STRIDE), c[i], 0});
    }
  }
  if (e.narrow)
    for (size_t i = 0; i < e.narrow->size(); i++) {
      const Narrowing& n = (*e.narrow)[i];
      out.push_back({"buildout", static_cast<int>(i), n.at, n.side});
    }
  // (2.4, lane e) road texts, zigzags over a stretch, driveways
  for (size_t i = 0; i < e.roadTexts.size(); i++) {
    RoadFeature f{"text", static_cast<int>(i), std::get<1>(e.roadTexts[i]), std::get<2>(e.roadTexts[i]) < 0 ? -1 : 1};
    f.text = std::get<0>(e.roadTexts[i]);
    out.push_back(std::move(f));
  }
  for (size_t i = 0; i + 2 < e.zigzagRuns.size(); i += 3) {
    const int bits = static_cast<int>(e.zigzagRuns[i + 2]);
    RoadFeature f{"zigzag", static_cast<int>(i / 3), (e.zigzagRuns[i] + e.zigzagRuns[i + 1]) / 2, bits == 1 ? 1 : bits == 2 ? -1 : 0};
    f.len = e.zigzagRuns[i + 1] - e.zigzagRuns[i];
    out.push_back(std::move(f));
  }
  int dw = 0;
  for (const int side : {1, -1}) {
    const RoadSideJson* xs = side > 0 ? e.xl.get() : e.xr.get();
    if (!xs || !xs->dw) continue;
    for (size_t i = 0; i + 1 < xs->dw->size(); i += 2) {
      RoadFeature f{"driveway", dw++, ((*xs->dw)[i] + (*xs->dw)[i + 1]) / 2, side};
      f.len = (*xs->dw)[i + 1] - (*xs->dw)[i];
      out.push_back(std::move(f));
    }
  }
  std::stable_sort(out.begin(), out.end(), [](const RoadFeature& a, const RoadFeature& b) { return a.s < b.s; });
  return out;
}

std::string featureList(const std::string& kind) {
  if (kind == "zebra" || kind == "crossing" || kind == "signal") return "x";
  if (kind == "hump" || kind == "table" || kind == "bump" || kind == "cushion") return "cm";
  if (kind == "buildout") return "bo";
  // (2.4, lane e)
  if (kind == "text") return "rt";
  if (kind == "zigzag") return "zs";
  if (kind == "driveway") return "dw";
  return "";
}

Json crossingsJson(const Edge& e) {
  Json out = Json::makeArray();
  for (const CrossingJson& c : e.xings) out.push(parsed(jsonText(static_cast<const EdgeCrossingJson&>(c))));
  return out;
}

Json calmingJson(const Edge& e) {
  if (!e.calm) return Json();
  Json out = Json::makeArray();
  for (double v : *e.calm) out.push(Json(v));
  return out;
}

Json buildOutsJson(const Edge& e) {
  if (!e.narrow) return Json();
  // (the entries as the road keeps them: those the road has room for – the others never showed)
  Json out = Json::makeArray();
  for (const Narrowing& n : *e.narrow) {
    for (double v : {cm2(n.at), static_cast<double>(n.side), cm2(n.s1 - n.s0), cm2(n.depth), static_cast<double>(n.flags)}) out.push(Json(v));
  }
  return out;
}

int armCrossing(const Arm& arm) {
  if (!arm.edge) return -1;
  const Edge& e = *arm.edge;
  int best = -1;
  double bestD = 1e300;
  for (size_t i = 0; i < e.xings.size(); i++) {
    const CrossingJson& c = e.xings[i];
    if (c.k != XING_ZEBRA && c.k != XING_UNMARKED && c.k != XING_SIGNAL) continue;
    const double fromNode = arm.out ? c.s : e.len - c.s;
    if (fromNode > arm.cut + 15 || fromNode >= bestD) continue;
    bestD = fromNode;
    best = static_cast<int>(i);
  }
  return best;
}

}  // namespace fs::ed
