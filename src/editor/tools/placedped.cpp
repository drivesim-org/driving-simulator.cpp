// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/placedped.h"

#include <cmath>

namespace fs::ed {

std::optional<patch::PlacedPedSpec> placedPedOf(const Thing& thing) {
  if (thing.kind != "object" || thing.record.at("k").asStr() != "ped") return std::nullopt;
  return patch::placedPedFrom(thing.record.at("p").asStr());
}

bool placePed(Editor& ed, double x, double z, double yaw, const patch::PlacedPedSpec& spec) {
  Json v = Json::makeObject();
  v.set("k", Json("ped"));
  v.set("yaw", Json(std::round(yaw * 10000.0) / 10000.0));
  const std::string p = patch::placedPedText(spec);
  if (!p.empty()) v.set("p", Json(p));
  return ed.add("object", x, z, std::move(v));
}

bool setPlacedPed(Editor& ed, const Thing& thing, const patch::PlacedPedSpec& spec) {
  if (!thing.editable() || thing.kind != "object" || thing.record.at("k").asStr() != "ped") return false;
  const std::string next = patch::placedPedText(spec);
  const std::string was = thing.record.at("p").asStr();
  if (next == was) return false;
  Step s;
  s.label = "ed.ped.step";
  s.what = spec.mode;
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

}  // namespace fs::ed
