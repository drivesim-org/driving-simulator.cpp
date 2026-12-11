// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/headlights.ts @ v1.7.7
#include "render/headlights.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "platform/canvas.h"

namespace fs {

namespace {

constexpr uint32_t WARM = 0xfff1dc;

/** Soft radial corona texture for 3D headlamp lenses. */
TexturePtr headlampCoronaTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  const Canvas c(64, 64);
  const Ctx2D g = c.getContext2D();
  const CanvasGradient rg = g.createRadialGradient(32, 32, 0, 32, 32, 32);
  rg.addColorStop(0.0, "rgba(255,255,250,1)");
  rg.addColorStop(0.18, "rgba(255,248,232,0.88)");
  rg.addColorStop(0.45, "rgba(255,236,204,0.28)");
  rg.addColorStop(1.0, "rgba(255,224,180,0)");
  g.fillStyle(rg);
  g.fillRect(0, 0, 64, 64);
  tex = canvasTexture(c);
  tex->srgb = true;
  return tex;
}

/**
 * 2.7.0: Smooth tapered 3D volumetric headlight cone oriented along -Z (vehicle forward)
 * from z = 0 (radius r0 at the lens) to z = -length (radius r1 at far end).
 * UV.y encodes normalized axial distance t in [0, 1]; vertex normals point outward radially
 * so the fragment shader applies smooth view-dependent Fresnel edge fade with zero hard seams.
 */
GeometryPtr volumetricBeamGeometry(double length, double r0, double r1, double pitchRad, double yawRad) {
  constexpr int SEG = 24;
  constexpr int RINGS = 10;
  std::vector<float> pos, nor, uv;
  std::vector<uint32_t> idx;
  const double cp = std::cos(pitchRad), sp = std::sin(pitchRad);
  const double cy = std::cos(yawRad), sy = std::sin(yawRad);
  const auto rotDir = [&](double x, double y, double z, double& ox, double& oy, double& oz) {
    // Pitch around X, then yaw around Y (positive yaw turns toward +X right when z < 0).
    const double y1 = y * cp - z * sp;
    const double z1 = y * sp + z * cp;
    ox = x * cy - z1 * sy;
    oy = y1;
    oz = x * sy + z1 * cy;
  };
  const double slope = (r1 - r0) / std::max(0.1, length);
  for (int i = 0; i <= RINGS; i++) {
    const double t = static_cast<double>(i) / RINGS;
    const double z = -t * length;
    const double r = r0 + (r1 - r0) * std::pow(t, 0.88);
    for (int j = 0; j <= SEG; j++) {
      const double a = static_cast<double>(j) / SEG * 2.0 * PI;
      const double ca = std::cos(a), sa = std::sin(a);
      double px, py, pz, nx, ny, nz;
      rotDir(ca * r, sa * r, z, px, py, pz);
      rotDir(ca, sa, slope, nx, ny, nz);
      const double nl = std::hypot(nx, ny, nz);
      pos.insert(pos.end(), {static_cast<float>(px), static_cast<float>(py), static_cast<float>(pz)});
      nor.insert(nor.end(), {static_cast<float>(nx / nl), static_cast<float>(ny / nl), static_cast<float>(nz / nl)});
      uv.insert(uv.end(), {static_cast<float>(j) / SEG, static_cast<float>(t)});
    }
  }
  for (int i = 0; i < RINGS; i++) {
    for (int j = 0; j < SEG; j++) {
      const uint32_t a = static_cast<uint32_t>(i * (SEG + 1) + j);
      const uint32_t b = a + static_cast<uint32_t>(SEG + 1);
      idx.insert(idx.end(), {a, b, a + 1, a + 1, b, b + 1});
    }
  }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("normal", attr(std::move(nor), 3));
  g->setAttribute("uv", attr(std::move(uv), 2));
  g->setIndex(idx);
  g->computeBoundingSphere();
  return g;
}

MaterialPtr volumetricBeamMaterial(const UniformPtr& uColor, const UniformPtr& uIntensity, const UniformPtr& uHaze) {
  MaterialParams p;
  p.transparent = true;
  p.depthWrite = false;
  p.blending = Blending::Additive;
  p.side = Side::Double;
  p.fog = false;
  return shaderMaterial(
      R"GLSL(
        varying vec3 vNormalW;
        varying vec3 vWorldPos;
        varying float vT;
        void main() {
          vT = uv.y;
          vec4 wp = modelMatrix * vec4(position, 1.0);
          vWorldPos = wp.xyz;
          vNormalW = normalize(mat3(modelMatrix) * normal);
          gl_Position = projectionMatrix * viewMatrix * wp;
        })GLSL",
      R"GLSL(
        uniform vec3 uColor;
        uniform float uIntensity;
        uniform float uHaze;
        varying vec3 vNormalW;
        varying vec3 vWorldPos;
        varying float vT;
        void main() {
          vec3 viewDir = normalize(cameraPosition - vWorldPos);
          float ndotv = abs(dot(normalize(vNormalW), viewDir));
          // Smooth volumetric edge falloff: crisp Fresnel silhouette on clear nights,
          // softer volumetric scatter visible even from behind the vehicle in fog or rain.
          float edge = mix(pow(ndotv, 1.75), pow(ndotv, 0.75), uHaze * 0.65);
          float core = 0.55 + 0.45 * pow(ndotv, 3.0);
          float fadeIn = smoothstep(0.0, 0.08, vT);
          float fadeOut = pow(max(0.0, 1.0 - vT), 1.85);
          // Gently suppress beam glare right at the camera eye (cockpit view stays crystal clear).
          float camDist = length(cameraPosition - vWorldPos);
          float nearFade = smoothstep(1.8, 5.0, camDist);
          float k = uIntensity * edge * core * fadeIn * fadeOut * nearFade;
          if (k < 0.0005) discard;
          gl_FragColor = vec4(uColor * k, 1.0);
          #include <tonemapping_fragment>
          #include <colorspace_fragment>
        })GLSL",
      {{"uColor", uColor}, {"uIntensity", uIntensity}, {"uHaze", uHaze}}, p);
}

