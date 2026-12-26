// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim 3.0.0 — Frame-by-Frame & Per-Component Crash-Test Destruction Inspector Tests.
 *
 * Verifies:
 *  1. Rolling 360-frame recording across a real 80 km/h JBeamChassis + VehicleHealth +
 *     VehicleDamageRig frontal wall impact (60+ frames), including vehicle pose, velocity,
 *     impact G, 44-node / ~141-beam JBeam state, cascade, VehicleHealth, and 10 panels.
 *  2. Automatic millisecond-timestamped impact/rupture/detachment event detection
 *     ("Front Bumper Impact", "Radiator Ruptured", "Hood Buckled", "Airbag Deployed", etc.).
 *  3. Frame scrubbing backwards to frame 0 (pre-impact: Radiator 100%, 0 mm crush) ->
 *     mid-impact frame -> post-impact frame (Radiator damaged/ruptured, crush > 0 mm),
 *     verifying exact live JBeam, mesh, and panel state restoration on the rig.
 *  4. Per-component analysis catalog across all 15 `CrashComponentId` entries,
 *     including exact 3D focus target coordinates for the inspector camera.
 *  5. 3D Inspector view modes (`setInspectorView`): X-ray ghost shell, damage-tinted
 *     component highlight, and JBeam stress cage `LineSegments` overlay, plus clean
 *     material restoration on exit.
 *  6. `CrashInspectorPanel` DOM creation, slider scrubbing, event marker click,
 *     component switching (`Radiator`, `Engine`, `WholeCar`), X-ray/Cage toggles,
 *     playback stepping, and clean close/restore.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "game/crashinspector.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "render/car.h"
#include "render/damage.h"
#include "render/expvehicle.h"
#include "render/vehiclestream.h"
#include "physics/pe_jbeam.h"
#include "physics/vehicle/health.h"
#include "physics/vehicle/vehicle.h"
#include "ui/crashinspector.h"

using namespace fs;

