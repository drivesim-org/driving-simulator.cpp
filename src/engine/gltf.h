// SPDX-License-Identifier: AGPL-3.0-only
/**
 * glTF 2.0 models for the world editor's imported assets (docs/EDITOR.md 5.4, slice B4): a `.glb` (the binary
 * container) or a `.gltf` with its files beside it, read into plain arrays – static triangle meshes with the node
 * transforms baked in, PBR materials (base colour factor and texture, normal and metallic-roughness textures, alpha
 * mode, double-sided) and the pictures they use – and made into the engine's meshes and materials.
 *
 * Not read (and said so): skins, morph targets and animations are passed over (the first pose of the meshes is
 * taken); Draco / meshopt compressed meshes and sparse accessors are refused – a model made for the web with those
 * is exported again without them.  Normal and roughness pictures are kept in the model (and in the patch) and not
 * drawn yet: the game's materials have a colour map only.
 *
 * (New in 2.3: there is no file of the original.  The format: https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html)
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/task.h"
#include "engine/engine.h"
#include "platform/plat.h"

namespace fs::gltf {

/** A picture of the model: its bytes as the file holds them (PNG, JPEG, WebP) and their type. */
struct Image {
  std::string mime;
  Bytes bytes;
  std::string name;
};

struct Material {
  std::string name;
  /** baseColorFactor: linear RGBA */
  std::array<double, 4> base{1, 1, 1, 1};
  /** the pictures (their place in Model::images; -1: none) */
  int baseTex = -1;
  int normalTex = -1;
  int roughTex = -1;
  double metallic = 1;
  double roughness = 1;
  /** 'OPAQUE' | 'MASK' | 'BLEND' */
  std::string alphaMode = "OPAQUE";
  double alphaCutoff = 0.5;
  bool doubleSided = false;
};

/** One triangle list of a mesh, in the model's space (its node's transform applied). */
struct Primitive {
  /** x, y, z per vertex */
  std::vector<float> pos;
  /** per vertex (empty: the file has none – they are worked out) */
  std::vector<float> normal;
  /** u, v per vertex (empty: none) */
  std::vector<float> uv;
  /** three per triangle */
  std::vector<uint32_t> index;
  /** its material (-1: the default – white, rough) */
  int material = -1;
};

struct Model {
  std::vector<Primitive> prims;
  std::vector<Material> materials;
  std::vector<Image> images;
  /** min x, y, z, max x, y, z of every vertex (all 0: none) */
  std::array<double, 6> box{0, 0, 0, 0, 0, 0};
  size_t triangles = 0;
  size_t vertices = 0;
  /** asset.generator, and what was passed over (animations, skins …) – for the import sheet */
  std::string generator;
  std::vector<std::string> ignored;
};

/** Is it a `.glb` (the magic "glTF", version 2)? */
bool isGlb(const Bytes& bytes);

/** A `.glb` read.  False (and `why`, English): not one, or one this reader cannot take. */
bool parseGlb(const Bytes& bytes, Model& out, std::string* why = nullptr);
/**
 * A `.gltf` (JSON text) read; its buffers and pictures by their `uri` from `file` (relative names as written;
 * `data:` addresses are read by themselves).  `file` answers null for a file it does not have.
 */
bool parseGltf(std::string_view json, const std::function<const Bytes*(const std::string& uri)>& file, Model& out, std::string* why = nullptr);
/**
 * A `.gltf` and its files made one `.glb`: every buffer one binary chunk, every picture a buffer view of it – what
 * the game keeps and puts into a patch (one file, hashed as one).  `keep(uri)` false: that picture is left out (its
 * material then has none – a phone's import drops the pictures it does not draw); null keeps all.  Empty: it could
 * not be done (`why`).
 */
Bytes packGlb(std::string_view json, const std::function<const Bytes*(const std::string& uri)>& file, std::string* why = nullptr,
              const std::function<bool(const std::string& uri)>& keep = nullptr);

/** The image type of picture bytes by their first bytes ('image/png' | 'image/jpeg' | 'image/webp'; '' none of them). */
std::string imageMime(const Bytes& bytes);

/**
 * The engine's objects for a model: a group of meshes (one per primitive), materials of its base colours with their
 * pictures (decoded by the host), transparent where the model says so.  The pictures decode in the background: the
 * group is there at once, a picture appears on its material when it is decoded.
 */
ObjectPtr buildObject(const Model& model);

}  // namespace fs::gltf
