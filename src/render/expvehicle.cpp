// SPDX-License-Identifier: AGPL-3.0-only
#include "render/expvehicle.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <functional>
#include <limits>
#include <mutex>
#include <unordered_map>

#include "engine/geometries.h"
#include "render/plate_editor.h"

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

/** Exact front-facing oriented plane fitted to a GLB screen or gauge cluster primitive in `inst_.root` local space. */
struct ScreenPlane {
  bool valid = false;
  Vector3 center;
  Vector3 right;
  Vector3 up;
  Vector3 normal;
  double width = 0.0;
  double height = 0.0;
  LocalBox box;
  Mesh* sourceMesh = nullptr;
  bool singleEnd = true;
};

ScreenPlane fitScreenPlane(Mesh& mesh, const Matrix4& invRoot, bool frontHalfOnly) {
  ScreenPlane sp;
  if (!mesh.geometry) return sp;
  const AttrPtr pos = mesh.geometry->position();
  if (!pos || pos->count() == 0) return sp;
  const AttrPtr nrm = mesh.geometry->normal();
  Matrix4 rel;
  rel.multiplyMatrices(invRoot, mesh.matrixWorld);
  Matrix3 normMat;
  normMat.getNormalMatrix(rel);

  struct Sample {
    Vector3 p;
    Vector3 n;
    bool hasN = false;
  };
  std::vector<Sample> all;
  all.reserve(pos->count());
  double zMinAll = 1e9, zMaxAll = -1e9;
  for (size_t i = 0; i < pos->count(); i++) {
    Vector3 p(pos->getX(i), pos->getY(i), pos->getZ(i));
    p.applyMatrix4(rel);
    zMinAll = std::min(zMinAll, p.z);
    zMaxAll = std::max(zMaxAll, p.z);
    if (frontHalfOnly && p.z > 0.0) continue;
    Sample s;
    s.p = p;
    if (nrm && i < nrm->count()) {
      s.n.set(nrm->getX(i), nrm->getY(i), nrm->getZ(i)).applyMatrix3(normMat);
      if (s.n.lengthSq() > 1e-8) {
        s.n.normalize();
        s.hasN = true;
      }
    }
    all.push_back(s);
    sp.box.expand(p);
  }
  if (all.size() < 3 || !sp.box.valid()) return sp;
  sp.singleEnd = !(zMinAll < -2.0 && zMaxAll > 2.0);

  // Prefer vertices whose normal faces the driver (+Z); this cleanly isolates the front glass face of thick 3D bezels/boxes.
  std::vector<Sample> front;
  Vector3 avgN(0, 0, 0);
  for (const Sample& s : all) {
    if (s.hasN && s.n.z > 0.25) {
      front.push_back(s);
      avgN.add(s.n);
    }
  }
  if (front.size() < 3) {
    front = all;
    avgN.set(0, 0, 0);
    for (const Sample& s : front) {
      if (s.hasN) avgN.add(s.n.z >= 0 ? s.n : s.n.clone().negate());
    }
  }
  if (avgN.lengthSq() < 1e-6 || avgN.z < 0.2) {
    // Fallback: derive tilt directly from upper vs lower vertex averages
    const double midY = (sp.box.y0 + sp.box.y1) * 0.5;
    double yTop = 0, zTop = 0, yBot = 0, zBot = 0;
    int nTop = 0, nBot = 0;
    for (const Sample& s : front) {
      if (s.p.y >= midY) {
        yTop += s.p.y;
        zTop += s.p.z;
        nTop++;
      } else {
        yBot += s.p.y;
        zBot += s.p.z;
        nBot++;
      }
    }
    if (nTop > 0 && nBot > 0) {
      const double dy = (yTop / nTop) - (yBot / nBot);
      const double dz = (zTop / nTop) - (zBot / nBot);
      avgN.set(0, -dz, std::max(1e-4, dy));
    } else {
      avgN.set(0, 0, 1);
    }
  }
  avgN.normalize();
  if (avgN.z < 0) avgN.negate();

  Vector3 right;
  right.crossVectors(Vector3(0, 1, 0), avgN);
  if (right.lengthSq() < 1e-6) right.set(1, 0, 0);
  else right.normalize();
  Vector3 up;
  up.crossVectors(avgN, right).normalize();

  double uMin = 1e9, uMax = -1e9, vMin = 1e9, vMax = -1e9, wMax = -1e9;
  for (const Sample& s : front) {
    const double u = s.p.dot(right);
    const double v = s.p.dot(up);
    const double w = s.p.dot(avgN);
    uMin = std::min(uMin, u);
    uMax = std::max(uMax, u);
    vMin = std::min(vMin, v);
    vMax = std::max(vMax, v);
    wMax = std::max(wMax, w);
  }
  if (uMax - uMin < 0.04 || vMax - vMin < 0.025) return sp;

  sp.valid = true;
  sp.normal = avgN;
  sp.right = right;
  sp.up = up;
  sp.width = uMax - uMin;
  sp.height = vMax - vMin;
  sp.center = right.clone().multiplyScalar((uMin + uMax) * 0.5)
                  .addScaledVector(up, (vMin + vMax) * 0.5)
                  .addScaledVector(avgN, wMax);
  sp.sourceMesh = &mesh;
  return sp;
}

bool wantsRoadLamps(const std::string& assetId) {
  const std::string lo = lowerStr(assetId);
  return !containsAny(lo, {"tower_crane", "forklift", "plane", "tram", "excavator", "roller", "bauwagen", "pallet", "cutaway", "human", "umbrella"});
}

bool isTrailerOrHeavyAsset(const std::string& assetId) {
  const std::string lo = lowerStr(assetId);
  return containsAny(lo, {"trailer", "truck", "semi_", "bus_", "coach", "crane", "tractor", "fire_", "ambulance", "motorcycle"});
}

// Registry of active ExpVehicleRig instances by holder pointer for exact lamp-anchor lookup in TrafficGlow.
std::mutex& rigRegistryMutex() {
  static auto* m = new std::mutex();
  return *m;
}
std::unordered_map<const Object3D*, const ExpVehicleRig*>& rigRegistry() {
  static auto* r = new std::unordered_map<const Object3D*, const ExpVehicleRig*>();
  return *r;
}

/** Analytic taillight cluster filtering out roof markers and lower reflectors with exact curved-surface zSurf computation. */
struct RearLampFit {
  bool valid = false;
  double cx = 0.0;
  double cy = 0.0;
  double cz = 0.0;
  double w = 0.0;
  double h = 0.0;
  LocalBox box;
  std::vector<Vector3> pts;

  double zSurf(double qx, double qy, bool tightOnly = false) const {
    if (pts.empty()) return cz;
    const double radii[4] = {0.10, 0.16, 0.25, 0.45};
    const int nRadii = tightOnly ? 1 : 4;
    for (int ri = 0; ri < nRadii; ri++) {
      const double r2 = radii[ri] * radii[ri];
      double bestZ = -1e9;
      bool hit = false;
      for (const Vector3& p : pts) {
        const double dx = p.x - qx, dy = p.y - qy;
        if (dx * dx + dy * dy <= r2) {
          bestZ = std::max(bestZ, p.z);
          hit = true;
        }
      }
      if (hit) return bestZ;
    }
    if (tightOnly) return -1e9;
    double bestD2 = 1e18;
    double bestZ = cz;
    for (const Vector3& p : pts) {
      const double dx = p.x - qx, dy = p.y - qy;
      const double d2 = dx * dx + dy * dy;
      if (d2 < bestD2) {
        bestD2 = d2;
        bestZ = p.z;
      }
    }
    return bestZ;
  }
};

RearLampFit fitRearCluster(const std::vector<Vector3>& rawPts, double minYAll, double halfWAll, bool isBus, bool filterCenterChmsl) {
  RearLampFit out;
  if (rawPts.empty()) return out;
  // 1) Keep only the strict rear face of the lamp (within 35 cm of the cluster's maximum Z).
  double maxZ = -1e9;
  for (const Vector3& v : rawPts) maxZ = std::max(maxZ, v.z);
  std::vector<Vector3> pts;
  pts.reserve(rawPts.size());
  for (const Vector3& v : rawPts) {
    if (v.z >= maxZ - 0.35) pts.push_back(v);
  }
  if (pts.empty()) pts = rawPts;

  // 2) Discard central CHMSL if it was merged with the taillights in LOD2 (e.g., e39_lod2).
  if (filterCenterChmsl && halfWAll > 0.55) {
    bool hasOuter = false;
    for (const Vector3& v : pts) {
      if (std::abs(v.x) > 0.25) {
        hasOuter = true;
        break;
      }
    }
    if (hasOuter) {
      std::vector<Vector3> outer;
      outer.reserve(pts.size());
      for (const Vector3& v : pts) {
        if (std::abs(v.x) > 0.22) outer.push_back(v);
      }
      if (!outer.empty()) pts = std::move(outer);
    }
  }

  // 3) Discard upper roof marker lamps (y > minY + 1.65) when lower main lamps are present (y < minY + 1.55).
  bool hasLower = false;
  for (const Vector3& v : pts) {
    if (v.y < minYAll + 1.55) {
      hasLower = true;
      break;
    }
  }
  if (hasLower) {
    std::vector<Vector3> low;
    low.reserve(pts.size());
    for (const Vector3& v : pts) {
      if (v.y <= minYAll + 1.65) low.push_back(v);
    }
    if (!low.empty()) pts = std::move(low);
  }

  // 4) On buses (e.g., bus_citaro, where Y spread > 0.45 m due to lower reflectors), pick the upper main lamp cluster.
  double yMin = 1e9, yMax = -1e9;
  for (const Vector3& v : pts) {
    yMin = std::min(yMin, v.y);
    yMax = std::max(yMax, v.y);
  }
  if (isBus && (yMax - yMin) > 0.45) {
    std::vector<Vector3> upper;
    upper.reserve(pts.size());
    for (const Vector3& v : pts) {
      if (v.y >= yMax - 0.32) upper.push_back(v);
    }
    if (!upper.empty()) pts = std::move(upper);
  }

  for (const Vector3& v : pts) out.box.expand(v);
  if (!out.box.valid()) return out;
  out.pts = std::move(pts);
  out.cx = (out.box.x0 + out.box.x1) * 0.5;
  out.cy = (out.box.y0 + out.box.y1) * 0.5;
  out.w = out.box.x1 - out.box.x0;
  out.h = out.box.y1 - out.box.y0;
  out.cz = out.zSurf(out.cx, out.cy);
  out.valid = true;
  return out;
}

}  // namespace

namespace expvehicle {
void setEnabled(bool on) { gExpEnabled.store(on, std::memory_order_relaxed); }
bool enabled() { return gExpEnabled.load(std::memory_order_relaxed); }
}  // namespace expvehicle

ExpVehicleRig::ExpVehicleRig() {
  holder->name = "exp_vehicle_rig";
  holder->visible = false;
  std::lock_guard<std::mutex> lk(rigRegistryMutex());
  rigRegistry()[holder.get()] = this;
}

ExpVehicleRig::~ExpVehicleRig() {
  std::lock_guard<std::mutex> lk(rigRegistryMutex());
  rigRegistry().erase(holder.get());
}

const ExpVehicleRig* ExpVehicleRig::findByHolder(const Object3D* h) {
  if (!h) return nullptr;
  std::lock_guard<std::mutex> lk(rigRegistryMutex());
  const auto it = rigRegistry().find(h);
  return it != rigRegistry().end() ? it->second : nullptr;
}

void ExpVehicleRig::clear() {
  for (const ObjectPtr& ch : std::vector<ObjectPtr>(holder->children)) holder->remove(ch);
  inst_ = {};
  paintMats_.clear();
  headMats_.clear();
  headLMats_.clear();
  headRMats_.clear();
  tailMats_.clear();
  tailLMats_.clear();
  tailRMats_.clear();
  tailUpperLMats_.clear();
  tailLowerLMats_.clear();
  tailUpperRMats_.clear();
  tailLowerRMats_.clear();
  chmslMats_.clear();
  reverseMats_.clear();
  blinkLMats_.clear();
  blinkRMats_.clear();
  blueLMats_.clear();
  blueRMats_.clear();
  tramFrontDispMats_.clear();
  tramSideDispMats_.clear();
  lampOrigColors_.clear();
  headGlassLObjs_.clear();
  headGlassRObjs_.clear();
  navScreenMat_.reset();
  navOverlayMesh_.reset();
  clusterOverlayMesh_.reset();
  navSourceMesh_ = nullptr;
  navSourceSingleEnd_ = true;
  clusterSourceMesh_ = nullptr;
  clusterSourceSingleEnd_ = true;
  hazardBtnMesh_.reset();
  hazardBtnMat_.reset();
  brandOverlayGroup_.reset();
  brandOverlayMat_.reset();
  brandDecalMats_.clear();
  origBrandMaps_.clear();
  origTransparentMats_.clear();
  hasBrandDecals_ = false;
  tarpMeshes_.clear();
  lampOverlayGroup_.reset();
  headLObjs_.clear();
  headRObjs_.clear();
  blinkLObjs_.clear();
  blinkRObjs_.clear();
  blinkFLObjs_.clear();
  blinkFRObjs_.clear();
  blinkRLObjs_.clear();
  blinkRRObjs_.clear();
  reverseObjs_.clear();
  revLObjs_.clear();
  revRObjs_.clear();
  tailObjs_.clear();
  tailLObjs_.clear();
  tailRObjs_.clear();
  tailLowerLObjs_.clear();
  tailLowerRObjs_.clear();
  brakeObjs_.clear();
  brakeLObjs_.clear();
  brakeRObjs_.clear();
  chmslObjs_.clear();
  for (auto& v : cornerLampRestPos_) v.clear();
  tailOverlayMat_.reset();
  tailHaloMat_.reset();
  brakeOverlayMat_.reset();
  brakeHaloMat_.reset();
  mirrorNodesL_.clear();
  mirrorNodesR_.clear();
  rearAnchors_ = {};
  hubWheels_ = {};
  spinWheels_ = {};
  busDoors_.clear();
  tramLeaves_.clear();
  tramSteps_.clear();
  tramArticulated_ = false;
  tramSkel_.reset();
  tramSecGroups_ = {};
  tramJointGroups_ = {};
  tramBogies_ = {};
  tramWheelSpins_.clear();
  tramHeadAMats_.clear();
  tramHeadBMats_.clear();
  boomExts_.clear();
  outriggers_.clear();
  jacks_.clear();
  doorFL_ = doorFR_ = doorRL_ = doorRR_ = hood_ = trunk_ = {};
  rearDoorL_ = rearDoorR_ = tailgate_ = landingLegs_ = {};
  steerFL_ = steerFR_ = steerML_ = steerMR_ = steerRL_ = steerRR_ = {};
  bikeSteer_ = bikeSprocket_ = bikeCrank_ = {};
  steeringWheel_ = navScreen_ = stopSign_ = {};
  stalkTurn_ = stalkWiper_ = stalkLight_ = {};
  stalkTurnCur_ = stalkWiperCur_ = stalkLightCur_ = 0.0;
  busRamp_ = pantograph_ = pantoLower_ = pantoUpper_ = pantoHead_ = {};
  turret_ = boom_ = innerBoom_ = outerBoom_ = luffCyl_ = luffRod_ = trolley_ = hook_ = anemometer_ = {};
  mast_ = innerMast_ = forks_ = sideshift_ = {};
  propeller_ = propCrank_ = flapL_ = flapR_ = aileronL_ = aileronR_ = elevator_ = rudder_ = {};
  planeNoseSteer_ = planeYokeL_ = planeYokeR_ = {};
  planeWheelSpins_ = {};
  loaded_ = false;
  hasNavBound_ = false;
  hasClusterBound_ = false;
  rootScale_ = 1.0;
  rootOffsetY_ = 0.0;
  localBox_ = {0, 0, 0, 0, 0, 0};
  bodyBox_ = {0, 0, 0, 0, 0, 0};
  hasBodyBox_ = false;
  hasMirrorL_ = false;
  hasMirrorR_ = false;
  hasMirrorIn_ = false;
  mirrorBoxL_ = {0, 0, 0, 0, 0, 0};
  mirrorBoxR_ = {0, 0, 0, 0, 0, 0};
  mirrorBoxIn_ = {0, 0, 0, 0, 0, 0};
  mirrorOcclL_.clear();
  mirrorOcclR_.clear();
  mirrorStaticParts_.clear();
  mirrorGlassL_ = nullptr;
  mirrorGlassR_ = nullptr;
  mirrorGlassIn_ = nullptr;
  mirrorOrigMatL_.reset();
  mirrorOrigMatR_.reset();
  mirrorOrigMatIn_.reset();
  mirrorLiveMatL_.reset();
  mirrorLiveMatR_.reset();
  mirrorLiveMatIn_.reset();
  mirrorRestRelL_.identity();
  mirrorRestRelR_.identity();
  mirrorRestRelIn_.identity();
  mirrorUvBuiltL_ = false;
  mirrorUvBuiltR_ = false;
  mirrorUvBuiltIn_ = false;
  mirrorLiveBoundL_ = false;
  mirrorLiveBoundR_ = false;
  mirrorLiveBoundIn_ = false;
  hasDashTop_ = false;
  dashTopY_ = 0.0;
  hasSteeringWheel_ = false;
  swCenterRoot_.set(0, 0, 0);
  swRadiusRoot_ = 0.175;
  swTilt_ = -0.36;
  wheelSteerAngle_.fill(0.0);
  wheelSpinAngle_.fill(0.0);
  wheelSuspDelta_.fill(0.0);
  hasWheelRest_.fill(false);
  wheelRadiusLocal_.fill(0.32);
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
    plate::refreshPlateMeshes(*holder, false);
    holder->visible = true;
    return true;
  }

  // If already loaded at exact desired LOD and same id, just keep it
  if (loaded_ && !idChanged && activeLod_ == wanted) {
    seenVer_ = ver;
    plate::refreshPlateMeshes(*holder, false);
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
    return containsAny(lo, {"headlight", "headlamp", "projector_lens", "taillight", "brakelight", "brake_light", "reverselight", "reverse_light",
                            "reverse_white", "celis_led_red", "blinker", "indicator", "turn_amber", "amber_bulb", "amber_led", "amber_turn",
                            "glass_turn_amber", "beacon", "blue", "strobe", "navscreen", "mfd_screen", "comand_screen", "bordmonitor", "ibis",
                            "gauge_cluster", "vdv_cluster", "setra_cluster", "cockpit_gauges", "screen", "display", "decal", "drivesim", "sticker",
                            "led_front", "led_side", "matrix_front", "matrix_side", "matrix_rear"});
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
  refineFrontEmblem();
  bindPivots();
  applyPaint();
  applyPersistentOverrides();
  // Repair driver-facing license plate materials (remove PBR grey film/clearcoat) and apply live plate text.
  plate::refreshPlateMeshes(*holder, true);
  buildId_++;
  return true;
}

void ExpVehicleRig::refineFrontEmblem() {
  if (!inst_.root) return;
  std::shared_ptr<Group> frontPivot, rearPivot;
  for (const auto& [name, node] : inst_.nodes) {
    std::string lo = name;
    for (char& ch : lo) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (lo == "grille_vw_emblem_pivot" || lo == "front_vw_emblem_pivot") frontPivot = node;
    else if (lo == "trunk_vw_emblem_pivot" || lo == "tailgate_vw_emblem_pivot") rearPivot = node;
  }
  if (!frontPivot || !rearPivot) return;
  inst_.root->updateMatrixWorld(true);
  const Matrix4 invRoot = inst_.root->matrixWorld.clone().invert();

  // each roundel as it stands in the model: its meshes, its points, and the plane it lies in (it leans back about the
  // car's cross axis: z = a·y + b over its points)
  struct Roundel {
    std::vector<std::shared_ptr<Mesh>> meshes;
    std::vector<Vector3> pts;
    Vector3 right, up, out;
    Vector3 mid;        // the middle of its face, on its back
    double radius = 0;  // half its lesser width in its plane
    double radiusMax = 0;
  };
  const auto measure = [&](const std::shared_ptr<Group>& pivot, bool front, Roundel& r) {
    pivot->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      auto m = std::dynamic_pointer_cast<Mesh>(o.shared_from_this());
      const AttrPtr p = m && m->geometry ? m->geometry->getAttribute("position") : nullptr;
      if (!p || p->count() < 3) return;
      Matrix4 rel;
      rel.multiplyMatrices(invRoot, m->matrixWorld);
      for (size_t i = 0; i < p->count(); i++) {
        Vector3 v(p->getX(i), p->getY(i), p->getZ(i));
        v.applyMatrix4(rel);
        if (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)) r.pts.push_back(v);
      }
      r.meshes.push_back(std::move(m));
    });
    if (r.pts.size() < 12) return false;
    double sy = 0, sz = 0, syy = 0, syz = 0;
    for (const Vector3& v : r.pts) {
      sy += v.y;
      sz += v.z;
      syy += v.y * v.y;
      syz += v.y * v.z;
    }
    const double n = static_cast<double>(r.pts.size());
    const double den = n * syy - sy * sy;
    const double a = std::abs(den) > 1e-12 ? std::clamp((n * syz - sy * sz) / den, -1.2, 1.2) : 0.0;
    r.up.set(0.0, 1.0, a).normalize();
    r.out.set(0.0, a, -1.0).normalize();
    if (!front) r.out.multiplyScalar(-1.0);
    // (seen from outside: right is to the right)
    r.right.crossVectors(r.up, r.out).normalize();
    double r0 = 1e9, r1 = -1e9, u0 = 1e9, u1 = -1e9, o0 = 1e9;
    for (const Vector3& v : r.pts) {
      const double pr = v.dot(r.right), pu = v.dot(r.up), po = v.dot(r.out);
      r0 = std::min(r0, pr);
      r1 = std::max(r1, pr);
      u0 = std::min(u0, pu);
      u1 = std::max(u1, pu);
      o0 = std::min(o0, po);
    }
    r.radius = 0.5 * std::min(r1 - r0, u1 - u0);
    r.radiusMax = 0.5 * std::max(r1 - r0, u1 - u0);
    r.mid.set(0, 0, 0).addScaledVector(r.right, 0.5 * (r0 + r1)).addScaledVector(r.up, 0.5 * (u0 + u1)).addScaledVector(r.out, o0);
    return r.radius > 0.02 && r.radiusMax < 0.25;
  };
  Roundel front, rear;
  if (!measure(frontPivot, true, front) || !measure(rearPivot, false, rear)) return;
  // only where the lid's is clearly the finer one, and both sit on the car's middle
  if (rear.pts.size() < front.pts.size() * 3 / 2 || std::abs(front.mid.x) > 0.05 || std::abs(rear.mid.x) > 0.05) return;

  Matrix4 fromRear, toFront, fit;
  fromRear.makeBasis(rear.right, rear.up, rear.out).invert();
  toFront.makeBasis(front.right, front.up, front.out);
  const double sc = std::clamp(front.radius / rear.radiusMax, 0.6, 1.8);
  // rear's middle to the origin, out of the lid's slope, to size, into the grille's slope, to the grille's middle
  fit.makeTranslation(front.mid);
  fit.multiply(toFront);
  fit.multiply(Matrix4().makeScale(sc, sc, sc));
  fit.multiply(fromRear);
  fit.multiply(Matrix4().makeTranslation(Vector3(-rear.mid.x, -rear.mid.y, -rear.mid.z)));

  const Matrix4 invPivot = frontPivot->matrixWorld.clone().invert();
  auto fine = make<Group>();
  fine->name = "Front_VW_Emblem_Fine";
  int idx = 0;
  for (const std::shared_ptr<Mesh>& src : rear.meshes) {
    Matrix4 rel, placed;
    rel.multiplyMatrices(invRoot, src->matrixWorld);
    placed.multiplyMatrices(fit, rel);
    // (from the model's frame into the grille pivot's)
    Matrix4 local;
    local.multiplyMatrices(invPivot, Matrix4().multiplyMatrices(inst_.root->matrixWorld, placed));
    auto nm = make<Mesh>(src->geometry, src->material);
    nm->materials = src->materials;
    nm->name = "Front_VW_Emblem_Part_" + std::to_string(idx++);
    local.decompose(nm->position, nm->quaternion, nm->scale);
    nm->castShadow = src->castShadow;
    nm->receiveShadow = src->receiveShadow;
    fine->add(nm);
  }
  for (const std::shared_ptr<Mesh>& old : front.meshes) old->removeFromParent();
  frontPivot->add(fine);
}

