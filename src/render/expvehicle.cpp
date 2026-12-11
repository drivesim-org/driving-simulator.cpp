// SPDX-License-Identifier: AGPL-3.0-only
#include "render/expvehicle.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <limits>

#include "engine/geometries.h"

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

/** Shared soft radial glow texture for exterior turn signals, reverse lights, and brake lamps. */
const TexturePtr& lampGlowTexture() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 64;
    std::vector<uint8_t> px(S * S * 4);
    for (int y = 0; y < S; y++) {
      for (int x = 0; x < S; x++) {
        const double u = (x + 0.5) / S * 2.0 - 1.0;
        const double v = (y + 0.5) / S * 2.0 - 1.0;
        const double r = std::hypot(u, v);
        const double core = std::exp(-r * r * 6.5);
        const double halo = std::pow(std::max(0.0, 1.0 - r), 2.8) * 0.65;
        const double a = std::clamp(core + halo, 0.0, 1.0);
        const size_t i = static_cast<size_t>((y * S + x) * 4);
        px[i] = 255;
        px[i + 1] = 255;
        px[i + 2] = 255;
        px[i + 3] = static_cast<uint8_t>(std::lround(a * 255.0));
      }
    }
    auto t = dataTexture(std::move(px), S, S);
    t->minFilter = Filter::Linear;
    t->magFilter = Filter::Linear;
    t->needsUpdate();
    return t;
  }());
  return *tex;
}

struct LocalBox {
  double x0 = 1e9, y0 = 1e9, z0 = 1e9;
  double x1 = -1e9, y1 = -1e9, z1 = -1e9;
  bool valid() const { return x1 >= x0 && y1 >= y0 && z1 >= z0; }
  void expand(const Vector3& p) {
    x0 = std::min(x0, p.x);
    y0 = std::min(y0, p.y);
    z0 = std::min(z0, p.z);
    x1 = std::max(x1, p.x);
    y1 = std::max(y1, p.y);
    z1 = std::max(z1, p.z);
  }
};

/** Compute bounding box of `mesh` in `root`'s local coordinate space. */
LocalBox meshBoxInRoot(const Mesh& mesh, const Matrix4& invRoot) {
  LocalBox b;
  if (!mesh.geometry) return b;
  const AttrPtr pos = mesh.geometry->position();
  if (!pos || pos->count() == 0) return b;
  Matrix4 rel;
  rel.multiplyMatrices(invRoot, mesh.matrixWorld);
  Vector3 v;
  for (size_t i = 0; i < pos->count(); i++) {
    v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(rel);
    b.expand(v);
  }
  return b;
}

bool wantsRoadLamps(const std::string& assetId) {
  const std::string lo = lowerStr(assetId);
  return !containsAny(lo, {"crane", "forklift", "plane", "motorcycle", "tram", "excavator", "roller", "bauwagen", "pallet", "cutaway", "human", "umbrella"});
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
  navOverlayMesh_.reset();
  clusterOverlayMesh_.reset();
  hazardBtnMesh_.reset();
  hazardBtnMat_.reset();
  lampOverlayGroup_.reset();
  blinkLObjs_.clear();
  blinkRObjs_.clear();
  reverseObjs_.clear();
  tailObjs_.clear();
  brakeObjs_.clear();
  tailOverlayMat_.reset();
  tailHaloMat_.reset();
  brakeOverlayMat_.reset();
  brakeHaloMat_.reset();
  hubWheels_.clear();
  spinWheels_.clear();
  busDoors_.clear();
  tramLeaves_.clear();
  tramSteps_.clear();
  boomExts_.clear();
  outriggers_.clear();
  jacks_.clear();
  doorFL_ = doorFR_ = doorRL_ = doorRR_ = hood_ = trunk_ = {};
  rearDoorL_ = rearDoorR_ = tailgate_ = landingLegs_ = {};
  steerFL_ = steerFR_ = steerRL_ = steerRR_ = {};
  bikeSteer_ = bikeSprocket_ = bikeCrank_ = {};
  steeringWheel_ = navScreen_ = stopSign_ = {};
  busRamp_ = pantograph_ = pantoLower_ = pantoUpper_ = pantoHead_ = {};
  turret_ = boom_ = innerBoom_ = outerBoom_ = luffCyl_ = luffRod_ = trolley_ = hook_ = anemometer_ = {};
  mast_ = innerMast_ = forks_ = sideshift_ = {};
  propeller_ = propCrank_ = flapL_ = flapR_ = aileronL_ = aileronR_ = elevator_ = rudder_ = {};
  planeNoseSteer_ = planeYokeL_ = planeYokeR_ = {};
  planeWheelSpins_ = {};
  loaded_ = false;
  hasNavBound_ = false;
  rootScale_ = 1.0;
  rootOffsetY_ = 0.0;
  localBox_ = {0, 0, 0, 0, 0, 0};
  hasMirrorL_ = false;
  hasMirrorR_ = false;
  mirrorBoxL_ = {0, 0, 0, 0, 0, 0};
  mirrorBoxR_ = {0, 0, 0, 0, 0, 0};
  mirrorOcclL_.clear();
  mirrorOcclR_.clear();
  hasDashTop_ = false;
  dashTopY_ = 0.0;
  buildId_++;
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
    return containsAny(lo, {"headlight", "headlamp", "projector_lens", "taillight", "brake", "reverse", "blinker", "indicator", "amber_bulb", "beacon", "blue", "strobe", "navscreen", "mfd_screen", "comand_screen", "gauge_cluster", "screen", "display"});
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
  rootScale_ = sc;
  rootOffsetY_ = 0.0;
  localBox_ = box;
  if (std::abs(minY) > 0.004 && std::abs(minY) < 1.5) {
    rootOffsetY_ = -minY * sc;
    inst_.root->position.y = rootOffsetY_;
  }

  holder->add(inst_.root);
  holder->visible = true;
  bindPivots();
  applyPaint();
  buildId_++;
  return true;
}

