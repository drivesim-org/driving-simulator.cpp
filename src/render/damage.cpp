// SPDX-License-Identifier: AGPL-3.0-only
/*
 * VehicleDamageRig -- Soft-Body Destruction, Structural Internals & Crash VFX
 * ===========================================================================
 * Pipeline role & callers:
 *   Bridges the 44-node, ~150-beam elastoplastic JBeamChassis (`sim/jbeam`) to
 *   live Blender GLB (`render/expvehicle`, ExpVehicleRig) and procedural
 *   (`render/car`, VehicleModel) vehicles plus world VFX (`damage:worldFx`).
 *   Active in opt-in "realistic" mode (skipping aircraft, trams, bikes, peds):
 *   - `game/game_drive`: attaches to player vehicle, feeds `LocalImpact` hits,
 *     steps with Crash-Test `timeScale` (F8 0.10x), and calls `syncToHealth()`.
 *   - `game/crashtest`: attaches a secondary rig via `attachToGroup()` to
 *     oncoming GLBs (`golf4`, `bora`, `box_truck_12t`) and spills water barrels.
 *   - `render/expvehicle`: tracked across async LOD swaps via `buildId()` in
 *     `syncTargetRig()`; applies panel/mirror/wheel/lamp damage & `clearDamage()`.
 *   - `ui/healthpanel`: reads `VehicleHealth` updated by `syncToHealth()`
 *     (SRS airbag, lamp kill, wheel shear, fluid leaks, `maxCrushCm`).
 *
 * Opt-in JBeam-to-mesh skinning & deformation model:
 *   Meshes are captured lazily on first impact, skipping wheels/tires/brakes
 *   across all LODs and isolating rigid mechanical roots (`engine_`, `clutch_`,
 *   `steeringcolumn`) in `RigidPartTrack`. Non-engine meshes run <=2 passes of
 *   watertight red-green subdivision (`subdivideCoarseCrumpleZone`, 0.16 m) in
 *   front/rear crumple zones. Vertices bind to top-4 `JBeamNode`s via zone
 *   affinity (`Hood`, `Roof`, `Trunk`, Union-Find bumper islands) and smooth
 *   Shepard weights `1/(d^2 + 0.068)^1.5`. Progressive 120-200 ms JBeam waves
 *   accumulate plastic crush: flat-wall and 40% offset barrier hits deform rails
 *   asymmetrically (yawing radiator/crossbeam, rolling hood), while rigid-pole
 *   hits layer a 3-stage geometric U/V nose wrap, flank pull, and 2D cylinder
 *   non-penetration clamp. Hoods pin at `hoodZHinge` with a transverse V-tent
 *   arch (`hoodTentLift`) clamped ahead of the windshield; inner door/hood liners
 *   recess inward; vertices clamp magnitude, NaN, and cabin/roof/ground bounds.
 *
 * Detachable parts, wheels, glass, lamps, SRS airbag & internal reveals:
 *   All 10 `PanelSlot`s advance `Intact -> Deformed -> Dangling -> Detached`
 *   with spring-damper wobble, drag sparks, GLB cloning (`tryDetachGlbPart`),
 *   or bumper-island extraction (`tryDetachBumperIsland`); front doors jam ajar
 *   on frontal crush and tear off on lateral shear. Wheels apply JBeam camber/toe
 *   and spawn gyro-stabilized rolling/tipping debris on shear. A 512x512 spiderweb
 *   windshield overlay (`damage:windscreenCrack`) tracks cowl/A-pillar collapse
 *   inside & out. Corner lamps measure inward-only crush (gating inner bumper
 *   crush on pole hits or `outerCorner >= 0.07 m` to preserve the intact lamp on
 *   40% offset hits; Flickering >= 0.20/55 mm, Killed >= 0.46/140 mm or pole >= 0.42).
 *   Frontal hits > 9.72 m/s (35 km/h) deploy a pleated SRS airbag (45 ms pop +
 *   talc wisps). `damage:internals` reveals folding rails, crash boxes, front &
 *   `damage:rearBeam`, radiator+fan, 4 struts/arms, and engine bay if `!hasGlbEngine_`.
 *
 * Smoke/steam/spark debris lifecycle & repair reset invariants:
 *   World VFX pools cap FIFO counts (`debris_ <= 32`, `particles_ <= 260`,
 *   `puddles_ <= 36`) for sparks, glass crumbs, crushed-bay steam/dark oil smoke,
 *   and glossy low-albedo puddles. `repair()` (KeyT / dtor) copies `restPos` and
 *   `restNor` in place into existing dynamic `BufferAttribute`s, reverts scuff
 *   materials/colors, `DeformableInternal` meshes, `jbeam_`, `worldGroup`,
 *   overlays, and `rig->clearDamage()` cleanly without leaking GPU buffers.
 */
#include "render/damage.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

#include "core/geom.h"
#include "engine/geometries.h"
#include "platform/canvas.h"
#include "render/car.h"
#include "render/expvehicle.h"
#include "render/fleet.h"
#include "render/skinmat.h"

namespace fs {

namespace {

double rand01(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return static_cast<double>(s & 0x00ffffffu) / static_cast<double>(0x01000000u);
}

double randSym(uint32_t& s) { return rand01(s) * 2.0 - 1.0; }

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

std::string lowerStr(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool containsAny(const std::string& lo, std::initializer_list<const char*> keys) {
  for (const char* k : keys)
    if (lo.find(k) != std::string::npos) return true;
  return false;
}

/** Multi-ring high-resolution spiderweb laminated windshield crack texture (crisp from BOTH cockpit POV and exterior!). */
TexturePtr shatterTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 512;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();
  g.clearRect(0, 0, S, S);

  auto drawSpiderweb = [&](double cx, double cy, double maxR, int rays, int rings, double seed) {
    // Milky PVB delamination halo around impact bullseye (highly visible in cockpit POV against bright sky!)
    CanvasGradient core = g.createRadialGradient(cx, cy, 4.0, cx, cy, maxR * 0.42);
    core.addColorStop(0.0, "rgba(244, 250, 255, 0.92)");
    core.addColorStop(0.28, "rgba(232, 244, 252, 0.62)");
    core.addColorStop(0.62, "rgba(218, 236, 248, 0.24)");
    core.addColorStop(1.0, "rgba(218, 236, 248, 0.0)");
    g.fillStyle(core);
    g.beginPath();
    g.arc(cx, cy, maxR * 0.42, 0, PI * 2.0);
    g.fill();

    // Draw dark refraction shadow pass first, then crisp bright glass-edge highlight pass
    for (int pass = 0; pass < 2; pass++) {
      const bool shadow = (pass == 0);
      const double off = shadow ? 1.5 : 0.0;
      g.strokeStyle(shadow ? "rgba(18, 28, 38, 0.52)" : "rgba(246, 252, 255, 0.96)");

      // Radiating primary & forked secondary stress cracks
      for (int i = 0; i < rays; i++) {
        const double a = (static_cast<double>(i) / rays) * 2.0 * PI + std::sin(i * 3.1 + seed) * 0.09;
        const double r1 = maxR * (0.16 + 0.10 * std::fmod(i * 1.7 + seed, 1.0));
        const double r2 = maxR * (0.48 + 0.22 * std::fmod(i * 2.3 + seed, 1.0));
        const double r3 = maxR * (0.78 + 0.34 * std::fmod(i * 1.3 + seed, 1.0));
        g.lineWidth(shadow ? 3.2 : (i % 3 == 0 ? 2.4 : 1.55));
        g.beginPath();
        g.moveTo(cx + off, cy + off);
        const double x1 = cx + std::cos(a + 0.04) * r1 + off;
        const double y1 = cy + std::sin(a + 0.04) * r1 + off;
        const double x2 = cx + std::cos(a - 0.05) * r2 + off;
        const double y2 = cy + std::sin(a - 0.05) * r2 + off;
        const double x3 = cx + std::cos(a + 0.03) * r3 + off;
        const double y3 = cy + std::sin(a + 0.03) * r3 + off;
        g.lineTo(x1, y1);
        g.lineTo(x2, y2);
        g.lineTo(x3, y3);
        g.stroke();

        // Forked secondary branch halfway out
        if (i % 2 == 0) {
          g.lineWidth(shadow ? 2.2 : 1.2);
          g.beginPath();
          g.moveTo(x1, y1);
          const double fa = a + ((i % 4 == 0) ? 0.24 : -0.24);
          g.lineTo(x1 + std::cos(fa) * (maxR * 0.32), y1 + std::sin(fa) * (maxR * 0.32));
          g.stroke();
        }
      }

      // Multi-ring jagged concentric spiderweb stress rings
      for (int k = 1; k <= rings; k++) {
        const double frac = static_cast<double>(k) / static_cast<double>(rings);
        const double rad = maxR * (0.09 + frac * frac * 0.86);
        g.lineWidth(shadow ? 2.4 : (k <= 4 ? 1.85 : 1.25));
        g.beginPath();
        const int segs = 28;
        for (int j = 0; j <= segs; j++) {
          const double a = (static_cast<double>(j) / segs) * 2.0 * PI;
          const double jitter = 0.88 + 0.18 * std::sin(j * 3.7 + k * 1.9 + seed) + 0.06 * std::cos(j * 7.1 - k);
          const double px = cx + std::cos(a) * rad * jitter + off;
          const double py = cy + std::sin(a) * rad * jitter + off;
          if (j == 0) g.moveTo(px, py);
          else g.lineTo(px, py);
        }
        g.stroke();
      }
    }
  };

  // Primary bullseye right in front of driver's lower-left field of view + secondary passenger-side impact web
  drawSpiderweb(172.0, 290.0, 245.0, 34, 9, 0.7);
  drawSpiderweb(358.0, 224.0, 178.0, 22, 6, 2.4);

  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->needsUpdate();
  return tex;
}

/** Woven warm off-white SRS nylon airbag fabric texture with stitched circular seam & subtle folds. */
TexturePtr airbagFabricTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 256;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();

  // Base warm off-white woven polyamide nylon
  CanvasGradient bg = g.createRadialGradient(128, 128, 12, 128, 128, 128);
  bg.addColorStop(0.0, "#f2efe6");
  bg.addColorStop(0.65, "#e6e1d5");
  bg.addColorStop(1.0, "#ccc6b8");
  g.fillStyle(bg);
  g.fillRect(0, 0, S, S);

  // Subtle radial fabric crease folds radiating from center tether
  g.strokeStyle("rgba(110, 104, 94, 0.22)");
  g.lineWidth(3.0);
  for (int i = 0; i < 14; i++) {
    const double a = (static_cast<double>(i) / 14.0) * 2.0 * PI + 0.18;
    g.beginPath();
    g.moveTo(128 + std::cos(a) * 34, 128 + std::sin(a) * 34);
    g.lineTo(128 + std::cos(a + 0.08) * 124, 128 + std::sin(a + 0.08) * 124);
    g.stroke();
  }

  // Circular center tether stitch seam
  g.strokeStyle("rgba(78, 74, 68, 0.55)");
  g.lineWidth(2.2);
  g.beginPath();
  g.arc(128, 128, 42, 0, PI * 2.0);
  g.stroke();
  g.beginPath();
  g.arc(128, 128, 48, 0, PI * 2.0);
  g.stroke();

  // Subtle embossed SRS AIRBAG label in center
  g.fillStyle("rgba(64, 62, 58, 0.62)");
  g.font("700 18px system-ui, sans-serif");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillText("SRS AIRBAG", 128, 128);

  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->needsUpdate();
  return tex;
}

/** Sculpted inflated steering-wheel airbag pillow geometry with tether dimple & fabric wrinkles. */
std::shared_ptr<Group> buildDriverAirbagGroup() {
  auto g = make<Group>();
  g->name = "damage:driverAirbag";

  auto geo = sphereGeometry(1.0, 24, 18);
  if (AttrPtr pos = geo->getAttribute("position")) {
    for (size_t i = 0; i < pos->count(); i++) {
      double x = pos->getX(i);
      double y = pos->getY(i);
      double z = pos->getZ(i);
      const double rXY = std::hypot(x, y);
      const double ang = std::atan2(y, x);
      // Oblate inflated nylon cushion (~44 cm wide, ~42 cm tall, ~24 cm deep)
      double sx = x * 0.225;
      double sy = y * 0.215;
      double sz = z * 0.125;
      // Organic radial fabric pleats around the rim
      const double pleat = 1.0 + 0.045 * std::sin(ang * 9.0 + z * 3.0) * std::min(1.0, rXY * 1.4);
      sx *= pleat;
      sy *= pleat;
      // Subtle center tether dimple facing driver (+Z)
      if (z > 0.2 && rXY < 0.45) {
        sz -= (1.0 - rXY / 0.45) * 0.022;
      }
      // Gentle gravity sag on lower half of inflated bag
      sy -= 0.014 * (1.0 - y * 0.5);
      pos->setXYZ(i, sx, sy, sz);
    }
    pos->needsUpdate();
    geo->computeVertexNormals();
    geo->computeBoundingSphere();
  }

  static MaterialPtr bagMat = skinmat::make({.color = Color(0xffffff), .map = airbagFabricTexture()}, [] {
    skinmat::Maps m;
    m.roughness = 0.86;
    m.metallic = 0.0;
    m.allowNoMap = false;
    return m;
  });
  auto pillow = make<Mesh>(geo, bagMat);
  pillow->name = "damage:airbagPillow";
  pillow->castShadow = true;
  pillow->receiveShadow = true;

  // Torn dark-grey horn pad flaps pushed open behind the inflated pillow
  static MaterialPtr flapMat = lambert({.color = Color(0x26292e)});
  auto topFlap = make<Mesh>(boxGeometry(0.14, 0.055, 0.012), flapMat);
  topFlap->position.set(0.0, 0.12, -0.09);
  topFlap->rotation.x = -0.85;
  auto botFlap = make<Mesh>(boxGeometry(0.14, 0.055, 0.012), flapMat);
  botFlap->position.set(0.0, -0.12, -0.09);
  botFlap->rotation.x = 0.85;

  g->add(pillow, topFlap, botFlap);
  g->visible = false;
  return g;
}

/** Elongated glowing spark streak texture (white-yellow core + orange halo, smooth fade to 0 at edges). */
TexturePtr sparkStreakTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int W = 64, H = 32;
  std::vector<uint8_t> px(W * H * 4, 0);
  for (int y = 0; y < H; y++) {
    const double v = (y + 0.5) / H * 2.0 - 1.0;
    for (int x = 0; x < W; x++) {
      const double u = (x + 0.5) / W;
      const double along = (u < 0.82) ? std::pow(u / 0.82, 1.35) : std::pow((1.0 - u) / 0.18, 0.75);
      const double across = std::exp(-v * v * 7.5);
      const double halo = std::pow(std::max(0.0, 1.0 - std::abs(v)), 2.4) * 0.55;
      const double core = std::exp(-v * v * 28.0) * std::pow(along, 0.8);
      const double intensity = std::clamp(along * (across + halo), 0.0, 1.0);
      const double r = 1.0;
      const double g = std::clamp(0.45 + 0.55 * core + 0.25 * across, 0.0, 1.0);
      const double b = std::clamp(0.08 + 0.88 * core, 0.0, 1.0);
      const size_t idx = static_cast<size_t>((y * W + x) * 4);
      px[idx + 0] = static_cast<uint8_t>(std::lround(r * 255.0));
      px[idx + 1] = static_cast<uint8_t>(std::lround(g * 255.0));
      px[idx + 2] = static_cast<uint8_t>(std::lround(b * 255.0));
      px[idx + 3] = static_cast<uint8_t>(std::lround(intensity * 255.0));
    }
  }
  tex = dataTexture(std::move(px), W, H);
  tex->srgb = true;
  tex->minFilter = Filter::Linear;
  tex->magFilter = Filter::Linear;
  tex->needsUpdate();
  return tex;
}

/** Soft radial steam/smoke cloud texture for billboard sprites (no hard edges or square borders). */
TexturePtr smokeCloudTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 128;
  std::vector<uint8_t> px(S * S * 4, 0);
  struct Lobe { double x, y, r, w; };
  const Lobe lobes[5] = {
      {0.00, 0.02, 0.56, 0.82},
      {-0.22, -0.10, 0.42, 0.55},
      {0.24, -0.06, 0.40, 0.52},
      {-0.10, 0.22, 0.38, 0.48},
      {0.16, 0.18, 0.36, 0.45},
  };
  for (int y = 0; y < S; y++) {
    const double ny = (y + 0.5) / S * 2.0 - 1.0;
    for (int x = 0; x < S; x++) {
      const double nx = (x + 0.5) / S * 2.0 - 1.0;
      const double rad = std::hypot(nx, ny);
      const double edgeMask = std::clamp(1.0 - std::pow(rad / 0.96, 3.0), 0.0, 1.0);
      double d = 0.0;
      for (const Lobe& lb : lobes) {
        const double lr = std::hypot(nx - lb.x, ny - lb.y) / lb.r;
        if (lr < 1.0) {
          const double t = 1.0 - lr * lr;
          d += lb.w * t * t;
        }
      }
      const double a = std::clamp(d * edgeMask, 0.0, 1.0);
      const double shade = std::clamp(0.84 - ny * 0.14 + d * 0.08, 0.65, 1.0);
      const uint8_t c = static_cast<uint8_t>(std::lround(shade * 255.0));
      const size_t idx = static_cast<size_t>((y * S + x) * 4);
      px[idx + 0] = c;
      px[idx + 1] = c;
      px[idx + 2] = c;
      px[idx + 3] = static_cast<uint8_t>(std::lround(a * 255.0));
    }
  }
  tex = dataTexture(std::move(px), S, S);
  tex->srgb = true;
  tex->minFilter = Filter::Linear;
  tex->magFilter = Filter::Linear;
  tex->needsUpdate();
  return tex;
}

/** Droplet splash texture for bursting barrels or ruptured radiators. */
TexturePtr splashDropTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 64;
  std::vector<uint8_t> px(S * S * 4, 0);
  for (int y = 0; y < S; y++) {
    const double ny = (y + 0.5) / S * 2.0 - 1.0;
    for (int x = 0; x < S; x++) {
      const double nx = (x + 0.5) / S * 2.0 - 1.0;
      const double r = std::hypot(nx, ny);
      const double a = std::clamp(std::pow(std::max(0.0, 1.0 - r), 1.65) * 1.15, 0.0, 1.0);
      const double sheen = std::exp(-std::hypot(nx + 0.25, ny + 0.25) * 4.5) * 0.35;
      const uint8_t c = static_cast<uint8_t>(std::lround(std::clamp(0.85 + sheen, 0.0, 1.0) * 255.0));
      const size_t idx = static_cast<size_t>((y * S + x) * 4);
      px[idx + 0] = c;
      px[idx + 1] = c;
      px[idx + 2] = c;
      px[idx + 3] = static_cast<uint8_t>(std::lround(a * 255.0));
    }
  }
  tex = dataTexture(std::move(px), S, S);
  tex->srgb = true;
  tex->minFilter = Filter::Linear;
  tex->magFilter = Filter::Linear;
  tex->needsUpdate();
  return tex;
}

/** Organic asymmetric glossy fluid puddle texture (4 variants with small edge droplets). */
TexturePtr puddleTexture(int variant) {
  static std::array<TexturePtr, 4> cache;
  const size_t vIdx = static_cast<size_t>(variant & 3);
  if (cache[vIdx]) return cache[vIdx];

  constexpr int S = 128;
  std::vector<uint8_t> px(S * S * 4, 0);
  const double p1 = 0.9 + vIdx * 1.37;
  const double p2 = 2.1 + vIdx * 0.89;
  const double p3 = 0.4 + vIdx * 2.11;
  struct Drop { double x, y, r; };
  const Drop drops[3] = {
      {std::cos(p1) * 0.72, std::sin(p1) * 0.70, 0.11},
      {std::cos(p2 + 2.2) * 0.76, std::sin(p2 + 2.2) * 0.68, 0.085},
      {std::cos(p3 + 4.4) * 0.68, std::sin(p3 + 4.4) * 0.74, 0.075},
  };
  for (int y = 0; y < S; y++) {
    const double ny = (y + 0.5) / S * 2.0 - 1.0;
    for (int x = 0; x < S; x++) {
      const double nx = (x + 0.5) / S * 2.0 - 1.0;
      const double ang = std::atan2(ny, nx);
      const double rad = std::hypot(nx, ny);
      const double edgeR = 0.58 + 0.13 * std::sin(2.0 * ang + p1) + 0.085 * std::cos(3.0 * ang + p2) +
                           0.055 * std::sin(5.0 * ang + p3) + 0.03 * std::cos(7.0 * ang - p1);
      double a = 0.0;
      if (rad < edgeR) {
        a = std::clamp((edgeR - rad) / 0.075, 0.0, 1.0);
        a = a * a * (3.0 - 2.0 * a);
      }
      for (const Drop& dr : drops) {
        const double drd = std::hypot(nx - dr.x, ny - dr.y);
        if (drd < dr.r) {
          double da = std::clamp((dr.r - drd) / 0.032, 0.0, 1.0);
          a = std::max(a, da * da * (3.0 - 2.0 * da));
        }
      }
      const double depth = std::clamp(1.0 - (rad / std::max(0.1, edgeR)), 0.0, 1.0);
      const double rimGlint = (rad > edgeR - 0.06 && rad < edgeR) ? 0.10 : 0.0;
      const double shade = std::clamp(0.46 + (1.0 - depth) * 0.24 + rimGlint, 0.0, 1.0);
      const uint8_t c = static_cast<uint8_t>(std::lround(shade * 255.0));
      const size_t idx = static_cast<size_t>((y * S + x) * 4);
      px[idx + 0] = c;
      px[idx + 1] = c;
      px[idx + 2] = c;
      px[idx + 3] = static_cast<uint8_t>(std::lround(a * 255.0));
    }
  }
  auto tex = dataTexture(std::move(px), S, S);
  tex->srgb = true;
  tex->minFilter = Filter::Linear;
  tex->magFilter = Filter::Linear;
  tex->needsUpdate();
  cache[vIdx] = tex;
  return tex;
}

/** Crossed pair of quads stretched along local +Z for a spark streak (visible from any camera angle). */
GeometryPtr sparkStreakGeometry() {
  static GeometryPtr geo;
  if (geo) return geo;
  constexpr float hw = 0.028f;
  constexpr float z0 = -0.65f, z1 = 0.35f;
  std::vector<float> pos = {
      -hw, 0.0f, z0,  hw, 0.0f, z0,  -hw, 0.0f, z1,  hw, 0.0f, z1,
      0.0f, -hw, z0,  0.0f, hw, z0,  0.0f, -hw, z1,  0.0f, hw, z1,
  };
  std::vector<float> uv = {
      0.0f, 0.0f,  0.0f, 1.0f,  1.0f, 0.0f,  1.0f, 1.0f,
      0.0f, 0.0f,  0.0f, 1.0f,  1.0f, 0.0f,  1.0f, 1.0f,
  };
  std::vector<uint32_t> idx = {
      0, 2, 1,  1, 2, 3,
      4, 6, 5,  5, 6, 7,
  };
  geo = make<BufferGeometry>();
  geo->setAttribute("position", attr(std::move(pos), 3));
  geo->setAttribute("uv", attr(std::move(uv), 2));
  geo->setIndex(idx);
  geo->computeBoundingSphere();
  return geo;
}

/** Crumpled sheet-metal panel for procedural fallback debris. */
GeometryPtr buildCrumpledPanelGeometry(const Vector3& dims, uint32_t& rng) {
  auto geo = boxGeometry(dims.x, dims.y, dims.z, 5, 2, 4);
  AttrPtr pos = geo->getAttribute("position");
  if (pos) {
    const double ph1 = rand01(rng) * 6.28;
    const double ph2 = rand01(rng) * 6.28;
    const double bend = 0.07 + rand01(rng) * 0.06;
    for (size_t i = 0; i < pos->count(); i++) {
      double x = pos->getX(i), y = pos->getY(i), z = pos->getZ(i);
      const double crease = std::sin(x * 8.5 + ph1) * std::cos(z * 7.2 + ph2) * 0.032;
      const double arch = (x * x + z * z) * bend;
      y += crease + arch * 0.45;
      x += std::sin(z * 6.0 + ph2) * 0.018;
      pos->setXYZ(i, x, y, z);
    }
    pos->needsUpdate();
    geo->computeVertexNormals();
    geo->computeBoundingSphere();
  }
  return geo;
}

/** Irregular thin twisted/tapered trim shard (no flat square confetti boxes!). */
GeometryPtr buildTrimShardGeometry(double lenX, double thickY, double widZ, uint32_t& rng) {
  auto geo = boxGeometry(lenX, thickY, widZ, 4, 1, 2);
  AttrPtr pos = geo->getAttribute("position");
  if (pos) {
    const double ph = rand01(rng) * 6.28;
    const double taperSign = (rand01(rng) > 0.5) ? 1.0 : -1.0;
    const double halfL = std::max(0.02, lenX * 0.5);
    for (size_t i = 0; i < pos->count(); i++) {
      double x = pos->getX(i), y = pos->getY(i), z = pos->getZ(i);
      const double u = x / halfL;  // -1..+1
      // Taper one end sharply into an authentic fractured bumper/trim splinter & add subtle twist
      const double wScale = std::clamp(0.72 + taperSign * u * 0.48, 0.18, 1.15);
      z *= wScale;
      const double twist = u * 0.35 + std::sin(u * 3.2 + ph) * 0.18;
      const double cy = std::cos(twist), sy = std::sin(twist);
      const double ny = y * cy - z * sy + (u * u) * (lenX * 0.12);
      const double nz = y * sy + z * cy;
      pos->setXYZ(i, x, ny, nz);
    }
    pos->needsUpdate();
    geo->computeVertexNormals();
    geo->computeBoundingSphere();
  }
  return geo;
}