void ExpVehicleRig::bindPivots() {
  // Classify materials for paint recoloring & live lamp / emergency lightbar illumination
  for (const MaterialPtr& m : inst_.materials) {
    if (!m) continue;
    if (m->transparent) origTransparentMats_.insert(m.get());
    if (VehicleStream::isVehicleRecolorMaterial(m->name)) paintMats_.push_back(m);
    const std::string lo = lowerStr(m->name);
    if (containsAny(lo, {"headlight", "headlamp", "lamp_front", "mat_headlight", "projector_lens", "headlight_bulb", "headlight_lens"}) &&
        !containsAny(lo, {"dark_chrome", "housing", "bezel", "seal", "shroud", "dustcap", "glass_headlight", "amber_bar"}))
      headMats_.push_back(m);
    if (containsAny(lo, {"chmsl", "third_brake", "thirdbrake", "high_brake"})) {
      chmslMats_.push_back(m);
    } else if ((lo == "taillight" ||
         containsAny(lo, {"taillight_red", "taillight_reflector_red", "taillight_ruby", "taillamp", "brakelight", "brake_light", "mat_tail",
                          "mat_brake", "celis_led_red"})) &&
        !containsAny(lo, {"rotor", "disc", "caliper", "pad", "drum", "fluid", "housing", "bezel", "seal"}))
      tailMats_.push_back(m);
    if (containsAny(lo, {"reverselight", "reverse_light", "backup_light", "reverse_white", "taillight_clear", "taillight_reflector_clear",
                         "taillight_reverse_white", "taillight_smoked_clear", "taillight_smoked_white"}))
      reverseMats_.push_back(m);
    if (containsAny(lo, {"blinker_l", "indicator_l", "turn_l"})) blinkLMats_.push_back(m);
    if (containsAny(lo, {"blinker_r", "indicator_r", "turn_r"})) blinkRMats_.push_back(m);
    if (containsAny(lo, {"blue_l", "beacon_l", "strobe_l", "bluebeacon_l"})) blueLMats_.push_back(m);
    if (containsAny(lo, {"blue_r", "beacon_r", "strobe_r", "bluebeacon_r"})) blueRMats_.push_back(m);
    if (!navScreenMat_ && containsAny(lo, {"navscreen", "nav_screen", "mfd_screen", "comand_screen", "bordmonitor_screen", "omega_cid_display",
                                           "ibis_screen", "cockpit_ibis", "ibis_panel", "gps_screen", "display_screen"}))
      navScreenMat_ = m;
    if (containsAny(lo, {"led_front", "matrix_front", "matrix_rear"})) tramFrontDispMats_.push_back(m);
    if (containsAny(lo, {"led_side", "matrix_side"})) tramSideDispMats_.push_back(m);
  }
  if (reverseMats_.empty()) {
    for (const MaterialPtr& m : inst_.materials) {
      if (!m) continue;
      const std::string lo = lowerStr(m->name);
      if (lo == "taillight_smoked" || containsAny(lo, {"taillight_smoked_mopf", "taillight_smoked_blende", "taillight_center_strip"}))
        reverseMats_.push_back(m);
    }
  }

  // Scan instantiated hierarchy in root-local coordinates for per-corner lamp boxes, mirrors, built-in NavScreen, and GaugeCluster
  LocalBox frontTurnL, frontTurnR, sideTurnL, sideTurnR, headLBox, headRBox;
  std::vector<Vector3> rearTurnLPts, rearTurnRPts, rearRevLPts, rearRevRPts, rearRevFbLPts, rearRevFbRPts;
  std::vector<Vector3> rearBrakeLPts, rearBrakeRPts, rearTailLPts, rearTailRPts, chmslPts;
  LocalBox mirrorLBox, mirrorRBox, mirrorInBox, dashBox, bodyBox;
  std::vector<std::pair<Object3D*, double>> mirrorFrameInnerL, mirrorFrameInnerR;
  struct LampSplitCandidate {
    Object3D* parent = nullptr;
    Mesh* mesh = nullptr;
    int kind = 0;  // 0 = head emissive/projector, 1 = head outer glass, 2 = tail emissive
  };
  std::vector<LampSplitCandidate> lampSplitCands;
  ScreenPlane navPlanePrio1, navPlanePrio2, clusterPlane;
  const bool isBidirectionalTram = containsAny(lowerStr(assetId_), {"tram_"});
  const double zCenter = (localBox_[2] + localBox_[5]) * 0.5;
  const double spanZ = std::max(1.0, localBox_[5] - localBox_[2]);
  const double frontCutZ = zCenter - spanZ * 0.16;
  const double rearCutZ = zCenter + spanZ * 0.16;
  const double halfWAll = std::max(0.5, (localBox_[3] - localBox_[0]) * 0.5);
  const double mirrorCutY = localBox_[1] + std::max(0.5, localBox_[4] - localBox_[1]) * 0.50;

  if (inst_.root) {
    inst_.root->updateMatrixWorld(true);
    Matrix4 invRoot = inst_.root->matrixWorld.clone().invert();
    inst_.root->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      auto& mesh = static_cast<Mesh&>(o);
      if (!mesh.material || !mesh.geometry) return;
      const std::string matLo = lowerStr(mesh.material->name);
      const std::string parentLo = o.parent ? lowerStr(o.parent->name) : lowerStr(o.name);
      const std::string selfLo = lowerStr(o.name);
      const std::string nodeLo = parentLo + " " + selfLo;

      // Collect static fallback mirror glass meshes; dedicated GLB side Mirror_Glass meshes stay visible and receive live textures directly.
      const auto trackStaticMirror = [&](Object3D* obj) {
        if (!obj) return;
        if (std::find(mirrorStaticParts_.begin(), mirrorStaticParts_.end(), obj) == mirrorStaticParts_.end()) {
          mirrorStaticParts_.push_back(obj);
        }
      };
      if (containsAny(nodeLo, {"mirror"}) && !containsAny(nodeLo, {"beacon", "reflectormirror"})) {
        const bool isInside = containsAny(nodeLo, {"interior", "rearview", "inside", "cabin"});
        const bool isLeft = !isInside && containsAny(nodeLo, {"_fl_", "mirror_l", "_l_", "head_l", "left"});
        const bool isRight = !isInside && containsAny(nodeLo, {"_fr_", "mirror_r", "_r_", "head_r", "right"});
        const bool isGlassNode = containsAny(nodeLo, {"mirror_glass", "mirrorglass"}) ||
                                 (matLo == "mirror_chrome" && containsAny(nodeLo, {"mirror_head"}));
        if (isGlassNode) {
          const LocalBox b = meshBoxInRoot(mesh, invRoot);
          if (b.valid()) {
            const double cx = (b.x0 + b.x1) * 0.5;
            Matrix4 rel;
            rel.multiplyMatrices(invRoot, mesh.matrixWorld);
            if (isInside) {
              mirrorInBox.expand(Vector3(b.x0, b.y0, b.z0));
              mirrorInBox.expand(Vector3(b.x1, b.y1, b.z1));
              if (!mirrorGlassIn_) {
                mirrorGlassIn_ = &mesh;
                mirrorOrigMatIn_ = mesh.material;
                mirrorRestRelIn_ = rel;
              }
            } else if (isLeft || (!isRight && cx < 0)) {
              mirrorLBox.expand(Vector3(b.x0, b.y0, b.z0));
              mirrorLBox.expand(Vector3(b.x1, b.y1, b.z1));
              if (!mirrorGlassL_) {
                mirrorGlassL_ = &mesh;
                mirrorOrigMatL_ = mesh.material;
                mirrorRestRelL_ = rel;
              }
            } else if (isRight || cx > 0) {
              mirrorRBox.expand(Vector3(b.x0, b.y0, b.z0));
              mirrorRBox.expand(Vector3(b.x1, b.y1, b.z1));
              if (!mirrorGlassR_) {
                mirrorGlassR_ = &mesh;
                mirrorOrigMatR_ = mesh.material;
                mirrorRestRelR_ = rel;
              }
            }
          }
        } else if (isInside) {
          // Built-in interior mirror housing stays visible around Interior_Mirror_Glass (hidden automatically via holder->visible on inside pass)
        } else if (containsAny(nodeLo, {"mirror_frameinner"})) {
          const LocalBox fb = meshBoxInRoot(mesh, invRoot);
          const double fcx = fb.valid() ? (fb.x0 + fb.x1) * 0.5 : 0.0;
          if (isLeft || (!isRight && fcx < 0)) {
            mirrorOcclL_.push_back(&o);
            if (fb.valid()) mirrorFrameInnerL.push_back({&o, fb.z1});
          } else {
            mirrorOcclR_.push_back(&o);
            if (fb.valid()) mirrorFrameInnerR.push_back({&o, fb.z1});
          }
        } else if (isLeft) {
          mirrorOcclL_.push_back(&o);
        } else if (isRight) {
          mirrorOcclR_.push_back(&o);
        }
      } else if (matLo == "mirror_chrome" && (containsAny(nodeLo, {"door_fl"}) || containsAny(nodeLo, {"door_fr"}))) {
        // Actros trucks (`box_truck_*`, `semi_tractor`): door-mounted side mirror glass sits inside Merged_Door_FL / Merged_Door_FR
        const bool isLeft = containsAny(nodeLo, {"door_fl"});
        const AttrPtr pos = mesh.geometry->position();
        if (pos && pos->count() > 0) {
          Matrix4 rel;
          rel.multiplyMatrices(invRoot, mesh.matrixWorld);
          double minZ = 1e9;
          std::vector<Vector3> pts;
          pts.reserve(pos->count());
          for (size_t i = 0; i < pos->count(); i++) {
            Vector3 p(pos->getX(i), pos->getY(i), pos->getZ(i));
            p.applyMatrix4(rel);
            minZ = std::min(minZ, p.z);
            pts.push_back(p);
          }
          // Keep the primary forward side mirror glass (exclude secondary kerb/ramp mirror mounted further aft on right door)
          LocalBox b;
          for (const Vector3& p : pts) {
            if (p.z <= minZ + 0.14) b.expand(p);
          }
          if (b.valid()) {
            if (isLeft) {
              mirrorLBox.expand(Vector3(b.x0, b.y0, b.z0));
              mirrorLBox.expand(Vector3(b.x1, b.y1, b.z1));
            } else {
              mirrorRBox.expand(Vector3(b.x0, b.y0, b.z0));
              mirrorRBox.expand(Vector3(b.x1, b.y1, b.z1));
            }
            trackStaticMirror(&o);
          }
        }
      }

      // Compute clean body bounds excluding side mirrors and roof beacons/signs
      // so tuning kits (side skirts, splitter, arches, diffuser) fit snugly against body panels.
      if (!containsAny(nodeLo, {"mirror", "roofsign", "roof_sign", "drivingschool", "driving_school", "lightbar", "beacon", "antenna"})) {
        const bool isFrontDoor = containsAny(nodeLo, {"door_fl", "door_fr"});
        if (!isFrontDoor) {
          const LocalBox mb = meshBoxInRoot(mesh, invRoot);
          if (mb.valid()) {
            bodyBox.expand(Vector3(mb.x0, mb.y0, mb.z0));
            bodyBox.expand(Vector3(mb.x1, mb.y1, mb.z1));
          }
        } else if (const AttrPtr pos = mesh.geometry->position(); pos && pos->count() > 0) {
          Matrix4 rel;
          rel.multiplyMatrices(invRoot, mesh.matrixWorld);
          for (size_t i = 0; i < pos->count(); i++) {
            Vector3 v(pos->getX(i), pos->getY(i), pos->getZ(i));
            v.applyMatrix4(rel);
            bodyBox.y0 = std::min(bodyBox.y0, v.y);
            bodyBox.y1 = std::max(bodyBox.y1, v.y);
            bodyBox.z0 = std::min(bodyBox.z0, v.z);
            bodyBox.z1 = std::max(bodyBox.z1, v.z);
            if (v.y <= mirrorCutY) {
              bodyBox.x0 = std::min(bodyBox.x0, v.x);
              bodyBox.x1 = std::max(bodyBox.x1, v.x);
            }
          }
        }
      }

      if (matLo == "interior_dash_top" && !containsAny(nodeLo, {"door_", "steeringwheel", "trunk_"})) {
        const LocalBox b = meshBoxInRoot(mesh, invRoot);
        if (b.valid()) {
          dashBox.expand(Vector3(b.x0, b.y0, b.z0));
          dashBox.expand(Vector3(b.x1, b.y1, b.z1));
        }
      }

      // Per-side material cloning for shared amber front turn bulbs (e.g. Headlight_Turn_Bulb_L / R)
      const bool isNamedTurnNode = containsAny(parentLo, {"turn_bulb", "turn_lens", "blinker", "indicator"}) &&
                                   (containsAny(parentLo, {"_l", "left"}) || containsAny(parentLo, {"_r", "right"}));
      if (isNamedTurnNode) {
        const bool isLeft = containsAny(parentLo, {"_l", "left"});
        MaterialPtr cloned = mesh.material->clone();
        cloned->patch = mesh.material->patch;
        mesh.material = cloned;
        if (isLeft) blinkLMats_.push_back(cloned);
        else blinkRMats_.push_back(cloned);
      }

      // Per-vertex, per-corner lamp scanning across ALL 63 GLB material naming conventions
      const bool isChmslNode = containsAny(nodeLo, {"third_brake", "thirdbrake", "chmsl", "high_brake"}) ||
                               containsAny(matLo, {"chmsl", "third_brake", "thirdbrake", "high_brake"});
      const bool isBlinkL = containsAny(matLo, {"blinker_l", "indicator_l", "turn_l"});
      const bool isBlinkR = containsAny(matLo, {"blinker_r", "indicator_r", "turn_r"});
      const bool isSideRepeaterMat = containsAny(matLo, {"amber_repeater", "side_repeater_amber", "mirror_turn_clear"}) ||
                                     (containsAny(nodeLo, {"mirror_turn", "repeater", "fender_turn"}) && containsAny(matLo, {"amber", "turn"}));
      const bool isAmberTurn = isBlinkL || isBlinkR || isNamedTurnNode ||
                               containsAny(matLo, {"amber_bulb", "amber_led", "amber_turn_lens", "glass_turn_amber", "headlight_amber_bar",
                                                   "taillight_amber", "taillight_reflector_amber", "taillight_smoked_turn",
                                                   "taillight_smoked_3b", "indicator_amber", "turn_amber"});
      const bool isBrakeMat = containsAny(matLo, {"brakelight", "brake_light", "mat_brake"});
      const bool isTailMat = (matLo == "taillight" ||
                              containsAny(matLo, {"taillight_red", "taillight_reflector_red", "taillight_ruby", "taillamp", "mat_tail",
                                                  "celis_led_red"})) &&
                             !containsAny(matLo, {"rotor", "disc", "caliper", "pad", "drum", "fluid"});
      const bool isRevPrimary = containsAny(matLo, {"reverselight", "reverse_light", "backup_light", "reverse_white", "taillight_clear",
                                                    "taillight_reflector_clear", "taillight_reverse_white", "taillight_smoked_clear",
                                                    "taillight_smoked_white"});
      const bool isRevFallback = !isRevPrimary && !isAmberTurn &&
                                 (matLo == "taillight_smoked" ||
                                  containsAny(matLo, {"taillight_smoked_mopf", "taillight_smoked_blende", "taillight_center_strip"}));
      const bool isHeadMat = containsAny(matLo, {"projector_lens", "glass_headlight", "headlight_bulb", "headlight_lens",
                                                 "headlight_crystal", "headlight_round", "headlamp"}) &&
                             !containsAny(matLo, {"dark_chrome", "housing", "bezel", "seal", "amber", "led_bar"});

      if (isChmslNode || isSideRepeaterMat || isAmberTurn || isBrakeMat || isTailMat || isRevPrimary || isRevFallback || isHeadMat) {
        const AttrPtr pos = mesh.geometry->position();
        if (pos && pos->count() > 0) {
          Matrix4 rel;
          rel.multiplyMatrices(invRoot, mesh.matrixWorld);
          Vector3 v;
          for (size_t i = 0; i < pos->count(); i++) {
            v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(rel);
            if (isChmslNode) {
              chmslPts.push_back(v);
              continue;
            }
            const bool onLeft = isBlinkL || (!isBlinkR && v.x < -0.04);
            const bool onRight = isBlinkR || (!isBlinkL && v.x > 0.04);
            const bool isFront = v.z < frontCutZ;
            const bool isRear = v.z > rearCutZ;
            if (isSideRepeaterMat) {
              if (onLeft) sideTurnL.expand(v);
              else if (onRight) sideTurnR.expand(v);
            } else if (isAmberTurn) {
              if (isFront) {
                if (onLeft) frontTurnL.expand(v);
                else if (onRight) frontTurnR.expand(v);
              } else if (isRear) {
                if (onLeft) rearTurnLPts.push_back(v);
                else if (onRight) rearTurnRPts.push_back(v);
              } else if (std::abs(v.x) > halfWAll * 0.72) {
                if (onLeft) sideTurnL.expand(v);
                else if (onRight) sideTurnR.expand(v);
              }
            }
            if (isBrakeMat && isRear) {
              if (v.x < -0.04) rearBrakeLPts.push_back(v);
              else if (v.x > 0.04) rearBrakeRPts.push_back(v);
            }
            if (isTailMat && isRear) {
              if (v.x < -0.04) rearTailLPts.push_back(v);
              else if (v.x > 0.04) rearTailRPts.push_back(v);
            }
            if (isRevPrimary && isRear) {
              if (v.x < -0.04) rearRevLPts.push_back(v);
              else if (v.x > 0.04) rearRevRPts.push_back(v);
            } else if (isRevFallback && isRear) {
              if (v.x < -0.04) rearRevFbLPts.push_back(v);
              else if (v.x > 0.04) rearRevFbRPts.push_back(v);
            }
            if (isHeadMat && isFront && v.y > localBox_[1] + 0.44) {
              if (v.x < -0.08) headLBox.expand(v);
              else if (v.x > 0.08) headRBox.expand(v);
            }
          }
        }
      }

      // Built-in OEM sat-nav / MFD / IBIS screen (Priority 1) or center-stack DIN radio/display slot (Priority 2)
      if (!navPlanePrio1.valid &&
          containsAny(matLo, {"mfd_screen", "comand_screen", "bordmonitor_screen", "omega_cid_display", "ibis_screen", "cockpit_ibis",
                              "ibis_panel", "navscreen", "nav_screen", "gps_screen"})) {
        const ScreenPlane sp = fitScreenPlane(mesh, invRoot, isBidirectionalTram);
        if (sp.valid) navPlanePrio1 = sp;
      } else if (!navPlanePrio2.valid &&
                 containsAny(matLo, {"gamma_radio", "business_rds_radio", "audi_concert_radio", "concert_screen", "opel_radio",
                                     "opel_car300_radio", "cdr500_radio", "exquisit_radio_screen", "audio10_rds", "truck_radio_tacho"})) {
        const ScreenPlane sp = fitScreenPlane(mesh, invRoot, isBidirectionalTram);
        if (sp.valid) navPlanePrio2 = sp;
      }

      // Built-in instrument cluster across cars, trucks, buses, tractors, forklifts, cranes, and trams
      if (!clusterPlane.valid &&
          containsAny(matLo, {"gauge_cluster", "omega_gauge_cluster", "vdv_cluster", "setra_cluster", "cab_cluster_screen", "cockpit_gauges",
                              "cab_cluster_tex", "instrument_cluster", "cluster_face"})) {
        const ScreenPlane sp = fitScreenPlane(mesh, invRoot, isBidirectionalTram);
        if (sp.valid) clusterPlane = sp;
      }

      // Track exterior side-mirror nodes for dangling/detached mirror damage states
      const bool isSideMirNode = containsAny(nodeLo, {"mirror_housing", "mirror_glass", "mirror_frameinner", "mirror_arm"}) &&
                                 !containsAny(nodeLo, {"interior_mirror", "inside_mirror"});
      if (isSideMirNode) {
        const bool isLeftMir = containsAny(nodeLo, {"door_fl", "_l_", "left"}) || nodeLo.ends_with("_l");
        const bool isRightMir = containsAny(nodeLo, {"door_fr", "_r_", "right"}) || nodeLo.ends_with("_r");
        if (isLeftMir && !isRightMir) mirrorNodesL_.push_back(MirrorNodeRest{&o, o.position, o.quaternion});
        else if (isRightMir && !isLeftMir) mirrorNodesR_.push_back(MirrorNodeRest{&o, o.position, o.quaternion});
      }

      // Collect symmetric front headlight & rear taillight meshes for independent Left/Right corner lamp kill
      if (o.parent && mesh.geometry && mesh.geometry->index) {
        const bool isHeadEmitMat = containsAny(matLo, {"projector_lens", "headlight_bulb", "headlight_lens",
                                                       "headlight_crystal", "headlight_round", "mat_headlight", "lamp_front"}) &&
                                   !containsAny(matLo, {"dark_chrome", "housing", "bezel", "seal", "shroud", "dustcap", "glass_headlight", "amber", "led_bar"});
        const bool isHeadGlassMat = (matLo == "glass_headlight");
        const bool isTailEmitMat = (matLo == "taillight" ||
                                    containsAny(matLo, {"taillight_red", "taillight_reflector_red", "taillight_ruby", "taillamp",
                                                        "brakelight", "brake_light", "mat_tail", "mat_brake", "celis_led_red"})) &&
                                   !containsAny(matLo, {"rotor", "disc", "caliper", "pad", "drum", "fluid", "housing", "bezel", "seal", "chmsl"});
        const bool isSymAmberMat = !isNamedTurnNode &&
                                   !containsAny(matLo, {"blinker_l", "indicator_l", "turn_l", "blinker_r", "indicator_r", "turn_r"}) &&
                                   containsAny(matLo, {"amber_bulb", "taillight_amber", "taillight_reflector_amber",
                                                       "taillight_smoked_turn", "taillight_smoked_3b", "indicator_amber", "turn_amber"});
        if (isHeadEmitMat) lampSplitCands.push_back({o.parent, &mesh, 0});
        else if (isHeadGlassMat) lampSplitCands.push_back({o.parent, &mesh, 1});
        else if (isTailEmitMat) lampSplitCands.push_back({o.parent, &mesh, 2});
        else if (isSymAmberMat) lampSplitCands.push_back({o.parent, &mesh, 3});
      }
    });

    // Pre-detect clear reverse / amber middle lens Y coordinate so multi-chamber vertical taillights
    // (e.g. VW Passat B5.5 3BG: upper red brake/tail eye, middle clear reverse + amber turn, lower red tail eye)
    // split cleanly into independent Upper (brake+tail) and Lower (running tail) 3D submeshes!
    const bool isBusPre = containsAny(lowerStr(assetId_), {"bus_", "coach"});
    const double minYPre = localBox_[1];
    RearLampFit preRevL = fitRearCluster(rearRevLPts, minYPre, halfWAll, false, false);
    RearLampFit preRevR = fitRearCluster(rearRevRPts, minYPre, halfWAll, false, false);
    if (!preRevL.valid && !preRevR.valid) {
      preRevL = fitRearCluster(rearRevFbLPts, minYPre, halfWAll, false, false);
      preRevR = fitRearCluster(rearRevFbRPts, minYPre, halfWAll, false, false);
    }
    const RearLampFit preTurnL = fitRearCluster(rearTurnLPts, minYPre, halfWAll, isBusPre, false);
    const RearLampFit preTurnR = fitRearCluster(rearTurnRPts, minYPre, halfWAll, isBusPre, false);
    const auto detectSplitY = [](const std::vector<Vector3>& tailPts, const RearLampFit& revFit, const RearLampFit& altRevFit,
                                 const RearLampFit& turnFit, double& outSplitY) -> bool {
      double midY = 0.0;
      if (revFit.valid) midY = revFit.cy;
      else if (altRevFit.valid) midY = altRevFit.cy;
      else if (turnFit.valid) midY = turnFit.cy;
      else return false;
      int nAbove = 0, nBelow = 0;
      for (const Vector3& p : tailPts) {
        if (p.y > midY + 0.035) nAbove++;
        else if (p.y < midY - 0.035) nBelow++;
      }
      if (nAbove >= 6 && nBelow >= 6) {
        outSplitY = midY;
        return true;
      }
      return false;
    };
    double multiSplitYL = 0.0, multiSplitYR = 0.0;
    const bool hasMultiChamberL = detectSplitY(rearTailLPts, preRevL, preRevR, preTurnL, multiSplitYL);
    const bool hasMultiChamberR = detectSplitY(rearTailRPts, preRevR, preRevL, preTurnR, multiSplitYR);

    // Split symmetric headlight/taillight/amber-turn meshes along X=0 (and Y=splitY for multi-chamber taillights)
    // so an offset crash kills ONLY the struck corner lamp and brake lights energize ONLY the upper brake chamber!
    for (const LampSplitCandidate& cand : lampSplitCands) {
      if (!cand.parent || !cand.mesh || !cand.mesh->geometry || !cand.mesh->material) continue;
      const AttrPtr pos = cand.mesh->geometry->position();
      const AttrPtr idx = cand.mesh->geometry->index;
      if (!pos || !idx || idx->count() < 3) continue;

      // Locate shared_ptr owning cand.mesh inside cand.parent->children
      std::shared_ptr<Mesh> origSp;
      for (const ObjectPtr& ch : cand.parent->children) {
        if (ch.get() == cand.mesh) {
          origSp = std::static_pointer_cast<Mesh>(ch);
          break;
        }
      }
      if (!origSp) continue;

      Matrix4 rel;
      rel.multiplyMatrices(invRoot, origSp->matrixWorld);
      std::vector<uint32_t> idxL, idxR, idxRest;
      std::vector<uint32_t> idxUL, idxLL, idxUR, idxLR;
      idxL.reserve(idx->count() / 2);
      idxR.reserve(idx->count() / 2);

      const bool doMultiTail = (cand.kind == 2) && (hasMultiChamberL || hasMultiChamberR);
      const double frontHeadZCut = frontCutZ + (localBox_[5] - localBox_[2]) * 0.08;
      for (size_t t = 0; t + 2 < idx->count(); t += 3) {
        const uint32_t i0 = static_cast<uint32_t>(idx->at(t));
        const uint32_t i1 = static_cast<uint32_t>(idx->at(t + 1));
        const uint32_t i2 = static_cast<uint32_t>(idx->at(t + 2));
        Vector3 v0(pos->getX(i0), pos->getY(i0), pos->getZ(i0));
        Vector3 v1(pos->getX(i1), pos->getY(i1), pos->getZ(i1));
        Vector3 v2(pos->getX(i2), pos->getY(i2), pos->getZ(i2));
        v0.applyMatrix4(rel);
        v1.applyMatrix4(rel);
        v2.applyMatrix4(rel);
        const double cx = (v0.x + v1.x + v2.x) / 3.0;
        const double cy = (v0.y + v1.y + v2.y) / 3.0;
        const double cz = (v0.z + v1.z + v2.z) / 3.0;
        if (cand.kind == 1 && cz > frontHeadZCut) {
          // Keep non-headlight glass (e.g., side repeaters / license plate lenses) untouched in idxRest
          idxRest.push_back(i0);
          idxRest.push_back(i1);
          idxRest.push_back(i2);
          continue;
        }
        if (doMultiTail) {
          if (cx < 0.0) {
            if (!hasMultiChamberL || cy > multiSplitYL) {
              idxUL.push_back(i0); idxUL.push_back(i1); idxUL.push_back(i2);
            } else {
              idxLL.push_back(i0); idxLL.push_back(i1); idxLL.push_back(i2);
            }
          } else {
            if (!hasMultiChamberR || cy > multiSplitYR) {
              idxUR.push_back(i0); idxUR.push_back(i1); idxUR.push_back(i2);
            } else {
              idxLR.push_back(i0); idxLR.push_back(i1); idxLR.push_back(i2);
            }
          }
          continue;
        }
        if (cx < 0.0) {
          idxL.push_back(i0);
          idxL.push_back(i1);
          idxL.push_back(i2);
        } else {
          idxR.push_back(i0);
          idxR.push_back(i1);
          idxR.push_back(i2);
        }
      }

      const auto makeHalf = [&](const std::vector<uint32_t>& subIdx, const std::string& suffix, const MaterialPtr& mat) {
        GeometryPtr g = origSp->geometry->clone();
        g->setIndex(subIdx);
        g->computeBoundingSphere();
        auto nm = make<Mesh>(g, mat);
        nm->name = origSp->name + suffix;
        nm->position.copy(origSp->position);
        nm->quaternion.copy(origSp->quaternion);
        nm->scale.copy(origSp->scale);
        nm->castShadow = origSp->castShadow;
        nm->receiveShadow = origSp->receiveShadow;
        nm->renderOrder = origSp->renderOrder;
        return nm;
      };

      if (doMultiTail) {
        const bool haveL = !idxUL.empty() || !idxLL.empty();
        const bool haveR = !idxUR.empty() || !idxLR.empty();
        if (!haveL || !haveR) continue;
        cand.parent->remove(origSp);
        auto addChamber = [&](const std::vector<uint32_t>& sub, const char* suf, std::vector<MaterialPtr>& dstMats) {
          if (sub.empty()) return;
          MaterialPtr m = origSp->material->clone();
          m->patch = origSp->material->patch;
          lampOrigColors_.push_back({m, m->color.getHex()});
          cand.parent->add(makeHalf(sub, suf, m));
          dstMats.push_back(m);
        };
        addChamber(idxUL, "_UL", tailUpperLMats_);
        addChamber(idxLL, "_LL", tailLowerLMats_);
        addChamber(idxUR, "_UR", tailUpperRMats_);
        addChamber(idxLR, "_LR", tailLowerRMats_);
        continue;
      }

      if (idxL.empty() || idxR.empty()) continue;

      MaterialPtr matL = origSp->material->clone();
      matL->patch = origSp->material->patch;
      MaterialPtr matR = origSp->material->clone();
      matR->patch = origSp->material->patch;
      lampOrigColors_.push_back({matL, matL->color.getHex()});
      lampOrigColors_.push_back({matR, matR->color.getHex()});

      auto mL = makeHalf(idxL, "_L", matL);
      auto mR = makeHalf(idxR, "_R", matR);
      cand.parent->remove(origSp);
      cand.parent->add(mL, mR);
      if (!idxRest.empty()) {
        auto mRest = makeHalf(idxRest, "_Rest", origSp->material);
        cand.parent->add(mRest);
      }
      if (cand.kind == 0) {
        headLMats_.push_back(matL);
        headRMats_.push_back(matR);
      } else if (cand.kind == 1) {
        headGlassLObjs_.push_back(mL);
        headGlassRObjs_.push_back(mR);
      } else if (cand.kind == 2) {
        tailLMats_.push_back(matL);
        tailRMats_.push_back(matR);
      } else if (cand.kind == 3) {
        blinkLMats_.push_back(matL);
        blinkRMats_.push_back(matR);
      }
    }
  }

  // Store side mirror glass boxes & dashboard top in `holder` space (scaled + grounded)
  const auto toHolderBox = [&](const LocalBox& b) -> std::array<double, 6> {
    return {b.x0 * rootScale_, b.y0 * rootScale_ + rootOffsetY_, b.z0 * rootScale_,
            b.x1 * rootScale_, b.y1 * rootScale_ + rootOffsetY_, b.z1 * rootScale_};
  };
  if (mirrorLBox.valid()) {
    mirrorBoxL_ = toHolderBox(mirrorLBox);
    hasMirrorL_ = true;
    // Only hide a mirror_frameinner if it actually sits in front of the glass; properly modeled inner frames sit behind the glass and must stay visible.
    for (const auto& [obj, zMax] : mirrorFrameInnerL) {
      if (zMax > mirrorLBox.z1 - 0.0005 && std::find(mirrorStaticParts_.begin(), mirrorStaticParts_.end(), obj) == mirrorStaticParts_.end()) {
        mirrorStaticParts_.push_back(obj);
      }
    }
  }
  if (mirrorInBox.valid()) {
    mirrorBoxIn_ = toHolderBox(mirrorInBox);
    hasMirrorIn_ = true;
  }
  if (mirrorRBox.valid()) {
    mirrorBoxR_ = toHolderBox(mirrorRBox);
    hasMirrorR_ = true;
    for (const auto& [obj, zMax] : mirrorFrameInnerR) {
      if (zMax > mirrorRBox.z1 - 0.0005 && std::find(mirrorStaticParts_.begin(), mirrorStaticParts_.end(), obj) == mirrorStaticParts_.end()) {
        mirrorStaticParts_.push_back(obj);
      }
    }
  }
  if (bodyBox.valid() && (bodyBox.x1 - bodyBox.x0) > 0.3 && (bodyBox.z1 - bodyBox.z0) > 0.5) {
    bodyBox_ = {bodyBox.x0, bodyBox.y0, bodyBox.z0, bodyBox.x1, bodyBox.y1, bodyBox.z1};
    hasBodyBox_ = true;
  }
  if (dashBox.valid()) {
    dashTopY_ = dashBox.y1 * rootScale_ + rootOffsetY_;
    hasDashTop_ = true;
  }

  // Create the overlay plane hidden (visible = false) and do NOT hide the original baked screen/cluster until bindCluster/bindNavScreen is called.
  const auto mountPlaneOverlay = [&](const ScreenPlane& sp, const char* name, double offsetN, double minW, double minH, int order) {
    const double w = std::max(minW, sp.width);
    const double h = std::max(minH, sp.height);
    MaterialParams mp;
    mp.color = Color(0xffffff);
    mp.side = Side::Double;
    mp.toneMapped = false;
    mp.polygonOffset = true;
    mp.polygonOffsetFactor = -2;
    mp.polygonOffsetUnits = -4;
    auto m = make<Mesh>(planeGeometry(w, h), basic(mp));
    m->name = name;
    m->position.copy(sp.center).addScaledVector(sp.normal, offsetN);
    Matrix4 basis;
    basis.makeBasis(sp.right, sp.up, sp.normal);
    m->quaternion.setFromRotationMatrix(basis);
    m->renderOrder = order;
    m->visible = false;
    inst_.root->add(m);
    return m;
  };

  // Build crisp upright built-in OEM sat-nav overlay + glowing interior hazard button
  const ScreenPlane& navPlane = navPlanePrio1.valid ? navPlanePrio1 : navPlanePrio2;
  if (navPlane.valid && inst_.root) {
    navOverlayMesh_ = mountPlaneOverlay(navPlane, "exp_nav_screen", isBidirectionalTram ? 0.015 : 0.005, 0.12, 0.065, 4);
    navSourceMesh_ = navPlane.sourceMesh;
    navSourceSingleEnd_ = navPlane.singleEnd;

    // Illuminated red hazard triangle button just above the OEM MFD bezel (for passenger cars)
    if (!isBidirectionalTram && !isTrailerOrHeavyAsset(assetId_)) {
      hazardBtnMat_ = basic({.color = Color(0x551212), .side = Side::Double, .toneMapped = false});
      hazardBtnMesh_ = make<Mesh>(planeGeometry(0.028, 0.018), hazardBtnMat_);
      hazardBtnMesh_->name = "exp_hazard_button";
      hazardBtnMesh_->position.copy(navPlane.center)
          .addScaledVector(navPlane.up, navPlane.height * 0.5 + 0.020)
          .addScaledVector(navPlane.normal, 0.006);
      hazardBtnMesh_->quaternion.copy(navOverlayMesh_->quaternion);
      hazardBtnMesh_->renderOrder = 4;
      inst_.root->add(hazardBtnMesh_);
    }
  }

  // Exact 0.0018 m offset preserves the 3D chrome speedometer/tachometer rings in front of the dial plane without clipping.
  if (clusterPlane.valid && inst_.root) {
    clusterOverlayMesh_ = mountPlaneOverlay(clusterPlane, "exp_gauge_cluster", 0.0018, 0.18, 0.075, 4);
    clusterSourceMesh_ = clusterPlane.sourceMesh;
    clusterSourceSingleEnd_ = clusterPlane.singleEnd;
  }

  // Build organic glowing 3D bulb cores & radial halos for turn signals, reverse, and brake/tail lamps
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
    const bool heavyOrTrailer = isTrailerOrHeavyAsset(assetId_);

    const auto makeGlowMat = [](int hex, double opacity, bool additive) {
      MaterialPtr m = spriteMaterial({.color = Color(hex), .map = lampGlowTexture(), .transparent = true, .opacity = opacity, .depthWrite = false});
      m->blending = additive ? Blending::Additive : Blending::Normal;
      m->toneMapped = false;
      return m;
    };

    // Dual-layer bulb sprite: saturated inner core (readable even against bright white paint in daylight) + additive radial bloom halo
    // Exact +3 mm (core) and +6 mm (halo) clearance along the normal avoids floating lamps.
    const auto addLampPair = [&](std::vector<ObjectPtr>& list, double x, double y, double z, double coreW, double coreH, double rotY, int coreHex, int haloHex, double haloSize) {
      const double nx = std::sin(rotY), nz = std::cos(rotY);
      auto core = make<Sprite>(makeGlowMat(coreHex, 0.96, false));
      core->position.set(x + nx * 0.003, y, z + nz * 0.003);
      core->scale.set(coreW, coreH, 1.0);
      core->renderOrder = 4;
      core->visible = false;
      lampOverlayGroup_->add(core);
      list.push_back(core);

      auto halo = make<Sprite>(makeGlowMat(haloHex, 0.86, true));
      halo->position.set(x + nx * 0.006, y, z + nz * 0.006);
      halo->scale.set(haloSize, haloSize, 1.0);
      halo->renderOrder = 5;
      halo->visible = false;
      lampOverlayGroup_->add(halo);
      list.push_back(halo);
    };

    const auto boxCoreSize = [](const LocalBox& b, double defW, double defH) -> std::pair<double, double> {
      if (!b.valid()) return {defW, defH};
      return {std::clamp((b.x1 - b.x0) * 1.15, 0.10, 0.26), std::clamp((b.y1 - b.y0) * 1.15, 0.08, 0.18)};
    };

    // Front-L / Front-R turn signals (skip front lamps on trailers)
    const bool isTrailer = containsAny(lowerStr(assetId_), {"trailer"});
    const bool isBus = containsAny(lowerStr(assetId_), {"bus_", "coach"});
    if (!isTrailer) {
      const double fTurnLX = frontTurnL.valid() ? (frontTurnL.x0 + frontTurnL.x1) * 0.5 : (headLBox.valid() ? headLBox.x0 + 0.06 : -halfW * 0.68);
      const double fTurnRX = frontTurnR.valid() ? (frontTurnR.x0 + frontTurnR.x1) * 0.5 : (headRBox.valid() ? headRBox.x1 - 0.06 : halfW * 0.68);
      const double fTurnYL = frontTurnL.valid() ? (frontTurnL.y0 + frontTurnL.y1) * 0.5 : (headLBox.valid() ? (headLBox.y0 + headLBox.y1) * 0.5 : minY + bodyH * 0.44);
      const double fTurnYR = frontTurnR.valid() ? (frontTurnR.y0 + frontTurnR.y1) * 0.5 : fTurnYL;
      const double fTurnZL = frontTurnL.valid() ? frontTurnL.z0 : (headLBox.valid() ? headLBox.z0 : zFront);
      const double fTurnZR = frontTurnR.valid() ? frontTurnR.z0 : (headRBox.valid() ? headRBox.z0 : zFront);
      const auto [fwL, fhL] = boxCoreSize(frontTurnL, 0.14, 0.12);
      const auto [fwR, fhR] = boxCoreSize(frontTurnR, 0.14, 0.12);
      addLampPair(blinkFLObjs_, fTurnLX, fTurnYL, fTurnZL, fwL, fhL, PI, 0xffaa00, 0xff8c00, 0.38);
      addLampPair(blinkFRObjs_, fTurnRX, fTurnYR, fTurnZR, fwR, fhR, PI, 0xffaa00, 0xff8c00, 0.38);

      // Front-L / Front-R headlight projector glow cores & halos (allows individual FL vs FR bulb kill!)
      const double hLX = headLBox.valid() ? (headLBox.x0 + headLBox.x1) * 0.5 : -halfW * 0.68;
      const double hLY = headLBox.valid() ? (headLBox.y0 + headLBox.y1) * 0.5 : minY + bodyH * 0.44;
      const double hLZ = headLBox.valid() ? headLBox.z0 - 0.012 : zFront - 0.012;
      const double hRX = headRBox.valid() ? (headRBox.x0 + headRBox.x1) * 0.5 : halfW * 0.68;
      const double hRY = headRBox.valid() ? (headRBox.y0 + headRBox.y1) * 0.5 : hLY;
      const double hRZ = headRBox.valid() ? headRBox.z0 - 0.012 : zFront - 0.012;
      const auto [hwL, hhL] = boxCoreSize(headLBox, 0.16, 0.11);
      const auto [hwR, hhR] = boxCoreSize(headRBox, 0.16, 0.11);
      addLampPair(headLObjs_, hLX, hLY, hLZ, hwL, hhL, PI, 0xfff8dc, 0xfff0b8, 0.34);
      addLampPair(headRObjs_, hRX, hRY, hRZ, hwR, hhR, PI, 0xfff8dc, 0xfff0b8, 0.34);
    }

    // Side fender / mirror turn repeaters: ONLY place at exact detected repeater lens or on passenger cars (never floating on cargo boxes!)
    if (sideTurnL.valid()) {
      addLampPair(blinkLObjs_, sideTurnL.x0, (sideTurnL.y0 + sideTurnL.y1) * 0.5, (sideTurnL.z0 + sideTurnL.z1) * 0.5, 0.085, 0.055, -PI * 0.5, 0xffa800, 0xff8800, 0.22);
    } else if (!heavyOrTrailer && bodyH < 1.95) {
      addLampPair(blinkLObjs_, -halfW, minY + bodyH * 0.50, zFront * 0.38, 0.085, 0.055, -PI * 0.5, 0xffa800, 0xff8800, 0.22);
    }
    if (sideTurnR.valid()) {
      addLampPair(blinkRObjs_, sideTurnR.x1, (sideTurnR.y0 + sideTurnR.y1) * 0.5, (sideTurnR.z0 + sideTurnR.z1) * 0.5, 0.085, 0.055, PI * 0.5, 0xffa800, 0xff8800, 0.22);
    } else if (!heavyOrTrailer && bodyH < 1.95) {
      addLampPair(blinkRObjs_, halfW, minY + bodyH * 0.50, zFront * 0.38, 0.085, 0.055, PI * 0.5, 0xffa800, 0xff8800, 0.22);
    }

    // Accurate taillight clustering: filter roof markers and lower reflectors and project onto the local curved surface zSurf.
    const RearLampFit tailFitL = fitRearCluster(rearTailLPts, minY, halfWAll, isBus, true);
    const RearLampFit tailFitR = fitRearCluster(rearTailRPts, minY, halfWAll, isBus, true);
    const RearLampFit brakeFitL = fitRearCluster(rearBrakeLPts, minY, halfWAll, isBus, true);
    const RearLampFit brakeFitR = fitRearCluster(rearBrakeRPts, minY, halfWAll, isBus, true);
    const RearLampFit turnFitL = fitRearCluster(rearTurnLPts, minY, halfWAll, isBus, false);
    const RearLampFit turnFitR = fitRearCluster(rearTurnRPts, minY, halfWAll, isBus, false);
    RearLampFit revFitL = fitRearCluster(rearRevLPts, minY, halfWAll, false, false);
    RearLampFit revFitR = fitRearCluster(rearRevRPts, minY, halfWAll, false, false);
    if (!revFitL.valid && !revFitR.valid) {
      revFitL = fitRearCluster(rearRevFbLPts, minY, halfWAll, false, false);
      revFitR = fitRearCluster(rearRevFbRPts, minY, halfWAll, false, false);
    }

    const RearLampFit& tFitL = tailFitL.valid ? tailFitL : brakeFitL;
    const RearLampFit& tFitR = tailFitR.valid ? tailFitR : brakeFitR;
    const RearLampFit& bFitL = brakeFitL.valid ? brakeFitL : tailFitL;
    const RearLampFit& bFitR = brakeFitR.valid ? brakeFitR : tailFitR;

    const auto fallbackRearY = [&]() {
      if (tFitL.valid) return tFitL.cy;
      if (tFitR.valid) return tFitR.cy;
      return heavyOrTrailer ? (minY + 0.84) : (minY + bodyH * 0.52);
    };
    const double defRearY = fallbackRearY();
    const double defRearZ = tFitL.valid ? tFitL.cz : (tFitR.valid ? tFitR.cz : zRear);

    // Snap a recessed inner bulb (e.g., amber_bulb) onto the outer lens surface at the same (x, y).
    const auto snapToOuterLens = [](double z, double qx, double qy, const RearLampFit& outer) {
      if (!outer.valid) return z;
      const double oz = outer.zSurf(qx, qy, true);
      if (oz > z && (oz - z) < 0.12) return oz;
      return z;
    };

    // Rear turn signals (when amber_bulb is absent on LOD2, snap to the actual zSurf of the taillight block).
    // When real 3D amber turn meshes are present, use a tight additive bloom halo instead of an opaque ball!
    const bool hasRealTailMesh = !tailUpperLMats_.empty() || !tailUpperRMats_.empty() ||
                                 !tailLMats_.empty() || !tailRMats_.empty() || !tailMats_.empty();
    const bool hasRealRevMesh = !reverseMats_.empty();
    const bool hasRealTurnMesh = !blinkLMats_.empty() || !blinkRMats_.empty();
    const bool hasRealChmslMesh = !chmslMats_.empty();

    const auto addBloomHalo = [&](std::vector<ObjectPtr>& list, const MaterialPtr& haloMat,
                                  double x, double y, double z, double haloW, double haloH, double zOff = 0.006) {
      auto halo = make<Sprite>(haloMat);
      halo->position.set(x, y, z + zOff);
      halo->scale.set(haloW, haloH, 1.0);
      halo->renderOrder = 5;
      halo->visible = false;
      lampOverlayGroup_->add(halo);
      list.push_back(halo);
    };

    const double rTurnLX = turnFitL.valid ? turnFitL.cx : (tFitL.valid ? tFitL.box.x0 + std::min(0.06, tFitL.w * 0.25) : -halfW * 0.72);
    const double rTurnLY = turnFitL.valid ? turnFitL.cy : (tFitL.valid ? tFitL.cy : defRearY);
    const double rTurnLZ = turnFitL.valid ? snapToOuterLens(turnFitL.zSurf(rTurnLX, rTurnLY), rTurnLX, rTurnLY, tFitL)
                                          : (tFitL.valid ? tFitL.zSurf(rTurnLX, rTurnLY) : defRearZ);
    const double rTurnRX = turnFitR.valid ? turnFitR.cx : (tFitR.valid ? tFitR.box.x1 - std::min(0.06, tFitR.w * 0.25) : halfW * 0.72);
    const double rTurnRY = turnFitR.valid ? turnFitR.cy : (tFitR.valid ? tFitR.cy : defRearY);
    const double rTurnRZ = turnFitR.valid ? snapToOuterLens(turnFitR.zSurf(rTurnRX, rTurnRY), rTurnRX, rTurnRY, tFitR)
                                          : (tFitR.valid ? tFitR.zSurf(rTurnRX, rTurnRY) : defRearZ);
    if (hasRealTurnMesh && turnFitL.valid && turnFitR.valid) {
      MaterialPtr rearTurnHalo = makeGlowMat(0xff9e00, 0.68, true);
      addBloomHalo(blinkRLObjs_, rearTurnHalo, rTurnLX, rTurnLY, rTurnLZ, 0.21, 0.17);
      addBloomHalo(blinkRRObjs_, rearTurnHalo, rTurnRX, rTurnRY, rTurnRZ, 0.21, 0.17);
    } else {
      const auto [rtwL, rthL] = boxCoreSize(turnFitL.box, 0.17, 0.12);
      const auto [rtwR, rthR] = boxCoreSize(turnFitR.box, 0.17, 0.12);
      addLampPair(blinkRLObjs_, rTurnLX, rTurnLY, rTurnLZ, rtwL, rthL, 0.0, 0xffaa00, 0xff8c00, 0.34);
      addLampPair(blinkRRObjs_, rTurnRX, rTurnRY, rTurnRZ, rtwR, rthR, 0.0, 0xffaa00, 0xff8c00, 0.34);
    }

    // Reverse lamps: do NOT synthesize a fake left lamp if the model only has a right one (like the European bus_citaro).
    const bool anyRevDetected = revFitL.valid || revFitR.valid;
    const bool mountRevL = anyRevDetected ? revFitL.valid : true;
    const bool mountRevR = anyRevDetected ? revFitR.valid : true;
    double revLX = 0.0, revLY = 0.0, revLZ = 0.0;
    double revRX = 0.0, revRY = 0.0, revRZ = 0.0;
    MaterialPtr revHaloMat = hasRealRevMesh ? makeGlowMat(0xeef6ff, 0.52, true) : nullptr;
    if (mountRevL) {
      revLX = revFitL.valid ? revFitL.cx : (tFitL.valid ? tFitL.box.x1 - std::min(0.06, tFitL.w * 0.25) : -halfW * 0.58);
      revLY = revFitL.valid ? revFitL.cy : (tFitL.valid ? tFitL.cy : rTurnLY);
      revLZ = revFitL.valid ? snapToOuterLens(revFitL.zSurf(revLX, revLY), revLX, revLY, tFitL)
                            : (tFitL.valid ? tFitL.zSurf(revLX, revLY) : defRearZ);
      if (hasRealRevMesh && revFitL.valid) {
        const double rw = std::clamp(revFitL.w * 1.15, 0.11, 0.18);
        const double rh = std::clamp(revFitL.h * 1.35, 0.09, 0.14);
        addBloomHalo(revLObjs_, revHaloMat, revLX, revLY, revLZ, rw, rh);
      } else {
        const auto [rwL, rhL] = boxCoreSize(revFitL.box, 0.14, 0.10);
        addLampPair(revLObjs_, revLX, revLY, revLZ, rwL, rhL, 0.0, 0xffffff, 0xeef6ff, 0.28);
      }
    }
    if (mountRevR) {
      revRX = revFitR.valid ? revFitR.cx : (tFitR.valid ? tFitR.box.x0 + std::min(0.06, tFitR.w * 0.25) : halfW * 0.58);
      revRY = revFitR.valid ? revFitR.cy : (tFitR.valid ? tFitR.cy : rTurnRY);
      revRZ = revFitR.valid ? snapToOuterLens(revFitR.zSurf(revRX, revRY), revRX, revRY, tFitR)
                            : (tFitR.valid ? tFitR.zSurf(revRX, revRY) : defRearZ);
      if (hasRealRevMesh && revFitR.valid) {
        const double rw = std::clamp(revFitR.w * 1.15, 0.11, 0.18);
        const double rh = std::clamp(revFitR.h * 1.35, 0.09, 0.14);
        addBloomHalo(revRObjs_, revHaloMat, revRX, revRY, revRZ, rw, rh);
      } else {
        const auto [rwR, rhR] = boxCoreSize(revFitR.box, 0.14, 0.10);
        addLampPair(revRObjs_, revRX, revRY, revRZ, rwR, rhR, 0.0, 0xffffff, 0xeef6ff, 0.28);
      }
    }

    // Rear tail running lamps & intense brake lamps:
    // - On real 3D GLB taillights (`hasRealTailMesh`), NEVER paint an opaque Normal-blended circular sprite
    //   that hides the 3D optics or overlaps the middle white reverse lens! Let the 3D reflectors & lenses glow
    //   via PBR emissive, accented ONLY by subtle tight Additive bloom halos centered strictly on the lit red chamber(s).
    // - On multi-chamber vertical clusters (e.g. VW Passat B5.5 3BG), split vertices cleanly around the center
    //   clear/amber band (`revMidY`) into Upper (Brake + Tail) and Lower (Running Tail) anchors!
    tailOverlayMat_ = makeGlowMat(0xc80c08, 0.78, false);
    tailHaloMat_ = makeGlowMat(0xe8100a, hasRealTailMesh ? 0.24 : 0.48, true);
    brakeOverlayMat_ = makeGlowMat(0xe80a06, 0.96, false);
    brakeHaloMat_ = makeGlowMat(0xe80c06, hasRealTailMesh ? 0.42 : 0.80, true);
    const auto addRedPair = [&](std::vector<ObjectPtr>& list, const MaterialPtr& coreMat, const MaterialPtr& haloMat,
                                double x, double y, double z, double cw, double ch, double haloSz) {
      auto core = make<Sprite>(coreMat);
      core->position.set(x, y, z + 0.003);
      core->scale.set(cw, ch, 1.0);
      core->renderOrder = 4;
      core->visible = false;
      lampOverlayGroup_->add(core);
      list.push_back(core);

      auto halo = make<Sprite>(haloMat);
      halo->position.set(x, y, z + 0.006);
      halo->scale.set(haloSz, haloSz, 1.0);
      halo->renderOrder = 5;
      halo->visible = false;
      lampOverlayGroup_->add(halo);
      list.push_back(halo);
    };

    // Fit upper & lower red sub-chambers when a clear reverse / amber band sits vertically between red chambers.
    const auto splitRedChamberPts = [&](const std::vector<Vector3>& src, const RearLampFit& revFit, const RearLampFit& altRevFit,
                                        const RearLampFit& turnFit, RearLampFit& outUpper, RearLampFit& outLower) -> bool {
      double splitY = 0.0;
      if (revFit.valid) splitY = revFit.cy;
      else if (altRevFit.valid) splitY = altRevFit.cy;
      else if (turnFit.valid) splitY = turnFit.cy;
      else return false;
      std::vector<Vector3> upperPts, lowerPts;
      upperPts.reserve(src.size() / 2);
      lowerPts.reserve(src.size() / 2);
      for (const Vector3& p : src) {
        if (p.y > splitY + 0.025) upperPts.push_back(p);
        else if (p.y < splitY - 0.025) lowerPts.push_back(p);
      }
      if (upperPts.size() < 6 || lowerPts.size() < 6) return false;
      outUpper = fitRearCluster(upperPts, minY, halfWAll, isBus, true);
      outLower = fitRearCluster(lowerPts, minY, halfWAll, isBus, true);
      return outUpper.valid && outLower.valid;
    };
    RearLampFit upperFitL, lowerFitL, upperFitR, lowerFitR;
    const bool multiFitL = !brakeFitL.valid && splitRedChamberPts(rearTailLPts, revFitL, revFitR, turnFitL, upperFitL, lowerFitL);
    const bool multiFitR = !brakeFitR.valid && splitRedChamberPts(rearTailRPts, revFitR, revFitL, turnFitR, upperFitR, lowerFitR);

    double tLX = tFitL.valid ? tFitL.cx : -halfW * 0.68;
    double tLY = tFitL.valid ? tFitL.cy : defRearY;
    double tLZ = tFitL.valid ? tFitL.zSurf(tLX, tLY) : defRearZ;
    double tRX = tFitR.valid ? tFitR.cx : halfW * 0.68;
    double tRY = tFitR.valid ? tFitR.cy : defRearY;
    double tRZ = tFitR.valid ? tFitR.zSurf(tRX, tRY) : defRearZ;

    if (hasRealTailMesh) {
      // Left side: tight additive bloom strictly on lit red chamber(s), ZERO opaque phantom ball!
      if (multiFitL) {
        const double uX = upperFitL.cx, uY = upperFitL.cy, uZ = upperFitL.zSurf(uX, uY);
        const double lX = lowerFitL.cx, lY = lowerFitL.cy, lZ = lowerFitL.zSurf(lX, lY);
        const double uSz = std::clamp(std::max(upperFitL.w, upperFitL.h) * 1.25, 0.13, 0.18);
        const double lSz = std::clamp(std::max(lowerFitL.w, lowerFitL.h) * 1.25, 0.13, 0.18);
        const double bSz = std::clamp(std::max(upperFitL.w, upperFitL.h) * 1.55, 0.16, 0.22);
        addBloomHalo(tailLObjs_, tailHaloMat_, uX, uY, uZ, uSz, uSz);
        addBloomHalo(tailLowerLObjs_, tailHaloMat_, lX, lY, lZ, lSz, lSz);
        addBloomHalo(brakeLObjs_, brakeHaloMat_, uX, uY, uZ, bSz, bSz);
        tLX = uX; tLY = uY; tLZ = uZ;
      } else {
        const double tSz = std::clamp(std::max(tFitL.w, tFitL.h) * 1.15, 0.14, 0.21);
        addBloomHalo(tailLObjs_, tailHaloMat_, tLX, tLY, tLZ, tSz, tSz);
        const double bLX = bFitL.valid ? bFitL.cx : -halfW * 0.68;
        const double bLY = bFitL.valid ? (brakeFitL.valid ? bFitL.cy : (bFitL.box.y0 * 0.4 + bFitL.box.y1 * 0.6)) : defRearY;
        const double bLZ = bFitL.valid ? bFitL.zSurf(bLX, bLY) : defRearZ;
        const double bSz = std::clamp(std::max(bFitL.w, bFitL.h) * 1.35, 0.17, 0.24);
        addBloomHalo(brakeLObjs_, brakeHaloMat_, bLX, bLY, bLZ, bSz, bSz);
      }
      // Right side: tight additive bloom strictly on lit red chamber(s), ZERO opaque phantom ball!
      if (multiFitR) {
        const double uX = upperFitR.cx, uY = upperFitR.cy, uZ = upperFitR.zSurf(uX, uY);
        const double lX = lowerFitR.cx, lY = lowerFitR.cy, lZ = lowerFitR.zSurf(lX, lY);
        const double uSz = std::clamp(std::max(upperFitR.w, upperFitR.h) * 1.25, 0.13, 0.18);
        const double lSz = std::clamp(std::max(lowerFitR.w, lowerFitR.h) * 1.25, 0.13, 0.18);
        const double bSz = std::clamp(std::max(upperFitR.w, upperFitR.h) * 1.55, 0.16, 0.22);
        addBloomHalo(tailRObjs_, tailHaloMat_, uX, uY, uZ, uSz, uSz);
        addBloomHalo(tailLowerRObjs_, tailHaloMat_, lX, lY, lZ, lSz, lSz);
        addBloomHalo(brakeRObjs_, brakeHaloMat_, uX, uY, uZ, bSz, bSz);
        tRX = uX; tRY = uY; tRZ = uZ;
      } else {
        const double tSz = std::clamp(std::max(tFitR.w, tFitR.h) * 1.15, 0.14, 0.21);
        addBloomHalo(tailRObjs_, tailHaloMat_, tRX, tRY, tRZ, tSz, tSz);
        const double bRX = bFitR.valid ? bFitR.cx : halfW * 0.68;
        const double bRY = bFitR.valid ? (brakeFitR.valid ? bFitR.cy : (bFitR.box.y0 * 0.4 + bFitR.box.y1 * 0.6)) : defRearY;
        const double bRZ = bFitR.valid ? bFitR.zSurf(bRX, bRY) : defRearZ;
        const double bSz = std::clamp(std::max(bFitR.w, bFitR.h) * 1.35, 0.17, 0.24);
        addBloomHalo(brakeRObjs_, brakeHaloMat_, bRX, bRY, bRZ, bSz, bSz);
      }
    } else {
      // Legacy / distant LOD2 vehicles lacking dedicated 3D taillight meshes: keep fallback core+halo sprites.
      const auto [twL, thL] = boxCoreSize(tFitL.box, 0.16, 0.11);
      const auto [twR, thR] = boxCoreSize(tFitR.box, 0.16, 0.11);
      addRedPair(tailLObjs_, tailOverlayMat_, tailHaloMat_, tLX, tLY, tLZ, twL, thL, 0.30);
      addRedPair(tailRObjs_, tailOverlayMat_, tailHaloMat_, tRX, tRY, tRZ, twR, thR, 0.30);

      const double bLX = bFitL.valid ? bFitL.cx : -halfW * 0.68;
      const double bLY = bFitL.valid ? (brakeFitL.valid ? bFitL.cy : (bFitL.box.y0 * 0.4 + bFitL.box.y1 * 0.6)) : defRearY;
      const double bLZ = bFitL.valid ? bFitL.zSurf(bLX, bLY) : defRearZ;
      const double bRX = bFitR.valid ? bFitR.cx : halfW * 0.68;
      const double bRY = bFitR.valid ? (brakeFitR.valid ? bFitR.cy : (bFitR.box.y0 * 0.4 + bFitR.box.y1 * 0.6)) : defRearY;
      const double bRZ = bFitR.valid ? bFitR.zSurf(bRX, bRY) : defRearZ;
      const auto [bwL, bhL] = boxCoreSize(bFitL.box, 0.19, 0.13);
      const auto [bwR, bhR] = boxCoreSize(bFitR.box, 0.19, 0.13);
      addRedPair(brakeLObjs_, brakeOverlayMat_, brakeHaloMat_, bLX, bLY, bLZ, bwL, bhL, 0.38);
      addRedPair(brakeRObjs_, brakeOverlayMat_, brakeHaloMat_, bRX, bRY, bRZ, bwR, bhR, 0.38);
    }

    // Center high-mounted stop lamp (CHMSL): crisp wide rectangular emissive strip glow (never a circular ball!).
    if (!chmslPts.empty()) {
      const RearLampFit chFit = fitRearCluster(chmslPts, minY, halfWAll, false, false);
      if (chFit.valid) {
        const double cw = std::clamp(chFit.w * 1.12, 0.20, 0.38);
        const double ch = std::clamp(chFit.h * 1.65, 0.036, 0.060);
        if (hasRealChmslMesh) {
          addBloomHalo(chmslObjs_, makeGlowMat(0xff2818, 0.42, true), chFit.cx, chFit.cy, chFit.cz, cw, ch, 0.005);
        } else {
          auto chmsl = make<Sprite>(brakeOverlayMat_);
          chmsl->position.set(chFit.cx, chFit.cy, chFit.cz + 0.003);
          chmsl->scale.set(cw, ch, 1.0);
          chmsl->renderOrder = 4;
          chmsl->visible = false;
          lampOverlayGroup_->add(chmsl);
          chmslObjs_.push_back(chmsl);
        }
      }
    }

    // Export exact local taillight anchors in `holder` space (accounting for scale and ground alignment).
    const auto toHolder = [&](double x, double y, double z) {
      return Vector3(x * rootScale_, y * rootScale_ + rootOffsetY_, z * rootScale_);
    };
    rearAnchors_.valid = true;
    rearAnchors_.hasTailL = true;
    rearAnchors_.hasTailR = true;
    rearAnchors_.tailL = toHolder(tLX, tLY, tLZ);
    rearAnchors_.tailR = toHolder(tRX, tRY, tRZ);
    rearAnchors_.hasTurnL = true;
    rearAnchors_.hasTurnR = true;
    rearAnchors_.turnL = toHolder(rTurnLX, rTurnLY, rTurnLZ);
    rearAnchors_.turnR = toHolder(rTurnRX, rTurnRY, rTurnRZ);
    rearAnchors_.hasRevL = mountRevL;
    rearAnchors_.hasRevR = mountRevR;
    if (mountRevL) rearAnchors_.revL = toHolder(revLX, revLY, revLZ);
    if (mountRevR) rearAnchors_.revR = toHolder(revRX, revRY, revRZ);
    rearAnchors_.zRear = std::max(tLZ, tRZ) * rootScale_;

    // Snapshot rest positions of per-corner lamp overlay sprites so they track deformed JBeam corners cleanly
    auto recCorner = [&](int corner, const std::vector<ObjectPtr>& list) {
      for (const ObjectPtr& o : list) {
        if (o) cornerLampRestPos_[static_cast<size_t>(corner)].push_back({o, o->position});
      }
    };
    recCorner(0, headLObjs_);
    recCorner(0, blinkFLObjs_);
    recCorner(1, headRObjs_);
    recCorner(1, blinkFRObjs_);
    recCorner(2, tailLObjs_);
    recCorner(2, tailLowerLObjs_);
    recCorner(2, brakeLObjs_);
    recCorner(2, blinkRLObjs_);
    recCorner(2, revLObjs_);
    recCorner(3, tailRObjs_);
    recCorner(3, tailLowerRObjs_);
    recCorner(3, brakeRObjs_);
    recCorner(3, blinkRRObjs_);
    recCorner(3, revRObjs_);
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

  // Steering and wheel pivots (up to 8 wheels: FL, FR, RL, RR, ML, MR, RL2, RR2, including the 2nd steering axle on 8x8)
  steerFL_ = grabAny({"Wheel_Steer_FL", "Wheel_SteerPivot_FL", "Wheel_FL_Steer", "Wheel_FL_Steer_Pivot", "Wheel_Ax1_L_Steer", "Wheel_TR_FL_Steer", "FrontFork"});
  steerFR_ = grabAny({"Wheel_Steer_FR", "Wheel_SteerPivot_FR", "Wheel_FR_Steer", "Wheel_FR_Steer_Pivot", "Wheel_Ax1_R_Steer", "Wheel_TR_FR_Steer"});
  steerML_ = grabAny({"Wheel_ML_Steer_Pivot", "Wheel_ML_Steer", "Wheel_Steer_ML", "Wheel_SteerPivot_ML"});
  steerMR_ = grabAny({"Wheel_MR_Steer_Pivot", "Wheel_MR_Steer", "Wheel_Steer_MR", "Wheel_SteerPivot_MR"});
  steerRL_ = grabAny({"Wheel_RL_Steer", "Wheel_RL_Steer_Pivot", "Wheel_Ax3_L_Steer"});
  steerRR_ = grabAny({"Wheel_RR_Steer", "Wheel_RR_Steer_Pivot", "Wheel_Ax3_R_Steer"});
  bikeSteer_ = grabAny({"Steer_Turn_Pivot"});
  bikeSprocket_ = grabAny({"Sprocket_F_Spin"});
  bikeCrank_ = grabAny({"Engine_Crank_Pivot"});

  // 8 fixed slots: 0=FL, 1=FR, 2=RL, 3=RR, 4=ML, 5=MR, 6=RL2, 7=RR2
  const std::array<std::initializer_list<const char*>, 8> hubNames = {{
      {"Wheel_Steer_FL", "Wheel_SteerPivot_FL", "Wheel_FL_Steer", "Wheel_FL_Steer_Pivot", "Wheel_Ax1_L_Steer", "Wheel_TR_FL_Steer", "Wheel_FL", "Wheel_L1", "Wheel_SpinPivot_FL", "Wheel_Spin_FL", "Wheel_FL_Spin_Pivot", "Wheel_FL_Spin", "Wheel_F_Spin"},
      {"Wheel_Steer_FR", "Wheel_SteerPivot_FR", "Wheel_FR_Steer", "Wheel_FR_Steer_Pivot", "Wheel_Ax1_R_Steer", "Wheel_TR_FR_Steer", "Wheel_FR", "Wheel_R1", "Wheel_SpinPivot_FR", "Wheel_Spin_FR", "Wheel_FR_Spin_Pivot", "Wheel_FR_Spin"},
      {"Wheel_Steer_RL", "Wheel_SteerPivot_RL", "Wheel_RL_Steer", "Wheel_RL_Steer_Pivot", "Wheel_RL_Static_Pivot", "Wheel_RL_Carrier", "Wheel_RL_Hub", "Wheel_Ax2_L_Steer", "Wheel_TR_RL_Spin", "Wheel_RL", "Wheel_L2", "Wheel_SpinPivot_RL", "Wheel_Spin_RL", "Wheel_RL_Spin_Pivot", "Wheel_RL_Spin", "Wheel_RL1_Spin", "Wheel_R_Spin"},
      {"Wheel_Steer_RR", "Wheel_SteerPivot_RR", "Wheel_RR_Steer", "Wheel_RR_Steer_Pivot", "Wheel_RR_Static_Pivot", "Wheel_RR_Carrier", "Wheel_RR_Hub", "Wheel_Ax2_R_Steer", "Wheel_TR_RR_Spin", "Wheel_RR", "Wheel_R2", "Wheel_SpinPivot_RR", "Wheel_Spin_RR", "Wheel_RR_Spin_Pivot", "Wheel_RR_Spin", "Wheel_RR1_Spin"},
      {"Wheel_ML_Steer_Pivot", "Wheel_ML_Steer", "Wheel_Steer_ML", "Wheel_SteerPivot_ML", "Wheel_ML_Spin_Pivot", "Wheel_ML_Spin", "Wheel_SpinPivot_ML", "Wheel_Spin_ML", "Wheel_ML"},
      {"Wheel_MR_Steer_Pivot", "Wheel_MR_Steer", "Wheel_Steer_MR", "Wheel_SteerPivot_MR", "Wheel_MR_Spin_Pivot", "Wheel_MR_Spin", "Wheel_SpinPivot_MR", "Wheel_Spin_MR", "Wheel_MR"},
      {"Wheel_RL2_Steer_Pivot", "Wheel_RL2_Steer", "Wheel_RL2_Spin_Pivot", "Wheel_RL2_Spin", "Wheel_Ax3_L_Steer", "Wheel_L3"},
      {"Wheel_RR2_Steer_Pivot", "Wheel_RR2_Steer", "Wheel_RR2_Spin_Pivot", "Wheel_RR2_Spin", "Wheel_Ax3_R_Steer", "Wheel_R3"},
  }};
  const std::array<std::initializer_list<const char*>, 8> spinNames = {{
      {"Wheel_Spin_FL", "Wheel_SpinPivot_FL", "Wheel_FL_Spin_Pivot", "Wheel_FL_Spin", "Wheel_Ax1_L_Spin", "Wheel_TR_FL_Spin", "Wheel_F_Spin", "Wheel_FL", "Wheel_L1"},
      {"Wheel_Spin_FR", "Wheel_SpinPivot_FR", "Wheel_FR_Spin_Pivot", "Wheel_FR_Spin", "Wheel_Ax1_R_Spin", "Wheel_TR_FR_Spin", "Wheel_FR", "Wheel_R1"},
      {"Wheel_Spin_RL", "Wheel_SpinPivot_RL", "Wheel_RL_Spin_Pivot", "Wheel_RL_Spin", "Wheel_Ax2_L_Spin", "Wheel_TR_RL_Spin", "Wheel_R_Spin", "Wheel_RL", "Wheel_RL1_Spin", "Wheel_L2"},
      {"Wheel_Spin_RR", "Wheel_SpinPivot_RR", "Wheel_RR_Spin_Pivot", "Wheel_RR_Spin", "Wheel_Ax2_R_Spin", "Wheel_TR_RR_Spin", "Wheel_RR", "Wheel_RR1_Spin", "Wheel_R2"},
      {"Wheel_ML_Spin_Pivot", "Wheel_ML_Spin", "Wheel_Spin_ML", "Wheel_SpinPivot_ML", "Wheel_ML"},
      {"Wheel_MR_Spin_Pivot", "Wheel_MR_Spin", "Wheel_Spin_MR", "Wheel_SpinPivot_MR", "Wheel_MR"},
      {"Wheel_RL2_Spin_Pivot", "Wheel_RL2_Spin", "Wheel_Ax3_L_Spin", "Wheel_L3"},
      {"Wheel_RR2_Spin_Pivot", "Wheel_RR2_Spin", "Wheel_Ax3_R_Spin", "Wheel_R3"},
  }};
  for (size_t i = 0; i < 8; i++) {
    hubWheels_[i] = grabAny(hubNames[i]);
    spinWheels_[i] = grabAny(spinNames[i]);
  }
  if (inst_.root) {
    inst_.root->updateMatrixWorld(true);
    Matrix4 invRoot = inst_.root->matrixWorld.clone().invert();
    for (size_t i = 0; i < 8; i++) {
      const Pivot& hp = hubWheels_[i].ok() ? hubWheels_[i] : spinWheels_[i];
      if (!hp.ok()) continue;
      Matrix4 rel;
      rel.multiplyMatrices(invRoot, hp.g->matrixWorld);
      const double rx = rel.elements[12] * rootScale_;
      const double ry = rel.elements[13] * rootScale_ + rootOffsetY_;
      const double rz = rel.elements[14] * rootScale_;
      wheelRestLocal_[i].set(rx, ry, rz);
      hasWheelRest_[i] = true;
      LocalBox wb;
      const std::shared_ptr<Group>& meas = spinWheels_[i].ok() ? spinWheels_[i].g : hp.g;
      meas->traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh) return;
        const LocalBox mb = meshBoxInRoot(static_cast<Mesh&>(o), invRoot);
        if (mb.valid()) {
          wb.expand(Vector3(mb.x0, mb.y0, mb.z0));
          wb.expand(Vector3(mb.x1, mb.y1, mb.z1));
        }
      });
      if (wb.valid() && (wb.y1 - wb.y0) > 0.25) {
        wheelRadiusLocal_[i] = std::clamp(0.5 * (wb.y1 - wb.y0) * rootScale_, 0.18, 0.95);
      } else if (ry > 0.18 && ry < 0.95) {
        wheelRadiusLocal_[i] = ry;
      }
    }
  }
  // 3.0.0: detect sliding side door vans (T4, Kastenwagen, Sprinter) so doorRR slides along rail instead of swinging
  slidingRightDoor_ = (assetId_ == "t4" || assetId_ == "kastenwagen" || assetId_ == "minibus_sprinter");
  if (!slidingRightDoor_ && doorRR_.ok()) {
    const std::string lo = lowerStr(doorRR_.g->name);
    if (containsAny(lo, {"slide", "sidedoor", "side_door"})) slidingRightDoor_ = true;
  }
  // Collect trailer tarp / curtain meshes for 3.0.0 Full / Partial / Removed tarp toggle
  tarpMeshes_.clear();
  if (inst_.root && containsAny(assetId_, {"trailer"})) {
    inst_.root->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      auto& m = static_cast<Mesh&>(o);
      const std::string no = lowerStr(o.name);
      const std::string mn = m.material ? lowerStr(m.material->name) : "";
      if (containsAny(no, {"tarp", "canopy", "curtain", "plane", "bow", "spriegel"}) || containsAny(mn, {"tarp", "canopy", "curtain", "vinyl"})) {
        tarpMeshes_.push_back(&o);
      }
    });
  }
  // Shared crisp DriveSim.org decal textures: dark ink for light paint, white ink for dark/black paint
  const auto makeBrandTex = [](bool lightInk) -> TexturePtr {
    Canvas cv(512, 96);
    Ctx2D g = cv.getContext2D();
    g.clearRect(0, 0, 512, 96);
    g.font("700 62px system-ui, -apple-system, sans-serif");
    g.textAlign("center");
    g.textBaseline("middle");
    if (lightInk) {
      g.fillStyle("rgba(10,16,26,0.72)");
      g.fillText("DriveSim.org", 258, 50);
      g.fillStyle("#f4f8ff");
      g.fillText("DriveSim.org", 256, 48);
    } else {
      g.fillStyle("rgba(255,255,255,0.90)");
      g.fillText("DriveSim.org", 258, 50);
      g.fillStyle("#0e2a5c");
      g.fillText("DriveSim.org", 256, 48);
    }
    TexturePtr tex = canvasTexture(cv);
    tex->srgb = true;
    return tex;
  };
  static TexturePtr brandTexDark;
  static TexturePtr brandTexLight;
  if (!brandTexDark) brandTexDark = makeBrandTex(false);
  if (!brandTexLight) brandTexLight = makeBrandTex(true);

  // Hide driving-school roof sign & school decals on street traffic/parked cars (paintHex_ >= 0 unless forceSchoolBranding_)
  hasBrandDecals_ = false;
  brandDecalMats_.clear();
  origBrandMaps_.clear();
  const bool hideSchool = (paintHex_ >= 0 && !forceSchoolBranding_);
  // Body bounds in holder space (scaled + grounded) used both to reject any floating decal mesh and
  // to fit the procedural DriveSim.org overlay flush against the real body panels.
  const std::array<double, 6>& bodyB = hasBodyBox_ ? bodyBox_ : localBox_;
  const double hX0 = bodyB[0] * rootScale_, hX1 = bodyB[3] * rootScale_;
  const double hY0 = bodyB[1] * rootScale_ + rootOffsetY_, hY1 = bodyB[4] * rootScale_ + rootOffsetY_;
  const double hZ0 = bodyB[2] * rootScale_, hZ1 = bodyB[5] * rootScale_;
  const double bodyW = hX1 - hX0, bodyH = hY1 - hY0, bodyL = hZ1 - hZ0;
  const bool haveBodyBounds = bodyW > 0.5 && bodyH > 0.5 && bodyL > 1.5;
  constexpr double DECAL_MARGIN = 0.075;
  const auto boxInsideBody = [&](double x0, double y0, double z0, double x1, double y1, double z1) {
    if (!haveBodyBounds) return true;
    return x0 >= hX0 - DECAL_MARGIN && x1 <= hX1 + DECAL_MARGIN &&
           y0 >= hY0 - DECAL_MARGIN && y1 <= hY1 + DECAL_MARGIN &&
           z0 >= hZ0 - DECAL_MARGIN && z1 <= hZ1 + DECAL_MARGIN;
  };
  // Compute a mesh's bounds in holder space (scaled + grounded inst_.root coordinates).
  const auto meshBoundsInHolder = [&](Mesh& mesh, double out[6]) {
    out[0] = out[1] = out[2] = 1e9;
    out[3] = out[4] = out[5] = -1e9;
    if (!inst_.root || !mesh.geometry) return false;
    const AttrPtr pos = mesh.geometry->position();
    if (!pos || pos->count() == 0) return false;
    Matrix4 invRoot = inst_.root->matrixWorld.clone().invert();
    Matrix4 rel;
    rel.multiplyMatrices(invRoot, mesh.matrixWorld);
    Vector3 v;
    for (size_t i = 0; i < pos->count(); i++) {
      v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(rel);
      const double x = v.x * rootScale_, y = v.y * rootScale_ + rootOffsetY_, z = v.z * rootScale_;
      out[0] = std::min(out[0], x); out[1] = std::min(out[1], y); out[2] = std::min(out[2], z);
      out[3] = std::max(out[3], x); out[4] = std::max(out[4], y); out[5] = std::max(out[5], z);
    }
    return true;
  };
  if (inst_.root) {
    inst_.root->traverse([&](Object3D& o) {
      const std::string lo = lowerStr(o.name);
      const bool nameBrand = containsAny(lo, {"decal_drivesim"});
      const bool nameSign = containsAny(lo, {"roofsign", "roof_sign", "drivingschool", "driving_school"});
      bool matBrand = false;
      bool matSign = false;
      if (o.type == ObjectType::Mesh) {
        auto& mesh = static_cast<Mesh&>(o);
        if (mesh.material) {
          const std::string mn = lowerStr(mesh.material->name);
          matBrand = containsAny(mn, {"decal_drivesim"});
          matSign = containsAny(mn, {"roof_sign", "driving_school"});
        }
      }
      if (nameBrand || matBrand) {
        if (o.type == ObjectType::Mesh) {
          auto& mesh = static_cast<Mesh&>(o);
          if (!mesh.material || !mesh.material->map) {
            // LOD1/LOD2 stripped decal textures: hide opaque untextured rectangle so body paint / overlay stays clean
            o.visible = false;
            return;
          }
          // Reject any embedded decal mesh that floats outside the body envelope (prevents air-borne lettering).
          double db[6];
          if (meshBoundsInHolder(mesh, db) && !boxInsideBody(db[0], db[1], db[2], db[3], db[4], db[5])) {
            o.visible = false;
            return;
          }
          mesh.material->transparent = true;
          mesh.material->depthWrite = false;
          mesh.material->polygonOffset = true;
          mesh.material->polygonOffsetFactor = -2;
          mesh.material->polygonOffsetUnits = -4;
          origTransparentMats_.insert(mesh.material.get());
          o.renderOrder = 4;
          bool seen = false;
          for (const MaterialPtr& existing : brandDecalMats_) {
            if (existing == mesh.material) {
              seen = true;
              break;
            }
          }
          if (!seen) {
            brandDecalMats_.push_back(mesh.material);
            origBrandMaps_.emplace_back(mesh.material, mesh.material->map);
          }
          hasBrandDecals_ = true;
        }
      }
      if (hideSchool && (nameBrand || nameSign || matBrand || matSign)) {
        o.visible = false;
      }
    });
  }
  // 3.0.0 (Pillar 6): ensure DriveSim.org branding on rear bumper, hood near emblem, and front doors for player driving-school car.
  // Coordinates are computed in holder space from the actual body envelope (excluding mirrors), so every plane sits flush
  // against the body panels instead of floating outside the car.
  if (brandOverlayGroup_) {
    holder->remove(brandOverlayGroup_);
    brandOverlayGroup_.reset();
  }
  brandOverlayMat_.reset();
  if (!hideSchool && !hasBrandDecals_ && inst_.root && !containsAny(assetId_, {"trailer", "crane", "forklift", "tram", "plane", "human", "cutaway", "umbrella", "em_", "excavator", "roller", "bauwagen", "pallet"})) {
    const double bw = bodyW;
    const double bh = bodyH;
    const double bl = bodyL;
    if (haveBodyBounds && bw > 1.2 && bl > 2.5 && bh > 1.0) {
      MaterialPtr mat = lambert({.color = Color(0xffffff), .map = brandTexDark, .transparent = true, .depthWrite = false, .polygonOffset = true, .polygonOffsetFactor = -2, .polygonOffsetUnits = -4});
      mat->name = "decal_drivesim_overlay";
      brandOverlayMat_ = mat;
      origTransparentMats_.insert(mat.get());
      brandOverlayGroup_ = make<Group>();
      brandOverlayGroup_->name = "exp:drivesim_branding";
      const double zF = hZ0;
      const double zR = hZ1;
      // 1) Rear bumper
      auto rear = make<Mesh>(planeGeometry(std::min(1.05, bw * 0.54), 0.19), mat);
      rear->name = "decal_drivesim_rear";
      rear->position.set(0.5 * (hX0 + hX1), hY0 + bh * 0.28, zR + 0.004);
      rear->renderOrder = 4;
      brandOverlayGroup_->add(rear);
      // 2) Hood right behind front emblem
      auto hood = make<Mesh>(planeGeometry(std::min(1.05, bw * 0.54), 0.19, 8, 2), mat);
      hood->name = "decal_drivesim_hood";
      hood->position.set(0.5 * (hX0 + hX1), hY0 + bh * 0.60, zF + bl * 0.13);
      hood->rotation.set(-PI * 0.44, PI, 0, Euler::YXZ);
      hood->renderOrder = 4;
      brandOverlayGroup_->add(hood);
      // 3) Both front doors, flush with the widest part of the body shell
      for (const double side : {-1.0, 1.0}) {
        auto door = make<Mesh>(planeGeometry(std::min(1.0, bl * 0.22), 0.18), mat);
        door->name = side < 0 ? "decal_drivesim_door_l" : "decal_drivesim_door_r";
        const double xDoor = (side < 0 ? hX0 : hX1) + side * 0.004;
        door->position.set(xDoor, hY0 + bh * 0.40, zF + bl * 0.43);
        door->rotation.y = side * PI * 0.5;
        door->renderOrder = 4;
        brandOverlayGroup_->add(door);
      }
      brandOverlayGroup_->position.y = bodyRideOffsetY_;
      holder->add(brandOverlayGroup_);
    }
  }
  if (tarpMode_ != 0) setTrailerTarp(tarpMode_);
  steeringWheel_ = grabAny({"SteeringWheel", "SteeringWheel_Pivot", "Steering_Wheel_Pivot", "VDV_SteeringWheel_Pivot", "Setra_SteeringWheel_Pivot", "Cab_SteeringWheel_Pivot", "Handlebar"});
  if (steeringWheel_.ok() && inst_.root) {
    inst_.root->updateMatrixWorld(true);
    Matrix4 invRoot = inst_.root->matrixWorld.clone().invert();
    Matrix4 rel;
    rel.multiplyMatrices(invRoot, steeringWheel_.g->matrixWorld);
    swCenterRoot_.set(rel.elements[12], rel.elements[13], rel.elements[14]);
    Euler swEul;
    swEul.setFromQuaternion(steeringWheel_.baseQuat, Euler::YXZ);
    Matrix4 invSw = steeringWheel_.g->matrixWorld.clone().invert();
    double maxRimR = 0.0;
    double maxAbsX = 0.0;
    double syy = 0.0, szz = 0.0, syz = 0.0;
    steeringWheel_.g->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      auto& mesh = static_cast<Mesh&>(o);
      if (!mesh.geometry) return;
      const AttrPtr pos = mesh.geometry->position();
      if (!pos) return;
      Matrix4 toSw;
      toSw.multiplyMatrices(invSw, mesh.matrixWorld);
      Matrix4 toRoot;
      toRoot.multiplyMatrices(invRoot, mesh.matrixWorld);
      Vector3 v, vr;
      const size_t n = pos->count();
      const size_t covStep = std::max<size_t>(1, n / 400);
      for (size_t i = 0; i < n; i++) {
        const double px = pos->getX(i), py = pos->getY(i), pz = pos->getZ(i);
        v.set(px, py, pz).applyMatrix4(toSw);
        maxRimR = std::max(maxRimR, std::hypot(v.x, v.y));
        vr.set(px, py, pz).applyMatrix4(toRoot);
        const double rx = vr.x - swCenterRoot_.x;
        maxAbsX = std::max(maxAbsX, std::abs(rx));
        if ((i % covStep) == 0) {
          const double ry = vr.y - swCenterRoot_.y;
          const double rz = vr.z - swCenterRoot_.z;
          syy += ry * ry;
          szz += rz * rz;
          syz += ry * rz;
        }
      }
    });
    if (std::abs(swEul.x) > 0.01) {
      swTilt_ = swEul.x;
    } else {
      // Many commercial GLBs (buses, trucks, forklifts) bake steering-wheel tilt directly into mesh vertices with an
      // identity pivot quaternion: recover the true wheel-plane tilt in the YZ plane via 2D principal-axis covariance.
      const double bakedTilt = (syy + szz > 1e-6) ? 0.5 * std::atan2(2.0 * syz, syy - szz) : -0.36;
      swTilt_ = (bakedTilt <= -0.15 && bakedTilt >= -1.25) ? bakedTilt : -0.36;
    }
    // Prefer horizontal outer half-width (invariant to baked tilt and column shafts), minus half rim thickness (~16 mm).
    const double rawR = (maxAbsX > 0.12 && maxAbsX < 0.35) ? maxAbsX : maxRimR;
    swRadiusRoot_ = (rawR > 0.10 && rawR < 0.35) ? std::clamp(rawR - 0.016, 0.13, 0.28) : 0.175;
    hasSteeringWheel_ = true;
  }
  navScreen_ = grabAny({"NavScreen", "NavScreen_Pivot", "MFD_Screen", "GPS_Screen"});
  stalkTurn_ = grabAny({"Stalk_Turn_Pivot", "TurnStalk_Pivot", "IndicatorStalk_Pivot"});
  stalkWiper_ = grabAny({"Stalk_Wiper_Pivot", "WiperStalk_Pivot"});
  stalkLight_ = grabAny({"Stalk_Light_Pivot", "LightStalk_Pivot"});
  stopSign_ = grabAny({"StopSign", "StopPolizei", "MatrixSign"});

  // Bus doors & wheelchair ramp (Citaro O530 & Setra S315UL)
  for (const char* n : {"Door1_Front_LeafF_Pivot", "Door1_Front_LeafR_Pivot", "Door2_Mid_LeafF_Pivot", "Door2_Mid_LeafR_Pivot", "Door3_Rear_LeafF_Pivot", "Door3_Rear_LeafR_Pivot",
                        "Door1_Pivot", "Door2_Front_Pivot", "Door2_Rear_Pivot", "BusDoor_1", "BusDoor_2", "BusDoor_3", "Door_Front_R", "Door_Mid_R", "Door_Rear_R"}) {
    Pivot p = grab(n);
    if (p.ok()) busDoors_.push_back(p);
  }
  busRamp_ = grabAny({"Door2_WheelchairRamp_Pivot", "Door2_Ramp_Pivot", "BusRamp", "WheelchairRamp"});

  // 3.1.5: Set up 5-bone GPU bellows skinning & articulated section groups before grabbing tram door/bogie/panto pivots
  // so every pivot snapshots its exact post-reparent rest transform.
  setupTramArticulation();

  // Tram doors & pantograph (DUEWAG NGT6C plug-sliding doors + DUEWAG N8C bi-fold doors & steps)
  for (int side : {-1, 1}) {
    const std::string sc = side < 0 ? "L" : "R";
    for (int d = 1; d <= 4; d++) {
      for (int dir : {-1, 1}) {
        const std::string dc = dir < 0 ? "F" : "R";
        Pivot p = grab("Door_" + sc + "_D" + std::to_string(d) + "_" + dc + "_Pivot");
        if (p.ok()) tramLeaves_.push_back({p, {}, side, dir, false});
      }
    }
    for (const char* sec : {"A", "B"}) {
      for (int d = 1; d <= 2; d++) {
        for (int dir : {-1, 1}) {
          const std::string dc = dir < 0 ? "F1" : "R1";
          const std::string fc = dir < 0 ? "F2" : "R2";
          Pivot p = grab(std::string("Piv_Door_") + sec + "_" + sc + std::to_string(d) + "_" + dc);
          Pivot child = grab(std::string("Piv_Door_") + sec + "_" + sc + std::to_string(d) + "_" + fc);
          if (p.ok()) tramLeaves_.push_back({p, child, side, dir, true});
        }
        Pivot step = grab(std::string("Piv_Door_") + sec + "_" + sc + std::to_string(d) + "_Step");
        if (step.ok()) tramSteps_.push_back(step);
      }
    }
  }
  if (assetId_ == "tram_n8c") {
    tramBogies_[0] = grab("Piv_Bogie1_Motor");
    tramBogies_[1] = grab("Piv_Bogie2_Jacobs");
    tramBogies_[2] = grab("Piv_Bogie3_Jacobs");
    tramBogies_[3] = grab("Piv_Bogie4_Motor");
  } else if (assetId_ == "tram_trailer") {
    tramBogies_[0] = grab("Bogie_A_Steer_Pivot");
    tramBogies_[1] = grab("Bogie_B_Steer_Pivot");
    tramBogies_[2] = {};
    tramBogies_[3] = {};
  } else if (assetId_.rfind("tram_", 0) == 0) {
    tramBogies_[0] = grab("Bogie_A_Steer_Pivot");
    tramBogies_[1] = grab("Bogie_B_EEF_Pivot");
    tramBogies_[2] = grab("Bogie_C_Steer_Pivot");
    tramBogies_[3] = {};
  }
  if (assetId_.rfind("tram_", 0) == 0) {
    for (const auto& [nm, grp] : inst_.nodes) {
      if (!grp) continue;
      const std::string lo = lowerStr(nm);
      const bool isAxleSpin = (containsAny(lo, {"axle", "wheel_"}) && containsAny(lo, {"spin", "piv_bogie"})) &&
                              !containsAny(lo, {"steer", "motor", "jacobs", "eef_pivot"});
      if (isAxleSpin) tramWheelSpins_.push_back(grab(nm));
    }
    // Collect directional cab headlight materials (Front Cab A vs Rear Cab B/C) for reverse shunting lamps.
    if (tramSecGroups_[0]) {
      tramSecGroups_[0]->traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh) return;
        auto& m = static_cast<Mesh&>(o);
        if (!m.material) return;
        const std::string no = o.parent ? lowerStr(o.parent->name) + " " + lowerStr(o.name) : lowerStr(o.name);
        const std::string mn = lowerStr(m.material->name);
        if (containsAny(no, {"headlight", "headlamp"}) || containsAny(mn, {"headlight", "headlamp"})) {
          if (std::find(tramHeadAMats_.begin(), tramHeadAMats_.end(), m.material) == tramHeadAMats_.end())
            tramHeadAMats_.push_back(m.material);
        }
      });
    }
    if (tramSecGroups_[2]) {
      tramSecGroups_[2]->traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh) return;
        auto& m = static_cast<Mesh&>(o);
        if (!m.material) return;
        const std::string no = o.parent ? lowerStr(o.parent->name) + " " + lowerStr(o.name) : lowerStr(o.name);
        const std::string mn = lowerStr(m.material->name);
        if (containsAny(no, {"headlight", "headlamp"}) || containsAny(mn, {"headlight", "headlamp"})) {
          if (std::find(tramHeadBMats_.begin(), tramHeadBMats_.end(), m.material) == tramHeadBMats_.end())
            tramHeadBMats_.push_back(m.material);
        }
      });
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
  if (paintHex_ >= 0) {
    for (const MaterialPtr& m : paintMats_) {
      if (m) m->color.setHex(paintHex_);
    }
  }
  // Automatically switch DriveSim.org lettering between dark ink (light body) and crisp white ink (dark/black body)
  double linLum = 0.5;
  if (paintHex_ >= 0) {
    Color c(paintHex_);
    linLum = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
  } else if (!paintMats_.empty() && paintMats_[0]) {
    const Color& c = paintMats_[0]->color;
    linLum = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
  }
  const bool darkBody = linLum < 0.09;
  // (`flipY`: as the texture it stands in for – a glTF decal's map has its uv origin at the top left (flipY false); a
  //  canvas texture's default (true) on those uvs drew the lettering upside down, mirrored, on a dark body)
  const auto getContrastTex = [](bool lightInk, bool flipY = true) -> TexturePtr {
    static TexturePtr darkInkTex, lightInkTex, darkInkGltf, lightInkGltf;
    auto build = [](bool whiteText) {
      Canvas cv(512, 96);
      Ctx2D g = cv.getContext2D();
      g.clearRect(0, 0, 512, 96);
      g.font("700 62px system-ui, -apple-system, sans-serif");
      g.textAlign("center");
      g.textBaseline("middle");
      if (whiteText) {
        g.fillStyle("rgba(10,16,26,0.72)");
        g.fillText("DriveSim.org", 258, 50);
        g.fillStyle("#f4f8ff");
        g.fillText("DriveSim.org", 256, 48);
      } else {
        g.fillStyle("rgba(255,255,255,0.90)");
        g.fillText("DriveSim.org", 258, 50);
        g.fillStyle("#0e2a5c");
        g.fillText("DriveSim.org", 256, 48);
      }
      TexturePtr tex = canvasTexture(cv);
      tex->srgb = true;
      return tex;
    };
    TexturePtr& slot = lightInk ? (flipY ? lightInkTex : lightInkGltf) : (flipY ? darkInkTex : darkInkGltf);
    if (!slot) {
      slot = build(lightInk);
      slot->flipY = flipY;
    }
    return slot;
  };
  if (brandOverlayMat_) {
    TexturePtr want = getContrastTex(darkBody);
    if (brandOverlayMat_->map != want) {
      brandOverlayMat_->map = want;
      brandOverlayMat_->needsUpdate();
    }
    brandOverlayMat_->transparent = true;
    brandOverlayMat_->depthWrite = false;
  }
  for (const auto& [m, origMap] : origBrandMaps_) {
    if (!m) continue;
    TexturePtr want = darkBody ? getContrastTex(true, origMap ? origMap->flipY : false) : origMap;
    if (m->map != want) {
      m->map = want;
      m->needsUpdate();
    }
    m->color.setHex(0xffffff);
    m->transparent = true;
    m->depthWrite = false;
  }
}

