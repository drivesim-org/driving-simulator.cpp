// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/assets.h"

#include <algorithm>
#include <cmath>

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
  }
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

bool modelShape(const TileObject& o, CollShape& out) {
  if (!hasModel(o)) return false;
  const AssetMeta* m = o.a ? Assets::get().meta(*o.a) : nullptr;
  if (!m || m->kind != "model") return false;
  const double s = o.s && *o.s > 0 ? *o.s : 1;
  const double w = (m->box[3] - m->box[0]) * s, l = (m->box[5] - m->box[2]) * s, h = m->box[4] * s;
  if (std::max(w, l) < 0.15 || h < 0.15) return false;
  const double yaw = o.yaw.value_or(0);
  // (the footprint's middle, turned as the model is: a model's origin need not be its middle)
  const double mx = (m->box[0] + m->box[3]) / 2 * s, mz = (m->box[2] + m->box[5]) / 2 * s;
  out = CollShape();
  out.x = o.x + mx * std::cos(yaw) + mz * std::sin(yaw);
  out.z = o.z - mx * std::sin(yaw) + mz * std::cos(yaw);
  out.y = o.y;
  out.yaw = yaw;
  out.cyl = false;
  out.w = w;
  out.l = l;
  out.h = h;
  return true;
}

}  // namespace fs::patch
