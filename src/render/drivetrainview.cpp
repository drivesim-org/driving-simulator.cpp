// SPDX-License-Identifier: AGPL-3.0-only
#include "render/drivetrainview.h"

#include <algorithm>
#include <cmath>

#include "engine/geometries.h"
#include "render/vehiclestream.h"

/**
 * @file drivetrainview.cpp
 * Implementation of the 3D engine & transmission cutaway PiP (`DrivetrainView`):
 * inline-4 slider-crank geometry, manual clutch/synchronizer and automatic
 * torque-converter/planetary kinematics, async GLB hot-swapping, and scissor-
 * clipped corner viewport rendering.
 */
namespace fs {

namespace {

/**
 * Inline-4 engine geometry constants (shared by procedural build and GLB kinematics):
 *  - `CRANK_R = 48 mm` throw radius (`96 mm` stroke), `ROD_L = 145 mm` connecting-rod
 *    center-to-center length (`R/L = 0.331`, realistic passenger-car rod ratio);
 *  - `CYL_Z`: longitudinal spacing (`130 mm` bore pitch) along `-Z` (front) to `+Z` (gearbox);
 *  - `CRANK_PHASE`: flat-plane 180-deg inline-4 crank throws (outer pair 1 & 4 at 0,
 *    inner pair 2 & 3 at `PI`) for primary vertical force balance;
 *  - `FIRE_PHASE`: `1-3-4-2` four-stroke firing order spaced evenly every `PI` rad
 *    across one complete `4*PI` (720-deg) crankshaft cycle.
 */
constexpr double CRANK_R = 0.048;
constexpr double ROD_L = 0.145;
constexpr double CYL_Z[4] = {-0.62, -0.49, -0.36, -0.23};
constexpr double CRANK_PHASE[4] = {0.0, PI, PI, 0.0};
// 1-3-4-2 four-stroke firing order over 4*PI crank radians
constexpr double FIRE_PHASE[4] = {0.0, 3.0 * PI, PI, 2.0 * PI};

/** Build a Phong metallic material with cool-steel specular highlight for cutaway machinery. */
MaterialPtr metalMat(int hex, double shine = 70) {
  return phong({.color = hex, .specular = 0xaab4c0, .shininess = shine});
}

/**
 * Build a procedural spur-gear wheel in the XY plane (rotating about Z):
 * cylindrical hub disc rotated onto Z plus `teeth` radially placed rectangular
 * gear teeth around `radius * 1.07`.
 */
std::shared_ptr<Group> makeGearWheel(double radius, double thickness, int teeth, const MaterialPtr& mat) {
  auto g = make<Group>();
  auto disc = make<Mesh>(cylinderGeometry(radius, radius, thickness, std::max(12, teeth), 1)->rotateX(PI / 2).shared_from_this(), mat);
  g->add(disc);
  auto toothGeo = boxGeometry(radius * 0.22, radius * 0.28, thickness * 0.92);
  for (int i = 0; i < teeth; i++) {
    const double a = (static_cast<double>(i) / teeth) * PI * 2.0;
    auto t = make<Mesh>(toothGeo, mat);
    t->position.set(std::cos(a) * (radius + radius * 0.07), std::sin(a) * (radius + radius * 0.07), 0);
    t->rotation.z = a;
    g->add(t);
  }
  return g;
}

std::shared_ptr<Group> findNode(const gltf::BuiltHierarchy& h, const std::string& name) {
  auto it = h.nodes.find(name);
  return it != h.nodes.end() ? it->second : nullptr;
}

}  // namespace

/**
 * Initialize the private studio-lit cutaway scene (dark `#0e141e` background,
 * hemisphere fill, warm front-right key light, cool rear-left rim light) and
 * position `cam_` on the open `+X` cutaway side looking slightly downward at
 * the engine-to-gearbox junction.
 */
DrivetrainView::DrivetrainView() {
  scene_->background = Color(0x0e141e);
  auto hemi = hemisphereLight(0xd8e6ff, 0x263244, 1.35);
  auto key = directionalLight(0xfff7ea, 1.85);
  key->position.set(2.4, 2.8, 2.0);
  auto rim = directionalLight(0x66a8ff, 0.85);
  rim->position.set(-2.2, 1.2, -2.0);
  scene_->add(hemi, key, rim, modelHolder_);

  cam_->position.set(1.55, 0.68, 0.95);
  cam_->lookAt(0.0, 0.08, 0.05);
}

DrivetrainView::~DrivetrainView() = default;

/**
 * Ensure the active transmission cutaway (`"cutaway_auto"` or `"cutaway_manual"`)
 * is populated, asynchronously upgrading from the built-in procedural model to
 * the sculpted Blender GLB once `VehicleStream` finishes streaming it.
 *
 * Passing `VehicleStream::isDrivetrainHighlightMaterial` prevents the asset cache
 * from deduplicating emissive combustion/clutch/synchro/band/fluid materials so
 * live per-frame emissive highlights mutate safely in place.
 */
void DrivetrainView::ensureModel(bool automatic) {
  const std::string assetId = automatic ? "cutaway_auto" : "cutaway_manual";
  VehicleStream& stream = VehicleStream::get();
  const uint64_t ver = stream.version();

  const bool modeChanged = !hasModel_ || builtForAuto_ != automatic;
  if (!modeChanged && (usingGlb_ || ver == streamVer_)) {
    // Still nudge async loader once if GLB not attempted yet
    if (!usingGlb_ && !stream.failed(assetId, ModelLod::Full)) stream.request(assetId, ModelLod::Full);
    return;
  }

  streamVer_ = ver;
  builtForAuto_ = automatic;

  gltf::BuiltHierarchy glb = stream.instantiate(assetId, ModelLod::Full, VehicleStream::isDrivetrainHighlightMaterial);
  if (glb.root) {
    for (const ObjectPtr& ch : std::vector<ObjectPtr>(modelHolder_->children)) modelHolder_->remove(ch);
    modelHolder_->add(glb.root);
    bindNodes(glb, automatic);
    usingGlb_ = true;
    hasModel_ = true;
    return;
  }

  if (modeChanged || usingGlb_ || modelHolder_->children.empty()) {
    buildProcedural(automatic);
    usingGlb_ = false;
    hasModel_ = true;
  }
}

/**
 * Bind named kinematic pivot nodes and mutable highlight materials from a
 * streamed GLB `BuiltHierarchy`, snapshotting axial Z rest offsets (`clutchDiscBaseZ_`,
 * `pressureBaseZ_`, `bearingBaseZ_`, `synchroBaseZ_`) so `poseManual()` slides
 * components relative to the sculpted model's authored positions.
 */
void DrivetrainView::bindNodes(const gltf::BuiltHierarchy& h, bool automatic) {
  crankshaft_ = findNode(h, "Crankshaft");
  camshaft_ = findNode(h, "Camshaft");
  for (int i = 0; i < 4; i++) {
    pistons_[i] = findNode(h, "Piston_" + std::to_string(i + 1));
    rods_[i] = findNode(h, "Rod_" + std::to_string(i + 1));
    glowMats_[i] = nullptr;
    if (auto gn = findNode(h, "Glow_" + std::to_string(i + 1))) {
      gn->traverse([&](Object3D& o) {
        if (o.type == ObjectType::Mesh && !glowMats_[i]) glowMats_[i] = static_cast<Mesh&>(o).material;
      });
    }
  }
  flywheel_ = findNode(h, "Flywheel");
  clutchDisc_ = findNode(h, "ClutchDisc");
  pressurePlate_ = findNode(h, "PressurePlate");
  throwoutBearing_ = findNode(h, "ThrowoutBearing");
  inputShaft_ = findNode(h, "InputShaft");
  layShaft_ = findNode(h, "LayShaft");
  outputShaft_ = findNode(h, "OutputShaft");
  synchro12_ = findNode(h, "Synchro_12");
  synchro34_ = findNode(h, "Synchro_34");
  synchro56_ = findNode(h, "Synchro_56");
  synchroR_ = findNode(h, "Synchro_R");
  clutchDiscBaseZ_ = clutchDisc_ ? clutchDisc_->position.z : 0.0;
  pressureBaseZ_ = pressurePlate_ ? pressurePlate_->position.z : 0.0;
  bearingBaseZ_ = throwoutBearing_ ? throwoutBearing_->position.z : 0.0;
  synchroBaseZ_[0] = synchro12_ ? synchro12_->position.z : 0.0;
  synchroBaseZ_[1] = synchro34_ ? synchro34_->position.z : 0.0;
  synchroBaseZ_[2] = synchro56_ ? synchro56_->position.z : 0.0;
  synchroBaseZ_[3] = synchroR_ ? synchroR_->position.z : 0.0;

  auto firstMat = [](const std::shared_ptr<Group>& g) -> MaterialPtr {
    MaterialPtr out;
    if (g) {
      g->traverse([&](Object3D& o) {
        if (o.type == ObjectType::Mesh && !out) out = static_cast<Mesh&>(o).material;
      });
    }
    return out;
  };
  clutchGlowMat_ = firstMat(clutchDisc_);
  synchroMats_ = {firstMat(synchro12_), firstMat(synchro34_), firstMat(synchro56_), firstMat(synchroR_)};

  impeller_ = findNode(h, "TorqueConverter_Impeller");
  turbine_ = findNode(h, "TorqueConverter_Turbine");
  stator_ = findNode(h, "TorqueConverter_Stator");
  sunGear_ = findNode(h, "Planetary_Sun");
  carrier_ = findNode(h, "Planetary_Carrier");
  ringGear_ = findNode(h, "Planetary_Ring");
  for (int i = 0; i < 3; i++) bandMats_[i] = firstMat(findNode(h, "ClutchBand_" + std::to_string(i + 1)));
  fluidMat_ = firstMat(stator_);
  (void)automatic;
}

/**
 * Synthesize the built-in procedural 3D cutaway fallback when the GLB asset is
 * still loading or unavailable.
 *
 * Cutaway layout along Z (`-Z` front engine -> `0` bellhousing -> `+Z` gearbox rear):
 *  - Engine block shell, cylinder head, half-cylinder liners (`theta = PI..2*PI`),
 *    and bellhousing are sectioned away on the `+X` side (camera side) and bordered
 *    by red cutaway trim (`0xc83e2b`) so pistons, rods, clutch/converter, and gears
 *    remain completely unobstructed.
 *  - Manual branch (`!automatic`): flywheel, sprung clutch disc, diaphragm-finger
 *    pressure plate, throwout bearing/fork, coaxial input & output shafts, lower
 *    counter-rotating layshaft (`y = -0.128`), and four sliding synchronizer sleeves.
 *  - Automatic branch (`automatic`): cutaway torque converter (impeller, translucent
 *    fluid-glow stator torus, turbine), planetary gearset (sun, 3-planet carrier,
 *    cutaway ring gear), and three circumferential friction clutch bands.
 */
void DrivetrainView::buildProcedural(bool automatic) {
  for (const ObjectPtr& ch : std::vector<ObjectPtr>(modelHolder_->children)) modelHolder_->remove(ch);

  auto root = make<Group>();
  modelHolder_->add(root);

  const MaterialPtr blockMat = metalMat(0x525d6c, 35);
  const MaterialPtr cutEdgeMat = lambert({.color = 0xc83e2b});
  const MaterialPtr alloyMat = metalMat(0xbcc6d2, 95);
  const MaterialPtr steelMat = metalMat(0x8894a2, 110);
  const MaterialPtr brassMat = metalMat(0xcfa142, 90);
  const MaterialPtr darkIron = metalMat(0x30363f, 45);
  const MaterialPtr frictionMat = lambert({.color = 0x5c3c28});
  const MaterialPtr housingMat = phong({.color = 0x647080, .side = Side::Double, .specular = 0xaab4c0, .shininess = 50});
  const MaterialPtr linerMat = phong({.color = 0x8894a2, .side = Side::Double, .specular = 0xaab4c0, .shininess = 110});

  // ---- Engine block cutaway shell (left half + rear bulkhead + cutaway red trim so right +X side is wide open) ----
  auto blockBack = make<Mesh>(boxGeometry(0.14, 0.38, 0.58), blockMat);
  blockBack->position.set(-0.11, 0.14, -0.425);
  auto oilPan = make<Mesh>(boxGeometry(0.24, 0.08, 0.56), darkIron);
  oilPan->position.set(-0.02, -0.10, -0.425);
  auto cylHead = make<Mesh>(boxGeometry(0.22, 0.07, 0.58), alloyMat);
  cylHead->position.set(-0.04, 0.34, -0.425);
  auto cutRimTop = make<Mesh>(boxGeometry(0.015, 0.02, 0.58), cutEdgeMat);
  cutRimTop->position.set(0.075, 0.34, -0.425);
  auto cutRimBot = make<Mesh>(boxGeometry(0.015, 0.02, 0.56), cutEdgeMat);
  cutRimBot->position.set(0.095, -0.06, -0.425);
  root->add(blockBack, oilPan, cylHead, cutRimTop, cutRimBot);

  // Cylinder sleeve back halves + combustion glow chambers
  for (int i = 0; i < 4; i++) {
    const double z = CYL_Z[i];
    auto liner = make<Mesh>(cylinderGeometry(0.046, 0.046, 0.19, 14, 1, true, PI, PI), linerMat);
    liner->position.set(0, 0.19, z);
    root->add(liner);

    glowMats_[i] = lambert({.color = 0x22262e, .emissive = 0xff6a14, .emissiveIntensity = 0.0});
    auto glow = make<Mesh>(cylinderGeometry(0.042, 0.042, 0.028, 12), glowMats_[i]);
    glow->position.set(0, 0.295, z);
    root->add(glow);
  }

  // ---- Crankshaft ----
  crankshaft_ = make<Group>();
  crankshaft_->position.set(0, 0.0, -0.425);
  auto crankMain = make<Mesh>(cylinderGeometry(0.024, 0.024, 0.66, 12)->rotateX(PI / 2).shared_from_this(), steelMat);
  crankshaft_->add(crankMain);
  for (int i = 0; i < 4; i++) {
    const double lz = CYL_Z[i] - (-0.425);
    const double dir = std::cos(CRANK_PHASE[i]);
    auto web1 = make<Mesh>(boxGeometry(0.042, 0.082, 0.014), darkIron);
    web1->position.set(0, dir * 0.022, lz - 0.026);
    auto web2 = make<Mesh>(boxGeometry(0.042, 0.082, 0.014), darkIron);
    web2->position.set(0, dir * 0.022, lz + 0.026);
    auto pin = make<Mesh>(cylinderGeometry(0.018, 0.018, 0.046, 10)->rotateX(PI / 2).shared_from_this(), alloyMat);
    pin->position.set(0, dir * CRANK_R, lz);
    crankshaft_->add(web1, web2, pin);
  }
  root->add(crankshaft_);

  // ---- Camshaft ----
  camshaft_ = make<Group>();
  camshaft_->position.set(-0.045, 0.38, -0.425);
  auto camBar = make<Mesh>(cylinderGeometry(0.014, 0.014, 0.60, 10)->rotateX(PI / 2).shared_from_this(), steelMat);
  camshaft_->add(camBar);
  for (int i = 0; i < 4; i++) {
    const double lz = CYL_Z[i] - (-0.425);
    auto lobe = make<Mesh>(boxGeometry(0.026, 0.044, 0.018), alloyMat);
    lobe->position.set(0, 0.009, lz);
    lobe->rotation.z = i * 1.1;
    camshaft_->add(lobe);
  }
  root->add(camshaft_);

  // ---- Pistons & connecting rods ----
  for (int i = 0; i < 4; i++) {
    pistons_[i] = make<Group>();
    pistons_[i]->position.set(0, 0.18, CYL_Z[i]);
    auto crown = make<Mesh>(cylinderGeometry(0.041, 0.041, 0.046, 16), alloyMat);
    auto ring1 = make<Mesh>(cylinderGeometry(0.0425, 0.0425, 0.005, 16), darkIron);
    ring1->position.y = 0.015;
    auto ring2 = make<Mesh>(cylinderGeometry(0.0425, 0.0425, 0.005, 16), darkIron);
    ring2->position.y = 0.004;
    pistons_[i]->add(crown, ring1, ring2);
    root->add(pistons_[i]);

    rods_[i] = make<Group>();
    rods_[i]->position.set(0, 0.18, CYL_Z[i]);
    auto beam = make<Mesh>(boxGeometry(0.016, ROD_L, 0.014), steelMat);
    beam->position.y = -ROD_L * 0.5;
    auto bigEnd = make<Mesh>(cylinderGeometry(0.024, 0.024, 0.024, 12)->rotateX(PI / 2).shared_from_this(), brassMat);
    bigEnd->position.y = -ROD_L;
    rods_[i]->add(beam, bigEnd);
    root->add(rods_[i]);
  }

  // ---- Gearbox cutaway casing (left -X half only so +X camera view of clutch / torque converter is completely unobstructed) ----
  auto bellBack = make<Mesh>(cylinderGeometry(0.185, 0.155, 0.22, 18, 1, true, PI, PI)->rotateX(PI / 2).shared_from_this(), housingMat);
  bellBack->position.set(0, 0.0, 0.02);
  auto gearCase = make<Mesh>(boxGeometry(0.16, 0.30, 0.68), housingMat);
  gearCase->position.set(-0.12, -0.02, 0.48);
  auto gearCut = make<Mesh>(boxGeometry(0.015, 0.02, 0.68), cutEdgeMat);
  gearCut->position.set(-0.04, 0.13, 0.48);
  root->add(bellBack, gearCase, gearCut);

  // Clear stale handles from previous gearbox mode
  flywheel_.reset();
  clutchDisc_.reset();
  pressurePlate_.reset();
  throwoutBearing_.reset();
  inputShaft_.reset();
  layShaft_.reset();
  outputShaft_.reset();
  synchro12_.reset();
  synchro34_.reset();
  synchro56_.reset();
  synchroR_.reset();
  clutchGlowMat_.reset();
  synchroMats_ = {};
  impeller_.reset();
  turbine_.reset();
  stator_.reset();
  sunGear_.reset();
  carrier_.reset();
  ringGear_.reset();
  bandMats_ = {};
  fluidMat_.reset();

  if (!automatic) {
    // ---- Manual Gearbox: Flywheel, Separating Clutch, Input/Lay/Output Shafts, 4 Sliding Synchronizers ----
    flywheel_ = make<Group>();
    flywheel_->position.set(0, 0.0, -0.07);
    flywheel_->add(makeGearWheel(0.145, 0.028, 28, darkIron));
    root->add(flywheel_);

    clutchGlowMat_ = lambert({.color = 0x7a4c2d, .emissive = 0x22c8ff, .emissiveIntensity = 0.0});
    clutchDisc_ = make<Group>();
    clutchDisc_->position.set(0, 0.0, -0.032);
    clutchDiscBaseZ_ = -0.032;
    auto discMesh = make<Mesh>(cylinderGeometry(0.125, 0.125, 0.016, 22)->rotateX(PI / 2).shared_from_this(), clutchGlowMat_);
    auto hub = make<Mesh>(cylinderGeometry(0.035, 0.035, 0.034, 12)->rotateX(PI / 2).shared_from_this(), steelMat);
    for (int s = 0; s < 4; s++) {
      const double a = s * PI * 0.5;
      auto spr = make<Mesh>(cylinderGeometry(0.012, 0.012, 0.032, 8)->rotateZ(a).shared_from_this(), brassMat);
      spr->position.set(std::cos(a) * 0.062, std::sin(a) * 0.062, 0);
      clutchDisc_->add(spr);
    }
    clutchDisc_->add(discMesh, hub);
    root->add(clutchDisc_);

    pressurePlate_ = make<Group>();
    pressurePlate_->position.set(0, 0.0, 0.002);
    pressureBaseZ_ = 0.002;
    auto ppRing = make<Mesh>(torusGeometry(0.105, 0.018, 8, 22), alloyMat);
    pressurePlate_->add(ppRing);
    for (int f = 0; f < 10; f++) {
      const double a = (f / 10.0) * PI * 2.0;
      auto finger = make<Mesh>(boxGeometry(0.014, 0.062, 0.008), steelMat);
      finger->position.set(std::cos(a) * 0.068, std::sin(a) * 0.068, 0.018);
      finger->rotation.z = a - PI * 0.5;
      pressurePlate_->add(finger);
    }
    root->add(pressurePlate_);

    throwoutBearing_ = make<Group>();
    throwoutBearing_->position.set(0, 0.0, 0.056);
    bearingBaseZ_ = 0.056;
    auto brg = make<Mesh>(cylinderGeometry(0.038, 0.038, 0.026, 16)->rotateX(PI / 2).shared_from_this(), brassMat);
    auto fork = make<Mesh>(boxGeometry(0.022, 0.14, 0.018), cutEdgeMat);
    fork->position.set(0, -0.07, 0.015);
    throwoutBearing_->add(brg, fork);
    root->add(throwoutBearing_);

    // Input shaft (front), Output/main shaft (center-rear), Layshaft (below)
    inputShaft_ = make<Group>();
    inputShaft_->position.set(0, 0.0, 0.10);
    inputShaft_->add(make<Mesh>(cylinderGeometry(0.018, 0.018, 0.24, 12)->rotateX(PI / 2).shared_from_this(), steelMat));
    auto inGear = makeGearWheel(0.052, 0.026, 14, alloyMat);
    inGear->position.z = 0.08;
    inputShaft_->add(inGear);
    root->add(inputShaft_);

    outputShaft_ = make<Group>();
    outputShaft_->position.set(0, 0.0, 0.50);
    outputShaft_->add(make<Mesh>(cylinderGeometry(0.020, 0.020, 0.62, 12)->rotateX(PI / 2).shared_from_this(), steelMat));
    const double gearZ[6] = {-0.23, -0.11, -0.02, 0.09, 0.18, 0.27};
    const double gearR[6] = {0.088, 0.076, 0.066, 0.056, 0.048, 0.042};
    for (int g = 0; g < 6; g++) {
      auto gw = makeGearWheel(gearR[g], 0.024, 12 + g, alloyMat);
      gw->position.z = gearZ[g];
      outputShaft_->add(gw);
    }
    root->add(outputShaft_);

    layShaft_ = make<Group>();
    layShaft_->position.set(0, -0.128, 0.46);
    layShaft_->add(make<Mesh>(cylinderGeometry(0.017, 0.017, 0.66, 12)->rotateX(PI / 2).shared_from_this(), steelMat));
    const double layZ[7] = {-0.28, -0.19, -0.07, 0.02, 0.13, 0.22, 0.31};
    const double layR[7] = {0.074, 0.040, 0.052, 0.062, 0.072, 0.080, 0.086};
    for (int g = 0; g < 7; g++) {
      auto lw = makeGearWheel(layR[g], 0.024, 12, steelMat);
      lw->position.z = layZ[g];
      layShaft_->add(lw);
    }
    root->add(layShaft_);

    // Four sliding synchronizer collars (1-2, 3-4, 5-6, R)
    const double sZ[4] = {0.33, 0.535, 0.725, 0.21};
    std::shared_ptr<Group>* sPtrs[4] = {&synchro12_, &synchro34_, &synchro56_, &synchroR_};
    for (int i = 0; i < 4; i++) {
      synchroMats_[i] = lambert({.color = 0xd2a438, .emissive = 0x00b8ff, .emissiveIntensity = 0.0});
      auto sg = make<Group>();
      sg->position.set(0, i == 3 ? -0.065 : 0.0, sZ[i]);
      synchroBaseZ_[i] = sZ[i];
      auto sleeve = make<Mesh>(cylinderGeometry(0.042, 0.042, 0.032, 16)->rotateX(PI / 2).shared_from_this(), synchroMats_[i]);
      auto groove = make<Mesh>(torusGeometry(0.044, 0.007, 6, 16), darkIron);
      sg->add(sleeve, groove);
      root->add(sg);
      *sPtrs[i] = sg;
    }
    (void)frictionMat;
  } else {
    // ---- Automatic Gearbox: Cutaway Torque Converter + Planetary Gearset + 3 Friction Bands ----
    impeller_ = make<Group>();
    impeller_->position.set(0, 0.0, -0.03);
    auto impShell = make<Mesh>(cylinderGeometry(0.145, 0.145, 0.045, 22, 1, true, 0, PI * 1.45)->rotateX(PI / 2).shared_from_this(), metalMat(0xd08a2a, 85));
    impeller_->add(impShell);
    for (int b = 0; b < 12; b++) {
      const double a = (b / 12.0) * PI * 2.0;
      auto vane = make<Mesh>(boxGeometry(0.010, 0.055, 0.036), brassMat);
      vane->position.set(std::cos(a) * 0.105, std::sin(a) * 0.105, 0.0);
      vane->rotation.z = a + 0.35;
      impeller_->add(vane);
    }
    root->add(impeller_);

    fluidMat_ = lambert({.color = 0x1a90d8, .transparent = true, .opacity = 0.65, .emissive = 0x1ac8ff, .emissiveIntensity = 0.25});
    stator_ = make<Group>();
    stator_->position.set(0, 0.0, 0.025);
    auto stRing = make<Mesh>(torusGeometry(0.065, 0.018, 8, 18), fluidMat_);
    stator_->add(stRing);
    root->add(stator_);

    turbine_ = make<Group>();
    turbine_->position.set(0, 0.0, 0.075);
    auto turbHub = make<Mesh>(cylinderGeometry(0.032, 0.032, 0.16, 12)->rotateX(PI / 2).shared_from_this(), alloyMat);
    turbHub->position.z = 0.07;
    turbine_->add(turbHub);
    for (int b = 0; b < 12; b++) {
      const double a = (b / 12.0) * PI * 2.0;
      auto vane = make<Mesh>(boxGeometry(0.010, 0.055, 0.032), alloyMat);
      vane->position.set(std::cos(a) * 0.102, std::sin(a) * 0.102, 0.0);
      vane->rotation.z = a - 0.35;
      turbine_->add(vane);
    }
    root->add(turbine_);

    // Planetary gearset: Sun, 3-planet Carrier, Cutaway Ring Gear
    sunGear_ = make<Group>();
    sunGear_->position.set(0, 0.0, 0.42);
    sunGear_->add(makeGearWheel(0.044, 0.065, 14, brassMat));
    sunGear_->add(make<Mesh>(cylinderGeometry(0.018, 0.018, 0.40, 12)->rotateX(PI / 2).shared_from_this(), steelMat));
    root->add(sunGear_);

    carrier_ = make<Group>();
    carrier_->position.set(0, 0.0, 0.42);
    for (int p = 0; p < 3; p++) {
      const double a = (p / 3.0) * PI * 2.0;
      auto planet = makeGearWheel(0.036, 0.052, 10, alloyMat);
      planet->position.set(std::cos(a) * 0.084, std::sin(a) * 0.084, 0.0);
      carrier_->add(planet);
      auto arm = make<Mesh>(boxGeometry(0.018, 0.09, 0.014), steelMat);
      arm->position.set(std::cos(a) * 0.045, std::sin(a) * 0.045, 0.048);
      arm->rotation.z = a - PI * 0.5;
      carrier_->add(arm);
    }
    auto outBar = make<Mesh>(cylinderGeometry(0.022, 0.022, 0.34, 12)->rotateX(PI / 2).shared_from_this(), alloyMat);
    outBar->position.z = 0.22;
    carrier_->add(outBar);
    root->add(carrier_);

    ringGear_ = make<Group>();
    ringGear_->position.set(0, 0.0, 0.42);
    auto ringShell = make<Mesh>(torusGeometry(0.132, 0.016, 8, 26, PI * 1.45), metalMat(0x708498, 90));
    ringGear_->add(ringShell);
    root->add(ringGear_);

    // Three clamping friction clutch bands around the planetary drums
    const double bz[3] = {0.26, 0.42, 0.58};
    for (int i = 0; i < 3; i++) {
      bandMats_[i] = lambert({.color = 0x563826, .emissive = 0xff9420, .emissiveIntensity = 0.0});
      auto band = make<Mesh>(torusGeometry(0.155, 0.014, 8, 22, PI * 1.35), bandMats_[i]);
      band->position.set(0, 0, bz[i]);
      band->rotation.z = PI * 0.35;
      root->add(band);
    }
  }
}

/**
 * Step visibility state machine, stroboscopic crankshaft/camshaft rotation,
 * exact inline-4 slider-crank piston/rod motion, 1-3-4-2 combustion glow,
 * active transmission kinematics, and gentle camera sway.
 *
 * Stroboscopic rate mapping:
 *  Real engine speeds (800..6000 RPM = 13..100 rev/s) alias severely at 60 FPS,
 *  making shafts appear frozen or backward. Mapping `crankOmega = clamp(rpm * 0.0042 + 1.8,
 *  0, 22.0)` rad/s preserves clear visual speed response while keeping every stroke
 *  and firing pulse legible.
 *
 * Exact slider-crank equations for cylinder `i` at crank angle `th = crankAngle_ + CRANK_PHASE[i]`:
 *   `pinX    = CRANK_R * sin(th)`
 *   `pinY    = CRANK_R * cos(th)`
 *   `pistonY = pinY + sqrt(ROD_L^2 - pinX^2)`
 *   `rodTilt = asin(pinX / ROD_L)` (positive tilt swings the rod's big end toward `(pinX, pinY)`).
 */
void DrivetrainView::update(const DrivetrainState& s, double dt, const std::string& mode, bool enabled) {
  dt = std::clamp(dt, 0.0, 0.1);
  time_ += dt;
  lastState_ = s;

  if (!enabled || mode == "never") {
    alpha_ = std::max(0.0, alpha_ - dt * 6.0);
    return;
  }

  ensureModel(s.automatic);

  // Detect gear changes (manual or automatic) and clutch usage
  if (s.gear != curGear_) {
    prevGear_ = curGear_;
    curGear_ = s.gear;
    shiftTimer_ = 1.65;
  }
  if (s.automatic && s.selector != lastSelector_) {
    lastSelector_ = s.selector;
    shiftTimer_ = 1.65;
  }
  if (!s.automatic && s.clutch > 0.12) {
    shiftTimer_ = std::max(shiftTimer_, 1.25);
  }
  if (shiftTimer_ > 0.0) shiftTimer_ = std::max(0.0, shiftTimer_ - dt);

  const bool wantVisible = (mode == "always") || (mode == "shift" && (shiftTimer_ > 0.0 || s.clutch > 0.12));
  const double targetAlpha = wantVisible ? 1.0 : 0.0;
  const double rate = wantVisible ? 8.5 : 3.2;
  alpha_ += (targetAlpha - alpha_) * std::min(1.0, dt * rate);
  if (alpha_ < 0.005 && !wantVisible) alpha_ = 0.0;

  // Visually legible stroboscopic crankshaft angular velocity (never turns into aliased flicker at high RPM)
  const double effRpm = s.engineRunning ? std::max(0.0, s.rpm) : 0.0;
  const double crankOmega = effRpm > 5.0 ? std::clamp(effRpm * 0.0042 + 1.8, 0.0, 22.0) : 0.0;
  crankAngle_ = std::fmod(crankAngle_ + crankOmega * dt, PI * 4.0);

  if (crankshaft_) crankshaft_->rotation.z = -crankAngle_;
  if (camshaft_) camshaft_->rotation.z = -crankAngle_ * 0.5;

  // True slider-crank piston + connecting rod kinematics & 1-3-4-2 four-stroke combustion glow
  for (int i = 0; i < 4; i++) {
    const double th = crankAngle_ + CRANK_PHASE[i];
    const double pinX = CRANK_R * std::sin(th);
    const double pinY = CRANK_R * std::cos(th);
    const double pistonY = pinY + std::sqrt(std::max(1e-6, ROD_L * ROD_L - pinX * pinX));
    const double rodTilt = std::asin(std::clamp(pinX / ROD_L, -0.95, 0.95));

    if (pistons_[i]) pistons_[i]->position.y = pistonY;
    if (rods_[i]) {
      rods_[i]->position.y = pistonY;
      rods_[i]->rotation.z = rodTilt;
    }
    if (glowMats_[i]) {
      double cycle = std::fmod(crankAngle_ - FIRE_PHASE[i] + PI * 4.0, PI * 4.0);
      double fire = (s.engineRunning && cycle >= 0.0 && cycle < 1.25) ? std::sin((cycle / 1.25) * PI) : 0.0;
      const double powerBoost = 0.45 + 0.85 * std::clamp(s.throttle, 0.0, 1.0);
      glowMats_[i]->emissiveIntensity = fire * powerBoost * 1.4;
      glowMats_[i]->color.setHex(fire > 0.2 ? 0xffa63a : 0x22262e);
    }
  }

  if (s.automatic) poseAuto(s, dt);
  else poseManual(s, dt);

  // Subtle breathing camera sweep so 3D depth reads effortlessly
  const double sway = std::sin(time_ * 0.55) * 0.06;
  cam_->position.set(1.52 + sway * 0.4, 0.66 + std::cos(time_ * 0.4) * 0.025, 0.92 + sway);
  cam_->lookAt(0.0, 0.07, 0.08);
}

/**
 * Synchronize manual transmission kinematics and visual torque-path highlights.
 *
 * Mechanical coupling:
 *  - `flywheel_` and `pressurePlate_` rotate rigidly with `-crankAngle_`.
 *  - `inputShaft_` and `clutchDisc_` smoothly blend between engine speed (`engOmega`,
 *    clutch engaged) and wheel-reflected speed (`+/- outOmega * ratio`, clutch open)
 *    as `clutchSmooth_` varies in `[0, 1]`; `layShaft_` counter-rotates at `-0.68 * inOmega`.
 *  - Disengaging the clutch separates `clutchDisc_` (`+42 mm`) and `pressurePlate_`
 *    (`+68 mm`) away from the flywheel while advancing `throwoutBearing_` (`-22 mm`)
 *    into the diaphragm fingers and illuminating `clutchGlowMat_` in cyan/amber.
 *  - Synchronizer sleeves (`1-2`, `3-4`, `5-6`, `R`) slide `+/- 44 mm` along `outputShaft_`
 *    toward the engaged gear (`-1` odd / `+1` even), glowing amber (`0xffaa1a`) while
 *    in transit and emerald (`0x18e090`) once seated.
 */
void DrivetrainView::poseManual(const DrivetrainState& s, double dt) {
  const double effRpm = s.engineRunning ? std::max(0.0, s.rpm) : 0.0;
  const double engOmega = effRpm > 5.0 ? std::clamp(effRpm * 0.0042 + 1.8, 0.0, 22.0) : 0.0;
  const double targetClutch = std::clamp(s.clutch, 0.0, 1.0);
  clutchSmooth_ += (targetClutch - clutchSmooth_) * std::min(1.0, dt * 16.0);

  // Output shaft angular speed driven by road speed; input shaft either coupled to engine or to wheels
  const double ratio = s.gearRatio > 0.1 ? s.gearRatio : (s.gear == -1 ? 3.6 : (s.gear > 0 ? std::max(0.7, 3.8 / s.gear) : 0.0));
  const double outOmega = std::clamp(s.speed * 0.75, -14.0, 18.0);
  const double gearInOmega = (s.gear != 0 && ratio > 0.1) ? (s.gear < 0 ? -outOmega * ratio : outOmega * ratio) : 0.0;
  const double inOmega = engOmega * (1.0 - clutchSmooth_) + gearInOmega * clutchSmooth_;
  const double layOmega = -inOmega * 0.68;

  inputAngle_ = std::fmod(inputAngle_ + inOmega * dt, PI * 2.0);
  layAngle_ = std::fmod(layAngle_ + layOmega * dt, PI * 2.0);
  outputAngle_ = std::fmod(outputAngle_ + outOmega * dt, PI * 2.0);

  if (flywheel_) flywheel_->rotation.z = -crankAngle_;
  if (clutchDisc_) {
    clutchDisc_->rotation.z = -inputAngle_;
    // Visible axial disengagement gap between flywheel and clutch disc
    clutchDisc_->position.z = clutchDiscBaseZ_ + clutchSmooth_ * 0.042;
  }
  if (pressurePlate_) {
    pressurePlate_->rotation.z = -crankAngle_;
    pressurePlate_->position.z = pressureBaseZ_ + clutchSmooth_ * 0.068;
  }
  if (throwoutBearing_) {
    throwoutBearing_->position.z = bearingBaseZ_ - clutchSmooth_ * 0.022;
  }
  if (clutchGlowMat_) {
    // Highlight clutch plate brightly in cyan-amber while disengaged so driver immediately sees clutch opening
    clutchGlowMat_->emissive.setHex(clutchSmooth_ > 0.2 ? 0x1fd2ff : 0xff7722);
    clutchGlowMat_->emissiveIntensity = clutchSmooth_ * 1.15;
  }
  if (inputShaft_) inputShaft_->rotation.z = -inputAngle_;
  if (layShaft_) layShaft_->rotation.z = -layAngle_;
  if (outputShaft_) outputShaft_->rotation.z = -outputAngle_;

  // Sliding synchronizer sleeve targets (-1 left gear, 0 neutral, +1 right gear)
  std::array<double, 4> target{0, 0, 0, 0};
  int activeSynchro = -1;
  switch (s.gear) {
    case 1: target[0] = -1.0; activeSynchro = 0; break;
    case 2: target[0] = +1.0; activeSynchro = 0; break;
    case 3: target[1] = -1.0; activeSynchro = 1; break;
    case 4: target[1] = +1.0; activeSynchro = 1; break;
    case 5: target[2] = -1.0; activeSynchro = 2; break;
    case 6: target[2] = +1.0; activeSynchro = 2; break;
    case -1: target[3] = +1.0; activeSynchro = 3; break;
    default: break;
  }

  std::shared_ptr<Group>* sPtrs[4] = {&synchro12_, &synchro34_, &synchro56_, &synchroR_};
  for (int i = 0; i < 4; i++) {
    synchroPos_[i] += (target[i] - synchroPos_[i]) * std::min(1.0, dt * 14.0);
    if (*sPtrs[i]) {
      (*sPtrs[i])->position.z = synchroBaseZ_[i] + synchroPos_[i] * 0.044;
      (*sPtrs[i])->rotation.z = -outputAngle_;
    }
    if (synchroMats_[i]) {
      const bool moving = std::abs(synchroPos_[i] - target[i]) > 0.05;
      const bool engaged = (i == activeSynchro);
      if (moving) {
        synchroMats_[i]->emissive.setHex(0xffaa1a);
        synchroMats_[i]->emissiveIntensity = 1.15;
      } else if (engaged) {
        synchroMats_[i]->emissive.setHex(0x18e090);
        synchroMats_[i]->emissiveIntensity = 0.72;
      } else {
        synchroMats_[i]->emissiveIntensity = 0.0;
      }
    }
  }
}

/**
 * Synchronize automatic transmission torque-converter slip, planetary gearset
 * speed regimes, and clamping friction-band highlights.
 *
 * Mechanical regimes:
 *  - Torque converter: `impeller_` tracks engine `-crankAngle_`; `turbine_` stalls
 *    in Park, locks 1:1 to `engOmega` when `converterLocked`, or slips between
 *    `0.32 * engOmega` and `0.68 * roadTurbine`. `fluidMat_` glows bright cyan
 *    proportional to converter `slip` and switches to calm emerald on lockup.
 *  - Planetary gearset (`sunGear_`, `carrier_`, `ringGear_`):
 *      - Park: all elements halted, all 3 bands lit red (`0xff4433`);
 *      - Neutral: unloaded freewheel with bands dark;
 *      - Reverse: carrier held (`carW = 0`) so ring counter-rotates (`-0.45 * sunW`);
 *      - Underdrive (D1-D2): ring held (`ringW = 0`), carrier turns slower (`0.34x / 0.52x`);
 *      - Direct (D3-D4): carrier and ring approach 1:1 lockup with sun;
 *      - Overdrive (D5-D6): sun slowed (`0.25x`), carrier and ring overdrive input (`1.18x / 1.38x`).
 *  - Active clamping bands pulse amber (`0xffaa18`) during the first `0.65 s` of a
 *    gear/selector transition (`shiftTimer_ > 1.0`) and settle to emerald (`0x22d88a`).
 */
void DrivetrainView::poseAuto(const DrivetrainState& s, double dt) {
  const double effRpm = s.engineRunning ? std::max(0.0, s.rpm) : 0.0;
  const double engOmega = effRpm > 5.0 ? std::clamp(effRpm * 0.0042 + 1.8, 0.0, 22.0) : 0.0;
  const bool inPark = (s.selector == -2 || s.gear == -2);
  const bool inNeutral = (s.selector == 0 || s.gear == 0);
  const bool inRev = (s.selector == -1 || s.gear == -1);

  // Torque converter slip: turbine tracks road/load speed when unlocked, matches impeller when locked
  const double roadTurbine = std::clamp(std::abs(s.speed) * 1.1 + (inNeutral ? engOmega * 0.35 : 0.0), 0.0, 20.0);
  const double turbOmega = inPark ? 0.0 : (s.converterLocked ? engOmega : (engOmega * 0.32 + roadTurbine * 0.68));
  const double slip = inPark ? 0.0 : std::clamp(std::abs(engOmega - turbOmega) / std::max(1.0, engOmega), 0.0, 1.0);

  turbineAngle_ = std::fmod(turbineAngle_ + turbOmega * dt, PI * 2.0);
  if (impeller_) impeller_->rotation.z = -crankAngle_;
  if (turbine_) turbine_->rotation.z = -turbineAngle_;
  if (stator_) stator_->rotation.z = s.converterLocked ? -turbineAngle_ : -turbineAngle_ * 0.45;
  if (fluidMat_) {
    // Fluid coupling glows cyan under torque-converter slip, emerald when lockup clutch engages
    fluidMat_->emissive.setHex(s.converterLocked ? 0x20e088 : 0x18c4ff);
    fluidMat_->emissiveIntensity = s.converterLocked ? 0.55 : (0.25 + slip * 1.15);
  }

  // Planetary gearset kinematics & clamping clutch bands
  double sunW = turbOmega;
  double carW = 0.0;
  double ringW = 0.0;
  std::array<double, 3> bandGlow{0.0, 0.0, 0.0};

  if (inPark) {
    sunW = carW = ringW = 0.0;
    bandGlow = {0.9, 0.9, 0.9};
  } else if (inNeutral) {
    sunW = turbOmega * 0.4;
    carW = turbOmega * 0.15;
    ringW = turbOmega * 0.25;
  } else if (inRev) {
    // Carrier locked -> Ring reverses against Sun
    carW = 0.0;
    ringW = -sunW * 0.45;
    bandGlow = {0.1, 1.0, 0.2};
  } else {
    const int g = std::clamp(s.gear, 1, 6);
    if (g <= 2) {
      // Underdrive: Ring held -> Carrier turns slower than Sun
      ringW = 0.0;
      carW = sunW * (g == 1 ? 0.34 : 0.52);
      bandGlow = {g == 1 ? 1.0 : 0.3, 0.0, g == 2 ? 1.0 : 0.2};
    } else if (g <= 4) {
      // Near direct / 1:1 lockup
      carW = sunW * (g == 3 ? 0.78 : 1.0);
      ringW = sunW * (g == 3 ? 0.65 : 1.0);
      bandGlow = {0.5, 0.85, g == 4 ? 0.85 : 0.0};
    } else {
      // Overdrive: Sun held/slowed -> Output faster than input
      sunW = turbOmega * 0.25;
      carW = turbOmega * (g == 5 ? 1.18 : 1.38);
      ringW = carW * 1.12;
      bandGlow = {0.0, 0.9, 0.95};
    }
  }

  sunAngle_ = std::fmod(sunAngle_ + sunW * dt, PI * 2.0);
  carrierAngle_ = std::fmod(carrierAngle_ + carW * dt, PI * 2.0);
  ringAngle_ = std::fmod(ringAngle_ + ringW * dt, PI * 2.0);

  if (sunGear_) sunGear_->rotation.z = -sunAngle_;
  if (carrier_) carrier_->rotation.z = -carrierAngle_;
  if (ringGear_) ringGear_->rotation.z = -ringAngle_;

  for (int i = 0; i < 3; i++) {
    if (!bandMats_[i]) continue;
    const bool shiftFlash = shiftTimer_ > 1.0;
    bandMats_[i]->emissive.setHex(shiftFlash ? 0xffaa18 : (inPark ? 0xff4433 : 0x22d88a));
    bandMats_[i]->emissiveIntensity = bandGlow[i] * (shiftFlash ? 1.25 : 0.85);
  }
}

/**
 * Render the cutaway `scene_` directly into a scissor-clipped PiP rectangle
 * `(x, y, w, h)` on the main screen framebuffer (`setRenderTarget(nullptr)`).
 *
 * State isolation invariants:
 *  - Enabling `scissorTest` together with `autoClear = true` clears colour and
 *    depth exclusively inside `(x, y, w, h)`, leaving the main 3D world intact.
 *  - Setting `renderer.info.autoReset = false` prevents this secondary PiP draw
 *    from zeroing out the main scene's draw-call and triangle profiling counters.
 *  - All mutated renderer state (`scissorTest`, full-screen viewport, `autoClear`,
 *    `info.autoReset`) is unconditionally restored before returning.
 */
void DrivetrainView::render(Renderer& renderer, int screenW, int screenH, int x, int y, int w, int h) {
  if (!visible() || w < 16 || h < 16 || screenW <= 0 || screenH <= 0) return;

  cam_->aspect = static_cast<double>(w) / static_cast<double>(h);
  cam_->updateProjectionMatrix();

  const bool prevAutoClear = renderer.autoClear;
  const bool prevAutoReset = renderer.info.autoReset;
  renderer.setRenderTarget(nullptr);
  renderer.setViewport(x, y, w, h);
  renderer.setScissor(x, y, w, h);
  renderer.setScissorTest(true);
  renderer.autoClear = true;
  // 2.7.2: preserve the main frame's triangle/draw counters instead of resetting them to this static PiP
  renderer.info.autoReset = false;
  renderer.render(*scene_, *cam_);
  renderer.setScissorTest(false);
  renderer.setViewport(0, 0, screenW, screenH);
  renderer.autoClear = prevAutoClear;
  renderer.info.autoReset = prevAutoReset;
}

}  // namespace fs
