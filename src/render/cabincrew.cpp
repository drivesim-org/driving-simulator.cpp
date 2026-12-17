// SPDX-License-Identifier: AGPL-3.0-only
#include "render/cabincrew.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <sstream>
#include <unordered_map>

#include "core/geom.h"
#include "engine/geometries.h"
#include "platform/canvas.h"
#include "render/expvehicle.h"
#include "render/mirrors.h"
#include "render/vehiclestream.h"

namespace fs {

namespace {

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }
double smooth01(double t) {
  t = clamp01(t);
  return t * t * (3.0 - 2.0 * t);
}

std::string lowerAscii(const std::string& s) {
  std::string out = s;
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool vecClose(const Vector3& a, const Vector3& b) {
  const double dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
  return dx * dx + dy * dy + dz * dz < 1e-8;
}

bool layoutClose(const CabinLayout& a, const CabinLayout& b) {
  return vecClose(a.driverSeat, b.driverSeat) && vecClose(a.wheelHub, b.wheelHub) &&
         std::abs(a.wheelRadius - b.wheelRadius) < 1e-4 && std::abs(a.wheelTilt - b.wheelTilt) < 1e-4 &&
         vecClose(a.shifter, b.shifter) && vecClose(a.pedals, b.pedals) && a.hasDualControls == b.hasDualControls &&
         vecClose(a.passengerSeat, b.passengerSeat) && vecClose(a.examinerSeat, b.examinerSeat) &&
         vecClose(a.dualWheelHub, b.dualWheelHub) && vecClose(a.dualPedals, b.dualPedals) && a.isTram == b.isTram &&
         a.isPlane == b.isPlane;
}

/** Stable signature of a layout (used to remember which vehicle class produced it). */
std::string layoutSignature(const CabinLayout& L) {
  std::ostringstream os;
  os.precision(4);
  os << L.driverSeat.x << "," << L.driverSeat.y << "," << L.driverSeat.z << ";"
     << L.wheelHub.x << "," << L.wheelHub.y << "," << L.wheelHub.z << ";"
     << L.pedals.x << "," << L.pedals.y << "," << L.pedals.z << ";"
     << L.wheelRadius << "," << L.wheelTilt << ";"
     << static_cast<int>(L.hasDualControls) << static_cast<int>(L.isTram) << static_cast<int>(L.isPlane);
  return os.str();
}

std::unordered_map<std::string, std::string>& layoutKinds() {
  static auto* m = new std::unordered_map<std::string, std::string>();
  return *m;
}

std::string layoutKindOf(const CabinLayout& L) {
  auto& m = layoutKinds();
  const auto it = m.find(layoutSignature(L));
  if (it != m.end()) return it->second;
  if (L.isPlane) return "plane";
  if (L.isTram) return "tram";
  return "";
}

/** Cabin floor height in model coordinates for a vehicle class/layout. */
double floorYForKind(const std::string& kind, const CabinLayout& L) {
  std::string k = lowerAscii(kind);
  if (L.isPlane || k == "plane") return -0.42;
  if (L.isTram || k == "tram") return 0.95;
  if (k == "car" || k == "van" || k == "offroad") return 0.295;
  if (k == "bus") return 0.32;
  if (k == "minibus") return 0.36;
  if (k == "tractor") return 1.3;
  if (k == "trucklight" || k == "truck" || k == "truckheavy") return 0.95;
  if (k == "semi") return 1.1;
  if (k == "mobilecrane" || k == "loadercrane" || k == "crane") return 0.95;
  if (k == "towercrane") return L.driverSeat.y - 0.88;
  if (k == "forklift") return 0.25;
  // Fallback by seat height when layout came from a direct CabinLayout construction.
  if (L.driverSeat.y < 0.75) return 0.295;
  if (L.driverSeat.y < 1.25) return 0.36;
  if (L.driverSeat.y < 1.6) return 0.32;
  if (L.driverSeat.y < 2.05) return 0.95;
  return 1.1;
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
  layoutKinds()[layoutSignature(L)] = lowerAscii(modelKind);
  return L;
}

CabinLayout cabinLayoutWithSteering(const CabinLayout& base, const Vector3& wheelHub, double wheelRadius, double wheelTilt) {
  const std::string kind = layoutKindOf(base);
  CabinLayout L = base;
  // Anchor steering wheel, driver posture, shifter, pedals, and mirrored dual controls to the GLB with millimeter precision.
  L.wheelHub.copy(wheelHub);
  L.wheelRadius = std::clamp(wheelRadius, 0.13, 0.28);
  if (std::isfinite(wheelTilt) && std::abs(wheelTilt) > 0.01) L.wheelTilt = wheelTilt;
  L.driverSeat.set(wheelHub.x, wheelHub.y - 0.38, wheelHub.z + 0.45);
  if (!L.isTram && !L.isPlane) {
    L.shifter.set(0.0, wheelHub.y - 0.24, wheelHub.z + 0.26);
  }
  L.pedals.set(wheelHub.x, wheelHub.y - 0.52, wheelHub.z - 0.26);
  L.passengerSeat.set(-wheelHub.x, L.driverSeat.y, L.driverSeat.z);
  L.examinerSeat.set(-wheelHub.x * 0.92, L.driverSeat.y + 0.02, L.driverSeat.z + 0.82);
  L.dualWheelHub.set(-wheelHub.x, wheelHub.y, wheelHub.z);
  L.dualPedals.set(-wheelHub.x, L.pedals.y, L.pedals.z);
  layoutKinds()[layoutSignature(L)] = kind;
  return L;
}

/** Cabin floor height (model coordinates) for a layout produced by cabinLayoutFor / cabinLayoutWithSteering. */
double cabinFloorY(const CabinLayout& layout) { return floorYForKind(layoutKindOf(layout), layout); }

CabinCrew::CabinCrew(const CabinLayout& layout) : layout_(layout) {
  root->name = "cabin:crew";
  buildDualControls();
  // Driver: sleeved human_male_jacket (upgraded with anatomical cockpit hands when driver_hand_l/r.glb exist);
  // head is hidden in first-person cabin view.
  driver_ = buildFigure("human_male_jacket", 0x2b3e54, 0x262c36, 0x3b2a1e, 0xe2b494, true, false);
  driver_.group->name = "crew:driver";
  root->add(driver_.group);
  // Driving instructor (front-right seat): human_male_jacket in a dark gray jacket.
  instructor_ = buildFigure("human_male_jacket", 0x28303a, 0x343840, 0x5c5852, 0xe4b898, false, false);
  instructor_.group->name = "crew:instructor";
  root->add(instructor_.group);
  // Examiner (rear-right seat): human_senior_coat with PRÜFPROTOKOLL clipboard and pen.
  examiner_ = buildFigure("human_senior_coat", 0x464e56, 0x24282e, 0x8c8a84, 0xe6bca0, false, true);
  examiner_.group->name = "crew:examiner";
  root->add(examiner_.group);
  driver_.group->position.copy(layout_.driverSeat);
  instructor_.group->position.copy(layout_.passengerSeat);
  examiner_.group->position.copy(layout_.examinerSeat);
}

CabinCrew::~CabinCrew() = default;

void CabinCrew::buildDualControls() {
  const bool wasVisible = dualGroup_ ? dualGroup_->visible : false;
  if (dualGroup_) root->remove(dualGroup_);
  dualGroup_ = make<Group>();
  dualGroup_->name = "fahrschule:dualControls";
  MaterialPtr leather = phong({.color = Color(0x1f2226), .specular = Color(0x2a2e33), .shininess = 24});
  MaterialPtr chrome = phong({.color = Color(0xc8cfd6), .specular = Color(0xffffff), .shininess = 70});
  MaterialPtr pedalPad = lambert({.color = Color(0x1b1d20)});

  // Passenger dual steering wheel (Fahrschule Doppelbedienung)
  auto col = make<Group>();
  col->name = "dual:column";
  dualWheel_ = make<Group>();
  dualWheel_->name = "dual:wheel";
  dualWheelProc_ = make<Group>();
  dualWheelProc_->name = "dual:wheel_proc";
  const double R = std::max(0.14, layout_.wheelRadius * 0.94);
  dualWheelProc_->add(make<Mesh>(torusGeometry(R, 0.015, 10, 32), leather));
  dualWheelProc_->add(make<Mesh>(cylinderGeometry(0.050, 0.054, 0.036, 16)->rotateX(PI / 2).shared_from_this(), leather));
  auto badge = make<Mesh>(cylinderGeometry(0.018, 0.018, 0.004, 16)->rotateX(PI / 2).shared_from_this(), chrome);
  badge->position.set(0, 0, 0.019);
  dualWheelProc_->add(badge);
  for (const double ang : {0.0, PI, -PI * 0.5}) {
    auto sp = make<Mesh>(boxGeometry(R * 0.88, 0.026, 0.015), leather);
    sp->position.set(std::cos(ang) * R * 0.44, std::sin(ang) * R * 0.44, -0.008);
    sp->rotation.z = ang;
    dualWheelProc_->add(sp);
  }
  dualWheel_->add(dualWheelProc_);
  if (dualWheelCustom_) {
    dualWheel_->add(dualWheelCustom_);
    dualWheelProc_->visible = false;
  }
  col->add(dualWheel_);
  auto shaft = make<Mesh>(cylinderGeometry(0.022, 0.028, 0.34, 10)->rotateX(PI / 2).shared_from_this(), leather);
  shaft->position.set(0, 0, -0.18);
  col->add(shaft);
  col->position.copy(layout_.dualWheelHub);
  col->rotation.x = layout_.wheelTilt;
  dualGroup_->add(col);

  // Cross-cabin steering linkage shaft tucked under the dashboard
  const double spanX = std::abs(layout_.dualWheelHub.x - layout_.wheelHub.x);
  auto linkRod = make<Mesh>(cylinderGeometry(0.011, 0.011, std::max(0.4, spanX), 8)->rotateZ(PI / 2).shared_from_this(), chrome);
  linkRod->position.set(0.5 * (layout_.wheelHub.x + layout_.dualWheelHub.x), layout_.dualWheelHub.y - 0.16, layout_.dualWheelHub.z - 0.24);
  dualGroup_->add(linkRod);

  // Instructor dual pedals (clutch, brake, accelerator + cross shaft)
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
  dualPedalBrake_ = makePedal(0.0, 0x9e2520, 0.068, 0.068);
  dualPedalGas_ = makePedal(0.085, 0, 0.044, 0.095);

  auto pedalBar = make<Mesh>(cylinderGeometry(0.010, 0.010, std::max(0.45, spanX), 8)->rotateZ(PI / 2).shared_from_this(), chrome);
  pedalBar->position.set(0.5 * (layout_.pedals.x + layout_.dualPedals.x), layout_.dualPedals.y + 0.12, layout_.dualPedals.z - 0.02);
  dualGroup_->add(pedalBar);

  // Independent instructor rearview mirror (Zusatz-Innenspiegel) mounted on the passenger windshield
  // via a flush suction cup + angled stalk, cleanly separated below-right from the main interior mirror.
  auto iMirror = make<Group>();
  iMirror->name = "dual:instructor_mirror";
  const Vector3 mPos = instructorMirrorPos();
  const Vector3 instEye = instructorEyeLocal();
  const Vector3 mNorm = mirrorNormal(mPos, instEye, Vector3(0.0, -0.03, 1.0));
  Vector3 mUp(0.0, 1.0, 0.0);
  mUp.addScaledVector(mNorm, -mNorm.y).normalize();
  Vector3 mRight;
  mRight.crossVectors(mUp, mNorm).normalize();
  Matrix4 mBasis;
  mBasis.makeBasis(mRight, mUp, mNorm);
  iMirror->position.copy(mPos);
  iMirror->quaternion.setFromRotationMatrix(mBasis);

  const double gw = instructorMirrorGlassW();
  const double gh = instructorMirrorGlassH();
  const double rimT = 0.0055;
  const double rimD = 0.0045;
  // Solid rear housing shell behind the recessed glass plane (z = -0.015 .. -0.001)
  auto housing = make<Mesh>(boxGeometry(gw + rimT * 2.0, gh + rimT * 2.0, 0.014), leather);
  housing->position.set(0.0, 0.0, -0.008);
  // Crisp 4-sided raised bezel rim protruding +4.5 mm in front of the glass so the live reflection
  // stays 100% recessed inside the physical frame with zero edge overflow from any viewing angle.
  auto bezelTop = make<Mesh>(boxGeometry(gw + rimT * 2.0, rimT, rimD), leather);
  bezelTop->position.set(0.0, (gh + rimT) * 0.5, rimD * 0.5 - 0.001);
  auto bezelBot = make<Mesh>(boxGeometry(gw + rimT * 2.0, rimT, rimD), leather);
  bezelBot->position.set(0.0, -(gh + rimT) * 0.5, rimD * 0.5 - 0.001);
  auto bezelL = make<Mesh>(boxGeometry(rimT, gh, rimD), leather);
  bezelL->position.set(-(gw + rimT) * 0.5, 0.0, rimD * 0.5 - 0.001);
  auto bezelR = make<Mesh>(boxGeometry(rimT, gh, rimD), leather);
  bezelR->position.set((gw + rimT) * 0.5, 0.0, rimD * 0.5 - 0.001);

  auto joint = make<Mesh>(sphereGeometry(0.0085, 10, 8), leather);
  joint->position.set(0.0, 0.006, -0.017);
  // Compact articulated stalk rising upward (+Y) and forward (-Z) into the windshield suction cup
  // (lands flush on the inner windshield glass at y ~ 1.258, z ~ -0.382, well below the roof header).
  auto stem = make<Mesh>(cylinderGeometry(0.005, 0.0065, 0.062, 8), leather);
  stem->position.set(0.0, 0.033, -0.028);
  stem->rotation.x = -0.44;
  auto cup = make<Mesh>(cylinderGeometry(0.019, 0.024, 0.010, 14), leather);
  cup->position.set(0.0, 0.060, -0.036);
  cup->rotation.x = -0.96;
  iMirror->add(housing, bezelTop, bezelBot, bezelL, bezelR, joint, stem, cup);

  // Flipped horizontal UVs matching Mirror's virtual camera render target, seated cleanly recessed inside the bezel
  auto glassGeo = planeGeometry(gw, gh);
  glassGeo->setAttribute("uv", attr(std::vector<float>{1, 1, 0, 1, 1, 0, 0, 0}, 2));
  instructorMirrorMat_ = basic({.color = Color(instructorMirrorTex_ ? 0xffffff : 0x222830), .map = instructorMirrorTex_, .fog = false});
  auto glass = make<Mesh>(glassGeo, instructorMirrorMat_);
  glass->name = "dual:instructor_mirror_glass";
  glass->position.set(0.0, 0.0, 0.0005);
  iMirror->add(glass);
  dualGroup_->add(iMirror);

  dualGroup_->visible = wasVisible;
  root->add(dualGroup_);
}

std::shared_ptr<Group> CabinCrew::makeClipboardMesh() {
  auto cb = make<Group>();
  cb->name = "examiner:clipboard";
  static MaterialPtr boardMat = lambert({.color = Color(0x4a3525)});
  static MaterialPtr paperMat = lambert({.color = Color(0xffffff), .map = checklistTexture()});
  static MaterialPtr clipMat = phong({.color = Color(0xbec5cc), .specular = Color(0xffffff), .shininess = 60});
  cb->add(make<Mesh>(boxGeometry(0.22, 0.012, 0.30), boardMat));
  auto sheet = make<Mesh>(planeGeometry(0.20, 0.27), paperMat);
  sheet->position.set(0, 0.008, 0.006);
  sheet->rotation.x = -PI / 2;
  cb->add(sheet);
  auto clip = make<Mesh>(boxGeometry(0.08, 0.014, 0.028), clipMat);
  clip->position.set(0, 0.012, -0.125);
  cb->add(clip);
  return cb;
}

std::shared_ptr<Group> CabinCrew::makePenMesh() {
  auto pen = make<Group>();
  pen->name = "examiner:pen";
  static MaterialPtr penMat = lambert({.color = Color(0x1f4b8f)});
  auto penBody = make<Mesh>(cylinderGeometry(0.005, 0.005, 0.14, 6)->rotateX(PI / 2).shared_from_this(), penMat);
  pen->add(penBody);
  return pen;
}

CabinCrew::Figure CabinCrew::buildFigure(const std::string& assetId, int jacketHex, int trouserHex, int hairHex, int skinHex, bool hideHeadNearCamera, bool withClipboard) {
  Figure f;
  f.assetId = assetId;
  f.topHex = jacketHex;
  f.bottomHex = trouserHex;
  f.hairHex = hairHex;
  f.skinHex = skinHex;
  f.shoesHex = 0x1f2226;
  f.withClipboard = withClipboard;

  f.group = make<Group>();
  f.procGroup = make<Group>();
  f.procGroup->name = "crew:procedural";
  f.expGroup = make<Group>();
  f.expGroup->name = "crew:human3d";
  f.expGroup->visible = false;
  f.group->add(f.procGroup, f.expGroup);

  MaterialPtr jacket = lambert({.color = Color(jacketHex)});
  MaterialPtr shirt = lambert({.color = Color(0xdce2e8)});
  MaterialPtr trouser = lambert({.color = Color(trouserHex)});
  MaterialPtr shoe = lambert({.color = Color(0x1f2226)});
  MaterialPtr skin = lambert({.color = Color(skinHex)});
  MaterialPtr hair = lambert({.color = Color(hairHex)});
  MaterialPtr beltMat = lambert({.color = Color(0x191b1e)});
  MaterialPtr headSkin = hideHeadNearCamera ? lambert({.color = Color(skinHex)}) : skin;
  MaterialPtr headHair = hideHeadNearCamera ? lambert({.color = Color(hairHex)}) : hair;

  // Procedural fallback figure (active only in primitive mode or while the GLB streams in)
  auto pelvis = make<Mesh>(boxGeometry(0.32, 0.14, 0.24), trouser);
  pelvis->position.set(0, 0.07, 0);
  f.procGroup->add(pelvis);

  f.torso = make<Group>();
  f.torso->position.set(0, 0.14, 0.02);
  f.torso->rotation.x = 0.16;
  auto chest = make<Mesh>(boxGeometry(0.35, 0.44, 0.20), jacket);
  chest->position.set(0, 0.22, 0);
  f.torso->add(chest);
  auto collar = make<Mesh>(cylinderGeometry(0.068, 0.082, 0.07, 10), shirt);
  collar->position.set(0, 0.44, -0.01);
  f.torso->add(collar);
  f.beltStrap = make<Mesh>(boxGeometry(0.048, 0.46, 0.012), beltMat);
  f.beltStrap->position.set(0, 0.23, -0.108);
  f.beltStrap->rotation.z = 0.62;
  f.beltStrap->visible = false;
  f.torso->add(f.beltStrap);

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
  f.torso->add(f.head);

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
  f.procGroup->add(f.torso);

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
    f.procGroup->add(l.hip);
    return l;
  };
  f.legL = makeLeg(-1.0);
  f.legR = makeLeg(1.0);

  if (withClipboard) {
    f.clipboard = makeClipboardMesh();
    f.clipboard->position.set(-0.04, 0.24, -0.34);
    f.clipboard->rotation.set(0.45, 0.14, 0.06, Euler::YXZ);
    f.torso->add(f.clipboard);

    f.pen = makePenMesh();
    f.pen->position.set(0, -0.04, -0.04);
    f.armR.hand->add(f.pen);
  }
  return f;
}

bool CabinCrew::syncExpHuman(Figure& fig) {
  if (!expvehicle::enabled() || fig.assetId.empty()) {
    if (fig.procGroup) fig.procGroup->visible = true;
    if (fig.expGroup) fig.expGroup->visible = false;
    return false;
  }
  if (!fig.expLoaded) {
    VehicleStream& stream = VehicleStream::get();
    const uint64_t ver = stream.version();
    if (fig.expSeenVer != ver) {
      fig.expSeenVer = ver;
      ModelLod gotLod = ModelLod::Far;
      std::array<double, 6> box{};
      gltf::BuiltHierarchy built = stream.instantiate(fig.assetId, ModelLod::Full, VehicleStream::isHumanRecolorMaterial, &gotLod, &box);
      if (built.root && gotLod != ModelLod::Far) {
        auto grabNode = [&](const char* name) -> GlbPivot {
          auto it = built.nodes.find(name);
          if (it != built.nodes.end() && it->second) return GlbPivot{it->second, it->second->position, it->second->quaternion};
          const std::string target = lowerAscii(name);
          for (const auto& [k, v] : built.nodes) {
            if (v && lowerAscii(k) == target) return GlbPivot{v, v->position, v->quaternion};
          }
          return {};
        };
        GlbPivot pelvis = grabNode("Pelvis");
        GlbPivot torso = grabNode("Torso");
        GlbPivot uArmL = grabNode("UpperArm_L");
        GlbPivot uArmR = grabNode("UpperArm_R");
        GlbPivot fArmL = grabNode("Forearm_L");
        GlbPivot fArmR = grabNode("Forearm_R");
        if (pelvis.ok() && torso.ok() && uArmL.ok() && uArmR.ok() && fArmL.ok() && fArmR.ok()) {
          // Capture all skeleton joints BEFORE std::move(built) so Head and legs are not nulled out.
          GlbPivot head = grabNode("Head");
          GlbPivot thighL = grabNode("Thigh_L");
          GlbPivot thighR = grabNode("Thigh_R");
          GlbPivot shinL = grabNode("Shin_L");
          GlbPivot shinR = grabNode("Shin_R");
          GlbPivot footL = grabNode("Foot_L");
          GlbPivot footR = grabNode("Foot_R");
          GlbPivot handR = grabNode("UmbrellaPivot");

          fig.expGroup->clear();
          fig.expInst = std::move(built);
          fig.glbPelvis = pelvis;
          fig.glbTorso = torso;
          fig.glbHead = head;
          fig.glbUpperArmL = uArmL;
          fig.glbUpperArmR = uArmR;
          fig.glbForearmL = fArmL;
          fig.glbForearmR = fArmR;
          fig.glbThighL = thighL;
          fig.glbThighR = thighR;
          fig.glbShinL = shinL;
          fig.glbShinR = shinR;
          fig.glbFootL = footL;
          fig.glbFootR = footR;
          fig.glbHandR = handR;

          // Tint cloned clothing/skin/hair materials in a muted European palette.
          for (const MaterialPtr& m : fig.expInst.materials) {
            if (!m) continue;
            const std::string lo = lowerAscii(m->name);
            if (lo == "skin" || lo.rfind("skin", 0) == 0) {
              m->color.setHex(fig.skinHex);
              m->needsUpdate();
            } else if (lo == "hair" || lo.rfind("hair", 0) == 0) {
              m->color.setHex(fig.hairHex);
              m->needsUpdate();
            } else if (lo == "top" || lo.rfind("top", 0) == 0) {
              m->color.setHex(fig.topHex);
              m->needsUpdate();
            } else if (lo == "bottom" || lo.rfind("bottom", 0) == 0) {
              m->color.setHex(fig.bottomHex);
              m->needsUpdate();
            } else if (lo == "shoes" || lo.rfind("shoes", 0) == 0) {
              m->color.setHex(fig.shoesHex);
              m->needsUpdate();
            }
          }

          // European adult scale fitted to the cabin seat (no clipping into the Passat 1.35 m headliner).
          const double h = box[4] - box[1];
          const double nativeH = (h > 0.6 && h < 2.6) ? h : 1.74;
          fig.expScale = std::clamp(1.60 / nativeH, 0.84, 1.04);
          fig.expGroup->scale.set(fig.expScale, fig.expScale, fig.expScale);
          // Seat pelvis on the cushion (GLB pelvis bottom bound is ~ -0.13 m).
          fig.glbPelvis.g->position.set(0.0, 0.125, 0.0);
          fig.glbTorso.setRot(0.18, 0.0, 0.0);

          // Bind the analytic 2-bone ArmRig to the real GLB skeleton joints.
          auto bindGlbArm = [](const GlbPivot& upper, const GlbPivot& fore) -> ArmRig {
            ArmRig a;
            a.shoulder = upper.g;
            a.elbow = fore.g;
            a.shoulderOffset.copy(upper.basePos);
            a.shoulderBaseQuat.copy(upper.baseQuat);
            a.elbowBaseQuat.copy(fore.baseQuat);
            a.upperLen = std::clamp(fore.basePos.length(), 0.22, 0.38);
            a.lowerLen = 0.335;  // elbow to palm/rim grip center (0.335 * expScale 0.892 = 0.299 m anatomical reach)
            return a;
          };
          fig.glbArmL = bindGlbArm(fig.glbUpperArmL, fig.glbForearmL);
          fig.glbArmR = bindGlbArm(fig.glbUpperArmR, fig.glbForearmR);

          // 3D seat-belt strap across the GLB jacket
          static MaterialPtr expBeltMat = lambert({.color = Color(0x191b1e)});
          fig.expBeltStrap = make<Mesh>(boxGeometry(0.048, 0.50, 0.014), expBeltMat);
          fig.expBeltStrap->position.set(0, 0.26, -0.138);
          fig.expBeltStrap->rotation.z = 0.62;
          fig.expBeltStrap->visible = false;
          fig.glbTorso.g->add(fig.expBeltStrap);

          // Examiner PRÜFPROTOKOLL clipboard + pen in the right GLB hand
          if (fig.withClipboard) {
            fig.expClipboard = makeClipboardMesh();
            fig.expClipboard->position.set(-0.04, 0.28, -0.36);
            fig.expClipboard->rotation.set(0.42, 0.14, 0.06, Euler::YXZ);
            fig.glbTorso.g->add(fig.expClipboard);

            fig.expPen = makePenMesh();
            if (fig.glbHandR.ok()) {
              fig.expPen->position.set(0.0, -0.01, -0.03);
              fig.glbHandR.g->add(fig.expPen);
            } else {
              fig.expPen->position.set(0.0, -0.29, -0.06);
              fig.glbForearmR.g->add(fig.expPen);
            }
          }

          fig.expGroup->add(fig.expInst.root);
          fig.expLoaded = true;
        }
      }
    }
  }
  if (fig.expLoaded) {
    if (fig.procGroup) fig.procGroup->visible = false;
    if (fig.expGroup) fig.expGroup->visible = true;
    return true;
  }
  if (fig.procGroup) fig.procGroup->visible = true;
  if (fig.expGroup) fig.expGroup->visible = false;
  return false;
}

void CabinCrew::syncDriverAnatomicalHands() {
  if (!driver_.expLoaded || !driver_.glbForearmL.ok() || !driver_.glbForearmR.ok()) return;
  if (driver_.driverHandsLoadedL && driver_.driverHandsLoadedR) return;
  VehicleStream& stream = VehicleStream::get();
  const uint64_t ver = stream.version();
  if (driver_.driverHandsSeenVer == ver) return;
  driver_.driverHandsSeenVer = ver;

  auto mountHand = [&](const char* id, GlbPivot& forearm, gltf::BuiltHierarchy& outInst, bool& loadedFlag) {
    if (loadedFlag || !forearm.ok()) return;
    ModelLod gotLod = ModelLod::Far;
    gltf::BuiltHierarchy built = stream.instantiate(id, ModelLod::Full, nullptr, &gotLod, nullptr);
    if (!built.root) return;
    // Hide the coarse pedestrian forearm/mitten meshes under this elbow pivot and mount the anatomical cockpit arm+hand.
    for (const ObjectPtr& ch : forearm.g->children) {
      if (ch && ch->name != "anatomicalDriverHand") ch->visible = false;
    }
    built.root->name = "anatomicalDriverHand";
    forearm.g->add(built.root);
    outInst = std::move(built);
    loadedFlag = true;
  };
  mountHand("driver_hand_l", driver_.glbForearmL, driver_.driverHandInstL, driver_.driverHandsLoadedL);
  mountHand("driver_hand_r", driver_.glbForearmR, driver_.driverHandInstR, driver_.driverHandsLoadedR);
}

void CabinCrew::solveArmIK(ArmRig& arm, const Vector3& targetInTorso, const Vector3& poleHint, double forearmRollRad) {
  if (!arm.shoulder || !arm.elbow) return;
  // Analytical 2-bone IK in torso-local coordinates (upper arm and forearm point along -Y at rest).
  // `solveOnce` solves for a wrist target; anatomical cockpit hands (lowerLen ~0.335) have their
  // rim grip center offset from the elbow along the forearm local axis (gripLocal), so we iterate
  // the wrist target by the residual error to land the actual grip center on the steering rim.
  const auto solveOnce = [&](const Vector3& target) {
    const double L1 = arm.upperLen, L2 = arm.lowerLen;
    // Natural clavicle protraction: if the rim point is slightly beyond the fixed shoulder pivot's
    // reach, translate the shoulder forward along the reach direction by up to 6 cm.
    Vector3 shoulderPos = arm.shoulderOffset;
    Vector3 d(target.x - shoulderPos.x, target.y - shoulderPos.y, target.z - shoulderPos.z);
    double distRaw = d.length();
    const double maxReach = L1 + L2 - 0.006;
    if (distRaw > maxReach && distRaw > 1e-5) {
      const double shift = std::clamp(distRaw - maxReach, 0.0, 0.06);
      shoulderPos.x += d.x / distRaw * shift;
      shoulderPos.y += d.y / distRaw * shift;
      shoulderPos.z += d.z / distRaw * shift;
      d.set(target.x - shoulderPos.x, target.y - shoulderPos.y, target.z - shoulderPos.z);
      distRaw = d.length();
    }
    arm.shoulder->position.copy(shoulderPos);
    const double dist = std::clamp(distRaw, std::abs(L1 - L2) + 0.015, L1 + L2 - 0.006);
    const Vector3 dir = distRaw > 1e-5 ? Vector3(d.x / distRaw, d.y / distRaw, d.z / distRaw) : Vector3(0, -1, 0);

    // Law of cosines for shoulder angle alpha and elbow bend elbowBend
    const double cosAlpha = std::clamp((L1 * L1 + dist * dist - L2 * L2) / (2.0 * L1 * dist), -1.0, 1.0);
    const double alpha = std::acos(cosAlpha);
    const double cosBeta = std::clamp((L1 * L1 + L2 * L2 - dist * dist) / (2.0 * L1 * L2), -1.0, 1.0);
    const double elbowBend = PI - std::acos(cosBeta);

    // Bend plane oriented toward poleHint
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

    // Upper-arm bone direction from shoulder to elbow
    const Vector3 uDir(dir.x * std::cos(alpha) + projPole.x * std::sin(alpha),
                       dir.y * std::cos(alpha) + projPole.y * std::sin(alpha),
                       dir.z * std::cos(alpha) + projPole.z * std::sin(alpha));

    // Orthonormal basis: local -Y matches uDir, local +X is the elbow bend axis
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
    Quaternion qShoulder;
    qShoulder.setFromRotationMatrix(m);
    arm.shoulder->quaternion.copy(arm.shoulderBaseQuat).multiply(qShoulder);

    // Bend elbow around local +X toward the target (+elbowBend directs the forearm toward local -Z, straight at the target!),
    // then apply optional longitudinal forearm pronation/supination roll around local Y.
    Quaternion qElbow;
    qElbow.setFromAxisAngle(Vector3(1, 0, 0), +elbowBend);
    if (std::abs(forearmRollRad) > 1e-4) {
      Quaternion qRoll;
      qRoll.setFromAxisAngle(Vector3(0, 1, 0), forearmRollRad);
      qElbow.multiply(qRoll);
    }
    arm.elbow->quaternion.copy(arm.elbowBaseQuat).multiply(qElbow);
  };

  Vector3 wristTarget = targetInTorso;
  const bool anatomicalHand = arm.lowerLen > 0.30;
  // Grip center of driver_hand_l/r.glb in Forearm (elbow) local space: x=+/-0.023, y=-0.339, z=+0.001.
  const Vector3 gripLocal(arm.shoulderOffset.x < 0.0 ? 0.023 : -0.023, -0.339, 0.001);
  for (int iter = 0; iter < 40; iter++) {
    solveOnce(wristTarget);
    if (!anatomicalHand) break;
    const Quaternion qShoulder = arm.shoulder->quaternion;
    const Quaternion qFore = Quaternion().copy(qShoulder).multiply(arm.elbow->quaternion);
    Vector3 elbowPos = arm.elbow->position.clone().applyQuaternion(qShoulder);
    Vector3 grip = gripLocal.clone().applyQuaternion(qFore);
    grip.x += arm.shoulder->position.x + elbowPos.x;
    grip.y += arm.shoulder->position.y + elbowPos.y;
    grip.z += arm.shoulder->position.z + elbowPos.z;
    const Vector3 err(targetInTorso.x - grip.x, targetInTorso.y - grip.y, targetInTorso.z - grip.z);
    if (err.lengthSq() < 1e-10) break;
    wristTarget.x += err.x * 0.65;
    wristTarget.y += err.y * 0.65;
    wristTarget.z += err.z * 0.65;
  }
}

void CabinCrew::updateBeltStrap(const std::shared_ptr<Mesh>& strap, bool buckled, double buckleBlend, double sideSign, double yBase, double zFront) {
  if (!strap) return;
  const double b = clamp01(buckleBlend);
  strap->visible = buckled || b > 0.05;
  strap->rotation.z = sideSign * (0.62 * b);
  strap->position.set(sideSign * (1.0 - b) * -0.18, yBase, zFront);
  strap->scale.set(1.0, 0.72 + 0.28 * b, 1.0);
}

void CabinCrew::setLayout(const CabinLayout& layout) {
  const bool changed = !layoutClose(layout_, layout);
  layout_ = layout;
  driver_.group->position.copy(layout_.driverSeat);
  instructor_.group->position.copy(layout_.passengerSeat);
  examiner_.group->position.copy(layout_.examinerSeat);
  if (changed) {
    buildDualControls();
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

  if (s.gear != lastGear_) {
    lastGear_ = s.gear;
    shiftTimer_ = 0.65;
  }
  if (shiftTimer_ > 0.0) shiftTimer_ = std::max(0.0, shiftTimer_ - d);

  if (s.seatbelt != lastSeatbelt_) {
    lastSeatbelt_ = s.seatbelt;
    beltTarget_ = s.seatbelt;
    beltTimer_ = 0.95;
  }
  if (beltTimer_ > 0.0) beltTimer_ = std::max(0.0, beltTimer_ - d);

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

  // Transform coordinates from vehicle space into torso-local space of the procedural figure or 3D GLB human
  const auto toProcTorso = [](const Figure& fig, const Vector3& vehPt) -> Vector3 {
    const Vector3 rel(vehPt.x - fig.group->position.x, vehPt.y - fig.group->position.y - 0.14, vehPt.z - fig.group->position.z - 0.02);
    const double c = std::cos(-0.16), sn = std::sin(-0.16);
    return Vector3(rel.x, rel.y * c - rel.z * sn, rel.y * sn + rel.z * c);
  };
  const auto toGlbTorso = [](const Figure& fig, const Vector3& vehPt) -> Vector3 {
    const double invS = 1.0 / std::max(0.1, fig.expScale);
    const double pelvisY = (fig.glbPelvis.ok() && fig.glbPelvis.g) ? fig.glbPelvis.g->position.y : 0.125;
    const Vector3 rel((vehPt.x - fig.group->position.x) * invS, (vehPt.y - fig.group->position.y) * invS - pelvisY,
                      (vehPt.z - fig.group->position.z) * invS);
    const double c = std::cos(-0.18), sn = std::sin(-0.18);
    return Vector3(rel.x, rel.y * c - rel.z * sn, rel.y * sn + rel.z * c);
  };

  // Floor clamp limit (vehicle-local Y): shoes and lower legs must stay >= cabinFloorY + 0.03 m in every class.
  const double floorLimit = cabinFloorY(layout_) + 0.03;
  const auto meshMinY = [&](Object3D& node, const Matrix4& invRoot) -> double {
    double minY = 1e9;
    node.traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      Mesh& m = static_cast<Mesh&>(o);
      if (!m.geometry) return;
      Matrix4 rel;
      rel.multiplyMatrices(invRoot, m.matrixWorld);
      const AttrPtr pos = m.geometry->position();
      if (pos && pos->count() > 0) {
        for (size_t i = 0; i < pos->count(); i++) {
          Vector3 p(pos->getX(i), pos->getY(i), pos->getZ(i));
          p.applyMatrix4(rel);
          if (p.y < minY) minY = p.y;
        }
        return;
      }
      if (!m.geometry->boundingBox) m.geometry->computeBoundingBox();
      if (!m.geometry->boundingBox) return;
      const Box3& bb = *m.geometry->boundingBox;
      for (int c = 0; c < 8; c++) {
        Vector3 p((c & 1) ? bb.max.x : bb.min.x, (c & 2) ? bb.max.y : bb.min.y, (c & 4) ? bb.max.z : bb.min.z);
        p.applyMatrix4(rel);
        if (p.y < minY) minY = p.y;
      }
    });
    return minY;
  };
  const auto liftFootInParent = [&](const std::shared_ptr<Group>& foot, double err) {
    if (!foot || !foot->parent || err <= 0.0005) return;
    Vector3 pScale;
    Quaternion pQuat;
    foot->parent->getWorldQuaternion(pQuat);
    foot->parent->getWorldScale(pScale);
    const Matrix4 invRot = Matrix4().makeRotationFromQuaternion(pQuat).invert();
    const Vector3 localUp = Vector3(0.0, err, 0.0).applyMatrix4(invRot);
    const double s = 1.0 / std::max(0.05, std::abs(pScale.y));
    foot->position.x += localUp.x * s;
    foot->position.y += localUp.y * s;
    foot->position.z += localUp.z * s;
  };
  const auto clampGlbLeg = [&](const GlbPivot& shin, const GlbPivot& foot) {
    if (!shin.ok() || !foot.ok()) return;
    foot.g->position.copy(foot.basePos);
    // Track the lowest vertex Y among both shin and foot; if folding reaches a minimum, stop
    // instead of over-rotating past the optimal knee bend.
    double bestMinY = -1e9;
    for (int it = 0; it < 18; it++) {
      root->updateMatrixWorld(true);
      const Matrix4 inv = root->matrixWorld.clone().invert();
      const double minY = std::min(meshMinY(*shin.g, inv), meshMinY(*foot.g, inv));
      const double err = floorLimit - minY;
      if (err <= 0.001) return;
      if (minY < bestMinY - 1e-4 && it > 2) break;
      bestMinY = minY;
      const double step = std::clamp(err / 0.45, 0.015, 0.22);
      Quaternion qShin, qFoot;
      qShin.setFromAxisAngle(Vector3(1, 0, 0), step);
      shin.g->quaternion.multiply(qShin);
      qFoot.setFromAxisAngle(Vector3(1, 0, 0), -step * 0.75);
      foot.g->quaternion.multiply(qFoot);
    }
    root->updateMatrixWorld(true);
    const Matrix4 inv = root->matrixWorld.clone().invert();
    const double minY = std::min(meshMinY(*shin.g, inv), meshMinY(*foot.g, inv));
    if (minY < floorLimit - 0.001) liftFootInParent(foot.g, floorLimit - minY);
  };
  const auto clampProcLeg = [&](const std::shared_ptr<Group>& knee, const std::shared_ptr<Group>& foot) {
    if (!knee || !foot) return;
    foot->position.set(0.0, -0.40, 0.0);
    for (int it = 0; it < 14; it++) {
      root->updateMatrixWorld(true);
      const Matrix4 inv = root->matrixWorld.clone().invert();
      const double minY = std::min(meshMinY(*knee, inv), meshMinY(*foot, inv));
      const double err = floorLimit - minY;
      if (err <= 0.001) break;
      // Positive knee rotation folds the shin forward and lifts the shoe.
      knee->rotation.x += std::clamp(err / 0.30, 0.03, 0.40);
    }
    root->updateMatrixWorld(true);
    const Matrix4 inv = root->matrixWorld.clone().invert();
    const double minY = std::min(meshMinY(*knee, inv), meshMinY(*foot, inv));
    if (minY < floorLimit - 0.001) liftFootInParent(foot, floorLimit - minY);
  };

