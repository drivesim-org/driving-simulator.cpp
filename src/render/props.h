// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Instanced scenery per tile: trees and street lamps.
 *
 * Origin: src/render/props.ts @ v1.7.7
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"
#include "render/parked.h"
#include "render/treemodels.h"  // (2.6.13 lane trees)

namespace fs {

struct LoadedTile;

/**
 * How wide a tree is drawn (the scale across of its unit shape) for its
 * height `h` and a random number `r` in [0, 1).  A broadleaf tree's crown is
 * as wide as real ones: about 6 m at 7 m high, 8–9 m at 10 m, 11–13 m at
 * 15 m, at most 14 m (the unit crown is 0.6 across); the other kinds keep
 * their shape's proportions.
 */
double treeWidth(int kind, double h, double r);

/** 2.2: the kinds of small things beside the road this file draws (TileObject::k): "lamp", "mirror", "bollard", "bench", "bin". */
const std::vector<std::string>& propKinds();
/** … how high one is (m), and how thick what a car would hit (the radius of its post; 0: nothing stands in the way) */
double propHeight(const std::string& kind);
double propPost(const std::string& kind);

/** Minimum XZ separation (metres) enforced between distinct street lamps by deduplication. */
inline constexpr double MIN_LAMP_SPACING_M = 11.0;
/** Deduplicates lamp placements `(x, y, z, yaw)` enforcing minimum XZ separation `minSpacing`. */
std::vector<std::array<double, 4>> deduplicateLamps(const std::vector<std::array<double, 4>>& lamps, double minSpacing = MIN_LAMP_SPACING_M);

/** which of the trees' materials (for what teaches them the season): 'deciduous' | 'evergreen' | 'orchard' */
enum class TreeMaterialKind { Deciduous, Evergreen, Orchard };

class PropRenderer {
 public:
  /** global multiplier for how many trees are drawn (quality setting) */
  double density = 1;
  /** 3.0.0: "primitive" graphics preset – hides trees and street props to keep scene ultra-minimal */
  bool primitive = false;
  /** Cinema / showcase mode: disables 420/800/1200 m distance thinning & hi/lo swaps on stock trees (zero pop-in). */
  bool cinemaNoThinning = false;
  /** 3.0.0: deterministic map seed mixed into per-tree Poly Haven model distribution */
  uint32_t lookTreeSeed = 0;
  /** the cars parked along the streets (render/parked): on every graphics level, in detail from medium on */
  ParkedCarRenderer parked;
  /**
   * 2.6.13 (lane trees): the trees drawn with an imported model (patch/treemodel.h) – instanced, in full near, a
   * lighter copy, a picture far off (render/treemodels.h).  Its group is put into the scene by the game; its
   * `renderer` set by the game draws the pictures.
   */
  TreeModelRenderer treeModels;

  /** Optional world-space XZ filter skipping stock OSM trees inside custom landmark plazas/islands. */
  std::function<bool(double x, double z)> treeSkip;
  /** Optional world-space XZ filter skipping stock/procedural lamps inside custom landmark clear zones. */
  std::function<bool(double x, double z)> lampSkip;

  PropRenderer();

  /** The season on the trees: broadleaf and the other deciduous kind, conifers, fruit trees (game/outdoors). */
  void setSeason(const std::function<void(Material&, TreeMaterialKind)>& patch);
  /** Trees throw shadows (the highest quality only: there are many of them). */
  void setShadows(bool on);
  /** 3.1.3: Render all stock & model trees semi-transparent so roads and signs behind foliage stay clear. */
  void setTreeTransparency(bool on);
  bool treeTransparency() const { return transparentTrees_; }
  /** 3.1.3: Scale the height of ALL loaded & future trees globally (0.25 … 2.5). */
  void setTreeHeightScale(double scale);
  double treeHeightScale() const { return treeHeightScale_; }
  /** 3.1.3: Raycast against all loaded stock & Poly Haven model trees for tap-to-adjust tree height. */
  struct TreeHit {
    double dist = 1e18;
    double x = 0, y = 0, z = 0;
    double h = 0;
  };
  std::optional<TreeHit> pickTreeAlong(double ox, double oy, double oz, double dx, double dy, double dz, double maxDist = 220.0) const;
  /** 3.1.9: Visit all loaded stock & model trees within [minX..maxX] x [minZ..maxZ] for camera obstacle avoidance. */
  void forEachTreeInBox(double minX, double minZ, double maxX, double maxZ,
                        const std::function<void(double x, double baseY, double z, double h, double crownR)>& fn) const;
  void add(LoadedTile& tile);
  void remove(const LoadedTile& tile);
  /** 3.2.0: Hide a struck static prop ("lamp", "bollard", "mirror", "bench", "bin", or "tree") for live destructible swap. */
  bool hidePropNear(const std::string& tileKey, double x, double z, const std::string& kind, double maxDist = 0.95);
  /** Restore all static props and trees hidden by `hidePropNear()`. */
  void restoreDestroyedProps();
  /** Choose tree detail and density per tile from the viewer position (and optional horizontal look direction). */
  void update(double x, double z, double fx = 0, double fz = 0);

