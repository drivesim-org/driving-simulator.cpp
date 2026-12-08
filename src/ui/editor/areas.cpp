// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/areas.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/schema.h"
#include "editor/tools/area.h"
#include "ui/editor/icons.h"
#include "world/types.h"

namespace fs::ed {

namespace {

using dom::el;

std::vector<double> outlineOf(const Thing& area) {
  std::vector<double> out;
  if (area.record.at("p").isArray())
    for (const Json& v : area.record.at("p").array) out.push_back(v.asNum());
  return out;
}

}  // namespace

AreasPanel::AreasPanel(AreasHost host_) : host(std::move(host_)) {}

std::string AreasPanel::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void AreasPanel::again() {
  if (host.redraw) host.redraw();
}

void AreasPanel::begin() {
  reshaping = false;
  shape.clear();
  drawing = true;
  points.clear();
  message.clear();
  host.editor->select(std::nullopt);
  again();
}

void AreasPanel::cancel() {
  drawing = false;
  points.clear();
  again();
}

void AreasPanel::undoCorner() {
  if (points.size() >= 2) points.resize(points.size() - 2);
  again();
}

double AreasPanel::reach() const {
  const double r = host.reach ? host.reach() : 3;
  return r > 0.5 ? r : 0.5;
}

namespace {

/** how far a place is from the piece of an outline that begins at corner `i` – and where on the piece that is */
double pieceDistance(const std::vector<double>& ring, size_t i, double x, double z, double& px, double& pz) {
  const size_t n = ring.size() / 2, j = (i + 1) % n;
  const double ax = ring[i * 2], az = ring[i * 2 + 1], dx = ring[j * 2] - ax, dz = ring[j * 2 + 1] - az;
  const double l2 = dx * dx + dz * dz;
  const double t = l2 > 0 ? std::max(0.0, std::min(1.0, ((x - ax) * dx + (z - az) * dz) / l2)) : 0;
  px = ax + dx * t;
  pz = az + dz * t;
  return std::hypot(x - px, z - pz);
}

}  // namespace

bool AreasPanel::beginReshape() {
  const Editor& ed = *host.editor;
  if (!ed.selected || ed.selected->kind != "area" || !ed.selected->editable()) return false;
  drawing = false;
  points.clear();
  shape = outlineOf(*ed.selected);
  if (shape.size() < 6) return false;
  reshaping = true;
  corner = -1;
  message.clear();
  again();
  return true;
}

void AreasPanel::cancelReshape() {
  reshaping = false;
  shape.clear();
  corner = -1;
  again();
}

bool AreasPanel::finishReshape() {
  if (!reshaping) return false;
  if (!outlineOk(shape)) {
    message = t("ed.area.need");
    again();
    return false;
  }
  const std::vector<double> outline = shape;
  reshaping = false;
  shape.clear();
  corner = -1;
  message.clear();
  // (an outline that was not changed is no step: the area stays as it is)
  host.editor->setAreaOutline(outline);
  again();
  return true;
}

bool AreasPanel::removeCorner() {
  if (!reshaping || corner < 0 || shape.size() <= 6 || static_cast<size_t>(corner) * 2 + 1 >= shape.size()) return false;
  shape.erase(shape.begin() + corner * 2, shape.begin() + corner * 2 + 2);
  corner = -1;
  again();
  return true;
}

bool AreasPanel::dragged(int phase, double x, double, double z) {
  if (!reshaping) return false;
  const size_t n = shape.size() / 2;
  if (phase == 0) {
    // the corner under the finger (the nearest within a finger's width)
    int best = -1;
    double bestD = reach();
    for (size_t i = 0; i < n; i++) {
      const double d = std::hypot(shape[i * 2] - x, shape[i * 2 + 1] - z);
      if (d <= bestD) {
        bestD = d;
        best = static_cast<int>(i);
      }
    }
    if (best < 0) return false;
    corner = best;
    cornerWas = {shape[static_cast<size_t>(best) * 2], shape[static_cast<size_t>(best) * 2 + 1]};
    return true;
  }
  if (corner < 0 || static_cast<size_t>(corner) >= n) return false;
  const size_t c = static_cast<size_t>(corner) * 2;
  if (phase == 3) {
    shape[c] = cornerWas[0];
    shape[c + 1] = cornerWas[1];
  } else {
    shape[c] = std::round(x * 100) / 100;
    shape[c + 1] = std::round(z * 100) / 100;
  }
  // (while it moves only the lines over the picture follow – they are drawn every picture; the bar when it is put down)
  if (phase != 1) again();
  return true;
}

bool AreasPanel::tapped(double x, double, double z) {
  if (reshaping) {
    // a tap on a corner takes it in hand; one on the line between two makes a corner there; anywhere else lets go
    const size_t n = shape.size() / 2;
    int best = -1;
    double bestD = reach();
    for (size_t i = 0; i < n; i++) {
      const double d = std::hypot(shape[i * 2] - x, shape[i * 2 + 1] - z);
      if (d <= bestD) {
        bestD = d;
        best = static_cast<int>(i);
      }
    }
    if (best < 0) {
      double px = 0, pz = 0, qx = 0, qz = 0;
      int piece = -1;
      bestD = reach();
      for (size_t i = 0; i < n; i++) {
        const double d = pieceDistance(shape, i, x, z, px, pz);
        if (d <= bestD) {
          bestD = d;
          piece = static_cast<int>(i);
          qx = px;
          qz = pz;
        }
      }
      if (piece >= 0 && n < 200) {
        shape.insert(shape.begin() + (piece + 1) * 2, {std::round(qx * 100) / 100, std::round(qz * 100) / 100});
        best = piece + 1;
      }
    }
    corner = best;
    again();
    return true;
  }
  if (!drawing) {
    // (a tap onto the line of an area means the area – what stands on the line is reached through "Things here")
    const std::string selected = host.editor->selected && host.editor->selected->kind == "area" ? host.editor->selected->ref.p : std::string();
    double bestD = reach() * 0.6;
    std::string best;
    double px = 0, pz = 0;
    for (const patch::AreaRule& a : host.editor->areas()) {
      if (a.p.empty() || a.ring.size() < 6) continue;
      for (size_t i = 0; i < a.ring.size() / 2; i++) {
        const double d = pieceDistance(a.ring, i, x, z, px, pz);
        if (d <= bestD) {
          bestD = d;
          best = a.p;
        }
      }
    }
    if (best.empty() || best == selected) return false;
    return host.editor->selectArea(best);
  }
  // (a tap on the corner before is no new corner)
  const size_t n = points.size();
  if (n >= 2 && std::hypot(points[n - 2] - x, points[n - 1] - z) < 0.5) return true;
  points.push_back(std::round(x * 100) / 100);
  points.push_back(std::round(z * 100) / 100);
  again();
  return true;
}

bool AreasPanel::finish() {
  if (!drawing) return false;
  if (!outlineOk(points)) {
    message = t("ed.area.need");
    again();
    return false;
  }
  const std::vector<double> outline = points;
  drawing = false;
  points.clear();
  message.clear();
  // (it begins as an area without a rule: the inspector, which opens with it, is where its rules are given)
  const bool made = host.editor->addArea(outline, Json::makeObject());
  again();
  return made;
}

void AreasPanel::extra(const dom::El& into, const Thing& thing) {
  if (thing.kind == "area" || drawing || reshaping) return;
  const std::string p = host.editor->areaAt(thing.x, thing.z);
  if (p.empty()) return;
  std::string numbers;
  for (const patch::AreaRule& a : host.editor->areas())
    if (a.p == p) numbers = areaNumbers(a.rule);
  into.append(iconButton("ed-wide ed-area-here", "area", t("ed.area.here") + (numbers.empty() ? "" : " · " + numbers), "", [this, p] { host.editor->selectArea(p); }));
}

void AreasPanel::toolBar(const dom::El& into) {
  // (the area went out of the selection some other way: its outline is left as it was)
  if (reshaping && !(host.editor->selected && host.editor->selected->kind == "area")) {
    reshaping = false;
    shape.clear();
    corner = -1;
  }
  if (reshaping) {
    into.append(el("span", "ed-tool-words", message.empty() ? t("ed.area.reshapeHint") : message));
    const dom::El take = iconButton("ed-tool-back ed-area-corner-remove", "delete", "", t("ed.area.removeCorner"), [this] { removeCorner(); });
    take.disabled(corner < 0 || shape.size() <= 6);
    into.append(take, iconButton("ed-done ed-tool-finish", "check", t("ed.finish"), "", [this] { finishReshape(); }),
                iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancelReshape(); }));
    return;
  }
  if (!drawing) return;
  into.append(el("span", "ed-tool-words", message.empty() ? t("ed.area.hint") : message));
  const dom::El back = iconButton("ed-tool-back", "undo", "", t("ed.area.undoCorner"), [this] { undoCorner(); });
  back.disabled(points.empty());
  const dom::El done = iconButton("ed-done ed-tool-finish", "check", t("ed.area.finish"), "", [this] { finish(); });
  done.disabled(points.size() < 6);
  into.append(back, done, iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancel(); }));
}