  const auto clampFigureFloor = [&](Figure& fig) {
    if (!fig.expLoaded || !fig.expGroup || !fig.glbPelvis.ok()) return;
    root->updateMatrixWorld(true);
    const Matrix4 inv = root->matrixWorld.clone().invert();
    const double minY = meshMinY(*fig.expGroup, inv);
    if (minY < floorLimit - 0.0005) {
      const double scale = std::max(0.1, fig.expScale);
      fig.glbPelvis.g->position.y += (floorLimit - minY) / scale;
      root->updateMatrixWorld(true);
    }
  };

  // 2. Animated 3D driver
  const bool drvOn = s.showDriver && s.driverPresent;
  driver_.group->visible = drvOn;
  if (drvOn) {
    const bool drv3d = syncExpHuman(driver_);
    if (driver_.head) driver_.head->visible = !s.hideDriverHead;
    if (driver_.glbHead.ok()) driver_.glbHead.g->visible = !s.hideDriverHead;

    const double steerGlance = std::clamp(-s.steerWheel * 0.08, -0.25, 0.25);
    const double headPitch = std::clamp(s.lookPitch * 0.5, -0.35, 0.35);
    const double headYaw = std::clamp(s.lookYaw * 0.55 + steerGlance, -0.85, 0.85);

    // Steering-wheel rim grip points (clamped hand-over-hand angle for anatomical posture)
    const double effSteer = std::remainder(s.steerWheel, 2.0 * PI);
    const double gripAngle = std::clamp(effSteer, -1.9, 1.9);
    auto rimPoint = [&](double baseAngle) -> Vector3 {
      const double a = baseAngle - gripAngle;
      const double lx = std::cos(a) * layout_.wheelRadius;
      const double ly = std::sin(a) * layout_.wheelRadius;
      const double c = std::cos(layout_.wheelTilt), sn = std::sin(layout_.wheelTilt);
      return Vector3(layout_.wheelHub.x + lx, layout_.wheelHub.y + ly * c, layout_.wheelHub.z + ly * sn);
    };

    // Standard German driving-school 10-and-2 ("Zehn-vor-Zwei") rim grip so both anatomical hands sit cleanly on the upper wood/leather rim
    Vector3 targetL = layout_.isTram ? Vector3(layout_.shifter.x, layout_.shifter.y, layout_.shifter.z - s.throttle * 0.08 + s.brake * 0.08)
                                     : rimPoint(PI - 0.48);
    Vector3 targetR = layout_.isTram ? Vector3(layout_.driverSeat.x + 0.20, layout_.driverSeat.y + 0.22, layout_.driverSeat.z - 0.32)
                                     : rimPoint(0.48);

    // Right-hand gear shift (smooth 0.65 s arc)
    if (!layout_.isTram && shiftTimer_ > 0.0) {
      const double p = 1.0 - (shiftTimer_ / 0.65);
      const double w = p < 0.35 ? smooth01(p / 0.35) : (p < 0.70 ? 1.0 : 1.0 - smooth01((p - 0.70) / 0.30));
      Vector3 shPos = layout_.shifter;
      if (s.gear == -1) {
        shPos.x -= 0.03;
        shPos.z -= 0.035;
      } else if (s.gear >= 1) {
        shPos.x += ((s.gear - 1) / 2 - 1) * 0.025;
        shPos.z += (s.gear % 2 == 1 ? -0.035 : 0.035);
      }
      targetR.lerp(shPos, w);
    }

    // Right-hand seat-belt fastening motion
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

    const double cl = s.automatic ? 0.0 : clamp01(s.clutch);
    const bool braking = s.brake > 0.04;
    const double pedalAmt = braking ? clamp01(s.brake) : clamp01(s.throttle);
    const double lateralFoot = braking ? 0.10 : -0.08;

    if (drv3d) {
      syncDriverAnatomicalHands();
      driver_.glbTorso.setRot(0.18, 0.0, 0.0);
      driver_.glbHead.setRot(headPitch, headYaw, 0.0);
      updateBeltStrap(driver_.expBeltStrap, s.seatbelt, beltBlend, 1.0, 0.26, -0.138);
      // Position GLB driver legs on the pedals (at rest thigh and shin point down along -Y)
      driver_.glbThighL.setRot(1.42 + cl * 0.07, 0.05, -0.07);
      driver_.glbShinL.setRot(-1.10 - cl * 0.10, 0.0, 0.0);
      driver_.glbFootL.setRot(-0.18 - cl * 0.32, 0.0, 0.0);
      driver_.glbThighR.setRot(1.42 + pedalAmt * 0.06, lateralFoot, 0.07);
      driver_.glbShinR.setRot(-1.12 - pedalAmt * 0.08, 0.0, 0.0);
      driver_.glbFootR.setRot(-0.18 - pedalAmt * 0.34, 0.0, 0.0);
      clampGlbLeg(driver_.glbShinL, driver_.glbFootL);
      clampGlbLeg(driver_.glbShinR, driver_.glbFootR);
      clampFigureFloor(driver_);
      solveArmIK(driver_.glbArmL, toGlbTorso(driver_, targetL), Vector3(-0.65, -0.60, 0.35), layout_.isTram ? 0.0 : +0.35);
      solveArmIK(driver_.glbArmR, toGlbTorso(driver_, targetR), Vector3(0.65, -0.60, 0.35), layout_.isTram ? 0.0 : -0.35);
    } else {
      driver_.head->rotation.set(headPitch, headYaw, 0, Euler::YXZ);
      updateBeltStrap(driver_.beltStrap, s.seatbelt, beltBlend, 1.0, 0.23, -0.108);
      solveArmIK(driver_.armL, toProcTorso(driver_, targetL), Vector3(-0.65, -0.60, 0.35));
      solveArmIK(driver_.armR, toProcTorso(driver_, targetR), Vector3(0.65, -0.60, 0.35));
      driver_.legL.hip->rotation.set(0.10 + cl * 0.08, 0.05, 0, Euler::YXZ);
      driver_.legL.knee->rotation.x = 0.28 - cl * 0.14;
      driver_.legL.foot->rotation.x = -0.10 - cl * 0.34;
      driver_.legR.hip->rotation.set(0.10 + pedalAmt * 0.06, lateralFoot, 0, Euler::YXZ);
      driver_.legR.knee->rotation.x = 0.26 - pedalAmt * 0.10;
      driver_.legR.foot->rotation.x = -0.12 - pedalAmt * 0.36;
      clampProcLeg(driver_.legL.knee, driver_.legL.foot);
      clampProcLeg(driver_.legR.knee, driver_.legR.foot);
    }
  } else {
    if (driver_.head) driver_.head->visible = false;
    if (driver_.glbHead.ok()) driver_.glbHead.g->visible = false;
  }

