// SPDX-License-Identifier: AGPL-3.0-only
// (2.6: the placing half of what was asset.cpp – lane p; reading and keeping files is asset_import.cpp – lane t)
#include "editor/tools/asset.h"

#include <algorithm>
#include <cmath>

#include "editor/tools/building.h"

namespace fs::ed {

namespace {

double r2(double v) { return std::round(v * 100) / 100; }

}  // namespace

// --- the editor's steps ---

bool placeModel(Editor& ed, const std::string& asset, double x, double z, double yaw, double size) {
  const patch::AssetMeta* m = patch::Assets::get().meta(asset);
  if (!m || m->kind != "model") return false;
  Json v = Json::makeObject();
  v.set("k", Json("model"));
  v.set("a", Json(asset));
  v.set("yaw", Json(std::round(yaw * 10000) / 10000));
  if (std::abs(size - 1) > 1e-9) v.set("s", Json(r2(std::clamp(size, 0.05, 50.0))));
  return ed.add("object", x, z, std::move(v));
}

bool setModel(Editor& ed, const std::vector<Thing>& things, const std::string& asset) {
  if (!asset.empty()) {
    const patch::AssetMeta* m = patch::Assets::get().meta(asset);
    if (!m || m->kind != "model") return false;
  }
  Step s;
  s.label = "ed.step.model";
  for (const Thing& t : things) {
    if (!t.editable() || t.kind != "object") continue;
    const Json& was = t.record.at("a");
    // (a thing that is a model only keeps a model)
    if (asset.empty() && t.record.at("k").asStr() == "model") continue;
    if (was.asStr() == asset) continue;
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = Json::makeObject();
    o.v.set("a", asset.empty() ? Json() : Json(asset));
    o.was = Json::makeObject();
    o.was.set("a", was);
    s.ops.push_back(std::move(o));
  }
  if (s.ops.empty()) return false;
  s.what = std::to_string(s.ops.size());
  return ed.apply(std::move(s));
}

bool setModelSize(Editor& ed, const std::vector<Thing>& things, double size) {
  size = r2(std::clamp(size, 0.05, 50.0));
  Step s;
  s.label = "ed.step.modelSize";
  for (const Thing& t : things) {
    if (!t.editable() || t.kind != "object" || !(t.record.at("a").isString() || t.record.at("k").asStr() == "model")) continue;
    const Json& was = t.record.at("s");
    if (std::abs((was.isNumber() ? was.number : 1) - size) < 1e-9) continue;
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = Json::makeObject();
    o.v.set("s", Json(size));
    o.was = Json::makeObject();
    o.was.set("s", was);
    s.ops.push_back(std::move(o));
  }
  if (s.ops.empty()) return false;
  s.what = std::to_string(s.ops.size());
  return ed.apply(std::move(s));
}

bool setBuildingPicture(Editor& ed, bool roof, const std::string& asset, double tile) {
  const std::optional<BuildingSpec> now = buildingNow(ed);
  if (!now) return false;
  double tm = tile;
  if (!asset.empty()) {
    const patch::AssetMeta* m = patch::Assets::get().meta(asset);
    if (!m || m->kind != "texture") return false;
    if (!(tm > 0)) tm = m->tile;
  }
  if (!(tm > 0)) tm = now->tm;
  const std::string& had = roof ? now->rt : now->wt;
  if (had == asset && std::abs(now->tm - tm) < 1e-9) return false;
  Json members = Json::makeObject();
  members.set(roof ? "rt" : "wt", asset.empty() ? Json() : Json(asset));
  members.set("tm", Json(r2(std::clamp(tm, 0.25, 50.0))));
  return changeBuilding(ed, members, roof ? "ed.step.roofPicture" : "ed.step.wallPicture");
}

std::vector<std::string> sessionAssets(const Editor& ed) {
  patch::PatchDoc d;
  d.ops = ed.session.ops();
  return patch::assetsNamed(d);
}

}  // namespace fs::ed
