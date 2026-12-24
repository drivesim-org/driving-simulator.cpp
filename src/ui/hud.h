// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/hud.ts @ v1.7.7
/**
 * Menus and the in-game HUD (plain DOM, no framework).
 *
 * One class, as in the original; its functions are spread over hud.cpp (the
 * display while driving), hud_menu.cpp (the main menu, pause, result, log,
 * news …), hud_settings.cpp (the settings and the table of the controls) and
 * hud_touch.cpp (the on-screen controls, the key reminder).
 *
 * What the original's Hud shows of parts that are not in 2.0.0 (docs/STATUS.md,
 * "Later") is left out here, and so are the public functions that serve only those
 * parts:
 *
 * (2.4, lane p: the developer map modes – showAssetProgress, setAssetProgress, hideAssetProgress,
 * setTileVersions, onTileVersion – are translated: hud_devmap.cpp.)
 *
 * Where the Hud itself would open such a part, a hook of the original's name stands
 * in its place, empty until the part is there (see "hooks" below): the arcade panel,
 * the version picker, the map packs.  A menu entry whose part is not there is not shown.
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/task.h"
#include "game/address.h"
#include "game/faultlog.h"
#include "game/settings.h"
#include "game/vehicles.h"
#include "sim/vehicle/tuning.h"
#include "i18n/index.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "sim/rules.h"
#include "ui/fuelgauge.h"
#include "ui/loading_details.h"
#include "ui/signinfo.h"
#include "ui/hudlayout.h"
#include "ui/notices.h"
#include "ui/viewbuttons.h"
#include "world/lanes.h"
#include "world/types.h"
#include "world/world.h"

namespace fs {

struct SemiAutoState;
struct VehicleHealth;
class Input;
class MiniMap;
/** ui/carousel.ts: the vehicle chosen in the menu of rows and where it would start */
struct MenuPreview;
/** game/replay.ts: a note of the instructor on the timeline of a replay */
struct ReplayNote;
/** ui/arcade.ts: what the arcade panel sets */
struct ArcadeHost;

/** the weathers and seasons one may choose, and the names of each */
inline const std::vector<std::string> WEATHER_CHOICES = {"real", "off", "cloudy", "fog", "drizzle", "rain", "snow", "storm"};
inline const std::vector<std::pair<std::string, std::string>> WEATHER_KEYS = {{"real", "weatherReal"},       {"off", "weatherOff"},   {"cloudy", "weatherCloudy"}, {"fog", "weatherFog"},
                                                                              {"drizzle", "weatherDrizzle"}, {"rain", "weatherRain"}, {"snow", "weatherSnow"},     {"storm", "weatherStorm"}};
inline const std::vector<std::string> SEASON_CHOICES = {"real", "spring", "summer", "autumn", "winter"};
inline const std::vector<std::pair<std::string, std::string>> SEASON_KEYS = {{"real", "seasonReal"}, {"spring", "seasonSpring"}, {"summer", "seasonSummer"}, {"autumn", "seasonAutumn"}, {"winter", "seasonWinter"}};

