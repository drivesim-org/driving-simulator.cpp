// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.0: Unified experimental 3D Blender vehicle & machinery rig overlay (`ExpVehicleRig`).
 *
 * When `settings.experimentalModels` is enabled, any vehicle, trailer, crane, tram, bus,
 * forklift, motorcycle, aircraft, or roadworks machine attaches an `ExpVehicleRig` to its
 * scene root. Until its progressive GLB (`LOD2 -> LOD1 -> LOD0`) finishes streaming, the
 * existing procedural vehicle remains visible so startup is instant and zero functionality
 * is ever lost. Once loaded, the rig hides the procedural exterior while preserving mirrors,
 * physics, cameras, seats, boarding, cargo loading, and live satellite minimap textures.
 */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "engine/engine.h"
#include "engine/gltf.h"
#include "engine/skinning.h"
#include "render/vehiclestream.h"

namespace fs {

namespace expvehicle {
/** Global runtime switch synchronized with `settings.experimentalModels`. */
void setEnabled(bool on);
bool enabled();
}  // namespace expvehicle

struct ExpCranePose {
  double slew = 0;
  double luff = 0;
  double tele = 0;
  double trolley = 0;
  double inner = 0;
  double outer = 0;
  double ext = 0;
  std::array<double, 4> beams{0, 0, 0, 0};
  std::array<double, 4> jacks{0, 0, 0, 0};
  double anemometer = 0;
};

/**
 * 3.1.5: 5-bone articulated tram pose in `holder` space relative to Section B (`holder` pose):
 * `[0]=Section A, [1]=Section B (identity), [2]=Section C, [3]=Joint 1 bisector, [4]=Joint 2 bisector`.
 */
struct TramArticulation {
  bool active = false;
  std::array<Matrix4, 5> holderMats;
  /** Bogie yaw steering angles relative to their host section (rad, + left): NGT6C [A,B,C,0], N8C [1,2,3,4]. */
  std::array<double, 4> bogieSteer{0, 0, 0, 0};
  /** Accumulated wheel rotation angle (rad). */
  double wheelSpin = 0.0;
};

/** Exact local GLB taillight coordinates in `holder` space (scaled and flush with the surface). */
struct LampAnchors {
  bool valid = false;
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

class ExpVehicleRig {
 public:
  const std::shared_ptr<Group> holder = make<Group>();

  ExpVehicleRig();
  ~ExpVehicleRig();
  ExpVehicleRig(const ExpVehicleRig&) = delete;
  ExpVehicleRig& operator=(const ExpVehicleRig&) = delete;

  /**
   * Ensure `assetId` is loaded/upgraded to `wanted` LOD from `VehicleStream`.
   * Returns true if a 3D GLB is active in `holder` (caller may hide its procedural exterior).
   * If `paintColor >= 0`, applies that hex color to recolorable paint materials.
   * If `targetLWH` is non-null (`{length, width, height}`), scales gently if model scale differs > 15%.
   */
  bool sync(const std::string& assetId, ModelLod wanted, int paintColor = -1, const std::array<double, 3>* targetLWH = nullptr);

  /** Hide and detach any loaded GLB (when experimentalModels is toggled off). */
  void clear();

  bool active() const { return loaded_ && holder->visible; }
  ModelLod activeLod() const { return activeLod_; }
  const std::string& assetId() const { return assetId_; }

  /** Update body paint color on cloned Paint material(s). */
  void setPaint(int hex);
  int paintHex() const { return paintHex_; }

  /** Animate road wheels: `steer` (rad, + right), `spin` (rad), `y` (hub height), `restWheelY` (static wheel radius). */
  void setWheels(const std::vector<double>& steer, const std::vector<double>& spin, const std::vector<double>& y = {}, double restWheelY = 0.0);

  /** 3.0.0: Apply live MudRunner cross-axle ladder-frame twist (`twistRad`) & CTIS tire air-down squish (`0..1`). */
  void setOffroadFlex(double twistRad, double tireSquish);

