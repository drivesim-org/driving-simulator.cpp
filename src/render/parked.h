// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The cars parked along the streets (src/world/parked), drawn as instances:
 * one mesh per kind of car and tile.  On the lowest graphics, and far away on
 * the others, a car is two boxes; near by on medium and above it has a
 * shaped body, glass, wheels and lights.  They are drawn on every graphics
 * level – a street lined with cars drives differently from an empty one.
 *
 * Origin: src/render/parked.ts @ v1.7.7
 */
#pragma once

#include <array>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"

namespace fs {

struct LoadedTemplate;
struct LoadedTile;

/** The parked cars of the loaded tiles. */
class ParkedCarRenderer {
 public:
  /** near by in detail (medium graphics and above) */
  bool detail = true;
  /** 2.7.2 / 3.0.0: container for GPU-instanced 3D parked cars (added to the scene from Game) */
  const std::shared_ptr<Group> expGroup = make<Group>();

  ParkedCarRenderer();
  ~ParkedCarRenderer();

  void add(LoadedTile& tile, const std::shared_ptr<Group>& group);
  void remove(const LoadedTile& tile);
  /** Detail by the distance from the viewer. */
  void update(double x, double z);
  /** 2.7.2: number of currently active experimental 3D parked cars (for tests). */
  size_t expShown() const;

 private:
  struct ParkedSlot {
    double x = 0, y = 0, z = 0, yaw = 0;
    int model = 0;
    int colour = 0;
    uint32_t paintHex = 0;
    std::string assetId;
    size_t meshIdx = 0;
    int instIdx = 0;
    Matrix4 baseMat;
    bool hidden = false;
  };
  struct TileCars {
    std::vector<std::shared_ptr<InstancedMesh>> meshes;
    /** the kind of car of each mesh */
    std::vector<int> kinds;
    std::vector<ParkedSlot> slots;
    double cx = 0;
    double cz = 0;
  };
  struct HiddenSlot {
    std::string tileKey;
    size_t slotIdx = 0;
  };
  struct TemplatePart {
    GeometryPtr geo;
    MaterialPtr mat;
    bool isPaint = false;
    bool castShadow = true;
  };
  struct AssetPool {
    int builtLod = -1;
    const LoadedTemplate* tplPtr = nullptr;
    std::vector<TemplatePart> tplParts;
    std::vector<std::shared_ptr<InstancedMesh>> meshes;
    int capacity = 0;
  };
  struct Cand {
    double dist2 = 0;
    const std::string* tileKey = nullptr;
    size_t slotIdx = 0;
  };

  void restoreAllExp();
  void buildAssetTemplate(const std::string& assetId, const LoadedTemplate& tpl, AssetPool& pool);
  void ensurePoolCapacity(const std::string& assetId, AssetPool& pool, int needed);

  std::vector<GeometryPtr> simple_;
  std::vector<GeometryPtr> detailed_;
  const MaterialPtr material_;
  std::unordered_map<std::string, TileCars> perTile_;
  std::unordered_map<std::string, AssetPool> pools_;
  std::vector<HiddenSlot> hiddenSlots_;
  std::vector<Cand> cands_;
  std::vector<InstancedMesh*> dirtyProc_;
  uint64_t tileRev_ = 0;
  uint64_t builtTileRev_ = 0;
  uint64_t builtStreamVer_ = 0;
  double builtX_ = 1e18;
  double builtZ_ = 1e18;
  double procX_ = 1e18;
  double procZ_ = 1e18;
  uint64_t procTileRev_ = ~0ull;
  bool procDetail_ = false;
  bool expWasEnabled_ = false;
  size_t expShownCount_ = 0;
};

}  // namespace fs
