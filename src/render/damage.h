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
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"
#include "physics/pe_glass_fracture.h"
#include "physics/pe_jbeam.h"
#include "physics/vehicle/health.h"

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

/** Inspectable vehicle component focus for the Frame-by-Frame Crash Inspector. */
enum class CrashComponentId : int {
  WholeCar = 0,
  Radiator = 1,
  Engine = 2,
  FrontBumper = 3,
  Hood = 4,
  FrameRails = 5,
  FrontLeftFender = 6,
  FrontRightFender = 7,
  Doors = 8,
  Roof = 9,
  Trunk = 10,
  RearBumper = 11,
  Windscreen = 12,
  SuspensionWheels = 13,
  Airbag = 14,
  Count = 15,
};

/** Compact per-beam structural state captured for frame-by-frame timeline scrubbing. */
struct JBeamBeamState {
  int a = 0;
  int b = 0;
  double curRestLen = 0.5;
  double plasticStrain = 0.0;
  bool buckled = false;
  bool broken = false;
};

/** Complete 44-node, ~141-beam JBeamChassis state snapshot. */
struct JBeamStateSnapshot {
  std::array<JBeamNode, JB_NODE_COUNT> nodes{};
  std::vector<JBeamBeamState> beams;
  JBeamCascade cascade{};
  JBeamChassis::PoleEnvelope pole{};
  double peakHyperLevel = 0.0;
};

/** Snapshot of one panel's lifecycle state. */
struct PanelStateSnapshot {
  PanelStage stage = PanelStage::Intact;
  double damage = 0.0;
  double angle = 0.0;
  double targetAngle = 0.0;
  double twistRoll = 0.0;
  double tornSide = -1.0;
};

/** Snapshot of one widebody fender flare / arch extension (0=FL, 1=FR, 2=RL, 3=RR). */
struct FlareStateSnapshot {
  double damage = 0.0;
  double bend = 0.0;
  bool detached = false;
};

/** Full visual/structural snapshot of VehicleDamageRig at a single instant. */
struct DamageRigSnapshot {
  JBeamStateSnapshot jbeam;
  std::array<PanelStateSnapshot, static_cast<size_t>(PanelSlot::Count)> panels{};
  std::array<FlareStateSnapshot, 4> flares{};
  std::array<bool, 4> detachedWheels{false, false, false, false};
  bool airbagDeployed = false;
  double airbagInflate = 0.0;
  double airbagAge = 0.0;
  bool cabinCrushed = false;
  bool radiatorBurstSpawned = false;
  bool oilBurstSpawned = false;
  double lastImpactSpeed = 0.0;
  double windscreenCrack = 0.0;
  double totalVertexDisp = 0.0;
  double maxVertexDisp = 0.0;
  double length = 4.68;
  double width = 1.76;
  double height = 1.46;
  double yMin = 0.0;
  double zFront = -2.34;
  double zRear = 2.34;
  bool hasGlbEngine = false;
  double fanAngle = 0.0;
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
  void syncToHealth(VehicleHealth& health) const;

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
  /** Widebody fender flare / arch extension structural damage (0..1) and detachment state for corner 0=FL, 1=FR, 2=RL, 3=RR. */
  double fenderFlareDamage(int corner) const {
    return (corner >= 0 && corner < 4) ? flareStates_[static_cast<size_t>(corner)].damage : 0.0;
  }
  bool fenderFlareDetached(int corner) const {
    return (corner >= 0 && corner < 4) ? flareStates_[static_cast<size_t>(corner)].detached : false;
  }

  // --- Stage 1 Crash Inspector extensions (read-only queries, state snapshot/restore & X-ray highlight) ---

  /** Named sub-mesh lookup (`damage:radiator`, `damage:engineBlock`, `damage:arm_0..3`, `damage:strut_0..3`, etc.). */
  std::shared_ptr<Object3D> internalPart(const std::string& name) const;
  std::vector<std::shared_ptr<Mesh>> highlightedMeshes() const;

  /** Capture the exact current JBeam + panel + airbag/glass structural state for timeline recording. */
  void captureJBeamState(JBeamStateSnapshot& out) const;
  void captureDamageState(DamageRigSnapshot& out) const;

  /** Restore a recorded JBeam/panel state and immediately re-skin all deformed meshes, hinges, internals & wheels. */
  void applyJBeamState(const JBeamStateSnapshot& snap, bool reskinMeshes = true);
  void applyDamageState(const DamageRigSnapshot& snap, bool reskinMeshes = true);

