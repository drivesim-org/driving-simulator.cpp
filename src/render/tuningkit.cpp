// SPDX-License-Identifier: AGPL-3.0-only
#include "render/tuningkit.h"

#include "render/partmodels.h"
#include "render/partmount.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

#include "core/geom.h"
#include "engine/geometries.h"
#include "platform/canvas.h"
#include "render/car.h"
#include "render/expvehicle.h"
#include "render/skinmat.h"

namespace fs {

namespace {

std::string toLowerCopy(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

/** High-contrast fine-pitch procedural 2x2 diagonal twill carbon-fiber weave texture (128x128). */
TexturePtr carbonTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  Canvas cv(128, 128);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#12151a");
  g.fillRect(0, 0, 128, 128);
  // Crisp 4px pitch 2x2 twill weave (2x finer base frequency -> zero blocky squares!)
  for (int y = 0; y < 128; y += 4) {
    for (int x = 0; x < 128; x += 4) {
      const int phase = ((x / 4) + (y / 4)) & 3;
      if (phase == 0 || phase == 1) {
        g.fillStyle("#292f38");
        g.fillRect(x, y, 3, 2);
        g.fillStyle("#1c2027");
        g.fillRect(x, y + 2, 3, 2);
      } else {
        g.fillStyle("#21262e");
        g.fillRect(x, y, 2, 3);
        g.fillStyle("#313842");
        g.fillRect(x + 2, y, 2, 3);
      }
    }
  }
  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->wrapS = tex->wrapT = Wrapping::Repeat;
  tex->anisotropy = 8;
  return tex;
}

/** High-resolution 256x256 cross-drilled and J-hook slotted performance brake rotor texture. */
TexturePtr brakeRotorTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 256;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#8a929c");
  g.fillRect(0, 0, S, S);
  const double cx = S * 0.5, cy = S * 0.5;

  // Fine concentric brushed pad-swept grooves
  g.strokeStyle("rgba(235,240,248,0.34)");
  g.lineWidth(1.5);
  for (int r = 52; r <= 120; r += 5) {
    g.beginPath();
    g.arc(cx, cy, r, 0, PI * 2.0);
    g.stroke();
  }
  // Anodized dark-gunmetal aluminum central rotor hat + floating bobbins
  g.fillStyle("#2a2f36");
  g.beginPath();
  g.arc(cx, cy, 48.0, 0, PI * 2.0);
  g.fill();
  g.strokeStyle("#505862");
  g.lineWidth(3.0);
  g.beginPath();
  g.arc(cx, cy, 47.0, 0, PI * 2.0);
  g.stroke();
  g.fillStyle("#c8a23c");
  for (int b = 0; b < 10; b++) {
    const double a = (static_cast<double>(b) / 10.0) * PI * 2.0;
    g.beginPath();
    g.arc(cx + std::cos(a) * 43.0, cy + std::sin(a) * 43.0, 3.0, 0, PI * 2.0);
    g.fill();
  }

  // Curved cooling slots alternating with spiral cross-drilled perforation arrays
  g.strokeStyle("#1d2128");
  g.lineWidth(3.2);
  for (int sl = 0; sl < 8; sl++) {
    const double a0 = (static_cast<double>(sl) / 8.0) * PI * 2.0;
    g.beginPath();
    g.moveTo(cx + std::cos(a0) * 58.0, cy + std::sin(a0) * 58.0);
    g.lineTo(cx + std::cos(a0 + 0.24) * 116.0, cy + std::sin(a0 + 0.24) * 116.0);
    g.stroke();
  }
  g.fillStyle("#15181e");
  for (int arm = 0; arm < 8; arm++) {
    const double baseA = ((static_cast<double>(arm) + 0.5) / 8.0) * PI * 2.0;
    for (int k = 0; k < 4; k++) {
      const double rad = 62.0 + k * 16.0;
      const double a = baseA + k * 0.095;
      g.beginPath();
      g.arc(cx + std::cos(a) * rad, cy + std::sin(a) * rad, 3.4, 0, PI * 2.0);
      g.fill();
    }
  }

  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->anisotropy = 8;
  return tex;
}

/** Fiery cherry-red thermal glow annular texture for hot brake rotors under heavy braking. */
TexturePtr brakeGlowTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 128;
  std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 0);
  for (int y = 0; y < S; y++) {
    const double v = (y + 0.5) / S * 2.0 - 1.0;
    for (int x = 0; x < S; x++) {
      const double u = (x + 0.5) / S * 2.0 - 1.0;
      const double r = std::hypot(u, v);
      // Annular friction-band glow (r in 0.42 .. 0.98), hottest near mid-band r ~ 0.72
      double ring = 0.0;
      if (r > 0.38 && r < 1.0) {
        const double band = std::exp(-std::pow((r - 0.72) / 0.24, 2.0));
        const double edgeFade = std::clamp((1.0 - r) * 8.0, 0.0, 1.0) * std::clamp((r - 0.38) * 9.0, 0.0, 1.0);
        ring = band * edgeFade;
      }
      const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
      px[i + 0] = 255;
      px[i + 1] = static_cast<uint8_t>(std::clamp(std::lround((0.18 + 0.48 * ring) * 255.0), 0l, 255l));
      px[i + 2] = static_cast<uint8_t>(std::clamp(std::lround((0.02 + 0.12 * ring * ring) * 255.0), 0l, 255l));
      px[i + 3] = static_cast<uint8_t>(std::clamp(std::lround(ring * 255.0), 0l, 255l));
    }
  }
  tex = dataTexture(std::move(px), S, S);
  tex->minFilter = Filter::Linear;
  tex->magFilter = Filter::Linear;
  tex->srgb = true;
  tex->needsUpdate();
  return tex;
}

MaterialPtr makePbrMat(int hex, double roughness, double metallic, const TexturePtr& map = nullptr, Side side = Side::Front) {
  MaterialParams mp;
  mp.color = Color(hex);
  mp.map = map;
  mp.side = side;
  return skinmat::make(mp, [roughness, metallic] {
    skinmat::Maps m;
    m.roughness = roughness;
    m.metallic = metallic;
    m.allowNoMap = true;
    return m;
  });
}

// ----------------------------------------------------------------------------- Exact GLB surface prober (zero floating/clipping!)

struct BodyProfile {
  double width = 1.75;
  double hw = 0.875;
  double minY = 0.0;
  double bodyH = 1.46;
  double zFront = -2.35;
  double zRear = 2.38;
  // Measured or estimated key attachment anchors
  double trunkTopY = 0.945;
  double trunkEdgeZ = 2.26;
  double trunkHalfW = 0.63;
  double rearValanceY = 0.21;
  double rearValanceZ = 2.35;
  double frontLipY = 0.18;
  double frontNoseZ = -2.35;
  double sillBottomY = 0.165;
  double sillOuterX = 0.855;
  double fenderFrontX = 0.865;
  double fenderRearX = 0.872;
  /**
   * How far out the body's skin stands round each wheel arch (|x|, m), at ARCH_SAMPLES places from the arch's front
   * foot over its top to its rear foot.  A car narrows toward its nose and tail: an arch flare set at one distance
   * for its whole length stands off the wing where the body draws in.
   */
  static constexpr int ARCH_SAMPLES = 27;
  static constexpr double ARCH_A0 = -0.06 * PI;
  static constexpr double ARCH_A1 = 1.06 * PI;
  std::array<std::array<double, ARCH_SAMPLES>, 4> archX{};
  /** … and the same a hand's breadth further up the wing, where the flare's upper edge lies: a body leans in as it rises */
  std::array<std::array<double, ARCH_SAMPLES>, 4> archTopX{};
  /** how far beyond the tyre the flare's lower and upper edge lie (m) */
  static constexpr double FLARE_INNER = 0.036;
  static constexpr double FLARE_BAND = 0.082;
  bool probed = false;
};