  // --- 2.2.3, issue #6 item 6 (not in 1.7.7): the street lights come on at night ---
  /**
   * How dark it is (0 day … 1 night: BeamPlay::dark) – the lamps' glass glows warm from dusk on – and whether their
   * light lies on the road below them (`pools`: soft pool under each lamp; `detail`: 0 verylow, 1 low, 2 medium,
   * 3 high, 4 ultra, 5 nomercy – adds glowing lamp head coronas & 3D Fresnel volumetric downward light cones).
   */
  void setNight(double dark, bool pools, int detail = 1, double visibility = 1e9);
  /** The glowing lamp heads nearest to (x, z), at most `max`, within `radius` (m): world places, nearest first. */
  std::vector<Vector3> lampsNear(double x, double z, size_t max, double radius) const;
  /** how bright the lamps are now (0 off … 1): what setNight made of the darkness */
  double lampsOn() const { return lampsOn_; }
  // --- end 2.2.3 ---

  // --- 2.6.x lane look (look-2): street furniture drawn with Poly Haven's models ---
  /** a kind of small thing ('lamp', 'bench') drawn with an imported model: its asset, its height (0: the model's own) */
  struct LookModel {
    std::string kind;
    std::string asset;
    double metres = 0;
  };
  /**
   * The Poly Haven look's furniture (editor/tools/look.h lookFurniture; empty: none).  The nearest `lookNear` things of
   * each kind within `lookRadius` m of the viewer are drawn with the model – one instanced mesh per part of it, the
   * stock instance hidden (scaled to nothing) – the others, and all of them until the model's bytes are here, as the
   * game draws them.  Chosen anew in `update` when the viewer has gone 6 m or tiles came or went.
   */
  void setLookModels(std::vector<LookModel> models);
  /** what the look's furniture hangs in (the game puts it into the scene) */
  const std::shared_ptr<Group> lookGroup = make<Group>();
  size_t lookNear = 24;
  double lookRadius = 110;
  /** how many things are drawn with a model now (tests) */
  size_t lookShown() const;
  // --- lane look: end ---

  // --- 2.8.0: Full Poly Haven world mode automatic 3D trees & radius-driven LODs ---
  /**
   * Automatic Poly Haven models for stock trees by kind (0=broadleaf, 1=conifer, 2=shrub, 3=fruit; empty: stock)
   * and high-quality replacement radius in metres (30 … 250).  Foreground trees get full 3D models, mid-range
   * trees get thinned 3D LODs, and distant trees become seamless 3-angle sun-lit 12-triangle impostors.
   */
  void setLookTrees(const std::array<std::string, 4>& assets, double radius);
  /** Uncapped cinema/showcase override for tree LOD reaches and instance budgets (eliminates all tree pop-in). */
  void setCinemaTreeRange(double nearReach, double midReach, size_t fullCap, size_t midCap);
  /** Optional extra broadleaf species asset ids (e.g. linden, oak) mixed deterministically with kind 0. */
  void setLookBroadleafVariants(std::vector<std::string> variants);
  /** how many stock trees are currently routed through automatic Poly Haven 3D/impostor tree models */
  size_t lookTreesActive() const { return lookTreesActive_; }
  // --- 2.8.0: end ---