struct HudState {
  double speedKmh = 0;
  double rpm = 0;
  /** engine speed at which the bar is full (a truck's diesel turns a third as fast as a car's engine) */
  std::optional<double> rpmMax = std::nullopt;
  std::string gear;
  /** km/h; 0 = no limit; -1 = unknown */
  double limit = 0;
  /** the limit is one of a sign with a time on it: what its panel says ("22–6 h") – shown under the roundel ('': it is not) */
  std::string limitWhen;
  int zone = 0;
  /** the next junction (as the rule monitor tells it: RuleContext.junction) */
  std::optional<RuleContext::Junction> junction = std::nullopt;
  std::string navText;
  std::string navSub;
  int navArrow = 0;
  /** a turn is announced (so a notice must not hide it) */
  bool navActive = false;
  std::string tip;
  /** what tapping the tip does on a touch screen: a key code ('' = nothing) */
  std::string tipAction;
  bool showDash = false;
  /** on foot beside the vehicle: no dashboard strip, no reminder of the driving keys */
  bool onFoot = false;
  /** the autopilot is driving the vehicle by itself (a demo or a tour): a stop button is offered */
  bool autopilotDriving = false;
  /** 2.7.0 / 2.7.2: semi-autopilot status pill + live zoomed schematic trajectory radar (empty when off) */
  std::string semiAutoText;
  bool semiAutoActive = false;
  const SemiAutoState* semiAutoState = nullptr;
  /** 2.7.0: live 3D engine & gearbox cutaway PiP frame & telemetry header (active with experimentalModels) */
  std::string drivetrainText;
  bool drivetrainVisible = false;
  int drivetrainW = 0;
  int drivetrainH = 0;
  int drivetrainRight = 14;
  int drivetrainBottom = 148;
  /** no reminder of the driving keys (the tram, the aeroplane) */
  bool noKeyHints = false;
  /** (the port's, 2.1.3) where the aeroplane's autopilot flies to: marked on the map, with the course line to it (none: nothing) */
  std::optional<std::array<double, 2>> flyTarget;
  /** … and the radius it circles it at (m) */
  double flyRadius = 0;
  // --- 2.6 lane c ---
  /** riding a line (game/lineride.h): its course on the corner map (x, z, …; a NaN pair lifts the pen), its colour, where the trip's stops stand, the next one's place among them */
  std::shared_ptr<const std::vector<float>> rideCourse;
  std::string rideColour;
  std::shared_ptr<const std::vector<std::array<double, 2>>> rideStops;
  int rideNext = -1;
  // --- end 2.6 lane c ---
  int indicator = 0;
  bool hazard = false;
  bool blinkOn = false;
  bool handbrake = false;
  /** the car is being driven against the handbrake */
  bool handbrakeWarn = false;
  bool seatbelt = false;
  bool engineOn = false;
  bool lights = false;
  int points = 0;
  int faults = 0;
  double x = 0;
  double z = 0;
  double yaw = 0;
  /** how full the tank is (0 … 1; none: a vehicle without one) and whether the reserve is reached (game/serviceworld.ts) */
  std::optional<double> fuel = std::nullopt;
  bool fuelLow = false;
  /** 2.1.3: is the fuel simulation on (the gauge's tooltip says so)? */
  bool fuelSim = false;
  // --- v223/b: the score tells how long the drive has taken and leads to its replay (issue #6 item 2) ---
  /** how long the drive has taken so far (s; < 0: not known) */
  double driveSecs = -1;
  // --- end v223/b ---
  // --- v212/tramhud (the port's: 1.7.7 shows a car's dashboard and buttons in the tram – issue #1) ---
  /** the tram: no gearbox, seat belt, engine speed or tank – `gear` is its controller's notch; its buttons are those a tram has */
  bool rail = false;
  /** 3.1.6: tram reverse shunting direction & door open state for always-visible touch controls */
  bool tramReverse = false;
  bool tramDoorsOpen = false;
  /** the vehicle may be turned round now (F3, game.ts canTurnAround) – else "Turn around" is greyed out */
  bool turnable = true;
  /** 3.0.0: live component wear & health state for instrument-cluster warning lamps (null when N/A, e.g. tram/plane/on-foot) */
  const VehicleHealth* health = nullptr;

  // --- 3.0.0 multiplayer: live remote players on the corner map + racing/drift leaderboard ---
  struct RemotePlayer {
    std::string id;
    std::string name;
    double x = 0;
    double z = 0;
    double yaw = 0;
    std::string paint;
    double speedKmh = 0;
  };
  std::vector<RemotePlayer> remotePlayers;
  struct RaceStandingItem {
    std::string name;
    bool isPlayer = false;
    bool isRemote = false;
    int lap = 1;
    double metric = 0;
    std::string deltaText;
  };
  bool raceActive = false;
  bool raceDrift = false;
  std::vector<RaceStandingItem> raceStandings;
  bool onlineActive = false;
};

/** An end of a runway an aeroplane may take off from. */
struct RunwayChoice {
  /** "Flughafen Kassel (EDVK)", "09" */
  std::string field;
  std::string end;
  double x = 0;
  double z = 0;
  double yaw = 0;
};

/** A stop the tram may start at (a place of the stops of the map). */
struct TramStopChoice {
  std::string name;
  std::string town;
  double x = 0;
  double z = 0;
};

struct StartRequest {
  std::string mode;
  int spawn = 0;
  /** start at this address instead of one of the car parks */
  std::optional<AddressHit> address = std::nullopt;
  /** the tram: start at this stop */
  std::optional<TramStopChoice> stop = std::nullopt;
  /** the aeroplane: start at this end of a runway */
  std::optional<RunwayChoice> runway = std::nullopt;
};

/** What the buttons of the replay bar do. */
struct ReplayBar {
  std::function<void()> toggle;
  std::function<void(double seconds)> step;
  std::function<void()> speed;
  std::function<void(double t)> seek;
  std::function<void()> camera;
  std::function<void()> exit;
};

/** What the replay bar shows: where the replay stands, how fast, which view. */
struct ReplayState {
  double t = 0;
  double start = 0;
  double end = 0;
  bool playing = false;
  double speed = 1;
  /** 'behind' | 'driver' | 'free' */
  std::string camera = "behind";
};

struct ResultSummary {
  std::string title;
  bool exam = false;
  bool passed = false;
  std::vector<Violation> log;
  int points = 0;
  double distanceKm = 0;
  double minutes = 0;
  /** more to show under the summary (the crane's tasks as they went: game/craneplay.ts) – empty: nothing */
  dom::El extra;
  /** 2.1.3 (issue #2 item 5): the drive was ended by the player ("End the drive") and can go on where it was – a "Continue" button */
  bool canContinue = false;
};

class Hud {
 public:
  Hud(const dom::El& root, Settings& settings, World& world);
  ~Hud();
  Hud(const Hud&) = delete;
  Hud& operator=(const Hud&) = delete;

