// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/terrain.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "core/js.h"
#include "editor/tools/area.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

std::string num(double v) { return jsNumberText(std::round(v * 10) / 10); }

/** a row of choices: label, each value with its words, which is on, what a press does */
template <class V>
void choices(const dom::El& into, const std::string& cls, const std::string& label, const std::vector<std::pair<V, std::string>>& list, const V& now, const std::function<void(const V&)>& press) {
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

}  // namespace

TerrainUi::TerrainUi(TerrainUiHost host_) : host(std::move(host_)) {}

std::string TerrainUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void TerrainUi::again() {
  if (host.redraw) host.redraw();
}

void TerrainUi::begin(const std::string& what) {
  if (stroke_) stroke_->revert();
  stroke_.reset();
  previewAt.clear();  // (2.6 lane n)
  tool = what;
  points.clear();
  message.clear();
  again();
}

void TerrainUi::cancel() {
  if (stroke_) stroke_->revert();
  stroke_.reset();
  previewAt.clear();  // (2.6 lane n)
  tool.clear();
  points.clear();
  message.clear();
  again();
}

std::vector<const Edge*> TerrainUi::followers(const std::vector<double>& box) const {
  std::vector<const Edge*> out;
  if (!follow) return out;
  out = selectedRoads(*host.editor);
  if (!out.empty() || box.size() < 4) return out;
  // (none selected: every road the change reaches)
  const World* w = host.editor->world().world;
  if (!w) return out;
  w->edgesInBox(box[0], box[1], box[2], box[3], [&](const Edge& e) {
    if ((e.flags & (EF_BRIDGE | EF_TUNNEL)) == 0) out.push_back(&e);
  });
  return out;
}

RoadKeep TerrainUi::keepFor(double minX, double minZ, double maxX, double maxZ) const {
  const World* w = host.editor->world().world;
  // (2.6 lane n: the houses keep their ground – their walls are not moved by a change of heights)
  const auto withHouses = [&](RoadKeep keep) {
    keep.keepHouses(host.editor->world().tiles, minX, minZ, maxX, maxZ);
    return keep;
  };
  if (!follow) return withHouses(RoadKeep(w, minX, minZ, maxX, maxZ));
  std::unordered_set<int> ids;
  for (const Edge* e : selectedRoads(*host.editor)) ids.insert(e->id);
  return withHouses(RoadKeep(w, minX, minZ, maxX, maxZ, ids, ids.empty()));
}

void TerrainUi::dab(double x, double z) {
  if (!stroke_) return;
  TileManager* tiles = host.editor->world().tiles;
  if (!tiles) return;
  const double r = brush.radius;
  const RoadKeep keep = keepFor(x - r, z - r, x + r, z + r);
  TerrainBrush b = brush;
  if (b.tool == "flatten") b.height = strokeHeight_;
  stroke_->change(x - r, z - r, x + r, z + r, [&](double px, double pz, double y) {
    const double d = std::hypot(px - x, pz - z);
    if (d >= r) return 0.0;
    double around = JS_NAN;
    if (b.tool == "smooth") {
      // (the mean of the ground round it, a grid step away: the tiles' own 5 m)
      double sum = 0;
      int n = 0;
      for (const auto& [dx, dz] : {std::pair{5.0, 0.0}, std::pair{-5.0, 0.0}, std::pair{0.0, 5.0}, std::pair{0.0, -5.0}}) {
        const double h = tiles->heightAt(px + dx, pz + dz);
        if (h == h) {
          sum += h;
          n++;
        }
      }
      if (n) around = sum / n;
    }
    return brushDelta(b, d, y, around, keep.weight(px, pz));
  });
}

bool TerrainUi::commit(TerrainChange& change) {
  const std::vector<double> box = change.box();
  if (box.empty()) {
    message = t("ed.ter.nothing");
    return false;
  }
  const bool ok = commitTerrain(*host.editor, change, followers(box));
  if (!ok) {
    change.revert();
    message = t("ed.ter.nothing");
  } else {
    message.clear();
  }
  return ok;
}

