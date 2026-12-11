// SPDX-License-Identifier: AGPL-3.0-only
#include "render/assetmodels.h"

#include <algorithm>

#include "engine/geometries.h"
#include "world/assets.h"
#include "platform/canvas.h"
#include "render/skinmat.h"

namespace fs {

namespace {

// Желаемое ограничение стороны текстуры по умолчанию для ассетов Poly Haven (устанавливается
// при rescale через setTextureMaxSide или по VRAM-бюджету в trimCache и применяется сразу в came()).
int gDesiredMaxSide = 0;
int gLastBudgetTier = 0;

bool isPolyHavenAsset(const patch::AssetMeta* meta) {
  return meta && meta->from.rfind("polyhaven:", 0) == 0;
}

int desiredCapFor(const std::unordered_map<std::string, int>& perAsset, const std::string& id, const patch::AssetMeta* meta, bool isDataMap) {
  if (const auto it = perAsset.find(id); it != perAsset.end() && it->second > 0) return it->second;
  if (gDesiredMaxSide > 0 && isPolyHavenAsset(meta)) {
    return isDataMap ? std::min(gDesiredMaxSide, 1024) : gDesiredMaxSide;
  }
  return 0;
}

Task<void> decodeTexture(TexturePtr t, std::shared_ptr<const Bytes> bytes, std::string mime, int maxSide = 0) {
  Image img = co_await decodeImage(*bytes, mime);
  if (!img) co_return;
  if (maxSide > 0 && (img.width > maxSide || img.height > maxSide)) {
    const double scale = static_cast<double>(maxSide) / static_cast<double>(std::max(img.width, img.height));
    const int w = std::max(1, static_cast<int>(std::lround(img.width * scale)));
    const int h = std::max(1, static_cast<int>(std::lround(img.height * scale)));
    Canvas c(w, h);
    Ctx2D g = c.getContext2D();
    g.drawImage(img, 0, 0, w, h);
    freeImage(img);
    if (t->ownsImage && t->image > 0) {
      Image old;
      old.handle = t->image;
      freeImage(old);
      t->image = 0;
    }
    if (t->canvas) {
      t->canvas.width(0);
      t->canvas.height(0);
    }
    t->canvas = c;
    t->releaseSourceAfterUpload = true;
    t->width = w;
    t->height = h;
    t->needsUpdate();
    co_return;
  }
  if (t->ownsImage && t->image > 0) {
    Image old;
    old.handle = t->image;
    freeImage(old);
  }
  if (t->canvas) {
    t->canvas.width(0);
    t->canvas.height(0);
    t->canvas = Canvas{};
  }
  t->image = img.handle;
  t->ownsImage = true;
  t->releaseSourceAfterUpload = true;
  t->width = img.width;
  t->height = img.height;
  t->needsUpdate();
}

const GeometryPtr& unitBox() {
  static const auto* g = new GeometryPtr([] {
    // (a box of 1 m from its foot up, its middle over the origin)
    GeometryPtr b = boxGeometry(1, 1, 1);
    b->translate(0, 0.5, 0);
    return b;
  }());
  return *g;
}

const MaterialPtr& standInMaterial() {
  static const auto* m = new MaterialPtr(lambert({.color = Color(0.62, 0.62, 0.6), .transparent = true, .opacity = 0.75}));
  return *m;
}

}  // namespace

AssetModels& AssetModels::get() {
  static auto* a = new AssetModels();
  return *a;
}

AssetModels::AssetModels() {
  patch::Assets::get().arrived.push_back([this](const std::string& id) { came(id); });
}

bool AssetModels::build(const std::string& id) {
  auto it = made_.find(id);
  if (it != made_.end()) return it->second.meshes != nullptr;
  std::shared_ptr<const Bytes> bytes = patch::Assets::get().bytes(id);
  const patch::AssetMeta* meta = patch::Assets::get().meta(id);
  if (!bytes || !meta || meta->kind != "model") return false;
  Made m;
  auto model = std::make_shared<gltf::Model>();
  std::string why;
  if (gltf::parseGlb(*bytes, *model, &why)) {
    m.model = model;
    // --- 2.6 lane t: its normal, roughness and occlusion pictures drawn where the detailed materials are on
    // (render/skinmat.h; the pictures are made textures when they are first drawn – shared by its materials) ---
    const auto maps = std::make_shared<std::vector<TexturePtr>>(model->images.size());
    const std::shared_ptr<const gltf::Model> kept = model;
    m.meshes = gltf::buildObject(*model, [maps, kept](const MaterialParams& plain, const gltf::Material& of) -> MaterialPtr {
      const bool factors = of.roughness < 0.999 || (of.metallic > 0.001 && of.roughTex >= 0);
      if (of.normalTex < 0 && of.roughTex < 0 && !factors) return nullptr;
      const int normal = of.normalTex, rough = of.roughTex;
      const bool occlusion = of.occlusionTex >= 0 && of.occlusionTex == of.roughTex;
      // (a model without a metalness picture and the format's default of 1: Blender writes 0 for what is no metal; a
      //  factor of 1 without a picture would make a crate a mirror – taken as no metal)
      const double roughness = of.roughness, metallic = of.roughTex >= 0 ? of.metallic : (of.metallic < 0.999 ? of.metallic : 0.0);
      return skinmat::make(plain, [maps, kept, normal, rough, occlusion, roughness, metallic] {
        const auto texture = [&](int i) -> TexturePtr {
          if (i < 0 || static_cast<size_t>(i) >= kept->images.size()) return nullptr;
          if (!(*maps)[static_cast<size_t>(i)]) (*maps)[static_cast<size_t>(i)] = gltf::mapTexture(kept->images[static_cast<size_t>(i)]);
          return (*maps)[static_cast<size_t>(i)];
        };
        skinmat::Maps out;
        out.normal = texture(normal);
        out.arm = texture(rough);
        out.occlusion = occlusion;
        out.gltf = true;
        out.roughness = roughness;
        out.metallic = metallic;
        return out;
      });
    });
    // --- lane t: end ---
  } else {
    plat::warn("[assets] the model " + meta->name + " (" + id + ") cannot be read: " + why);
    m.failed = true;
  }
  made_[id] = m;
  return m.meshes != nullptr;
}

void AssetModels::fill(Object3D& into, const std::string& id) {
  for (const ObjectPtr& c : std::vector<ObjectPtr>(into.children)) into.remove(c);
  const ObjectPtr& meshes = made_[id].meshes;
  for (const ObjectPtr& c : meshes->children) {
    if (c->type != ObjectType::Mesh) continue;
    const Mesh& src = static_cast<const Mesh&>(*c);
    auto m = make<Mesh>(src.geometry, src.material);
    m->castShadow = true;
    m->receiveShadow = true;
    m->name = "asset";
    into.add(m);
  }
}

void AssetModels::standIn(Object3D& into, const std::string& id) {
  auto box = make<Mesh>(unitBox(), standInMaterial());
  box->name = "asset stand-in";
  if (const patch::AssetMeta* m = patch::Assets::get().meta(id); m && m->kind == "model") {
    const double w = std::max(0.2, m->box[3] - m->box[0]), h = std::max(0.2, m->box[4]), l = std::max(0.2, m->box[5] - m->box[2]);
    box->scale.set(w, h, l);
    box->position.set((m->box[0] + m->box[3]) / 2, 0, (m->box[2] + m->box[5]) / 2);
  }
  into.add(box);
}

ObjectPtr AssetModels::instance(const std::string& id) {
  auto g = make<Group>();
  g->name = "asset:" + id;
  if (build(id)) {
    fill(*g, id);
    return g;
  }
  standIn(*g, id);
  // (it comes later – from the device's store, or from an address a patch names)
  auto& list = waiting_[id];
  std::erase_if(list, [](const std::weak_ptr<Object3D>& w) { return w.expired(); });
  list.push_back(g);
  if (!id.empty() && patch::Assets::get().find(id) && !patch::Assets::get().bytes(id)) patch::Assets::get().fetch(id).detach();
  return g;
}

// --- 2.6 lane t: pictures in place of a model's materials ---
ObjectPtr AssetModels::instance(const std::string& id, const Json* tex) {
  ObjectPtr g = instance(id);
  if (!tex || !tex->isObject() || tex->object.empty()) return g;
  if (ready(id)) retex(*g, *tex);
  else {
    // (its model comes later: the pictures are put on then – `came`)
    if (waitingTex_.size() > 256)
      for (auto it = waitingTex_.begin(); it != waitingTex_.end();) {
        bool alive = false;
        for (const auto& [wid, list] : waiting_)
          for (const auto& w : list) alive = alive || w.lock().get() == it->first;
        it = alive ? std::next(it) : waitingTex_.erase(it);
      }
    waitingTex_[g.get()] = *tex;
  }
  return g;
}

void AssetModels::retex(Object3D& into, const Json& tex) {
  for (const ObjectPtr& c : into.children) {
    if (c->type != ObjectType::Mesh) continue;
    Mesh& mesh = static_cast<Mesh&>(*c);
    if (!mesh.material) continue;
    const Json* t = tex.object.find(mesh.material->name);
    if (!t || !t->isObject()) t = tex.object.find("*");
    if (!t || !t->isObject()) continue;
    const std::string asset = t->at("a").asStr();
    const patch::AssetMeta* meta = patch::Assets::get().meta(asset);
    if (!meta || meta->kind != "texture") continue;
    const std::string key = asset + (mesh.material->side == Side::Double ? "|d" : "|s");
    auto it = onModel_.find(key);
    if (it == onModel_.end()) {
      TexturePtr picture = texture(asset);
      if (!picture) continue;
      const std::string nor = meta->nor, arm = meta->arm;
      const MaterialParams params{.map = picture, .side = mesh.material->side, .name = "on:" + asset};
      MaterialPtr made = nor.empty() && arm.empty() ? lambert(params) : skinmat::make(params, [this, nor, arm] {
        skinmat::Maps maps;
        maps.normal = nor.empty() ? nullptr : map(nor);
        maps.arm = arm.empty() ? nullptr : map(arm);
        maps.occlusion = true;
        maps.metallic = arm.empty() ? 0.0 : 1.0;
        return maps;
      });
      it = onModel_.emplace(key, std::move(made)).first;
    }
    mesh.material = it->second;
  }
}
// --- lane t: end ---

bool AssetModels::ready(const std::string& id) const {
  const auto it = made_.find(id);
  return it != made_.end() && it->second.meshes;
}

std::shared_ptr<const gltf::Model> AssetModels::model(const std::string& id) {
  build(id);
  const auto it = made_.find(id);
  return it == made_.end() ? nullptr : it->second.model;
}

size_t AssetModels::waiting() const {
  size_t n = 0;
  for (const auto& [id, list] : waiting_)
    for (const auto& w : list) n += w.expired() ? 0 : 1;
  return n;
}

void AssetModels::came(const std::string& id) {
  const patch::AssetMeta* meta = patch::Assets::get().meta(id);
  if (!meta) return;
  if (meta->kind == "texture") {
    // (текстура, запрошенная до прихода байтов: декодируем сразу с учётом активного maxSide)
    const auto t = textures_.find(id);
    if (t != textures_.end() && !t->second->image && !t->second->canvas && t->second->width == 0) {
      const int cap = desiredCapFor(texMaxSide_, id, meta, !t->second->srgb);
      if (cap > 0) texMaxSide_[id] = cap;
      decodeTexture(t->second, patch::Assets::get().bytes(id), meta->mime, cap).detach();
    }
    return;
  }
  made_.erase(id);
  if (!build(id)) return;
  const auto it = waiting_.find(id);
  if (it == waiting_.end()) return;
  for (const auto& w : it->second)
    if (ObjectPtr o = w.lock()) {
      fill(*o, id);
      // (2.6, lane t: the pictures a thing put on its model's materials)
      if (const auto tex = waitingTex_.find(o.get()); tex != waitingTex_.end()) {
        retex(*o, tex->second);
        waitingTex_.erase(tex);
      }
    }
  waiting_.erase(it);
}

TexturePtr AssetModels::texture(const std::string& id) {
  texUsed_[id] = ++lruClock_;
  const auto it = textures_.find(id);
  if (it != textures_.end()) return it->second;
  const patch::AssetMeta* meta = patch::Assets::get().meta(id);
  if (!meta || meta->kind != "texture") return nullptr;
  auto t = std::make_shared<Texture>();
  t->srgb = true;
  t->wrapS = t->wrapT = Wrapping::Repeat;
  t->anisotropy = 4;
  t->ownsImage = true;
  t->releaseSourceAfterUpload = true;
  textures_[id] = t;
  const int cap = desiredCapFor(texMaxSide_, id, meta, false);
  if (cap > 0) texMaxSide_[id] = cap;
  if (std::shared_ptr<const Bytes> b = patch::Assets::get().bytes(id)) decodeTexture(t, b, meta->mime, cap).detach();
  else patch::Assets::get().fetch(id).detach();
  return t;
}

// (2.6, lane t) a map that belongs to a picture: plain numbers, laid as the picture is
TexturePtr AssetModels::map(const std::string& id) {
  texUsed_[id] = ++lruClock_;
  const auto it = textures_.find(id);
  if (it != textures_.end()) return it->second;
  const patch::AssetMeta* meta = patch::Assets::get().meta(id);
  if (!meta || meta->kind != "texture") return nullptr;
  auto t = std::make_shared<Texture>();
  t->srgb = false;
  t->wrapS = t->wrapT = Wrapping::Repeat;
  t->anisotropy = 4;
  t->ownsImage = true;
  t->releaseSourceAfterUpload = true;
  textures_[id] = t;
  const int cap = desiredCapFor(texMaxSide_, id, meta, true);
  if (cap > 0) texMaxSide_[id] = cap;
  if (std::shared_ptr<const Bytes> b = patch::Assets::get().bytes(id)) decodeTexture(t, b, meta->mime, cap).detach();
  else patch::Assets::get().fetch(id).detach();
  return t;
}

void AssetModels::touch(const std::string& id) {
  const uint64_t now = ++lruClock_;
  if (textures_.count(id)) texUsed_[id] = now;
  if (auto it = made_.find(id); it != made_.end()) it->second.lastUsed = now;
}

size_t AssetModels::estimatedTextureBytes() const {
  size_t total = 0;
  for (const auto& [id, t] : textures_) {
    if (!t || t->width <= 0 || t->height <= 0) continue;
    // RGBA8 + 1/3 mipmap pyramid
    total += static_cast<size_t>(t->width) * static_cast<size_t>(t->height) * 4u * 4u / 3u;
  }
  return total;
}

bool AssetModels::setTextureMaxSide(const std::string& id, int maxSide) {
  const patch::AssetMeta* meta = patch::Assets::get().meta(id);
  // Запоминаем желаемое ограничение разрешения для вновь загружаемых текстур Poly Haven
  if (maxSide > 0 && isPolyHavenAsset(meta) && (meta->role != "nor" || gDesiredMaxSide == 0)) {
    gDesiredMaxSide = maxSide;
  }
  const int prev = texMaxSide_.count(id) ? texMaxSide_[id] : 0;
  if (prev == maxSide) return false;
  texMaxSide_[id] = maxSide;
  const auto it = textures_.find(id);
  if (it == textures_.end() || !it->second) return false;
  const std::shared_ptr<const Bytes> b = patch::Assets::get().bytes(id);
  if (!meta || !b) return false;
  decodeTexture(it->second, b, meta->mime, maxSide).detach();
  return true;
}

size_t AssetModels::trimCache(size_t maxTextureBytes, size_t maxModels) {
  // Синхронизируем ограничение стороны по умолчанию с бюджетом VRAM (даже до прихода первых ассетов Poly Haven),
  // не перезаписывая явно заданное через setTextureMaxSide значение при повторных тиках того же бюджета
  if (maxTextureBytes >= 32ull * 1024ull * 1024ull) {
    const int budgetTier = (maxTextureBytes <= 76ull * 1024ull * 1024ull) ? 512
                         : (maxTextureBytes <= 182ull * 1024ull * 1024ull ? 1024 : 2048);
    if (gDesiredMaxSide == 0 || budgetTier != gLastBudgetTier) {
      gDesiredMaxSide = budgetTier;
      gLastBudgetTier = budgetTier;
    }
  }
  size_t freed = 0;
  // 1. Evict least-recently-used unreferenced textures if over VRAM budget; for referenced textures over budget, downscale to 512px in-place
  size_t bytes = estimatedTextureBytes();
  if (bytes > maxTextureBytes) {
    std::vector<std::pair<uint64_t, std::string>> order;
    order.reserve(textures_.size());
    for (const auto& [id, t] : textures_) order.emplace_back(texUsed_.count(id) ? texUsed_[id] : 0ull, id);
    std::sort(order.begin(), order.end());
    for (const auto& [ts, id] : order) {
      if (bytes <= maxTextureBytes) break;
      auto it = textures_.find(id);
      if (it == textures_.end() || !it->second) continue;
      const TexturePtr& t = it->second;
      const size_t tBytes = t->width > 0 && t->height > 0 ? static_cast<size_t>(t->width) * static_cast<size_t>(t->height) * 4u * 4u / 3u : 0;
      if (t.use_count() == 1) {
        t->dispose();
        textures_.erase(it);
        texUsed_.erase(id);
        texMaxSide_.erase(id);
        bytes = bytes > tBytes ? bytes - tBytes : 0;
        freed++;
      } else if (t->width > 512 || t->height > 512) {
        if (setTextureMaxSide(id, 512)) {
          const size_t smallBytes = 512u * 512u * 4u * 4u / 3u;
          bytes = bytes > (tBytes - smallBytes) ? bytes - (tBytes - smallBytes) : smallBytes;
          freed++;
        }
      }
    }
  }
  // 2. Evict least-recently-used unreferenced 3D models if over model cap
  if (made_.size() > maxModels) {
    std::vector<std::pair<uint64_t, std::string>> order;
    for (const auto& [id, m] : made_) order.emplace_back(m.lastUsed, id);
    std::sort(order.begin(), order.end());
    for (const auto& [ts, id] : order) {
      if (made_.size() <= maxModels) break;
      auto it = made_.find(id);
      if (it == made_.end()) continue;
      if (it->second.meshes && it->second.meshes.use_count() > 1) continue;
      if (it->second.model && it->second.model.use_count() > 1) continue;
      made_.erase(it);
      freed++;
    }
  }
  return freed;
}

MaterialPtr AssetModels::skin(const std::string& id) {
  const auto it = skins_.find(id);
  if (it != skins_.end()) return it->second;
  TexturePtr t = texture(id);
  if (!t) return nullptr;
  // (drawn over the building's own walls: pulled a little towards the eye)
  // --- 2.6 lane t: with the picture's normal and ARM maps where it has them and the detailed materials are on ---
  const patch::AssetMeta* meta = patch::Assets::get().meta(id);
  const std::string nor = meta ? meta->nor : std::string(), arm = meta ? meta->arm : std::string();
  const MaterialParams params{.map = t, .polygonOffset = true, .polygonOffsetFactor = -1, .polygonOffsetUnits = -2};
  MaterialPtr m = nor.empty() && arm.empty() ? lambert(params) : skinmat::make(params, [this, nor, arm] {
    skinmat::Maps maps;
    maps.normal = nor.empty() ? nullptr : map(nor);
    maps.arm = arm.empty() ? nullptr : map(arm);
    maps.occlusion = true;
    maps.metallic = arm.empty() ? 0.0 : 1.0;
    return maps;
  });
  // --- lane t: end ---
  m->name = "skin:" + id;
  skins_[id] = m;
  return m;
}

MaterialPtr AssetModels::skinPatch(const std::string& id, int layerIdx) {
  const int layer = std::clamp(layerIdx, 0, 8);
  const std::string key = id + "#" + std::to_string(layer);
  const auto it = skinPatches_.find(key);
  if (it != skinPatches_.end()) return it->second;
  TexturePtr t = texture(id);
  if (!t) return nullptr;
  const patch::AssetMeta* meta = patch::Assets::get().meta(id);
  const std::string nor = meta ? meta->nor : std::string(), arm = meta ? meta->arm : std::string();
  // Прогрессивный polygonOffset и мягкое альфа-смешивание без записи глубины исключают z-fighting между перекрывающимися патчами.
  const MaterialParams params{
      .map = t,
      .vertexColors = true,
      .transparent = true,
      .depthWrite = false,
      .polygonOffset = true,
      .polygonOffsetFactor = -1.0 - 0.15 * static_cast<double>(layer),
      .polygonOffsetUnits = -2.0 - 0.5 * static_cast<double>(layer),
  };
  MaterialPtr m = nor.empty() && arm.empty() ? lambert(params) : skinmat::make(params, [this, nor, arm] {
    skinmat::Maps maps;
    maps.normal = nor.empty() ? nullptr : map(nor);
    maps.arm = arm.empty() ? nullptr : map(arm);
    maps.occlusion = true;
    maps.metallic = arm.empty() ? 0.0 : 1.0;
    return maps;
  });
  m->name = "skin:" + id;
  skinPatches_[key] = m;
  return m;
}

}  // namespace fs
