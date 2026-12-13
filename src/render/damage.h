// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Destruction v2 — BeamNG / Wreckfest Level):
 *  - 3D Mass-Spring JBeam-Lite structural chassis cage (`JBeamChassis`, 44 mass nodes, ~152 beams)
 *    with elastoplastic yield, Euler compression buckling (rail kinks & tented hood V-crease),
 *    tensile fracture, and progressive 120-200 ms crumple waves (silky F8 0.10x slow-motion);
 *  - Precomputed 4-node smooth inverse-distance 3D cage skinning onto Blender GLB and procedural
 *    body meshes with zone affinity, compliance grading (preserving solid exposed TDI engines),
 *    blended crease normal recalculation, and scraped bare-metal vertex shading;
 *  - Real 4-stage panel damage lifecycle (`Intact -> Deformed -> Dangling -> Detached`) across
 *    hood, trunk, 4 doors, front/rear bumpers (using disconnected GLB mesh islands!), and side
 *    mirrors, with hinged wobble, asphalt drag sparks, and multi-bounce tumbling debris;
 *  - Mechanical, suspension & electrical cascade: JBeam-driven wheel camber/toe/vertical bend,
 *    rim sparks, per-corner headlight/taillight kill & electrical flicker, immediate pressurized
 *    radiator steam plumes, glossy coolant/oil puddles, and exact bitwise/epsilon KeyT repair.
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "sim/jbeam.h"
#include "sim/vehicle/health.h"

namespace fs {

class ExpVehicleRig;
class PlayerCar;
class VehicleModel;

/** All 10 vehicle panels participating in the 4-stage damage lifecycle. */
enum class PanelSlot : int {
  Hood = 0,
  Trunk = 1,
  DoorFL = 2,
  DoorFR = 3,
  DoorRL = 4,
  DoorRR = 5,
  FrontBumper = 6,
  RearBumper = 7,
  MirrorL = 8,
  MirrorR = 9,
  Count = 10,
};

/** 4-stage realistic panel damage lifecycle. */
enum class PanelStage : uint8_t {
  Intact = 0,
  Deformed = 1,
  Dangling = 2,
  Detached = 3,
};

class VehicleDamageRig {
 public:
  /** World-space VFX container (detached parts, sparks, steam/smoke, glass shards, puddles). */
  const std::shared_ptr<Group> worldGroup = make<Group>();

  VehicleDamageRig();
  ~VehicleDamageRig();
  VehicleDamageRig(const VehicleDamageRig&) = delete;
  VehicleDamageRig& operator=(const VehicleDamageRig&) = delete;

  /** Attach the structural frame, JBeam cage, airbag, and glass crack layer to `model`. */
  void attachTo(VehicleModel* model, double length = 4.68, double width = 1.76, double height = 1.46,
                double massKg = 1520.0);

  /** Attach directly to an arbitrary group and `ExpVehicleRig` (e.g., an oncoming or multi-class crash-test vehicle). */
  void attachToGroup(const std::shared_ptr<Group>& rootGroup, ExpVehicleRig* expRig = nullptr,
                     double length = 4.68, double width = 1.76, double height = 1.46, double massKg = 1520.0);

  /** Inject a localized collision as a progressive 120-200 ms JBeam crumple wave (zero 1-frame snap). */
  void onImpact(const LocalImpact& imp, const VehicleHealth& health, const Vector3& carWorldPos,
                const Quaternion& carWorldQuat, const Vector3& carVel, int paintHex = 0xf4f4f0);

  /** Advance JBeam solver, smooth cage skinning, dangling panels, wheel bend, lamp kill, steam, sparks & debris. */
  void step(const VehicleHealth& health, const Vector3& carWorldPos, const Quaternion& carWorldQuat,
            double dt, double now, const std::function<double(double, double)>& heightAt = nullptr);

  /** Sync JBeam suspension bend, lamp kill, and radiator/oil rupture back into `VehicleHealth`. */
  void syncToHealth(VehicleHealth& health) const { jbeam_.syncToHealth(health); }

  /** Instant fluid spill (splashes + organic glossy puddles), e.g. when hitting crash-test barrels. */
  void addFluidSpill(const Vector3& worldPt, int colorHex = 0x1e6040, double radius = 0.0, double groundY = -1e9);

  /** Full restoration of JBeam cage, factory vertices/normals, panels, wheels, lamps, and VFX (KeyT). */
  void repair();