BodyProfile probeBodyProfile(ExpVehicleRig* rig, bool expActive, const CarDims& d, const CarShell& sh,
                             const std::array<double, 4>& wheelRestZ, const std::array<double, 4>& wheelRestR) {
  BodyProfile p;
  Vector3 bMin, bMax;
  const bool hasGlbBounds = expActive && rig && rig->localBounds(bMin, bMax);
  p.width = hasGlbBounds ? std::max(1.35, bMax.x - bMin.x) : d.width;
  p.hw = p.width * 0.5;
  p.minY = hasGlbBounds ? bMin.y : 0.0;
  p.bodyH = hasGlbBounds ? std::min(bMax.y - bMin.y, d.height * 1.04) : d.height;
  p.zFront = hasGlbBounds ? bMin.z : sh.zFront;
  p.zRear = hasGlbBounds ? bMax.z : sh.zRear;

  // Reasonable defaults for procedural vehicles
  p.trunkTopY = p.minY + p.bodyH * 0.645;
  p.trunkEdgeZ = p.zRear - 0.12;
  p.trunkHalfW = p.hw * 0.72;
  p.rearValanceY = p.minY + 0.21;
  p.rearValanceZ = p.zRear - 0.03;
  p.frontLipY = p.minY + 0.18;
  p.frontNoseZ = p.zFront;
  p.sillBottomY = p.minY + 0.165;
  p.sillOuterX = p.hw - 0.025;
  p.fenderFrontX = p.hw - 0.020;
  p.fenderRearX = p.hw - 0.015;
  for (int i = 0; i < 4; i++) {
    p.archX[static_cast<size_t>(i)].fill(i < 2 ? p.fenderFrontX : p.fenderRearX);
    p.archTopX[static_cast<size_t>(i)].fill(i < 2 ? p.fenderFrontX : p.fenderRearX);
  }

  if (!expActive || !rig || !rig->holder) return p;
  // (the body's triangles round the wheel arches, for measuring its skin there: 9 numbers each – three corners)
  std::array<std::vector<float>, 4> archTris;

  // Probe live GLB geometry in holder-local space (with ride offset temporarily zeroed by caller!)
  rig->holder->updateMatrixWorld(true);
  Matrix4 invHolder = rig->holder->matrixWorld.clone().invert();

  double bestTrunkY = -1e9, bestTrunkEdgeZ = -1e9, bestTrunkW = 0.0;
  bool gotTrunk = false;
  double bestRearY = 1e9, bestRearZ = -1e9;
  bool gotRear = false;
  double bestFrontY = 1e9, bestFrontZ = 1e9;
  bool gotFront = false;
  double bestSillY = 1e9, bestSillX = 0.0;
  bool gotSill = false;
  double bestFenderFX = 0.0, bestFenderRX = 0.0;

  rig->holder->traverse([&](Object3D& obj) {
    if (obj.type != ObjectType::Mesh) return;
    const std::string nl = toLowerCopy(obj.name);
    if (nl.find("wheel") != std::string::npos || nl.find("tire") != std::string::npos ||
        nl.find("rim") != std::string::npos || nl.find("spoke") != std::string::npos ||
        nl.find("mirror") != std::string::npos || nl.find("roofsign") != std::string::npos ||
        nl.find("beacon") != std::string::npos || nl.find("decal") != std::string::npos) {
      return;
    }
    auto* mesh = static_cast<Mesh*>(&obj);
    if (!mesh->geometry) return;
    const AttrPtr posAttr = mesh->geometry->getAttribute("position");
    if (!posAttr) return;
    const size_t cnt = posAttr->count();
    if (cnt == 0) return;

    Matrix4 rel = invHolder.clone().multiply(mesh->matrixWorld);
    const bool isTrunkMesh = (nl.find("trunk_lid_outer") != std::string::npos || nl.find("trunk") != std::string::npos);

    for (size_t i = 0; i < cnt; i++) {
      Vector3 v(posAttr->f32[i * 3 + 0], posAttr->f32[i * 3 + 1], posAttr->f32[i * 3 + 2]);
      v.applyMatrix4(rel);
      const double ax = std::abs(v.x);
      const double y = v.y;
      const double z = v.z;

      // 1. Trunk lid top trailing deck (sedan)
      if ((isTrunkMesh || (z > p.zRear - 0.55 && y > p.minY + p.bodyH * 0.52 && y < p.minY + p.bodyH * 0.72)) &&
          ax < p.hw * 0.74 && z > p.zRear - 0.42 && z < p.zRear - 0.04) {
        if (ax < 0.45 && z > p.zRear - 0.34) {
          if (y > bestTrunkY) bestTrunkY = y;
          if (y > p.minY + p.bodyH * 0.58 && z > bestTrunkEdgeZ) bestTrunkEdgeZ = z;
          gotTrunk = true;
        }
        if (y > p.minY + p.bodyH * 0.58) bestTrunkW = std::max(bestTrunkW, ax);
      }

      // 2. Rear bumper lower valance (sample strictly at lower skirt height y < 0.275 so we never latch onto upper bumper bulge!)
      if (ax < p.hw * 0.56 && z > p.zRear - 0.42 && y >= p.minY + 0.10 && y < p.minY + 0.36) {
        bestRearY = std::min(bestRearY, y);
        if (ax < 0.36 && y < p.minY + 0.275) bestRearZ = std::max(bestRearZ, z);
        gotRear = true;
      }

      // 3. Front bumper lower lip
      if (ax < p.hw * 0.65 && z < p.zFront + 0.34 && y >= p.minY + 0.08 && y < p.minY + 0.36) {
        bestFrontY = std::min(bestFrontY, y);
        if (y < p.minY + 0.34) bestFrontZ = std::min(bestFrontZ, z);
        gotFront = true;
      }

      // 4. Side rocker sill between axles
      if (std::abs(z) < 0.65 && y >= p.minY + 0.11 && y <= p.minY + 0.34 && ax > p.hw * 0.70) {
        bestSillY = std::min(bestSillY, y);
        bestSillX = std::max(bestSillX, ax);
        gotSill = true;
      }

      // 5. Outer fender sheetmetal right around front & rear wheel arches
      if (y >= p.minY + 0.38 && y <= p.minY + 0.74 && ax > p.hw * 0.72 && ax < p.hw + 0.04) {
        if (std::abs(z - wheelRestZ[0]) < 0.32) bestFenderFX = std::max(bestFenderFX, ax);
        if (std::abs(z - wheelRestZ[2]) < 0.32) bestFenderRX = std::max(bestFenderRX, ax);
      }
    }

    // 6. The triangles of the skin round each wheel arch
    const AttrPtr index = mesh->geometry->index;
    const size_t triCount = (index ? index->count() : cnt) / 3;
    for (size_t t = 0; t < triCount; t++) {
      Vector3 c[3];
      bool finite = true;
      for (int k = 0; k < 3; k++) {
        const size_t vi = index ? static_cast<size_t>(index->getX(t * 3 + static_cast<size_t>(k))) : t * 3 + static_cast<size_t>(k);
        if (vi >= cnt) {
          finite = false;
          break;
        }
        c[k].set(posAttr->f32[vi * 3 + 0], posAttr->f32[vi * 3 + 1], posAttr->f32[vi * 3 + 2]).applyMatrix4(rel);
        if (!std::isfinite(c[k].x) || !std::isfinite(c[k].y) || !std::isfinite(c[k].z)) finite = false;
      }
      if (!finite) continue;
      const double axMax = std::max({std::abs(c[0].x), std::abs(c[1].x), std::abs(c[2].x)});
      if (axMax < p.hw * 0.55 || axMax > p.hw + 0.04) continue;
      const double xMid = (c[0].x + c[1].x + c[2].x) / 3.0;
      const double z0 = std::min({c[0].z, c[1].z, c[2].z}), z1 = std::max({c[0].z, c[1].z, c[2].z});
      const double y0 = std::min({c[0].y, c[1].y, c[2].y}), y1 = std::max({c[0].y, c[1].y, c[2].y});
      for (int w = (xMid < 0.0 ? 0 : 1); w < 4; w += 2) {
        const size_t wi = static_cast<size_t>(w);
        const double reach = wheelRestR[wi] + 0.24;
        if (z1 < wheelRestZ[wi] - reach || z0 > wheelRestZ[wi] + reach) continue;
        if (y1 < p.minY + 0.08 || y0 > p.minY + wheelRestR[wi] + reach) continue;
        for (int k = 0; k < 3; k++) {
          archTris[wi].push_back(static_cast<float>(c[k].x));
          archTris[wi].push_back(static_cast<float>(c[k].y));
          archTris[wi].push_back(static_cast<float>(c[k].z));
        }
      }
    }
  });

  if (gotTrunk && bestTrunkY > p.minY + 0.60) {
    p.trunkTopY = bestTrunkY;
    if (bestTrunkEdgeZ > p.zRear - 0.45) p.trunkEdgeZ = bestTrunkEdgeZ;
    if (bestTrunkW > 0.40) p.trunkHalfW = std::min(bestTrunkW, p.hw * 0.78);
  }
  if (gotRear && bestRearY < p.minY + 0.38) {
    p.rearValanceY = bestRearY;
    // Clamp cleanly to the recessed lower valance skirt (never flush with the upper bumper protrusion!)
    if (bestRearZ > p.zRear - 0.36) {
      p.rearValanceZ = std::min(bestRearZ, p.zRear - 0.085);
    } else {
      p.rearValanceZ = p.zRear - 0.115;
    }
  }
  if (gotFront && bestFrontY < p.minY + 0.35) {
    p.frontLipY = bestFrontY;
    if (bestFrontZ < p.zFront + 0.25) p.frontNoseZ = bestFrontZ;
  }
  if (gotSill && bestSillY < p.minY + 0.32) {
    p.sillBottomY = bestSillY;
    if (bestSillX > 0.55) p.sillOuterX = bestSillX;
  }
  if (bestFenderFX > 0.55) p.fenderFrontX = bestFenderFX;
  if (bestFenderRX > 0.55) p.fenderRearX = bestFenderRX;
  // the arches' contours: looking along the car's cross axis at each place of an arch, the outermost skin that is
  // met – near the arch's lip, and where the flare's upper edge will lie.  Where nothing is met (below a bumper's
  // end), between the places beside it; never further out than the wing at the wheel.
  for (int w = 0; w < 4; w++) {
    const size_t wi = static_cast<size_t>(w);
    const double wing = w < 2 ? p.fenderFrontX : p.fenderRearX;
    constexpr int N = BodyProfile::ARCH_SAMPLES;
    const std::vector<float>& tris = archTris[wi];
    // the skin's |x| on the line through (y, z), or 0
    const auto skinAt = [&](double y, double z) {
      double best = 0.0;
      for (size_t t = 0; t + 8 < tris.size(); t += 9) {
        const double ay = tris[t + 1], az = tris[t + 2], by = tris[t + 4], bz = tris[t + 5], cy = tris[t + 7], cz = tris[t + 8];
        const double den = (by - ay) * (cz - az) - (cy - ay) * (bz - az);
        if (std::abs(den) < 1e-10) continue;
        const double u = ((y - ay) * (cz - az) - (cy - ay) * (z - az)) / den;
        const double v = ((by - ay) * (z - az) - (y - ay) * (bz - az)) / den;
        if (u < -1e-4 || v < -1e-4 || u + v > 1.0001) continue;
        const double x = tris[t] + u * (tris[t + 3] - tris[t]) + v * (tris[t + 6] - tris[t]);
        best = std::max(best, std::abs(x));
      }
      return best;
    };
    const auto fill = [&](std::array<double, N>& seen, std::array<double, N>& out) {
      // (a line that slipped past the skin's edge and met something inside the body is no measure of the skin:
      // what lies far from the middle one of all is left out)
      std::vector<double> sorted;
      for (int k = 0; k < N; k++)
        if (seen[static_cast<size_t>(k)] > 0.5) sorted.push_back(seen[static_cast<size_t>(k)]);
      if (sorted.size() < 4) {
        out.fill(wing);
        return;
      }
      std::sort(sorted.begin(), sorted.end());
      const double mid = sorted[sorted.size() / 2];
      for (int k = 0; k < N; k++)
        if (std::abs(seen[static_cast<size_t>(k)] - mid) > 0.07) seen[static_cast<size_t>(k)] = 0.0;
      std::array<double, N> x{};
      for (int k = 0; k < N; k++) {
        if (seen[static_cast<size_t>(k)] > 0.5) {
          x[static_cast<size_t>(k)] = seen[static_cast<size_t>(k)];
          continue;
        }
        int a = k - 1, b = k + 1;
        while (a >= 0 && seen[static_cast<size_t>(a)] <= 0.5) a--;
        while (b < N && seen[static_cast<size_t>(b)] <= 0.5) b++;
        if (a < 0) x[static_cast<size_t>(k)] = seen[static_cast<size_t>(b)];
        else if (b >= N) x[static_cast<size_t>(k)] = seen[static_cast<size_t>(a)];
        else {
          const double t = static_cast<double>(k - a) / static_cast<double>(b - a);
          x[static_cast<size_t>(k)] = seen[static_cast<size_t>(a)] * (1.0 - t) + seen[static_cast<size_t>(b)] * t;
        }
      }
      // (one place standing out of line with both its neighbours – a rubbing strip's end – is taken from them)
      for (int k = 0; k < N; k++) {
        const double l = x[static_cast<size_t>(std::max(0, k - 1))], m = x[static_cast<size_t>(k)], r = x[static_cast<size_t>(std::min(N - 1, k + 1))];
        const double med = std::max(std::min(l, m), std::min(std::max(l, m), r));
        out[static_cast<size_t>(k)] = std::clamp(med, wing - 0.25, wing + 0.005);
      }
    };
    std::array<double, N> lip{}, top{};
    const double cy = p.minY + wheelRestR[wi] + 0.014;
    for (int k = 0; k < N; k++) {
      const double ang = BodyProfile::ARCH_A0 + (BodyProfile::ARCH_A1 - BodyProfile::ARCH_A0) * (static_cast<double>(k) / (N - 1));
      const double cs = std::cos(ang), sn = std::sin(ang);
      const double rTop = wheelRestR[wi] + BodyProfile::FLARE_INNER + BodyProfile::FLARE_BAND;
      top[static_cast<size_t>(k)] = skinAt(cy + sn * rTop, wheelRestZ[wi] - cs * rTop);
      // (the lip: the outermost of the skin over the flare's lower half – the wheel opening itself has no skin)
      for (const double f : {0.25, 0.45, 0.65}) {
        const double r = wheelRestR[wi] + BodyProfile::FLARE_INNER + BodyProfile::FLARE_BAND * f;
        lip[static_cast<size_t>(k)] = std::max(lip[static_cast<size_t>(k)], skinAt(cy + sn * r, wheelRestZ[wi] - cs * r));
      }
    }
    fill(lip, p.archX[wi]);
    fill(top, p.archTopX[wi]);
    // (the upper edge never stands further out than the lip below it)
    for (int k = 0; k < N; k++) p.archTopX[wi][static_cast<size_t>(k)] = std::min(p.archTopX[wi][static_cast<size_t>(k)], p.archX[wi][static_cast<size_t>(k)]);
  }
  p.probed = true;
  return p;
}

