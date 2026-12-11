// SPDX-License-Identifier: AGPL-3.0-only
#include "render/cabincrew.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "engine/geometries.h"
#include "platform/canvas.h"

namespace fs {

namespace {

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }
double smooth01(double t) {
  t = clamp01(t);
  return t * t * (3.0 - 2.0 * t);
}

TexturePtr checklistTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  Canvas cv(256, 320);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#f6f4ec");
  g.fillRect(0, 0, 256, 320);
  g.fillStyle("#1c3c6b");
  g.fillRect(0, 0, 256, 34);
  g.fillStyle("#ffffff");
  g.font("700 18px system-ui, sans-serif");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillText("PRÜFPROTOKOLL", 128, 18);
  g.strokeStyle("#333b44");
  g.lineWidth(2);
  for (int i = 0; i < 8; i++) {
    const double y = 58 + i * 30;
    g.strokeRect(20, y - 8, 16, 16);
    g.fillStyle("#2a323c");
    g.fillRect(46, y - 3, 175 - (i % 3) * 24, 6);
    if (i < 3) {
      g.strokeStyle("#1d7a3a");
      g.beginPath();
      g.moveTo(22, y);
      g.lineTo(27, y + 6);
      g.lineTo(35, y - 6);
      g.stroke();
      g.strokeStyle("#333b44");
    }
  }
  tex = canvasTexture(cv);
  tex->srgb = true;
  return tex;
}

}  // namespace

CabinLayout cabinLayoutFor(const std::string& modelKind, const Vector3& driverEye, bool isCar) {
  CabinLayout L;
  // Derive seat cushion directly below the vehicle's actual driverEye so it fits EVERY cab (car, van, truck, bus, crane, tram, plane)!
  const double ex = driverEye.x;
  const double ey = driverEye.y;
  const double ez = driverEye.z;
  L.driverSeat.set(ex, ey - 0.62, ez + 0.08);
  L.wheelHub.set(ex, ey - 0.25, ez - 0.42);
  L.wheelRadius = isCar ? 0.175 : (modelKind == "bus" || modelKind == "truck" || modelKind == "semi" || modelKind == "truckHeavy" || modelKind == "lightTruck" ? 0.23 : 0.19);
  L.wheelTilt = isCar ? -0.42 : (modelKind == "bus" || modelKind == "truck" || modelKind == "semi" ? -0.78 : -0.48);
  L.shifter.set(ex + (isCar ? 0.36 : 0.32), ey - 0.50, ez - 0.24);
  L.pedals.set(ex, ey - 0.80, ez - 0.72);
  L.hasDualControls = isCar;
  L.passengerSeat.set(-ex, ey - 0.62, ez + 0.08);
  L.examinerSeat.set(-ex * 0.94, ey - 0.60, ez + 0.88);
  L.dualWheelHub.set(-ex, ey - 0.25, ez - 0.42);
  L.dualPedals.set(-ex, ey - 0.80, ez - 0.72);
  if (modelKind == "tram") {
    L.isTram = true;
    L.hasDualControls = false;
    L.shifter.set(ex - 0.32, ey - 0.34, ez - 0.36);  // left-hand traction/brake controller lever
  } else if (modelKind == "plane") {
    L.isPlane = true;
    L.hasDualControls = false;
    L.wheelRadius = 0.16;
    L.wheelTilt = 0.0;
    L.shifter.set(0.0, ey - 0.34, ez - 0.42);        // central throttle quadrant
  }
  return L;
}

CabinCrew::CabinCrew(const CabinLayout& layout) : layout_(layout) {
  root->name = "cabin:crew";
  buildDualControls();
  // Driver: casual slate-navy hoodie/jacket, dark jeans, brown hair; head hides in cockpit first-person (<0.42m from camera)
  driver_ = buildFigure(0x2d435a, 0x262c36, 0x3b2a1e, 0xe8bfa0, true, false);
  driver_.group->name = "crew:driver";
  root->add(driver_.group);
  // Driving instructor (front right seat): dark charcoal blazer, khaki/navy trousers, salt-pepper hair
  instructor_ = buildFigure(0x28303a, 0x3a3b3e, 0x5c5852, 0xe4b898, false, false);
  instructor_.group->name = "crew:instructor";
  root->add(instructor_.group);
  // Driving examiner (rear right seat during exams): formal grey-olive jacket + clipboard & pen
  examiner_ = buildFigure(0x464e56, 0x24282e, 0x7a7670, 0xe6bca0, false, true);
  examiner_.group->name = "crew:examiner";
  root->add(examiner_.group);
  setLayout(layout);
}