  /**
   * Toggle Crash Inspector visual modes (X-ray ghost shell, damage-tinted component highlight,
   * JBeam stress cage wireframe overlay). Calling with `active = false` restores all normal materials
   * and hides overlay visualizations cleanly without affecting normal driving/crash physics.
   */
  void setInspectorView(bool active, CrashComponentId focus = CrashComponentId::WholeCar, bool xrayShell = false,
                        bool showJBeamCage = false);

  /** Update the focused component's damage tint (0 = intact green, 1 = ruptured red) while the inspector is active. */
  void setInspectorHighlight(double integrity01);

  bool inspectorActive() const { return inspectorActive_; }
  bool inspectorXrayShell() const { return inspectorXrayShell_; }
  bool inspectorJBeamCageVisible() const { return inspectorJBeamCage_ && inspectorJBeamCage_->visible; }
  CrashComponentId inspectorFocus() const { return inspectorFocus_; }
  double inspectorHighlightIntegrity() const { return inspectorIntegrity_; }

  /** Access to read-only named internals & overlay roots for tests/UI inspection. */
  const std::shared_ptr<Group>& internalsGroup() const { return internals_; }
  const std::shared_ptr<LineSegments>& jbeamCageOverlay() const { return inspectorJBeamCage_; }
  const std::shared_ptr<Mesh>& radiatorMesh() const { return radMesh_; }
  const std::shared_ptr<Mesh>& engineBlockMesh() const { return engineMesh_; }

  // --- 3.2.0 (PE 0.3.0): Unified 3-Regime Automotive Glass Fracture (LaminatedPVB + TemperedESG) ---
  const pe::physics::VehicleGlassRig& glassRig() const { return glassRig_; }
  pe::physics::VehicleGlassSummary glassSummary() const { return glassRig_.summary(); }
  /** Dynamic 512x256 linear RGBA8 windshield fracture map (R=crack, G=nx, B=ny, A=PVB hole mask) for cockpit WindscreenView. */
  TexturePtr windscreenCrackDataTex() const { return dynamicCrackMapTex_; }
  /** Dynamic 512x256 sRGB RGBA8 visual windshield spiderweb texture mounted on exterior `damage:windscreenCrack`. */
  TexturePtr windscreenCrackVisualTex() const { return dynamicCrackTex_; }
  double windscreenCrackIntensity() const {
    return glassRig_.pane(pe::physics::VehiclePaneId::Windshield).crackIntensity01();
  }
  double windscreenObscuration01() const {
    return glassRig_.pane(pe::physics::VehiclePaneId::Windshield).driverViewObscuration01();
  }
  /** Drain glass fracture audio events emitted since the last call (consumed by Soundscape300). */
  std::vector<pe::physics::GlassAudioEvent> consumeGlassAudio();
  /** Count of dedicated GLB window panes / procedural glass tracks currently hiding shattered TemperedESG openings. */
  size_t shatteredWindowHiddenCount() const;
  /** Number of active tumbling TemperedESG / laminated micro-spall cubes rendered in `esgCubesMesh_`. */
  int activeEsgCubeCount() const;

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
    std::vector<int8_t> glassPaneTag;  // -1 = non-ESG / windshield, 1..5 = VehiclePaneId (RearWindow..DoorRR)
    bool isGlassMesh = false;        // true: glazed window mesh participating in TemperedESG open-hole shatter
    bool isDecal = false;            // true: lettering / branding decal / procedural number plate riding on a host panel
    double skinScale = 1.0;          // 1.0 sheet metal/trim/doors, 0.16 solid engine core
    bool rigidEngineCore = false;    // true: rigidly translates with JB_F_ENG_C so engine stays crisp & never pokes out front!
    bool isHood = false;             // true: hinge-pinned curved transverse V-tent buckling (never stabs windshield!)
    bool isHoodInner = false;        // true: recessed -10 mm beneath outer hood skin
    bool isDoorInner = false;        // true: recessed inward on deformation so beams/channels never poke through doors
    bool isTuning = false;           // true: tuning kit part (re-captured when the kit rebuilds)
    bool isFenderFlare = false;      // true: widebody overfender flare / arch extension
    int flareCorner = -1;            // 0=FL, 1=FR, 2=RL, 3=RR (valid when isFenderFlare)
    double flareMinAbsX = 0.0;       // inner edge |x| of flare (tucked into wing)
    double flareMaxAbsX = 1.0;       // outer lip |x| of flare
    bool isWindscreen = false;       // true: conformal laminated windscreen shatter overlay (skinned to cowl/A-pillars)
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