/** A flat fan of light in the vehicle's frame: from `z0` to `z1` ahead (both negative), half-widths w0 … w1, shifted `shift` m to the right at the far end. */
GeometryPtr poolGeometry(double z0, double z1, double w0, double w1, double shift) {
  const int rows = 8;
  const int cols = 6;
  std::vector<float> pos;
  std::vector<float> col;
  std::vector<uint32_t> idx;
  for (int i = 0; i <= rows; i++) {
    const double t = static_cast<double>(i) / rows;
    const double z = z0 + (z1 - z0) * t;
    const double w = w0 + (w1 - w0) * std::sqrt(t);
    // brightest a little way ahead, fading out towards the far end
    const double along = jsMin(1, t * 5) * std::pow(1 - t, 1.4);
    for (int j = 0; j <= cols; j++) {
      const double u = static_cast<double>(j) / cols - 0.5;
      const double across = 1 - (2 * u) * (2 * u);
      const double k = jsMax(0, along * across);
      pos.push_back(static_cast<float>(u * 2 * w + shift * t));
      pos.push_back(0);
      pos.push_back(static_cast<float>(z));
      col.push_back(static_cast<float>(k));
      col.push_back(static_cast<float>(k));
      col.push_back(static_cast<float>(k));
    }
  }
  for (int i = 0; i < rows; i++)
    for (int j = 0; j < cols; j++) {
      const uint32_t a = static_cast<uint32_t>(i * (cols + 1) + j);
      const uint32_t b = a + static_cast<uint32_t>(cols) + 1;
      // (2.2.3, issue #6 item 7: turned to face up – 1.7.7's (a, b, a + 1) faced down, and the one-sided material
      //  never drew the pool: on the graphics without shadows the headlights lit nothing at all)
      idx.insert(idx.end(), {a, a + 1, b, a + 1, b + 1, b});
    }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("color", attr(std::move(col), 3));
  g->setIndex(idx);
  return g;
}

constexpr int MAX_POINTS = 4 * 400;

/** 2.7.1: Instanced volumetric beam shader for nearby traffic vehicles (supports per-instance matrix & tint). */
MaterialPtr instancedTrafficBeamMaterial(const UniformPtr& uIntensity, const UniformPtr& uHaze) {
  MaterialParams p;
  p.transparent = true;
  p.depthWrite = false;
  p.blending = Blending::Additive;
  p.side = Side::Double;
  p.fog = false;
  p.toneMapped = false;
  return shaderMaterial(
      R"GLSL(
        varying vec3 vNormalW;
        varying vec3 vWorldPos;
        varying vec3 vTint;
        varying float vT;
        void main() {
          vT = uv.y;
          vec4 localP = vec4(position, 1.0);
          vec3 localN = normal;
          vTint = vec3(1.0, 0.94, 0.84);
          #ifdef USE_INSTANCING
            localP = instanceMatrix * localP;
            localN = mat3(instanceMatrix) * localN;
          #endif
          #ifdef USE_INSTANCING_COLOR
            vTint = instanceColor;
          #endif
          vec4 wp = modelMatrix * localP;
          vWorldPos = wp.xyz;
          vNormalW = normalize(mat3(modelMatrix) * localN);
          gl_Position = projectionMatrix * viewMatrix * wp;
        })GLSL",
      R"GLSL(
        uniform float uIntensity;
        uniform float uHaze;
        varying vec3 vNormalW;
        varying vec3 vWorldPos;
        varying vec3 vTint;
        varying float vT;
        void main() {
          vec3 toCam = cameraPosition - vWorldPos;
          float camDist = length(toCam);
          vec3 viewDir = toCam / max(camDist, 0.001);
          float ndotv = abs(dot(normalize(vNormalW), viewDir));
          float edge = mix(pow(ndotv, 1.8), pow(ndotv, 0.85), uHaze * 0.65);
          float core = 0.50 + 0.50 * pow(ndotv, 2.8);
          float fadeIn = smoothstep(0.0, 0.07, vT);
          float fadeOut = pow(max(0.0, 1.0 - vT), 1.9);
          float distFade = smoothstep(155.0, 80.0, camDist) * smoothstep(1.2, 3.8, camDist);
          float k = uIntensity * edge * core * fadeIn * fadeOut * distFade;
          if (k < 0.0006) discard;
          gl_FragColor = vec4(vTint * k, 1.0);
        })GLSL",
      {{"uIntensity", uIntensity}, {"uHaze", uHaze}}, p);
}

/** Transform a body-local point (x right, y up, +z rear) into world coordinates with pitch and yaw (Euler::YXZ). */
Vector3 localToWorld(const GlowCar& c, double lx, double ly, double lz) {
  const double cp = std::cos(c.pitch), sp = std::sin(c.pitch);
  const double cy = std::cos(c.yaw), sy = std::sin(c.yaw);
  const double y1 = ly * cp - lz * sp;
  const double z1 = ly * sp + lz * cp;
  return Vector3(c.x + lx * cy + z1 * sy, c.y + y1, c.z - lx * sy + z1 * cy);
}