/** Tiny faceted crystal crumb for tempered automotive safety-glass shatter (no floating square tiles!). */
GeometryPtr buildGlassCrumbGeometry() {
  static GeometryPtr geo;
  if (geo) return geo;
  // Irregular 6-vertex octahedron (~11 mm x 6 mm x 10 mm sparkling glass nugget)
  std::vector<float> pos = {
      0.0f,  0.0042f, 0.0f,
      0.0068f, 0.0005f, 0.0012f,
      0.0008f, -0.0004f, 0.0058f,
     -0.0058f, 0.0006f, -0.0008f,
     -0.0012f, -0.0005f, -0.0054f,
      0.0004f, -0.0038f, 0.0004f,
  };
  std::vector<uint32_t> idx = {
      0, 1, 2,  0, 2, 3,  0, 3, 4,  0, 4, 1,
      5, 2, 1,  5, 3, 2,  5, 4, 3,  5, 1, 4,
  };
  geo = make<BufferGeometry>();
  geo->setAttribute("position", attr(std::move(pos), 3));
  geo->setIndex(idx);
  geo->computeVertexNormals();
  geo->computeBoundingSphere();
  return geo;
}

/** Clamp fluid spill colors to realistic low-albedo glossy automotive fluids (eliminates radioactive neon puddles!). */
int sanitizeFluidColor(int hex) {
  const int r = (hex >> 16) & 0xff;
  const int g = (hex >> 8) & 0xff;
  const int b = hex & 0xff;
  // Dark motor oil stays deep black-brown
  if (r < 45 && g < 45 && b < 45) return 0x0d0c0b;
  // Saturated green coolant -> realistic dark wet murky teal-green glycol on asphalt
  if (g > 72 && g >= r + 24) return 0x152820;
  // Pink/magenta VW G12 coolant -> muted dark wet burgundy-glycol
  if (r > 130 && r > g + 35) return 0x2c161e;
  // Blue water/washer fluid -> muted dark wet slate-blue water
  if (b > 110 && b > r + 25) return 0x162630;
  // General fluids: attenuate overly bright albedo cleanly so puddles look wet & glossy, never emissive
  const int nr = std::min(r, 48);
  const int ng = std::min(g, 52);
  const int nb = std::min(b, 50);
  return (nr << 16) | (ng << 8) | nb;
}

bool hasAncestorName(const Object3D& obj, std::initializer_list<const char*> keys) {
  for (const Object3D* cur = &obj; cur != nullptr; cur = cur->parent) {
    if (!cur->name.empty() && containsAny(lowerStr(cur->name), keys)) return true;
  }
  return false;
}

/** Skip wheel/tire/rim/brake sub-meshes on ALL LODs (including merged LOD2_Silhouette!) so wheels NEVER squash into ovals! */
bool isWheelOrBrakeMaterial(const Material* m) {
  if (!m) return false;
  const std::string lo = lowerStr(m->name);
  if (containsAny(lo, {"tire", "tyre", "alloy", "brake_rotor", "brake_caliper", "friction_pad", "wheel"})) return true;
  // "rim" as a word of its own ("rim_silver", "alloy_rim") – not the "rim" in "trim": the black trim of grille and
  // bumpers (trim_black_matte) was taken for a wheel and left standing, factory-new, in front of a crushed nose
  for (size_t at = lo.find("rim"); at != std::string::npos; at = lo.find("rim", at + 1)) {
    if (at == 0 || !std::isalpha(static_cast<unsigned char>(lo[at - 1]))) return true;
  }
  return false;
}

/**
 * Watertight red-green edge-midpoint subdivision for coarse front/rear crumple-zone triangles (> 0.16 m edges).
 * Guarantees smooth sheet-metal U/V wrapping around a 254 mm rigid steel pole even on 1.0 m GLB grille/bumper spans,
 * with ZERO T-junctions and EXACT 0.000 mm factory geometry at rest / on KeyT repair!
 */
void subdivideCoarseCrumpleZone(BufferGeometry& geom, const Matrix4& toRoot, double zFront, double zRear) {
  if (!geom.index || !geom.groups.empty()) return;
  AttrPtr posA = geom.getAttribute("position");
  if (!posA || posA->count() < 4 || posA->count() > 24000) return;

  AttrPtr norA = geom.getAttribute("normal");
  AttrPtr uvA = geom.getAttribute("uv");
  AttrPtr colA = geom.getAttribute("color");
  const bool hasNor = (norA && norA->count() == posA->count() && norA->itemSize == 3);
  const bool hasUv = (uvA && uvA->count() == posA->count() && uvA->itemSize == 2);
  const bool hasCol = (colA && colA->count() == posA->count() && colA->itemSize == 3);

  auto copyFloats = [](const AttrPtr& a) {
    std::vector<float> out(a->length());
    for (size_t i = 0; i < out.size(); i++) out[i] = static_cast<float>(a->at(i));
    return out;
  };
  std::vector<float> pos = copyFloats(posA);
  std::vector<float> nor = hasNor ? copyFloats(norA) : std::vector<float>{};
  std::vector<float> uv = hasUv ? copyFloats(uvA) : std::vector<float>{};
  std::vector<float> col = hasCol ? copyFloats(colA) : std::vector<float>{};

  std::vector<uint32_t> idx(geom.index->count());
  for (size_t i = 0; i < idx.size(); i++) idx[i] = static_cast<uint32_t>(geom.index->at(i));

  const double frontZLim = zFront + 1.32;
  const double rearZLim = zRear - 0.88;
  constexpr double MAX_EDGE_SQ = 0.16 * 0.16;
  const size_t startVerts = pos.size() / 3;
  const size_t maxVerts = startVerts + 2400;
  bool anySplit = false;

  for (int pass = 0; pass < 2; pass++) {
    const size_t nv = pos.size() / 3;
    if (nv >= maxVerts) break;
    std::vector<Vector3> rootP(nv);
    for (size_t i = 0; i < nv; i++) {
      rootP[i].set(pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]).applyMatrix4(toRoot);
    }

    std::unordered_map<uint64_t, uint32_t> edgeMid;
    auto edgeKey = [](uint32_t a, uint32_t b) -> uint64_t {
      const uint32_t lo = std::min(a, b), hi = std::max(a, b);
      return (static_cast<uint64_t>(lo) << 32) | static_cast<uint64_t>(hi);
    };
    auto ensureMid = [&](uint32_t a, uint32_t b) -> uint32_t {
      const uint64_t k = edgeKey(a, b);
      auto it = edgeMid.find(k);
      if (it != edgeMid.end()) return it->second;
      const uint32_t ni = static_cast<uint32_t>(pos.size() / 3);
      pos.push_back(0.5f * (pos[a * 3] + pos[b * 3]));
      pos.push_back(0.5f * (pos[a * 3 + 1] + pos[b * 3 + 1]));
      pos.push_back(0.5f * (pos[a * 3 + 2] + pos[b * 3 + 2]));
      if (hasNor) {
        float nx = nor[a * 3] + nor[b * 3];
        float ny = nor[a * 3 + 1] + nor[b * 3 + 1];
        float nz = nor[a * 3 + 2] + nor[b * 3 + 2];
        const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (nl > 1e-5f) { nx /= nl; ny /= nl; nz /= nl; }
        nor.push_back(nx); nor.push_back(ny); nor.push_back(nz);
      }
      if (hasUv) {
        uv.push_back(0.5f * (uv[a * 2] + uv[b * 2]));
        uv.push_back(0.5f * (uv[a * 2 + 1] + uv[b * 2 + 1]));
      }
      if (hasCol) {
        col.push_back(0.5f * (col[a * 3] + col[b * 3]));
        col.push_back(0.5f * (col[a * 3 + 1] + col[b * 3 + 1]));
        col.push_back(0.5f * (col[a * 3 + 2] + col[b * 3 + 2]));
      }
      edgeMid.emplace(k, ni);
      return ni;
    };

    for (size_t t = 0; t + 2 < idx.size() && (pos.size() / 3) < maxVerts; t += 3) {
      const uint32_t a = idx[t], b = idx[t + 1], c = idx[t + 2];
      if (a >= nv || b >= nv || c >= nv) continue;
      const double minZ = std::min({rootP[a].z, rootP[b].z, rootP[c].z});
      const double maxZ = std::max({rootP[a].z, rootP[b].z, rootP[c].z});
      if (minZ > frontZLim && maxZ < rearZLim) continue;
      if (rootP[a].distanceToSquared(rootP[b]) > MAX_EDGE_SQ) ensureMid(a, b);
      if (rootP[b].distanceToSquared(rootP[c]) > MAX_EDGE_SQ) ensureMid(b, c);
      if (rootP[c].distanceToSquared(rootP[a]) > MAX_EDGE_SQ) ensureMid(c, a);
    }
    if (edgeMid.empty()) break;
    anySplit = true;

    std::vector<uint32_t> nextIdx;
    nextIdx.reserve(idx.size() + edgeMid.size() * 6);
    auto findMid = [&](uint32_t a, uint32_t b) -> int64_t {
      auto it = edgeMid.find(edgeKey(a, b));
      return (it == edgeMid.end()) ? -1 : static_cast<int64_t>(it->second);
    };
    for (size_t t = 0; t + 2 < idx.size(); t += 3) {
      uint32_t v0 = idx[t], v1 = idx[t + 1], v2 = idx[t + 2];
      int64_t m01 = findMid(v0, v1), m12 = findMid(v1, v2), m20 = findMid(v2, v0);
      const int mask = (m01 >= 0 ? 1 : 0) | (m12 >= 0 ? 2 : 0) | (m20 >= 0 ? 4 : 0);
      if (mask == 0) {
        nextIdx.insert(nextIdx.end(), {v0, v1, v2});
      } else if (mask == 7) {
        const uint32_t a = static_cast<uint32_t>(m01), b = static_cast<uint32_t>(m12), c = static_cast<uint32_t>(m20);
        nextIdx.insert(nextIdx.end(), {v0, a, c,  a, v1, b,  c, b, v2,  a, b, c});
      } else if (mask == 1 || mask == 2 || mask == 4) {
        // Rotate so single split edge is (v0, v1)
        if (mask == 2) { std::swap(v0, v1); std::swap(v1, v2); m01 = m12; }
        else if (mask == 4) { std::swap(v0, v2); std::swap(v1, v2); m01 = m20; }
        const uint32_t m = static_cast<uint32_t>(m01);
        nextIdx.insert(nextIdx.end(), {v0, m, v2,  m, v1, v2});
      } else {
        // Exactly 2 split edges: rotate so unsplit edge is (v2, v0)
        if (mask == 6) { std::swap(v0, v1); std::swap(v1, v2); m01 = m12; m12 = m20; }
        else if (mask == 5) { std::swap(v0, v2); std::swap(v1, v2); const int64_t old01 = m01; m01 = m20; m12 = old01; }
        const uint32_t a = static_cast<uint32_t>(m01), b = static_cast<uint32_t>(m12);
        nextIdx.insert(nextIdx.end(), {v0, a, v2,  a, b, v2,  a, v1, b});
      }
    }
    idx.swap(nextIdx);
  }

  if (!anySplit) return;
  auto newPos = attr(std::move(pos), 3);
  newPos->setDynamic();
  geom.setAttribute("position", newPos);
  if (hasNor) {
    auto newNor = attr(std::move(nor), 3);
    newNor->setDynamic();
    geom.setAttribute("normal", newNor);
  }
  if (hasUv) geom.setAttribute("uv", attr(std::move(uv), 2));
  if (hasCol) geom.setAttribute("color", attr(std::move(col), 3));
  geom.setIndex(idx);
  geom.computeBoundingSphere();
}

/** Detailed fallback 5-spoke wheel for procedural vehicles without an active GLB. */
std::shared_ptr<Group> buildDetailedWheelFallback(double radius) {
  auto g = make<Group>();
  static MaterialPtr tyreMat = skinmat::make({.color = Color(0x1b1d21)}, [] {
    skinmat::Maps m;
    m.roughness = 0.88;
    m.metallic = 0.0;
    m.allowNoMap = true;
    return m;
  });
  static MaterialPtr rimMat = skinmat::make({.color = Color(0xbcc4cc)}, [] {
    skinmat::Maps m;
    m.roughness = 0.28;
    m.metallic = 0.85;
    m.allowNoMap = true;
    return m;
  });
  static MaterialPtr hubMat = lambert({.color = Color(0x282c32)});

  const double r = std::clamp(radius, 0.24, 0.56);
  const double w = r * 0.68;
  auto tyre = make<Mesh>(cylinderGeometry(r, r, w, 20)->rotateZ(PI / 2).shared_from_this(), tyreMat);
  tyre->castShadow = true;
  auto barrel = make<Mesh>(cylinderGeometry(r * 0.64, r * 0.64, w * 1.03, 18)->rotateZ(PI / 2).shared_from_this(), hubMat);
  auto rimLip = make<Mesh>(torusGeometry(r * 0.62, r * 0.045, 8, 20)->rotateY(PI / 2).shared_from_this(), rimMat);
  rimLip->position.x = w * 0.44;
  auto rimLipIn = make<Mesh>(torusGeometry(r * 0.62, r * 0.045, 8, 20)->rotateY(PI / 2).shared_from_this(), rimMat);
  rimLipIn->position.x = -w * 0.44;
  auto cap = make<Mesh>(cylinderGeometry(r * 0.16, r * 0.16, w * 1.06, 12)->rotateZ(PI / 2).shared_from_this(), rimMat);
  g->add(tyre, barrel, rimLip, rimLipIn, cap);

  for (int s = 0; s < 5; s++) {
    const double a = (static_cast<double>(s) / 5.0) * 2.0 * PI;
    auto spoke = make<Mesh>(boxGeometry(w * 0.08, r * 0.50, r * 0.11), rimMat);
    spoke->position.set(w * 0.40, std::cos(a) * r * 0.34, std::sin(a) * r * 0.34);
    spoke->rotation.x = a;
    g->add(spoke);
  }
  return g;
}

bool skipMeshForDeform(const Object3D& obj) {
  const std::string lo = lowerStr(obj.name);
  return containsAny(lo, {"wheel", "tyre", "tire", "brake", "caliper", "mirror", "screen", "dial", "gauge", "cluster",
                          "crew", "internals", "crack", "dual:", "steering", "damage:", "lamp_overlay",
                          "exp_lamp_overlays", "hazard_button", "engine_", "clutch_", "synchro_", "spare_wheel",
                          "piston_", "camshaft_", "crankshaft_"});
}

bool materialAllowsScuff(const Material* m) {
  if (!m) return false;
  if (m->transparent || m->opacity < 0.95) return false;
  const std::string lo = lowerStr(m->name);
  return !containsAny(lo, {"glass", "window", "lens", "headlight", "taillight", "brakelight", "blinker",
                           "indicator", "screen", "cluster", "gauge", "mirror", "beacon", "decal", "lamp",
                           "engine_cover", "coolant", "tank_translucent", "cap_", "dipstick", "wire_"});
}

bool isEngineCoreMaterial(const Material* m) {
  if (!m) return false;
  const std::string lo = lowerStr(m->name);
  return containsAny(lo, {"cast_iron_block", "engine_cover", "exhaust_cast_iron", "exhaust_steel", "dipstick",
                          "coolant_g12", "tank_translucent", "cap_yellow", "cap_blue", "cap_green",
                          "synchro_bronze", "wire_red", "heat_shield", "hdpe_tank", "machined_steel", "copper"});
}

bool rigHasModelledEngine(const ExpVehicleRig* rig) {
  if (!rig || !rig->active()) return false;
  if (rig->node("Hood_Pivot") || rig->node("Hood") || rig->node("Bonnet_Pivot") || rig->node("Bonnet")) return true;
  const std::string aid = lowerStr(rig->assetId());
  if (containsAny(aid, {"passat", "golf", "bora", "a3", "a4", "astra", "corsa", "e38", "e39", "lupo", "omega",
                        "polo", "sharan", "t4", "vectra", "w140", "w202", "w210", "zafira", "box_truck",
                        "semi_tractor", "sprinter", "kastenwagen", "em_", "bus_", "tractor", "forklift"})) {
    return true;
  }
  bool found = false;
  rig->holder->traverse([&](Object3D& o) {
    if (found) return;
    const std::string lo = lowerStr(o.name);
    if (lo.find("engine_") != std::string::npos &&
        lo.find("enginehood") == std::string::npos &&
        lo.find("enginelid") == std::string::npos) {
      found = true;
      return;
    }
    if (o.type == ObjectType::Mesh) {
      const auto& m = static_cast<const Mesh&>(o);
      if (m.material && containsAny(lowerStr(m.material->name), {"engine", "tdi", "valve_cover", "alternator"})) {
        found = true;
      }
    }
  });
  return found;
}

std::shared_ptr<Group> findGlbPartNode(const ExpVehicleRig* rig, const std::string& part) {
  if (!rig || !rig->active()) return nullptr;
  const std::string lo = lowerStr(part);
  auto tryNames = [&](std::initializer_list<const char*> names) -> std::shared_ptr<Group> {
    for (const char* n : names) {
      if (auto g = rig->node(n)) return g;
    }
    return nullptr;
  };
  if (lo == "hood") return tryNames({"Hood", "Hood_Pivot", "Bonnet", "Bonnet_Pivot"});
  if (lo == "door_fl") return tryNames({"Door_FL", "Door_FL_Pivot"});
  if (lo == "door_fr") return tryNames({"Door_FR", "Door_FR_Pivot"});
  if (lo == "door_rl") return tryNames({"Door_RL", "Door_RL_Pivot"});
  if (lo == "door_rr") return tryNames({"Door_RR", "Door_RR_Pivot"});
  if (lo == "trunk") return tryNames({"Trunk", "Trunk_Pivot", "Trunk_Lid_Pivot", "TrunkLid_Pivot", "TrunkLid", "Tailgate_Pivot", "Boot_Pivot", "Boot", "Hatch", "Hatch_Pivot"});
  return rig->node(part);
}

ObjectPtr cloneGlbWheel(const ExpVehicleRig* rig, int corner) {
  if (!rig || !rig->active() || corner < 0 || corner >= 4) return nullptr;
  static const std::array<std::initializer_list<const char*>, 4> candidates = {{
      {"Wheel_Spin_FL", "Wheel_SpinPivot_FL", "Wheel_FL_Spin_Pivot", "Wheel_FL_Spin", "Wheel_Ax1_L_Spin", "Wheel_TR_FL_Spin", "Wheel_F_Spin", "Wheel_FL", "Wheel_L1"},
      {"Wheel_Spin_FR", "Wheel_SpinPivot_FR", "Wheel_FR_Spin_Pivot", "Wheel_FR_Spin", "Wheel_Ax1_R_Spin", "Wheel_TR_FR_Spin", "Wheel_FR", "Wheel_R1"},
      {"Wheel_Spin_RL", "Wheel_SpinPivot_RL", "Wheel_RL_Spin_Pivot", "Wheel_RL_Spin", "Wheel_Ax2_L_Spin", "Wheel_TR_RL_Spin", "Wheel_R_Spin", "Wheel_RL", "Wheel_RL1_Spin", "Wheel_L2"},
      {"Wheel_Spin_RR", "Wheel_SpinPivot_RR", "Wheel_RR_Spin_Pivot", "Wheel_RR_Spin", "Wheel_Ax2_R_Spin", "Wheel_TR_RR_Spin", "Wheel_RR", "Wheel_RR1_Spin", "Wheel_R2"},
  }};
  for (const char* name : candidates[static_cast<size_t>(corner)]) {
    if (ObjectPtr cloned = rig->cloneDetachedPart(name)) return cloned;
  }
  return nullptr;
}

bool computeNodeLocalBox(Object3D& obj, const Matrix4& invRoot, Vector3& outCenter, double& outRadius) {
  double x0 = 1e9, y0 = 1e9, z0 = 1e9;
  double x1 = -1e9, y1 = -1e9, z1 = -1e9;
  bool any = false;
  obj.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    auto& mesh = static_cast<Mesh&>(o);
    if (!mesh.geometry) return;
    AttrPtr pos = mesh.geometry->getAttribute("position");
    if (!pos || pos->count() == 0) return;
    Matrix4 rel;
    rel.multiplyMatrices(invRoot, mesh.matrixWorld);
    Vector3 v;
    for (size_t i = 0; i < pos->count(); i++) {
      v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(rel);
      x0 = std::min(x0, v.x);
      y0 = std::min(y0, v.y);
      z0 = std::min(z0, v.z);
      x1 = std::max(x1, v.x);
      y1 = std::max(y1, v.y);
      z1 = std::max(z1, v.z);
      any = true;
    }
  });
  if (!any) return false;
  outCenter.set((x0 + x1) * 0.5, (y0 + y1) * 0.5, (z0 + z1) * 0.5);
  outRadius = std::clamp(std::max({x1 - x0, y1 - y0, z1 - z0}) * 0.32, 0.14, 0.72);
  return true;
}

MaterialPtr cloneMatForScuff(const MaterialPtr& src) {
  if (!src) return nullptr;
  MaterialPtr m = src->clone();
  m->patch = src->patch;
  m->vertexColors = true;
  if (m->type == MaterialType::Phong) {
    m->shininess = std::max(m->shininess, 45.0);
  }
  m->needsUpdate();
  return m;
}

enum class MeshAffinity : uint8_t { General = 0, Hood = 1, Roof = 2, Trunk = 3, FrontBumper = 4, RearBumper = 5 };

MeshAffinity detectMeshAffinity(const Object3D& obj) {
  for (const Object3D* cur = &obj; cur != nullptr; cur = cur->parent) {
    const std::string lo = lowerStr(cur->name);
    if (containsAny(lo, {"hood", "bonnet"})) return MeshAffinity::Hood;
    if (containsAny(lo, {"roof_solid", "roof_interior", "roof_sign", "sunroof"})) return MeshAffinity::Roof;
    if (containsAny(lo, {"trunk_lid", "trunklid", "tailgate", "boot_pivot"})) return MeshAffinity::Trunk;
    if (containsAny(lo, {"front_license_plate", "frontbumper", "front_bumper"})) return MeshAffinity::FrontBumper;
    if (containsAny(lo, {"rearbumper", "rear_bumper"})) return MeshAffinity::RearBumper;
  }
  return MeshAffinity::General;
}

/** Disconnected triangle-island bumper classifier (Union-Find over quantized vertices + triangle edges). */
void classifyBumperIslands(const BufferGeometry& geom, const std::vector<Vector3>& restRoot,
                           double zFront, double zRear, double yMin, double skinScale, MeshAffinity aff,
                           std::vector<uint8_t>& outTag, bool& hasFront, bool& hasRear) {
  const size_t nv = restRoot.size();
  outTag.assign(nv, 0);
  hasFront = false;
  hasRear = false;

  if (aff == MeshAffinity::FrontBumper) {
    outTag.assign(nv, 1);
    hasFront = nv > 0;
    return;
  }
  if (aff == MeshAffinity::RearBumper) {
    outTag.assign(nv, 2);
    hasRear = nv > 0;
    return;
  }
  if (aff != MeshAffinity::General || skinScale < 0.85 || !geom.index || nv < 6) return;

  // Union-Find over mesh vertices merged across 2 mm quantized split-normal seams + triangle connectivity
  std::vector<uint32_t> parent(nv);
  for (size_t i = 0; i < nv; i++) parent[i] = static_cast<uint32_t>(i);
  auto find = [&](uint32_t x) {
    while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
    }
    return x;
  };
  auto unite = [&](uint32_t a, uint32_t b) {
    uint32_t ra = find(a), rb = find(b);
    if (ra != rb) parent[ra] = rb;
  };

  std::unordered_map<uint64_t, uint32_t> qmap;
  qmap.reserve(nv);
  for (size_t i = 0; i < nv; i++) {
    const int64_t qx = static_cast<int64_t>(std::llround(restRoot[i].x * 500.0)) + 500000;
    const int64_t qy = static_cast<int64_t>(std::llround(restRoot[i].y * 500.0)) + 500000;
    const int64_t qz = static_cast<int64_t>(std::llround(restRoot[i].z * 500.0)) + 500000;
    const uint64_t key = (static_cast<uint64_t>(qx & 0x1fffff) << 42) |
                         (static_cast<uint64_t>(qy & 0x1fffff) << 21) |
                         static_cast<uint64_t>(qz & 0x1fffff);
    auto [it, ins] = qmap.emplace(key, static_cast<uint32_t>(i));
    if (!ins) unite(static_cast<uint32_t>(i), it->second);
  }
  const AttrPtr idx = geom.index;
  for (size_t t = 0; t + 2 < idx->count(); t += 3) {
    const uint32_t a = static_cast<uint32_t>(idx->at(t));
    const uint32_t b = static_cast<uint32_t>(idx->at(t + 1));
    const uint32_t c = static_cast<uint32_t>(idx->at(t + 2));
    if (a < nv && b < nv && c < nv) {
      unite(a, b);
      unite(b, c);
    }
  }

  struct IslandBox {
    double x0 = 1e9, y0 = 1e9, z0 = 1e9;
    double x1 = -1e9, y1 = -1e9, z1 = -1e9;
    uint32_t count = 0;
  };
  std::unordered_map<uint32_t, IslandBox> boxes;
  for (size_t i = 0; i < nv; i++) {
    const uint32_t r = find(static_cast<uint32_t>(i));
    IslandBox& b = boxes[r];
    b.x0 = std::min(b.x0, restRoot[i].x);
    b.y0 = std::min(b.y0, restRoot[i].y);
    b.z0 = std::min(b.z0, restRoot[i].z);
    b.x1 = std::max(b.x1, restRoot[i].x);
    b.y1 = std::max(b.y1, restRoot[i].y);
    b.z1 = std::max(b.z1, restRoot[i].z);
    b.count++;
  }

  const double len = std::max(2.0, zRear - zFront);
  std::unordered_map<uint32_t, uint8_t> islandClass;
  for (const auto& [r, b] : boxes) {
    if (b.count < 12) continue;
    // Front bumper & lower grille/spoiler islands (cleanly excludes fenders whose y1 ~= 0.89 and upper grille whose y1 > 0.62)
    if (b.z1 < zFront + len * 0.36 && b.z0 < zFront + len * 0.10 && b.y1 < yMin + 0.59 && b.y0 < yMin + 0.45) {
      islandClass[r] = 1;
      hasFront = true;
    } else if (b.z0 > zRear - len * 0.36 && b.z1 > zRear - len * 0.10 && b.y1 < yMin + 0.61 && b.y0 < yMin + 0.48) {
      islandClass[r] = 2;
      hasRear = true;
    }
  }
  if (!hasFront && !hasRear) return;
  for (size_t i = 0; i < nv; i++) {
    auto it = islandClass.find(find(static_cast<uint32_t>(i)));
    if (it != islandClass.end()) outTag[i] = it->second;
  }
}

}  // namespace

