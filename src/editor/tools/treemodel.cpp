// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/treemodel.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "render/treemodels.h"
#include "world/assets.h"

namespace fs::ed {

namespace {

double r2(double v) { return std::round(v * 100) / 100; }
double r4(double v) { return std::round(v * 10000) / 10000; }

/** the tile of a thing and its tree's place in the tile's list now (-1: not there) */
long treeIndex(const PickWorld& w, const Thing& t, LoadedTile** tileOut) {
  if (!w.tiles) return -1;
  const auto it = w.tiles->tiles.find(t.tile);
  if (it == w.tiles->tiles.end()) return -1;
  LoadedTile& tile = *it->second;
  const SectionArray* trees = tile.data.get("trees");
  if (!trees) return -1;
  const size_t n = trees->f32.size() / 5;
  long best = -1;
  double bestD = 0.05;
  for (size_t i = 0; i < n; i++) {
    if (t.ed != patch::ED_UNKNOWN && i < tile.data.treeIds.size() && tile.data.treeIds[i] == t.ed) {
      best = static_cast<long>(i);
      break;
    }
    const double d = std::hypot(trees->f32[i * 5] - t.x, trees->f32[i * 5 + 2] - t.z);
    if (d < bestD) {
      bestD = d;
      best = static_cast<long>(i);
    }
  }
  if (tileOut) *tileOut = &tile;
  return best;
}

patch::Op delOp(const patch::Ref& ref) {
  patch::Op o;
  o.op = "del";
  o.t = ref;
  return o;
}

Json recordOf(const TileObject& t) {
  Json v = Json::makeObject();
  v.set("k", Json(t.k));
  v.set("x", Json(r2(t.x)));
  v.set("y", Json(r2(t.y)));
  v.set("z", Json(r2(t.z)));
  if (t.a) v.set("a", Json(*t.a));
  if (t.s) v.set("s", Json(*t.s));
  if (t.yaw) v.set("yaw", Json(*t.yaw));
  v.set("p", Json(t.p));
  return v;
}

bool inBox(const std::vector<double>& ring, double& x0, double& z0, double& x1, double& z1) {
  if (ring.size() < 6) return false;
  x0 = x1 = ring[0];
  z0 = z1 = ring[1];
  for (size_t i = 0; i + 1 < ring.size(); i += 2) {
    x0 = std::min(x0, ring[i]);
    x1 = std::max(x1, ring[i]);
    z0 = std::min(z0, ring[i + 1]);
    z1 = std::max(z1, ring[i + 1]);
  }
  return true;
}

/** "<patch id>:<area id>" of a thing an area's rule made ('' none) */
std::string ruleOf(const Editor& ed, const Thing& t) {
  const size_t hash = t.ref.p.find('#');
  if (hash == std::string::npos) return "";
  const std::string p = t.ref.p.substr(0, hash);
  for (const patch::AreaRule& a : ed.areas())
    if (a.p == p && a.rule.at("treeModel").isObject()) return p;
  return "";
}

/** a tree "Back to the stock tree" put there (its `add` says `back`): the map's again for the areas' rules */
bool putBack(const patch::PatchSet* set, int32_t ed) {
  if (!set || ed > -2) return false;
  const patch::Ref r = set->madeBy(ed);
  const size_t colon = r.p.rfind(':');
  if (colon == std::string::npos) return false;
  const patch::Loaded* l = set->byId(r.p.substr(0, colon));
  if (!l) return false;
  const std::string id = r.p.substr(colon + 1);
  for (const patch::Op& o : l->doc->ops)
    if (o.op == "add" && o.id == id) return o.v.at("back").isString();
  return false;
}

}  // namespace

std::optional<TreeInfo> treeInfo(const Editor& ed, const Thing& t) {
  TreeInfo info;
  if (t.kind == "tree") {
    info.stock = true;
    info.kind = std::clamp(static_cast<int>(t.record.at("kind").asNum()), 0, patch::TREE_KINDS - 1);
    info.h = t.record.at("h").isNumber() ? t.record.at("h").number : 10;
    return info;
  }
  if (t.kind != "object" || t.record.at("k").asStr() != "model") return std::nullopt;
  if (!patch::treeOfTag(t.record.at("p").asStr(), info.kind, info.h)) return std::nullopt;
  info.stock = false;
  info.asset = t.record.at("a").asStr();
  info.rule = ruleOf(ed, t);
  return info;
}

std::string treeKindKey(int kind) {
  static const char* const KEYS[] = {"ed.tree.broadleaf", "ed.tree.conifer", "ed.tree.shrub", "ed.tree.fruit"};
  return KEYS[std::clamp(kind, 0, patch::TREE_KINDS - 1)];
}

bool replaceTree(Editor& ed, const Thing& tree, const std::string& asset, bool own) {
  const patch::AssetMeta* m = patch::Assets::get().meta(asset);
  if (!m || m->kind != "model" || !tree.editable()) return false;
  const std::optional<TreeInfo> info = treeInfo(ed, tree);
  if (!info) return false;
  Step s;
  s.what = "tree";
  if (!info->stock) {
    // (a tree with a model already: this one instead, at the same height)
    const double size = r4(std::clamp(patch::treeScale(m->box, info->h, own), 0.05, 50.0));
    const Json& was = tree.record.at("s");
    if (info->asset == asset && std::abs((was.isNumber() ? was.number : 1) - size) < 1e-6) return false;
    patch::Op o;
    o.op = "set";
    o.t = tree.ref;
    o.v = Json::makeObject();
    o.v.set("a", Json(asset));
    o.v.set("s", Json(size));
    o.was = Json::makeObject();
    o.was.set("a", tree.record.at("a"));
    o.was.set("s", was);
    s.label = "ed.tm.step.model";
    s.ops = {o};
    return ed.apply(std::move(s), tree.ref);
  }
  LoadedTile* tile = nullptr;
  const PickWorld w = ed.world();
  const long i = treeIndex(w, tree, &tile);
  const double yaw = patch::stockTreeYaw(i >= 0 ? static_cast<size_t>(i) : 0, info->kind);
  const TileObject t = patch::treeModelObject(asset, m->box, own, 1, tree.x, tree.y, tree.z, info->h, info->kind, yaw);
  patch::Op add;
  add.op = "add";
  add.id = ed.session.newThingId();
  add.k = "object";
  add.v = recordOf(t);
  s.label = "ed.tm.step.replace";
  s.ops = {delOp(tree.ref), add};
  const patch::Ref made = ed.session.madeRef("object", add.id);
  return ed.apply(std::move(s), made);
}

bool backToStock(Editor& ed, const Thing& model) {
  const std::optional<TreeInfo> info = treeInfo(ed, model);
  if (!info || info->stock || !model.editable()) return false;
  patch::Op add;
  add.op = "add";
  add.id = ed.session.newThingId();
  add.k = "tree";
  add.v = Json::makeObject();
  add.v.set("x", Json(r2(model.x)));
  add.v.set("y", Json(r2(model.y)));
  add.v.set("z", Json(r2(model.z)));
  add.v.set("h", Json(r2(info->h)));
  add.v.set("kind", Json(info->kind));
  // (the map's tree again for the areas' rules – but not for the one whose model it was: patch/apply.cpp applyLists)
  add.v.set("back", Json(info->rule.empty() ? std::string("one") : info->rule));
  Step s;
  s.label = "ed.tm.step.back";
  s.what = "tree";
  s.ops = {delOp(model.ref), add};
  const patch::Ref made = ed.session.madeRef("tree", add.id);
  return ed.apply(std::move(s), made);
}

int backAllToStock(Editor& ed, const Thing& model) {
  const std::optional<TreeInfo> info = treeInfo(ed, model);
  if (!info || info->stock) return 0;
  const PickWorld w = ed.world();
  if (!info->rule.empty()) {
    // (the area whose rule made them: taken away – every tree of it is the map's again)
    size_t n = 0;
    if (w.tiles)
      for (const auto& [key, tile] : w.tiles->tiles)
        for (const TileObject& o : tile->header.objects) {
          const patch::Ref r = w.patches ? w.patches->madeBy(o.ed) : patch::Ref();
          if (o.ed <= -2 && r.p.rfind(info->rule + "#", 0) == 0) n++;
        }
    if (!ed.selectArea(info->rule) || !ed.removeArea()) return 0;
    return static_cast<int>(std::max<size_t>(1, n));
  }
  Step s;
  s.label = "ed.tm.step.backAll";
  s.what = "tree";
  if (w.tiles)
    for (const auto& [key, tile] : w.tiles->tiles)
      for (size_t i = 0; i < tile->header.objects.size(); i++) {
        const TileObject& o = tile->header.objects[i];
        int kind = 0;
        double h = 0;
        if (!patch::treeOf(o, kind, h) || o.a.value_or("") != info->asset) continue;
        const Thing t = objectThing(*tile, i, w.patches);
        // (one an area's rule made is that area's: "all back" of one of those takes the area away)
        if (!t.editable() || !ruleOf(ed, t).empty()) continue;
        patch::Op add;
        add.op = "add";
        add.id = ed.session.newThingId();
        add.k = "tree";
        add.v = Json::makeObject();
        add.v.set("x", Json(r2(o.x)));
        add.v.set("y", Json(r2(o.y)));
        add.v.set("z", Json(r2(o.z)));
        add.v.set("h", Json(r2(h)));
        add.v.set("kind", Json(kind));
        add.v.set("back", Json("one"));
        s.ops.push_back(delOp(t.ref));
        s.ops.push_back(std::move(add));
      }
  if (s.ops.empty()) return 0;
  const int n = static_cast<int>(s.ops.size() / 2);
  ed.select(std::nullopt);
  return ed.apply(std::move(s)) ? n : 0;
}

std::vector<double> boxOutline(double x0, double z0, double x1, double z1) { return {r2(x0), r2(z0), r2(x1), r2(z0), r2(x1), r2(z1), r2(x0), r2(z1)}; }

std::vector<double> loadedOutline(const PickWorld& w) {
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  if (w.tiles)
    for (const auto& [key, tile] : w.tiles->tiles) {
      const double half = tile->header.size / 2;
      x0 = std::min(x0, tile->header.cx - half);
      x1 = std::max(x1, tile->header.cx + half);
      z0 = std::min(z0, tile->header.cz - half);
      z1 = std::max(z1, tile->header.cz + half);
    }
  if (!(x0 < x1)) return {};
  return boxOutline(x0, z0, x1, z1);
}

std::vector<double> mapOutline(double x, double z) { return boxOutline(x - 150000, z - 150000, x + 150000, z + 150000); }

std::vector<double> viewOutline(const Camera& cam, double groundY, double reach) {
  std::vector<double> out;
  const Vector3 eye = cam.position;
  for (const auto& [sx, sy] : std::vector<std::pair<double, double>>{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}) {
    Vector3 p(sx, sy, 0.5);
    unproject(p, cam);
    Vector3 d = p.clone().sub(eye);
    const double flat = std::hypot(d.x, d.z);
    double x = 0, z = 0;
    if (d.y < -1e-6 && (eye.y - groundY) / -d.y * flat <= reach) {
      const double t = (eye.y - groundY) / -d.y;
      x = eye.x + d.x * t;
      z = eye.z + d.z * t;
    } else if (flat > 1e-9) {
      x = eye.x + d.x / flat * reach;
      z = eye.z + d.z / flat * reach;
    } else {
      // (straight down at a corner: the eye's place)
      x = eye.x;
      z = eye.z;
    }
    out.push_back(r2(x));
    out.push_back(r2(z));
  }
  // (a view straight down sees a rectangle round the eye: corners that are one point make no outline)
  double x0 = 0, z0 = 0, x1 = 0, z1 = 0;
  if (!inBox(out, x0, z0, x1, z1) || x1 - x0 < 1 || z1 - z0 < 1) return boxOutline(eye.x - 50, eye.z - 50, eye.x + 50, eye.z + 50);
  return out;
}

size_t treesLike(const PickWorld& w, int kind, const std::vector<double>& outline) {
  double x0 = 0, z0 = 0, x1 = 0, z1 = 0;
  if (!w.tiles || !inBox(outline, x0, z0, x1, z1)) return 0;
  size_t n = 0;
  for (const auto& [key, tile] : w.tiles->tiles) {
    const SectionArray* trees = tile->data.get("trees");
    if (trees) {
      const std::vector<int32_t>& ids = tile->data.treeIds;
      for (size_t i = 0; i * 5 + 4 < trees->f32.size(); i++) {
        const float* v = &trees->f32[i * 5];
        if (i < ids.size() && ids[i] <= -2 && !putBack(w.patches, ids[i])) continue;
        if (kind >= 0 && static_cast<int>(v[4]) != kind) continue;
        if (v[0] < x0 || v[0] > x1 || v[2] < z0 || v[2] > z1 || !pointInRing(v[0], v[2], outline)) continue;
        n++;
      }
    }
    // Also count map trees currently replaced by an area's treeModel rule (not single-tree replacements),
    // because a newer "All trees like this" rule cleanly overrides older area rules.
    if (w.patches) {
      for (const TileObject& o : tile->header.objects) {
        int tk = 0;
        double th = 0;
        if (o.ed > -2 || !patch::treeOf(o, tk, th)) continue;
        if (kind >= 0 && tk != kind) continue;
        if (o.x < x0 || o.x > x1 || o.z < z0 || o.z > z1 || !pointInRing(o.x, o.z, outline)) continue;
        const patch::Ref r = w.patches->madeBy(o.ed);
        if (r.p.find('#') != std::string::npos) n++;
      }
    }
  }
  return n;
}

size_t modelTreesIn(const PickWorld& w, const std::vector<double>& outline, const std::string& asset) {
  double x0 = 0, z0 = 0, x1 = 0, z1 = 0;
  if (!w.tiles || !inBox(outline, x0, z0, x1, z1)) return 0;
  size_t n = 0;
  for (const auto& [key, tile] : w.tiles->tiles)
    for (const TileObject& o : tile->header.objects) {
      if (!patch::isTreeModel(o) || (!asset.empty() && o.a.value_or("") != asset)) continue;
      if (o.x < x0 || o.x > x1 || o.z < z0 || o.z > z1 || !pointInRing(o.x, o.z, outline)) continue;
      n++;
    }
  return n;
}

patch::TreeModelRule treeRule(int kind, const std::vector<std::string>& assets, bool own, double spread, bool turn, uint32_t seed) {
  patch::TreeModelRule r;
  r.kind = std::clamp(kind, -1, patch::TREE_KINDS - 1);
  for (const std::string& a : assets) {
    const patch::AssetMeta* m = patch::Assets::get().meta(a);
    if (!m || m->kind != "model") continue;
    if (std::any_of(r.set.begin(), r.set.end(), [&](const patch::FillItem& it) { return it.a == a; })) continue;
    patch::FillItem it;
    it.a = a;
    it.box = m->box;
    // (a model whose bounds say nothing: a metre each way, so that it is drawn at all)
    if (!(it.box[4] > it.box[1])) it.box = {-0.5, 0, -0.5, 0.5, 1, 0.5};
    r.set.push_back(std::move(it));
  }
  spread = std::clamp(spread, 0.0, 0.9);
  r.s0 = 1 - spread;
  r.s1 = 1 + spread;
  r.own = own;
  r.turn = turn;
  r.seed = seed == 0 ? 1 : seed;
  return r;
}

bool replaceAllLike(Editor& ed, const std::vector<double>& outline, const patch::TreeModelRule& rule) {
  if (rule.set.empty() || outline.size() < 6) return false;
  Json r = Json::makeObject();
  r.set("treeModel", patch::treeRuleJson(rule));
  ed.select(std::nullopt);
  return ed.addArea(outline, r);
}

bool heavyTree(double triangles, double bytes, bool phone) { return triangles > (phone ? 20000 : 100000) || bytes > (phone ? 4e6 : 16e6); }

int fullTrees(double triangles, bool phone) { return treeFullCount(triangles, phone); }

}  // namespace fs::ed