  // 3. Driving instructor (front-right seat)
  const bool instOn = layout_.hasDualControls && s.showInstructor;
  instructor_.group->visible = instOn;
  if (instOn) {
    const bool inst3d = syncExpHuman(instructor_);
    const double scan = std::sin(now * 0.55) * 0.18 + (std::sin(now * 0.17) > 0.72 ? -0.35 : 0.0);
    const double headPitch = -0.04 + std::sin(now * 0.8) * 0.03;
    const double alert = std::clamp(std::abs(s.steerWheel) * 0.35 + s.brake * 0.5, 0.0, 1.0);
    Vector3 iHandL(layout_.passengerSeat.x - 0.15, layout_.passengerSeat.y + 0.22 + alert * 0.12, layout_.passengerSeat.z - 0.26 - alert * 0.12);
    Vector3 iHandR(layout_.passengerSeat.x + 0.15, layout_.passengerSeat.y + 0.22 + alert * 0.12, layout_.passengerSeat.z - 0.26 - alert * 0.12);
    const double cl = s.automatic ? 0.0 : clamp01(s.clutch);
    const double br = clamp01(s.brake);

    if (inst3d) {
      instructor_.glbTorso.setRot(0.18, 0.0, 0.0);
      instructor_.glbHead.setRot(headPitch, scan, 0.0);
      updateBeltStrap(instructor_.expBeltStrap, true, 1.0, -1.0, 0.26, -0.138);
      instructor_.glbThighL.setRot(1.42, 0.04, -0.06);
      instructor_.glbShinL.setRot(-1.12 - cl * 0.08, 0.0, 0.0);
      instructor_.glbFootL.setRot(-0.18 - cl * 0.28, 0.0, 0.0);
      instructor_.glbThighR.setRot(1.42, br > 0.1 ? 0.08 : -0.05, 0.06);
      instructor_.glbShinR.setRot(-1.12 - br * 0.08, 0.0, 0.0);
      instructor_.glbFootR.setRot(-0.18 - br * 0.30, 0.0, 0.0);
      clampGlbLeg(instructor_.glbShinL, instructor_.glbFootL);
      clampGlbLeg(instructor_.glbShinR, instructor_.glbFootR);
      clampFigureFloor(instructor_);
      solveArmIK(instructor_.glbArmL, toGlbTorso(instructor_, iHandL), Vector3(-0.6, -0.7, 0.3));
      solveArmIK(instructor_.glbArmR, toGlbTorso(instructor_, iHandR), Vector3(0.6, -0.7, 0.3));
    } else {
      instructor_.head->rotation.set(headPitch, scan, 0, Euler::YXZ);
      updateBeltStrap(instructor_.beltStrap, true, 1.0, -1.0, 0.23, -0.108);
      solveArmIK(instructor_.armL, toProcTorso(instructor_, iHandL), Vector3(-0.6, -0.7, 0.3));
      solveArmIK(instructor_.armR, toProcTorso(instructor_, iHandR), Vector3(0.6, -0.7, 0.3));
      instructor_.legL.hip->rotation.set(0.10, 0.04, 0, Euler::YXZ);
      instructor_.legL.knee->rotation.x = 0.28 - cl * 0.10;
      instructor_.legL.foot->rotation.x = -0.12 - cl * 0.28;
      instructor_.legR.hip->rotation.set(0.10, br > 0.1 ? 0.10 : -0.06, 0, Euler::YXZ);
      instructor_.legR.knee->rotation.x = 0.26 - br * 0.10;
      instructor_.legR.foot->rotation.x = -0.12 - br * 0.32;
      clampProcLeg(instructor_.legL.knee, instructor_.legL.foot);
      clampProcLeg(instructor_.legR.knee, instructor_.legR.foot);
    }
  }

