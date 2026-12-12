// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/onfoot.ts @ v1.7.7
/**
 * On foot, beside the vehicle: before the drive (with the start "beside the
 * vehicle") or after getting out – or without any vehicle, as a pedestrian
 * in the town (then nothing holds one near anything).
 *
 * DriveSim 3.0.0 SOTA Pedestrian Physics & Interaction:
 *  - True 2D physical velocity controller with smooth acceleration (~0.18 s),
 *    snappy deceleration (~0.14 s), 180-degree pivot inertia, analog mouse-wheel
 *    pace scaling (0.45..1.35), slow walk, sprint, and smooth crouch (1.62 -> 0.96 m).
 *  - Gravity (-18 m/s^2), jump (4.6 m/s) with coyote time (0.10 s) & jump
 *    buffering (0.12 s), low-obstacle vault (<= 0.95 m), and critically damped
 *    spring-smoothed kerb/stair step-up so eyeY never snaps in 1 frame.
 *  - True 2D capsule wall-normal estimation & tangential sliding along walls,
 *    45-degree corners, parked vehicles, posts and curbs without snagging.
 *  - Phase-locked head-bob, strafe roll (<= 1.2 deg), focus zoom blend,
 *    GTA/RDR2-style smooth body facing alignment, spring-arm camera solver,
 *    surface-aware footstep acoustics, and live KVG tram / city bus boarding helpers.
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "engine/engine.h"

namespace fs {

/** 'tyres' | 'front' | 'rear' | 'coupling' */
using CheckId = std::string;
extern const std::vector<CheckId> CHECK_ORDER;

/** One thing to look at: a point on the vehicle, and from how near it is seen. */
struct CheckSpot {
  CheckId id;
  double x = 0;
  double y = 0;
  double z = 0;
  /** where its ring lies on the ground: beside the vehicle, where one stands to look */
  double rx = 0;
  double rz = 0;
  double reach = 0;
  /** seconds it has been looked at; done once that was long enough */
  double seen = 0;
  bool done = false;
};

/** A part of the vehicle in the plan: its model origin, heading and outline. */
struct WalkUnit {
  double x = 0;
  double z = 0;
  double yaw = 0;
  /** metres ahead of the origin to the front, behind it to the rear, half the width */
  double front = 0;
  double rear = 0;
  double hw = 0;
  /** the axles: metres ahead (+) of or behind (−) the origin, and half the track over the tyres */
  std::vector<double> axles;
  double track = 0;
};

/** The vehicle as somebody on foot meets it. */
struct WalkVehicle {
  struct Point {
    double x = 0;
    double y = 0;
    double z = 0;
  };
  /** the vehicle itself and, if there is one, the trailer behind it */
  std::vector<WalkUnit> units;
  double y = 0;
  /** how far ahead of the origin of the first unit the driver's door is, and on which side (−1 left, the default; 1 right: a bus) */
  double door = 0;
  std::optional<double> doorSide;
  /** the coupling (world), with a trailer */
  std::optional<Point> hitch;
};

/** eye height standing (m) */
inline constexpr double EYE = 1.62;
/** eye height crouched (m) – ideal for inspecting tyres, brake pads, hitches & undercarriages */
inline constexpr double EYE_CROUCH = 0.96;
/** walking pace (m/s) */
inline constexpr double WALK = 1.45;
/** slow stroll pace (m/s) */
inline constexpr double WALK_SLOW = 0.85;
/** crouch walking pace (m/s) */
inline constexpr double WALK_CROUCH = 0.75;
/** running, unless the settings say otherwise (m/s: 12 km/h) */
inline constexpr double RUN = 3.3;
/** analog mouse-wheel pace scale bounds */
inline constexpr double PACE_MIN = 0.45;
inline constexpr double PACE_MAX = 1.35;
/** vertical physics constants */
inline constexpr double FOOT_GRAVITY = -18.0;
inline constexpr double FOOT_JUMP_VEL = 4.6;
inline constexpr double FOOT_COYOTE_S = 0.10;
inline constexpr double FOOT_JUMP_BUF_S = 0.12;
inline constexpr double FOOT_STEP_UP = 0.45;
inline constexpr double FOOT_VAULT_MAX = 0.95;
/** maximum first-person strafe roll (1.2 degrees in radians) */
inline constexpr double FOOT_MAX_ROLL_RAD = 1.2 * 3.14159265358979323846 / 180.0;
/** from this far away the vehicle is behind one (m): the world loads round the person, the hint says how far it is */
inline constexpr double TETHER = 60;