// ----------------------------------------------------------------------------- Sculpted motorsport 3D geometries

/** Sculpted cambered carbon-fiber NACA airfoil blade for GT Wing (span along X, chord along Z). */
GeometryPtr makeGtWingBladeGeo(double spanW, double chord, double thick, double camber, double archLift) {
  constexpr int SPAN_SEG = 16;
  constexpr int PROF_SEG = 20;
  // Build closed cambered airfoil cross-section in (zLocal, yLocal), zLocal in [-0.45*chord .. +0.55*chord]
  std::vector<Vector2> prof;
  prof.reserve(PROF_SEG);
  for (int i = 0; i < PROF_SEG; i++) {
    const double a = (static_cast<double>(i) / PROF_SEG) * 2.0 * PI;
    // Cosine-clustered X along chord: u = 0 at leading edge (-Z), u = 1 at trailing edge (+Z)
    const double u = 0.5 * (1.0 - std::cos(a));
    const double side = (i <= PROF_SEG / 2) ? 1.0 : -1.0;  // upper vs lower surface
    // NACA 4-digit thickness distribution (thickest at 30% chord)
    const double yt = 5.0 * thick *
                      (0.2969 * std::sqrt(std::max(0.0, u)) - 0.1260 * u - 0.3516 * u * u + 0.2843 * u * u * u - 0.1015 * u * u * u * u);
    // Inverted downforce camber (concave underside, upward trailing kick + crisp Gurney kick at u > 0.92)
    const double yc = camber * (u * u * 1.45 - 0.45 * u) + (u > 0.92 && side > 0 ? 0.012 * (u - 0.92) / 0.08 : 0.0);
    const double zLoc = (u - 0.45) * chord;
    const double yLoc = yc + side * yt;
    prof.emplace_back(zLoc, yLoc);
  }

  std::vector<float> pos, uv;
  std::vector<uint32_t> idx;
  for (int s = 0; s <= SPAN_SEG; s++) {
    const double fs = static_cast<double>(s) / SPAN_SEG;  // 0..1
    const double x = (fs - 0.5) * spanW;
    const double absN = std::abs(fs * 2.0 - 1.0);  // 0 at center, 1 at tips
    // Subtle DTM central dip + gentle outer-tip rise & backward sweep
    const double yArc = archLift * (absN * absN - 0.35);
    const double zSweep = 0.025 * absN * absN;
    const double chordScale = 1.0 - 0.08 * absN * absN;
    for (int k = 0; k <= PROF_SEG; k++) {
      const Vector2& pt = prof[static_cast<size_t>(k % PROF_SEG)];
      pos.insert(pos.end(), {static_cast<float>(x), static_cast<float>(pt.y + yArc), static_cast<float>(pt.x * chordScale + zSweep)});
      uv.insert(uv.end(), {static_cast<float>(fs * 16.0), static_cast<float>(static_cast<double>(k) / PROF_SEG * 5.0)});
    }
  }
  const int stride = PROF_SEG + 1;
  for (int s = 0; s < SPAN_SEG; s++) {
    for (int k = 0; k < PROF_SEG; k++) {
      const uint32_t a = static_cast<uint32_t>(s * stride + k);
      const uint32_t b = a + static_cast<uint32_t>(stride);
      idx.insert(idx.end(), {a, b, a + 1, a + 1, b, b + 1});
    }
  }

  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("uv", attr(std::move(uv), 2));
  g->setIndex(idx);
  g->computeVertexNormals();
  g->computeBoundingSphere();
  return g;
}

/** Scale geometry UVs cleanly so 2x2 twill carbon weave has realistic ~4 mm pitch on extruded parts. */
void scaleGeometryUv(const GeometryPtr& g, float factor) {
  if (!g) return;
  if (AttrPtr uv = g->getAttribute("uv")) {
    for (float& v : uv->f32) v *= factor;
    uv->needsUpdate();
  }
}

/** Chamfered aerodynamic carbon GT-wing endplate (8-vertex rounded-corner motorsport profile + fine carbon UV). */
GeometryPtr makeGtWingEndplateGeo(double lengthZ, double heightY, double thickX) {
  Shape sh;
  sh.moveTo(-lengthZ * 0.46, -heightY * 0.32);
  sh.lineTo(-lengthZ * 0.34, -heightY * 0.44);
  sh.lineTo(lengthZ * 0.36, -heightY * 0.48);
  sh.lineTo(lengthZ * 0.48, -heightY * 0.34);
  sh.lineTo(lengthZ * 0.52, heightY * 0.36);
  sh.lineTo(lengthZ * 0.40, heightY * 0.50);
  sh.lineTo(-lengthZ * 0.18, heightY * 0.50);
  sh.lineTo(-lengthZ * 0.48, heightY * 0.16);
  sh.closePath();
  GeometryPtr g = extrudeGeometry(sh, {.depth = thickX, .bevelEnabled = true, .bevelThickness = 0.0025, .bevelSize = 0.0025, .bevelSegments = 2});
  // Extrude is in XY with depth along +Z -> rotateY(-PI/2) maps X->-Z, Y->Y, Z->+X
  g->translate(0, 0, -thickX * 0.5);
  g->rotateY(-PI * 0.5);
  scaleGeometryUv(g, 28.0f);
  g->computeBoundingSphere();
  return g;
}

/** Thin CNC-machined swept aluminum airfoil upright pylon (~1.4 cm thick, DTM / GT3 swan-profile). */
GeometryPtr makeWingPylonGeo(double heightY, double baseChordZ, double topChordZ, double sweepBackZ, double thickX) {
  Shape sh;
  // Local X in shape becomes +Z rearward after rotateY(-PI/2) -> wait: rotateY(-PI/2) maps +X -> +Z, +Z -> -X!
  // Let's draw directly in (zCoord, yCoord): -baseChord/2 is front, +baseChord/2 is rear.
  sh.moveTo(-baseChordZ * 0.50, 0.0);
  sh.lineTo(baseChordZ * 0.50, 0.0);
  // Swept concave trailing edge up to wing underside
  sh.lineTo(sweepBackZ + topChordZ * 0.46, heightY * 0.52);
  sh.lineTo(sweepBackZ + topChordZ * 0.50, heightY);
  sh.lineTo(sweepBackZ - topChordZ * 0.50, heightY);
  // Swept leading edge curving cleanly backward from trunk mount
  sh.lineTo(sweepBackZ * 0.45 - baseChordZ * 0.38, heightY * 0.48);
  sh.closePath();
  GeometryPtr g = extrudeGeometry(sh, {.depth = thickX, .bevelEnabled = true, .bevelThickness = 0.002, .bevelSize = 0.002, .bevelSegments = 2});
  g->translate(0, 0, -thickX * 0.5);
  g->rotateY(-PI * 0.5);
  g->computeBoundingSphere();
  return g;
}

/** Flush curved OEM/ABT-molded lower rear valance skirt (tapered seamlessly into curved Passat bumper cheeks!). */
GeometryPtr makeCurvedValanceSkirtGeo(double halfW, double curveBack, double heightY, double depthZ) {
  constexpr int SEG = 20;
  std::vector<float> pos, uv;
  std::vector<uint32_t> idx;
  // 4-point cross-section wrapping cleanly from upper bumper recess -> outer molded valance lip -> underbody return
  const std::array<Vector2, 4> cs = {{
      {-depthZ, heightY},
      {0.0, heightY * 0.92},
      {-0.012, 0.0},
      {-depthZ, 0.010},
  }};
  constexpr int P = 4;
  for (int i = 0; i <= SEG; i++) {
    const double u = static_cast<double>(i) / SEG;
    const double t = u * 2.0 - 1.0;  // -1 .. +1
    const double x = t * halfW;
    // Matches the exact Passat B5 GP curved rear bumper planform (pulls forward smoothly toward corners!)
    const double zCurve = -curveBack * t * t;
    const double hTaper = 1.0 - 0.18 * t * t * t * t;
    for (int k = 0; k < P; k++) {
      const double y = cs[static_cast<size_t>(k)].y * hTaper;
      const double z = cs[static_cast<size_t>(k)].x + zCurve;
      pos.insert(pos.end(), {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)});
      uv.insert(uv.end(), {static_cast<float>(u * 8.0), static_cast<float>(static_cast<double>(k) / (P - 1))});
    }
  }
  for (int i = 0; i < SEG; i++) {
    for (int k = 0; k + 1 < P; k++) {
      const uint32_t a = static_cast<uint32_t>(i * P + k);
      const uint32_t b = a + static_cast<uint32_t>(P);
      idx.insert(idx.end(), {a, b, a + 1, a + 1, b, b + 1});
    }
  }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("uv", attr(std::move(uv), 2));
  g->setIndex(idx);
  g->computeVertexNormals();
  g->computeBoundingSphere();
  return g;
}