namespace {

int gPass = 0;
int gFail = 0;

#define CHECK(cond, fmt, ...)                                         \
  do {                                                                \
    if (cond) {                                                       \
      gPass++;                                                        \
      std::printf("  [PASS] " fmt "\n", ##__VA_ARGS__);               \
    } else {                                                          \
      gFail++;                                                        \
      std::printf("  [FAIL] " fmt "\n", ##__VA_ARGS__);               \
    }                                                                 \
  } while (0)

struct FlatGround : Ground {
  void sample(double, double, double, GroundSample& out) override {
    out.y = 0.0;
    out.nx = 0.0;
    out.ny = 1.0;
    out.nz = 0.0;
    out.grip = 1.0;
    out.rolling = 1.0;
  }
};

const CrashEvent* findEvent(const std::vector<CrashEvent>& evs, CrashComponentId comp, const std::string& keyword) {
  for (const CrashEvent& e : evs) {
    if (e.component != comp) continue;
    if (e.description.find(keyword) != std::string::npos) return &e;
  }
  return nullptr;
}

void testRecordingAndEventDetection() {
  std::printf("\n1. High-frequency recording (80 km/h wall crash, 60+ frames) & event detection\n");
  PlayerCar car;
  VehicleHealth health;
  VehicleDamageRig rig;
  rig.attachTo(&car, 4.68, 1.76, 1.46, 1520.0);

  // Verify named internal parts exist even on procedural fallback car
  const bool hasRad = rig.internalPart("damage:radiator") != nullptr;
  const bool hasEng = rig.internalPart("damage:engineBlock") != nullptr;
  const bool hasArm0 = rig.internalPart("damage:arm_0") != nullptr;
  const bool hasStrut3 = rig.internalPart("damage:strut_3") != nullptr;
  const bool hasFan = rig.internalPart("damage:radiatorFan") != nullptr;
  CHECK(hasRad && hasEng && hasArm0 && hasStrut3 && hasFan,
        "Named internal damage parts exist: radiator=%d engineBlock=%d arm_0=%d strut_3=%d fan=%d",
        hasRad, hasEng, hasArm0, hasStrut3, hasFan);

  // Record 10 pre-impact cruise frames at 80 km/h (22.22 m/s)
  CrashInspectorSession session;
  session.attachRig(&rig);
  const Vector3 velCruise(0.0, 0.0, -22.222);
  const double cruiseSpeedMs = velCruise.length();
  Vector3 carPos(0.0, 0.0, 0.0);
  double simT = 0.0;
  constexpr double kDt = 1.0 / 60.0;

  for (int i = 0; i < 10; i++) {
    CrashInspectorRecordInput in;
    in.rig = &rig;
    in.health = &health;
    in.carPos = carPos;
    in.carVel = velCruise;
    in.dtSec = kDt;
    in.impactG = 0.0;
    in.explicitTimeSec = simT;
    CHECK(session.record(in), "Pre-impact frame %d recorded", i);
    carPos.z -= cruiseSpeedMs * kDt;
    simT += kDt;
  }
  const int preImpactFrames = static_cast<int>(session.frameCount());

  // Trigger 80 km/h frontal concrete wall crash!
  const double crashMs = 80.0 / 3.6;
  LocalImpact wallHit;
  wallHit.lx = 0.0;
  wallHit.ly = 0.52;
  wallHit.lz = -2.30;
  wallHit.nx = 0.0;
  wallHit.ny = 0.0;
  wallHit.nz = 1.0;
  wallHit.speed = crashMs;
  wallHit.impulse = 1520.0 * crashMs;
  wallHit.geometry = ImpactGeometry::FlatWall;

  health.applyImpact(wallHit, 4.68, 1.76, 1.46);
  rig.onImpact(wallHit, health, carPos, Quaternion(), velCruise, 0x2a5d9f);

  const double impactStartT = simT;
  const double crashPulse = 0.085;
  const double estImpactG = (crashMs / crashPulse) / 9.81;
  const double firstPostImpactT = simT;

  // Record 90 post-impact frames (~1.5 s at 60 Hz -> total ~100 frames)
  for (int i = 0; i < 90; i++) {
    double effDt = kDt;
    double dNow = simT;
    rig.step(health, carPos, Quaternion(), effDt, dNow, [](double, double) { return 0.0; });
    rig.syncToHealth(health);
    const double speedNow = std::max(0.0, cruiseSpeedMs * std::exp(-i * 0.09));
    Vector3 velNow(0.0, 0.0, -speedNow);
    carPos.z -= speedNow * effDt;
    CrashInspectorRecordInput in;
    in.rig = &rig;
    in.health = &health;
    in.carPos = carPos;
    in.carVel = velNow;
    in.dtSec = effDt;
    in.impactG = (i < 8) ? estImpactG * std::exp(-i * 0.25) : 0.0;
    in.explicitTimeSec = simT;
    in.localImpact = (i == 0) ? &wallHit : nullptr;
    if (!session.record(in)) break;  // stops recording once auto-frozen (~2.5 s delay, we record ~1.5 s so stays open unless frozen)
    if (i == 0) session.notifyImpact(wallHit, estImpactG);
    simT += effDt;
  }

  const int totalFrames = static_cast<int>(session.frameCount());
  const auto& evs = session.events();
  std::printf("  Recorded %d frames (pre-impact %d), %zu events, peakG=%.1f\n",
              totalFrames, preImpactFrames, evs.size(), session.peakImpactG());

  for (const CrashEvent& ev : evs) {
    std::printf("    [%+.3f s] [%s/%s] %s\n", ev.timeSec - impactStartT,
                CrashInspectorSession::severityKey(ev.severity), ev.componentLabel.c_str(), ev.description.c_str());
  }

  CHECK(totalFrames >= 60 && totalFrames <= 100,
        "Recorded %d frames (>= 60 required for 80 km/h wall crash)", totalFrames);
  CHECK(session.hasRecordedImpact() && session.peakImpactG() > 20.0,
        "Impact detected with accurate peak G (%.1f G > 20 G)", session.peakImpactG());

  const CrashEvent* evImpact = findEvent(evs, CrashComponentId::FrontBumper, "Impact");
  CHECK(evImpact != nullptr && std::abs(evImpact->timeSec - firstPostImpactT) < 0.05 && evImpact->severity == CrashEventSeverity::Critical,
        "Front bumper impact marker timestamped accurately (%+.1f ms from impact)",
        evImpact ? (evImpact->timeSec - firstPostImpactT) * 1000.0 : -9999.0);

  const CrashEvent* evRadRupture = findEvent(evs, CrashComponentId::Radiator, "Radiator Ruptured");
  CHECK(evRadRupture != nullptr && evRadRupture->timeSec >= firstPostImpactT - 1e-4,
        "Radiator Ruptured event detected at %ld ms after start",
        evRadRupture ? static_cast<long>(std::llround((evRadRupture->timeSec - session.frameAt(0).timeSec) * 1000.0)) : -1L);

  const CrashEvent* evHood = findEvent(evs, CrashComponentId::Hood, "Hood Buckled");
  CHECK(evHood != nullptr, "Hood Buckled event detected");

  const CrashEvent* evAirbag = findEvent(evs, CrashComponentId::Airbag, "Airbag Deployed");
  CHECK(evAirbag != nullptr, "Airbag Deployed event detected");

  const CrashFrameSnapshot& finalFrame = session.frameAt(session.frameCount() - 1);
  CHECK(finalFrame.damage.jbeam.cascade.buckledBeams >= 4 && finalFrame.damage.jbeam.cascade.brokenBeams == 0,
        "JBeam cage buckled=%d beams at 80 km/h impact (no hyper-velocity fractures at 80 km/h)",
        finalFrame.damage.jbeam.cascade.buckledBeams);

  CHECK(finalFrame.damage.jbeam.nodes.size() == JB_NODE_COUNT && finalFrame.damage.jbeam.beams.size() >= 120,
        "Each snapshot captures complete %zu-node, %zu-beam state",
        finalFrame.damage.jbeam.nodes.size(), finalFrame.damage.jbeam.beams.size());
  CHECK(evs.size() >= 4, "Multiple millisecond damage events recorded (%zu)", evs.size());

  // High-speed hyper-velocity session verifying beam fracture detection ("Frame Beam Fractured" + brokenBeams > 0)
  {
    PlayerCar car2;
    VehicleHealth h2;
    VehicleDamageRig rig2;
    rig2.attachTo(&car2, 4.70, 1.75, 1.46, 1520.0);
    CrashInspectorSession s2;
    s2.attachRig(&rig2);
    s2.setAutoFreezeEnabled(false);
    const double v250 = 250.0 / 3.6;
    LocalImpact hit250;
    hit250.lx = 0.0;
    hit250.ly = 0.52;
    hit250.lz = -2.32;
    hit250.nz = 1.0;
    hit250.speed = v250;
    hit250.impulse = 1520.0 * v250;
    hit250.geometry = ImpactGeometry::FlatWall;
    h2.applyImpact(hit250, 4.70, 1.75, 1.46);
    rig2.onImpact(hit250, h2, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -v250), 0x2a5d9f);
    s2.notifyImpact(hit250, -1.0);
    double t2 = 0.0;
    for (int i = 0; i < 110; i++) {
      rig2.step(h2, Vector3(0, 0, 0), Quaternion(), 0.005, t2, [](double, double) { return 0.0; });
      rig2.syncToHealth(h2);
      CrashInspectorRecordInput in;
      in.rig = &rig2;
      in.health = &h2;
      in.carVel = Vector3(0, 0, -v250 * std::max(0.0, 1.0 - i * 0.04));
      in.dtSec = 0.005;
      in.impactG = (i < 4) ? 1200.0 : 0.0;
      in.explicitTimeSec = t2;
      s2.record(in);
      t2 += 0.005;
    }
    const CrashFrameSnapshot& f250 = s2.frameAt(s2.frameCount() - 1);
    const CrashEvent* evFracture = findEvent(s2.events(), CrashComponentId::FrameRails, "Frame Beam Fractured");
    CHECK(f250.damage.jbeam.cascade.brokenBeams > 0 && evFracture != nullptr,
          "250 km/h hyper-impact detects fractured beams (broken=%d, event='%s')",
          f250.damage.jbeam.cascade.brokenBeams, evFracture ? evFracture->description.c_str() : "none");
  }
}

void testScrubbingAndStateRestore() {
  std::printf("\n2. Frame scrubbing (frame 0 -> mid-impact -> post-impact -> frame 0) & rig restore\n");
  PlayerCar car;
  VehicleHealth health;
  VehicleDamageRig rig;
  rig.attachTo(&car, 4.68, 1.76, 1.46, 1520.0);

  CrashInspectorSession session;
  session.attachRig(&rig);
  constexpr double kDt = 1.0 / 60.0;
  const double crashMs = 80.0 / 3.6;
  double simT = 0.0;
  Vector3 carPos(0.0, 0.0, 0.0);

  // Record 15 pre-impact frames
  for (int i = 0; i < 15; i++) {
    CrashInspectorRecordInput in;
    in.rig = &rig;
    in.health = &health;
    in.carPos = carPos;
    in.carVel = Vector3(0.0, 0.0, -crashMs);
    in.dtSec = kDt;
    in.impactG = 0.0;
    in.explicitTimeSec = simT;
    session.record(in);
    simT += kDt;
  }

  // Impact
  LocalImpact wallHit;
  wallHit.lx = 0.0;
  wallHit.ly = 0.52;
  wallHit.lz = -2.30;
  wallHit.nz = 1.0;
  wallHit.speed = crashMs;
  wallHit.impulse = 1520.0 * crashMs;
  wallHit.geometry = ImpactGeometry::FlatWall;
  health.applyImpact(wallHit, 4.68, 1.76, 1.46);
  rig.onImpact(wallHit, health, carPos, Quaternion(), Vector3(0.0, 0.0, -crashMs), 0x2a5d9f);

  // Record 75 impact frames
  for (int i = 0; i < 75; i++) {
    rig.step(health, carPos, Quaternion(), kDt, simT, [](double, double) { return 0.0; });
    rig.syncToHealth(health);
    CrashInspectorRecordInput in;
    in.rig = &rig;
    in.health = &health;
    in.carPos = carPos;
    in.carVel = Vector3(0.0, 0.0, -crashMs * std::max(0.0, 1.0 - i * 0.05));
    in.dtSec = kDt;
    in.impactG = i < 5 ? 110.0 : 0.0;
    in.explicitTimeSec = simT;
    if (!session.record(in)) break;
    simT += kDt;
  }

  CHECK(session.frameCount() >= 60, "Timeline has %zu frames for scrubbing", session.frameCount());

  // Enter inspector mode with Radiator selected (internal -> enables X-ray automatically)
  session.enterInspectMode(&rig);
  session.selectComponent(CrashComponentId::Radiator);
  CHECK(session.isInspecting() && rig.inspectorActive() &&
            rig.inspectorFocus() == CrashComponentId::Radiator && rig.inspectorXrayShell(),
        "Inspector entered with Radiator focus & X-ray shell active");

  // Verify radiator mesh highlight material has green->red damage tint and is attached
  const auto focusMeshes = rig.highlightedMeshes();
  CHECK(!focusMeshes.empty(), "Radiator highlight matched %zu 3D mesh(es)", focusMeshes.size());

  // Scrub backwards to frame 0 (pre-impact)
  session.scrubToFrame(0);
  const CrashComponentAnalysis rad0 = session.analyzeCurrent(CrashComponentId::Radiator);
  const CrashFrameSnapshot& f0 = session.frameAt(0);
  double maxNodeErr0 = 0.0;
  for (const JBeamNode& nd : rig.jbeam().nodes()) maxNodeErr0 = std::max(maxNodeErr0, nd.pos.distanceTo(nd.restPos));
  CHECK(rad0.integrityPct >= 99.9 && rad0.deformationMm < 1.0 && rad0.status == CrashComponentStatus::Intact,
        "Frame 0 (pre-impact): Radiator %.0f%% intact, %.1f mm deformation, status=%s",
        rad0.integrityPct, rad0.deformationMm, rad0.statusLabel.c_str());
  CHECK(f0.damage.airbagDeployed == false, "Frame 0 (pre-impact): airbag stowed");
  CHECK(maxNodeErr0 < 1e-9 && rig.totalVertexDisplacement() == 0.0,
        "Frame 0 restores exact 0.000 mm factory JBeam & body mesh geometry (err=%.1e, disp=%.3f)",
        maxNodeErr0, rig.totalVertexDisplacement());

  // Scrub forward to mid-impact frame (impactStartFrame + 15)
  const int impactIdx = std::max(15, session.impactFrameIndex());
  const int midIdx = std::min(static_cast<int>(session.frameCount()) - 1, impactIdx + 15);
  session.scrubToFrame(midIdx);
  const CrashComponentAnalysis radMid = session.analyzeCurrent(CrashComponentId::Radiator);
  const CrashComponentAnalysis wholeMid = session.analyzeCurrent(CrashComponentId::WholeCar);
  CHECK(wholeMid.deformationMm > 50.0 && radMid.deformationMm > 10.0,
        "Mid-impact frame %d: WholeCar %.0f mm crush, Radiator %.0f mm disp (%.0f%%)",
        midIdx, wholeMid.deformationMm, radMid.deformationMm, radMid.integrityPct);

  // Scrub to final post-impact frame
  session.goToEnd();
  const CrashComponentAnalysis radEnd = session.analyzeCurrent(CrashComponentId::Radiator);
  const CrashComponentAnalysis engEnd = session.analyzeCurrent(CrashComponentId::Engine);
  const CrashComponentAnalysis wholeEnd = session.analyzeCurrent(CrashComponentId::WholeCar);
  const CrashComponentAnalysis suspEnd = session.analyzeCurrent(CrashComponentId::SuspensionWheels);
  const CrashComponentAnalysis windEnd = session.analyzeCurrent(CrashComponentId::Windscreen);
  const CrashComponentAnalysis airEnd = session.analyzeCurrent(CrashComponentId::Airbag);

  CHECK(radEnd.integrityPct < 40.0 && radEnd.status == CrashComponentStatus::RupturedDetached &&
            radEnd.deformationMm > 150.0 && wholeEnd.deformationMm > 300.0,
        "Post-impact frame: Radiator %.0f%% %s (%.0f mm), WholeCar crush %.0f mm",
        radEnd.integrityPct, radEnd.statusLabel.c_str(), radEnd.deformationMm, wholeEnd.deformationMm);
  CHECK(airEnd.status == CrashComponentStatus::Critical && airEnd.metrics.size() >= 3,
        "Airbag post-impact status='%s', metrics=%zu", airEnd.statusLabel.c_str(), airEnd.metrics.size());
  CHECK(engEnd.integrityPct < 99.0 && suspEnd.integrityPct < 99.0 && windEnd.integrityPct < 99.0,
        "Engine %.0f%%, Suspension %.0f%%, Windscreen %.0f%% show post-impact damage",
        engEnd.integrityPct, suspEnd.integrityPct, windEnd.integrityPct);

  // Scrub back to frame 0 again to confirm reversible bidirectional scrubbing
  session.scrubToFrame(0);
  const CrashComponentAnalysis radBack0 = session.analyzeCurrent(CrashComponentId::Radiator);
  double maxNodeErrBack = 0.0;
  for (const JBeamNode& nd : rig.jbeam().nodes()) maxNodeErrBack = std::max(maxNodeErrBack, nd.pos.distanceTo(nd.restPos));
  CHECK(radBack0.integrityPct >= 99.9 && radBack0.deformationMm < 1.0 && maxNodeErrBack < 1e-9 &&
            rig.totalVertexDisplacement() == 0.0 && !rig.airbagDeployed(),
        "Scrubbing back to frame 0 again restores pristine car (Radiator %.0f%%, err=%.1e, airbag=%d)",
        radBack0.integrityPct, maxNodeErrBack, rig.airbagDeployed() ? 1 : 0);

  // Verify all 15 components analyze cleanly with finite numbers
  bool allFinite = true;
  for (const CrashComponentInfo& info : CrashInspectorSession::componentCatalog()) {
    const CrashComponentAnalysis an = session.analyzeComponent(session.frameAt(session.frameCount() - 1), info.id);
    if (!std::isfinite(an.integrityPct) || !std::isfinite(an.deformationMm) || !std::isfinite(an.focusLocalPos.x) ||
        !std::isfinite(an.focusLocalPos.y) || !std::isfinite(an.focusLocalPos.z)) {
      allFinite = false;
    }
  }
  CHECK(allFinite && CrashInspectorSession::componentCatalog().size() == 15,
        "All %zu catalog components return finite integrity, deformation & 3D focus coordinates",
        CrashInspectorSession::componentCatalog().size());

  // Verify clean inspector exit restores materials & hides overlays
  session.exitInspectMode(&rig);
  CHECK(!rig.inspectorActive() && !rig.inspectorXrayShell() && !rig.inspectorJBeamCageVisible(),
        "Exit inspector disables X-ray, highlight & JBeam cage overlay cleanly");
}

void testInspector3DVisualModes() {
  std::printf("\n3. 3D Inspector X-Ray shell, highlight, JBeam stress cage overlay & restore\n");
  PlayerCar car;
  VehicleHealth health;
  VehicleDamageRig rig;
  rig.attachTo(&car, 4.68, 1.76, 1.46, 1520.0);

  // Find the procedural outer paint mesh to record its baseline material properties
  std::shared_ptr<Mesh> paintMesh;
  car.root->traverse([&](Object3D& o) {
    if (paintMesh || o.type != ObjectType::Mesh) return;
    auto m = static_cast<Mesh*>(&o);
    if (m->material && m->material->name.empty() && m->geometry && m->geometry->position() &&
        m->geometry->position()->count() > 100) {
      paintMesh = std::dynamic_pointer_cast<Mesh>(o.shared_from_this());
    }
  });
  if (!paintMesh) {
    // Fallback: first visible Group child mesh under exterior.group
    car.root->traverse([&](Object3D& o) {
      if (paintMesh || o.type != ObjectType::Mesh) return;
      auto m = static_cast<Mesh*>(&o);
      if (m->material && !m->material->transparent && m->geometry) {
        paintMesh = std::dynamic_pointer_cast<Mesh>(o.shared_from_this());
      }
    });
  }
  CHECK(paintMesh != nullptr && paintMesh->material != nullptr,
        "Located outer body mesh for X-ray opacity verification");
  const MaterialPtr origPaintMat = paintMesh ? paintMesh->material : nullptr;

  // Crash 80 km/h so radiator ruins, beads buckle & fracture
  const double crashMs = 80.0 / 3.6;
  LocalImpact wallHit;
  wallHit.lx = 0.0;
  wallHit.ly = 0.52;
  wallHit.lz = -2.30;
  wallHit.nz = 1.0;
  wallHit.speed = crashMs;
  wallHit.impulse = 1520.0 * crashMs;
  wallHit.geometry = ImpactGeometry::FlatWall;
  health.applyImpact(wallHit, 4.68, 1.76, 1.46);
  rig.onImpact(wallHit, health, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -crashMs), 0x2a5d9f);
  for (int i = 0; i < 70; i++) {
    rig.step(health, Vector3(0, 0, 0), Quaternion(), 1.0 / 60.0, i / 60.0, [](double, double) { return 0.0; });
    rig.syncToHealth(health);
  }

  // Enter inspector view focusing Radiator with X-Ray Shell + JBeam Stress Cage enabled
  const MaterialPtr preInspectorMat = paintMesh ? paintMesh->material : nullptr;
  rig.setInspectorView(true, CrashComponentId::Radiator, true, true);
  rig.setInspectorHighlight(0.15);  // critical crimson tint

  CHECK(rig.inspectorActive() && rig.inspectorXrayShell() && rig.inspectorJBeamCageVisible(),
        "Inspector view active: X-Ray=%d, JBeamCage=%d",
        rig.inspectorXrayShell() ? 1 : 0, rig.inspectorJBeamCageVisible() ? 1 : 0);

  MaterialPtr xrayMat;
  if (paintMesh && preInspectorMat) {
    xrayMat = paintMesh->material;
    CHECK(xrayMat != preInspectorMat && xrayMat->transparent && xrayMat->opacity <= 0.22 && !xrayMat->depthWrite,
          "Outer shell switched to ghost X-ray material (transparent=%d, opacity=%.2f, depthWrite=%d)",
          xrayMat->transparent ? 1 : 0, xrayMat->opacity, xrayMat->depthWrite ? 1 : 0);
  }

  // Radiator mesh should be highlighted with red-tinted emissive while interior is NOT ghosted
  auto radMesh = rig.radiatorMesh();
  CHECK(radMesh && radMesh->material && !radMesh->material->transparent && radMesh->material->emissiveIntensity > 0.5,
        "Radiator mesh highlighted with emissive glow (intensity=%.2f)",
        radMesh && radMesh->material ? radMesh->material->emissiveIntensity : 0.0);

  // Verify radiator highlight color shifts from green (intact=1.0) to red (critical=0.1)
  rig.setInspectorHighlight(1.0);
  const Color greenCol = radMesh ? radMesh->material->emissive : Color();
  rig.setInspectorHighlight(0.1);
  const Color redCol = radMesh ? radMesh->material->emissive : Color();
  CHECK(greenCol.g > greenCol.r * 1.5 && redCol.r > redCol.g * 1.5,
        "Damage-tinted highlight responds to integrity: green=(%.2f,%.2f,%.2f) red=(%.2f,%.2f,%.2f)",
        greenCol.r, greenCol.g, greenCol.b, redCol.r, redCol.g, redCol.b);

  // Verify JBeam stress cage LineSegments geometry & vertex color encoding (buckled orange, intact green)
  auto cage = rig.jbeamCageOverlay();
  const size_t beamCount = rig.jbeam().beams().size();
  bool cageValid = false;
  int orangeVerts = 0, greenVerts = 0;
  if (cage && cage->geometry) {
    AttrPtr pa = cage->geometry->getAttribute("position");
    AttrPtr ca = cage->geometry->getAttribute("color");
    if (pa && ca && pa->count() == beamCount * 2 && ca->count() == beamCount * 2) {
      cageValid = true;
      for (size_t i = 0; i < ca->count(); i++) {
        const double r = ca->getX(i), g = ca->getY(i);
        if (r > 0.90 && g > 0.30 && g < 0.65) orangeVerts++;
        if (g > 0.70 && r < 0.35) greenVerts++;
      }
    }
  }
  CHECK(cageValid && cage->visible && orangeVerts > 0 && greenVerts > 0,
        "JBeam stress cage LineSegments updated (%zu beams, orangeBuckled=%d, greenIntact=%d)",
        beamCount, orangeVerts, greenVerts);

  // Verify broken beams render bright red in the JBeam cage on a 250 km/h hyper-velocity crash
  {
    PlayerCar car2;
    VehicleHealth h2;
    VehicleDamageRig rig2;
    rig2.attachTo(&car2, 4.70, 1.75, 1.46, 1520.0);
    const double v250 = 250.0 / 3.6;
    LocalImpact hit250;
    hit250.lx = 0.0;
    hit250.ly = 0.52;
    hit250.lz = -2.32;
    hit250.nz = 1.0;
    hit250.speed = v250;
    hit250.impulse = 1520.0 * v250;
    hit250.geometry = ImpactGeometry::FlatWall;
    h2.applyImpact(hit250, 4.70, 1.75, 1.46);
    rig2.onImpact(hit250, h2, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -v250), 0x2a5d9f);
    double now2 = 0.0;
    for (int i = 0; i < 110; i++) {
      now2 += 0.005;
      rig2.step(h2, Vector3(0, 0, 0), Quaternion(), 0.005, now2, [](double, double) { return 0.0; });
      rig2.syncToHealth(h2);
    }
    rig2.setInspectorView(true, CrashComponentId::WholeCar, false, true);
    auto cage2 = rig2.jbeamCageOverlay();
    int redVerts = 0;
    if (cage2 && cage2->geometry) {
      if (AttrPtr ca = cage2->geometry->getAttribute("color")) {
        for (size_t i = 0; i < ca->count(); i++) {
          if (ca->getX(i) > 0.85 && ca->getY(i) < 0.25) redVerts++;
        }
      }
    }
    CHECK(redVerts > 0, "JBeam cage marks fractured beams bright red at 250 km/h (redVerts=%d, broken=%d)",
          redVerts, rig2.jbeam().cascade().brokenBeams);
    rig2.setInspectorView(false);
  }