void AreasPanel::panel(const dom::El& into) {
  into.append(el("h3", "", t("ed.area.title")));
  into.append(iconButton("ed-wide ed-check ed-area-new", "area", t("ed.area.new"), "", [this] { begin(); }));
  const std::vector<patch::AreaRule> areas = host.editor->areas();
  if (areas.empty()) into.append(el("p", "ed-muted", t("ed.area.none")));
  const std::string selected = host.editor->selected && host.editor->selected->kind == "area" ? host.editor->selected->ref.p : std::string();
  for (size_t i = areas.size(); i-- > 0;) {
    const patch::AreaRule& a = areas[i];
    if (a.p.empty()) continue;
    const std::string p = a.p;
    double x = 0, z = 0;
    patch::ringMiddle(a.ring, x, z);
    const std::string numbers = areaNumbers(a.rule);
    const std::string words = t("ed.kind.area") + (numbers.empty() ? "" : " · " + numbers) + " · " + t("ed.area.size", {{"n", std::round(patch::ringArea(a.ring))}});
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-area-item") + (p == selected ? " on" : ""), "goto", words, "", [this, p, x, z] {
      if (host.goTo) host.goTo(x, z);
      host.editor->selectArea(p);
    });
    b.dataset("area", p);
    into.append(b);
  }
}