/** Soft elliptical red brake-light glow laid on the road right behind braking traffic cars. */
GeometryPtr brakePoolGeometry() {
  const int rings = 4, sides = 16;
  // Height is applied once when positioning the instance (+0.025 m) to avoid double elevation above the asphalt.
  const double ax = 1.9, az = 2.8, cz = 1.7, lift = 0.0;
  std::vector<float> pos{0, static_cast<float>(lift), static_cast<float>(cz)};
  std::vector<float> col{1, 1, 1};
  std::vector<uint32_t> idx;
  for (int r = 1; r <= rings; r++) {
    const double t = static_cast<double>(r) / rings;
    const double k = std::pow(1.0 - t * t, 2.2);
    for (int i = 0; i < sides; i++) {
      const double a = 2.0 * PI * i / sides;
      pos.insert(pos.end(), {static_cast<float>(std::cos(a) * ax * t), static_cast<float>(lift), static_cast<float>(cz + std::sin(a) * az * t)});
      col.insert(col.end(), {static_cast<float>(k), static_cast<float>(k), static_cast<float>(k)});
    }
  }
  for (int i = 0; i < sides; i++) idx.insert(idx.end(), {0u, static_cast<uint32_t>(1 + (i + 1) % sides), static_cast<uint32_t>(1 + i)});
  for (int r = 1; r < rings; r++)
    for (int i = 0; i < sides; i++) {
      const uint32_t a = static_cast<uint32_t>(1 + (r - 1) * sides + i), b = static_cast<uint32_t>(1 + (r - 1) * sides + (i + 1) % sides);
      idx.insert(idx.end(), {a, b, a + sides, b, b + sides, a + sides});
    }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("color", attr(std::move(col), 3));
  g->setIndex(idx);
  g->computeBoundingSphere();
  return g;
}

}  // namespace

PlayerLights::PlayerLights(const ObjectPtr& scene)
    : scene_(scene),
      dipped_(spotLight(Color(WARM), 0, 95, 0.42, 0.85, 1.5)),
      main_(spotLight(Color(0xffffff), 0, 240, 0.3, 0.6, 1.5)),
      dippedRight_(spotLight(Color(0xfff5e4), 0, 120, 0.48, 0.75, 1.35)),
      poolMat_(basic({.vertexColors = true,
                      .transparent = true,
                      .depthWrite = false,
                      .fog = false,
                      .toneMapped = false,
                      .blending = Blending::Additive,
                      .polygonOffset = true,
                      .polygonOffsetFactor = -2,
                      .polygonOffsetUnits = -4})) {
  group->name = "headlights";
  for (const LightPtr& l : {dipped_, main_}) {
    l->castShadow = false;
    group->add(l, l->target);
  }
  rightGroup_->name = "headlights:right";
  dippedRight_->castShadow = false;
  rightGroup_->add(dippedRight_, dippedRight_->target);
  // (the shapes start at the bumper: placed by `front` each frame through poolFrame's children)
  poolLow_ = make<Mesh>(poolGeometry(-1, -34, 1.1, 5.5, 2.2), poolMat_);
  poolHighMat_ = poolMat_->clone();
  poolHigh_ = make<Mesh>(poolGeometry(-2, -80, 1.4, 11, 0), poolHighMat_);
  for (const std::shared_ptr<Mesh>& m : {poolLow_, poolHigh_}) {
    m->frustumCulled = false;
    m->renderOrder = 2;
    poolFrame_->add(m);
  }
  poolFrame_->visible = false;
  scene_->add(poolFrame_);

  // 2.7.0: 3D volumetric headlight beams & glowing headlamp coronas (added to scene only when volumetric is enabled).
  volFrame_->name = "headlights:volumetric";
  const MaterialPtr lowVolMat = volumetricBeamMaterial(uLowColor_, uLowIntensity_, uHaze_);
  const MaterialPtr highVolMat = volumetricBeamMaterial(uHighColor_, uHighIntensity_, uHaze_);
  // Left dipped: tighter downward cut-off; Right dipped: longer German ECE R112 asymmetric verge throw (+4.5° right).
  volLowL_ = make<Mesh>(volumetricBeamGeometry(19.0, 0.11, 1.75, -0.062, 0.015), lowVolMat);
  volLowR_ = make<Mesh>(volumetricBeamGeometry(25.0, 0.11, 2.20, -0.042, 0.078), lowVolMat);
  volHighL_ = make<Mesh>(volumetricBeamGeometry(44.0, 0.12, 2.55, -0.014, 0.005), highVolMat);
  volHighR_ = make<Mesh>(volumetricBeamGeometry(44.0, 0.12, 2.55, -0.014, -0.005), highVolMat);
  for (const std::shared_ptr<Mesh>& m : {volLowL_, volLowR_, volHighL_, volHighR_}) {
    m->frustumCulled = false;
    m->renderOrder = 4;
    volFrame_->add(m);
  }
  lensMat_ = spriteMaterial({.color = Color(WARM), .map = headlampCoronaTexture(), .transparent = true, .depthWrite = false, .fog = false, .toneMapped = false, .blending = Blending::Additive});
  lensL_ = make<Sprite>(lensMat_);
  lensR_ = make<Sprite>(lensMat_);
  for (const std::shared_ptr<Sprite>& sp : {lensL_, lensR_}) {
    sp->renderOrder = 5;
    sp->frustumCulled = false;
    volFrame_->add(sp);
  }
  volFrame_->visible = false;
}