  /** `(key, vars?) => string`: a text in the player's language, as the panels of other files take it */
  using T = std::function<std::string(const std::string& key, const TrParams& vars)>;

  /** full screen and hiding the display (ui/viewbuttons.ts) */
  std::optional<ViewButtons> view;

  /** the arcade mode's panel: another moment, faster time (set by the game for free drives; null: none) */
  ArcadeHost* arcade = nullptr;
  /** the clock in the HUD was tapped: the game pauses and shows the arcade panel */
  std::function<void()> onArcade = [] {};
  /** 3.0.0: Pause & Menu launchers for Crash-Test, Tuning Garage, Mud/SnowRunner Off-Road, Nürburgring Racing/Drift & Instant Repair */
  std::function<void()> onCrashTest = nullptr;
  std::function<void()> onTuning = nullptr;
  std::function<void()> onOffroad = nullptr;
  std::function<void()> onRacing = nullptr;
  std::function<void()> onHealth = nullptr;
  std::function<void()> onRepair = nullptr;
  /** after the vehicle went up in flames: the button for a new one */
  std::function<void()> onNewVehicle = [] {};
  /** free drive: the pause menu offers to jump to an address */
  bool canTeleport = false;
  /** fetches the address list when somebody starts typing an address */
  std::function<Task<AddressIndex*>()> loadAddresses = []() -> Task<AddressIndex*> { co_return nullptr; };
  std::function<void(const StartRequest& req)> onStart = [](const StartRequest&) {};
  std::function<void()> onResume = [] {};
  std::function<void()> onQuit = [] {};
  /** watch the drive again (null: nothing recorded yet) */
  std::function<void()> onReplay = nullptr;
  // --- v223/b (issue #6 item 2): the score clicked or tapped while driving – the game pauses and plays the replay (null: no replay) ---
  std::function<void()> onScoreReplay = nullptr;
  /** "Drive so far: 12:34" and the replay hint, for the score's hover and its tap (`replay`: a replay can be watched) */
  std::string scoreTip(double driveSecs, bool replay) const;
  /** The score's second line (`.score-more`): shown on hover, or after a first tap on a touch screen. */
  static std::string driveTimeText(double secs);
  /** A tap on the score (`box`: the HUD's or the pause panel's): with keys and a mouse `go` at once; with a finger the first tap opens the second line. */
  void scoreTapped(const dom::El& box, const std::function<void()>& go);
  // --- end v223/b ---
  /** the menu of rows: the vehicle chosen and where it would start, for the scene behind (null: the simple menu, no vehicle shown) */
  std::function<void(const MenuPreview* p)> onMenuPreview = [](const MenuPreview*) {};
  /** the reality view (null: there is none – its tile of the pause menu is not shown) */
  std::function<void()> onReality = nullptr;
  /** get out of the vehicle (offered in the pause menu while it stands) */
  std::function<void()> onGetOut = nullptr;
  /** the faults of this and of earlier drives (set by the game) */
  FaultLog* faultLog = nullptr;
  /**
   * The gearbox of the vehicle that is being driven, where it is not the one
   * of the settings: the truck's is automatic, and so is the car's on a
   * demonstration drive.  (The key reminder goes by it, and the touch clutch
   * shows only where there is one to press.)
   * `hud.gearbox = v` of the original is `hud.gearbox(v)`.
   */
  const std::optional<Transmission>& gearbox() const { return _gearbox; }
  void gearbox(std::optional<Transmission> v);
  /** open the full-screen map */
  std::function<void()> onMap = [] {};
  /** plan a demonstration drive (opens the map with its panel for that) */
  std::function<void()> onDemo = [] {};
  /** end a free drive and show its result */
  std::function<void()> onFinish = [] {};
  /** a free drive is running (it has no destination that would end it) */
  bool canFinish = false;
  /** 2.1.3: go on with a drive whose result is shown (ResultSummary::canContinue) – where it was, as it was */
  std::function<void()> onContinue = [] {};
  std::function<void()> onPause = [] {};
  std::function<void(const AddressHit& a)> onTeleport = [](const AddressHit&) {};
  /** where the vehicle is (for the search for addresses: what lies near comes first) */
  std::function<std::optional<AddressIndex::Near>()> where = []() -> std::optional<AddressIndex::Near> { return std::nullopt; };
  std::function<void()> onSettingsChanged = [] {};
  /** License plate text changed in the settings UI: the game persists and refreshes the 3D plates. */
  std::function<void(const std::string& next)> onLicensePlateChanged = nullptr;
  /** the tilt steering was switched (ui/tiltsteer.ts): asked for from the toggle's gesture (iOS asks permission there) */
  std::function<Task<void>(bool on)> onTiltSteer = [](bool) -> Task<void> { co_return; };
  /** "Connect a joystick" was pressed (issue #4 item 1): WebHID asks for the device (a user gesture) */
  std::function<Task<bool>()> onHidConnect = []() -> Task<bool> { co_return false; };
  /** the autopilot's stop was pressed: take over / end the drive the autopilot was doing (game.ts endDemo) */
  std::function<void()> onStopAutopilot = [] {};
  /** "Account / server" in the settings and "Play together" in the pause menu (net/online.ts; null: not offered) */
  std::function<void(std::function<void()> back)> onAccount = nullptr;
  std::function<void()> onTogether = nullptr;
  /** 3.0.0: quick-chat / quick-emote button pressed in the in-drive multiplayer bar */
  std::function<void(const std::string& text)> onOnlineEmote = nullptr;
  /** 3.0.0: show/hide the in-drive multiplayer quick-emote bar */
  void setOnlineActive(bool on);
  /** G4 (2.5): the players' changes the map has taken, credited in "About" – the hook fills `into` when the server answers (null: none) */
  std::function<void(dom::El into)> aboutCredits = nullptr;
  // --- 2.6 lane t --- (the Poly Haven look: its switch among the graphics settings, its credits in "About")
  std::function<void(dom::El into)> settingsLook = nullptr;
  std::function<void(dom::El into)> aboutLook = nullptr;
  // --- 2.8.0: Full Poly Haven world status readout in Settings -> Graphics ---
  std::function<std::string()> polyhavenWorldStatus = nullptr;
  // --- lane t: end ---
  /** 2.1.2: "Report a map problem" in the pause menu (null: not offered) */
  std::function<void()> onMapReport = nullptr;
  std::vector<Lane*> routeLanes;
  /** Phase 2 Seamless All-Germany: flat [x0, z0, x1, z1, ...] corridor polyline from Tier-1 BackboneRouter for minimap/GPS display. */
  std::vector<float> backboneRouteLine;

