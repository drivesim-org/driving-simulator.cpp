// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/roadnet.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/tools/roadline.h"
#include "ui/editor/icons.h"
#include "ui/editor/section.h"
#include "ui/editor/structure.h"

namespace fs::ed {

namespace {

using dom::el;

double rnd2(double v) { return std::round(v * 100) / 100; }

/** how far a place is from the piece of a line (x, y, z, …) that begins at point `i`, and where on it (with its height) */
double pieceDistance(const std::vector<double>& p, size_t i, double x, double z, double& px, double& py, double& pz) {
  const double ax = p[i * 3], ay = p[i * 3 + 1], az = p[i * 3 + 2];
  const double dx = p[i * 3 + 3] - ax, dy = p[i * 3 + 4] - ay, dz = p[i * 3 + 5] - az;
  const double l2 = dx * dx + dz * dz;
  const double t = l2 > 0 ? std::max(0.0, std::min(1.0, ((x - ax) * dx + (z - az) * dz) / l2)) : 0;
  px = ax + dx * t;
  py = ay + dy * t;
  pz = az + dz * t;
  return std::hypot(px - x, pz - z);
}

}  // namespace

RoadNetTool::RoadNetTool(RoadNetHost host_) : host(std::move(host_)) { section = std::make_shared<SectionStrip>(host); }

std::string RoadNetTool::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void RoadNetTool::again() {
  if (host.redraw) host.redraw();
}

double RoadNetTool::reach() const {
  const double r = host.reach ? host.reach() : 3;
  return r > 0.5 ? r : 0.5;
}

bool RoadNetTool::still() const {
  const Editor& ed = *host.editor;
  return ed.selected && ed.selected->kind == "edge" && ed.others.empty();
}

// --- the middle line changed ---------------------------------------------------------------------------------

bool RoadNetTool::beginReshape() {
  Editor& ed = *host.editor;
  if (!still() || !ed.host().map) return false;
  const Edge* e = ed.selected->ref.n >= 0 ? ed.host().map->world.edges[ed.selected->ref.n] : nullptr;
  if (!e || e->pl.pts.size() < 6) return false;
  line = e->pl.pts;
  reshaping = true;
  point = -1;
  // (2.4, lane e) its width, and how far a shift eases over from either end
  width = width0 = std::round(e->width * 100) / 100;
  rampA = shiftRamp(e->cutA);
  rampB = shiftRamp(e->cutB);
  holding = 0;
  again();
  return true;
}

// --- 2.4, lane e: the line moved sideways, a kerb dragged ----------------------------------------------------------

bool RoadNetTool::shiftBy(double d) {
  if (!reshaping || std::abs(d) < 0.005) return false;
  line = shiftedLine(line, d, rampA, rampB);
  point = -1;
  again();
  return true;
}

bool RoadNetTool::kerbBy(int side, double by) {
  if (!reshaping || side == 0 || std::abs(by) < 0.005) return false;
  // (each lane at least 2 m wide)
  const Edge* e = still() && host.editor->host().map ? host.editor->host().map->world.edges[host.editor->selected->ref.n] : nullptr;
  const double least = std::max(2.5, 2.0 * std::max(1, e ? e->lanesF + e->lanesB : 1));
  const KerbMove k = kerbMoved(width, side, by, least);
  if (std::abs(k.width - width) < 0.005) return false;
  width = k.width;
  line = shiftedLine(line, k.shift, rampA, rampB);
  point = -1;
  again();
  return true;
}

void RoadNetTool::cancelReshape() {
  reshaping = false;
  line.clear();
  point = -1;
  again();
}

bool RoadNetTool::finishReshape() {
  if (!reshaping) return false;
  const std::vector<double> to = line;
  reshaping = false;
  line.clear();
  point = -1;
  // (2.4, lane e: a kerb was dragged – the width and the line in one step)
  const bool ok = std::abs(width - width0) >= 0.05 ? host.editor->fitRoad(to, width) : host.editor->reshapeRoad(to);
  again();
  return ok;
}

bool RoadNetTool::removePoint() {
  const size_t n = line.size() / 3;
  if (!reshaping || point <= 0 || static_cast<size_t>(point) >= n - 1 || n <= 2) return false;
  line.erase(line.begin() + point * 3, line.begin() + point * 3 + 3);
  point = -1;
  again();
  return true;
}

// --- a new road ---------------------------------------------------------------------------------------------------

void RoadNetTool::beginNew() {
  reshaping = false;
  line.clear();
  drawing = true;
  points.clear();
  message.clear();
  optsOpen = false;
  host.editor->select(std::nullopt);
  again();
}

void RoadNetTool::cancelNew() {
  drawing = false;
  points.clear();
  message.clear();
  again();
}

void RoadNetTool::undoPoint() {
  if (points.size() >= 2) points.resize(points.size() - 2);
  again();
}

bool RoadNetTool::finishNew() {
  if (!drawing) return false;
  std::string why;
  if (!host.editor->addRoadWith(points, kind, crossingFor(kind, crossing), &why)) {  // (2.4, lane x: and how it meets the roads it crosses)
    message = t("ed.road.short");
    again();
    return false;
  }
  drawing = false;
  points.clear();
  message.clear();
  again();
  return true;
}

bool RoadNetTool::tapped(double x, double y, double z) {
  if (drawing) {
    points.insert(points.end(), {rnd2(x), rnd2(z)});
    message.clear();
    optsOpen = false;  // (v24-fix3: the road is being drawn – its choices fold away)
    again();
    return true;
  }
  (void)y;
  if (!reshaping) return false;
  // a tap on a point takes it in hand; one on the line between two makes a point there; anywhere else lets go
  const size_t n = line.size() / 3;
  int best = -1;
  double bestD = reach();
  for (size_t i = 0; i < n; i++) {
    const double d = std::hypot(line[i * 3] - x, line[i * 3 + 2] - z);
    if (d <= bestD) {
      bestD = d;
      best = static_cast<int>(i);
    }
  }
  if (best < 0) {
    int piece = -1;
    double qx = 0, qy = 0, qz = 0;
    bestD = reach();
    for (size_t i = 0; i + 1 < n; i++) {
      double px = 0, py = 0, pz = 0;
      const double d = pieceDistance(line, i, x, z, px, py, pz);
      if (d <= bestD) {
        bestD = d;
        piece = static_cast<int>(i);
        qx = px;
        qy = py;
        qz = pz;
      }
    }
    if (piece >= 0 && n < 400) {
      line.insert(line.begin() + (piece + 1) * 3, {rnd2(qx), rnd2(qy), rnd2(qz)});
      best = piece + 1;
    }
  }
  point = best;
  again();
  return true;
}

bool RoadNetTool::dragged(int phase, double x, double, double z) {
  if (!reshaping) return false;
  const size_t n = line.size() / 3;
  // --- 2.4, lane e: the line or a kerb in hand – moved sideways with the finger ---
  if (phase != 0 && holding > 0) {
    if (phase == 3) {
      line = held;
      width = heldWidth;
    } else {
      // (how far the finger is now to the side of the line as it was when it took hold)
      const double by = std::round((sideOf(held, x, z) - heldAt) * 20) / 20;
      if (holding == 1) line = shiftedLine(held, by, rampA, rampB);
      else {
        const int side = holding == 2 ? 1 : -1;
        const Edge* e = host.editor->selected && host.editor->host().map ? host.editor->host().map->world.edges[host.editor->selected->ref.n] : nullptr;
        const double least = std::max(2.5, 2.0 * std::max(1, e ? e->lanesF + e->lanesB : 1));
        const KerbMove k = kerbMoved(heldWidth, side, by * side, least);
        width = k.width;
        line = shiftedLine(held, k.shift, rampA, rampB);
      }
    }
    if (phase != 1) {
      holding = 0;
      again();
    }
    return true;
  }
  // --- lane e: end ---
  if (phase == 0) {
    // the point under the finger (its ends stay at the junctions: not those)
    int best = -1;
    double bestD = reach();
    for (size_t i = 1; i + 1 < n; i++) {
      const double d = std::hypot(line[i * 3] - x, line[i * 3 + 2] - z);
      if (d <= bestD) {
        bestD = d;
        best = static_cast<int>(i);
      }
    }
    if (best < 0) {
      // (2.4, lane e: no point under the finger – a kerb, or the line between them: moved sideways)
      const double off = sideOf(line, x, z);
      const double r = reach() * 0.75;
      holding = std::abs(off - width / 2) <= r ? 2 : std::abs(off + width / 2) <= r ? 3 : std::abs(off) < width / 2 ? 1 : 0;
      if (holding == 0) return false;
      held = line;
      heldAt = off;
      heldWidth = width;
      point = -1;
      return true;
    }
    point = best;
    pointWas = {line[static_cast<size_t>(best) * 3], line[static_cast<size_t>(best) * 3 + 1], line[static_cast<size_t>(best) * 3 + 2]};
    return true;
  }
  if (point <= 0 || static_cast<size_t>(point) + 1 >= n) return false;
  const size_t c = static_cast<size_t>(point) * 3;
  if (phase == 3) {
    line[c] = pointWas[0];
    line[c + 2] = pointWas[2];
  } else {
    line[c] = rnd2(x);
    line[c + 2] = rnd2(z);
  }
  // (while it moves only the line over the picture follows; the bar when it is put down)
  if (phase != 1) again();
  return true;
}

void RoadNetTool::toolBar(const dom::El& into) {
  // (the road went out of the selection some other way: its line is left as it was)
  if (reshaping && !still()) {
    reshaping = false;
    line.clear();
    point = -1;
  }
  if (drawing) {
    into.append(el("span", "ed-tool-words", message.empty() ? newRoadHint(host, kind, crossing) : message));
    // (v24-fix3: the choices folded into one button that says them – opened, the bar took more than half of a phone
    //  held upright; a tap on the ground folds them again)
    {
      std::string said = t("ed.road.kind." + kind);
      if (kind == "motorway") said += " · " + t("ed.road.lanesN", {{"n", static_cast<double>(host.editor->motorwayLanes)}});
      said += " · " + t("ed.road.crossing." + crossingFor(kind, crossing));
      const dom::El opts = iconButton(std::string("ed-choice ed-road-opts") + (optsOpen ? " on" : ""), optsOpen ? "up" : "down", said, "", [this] {
        optsOpen = !optsOpen;
        again();
      });
      opts.setAttribute("aria-expanded", optsOpen ? "true" : "false");
      into.append(opts);
    }
    if (optsOpen) {
      // the kind of road it is to be
      const dom::El kinds = el("div", "ed-choices ed-road-kinds");
      for (const std::string& k : Editor::roadKinds())
        kinds.append(iconButton(std::string("ed-choice") + (k == kind ? " on" : ""), "", t("ed.road.kind." + k), "", [this, k] {
          kind = k;
          again();
        }));
      into.append(kinds);
      // (2.4, lane x – N1: a motorway's lanes; a junction, a bridge or a tunnel where it crosses a road)
      newRoadChoices(into, host, kind, crossing, [this] { again(); });
    }
    const dom::El back = iconButton("ed-tool-back", "undo", "", t("ed.road.undoPoint"), [this] { undoPoint(); });
    back.disabled(points.empty());
    const dom::El done = iconButton("ed-done ed-tool-finish", "check", t("ed.finish"), "", [this] { finishNew(); });
    done.disabled(points.size() < 4);
    into.append(back, done, iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancelNew(); }));
    return;
  }
  if (!reshaping) return;
  into.append(el("span", "ed-tool-words", t("ed.road.lineHint")));
  // (2.4, lane e) the whole line to the left or the right of its arrow; how wide it is now (its kerbs are dragged onto the picture)
  into.append(iconButton("ed-tool-back ed-road-shiftL", "left", "", t("ed.road.shiftLeft"), [this] { shiftBy(0.25); }),
              iconButton("ed-tool-back ed-road-shiftR", "right", "", t("ed.road.shiftRight"), [this] { shiftBy(-0.25); }),
              el("span", "ed-tool-words ed-road-width", t("ed.road.widthNow", {{"w", jsNumberText(std::round(width * 100) / 100)}})));
  const dom::El take = iconButton("ed-tool-back ed-road-point-remove", "delete", "", t("ed.road.removePoint"), [this] { removePoint(); });
  const size_t n = line.size() / 3;
  take.disabled(point <= 0 || static_cast<size_t>(point) + 1 >= n);
  into.append(take, iconButton("ed-done ed-tool-finish", "check", t("ed.finish"), "", [this] { finishReshape(); }),
              iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancelReshape(); }));
}