  // 4. Examiner (rear-right seat with PRÜFPROTOKOLL clipboard)
  const bool examOn = layout_.hasDualControls && s.showExaminer;
  examiner_.group->visible = examOn;
  if (examOn) {
    const bool exam3d = syncExpHuman(examiner_);
    const bool writing = writeTimer_ > 0.0 || std::sin(now * 0.28) > 0.78;
    const double headPitch = writing ? -0.34 : -0.02 + std::sin(now * 0.45) * 0.04;
    const double headYaw = writing ? 0.06 : std::sin(now * 0.35) * 0.24 - 0.08;
    Vector3 holdClip(layout_.examinerSeat.x - 0.14, layout_.examinerSeat.y + 0.34, layout_.examinerSeat.z - 0.33);
    const double scribbleX = writing ? std::sin(now * 16.0) * 0.022 : 0.0;
    const double scribbleZ = writing ? std::cos(now * 11.0) * 0.018 : 0.0;
    Vector3 penTip(layout_.examinerSeat.x + (writing ? -0.02 : 0.08) + scribbleX,
                   layout_.examinerSeat.y + (writing ? 0.39 : 0.33),
                   layout_.examinerSeat.z - 0.34 + scribbleZ);

    if (exam3d) {
      examiner_.glbTorso.setRot(0.16, 0.0, 0.0);
      examiner_.glbHead.setRot(headPitch, headYaw, 0.0);
      updateBeltStrap(examiner_.expBeltStrap, true, 1.0, -1.0, 0.26, -0.138);
      examiner_.glbThighL.setRot(1.38, 0.02, -0.05);
      examiner_.glbShinL.setRot(-1.24, 0.0, 0.0);
      examiner_.glbFootL.setRot(-0.12, 0.0, 0.0);
      examiner_.glbThighR.setRot(1.38, -0.02, 0.05);
      examiner_.glbShinR.setRot(-1.24, 0.0, 0.0);
      examiner_.glbFootR.setRot(-0.12, 0.0, 0.0);
      clampGlbLeg(examiner_.glbShinL, examiner_.glbFootL);
      clampGlbLeg(examiner_.glbShinR, examiner_.glbFootR);
      clampFigureFloor(examiner_);
      solveArmIK(examiner_.glbArmL, toGlbTorso(examiner_, holdClip), Vector3(-0.6, -0.7, 0.3));
      solveArmIK(examiner_.glbArmR, toGlbTorso(examiner_, penTip), Vector3(0.6, -0.7, 0.3));
    } else {
      examiner_.head->rotation.set(headPitch, headYaw, 0, Euler::YXZ);
      updateBeltStrap(examiner_.beltStrap, true, 1.0, -1.0, 0.23, -0.108);
      solveArmIK(examiner_.armL, toProcTorso(examiner_, holdClip), Vector3(-0.6, -0.7, 0.3));
      solveArmIK(examiner_.armR, toProcTorso(examiner_, penTip), Vector3(0.6, -0.7, 0.3));
      examiner_.legL.hip->rotation.set(0.08, 0.02, 0, Euler::YXZ);
      examiner_.legL.knee->rotation.x = 0.22;
      examiner_.legR.hip->rotation.set(0.08, -0.02, 0, Euler::YXZ);
      examiner_.legR.knee->rotation.x = 0.22;
      clampProcLeg(examiner_.legL.knee, examiner_.legL.foot);
      clampProcLeg(examiner_.legR.knee, examiner_.legR.foot);
    }
  }
}