void PlayerLights::update(const PlayerLightState& s) {
  const bool on = s.dark > 0.02 && s.root && (s.low || s.high);
  Object3D* const root = s.root;

  // 2.7.0 volumetric 3D mode vs legacy / low-graphics 2D ground pool
  const bool use3d = on && s.volumetric;
  const bool dual = use3d && s.halfWidth > 0.05;
  // In full 3D mode (medium+ graphics), real dual asymmetric spotlights + grazing asphalt shading light the 3D road
  // directly without a flat 2D ground pancake; on cheap (low) graphics or legacy callers, keep the ground pool.
  const bool pool = on && (!use3d || s.cheap);
  poolFrame_->visible = pool;
  if (pool && root) {
    root->updateWorldMatrix(true, false);
    poolFrame_->matrixAutoUpdate = false;
    poolFrame_->matrix.copy(root->matrixWorld).multiply(tmpM_.makeTranslation(0, 0.06, -s.front));
    poolFrame_->matrixWorldNeedsUpdate = true;
    poolLow_->visible = s.low || s.high;
    poolHigh_->visible = s.high;
    poolMat_->color.setScalar((s.cheap ? 0.55 : 0.4) * s.dark);
    poolHighMat_->color.setScalar((s.cheap ? 0.4 : 0.3) * s.dark);
  }

  // Volumetric 3D cones & glowing headlamp coronas
  if (use3d && !volAdded_) {
    volAdded_ = true;
    scene_->add(volFrame_);
  } else if (!use3d && volAdded_) {
    volAdded_ = false;
    scene_->remove(volFrame_);
  }
  volFrame_->visible = use3d;
  if (use3d && root) {
    root->updateWorldMatrix(true, false);
    volFrame_->matrixAutoUpdate = false;
    volFrame_->matrix.copy(root->matrixWorld);
    volFrame_->matrixWorldNeedsUpdate = true;
    const double hw = dual ? s.halfWidth : 0.0;
    const double y = s.height;
    const double z = -s.front - 0.04;
    // Atmospheric scattering boosts volumetric beam visibility realistically in fog, rain, and snow.
    const double haze = std::clamp((520.0 - s.visibility) / 440.0, 0.0, 1.0);
    uHaze_->value = haze;
    const double lowGain = (0.11 + 0.34 * haze) * s.dark;
    const double highGain = (0.15 + 0.40 * haze) * s.dark;
    uLowIntensity_->value = !s.cheap && (s.low || s.high) ? lowGain : 0.0;
    uHighIntensity_->value = !s.cheap && s.high ? highGain : 0.0;
    volLowL_->visible = !s.cheap && (s.low || s.high);
    volLowR_->visible = !s.cheap && dual && (s.low || s.high);
    volHighL_->visible = !s.cheap && s.high;
    volHighR_->visible = !s.cheap && dual && s.high;
    volLowL_->position.set(-hw, y, z);
    volLowR_->position.set(hw, y, z);
    volHighL_->position.set(-hw, y, z);
    volHighR_->position.set(hw, y, z);
    // Glowing 3D headlamp lens coronas (visible even on low graphics)
    const double corona = (s.high ? 0.72 : 0.48) * (0.65 + 0.35 * s.dark);
    lensMat_->color.setRGB(s.high ? 1.0 : 1.0, s.high ? 0.98 : 0.94, s.high ? 0.96 : 0.85).multiplyScalar(0.75 * s.dark + 0.15);
    lensL_->visible = true;
    lensL_->position.set(-hw, y, z - 0.03);
    lensL_->scale.set(corona, corona, 1);
    lensR_->visible = dual;
    lensR_->position.set(hw, y, z - 0.03);
    lensR_->scale.set(corona, corona, 1);
  }

  // the spotlights (medium graphics and up): into the scene while it is dark – 2.6 lane perf (issue #8 item 7): and out
  // of it again while they are off, so that by day every lit material keeps the program without the spot lights
  const bool spots = on && !s.cheap && root;
  const bool rightSpot = spots && dual;
  if (spots && !added_) {
    added_ = true;
    scene_->add(group);
  }
  if (rightSpot && !rightAdded_) {
    rightAdded_ = true;
    scene_->add(rightGroup_);
  } else if (!rightSpot && rightAdded_) {
    rightAdded_ = false;
    dippedRight_->intensity = 0;
    scene_->remove(rightGroup_);
  }
  if (!spots) {
    dipped_->intensity = 0;
    main_->intensity = 0;
    dippedRight_->intensity = 0;
    if (added_) {
      added_ = false;
      scene_->remove(group);
    }
    return;
  }
  root->updateWorldMatrix(true, false);
  const Matrix4& mw = root->matrixWorld;
  if (use3d) {
    const double hw = dual ? s.halfWidth : 0.0;
    // Left (or single motorcycle) dipped projector: crisp cut-off ahead & slightly down
    dipped_->distance = dual ? 92.0 : 105.0;
    dipped_->angle = 0.46;
    dipped_->penumbra = 0.82;
    dipped_->decay = 1.38;
    lamp_.set(-hw, s.height, -s.front - 0.08).applyMatrix4(mw);
    dipped_->position.copy(lamp_);
    dipped_->target->position.copy(aim_.set(dual ? (-hw * 0.35 + 0.35) : 1.4, s.height - 1.05, -s.front - 40).applyMatrix4(mw));
    dipped_->target->updateMatrixWorld();
    dipped_->intensity = (dual ? 225.0 : 320.0) * s.dark;
    if (rightSpot) {
      // Right asymmetric ECE R112 dipped projector: throws further along the right kerb, signs, and verge
      dippedRight_->penumbra = 0.82;
      dippedRight_->decay = 1.38;
      lamp_.set(hw, s.height, -s.front - 0.08).applyMatrix4(mw);
      dippedRight_->position.copy(lamp_);
      dippedRight_->target->position.copy(aim_.set(hw + 3.4, s.height - 0.85, -s.front - 58).applyMatrix4(mw));
      dippedRight_->target->updateMatrixWorld();
      dippedRight_->intensity = 285.0 * s.dark;
    }
    // Main (high) beam: long-range bright crisp white throw illuminating hills, signs, trees, and oncoming curves
    main_->distance = 260.0;
    main_->angle = 0.40;
    main_->penumbra = 0.58;
    main_->decay = 1.3;
    lamp_.set(0, s.height + 0.05, -s.front - 0.08).applyMatrix4(mw);
    main_->position.copy(lamp_);
    main_->target->position.copy(aim_.set(0, s.height - 0.5, -s.front - 140).applyMatrix4(mw));
    main_->target->updateMatrixWorld();
    main_->intensity = s.high ? 2300.0 * s.dark : 0.0;
  } else {
    // Legacy single-projector behavior (preserved for render_far_test compatibility)
    dipped_->distance = 95;
    dipped_->angle = 0.42;
    dipped_->penumbra = 0.85;
    dipped_->decay = 1.5;
    main_->distance = 240;
    main_->angle = 0.3;
    main_->penumbra = 0.6;
    main_->decay = 1.5;
    lamp_.set(0, s.height, -s.front - 0.1).applyMatrix4(mw);
    dipped_->position.copy(lamp_);
    dipped_->target->position.copy(aim_.set(1.6, s.height - 0.95, -s.front - 35).applyMatrix4(mw));
    dipped_->target->updateMatrixWorld();
    dipped_->intensity = 320 * s.dark;
    main_->position.copy(lamp_);
    main_->target->position.copy(aim_.set(0, s.height - 0.6, -s.front - 120).applyMatrix4(mw));
    main_->target->updateMatrixWorld();
    main_->intensity = s.high ? 1700 * s.dark : 0;
  }
}

