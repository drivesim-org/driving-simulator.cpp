// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/settings.ts @ v1.7.7
/**
 * User settings, persisted in localStorage – as the JSON the original writes, under its
 * keys: what a player set in 1.7.7 is read here, and what is stored here is read there.
 *
 * The words a setting chooses between ('assist' | 'manual' | 'automatic' …) are kept as the
 * strings they are stored as.
 */
#pragma once

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "game/lessonplaces.h"
#include "game/tourlog.h"
#include "game/vehicles.h"
#include "sim/vehicle/tuning.h"

// What the player set for the voice of one language: audio/voicepick.h (SpeechPref)
#include "audio/voicepick.h"
#include "input/input.h"

namespace fs {

/** 'assist' | 'manual' | 'automatic' */
using Transmission = std::string;
/** a preset of the graphics – or 'custom': the advanced settings chosen one by one ('primitive' | 'verylow' | 'low' | 'medium' | 'high' | 'ultra' | 'nomercy' | 'custom') */
using Quality = std::string;

/** What the graphics presets set – everything but the resolutions, which are settings of their own. */
struct Graphics {
  /** shadows of buildings and vehicles: none, around the vehicle, far around ('off' | 'near' | 'far') */
  std::string shadows = "off";
  /** how far the map is drawn (m) */
  double viewDistance = 0;
  /** how many of the trees and roadside objects are drawn (0 … 1) */
  double propDensity = 0;
  /** buildings with windows, doors and roof tiles (false: plain walls and roofs) */
  bool facades = false;
  /** trees and signs cast shadows */
  bool propShadows = false;
  /** how far the ground beyond the map is drawn – the hills on the horizon (m; 0: not at all) */
  double farView = 0;
  /** the player's vehicles in finer detail, outside and in the cockpit (render/cardetail.ts, render/fleetdetail.ts) */
  bool vehicleDetail = false;
  /** real water: rivers, lakes and ponds with ripples, the sky mirrored and the sun glinting (render/water.ts) */
  bool water = false;
  /**
   * the weather on the vehicle and the roads (1.7.1: only "No mercy" by default) – rain and snow on the windscreen
   * (render/windscreen.ts), water standing on the roads (render/weather.ts), mud on the body (render/dirt.ts) – and the
   * seasons by the date: without it a season "by the date" is summer
   */
  bool weatherFx = false;

  bool operator==(const Graphics&) const = default;
};

/** `GRAPHICS_PRESETS.medium`, `GRAPHICS_PRESETS[quality]`: what each preset of the graphics sets. */
struct GraphicsPresets {
  // (3.0.0: "primitive", below "verylow": 2D ground building footprints without roofs, minimal 2-box cars & stop signposts, zero Poly Haven / experimental models)
  Graphics primitive = {.shadows = "off", .viewDistance = 250, .propDensity = 0, .facades = false, .propShadows = false, .farView = 0, .vehicleDetail = false, .water = false, .weatherFx = false};
  // (2.2.3, issue #6 item 4 – not in 1.7.7: "very low", below "low", for the weakest phones: no trees but a few, a
  //  short view in the haze, plain buildings, no shadows; choosing it also takes the resolutions down – veryLowResolutions)
  Graphics verylow = {.shadows = "off", .viewDistance = 350, .propDensity = 0, .facades = false, .propShadows = false, .farView = 0, .vehicleDetail = false, .water = false, .weatherFx = false};
  // (for weak phones: little to draw, few trees, a short view – the resolutions go down with it: lowResolutions)
  Graphics low = {.shadows = "off", .viewDistance = 500, .propDensity = 0.2, .facades = false, .propShadows = false, .farView = 0, .vehicleDetail = false, .water = false, .weatherFx = false};
  Graphics medium = {.shadows = "near", .viewDistance = 1250, .propDensity = 0.8, .facades = true, .propShadows = false, .farView = 8000, .vehicleDetail = false, .water = false, .weatherFx = false};
  // (3.0.0 WP4: High preset now enables the Sierra Water 3.0.0 engine just like Ultra / No Mercy)
  Graphics high = {.shadows = "far", .viewDistance = 2000, .propDensity = 1, .facades = true, .propShadows = true, .farView = 12000, .vehicleDetail = false, .water = true, .weatherFx = false};
  Graphics ultra = {.shadows = "far", .viewDistance = 3000, .propDensity = 1, .facades = true, .propShadows = true, .farView = 20000, .vehicleDetail = true, .water = true, .weatherFx = false};
  // (1.7.1: "very high" and the weather on the vehicle and the roads, and the seasons – planned to grow, see README)
  Graphics nomercy = {.shadows = "far", .viewDistance = 3000, .propDensity = 1, .facades = true, .propShadows = true, .farView = 20000, .vehicleDetail = true, .water = true, .weatherFx = true};

