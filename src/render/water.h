// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/water.ts @ v1.7.7
/**
 * @file water.h
 * Procedural terrain/far-view water surface shading (`WaterLook`) and dynamic
 * wheel-wading splash/wake particle rendering (`WaterSpray`).
 *
 * Architectural role and pipeline integration:
 *  - `Outdoors` (`src/game/outdoors.h`, `outdoors.cpp`) owns one `WaterLook`,
 *    binds it to `Sky`'s sky dome (`attachSky`), chains `water.patch(mat, target)`
 *    after `SeasonLook::patch()` for `"terrain"` and `"far"` tile materials,
 *    toggles `enabled(gx.water)` when graphics settings change (`game.cpp`), and
 *    advances ripple phase via `water.update(dt)` every frame.
 *  - `Wading` (`src/game/wading.h`) owns a `WaterSpray` (`capacity = 600`),
 *    mounts `spray.points` into the scene, computes shoreline depth from the
 *    cover map using `WATER_DROP` as the bank step-down, and emits ballistic
 *    wheel splash droplets and surface wake foam particles each frame (both
 *    during live driving and replay playback).
 *
 * Water surface shader math (pre-baked in `render/glsl_gen.cpp`, captured from
 * the TypeScript shader patch chain via `tools/glsl/weather.mjs`):
 *  - Cover-map classification: `fsWtrMask(c) = smoothstep(0.02, 0.07, c.b - c.g)
 *    * step(c.r + 0.05, c.b)` isolates blue water texels (or far vertex colours).
 *  - Bank step-down (`terrain` vertex shader): lowers water vertices vertically
 *    by `WATER_DROP` (`0.15 m`) matching `game/wading.h`'s physics bed drop.
 *  - Shoreline depth & absorption (`terrain` fragment shader): estimates water
 *    depth `fsWtrDeep` from coarse cover-map mip level 3 (`textureLod(map, uv, 3.0)`),
 *    blending darkened bed colour (`diffuse * (0.55, 0.58, 0.5)`) into deep
 *    blue-green water body (`(0.012, 0.035, 0.04)`) via `0.45 + 0.55 * fsWtrDeep`.
 *  - Animated ripple normals (`terrain`): sums analytic gradients of two drifting
 *    256 m-periodic value-noise octaves (spatial frequencies `0.5` and `1.75` m^-1,
 *    drifting along `(0.23, 0.13)` and `(-0.12, 0.41)`), fading amplitude out over
 *    `[25 m, 260 m]` to avoid distant specular shimmer.
 *  - Sky reflection & sun glint: Schlick Fresnel `F = (0.02 + 0.98*(1 - cos)^5)
 *    * (0.75 + 0.25 * fsWtrDeep)` reflects the analytical sky-dome gradient
 *    (`mix(zenith, horizon, (1 - clamp(R.y, 0, 1))^3.2)` with `R.y = abs(R.y)`),
 *    plus dual-lobe (`pow(S, 350)*5 + pow(S, 40)*0.18`) sun glints on terrain or
 *    flat single-lobe (`pow(S, 60)*0.6`) glint on the far mesh, gated by sun altitude.
 */
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"

namespace fs {

/** how far the water's surface lies below the banks (m) – game/wading.h lowers the bed for the wheels by this and more */
inline constexpr double WATER_DROP = 0.15;

/** 'terrain' | 'far' */
using WaterTarget = std::string;

/**
 * Manages the toggleable `"real water"` shader patch across all streamed terrain
 * tiles and the far-horizon terrain ring.
 *
 * Lifecycle:
 *  1. Call `attachSky()` once with `Sky::dome` so water reflections share live
 *     sky-colour and sun-direction `UniformPtr` instances directly.
 *  2. Call `patch(material, target)` once per newly created terrain or far-view
 *     material (after `SeasonLook::patch()` has installed its own patch).
 *  3. Toggle `enabled(bool)` to switch between the plain seasonal patch and the
 *     pre-baked combined `...|fs-water-<target>` shader from `glsl_gen.cpp`.
 *  4. Call `update(dt)` once per frame to advance `uFsWtrTime` (modulo 3600 s).
 */
class WaterLook {
 public:
  /** Shared GLSL uniform handles bound into every active water-patched material. */
  struct Uniforms {
    /** Elapsed animation phase (seconds, wrapped modulo 3600 s to preserve float precision). */
    UniformPtr uFsWtrTime = uniform(0.0);
    /** Sky colour at zenith (shared directly with `Sky::dome`'s `uZenith` after `attachSky`). */
    UniformPtr uFsWtrZenith = uniform(Color(0x3a74c6));
    /** Sky colour at horizon (shared directly with `Sky::dome`'s `uHorizon`). */
    UniformPtr uFsWtrHorizon = uniform(Color(0xc2d3e4));
    /** Unit direction toward the sun (shared directly with `Sky::dome`'s `uSunDir`). */
    UniformPtr uFsWtrSunDir = uniform(Vector3(0.4, 0.7, 0.3).normalize());
    /** Direct sun tint for specular glints (shared directly with `Sky::dome`'s `uSunColor`). */
    UniformPtr uFsWtrSunColor = uniform(Color(0xfff2d0));
  } uniforms;

