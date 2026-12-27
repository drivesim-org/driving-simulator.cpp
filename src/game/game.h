// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Game orchestration: loading, menus, the main loop, cameras, lessons.
 *
 * Origin: src/game/game.ts @ v1.7.7
 *
 * The class is one, its methods lie in several files:
 *   game.cpp        the constructor, boot, the settings, the menu
 *   game_drive.cpp  begin … stepDrive, the spots
 *   game_frame.cpp  frame, updateVisuals, updateCamera, the lesson
 *   game_map.cpp    the map: addresses, teleporting, the ways of the whole map      (hub-b)
 *   game_trips.cpp  drives to places, tours, the autopilot, the flying camera       (hub-b)
 *
 * What 2.0.0 leaves for later (docs/STATUS.md) has no field here: where the original's
 * code would use it stands `// (later: <name> – game.ts:<line>)`.
 */
#pragma once

#include <array>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/geom.h"
#include "audio/soundscape300.h"  // (3.0.0: enhanced procedural W8/crane/crash/off-road/traffic audio)
#include "core/task.h"
#include "engine/engine.h"
#include "game/app.h"
#include "game/busline.h"
#include "game/ce.h"
#include "geo/gpstracker.h"
#include "game/lessonplaces.h"
#include "engine/menucam.h"
#include "game/openplay.h"
#include "game/replay.h"
#include "game/routeplanner.h"
#include "game/showdrive.h"
#include "game/spectate.h"
#include "game/serviceworld.h"
#include "game/settings.h"
#include "physics/vehicle/health.h"  // (3.0.0 Pillar 7: wear, health, thermal & crash damage)
#include "game/crashtest.h"      // (3.0.0 Pillar 7: Crash-Test mode)
#include "render/damage.h"       // (3.0.0 Pillar 7: internals & soft-body destruction)
#include "render/destructibles.h"  // (3.2.0 / PE 0.3.0: unified 3D destructible roadside infrastructure)
#include "render/tuningkit.h"    // (3.0.0 Pillar 10: 3D visual vehicle tuning kit)
#include "sim/vehicle/tuning.h"  // (3.0.0 Pillar 10: W8 swap, aero, widebody, coilovers)
#include "physics/offroad.h"         // (3.0.0 Pillar 8: Mud/SnowRunner off-road simulation)
#include "render/offroad.h"      // (3.0.0 Pillar 8: deformable rut terrain, water & winch visuals)
#include "sim/racing.h"          // (3.0.0 Pillar 9: Nürburgring racing, AI bots & drift scoring)
#include "render/racetrack.h"    // (3.0.0 Pillar 9: 3D Nürburgring circuit, gantry & smoke)
#include "water/sierra_water_targets.h"  // (3.0.0 WP3B: planar water reflection target)
#include "water/sierra_water_gpu.h"      // (3.0.0: 100% GPU Stockham FFT + PDE wake/foam + rain)
#include "game/wading.h"
#include "game/walkmodes.h"
#include "game/vehicles.h"
#include "platform/dom.h"
#include "render/bike.h"
#include "render/cyclist.h"
#include "render/car.h"
#include "render/fleet.h"
#include "render/navscreen.h"
#include "render/walker.h"
#include "render/tiles.h"
#include "sim/rail.h"
#include "sim/tramdrive.h"
#include "sim/playerstate.h"
#include "physics/vehicle/types.h"
#include "ui/bigmap.h"
#include "ui/carousel.h"
#include "ui/hudmirror.h"
#include "ui/mirrorzoom.h"
#include "ui/plateeditor.h"
#include "ui/plateclick.h"
#include "ui/queuelabels.h"
#include "ui/signaltimers.h"
#include "ui/mapreport.h"
#include "ui/reality.h"  // 2.4 (lane r)
#include "world/partcache.h"  // 2.4 (lane p)
#include "world/backbone.h"
#include "world/lanes.h"
#include "world/osmpaths.h"
#include "world/regions.h"
#include "world/routegraph.h"
#include "world/tilefmt.h"
#include "world/types.h"
#include "world/world.h"

namespace fs::net {
class Online;
struct Snapshot;
}  // namespace fs::net

namespace fs {

// ---- the layers below, by the original's names (each .cpp includes what it uses) ----
class AddressIndex;
/** (game/address.h) */
using AddressHit = StartAddress;
class ArcadeDrive;
class AutoDriver;
class SemiAutopilot;
class SemiAutoGuide;
class CraneModel;
class CraneWork;
class DrivetrainView;
class ForkliftWork;
class DrillRun;
struct LessonYard;  // (2.5, G1)
class BeamPlay;
class DrillScene;
class ForkliftModel;
/** (sim/crane.h: 'tower' | 'mobile' | 'loader') */
using CraneType = std::string;
class DrivenPath;
class Emergencies;
class FarTerrain;
class FaultLog;
class FlyCam;
class GrassRenderer;
class HealthPanel;
struct HealthTelemetry;
class LandmarkRenderer;
class GameAudio;
struct LessonDef;
struct MapFollowers;
class Navigator;
class Outdoors;
class NetIndex;
class RouteOverlay;
struct RailEditState;  // (2.4, lane t)
struct OpenablesState;
struct PlacedPedState;  // (2.6 lane g)
struct PlacedVehState;  // (3.0.0 Pillar 2)
class ParkedCarRenderer;
class PedLightRenderer;
struct PedPole;
class PropRenderer;
class SkidMarks;
class RouteWatch;
class RuleMonitor;
class SceneryCollider;
class SignalRenderer;
class WorldLayer;
class SignalSystem;
class SignRenderer;
class Sirens;
class Traffic;
class BusLines;
class BusSchedule;
class RailActors;
class Stops;
class TransitSource;
struct BusStopOnLane;
struct HudState;
struct ReplayState;
struct Timetable;
class NvvLiveFeed;
class TerrainSource;
class WildView;
class Wildlife;
class TrafficRenderer;
class PlayerTruck;
class SpawnCars;
struct Parked;
class YardScene;
class ExtraSigns;
class TimedRules;
class RoadEvents;
struct RoadEventInfo;
class TapPicker;
class PeopleRenderer;
class CyclistModel;
class CarExterior;
class RoadworksRenderer;
class LevelCrossings;
class LevelCrossingRenderer;
class BorderKppSystem;
class BorderKppRenderer;
class TransitScene;
class YardTask;
class Trailer;
class Vehicle;
class WindscreenView;
class WorldGround;
class TheoryMode;
// (src/ui and src/input)
class BigMap;
class CrashInspectorPanel;
class CrashInspectorSession;
class DebugDraw;
class DevToolsPanel;
class Hud;
class Input;
class ScreenTap;
class TiltSteer;
class TouchStick;
class WorldTap;
// (2.2: the world editor – game_editor.cpp)
namespace patch {
class PatchSet;
class PatchStore;
class AreaRules;
}  // namespace patch
namespace ed {
class Editor;
class Shell;
class PatchesPanel;
class ProgrammePanel;
class AreasPanel;
class NotesPanel;
struct ShellHost;  // (2.6 lane c)
}  // namespace ed
// --- 2.6 lane c: game/movie.h, game/lineride.h ---
struct MovieJob;
struct LineRideRequest;
// --- end 2.6 lane c ---
struct ResultSummary;
struct ArcadeHost;
struct RoadSource;
struct TourPreview;
// (the aeroplane: src/sim/flight.h, autopilot.h, airfield.h; src/render/plane.h, airfield.h; ui/hud.h)
class Aircraft;
class AirfieldGround;
class AirfieldRenderer;
struct AirJson;
class FlightAssist;
class FlightAutopilot;
struct FlightControls;
class Ground;
class PlaneModel;
struct PlaneVisualState;
struct RunwayChoice;
struct TramStopChoice;
struct AutopilotState;
/** What the aeroplane's autopilot is doing, in a few words a pilot would use (a text key) – game_plane.cpp. */
std::string apPhaseKey(const AutopilotState& st);
/** The text key of a thing to check round the vehicle (game.ts CHECK_TEXT) – game_foot.cpp. */
const std::string& checkTextKey(const CheckId& id);

/** 'loading' | 'menu' | 'intro' | 'placing' | 'drive' | 'pause' | 'reality' | 'map' | 'result' | 'replay' | 'theory' */
using State = std::string;
/** the driver's seat, behind the car, a camera that is moved about freely – and a fixed one for pictures (?cam=): 'cockpit' | 'chase' | 'free' | 'dev' */
using CameraMode = std::string;

inline constexpr double PHYS_DT = 1.0 / 240;

// (Which model a vehicle is drawn with: render/fleet.h VehicleModel is what all of them have in common.)

/** The motorcycle of each class has its own build (render/bike.ts): moped, 125, 35 kW, the big one. */
BikeVariant bikeVariant(const std::string& kind);

/** Which model a vehicle is drawn with: its kind of model – for a motorcycle, the build of its class. */
std::string modelKey(const VehicleDef& def);

/** `new URLSearchParams(location.search)`: what the address of the page asks for. */
class URLSearchParams {
 public:
  URLSearchParams() = default;
  /** "?start=free&lang=de" (with or without the question mark) */
  explicit URLSearchParams(const std::string& search);
  /** the first value of a name – null: not given */
  std::optional<std::string> get(const std::string& name) const;
  bool has(const std::string& name) const;

 private:
  std::vector<std::pair<std::string, std::string>> list_;
};

class Game {
 public:
  /** a place and a direction on the ground */
  struct Spot {
    double x = 0;
    double y = 0;
    double z = 0;
    double yaw = 0;
  };
  struct Place {
    double x = 0;
    double z = 0;
    double yaw = 0;
  };

