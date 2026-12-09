// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/structure.h"

#include "editor/tools/interchange.h"  // (2.5.0, lane z)

#include <algorithm>
#include <cmath>

#include "editor/tools/newroad.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

std::string tr(const RoadNetHost& host, const std::string& key, const TrParams& params = {}) { return host.t ? host.t(key, params) : key; }

/** metres with one decimal at most ("4.5", "12") */
std::string metres(double v) { return jsNumberText(std::round(v * 10) / 10); }

void redraw(const RoadNetHost& host) {
  if (host.redraw) host.redraw();
}

/** a row with − / + buttons round a value */
void stepper(const dom::El& into, const RoadNetHost& host, const std::string& cls, const std::string& label, const std::string& value, const std::string& lessTitle, const std::string& moreTitle,
             const std::function<void()>& less, const std::function<void()>& more) {
  const dom::El r = el("div", "ed-row " + cls);
  r.append(el("label", "", label));
  const dom::El ctl = el("div", "ed-ctl");
  ctl.append(iconButton("ed-step ed-less", "", "−", lessTitle, [less] { less(); }), el("output", "", value), iconButton("ed-step ed-more", "", "+", moreTitle, [more] { more(); }));
  r.append(ctl);
  into.append(r);
  (void)host;
}

}  // namespace

std::string crossingFor(const std::string& kind, const std::string& chosen) {
  if (!chosen.empty()) return chosen;
  return kind == "motorway" ? "over" : "join";
}

std::string newRoadHint(const RoadNetHost& host, const std::string& kind, const std::string& crossing) {
  const std::string mode = crossingFor(kind, crossing);
  if (mode == "over") return tr(host, "ed.road.newHintOver");
  if (mode == "under") return tr(host, "ed.road.newHintUnder");
  return tr(host, "ed.road.newHint");
}

void newRoadChoices(const dom::El& into, const RoadNetHost& host, const std::string& kind, std::string& crossing, const std::function<void()>& again) {
  Editor& ed = *host.editor;
  if (kind == "motorway") {
    const dom::El lanes = el("div", "ed-choices ed-road-lanes");
    lanes.append(el("span", "ed-tool-words", tr(host, "ed.road.lanesEach")));
    for (int n = 2; n <= 4; n++)
      lanes.append(iconButton(std::string("ed-choice ed-road-lanes-") + std::to_string(n) + (ed.motorwayLanes == n ? " on" : ""), "", std::to_string(n), tr(host, "ed.road.lanesEach"), [&ed, n, again] {
        ed.motorwayLanes = n;
        again();
      }));
    into.append(lanes);
  }
  const std::string now = crossingFor(kind, crossing);
  const dom::El modes = el("div", "ed-choices ed-road-crossing");
  modes.append(el("span", "ed-tool-words", tr(host, "ed.road.crossing")));
  for (const std::string& m : crossingModes()) {
    const char* iconName = m == "over" ? "bridge" : m == "under" ? "tunnel" : "join";
    modes.append(iconButton(std::string("ed-choice ed-road-crossing-") + m + (now == m ? " on" : ""), iconName, tr(host, "ed.road.crossing." + m), tr(host, "ed.road.crossing"), [&crossing, m, again] {
      crossing = m;
      again();
    }));
  }
  into.append(modes);
}