  /** Diagnostic & test inspection metrics. */
  const JBeamChassis& jbeam() const { return jbeam_; }
  PanelStage panelStage(PanelSlot slot) const;
  double panelHingeAngle(PanelSlot slot) const;
  bool radiatorRuptured() const { return jbeam_.cascade().radiatorRuptured; }
  bool airbagDeployed() const { return airbagDeployed_; }
  /** The cage has been pushed into where the people sit (firewall, a flank or the roof): they are taken out of the picture. */
  bool cabinCrushed() const { return cabinCrushed_; }
  double airbagInflation() const { return airbagInflate_; }
  double maxPuddleScale() const;
  double maxDebrisDistanceFrom(const Vector3& origin) const;
  size_t deformedMeshCount() const { return tracks_.size(); }
  size_t activeDebrisCount() const { return debris_.size(); }
  size_t activePuddleCount() const { return puddles_.size(); }
  size_t detachedWheelCount() const {
    size_t c = 0;
    for (bool d : detachedWheels_)
      if (d) c++;
    return c;
  }
  double totalVertexDisplacement() const { return totalDisp_; }
  double maxVertexDisplacement() const { return maxDisp_; }

 private:
  enum class ParticleKind { Spark, Glass, Smoke, Splash };

  struct SkinBind {
    std::array<uint8_t, 4> node{0, 0, 0, 0};
    std::array<float, 4> w{1.0f, 0.0f, 0.0f, 0.0f};
  };

  struct MeshTrack {
    std::weak_ptr<Mesh> mesh;
    GeometryPtr geom;
    AttrPtr restPos;
    AttrPtr restNor;
    AttrPtr restCol;
    std::vector<Vector3> restRoot;   // factory vertex positions in vehicle-root local space
    std::vector<SkinBind> binds;     // precomputed 4-node smooth JBeam cage weights
    std::vector<uint8_t> islandTag;  // 0 = body, 1 = front bumper island, 2 = rear bumper island
    double skinScale = 1.0;          // 1.0 sheet metal/trim/doors, 0.16 solid engine core
    bool rigidEngineCore = false;    // true: rigidly translates with JB_F_ENG_C so engine stays crisp & never pokes out front!
    bool isHood = false;             // true: hinge-pinned curved transverse V-tent buckling (never stabs windshield!)
    bool isHoodInner = false;        // true: recessed -10 mm beneath outer hood skin
    bool isDoorInner = false;        // true: recessed inward on deformation so beams/channels never poke through doors
    double hoodZHinge = -0.90;
    double hoodZNose = -2.30;
    bool hasFrontBumperIsland = false;
    bool hasRearBumperIsland = false;
    bool hadOrigColor = false;
    bool scuffReady = false;
    bool allowScuff = true;
    MaterialPtr origMat;
    std::vector<MaterialPtr> origMats;
    Matrix4 toRoot;
    Matrix4 fromRoot;
  };

  /** Solid mechanical GLB subassembly (TDI engine, clutch, steering column) translated rigidly with JBeam core. */
  struct RigidPartTrack {
    std::weak_ptr<Object3D> obj;
    Vector3 restPos;
    Vector3 restRot;
    int driverNode = JB_F_ENG_C;
    double zScale = 0.90;
    double pitchScale = 0.20;
    double triggerDisp = 0.0;
    bool poleAvoid = false;
  };

  struct PanelState {
    PanelStage stage = PanelStage::Intact;
    double damage = 0.0;
    double angle = 0.0;
    double angVel = 0.0;
    double targetAngle = 0.0;
    double twistRoll = 0.0;
    double tornSide = -1.0;   // -1 left torn / right hinged, +1 right torn / left hinged
    double sparkAccum = 0.0;
  };

  struct DebrisPiece {
    std::shared_ptr<Group> obj;
    Vector3 vel;
    Vector3 angVel;
    double radius = 0.25;
    double life = 18.0;
    int bounces = 0;
    bool isWheel = false;
    double rollYaw = 0.0;
    double rollSpin = 0.0;
    double tipAngle = 0.0;
    double wobblePhase = 0.0;
    double slideSparkAccum = 0.0;
  };

  struct PuddleTrack {
    std::shared_ptr<Mesh> mesh;
    double curScale = 0.36;
    double growRate = 0.45;
  };

  struct Particle {
    ObjectPtr obj;
    MaterialPtr mat;
    ParticleKind kind = ParticleKind::Spark;
    Vector3 vel;
    double life = 1.0;
    double maxLife = 1.0;
    double baseScale = 1.0;
    double grow = 0.0;
    double baseOpacity = 1.0;
    double spin = 0.0;
    bool gravity = true;
  };

