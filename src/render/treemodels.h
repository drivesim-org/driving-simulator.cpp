// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.13 (lane trees): the trees drawn with an imported model (patch/treemodel.h – objects of kind `model` that stand
 * for a tree of the map) – many of them, so that a street of Poly Haven trees stays smooth:
 *
 *  - **instanced**: per model one instanced mesh per mesh of it (the geometry and materials of AssetModels shared),
 *    as the Poly Haven look's lamps are (render/props.cpp lookMake) – not an Object3D per tree;
 *  - **three levels**, chosen anew when the viewer has gone 4 m or tiles came or went:
 *    the nearest within `nearReach` (35 m) in full – as many as the triangle budget takes (`treeFullCount`: 1.5
 *    million triangles on a computer, 300 000 on a phone; at least one, at most 48); then up to `midCount` within
 *    `midReach` (90 m) as a **lighter copy** (`thinned`: a share of the leaves' triangles, each kept leaf grown so
 *    that the crown stays as dense; the bark's meshes kept whole while they are a small part) of at most
 *    12 000 triangles (a phone 3 000); every one beyond as a **picture** (an impostor): the model drawn once,
 *    unlit, from the front into a picture of 256 × 256 (a phone 128; `Renderer` needed – without one the lighter
 *    copy is drawn instead), shown on three crossed upright quads that turn with the tree – 12 triangles a tree;
 *  - until the model's bytes are here (a patch names an asset that has not come, or not at all), the tree is drawn as
 *    the stock tree of its kind and height.
 *
 * (New in 2.6.13: there is no file of the original.)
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
inline constexpr double TREE_FULL_BUDGET_PHONE = 3e5;
/** the lighter copy's triangles at most */
inline constexpr double TREE_MID_TRIANGLES_DESKTOP = 12000;
inline constexpr double TREE_MID_TRIANGLES_PHONE = 3000;
/** How many trees of a model of `triangles` are drawn in full near the viewer (1 … 48). */
int treeFullCount(double triangles, bool phone);

/**
 * A copy of a mesh's geometry with about `keep` (0 … 1) of its triangles: they are taken in pairs (a leaf is
 * mostly two), each pair kept or not by a hash of its number; `grow`: each kept pair grown round its middle by
 * 1 / √keep (at most 2.5), so that a crown keeps its density.  Not indexed; its position, normal and uv.
 */
GeometryPtr thinned(const BufferGeometry& g, double keep, bool grow);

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
  /** the full models and the lighter copies throw shadows (the game's graphics setting for its trees) */
  bool shadows = true;
  /** how many of the far trees are drawn (the graphics setting, as PropRenderer::density: beyond 420 m a share of them, as of the stock trees) */
  double density = 1;
  double nearReach = 35;
  double midReach = 90;
  size_t midCount = 96;
  /** the stock tree of a kind (its shape of unit height and its material: render/props.cpp) – drawn until a model is here */
  std::function<std::pair<GeometryPtr, MaterialPtr>(int kind)> stock;

  /** The things of a tile that stand for trees (patch::isTreeModel) – the tile's earlier ones replaced. */
  void add(const std::string& tile, const std::vector<TileObject>& objects);
  void remove(const std::string& tile);
  /** The levels chosen for a viewer there (cheap while it stands). */
  void update(double x, double z);

  /** what is drawn now (tests, the benchmark) */
  struct Stats {
    size_t trees = 0, full = 0, mid = 0, far = 0, stock = 0;
    size_t models = 0, pictures = 0;
    double triangles = 0;
  };
  Stats stats() const;
  /** the far level's picture of a model (null: none yet) – tests */
  RenderTargetPtr pictureOf(const std::string& asset) const;

 private:
  struct Tree {
    std::string asset;
    double x = 0, y = 0, z = 0, yaw = 0, s = 1, h = 10;
    int kind = 0;
  };
  struct Part {
    std::shared_ptr<InstancedMesh> mesh;
    /** its place in the model */
    Matrix4 at;
  };
  struct Model {
    std::string asset;
    bool made = false;
    double triangles = 0, midTriangles = 0;
    std::vector<Part> full, mid;
    /** the picture of the far level and its quads (null: not made yet) */
    RenderTargetPtr picture;
    std::shared_ptr<InstancedMesh> far;
    bool pictureFailed = false;
    /** how often the picture was put off because the model's pictures were not decoded yet */
    int pictureWaits = 0;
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
  /** what was said of the levels last (render/treemodels.cpp: said in the console when it changes) */
  std::string said_;
  int saidTimes_ = 0;
  bool dirty_ = true;
  bool build(Model& m);
  bool makePicture(Model& m);
  void grow(std::vector<Part>& parts, size_t need);
  void growFar(Model& m, size_t need);
};

}  // namespace fs
