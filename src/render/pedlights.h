// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The pedestrian lights (world/pedlights says where they stand): a head
 * with the red standing and the green walking figure, facing across the
 * road, and the yellow box with the button and the lamp "Signal kommt".
 * Everything instanced – a town has hundreds of them.
 *
 * Origin: src/render/pedlights.ts @ v1.7.7
 */
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "engine/engine.h"
#include "world/pedlights.h"

namespace fs {

class SignalSystem;

class PedLightRenderer {
 public:
  const std::shared_ptr<Group> group = make<Group>();

  PedLightRenderer();

  /** Set the lights up anew (the road network comes in pieces). */
  void rebuild(const std::vector<PedPole>& poles);
  void update(SignalSystem& signals, double camX = NAN, double camZ = NAN);
  /** 3.2.0: Hide a struck static pedestrian-signal pole and its head/button box for live destructible swap. */
  bool hidePoleNear(double x, double z, double maxDist = 0.95);
  /** Restore all pedestrian-signal poles hidden by `hidePoleNear()`. */
  void restoreHiddenPoles();
  void dispose();

 private:
  struct PoleRef {
    std::shared_ptr<InstancedMesh> housing;
    std::shared_ptr<InstancedMesh> box;
    std::shared_ptr<InstancedMesh> red;
    std::shared_ptr<InstancedMesh> green;
    std::shared_ptr<InstancedMesh> lamp;
    int idx = 0;
    int bucket = -1;
    bool hidden = false;
    Matrix4 savedHousing;
    Matrix4 savedBox;
  };
  struct Bucket {
    double cx = 0.0;
    double cz = 0.0;
    double radius = 0.0;
    std::array<std::shared_ptr<InstancedMesh>, 5> meshes;
    std::vector<size_t> poleIndices;
    bool visible = true;
  };
  std::vector<PedPole> poles_;
  std::vector<PoleRef> refs_;
  std::vector<Bucket> buckets_;
  std::vector<std::shared_ptr<InstancedMesh>> meshes_;
  std::shared_ptr<InstancedMesh> red_;
  std::shared_ptr<InstancedMesh> green_;
  std::shared_ptr<InstancedMesh> lamp_;
  std::vector<std::shared_ptr<InstancedMesh>> dirtyColors_;
  /** what each pole shows now: 0 red, 1 green, 2 dark (−1: not set yet); the request lamp */
  std::vector<int8_t> shown_;
  std::vector<int8_t> asked_;
  const TexturePtr figureTex_;
  const TexturePtr requestTex_;
  // (in front of the face of the head and of the box, also from afar: drawn nearer than the faces they lie on)
  const MaterialPtr figureMat_;
  const MaterialPtr requestMat_;
  const MaterialPtr housingMat_;
  const MaterialPtr boxMat_;
};

}  // namespace fs
