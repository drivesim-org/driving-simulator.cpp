// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/garage.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "editor/tools/place3d.h"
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

}  // namespace fs::ed