/** Sculpted curved OEM+ trunk lip/ducktail spoiler conforming cleanly to the Passat decklid curve. */
GeometryPtr makeLipSpoilerGeo(double spanW, double chord, double lipH, double curveBack) {
  constexpr int SPAN_SEG = 18;
  // Clean 6-point ducktail cross-section (bottom flush on trunk -> raised trailing ducktail lip)
  const std::array<Vector2, 6> prof = {{
      {-chord * 0.58, 0.000},
      {chord * 0.42, 0.000},
      {chord * 0.52, lipH * 0.85},
      {chord * 0.40, lipH * 1.00},
      {-chord * 0.18, lipH * 0.44},
      {-chord * 0.58, 0.010},
  }};
  constexpr int P = 6;
  std::vector<float> pos, uv;
  std::vector<uint32_t> idx;
  for (int s = 0; s <= SPAN_SEG; s++) {
    const double fs = static_cast<double>(s) / SPAN_SEG;
    const double xn = fs * 2.0 - 1.0;  // -1..+1
    const double x = xn * spanW * 0.5;
    const double taper = 1.0 - 0.34 * xn * xn * xn * xn;
    const double zCurve = -curveBack * xn * xn;
    const double yDrop = -0.012 * xn * xn;  // matches Passat trunk crown curvature
    for (int k = 0; k <= P; k++) {
      const Vector2& pt = prof[static_cast<size_t>(k % P)];
      pos.insert(pos.end(), {static_cast<float>(x), static_cast<float>(pt.y * taper + yDrop), static_cast<float>(pt.x * taper + zCurve)});
      uv.insert(uv.end(), {static_cast<float>(fs * 3.0), static_cast<float>(static_cast<double>(k) / P)});
    }
  }
  const int stride = P + 1;
  for (int s = 0; s < SPAN_SEG; s++) {
    for (int k = 0; k < P; k++) {
      const uint32_t a = static_cast<uint32_t>(s * stride + k);
      const uint32_t b = a + static_cast<uint32_t>(stride);
      idx.insert(idx.end(), {a, b, a + 1, a + 1, b, b + 1});
    }
  }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("uv", attr(std::move(uv), 2));
  g->setIndex(idx);
  g->computeVertexNormals();
  g->computeBoundingSphere();
  return g;
}

/**
 * Custom swept 3D widebody overfender flare hugging the wheel arch cleanly (zero donut look, zero gap!).
 * Built in local arch coordinates centered at the wheel hub (Y=0, Z=0), extending outward along `sideSign * +X`.
 */
GeometryPtr makeWidebodyFlareGeo(double sideSign, double innerR, double flareOut, double archBand,
                                 const std::array<double, BodyProfile::ARCH_SAMPLES>& skinX,
                                 const std::array<double, BodyProfile::ARCH_SAMPLES>& skinTopX) {
  constexpr int ANG_SEG = BodyProfile::ARCH_SAMPLES - 1;
  // Cross-section along radial + lateral (outX, radOffset):
  // 0: tucked cleanly inside fender metal -> 1: upper crease -> 2: outer widebody shoulder ->
  // 3: outer lip rim -> 4: rolled inner return -> 5: inner wheelhouse lip
  const std::array<Vector2, 6> cs = {{
      {-0.024, archBand},
      {flareOut * 0.42, archBand * 0.78},
      {flareOut * 0.96, archBand * 0.36},
      {flareOut * 1.00, 0.008},
      {flareOut * 0.68, -0.006},
      {-0.022, -0.006},
  }};
  constexpr int P = 6;
  std::vector<float> pos, uv;
  std::vector<uint32_t> idx;

  const double aStart = BodyProfile::ARCH_A0;
  const double aEnd = BodyProfile::ARCH_A1;
  for (int i = 0; i <= ANG_SEG; i++) {
    const double u = static_cast<double>(i) / ANG_SEG;
    const double ang = aStart + (aEnd - aStart) * u;
    // Smooth taper at front & rear feet so the flare melts cleanly into bumper & rocker skirt
    const double endBlend = std::sin(std::clamp(u, 0.0, 1.0) * PI);
    const double outScale = 0.28 + 0.72 * std::pow(endBlend, 0.45);
    const double c = std::cos(ang);
    const double s = std::sin(ang);
    for (int k = 0; k < P; k++) {
      // (from the body's skin at this place of the arch outward: the flare lies on the wing all the way round)
      // (its upper edge on the skin up there, a little into it; the shoulder and the lip from the skin at the lip)
      const double lipX = skinX[static_cast<size_t>(i)], topX = skinTopX[static_cast<size_t>(i)];
      const double baseX = k == 0 ? topX : (k == 1 ? 0.55 * topX + 0.45 * lipX : lipX);
      const double xLoc = sideSign * (baseX + (k == 0 ? cs[0].x : cs[static_cast<size_t>(k)].x * outScale));
      const double r = innerR + cs[static_cast<size_t>(k)].y * (0.72 + 0.28 * endBlend);
      const double yLoc = s * r;
      const double zLoc = -c * r;
      pos.insert(pos.end(), {static_cast<float>(xLoc), static_cast<float>(yLoc), static_cast<float>(zLoc)});
      uv.insert(uv.end(), {static_cast<float>(u * 3.0), static_cast<float>(static_cast<double>(k) / (P - 1))});
    }
  }
  for (int i = 0; i < ANG_SEG; i++) {
    for (int k = 0; k + 1 < P; k++) {
      const uint32_t a = static_cast<uint32_t>(i * P + k);
      const uint32_t b = a + static_cast<uint32_t>(P);
      if (sideSign > 0.0) {
        idx.insert(idx.end(), {a, b, a + 1, a + 1, b, b + 1});
      } else {
        idx.insert(idx.end(), {a, a + 1, b, a + 1, b + 1, b});
      }
    }
  }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("uv", attr(std::move(uv), 2));
  g->setIndex(idx);
  g->computeVertexNormals();
  g->computeBoundingSphere();
  return g;
}

/** Contoured curved carbon-fiber front aero splitter matching the Passat B5 GP rounded front bumper nose. */
GeometryPtr makeFrontSplitterGeo(double halfW, double depthRear, double protrudeFront, double thick) {
  // Shape in XZ (drawn in XY then rotated -90 deg around X -> +Y maps to -Z forward!)
  Shape sh;
  const int N = 20;
  // Curved front leading lip: protrudes cleanly forward at center, wraps snugly around bumper corners
  sh.moveTo(-halfW, -depthRear);
  for (int i = 0; i <= N; i++) {
    const double t = -1.0 + 2.0 * (static_cast<double>(i) / N);
    const double x = t * halfW;
    const double noseFwd = protrudeFront * (1.0 - 0.55 * t * t) - 0.14 * t * t * t * t;
    sh.lineTo(x, noseFwd);
  }
  sh.lineTo(halfW, -depthRear);
  sh.closePath();
  GeometryPtr g = extrudeGeometry(sh, {.depth = thick, .bevelEnabled = true, .bevelThickness = 0.003, .bevelSize = 0.003, .bevelSegments = 2});
  g->rotateX(-PI * 0.5);
  scaleGeometryUv(g, 20.0f);
  g->computeBoundingSphere();
  return g;
}

/** Tapered aerodynamic vertical diffuser strake (extruded fin blade). */
GeometryPtr makeDiffuserStrakeGeo(double depthZ, double heightY, double thickX) {
  Shape sh;
  sh.moveTo(-depthZ * 0.55, heightY * 0.42);
  sh.lineTo(depthZ * 0.46, heightY * 0.50);
  sh.lineTo(depthZ * 0.50, -heightY * 0.46);
  sh.lineTo(depthZ * 0.08, -heightY * 0.50);
  sh.lineTo(-depthZ * 0.55, -heightY * 0.05);
  sh.closePath();
  GeometryPtr g = extrudeGeometry(sh, {.depth = thickX, .bevelEnabled = true, .bevelThickness = 0.002, .bevelSize = 0.002, .bevelSegments = 1});
  g->translate(0, 0, -thickX * 0.5);
  g->rotateY(-PI * 0.5);
  scaleGeometryUv(g, 24.0f);
  g->computeBoundingSphere();
  return g;
}

/** Smooth rounded 18" low-profile sport tire (LatheGeometry around wheel spin axis X). */
GeometryPtr makeProfiledTyreGeo(double outerR, double rimR, double width) {
  const double hw = width * 0.5;
  const double swBulge = hw * 1.035;
  const double shR = outerR - (outerR - rimR) * 0.14;
  const double midR = 0.5 * (outerR + rimR);
  // Profile (radius from spin axis, axial offset along Y before rotateZ(PI/2))
  std::vector<Vector2> pts = {
      {rimR - 0.005, -hw * 0.92},
      {rimR + 0.008, -hw * 0.99},
      {midR, -swBulge},
      {shR, -hw * 0.96},
      {outerR - 0.005, -hw * 0.84},
      {outerR, -hw * 0.58},
      {outerR - 0.003, -hw * 0.48},  // rain groove 1
      {outerR, -hw * 0.40},
      {outerR, -hw * 0.10},
      {outerR - 0.003, 0.0},         // center rain groove
      {outerR, hw * 0.10},
      {outerR, hw * 0.40},
      {outerR - 0.003, hw * 0.48},   // rain groove 2
      {outerR, hw * 0.58},
      {outerR - 0.005, hw * 0.84},
      {shR, hw * 0.96},
      {midR, swBulge},
      {rimR + 0.008, hw * 0.99},
      {rimR - 0.005, hw * 0.92},
  };
  GeometryPtr g = latheGeometry(pts, 32);
  g->rotateZ(PI * 0.5);
  g->computeBoundingSphere();
  return g;
}

/** Stepped 18" forged deep-dish chrome outer lip + inner rim barrel (LatheGeometry around spin axis X). */
GeometryPtr makeDeepDishLipGeo(double rimR, double width, double sideSign) {
  const double hw = width * 0.5;
  // Lathe Y maps to -X after rotateZ(PI/2); flip via sideSign so dish opens strictly outward!
  const double s = -sideSign;
  std::vector<Vector2> pts = {
      {rimR + 0.006, s * hw * 0.94},
      {rimR + 0.004, s * hw * 0.86},
      {rimR - 0.010, s * hw * 0.78},
      {rimR - 0.015, s * hw * 0.46},
      {rimR - 0.022, s * hw * 0.36},
      {rimR - 0.026, s * hw * 0.24},
      {rimR - 0.018, s * hw * 0.24},
      {rimR - 0.004, s * hw * 0.88},
      {rimR + 0.006, s * hw * 0.94},
  };
  GeometryPtr g = latheGeometry(pts, 32);
  g->rotateZ(PI * 0.5);
  g->computeBoundingSphere();
  return g;
}

/**
 * The model's own exhaust behind `cutZ` (holder space, +Z rearward): the rear silencer and the tailpipes, taken out
 * of its exhaust meshes (material "exhaust…") by dropping those triangles from a copy of their geometry – the pipe
 * forward of it (manifold, catalyst, middle silencer) stays.  `out` gets each mesh with the geometry it had, to give it
 * back.  `stockTip`: where the stock tailpipe ends (its rearmost vertex).  False when the model has no exhaust mesh.
 */