StreetLightPool::StreetLightPool(const ObjectPtr& scene) : scene_(scene) {
  group_->name = "streetlights:3d";
  lights_.reserve(MAX_LIGHTS);
  for (int i = 0; i < MAX_LIGHTS; i++) {
    auto l = pointLight(Color(0xffd79a), 0.0, 32.0, 1.45);
    l->castShadow = false;
    lights_.push_back(l);
  }
}

void StreetLightPool::update(const std::vector<Vector3>& heads, const Vector3& refPos, double dark, int budget) {
  const double on = std::clamp((dark - 0.05) / 0.45, 0.0, 1.0);
  const int wantBudget = (on > 0.01 && budget > 0) ? std::clamp(budget, 0, MAX_LIGHTS) : 0;

  if (wantBudget != attachedBudget_) {
    if (attachedBudget_ > 0 && scene_) scene_->remove(group_);
    for (int i = 0; i < attachedBudget_; i++) group_->remove(lights_[static_cast<size_t>(i)]);
    for (int i = 0; i < wantBudget; i++) {
      lights_[static_cast<size_t>(i)]->intensity = 0.0;
      group_->add(lights_[static_cast<size_t>(i)]);
    }
    if (wantBudget > 0 && scene_) scene_->add(group_);
    attachedBudget_ = wantBudget;
  }

  activeCount_ = 0;
  if (wantBudget == 0) return;

  for (int i = 0; i < wantBudget; i++) {
    Light& l = *lights_[static_cast<size_t>(i)];
    if (static_cast<size_t>(i) < heads.size()) {
      const Vector3& h = heads[static_cast<size_t>(i)];
      const double dist = std::hypot(h.x - refPos.x, h.z - refPos.z);
      // Smooth distance envelope prevents any visual pop when entering/leaving range
      const double fade = std::clamp((62.0 - dist) / 18.0, 0.0, 1.0);
      l.position.set(h.x, h.y - 0.36, h.z);
      l.distance = 28.0;
      l.decay = 1.62;
      l.intensity = 44.0 * on * fade;
      if (l.intensity > 0.5) activeCount_++;
    } else {
      l.intensity = 0.0;
    }
  }
}

TrafficGlow::TrafficGlow()
    : pos_(attr(std::vector<float>(MAX_POINTS * 3), 3)), col_(attr(std::vector<float>(MAX_POINTS * 3), 3)), size_(attr(std::vector<float>(MAX_POINTS), 1)) {
  pos_->setDynamic();
  col_->setDynamic();
  size_->setDynamic();
  geo_->setAttribute("position", pos_);
  geo_->setAttribute("color", col_);
  geo_->setAttribute("aSize", size_);
  geo_->setDrawRange(0, 0);
  MaterialParams params;
  params.transparent = true;
  params.depthWrite = false;
  params.blending = Blending::Additive;
  const MaterialPtr mat = shaderMaterial(
      R"GLSL(
        attribute float aSize;
        attribute vec3 color;
        uniform float uScale;
        varying vec3 vColor;
        void main() {
          vColor = color;
          vec4 mv = modelViewMatrix * vec4(position, 1.0);
          gl_Position = projectionMatrix * mv;
          // (a lamp far off stays a dot of a pixel or two)
          gl_PointSize = max(2.0, aSize * uScale / max(0.5, -mv.z));
        })GLSL",
      R"GLSL(
        varying vec3 vColor;
        void main() {
          float d = length(gl_PointCoord - 0.5) * 2.0;
          if (d > 1.0) discard;
          float k = exp(-d * d * 7.0) + 0.6 * pow(1.0 - d, 6.0);
          gl_FragColor = vec4(vColor * k, 1.0);
          #include <tonemapping_fragment>
          #include <colorspace_fragment>
        })GLSL",
      {{"uScale", uScale_}}, params);
  points = make<Points>(geo_, mat);
  points->frustumCulled = false;
  points->renderOrder = 5;
  points->name = "traffic lamps";
  points->visible = false;

  // 2.7.1: 3D instanced traffic volumetric headlight cones, forward asphalt light pools, and rear brake road glow
  beams->name = "traffic beams 3d";
  coneMesh_ = make<InstancedMesh>(volumetricBeamGeometry(20.0, 0.11, 1.85, -0.048, 0.0), instancedTrafficBeamMaterial(uBeamIntensity_, uBeamHaze_), MAX_BEAM_CARS * 2);
  coneMesh_->name = "traffic volumetric cones";
  coneMesh_->count = 0;
  coneMesh_->frustumCulled = false;
  coneMesh_->renderOrder = 4;
  coneMesh_->instanceMatrix->setDynamic();

  roadPoolMat_ = basic({.color = Color(WARM),
                        .vertexColors = true,
                        .transparent = true,
                        .depthWrite = false,
                        .fog = false,
                        .toneMapped = false,
                        .blending = Blending::Additive,
                        .polygonOffset = true,
                        .polygonOffsetFactor = -2,
                        .polygonOffsetUnits = -4});
  roadPoolMesh_ = make<InstancedMesh>(poolGeometry(-0.6, -24.0, 0.95, 4.2, 0.6), roadPoolMat_, MAX_BEAM_CARS);
  roadPoolMesh_->name = "traffic headlight pools";
  roadPoolMesh_->count = 0;
  roadPoolMesh_->frustumCulled = false;
  roadPoolMesh_->renderOrder = 2;
  roadPoolMesh_->instanceMatrix->setDynamic();

  brakePoolMat_ = basic({.color = Color(0xff2014),
                         .vertexColors = true,
                         .transparent = true,
                         .depthWrite = false,
                         .fog = false,
                         .toneMapped = false,
                         .blending = Blending::Additive,
                         .polygonOffset = true,
                         .polygonOffsetFactor = -2,
                         .polygonOffsetUnits = -4});
  brakePoolMesh_ = make<InstancedMesh>(brakePoolGeometry(), brakePoolMat_, MAX_BEAM_CARS);
  brakePoolMesh_->name = "traffic brake pools";
  brakePoolMesh_->count = 0;
  brakePoolMesh_->frustumCulled = false;
  brakePoolMesh_->renderOrder = 2;
  brakePoolMesh_->instanceMatrix->setDynamic();

  beams->add(roadPoolMesh_, brakePoolMesh_, coneMesh_);
  beams->visible = false;

  spotGroup_->name = "traffic spotlights 3d";
  spots_.reserve(MAX_SPOT_CARS);
  for (int i = 0; i < MAX_SPOT_CARS; i++) {
    auto s = spotLight(Color(WARM), 0.0, 58.0, 0.48, 0.78, 1.40);
    s->castShadow = false;
    spots_.push_back(s);
  }
}