bool TerrainUi::finish() {
  if (tool == "outline") {
    if (!outlineOk(points)) {
      message = t("ed.area.need");
      again();
      return false;
    }
    TileManager* tiles = host.editor->world().tiles;
    double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
    for (size_t i = 0; i + 1 < points.size(); i += 2) {
      x0 = std::min(x0, points[i]);
      x1 = std::max(x1, points[i]);
      z0 = std::min(z0, points[i + 1]);
      z1 = std::max(z1, points[i + 1]);
    }
    const double depth = ringDepth(points);
    const RoadKeep keep = keepFor(x0, z0, x1, z1);
    TerrainChange change(tiles);
    const std::vector<double> ring = points;
    change.change(x0, z0, x1, z1, [&](double x, double z, double) { return outlineHillAt(ring, x, z, peak, depth) * keep.weight(x, z); });
    const bool ok = commit(change);
    if (ok) {
      tool.clear();
      points.clear();
    }
    again();
    return ok;
  }
  // --- 2.6 lane n --- (a mountain shown: made a step)
  if (tool == "mountain" && stroke_ && !previewAt.empty()) {
    const bool ok = commit(*stroke_);
    stroke_.reset();
    previewAt.clear();
    if (ok) {
      // (the next one another mountain)
      seed++;
      tool.clear();
    }
    again();
    return ok;
  }
  // --- lane n: end ---
  // (the brush, the mountain: put down)
  if (stroke_) stroke_->revert();
  stroke_.reset();
  tool.clear();
  points.clear();
  message.clear();
  again();
  return true;
}

bool TerrainUi::tapped(double x, double, double z) {
  if (tool.empty()) return false;
  Editor& ed = *host.editor;
  TileManager* tiles = ed.world().tiles;
  if (!tiles) return true;
  if (tool == "pick") {
    const double h = tiles->heightAt(x, z);
    if (h == h) {
      brush.height = std::round(h * 100) / 100;
      brush.tool = "flatten";
      tool = "brush";
      message.clear();
    }
    again();
    return true;
  }
  if (tool == "brush") {
    // a dab
    stroke_ = std::make_unique<TerrainChange>(tiles);
    strokeHeight_ = brush.height == brush.height ? brush.height : tiles->heightAt(x, z);
    dab(x, z);
    commit(*stroke_);
    stroke_.reset();
    again();
    return true;
  }
  if (tool == "mountain") {
    // --- 2.6 lane n --- (shown first: in the ground, not yet a step – the tool's bar makes it, or a tap moves it)
    previewAt = {std::round(x * 100) / 100, std::round(z * 100) / 100};
    previewAgain();
    again();
    return true;
    // --- lane n: end ---
  }
  if (tool == "ramp") {
    if (points.size() < 2) {
      points = {std::round(x * 100) / 100, std::round(z * 100) / 100};
      again();
      return true;
    }
    const double ax = points[0], az = points[1];
    const double ha = tiles->heightAt(ax, az), hb = tiles->heightAt(x, z);
    if (!(ha == ha) || !(hb == hb) || std::hypot(x - ax, z - az) < 2) {
      message = t("ed.ter.nothing");
      again();
      return true;
    }
    const double width = brush.radius * 2, blend = std::max(4.0, brush.radius);
    const double pad = width / 2 + blend;
    const double x0 = std::min(ax, x) - pad, x1 = std::max(ax, x) + pad, z0 = std::min(az, z) - pad, z1 = std::max(az, z) + pad;
    const RoadKeep keep = keepFor(x0, z0, x1, z1);
    TerrainChange change(tiles);
    change.change(x0, z0, x1, z1, [&](double px, double pz, double y) {
      double aim = 0;
      const double share = rampAt(ax, az, ha, x, z, hb, width, blend, px, pz, aim);
      return share > 0 ? (aim - y) * share * keep.weight(px, pz) : 0;
    });
    if (commit(change)) {
      tool.clear();
      points.clear();
    }
    again();
    return true;
  }
  if (tool == "outline") {
    const size_t n = points.size();
    if (n >= 2 && std::hypot(points[n - 2] - x, points[n - 1] - z) < 0.5) return true;
    points.push_back(std::round(x * 100) / 100);
    points.push_back(std::round(z * 100) / 100);
    again();
    return true;
  }
  return false;
}