  /** Animate cockpit steering wheel (+ clockwise/right). */
  void setSteeringWheel(double angleRad);

  /** Animate factory steering-column stalks (turn indicator -1/0/+1, wiper level 0..3, low/high beam). */
  void setColumnStalks(int indicator, int wiperLevel, bool lowBeam, bool highBeam, double dt);

  /**
   * Clone the steering wheel as it is shown now – what is visible under the GLB's SteeringWheel_Pivot: the model's own
   * wheel, or the one the tuning kit hung there in its place (the driver's hands left out) – centered in wheel-local
   * space, for the dual driving-school controls.
   */
  ObjectPtr cloneSteeringWheelMesh() const;
  /** Goes up when the wheel shown under SteeringWheel_Pivot was swapped (render/tuningkit.cpp): the instructor's copy is made again. */
  uint64_t steeringWheelRev() const { return steeringWheelRev_; }
  void bumpSteeringWheelRev() { steeringWheelRev_++; }

  /** Update 3D lamp emissives & visible lenses/glows (headlights, tail/brake, reverse, left/right blinkers). */
  void setLamps(bool low, bool high, bool brake, bool reverse, bool left, bool right);

  /** Update German emergency lightbar alternating flashers & roof STOP POLIZEI sign. */
  void setEmergencyFlash(bool on, double time, bool stopSign = false);

  /** Open/close all 6 car openings: {fl, fr, rl, rr, bonnet, boot} in [0..1]. */
  void setCarOpenings(const std::vector<double>& values);

  /** Open/close truck/trailer 270-degree rear doors or drop tailgate in [0..1]. */
  void setRearDoors(double open);

  /** Extend/retract semi-trailer landing legs (0 = up, 1 = down). */
  void setLandingLegs(double down);
  /** 3.0.0: Set trailer tarp mode (0 = Full, 1 = Partial rolled back, 2 = Removed open flatbed). */
  void setTrailerTarp(int mode);
  /** 3.0.0: Toggle driving-school roof sign & DriveSim.org branding independent of paint color. */
  void setShowSchoolBranding(bool show);

  /** Animate bus doors [0..1] and wheelchair ramp [0..1]. */
  void setBusDoors(double open, double ramp = 0.0);

  /** Animate tram sliding/folding doors [0..1] (side: +1 right default, -1 left, 0 both), pantograph [0..1], door phase, and reverse shunting lights. */
  void setTramState(double doorsOpen, double pantoUp, int doorSide = 1, int doorPhase = 0, bool reversing = false);

  /** 3.1.5: Apply live 5-bone articulated section poses, GPU bellows bending, bogie steering, and wheel axle spin. */
  void setTramArticulation(const TramArticulation& art);
  bool tramArticulated() const { return tramArticulated_; }

  /** 3.0.9: Replace static baked GLB tram destination LED textures (`led_front_*`, `led_side_*`, `matrix_front`, `matrix_side`) with live route signage. */
  void setTramDisplay(const TexturePtr& frontTex, const TexturePtr& sideTex = nullptr);

  /** Animate crane joints (mobile, loader, or tower crane). */
  void setCraneState(const std::string& type, const ExpCranePose& p);

  /** Animate forklift duplex mast, tilt, side-shift, and forks. */
  void setForkliftState(double lift, double tilt, double sideShift, double steer, double wheelSpin);

  /** Animate light aircraft propeller, control surfaces, yokes, and landing gear wheels. */
  void setPlaneState(double propAngle, double flapsDeg, double aileron, double elevator, double rudder, double noseSteer = 0.0,
                     const std::array<double, 3>& wheelSpin = {0, 0, 0}, double yokePitch = 0.0, double yokeRoll = 0.0);

  /** 2.7.2: Hide crane superstructure & outriggers on `loader_crane_truck` when used as a pure flatbed delivery truck. */
  void setCraneAttachmentVisible(bool visible);

  /** Map live satellite minimap texture onto the GLB dashboard `NavScreen` / `mfd_screen` mesh (if present). */
  void bindNavScreen(const TexturePtr& liveTex, bool live);

