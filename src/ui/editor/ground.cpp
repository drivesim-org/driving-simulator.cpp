// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/ground.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/tools/area.h"
#include "editor/tools/footpath.h"
#include "editor/tools/parking.h"
#include "patch/parking.h"
#include "ui/editor/icons.h"
#include "world/tilefmt.h"
#include "world/types.h"

namespace fs::ed {

namespace {

using dom::el;

constexpr double PI_ = 3.141592653589793;

std::vector<double> outlineOf(const Thing& area) {
  std::vector<double> out;
  if (area.record.at("p").isArray())
    for (const Json& v : area.record.at("p").array) out.push_back(v.asNum());
  return out;
}

/** a number as the page writes it: up to one decimal */
std::string num(double v) { return jsNumberText(std::round(v * 10) / 10); }

/** the surfaces a footway can have: a ground material and its text */
const std::vector<std::pair<int, std::string>>& surfaces() {
  static const auto* list = new std::vector<std::pair<int, std::string>>{
      {GM_PAVING, "ed.path.surf.paving"}, {GM_SIDEWALK, "ed.path.surf.slabs"}, {GM_ASPHALT_OLD, "ed.cover.asphalt"},
      {GM_SETT, "ed.path.surf.sett"},     {GM_GRAVEL, "ed.path.surf.gravel"}, {GM_PATH, "ed.path.surf.earth"}};
  return *list;
}

}  // namespace

GroundUi::GroundUi(GroundUiHost host_) : host(std::move(host_)) {}

std::string GroundUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void GroundUi::again() {
  if (host.redraw) host.redraw();
}

double GroundUi::reach() const {
  const double r = host.reach ? host.reach() : 3;
  return r > 0.5 ? r : 0.5;
}

template <class V>
void GroundUi::choices(const dom::El& into, const std::string& cls, const std::string& label, const std::vector<std::pair<V, std::string>>& list, const V& now,
                       const std::function<void(const V&)>& press) {
  const dom::El r = el("div", "ed-row " + cls);
  r.append(el("label", "", label));
  const dom::El set = el("div", "ed-choices");
  for (const auto& [value, words] : list) {
    const bool is = value == now;
    const V v = value;
    const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", words, "", [press, v] { press(v); });
    b.setAttribute("aria-pressed", is ? "true" : "false");
    set.append(b);
  }
  r.append(set);
  into.append(r);
}

void GroundUi::stepper(const dom::El& into, const std::string& cls, const std::string& label, const std::string& value, std::function<void()> less, std::function<void()> more,
                       bool canLess, bool canMore) {
  const dom::El r = el("div", "ed-row " + cls);
  r.append(el("label", "", label));
  const dom::El set = el("div", "ed-choices");
  const dom::El minus = iconButton("ed-choice ed-less", "down", "", t("ed.ground.less"), std::move(less));
  minus.disabled(!canLess);
  const dom::El plus = iconButton("ed-choice ed-more", "up", "", t("ed.ground.more"), std::move(more));
  plus.disabled(!canMore);
  set.append(minus, el("span", "ed-value", value), plus);
  r.append(set);
  into.append(r);
}

// --- the tools ------------------------------------------------------------------------------------------------------

void GroundUi::begin(const std::string& what) {
  tool = what;
  points.clear();
  message.clear();
  host.editor->select(std::nullopt);
  again();
}

void GroundUi::cancel() {
  tool.clear();
  points.clear();
  message.clear();
  again();
}

void GroundUi::undoPoint() {
  if (points.size() >= 2) points.resize(points.size() - 2);
  again();
}

bool GroundUi::finish() {
  Editor& ed = *host.editor;
  bool made = false;
  std::string why;
  if (tool == "parking" || tool == "nopeople" || tool == "cover") {
    if (!outlineOk(points)) {
      message = t("ed.area.need");
      again();
      return false;
    }
    Json rule = Json::makeObject();
    if (tool == "parking") rule.set("parking", parkingRule(bayKind, angle, false));
    else if (tool == "nopeople") rule.set("no", Json(static_cast<int>(NO_PEDESTRIAN)));
    else rule.set("cover", Json(cover));
    made = ed.addArea(points, rule);
  } else if (tool == "path" || tool == "pavement") {
    if (points.size() < 4) {
      message = t("ed.path.need");
      again();
      return false;
    }
    const int mat = pathMaterial >= 0 ? pathMaterial : tool == "pavement" ? GM_SIDEWALK : GM_PAVING;
    made = ed.addFootpath(points, pathWidth, mat, &why);
    if (!made) {
      message = t(why == "short" ? "ed.path.need" : "ed.path.cannot");
      again();
      return false;
    }
  } else if (tool == "paint") {
    // (painting ends: each stroke was a step of its own already)
    made = true;
  } else {
    return false;
  }
  tool.clear();
  points.clear();
  message.clear();
  again();
  return made;
}

bool GroundUi::tapped(double x, double, double z) {
  if (tool.empty()) return false;
  Editor& ed = *host.editor;
  if (tool == "bay") {
    const World* w = ed.world().world;
    const std::vector<double> outline = bayOutline(w, x, z, bayKind, host.viewYaw ? host.viewYaw() : 0);
    Json rule = Json::makeObject();
    rule.set("parking", parkingRule(bayKind, 0, true));
    // (the tool stays armed: another bay is a tap away)
    ed.addArea(outline, rule);
    message.clear();
    again();
    return true;
  }
  if (tool == "paint") {
    // a dab of the brush
    ed.paintCover({x, z}, brush, cover);
    again();
    return true;
  }
  // a corner, or a place of the way (not the one before again)
  const size_t n = points.size();
  if (n >= 2 && std::hypot(points[n - 2] - x, points[n - 1] - z) < 0.5) return true;
  points.push_back(std::round(x * 100) / 100);
  points.push_back(std::round(z * 100) / 100);
  again();
  return true;
}

bool GroundUi::dragged(int phase, double x, double, double z) {
  if (tool != "paint") return false;
  if (phase == 0) {
    points = {x, z};
    return true;
  }
  if (phase == 3) {
    points.clear();
    again();
    return true;
  }
  if (phase == 1) {
    const size_t n = points.size();
    if (n >= 2 && std::hypot(points[n - 2] - x, points[n - 1] - z) < std::max(0.3, brush / 4)) return true;
    points.push_back(std::round(x * 100) / 100);
    points.push_back(std::round(z * 100) / 100);
    return true;
  }
  // (lifted: the stroke becomes the ground's cover)
  points.push_back(std::round(x * 100) / 100);
  points.push_back(std::round(z * 100) / 100);
  const std::vector<double> stroke = points;
  points.clear();
  host.editor->paintCover(stroke, brush, cover);
  again();
  return true;
}

void GroundUi::toolBar(const dom::El& into) {
  if (tool.empty()) return;
  const std::string hint = tool == "bay"         ? "ed.park.bayHint"
                           : tool == "parking"   ? "ed.park.hint"
                           : tool == "paint"     ? "ed.ground.paintHint"
                           : tool == "cover"     ? "ed.area.hint"
                           : tool == "nopeople"  ? "ed.area.hint"
                                                 : "ed.path.hint";
  into.append(el("span", "ed-tool-words ed-ground-words", message.empty() ? t(hint) : message));
  if (tool == "bay" || tool == "paint") {
    into.append(iconButton("ed-done ed-tool-finish", "check", t("ed.finish"), "", [this] { finish(); }));
    return;
  }
  const bool line = tool == "path" || tool == "pavement";
  const dom::El back = iconButton("ed-tool-back", "undo", "", t("ed.area.undoCorner"), [this] { undoPoint(); });
  back.disabled(points.empty());
  const dom::El done = iconButton("ed-done ed-tool-finish", "check", t("ed.finish"), "", [this] { finish(); });
  done.disabled(points.size() < (line ? 4u : 6u));
  into.append(back, done, iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancel(); }));
}

