// SPDX-License-Identifier: AGPL-3.0-only
#include "render/expvehicle.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>

namespace fs {

namespace {

std::atomic<bool> gExpEnabled{false};

std::string lowerStr(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool containsAny(const std::string& lo, std::initializer_list<const char*> keys) {
  for (const char* k : keys)
    if (lo.find(k) != std::string::npos) return true;
  return false;
}

}  // namespace

namespace expvehicle {
void setEnabled(bool on) { gExpEnabled.store(on, std::memory_order_relaxed); }
bool enabled() { return gExpEnabled.load(std::memory_order_relaxed); }
}  // namespace expvehicle

ExpVehicleRig::ExpVehicleRig() {
  holder->name = "exp_vehicle_rig";
  holder->visible = false;
}

ExpVehicleRig::~ExpVehicleRig() = default;

void ExpVehicleRig::clear() {
  for (const ObjectPtr& ch : std::vector<ObjectPtr>(holder->children)) holder->remove(ch);
  inst_ = {};
  paintMats_.clear();
  headMats_.clear();
  tailMats_.clear();
  reverseMats_.clear();
  blinkLMats_.clear();
  blinkRMats_.clear();
  blueLMats_.clear();
  blueRMats_.clear();
  navScreenMat_.reset();
  spinWheels_.clear();
  busDoors_.clear();
  tramDoorsL_.clear();
  tramDoorsR_.clear();
  boomExts_.clear();
  outriggers_.clear();
  jacks_.clear();
  doorFL_ = doorFR_ = doorRL_ = doorRR_ = hood_ = trunk_ = {};
  rearDoorL_ = rearDoorR_ = tailgate_ = landingLegs_ = {};
  steerFL_ = steerFR_ = steeringWheel_ = navScreen_ = stopSign_ = {};
  busRamp_ = pantograph_ = {};
  turret_ = boom_ = innerBoom_ = outerBoom_ = trolley_ = hook_ = anemometer_ = {};
  mast_ = innerMast_ = forks_ = {};
  propeller_ = flapL_ = flapR_ = aileronL_ = aileronR_ = elevator_ = rudder_ = {};
  loaded_ = false;
  hasNavBound_ = false;
  holder->visible = false;
}

ExpVehicleRig::Pivot ExpVehicleRig::grab(const std::string& name) const {
  auto it = inst_.nodes.find(name);
  if (it == inst_.nodes.end() || !it->second) return {};
  Pivot p;
  p.g = it->second;
  p.basePos.copy(p.g->position);
  p.baseQuat.copy(p.g->quaternion);
  return p;
}

ExpVehicleRig::Pivot ExpVehicleRig::grabAny(std::initializer_list<const char*> names) const {
  for (const char* n : names) {
    Pivot p = grab(n);
    if (p.ok()) return p;
  }
  return {};
}

std::shared_ptr<Group> ExpVehicleRig::node(const std::string& name) const {
  auto it = inst_.nodes.find(name);
  return it != inst_.nodes.end() ? it->second : nullptr;
}

bool ExpVehicleRig::sync(const std::string& assetId, ModelLod wanted, int paintColor, const std::array<double, 3>* targetLWH) {
  if (!expvehicle::enabled() || assetId.empty()) {
    if (loaded_ || holder->visible) clear();
    return false;
  }
  if (paintColor >= 0) paintHex_ = paintColor;

  VehicleStream& stream = VehicleStream::get();
  const uint64_t ver = stream.version();
  const bool idChanged = assetId != assetId_;
  const bool lodChanged = loaded_ && activeLod_ != wanted;

  if (loaded_ && !idChanged && !lodChanged && ver == seenVer_) {
    holder->visible = true;
    return true;
  }

  // If already loaded at exact desired LOD and same id, just keep it
  if (loaded_ && !idChanged && activeLod_ == wanted) {
    seenVer_ = ver;
    holder->visible = true;
    return true;
  }

  assetId_ = assetId;
  seenVer_ = ver;

  ModelLod gotLod = ModelLod::Far;
  std::array<double, 6> box{0, 0, 0, 0, 0, 0};
  const auto clonePred = [](const std::string& mName) {
    if (VehicleStream::isVehicleRecolorMaterial(mName)) return true;
    const std::string lo = lowerStr(mName);
    return containsAny(lo, {"headlight", "headlamp", "taillight", "brake", "reverse", "blinker", "indicator", "beacon", "blue", "strobe", "navscreen", "screen", "display"});
  };

  gltf::BuiltHierarchy h = stream.instantiate(assetId, wanted, clonePred, &gotLod, &box);
  if (!h.root) {
    return loaded_ && !idChanged;
  }

  // Avoid redundant rebuild if VehicleStream returned the exact same LOD we already display
  if (loaded_ && !idChanged && gotLod == activeLod_) {
    holder->visible = true;
    return true;
  }

  clear();
  assetId_ = assetId;
  inst_ = std::move(h);
  activeLod_ = gotLod;
  loaded_ = true;

  // Ground model cleanly at Y = 0 and optionally fit scale if target physics dimensions differ
  const double minY = box[1];
  const double spanX = std::max(0.05, box[3] - box[0]);
  const double spanY = std::max(0.05, box[4] - box[1]);
  const double spanZ = std::max(0.05, box[5] - box[2]);
  double sc = 1.0;
  if (targetLWH) {
    const double tL = (*targetLWH)[0], tW = (*targetLWH)[1], tH = (*targetLWH)[2];
    if (tL > 0.2 && spanZ > 0.2) {
      const double rL = tL / spanZ;
      if (rL < 0.85 || rL > 1.15) sc = rL;
    }
    (void)tW;
    (void)tH;
    (void)spanX;
    (void)spanY;
  }
  inst_.root->scale.set(sc, sc, sc);
  if (std::abs(minY) > 0.004 && std::abs(minY) < 1.5) inst_.root->position.y = -minY * sc;

  holder->add(inst_.root);
  holder->visible = true;
  bindPivots();
  applyPaint();
  return true;
}

void ExpVehicleRig::bindPivots() {
  // Classify materials for paint recoloring & live lamp / emergency lightbar illumination
  for (const MaterialPtr& m : inst_.materials) {
    if (!m) continue;
    if (VehicleStream::isVehicleRecolorMaterial(m->name)) paintMats_.push_back(m);
    const std::string lo = lowerStr(m->name);
    if (containsAny(lo, {"headlight", "headlamp", "lamp_front", "mat_headlight"}) &&
        !containsAny(lo, {"dark_chrome", "housing", "bezel", "seal", "shroud", "dustcap"}))
      headMats_.push_back(m);
    if (containsAny(lo, {"taillight", "taillamp", "brakelight", "brake_light", "mat_tail", "mat_brake"}) &&
        !containsAny(lo, {"rotor", "disc", "caliper", "pad", "housing", "bezel", "seal"}))
      tailMats_.push_back(m);
    if (containsAny(lo, {"reverselight", "reverse_light", "backup_light"})) reverseMats_.push_back(m);
    if (containsAny(lo, {"blinker_l", "indicator_l", "turn_l"})) blinkLMats_.push_back(m);
    if (containsAny(lo, {"blinker_r", "indicator_r", "turn_r"})) blinkRMats_.push_back(m);
    if (containsAny(lo, {"blue_l", "beacon_l", "strobe_l", "bluebeacon_l"})) blueLMats_.push_back(m);
    if (containsAny(lo, {"blue_r", "beacon_r", "strobe_r", "bluebeacon_r"})) blueRMats_.push_back(m);
    if (!navScreenMat_ && containsAny(lo, {"navscreen", "nav_screen", "mfd_screen", "gps_screen", "display_screen"})) navScreenMat_ = m;
  }

  // Standard 6 car openings (support bare, *_Pivot, and *_Lid_Pivot naming from Blender models)
  doorFL_ = grabAny({"Door_FL", "Door_FL_Pivot"});
  doorFR_ = grabAny({"Door_FR", "Door_FR_Pivot"});
  doorRL_ = grabAny({"Door_RL", "Door_RL_Pivot"});
  doorRR_ = grabAny({"Door_RR", "Door_RR_Pivot"});
  hood_ = grabAny({"Hood", "Hood_Pivot", "Bonnet", "Bonnet_Pivot"});
  trunk_ = grabAny({"Trunk", "Trunk_Pivot", "Trunk_Lid_Pivot", "TrunkLid_Pivot", "TrunkLid", "Tailgate_Pivot", "Boot_Pivot", "Boot", "Hatch", "Hatch_Pivot"});

  // Truck / trailer openings & landing legs
  rearDoorL_ = grabAny({"RearDoor_L", "RearDoor_L_Pivot", "BoxDoor_L"});
  rearDoorR_ = grabAny({"RearDoor_R", "RearDoor_R_Pivot", "BoxDoor_R"});
  tailgate_ = grabAny({"Tailgate", "TrailerRamp", "RearRamp"});
  landingLegs_ = grabAny({"LandingLegs", "LandingGear", "SupportLegs"});

  // Steering & wheels (support all naming schemes across cars, emergency, trucks, and trailers)
  steerFL_ = grabAny({"Wheel_Steer_FL", "Wheel_SteerPivot_FL", "Wheel_FL_Steer", "Wheel_FL_Steer_Pivot", "FrontFork"});
  steerFR_ = grabAny({"Wheel_Steer_FR", "Wheel_SteerPivot_FR", "Wheel_FR_Steer", "Wheel_FR_Steer_Pivot"});
  for (const auto& pair : std::vector<std::initializer_list<const char*>>{
           {"Wheel_Spin_FL", "Wheel_SpinPivot_FL", "Wheel_FL_Spin", "Wheel_FL_Spin_Pivot", "Wheel_FL", "Wheel_L1"},
           {"Wheel_Spin_FR", "Wheel_SpinPivot_FR", "Wheel_FR_Spin", "Wheel_FR_Spin_Pivot", "Wheel_FR", "Wheel_R1"},
           {"Wheel_Spin_RL", "Wheel_SpinPivot_RL", "Wheel_RL_Spin", "Wheel_RL_Spin_Pivot", "Wheel_RL", "Wheel_RL1_Spin", "Wheel_L2"},
           {"Wheel_Spin_RR", "Wheel_SpinPivot_RR", "Wheel_RR_Spin", "Wheel_RR_Spin_Pivot", "Wheel_RR", "Wheel_RR1_Spin", "Wheel_R2"},
           {"Wheel_Spin_ML", "Wheel_SpinPivot_ML", "Wheel_ML_Spin", "Wheel_ML_Spin_Pivot", "Wheel_ML", "Wheel_RL2_Spin", "Wheel_L3"},
           {"Wheel_Spin_MR", "Wheel_SpinPivot_MR", "Wheel_MR_Spin", "Wheel_MR_Spin_Pivot", "Wheel_MR", "Wheel_RR2_Spin", "Wheel_R3"},
       }) {
    Pivot p = grabAny(pair);
    if (p.ok()) spinWheels_.push_back(p);
  }
  // Hide driving-school roof sign & school decals on street traffic cars (paintHex_ >= 0)
  if (paintHex_ >= 0 && inst_.root) {
    inst_.root->traverse([](Object3D& o) {
      const std::string lo = lowerStr(o.name);
      if (containsAny(lo, {"roofsign", "roof_sign", "drivingschool", "driving_school", "decal_drivesim"})) {
        o.visible = false;
      } else if (o.type == ObjectType::Mesh) {
        auto& mesh = static_cast<Mesh&>(o);
        if (mesh.material && containsAny(lowerStr(mesh.material->name), {"roof_sign", "driving_school"})) {
          o.visible = false;
        }
      }
    });
  }
  steeringWheel_ = grabAny({"SteeringWheel", "SteeringWheel_Pivot", "Handlebar"});
  navScreen_ = grabAny({"NavScreen", "NavScreen_Pivot", "MFD_Screen", "GPS_Screen"});
  stopSign_ = grabAny({"StopSign", "StopPolizei", "MatrixSign"});

  // Bus doors & ramp
  for (const char* n : {"BusDoor_1", "BusDoor_2", "BusDoor_3", "Door_Front_R", "Door_Mid_R", "Door_Rear_R"}) {
    Pivot p = grab(n);
    if (p.ok()) busDoors_.push_back(p);
  }
  busRamp_ = grabAny({"BusRamp", "WheelchairRamp"});

  // Tram doors & pantograph
  for (const char* n : {"TramDoor_1L", "TramDoor_2L", "TramDoor_3L", "TramDoor_4L", "TramDoor_L"}) {
    Pivot p = grab(n);
    if (p.ok()) tramDoorsL_.push_back(p);
  }
  for (const char* n : {"TramDoor_1R", "TramDoor_2R", "TramDoor_3R", "TramDoor_4R", "TramDoor_R"}) {
    Pivot p = grab(n);
    if (p.ok()) tramDoorsR_.push_back(p);
  }
  pantograph_ = grabAny({"Pantograph", "Pantograph_Pivot", "Panto"});

  // Cranes
  turret_ = grabAny({"Turret", "Turret_Pivot", "Slewing", "Column"});
  boom_ = grabAny({"Boom", "Boom_Pivot", "MainBoom"});
  innerBoom_ = grabAny({"InnerBoom", "InnerBoom_Pivot"});
  outerBoom_ = grabAny({"OuterBoom", "OuterBoom_Pivot"});
  trolley_ = grabAny({"Trolley", "Trolley_Pivot"});
  hook_ = grabAny({"Hook", "Hook_Pivot", "HookBlock"});
  anemometer_ = grabAny({"Anemometer", "WindRotor"});
  for (const char* n : {"BoomExt_1", "BoomExt_2", "BoomExt_3", "Tele_1", "Tele_2", "Tele_3"}) {
    Pivot p = grab(n);
    if (p.ok()) boomExts_.push_back(p);
  }
  for (const char* n : {"Outrigger_FL", "Outrigger_FR", "Outrigger_RL", "Outrigger_RR", "Outrigger_L", "Outrigger_R"}) {
    Pivot p = grab(n);
    if (p.ok()) outriggers_.push_back(p);
  }
  for (const char* n : {"Jack_FL", "Jack_FR", "Jack_RL", "Jack_RR", "Jack_L", "Jack_R"}) {
    Pivot p = grab(n);
    if (p.ok()) jacks_.push_back(p);
  }

  // Forklift
  mast_ = grabAny({"Mast", "Mast_Pivot", "OuterMast"});
  innerMast_ = grabAny({"InnerMast", "InnerMast_Pivot"});
  forks_ = grabAny({"Forks", "Carriage", "ForkCarriage"});

  // Light aircraft
  propeller_ = grabAny({"Propeller", "Propeller_Pivot", "Prop"});
  flapL_ = grabAny({"Flap_L", "Flaps_L"});
  flapR_ = grabAny({"Flap_R", "Flaps_R"});
  aileronL_ = grabAny({"Aileron_L"});
  aileronR_ = grabAny({"Aileron_R"});
  elevator_ = grabAny({"Elevator"});
  rudder_ = grabAny({"Rudder"});
}

void ExpVehicleRig::applyPaint() {
  if (paintHex_ < 0) return;
  for (const MaterialPtr& m : paintMats_) {
    if (m) m->color.setHex(paintHex_);
  }
}

void ExpVehicleRig::setPaint(int hex) {
  if (hex == paintHex_) return;
  paintHex_ = hex;
  applyPaint();
}

void ExpVehicleRig::setWheels(const std::vector<double>& steer, const std::vector<double>& spin, const std::vector<double>& y) {
  if (!active()) return;
  if (steerFL_.ok() && !steer.empty()) {
    Quaternion q;
    q.setFromAxisAngle(Vector3(0, 1, 0), -steer[0]);
    steerFL_.g->quaternion.copy(steerFL_.baseQuat).multiply(q);
  }
  if (steerFR_.ok() && steer.size() > 1) {
    Quaternion q;
    q.setFromAxisAngle(Vector3(0, 1, 0), -steer[1]);
    steerFR_.g->quaternion.copy(steerFR_.baseQuat).multiply(q);
  }
  for (size_t i = 0; i < spinWheels_.size(); i++) {
    const size_t src = i < spin.size() ? i : (spin.size() >= 4 ? (2 + (i % 2)) : 0);
    if (src >= spin.size()) continue;
    Quaternion q;
    q.setFromAxisAngle(Vector3(1, 0, 0), -spin[src]);
    spinWheels_[i].g->quaternion.copy(spinWheels_[i].baseQuat).multiply(q);
    if (src < y.size() && y[src] > 0.05) {
      // Preserve gentle suspension bounce relative to rest hub height
      const double restY = spinWheels_[i].basePos.y;
      if (restY > 0.05) spinWheels_[i].g->position.y = restY + std::clamp(y[src] - restY, -0.14, 0.14);
    }
  }
}

void ExpVehicleRig::setSteeringWheel(double angleRad) {
  if (!active() || !steeringWheel_.ok()) return;
  Quaternion q;
  q.setFromAxisAngle(Vector3(0, 0, 1), -angleRad);
  steeringWheel_.g->quaternion.copy(steeringWheel_.baseQuat).multiply(q);
}

void ExpVehicleRig::setLamps(bool low, bool high, bool brake, bool reverse, bool left, bool right) {
  if (!active()) return;
  for (const MaterialPtr& m : headMats_) {
    m->emissive.setHex(high ? 0xffffff : 0xfff0c8);
    m->emissiveIntensity = high ? 2.2 : (low ? 1.15 : 0.0);
  }
  for (const MaterialPtr& m : tailMats_) {
    m->emissive.setHex(brake ? 0xff2818 : 0xb0100c);
    m->emissiveIntensity = brake ? 1.9 : (low || high ? 0.65 : 0.0);
  }
  for (const MaterialPtr& m : reverseMats_) {
    m->emissive.setHex(0xffffff);
    m->emissiveIntensity = reverse ? 1.4 : 0.0;
  }
  for (const MaterialPtr& m : blinkLMats_) {
    m->emissive.setHex(0xff9800);
    m->emissiveIntensity = left ? 1.8 : 0.0;
  }
  for (const MaterialPtr& m : blinkRMats_) {
    m->emissive.setHex(0xff9800);
    m->emissiveIntensity = right ? 1.8 : 0.0;
  }
}

void ExpVehicleRig::setEmergencyFlash(bool on, double time, bool stopSign) {
  if (!active()) return;
  // Authentic German double-flash LED/strobe pattern alternating left & right halves
  const double phase = std::fmod(time * 2.2, 1.0);
  const bool leftFlash = on && ((phase >= 0.0 && phase < 0.12) || (phase >= 0.18 && phase < 0.30));
  const bool rightFlash = on && ((phase >= 0.50 && phase < 0.62) || (phase >= 0.68 && phase < 0.80));
  for (const MaterialPtr& m : blueLMats_) {
    m->emissive.setHex(0x2878ff);
    m->emissiveIntensity = leftFlash ? 2.8 : 0.0;
  }
  for (const MaterialPtr& m : blueRMats_) {
    m->emissive.setHex(0x2878ff);
    m->emissiveIntensity = rightFlash ? 2.8 : 0.0;
  }
  if (stopSign_.ok()) {
    stopSign_.g->visible = stopSign;
  }
}

void ExpVehicleRig::setCarOpenings(const std::vector<double>& values) {
  if (!active()) return;
  const auto val = [&](size_t i) { return i < values.size() ? std::clamp(values[i], 0.0, 1.0) : 0.0; };
  const auto rotAxis = [](const Pivot& p, const Vector3& axis, double angle) {
    if (!p.ok()) return;
    Quaternion q;
    q.setFromAxisAngle(axis, angle);
    p.g->quaternion.copy(p.baseQuat).multiply(q);
  };
  // fl, fr, rl, rr, bonnet, boot
  rotAxis(doorFL_, Vector3(0, 1, 0), -val(0) * 1.13);  // ~65 deg outward left
  rotAxis(doorFR_, Vector3(0, 1, 0), +val(1) * 1.13);  // ~65 deg outward right
  rotAxis(doorRL_, Vector3(0, 1, 0), -val(2) * 1.13);
  rotAxis(doorRR_, Vector3(0, 1, 0), +val(3) * 1.13);
  rotAxis(hood_, Vector3(1, 0, 0), +val(4) * 0.84);    // ~48 deg lift up
  rotAxis(trunk_, Vector3(1, 0, 0), -val(5) * 1.10);   // ~63 deg lift up
}

void ExpVehicleRig::setRearDoors(double open) {
  if (!active()) return;
  const double u = std::clamp(open, 0.0, 1.0);
  if (rearDoorL_.ok()) {
    Quaternion q;
    q.setFromAxisAngle(Vector3(0, 1, 0), -u * PI * 1.48);  // 266 deg flat against box side
    rearDoorL_.g->quaternion.copy(rearDoorL_.baseQuat).multiply(q);
  }
  if (rearDoorR_.ok()) {
    Quaternion q;
    q.setFromAxisAngle(Vector3(0, 1, 0), +u * PI * 1.48);
    rearDoorR_.g->quaternion.copy(rearDoorR_.baseQuat).multiply(q);
  }
  if (tailgate_.ok()) {
    Quaternion q;
    q.setFromAxisAngle(Vector3(1, 0, 0), +u * (PI * 0.52));
    tailgate_.g->quaternion.copy(tailgate_.baseQuat).multiply(q);
  }
}

void ExpVehicleRig::setLandingLegs(double down) {
  if (!active() || !landingLegs_.ok()) return;
  landingLegs_.g->position.y = landingLegs_.basePos.y - std::clamp(down, 0.0, 1.0) * 0.42;
}

void ExpVehicleRig::setBusDoors(double open, double ramp) {
  if (!active()) return;
  const double u = std::clamp(open, 0.0, 1.0);
  for (size_t i = 0; i < busDoors_.size(); i++) {
    const double dir = (i % 2 == 0) ? -1.0 : 1.0;
    busDoors_[i].g->position.x = busDoors_[i].basePos.x + u * 0.14;
    busDoors_[i].g->position.z = busDoors_[i].basePos.z + dir * u * 0.52;
  }
  if (busRamp_.ok()) {
    const double r = std::clamp(ramp, 0.0, 1.0);
    busRamp_.g->visible = r > 0.02;
    busRamp_.g->position.x = busRamp_.basePos.x + r * 0.82;
  }
}

void ExpVehicleRig::setTramState(double doorsOpen, double pantoUp) {
  if (!active()) return;
  const double d = std::clamp(doorsOpen, 0.0, 1.0);
  for (size_t i = 0; i < tramDoorsL_.size(); i++) {
    const double dir = (i % 2 == 0) ? -1.0 : 1.0;
    tramDoorsL_[i].g->position.x = tramDoorsL_[i].basePos.x - d * 0.09;
    tramDoorsL_[i].g->position.z = tramDoorsL_[i].basePos.z + dir * d * 0.55;
  }
  for (size_t i = 0; i < tramDoorsR_.size(); i++) {
    const double dir = (i % 2 == 0) ? -1.0 : 1.0;
    tramDoorsR_[i].g->position.x = tramDoorsR_[i].basePos.x + d * 0.09;
    tramDoorsR_[i].g->position.z = tramDoorsR_[i].basePos.z + dir * d * 0.55;
  }
  if (pantograph_.ok()) {
    const double p = std::clamp(pantoUp, 0.0, 1.0);
    pantograph_.g->scale.y = 0.25 + 0.75 * p;
  }
}

void ExpVehicleRig::setCraneState(const std::string& type, const ExpCranePose& p) {
  if (!active()) return;
  if (turret_.ok()) {
    Quaternion q;
    q.setFromAxisAngle(Vector3(0, 1, 0), p.slew);
    turret_.g->quaternion.copy(turret_.baseQuat).multiply(q);
  }
  if (type == "tower") {
    if (trolley_.ok()) trolley_.g->position.z = -p.trolley;
    if (anemometer_.ok()) anemometer_.g->rotation.y = p.anemometer;
  } else if (type == "mobile") {
    if (boom_.ok()) {
      Quaternion q;
      q.setFromAxisAngle(Vector3(1, 0, 0), p.luff);
      boom_.g->quaternion.copy(boom_.baseQuat).multiply(q);
    }
    for (size_t i = 0; i < boomExts_.size(); i++) {
      boomExts_[i].g->position.z = boomExts_[i].basePos.z - p.tele * 8.1 * static_cast<double>(i + 1);
    }
  } else if (type == "loader") {
    if (innerBoom_.ok()) {
      Quaternion q;
      q.setFromAxisAngle(Vector3(1, 0, 0), p.inner);
      innerBoom_.g->quaternion.copy(innerBoom_.baseQuat).multiply(q);
    }
    if (outerBoom_.ok()) {
      Quaternion q;
      q.setFromAxisAngle(Vector3(1, 0, 0), p.outer);
      outerBoom_.g->quaternion.copy(outerBoom_.baseQuat).multiply(q);
    }
    for (size_t i = 0; i < boomExts_.size(); i++) {
      boomExts_[i].g->position.z = boomExts_[i].basePos.z - p.ext * 1.75 * static_cast<double>(i + 1);
    }
  }
  for (size_t i = 0; i < outriggers_.size() && i < 4; i++) {
    const double side = (i % 2 == 0) ? -1.0 : 1.0;
    outriggers_[i].g->position.x = outriggers_[i].basePos.x + side * p.beams[i] * (type == "loader" ? 1.4 : 1.8);
  }
  for (size_t i = 0; i < jacks_.size() && i < 4; i++) {
    jacks_[i].g->position.y = jacks_[i].basePos.y - p.jacks[i];
  }
}

void ExpVehicleRig::setForkliftState(double lift, double tilt, double sideShift, double steer, double wheelSpin) {
  if (!active()) return;
  if (mast_.ok()) {
    Quaternion q;
    q.setFromAxisAngle(Vector3(1, 0, 0), tilt);
    mast_.g->quaternion.copy(mast_.baseQuat).multiply(q);
  }
  if (innerMast_.ok()) innerMast_.g->position.y = innerMast_.basePos.y + std::max(0.0, lift * 0.5);
  if (forks_.ok()) {
    forks_.g->position.y = forks_.basePos.y + std::max(0.0, lift);
    forks_.g->position.x = forks_.basePos.x + sideShift;
  }
  setWheels({steer, steer}, {wheelSpin, wheelSpin, wheelSpin, wheelSpin});
}

void ExpVehicleRig::setPlaneState(double propAngle, double flapsDeg, double aileron, double elevator, double rudder) {
  if (!active()) return;
  const auto rot = [](const Pivot& p, const Vector3& ax, double a) {
    if (!p.ok()) return;
    Quaternion q;
    q.setFromAxisAngle(ax, a);
    p.g->quaternion.copy(p.baseQuat).multiply(q);
  };
  rot(propeller_, Vector3(0, 0, 1), propAngle);
  const double flapRad = flapsDeg * PI / 180.0;
  rot(flapL_, Vector3(1, 0, 0), -flapRad);
  rot(flapR_, Vector3(1, 0, 0), -flapRad);
  rot(aileronL_, Vector3(1, 0, 0), -aileron);
  rot(aileronR_, Vector3(1, 0, 0), +aileron);
  rot(elevator_, Vector3(1, 0, 0), +elevator);
  rot(rudder_, Vector3(0, 1, 0), +rudder);
}

void ExpVehicleRig::bindNavScreen(const TexturePtr& liveTex, bool live) {
  if (!active() || !liveTex) return;
  if (!navScreenMat_ && navScreen_.ok()) {
    navScreen_.g->traverse([&](Object3D& o) {
      if (o.type == ObjectType::Mesh && !navScreenMat_) {
        auto& mesh = static_cast<Mesh&>(o);
        mesh.material = basic({.color = 0xffffff, .map = liveTex});
        mesh.material->name = "NavScreen";
        navScreenMat_ = mesh.material;
      }
    });
  }
  if (navScreenMat_) {
    navScreenMat_->map = liveTex;
    navScreenMat_->emissive.setHex(live ? 0xffffff : 0x444444);
    navScreenMat_->emissiveMap = liveTex;
    navScreenMat_->emissiveIntensity = live ? 0.9 : 0.2;
    navScreenMat_->needsUpdate();
    hasNavBound_ = true;
  }
}

void ExpVehicleRig::setOpacity(double opacity) {
  if (!active()) return;
  const double op = std::clamp(opacity, 0.2, 1.0);
  const bool trans = op < 0.99;
  for (const MaterialPtr& m : inst_.materials) {
    if (!m || m == navScreenMat_) continue;
    const std::string lo = lowerStr(m->name);
    if (containsAny(lo, {"glass", "window", "lens", "screen", "gauge", "dial", "mirror", "lamp", "light"})) continue;
    m->transparent = trans;
    m->opacity = op;
  }
}

}  // namespace fs