  ExpVehicleRig* resolveExpRig() const;
  void syncTargetRig();
  void clearTracks();
  void buildInternals();
  void updateInternalsFromJBeam();
  void captureDeformableMeshes();
  void updateDeformedMeshes(bool forceUpdate);
  void updatePanelLifecycle(const VehicleHealth& health, const Vector3& carPos, const Quaternion& carQuat,
                            const Vector3& carVel, double dt, const std::function<double(double, double)>& heightAt);
  void updateLampAndWheelCascade(const VehicleHealth& health, const Vector3& carPos, const Quaternion& carQuat,
                                 const Vector3& carVel, double dt);
  bool tryDetachGlbPart(const std::string& glbPart, const Vector3& fallbackLocalPos, const Vector3& carPos,
                        const Quaternion& carQuat, const Vector3& carVel, double impulse);
  bool tryDetachBumperIsland(bool front, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnDebris(const std::string& partName, const Vector3& localPos, const Vector3& dims, int colorHex,
                   const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnTrimFragments(const std::string& tag, const Vector3& localPos, int colorHex, int count,
                          const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnWheelDebris(int corner, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel);
  void spawnSparks(const Vector3& worldPt, const Vector3& worldNormal, int count);
  void spawnGlassShards(const Vector3& worldPt, const Vector3& carVel, int count);
  void spawnFluidSplash(const Vector3& worldPt, int colorHex, int count);
  void spawnFluidPuddle(const Vector3& worldPt, int colorHex, double radius, double groundY);

  VehicleModel* target_ = nullptr;
  std::weak_ptr<Group> targetRoot_;
  ExpVehicleRig* explicitExpRig_ = nullptr;
  uint64_t lastExpBuildId_ = 0;
  bool lastExpActive_ = false;
  bool hasGlbEngine_ = false;

  double length_ = 4.68;
  double width_ = 1.76;
  double height_ = 1.46;
  double massKg_ = 1520.0;
  double yMin_ = 0.0;
  double zFront_ = -2.34;
  double zRear_ = 2.34;

  JBeamChassis jbeam_;

  struct DeformableInternal {
    std::shared_ptr<Mesh> mesh;
    AttrPtr restPos;
    AttrPtr restNor;
    Vector3 restOrigin;
    bool deformed = false;
  };

  std::shared_ptr<Group> internals_;
  std::shared_ptr<Mesh> frontBeamMesh_;
  std::shared_ptr<Mesh> crashBoxLMesh_;
  std::shared_ptr<Mesh> crashBoxRMesh_;
  std::shared_ptr<Mesh> rearBeamMesh_;
  std::shared_ptr<Mesh> radMesh_;
  std::shared_ptr<Mesh> railLMesh_;
  std::shared_ptr<Mesh> railRMesh_;
  DeformableInternal frontBeamDef_;
  DeformableInternal rearBeamDef_;
  DeformableInternal crashBoxLDef_;
  DeformableInternal crashBoxRDef_;
  DeformableInternal railLDef_;
  DeformableInternal railRDef_;
  std::shared_ptr<Group> fanBlade_;
  std::array<std::shared_ptr<Mesh>, 4> armMeshes_{};
  std::array<std::shared_ptr<Mesh>, 4> strutMeshes_{};
  std::array<Vector3, 4> armRestPos_{};
  std::array<Vector3, 4> strutRestPos_{};
  std::shared_ptr<Mesh> crackOverlay_;
  MaterialPtr crackMat_;
  Vector3 crackRestPos_;
  double crackRestRotX_ = -1.01;
  double crackRestH_ = 0.56;

  // Deployed driver steering-wheel SRS airbag mesh (inflates on frontal impacts > 35 km/h)
  std::shared_ptr<Group> airbagGroup_;
  Vector3 airbagRestPos_;
  bool airbagDeployed_ = false;
  /** the room the people sit in is crushed: they are not drawn until the repair (VehicleModel::setCrewCrushed) */
  bool cabinCrushed_ = false;
  double airbagInflate_ = 0.0;
  double airbagAge_ = 0.0;

  std::vector<MeshTrack> tracks_;
  std::vector<RigidPartTrack> rigidParts_;
  std::vector<LocalImpact> impactHistory_;
  std::vector<DebrisPiece> debris_;
  std::vector<Particle> particles_;
  std::vector<PuddleTrack> puddles_;

  std::array<PanelState, static_cast<size_t>(PanelSlot::Count)> panels_{};
  std::array<bool, 4> detachedWheels_{false, false, false, false};
  std::array<bool, 4> lampShatterSpawned_{false, false, false, false};
  bool radiatorBurstSpawned_ = false;
  bool oilBurstSpawned_ = false;
  bool frontTrimSpawned_ = false;
  bool rearTrimSpawned_ = false;

  int lastPaintHex_ = 0xf4f4f0;
  double lastImpactSpeed_ = 0.0;
  Vector3 prevCarPos_;
  Vector3 estCarVel_;
  bool hasPrevCarPos_ = false;

  double steamAccum_ = 0.0;
  double puddleAccum_ = 0.0;
  double rimSparkAccum_ = 0.0;
  double totalDisp_ = 0.0;
  double maxDisp_ = 0.0;
  uint32_t rng_ = 0x51a7c0deu;
};

}  // namespace fs
