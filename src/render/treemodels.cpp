// SPDX-License-Identifier: AGPL-3.0-only
#include "render/treemodels.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "engine/renderer.h"
#include "patch/treemodel.h"
#include "render/assetmodels.h"
#include "render/props.h"
#include "platform/plat.h"

namespace fs {

namespace {

size_t trianglesOf(const BufferGeometry& g) {
  if (g.index) return g.index->count() / 3;
  const AttrPtr pos = g.getAttribute("position");
  return pos ? pos->count() / 3 : 0;
}

bool seeThrough(const Material& m) { return m.alphaTest > 0 || m.transparent; }

/**
 * three upright quads 60° apart round the upright through (cx, cz) – the middle of the model's bounds – each `hw` to
 * either side, from y0 to y1, both ways round (normals up: lit as a crown from above)
 */
GeometryPtr crossedQuads(double cx, double cz, double hw, double y0, double y1) {
  std::vector<float> pos, nor, uv;
  std::vector<uint32_t> idx;
  for (int q = 0; q < 3; q++) {
    const double a = q * M_PI / 3, c = std::cos(a), s = std::sin(a);
    const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
    for (const auto& [u, v] : std::vector<std::pair<double, double>>{{0, 0}, {1, 0}, {1, 1}, {0, 1}}) {
      const double x = (u * 2 - 1) * hw, y = y0 + v * (y1 - y0);
      pos.insert(pos.end(), {static_cast<float>(cx + x * c), static_cast<float>(y), static_cast<float>(cz - x * s)});
      nor.insert(nor.end(), {0, 1, 0});
      uv.insert(uv.end(), {static_cast<float>(u), static_cast<float>(v)});
    }
    idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3, base, base + 2, base + 1, base, base + 3, base + 2});
  }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("normal", attr(std::move(nor), 3));
  g->setAttribute("uv", attr(std::move(uv), 2));
  g->setIndex(idx);
  g->computeBoundingSphere();
  return g;
}

std::shared_ptr<InstancedMesh> instanced(const GeometryPtr& g, const MaterialPtr& m, int capacity, const std::string& name, bool shadows) {
  auto mesh = make<InstancedMesh>(g, m, std::max(1, capacity));
  mesh->count = 0;
  mesh->castShadow = shadows;
  mesh->receiveShadow = true;
  mesh->frustumCulled = false;
  mesh->name = name;
  return mesh;
}

}  // namespace

int treeFullCount(double triangles, bool phone) {
  const double budget = phone ? TREE_FULL_BUDGET_PHONE : TREE_FULL_BUDGET_DESKTOP;
  return static_cast<int>(std::clamp(std::floor(budget / std::max(1.0, triangles)), 1.0, 48.0));
}