void AreasPanel::inspector(const dom::El& into, const Thing& area) {
  Editor& ed = *host.editor;
  const Json& rule = area.record.at("rule");
  const std::vector<double> outline = outlineOf(area);
  const World* world = ed.world().world;
  into.append(el("p", "ed-muted ed-area-facts",
                 t("ed.area.size", {{"n", std::round(patch::ringArea(outline))}}) + " · " + t("ed.area.roads", {{"n", static_cast<double>(world ? roadsIn(*world, outline).size() : 0)}})));
  if (!message.empty()) into.append(el("p", "ed-message", message));
  // a row of choices for one rule: each a value, or "nothing said" (null)
  struct Choice {
    Json value;
    std::string words;
  };
  const auto row = [&](const std::string& name, const std::string& label, const std::vector<Choice>& choices) {
    const dom::El r = el("div", "ed-row ed-area-rule");
    r.dataset("rule", name);
    r.append(el("label", "", label));
    const dom::El set = el("div", "ed-choices");
    const Json& now = rule.at(name);
    for (const Choice& c : choices) {
      const bool is = patch::sameValue(now, c.value);
      const Json value = c.value;
      const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", c.words, "", [this, name, value] {
        message.clear();
        host.editor->setAreaRule(name, value);
      });
      b.setAttribute("aria-pressed", is ? "true" : "false");
      set.append(b);
    }
    r.append(set);
    into.append(r);
  };
  row("zone", t("ed.prop.zone"), {{Json(), t("ed.none")}, {Json(30), "30"}, {Json(20), "20"}, {Json(10), "10"}, {Json(7), t("ed.zone.walk")}, {Json(5), "5"}});
  row("urban", t("ed.area.urban"), {{Json(), t("ed.area.asMap")}, {Json(true), t("ed.area.yes")}, {Json(false), t("ed.area.no")}});
  row("lit", t("ed.area.lit"), {{Json(), t("ed.area.asMap")}, {Json(true), t("ed.area.yes")}, {Json(false), t("ed.area.no")}});
  row("traffic", t("ed.area.traffic"), {{Json(), t("ed.area.asSet")}, {Json(0), t("ed.area.amount.none")}, {Json(0.5), t("ed.area.amount.less")}, {Json(2), t("ed.area.amount.more")}});
  row("people", t("ed.area.people"), {{Json(), t("ed.area.asSet")}, {Json(0), t("ed.area.amount.none")}, {Json(0.5), t("ed.area.amount.less")}, {Json(2), t("ed.area.amount.more")}});
  // (the ground itself: no grass – bare earth –, paved … – the tiles' cover raster inside the outline)
  row("cover", t("ed.area.cover"),
      {{Json(), t("ed.area.asMap")}, {Json("bare"), t("ed.cover.bare")}, {Json("paved"), t("ed.cover.paved")}, {Json("asphalt"), t("ed.cover.asphalt")}, {Json("meadow"), t("ed.cover.meadow")}, {Json("grass"), t("ed.cover.grass")}});
  row("roadworks", t("ed.prop.works"), {{Json(), t("ed.sig.out.usual")}, {Json(0), t("ed.sig.out.never")}, {Json(5), t("ed.sig.out.more")}});
  row("out", t("ed.area.out"), {{Json(), t("ed.sig.out.usual")}, {Json(0), t("ed.sig.out.never")}, {Json(4), t("ed.sig.out.more")}, {Json(20), t("ed.sig.out.often")}});
  // who may not use the roads of the area: one switch per kind (the roads' own NoUse bits, world/types.h)
  {
    const int now = rule.at("no").isNumber() ? static_cast<int>(rule.at("no").number) : 0;
    const dom::El set = el("div", "ed-choices ed-area-no");
    const std::pair<int, const char*> KINDS[] = {{NO_PEDESTRIAN, "ed.prop.noPedestrian"}, {NO_ALL, "ed.prop.closed"}, {NO_MOTOR, "ed.prop.noMotor"}, {NO_HGV, "ed.prop.noHgv"}, {NO_BUS, "ed.prop.noBus"}, {NO_BICYCLE, "ed.prop.noBicycle"}, {NO_NOT_BUS, "ed.prop.busOnly"}};
    for (const auto& [bit, key] : KINDS) {
      const bool is = (now & bit) != 0;
      const int to = is ? (now & ~bit) : (now | bit);
      const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), is ? "check" : "", t(key), "", [this, to] {
        message.clear();
        host.editor->setAreaRule("no", to == 0 ? Json() : Json(to));
      });
      b.dataset("no", std::to_string(bit));
      b.setAttribute("role", "switch");
      b.setAttribute("aria-checked", is ? "true" : "false");
      set.append(b);
    }
    into.append(set);
  }
  {
    const bool is = rule.at("trees").isNumber() && rule.at("trees").number == 0;
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-area-trees") + (is ? " on" : ""), is ? "check" : "", t("ed.area.noTrees"), "", [this, is] {
      message.clear();
      host.editor->setAreaRule("trees", is ? Json() : Json(0));
    });
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", is ? "true" : "false");
    into.append(b);
  }
  const dom::El acts = el("div", "ed-actions");
  acts.append(iconButton("ed-wide ed-area-reshape", "edit", t("ed.area.reshape"), "", [this] { beginReshape(); }));
  const dom::El signs = iconButton("ed-wide ed-area-signs", "add", t("ed.area.signs"), "", [this] {
    const int n = host.editor->placeZoneSigns();
    message = n > 0 ? t("ed.area.signsPut", {{"n", static_cast<double>(n)}}) : t("ed.area.signsNone");
    // (the inspector is drawn anew with the message: the selection is the same)
    host.editor->select(host.editor->selected);
  });
  signs.disabled(!(rule.at("zone").isNumber() && rule.at("zone").number > 0));
  acts.append(signs, iconButton("ed-wide ed-danger ed-area-delete", "delete", t("ed.delete"), "", [this] {
                message.clear();
                host.editor->removeArea();
              }));
  into.append(acts);
}

std::vector<ShellOutline> AreasPanel::outlines() const {
  std::vector<ShellOutline> out;
  const Editor& ed = *host.editor;
  const std::string selected = ed.selected && ed.selected->kind == "area" ? ed.selected->ref.p : std::string();
  // (asked every picture: the list is made anew only when the patches changed)
  if (ed.host().patches) cache.sync(*ed.host().patches);
  for (const patch::AreaRule& a : cache.list) {
    ShellOutline o;
    o.xz = a.ring;
    o.closed = true;
    o.active = !a.p.empty() && a.p == selected;
    // (the one whose outline is being changed is drawn as it is being made)
    if (reshaping && o.active) continue;
    out.push_back(std::move(o));
  }
  if (reshaping && shape.size() >= 4) {
    ShellOutline o;
    o.xz = shape;
    o.closed = true;
    o.active = true;
    o.corners = true;
    o.mark = corner;
    out.push_back(std::move(o));
  }
  if (drawing && !points.empty()) {
    ShellOutline o;
    o.xz = points;
    o.closed = points.size() >= 6;
    o.active = true;
    o.corners = true;
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::ed
