// SPDX-License-Identifier: AGPL-3.0-only
/**
 * glTF 2.0 models for the world editor's imported assets (docs/EDITOR.md 5.4, slice B4): a `.glb` (the binary
 * container) or a `.gltf` with its files beside it, read into plain arrays – static triangle meshes with the node
 * transforms baked in, PBR materials (base colour factor and texture, normal and metallic-roughness textures, alpha
 * mode, double-sided) and the pictures they use – and made into the engine's meshes and materials.
 *
 * Not read (and said so): skins, morph targets and animations are passed over (the first pose of the meshes is
 * taken); Draco / meshopt compressed meshes and sparse accessors are refused – a model made for the web with those
 * is exported again without them.  2.6 (lane t): the normal, roughness / metalness and occlusion pictures are drawn
 * where the game's detailed materials are on – `buildObject` hands each material to a maker (render/skinmat.h) –,
 * and a model's pictures can be made smaller (`rebuildGlb`: the import's "Reduce").
 *
 * (New in 2.3: there is no file of the original.  The format: https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html)
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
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
  /** 2.6: the occlusion picture (its red channel; mostly the same picture as `roughTex` – "ORM" / "ARM") */
  int occlusionTex = -1;
  /** 2.7.0: emissive colour factor (linear RGB) and optional sRGB emissive texture (-1: none) */
  std::array<double, 3> emissive{0, 0, 0};
  int emissiveTex = -1;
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

// --- 2.6 lane t ---
/**
 * A maker of materials: handed the parameters `buildObject` would give the plain material (colour, colour picture,
 * transparency, sides) and the model's material – its other pictures (`normalTex`, `roughTex`, `occlusionTex`) it
 * makes textures of itself when it draws them (`mapTexture`).
 */
using MaterialMaker = std::function<MaterialPtr(const MaterialParams& plain, const Material& of)>;
/** A picture of a model as a texture of plain numbers (not sRGB; glTF's uv: the first row is v = 0), decoded by the host in the background. */
TexturePtr mapTexture(const Image& image);
/** As buildObject, each material made by `maker` (null, or a maker that answers null: the plain one). */
ObjectPtr buildObject(const Model& model, const MaterialMaker& maker);
/** The pixels all pictures of a model have together (each picture's width × height, read from its head; a picture it cannot measure counts 1024²). */
double picturePixels(const Model& model);
/** A picture's width and height from its first bytes (PNG, JPEG, WebP); false: not measured. */
bool imageSize(const Bytes& bytes, int& w, int& h);
/**
 * A `.glb` written again with other bytes for some of its pictures (`with(i)`: the new bytes of picture i of
 * `images`, null: as it is) – the binary chunk packed anew, so that a smaller picture makes a smaller file.  Empty:
 * it cannot be done (`why`): not a .glb, or one whose pictures are not in its own chunk.
 */
Bytes rebuildGlb(const Bytes& glb, const std::function<const Bytes*(size_t image)>& with, std::string* why = nullptr);
/**
 * 2.7.0: Reduce a `.glb` model's triangle count to at most `maxTriangles` while preserving materials and images.
 * Alpha-tested / transparent foliage primitives use quad-preserving leaf thinning with centroid growth; opaque
 * primitives use spatial vertex-grid clustering so solid trunks and surfaces keep their shape without holes.
 * Returns empty if already within `maxTriangles` or if the file cannot be read.
 */
Bytes decimateGlb(const Bytes& glb, size_t maxTriangles, std::string* why = nullptr);
// --- lane t: end ---

// --- 2.7.0: hierarchical glTF 2.0 loading for articulated vehicles, cranes, humans and drivetrain cutaways ---
struct Node {
  std::string name;
  std::array<double, 3> translation{0, 0, 0};
  std::array<double, 4> rotation{0, 0, 0, 1};
  std::array<double, 3> scale{1, 1, 1};
  bool hasMatrix = false;
  std::array<double, 16> matrix{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  int mesh = -1;
  std::vector<int> children;
};

struct MeshData {
  std::string name;
  std::vector<Primitive> prims;
};

struct HierarchyModel {
  std::vector<MeshData> meshes;
  std::vector<Node> nodes;
  std::vector<int> roots;
  std::vector<Material> materials;
  std::vector<Image> images;
  std::array<double, 6> box{0, 0, 0, 0, 0, 0};
  size_t triangles = 0;
  size_t vertices = 0;
  std::string generator;
};

struct BuiltHierarchy {
  std::shared_ptr<Group> root;
  /** every named node in the glTF hierarchy (O(1) lookup for doors, wheels, cranes, limbs, shafts) */
  std::unordered_map<std::string, std::shared_ptr<Group>> nodes;
  /** built materials indexed by glTF material index (material->name holds the glTF material name) */
  std::vector<MaterialPtr> materials;
};

/** Parse a `.glb` preserving its full named node hierarchy and mesh-local primitives. */
bool parseGlbHierarchy(const Bytes& bytes, HierarchyModel& out, std::string* why = nullptr);
/** Instantiate a `HierarchyModel` as nested engine `Group` and `Mesh` objects with O(1) named node lookup. */
BuiltHierarchy buildHierarchy(const HierarchyModel& model, const MaterialMaker& maker = nullptr);
/**
 * Shallow-clone a built hierarchy so many instances share GPU geometries and textures while cloning only
 * materials matching `cloneMaterial(mat->name)` (e.g. "Paint", "Top", "Bottom", "Hair", "Skin").
 */
BuiltHierarchy cloneHierarchy(const BuiltHierarchy& src, const std::function<bool(const std::string& matName)>& cloneMaterial = nullptr);

}  // namespace fs::gltf
