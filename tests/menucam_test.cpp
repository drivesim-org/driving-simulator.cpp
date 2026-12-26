// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.1.9: Unit tests for `SmartMenuCam` — verifies obstacle-aware main-menu showcase camera:
 *   1. Open space allows continuous 360-degree orbit with full visibility.
 *   2. Baunatal ZOB-style tram surrounded by a station building, canopy wall, and trees on two sides
 *      selects a bounded scenic arc and NEVER clips into buildings/trees or loses sight of the tram.
 *   3. Tightly enclosed street canyon stays collision-free and unobstructed.
 */
#include "engine/menucam.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <numbers>

using namespace fs;

namespace {

MenuCamObstacles::BuildingPrism rectBuilding(double x0, double z0, double x1, double z1, double baseY, double topY) {
  MenuCamObstacles::BuildingPrism b;
  b.ring = {x0, z0, x1, z0, x1, z1, x0, z1};
  b.minX = x0;
  b.minZ = z0;
  b.maxX = x1;
  b.maxZ = z1;
  b.baseY = baseY;
  b.topY = topY;
  return b;
}

}  // namespace

int main() {
  // 1. Wide-open plaza: full 360-degree continuous orbit
  {
    SmartMenuCam cam;
    MenuCamObstacles obs;
    obs.terrainY = [](double, double) { return 200.0; };
    MenuCamTarget tgt;
    tgt.center = Vector3(0.0, 201.8, 0.0);
    tgt.anchors = {Vector3(0.0, 201.8, -12.0), Vector3(0.0, 201.8, 0.0), Vector3(0.0, 201.8, 12.0)};
    tgt.yaw = 0.0;
    tgt.dist = 24.0;
    tgt.rise = 6.0;
    tgt.aimOffsetY = -2.0;
    tgt.fov = 46.0;

    cam.analyze(tgt, obs, 0.0);
    assert(cam.analyzed());
    assert(!cam.boundedArc());
    assert(cam.clearSpanRad() > 6.0);
    const MenuCamPose p0 = cam.update(0.0, 0.016, tgt, obs);
    MenuCamPose p1 = p0;
    for (int step = 1; step <= 200; ++step) {
      p1 = cam.update(step * 0.1, 0.1, tgt, obs);
    }
    assert(p0.visibility > 0.95 && p1.visibility > 0.95);
    assert(p0.position.distanceTo(p1.position) > 8.0);
  }

  // 2. Baunatal ZOB-style tram parked next to a station building, canopy wall, and row of tall trees
  //    blocking West (-X) and South (+Z) sectors, while East (+X) and North (-Z) plaza is open.
  {
    SmartMenuCam cam;
    MenuCamObstacles obs;
    obs.terrainY = [](double, double) { return 210.0; };
    // Large station building directly west of the tram tracks (x in [-34..-10], z in [-24..+24], height 16 m)
    obs.buildings.push_back(rectBuilding(-34.0, -24.0, -10.0, 24.0, 210.0, 226.0));
    // South shopping block & bus canopy just behind the parked tram (x in [-14..+22], z in [+17..+34], height 13 m)
    obs.buildings.push_back(rectBuilding(-14.0, 17.0, 22.0, 34.0, 210.0, 223.0));
    // Row of tall trees along the south-west & north-west curb
    obs.trees.push_back(MenuCamObstacles::TreeVol{-8.0, 210.0, -14.0, 224.0, 4.5});
    obs.trees.push_back(MenuCamObstacles::TreeVol{-8.0, 210.0, 4.0, 223.0, 4.2});
    obs.trees.push_back(MenuCamObstacles::TreeVol{12.0, 210.0, 16.0, 224.0, 4.8});
    // Custom landmark shelter wall on south side
    obs.walls.push_back(MenuCamObstacles::WallSeg{-10.0, 16.0, 16.0, 16.0, 210.0, 216.0});

    MenuCamTarget tgt;
    tgt.center = Vector3(0.0, 211.8, 0.0);
    // Full 30 m DUEWAG NGT 6C tram anchors (front, center, rear)
    tgt.anchors = {Vector3(0.0, 211.8, -14.0), Vector3(0.0, 211.8, 0.0), Vector3(0.0, 211.8, 14.0)};
    tgt.yaw = 0.0;
    tgt.dist = 24.0;
    tgt.rise = 5.5;
    tgt.aimOffsetY = -2.2;
    tgt.fov = 46.0;

    cam.analyze(tgt, obs, 0.0);
    assert(cam.analyzed());
    assert(cam.boundedArc());
    assert(cam.clearSpanRad() >= 0.7 && cam.clearSpanRad() < 5.2);

    // Simulate 90 seconds of smooth menu sweeping and verify camera NEVER enters any obstacle
    // and keeps clear sightline to the tram throughout!
    double minXSeen = 1e9, maxXSeen = -1e9;
    for (int step = 0; step < 360; ++step) {
      const double t = step * 0.25;
      const MenuCamPose p = cam.update(t, 0.25, tgt, obs);
      assert(!SmartMenuCam::pointBlocked(p.position.x, p.position.y, p.position.z, obs, 0.7));
      const double visCenter = SmartMenuCam::sightlineScore(p.position, tgt.center, obs);
      assert(visCenter >= 0.65);
      minXSeen = std::min(minXSeen, p.position.x);
      maxXSeen = std::max(maxXSeen, p.position.x);
    }
    // Camera stayed on the open plaza side (+X / -Z) and actively glided along the scenic arc!
    assert(maxXSeen > 8.0);
    assert(maxXSeen - minXSeen > 2.5);
  }

  // 3. Narrow street canyon (buildings close on both left and right sides)
  {
    SmartMenuCam cam;
    MenuCamObstacles obs;
    obs.terrainY = [](double, double) { return 100.0; };
    obs.buildings.push_back(rectBuilding(-18.0, -30.0, -6.5, 30.0, 100.0, 118.0));
    obs.buildings.push_back(rectBuilding(6.5, -30.0, 18.0, 30.0, 100.0, 118.0));

    MenuCamTarget tgt;
    tgt.center = Vector3(0.0, 101.2, 0.0);
    tgt.anchors = {Vector3(0.0, 101.2, -3.0), Vector3(0.0, 101.2, 0.0), Vector3(0.0, 101.2, 3.0)};
    tgt.yaw = 0.0;
    tgt.dist = 10.0;
    tgt.rise = 2.6;
    tgt.fov = 48.0;

    cam.analyze(tgt, obs, 0.0);
    assert(cam.boundedArc());
    for (int step = 0; step < 120; ++step) {
      const MenuCamPose p = cam.update(step * 0.25, 0.25, tgt, obs);
      assert(!SmartMenuCam::pointBlocked(p.position.x, p.position.y, p.position.z, obs, 0.7));
      assert(SmartMenuCam::sightlineScore(p.position, tgt.center, obs) >= 0.7);
    }
  }

  // 4. Long tram whose rear end sits under a ZOB canopy/overhang (one endpoint occluded from all angles):
  //    SmartMenuCam must STILL find the wide open-plaza arc instead of stalling in a tiny fallback arc.
  {
    SmartMenuCam cam;
    MenuCamObstacles obs;
    obs.terrainY = [](double, double) { return 210.0; };
    obs.buildings.push_back(rectBuilding(-34.0, -24.0, -10.0, 24.0, 210.0, 226.0));
    obs.buildings.push_back(rectBuilding(-14.0, 12.0, 22.0, 34.0, 210.0, 223.0));  // encloses rear anchor z=+14

    MenuCamTarget tgt;
    tgt.center = Vector3(0.0, 211.8, 0.0);
    tgt.anchors = {Vector3(0.0, 211.8, -14.0), Vector3(0.0, 211.8, 0.0), Vector3(0.0, 211.8, 14.0)};
    tgt.yaw = 0.0;
    tgt.dist = 24.0;
    tgt.rise = 5.5;
    tgt.fov = 46.0;

    cam.analyze(tgt, obs, 0.0);
    assert(cam.boundedArc());
    assert(cam.clearSpanRad() >= 1.0);
    for (int step = 0; step < 120; ++step) {
      const MenuCamPose p = cam.update(step * 0.25, 0.25, tgt, obs);
      assert(!SmartMenuCam::pointBlocked(p.position.x, p.position.y, p.position.z, obs, 0.7));
      assert(SmartMenuCam::sightlineScore(p.position, tgt.center, obs) >= 0.8);
    }
  }

  std::printf("menucam_test: ok\n");
  return 0;
}
