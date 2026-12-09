// SPDX-License-Identifier: AGPL-3.0-only
// 2.5 (the world editor, G3): the overlap page – see mapsui.h.
#include "ui/editor/mapsui.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "platform/canvas.h"
#include "ui/editor/icons.h"
#include "ui/mapstyle.h"
#include "ui/worldlayer.h"
#include "world/tilefmt.h"

namespace fs::ed {

namespace {

using dom::el;

/** the chosen regions' colours (as the page draws their tiles and chips) */
const char* const SLOT_COLOURS[MapPlanner::MAX_CHOSEN] = {"#3b82f6", "#f59e0b", "#10b981", "#a855f7", "#ef4444", "#14b8a6"};

dom::El choice(const std::string& cls, bool on, const std::string& words, std::function<void()> run) {
  const dom::El b = iconButton(cls + " ed-check" + (on ? " on" : ""), on ? "check" : "", words, "", std::move(run));
  b.setAttribute("role", "radio");
  b.setAttribute("aria-checked", on ? "true" : "false");
  return b;
}

Task<void> readOne(std::function<Task<std::optional<MapIndexJson>>(const PlanRegion&)> index, PlanRegion region, int at, std::shared_ptr<bool> alive, MapsUi* self,
                   std::function<void()> redraw) {
  std::optional<MapIndexJson> got;
  try {
    got = co_await index(region);
  } catch (...) {
    got.reset();
  }
  if (!*alive) co_return;
  if (got) self->planner.loaded(at, *got);
  else self->planner.loadFailed(at);
  if (redraw) redraw();
}

}  // namespace

MapsUi::MapsUi(MapsHost host_) : host(std::move(host_)) {}

MapsUi::~MapsUi() { *alive_ = false; }

std::string MapsUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void MapsUi::again() {
  if (host.redraw) host.redraw();
}

void MapsUi::ensureRegions() {
  if (have_) return;
  const std::shared_ptr<WorldLayer> w = host.world ? host.world() : nullptr;
  if (!w || !w->ready()) return;
  planner.setRegions(w->regions());
  have_ = true;
}

void MapsUi::readChosen() {
  if (!host.index) return;
  for (const int c : planner.chosen) {
    PlanRegion& r = planner.regions[static_cast<size_t>(c)];
    if (r.loaded || r.generated == "…") continue;
    // (asked once: marked while it is read)
    r.generated = "…";
    readOne(host.index, r, c, alive_, this, host.redraw).detach();
  }
}

MapsUi::View MapsUi::view(double width, double height) const {
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  const auto take = [&](const PlanRegion& r) {
    x0 = std::min(x0, r.box[0]);
    z0 = std::min(z0, r.box[1]);
    x1 = std::max(x1, r.box[2]);
    z1 = std::max(z1, r.box[3]);
  };
  if (!planner.chosen.empty())
    for (const int c : planner.chosen) take(planner.regions[static_cast<size_t>(c)]);
  else
    for (const PlanRegion& r : planner.regions) take(r);
  View v;
  v.width = width;
  v.height = height;
  if (x1 <= x0 || z1 <= z0) {
    v.scale = 0.0005;
    return v;
  }
  v.cx = (x0 + x1) / 2;
  v.cz = (z0 + z1) / 2;
  v.scale = std::min((width - 24) / (x1 - x0), (height - 24) / (z1 - z0));
  return v;
}

void MapsUi::draw(const dom::El& canvasEl) {
  const Canvas canvas(canvasEl);
  const double dpr = std::max(1.0, plat::devicePixelRatio());
  const int w = static_cast<int>(std::ceil(width_ * dpr)), h = static_cast<int>(std::ceil(height_ * dpr));
  if (canvas.width() != w || canvas.height() != h) {
    canvas.width(w);
    canvas.height(h);
  }
  const Ctx2D g = canvas.getContext2D();
  if (!g) return;
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.fillStyle("#0b1220");
  g.fillRect(0, 0, width_, height_);
  const View v = view(width_, height_);
  MapView mv;
  mv.cx = v.cx;
  mv.cz = v.cz;
  mv.scale = v.scale;
  mv.width = v.width;
  mv.height = v.height;
  // the world beneath: land, borders, every region's box and name
  if (const std::shared_ptr<WorldLayer> layer = host.world ? host.world() : nullptr; layer && layer->ready())
    layer->draw(g, mv, "", "", host.lang ? host.lang() : std::string("en"), mapStyleOf("dark"));
  // where two regions' boxes overlap: hatched in red (the whole map)
  g.strokeStyle("rgba(239,68,68,0.9)");
  g.lineWidth(1);
  for (const auto& [a, b] : planner.boxOverlaps()) {
    const auto& p = planner.regions[static_cast<size_t>(a)].box;
    const auto& q = planner.regions[static_cast<size_t>(b)].box;
    const double x0 = mv.sx(std::max(p[0], q[0])), x1 = mv.sx(std::min(p[2], q[2])), y0 = mv.sy(std::max(p[1], q[1])), y1 = mv.sy(std::min(p[3], q[3]));
    if (x1 - x0 < 1 || y1 - y0 < 1) continue;
    g.fillStyle("rgba(239,68,68,0.18)");
    g.fillRect(x0, y0, x1 - x0, y1 - y0);
    g.strokeRect(x0, y0, x1 - x0, y1 - y0);
  }
  // the chosen regions: their tiles, in the colour of whoever keeps each; where several hold one, a red edge
  for (size_t c = 0; c < planner.chosen.size(); c++) {
    const PlanRegion& r = planner.regions[static_cast<size_t>(planner.chosen[c])];
    g.strokeStyle(SLOT_COLOURS[c]);
    g.lineWidth(2);
    g.strokeRect(mv.sx(r.box[0]), mv.sy(r.box[1]), (r.box[2] - r.box[0]) * mv.scale, (r.box[3] - r.box[1]) * mv.scale);
    if (!r.loaded || r.failed) continue;
    const double px = TILE * mv.scale;
    for (int z = r.tiles.z0; z < r.tiles.z0 + r.tiles.h; z++)
      for (int x = r.tiles.x0; x < r.tiles.x0 + r.tiles.w; x++) {
        if (!r.tiles.has(x, z)) continue;
        const int owner = planner.ownerOf(x, z);
        // (a tile another region keeps is drawn by that one)
        if (owner != static_cast<int>(c)) continue;
        const double sx = mv.sx(gridStart(x, TILE)), sy = mv.sy(gridStart(z, TILE));
        if (sx + px < 0 || sy + px < 0 || sx > width_ || sy > height_) continue;
        g.fillStyle(SLOT_COLOURS[c]);
        g.globalAlpha(0.55);
        g.fillRect(sx, sy, std::max(px, 0.6), std::max(px, 0.6));
        g.globalAlpha(1);
        if (planner.holders(x, z).size() > 1 && px >= 3) {
          g.strokeStyle("#ef4444");
          g.lineWidth(1);
          g.strokeRect(sx + 0.5, sy + 0.5, px - 1, px - 1);
        }
      }
  }
  // the line
  if (planner.line.size() >= 2) {
    g.strokeStyle("#ffffff");
    g.lineWidth(2.5);
    g.setLineDash({6, 4});
    g.beginPath();
    for (size_t k = 0; k + 1 < planner.line.size(); k += 2) {
      const double x = mv.sx(planner.line[k]), y = mv.sy(planner.line[k + 1]);
      if (k == 0) g.moveTo(x, y);
      else g.lineTo(x, y);
    }
    g.stroke();
    g.setLineDash({});
    g.fillStyle("#ffffff");
    for (size_t k = 0; k + 1 < planner.line.size(); k += 2) {
      g.beginPath();
      g.arc(mv.sx(planner.line[k]), mv.sy(planner.line[k + 1]), 4, 0, 6.2832);
      g.fill();
    }
  }
}

void MapsUi::tapAt(double px, double py) {
  const View v = view(width_, height_);
  const double x = v.cx + (px - v.width / 2) / v.scale, z = v.cz + (py - v.height / 2) / v.scale;
  message.clear();
  if (planner.tool.empty()) {
    const int r = planner.regionAt(x, z);
    if (r < 0) return;
    if (!planner.toggle(r)) message = t("ed.maps.tooMany");
    readChosen();
  } else {
    planner.tap(x, z);
  }
  again();
}

bool MapsUi::hand(const patch::MapPlan& plan) {
  const std::string text = patch::planJson(plan).stringify();
  const Bytes bytes(text.begin(), text.end());
  const std::string name = MapPlanner::fileName(plan);
  const bool ok = host.save ? host.save(name, bytes) : plat::saveFile(name, "application/json", bytes);
  message = t("ed.maps.saved", {{"file", name}, {"command", MapPlanner::command(plan)}});
  return ok;
}

bool MapsUi::combine() {
  if (!planner.canCombine()) return false;
  return hand(planner.combinePlan());
}

bool MapsUi::split() {
  if (!planner.canSplit()) return false;
  return hand(planner.splitPlan());
}

void MapsUi::panel(const dom::El& into) {
  ensureRegions();
  into.append(el("h3", "", t("ed.maps.title")));
  into.append(el("p", "ed-muted ed-maps-intro", t("ed.maps.intro")));
  // the map: as wide as the panel lets it be
  {
    const dom::Rect r = into.getBoundingClientRect();
    if (r.width > 100) width_ = std::min(560.0, r.width - 24);
    height_ = std::round(width_ * 0.8);
  }
  const dom::El canvas = el("canvas", "ed-maps-picture");
  canvas.style("width", std::to_string(static_cast<int>(width_)) + "px");
  canvas.style("height", std::to_string(static_cast<int>(height_)) + "px");
  canvas.setAttribute("aria-label", t("ed.maps.title"));
  {
    const std::shared_ptr<bool> live = alive_;
    canvas.on("pointerup", [this, live, canvas](dom::Event& e) {
      if (!*live) return;
      e.stopPropagation();
      const dom::Rect r = canvas.getBoundingClientRect();
      tapAt(e.clientX - r.left, e.clientY - r.top);
    });
    canvas.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  }
  into.append(canvas);
  draw(canvas);
  if (!have_) into.append(el("p", "ed-message", t("ed.maps.waiting")));
  const std::string hint = planner.tool == "line" ? "ed.maps.tapLine" : planner.tool == "hand" ? "ed.maps.tapHand" : planner.chosen.empty() ? "ed.maps.none" : "";
  if (!hint.empty()) into.append(el("p", "ed-message ed-maps-hint", t(hint)));
  if (!message.empty()) into.append(el("p", "ed-message ed-maps-message", message));

  // the chosen maps: a chip in their colour, their tiles (or that they are being read)
  for (size_t c = 0; c < planner.chosen.size(); c++) {
    const int ri = planner.chosen[c];
    const PlanRegion& r = planner.regions[static_cast<size_t>(ri)];
    const dom::El card = el("div", "ed-card ed-maps-region");
    const dom::El chip = el("span", "ed-maps-chip");
    chip.style("background", SLOT_COLOURS[c]);
    card.append(chip, el("span", "ed-card-title", r.name.empty() ? r.id : r.name));
    card.append(el("small", "ed-muted", !r.loaded ? t("ed.maps.loading") : r.failed ? t("ed.maps.failed") : t("ed.maps.tiles", {{"n", static_cast<double>(r.tileCount)}})));
    card.append(iconButton("ed-maps-drop", "close", "", t("ed.maps.drop"), [this, ri] {
      planner.toggle(ri);
      message.clear();
      again();
    }));
    into.append(card);
  }
  // where they overlap, and who keeps those tiles
  const std::vector<PlanOverlap> over = planner.overlaps();
  if (planner.chosen.size() >= 2) {
    if (over.empty()) into.append(el("p", "ed-muted", t("ed.maps.noOverlap")));
    for (const PlanOverlap& o : over) {
      const PlanRegion& a = planner.regions[static_cast<size_t>(planner.chosen[static_cast<size_t>(o.a)])];
      const PlanRegion& b = planner.regions[static_cast<size_t>(planner.chosen[static_cast<size_t>(o.b)])];
      into.append(el("p", "ed-maps-overlap", t("ed.maps.overlap", {{"a", a.name}, {"b", b.name}, {"n", static_cast<double>(o.tiles)}})));
    }
    into.append(el("h4", "", t("ed.maps.keep")));
    const dom::El keep = el("div", "ed-actions ed-wrap ed-maps-keep");
    for (const char* k : {"newer", "larger", "first"}) {
      const std::string kk = k;
      keep.append(choice("ed-maps-keep-" + kk, planner.keep == kk, t(std::string("ed.maps.keep.") + k), [this, kk] {
        planner.keep = kk;
        again();
      }));
    }
    into.append(keep);
  }
  // the tools: by hand, a line
  if (!planner.chosen.empty()) {
    const dom::El tools = el("div", "ed-actions ed-wrap ed-maps-tools");
    if (planner.chosen.size() >= 2)
      tools.append(choice("ed-maps-hand", planner.tool == "hand", t("ed.maps.hand"), [this] {
        planner.tool = planner.tool == "hand" ? "" : "hand";
        again();
      }));
    tools.append(choice("ed-maps-line", planner.tool == "line", t("ed.maps.line"), [this] {
      planner.tool = planner.tool == "line" ? "" : "line";
      again();
    }));
    if (!planner.line.empty())
      tools.append(iconButton("ed-maps-line-clear", "delete", t("ed.maps.lineClear"), "", [this] {
        planner.line.clear();
        again();
      }));
    if (!planner.byHand.empty())
      tools.append(iconButton("ed-maps-hand-clear", "undo", t("ed.maps.handClear"), "", [this] {
        planner.byHand.clear();
        again();
      }));
    into.append(tools);
  }
  // the plans
  const dom::El acts = el("div", "ed-actions ed-wrap ed-maps-acts");
  if (planner.chosen.size() >= 2) {
    const dom::El b = iconButton("ed-wide ed-maps-combine", "join", t("ed.maps.combine"), "", [this] {
      combine();
      again();
    });
    if (!planner.canCombine()) b.setAttribute("disabled", "");
    acts.append(b);
  }
  if (planner.chosen.size() == 1) {
    const dom::El b = iconButton("ed-wide ed-maps-split", "cut", t("ed.maps.split"), "", [this] {
      split();
      again();
    });
    if (!planner.canSplit()) b.setAttribute("disabled", "");
    acts.append(b);
  }
  into.append(acts);
}

}  // namespace fs::ed
