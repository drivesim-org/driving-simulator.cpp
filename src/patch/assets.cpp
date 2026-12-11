// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/garage.h"  // (2.6 lane g)
#include "patch/assets.h"
#include "patch/treemodel.h"  // (2.6.13 lane trees)

#include <algorithm>
#include <cmath>
#include <functional>

#include "patch/arearules.h"

#include "patch/object3d.h"

namespace fs::patch {

namespace {

/** an id an asset may have: "a-" and 24 lower-case hex digits */
bool namedAsset(const std::string& id) {
  if (id.size() != 26 || id.rfind("a-", 0) != 0) return false;
  return std::all_of(id.begin() + 2, id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

}  // namespace

// --- assets and patches ---

std::vector<std::string> assetsNamed(const PatchDoc& doc) {
  std::vector<std::string> out;
  const auto take = [&](const Json& v) {
    if (!v.isObject()) return;
    for (const char* key : {"a", "wt", "rt"}) {
      const Json& m = v.at(key);
      if (m.isString() && namedAsset(m.str) && std::find(out.begin(), out.end(), m.str) == out.end()) out.push_back(m.str);
    }
  };
  // --- 2.6 lane t: a picture on a surface (`tex`: {a, m, r} – of an area's rules, or per material of a thing's
  // model), wherever a record carries one; and the maps that belong to a picture (its normal and ARM maps) ---
  const std::function<void(const Json&, int)> deep = [&](const Json& v, int depth) {
    if (depth > 6) return;
    if (v.isString()) {
      if (namedAsset(v.str) && std::find(out.begin(), out.end(), v.str) == out.end()) out.push_back(v.str);
    } else if (v.isObject()) {
      for (const auto& [k, m] : v.object) deep(m, depth + 1);
    } else if (v.isArray()) {
      for (const Json& m : v.array) deep(m, depth + 1);
    }
  };
  for (const Op& o : doc.ops) {
    if (o.op == "hide") continue;
    take(o.v);
    // --- 2.6 lane b --- (a building's walls of their own material: `fw.<wall>.wt`, its storey bands', the part beyond its line – editor/tools/building.h)
    if (const Json& fw = o.v.at("fw"); fw.isObject())
      for (const auto& wall : fw.object) {
        take(wall.second);
        if (!wall.second.isObject()) continue;
        if (const Json& bands = wall.second.at("bands"); bands.isObject())
          for (const auto& band : bands.object) take(band.second);
        if (const Json& split = wall.second.at("split"); split.isArray() && split.array.size() == 2) take(split.array[1]);
      }
    // --- 2.6 lane b: end ---
    deep(o.v.at("tex"), 0);
    deep(o.rule.at("tex"), 0);
    deep(o.rule.at("treeModel"), 0);  // (2.6.13 lane trees: the models of the trees an area makes models – patch/treemodel.h)
    // --- 2.6 lane g --- (the models of a filling's set – patch/fillset.h; the pictures on a garage's walls and doors – patch/garage.h)
    if (o.op == "fill") deep(o.v.at("set"), 0);
    if (const Json& p = o.v.at("p"); p.isString() && p.str.find("t=a-") != std::string::npos) {
      const GarageSpec g = garageFrom(p.str);
      for (const std::string* id : {&g.wt, &g.dt})
        if (namedAsset(*id) && std::find(out.begin(), out.end(), *id) == out.end()) out.push_back(*id);
    }
    // --- 2.6 lane g: end ---
  }
  for (size_t i = 0; i < out.size(); i++)
    if (const AssetMeta* m = Assets::get().meta(out[i]))
      for (const std::string* more : {&m->nor, &m->arm})
        if (namedAsset(*more) && std::find(out.begin(), out.end(), *more) == out.end()) out.push_back(*more);
  // --- lane t: end ---
  return out;
}

void listAssets(PatchDoc& doc) {
  const std::vector<std::string> used = assetsNamed(doc);
  std::vector<Json> had;
  if (doc.assets.isArray()) had = doc.assets.array;
  if (used.empty() && had.empty()) return;
  Json list = Json::makeArray();
  for (const std::string& id : used) {
    if (const AssetMeta* m = Assets::get().meta(id)) {
      AssetMeta a = *m;
      if (licenceProblem(a.licence).empty()) a.in = "asset:" + a.id;
      else a.in = !a.licence.source.empty() && a.licence.source.rfind("http", 0) == 0 ? "url:" + a.licence.source : "none";
      // (an asset that came with a patch at an address stays there)
      if (m->in.rfind("url:", 0) == 0 && !Assets::get().find(id)->mine) a.in = m->in;
      list.push(assetJson(a));
      continue;
    }
    const auto it = std::find_if(had.begin(), had.end(), [&](const Json& j) { return j.at("id").asStr() == id; });
    if (it != had.end()) list.push(*it);
  }
  if (list.array.empty()) doc.assets = Json();
  else doc.assets = std::move(list);
}

void bundleAssets(PatchDoc& doc) {
  if (!doc.assets.isArray()) return;
  for (const Json& j : doc.assets.array) {
    const std::string id = j.at("id").asStr();
    if (j.at("in").asStr() != "asset:" + id) continue;
    const std::string name = "asset:" + id;
    if (std::any_of(doc.sections.begin(), doc.sections.end(), [&](const auto& s) { return s.first == name; })) continue;
    if (std::shared_ptr<const Bytes> b = Assets::get().bytes(id)) doc.sections.emplace_back(name, *b);
  }
}

size_t assetBytes(const PatchDoc& doc) {
  size_t n = 0;
  if (!doc.assets.isArray()) return 0;
  for (const Json& j : doc.assets.array)
    if (j.at("in").asStr() == "asset:" + j.at("id").asStr()) n += static_cast<size_t>(std::max(0.0, j.at("bytes").asNum()));
  return n;
}

int takeAssets(PatchDoc& doc, bool keep, std::string* why) {
  int taken = 0;
  std::vector<std::pair<std::string, Bytes>> rest;
  for (auto& [name, bytes] : doc.sections) {
    if (name.rfind("asset:", 0) != 0) {
      rest.emplace_back(std::move(name), std::move(bytes));
      continue;
    }
    const std::string id = name.substr(6);
    AssetMeta m;
    bool listed = false;
    if (doc.assets.isArray())
      for (const Json& j : doc.assets.array)
        if (j.at("id").asStr() == id) listed = assetFrom(j, m);
    auto shared = std::make_shared<const Bytes>(std::move(bytes));
    if (!listed || !Assets::get().put(m, shared, false)) {
      if (why) *why = "the asset " + id + " is not what the patch's list says";
      continue;
    }
    if (keep) Assets::get().adopt(id, "patch:" + doc.id);
    taken++;
  }
  doc.sections = std::move(rest);
  // (the ones of the list without a section: those named at an address are known, their bytes fetched when drawn)
  if (doc.assets.isArray())
    for (const Json& j : doc.assets.array) {
      AssetMeta m;
      if (assetFrom(j, m) && !Assets::get().find(m.id)) Assets::get().put(m, nullptr, false);
    }
  return taken;
}

// --- 2.6 lane t: pictures on the ground's surfaces ---

std::vector<SurfacePicture> surfacePictures(const PatchSet& set) {
  std::vector<SurfacePicture> out;
  for (const AreaRule& a : areaRulesOf(set)) {
    const Json& t = a.rule.at("tex");
    if (!t.isObject() || !namedAsset(t.at("a").asStr()) || a.ring.size() < 6) continue;
    SurfacePicture s;
    if (!surfacePart(t.at("on").asStr(), s.mats, s.terrain)) continue;
    s.id = a.p;
    s.asset = t.at("a").str;
    const AssetMeta* meta = Assets::get().meta(s.asset);
    s.m = t.at("m").isNumber() && t.at("m").number > 0 ? t.at("m").number : meta && meta->tile > 0 ? meta->tile : 3.0;
    s.m = std::clamp(s.m, 0.05, 500.0);
    s.r = t.at("r").isNumber() ? t.at("r").number * 3.14159265358979323846 / 180 : 0;
    s.ring = a.ring;
    s.x0 = a.x0;
    s.z0 = a.z0;
    s.x1 = a.x1;
    s.z1 = a.z1;
    if (t.at("l").isArray() && t.at("l").array.size() >= 4 && t.at("l").array.size() % 2 == 0)
      for (const Json& v : t.at("l").array) s.along.push_back(v.asNum());
    if (t.at("uo").isNumber()) s.uo = t.at("uo").number;
    if (t.at("vo").isNumber()) s.vo = t.at("vo").number;
    if (t.at("patch").isBool()) s.patch = t.at("patch").boolean;
    out.push_back(std::move(s));
  }
  return out;
}

Json texRecord(const std::string& asset, double metres, double turnDeg, const std::string& on, const std::string& of, const std::vector<double>& along, double uo, double vo, bool patch) {
  Json t = Json::makeObject();
  t.set("a", Json(asset));
  if (metres > 0) t.set("m", Json(std::round(std::clamp(metres, 0.05, 500.0) * 100) / 100));
  if (std::abs(turnDeg) > 1e-9) t.set("r", Json(std::round(turnDeg * 10) / 10));
  t.set("on", Json(on));
  if (!of.empty()) t.set("of", Json(of));
  if (along.size() >= 4) {
    Json l = Json::makeArray();
    for (double v : along) l.push(Json(std::round(v * 100) / 100));
    t.set("l", std::move(l));
  }
  if (std::abs(uo) > 1e-6) t.set("uo", Json(std::round(uo * 10000) / 10000));
  if (std::abs(vo) > 1e-6) t.set("vo", Json(std::round(vo * 10000) / 10000));
  if (patch) t.set("patch", Json(true));
  return t;
}

// --- lane t: end ---

bool modelShape(const TileObject& o, CollShape& out) {
  if (!hasModel(o)) return false;
  const AssetMeta* m = o.a ? Assets::get().meta(*o.a) : nullptr;
  const double yaw = o.yaw.value_or(0);
  // --- 2.6.13 / 2.7.0 lane trees: a tree drawn with a model stands in the way with its trunk, as the stock tree does
  //     (game/game.cpp: a post of 0.22 m) – even before AssetMeta finishes loading (uses tree tag height as fallback) ---
  if (isTreeModel(o)) {
    int tk = 0;
    double th = 0;
    treeOf(o, tk, th);
    double lo = objectY(o);
    double hi = lo + std::max(0.0, th);
    if (m && m->kind == "model") {
      std::array<double, 6> bounds = m->box;
      bounds[1] = std::min(bounds[1], 0.0);
      const ObjectBox b = objectBox(o, nullptr, &bounds);
      if (b.hi() - b.lo() >= 0.15) {
        lo = b.lo();
        hi = b.hi();
      }
    }
    if (hi - lo < 0.15) return false;
    out = CollShape();
    out.x = o.x;
    out.z = o.z;
    out.y = lo;
    out.yaw = yaw;
    out.cyl = true;
    out.w = out.l = 0.44;
    out.h = hi - lo;
    return true;
  }
  // --- lane trees: end ---
  if (!m || m->kind != "model") return false;
  // --- 2.6 lane p: the model as it stands in 3D (patch/object3d.h) – sized per axis, lifted, tipped ---
  // (as before 2.6 a model stands in its box from its origin up – or from where its shape reaches below its origin)
  std::array<double, 6> bounds = m->box;
  bounds[1] = std::min(bounds[1], 0.0);
  const ObjectBox b = objectBox(o, nullptr, &bounds);
  // the footprint: what the box covers along the thing's own level axes (turned by its yaw only)
  const Vec3 ex{std::cos(yaw), 0, -std::sin(yaw)}, ez{std::sin(yaw), 0, std::cos(yaw)};
  const double w = 2 * b.reach(ex), l = 2 * b.reach(ez), h = b.hi() - b.lo();
  if (std::max(w, l) < 0.15 || h < 0.15) return false;
  out = CollShape();
  out.x = b.c[0];
  out.z = b.c[2];
  out.y = b.lo();
  out.yaw = yaw;
  out.cyl = false;
  out.w = w;
  out.l = l;
  out.h = h;
  // --- 2.6 lane p: end ---
  return true;
}

}  // namespace fs::patch
