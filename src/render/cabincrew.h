// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 5): Real driving-school dual controls (passenger steering wheel, dual pedals,
 * instructor mirror), seated driving instructor, rear-seat examiner with checklist clipboard
 * during exams, and optional fully-animated 3D driver (2-bone arm IK for steering wheel,
 * gear-shift reach, seatbelt buckling & 3D belt webbing, foot pedals, head look) across all
 * vehicle types (car, van, truck, semi, bus, minibus, tractor, crane, forklift, tram, plane).
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/gltf.h"

namespace fs {

/** Cabin anchor coordinates (in VehicleModel::root local space: +X right, +Y up, -Z forward). */
struct CabinLayout {
  Vector3 driverSeat{-0.39, 0.56, 0.22};
  Vector3 wheelHub{-0.39, 0.91, -0.27};
  double wheelRadius = 0.175;
  double wheelTilt = -0.42;
  Vector3 shifter{0.0, 0.62, -0.10};
  Vector3 pedals{-0.39, 0.36, -0.58};
  bool hasDualControls = true;
  Vector3 passengerSeat{0.39, 0.56, 0.22};
  Vector3 examinerSeat{0.36, 0.58, 1.02};
  Vector3 dualWheelHub{0.39, 0.91, -0.27};
  Vector3 dualPedals{0.39, 0.36, -0.58};
  bool isTram = false;
  bool isPlane = false;
};

/** Per-frame input state for driving-school dual controls and cabin occupants. */
struct CabinCrewState {
  bool showDriver = true;
  bool driverPresent = true;
  bool hideDriverHead = false;
  bool showDualControls = false;
  bool showInstructor = false;
  bool showExaminer = false;
  bool automatic = false;
  bool seatbelt = false;
  double steerWheel = 0.0;   // rad, + = clockwise / right
  double throttle = 0.0;     // 0..1
  double brake = 0.0;        // 0..1
  double clutch = 0.0;       // 0..1
  int gear = 0;              // -1 = R, 0 = N, 1..6 = forward
  double lookYaw = 0.0;
  double lookPitch = 0.0;
  double speed = 0.0;        // m/s
  int faultCount = 0;
};

/** Default cockpit layout for a given vehicle kind/model (`car`, `truck`, `semi`, `bus`, `minibus`, `tractor`, `tram`, `plane`, `crane`, `forklift`). */
CabinLayout cabinLayoutFor(const std::string& modelKind, const Vector3& driverEye, bool isCar = false);

/** Align cabin layout and dual controls to the exact local steering-wheel coordinates of the GLB (e.g. passat3bg). */
CabinLayout cabinLayoutWithSteering(const CabinLayout& base, const Vector3& wheelHub, double wheelRadius, double wheelTilt);

class CabinCrew {
 public:
  const std::shared_ptr<Group> root = make<Group>();

  explicit CabinCrew(const CabinLayout& layout);
  ~CabinCrew();
  CabinCrew(const CabinCrew&) = delete;
  CabinCrew& operator=(const CabinCrew&) = delete;

  /** Update dual controls and all visible cabin figures (driver, instructor, examiner). */
  void update(const CabinCrewState& s, double dt, double now);

  /** Update layout anchors (e.g., if vehicle eye/wheel position changed). */
  void setLayout(const CabinLayout& layout);
  const CabinLayout& layout() const { return layout_; }

  /** Bind the independent instructor mirror render-target texture (or null when mirrors are disabled). */
  void setInstructorMirrorTexture(const TexturePtr& tex);

  /** Replace the procedural dual steering wheel with a cloned factory GLB steering wheel mesh (or null for fallback). */
  void setDualWheelMesh(ObjectPtr clonedWheel);

  /** Instructor eye position in vehicle coordinates (`passengerSeat + (0, 0.62, 0)`). */
  Vector3 instructorEyeLocal() const { return Vector3(layout_.passengerSeat.x, layout_.passengerSeat.y + 0.62, layout_.passengerSeat.z); }

  /** Canonical windshield-mounted instructor rearview mirror center in car coordinates.
   *  Seated cleanly below-right of the driver's main rearview mirror inside the 16:9 viewport,
   *  with its suction cup flush on the inner windshield glass below the roof header. */
  static Vector3 instructorMirrorPos() { return Vector3(0.20, 1.195, -0.36); }
  static constexpr double instructorMirrorGlassW() { return 0.148; }
  static constexpr double instructorMirrorGlassH() { return 0.044; }