  /** the player's arrangement of the HUD's parts (ui/hudlayout.ts) – see `layout` at the end of the class */

  const Lang& lang() const { return settings.lang; }

  // ---------------------------------------------------------------- overlays
  /** The ends of the runways (from the map): the start points of the aeroplane. */
  void setRunways(std::vector<RunwayChoice> list);

  /** The stops trams call at (from the map): the start points of the tram. */
  void setTramStops(std::vector<TramStopChoice> list);

  /** A panel of another part of the game in the place of the menus (an empty El: none) – the server's (ui/netpanels.ts). */
  void showPanel(const dom::El& node);

  bool menuOpen() const { return static_cast<bool>(overlay); }
  /** True when a non-transparent modal menu (Settings, What's New, Pause, Blog, etc.) covers the 3D view. */
  bool opaqueOverlayOpen() const { return overlay && overlay.isConnected() && !overlay.hasClass("clear") && !loadingActive(); }

  void showLoading(const std::string& text);

  /** How far the loading is (0 … 1): the bar of the loading screen fills, and says so in per cent. */
  void setLoadingProgress(double share);

  /** Rich loading telemetry: update one subsystem chip (engine/terrain/roads/landmarks/vehicles/transit). */
  void setLoadingSubsystem(const std::string& key, double share, const std::string& detail);

  /** Rich loading telemetry: set the human-readable active stage line and switch stage timing. */
  void setLoadingStage(const std::string& stage);

  /** Rich loading telemetry: feed live GPU renderer / FPS / queue / cache telemetry to the drawer. */
  void setLoadingTelemetry(const std::string& gpu, double fps, int activeRequests = -1, double cacheRatio = -1.0);

  /** Rich loading telemetry: update live pending road/tile/network blocker lines for the drawer & stall reports. */
  void setLoadingDiagnostics(const std::string& diag);

  /** Plain-text debug report for the current loading run (for clipboard copy & console logging). */
  std::string loadingReport() const;

  /** Open the loading telemetry drawer programmatically (e.g. when a loading stall occurs). */
  void openLoadingDrawer();

  /** Whether a loading screen is currently shown and connected. */
  bool loadingActive() const { return loadingDom.overlay && loadingDom.overlay.isConnected(); }

  /** Behind the menu of rows: how far the surroundings of the start place are loaded (null: done). */
  void setMenuLoading(std::optional<double> share);

  /**
   * (the port's, 2.1.3) The loading screen says why the surroundings do not come, under its bar, and offers ways on
   * (buttons: their texts and what they do).  An empty text takes it away again.
   */
  void loadingStuck(const std::string& text, const std::vector<std::pair<std::string, std::function<void()>>>& actions);
  /** counts the loading screens shown: a new one is a new loading (game_drive.cpp loadWatch) */
  int loadingRun = 0;

  void showError(const std::string& text);

  void showMenu(const std::vector<SpawnJson>& spawns);

  /** Draw the main menu anew (a start place was chosen from outside it: the player's location). */
  void redrawMenu();

  /** The map opened from the main menu: the drive is to begin at this place of it (the tram at the stop, the aeroplane at the runway nearest to it). */
  void menuStartAt(const SpawnJson& spot);

  void showSettings(std::function<void()> back);

  void showControls(std::function<void()> back);

  /** What each version brought ("What's new"), newest first. */
  void showNews(std::function<void()> back);

  /** Dynamic multilingual in-game blog (ui/blog.h). */
  void showBlog(std::function<void()> back);

