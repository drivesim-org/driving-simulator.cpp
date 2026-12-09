// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/scatter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

#include "core/geom.h"
#include "editor/tools/garage.h"
#include "editor/tools/object.h"
#include "editor/tools/place3d.h"
#include "patch/garage.h"
#include "world/assets.h"

namespace fs::ed {

namespace {

const double RAD = 3.14159265358979323846 / 180;

/** the `del` of a filling: named by its patch's name for it, with its outline's corners (the tiles it reaches) */
patch::Op delFill(const std::string& fill, const patch::Op& made) {
  patch::Op o;
  o.op = "del";
  o.t.k = "fill";
  o.t.p = fill;
  o.t.at = made.p;
  return o;
}

}  // namespace

ScatterChoice scatterChoice(const Editor& ed) {
  ScatterChoice c;
  const auto it = ed.toolState.find(SCATTER_STATE);
  if (it == ed.toolState.end() || !it->second.isObject()) return c;
  const Json& j = it->second;
  if (j.at("models").isArray())
    for (const Json& m : j.at("models").array)
      if (m.isArray() && m.array.size() == 2 && m.array[0].isString()) c.models.emplace_back(m.array[0].str, std::clamp(static_cast<int>(m.array[1].asNum()), 1, 9));
  const auto num = [&](const char* key, double& into, double lo, double hi) {
    if (j.at(key).isNumber()) into = std::clamp(j.at(key).number, lo, hi);
  };
  double count = c.count, seed = c.seed;
  num("count", count, 1, patch::FILL_MAX);
  num("turn", c.turn, 0, 360);
  num("tilt", c.tilt, 0, 90);
  num("sizeFrom", c.sizeFrom, 0.05, 50);
  num("sizeTo", c.sizeTo, 0.05, 50);
  num("gap", c.gap, 0, 20);
  num("seed", seed, 1, 4294967295.0);
  c.count = static_cast<int>(count);
  c.seed = static_cast<uint32_t>(seed);
  c.sizeTo = std::max(c.sizeTo, c.sizeFrom);
  const std::string on = j.at("on").asStr();
  if (on == "stack" || on == "tops" || on == "floor") c.on = on;
  return c;
}

void setScatterChoice(Editor& ed, const ScatterChoice& c) {
  Json j = Json::makeObject();
  Json models = Json::makeArray();
  for (const auto& [id, weight] : c.models) {
    Json one = Json::makeArray();
    one.push(Json(id));
    one.push(Json(std::clamp(weight, 1, 9)));
    models.push(std::move(one));
  }
  j.set("models", std::move(models));
  j.set("count", Json(std::clamp(c.count, 1, patch::FILL_MAX)));
  j.set("turn", Json(c.turn));
  j.set("tilt", Json(c.tilt));
  j.set("sizeFrom", Json(c.sizeFrom));
  j.set("sizeTo", Json(std::max(c.sizeTo, c.sizeFrom)));
  j.set("on", Json(c.on));
  j.set("gap", Json(c.gap));
  j.set("seed", Json(static_cast<double>(c.seed)));
  ed.toolState[SCATTER_STATE] = std::move(j);
}

std::vector<std::string> libraryModels(bool polyhaven) {
  std::vector<std::string> out;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.kind == "model" && (!polyhaven || m.from.rfind("polyhaven:", 0) == 0)) out.push_back(m.id);
  return out;
}