CabinCrew::~CabinCrew() = default;

void CabinCrew::buildDualControls() {
  dualGroup_ = make<Group>();
  dualGroup_->name = "fahrschule:dualControls";
  MaterialPtr leather = phong({.color = Color(0x1f2226), .specular = Color(0x2a2e33), .shininess = 24});
  MaterialPtr chrome = phong({.color = Color(0xc8cfd6), .specular = Color(0xffffff), .shininess = 70});
  MaterialPtr pedalPad = lambert({.color = Color(0x1b1d20)});
  MaterialPtr accent = lambert({.color = Color(0x2b6cb0)});

  // Passenger-side second steering wheel (Fahrschule Doppelbedienung)
  auto col = make<Group>();
  col->name = "dual:column";
  dualWheel_ = make<Group>();
  dualWheel_->name = "dual:wheel";
  const double R = std::max(0.14, layout_.wheelRadius * 0.94);
  dualWheel_->add(make<Mesh>(torusGeometry(R, 0.014, 8, 28), leather));
  dualWheel_->add(make<Mesh>(cylinderGeometry(0.048, 0.052, 0.035, 14)->rotateX(PI / 2).shared_from_this(), leather));
  for (const double ang : {0.0, PI, -PI * 0.5}) {
    auto sp = make<Mesh>(boxGeometry(R * 0.88, 0.024, 0.014), leather);
    sp->position.set(std::cos(ang) * R * 0.44, std::sin(ang) * R * 0.44, -0.008);
    sp->rotation.z = ang;
    dualWheel_->add(sp);
  }
  // Top-centre blue driving-school marker on dual wheel
  auto mark = make<Mesh>(boxGeometry(0.022, 0.032, 0.034), accent);
  mark->position.set(0, R, 0);
  dualWheel_->add(mark);
  col->add(dualWheel_);
  // Column tube + transverse mechanical linkage shaft connecting driver & instructor columns under dash
  auto shaft = make<Mesh>(cylinderGeometry(0.022, 0.028, 0.34, 10)->rotateX(PI / 2).shared_from_this(), leather);
  shaft->position.set(0, 0, -0.18);
  col->add(shaft);
  col->position.copy(layout_.dualWheelHub);
  col->rotation.x = layout_.wheelTilt;
  dualGroup_->add(col);

  // Transverse chrome link rod under dashboard between driver & passenger columns
  const double spanX = std::abs(layout_.dualWheelHub.x - layout_.wheelHub.x);
  auto linkRod = make<Mesh>(cylinderGeometry(0.011, 0.011, std::max(0.4, spanX), 8)->rotateZ(PI / 2).shared_from_this(), chrome);
  linkRod->position.set(0.5 * (layout_.wheelHub.x + layout_.dualWheelHub.x), layout_.dualWheelHub.y - 0.16, layout_.dualWheelHub.z - 0.26);
  dualGroup_->add(linkRod);

  // Passenger-side dual pedal assembly (clutch, brake, accelerator + transverse steel crossbar)
  auto makePedal = [&](double dx, int padHex, double w, double h) {
    auto piv = make<Group>();
    piv->position.set(layout_.dualPedals.x + dx, layout_.dualPedals.y + 0.14, layout_.dualPedals.z);
    auto arm = make<Mesh>(cylinderGeometry(0.008, 0.008, 0.16, 8), chrome);
    arm->position.set(0, -0.08, 0.02);
    arm->rotation.x = 0.25;
    auto pad = make<Mesh>(boxGeometry(w, h, 0.016), padHex == 0 ? pedalPad : lambert({.color = Color(padHex)}));
    pad->position.set(0, -0.15, 0.045);
    pad->rotation.x = -0.35;
    piv->add(arm, pad);
    dualGroup_->add(piv);
    return piv;
  };
  dualPedalClutch_ = makePedal(-0.085, 0, 0.055, 0.068);
  dualPedalBrake_ = makePedal(0.0, 0x9e2520, 0.068, 0.068);   // red-accent instructor brake pedal
  dualPedalGas_ = makePedal(0.085, 0, 0.044, 0.095);

  // Transverse dual-pedal pushrod across footwell firewall
  auto pedalBar = make<Mesh>(cylinderGeometry(0.010, 0.010, std::max(0.45, spanX), 8)->rotateZ(PI / 2).shared_from_this(), chrome);
  pedalBar->position.set(0.5 * (layout_.pedals.x + layout_.dualPedals.x), layout_.dualPedals.y + 0.12, layout_.dualPedals.z - 0.02);
  dualGroup_->add(pedalBar);

  // Extra instructor interior mirror mounted right of the main rearview mirror
  auto iMirror = make<Group>();
  iMirror->position.set(0.18, layout_.driverSeat.y + 0.72, layout_.wheelHub.z - 0.04);
  iMirror->add(make<Mesh>(boxGeometry(0.17, 0.052, 0.022), leather));
  auto glass = make<Mesh>(planeGeometry(0.155, 0.042), phong({.color = Color(0x8fa4b8), .specular = Color(0xffffff), .shininess = 90}));
  glass->position.set(0, 0, 0.012);
  iMirror->add(glass);
  dualGroup_->add(iMirror);

  dualGroup_->visible = false;
  root->add(dualGroup_);
}