  void showAbout(std::function<void()> back);
  void showMyMaps(std::function<void()> back);

  void showIntro(const std::string& title, const std::string& text, std::function<void()> go);

  void showPause();

  /** 3.0.0 (Pillar 7): Interactive Crash-Test setup dialog (obstacle, vehicle speed, obstacle speed, launch/stop). */
  void showCrashTest(std::string obstacle, double vehSpeedKmh, double obsSpeedKmh, bool running,
                     std::function<void(std::string, double, double)> launch, std::function<void()> stop, std::function<void()> back);

  /** What the player is told before a crash test begins (game/crashtest.h: crashTestPlan, and what stands in the way). */
  struct CrashTestBrief {
    std::string obstacle;
    /** the vehicle is launched (true), or stands and is run into (false) */
    bool vehicleMoves = true;
    double speedKmh = 70;
    /** how far ahead the obstacle is put (m) */
    double obstacleDist = 44;
    /** the free ground the test needs (m) */
    double space = 48;
    /** something stands in that ground, this far away (m); < 0: nothing was found */
    double blockedAt = -1;
  };
  /**
   * Asked before a crash test begins: what will happen, how much room it takes and whether something is in the
   * way – and then: start, or put the vehicle another way round first (`reposition`: back into the drive).
   */
  void showCrashTestConfirm(const CrashTestBrief& brief, std::function<void()> go, std::function<void()> reposition,
                            std::function<void()> back);

  /** 3.0.0 (Pillar 10): Interactive Vehicle Tuning Garage (W8 4.0L swap, ECU stages, spoiler, widebody, low-profile alloys, diffuser, exhaust, coilovers, paint, emblems). */
  using EmblemUploadFn = std::function<Task<std::string>(Bytes bytes, std::string filename, std::string mime)>;
  EmblemUploadFn onUploadEmblem2d;
  EmblemUploadFn onUploadEmblem3d;
  void showTuning(TuningSpec cur, double basePowerPs, std::function<void(const TuningSpec&)> apply, std::function<void()> back);

  /** 3.0.0 (Pillar 8): Mud / SnowRunner Off-Road Mode setup (map, 4x4/6x6/8x8 rig, launch/exit). */
  void showOffroad(std::string curMap, std::string curRig, bool running,
                   std::function<void(std::string, std::string)> launch, std::function<void()> stop, std::function<void()> back);

  /** 3.0.0 (Pillar 9): Nürburgring Racing & Drift Mode setup (Circuit/Drift, laps, AI bots, launch/exit). */
  void showRacing(bool isDrift, int laps, int bots, bool running,
                  std::function<void(bool, int, int)> launch, std::function<void()> stop, std::function<void()> back);

  /** Free drive: put the car in front of an address. */
  void showTeleport();

  void showResult(const ResultSummary& r);

  /**
   * The log of faults: every fault of this and of earlier drives, newest
   * first, each with its explanation and the rule to read up.
   */
  void showLog(std::function<void()> back);

  /**
   * The bar of a replay, at the foot of the screen (the middle stays free for
   * the picture): the clock and the note of the instructor at that moment,
   * the timeline with a mark for each note (a tap jumps to just before it),
   * and the buttons – back, play, on, how fast, which view, done.
   * (`notes` are kept by the caller for as long as the bar is shown.)
   */
  void showReplay(ReplayBar bar, const std::vector<ReplayNote>& notes, const ReplayState& state);
  /** The bar as the replay stands now (only what changed is written). */
  void updateReplay(const ReplayState& s);
  void hideReplay();

  void hideOverlay();

  // --------------------------------------------------------------------- HUD
  /** One thing to choose (setChoices). */
  struct Choice {
    std::string id;
    std::string label;
  };

  /**
   * Things to choose from while the vehicle stands (class CE: what is done on
   * foot around truck and trailer; the street-name block above says what is
   * asked).  An empty list takes the panel away.
   * May be called every frame: the panel is rebuilt only when the list changes.
   */
  void setChoices(const std::vector<Choice>& items, std::function<void(const std::string& id)> pick, bool asked = false);

  void setHudVisible(bool v);

  /** A fault or hint of the rule monitor: shown in the block of the street name (`seconds`: 5.5 for a hint, else 8). */
  void toast(const Violation& v);
  void toast(const Violation& v, double seconds);

  void message(const std::string& title, const std::string& sub = "");

  void clearNotices();

  /** The world's moment in the HUD (null: the real one – nothing shown). */
  void setClock(const std::optional<std::string>& text);

  // --- v213/b: what a road sign means (2.1.3, issue #2 item 10) ---
  /** a sign of the HUD was tapped (its catalogue number): the game looks up its name and shows its card */
  std::function<void(const std::string& code)> onSignInfo = [](const std::string&) {};
  /** The card of a sign (ui/signinfo.h) in the right-hand part of the screen; the same sign again closes it. */
  void showSignInfo(const SignInfoText& info, std::function<void()> onMap = nullptr);
  /** the card (made with the HUD) */
  std::unique_ptr<SignInfoCard> signCard;
  /** the signs the HUD shows now: of the right of way, the limit, the zone (none: no sign there) */
  std::optional<std::string> prioSign, limitSign, zoneSign;
  /**
   * The wiper stalk's place as a lamp beside the speed (off: none) – "int",
   * "1", "2" under a wiper sign.  Without a dashboard (null) it is hidden.
   */
  void setWipers(const std::optional<std::string>& mode);

