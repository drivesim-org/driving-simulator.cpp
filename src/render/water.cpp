// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/water.ts @ v1.7.7 + Sierra Water 3.0.0
#include "render/water.h"

#include <algorithm>
#include <cmath>

#include "engine/renderer.h"
#include "platform/plat.h"
#include "render/glsl_gen.h"

/**
 * @file water.cpp
 * Implementation of `WaterLook` (Sierra Water 3.0.0 shader chaining, procedural atlases,
 * planar reflection & Kelvin wake uniforms) and `WaterSpray` (compacted GPU point-sprite
 * pool for wading splashes & wake foam).
 */
namespace fs {

// ------------------------------------------------------------------ the water in the materials

void WaterLook::ensureTextures() const {
  if (texturesReady_) return;
  texturesReady_ = true;
  const int atlasSize = 256;
  uniforms.uFsWtrSurfAtlas->value =
      fs::sierra::makeDataTextureRGBA8(fs::sierra::generateSurfaceAtlas(atlasSize), atlasSize, true);
  uniforms.uFsWtrFoamAtlas->value =
      fs::sierra::makeDataTextureRGBA8(fs::sierra::generateFoamAtlas(atlasSize), atlasSize, true);
  uniforms.uFsWtrCausticAtlas->value =
      fs::sierra::makeDataTextureRGBA8(fs::sierra::generateCausticAtlas(atlasSize), atlasSize, true);
}

/**
 * Share the sky dome's live `uSunDir`, `uZenith`, `uHorizon`, and `uSunColor`
 * `UniformPtr` handles so weather/time-of-day sky updates immediately update
 * water reflections and sun glints with zero per-frame uniform copying.
 */
void WaterLook::attachSky(const Object3D* dome) {
  if (!dome || dome->type != ObjectType::Mesh) return;
  const MaterialPtr& mat = static_cast<const Mesh*>(dome)->material;
  if (!mat || mat->type != MaterialType::Shader) return;
  const auto& u = mat->uniforms;
  const auto find = [&u](const char* name) -> UniformPtr {
    auto it = u.find(name);
    return it != u.end() ? it->second : nullptr;
  };
  UniformPtr sunDir = find("uSunDir");
  UniformPtr zenith = find("uZenith");
  UniformPtr horizon = find("uHorizon");
  UniformPtr sunColor = find("uSunColor");
  if (!sunDir || !zenith || !horizon || !sunColor) return;
  uniforms.uFsWtrSunDir = sunDir;
  uniforms.uFsWtrZenith = zenith;
  uniforms.uFsWtrHorizon = horizon;
  uniforms.uFsWtrSunColor = sunColor;
}

void WaterLook::setReflection(TexturePtr tex, const Matrix4& reflVP, bool ready) {
  uniforms.uFsWtrReflMap->value = std::move(tex);
  uniforms.uFsWtrReflVP->value = reflVP;
  uniforms.uFsWtrReflReady->value = ready ? 1.0 : 0.0;
}

void WaterLook::setBasinCarve(bool active, double minX, double minZ, double maxX, double maxZ) {
  uniforms.uFsWtrBasinCarve->value = active ? 1.0 : 0.0;
  uniforms.uFsWtrBasinRect->value = Vector4(minX, minZ, maxX, maxZ);
}

void WaterLook::setGpuSimulation(TexturePtr windMap,
                                 TexturePtr wakeMap, const Vector4& wakeRegion,
                                 TexturePtr foamMap, const Vector4& foamRegion,
                                 TexturePtr rainMap, const Vector4& rainArea,
                                 bool active) {
  uniforms.uFsWtrWindMap->value = std::move(windMap);
  uniforms.uFsWtrWakeMap->value = std::move(wakeMap);
  uniforms.uFsWtrWakeRegion->value = wakeRegion;
  uniforms.uFsWtrFoamMap->value = std::move(foamMap);
  uniforms.uFsWtrFoamRegion->value = foamRegion;
  uniforms.uFsWtrRainMap->value = std::move(rainMap);
  uniforms.uFsWtrRainArea->value = rainArea;
  uniforms.uFsWtrGpuActive->value = active ? 1.0 : 0.0;
}

void WaterLook::setEnvironment(double wind, double clarity) {
  setEnvironment(wind, clarity, 0.72, -0.69);
}

void WaterLook::setEnvironment(double wind, double clarity, double dirX, double dirZ) {
  double magnitude = std::clamp(wind, 0.35, 2.0);
  Vector2 dir(dirX, dirZ);
  const double len = std::hypot(dir.x, dir.y);
  if (len > 1e-4) {
    dir.x /= len;
    dir.y /= len;
  } else {
    dir.x = 0.72;
    dir.y = -0.69;
  }
  uniforms.uFsWtrWind->value = Vector2(dir.x * magnitude, dir.y * magnitude);
  uniforms.uFsWtrClarity->value = fs::sierra::clampClarity(clarity);
}

void WaterLook::syncWakeUniforms() {
  double now = std::get<double>(uniforms.uFsWtrTime->value);
  auto& wakes = std::get<std::vector<float>>(uniforms.uFsWtrWakes->value);
  auto& dirs = std::get<std::vector<float>>(uniforms.uFsWtrWakeDir->value);
  constexpr size_t kFloats = static_cast<size_t>(kMaxWakeSlots) * 4;
  if (wakes.size() < kFloats) wakes.assign(kFloats, 0.0f);
  if (dirs.size() < kFloats) dirs.assign(kFloats, 0.0f);
  for (int i = 0; i < kMaxWakeSlots; i++) {
    const WakeSlot& s = wakeSlots_[static_cast<size_t>(i)];
    if (!s.active) {
      wakes[static_cast<size_t>(i * 4 + 0)] = 0.0f;
      wakes[static_cast<size_t>(i * 4 + 1)] = 0.0f;
      wakes[static_cast<size_t>(i * 4 + 2)] = 0.0f;
      wakes[static_cast<size_t>(i * 4 + 3)] = 0.0f;
      dirs[static_cast<size_t>(i * 4 + 0)] = 0.0f;
      dirs[static_cast<size_t>(i * 4 + 1)] = 1.0f;
      dirs[static_cast<size_t>(i * 4 + 2)] = 0.0f;
      dirs[static_cast<size_t>(i * 4 + 3)] = 0.2f;
      continue;
    }
    double age = std::max(0.0, now - s.birthTime);
    wakes[static_cast<size_t>(i * 4 + 0)] = static_cast<float>(s.x);
    wakes[static_cast<size_t>(i * 4 + 1)] = static_cast<float>(s.z);
    wakes[static_cast<size_t>(i * 4 + 2)] = static_cast<float>(age);
    wakes[static_cast<size_t>(i * 4 + 3)] = static_cast<float>(s.strength);
    dirs[static_cast<size_t>(i * 4 + 0)] = static_cast<float>(s.dirX);
    dirs[static_cast<size_t>(i * 4 + 1)] = static_cast<float>(s.dirZ);
    dirs[static_cast<size_t>(i * 4 + 2)] = static_cast<float>(s.speed);
    dirs[static_cast<size_t>(i * 4 + 3)] = static_cast<float>(s.depth);
  }
}

void WaterLook::pushWake(double x, double z, double dirX, double dirZ, double speed, double depth) {
  const double dlen = std::hypot(dirX, dirZ);
  if (dlen > 1e-5) {
    dirX /= dlen;
    dirZ /= dlen;
  } else {
    dirX = 0.0;
    dirZ = 1.0;
  }
  const double now = std::get<double>(uniforms.uFsWtrTime->value);
  const double clampedDepth = std::max(depth, 0.05);
  const double clampedSpeed = std::max(speed, 0.0);
  const double fr = fs::sierra::wakeFroudeNumber(clampedSpeed, clampedDepth);
  const double amp = fs::sierra::wakeWaveAmplitude(clampedSpeed, clampedDepth, 1.0);
  const double strength = std::clamp((0.35 + 0.65 * amp) * (0.55 + 0.45 * fs::sierra::smooth(0.2, 0.9, fr)),
                                     0.0, 1.5);

  fs::sierra::WakeStamp stamp;
  stamp.x = x;
  stamp.z = z;
  stamp.yaw = std::atan2(dirX, dirZ);
  stamp.time = now;
  stamp.speed = clampedSpeed;
  stamp.depth = clampedDepth;
  stamp.energy = strength;
  wakeEmitter_.push(stamp);

  WakeSlot& slot = wakeSlots_[static_cast<size_t>(wakeNext_ % kMaxWakeSlots)];
  slot.x = x;
  slot.z = z;
  slot.dirX = dirX;
  slot.dirZ = dirZ;
  slot.speed = clampedSpeed;
  slot.depth = clampedDepth;
  slot.birthTime = now;
  slot.strength = strength;
  slot.active = true;
  wakeNext_ = (wakeNext_ + 1) % kMaxWakeSlots;
  syncWakeUniforms();
}

void WaterLook::pushTrailWake(double x, double z, double dirX, double dirZ, double speed, double depth,
                              double ageSec, double beamM, double strengthScale) {
  const double dlen = std::hypot(dirX, dirZ);
  if (dlen > 1e-5) {
    dirX /= dlen;
    dirZ /= dlen;
  } else {
    dirX = 0.0;
    dirZ = 1.0;
  }
  const double now = std::get<double>(uniforms.uFsWtrTime->value);
  const double clampedDepth = std::max(depth, 0.05);
  const double clampedSpeed = std::max(speed, 0.0);
  const double clampedBeam = std::clamp(beamM, 0.35, 4.0);
  const double clampedAge = std::max(0.0, ageSec);
  const double fr = fs::sierra::wakeFroudeNumber(clampedSpeed, clampedDepth);
  const double amp = fs::sierra::wakeWaveAmplitude(clampedSpeed, clampedDepth, 1.0);
  const double baseStrength = std::clamp((0.35 + 0.65 * amp) * (0.55 + 0.45 * fs::sierra::smooth(0.2, 0.9, fr)),
                                         0.0, 1.5);
  const double strength = std::clamp(baseStrength * std::max(0.0, strengthScale), 0.0, 2.2);

  WakeSlot& slot = wakeSlots_[static_cast<size_t>(wakeNext_ % kMaxWakeSlots)];
  slot.x = x;
  slot.z = z;
  // Encode craft hull beam into the magnitude of (dirX, dirZ) while depth < 0 marks curved trail packet mode.
  slot.dirX = dirX * clampedBeam;
  slot.dirZ = dirZ * clampedBeam;
  slot.speed = clampedSpeed;
  slot.depth = -clampedDepth;
  slot.birthTime = now - clampedAge;
  slot.strength = strength;
  slot.active = true;
  wakeNext_ = (wakeNext_ + 1) % kMaxWakeSlots;
  syncWakeUniforms();
}

void WaterLook::clearWakes() {
  wakeEmitter_.clear();
  for (WakeSlot& s : wakeSlots_) s = WakeSlot{};
  wakeNext_ = 0;
  syncWakeUniforms();
}

/**
 * Populate `out` for a tracked material according to `on_`.
 *
 * When enabled, resolves the pre-generated combined shader key
 * `p.plain.key + "|fs-water-" + p.target` via `gamePatch()`.
 */
void WaterLook::apply(const Patched& p, ShaderPatch& out) const {
  out = p.plain;
  if (!on_) return;
  ensureTextures();
  const std::string name = p.plain.key + "|fs-water-" + p.target;
  ShaderPatchPtr water = gamePatch(name.c_str());
  if (!water) {
    plat::warn("water: no shader " + name);
    return;
  }
  water->uniforms = p.plain.uniforms;
  water->uniforms["uFsWtrTime"] = uniforms.uFsWtrTime;
  water->uniforms["uFsWtrZenith"] = uniforms.uFsWtrZenith;
  water->uniforms["uFsWtrHorizon"] = uniforms.uFsWtrHorizon;
  water->uniforms["uFsWtrSunDir"] = uniforms.uFsWtrSunDir;
  water->uniforms["uFsWtrSunColor"] = uniforms.uFsWtrSunColor;
  water->uniforms["uFsWtrSurfAtlas"] = uniforms.uFsWtrSurfAtlas;
  water->uniforms["uFsWtrFoamAtlas"] = uniforms.uFsWtrFoamAtlas;
  water->uniforms["uFsWtrCausticAtlas"] = uniforms.uFsWtrCausticAtlas;
  water->uniforms["uFsWtrReflMap"] = uniforms.uFsWtrReflMap;
  water->uniforms["uFsWtrReflVP"] = uniforms.uFsWtrReflVP;
  water->uniforms["uFsWtrReflReady"] = uniforms.uFsWtrReflReady;
  water->uniforms["uFsWtrWind"] = uniforms.uFsWtrWind;
  water->uniforms["uFsWtrClarity"] = uniforms.uFsWtrClarity;
  water->uniforms["uFsWtrWakes"] = uniforms.uFsWtrWakes;
  water->uniforms["uFsWtrWakeDir"] = uniforms.uFsWtrWakeDir;
  water->uniforms["uFsWtrSkip"] = uniforms.uFsWtrSkip;
  water->uniforms["uFsWtrGpuActive"] = uniforms.uFsWtrGpuActive;
  water->uniforms["uFsWtrWindMap"] = uniforms.uFsWtrWindMap;
  water->uniforms["uFsWtrWakeMap"] = uniforms.uFsWtrWakeMap;
  water->uniforms["uFsWtrWakeRegion"] = uniforms.uFsWtrWakeRegion;
  water->uniforms["uFsWtrFoamMap"] = uniforms.uFsWtrFoamMap;
  water->uniforms["uFsWtrFoamRegion"] = uniforms.uFsWtrFoamRegion;
  water->uniforms["uFsWtrRainMap"] = uniforms.uFsWtrRainMap;
  water->uniforms["uFsWtrRainArea"] = uniforms.uFsWtrRainArea;
  water->uniforms["uFsWtrBasinCarve"] = uniforms.uFsWtrBasinCarve;
  water->uniforms["uFsWtrBasinRect"] = uniforms.uFsWtrBasinRect;
  out = *water;
}

/**
 * Toggle real-water shading across all live patched materials, compacting
 * any `Patched` records whose owning terrain tile has already been unloaded.
 */
void WaterLook::enabled(bool on) {
  if (on == on_) return;
  on_ = on;
  if (on_) ensureTextures();
  size_t k = 0;
  for (size_t i = 0; i < mats_.size(); i++) {
    ShaderPatchPtr mine = mats_[i].mine.lock();
    if (!mine) continue;
    apply(mats_[i], *mine);
    mats_[i].material->needsUpdate();
    if (k != i) mats_[k] = std::move(mats_[i]);
    k++;
  }
  mats_.resize(k);
}

/**
 * Advance the ripple animation clock `uFsWtrTime` and update active wake ages.
 */
void WaterLook::update(double dt) {
  if (std::isfinite(dt) && dt > 0) {
    double& t = std::get<double>(uniforms.uFsWtrTime->value);
    t = std::fmod(t + std::min(dt, 0.25), 3600);
    syncWakeUniforms();
  }
}

/**
 * Idempotently install `WaterLook`'s managed `ShaderPatch` wrapper onto `material`.
 */
void WaterLook::patch(Material& material, const WaterTarget& target) {
  for (const Patched& p : mats_)
    if (!p.mine.expired() && p.mine.lock() == material.patch) return;
  Patched p;
  p.material = &material;
  if (material.patch) p.plain = *material.patch;
  p.target = target;
  auto mine = std::make_shared<ShaderPatch>();
  apply(p, *mine);
  p.mine = mine;
  material.patch = mine;
  material.needsUpdate();
  mats_.push_back(std::move(p));
}

// -------------------------------------------------------------- the spray

namespace {

const char* const SPRAY_VERT = R"GLSL(
attribute float aSize;
attribute float aAlpha;
uniform float uViewH;
varying float vAlpha;
#include <fog_pars_vertex>
void main() {
  vec4 mvPosition = modelViewMatrix * vec4(position, 1.0);
  gl_Position = projectionMatrix * mvPosition;
  gl_PointSize = clamp(aSize * projectionMatrix[1][1] * 0.5 * uViewH / max(-mvPosition.z, 0.1), 0.0, 96.0);
  vAlpha = aAlpha;
  #include <fog_vertex>
})GLSL";

const char* const SPRAY_FRAG = R"GLSL(
uniform vec3 uColor;
varying float vAlpha;
#include <fog_pars_fragment>
void main() {
  vec2 d = gl_PointCoord * 2.0 - 1.0;
  float r = dot(d, d);
  if (r > 1.0 || vAlpha <= 0.0) discard;
  float core = 1.0 - r;
  // Sierra bow-spray cellular breakup polish: soft misty rim with subtle micro-bubbles.
  float breakup = 0.82 + 0.18 * smoothstep(0.15, 0.65, core);
  gl_FragColor = vec4(uColor, vAlpha * core * breakup);
  #include <tonemapping_fragment>
  #include <colorspace_fragment>
  #include <fog_fragment>
})GLSL";

