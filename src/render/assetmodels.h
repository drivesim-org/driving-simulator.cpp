// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The pictures of imported assets (docs/EDITOR.md 5.4, slice B4): a model (glTF) made into the engine's meshes once
 * and drawn wherever a thing uses it (the meshes' geometry and materials shared), a picture made into a texture for
 * the walls and roofs of buildings.  Until an asset's bytes are here – a patch names it at an address, or a picture
 * is still being decoded – a neutral stand-in is drawn (a grey box of the model's size), and the model takes its
 * place when they come (patch::Assets::arrived).
 *
 * 2.6 (lane t): where the detailed materials are on (render/skinmat.h) a model's normal, roughness and occlusion
 * pictures and a picture's own normal and ARM maps (patch::AssetMeta::nor, ::arm) are drawn with them; the same
 * material lies on buildings (`skin`) and on every other surface a picture is put on (render/tiles_patch.cpp).
 *
 * (New in 2.3: there is no file of the original.)
 */
#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"
#include "engine/gltf.h"
#include "platform/json.h"

namespace fs {

class AssetModels {
 public:
  /** the one of the game (made at the first call; it listens to patch::Assets from then on) */
  static AssetModels& get();

  /**
   * An object for a thing drawn with model `id` (its origin at the thing's foot): its meshes, or the stand-in until they
   * are here.  Its own Object3D – placed, turned and sized by the caller; the meshes inside share geometry and materials.
   */
  ObjectPtr instance(const std::string& id);
  /**
   * 2.6 (lane t): … with pictures in place of its materials' own – a thing's `tex` (TileObject::tex:
   * `{"<material's name>" | "*": {"a": a texture asset}}`; null or nothing in it: as `instance(id)`).  The picture
   * lies on the model's own uv; the geometry stays shared.
   */
  ObjectPtr instance(const std::string& id, const Json* tex);
  /** Is the model of `id` here and made (false: a stand-in is drawn)? */
  bool ready(const std::string& id) const;
  /** The picture of a texture asset (filled in when decoded; null: no such picture is known). */
  TexturePtr texture(const std::string& id);
  /** A material with that picture for walls and roofs (repeat; the uv are in pictures, not metres). */
  MaterialPtr skin(const std::string& id);
  /** Материал накладного дорожного патча с альфа-смягчением краёв и прогрессивным polygonOffset по слоям. */
  MaterialPtr skinPatch(const std::string& id, int layerIdx);
  /** 2.6 (lane t): a picture's normal or ARM map as a texture of plain numbers (null: no such picture is known). */
  TexturePtr map(const std::string& id);
  /** The model of `id` read (null: not here, or not a model) – for the editor's import sheet and tests. */
  std::shared_ptr<const gltf::Model> model(const std::string& id);
  /** how many things wait for their model's bytes */
  size_t waiting() const;
  // --- 2.8.0: LRU GPU memory tracking, downscale decoding, and eviction for browser/WASM RAM budgets ---
  /** Mark a texture or model asset as actively used this frame (updates LRU timestamp). */
  void touch(const std::string& id);
  /** Estimated GPU VRAM bytes held by live decoded textures in AssetModels (including mipmaps). */
  size_t estimatedTextureBytes() const;
  /** Number of decoded textures and built models currently resident in AssetModels. */
  size_t residentTextures() const { return textures_.size(); }
  size_t residentModels() const { return made_.size(); }
  /**
   * Evict least-recently-used textures & unreferenced models until texture VRAM <= `maxTextureBytes`
   * and model count <= `maxModels`.  Returns how many entries were released.
   */
  size_t trimCache(size_t maxTextureBytes, size_t maxModels = 32);
  /**
   * Re-decode an existing texture asset in-place at a capped side resolution (`maxSide`, e.g. 512 or 1024 or 2048)
   * without replacing the TexturePtr (zero shader recompiles / zero WebGL program leaks!).
   */
  bool setTextureMaxSide(const std::string& id, int maxSide);

 private:
  AssetModels();
  struct Made {
    std::shared_ptr<const gltf::Model> model;
    ObjectPtr meshes;
    bool failed = false;
    uint64_t lastUsed = 0;
  };
  std::unordered_map<std::string, Made> made_;
  std::unordered_map<std::string, std::vector<std::weak_ptr<Object3D>>> waiting_;
  std::unordered_map<std::string, TexturePtr> textures_;
  std::unordered_map<std::string, uint64_t> texUsed_;
  std::unordered_map<std::string, int> texMaxSide_;
  uint64_t lruClock_ = 1;
  std::unordered_map<std::string, MaterialPtr> skins_;
  std::unordered_map<std::string, MaterialPtr> skinPatches_;
  /** the model made from the bytes now here (false: none) */
  bool build(const std::string& id);
  void fill(Object3D& into, const std::string& id);
  /** (2.6, lane t) the pictures of the things that wait for their model (by their group), and the materials made for a picture on a model */
  std::unordered_map<const Object3D*, Json> waitingTex_;
  std::unordered_map<std::string, MaterialPtr> onModel_;
  void retex(Object3D& into, const Json& tex);
  void standIn(Object3D& into, const std::string& id);
  void came(const std::string& id);
};

}  // namespace fs