CabinCrew::Figure CabinCrew::buildFigure(int jacketHex, int trouserHex, int hairHex, int skinHex, bool hideHeadNearCamera, bool withClipboard) {
  Figure f;
  f.group = make<Group>();
  MaterialPtr jacket = lambert({.color = Color(jacketHex)});
  MaterialPtr shirt = lambert({.color = Color(0xdce2e8)});
  MaterialPtr trouser = lambert({.color = Color(trouserHex)});
  MaterialPtr shoe = lambert({.color = Color(0x1f2226)});
  MaterialPtr skin = lambert({.color = Color(skinHex)});
  MaterialPtr hair = lambert({.color = Color(hairHex)});
  MaterialPtr beltMat = lambert({.color = Color(0x191b1e)});

  // Separate head materials when hideHeadNearCamera is true so cockpit camera hides ONLY the driver's head, keeping hands/arms/legs visible!
  MaterialPtr headSkin = hideHeadNearCamera ? lambert({.color = Color(skinHex)}) : skin;
  MaterialPtr headHair = hideHeadNearCamera ? lambert({.color = Color(hairHex)}) : hair;

  // Pelvis / seated hips
  auto pelvis = make<Mesh>(boxGeometry(0.32, 0.14, 0.24), trouser);
  pelvis->position.set(0, 0.07, 0);
  f.group->add(pelvis);

  // Torso (slightly reclined against seat backrest)
  f.torso = make<Group>();
  f.torso->position.set(0, 0.14, 0.02);
  f.torso->rotation.x = 0.16;  // gentle backrest recline
  auto chest = make<Mesh>(boxGeometry(0.35, 0.44, 0.20), jacket);
  chest->position.set(0, 0.22, 0);
  f.torso->add(chest);
  auto collar = make<Mesh>(cylinderGeometry(0.068, 0.082, 0.07, 10), shirt);
  collar->position.set(0, 0.44, -0.01);
  f.torso->add(collar);
  // Diagonal 3D seatbelt webbing strap across torso
  f.beltStrap = make<Mesh>(boxGeometry(0.048, 0.46, 0.012), beltMat);
  f.beltStrap->position.set(0, 0.23, -0.108);
  f.beltStrap->rotation.z = 0.62;
  f.beltStrap->visible = false;
  f.torso->add(f.beltStrap);

  // Head + neck + hair
  f.head = make<Group>();
  f.head->position.set(0, 0.47, -0.01);
  auto neck = make<Mesh>(cylinderGeometry(0.046, 0.052, 0.08, 10), headSkin);
  neck->position.set(0, 0.04, 0);
  auto skull = make<Mesh>(sphereGeometry(0.096, 12, 10), headSkin);
  skull->scale.set(0.92, 1.08, 1.0);
  skull->position.set(0, 0.14, -0.01);
  auto hairCap = make<Mesh>(sphereGeometry(0.100, 12, 8), headHair);
  hairCap->scale.set(0.96, 0.85, 1.02);
  hairCap->position.set(0, 0.175, 0.008);
  f.head->add(neck, skull, hairCap);
  (void)hideHeadNearCamera;
  f.torso->add(f.head);

  // Articulated 2-bone arms (shoulder -> upperArm -> elbow -> forearm -> hand)
  auto makeArm = [&](double sideSign) -> ArmRig {
    ArmRig a;
    a.shoulderOffset.set(sideSign * 0.20, 0.39, -0.01);
    a.upperLen = 0.28;
    a.lowerLen = 0.26;
    a.shoulder = make<Group>();
    a.shoulder->position.copy(a.shoulderOffset);
    auto upper = make<Mesh>(cylinderGeometry(0.042, 0.036, a.upperLen, 8), jacket);
    upper->position.set(0, -a.upperLen * 0.5, 0);
    a.shoulder->add(upper);
    a.elbow = make<Group>();
    a.elbow->position.set(0, -a.upperLen, 0);
    auto fore = make<Mesh>(cylinderGeometry(0.035, 0.028, a.lowerLen, 8), jacket);
    fore->position.set(0, -a.lowerLen * 0.5, 0);
    a.elbow->add(fore);
    a.hand = make<Group>();
    a.hand->position.set(0, -a.lowerLen, 0);
    auto palm = make<Mesh>(boxGeometry(0.064, 0.082, 0.032), skin);
    palm->position.set(0, -0.035, 0);
    a.hand->add(palm);
    a.elbow->add(a.hand);
    a.shoulder->add(a.elbow);
    f.torso->add(a.shoulder);
    return a;
  };
  f.armL = makeArm(-1.0);
  f.armR = makeArm(1.0);
  f.group->add(f.torso);

  // Articulated legs (seated hip -> thigh -> knee -> shin -> shoe)
  auto makeLeg = [&](double sideSign) -> LegRig {
    LegRig l;
    l.hipOffset.set(sideSign * 0.105, 0.07, -0.06);
    l.hip = make<Group>();
    l.hip->position.copy(l.hipOffset);
    auto thigh = make<Mesh>(cylinderGeometry(0.064, 0.052, 0.40, 8)->rotateX(PI / 2).shared_from_this(), trouser);
    thigh->position.set(0, 0, -0.20);
    l.hip->add(thigh);
    l.knee = make<Group>();
    l.knee->position.set(0, 0, -0.40);
    auto shin = make<Mesh>(cylinderGeometry(0.048, 0.038, 0.40, 8), trouser);
    shin->position.set(0, -0.20, 0);
    l.knee->add(shin);
    l.foot = make<Group>();
    l.foot->position.set(0, -0.40, 0);
    auto sh = make<Mesh>(boxGeometry(0.088, 0.062, 0.22), shoe);
    sh->position.set(0, -0.02, -0.06);
    l.foot->add(sh);
    l.knee->add(l.foot);
    l.hip->add(l.knee);
    f.group->add(l.hip);
    return l;
  };
  f.legL = makeLeg(-1.0);
  f.legR = makeLeg(1.0);

  // Examiner clipboard & checklist + pen
  if (withClipboard) {
    f.clipboard = make<Group>();
    f.clipboard->name = "examiner:clipboard";
    MaterialPtr boardMat = lambert({.color = Color(0x4a3525)});
    MaterialPtr paperMat = lambert({.color = Color(0xffffff), .map = checklistTexture()});
    MaterialPtr clipMat = phong({.color = Color(0xbec5cc), .specular = Color(0xffffff), .shininess = 60});
    f.clipboard->add(make<Mesh>(boxGeometry(0.22, 0.012, 0.30), boardMat));
    auto sheet = make<Mesh>(planeGeometry(0.20, 0.27), paperMat);
    sheet->position.set(0, 0.008, 0.006);
    sheet->rotation.x = -PI / 2;
    f.clipboard->add(sheet);
    auto clip = make<Mesh>(boxGeometry(0.08, 0.014, 0.028), clipMat);
    clip->position.set(0, 0.012, -0.125);
    f.clipboard->add(clip);
    f.clipboard->position.set(-0.04, 0.24, -0.34);
    f.clipboard->rotation.set(0.45, 0.14, 0.06, Euler::YXZ);
    f.torso->add(f.clipboard);

    f.pen = make<Group>();
    auto penBody = make<Mesh>(cylinderGeometry(0.005, 0.005, 0.14, 6)->rotateX(PI / 2).shared_from_this(), lambert({.color = Color(0x1f4b8f)}));
    f.pen->add(penBody);
    f.pen->position.set(0, -0.04, -0.04);
    f.armR.hand->add(f.pen);
  }
  return f;
}

