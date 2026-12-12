// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/weather.ts @ v1.7.7
/**
 * @file weather.h
 * Precipitation particles, atmospheric fog/sky/lighting modulation, lightning
 * flashes, and wet-road reflection/lamp-glint shading (`WeatherRenderer`,
 * `WeatherField`, `weatherFog`).
 *
 * Architectural role and caller integration:
 *  - Owned by `Outdoors::view` (`src/game/outdoors.h`, `outdoors.cpp`), which
 *    mounts `group` (containing both `rain_` and `snow_` instanced meshes) into
 *    the main scene, calls `attachSky(skyParts(app.sky))`, chains
 *    `addWetness(material)` onto road (`"ground"`) and road-marking (`"paint"`)
 *    tile materials after `SeasonLook::patch()`, and calls `update(camera, dt, w)`
 *    once per frame.
 *  - `Game` (`src/game/game_beams.cpp`) calls `setGlints(list, sheen)` each frame
 *    with up to `GLINTS` (12) nearby nocturnal light sources (player headlights,
 *    nearest streetlamps, and traffic lamps) to cast stretched vertical reflections
 *    across wet asphalt and puddles.
 *  - `Game` calls `setShelter(vehicleRoot, cabinBox)` so GPU precipitation skips
 *    falling inside the player's vehicle interior.
 *
 * Precipitation rendering (`WeatherField`):
 *  - Rain and snow are each a single instanced quad `Mesh` with zero per-particle
 *    CPU iteration per frame. Every instance holds a static `vec4 aSeed` encoding
 *    normalized position in a camera-following toroidal volume (`30x18x30 m` rain,
 *    `24x14x24 m` snow) plus a random scalar splitting particles into 3 fall-speed
 *    classes (`0.85`, `1.00`, `1.15`).
 *  - Double-precision modulo wrapping on the CPU (`advance()`) keeps shader
 *    coordinates small anywhere in the world; the vertex shader stretches each
 *    quad along its camera-relative motion vector (`uVel - uCamVel`) and culls
 *    particles inside the shelter OBB in unit-cube space.
 *
 * Non-destructive Sky/Fog/Lighting coupling:
 *  - `Kept` and `KeptColor` detect external updates from `Sky::setSun()` or
 *    `applySettings()` vs. `WeatherRenderer`'s own last write, preserving clear-sky
 *    baselines automatically and restoring them cleanly on `attachSky(nullptr)` /
 *    `dispose()`.
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>

#include "engine/engine.h"
#include "game/weather.h"

namespace fs {

class Sky;

/** 'low' | 'medium' | 'high' | 'ultra' | 'nomercy' */
using WeatherQuality = std::string;

/**
 * Maximum concurrent raindrop instance count for a graphics quality preset
 * (`"primitive"`, `"verylow"`, `"low"`, `"medium"`, `"high"`, `"ultra"`, `"nomercy"`).
 * Snow capacity is scaled to 60% (`SNOW_SHARE`) because snowflakes are larger.
 * Unrecognized presets fall back to `"medium"` (3000).
 */
int WEATHER_PARTICLES(const WeatherQuality& quality);

/**
 * Exponentially smoothed atmospheric and precipitation visual state computed by
 * `WeatherRenderer::update()` from the raw `WeatherState` (`game/weather.h`).
 */
struct WeatherLook {
  /** Smoothed meteorological visibility range in metres (interpolated in log space; converted via `weatherFog()`). */
  double visibility = 30000;
  /** Target overcast/mist horizon & fog tint (linear RGB calibrated to clear noon, scaled by live sky luminance). */
  Color fogColor;
  /** Target overcast sky zenith tint (linear RGB calibrated to clear noon). */
  Color zenithColor;
  /** Blend factor `[0, 1]` replacing the clear sky/fog palette with `fogColor` / `zenithColor`. */
  double tint = 0;
  /** Multiplicative attenuation `[0.03, 1]` applied to directional sun intensity (squared for sky-dome sun glow). */
  double sunFactor = 1;
  /** Multiplicative factor `[0.45, 1.45]` applied to hemisphere ambient intensity (higher under bright clouds/snow). */
  double ambientFactor = 1;
  /** Smoothed road wetness `[0, 1]` driving `uFsWet` (wets over `FADE = 2.5 s`, dries 4x slower over `10 s`). */
  double wet = 0;
  /** Instantaneous thunderstorm lightning flash intensity `[0, 1]` (double-peak pulse + exponential decay). */
  double flash = 0;
  /** Normalized raindrop instance ratio `[0, 1]` passed to `rain_->advance()`. */
  double rain = 0;
  /** Normalized snowflake instance ratio `[0, 1]` passed to `snow_->advance()`. */
  double snow = 0;
};