  App app;
  const dom::El ui;
  Settings settings = loadSettings();
  std::unique_ptr<LaneGraph> lanes;
  std::unique_ptr<SignalSystem> signals;
  std::unique_ptr<Traffic> traffic;
  std::unique_ptr<RuleMonitor> rules;
  std::unique_ptr<Navigator> nav;
  std::unique_ptr<Hud> hud;
  std::unique_ptr<Input> input;
  std::unique_ptr<Vehicle> vehicle;
  /** the tiles as the ground sees them (sim/ground.h: TerrainSource) */
  std::unique_ptr<TerrainSource> terrain;
  std::unique_ptr<WorldGround> ground;
  /** who follows the road network as it comes in pieces (sim/follow.h) */
  std::unique_ptr<MapFollowers> followers;
  const std::unique_ptr<PropRenderer> props;
  // (grass: below, '--- weather, seasons, the windscreen ---' – game.ts:290)
  std::unique_ptr<SignRenderer> signs;
  PlayerCar car;
  const std::unique_ptr<TrafficRenderer> actors;
  /** the truck of the class-CE lessons with its trailer (built when it is first driven; owned by `vehicleModels`) */
  PlayerTruck* truck = nullptr;
  /** the trailer behind the vehicle (null: none) */
  std::unique_ptr<Trailer> trailer;
  /** the vehicle driven now (by its licence class), and the models of the vehicles made so far */
  const VehicleDef* def = &VEHICLES.at("car");
  /**
   * the models of the vehicles driven so far, by modelKey (each motorcycle class has its own build) – the car's
   * from the start (without it, the first drive of class B made a motorcycle for the car: the model of a kind
   * not yet in here is made when it is first driven)
   */
  std::map<std::string, VehicleModel*> models{{"car", &car}};
  // (later: crane, forklift, carTrailer – game.ts:306)
  /** the car's centre display, for the HUD to draw the map on */
  std::unique_ptr<VehicleScreen> carScreen;
  /** what the vehicle's lamps showed in the last picture (for the trailer's) */
  const CarVisualState* lastVisual = nullptr;
  /** the truck with the trailer of the class CE (its yard tasks, the coupling) */
  bool isTruck() const { return def->model == "truck" || def->model == "semi"; }
  // (later: yardScene, task, tasksLeft, taskCount, taskFailed, taskSub, drill, drillScene, drillPos, laidTry – game.ts:320)
  /** where the drive in traffic begins once the tasks on the yard are done */
  std::optional<SpawnJson> roadSpawn;
  /**
   * A drive to places the player chose, or along a tour that was planned.
   * `active`: a demonstration drive – the car drives by itself, by the rules,
   * to watch how the way is driven; otherwise the player drives and is shown
   * the way.
   */
  struct Demo {
    std::vector<SpawnJson> stops;
    int index = 0;
    std::unique_ptr<AutoDriver> driver;
    bool active = false;
    double look = 0;
    std::string remark;
    double takeT = 0;
    /** the player has taken the wheel for a moment (the assisted autopilot): it drives on when let go, after `freeT` s without a hand on it */
    bool held = false;
    double freeT = 0;
    double lost = 0;
    /** when a way may be looked for again (after a search that found none) */
    double searchAt = 0;
    double stuck = 0;
    /** how often it was put on (the last minute), and when last */
    int rescues = 0;
    double rescuedAt = 0;
    /** whether the autopilot already turned round into the opposite lane on a dead-end street for the current stop */
    bool autoTurned = false;
    /** a tour: the ways to drive (world/routegraph.ts), the way they begin behind, and what it comes to */
    struct Tour {
      std::vector<int> ways;
      int from = 0;
      double metres = 0;
      double fresh = 0;
      int uniqueStreets = 0;
      double odo = 0;
      bool set = false;
      std::vector<float> line;
    };
    std::optional<Tour> tour;
    Demo();
    ~Demo();
    Demo(Demo&&) noexcept;
    Demo& operator=(Demo&&) noexcept;
  };
  std::unique_ptr<Demo> demo;
  /** 2.7.0 / 2.7.2: semi-autopilot driver assist + 3D in-world trajectory guide (separate from full autopilot) */
  std::unique_ptr<SemiAutopilot> semiAuto;
  std::unique_ptr<SemiAutoGuide> semiAutoGuide;
  std::string semiAutoBadgeText;
  bool semiAutoAssisting = false;
  /** 2.7.0: live 3D engine & gearbox cutaway PiP window (active when experimentalModels is on) */
  std::unique_ptr<DrivetrainView> drivetrainView;
  std::string drivetrainBadgeText;
  int drivetrainW = 0;
  int drivetrainH = 0;
  /** the road network as the route planner sees it, of a map in one piece (made when a way is first planned) */
  std::optional<RouteGraph> routeGraph;
  /**
   * The roads of the whole map – of a map whose road network comes in pieces
   * around the car: for routes and tours beyond what is loaded, for the big
   * map, for places far away.  Read in the background once the game runs.
   */
  std::unique_ptr<NetIndex> netIndex;
  /** Phase 2 Seamless All-Germany: Tier-1 nationwide highway backbone + zero-allocation A* router. */
  std::shared_ptr<const BackboneGraph> backbone;
  BackboneRouter backboneRouter;
  bool backboneAsked = false;
  std::optional<SeamlessRoute> seamlessRoute;
  bool signalsDirty = false;
  double signalsBuilt = 0;
  /** the street of the address the car is being put at (to find the right road once the roads there are loaded) */
  std::string spawnStreet;
  double tourSeed = 1;
  /** open the map for planning such a drive as soon as the car stands (start "demo" of the menu) */
  bool planDemo = false;
  /** a set route being driven (game/routepresets.ts): is it kept?  And one to start once the drive is placed (from the menu). */
  std::unique_ptr<RouteWatch> routeWatch;
  std::string presetPending;
  /** a lesson in a real place (game/lessonplaces.ts): what to look for once the roads round the start are there – and the destination found with it */
  std::optional<LessonStart> placeSearch;
  Edge* placeGoal = nullptr;
  // (later: lessonWatch – game.ts:383)
  /** the lesson's start panel was answered (ui/lessonstart.ts) */
  bool lessonChosen = false;
  bool camSnap = false;
  double demoHead = 0;
  // (later: rail, railActors, railOthers: trams and trains on the tracks around the player – game.ts:388)
  /** what stands in the way of the traffic beside the player's vehicle (its trailer; later: the trams' cars) */
  std::vector<PlayerState> railBoxes;
  std::unique_ptr<SignalRenderer> signalHeads;
  /** the timers over the traffic lights near by (ui/signaltimers.ts), the labels over the queues in the traffic (ui/queuelabels.ts) */
  std::unique_ptr<SignalTimers> signalTimers;
  std::unique_ptr<QueueLabels> queueLabels;
  // (later: extraSigns – game.ts:394)
  /** the pedestrian lights: their poles (with the buttons) and their heads */
  std::vector<PedPole> pedPoles;
  const std::unique_ptr<PedLightRenderer> pedHeads;
  // (later: passengerView – game.ts:403)
  /** the ground beyond the map's tiles: the hills on the horizon */
  const std::unique_ptr<FarTerrain> far;
  // (wading: below, '--- water, wading, fuel and services ---'; later: transit, roadEvents, roadworks, levelCrossings, crossingView – game.ts:407)
  // (later: the aeroplane: aircraft … flightControls – game.ts:416)
  // (later: lines, lineStopsDirty, linesFor – game.ts:437)
  const std::unique_ptr<SceneryCollider> collider;
  /** 3.2.0 (PE 0.3.0): Streamed destructible roadside signs, lamps, bollards, Ampels & trees. */
  std::unique_ptr<DestructibleWorldSystem> destructibles;
  // (outdoors, shelterOf: below, '--- weather, seasons, the windscreen ---'; later: explosion, wrecked – game.ts:443)
  const std::unique_ptr<GameAudio> audio;
  // (sirens: in the block of the cyclists, emergency vehicles and wildlife; services: in that of water, wading, fuel and services – game.ts:452)
  State state = "loading";
  CameraMode cameraMode = "cockpit";
  /** (2.2.2) cooldown after camera mode change to prevent autopilot disengaging on mode switch */
  double cameraModeChangeCooldown = 0;

  double last = 0;
  double time = 0;
  double acc = 0;
  int frames = 0;
  int fpsFrames = 0;
  double fpsSince = 0;
  int mirrorTurn = 0;
  /** looking into one of the vehicle's mirrors, large (ui/mirrorzoom.ts), and the inside mirror where the player put it (ui/hudmirror.ts) */
  std::unique_ptr<MirrorZoomPanel> mirrorZoom;
  std::unique_ptr<HudMirror> hudMirror;
  // (windscreen: below, '--- weather, seasons, the windscreen ---')
  /** a tap on the vehicle's screen: the big map or the corner map (ui/screentap.ts) */
  std::unique_ptr<ScreenTap> screenTap;
  std::optional<SpawnJson> spawn;
  const LessonDef* lesson = nullptr;
  /**
   * free drive: the car was spawned in gear (D1) with the handbrake off, held
   * still until the driver gives gas or the brake (settings: none – the spawn
   * is ready to go but does not creep off on its own).  Off for lessons/exams,
   * which start the full programme (handbrake on, released by the driver).
   */
  bool spawnHold = false;
  /** steering by tilting the phone (settings: tiltSteer, ui/tiltsteer.ts) – null while off */
  std::unique_ptr<TiltSteer> tilt;
  int targetIdx = 0;
  /** the road a lesson began on (its number in the map: the road itself may be dropped and loaded again on the way), or -1 */
  int homeEdge = -1;
  std::unordered_set<Edge*> visited;
  int basicsStep = 0;
  double startOdo = 0;
  double startTime = 0;
  double grindT = 0;
  double failT = -1;
  struct GoodSpot : Spot {
    double t = 0;
  };
  GoodSpot lastGood;
  std::string lastNavSpoken;
  double impact = 0;
  double rolledT = 0;
  SurfaceHit hit = newSurfaceHit();
  std::array<double, 3> mpos{0, 0, 0};
  std::array<double, 4> wheelY{0.316, 0.316, 0.316, 0.316};
  struct Free {
    Vector3 pos = Vector3(0, 3, 8);
    double yaw = 0;
    double pitch = -0.2;
    /** True 6-DOF camera override (used by the FPV drone film renderer for rolls, loops and inverted flight). */
    bool useQuaternion = false;
    Quaternion quat;
    /** Optional explicit shadow-focus point when the camera flies far from the player vehicle. */
    bool hasFocus = false;
    Vector3 focus;
  };
  Free free;
  bool freeRelative = true;
  /**
   * The free camera: where it is (from the car, in the directions of the map –
   * it travels along with the car, but does not turn with it) and where it looks.
   */
  struct Fc {
    Vector3 off;
    double yaw = 0;
    double pitch = -0.3;
    bool ready = false;
  };
  Fc fc;
  /** (v223/b) the free camera round `centre` – the vehicle's, or what is watched (issue #6 item 3) */
  void freeCamera(Camera& cam, const Vector3& centre, double yaw0, bool long_);
  std::unordered_set<std::string> keys;
  DriverInput driver;
  /** arcade driving (a setting): D and R by the pedals, held at a standstill, the engine always running (game/arcadedrive.ts) */
  const std::unique_ptr<ArcadeDrive> arcadeDrive;
  double autoDrive = 0;
  std::string tipText;
  // (beams, the headlights: in the block of the forklift and the drills at the end)
  // (wildView: in the block of the cyclists, emergency vehicles and wildlife at the end)
  /** every fault of this and of earlier sessions */
  const std::unique_ptr<FaultLog> faultLog;
  // --- 2.4 lane m: playing together (net/online.h) ---
  /** the server, when the player set one: accounts, progress, playing together (net/online.h) */
  std::unique_ptr<net::Online> online;
  void makeOnline();
  /** The own vehicle (or the player on foot) as the others of a session are to see it (false: nothing to send). */
  bool netSelf(net::Snapshot& out);
  // --- end lane m ---
  /** where the car has been, for the map */
  const std::unique_ptr<DrivenPath> path;
  std::unique_ptr<BigMap> bigMap;
  /** 2.0: the world behind the big map – every region (made when the map is first opened) */
  std::shared_ptr<WorldLayer> worldLayer;
  /** the roads the big map draws ways on (ui/pathdraw.h roadSource: made anew each time it asks) */
  std::unique_ptr<RoadSource> mapRoads;
  // (watcher: below, '--- replays and watching ---')
  /** what is to be done once the vehicle is placed */
  std::function<void()> afterPlace;
  // (later: airAgl – game.ts:535)
  /** what the map was opened from – closing it leads back there (from the main menu: a place tapped on it is where the drive will begin): 'drive' | 'pause' | 'menu' */
  std::string mapFrom = "drive";
  /** the car is being put somewhere else in the middle of a drive: distance and time go on */
  bool keepClock = false;
  bool hbWarned = false;
  std::string autoMap;
  // (later: autoTram – game.ts:542)
  std::vector<std::vector<double>> autoDemo;
  double autoTour = 0;
  bool autoSelf = false;
  int mapFrames = 0;
  Vector3 tmpV;
  Vector3 camTarget;
  Quaternion tmpQ;
  Matrix4 tmpM;
  Vector3 headV;
  // (figure: below, "on foot"; recorder, replay … replayCam: below, '--- replays and watching ---')
  std::unique_ptr<ResultSummary> lastResult;
  Vector3 eyeWorld;