void CabinCrew::solveArmIK(ArmRig& arm, const Vector3& targetInTorso, const Vector3& poleHint) {
  // Analytical 2-bone arm IK in torso-local frame; upper & lower bones rest along -Y
  const Vector3 d(targetInTorso.x - arm.shoulderOffset.x, targetInTorso.y - arm.shoulderOffset.y, targetInTorso.z - arm.shoulderOffset.z);
  const double L1 = arm.upperLen, L2 = arm.lowerLen;
  const double distRaw = d.length();
  const double dist = std::clamp(distRaw, std::abs(L1 - L2) + 0.015, L1 + L2 - 0.006);
  const Vector3 dir = distRaw > 1e-5 ? Vector3(d.x / distRaw, d.y / distRaw, d.z / distRaw) : Vector3(0, -1, 0);

  // Law of cosines for shoulder angle alpha & elbow bend beta
  const double cosAlpha = std::clamp((L1 * L1 + dist * dist - L2 * L2) / (2.0 * L1 * dist), -1.0, 1.0);
  const double alpha = std::acos(cosAlpha);
  const double cosBeta = std::clamp((L1 * L1 + L2 * L2 - dist * dist) / (2.0 * L1 * L2), -1.0, 1.0);
  const double elbowBend = PI - std::acos(cosBeta);

  // Build bend plane orthogonal to `dir` oriented toward `poleHint`
  Vector3 projPole = poleHint;
  const double dotP = projPole.dot(dir);
  projPole.x -= dir.x * dotP;
  projPole.y -= dir.y * dotP;
  projPole.z -= dir.z * dotP;
  const double pl = projPole.length();
  if (pl > 1e-5) {
    projPole.x /= pl;
    projPole.y /= pl;
    projPole.z /= pl;
  } else {
    projPole.set(0, -1, 0);
  }
  // Upper arm direction (pointing from shoulder to elbow)
  const Vector3 uDir(dir.x * std::cos(alpha) + projPole.x * std::sin(alpha),
                     dir.y * std::cos(alpha) + projPole.y * std::sin(alpha),
                     dir.z * std::cos(alpha) + projPole.z * std::sin(alpha));
  // Lower arm direction (pointing from elbow to hand)
  const Vector3 elbowPos(arm.shoulderOffset.x + uDir.x * L1, arm.shoulderOffset.y + uDir.y * L1, arm.shoulderOffset.z + uDir.z * L1);
  Vector3 lDir(targetInTorso.x - elbowPos.x, targetInTorso.y - elbowPos.y, targetInTorso.z - elbowPos.z);
  const double ll = lDir.length();
  if (ll > 1e-5) {
    lDir.x /= ll;
    lDir.y /= ll;
    lDir.z /= ll;
  } else {
    lDir = uDir;
  }

  // Construct orthonormal basis where local -Y aligns with uDir and local +X is the elbow hinge axis
  Vector3 yAxis(-uDir.x, -uDir.y, -uDir.z);
  Vector3 xAxis = projPole.clone().cross(uDir);
  if (xAxis.lengthSq() < 1e-6) xAxis.set(1, 0, 0);
  else xAxis.normalize();
  Vector3 zAxis = xAxis.clone().cross(yAxis).normalize();

  Matrix4 m;
  auto& e = m.elements;
  e[0] = xAxis.x; e[4] = yAxis.x; e[8] = zAxis.x; e[12] = 0;
  e[1] = xAxis.y; e[5] = yAxis.y; e[9] = zAxis.y; e[13] = 0;
  e[2] = xAxis.z; e[6] = yAxis.z; e[10] = zAxis.z; e[14] = 0;
  e[3] = 0;       e[7] = 0;       e[11] = 0;      e[15] = 1;
  arm.shoulder->quaternion.setFromRotationMatrix(m);

  // Bend elbow around local +X toward target (verify sign via dot with projPole)
  Quaternion qElbow;
  qElbow.setFromAxisAngle(Vector3(1, 0, 0), -elbowBend);
  arm.elbow->quaternion.copy(qElbow);
}

