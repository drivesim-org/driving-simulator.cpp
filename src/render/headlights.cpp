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
}

void TrafficGlow::update(const std::vector<GlowCar>& cars, double dark, const Camera& camera, double heightPx, const std::function<bool(int id)>& high, double glare) {
  const bool show = dark > 0.05 && cars.size() > 0;
  points->visible = show;
  if (!show) return;
  uScale_->value = heightPx / (2 * std::tan((camera.fov * PI) / 360));
  const double cx = camera.position.x;
  const double cz = camera.position.z;
  std::vector<float>& pos = pos_->f32;
  std::vector<float>& col = col_->f32;
  std::vector<float>& size = size_->f32;
  int n = 0;
  const auto put = [&](double x, double y, double z, double r, double g, double b, double s) {
    if (n >= MAX_POINTS) return;
    const size_t k = static_cast<size_t>(n);
    pos[k * 3] = static_cast<float>(x);
    pos[k * 3 + 1] = static_cast<float>(y);
    pos[k * 3 + 2] = static_cast<float>(z);
    col[k * 3] = static_cast<float>(r);
    col[k * 3 + 1] = static_cast<float>(g);
    col[k * 3 + 2] = static_cast<float>(b);
    size[k] = static_cast<float>(s);
    n++;
  };
  for (const GlowCar& c : cars) {
    const double dx = cx - c.x;
    const double dz = cz - c.z;
    const double d2 = dx * dx + dz * dz;
    if (d2 > 900 * 900) continue;
    // (`Math.sqrt(d2) || 1`)
    const double dist = std::sqrt(d2);
    const double d = dist == 0 || dist != dist ? 1 : dist;
    const double fx = -std::sin(c.yaw);
    const double fz = -std::cos(c.yaw);
    const double rx = -fz;
    const double rz = fx;
    // (seen from in front, or from behind: how squarely)
    const double face = (fx * dx + fz * dz) / d;
    const bool big = c.length > 7;
    const double half = c.length / 2;
    const double side = c.width / 2 - 0.28;
    if (face > 0.05) {
      const bool lit = high(c.id);
      const double k = dark * face * face * (lit ? 2.2 + 3 * glare : 1.1);
      const double s = lit ? 1.6 + 5 * glare : 0.75;
      const double hy = c.y + (big ? 0.9 : 0.66);
      for (const double sg : {-1.0, 1.0}) put(c.x + fx * (half + 0.12) + rx * side * sg, hy, c.z + fz * (half + 0.12) + rz * side * sg, k, k * 0.96, k * 0.86, s);
    } else if (face < -0.05) {
      const double k = dark * face * face * (c.braking ? 1.6 : 0.7);
      const double hy = c.y + (big ? 1.0 : 0.88);
      for (const double sg : {-1.0, 1.0}) put(c.x - fx * (half + 0.08) + rx * side * sg, hy, c.z - fz * (half + 0.08) + rz * side * sg, k, k * 0.06, k * 0.04, c.braking ? 0.7 : 0.45);
    }
  }
  geo_->setDrawRange(0, n);
  for (const char* name : {"position", "color", "aSize"}) {
    const AttrPtr a = geo_->getAttribute(name);
    a->clearUpdateRanges();
    a->addUpdateRange(0, static_cast<size_t>(n) * static_cast<size_t>(a->itemSize));
    a->needsUpdate();
  }
}

}  // namespace fs
