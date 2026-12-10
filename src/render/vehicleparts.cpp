// SPDX-License-Identifier: AGPL-3.0-only
// 2.6 lane perf: a vehicle's parts merged by what draws them (render/vehicleparts.h, docs/VEHICLE-PARTS.md)
#include "render/vehicleparts.h"

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "engine/geometries.h"

namespace fs {

bool mergeTrafficCars = true;
double trafficCarsFar = 40;

namespace {

/** may this child be folded into others? */
bool mergeable(const Object3D& o) {
  if (o.type != ObjectType::Mesh || !o.children.empty() || o.onBeforeRender || o.onAfterRender) return false;
  if (const auto it = o.userData.find("dynamic"); it != o.userData.end() && it->second != 0) return false;
  const Mesh& m = static_cast<const Mesh&>(o);
  if (!m.geometry || !m.material || !m.materials.empty() || m.material->onBeforeRender) return false;
  const BufferGeometry& g = *m.geometry;
  // (a geometry's groups count only for a mesh with several materials: one material draws it whole – a box's six are passed over)
  if (!g.position() || g.instanceCount >= 0) return false;
  return g.drawRange.start == 0 && g.drawRange.count == INT_MAX;
}

/** the attributes the material's shader reads of a geometry (beside these, a part's attributes may be left out) */
bool needs(const Material& m, const std::string& name) {
  if (name == "position" || name == "normal") return true;
  // (a shader of the game's own may read anything)
  if (m.patch || m.type == MaterialType::Shader) return true;
  if (name == "uv") return m.map || m.alphaMap || m.emissiveMap;
  if (name == "color") return m.vertexColors;
  return true;
}

/** a part left out far off (`userData["detail"]`) */
bool isDetail(const Object3D& o) {
  const auto it = o.userData.find("detail");
  return it != o.userData.end() && it->second != 0;
}

bool identity(const Matrix4& m) {
  static const Matrix4 one;
  for (int i = 0; i < 16; i++)
    if (m.e[i] != one.e[i]) return false;
  return true;
}

/** one geometry of the parts, each moved by its matrix (`at`: one for each part; empty: each part's own) (null: they do not fit together) */
GeometryPtr fold(const std::vector<Mesh*>& parts, const std::vector<Matrix4>& at = {}) {
  const Material& mat = *parts[0]->material;
  // the attributes every part has (in the first part's order) – and those the material needs must be among them
  std::vector<std::string> names;
  for (const auto& [name, a] : parts[0]->geometry->attributes) {
    bool all = true;
    for (const Mesh* p : parts) {
      const AttrPtr b = p->geometry->getAttribute(name);
      if (!b || b->itemSize != a->itemSize || b->normalized != a->normalized || b->divisor != 0 || a->divisor != 0) all = false;
    }
    if (all) names.push_back(name);
    else if (needs(mat, name)) return nullptr;
  }
  std::vector<GeometryPtr> copies;
  for (size_t pi = 0; pi < parts.size(); pi++) {
    Mesh* p = parts[pi];
    const BufferGeometry& g = *p->geometry;
    const GeometryPtr c = make<BufferGeometry>();
    for (const std::string& name : names) c->setAttribute(name, g.getAttribute(name)->clone());
    if (g.index) c->setIndex(g.index->clone());
    else {
      std::vector<uint32_t> seq(g.position()->count());
      for (size_t i = 0; i < seq.size(); i++) seq[i] = static_cast<uint32_t>(i);
      c->setIndex(seq);
    }
    p->updateMatrix();
    const Matrix4& m = at.empty() ? p->matrix : at[pi];
    // (the identity is left alone: those parts' vertices stay exactly as they were)
    if (!identity(m)) c->applyMatrix4(m);
    copies.push_back(c);
  }
  // (the indices of each part as numbers, so that 16- and 32-bit ones join)
  for (GeometryPtr& c : copies)
    if (c->index->type != AttrType::U32) {
      std::vector<uint32_t> ix(c->index->count());
      for (size_t i = 0; i < ix.size(); i++) ix[i] = static_cast<uint32_t>(c->index->getX(i));
      c->setIndex(attr(std::move(ix), 1));
    }
  GeometryPtr merged = mergeGeometries(copies, false);
  if (merged) merged->computeBoundingSphere();
  return merged;
}

}  // namespace

MergedParts mergeParts(Group& group, const std::string& key) {
  static std::map<std::string, std::vector<GeometryPtr>>* CACHE = new std::map<std::string, std::vector<GeometryPtr>>();
  struct Bucket {
    std::vector<Mesh*> parts;
  };
  std::vector<Bucket> buckets;
  MergedParts out;
  for (const ObjectPtr& c : group.children) {
    if (c->type == ObjectType::Mesh) out.before++;
    if (!mergeable(*c)) continue;
    Mesh* m = static_cast<Mesh*>(c.get());
    const auto alike = [m](const Bucket& b) {
      const Mesh& f = *b.parts[0];
      return f.material == m->material && f.renderOrder == m->renderOrder && f.castShadow == m->castShadow && f.receiveShadow == m->receiveShadow &&
             f.frustumCulled == m->frustumCulled && f.visible == m->visible && f.layers == m->layers && isDetail(f) == isDetail(*m);
    };
    auto b = std::find_if(buckets.begin(), buckets.end(), alike);
    if (b == buckets.end()) buckets.push_back(Bucket{{m}});
    else b->parts.push_back(m);
  }
  std::vector<GeometryPtr>* cached = key.empty() ? nullptr : &(*CACHE)[key];
  size_t slot = 0;
  for (const Bucket& b : buckets) {
    if (b.parts.size() < 2) continue;
    GeometryPtr geo;
    if (cached && slot < cached->size()) geo = (*cached)[slot];
    else {
      geo = fold(b.parts);
      if (cached) cached->push_back(geo);
    }
    slot++;
    if (!geo) continue;
    const Mesh& first = *b.parts[0];
    const std::shared_ptr<Mesh> merged = make<Mesh>(geo, first.material);
    // (the names the parts have in common: "lettering front", "lettering rear" … → "lettering")
    std::string name = first.name;
    for (const Mesh* p : b.parts) {
      size_t n = 0;
      while (n < name.size() && n < p->name.size() && name[n] == p->name[n]) n++;
      name.resize(n);
    }
    while (!name.empty() && name.back() == ' ') name.pop_back();
    merged->name = name;
    merged->renderOrder = first.renderOrder;
    merged->castShadow = first.castShadow;
    merged->receiveShadow = first.receiveShadow;
    merged->frustumCulled = first.frustumCulled;
    merged->visible = first.visible;
    merged->layers = first.layers;
    merged->userData["merged"] = static_cast<double>(b.parts.size());
    if (isDetail(first)) merged->userData["detail"] = 1;
    for (Mesh* p : b.parts) group.remove(p->shared_from_this());
    group.add(merged);
  }
  for (const ObjectPtr& c : group.children)
    if (c->type == ObjectType::Mesh) out.after++;
  return out;
}

std::shared_ptr<LOD> addFarLevel(Group& group, const std::string& key, double from) {
  static std::map<std::string, std::vector<GeometryPtr>>* CACHE = new std::map<std::string, std::vector<GeometryPtr>>();
  const std::shared_ptr<Group> near = make<Group>();
  near->name = "near";
  const std::shared_ptr<Group> far = make<Group>();
  far->name = "far";
  const std::vector<ObjectPtr> parts = group.children;
  // the parts that move, held still: their meshes by what draws them, each with its place in the vehicle
  struct Frozen {
    std::vector<Mesh*> meshes;
    std::vector<Matrix4> at;
  };
  std::vector<Frozen> frozen;
  group.updateMatrixWorld(true);
  Matrix4 toRoot = group.matrixWorld;
  toRoot.invert();
  for (const ObjectPtr& c : parts) {
    group.remove(c);
    near->add(c);
    if (isDetail(*c) || !c->visible) continue;
    if (c->type == ObjectType::Mesh && c->children.empty()) {
      const Mesh& m = static_cast<const Mesh&>(*c);
      const std::shared_ptr<Mesh> copy = make<Mesh>(m.geometry, m.material);
      copy->materials = m.materials;
      copy->name = m.name;
      copy->position = m.position;
      copy->quaternion = m.quaternion;
      copy->scale = m.scale;
      copy->renderOrder = m.renderOrder;
      copy->castShadow = m.castShadow;
      copy->receiveShadow = m.receiveShadow;
      copy->frustumCulled = m.frustumCulled;
      copy->layers = m.layers;
      copy->userData = m.userData;
      far->add(copy);
    } else if (const auto it = c->userData.find("freeze"); it != c->userData.end() && it->second != 0) {
      c->traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh || !o.visible || isDetail(o)) return;
        Mesh& m = static_cast<Mesh&>(o);
        if (!m.material || !m.materials.empty() || !m.geometry) return;
        auto f = std::find_if(frozen.begin(), frozen.end(), [&](const Frozen& x) {
          const Mesh& a = *x.meshes[0];
          return a.material == m.material && a.castShadow == m.castShadow && a.receiveShadow == m.receiveShadow && a.renderOrder == m.renderOrder;
        });
        if (f == frozen.end()) {
          frozen.push_back({});
          f = frozen.end() - 1;
        }
        f->meshes.push_back(&m);
        Matrix4 rel;
        rel.multiplyMatrices(toRoot, o.matrixWorld);
        f->at.push_back(rel);
      });
    }
  }
  std::vector<GeometryPtr>* cached = key.empty() ? nullptr : &(*CACHE)[key];
  for (size_t i = 0; i < frozen.size(); i++) {
    GeometryPtr geo;
    if (cached && i < cached->size()) geo = (*cached)[i];
    else {
      geo = fold(frozen[i].meshes, frozen[i].at);
      if (cached) cached->push_back(geo);
    }
    if (!geo) continue;
    const Mesh& first = *frozen[i].meshes[0];
    const std::shared_ptr<Mesh> m = make<Mesh>(geo, first.material);
    m->name = "still";
    m->castShadow = first.castShadow;
    m->receiveShadow = first.receiveShadow;
    m->renderOrder = first.renderOrder;
    far->add(m);
  }
  const std::shared_ptr<LOD> lod = make<LOD>();
  lod->name = "detail by distance";
  lod->addLevel(near, 0);
  lod->addLevel(far, from, 0.1);
  group.add(lod);
  return lod;
}

}  // namespace fs