GeometryPtr thinned(const BufferGeometry& g, double keep, bool grow) {
  const AttrPtr pos = g.getAttribute("position"), nor = g.getAttribute("normal"), uv = g.getAttribute("uv");
  auto out = make<BufferGeometry>();
  if (!pos) return out;
  keep = std::clamp(keep, 0.0, 1.0);
  const double f = grow && keep > 0 ? std::min(2.5, 1 / std::sqrt(keep)) : 1;
  const size_t tris = trianglesOf(g);
  const auto corner = [&](size_t k) { return g.index ? static_cast<size_t>(g.index->getX(k)) : k; };
  std::vector<float> p, n, t;
  p.reserve(static_cast<size_t>(static_cast<double>(tris) * keep * 9 * 1.1) + 9);
  for (size_t first = 0; first < tris; first += 2) {
    if (hash01(static_cast<double>(first / 2) * 7 + 3) >= keep) continue;
    const size_t last = std::min(tris, first + 2);
    double cx = 0, cy = 0, cz = 0;
    int nc = 0;
    for (size_t tri = first; tri < last; tri++)
      for (size_t c = 0; c < 3; c++) {
        const size_t v = corner(tri * 3 + c);
        if (v >= pos->count()) continue;
        cx += pos->getX(v), cy += pos->getY(v), cz += pos->getZ(v);
        nc++;
      }
    if (nc == 0) continue;
    cx /= nc, cy /= nc, cz /= nc;
    for (size_t tri = first; tri < last; tri++) {
      bool ok = true;
      for (size_t c = 0; c < 3; c++) ok = ok && corner(tri * 3 + c) < pos->count();
      if (!ok) continue;
      for (size_t c = 0; c < 3; c++) {
        const size_t v = corner(tri * 3 + c);
        p.insert(p.end(), {static_cast<float>(cx + (pos->getX(v) - cx) * f), static_cast<float>(cy + (pos->getY(v) - cy) * f), static_cast<float>(cz + (pos->getZ(v) - cz) * f)});
        if (nor && v < nor->count()) n.insert(n.end(), {static_cast<float>(nor->getX(v)), static_cast<float>(nor->getY(v)), static_cast<float>(nor->getZ(v))});
        if (uv && v < uv->count()) t.insert(t.end(), {static_cast<float>(uv->getX(v)), static_cast<float>(uv->getY(v))});
      }
    }
  }
  const size_t verts = p.size() / 3;
  out->setAttribute("position", attr(std::move(p), 3));
  if (n.size() == verts * 3) out->setAttribute("normal", attr(std::move(n), 3));
  else out->computeVertexNormals();
  if (t.size() == verts * 2 && verts > 0) out->setAttribute("uv", attr(std::move(t), 2));
  out->computeBoundingSphere();
  return out;
}

TreeModelRenderer::TreeModelRenderer() { group->name = "tree models"; }

TreeModelRenderer::~TreeModelRenderer() {
  for (auto& [a, m] : models_) {
    for (Part& p : m.full) p.mesh->dispose();
    for (Part& p : m.mid) p.mesh->dispose();
    if (m.far) m.far->dispose();
  }
  for (const auto& s : stock_)
    if (s) s->dispose();
}

void TreeModelRenderer::add(const std::string& tile, const std::vector<TileObject>& objects) {
  std::vector<Tree> list;
  for (const TileObject& o : objects) {
    Tree t;
    if (!patch::treeOf(o, t.kind, t.h) || !o.a || o.a->empty()) continue;
    t.asset = *o.a;
    t.x = o.x;
    t.y = objectY(o);
    t.z = o.z;
    t.yaw = o.yaw.value_or(0);
    t.s = objectScale(o)[1];
    list.push_back(std::move(t));
    if (!models_.count(list.back().asset)) {
      Model m;
      m.asset = list.back().asset;
      models_.emplace(m.asset, std::move(m));
      // (asked for once: its bytes are fetched if a patch names them at an address – AssetModels makes it when they come)
      AssetModels::get().instance(list.back().asset);
    }
  }
  if (list.empty()) {
    if (perTile_.erase(tile)) dirty_ = true;
    return;
  }
  perTile_[tile] = std::move(list);
  dirty_ = true;
}

void TreeModelRenderer::remove(const std::string& tile) {
  if (perTile_.erase(tile)) dirty_ = true;
}

