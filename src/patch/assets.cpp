// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/assets.h"

#include <algorithm>
#include <cmath>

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
  for (const Op& o : doc.ops) {
    if (o.op == "hide") continue;
    take(o.v);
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
  // --- 2.6 lane p: the model as it stands in 3D (patch/object3d.h) – sized per axis, lifted, tipped ---
  // (as before 2.6 a model stands in its box from its origin up – or from where its shape reaches below its origin)
  std::array<double, 6> bounds = m->box;
  bounds[1] = std::min(bounds[1], 0.0);
  const ObjectBox b = objectBox(o, nullptr, &bounds);
  const double yaw = o.yaw.value_or(0);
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
