// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.13 / 2.7.0 (lane trees): the trees drawn with an imported model (patch/treemodel.h – objects of kind `model`
 * that stand for a tree of the map) – many of them, so that a street of Poly Haven trees stays smooth:
 *
 *  - **instanced**: per model one instanced mesh per mesh of it (the geometry shared, foliage materials cloned for
 *    seasonal tinting), not an Object3D per tree;
 *  - **three levels**, chosen anew when the viewer has gone 4 m or tiles came or went, prioritizing trees ahead of
 *    the viewer:
 *    the nearest within `nearReach` (35 m) in full – as many as the triangle budget takes (`treeFullCount`: 1.5
 *    million triangles on a computer, 300 000 on a phone; at least one, at most 48); then up to `midCount` within
 *    `midReach` (90 m) as a **lighter copy** (`thinned`: alpha-tested leaf quads thinned and grown around their own
 *    centroid so the crown stays dense; opaque trunks/branches kept whole or vertex-grid clustered without holes) of
 *    at most 6 000 triangles (a phone 3 000); every one beyond as a **3-angle sun-lit impostor**: the model drawn
 *    once unlit from 0°, 60°, and 120° into a 3×1 atlas with edge-color dilation (zero haloing on any tree colour)
 *    and mipmaps, mapped onto three crossed upright quads with outward-tilted radial normals so the sun's direction
 *    lights every crown – 12 triangles a tree;
 *  - until the model's bytes are here, the tree is drawn as the stock tree of its kind and height.
 *
 * (New in 2.6.13; upgraded in 2.7.0: 3-angle sun-lit impostors, seasonal foliage tinting, frustum priority, safe
 * spatial decimation, context-loss / late-texture recovery, GPU cleanup.)
 */
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"
#include "world/tilefmt.h"

namespace fs {

class Renderer;

/** the triangles the full models near the viewer may have together */
inline constexpr double TREE_FULL_BUDGET_DESKTOP = 1.5e6;
/** Lightweight budget of full 3D trees for High / iGPU preset */
inline constexpr double TREE_FULL_BUDGET_HIGH = 6.0e5;
inline constexpr double TREE_FULL_BUDGET_PHONE = 3e5;
/** Global cross-model triangle budgets so 4-5 registered tree species cannot multiply GPU load. */
inline constexpr double TREE_GLOBAL_FULL_BUDGET_DESKTOP = 6.5e5;
inline constexpr double TREE_GLOBAL_FULL_BUDGET_HIGH = 2.8e5;
inline constexpr double TREE_GLOBAL_FULL_BUDGET_PHONE = 1.6e5;
inline constexpr double TREE_GLOBAL_MID_BUDGET_DESKTOP = 4.8e5;
inline constexpr double TREE_GLOBAL_MID_BUDGET_HIGH = 2.4e5;
inline constexpr double TREE_GLOBAL_MID_BUDGET_PHONE = 1.4e5;
/** Mid-LOD instance limits for desktop and High/iGPU */
inline constexpr size_t TREE_MID_CAP_DESKTOP = 96;
inline constexpr size_t TREE_MID_CAP_HIGH = 64;
/**
 * the lighter copy's triangles at most (3.0.x: 4 000 on Ultra, 2 400 on High/iGPU, 2 000 on phone – the
 * Poly Haven leaf-card trees have 6 … 13 000 triangles in full, and across 4-5 species a 6 000-tri mid LOD
 * consumed 2.5-3.5M triangles every frame on an Iris Xe at 1080p)
 */
inline constexpr double TREE_MID_TRIANGLES_DESKTOP = 4000;
inline constexpr double TREE_MID_TRIANGLES_HIGH = 2400;
inline constexpr double TREE_MID_TRIANGLES_PHONE = 2000;
/** How many trees of a model of `triangles` are drawn in full near the viewer (1 … 48). */
int treeFullCount(double triangles, bool phone);
/** Full-tree budget accounting for the lightweight High/iGPU mode (`simplified`). */
int treeFullCount(double triangles, bool phone, bool simplified);

/**
 * A lighter copy of a mesh's geometry with about `keep` (0 … 1) of its triangles:
 *  - when `grow` is true (alpha-tested foliage): genuine edge-sharing leaf pairs (quads) are kept by hash and grown
 *    round their shared centroid by 1 / √keep (at most 2.5); disconnected triangles grow around their own centroid;
 *  - when `grow` is false (opaque bark / trunk): spatial vertex-grid clustering reduces triangles cleanly without
 *    creating holes in solid geometry.
 */
GeometryPtr thinned(const BufferGeometry& g, double keep, bool grow);

/** Seasonal tint parameters forwarded from Outdoors / SeasonLook for replaced tree models. */
struct TreeSeasonTint {
  double spring = 0;
  double blossom = 0;
  double autumn = 0;
  double snow = 0;
};

class TreeModelRenderer {
 public:
  TreeModelRenderer();
  ~TreeModelRenderer();
  TreeModelRenderer(const TreeModelRenderer&) = delete;
  TreeModelRenderer& operator=(const TreeModelRenderer&) = delete;