VehicleDamageRig::VehicleDamageRig() { worldGroup->name = "damage:worldFx"; }

VehicleDamageRig::~VehicleDamageRig() { repair(); }

ExpVehicleRig* VehicleDamageRig::resolveExpRig() const {
  if (explicitExpRig_) return explicitExpRig_;
  if (auto* pc = dynamic_cast<PlayerCar*>(target_)) return pc->exterior.expRig();
  return nullptr;
}

PanelStage VehicleDamageRig::panelStage(PanelSlot slot) const {
  const int idx = static_cast<int>(slot);
  if (idx < 0 || idx >= static_cast<int>(PanelSlot::Count)) return PanelStage::Intact;
  return panels_[static_cast<size_t>(idx)].stage;
}

double VehicleDamageRig::panelHingeAngle(PanelSlot slot) const {
  const int idx = static_cast<int>(slot);
  if (idx < 0 || idx >= static_cast<int>(PanelSlot::Count)) return 0.0;
  return panels_[static_cast<size_t>(idx)].angle;
}

double VehicleDamageRig::maxPuddleScale() const {
  double mx = 0.0;
  for (const PuddleTrack& pt : puddles_) mx = std::max(mx, pt.curScale);
  return mx;
}

double VehicleDamageRig::maxDebrisDistanceFrom(const Vector3& origin) const {
  double mx = 0.0;
  for (const DebrisPiece& d : debris_) {
    if (d.obj) mx = std::max(mx, d.obj->position.distanceTo(origin));
  }
  return mx;
}

void VehicleDamageRig::attachTo(VehicleModel* model, double length, double width, double height, double massKg) {
  repair();
  if (auto prevRoot = targetRoot_.lock()) {
    if (internals_) prevRoot->remove(internals_);
    if (crackOverlay_) prevRoot->remove(crackOverlay_);
    if (airbagGroup_) prevRoot->remove(airbagGroup_);
  }
  target_ = model;
  explicitExpRig_ = nullptr;
  targetRoot_ = model ? model->root : std::shared_ptr<Group>();
  length_ = std::clamp(length, 2.8, 13.5);
  width_ = std::clamp(width, 1.3, 2.65);
  height_ = std::clamp(height, 1.1, 4.1);
  massKg_ = std::clamp(massKg, 650.0, 26000.0);
  yMin_ = 0.0;
  zFront_ = -length_ * 0.5;
  zRear_ = length_ * 0.5;
  clearTracks();
  impactHistory_.clear();

  ExpVehicleRig* rig = resolveExpRig();
  lastExpActive_ = rig && rig->active();
  lastExpBuildId_ = lastExpActive_ ? rig->buildId() : 0;

  auto root = targetRoot_.lock();
  if (!root) return;
  buildInternals();
  root->add(internals_);
  root->add(crackOverlay_);
  if (airbagGroup_) root->add(airbagGroup_);
}

void VehicleDamageRig::attachToGroup(const std::shared_ptr<Group>& rootGroup, ExpVehicleRig* expRig,
                                     double length, double width, double height, double massKg) {
  repair();
  if (auto prevRoot = targetRoot_.lock()) {
    if (internals_) prevRoot->remove(internals_);
    if (crackOverlay_) prevRoot->remove(crackOverlay_);
    if (airbagGroup_) prevRoot->remove(airbagGroup_);
  }
  target_ = nullptr;
  explicitExpRig_ = expRig;
  targetRoot_ = rootGroup;
  length_ = std::clamp(length, 2.8, 13.5);
  width_ = std::clamp(width, 1.3, 2.65);
  height_ = std::clamp(height, 1.1, 4.1);
  massKg_ = std::clamp(massKg, 650.0, 26000.0);
  yMin_ = 0.0;
  zFront_ = -length_ * 0.5;
  zRear_ = length_ * 0.5;
  clearTracks();
  impactHistory_.clear();

  ExpVehicleRig* rig = resolveExpRig();
  lastExpActive_ = rig && rig->active();
  lastExpBuildId_ = lastExpActive_ ? rig->buildId() : 0;

  if (!rootGroup) return;
  buildInternals();
  rootGroup->add(internals_);
  rootGroup->add(crackOverlay_);
  if (airbagGroup_) rootGroup->add(airbagGroup_);
}

void VehicleDamageRig::clearTracks() {
  for (MeshTrack& tr : tracks_) {
    auto m = tr.mesh.lock();
    if (tr.geom) {
      if (AttrPtr pos = tr.geom->getAttribute("position"); pos && tr.restPos && pos->length() == tr.restPos->length()) {
        for (size_t i = 0; i < pos->length(); i++) pos->put(i, tr.restPos->at(i));
        pos->needsUpdate();
      }
      if (AttrPtr nor = tr.geom->getAttribute("normal"); nor && tr.restNor && nor->length() == tr.restNor->length()) {
        for (size_t i = 0; i < nor->length(); i++) nor->put(i, tr.restNor->at(i));
        nor->needsUpdate();
      }
      if (tr.scuffReady) {
        if (tr.hadOrigColor && tr.restCol) {
          if (AttrPtr col = tr.geom->getAttribute("color"); col && col->length() == tr.restCol->length()) {
            for (size_t i = 0; i < col->length(); i++) col->put(i, tr.restCol->at(i));
            col->needsUpdate();
          }
        } else {
          tr.geom->deleteAttribute("color");
        }
      }
      tr.geom->computeBoundingSphere();
    }
    if (m && tr.scuffReady) {
      if (tr.origMat) m->material = tr.origMat;
      if (!tr.origMats.empty()) m->materials = tr.origMats;
    }
  }
  tracks_.clear();
  for (const RigidPartTrack& rp : rigidParts_) {
    if (auto o = rp.obj.lock()) {
      o->position.copy(rp.restPos);
      o->rotation.set(rp.restRot.x, rp.restRot.y, rp.restRot.z);
    }
  }
  rigidParts_.clear();
}

void VehicleDamageRig::syncTargetRig() {
  auto root = targetRoot_.lock();
  if (!root) return;
  ExpVehicleRig* rig = resolveExpRig();
  const bool expNow = rig && rig->active();
  const uint64_t bidNow = expNow ? rig->buildId() : 0;
  if (expNow == lastExpActive_ && bidNow == lastExpBuildId_) return;

  lastExpActive_ = expNow;
  lastExpBuildId_ = bidNow;

  // Save prior JBeam plastic state across LOD switch by re-capturing & re-skinning the new LOD
  if (internals_) root->remove(internals_);
  if (crackOverlay_) root->remove(crackOverlay_);
  if (airbagGroup_) root->remove(airbagGroup_);
  buildInternals();
  root->add(internals_);
  root->add(crackOverlay_);
  if (airbagGroup_) root->add(airbagGroup_);

  clearTracks();
  captureDeformableMeshes();

  // Reapply any historical impacts cleanly if this LOD arrived after impacts occurred
  if (!impactHistory_.empty() && jbeam_.cascade().maxNodeDisp < 1e-4) {
    for (const LocalImpact& past : impactHistory_) {
      jbeam_.injectImpact(past);
    }
    for (int s = 0; s < 12; s++) jbeam_.step(0.02, 0.0);
  }
  if (jbeam_.cascade().maxNodeDisp > 1e-4) {
    updateDeformedMeshes(true);
    updateInternalsFromJBeam();
  }
  if (expNow && rig) {
    if (panels_[static_cast<size_t>(PanelSlot::Hood)].stage == PanelStage::Detached) rig->setPartDetached("hood", true);
    if (panels_[static_cast<size_t>(PanelSlot::Trunk)].stage == PanelStage::Detached) rig->setPartDetached("trunk", true);
    if (panels_[static_cast<size_t>(PanelSlot::DoorFL)].stage == PanelStage::Detached) rig->setPartDetached("door_fl", true);
    if (panels_[static_cast<size_t>(PanelSlot::DoorFR)].stage == PanelStage::Detached) rig->setPartDetached("door_fr", true);
    if (panels_[static_cast<size_t>(PanelSlot::DoorRL)].stage == PanelStage::Detached) rig->setPartDetached("door_rl", true);
    if (panels_[static_cast<size_t>(PanelSlot::DoorRR)].stage == PanelStage::Detached) rig->setPartDetached("door_rr", true);
  }
}

void VehicleDamageRig::buildInternals() {
  internals_ = make<Group>();
  internals_->name = "damage:internals";

  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();
  hasGlbEngine_ = expActive && rigHasModelledEngine(rig);

  Vector3 bMin, bMax;
  const bool hasGlbBounds = expActive && rig->localBounds(bMin, bMax);
  const double xMin = hasGlbBounds ? bMin.x : (-width_ * 0.5);
  const double xMax = hasGlbBounds ? bMax.x : (width_ * 0.5);
  const double zF = hasGlbBounds ? bMin.z : (-length_ * 0.5);
  const double zR = hasGlbBounds ? bMax.z : (length_ * 0.5);
  const double zMid = (zF + zR) * 0.5;
  const double len = hasGlbBounds ? std::clamp(zR - zF, 2.4, 13.5) : length_;
  const double wid = hasGlbBounds ? std::clamp(xMax - xMin, 1.3, 2.65) : width_;
  const double minY = hasGlbBounds ? std::max(0.0, bMin.y) : 0.0;
  const double hgt = hasGlbBounds ? std::clamp(bMax.y - bMin.y, 1.1, 4.1) : height_;
  const double hw = wid * 0.5;

  length_ = len;
  width_ = wid;
  height_ = hgt;
  yMin_ = minY;
  zFront_ = zF;
  zRear_ = zR;

  // Fit the 44-node, 141-beam JBeam chassis cage cleanly to exact vehicle bounds and mass class!
  jbeam_.initBounds(xMin, xMax, minY, minY + hgt, zF, zR, massKg_);

  static MaterialPtr steel = skinmat::make({.color = Color(0x545b64)}, [] {
    skinmat::Maps m;
    m.roughness = 0.45;
    m.metallic = 0.80;
    m.allowNoMap = true;
    return m;
  });
  static MaterialPtr darkMetal = skinmat::make({.color = Color(0x282b30)}, [] {
    skinmat::Maps m;
    m.roughness = 0.58;
    m.metallic = 0.65;
    m.allowNoMap = true;
    return m;
  });
  static MaterialPtr alu = skinmat::make({.color = Color(0xa2aab4)}, [] {
    skinmat::Maps m;
    m.roughness = 0.34;
    m.metallic = 0.88;
    m.allowNoMap = true;
    return m;
  });
  static MaterialPtr radCore = lambert({.color = Color(0x646c74)});
  static MaterialPtr coolantTankMat = lambert({.color = Color(0xd87c8a)});
  static MaterialPtr washerTankMat = lambert({.color = Color(0x4b93d6)});
  static MaterialPtr springMat = lambert({.color = Color(0xba2c2c)});

  // Helper: capture factory rest buffers on subdivided structural internals for exact 0.000 mm KeyT restoration.
  auto makeDeformableBox = [&](const char* name, double bw, double bh, double bd, int sx, int sy, int sz,
                               const MaterialPtr& mat, const Vector3& origin, DeformableInternal& out) {
    auto g = boxGeometry(bw, bh, bd, sx, sy, sz);
    if (AttrPtr p = g->getAttribute("position")) p->setDynamic();
    if (AttrPtr nr = g->getAttribute("normal")) nr->setDynamic();
    auto m = make<Mesh>(g, mat);
    m->name = name;
    m->position.copy(origin);
    out.mesh = m;
    out.restPos = g->getAttribute("position") ? g->getAttribute("position")->clone() : nullptr;
    out.restNor = g->getAttribute("normal") ? g->getAttribute("normal")->clone() : nullptr;
    out.restOrigin.copy(origin);
    out.deformed = false;
    return m;
  };

  // 1. Twin subdivided longitudinal frame rails (Laengstraeger) beneath the floorpan — physically fold/buckle from JBeam!
  const double railX = hw * 0.44;
  const double railY = minY + 0.30;
  const double railLen = std::max(1.6, len - 0.60);
  railLMesh_ = makeDeformableBox("damage:railL", 0.08, 0.095, railLen, 1, 1, 28, steel, Vector3(-railX, railY, zMid), railLDef_);
  railRMesh_ = makeDeformableBox("damage:railR", 0.08, 0.095, railLen, 1, 1, 28, steel, Vector3(railX, railY, zMid), railRDef_);
  internals_->add(railLMesh_, railRMesh_);

  // 2. Front aluminum and rear steel subdivided crash crossbeams + accordion crash boxes (Pralldaempfer)
  frontBeamMesh_ = makeDeformableBox("damage:frontBeam", wid * 0.68, 0.092, 0.068, 14, 1, 1, alu,
                                     Vector3(0, minY + 0.39, zF + 0.18), frontBeamDef_);
  crashBoxLMesh_ = makeDeformableBox("damage:crashBoxL", 0.086, 0.088, 0.18, 1, 1, 8, darkMetal,
                                     Vector3(-railX, minY + 0.38, zF + 0.28), crashBoxLDef_);
  crashBoxRMesh_ = makeDeformableBox("damage:crashBoxR", 0.086, 0.088, 0.18, 1, 1, 8, darkMetal,
                                     Vector3(railX, minY + 0.38, zF + 0.28), crashBoxRDef_);
  rearBeamMesh_ = makeDeformableBox("damage:rearBeam", wid * 0.66, 0.092, 0.065, 10, 1, 1, steel,
                                    Vector3(0, minY + 0.42, zR - 0.18), rearBeamDef_);
  internals_->add(frontBeamMesh_, crashBoxLMesh_, crashBoxRMesh_, rearBeamMesh_);

  // 3. Cooling radiator + shroud + spinning electric fan (kept tucked cleanly below the hood line)
  const double radH = hasGlbEngine_ ? 0.25 : 0.30;
  const double radY = minY + (hasGlbEngine_ ? 0.43 : 0.48);
  const double radZ = zF + (hasGlbEngine_ ? 0.28 : 0.33);
  radMesh_ = make<Mesh>(boxGeometry(wid * 0.42, radH, 0.044), radCore);
  radMesh_->position.set(0, radY, radZ);
  internals_->add(radMesh_);

  fanBlade_ = make<Group>();
  fanBlade_->name = "internals:fan";
  fanBlade_->position.set(0.06, radY, radZ + 0.04);
  fanBlade_->add(make<Mesh>(cylinderGeometry(0.038, 0.038, 0.022, 10)->rotateX(PI / 2).shared_from_this(), darkMetal));
  for (int b = 0; b < 5; b++) {
    auto blade = make<Mesh>(boxGeometry(0.028, 0.10, 0.010), darkMetal);
    const double a = (static_cast<double>(b) / 5.0) * 2.0 * PI;
    blade->position.set(std::cos(a) * 0.066, std::sin(a) * 0.066, 0.0);
    blade->rotation.z = a;
    fanBlade_->add(blade);
  }
  internals_->add(fanBlade_);

  // 4. Engine block, valve cover, battery & reservoirs — ONLY when GLB lacks its own Engine_*
  if (!hasGlbEngine_) {
    auto block = make<Mesh>(boxGeometry(0.42, 0.36, 0.52), alu);
    block->position.set(0, minY + 0.48, zF + 0.80);
    auto valveCover = make<Mesh>(boxGeometry(0.36, 0.075, 0.46), darkMetal);
    valveCover->position.set(0, minY + 0.69, zF + 0.80);
    auto battery = make<Mesh>(boxGeometry(0.20, 0.17, 0.15), darkMetal);
    battery->position.set(-hw * 0.44, minY + 0.54, zF + 0.92);
    auto coolantTank = make<Mesh>(sphereGeometry(0.085, 10, 8), coolantTankMat);
    coolantTank->position.set(hw * 0.42, minY + 0.58, zF + 0.86);
    auto washerTank = make<Mesh>(boxGeometry(0.12, 0.17, 0.12), washerTankMat);
    washerTank->position.set(hw * 0.38, minY + 0.44, zF + 0.60);
    internals_->add(block, valveCover, battery, coolantTank, washerTank);
  }

  // 5. Four McPherson struts and lower control arms (anchored to GLB wheel hubs when available)
  const double wb = len * 0.58;
  for (int i = 0; i < 4; i++) {
    const double sx = (i % 2 == 0) ? -1.0 : 1.0;
    double sz = zMid + ((i < 2) ? -wb * 0.5 : wb * 0.5);
    double hubX = sx * hw * 0.72;
    double hubY = minY + 0.30;
    Vector3 wPos;
    double wRad = 0.32;
    if (expActive && rig->wheelLocalPos(i, wPos, wRad)) {
      sz = wPos.z;
      hubX = wPos.x * 0.78;
      hubY = std::max(0.24, wPos.y);
    }
    auto arm = make<Mesh>(boxGeometry(std::abs(hubX) * 0.56, 0.042, 0.12), steel);
    arm->position.set(hubX * 0.72, hubY - 0.04, sz);
    auto strut = make<Mesh>(cylinderGeometry(0.028, 0.032, 0.38, 8), springMat);
    strut->position.set(hubX * 0.92, hubY + 0.18, sz);
    strut->rotation.z = sx * 0.12;
    armMeshes_[static_cast<size_t>(i)] = arm;
    strutMeshes_[static_cast<size_t>(i)] = strut;
    armRestPos_[static_cast<size_t>(i)] = arm->position;
    strutRestPos_[static_cast<size_t>(i)] = strut->position;
    internals_->add(arm, strut);
  }

  // 6. Multi-ring laminated shattered windshield overlay (aligned to actual body bounds; crisp inside & outside!)
  crackMat_ = lambert({.color = Color(0xffffff),
                       .map = shatterTexture(),
                       .transparent = true,
                       .opacity = 0.0,
                       .side = Side::Double,
                       .depthWrite = false,
                       .polygonOffset = true,
                       .polygonOffsetFactor = -2,
                       .polygonOffsetUnits = -4});
  const bool cabOverTruck = hgt > 2.35 && len > 6.1;
  const bool tallVan = !cabOverTruck && hgt > 2.05;
  const double winW = wid * (cabOverTruck ? 0.82 : (tallVan ? 0.78 : 0.74));
  const double winH = cabOverTruck ? std::min(1.05, hgt * 0.34)
                                   : (tallVan ? std::min(0.86, hgt * 0.34) : std::min(0.64, hgt * 0.42));
  crackOverlay_ = make<Mesh>(planeGeometry(winW, winH), crackMat_);
  crackOverlay_->name = "damage:windscreenCrack";
  crackRestPos_.set(0,
                    minY + (cabOverTruck ? hgt * 0.66 : (tallVan ? hgt * 0.67 : hgt * 0.77)),
                    cabOverTruck ? (zF + 0.24) : (tallVan ? (zF + len * 0.24) : (zF + len * 0.385)));
  crackRestRotX_ = cabOverTruck ? -0.16 : (tallVan ? -0.58 : -1.01);
  crackRestH_ = winH;
  crackOverlay_->position.copy(crackRestPos_);
  crackOverlay_->rotation.x = crackRestRotX_;
  crackOverlay_->visible = false;
  crackOverlay_->renderOrder = 5;

  // 7. Deployed driver steering-wheel SRS airbag mesh (auto-aligned to GLB SteeringWheel_Pivot when present!)
  airbagGroup_ = buildDriverAirbagGroup();
  airbagRestPos_.set(-wid * 0.205, minY + (cabOverTruck ? hgt * 0.56 : (tallVan ? hgt * 0.52 : hgt * 0.57)),
                     cabOverTruck ? (zF + 0.56) : (tallVan ? (zF + len * 0.27) : (zF + len * 0.42)));
  if (expActive && targetRoot_.lock()) {
    auto root = targetRoot_.lock();
    root->updateMatrixWorld(true);
    Matrix4 invRoot = root->matrixWorld.clone().invert();
    std::shared_ptr<Group> swNode = rig->node("SteeringWheel_Pivot");
    if (!swNode) swNode = rig->node("SteeringColumn_Root");
    if (swNode) {
      Vector3 swLocal;
      swLocal.setFromMatrixPosition(swNode->matrixWorld).applyMatrix4(invRoot);
      if (std::isfinite(swLocal.x) && std::isfinite(swLocal.y) && std::isfinite(swLocal.z)) {
        // Position pillow center slightly back (+Z) & up (+Y) from wheel hub right in front of the steering rim
        airbagRestPos_.set(swLocal.x, swLocal.y + 0.04, swLocal.z + 0.13);
      }
    }
  }
  airbagGroup_->position.copy(airbagRestPos_);
  airbagGroup_->rotation.set(-0.28, 0.0, 0.0);
  airbagGroup_->visible = airbagDeployed_;
}