bool trimStockExhaust(ExpVehicleRig* rig, double cutZ, std::vector<std::pair<std::weak_ptr<Mesh>, GeometryPtr>>& out,
                      Vector3* stockTip) {
  if (!rig || !rig->holder) return false;
  rig->holder->updateMatrixWorld(true);
  const Matrix4 invHolder = rig->holder->matrixWorld.clone().invert();
  bool any = false;
  double tipZ = -1e9;
  rig->holder->traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    auto* mesh = static_cast<Mesh*>(&o);
    if (!mesh->material || !mesh->geometry || toLowerCopy(mesh->material->name).rfind("exhaust", 0) != 0) return;
    const AttrPtr pos = mesh->geometry->position();
    if (!pos || pos->count() == 0) return;
    const Matrix4 rel = invHolder.clone().multiply(mesh->matrixWorld);
    std::vector<double> z(pos->count());
    for (size_t i = 0; i < pos->count(); i++) {
      Vector3 v(pos->getX(i), pos->getY(i), pos->getZ(i));
      v.applyMatrix4(rel);
      z[i] = v.z;
      if (v.z > tipZ) {
        tipZ = v.z;
        if (stockTip) stockTip->copy(v);
      }
    }
    any = true;
    const AttrPtr idx = mesh->geometry->index;
    const size_t n = idx ? idx->count() : pos->count();
    std::vector<uint32_t> keep;
    keep.reserve(n);
    for (size_t t = 0; t + 2 < n; t += 3) {
      const auto at = [&](size_t k) { return idx ? static_cast<uint32_t>(idx->getX(k)) : static_cast<uint32_t>(k); };
      const uint32_t a = at(t), b = at(t + 1), c = at(t + 2);
      if (z[a] > cutZ && z[b] > cutZ && z[c] > cutZ) continue;
      keep.insert(keep.end(), {a, b, c});
    }
    if (keep.size() == n) return;
    GeometryPtr trimmed = mesh->geometry->clone();
    trimmed->clearGroups();
    trimmed->setIndex(keep);
    out.emplace_back(std::static_pointer_cast<Mesh>(mesh->shared_from_this()), mesh->geometry);
    mesh->geometry = trimmed;
  });
  return any;
}

}  // namespace

TuningKitRig::TuningKitRig() { root->name = "tuning:kit"; }

TuningKitRig::~TuningKitRig() {
  if (car_) {
    restoreCarState(car_);
    car_->root->remove(root);
  }
}

void TuningKitRig::restoreCarState(PlayerCar* target) {
  emblemRig_.restore();
  detachPivotParts();
  if (!target) return;
  if (ExpVehicleRig* rig = target->exterior.expRig()) {
    rig->setHideWheels(false);
    rig->setBodyRideOffset(0.0);
  }
  target->exterior.setBodyDropY(0.0);
  target->cockpit->position.y = 0.0;
  const bool showProcWheels = !target->exterior.experimentalActive() && !target->exterior.primitive();
  for (const auto& w : target->exterior.wheels) {
    if (w) w->visible = showProcWheels;
  }
}

void TuningKitRig::apply(PlayerCar* car, const TuningSpec& spec) {
  if (car_ && car_ != car) {
    restoreCarState(car_);
    car_->root->remove(root);
  }
  car_ = car;
  spec_ = spec;
  rebuild();
}

void TuningKitRig::setBrakeHeat(double heat01) {
  brakeHeat_ = std::clamp(heat01, 0.0, 1.0);
  applyBrakeGlow();
}

void TuningKitRig::applyBrakeGlow() {
  const double glow = std::clamp((brakeHeat_ - 0.16) / 0.84, 0.0, 1.0);
  for (const MaterialPtr& m : rotorGlowMats_) {
    if (!m) continue;
    m->opacity = glow * 0.92;
    // Shift smoothly from deep cherry-red to blazing incandescent orange-red at peak heat
    const double r = 1.0;
    const double g = 0.16 + 0.42 * glow;
    const double b = 0.02 + 0.08 * glow * glow;
    m->color.setRGB(r, g, b);
  }
}

void TuningKitRig::hideStock(const ObjectPtr& o) {
  if (!o) return;
  hiddenStock_.emplace_back(o, o->visible);
  o->visible = false;
}

void TuningKitRig::detachPivotParts() {
  for (const ObjectPtr& o : onPivots_)
    if (o) o->removeFromParent();
  onPivots_.clear();
  // (the stock parts hidden for swapped ones shown again, the model's own exhaust as it was)
  for (auto& [obj, wasVisible] : hiddenStock_)
    if (auto o = obj.lock()) o->visible = wasVisible;
  hiddenStock_.clear();
  for (auto& [mesh, geo] : stockExhaust_)
    if (auto m = mesh.lock()) m->geometry = geo;
  stockExhaust_.clear();
}