patch::FillSet fillSetOf(const Editor& ed, const ScatterChoice& c, const std::vector<double>& outline, double floor, double height, const patch::Ref& but, const std::string& ofFill) {
  patch::FillSet f;
  for (const auto& [id, weight] : c.models) {
    const patch::AssetMeta* m = patch::Assets::get().meta(id);
    if (!m || m->kind != "model") continue;
    patch::FillItem it;
    it.a = id;
    it.w = weight;
    it.box = m->box;
    if (!(it.box[3] > it.box[0]) || !(it.box[4] > it.box[1]) || !(it.box[5] > it.box[2])) continue;
    f.items.push_back(std::move(it));
  }
  f.count = std::clamp(c.count, 1, patch::FILL_MAX);
  f.seed = c.seed ? c.seed : 1;
  f.yaw0 = 0;
  f.yaw1 = std::clamp(c.turn, 0.0, 360.0) * RAD;
  f.tilt = std::clamp(c.tilt, 0.0, 90.0) * RAD;
  f.s0 = c.sizeFrom;
  f.s1 = std::max(c.sizeTo, c.sizeFrom);
  f.on = c.on;
  f.gap = c.gap;
  f.outline = outline;
  f.y = floor;
  f.h = height;
  // what stands there now: nothing is put into it (stacking: onto it); a garage is hollow – its walls are the volume's
  const PickWorld w = ed.world();
  if (w.tiles && outline.size() >= 6) {
    PickFilter filter;
    filter.roads = false;
    filter.buildings = false;
    // (a little beyond the outline: a thing just outside is in the way of one at the edge)
    double cx = 0, cz = 0;
    for (size_t i = 0; i + 1 < outline.size(); i += 2) {
      cx += outline[i];
      cz += outline[i + 1];
    }
    cx /= static_cast<double>(outline.size() / 2);
    cz /= static_cast<double>(outline.size() / 2);
    double radius = 0;
    for (size_t i = 0; i + 1 < outline.size(); i += 2) radius = std::max(radius, std::hypot(outline[i] - cx, outline[i + 1] - cz));
    for (const Thing& t : thingsNear(w, filter, cx, cz, radius + 6, 600)) {
      if (!but.empty() && patch::sameThing(t.ref, but)) continue;
      if (garageThing(t)) continue;
      if (!ofFill.empty() && fillOf(t) == ofFill) continue;
      const std::optional<patch::ObjectBox> box = boxOf(t);
      if (!box) continue;
      // (only what reaches into the volume's heights)
      if (floor == floor && (box->hi() < floor - 0.01 || (height > 0 && box->lo() > floor + height))) continue;
      f.obstacles.push_back(*box);
      if (f.obstacles.size() >= 400) break;
    }
  }
  return f;
}

int scatter(Editor& ed, const ScatterChoice& c, const std::vector<double>& outline, double floor, double height, const patch::Ref& but) {
  if (outline.size() < 6) return 0;
  const patch::FillSet f = fillSetOf(ed, c, outline, floor, height, but);
  if (f.items.empty()) return 0;
  const std::function<double(double, double)> ground = [&ed](double x, double z) { return ed.standAt(x, z); };
  const int n = static_cast<int>(patch::expandFill(f, "", ground).size());
  if (n <= 0) return 0;
  Step s;
  s.label = "ed.g26.step.fill";
  s.what = std::to_string(n);
  s.ops.push_back(patch::fillOp(f, ed.session.newThingId()));
  return ed.apply(std::move(s)) ? n : 0;
}

int fillGarage(Editor& ed, const Thing& garage, const ScatterChoice& c) {
  if (!garageThing(garage)) return 0;
  double floor = 0, height = 0;
  const std::vector<double> room = garageRoom(garage, floor, height);
  const patch::GarageSpec g = garageOf(garage);
  if (!g.body) return 0;
  // (the walls between the bays stand in the room: nothing is put into them)
  patch::FillSet f = fillSetOf(ed, c, room, floor, height, garage.ref);
  if (f.items.empty()) return 0;
  const TileObject o = objectOf(garage);
  for (int b = 1; b < g.n; b++) {
    const double x = patch::garageDoorX(g, b) - g.w / 2 - patch::GARAGE_WALL;
    const std::array<double, 6> wall{x, 0, -g.d / 2, x + patch::GARAGE_WALL, g.h, g.d / 2};
    f.obstacles.push_back(patch::objectBox(o, nullptr, &wall));
  }
  const int n = static_cast<int>(patch::expandFill(f, "").size());
  if (n <= 0) return 0;
  Step s;
  s.label = "ed.g26.step.fill";
  s.what = std::to_string(n);
  s.ops.push_back(patch::fillOp(f, ed.session.newThingId()));
  // (the garage stays selected: its sheet says what is in it now)
  return ed.apply(std::move(s), garage.ref) ? n : 0;
}

std::string fillOf(const Thing& t) { return t.kind == "object" ? t.record.at("f").asStr() : std::string(); }