 private:
  struct TreeMesh {
    std::shared_ptr<InstancedMesh> mesh;
    int kind = 0;
    int total = 0;
    /** 3.1.3: Unscaled base height per stock tree instance so treeHeightScale rescales drift-free. */
    std::vector<float> baseH;
  };
  struct TileProps {
    std::shared_ptr<Group> group;
    std::vector<TreeMesh> trees;
    struct StockTree {
      float x = 0, y = 0, z = 0, h = 0;
      int kind = 0;
    };
    std::vector<StockTree> stockTrees;
    std::vector<TileObject> manualTreeObjs;
    double cx = 0;
    double yBase = 0;
    double cz = 0;
    /** 2.2.3 / 2.7.1: the lamps' glass, pools of light, 3D volumetric cones, and glowing luminaire coronas */
    std::shared_ptr<InstancedMesh> glass, pools, cones, coronas;
    std::vector<Vector3> heads;
    /** Kept lamp post XZ positions (world coordinates) for global spatial-hash deduplication across tiles. */
    std::vector<std::array<double, 2>> lampXZ;
    // --- 2.6.x lane look (look-2): the stock instances by kind ('lamp', 'bench' …) ---
    std::vector<std::pair<std::string, std::shared_ptr<InstancedMesh>>> stock;
    // --- lane look: end ---
  };
  /** Unit-height tree shapes (1 = full tree height), detailed and reduced. */
  struct TreeGeometries {
    std::vector<GeometryPtr> hi, lo;
  };
  static TreeGeometries treeGeometries();

  const TreeGeometries geos_;
  const GeometryPtr lampGeo_;
  /** one material for each kind of tree (broadleaf, conifer, …): the season colours and strips them each in its own way */
  std::vector<MaterialPtr> treeMats_;
  bool transparentTrees_ = false;
  double treeHeightScale_ = 1.0;
  const MaterialPtr lampMat_;
  /** 2.2.3 / 2.7.1: the lamps' glass, ground light pool, 3D downward volumetric cone, and luminaire glow corona */
  const UniformPtr uConeIntensity_ = uniform(0.0);
  const UniformPtr uConeHaze_ = uniform(0.0);
  const UniformPtr uCoronaIntensity_ = uniform(0.0);
  const GeometryPtr glassGeo_, poolGeo_, coneGeo_, coronaGeo_;
  const MaterialPtr glassMat_, poolMat_, coneMat_, coronaMat_;
  double lampsOn_ = 0;
  bool poolsShown_ = false;
  bool conesShown_ = false;
  bool coronasShown_ = false;
  /** 2.2: the shapes of the other small things, by kind (in the order they are drawn) */
  std::vector<std::pair<std::string, GeometryPtr>> thingGeos_;
  std::unordered_map<std::string, TileProps> perTile_;
  bool shadows_ = false;
  // --- 2.6.x lane look (look-2) ---
  struct LookKind {
    LookModel model;
    /** one instanced mesh per mesh of the model, and each one's place in the model scaled to its height (null: not made yet) */
    std::vector<std::pair<std::shared_ptr<InstancedMesh>, Matrix4>> parts;
    size_t shown = 0;
  };
  std::vector<LookKind> look_;
  /** the stock instances hidden for a model: the mesh, its index, its matrix before */
  struct Hidden {
    std::weak_ptr<InstancedMesh> mesh;
    int index = 0;
    Matrix4 was;
  };
  std::vector<Hidden> hidden_;
  /** 3.2.0: Static prop/lamp/tree instances hidden when taken over by live destructible physics. */
  struct DestroyedProp {
    std::string tileKey;
    std::string kind;
    double x = 0.0, z = 0.0;
    std::weak_ptr<InstancedMesh> mesh;
    int index = 0;
    Matrix4 was;
    std::weak_ptr<InstancedMesh> lampGlass, lampPools, lampCones, lampCoronas;
  };
  std::vector<DestroyedProp> destroyedProps_;
  bool isDestroyedPropAt(const InstancedMesh* mesh, int index) const;
  double lookX_ = 1e18, lookZ_ = 1e18;
  bool lookDirty_ = true;
  void lookChoose(double x, double z);
  bool lookMake(LookKind& k);
  // --- lane look: end ---
  // --- 2.8.0: automatic Poly Haven tree replacement state ---
  std::array<std::string, 4> lookTreeAssets_{};
  std::array<bool, 4> lookTreeReady_{false, false, false, false};
  std::vector<std::string> lookBroadleafExtras_{};
  std::vector<bool> lookBroadleafExtrasReady_{};
  double lookTreeRadius_ = 90;
  size_t lookTreesActive_ = 0;
  bool lookTreesDirty_ = false;
  uint64_t propTileRev_ = 0;
  uint64_t stockLodRev_ = ~0ull;
  double stockLodX_ = 1e18;
  double stockLodZ_ = 1e18;
  double stockLodDensity_ = -1.0;
  bool stockLodPrimitive_ = false;
  bool stockLodCinema_ = false;
  void syncTileLookTrees(const std::string& key, TileProps& p);
  void syncAllLookTrees();
  // --- 2.8.0: end ---
};

}  // namespace fs
