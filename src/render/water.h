// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/water.ts @ v1.7.7 + Sierra Water 3.0.0 (lake-optics, caustics, wake, spray-bow)
/**
 * @file water.h
 * Procedural terrain/far-view water surface shading (`WaterLook`) and dynamic
 * wheel-wading splash/wake particle rendering (`WaterSpray`).
 *
 * Sierra Water 3.0.0 WP2 upgrade:
 *  - Lazily builds deterministic 256x256 procedural GPU atlases via `fs::sierra`:
 *    `uFsWtrSurfAtlas` (dual-band slopes + FBM + Worley foam edge),
 *    `uFsWtrFoamAtlas` (lacy cellular froth + wind streaks + breakup), and
 *    `uFsWtrCausticAtlas` (Voronoi focal-fold underwater caustics).
 *  - Supports planar refraction/reflection mirror sampling (`uFsWtrReflMap`,
 *    `uFsWtrReflVP`, `uFsWtrReflReady`) with analytical sky-dome fallback.
 *  - Tracks up to 8 dynamic vehicle wading Kelvin V-wake / ripple stamps via
 *    `pushWake()` backed by `fs::sierra::WakeEmitter`.
 */
#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "render/sierra_water.h"

namespace fs {

/** how far the water's surface lies below the banks (m) - game/wading.h lowers the bed for the wheels by this and more */
inline constexpr double WATER_DROP = 0.15;

/** 'terrain' | 'far' */
using WaterTarget = std::string;

/**
 * Manages the toggleable `"real water"` shader patch across all streamed terrain
 * tiles and the far-horizon terrain ring.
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

    /** Procedural Sierra Water 256x256 RGBA8 GPU atlases (lazily created). */
    UniformPtr uFsWtrSurfAtlas = uniform(TexturePtr(nullptr));
    UniformPtr uFsWtrFoamAtlas = uniform(TexturePtr(nullptr));
    UniformPtr uFsWtrCausticAtlas = uniform(TexturePtr(nullptr));

    /** Planar reflection target & projective world->UV matrix (`bias * P_oblique * V_mirror`). */
    UniformPtr uFsWtrReflMap = uniform(TexturePtr(nullptr));
    UniformPtr uFsWtrReflVP = uniform(Matrix4());
    UniformPtr uFsWtrReflReady = uniform(0.0);

    /** Wind vector (magnitude = wind force, direction = drift heading) and optical clarity [0.4, 1.6]. */
    UniformPtr uFsWtrWind = uniform(Vector2(0.72, -0.69));
    UniformPtr uFsWtrClarity = uniform(1.0);

    /**
     * Non-zero while the planar reflection pass renders the scene itself:
     * terrain/far shaders skip water shading so the reflection target is never
     * sampled as a texture while bound (no WebGL2 feedback loop) and water
     * surfaces never reflect themselves.
     */
    UniformPtr uFsWtrSkip = uniform(0.0);

    /** Dynamic vehicle/boat Kelvin wake stamps: 24 x vec4(x, z, age, strength) & 24 x vec4(dx, dz, speed, depth).
     *  Positive depth = classic single-stamp V-cone; negative depth = curved Huygens spline wake packet
     *  (with hull beam encoded as length(dx, dz)). */
    UniformPtr uFsWtrWakes = uniform(std::vector<float>(96, 0.0f));
    UniformPtr uFsWtrWakeDir = uniform(std::vector<float>(96, 0.0f));