std::vector<ShellOutline> RoadNetTool::outlines() const {
  std::vector<ShellOutline> out;
  if (drawing && !points.empty()) {
    ShellOutline o;
    o.xz = points;
    o.closed = false;
    o.active = true;
    o.corners = true;
    out.push_back(std::move(o));
    return out;
  }
  if (!reshaping) return out;
  ShellOutline o;
  for (size_t i = 0; i + 2 < line.size(); i += 3) o.xz.insert(o.xz.end(), {line[i], line[i + 2]});
  o.closed = false;
  o.active = true;
  o.corners = true;
  o.mark = point;
  out.push_back(std::move(o));
  // (2.4, lane e) its kerbs, to be dragged onto the picture
  if (line.size() >= 6 && width > 0)
    for (const double side : {1.0, -1.0}) {
      ShellOutline k;
      k.xz = kerbLine(line, side * width / 2);
      k.closed = false;
      k.dashed = true;
      out.push_back(std::move(k));
    }
  return out;
}

// --- the inspector of a road -----------------------------------------------------------------------------------

void RoadNetTool::inspector(const dom::El& into, const Thing& thing) {
  Editor& ed = *host.editor;
  if (thing.kind != "edge" || !thing.editable() || !ed.host().map || !ed.host().map->pieces) return;
  // the section strip: at the top of the sheet, under its head
  {
    const dom::El strip = el("div", "ed-sec-wrap");
    section->draw(strip, thing);
    const dom::El head = into.querySelector(".ed-head");
    const dom::El next = head ? head.nextElementSibling() : dom::El();
    if (next) into.insertBefore(strip, next);
    else into.append(strip);
  }
  const dom::El acts = el("div", "ed-actions ed-road-structure");
  const Edge* e = ed.others.empty() && thing.ref.n >= 0 ? ed.host().map->world.edges[thing.ref.n] : nullptr;
  // (a message of the last action stays with the road it was about)
  if (messageFor != thing.ref.n) message.clear();
  if (e) {
    acts.append(iconButton("ed-wide ed-road-line", "reshape", t("ed.road.line"), "", [this] { beginReshape(); }));
    // cut where it was tapped (not at an end: there is a junction)
    PolyProjection at;
    projectOnPolyline(e->pl, thing.x, thing.z, at);
    if (at.s >= 1 && at.s <= e->len - 1) {
      const double x = thing.x, z = thing.z;
      acts.append(iconButton("ed-wide ed-road-split", "cut", t("ed.road.split"), "", [this, x, z] { host.editor->splitRoad(x, z); }));
    }
    // at either end: joined with the road beyond (a junction of two roads); one junction with another near by
    for (int end = 0; end < 2; end++) {
      const Node* n = end == 0 ? e->a : e->b;
      if (!n || n->stub) continue;
      const int id = n->id;
      if (n->arms.size() == 2 && n->arms[0]->edge != n->arms[1]->edge)
        acts.append(iconButton(std::string("ed-wide ed-road-join") + (end ? "B" : "A"), "join", t(end ? "ed.road.joinB" : "ed.road.joinA"), "", [this, id] { host.editor->joinAt(id); }));
      const int other = ed.weldCandidate(id, 25);
      if (other >= 0)
        acts.append(iconButton(std::string("ed-wide ed-road-weld") + (end ? "B" : "A"), "weld", t(end ? "ed.road.weldB" : "ed.road.weldA"), "", [this, id, other] { host.editor->weldNodes(id, other); }));
    }
    // a carriageway of a dual road: both made one road – the separation goes
    if (ed.carriagewayPartner(e->id) >= 0) {
      const int road = e->id;
      acts.append(iconButton("ed-wide ed-road-merge", "merge", t("ed.road.merge"), "", [this, road] {
        std::string why;
        if (!host.editor->mergeCarriageways(&why)) {
          message = why == "ends" ? t("ed.road.mergeEnds") : std::string();
          messageFor = road;
          again();
        }
      }));
    }
  }
  acts.append(iconButton("ed-wide ed-danger ed-road-delete", "delete", t("ed.road.delete"), "", [this] { host.editor->deleteRoads(); }));
  into.append(acts);
  // (2.4, lane x – N2: a bridge or a tunnel made of it, its deck and ramps)
  if (e) structureRows(into, host, thing, message);
  if (!message.empty()) into.append(el("p", "ed-muted ed-road-message", message));
}

}  // namespace fs::ed