// --- the panels -----------------------------------------------------------------------------------------------------

void GroundUi::parkingPanel(const dom::El& into) {
  into.append(el("h3", "", t("ed.park.title")));
  choices<std::string>(into, "ed-park-kind", t("ed.park.kind"), {{"car", t("ed.park.car")}, {"bus", t("ed.park.bus")}, {"disabled", t("ed.park.disabled")}}, bayKind,
                       [this](const std::string& v) {
                         bayKind = v;
                         again();
                       });
  choices<int>(into, "ed-park-angle", t("ed.park.angle"), {{90, t("ed.park.side")}, {60, t("ed.park.slant")}, {0, t("ed.park.along")}}, angle, [this](const int& v) {
    angle = v;
    again();
  });
  into.append(iconButton("ed-wide ed-check ed-park-new", "parking", t("ed.park.new"), "", [this] { begin("parking"); }),
              iconButton("ed-wide ed-check ed-park-bay", "add", t("ed.park.bay"), "", [this] { begin("bay"); }));
  bool any = false;
  for (const patch::AreaRule& a : host.editor->areas()) {
    if (a.p.empty() || !patch::isParking(a.rule)) continue;
    any = true;
    const std::string p = a.p;
    double x = 0, z = 0;
    patch::ringMiddle(a.ring, x, z);
    const std::array<int, 3> n = bayCounts(a.ring, a.rule.at("parking"));
    const std::string words = t("ed.park.bays", {{"n", static_cast<double>(n[0] + n[1] + n[2])}}) + " · " + t("ed.park." + a.rule.at("parking").at("kind").asStr());
    const dom::El b = iconButton("ed-wide ed-check ed-park-item", "goto", words, "", [this, p, x, z] {
      if (host.goTo) host.goTo(x, z);
      host.editor->selectArea(p);
    });
    b.dataset("area", p);
    into.append(b);
  }
  if (!any) into.append(el("p", "ed-muted", t("ed.park.none")));
}