void TrafficGlow::attachScene(const ObjectPtr& scene) {
  if (scene_ == scene) return;
  if (scene_ && attachedSpotBudget_ > 0) scene_->remove(spotGroup_);
  scene_ = scene;
  attachedSpotBudget_ = 0;
  activeSpotCount_ = 0;
}

void TrafficGlow::setCarRigs(std::unordered_map<int, CarRigInfo> rigs, double simTime) {
  carRigs_ = std::move(rigs);
  simTime_ = simTime;
  hasSimTime_ = true;
}

const TrafficGlow::CarRigInfo* TrafficGlow::carRig(int id) const {
  const auto it = carRigs_.find(id);
  return it != carRigs_.end() ? &it->second : nullptr;
}

void TrafficGlow::update(const std::vector<GlowCar>& cars, double dark, const Camera& camera, double heightPx,
                         const std::function<bool(int id)>& high, double glare, int detail, double visibility) {
  const bool show = dark > 0.05 && !cars.empty();
  points->visible = show;

  // Manage real 3D traffic SpotLight pool cleanly (0 slots by day or below High preset!)
  const int wantSpotBudget = (!show || !scene_ || detail < 3) ? 0 : (detail >= 5 ? 3 : detail >= 4 ? 2 : 1);
  if (wantSpotBudget != attachedSpotBudget_) {
    if (attachedSpotBudget_ > 0 && scene_) scene_->remove(spotGroup_);
    for (int i = 0; i < attachedSpotBudget_; i++) {
      spotGroup_->remove(spots_[static_cast<size_t>(i)]);
      spotGroup_->remove(spots_[static_cast<size_t>(i)]->target);
    }
    for (int i = 0; i < wantSpotBudget; i++) {
      spots_[static_cast<size_t>(i)]->intensity = 0.0;
      spotGroup_->add(spots_[static_cast<size_t>(i)], spots_[static_cast<size_t>(i)]->target);
    }
    if (wantSpotBudget > 0 && scene_) scene_->add(spotGroup_);
    attachedSpotBudget_ = wantSpotBudget;
  }

  activeBeamCars_ = 0;
  activeSpotCount_ = 0;
  if (!show) {
    beams->visible = false;
    coneMesh_->count = 0;
    roadPoolMesh_->count = 0;
    brakePoolMesh_->count = 0;
    return;
  }

  uScale_->value = heightPx / (2 * std::tan((camera.fov * PI) / 360));
  const double cx = camera.position.x;
  const double cz = camera.position.z;
  const double anchorX = std::isfinite(cx) ? std::floor(cx / 500.0) * 500.0 : 0.0;
  const double anchorZ = std::isfinite(cz) ? std::floor(cz / 500.0) * 500.0 : 0.0;
  points->position.set(anchorX, 0.0, anchorZ);
  points->updateMatrix();
  beams->position.set(anchorX, 0.0, anchorZ);
  beams->updateMatrix();
  std::vector<float>& pos = pos_->f32;
  std::vector<float>& col = col_->f32;
  std::vector<float>& size = size_->f32;
  int n = 0;
  const auto put = [&](double x, double y, double z, double r, double g, double b, double s) {
    if (n >= MAX_POINTS) return;
    const size_t k = static_cast<size_t>(n);
    pos[k * 3] = static_cast<float>(x - anchorX);
    pos[k * 3 + 1] = static_cast<float>(y);
    pos[k * 3 + 2] = static_cast<float>(z - anchorZ);
    col[k * 3] = static_cast<float>(r);
    col[k * 3 + 1] = static_cast<float>(g);
    col[k * 3 + 2] = static_cast<float>(b);
    size[k] = static_cast<float>(s);
    n++;
  };

  struct RankedCar {
    double dist;
    const GlowCar* car;
    bool litHigh;
  };
  std::vector<RankedCar> nearCars;
  nearCars.reserve(std::min<size_t>(cars.size(), 64));

  for (const GlowCar& c : cars) {
    const double dx = cx - c.x;
    const double dz = cz - c.z;
    const double d2 = dx * dx + dz * dz;
    if (d2 > 900 * 900) continue;
    const double dist = std::sqrt(d2);
    const double d = dist == 0 || dist != dist ? 1 : dist;
    const double fx = -std::sin(c.yaw);
    const double fz = -std::cos(c.yaw);
    // (seen from in front, or from behind: how squarely)
    const double face = (fx * dx + fz * dz) / d;
    const bool big = c.length > 7;
    const double half = c.length / 2;
    const double side = c.width / 2 - 0.28;
    const bool lit = high(c.id);
    if (dist < 155.0) nearCars.push_back({dist, &c, lit});

    // For traffic vehicles with an active 3D ExpVehicleRig, smoothly fade out duplicate rear dots closer than 55 m,
    // since accurate 3D lamp overlays are already rendered by the rig itself.
    double rearFade = 1.0;
    if (c.hasExpRig) {
      const double u = std::clamp((dist - 35.0) / 20.0, 0.0, 1.0);
      rearFade = u * u * (3.0 - 2.0 * u);
    }

    if (face > 0.05) {
      const double k = dark * face * face * (lit ? 2.2 + 3 * glare : 1.1);
      const double s = lit ? 1.6 + 5 * glare : 0.75;
      const double hy = big ? 0.9 : 0.66;
      for (const double sg : {-1.0, 1.0}) {
        const Vector3 p = localToWorld(c, side * sg, hy, -(half + 0.12));
        put(p.x, p.y, p.z, k, k * 0.96, k * 0.86, s);
      }
    } else if (face < -0.05 && rearFade > 0.01) {
      const double k = dark * face * face * (c.braking ? 1.6 : 0.7) * rearFade;
      const double hy = big ? 1.0 : 0.88;
      if (c.hasRearAnchors) {
        if (c.hasTailL) {
          const Vector3 p = localToWorld(c, c.tailL.x, c.tailL.y, c.tailL.z + 0.005);
          put(p.x, p.y, p.z, k, k * 0.06, k * 0.04, c.braking ? 0.7 : 0.45);
        }
        if (c.hasTailR) {
          const Vector3 p = localToWorld(c, c.tailR.x, c.tailR.y, c.tailR.z + 0.005);
          put(p.x, p.y, p.z, k, k * 0.06, k * 0.04, c.braking ? 0.7 : 0.45);
        }
      } else {
        for (const double sg : {-1.0, 1.0}) {
          const Vector3 p = localToWorld(c, side * sg, hy, half + 0.005);
          put(p.x, p.y, p.z, k, k * 0.06, k * 0.04, c.braking ? 0.7 : 0.45);
        }
      }
      // Bright white reverse lamps when reversing
      if (c.reverse) {
        const double rk = dark * face * face * 1.45 * rearFade;
        if (c.hasRearAnchors) {
          if (c.hasRevL) {
            const Vector3 p = localToWorld(c, c.revL.x, c.revL.y, c.revL.z + 0.005);
            put(p.x, p.y, p.z, rk, rk * 0.98, rk * 0.95, 0.58);
          }
          if (c.hasRevR) {
            const Vector3 p = localToWorld(c, c.revR.x, c.revR.y, c.revR.z + 0.005);
            put(p.x, p.y, p.z, rk, rk * 0.98, rk * 0.95, 0.58);
          }
        } else {
          for (const double sg : {-1.0, 1.0}) {
            const Vector3 p = localToWorld(c, (side * 0.78) * sg, hy - 0.04, half + 0.005);
            put(p.x, p.y, p.z, rk, rk * 0.98, rk * 0.95, 0.58);
          }
        }
      }
    }

    // Vivid amber flashing turn signals (visible from front, rear, and side angles!)
    if (c.blinker != 0 && c.blinkOn) {
      const double sg = c.blinker > 0 ? 1.0 : -1.0;
      const double bk = dark * 1.65;
      const double hyF = big ? 0.92 : 0.66;
      const double hyR = big ? 1.02 : 0.84;
      if (face > -0.35) {
        const Vector3 p = localToWorld(c, (side + 0.06) * sg, hyF, -(half + 0.13));
        put(p.x, p.y, p.z, bk, bk * 0.56, bk * 0.03, 0.68);
      }
      if (face < 0.35 && rearFade > 0.01) {
        const double rbk = bk * rearFade;
        if (c.hasRearAnchors) {
          if (c.blinker < 0 && c.hasTurnL) {
            const Vector3 p = localToWorld(c, c.turnL.x, c.turnL.y, c.turnL.z + 0.005);
            put(p.x, p.y, p.z, rbk, rbk * 0.56, rbk * 0.03, 0.68);
          } else if (c.blinker > 0 && c.hasTurnR) {
            const Vector3 p = localToWorld(c, c.turnR.x, c.turnR.y, c.turnR.z + 0.005);
            put(p.x, p.y, p.z, rbk, rbk * 0.56, rbk * 0.03, 0.68);
          }
        } else {
          const Vector3 p = localToWorld(c, (side + 0.04) * sg, hyR, half + 0.005);
          put(p.x, p.y, p.z, rbk, rbk * 0.56, rbk * 0.03, 0.68);
        }
      }
    }
  }
  geo_->setDrawRange(0, n);
  for (const char* name : {"position", "color", "aSize"}) {
    const AttrPtr a = geo_->getAttribute(name);
    a->clearUpdateRanges();
    a->addUpdateRange(0, static_cast<size_t>(n) * static_cast<size_t>(a->itemSize));
    a->needsUpdate();
  }

  // 2.7.1: 3D volumetric headlight beams, road illumination pools & real 3D SpotLights for nearest traffic cars
  const int maxBeamCars = detail <= 1 ? 0 : (detail == 2 ? 6 : detail == 3 ? 10 : detail == 4 ? 14 : MAX_BEAM_CARS);
  if (maxBeamCars > 0 && !nearCars.empty()) {
    std::sort(nearCars.begin(), nearCars.end(), [](const RankedCar& a, const RankedCar& b) { return a.dist < b.dist; });
    const double haze = std::clamp((520.0 - visibility) / 440.0, 0.0, 1.0);
    uBeamHaze_->value = haze;
    const double beamBoost = detail >= 5 ? 1.15 : (detail >= 4 ? 1.05 : 0.95);
    uBeamIntensity_->value = dark * (0.055 + 0.20 * haze) * beamBoost;
    roadPoolMat_->color.setRGB(1.0, 0.93, 0.80).multiplyScalar(dark * (detail >= 3 ? 0.18 : 0.32));
    brakePoolMat_->color.setRGB(1.0, 0.10, 0.05).multiplyScalar(dark * (detail >= 4 ? 0.36 : 0.28));

    int cones = 0, pools = 0, brakes = 0;
    Matrix4 m4;
    Quaternion q;
    Color tint;
    const Vector3 up(0, 1, 0);
    const size_t beamLimit = std::min<size_t>(nearCars.size(), static_cast<size_t>(maxBeamCars));
    for (size_t i = 0; i < beamLimit; i++) {
      const GlowCar& c = *nearCars[i].car;
      const bool litHigh = nearCars[i].litHigh;
      const bool big = c.length > 7;
      const double half = c.length * 0.5;
      const double side = std::max(0.35, c.width * 0.5 - 0.26);
      const double hy = c.y + (big ? 0.90 : 0.66);
      const double fx = -std::sin(c.yaw);
      const double fz = -std::cos(c.yaw);
      const double rx = -fz;
      const double rz = fx;
      q.setFromAxisAngle(up, c.yaw);

      // Paired left/right 3D volumetric headlight cones
      const double lenScale = litHigh ? 1.45 : (big ? 1.10 : 1.0);
      const bool xenon = (c.id % 3) == 0 && !big;
      tint.setRGB(xenon ? 0.92 : 1.0, xenon ? 0.96 : 0.93, xenon ? 1.0 : 0.80);
      if (litHigh) tint.multiplyScalar(1.35);
      for (const double sg : {-1.0, 1.0}) {
        if (cones >= MAX_BEAM_CARS * 2) break;
        const double px = c.x + fx * (half + 0.08) + rx * side * sg - anchorX;
        const double pz = c.z + fz * (half + 0.08) + rz * side * sg - anchorZ;
        m4.compose(Vector3(px, hy, pz), q, Vector3(1.0, 1.0, lenScale));
        coneMesh_->setMatrixAt(cones, m4);
        coneMesh_->setColorAt(cones, tint);
        cones++;
      }

      // Forward headlight road light pool on the asphalt
      if (pools < MAX_BEAM_CARS) {
        const double px = c.x + fx * half - anchorX;
        const double pz = c.z + fz * half - anchorZ;
        m4.compose(Vector3(px, c.y + 0.05, pz), q, Vector3(1.0, 1.0, litHigh ? 1.35 : 1.0));
        roadPoolMesh_->setMatrixAt(pools, m4);
        pools++;
      }

      // Rear red brake road reflection behind braking vehicles (pitch-oriented from actual zRear, +0.025 m lift)
      if (c.braking && brakes < MAX_BEAM_CARS) {
        const double zRear = (c.hasRearAnchors && c.zRear > 0.2) ? c.zRear : half;
        Quaternion qPitch;
        qPitch.setFromEuler(Euler(c.pitch, c.yaw, 0.0, Euler::YXZ));
        Vector3 pRear = localToWorld(c, 0.0, 0.025, zRear);
        pRear.x -= anchorX;
        pRear.z -= anchorZ;
        m4.compose(pRear, qPitch, Vector3(1.0, 1.0, 1.0));
        brakePoolMesh_->setMatrixAt(brakes, m4);
        brakes++;
      }
      activeBeamCars_++;
    }

    coneMesh_->count = cones;
    roadPoolMesh_->count = pools;
    brakePoolMesh_->count = brakes;
    if (cones > 0) {
      coneMesh_->instanceMatrix->needsUpdate();
      if (coneMesh_->instanceColor) coneMesh_->instanceColor->needsUpdate();
    }
    if (pools > 0) roadPoolMesh_->instanceMatrix->needsUpdate();
    if (brakes > 0) brakePoolMesh_->instanceMatrix->needsUpdate();
    beams->visible = cones > 0 || pools > 0 || brakes > 0;

    // Real dynamic 3D SpotLights on the nearest 1..3 traffic vehicles (high/ultra/nomercy)
    for (int si = 0; si < wantSpotBudget; si++) {
      Light& sp = *spots_[static_cast<size_t>(si)];
      if (static_cast<size_t>(si) < nearCars.size() && nearCars[static_cast<size_t>(si)].dist < 68.0) {
        const GlowCar& c = *nearCars[static_cast<size_t>(si)].car;
        const bool litHigh = nearCars[static_cast<size_t>(si)].litHigh;
        const double distFade = std::clamp((68.0 - nearCars[static_cast<size_t>(si)].dist) / 18.0, 0.0, 1.0);
        const bool big = c.length > 7;
        const double half = c.length * 0.5;
        const double hy = c.y + (big ? 0.92 : 0.68);
        const double fx = -std::sin(c.yaw);
        const double fz = -std::cos(c.yaw);
        const double rx = -fz;
        const double rz = fx;
        const bool xenon = (c.id % 3) == 0 && !big;
        sp.color.setRGB(xenon ? 0.94 : 1.0, xenon ? 0.97 : 0.94, xenon ? 1.0 : 0.84);
        sp.position.set(c.x + fx * (half + 0.12), hy, c.z + fz * (half + 0.12));
        // Aim forward and gently down onto the road ahead of the traffic car
        const double aimDist = litHigh ? 48.0 : 28.0;
        sp.target->position.set(c.x + fx * (half + aimDist) + rx * 0.9, c.y + 0.15, c.z + fz * (half + aimDist) + rz * 0.9);
        sp.target->updateMatrixWorld();
        sp.distance = litHigh ? 78.0 : 48.0;
        sp.angle = litHigh ? 0.44 : 0.50;
        sp.penumbra = 0.80;
        sp.decay = 1.50;
        sp.intensity = (litHigh ? 245.0 : 125.0) * dark * distFade;
        if (sp.intensity > 0.5) activeSpotCount_++;
      } else {
        sp.intensity = 0.0;
      }
    }
  } else {
    beams->visible = false;
    coneMesh_->count = 0;
    roadPoolMesh_->count = 0;
    brakePoolMesh_->count = 0;
    for (int si = 0; si < wantSpotBudget; si++) spots_[static_cast<size_t>(si)]->intensity = 0.0;
  }
}

}  // namespace fs