void VehicleDamageRig::updateInternalsFromJBeam() {
  if (!internals_) return;
  const auto& jNodes = jbeam_.nodes();
  const Vector3 dBumpC = jbeam_.nodeDisplacement(JB_F_BUMP_C);
  const Vector3 dBumpL = jbeam_.nodeDisplacement(JB_F_BUMP_CL);
  const Vector3 dBumpR = jbeam_.nodeDisplacement(JB_F_BUMP_CR);
  const Vector3 dCoreC = jbeam_.nodeDisplacement(JB_F_CORE_C);

  const double hw = width_ * 0.5;
  const double railX = hw * 0.44;
  const double railY = yMin_ + 0.30;
  const double radY = yMin_ + (hasGlbEngine_ ? 0.43 : 0.48);
  const double radZ = zFront_ + (hasGlbEngine_ ? 0.28 : 0.33);
  const JBeamChassis::PoleEnvelope& pole = jbeam_.poleEnvelope();
  const bool factoryRest = (jbeam_.cascade().maxNodeDisp < 1e-5);

  auto restoreInternal = [](DeformableInternal& di) {
    if (!di.mesh || !di.mesh->geometry) return;
    di.mesh->position.copy(di.restOrigin);
    di.mesh->rotation.set(0.0, 0.0, 0.0);
    di.mesh->scale.set(1.0, 1.0, 1.0);
    if (!di.deformed) return;
    if (AttrPtr p = di.mesh->geometry->getAttribute("position"); p && di.restPos && p->length() == di.restPos->length()) {
      for (size_t i = 0; i < p->length(); i++) p->put(i, di.restPos->at(i));
      p->needsUpdate();
    }
    if (AttrPtr nr = di.mesh->geometry->getAttribute("normal"); nr && di.restNor && nr->length() == di.restNor->length()) {
      for (size_t i = 0; i < nr->length(); i++) nr->put(i, di.restNor->at(i));
      nr->needsUpdate();
    }
    di.mesh->geometry->computeBoundingSphere();
    di.deformed = false;
  };

  // 1. Deform twin subdivided longitudinal frame rails (Laengstraeger) with true multi-station Euler Z/V-buckling & accordion folding!
  Vector3 frontRailTipL(-railX, railY, zFront_ + 0.30);
  Vector3 frontRailTipR(railX, railY, zFront_ + 0.30);
  auto deformRail = [&](DeformableInternal& di, double side, int bumpF, int railF, int fwSill, int midSill, int railR,
                        int bumpR, Vector3& outFrontTip) {
    if (!di.mesh || !di.mesh->geometry || !di.restPos) return;
    if (factoryRest) {
      restoreInternal(di);
      outFrontTip.set(side * railX, railY, zFront_ + 0.30);
      return;
    }

    const double baseX = side * railX;
    const double rz[6] = {
        zFront_ + 0.30,
        jNodes[static_cast<size_t>(railF)].restPos.z,
        jNodes[static_cast<size_t>(fwSill)].restPos.z,
        jNodes[static_cast<size_t>(midSill)].restPos.z,
        jNodes[static_cast<size_t>(railR)].restPos.z,
        zRear_ - 0.30,
    };

    const Vector3 dBF = jbeam_.nodeDisplacement(bumpF);
    const Vector3 dRF = jbeam_.nodeDisplacement(railF);
    const Vector3 dFW = jbeam_.nodeDisplacement(fwSill);
    const Vector3 dMD = jbeam_.nodeDisplacement(midSill);
    const Vector3 dRR = jbeam_.nodeDisplacement(railR);
    const Vector3 dBR = jbeam_.nodeDisplacement(bumpR);

    Vector3 sp[6];
    // Station 0: front rail tip behind bumper crash box (never protrudes ahead of crushed bumper, wall, or pole!)
    double tipZ = rz[0] + std::max(dBF.z * 0.90 + dRF.z * 0.10, dRF.z);
    tipZ = std::max(tipZ, jNodes[static_cast<size_t>(bumpF)].pos.z + 0.08);
    if (pole.active) tipZ = std::max(tipZ, pole.z + pole.radius + 0.06);
    sp[0].set(baseX + dBF.x * 0.65 + dRF.x * 0.35, railY + dBF.y * 0.45 + dRF.y * 0.55, tipZ);

    // Stations 1..4: main front rail, firewall sill knee, mid-floorpan rocker, rear rail kick-up
    sp[1].set(baseX + dRF.x, railY + dRF.y, rz[1] + dRF.z);
    sp[2].set(baseX + dFW.x * 0.80, railY + dFW.y * 0.85, rz[2] + dFW.z);
    sp[3].set(baseX + dMD.x * 0.70, railY + dMD.y * 0.70, rz[3] + dMD.z);
    sp[4].set(baseX + dRR.x, railY + dRR.y, rz[4] + dRR.z);

    // Station 5: rear rail tail ahead of rear bumper (compresses cleanly on rear-end impacts!)
    double tailZ = rz[5] + std::min(dBR.z * 0.90 + dRR.z * 0.10, dRR.z);
    tailZ = std::min(tailZ, jNodes[static_cast<size_t>(bumpR)].pos.z - 0.08);
    sp[5].set(baseX + dBR.x * 0.65 + dRR.x * 0.35, railY + dBR.y * 0.45 + dRR.y * 0.55, tailZ);

    // Enforce strict monotonic Z progression along the rail so steel folds without inverting inside-out.
    for (int k = 4; k >= 0; k--) {
      if (sp[k].z > sp[k + 1].z - 0.05) sp[k].z = sp[k + 1].z - 0.05;
    }
    // Re-clamp front tip behind crushed bumper/wall if rearwards cascade pushed it slightly forward
    const double minFrontZ = pole.active ? std::max(jNodes[static_cast<size_t>(bumpF)].pos.z + 0.06, pole.z + pole.radius + 0.05)
                                         : (jNodes[static_cast<size_t>(bumpF)].pos.z + 0.06);
    if (sp[0].z < minFrontZ) {
      sp[0].z = minFrontZ;
      for (int k = 1; k < 6; k++) {
        if (sp[k].z < sp[k - 1].z + 0.05) sp[k].z = sp[k - 1].z + 0.05;
      }
    }
    outFrontTip.copy(sp[0]);

    double segComp[5]{};
    double segArc[5]{};
    for (int k = 0; k < 5; k++) {
      const double lRest = std::max(0.08, rz[k + 1] - rz[k]);
      const double lCur = std::max(0.04, sp[k + 1].z - sp[k].z);
      segComp[k] = clamp01(1.0 - lCur / lRest);
      segArc[k] = std::sqrt(std::max(0.0, lRest * lRest - lCur * lCur));
    }

    const double minRailY = yMin_ + 0.08;
    const double maxRailY = yMin_ + height_ * 0.56;
    const double maxRailX = hw * 0.94;

    auto evalSpine = [&](double zRoot, double& outFold, double& outU) -> Vector3 {
      int k = 0;
      while (k < 4 && zRoot > rz[k + 1]) k++;
      const double span = std::max(1e-4, rz[k + 1] - rz[k]);
      const double u = clamp01((zRoot - rz[k]) / span);
      outU = u;

      Vector3 pt(sp[k].x + (sp[k + 1].x - sp[k].x) * u,
                 sp[k].y + (sp[k + 1].y - sp[k].y) * u,
                 sp[k].z + (sp[k + 1].z - sp[k].z) * u);

      const double comp = segComp[k];
      const double arc = segArc[k];
      const double fold = clamp01((comp - 0.05) / 0.52);
      outFold = fold;

      if (fold > 1e-4) {
        const double sin1 = std::sin(PI * u);
        const double sin2 = std::sin(2.0 * PI * u);
        const double sin3 = std::sin(3.0 * PI * u);
        const double sin4 = std::sin(4.0 * PI * u);
        const double knee = std::pow(std::max(0.0, sin1), 0.78);
        if (k == 0) {
          // Front rail horn: tight multi-wave accordion Z-buckling + upward crease!
          pt.y += (std::min(0.20, arc * 0.25) * knee + std::min(0.085, arc * 0.11) * sin3 * fold) * fold;
          pt.x += side * (std::min(0.14, arc * 0.18) * sin2 + std::min(0.055, arc * 0.08) * sin4) * fold;
          pt.z += std::min(0.04, arc * 0.05) * sin4 * fold;
        } else if (k == 1) {
          // Main front longitudinal rail (Laengstraeger -> firewall): dramatic Euler V-knee upward & outward + ripples!
          pt.y += (std::min(0.24, arc * 0.30) * knee + std::min(0.065, arc * 0.08) * sin3 * fold) * fold;
          pt.x += side * (std::min(0.16, arc * 0.20) * knee + std::min(0.07, arc * 0.09) * sin2) * fold;
        } else if (k == 2) {
          // Firewall-to-B-pillar floorpan rail: hyper-velocity toe-board buckle kink downward/outward!
          pt.y -= std::min(0.11, arc * 0.16) * knee * fold;
          pt.x += side * std::min(0.09, arc * 0.13) * sin1 * fold;
        } else if (k == 3) {
          // Mid-cabin to rear rail transition: subtle floor bow if compressed
          pt.y += std::min(0.08, arc * 0.12) * sin1 * fold;
          pt.x += side * std::min(0.06, arc * 0.09) * sin1 * fold;
        } else {
          // Rear longitudinal rail (rear kick-up -> rear bumper): symmetric rear Euler V-knee & accordion fold!
          pt.y += (std::min(0.21, arc * 0.27) * knee + std::min(0.06, arc * 0.08) * sin3 * fold) * fold;
          pt.x += side * (std::min(0.13, arc * 0.17) * knee + std::min(0.05, arc * 0.07) * sin2) * fold;
        }
      }

      if (pole.active && pt.z < pole.z + pole.radius + 0.12) {
        const double dxP = pt.x - pole.x;
        const double minR = pole.radius + 0.07;
        if (std::abs(dxP) < minR) {
          const double sgn = (dxP == 0.0) ? side : (dxP > 0.0 ? 1.0 : -1.0);
          pt.x = pole.x + sgn * minR;
        }
      }
      pt.x = std::clamp(pt.x, -maxRailX, maxRailX);
      pt.y = std::clamp(pt.y, minRailY, maxRailY);
      return pt;
    };

    AttrPtr pos = di.mesh->geometry->getAttribute("position");
    const size_t n = pos->count();
    for (size_t i = 0; i < n; i++) {
      const double lx = di.restPos->getX(i);
      const double ly = di.restPos->getY(i);
      const double lz = di.restPos->getZ(i);
      const double zRoot = di.restOrigin.z + lz;

      double fold = 0.0, u = 0.0;
      const Vector3 c0 = evalSpine(zRoot, fold, u);
      double df = 0.0, du = 0.0;
      const Vector3 cPrev = evalSpine(std::max(rz[0], zRoot - 0.03), df, du);
      const Vector3 cNext = evalSpine(std::min(rz[5], zRoot + 0.03), df, du);

      Vector3 tang(cNext.x - cPrev.x, cNext.y - cPrev.y, cNext.z - cPrev.z);
      if (tang.lengthSq() < 1e-8) tang.set(0.0, 0.0, 1.0);
      else tang.normalize();

      // Local right-handed cross-section frame (R ~ +X, U ~ +Y when tang = +Z)
      Vector3 right(tang.z, 0.0, -tang.x);
      if (right.lengthSq() < 1e-6) right.set(1.0, 0.0, 0.0);
      else right.normalize();
      Vector3 up(tang.y * right.z - tang.z * right.y,
                 tang.z * right.x - tang.x * right.z,
                 tang.x * right.y - tang.y * right.x);
      if (up.lengthSq() < 1e-6) up.set(0.0, 1.0, 0.0);
      else up.normalize();

      // Hollow steel box-section crease bulging where accordion walls buckle outward
      const double bulge = 1.0 + 0.30 * fold * std::abs(std::cos(4.0 * PI * u));
      const double vx = c0.x + right.x * (lx * bulge) + up.x * (ly * bulge);
      const double vy = std::clamp(c0.y + right.y * (lx * bulge) + up.y * (ly * bulge), yMin_ + 0.055, maxRailY + 0.08);
      const double vz = c0.z + right.z * (lx * bulge) + up.z * (ly * bulge);
      pos->setXYZ(i, vx - di.restOrigin.x, vy - di.restOrigin.y, vz - di.restOrigin.z);
    }
    pos->needsUpdate();
    di.mesh->geometry->computeVertexNormals();
    di.mesh->geometry->computeBoundingSphere();
    di.mesh->position.copy(di.restOrigin);
    di.mesh->rotation.set(0.0, 0.0, 0.0);
    di.mesh->scale.set(1.0, 1.0, 1.0);
    di.deformed = true;
  };
  deformRail(railLDef_, -1.0, JB_F_BUMP_CL, JB_F_RAIL_L, JB_FW_SILL_L, JB_MID_SILL_L, JB_R_RAIL_L, JB_R_BUMP_L, frontRailTipL);
  deformRail(railRDef_, +1.0, JB_F_BUMP_CR, JB_F_RAIL_R, JB_FW_SILL_R, JB_MID_SILL_R, JB_R_RAIL_R, JB_R_BUMP_R, frontRailTipR);

  // 2. Deform subdivided front aluminum crash crossbeam (bends into a crisp V around poles & twists on 40% offset!)
  if (frontBeamDef_.mesh && frontBeamDef_.mesh->geometry && frontBeamDef_.restPos) {
    if (factoryRest) {
      restoreInternal(frontBeamDef_);
    } else {
      const int bIds[5] = {JB_F_BUMP_L, JB_F_BUMP_CL, JB_F_BUMP_C, JB_F_BUMP_CR, JB_F_BUMP_R};
      double bx[5];
      Vector3 bd[5];
      for (int k = 0; k < 5; k++) {
        bx[k] = jNodes[static_cast<size_t>(bIds[k])].restPos.x;
        bd[k] = jbeam_.nodeDisplacement(bIds[k]);
      }
      auto sampleFrontDisp = [&](double xRoot) -> Vector3 {
        if (xRoot <= bx[0]) return bd[0];
        if (xRoot >= bx[4]) return bd[4];
        int k = 0;
        while (k < 3 && xRoot > bx[k + 1]) k++;
        const double t = clamp01((xRoot - bx[k]) / std::max(1e-4, bx[k + 1] - bx[k]));
        return Vector3(bd[k].x + (bd[k + 1].x - bd[k].x) * t,
                       bd[k].y + (bd[k + 1].y - bd[k].y) * t,
                       bd[k].z + (bd[k + 1].z - bd[k].z) * t);
      };
      AttrPtr pos = frontBeamDef_.mesh->geometry->getAttribute("position");
      const size_t n = pos->count();
      for (size_t i = 0; i < n; i++) {
        const double lx = frontBeamDef_.restPos->getX(i);
        const double ly = frontBeamDef_.restPos->getY(i);
        const double lz = frontBeamDef_.restPos->getZ(i);
        const Vector3 d = sampleFrontDisp(frontBeamDef_.restOrigin.x + lx);
        double wx = frontBeamDef_.restOrigin.x + lx + d.x * 0.30;
        double wy = std::max(yMin_ + 0.08, frontBeamDef_.restOrigin.y + ly + d.y * 0.65);
        double wz = frontBeamDef_.restOrigin.z + lz + d.z * 0.96 + 0.03;
        if (pole.active && pole.depth > 0.04) {
          const double px = wx - pole.x;
          const double rWrap = pole.radius + 0.055;
          if (std::abs(px) < rWrap) {
            const double zCyl = pole.z + std::sqrt(std::max(0.0, rWrap * rWrap - px * px));
            wz = std::max(wz, zCyl);
          }
        }
        pos->setXYZ(i, wx - frontBeamDef_.restOrigin.x, wy - frontBeamDef_.restOrigin.y, wz - frontBeamDef_.restOrigin.z);
      }
      pos->needsUpdate();
      frontBeamDef_.mesh->geometry->computeVertexNormals();
      frontBeamDef_.mesh->geometry->computeBoundingSphere();
      frontBeamDef_.mesh->position.copy(frontBeamDef_.restOrigin);
      frontBeamDef_.mesh->rotation.set(0.0, 0.0, 0.0);
      frontBeamDef_.mesh->scale.set(1.0, 1.0, 1.0);
      frontBeamDef_.deformed = true;
    }
  }

  // 3. Deform subdivided accordion crash boxes (Pralldaempfer) bridging front bumper beam to folded longitudinal rails!
  auto deformCrashBox = [&](DeformableInternal& di, double side, int bumpIdx, const Vector3& railTip) {
    if (!di.mesh || !di.mesh->geometry || !di.restPos) return;
    if (factoryRest) {
      restoreInternal(di);
      return;
    }
    const Vector3 dB = jbeam_.nodeDisplacement(bumpIdx);
    const double restLen = 0.18;
    const double restZ0 = di.restOrigin.z - restLen * 0.5;
    double frontZ = restZ0 + dB.z * 0.94 + 0.02;
    if (pole.active) frontZ = std::max(frontZ, pole.z + pole.radius + 0.05);
    const Vector3 p0(side * railX + dB.x * 0.70, di.restOrigin.y + dB.y * 0.60, std::min(frontZ, railTip.z - 0.03));
    const Vector3 p1(railTip.x, std::max(yMin_ + 0.12, railTip.y + 0.06), std::max(railTip.z, p0.z + 0.03));
    const double curLen = std::max(0.03, p1.z - p0.z);
    const double comp = clamp01(1.0 - curLen / restLen);

    AttrPtr pos = di.mesh->geometry->getAttribute("position");
    const size_t n = pos->count();
    for (size_t i = 0; i < n; i++) {
      const double lx = di.restPos->getX(i);
      const double ly = di.restPos->getY(i);
      const double lz = di.restPos->getZ(i);
      const double u = clamp01((lz + restLen * 0.5) / restLen);
      const double cx = p0.x + (p1.x - p0.x) * u;
      const double cy = p0.y + (p1.y - p0.y) * u + comp * 0.045 * std::sin(PI * u);
      const double cz = p0.z + (p1.z - p0.z) * u;
      // 4 crisp alternating accordion bellows ridges as hollow aluminum crash box flattens!
      const double pleat = 1.0 + comp * 0.42 * std::sin(8.0 * PI * u);
      const double pleatY = 1.0 + comp * 0.42 * std::cos(8.0 * PI * u);
      pos->setXYZ(i, (cx + lx * pleat) - di.restOrigin.x,
                  std::max(yMin_ + 0.06, cy + ly * pleatY) - di.restOrigin.y,
                  cz - di.restOrigin.z);
    }
    pos->needsUpdate();
    di.mesh->geometry->computeVertexNormals();
    di.mesh->geometry->computeBoundingSphere();
    di.mesh->position.copy(di.restOrigin);
    di.mesh->rotation.set(0.0, 0.0, 0.0);
    di.mesh->scale.set(1.0, 1.0, 1.0);
    di.deformed = true;
  };
  deformCrashBox(crashBoxLDef_, -1.0, JB_F_BUMP_CL, frontRailTipL);
  deformCrashBox(crashBoxRDef_, +1.0, JB_F_BUMP_CR, frontRailTipR);

  // 4. Deform subdivided rear steel crash crossbeam from rear bumper JBeam nodes
  if (rearBeamDef_.mesh && rearBeamDef_.mesh->geometry && rearBeamDef_.restPos) {
    if (factoryRest) {
      restoreInternal(rearBeamDef_);
    } else {
      const int rbIds[3] = {JB_R_BUMP_L, JB_R_BUMP_C, JB_R_BUMP_R};
      double rbx[3];
      Vector3 rbd[3];
      for (int k = 0; k < 3; k++) {
        rbx[k] = jNodes[static_cast<size_t>(rbIds[k])].restPos.x;
        rbd[k] = jbeam_.nodeDisplacement(rbIds[k]);
      }
      auto sampleRearDisp = [&](double xRoot) -> Vector3 {
        if (xRoot <= rbx[0]) return rbd[0];
        if (xRoot >= rbx[2]) return rbd[2];
        const int k = (xRoot > rbx[1]) ? 1 : 0;
        const double t = clamp01((xRoot - rbx[k]) / std::max(1e-4, rbx[k + 1] - rbx[k]));
        return Vector3(rbd[k].x + (rbd[k + 1].x - rbd[k].x) * t,
                       rbd[k].y + (rbd[k + 1].y - rbd[k].y) * t,
                       rbd[k].z + (rbd[k + 1].z - rbd[k].z) * t);
      };
      AttrPtr pos = rearBeamDef_.mesh->geometry->getAttribute("position");
      const size_t n = pos->count();
      for (size_t i = 0; i < n; i++) {
        const double lx = rearBeamDef_.restPos->getX(i);
        const double ly = rearBeamDef_.restPos->getY(i);
        const double lz = rearBeamDef_.restPos->getZ(i);
        const Vector3 d = sampleRearDisp(rearBeamDef_.restOrigin.x + lx);
        pos->setXYZ(i, lx + d.x * 0.78, std::max(yMin_ + 0.08 - rearBeamDef_.restOrigin.y, ly + d.y * 0.65),
                    lz + d.z * 0.94 - 0.02);
      }
      pos->needsUpdate();
      rearBeamDef_.mesh->geometry->computeVertexNormals();
      rearBeamDef_.mesh->geometry->computeBoundingSphere();
      rearBeamDef_.mesh->position.copy(rearBeamDef_.restOrigin);
      rearBeamDef_.mesh->rotation.set(0.0, 0.0, 0.0);
      rearBeamDef_.mesh->scale.set(1.0, 1.0, 1.0);
      rearBeamDef_.deformed = true;
    }
  }

  if (radMesh_) {
    const double baseRZ = radZ + std::max(dCoreC.z, dBumpC.z * 0.85) + 0.04;
    const double rZ = pole.active ? std::max(baseRZ, pole.z + pole.radius + 0.10) : baseRZ;
    const double rYaw = std::clamp((dBumpR.z - dBumpL.z) * 0.65, -0.50, 0.50);
    radMesh_->position.set(dCoreC.x * 0.5, radY + dCoreC.y * 0.35, rZ);
    radMesh_->rotation.set(std::clamp(dCoreC.z * 0.6, -0.45, 0.45), rYaw, 0.0);
    if (fanBlade_) {
      fanBlade_->position.set(0.06 + dCoreC.x * 0.5, radY + dCoreC.y * 0.35, rZ + 0.04);
      fanBlade_->rotation.y = rYaw;
    }
  }

  // Keep McPherson struts & lower control arms anchored inside the crushed wheel wells (never floating ahead of nose!)
  const int strutNodes[4] = {JB_F_STRUT_L, JB_F_STRUT_R, JB_R_STRUT_L, JB_R_STRUT_R};
  const int railNodes[4] = {JB_F_RAIL_L, JB_F_RAIL_R, JB_R_RAIL_L, JB_R_RAIL_R};
  const JBeamCascade& cas = jbeam_.cascade();
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    const double sx = (i % 2 == 0) ? -1.0 : 1.0;
    const Vector3 dS = jbeam_.nodeDisplacement(strutNodes[i]);
    const Vector3 dR = jbeam_.nodeDisplacement(railNodes[i]);
    if (armMeshes_[idx]) {
      armMeshes_[idx]->position.set(armRestPos_[idx].x + dR.x * 0.75,
                                    std::max(0.10, armRestPos_[idx].y + dR.y * 0.55),
                                    armRestPos_[idx].z + dR.z * 0.88);
      armMeshes_[idx]->rotation.set(std::clamp(dR.z * 0.25, -0.45, 0.45), cas.wheelToeRad[idx] * 0.65,
                                    cas.wheelCamberRad[idx] * 0.45);
    }
    if (strutMeshes_[idx]) {
      strutMeshes_[idx]->position.set(strutRestPos_[idx].x + dS.x * 0.75,
                                      std::max(0.18, strutRestPos_[idx].y + dS.y * 0.60),
                                      strutRestPos_[idx].z + (dS.z * 0.55 + dR.z * 0.45));
      strutMeshes_[idx]->rotation.set(std::clamp((dR.z - dS.z) * 0.65, -0.55, 0.55), 0.0,
                                      sx * 0.12 + cas.wheelCamberRad[idx] * 0.85);
    }
  }

  // Translate & pitch solid mechanical GLB subassemblies (1.9 TDI engine, clutch, steering column) rearward into crushed bay!
  for (const RigidPartTrack& rp : rigidParts_) {
    auto o = rp.obj.lock();
    if (!o) continue;
    const Vector3 d = jbeam_.nodeDisplacement(rp.driverNode);
    const double mag = d.length();
    if (mag <= rp.triggerDisp + 1e-5) {
      o->position.copy(rp.restPos);
      o->rotation.set(rp.restRot.x, rp.restRot.y, rp.restRot.z);
      continue;
    }
    const double eff = (mag - rp.triggerDisp) / std::max(1e-4, mag);
    double shiftX = d.x * rp.zScale * 0.65 * eff;
    double shiftY = d.y * rp.zScale * 0.45 * eff + std::max(0.0, d.z) * 0.08 * eff;
    double shiftZ = d.z * rp.zScale * eff;
    if (rp.poleAvoid && pole.active && pole.depth > 0.35) {
      // Push engine block, crankshaft, camshaft & TDI cover cleanly behind the penetrating steel pole shaft!
      const double minShiftZ = std::max(0.0, (pole.z + pole.radius + 0.14) - (zFront_ + 0.34));
      shiftZ = std::max(shiftZ, minShiftZ);
    }
    o->position.set(rp.restPos.x + shiftX, rp.restPos.y + shiftY, rp.restPos.z + shiftZ);
    if (std::abs(rp.restPos.z) > 0.2) {
      o->rotation.set(rp.restRot.x - std::clamp(shiftZ * rp.pitchScale, -0.22, 0.26),
                      rp.restRot.y + std::clamp(shiftX * 0.22, -0.22, 0.22),
                      rp.restRot.z + std::clamp(shiftX * 0.22, -0.20, 0.20));
    } else {
      // Root-pivoted compacted engine/crank meshes (restPos at origin): translate cleanly without lever-arm swing!
      o->rotation.set(rp.restRot.x, rp.restRot.y, rp.restRot.z);
    }
  }

  // The room the people sit in: once the bulkhead, a flank or the roof has come a good way into it they are taken
  // out of the picture (until the repair) – the cage folds, they would sit untouched in the middle of it or before it.
  if (!cabinCrushed_) {
    const double bulkhead = std::max({jbeam_.nodeDisplacement(JB_COWL_L).z, jbeam_.nodeDisplacement(JB_COWL_C).z,
                                      jbeam_.nodeDisplacement(JB_COWL_R).z, jbeam_.nodeDisplacement(JB_FW_TUNNEL).z});
    const double flank = std::max(jbeam_.nodeDisplacement(JB_MID_BELT_L).x, -jbeam_.nodeDisplacement(JB_MID_BELT_R).x);
    const double roof = -std::min({jbeam_.nodeDisplacement(JB_ROOF_A_L).y, jbeam_.nodeDisplacement(JB_ROOF_A_R).y,
                                   jbeam_.nodeDisplacement(JB_ROOF_B_L).y, jbeam_.nodeDisplacement(JB_ROOF_B_R).y});
    const double tail = -jbeam_.nodeDisplacement(JB_R_DECK_C).z;
    if (bulkhead > 0.30 || flank > 0.30 || roof > 0.24 || tail > 0.55) {
      cabinCrushed_ = true;
      if (target_) target_->setCrewCrushed(true);
    }
  }

  // Track shattered windshield spiderweb overlay dynamically onto deformed cowl & collapsed A-pillar roof header!
  if (crackOverlay_) {
    const Vector3 cowlRest = jbeam_.nodes()[JB_COWL_C].restPos;
    const Vector3 roofRest = jbeam_.nodes()[JB_ROOF_A_C].restPos;
    const Vector3 cowlPos = jbeam_.nodes()[JB_COWL_C].pos;
    const Vector3 roofPos = jbeam_.nodes()[JB_ROOF_A_C].pos;
    const double winMove = cowlPos.distanceTo(cowlRest) + roofPos.distanceTo(roofRest);
    if (winMove < 0.015) {
      crackOverlay_->position.copy(crackRestPos_);
      crackOverlay_->rotation.set(crackRestRotX_, 0.0, 0.0);
      crackOverlay_->scale.set(1.0, 1.0, 1.0);
    } else {
      const Vector3 dCowl = jbeam_.nodeDisplacement(JB_COWL_C);
      const Vector3 dRoof = jbeam_.nodeDisplacement(JB_ROOF_A_C);
      const double avgX = 0.5 * (dCowl.x + dRoof.x);
      const double avgY = 0.5 * (dCowl.y + dRoof.y);
      const double avgZ = 0.5 * (dCowl.z + dRoof.z);
      const double restSpan = std::max(0.25, roofRest.distanceTo(cowlRest));
      const double curSpan = std::max(0.14, roofPos.distanceTo(cowlPos));
      const double dy = roofPos.y - cowlPos.y;
      const double dz = roofPos.z - cowlPos.z;
      const double restAngle = std::atan2(roofRest.y - cowlRest.y, std::max(0.05, roofRest.z - cowlRest.z));
      const double curAngle = std::atan2(std::max(0.04, dy), std::max(0.05, dz));
      crackOverlay_->position.set(crackRestPos_.x + avgX,
                                  std::max(yMin_ + 0.52, crackRestPos_.y + avgY),
                                  crackRestPos_.z + avgZ);
      crackOverlay_->rotation.set(std::clamp(crackRestRotX_ - (restAngle - curAngle) * 0.85, -1.45, -0.25), 0.0, 0.0);
      crackOverlay_->scale.set(1.0, std::clamp(curSpan / restSpan, 0.42, 1.15), 1.0);
    }
  }

  // Keep deployed driver SRS airbag aligned to steering column & subtle cowl intrusion
  if (airbagGroup_) {
    const Vector3 dCowlL = jbeam_.nodeDisplacement(JB_COWL_L);
    // (it sits on the steering wheel and goes where that goes – with the bulkhead, all the way; in a cabin that
    // has been crushed it is not drawn any more than the people it was for)
    const double mag = dCowlL.length();
    const double eff = mag > 0.03 ? (mag - 0.03) / mag : 0.0;
    airbagGroup_->position.set(airbagRestPos_.x + dCowlL.x * 0.65 * eff,
                               airbagRestPos_.y + dCowlL.y * 0.45 * eff + std::max(0.0, dCowlL.z) * 0.08 * eff,
                               airbagRestPos_.z + dCowlL.z * eff);
    if (cabinCrushed_) airbagGroup_->visible = false;
  }
}

