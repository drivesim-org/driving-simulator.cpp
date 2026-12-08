// SPDX-License-Identifier: AGPL-3.0-only
/**
 * "Widen / narrow to the picture" (docs/EDITOR.md 5.5 quick fixes, (b); 2.4, lane e): the selected road's middle line
 * and its carriageway's width in one step – the width as the section strip sets it (editor/tools/section.h: the lanes
 * share it, the junctions' corners follow – Editor::changeRoads), the line as "Change its line" sets it (a `geom`
 * operation after the `set`s, through Editor::nextStep).
 */
#include <cmath>

#include "editor/editor.h"
#include "editor/tools/section.h"
#include "patch/netops.h"

namespace fs::ed {

bool Editor::fitRoad(std::vector<double> line, double width) {
  if (!selected || selected->kind != "edge" || !others.empty() || !host_.map || !host_.map->pieces || line.size() < 6 || line.size() % 3 != 0) return false;
  const Edge* e = selected->ref.n >= 0 ? host_.map->world.edges[selected->ref.n] : nullptr;
  if (!e) return false;
  for (double& v : line) v = std::round(v * 100) / 100;
  const bool moved = patch::netLineHash(line) != patch::netLineHash(e->pl.pts);
  // the width: what the lanes have grows or shrinks by what the carriageway does (each lane at least 2 m)
  const auto widen = [width](const Thing& road) {
    Section s = sectionOf(road.record);
    const double room = s.laneRoom + (width - carriagewayOf(s));
    const int n = std::max(1, s.lf + s.lb);
    if (!(room >= 2.0 * n) || std::abs(width - carriagewayOf(s)) < 0.05) return Json::makeObject();
    s.laneRoom = room;
    return sectionChange(road.record, s);
  };
  if (moved) {
    patch::Op o;
    o.op = "geom";
    o.t = roadRef(*e);
    o.p = line;
    o.was = Json(patch::netLineHash(e->pl.pts));
    nextStep = [o](Step& s) { s.ops.push_back(o); };
  }
  const patch::Ref keep = selected->ref;
  if (changeRoads(widen)) {
    // (the road as its new line has it)
    if (moved) {
      selected = std::nullopt;
      reselect(keep);
      changed();
    }
    return true;
  }
  // (the width as it was: the line alone)
  nextStep = nullptr;
  return moved && reshapeRoad(std::move(line));
}

}  // namespace fs::ed