void CabinCrew::updateBeltStrap(Figure& fig, bool buckled, double buckleBlend, double sideSign) {
  if (!fig.beltStrap) return;
  const double b = clamp01(buckleBlend);
  fig.beltStrap->visible = buckled || b > 0.05;
  fig.beltStrap->rotation.z = sideSign * (0.62 * b);
  fig.beltStrap->position.set(sideSign * (1.0 - b) * -0.18, 0.23, -0.108);
  fig.beltStrap->scale.set(1.0, 0.72 + 0.28 * b, 1.0);
}

void CabinCrew::setLayout(const CabinLayout& layout) {
  layout_ = layout;
  driver_.group->position.copy(layout_.driverSeat);
  instructor_.group->position.copy(layout_.passengerSeat);
  examiner_.group->position.copy(layout_.examinerSeat);
  if (dualGroup_) {
    if (!dualGroup_->children.empty()) {
      dualGroup_->children[0]->position.copy(layout_.dualWheelHub);
      dualGroup_->children[0]->rotation.x = layout_.wheelTilt;
    }
  }
}

void CabinCrew::update(const CabinCrewState& s, double dt, double now) {
  if (!init_) {
    init_ = true;
    lastGear_ = s.gear;
    lastSeatbelt_ = s.seatbelt;
    beltTarget_ = s.seatbelt;
    lastFaults_ = s.faultCount;
  }
  const double d = std::clamp(dt, 0.0, 0.1);

  // Trigger shift-hand animation on any gear change
  if (s.gear != lastGear_) {
    lastGear_ = s.gear;
    shiftTimer_ = 0.65;
  }
  if (shiftTimer_ > 0.0) shiftTimer_ = std::max(0.0, shiftTimer_ - d);

  // Trigger seatbelt reach-and-buckle animation on toggle
  if (s.seatbelt != lastSeatbelt_) {
    lastSeatbelt_ = s.seatbelt;
    beltTarget_ = s.seatbelt;
    beltTimer_ = 0.95;
  }
  if (beltTimer_ > 0.0) beltTimer_ = std::max(0.0, beltTimer_ - d);

  // Trigger examiner checklist tick animation on fault or periodically
  if (s.faultCount != lastFaults_) {
    lastFaults_ = s.faultCount;
    writeTimer_ = 1.6;
  }
  if (writeTimer_ > 0.0) writeTimer_ = std::max(0.0, writeTimer_ - d);

  // 1. Driving-school dual controls
  const bool dualOn = layout_.hasDualControls && s.showDualControls;
  if (dualGroup_) {
    dualGroup_->visible = dualOn;
    if (dualOn) {
      if (dualWheel_) dualWheel_->rotation.z = -s.steerWheel;
      if (dualPedalClutch_) {
        dualPedalClutch_->visible = !s.automatic;
        dualPedalClutch_->rotation.x = -s.clutch * 0.36;
      }
      if (dualPedalBrake_) dualPedalBrake_->rotation.x = -s.brake * 0.34;
      if (dualPedalGas_) dualPedalGas_->rotation.x = -s.throttle * 0.38;
    }
  }

  // Helper: convert vehicle-local point into a figure's torso-local space
  const auto toTorso = [](const Figure& fig, const Vector3& vehPt) -> Vector3 {
    const Vector3 rel(vehPt.x - fig.group->position.x, vehPt.y - fig.group->position.y - 0.14, vehPt.z - fig.group->position.z - 0.02);
    // Inverse of torso.rotation.x = 0.16
    const double c = std::cos(-0.16), sn = std::sin(-0.16);
    return Vector3(rel.x, rel.y * c - rel.z * sn, rel.y * sn + rel.z * c);
  };

  // 2. Animated Driver (optional, works for ALL vehicle types)
  const bool drvOn = s.showDriver && s.driverPresent;
  driver_.group->visible = drvOn;
  if (driver_.head) driver_.head->visible = drvOn && !s.hideDriverHead;
  if (drvOn) {
    // Head follows camera look + subtle cornering glance into turn
    const double steerGlance = std::clamp(-s.steerWheel * 0.08, -0.25, 0.25);
    driver_.head->rotation.set(std::clamp(s.lookPitch * 0.5, -0.35, 0.35), std::clamp(s.lookYaw * 0.55 + steerGlance, -0.85, 0.85), 0, Euler::YXZ);

    // Steering wheel rim hand targets (hand-over-hand clamp keeps arms anatomically natural at large lock)
    const double effSteer = std::remainder(s.steerWheel, 2.0 * PI);
    const double gripAngle = std::clamp(effSteer, -1.9, 1.9);
    auto rimPoint = [&](double baseAngle) -> Vector3 {
      const double a = baseAngle - gripAngle;
      const double lx = std::cos(a) * layout_.wheelRadius;
      const double ly = std::sin(a) * layout_.wheelRadius;
      const double c = std::cos(layout_.wheelTilt), sn = std::sin(layout_.wheelTilt);
      return Vector3(layout_.wheelHub.x + lx, layout_.wheelHub.y + ly * c, layout_.wheelHub.z + ly * sn);
    };

    Vector3 targetL = layout_.isTram ? Vector3(layout_.shifter.x, layout_.shifter.y, layout_.shifter.z - s.throttle * 0.08 + s.brake * 0.08)
                                     : rimPoint(PI - 0.12);
    Vector3 targetR = layout_.isTram ? Vector3(layout_.driverSeat.x + 0.20, layout_.driverSeat.y + 0.22, layout_.driverSeat.z - 0.32)
                                     : rimPoint(0.12);

    // Right hand reaches to gear lever during shift (0.65 s smooth arc)
    if (!layout_.isTram && shiftTimer_ > 0.0) {
      const double p = 1.0 - (shiftTimer_ / 0.65);
      const double w = p < 0.35 ? smooth01(p / 0.35) : (p < 0.70 ? 1.0 : 1.0 - smooth01((p - 0.70) / 0.30));
      Vector3 shPos = layout_.shifter;
      // Subtle H-gate knob offset based on gear
      if (s.gear == -1) { shPos.x -= 0.03; shPos.z -= 0.035; }
      else if (s.gear >= 1) {
        shPos.x += ((s.gear - 1) / 2 - 1) * 0.025;
        shPos.z += (s.gear % 2 == 1 ? -0.035 : 0.035);
      }
      targetR.lerp(shPos, w);
    }

    // Seatbelt buckle animation (right hand pulls belt from left shoulder across chest to right hip latch)
    double beltBlend = s.seatbelt ? 1.0 : 0.0;
    if (beltTimer_ > 0.0) {
      const double p = 1.0 - (beltTimer_ / 0.95);
      beltBlend = beltTarget_ ? smooth01(p * 1.15) : (1.0 - smooth01(p * 1.15));
      const Vector3 shoulderAnchor(layout_.driverSeat.x - 0.20, layout_.driverSeat.y + 0.56, layout_.driverSeat.z + 0.04);
      const Vector3 hipBuckle(layout_.driverSeat.x + 0.18, layout_.driverSeat.y + 0.10, layout_.driverSeat.z - 0.04);
      Vector3 beltHand = shoulderAnchor;
      beltHand.lerp(hipBuckle, beltBlend);
      const double w = p < 0.2 ? smooth01(p / 0.2) : (p > 0.8 ? 1.0 - smooth01((p - 0.8) / 0.2) : 1.0);
      targetR.lerp(beltHand, w);
    }
    updateBeltStrap(driver_, s.seatbelt, beltBlend, 1.0);

    solveArmIK(driver_.armL, toTorso(driver_, targetL), Vector3(-0.65, -0.60, 0.35));
    solveArmIK(driver_.armR, toTorso(driver_, targetR), Vector3(0.65, -0.60, 0.35));

    // Leg & foot pedal animations (clutch on left, throttle/brake on right)
    const double cl = s.automatic ? 0.0 : clamp01(s.clutch);
    driver_.legL.hip->rotation.set(0.10 + cl * 0.08, 0.05, 0, Euler::YXZ);
    driver_.legL.knee->rotation.x = 0.28 - cl * 0.14;
    driver_.legL.foot->rotation.x = -0.10 - cl * 0.34;

    const bool braking = s.brake > 0.04;
    const double pedalAmt = braking ? clamp01(s.brake) : clamp01(s.throttle);
    const double lateralFoot = braking ? 0.12 : -0.10;  // pivot right thigh/foot inward to brake or outward to gas
    driver_.legR.hip->rotation.set(0.10 + pedalAmt * 0.06, lateralFoot, 0, Euler::YXZ);
    driver_.legR.knee->rotation.x = 0.26 - pedalAmt * 0.10;
    driver_.legR.foot->rotation.x = -0.12 - pedalAmt * 0.36;
  }

  // 3. Driving Instructor (front right passenger seat)
  const bool instOn = layout_.hasDualControls && s.showInstructor;
  instructor_.group->visible = instOn;
  if (instOn) {
    // Calm road scanning & occasional glance at student driver
    const double scan = std::sin(now * 0.55) * 0.18 + (std::sin(now * 0.17) > 0.72 ? -0.35 : 0.0);
    instructor_.head->rotation.set(-0.04 + std::sin(now * 0.8) * 0.03, scan, 0, Euler::YXZ);
    updateBeltStrap(instructor_, true, 1.0, -1.0);
    // Hands resting ready on lap / hovering near dual wheel when steering sharply
    const double alert = std::clamp(std::abs(s.steerWheel) * 0.35 + s.brake * 0.5, 0.0, 1.0);
    Vector3 iHandL(layout_.passengerSeat.x - 0.14, layout_.passengerSeat.y + 0.18 + alert * 0.12, layout_.passengerSeat.z - 0.26 - alert * 0.14);
    Vector3 iHandR(layout_.passengerSeat.x + 0.15, layout_.passengerSeat.y + 0.18 + alert * 0.12, layout_.passengerSeat.z - 0.26 - alert * 0.14);
    solveArmIK(instructor_.armL, toTorso(instructor_, iHandL), Vector3(-0.6, -0.7, 0.3));
    solveArmIK(instructor_.armR, toTorso(instructor_, iHandR), Vector3(0.6, -0.7, 0.3));
    // Instructor feet shadow dual pedals
    instructor_.legL.hip->rotation.set(0.10, 0.04, 0, Euler::YXZ);
    instructor_.legL.knee->rotation.x = 0.28 - (s.automatic ? 0.0 : s.clutch * 0.10);
    instructor_.legL.foot->rotation.x = -0.12 - (s.automatic ? 0.0 : s.clutch * 0.28);
    instructor_.legR.hip->rotation.set(0.10, s.brake > 0.1 ? 0.10 : -0.06, 0, Euler::YXZ);
    instructor_.legR.knee->rotation.x = 0.26 - s.brake * 0.10;
    instructor_.legR.foot->rotation.x = -0.12 - s.brake * 0.32;
  }

  // 4. Driving Examiner (rear right seat with clipboard & checklist during exams)
  const bool examOn = layout_.hasDualControls && s.showExaminer;
  examiner_.group->visible = examOn;
  if (examOn) {
    const bool writing = writeTimer_ > 0.0 || std::sin(now * 0.28) > 0.78;
    const double headPitch = writing ? -0.34 : -0.02 + std::sin(now * 0.45) * 0.04;
    const double headYaw = writing ? 0.06 : std::sin(now * 0.35) * 0.24 - 0.08;
    examiner_.head->rotation.set(headPitch, headYaw, 0, Euler::YXZ);
    updateBeltStrap(examiner_, true, 1.0, -1.0);
    // Left hand holds clipboard steady; right hand holds pen & checks boxes on the protocol
    Vector3 holdClip(layout_.examinerSeat.x - 0.15, layout_.examinerSeat.y + 0.34, layout_.examinerSeat.z - 0.33);
    const double scribbleX = writing ? std::sin(now * 16.0) * 0.022 : 0.0;
    const double scribbleZ = writing ? std::cos(now * 11.0) * 0.018 : 0.0;
    Vector3 penTip(layout_.examinerSeat.x + (writing ? -0.02 : 0.08) + scribbleX,
                   layout_.examinerSeat.y + (writing ? 0.40 : 0.34),
                   layout_.examinerSeat.z - 0.34 + scribbleZ);
    solveArmIK(examiner_.armL, toTorso(examiner_, holdClip), Vector3(-0.6, -0.7, 0.3));
    solveArmIK(examiner_.armR, toTorso(examiner_, penTip), Vector3(0.6, -0.7, 0.3));
    examiner_.legL.hip->rotation.set(0.08, 0.02, 0, Euler::YXZ);
    examiner_.legL.knee->rotation.x = 0.22;
    examiner_.legR.hip->rotation.set(0.08, -0.02, 0, Euler::YXZ);
    examiner_.legR.knee->rotation.x = 0.22;
  }
}

bool CabinCrew::driverVisible() const { return driver_.group && driver_.group->visible; }
bool CabinCrew::instructorVisible() const { return instructor_.group && instructor_.group->visible; }
bool CabinCrew::examinerVisible() const { return examiner_.group && examiner_.group->visible; }
bool CabinCrew::dualControlsVisible() const { return dualGroup_ && dualGroup_->visible; }

}  // namespace fs