// --- 2.6 lane n: a mountain's preview ---
void TerrainUi::previewAgain() {
  if (stroke_) stroke_->revert();
  stroke_.reset();
  TileManager* tiles = host.editor ? host.editor->world().tiles : nullptr;
  if (!tiles || previewAt.size() < 2) return;
  const double x = previewAt[0], z = previewAt[1], r = mountainRadius;
  const RoadKeep keep = keepFor(x - r, z - r, x + r, z + r);
  stroke_ = std::make_unique<TerrainChange>(tiles);
  const int s = seed;
  stroke_->change(x - r, z - r, x + r, z + r, [&](double px, double pz, double) { return mountainAt(form, px - x, pz - z, r, peak, s) * keep.weight(px, pz); });
  message.clear();
}
// --- lane n: end ---

bool TerrainUi::dragged(int phase, double x, double, double z) {
  if (tool != "brush") return false;
  TileManager* tiles = host.editor->world().tiles;
  if (!tiles) return false;
  const double spacing = std::max(1.0, brush.radius * 0.3);
  if (phase == 0) {
    if (stroke_) stroke_->revert();
    stroke_ = std::make_unique<TerrainChange>(tiles);
    strokeHeight_ = brush.height == brush.height ? brush.height : tiles->heightAt(x, z);
    lastX_ = x;
    lastZ_ = z;
    dab(x, z);
    return true;
  }
  if (!stroke_) return phase != 3;
  if (phase == 3) {
    stroke_->revert();
    stroke_.reset();
    again();
    return true;
  }
  // along the way from the last dab: a dab every `spacing` metres (the terrain follows each)
  const double l = std::hypot(x - lastX_, z - lastZ_);
  if (l >= spacing) {
    const int k = static_cast<int>(std::floor(l / spacing));
    const double x0 = lastX_, z0 = lastZ_;
    for (int i = 1; i <= k; i++) dab(x0 + (x - x0) * i * spacing / l, z0 + (z - z0) * i * spacing / l);
    lastX_ = x0 + (x - x0) * k * spacing / l;
    lastZ_ = z0 + (z - z0) * k * spacing / l;
  }
  if (phase == 2) {
    // (lifted: the stroke becomes one change)
    commit(*stroke_);
    stroke_.reset();
    again();
  }
  return true;
}