  // Focus bounding box overlay exists & visible for Radiator
  auto focusBox = car.root->getObjectByName("damage:focusBox");
  CHECK(focusBox != nullptr && focusBox->visible,
        "Focused component highlight bounding box is visible in 3D");

  // Focus Engine component and verify engine block highlights too
  rig.setInspectorView(true, CrashComponentId::Engine, true, true);
  const auto engMeshes = rig.highlightedMeshes();
  CHECK(!engMeshes.empty(), "Engine focus highlighted %zu 3D mesh(es) (engineBlock / valveCover / GLB engine)",
        engMeshes.size());

  // Exit inspector and verify exact restoration of original opaque material
  rig.setInspectorView(false);
  CHECK(!rig.inspectorActive() && !rig.inspectorJBeamCageVisible() && !focusBox->visible,
        "Inspector exit hides cage overlay and focus box");
  if (paintMesh && preInspectorMat) {
    CHECK(paintMesh->material == preInspectorMat && paintMesh->material != xrayMat &&
              !paintMesh->material->transparent && std::abs(paintMesh->material->opacity - 1.0) < 1e-6 &&
              paintMesh->material->depthWrite,
          "Exit restores original opaque body material cleanly (opacity=%.2f, transparent=%d, depthWrite=%d)",
          paintMesh->material->opacity, paintMesh->material->transparent ? 1 : 0, paintMesh->material->depthWrite ? 1 : 0);
  }
  (void)origPaintMat;
}

