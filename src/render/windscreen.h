// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/windscreen.ts @ v1.7.7
/**
 * @file windscreen.h
 * Cockpit windscreen raindrop refraction, water-film blur, snow accumulation,
 * dry-wipe grime streaks, and animated wiper-blade overlay (`WindscreenView`,
 * `findGlass`).
 *
 * Architectural role and caller integration:
 *  - Driven once per frame from `Game` (`src/game/game_frame.cpp`, immediately
 *    AFTER `app.render(mainFocus)`) whenever `settings.graphics.vehicleDetail`
 *    and `settings.graphics.weatherFx` are active on non-aircraft vehicles.
 *  - Pairs directly with the engine-independent `Windscreen` / `Wipers` grid
 *    simulation in `src/game/wipers.h` (`48 x 24` cells tracking water `film`,
 *    `snow`, `dirt`, `smear`, `drops`, and per-cell wipe-generation counters `gen`).
 *  - Exposes `blindFor` (continuous seconds driving at > 2 m/s with > 60% view
 *    obscuration) which `game_frame.cpp` uses to issue the `"noView"` driving-rule
 *    violation after 4 seconds.
 *
 * Rendering strategy and depth/render-order design:
 *  - Geometry (`findGlass`): builds a thin curved (for `PlayerCar` from `CarShell`)
 *    or flat pane (for trams, trucks, buses, tractors, cranes) inset `INSET = 14 mm`
 *    toward the cabin interior inside the vehicle's windscreen opening. Placing
 *    it slightly behind the exterior glass lets A-pillars, dashboard, steering
 *    wheel, and driver hands depth-occlude it properly (`depthTest = true`,
 *    `depthWrite = false`, `renderOrder = 20`, after exterior rain at `10` and
 *    vehicle glass at `5`).
 *  - Clean background capture (`keepPicture`): to refract and blur the world
 *    behind the windscreen without recursively re-blurring last frame's raindrops
 *    or wiper arms, `frame()` hides the overlay mesh after the main pass and
 *    renders the clean world into a dedicated full-resolution `offscreen_` target
 *    (only while `obscured > 0.002` or wipers are running) for the next frame's
 *    shader to sample via `uBg`.
 *  - Color-space alignment: `offscreen_` stores linear HDR values while the
 *    windscreen material sets `toneMapped = false`; the fragment shader wraps
 *    `uBg` lookups in `sRGBTransferOETF()` to match the original sRGB calibration.
 */
#pragma once

#include <memory>
#include <optional>
#include <vector>

#include "engine/engine.h"
#include "game/wipers.h"

namespace fs {

class VehicleModel;
class Renderer;

/**
 * Vehicle-local windscreen overlay mesh geometry paired with its physical span
 * `(width, height)` in metres along the glass surface (used to map UV `[0, 1]^2`
 * to real metric coordinates for procedural droplet sizing and wiper arm arcs).
 */
struct GlassShape {
  GeometryPtr geometry;
  double width = 0;
  double height = 0;
};

/**
 * Derive or locate the cockpit windscreen geometry for `model` in `model.root`
 * coordinates. Returns `std::nullopt` for open/unsupported vehicles (e.g.
 * motorcycles and aircraft canopies).
 *
 * Discovery paths:
 *  - `PlayerCar`: crowned curved sheet derived analytically from `CarShell`.
 *  - `"tram cab"`: fixed front window opening between cab pillars.
 *  - Other vehicles (truck/bus/tractor/crane): largest thin front `GLASS()` mesh
 *    ahead of `model.eye` spanning eye height.
 */
std::optional<GlassShape> findGlass(VehicleModel& model);

/** Per-frame simulation, environmental, and render inputs supplied by `Game` (`game_frame.cpp`). */
struct WindscreenFrame {
  Renderer* renderer = nullptr;
  /** World scene and main camera used by `keepPicture()` to capture the clean scene behind the glass. */
  Scene* scene = nullptr;
  Camera* camera = nullptr;
  /** Active player vehicle model (null detaches the overlay mesh). */
  VehicleModel* model = nullptr;
  /** True when high-detail vehicle + weather FX are enabled (false disables and detaches). */
  bool detail = false;
  /** True only when viewing from the driver's seat (hides mesh and skips uploads/capture outside cockpit). */
  bool cockpit = false;
  /** Simulation delta time in seconds (`0` while paused/outside drive state). */
  double dt = 0;
  /** Normalized precipitation intensities (`rainIntensity`, `snowIntensity` from `game/weather.h`). */
  double rain = 0;
  double snow = 0;
  /** Ambient air temperature in degrees Celsius (controls snow sticking vs. melting). */
  double temperature = 0;
  /** Road wetness `[0, 1]` governing dirty road-spray accumulation at speed. */
  double roadWet = 0;
  /** World-space wind vector components (m/s, direction the wind blows toward). */
  double windX = 0;
  double windZ = 0;
  /** True while the engine is running, activating interior defroster melting/drying. */
  bool heater = false;
  /** True while the player holds the washer jet control. */
  bool washer = false;
  /** Ambient daylight scale `[0, 1]` (`hemi->intensity / 1.2`) tinting snow, grime, and drop caustics at night. */
  double light = 1;
  /** 3.2.0 (PE 0.3.0): Optional 512x256 linear RGBA8 laminated PVB fracture map (R=crack, G=nx, B=ny, A=PVB hole). */
  TexturePtr crackTex;
  /** Laminated windscreen spiderweb crack intensity `[0, 1]` from `VehicleDamageRig`. */
  double crackIntensity = 0.0;
  /** Driver sight-zone fracture obscuration `[0, 1]` merged into `blindFor` (`noView` rule). */
  double crackObscuration = 0.0;
};

/**
 * Manages the per-vehicle windscreen weather mesh, `48 x 24` simulation state
 * textures, off-screen refraction capture, and persistent wiper-stalk mode.
 */
class WindscreenView {
 public:
  /** Current wiper stalk position (`"off"`, `"intermittent"`, `"normal"`, `"fast"`), preserved across vehicle swaps. */
  WiperMode mode = "off";
  /** Active CPU grid simulation (`game/wipers.h`) for the attached vehicle, or null when detached. */
  std::unique_ptr<Windscreen> screen;
  /** Continuous duration (seconds) spent driving > 2 m/s in cockpit with > 60% windscreen obscuration. */
  double blindFor = 0;