    /** Live GPU Sierra Water simulation maps (enabled on Ultra/NoMercy; 0 = analytic fallback). */
    UniformPtr uFsWtrGpuActive = uniform(0.0);
    UniformPtr uFsWtrWindMap = uniform(TexturePtr(nullptr));
    UniformPtr uFsWtrWakeMap = uniform(TexturePtr(nullptr));
    UniformPtr uFsWtrWakeRegion = uniform(Vector4(1e5, 1e5, 0.0, 0.0));
    UniformPtr uFsWtrFoamMap = uniform(TexturePtr(nullptr));
    UniformPtr uFsWtrFoamRegion = uniform(Vector4(1e5, 1e5, 0.0, 0.0));
    UniformPtr uFsWtrRainMap = uniform(TexturePtr(nullptr));
    UniformPtr uFsWtrRainArea = uniform(Vector4(0.0, 0.0, 1.0 / 5.12, 0.0));
    /** Optional 3D basin water carve-out (when > 0.5, flat terrain water inside rect discards so 3D displaced basin water + pebbled bed + underwater dive render cleanly). */
    UniformPtr uFsWtrBasinCarve = uniform(0.0);
    UniformPtr uFsWtrBasinRect = uniform(Vector4(0.0, 0.0, 0.0, 0.0));
  } uniforms;

  /**
   * Bind `uniforms` to the live sky-dome `ShaderMaterial` uniforms (`uSunDir`,
   * `uZenith`, `uHorizon`, `uSunColor`) by sharing `UniformPtr` handles.
   */
  void attachSky(const Object3D* dome);

  /** Query or toggle real-water shading; flipping `on` re-applies patches and triggers material updates. */
  bool enabled() const { return on_; }
  void enabled(bool on);

  /** Advance the water ripple phase `uFsWtrTime` and age active wake stamps. */
  void update(double dt);

  /** Wrap `material`'s existing `ShaderPatch` idempotently for `"terrain"` or `"far"`. */
  void patch(Material& material, const WaterTarget& target);

  /** Lazily create the Sierra Water procedural GPU atlases (safe to call repeatedly). */
  void ensureTextures() const;

  /** Feed a planar reflection pass (from `SierraPlanarReflection`) into the water uniforms. */
  void setReflection(TexturePtr tex, const Matrix4& reflVP, bool ready);

  /** Carve flat terrain water inside `[minX, maxX] x [minZ, maxZ]` when a 3D displaced `SierraBasinWater` owns the basin. */
  void setBasinCarve(bool active, double minX = 0.0, double minZ = 0.0, double maxX = 0.0, double maxZ = 0.0);
  void setGpuSimulation(TexturePtr windMap,
                        TexturePtr wakeMap, const Vector4& wakeRegion,
                        TexturePtr foamMap, const Vector4& foamRegion,
                        TexturePtr rainMap, const Vector4& rainArea,
                        bool active);

  /** Set wind magnitude/direction force and optical clarity (`clarity` clamped to [0.4, 1.6]). */
  void setEnvironment(double wind, double clarity);
  /** Set wind force, optical clarity and horizontal wind drift direction `(dirX, dirZ)`. */
  void setEnvironment(double wind, double clarity, double dirX, double dirZ);

  /** Push one dynamic vehicle wading Kelvin V-wake stamp at world (x, z). */
  void pushWake(double x, double z, double dirX, double dirZ, double speed, double depth);

  /**
   * Push one curved Huygens spline wake packet emitted along a boat's historical path.
   * Multiple packets spaced ~0.2-0.3 s apart along a turning spline seamlessly blend
   * into a continuous curving Kelvin V-wake with twin hull-cheek foam plumes.
   */
  void pushTrailWake(double x, double z, double dirX, double dirZ, double speed, double depth,
                     double ageSec, double beamM = 1.5, double strengthScale = 1.0);

  /** Clear all active wake stamps. */
  void clearWakes();

 private:
  static constexpr int kMaxWakeSlots = 24;
  bool on_ = false;
  mutable bool texturesReady_ = false;

  struct WakeSlot {
    double x = 0.0;
    double z = 0.0;
    double dirX = 0.0;
    double dirZ = 1.0;
    double speed = 0.0;
    double depth = 0.0;
    double birthTime = 0.0;
    double strength = 0.0;
    bool active = false;
  };
  fs::sierra::WakeEmitter wakeEmitter_;
  std::array<WakeSlot, kMaxWakeSlots> wakeSlots_{};
  int wakeNext_ = 0;

  struct Patched {
    std::weak_ptr<ShaderPatch> mine;
    Material* material;
    ShaderPatch plain;
    WaterTarget target;
  };
  std::vector<Patched> mats_;

  void apply(const Patched& p, ShaderPatch& out) const;
  void syncWakeUniforms();
};

/**
 * Kinematic and appearance state of one particle in `WaterSpray`.
 */
struct SprayParticle {
  double x = 0;
  double y = 0;
  double z = 0;
  double vx = 0;
  double vy = 0;
  double vz = 0;
  double age = 1;
  double life = 0;
  double size0 = 0;
  double size1 = 0;
  double floor = 0;
  bool foam = false;
};

/**
 * Single-draw-call GPU point-sprite pool for wheel splashes and wading wake foam.
 */
class WaterSpray {
 public:
  std::shared_ptr<Points> points;
  double light = 1;
  const int capacity;

  explicit WaterSpray(int capacity = 600);
  WaterSpray(const WaterSpray&) = delete;
  WaterSpray& operator=(const WaterSpray&) = delete;

  int count() const { return live_; }
  void emit(const SprayParticle& p);
  void update(double dt);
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