void GroundUi::pathsPanel(const dom::El& into) {
  into.append(el("h3", "", t("ed.path.title")));
  std::vector<std::pair<int, std::string>> widths;
  for (const int w : {20, 25, 30, 40, 50}) widths.emplace_back(w, num(w / 10.0) + " m");
  choices<int>(into, "ed-path-width", t("ed.path.width"), widths, static_cast<int>(std::lround(pathWidth * 10)), [this](const int& v) {
    pathWidth = v / 10.0;
    again();
  });
  std::vector<std::pair<int, std::string>> surf = {{-1, t("ed.path.surf.usual")}};
  for (const auto& [m, key] : surfaces()) surf.emplace_back(m, t(key));
  choices<int>(into, "ed-path-surf", t("ed.path.surface"), surf, pathMaterial, [this](const int& v) {
    pathMaterial = v;
    again();
  });
  into.append(iconButton("ed-wide ed-check ed-path-new", "path", t("ed.path.new"), "", [this] { begin("path"); }),
              iconButton("ed-wide ed-check ed-pavement-new", "path", t("ed.path.newPavement"), "", [this] { begin("pavement"); }),
              iconButton("ed-wide ed-check ed-nopeople-new", "area", t("ed.path.noPeople"), "", [this] { begin("nopeople"); }));
  into.append(el("p", "ed-muted", t("ed.path.tapHint")));
}

void GroundUi::groundPanel(const dom::El& into) {
  into.append(el("h3", "", t("ed.ground.title")));
  choices<std::string>(into, "ed-ground-cover", t("ed.area.cover"),
                       {{"bare", t("ed.cover.bare")}, {"grass", t("ed.cover.grass")}, {"meadow", t("ed.cover.meadow")}, {"paved", t("ed.cover.paved")}, {"asphalt", t("ed.cover.asphalt")}, {"gravel", t("ed.path.surf.gravel")}},
                       cover, [this](const std::string& v) {
                         cover = v;
                         again();
                       });
  std::vector<std::pair<int, std::string>> brushes;
  for (const int b : {2, 4, 8, 16}) brushes.emplace_back(b, num(b) + " m");
  choices<int>(into, "ed-ground-brush", t("ed.ground.brush"), brushes, static_cast<int>(std::lround(brush)), [this](const int& v) {
    brush = v;
    again();
  });
  into.append(iconButton("ed-wide ed-check ed-ground-paint", "brush", t("ed.ground.paint"), "", [this] { begin("paint"); }),
              iconButton("ed-wide ed-check ed-ground-outline", "area", t("ed.ground.outline"), "", [this] { begin("cover"); }));
}