void VehicleDamageRig::captureDeformableMeshes() {
  auto root = targetRoot_.lock();
  if (!root) return;
  root->updateMatrixWorld(true);
  Matrix4 invRoot = root->matrixWorld.clone().invert();

  std::unordered_set<const Mesh*> already;
  for (const MeshTrack& tr : tracks_)
    if (auto sp = tr.mesh.lock()) already.insert(sp.get());
  std::unordered_set<const Object3D*> alreadyRigid;
  for (const RigidPartTrack& rp : rigidParts_)
    if (auto sp = rp.obj.lock()) alreadyRigid.insert(sp.get());

  ExpVehicleRig* rig = resolveExpRig();
  ObjectPtr startNode = (rig && rig->active()) ? ObjectPtr(rig->holder) : ObjectPtr(root);
  const auto& jNodes = jbeam_.nodes();

  std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& obj) {
    if (!obj || !obj->visible) return;
    // Capture rigid mechanical subassemblies (1.9 TDI engine, clutch, synchros, steering column) so they
    // shift cleanly back into the crushed firewall at 150-300 km/h instead of poking through the flattened nose!
    {
      const std::string lo = lowerStr(obj->name);
      const bool isEngineRoot =
          (lo.find("engine_") != std::string::npos && lo.find("enginehood") == std::string::npos &&
           lo.find("enginelid") == std::string::npos) ||
          lo.find("camshaft_") != std::string::npos || lo.find("crankshaft_") != std::string::npos ||
          lo.find("piston_") != std::string::npos;
      const bool isDrivetrainPart =
          (lo.find("clutch_") != std::string::npos || lo.find("synchro_") != std::string::npos);
      const bool isSteeringPart = (lo.find("steeringcolumn") != std::string::npos || lo.find("steeringwheel") != std::string::npos);
      if ((isEngineRoot || isDrivetrainPart || isSteeringPart) && !alreadyRigid.count(obj.get())) {
        RigidPartTrack rp;
        rp.obj = obj;
        rp.restPos.copy(obj->position);
        rp.restRot.set(obj->rotation.x, obj->rotation.y, obj->rotation.z);
        if (isSteeringPart) {
          // (the column is bolted to the bulkhead: where the cowl goes the wheel goes, all the way – at 0.58 of it the
          // wheel was left hanging in the air before a cabin that a 300 km/h crash had folded up behind it)
          rp.driverNode = JB_COWL_L;
          rp.zScale = 1.0;
          rp.pitchScale = 0.10;
          rp.triggerDisp = 0.03;
          rp.poleAvoid = false;
        } else {
          rp.driverNode = JB_F_ENG_C;
          rp.zScale = isEngineRoot ? 0.94 : 0.86;
          rp.pitchScale = isEngineRoot ? 0.20 : 0.14;
          rp.triggerDisp = 0.0;
          rp.poleAvoid = isEngineRoot;
        }
        rigidParts_.push_back(std::move(rp));
        alreadyRigid.insert(obj.get());
        return;  // do not traverse/soft-deform children of rigid mechanical subassembly!
      }
    }
    if (skipMeshForDeform(*obj)) return;
    if (obj->type == ObjectType::Mesh) {
      auto m = std::static_pointer_cast<Mesh>(obj);
      if (m && m->geometry && !already.count(m.get())) {
        // NEVER apply vertex crush to wheel/tire/rim/brake sub-meshes (including merged LOD2_Silhouette!)
        bool isWheelMat = isWheelOrBrakeMaterial(m->material.get());
        if (!isWheelMat) {
          for (const MaterialPtr& gm : m->materials) {
            if (isWheelOrBrakeMaterial(gm.get())) {
              isWheelMat = true;
              break;
            }
          }
        }
        if (isWheelMat) return;

        const AttrPtr pos = m->geometry->getAttribute("position");
        if (pos && pos->count() >= 4 && pos->count() <= 120000) {
          Matrix4 meshToRoot;
          meshToRoot.multiplyMatrices(invRoot, m->matrixWorld);
          GeometryPtr cloned = m->geometry->clone();

          // Check engine-core flag BEFORE subdividing so solid engine blocks stay untouched
          bool anyEngineCore = false;
          if (m->material) {
            anyEngineCore = isEngineCoreMaterial(m->material.get());
          } else if (!m->materials.empty()) {
            // Multi-material mesh only counts as rigid engine core if ALL its materials are engine core
            anyEngineCore = true;
            for (const MaterialPtr& gm : m->materials) {
              if (!isEngineCoreMaterial(gm.get())) {
                anyEngineCore = false;
                break;
              }
            }
          }
          if (!anyEngineCore) {
            subdivideCoarseCrumpleZone(*cloned, meshToRoot, zFront_, zRear_);
          }

          AttrPtr cpos = cloned->getAttribute("position");
          AttrPtr cnor = cloned->getAttribute("normal");
          AttrPtr ccol = cloned->getAttribute("color");
          if (cpos) cpos->setDynamic();
          if (cnor) cnor->setDynamic();
          m->geometry = cloned;

          MeshTrack tr;
          tr.mesh = m;
          tr.geom = cloned;
          tr.restPos = cpos->clone();
          if (cnor) tr.restNor = cnor->clone();
          if (ccol) {
            tr.hadOrigColor = true;
            tr.restCol = ccol->clone();
          }
          tr.rigidEngineCore = anyEngineCore;
          tr.skinScale = anyEngineCore ? 0.16 : 1.0;
          if (m->material) {
            tr.allowScuff = materialAllowsScuff(m->material.get());
          } else if (!m->materials.empty()) {
            tr.allowScuff = false;
            for (const MaterialPtr& gm : m->materials) {
              if (materialAllowsScuff(gm.get())) tr.allowScuff = true;
            }
          } else {
            tr.allowScuff = false;
          }
          tr.toRoot.copy(meshToRoot);
          tr.fromRoot = tr.toRoot.clone().invert();

          const size_t nv = cpos->count();
          tr.restRoot.resize(nv);
          for (size_t i = 0; i < nv; i++) {
            tr.restRoot[i].set(tr.restPos->getX(i), tr.restPos->getY(i), tr.restPos->getZ(i)).applyMatrix4(tr.toRoot);
          }

          // Detect panel affinity, hood hinge bounds & inner door/hood layers by walking ancestor names!
          const MeshAffinity aff = detectMeshAffinity(*m);
          tr.isHood = (aff == MeshAffinity::Hood);
          tr.isHoodInner = tr.isHood && hasAncestorName(*m, {"inner_reinforcement", "insulation_pad", "gasstrut", "hinge_arm"});
          tr.isDoorInner = hasAncestorName(*m, {"side_impact_beam", "window_carrier_plate", "window_runchannel",
                                                "inner_shell", "doorcard", "quarterglass_bar", "wiring_boot"});
          if (tr.isHood && nv > 0) {
            double zMinH = 1e9, zMaxH = -1e9;
            for (const Vector3& r : tr.restRoot) {
              zMinH = std::min(zMinH, r.z);
              zMaxH = std::max(zMaxH, r.z);
            }
            tr.hoodZNose = zMinH;
            tr.hoodZHinge = std::max(zMinH + 0.35, zMaxH);
          }
          if (hasAncestorName(*m, {"door_", "hood_", "trunk_", "bonnet_", "fender_"})) {
            tr.skinScale = 1.0;
            tr.rigidEngineCore = false;
          }
          classifyBumperIslands(*cloned, tr.restRoot, zFront_, zRear_, yMin_, tr.skinScale, aff,
                                tr.islandTag, tr.hasFrontBumperIsland, tr.hasRearBumperIsland);

          // Precompute smooth K=4 inverse-distance JBeam skinning weights per vertex (done once on capture!)
          tr.binds.resize(nv);
          for (size_t i = 0; i < nv; i++) {
            const Vector3& r = tr.restRoot[i];
            const uint8_t tag = tr.islandTag[i];

            std::array<double, 4> bestD = {1e18, 1e18, 1e18, 1e18};
            std::array<uint8_t, 4> bestN = {0, 0, 0, 0};

            for (int n = 0; n < JB_NODE_COUNT; n++) {
              const JBeamNode& jn = jNodes[static_cast<size_t>(n)];
              const double dx = r.x - jn.restPos.x;
              const double dy = r.y - jn.restPos.y;
              const double dz = r.z - jn.restPos.z;
              double dSq = dx * dx + dy * dy + dz * dz;

              // Structural zone affinity ensures crisp hood V-tent, roof crush & bumper wrap!
              if (aff == MeshAffinity::Hood) {
                if (jn.zone == JBeamZone::Hood) dSq *= 0.28;
                else if (n == JB_F_CORE_L || n == JB_F_CORE_C || n == JB_F_CORE_R ||
                         n == JB_COWL_L || n == JB_COWL_C || n == JB_COWL_R ||
                         n == JB_F_STRUT_L || n == JB_F_STRUT_R) dSq *= 0.55;
                else if (jn.zone == JBeamZone::FrontBumper || n == JB_F_RAIL_L || n == JB_F_RAIL_R || n == JB_F_ENG_C) {
                  dSq *= 4.5;
                }
              } else if (aff == MeshAffinity::Roof) {
                if (jn.zone == JBeamZone::Roof) dSq *= 0.25;
                else dSq *= 3.0;
              } else if (aff == MeshAffinity::Trunk) {
                if (n == JB_TRUNK_L || n == JB_TRUNK_C || n == JB_TRUNK_R || n == JB_R_DECK_C) dSq *= 0.35;
                else if (jn.zone == JBeamZone::RearBumper) dSq *= 2.5;
              } else if (tag == 1) {
                if (jn.zone == JBeamZone::FrontBumper) dSq *= 0.32;
                else if (n == JB_F_CORE_L || n == JB_F_CORE_C || n == JB_F_CORE_R) dSq *= 0.72;
                else dSq *= 2.8;
              } else if (tag == 2) {
                if (jn.zone == JBeamZone::RearBumper) dSq *= 0.32;
                else if (n == JB_TRUNK_L || n == JB_TRUNK_C || n == JB_TRUNK_R) dSq *= 0.75;
                else dSq *= 2.8;
              }

              // Insert into sorted top-4 nearest list
              if (dSq < bestD[3]) {
                int slot = 3;
                while (slot > 0 && dSq < bestD[static_cast<size_t>(slot - 1)]) {
                  bestD[static_cast<size_t>(slot)] = bestD[static_cast<size_t>(slot - 1)];
                  bestN[static_cast<size_t>(slot)] = bestN[static_cast<size_t>(slot - 1)];
                  slot--;
                }
                bestD[static_cast<size_t>(slot)] = dSq;
                bestN[static_cast<size_t>(slot)] = static_cast<uint8_t>(n);
              }
            }

            // Smooth Shepard/Gaussian inverse-distance weights (sigma^2 = 0.068 m^2 -> zero blocky artifacts!)
            double wSum = 0.0;
            std::array<double, 4> ws{};
            for (int k = 0; k < 4; k++) {
              ws[static_cast<size_t>(k)] = 1.0 / std::pow(bestD[static_cast<size_t>(k)] + 0.068, 1.5);
              wSum += ws[static_cast<size_t>(k)];
            }
            const double invSum = (wSum > 1e-12) ? (1.0 / wSum) : 0.25;
            SkinBind sb;
            sb.node = bestN;
            for (int k = 0; k < 4; k++) {
              sb.w[static_cast<size_t>(k)] = static_cast<float>(ws[static_cast<size_t>(k)] * invSum);
            }
            tr.binds[i] = sb;
          }

          tracks_.push_back(std::move(tr));
          already.insert(m.get());
        }
      }
    }
    for (const ObjectPtr& ch : obj->children) walk(ch);
  };
  walk(startNode);
  // What the tuning kit hung on the car beside its model (arch flares, splitter, diffuser, exhaust, a badge on the
  // grille) is bodywork like the rest: it is crushed with the panel it sits on instead of floating where that was.
  // (Its wheels and steering wheel are kept out by their names, as the model's own.)
  if (startNode != root) {
    for (const ObjectPtr& ch : root->children) {
      if (ch && ch->name.rfind("tuning:", 0) == 0) walk(ch);
    }
  }
}

/*
 * Core JBeam-to-Vertex Skinning & Crease Shading Kernel
 * -----------------------------------------------------
 * Snapshots all 44 JBeam node displacements/strains once per step, then skins
 * each captured mesh from factory `restRoot` back into mesh-local coordinates:
 *  1. Detached front/rear bumper islands collapse to a hidden core point inside
 *     the chassis so the underlying BufferGeometry stays intact for KeyT repair.
 *  2. 4-node Shepard `SkinBind` weights blend cage motion; `rigidEngineCore`
 *     meshes override with near-rigid `JB_F_ENG_C`/`JB_F_CORE_C` translation so
 *     solid drivetrains remain crisp behind crumpled sheet metal.
 *  3. High-strain outer panels (`st > 0.24`, `baseMag > 0.09 m`) add C1 buckle
 *     ripples; `isHood` vertices apply a cowl-pinned (`smooth01`) V-tent arch
 *     from `hoodTentLift` clamped ahead of the windshield; `isDoorInner` (-14 mm X)
 *     and `isHoodInner` (-10 mm Y) recess inward to prevent poke-through.
 *  4. After pole wrap and dangling-bumper pivot rotation, vertices clamp scale,
 *     NaN, and cabin/ground/roof bounds, lazily apply bare-steel vertex scuff
 *     (`cumDisp > 35 mm`), and blend crumpled normals over `restNor` in [4, 28] mm.
 */
void VehicleDamageRig::updateDeformedMeshes(bool forceUpdate) {
  const bool frontBumperDangling = panels_[static_cast<size_t>(PanelSlot::FrontBumper)].stage == PanelStage::Dangling;
  const bool frontBumperDetached = panels_[static_cast<size_t>(PanelSlot::FrontBumper)].stage == PanelStage::Detached;
  const bool rearBumperDangling = panels_[static_cast<size_t>(PanelSlot::RearBumper)].stage == PanelStage::Dangling;
  const bool rearBumperDetached = panels_[static_cast<size_t>(PanelSlot::RearBumper)].stage == PanelStage::Detached;

  if (!forceUpdate && !jbeam_.dirty() && !frontBumperDangling && !rearBumperDangling) return;

  // Gather current node displacements & strains once for the entire vehicle
  std::array<Vector3, JB_NODE_COUNT> nodeDisp{};
  std::array<double, JB_NODE_COUNT> nodeStrain{};
  const auto& jNodes = jbeam_.nodes();
  double maxJDisp = 0.0;
  for (int n = 0; n < JB_NODE_COUNT; n++) {
    const size_t idx = static_cast<size_t>(n);
    nodeDisp[idx].set(jNodes[idx].pos.x - jNodes[idx].restPos.x,
                      jNodes[idx].pos.y - jNodes[idx].restPos.y,
                      jNodes[idx].pos.z - jNodes[idx].restPos.z);
    nodeStrain[idx] = jNodes[idx].strain;
    maxJDisp = std::max(maxJDisp, nodeDisp[idx].length());
  }

  // Precompute dangling front/rear bumper hinge rotation matrices (around the surviving mount corner!)
  const PanelState& fbPanel = panels_[static_cast<size_t>(PanelSlot::FrontBumper)];
  const PanelState& rbPanel = panels_[static_cast<size_t>(PanelSlot::RearBumper)];
  const double hw = width_ * 0.5;
  const Vector3 fbPivot(-fbPanel.tornSide * hw * 0.82, yMin_ + 0.34, zFront_ + 0.56);
  Quaternion fbQuat;
  if (frontBumperDangling) {
    // Drop the torn corner downward onto the asphalt & swing slightly forward/outward around the surviving mount!
    Quaternion qRoll, qYaw, qPitch;
    qRoll.setFromAxisAngle(Vector3(0, 0, 1), -fbPanel.tornSide * fbPanel.angle);
    qYaw.setFromAxisAngle(Vector3(0, 1, 0), fbPanel.tornSide * fbPanel.angle * 0.42);
    qPitch.setFromAxisAngle(Vector3(1, 0, 0), fbPanel.angle * 0.28);
    fbQuat.copy(qYaw).multiply(qRoll).multiply(qPitch);
  }
  const Vector3 rbPivot(-rbPanel.tornSide * hw * 0.82, yMin_ + 0.36, zRear_ - 0.54);
  Quaternion rbQuat;
  if (rearBumperDangling) {
    Quaternion qRoll, qYaw, qPitch;
    qRoll.setFromAxisAngle(Vector3(0, 0, 1), -rbPanel.tornSide * rbPanel.angle);
    qYaw.setFromAxisAngle(Vector3(0, 1, 0), -rbPanel.tornSide * rbPanel.angle * 0.38);
    qPitch.setFromAxisAngle(Vector3(1, 0, 0), -rbPanel.angle * 0.25);
    rbQuat.copy(qYaw).multiply(qRoll).multiply(qPitch);
  }

  const JBeamChassis::PoleEnvelope& pole = jbeam_.poleEnvelope();
  const double zMid = 0.5 * (zFront_ + zRear_);
  const double maxAllowedDisp = std::max(1.25, length_ * 0.60);
  const double poleReach = zFront_ + std::max(length_ * 0.40, pole.depth + 0.68);
  const double hoodTentLift = jbeam_.cascade().hoodTentLift;
  auto smooth01 = [](double e0, double e1, double x) {
    const double t = clamp01((x - e0) / std::max(1e-6, e1 - e0));
    return t * t * (3.0 - 2.0 * t);
  };

  double sumDisp = 0.0;
  double maxVertDisp = 0.0;
  Vector3 pt, localPt;

  for (MeshTrack& tr : tracks_) {
    auto m = tr.mesh.lock();
    if (!m || !tr.geom) continue;
    AttrPtr pos = tr.geom->getAttribute("position");
    if (!pos || !tr.restPos || pos->length() != tr.restPos->length()) continue;
    const size_t n = pos->count();
    if (tr.binds.size() != n || tr.restRoot.size() != n) continue;

    // Skip meshes unaffected when only a dangling bumper moved and JBeam itself is settled
    const bool needsBumperUpdate = (tr.hasFrontBumperIsland && (frontBumperDangling || frontBumperDetached)) ||
                                   (tr.hasRearBumperIsland && (rearBumperDangling || rearBumperDetached));
    if (!forceUpdate && !jbeam_.dirty() && !needsBumperUpdate) continue;

    bool touched = false;
    bool colorTouched = false;
    std::vector<float> vertDisp(n, 0.0f);

    for (size_t i = 0; i < n; i++) {
      const uint8_t tag = tr.islandTag[i];
      if ((tag == 1 && frontBumperDetached) || (tag == 2 && rearBumperDetached)) {
        // Collapse detached bumper island cleanly to hidden point inside chassis (100% restored on KeyT repair!)
        localPt.set(0.0, yMin_ + 0.30, zMid).applyMatrix4(tr.fromRoot);
        pos->setXYZ(i, localPt.x, localPt.y, localPt.z);
        touched = true;
        continue;
      }

      const Vector3& rest = tr.restRoot[i];
      const SkinBind& sb = tr.binds[i];

      double dx = 0.0, dy = 0.0, dz = 0.0, st = 0.0;
      for (int k = 0; k < 4; k++) {
        const double wk = static_cast<double>(sb.w[static_cast<size_t>(k)]);
        const size_t ni = sb.node[static_cast<size_t>(k)];
        dx += wk * nodeDisp[ni].x;
        dy += wk * nodeDisp[ni].y;
        dz += wk * nodeDisp[ni].z;
        st += wk * nodeStrain[ni];
      }
      if (tr.rigidEngineCore && rest.z < zFront_ + length_ * 0.48) {
        // Solid front engine/drivetrain/reservoirs translate rigidly with JB_F_ENG_C so they remain sharp and
        // never poke out ahead of the crushed fenders, concrete wall, or penetrating steel pole!
        const Vector3& dEng = nodeDisp[JB_F_ENG_C];
        const Vector3& dCore = nodeDisp[JB_F_CORE_C];
        const double zPush = std::max(dEng.z * 0.96, dCore.z * 0.62);
        dx = dEng.x * 0.80 + dx * 0.14;
        dy = dEng.y * 0.65 + dy * 0.14;
        dz = zPush + dz * 0.14;
      } else if (tr.rigidEngineCore) {
        // Rear mechanical parts (fuel tank, exhaust tailpipe) track rear cage cleanly
        dx *= 0.90;
        dy *= 0.90;
        dz *= 0.90;
      } else {
        dx *= tr.skinScale;
        dy *= tr.skinScale;
        dz *= tr.skinScale;
      }

      // Position-continuous C1 sheet-metal ripple ONLY on heavily plastically buckled outer panels
      // (zero high-frequency noise on doors, seams, or low-strain surfaces -> eliminates door sliver spikes!)
      const double baseMag = std::sqrt(dx * dx + dy * dy + dz * dz);
      if (st > 0.24 && baseMag > 0.09 && tr.skinScale > 0.85 && !tr.isDoorInner && !tr.isHoodInner) {
        const double sAmp = std::min(1.0, (st - 0.24) * 1.35) * std::min(1.0, (baseMag - 0.09) * 3.5) * 0.0075;
        const double wave1 = std::sin(rest.x * 7.5 + rest.z * 6.5) * std::cos(rest.z * 8.2 - rest.y * 5.4);
        const double wave2 = std::cos(rest.x * 9.0 - rest.y * 6.0) * std::sin(rest.z * 8.5);
        dx += wave1 * sAmp * 0.65;
        dy += (wave1 * 0.65 + wave2 * 0.35) * sAmp;
        dz += wave2 * sAmp * 0.65;
      }

      // Hinge-pinned curved hood transverse V-tent buckling: rear edge stays anchored on cowl hinges,
      // center folds smoothly upward around ~44% from nose, and NEVER stabs into the windshield!
      if (tr.isHood) {
        const double spanH = std::max(0.35, tr.hoodZHinge - tr.hoodZNose);
        const double u = clamp01((tr.hoodZHinge - rest.z) / spanH);  // 0 at rear cowl hinge, 1 at front lip
        const double hingeMask = smooth01(0.0, 0.24, u);
        dx *= hingeMask;
        dz *= hingeMask;
        const double latEnv = 0.32 + 0.68 * std::exp(-std::pow(rest.x / std::max(0.35, hw * 0.78), 2.0));
        const double foldArch = std::sin(PI * std::pow(u, 0.86)) * latEnv;
        dy = dy * hingeMask * 0.42 + hoodTentLift * foldArch * 0.92;
      }

      // Clamp cage displacement magnitude cleanly so no vertex ever explodes
      const double dMagSq = dx * dx + dy * dy + dz * dz;
      if (dMagSq > maxAllowedDisp * maxAllowedDisp) {
        const double s = maxAllowedDisp / std::sqrt(dMagSq);
        dx *= s;
        dy *= s;
        dz *= s;
      }

      pt.set(rest.x + dx, rest.y + dy, rest.z + dz);

      // Keep internal door beams/channels & hood inner liners cleanly recessed behind outer sheet metal
      if (tr.isDoorInner && baseMag > 0.008) {
        const double sgnX = (rest.x < 0.0) ? -1.0 : 1.0;
        pt.x -= sgnX * 0.014;
      } else if (tr.isHoodInner && (baseMag > 0.008 || hoodTentLift > 0.01)) {
        pt.y -= 0.010;
      }

      /*
       * Rigid-Pole 3-Stage Geometric U/V Wrap & Non-Penetration Kernel
       * --------------------------------------------------------------
       * A narrow rigid pole (254 mm diameter) is finer than the JBeam front node
       * spacing; paired with `subdivideCoarseCrumpleZone` (<=0.16 m edges), this
       * post-skinning pass prevents front fascia spans from bridging across or
       * ghosting through the pole shaft across `rest.z < poleReach`:
       *  - Rigid engine cores clamp strictly behind `pole.z + rWrap + 0.04` so
       *    blocks never clip the shaft while preserving undeformed silhouettes.
       *  - Stage 1 (Gaussian U/V nose wrap + flank pull): pulls nose/grille/hood
       *    vertices toward `zFront + (pole.depth + 0.038) * exp(-(px/wCore)^2)`
       *    weighted by `zMask`, while drawing fender cheeks (`absPx > 1.05*rWrap`)
       *    inward around the pole without violating `rWrap + 0.055` clearance.
       *  - Stage 2 (hard 2D cylinder + shoulder clamp): projects any vertex inside
       *    `rWrap = pole.radius + 0.032` onto the rear cylinder arc and feathers
       *    the shoulder out to `1.22 * rWrap`, guaranteeing zero pole ghosting.
       */
      // HARD GEOMETRIC RIGID-POLE NON-PENETRATION & WIDE CONTINUOUS U/V WRAP:
      // Guarantees the front bumper, grille, chrome strip & hood fold cleanly around the FRONT face of the pole
      // with ZERO pole ghosting, ZERO unbroken bumper sitting in front of the pole, and smooth fender wrap!
      if (pole.active && pole.depth > 0.04 && rest.z < poleReach) {
        const double rWrap = pole.radius + 0.032;
        const double zPoleC = pole.z;
        const double zMask = smooth01(poleReach, zFront_ + std::max(0.28, pole.depth * 0.50), rest.z);
        if (tr.rigidEngineCore) {
          const double minEngZ = zPoleC + rWrap + 0.04;
          if (pt.z < minEngZ) pt.z = minEngZ;
        } else {
          const double px = pt.x - pole.x;
          const double absPx = std::abs(px);
          // 1. Wide continuous U/V front-face wrap across bumper, grille, headlights & fenders
          const double wCore = std::max(0.46, hw * 0.58);
          const double gauss = std::exp(-(px / wCore) * (px / wCore));
          const double zWrapTarget = zFront_ + (pole.depth + 0.038) * gauss;
          if (pt.z < zWrapTarget) {
            const double blend = std::clamp(0.45 + 0.55 * zMask, 0.0, 1.0);
            pt.z += (zWrapTarget - pt.z) * blend;
          }
          // Smooth inward flank pull so left/right fender corners hug around the pole
          if (absPx > rWrap * 1.05) {
            const double cheekT = smooth01(rWrap * 1.05, hw * 0.96, absPx);
            const double inShift = std::min(hw * 0.28, pole.depth * 0.22) * zMask * cheekT;
            const double sgn = (px >= 0.0) ? 1.0 : -1.0;
            double newX = pt.x - sgn * inShift;
            if (sgn > 0.0) newX = std::max(pole.x + rWrap + 0.055, newX);
            else newX = std::min(pole.x - rWrap - 0.055, newX);
            pt.x = newX;
          }
          // 2. Hard 2D pole-cylinder non-penetration clamp (no vertex may enter or cross in front of the pole!)
          const double dxP = pt.x - pole.x;
          const double absDxP = std::abs(dxP);
          if (absDxP < rWrap) {
            const double zCyl = zPoleC + std::sqrt(std::max(0.0, rWrap * rWrap - dxP * dxP));
            if (pt.z < zCyl) pt.z = zCyl;
          } else if (absDxP < rWrap * 1.22) {
            const double rExt = rWrap * 1.22;
            const double zArc = zPoleC + std::sqrt(std::max(0.0, rExt * rExt - dxP * dxP)) * 0.72;
            if (pt.z < zArc) pt.z = zArc;
          }
        }
      }

      // Hard windshield non-stabbing clamp for hood vertices (stays strictly ahead of cowl plane!)
      if (tr.isHood) {
        pt.z = std::min(pt.z, tr.hoodZHinge - 0.025);
      }

      // Apply hinged dangling rotation cleanly to disconnected front/rear bumper islands
      if (tag == 1 && frontBumperDangling) {
        pt.sub(fbPivot).applyQuaternion(fbQuat).add(fbPivot);
        pt.y -= std::min(0.14, fbPanel.angle * 0.22);
      } else if (tag == 2 && rearBumperDangling) {
        pt.sub(rbPivot).applyQuaternion(rbQuat).add(rbPivot);
        pt.y -= std::min(0.14, rbPanel.angle * 0.22);
      }

      // Ground clearance, roof envelope & finite guard (strictly no NaN or exploding vertices even at 300 km/h!)
      if (!std::isfinite(pt.x) || !std::isfinite(pt.y) || !std::isfinite(pt.z)) {
        pt.copy(rest);
      }
      pt.x = std::clamp(pt.x, -hw * 1.28, hw * 1.28);
      pt.y = std::clamp(pt.y, 0.055, yMin_ + height_ + 0.72);
      pt.z = std::clamp(pt.z, zFront_ - 0.24, zRear_ + 0.24);

      const double cumDisp = pt.distanceTo(rest);
      vertDisp[i] = static_cast<float>(cumDisp);
      if (cumDisp > 1e-4) {
        sumDisp += cumDisp;
        maxVertDisp = std::max(maxVertDisp, cumDisp);
        touched = true;
      }

      localPt.copy(pt).applyMatrix4(tr.fromRoot);
      pos->setXYZ(i, localPt.x, localPt.y, localPt.z);

      // Paint-scrape and brushed bare-steel vertex shading on plastically crumpled folds
      if (cumDisp > 0.035 && tr.allowScuff) {
        if (!tr.scuffReady) {
          AttrPtr colAttr = tr.geom->getAttribute("color");
          if (!colAttr || colAttr->count() != n) {
            std::vector<float> white(n * 3, 1.0f);
            colAttr = attr(std::move(white), 3);
            colAttr->setDynamic();
            tr.geom->setAttribute("color", colAttr);
          } else {
            colAttr->setDynamic();
          }
          if (m->material) {
            tr.origMat = m->material;
            m->material = cloneMatForScuff(m->material);
          } else if (!m->materials.empty()) {
            tr.origMats = m->materials;
            for (MaterialPtr& gm : m->materials) {
              if (materialAllowsScuff(gm.get())) gm = cloneMatForScuff(gm);
            }
          }
          tr.scuffReady = true;
        }
        if (AttrPtr col = tr.geom->getAttribute("color"); col && i < col->count()) {
          const double s = clamp01((cumDisp - 0.035) / 0.25);
          const double deepCrease = clamp01((cumDisp - 0.35) / 0.95);
          const double scratch = 0.5 + 0.5 * std::sin(rest.x * 47.0 + rest.z * 39.0 + rest.y * 61.0);
          const double baseR = tr.hadOrigColor && tr.restCol ? tr.restCol->getX(i) : 1.0;
          const double baseG = tr.hadOrigColor && tr.restCol ? tr.restCol->getY(i) : 1.0;
          const double baseB = tr.hadOrigColor && tr.restCol ? tr.restCol->getZ(i) : 1.0;
          const double creaseMul = 1.0 - s * (0.36 - 0.18 * scratch) - deepCrease * (0.18 - 0.08 * scratch);
          const double bareR = 0.40 + 0.26 * scratch;
          const double bareG = 0.42 + 0.26 * scratch;
          const double bareB = 0.46 + 0.28 * scratch;
          const double blendBare = clamp01(s * (0.30 + 0.34 * scratch) + deepCrease * 0.24);
          const double nr = std::clamp(baseR * creaseMul * (1.0 - blendBare) + bareR * blendBare, 0.22, 1.0);
          const double ng = std::clamp(baseG * creaseMul * (1.0 - blendBare) + bareG * blendBare, 0.23, 1.0);
          const double nb = std::clamp(baseB * creaseMul * (1.0 - blendBare) + bareB * blendBare, 0.25, 1.0);
          col->setXYZ(i, nr, ng, nb);
          colorTouched = true;
        }
      }
    }

    if (touched || forceUpdate) {
      pos->needsUpdate();
      // Recompute geometric crumpled normals and smoothly blend with pristine factory normals on untouched panels!
      tr.geom->computeVertexNormals();
      if (AttrPtr nor = tr.geom->getAttribute("normal"); nor && tr.restNor && nor->count() == n && tr.restNor->count() == n) {
        for (size_t i = 0; i < n; i++) {
          const double d = static_cast<double>(vertDisp[i]);
          if (d < 0.028) {
            const double alpha = clamp01((d - 0.004) / 0.024);
            const double nx = tr.restNor->getX(i) * (1.0 - alpha) + nor->getX(i) * alpha;
            const double ny = tr.restNor->getY(i) * (1.0 - alpha) + nor->getY(i) * alpha;
            const double nz = tr.restNor->getZ(i) * (1.0 - alpha) + nor->getZ(i) * alpha;
            const double nl = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (nl > 1e-5) nor->setXYZ(i, nx / nl, ny / nl, nz / nl);
          }
        }
        nor->needsUpdate();
      }
      tr.geom->computeBoundingSphere();
      if (colorTouched) {
        if (auto col = tr.geom->getAttribute("color")) col->needsUpdate();
      }
    }
  }

  if (maxJDisp > 1e-5 || forceUpdate) {
    totalDisp_ = sumDisp;
    maxDisp_ = maxVertDisp;
  }
  jbeam_.clearDirty();
}