  /** Map live animated instrument cluster (`DashboardPanel`) onto the GLB `gauge_cluster` (if present). */
  void bindCluster(const TexturePtr& clusterTex);

  /** Suppress the flat 2D cluster overlay & baked gauge plane when a 3D GLB instrument cluster is mounted. */
  void setClusterOverlaySuppressed(bool suppressed);
  bool clusterOverlaySuppressed() const { return clusterOverlaySuppressed_; }

  /** Clickable mesh for `ScreenTap` raycasting on the GLB's built-in dashboard display (null if GLB has none). */
  Object3D* navScreenMesh() const { return navOverlayMesh_ ? navOverlayMesh_.get() : nullptr; }

  /** True if the GLB has its own live-bound instrument cluster overlay. */
  bool hasClusterOverlay() const { return clusterOverlayMesh_ != nullptr; }

  /** 2.7.2: Exact local bounds (`{x0,y0,z0,x1,y1,z1}` in `holder` space) of the GLB's left or right side mirror glass, if found. */
  bool mirrorGlassBox(bool left, std::array<double, 6>& out) const;

  /** Exact local bounds (`{x0,y0,z0,x1,y1,z1}` in `holder` space) of the GLB's built-in interior rearview mirror glass, if found. */
  bool insideMirrorGlassBox(std::array<double, 6>& out) const;

  /** 2.7.2: Temporarily hide GLB occluders while a live mirror camera renders (`which`: 0 = inside, -1 = left, +1 = right). */
  void setMirrorRenderHidden(int which, bool hidden);

  /** Bind a live Mirror render-target texture directly onto the GLB's shaped left or right side mirror glass mesh. */
  bool bindLiveSideMirror(bool left, const TexturePtr& tex, bool active);

  /** Bind a live Mirror render-target texture directly onto the GLB's built-in interior rearview mirror glass mesh. */
  bool bindLiveInsideMirror(const TexturePtr& tex, bool active);

  /** Toggle static fallback mirror glass visibility when live mirrors are active without a dedicated GLB mirror glass mesh. */
  void setLiveMirrorsActive(bool active);

  /** Wheel damage: hides a detached wheel and sets camber/toe/vertical offset of bent suspension (corners 0..7: FL,FR,RL,RR,ML,MR,RL2,RR2). */
  void setWheelDamage(int corner, bool detached, double camberRad, double toeRad = 0.0, double offsetY = 0.0);
  bool wheelDetached(int corner) const;
  double wheelCamber(int corner) const;
  double wheelToe(int corner) const;
  double wheelOffsetY(int corner) const;

  /** Individual corner lamp electrical/lens damage (corners: 0=FL, 1=FR, 2=RL, 3=RR). */
  void setCornerLampDamage(int corner, bool killed, double intensityMul = 1.0);
  /** Shift a corner lamp's glow overlay sprites along with deformed JBeam corner node displacement. */
  void setCornerLampOffset(int corner, const Vector3& localDisp);
  bool cornerLampKilled(int corner) const;
  double cornerLampIntensity(int corner) const;

  /** Dangling/sprung panel hinge pose override (preserved across `setCarOpenings` calls until cleared). */
  void setPanelHingeOffset(const std::string& part, double pitchRad, double yawRad, double rollRad,
                           const Vector3& posDelta = Vector3());
  void clearPanelHingeOffsets();

  /** Side mirror damage: dangling on wiring harness or completely detached (`left`: true=FL, false=FR). */
  void setMirrorDamage(bool left, bool dangling, bool detached, double swayRad = 0.0);

  /** Hide or restore a detached GLB body panel (`hood`, `doorFL`/`doorL`, `doorFR`/`doorR`, `doorRL`, `doorRR`, `trunk`). */
  void setPartDetached(const std::string& part, bool detached);
  /** Clone real GLB body-panel geometry (centered in local space) for flying debris. */
  ObjectPtr cloneDetachedPart(const std::string& part) const;
  /** Reset all visual wheel damage, corner lamp kills, dangling hinges, mirrors, and detached panel states. */
  void clearDamage();