void TerrainUi::toolBar(const dom::El& into) {
  if (tool.empty()) return;
  const std::string hint = tool == "brush" ? "ed.ter.shapeHint" : tool == "pick" ? "ed.ter.pickHint" : tool == "mountain" ? (previewAt.empty() ? "ed.ter.mountainHint" : "ed.n26.ter.preview") : tool == "ramp" ? "ed.ter.rampHint" : "ed.ter.outlineHint";
  into.append(el("span", "ed-tool-words ed-ter-words", message.empty() ? t(hint) : message));
  if (tool == "outline") {
    const dom::El back = iconButton("ed-tool-back", "undo", "", t("ed.area.undoCorner"), [this] {
      if (points.size() >= 2) points.resize(points.size() - 2);
      again();
    });
    back.disabled(points.empty());
    const dom::El done = iconButton("ed-done ed-tool-finish", "check", t("ed.finish"), "", [this] { finish(); });
    done.disabled(points.size() < 6);
    into.append(back, done, iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancel(); }));
    return;
  }
  if (tool == "brush") {
    into.append(iconButton("ed-done ed-tool-finish", "check", t("ed.finish"), "", [this] { finish(); }));
    return;
  }
  // --- 2.6 lane n --- (a mountain shown: its size and height with −/+, made, or taken away again)
  if (tool == "mountain" && !previewAt.empty()) {
    const auto step = [this](const char* cls, const std::string& label, const std::string& shown, double& value, double less, double more) {
      const dom::El ctl = el("div", std::string("ed-ctl ") + cls);
      ctl.append(iconButton("ed-step ed-less", "", "−", label, [this, &value, less] {
                   value = less;
                   previewAgain();
                   again();
                 }),
                 el("output", "", shown), iconButton("ed-step ed-more", "", "+", label, [this, &value, more] {
                   value = more;
                   previewAgain();
                   again();
                 }));
      return ctl;
    };
    const double r = mountainRadius, h = peak;
    into.append(step("ed-n26-ter-wide", t("ed.ter.radius"), num(r * 2) + " m", mountainRadius, std::max(15.0, r - (r > 60 ? 20 : 10)), std::min(500.0, r + (r >= 60 ? 20 : 10))),
                step("ed-n26-ter-peak", t("ed.ter.peak"), num(h) + " m", peak, std::max(1.0, h - (h > 20 ? 5 : 1)), std::min(100.0, h + (h >= 20 ? 5 : 1))));
    into.append(iconButton("ed-done ed-tool-finish ed-n26-ter-make", "check", t("ed.n26.ter.make"), "", [this] { finish(); }));
  }
  // --- lane n: end ---
  into.append(iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancel(); }));
}

void TerrainUi::panel(const dom::El& into) {
  into.append(el("h3", "", t("ed.ter.title")));
  if (!message.empty()) into.append(el("p", "ed-message", message));
  // the brush
  choices<std::string>(into, "ed-ter-brush", t("ed.ter.brush"), {{"raise", t("ed.ter.raise")}, {"lower", t("ed.ter.lower")}, {"flatten", t("ed.ter.flatten")}, {"smooth", t("ed.ter.smooth")}}, brush.tool,
                       [this](const std::string& v) {
                         brush.tool = v;
                         again();
                       });
  std::vector<std::pair<int, std::string>> sizes;
  for (const int r : {3, 6, 12, 25, 50}) sizes.emplace_back(r, num(r * 2) + " m");
  choices<int>(into, "ed-ter-size", t("ed.ter.radius"), sizes, static_cast<int>(std::lround(brush.radius)), [this](const int& v) {
    brush.radius = v;
    again();
  });
  const bool metres = brush.tool == "raise" || brush.tool == "lower";
  if (metres) {
    std::vector<std::pair<int, std::string>> steps;
    for (const int cm : {10, 25, 50, 100, 200}) steps.emplace_back(cm, num(cm / 100.0) + " m");
    choices<int>(into, "ed-ter-strength", t("ed.ter.strength"), steps, static_cast<int>(std::lround(brush.strength * 100)), [this](const int& v) {
      brush.strength = v / 100.0;
      again();
    });
  } else {
    const int now = brush.strength <= 0.3 ? 25 : brush.strength <= 0.6 ? 50 : 100;
    choices<int>(into, "ed-ter-strength", t("ed.ter.strength"), {{25, t("ed.ter.gentle")}, {50, t("ed.ter.medium")}, {100, t("ed.ter.strong")}}, now, [this](const int& v) {
      brush.strength = v / 100.0;
      again();
    });
  }
  if (brush.tool == "flatten") {
    const dom::El r = el("div", "ed-row ed-ter-height");
    r.append(el("label", "", brush.height == brush.height ? t("ed.ter.height", {{"n", num(brush.height)}}) : t("ed.ter.heightUnset")));
    r.append(iconButton("ed-choice ed-ter-pick", "goto", t("ed.ter.pick"), "", [this] { begin("pick"); }));
    into.append(r);
  }
  into.append(iconButton("ed-wide ed-check ed-ter-shape", "brush", t("ed.ter.shape"), "", [this] { begin("brush"); }));
  // mountains, hills, ramps
  into.append(el("p", "ed-park-head", t("ed.ter.mountain")));
  choices<std::string>(into, "ed-ter-form", t("ed.ter.form"), {{"dome", t("ed.ter.dome")}, {"cone", t("ed.ter.cone")}, {"rugged", t("ed.ter.rugged")}}, form, [this](const std::string& v) {
    form = v;
    again();
  });
  std::vector<std::pair<int, std::string>> wide;
  for (const int r : {30, 60, 120, 250}) wide.emplace_back(r, num(r * 2) + " m");
  choices<int>(into, "ed-ter-wide", t("ed.ter.radius"), wide, static_cast<int>(std::lround(mountainRadius)), [this](const int& v) {
    mountainRadius = v;
    again();
  });
  std::vector<std::pair<int, std::string>> tops;
  for (const int h : {5, 15, 40, 100}) tops.emplace_back(h, num(h) + " m");
  choices<int>(into, "ed-ter-peak", t("ed.ter.peak"), tops, static_cast<int>(std::lround(peak)), [this](const int& v) {
    peak = v;
    again();
  });
  into.append(iconButton("ed-wide ed-check ed-ter-mountain", "mountain", t("ed.ter.mountainTap"), "", [this] { begin("mountain"); }),
              iconButton("ed-wide ed-check ed-ter-outline", "area", t("ed.ter.outline"), "", [this] { begin("outline"); }),
              iconButton("ed-wide ed-check ed-ter-ramp", "ramp", t("ed.ter.ramp"), "", [this] { begin("ramp"); }));
  // the roads
  into.append(el("p", "ed-muted ed-n26-ter-houses", t("ed.n26.ter.houses")));  // (2.6 lane n)
  choices<int>(into, "ed-ter-roads", t("ed.ter.roads"), {{0, t("ed.ter.keep")}, {1, t("ed.ter.follow")}}, follow ? 1 : 0, [this](const int& v) {
    follow = v == 1;
    again();
  });
}