  /** The vehicle went up in flames (true) – the button for a new one – or there is one again (false). */
  void setWrecked(bool on);

  /** on foot the pause menu offers following the real position (liveOffer), which is on or off (liveOn) */
  bool liveOffer = false;
  bool liveOn = false;
  std::function<void()> onLiveLocation = [] {};

  /** another vehicle chosen in the pause menu: the game puts it where the player is */
  std::function<void(const VehicleKind& kind)> onChangeVehicle = [](const VehicleKind&) {};

  /** The vehicles to change to, by their names – the one driven now marked. */
  void showVehiclePicker();

  /** The arcade panel (over the paused drive). */
  void showArcade();

  /**
   * Pictures a second, measured by the game; a negative number hides the
   * display.  `tris` is how many triangles the last picture drew, shown beside
   * it when the display is on (issue #4 item 4); negative: no count shown.
   */
  void setFps(double fps, double tris = -1);

  void update(const HudState& s, double now);

  /**
   * The vehicle's screen the map is drawn on instead of the corner of the
   * picture (the car's centre display, seen from the driver's seat) – null:
   * the map is in the corner.  `drawn` is told after each picture.
   */
  struct Screen {
    Canvas canvas;
    std::function<void()> drawn;
    /** (the port's, 2.1.3) metres shown: 1 as the car's screen, less to show more (the aeroplane's moving map) */
    double zoom = 1;
  };
  std::optional<Screen> screen;

  // ------------------------------------------------------- on-screen controls
  /**
   * Steering bar, pedals and buttons for driving with the fingers.  They are
   * always built and shown only in touch mode (see setInputMode).
   *
   * Left thumb: steering, indicators.  Right thumb: pedals, gears, handbrake.
   * Everything else is behind "⋯".  The middle of the screen stays free.
   */
  void attachInput(Input& input);

  /** Fingers or keys ('touch' | 'keys')?  Shows the on-screen controls or the key reminder. */
  void setInputMode(const std::string& mode);

  /** the full-screen button beside the ⋯ button (touch screens): shown when the setting asks for it (issue #4 item 3) */
  void refreshFsButton();

  // ------------------------------------------------------------------- hooks
  // Parts of the game that are not in 2.0.0: each hook has the name of what the original
  // calls there and is empty until that part is translated.

  /** ui/arcade.ts arcadePanel: the panel for `arcade` */
  std::function<dom::El(ArcadeHost& host)> arcadePanel = nullptr;
  /** ui/versionpicker.ts playVersionButton (an empty El: the site has not that version) and versionSettings (`when`: a moment given as ISO text, written for the reader) */
  std::function<dom::El(const std::string& version, const T& t)> playVersionButton = nullptr;
  std::function<dom::El(const T& t, std::function<std::string(const std::string& iso)> when)> versionSettings = nullptr;
  /** ui/mappacks.ts mapPackSettings */
  std::function<dom::El(Settings& s, const T& t, const std::string& locale)> mapPackSettings = nullptr;

  // --- 2.4 (lane p): the developer mode's map parts (hud_devmap.cpp; settings: devMap) ---
  /** a version of the tile the player stands on, as the game worked it out (world/partcache.h versionsOfTile) */
  struct TileVersionItem {
    std::string label;
    bool loaded = false;
    int n = 0;
  };
  /** Begin showing the progress of a download of map assets (a part of map-assets): a small bar in the corner (off: devMapProgress). */
  void showAssetProgress(const std::string& title);
  /** How far a download has got (0 … 1; the bytes so far beside it). */
  void setAssetProgress(double share);
  /** The download finished (or failed): the bar goes. */
  void hideAssetProgress();
  /** The tile the player stands on (`key`, or '' off a versioned tile): the corner label shows when it has several versions – and only then. */
  void setTileVersions(const std::string& key, const std::vector<TileVersionItem>& versions);
  /** a version chosen from the label's list: the part to load, 'now' | 'next' */
  std::function<void(const std::string& tile, int part, const std::string& when)> onTileVersion = nullptr;
  /** (for the tests) the tile the corner label is for ('' none), the bar is shown */
  const std::string& tileLabelFor() const { return tileLabelKey_; }
  bool assetBarShown() const { return static_cast<bool>(assetBar_.box); }
  // --- end lane p ---