  bool driverVisible() const;
  bool instructorVisible() const;
  bool examinerVisible() const;
  bool dualControlsVisible() const;
  /** True if at least one crew member is rendered as a 3D GLB human. */
  bool using3dHumans() const;

 private:
  struct GlbPivot {
    std::shared_ptr<Group> g;
    Vector3 basePos;
    Quaternion baseQuat;
    bool ok() const { return g != nullptr; }
    void setRot(double rx, double ry, double rz) const {
      if (!g) return;
      Euler e(rx, ry, rz, Euler::YXZ);
      Quaternion dq;
      dq.setFromEuler(e);
      g->quaternion.copy(baseQuat).multiply(dq);
    }
  };
  struct ArmRig {
    std::shared_ptr<Group> shoulder;
    std::shared_ptr<Group> elbow;
    std::shared_ptr<Group> hand;
    Vector3 shoulderOffset;
    Quaternion shoulderBaseQuat;
    Quaternion elbowBaseQuat;
    double upperLen = 0.28;
    double lowerLen = 0.27;
  };
  struct LegRig {
    std::shared_ptr<Group> hip;
    std::shared_ptr<Group> knee;
    std::shared_ptr<Group> foot;
    Vector3 hipOffset;
  };
  struct Figure {
    std::shared_ptr<Group> group;
    std::shared_ptr<Group> procGroup;
    std::shared_ptr<Group> torso;
    std::shared_ptr<Group> head;
    ArmRig armL, armR;
    LegRig legL, legR;
    std::shared_ptr<Mesh> beltStrap;
    std::shared_ptr<Group> clipboard;
    std::shared_ptr<Group> pen;

    // Streamed 3D GLB European human (replaces the procedural fallback right after loading)
    std::string assetId;
    int topHex = 0x2d435a;
    int bottomHex = 0x262c36;
    int hairHex = 0x3b2a1e;
    int skinHex = 0xe8bfa0;
    int shoesHex = 0x1f2226;
    bool withClipboard = false;
    std::shared_ptr<Group> expGroup;
    gltf::BuiltHierarchy expInst;
    uint64_t expSeenVer = 0;
    bool expLoaded = false;
    double expScale = 0.92;
    GlbPivot glbPelvis, glbTorso, glbHead;
    GlbPivot glbUpperArmL, glbUpperArmR, glbForearmL, glbForearmR;
    GlbPivot glbThighL, glbThighR, glbShinL, glbShinR, glbFootL, glbFootR, glbHandR;
    ArmRig glbArmL, glbArmR;
    std::shared_ptr<Mesh> expBeltStrap;
    std::shared_ptr<Group> expClipboard;
    std::shared_ptr<Group> expPen;
    bool driverHandsLoadedL = false;
    bool driverHandsLoadedR = false;
    uint64_t driverHandsSeenVer = 0;
    gltf::BuiltHierarchy driverHandInstL;
    gltf::BuiltHierarchy driverHandInstR;
  };

  void buildDualControls();
  Figure buildFigure(const std::string& assetId, int jacketHex, int trouserHex, int hairHex, int skinHex, bool hideHeadNearCamera, bool withClipboard);
  bool syncExpHuman(Figure& fig);
  void syncDriverAnatomicalHands();
  static std::shared_ptr<Group> makeClipboardMesh();
  static std::shared_ptr<Group> makePenMesh();
  static void solveArmIK(ArmRig& arm, const Vector3& targetInTorso, const Vector3& poleHint, double forearmRollRad = 0.0);
  void updateBeltStrap(const std::shared_ptr<Mesh>& strap, bool buckled, double buckleBlend, double sideSign, double yBase, double zFront);

  CabinLayout layout_;
  // Driving-school dual controls (passenger side)
  std::shared_ptr<Group> dualGroup_;
  std::shared_ptr<Group> dualWheel_;
  std::shared_ptr<Group> dualWheelProc_;
  ObjectPtr dualWheelCustom_;
  std::shared_ptr<Group> dualPedalClutch_;
  std::shared_ptr<Group> dualPedalBrake_;
  std::shared_ptr<Group> dualPedalGas_;
  MaterialPtr instructorMirrorMat_;
  TexturePtr instructorMirrorTex_;

  // Occupants
  Figure driver_;
  Figure instructor_;
  Figure examiner_;

  // Driver animation state
  int lastGear_ = 0;
  double shiftTimer_ = 0.0;
  bool lastSeatbelt_ = false;
  double beltTimer_ = 0.0;
  bool beltTarget_ = false;
  int lastFaults_ = 0;
  double writeTimer_ = 0.0;
  bool init_ = false;
};

}  // namespace fs