  /** `GRAPHICS_PRESETS[quality]` – null: there is no such preset ('custom', or a word that is none) */
  const Graphics* find(const std::string& quality) const {
    return quality == "primitive" ? &primitive : quality == "verylow" ? &verylow : quality == "low" ? &low : quality == "medium" ? &medium : quality == "high" ? &high : quality == "ultra" ? &ultra : quality == "nomercy" ? &nomercy : nullptr;
  }
};
inline const GraphicsPresets GRAPHICS_PRESETS{};
inline const std::vector<double> VIEW_DISTANCES = {250, 350, 500, 700, 1000, 1250, 1600, 2000, 2500, 3000};

/** 2.2.3 / 3.0.0: presets for weak devices – "primitive", "verylow", and "low" – which draw simpler models, fewer people, and NEVER Poly Haven / experimental 3D assets. */
inline bool lowGraphics(const std::string& quality) { return quality == "primitive" || quality == "low" || quality == "verylow"; }
/** 3.0.0: "primitive" preset – 2D building footprints on the ground, minimal box cars and stop markers. */
inline bool primitiveGraphics(const std::string& quality) { return quality == "primitive"; }

/**
 * 3.0.0: Effective Poly Haven & new-graphics tier driven by graphics quality preset:
 *  - None:       primitive / verylow / low (never loads Poly Haven or experimental 3D models)
 *  - Selective:  medium (Poly Haven on key roads/terrain/roadside; courtyard buildings stay vector until entered)
 *  - Simplified: high (Full Poly Haven + new 3D models ON by default, strongly simplified LOD/texture resolution)
 *  - Full:       ultra / nomercy (Full Poly Haven + new 3D models ON by default at high detail)
 */
enum class PolyHavenTier { None = 0, Selective = 1, Simplified = 2, Full = 3 };

/**
 * 3.1.0: Effective Progressive Engine 0.2.0 real-time GI lighting tier:
 *  - Off:   primitive / verylow / low / medium (never active)
 *  - High:  balanced multi-bounce GI, soft shadow fade, half-res GTAO/SSGI, contact shadows, physical bloom
 *  - Ultra: full 9-tap Vogel shadows, higher-tap GTAO/SSGI, 7-step contact shadows, richer bloom, FXAA
 */
enum class PeLightingTier { Off = 0, High = 1, Ultra = 2 };

struct PrimitiveResolutions {
  double pixelCap = 0.75;
  double render3d = 0.5;
  const char* mirrors = "off";
  double traffic = 0.35;
};
inline constexpr PrimitiveResolutions PRIMITIVE_RES{};

/**
 * 2.2.3 (issue #6 item 4): what choosing "very low" does beside its graphics – the resolutions of a weak phone (one
 * picture pixel a CSS pixel, 60 % of it for the 3D picture), no mirrors.
 */
struct VeryLowResolutions {
  double pixelCap = 1;
  double render3d = 0.6;
  const char* mirrors = "off";
  /** the traffic and the people on foot: this share of what the setting asks for */
  double traffic = 0.5;
};
inline constexpr VeryLowResolutions VERY_LOW{};

/** A weak device by what the browser tells: four cores or fewer, or 3 GB of memory or less (a phone of the lower end). */
bool lowDevice();

/** the ground beyond the map: off, or so far (m) */
inline const std::vector<double> FAR_VIEWS = {0, 5000, 8000, 12000, 20000, 30000};
/** running on foot (km/h): a jog … a sprint */
inline const std::vector<double> RUN_SPEEDS = {8, 10, 12, 15, 18, 22, 26};
/** the camera a drive starts with: behind the car, or at the driver's eyes ('chase' | 'cockpit') */
using View = std::string;

/**
 * An address a drive begins at: "Am Stadtpark 5, Baunatal", its street, where the house (or the street) is in
 * world coordinates, and whether the house number asked for was found.  (What the search of game/address.h
 * finds – its AddressHit – is this very type.)
 */
struct StartAddress {
  std::string label;
  std::string street;
  double x = 0;
  double z = 0;
  bool exact = false;
};

/** 2 (1.4.0): the map on the vehicle's screen became the default – before, a stored `false` was only the old default */
inline constexpr int SETTINGS_VERSION = 3;

struct Settings : InputSettings {
  /** language code, one of LANGS in src/i18n */
  std::string lang = "en";
  /** a car (class B) or the truck with trailer (class CE) */
  VehicleKind vehicle = "car";
  Transmission transmission = "automatic";
  /**
   * the engine power chosen for each kind of vehicle, in PS (metric horsepower, as German vehicle papers print
   * it); one of its VehicleDef.powers – a kind not listed has the power it comes with
   */
  std::map<VehicleKind, double> powers;
  /** (2.6 lane cars) the real car driven as the car of class B (sim/vehicle/carmodels.h id); empty: the driving-school compact */
  std::string carModel{};
  /** 3.0.0: player-customized German license plate text (e.g. "WOB BG 301"), edited live by clicking the 3D plate. */
  std::string licensePlate = "WOB BG 301";
  /**
   * with keys or pedals on the screen the throttle eases off at the current speed limit.
   * Off by default since 1.7.5: no speed is held back unless the player asks for it – one
   * who wants 150 km/h in a town can have it; the limit roundel still shows when it is passed.
   */
  bool limiter = false;
  /** the autopilot lets the player take over for a moment and drives on to its places when let go (else taking over ends it) */
  bool autopilotAssist = true;
  /** 2.7.0: semi-autopilot driver assist (lane/road keeping + proportional curve & overspeed braking; full autopilot remains separate) */
  bool semiAutopilot = false;
  /** 2.7.3: semi-autopilot assistance level ('minimal' | 'balanced' | 'strong' | 'nearFull') */
  std::string semiAutoLevel = "balanced";
  /** 2.7.3: semi-autopilot 3D road path guide visibility ('always' | 'active' | 'off') */
  std::string semiAutoPath = "always";
  /** 2.7.3: semi-autopilot speed limit rule ('limit' | 'city50' | 'free') */
  std::string semiAutoSpeedRule = "limit";
  /** 2.7.3: semi-autopilot lane discipline ('lane' | 'center') */
  std::string semiAutoLaneRule = "lane";
  /** 2.7.3: semi-autopilot throttle & RPM modulation ('smooth' | 'rare' | 'off') */
  std::string semiAutoThrottle = "smooth";
  /** 2.7.0 / 3.0.0: detailed 3D Blender vehicles & realistic European pedestrians (default ON for high/ultra/nomercy, never on low/verylow/primitive) */
  bool experimentalModels = false;
  /** 3.0.0: true when the user explicitly overrode experimentalModels away from the preset's default */
  bool experimentalModelsSet = false;
  /** 2.7.0: live 3D engine & gearbox cutaway window mode when experimentalModels is on ('shift' | 'always' | 'never') */
  std::string drivetrainView = "shift";
  /** 2.8.0 / 3.0.0: full Poly Haven world mode (default ON for high/ultra/nomercy, selective on medium, never on low/verylow/primitive) */
  bool polyhavenWorld = false;
  /** 3.0.0: true when the user explicitly overrode polyhavenWorld away from the preset's default */
  bool polyhavenWorldSet = false;
  /** 2.8.0: high-quality Poly Haven replacement radius in metres (30 … 250) to keep browser RAM/VRAM bounded */
  double polyhavenRadius = 90;
  /** 3.1.0: Progressive Engine 0.2.0 real-time GI lighting (optional on High / Ultra / No Mercy; never on Medium or below) */
  bool peLighting = false;
  /** 3.1.0: true when the user explicitly overrode peLighting away from the preset's default */
  bool peLightingSet = false;
  /** 3.0.0: trailer tarp state (0 = full tarp, 1 = partial rolled back, 2 = removed open flatbed) */
  int trailerTarp = 0;
  /** 3.0.0: render animated 3D driver inside the vehicle cabin (hands on wheel/shifter/belt, feet on pedals) */
  bool showDriver = true;
  /** 3.0.0: compact vehicle tuning string (engine swap e.g. w8_40, spoiler, widebody, lowProfile, diffuser, exhaust, rideHeight, paint) */
  std::string tuning;
  /** 3.0.0: custom vehicle front/rear emblem & badge tuning (presets + custom 2D/3D blob metadata) */
  EmblemTuning emblem;
  /** 3.0.0: damage & destruction mode ('off' | 'wear' | 'realistic'); default 'wear' (JBeam soft-body crush opt-in; Crash-Test always forces 'realistic') */
  std::string damageMode = "wear";
  /** arcade driving (game/arcadedrive.h): the automatic gearbox, D and R by the pedals, no handbrake, the engine always running – none of it judged */
  bool arcadeDrive = false;
  /** the road physics off (sim/ground.h WorldGround.even): every road and land, in any weather, grips as dry asphalt */
  bool evenRoads = true;
  /**
   * 2.1.3: the fuel simulation (sim/fuel.h, game/serviceworld.h): the engine burns what is in the
   * tank, the reserve lamp lights, an empty tank stops the engine.  Off by default (the playtest of
   * 2.1.2 asked for it as an option): the tank stays as full as the drive began.  1.7.7 always burnt.
   */
  bool fuelSim = false;
  /**
   * the ground flattened (sim/ground.h WorldGround.evenTerrain): a piece of
   * land lies flat as a road – no bumps, no camber – so it rides and grips the
   * same.  The landscape's hills stay (one may still drive up them).
   */
  bool evenTerrain = false;
  /** the main-beam assist: at night the main beam goes on and off by itself (game/beamplay.ts) */
  bool beamAssist = false;
  /** the light of day: the game's fair afternoon always, or the sun as it stands at the time (night at night) ('day' | 'clock') */
  std::string daylight = "day";
  /** the player's key of Tankerkönig for today's fuel prices (empty: typical prices; world/fuelprices.ts) */
  std::string fuelKey;
  /** the weather: the real one where the vehicle is (Open-Meteo), none, or one chosen – and the season: by the date, or one chosen */
  /** 'off' | 'real' | 'cloudy' | 'fog' | 'drizzle' | 'rain' | 'snow' | 'storm' */
  std::string weather = "real";
  /** 'real' | 'spring' | 'summer' | 'autumn' | 'winter' */
  std::string season = "real";
  /** flying by hand with help (sim/autopilot.ts FlightAssist): none, a little (softer stick, balanced turns, no stall), or the most (wings level when let go, too) ('off' | 'light' | 'beginner') */
  std::string flightAssist = "beginner";
  /** music, made as it plays (audio/music.ts): none, a piece now and then, or more often – and how loud (0…1) ('off' | 'quiet' | 'on') */
  std::string music = "off";
  double musicVolume = 1;
  /** how fast one runs on foot (km/h), one of RUN_SPEEDS */
  double runSpeed = 12;
  /** on foot: through one's own eyes, or seen from behind (the camera key switches) ('eyes' | 'behind') */
  std::string footView = "eyes";
  /** how one walks (game/walkmodes.ts): 'auto' – the classic way on a touch screen, as before with keys –, the classic way (stick or W A S D, look by dragging), as before 1.7.0 (pedals and bar, A D turn), or tap to walk ('auto' | 'classic' | 'tank' | 'tap') */
  std::string walkControls = "auto";
  /** a tap (or click) on a place in the 3D picture offers "Teleport here" for a few seconds (ui/worldtap.ts) */
  bool teleportTap = true;
  /** 2.2: the world editor – a tap on the picture also offers "Edit" (game_editor.cpp, docs/EDITOR.md) */
  bool editor = true;
  // --- editor lane C (S5): what "Done" does with a patch, whose patches apply (docs/EDITOR.md 3.7) ---
  /** the patch is handed out as a file and sent to the server (if one is set) / only one of them / asked each time / only kept on the device ('download+server' | 'download' | 'server' | 'ask' | 'device') */
  std::string editorSave = "download+server";
  /** the player's own patches apply while playing */
  bool editorUseMine = true;
  /** a name put into the patches made here ('' none) */
  std::string editorAuthor;
  /** the player agreed to send edits under the licence the server asks for (asked once, before the first upload) */
  bool editorLicenceOk = false;
  // --- end editor lane C ---
  /** developer mode: show which map tiles have several versions, and let a tile be chosen from a part of map-assets (ui/mapversions.ts) */
  bool devMap = false;
  /** where the parts of map-assets come from: the site, the repository over raw.githubusercontent (CORS ok), or a stored map pack ('site' | 'repo' | 'pack') */
  std::string devMapFetch = "repo";
  /** the repository that holds map-assets (owner/repo), for devMapFetch 'repo' */
  std::string devMapRepo = "drivesim-org/driving-simulator.ts";
  /** how much of the parts to keep in memory, in megabytes */
  double devMapRam = 256;
  /** show the loading bar while a part of map-assets is downloaded (netstats + hud setLoadingProgress) */
  bool devMapProgress = true;
  /** the tram the player drives: one unit, two coupled units, or one with a trailer car (sim/rail.ts TramSet: 'single' | 'double' | 'trailer') */
  std::string tramSet = "single";
  /** the main menu: the vehicle large in the 3D picture with icons round it (the default since 1.4.0), rows of cards over the 3D scene, or the simple list of before ('stage' | 'carousel' | 'classic') */
  // (new players get the stage; a list chosen before stays – the rows, 1.3.0's default, become the stage once)
  std::string menuStyle = "stage";
  /** what a tour is to lead along (the map's tour planner) */
  TourPrefs tourPrefs;
  View view = "chase";
  /** how solid the interior is drawn in the cockpit view, 0.2 (see-through) … 1 */
  double cabinOpacity = 1;
  /** where the last drive began: a start point of the map, or an address */
  struct LastStart {
    int spawn = 0;
    std::optional<StartAddress> address;
    /** the tram's: "name|town" */
    std::optional<std::string> tramStop;
    /** the aeroplane's: "field|end" */
    std::optional<std::string> runway;
  };
  LastStart lastStart;
  // (a weak device – few cores or little memory – begins on the low preset: lowDevice)
  Quality quality = "medium";
  /** the graphics as the preset (or the advanced settings) set them */
  Graphics graphics = {.shadows = "near", .viewDistance = 1250, .propDensity = 0.8, .facades = true, .propShadows = false, .farView = 8000, .vehicleDetail = false, .water = false, .weatherFx = false};
  /** size of the interface – menus, HUD – (1 = as designed) */
  double uiScale = 1;
  /** most pixels per CSS pixel the picture is drawn with on a sharp screen (1, 1.5 or 3: as sharp as the screen) */
  double pixelCap = 1.5;
  /** share of those pixels the 3D picture is drawn with (0.5 … 1; less: softer and quicker) */
  double render3d = 1;
  /** off | one mirror per frame | all mirrors every frame ('off' | 'alternate' | 'full') */
  std::string mirrors = "alternate";
  /** 2.6 lane perf (part C): smooth edges – the browser's multisampling of the picture (from the next start of the page on; natively: none yet) */
  bool antialias = true;
  /** 3.0.0: pause 3D world updates & rendering while fullscreen menus (Settings, What's New, Pause, Map) are open */
  bool pause3dInMenus = true;
  /** 3.1.3: allow screen auto-rotation in the main menu on mobile (default false: stays steady in landscape; map/navigator always auto-rotate) */
  bool menuAutoRotate = false;
  /** 3.1.3: render 3D trees semi-transparent so signs, roads and buildings behind canopies stay visible */
  bool transparentTrees = false;
  /** 3.1.3: clicking/tapping any 3D tree while driving opens a quick height adjuster for all trees (default ON) */
  bool clickTreeHeight = true;
  /** 3.1.3: global height multiplier for all 3D trees (0.25 … 2.5, default 1.0) */
  double treeHeightScale = 1.0;
  /** show the current speed limit and the next priority sign in the HUD */
  bool hudRules = true;
  /** small timers over the traffic lights near by (a tap switches the light on; not in lessons and tests) */
  bool signalTimers = true;
  /** small labels over the queues in the traffic near by: how long, how many cars, the wait (not in lessons and tests) */
  bool queueLabels = true;
  /** show the engaged gear in the instrument cluster */
  bool hudGear = true;
  /** spoken instructor (browser speech synthesis) */
  bool voice = false;
  double volume = 0.7;
  /** per language: the voice chosen ('' = the best there is), rate and pitch (audio/voicepick.h) – none until the settings have been stored once */
  std::optional<std::map<std::string, SpeechPref>> speech;
  /** traffic density 0 … 1 */
  double traffic = 0.6;
  double drawDistance = 1300;
  /**
   * Reality view: which street-level imagery services may be asked for
   * pictures of the place the car is at.  All off until the player says so –
   * a request tells the service the player's IP address and the place.
   */
  struct Reality {
    bool panoramax = false;
    bool kartaview = false;
    bool mapillary = false;
    std::string mapillaryToken;
    /**
     * aerial photographs of the land survey under the maps – the big one, the corner one, the car's screen (on since
     * 1.4.0; 2.0: off until switched on – they come from the states' and EOX's servers, which learn the area looked
     * at; 2.3: on again by default – the picture the map is asked for, issue #4 item 6)
     */
    bool aerial = true;
  };
  Reality reality;
  /**
   * Driving controls on the screen (steering bar, pedals, buttons):
   * 'auto' shows them while the screen is being touched and hides them as soon
   * as a keyboard is used; 'on' / 'off' force them.
   */
  std::string touchControls = "auto";
  /** how solid the on-screen controls are drawn, 0.15 … 1 */
  double touchOpacity = 0.55;
  /**
   * steer by tilting the phone (DeviceOrientation; ui/tiltsteer.ts): turned left/right
   * turns the vehicle instead of the on-screen steering bar.  Off unless the player asks
   * for it – a phone without the sensors, or in a pocket, must not steer.
   */
  bool tiltSteer = false;
  /** short reminder of the keys while standing or crawling (keyboard only) */
  bool keyHints = true;
  /** show how many pictures a second are drawn (FPS) in a corner of the screen */
  bool showFps = false;
  /** 3.1.6: optional anonymous performance diagnostics log (off by default; numeric timings/counters only, no device/OS/GPS/location data) */
  bool perfLog = false;
  /**
   * a button for full screen: beside the ⋯ button on a touch screen (the top bar has one for the
   * mouse).  Off: only the one inside the ⋯ sheet (issue #4 item 3).
   */
  bool fullscreenButton = true;
  /**
   * the back button (the phone's, or Escape in the browser) asks before it leaves the drive (issue #4
   * item 2).  Off: it leaves without asking.
   */
  bool confirmBack = true;
  /**
   * at the edge of the loaded map, ask whether to keep driving into the region that lies next (issue
   * #4 item 10).  Off: nothing is asked there.
   */
  bool edgePrompt = true;
  /** begin each drive on foot beside the vehicle: walk round it, get in */
  bool startOutside = false;
  /** when the game starts, ask the browser where the player is: on the map, the drive begins there (2.3: on by default – issue #4 item 5) */
  bool startHere = true;
  /** "place precisely": a drive at an address or a place chosen begins at that very place, not in the lane of the nearest road */
  bool placeExact = false;
  /** in the driver's seat: the map on the vehicle's own screen (where it has one) instead of the corner */
  bool mapOnScreen = true;
  /** the map: '' the site's, else the id of a map stored in this browser from files (world/mappack.ts) */
  std::string mapPack;
  /** the region: '' the site's own map, else the id of a region in map-assets (world/regions.ts) – loaded instead of the site's map */
  std::string region;
  /** 3.0.0: optional user world seed override for Poly Haven building/tree distribution (0 = automatic deterministic seed from region) */
  int worldSeed = 0;
  /** 2.0: the region has been chosen once – by the player, or by the first start's guess from the IP address (firstRegionByIp):
   *  an empty `region` is then the site's own map, chosen, and the guess is not made again */
  bool regionAsked = false;
  /** a tap on the vehicle's screen in the driver's seat: the big map, or the map back in the corner of the HUD (another tap: on the screen again) ('bigmap' | 'minimap') */
  std::string screenTap = "bigmap";
  /** when a zoomed view (on foot, in the driver's seat) goes back by itself once let go (input/camzoom.ts ZoomRelease: 'auto' | 'release' | '3' | '6' | '12' | 'never') */
  std::string zoomRelease = "auto";
  /**
   * The inside rear-view mirror (ui/hudmirror.ts): in the car, moved along the
   * windscreen's top as on a rail (`shift`, m to the right) – or taken off into
   * the HUD, its middle at (fx, fy) of the screen; `size`: larger or smaller.
   */
  struct InsideMirror {
    /** 'car' | 'hud' */
    std::string mode = "car";
    double shift = 0;
    double size = 1;
    double fx = 0.5;
    double fy = 0.09;
  };
  InsideMirror insideMirror;
  /** where the driving lessons begin (game/lessonplaces.h): the start place as before, a random fitting place of the town, or one in the district chosen */
  LessonPlaceMode lessonPlace = "start";
  /** the player was asked once where the lessons are to take place */
  bool lessonPlaceAsked = false;
  /** the district chosen for the lessons (lessonPlace 'area'); null: the home town */
  std::optional<LessonArea> lessonArea;
  /** the lessons are watched: the autopilot drives them, the instructor says what it does (game/lessonwatch.ts) – chosen at each lesson's start */
  bool lessonWatch = false;
  /** the computations that have a WebAssembly twin (src/wasm/kernels.ts – tiles, the quickest way): 'auto' in WebAssembly where the browser has it, 'off' in JavaScript only */
  std::string wasm = "auto";
  /** the Fahrsim Baunatal server the player chose (net/client.ts: accounts, progress, photos, playing together) – '' none: the game needs none */
  std::string server;
  /** what the stored settings were written by (SETTINGS_VERSION): older ones are brought up to date once, in merge */
  int version = SETTINGS_VERSION;