void ExpVehicleRig::setPaint(int hex) {
  if (hex == paintHex_) return;
  paintHex_ = hex;
  applyPaint();
}

void ExpVehicleRig::applyWheelSlot(int slot) {
  if (slot < 0 || slot >= 8 || !active()) return;
  const size_t i = static_cast<size_t>(slot);
  const bool hidden = hideWheels_ || wheelDetached_[i];
  const double invScale = 1.0 / std::max(0.1, rootScale_);
  const double compY = -bodyRideOffsetY_ * invScale;
  const double steerA = wheelSteerAngle_[i];
  const double spinA = wheelSpinAngle_[i];
  const double cam = wheelCamber_[i];
  const double toe = (std::abs(wheelToe_[i]) > 1e-4) ? wheelToe_[i] : (cam * 0.22);
  const double offY = wheelOffsetY_[i] * invScale;

  if (hubWheels_[i].ok()) {
    hubWheels_[i].g->visible = !hidden;
    hubWheels_[i].g->position.y = hubWheels_[i].basePos.y + wheelSuspDelta_[i] + offY + compY;
  }
  if (spinWheels_[i].ok() && spinWheels_[i].g != hubWheels_[i].g) {
    spinWheels_[i].g->visible = !hidden;
  }

  const bool samePivot = hubWheels_[i].ok() && spinWheels_[i].ok() && (hubWheels_[i].g == spinWheels_[i].g);
  if (samePivot) {
    Quaternion qY, qZ, qX;
    qY.setFromAxisAngle(Vector3(0, 1, 0), -steerA + toe);
    qZ.setFromAxisAngle(Vector3(0, 0, 1), cam);
    qX.setFromAxisAngle(Vector3(1, 0, 0), -spinA);
    hubWheels_[i].g->quaternion.copy(hubWheels_[i].baseQuat).multiply(qY).multiply(qZ).multiply(qX);
  } else {
    if (hubWheels_[i].ok()) {
      Quaternion qY, qZ;
      qY.setFromAxisAngle(Vector3(0, 1, 0), -steerA + toe);
      qZ.setFromAxisAngle(Vector3(0, 0, 1), cam);
      hubWheels_[i].g->quaternion.copy(hubWheels_[i].baseQuat).multiply(qY).multiply(qZ);
    }
    if (spinWheels_[i].ok()) {
      Quaternion qX;
      qX.setFromAxisAngle(Vector3(1, 0, 0), -spinA);
      spinWheels_[i].g->quaternion.copy(spinWheels_[i].baseQuat).multiply(qX);
    }
  }
}