void ExpVehicleRig::bindPivots() {
  // Classify materials for paint recoloring & live lamp / emergency lightbar illumination
  for (const MaterialPtr& m : inst_.materials) {
    if (!m) continue;
    if (VehicleStream::isVehicleRecolorMaterial(m->name)) paintMats_.push_back(m);
    const std::string lo = lowerStr(m->name);
    if (containsAny(lo, {"headlight", "headlamp", "lamp_front", "mat_headlight", "projector_lens"}) &&
        !containsAny(lo, {"dark_chrome", "housing", "bezel", "seal", "shroud", "dustcap", "glass_headlight"}))
      headMats_.push_back(m);
    if (containsAny(lo, {"taillight_red", "taillight_reflector", "taillamp", "brakelight", "brake_light", "mat_tail", "mat_brake"}) &&
        !containsAny(lo, {"rotor", "disc", "caliper", "pad", "housing", "bezel", "seal"}))
      tailMats_.push_back(m);
    if (containsAny(lo, {"reverselight", "reverse_light", "backup_light", "taillight_clear"})) reverseMats_.push_back(m);
    if (containsAny(lo, {"blinker_l", "indicator_l", "turn_l"})) blinkLMats_.push_back(m);
    if (containsAny(lo, {"blinker_r", "indicator_r", "turn_r"})) blinkRMats_.push_back(m);
    if (containsAny(lo, {"blue_l", "beacon_l", "strobe_l", "bluebeacon_l"})) blueLMats_.push_back(m);
    if (containsAny(lo, {"blue_r", "beacon_r", "strobe_r", "bluebeacon_r"})) blueRMats_.push_back(m);
    if (!navScreenMat_ && containsAny(lo, {"navscreen", "nav_screen", "mfd_screen", "comand_screen", "gps_screen", "display_screen"})) navScreenMat_ = m;
  }

  // Scan instantiated hierarchy in root-local coordinates for per-side lamp bulbs, lamp bounds, mirrors, NavScreen, and GaugeCluster
  LocalBox frontTurnL, frontTurnR, rearAmberBox, rearClearBox, rearRedBox, headLBox, headRBox;
  LocalBox navBox, clusterBox, mirrorLBox, mirrorRBox, dashBox;
  if (inst_.root) {
    inst_.root->updateMatrixWorld(true);
    Matrix4 invRoot = inst_.root->matrixWorld.clone().invert();
    inst_.root->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      auto& mesh = static_cast<Mesh&>(o);
      if (!mesh.material) return;
      const std::string matLo = lowerStr(mesh.material->name);
      const std::string parentLo = o.parent ? lowerStr(o.parent->name) : lowerStr(o.name);
      const std::string selfLo = lowerStr(o.name);
      const std::string nodeLo = parentLo + " " + selfLo;

      // 2.7.2: Detect static GLB side mirror glass & housing assemblies so live mirrors seat cleanly and never get occluded
      if (containsAny(nodeLo, {"mirror"}) && !containsAny(nodeLo, {"beacon", "reflectormirror"})) {
        const bool isLeft = containsAny(nodeLo, {"_fl_", "mirror_l", "_l_", "head_l", "left"});
        const bool isRight = containsAny(nodeLo, {"_fr_", "mirror_r", "_r_", "head_r", "right"});
        if (containsAny(nodeLo, {"mirror_glass"}) || (matLo == "mirror_chrome" && containsAny(nodeLo, {"mirror_head"}))) {
          const LocalBox b = meshBoxInRoot(mesh, invRoot);
          if (b.valid()) {
            const double cx = (b.x0 + b.x1) * 0.5;
            if (isLeft || (!isRight && cx < 0)) {
              mirrorLBox.expand(Vector3(b.x0, b.y0, b.z0));
              mirrorLBox.expand(Vector3(b.x1, b.y1, b.z1));
              o.visible = false;  // Hide static flat chrome glass so the live reflective Mirror::mesh fills the bezel
            } else if (isRight || cx > 0) {
              mirrorRBox.expand(Vector3(b.x0, b.y0, b.z0));
              mirrorRBox.expand(Vector3(b.x1, b.y1, b.z1));
              o.visible = false;
            }
          }
        } else if (isLeft) {
          mirrorOcclL_.push_back(&o);
        } else if (isRight) {
          mirrorOcclR_.push_back(&o);
        }
      }

      if (matLo == "interior_dash_top" && !containsAny(nodeLo, {"door_", "steeringwheel", "trunk_"})) {
        const LocalBox b = meshBoxInRoot(mesh, invRoot);
        if (b.valid()) {
          dashBox.expand(Vector3(b.x0, b.y0, b.z0));
          dashBox.expand(Vector3(b.x1, b.y1, b.z1));
        }
      }

      // Per-side cloning for shared amber front turn bulbs (e.g. Headlight_Turn_Bulb_L / R)
      if (containsAny(parentLo, {"turn_bulb", "turn_lens", "blinker", "indicator"}) && (containsAny(parentLo, {"_l", "left"}) || containsAny(parentLo, {"_r", "right"}))) {
        const bool isLeft = containsAny(parentLo, {"_l", "left"});
        MaterialPtr cloned = mesh.material->clone();
        cloned->patch = mesh.material->patch;
        mesh.material = cloned;
        if (isLeft) blinkLMats_.push_back(cloned);
        else blinkRMats_.push_back(cloned);
        const LocalBox b = meshBoxInRoot(mesh, invRoot);
        if (b.valid()) {
          if (isLeft) frontTurnL = b;
          else frontTurnR = b;
        }
      } else if (matLo == "amber_bulb") {
        const LocalBox b = meshBoxInRoot(mesh, invRoot);
        if (b.valid() && (b.z0 + b.z1) * 0.5 > 0.4) rearAmberBox = b;
      } else if (containsAny(matLo, {"taillight_clear", "reverselight", "reverse_light"})) {
        const LocalBox b = meshBoxInRoot(mesh, invRoot);
        if (b.valid() && (b.z0 + b.z1) * 0.5 > 0.4) rearClearBox = b;
      } else if (containsAny(matLo, {"taillight_red", "taillight_reflector"})) {
        const LocalBox b = meshBoxInRoot(mesh, invRoot);
        if (b.valid() && (b.z0 + b.z1) * 0.5 > 0.4) {
          rearRedBox.expand(Vector3(b.x0, b.y0, b.z0));
          rearRedBox.expand(Vector3(b.x1, b.y1, b.z1));
        }
      } else if (containsAny(matLo, {"projector_lens", "glass_headlight"})) {
        const LocalBox b = meshBoxInRoot(mesh, invRoot);
        if (b.valid() && (b.z0 + b.z1) * 0.5 < -0.5) {
          const double cx = (b.x0 + b.x1) * 0.5;
          if (cx < -0.1) headLBox = b;
          else if (cx > 0.1) headRBox = b;
        }
      }

      if (containsAny(matLo, {"mfd_screen", "comand_screen", "navscreen", "nav_screen", "gps_screen"})) {
        const LocalBox b = meshBoxInRoot(mesh, invRoot);
        if (b.valid()) navBox = b;
      }
      if (containsAny(matLo, {"gauge_cluster", "instrument_cluster", "cluster_face"})) {
        const LocalBox b = meshBoxInRoot(mesh, invRoot);
        if (b.valid()) clusterBox = b;
      }
    });
  }

  // Store side mirror glass boxes & dashboard top in `holder` space (scaled + grounded)
  const auto toHolderBox = [&](const LocalBox& b) -> std::array<double, 6> {
    return {b.x0 * rootScale_, b.y0 * rootScale_ + rootOffsetY_, b.z0 * rootScale_,
            b.x1 * rootScale_, b.y1 * rootScale_ + rootOffsetY_, b.z1 * rootScale_};
  };
  if (mirrorLBox.valid()) {
    mirrorBoxL_ = toHolderBox(mirrorLBox);
    hasMirrorL_ = true;
  }
  if (mirrorRBox.valid()) {
    mirrorBoxR_ = toHolderBox(mirrorRBox);
    hasMirrorR_ = true;
  }
  if (dashBox.valid()) {
    dashTopY_ = dashBox.y1 * rootScale_ + rootOffsetY_;
    hasDashTop_ = true;
  }

  // Build crisp upright lower-stack MFD overlay (tilted cleanly back toward driver's face) + glowing interior hazard button
  if (navBox.valid() && inst_.root) {
    const double w = std::max(0.12, navBox.x1 - navBox.x0);
    const double dy = std::max(0.05, navBox.y1 - navBox.y0);
    const double dz = std::max(0.0, navBox.z1 - navBox.z0);
    const double h = std::hypot(dy, dz);
    const double tilt = std::atan2(dz, dy);
    navOverlayMesh_ = make<Mesh>(planeGeometry(w, h), basic({.color = Color(0xffffff), .side = Side::Double, .toneMapped = false}));
    navOverlayMesh_->name = "exp_nav_screen";
    // Center console slopes backward toward the bottom (+z at bottom, -z at top), so +tilt faces upward toward the driver's eyes!
    navOverlayMesh_->position.set((navBox.x0 + navBox.x1) * 0.5, (navBox.y0 + navBox.y1) * 0.5, (navBox.z0 + navBox.z1) * 0.5 + 0.008);
    navOverlayMesh_->rotation.x = +tilt;
    navOverlayMesh_->renderOrder = 3;
    inst_.root->add(navOverlayMesh_);

    // Illuminated red hazard triangle button just above the MFD bezel (pulses in cockpit when hazard is active)
    hazardBtnMat_ = basic({.color = Color(0x551212), .side = Side::Double, .toneMapped = false});
    hazardBtnMesh_ = make<Mesh>(planeGeometry(0.028, 0.018), hazardBtnMat_);
    hazardBtnMesh_->name = "exp_hazard_button";
    hazardBtnMesh_->position.set((navBox.x0 + navBox.x1) * 0.5, navBox.y1 + 0.022, navBox.z0 + 0.008);
    hazardBtnMesh_->rotation.x = +tilt;
    hazardBtnMesh_->renderOrder = 3;
    inst_.root->add(hazardBtnMesh_);
  }

  // Build crisp upright live instrument cluster overlay (shows live speedo, RPM, blinking green turn arrows, gear R, high-beam)
  if (clusterBox.valid() && inst_.root) {
    const double w = std::max(0.18, clusterBox.x1 - clusterBox.x0);
    const double dy = std::max(0.06, clusterBox.y1 - clusterBox.y0);
    const double dz = std::max(0.0, clusterBox.z1 - clusterBox.z0);
    const double h = std::hypot(dy, dz);
    const double tilt = std::atan2(dz, dy);
    clusterOverlayMesh_ = make<Mesh>(planeGeometry(w, h), basic({.color = Color(0xffffff), .side = Side::Double, .toneMapped = false}));
    clusterOverlayMesh_->name = "exp_gauge_cluster";
    clusterOverlayMesh_->position.set((clusterBox.x0 + clusterBox.x1) * 0.5, (clusterBox.y0 + clusterBox.y1) * 0.5 - 0.005, clusterBox.z1 + 0.018);
    clusterOverlayMesh_->rotation.x = -tilt;
    clusterOverlayMesh_->renderOrder = 3;
    inst_.root->add(clusterOverlayMesh_);
  }

  // Build organic glowing 3D bulb cores & radial halos for turn signals, reverse, and brake/tail lamps (unmistakably visible day & night across all LODs)
  if (inst_.root && wantsRoadLamps(assetId_)) {
    lampOverlayGroup_ = make<Group>();
    lampOverlayGroup_->name = "exp_lamp_overlays";
    inst_.root->add(lampOverlayGroup_);

    const double minX = localBox_[0], maxX = localBox_[3];
    const double minY = localBox_[1], maxY = localBox_[4];
    const double minZ = localBox_[2], maxZ = localBox_[5];
    const double halfW = std::max(0.65, (maxX - minX) * 0.5);
    const double bodyH = std::max(1.1, maxY - minY);
    const double zFront = minZ < -0.5 ? minZ : -2.15;
    const double zRear = maxZ > 0.5 ? maxZ : 2.15;

    const auto makeGlowMat = [](int hex, double opacity, bool additive) {
      MaterialPtr m = spriteMaterial({.color = Color(hex), .map = lampGlowTexture(), .transparent = true, .opacity = opacity, .depthWrite = false});
      m->blending = additive ? Blending::Additive : Blending::Normal;
      m->toneMapped = false;
      return m;
    };

    // Dual-layer bulb sprite: saturated inner core (readable even against bright white paint in daylight) + additive radial bloom halo
    const auto addLampPair = [&](std::vector<ObjectPtr>& list, double x, double y, double z, double coreW, double coreH, double rotY, int coreHex, int haloHex, double haloSize) {
      const double nx = std::sin(rotY), nz = std::cos(rotY);
      auto core = make<Sprite>(makeGlowMat(coreHex, 0.96, false));
      core->position.set(x + nx * 0.015, y, z + nz * 0.015);
      core->scale.set(coreW, coreH, 1.0);
      core->renderOrder = 4;
      core->visible = false;
      lampOverlayGroup_->add(core);
      list.push_back(core);

      auto halo = make<Sprite>(makeGlowMat(haloHex, 0.86, true));
      halo->position.set(x + nx * 0.032, y, z + nz * 0.032);
      halo->scale.set(haloSize, haloSize, 1.0);
      halo->renderOrder = 5;
      halo->visible = false;
      lampOverlayGroup_->add(halo);
      list.push_back(halo);
    };

    // Front-L / Front-R turn signals
    const double fTurnLX = frontTurnL.valid() ? (frontTurnL.x0 + frontTurnL.x1) * 0.5 : -halfW * 0.68;
    const double fTurnRX = frontTurnR.valid() ? (frontTurnR.x0 + frontTurnR.x1) * 0.5 : halfW * 0.68;
    const double fTurnY = frontTurnL.valid() ? (frontTurnL.y0 + frontTurnL.y1) * 0.5 : (headLBox.valid() ? (headLBox.y0 + headLBox.y1) * 0.5 : minY + bodyH * 0.44);
    const double fTurnZL = frontTurnL.valid() ? (frontTurnL.z0 - 0.010) : ((headLBox.valid() ? headLBox.z0 : zFront) - 0.010);
    const double fTurnZR = frontTurnR.valid() ? (frontTurnR.z0 - 0.010) : fTurnZL;
    addLampPair(blinkLObjs_, fTurnLX, fTurnY, fTurnZL, 0.14, 0.12, PI, 0xffaa00, 0xff8c00, 0.38);
    addLampPair(blinkRObjs_, fTurnRX, fTurnY, fTurnZR, 0.14, 0.12, PI, 0xffaa00, 0xff8c00, 0.38);

    // Side fender / mirror turn repeaters (visible from 3/4 and side views!)
    const double sideY = minY + bodyH * 0.50;
    const double sideZ = zFront * 0.38;
    addLampPair(blinkLObjs_, -halfW - 0.006, sideY, sideZ, 0.085, 0.055, -PI * 0.5, 0xffa800, 0xff8800, 0.22);
    addLampPair(blinkRObjs_, halfW + 0.006, sideY, sideZ, 0.085, 0.055, PI * 0.5, 0xffa800, 0xff8800, 0.22);

    // Rear-L / Rear-R turn signals (centered cleanly inside amber lens strip)
    const double rLampZ = rearRedBox.valid() ? (rearRedBox.z0 * 0.14 + rearRedBox.z1 * 0.86 + 0.008) : (zRear + 0.010);
    const double rTurnX = rearAmberBox.valid() ? std::max(0.42, rearAmberBox.x1 - 0.085) : halfW * 0.72;
    const double rTurnY = rearAmberBox.valid() ? (rearAmberBox.y0 + rearAmberBox.y1) * 0.5 : (rearRedBox.valid() ? (rearRedBox.y0 + rearRedBox.y1) * 0.55 : minY + bodyH * 0.52);
    const double rTurnZ = rearAmberBox.valid() ? (rearAmberBox.z1 + 0.008) : rLampZ;
    addLampPair(blinkLObjs_, -rTurnX, rTurnY, rTurnZ, 0.15, 0.10, 0.0, 0xffaa00, 0xff8800, 0.38);
    addLampPair(blinkRObjs_, rTurnX, rTurnY, rTurnZ, 0.15, 0.10, 0.0, 0xffaa00, 0xff8800, 0.38);

    // Rear-L / Rear-R bright white reverse lights (inboard of amber turn indicator inside clear strip)
    const double revX = rearClearBox.valid() ? std::max(0.35, rearClearBox.x1 - 0.145) : halfW * 0.60;
    const double revY = rearClearBox.valid() ? (rearClearBox.y0 + rearClearBox.y1) * 0.5 : rTurnY;
    const double revZ = rearClearBox.valid() ? (rearClearBox.z1 + 0.010) : (rLampZ + 0.004);
    addLampPair(reverseObjs_, -revX, revY, revZ, 0.15, 0.10, 0.0, 0xffffff, 0xeef6ff, 0.40);
    addLampPair(reverseObjs_, revX, revY, revZ, 0.15, 0.10, 0.0, 0xffffff, 0xeef6ff, 0.40);

    // Rear tail running lamps & intense brake lamps + subtle parcel-shelf 3rd brake light glow (CHMSL)
    const double rBrakeX = rearRedBox.valid() ? std::max(0.42, rearRedBox.x1 - 0.125) : halfW * 0.70;
    const double rBrakeY = rearRedBox.valid() ? (rearRedBox.y0 * 0.35 + rearRedBox.y1 * 0.65) : rTurnY + 0.05;
    tailOverlayMat_ = makeGlowMat(0xd41414, 0.78, false);
    tailHaloMat_ = makeGlowMat(0xff1e14, 0.52, true);
    brakeOverlayMat_ = makeGlowMat(0xff2014, 0.96, false);
    brakeHaloMat_ = makeGlowMat(0xff2818, 0.90, true);
    for (double sg : {-1.0, 1.0}) {
      auto tCore = make<Sprite>(tailOverlayMat_);
      tCore->position.set(sg * rBrakeX, rBrakeY, rLampZ + 0.015);
      tCore->scale.set(0.16, 0.11, 1.0);
      tCore->renderOrder = 4;
      tCore->visible = false;
      lampOverlayGroup_->add(tCore);
      tailObjs_.push_back(tCore);

      auto tHalo = make<Sprite>(tailHaloMat_);
      tHalo->position.set(sg * rBrakeX, rBrakeY, rLampZ + 0.032);
      tHalo->scale.set(0.32, 0.32, 1.0);
      tHalo->renderOrder = 5;
      tHalo->visible = false;
      lampOverlayGroup_->add(tHalo);
      tailObjs_.push_back(tHalo);

      auto bCore = make<Sprite>(brakeOverlayMat_);
      bCore->position.set(sg * rBrakeX, rBrakeY, rLampZ + 0.018);
      bCore->scale.set(0.20, 0.14, 1.0);
      bCore->renderOrder = 4;
      bCore->visible = false;
      lampOverlayGroup_->add(bCore);
      brakeObjs_.push_back(bCore);

      auto bHalo = make<Sprite>(brakeHaloMat_);
      bHalo->position.set(sg * rBrakeX, rBrakeY, rLampZ + 0.038);
      bHalo->scale.set(0.46, 0.46, 1.0);
      bHalo->renderOrder = 5;
      bHalo->visible = false;
      lampOverlayGroup_->add(bHalo);
      brakeObjs_.push_back(bHalo);
    }
    // Center high-mounted 3rd brake light glow (seated cleanly on rear parcel shelf of sedans/hatchbacks)
    if (bodyH < 2.2) {
      auto chmsl = make<Sprite>(brakeOverlayMat_);
      chmsl->position.set(0.0, minY + bodyH * 0.68, zRear * 0.64);
      chmsl->scale.set(0.28, 0.048, 1.0);
      chmsl->renderOrder = 4;
      chmsl->visible = false;
      lampOverlayGroup_->add(chmsl);
      brakeObjs_.push_back(chmsl);
    }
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

  // Steering, suspension hub pivots, and spin pivots across cars, emergency, trucks, cranes, buses, tractors, forklift, and motorcycle
  steerFL_ = grabAny({"Wheel_Steer_FL", "Wheel_SteerPivot_FL", "Wheel_FL_Steer", "Wheel_FL_Steer_Pivot", "Wheel_Ax1_L_Steer", "Wheel_TR_FL_Steer", "FrontFork"});
  steerFR_ = grabAny({"Wheel_Steer_FR", "Wheel_SteerPivot_FR", "Wheel_FR_Steer", "Wheel_FR_Steer_Pivot", "Wheel_Ax1_R_Steer", "Wheel_TR_FR_Steer"});
  steerRL_ = grabAny({"Wheel_RL_Steer", "Wheel_Ax3_L_Steer"});
  steerRR_ = grabAny({"Wheel_RR_Steer", "Wheel_Ax3_R_Steer"});
  bikeSteer_ = grabAny({"Steer_Turn_Pivot"});
  bikeSprocket_ = grabAny({"Sprocket_F_Spin"});
  bikeCrank_ = grabAny({"Engine_Crank_Pivot"});
  for (const auto& hubPair : std::vector<std::initializer_list<const char*>>{
           {"Wheel_Steer_FL", "Wheel_SteerPivot_FL", "Wheel_FL_Steer", "Wheel_FL_Steer_Pivot", "Wheel_Ax1_L_Steer", "Wheel_TR_FL_Steer", "Wheel_FL", "Wheel_L1", "Wheel_SpinPivot_FL", "Wheel_Spin_FL", "Wheel_F_Spin"},
           {"Wheel_Steer_FR", "Wheel_SteerPivot_FR", "Wheel_FR_Steer", "Wheel_FR_Steer_Pivot", "Wheel_Ax1_R_Steer", "Wheel_TR_FR_Steer", "Wheel_FR", "Wheel_R1", "Wheel_SpinPivot_FR", "Wheel_Spin_FR"},
           {"Wheel_Steer_RL", "Wheel_SteerPivot_RL", "Wheel_RL_Steer", "Wheel_RL_Steer_Pivot", "Wheel_RL_Static_Pivot", "Wheel_RL_Carrier", "Wheel_RL_Hub", "Wheel_Ax2_L_Steer", "Wheel_TR_RL_Spin", "Wheel_RL", "Wheel_L2", "Wheel_SpinPivot_RL", "Wheel_Spin_RL", "Wheel_RL1_Spin", "Wheel_R_Spin"},
           {"Wheel_Steer_RR", "Wheel_SteerPivot_RR", "Wheel_RR_Steer", "Wheel_RR_Steer_Pivot", "Wheel_RR_Static_Pivot", "Wheel_RR_Carrier", "Wheel_RR_Hub", "Wheel_Ax2_R_Steer", "Wheel_TR_RR_Spin", "Wheel_RR", "Wheel_R2", "Wheel_SpinPivot_RR", "Wheel_Spin_RR", "Wheel_RR1_Spin"},
           {"Wheel_Steer_ML", "Wheel_SteerPivot_ML", "Wheel_Ax3_L_Steer", "Wheel_ML", "Wheel_L3", "Wheel_SpinPivot_ML", "Wheel_Spin_ML", "Wheel_RL2_Spin"},
           {"Wheel_Steer_MR", "Wheel_SteerPivot_MR", "Wheel_Ax3_R_Steer", "Wheel_MR", "Wheel_R3", "Wheel_SpinPivot_MR", "Wheel_Spin_MR", "Wheel_RR2_Spin"},
       }) {
    Pivot p = grabAny(hubPair);
    if (p.ok()) hubWheels_.push_back(p);
  }
  for (const auto& pair : std::vector<std::initializer_list<const char*>>{
           {"Wheel_Spin_FL", "Wheel_SpinPivot_FL", "Wheel_FL_Spin_Pivot", "Wheel_FL_Spin", "Wheel_Ax1_L_Spin", "Wheel_TR_FL_Spin", "Wheel_F_Spin", "Wheel_FL", "Wheel_L1"},
           {"Wheel_Spin_FR", "Wheel_SpinPivot_FR", "Wheel_FR_Spin_Pivot", "Wheel_FR_Spin", "Wheel_Ax1_R_Spin", "Wheel_TR_FR_Spin", "Wheel_FR", "Wheel_R1"},
           {"Wheel_Spin_RL", "Wheel_SpinPivot_RL", "Wheel_RL_Spin_Pivot", "Wheel_RL_Spin", "Wheel_Ax2_L_Spin", "Wheel_TR_RL_Spin", "Wheel_R_Spin", "Wheel_RL", "Wheel_RL1_Spin", "Wheel_L2"},
           {"Wheel_Spin_RR", "Wheel_SpinPivot_RR", "Wheel_RR_Spin_Pivot", "Wheel_RR_Spin", "Wheel_Ax2_R_Spin", "Wheel_TR_RR_Spin", "Wheel_RR", "Wheel_RR1_Spin", "Wheel_R2"},
           {"Wheel_Spin_ML", "Wheel_SpinPivot_ML", "Wheel_ML_Spin_Pivot", "Wheel_ML_Spin", "Wheel_Ax3_L_Spin", "Wheel_ML", "Wheel_RL2_Spin", "Wheel_L3"},
           {"Wheel_Spin_MR", "Wheel_SpinPivot_MR", "Wheel_MR_Spin_Pivot", "Wheel_MR_Spin", "Wheel_Ax3_R_Spin", "Wheel_MR", "Wheel_RR2_Spin", "Wheel_R3"},
       }) {
    Pivot p = grabAny(pair);
    if (p.ok()) spinWheels_.push_back(p);
  }
  // Hide driving-school roof sign & school decals on street traffic/parked cars (paintHex_ >= 0)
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
  steeringWheel_ = grabAny({"SteeringWheel", "SteeringWheel_Pivot", "Steering_Wheel_Pivot", "VDV_SteeringWheel_Pivot", "Setra_SteeringWheel_Pivot", "Cab_SteeringWheel_Pivot", "Handlebar"});
  navScreen_ = grabAny({"NavScreen", "NavScreen_Pivot", "MFD_Screen", "GPS_Screen"});
  stopSign_ = grabAny({"StopSign", "StopPolizei", "MatrixSign"});

  // Bus doors & wheelchair ramp (Citaro O530 & Setra S315UL)
  for (const char* n : {"Door1_Front_LeafF_Pivot", "Door1_Front_LeafR_Pivot", "Door2_Mid_LeafF_Pivot", "Door2_Mid_LeafR_Pivot", "Door3_Rear_LeafF_Pivot", "Door3_Rear_LeafR_Pivot",
                        "Door1_Pivot", "Door2_Front_Pivot", "Door2_Rear_Pivot", "BusDoor_1", "BusDoor_2", "BusDoor_3", "Door_Front_R", "Door_Mid_R", "Door_Rear_R"}) {
    Pivot p = grab(n);
    if (p.ok()) busDoors_.push_back(p);
  }
  busRamp_ = grabAny({"Door2_WheelchairRamp_Pivot", "Door2_Ramp_Pivot", "BusRamp", "WheelchairRamp"});

  // Tram doors & pantograph (DUEWAG NGT6C plug-sliding doors + DUEWAG N8C bi-fold doors & steps)
  for (int side : {-1, 1}) {
    const std::string sc = side < 0 ? "L" : "R";
    for (int d = 1; d <= 4; d++) {
      for (int dir : {-1, 1}) {
        const std::string dc = dir < 0 ? "F" : "R";
        Pivot p = grab("Door_" + sc + "_D" + std::to_string(d) + "_" + dc + "_Pivot");
        if (p.ok()) tramLeaves_.push_back({p, side, dir, false});
      }
    }
    for (const char* sec : {"A", "B"}) {
      for (int d = 1; d <= 2; d++) {
        for (int dir : {-1, 1}) {
          const std::string dc = dir < 0 ? "F1" : "R1";
          Pivot p = grab(std::string("Piv_Door_") + sec + "_" + sc + std::to_string(d) + "_" + dc);
          if (p.ok()) tramLeaves_.push_back({p, side, dir, true});
        }
        Pivot step = grab(std::string("Piv_Door_") + sec + "_" + sc + std::to_string(d) + "_Step");
        if (step.ok()) tramSteps_.push_back(step);
      }
    }
  }
  pantograph_ = grabAny({"Pantograph", "Pantograph_Pivot", "Panto"});
  pantoLower_ = grabAny({"Panto_LowerArm_Pivot", "Piv_Panto_Lower"});
  pantoUpper_ = grabAny({"Panto_UpperArm_Pivot", "Piv_Panto_Upper"});
  pantoHead_ = grabAny({"Panto_Head_Pivot", "Piv_Panto_Head"});

  // Cranes (mobile_crane, loader_crane_truck, tower_crane)
  turret_ = grabAny({"Turret_Slew_Pivot", "Turret", "Turret_Pivot", "Slewing", "Column"});
  boom_ = grabAny({"Boom_Root_Pivot", "Boom", "Boom_Pivot", "MainBoom"});
  innerBoom_ = grabAny({"InnerBoom", "InnerBoom_Pivot"});
  outerBoom_ = grabAny({"OuterBoom", "OuterBoom_Pivot"});
  luffCyl_ = grabAny({"Luff_Cyl_Pivot"});
  luffRod_ = grabAny({"Luff_Rod_Pivot"});
  trolley_ = grabAny({"Trolley", "Trolley_Pivot"});
  hook_ = grabAny({"Hook_Hang_Pivot", "Hook_Block_Pivot", "Hook", "Hook_Pivot", "HookBlock"});
  anemometer_ = grabAny({"Anemometer", "WindRotor"});
  for (const char* n : {"Boom_Sec2_Pivot", "Boom_Sec3_Pivot", "BoomExt_1", "BoomExt_2", "BoomExt_3", "Tele_1", "Tele_2", "Tele_3"}) {
    Pivot p = grab(n);
    if (p.ok()) boomExts_.push_back(p);
  }
  for (const char* n : {"Outrig_FL_Ext", "Outrig_FR_Ext", "Outrig_RL_Ext", "Outrig_RR_Ext", "Outrigger_FL", "Outrigger_FR", "Outrigger_RL", "Outrigger_RR", "Outrigger_L", "Outrigger_R"}) {
    Pivot p = grab(n);
    if (p.ok()) outriggers_.push_back(p);
  }
  for (const char* n : {"Outrig_FL_Jack", "Outrig_FR_Jack", "Outrig_RL_Jack", "Outrig_RR_Jack", "Jack_FL", "Jack_FR", "Jack_RL", "Jack_RR", "Jack_L", "Jack_R"}) {
    Pivot p = grab(n);
    if (p.ok()) jacks_.push_back(p);
  }
  // Hide static baked hook block on mobile_crane (MobileCraneModel drives the real physics swinging hook & 4 wire rope falls!)
  if (assetId_ == "mobile_crane" && hook_.ok()) hook_.g->visible = false;

  // Forklift (forklift_25)
  mast_ = grabAny({"Mast_Tilt_Pivot", "Mast", "Mast_Pivot", "OuterMast"});
  innerMast_ = grabAny({"Mast_Inner_Pivot", "Mast_FreeLift_Pivot", "InnerMast", "InnerMast_Pivot"});
  forks_ = grabAny({"Carriage_Lift_Pivot", "Forks", "Carriage", "ForkCarriage"});
  sideshift_ = grabAny({"Carriage_Sideshift_Pivot"});
  if (std::shared_ptr<Group> bakedPallet = node("EuroPallet_EPAL_Root")) bakedPallet->visible = false;

  // Light aircraft (plane_c172)
  propeller_ = grabAny({"Pivot_Propeller_Blades", "Propeller", "Propeller_Pivot", "Prop"});
  propCrank_ = grabAny({"Pivot_Engine_Crank"});
  flapL_ = grabAny({"Pivot_Flap_L", "Flap_L", "Flaps_L"});
  flapR_ = grabAny({"Pivot_Flap_R", "Flap_R", "Flaps_R"});
  aileronL_ = grabAny({"Pivot_Aileron_L", "Aileron_L"});
  aileronR_ = grabAny({"Pivot_Aileron_R", "Aileron_R"});
  elevator_ = grabAny({"Pivot_Elevator", "Elevator"});
  rudder_ = grabAny({"Pivot_Rudder", "Rudder"});
  planeNoseSteer_ = grabAny({"Pivot_NoseGear_Steer"});
  planeYokeL_ = grabAny({"Pivot_Yoke_L"});
  planeYokeR_ = grabAny({"Pivot_Yoke_R"});
  planeWheelSpins_[0] = grabAny({"Pivot_Wheel_Nose_Spin"});
  planeWheelSpins_[1] = grabAny({"Pivot_Wheel_ML_Spin"});
  planeWheelSpins_[2] = grabAny({"Pivot_Wheel_MR_Spin"});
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

void ExpVehicleRig::setWheels(const std::vector<double>& steer, const std::vector<double>& spin, const std::vector<double>& y, double restWheelY) {
  if (!active()) return;
  if (bikeSteer_.ok() && !steer.empty()) {
    Quaternion q;
    q.setFromAxisAngle(Vector3(0, 1, 0), -steer[0]);
    bikeSteer_.g->quaternion.copy(bikeSteer_.baseQuat).multiply(q);
  }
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
  // Rear-axle steering (forklift rear steer or mobile crane 3rd axle counter-steer)
  if (!steer.empty()) {
    const double rearS = (assetId_ == "forklift_25") ? steer[0] : (assetId_ == "mobile_crane" ? -steer[0] * 0.45 : 0.0);
    if (steerRL_.ok()) {
      Quaternion q;
      q.setFromAxisAngle(Vector3(0, 1, 0), -rearS);
      steerRL_.g->quaternion.copy(steerRL_.baseQuat).multiply(q);
    }
    if (steerRR_.ok()) {
      Quaternion q;
      q.setFromAxisAngle(Vector3(0, 1, 0), -rearS);
      steerRR_.g->quaternion.copy(steerRR_.baseQuat).multiply(q);
    }
  }
  // Apply exact vertical suspension travel on the hub/suspension pivots so wheels visibly compress
  // into the wheel arches and drop into road dips independently of body heave, pitch, and roll!
  const double invScale = 1.0 / std::max(0.1, rootScale_);
  for (size_t i = 0; i < hubWheels_.size(); i++) {
    const size_t src = i < y.size() ? i : (y.size() >= 4 ? (2 + (i % 2)) : 0);
    if (src >= y.size() || !std::isfinite(y[src])) continue;
    const double refY = restWheelY > 0.05 ? restWheelY : (hubWheels_[i].basePos.y * rootScale_ + rootOffsetY_);
    const double delta = std::clamp((y[src] - refY) * invScale, -0.26, 0.26);
    hubWheels_[i].g->position.y = hubWheels_[i].basePos.y + delta;
  }
  for (size_t i = 0; i < spinWheels_.size(); i++) {
    const size_t src = i < spin.size() ? i : (spin.size() >= 4 ? (2 + (i % 2)) : 0);
    if (src >= spin.size()) continue;
    Quaternion q;
    q.setFromAxisAngle(Vector3(1, 0, 0), -spin[src]);
    spinWheels_[i].g->quaternion.copy(spinWheels_[i].baseQuat).multiply(q);
  }
  if (!spin.empty()) {
    const double rearSpin = spin.size() > 1 ? spin.back() : spin[0];
    if (bikeSprocket_.ok()) {
      Quaternion q;
      q.setFromAxisAngle(Vector3(1, 0, 0), -rearSpin * 2.5);
      bikeSprocket_.g->quaternion.copy(bikeSprocket_.baseQuat).multiply(q);
    }
    if (bikeCrank_.ok()) {
      Quaternion q;
      q.setFromAxisAngle(Vector3(1, 0, 0), -rearSpin * 6.0);
      bikeCrank_.g->quaternion.copy(bikeCrank_.baseQuat).multiply(q);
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
    m->emissiveIntensity = high ? 2.4 : (low ? 1.35 : 0.0);
  }
  for (const MaterialPtr& m : tailMats_) {
    m->emissive.setHex(brake ? 0xff2416 : 0xb8100c);
    m->emissiveIntensity = brake ? 2.4 : (low || high ? 0.85 : 0.0);
  }
  for (const MaterialPtr& m : reverseMats_) {
    m->emissive.setHex(0xffffff);
    m->emissiveIntensity = reverse ? 2.2 : 0.0;
  }
  for (const MaterialPtr& m : blinkLMats_) {
    m->emissive.setHex(0xff9800);
    m->emissiveIntensity = left ? 2.6 : 0.0;
  }
  for (const MaterialPtr& m : blinkRMats_) {
    m->emissive.setHex(0xff9800);
    m->emissiveIntensity = right ? 2.6 : 0.0;
  }
  // Toggle flush exterior 3D lenses & halos so turn signals, hazard, reverse, and brake lights are unmistakable
  for (const ObjectPtr& o : blinkLObjs_) o->visible = left;
  for (const ObjectPtr& o : blinkRObjs_) o->visible = right;
  for (const ObjectPtr& o : reverseObjs_) o->visible = reverse;
  for (const ObjectPtr& o : tailObjs_) o->visible = (low || high) && !brake;
  for (const ObjectPtr& o : brakeObjs_) o->visible = brake;
  if (hazardBtnMat_) {
    hazardBtnMat_->color.setHex((left && right) ? 0xff2818 : 0x551212);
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
  const double pop = std::min(1.0, d / 0.28);
  const double slide = std::clamp((d - 0.18) / 0.82, 0.0, 1.0);
  for (const TramLeaf& lf : tramLeaves_) {
    if (!lf.p.ok()) continue;
    if (lf.fold) {
      // DUEWAG N8C folding doors swing inward around their vertical hinge shaft
      Quaternion q;
      q.setFromAxisAngle(Vector3(0, 1, 0), -lf.side * lf.dir * d * 1.35);
      lf.p.g->quaternion.copy(lf.p.baseQuat).multiply(q);
    } else {
      // DUEWAG NGT6C plug-sliding doors pop outward slightly then slide apart along ±z
      lf.p.g->position.x = lf.p.basePos.x + lf.side * pop * 0.075;
      lf.p.g->position.z = lf.p.basePos.z + lf.dir * slide * 0.54;
    }
  }
  for (const Pivot& st : tramSteps_) {
    if (!st.ok()) continue;
    const double side = st.basePos.x < 0 ? -1.0 : 1.0;
    st.g->position.x = st.basePos.x + side * d * 0.22;
  }
  const double p = std::clamp(pantoUp, 0.0, 1.0);
  if (pantoLower_.ok()) {
    // 3-link single-arm pantograph: raise lower arm, counter-rotate upper arm to lift head vertically, keep bow level
    const double a = p * 0.58;
    const double sign = assetId_ == "tram_n8c" ? -1.0 : 1.0;
    Quaternion qLo, qUp, qHd;
    qLo.setFromAxisAngle(Vector3(1, 0, 0), -sign * a);
    pantoLower_.g->quaternion.copy(pantoLower_.baseQuat).multiply(qLo);
    if (pantoUpper_.ok()) {
      qUp.setFromAxisAngle(Vector3(1, 0, 0), +sign * a * 2.0);
      pantoUpper_.g->quaternion.copy(pantoUpper_.baseQuat).multiply(qUp);
    }
    if (pantoHead_.ok()) {
      qHd.setFromAxisAngle(Vector3(1, 0, 0), -sign * a);
      pantoHead_.g->quaternion.copy(pantoHead_.baseQuat).multiply(qHd);
    }
  } else if (pantograph_.ok()) {
    pantograph_.g->scale.y = 0.25 + 0.75 * p;
  }
}

void ExpVehicleRig::setCraneAttachmentVisible(bool visible) {
  if (!active()) return;
  if (turret_.ok()) turret_.g->visible = visible;
  for (const Pivot& o : outriggers_)
    if (o.ok()) o.g->visible = visible;
  for (const Pivot& j : jacks_)
    if (j.ok()) j.g->visible = visible;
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
    if (luffCyl_.ok()) {
      // Track boom elevation smoothly with the hydraulic luffing cylinder & chrome rod
      Quaternion q;
      q.setFromAxisAngle(Vector3(1, 0, 0), p.luff * 0.72);
      luffCyl_.g->quaternion.copy(luffCyl_.baseQuat).multiply(q);
    }
    if (luffRod_.ok()) {
      luffRod_.g->position.y = luffRod_.basePos.y + std::max(0.0, std::sin(p.luff)) * 2.15;
    }
    // Telescoping boom sections extend progressively along local -Z
    const double totalTele = std::clamp(p.tele, 0.0, 1.0) * 18.0;
    const double perSec = boomExts_.empty() ? 0.0 : totalTele / static_cast<double>(boomExts_.size());
    for (size_t i = 0; i < boomExts_.size(); i++) {
      boomExts_[i].g->position.z = boomExts_[i].basePos.z - perSec;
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
      boomExts_[i].g->position.z = boomExts_[i].basePos.z - p.ext * 1.45 * static_cast<double>(i + 1);
    }
  }
  for (size_t i = 0; i < outriggers_.size() && i < 4; i++) {
    const double side = outriggers_[i].basePos.x < 0 ? -1.0 : 1.0;
    outriggers_[i].g->position.x = outriggers_[i].basePos.x + side * p.beams[i] * (type == "loader" ? 1.4 : 1.9);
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
    if (!sideshift_.ok()) forks_.g->position.x = forks_.basePos.x + sideShift;
  }
  if (sideshift_.ok()) sideshift_.g->position.x = sideshift_.basePos.x + sideShift;
  setWheels({steer, steer}, {wheelSpin, wheelSpin, wheelSpin, wheelSpin});
}

void ExpVehicleRig::setPlaneState(double propAngle, double flapsDeg, double aileron, double elevator, double rudder, double noseSteer,
                                  const std::array<double, 3>& wheelSpin, double yokePitch, double yokeRoll) {
  if (!active()) return;
  const auto rot = [](const Pivot& p, const Vector3& ax, double a) {
    if (!p.ok()) return;
    Quaternion q;
    q.setFromAxisAngle(ax, a);
    p.g->quaternion.copy(p.baseQuat).multiply(q);
  };
  rot(propeller_, Vector3(0, 0, 1), -propAngle);
  rot(propCrank_, Vector3(0, 0, 1), -propAngle);
  const double flapRad = std::max(0.0, flapsDeg) * PI / 180.0;
  rot(flapL_, Vector3(1, 0, 0), +flapRad);
  rot(flapR_, Vector3(1, 0, 0), +flapRad);
  rot(aileronL_, Vector3(1, 0, 0), +aileron);
  rot(aileronR_, Vector3(1, 0, 0), -aileron);
  rot(elevator_, Vector3(1, 0, 0), -elevator);
  rot(rudder_, Vector3(0, 1, 0), +rudder);
  rot(planeNoseSteer_, Vector3(0, 1, 0), -noseSteer);
  for (size_t i = 0; i < 3; i++) rot(planeWheelSpins_[i], Vector3(1, 0, 0), -wheelSpin[i]);
  for (const Pivot& yk : {planeYokeL_, planeYokeR_}) {
    if (!yk.ok()) continue;
    yk.g->position.z = yk.basePos.z + std::clamp(yokePitch, -1.0, 1.0) * 0.065;
    rot(yk, Vector3(0, 0, 1), -std::clamp(yokeRoll, -1.0, 1.0) * 1.15);
  }
}

void ExpVehicleRig::bindNavScreen(const TexturePtr& liveTex, bool live) {
  if (!active() || !liveTex) return;
  if (navOverlayMesh_ && navOverlayMesh_->material) {
    Material& m = *navOverlayMesh_->material;
    if (m.map != liveTex) {
      m.map = liveTex;
      m.needsUpdate();
    }
    m.color.setHex(live ? 0xffffff : 0xc8ccd0);
    hasNavBound_ = true;
    return;
  }
  if (!navScreenMat_ && navScreen_.ok()) {
    navScreen_.g->traverse([&](Object3D& o) {
      if (o.type == ObjectType::Mesh && !navScreenMat_) {
        auto& mesh = static_cast<Mesh&>(o);
        mesh.material = basic({.color = 0xffffff, .map = liveTex, .toneMapped = false});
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

void ExpVehicleRig::bindCluster(const TexturePtr& clusterTex) {
  if (!active() || !clusterTex || !clusterOverlayMesh_ || !clusterOverlayMesh_->material) return;
  Material& m = *clusterOverlayMesh_->material;
  if (m.map != clusterTex) {
    m.map = clusterTex;
    m.needsUpdate();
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

bool ExpVehicleRig::mirrorGlassBox(bool left, std::array<double, 6>& out) const {
  if (left && hasMirrorL_) {
    out = mirrorBoxL_;
    return true;
  }
  if (!left && hasMirrorR_) {
    out = mirrorBoxR_;
    return true;
  }
  return false;
}

void ExpVehicleRig::setMirrorRenderHidden(int which, bool hidden) {
  if (!loaded_) return;
  if (which == 0) {
    // Inside rearview mirror: hide the experimental shell/headliner/seats during the virtual camera pass so the view behind is never blocked
    holder->visible = !hidden;
  } else if (which < 0) {
    for (Object3D* o : mirrorOcclL_)
      if (o) o->visible = !hidden;
  } else {
    for (Object3D* o : mirrorOcclR_)
      if (o) o->visible = !hidden;
  }
}

}  // namespace fs