void testCrashInspectorPanelUi() {
  std::printf("\n4. CrashInspectorPanel DOM creation, scrubbing, component switch & toggles\n");
  plat::native::manualClock(true);
  PlayerCar car;
  VehicleHealth health;
  VehicleDamageRig rig;
  rig.attachTo(&car, 4.68, 1.76, 1.46, 1520.0);

  CrashInspectorSession session;
  session.attachRig(&rig);
  constexpr double kDt = 1.0 / 60.0;
  const double crashMs = 80.0 / 3.6;
  double simT = 0.0;

  // Record 12 pre-impact frames
  for (int i = 0; i < 12; i++) {
    CrashInspectorRecordInput in;
    in.rig = &rig;
    in.health = &health;
    in.carVel = Vector3(0.0, 0.0, -crashMs);
    in.dtSec = kDt;
    in.impactG = 0.0;
    in.explicitTimeSec = simT;
    session.record(in);
    simT += kDt;
  }
  // Crash & record 65 post-impact frames
  LocalImpact wallHit;
  wallHit.lx = 0.0;
  wallHit.ly = 0.52;
  wallHit.lz = -2.30;
  wallHit.nz = 1.0;
  wallHit.speed = crashMs;
  wallHit.impulse = 1520.0 * crashMs;
  wallHit.geometry = ImpactGeometry::FlatWall;
  health.applyImpact(wallHit, 4.68, 1.76, 1.46);
  rig.onImpact(wallHit, health, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -crashMs), 0x2a5d9f);
  for (int i = 0; i < 65; i++) {
    rig.step(health, Vector3(0, 0, 0), Quaternion(), kDt, simT, [](double, double) { return 0.0; });
    rig.syncToHealth(health);
    CrashInspectorRecordInput in;
    in.rig = &rig;
    in.health = &health;
    in.carVel = Vector3(0.0, 0.0, -crashMs * std::max(0.0, 1.0 - i * 0.05));
    in.dtSec = kDt;
    in.impactG = i < 5 ? 110.0 : 0.0;
    in.explicitTimeSec = simT;
    session.record(in);
    simT += kDt;
  }

  // Build DOM panel inside #ui-equivalent container
  const dom::El uiRoot = dom::el("div", "ui");
  dom::body().append(uiRoot);
  int closeCalls = 0;
  CrashInspectorPanel panel(uiRoot, &session, [] { return std::string("en"); });
  panel.onClose = [&] { closeCalls++; };

  CHECK(!panel.isOpen() && panel.rootEl().hidden(), "Panel starts hidden/closed");
  panel.setOpen(true);
  CHECK(panel.isOpen() && !panel.rootEl().hidden() && session.isInspecting() && rig.inspectorActive(),
        "Open panel mounts DOM, enters inspect mode & activates 3D inspector view");

  // Verify slider bounds, time readout & event markers
  const std::string maxStr = panel.sliderEl().get("max");
  const int maxSlider = static_cast<int>(std::lround(std::strtod(maxStr.c_str(), nullptr)));
  CHECK(maxSlider == static_cast<int>(session.frameCount()) - 1 && maxSlider >= 60,
        "Timeline slider max matches frameCount-1 (%d)", maxSlider);

  const std::string tText = panel.timeEl().textContent();
  CHECK(tText.find("t =") != std::string::npos && tText.find("ms") != std::string::npos,
        "Millisecond clock readout present ('%s')", tText.c_str());

  const auto markers = panel.rootEl().querySelectorAll(".ci-marker");
  CHECK(!markers.empty(), "Colored event tick markers rendered on timeline track (%zu markers)", markers.size());

  // Verify all 15 component pills exist
  const auto compButtons = panel.rootEl().querySelectorAll(".ci-comp-pill");
  CHECK(compButtons.size() == 15, "All %zu component selector pills built", compButtons.size());

  // Interact with timeline slider: scrub to frame 0
  panel.sliderEl().value("0");
  dom::native::dispatch(panel.sliderEl(), "input");
  CHECK(session.playhead() == 0 && rig.jbeam().cascade().maxNodeDisp == 0.0,
        "DOM slider input to 0 scrubs session & rig back to frame 0 (maxDisp=%.3f)",
        rig.jbeam().cascade().maxNodeDisp);

  // Click a critical event marker: jumps timeline directly to that millisecond
  const auto markersAfter = panel.rootEl().querySelectorAll(".ci-marker");
  bool clickedMarker = false;
  for (const dom::El& mk : markersAfter) {
    if (mk.hasClass("ci-marker-critical")) {
      mk.click();
      clickedMarker = true;
      break;
    }
  }
  CHECK(clickedMarker && session.playhead() > 0 && rig.jbeam().cascade().maxNodeDisp > 0.05,
        "Clicking critical event marker jumped timeline to frame %d (maxDisp=%.3f m)",
        session.playhead(), rig.jbeam().cascade().maxNodeDisp);

  // Component switching: Radiator -> Engine -> WholeCar
  auto clickComp = [&](const char* key) -> bool {
    const dom::El b = panel.rootEl().querySelector(std::string(".ci-comp-pill[data-component=\"") + key + "\"]");
    if (!b) return false;
    b.click();
    return true;
  };
  const bool clickedRad = clickComp("radiator");
  CHECK(clickedRad && session.selectedComponent() == CrashComponentId::Radiator &&
            rig.inspectorFocus() == CrashComponentId::Radiator && rig.inspectorXrayShell(),
        "Clicking Radiator pill focuses Radiator & enables X-Ray shell");

  const bool clickedEng = clickComp("engine");
  CHECK(clickedEng && session.selectedComponent() == CrashComponentId::Engine &&
            rig.inspectorFocus() == CrashComponentId::Engine,
        "Clicking Engine pill focuses Engine component");

  const bool clickedWhole = clickComp("whole_car");
  CHECK(clickedWhole && session.selectedComponent() == CrashComponentId::WholeCar &&
            rig.inspectorFocus() == CrashComponentId::WholeCar && !rig.inspectorXrayShell(),
        "Clicking Whole Car pill focuses WholeCar & disables X-Ray shell");

  // Toggle X-Ray Shell back ON via button
  panel.xrayBtn().click();
  CHECK(session.xrayShell() && rig.inspectorXrayShell(), "X-Ray Shell toggle button enables X-Ray shell");

  // Toggle JBeam Stress Cage OFF then ON
  const bool cageBefore = session.showJBeamCage();
  panel.cageBtn().click();
  const bool cageAfter1 = session.showJBeamCage();
  const bool rigCageAfter1 = rig.inspectorJBeamCageVisible();
  panel.cageBtn().click();
  const bool cageAfter2 = session.showJBeamCage();
  CHECK(cageBefore == true && cageAfter1 == false && !rigCageAfter1 && cageAfter2 == true && rig.inspectorJBeamCageVisible(),
        "JBeam Stress Cage button toggles overlay cleanly (on->off->on)");

  // Transport controls: step next, prev, end, start
  panel.endBtn().click();
  CHECK(session.playhead() == static_cast<int>(session.frameCount()) - 1, "End button jumps to last frame (%d)", session.playhead());
  panel.prevBtn().click();
  CHECK(session.playhead() == static_cast<int>(session.frameCount()) - 2, "Prev button steps -1 frame (%d)", session.playhead());
  panel.nextBtn().click();
  CHECK(session.playhead() == static_cast<int>(session.frameCount()) - 1, "Next button steps +1 frame (%d)", session.playhead());
  panel.startBtn().click();
  CHECK(session.playhead() == 0, "Start button jumps to frame 0");

  // Telemetry card and event log populated
  CHECK(!panel.telemetryEl().textContent().empty() && !panel.eventLogEl().textContent().empty(),
        "Telemetry card and event log populated in DOM");
  CHECK(panel.rootEl().querySelectorAll(".ci-event-row").size() >= 3,
        "Scrollable event log shows %zu clickable entries", panel.rootEl().querySelectorAll(".ci-event-row").size());

  // Speed pill switch
  const dom::El sp025 = panel.rootEl().querySelector(".ci-speed-btn[data-speed=\"0.25x\"]");
  if (sp025) sp025.click();
  CHECK(std::abs(session.playbackSpeed() - 0.25) < 1e-6, "Speed pill switches playback speed to %.2fx", session.playbackSpeed());

  // Close (F5) button triggers onClose & exits inspect mode cleanly
  panel.closeBtn().click();
  CHECK(!panel.isOpen() && closeCalls == 1 && !session.isInspecting() && !rig.inspectorActive(),
        "Close button triggers onClose, hides panel & restores 3D materials (calls=%d)", closeCalls);

  uiRoot.remove();
}