void VehicleDamageRig::onImpact(const LocalImpact& imp, const VehicleHealth& health, const Vector3& carWorldPos,
                                const Quaternion& carWorldQuat, const Vector3& carVel, int paintHex) {
  auto root = targetRoot_.lock();
  if (!root || imp.speed < 2.0) return;

  syncTargetRig();
  captureDeformableMeshes();

  lastPaintHex_ = paintHex;
  lastImpactSpeed_ = std::max(lastImpactSpeed_, imp.speed);
  if (impactHistory_.size() < 64) impactHistory_.push_back(imp);

  // Inject progressive 120-200 ms elastic-plastic crumple wave (ZERO instantaneous 1-frame snap!)
  jbeam_.injectImpact(imp);

  Vector3 dir(imp.nx, imp.ny, imp.nz);
  if (dir.lengthSq() < 1e-6) dir.set(0, 0, imp.lz < 0 ? 1 : -1);
  dir.normalize();
  if (imp.roof) dir.set(0, -1, 0);

  Vector3 worldPt(imp.lx, imp.ly, imp.lz);
  worldPt.applyQuaternion(carWorldQuat).add(carWorldPos);
  Vector3 worldDir = dir.clone().applyQuaternion(carWorldQuat);

  // Deploy driver steering-wheel SRS airbag on heavy frontal / offset / pole impacts (> 35 km/h = 9.72 m/s)!
  const bool frontalHit = !imp.roof && (imp.lz < -length_ * 0.12 || imp.geometry == ImpactGeometry::FlatWall ||
                                        imp.geometry == ImpactGeometry::OffsetBarrier || imp.geometry == ImpactGeometry::RigidPole);
  if (!airbagDeployed_ && ((frontalHit && imp.speed > 9.72) || health.airbagDeployed)) {
    airbagDeployed_ = true;
    airbagInflate_ = 0.18;
    airbagAge_ = 0.0;
    if (airbagGroup_) {
      airbagGroup_->visible = true;
      airbagGroup_->scale.set(0.18, 0.18, 0.18);
    }
    // Brief white pyrotechnic talc/gas wisp right at the steering wheel on airbag pop
    Vector3 bagW = airbagRestPos_.clone().applyQuaternion(carWorldQuat).add(carWorldPos);
    TexturePtr cloudTex = smokeCloudTexture();
    for (int k = 0; k < 4 && particles_.size() < 260; k++) {
      MaterialPtr mat = spriteMaterial({.color = Color(0xf4f4f0), .map = cloudTex, .transparent = true, .opacity = 0.42, .depthWrite = false});
      auto sp = make<Sprite>(mat);
      sp->position.set(bagW.x + randSym(rng_) * 0.14, bagW.y + 0.06 + rand01(rng_) * 0.10, bagW.z + randSym(rng_) * 0.10);
      sp->scale.set(0.22, 0.22, 1.0);
      sp->renderOrder = 6;
      Particle p;
      p.obj = sp;
      p.mat = mat;
      p.kind = ParticleKind::Smoke;
      p.vel.set(randSym(rng_) * 0.35, 0.38 + rand01(rng_) * 0.30, randSym(rng_) * 0.35);
      p.life = 1.1 + rand01(rng_) * 0.6;
      p.maxLife = p.life;
      p.baseScale = 0.22;
      p.grow = 1.8;
      p.baseOpacity = 0.36;
      p.spin = randSym(rng_) * 0.45;
      p.gravity = false;
      worldGroup->add(sp);
      particles_.push_back(std::move(p));
    }
  }

  // Immediate metallic collision sparks & glass fracture bursts at contact point (intensified at hyper-velocity!)
  const bool hyperImpact = (imp.speed >= 34.0);
  if (imp.speed > 4.2) {
    const int sparkCnt = hyperImpact ? std::min(68, 34 + static_cast<int>((imp.speed - 30.0) * 0.85))
                                     : std::min(34, 10 + static_cast<int>(imp.speed * 1.1));
    spawnSparks(worldPt, worldDir, sparkCnt);
  }
  if (health.windscreenCrack > 0.22 && imp.speed > 6.0) {
    Vector3 winPt(0, yMin_ + height_ * 0.74, zFront_ + length_ * 0.34);
    winPt.applyQuaternion(carWorldQuat).add(carWorldPos);
    spawnGlassShards(winPt, carVel, hyperImpact ? 32 : 14);
    if (hyperImpact) {
      // Shatter left & right side windows outward during catastrophic firewall/A-pillar collapse
      for (const double sx : {-1.0, 1.0}) {
        Vector3 sideWin(sx * width_ * 0.48, yMin_ + height_ * 0.72, zFront_ + length_ * 0.46);
        sideWin.applyQuaternion(carWorldQuat).add(carWorldPos);
        spawnGlassShards(sideWin, carVel, 12);
      }
      spawnFluidSplash(worldPt, 0x1e8858, 14);
    }
  }
}

void VehicleDamageRig::updatePanelLifecycle(const VehicleHealth& health, const Vector3& carPos,
                                            const Quaternion& carQuat, const Vector3& carVel, double dt,
                                            const std::function<double(double, double)>& heightAt) {
  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();
  const double hw = width_ * 0.5;
  const double carSpeed = carVel.length();
  const double impSpd = std::max(lastImpactSpeed_, 8.0);

  // Compute live structural damage for all 10 panels directly from JBeam node displacements!
  const double dFL = jbeam_.nodeDisplacement(JB_F_BUMP_L).length();
  const double dFCL = jbeam_.nodeDisplacement(JB_F_BUMP_CL).length();
  const double dFC = jbeam_.nodeDisplacement(JB_F_BUMP_C).length();
  const double dFCR = jbeam_.nodeDisplacement(JB_F_BUMP_CR).length();
  const double dFR = jbeam_.nodeDisplacement(JB_F_BUMP_R).length();
  const double dCoreL = jbeam_.nodeDisplacement(JB_F_CORE_L).length();
  const double dCoreC = jbeam_.nodeDisplacement(JB_F_CORE_C).length();
  const double dCoreR = jbeam_.nodeDisplacement(JB_F_CORE_R).length();
  const double dHood = jbeam_.nodeDisplacement(JB_HOOD_MID).length();
  const double dCowlL = jbeam_.nodeDisplacement(JB_COWL_L).length();
  const double dCowlR = jbeam_.nodeDisplacement(JB_COWL_R).length();
  const double dBeltL = jbeam_.nodeDisplacement(JB_MID_BELT_L).length();
  const double dBeltR = jbeam_.nodeDisplacement(JB_MID_BELT_R).length();
  const double dStrutL = jbeam_.nodeDisplacement(JB_F_STRUT_L).length();
  const double dStrutR = jbeam_.nodeDisplacement(JB_F_STRUT_R).length();
  const double dRStrutL = jbeam_.nodeDisplacement(JB_R_STRUT_L).length();
  const double dRStrutR = jbeam_.nodeDisplacement(JB_R_STRUT_R).length();
  const double dRBumpL = jbeam_.nodeDisplacement(JB_R_BUMP_L).length();
  const double dRBumpC = jbeam_.nodeDisplacement(JB_R_BUMP_C).length();
  const double dRBumpR = jbeam_.nodeDisplacement(JB_R_BUMP_R).length();
  const double dTrunkL = jbeam_.nodeDisplacement(JB_TRUNK_L).length();
  const double dTrunkC = jbeam_.nodeDisplacement(JB_TRUNK_C).length();
  const double dTrunkR = jbeam_.nodeDisplacement(JB_TRUNK_R).length();

  const double fBumpMax = std::max({dFL, dFCL, dFC, dFCR, dFR});
  const double fBumpAvg = (dFL + dFCL + dFC + dFCR + dFR) * 0.2;
  const double rBumpMax = std::max({dRBumpL, dRBumpC, dRBumpR});
  const double hoodTent = jbeam_.cascade().hoodTentLift;

  const double hyperLvl = jbeam_.peakHyperLevel();
  const Vector3 dCowlLV = jbeam_.nodeDisplacement(JB_COWL_L);
  const Vector3 dCowlRV = jbeam_.nodeDisplacement(JB_COWL_R);
  const Vector3 dBeltLV = jbeam_.nodeDisplacement(JB_MID_BELT_L);
  const Vector3 dBeltRV = jbeam_.nodeDisplacement(JB_MID_BELT_R);
  const double doorLatTearL = std::max(0.0, std::abs(dBeltLV.x) - 0.08) * 1.95 +
                              std::max(0.0, std::abs(dCowlLV.x) - 0.12) * 1.65;
  const double doorLatTearR = std::max(0.0, std::abs(dBeltRV.x) - 0.08) * 1.95 +
                              std::max(0.0, std::abs(dCowlRV.x) - 0.12) * 1.65;

  std::array<double, 10> dmg{};
  dmg[static_cast<size_t>(PanelSlot::Hood)] =
      clamp01(dCoreC * 0.78 + std::max(dCoreL, dCoreR) * 0.56 + dHood * 0.62 + hoodTent * 0.85 + fBumpMax * 0.20);
  dmg[static_cast<size_t>(PanelSlot::Trunk)] =
      clamp01(dTrunkC * 1.35 + std::max(dTrunkL, dTrunkR) * 0.80 + dRBumpC * 0.75);
  // Frontal cowl intrusion springs & jams front doors ajar (Dangling), while lateral T-bone/offset shear rips them off!
  dmg[static_cast<size_t>(PanelSlot::DoorFL)] =
      clamp01(std::min(0.70, std::max(0.0, dCowlLV.z) * 0.72 + dStrutL * 0.14) + doorLatTearL);
  dmg[static_cast<size_t>(PanelSlot::DoorFR)] =
      clamp01(std::min(0.70, std::max(0.0, dCowlRV.z) * 0.72 + dStrutR * 0.14) + doorLatTearR);
  dmg[static_cast<size_t>(PanelSlot::DoorRL)] =
      clamp01(std::abs(dBeltLV.x) * 1.45 + std::abs(jbeam_.nodeDisplacement(JB_R_STRUT_L).x) * 1.35 + dRStrutL * 0.35);
  dmg[static_cast<size_t>(PanelSlot::DoorRR)] =
      clamp01(std::abs(dBeltRV.x) * 1.45 + std::abs(jbeam_.nodeDisplacement(JB_R_STRUT_R).x) * 1.35 + dRStrutR * 0.35);
  dmg[static_cast<size_t>(PanelSlot::FrontBumper)] = clamp01(fBumpMax * 1.25 + fBumpAvg * 0.75);
  dmg[static_cast<size_t>(PanelSlot::RearBumper)] = clamp01(rBumpMax * 1.45);
  dmg[static_cast<size_t>(PanelSlot::MirrorL)] = clamp01(dCowlL * 1.55 + dBeltL * 1.30 + dStrutL * 0.85);
  dmg[static_cast<size_t>(PanelSlot::MirrorR)] = clamp01(dCowlR * 1.55 + dBeltR * 1.30 + dStrutR * 0.85);

  // Small scatter of chrome/grille trim pieces when front/rear crush crosses moderate threshold (more at hyper-velocity!)
  if (!frontTrimSpawned_ && dmg[static_cast<size_t>(PanelSlot::FrontBumper)] > 0.34) {
    frontTrimSpawned_ = true;
    const int nTrim = (hyperLvl > 0.20) ? 8 : 4;
    spawnTrimFragments("frontTrim", Vector3(0, yMin_ + 0.42, zFront_ - 0.04), lastPaintHex_, nTrim, carPos, carQuat, carVel, impSpd);
  }
  if (!rearTrimSpawned_ && dmg[static_cast<size_t>(PanelSlot::RearBumper)] > 0.36) {
    rearTrimSpawned_ = true;
    const int nTrim = (hyperLvl > 0.20) ? 6 : 3;
    spawnTrimFragments("rearTrim", Vector3(0, yMin_ + 0.44, zRear_ + 0.04), lastPaintHex_, nTrim, carPos, carQuat, carVel, impSpd);
  }

  // Helper to advance a single panel strictly through Intact -> Deformed -> Dangling -> Detached
  auto advancePanel = [&](PanelSlot slot, double deformTh, double dangleTh, double detachTh,
                          double baseOpenAngle, double kickVel) -> bool {
    PanelState& ps = panels_[static_cast<size_t>(slot)];
    ps.damage = std::max(ps.damage, dmg[static_cast<size_t>(slot)]);
    bool justDetached = false;

    if (ps.stage == PanelStage::Intact && ps.damage >= deformTh) {
      ps.stage = PanelStage::Deformed;
    }
    if (ps.stage == PanelStage::Deformed && ps.damage >= dangleTh) {
      ps.stage = PanelStage::Dangling;
      ps.targetAngle = baseOpenAngle;
      ps.angVel += kickVel;
    }
    // Only allow transition to Detached AFTER having entered Dangling (and when damage exceeds detachTh)
    if (ps.stage == PanelStage::Dangling && ps.damage >= detachTh) {
      ps.stage = PanelStage::Detached;
      justDetached = true;
    }

    // Spring-damper hinge oscillation while Dangling
    if (ps.stage == PanelStage::Dangling) {
      const double target = ps.targetAngle * (0.65 + 0.55 * clamp01((ps.damage - dangleTh) / std::max(0.1, detachTh - dangleTh)));
      const double kSpring = 38.0;
      const double cDamp = 4.6;
      const double windDrive = std::min(1.5, carSpeed * 0.08) * std::sin(ps.angle * 3.1 + carSpeed * 0.5);
      const double acc = (target - ps.angle) * kSpring - ps.angVel * cDamp + windDrive * 4.5;
      ps.angVel += acc * dt;
      ps.angle = std::clamp(ps.angle + ps.angVel * dt, 0.04, 1.35);
    }
    return justDetached;
  };

  // --- 1. Hood ---
  {
    PanelState& hp = panels_[static_cast<size_t>(PanelSlot::Hood)];
    hp.twistRoll = std::clamp((dCoreL - dCoreR) * 0.42, -0.18, 0.18);
    // Keep hood folded cleanly in a V-tent around a center pole at Euro NCAP speeds, while detaching violently at hyper-velocity!
    const bool poleWrap = jbeam_.poleEnvelope().active;
    const bool hyperPole = poleWrap && hyperLvl > 0.35;
    const double hoodOpenTarget = (poleWrap && !hyperPole) ? 0.06 : 0.15;
    const double hoodKick = (poleWrap && !hyperPole) ? 0.25 : 0.75;
    const double hoodDetachTh = (poleWrap && !hyperPole) ? 1.15 : (hyperPole ? 0.92 : 0.88);
    const bool detached = advancePanel(PanelSlot::Hood, 0.08, 0.26, hoodDetachTh, hoodOpenTarget, hoodKick);
    if (hp.stage == PanelStage::Dangling) {
      hp.angle = std::clamp(hp.angle, 0.03, poleWrap ? 0.08 : 0.17);
    }
    if (detached) {
      const Vector3 hoodLocal(0, yMin_ + height_ * 0.60, zFront_ + length_ * 0.19);
      if (!expActive || !tryDetachGlbPart("hood", hoodLocal, carPos, carQuat, carVel, impSpd * 1.12)) {
        spawnDebris("hood", hoodLocal, Vector3(width_ * 0.78, 0.055, length_ * 0.26), lastPaintHex_, carPos, carQuat, carVel, impSpd * 1.12);
      }
    } else if (hp.stage == PanelStage::Dangling && expActive) {
      // Unlatched, wobbling crumpled hood propped on rear hinges exposing 1.9 TDI bay!
      rig->setPanelHingeOffset("hood", hp.angle, hp.twistRoll * 0.25, hp.twistRoll, Vector3(0.0, hp.angle * 0.04, 0.0));
    }
  }

  // --- 2. Trunk ---
  {
    PanelState& tp = panels_[static_cast<size_t>(PanelSlot::Trunk)];
    const bool detached = advancePanel(PanelSlot::Trunk, 0.08, 0.36, 0.80, 0.42, 3.0);
    if (detached) {
      const Vector3 posT(0, yMin_ + height_ * 0.62, zRear_ - length_ * 0.14);
      if (!expActive || !tryDetachGlbPart("trunk", posT, carPos, carQuat, carVel, impSpd * 1.05)) {
        spawnDebris("trunk", posT, Vector3(width_ * 0.72, 0.07, length_ * 0.18), lastPaintHex_, carPos, carQuat, carVel, impSpd * 1.05);
      }
    } else if (tp.stage == PanelStage::Dangling && expActive) {
      rig->setPanelHingeOffset("trunk", -tp.angle, 0.0, 0.0, Vector3(0, 0, 0));
    }
  }

  // --- 3. Doors (FL, FR, RL, RR) ---
  struct DoorDef {
    PanelSlot slot;
    const char* glbName;
    double sideSign;
    double zFrac;
  };
  const DoorDef doors[4] = {
      {PanelSlot::DoorFL, "door_fl", -1.0, 0.44},
      {PanelSlot::DoorFR, "door_fr", +1.0, 0.44},
      {PanelSlot::DoorRL, "door_rl", -1.0, 0.66},
      {PanelSlot::DoorRR, "door_rr", +1.0, 0.66},
  };
  for (const DoorDef& dd : doors) {
    PanelState& dp = panels_[static_cast<size_t>(dd.slot)];
    const double openAng = (hyperLvl > 0.25) ? 0.36 : 0.30;
    const bool detached = advancePanel(dd.slot, 0.08, 0.32, 0.78, openAng, 2.4);
    if (dp.stage == PanelStage::Dangling) {
      dp.angle = std::clamp(dp.angle, 0.06, 0.44);
    }
    if (detached) {
      const Vector3 dPos(dd.sideSign * (hw + 0.04), yMin_ + 0.68, zFront_ + length_ * dd.zFrac);
      if (!expActive || !tryDetachGlbPart(dd.glbName, dPos, carPos, carQuat, carVel, impSpd)) {
        spawnDebris(dd.glbName, dPos, Vector3(0.08, 0.66, 0.94), lastPaintHex_, carPos, carQuat, carVel, impSpd);
      }
    } else if (dp.stage == PanelStage::Dangling && expActive) {
      // Door sprung ajar & sagging slightly on bent hinges
      rig->setPanelHingeOffset(dd.glbName, 0.0, dd.sideSign * dp.angle, -dd.sideSign * dp.angle * 0.12,
                               Vector3(0.0, -dp.angle * 0.03, 0.0));
    }
  }

  // --- 4. Front Bumper (torn off one mount -> sagging/dragging/sparking -> detached GLB bumper!) ---
  {
    PanelState& fb = panels_[static_cast<size_t>(PanelSlot::FrontBumper)];
    // Determine which side tore loose from asymmetric left vs right bumper crush
    if (fb.stage < PanelStage::Dangling) {
      const double leftC = dFL + dFCL;
      const double rightC = dFR + dFCR;
      fb.tornSide = (leftC >= rightC) ? -1.0 : +1.0;
    }
    // In a Euro NCAP center rigid-pole hit (<=100 km/h), keep the bumper wrapped in a V around the pole;
    // at hyper-velocity (>150 km/h) tear the shattered front bumper cleanly off into tumbling debris!
    const bool poleWrap = jbeam_.poleEnvelope().active;
    const bool hyperPole = poleWrap && hyperLvl > 0.22;
    const double fbDangleTh = (poleWrap && !hyperPole) ? 1.15 : 0.30;
    const double fbDetachTh = (poleWrap && !hyperPole) ? 1.15 : (hyperPole ? 0.82 : 0.92);
    const bool detached = advancePanel(PanelSlot::FrontBumper, 0.08, fbDangleTh, fbDetachTh, 0.24, 1.8);
    if (fb.stage == PanelStage::Dangling) {
      fb.angle = std::clamp(fb.angle, 0.10, 0.34);
    }
    if (detached) {
      if (!tryDetachBumperIsland(true, carPos, carQuat, carVel, impSpd)) {
        spawnDebris("frontBumper", Vector3(0, yMin_ + 0.36, zFront_ - 0.04),
                    Vector3(width_ * 0.90, 0.24, 0.20), lastPaintHex_, carPos, carQuat, carVel, impSpd);
      }
      updateDeformedMeshes(true);
    } else if (fb.stage == PanelStage::Dangling) {
      // Emit asphalt scraping sparks right underneath the dragging torn bumper corner!
      const double dragActivity = std::max(carSpeed * 0.6, std::abs(fb.angVel) * 2.4 + (jbeam_.isActive() ? 2.5 : 0.6));
      fb.sparkAccum += dt * (8.0 * std::min(3.0, dragActivity));
      if (fb.sparkAccum >= 1.0) {
        const int cnt = std::min(6, static_cast<int>(fb.sparkAccum));
        fb.sparkAccum -= static_cast<double>(cnt);
        Vector3 dragPt(fb.tornSide * hw * 0.78, yMin_ + 0.08, zFront_ + 0.18);
        dragPt.applyQuaternion(carQuat).add(carPos);
        if (heightAt) {
          const double gy = heightAt(dragPt.x, dragPt.z);
          if (std::isfinite(gy)) dragPt.y = gy + 0.04;
        }
        spawnSparks(dragPt, Vector3(0, -1, 0), cnt);
      }
    }
  }

  // --- 5. Rear Bumper ---
  {
    PanelState& rb = panels_[static_cast<size_t>(PanelSlot::RearBumper)];
    if (rb.stage < PanelStage::Dangling) {
      rb.tornSide = (dRBumpL >= dRBumpR) ? -1.0 : +1.0;
    }
    const bool detached = advancePanel(PanelSlot::RearBumper, 0.08, 0.32, 0.80, 0.30, 3.2);
    if (detached) {
      if (!tryDetachBumperIsland(false, carPos, carQuat, carVel, impSpd)) {
        spawnDebris("rearBumper", Vector3(0, yMin_ + 0.38, zRear_ + 0.04),
                    Vector3(width_ * 0.90, 0.26, 0.18), lastPaintHex_, carPos, carQuat, carVel, impSpd);
      }
      updateDeformedMeshes(true);
    } else if (rb.stage == PanelStage::Dangling) {
      const double dragActivity = std::max(carSpeed * 0.5, std::abs(rb.angVel) * 2.0);
      rb.sparkAccum += dt * (6.0 * std::min(2.5, dragActivity));
      if (rb.sparkAccum >= 1.0) {
        const int cnt = std::min(4, static_cast<int>(rb.sparkAccum));
        rb.sparkAccum -= static_cast<double>(cnt);
        Vector3 dragPt(rb.tornSide * hw * 0.78, yMin_ + 0.08, zRear_ - 0.18);
        dragPt.applyQuaternion(carQuat).add(carPos);
        spawnSparks(dragPt, Vector3(0, -1, 0), cnt);
      }
    }
  }

  // --- 6. Side Mirrors (MirrorL / MirrorR) ---
  for (int side = 0; side < 2; side++) {
    const PanelSlot mSlot = (side == 0) ? PanelSlot::MirrorL : PanelSlot::MirrorR;
    const bool isLeft = (side == 0);
    PanelState& mp = panels_[static_cast<size_t>(mSlot)];
    const bool detached = advancePanel(mSlot, 0.08, 0.28, 0.66, 0.38, 4.0);
    if (detached) {
      if (expActive) rig->setMirrorDamage(isLeft, false, true, 0.0);
      const Vector3 mPos((isLeft ? -1.0 : 1.0) * (hw + 0.12), yMin_ + 0.96, zFront_ + length_ * 0.34);
      spawnDebris(isLeft ? "mirrorL" : "mirrorR", mPos, Vector3(0.14, 0.08, 0.09), 0x262a30, carPos, carQuat, carVel, impSpd);
    } else if (mp.stage == PanelStage::Dangling && expActive) {
      rig->setMirrorDamage(isLeft, true, false, mp.angle - mp.targetAngle);
    }
  }

  // --- 7. Wheel detachment (from VehicleHealth OR direct JBeam hyper-velocity strut/hub shear!) ---
  const JBeamCascade& cas = jbeam_.cascade();
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    if ((health.wheelDetached[idx] || cas.wheelSheared[idx]) && !detachedWheels_[idx]) {
      detachedWheels_[idx] = true;
      spawnWheelDebris(i, carPos, carQuat, carVel);
    }
  }
}

