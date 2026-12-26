// SPDX-License-Identifier: AGPL-3.0-only
/**
 * @file destructibles.h
 * 3.2.0 (Progressive Engine 0.3.0): DriveSim world-level bridge for
 * `pe::physics::DestructibleWorld3D`.
 *
 * Streams tile signs, street lamps, bollards, mirrors, roadside trees, traffic
 * lights, pedestrian signal poles, and ZOB/highway structures into the spatial
 * hash destructible solver (`SleepingIntact` at 0.00 ms CPU until approached).
 *
 * When a vehicle strikes a roadside object:
 *  1. Computes exact 2-way Newton-3rd-law vehicle recoil and converts contacts
 *     into vehicle-local `LocalImpact` records for the 44-node `JBeamChassis`.
 *  2. Emits `onFirstStrike(ObjectMeta)` on the exact strike frame so DriveSim
 *     hides the static `SignRenderer` / `PropRenderer` / `SignalRenderer` /
 *     `PedLightRenderer` instance cleanly in O(1).
 *  3. Renders ONLY `ever_struck` live deformed tubes, beams, sign plates,
 *     luminaires, falling leafy tree branches, debris, and sparks via pooled
 *     GPU `InstancedMesh`es (0 draw calls when intact).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"
#include "physics/pe_destructible_world.h"
#include "render/actors.h"
#include "physics/vehicle/health.h"
#include "physics/vehicle/vehicle.h"
#include "world/pedlights.h"

namespace fs {

class DestructibleWorldSystem {
 public:
  /** Metadata linking a `pe::physics::DestructibleWorld3D` object ID back to its DriveSim static renderer. */
  struct ObjectMeta {
    int objectId = -1;
    std::string tileKey;
    std::string propKind;  // "sign", "lamp", "bollard", "mirror", "tree", "signal", "pedlight", "canopy", "railing", "guardrail"
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double discRadius = 0.08;
    uint32_t plateColorHex = 0xe8e8e4;
    bool removed = false;
  };

  /** Scene root containing pooled instanced meshes for struck/deformed destructible objects & debris. */
  const std::shared_ptr<Group> group = make<Group>();

  DestructibleWorldSystem();
  ~DestructibleWorldSystem();
  DestructibleWorldSystem(const DestructibleWorldSystem&) = delete;
  DestructibleWorldSystem& operator=(const DestructibleWorldSystem&) = delete;

  /** Clear all destructible objects, metadata, spatial lookup, and hide all render pools. */
  void clear();

  /** Unload all destructible objects belonging to `tileKey` (mirrors `SceneryCollider::remove`). */
  void removeTile(std::string_view tileKey);

  // --- Roadside object ingestion (called from `Game::tile`, `Game::buildPedLights`, signal rebuild) ---
  int addSign(std::string_view tileKey, double x, double y, double z, double yawRad,
              std::string_view primaryCode);
  int addLamp(std::string_view tileKey, double x, double y, double z, double yawRad);
  int addBollard(std::string_view tileKey, double x, double y, double z);
  int addMirrorPost(std::string_view tileKey, double x, double y, double z, double yawRad);
  int addTree(std::string_view tileKey, double x, double y, double z, double trunkDiamM, double heightM);
  int addSignalPole(std::string_view tileKey, double x, double y, double z, double yawRad, bool isPedLight);
  int addZobCanopy(std::string_view tileKey, double p0x, double p0z, double p1x, double p1z, double groundY);
  int addZobRailing(std::string_view tileKey, double x0, double z0, double x1, double z1, double groundY);
  int addWBeamGuardrail(std::string_view tileKey, double x0, double z0, double x1, double z1,
                        double groundY, double postSpacingM = 2.0);

  /** Replace all `"signals"` destructible Ampel masts from the latest `SignalRenderer::spots`. */
  void syncSignals(const std::vector<HeadSpot>& spots);
  /** Replace all `"pedlights"` destructible pedestrian signal masts from `PedPole` list. */
  void syncPedLights(const std::vector<PedPole>& poles);

  /**
   * O(1) spatial hash query used by `SceneryCollider::discSuppressed`:
   * returns true when a live (non-removed) destructible pole/tree/bollard owns the disc at `(x, z)`.
   */
  bool ownsDiscAt(double x, double z, double r = 0.08) const;

  /**
   * Step `pe::physics::DestructibleWorld3D` against the player vehicle, apply clamped 2-way recoil,
   * emit DriveSim `LocalImpact` hits and spatial audio cues, dispatch `onFirstStrike` for newly
   * struck intact objects, and refresh live instanced meshes.
   *
   * Returns the maximum closing impact speed (m/s) recorded on this step.
   */
  double step(double dt, Vehicle& v, const Vector3& carPos, const Quaternion& carQuat,
              double width, double length, double height, bool isBus,
              std::vector<LocalImpact>* outLocalHits,
              std::vector<pe::physics::DestructibleAudioEvent>* outAudio,
              const std::function<void(const ObjectMeta&)>& onFirstStrike = nullptr);

  /** Rebuild pooled GPU instanced meshes for all struck objects, branches, debris & sparks. */
  void syncMeshes(const Vector3& anchorRef);

  const pe::physics::DestructibleWorld3D& world() const { return world_; }
  const pe::physics::DestructibleWorldStats& stats() const { return world_.stats(); }
  size_t registeredObjectCount() const;
  size_t activeDrawCalls() const;
  size_t renderedInstances() const;

 private:
  struct Pool {
    GeometryPtr geo;
    MaterialPtr mat;
    std::shared_ptr<InstancedMesh> mesh;
    int count = 0;
  };

  static int64_t discCellKey(double x, double z);
  void registerMeta(int objectId, ObjectMeta meta);
  void ensurePoolCapacity(Pool& pool, int needed, const char* name, bool castShadow);
  void hideAllPools();

  pe::physics::DestructibleWorld3D world_{4.0};
  std::vector<ObjectMeta> meta_;
  std::unordered_map<int64_t, std::vector<int>> discGrid_;

  // Reusable scratch buffers (zero per-frame heap churn when idle)
  std::vector<pe::physics::VehicleRigidState> vehScratch_;
  std::vector<pe::physics::VehicleImpactFeedback> fbScratch_;
  std::vector<pe::physics::DestructibleContactHit> hitScratch_;
  std::vector<pe::physics::DestructibleAudioEvent> audioScratch_;

  Pool tubePool_;
  Pool boxPool_;
  Pool platePool_;
  Pool foliagePool_;
  Pool glassPool_;
  Pool sparkPool_;
  double anchorX_ = 0.0;
  double anchorZ_ = 0.0;
  bool anyRendered_ = false;
};

}  // namespace fs
