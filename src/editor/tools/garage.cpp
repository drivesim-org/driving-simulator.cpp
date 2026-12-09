// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/garage.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "editor/tools/building.h"  // (2.6.x lane editor)
#include "editor/tools/place3d.h"
#include "world/world.h"
#include "patch/object3d.h"

namespace fs::ed {

namespace {

Json opensJson(const ObjectOpens& op) {
  Json j;
  Json::parse(jsonText(op), j);
  return j;
}

}  // namespace

GarageChoice garageChoice(const Editor& ed) {
  GarageChoice c;
  const auto it = ed.toolState.find(GARAGE_STATE);
  if (it == ed.toolState.end() || !it->second.isObject()) return c;
  c.spec = patch::garageFrom(it->second.at("p").asStr());
  c.open = it->second.at("open").isBool() && it->second.at("open").boolean;
  if (it->second.at("turn").isNumber()) c.turn = it->second.at("turn").number;
  return c;
}

void setGarageChoice(Editor& ed, const GarageChoice& c) {
  Json j = Json::makeObject();
  j.set("p", Json(patch::garageText(patch::garageFrom(patch::garageText(c.spec)))));
  j.set("open", Json(c.open));
  j.set("turn", Json(std::fmod(std::fmod(c.turn, 360) + 360, 360)));
  ed.toolState[GARAGE_STATE] = std::move(j);
}

bool garageThing(const Thing& t) { return t.kind == "object" && t.record.at("k").asStr() == "garage" && !t.record.at("a").isString(); }

patch::GarageSpec garageOf(const Thing& t) { return patch::garageFrom(t.record.at("p").asStr()); }

bool garageOpen(const Thing& t) { return t.record.at("op").isObject() && t.record.at("op").at("open").isBool() && t.record.at("op").at("open").boolean; }

Json garageRecord(const patch::GarageSpec& g, bool open, double yaw) {
  // (through its text and back: the sizes as they can be)
  const patch::GarageSpec spec = patch::garageFrom(patch::garageText(g));
  Json v = Json::makeObject();
  v.set("k", Json("garage"));
  v.set("p", Json(patch::garageText(spec)));
  v.set("yaw", Json(std::round(yaw * 10000) / 10000));
  v.set("op", opensJson(patch::garageOpens(spec, open)));
  return v;
}

bool placeGarage(Editor& ed, const patch::GarageSpec& g, bool open, double x, double z, double yaw) {
  // (where it is put, whatever stands there: a garage is no small thing the placing aid could push about)
  return ed.addAt("object", x, z, garageRecord(g, open, yaw), false);
}

bool placeGarageDoor(Editor& ed, patch::GarageSpec g, bool open, const WallHit& wall) {
  if (wall.wall < 0 || wall.len < 1.8) return false;
  g.body = false;
  g.n = 1;
  g.dw = std::min(g.dw, wall.len - 0.3);
  g = patch::garageFrom(patch::garageText(g));
  // its middle on the wall, kept off the wall's ends; its back in the wall (the frame stands a hand's width out of it)
  const double u = std::clamp(wall.u, g.dw / 2 + 0.15, std::max(g.dw / 2 + 0.15, wall.len - g.dw / 2 - 0.15));
  const double tx = wall.len > 0 ? (wall.bx - wall.ax) / wall.len : 1, tz = wall.len > 0 ? (wall.bz - wall.az) / wall.len : 0;
  const double out = patch::garageDepth(g) / 2 - 0.1;
  const double x = wall.ax + tx * u + wall.nx * out, z = wall.az + tz * u + wall.nz * out;
  // (a wall's yaw turns a thing's own +z out of the wall – tools/attach.cpp; a garage looks out with its −z)
  double yaw = wall.yaw + 3.141592653589793;
  if (yaw > 3.141592653589793) yaw -= 2 * 3.141592653589793;
  Json v = garageRecord(g, open, yaw);
  v.set("y", Json(std::round(wall.foot * 100) / 100));
  return ed.addAt("object", x, z, std::move(v), false);
}

bool setGarage(Editor& ed, const patch::GarageSpec& g, bool open) {
  if (!ed.selected || !garageThing(*ed.selected) || !ed.selected->editable()) return false;
  const patch::GarageSpec spec = patch::garageFrom(patch::garageText(g));
  Json v = Json::makeObject();
  v.set("p", Json(patch::garageText(spec)));
  v.set("op", opensJson(patch::garageOpens(spec, open)));
  return ed.setMembers(v, "ed.g26.step.garage");
}

std::vector<double> garageRoom(const Thing& t, double& floor, double& height) {
  const TileObject o = objectOf(t);
  const patch::GarageSpec g = patch::garageFrom(o.p);
  const std::array<double, 6> in = patch::garageInside(g);
  std::vector<double> out;
  for (const auto& [x, z] : std::array<std::array<double, 2>, 4>{{{in[0], in[2]}, {in[3], in[2]}, {in[3], in[5]}, {in[0], in[5]}}}) {
    const patch::Vec3 p = patch::objectPoint(o, {x, 0, z});
    out.push_back(p[0]);
    out.push_back(p[2]);
  }
  const double sy = objectScale(o)[1];
  floor = objectY(o) + in[1] * sy;
  height = (in[4] - in[1]) * sy;
  return out;
}

// --- 2.6.x lane editor: a garage of the map made a real one ---
bool paintedGarage(const Editor& ed) {
  if (!ed.selected || ed.selected->kind != "building" || !ed.selected->editable()) return false;
  const std::optional<BuildingSpec> s = buildingNow(ed);
  return s && s->st == BS_WALL_GARAGE && s->p.size() >= 6;
}

bool makeGarageReal(Editor& ed) {
  if (!paintedGarage(ed)) return false;
  const BuildingSpec s = *buildingNow(ed);
  const size_t n = s.p.size() / 2;
  // its long way: the longest wall's direction; its box along and across that
  size_t longest = 0;
  double best = -1;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double l = std::hypot(s.p[j * 2] - s.p[i * 2], s.p[j * 2 + 1] - s.p[i * 2 + 1]);
    if (l > best) {
      best = l;
      longest = i;
    }
  }
  const size_t lj = (longest + 1) % n;
  const double ux = (s.p[lj * 2] - s.p[longest * 2]) / best, uz = (s.p[lj * 2 + 1] - s.p[longest * 2 + 1]) / best;
  const double vx = -uz, vz = ux;
  double a0 = 1e18, a1 = -1e18, b0 = 1e18, b1 = -1e18;
  for (size_t i = 0; i < n; i++) {
    const double a = s.p[i * 2] * ux + s.p[i * 2 + 1] * uz, b = s.p[i * 2] * vx + s.p[i * 2 + 1] * vz;
    a0 = std::min(a0, a);
    a1 = std::max(a1, a);
    b0 = std::min(b0, b);
    b1 = std::max(b1, b);
  }
  const double len = a1 - a0, deep = b1 - b0;
  if (len < 2.2 || deep < 2.2) return false;
  const double am = (a0 + a1) / 2, bm = (b0 + b1) / 2;
  const double cx = am * ux + bm * vx, cz = am * uz + bm * vz;
  // the doors face the nearest road: of the two long sides, the one whose middle a road comes nearer to
  double toPlus = 1e18, toMinus = 1e18;
  const std::array<double, 2> plus{cx + vx * deep / 2, cz + vz * deep / 2}, minus{cx - vx * deep / 2, cz - vz * deep / 2};
  if (ed.host().map) {
    const World& w = ed.host().map->world;
    w.edgesInBox(cx - 60, cz - 60, cx + 60, cz + 60, [&](const Edge& e) {
      const std::vector<double>& p = e.pl.pts;
      for (size_t i = 0; i + 2 < p.size(); i += 3) {
        toPlus = std::min(toPlus, std::hypot(p[i] - plus[0], p[i + 2] - plus[1]));
        toMinus = std::min(toMinus, std::hypot(p[i] - minus[0], p[i + 2] - minus[1]));
      }
    });
  }
  const double side = toMinus < toPlus ? -1 : 1;
  const double nx = vx * side, nz = vz * side;
  // (a garage looks out with its own −z: yaw 0 looks north, −z)
  const double yaw = std::atan2(-nx, -nz);
  patch::GarageSpec g = garageChoice(ed).spec;
  g.body = true;
  g.n = std::clamp(static_cast<int>(std::lround(len / 3.0)), 1, 6);
  // (the bays inside: the walls take a hand's width each)
  g.w = std::max(2.2, (len - 0.24) / g.n - 0.12);
  g.d = std::max(2.0, deep - 0.24);
  g.h = std::clamp(s.h, 2.1, 4.0);
  g.dw = std::min(g.dw, g.w - 0.3);
  g.dh = std::min(g.dh, g.h - 0.2);
  if (!s.wc.empty()) g.wc = s.wc;
  g = patch::garageFrom(patch::garageText(g));
  Json v = garageRecord(g, false, yaw);
  const double x = std::round(cx * 100) / 100, z = std::round(cz * 100) / 100;
  v.set("x", Json(x));
  v.set("z", Json(z));
  const double y = ed.standAt(x, z);
  if (y == y) v.set("y", Json(std::round(y * 100) / 100));
  patch::Op gone;
  gone.op = "del";
  gone.t = ed.selected->ref;
  patch::Op add;
  add.op = "add";
  add.id = ed.session.newThingId();
  add.k = "object";
  add.v = std::move(v);
  Step step;
  step.label = "ed.e26.step.garageReal";
  step.what = "garage";
  step.ops = {gone, add};
  patch::Ref made;
  made.k = "object";
  made.p = ed.session.id + ":" + add.id;
  return ed.apply(std::move(step), made);
}
// --- 2.6.x lane editor: end ---

}  // namespace fs::ed