  /** Per-corner widebody fender flare / arch extension state (0=FL, 1=FR, 2=RL, 3=RR). */
  struct FlareState {
    double damage = 0.0;
    double bend = 0.0;
    bool detached = false;
    bool debrisSpawned = false;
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
  void spawnFenderFlareDebris(int corner, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnSparks(const Vector3& worldPt, const Vector3& worldNormal, int count);
  void spawnGlassShards(const Vector3& worldPt, const Vector3& carVel, int count);
  void spawnFluidSplash(const Vector3& worldPt, int colorHex, int count);
  void spawnFluidPuddle(const Vector3& worldPt, int colorHex, double radius, double groundY);

  // --- 3.2.0 (PE 0.3.0): Unified 6-pane glass helpers ---
  void initDynamicGlassTextures();
  void clearDynamicWindscreenTextures();
  void uploadDynamicWindscreenTextures();
  void syncEsgGlassAndCubes(const Vector3& carPos, const Quaternion& carQuat);
  void restoreShatteredGlassVisuals();

  // --- Stage 1 Crash Inspector helpers ---
  void restoreInspectorMaterials();
  void resetMeshBuffersForScrub();
  void buildJBeamCageOverlay();
  void updateJBeamCageOverlay();
  void applyInspectorMaterials();
  void updateInspectorHighlightBox();
  bool isInspectorHighlightMesh(const std::shared_ptr<Object3D>& obj) const;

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
  std::shared_ptr<Mesh> engineMesh_;
  std::shared_ptr<Mesh> valveCoverMesh_;
  std::shared_ptr<Mesh> batteryMesh_;
  std::shared_ptr<Mesh> coolantTankMesh_;
  std::shared_ptr<Mesh> washerTankMesh_;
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
  double crackRestRotX_ = 0.72;
  double crackRestH_ = 0.56;
  /** true when `crackOverlay_` is the 3D conformal windscreen mesh skinned via `tracks_`. */
  bool crackConformal_ = false;
  /** Name (`tuning:kit:<rev>`) of the tuning kit root last captured, to re-bind after rebuild(). */
  std::string lastTuningRootName_;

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
  std::array<FlareState, 4> flareStates_{};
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

  // Crash Inspector visual state (inactive during normal driving/crash -> zero overhead).
  bool inspectorActive_ = false;
  bool inspectorXrayShell_ = false;
  CrashComponentId inspectorFocus_ = CrashComponentId::WholeCar;
  double inspectorIntegrity_ = 1.0;
  std::shared_ptr<LineSegments> inspectorJBeamCage_;
  MaterialPtr inspectorCageMat_;
  std::shared_ptr<LineSegments> inspectorHighlightBox_;
  MaterialPtr inspectorHighlightBoxMat_;
  struct InspectorMatSwap {
    std::weak_ptr<Mesh> mesh;
    MaterialPtr origMat;
    std::vector<MaterialPtr> origMats;
  };
  std::vector<InspectorMatSwap> inspectorMatSwaps_;
  struct InspectorHighlightMat {
    MaterialPtr mat;
    Color origColor{1, 1, 1};
    Color origEmissive{0, 0, 0};
    double origEmissiveIntensity = 1.0;
  };
  std::vector<InspectorHighlightMat> inspectorHighlightMats_;
  bool inspectorMatsApplied_ = false;
  bool inspectorXrayApplied_ = false;
  double lastWindscreenCrack_ = 0.0;

  // --- 3.2.0 (PE 0.3.0): Unified 6-pane automotive glazing state ---
  pe::physics::VehicleGlassRig glassRig_;
  TexturePtr dynamicCrackTex_;     // 512x256 sRGB RGBA8 visual spiderweb map for exterior `damage:windscreenCrack`
  TexturePtr dynamicCrackMapTex_;  // 512x256 linear RGBA8 raw PE fracture map for cockpit `WindscreenView`
  GeometryPtr esgCubeGeo_;
  MaterialPtr esgCubeMat_;
  std::shared_ptr<InstancedMesh> esgCubesMesh_;
  int esgCubesShown_ = 0;
  std::vector<pe::physics::GlassAudioEvent> pendingGlassAudio_;
  struct GlbWindowPane {
    std::weak_ptr<Mesh> mesh;
    pe::physics::VehiclePaneId pane = pe::physics::VehiclePaneId::RearWindow;
    bool hiddenByShatter = false;
  };
  std::vector<GlbWindowPane> glbWindowPanes_;
  std::array<bool, static_cast<size_t>(pe::physics::VehiclePaneId::Count)> paneShatterApplied_{};
  bool windscreenPvbDirty_ = false;
};

}  // namespace fs