void ExpVehicleRig::applyPersistentOverrides() {
  if (!active()) return;
  if (inst_.root) {
    inst_.root->position.y = rootOffsetY_ + bodyRideOffsetY_;
  }
  if (brandOverlayGroup_) {
    brandOverlayGroup_->position.y = bodyRideOffsetY_;
  }
  for (Object3D* o : mirrorStaticParts_) {
    if (o) o->visible = !liveMirrorsActive_;
  }
  for (const std::string& part : detachedParts_) {
    if (auto piv = resolvePartPivot(part)) piv->visible = false;
  }
  for (int i = 0; i < 8; i++) applyWheelSlot(i);
  for (int s = 0; s < 6; s++) {
    if (panelHinge_[static_cast<size_t>(s)].active) applyPanelPivotPose(s, lastOpeningVal_[static_cast<size_t>(s)]);
  }
  setMirrorDamage(true, mirrorDangling_[0], mirrorDetached_[0], mirrorSway_[0]);
  setMirrorDamage(false, mirrorDangling_[1], mirrorDetached_[1], mirrorSway_[1]);
  applyLampsInternal();
  applyTramDisplay();
}

void ExpVehicleRig::setWheels(const std::vector<double>& steer, const std::vector<double>& spin, const std::vector<double>& y, double restWheelY) {
  if (!active()) return;
  if (bikeSteer_.ok() && !steer.empty()) {
    Quaternion q;
    q.setFromAxisAngle(Vector3(0, 1, 0), -steer[0]);
    bikeSteer_.g->quaternion.copy(bikeSteer_.baseQuat).multiply(q);
  }
  const double frontSteerL = !steer.empty() ? steer[0] : 0.0;
  const double frontSteerR = steer.size() > 1 ? steer[1] : frontSteerL;
  const double rearS = (assetId_ == "forklift_25") ? frontSteerL : (assetId_ == "mobile_crane" ? -frontSteerL * 0.45 : 0.0);

  // Compute steering angles for all 8 slots (the second steering axle ML/MR on 8x8 turns at 0.62 * frontSteer).
  wheelSteerAngle_[0] = steerFL_.ok() ? frontSteerL : 0.0;
  wheelSteerAngle_[1] = steerFR_.ok() ? frontSteerR : 0.0;
  wheelSteerAngle_[2] = steerRL_.ok() ? rearS : 0.0;
  wheelSteerAngle_[3] = steerRR_.ok() ? rearS : 0.0;
  wheelSteerAngle_[4] = steerML_.ok() ? (steer.size() > 4 ? steer[4] : frontSteerL * 0.62) : 0.0;
  wheelSteerAngle_[5] = steerMR_.ok() ? (steer.size() > 5 ? steer[5] : frontSteerR * 0.62) : 0.0;
  wheelSteerAngle_[6] = (assetId_ == "mobile_crane") ? rearS : 0.0;
  wheelSteerAngle_[7] = (assetId_ == "mobile_crane") ? rearS : 0.0;

  // Separate steering nodes that do not coincide with a hub slot (e.g., motorcycle FrontFork or crane Ax3).
  const auto syncExtraSteer = [&](const Pivot& p, int slot, double ang) {
    if (!p.ok()) return;
    if (slot >= 0 && slot < 8 && hubWheels_[static_cast<size_t>(slot)].ok() && hubWheels_[static_cast<size_t>(slot)].g == p.g) return;
    Quaternion q;
    q.setFromAxisAngle(Vector3(0, 1, 0), -ang);
    p.g->quaternion.copy(p.baseQuat).multiply(q);
  };
  syncExtraSteer(steerFL_, 0, frontSteerL);
  syncExtraSteer(steerFR_, 1, frontSteerR);
  syncExtraSteer(steerML_, 4, wheelSteerAngle_[4]);
  syncExtraSteer(steerMR_, 5, wheelSteerAngle_[5]);
  syncExtraSteer(steerRL_, 2, rearS);
  syncExtraSteer(steerRR_, 3, rearS);

  // Longitudinal axle span for smooth suspension-travel interpolation on 6x6 and 8x8.
  const double invScale = 1.0 / std::max(0.1, rootScale_);
  const bool hasRear2 = hubWheels_[6].ok() || hubWheels_[7].ok();
  const double zFrontRef = hasWheelRest_[0] ? wheelRestLocal_[0].z : -1.5;
  const double zRearRef = hasRear2 ? (hasWheelRest_[6] ? wheelRestLocal_[6].z : 3.0)
                                   : (hasWheelRest_[2] ? wheelRestLocal_[2].z : 1.5);
  const double zSpan = std::max(0.5, zRearRef - zFrontRef);

  for (size_t i = 0; i < 8; i++) {
    if (!hubWheels_[i].ok() && !spinWheels_[i].ok()) continue;
    const size_t side = i % 2;  // 0 = left, 1 = right

    // Vertical suspension travel: direct when >= 6/8 inputs are provided, or linear interpolation by axle Z under 4-wheel physics.
    if (!y.empty()) {
      double yVal = std::numeric_limits<double>::quiet_NaN();
      if (i < y.size() && std::isfinite(y[i])) {
        if (hasRear2 && y.size() == 4 && (i == 2 || i == 3)) {
          // On 8x8 the third axle (RL/RR) lies between the front and rearmost (RL2/RR2) axles.
          const double yF = y[side];
          const double yR = y[2 + side];
          const double t = hasWheelRest_[i] ? std::clamp((wheelRestLocal_[i].z - zFrontRef) / zSpan, 0.0, 1.0) : 0.72;
          yVal = yF + (yR - yF) * t;
        } else {
          yVal = y[i];
        }
      } else if (y.size() >= 4) {
        const double yF = y[side];
        const double yR = y[2 + side];
        if (std::isfinite(yF) && std::isfinite(yR)) {
          if (i == 6 || i == 7) {
            yVal = yR;
          } else {
            const double t = hasWheelRest_[i] ? std::clamp((wheelRestLocal_[i].z - zFrontRef) / zSpan, 0.0, 1.0) : 0.5;
            yVal = yF + (yR - yF) * t;
          }
        }
      } else if (std::isfinite(y[0])) {
        yVal = y[0];
      }
      if (std::isfinite(yVal) && hubWheels_[i].ok()) {
        const double refY = restWheelY > 0.05 ? restWheelY : (hubWheels_[i].basePos.y * rootScale_ + rootOffsetY_);
        wheelSuspDelta_[i] = std::clamp((yVal - refY) * invScale, -0.28, 0.28);
      }
    }

    // Wheel spin around X: direct when a full spin vector is given, or matched by side on 6x6/8x8.
    if (!spin.empty()) {
      if (i < spin.size()) {
        wheelSpinAngle_[i] = spin[i];
      } else if (spin.size() >= 4) {
        if (i == 4 || i == 5) wheelSpinAngle_[i] = 0.5 * (spin[side] + spin[2 + side]);
        else wheelSpinAngle_[i] = spin[2 + side];
      } else {
        wheelSpinAngle_[i] = spin[0];
      }
    }

    applyWheelSlot(static_cast<int>(i));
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

void ExpVehicleRig::setOffroadFlex(double twistRad, double tireSquish) {
  if (!active()) return;
  const double tw = std::clamp(twistRad, -0.16, 0.16);
  const double sq = std::clamp(tireSquish, 0.0, 1.0);
  const double invScale = 1.0 / std::max(0.1, rootScale_);

  // Ladder-frame torsional flex on body + slight air-down ride squat
  if (inst_.root) {
    Quaternion qTwist;
    qTwist.setFromAxisAngle(Vector3(0, 0, 1), tw * 0.50);
    inst_.root->quaternion.copy(qTwist);
    inst_.root->position.y = rootOffsetY_ + bodyRideOffsetY_ - sq * 0.042;
  }

  // Counter-articulate front vs rear bogie wheel hubs for diagonal-rut flex + widen aired-down tires along spin axis (X)
  for (size_t i = 0; i < 8; i++) {
    if (!hubWheels_[i].ok()) continue;
    const double sideSign = (i % 2 == 1) ? 1.0 : -1.0;  // odd = right (+X), even = left (-X)
    const bool isFront = (i < 2);
    const bool isMid = (i == 4 || i == 5);
    const double axleFlexMul = isFront ? 0.34 : (isMid ? -0.18 : -0.52);
    const double flexDy = sideSign * tw * axleFlexMul * 1.05 * invScale;
    const double squatCompY = sq * 0.036 * invScale;
    hubWheels_[i].g->position.y += flexDy + squatCompY;
    // Widen tire carcass along spin axis (X) when aired down to 0.9 bar — visibly wider mud footprint, zero spin wobble!
    hubWheels_[i].g->scale.set(1.0 + sq * 0.16, 1.0, 1.0);
  }
}

void ExpVehicleRig::setSteeringWheel(double angleRad) {
  if (!active() || !steeringWheel_.ok()) return;
  Quaternion q;
  q.setFromAxisAngle(Vector3(0, 0, 1), -angleRad);
  steeringWheel_.g->quaternion.copy(steeringWheel_.baseQuat).multiply(q);
}

void ExpVehicleRig::setColumnStalks(int indicator, int wiperLevel, bool lowBeam, bool highBeam, double dt) {
  if (!active()) return;
  const double alpha = (dt > 0.0) ? std::clamp(dt * 18.0, 0.0, 1.0) : 1.0;
  const double targetTurn = std::clamp(static_cast<double>(indicator), -1.0, 1.0) * 0.18;
  const double targetWiper = std::clamp(static_cast<double>(wiperLevel), 0.0, 3.0) * 0.08;
  const double targetLight = highBeam ? 0.16 : (lowBeam ? 0.08 : 0.0);
  stalkTurnCur_ += (targetTurn - stalkTurnCur_) * alpha;
  stalkWiperCur_ += (targetWiper - stalkWiperCur_) * alpha;
  stalkLightCur_ += (targetLight - stalkLightCur_) * alpha;
  if (stalkTurn_.ok()) {
    Quaternion q;
    // Left stalk extends along -X: negative Z rotation tilts the tip UP (+right indicator), positive tilts DOWN (-left indicator).
    q.setFromAxisAngle(Vector3(0, 0, 1), -stalkTurnCur_);
    stalkTurn_.g->quaternion.copy(stalkTurn_.baseQuat).multiply(q);
  }
  if (stalkWiper_.ok()) {
    Quaternion q;
    // Right stalk extends along +X: positive Z rotation tilts the tip UP with wiper speed level.
    q.setFromAxisAngle(Vector3(0, 0, 1), +stalkWiperCur_);
    stalkWiper_.g->quaternion.copy(stalkWiper_.baseQuat).multiply(q);
  }
  if (stalkLight_.ok()) {
    Quaternion q;
    q.setFromAxisAngle(Vector3(0, 0, 1), -stalkLightCur_);
    stalkLight_.g->quaternion.copy(stalkLight_.baseQuat).multiply(q);
  }
}

ObjectPtr ExpVehicleRig::cloneSteeringWheelMesh() const {
  if (!active() || !inst_.root || !steeringWheel_.ok()) return nullptr;
  inst_.root->updateMatrixWorld(true);
  Matrix4 invSw = steeringWheel_.g->matrixWorld.clone().invert();
  auto out = make<Group>();
  out->name = "dual:factory_wheel";
  int meshCount = 0;
  // (what is shown: a stock wheel hidden for a swapped one is not copied, nor the driver's hands on the rim)
  const auto shown = [&](const Object3D& o) {
    for (const Object3D* c = &o; c && c != steeringWheel_.g.get(); c = c->parent) {
      if (!c->visible) return false;
      std::string lo = c->name;
      for (char& ch : lo) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      if (lo.find("hand") != std::string::npos || lo.find("arm") != std::string::npos || lo.find("crew") != std::string::npos) return false;
    }
    return true;
  };
  steeringWheel_.g->traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    const auto& src = static_cast<const Mesh&>(o);
    if (!src.geometry || !src.material || !shown(o)) return;
    Matrix4 rel;
    rel.multiplyMatrices(invSw, src.matrixWorld);
    auto nm = make<Mesh>(src.geometry, src.material);
    nm->name = src.name;
    rel.decompose(nm->position, nm->quaternion, nm->scale);
    nm->castShadow = false;
    nm->receiveShadow = src.receiveShadow;
    out->add(nm);
    meshCount++;
  });
  if (meshCount == 0) return nullptr;
  out->scale.set(rootScale_, rootScale_, rootScale_);
  return out;
}