/**
 * Non-owning handles to the mutable `Sky` scene elements modulated by
 * `WeatherRenderer::applySky()`. Populated via `skyParts(Sky&)`.
 */
struct SkyParts {
  std::shared_ptr<Fog> fog;
  LightPtr sun;
  LightPtr hemi;
  /** Sky-dome shader uniforms (`uZenith`, `uHorizon`, `uSunColor`) tinted in place; null disables dome tinting. */
  UniformPtr uZenith, uHorizon, uSunColor;
  /** Sky-dome mesh forwarded to `WaterLook::attachSky()` by `Outdoors`; null if absent. */
  std::shared_ptr<Mesh> dome = nullptr;
};

/** Extract the mutable `SkyParts` bundle from a `Sky` instance (`render/sky.h`). */
SkyParts skyParts(Sky& sky);

/** Linear fog start (`near`, may become negative in heavy fog) and full-opacity end (`far`) distances (metres). */
struct FogRange {
  double near = 0;
  double far = 0;
};

/**
 * Derive linear fog `(near, far)` distances for meteorological `visibility` (m)
 * relative to clear-day baseline `(near, far)`, writing into `out`.
 *
 * When `1.05 * visibility >= far`, the clear-day range is returned unchanged
 * (`f = 1`). Below that threshold (`f = 1.05 * visibility / far < 1`):
 *   `out.far  = far * f`
 *   `out.near = near * f^2 - 0.25 * out.far * (1 - f)^2`
 * Pulling `near` quadratically to and below zero makes dense fog visibly begin
 * immediately ahead of the windscreen instead of leaving a sharp clear bubble.
 */
FogRange& weatherFog(double visibility, double near, double far, FogRange& out);

/**
 * Oriented exclusion volume (typically the player's vehicle cabin/body AABB in
 * `object`'s local frame) inside which rain and snow instances are discarded.
 */
struct WeatherShelter {
  Object3D* object = nullptr;
  /** Exclusion box in `object`'s local coordinate space (padded +5 cm per axis in `onBeforeRender`). */
  Box3 box;
};

/**
 * GPU-instanced toroidal precipitation volume for one particle species (rain or snow).
 *
 * Uses a single `BufferGeometry` with one unit quad (`4` verts, `2` tris) and a
 * per-instance `aSeed` attribute (`divisor = 1`). `advance()` updates only the
 * mesh origin and 3 wrapped drift vectors (`uShift[3]`) on the CPU; all particle
 * wrapping, flutter, shelter clipping, and velocity-aligned motion-streak
 * billboarding execute in `PARTICLE_VERT`.
 */
class WeatherField {
 public:
  struct Uniforms {
    UniformPtr uBox = uniform(Vector3());
    UniformPtr uShift = uniform(std::vector<float>(9, 0.0f));
    UniformPtr uCamLocal = uniform(Vector3());
    UniformPtr uVel = uniform(Vector3());
    UniformPtr uCamVel = uniform(Vector3());
    UniformPtr uExposure = uniform(0.04);
    UniformPtr uRadius = uniform(0.003);
    UniformPtr uPixel = uniform(0.001);
    UniformPtr uTime = uniform(0.0);
    UniformPtr uFlutter = uniform(0.0);
    UniformPtr uShelter = uniform(Matrix4());
    UniformPtr uShelterOn = uniform(0.0);
    UniformPtr uColor = uniform(Color(0xffffff));
    UniformPtr uOpacity = uniform(0.3);
  } u;
  std::shared_ptr<Mesh> mesh;
  const Vector3 box;
  /** how many there may be (and are in the geometry) */
  int capacity = 0;

  WeatherField(bool snow, double capacity, const Vector3& box, double camShare, const WeatherShelter* shelter, uint32_t seed);
  WeatherField(const WeatherField&) = delete;
  WeatherField& operator=(const WeatherField&) = delete;
  ~WeatherField();

  /** How many may be drawn at most; a larger number than ever before makes a new geometry (never per frame). */
  void setCapacity(double n);
  /**
   * Move the box with the camera, let the particles fall and drift `step`
   * seconds (velocity of the middle class, m/s), draw `amount` of them.
   */
  void advance(double cx, double cy, double cz, double step, double vx, double vy, double vz, double amount);
  void dispose();