  /** Exact local coordinates of the GLB steering-wheel center and radius in `holder` space. */
  bool steeringWheelLocal(Vector3& outCenter, double& outRadius) const;
  /** GLB steering-column tilt around the X axis (rad). */
  double steeringWheelTilt() const { return hasSteeringWheel_ ? swTilt_ : -0.36; }
  /** Exact local bounds (min/max) of the GLB model in `holder` space (without ride-height offset). */
  bool localBounds(Vector3& outMin, Vector3& outMax) const;
  /** Exact local hub coordinates and radius of a GLB wheel (corners 0..7) in `holder` space. */
  bool wheelLocalPos(int corner, Vector3& outPos, double& outRadius) const;
  /** Hide stock GLB wheels (e.g. when fitting 18" sport rims in TuningKitRig). */
  void setHideWheels(bool hide);
  /** Offset body vertically (e.g. coilover lowering) while keeping wheel contact with the road. */
  void setBodyRideOffset(double dy);
  double bodyRideOffset() const { return bodyRideOffsetY_; }

  /** 2.7.2: Top surface Y of the GLB's interior dashboard (in `holder` space), or 0 if not detected. */
  double dashTopY() const { return hasDashTop_ ? dashTopY_ : 0.0; }

  /** 2.7.2: Monotonic revision incremented whenever a GLB mesh/LOD is newly loaded or cleared. */
  uint64_t buildId() const { return buildId_; }

  /** Apply cockpit see-through opacity (0.2..1.0) to non-instrument interior/body materials. */
  void setOpacity(double opacity);

  /** Lookup an arbitrary named node in the instantiated GLB (for tests & specialized hooks). */
  std::shared_ptr<Group> node(const std::string& name) const;

  /**
   * The trunk lid's / tailgate's pivot and its closed pose (null when the model has none): for parts that sit on the
   * lid (a rear spoiler, the rear badge) and must swing open with it.
   */
  std::shared_ptr<Group> trunkPivot(Vector3* closedPos = nullptr, Quaternion* closedQuat = nullptr) const {
    if (closedPos) closedPos->copy(trunk_.basePos);
    if (closedQuat) closedQuat->copy(trunk_.baseQuat);
    return trunk_.g;
  }

  /** Exact local GLB taillight anchors in `holder` space. */
  const LampAnchors& rearLampAnchors() const { return rearAnchors_; }

  /** Look up an active `ExpVehicleRig` by its `holder` group. */
  static const ExpVehicleRig* findByHolder(const Object3D* holder);

 private:
  void bindPivots();
  /** 3.1.5: Convert multi-section tram bodies & bellows into GPU SkinnedMeshes and reparent section subtrees. */
  void setupTramArticulation();
  /**
   * A roundel on the grille far cruder than the one on the boot lid (the Passat's: an eight-cornered blob with blocky
   * letters, where the lid has a round ring and a proper monogram) is replaced by a copy of the lid's, fitted to the
   * grille's place, size and slope.
   */
  void refineFrontEmblem();
  void applyPaint();
  void applyTramDisplay();
  void applyPersistentOverrides();
  void applyWheelSlot(int slot);
  void applyLampsInternal();
  void applyPanelPivotPose(int slot, double openVal);
  std::shared_ptr<Group> resolvePartPivot(const std::string& part) const;
  int resolvePanelSlot(const std::string& part) const;