void TuningKitRig::rebuild() {
  emblemRig_.restore();
  detachPivotParts();
  root->clear();
  sportWheels_.clear();
  sportWheelSpinners_.clear();
  rotorGlowMats_.clear();
  activeParts_ = 0;
  if (!car_) return;

  // Ensure the tuning container is attached to PlayerCar::root.
  bool attached = false;
  for (const ObjectPtr& ch : car_->root->children)
    if (ch == root) attached = true;
  if (!attached) car_->root->add(root);

  ExpVehicleRig* rig = car_->exterior.expRig();
  const bool expActive = car_->exterior.experimentalActive() && rig != nullptr;
  builtForExp_ = expActive;
  builtExpBuildId_ = expActive ? rig->buildId() : 0;

  // Reset ride offset before probing so measured GLB anchors are invariant across repeated apply() calls
  if (expActive && rig) rig->setBodyRideOffset(0.0);

  // The trunk lid shut while the body is measured and the parts placed (a rebuild with the lid standing open – the
  // tuning changed, the model's LOD swapped – would measure the deck where the open lid is); as it was afterwards.
  struct LidShut {
    std::shared_ptr<Group> pivot;
    Vector3 pos;
    Quaternion quat;
    ~LidShut() {
      if (!pivot) return;
      pivot->position.copy(pos);
      pivot->quaternion.copy(quat);
    }
  } lidShut;
  if (expActive) {
    Vector3 shutPos;
    Quaternion shutQuat;
    if (std::shared_ptr<Group> lid = rig->trunkPivot(&shutPos, &shutQuat)) {
      lidShut.pos.copy(lid->position);
      lidShut.quat.copy(lid->quaternion);
      lidShut.pivot = lid;
      lid->position.copy(shutPos);
      lid->quaternion.copy(shutQuat);
    }
  }

  const CarDims& d = car_->exterior.dims;
  const CarShell& sh = car_->exterior.shell;

  // Actual 4-wheel coordinates and tire radii from the GLB (or procedural axles).
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    Vector3 wp;
    double wr = d.wheelRadius;
    if (expActive && rig->wheelLocalPos(i, wp, wr)) {
      wheelRestX_[idx] = wp.x;
      wheelRestZ_[idx] = wp.z;
      wheelRestR_[idx] = wr;
    } else {
      const double sx = (i % 2 == 0) ? -1.0 : 1.0;
      wheelRestX_[idx] = sx * (d.track * 0.5);
      wheelRestZ_[idx] = (i < 2) ? sh.zAxleF : sh.zAxleR;
      wheelRestR_[idx] = d.wheelRadius;
    }
  }

  // Probe live GLB body surfaces for millimeter-exact fitment (zero floating/clipping!)
  const BodyProfile prof = probeBodyProfile(rig, expActive, d, sh, wheelRestZ_, wheelRestR_);
  const double width = prof.width;
  const double minY = prof.minY;
  const double bodyH = prof.bodyH;

  // Apply and persist custom body paint (including onto freshly loaded GLBs).
  const int bodyHex = spec_.paint >= 0 ? spec_.paint : car_->exterior.paint->color.getHex();
  if (spec_.paint >= 0) car_->exterior.setPaint(spec_.paint);

  static MaterialPtr carbon = makePbrMat(0xdce2e8, 0.22, 0.14, carbonTexture(), Side::Double);
  static MaterialPtr chrome = makePbrMat(0xf0f4f8, 0.06, 0.98, nullptr, Side::Double);
  static MaterialPtr brushedAlu = makePbrMat(0xc8d0da, 0.22, 0.92);
  static MaterialPtr satinValance = makePbrMat(0x1b1e23, 0.55, 0.08, nullptr, Side::Double);
  static MaterialPtr darkInner = lambert({.color = Color(0x090a0c)});
  static MaterialPtr barrelDark = makePbrMat(0x252a32, 0.28, 0.84, nullptr, Side::Double);
  static MaterialPtr alloySilver = makePbrMat(0xdce2ea, 0.15, 0.94);
  static MaterialPtr rotorMat = makePbrMat(0xdce2ea, 0.22, 0.92, brakeRotorTexture(), Side::Double);
  static MaterialPtr rotorEdgeMat = makePbrMat(0x78808a, 0.34, 0.86);
  static MaterialPtr tyreMat = makePbrMat(0x1b1d22, 0.78, 0.04, nullptr, Side::Double);
  static MaterialPtr caliperRed = makePbrMat(0xe21c1c, 0.20, 0.26);
  static MaterialPtr caliperGold = makePbrMat(0xdca62c, 0.22, 0.78);
  static MaterialPtr caliperStock = makePbrMat(0x889098, 0.36, 0.72);
  static MaterialPtr redPinstripe = makePbrMat(0xd82024, 0.22, 0.15);
  static MaterialPtr heatBlueChrome = makePbrMat(0x6c88c4, 0.12, 0.94);
  MaterialPtr bodyMat = makePbrMat(bodyHex, 0.14, 0.10, nullptr, Side::Double);

  // Distinguish body style: sedan (Passat, Bora, A4, E39) vs hatchback/wagon (Golf IV, Polo, Avant),
  // so the rear spoiler never clips through the roof or rear glass.
  const bool hasTrunkLid = expActive && rig->node("Trunk_Lid_Pivot") != nullptr;
  const bool hasTailgate = expActive && rig->node("Tailgate_Pivot") != nullptr;
  const bool isSaloon = hasTrunkLid || (!hasTailgate && d.tail == 2);
  const bool isWagon = (d.tail == 1);

  // Parts on the trunk lid / tailgate (the spoiler) hang on its pivot so they swing open with it.
  Vector3 lidClosedPos;
  Quaternion lidClosedQuat;
  const std::shared_ptr<Group> lidPivot = expActive ? rig->trunkPivot(&lidClosedPos, &lidClosedQuat) : nullptr;
  const auto onTrunkLid = [&](const ObjectPtr& part) {
    if (!lidPivot) return;
    mountOnPivot(part, *root, lidPivot, lidClosedPos, lidClosedQuat);
    onPivots_.push_back(part);
  };

  // 1. Rear spoiler (sculpted OEM+ trunk lip or NACA carbon-foil GT wing on twin CNC aluminum uprights)
  if (spec_.spoiler == "lip") {
    const double lipW = isSaloon ? (prof.trunkHalfW * 2.0 * 0.98) : (width * 0.72);
    const double lipY = isSaloon ? (prof.trunkTopY - 0.006) : (minY + bodyH * 0.962);
    const double lipZ = isSaloon ? (prof.trunkEdgeZ - 0.045) : (isWagon ? (prof.zRear - 0.22) : (prof.zRear - 0.34));
    auto lip = make<Mesh>(makeLipSpoilerGeo(lipW, 0.135, 0.058, isSaloon ? 0.036 : 0.018), bodyMat);
    lip->name = "tuning:spoiler_lip";
    lip->position.set(0, lipY, lipZ);
    lip->castShadow = true;
    root->add(lip);
    onTrunkLid(lip);
    activeParts_++;
  } else if (spec_.spoiler == "gt_wing") {
    auto wingGrp = make<Group>();
    wingGrp->name = "tuning:spoiler_gt";
    const double deckY = isSaloon ? (prof.trunkTopY - 0.008) : (minY + bodyH * 0.955);
    const double mountZ = isSaloon ? (prof.trunkEdgeZ - 0.135) : (isWagon ? (prof.zRear - 0.26) : (prof.zRear - 0.36));
    const double wingH = isSaloon ? 0.225 : 0.135;
    const double bladeW = isSaloon ? (width * 0.94) : (width * 0.86);
    const double strutX = isSaloon ? (prof.trunkHalfW * 0.62) : (width * 0.26);

    // Sculpted NACA cambered carbon-fiber main wing element + subtle upper Gurney lip
    auto blade = make<Mesh>(makeGtWingBladeGeo(bladeW, 0.255, 0.038, 0.032, 0.022), carbon);
    blade->position.set(0, deckY + wingH, mountZ + 0.045);
    blade->rotation.x = 0.085;
    blade->castShadow = true;
    wingGrp->add(blade);

    // Twin slim CNC-machined swept aluminum airfoil pylons (~1.4 cm thick) bolted cleanly onto trunk deck!
    GeometryPtr pylonGeo = makeWingPylonGeo(wingH + 0.012, 0.105, 0.072, 0.042, 0.014);
    for (const double sx : {-1.0, 1.0}) {
      const double px = sx * strutX;
      // Low-profile contoured trunk mounting base footplate + 2 stainless mounting bolts
      auto foot = make<Mesh>(boxGeometry(0.044, 0.010, 0.128), satinValance);
      foot->position.set(px, deckY + 0.005, mountZ);
      for (const double bz : {-0.044, 0.044}) {
        auto bolt = make<Mesh>(cylinderGeometry(0.0045, 0.0045, 0.008, 8), chrome);
        bolt->position.set(px, deckY + 0.012, mountZ + bz);
        wingGrp->add(bolt);
      }
      auto upright = make<Mesh>(pylonGeo, brushedAlu);
      upright->position.set(px, deckY + 0.004, mountZ);
      upright->castShadow = true;
      auto bracket = make<Mesh>(boxGeometry(0.022, 0.018, 0.095), brushedAlu);
      bracket->position.set(px, deckY + wingH - 0.006, mountZ + 0.040);
      wingGrp->add(foot, upright, bracket);
    }

    // Chamfered multi-corner aerodynamic carbon endplates (~1.1 cm thick, fine carbon weave)
    GeometryPtr epGeo = makeGtWingEndplateGeo(0.31, 0.148, 0.011);
    for (const double sx : {-1.0, 1.0}) {
      auto endPlate = make<Mesh>(epGeo, carbon);
      endPlate->position.set(sx * (bladeW * 0.5 + 0.003), deckY + wingH + 0.008, mountZ + 0.052);
      endPlate->castShadow = true;
      auto stripe = make<Mesh>(boxGeometry(0.014, 0.009, 0.22), redPinstripe);
      stripe->position.set(sx * (bladeW * 0.5 + 0.003), deckY + wingH + 0.068, mountZ + 0.058);
      wingGrp->add(endPlate, stripe);
    }
    root->add(wingGrp);
    onTrunkLid(wingGrp);
    activeParts_++;
  }

  // 2. Sculpted Widebody Fender Flares + Deep Two-Piece Side Skirts + Contoured Front Carbon Splitter
  if (spec_.widebody) {
    auto wbGrp = make<Group>();
    wbGrp->name = "tuning:widebody";

    // A. Custom swept 3D overfender flares hugging the exact GLB front/rear fender outer skin!
    for (int i = 0; i < 4; i++) {
      const size_t idx = static_cast<size_t>(i);
      const double sx = (i % 2 == 0) ? -1.0 : 1.0;
      const double wr = wheelRestR_[idx];
      const double fenderX = (i < 2) ? prof.fenderFrontX : prof.fenderRearX;
      // Flare arch opens cleanly above the wheel (innerR = wr + 0.036) with +56 mm widebody outer lip
      auto flare = make<Mesh>(makeWidebodyFlareGeo(sx, wr + BodyProfile::FLARE_INNER, 0.058, BodyProfile::FLARE_BAND, prof.archX[idx], prof.archTopX[idx]), bodyMat);
      (void)fenderX;
      flare->position.set(0.0, minY + wr + 0.014, wheelRestZ_[idx]);
      flare->castShadow = true;
      wbGrp->add(flare);
    }

    // B. Deep two-piece side skirts seamlessly spanning between front and rear widebody arches
    const double skirtZ0 = wheelRestZ_[0] + wheelRestR_[0] + 0.045;
    const double skirtZ1 = wheelRestZ_[2] - wheelRestR_[2] - 0.045;
    const double skirtLen = std::max(0.85, skirtZ1 - skirtZ0);
    const double skirtMidZ = 0.5 * (skirtZ0 + skirtZ1);
    for (const double sx : {-1.0, 1.0}) {
      // Body-colored contoured upper rocker extension flush against sill
      auto sillUpper = make<Mesh>(boxGeometry(0.088, 0.068, skirtLen), bodyMat);
      sillUpper->position.set(sx * (prof.sillOuterX + 0.012), prof.sillBottomY + 0.024, skirtMidZ);
      sillUpper->castShadow = true;
      // Lower 2x2 twill carbon aero blade protruding cleanly below the rocker
      auto blade = make<Mesh>(boxGeometry(0.118, 0.022, skirtLen + 0.05), carbon);
      blade->position.set(sx * (prof.sillOuterX + 0.034), prof.sillBottomY - 0.010, skirtMidZ);
      // Upturned carbon rear side-skirt winglet just ahead of the rear wheel arch
      auto winglet = make<Mesh>(boxGeometry(0.014, 0.088, 0.145), carbon);
      winglet->position.set(sx * (prof.sillOuterX + 0.088), prof.sillBottomY + 0.026, skirtZ1 - 0.075);
      wbGrp->add(sillUpper, blade, winglet);
    }

    // C. Contoured curved carbon-fiber front aero splitter snugly following Passat bumper nose + stainless tie-rods
    const double splitHalfW = prof.fenderFrontX - 0.072;
    auto splitter = make<Mesh>(makeFrontSplitterGeo(splitHalfW, 0.36, 0.044, 0.018), carbon);
    splitter->position.set(0, prof.frontLipY - 0.010, prof.zFront);
    splitter->castShadow = true;
    wbGrp->add(splitter);
    for (const double sx : {-1.0, 1.0}) {
      // Compact corner dive-plane cheek tucked cleanly against outer bumper curve (zero detachment!)
      auto winglet = make<Mesh>(boxGeometry(0.012, 0.056, 0.14), carbon);
      winglet->position.set(sx * (splitHalfW - 0.008), prof.frontLipY + 0.016, prof.zFront + 0.21);
      // Adjustable chrome clevis tie-rod connecting protruding front lip cleanly back up into lower bumper grille
      auto rod = make<Mesh>(cylinderGeometry(0.0050, 0.0050, 0.130, 8), chrome);
      rod->position.set(sx * (splitHalfW * 0.40), prof.frontLipY + 0.048, prof.zFront + 0.018);
      rod->rotation.x = 0.44;
      wbGrp->add(winglet, rod);
    }

    root->add(wbGrp);
    activeParts_++;
  }

  // 3. OEM/ABT-Molded Recessed Rear Venturi Diffuser (tucked flush into the lower rear bumper valance — zero protruding box!)
  const bool hasDualOrQuad = (spec_.exhaust == "quad_w8" || spec_.exhaust == "dual_sport");
  if (spec_.diffuser) {
    auto difGrp = make<Group>();
    difGrp->name = "tuning:diffuser";
    const double diffHalfW = hasDualOrQuad ? 0.315 : 0.410;
    const double diffW = diffHalfW * 2.0;
    // Tuck tightly under the lower bumper valance line (rearValanceZ is ~10-12 cm forward of the upper bumper bulge!)
    const double valRearZ = prof.rearValanceZ;
    const double diffY = prof.rearValanceY + 0.022;

    // Swept upward-raked carbon venturi undertray + curved molded upper lip flush against bumper underside
    auto tray = make<Mesh>(boxGeometry(diffW, 0.016, 0.30), carbon);
    tray->position.set(0, prof.rearValanceY - 0.004, valRearZ - 0.13);
    tray->rotation.x = -0.15;
    auto curvedLip = make<Mesh>(makeCurvedValanceSkirtGeo(diffHalfW + 0.015, 0.028, 0.026, 0.075), carbon);
    curvedLip->position.set(0, prof.rearValanceY + 0.062, valRearZ + 0.012);
    auto backWall = make<Mesh>(boxGeometry(diffW, 0.078, 0.022), satinValance);
    backWall->position.set(0, diffY + 0.010, valRearZ - 0.088);
    difGrp->add(tray, curvedLip, backWall);

    // 5 recessed slim tapered carbon aero strakes integrated flush with the lower bumper contour!
    GeometryPtr strakeGeo = makeDiffuserStrakeGeo(0.18, 0.082, 0.011);
    for (int f = -2; f <= 2; f++) {
      const double fx = f * (diffHalfW * 0.44);
      const double fCurve = -0.022 * std::pow(fx / std::max(0.1, diffHalfW), 2.0);
      auto fin = make<Mesh>(strakeGeo, carbon);
      fin->position.set(fx, diffY + 0.002, valRearZ - 0.048 + fCurve);
      fin->castShadow = true;
      difGrp->add(fin);
    }
    // Tapered outer channel dividers cleanly separating center diffuser from recessed W8 exhaust cutouts
    for (const double sx : {-1.0, 1.0}) {
      auto cheek = make<Mesh>(makeDiffuserStrakeGeo(0.17, 0.084, 0.013), carbon);
      cheek->position.set(sx * (diffHalfW + 0.005), diffY + 0.004, valRearZ - 0.068);
      difGrp->add(cheek);
    }

    root->add(difGrp);
    activeParts_++;
  }

  // 4. Authentic Factory VW Passat B5 GP W8 Quad Chrome Exhaust + Flush Molded Curved Rear Valance
  if (spec_.exhaust != "stock") {
    auto exhGrp = make<Group>();
    exhGrp->name = "tuning:exhaust_" + spec_.exhaust;
    // The model's own tailpipes and rear silencer go (behind the rear axle): the kit's take their place.  Its tips end
    // no further forward than the stock tailpipe did – that one shows under the bumper, a tip deeper in does not.
    Vector3 stockTip;
    const double cutZ = wheelRestZ_[2] + 0.10;
    const bool stockTrimmed = expActive && trimStockExhaust(rig, cutZ, stockExhaust_, &stockTip);
    const double valRearZ = stockTrimmed ? std::max(prof.rearValanceZ, stockTip.z - 0.004) : prof.rearValanceZ;
    const double tipY = prof.rearValanceY + 0.022;

    // Smooth curved OEM/ABT-molded upper valance molding tucked flush against the lower bumper curve (ZERO boxy blocks!)
    auto curvedTrim = make<Mesh>(makeCurvedValanceSkirtGeo(0.58, 0.115, 0.024, 0.065), satinValance);
    curvedTrim->position.set(0, prof.rearValanceY + 0.064, valRearZ + 0.006);
    exhGrp->add(curvedTrim);

    // Recessed center valance infill only when no carbon diffuser is installed
    if (!spec_.diffuser) {
      auto centerSkirt = make<Mesh>(makeCurvedValanceSkirtGeo(0.32, 0.028, 0.068, 0.060), satinValance);
      centerSkirt->position.set(0, prof.rearValanceY + 0.002, valRearZ - 0.006);
      exhGrp->add(centerSkirt);
    }

    auto addRolledTip = [&](double x, double rOuter, double zEnd, bool burntEdge = false) {
      const double len = 0.24;
      const double zMid = zEnd - len * 0.5;
      // Polished outer double-wall stainless steel exhaust sleeve tucked cleanly beneath bumper valance
      auto pipe = make<Mesh>(cylinderGeometry(rOuter, rOuter * 0.96, len, 20)->rotateX(PI * 0.5).shared_from_this(), chrome);
      pipe->position.set(x, tipY, zMid);
      pipe->castShadow = true;
      // Rolled chrome lip torus at the pipe mouth (classic factory W8 beveled double-wall chrome!)
      auto rolledLip = make<Mesh>(torusGeometry(rOuter * 0.89, rOuter * 0.13, 10, 20), burntEdge ? heatBlueChrome : chrome);
      rolledLip->position.set(x, tipY, zEnd);
      // Matte soot-black inner pipe bore recessed inside the rolled lip
      auto bore = make<Mesh>(cylinderGeometry(rOuter * 0.77, rOuter * 0.77, 0.042, 16)->rotateX(PI * 0.5).shared_from_this(), darkInner);
      bore->position.set(x, tipY, zEnd - 0.016);
      exhGrp->add(pipe, rolledLip, bore);
    };

    if (spec_.exhaust == "big_single") {
      addRolledTip(-0.435, 0.050, valRearZ + 0.024, true);
    } else if (spec_.exhaust == "dual_sport") {
      addRolledTip(-0.435, 0.041, valRearZ + 0.018, false);
      addRolledTip(0.435, 0.041, valRearZ + 0.018, false);
    } else if (spec_.exhaust == "quad_w8") {
      // Signature factory VW Passat B5 GP W8 4.0L slightly recessed twin-dual chrome tips following the curved bumper!
      addRolledTip(-0.482, 0.034, valRearZ - 0.004, false);
      addRolledTip(-0.396, 0.034, valRearZ + 0.016, false);
      addRolledTip(0.396, 0.034, valRearZ + 0.016, false);
      addRolledTip(0.482, 0.034, valRearZ - 0.004, false);
    }
    // Rear silencer(s) under the floor ahead of the tips (one a side for dual and quad), and – where the stock rear
    // section was taken out – the pipe from the cut forward to them.
    const std::vector<double> silencerX = spec_.exhaust == "big_single" ? std::vector<double>{-0.435} : std::vector<double>{-0.440, 0.440};
    const double silencerZ = valRearZ - 0.34;
    for (const double sx : silencerX) {
      auto muffler = make<Mesh>(boxGeometry(0.16, 0.080, 0.22), brushedAlu);
      muffler->position.set(sx, tipY + 0.014, silencerZ);
      exhGrp->add(muffler);
    }
    if (stockTrimmed && silencerZ - 0.11 > cutZ - 0.05) {
      const double z0 = cutZ - 0.05, z1 = silencerZ - 0.11;
      const double x0 = stockTip.x;
      for (const double sx : silencerX) {
        // from the stock pipe's line at the cut to the silencer's front
        const Vector3 a(x0, tipY + 0.02, z0), b(sx, tipY + 0.014, z1);
        const double len = a.distanceTo(b);
        auto link = make<Mesh>(cylinderGeometry(0.026, 0.026, len, 12)->rotateX(PI * 0.5).shared_from_this(), barrelDark);
        link->position.set(0.5 * (a.x + b.x), 0.5 * (a.y + b.y), 0.5 * (a.z + b.z));
        link->rotation.y = std::atan2(b.x - a.x, b.z - a.z);
        exhGrp->add(link);
      }
    }
    root->add(exhGrp);
    activeParts_++;
  }

  // 5. 18" Deep-Dish Forged Sport Alloys + Profiled Low-Profile Tires + Oversized Drilled Big-Brakes + Red/Gold Calipers
  if (spec_.lowProfile) {
    const double widen = spec_.widebody ? 0.044 : 0.010;
    const double wWidth = 0.236;
    const bool bigBrakes = spec_.sportBrakes;
    for (int i = 0; i < 4; i++) {
      const size_t idx = static_cast<size_t>(i);
      const double sx = (i % 2 == 0) ? -1.0 : 1.0;
      const double wr = wheelRestR_[idx];
      const double rimR = wr * 0.78;
      const double rotorR = rimR * (bigBrakes ? 0.80 : 0.68);
      wheelRestX_[idx] = wheelRestX_[idx] + sx * widen;

      auto steerGrp = make<Group>();
      steerGrp->name = "tuning:sportWheel_" + std::to_string(i);
      steerGrp->position.set(wheelRestX_[idx], wr, wheelRestZ_[idx]);

      // Non-rotating sculpted 6-piston Brembo-style red/gold performance brake caliper hugging rotor arc
      const double calSideZ = (i < 2 ? 1.0 : -1.0);
      const MaterialPtr& calMat = bigBrakes ? caliperRed : caliperStock;
      auto calGrp = make<Group>();
      const double calR = rotorR * 0.84;
      const double calX = sx * 0.042;
      // 3 angled body segments wrapping cleanly around the rotor circumference (zero spoke clash!)
      for (const double aDeg : {-24.0, 0.0, 24.0}) {
        const double a = aDeg * (PI / 180.0);
        auto seg = make<Mesh>(boxGeometry(bigBrakes ? 0.056 : 0.042, bigBrakes ? 0.072 : 0.052, bigBrakes ? 0.064 : 0.048), calMat);
        seg->position.set(calX, std::sin(a) * calR, calSideZ * std::cos(a) * calR);
        seg->rotation.x = -calSideZ * a;
        calGrp->add(seg);
      }
      if (bigBrakes) {
        // Gold anodized bridge bolts & outer performance nameplate visible right behind the spokes
        auto badge = make<Mesh>(boxGeometry(0.010, 0.062, 0.028), caliperGold);
        badge->position.set(calX + sx * 0.029, 0.0, calSideZ * calR);
        calGrp->add(badge);
        for (const double by : {-0.055, 0.055}) {
          auto bolt = make<Mesh>(cylinderGeometry(0.008, 0.008, 0.016, 8)->rotateZ(PI * 0.5).shared_from_this(), caliperGold);
          bolt->position.set(calX + sx * 0.024, by, calSideZ * (calR - 0.008));
          calGrp->add(bolt);
        }
      }
      steerGrp->add(calGrp);

      // Rotating wheel assembly: profiled low-profile tire, deep-dish stepped chrome lip, 7 forged split-Y spokes & hot rotor
      auto spinGrp = make<Group>();
      spinGrp->name = "tuning:sportWheelSpin_" + std::to_string(i);

      auto tyre = make<Mesh>(makeProfiledTyreGeo(wr, rimR, wWidth), tyreMat);
      tyre->castShadow = true;
      auto barrel = make<Mesh>(cylinderGeometry(rimR - 0.016, rimR - 0.016, wWidth * 0.86, 28, 1, true)->rotateZ(PI * 0.5).shared_from_this(), barrelDark);
      auto dishLip = make<Mesh>(makeDeepDishLipGeo(rimR, wWidth, sx), chrome);
      auto hubBowl = make<Mesh>(cylinderGeometry(0.064, 0.070, 0.040, 20)->rotateZ(PI * 0.5).shared_from_this(), alloySilver);
      hubBowl->position.x = sx * (wWidth * 0.24);
      auto centerCap = make<Mesh>(cylinderGeometry(0.032, 0.032, 0.044, 16)->rotateZ(PI * 0.5).shared_from_this(), darkInner);
      centerCap->position.x = sx * (wWidth * 0.255);
      auto capRing = make<Mesh>(torusGeometry(0.031, 0.004, 8, 18)->rotateY(PI * 0.5).shared_from_this(), chrome);
      capRing->position.x = sx * (wWidth * 0.278);

      // 5 polished chrome lug bolts around the forged hub pocket
      for (int lb = 0; lb < 5; lb++) {
        const double la = (static_cast<double>(lb) / 5.0) * 2.0 * PI;
        auto lug = make<Mesh>(cylinderGeometry(0.0075, 0.0075, 0.018, 8)->rotateZ(PI * 0.5).shared_from_this(), chrome);
        lug->position.set(sx * (wWidth * 0.268), std::cos(la) * 0.048, std::sin(la) * 0.048);
        spinGrp->add(lug);
      }

      // Cross-drilled & slotted brake rotor + additive cherry-red hot thermal glow disc
      auto rotorFace = make<Mesh>(circleGeometry(rotorR, 32)->rotateY(sx > 0 ? PI * 0.5 : -PI * 0.5).shared_from_this(), rotorMat);
      rotorFace->position.x = sx * 0.034;
      auto rotorBody = make<Mesh>(cylinderGeometry(rotorR, rotorR, 0.026, 28)->rotateZ(PI * 0.5).shared_from_this(), rotorEdgeMat);
      rotorBody->position.x = sx * 0.018;
      MaterialPtr glowMat = basic({
          .color = Color(0xff2808),
          .map = brakeGlowTexture(),
          .transparent = true,
          .opacity = 0.0,
          .side = Side::Double,
          .depthWrite = false,
          .blending = Blending::Additive,
      });
      auto rotorGlow = make<Mesh>(planeGeometry(rotorR * 2.10, rotorR * 2.10)->rotateY(sx > 0 ? PI * 0.5 : -PI * 0.5).shared_from_this(), glowMat);
      rotorGlow->position.x = sx * 0.038;
      rotorGlow->renderOrder = 3;
      rotorGlowMats_.push_back(glowMat);

      spinGrp->add(tyre, barrel, dishLip, hubBowl, centerCap, capRing, rotorFace, rotorBody, rotorGlow);

      // 7 forged concave split-Y twin spokes radiating from recessed hub pocket out to the deep-dish rim step
      const double rInner = 0.056;
      const double rOuter = rimR - 0.018;
      const double spokeLen = rOuter - rInner;
      const double rMid = 0.5 * (rInner + rOuter);
      const double xHub = sx * (wWidth * 0.255);
      const double xRim = sx * (wWidth * 0.345);
      const double xMid = 0.5 * (xHub + xRim);
      const double dishTilt = std::atan2(xRim - xHub, spokeLen);

      for (int sp = 0; sp < 7; sp++) {
        const double a = (static_cast<double>(sp) / 7.0) * 2.0 * PI;
        for (const double pairDir : {-1.0, 1.0}) {
          // Split-Y angle fans cleanly from hub pocket outward to rim lip
          const double sa = a + pairDir * 0.145;
          auto spoke = make<Mesh>(boxGeometry(0.015, spokeLen, 0.016), alloySilver);
          spoke->position.set(xMid, std::cos(sa) * rMid, std::sin(sa) * rMid);
          // Align spoke radially along sa while angling inward toward recessed hub (concave forged look!)
          Quaternion qSpin, qConcave;
          qSpin.setFromAxisAngle(Vector3(1, 0, 0), sa);
          qConcave.setFromAxisAngle(Vector3(0, 0, 1), -dishTilt);
          spoke->quaternion.copy(qSpin).multiply(qConcave);
          spinGrp->add(spoke);
        }
      }

      steerGrp->add(spinGrp);
      root->add(steerGrp);
      sportWheels_.push_back(steerGrp);
      sportWheelSpinners_.push_back(spinGrp);
    }
    if (rig) rig->setHideWheels(true);
    for (const auto& w : car_->exterior.wheels)
      if (w) w->visible = false;
    activeParts_++;
  } else {
    if (rig) rig->setHideWheels(false);
    const bool showProcWheels = !expActive && !car_->exterior.primitive();
    for (const auto& w : car_->exterior.wheels)
      if (w) w->visible = showProcWheels;
  }

  // 5b. 3.0.0: Custom 2D/3D front & rear vehicle emblem / badge tuning (zero overhead when stock!)
  if (!spec_.emblem.isStock()) {
    emblemRig_.apply(car_, root, spec_.emblem, bodyHex);
    if (emblemRig_.mountedCount() > 0 || emblemRig_.detectedStockBadges() > 0) activeParts_++;
  }

  // 5c. 3.0.x: another steering wheel – under the model's SteeringWheel_Pivot (it turns with the wheel), the stock
  //     wheel's meshes hidden meanwhile; nothing until its model has come (update() rebuilds then).
  //     'stock' is the wheel modelled for this very car where there is one (steering_wheels/<the car's id>.glb: far
  //     finer than the one in the car's model) – the car's own wheel only where none was modelled.  The instructor's
  //     wheel is a copy of what hangs here (ExpVehicleRig::cloneSteeringWheelMesh), so it is told of every swap.
  builtPartVer_ = partmodel::version();
  partPending_ = false;
  const bool wheelWas = wheelMounted_;
  wheelMounted_ = false;
  std::string wheelId = spec_.steeringWheel;
  if (expActive && wheelId == "stock" && rig->assetId() != "stock" && isTuningSteeringWheel(rig->assetId())) wheelId = rig->assetId();
  if (expActive && wheelId != "stock") {
    const std::shared_ptr<Group> pivot = rig->node("SteeringWheel_Pivot");
    const std::string file = "steering_wheels/" + wheelId + ".glb";
    ObjectPtr wheel = pivot ? partmodel::instance(file) : nullptr;
    if (pivot && !wheel && !partmodel::failed(file)) partPending_ = true;
    if (wheel) {
      wheel->name = "tuning:steering_wheel_" + wheelId;
      // (its own parts only – SteeringWheel_Rim, _Spokes, _AirbagPad, … – not what else hangs there: the driver's hands)
      for (const ObjectPtr& ch : pivot->children)
        if (toLowerCopy(ch->name).find("steeringwheel") != std::string::npos) hideStock(ch);
      pivot->add(wheel);
      onPivots_.push_back(wheel);
      wheelMounted_ = true;
      // (the wheel of the car's own make is not a tuning part: only one chosen counts)
      if (spec_.steeringWheel != "stock") activeParts_++;
    }
  }
  if (rig && (wheelMounted_ || wheelWas)) rig->bumpSteeringWheelRev();

  // 5d. 3.0.x: bumpers (the hook for alternative models – none modelled yet): the model's own bumper nodes hidden,
  //     the alternative's GLB put in the holder's space.  A model whose bumper is merged into the body has no such
  //     nodes: then the alternative is not mounted (it would sit on top of the stock one).
  if (expActive) {
    const std::string car = rig->assetId();
    for (const bool front : {true, false}) {
      const std::string& want = front ? spec_.bumperFront : spec_.bumperRear;
      if (want == "stock") continue;
      const std::string prefix = front ? "bumper_front" : "bumper_rear";
      std::vector<ObjectPtr> stock;
      rig->holder->traverse([&](Object3D& o) {
        if (toLowerCopy(o.name).rfind(prefix, 0) == 0) stock.push_back(o.shared_from_this());
      });
      if (stock.empty()) continue;
      const std::string file = "bumpers/" + car + "_" + want + (front ? "_front" : "_rear") + ".glb";
      ObjectPtr alt = partmodel::instance(file);
      if (!alt) {
        if (!partmodel::failed(file)) partPending_ = true;
        continue;
      }
      for (const ObjectPtr& o : stock) hideStock(o);
      alt->name = std::string("tuning:bumper_") + (front ? "front_" : "rear_") + want;
      rig->holder->add(alt);
      onPivots_.push_back(alt);
      activeParts_++;
    }
  }

  // 6. Authentic coilover stance lowering (wheels stay planted on asphalt; negative camber clears arches!)
  const double dropY = std::clamp(spec_.rideHeightMm, -50.0, 30.0) * 0.001;
  if (expActive && rig) {
    rig->setBodyRideOffset(dropY);
    car_->exterior.setBodyDropY(0.0);
    car_->cockpit->position.y = 0.0;
  } else {
    if (rig) rig->setBodyRideOffset(0.0);
    car_->exterior.setBodyDropY(dropY);
    car_->cockpit->position.y = dropY;
  }
  if (std::abs(dropY) > 0.001) {
    for (const ObjectPtr& ch : root->children) {
      if (ch && ch->name.rfind("tuning:sportWheel_", 0) != 0) ch->position.y += dropY;
    }
    activeParts_++;
  }

  // Apply initial camber stance & brake thermal glow immediately (visible even on static Garage/Showcase frames!)
  if (spec_.lowProfile && sportWheels_.size() == 4) {
    const double dropFactor = std::clamp(-dropY / 0.045, 0.0, 1.0);
    for (size_t i = 0; i < 4; i++) {
      const double sx = (i % 2 == 0) ? -1.0 : 1.0;
      const double sportCamber = (dropFactor > 0.15) ? (sx * ((i < 2 ? 0.026 : 0.036) * dropFactor)) : 0.0;
      sportWheels_[i]->rotation.set(0.0, 0.0, sportCamber, Euler::YXZ);
    }
  }
  applyBrakeGlow();
}