  /** what it draws in (the game puts it into its scene) */
  const std::shared_ptr<Group> group = make<Group>();
  /** what draws the far level's pictures (null: none – the lighter copy is drawn far off too) */
  Renderer* renderer = nullptr;
  /** a phone: the smaller budget, lighter copies and pictures */
  bool phone = false;
  /** Lightweight High / iGPU mode: stricter full/mid LOD budgets */
  bool simplified = false;
  /** Cinema / showcase mode: disables 48/160 LOD caps, rear-camera deprioritization, and 420/800/1200 m far thinning (zero pop-in). */
  bool cinemaMode = false;
  /** Optional explicit cap override for full-detail 3D trees per model (0: use default budget). */
  size_t fullCapOverride = 0;
  /** the full models throw shadows (the game's graphics setting for its trees; mid LOD never casts shadows) */
  bool shadows = true;
  /** how many of the far trees are drawn (the graphics setting, as PropRenderer::density: beyond 420 m a share of them, as of the stock trees) */
  double density = 1;
  double nearReach = 35;
  double midReach = 90;
  size_t midCount = 96;
  /** the stock tree of a kind (its shape of unit height and its material: render/props.cpp) – drawn until a model is here */
  std::function<std::pair<GeometryPtr, MaterialPtr>(int kind)> stock;

  /** Toggle shadow casting immediately (marks dirty and updates live instanced meshes). */
  void setShadows(bool on);
  /** 3.1.3: Render all model/impostor trees semi-transparent so roads and signs behind foliage remain visible. */
  void setTransparent(bool on);
  bool transparent() const { return transparent_; }
  /** 3.1.3: Scale the height of all replaced/model/impostor trees globally (0.25 … 2.5). */
  void setHeightScale(double scale);
  double heightScale() const { return heightScale_; }
  /** 3.1.3: Raycast (origin + dir) against all loaded model trees; returns closest hit (dist, x, y, z, h). */
  struct PickHit {
    double dist = 1e18;
    double x = 0, y = 0, z = 0;
    double h = 0;
  };
  bool pickAlong(double ox, double oy, double oz, double dx, double dy, double dz, double maxDist, PickHit& out) const;
  /** 3.1.9: Visit all loaded model trees within [minX..maxX] x [minZ..maxZ] (passes x, baseY, z, height, crownRadius). */
  void forEachTreeInBox(double minX, double minZ, double maxX, double maxZ,
                        const std::function<void(double x, double baseY, double z, double h, double crownR)>& fn) const;
  /** Hide heavy full-detail 3D crowns during secondary planar reflection passes (keeps mid/far LOD visible). */
  void setReflectionMode(bool on);
  /** Apply seasonal tinting (spring freshness, autumn warmth, winter frost) to replaced tree foliage & impostors. */
  void setSeason(const TreeSeasonTint& tint);
  /** Upload current sky/sun uniforms to synchronize LOOK_FOG haze on foliage and impostors. */
  void setSky(const UniformPtr& sunDir, const UniformPtr& sunColor);