bool TreeModelRenderer::build(Model& m) {
  if (m.made || !AssetModels::get().ready(m.asset)) return false;
  ObjectPtr model = AssetModels::get().instance(m.asset);
  model->updateMatrixWorld(true);
  std::vector<std::shared_ptr<Mesh>> meshes;
  model->traverse([&](Object3D& o) {
    if (o.type == ObjectType::Mesh && static_cast<Mesh&>(o).geometry && static_cast<Mesh&>(o).material) meshes.push_back(std::static_pointer_cast<Mesh>(o.shared_from_this()));
  });
  if (meshes.empty()) return false;
  // the bounds in the model's frame, and its triangles
  m.x0 = m.y0 = m.z0 = 1e18;
  m.x1 = m.y1 = m.z1 = -1e18;
  m.triangles = 0;
  Vector3 v;
  for (const auto& mesh : meshes) {
    const BufferGeometry& g = *mesh->geometry;
    m.triangles += static_cast<double>(trianglesOf(g));
    const AttrPtr pos = g.getAttribute("position");
    if (!pos) continue;
    for (size_t i = 0; i < pos->count(); i++) {
      v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(mesh->matrixWorld);
      m.x0 = std::min(m.x0, v.x), m.x1 = std::max(m.x1, v.x);
      m.y0 = std::min(m.y0, v.y), m.y1 = std::max(m.y1, v.y);
      m.z0 = std::min(m.z0, v.z), m.z1 = std::max(m.z1, v.z);
    }
  }
  if (!(m.y1 > m.y0)) return false;
  // the lighter copy: the large meshes thinned (the leaves grown), the small ones whole
  const double target = phone ? TREE_MID_TRIANGLES_PHONE : TREE_MID_TRIANGLES_DESKTOP;
  double small = 0, large = 0;
  for (const auto& mesh : meshes) {
    const double t = static_cast<double>(trianglesOf(*mesh->geometry));
    (t < 0.12 * m.triangles && !seeThrough(*mesh->material) ? small : large) += t;
  }
  const double keep = m.triangles <= target ? 1.0 : std::clamp((target - std::min(small, target * 0.5)) / std::max(1.0, large), 0.01, 1.0);
  // (a model so heavy that its copy would keep less than a fifth of its leaves – a sapling of 400 000 triangles kept 3 %,
  //  a few twigs in the air – has no lighter copy: the picture is drawn from the full ones' reach on)
  const bool lighter = keep >= 0.2;
  m.midTriangles = 0;
  for (const auto& mesh : meshes) {
    const double t = static_cast<double>(trianglesOf(*mesh->geometry));
    m.full.push_back({instanced(mesh->geometry, mesh->material, 4, "trees:model:full", true), mesh->matrixWorld});
    group->add(m.full.back().mesh);
    if (!lighter) continue;
    const bool whole = keep >= 1 || (t < 0.12 * m.triangles && !seeThrough(*mesh->material));
    const GeometryPtr light = whole ? mesh->geometry : thinned(*mesh->geometry, keep, seeThrough(*mesh->material));
    m.midTriangles += static_cast<double>(trianglesOf(*light));
    m.mid.push_back({instanced(light, mesh->material, 8, "trees:model:mid", true), mesh->matrixWorld});
    group->add(m.mid.back().mesh);
  }
  m.made = true;
  return true;
}