void CabinCrew::setInstructorMirrorTexture(const TexturePtr& tex) {
  if (instructorMirrorTex_ == tex) return;
  instructorMirrorTex_ = tex;
  if (instructorMirrorMat_) {
    instructorMirrorMat_->map = tex;
    instructorMirrorMat_->color.setHex(tex ? 0xffffff : 0x222830);
    instructorMirrorMat_->needsUpdate();
  }
}

void CabinCrew::setDualWheelMesh(ObjectPtr clonedWheel) {
  if (dualWheelCustom_ && dualWheel_) {
    dualWheel_->remove(dualWheelCustom_);
  }
  dualWheelCustom_ = std::move(clonedWheel);
  if (dualWheel_) {
    if (dualWheelCustom_) {
      dualWheel_->add(dualWheelCustom_);
      if (dualWheelProc_) dualWheelProc_->visible = false;
    } else if (dualWheelProc_) {
      dualWheelProc_->visible = true;
    }
  }
}

bool CabinCrew::driverVisible() const { return root->visible && driver_.group && driver_.group->visible; }
bool CabinCrew::instructorVisible() const { return root->visible && instructor_.group && instructor_.group->visible; }
bool CabinCrew::examinerVisible() const { return root->visible && examiner_.group && examiner_.group->visible; }
bool CabinCrew::dualControlsVisible() const { return root->visible && dualGroup_ && dualGroup_->visible; }
bool CabinCrew::using3dHumans() const {
  return expvehicle::enabled() && (driver_.expLoaded || instructor_.expLoaded || examiner_.expLoaded);
}

}  // namespace fs
