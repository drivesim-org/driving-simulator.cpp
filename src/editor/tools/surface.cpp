// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/surface.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "engine/gltf.h"
#include "editor/tools/area.h"
#include "render/assetmodels.h"

namespace fs::ed {

namespace {

World* worldOf(const Editor& ed) { return ed.host().map ? &ed.host().map->world : nullptr; }

bool isPicture(const std::string& asset) {
  const patch::AssetMeta* m = patch::Assets::get().meta(asset);
  return m && m->kind == "texture";
}

/** an outline's corners that lie too close together for an area taken out (editor/tools/area.h outlineOk: half a metre) */
std::vector<double> thinned(const std::vector<double>& ring) {
  std::vector<double> out;
  for (size_t i = 0; i + 1 < ring.size(); i += 2) {
    if (out.size() >= 2 && std::hypot(ring[i] - out[out.size() - 2], ring[i + 1] - out[out.size() - 1]) < 0.75) continue;
    out.insert(out.end(), {ring[i], ring[i + 1]});
  }
  while (out.size() >= 8 && std::hypot(out[0] - out[out.size() - 2], out[1] - out[out.size() - 1]) < 0.75) out.resize(out.size() - 2);
  return out;
}

/** a thing's model's materials by their names (those that carry a colour picture's uv: every one) */
std::vector<std::string> modelMaterials(const Thing& thing) {
  std::vector<std::string> out;
  const std::string a = thing.record.at("a").asStr();
  if (a.empty()) return out;
  const std::shared_ptr<const gltf::Model> model = AssetModels::get().model(a);
  if (!model) return out;
  for (const gltf::Material& m : model->materials)
    if (!m.name.empty() && m.name != "*" && std::find(out.begin(), out.end(), m.name) == out.end() && out.size() < 16) out.push_back(m.name);
  return out;
}

double r2(double v) { return std::round(v * 100) / 100; }

/** an outline in centimetres: what `areaOp` keeps of it (editor/tools/area_edit.cpp) – the outline the editor works
 *  with and the one the patch holds must be the same, or a triangle's middle that lies between the two is in one
 *  and not in the other (render/tiles_patch.cpp take) */
std::vector<double> cm(const std::vector<double>& ring) {
  std::vector<double> out;
  out.reserve(ring.size());
  for (double v : ring) out.push_back(r2(v));
  return out;
}

Json texOf(const std::string& asset, double metres, double turn) {
  Json t = Json::makeObject();
  t.set("a", Json(asset));
  if (metres > 0) t.set("m", Json(r2(std::clamp(metres, 0.05, 500.0))));
  if (std::abs(turn) > 1e-9) t.set("r", Json(std::round(turn * 10) / 10));
  return t;
}

}  // namespace

std::vector<std::string> surfaceParts(const Editor& ed, const Thing& thing) {
  std::vector<std::string> out;
  if (!thing.editable()) return out;
  World* w = worldOf(ed);
  if (thing.kind == "edge" && w) {
    const Edge* e = thing.ref.n >= 0 ? w->edges[thing.ref.n] : nullptr;
    if (!e || e->pl.pts.size() < 6) return out;
    out.push_back("road");
    if (e->swL > 0.05 || e->swR > 0.05) {
      out.push_back("walk");
      out.push_back("kerb");
    }
    out.push_back("verge");
    out.push_back("all");
  } else if (thing.kind == "node" && w) {
    const Node* n = thing.ref.n >= 0 ? w->nodes[thing.ref.n] : nullptr;
    if (!n || n->stub || !n->shape || n->shape->ring.size() < 6) return out;
    out = {"road", "walk", "all"};
  } else if (thing.kind == "area") {
    out = {"ground", "all", "both"};
  } else if (thing.kind == "object" && !thing.record.at("a").asStr().empty()) {
    out.push_back("m:*");
    for (const std::string& name : modelMaterials(thing)) out.push_back("m:" + name);
  }
  return out;
}

std::string surfaceKey(const Thing& thing, const std::string& part) {
  if ((thing.kind != "edge" && thing.kind != "node") || thing.ref.n < 0) return "";
  return thing.kind + ":" + std::to_string(thing.ref.n) + ":" + part;
}

std::optional<SurfaceNow> surfaceNow(const Editor& ed, const Thing& thing, const std::string& part) {
  const auto read = [](const Json& t) {
    SurfaceNow now;
    now.asset = t.at("a").asStr();
    now.m = t.at("m").isNumber() ? t.at("m").number : 0;
    now.r = t.at("r").isNumber() ? t.at("r").number : 0;
    now.uo = t.at("uo").isNumber() ? t.at("uo").number : 0;
    now.vo = t.at("vo").isNumber() ? t.at("vo").number : 0;
    now.patch = t.at("patch").isBool() && t.at("patch").boolean;
    return now;
  };
  if (thing.kind == "area") {
    const Json& t = thing.record.at("rule").at("tex");
    if (!t.isObject() || t.at("on").asStr() != part || t.at("a").asStr().empty()) return std::nullopt;
    SurfaceNow now = read(t);
    now.area = thing.ref.p;
    return now;
  }
  if (thing.kind == "object") {
    if (part.rfind("m:", 0) != 0) return std::nullopt;
    const Json& t = thing.record.at("tex").at(part.substr(2));
    if (!t.isObject() || t.at("a").asStr().empty()) return std::nullopt;
    return read(t);
  }
  const std::string key = surfaceKey(thing, part);
  if (key.empty()) return std::nullopt;
  std::optional<SurfaceNow> found;
  for (const patch::AreaRule& a : ed.areas()) {
    const Json& t = a.rule.at("tex");
    if (!t.isObject() || t.at("of").asStr() != key || t.at("a").asStr().empty()) continue;
    // (the last one applies)
    SurfaceNow now = read(t);
    now.area = a.p;
    found = now;
  }
  return found;
}

std::vector<double> surfaceOutline(const Editor& ed, const Thing& thing, const std::string& part, std::vector<double>* along) {
  std::vector<double> ring;
  World* w = worldOf(ed);
  if (!w || thing.ref.n < 0) return ring;
  if (thing.kind == "edge") {
    const Edge* e = w->edges[thing.ref.n];
    if (!e || e->pl.pts.size() < 6) return ring;
    // between its junctions (a road without one at an end: to its end); a road shorter than its junctions' reach: all of it
    double s0 = std::max(0.0, e->cutA), s1 = std::min(e->len, e->len - e->cutB);
    if (!(s1 - s0 > 1)) {
      s0 = 0;
      s1 = e->len;
    }
    const std::vector<double> line = slicePolyline(e->pl, s0, s1);
    if (line.size() < 6) return ring;
    // (out to its pavements and the kerb's skirt; the verges lie beyond them)
    const double beyond = part == "road" ? 0.3 : part == "verge" || part == "all" ? 3.0 : 1.2;
    const double left = e->width / 2 + (part == "road" ? std::max(0.0, e->swL) : e->swL) + beyond, right = e->width / 2 + (part == "road" ? std::max(0.0, e->swR) : e->swR) + beyond;
    const std::vector<double> l = offsetPolyline(line, left), r = offsetPolyline(line, -right);
    for (size_t i = 0; i + 2 < l.size(); i += 3) ring.insert(ring.end(), {l[i], l[i + 2]});
    for (size_t i = r.size(); i >= 3; i -= 3) ring.insert(ring.end(), {r[i - 3], r[i - 1]});
    if (along) {
      along->clear();
      for (size_t i = 0; i + 2 < line.size(); i += 3) along->insert(along->end(), {line[i], line[i + 2]});
    }
    return cm(thinned(ring));
  }
  if (thing.kind == "node") {
    const Node* n = w->nodes[thing.ref.n];
    if (!n || n->stub || !n->shape || n->shape->ring.size() < 6) return ring;
    double walk = 0;
    for (const JunctionCorner& c : n->shape->corners) walk = std::max(walk, std::max(c.swA, c.swB));
    const double grow = part == "road" ? 0.3 : walk + 1.2;
    double mx = 0, mz = 0;
    patch::ringMiddle(n->shape->ring, mx, mz);
    for (size_t i = 0; i + 1 < n->shape->ring.size(); i += 2) {
      const double dx = n->shape->ring[i] - mx, dz = n->shape->ring[i + 1] - mz, d = std::hypot(dx, dz);
      const double f = d > 1e-6 ? (d + grow) / d : 1;
      ring.insert(ring.end(), {mx + dx * f, mz + dz * f});
    }
    return cm(thinned(ring));
  }
  return ring;
}

bool setSurface(Editor& ed, const Thing& thing, const std::string& part, const std::string& asset, double metres, double turn) {
  if (!thing.editable()) return false;
  if (!asset.empty() && !isPicture(asset)) return false;
  // (how large a picture lies is always written down: the asset's own size where none is said – a game that has the
  //  patch but not yet the asset's record lays it the same)
  if (!asset.empty() && thing.kind != "object" && !(metres > 0)) {
    const patch::AssetMeta* meta = patch::Assets::get().meta(asset);
    metres = meta && meta->tile > 0 ? meta->tile : 3;
  }
  const std::vector<std::string> parts = surfaceParts(ed, thing);
  if (std::find(parts.begin(), parts.end(), part) == parts.end()) return false;
  const std::optional<SurfaceNow> now = surfaceNow(ed, thing, part);
  if (asset.empty() && !now) return false;
  if (now && now->asset == asset && std::abs(now->m - (metres > 0 ? r2(metres) : 0)) < 1e-9 && std::abs(now->r - turn) < 0.05) return false;

  // a thing's model: its record's `tex`, per material
  if (thing.kind == "object") {
    const std::string slot = part.substr(2);
    Json tex = thing.record.at("tex").isObject() ? thing.record.at("tex") : Json::makeObject();
    if (asset.empty()) tex.object.erase(slot);
    else tex.set(slot, texOf(asset, metres, turn));
    Step s;
    s.label = "ed.t26.step.surface";
    s.what = thing.label;
    patch::Op o;
    o.op = "set";
    o.t = thing.ref;
    o.v = Json::makeObject();
    o.v.set("tex", tex.object.empty() ? Json() : tex);
    o.was = Json::makeObject();
    o.was.set("tex", thing.record.at("tex"));
    s.ops.push_back(std::move(o));
    return ed.apply(std::move(s));
  }

  // an area the player drew: its own rule
  if (thing.kind == "area") {
    if (!ed.selected || ed.selected->kind != "area" || ed.selected->ref.p != thing.ref.p) {
      if (!ed.selectArea(thing.ref.p)) return false;
    }
    if (asset.empty()) {
      // (an area that was only the picture goes with it)
      const Json& rule = ed.selected->record.at("rule");
      if (rule.isObject() && rule.object.size() == 1 && rule.has("tex")) return ed.removeArea();
      return ed.setAreaRule("tex", Json());
    }
    return ed.setAreaRule("tex", patch::texRecord(asset, metres, turn, part, "", {}, now ? now->uo : 0.0, now ? now->vo : 0.0, now && now->patch));
  }

  // a road, a junction: an area of its footprint, made for it
  const std::string key = surfaceKey(thing, part);
  bool done = false;
  if (now && !now->area.empty() && ed.selectArea(now->area)) {
    if (asset.empty()) done = ed.removeArea();
    else {
      Json tex = ed.selected->record.at("rule").at("tex");
      tex.set("a", Json(asset));
      tex.set("m", Json(r2(std::clamp(metres, 0.05, 500.0))));
      if (std::abs(turn) > 1e-9) tex.set("r", Json(std::round(turn * 10) / 10));
      else tex.object.erase("r");
      done = ed.setAreaRule("tex", tex);
    }
  } else if (!asset.empty()) {
    std::vector<double> along;
    const std::vector<double> ring = surfaceOutline(ed, thing, part, &along);
    if (!outlineOk(ring)) return false;
    Json rule = Json::makeObject();
    rule.set("tex", patch::texRecord(asset, metres, turn, part, key, along));
    done = ed.addArea(ring, rule);
  }
  // (the road stays the thing being worked on)
  ed.select(thing);
  return done;
}

bool addSurface(Editor& ed, const std::vector<double>& outline, const std::string& on, const std::string& asset, double metres, double turn) {
  if (!isPicture(asset) || (on != "ground" && on != "all" && on != "both") || !patchOutlineOk(outline)) return false;
  if (!(metres > 0)) {
    const patch::AssetMeta* meta = patch::Assets::get().meta(asset);
    metres = meta && meta->tile > 0 ? meta->tile : 3;
  }
  Json rule = Json::makeObject();
  rule.set("tex", patch::texRecord(asset, metres, turn, on));
  return ed.addArea(outline, rule);
}

bool addSurfacePatch(Editor& ed, const std::vector<double>& outline, const std::string& asset, double metres, double turn, double uo, double vo) {
  if (!isPicture(asset) || !patchOutlineOk(outline)) return false;
  if (!(metres > 0)) {
    const patch::AssetMeta* meta = patch::Assets::get().meta(asset);
    metres = meta && meta->tile > 0 ? meta->tile : 3;
  }
  const double u = uo - std::floor(uo);
  const double v = vo - std::floor(vo);
  Json rule = Json::makeObject();
  rule.set("tex", patch::texRecord(asset, metres, turn, "both", "", {}, u, v, true));
  return ed.addArea(outline, rule);
}

namespace {
double hash01(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return static_cast<double>(s & 0x00ffffffu) / static_cast<double>(0x01000000u);
}
}  // namespace

int scatterSurfacePatches(Editor& ed, double x, double z, double side, int count, double spread, const std::string& asset, double metres, uint32_t seed) {
  if (!isPicture(asset) || count < 1 || !ed.host().map || !ed.host().map->pieces) return 0;
  const double sz = std::clamp(side, 0.10, 200.0);
  const int n = std::clamp(count, 1, 24);
  if (!(metres > 0)) {
    const patch::AssetMeta* meta = patch::Assets::get().meta(asset);
    metres = meta && meta->tile > 0 ? meta->tile : 3;
  }
  uint32_t rng = seed ? seed : 0x9e3779b9u;
  const double rad = std::max(sz * 0.8, spread);
  Step step;
  step.label = "ed.t26.step.patchScatter";
  step.what = std::to_string(n);
  patch::Ref lastRef;
  std::vector<std::pair<double, double>> placed;
  for (int i = 0; i < n; i++) {
    double px = x, pz = z;
    if (n > 1) {
      // Golden-angle spiral distribution with gentle random jitter so pieces spread cleanly without stacking identically
      for (int tries = 0; tries < 8; tries++) {
        const double ang = i * 2.399963229728653 + (hash01(rng) - 0.5) * 0.55;
        const double r = rad * std::sqrt((i + 0.35 + hash01(rng) * 0.45) / static_cast<double>(n));
        const double cx = x + std::cos(ang) * r;
        const double cz = z + std::sin(ang) * r;
        bool clear = true;
        for (const auto& [ox, oz] : placed)
          if (std::hypot(cx - ox, cz - oz) < sz * 0.85) clear = false;
        px = cx;
        pz = cz;
        if (clear) break;
      }
    }
    placed.emplace_back(px, pz);
    const double yaw = n > 1 ? hash01(rng) * 6.283185307179586 : 0.0;
    const double uo = hash01(rng);
    const double vo = hash01(rng);
    const double turnDeg = std::round(hash01(rng) * 360.0);
    const std::vector<double> ring = surfaceRect(px, pz, sz, sz, yaw);
    if (!patchOutlineOk(ring)) continue;
    patch::Op o;
    o.op = "area";
    o.id = ed.session.newThingId();
    for (double v : ring) o.p.push_back(r2(v));
    o.rule = Json::makeObject();
    o.rule.set("tex", patch::texRecord(asset, metres, turnDeg, "both", "", {}, uo, vo, true));
    lastRef = ed.session.madeRef("area", o.id);
    step.ops.push_back(std::move(o));
  }
  const int made = static_cast<int>(step.ops.size());
  if (!made) return 0;
  return ed.apply(std::move(step), lastRef) ? made : 0;
}

bool rerollSurfaceCrop(Editor& ed, const Thing& thing, const std::string& part, uint32_t seed) {
  const std::optional<SurfaceNow> now = surfaceNow(ed, thing, part);
  if (!now || now->asset.empty() || thing.kind == "object") return false;
  uint32_t rng = seed ? seed : 0x517cc1b7u;
  const double uo = hash01(rng);
  const double vo = hash01(rng);
  if (thing.kind == "area") {
    if (!ed.selected || ed.selected->kind != "area" || ed.selected->ref.p != thing.ref.p) {
      if (!ed.selectArea(thing.ref.p)) return false;
    }
    return ed.setAreaRule("tex", patch::texRecord(now->asset, now->m, now->r, part, "", {}, uo, vo, now->patch));
  }
  if (!now->area.empty() && ed.selectArea(now->area)) {
    Json tex = ed.selected->record.at("rule").at("tex");
    tex.set("uo", Json(std::round(uo * 10000) / 10000));
    tex.set("vo", Json(std::round(vo * 10000) / 10000));
    const bool ok = ed.setAreaRule("tex", tex);
    ed.select(thing);
    return ok;
  }
  return false;
}

std::vector<double> surfaceSquare(double x, double z, double side) {
  const double h = std::max(0.10, side) / 2;
  return {x - h, z - h, x + h, z - h, x + h, z + h, x - h, z + h};
}

std::vector<double> surfaceRect(double x, double z, double w, double d, double yawRad) {
  const double hw = std::max(0.10, w) * 0.5;
  const double hd = std::max(0.10, d) * 0.5;
  const double c = std::cos(yawRad), s = std::sin(yawRad);
  const double cx[4] = {-hw, hw, hw, -hw};
  const double cz[4] = {-hd, -hd, hd, hd};
  std::vector<double> out;
  out.reserve(8);
  for (int i = 0; i < 4; i++) {
    out.push_back(x + cx[i] * c - cz[i] * s);
    out.push_back(z + cx[i] * s + cz[i] * c);
  }
  return out;
}

}  // namespace fs::ed
