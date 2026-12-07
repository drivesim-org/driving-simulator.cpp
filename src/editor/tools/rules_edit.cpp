// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's side of the world rules (docs/EDITOR.md 5.8 "World-wide rules"; slice N7, lane H): a rule is made
 * as one `rule` operation, changed by writing it anew (`del` of the old one and a new one, one step), taken away
 * with a `del`.  What it reaches in the loaded world is made anew as any road the editor changed – the roads' records
 * through their chunk's file, the applier and MapLoader::edit, their picture by the road mesher (with the verges the
 * rules give), the tiles' lists (lamps) through TileManager::retile.
 */
#include <algorithm>
#include <cmath>
#include <set>

#include "editor/editor.h"
#include "world/grid.h"

namespace fs::ed {

namespace {

patch::Op ruleOp(const std::string& id, const std::string& key, double value, const patch::RuleScope& in) {
  patch::Op o;
  o.op = "rule";
  o.id = id;
  o.k = key;
  const patch::RuleDef* def = patch::ruleDef(key);
  // (to the step of the rule: 0.01 m, 1 km/h …)
  const double step = def && def->step < 1 ? 100 : 1;
  o.v = Json(std::round(value * step) / step);
  const Json scope = patch::scopeJson(in);
  if (!scope.isNull()) o.more.set("in", scope);
  return o;
}

patch::Op ruleGone(const std::string& p) {
  patch::Op o;
  o.op = "del";
  o.t.k = "rule";
  o.t.p = p;
  return o;
}

std::string tileAt(double x, double z) { return tileKey(gridIndex(x, TILE), gridIndex(z, TILE)); }

}  // namespace

const patch::WorldRules& Editor::worldRules() const {
  static const patch::WorldRules* none = new patch::WorldRules();
  return host_.patches ? host_.patches->rules() : *none;
}

bool Editor::addRule(const std::string& key, double value, const patch::RuleScope& in) {
  const patch::RuleDef* def = patch::ruleDef(key);
  if (!def || !(value >= def->min && value <= def->max)) return false;
  if (!in.area.empty()) {
    bool found = false;
    for (const patch::AreaRule& a : areas()) found = found || a.p == in.area;
    if (!found) return false;
  }
  Step s;
  s.label = "ed.step.add";
  s.what = "rule";
  s.ops = {ruleOp(session.newThingId(), key, value, in)};
  commit(std::move(s));
  changed();
  return true;
}

bool Editor::setRule(const std::string& p, double value) {
  for (const patch::WorldRule& r : worldRules().list) {
    if (r.p != p) continue;
    const patch::RuleDef* def = patch::ruleDef(r.key);
    if (!def || !(value >= def->min && value <= def->max) || std::fabs(value - r.v) < 1e-9) return false;
    // written anew in its place among the rules: the old one goes, one with the same key and place comes
    Step s;
    s.label = "ed.step.set";
    s.what = "rule";
    s.ops = {ruleGone(p), ruleOp(session.newThingId(), r.key, value, r.in)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

bool Editor::removeRule(const std::string& p) {
  for (const patch::WorldRule& r : worldRules().list) {
    if (r.p != p) continue;
    Step s;
    s.label = "ed.step.delete";
    s.what = "rule";
    s.ops = {ruleGone(p)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

std::vector<patch::RulePlace> Editor::rulePreview(const std::string& key, double value, const patch::RuleScope& in) const {
  if (!host_.map || !patch::ruleDef(key)) return {};
  patch::WorldRule r;
  r.key = key;
  r.v = value;
  r.in = in;
  if (!r.in.area.empty())
    for (const patch::AreaRule& a : areas())
      if (a.p == r.in.area) r.in.ring = a.ring;
  return patch::ruleEffect(host_.map->world, worldRules(), r);
}

std::array<double, 2> Editor::ruleVerges(const Edge& e) const {
  const patch::WorldRules& rules = worldRules();
  if (rules.empty()) return {1.7, 0.5};
  PolySample at;
  samplePolyline(e.pl, e.len / 2, at);
  const bool urban = (e.flags & EF_URBAN) != 0;
  return {rules.value("gen.verge", e.cls, urban, at.x, at.z), rules.value("gen.vergeWalk", e.cls, urban, at.x, at.z)};
}

void Editor::ruleCameOrWent(const patch::Op& o, std::set<std::string>& tiles) {
  if (!host_.map) return;
  // the rule itself: as the operation says, or (a `del`) as the operation that made it says – still in its patch, or
  // in a step of this session
  const patch::Op* made = o.op == "rule" ? &o : nullptr;
  if (!made) {
    const size_t colon = o.t.p.rfind(':');
    if (colon == std::string::npos) return;
    const std::string pid = o.t.p.substr(0, colon), id = o.t.p.substr(colon + 1);
    if (const patch::Loaded* l = host_.patches ? host_.patches->byId(pid) : nullptr)
      for (const patch::Op& r : l->doc->ops)
        if (r.op == "rule" && r.id == id) made = &r;
    if (!made && pid == session.id)
      for (const Step& s : session.steps)
        for (const patch::Op& r : s.ops)
          if (r.op == "rule" && r.id == id) made = &r;
  }
  if (!made) return;
  const patch::RuleDef* def = patch::ruleDef(made->k);
  if (!def) return;
  patch::WorldRule r;
  r.key = made->k;
  r.v = made->v.asNum();
  r.in = patch::scopeFrom(made->more.at("in"));
  if (!r.in.area.empty()) {
    for (const patch::AreaRule& a : areas())
      if (a.p == r.in.area) r.in.ring = a.ring;
    if (r.in.ring.size() < 6) return;
  }
  // every road it may reach, whatever its value now (the rule may just have gone)
  const std::vector<patch::RulePlace> reach = patch::ruleEffect(host_.map->world, worldRules(), r, true);
  std::set<int> roads;
  for (const patch::RulePlace& p : reach) roads.insert(p.edge);
  if (def->lists) {
    // (the lamps stand in the tiles along the roads: those loaded are told anew)
    const World& w = host_.map->world;
    for (int id : roads)
      if (const Edge* e = w.edges[id])
        for (size_t i = 0; i + 2 < e->pl.pts.size(); i += 3) {
          const double x = e->pl.pts[i], z = e->pl.pts[i + 2];
          for (double dx : {-12.0, 12.0})
            for (double dz : {-12.0, 12.0}) tiles.insert(tileAt(x + dx, z + dz));
        }
    return;
  }
  for (int id : roads) {
    patch::Ref ref;
    ref.k = "edge";
    ref.n = id;
    netQueue_.push_back(std::move(ref));
  }
  if (def->shows && !roads.empty()) netShows_ = true;
}

}  // namespace fs::ed