bool TreeModelRenderer::makePicture(Model& m) {
  if (!renderer || !renderer->available() || !m.made || m.picture || m.pictureFailed) return false;
  // (its pictures decoded first – drawn before, the picture would be of the bare colours; a picture that never comes:
  //  drawn without it after a while)
  bool decoded = true;
  for (const Part& p : m.full)
    if (const TexturePtr& t = p.mesh->material->map; t && !t->image && !t->data) decoded = false;
  if (!decoded && ++m.pictureWaits < 600) return false;
  // (the model from the front, unlit – its colours as its pictures have them; the quads are lit where they stand)
  const int side = phone ? 128 : 256;
  auto target = make<RenderTarget>(side, side, true);
  // (with its smaller copies: far off a thin crown is not lost between the pixels the quads take)
  target->texture->generateMipmaps = true;
  target->texture->minFilter = Filter::LinearMipmapLinear;
  target->texture->magFilter = Filter::Linear;
  auto scene = make<Scene>();
  for (const Part& p : m.full) {
    const Material& src = *p.mesh->material;
    MaterialPtr flat = basic({.color = src.color, .map = src.map, .side = Side::Double, .fog = false, .toneMapped = false, .alphaTest = std::max(0.5, src.alphaTest)});
    auto mesh = make<Mesh>(p.mesh->geometry, flat);
    mesh->matrixAutoUpdate = false;
    mesh->matrix.copy(p.at);
    mesh->frustumCulled = false;
    scene->add(mesh);
  }
  // (framed on the model itself: its width from the front – the deeper of its two widths, as the quads turn –, its
  //  middle where it is; a model whose foot is not under its middle keeps it there)
  const double cx = (m.x0 + m.x1) / 2, cz = (m.z0 + m.z1) / 2;
  const double hw = std::max({(m.x1 - m.x0) / 2, (m.z1 - m.z0) / 2, 0.05});
  const double depth = (m.z1 - m.z0) / 2 + 1;
  auto camera = orthographicCamera(-hw, hw, m.y1, m.y0, 0.01, depth * 2 + 1);
  camera->position.set(cx, 0, cz + depth);
  camera->updateMatrixWorld(true);
  camera->updateProjectionMatrix();
  scene->updateMatrixWorld(true);
  const RenderTargetPtr before = renderer->getRenderTarget();
  const Color clear = renderer->getClearColor();
  const double alpha = renderer->getClearAlpha();
  const bool autoClear = renderer->autoClear;
  renderer->setRenderTarget(target);
  // (what lies round the crown: transparent, of a leaf's dark green where the picture is blurred at its edge)
  renderer->setClearColor(Color(0.16, 0.22, 0.12), 0);
  renderer->autoClear = true;
  renderer->render(*scene, *camera);
  // (what came of it, said once: its pixels that are the model)
  {
    std::vector<uint8_t> px(static_cast<size_t>(side) * static_cast<size_t>(side) * 4);
    renderer->readPixels(0, 0, side, side, px.data());
    size_t solid = 0, coloured = 0;
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
      solid += px[i + 3] > 127 ? 1 : 0;
      coloured += std::abs(px[i] - 41) + std::abs(px[i + 1] - 56) + std::abs(px[i + 2] - 31) > 30 ? 1 : 0;
    }
    plat::log("[trees] the far picture of " + m.asset + ": " + std::to_string(solid) + " solid, " + std::to_string(coloured) + " coloured of " + std::to_string(side * side) + " pixels; " +
              std::to_string(static_cast<long>(m.triangles)) + " triangles, " + std::to_string(m.full.size()) + " meshes");
  }
  renderer->setRenderTarget(before);
  renderer->setClearColor(clear, alpha);
  renderer->autoClear = autoClear;
  m.picture = target;
  MaterialPtr mat = lambert({.map = target->texture, .alphaTest = 0.3});
  m.far = instanced(crossedQuads(cx, cz, hw, m.y0, m.y1), mat, 16, "trees:model:far", false);
  plat::log("[trees] its quads: " + std::to_string(2 * hw) + " wide, " + std::to_string(m.y1 - m.y0) + " high (the model's own metres), round " + std::to_string(cx) + ", " + std::to_string(cz));
  group->add(m.far);
  return true;
}

void TreeModelRenderer::grow(std::vector<Part>& parts, size_t need) {
  for (Part& p : parts) {
    if (static_cast<size_t>(p.mesh->capacity()) >= need) continue;
    const std::shared_ptr<InstancedMesh> old = p.mesh;
    p.mesh = instanced(old->geometry, old->material, static_cast<int>(std::max(need, static_cast<size_t>(old->capacity()) * 2)), old->name, old->castShadow);
    group->remove(old);
    old->dispose();
    group->add(p.mesh);
  }
}

void TreeModelRenderer::growFar(Model& m, size_t need) {
  if (!m.far || static_cast<size_t>(m.far->capacity()) >= need) return;
  const std::shared_ptr<InstancedMesh> old = m.far;
  m.far = instanced(old->geometry, old->material, static_cast<int>(std::max(need, static_cast<size_t>(old->capacity()) * 2)), old->name, false);
  group->remove(old);
  old->dispose();
  group->add(m.far);
}

