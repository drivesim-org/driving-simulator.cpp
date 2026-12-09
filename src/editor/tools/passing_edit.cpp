// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A 2+1 road (2.5.0, lane z – docs/EDITOR.md 5.5 "as built (2.5.0, lane z)"): the selected road cut into stretches,
 * each of three lanes with the overtaking lane on the other side than the one before – the lane count changing along
 * the road the way the record has it: each stretch is a road of its own, and the junctions of two roads between them
 * join two lanes to one (the lane graph's straight paths: both lanes into the one) and one to two (into the lane at the
 * kerb; the traffic moves over onto the passing lane – sim/traffic `passing`).
 */
#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/section.h"
#include "patch/format.h"

namespace fs::ed {

namespace {

double cm(double v) { return std::round(v * 100) / 100; }

/** a part of a road as it is after cuts in the same step (turns_edit.cpp's partRef): its anchors and length */
patch::Ref stretchRef(const patch::Ref& whole, const Edge& e, double s0, double s1) {
  patch::Ref r = whole;
  r.at.clear();
  PolySample p;
  for (double share : {0.25, 0.5, 0.75}) {
    samplePolyline(e.pl, s0 + (s1 - s0) * share, p);
    r.at.push_back(cm(p.x));
    r.at.push_back(cm(p.z));
  }
  r.len = cm(s1 - s0);
  return r;
}

}  // namespace

bool Editor::makeTwoPlusOne(bool firstForward) {
  if (!selected || selected->kind != "edge" || !others.empty() || !host_.map || !host_.map->pieces || selected->ref.n < 0) return false;
  const Edge* e = host_.map->world.edges[selected->ref.n];
  if (!e || e->a == e->b || (e->flags & (EF_BRIDGE | EF_TUNNEL | EF_ROUNDABOUT | EF_DUAL))) return false;
  const int count = static_cast<int>(std::max(2.0, std::round(e->len / PASSING_STRETCH)));
  const double each = e->len / count;
  if (each < PASSING_MIN) return false;
  const Thing road = *selected;
  const Section now = sectionOf(road.record);
  const Json flags = presetFlags("twoPlusOne");
  // (each stretch: the preset's section – what stands beside the road stays – with the passing lane on its side)
  const auto change = [&](bool forward) {
    Section s = presetSection("twoPlusOne", now);
    s.l = now.l;
    s.r = now.r;
    s.lf = forward ? 2 : 1;
    s.lb = forward ? 1 : 2;
    Json c = sectionChange(road.record, s);
    for (const auto& m : flags.object)
      if (!patch::sameValue(patch::memberAt(road.record, m.first), m.second)) c.set(m.first, m.second);
    return c;
  };
  Step st;
  st.label = "ed.step.passing";
  st.what = road.label;
  const patch::Ref whole = roadRef(*e);
  // (the cuts from the start on: each cut names the part after the one before – a patch's own name for it –, so the
  //  next cut is made on that part; the part before the first cut keeps the road's name, found by its place)
  std::vector<patch::Ref> parts;
  patch::Ref rest = whole;
  for (int i = 1; i < count; i++) {
    patch::Op o;
    o.op = "split";
    o.id = session.newThingId();
    o.t = rest;
    o.v = Json::makeObject();
    o.v.set("s", Json(cm(each)));
    if (i == 1) parts.push_back(stretchRef(whole, *e, 0, each));
    else parts.push_back(rest);
    patch::Ref made;
    made.k = "edge";
    made.p = session.id + ":" + o.id;
    st.ops.push_back(std::move(o));
    rest = made;
  }
  parts.push_back(rest);
  for (size_t i = 0; i < parts.size(); i++) {
    const bool forward = (i % 2 == 0) == firstForward;
    Json v = change(forward);
    if (!v.isObject() || v.object.empty()) continue;
    patch::Op o;
    o.op = "set";
    o.t = parts[i];
    o.v = v;
    o.was = Json::makeObject();
    for (const auto& m : v.object) o.was.set(m.first, patch::memberAt(road.record, m.first));
    st.ops.push_back(std::move(o));
  }
  others.clear();
  const patch::Ref first = parts[0];
  pendingSelect_ = first;
  if (!apply(std::move(st), first)) {
    pendingSelect_ = patch::Ref();
    return false;
  }
  // (the first stretch as the world has it now – its number is the road's)
  if (const Edge* now = host_.map->world.edges[first.n]; now && std::abs(now->len - each) < 1) reselect(first);
  pendingSelect_ = selected ? patch::Ref() : first;
  return true;
}

}  // namespace fs::ed