  Game(const dom::El& canvas, const dom::El& ui);
  ~Game();
  Game(const Game&) = delete;
  Game& operator=(const Game&) = delete;

  Task<void> boot(URLSearchParams q);
  /**
   * the loop runs: `frame` asks for the next picture by itself (plat::requestAnimationFrame) –
   * a test clears it and calls `frame(now)` as it likes
   */
  bool looping = false;

  /** ?look=yaw,pitch: where the driver looks, for pictures */
  std::optional<std::array<double, 2>> debugLook;

  double devFov = 60;
  /**
   * For tools/dev/shot.mjs: a camera that stands still – `h` metres above the
   * ground at (x, z), or at the height `h` itself (`absolute`), looking
   * `heading`° (clockwise from north) and `pitch`° up.  The ground's height, or NaN where there is none yet.
   */
  double devView(double x, double h, double z, double heading, double pitch = 0, double fov = 60, bool absolute = false);

  /** 'touch' | 'keys' */
  std::string inputMode = "keys";
  /** (not valid(): not asked for yet) */
  Task<AddressIndex*> addressIndex;
  // ---- issue #4 item 10: at the map's edge, ask before driving into the region that lies next ----
  /** the index of the regions, read once (world/regions.h); null: not read yet (or offline) */
  Task<std::optional<RegionIndex>> edgeIndex;
  /** the region the loaded map belongs to (empty: the site's own map) */
  std::string edgeFromId;
  /** the next region was already offered for this drive (once per drive, not every frame) */
  bool edgeOffered = false;
  /** whether the prompt was shown while this drive lasts (edgeCheck in game_frame.cpp) */
  void edgeCheck();
  /** (the index itself, kept for as long as the game runs) */
  std::unique_ptr<AddressIndex> addresses;
  std::optional<std::unordered_set<int>> mainSet;
  bool netAsked = false;
  /** 2.0: failed reads of the whole map's network so far, when the next may be, and whether the game gave up on it */
  int netTries = 0;
  double netRetryAt = 0;
  bool netGaveUp = false;
  /** probable cause of the most recent failed route or tour search */
  RouteFailReason lastRouteFail = RouteFailReason::None;

  // ---- game_map.cpp, game_trips.cpp (hub-b) ----
  void wantNet();
  /** Lazily fetch and prepare backbone.bbn when running a seamless all-Germany macro-world. */
  void wantBackbone();
  /** Plan a short local or cross-region Tier-1 backbone route with HUD/minimap/GPS waypoints. */
  std::optional<SeamlessRoute> planSeamlessRoute(double startX, double startZ, double goalX, double goalZ, int startWay = -1);
  std::optional<std::vector<int>> waysToMotorway(const RouteGraph& g, Lane& lane, double x, double z);
  /** (null: every lane) */
  std::function<bool(const Lane& l)> usableLane();
  RouteGraph* routeGraphNow();
  std::optional<SpawnJson> roadSpot(double x, double z, const std::string& street, double maxDist);
  int edgeNear(double x, double z);
  std::vector<int> edgesNear(double x, double z, size_t limit = 8);
  /** null: the map has no addresses (ui/hud.h and ui/bigmap.h ask for it as this) */
  Task<AddressIndex*> loadAddresses();
  std::optional<SpawnJson> spawnAt(const AddressHit& hit);
  void teleportTo(const AddressHit& hit);
  void teleportSpot(const SpawnJson& spot);
  void openMap(bool closeUp = false);
  Lane* laneAt(double x, double z, double yaw);
  Task<std::optional<TourPreview>> planTour(double metres, std::optional<SpawnJson> end, std::function<void(double share)> progress = nullptr);
  /** `tour`: null – a drive to the stops */
  void startTrip(const std::vector<SpawnJson>& stops, bool self, const TourPreview* tour);
  void startPreset(const std::string& id);
  /** 'arrived' | 'taken' | 'lost' | 'ended' */
  void endDemo(const std::string& why, const std::string& detailKey = "");
  void updateDemo(double dt, PlayerState& p);
  void closeMap();
  bool autopilotDriving();
  void takeOverCar(int id);
  bool flyFree();
  void flyCamera(Camera& cam, double dt);
  bool flyHold();
  bool canTeleport();
  bool canDrive();
  void teleportHere(double x, double y, double z, double yaw);
  void driveHere(double x, double z);
  void turnAround();
  bool canTurnAround();
  struct TourWishes {
    std::function<bool(int way)> avoid = nullptr;
    std::function<double(int edge)> like = nullptr;
  };
  TourWishes tourWishes(const RouteGraph& g);

  // 3.0.3: Zone analyzer, multi-day transport/bike-safe planner & real-world live GPS+IMU navigator
  std::unique_ptr<RealWorldNavigator> gpsNav;
  GpsTrackerConfig gpsNavCfg = loadGpsConfig();
  bool countUniqueStreets = loadPlannerSettings().countUniqueStreets;
  void setCountUniqueStreets(bool on);
  mutable std::vector<uint8_t> cachedKnownMask_;
  mutable int cachedKnownN_ = 0;
  mutable size_t cachedKnownPathSz_ = 0;
  mutable size_t cachedKnownGpsSz_ = 0;
  mutable uint64_t cachedKnownTracksRev_ = 0;
  mutable double cachedKnownAtMs_ = 0;
  mutable bool cachedKnownStrict_ = true;
  void markKnownDrivenEdges(const RouteGraph& g, std::vector<uint8_t>& known, bool strictOverlap = true) const;
  /** 3.1.8: Bikeable OSM footpaths/pedestrian/cycleway network cache & augmented planner graph. */
  struct OsmLifeGuard {
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    ~OsmLifeGuard() {
      if (alive) *alive = false;
    }
  } osmLifeGuard_;
  OsmPathNetwork osmBikePaths_;
  std::optional<OsmAugmentedGraph> osmAugGraph_;
  int osmAugBaseN_ = 0;
  int osmAugPathsVer_ = 0;
  bool osmPathsFetching_ = false;
  std::string osmPathsLastKey_;
  double osmPathsLastTryMs_ = -1e9;
  std::pair<const RouteGraph*, const OsmAugmentedGraph*> activePlannerGraph(bool includeBikeFootpaths);
  void requestOsmBikePathsForBox(double minX, double minZ, double maxX, double maxZ);
  Task<void> ensureOsmBikePathsForBox(double minX, double minZ, double maxX, double maxZ);
  ZoneRoadStats analyzeZoneRoadsForMap(const PlanZone& zone, const ZoneFilters& filters, const TransportMode& transport);
  ZoneCoverageOverlay zoneCoverageOverlayForMap(const PlanZone& zone, const ZoneFilters& filters, const TransportMode& transport);
  std::optional<AvoidRoad> pickRoadAtForMap(double wx, double wz, bool entireStreet);
  std::vector<RouteStreetItem> routeStreetsForMap(const std::vector<int>& ways, const std::vector<double>& line);
  Task<std::optional<SavedPlan>> planMultiDayForMap(MultiDayRequest req, std::function<void(double share)> progress = nullptr);
  Task<std::optional<SavedPlan>> togglePlanDeadEndsForMap(
      const SavedPlan& basePlan, bool includeDeadEnds, const PlannerSettings& settings,
      std::function<void(const PlanProgressInfo&)> progress = nullptr);
  std::optional<PlanOverlapStats> planOverlapStatsForMap(const SavedPlan& plan);
  Task<std::optional<SavedPlan>> recalculatePlanForMap(
      const SavedPlan& plan, int activeDayIndex, const SpawnJson& fromSpot,
      const std::vector<double>& actualTrack, std::function<void(double share)> progress = nullptr);
  Task<std::optional<HomeRouteResult>> planHomeRouteForMap(HomeRouteRequest req);
  Task<std::optional<PaceAdjustResult>> adaptRouteForPaceForMap(PaceAdjustRequest req);
  void refreshGpsRouteProfile(const std::vector<double>& routeLine, const std::string& transport, double plannedDurationSec = 0.0);
  void startSavedPlanDay(const SavedPlan& plan, int dayIndex, bool self);
  void startGpsTrackIn3d(const GpsTrackRecord& rec, bool self);
  /** 3.1.3: Saved car/menu pose before launching a 3D GPS track or saved plan preview so Back returns to the original place. */
  struct Pre3dTrackReturn {
    SpawnJson spot;
    std::string fromState;
    std::optional<VehicleKind> prevVehicle;
    bool valid = false;
  } pre3dTrackReturn_;
  /** 3.1.3: Non-blocking floating 3D tree-height & transparency adjuster opened by tapping any 3D tree. */
  dom::El treeHeightBox_;
  void openTreeHeightPopup();
  void closeTreeHeightPopup();

  // ---- game.cpp ----
  // 2.4 (lane r): the reality view – real photographs of where the car is (ui/reality.h; game_reality.cpp)
  std::string autoReality;
  int realityFrames = 0;
  std::unique_ptr<RealityPanel> reality;
  void makeReality();
  void openReality();
  void closeReality();
  std::string autoNotice;
  void onTile(LoadedTile& tile, bool loaded);
  void applyLanguage();
  void applySettings();
  Task<void> firstRegionByIp();
  /** the region to open instead of the site's own map (world/regions.h; the App fetches its files by itself) – null: the site's map */
  Task<std::optional<Region>> chosenRegion(std::string queryRegion = "");
  Task<void> setTiltSteer(bool on);
  // (later: applyDevMap, checkForNewerParts, onTileVersion – game.ts:1373)
  void toMenu();
  Vector3 menuFocus;
  // (later: timetable – game.ts:1501)
  VehicleModel& ensureModel(const VehicleDef& def);
  // (menuPreview … placePreview, nameSign, levelTrailer, standModel, showGroup … buildShowroom: below, '--- replays and watching ---')
  void parkedVisual(Vehicle& v);
  VehicleModel* makeModel(const VehicleDef& def);
  /** the model of the vehicle driven now (the original's getter `model`) */
  VehicleModel& model();
  /** (2.6 lane cars) the car driven now – the driving-school compact or a real car's body round its cabin (null: another vehicle) */
  PlayerCar* playerCar();
  void showModel(bool on);
  // (later: truckSpot, nextTask, endTasks, placeAgain, taskDone, updateTask, drillBegin, drillPlace, updateDrill – game.ts:1946)