void testRollingBufferAutoFreezeAndPlayback() {
  std::printf("\n5. Rolling 360-frame ring buffer, auto-freeze, and slow-mo playback stepping\n");
  PlayerCar car;
  VehicleHealth health;
  VehicleDamageRig rig;
  rig.attachTo(&car, 4.68, 1.76, 1.46, 1520.0);

  CrashInspectorSession session;
  session.attachRig(&rig);
  session.setMaxFrames(360);
  session.setAutoFreezeDelay(0.5);  // 0.5 s delay for fast deterministic test

  // Trigger impact at t=0
  LocalImpact hit;
  hit.lx = 0.0;
  hit.ly = 0.52;
  hit.lz = -2.30;
  hit.nz = 1.0;
  hit.speed = 75.0 / 3.6;
  hit.impulse = 1520.0 * hit.speed;
  hit.geometry = ImpactGeometry::FlatWall;
  health.applyImpact(hit, 4.68, 1.76, 1.46);
  rig.onImpact(hit, health, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -hit.speed), 0x2a5d9f);
  session.notifyImpact(hit, 95.0);

  // Record 420 frames at 60 Hz (~7 s) -> should auto-freeze 0.5 s after impact (~31 frames)
  int recorded = 0;
  for (int i = 0; i < 420; i++) {
    rig.step(health, Vector3(0, 0, 0), Quaternion(), 1.0 / 60.0, i / 60.0, [](double, double) { return 0.0; });
    rig.syncToHealth(health);
    if (session.record(rig, health, Vector3(), Quaternion(), Vector3(), 1.0 / 60.0, i == 0 ? 95.0 : 0.0, i / 60.0)) {
      recorded++;
    }
  }
  CHECK(recorded >= 28 && recorded <= 36 && session.isAutoFrozen() && session.isFrozen(),
        "Auto-freeze triggered ~0.5 s after peak impact (recorded=%d, autoFrozen=%d)",
        recorded, session.isAutoFrozen() ? 1 : 0);

  // Ring buffer capacity test: disable auto-freeze, manually record 460 frames -> caps at 360
  session.setAutoFreezeEnabled(false);
  session.startRecording(true);
  for (int i = 0; i < 460; i++) {
    session.record(rig, health, Vector3(), Quaternion(), Vector3(), 1.0 / 60.0, 0.0, i / 60.0);
  }
  CHECK(session.frameCount() == 360 &&
            std::abs(session.frameAt(0).timeSec - 100.0 / 60.0) < 1e-6 &&
            std::abs(session.frameAt(359).timeSec - 459.0 / 60.0) < 1e-6,
        "Rolling ring buffer maintains exact 360-frame window (%.3f s .. %.3f s)",
        session.frameAt(0).timeSec, session.frameAt(359).timeSec);

  // Slow-motion playback stepping at 0.25x: 0.25 s real time = 0.0625 s timeline ≈ 3.75 frames
  session.goToStart(&rig);
  session.setPlaybackSpeed(0.25);
  session.setPlaying(true);
  session.stepPlayback(0.25, &rig);
  CHECK(session.playhead() >= 3 && session.playhead() <= 4,
        "0.25x slow-mo playback stepped from frame 0 to frame %d in 250 ms real time", session.playhead());
}