 private:
  GeometryPtr geometry(int n);
  int allocated_ = 0;
  /** the camera's height in the box, as a share of the box's height (more of the box above: it falls from there) */
  const double camShare_;
  /** how far each speed class has fallen and drifted, wrapped to the box */
  std::array<Vector3, 3> drift_;
  const uint32_t seed_;
};

/**
 * Non-destructive scalar interceptor for sky parameters shared with `Sky`.
 *
 * Tracks the last value written by `WeatherRenderer` (`last_`). On each frame,
 * `read(v)` inspects the live sky property `v`: if `v != last_`, an external
 * caller (`Sky::setSun()`, settings change) updated the clear-sky baseline, so
 * `base` adopts `v`; otherwise `base` is reused unchanged. This prevents
 * multiplicative drift across frames and lets `restoreSky()` revert cleanly.
 */
class Kept {
 public:
  double base = 0;
  /** Return the clear-sky baseline, refreshing it if the live value `v` differs from `last_`. */
  double read(double v);
  /** Record `v` as the weather-modulated value just written back to the sky, and return `v`. */
  double wrote(double v);
  /** Clear tracked state so the next `read()` unconditionally captures the live value. */
  void forget() { known_ = false; }

 private:
  double last_ = std::numeric_limits<double>::quiet_NaN();
  bool known_ = false;
};

/** Colour analogue of `Kept` for non-destructive sky/fog/hemisphere tinting. */
class KeptColor {
 public:
  Color base;
  const Color& read(const Color& c);
  void wrote(const Color& c) { last_.copy(c); }
  void forget() { known_ = false; }

 private:
  Color last_;
  bool known_ = false;
};

/**
 * Top-level weather visual controller combining precipitation fields, sky/fog
 * modulation, thunderstorm flashes, wet-road shader patching, and nocturnal
 * lamp reflection glints.
 */
class WeatherRenderer {
 public:
  /** water standing on the roads in the wet (the graphics' weatherFx, 1.7.1: "No mercy"): without it they stay dry to the eye */
  bool roadWater = true;
  /** add this to the scene */
  const std::shared_ptr<Group> group = make<Group>();
  WeatherLook look;
  /** lightning strikes so far (the sound may follow each with thunder) */
  int strikes = 0;

  /** `quality`: the most raindrops at once (WEATHER_PARTICLES has them by graphics quality) */
  explicit WeatherRenderer(double quality = WEATHER_PARTICLES("medium"));
  WeatherRenderer(const WeatherRenderer&) = delete;
  WeatherRenderer& operator=(const WeatherRenderer&) = delete;
  ~WeatherRenderer();

  /** the rain's and the snow's mesh (the group's children) */
  const std::shared_ptr<Mesh>& rainMesh() const { return rain_->mesh; }
  const std::shared_ptr<Mesh>& snowMesh() const { return snow_->mesh; }

  /** the most raindrops in the air at once (snowflakes: 60 % of it) – WEATHER_PARTICLES(quality) */
  int quality() const { return rain_->capacity; }
  void quality(double n);

  /**
   * The vehicle the camera is in or behind: no rain inside `box` (in the
   * object's own frame – e.g. its outline and height, a little more round
   * the cabin).  null: none (on foot).  (The object must stay while it is the shelter.)
   */
  void setShelter(Object3D* object, std::optional<Box3> box = std::nullopt);

  /** The next update shows the weather at once, without fading over (at the start of a drive). */
  void jump() { snapNext_ = true; }

  /**
   * Apply the look to the game's sky every update: fog distances and colour,
   * the sun and the sky light, the dome.  What the game sets there itself
   * (applySettings: fog distances; setSun: colours) is taken as the clear
   * weather's value from then on.  null: give the sky its own values back.
   */
  void attachSky(const SkyParts* sky);

  /**
   * Chain wet-road and nocturnal lamp-glint shading onto a road (`"ground"`)
   * or road-marking (`"paint"`) material (idempotent via `"|fs-wet"` key check).
   *
   * Pipeline stages combined:
   *  1. Pre-baked `...|fs-wet` patch from `render/glsl_gen.cpp`: darkens asphalt
   *     and markings according to `uFsWet`, synthesizes puddles from procedural
   *     noise `fsWetNoise(vFsWetXZ * 0.23)`, and blends Fresnel sky reflection
   *     (`uFsWetSky`).
   *  2. Appended `|fs-glint` GLSL (`GLINT_FRAG`, injected before `opaque_fragment`):
   *     adds puddle-amplified direct-light water sheen (`uFsSheen`) plus stretched
   *     anisotropic Gaussian mirror reflections of up to `GLINTS` (12) nearby lamps
   *     (`uFsGlint`, `uFsGlintColor`).
   */
  void addWetness(Material& material);