  // ---- game_drive.cpp ----
  struct PendingIntro {
    std::string title;
    std::string text;
  };
  std::optional<PendingIntro> pendingIntro;
  /** `address`, `stop`, `runway`: null – none */
  void begin(const std::string& mode, int spawnIdx, bool skipIntro = false, const AddressHit* address = nullptr, const TramStopChoice* stop = nullptr,
             const RunwayChoice* runway = nullptr);
  void tryPlace();
  void resume();
  std::array<double, 2> focus();
  /** the vehicle was put elsewhere while somebody stood beside it: they get out again there once it stands (game.ts:3477) */
  bool footAfterJump = false;
  /** "What's new" is to be shown when the menu first comes up */
  bool showNewsOnce;
  /** the drive is to begin on foot beside the vehicle once it is placed (game.ts:3483) */
  bool walkPending = false;
  void pause();
  void clockJumped();
  /** the last moment the sun was placed for (-1: to be placed, -2: the game's fixed afternoon) */
  double sunPlacedAt = -1;
  void updateSun();
  /** (2.1.3: `byPlayer` – "End the drive" of the pause menu: the drive can go on from its result, continueDrive) */
  void finish(bool byPlayer = false);
  /**
   * 2.1.3 (issue #2 item 5; 1.7.7 has no way back): the result of a drive the player ended is left
   * and the drive goes on exactly where it was – the vehicle, its place, a route or tour driven by
   * the autopilot, the time and distance counted (finish(true) kept them all; leaving for the menu ends them).
   */
  void continueDrive();
  /** (input/input.ts: Action) */
  void onAction(const std::string& a);
  /**
   * (2.2.2) The browser's back button: what the page asks when a step back has been taken
   * (platform/web, plat::backGuard).  0: nothing was open, 1: the game handled it and the drive
   * is still on (guard the next press again), 2: the drive was left (the next press leaves the page).
   */
  int backPressed();
  void resetToRoad();
  void repairVehicle();
  /** 3.0.0: Effective damage mode ('off' | 'wear' | 'realistic'); Crash-Test always forces 'realistic'. */
  std::string effectiveDamageMode() const;
  void openHealth();
  void toggleHealthPanel();
  HealthTelemetry buildHealthTelemetry() const;
  /** The crash test's dialog (`asked`: with these choices instead of the last test's – back from the question before the start). */
  void openCrashTest(const CrashTestConfig* asked = nullptr);
  /** How far along the ground a crash test needs something stands in the way (m), or -1: nothing found. */
  double crashTestBlockedAt(const CrashTestPlan& plan);
  /** Repair the vehicle, build the test where it stands and begin (after the player has said yes). */
  void startCrashTest(const CrashTestConfig& cfg);
  void openTuning();
  void applyPlayerTuning();
  void openOffroad();
  void openRacing();
  void stopSpecialModes();
  Ground& driveGround();
  double resetHop = 0;
  struct ResetAt {
    double x = 0;
    double z = 0;
    double t = -100;
  };
  ResetAt resetAt;
  PolyProjection proj;
  PolySample smp = newPolySample();
  void putOnRoad(const Spot& spot);
  std::optional<Spot> freeSpot(double x, double z, double yaw, double ahead);
  void toAutomatic();
  bool arcadeNow();
  void stepDrive(double dt);
  double tipUntil = 0;
  void rememberGoodSpot(const PlayerState& p);
  Lane* currentLane();
  // (walker, markers, fadeEl, walkStart, doorT, doorWay, doorFrom: below, "on foot"; opens: below, "bikes")
  /** when the driver last looked back over the shoulder */
  double lookedBackAt = -100;
  // (walkSince: below, "on foot"; parkedSteer: below, "bikes")
  void changeVehicle(const VehicleKind& kind);
  /** where the next start puts the car: a car of the traffic taken over (takeOverCar) – null: as usual */
  std::optional<Place> parkedAt;
  // (spawnCars, intoParked, makeSpawnCars, canSpawnCar, canEnterParked, enterParked: below, "on foot")
  SpawnJson exactSpot(const std::string& name, double x, double z);
  /** the places `exactSpot` made (x, z): a start place is a value here, the mark is kept beside it (the original's WeakSet exactSpots) */
  std::vector<std::array<double, 2>> exactSpots;
  bool isExactSpot(const SpawnJson& sp) const;
  std::optional<SpawnJson> startSpot(const AddressHit& hit);
  Place fitExact(const Place& sp, const Outline& o);
  void startWhereIAm();
  // (later: newVehicle, a new vehicle after one went up in flames – game.ts:5017)
  void signsBesideRoad(std::vector<SignPost>& signs);
  double footGround(double x, double z, double yRef);
  // (walkCtl: below, "on foot")
  const std::unique_ptr<FlyCam> fly;
  std::unique_ptr<TouchStick> touchStick;
  std::unique_ptr<WorldTap> worldTap;
  // --- 2.4 (lane p): the developer mode's map parts (game_devmap.cpp; settings: devMap) ---
  // (1.7.7's regionParts is App::regionTiles here: a region's tiles come by byte range out of its parts)
  /** the parts of map-assets in memory – null while off */
  std::shared_ptr<PartCache> parts;
  /** which tiles ever had several versions (from the index) – where the corner label may show */
  std::set<std::string> versioned;
  /** the index of map-assets, read once on load (the update check) */
  std::optional<PartIndex> partIndex;
  /** the tile the corner label is for now ('' = none) */
  std::string labelTile;
  /** the versions chosen for "next time": tile -> the part to prefer on the next drive into its region */
  std::shared_ptr<std::map<std::string, int>> pendingParts = std::make_shared<std::map<std::string, int>>();
  /** the tiles' fetch as the App set it (the developer's parts go before it), and the TileManager it belongs to */
  std::function<Task<plat::Response>(std::string url)> devBaseFetch;
  const TileManager* devTilesOf = nullptr;
  /** the options the cache was made with (made anew only when they change) */
  std::string devMapKey;
  void applyDevMap();
  void checkForNewerParts(const PartIndex& idx);
  void onTileVersion(const std::string& tile, int part, const std::string& when);
  void tileVersionsFrame();
  int loadedPartOf(const std::string& key) const;
  // --- end lane p ---
  /** the free camera flies and the vehicle stands where it was left */
  bool flyParked = false;
  // (on foot: below, "on foot")  (later: in the tram, the bus line, the tram driven – game.ts:5418 … 6247)

  // ---- game_frame.cpp ----
  void footFlyFrame();
  void buildPedLights();
  /** the junction whose lights were last said to be out of order, and for how long the car has stood at a lit green arrow */
  Node* toldDark = nullptr;
  double atArrow = 0;
  void signalTips(double dt);
  double laneFront();
  void updateLesson(double dt, PlayerState& p);
  std::string lessonLine;
  /** the route's lanes the HUD was last given (`hud.routeLanes !== nav.routeLanes`), and its roads for the rules (`rules.allowed`) */
  std::shared_ptr<const std::vector<Lane*>> hudRouteLanes;
  std::unordered_set<const Edge*> allowedEdges;
  /** `window.__fs.ready`: a picture of the game stands (tools/dev/shot.mjs waits for it) */
  bool ready = false;
  void frame(double now);
  /** one picture: what `frame` does, the next one asked for (2.1.3: frame asks first, and a failing step does not end the loop) */
  void frameStep(double now);
  CarVisualState visual;
  // (updateOutdoors: below, '--- weather, seasons, the windscreen ---'; later: soundAt – game.ts:6842)
  void updateVisuals(double dt);
  void speak(const std::string& what, double dist, const std::string& text);
  /** on foot: how far the head is turned by the glance keys (smoothed) */
  double footGlance = 0;
  /** the chase camera's place relative to the point it circles (smoothed) */
  Vector3 chaseOff;
  void updateCamera(double dt);
  /** what tools/dev/shot.mjs and the tests ask of the game, as JSON */
  std::string debugInfo();
  /** 2.0: where a frame's time goes (milliseconds, summed over `frames`; debugInfo shows the averages) */
  struct FrameTimes {
    double sim = 0, visuals = 0, scene = 0, mirrors = 0, render = 0, total = 0;
    int frames = 0;
  } frameTimes;
  // --- bikes ---
  /** the motorcycles made so far (render/bike.ts PlayerBike: each class its own build, in `models` by modelKey) */
  std::vector<std::unique_ptr<PlayerBike>> bikes;
  /** the parts that open, getting in and out, the seats (game/openplay.ts) */
  OpenPlay opens;
  /** the steering as it was left when the driver got out (game.ts:4610) */
  double parkedSteer = 0;
  /** The parts that open, and getting into the car or out of it: the door opens, one moves, the door shuts (game/openplay.ts). */
  void stepOpen(double dt);