  WindscreenView();
  WindscreenView(const WindscreenView&) = delete;
  WindscreenView& operator=(const WindscreenView&) = delete;
  ~WindscreenView();

  /** Advance the wiper stalk (`off -> intermittent -> normal -> fast -> off`) and sync `screen`. */
  WiperMode cycle();
  /** Current driver-zone visibility loss in `[0, 1]` (0 when detached/disabled). */
  double obscured() const;
  /**
   * Step the windscreen simulation, upload state textures/wiper uniforms, and
   * capture the clean off-screen background for the next frame's blur/refraction.
   *
   * Must be called immediately after `app.render()` so `model->root->matrixWorld`
   * is current and the main backbuffer has already been drawn. Returns the
   * estimated forward vehicle speed (m/s) derived from frame-to-frame root motion.
   */
  double frame(const WindscreenFrame& f);
  /** Accessor for the attached overlay `Mesh` (null when detached; used by tests). */
  const std::shared_ptr<Mesh>& glassMesh() const { return mesh_; }
  /** Detach the mesh and release the shader material, data textures, and off-screen render target. */
  void dispose();

 private:
  /** Swap vehicle attachment: tears down any previous mesh/simulation and builds one via `findGlass()`. */
  void attach(VehicleModel* model);
  /** Pack `Windscreen`'s `48 x 24` float arrays into RGBA8 `stateTex_` and R8 `genTex_` and mark dirty. */
  void upload(const Windscreen& s);
  /** Hide `mesh_` and render the clean world scene into `offscreen_` for next frame's `uBg` blur/refraction. */
  void keepPicture(Renderer& renderer, Scene& scene, Camera& camera);

  VehicleModel* model_ = nullptr;
  std::shared_ptr<Mesh> mesh_;
  /** `48 x 24` RGBA8 linearly-filtered state map: R=film, G=snow, B=dirt+smear, A=drops density. */
  TexturePtr stateTex_;
  /** `48 x 24` R8 nearest-filtered wipe-generation counter so wiped cells re-seed procedural droplets cleanly. */
  TexturePtr genTex_;
  /** 1x1 intact RGBA8 fallback bound to `uCrack` when no laminated crack texture is active. */
  TexturePtr emptyCrackTex_;
  /** Full-viewport linear off-screen target holding the windscreen-free world render for `uBg`. */
  RenderTargetPtr offscreen_;
  MaterialPtr material_;
  /** Shader uniform bindings shared across vehicle attachments. */
  struct Uniforms {
    UniformPtr uState, uGen;
    UniformPtr uBg = uniform(TexturePtr());
    /** Physical glass dimensions `(width, height)` in metres. */
    UniformPtr uSize = uniform(Vector2(1, 1));
    /** Backbuffer resolution `(w, h)` in pixels for screen-space `gl_FragCoord / uRes` sampling. */
    UniformPtr uRes = uniform(Vector2(1, 1));
    /** `1.0` once `offscreen_` contains a valid frame, `0.0` before capture or after resize. */
    UniformPtr uHaveBg = uniform(0.0);
    UniformPtr uLight = uniform(1.0);
    /** Cumulative running-drop advection offset `(flow.x, flow.y)` in metres (wrapped mod 50 m). */
    UniformPtr uFlow = uniform(Vector2());
    /** Share of droplets currently streaking/running under airflow `[0, 1]`. */
    UniformPtr uRun = uniform(0.0);
    /** Wiper arms 0 and 1 packed as `(pivotX, pivotY, angleRad, outerRadiusOr0WhenParked)`. */
    UniformPtr uArm0 = uniform(Vector4());
    UniformPtr uArm1 = uniform(Vector4());
    /** Inner blade start radii `(arm0.rIn, arm1.rIn)` separating bare wiper arm from rubber blade. */
    UniformPtr uIn = uniform(Vector2());
    /** 3.2.0 (PE 0.3.0): Laminated PVB fracture texture & active crack blend level `[0, 1]`. */
    UniformPtr uCrack;
    UniformPtr uCrackLevel = uniform(0.0);
  } u_;
  double lastCrackObscuration_ = 0.0;
  Vector3 lastPos_;
  bool havePos_ = false;
};

}  // namespace fs