  std::string assetId_;
  ModelLod activeLod_ = ModelLod::Far;
  bool loaded_ = false;
  uint64_t seenVer_ = 0;
  int paintHex_ = -1;
  bool hasNavBound_ = false;
  bool hasClusterBound_ = false;
  double rootScale_ = 1.0;
  double rootOffsetY_ = 0.0;
  double bodyRideOffsetY_ = 0.0;
  uint64_t buildId_ = 0;
  uint64_t steeringWheelRev_ = 0;
  std::array<double, 6> localBox_{0, 0, 0, 0, 0, 0};
  std::array<double, 6> bodyBox_{0, 0, 0, 0, 0, 0};
  bool hasBodyBox_ = false;
  bool hasMirrorL_ = false;
  bool hasMirrorR_ = false;
  bool hasMirrorIn_ = false;
  std::array<double, 6> mirrorBoxL_{0, 0, 0, 0, 0, 0};
  std::array<double, 6> mirrorBoxR_{0, 0, 0, 0, 0, 0};
  std::array<double, 6> mirrorBoxIn_{0, 0, 0, 0, 0, 0};
  std::vector<Object3D*> mirrorOcclL_;
  std::vector<Object3D*> mirrorOcclR_;
  std::vector<Object3D*> mirrorStaticParts_;
  Mesh* mirrorGlassL_ = nullptr;
  Mesh* mirrorGlassR_ = nullptr;
  Mesh* mirrorGlassIn_ = nullptr;
  MaterialPtr mirrorOrigMatL_;
  MaterialPtr mirrorOrigMatR_;
  MaterialPtr mirrorOrigMatIn_;
  MaterialPtr mirrorLiveMatL_;
  MaterialPtr mirrorLiveMatR_;
  MaterialPtr mirrorLiveMatIn_;
  Matrix4 mirrorRestRelL_;
  Matrix4 mirrorRestRelR_;
  Matrix4 mirrorRestRelIn_;
  bool mirrorUvBuiltL_ = false;
  bool mirrorUvBuiltR_ = false;
  bool mirrorUvBuiltIn_ = false;
  bool mirrorLiveBoundL_ = false;
  bool mirrorLiveBoundR_ = false;
  bool mirrorLiveBoundIn_ = false;
  bool liveMirrorsActive_ = false;
  bool hasDashTop_ = false;
  double dashTopY_ = 0.0;
  bool hasSteeringWheel_ = false;
  Vector3 swCenterRoot_;
  double swRadiusRoot_ = 0.175;
  double swTilt_ = -0.36;
  bool hideWheels_ = false;
  std::array<bool, 8> wheelDetached_{false, false, false, false, false, false, false, false};
  std::array<double, 8> wheelCamber_{0, 0, 0, 0, 0, 0, 0, 0};
  std::array<double, 8> wheelToe_{0, 0, 0, 0, 0, 0, 0, 0};
  std::array<double, 8> wheelOffsetY_{0, 0, 0, 0, 0, 0, 0, 0};
  std::array<double, 8> wheelSteerAngle_{0, 0, 0, 0, 0, 0, 0, 0};
  std::array<double, 8> wheelSpinAngle_{0, 0, 0, 0, 0, 0, 0, 0};
  std::array<double, 8> wheelSuspDelta_{0, 0, 0, 0, 0, 0, 0, 0};
  std::array<bool, 8> hasWheelRest_{false, false, false, false, false, false, false, false};
  std::array<Vector3, 8> wheelRestLocal_{};
  std::array<double, 8> wheelRadiusLocal_{0.32, 0.32, 0.32, 0.32, 0.32, 0.32, 0.32, 0.32};
  std::unordered_set<std::string> detachedParts_;

  // Per-corner (0=FL, 1=FR, 2=RL, 3=RR) electrical lamp damage & last commanded lamp state
  std::array<bool, 4> lampKilled_{false, false, false, false};
  std::array<double, 4> lampIntensity_{1.0, 1.0, 1.0, 1.0};
  std::array<Vector3, 4> lampDisp_{};
  std::array<std::vector<std::pair<ObjectPtr, Vector3>>, 4> cornerLampRestPos_;
  bool lastLampLow_ = false;
  bool lastLampHigh_ = false;
  bool lastLampBrake_ = false;
  bool lastLampRev_ = false;
  bool lastLampLeft_ = false;
  bool lastLampRight_ = false;

