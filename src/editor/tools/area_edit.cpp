// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's side of areas with rules (docs/EDITOR.md 5.7; lane C, S7): an area is made as one
 * `area` operation, selected as a thing, its rules changed by writing it anew, deleted with a
 * `del`, and the signs of its zone put up as ordinary signs.  The roads its rules reach are made
 * anew like any road the editor changed (their chunk's file, the applier, MapLoader::edit).
 */
#include "editor/editor.h"

#include <cmath>

#include "editor/tools/area.h"

namespace fs::ed {

namespace {

patch::Op areaOp(const std::string& id, const std::vector<double>& outline, const Json& rule) {
  patch::Op o;
  o.op = "area";
  o.id = id;
  for (double v : outline) o.p.push_back(std::round(v * 100) / 100);
  o.rule = rule.isObject() ? rule : Json::makeObject();
  return o;
}

patch::Op gone(const patch::Ref& ref) {
  patch::Op o;
  o.op = "del";
  o.t = ref;
  return o;
}

}  // namespace

std::vector<patch::AreaRule> Editor::areas() const { return host_.patches ? patch::areaRulesOf(*host_.patches) : std::vector<patch::AreaRule>(); }

bool Editor::selectArea(const std::string& p) {
  for (const patch::AreaRule& a : areas()) {
    if (a.p != p) continue;
    Thing t = areaThing(a);
    // (its mark stands on the ground in its middle)
    const double y = groundAt(t.x, t.z, JS_NAN);
    t.y = y == y ? y : 0;
    select(std::move(t));
    return true;
  }
  return false;
}

bool Editor::addArea(const std::vector<double>& outline, const Json& rule) {
  const bool isTex = rule.isObject() && rule.at("tex").isObject();
  if (!(isTex ? patchOutlineOk(outline) : outlineOk(outline)) || !(host_.map && host_.map->pieces)) return false;
  const patch::Op o = areaOp(session.newThingId(), outline, rule);
  Step s;
  s.label = "ed.step.add";
  s.what = "area";
  s.ops = {o};
  const patch::Ref made = session.madeRef("area", o.id);
  commit(std::move(s));
  reselect(made);
  changed();
  return true;
}

bool Editor::setAreaRule(const std::string& name, const Json& value) {
  if (!selected || selected->kind != "area" || !selected->editable()) return false;
  const Thing t = *selected;
  Json rule = t.record.at("rule").isObject() ? t.record.at("rule") : Json::makeObject();
  if (patch::sameValue(rule.at(name), value)) return false;
  if (value.isNull()) rule.object.erase(name);
  else rule.set(name, value);
  std::vector<double> outline;
  if (t.record.at("p").isArray())
    for (const Json& v : t.record.at("p").array) outline.push_back(v.asNum());
  // written anew: the old one goes, one with the same outline and the new rules comes
  const patch::Op now = areaOp(session.newThingId(), outline, rule);
  Step s;
  s.label = "ed.step.set";
  s.what = t.label;
  s.ops = {gone(t.ref), now};
  const patch::Ref made = session.madeRef("area", now.id);
  commit(std::move(s));
  reselect(made);
  changed();
  return true;
}

bool Editor::setAreaOutline(const std::vector<double>& outline) {
  const bool isTex = selected && selected->record.at("rule").at("tex").isObject();
  if (!selected || selected->kind != "area" || !selected->editable() || !(isTex ? patchOutlineOk(outline) : outlineOk(outline))) return false;
  const Thing t = *selected;
  std::vector<double> was;
  if (t.record.at("p").isArray())
    for (const Json& v : t.record.at("p").array) was.push_back(v.asNum());
  bool same = was.size() == outline.size();
  for (size_t i = 0; same && i < was.size(); i++) same = std::abs(was[i] - outline[i]) < 0.005;
  if (same) return false;
  // written anew, as when a rule changes: what the old outline reached and what the new one reaches are made anew
  const patch::Op now = areaOp(session.newThingId(), outline, t.record.at("rule"));
  Step s;
  s.label = "ed.step.move";
  s.what = t.label;
  s.ops = {gone(t.ref), now};
  const patch::Ref made = session.madeRef("area", now.id);
  commit(std::move(s));
  reselect(made);
  changed();
  return true;
}

std::string Editor::areaAt(double x, double z) const {
  std::string best;
  double bestArea = 0;
  for (const patch::AreaRule& a : areas()) {
    if (a.p.empty() || !a.contains(x, z)) continue;
    const double size = patch::ringArea(a.ring);
    if (best.empty() || size < bestArea) {
      best = a.p;
      bestArea = size;
    }
  }
  return best;
}

bool Editor::removeArea() {
  if (!selected || selected->kind != "area" || !selected->editable()) return false;
  Step s;
  s.label = "ed.step.delete";
  s.what = selected->label;
  s.ops = {gone(selected->ref)};
  commit(std::move(s));
  selected = std::nullopt;
  changed();
  return true;
}

int Editor::placeZoneSigns() {
  if (!selected || selected->kind != "area" || !host_.map) return 0;
  const Thing t = *selected;
  std::vector<double> outline;
  if (t.record.at("p").isArray())
    for (const Json& v : t.record.at("p").array) outline.push_back(v.asNum());
  const std::vector<ZoneSign> signs = zoneSigns(host_.map->world, outline, t.record.at("rule"));
  if (signs.empty()) return 0;
  Step s;
  s.label = "ed.step.add";
  s.what = "sign";
  for (const ZoneSign& z : signs) {
    patch::Op o;
    o.op = "add";
    o.id = session.newThingId();
    o.k = "sign";
    o.v = Json::makeObject();
    o.v.set("x", Json(z.x));
    o.v.set("z", Json(z.z));
    const double y = groundAt(z.x, z.z, JS_NAN);
    if (y == y) o.v.set("y", Json(std::round(y * 100) / 100));
    o.v.set("yaw", Json(z.yaw));
    o.v.set("h", Json(2.2));
    Json plates = Json::makeArray();
    for (const std::string& code : z.plates) plates.push(Json(code));
    o.v.set("s", std::move(plates));
    s.ops.push_back(std::move(o));
  }
  commit(std::move(s));
  reselect(t.ref);
  changed();
  return static_cast<int>(signs.size());
}

}  // namespace fs::ed
