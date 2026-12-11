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

class ExpVehicleRig;
struct LoadedTile;

/** The parked cars of the loaded tiles. */
class ParkedCarRenderer {
 public:
  /** near by in detail (medium graphics and above) */
  bool detail = true;
  /** 2.7.2: container for streamed 3D experimental parked cars (added to the scene by Game) */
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
  struct ExpParked {
    std::string tileKey;
    size_t slotIdx = 0;
    std::string assetId;
    int paintHex = 0;
    std::unique_ptr<ExpVehicleRig> rig;
  };

  void restoreAllExp();

  std::vector<GeometryPtr> simple_;
  std::vector<GeometryPtr> detailed_;
  const MaterialPtr material_;
  std::unordered_map<std::string, TileCars> perTile_;
  std::unordered_map<std::string, ExpParked> expActive_;
};

}  // namespace fs