void TreeModelRenderer::update(double x, double z) {
  bool made = false;
  for (auto& [a, m] : models_) {
    if (!m.made && build(m)) made = true;
    if (m.made && renderer && !m.picture && !m.pictureFailed) {
      if (makePicture(m)) made = true;
      else m.pictureFailed = !renderer->available();
    }
  }
  if (!made && !dirty_ && std::hypot(x - lastX_, z - lastZ_) < 4) return;
  dirty_ = false;
  lastX_ = x;
  lastZ_ = z;
  struct Near {
    double d;
    const Tree* t;
  };
  std::unordered_map<std::string, std::vector<Near>> by;
  std::vector<std::vector<const Tree*>> stockBy(patch::TREE_KINDS);
  for (const auto& [key, list] : perTile_)
    for (const Tree& t : list) {
      const auto it = models_.find(t.asset);
      if (it == models_.end() || !it->second.made) stockBy[static_cast<size_t>(std::clamp(t.kind, 0, patch::TREE_KINDS - 1))].push_back(&t);
      else by[t.asset].push_back({std::hypot(t.x - x, t.z - z), &t});
    }
  Matrix4 inst, out;
  Quaternion q;
  const Vector3 up(0, 1, 0);
  const auto place = [&](const Tree& t) {
    q.setFromAxisAngle(up, t.yaw);
    inst.compose(Vector3(t.x, t.y, t.z), q, Vector3(t.s, t.s, t.s));
  };
  for (auto& [a, m] : models_) {
    m.full_ = m.mid_ = m.far_ = 0;
    std::vector<Near>& list = by[a];
    std::sort(list.begin(), list.end(), [](const Near& p, const Near& r) { return p.d < r.d; });
    const size_t fullCap = static_cast<size_t>(treeFullCount(m.triangles, phone));
    // (without the picture the lighter copy is drawn far off too – within 400 m, at most 400 of them)
    const bool pictures = m.far != nullptr;
    const size_t midCap = pictures ? midCount : std::max<size_t>(midCount, 400);
    const double midFar = pictures ? midReach : 400;
    std::vector<const Tree*> full, mid, far;
    for (const Near& n : list) {
      if (n.d < nearReach && full.size() < fullCap) full.push_back(n.t);
      else if (!m.mid.empty() && n.d < midFar && mid.size() < midCap) mid.push_back(n.t);
      else if (pictures) {
        // (far off, a share of them – as the stock trees: render/props.cpp PropRenderer::update – the same ones each time)
        const double share = (n.d < 420 ? 1 : n.d < 800 ? 0.55 : n.d < 1200 ? 0.3 : 0.16) * density;
        if (share < 1 && hash01(std::floor(n.t->x * 4) * 7919 + std::floor(n.t->z * 4)) >= share) continue;
        far.push_back(n.t);
      } else if (m.mid.empty()) {
        // (a heavy model without its lighter copy, its picture not made yet: the stock tree stands in meanwhile)
        stockBy[static_cast<size_t>(std::clamp(n.t->kind, 0, patch::TREE_KINDS - 1))].push_back(n.t);
      }
    }
    if (!m.made) continue;
    grow(m.full, full.size());
    grow(m.mid, mid.size());
    const auto lay = [&](std::vector<Part>& parts, const std::vector<const Tree*>& trees) {
      for (Part& p : parts) {
        for (size_t i = 0; i < trees.size(); i++) {
          place(*trees[i]);
          p.mesh->setMatrixAt(static_cast<int>(i), out.multiplyMatrices(inst, p.at));
        }
        p.mesh->count = static_cast<int>(trees.size());
        p.mesh->castShadow = shadows;
        p.mesh->instanceMatrix->needsUpdate();
      }
    };
    lay(m.full, full);
    lay(m.mid, mid);
    if (m.far) {
      growFar(m, far.size());
      for (size_t i = 0; i < far.size(); i++) {
        place(*far[i]);
        m.far->setMatrixAt(static_cast<int>(i), inst);
      }
      m.far->count = static_cast<int>(far.size());
      m.far->instanceMatrix->needsUpdate();
    }
    m.full_ = full.size();
    m.mid_ = mid.size();
    m.far_ = far.size();
  }
  // (said when it changes: how many of each level – the console of the browser, the logs of the tests)
  {
    size_t f = 0, md = 0, fr = 0;
    for (const auto& [a, m] : models_) f += m.full_, md += m.mid_, fr += m.far_;
    std::string first;
    for (const auto& [a, m] : models_)
      if (m.far && m.far_ > 0 && first.empty()) {
        Matrix4 at;
        m.far->getMatrixAt(0, at);
        first = " – a picture at " + std::to_string(static_cast<long>(at.elements[12])) + ", " + std::to_string(static_cast<long>(at.elements[13])) + ", " + std::to_string(static_cast<long>(at.elements[14])) +
                ", scale " + std::to_string(std::hypot(at.elements[0], at.elements[1], at.elements[2]));
      }
    const std::string said = std::to_string(f) + " in full, " + std::to_string(md) + " lighter, " + std::to_string(fr) + " pictures";
    // (the first few times only: not a line each time the viewer has gone 4 m)
    if (said != said_ && saidTimes_ < 6 && f + md + fr > 0) {
      said_ = said;
      saidTimes_++;
      plat::log("[trees] drawn with a model: " + said + first);
    }
  }
  // the trees whose model is not here (yet): as the stock tree of their kind and height
  stockShown_ = 0;
  if (stock) {
    if (stock_.size() < static_cast<size_t>(patch::TREE_KINDS)) stock_.resize(patch::TREE_KINDS);
    for (int k = 0; k < patch::TREE_KINDS; k++) {
      const std::vector<const Tree*>& trees = stockBy[static_cast<size_t>(k)];
      std::shared_ptr<InstancedMesh>& mesh = stock_[static_cast<size_t>(k)];
      if (trees.empty() && !mesh) continue;
      if (!mesh || static_cast<size_t>(mesh->capacity()) < trees.size()) {
        const auto [geo, mat] = stock(k);
        if (!geo || !mat) continue;
        if (mesh) {
          group->remove(mesh);
          mesh->dispose();
        }
        mesh = instanced(geo, mat, static_cast<int>(std::max<size_t>(16, trees.size() * 2)), "trees:model:stock", true);
        group->add(mesh);
      }
      for (size_t i = 0; i < trees.size(); i++) {
        const Tree& t = *trees[i];
        const double wide = treeWidth(k, t.h, 0.5);
        q.setFromAxisAngle(up, t.yaw);
        inst.compose(Vector3(t.x, t.y - 0.15, t.z), q, Vector3(wide, t.h, wide));
        mesh->setMatrixAt(static_cast<int>(i), inst);
      }
      mesh->count = static_cast<int>(trees.size());
      mesh->instanceMatrix->needsUpdate();
      stockShown_ += trees.size();
    }
  }
}

RenderTargetPtr TreeModelRenderer::pictureOf(const std::string& asset) const {
  const auto it = models_.find(asset);
  return it == models_.end() ? nullptr : it->second.picture;
}

TreeModelRenderer::Stats TreeModelRenderer::stats() const {
  Stats s;
  for (const auto& [key, list] : perTile_) s.trees += list.size();
  for (const auto& [a, m] : models_) {
    s.full += m.full_;
    s.mid += m.mid_;
    s.far += m.far_;
    if (m.made) s.models++;
    if (m.far) s.pictures++;
    s.triangles += static_cast<double>(m.full_) * m.triangles + static_cast<double>(m.mid_) * m.midTriangles + static_cast<double>(m.far_) * 12;
  }
  s.stock = stockShown_;
  return s;
}

}  // namespace fs