// --- the inspectors -------------------------------------------------------------------------------------------------

void GroundUi::areaInspector(const dom::El& into, const Thing& area) {
  const Json& rule = area.record.at("rule");
  if (!patch::isParking(rule)) {
    if (host.areaInspector) host.areaInspector(into, area);
    return;
  }
  Editor& ed = *host.editor;
  const Json& pk = rule.at("parking");
  const std::vector<double> ring = outlineOf(area);
  const bool one = pk.at("one").isBool() && pk.at("one").boolean;
  const std::array<int, 3> n = bayCounts(ring, pk);
  into.append(el("p", "ed-park-head", t(one ? "ed.park.oneTitle" : "ed.park.title")));
  std::string facts = t("ed.park.bays", {{"n", static_cast<double>(n[0] + n[1] + n[2])}});
  if (n[2] > 0) facts += " · " + t("ed.park.nDisabled", {{"n", static_cast<double>(n[2])}});
  if (n[1] > 0) facts += " · " + t("ed.park.nBus", {{"n", static_cast<double>(n[1])}});
  into.append(el("p", "ed-muted ed-park-facts", facts));
  if (!message.empty()) into.append(el("p", "ed-message", message));
  const std::string kind = pk.at("kind").isString() ? pk.at("kind").str : "car";
  // (2.6, lane s: a field no bay fits in says so – it used to stay empty without a word – and offers what does fit)
  if (!one && n[0] + n[1] + n[2] == 0) {
    const dom::El note = el("p", "ed-message ed-park-small", t("ed.s26.park.small"));
    note.setAttribute("role", "status");
    into.append(note);
    const dom::El offers = el("div", "ed-actions ed-park-offers");
    if (!(pk.at("angle").isNumber() && pk.at("angle").number < 1))
      offers.append(iconButton("ed-wide ed-park-try-along", "parking", t("ed.park.along"), "", [this] { host.editor->setParking("angle", Json(0)); }));
    offers.append(iconButton("ed-wide ed-park-make-one", "parking", t("ed.s26.park.one"), "", [this] { host.editor->setParking("one", Json(true)); }));
    into.append(offers);
  }
  choices<std::string>(into, "ed-park-kind", t("ed.park.kind"), {{"car", t("ed.park.car")}, {"bus", t("ed.park.bus")}, {"disabled", t("ed.park.disabled")}}, kind,
                       [this](const std::string& v) { host.editor->setParking("kind", Json(v)); });
  if (!one) {
    const int a = pk.at("angle").isNumber() ? static_cast<int>(pk.at("angle").number) : 90;
    choices<int>(into, "ed-park-angle", t("ed.park.angle"), {{90, t("ed.park.side")}, {60, t("ed.park.slant")}, {0, t("ed.park.along")}}, a,
                 [this](const int& v) { host.editor->setParking("angle", Json(v)); });
    if (kind == "car") {
      const int dis = pk.at("dis").isNumber() ? static_cast<int>(pk.at("dis").number) : 0;
      stepper(
          into, "ed-park-dis", t("ed.park.disabled"), std::to_string(n[2]), [this, dis] { host.editor->setParking("dis", dis > 1 ? Json(std::min(dis, 999) - 1) : Json()); },
          [this, dis, n] { host.editor->setParking("dis", Json(std::max(dis, n[2]) + 1)); }, dis > 0, n[0] > 0);
    }
  }
  {
    const double q = pk.at("q").isNumber() ? pk.at("q").number : 0.6;
    std::vector<std::pair<int, std::string>> shares = {{0, t("ed.area.amount.none")}, {30, t("ed.park.few")}, {60, t("ed.park.half")}, {90, t("ed.park.most")}, {100, t("ed.park.full")}};
    choices<int>(into, "ed-park-cars", t("ed.park.cars"), shares, static_cast<int>(std::lround(q * 100)), [this](const int& v) { host.editor->setParking("q", v == 60 ? Json() : Json(v / 100.0)); });
  }
  {
    const bool lines = !(pk.at("lines").isBool() && !pk.at("lines").boolean);
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-park-lines") + (lines ? " on" : ""), lines ? "check" : "", t("ed.park.lines"), "", [this, lines] {
      host.editor->setParking("lines", lines ? Json(false) : Json());
    });
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", lines ? "true" : "false");
    into.append(b);
  }
  const dom::El acts = el("div", "ed-actions");
  if (!one) {
    // the rows the other way: a quarter turn from the way they run now
    double dir = 0;
    if (pk.at("dir").isNumber()) {
      dir = pk.at("dir").number;
    } else {
      double best = -1;
      const size_t c = ring.size() / 2;
      for (size_t i = 0; i < c; i++) {
        const size_t j = (i + 1) % c;
        const double dx = ring[j * 2] - ring[i * 2], dz = ring[j * 2 + 1] - ring[i * 2 + 1];
        if (std::hypot(dx, dz) > best + 1e-9) {
          best = std::hypot(dx, dz);
          dir = std::atan2(dz, dx);
        }
      }
    }
    const double turned = std::round(std::fmod(dir + PI_ / 2, 2 * PI_) * 10000) / 10000;
    acts.append(iconButton("ed-wide ed-park-turn", "redo", t("ed.park.turn"), "", [this, turned] { host.editor->setParking("dir", Json(turned)); }));
  }
  acts.append(iconButton("ed-wide ed-park-reshape", "edit", t("ed.area.reshape"), "", [this] {
    if (host.reshape) host.reshape();
  }));
  acts.append(iconButton("ed-wide ed-danger ed-park-delete", "delete", t("ed.delete"), "", [this] {
    message.clear();
    host.editor->removeArea();
  }));
  into.append(acts);
  (void)ed;
}

