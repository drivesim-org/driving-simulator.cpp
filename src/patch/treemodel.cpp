// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/treemodel.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"

namespace fs::patch {

namespace {

double r2(double v) { return std::round(v * 100) / 100; }
double r4(double v) { return std::round(v * 10000) / 10000; }
double numAt(const Json& a, size_t i, double otherwise) { return a.isArray() && i < a.array.size() && a.array[i].isNumber() ? a.array[i].number : otherwise; }

/** a number in [0, 1) for a place, the rule's seed and what it is drawn for (the same in every game) */
double placeRandom(double x, double z, uint32_t seed, int what) {
  // (to the centimetre: the place as the patch and the tile's list have it)
  const auto cm = [](double v) { return static_cast<uint32_t>(static_cast<int64_t>(std::llround(v * 100)) & 0xffffffff); };
  uint32_t h = cm(x) * 0x9e3779b1u;
  h ^= cm(z) * 0x85ebca77u + (h << 6) + (h >> 2);
  h ^= seed * 0xc2b2ae3du + static_cast<uint32_t>(what) * 0x27d4eb2fu + (h << 6) + (h >> 2);
  return hash01(static_cast<double>(static_cast<int32_t>(h)));
}

}  // namespace

double boxHeight(const std::array<double, 6>& box) { return std::max(0.05, box[4] - std::min(0.0, box[1])); }

double treeScale(const std::array<double, 6>& box, double h, bool own) { return own ? 1.0 : std::clamp(h / boxHeight(box), 0.05, 50.0); }

bool treeRuleFrom(const Json& j, TreeModelRule& out) {
  out = TreeModelRule();
  if (!j.isObject()) return false;
  if (j.at("kind").isNumber()) out.kind = std::clamp(static_cast<int>(std::lround(j.at("kind").number)), -1, TREE_KINDS - 1);
  if (j.at("set").isArray())
    for (const Json& one : j.at("set").array) {
      FillItem it;
      it.a = one.at("a").asStr();
      if (it.a.empty()) continue;
      if (one.at("w").isNumber()) it.w = std::clamp(one.at("w").number, 0.0, 100.0);
      const Json& b = one.at("b");
      if (b.isArray() && b.array.size() == 6)
        for (size_t i = 0; i < 6; i++) it.box[i] = numAt(b, i, it.box[i]);
      if (!(it.box[3] >= it.box[0]) || !(it.box[4] > it.box[1]) || !(it.box[5] >= it.box[2])) continue;
      out.set.push_back(std::move(it));
    }
  if (out.set.empty()) return false;
  // (a member not there is false – a null's number is no 0)
  const auto flag = [&](const char* k) { return j.at(k).isBool() ? j.at(k).boolean : j.at(k).isNumber() && j.at(k).number != 0; };
  out.own = flag("own");
  out.s0 = std::clamp(numAt(j.at("s"), 0, 1), 0.05, 20.0);
  out.s1 = std::clamp(numAt(j.at("s"), 1, out.s0), out.s0, 20.0);
  out.turn = flag("turn");
  if (j.at("seed").isNumber()) out.seed = static_cast<uint32_t>(std::fmod(std::abs(j.at("seed").number), 4294967296.0));
  return true;
}

Json treeRuleJson(const TreeModelRule& r) {
  Json j = Json::makeObject();
  j.set("kind", Json(r.kind));
  Json set = Json::makeArray();
  for (const FillItem& it : r.set) {
    Json one = Json::makeObject();
    one.set("a", Json(it.a));
    if (std::abs(it.w - 1) > 1e-9) one.set("w", Json(r2(it.w)));
    Json b = Json::makeArray();
    for (double v : it.box) b.push(Json(r4(v)));
    one.set("b", std::move(b));
    set.push(std::move(one));
  }
  j.set("set", std::move(set));
  if (r.own) j.set("own", Json(true));
  if (std::abs(r.s0 - 1) > 1e-9 || std::abs(r.s1 - 1) > 1e-9) {
    Json s = Json::makeArray();
    s.push(Json(r2(r.s0)));
    s.push(Json(r2(r.s1)));
    j.set("s", std::move(s));
  }
  if (r.turn) j.set("turn", Json(true));
  j.set("seed", Json(static_cast<double>(r.seed)));
  return j;
}

bool onlyTreeRule(const Json& rule) { return rule.isObject() && rule.object.size() == 1 && rule.at("treeModel").isObject(); }

int treePick(const TreeModelRule& r, double x, double z) {
  if (r.set.empty()) return -1;
  double all = 0;
  for (const FillItem& it : r.set) all += std::max(0.0, it.w);
  if (!(all > 0)) return 0;
  double u = placeRandom(x, z, r.seed, 1) * all;
  for (size_t i = 0; i < r.set.size(); i++) {
    u -= std::max(0.0, r.set[i].w);
    if (u < 0) return static_cast<int>(i);
  }
  return static_cast<int>(r.set.size()) - 1;
}

TileObject treeModelObject(const std::string& asset, const std::array<double, 6>& box, bool own, double factor, double x, double y, double z, double h, int kind, double yaw) {
  TileObject t;
  t.k = "model";
  t.x = r2(x);
  t.y = r2(y);
  t.z = r2(z);
  t.a = asset;
  const double s = r4(std::clamp(treeScale(box, h, own) * factor, 0.05, 50.0));
  if (std::abs(s - 1) > 1e-9) t.s = s;
  t.yaw = r4(std::remainder(yaw, 2 * M_PI));
  t.p = treeTag(kind, h);
  return t;
}

TileObject treeModelObject(const TreeModelRule& r, double x, double y, double z, double h, int kind, double stockYaw) {
  const int i = treePick(r, x, z);
  const FillItem& it = r.set[static_cast<size_t>(std::max(0, i))];
  const double factor = r.s0 + (r.s1 - r.s0) * placeRandom(x, z, r.seed, 2);
  const double yaw = r.turn ? placeRandom(x, z, r.seed, 3) * 2 * M_PI : stockYaw;
  return treeModelObject(it.a, it.box, r.own, factor, x, y, z, h, kind, yaw);
}

}  // namespace fs::patch
