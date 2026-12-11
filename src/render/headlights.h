// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Headlights that light the road at dusk and at night.
 *
 * `PlayerLights`: the player's vehicle throws its dipped beam – short,
 * aimed down and a little to the right, so that it reaches further along the
 * right-hand verge than into the oncoming lane (the German pattern) – and,
 * switched on, its main beam: long and wide.  With the "medium" graphics and
 * up these are two real spotlights (no shadows); they are added to the scene
 * only once it first gets dark, so a game played by day pays nothing for
 * them.  On the "low" graphics a pool of light lies on the road instead: a
 * flat shape drawn over the ground in front of the vehicle, glowing.
 *
 * `TrafficGlow`: the lamps of the traffic's cars at night – white in front,
 * red behind, brighter when braking – as glowing points that light nothing
 * (one draw for all of them).  A car with its main beam on, or flashing it,
 * glows large: that is what dazzles.
 *
 * Origin: src/render/headlights.ts @ v1.7.7
 */
#pragma once

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"

namespace fs {

/** what the player's lights need each frame */
struct PlayerLightState {
  /** how dark it is, 0 day … 1 night (sim/beams darkness) */
  double dark = 0;
  /** the vehicle's model (its frame: x right, y up, forward −z, the origin on the ground) – null: no lights (on foot, flying) */
  Object3D* root = nullptr;
  /** from the origin to the front bumper (m) */
  double front = 0;
  /** height of the lamps (m) */
  double height = 0;
  bool low = false;
  bool high = false;
  /** the pool of light on the road instead of the spotlights */
  bool cheap = false;
  /** 2.7.0: half-spacing between left and right headlamps (m; 0 = single centered lamp e.g. motorcycle) */
  double halfWidth = 0;
  /** 2.7.0: atmospheric visibility (m) for volumetric beam scattering in fog/rain/snow */
  double visibility = 1e9;
  /** 2.7.0: true to enable full 3D dual asymmetric projectors, Fresnel volumetric beams, and glowing lens coronas */
  bool volumetric = false;
};

class PlayerLights {
 public:
  const std::shared_ptr<Group> group = make<Group>();

  explicit PlayerLights(const ObjectPtr& scene);

  void update(const PlayerLightState& s);

 private:
  const ObjectPtr scene_;
  bool added_ = false;
  const LightPtr dipped_;
  const LightPtr main_;
  /** 2.7.0: right-side asymmetric ECE R112 dipped projector (added only when volumetric && !cheap && halfWidth > 0) */
  const LightPtr dippedRight_;
  const std::shared_ptr<Group> rightGroup_ = make<Group>();
  bool rightAdded_ = false;
  Vector3 lamp_;
  Vector3 aim_;
  /** the pool of light of the low graphics: dipped and main beam */
  std::shared_ptr<Mesh> poolLow_;
  std::shared_ptr<Mesh> poolHigh_;
  const MaterialPtr poolMat_;
  MaterialPtr poolHighMat_;
  const std::shared_ptr<Group> poolFrame_ = make<Group>();
  /** 2.7.0: 3D volumetric headlight cones and glowing headlamp lens coronas (attached to scene only when volumetric is on) */
  const std::shared_ptr<Group> volFrame_ = make<Group>();
  bool volAdded_ = false;
  std::shared_ptr<Mesh> volLowL_, volLowR_;
  std::shared_ptr<Mesh> volHighL_, volHighR_;
  std::shared_ptr<Sprite> lensL_, lensR_;
  const UniformPtr uLowColor_ = uniform(Color(0xfff2dc));
  const UniformPtr uLowIntensity_ = uniform(0.0);
  const UniformPtr uHighColor_ = uniform(Color(0xeef5ff));
  const UniformPtr uHighIntensity_ = uniform(0.0);
  const UniformPtr uHaze_ = uniform(0.0);
  MaterialPtr lensMat_;
  Matrix4 tmpM_;
};

/** one car as its lamps need it */
struct GlowCar {
  int id = 0;
  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
  double length = 0;
  double width = 0;
  bool braking = false;
  /** 2.7.1: turn indicator (-1 left, 0 off, +1 right), blink phase, and reversing state */
  int blinker = 0;
  bool blinkOn = false;
  bool reverse = false;
  // Продольный тангаж кузова (рад), признак активного 3D ExpVehicleRig и точные якоря задних фонарей
  double pitch = 0;
  bool hasExpRig = false;
  bool hasRearAnchors = false;
  bool hasTailL = false;
  bool hasTailR = false;
  bool hasTurnL = false;
  bool hasTurnR = false;
  bool hasRevL = false;
  bool hasRevR = false;
  Vector3 tailL;
  Vector3 tailR;
  Vector3 turnL;
  Vector3 turnR;
  Vector3 revL;
  Vector3 revR;
  double zRear = 0;
};

/**
 * 2.7.1: Dynamic pool of real 3D PointLights placed at the nearest active street lamp heads at night.
 * Detached completely by day (or on low/medium graphics) so daytime shaders pay zero light slots.
 */
class StreetLightPool {
 public:
  static constexpr int MAX_LIGHTS = 6;

