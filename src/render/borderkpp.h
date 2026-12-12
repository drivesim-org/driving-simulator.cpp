// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Photorealistic 3D animated renderer for International Border Checkpoints (KPP).
 *
 * Streams modular 3D border-crossing architecture strictly within 650 m of the
 * active camera (zero scene-graph and FPS cost elsewhere on the map):
 *   - Grounded weathered-asphalt & concrete customs plaza apron with foundation
 *     plinth, transverse acoustic rumble strips, painted STOP bars & lane guides,
 *     and concrete Jersey lane-funnel dividers with reflective bollards.
 *   - Full-span Approach & Exit Highway Overhead Gantries with steel space-frame
 *     trusses, national speed-limit & lane-assignment plates (DE / PL / BY / RU),
 *     and flashing amber approach warning beacons.
 *   - Sweeping steel & concrete 4-lane border canopy with illuminated soffit LED
 *     strips and crisp procedural Canvas2D overhead signage (ZOLL / GRANICA / CUSTOMS).
 *   - Glazed inspection booths on raised concrete islands with interior desks,
 *     glowing dual SIS-II passport monitors, staffed border officers, yellow-black
 *     crash attenuators, and flashing amber/red roof beacons.
 *   - Overhead hooded LED lane matrix displays switching live between Green arrow
 *     and Red X, plus booth-side Red/Green barrier traffic lamps.
 *   - Physically pivoting red-white striped Schlagbaum barrier arms with
 *     counterweights, anti-crawl aluminum skirts, and boom warning LEDs
 *     (pivot->rotation.z driven smoothly by lane.barrierAngle every frame).
 *   - Side two-storey Customs Control Building / Passport Terminal with illuminated
 *     office windows + opposite Secondary Inspection Bay & guard annex.
 *   - Integrated Lane 3 Heavy Truck Weighbridge (LKW-Waage) steel deck & glowing
 *     roadside digital LED axle-load display tower.
 *   - Perimeter chain-link security fence with barbed-wire Y-arms & 6 tall (14.5 m)
 *     apron floodlight masts with glowing luminaires and soft light-cone halos.
 *   - Parked Border Patrol / Zoll / Straz Graniczna vehicle beside the control
 *     office with animated alternating blue roof beacons, national speed-limit
 *     welcome boards (live from countryRulesFor), and wind-animated national flags.
 */
#pragma once

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "sim/borderkpp.h"

namespace fs {

class BorderKppRenderer {
 public:
  /** Root scene-graph group added once to App::scene. */
  const std::shared_ptr<Group> group = make<Group>();

  BorderKppRenderer();
  ~BorderKppRenderer();

  /**
   * Stream checkpoints within 650 m of (camX, camZ), drop distant sites, and
   * animate pivoting barrier arms, overhead Green/Red matrix signs, roof
   * alarm beacons, gantry/patrol beacons, and waving flags.
   *
   * `groundY` samples the terrain/road height at world (x, z); if omitted or NaN,
   * checkpoint.y is used directly.
   */
  void update(const BorderKppSystem& sys, double camX, double camZ, double time,
              const std::function<double(double, double)>& groundY = nullptr);

  /** Number of currently instantiated 3D KPP sites within streaming radius. */
  size_t activeSiteCount() const { return sites_.size(); }

  /** Check whether a checkpoint id is currently streamed into the 3D scene. */
  bool isSiteActive(const std::string& id) const { return sites_.count(id) > 0; }

  /** Read the current local rotation.z (radians) of a streamed barrier pivot (for verification/tests). */
  double barrierPivotRad(const std::string& id, int laneIndex) const;

  /** Read whether a streamed lane's overhead matrix is currently showing Green (true) or Red X (false). */
  bool laneMatrixGreen(const std::string& id, int laneIndex) const;

  /** Dispose all active sites immediately. */
  void clear();

 private:
  struct LaneVisual {
    /** Pivoting barrier arm root: rotation.z = barrierAngle * DEG2RAD. */
    std::shared_ptr<Object3D> barrierPivot;
    /** Overhead hooded LED matrix face switching live between Green arrow and Red X. */
    std::shared_ptr<Mesh> matrixFace;
    /** Booth-side barrier signal red & green lamps. */
    std::shared_ptr<Mesh> boothLampRed;
    std::shared_ptr<Mesh> boothLampGreen;
    /** Roof beacon on the island booth flanking this lane. */
    std::shared_ptr<Mesh> roofBeacon;
    /** Warning LEDs mounted along the barrier boom. */
    std::vector<std::shared_ptr<Mesh>> boomLamps;
    bool showingGreen = true;
  };