void VehicleDamageRig::updateLampAndWheelCascade(const VehicleHealth& health, const Vector3& carPos,
                                                 const Quaternion& carQuat, const Vector3& carVel, double dt) {
  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();
  const JBeamCascade& cas = jbeam_.cascade();
  const double hw = width_ * 0.5;
  const double carSpeed = carVel.length();

  // 1. Sync per-wheel camber, toe, vertical offset & rim-scraping sparks from JBeam strut/rail bend!
  bool heavyRimDrag = false;
  int rimCorner = 0;
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    const double sideSign = (i % 2 == 0) ? -1.0 : 1.0;
    // Combine JBeam physical strut camber/toe with legacy VehicleHealth::suspBend (take larger magnitude)
    const double legCam = sideSign * health.suspBend[idx] * 0.42;
    const double cam = (std::abs(cas.wheelCamberRad[idx]) > std::abs(legCam)) ? cas.wheelCamberRad[idx] : legCam;
    const double toe = cas.wheelToeRad[idx];
    const double offY = cas.wheelOffsetY[idx];

    const bool wDetached = health.wheelDetached[idx] || cas.wheelSheared[idx];
    if (expActive) {
      rig->setWheelDamage(i, wDetached, cam, toe, offY);
    } else if (auto* pc = dynamic_cast<PlayerCar*>(target_)) {
      if (idx < pc->exterior.wheels.size() && pc->exterior.wheels[idx]) {
        pc->exterior.wheels[idx]->visible = !wDetached;
        pc->exterior.wheels[idx]->rotation.z = cam;
        pc->exterior.wheels[idx]->rotation.y = toe;
      }
    }
    if ((cas.wheelDamage[idx] > 0.55 || wDetached) && carSpeed > 1.5) {
      heavyRimDrag = true;
      rimCorner = i;
    }
  }
  if (heavyRimDrag) {
    rimSparkAccum_ += dt * std::min(22.0, carSpeed * 2.5);
    if (rimSparkAccum_ >= 1.0) {
      const int cnt = std::min(5, static_cast<int>(rimSparkAccum_));
      rimSparkAccum_ -= static_cast<double>(cnt);
      const double sx = (rimCorner % 2 == 0) ? -1.0 : 1.0;
      const double sz = (rimCorner < 2) ? (zFront_ + length_ * 0.21) : (zRear_ - length_ * 0.21);
      Vector3 rimPt(sx * hw * 0.84, yMin_ + 0.12, sz);
      rimPt.applyQuaternion(carQuat).add(carPos);
      spawnSparks(rimPt, Vector3(0, -1, 0), cnt);
    }
  }

  // 2. Per-corner headlight / taillight / blinker kill, electrical flicker & deformed glow alignment!
  const int lampNodes[4] = {JB_F_CORE_L, JB_F_CORE_R, JB_TRUNK_L, JB_TRUNK_R};
  for (int c = 0; c < 4; c++) {
    const size_t idx = static_cast<size_t>(c);
    const bool killed = (cas.lampState[idx] == LampDamageState::Killed);
    const double intensity = cas.lampIntensity[idx];
    if (expActive) {
      rig->setCornerLampDamage(c, killed, intensity);
      rig->setCornerLampOffset(c, jbeam_.nodeDisplacement(lampNodes[c]));
    }
    // Spawn a burst of shattered headlamp/taillamp glass shards the moment that bulb dies!
    if (killed && !lampShatterSpawned_[idx]) {
      lampShatterSpawned_[idx] = true;
      const double sx = (c % 2 == 0) ? -1.0 : 1.0;
      const double sz = (c < 2) ? (zFront_ + 0.10) : (zRear_ - 0.10);
      Vector3 lampPt(sx * hw * 0.72, yMin_ + 0.64, sz);
      lampPt.applyQuaternion(carQuat).add(carPos);
      spawnGlassShards(lampPt, carVel, 9);
    }
  }
}

bool VehicleDamageRig::tryDetachGlbPart(const std::string& glbPart, const Vector3& fallbackLocalPos,
                                        const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse) {
  ExpVehicleRig* rig = resolveExpRig();
  auto root = targetRoot_.lock();
  if (!rig || !rig->active() || !root) return false;

  ObjectPtr cloned = rig->cloneDetachedPart(glbPart);
  if (!cloned) return false;

  Vector3 localCenter = fallbackLocalPos;
  double partRadius = 0.22;
  if (auto piv = findGlbPartNode(rig, glbPart)) {
    root->updateMatrixWorld(true);
    Matrix4 invRoot = root->matrixWorld.clone().invert();
    computeNodeLocalBox(*piv, invRoot, localCenter, partRadius);
  }

  rig->setPartDetached(glbPart, true);

  if (debris_.size() >= 32) {
    worldGroup->remove(debris_.front().obj);
    debris_.erase(debris_.begin());
  }

  auto g = make<Group>();
  g->name = "debris:glb_" + glbPart;
  g->add(cloned);
  g->position.copy(localCenter).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  const double hBoost = 1.0 + 0.55 * jbeam_.peakHyperLevel();
  const double upKick = ((glbPart == "hood" || glbPart == "trunk") ? (2.6 + rand01(rng_) * std::min(3.4, impulse * 0.14))
                                                                   : (1.8 + rand01(rng_) * std::min(3.2, impulse * 0.14))) * hBoost;
  // Launch detached hood cleanly off to the flank & slightly back so it tumbles onto the asphalt rather than balancing on a pole!
  const double sideBias = (glbPart == "hood") ? (rand01(rng_) > 0.5 ? 2.8 : -2.8) : (localCenter.x * 1.6);
  Vector3 kick((sideBias + randSym(rng_) * 1.8) * hBoost, upKick,
               ((glbPart == "hood" ? 1.8 : localCenter.z * 0.45) + randSym(rng_) * 1.8) * hBoost);
  kick.applyQuaternion(carQuat);

  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.50 + kick.x, std::max(1.4, kick.y), carVel.z * 0.50 + kick.z);
  p.angVel.set(randSym(rng_) * 5.8 * hBoost, randSym(rng_) * 5.2 * hBoost, randSym(rng_) * 5.8 * hBoost);
  p.radius = std::clamp(partRadius * 0.65, 0.14, 0.42);
  worldGroup->add(g);
  debris_.push_back(std::move(p));
  return true;
}

bool VehicleDamageRig::tryDetachBumperIsland(bool front, const Vector3& carPos, const Quaternion& carQuat,
                                             const Vector3& carVel, double impulse) {
  const uint8_t targetTag = front ? 1 : 2;
  // First compute the centroid of all deformed bumper-island vertices across all tracks
  double x0 = 1e9, y0 = 1e9, z0 = 1e9;
  double x1 = -1e9, y1 = -1e9, z1 = -1e9;
  bool any = false;
  Vector3 v;

  for (const MeshTrack& tr : tracks_) {
    if (front ? !tr.hasFrontBumperIsland : !tr.hasRearBumperIsland) continue;
    if (!tr.geom) continue;
    const AttrPtr pos = tr.geom->getAttribute("position");
    if (!pos || pos->count() != tr.islandTag.size()) continue;
    for (size_t i = 0; i < pos->count(); i++) {
      if (tr.islandTag[i] != targetTag) continue;
      v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(tr.toRoot);
      x0 = std::min(x0, v.x);
      y0 = std::min(y0, v.y);
      z0 = std::min(z0, v.z);
      x1 = std::max(x1, v.x);
      y1 = std::max(y1, v.y);
      z1 = std::max(z1, v.z);
      any = true;
    }
  }
  if (!any) return false;

  const Vector3 center((x0 + x1) * 0.5, (y0 + y1) * 0.5, (z0 + z1) * 0.5);
  auto g = make<Group>();
  g->name = front ? "debris:glb_frontBumper" : "debris:glb_rearBumper";
  int partMeshes = 0;

  for (const MeshTrack& tr : tracks_) {
    if (front ? !tr.hasFrontBumperIsland : !tr.hasRearBumperIsland) continue;
    auto m = tr.mesh.lock();
    if (!m || !tr.geom || !tr.geom->index || !m->material) continue;
    const AttrPtr pos = tr.geom->getAttribute("position");
    const AttrPtr nor = tr.geom->getAttribute("normal");
    const AttrPtr uv = tr.geom->getAttribute("uv");
    const AttrPtr idx = tr.geom->index;
    if (!pos || pos->count() != tr.islandTag.size()) continue;

    std::vector<float> outPos, outNor, outUv;
    std::vector<uint32_t> outIdx;
    std::unordered_map<uint32_t, uint32_t> remap;
    for (size_t t = 0; t + 2 < idx->count(); t += 3) {
      const uint32_t tri[3] = {static_cast<uint32_t>(idx->at(t)),
                               static_cast<uint32_t>(idx->at(t + 1)),
                               static_cast<uint32_t>(idx->at(t + 2))};
      if (tri[0] >= pos->count() || tri[1] >= pos->count() || tri[2] >= pos->count()) continue;
      if (tr.islandTag[tri[0]] != targetTag || tr.islandTag[tri[1]] != targetTag || tr.islandTag[tri[2]] != targetTag) continue;
      for (uint32_t vi : tri) {
        auto [it, ins] = remap.emplace(vi, static_cast<uint32_t>(outPos.size() / 3));
        if (ins) {
          v.set(pos->getX(vi), pos->getY(vi), pos->getZ(vi)).applyMatrix4(tr.toRoot);
          outPos.push_back(static_cast<float>(v.x - center.x));
          outPos.push_back(static_cast<float>(v.y - center.y));
          outPos.push_back(static_cast<float>(v.z - center.z));
          if (nor && vi < nor->count()) {
            outNor.push_back(static_cast<float>(nor->getX(vi)));
            outNor.push_back(static_cast<float>(nor->getY(vi)));
            outNor.push_back(static_cast<float>(nor->getZ(vi)));
          }
          if (uv && vi < uv->count()) {
            outUv.push_back(static_cast<float>(uv->getX(vi)));
            outUv.push_back(static_cast<float>(uv->getY(vi)));
          }
        }
        outIdx.push_back(it->second);
      }
    }
    if (outIdx.empty()) continue;

    auto geo = make<BufferGeometry>();
    geo->setAttribute("position", attr(std::move(outPos), 3));
    if (!outUv.empty()) geo->setAttribute("uv", attr(std::move(outUv), 2));
    geo->setIndex(outIdx);
    geo->computeVertexNormals();
    geo->computeBoundingSphere();
    MaterialPtr mat = tr.origMat ? tr.origMat : m->material;
    auto nm = make<Mesh>(geo, mat);
    nm->castShadow = !mat->transparent;
    g->add(nm);
    partMeshes++;
  }
  if (partMeshes == 0) return false;

  if (debris_.size() >= 32) {
    worldGroup->remove(debris_.front().obj);
    debris_.erase(debris_.begin());
  }

  g->position.copy(center).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  const double hBoost = 1.0 + 0.75 * jbeam_.peakHyperLevel();
  const double zKick = (front ? -1.0 : 1.0) * (1.8 + rand01(rng_) * std::min(4.5, impulse * 0.18)) * hBoost;
  Vector3 kick(randSym(rng_) * 2.8 * hBoost, (2.2 + rand01(rng_) * std::min(4.2, impulse * 0.20)) * hBoost, zKick);
  kick.applyQuaternion(carQuat);

  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.45 + kick.x, std::max(1.2, kick.y), carVel.z * 0.45 + kick.z);
  p.angVel.set(randSym(rng_) * 6.2 * hBoost, randSym(rng_) * 5.8 * hBoost, randSym(rng_) * 6.4 * hBoost);
  p.radius = std::clamp(std::max(y1 - y0, z1 - z0) * 0.36, 0.14, 0.34);
  worldGroup->add(g);
  debris_.push_back(std::move(p));
  return true;
}

void VehicleDamageRig::spawnDebris(const std::string& partName, const Vector3& localPos, const Vector3& dims, int colorHex,
                                   const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse) {
  if (debris_.size() >= 32) {
    worldGroup->remove(debris_.front().obj);
    debris_.erase(debris_.begin());
  }
  auto g = make<Group>();
  g->name = "debris:" + partName;
  MaterialPtr mat = skinmat::make({.color = Color(colorHex)}, [] {
    skinmat::Maps m;
    m.roughness = 0.34;
    m.metallic = 0.28;
    m.allowNoMap = true;
    return m;
  });
  auto mesh = make<Mesh>(buildCrumpledPanelGeometry(dims, rng_), mat);
  mesh->castShadow = true;
  g->add(mesh);
  g->position.copy(localPos).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  Vector3 kick(localPos.x * 1.4 + randSym(rng_) * 2.2, 2.2 + rand01(rng_) * std::min(5.0, impulse * 0.22),
               localPos.z * 0.55 + randSym(rng_) * 2.2);
  kick.applyQuaternion(carQuat);
  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.55 + kick.x, std::max(1.2, kick.y), carVel.z * 0.55 + kick.z);
  p.angVel.set(randSym(rng_) * 6.5, randSym(rng_) * 6.5, randSym(rng_) * 6.5);
  p.radius = std::max(0.12, std::min({dims.x, dims.y, dims.z}) * 0.65);
  worldGroup->add(g);
  debris_.push_back(std::move(p));
}

