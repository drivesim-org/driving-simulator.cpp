// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's side of slice R4 (lane B; docs/EDITOR.md 5.5 "Pedestrian ways", 5.7 "No grass", 5.8 "Parking"):
 * the paths of the ground selected, taken away or made footways one can change; new footways and pavements drawn
 * anywhere; the footways' width and material; a parking area's rule; the ground's cover painted with a finger.
 * Every one of them is ordinary operations of a step – `del` of a path, lane A's `add` of a road, lane C's `area`.
 */
#include "editor/editor.h"

#include <cmath>

#include "editor/tools/area.h"
#include "editor/tools/footpath.h"
#include "editor/tools/parking.h"
#include "patch/parking.h"
#include "world/types.h"
#include "world/xsection.h"

namespace fs::ed {

namespace {

/** members with dotted keys ("xl.wm") put into a record's nested objects */
void putMembers(Json& v, const Json& members) {
  for (const auto& m : members.object) {
    const size_t dot = m.first.find('.');
    if (dot == std::string::npos) {
      v.set(m.first, m.second);
      continue;
    }
    const std::string outer = m.first.substr(0, dot);
    Json inner = v.at(outer).isObject() ? v.at(outer) : Json::makeObject();
    inner.set(m.first.substr(dot + 1), m.second);
    v.set(outer, std::move(inner));
  }
}

/** a footway's kind for lane A's addRoad: a path of earth or gravel is a path, the rest a footway (lit in town) */
std::string wayKind(int material) { return material == GM_PATH || material == GM_DIRT || material == GM_GRAVEL ? "path" : "footway"; }

}  // namespace

void Editor::tappedR4(const Thing& hit) {
  // a car of a parking area (not one of the patches' own): the area
  if (hit.kind == "parked" && hit.ed == patch::ED_PARKING) {
    const std::string area = areaAt(hit.x, hit.z);
    for (const patch::AreaRule& a : areas())
      if (a.p == area && patch::isParking(a.rule)) {
        selectArea(area);
        return;
      }
  }
  // the bare ground (or an area round it): a path the map's build drew there is meant
  if (hit.kind == "ground" && (!selected || selected->kind == "ground" || selected->kind == "area")) selectPathAt(hit.x, hit.z);
}

bool Editor::selectPathAt(double x, double z) {
  if (!host_.tiles) return false;
  const std::optional<BakedPath> p = bakedPathAt(*host_.tiles, host_.map ? &host_.map->world : nullptr, x, z);
  if (!p) return false;
  const double y = groundAt(x, z, JS_NAN);
  select(pathThing(*p, x, y == y ? y : 0, z));
  return true;
}

bool Editor::removePath() {
  if (!selected || selected->kind != "path" || !selected->editable()) return false;
  patch::Op o;
  o.op = "del";
  o.t = selected->ref;
  Step s;
  s.label = "ed.step.delete";
  s.what = selected->label;
  s.ops = {o};
  commit(std::move(s));
  selected = std::nullopt;
  changed();
  return true;
}

void Editor::footwayStep(const Json& members, const patch::Ref& replaces) {
  nextStep = [members, replaces](Step& s) {
    for (patch::Op& o : s.ops)
      if (o.op == "add" && o.k == "edge" && o.v.isObject()) putMembers(o.v, members);
    if (!replaces.empty()) {
      patch::Op d;
      d.op = "del";
      d.t = replaces;
      s.ops.insert(s.ops.begin(), std::move(d));
    }
  };
}

bool Editor::addFootpath(const std::vector<double>& xz, double width, int material, std::string* why) {
  footwayStep(footpathMembers(width, material), patch::Ref());
  const bool ok = addRoad(xz, wayKind(material), why);
  nextStep = nullptr;
  // (as after any new road nothing is selected: the way comes into the world when its chunk is read anew)
  return ok;
}

bool Editor::replacePath(std::string* why) {
  if (!selected || selected->kind != "path" || !selected->editable() || !host_.map) return false;
  const patch::Ref gone = selected->ref;
  const BakedPath p = pathOfRef(gone);
  if (p.line.size() < 4) return false;
  std::vector<double> line = p.line;
  // its ends to the kerbs of the roads they come to (a path of the map ends where the pavement begins): the footway
  // joins those roads there – so the people on foot come onto it from the pavements
  const World& w = host_.map->world;
  for (const bool first : {true, false}) {
    const size_t i = first ? 0 : line.size() - 2;
    const size_t j = first ? 2 : line.size() - 4;
    const double ex = line[i], ez = line[i + 1];
    double ux = ex - line[j], uz = ez - line[j + 1];
    const double l = std::hypot(ux, uz);
    if (l <= 0) continue;
    ux /= l;
    uz /= l;
    const Edge* best = nullptr;
    PolyProjection bp;
    w.edgesInBox(ex - 15, ez - 15, ex + 15, ez + 15, [&](const Edge& e) {
      if ((e.flags & (EF_BRIDGE | EF_TUNNEL)) || isFootpath(e)) return;
      PolyProjection q;
      projectOnPolyline(e.pl, ex, ez, q);
      const double beyond = std::abs(q.off) - e.width / 2 - std::max(e.swL, e.swR);
      if (beyond > 4 || q.s < 2 || q.s > e.len - 2 || (best && std::abs(q.off) - e.width / 2 >= std::abs(bp.off) - best->width / 2)) return;
      best = &e;
      bp = q;
    });
    if (!best) continue;
    PolySample s;
    samplePolyline(best->pl, bp.s, s);
    const double side = bp.off >= 0 ? 1 : -1;
    // (on its carriageway, just inside the kerb: lane A's addRoad cuts the road there)
    const double off = (best->width / 2 - 0.3) * side;
    const double kx = s.x + s.tz * off, kz = s.z - s.tx * off;
    if (first) line.insert(line.begin(), {std::round(kx * 100) / 100, std::round(kz * 100) / 100});
    else line.insert(line.end(), {std::round(kx * 100) / 100, std::round(kz * 100) / 100});
  }
  footwayStep(footpathMembers(p.width, p.material), gone);
  const bool ok = addRoad(line, wayKind(p.material), why);
  nextStep = nullptr;
  return ok;
}

bool Editor::setFootpaths(std::optional<double> width, std::optional<int> material) {
  if ((!width && !material) || !host_.map) return false;
  World& w = host_.map->world;
  return changeRoads([&](const Thing& road) -> Json {
    const Edge* e = road.ref.n >= 0 ? w.edges[road.ref.n] : nullptr;
    if (!e || !isFootpath(*e)) return Json::makeObject();
    const int mat = material ? *material : footpathMaterial(*e);
    const Json all = footpathMembers(width ? *width : footpathWidth(*e), mat);
    // (only what changes)
    const Json now = footpathMembers(footpathWidth(*e), footpathMaterial(*e));
    Json v = Json::makeObject();
    for (const auto& m : all.object)
      if (!patch::sameValue(now.at(m.first), m.second) || patch::memberAt(road.record, m.first).isNull()) v.set(m.first, m.second);
    if (e->surf != surfaceOfGround(mat)) v.set("s", Json(surfaceOfGround(mat)));
    return v;
  });
}

bool Editor::setParking(const std::string& member, const Json& value) {
  if (!selected || selected->kind != "area" || !selected->editable()) return false;
  const Json& rule = selected->record.at("rule");
  if (!patch::isParking(rule)) return false;
  Json pk = rule.at("parking");
  if (patch::sameValue(pk.at(member), value)) return false;
  if (value.isNull()) pk.object.erase(member);
  else pk.set(member, value);
  return setAreaRule("parking", pk);
}

bool Editor::paintCover(const std::vector<double>& stroke, double width, const std::string& cover) {
  const std::vector<double> outline = strokeOutline(stroke, width);
  if (!outlineOk(outline)) return false;
  Json rule = Json::makeObject();
  rule.set("cover", Json(cover));
  return addArea(outline, rule);
}

}  // namespace fs::ed