void TerrainUi::roadExtra(const dom::El& into, const Thing& road) {
  if (road.kind != "edge" || !road.editable()) return;
  const dom::El acts = el("div", "ed-actions ed-ter-road");
  acts.append(iconButton("ed-wide ed-ter-sink", "sink", t("ed.ter.sink"), "", [this] {
                message = sinkUnderSelected(*host.editor) ? std::string() : t("ed.ter.nothing");
                again();
              }),
              iconButton("ed-wide ed-ter-layon", "ramp", t("ed.ter.layOn"), "", [this] {
                message = followSelected(*host.editor) ? std::string() : t("ed.ter.nothing");
                again();
              }));
  into.append(acts);
  if (!message.empty() && tool.empty()) into.append(el("p", "ed-message ed-ter-message", message));
}

std::vector<ShellOutline> TerrainUi::outlines() const {
  std::vector<ShellOutline> out;
  // --- 2.6 lane n --- (a mountain shown: the ring of its foot, dashed – it is not made yet)
  if (tool == "mountain" && previewAt.size() >= 2) {
    ShellOutline o;
    o.active = true;
    o.dashed = true;
    for (int k = 0; k < 48; k++) {
      const double a = k * 6.283185307179586 / 48;
      o.xz.push_back(previewAt[0] + mountainRadius * std::cos(a));
      o.xz.push_back(previewAt[1] + mountainRadius * std::sin(a));
    }
    out.push_back(std::move(o));
    return out;
  }
  // --- lane n: end ---
  if (points.empty() || (tool != "outline" && tool != "ramp")) return out;
  ShellOutline o;
  o.active = true;
  o.xz = points;
  o.closed = tool == "outline" && points.size() >= 6;
  o.corners = true;
  out.push_back(std::move(o));
  return out;
}

}  // namespace fs::ed