void ExpVehicleRig::setLamps(bool low, bool high, bool brake, bool reverse, bool left, bool right) {
  lastLampLow_ = low;
  lastLampHigh_ = high;
  lastLampBrake_ = brake;
  lastLampRev_ = reverse;
  lastLampLeft_ = left;
  lastLampRight_ = right;
  applyLampsInternal();
}

void ExpVehicleRig::applyLampsInternal() {
  if (!active()) return;
  const bool low = lastLampLow_;
  const bool high = lastLampHigh_;
  const bool brake = lastLampBrake_;
  const bool reverse = lastLampRev_;
  const bool left = lastLampLeft_;
  const bool right = lastLampRight_;

  const double mFL = lampKilled_[0] ? 0.0 : std::clamp(lampIntensity_[0], 0.0, 1.0);
  const double mFR = lampKilled_[1] ? 0.0 : std::clamp(lampIntensity_[1], 0.0, 1.0);
  const double mRL = lampKilled_[2] ? 0.0 : std::clamp(lampIntensity_[2], 0.0, 1.0);
  const double mRR = lampKilled_[3] ? 0.0 : std::clamp(lampIntensity_[3], 0.0, 1.0);

  const double headBase = high ? 2.4 : (low ? 1.35 : 0.0);
  const double headAvg = 0.5 * (mFL + mFR);
  for (const MaterialPtr& m : headMats_) {
    m->emissive.setHex(high ? 0xffffff : 0xfff0c8);
    m->emissiveIntensity = headBase * headAvg;
  }
  for (const MaterialPtr& m : headLMats_) {
    if (lampKilled_[0]) {
      m->color.setHex(0x16191e);
      m->emissive.setHex(0x000000);
      m->emissiveIntensity = 0.0;
    } else {
      m->emissive.setHex(high ? 0xffffff : 0xfff0c8);
      m->emissiveIntensity = headBase * mFL;
    }
  }
  for (const MaterialPtr& m : headRMats_) {
    if (lampKilled_[1]) {
      m->color.setHex(0x16191e);
      m->emissive.setHex(0x000000);
      m->emissiveIntensity = 0.0;
    } else {
      m->emissive.setHex(high ? 0xffffff : 0xfff0c8);
      m->emissiveIntensity = headBase * mFR;
    }
  }
  for (const ObjectPtr& o : headGlassLObjs_) o->visible = !lampKilled_[0];
  for (const ObjectPtr& o : headGlassRObjs_) o->visible = !lampKilled_[1];

  const double tailRunInt = (low || high) ? 1.25 : 0.0;
  // Deep automotive crimson brake emissive (~2.15, strong red-channel dominance so ACES never shifts peach-orange)
  const double tailBrakeInt = brake ? 2.15 : tailRunInt;
  const double tailAvg = 0.5 * (mRL + mRR);
  for (const MaterialPtr& m : tailMats_) {
    m->emissive.setHex(brake ? 0xe80804 : 0xb80806);
    m->emissiveIntensity = tailBrakeInt * tailAvg;
  }
  const auto driveRedMat = [](const MaterialPtr& m, bool killed, double mult, bool isBrake, double intensity) {
    if (killed) {
      m->color.setHex(0x221012);
      m->emissive.setHex(0x000000);
      m->emissiveIntensity = 0.0;
    } else if (intensity > 1e-4) {
      m->emissive.setHex(isBrake ? 0xe80804 : 0xb80806);
      m->emissiveIntensity = intensity * mult;
    } else {
      m->emissive.setHex(0x000000);
      m->emissiveIntensity = 0.0;
    }
  };
  for (const MaterialPtr& m : tailLMats_) driveRedMat(m, lampKilled_[2], mRL, brake, tailBrakeInt);
  for (const MaterialPtr& m : tailRMats_) driveRedMat(m, lampKilled_[3], mRR, brake, tailBrakeInt);
  // Multi-chamber taillights (e.g. VW Passat B5.5 3BG):
  //   - Upper chamber glows ruby-red for running tail and surges deep crimson for brake!
  //   - Lower chamber glows steady ruby-red for running tail (stays off during daytime braking without lights).
  for (const MaterialPtr& m : tailUpperLMats_) driveRedMat(m, lampKilled_[2], mRL, brake, tailBrakeInt);
  for (const MaterialPtr& m : tailUpperRMats_) driveRedMat(m, lampKilled_[3], mRR, brake, tailBrakeInt);
  for (const MaterialPtr& m : tailLowerLMats_) driveRedMat(m, lampKilled_[2], mRL, false, tailRunInt);
  for (const MaterialPtr& m : tailLowerRMats_) driveRedMat(m, lampKilled_[3], mRR, false, tailRunInt);
  for (const MaterialPtr& m : chmslMats_) {
    m->emissive.setHex(brake ? 0xe80804 : 0x000000);
    m->emissiveIntensity = brake ? 2.15 : 0.0;
  }
  for (const MaterialPtr& m : reverseMats_) {
    m->emissive.setHex(reverse ? 0xf4f8ff : 0x000000);
    m->emissiveIntensity = reverse ? (3.2 * tailAvg) : 0.0;
  }
  for (const MaterialPtr& m : blinkLMats_) {
    m->emissive.setHex(left ? 0xff9400 : 0x000000);
    m->emissiveIntensity = left ? (3.1 * std::max(mFL, mRL)) : 0.0;
  }
  for (const MaterialPtr& m : blinkRMats_) {
    m->emissive.setHex(right ? 0xff9400 : 0x000000);
    m->emissiveIntensity = right ? (3.1 * std::max(mFR, mRR)) : 0.0;
  }

  // Per-corner 3D glow lenses & halos: dead/flickering corners drop out individually!
  const bool headLOn = (low || high) && mFL > 0.20;
  const bool headROn = (low || high) && mFR > 0.20;
  for (const ObjectPtr& o : headLObjs_) o->visible = headLOn;
  for (const ObjectPtr& o : headRObjs_) o->visible = headROn;

  for (const ObjectPtr& o : blinkLObjs_) o->visible = left && (mFL > 0.20 || mRL > 0.20);
  for (const ObjectPtr& o : blinkRObjs_) o->visible = right && (mFR > 0.20 || mRR > 0.20);
  for (const ObjectPtr& o : blinkFLObjs_) o->visible = left && mFL > 0.20;
  for (const ObjectPtr& o : blinkFRObjs_) o->visible = right && mFR > 0.20;
  for (const ObjectPtr& o : blinkRLObjs_) o->visible = left && mRL > 0.20;
  for (const ObjectPtr& o : blinkRRObjs_) o->visible = right && mRR > 0.20;

  for (const ObjectPtr& o : reverseObjs_) o->visible = reverse && tailAvg > 0.20;
  for (const ObjectPtr& o : revLObjs_) o->visible = reverse && mRL > 0.20;
  for (const ObjectPtr& o : revRObjs_) o->visible = reverse && mRR > 0.20;

  for (const ObjectPtr& o : tailObjs_) o->visible = (low || high) && !brake && tailAvg > 0.20;
  for (const ObjectPtr& o : tailLObjs_) o->visible = (low || high) && !brake && mRL > 0.20;
  for (const ObjectPtr& o : tailRObjs_) o->visible = (low || high) && !brake && mRR > 0.20;
  // Lower tail chamber halo remains lit with running lights even while the upper chamber flares for brake
  for (const ObjectPtr& o : tailLowerLObjs_) o->visible = (low || high) && mRL > 0.20;
  for (const ObjectPtr& o : tailLowerRObjs_) o->visible = (low || high) && mRR > 0.20;

  for (const ObjectPtr& o : brakeObjs_) o->visible = brake && tailAvg > 0.20;
  for (const ObjectPtr& o : brakeLObjs_) o->visible = brake && mRL > 0.20;
  for (const ObjectPtr& o : brakeRObjs_) o->visible = brake && mRR > 0.20;
  for (const ObjectPtr& o : chmslObjs_) o->visible = brake;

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

void ExpVehicleRig::applyPanelPivotPose(int slot, double openVal) {
  if (slot < 0 || slot >= 6 || !active()) return;
  const size_t idx = static_cast<size_t>(slot);
  const Pivot* p = nullptr;
  switch (slot) {
    case 0: p = &doorFL_; break;
    case 1: p = &doorFR_; break;
    case 2: p = &doorRL_; break;
    case 3: p = &doorRR_; break;
    case 4: p = &hood_; break;
    case 5: p = &trunk_; break;
    default: break;
  }
  if (!p || !p->ok()) return;

  const PanelHingeOverride& ho = panelHinge_[idx];
  const double u = std::clamp(openVal, 0.0, 1.0);
  if (slot == 3 && slidingRightDoor_ && !ho.active) {
    const double pop = std::clamp(u / 0.25, 0.0, 1.0);
    const double slide = std::clamp((u - 0.18) / 0.82, 0.0, 1.0);
    p->g->quaternion.copy(p->baseQuat);
    p->g->position.set(p->basePos.x + pop * 0.13, p->basePos.y, p->basePos.z + slide * 1.15);
    return;
  }

  double pitch = 0.0, yaw = 0.0, roll = 0.0;
  if (slot == 0) yaw = -u * 1.13;
  else if (slot == 1) yaw = +u * 1.13;
  else if (slot == 2) yaw = -u * 1.13;
  else if (slot == 3) yaw = +u * 1.13;
  else if (slot == 4) pitch = +u * 0.84;
  else if (slot == 5) pitch = -u * 1.10;

  if (ho.active) {
    pitch += ho.pitch;
    yaw += ho.yaw;
    roll += ho.roll;
  }

  Quaternion qX, qY, qZ;
  qX.setFromAxisAngle(Vector3(1, 0, 0), pitch);
  qY.setFromAxisAngle(Vector3(0, 1, 0), yaw);
  qZ.setFromAxisAngle(Vector3(0, 0, 1), roll);
  p->g->quaternion.copy(p->baseQuat).multiply(qY).multiply(qX).multiply(qZ);
  if (ho.active) {
    const double invScale = 1.0 / std::max(0.1, rootScale_);
    p->g->position.set(p->basePos.x + ho.posDelta.x * invScale,
                       p->basePos.y + ho.posDelta.y * invScale,
                       p->basePos.z + ho.posDelta.z * invScale);
  } else {
    p->g->position.copy(p->basePos);
  }
}

void ExpVehicleRig::setCarOpenings(const std::vector<double>& values) {
  if (!active()) return;
  for (int s = 0; s < 6; s++) {
    const double v = static_cast<size_t>(s) < values.size() ? std::clamp(values[static_cast<size_t>(s)], 0.0, 1.0) : 0.0;
    lastOpeningVal_[static_cast<size_t>(s)] = v;
    applyPanelPivotPose(s, v);
  }
}

void ExpVehicleRig::setTrailerTarp(int mode) {
  tarpMode_ = std::clamp(mode, 0, 2);
  if (!active()) return;
  for (Object3D* o : tarpMeshes_) {
    if (!o) continue;
    o->visible = (tarpMode_ != 2);
    if (tarpMode_ == 1) {
      o->scale.z = 0.52;
    } else if (tarpMode_ == 0) {
      o->scale.z = 1.0;
    }
  }
}

void ExpVehicleRig::setShowSchoolBranding(bool show) {
  forceSchoolBranding_ = show;
  if (brandOverlayGroup_) brandOverlayGroup_->visible = show;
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

void ExpVehicleRig::setupTramArticulation() {
  tramArticulated_ = false;
  tramSkel_.reset();
  tramSecGroups_ = {};
  tramJointGroups_ = {};
  if (!inst_.root || assetId_.rfind("tram_", 0) != 0 || assetId_ == "tram_trailer") return;

  const bool isN8c = (assetId_ == "tram_n8c");
  const double zJ1 = isN8c ? -3.20 : -3.85;
  const double zJ2 = isN8c ? +3.20 : +3.85;
  const double hBel = isN8c ? 0.44 : 0.48;

  inst_.root->updateMatrixWorld(true);
  const Matrix4 invRoot = inst_.root->matrixWorld.clone().invert();

  // 5-bone GPU skeleton: [0]=SecA, [1]=SecB, [2]=SecC, [3]=Joint1 bisector, [4]=Joint2 bisector.
  std::vector<ObjectPtr> dummyBones(5, nullptr);
  std::vector<Matrix4> idInvs(5);
  tramSkel_ = std::make_shared<Skeleton>(std::move(dummyBones), std::move(idInvs));
  tramSkel_->computeBoneTexture();
  std::vector<Matrix4> initMats(5);
  tramSkel_->setProceduralBoneMatrices(initMats, true);

  for (size_t i = 0; i < 3; i++) {
    tramSecGroups_[i] = make<Group>();
    tramSecGroups_[i]->name = std::string("tram_sec_") + static_cast<char>('A' + i);
    inst_.root->add(tramSecGroups_[i]);
  }
  for (size_t i = 0; i < 2; i++) {
    tramJointGroups_[i] = make<Group>();
    tramJointGroups_[i]->name = "tram_joint_" + std::to_string(i + 1);
    inst_.root->add(tramJointGroups_[i]);
  }

  struct SkinCandidate {
    Object3D* parent = nullptr;
    std::shared_ptr<Mesh> mesh;
    bool isTurntable = false;
  };
  std::vector<SkinCandidate> toSkin;

  inst_.root->traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh || !o.parent) return;
    if (&o == navOverlayMesh_.get() || &o == clusterOverlayMesh_.get()) return;
    auto& mesh = static_cast<Mesh&>(o);
    if (!mesh.geometry) return;
    const AttrPtr pos = mesh.geometry->position();
    if (!pos || pos->count() == 0) return;

    std::string ancLo;
    for (Object3D* cur = &o; cur && cur != inst_.root.get(); cur = cur->parent) {
      if (!cur->name.empty()) {
        ancLo += ' ';
        ancLo += lowerStr(cur->name);
      }
    }
    const LocalBox b = meshBoxInRoot(mesh, invRoot);
    const bool isTurntable = containsAny(ancLo, {"turntable"});
    const bool isBellows = isTurntable || containsAny(ancLo, {"bellows", "pleat", "portalframe", "skirtcore"});
    const bool crossesJoint = b.valid() && ((b.z0 < zJ1 - 0.12 && b.z1 > zJ1 + 0.12) || (b.z0 < zJ2 - 0.12 && b.z1 > zJ2 + 0.12));
    if (!isBellows && !crossesJoint) return;

    for (const ObjectPtr& ch : o.parent->children) {
      if (ch.get() == &o) {
        toSkin.push_back({o.parent, std::static_pointer_cast<Mesh>(ch), isTurntable});
        break;
      }
    }
  });

  for (const SkinCandidate& cand : toSkin) {
    const std::shared_ptr<Mesh>& orig = cand.mesh;
    Matrix4 tMesh;
    tMesh.multiplyMatrices(invRoot, orig->matrixWorld);
    GeometryPtr geo = orig->geometry->clone();
    const AttrPtr pos = geo->position();
    const size_t n = pos->count();
    std::vector<float> sIdx(n * 4, 0.0f);
    std::vector<float> sWgt(n * 4, 0.0f);
    Vector3 v;
    for (size_t i = 0; i < n; i++) {
      v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(tMesh);
      float b0 = 1.0f, b1 = 1.0f, w0 = 1.0f, w1 = 0.0f;
      if (cand.isTurntable) {
        b0 = v.z < 0.0 ? 3.0f : 4.0f;
        b1 = b0;
        w0 = 1.0f;
        w1 = 0.0f;
      } else if (v.z <= zJ1 - hBel) {
        b0 = 0.0f;
      } else if (v.z <= zJ1) {
        const float t = static_cast<float>(std::clamp((v.z - (zJ1 - hBel)) / hBel, 0.0, 1.0));
        b0 = 0.0f;
        b1 = 3.0f;
        w0 = 1.0f - t;
        w1 = t;
      } else if (v.z < zJ1 + hBel) {
        const float t = static_cast<float>(std::clamp((v.z - zJ1) / hBel, 0.0, 1.0));
        b0 = 3.0f;
        b1 = 1.0f;
        w0 = 1.0f - t;
        w1 = t;
      } else if (v.z <= zJ2 - hBel) {
        b0 = 1.0f;
      } else if (v.z <= zJ2) {
        const float t = static_cast<float>(std::clamp((v.z - (zJ2 - hBel)) / hBel, 0.0, 1.0));
        b0 = 1.0f;
        b1 = 4.0f;
        w0 = 1.0f - t;
        w1 = t;
      } else if (v.z < zJ2 + hBel) {
        const float t = static_cast<float>(std::clamp((v.z - zJ2) / hBel, 0.0, 1.0));
        b0 = 4.0f;
        b1 = 2.0f;
        w0 = 1.0f - t;
        w1 = t;
      } else {
        b0 = 2.0f;
      }
      sIdx[i * 4 + 0] = b0;
      sIdx[i * 4 + 1] = b1;
      sWgt[i * 4 + 0] = w0;
      sWgt[i * 4 + 1] = w1;
    }
    geo->setAttribute("skinIndex", attr(std::move(sIdx), 4));
    geo->setAttribute("skinWeight", attr(std::move(sWgt), 4));

    SkinnedMeshPtr sm = orig->materials.empty() ? make<SkinnedMesh>(geo, orig->material) : make<SkinnedMesh>(geo, orig->materials);
    sm->name = orig->name;
    sm->position.copy(orig->position);
    sm->quaternion.copy(orig->quaternion);
    sm->scale.copy(orig->scale);
    sm->castShadow = orig->castShadow;
    sm->receiveShadow = orig->receiveShadow;
    sm->renderOrder = orig->renderOrder;
    sm->visible = orig->visible;
    sm->frustumCulled = false;
    sm->bind(tramSkel_, &tMesh);

    if (navSourceMesh_ == orig.get()) navSourceMesh_ = sm.get();
    if (clusterSourceMesh_ == orig.get()) clusterSourceMesh_ = sm.get();

    cand.parent->remove(orig);
    cand.parent->add(sm);
  }

  // Reparent all single-section subtrees (cabs, doors, bogies, pantograph, headlights) into their rigid section/joint groups.
  const auto isArticGroup = [&](const Object3D* o) {
    for (const auto& g : tramSecGroups_)
      if (o == g.get()) return true;
    for (const auto& g : tramJointGroups_)
      if (o == g.get()) return true;
    return o == navOverlayMesh_.get() || o == clusterOverlayMesh_.get();
  };

  std::function<bool(const Object3D*)> hasSkinned = [&](const Object3D* o) -> bool {
    if (!o) return false;
    if (o->type == ObjectType::SkinnedMesh) return true;
    for (const ObjectPtr& ch : o->children)
      if (hasSkinned(ch.get())) return true;
    return false;
  };

  std::function<void(Object3D*)> reparentUnmerged = [&](Object3D* container) {
    if (!container) return;
    const std::vector<ObjectPtr> kids = container->children;
    for (const ObjectPtr& ch : kids) {
      if (!ch || isArticGroup(ch.get()) || ch->type == ObjectType::SkinnedMesh) continue;
      if (hasSkinned(ch.get())) {
        reparentUnmerged(ch.get());
        continue;
      }
      // Compute combined bounding box of this rigid subtree in `inst_.root` local coordinates.
      LocalBox box;
      ch->traverse([&](Object3D& sub) {
        if (sub.type != ObjectType::Mesh) return;
        const LocalBox mb = meshBoxInRoot(static_cast<Mesh&>(sub), invRoot);
        if (mb.valid()) {
          box.expand(Vector3(mb.x0, mb.y0, mb.z0));
          box.expand(Vector3(mb.x1, mb.y1, mb.z1));
        }
      });
      Matrix4 rel;
      rel.multiplyMatrices(invRoot, ch->matrixWorld);
      if (!box.valid() && ch->children.empty()) continue;

      const std::string lo = lowerStr(ch->name);
      std::shared_ptr<Group> target;
      if (containsAny(lo, {"bogie2_jacobs"})) target = tramJointGroups_[0];
      else if (containsAny(lo, {"bogie3_jacobs"})) target = tramJointGroups_[1];
      else {
        const double zMid = box.valid() ? 0.5 * (box.z0 + box.z1) : rel.elements[14];
        if (zMid < zJ1) target = tramSecGroups_[0];
        else if (zMid <= zJ2) target = tramSecGroups_[1];
        else target = tramSecGroups_[2];
      }
      container->remove(ch);
      rel.decompose(ch->position, ch->quaternion, ch->scale);
      target->add(ch);
    }
  };
  reparentUnmerged(inst_.root.get());

  // Attach live front-cab instrument cluster and sat-nav overlays to Section A so they turn cleanly with Cab_A_Root.
  if (navOverlayMesh_ && navOverlayMesh_->parent == inst_.root.get()) {
    inst_.root->remove(navOverlayMesh_);
    tramSecGroups_[0]->add(navOverlayMesh_);
  }
  if (clusterOverlayMesh_ && clusterOverlayMesh_->parent == inst_.root.get()) {
    inst_.root->remove(clusterOverlayMesh_);
    tramSecGroups_[0]->add(clusterOverlayMesh_);
  }

  inst_.root->updateMatrixWorld(true);
  tramArticulated_ = true;
}