/** What there is to check on a vehicle: every tyre, the lights at the front and at the very back, the coupling. */
std::vector<CheckSpot> checkSpots(const WalkVehicle& v);

struct WalkMove {
  double fwd = 0;
  double turn = 0;
  bool run = false;
  /** a step to the right (+) or left, −1 … 1 (game/walkmodes: the classic way of walking) */
  std::optional<double> side;
  /** 3.0.0 SOTA pedestrian actions (populated from Input::Walk) */
  bool jump = false;
  bool crouch = false;
  bool slow = false;
  bool focusZoom = false;
  /** mouse-wheel pace delta (+ faster, − slower) */
  double paceDelta = 0;
};

struct WalkLook {
  double yaw = 0;
  double pitch = 0;
  /** moving sideways and forwards by dragging with two fingers (in "views": about four metres each) */
  double right = 0;
  double fwd = 0;
};

/** Surface class beneath the pedestrian's feet for surface-aware footstep synthesis. */
enum class FootSurface {
  Asphalt,
  Cobble,
  Grass,
  Gravel,
  Wet,
};

/** Procedural WebAudio synthesis parameters for one surface-aware footstep. */
struct FootstepAcoustic {
  FootSurface surface = FootSurface::Asphalt;
  double heelFreq = 185.0;
  double soleFreq = 1150.0;
  double soleQ = 2.0;
  double soleDur = 0.045;
  double gain = 1.0;
  double splashGain = 0.0;
};

/** Classify ground surface under the walker from World::surfaceAt zone/surf + weather wetness. */
FootSurface detectFootSurface(bool onSurface, int zone, int surf, double wetness);

/** Compute pitch, timbre, duration, and volume for a surface-aware footstep. */
FootstepAcoustic footstepAcoustic(FootSurface surface, double wetness, bool running, bool crouching, bool landed);

/** Result of a 3rd-person spring-arm camera collision sweep. */
struct SpringArmHit {
  double dist = 0;
  double x = 0;
  double y = 0;
  double z = 0;
  bool hit = false;
};

/**
 * Cast a spring-arm camera ray from pivot (ox, oy, oz) along unit direction (dx, dy, dz) up to `maxDist`,
 * stopping cleanly before any obstruction reported by `obstructed(x, y, z)` (with pull-in buffer).
 */
SpringArmHit solveSpringArm(double ox, double oy, double oz, double dx, double dy, double dz, double maxDist, double minDist,
                            const std::function<bool(double x, double y, double z)>& obstructed);

/** Live transit door proximity match for KVG trams and city buses. */
struct TransitDoorMatch {
  bool found = false;
  double dist = 1e9;
  int side = 1;
  double doorX = 0;
  double doorZ = 0;
};

/** Check whether a pedestrian at (wx, wz) is within `maxDist` (4.5 m) of doors of a stopped/slow tram car or bus (`|speed| < maxSpeed`). */
TransitDoorMatch matchTransitDoors(double wx, double wz, double vx, double vz, double vyaw, double length, double width, double speed,
                                   int doorSide, bool isBus, double maxDist = 4.5, double maxSpeed = 1.2);

/** World-space seated passenger camera pose inside a moving tram car or city bus cabin. */
struct CabinSeatPose {
  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
};

CabinSeatPose transitSeatPose(double vx, double vy, double vz, double vyaw, double length, bool isBus, double lookYaw = 0);

/** Safe platform / pavement alighting spot clear of tracks, obstacles, and carriageway where possible. */
struct AlightSpot {
  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
  bool valid = false;
};

AlightSpot findAlightSpot(double vx, double vy, double vz, double vyaw, double width, int preferredSide,
                          const std::function<double(double x, double z, double yRef)>& ground,
                          const std::function<bool(double x, double y, double z, double r)>& blocked,
                          const std::function<bool(double x, double z)>& isCarriageway = nullptr);