 private:
  const dom::El root;
  Settings& settings;
  World& world;
  dom::El overlay;
  // (what buildHud makes comes before `hud`, which is made by it – see the constructor)
  dom::El navArrow;
  dom::El navText;
  dom::El navSub;
  dom::El navBox;
  dom::El choiceBox;
  bool navLong = false;
  dom::El choiceBtn;
  std::string choiceKey;
  std::function<void(const std::string& id)> choicePick = [](const std::string&) {};
  dom::El roundel;
  std::string roundelText;
  Ctx2D ruler;
  Canvas rulerCanvas;
  dom::El zone;
  dom::El prio;
  /**
   * Notices (faults, hints) take the place of the street name; if several are
   * current, the gravest one shows.
   */
  NoticeBoard notices;
  dom::El navExtra;
  dom::El navMeta;
  std::shared_ptr<const Notice> noticeShown;
  dom::El dash;
  dom::El dashV;
  dom::El lampBrake;
  dom::El lampBelt;
  /** the wiper stalk's place (setWipers): made the first time it is asked for */
  dom::El lampWipers;
  /** the fuel gauge of the dashboard strip (ui/fuelgauge.ts) */
  std::unique_ptr<FuelGauge> fuelGauge;
  /** 3.0.0: instrument-cluster vehicle health warning lamps (clickable -> opens HealthPanel) */
  dom::El hlampsBox;
  dom::El hlampCoolant;
  dom::El hlampOil;
  dom::El hlampBrake;
  dom::El hlampEngine;
  dom::El hlampTyre;
  dom::El hlampAirbag;
  dom::El dashG;
  dom::El dashRpm;
  dom::El indL;
  dom::El indR;
  dom::El tip;
  std::string tipAction;
  dom::El score;
  /** (v223/b) the score's two lines: the faults and points, and – on hover or a first tap – the drive's time and the replay */
  dom::El scoreNow;
  dom::El scoreMore;
  std::string scoreMoreText;
  Canvas mapCanvas;
  /** the corner map's box (`.hud .map`) */
  dom::El mapBox;
  /** the corner map's photographs, looking round on it and moving it (minimap.ts) */
  std::unique_ptr<MiniMap> mini;
  dom::El fpsBox;
  /** the touch sheet's starter, and in its place while the engine runs: switching it off */
  dom::El starterBtn;
  dom::El engineOffBtn;
  /** the world's moment when the arcade mode set another one or runs the time faster (a tap opens the arcade panel) */
  dom::El clockBox;
  std::string clockText;
  dom::El wreckBtn;
  /** 3.0.0: in-drive multiplayer quick-emote bar and live race/drift leaderboard card */
  dom::El onlineBar;
  dom::El raceBoard;
  bool onlineBarShown = false;
  std::string raceBoardKey;
  /** the autopilot's stop in the ⋯ sheet (shown while the autopilot drives) */
  dom::El autoStopItem;
  /** 2.7.0 / 2.7.2: semi-autopilot live status pill + zoomed schematic trajectory radar */
  dom::El semiAutoBox;
  dom::El semiAutoRadarBox;
  Canvas semiAutoRadarCanvas;
  double semiAutoRadarDrawnAt = -1;
  std::string semiAutoShown;
  /** 2.7.0: live 3D engine & gearbox cutaway frame & caption overlay */
  dom::El drivetrainBox;
  dom::El drivetrainCap;
  std::string drivetrainShown;
  dom::El keysBox;
  std::string keysFor;
  Input* input = nullptr;
  /** 'touch' | 'keys' */
  std::string mode = "keys";
  std::unordered_map<std::string, dom::El> lit;
  dom::El moreBox;
  std::optional<HudState> last;
  double lastDom = 0;
  double lastMap = 0;
  std::string lastPrio;
  std::optional<Transmission> _gearbox;
  dom::El clutchPedal;
  /** the full-screen button beside the ⋯ button (touch screens; issue #4 item 3) */
  dom::El fsBtn;
  // --- v212/tramhud ---
  /** the tram is driven (HudState::rail): what a tram has not is hidden */
  bool railNow = false;
  /** "Turn around" may be used (HudState::turnable) */
  bool turnableNow = true;
  /** the touch controls a tram has not: the seat belt, ignition, lights, hazard lights, back to the road, the gears */
  std::vector<dom::El> notForRail;
  /** 3.1.5/3.1.6: rail-only controls (main touch reverse/doors buttons + ⋯ sheet doors/reverse/pantograph) */
  std::vector<dom::El> onlyForRail;
  /** 3.1.6: dedicated touch buttons for tram reverse (KeyR) & doors (KeyG) kept in sync with live tram state */
  dom::El tramRevBtn;
  dom::El tramDoorsBtn;
  dom::El tramRevMoreBtn;
  dom::El tramDoorsMoreBtn;
  /** "Turn around" in the ⋯ sheet */
  dom::El turnBtn;
  /** the engine speed's bar in the dashboard strip */
  dom::El dashRpmBox;
  /** shows or hides what a tram has not (railNow) */
  void showRail();
  /** keeps .view-btns hidden over overlays and touch HUD (also where CSS :has() is unsupported) */
  void syncViewButtons();
  /** the stops trams call at, by town and name – null until the map's list of stops is read */
  std::optional<std::vector<TramStopChoice>> tramStops;
  /** draws the menu again (while it is open) */
  std::function<void()> menuRedraw = nullptr;
  /** the ends of the runways of the map's airfields – null until they are read */
  std::optional<std::vector<RunwayChoice>> runways;
  struct LoadingBar {
    dom::El bar;
    dom::El pct;
  };
  std::optional<LoadingBar> loadingBar;
  loading::LoadingDom loadingDom;
  loading::LoadingState loadingState;
  double loadStartMs = 0.0;
  double loadLastBytes = 0.0;
  double loadLastSampleMs = 0.0;
  std::string loadingGpu;
  double loadingFps = 0.0;
  int loadingActiveReq = 0;
  double loadingCacheRatio = 0.0;
  bool loadingStageExplicit = false;
  std::unordered_set<std::string> loadingExplicitSubsystems;
  void refreshLoadingDom();
  /** the largest share shown on the loading screen, and behind the menu, since each loading began */
  double loadShown = 0;
  double menuShown = 0;
  bool choiceAsked = false;
  /** what the texts of the HUD itself were last written as (so that the page is touched only when they change) */
  std::string fpsText;
  std::string scoreText;
  std::string tipText;
  /** the HUD itself (made by buildHud, after everything above) */
  dom::El hud;
  /** the replay's bar (null: none shown) and the instructor's notes on its timeline */
  struct ReplayBox {
    dom::El root;
    dom::El play;
    dom::El speed;
    dom::El cam;
    dom::El time;
    dom::El note;
    dom::El range;
    dom::El marks;
    std::string shown;
  };
  std::optional<ReplayBox> replayBox;
  const std::vector<ReplayNote>* replayNotes = nullptr;
  // 2.4 (lane p): the developer mode's bar and corner label (hud_devmap.cpp)
  struct AssetBar {
    dom::El box, bar, pct;
  } assetBar_;
  dom::El tileLabel_, tileLabelText_;
  std::string tileLabelKey_;
  std::vector<TileVersionItem> tileVersions_;
  void hideTileLabel();
  void openTileVersions();
  void confirmTileVersion(const std::string& tile, const TileVersionItem& v);
  /** the settings' part of the developer mode (the map tab) */
  void devMapSettings(const dom::El& target);