  /**
   * Bind `uniforms` to the live sky-dome `ShaderMaterial` uniforms (`uSunDir`,
   * `uZenith`, `uHorizon`, `uSunColor`) by sharing `UniformPtr` handles rather
   * than copying values, so time-of-day and weather updates flow automatically.
   */
  void attachSky(const Object3D* dome);

  /** Query or toggle real-water shading; flipping `on` re-applies patches and triggers material updates. */
  bool enabled() const { return on_; }
  void enabled(bool on);

  /** Advance the water ripple phase `uFsWtrTime` by `min(dt, 0.25)` seconds (wrapped at 3600 s). */
  void update(double dt);

  /**
   * Wrap `material`'s existing `ShaderPatch` (idempotently) so `WaterLook` can
   * swap it between its original `plain` patch and `plain.key + "|fs-water-" + target`.
   *
   * @param material  Terrain tile or far-horizon `MeshLambertMaterial`.
   * @param target    `"terrain"` (cover-map `map`, vertex drop, animated ripples) or
   *                  `"far"` (vertex colour mask, flat Fresnel reflection + broad glint).
   */
  void patch(Material& material, const WaterTarget& target);

 private:
  bool on_ = false;
  /**
   * Weakly-tracked entry per patched material. Holding `mine` as a `weak_ptr`
   * allows unloaded terrain tiles to free their materials without explicit
   * unregistration; expired entries are compacted during `enabled()`.
   */
  struct Patched {
    std::weak_ptr<ShaderPatch> mine;
    Material* material;
    ShaderPatch plain;
    WaterTarget target;
  };
  std::vector<Patched> mats_;

  /** Populate `out` with either `p.plain` (when disabled) or the combined water `ShaderPatch`. */
  void apply(const Patched& p, ShaderPatch& out) const;
};

/**
 * Kinematic and appearance state of one particle in `WaterSpray`.
 * Represents either a ballistic wheel-splash droplet (`foam == false`) or a
 * flat surface wake-foam patch (`foam == true`).
 */
struct SprayParticle {
  /** World-space position (metres). */
  double x = 0;
  double y = 0;
  double z = 0;
  /** World-space velocity (m/s). */
  double vx = 0;
  double vy = 0;
  double vz = 0;
  /** Current elapsed age and total lifetime (seconds). Particle expires when `age >= life`. */
  double age = 1;
  double life = 0;
  /** World-space billboard diameter at birth (`size0`) and death (`size1`) in metres. */
  double size0 = 0;
  double size1 = 0;
  /** Water surface elevation Y at emission (m): descending droplets below `floor` are culled immediately. */
  double floor = 0;
  /** True for buoyant wake foam (horizontal drag only, lower alpha); false for ballistic water drops. */
  bool foam = false;
};

/**
 * Single-draw-call GPU point-sprite pool for wheel splashes and wading wake foam.
 *
 * Rendering strategy:
 *  - Pre-allocates dynamic vertex attributes (`position`, `aSize`, `aAlpha`) for
 *    `capacity` sprites, updated with tight partial upload ranges (`0 .. live_`).
 *  - Uses `transparent = true`, `depthWrite = false`, `fog = true`, `renderOrder = 2`,
 *    and `frustumCulled = false` so particles spread arbitrarily far behind the
 *    moving vehicle without recomputing bounding spheres every frame.
 *  - Perspective point size in pixels is computed in the vertex shader from
 *    `projectionMatrix[1][1]` and the live back-buffer height (`uViewH`, refreshed
 *    in `points->onBeforeRender`), capped at 96 px to bound overdraw close to camera.
 */
class WaterSpray {
 public:
  std::shared_ptr<Points> points;
  /** how bright the light is (1 = a clear day): the drops' colour */
  double light = 1;
  const int capacity;

  explicit WaterSpray(int capacity = 600);
  WaterSpray(const WaterSpray&) = delete;
  WaterSpray& operator=(const WaterSpray&) = delete;

  /** the particles alive now */
  int count() const { return live_; }
  /** Add a particle (its fields are copied).  The pool full: the one born longest ago makes room. */
  void emit(const SprayParticle& p);
  /** Move the particles on by `dt` seconds and hand them to the GPU. */
  void update(double dt);
  /** Gone at once (a new drive). */
  void clear();
  void dispose();

 private:
  std::vector<SprayParticle> pool_;
  int live_ = 0;
  int next_ = 0;
  GeometryPtr geo_;
  MaterialPtr mat_;
  AttrPtr pos_, size_, alpha_;
  UniformPtr uViewH_ = uniform(800.0);
  UniformPtr uColor_ = uniform(Color(0.85, 0.9, 0.93));
};

}  // namespace fs