constexpr double GRAVITY = 9.81;
constexpr double AIR_DRAG = 1.2;

}  // namespace

WaterSpray::WaterSpray(int capacityIn) : capacity(capacityIn) {
  pool_.resize(static_cast<size_t>(capacity));
  pos_ = attr(std::vector<float>(static_cast<size_t>(capacity) * 3, 0.0f), 3);
  size_ = attr(std::vector<float>(static_cast<size_t>(capacity), 0.0f), 1);
  alpha_ = attr(std::vector<float>(static_cast<size_t>(capacity), 0.0f), 1);
  pos_->setDynamic();
  size_->setDynamic();
  alpha_->setDynamic();
  geo_ = make<BufferGeometry>();
  geo_->setAttribute("position", pos_);
  geo_->setAttribute("aSize", size_);
  geo_->setAttribute("aAlpha", alpha_);
  geo_->setDrawRange(0, 0);
  mat_ = shaderMaterial(SPRAY_VERT, SPRAY_FRAG, {{"uViewH", uViewH_}, {"uColor", uColor_}},
                        {.transparent = true, .depthWrite = false, .fog = true});
  points = make<Points>(geo_, mat_);
  points->name = "water spray";
  points->frustumCulled = false;
  points->renderOrder = 2;
  UniformPtr viewH = uViewH_;
  points->onBeforeRender = [viewH](Renderer& renderer, Scene&, Camera&) {
    viewH->value = static_cast<double>(renderer.bufferHeight());
  };
}