void testGlbPassatInspector() {
  std::printf("\n6. Real Passat B5 GP GLB crash inspector scrubbing & X-Ray highlight\n");
  const std::string assetDir = "/home/user/Documents/driving-simulator.blend/docs/game_assets";
  const bool hasPassat = std::filesystem::exists(assetDir + "/passat3bg_lod0.glb");
  if (!hasPassat) {
    std::printf("  [SKIP] passat3bg_lod0.glb not present\n");
    return;
  }

  expvehicle::setEnabled(true);
  VehicleStream::setLodBias(0);
  VehicleStream::get().setLocalDir(assetDir);

  PlayerCar car;
  car.exterior.syncExperimental("passat3bg", ModelLod::Full, 0xf4f4f0);
  for (int i = 0; i < 6; i++) plat::native::pump();
  car.exterior.syncExperimental("passat3bg", ModelLod::Full, 0xf4f4f0);

  VehicleHealth health;
  VehicleDamageRig rig;
  rig.attachTo(&car, 4.70, 1.75, 1.46, 1520.0);

  CrashInspectorSession session;
  session.attachRig(&rig);
  session.setAutoFreezeEnabled(false);
  constexpr double kDt = 1.0 / 60.0;
  const double crashMs = 80.0 / 3.6;
  double simT = 0.0;

  for (int i = 0; i < 15; i++) {
    session.record(rig, health, Vector3(), Quaternion(), Vector3(0, 0, -crashMs), kDt, 0.0, simT);
    simT += kDt;
  }

  LocalImpact hit;
  hit.lx = 0.0;
  hit.ly = 0.52;
  hit.lz = -2.30;
  hit.nz = 1.0;
  hit.speed = crashMs;
  hit.impulse = 1520.0 * crashMs;
  hit.geometry = ImpactGeometry::FlatWall;
  health.applyImpact(hit, 4.70, 1.75, 1.46);
  rig.onImpact(hit, health, Vector3(), Quaternion(), Vector3(0, 0, -crashMs), 0xf4f4f0);

  for (int i = 0; i < 75; i++) {
    rig.step(health, Vector3(), Quaternion(), kDt, simT, [](double, double) { return 0.0; });
    rig.syncToHealth(health);
    CrashInspectorRecordInput in;
    in.rig = &rig;
    in.health = &health;
    in.carVel = Vector3(0, 0, -crashMs * std::max(0.0, 1.0 - i * 0.05));
    in.dtSec = kDt;
    in.impactG = i < 5 ? 110.0 : 0.0;
    in.explicitTimeSec = simT;
    session.record(in);
    simT += kDt;
  }

  session.enterInspectMode(&rig);
  session.selectComponent(CrashComponentId::Radiator);

  // Scrub back to frame 0 -> GLB meshes & nodes back to factory rest
  session.scrubToFrame(0);
  CHECK(rig.deformedMeshCount() > 0 && rig.totalVertexDisplacement() == 0.0,
        "Passat GLB tracks %zu deformable meshes and restores 0.0 vertex displacement at frame 0",
        rig.deformedMeshCount());

  // Scrub to end -> GLB deformed & radiator highlighted inside X-ray shell
  session.goToEnd();
  const CrashComponentAnalysis radEnd = session.analyzeCurrent(CrashComponentId::Radiator);
  CHECK(rig.totalVertexDisplacement() > 1.0 && radEnd.integrityPct < 45.0,
        "Passat GLB post-impact: totalDisp=%.1f m, Radiator %.0f%% %s",
        rig.totalVertexDisplacement(), radEnd.integrityPct, radEnd.statusLabel.c_str());

  // Verify Engine highlight matches real GLB engine / camshaft / crankshaft / TDI cover meshes
  session.selectComponent(CrashComponentId::Engine);
  const auto engMeshes = rig.highlightedMeshes();
  bool foundGlbEngine = false;
  for (const auto& m : engMeshes) {
    if (!m) continue;
    const std::string lo = m->name;
    if (lo.find("model_engine_cover_tdi") != std::string::npos || lo.find("model_coolant_g12") != std::string::npos ||
        lo.find("model_exhaust_cast_iron") != std::string::npos || lo.find("Camshaft") != std::string::npos ||
        lo.find("Crankshaft") != std::string::npos || lo.find("Engine_19TDI") != std::string::npos) {
      foundGlbEngine = true;
    }
  }
  CHECK(foundGlbEngine, "Engine focus highlights real GLB engine meshes (camshaft/crankshaft/TDI cover/coolant: %zu total)",
        engMeshes.size());

  // Verify bumpers/doors/roof/trunk highlights on GLB
  session.selectComponent(CrashComponentId::Hood);
  const size_t hoodCount = rig.highlightedMeshes().size();
  session.selectComponent(CrashComponentId::FrontBumper);
  const size_t fbCount = rig.highlightedMeshes().size();
  session.selectComponent(CrashComponentId::Roof);
  const size_t roofCount = rig.highlightedMeshes().size();
  session.selectComponent(CrashComponentId::Trunk);
  const size_t trunkCount = rig.highlightedMeshes().size();
  CHECK(hoodCount > 0 && fbCount > 0 && roofCount > 0 && trunkCount > 0,
        "GLB component focus matches hood=%zu, frontBumper=%zu, roof=%zu, trunk=%zu meshes",
        hoodCount, fbCount, roofCount, trunkCount);

  // Clean exit + repair
  session.exitInspectMode(&rig);
  health.repairAll();
  rig.repair();
  CHECK(!rig.inspectorActive() && rig.totalVertexDisplacement() == 0.0,
        "Passat GLB inspector exit & repair clean");
}

}  // namespace

int main() {
  std::printf("=== DriveSim 3.0.0 Crash Inspector Test Suite ===\n");
  testRecordingAndEventDetection();
  testScrubbingAndStateRestore();
  testInspector3DVisualModes();
  testCrashInspectorPanelUi();
  testRollingBufferAutoFreezeAndPlayback();
  testGlbPassatInspector();

  std::printf("\nSummary: %d passed, %d failed\n", gPass, gFail);
  return gFail == 0 ? 0 : 1;
}