  // --- the cranes ---
  /** the practice yard's frame (game/ce.ts YardFrame; null: the map has none) – the cranes' construction site is laid on it */
  std::optional<YardFrame> yardFrame;
  /** the work with a crane on the construction site (game/craneplay.ts; null: no crane is worked) */
  std::unique_ptr<CraneWork> crane;
  /** the cranes' models made so far (`models` points at them) */
  std::vector<std::unique_ptr<CraneModel>> craneModels;
  /** The work with a crane (game/craneplay.ts), told what it needs of the game. */
  std::unique_ptr<CraneWork> makeCraneWork(const CraneType& type);
  /** The crane: from driving it to working it, and back (the door key, or the button). */
  void craneToggle();
  /**
   * A step of a crane at work: its controls, the crane and its hook, the
   * loads, the tasks (game/craneplay.ts) – its vehicle stands meanwhile –
   * and the traffic beyond the site.
   */
  void stepCrane(double dt);
  /** `isCraneModel(this.model)`: the model of the vehicle driven now as a crane's (render/crane.ts) – null: it is none */
  CraneModel* craneModel();
  // --- the aeroplane ---
  /** the aeroplane being flown (null: none), its model, and the airfields of the map with their firm ground */
  std::unique_ptr<Aircraft> aircraft;
  std::unique_ptr<PlaneModel> planeModel;
  std::shared_ptr<const AirJson> air;
  /** the aeroplane's autopilot (take-off, holding height and heading, to a place, the circuit and landing), and the help for flying by hand */
  std::unique_ptr<FlightAutopilot> flightAuto;
  std::unique_ptr<FlightAssist> flightAssist;
  /** how long the stick has been moved while the autopilot flies (taking over), and a demonstration flight to begin once the aeroplane stands */
  double flightTake = 0;
  /** where the autopilot is to fly once it has taken off (a place chosen on the map while standing on the runway) */
  struct FlightGoto {
    double x = 0, z = 0, alt = 0;
  };
  std::optional<FlightGoto> flightGoto;
  bool planeDemoPending = false;
  std::unique_ptr<AirfieldGround> airGround;
  std::unique_ptr<AirfieldRenderer> airfieldView;
  /** a flight is to begin once the runway is placed */
  bool planePending = false;
  /** the throttle lever (0 … 1), the flap lever (0 … 3: 0°, 10°, 20°, 30°), the trim (−1 … 1), when it crashed */
  struct FlightLevers {
    double throttle = 0;
    int flaps = 1;
    double trim = 0.15;
    double crashT = -1;
  } flight;
  std::unique_ptr<FlightControls> flightControls;
  /** free flight: how high above the ground the aeroplane is to be put (0: on the runway – flyFrom) */
  double airAgl = 0;
  /** whether a flight asked for before the airfields were read has waited for them (once is enough: a map may have none) */
  bool airAwaited = false;
  /** the airfields of the map, once they are read: their ground, how they are drawn, the ends of their runways in the menu */
  void airRead(std::shared_ptr<const AirJson> json);
  void flyFrom(const SpawnJson& spot, double agl);
  void startPlaneAir(const SpawnJson& sp, double agl);
  double groundHeight(double x, double z);
  std::optional<RunwayChoice> firstRunway();
  /** the aeroplane's model, made the first time it is flown (the original's planeAdapter, kept beside the road vehicles' models) */
  PlaneModel& planeAdapter();
  void startPlane(const SpawnJson& sp);
  void placePlaneProxy();
  void stepFlight(double dt);
  void toggleFlightAuto();
  void afterFlightStep(Aircraft& a, double dt);
  PlaneVisualState planeVisual(Aircraft& a);
  /** `this.airGround ?? this.ground` */
  Ground& flightGround();
  // --- vehicles ---
  /** the box trailer behind a car (class BE) – or the semi-trailer of the articulated lorry (render/semitruck.ts TowedModel) */
  std::shared_ptr<TowedModel> carTrailer;
  /** the models made for the vehicles other than the car (`models` points into them) */
  std::vector<std::unique_ptr<VehicleModel>> vehicleModels;
  // class CE: the practice yard and its tasks (game/ce.ts, game/yardtask.ts; game_ce.cpp)
  const std::unique_ptr<YardScene> yardScene;
  // (the yard's frame `yardFrame` is in the cranes' block)
  /** the task on the yard now: its run, whether the yard is laid out, the order its steps on foot are offered in, a second try */
  struct YardTaskNow {
    std::unique_ptr<YardTask> run;
    bool laid = false;
    std::map<std::string, double> order;
    bool second = false;
  };
  std::unique_ptr<YardTaskNow> task;
  std::vector<TaskId> tasksLeft;
  int taskCount = 0;
  bool taskFailed = false;
  std::string taskSub;
  double laidTry = 0;
  /** A place on a road wide enough to start with a combination of 16 m, near a start point. */
  SpawnJson truckSpot(const SpawnJson& near);
  /** The next task on the practice yard: lay it out and stand the combination at its start. */
  void nextTask();
  void endTasks();
  /** Put the vehicle somewhere else in the middle of a lesson (the next task, the road after the yard). */
  void placeAgain();
  void taskDone(bool ok);
  /** Judge the task on the yard and say what is to be done. */
  void updateTask(double dt);
  // --- transit ---
  // trams and trains on the tracks around the player (sim/rail.ts), drawn by render/trams.ts; the lines of the
  // trams and their timetables, the stops, the lines of the city buses (game.ts:388, 437, 1501, 6075)
  std::unique_ptr<RailTraffic> rail;
  const std::unique_ptr<RailActors> railActors;
  std::vector<RailObstacle> railOthers;
  /** the lines of the trams (lines.json.gz): which way they run and where they call */
  std::shared_ptr<const LinesJson> lines;
  bool lineStopsDirty = false;
  /** the rail traffic that was given the lines (a new one is made when the tracks are read) */
  const RailTraffic* linesFor = nullptr;
  /** the timetables of the trams and buses (null: none for this map) – the trams and buses of the traffic keep to them (src/game/timedtransit.ts) */
  std::unique_ptr<Timetable> timetable;
  /** 3.0.2: live NVV real-time transit feed (trams, buses & stop departure prognoses when realClock is active) */
  std::unique_ptr<NvvLiveFeed> nvvLive;
  /** what rail.schedule points to (tramSchedule), and traffic.busSchedule (busSchedule) */
  std::unique_ptr<RailSchedule> railSchedule;
  std::unique_ptr<BusSchedule> busTimes;
  /** the stops of the map (null: a map without the list) */
  std::unique_ptr<Stops> stops;
  /** the stops as the big map's search lists them */
  std::vector<StopSource> stopSources;
  /** the lines of the city buses (null: none for this map) */
  std::shared_ptr<BusLines> busLines;
  /** the names of stops the map does not name (the street they are in), by piece of track and mark */
  std::map<std::string, std::string> stopNames;
  /** the bus stops along each lane (worked out when a bus first needs them) */
  std::map<int, std::vector<BusStopOnLane>> laneStops;
  /** The maps' trams and buses (spectate.ts transitSource). */
  std::unique_ptr<TransitSource> transitSrc;
  /** where trams can go, for the big map: their tracks and stops (made once per set of tracks) */
  std::optional<BigMapHost::Tramways> tramMap;
  const RailTraffic* tramMapOf = nullptr;
  const Stops* tramMapStops = nullptr;
  /** The tracks were read: the rail traffic on them. */
  void railsRead(std::shared_ptr<const std::vector<RailJson>> rails);
  void linesRead(std::shared_ptr<const LinesJson> json);
  void stopsRead(std::shared_ptr<const StopsJson> json);
  /** A stop's name: as the map names it – or, on an older map, the street it is in. */
  std::string stopName(int path, double mark);
  /**
   * The bus stops along a lane: the poles of the map's stops at the right of
   * it (people wait at the kerb on the right), each where the front of a bus
   * comes to stand – a metre and a half past the pole, the front door at it.
   */
  const std::vector<BusStopOnLane>& busStopsOn(const Lane& lane);
  const BigMapHost::Tramways* tramways();
  TransitSource* transitData();
  /** trams and trains step with the player (`others`: the cars of the traffic as circles) – and their cars among the obstacles */
  void stepRail(double dt, const PlayerState& player, bool withCars);
  /** the lines given to the rail traffic, and the departure boards (each picture: game.ts:6686) */
  void updateLines();
  /** the bus on a line (its lesson): the stops served, the doors, the passengers – and what the HUD says of the next stop */
  std::unique_ptr<BusService> busService;
  std::string busNav;
  /** The stops on the lane the bus is in, with their names. */
  struct BusStopsHere {
    double front = 0;
    std::vector<BusStopAhead> stops;
  };
  BusStopsHere busStopsHere();
  /** The bus on a line: the next stop, the doors and the passengers there, pulling out – five stops, then the lesson is done. */
  void updateBusLine(double dt);
  /** the tram the player drives (sim/tramdrive.ts): null when it is not a tram */
  std::unique_ptr<TramDriver> tram;
  /** where the player's tram is to stand once the drive is placed (tramStart), and since when the tracks are waited for (-1: not) */
  std::optional<TramStart> tramAt;
  double tramWait = -1;
  /** the stop chosen in the menu to start the tram at ('' : the nearest) */
  std::string tramStopName;
  /** the tram drives by itself (its demonstration drive) – and, so asked, from the next start on */
  bool tramAuto = false;
  bool tramAutoPending = false;
  /** how long the controls have been touched while it drives by itself (it is taken over after a moment) */
  double tramTake = 0;
  /** the assisted autopilot: the player holds the controls for a moment, it drives on once let go */
  bool tramHeld = false;
  double tramFree = 0;
  /** the line the next tram put on the tracks runs (a tram taken over) */
  std::string tramLineRef;
  /** the line the player's bus runs on and where it goes – shown on its destination display (taken over from the traffic or from watching; "" in any other drive) */
  std::string busLineRef, busLineTo;
  std::vector<TramEvent> tramEvents;
  /** The game's vehicle stands where the tram's first car is: the camera, the map, the traffic keep to it. */
  void placeTramProxy();
  void noteTram(const std::vector<TramEvent>& events);
  /** A step of the tram: the controller, the switch asked for, the tram on its track, the traffic around it. */
  void stepTram(double dt);
  /** what the HUD shows of the tram (game.ts:7083) */
  void tramHud(HudState& hs, bool touch);

  // --- on foot ---
  // (getting out, walking round the vehicle and in the town, the doors, the cars parked on the map – game.ts:4594 … 5838)
  /** somebody on foot beside the vehicle (null: in the driver's seat) */
  std::unique_ptr<OnFoot> walker;
  /** the rings on the ground round the vehicle: what there is to check */
  const std::unique_ptr<CheckMarkers> markers = std::make_unique<CheckMarkers>();
  /** the picture going dark while getting into or out of a vehicle other than the car */
  dom::El fadeEl;
  /** the player's own figure, seen when the camera is not their eyes */
  const std::unique_ptr<PlayerFigure> figure = std::make_unique<PlayerFigure>();
  /** the drive began on foot: the check round the vehicle counts */
  bool walkStart = false;
  /** getting in or out: seconds into it, which way ('in' | 'out'), and the camera at its start */
  double doorT = -1;
  std::string doorWay = "in";
  struct DoorFrom {
    Vector3 pos;
    Quaternion quat;
  } doorFrom;
  double walkSince = 0;
  /** the ways of walking, a way being walked after a tap (game/walkmodes.ts) */
  WalkControl walkCtl;
  /** the cars put down on the map, the vehicle left standing, the button and the taps for them (game/spawncar.ts) */
  std::unique_ptr<SpawnCars> spawnCars;
  /** the drive begins in a parked vehicle: the player in it rather than beside it (tryPlace) */
  bool intoParked = false;
  /** the drive of a pedestrian is to begin once the start point is placed */
  bool footPending = false;
  /** the crossing the person is on (to judge its light once, when stepping onto the road), whether they were on the road a moment ago, and how far they have walked along it */
  const CrossingJson* footCrossing = nullptr;
  bool footOnRoad = false;
  double footAlong = 0;
  /** the pole whose button is within reach */
  const PedPole* footPole = nullptr;
  /** 3.0.0 SOTA pedestrian camera, surface footsteps & live KVG tram / city bus passenger state */
  struct FootRide {
    enum class Kind { None, Tram, Bus };
    Kind kind = Kind::None;
    int tramId = 0;
    int tramCarIdx = 0;
    int64_t busId = 0;
    double lookYaw = 0;
    double lookPitch = -0.05;
    bool stopRequested = false;
    double blend = 1.0;
    Vector3 enterPos;
    Quaternion enterQuat;
    std::string lineRef;
    std::string lineTo;
    std::string nextStop;
    double nextStopDist = -1;
    double speed = 0;
    bool canAlight = false;
    int alightSide = 1;
  };
  FootRide footRide;
  int footBoardTramId = 0;
  int footBoardTramCar = 0;
  int footBoardTramSide = 1;
  int64_t footBoardBusId = 0;
  std::string footBoardLine;
  std::string footBoardTo;
  double footArmDist = 3.3;
  bool footStepLeft = false;
  bool footEHeld = false;
  AudioBuffer footNoiseBuf;
  AudioContext footNoiseCtx;
  bool footRiding() const { return footRide.kind != FootRide::Kind::None; }
  bool footCamera(Camera& cam, double dt);
  void footHud(HudState& hs, bool touch);
  void footFigure();
  void playFootstep(const OnFoot& w, bool landed);
  void scanBoardableTransit(const OnFoot& w);
  void stepFootRide(double dt);
  bool boardNearbyTransit();
  bool alightOrRequestStop(bool force = false);
  /** The vehicle as somebody on foot meets it: its parts in the plan, the driver's door, the coupling. */
  WalkVehicle walkVehicle();
  /** Out of the vehicle (it stands): after a look back, the vehicle left secured. */
  void getOut();
  /** In again: from beside the driver's door. */
  void getIn();
  /** Begin on foot beside the vehicle (the start "beside the vehicle"): engine off, belt off. */
  void startOnFoot();
  void enterWalk();
  void leaveWalk();
  void startDoor(const std::string& way);
  /** Getting in or out: the picture goes dark while the door is opened, the seat taken or left, the door closed. */
  void stepDoor(double dt);
  /** On foot and well away from the vehicle (not riding a tram or bus): the world is to come and go round the person. */
  bool walkerAway();
  /** on foot: live GPS tracking (following the phone's real-world location) */
  bool liveGeoOn = false;
  bool liveGeoBusy = false;
  double liveGeoNext = 0;
  void toggleLiveGeo();
  void stepLiveGeo(double dt);
  /** Tap to walk (game/walkmodes.ts): off to the place tapped, along the pavements of the roads round there. */
  void tapToWalk(double x, double z);
  void stepWalk(double dt);
  /** On foot, as a pedestrian: on the pavement beside the start point (to the right of the road), looking along it. */
  void startPedestrian();
  /** A step on foot: walking (or running), the traffic around – which sees a person, not a car – and what the rules ask of somebody on foot. */
  void stepFoot(double dt);
  /** What the rules ask of somebody on foot (§ 25, § 37 Abs. 2 Nr. 5 StVO). */
  void footRules(double dt, OnFoot& w);
  /** The door key on foot: press the button of a pedestrian light (later: get into a tram or a bus, out of it). */
  void footAction();
  /** The tower crane: its operator climbs down, and up again. */
  void towerDoor();
  /** On foot here (down from the tower crane): the person's own eyes, the keys and the controls walk. */
  void leaveOnFoot(double x, double z, double yaw, double yRef);
  std::unique_ptr<SpawnCars> makeSpawnCars();
  /** May a car be put down now: on foot, or at the controls of a crane – in a free drive (`fromMap`: the large map opened from it). */
  bool canSpawnCar(bool fromMap = false);
  /** May the player get into a parked vehicle now: on foot, at a crane, or standing still in a vehicle – in a free drive. */
  bool canEnterParked();
  /** Into a vehicle parked on the map: a free drive with it begins where it stands. */
  void enterParked(const Parked& p);

