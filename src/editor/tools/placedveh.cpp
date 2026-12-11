// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/placedveh.h"

#include <cmath>

#include "editor/tools/placedped.h"

namespace fs::ed {

std::optional<patch::PlacedVehSpec> placedVehOf(const Thing& thing) {
  if (thing.kind != "object" || thing.record.at("k").asStr() != "veh") return std::nullopt;
  return patch::placedVehFrom(thing.record.at("p").asStr());
}

bool placeVeh(Editor& ed, double x, double z, double yaw, const patch::PlacedVehSpec& spec) {
  Json v = Json::makeObject();
  v.set("k", Json("veh"));
  v.set("yaw", Json(std::round(yaw * 10000.0) / 10000.0));
  const std::string p = patch::placedVehText(spec);
  if (!p.empty()) v.set("p", Json(p));
  return ed.add("object", x, z, std::move(v));
}

bool setPlacedVeh(Editor& ed, const Thing& thing, const patch::PlacedVehSpec& spec) {
  if (!thing.editable() || thing.kind != "object" || thing.record.at("k").asStr() != "veh") return false;
  const std::string next = patch::placedVehText(spec);
  const std::string was = thing.record.at("p").asStr();
  if (next == was) return false;
  Step s;
  s.label = "ed.veh.step";
  s.what = spec.model;
  patch::Op o;
  o.op = "set";
  o.t = thing.ref;
  o.v = Json::makeObject();
  o.was = Json::makeObject();
  o.v.set("p", next.empty() ? Json() : Json(next));
  o.was.set("p", was.empty() ? Json() : Json(was));
  s.ops.push_back(std::move(o));
  return ed.apply(std::move(s), thing.ref);
}

bool placePedAtVeh(Editor& ed, const Thing& vehThing, const std::string& spot, const std::string& pose) {
  const std::optional<patch::PlacedVehSpec> vspec = placedVehOf(vehThing);
  if (!vspec) return false;
  const double vyaw = vehThing.record.at("yaw").isNumber() ? vehThing.record.at("yaw").number : 0.0;
  const std::array<double, 4> loc = patch::placedVehPersonAnchor(vspec->model, spot);
  const double c = std::cos(vyaw), s = std::sin(vyaw);
  // Rotate local vehicle offset (x right, z back) by vehicle yaw (+Y CCW)
  const double wx = vehThing.x + loc[0] * c + loc[2] * s;
  const double wz = vehThing.z - loc[0] * s + loc[2] * c;
  const double wyaw = vyaw + loc[3];
  patch::PlacedPedSpec pspec;
  pspec.mode = "pose";
  pspec.pose = pose;
  pspec.yOffset = loc[1];
  return placePed(ed, wx, wz, wyaw, pspec);
}

}  // namespace fs::ed