void VehicleDamageRig::spawnTrimFragments(const std::string& tag, const Vector3& localPos, int colorHex, int count,
                                          const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse) {
  static MaterialPtr darkPlastic = lambert({.color = Color(0x1f2226)});
  static MaterialPtr chromeTrim = skinmat::make({.color = Color(0xbcc4ce)}, [] {
    skinmat::Maps m;
    m.roughness = 0.22;
    m.metallic = 0.90;
    m.allowNoMap = true;
    return m;
  });
  MaterialPtr paintMat = skinmat::make({.color = Color(colorHex)}, [] {
    skinmat::Maps m;
    m.roughness = 0.35;
    m.metallic = 0.25;
    m.allowNoMap = true;
    return m;
  });

  for (int i = 0; i < count; i++) {
    if (debris_.size() >= 32) {
      worldGroup->remove(debris_.front().obj);
      debris_.erase(debris_.begin());
    }
    auto g = make<Group>();
    g->name = "debris:" + tag + "_" + std::to_string(i);
    // Narrow irregular twisted trim/bumper shards that bounce & settle on asphalt (never floating grey square tiles!)
    const double sx = (i >= 4 ? 0.15 : 0.09) + rand01(rng_) * (i >= 4 ? 0.14 : 0.09);
    const double sy = 0.008 + rand01(rng_) * 0.009;
    const double sz = (i >= 4 ? 0.036 : 0.024) + rand01(rng_) * (i >= 4 ? 0.034 : 0.024);
    MaterialPtr mat = (i % 3 == 0) ? darkPlastic : (i % 3 == 1 ? chromeTrim : paintMat);
    auto mesh = make<Mesh>(buildTrimShardGeometry(sx, sy, sz, rng_), mat);
    mesh->castShadow = true;
    g->add(mesh);

    Vector3 lp(localPos.x + randSym(rng_) * 0.45, localPos.y + randSym(rng_) * 0.12, localPos.z + randSym(rng_) * 0.10);
    g->position.copy(lp).applyQuaternion(carQuat).add(carPos);
    g->quaternion.copy(carQuat);

    Vector3 kick(randSym(rng_) * 2.4, 0.75 + rand01(rng_) * std::min(1.65, impulse * 0.08),
                 (localPos.z < 0 ? -1.0 : 1.0) * (0.65 + rand01(rng_) * 1.4) + randSym(rng_) * 0.9);
    kick.applyQuaternion(carQuat);
    DebrisPiece p;
    p.obj = g;
    p.vel.set(carVel.x * 0.22 + kick.x, std::max(0.45, kick.y), carVel.z * 0.22 + kick.z);
    p.angVel.set(randSym(rng_) * 8.5, randSym(rng_) * 8.5, randSym(rng_) * 8.5);
    p.radius = 0.018;
    p.life = 14.0;
    worldGroup->add(g);
    debris_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnWheelDebris(int corner, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel) {
  if (debris_.size() >= 32) {
    worldGroup->remove(debris_.front().obj);
    debris_.erase(debris_.begin());
  }

  auto g = make<Group>();
  g->name = "debris:wheel_" + std::to_string(corner);

  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();

  Vector3 localHub((corner % 2 == 0) ? -width_ * 0.46 : width_ * 0.46, 0.34,
                   (corner < 2) ? (zFront_ + length_ * 0.20) : (zRear_ - length_ * 0.20));
  double wheelRad = 0.32;
  if (expActive) {
    rig->wheelLocalPos(corner, localHub, wheelRad);
  }

  ObjectPtr glbWheel = expActive ? cloneGlbWheel(rig, corner) : nullptr;
  if (glbWheel) g->add(glbWheel);
  else g->add(buildDetailedWheelFallback(wheelRad));

  g->position.copy(localHub).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  const double sideSign = (corner % 2 == 0) ? -1.0 : 1.0;
  const double hBoost = 1.0 + 0.65 * jbeam_.peakHyperLevel();
  Vector3 out(sideSign * (3.2 + rand01(rng_) * 2.6) * hBoost, (2.2 + rand01(rng_) * 1.4) * hBoost,
              ((corner < 2 ? 2.4 : -1.2) * (1.0 + rand01(rng_) * 1.6)) * hBoost);
  out.applyQuaternion(carQuat);

  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.45 + out.x, (2.0 + rand01(rng_) * 1.8) * hBoost, carVel.z * 0.45 + out.z);
  p.angVel.set(randSym(rng_) * 11.0 * hBoost, randSym(rng_) * 4.5 * hBoost, randSym(rng_) * 6.5 * hBoost);
  p.radius = std::clamp(wheelRad, 0.24, 0.56);
  p.isWheel = true;
  p.rollYaw = std::atan2(p.vel.x, p.vel.z);
  p.rollSpin = std::hypot(p.vel.x, p.vel.z) / std::max(0.22, p.radius);
  p.tipAngle = 0.08 + rand01(rng_) * 0.14;
  p.wobblePhase = rand01(rng_) * 6.28;
  worldGroup->add(g);
  debris_.push_back(std::move(p));
}

void VehicleDamageRig::spawnSparks(const Vector3& worldPt, const Vector3& worldNormal, int count) {
  GeometryPtr geo = sparkStreakGeometry();
  TexturePtr tex = sparkStreakTexture();
  for (int i = 0; i < count && particles_.size() < 260; i++) {
    const int hex = (i % 3 == 0) ? 0xfff0b0 : ((i % 3 == 1) ? 0xffcc48 : 0xff9228);
    MaterialPtr mat = basic({.color = Color(hex),
                             .map = tex,
                             .transparent = true,
                             .opacity = 0.96,
                             .side = Side::Double,
                             .depthWrite = false,
                             .toneMapped = false,
                             .blending = Blending::Additive});
    auto m = make<Mesh>(geo, mat);
    m->position.set(worldPt.x + randSym(rng_) * 0.12, worldPt.y + randSym(rng_) * 0.12, worldPt.z + randSym(rng_) * 0.12);
    m->renderOrder = 6;

    Particle p;
    p.obj = m;
    p.mat = mat;
    p.kind = ParticleKind::Spark;
    p.vel.set(-worldNormal.x * (3.8 + rand01(rng_) * 5.2) + randSym(rng_) * 7.5,
              1.8 + rand01(rng_) * 6.0,
              -worldNormal.z * (3.8 + rand01(rng_) * 5.2) + randSym(rng_) * 7.5);
    p.life = 0.22 + rand01(rng_) * 0.44;
    p.maxLife = p.life;
    p.baseOpacity = 0.98;
    p.baseScale = 0.8 + rand01(rng_) * 0.6;
    p.gravity = true;

    const double spd = p.vel.length();
    const double len = std::clamp(spd * 0.048 * p.baseScale, 0.18, 0.72);
    m->scale.set(0.85, 0.85, len);
    if (spd > 0.1) m->lookAt(m->position.x + p.vel.x, m->position.y + p.vel.y, m->position.z + p.vel.z);

    worldGroup->add(m);
    particles_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnGlassShards(const Vector3& worldPt, const Vector3& carVel, int count) {
  GeometryPtr shardGeo = buildGlassCrumbGeometry();
  static MaterialPtr shardMat = phong({.color = Color(0xe6f4ff),
                                       .transparent = true,
                                       .opacity = 0.56,
                                       .specular = Color(0xffffff),
                                       .shininess = 180});
  for (int i = 0; i < count && particles_.size() < 260; i++) {
    auto m = make<Mesh>(shardGeo, shardMat);
    const double sc = 0.72 + rand01(rng_) * 0.78;
    m->scale.set(sc, sc * 0.85, sc);
    m->position.set(worldPt.x + randSym(rng_) * 0.42, worldPt.y + randSym(rng_) * 0.12, worldPt.z + randSym(rng_) * 0.22);
    m->rotation.set(rand01(rng_) * 6.28, rand01(rng_) * 6.28, rand01(rng_) * 6.28);
    Particle p;
    p.obj = m;
    p.kind = ParticleKind::Glass;
    // Lower launch arc so tempered safety-glass crumbs cascade onto hood & asphalt instead of hanging in mid-air!
    p.vel.set(carVel.x * 0.18 + randSym(rng_) * 2.1, 0.55 + rand01(rng_) * 1.25, carVel.z * 0.18 + randSym(rng_) * 2.1);
    p.life = 2.6 + rand01(rng_) * 1.8;
    p.maxLife = p.life;
    p.spin = randSym(rng_) * 9.0;
    p.gravity = true;
    worldGroup->add(m);
    particles_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnFluidSplash(const Vector3& worldPt, int colorHex, int count) {
  TexturePtr tex = splashDropTexture();
  const int realHex = sanitizeFluidColor(colorHex);
  for (int i = 0; i < count && particles_.size() < 260; i++) {
    MaterialPtr mat = spriteMaterial({.color = Color(realHex),
                                      .map = tex,
                                      .transparent = true,
                                      .opacity = 0.38,
                                      .depthWrite = false});
    mat->rotation = rand01(rng_) * 6.28;
    auto sp = make<Sprite>(mat);
    sp->position.set(worldPt.x + randSym(rng_) * 0.16, worldPt.y + 0.08 + rand01(rng_) * 0.20, worldPt.z + randSym(rng_) * 0.16);
    const double sc = 0.036 + rand01(rng_) * 0.042;
    sp->scale.set(sc, sc, 1.0);
    sp->renderOrder = 5;

    Particle p;
    p.obj = sp;
    p.mat = mat;
    p.kind = ParticleKind::Splash;
    p.vel.set(randSym(rng_) * 2.4, 0.8 + rand01(rng_) * 1.4, randSym(rng_) * 2.4);
    p.life = 0.16 + rand01(rng_) * 0.14;
    p.maxLife = p.life;
    p.baseScale = sc;
    p.grow = 0.85;
    p.baseOpacity = 0.38;
    p.spin = randSym(rng_) * 3.0;
    p.gravity = true;
    worldGroup->add(sp);
    particles_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnFluidPuddle(const Vector3& worldPt, int colorHex, double radius, double groundY) {
  if (puddles_.size() >= 36) {
    if (puddles_.front().mesh) worldGroup->remove(puddles_.front().mesh);
    puddles_.erase(puddles_.begin());
  }
  const int variant = static_cast<int>(rng_ & 3u);
  (void)rand01(rng_);
  TexturePtr tex = puddleTexture(variant);
  const int realHex = sanitizeFluidColor(colorHex);
  const bool isOil = ((realHex & 0xff) < 0x16 && ((realHex >> 8) & 0xff) < 0x16);

  MaterialParams mp;
  mp.color = Color(realHex);
  mp.map = tex;
  mp.transparent = true;
  mp.opacity = isOil ? 0.86 : 0.78;
  mp.depthWrite = false;
  mp.alphaTest = 0.02;
  mp.polygonOffset = true;
  mp.polygonOffsetFactor = -2;
  mp.polygonOffsetUnits = -4;
  MaterialPtr mat = skinmat::make(mp, [] {
    skinmat::Maps m;
    m.roughness = 0.05;
    m.metallic = 0.14;
    m.allowNoMap = false;
    return m;
  });

  const double diam = std::clamp(radius * 2.25, 0.45, 2.75);
  auto decal = make<Mesh>(planeGeometry(diam, diam * (0.86 + rand01(rng_) * 0.28)), mat);
  decal->rotation.set(-PI * 0.5, 0.0, rand01(rng_) * 2.0 * PI);
  decal->position.set(worldPt.x, groundY + 0.015, worldPt.z);
  decal->scale.set(0.36, 0.36, 1.0);
  decal->receiveShadow = true;
  decal->renderOrder = 2;
  worldGroup->add(decal);
  PuddleTrack pt;
  pt.mesh = decal;
  pt.curScale = 0.36;
  pt.growRate = 0.48 + rand01(rng_) * 0.16;
  puddles_.push_back(std::move(pt));
}

void VehicleDamageRig::addFluidSpill(const Vector3& worldPt, int colorHex, double radius, double groundY) {
  const double gy = (groundY > -1e8) ? groundY : worldPt.y;
  const double r = (radius > 0.05) ? radius : (0.58 + rand01(rng_) * 0.34);
  spawnFluidPuddle(worldPt, colorHex, r, gy);
  Vector3 offPt(worldPt.x + randSym(rng_) * r * 0.55, gy, worldPt.z + randSym(rng_) * r * 0.55);
  spawnFluidPuddle(offPt, colorHex, r * 0.65, gy);
  spawnFluidSplash(Vector3(worldPt.x, gy + 0.35, worldPt.z), colorHex, 10);
}

void VehicleDamageRig::step(const VehicleHealth& health, const Vector3& carWorldPos, const Quaternion& carWorldQuat,
                            double dt, double now, const std::function<double(double, double)>& heightAt) {
  const double h = std::clamp(dt, 0.0, 0.1);
  if (h <= 0.0) return;

  // Estimate live vehicle velocity for panel inertia & wheel/bumper scraping sparks
  if (hasPrevCarPos_) {
    estCarVel_.set((carWorldPos.x - prevCarPos_.x) / h,
                   (carWorldPos.y - prevCarPos_.y) / h,
                   (carWorldPos.z - prevCarPos_.z) / h);
  } else {
    estCarVel_.set(0, 0, 0);
    hasPrevCarPos_ = true;
  }
  prevCarPos_.copy(carWorldPos);

  syncTargetRig();

  // 1. Advance the sub-stepped (1/240 s) 3D JBeam elastoplastic buckling solver (scales naturally with F8 slow-mo!)
  const bool cageMoved = jbeam_.step(h, now);

  // 2. Advance 4-stage panel damage lifecycle (Intact -> Deformed -> Dangling -> Detached)
  updatePanelLifecycle(health, carWorldPos, carWorldQuat, estCarVel_, h, heightAt);

  // 3. Smoothly skin captured GLB/procedural meshes + under-hood internals whenever cage or dangling bumpers moved
  if (cageMoved || jbeam_.dirty() ||
      panels_[static_cast<size_t>(PanelSlot::FrontBumper)].stage == PanelStage::Dangling ||
      panels_[static_cast<size_t>(PanelSlot::RearBumper)].stage == PanelStage::Dangling) {
    updateDeformedMeshes(false);
    updateInternalsFromJBeam();
  }

  // 4. Sync wheel camber/toe/offset, rim sparks & per-corner headlight/taillight kill/flicker
  updateLampAndWheelCascade(health, carWorldPos, carWorldQuat, estCarVel_, h);

  // 5. Radiator fan spin, multi-ring windshield crack overlay & SRS steering-wheel airbag inflation!
  if (fanBlade_) fanBlade_->rotation.z = health.fanAngle;
  if (crackOverlay_ && crackMat_) {
    const double crackLvl = std::max(health.windscreenCrack, clamp01(jbeam_.cascade().maxNodeDisp * 1.15 - 0.15));
    const bool show = crackLvl > 0.08;
    crackOverlay_->visible = show;
    if (show) crackMat_->opacity = std::clamp(crackLvl * 0.96, 0.0, 0.96);
  }
  if (!airbagDeployed_ && health.airbagDeployed) {
    airbagDeployed_ = true;
    airbagInflate_ = 0.18;
    airbagAge_ = 0.0;
  }
  if (airbagDeployed_ && airbagGroup_) {
    airbagAge_ += h;
    // Snappy 45 ms pyrotechnic inflation pop (0.18 -> 1.06 overshoot -> settles softly at 0.96!)
    if (airbagAge_ < 0.045) {
      airbagInflate_ = 0.18 + (airbagAge_ / 0.045) * 0.88;
    } else if (airbagAge_ < 0.18) {
      const double u = (airbagAge_ - 0.045) / 0.135;
      airbagInflate_ = 1.06 - u * 0.10;
    } else {
      airbagInflate_ = 0.96;
    }
    airbagGroup_->visible = !cabinCrushed_;
    airbagGroup_->scale.set(airbagInflate_, airbagInflate_ * (1.0 - std::min(0.06, airbagAge_ * 0.03)), airbagInflate_);
  }

  // Smoothly expand glossy coolant & oil puddles across the asphalt underneath ruptured reservoirs!
  for (PuddleTrack& pt : puddles_) {
    if (pt.curScale < 1.0 && pt.mesh) {
      pt.curScale = std::min(1.0, pt.curScale + pt.growRate * h * (1.18 - pt.curScale));
      pt.mesh->scale.set(pt.curScale, pt.curScale, 1.0);
    }
  }

  // 6. Pressurized radiator rupture steam plume + dark engine smoke (anchored to LIVE crushed engine bay!)
  const JBeamCascade& cas = jbeam_.cascade();
  const double hyperLvl = jbeam_.peakHyperLevel();
  const Vector3 bayCorePos = jbeam_.nodes()[JB_F_CORE_C].pos;
  const Vector3 bayEngPos = jbeam_.nodes()[JB_F_ENG_C].pos;
  const bool radBurst = cas.radiatorRuptured;
  const bool steaming = radBurst || health.coolantTemp > 103.0 || health.engineHealth < 0.45;
  if (steaming && !targetRoot_.expired()) {
    // Immediate pressurized white steam jet burst + large coolant/oil spills when radiator/sump ruptures!
    if (radBurst && !radiatorBurstSpawned_) {
      radiatorBurstSpawned_ = true;
      double gy = carWorldPos.y;
      Vector3 spillPt(bayCorePos.x, 0.2, bayCorePos.z);
      spillPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      if (heightAt) {
        const double s = heightAt(spillPt.x, spillPt.z);
        if (std::isfinite(s)) gy = s;
      }
      const double coolRad = (hyperLvl > 0.18) ? 0.96 : 0.62;
      // Dark glossy translucent glycol coolant (realistic wet low-albedo teal/burgundy — zero neon glow!)
      const int coolantHex = (hasGlbEngine_ && (rng_ & 1u)) ? 0x2a161d : 0x152820;
      spawnFluidPuddle(spillPt, coolantHex, coolRad, gy);
      if (hyperLvl > 0.18) {
        Vector3 spill2(bayCorePos.x - 0.55, 0.2, bayCorePos.z + 0.35);
        spill2.applyQuaternion(carWorldQuat).add(carWorldPos);
        spawnFluidPuddle(spill2, 0x152820, 0.72, gy);
      }
      steamAccum_ += (hyperLvl > 0.18) ? 9.0 : 5.0;  // immediate visible pressurized plume!
    }
    if (cas.oilPanRuptured && !oilBurstSpawned_) {
      oilBurstSpawned_ = true;
      double gy = carWorldPos.y;
      Vector3 spillPt(bayEngPos.x + 0.22, 0.2, bayEngPos.z);
      spillPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      if (heightAt) {
        const double s = heightAt(spillPt.x, spillPt.z);
        if (std::isfinite(s)) gy = s;
      }
      const double oilRad = (hyperLvl > 0.18) ? 0.86 : 0.48;
      spawnFluidPuddle(spillPt, 0x12100e, oilRad, gy);
      if (hyperLvl > 0.18) {
        Vector3 spill2(bayEngPos.x + 0.58, 0.2, bayEngPos.z + 0.30);
        spill2.applyQuaternion(carWorldQuat).add(carWorldPos);
        spawnFluidPuddle(spill2, 0x161412, 0.62, gy);
      }
    }

    const double rate = radBurst ? (22.0 + 14.0 * hyperLvl) : (health.coolantTemp > 112.0 ? 11.0 : 5.5);
    steamAccum_ += h * rate;
    TexturePtr cloudTex = smokeCloudTexture();
    while (steamAccum_ >= 1.0 && particles_.size() < 260) {
      steamAccum_ -= 1.0;
      // Mix dense dark engine/oil smoke when engineHealth < 0.35 OR catastrophic hyper-velocity crush!
      const bool engSmoking = health.engineHealth < 0.35;
      const double darkProb = engSmoking ? (0.42 + 0.18 * hyperLvl) : (hyperLvl > 0.15 ? (0.28 + 0.20 * hyperLvl) : 0.0);
      const bool darkSmoke = (darkProb > 0.0 && rand01(rng_) < darkProb) || (!radBurst && health.engineHealth < 0.42 && health.coolantTemp < 110.0);
      const int colHex = darkSmoke ? (rand01(rng_) > 0.45 ? 0x1e2126 : 0x32363e) : 0xf4f8fc;
      const double baseOp = darkSmoke ? (0.70 + 0.12 * hyperLvl) : (radBurst ? 0.84 : 0.60);
      MaterialPtr mat = spriteMaterial({.color = Color(colHex),
                                        .map = cloudTex,
                                        .transparent = true,
                                        .opacity = 0.0,
                                        .depthWrite = false});
      mat->rotation = rand01(rng_) * 2.0 * PI;
      auto sp = make<Sprite>(mat);
      Vector3 hoodPt(bayCorePos.x + randSym(rng_) * (width_ * 0.26),
                     std::min(yMin_ + 1.25, std::max(bayCorePos.y + 0.22, yMin_ + height_ * 0.56)),
                     0.5 * (bayCorePos.z + bayEngPos.z) + randSym(rng_) * 0.24);
      hoodPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      sp->position.copy(hoodPt);
      const double initSc = (radBurst ? (0.46 + 0.16 * hyperLvl) : 0.30) + rand01(rng_) * 0.22;
      sp->scale.set(initSc, initSc, 1.0);
      sp->renderOrder = 6;

      Particle p;
      p.obj = sp;
      p.mat = mat;
      p.kind = ParticleKind::Smoke;
      p.vel.set(randSym(rng_) * (0.55 + 0.45 * hyperLvl), (radBurst ? 2.25 : 1.35) + rand01(rng_) * 1.25,
                randSym(rng_) * (0.55 + 0.45 * hyperLvl));
      p.life = 1.8 + rand01(rng_) * 0.9;
      p.maxLife = p.life;
      p.baseScale = initSc;
      p.grow = radBurst ? (3.6 + 0.8 * hyperLvl) : 3.2;
      p.baseOpacity = baseOp;
      p.spin = randSym(rng_) * 0.65;
      p.gravity = false;
      worldGroup->add(sp);
      particles_.push_back(std::move(p));
    }
  }

  // 7. Ongoing coolant and engine-oil leak trail beneath damaged engine bay
  const bool coolantLeak = (cas.radiatorRuptured || health.fluidLeakCoolant) && health.coolantLevel > 0.02;
  const bool oilLeak = (cas.oilPanRuptured || health.fluidLeakOil) && health.oilLevel > 0.02;
  if (coolantLeak || oilLeak) {
    puddleAccum_ += h;
    if (puddleAccum_ > 1.05) {
      puddleAccum_ = 0.0;
      Vector3 leakPt(bayEngPos.x + randSym(rng_) * 0.34, 0.2, bayEngPos.z + randSym(rng_) * 0.24);
      leakPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      double gy = carWorldPos.y;
      if (heightAt) {
        const double s = heightAt(leakPt.x, leakPt.z);
        if (std::isfinite(s)) gy = s;
      }
      if (coolantLeak) spawnFluidPuddle(leakPt, 0x152820, 0.46 + 0.28 * hyperLvl + rand01(rng_) * 0.24, gy);
      if (oilLeak) spawnFluidPuddle(leakPt, 0x0d0c0b, 0.40 + 0.26 * hyperLvl + rand01(rng_) * 0.22, gy);
    }
  }

  // 8. Physics-driven 3D tumbling rigid-body debris & upright rolling wheels with ground bounce, slide & sparks!
  for (auto it = debris_.begin(); it != debris_.end();) {
    it->life -= h;
    if (it->life <= 0.0) {
      worldGroup->remove(it->obj);
      it = debris_.erase(it);
      continue;
    }
    it->vel.y -= 9.81 * h;
    it->obj->position.x += it->vel.x * h;
    it->obj->position.y += it->vel.y * h;
    it->obj->position.z += it->vel.z * h;
    double gy = carWorldPos.y;
    if (heightAt) {
      const double s = heightAt(it->obj->position.x, it->obj->position.z);
      if (std::isfinite(s)) gy = s;
    }
    const double hSpd = std::hypot(it->vel.x, it->vel.z);
    if (it->isWheel) {
      // Torn-off wheel: bounces on rubber tread, aligns onto rolling heading, rolls & wobbles down the asphalt,
      // and gradually tips onto its side rim once horizontal speed decays below ~1.8 m/s!
      const double effH = it->radius * std::cos(std::min(1.42, it->tipAngle)) + 0.11 * std::sin(std::min(1.42, it->tipAngle));
      const double groundY = gy + std::max(0.11, effH);
      if (it->obj->position.y <= groundY) {
        it->obj->position.y = groundY;
        if (it->vel.y < -0.55) {
          if (it->vel.y < -1.25 && it->bounces < 4) {
            spawnSparks(Vector3(it->obj->position.x, gy + 0.03, it->obj->position.z), Vector3(0, -1, 0), 4);
          }
          it->vel.y = -it->vel.y * 0.50;
          it->bounces++;
        } else {
          it->vel.y = 0.0;
        }
        // Low rolling resistance while upright & rolling fast; higher scrub friction once tipping onto rim
        const double rollDrag = (it->tipAngle > 0.75) ? std::exp(-3.4 * h) : std::exp(-0.65 * h);
        it->vel.x *= rollDrag;
        it->vel.z *= rollDrag;
        if (hSpd > 0.4) {
          it->rollYaw = std::atan2(it->vel.x, it->vel.z);
          it->rollSpin = hSpd / std::max(0.22, it->radius);
        } else {
          it->rollSpin *= std::exp(-4.0 * h);
        }
      }
      // Gyroscopic stabilization while rolling fast; tips onto side slowly when slowing down
      if (hSpd > 2.2) {
        it->tipAngle += (0.14 - it->tipAngle) * std::min(1.0, h * 2.5);
      } else {
        it->tipAngle = std::min(1.48, it->tipAngle + h * (1.25 - hSpd * 0.45));
      }
      it->wobblePhase += h * std::max(2.5, it->rollSpin * 0.65);
      const double wob = std::sin(it->wobblePhase) * std::min(0.22, 0.06 + 0.18 * (1.0 - std::min(1.0, hSpd / 6.0)));
      it->obj->rotation.y = it->rollYaw;
      it->obj->rotation.x += it->rollSpin * h;
      it->obj->rotation.z = it->tipAngle + wob;
    } else {
      // Tumbling body panel / bumper / door / fender shard with multi-bounce restitution & sliding sparks!
      if (it->obj->position.y < gy + it->radius) {
        it->obj->position.y = gy + it->radius;
        if (it->vel.y < -0.55) {
          if (it->vel.y < -1.15 && it->bounces < 4) {
            spawnSparks(Vector3(it->obj->position.x, gy + 0.03, it->obj->position.z), Vector3(0, -1, 0), 5);
          }
          it->vel.y = -it->vel.y * 0.38;
          it->bounces++;
          it->angVel.x += randSym(rng_) * 1.8;
          it->angVel.z += randSym(rng_) * 1.8;
        } else {
          it->vel.y = 0.0;
          // High-speed asphalt slide emits metallic grinding sparks!
          if (hSpd > 2.6) {
            it->slideSparkAccum += h * std::min(18.0, hSpd * 2.2);
            if (it->slideSparkAccum >= 1.0) {
              const int cnt = std::min(4, static_cast<int>(it->slideSparkAccum));
              it->slideSparkAccum -= static_cast<double>(cnt);
              spawnSparks(Vector3(it->obj->position.x, gy + 0.025, it->obj->position.z), Vector3(0, -1, 0), cnt);
            }
          }
        }
        // Smooth kinetic asphalt friction slide (exp decay allows realistic high-speed scatter!)
        const double damp = std::exp(-2.4 * h);
        it->vel.x *= damp;
        it->vel.z *= damp;
        it->angVel.multiplyScalar(std::exp(-3.2 * h));
      }
      it->obj->rotation.x += it->angVel.x * h;
      it->obj->rotation.y += it->angVel.y * h;
      it->obj->rotation.z += it->angVel.z * h;
    }
    ++it;
  }

  // 9. Update sparks, glass shards, steam/smoke clouds, and fluid splashes
  for (auto it = particles_.begin(); it != particles_.end();) {
    it->life -= h;
    if (it->life <= 0.0) {
      worldGroup->remove(it->obj);
      it = particles_.erase(it);
      continue;
    }
    if (it->gravity) it->vel.y -= 9.81 * h;
    it->obj->position.x += it->vel.x * h;
    it->obj->position.y += it->vel.y * h;
    it->obj->position.z += it->vel.z * h;

    const double age = clamp01(1.0 - it->life / std::max(0.05, it->maxLife));
    if (it->kind == ParticleKind::Spark) {
      double gy = carWorldPos.y;
      if (heightAt) {
        const double s = heightAt(it->obj->position.x, it->obj->position.z);
        if (std::isfinite(s)) gy = s;
      }
      if (it->obj->position.y < gy + 0.025) {
        it->obj->position.y = gy + 0.025;
        if (it->vel.y < -0.4) it->vel.y = -it->vel.y * 0.42;
        else it->vel.y = 0.0;
        it->vel.x *= std::max(0.0, 1.0 - 2.2 * h);
        it->vel.z *= std::max(0.0, 1.0 - 2.2 * h);
      }
      const double spd = it->vel.length();
      const double streakLen = std::clamp(spd * 0.048 * it->baseScale * (1.0 - age * 0.45), 0.10, 0.72);
      const double thick = std::max(0.35, 1.0 - age * 0.55);
      it->obj->scale.set(thick, thick, streakLen);
      if (spd > 0.15) {
        it->obj->lookAt(it->obj->position.x + it->vel.x, it->obj->position.y + it->vel.y, it->obj->position.z + it->vel.z);
      }
      if (it->mat) it->mat->opacity = it->baseOpacity * std::pow(1.0 - age, 0.85);
    } else if (it->kind == ParticleKind::Smoke) {
      it->vel.x *= std::max(0.0, 1.0 - 0.55 * h);
      it->vel.z *= std::max(0.0, 1.0 - 0.55 * h);
      const double sc = it->baseScale * (1.0 + age * it->grow);
      it->obj->scale.set(sc, sc, 1.0);
      if (it->mat) {
        it->mat->rotation += it->spin * h;
        const double fadeIn = std::min(1.0, age / 0.14);
        const double fadeOut = std::pow(1.0 - age, 1.35);
        it->mat->opacity = it->baseOpacity * fadeIn * fadeOut;
      }
    } else if (it->kind == ParticleKind::Splash) {
      const double sc = it->baseScale * (1.0 + age * it->grow);
      it->obj->scale.set(sc, sc, 1.0);
      if (it->mat) {
        it->mat->rotation += it->spin * h;
        it->mat->opacity = it->baseOpacity * (1.0 - age);
      }
    } else if (it->kind == ParticleKind::Glass) {
      double gy = carWorldPos.y;
      if (heightAt) {
        const double s = heightAt(it->obj->position.x, it->obj->position.z);
        if (std::isfinite(s)) gy = s;
      }
      if (it->obj->position.y < gy + 0.006) {
        it->obj->position.y = gy + 0.006;
        it->vel.set(it->vel.x * 0.35, 0.0, it->vel.z * 0.35);
        it->spin *= 0.15;
      } else {
        it->obj->rotation.x += it->spin * h;
        it->obj->rotation.y += it->spin * 0.7 * h;
      }
    }
    ++it;
  }
}

void VehicleDamageRig::repair() {
  // 1. Restore exact factory JBeam chassis cage
  jbeam_.reset();

  // 2. Restore exact bitwise original GLB/procedural vertex positions, normals & materials
  for (MeshTrack& tr : tracks_) {
    auto m = tr.mesh.lock();
    if (tr.geom) {
      if (AttrPtr pos = tr.geom->getAttribute("position"); pos && tr.restPos && pos->length() == tr.restPos->length()) {
        for (size_t i = 0; i < pos->length(); i++) pos->put(i, tr.restPos->at(i));
        pos->needsUpdate();
      }
      if (AttrPtr nor = tr.geom->getAttribute("normal"); nor && tr.restNor && nor->length() == tr.restNor->length()) {
        for (size_t i = 0; i < nor->length(); i++) nor->put(i, tr.restNor->at(i));
        nor->needsUpdate();
      }
      if (tr.scuffReady) {
        if (tr.hadOrigColor && tr.restCol) {
          if (AttrPtr col = tr.geom->getAttribute("color"); col && col->length() == tr.restCol->length()) {
            for (size_t i = 0; i < col->length(); i++) col->put(i, tr.restCol->at(i));
            col->needsUpdate();
          }
        } else {
          tr.geom->deleteAttribute("color");
        }
      }
      tr.geom->computeBoundingSphere();
    }
    if (m && tr.scuffReady) {
      if (tr.origMat) m->material = tr.origMat;
      if (!tr.origMats.empty()) m->materials = tr.origMats;
    }
    tr.scuffReady = false;
  }
  for (const RigidPartTrack& rp : rigidParts_) {
    if (auto o = rp.obj.lock()) {
      o->position.copy(rp.restPos);
      o->rotation.set(rp.restRot.x, rp.restRot.y, rp.restRot.z);
    }
  }

  // 3. Clear all tumbling debris, sparks, steam, glass & fluid puddles
  for (const auto& d : debris_)
    if (d.obj) worldGroup->remove(d.obj);
  debris_.clear();
  for (const auto& p : particles_)
    if (p.obj) worldGroup->remove(p.obj);
  particles_.clear();
  for (const auto& pd : puddles_)
    if (pd.mesh) worldGroup->remove(pd.mesh);
  puddles_.clear();

  airbagDeployed_ = false;
  if (cabinCrushed_ && target_) target_->setCrewCrushed(false);
  cabinCrushed_ = false;
  airbagInflate_ = 0.0;
  airbagAge_ = 0.0;
  if (airbagGroup_) {
    airbagGroup_->visible = false;
    airbagGroup_->scale.set(1.0, 1.0, 1.0);
    airbagGroup_->position.copy(airbagRestPos_);
  }

  impactHistory_.clear();
  for (PanelState& ps : panels_) ps = PanelState{};
  detachedWheels_.fill(false);
  lampShatterSpawned_.fill(false);
  radiatorBurstSpawned_ = false;
  oilBurstSpawned_ = false;
  frontTrimSpawned_ = false;
  rearTrimSpawned_ = false;
  lastImpactSpeed_ = 0.0;
  hasPrevCarPos_ = false;
  estCarVel_.set(0, 0, 0);
  totalDisp_ = 0.0;
  maxDisp_ = 0.0;
  steamAccum_ = 0.0;
  puddleAccum_ = 0.0;
  rimSparkAccum_ = 0.0;

  if (crackOverlay_) crackOverlay_->visible = false;
  updateInternalsFromJBeam();

  // 4. Restore all hidden/dangling panels, bent/detached wheels, mirrors & killed corner lamps on GLB
  if (ExpVehicleRig* rig = resolveExpRig()) {
    rig->clearDamage();
  }
  if (auto* pc = dynamic_cast<PlayerCar*>(target_)) {
    for (const auto& wg : pc->exterior.wheels) {
      if (!wg) continue;
      wg->visible = !pc->exterior.experimentalActive() && !pc->exterior.primitive();
      wg->rotation.z = 0.0;
      wg->rotation.y = 0.0;
    }
  }
}

}  // namespace fs