  // Dangling panel hinge overrides (0=doorFL, 1=doorFR, 2=doorRL, 3=doorRR, 4=hood, 5=trunk)
  struct PanelHingeOverride {
    double pitch = 0.0;
    double yaw = 0.0;
    double roll = 0.0;
    Vector3 posDelta;
    bool active = false;
  };
  std::array<PanelHingeOverride, 6> panelHinge_{};
  std::array<double, 6> lastOpeningVal_{0, 0, 0, 0, 0, 0};

  // Side mirror damage pivots (left & right mirror housings/glasses/arms)
  struct MirrorNodeRest {
    Object3D* obj = nullptr;
    Vector3 basePos;
    Quaternion baseQuat;
  };
  std::vector<MirrorNodeRest> mirrorNodesL_;
  std::vector<MirrorNodeRest> mirrorNodesR_;
  std::array<bool, 2> mirrorDangling_{false, false};
  std::array<bool, 2> mirrorDetached_{false, false};
  std::array<double, 2> mirrorSway_{0.0, 0.0};

  gltf::BuiltHierarchy inst_;
  std::vector<MaterialPtr> paintMats_;
  std::vector<MaterialPtr> headMats_;
  std::vector<MaterialPtr> headLMats_;
  std::vector<MaterialPtr> headRMats_;
  std::vector<MaterialPtr> tailMats_;
  std::vector<MaterialPtr> tailLMats_;
  std::vector<MaterialPtr> tailRMats_;
  std::vector<MaterialPtr> tailUpperLMats_;
  std::vector<MaterialPtr> tailLowerLMats_;
  std::vector<MaterialPtr> tailUpperRMats_;
  std::vector<MaterialPtr> tailLowerRMats_;
  std::vector<MaterialPtr> chmslMats_;
  std::vector<MaterialPtr> reverseMats_;
  std::vector<MaterialPtr> blinkLMats_;
  std::vector<MaterialPtr> blinkRMats_;
  std::vector<MaterialPtr> blueLMats_;
  std::vector<MaterialPtr> blueRMats_;
  std::vector<MaterialPtr> tramFrontDispMats_;
  std::vector<MaterialPtr> tramSideDispMats_;
  TexturePtr tramFrontDispTex_;
  TexturePtr tramSideDispTex_;
  bool tramDispApplied_ = false;
  std::vector<std::pair<MaterialPtr, int>> lampOrigColors_;
  std::vector<ObjectPtr> headGlassLObjs_;
  std::vector<ObjectPtr> headGlassRObjs_;
  MaterialPtr navScreenMat_;
  std::shared_ptr<Mesh> navOverlayMesh_;
  std::shared_ptr<Mesh> clusterOverlayMesh_;
  Object3D* navSourceMesh_ = nullptr;
  bool navSourceSingleEnd_ = true;
  Object3D* clusterSourceMesh_ = nullptr;
  bool clusterSourceSingleEnd_ = true;
  bool clusterOverlaySuppressed_ = false;
  std::shared_ptr<Mesh> hazardBtnMesh_;
  MaterialPtr hazardBtnMat_;

  // Flush 3D exterior lamp overlays (visible in daylight & night across LOD0/LOD1/LOD2)
  std::shared_ptr<Group> lampOverlayGroup_;
  std::vector<ObjectPtr> headLObjs_;
  std::vector<ObjectPtr> headRObjs_;
  std::vector<ObjectPtr> blinkLObjs_;
  std::vector<ObjectPtr> blinkRObjs_;
  std::vector<ObjectPtr> blinkFLObjs_;
  std::vector<ObjectPtr> blinkFRObjs_;
  std::vector<ObjectPtr> blinkRLObjs_;
  std::vector<ObjectPtr> blinkRRObjs_;
  std::vector<ObjectPtr> reverseObjs_;
  std::vector<ObjectPtr> revLObjs_;
  std::vector<ObjectPtr> revRObjs_;
  std::vector<ObjectPtr> tailObjs_;
  std::vector<ObjectPtr> tailLObjs_;
  std::vector<ObjectPtr> tailRObjs_;
  std::vector<ObjectPtr> tailLowerLObjs_;
  std::vector<ObjectPtr> tailLowerRObjs_;
  std::vector<ObjectPtr> brakeObjs_;
  std::vector<ObjectPtr> brakeLObjs_;
  std::vector<ObjectPtr> brakeRObjs_;
  std::vector<ObjectPtr> chmslObjs_;
  MaterialPtr tailOverlayMat_;
  MaterialPtr tailHaloMat_;
  MaterialPtr brakeOverlayMat_;
  MaterialPtr brakeHaloMat_;
  LampAnchors rearAnchors_;