void ExpVehicleRig::setTramArticulation(const TramArticulation& art) {
  if (!active()) return;
  if (tramArticulated_ && tramSkel_) {
    std::vector<Matrix4> rootMats(5);
    if (art.active) {
      Matrix4 tOff;
      tOff.makeTranslation(0.0, rootOffsetY_ + bodyRideOffsetY_, 0.0);
      if (std::abs(rootScale_ - 1.0) > 1e-6) tOff.multiply(Matrix4().makeScale(rootScale_, rootScale_, rootScale_));
      const Matrix4 invOff = tOff.clone().invert();
      for (size_t k = 0; k < 5; k++) {
        rootMats[k].multiplyMatrices(invOff, art.holderMats[k]);
        rootMats[k].multiply(tOff);
      }
    }
    tramSkel_->setProceduralBoneMatrices(rootMats, true);

    for (size_t i = 0; i < 3; i++) {
      if (tramSecGroups_[i]) rootMats[i].decompose(tramSecGroups_[i]->position, tramSecGroups_[i]->quaternion, tramSecGroups_[i]->scale);
    }
    for (size_t i = 0; i < 2; i++) {
      if (tramJointGroups_[i]) rootMats[3 + i].decompose(tramJointGroups_[i]->position, tramJointGroups_[i]->quaternion, tramJointGroups_[i]->scale);
    }
  } else if (assetId_ != "tram_trailer") {
    return;
  }

  for (size_t i = 0; i < 4; i++) {
    if (!tramBogies_[i].ok()) continue;
    Quaternion qY;
    qY.setFromAxisAngle(Vector3(0, 1, 0), art.active ? art.bogieSteer[i] : 0.0);
    tramBogies_[i].g->quaternion.copy(tramBogies_[i].baseQuat).multiply(qY);
  }
  for (const Pivot& wp : tramWheelSpins_) {
    if (!wp.ok()) continue;
    Quaternion qX;
    qX.setFromAxisAngle(Vector3(1, 0, 0), -art.wheelSpin);
    wp.g->quaternion.copy(wp.baseQuat).multiply(qX);
  }
}