void GroundUi::pathInspector(const dom::El& into, const Thing& path) {
  const Json& r = path.record;
  into.append(el("p", "ed-muted ed-path-facts", t("ed.path.widthIs", {{"n", num(r.at("w").asNum())}}) + " · " + t("ed.path.lengthIs", {{"n", num(r.at("len").asNum())}})));
  if (!message.empty()) into.append(el("p", "ed-message", message));
  into.append(el("p", "ed-muted", t("ed.path.baked")));
  const dom::El acts = el("div", "ed-actions");
  acts.append(iconButton("ed-wide ed-path-replace", "edit", t("ed.path.replace"), "", [this] {
                std::string why;
                message = host.editor->replacePath(&why) ? t("ed.path.replaced") : t("ed.path.cannot");
                again();
              }),
              iconButton("ed-wide ed-danger ed-path-delete", "delete", t("ed.delete"), "", [this] {
                message.clear();
                host.editor->removePath();
              }));
  into.append(acts);
}

void GroundUi::roadExtra(const dom::El& into, const Thing& road) {
  if (road.kind != "edge" || !road.editable()) return;
  const World* w = host.editor->world().world;
  const Edge* e = w && road.ref.n >= 0 ? w->edges[road.ref.n] : nullptr;
  if (!e || !isFootpath(*e)) return;
  const double width = footpathWidth(*e);
  const int mat = footpathMaterial(*e);
  into.append(el("p", "ed-park-head", t("ed.path.footway")));
  stepper(
      into, "ed-path-w", t("ed.path.width"), num(width) + " m", [this, width] { host.editor->setFootpaths(width - 0.5, std::nullopt); },
      [this, width] { host.editor->setFootpaths(width + 0.5, std::nullopt); }, width > 2.05, width < 11.95);
  std::vector<std::pair<int, std::string>> surf;
  for (const auto& [m, key] : surfaces()) surf.emplace_back(m, t(key));
  choices<int>(into, "ed-path-surf", t("ed.path.surface"), surf, mat, [this](const int& v) { host.editor->setFootpaths(std::nullopt, v); });
}

std::vector<ShellOutline> GroundUi::outlines() const {
  std::vector<ShellOutline> out;
  if (tool.empty() || points.empty()) return out;
  ShellOutline o;
  o.active = true;
  if (tool == "paint") {
    o.xz = strokeOutline(points, brush);
    o.closed = true;
  } else {
    o.xz = points;
    o.closed = (tool == "parking" || tool == "nopeople" || tool == "cover") && points.size() >= 6;
    o.corners = true;
  }
  if (o.xz.size() >= 2) out.push_back(std::move(o));
  return out;
}

}  // namespace fs::ed