  /** 3.2.0: Hide the nearest replaced tree instance when struck by a vehicle (swapped to live destructible 3D tree). */
  bool hideNear(const std::string& tile, double x, double z, double maxDist = 0.85);
  /** Restore all trees previously hidden by `hideNear()`. */
  void restoreHidden();
  /** The things of a tile that stand for trees (patch::isTreeModel) – the tile's earlier ones replaced. */
  void add(const std::string& tile, const std::vector<TileObject>& objects);
  void remove(const std::string& tile);
  /**
   * The levels chosen for a viewer at (x, z) looking toward optional horizontal direction (fx, fz).
   * When (fx, fz) is non-zero, trees in front of the viewer get priority for the 3D full/mid budgets.
   */
  void update(double x, double z, double fx = 0, double fz = 0);

  /** what is drawn now (tests, the benchmark) */
  struct Stats {
    size_t trees = 0, full = 0, mid = 0, far = 0, stock = 0;
    size_t models = 0, pictures = 0;
    double triangles = 0;
  };
  Stats stats() const;
  /** the far level's front-view picture of a model (null: none yet) – tests */
  RenderTargetPtr pictureOf(const std::string& asset) const;

 private:
  struct Tree {
    std::string asset;
    double x = 0, y = 0, z = 0;
    double pitch = 0, yaw = 0, roll = 0;
    double sx = 1, sy = 1, sz = 1;
    double h = 10;
    int kind = 0;
    bool hidden = false;
  };
  struct Part {
    std::shared_ptr<InstancedMesh> mesh;
    /** its place in the model */
    Matrix4 at;
    /** original material colour before seasonal tinting */
    Color baseColor{1, 1, 1};
    /** true for foliage / crown parts that respond to seasons */
    bool foliage = false;
    /** 3.1.3: original material transparency state restored when transparentTrees is toggled off */
    bool origTransparent = false;
    double origOpacity = 1.0;
    bool origDepthWrite = true;
  };
  struct Model {
    std::string asset;
    bool made = false;
    double triangles = 0, midTriangles = 0;
    std::vector<Part> full, mid;
    /** the front-view capture target (kept for pictureOf) and 3-angle halo-free dilated atlas for far quads */
    RenderTargetPtr picture;
    TexturePtr atlas;
    std::shared_ptr<InstancedMesh> far;
    bool pictureFailed = false;
    /** true when the picture was baked before textures finished decoding (rebaked automatically once ready) */
    bool pictureUntextured = false;
    /** gpu::contextGeneration() when the picture was baked (rebaked automatically on GL context loss) */
    uint32_t pictureContext = 0;
    /** how often the picture was put off because the model's pictures were not decoded yet */
    int pictureWaits = 0;
    /** true if the majority of trees using this model are conifers (kind == 1: keeps evergreen tone in autumn) */
    bool evergreen = false;
    /** the model's bounds in its own frame (after its parts' places) */
    double x0 = 0, y0 = 0, z0 = 0, x1 = 0, y1 = 0, z1 = 0;
    size_t full_ = 0, mid_ = 0, far_ = 0;
  };
  std::unordered_map<std::string, std::vector<Tree>> perTile_;
  std::unordered_map<std::string, Model> models_;
  /** the stock stand-ins, by kind */
  std::vector<std::shared_ptr<InstancedMesh>> stock_;
  size_t stockShown_ = 0;
  double lastX_ = 1e18, lastZ_ = 1e18;
  double lastFx_ = 0, lastFz_ = 0;
  double lastNear_ = -1, lastMid_ = -1, lastDensity_ = -1;
  bool lastSimplified_ = false;
  bool lastCinemaMode_ = false;
  size_t lastFullCapOverride_ = 0;
  TreeSeasonTint season_{};
  UniformPtr sunDir_;
  UniformPtr sunColor_;
  bool transparent_ = false;
  double heightScale_ = 1.0;
  bool dirty_ = true;
  bool build(Model& m);
  bool makePicture(Model& m);
  void disposeModel(Model& m);
  void pruneUnused();
  void applySeason(Model& m) const;
  void applyTransparency(Model& m) const;
  void grow(std::vector<Part>& parts, size_t need);
  void growFar(Model& m, size_t need);
};

}  // namespace fs