  /**
   * What was stored with the settings and is no setting this version knows (a later version's): its name
   * and its value as JSON.  It is kept and stored again, as the original keeps what it does not know.
   */
  std::vector<std::pair<std::string, std::string>> unknown;
};

/**
 * 3.0.0: Effective Poly Haven world tier from quality preset + optional explicit user toggle.
 * Low / Very Low / Primitive NEVER load Poly Haven textures or models.
 */
inline PolyHavenTier effectivePolyHavenTier(const Settings& s) {
  if (lowGraphics(s.quality)) return PolyHavenTier::None;
  if (s.quality == "high") return (s.polyhavenWorldSet && !s.polyhavenWorld) ? PolyHavenTier::None : PolyHavenTier::Simplified;
  if (s.quality == "ultra" || s.quality == "nomercy") return (s.polyhavenWorldSet && !s.polyhavenWorld) ? PolyHavenTier::None : PolyHavenTier::Full;
  if (s.quality == "medium") {
    if (s.polyhavenWorldSet) return s.polyhavenWorld ? PolyHavenTier::Full : PolyHavenTier::None;
    return PolyHavenTier::Selective;
  }
  if (!s.polyhavenWorld) return PolyHavenTier::None;
  return s.graphics.vehicleDetail ? PolyHavenTier::Full : PolyHavenTier::Simplified;
}

/**
 * 3.0.0: Effective detailed 3D vehicles & European people switch.
 * ON by default for High / Ultra / No Mercy; NEVER active on Low / Very Low / Primitive.
 */
inline bool effectiveExperimentalModels(const Settings& s) {
  if (lowGraphics(s.quality)) return false;
  if (s.quality == "high" || s.quality == "ultra" || s.quality == "nomercy") return s.experimentalModelsSet ? s.experimentalModels : true;
  if (s.quality == "medium") return s.experimentalModelsSet ? s.experimentalModels : false;
  return s.experimentalModels;
}

/** 3.0.0: Effective high-quality Poly Haven replacement radius (m), simplified on Medium/High vs Ultra/No Mercy. */
inline double effectivePolyHavenRadius(const Settings& s) {
  const double base = std::clamp(s.polyhavenRadius, 30.0, 250.0);
  const PolyHavenTier tier = effectivePolyHavenTier(s);
  if (tier == PolyHavenTier::None) return 30.0;
  if (tier == PolyHavenTier::Selective) return std::min(base, 55.0);
  if (tier == PolyHavenTier::Simplified) return std::min(base, 65.0);
  return base;
}

/** 3.1.0: True when the current graphics preset allows enabling Progressive Engine 0.2.0 real-time GI lighting. */
inline bool peLightingEligible(const Settings& s) {
  if (s.quality == "high" || s.quality == "ultra" || s.quality == "nomercy") return true;
  if (s.quality == "custom") return s.graphics.shadows != "off";
  return false;
}

/**
 * 3.1.0: Effective Progressive Engine 0.2.0 real-time GI lighting tier from graphics preset + optional user toggle.
 *  - Off:   primitive / verylow / low / medium (never active)
 *  - High:  default ON on high (toggleable off in Settings)
 *  - Ultra: default ON on ultra / nomercy (toggleable off in Settings)
 *  - Custom (when shadows != "off"): opt-in via peLighting checkbox (High, or Ultra with vehicleDetail)
 */
inline PeLightingTier effectivePeLightingTier(const Settings& s) {
  if (!peLightingEligible(s)) return PeLightingTier::Off;
  if (s.quality == "high") return (s.peLightingSet && !s.peLighting) ? PeLightingTier::Off : PeLightingTier::High;
  if (s.quality == "ultra" || s.quality == "nomercy")
    return (s.peLightingSet && !s.peLighting) ? PeLightingTier::Off : PeLightingTier::Ultra;
  if (!s.peLighting) return PeLightingTier::Off;
  return s.graphics.vehicleDetail ? PeLightingTier::Ultra : PeLightingTier::High;
}

/**
 * 3.0.0: Effective pixel-density cap (pixelCap) per graphics preset.
 * On high presets and below, cap at 1.0 (native 1920x1080 instead of 2880x1620 on 150% DPI screens),
 * preserving the user's choice on ultra / nomercy / custom.
 */
inline double effectivePixelCap(const Settings& s) {
  if (s.quality == "primitive") return std::min(s.pixelCap, PRIMITIVE_RES.pixelCap);
  if (s.quality == "verylow" || s.quality == "low" || s.quality == "medium" || s.quality == "high")
    return std::min(s.pixelCap, 1.0);
  return s.pixelCap;
}

/**
 * 3.0.0: Effective WebGL2 MSAA: disable 4x MSAA by default on high presets and below
 * (severe iGPU bandwidth penalty in WebGL2); on ultra / nomercy / custom
 * preserve the user's s.antialias setting.
 */
inline bool effectiveWebglAntialias(const Settings& s) {
  if (!s.antialias) return false;
  return s.quality == "ultra" || s.quality == "nomercy" || s.quality == "custom";
}

/** 3.0.0: Sanitize damageMode ('off' | 'wear' | 'realistic', unknown -> 'wear'). */
inline std::string sanitizeDamageMode(const std::string& mode) {
  return (mode == "off" || mode == "wear" || mode == "realistic") ? mode : std::string("wear");
}

/** 3.0.0: Effective damage & destruction mode (Crash-Test always uses 'realistic' JBeam destruction). */
inline std::string effectiveDamageMode(const Settings& s, bool crashTestActive) {
  if (crashTestActive) return "realistic";
  return sanitizeDamageMode(s.damageMode);
}

/**
 * The settings as the game comes: the struct's own values – with the first of the browser's
 * languages that the simulator speaks, and less to draw on a weak device (lowDevice).
 * Worked out when first asked for (the original: when the page loads).
 */
const Settings& DEFAULT_SETTINGS();

/**
 * The settings put back to their defaults ("Reset settings"), except what is
 * the player's own rather than a choice: the language, where the last drive
 * began, the map stored from files, the keys typed in (Tankerkönig,
 * Mapillary) and the answers already given to the game's questions.
 */
Settings resetSettings(const Settings& s);

/** Are there settings of an earlier visit (has this browser played before)? */
bool playedBefore();

Settings loadSettings();

/** false: this browser keeps nothing (private window, storage switched off) */
bool saveSettings(const Settings& s);

}  // namespace fs