void ExpVehicleRig::setTramState(double doorsOpen, double pantoUp, int doorSide, int doorPhase, bool reversing) {
  if (!active()) return;
  (void)doorPhase;
  const double dAll = std::clamp(doorsOpen, 0.0, 1.0);
  for (const TramLeaf& lf : tramLeaves_) {
    if (!lf.p.ok()) continue;
    // 3.0.0 / 3.1.5: open only the active platform side (+1 right default, -1 left, 0 both)
    const bool sideActive = (doorSide == 0) || (doorSide > 0 ? lf.side > 0 : lf.side < 0);
    const double d = sideActive ? dAll : 0.0;
    const double pop = std::min(1.0, d / 0.28);
    const double slide = std::clamp((d - 0.18) / 0.82, 0.0, 1.0);
    if (lf.fold) {
      // DUEWAG N8C bi-fold doors: primary leaf swings inward while secondary F2/R2 hinge counter-folds flat
      Quaternion q1;
      q1.setFromAxisAngle(Vector3(0, 1, 0), -lf.side * lf.dir * d * 1.38);
      lf.p.g->quaternion.copy(lf.p.baseQuat).multiply(q1);
      if (lf.foldChild.ok()) {
        Quaternion q2;
        q2.setFromAxisAngle(Vector3(0, 1, 0), +lf.side * lf.dir * d * 2.55);
        lf.foldChild.g->quaternion.copy(lf.foldChild.baseQuat).multiply(q2);
      }
    } else {
      // DUEWAG NGT6C plug-sliding doors pop outward slightly then slide apart along ±z
      lf.p.g->position.x = lf.p.basePos.x + lf.side * pop * 0.075;
      lf.p.g->position.z = lf.p.basePos.z + lf.dir * slide * 0.54;
    }
  }
  for (const Pivot& st : tramSteps_) {
    if (!st.ok()) continue;
    const double side = st.basePos.x < 0 ? -1.0 : 1.0;
    const bool sideActive = (doorSide == 0) || (doorSide > 0 ? side > 0 : side < 0);
    st.g->position.x = st.basePos.x + side * (sideActive ? dAll : 0.0) * 0.22;
  }
  // 3.1.5: Directional tram headlamps swap white/red emphasis when driving in reverse shunting gear.
  for (const MaterialPtr& m : tramHeadAMats_) {
    if (!m) continue;
    m->emissive.setHex(reversing ? 0xc81010 : 0xfff0c8);
    m->emissiveIntensity = reversing ? 1.15 : 1.55;
  }
  for (const MaterialPtr& m : tramHeadBMats_) {
    if (!m) continue;
    m->emissive.setHex(reversing ? 0xfff0c8 : 0xc81010);
    m->emissiveIntensity = reversing ? 1.55 : 0.85;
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

void ExpVehicleRig::applyTramDisplay() {
  if (!active() || !tramDispApplied_) return;
  const auto applyTo = [](const std::vector<MaterialPtr>& mats, const TexturePtr& tex) {
    if (!tex) return;
    for (const MaterialPtr& m : mats) {
      if (!m) continue;
      m->map = tex;
      m->emissiveMap = tex;
      m->color.setHex(0xffffff);
      m->emissive.setHex(0xffffff);
      m->emissiveIntensity = 1.65;
      m->needsUpdate();
    }
  };
  applyTo(tramFrontDispMats_, tramFrontDispTex_);
  applyTo(tramSideDispMats_, tramSideDispTex_ ? tramSideDispTex_ : tramFrontDispTex_);
}

void ExpVehicleRig::setTramDisplay(const TexturePtr& frontTex, const TexturePtr& sideTex) {
  if (tramDispApplied_ && tramFrontDispTex_ == frontTex && tramSideDispTex_ == sideTex) return;
  tramFrontDispTex_ = frontTex;
  tramSideDispTex_ = sideTex;
  tramDispApplied_ = true;
  applyTramDisplay();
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
      // 2.7.3: Exact 2D analytical triangle IK locking the hydraulic luffing cylinder & chrome rod
      // onto `Boom_Sec1_LuffPin` (`(0, -0.42, -3.675)` in Boom_Root_Pivot) from `0..82 deg`!
      const double cl = std::cos(p.luff), sl = std::sin(p.luff);
      const double yPin = 1.48 + (-0.42) * cl - (-3.675) * sl;
      const double zPin = 1.625 + (-0.42) * sl + (-3.675) * cl;
      const double dY = yPin - 0.38;
      const double dZ = zPin - (-0.25);
      const double len = std::max(1.2, std::hypot(dY, dZ));
      static const double restAngle = std::atan2(-1.80, 0.68);
      const double deltaAng = std::atan2(dZ, dY) - restAngle;
      Quaternion q;
      q.setFromAxisAngle(Vector3(1, 0, 0), deltaAng);
      luffCyl_.g->quaternion.copy(luffCyl_.baseQuat).multiply(q);
      if (luffRod_.ok()) {
        luffRod_.g->position.y = len;
      }
    } else if (luffRod_.ok()) {
      luffRod_.g->position.y = luffRod_.basePos.y + std::max(0.0, std::sin(p.luff)) * 2.15;
    }
    // Telescoping boom sections extend cleanly along local -Z up to full 34 m physics reach
    // (translate within structural overlap up to 12.6 m, plus smooth sleeve extension beyond)
    const double uTele = std::clamp(p.tele, 0.0, 1.0);
    const double totalTele = uTele * 24.4;
    const double perSec = boomExts_.empty() ? 0.0 : std::min(12.6, totalTele) / static_cast<double>(boomExts_.size());
    const double sleeveScaleZ = totalTele > 12.6 ? (1.0 + (totalTele - 12.6) / 14.4) : 1.0;
    for (size_t i = 0; i < boomExts_.size(); i++) {
      boomExts_[i].g->position.z = boomExts_[i].basePos.z - perSec;
      boomExts_[i].g->scale.z = sleeveScaleZ;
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
    outriggers_[i].g->position.x = outriggers_[i].basePos.x + side * p.beams[i] * (type == "loader" ? 1.4 : 1.80);
  }
  // 2.7.3: Mobile crane jack footpads sit at y=0.44m in GLB rest pose; retract +0.16m when stowed so they clear the road cleanly,
  // and stroke down onto exact mat contact (y=0.05m) as `p.jacks[i]` increases without sinking underground.
  const double jackStowLift = (type == "mobile") ? 0.16 : 0.0;
  for (size_t i = 0; i < jacks_.size() && i < 4; i++) {
    jacks_[i].g->position.y = jacks_[i].basePos.y + jackStowLift - p.jacks[i];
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
  if (!active()) return;
  if (!liveTex) {
    if (navOverlayMesh_) navOverlayMesh_->visible = false;
    if (navSourceMesh_ && navSourceSingleEnd_) navSourceMesh_->visible = true;
    hasNavBound_ = false;
    return;
  }
  if (navOverlayMesh_ && navOverlayMesh_->material) {
    Material& m = *navOverlayMesh_->material;
    if (m.map != liveTex) {
      m.map = liveTex;
      m.needsUpdate();
    }
    m.color.setHex(live ? 0xffffff : 0xc8ccd0);
    navOverlayMesh_->visible = true;
    if (navSourceMesh_ && navSourceSingleEnd_) navSourceMesh_->visible = false;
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

void ExpVehicleRig::setClusterOverlaySuppressed(bool suppressed) {
  clusterOverlaySuppressed_ = suppressed;
  if (!active()) return;
  if (suppressed) {
    if (clusterOverlayMesh_) clusterOverlayMesh_->visible = false;
    if (clusterSourceMesh_ && clusterSourceSingleEnd_) clusterSourceMesh_->visible = false;
    hasClusterBound_ = false;
  } else {
    if (clusterSourceMesh_ && clusterSourceSingleEnd_) clusterSourceMesh_->visible = true;
  }
}

void ExpVehicleRig::bindCluster(const TexturePtr& clusterTex) {
  if (!active() || !clusterOverlayMesh_ || !clusterOverlayMesh_->material) return;
  if (clusterOverlaySuppressed_) {
    clusterOverlayMesh_->visible = false;
    if (clusterSourceMesh_ && clusterSourceSingleEnd_) clusterSourceMesh_->visible = false;
    hasClusterBound_ = false;
    return;
  }
  if (!clusterTex) {
    clusterOverlayMesh_->visible = false;
    if (clusterSourceMesh_ && clusterSourceSingleEnd_) clusterSourceMesh_->visible = true;
    hasClusterBound_ = false;
    return;
  }
  Material& m = *clusterOverlayMesh_->material;
  if (m.map != clusterTex) {
    m.map = clusterTex;
    m.needsUpdate();
  }
  clusterOverlayMesh_->visible = true;
  if (clusterSourceMesh_ && clusterSourceSingleEnd_) clusterSourceMesh_->visible = false;
  hasClusterBound_ = true;
}

void ExpVehicleRig::setOpacity(double opacity) {
  if (!active()) return;
  const double op = std::clamp(opacity, 0.2, 1.0);
  const bool trans = op < 0.99;
  for (const MaterialPtr& m : inst_.materials) {
    if (!m || m == navScreenMat_) continue;
    if (origTransparentMats_.count(m.get()) > 0) continue;
    const std::string lo = lowerStr(m->name);
    if (containsAny(lo, {"glass", "window", "lens", "screen", "gauge", "dial", "mirror", "lamp", "light",
                         "decal", "drivesim", "sticker", "badge", "emblem", "logo", "plate", "sign"})) continue;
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

bool ExpVehicleRig::insideMirrorGlassBox(std::array<double, 6>& out) const {
  if (!hasMirrorIn_) return false;
  out = mirrorBoxIn_;
  return true;
}

void ExpVehicleRig::setMirrorRenderHidden(int which, bool hidden) {
  if (!loaded_) return;
  if (which == 0) {
    // Inside rearview mirror: hide the experimental shell/headliner/seats during the virtual camera pass so the view behind is never blocked
    holder->visible = !hidden;
  } else if (which < 0) {
    for (Object3D* o : mirrorOcclL_)
      if (o) o->visible = !hidden;
    if (mirrorGlassL_) mirrorGlassL_->visible = !hidden;
  } else {
    for (Object3D* o : mirrorOcclR_)
      if (o) o->visible = !hidden;
    if (mirrorGlassR_) mirrorGlassR_->visible = !hidden;
  }
}

namespace {

bool bindLiveMirrorGlassMesh(Mesh* glass, MaterialPtr& origMat, MaterialPtr& liveMat, bool& uvBuilt, bool& bound,
                             const Matrix4& restRel, const TexturePtr& tex, bool active, const char* matName) {
  if (!glass || !glass->geometry) return false;

  glass->visible = true;
  if (!active || !tex) {
    if (bound && origMat) glass->material = origMat;
    bound = false;
    return true;
  }

  if (!uvBuilt) {
    const AttrPtr pos = glass->geometry->position();
    if (!pos || pos->count() == 0) return false;
    // Clone geometry once so we never mutate shared template buffers across vehicle instances
    glass->geometry = glass->geometry->clone();
    const AttrPtr cpos = glass->geometry->position();

    // Derive the glass plane's own (right, up) basis in root rest-pose coordinates
    Vector3 axisX(restRel.elements[0], restRel.elements[1], restRel.elements[2]);
    Vector3 axisY(restRel.elements[4], restRel.elements[5], restRel.elements[6]);
    Vector3 axisZ(restRel.elements[8], restRel.elements[9], restRel.elements[10]);
    if (axisX.lengthSq() > 1e-8) axisX.normalize();
    else axisX.set(1.0, 0.0, 0.0);
    if (axisY.lengthSq() > 1e-8) axisY.normalize();
    else axisY.set(0.0, 1.0, 0.0);
    if (axisZ.lengthSq() > 1e-8) axisZ.normalize();
    else axisZ.set(0.0, 0.0, 1.0);

    Vector3 n = axisZ;
    if (std::abs(axisX.z) > std::abs(n.z)) n = axisX;
    if (std::abs(axisY.z) > std::abs(n.z)) n = axisY;
    if (n.z < 0.0) n.negate();
    if (n.lengthSq() < 1e-8) n.set(0.0, 0.0, 1.0);
    else n.normalize();

    Vector3 up(0.0, 1.0, 0.0);
    up.addScaledVector(n, -n.y);
    if (up.lengthSq() < 1e-6) up.set(0.0, 1.0, 0.0);
    else up.normalize();
    Vector3 right;
    right.crossVectors(up, n);
    if (right.lengthSq() < 1e-6) right.set(1.0, 0.0, 0.0);
    else right.normalize();

    const size_t vc = cpos->count();
    std::vector<double> pu(vc), pv(vc);
    double minU = 1e9, maxU = -1e9, minV = 1e9, maxV = -1e9;
    Vector3 p;
    for (size_t i = 0; i < vc; i++) {
      p.set(cpos->getX(i), cpos->getY(i), cpos->getZ(i)).applyMatrix4(restRel);
      const double u = p.dot(right);
      const double v = p.dot(up);
      pu[i] = u;
      pv[i] = v;
      minU = std::min(minU, u);
      maxU = std::max(maxU, u);
      minV = std::min(minV, v);
      maxV = std::max(maxV, v);
    }
    const double spanU = std::max(1e-5, maxU - minU);
    const double spanV = std::max(1e-5, maxV - minV);
    std::vector<float> uvs(vc * 2u);
    for (size_t i = 0; i < vc; i++) {
      // u runs 1 -> 0 left-to-right to match Mirror::aim()'s virtual reflected camera
      uvs[i * 2u] = static_cast<float>(std::clamp(1.0 - (pu[i] - minU) / spanU, 0.0, 1.0));
      uvs[i * 2u + 1u] = static_cast<float>(std::clamp((pv[i] - minV) / spanV, 0.0, 1.0));
    }
    glass->geometry->setAttribute("uv", attr(std::move(uvs), 2));
    uvBuilt = true;
  }

  if (!liveMat) {
    liveMat = basic({.color = Color(0xffffff), .map = tex, .fog = false});
    liveMat->name = matName;
  } else if (liveMat->map != tex) {
    liveMat->map = tex;
    liveMat->needsUpdate();
  }
  if (glass->material != liveMat) {
    glass->material = liveMat;
  }
  bound = true;
  return true;
}

}  // namespace

bool ExpVehicleRig::bindLiveSideMirror(bool left, const TexturePtr& tex, bool active) {
  if (!this->active() || !inst_.root) return false;
  return bindLiveMirrorGlassMesh(left ? mirrorGlassL_ : mirrorGlassR_,
                                 left ? mirrorOrigMatL_ : mirrorOrigMatR_,
                                 left ? mirrorLiveMatL_ : mirrorLiveMatR_,
                                 left ? mirrorUvBuiltL_ : mirrorUvBuiltR_,
                                 left ? mirrorLiveBoundL_ : mirrorLiveBoundR_,
                                 left ? mirrorRestRelL_ : mirrorRestRelR_,
                                 tex, active, left ? "live_mirror_L" : "live_mirror_R");
}

bool ExpVehicleRig::bindLiveInsideMirror(const TexturePtr& tex, bool active) {
  if (!this->active() || !inst_.root) return false;
  return bindLiveMirrorGlassMesh(mirrorGlassIn_, mirrorOrigMatIn_, mirrorLiveMatIn_, mirrorUvBuiltIn_,
                                 mirrorLiveBoundIn_, mirrorRestRelIn_, tex, active, "live_mirror_inside");
}

void ExpVehicleRig::setLiveMirrorsActive(bool active) {
  liveMirrorsActive_ = active;
  if (!loaded_) return;
  for (Object3D* o : mirrorStaticParts_) {
    if (o) o->visible = !active;
  }
}

void ExpVehicleRig::setWheelDamage(int corner, bool detached, double camberRad, double toeRad, double offsetY) {
  if (corner < 0 || corner >= 8) return;
  const size_t i = static_cast<size_t>(corner);
  wheelDetached_[i] = detached;
  wheelCamber_[i] = std::isfinite(camberRad) ? std::clamp(camberRad, -0.75, 0.75) : 0.0;
  wheelToe_[i] = std::isfinite(toeRad) ? std::clamp(toeRad, -0.55, 0.55) : 0.0;
  wheelOffsetY_[i] = std::isfinite(offsetY) ? std::clamp(offsetY, -0.22, 0.22) : 0.0;
  if (active()) applyWheelSlot(corner);
}

bool ExpVehicleRig::wheelDetached(int corner) const {
  if (corner < 0 || corner >= 8) return false;
  return wheelDetached_[static_cast<size_t>(corner)];
}

double ExpVehicleRig::wheelCamber(int corner) const {
  if (corner < 0 || corner >= 8) return 0.0;
  return wheelCamber_[static_cast<size_t>(corner)];
}

double ExpVehicleRig::wheelToe(int corner) const {
  if (corner < 0 || corner >= 8) return 0.0;
  return wheelToe_[static_cast<size_t>(corner)];
}

double ExpVehicleRig::wheelOffsetY(int corner) const {
  if (corner < 0 || corner >= 8) return 0.0;
  return wheelOffsetY_[static_cast<size_t>(corner)];
}

void ExpVehicleRig::setCornerLampDamage(int corner, bool killed, double intensityMul) {
  if (corner < 0 || corner >= 4) return;
  const size_t i = static_cast<size_t>(corner);
  lampKilled_[i] = killed;
  lampIntensity_[i] = killed ? 0.0 : std::clamp(intensityMul, 0.0, 1.0);
  if (active()) applyLampsInternal();
}

void ExpVehicleRig::setCornerLampOffset(int corner, const Vector3& localDisp) {
  if (corner < 0 || corner >= 4) return;
  const size_t i = static_cast<size_t>(corner);
  lampDisp_[i] = localDisp;
  if (!active()) return;
  const double invScale = 1.0 / std::max(0.1, rootScale_);
  for (const auto& [obj, rest] : cornerLampRestPos_[i]) {
    if (!obj) continue;
    obj->position.set(rest.x + localDisp.x * invScale, rest.y + localDisp.y * invScale, rest.z + localDisp.z * invScale);
  }
}

bool ExpVehicleRig::cornerLampKilled(int corner) const {
  if (corner < 0 || corner >= 4) return false;
  return lampKilled_[static_cast<size_t>(corner)];
}

double ExpVehicleRig::cornerLampIntensity(int corner) const {
  if (corner < 0 || corner >= 4) return 1.0;
  return lampKilled_[static_cast<size_t>(corner)] ? 0.0 : lampIntensity_[static_cast<size_t>(corner)];
}

int ExpVehicleRig::resolvePanelSlot(const std::string& part) const {
  const std::string lo = lowerStr(part);
  if (lo == "doorl" || lo == "doorfl" || lo == "door_fl" || lo == "fl" || lo == "door_fl_pivot") return 0;
  if (lo == "doorr" || lo == "doorfr" || lo == "door_fr" || lo == "fr" || lo == "door_fr_pivot") return 1;
  if (lo == "doorrl" || lo == "door_rl" || lo == "rl" || lo == "door_rl_pivot") return 2;
  if (lo == "doorrr" || lo == "door_rr" || lo == "rr" || lo == "door_rr_pivot") return 3;
  if (lo == "hood" || lo == "bonnet" || lo == "hood_pivot" || lo == "bonnet_pivot") return 4;
  if (lo == "trunk" || lo == "boot" || lo == "tailgate" || lo == "hatch" || lo == "trunk_pivot" || lo == "trunk_lid_pivot") return 5;
  return -1;
}

void ExpVehicleRig::setPanelHingeOffset(const std::string& part, double pitchRad, double yawRad, double rollRad,
                                        const Vector3& posDelta) {
  const int slot = resolvePanelSlot(part);
  if (slot < 0 || slot >= 6) return;
  PanelHingeOverride& ho = panelHinge_[static_cast<size_t>(slot)];
  ho.pitch = std::isfinite(pitchRad) ? std::clamp(pitchRad, -1.6, 1.6) : 0.0;
  ho.yaw = std::isfinite(yawRad) ? std::clamp(yawRad, -1.6, 1.6) : 0.0;
  ho.roll = std::isfinite(rollRad) ? std::clamp(rollRad, -0.8, 0.8) : 0.0;
  ho.posDelta = posDelta;
  ho.active = true;
  if (active()) applyPanelPivotPose(slot, lastOpeningVal_[static_cast<size_t>(slot)]);
}

void ExpVehicleRig::clearPanelHingeOffsets() {
  for (int s = 0; s < 6; s++) {
    panelHinge_[static_cast<size_t>(s)] = PanelHingeOverride{};
    if (active()) applyPanelPivotPose(s, lastOpeningVal_[static_cast<size_t>(s)]);
  }
}

void ExpVehicleRig::setMirrorDamage(bool left, bool dangling, bool detached, double swayRad) {
  const size_t idx = left ? 0u : 1u;
  mirrorDangling_[idx] = dangling && !detached;
  mirrorDetached_[idx] = detached;
  mirrorSway_[idx] = std::isfinite(swayRad) ? std::clamp(swayRad, -0.8, 0.8) : 0.0;
  if (!active()) return;
  const auto& nodes = left ? mirrorNodesL_ : mirrorNodesR_;
  const double sideSign = left ? -1.0 : 1.0;
  for (const MirrorNodeRest& mn : nodes) {
    if (!mn.obj) continue;
    if (detached) {
      mn.obj->visible = false;
    } else {
      mn.obj->visible = true;
      if (dangling) {
        mn.obj->position.set(mn.basePos.x + sideSign * 0.03, mn.basePos.y - 0.11, mn.basePos.z + 0.03);
        Quaternion qDrop, qSway;
        qDrop.setFromAxisAngle(Vector3(0, 0, 1), sideSign * 0.82);
        qSway.setFromAxisAngle(Vector3(1, 0, 0), 0.35 + mirrorSway_[idx]);
        mn.obj->quaternion.copy(mn.baseQuat).multiply(qDrop).multiply(qSway);
      } else {
        mn.obj->position.copy(mn.basePos);
        mn.obj->quaternion.copy(mn.baseQuat);
      }
    }
  }
}

std::shared_ptr<Group> ExpVehicleRig::resolvePartPivot(const std::string& part) const {
  const std::string lo = lowerStr(part);
  if (lo == "hood" || lo == "bonnet" || lo == "hood_pivot" || lo == "bonnet_pivot") return hood_.g;
  if (lo == "doorl" || lo == "doorfl" || lo == "door_fl" || lo == "fl" || lo == "door_fl_pivot") return doorFL_.g;
  if (lo == "doorr" || lo == "doorfr" || lo == "door_fr" || lo == "fr" || lo == "door_fr_pivot") return doorFR_.g;
  if (lo == "doorrl" || lo == "door_rl" || lo == "rl" || lo == "door_rl_pivot") return doorRL_.g;
  if (lo == "doorrr" || lo == "door_rr" || lo == "rr" || lo == "door_rr_pivot") return doorRR_.g;
  if (lo == "trunk" || lo == "boot" || lo == "tailgate" || lo == "hatch" || lo == "trunk_pivot" || lo == "trunk_lid_pivot" || lo == "tailgate_pivot")
    return trunk_.g;
  if (lo == "reardoorl" || lo == "reardoor_l" || lo == "reardoor_l_pivot") return rearDoorL_.g;
  if (lo == "reardoorr" || lo == "reardoor_r" || lo == "reardoor_r_pivot") return rearDoorR_.g;
  if (auto exact = node(part)) return exact;
  return nullptr;
}

void ExpVehicleRig::setPartDetached(const std::string& part, bool detached) {
  const std::string key = lowerStr(part);
  if (detached) detachedParts_.insert(key);
  else detachedParts_.erase(key);
  if (!active()) return;
  if (auto piv = resolvePartPivot(part)) {
    piv->visible = !detached;
  }
}

ObjectPtr ExpVehicleRig::cloneDetachedPart(const std::string& part) const {
  if (!active() || !inst_.root) return nullptr;
  std::shared_ptr<Group> piv = resolvePartPivot(part);
  if (!piv) return nullptr;

  inst_.root->updateMatrixWorld(true);
  Matrix4 invRoot = inst_.root->matrixWorld.clone().invert();

  std::vector<const Mesh*> meshes;
  LocalBox box;
  piv->traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    const auto& mesh = static_cast<const Mesh&>(o);
    if (!mesh.geometry || !mesh.material) return;
    const LocalBox mb = meshBoxInRoot(mesh, invRoot);
    if (!mb.valid()) return;
    box.expand(Vector3(mb.x0, mb.y0, mb.z0));
    box.expand(Vector3(mb.x1, mb.y1, mb.z1));
    meshes.push_back(&mesh);
  });
  if (meshes.empty() || !box.valid()) return nullptr;

  // Center the cloned part at its center of mass (including rootScale_) so detached debris tumbles naturally.
  const double cx = (box.x0 + box.x1) * 0.5 * rootScale_;
  const double cy = (box.y0 + box.y1) * 0.5 * rootScale_;
  const double cz = (box.z0 + box.z1) * 0.5 * rootScale_;

  auto out = make<Group>();
  out->name = "detached:" + part;
  Matrix4 scaleMat;
  scaleMat.makeScale(rootScale_, rootScale_, rootScale_);
  for (const Mesh* src : meshes) {
    Matrix4 rel;
    rel.multiplyMatrices(invRoot, src->matrixWorld);
    rel.premultiply(scaleMat);
    rel.elements[12] -= cx;
    rel.elements[13] -= cy;
    rel.elements[14] -= cz;

    auto nm = make<Mesh>(src->geometry->clone(), src->material);
    nm->name = src->name;
    rel.decompose(nm->position, nm->quaternion, nm->scale);
    nm->castShadow = !src->material->transparent;
    nm->receiveShadow = false;
    out->add(nm);
  }
  return out;
}

void ExpVehicleRig::clearDamage() {
  wheelDetached_.fill(false);
  wheelCamber_.fill(0.0);
  wheelToe_.fill(0.0);
  wheelOffsetY_.fill(0.0);
  lampKilled_.fill(false);
  lampIntensity_.fill(1.0);
  for (int c = 0; c < 4; c++) setCornerLampOffset(c, Vector3(0, 0, 0));
  for (const auto& [mat, hex] : lampOrigColors_) {
    if (mat) mat->color.setHex(hex);
  }
  if (active()) {
    for (const std::string& part : detachedParts_) {
      if (auto piv = resolvePartPivot(part)) piv->visible = true;
    }
  }
  detachedParts_.clear();
  clearPanelHingeOffsets();
  setMirrorDamage(true, false, false, 0.0);
  setMirrorDamage(false, false, false, 0.0);
  if (active()) {
    for (int i = 0; i < 8; i++) applyWheelSlot(i);
    applyLampsInternal();
  }
}

bool ExpVehicleRig::steeringWheelLocal(Vector3& outCenter, double& outRadius) const {
  if (!active() || !hasSteeringWheel_) return false;
  outCenter.set(swCenterRoot_.x * rootScale_, swCenterRoot_.y * rootScale_ + rootOffsetY_ + bodyRideOffsetY_, swCenterRoot_.z * rootScale_);
  outRadius = swRadiusRoot_ * rootScale_;
  return true;
}

bool ExpVehicleRig::localBounds(Vector3& outMin, Vector3& outMax) const {
  if (!active()) return false;
  const std::array<double, 6>& b = hasBodyBox_ ? bodyBox_ : localBox_;
  if (b[3] <= b[0] || b[5] <= b[2]) return false;
  outMin.set(b[0] * rootScale_, b[1] * rootScale_ + rootOffsetY_, b[2] * rootScale_);
  outMax.set(b[3] * rootScale_, b[4] * rootScale_ + rootOffsetY_, b[5] * rootScale_);
  return true;
}

bool ExpVehicleRig::wheelLocalPos(int corner, Vector3& outPos, double& outRadius) const {
  if (!active() || corner < 0 || corner >= 8) return false;
  const size_t i = static_cast<size_t>(corner);
  if (!hasWheelRest_[i]) return false;
  outPos.copy(wheelRestLocal_[i]);
  outRadius = wheelRadiusLocal_[i];
  return true;
}

void ExpVehicleRig::setHideWheels(bool hide) {
  hideWheels_ = hide;
  if (!active()) return;
  for (int i = 0; i < 8; i++) applyWheelSlot(i);
}

void ExpVehicleRig::setBodyRideOffset(double dy) {
  bodyRideOffsetY_ = std::isfinite(dy) ? std::clamp(dy, -0.15, 0.15) : 0.0;
  if (!active()) return;
  if (inst_.root) inst_.root->position.y = rootOffsetY_ + bodyRideOffsetY_;
  if (brandOverlayGroup_) brandOverlayGroup_->position.y = bodyRideOffsetY_;
  for (int i = 0; i < 8; i++) applyWheelSlot(i);
}

}  // namespace fs