  // --- the forklift and the practice-yard drills ---
  /** the forklift on the practice yard (game/forkliftplay.ts; null: not driving one) */
  std::unique_ptr<ForkliftWork> forklift;
  /** The forklift's work (game/forkliftplay.ts), told what it needs of the game. */
  std::unique_ptr<ForkliftWork> makeForkliftWork(bool site);
  /** The forklift's drive ends: its work goes, and the camera is the player's own again (not the forklift's view from the side). */
  void endForklift();
  /** The forklift's camera, as chosen with V (game/forkliftplay.ts: from the side at first). */
  void forkView();
  /** Off the forklift, beside its seat – or, on foot near it, on again (G, the door button, "Get out"). */
  void forkliftDoor();
  /** A step of the forklift: its own simulation drives it (game/forkliftplay.ts) – and the traffic beyond the yard. */
  void stepForklift(double dt);
  /** the basic tasks of class B on the practice yard (game/drillplay.ts), while such a lesson runs – kept for its result */
  std::unique_ptr<DrillRun> drill;
  const std::unique_ptr<DrillScene> drillScene;
  std::array<double, 3> drillPos = {0, 0, 0};
  // --- 2.5, G1: the test place of a lesson of a patch (game/testplace.h): its frame and the layout of its kit, while the lesson runs ---
  std::shared_ptr<LessonYard> lessonYard;
  // --- 2.5, G1: end ---
  /** Lay out the first task, stand the car at its start (`ids`: 'exam' – three tasks as in the test: one of group a, two of group b, Anlage 7 FeV Nr. 2.1.4.2). */
  void drillBegin(const std::vector<std::string>& ids);
  /** The car to the start of the task now (placed there by placeAgain or at the start of the drive). */
  void drillPlace();
  /** Judge the task on the yard; what to do in the street-name block, the instructor's remarks in the tip line. */
  void updateDrill(double dt);
  /** the headlights and the main beam (game/beamplay.ts with sim/beams.ts) */
  const std::unique_ptr<BeamPlay> beams;
  /** The headlights, once a frame (game/beamplay.ts): `model` the vehicle driven (null: none – a replay, the menu). */
  void headlights(double dt, VehicleModel* model);
  // --- 2.2.3, issue #6 (lane v223/a): skid marks of the vehicle driven (render/skidmarks.h; made at the first frame,
  // laid in Game::headlights) ---
  std::unique_ptr<SkidMarks> skidMarks;
  // --- end 2.2.3 ---
  // --- 2.6 lane c (cameras, movies, replays, riding a line): the lane's state is game/c26.h's ---
  struct C26;
  std::shared_ptr<C26> c26;
  C26& laneC();
  /** The wheels' marks, smoke, dust and spray, once a frame: of the vehicle driven (`driven`), or of the replay's. */
  void wheelEffects(double dt, bool driven);
  /** A replay's frame: the wheels as they were – the lean, the dirt, the splash, the sound; what was laid goes on a seek. */
  void replayEffects(double dt);
  /** the wheels of the vehicle driven now, as a replay keeps them */
  ReplayFx wheelsNow();
  /** The editor's screen gets the lane's panels: Views (saved cameras, pictures), Scenes (camera paths, movies). */
  void editorLaneC(ed::ShellHost& shell);
  /** After the picture is drawn: a saved view's picture is taken, a movie's frame is kept. */
  void afterPicture(double dt);
  /** The camera of a scene being played (game/scenerun.h).  False: none – the game's own camera. */
  bool laneCamera(Camera& cam, double dt);
  /** Once a frame, before the picture: a scene's clock and actions, the ride along a line (game/lineride.h). */
  void laneCStep(double dt);
  /** A scene (editor/tools/scene.h's document, as text) is played from its start.  False and `why`: it cannot be. */
  bool playScene(const std::string& json, std::string* why = nullptr);
  void stopScene();
  /** A scene rendered as a movie: fixed steps, each picture kept (game/movie.h).  False and `why`: it cannot be. */
  bool renderMovie(const MovieJob& job, std::string* why = nullptr);
  void cancelMovie();
  /** "Ride this line": the camera on a vehicle of a line for its whole course (game/lineride.h). */
  bool rideLine(const LineRideRequest& r);
  /**
   * The world's clock to the moment the line's next vehicle leaves the stop asked for (a little before it: it is
   * seen coming) – the player stays in their vehicle.  For watching a line run at an hour when none of it does.
   */
  bool clockToLine(const LineRideRequest& r);
  void endLineRide();
  // --- end 2.6 lane c ---
  // --- weather, seasons, the windscreen ---
  /** vertical grass on the ground ("No mercy"): render/grass.h (game.ts:290) */
  std::unique_ptr<GrassRenderer> grass;
  /** 3.0.0: streamed 3D landmarks and crisp German street details (render/landmarks.h) */
  std::unique_ptr<LandmarkRenderer> landmarks;
  /** Sync active landmark 3D collisionBoxes / FS_COLLIDER* boxes into SceneryCollider when revision changes. */
  void syncLandmarkColliders();
  uint64_t landmarkCollisionRev = 0;
  double lastLandmarkColliderSyncMs = 0.0;
  /** 2.6 lane perf (part C): the mirrors drawn with less detail (game_frame.cpp; false: as up to 2.6.0 – for comparisons) */
  bool mirrorDetailCut = true;
  /** the weather and the season (game/outdoors.h): made once the map is read (game.ts:443) */
  std::unique_ptr<Outdoors> outdoors;
  /** 3.0.0 WP3B: planar water reflection target manager (enabled on High/Ultra/NoMercy when water is nearby) */
  std::unique_ptr<SierraPlanarReflection> planarRefl;
  /** 3.0.0: live GPU Stockham FFT + persistent foam + rain ripples (lazily enabled on Ultra/NoMercy near water) */
  std::unique_ptr<fs::sierra::gpu::SierraWaterGPU> waterGpu;
  /** 3.0.0 WP4 QA: number of planar reflection passes rendered so far (0 when disabled/dry). */
  uint64_t waterReflectionPasses() const { return planarRefl ? planarRefl->renderCount() : 0; }
  /** 3.0.0 WP4 QA: true when the latest planar reflection texture is valid for sampling. */
  bool waterReflectionReady() const { return planarRefl && planarRefl->ready(); }
  /** cached nearest-water surface lookup so dry Kassel sectors skip the reflection pass in < 0.01 ms */
  bool reflSearched_ = false;
  bool reflHaveWater_ = false;
  bool waterReflActive_ = false;
  bool savedReflGrass_ = false;
  bool savedReflWadingVis_ = true;
  bool savedReflSignalsVis_ = true;
  bool savedReflLookVis_ = true;
  bool savedReflParkedExpVis_ = true;
  double reflSearchX_ = 0.0, reflSearchZ_ = 0.0, reflSearchTime_ = -1.0e9;
  double reflWaterY_ = 0.0;
  /** 3.0.0 Cinema / 8K showcase overrides: custom reflection target resolution, per-frame force & fixed lake plane. */
  int reflOverrideW_ = 0;
  int reflOverrideH_ = 0;
  bool reflOverrideForce_ = false;
  double reflOverrideWaterY_ = 0.0;
  bool reflOverrideHasWaterY_ = false;
  bool reflSkipNextAfterMain_ = false;
  /** Override planar water reflection resolution (e.g. 2048x1152 for 8K cinema), per-frame force, and optional fixed water Y plane. */
  void setWaterReflectionOverride(int width, int height, bool forceEveryFrame = true, double fixedWaterY = std::numeric_limits<double>::quiet_NaN());
  /** Restore automatic quality-tier planar reflection settings. */
  void clearWaterReflectionOverride();
  /** Immediately execute the planar water reflection pass at the exact current camera & scene pose BEFORE the main render (zero 1-frame lag). */
  void refreshWaterReflectionNow(const Vector3& focus);
  /** Upgrade directional shadow map resolution (e.g. 4096) and reach for ultra-sharp cinema rendering. */
  void setCinemaShadowMapSize(int mapSize, double reach = 190.0);
  /** run the planar water reflection pass after the main render (called from App::onAfterMainRender) */
  void updateWaterReflection();
  /** what the rain is kept out of now: the vehicle's model, a crane's cab (the camera), nothing (game.ts:445) */
  Object3D* shelterOf = nullptr;
  /** the windscreen in rain and snow, and the wiper stalk (render/windscreen.h, game/wipers.h; game.ts:466) */
  std::unique_ptr<WindscreenView> windscreen;
  /**
   * The weather and the season, once a picture: the real weather (or the
   * one chosen) where the player is, rain and snow round the camera but not
   * in the cab, the grip of the road.
   */
  void updateOutdoors(double dt, VehicleModel& model);
  // --- roadworks, narrowings, level crossings, signs with times ---
  /** the signs the map was built without (signs.json.gz, world/extrasigns): added to each tile – and the rules of those with a time on them (`rules.timed`) */
  std::shared_ptr<ExtraSigns> extraSigns;
  std::unique_ptr<TimedRules> timedRules;
  /** the roadworks and the demonstrations of the day (src/sim/roadevents – `roadEvents.list()` for the map), and how they are drawn */
  std::unique_ptr<RoadEvents> roadEvents;
  std::unique_ptr<RoadworksRenderer> roadworks;
  /** the level crossings: lights, barriers and bells, driven by the trains (src/sim/levelcrossing), and how they are drawn */
  std::unique_ptr<LevelCrossings> levelCrossings;
  std::unique_ptr<LevelCrossingRenderer> crossingView;
  /** Last `LevelCrossings::revision` synced into loaded tiles' SignRenderer groups. */
  uint64_t levelCrossingSignRev = 0;
  // [stops lane] the stops around the camera: their furniture and the people waiting there (render/transit – game.ts:409)
  std::unique_ptr<TransitScene> transit;
  /** (what `roadEvents.list()` gave the big map last: it keeps a pointer to it) */
  std::vector<RoadEventInfo> eventList;
  // --- the theory lessons ---
  /** the theory lessons (made when first opened – game.ts:2695) */
  std::unique_ptr<TheoryMode> theory;
  /** The theory lessons: situations shown on the practice yard – no drive, no traffic, no rules, no HUD meanwhile (game_theory.cpp). */
  void openTheory();
  // --- replays and watching ---
  /** the drive written down as it goes, the replay being watched, where it was opened from ('pause' | 'result'), and the live lights meanwhile (game.ts:553) */
  Recorder recorder;
  std::unique_ptr<ReplayView> replay;
  std::string replayFrom = "pause";
  std::shared_ptr<const SignalSnapshot> replayLive;
  std::shared_ptr<const SignalSnapshot> replayShown;
  const RailVehicle* replayHidden = nullptr;
  struct ReplayCam {
    /** 'behind' | 'driver' | 'free' */
    std::string mode = "behind";
    double yaw = 0;
    double pitch = -0.25;
    double dist = 9;
  };
  ReplayCam replayCam;
  /** what the replay moves: the vehicle's model – the aeroplane's own (as `frame` places it) */
  Group& replayRoot();
  /** The replay is offered once there is something to see again (a few seconds of the drive). */
  void offerReplay();
  ReplayFrame captureFrame(bool others, bool lights);
  ReplayState replayState();
  void startReplay();
  /** v223/b (issue #6 item 2): the HUD's score clicked – pause and watch the replay */
  void replayFromScore();
  void endReplay();
  void placeReplay(double dt);
  void replayCamera();
  /** a tram or bus of the timetables (Watcher), or anything else the map shows or a tap chose (PointWatcher), being watched – null: none (game.ts:532) */
  std::unique_ptr<WatchView> watcher;
  /** (a watcher that ended in its own step – a button of its bar: let go at the next picture) */
  std::unique_ptr<WatchView> watchGone;
  /** what startPointWatch is to watch: `kind` 'em' | 'car' | 'rail' with `id`, 'event' with `ev` */
  struct WatchWhat {
    std::string kind;
    int id = 0;
    std::optional<RoadEventInfo> ev;
  };
  /** a tap on a vehicle: watch it, or get into a model of the test place (game/takeover.ts) */
  std::unique_ptr<TapPicker> tapPicker;
  /** Watch a tram or bus (chosen on the big map): the camera goes with it, the world loads round it, the player's vehicle waits. */
  void startWatch(const WatchRequest& v);
  /**
   * Watch something else the map shows: an emergency vehicle of the traffic
   * (by its id), a demonstration (its crowd) or a site of roadworks (its
   * middle, where the workers are) – or a vehicle tapped.
   */
  void startPointWatch(const WatchWhat& what);
  // --- v223/b (issue #6 items 3, 5) ---
  /** The camera key while watching: the next of the game's modes (the seat, behind, free), said in the HUD. */
  void watchView();
  /** The camera while watching: the watcher's own (the seat, behind) or the game's free one round it. */
  void watchCamera(Camera& cam, double dt);
  /** Somebody on foot of the crowd near (x, z) – within `r` metres – to watch (0: nobody). */
  int personNear(double x, double z, double r) const;
  // --- end v223/b ---
  /**
   * What a tap on the 3D picture may choose now: in a free drive – while
   * watching, on foot, or standing in the vehicle seen from outside – any
   * vehicle of the traffic, the trams and trains; on the test place its
   * models.  Null: nothing (a tap is left to the rest of the game).
   */
  std::optional<std::vector<PickBox>> pickBoxes();
  /** A vehicle was tapped: watch it – or, on the test place, get into the model. */
  void picked(const PickTarget& t);
  void takeOverTram(int id);
  /** On foot on the test place beside one of its models – nearer to it than to the own vehicle: which (−1: none). */
  int showBeside();
  /** Into a model of the test place (tapped, or the door key on foot beside it): the drive there goes on with it, from where it stands. */
  void enterShow(int i);
  /** Back to the player's own vehicle: the world loads round it again. */
  void endWatch(bool clear = true);
  /** The trams and trains of the traffic go (to come anew where they are due) – the player's own tram stays. */
  void clearRail();
  /** A step while watching: the vehicle runs on, the world round it – the player's own vehicle waits. */
  void stepWatch(double dt);
  /** The player takes the vehicle watched over: a drive of a tram from its stop on its line, or of a bus from where it is, shown its line's way. */
  void takeOverWatched(const WatchRequest& w, const TakeOver& at);
  /** the drive "every model": on the yard among them – where each model stands, which one is being driven (game/showdrive.ts) */
  bool showOn = false;
  ShowSpots showSpots;
  /** every model of the game, parked on the practice yard (made the first time it is visited – game.ts:1644) */
  const std::shared_ptr<Group> showGroup = make<Group>();
  const std::unique_ptr<RailActors> showRail;
  const std::unique_ptr<PeopleRenderer> showPeople;
  bool showBuilt = false;
  /** (what draws the models there: kept for as long as the game runs) */
  std::vector<std::unique_ptr<VehicleModel>> showModels;
  std::vector<std::unique_ptr<CarExterior>> showExteriors;
  // --- 2.6 lane cars ---
  /** the real cars on the test place: their places in showSpots, in the order of carModels() */
  std::vector<int> showModelSpots;
  /** the real cars' row on the test place (after the traffic's bodies) */
  void showCarModels(const YardFrame& frame, double row, double facing, const std::function<double(double, double)>& groundAt);
  /**
   * Developer (the pictures of docs/CARS.md, tools/dev/shot.mjs through window._fsx_car_look): the camera at the
   * real car `i` on the test place – 0 from the front left, 1 from the rear right, 2 from the side; false while the
   * test place is not built.
   */
  bool carLook(int i, int view);
  // --- lane cars: end ---
  // --- 2.6.13 lane trees ---
  /**
   * Developer (the pictures of the lane's notes, tools/dev/shot.mjs through window._fsx_trees): the trees of the
   * commonest kind in the view of the drive replaced with a Poly Haven model (`what`: 0 pine_sapling_small,
   * 1 fir_sapling, 2 quiver_tree_02, 3 jacaranda_tree) as the editor's "All trees like this" does – the limits of
   * imports set to "large" (that model needs them), fetched, the area made and kept as a patch; back in the drive.
   * `treesShotState`: 0 not asked, 1 busy, 2 done, -1 failed (said in the console).
   */
  bool treesShot(int what);
  int treesShotState = 0;
  void game_treesEdit(const std::vector<double>& view, int kind, const std::string& asset);
  // --- lane trees: end ---
  std::vector<std::shared_ptr<TowedModel>> showTowed;
  std::unique_ptr<CyclistModel> showCyclist;
  std::unique_ptr<PlaneModel> showPlane;
  std::vector<std::unique_ptr<RailVehicle>> showTrams;
  /** where a vehicle standing still is put (placePreview, standModel) */
  std::array<double, 3> previewPos{0, 0, 0};
  /** A sign with a name, standing over a model (a sprite: it faces whoever looks). */
  void nameSign(const std::string& text, double x, double y, double z);
  /**
   * A trailer just coupled behind a vehicle that stands (the menu, the test
   * place): its height and pitch – level at the vehicle's ground `y` where
   * the ground under its wheels gave an implausible slope (not loaded yet).
   */
  std::array<double, 2> levelTrailer(const Trailer& t, double y);
  /** A vehicle of the game standing (engine off) at (x, z) on the ground, facing yaw – and the trailer it pulls. */
  void standModel(const VehicleDef& d, VehicleModel& model, double x, double z, double yaw, const std::function<double(double x, double z)>& groundAt, TowedModel* towed,
                  PlayerTruck* withTruck);
  /**
   * The test place: on the practice yard every model of the game – the
   * vehicles of every licence class side by side, the cars, cyclists and
   * people of the traffic, the trams (two coupled, one with a trailer car)
   * and the aeroplane – each with its name.  Made once, the first time.
   */
  void buildShowroom();
  /** (what is placed of the menu preview: the vehicle root whose plates can be clicked, and the preview's last object) */
  std::optional<MenuPreview> menuPreview;
  std::string previewKey;
  uint64_t previewStreamVer_ = 0;
  RailVehicle* previewTram = nullptr;
  std::optional<Vector3> previewCentre;
  double previewRadius = 9;
  double previewYaw_ = 0.0;
  /** 3.1.9: Obstacle-aware smart menu showcase camera (avoids buildings, canopies, and trees). */
  SmartMenuCam menuCam_;
  MenuCamObstacles menuCamObs_;
  double menuCamScanTime_ = -1e9;
  uint64_t menuCamLandmarkRev_ = 0;
  double menuCamPrevTime_ = -1e9;
  /** Root of the vehicle shown behind the menu (null: none / tram / pedestrian / loading). */
  Object3D* previewRoot_ = nullptr;
  /** Live license plate editor (opened by clicking the 3D plate or via Settings). */
  std::unique_ptr<PlateEditorModal> plateEditor;
  std::unique_ptr<PlateClickPicker> plateClick;
  bool plateEditorPrevInputEnabled_ = true;
  bool plateEditorOpen() const;
  /** The vehicle root under the mouse in the current state (menu preview or driven/player car). */
  Object3D* plateTargetRoot();
  /** Apply settings.licensePlate to every vehicle root (menu preview + drive + cached models) and refresh textures. */
  void refreshPlateRoots(bool force = true);
  /** Create the plate editor modal and the 3D click/tap picker (called once from boot). */
  void initPlateUi();
  void openPlateEditor(bool rear = false);
  void onPlateEditorClosed();
  void cancelPlateEditor();
  void setMenuPreview(const MenuPreview* p);
  /** What makes the vehicle behind the menu different from the one placed: the vehicle, the place, its make-up. */
  std::string menuPreviewKey(const MenuPreview& p);
  /** Nothing placed behind the menu any more. */
  void clearPreview();
  /** The vehicle chosen in the menu, standing where the drive would begin: on the road, on the track at the stop, at the end of the runway. */
  void placePreview(const MenuPreview& p);
  /**
   * The scene behind the menu of rows: the vehicle chosen where it would
   * start, the camera circling it slowly.  False while there is nothing to
   * show yet (the ground there is still loading): then the view from above.
   */
  bool menuShow();
  /**
   * Where the vehicle behind the main menu stands: where the drive would
   * begin – at an address or a place chosen, in the lane of the road in front
   * of it (or, "place precisely", at the very place) – facing along the road,
   * clear of walls and outside the buildings.  The tram, the aeroplane and
   * the cranes have places of their own.
   */
  Place menuSpot(const MenuPreview& p);
  // --- cyclists, emergency vehicles, wildlife ---
  /** emergency vehicles on their calls, police on patrol (src/sim/emergency – `traffic.emergency`) */
  std::unique_ptr<Emergencies> emergencies;
  /** the horns of the emergency vehicles (src/audio/siren) */
  std::unique_ptr<Sirens> sirens;
  /** 3.0.0: enhanced procedural audio suite (W8/exhaust, crane hydraulics, crash foley, mud/ice, AI pass-by) */
  std::unique_ptr<Soundscape300> soundscape300;
  int lastIceCracks = 0;
  /** deer and wild boar crossing the country roads at dusk (sim/wildlife – `traffic.wild`), and how they are drawn */
  std::unique_ptr<Wildlife> wildlife;
  std::unique_ptr<WildView> wildView;
  /** (what `emergencies` gave the big map last: it keeps a pointer to it) */
  std::vector<MapEmergency> emergencyList;
  // --- water, wading, fuel and services ---
  /** driving through water: its depth for the wheels, the wash, wet brakes, a drowned engine, the spray (game/wading.h; game.ts:407) */
  std::unique_ptr<Wading> wading;
  /** fuel stations, car washes, the fuel in the tank, the dirt, the loading of a truck (game/serviceworld.h; game.ts:454) */
  std::unique_ptr<ServiceWorld> services;
  /** (the stations and washes as the big map has them: it keeps a pointer to the list) */
  std::vector<MapService> serviceList;
  // --- map reports (2.1.2, issue #1 item 3; not in 1.7.7) ---
  /** the map problems the player reported (game/mapreports.h), and the mode that marks their spots in the picture (ui/mapreport.h) */
  std::shared_ptr<MapReports> mapReports;
  std::unique_ptr<MapReportPick> mapReportPick;
  /** how the last sending went (said above the list; '' nothing) */
  std::string mapReportMessage;
  /** the list as it is shown (drawn again when the reports change while it is there) */
  dom::El mapReportShown;
  /** The list of reports in the place of the pause menu (game_mapreport.cpp). */
  void showMapReports();
  /** A spot was tapped: the game pauses and asks what is wrong there. */
  void mapReportPicked(const MapSpot& spot);
  /** Sends what is not sent yet, where a server is set (and says how it went in the list, if it is shown). */
  void sendMapReportsNow();
  // --- the world editor (2.2; not in 1.7.7 – game_editor.cpp, docs/EDITOR.md) ---
  /** the player's patches kept on the device, the editor and its screen (made when the editor is first opened) */
  std::shared_ptr<patch::PatchStore> patchStore;
  std::shared_ptr<ed::Editor> editor;
  std::shared_ptr<ed::Shell> editorShell;
  /** (lane C, S5) the patch manager: the player's patches as a list (ui/editor/patches.h) */
  std::shared_ptr<ed::PatchesPanel> editorPatches;
  /** (lane C, S4) the lights' programme in the inspector; the lights run while the editor is open; when the frame and the hours were last looked at (ms) */
  std::shared_ptr<ed::ProgrammePanel> editorProgramme;
  bool editorRun = false;
  // --- 2.6 lane x: "The world runs" of the editor's panel More – the traffic, the people, the trams and the lights
  //     are stepped round the place the editor looks at while it is open (game_editor.cpp stepEditWorld) ---
  bool editorWorldRuns = false;
  void stepEditWorld(double dt);
  // --- 2.6 lane x: end ---
  double editorFrameAt = 0;
  double editorDarkAt = 0;
  /** (lane C, S7) areas with rules: their screen; the rules asked by place, and what they said of traffic and people where the player is */
  std::shared_ptr<ed::AreasPanel> editorAreas;
  /** (lane C, S6) the editor's notes and the measuring tape (ui/editor/notes.h) */
  std::shared_ptr<ed::NotesPanel> editorNotes;
  std::shared_ptr<patch::AreaRules> areaRules;
  double editorAreaAt = 0;
  double areaTraffic = 1;
  double areaPeople = 1;
  void editorSignalChanged(int controller);
  void signalFollowsDark(int controller);
  /** roads were changed in the editor: the vehicle is put into its lane anew when the editor is left */
  bool editorNetChanged = false;
  // --- editor S2: the changed roads in the route planner's network (world/routeoverlay.h) ---
  std::unique_ptr<RouteOverlay> routeOverlay;
  /** the roads of the whole map are there (wantNet): the patched roads that are loaded go into them */
  void editorNetReady();
  /** roads came (a piece of the map, or an edit): those a patch changed go into the route planner's network */
  void editorRoadsCame(const WorldChange& c);
  /** what the vehicle is, for roads a patch shut to kinds of vehicles (NoUse bits) */
  void editorVehicle(const VehicleDef& def);
  // --- editor S2: end ---
  /** May the editor be opened now (the setting, a drive of one's own, a page that shows it)? */
  bool canEdit();
  /** "Edit" on the tap bar: the editor opens at that place with what was tapped at (cx, cy) selected. */
  void editAt(double cx, double cy, double x, double y, double z);
  void enterEditor(double x, double y, double z);
  // --- G4 (2.5): a patch of the server's review queue looked at in the editor (net/online.h OnlineHost::reviewPatch) ---
  std::string reviewPatch(const std::string& region, const Bytes& file, bool hasBox, double x, double z);
  void reviewDone(const std::string& id);
  // --- end G4 ---
  /** Back to the drive (`saved`: said as a tip – the file "Done" handed out). */
  void leaveEditor(const std::string& saved);
  /** The player's own patches into the map's set (App::ownPatches). */
  void editorOwnPatches(MapLoader& map, patch::PatchSet& set);
  void editorFrame();
  /** where the editor's view looks, and its camera put there */
  std::array<double, 2> editorFocus();
  void editorCamera(Camera& cam);
  // --- the tram teleported, sent to a place (2.1.2; not in 1.7.7) ---
  /** the next tram placed (tryPlace, after a jump on the big map) goes onto the track nearest the place – not to the nearest stop */
  bool tramToTrack = false;
  /** "Teleport here" in the tram: onto the track nearest the place tapped (within TRAM_TAP_REACH), standing, facing the way the camera looked – the nearest free place there (game_map.cpp). */
  void teleportTram(double x, double z, double yaw);
  /** "Drive here" in the tram: by itself over the tracks to the track nearest the place, and it stops there (game_map.cpp). */
  void tramDriveTo(double x, double z);
  // --- v213 group A (2.1.3, issue #2: vehicles, camera, render, plane) ---
  /** the pictures that failed (item 2: Game::frame goes on after one), and each kind of failure once (said in the console the first time) */
  int frameFailures = 0;
  std::unordered_set<std::string> frameFailed;
  /**
   * "Loading surroundings …" that does not end (item 3): called each picture while the start place loads, with the
   * share loaded and the place.  When the place lies outside the map, when the ground under it failed for good, or
   * when nothing came for LOAD_STALL_S seconds, the loading screen says so and offers ways on: wait on / try again,
   * start at the map's start place, back to the menu.
   */
  void loadWatch(double share, double x, double z);
  static constexpr double LOAD_STALL_S = 40;
  /** the loading screen watched (Hud::loadingRun), the largest share seen in it and since when, what it says now */
  int loadRun = -1;
  double loadBest = 0;
  double loadSince = 0;
  std::string loadStuck;
  /** the aeroplane's moving map on its panel shows this much more (the HUD's scale times it: item 7) */
  static constexpr double PLANE_MAP_ZOOM = 0.35;
  /** where the autopilot was sent to (the big map's "fly there", a tap): told on arrival, its distance said on the way */
  std::optional<std::array<double, 2>> flyingTo;
  /** the autopilot's phase at the last step (its arrival over the place is said once) */
  std::string apPhaseWas;
  /** the radius it circles a place at (m): a little wider than a turn of 25° (the autopilot's most) needs at its cruising speed */
  static constexpr double FLY_ORBIT = 600;
  // --- v213 group C (2.1.3, issue #2 item 2: the route's lanes after their piece of the map went) ---
  /** Roads taken out of the world with their piece of the map: the navigator, the HUD's map and the rules forget them (game.cpp). */
  void forgetRoads(const std::vector<Edge*>& gone);
  // --- v213/b: menus and HUD (2.1.3, issue #2 items 5, 6, 8, 9, 10) ---
  /** what the arcade panel asks of the game (ui/arcade.h; the HUD keeps a pointer to it) */
  std::unique_ptr<ArcadeHost> arcadeHost;
  /**
   * What a road sign means (its catalogue number), in the HUD's card – the name from the sign trainer's catalogue (game_signinfo.cpp).
   * (v223/b, issue #6 item 8) `at`: where its post stands (a sign tapped in the picture) – a sign of the HUD: the nearest post with it;
   * the card then has a button to the big map there.
   */
  Task<void> showSignInfo(std::string code, std::optional<std::array<double, 2>> at = std::nullopt);
  /** The sign on a post of the loaded tiles that a ray (from the camera) passes, nearest first, within `reach` metres (game_signinfo.cpp). */
  std::optional<std::string> signAlong(double ox, double oy, double oz, double dx, double dy, double dz, double reach = 120) const;
  // --- v223/b (issue #6 item 8): where a sign stands ---
  struct SignHit {
    std::string code;
    double x = 0;
    double z = 0;
  };
  /** signAlong, with where the post stands */
  std::optional<SignHit> signPostAlong(double ox, double oy, double oz, double dx, double dy, double dz, double reach = 120) const;
  /** The post of the loaded tiles nearest to (x, z) – within `r` metres – that carries the sign `code` (its catalogue number) – null: none. */
  std::optional<std::array<double, 2>> signPostNear(const std::string& code, double x, double z, double r = 400) const;
  /** 3.3.1: Other loaded sign posts within `r` metres carrying the same sign `code` (excluding `(x, z)` itself). */
  std::vector<std::array<double, 2>> signPostsOf(const std::string& code, double x, double z, double r = 1200) const;
  /** The big map, opened at a sign: centred on it, its marker, its compact sign bar (`title`: the sign's name, `code`: optional sign code for nearby matches). */
  void signOnMap(double x, double z, const std::string& title, const std::string& code = "");
  // --- end v223/b ---
  // --- 2.4, lane t: rails, stops and lines changed by patches (game/railedit.h) ---
  std::shared_ptr<RailEditState> railEdit;
  // --- end lane t ---
  // --- 2.6 lane g: the things that open – garages' doors, gates, doors on walls (game/game_openables.h) ---
  std::shared_ptr<OpenablesState> openables;
  // --- 2.6 lane g: end ---
  // --- 2.8.0: editor-placed posed, periodic, and zone-bound pedestrians (game/game_placedpeds.h) ---
  std::shared_ptr<PlacedPedState> placedPeds;
  // --- 3.0.0: editor-placed vehicles with openable doors & cargo (game/game_placedvehs.h) ---
  std::shared_ptr<PlacedVehState> placedVehs;
  // --- 3.0.0 (Pillar 7): mechanical wear/health/thermal, soft-body destruction & Crash-Test mode ---
  VehicleHealth vehicleHealth;
  VehicleHealthModifiers healthModCache;
  std::unique_ptr<VehicleDamageRig> damageRig;
  std::unique_ptr<HealthPanel> healthPanel;
  bool coolingRepairedSinceImpact = false;
  bool tyresRepairedSinceImpact = false;
  VehicleModel* damageAttachedTo = nullptr;
  bool damageWorldAdded = false;
  std::unique_ptr<CrashTestSession> crashTest;
  bool crashTestWorldAdded = false;
  // --- 3.0.0 (Pillar 10): vehicle tuning visual kit ---
  std::unique_ptr<TuningKitRig> tuningKit;
  // --- 3.0.0 (Pillars 8 & 9): Mud/SnowRunner Off-Road & Nürburgring Racing/Drift ---
  std::unique_ptr<Ground> activeGround;
  std::unique_ptr<OffroadSession> offroad;
  std::unique_ptr<OffroadRenderer> offroadView;
  bool offroadWorldAdded = false;
  std::shared_ptr<Group> offroadRigMesh;
  VehicleModel* offroadRigHost = nullptr;
  std::unique_ptr<RacingSession> racing;
  std::unique_ptr<RaceTrackRenderer> raceTrackView;
  bool racingWorldAdded = false;
  // --- 3.0.0: multi-country traffic rules, signage & live border crossing ---
  std::string activeCountryIso = "DE";
  bool countryAnnounced = false;
  void syncCountryAt(double x, double z, bool announce);
  // --- 3.0.0: international border checkpoints (KPP / Customs) ---
  std::unique_ptr<BorderKppSystem> borderKpp;
  std::unique_ptr<BorderKppRenderer> borderKppView;
  bool borderKppDemoPending = false;
  std::string borderKppDemoId;
  // --- 3.0.0 Pro: Engine DevTools & Profiler Suite (F11) and DebugDraw ---
  std::unique_ptr<DevToolsPanel> devTools;
  std::unique_ptr<DebugDraw> debugDraw;
  std::shared_ptr<Fog> savedFog_;
  bool devFogHidden_ = false;
  std::vector<std::pair<std::weak_ptr<Object3D>, bool>> devSavedVis_;
  bool devRenderTreesInit_ = false;
  bool devRenderTreesLast_ = true;
  bool devAudioMuted_ = false;
  struct DevPrevTimes {
    double sim = 0, visuals = 0, scene = 0, mirrors = 0, render = 0, total = 0;
  };
  DevPrevTimes devPrevTimes_;
  bool devPrevTimesInit_ = false;
  // --- 3.0.0 Pro: Frame-by-Frame Crash Destruction Inspector (F12 / Shift+F8) ---
  std::unique_ptr<CrashInspectorSession> crashInspector;
  std::unique_ptr<CrashInspectorPanel> crashInspectorPanel;
  dom::El crashInspectorBtn;
  bool crashInspectCamReady_ = false;
  double crashInspectOrbit_ = 0.0;
  int crashInspectLastComp_ = -1;
};

}  // namespace fs