  explicit StreetLightPool(const ObjectPtr& scene);

  /** Update nearest street lamp 3D PointLights (budget: 0 verylow/low/medium, 3 high, 4 ultra, 6 nomercy). */
  void update(const std::vector<Vector3>& heads, const Vector3& refPos, double dark, int budget);

  int activeCount() const { return activeCount_; }

 private:
  const ObjectPtr scene_;
  const std::shared_ptr<Group> group_ = make<Group>();
  std::vector<LightPtr> lights_;
  int attachedBudget_ = 0;
  int activeCount_ = 0;
};

/**
 * The lamps of the traffic at night:
 *  - `points`: crisp directional headlamp, tail/brake, CHMSL, amber turn-signal, and reverse coronas (1 draw);
 *  - `beams`: 2.7.1 3D paired volumetric Fresnel headlight cones, forward asphalt light pools, and rear brake glow
 *    for the nearest active traffic cars (instanced, scaled by quality tier);
 *  - dynamic 3D SpotLights (attached via `attachScene` on high/ultra/nomercy at night, detached by day) so
 *    oncoming and nearby traffic cars genuinely illuminate 3D roads, signs, and the player's vehicle.
 */
class TrafficGlow {
 public:
  static constexpr int MAX_BEAM_CARS = 20;
  static constexpr int MAX_SPOT_CARS = 3;

  std::shared_ptr<Points> points;
  const std::shared_ptr<Group> beams = make<Group>();

  TrafficGlow();

  /** Attach scene for dynamic 3D traffic SpotLights (optional; detached cleanly by day or when detail < 3). */
  void attachScene(const ObjectPtr& scene);

  /**
   * Places the lamps, 3D volumetric beams, road pools, and dynamic 3D SpotLights of `cars` for the camera:
   * `dark` 0 … 1, `heightPx` viewport height in pixels, `high(id)` main beam lit, `glare` dazzle factor,
   * `detail` quality tier (0 verylow .. 5 nomercy), `visibility` atmospheric sight distance (m).
   */
  void update(const std::vector<GlowCar>& cars, double dark, const Camera& camera, double heightPx,
              const std::function<bool(int id)>& high, double glare, int detail = 2, double visibility = 1e9);

  /** Данные активного 3D ExpVehicleRig автомобиля трафика для точной привязки огней и гашения дубликатов. */
  struct CarRigInfo {
    bool hasExpRig = false;
    bool hasRearAnchors = false;
    bool hasTailL = false;
    bool hasTailR = false;
    bool hasTurnL = false;
    bool hasTurnR = false;
    bool hasRevL = false;
    bool hasRevR = false;
    Vector3 tailL;
    Vector3 tailR;
    Vector3 turnL;
    Vector3 turnR;
    Vector3 revL;
    Vector3 revR;
    double zRear = 0.0;
  };

  /** Передать актуальную карту 3D-ригов трафика и синхронизированное время симуляции (для фазы поворотников). */
  void setCarRigs(std::unordered_map<int, CarRigInfo> rigs, double simTime);
  const CarRigInfo* carRig(int id) const;
  bool hasSimTime() const { return hasSimTime_; }
  double simTime() const { return simTime_; }

  int activeSpotCount() const { return activeSpotCount_; }
  int activeBeamCars() const { return activeBeamCars_; }

 private:
  std::unordered_map<int, CarRigInfo> carRigs_;
  double simTime_ = 0.0;
  bool hasSimTime_ = false;
  // (the arrays of the original are those of the attributes)
  const AttrPtr pos_;
  const AttrPtr col_;
  const AttrPtr size_;
  const GeometryPtr geo_ = make<BufferGeometry>();
  const UniformPtr uScale_ = uniform(500.0);

  // 2.7.1: 3D instanced traffic volumetric headlight cones, forward road pools, and rear brake glow
  const UniformPtr uBeamIntensity_ = uniform(0.0);
  const UniformPtr uBeamHaze_ = uniform(0.0);
  std::shared_ptr<InstancedMesh> coneMesh_;
  std::shared_ptr<InstancedMesh> roadPoolMesh_;
  std::shared_ptr<InstancedMesh> brakePoolMesh_;
  MaterialPtr roadPoolMat_;
  MaterialPtr brakePoolMat_;
  int activeBeamCars_ = 0;

  // 2.7.1: Real 3D SpotLights for nearest traffic cars (high: 1, ultra: 2, nomercy: 3; 0 by day)
  ObjectPtr scene_;
  const std::shared_ptr<Group> spotGroup_ = make<Group>();
  std::vector<LightPtr> spots_;
  int attachedSpotBudget_ = 0;
  int activeSpotCount_ = 0;
};

}  // namespace fs