  // Cached pivot groups and their rest transforms
  struct Pivot {
    std::shared_ptr<Group> g;
    Vector3 basePos;
    Quaternion baseQuat;
    bool ok() const { return g != nullptr; }
  };
  Pivot grab(const std::string& name) const;
  Pivot grabAny(std::initializer_list<const char*> names) const;

  Pivot doorFL_, doorFR_, doorRL_, doorRR_, hood_, trunk_;
  bool slidingRightDoor_ = false;
  bool hasBrandDecals_ = false;
  bool forceSchoolBranding_ = false;
  std::shared_ptr<Group> brandOverlayGroup_;
  MaterialPtr brandOverlayMat_;
  std::vector<MaterialPtr> brandDecalMats_;
  std::vector<std::pair<MaterialPtr, TexturePtr>> origBrandMaps_;
  std::unordered_set<const Material*> origTransparentMats_;
  std::vector<Object3D*> tarpMeshes_;
  int tarpMode_ = 0;
  Pivot rearDoorL_, rearDoorR_, tailgate_, landingLegs_;
  Pivot steerFL_, steerFR_, steerML_, steerMR_, steerRL_, steerRR_;
  Pivot bikeSteer_, bikeSprocket_, bikeCrank_;
  // 8 wheel slots: 0=FL, 1=FR, 2=RL, 3=RR, 4=ML, 5=MR, 6=RL2, 7=RR2
  std::array<Pivot, 8> hubWheels_;
  std::array<Pivot, 8> spinWheels_;
  Pivot steeringWheel_, navScreen_;
  Pivot stalkTurn_, stalkWiper_, stalkLight_;
  double stalkTurnCur_ = 0.0;
  double stalkWiperCur_ = 0.0;
  double stalkLightCur_ = 0.0;
  Pivot stopSign_;
  std::vector<Pivot> busDoors_;
  Pivot busRamp_;
  struct TramLeaf {
    Pivot p;
    Pivot foldChild;
    int side = 0;   // -1 left, +1 right
    int dir = 0;    // -1 front leaf, +1 rear leaf
    bool fold = false;
  };
  std::vector<TramLeaf> tramLeaves_;
  std::vector<Pivot> tramSteps_;
  bool tramArticulated_ = false;
  SkeletonPtr tramSkel_;
  std::array<std::shared_ptr<Group>, 3> tramSecGroups_;
  std::array<std::shared_ptr<Group>, 2> tramJointGroups_;
  std::array<Pivot, 4> tramBogies_;
  std::vector<Pivot> tramWheelSpins_;
  std::vector<MaterialPtr> tramHeadAMats_;
  std::vector<MaterialPtr> tramHeadBMats_;
  Pivot pantograph_, pantoLower_, pantoUpper_, pantoHead_;
  Pivot turret_, boom_, innerBoom_, outerBoom_, luffCyl_, luffRod_, trolley_, hook_, anemometer_;
  std::vector<Pivot> boomExts_;
  std::vector<Pivot> outriggers_, jacks_;
  Pivot mast_, innerMast_, forks_, sideshift_;
  Pivot propeller_, propCrank_, flapL_, flapR_, aileronL_, aileronR_, elevator_, rudder_;
  Pivot planeNoseSteer_, planeYokeL_, planeYokeR_;
  std::array<Pivot, 3> planeWheelSpins_;
};

}  // namespace fs