class OnFoot {
 public:
  struct Start {
    double x = 0;
    double y = 0;
    double z = 0;
    double yaw = 0;
  };
  struct Spot {
    double x = 0;
    double z = 0;
  };
  struct Progress {
    CheckId id;
    int done = 0;
    int of = 0;
  };
  struct Result {
    bool step = false;
    /** the spot checked in this step (null: none) */
    const CheckSpot* checked = nullptr;
    /** true on the frame the walker lands from a jump or drop */
    bool landed = false;
    /** true on the frame the walker launches a jump or vault */
    bool jumped = false;
  };

  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
  double pitch = -0.12;
  /** 3.0.0 SOTA physical velocity (m/s) */
  double vx = 0;
  double vy = 0;
  double vz = 0;
  /** 3.0.0 smooth body facing alignment (GTA/RDR2-style heading aligned to movement velocity) */
  double bodyYaw = 0;
  /** 3.0.0 smooth crouch eye height (1.62 m <-> 0.96 m) and spring-smoothed world eye Y */
  double eyeHeight = EYE;
  double eyeY = EYE;
  /** 3.0.0 analog pace scale (0.45..1.35) adjusted via mouse wheel */
  double paceScale = 1.0;
  /** 3.0.0 stance & airborne state */
  bool grounded = true;
  bool crouching = false;
  bool vaulting = false;
  /** 3.0.0 camera feel state: phase-locked head-bob, strafe roll (<= 1.2 deg), RMB focus zoom (0..1), landing dip */
  double bobPhase = 0;
  double bobAmp = 0;
  double strafeRoll = 0;
  double focusBlend = 0;
  double landingDip = 0;

  std::vector<CheckSpot> spots;
  /** too far from the vehicle a moment ago */
  bool tooFar = false;
  /** how fast running is (m/s) – the settings say */
  double runSpeed = RUN;
  /** the speed of the last step (m/s), and whether it was run */
  double speed = 0;
  bool running = false;
  /** metres walked in all (for the gait of the figure) */
  double distance = 0;

  /**
   * Beside the driver's door of `vehicle`, looking along it – or, without a
   * vehicle, at `start`.
   */
  explicit OnFoot(std::optional<WalkVehicle> vehicle, std::optional<Start> start = std::nullopt);

  /** Where one stands to get in: beside the driver's door (where one stands, without a vehicle). */
  Spot doorSpot() const;
  /** Close enough to the door to open it. */
  bool atDoor() const;
  /** How many of each kind of thing there is to check, and how many are done. */
  std::vector<Progress> progress() const;
  bool allChecked() const;
  /** The kinds of things not checked yet. */
  std::vector<CheckId> missing() const;
  /** Snap eye height & zero velocities after an external teleport or alight. */
  void resetKinematics();

  /**
   * One step.  `ground(x, z, yRef)`: the height to stand on there,
   * `blocked(x, y, z, r)`: whether something stands there (a wall, a post).
   * Returns what changed: a step was taken (for its sound), something was
   * checked, or a jump/landing occurred.
   */
  Result update(double dt, const WalkMove& move, const WalkLook& look, const std::function<double(double x, double z, double yRef)>& ground,
                const std::function<bool(double x, double y, double z, double r)>& blocked);

 private:
  std::optional<WalkVehicle> vehicle;
  double walked = 0;
  double coyoteT = FOOT_COYOTE_S;
  double jumpBufT = 0;
  bool prevJump = false;
  double stepSmoothOffset = 0;
  double stepSmoothVel = 0;
  double lastGroundY = 0;
  bool eyeYInit = false;
  // Low-obstacle vault arc state
  double vaultT = 0;
  double vaultDur = 0.28;
  double vaultX0 = 0, vaultY0 = 0, vaultZ0 = 0;
  double vaultX1 = 0, vaultY1 = 0, vaultZ1 = 0;
};

/** The rings on the ground that show what there is to look at: amber until it is checked, then green. */
class CheckMarkers {
 public:
  const std::shared_ptr<Group> group = make<Group>();

  CheckMarkers();
  /** Lay the rings for these spots; `ground(x, z)` is the height there. */
  void show(const std::vector<CheckSpot>& spots, const std::function<double(double x, double z)>& ground);
  void update(const std::vector<CheckSpot>& spots);
  void hide();

 private:
  MaterialPtr open;
  MaterialPtr done;
  GeometryPtr ring;
  std::vector<std::shared_ptr<Mesh>> meshes;
};

}  // namespace fs