void TuningKitRig::update(const CarVisualState& s) {
  if (!car_) return;
  ExpVehicleRig* rig = car_->exterior.expRig();
  const bool expNow = car_->exterior.experimentalActive() && rig != nullptr;
  const uint64_t bidNow = expNow ? rig->buildId() : 0;

  // If the GLB loaded lazily after apply() or custom 2D/3D emblem blobs finished loading, rebind automatically.
  const bool partCame = partPending_ && partmodel::version() != builtPartVer_;
  const bool customEmblemChanged =
      (spec_.emblem.preset == "custom_2d" || spec_.emblem.preset == "custom_3d") &&
      emblem::assetVersion() != emblemRig_.builtAssetVersion();
  if (expNow != builtForExp_ || bidNow != builtExpBuildId_ || customEmblemChanged || partCame) {
    rebuild();
    rig = car_->exterior.expRig();
  }

  // Reapply custom paint if a reinitialization reset it.
  if (spec_.paint >= 0 && expNow && rig) {
    rig->setPaint(spec_.paint);
  }

  // Update brake rotor thermal glow organically during heavy high-speed braking
  const double speedMs = s.speedKmh / 3.6;
  const bool heavyBrake = (s.braking || s.brake > 0.25) && speedMs > 5.0;
  if (heavyBrake) {
    const double intensity = std::max(s.brake, s.braking ? 0.85 : 0.0);
    brakeHeat_ = std::min(1.0, brakeHeat_ + 0.018 * intensity * std::clamp(speedMs / 22.0, 0.4, 2.2));
  } else {
    brakeHeat_ = std::max(0.0, brakeHeat_ - (0.004 + 0.0004 * std::min(speedMs, 60.0)));
  }
  applyBrakeGlow();

  if (!spec_.lowProfile || sportWheels_.size() != 4 || sportWheelSpinners_.size() != 4) return;
  if (rig) rig->setHideWheels(true);

  const double dropY = std::clamp(spec_.rideHeightMm, -50.0, 30.0) * 0.001;
  const double dropFactor = std::clamp(-dropY / 0.045, 0.0, 1.0);

  for (size_t i = 0; i < 4; i++) {
    auto& steerGrp = sportWheels_[i];
    auto& spinGrp = sportWheelSpinners_[i];
    if (!steerGrp || !spinGrp) continue;
    const double wy = i < s.wheelY.size() ? s.wheelY[i] : wheelRestR_[i];
    const double ws = i < s.wheelSteer.size() ? s.wheelSteer[i] : 0.0;
    const double wspin = i < s.wheelSpin.size() ? s.wheelSpin[i] : 0.0;

    // Account for detached wheels and bent suspension camber + subtle negative coilover sport camber
    const bool detached = rig ? rig->wheelDetached(static_cast<int>(i)) : false;
    double camber = rig ? rig->wheelCamber(static_cast<int>(i)) : 0.0;
    if (!expNow && i < car_->exterior.wheels.size() && car_->exterior.wheels[i]) {
      camber = car_->exterior.wheels[i]->rotation.z;
      car_->exterior.wheels[i]->visible = false;
    }
    const double sx = (i % 2 == 0) ? -1.0 : 1.0;
    const double sportCamber = (dropFactor > 0.15) ? (sx * ((i < 2 ? 0.026 : 0.036) * dropFactor)) : 0.0;

    steerGrp->position.set(wheelRestX_[i], wy, wheelRestZ_[i]);
    steerGrp->rotation.set(0.0, i < 2 ? -ws : 0.0, camber + sportCamber, Euler::YXZ);
    spinGrp->rotation.set(-wspin, 0.0, 0.0, Euler::YXZ);
    steerGrp->visible = !detached;
  }
}

}  // namespace fs