void WaterSpray::emit(const SprayParticle& p) {
  SprayParticle* slot;
  if (live_ < capacity) slot = &pool_[static_cast<size_t>(live_++)];
  else {
    slot = &pool_[static_cast<size_t>(next_)];
    next_ = (next_ + 1) % capacity;
  }
  *slot = p;
}

void WaterSpray::update(double dt) {
  const double h = std::isfinite(dt) && dt > 0 ? std::min(dt, 0.1) : 0;
  int n = 0;
  for (int i = 0; i < live_; i++) {
    SprayParticle& p = pool_[static_cast<size_t>(i)];
    p.age += h;
    if (p.age < p.life && !(!p.foam && p.vy < 0 && p.y < p.floor)) {
      if (p.foam) {
        // Buoyant surface wake foam: exponential drag with slight cellular diffusion.
        const double k = std::exp(-h * 0.8);
        p.vx *= k;
        p.vz *= k;
        p.y = p.floor + 0.03;
      } else {
        // Ballistic bow-spray droplets with quadratic air drag + gravity (Sierra spray-bow).
        const double k = std::exp(-h * AIR_DRAG);
        p.vx *= k;
        p.vz *= k;
        p.vy = p.vy * k - GRAVITY * h;
      }
      p.x += p.vx * h;
      p.y += p.vy * h;
      p.z += p.vz * h;
      if (n != i) std::swap(pool_[static_cast<size_t>(i)], pool_[static_cast<size_t>(n)]);
      n++;
    }
  }
  live_ = n;
  if (next_ >= n) next_ = 0;
  std::vector<float>& pos = pos_->f32;
  std::vector<float>& size = size_->f32;
  std::vector<float>& alpha = alpha_->f32;
  for (size_t i = 0; i < static_cast<size_t>(n); i++) {
    const SprayParticle& p = pool_[i];
    const double t = std::clamp(p.life > 1e-5 ? p.age / p.life : 1.0, 0.0, 1.0);
    pos[i * 3] = static_cast<float>(p.x);
    pos[i * 3 + 1] = static_cast<float>(p.y);
    pos[i * 3 + 2] = static_cast<float>(p.z);
    // Bow-spray expands with ease-out curve; foam spreads more rapidly during early dissipation.
    const double easeOut = 1.0 - (1.0 - t) * (1.0 - t);
    size[i] = static_cast<float>(p.size0 + (p.size1 - p.size0) * (p.foam ? easeOut : (0.35 * t + 0.65 * easeOut)));
    // Smooth Sierra fade envelope: fast rise over first 12%, organic decay to zero.
    const double rise = fs::sierra::smooth(0.0, 0.12, t);
    double peakAlpha = p.foam ? 0.36 : 0.56;
    // Layer cellular breakup modulation for wake foam sprites using deterministic phase.
    if (p.foam) {
      const double cell = 0.78 + 0.22 * std::sin(p.x * 2.3 + p.z * 1.9 + p.age * 3.1);
      peakAlpha *= cell;
    }
    const double fade = p.foam ? std::pow(1.0 - t, 1.35) : (1.0 - t) * (1.0 - 0.15 * t);
    alpha[i] = static_cast<float>(peakAlpha * rise * fade);
  }
  std::get<Color>(uColor_->value).setRGB(0.85, 0.9, 0.93).multiplyScalar(std::max(0.08, std::min(1.2, light)));
  geo_->setDrawRange(0, n);
  for (const AttrPtr& a : {pos_, size_, alpha_}) {
    a->clearUpdateRanges();
    a->addUpdateRange(0, n * a->itemSize);
    a->needsUpdate();
  }
  points->visible = n > 0;
}

void WaterSpray::clear() {
  live_ = 0;
  next_ = 0;
  geo_->setDrawRange(0, 0);
  points->visible = false;
}

void WaterSpray::dispose() {}

}  // namespace fs