void structureRows(const dom::El& into, const RoadNetHost& host, const Thing& thing, std::string& message) {
  Editor& ed = *host.editor;
  if (!ed.host().map || thing.ref.n < 0 || !ed.others.empty()) return;
  const Edge* e = ed.host().map->world.edges[thing.ref.n];
  if (!e) return;
  const dom::El box = el("div", "ed-actions ed-structure");
  const bool bridge = (e->flags & EF_BRIDGE) != 0, tunnel = (e->flags & EF_TUNNEL) != 0;
  std::string* said = &message;
  // (2.5.0, lane z: where a motorway crosses a road near the place tapped – an interchange there, from one tap)
  if (e->cls == MOTORWAY || (e->cls > MOTORWAY_LINK && e->cls <= RESIDENTIAL)) {
    const InterchangePlan plan = planInterchange(ed.host().map->world, thing.x, thing.z);
    if (plan.ok || plan.why == "room") {
      const double ix = thing.x, iz = thing.z;
      box.append(iconButton("ed-wide ed-structure-interchange", "junction", tr(host, "ed.str.interchange"), "", [&ed, ix, iz, said, host] {
        std::string why;
        if (!ed.makeInterchange(ix, iz, &why)) *said = tr(host, why == "room" ? "ed.str.interchangeRoom" : "ed.str.interchangeNone");
        else said->clear();
        redraw(host);
      }));
      // --- 2.6.x roads --- (the other shapes: a half cloverleaf, a cloverleaf – offered where a diamond is)
      for (const int shape : {1, 2})
        box.append(iconButton(std::string("ed-wide ed-structure-interchange-") + (shape == 1 ? "half" : "clover"), "junction",
                              tr(host, shape == 1 ? "ed.roads.ic.half" : "ed.roads.ic.clover"), tr(host, "ed.roads.ic.hint"), [&ed, ix, iz, said, host, shape] {
                                std::string why;
                                if (!ed.makeInterchange(ix, iz, shape, &why)) *said = tr(host, why == "room" ? "ed.roads.ic.room" : "ed.str.interchangeNone");
                                else said->clear();
                                redraw(host);
                              }));
      // --- roads: end ---
    }
  }
  if (!bridge && !tunnel) {
    // where: around the road it crosses nearest to the place tapped (within 80 m), else 30 m round that place
    PolyProjection at;
    projectOnPolyline(e->pl, thing.x, thing.z, at);
    double s0 = at.s - 15, s1 = at.s + 15;
    double best = 80;
    for (const Crossed& c : crossingsAlong(ed.host().map->world, *e))
      if (std::abs(c.along - at.s) < best) {
        best = std::abs(c.along - at.s);
        s0 = c.along - c.half - 6;
        s1 = c.along + c.half + 6;
      }
    for (const std::string kind : {"bridge", "tunnel"})
      box.append(iconButton("ed-wide ed-structure-make-" + kind, kind, tr(host, kind == "bridge" ? "ed.str.makeBridge" : "ed.str.makeTunnel"), "", [&ed, kind, s0, s1, said, host] {
        std::string why;
        if (!ed.makeStructure(kind, s0, s1, &why)) *said = why == "short" ? tr(host, "ed.str.short") : std::string();
        else said->clear();
        redraw(host);
      }));
    into.append(box);
    return;
  }
  box.append(el("h4", "ed-structure-head", tr(host, bridge ? "ed.str.bridge" : "ed.str.tunnel")));
  // the deck (the tube's road) higher or lower – with it the junctions at its ends and the ramps beyond
  const double mid = [&] {
    PolySample ps;
    samplePolyline(e->pl, e->len / 2, ps);
    return ps.y;
  }();
  const double ground = ed.host().tiles ? ed.host().tiles->heightAt(e->pl.pts[0] + (e->pl.pts[e->pl.pts.size() - 3] - e->pl.pts[0]) / 2, e->pl.pts[2] + (e->pl.pts[e->pl.pts.size() - 1] - e->pl.pts[2]) / 2) : JS_NAN;
  const std::string height = ground == ground ? metres(bridge ? mid - ground : ground - mid) + " m" : "–";
  stepper(box, host, "ed-structure-deck", tr(host, bridge ? "ed.str.deck" : "ed.str.depth"), height, tr(host, bridge ? "ed.str.lower" : "ed.str.higher"), tr(host, bridge ? "ed.str.higher" : "ed.str.lower"),
          [&ed, bridge, host] {
            ed.liftStructure(bridge ? -0.5 : 0.5);
            redraw(host);
          },
          [&ed, bridge, host] {
            ed.liftStructure(bridge ? 0.5 : -0.5);
            redraw(host);
          });
  // --- 2.6.x maps lane: the deck can be pulled in the picture too (editor/tools/deckdrag.h) ---
  box.append(el("small", "ed-muted ed-structure-deckdrag", tr(host, bridge ? "ed.mp.deckDrag" : "ed.mp.roadDrag")));
  // --- maps lane: end ---
  const double ramp = ed.rampMetres > 0 ? ed.rampMetres : 60;
  stepper(box, host, "ed-structure-ramps", tr(host, "ed.str.ramps"), metres(ramp) + " m", tr(host, "ed.str.shorter"), tr(host, "ed.str.longer"),
          [&ed, ramp, host] {
            ed.setRamps(std::max(10.0, ramp - 10));
            redraw(host);
          },
          [&ed, ramp, host] {
            ed.setRamps(ramp + 10);
            redraw(host);
          });
  const double room = ed.clearanceOf(*e);
  box.append(el("small", "ed-muted ed-structure-room", room == room ? tr(host, "ed.str.clearance", {{"m", metres(room)}}) : tr(host, "ed.str.noCrossing")));
  if (room == room)
    box.append(iconButton("ed-wide ed-structure-fix", "check", tr(host, "ed.str.fix"), "", [&ed, said, host] {
      std::string why;
      if (!ed.clearBeneath(&why)) *said = why == "clear" ? tr(host, "ed.str.isClear") : std::string();
      else said->clear();
      redraw(host);
    }));
  box.append(iconButton("ed-wide ed-danger ed-structure-remove", bridge ? "bridge" : "tunnel", tr(host, bridge ? "ed.str.removeBridge" : "ed.str.removeTunnel"), "", [&ed, said, host] {
    ed.removeStructure();
    said->clear();
    redraw(host);
  }));
  into.append(box);
}

}  // namespace fs::ed