 public:
  /** the player's arrangement of the HUD's parts (ui/hudlayout.ts) */
  HudLayout layout;

  // --- what the HUD shows now (for the tests; the SDL window paints the page itself – platform/native/pageview) ---
  /** what update() was last given (none: nothing driven yet) */
  const std::optional<HudState>& lastState() const { return last; }
  /** the notice shown in the street name's place now (null: none) */
  const std::shared_ptr<const Notice>& noticeNow() const { return noticeShown; }
  /** the corner map, as update() draws it */
  const Canvas& cornerMap() const { return mapCanvas; }
  /** the HUD is shown (setHudVisible) */
  bool hudShown() const { return hud && hud.style("display") != "none"; }
  /** root `.hud` container (used to mount live HUD sub-widgets such as HealthPanel's Mini-HUD) */
  dom::El hudRoot() const { return hud; }
  /** the driver's input the on-screen controls feed (attachInput; null before) */
  Input* inputNow() const { return input; }
  /** the touch controls' opacity (settings.touchOpacity) */
  double touchOpacity() const { return settings.touchOpacity; }

 private:
  std::string t(std::string_view key, const TrParams& p = {}) const;
  /** `(k, v) => this.t(k, v)`, for the panels of other files */
  T tFn() const;
  double fitRoundel(const std::string& text);
  void setOverlay(const dom::El& node);
  /** The main menu in rows of cards over the 3D scene (ui/carousel.ts). */
  void showCarousel(const std::vector<SpawnJson>& spawns);
  /** The main menu as a stage: the vehicle large in the 3D picture, icons round it (ui/stage.ts). */
  void showStage(const std::vector<SpawnJson>& spawns);
  /** A learning mode (ui/learn.ts): the theory exam, the sign trainer, spotting dangers, the lesson log, or their overview ('hub' | 'exam' | 'signs' | 'danger' | 'log'). */
  void showLearn(const std::string& screen, std::function<void()> back);
  struct LearnMode {
    std::string id;
    std::string title;
    std::string desc;
    std::string icon;
    std::function<void()> run;
  };
  /** The learning modes as the menus list them (the "Learn" group). */
  std::vector<LearnMode> learnModes(std::function<void()> back);
  dom::El languagePicker(std::function<void()> redraw, bool inRow = false);
  Task<void> pickLanguage(std::string code, std::function<void()> redraw);
  /** Key caps for the keys with these codes, as printed on the player's keyboard. */
  std::vector<dom::El> keycaps(const std::vector<std::string>& codes);
  dom::El ruleNode(const std::string& id);
  dom::El buildHud();
  void drawMap(const HudState& s, const Canvas& c, double zoom = 1);
  void drawSemiAutoRadar(const HudState& s);
  /** The short reminder of the keys, depending on the gearbox chosen. */
  std::vector<dom::El> keyReminder();
};

}  // namespace fs