  /**
   * Advance all weather visuals by `dt` seconds for the camera at `camera`
   * (world space, metres) toward `state` (`weatherFor()`):
   *  - exponentially smooths `look` (with log-space visibility and 4x slower road drying);
   *  - estimates low-pass-filtered camera velocity (ignoring >50 m teleports) for rain streaks;
   *  - steps thunderstorm lightning scheduling and double-flash waveform;
   *  - advances `rain_` and `snow_` fields with gust-modulated near-ground wind;
   *  - applies fog/light/dome overrides to the attached `Sky` and updates `uFsWet`.
   */
  void update(const Vector3& camera, double dt, const WeatherState& state);

  /** Shared uniforms bound into every material patched by `addWetness()`. */
  const UniformPtr uFsWet = uniform(0.0);
  const UniformPtr uFsWetSky = uniform(Color(0xa0a8b0));

  // --- 2.2.3, issue #6 item 12 (not in 1.7.7): the lights in the wet road ("No mercy": roadWater) ---
  /** Maximum simultaneous world-space lamp sources reflected in the wet-road fragment shader. */
  static constexpr int GLINTS = 12;
  /** One light emitter reflected as a vertical specular streak in wet asphalt/puddles. */
  struct Glint {
    /** World-space position of the bulb/headlight (metres). */
    Vector3 at;
    /** Linear RGB lamp tint. */
    Color color;
    /** Effective intensity weight (0 disables slot; typically 0.9..1.6 scaled by darkness). */
    double bright = 1;
  };
  /**
   * Upload the up to `GLINTS` (12) nearest/brightest nocturnal lights into
   * `uFsGlint` (`vec4(pos, bright)`) and `uFsGlintColor` (`vec3(rgb)`), together
   * with the global nocturnal water-sheen factor `sheen` (`[0, 1]`, driven by
   * `beams->dark()` in `game_beams.cpp`). Unused slots are zeroed out.
   */
  void setGlints(const std::vector<Glint>& list, double sheen);
  const UniformPtr uFsGlint = uniform(std::vector<float>(GLINTS * 4, 0.0f));
  const UniformPtr uFsGlintColor = uniform(std::vector<float>(GLINTS * 3, 0.0f));
  const UniformPtr uFsSheen = uniform(0.0);
  // --- end 2.2.3 ---

  /** Off the scene; the sky gets its own values back; wet materials stay patched but dry. */
  void dispose();

 private:
  /** what the weather is heading for */
  struct Target {
    double rain = 0;
    double fall = 8;
    double exposure = 0.04;
    double radius = 0.0028;
    double opacity = 0.3;
    double snow = 0;
    double windX = 0;
    double windZ = 0;
    double logVis = std::log(30000.0);
    Color fog;
    Color zenith;
    double tint = 0;
    double sun = 1;
    double ambient = 1;
    double wet = 0;
    double storm = 0;
  };
  /** Where the weather is heading: the target of the smoothing. */
  void aim(const WeatherState& s);
  /** Bring the look onto the attached sky. */
  void applySky();
  /** The sky's own values back, as the game last set them. */
  void restoreSky();

  WeatherShelter shelter_;
  std::unique_ptr<WeatherField> rain_;
  std::unique_ptr<WeatherField> snow_;
  Target target_;
  // the smoothed state (what `look` does not show)
  double logVis_ = std::log(30000.0);
  double fall_ = 8;
  double exposure_ = 0.04;
  double radius_ = 0.0028;
  double opacity_ = 0.3;
  double windX_ = 0;
  double windZ_ = 0;
  double storm_ = 0;
  double time_ = 0;
  bool snapNext_ = true;
  struct {
    double x = 0, z = 0;
  } wind_;
  // the camera's velocity
  Vector3 camVel_;
  Vector3 camLast_;
  bool hasCam_ = false;
  // lightning
  std::function<double()> rand_;
  double nextStrike_ = 8;
  double flashT_ = -1;
  // the sky, when attached
  std::optional<SkyParts> sky_;
  bool dome_ = false;
  Kept fogNear_, fogFar_, sunI_, hemiI_;
  KeptColor fogColor_, hemiColor_, zenith_, horizon_, sunColor_;
  FogRange fogOut_;
  Color tmp_;
};

}  // namespace fs