std::optional<patch::Op> fillOpOf(const Editor& ed, const std::string& fill) {
  const size_t colon = fill.rfind(':');
  if (colon == std::string::npos || !ed.host().patches) return std::nullopt;
  const patch::Loaded* l = ed.host().patches->byId(fill.substr(0, colon));
  if (!l) return std::nullopt;
  for (const patch::Op& o : l->doc->ops)
    if (o.op == "fill" && o.id == fill.substr(colon + 1)) return o;
  return std::nullopt;
}

std::vector<Thing> fillThings(const Editor& ed, const std::string& fill) {
  std::vector<Thing> out;
  const PickWorld w = ed.world();
  const std::optional<patch::Op> made = fillOpOf(ed, fill);
  if (!w.tiles || !made || made->p.size() < 6) return out;
  double cx = 0, cz = 0, radius = 0;
  const size_t n = made->p.size() / 2;
  for (size_t i = 0; i < n; i++) {
    cx += made->p[i * 2] / static_cast<double>(n);
    cz += made->p[i * 2 + 1] / static_cast<double>(n);
  }
  for (size_t i = 0; i < n; i++) radius = std::max(radius, std::hypot(made->p[i * 2] - cx, made->p[i * 2 + 1] - cz));
  PickFilter filter;
  filter.roads = false;
  filter.buildings = false;
  filter.signs = false;
  filter.trees = false;
  filter.cars = false;
  for (Thing& t : thingsNear(w, filter, cx, cz, radius + 1, patch::FILL_MAX + 600))
    if (fillOf(t) == fill) out.push_back(std::move(t));
  return out;
}

int rerollFill(Editor& ed, const std::string& fill) {
  const std::optional<patch::Op> made = fillOpOf(ed, fill);
  patch::FillSet f;
  if (!made || !patch::fillFrom(*made, f)) return 0;
  // (another seed; the rest as it was said – the obstacles too: what stood there then)
  f.seed = f.seed * 1664525u + 1013904223u;
  if (!f.seed) f.seed = 1;
  const std::function<double(double, double)> ground = [&ed](double x, double z) { return ed.standAt(x, z); };
  const int n = static_cast<int>(patch::expandFill(f, "", ground).size());
  if (n <= 0) return 0;
  Step s;
  s.label = "ed.g26.step.reroll";
  s.what = std::to_string(n);
  s.ops.push_back(delFill(fill, *made));
  s.ops.push_back(patch::fillOp(f, ed.session.newThingId()));
  const patch::Ref keep = ed.selected && fillOf(*ed.selected).empty() ? ed.selected->ref : patch::Ref();
  if (keep.empty()) ed.select(std::nullopt);
  return ed.apply(std::move(s), keep) ? n : 0;
}

int splitFill(Editor& ed, const std::string& fill) {
  const std::optional<patch::Op> made = fillOpOf(ed, fill);
  if (!made) return 0;
  const std::vector<Thing> things = fillThings(ed, fill);
  if (things.empty()) return 0;
  Step s;
  s.label = "ed.g26.step.single";
  s.what = std::to_string(things.size());
  s.ops.push_back(delFill(fill, *made));
  for (const Thing& t : things) {
    patch::Op o;
    o.op = "add";
    o.id = ed.session.newThingId();
    o.k = "object";
    o.v = t.record;
    o.v.object.erase("f");
    o.v.object.erase("ed");
    s.ops.push_back(std::move(o));
  }
  ed.select(std::nullopt);
  return ed.apply(std::move(s)) ? static_cast<int>(things.size()) : 0;
}

bool removeFill(Editor& ed, const std::string& fill) {
  const std::optional<patch::Op> made = fillOpOf(ed, fill);
  if (!made) return false;
  Step s;
  s.label = "ed.g26.step.unfill";
  s.ops.push_back(delFill(fill, *made));
  const patch::Ref keep = ed.selected && fillOf(*ed.selected).empty() ? ed.selected->ref : patch::Ref();
  if (keep.empty()) ed.select(std::nullopt);
  return ed.apply(std::move(s), keep);
}

}  // namespace fs::ed