  struct WavingFlag {
    GeometryPtr geo;
    std::vector<float> basePos;
    double phase = 0.0;
    double width = 2.4;
  };

  struct Site {
    std::string id;
    std::string anchorSig;
    double anchorX = 0.0;
    double anchorZ = 0.0;
    double anchorYaw = 0.0;
    std::shared_ptr<Group> root;
    std::array<LaneVisual, KppLayout::LANE_COUNT> lanes{};
    std::vector<WavingFlag> flags;
    /** Approach gantry flashing amber warning beacons. */
    std::vector<std::shared_ptr<Mesh>> gantryBeacons;
    /** Parked Border Patrol / Zoll vehicle left & right flashing blue roof beacons. */
    std::shared_ptr<Mesh> patrolBlueL;
    std::shared_ptr<Mesh> patrolBlueR;
  };

  std::map<std::string, Site> sites_;

  // Shared materials and procedural textures built once and reused across sites.
  MaterialPtr matAsphaltApron_;
  MaterialPtr matConcrete_;
  MaterialPtr matConcreteDark_;
  MaterialPtr matPaintWhite_;
  MaterialPtr matPaintYellow_;
  MaterialPtr matRumbleRed_;
  MaterialPtr matSteelDark_;
  MaterialPtr matSteelGalv_;
  MaterialPtr matSteelSilver_;
  MaterialPtr matCanopySoffit_;
  MaterialPtr matCanopyNavy_;
  MaterialPtr matCanopyLight_;
  MaterialPtr matBoothWall_;
  MaterialPtr matBoothTrim_;
  MaterialPtr matBoothGlass_;
  MaterialPtr matDeskWood_;
  MaterialPtr matMonitorGlow_;
  MaterialPtr matOfficerNavy_;
  MaterialPtr matOfficerSkin_;
  MaterialPtr matOfficerHiVis_;
  MaterialPtr matDriveYellow_;
  MaterialPtr matBoomStripe_;
  MaterialPtr matBoomSkirt_;
  MaterialPtr matChevron_;
  MaterialPtr matHousingBlack_;
  MaterialPtr matGoldFinial_;
  MaterialPtr matTerminalWall_;
  MaterialPtr matTerminalWindow_;
  MaterialPtr matWeighDeck_;
  MaterialPtr matWeighLed_;
  MaterialPtr matFenceMesh_;
  MaterialPtr matFloodLens_;
  MaterialPtr matFloodHalo_;
  MaterialPtr matPatrolBody_;
  MaterialPtr matPatrolStripe_;
  MaterialPtr matPatrolGlass_;
  MaterialPtr matTyreBlack_;
  MaterialPtr matBlueOn_;
  MaterialPtr matBlueOff_;

  MaterialPtr matMatrixGreen_;
  MaterialPtr matMatrixRed_;
  MaterialPtr matLampRedOn_;
  MaterialPtr matLampRedOff_;
  MaterialPtr matLampGreenOn_;
  MaterialPtr matLampGreenOff_;
  MaterialPtr matBeaconOff_;
  MaterialPtr matBeaconAmber_;
  MaterialPtr matBeaconRed_;

  std::array<MaterialPtr, 4> matLaneRole_{};
  std::map<std::string, MaterialPtr> flagMaterials_;

  void ensureSharedMaterials();
  MaterialPtr flagMaterialFor(const std::string& iso);
  MaterialPtr makeCanopyBannerMat(const BorderCheckpoint& cp, bool exitSide);
  MaterialPtr makeApproachGantryMat(const BorderCheckpoint& cp);
  MaterialPtr makeExitGantryMat(const BorderCheckpoint& cp);
  MaterialPtr makeTerminalSignMat(const BorderCheckpoint& cp);
  MaterialPtr makeWelcomeBoardMat(const BorderCheckpoint& cp);
  void buildApproachAndExitGantries(Group& g, Site& site, const BorderCheckpoint& cp);
  void buildCustomsTerminalAndAnnex(Group& g, const BorderCheckpoint& cp);
  void buildWeighbridge(Group& g);
  void buildFenceAndFloodlights(Group& g);
  void buildBorderPatrolVehicle(Group& g, Site& site, const BorderCheckpoint& cp);
  Site buildSite(const BorderCheckpoint& cp, double groundHeight);
  void animateSite(Site& site, const BorderCheckpoint& cp, double time);
  void dropSite(Site& site);
};

}  // namespace fs
