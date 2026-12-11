// SPDX-License-Identifier: AGPL-3.0-only
#include "render/offroad.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>

#include "core/geom.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "render/expvehicle.h"
#include "render/vehiclestream.h"

namespace fs {

namespace {

// ----------------------------------------------------------------------------- Детерминированный шум и PBR-текстуры тайги

double rand01(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return static_cast<double>(s & 0x00ffffffu) / static_cast<double>(0x01000000u);
}

inline uint32_t hashU32(uint32_t x, uint32_t y, uint32_t seed) {
  uint32_t h = (x * 374761393u + y * 668265263u) ^ (seed * 2246822519u);
  h = (h ^ (h >> 13)) * 1274126177u;
  return h ^ (h >> 16);
}

inline double hashTile(int x, int y, int period, uint32_t seed) {
  const int wx = ((x % period) + period) % period;
  const int wy = ((y % period) + period) % period;
  return static_cast<double>(hashU32(static_cast<uint32_t>(wx), static_cast<uint32_t>(wy), seed) & 0xffffffu) /
         static_cast<double>(0x01000000u);
}

double tileNoise(double u, double v, int period, uint32_t seed) {
  const double x = u * period;
  const double y = v * period;
  const int ix = static_cast<int>(std::floor(x));
  const int iy = static_cast<int>(std::floor(y));
  const double fx = x - ix;
  const double fy = y - iy;
  const double sx = fx * fx * (3.0 - 2.0 * fx);
  const double sy = fy * fy * (3.0 - 2.0 * fy);
  const double a = hashTile(ix, iy, period, seed);
  const double b = hashTile(ix + 1, iy, period, seed);
  const double c = hashTile(ix, iy + 1, period, seed);
  const double d = hashTile(ix + 1, iy + 1, period, seed);
  return (a * (1.0 - sx) + b * sx) * (1.0 - sy) + (c * (1.0 - sx) + d * sx) * sy;
}

double tileFbm(double u, double v, int basePeriod, int octaves, uint32_t seed) {
  double sum = 0.0, amp = 0.5, norm = 0.0;
  int p = basePeriod;
  for (int i = 0; i < octaves; i++) {
    sum += tileNoise(u, v, p, seed + static_cast<uint32_t>(i) * 1013u) * amp;
    norm += amp;
    amp *= 0.5;
    p *= 2;
  }
  return sum / std::max(1e-6, norm);
}

// Бесшовный клеточный шум Вороного (возвращает F1 и F2-F1 для трещин льда и комков грязи/гальки)
void tileVoronoi(double u, double v, int cells, uint32_t seed, double& outF1, double& outEdge) {
  const double gx = u * cells;
  const double gy = v * cells;
  const int ix = static_cast<int>(std::floor(gx));
  const int iy = static_cast<int>(std::floor(gy));
  double d1 = 1e9, d2 = 1e9;
  for (int oy = -1; oy <= 1; oy++) {
    for (int ox = -1; ox <= 1; ox++) {
      const int cx = ix + ox;
      const int cy = iy + oy;
      const int wx = ((cx % cells) + cells) % cells;
      const int wy = ((cy % cells) + cells) % cells;
      const uint32_t h1 = hashU32(static_cast<uint32_t>(wx), static_cast<uint32_t>(wy), seed);
      const uint32_t h2 = hashU32(static_cast<uint32_t>(wx), static_cast<uint32_t>(wy), seed ^ 0x9e3779b9u);
      const double px = cx + 0.15 + 0.70 * (static_cast<double>(h1 & 0xffffu) / 65536.0);
      const double py = cy + 0.15 + 0.70 * (static_cast<double>(h2 & 0xffffu) / 65536.0);
      const double d = std::hypot(px - gx, py - gy);
      if (d < d1) {
        d2 = d1;
        d1 = d;
      } else if (d < d2) {
        d2 = d;
      }
    }
  }
  outF1 = d1;
  outEdge = d2 - d1;
}

inline uint8_t toByte(double x) {
  return static_cast<uint8_t>(std::clamp(std::lround(x * 255.0), 0l, 255l));
}

struct TerrainTextures {
  TexturePtr detailAlbedo;
  TexturePtr detailNormRough;
  TexturePtr macroMap;
};

// Генерация высокодетализированных тайловых PBR-карт грунта (альбедо + нормали/шероховатость + макро/трещины льда/искры снега)
const TerrainTextures& offroadTerrainTextures() {
  static const auto* tex = new TerrainTextures([] {
    constexpr int S = 256;
    std::vector<double> hField(static_cast<size_t>(S) * S, 0.0);
    std::vector<uint8_t> albPx(static_cast<size_t>(S) * S * 4, 255);
    std::vector<uint8_t> nrPx(static_cast<size_t>(S) * S * 4, 128);
    std::vector<uint8_t> macPx(static_cast<size_t>(S) * S * 4, 128);

    for (int y = 0; y < S; y++) {
      const double v = static_cast<double>(y) / S;
      for (int x = 0; x < S; x++) {
        const double u = static_cast<double>(x) / S;
        const size_t idx = static_cast<size_t>(y) * S + static_cast<size_t>(x);

        const double fbm = tileFbm(u, v, 6, 4, 4111u);
        const double fine = tileFbm(u, v, 24, 3, 7331u);
        double clodF1 = 0.0, clodEdge = 0.0;
        tileVoronoi(u, v, 14, 9127u, clodF1, clodEdge);
        const double clod = std::clamp(1.0 - clodF1 * 1.45, 0.0, 1.0);
        const double pebbleMask = std::clamp((clodEdge < 0.07) ? 0.0 : clod * 0.85, 0.0, 1.0);

        const double h = fbm * 0.52 + fine * 0.28 + clod * 0.26;
        hField[idx] = h;

        // Нейтрально-богатое альбедо микрорельефа (модулируется цветом биома в вершинах)
        const double shade = 0.72 + h * 0.44 + (fine - 0.5) * 0.16;
        const double warm = 1.0 + (clod - 0.35) * 0.09;
        const double cool = 1.0 - (clod - 0.35) * 0.06;
        albPx[idx * 4 + 0] = toByte(std::clamp(shade * warm, 0.35, 1.0));
        albPx[idx * 4 + 1] = toByte(std::clamp(shade * 0.99, 0.35, 1.0));
        albPx[idx * 4 + 2] = toByte(std::clamp(shade * cool, 0.32, 1.0));
        albPx[idx * 4 + 3] = 255;

        // Макрокарта: R=пятнистость почвы/мха, G=трещины льда Вороного, B=кристаллический блеск снега, A=галька русла
        const double macroPatch = tileFbm(u, v, 4, 3, 1841u);
        double iceF1 = 0.0, iceEdge = 0.0;
        tileVoronoi(u, v, 7, 5503u, iceF1, iceEdge);
        const double crack1 = std::clamp(iceEdge / 0.075, 0.0, 1.0);
        double iceF1b = 0.0, iceEdgeb = 0.0;
        tileVoronoi(u + 0.13, v + 0.29, 13, 8821u, iceF1b, iceEdgeb);
        const double crack2 = std::clamp(iceEdgeb / 0.06, 0.0, 1.0);
        const double iceCracks = std::min(crack1, 0.35 + 0.65 * crack2);

        const double sparkleRaw = hashTile(x, y, S, 6421u);
        const double snowSparkle = (sparkleRaw > 0.945) ? ((sparkleRaw - 0.945) / 0.055) : 0.0;

        macPx[idx * 4 + 0] = toByte(macroPatch);
        macPx[idx * 4 + 1] = toByte(iceCracks);
        macPx[idx * 4 + 2] = toByte(snowSparkle);
        macPx[idx * 4 + 3] = toByte(pebbleMask);
      }
    }

    // Карта касательных нормалей из поля высот + шероховатость в альфа-канале
    const double strength = 3.6;
    for (int y = 0; y < S; y++) {
      const int ym = (y - 1 + S) % S;
      const int yp = (y + 1) % S;
      for (int x = 0; x < S; x++) {
        const int xm = (x - 1 + S) % S;
        const int xp = (x + 1) % S;
        const size_t idx = static_cast<size_t>(y) * S + static_cast<size_t>(x);
        const double hL = hField[static_cast<size_t>(y) * S + static_cast<size_t>(xm)];
        const double hR = hField[static_cast<size_t>(y) * S + static_cast<size_t>(xp)];
        const double hD = hField[static_cast<size_t>(ym) * S + static_cast<size_t>(x)];
        const double hU = hField[static_cast<size_t>(yp) * S + static_cast<size_t>(x)];
        double nx = (hL - hR) * strength;
        double ny = (hD - hU) * strength;
        double nz = 1.0;
        const double inv = 1.0 / std::sqrt(nx * nx + ny * ny + nz * nz);
        nx *= inv;
        ny *= inv;
        nz *= inv;
        const double rough = std::clamp(0.55 + (1.0 - hField[idx]) * 0.40, 0.35, 0.98);
        nrPx[idx * 4 + 0] = toByte(nx * 0.5 + 0.5);
        nrPx[idx * 4 + 1] = toByte(ny * 0.5 + 0.5);
        nrPx[idx * 4 + 2] = toByte(nz * 0.5 + 0.5);
        nrPx[idx * 4 + 3] = toByte(rough);
      }
    }

    auto makeRepeat = [](std::vector<uint8_t> px, int w, int h, bool srgb) {
      TexturePtr t = dataTexture(std::move(px), w, h);
      t->wrapS = Wrapping::Repeat;
      t->wrapT = Wrapping::Repeat;
      t->minFilter = Filter::LinearMipmapLinear;
      t->magFilter = Filter::Linear;
      t->anisotropy = 8;
      t->srgb = srgb;
      t->needsUpdate();
      return t;
    };

    TerrainTextures out;
    out.detailAlbedo = makeRepeat(std::move(albPx), S, S, true);
    out.detailNormRough = makeRepeat(std::move(nrPx), S, S, false);
    out.macroMap = makeRepeat(std::move(macPx), S, S, false);
    return out;
  }());
  return *tex;
}

// Текстура коры таёжной ели и сосны (для стволов и бревенчатой гати)
const TexturePtr& spruceBarkTexture() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 256;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = static_cast<double>(y) / S;
      for (int x = 0; x < S; x++) {
        const double u = static_cast<double>(x) / S;
        // Вытянутые вертикальные трещины и чешуйки коры
        const double ridge = tileFbm(u * 2.4, v * 0.55, 10, 4, 2311u);
        const double plate = tileFbm(u * 1.2, v * 1.4, 8, 3, 4729u);
        const double moss = std::clamp((tileFbm(u, v, 5, 3, 9817u) - 0.62) * 3.0, 0.0, 0.55);
        const double crack = std::clamp((ridge - 0.30) * 1.85, 0.0, 1.0);
        double r = (0.14 + crack * 0.20 + plate * 0.08) * (1.0 - moss * 0.45) + moss * 0.14;
        double g = (0.10 + crack * 0.14 + plate * 0.05) * (1.0 - moss * 0.20) + moss * 0.24;
        double b = (0.075 + crack * 0.09 + plate * 0.03) * (1.0 - moss * 0.50) + moss * 0.09;
        const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
        px[i + 0] = toByte(std::clamp(r, 0.04, 0.65));
        px[i + 1] = toByte(std::clamp(g, 0.03, 0.55));
        px[i + 2] = toByte(std::clamp(b, 0.02, 0.45));
        px[i + 3] = 255;
      }
    }
    TexturePtr t = dataTexture(std::move(px), S, S);
    t->wrapS = Wrapping::Repeat;
    t->wrapT = Wrapping::Repeat;
    t->minFilter = Filter::LinearMipmapLinear;
    t->magFilter = Filter::Linear;
    t->anisotropy = 4;
    t->srgb = true;
    t->needsUpdate();
    return t;
  }());
  return *tex;
}

// Альфа-маскированная текстура хвойной еловой лапы с дилатацией кромок (нулевые ореолы на мипмапах)
const TexturePtr& spruceBoughTexture(bool snowy) {
  auto buildBough = [](bool isSnow) {
    constexpr int S = 256;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 0);

    auto plot = [&](int x, int y, double r, double g, double b, uint8_t a) {
      if (x < 0 || x >= S || y < 0 || y >= S) return;
      const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
      if (a >= px[i + 3]) {
        px[i + 0] = toByte(std::clamp(r, 0.0, 1.0));
        px[i + 1] = toByte(std::clamp(g, 0.0, 1.0));
        px[i + 2] = toByte(std::clamp(b, 0.0, 1.0));
        px[i + 3] = a;
      }
    };

    auto drawSeg = [&](double x0, double y0, double x1, double y1, double rad, double r, double g, double b) {
      const int steps = std::max(4, static_cast<int>(std::hypot(x1 - x0, y1 - y0) * 1.8));
      const int ir = std::max(1, static_cast<int>(std::ceil(rad)));
      for (int s = 0; s <= steps; s++) {
        const double t = static_cast<double>(s) / steps;
        const double cx = x0 + (x1 - x0) * t;
        const double cy = y0 + (y1 - y0) * t;
        for (int dy = -ir; dy <= ir; dy++) {
          for (int dx = -ir; dx <= ir; dx++) {
            const double d = std::hypot(dx, dy);
            if (d <= rad) {
              const double shade = 0.88 + 0.16 * (1.0 - d / std::max(0.5, rad));
              plot(static_cast<int>(std::lround(cx)) + dx, static_cast<int>(std::lround(cy)) + dy, r * shade, g * shade, b * shade, 255);
            }
          }
        }
      }
    };

    uint32_t rng = isSnow ? 0x5011e123u : 0x3910a77du;
    // Главная одревесневшая ветвь от основания (нижний центр) к макушке лапы
    drawSeg(S * 0.50, S * 0.04, S * 0.50, S * 0.92, 3.2, 0.24, 0.16, 0.10);

    // Веерные боковые побеги с густой хвоей ели
    auto drawShoot = [&](double bx, double by, double ang, double len, double widthScale, double depthTone) {
      const double ex = bx + std::cos(ang) * len;
      const double ey = by + std::sin(ang) * len;
      drawSeg(bx, by, ex, ey, 1.8 * widthScale, 0.22, 0.15, 0.09);

      const int needles = std::max(14, static_cast<int>(len * 0.65));
      for (int k = 0; k < needles; k++) {
        const double t = static_cast<double>(k) / std::max(1, needles - 1);
        const double px0 = bx + (ex - bx) * t;
        const double py0 = by + (ey - by) * t;
        const double taper = 1.0 - t * 0.58;
        for (const double side : {-1.0, 1.0}) {
          const double jitter = (rand01(rng) - 0.5) * 0.34;
          const double na = ang + side * (0.58 + jitter);
          const double nLen = (11.0 + rand01(rng) * 9.0) * widthScale * taper;
          const double tipBoost = 0.78 + 0.44 * t + rand01(rng) * 0.16;
          double nr = 0.14 * depthTone * tipBoost;
          double ng = 0.31 * depthTone * tipBoost;
          double nb = 0.13 * depthTone * tipBoost;
          if (isSnow && (t > 0.25) && rand01(rng) > 0.46) {
            const double frost = 0.58 + rand01(rng) * 0.34;
            nr = nr * (1.0 - frost) + 0.84 * frost;
            ng = ng * (1.0 - frost) + 0.90 * frost;
            nb = nb * (1.0 - frost) + 0.96 * frost;
          }
          drawSeg(px0, py0, px0 + std::cos(na) * nLen, py0 + std::sin(na) * nLen, 1.65 * widthScale, nr, ng, nb);
        }
      }
    };

    // 9 ярусов парных боковых побегов вдоль еловой лапы
    for (int i = 0; i < 9; i++) {
      const double u = 0.09 + static_cast<double>(i) * 0.092;
      const double by = S * u;
      const double env = std::sin(std::clamp((1.0 - u) * 1.15, 0.08, 1.0) * (PI * 0.58));
      const double shootLen = S * (0.16 + 0.29 * env) * (0.90 + rand01(rng) * 0.18);
      const double depthTone = 0.78 + u * 0.36;
      for (const double side : {-1.0, 1.0}) {
        const double spread = (side > 0 ? 0.0 : PI) + (side > 0 ? 0.48 : -0.48) + (rand01(rng) - 0.5) * 0.16;
        drawShoot(S * 0.50, by, spread, shootLen, 0.75 + 0.35 * env, depthTone);
      }
    }
    // Центральный густой побег к вершине лапы
    drawShoot(S * 0.50, S * 0.18, PI * 0.5, S * 0.76, 1.0, 1.05);

    // 6-проходная дилатация цвета кромок в прозрачные пиксели (исключает тёмные ореолы на мипмапах)
    std::vector<uint8_t> tmp = px;
    for (int pass = 0; pass < 6; pass++) {
      tmp = px;
      for (int y = 0; y < S; y++) {
        for (int x = 0; x < S; x++) {
          const size_t idx = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
          if (px[idx + 3] > 0) continue;
          int sr = 0, sg = 0, sb = 0, cnt = 0;
          for (int dy = -1; dy <= 1; dy++) {
            const int ny = y + dy;
            if (ny < 0 || ny >= S) continue;
            for (int dx = -1; dx <= 1; dx++) {
              const int nx = x + dx;
              if (nx < 0 || nx >= S) continue;
              const size_t ni = (static_cast<size_t>(ny) * S + static_cast<size_t>(nx)) * 4;
              if (px[ni + 3] > 128 || (pass > 0 && (px[ni + 0] | px[ni + 1] | px[ni + 2]) != 0)) {
                sr += px[ni + 0];
                sg += px[ni + 1];
                sb += px[ni + 2];
                cnt++;
              }
            }
          }
          if (cnt > 0) {
            tmp[idx + 0] = static_cast<uint8_t>(sr / cnt);
            tmp[idx + 1] = static_cast<uint8_t>(sg / cnt);
            tmp[idx + 2] = static_cast<uint8_t>(sb / cnt);
          }
        }
      }
      px.swap(tmp);
    }

    TexturePtr t = dataTexture(std::move(px), S, S);
    t->wrapS = Wrapping::ClampToEdge;
    t->wrapT = Wrapping::ClampToEdge;
    t->minFilter = Filter::LinearMipmapLinear;
    t->magFilter = Filter::Linear;
    t->anisotropy = 4;
    t->srgb = true;
    t->needsUpdate();
    return t;
  };
  static const auto* greenTex = new TexturePtr(buildBough(false));
  static const auto* snowTex = new TexturePtr(buildBough(true));
  return snowy ? *snowTex : *greenTex;
}

// Текстура замшелого гранитного валуна (с трещинами и природным мхом)
const TexturePtr& mossyRockTexture() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 256;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = static_cast<double>(y) / S;
      for (int x = 0; x < S; x++) {
        const double u = static_cast<double>(x) / S;
        const double strata = tileFbm(u * 1.4, v * 2.2, 6, 4, 6101u);
        const double grit = tileFbm(u, v, 24, 3, 3319u);
        double f1 = 0.0, edge = 0.0;
        tileVoronoi(u, v, 8, 7741u, f1, edge);
        const double crevice = std::clamp(edge / 0.09, 0.35, 1.0);
        const double base = (0.30 + strata * 0.28 + (grit - 0.5) * 0.14) * crevice;
        const double lichen = std::clamp((tileFbm(u, v, 5, 3, 8111u) - 0.56) * 2.6, 0.0, 0.52);
        const double r = base * 0.96 * (1.0 - lichen * 0.35) + lichen * 0.18;
        const double g = base * 1.00 * (1.0 - lichen * 0.12) + lichen * 0.30;
        const double b = base * 1.02 * (1.0 - lichen * 0.48) + lichen * 0.11;
        const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
        px[i + 0] = toByte(std::clamp(r, 0.06, 0.85));
        px[i + 1] = toByte(std::clamp(g, 0.06, 0.85));
        px[i + 2] = toByte(std::clamp(b, 0.06, 0.85));
        px[i + 3] = 255;
      }
    }
    TexturePtr t = dataTexture(std::move(px), S, S);
    t->wrapS = Wrapping::Repeat;
    t->wrapT = Wrapping::Repeat;
    t->minFilter = Filter::LinearMipmapLinear;
    t->magFilter = Filter::Linear;
    t->srgb = true;
    t->needsUpdate();
    return t;
  }());
  return *tex;
}

// ----------------------------------------------------------------------------- Геометрия 3D-ели (без конусов!) и колотых валунов

struct ConiferTemplate {
  GeometryPtr trunkGeo;
  GeometryPtr boughGeo;
};

// Построение реалистичной 3D-ели единичной высоты 1.0 (ствол + ветви + многоярусные поникающие хвойные лапы)
const ConiferTemplate& spruceTemplate() {
  static const auto* tpl = new ConiferTemplate([] {
    // 1. Ствол с корневыми наплывами + нижние сухие сучья
    std::vector<float> tPos, tNor, tUv;
    std::vector<uint32_t> tIdx;
    auto pushCylinder = [&](double y0, double y1, double r0, double r1, int seg, double ox0, double oz0, double ox1, double oz1) {
      const uint32_t base = static_cast<uint32_t>(tPos.size() / 3);
      for (int row = 0; row <= 1; row++) {
        const double y = row == 0 ? y0 : y1;
        const double r = row == 0 ? r0 : r1;
        const double ox = row == 0 ? ox0 : ox1;
        const double oz = row == 0 ? oz0 : oz1;
        for (int s = 0; s <= seg; s++) {
          const double a = 2.0 * PI * s / seg;
          const double ca = std::cos(a), sa = std::sin(a);
          const double flare = (row == 0 && y0 < 0.02) ? (1.0 + 0.16 * std::sin(a * 4.0)) : 1.0;
          tPos.insert(tPos.end(), {static_cast<float>(ox + ca * r * flare), static_cast<float>(y), static_cast<float>(oz + sa * r * flare)});
          tNor.insert(tNor.end(), {static_cast<float>(ca), 0.10f, static_cast<float>(sa)});
          tUv.insert(tUv.end(), {static_cast<float>(s) / seg * 2.0f, static_cast<float>(y * 4.5)});
        }
      }
      for (int s = 0; s < seg; s++) {
        const uint32_t a = base + static_cast<uint32_t>(s);
        const uint32_t b = a + static_cast<uint32_t>(seg + 1);
        tIdx.insert(tIdx.end(), {a, b, a + 1, a + 1, b, b + 1});
      }
    };

    // Ствол из 4 слегка изгибающихся секций (высота 0 .. 0.94)
    pushCylinder(-0.04, 0.18, 0.036, 0.025, 8, 0.0, 0.0, 0.005, -0.004);
    pushCylinder(0.18, 0.46, 0.025, 0.018, 7, 0.005, -0.004, -0.004, 0.006);
    pushCylinder(0.46, 0.74, 0.018, 0.011, 6, -0.004, 0.006, 0.003, 0.002);
    pushCylinder(0.74, 0.94, 0.011, 0.004, 5, 0.003, 0.002, 0.0, 0.0);

    auto trunkGeo = make<BufferGeometry>();
    trunkGeo->setAttribute("position", attr(std::move(tPos), 3));
    trunkGeo->setAttribute("normal", attr(std::move(tNor), 3));
    trunkGeo->setAttribute("uv", attr(std::move(tUv), 2));
    trunkGeo->setIndex(tIdx);
    trunkGeo->computeBoundingSphere();

    // 2. Многоярусные поникающие хвойные лапы (8 ярусов + вертикальные крестовые вершинные побеги, 0 конусов!)
    std::vector<float> bPos, bNor, bUv, bCol;
    std::vector<uint32_t> bIdx;

    // Добавляет изогнутую 3D-лапу (2 сегмента по длине с естественным прогибом и V-образной чашей)
    auto addBough = [&](double yRoot, double azimuth, double length, double width, double droop, double twist, double aoInner, double aoOuter) {
      const double ca = std::cos(azimuth);
      const double sa = std::sin(azimuth);
      const double rx = -sa;
      const double rz = ca;
      const double ct = std::cos(twist);
      const double st = std::sin(twist);

      // 3 поперечных ряда (корень, середина, кончик) × 3 вершины по ширине (левый край, хребет, правый край)
      const uint32_t base = static_cast<uint32_t>(bPos.size() / 3);
      for (int row = 0; row < 3; row++) {
        const double v = row * 0.5;
        const double dist = length * v;
        // Плавный прогиб вниз на середине и лёгкий подъём кончика еловой лапы
        const double yCur = yRoot - droop * (v * 0.85) + (row == 2 ? droop * 0.14 : 0.0);
        const double wScale = (row == 0) ? 0.55 : (row == 1 ? 1.0 : 0.72);
        const double halfW = width * 0.5 * wScale;
        const double ao = aoInner + (aoOuter - aoInner) * v;

        for (int col = 0; col < 3; col++) {
          const double side = static_cast<double>(col - 1);  // -1, 0, +1
          const double u = col * 0.5;
          const double dip = (col == 1) ? 0.025 * width : -0.02 * width;
          const double lx = side * halfW * ct;
          const double ly = dip + side * halfW * st;
          const double px = ca * dist + rx * lx;
          const double py = yCur + ly;
          const double pz = sa * dist + rz * lx;

          // Наружные сглаженные нормали кроны для объёмного солнечного освещения
          double nx = ca * 0.55 + rx * side * 0.35;
          double ny = 0.72;
          double nz = sa * 0.55 + rz * side * 0.35;
          const double nl = std::sqrt(nx * nx + ny * ny + nz * nz);
          bPos.insert(bPos.end(), {static_cast<float>(px), static_cast<float>(py), static_cast<float>(pz)});
          bNor.insert(bNor.end(), {static_cast<float>(nx / nl), static_cast<float>(ny / nl), static_cast<float>(nz / nl)});
          bUv.insert(bUv.end(), {static_cast<float>(u), static_cast<float>(v)});
          const float shade = static_cast<float>(ao * (col == 1 ? 0.92 : 1.04));
          bCol.insert(bCol.end(), {shade, shade, shade});
        }
      }
      for (int row = 0; row < 2; row++) {
        for (int col = 0; col < 2; col++) {
          const uint32_t a = base + static_cast<uint32_t>(row * 3 + col);
          const uint32_t b = a + 1;
          const uint32_t c = a + 3;
          const uint32_t d = c + 1;
          bIdx.insert(bIdx.end(), {a, b, c, b, d, c});
        }
      }
    };

    uint32_t r = 0x51a0321u;
    constexpr int TIERS = 9;
    const double golden = 2.399963229728653;
    for (int t = 0; t < TIERS; t++) {
      const double frac = static_cast<double>(t) / (TIERS - 1);  // 0 снизу -> 1 к вершине
      const double yTier = 0.16 + frac * 0.73;
      const double radProfile = std::pow(1.0 - frac * 0.84, 0.78);
      const int branches = (t < 3) ? 6 : (t < 6 ? 5 : 4);
      for (int b = 0; b < branches; b++) {
        const double az = t * golden + (2.0 * PI * b / branches) + (rand01(r) - 0.5) * 0.35;
        const double len = (0.28 * radProfile + 0.05) * (0.85 + rand01(r) * 0.30);
        const double wid = len * (0.78 + rand01(r) * 0.22);
        const double droop = (0.095 - frac * 0.055) * (0.8 + rand01(r) * 0.4);
        const double twist = (rand01(r) - 0.5) * 0.42;
        const double aoIn = 0.44 + frac * 0.22;
        const double aoOut = 0.88 + frac * 0.16;
        addBough(yTier + (rand01(r) - 0.5) * 0.03, az, len, wid, droop, twist, aoIn, aoOut);
      }
    }

    // Вертикальные скрещенные хвойные шпили на самой верхушке (0.80 .. 1.04), чтобы силуэт был острым и живым
    for (int k = 0; k < 3; k++) {
      const double az = k * (PI / 3.0);
      const double ca = std::cos(az), sa = std::sin(az);
      const double hw = 0.075;
      const double y0 = 0.78, y1 = 1.03;
      const uint32_t base = static_cast<uint32_t>(bPos.size() / 3);
      const std::array<std::array<double, 5>, 4> pts = {{
          {-ca * hw, y0, -sa * hw, 0.0, 0.0},
          {ca * hw, y0, sa * hw, 1.0, 0.0},
          {-ca * hw * 0.55, y1, -sa * hw * 0.55, 0.0, 1.0},
          {ca * hw * 0.55, y1, sa * hw * 0.55, 1.0, 1.0},
      }};
      for (const auto& p : pts) {
        bPos.insert(bPos.end(), {static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])});
        bNor.insert(bNor.end(), {static_cast<float>(p[0] * 3.0), 0.92f, static_cast<float>(p[2] * 3.0)});
        bUv.insert(bUv.end(), {static_cast<float>(p[3]), static_cast<float>(p[4])});
        const float sh = static_cast<float>(0.85 + 0.20 * p[4]);
        bCol.insert(bCol.end(), {sh, sh, sh});
      }
      bIdx.insert(bIdx.end(), {base, base + 1, base + 2, base + 1, base + 3, base + 2});
    }

    auto boughGeo = make<BufferGeometry>();
    boughGeo->setAttribute("position", attr(std::move(bPos), 3));
    boughGeo->setAttribute("normal", attr(std::move(bNor), 3));
    boughGeo->setAttribute("uv", attr(std::move(bUv), 2));
    boughGeo->setAttribute("color", attr(std::move(bCol), 3));
    boughGeo->setIndex(bIdx);
    boughGeo->computeBoundingSphere();

    return ConiferTemplate{trunkGeo, boughGeo};
  }());
  return *tpl;
}

// Скульптурный колотый гранитный валун с плоским основанием и замшелой шапкой (вместо 8-гранного шара)
const GeometryPtr& sculptedBoulderGeometry() {
  static const auto* geo = new GeometryPtr([] {
    GeometryPtr g = icosahedronGeometry(1.0, 2);
    const AttrPtr pos = g->position();
    const size_t n = pos->count();
    std::vector<float> uvs(n * 2, 0.0f);
    std::vector<float> cols(n * 3, 1.0f);

    // 7 секущих сколов и многочастотное 3D-смещение граней гранита
    const std::array<Vector3, 6> planes = {{
        Vector3(0.75, 0.55, 0.36).normalize(),
        Vector3(-0.68, 0.42, 0.60).normalize(),
        Vector3(0.22, 0.64, -0.74).normalize(),
        Vector3(-0.45, 0.30, -0.84).normalize(),
        Vector3(0.86, -0.15, -0.49).normalize(),
        Vector3(-0.82, 0.25, -0.51).normalize(),
    }};

    for (size_t i = 0; i < n; i++) {
      Vector3 p(pos->getX(i), pos->getY(i), pos->getZ(i));
      const Vector3 dir = p.clone().normalize();
      double r = 0.92;
      // Сколы породы
      for (const Vector3& pl : planes) {
        const double d = dir.dot(pl);
        if (d > 0.58) r -= (d - 0.58) * 0.55;
      }
      // Мелкая фактурная ребристость
      const double n1 = std::sin(dir.x * 4.7 + dir.z * 3.1) * std::cos(dir.y * 5.2 - dir.x * 2.3);
      const double n2 = std::sin(dir.x * 9.3 - dir.y * 7.8 + dir.z * 8.1);
      r += n1 * 0.11 + n2 * 0.045;
      p.copy(dir).multiplyScalar(r);
      // Приплюснутое естественное основание и чуть вытянутый силуэт
      p.x *= 1.18;
      p.z *= 0.96;
      if (p.y < -0.25) p.y = -0.25 + (p.y + 0.25) * 0.35;
      p.y += 0.36;
      pos->setXYZ(i, p.x, p.y, p.z);

      // Сферическая проекция UV для текстуры гранита
      const double u = std::atan2(dir.z, dir.x) / (2.0 * PI) + 0.5;
      const double v = dir.y * 0.5 + 0.5;
      uvs[i * 2 + 0] = static_cast<float>(u * 2.0);
      uvs[i * 2 + 1] = static_cast<float>(v * 2.0);

      // Моховая шапка сверху + тёмное AO у основания
      const double moss = std::clamp((dir.y - 0.35) * 1.65, 0.0, 0.65);
      const double ao = std::clamp(0.55 + (p.y / 1.2) * 0.55, 0.45, 1.05);
      cols[i * 3 + 0] = static_cast<float>(ao * (1.0 - moss * 0.42));
      cols[i * 3 + 1] = static_cast<float>(ao * (1.0 - moss * 0.10));
      cols[i * 3 + 2] = static_cast<float>(ao * (1.0 - moss * 0.52));
    }
    g->setAttribute("uv", attr(std::move(uvs), 2));
    g->setAttribute("color", attr(std::move(cols), 3));
    g->computeVertexNormals();
    g->computeBoundingSphere();
    return g;
  }());
  return *geo;
}

// Скульптурная треснувшая льдина для frozen_river (6-угольная плита со скошенными гранями)
const GeometryPtr& iceFloeGeometry() {
  static const auto* geo = new GeometryPtr([] {
    constexpr int SIDES = 7;
    std::vector<float> pos, nor, col;
    std::vector<uint32_t> idx;
    const std::array<double, SIDES> rad = {1.05, 0.86, 1.12, 0.78, 0.98, 1.08, 0.84};
    const double hTop = 0.08, hBot = -0.07;

    // Верхняя крышка
    pos.insert(pos.end(), {0.0f, static_cast<float>(hTop), 0.0f});
    nor.insert(nor.end(), {0.0f, 1.0f, 0.0f});
    col.insert(col.end(), {0.88f, 0.94f, 0.99f});
    for (int i = 0; i < SIDES; i++) {
      const double a = 2.0 * PI * i / SIDES;
      pos.insert(pos.end(), {static_cast<float>(std::cos(a) * rad[i]), static_cast<float>(hTop), static_cast<float>(std::sin(a) * rad[i])});
      nor.insert(nor.end(), {0.0f, 1.0f, 0.0f});
      col.insert(col.end(), {0.78f, 0.90f, 0.98f});
    }
    for (int i = 0; i < SIDES; i++) {
      idx.insert(idx.end(), {0u, static_cast<uint32_t>(1 + (i + 1) % SIDES), static_cast<uint32_t>(1 + i)});
    }
    // Ледяные бирюзовые борта
    const uint32_t sb = static_cast<uint32_t>(pos.size() / 3);
    for (int i = 0; i < SIDES; i++) {
      const double a = 2.0 * PI * i / SIDES;
      const double ca = std::cos(a), sa = std::sin(a);
      pos.insert(pos.end(), {static_cast<float>(ca * rad[i]), static_cast<float>(hTop), static_cast<float>(sa * rad[i])});
      nor.insert(nor.end(), {static_cast<float>(ca), 0.15f, static_cast<float>(sa)});
      col.insert(col.end(), {0.58f, 0.82f, 0.94f});
      pos.insert(pos.end(), {static_cast<float>(ca * rad[i] * 1.05), static_cast<float>(hBot), static_cast<float>(sa * rad[i] * 1.05)});
      nor.insert(nor.end(), {static_cast<float>(ca), -0.15f, static_cast<float>(sa)});
      col.insert(col.end(), {0.32f, 0.62f, 0.80f});
    }
    for (int i = 0; i < SIDES; i++) {
      const uint32_t a0 = sb + static_cast<uint32_t>(i * 2);
      const uint32_t a1 = a0 + 1;
      const uint32_t b0 = sb + static_cast<uint32_t>(((i + 1) % SIDES) * 2);
      const uint32_t b1 = b0 + 1;
      idx.insert(idx.end(), {a0, b0, a1, b0, b1, a1});
    }
    auto g = make<BufferGeometry>();
    g->setAttribute("position", attr(std::move(pos), 3));
    g->setAttribute("normal", attr(std::move(nor), 3));
    g->setAttribute("color", attr(std::move(col), 3));
    g->setIndex(idx);
    g->computeBoundingSphere();
    return g;
  }());
  return *geo;
}

// ----------------------------------------------------------------------------- Материалы PBR (рельеф, хвойная листва, речная вода, брызги)

// PBR-материал деформируемого рельефа: альбедо+нормали+макро + живой влажный блеск в нарезанных колеях (aSplat.x)
MaterialPtr makeTerrainMaterial() {
  const TerrainTextures& tex = offroadTerrainTextures();
  MaterialPtr mat = phong({
      .color = Color(0xffffff),
      .map = tex.detailAlbedo,
      .vertexColors = true,
      .specular = Color(0x3a3e44),
      .shininess = 24.0,
  });

  auto patch = std::make_shared<ShaderPatch>();
  patch->key = "offroad-pbr-terrain-v1";
  patch->uniform("uOrNormRough", uniform(tex.detailNormRough));
  patch->uniform("uOrMacro", uniform(tex.macroMap));

  patch->after(ShaderPatch::Vertex, "common", R"GLSL(
attribute vec4 aSplat;
varying vec4 vOrSplat;
varying vec3 vOrWorldPos;
varying float vOrUp;
)GLSL");

  patch->after(ShaderPatch::Vertex, "project_vertex", R"GLSL(
vOrSplat = aSplat;
vOrWorldPos = (modelMatrix * vec4(transformed, 1.0)).xyz;
vOrUp = clamp(normal.y, 0.0, 1.0);
)GLSL");

  patch->after(ShaderPatch::Fragment, "common", R"GLSL(
uniform sampler2D uOrNormRough;
uniform sampler2D uOrMacro;
varying vec4 vOrSplat;
varying vec3 vOrWorldPos;
varying float vOrUp;
float fsOrWet = 0.0;
float fsOrIce = 0.0;

mat3 fsOrTangentFrame(vec3 eyePos, vec3 surfNorm, vec2 tUv) {
  vec3 q0 = dFdx(eyePos);
  vec3 q1 = dFdy(eyePos);
  vec2 st0 = dFdx(tUv);
  vec2 st1 = dFdy(tUv);
  vec3 N = surfNorm;
  vec3 q1perp = cross(q1, N);
  vec3 q0perp = cross(N, q0);
  vec3 T = q1perp * st0.x + q0perp * st1.x;
  vec3 B = q1perp * st0.y + q0perp * st1.y;
  float det = max(dot(T, T), dot(B, B));
  float sc = (det == 0.0) ? 0.0 : inversesqrt(det);
  return mat3(T * sc, B * sc, N);
}
)GLSL");

  patch->after(ShaderPatch::Fragment, "color_fragment", R"GLSL(
{
  vec2 uvMacro = vMapUv * 0.21 + vec2(0.17, 0.31);
  vec2 uvRot = vec2(vMapUv.x * 0.707 - vMapUv.y * 0.707, vMapUv.x * 0.707 + vMapUv.y * 0.707) * 0.43;
  vec4 detail2 = texture2D(map, uvRot);
  vec4 mac = texture2D(uOrMacro, uvMacro);

  // Смешиваем 2 масштаба микрорельефа + макро-пятнистость, чтобы полностью убрать тайлинг
  diffuseColor.rgb *= mix(vec3(0.84), vec3(1.16), detail2.rgb) * (0.86 + mac.r * 0.28);

  fsOrWet = clamp(vOrSplat.x, 0.0, 1.0);
  float isSnow = clamp(vOrSplat.y, 0.0, 1.0);
  float isMud = clamp(vOrSplat.z, 0.0, 1.0);
  fsOrIce = clamp(vOrSplat.w, 0.0, 1.0);

  // Галька и каменистость на крутых склонах и в русле
  float cobble = mac.a * (0.35 + 0.65 * isMud);
  diffuseColor.rgb = mix(diffuseColor.rgb, diffuseColor.rgb * 0.82 + vec3(0.06, 0.055, 0.048), cobble * 0.22);

  // Влажная грязь и нарезанная колея темнеют (мокрый грунт глубже поглощает свет)
  diffuseColor.rgb *= mix(1.0, 0.56, fsOrWet * (1.0 - fsOrIce * 0.7));

  // Снежная зернистость и трещины голубого речного льда
  if (isSnow > 0.05 && fsOrIce < 0.35) {
    float spark = texture2D(uOrMacro, vMapUv * 2.4).b;
    diffuseColor.rgb += vec3(0.24, 0.27, 0.32) * spark * isSnow;
  }
  if (fsOrIce > 0.05) {
    float crackMask = 1.0 - smoothstep(0.08, 0.42, mac.g);
    diffuseColor.rgb = mix(diffuseColor.rgb, vec3(0.88, 0.95, 1.0), crackMask * fsOrIce * 0.65);
  }
}
)GLSL");

  patch->after(ShaderPatch::Fragment, "normal_fragment_maps", R"GLSL(
{
  vec4 nr1 = texture2D(uOrNormRough, vMapUv);
  vec4 nr2 = texture2D(uOrNormRough, vMapUv * 0.37 + vec2(0.41, 0.19));
  vec3 mapN = normalize(mix(nr1.xyz * 2.0 - 1.0, nr2.xyz * 2.0 - 1.0, 0.35));
  // Стоячая вода в колее и гладкий лёд сглаживают микронормаль для зеркального блика
  float smoothK = clamp(fsOrWet * 0.58 + fsOrIce * 0.72, 0.0, 0.85);
  mapN.xy *= mix(1.15, 0.22, smoothK);
  mapN = normalize(mapN);
  mat3 tbn = fsOrTangentFrame(-vViewPosition, normal, vMapUv);
  normal = normalize(tbn * mapN);
}
)GLSL");

  patch->after(ShaderPatch::Fragment, "lights_phong_fragment", R"GLSL(
{
  float roughMap = texture2D(uOrNormRough, vMapUv).a;
  // Влажный блеск концентрируется на дне нарезанных колей и пологих берегах (без пересвета на крутых откосах)
  float flatMask = smoothstep(0.68, 0.96, vOrUp);
  float wetBoost = clamp((fsOrWet * 1.10 * flatMask) + fsOrIce * 0.85, 0.0, 1.0);
  float drySpec = (1.0 - roughMap) * 0.10;
  material.specularColor = mix(vec3(drySpec), vec3(0.46, 0.50, 0.54), wetBoost);
  material.specularShininess = mix(14.0, 105.0, wetBoost);
  material.specularStrength = mix(0.22, 0.85, wetBoost);
}
)GLSL");

  // Френелевское отражение неба в мокрых колеях и на речном льду
  patch->before(ShaderPatch::Fragment, "opaque_fragment", R"GLSL(
{
  float flatMask = smoothstep(0.70, 0.96, vOrUp);
  float sheen = clamp((fsOrWet * 0.80 * flatMask) + fsOrIce * 0.72, 0.0, 1.0);
  if (sheen > 0.02) {
    vec3 V = normalize(vViewPosition);
    float ndotv = clamp(dot(normal, V), 0.0, 1.0);
    float fres = pow(1.0 - ndotv, 3.8);
    vec3 skyRef = mix(vec3(0.36, 0.48, 0.60), vec3(0.62, 0.72, 0.82), fres);
    outgoingLight += skyRef * (0.04 + 0.24 * fres) * sheen;
  }
}
)GLSL");

  mat->patch = patch;
  return mat;
}

// Материал хвойных лап с мягким wrap-освещением (исключает чёрные тени внутри крон)
MaterialPtr makeSpruceBoughMaterial(bool snowy) {
  MaterialPtr mat = lambert({
      .color = Color(0xffffff),
      .map = spruceBoughTexture(snowy),
      .vertexColors = true,
      .side = Side::Double,
      .alphaTest = 0.42,
  });
  auto patch = std::make_shared<ShaderPatch>();
  patch->key = snowy ? "offroad-spruce-snow-v1" : "offroad-spruce-green-v1";
  patch->before(ShaderPatch::Fragment, "opaque_fragment", R"GLSL(
// Мягкая просвечиваемость хвои, чтобы теневая сторона кроны сохраняла объём
outgoingLight += diffuseColor.rgb * vec3(0.11, 0.14, 0.11);
)GLSL");
  mat->patch = patch;
  return mat;
}

// Анимированный шейдер речной/болотной воды (Fresnel + двух-октавная рябь по течению + береговая пена)
MaterialPtr makeRiverWaterMaterial(const std::string& mapId, const UniformPtr& uTime, const UniformPtr& uFlow) {
  const Color shallowCol = (mapId == "swamp_crossing") ? Color(0x3a4424) : (mapId == "frozen_river" ? Color(0x2d6888) : Color(0x3b584e));
  const Color deepCol = (mapId == "swamp_crossing") ? Color(0x1b2414) : (mapId == "frozen_river" ? Color(0x0c2c44) : Color(0x13303d));
  const Color foamCol = (mapId == "swamp_crossing") ? Color(0x889174) : Color(0xdce8f2);

  const char* const VS = R"GLSL(
attribute float aDepth;
varying vec3 vWorldPos;
varying float vDepth;
#include <fog_pars_vertex>
void main() {
  vDepth = aDepth;
  vec4 wp = modelMatrix * vec4(position, 1.0);
  vWorldPos = wp.xyz;
  vec4 mvPosition = viewMatrix * wp;
  gl_Position = projectionMatrix * mvPosition;
  #include <fog_vertex>
}
)GLSL";

  const char* const FS = R"GLSL(
uniform float uTime;
uniform vec2 uFlow;
uniform vec3 uShallow;
uniform vec3 uDeep;
uniform vec3 uFoam;
varying vec3 vWorldPos;
varying float vDepth;
#include <fog_pars_fragment>

float hash21(vec2 p) {
  p = fract(p * vec2(123.34, 456.21));
  p += dot(p, p + 45.32);
  return fract(p.x * p.y);
}

float vnoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(mix(hash21(i), hash21(i + vec2(1.0, 0.0)), u.x),
             mix(hash21(i + vec2(0.0, 1.0)), hash21(i + vec2(1.0, 1.0)), u.x), u.y);
}

float waveH(vec2 p) {
  vec2 flow = uFlow * uTime;
  float o1 = vnoise(p * 0.62 - flow * 0.55);
  float o2 = vnoise(vec2(p.x * 1.15 - p.y * 0.72, p.x * 0.72 + p.y * 1.15) * 1.15 - flow * 1.05 + vec2(3.7, 1.9));
  float o3 = vnoise(p * 2.8 + vec2(-flow.y, flow.x) * 0.45);
  return o1 * 0.52 + o2 * 0.34 + o3 * 0.14;
}

void main() {
  if (vDepth < -0.14) discard;
  vec2 p = vWorldPos.xz;
  float eps = 0.12;
  float h0 = waveH(p);
  float hx = waveH(p + vec2(eps, 0.0));
  float hz = waveH(p + vec2(0.0, eps));
  vec3 N = normalize(vec3((h0 - hx) * 1.65, 1.0, (h0 - hz) * 1.65));

  vec3 V = normalize(cameraPosition - vWorldPos);
  vec3 sunDir = normalize(vec3(0.32, 0.64, 0.70));
  vec3 R = reflect(-V, N);

  float ndotv = clamp(dot(N, V), 0.0, 1.0);
  float fresnel = 0.04 + 0.96 * pow(1.0 - ndotv, 4.2);

  // Отражение неба и таёжной дымки
  float skyT = clamp(R.y * 1.35 + 0.12, 0.0, 1.0);
  vec3 skyCol = mix(vec3(0.68, 0.78, 0.86), vec3(0.24, 0.48, 0.78), skyT);

  float depthK = clamp(vDepth / 1.15, 0.0, 1.0);
  vec3 bodyCol = mix(uShallow, uDeep, depthK);
  vec3 col = mix(bodyCol, skyCol, clamp(fresnel * 0.85 + 0.08, 0.0, 0.92));

  // Солнечный блик по ряби
  vec3 H = normalize(sunDir + V);
  float spec = pow(clamp(dot(N, H), 0.0, 1.0), 120.0) * 1.35 + pow(clamp(dot(N, H), 0.0, 1.0), 22.0) * 0.18;
  col += vec3(1.0, 0.96, 0.86) * spec;

  // Анимированная береговая пена и мелководный кант (мягкая естественная кромка без белой полосы на дальних склонах)
  float edgeBand = (1.0 - smoothstep(0.0, 0.20, abs(vDepth))) * smoothstep(-0.02, 0.05, vDepth);
  float foamNoise = smoothstep(0.46, 0.78, h0 + edgeBand * 0.25);
  float foam = edgeBand * foamNoise * 0.36;
  col = mix(col, uFoam, foam);

  float alpha = smoothstep(-0.02, 0.12, vDepth) * mix(0.64, 0.92, clamp(depthK + fresnel * 0.50 + foam, 0.0, 1.0));
  gl_FragColor = vec4(col, alpha);
  #include <tonemapping_fragment>
  #include <colorspace_fragment>
  #include <fog_fragment>
}
)GLSL";

  return shaderMaterial(
      VS, FS,
      {
          {"uTime", uTime},
          {"uFlow", uFlow},
          {"uShallow", uniform(shallowCol)},
          {"uDeep", uniform(deepCol)},
          {"uFoam", uniform(foamCol)},
      },
      {.transparent = true, .side = Side::Double, .depthWrite = false, .fog = true});
}

// Цвет биома и параметры PBR-сплиттинга (wetness, snow, mud, ice) для каждой ячейки рельефа
void surfaceBiomeAndSplat(const OffroadTerrain::Cell& c, double wx, double wz, double slope,
                          float& r, float& g, float& b, float& outWet, float& outSnow, float& outMud, float& outIce) {
  const float rutDark = std::clamp(c.rutDepth * 0.95f, 0.0f, 0.52f);
  const float waterProx = std::clamp(static_cast<float>((c.waterY - (c.baseH - c.rutDepth) + 0.38f) / 0.55f), 0.0f, 1.0f);
  const double var = 0.90 + 0.20 * std::sin(wx * 0.11 + wz * 0.09) * std::cos(wx * 0.06 - wz * 0.13);

  outWet = std::clamp(c.rutDepth * 2.15f + waterProx * 0.55f, 0.0f, 1.0f);
  outSnow = 0.0f;
  outMud = 0.0f;
  outIce = 0.0f;

  switch (c.surface) {
    case OffroadSurface::Dirt: {
      // Мшистый лесной покров с каменистыми проплешинами на крутых склонах
      const float rock = std::clamp(static_cast<float>((slope - 0.18) * 2.2), 0.0f, 0.70f);
      r = static_cast<float>((0.17 * var) * (1.0 - rock) + 0.28 * rock);
      g = static_cast<float>((0.25 * var) * (1.0 - rock) + 0.27 * rock);
      b = static_cast<float>((0.11 * var) * (1.0 - rock) + 0.24 * rock);
      r = std::max(0.03f, r - rutDark * 0.14f);
      g = std::max(0.04f, g - rutDark * 0.17f);
      b = std::max(0.02f, b - rutDark * 0.08f);
      break;
    }
    case OffroadSurface::Mud:
      r = std::max(0.03f, static_cast<float>(0.18 * var) - rutDark * 0.12f);
      g = std::max(0.02f, static_cast<float>(0.12 * var) - rutDark * 0.085f);
      b = std::max(0.015f, static_cast<float>(0.072 * var) - rutDark * 0.05f);
      outMud = 0.95f;
      outWet = std::max(outWet, std::clamp(0.28f + c.rutDepth * 2.6f, 0.0f, 1.0f));
      break;
    case OffroadSurface::DeepSwamp:
      r = std::max(0.02f, static_cast<float>(0.095 * var) - rutDark * 0.05f);
      g = std::max(0.025f, static_cast<float>(0.115 * var) - rutDark * 0.06f);
      b = std::max(0.015f, static_cast<float>(0.060 * var) - rutDark * 0.035f);
      outMud = 1.0f;
      outWet = std::max(outWet, 0.72f);
      break;
    case OffroadSurface::DeepSnow:
      r = 0.91f - rutDark * 0.50f;
      g = 0.94f - rutDark * 0.42f;
      b = 0.98f - rutDark * 0.28f;
      outSnow = 1.0f;
      outWet = std::clamp(c.rutDepth * 1.4f, 0.0f, 0.65f);
      break;
    case OffroadSurface::RiverBed:
      r = 0.24f;
      g = 0.25f;
      b = 0.21f;
      outMud = 0.75f;
      outWet = 0.95f;
      break;
    case OffroadSurface::ThinIce:
      if (c.iceIntegrity > 0.25f) {
        const float stress = 1.0f - c.iceIntegrity;
        r = 0.64f - stress * 0.30f;
        g = 0.82f - stress * 0.24f;
        b = 0.95f - stress * 0.14f;
        outIce = 1.0f;
        outWet = 0.80f;
      } else {
        r = 0.11f;
        g = 0.21f;
        b = 0.29f;
        outWet = 1.0f;
      }
      break;
    case OffroadSurface::ThickIce:
      r = 0.74f;
      g = 0.87f;
      b = 0.96f;
      outIce = 0.95f;
      outWet = 0.68f;
      break;
    case OffroadSurface::LogBridge:
      r = 0.34f;
      g = 0.24f;
      b = 0.15f;
      outMud = 0.45f;
      outWet = 0.35f;
      break;
  }
}

std::string toLowerStr(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

}  // namespace

// ----------------------------------------------------------------------------- OffroadRenderer

OffroadRenderer::OffroadRenderer() { root->name = "offroad:world"; }

OffroadRenderer::~OffroadRenderer() {
  detachRig();
  clear();
}

void OffroadRenderer::clear() {
  root->clear();
  terrainGeo_.reset();
  terrainMesh_.reset();
  skirtMesh_.reset();
  waterMesh_.reset();
  uWaterTime_.reset();
  uWaterFlow_.reset();
  iceFloesMesh_.reset();
  iceFloeBase_.clear();
  iceFloePhase_.clear();
  propsGroup_.reset();
  cpGroup_.reset();
  winchCable_.reset();
  winchRing_.reset();
  sprayPool_.clear();
  sprayLive_ = 0;
  sprayNext_ = 0;
  sprayGeo_.reset();
  sprayPos_.reset();
  spraySize_.reset();
  sprayAlpha_.reset();
  sprayCol_.reset();
  sprayKind_.reset();
  sprayViewH_.reset();
  sprayPoints_.reset();
}

void OffroadRenderer::build(OffroadSession& session) {
  clear();
  OffroadTerrain& t = session.terrain;
  const int N = OffroadTerrain::GRID_N;
  const size_t vCount = static_cast<size_t>(N) * N;

  std::vector<float> pos(vCount * 3, 0.0f);
  std::vector<float> col(vCount * 3, 0.4f);
  std::vector<float> nor(vCount * 3, 0.0f);
  std::vector<float> uv(vCount * 2, 0.0f);
  std::vector<float> splat(vCount * 4, 0.0f);
  for (int gz = 0; gz < N; gz++) {
    const float wz = static_cast<float>(t.worldZ(gz));
    for (int gx = 0; gx < N; gx++) {
      const size_t i = static_cast<size_t>(gz) * N + static_cast<size_t>(gx);
      const float wx = static_cast<float>(t.worldX(gx));
      // Мировые UV-координаты (повтор тайла каждые 4.8 м для чёткой фактуры комков грязи и гравия)
      uv[i * 2 + 0] = wx / 4.8f;
      uv[i * 2 + 1] = wz / 4.8f;
    }
  }

  std::vector<uint32_t> idx;
  idx.reserve(static_cast<size_t>(N - 1) * (N - 1) * 6);
  for (int z = 0; z < N - 1; z++) {
    for (int x = 0; x < N - 1; x++) {
      const uint32_t a = static_cast<uint32_t>(z * N + x);
      const uint32_t b = a + 1;
      const uint32_t c = a + static_cast<uint32_t>(N);
      const uint32_t d = c + 1;
      idx.insert(idx.end(), {a, c, b, b, c, d});
    }
  }

  terrainGeo_ = make<BufferGeometry>();
  auto pAttr = attr(std::move(pos), 3);
  auto cAttr = attr(std::move(col), 3);
  auto nAttr = attr(std::move(nor), 3);
  auto sAttr = attr(std::move(splat), 4);
  pAttr->setDynamic();
  cAttr->setDynamic();
  nAttr->setDynamic();
  sAttr->setDynamic();
  terrainGeo_->setAttribute("position", pAttr);
  terrainGeo_->setAttribute("color", cAttr);
  terrainGeo_->setAttribute("normal", nAttr);
  terrainGeo_->setAttribute("uv", attr(std::move(uv), 2));
  terrainGeo_->setAttribute("aSplat", sAttr);
  terrainGeo_->setIndex(idx);

  MaterialPtr terrMat = makeTerrainMaterial();
  terrainMesh_ = make<Mesh>(terrainGeo_, terrMat);
  terrainMesh_->name = "offroad:terrain";
  terrainMesh_->receiveShadow = true;
  root->add(terrainMesh_);
  syncTerrainMesh(t, true);

  // Внешняя таёжная долина-юбка до горизонта (чтобы край 192×192 м не обрывался в небо)
  buildHorizonSkirt(t);

  // Анимированная речная/болотная вода + плавающие льдины на frozen_river
  buildWater(t);

  // Реалистичный таёжный хвойный лес (200+ деревьев в 2 draw call), колотые валуны и поваленные брёвна
  buildForestAndRocks(t);

  // Реальные 3D-брёвна бревенчатой гати вдоль OffroadSurface::LogBridge
  buildLogBridges(t);

  // Светящиеся кольца маршрутных чекпоинтов
  cpGroup_ = make<Group>();
  cpGroup_->name = "offroad:checkpoints";
  static MaterialPtr cpMat = basic({.color = Color(0xf5a623), .transparent = true, .opacity = 0.65, .depthWrite = false});
  for (size_t i = 0; i < t.checkpoints.size(); i++) {
    auto ring = make<Mesh>(torusGeometry(3.2, 0.14, 8, 24)->rotateX(PI * 0.5).shared_from_this(), cpMat);
    ring->position.set(t.checkpoints[i][0], t.checkpoints[i][1] + 0.35, t.checkpoints[i][2]);
    cpGroup_->add(ring);
  }
  root->add(cpGroup_);

  // Стальной трос лебёдки и кольцо якорной привязки
  static MaterialPtr cableMat = phong({.color = Color(0xd0d6dc), .specular = Color(0xffffff), .shininess = 90});
  winchCable_ = make<Mesh>(cylinderGeometry(0.024, 0.024, 1.0, 6)->rotateX(PI * 0.5).shared_from_this(), cableMat);
  winchCable_->name = "offroad:winchCable";
  winchCable_->visible = false;
  static MaterialPtr ringMat = basic({.color = Color(0xff9900)});
  winchRing_ = make<Mesh>(torusGeometry(0.55, 0.06, 8, 16)->rotateX(PI * 0.5).shared_from_this(), ringMat);
  winchRing_->name = "offroad:winchRing";
  winchRing_->visible = false;
  root->add(winchCable_, winchRing_);

  // Единый одно-проходный Points-пул для брызг грязи, снега и воды
  buildSprayPool();
}

void OffroadRenderer::buildHorizonSkirt(const OffroadTerrain& t) {
  const int N = OffroadTerrain::GRID_N;
  const double minX = t.worldX(0), maxX = t.worldX(N - 1);
  const double minZ = t.worldZ(0), maxZ = t.worldZ(N - 1);
  const double cx = 0.5 * (minX + maxX);
  const double cz = 0.5 * (minZ + maxZ);
  const double halfX = 0.5 * (maxX - minX);
  const double halfZ = 0.5 * (maxZ - minZ);
  const bool snowy = (t.mapId == "frozen_river");
  constexpr int ANG = 72;
  constexpr int RINGS = 6;
  const std::array<double, RINGS> ringD = {0.0, 26.0, 68.0, 130.0, 220.0, 340.0};

  std::vector<float> pos, col, uv;
  std::vector<uint32_t> idx;
  pos.reserve(static_cast<size_t>(RINGS) * (ANG + 1) * 3);
  col.reserve(static_cast<size_t>(RINGS) * (ANG + 1) * 3);
  uv.reserve(static_cast<size_t>(RINGS) * (ANG + 1) * 2);

  for (int r = 0; r < RINGS; r++) {
    const double extra = ringD[static_cast<size_t>(r)];
    for (int a = 0; a <= ANG; a++) {
      const double ang = 2.0 * PI * a / ANG;
      const double ca = std::cos(ang), sa = std::sin(ang);
      const double maxAxis = std::max(std::abs(ca), std::abs(sa));
      const double bx = (ca / std::max(1e-5, maxAxis)) * halfX;
      const double bz = (sa / std::max(1e-5, maxAxis)) * halfZ;
      const double wx = cx + bx + ca * extra;
      const double wz = cz + bz + sa * extra;

      int gx = 0, gz = 0;
      t.inGrid(cx + bx, cz + bz, gx, gz);
      gx = std::clamp(gx, 0, N - 1);
      gz = std::clamp(gz, 0, N - 1);
      const double edgeY = t.cellSurfaceY(gx, gz);

      const double ridge = (r == 0)
                               ? -0.02
                               : (std::pow(static_cast<double>(r) / (RINGS - 1), 1.35) * 32.0 *
                                  (0.55 + 0.45 * std::sin(ang * 3.0 + 0.6) * std::cos(ang * 2.0 - 0.9) +
                                   0.25 * std::sin(ang * 7.0 + 1.2)));
      const double wy = edgeY + ridge;
      pos.insert(pos.end(), {static_cast<float>(wx), static_cast<float>(wy), static_cast<float>(wz)});
      uv.insert(uv.end(), {static_cast<float>(wx / 14.0), static_cast<float>(wz / 14.0)});
      if (snowy) {
        const float k = 0.84f - static_cast<float>(r) * 0.03f;
        col.insert(col.end(), {k * 0.94f, k * 0.97f, k * 1.02f});
      } else {
        const float k = 1.0f - static_cast<float>(r) * 0.07f;
        col.insert(col.end(), {0.14f * k, 0.22f * k, 0.11f * k});
      }
    }
  }
  for (int r = 0; r < RINGS - 1; r++) {
    for (int a = 0; a < ANG; a++) {
      const uint32_t i0 = static_cast<uint32_t>(r * (ANG + 1) + a);
      const uint32_t i1 = i0 + 1;
      const uint32_t i2 = i0 + static_cast<uint32_t>(ANG + 1);
      const uint32_t i3 = i2 + 1;
      // Обходка против часовой сверху (+Y нормали вверх!)
      idx.insert(idx.end(), {i0, i1, i2, i1, i3, i2});
    }
  }

  auto geo = make<BufferGeometry>();
  geo->setAttribute("position", attr(std::move(pos), 3));
  geo->setAttribute("color", attr(std::move(col), 3));
  geo->setAttribute("uv", attr(std::move(uv), 2));
  geo->setIndex(idx);
  geo->computeVertexNormals();
  geo->computeBoundingSphere();

  MaterialPtr mat = lambert({.color = Color(0xffffff), .map = offroadTerrainTextures().detailAlbedo, .vertexColors = true});
  skirtMesh_ = make<Mesh>(geo, mat);
  skirtMesh_->name = "offroad:horizonSkirt";
  skirtMesh_->receiveShadow = true;
  root->add(skirtMesh_);
}

void OffroadRenderer::buildWater(const OffroadTerrain& t) {
  const double waterY = (t.mapId == "swamp_crossing") ? (t.originY - 0.12)
                        : (t.mapId == "frozen_river" ? (t.originY - 0.18) : (t.originY - 0.22));

  // Усредняем вектор течения из речных ячеек карты
  double sumFx = 0.0, sumFz = 0.0;
  int flowCount = 0;
  for (const OffroadTerrain::Cell& c : t.cells) {
    if (std::hypot(c.flowX, c.flowZ) > 0.05) {
      sumFx += c.flowX;
      sumFz += c.flowZ;
      flowCount++;
    }
  }
  const double avgFx = flowCount > 0 ? (sumFx / flowCount) : 0.45;
  const double avgFz = flowCount > 0 ? (sumFz / flowCount) : 0.18;

  // Подразделённая сетка водной глади (64×64) с глубиной воды в каждой вершине (для береговой пены и мягкого контура)
  constexpr int WN = 64;
  const double span = OffroadTerrain::GRID_N * OffroadTerrain::CELL_M;
  const size_t vc = static_cast<size_t>(WN + 1) * (WN + 1);
  std::vector<float> pos(vc * 3);
  std::vector<float> depth(vc);
  std::vector<uint32_t> idx;
  idx.reserve(static_cast<size_t>(WN) * WN * 6);

  for (int z = 0; z <= WN; z++) {
    const double fz = static_cast<double>(z) / WN;
    const double wz = t.originZ + (fz - 0.5) * span;
    for (int x = 0; x <= WN; x++) {
      const double fx = static_cast<double>(x) / WN;
      const double wx = t.originX + (fx - 0.5) * span;
      const size_t i = static_cast<size_t>(z) * (WN + 1) + static_cast<size_t>(x);
      pos[i * 3 + 0] = static_cast<float>(wx);
      pos[i * 3 + 1] = static_cast<float>(waterY);
      pos[i * 3 + 2] = static_cast<float>(wz);

      int gx = 0, gz = 0;
      t.inGrid(wx, wz, gx, gz);
      gx = std::clamp(gx, 0, OffroadTerrain::GRID_N - 1);
      gz = std::clamp(gz, 0, OffroadTerrain::GRID_N - 1);
      const double bedY = t.cellSurfaceY(gx, gz);
      depth[i] = static_cast<float>(waterY - bedY);
    }
  }
  for (int z = 0; z < WN; z++) {
    for (int x = 0; x < WN; x++) {
      const uint32_t a = static_cast<uint32_t>(z * (WN + 1) + x);
      const uint32_t b = a + 1;
      const uint32_t c = a + static_cast<uint32_t>(WN + 1);
      const uint32_t d = c + 1;
      idx.insert(idx.end(), {a, c, b, b, c, d});
    }
  }

  auto wGeo = make<BufferGeometry>();
  wGeo->setAttribute("position", attr(std::move(pos), 3));
  wGeo->setAttribute("aDepth", attr(std::move(depth), 1));
  wGeo->setIndex(idx);
  wGeo->computeBoundingSphere();

  uWaterTime_ = uniform(0.0);
  uWaterFlow_ = uniform(Vector2(avgFx, avgFz));
  MaterialPtr waterMat = makeRiverWaterMaterial(t.mapId, uWaterTime_, uWaterFlow_);
  waterMesh_ = make<Mesh>(wGeo, waterMat);
  waterMesh_->name = "offroad:water";
  waterMesh_->renderOrder = 1;
  root->add(waterMesh_);

  // 3D плавающие и треснувшие льдины на замёрзшей реке (frozen_river)
  if (t.mapId == "frozen_river") {
    std::vector<Matrix4> mats;
    std::vector<double> phases;
    uint32_t rng = 0xf0531ce7u;
    const int N = OffroadTerrain::GRID_N;
    for (int gz = 4; gz < N - 4; gz += 3) {
      for (int gx = 4; gx < N - 4; gx += 3) {
        const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
        if (c.surface != OffroadSurface::RiverBed && c.surface != OffroadSurface::ThinIce) continue;
        if (rand01(rng) > (c.surface == OffroadSurface::RiverBed ? 0.42 : 0.20)) continue;
        const double wx = t.worldX(gx) + (rand01(rng) - 0.5) * 1.4;
        const double wz = t.worldZ(gz) + (rand01(rng) - 0.5) * 1.4;
        const double sc = 0.85 + rand01(rng) * 1.35;
        Matrix4 m;
        Quaternion q;
        q.setFromEuler(Euler((rand01(rng) - 0.5) * 0.08, rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.08, Euler::YXZ));
        m.compose(Vector3(wx, waterY + 0.015, wz), q, Vector3(sc, 0.8 + rand01(rng) * 0.5, sc * (0.75 + rand01(rng) * 0.5)));
        mats.push_back(m);
        phases.push_back(rand01(rng) * 6.283);
        if (mats.size() >= 96) break;
      }
      if (mats.size() >= 96) break;
    }
    if (!mats.empty()) {
      static MaterialPtr iceMat = phong({.color = Color(0xffffff), .vertexColors = true, .specular = Color(0xcceeff), .shininess = 90});
      iceFloesMesh_ = make<InstancedMesh>(iceFloeGeometry(), iceMat, static_cast<int>(mats.size()));
      iceFloesMesh_->name = "offroad:iceFloes";
      iceFloesMesh_->receiveShadow = true;
      for (size_t i = 0; i < mats.size(); i++) iceFloesMesh_->setMatrixAt(static_cast<int>(i), mats[i]);
      iceFloesMesh_->instanceMatrix->needsUpdate();
      iceFloesMesh_->computeBoundingSphere();
      iceFloeBase_ = std::move(mats);
      iceFloePhase_ = std::move(phases);
      root->add(iceFloesMesh_);
    }
  }
}

void OffroadRenderer::buildForestAndRocks(const OffroadTerrain& t) {
  propsGroup_ = make<Group>();
  propsGroup_->name = "offroad:forestAndRocks";
  const bool snowy = (t.mapId == "frozen_river");

  struct TreeInst {
    double x, y, z, h, yaw, tiltX, tiltZ;
    Color tint;
  };
  struct RockInst {
    double x, y, z, sx, sy, sz, yaw, pitch, roll;
    Color tint;
  };
  struct LogInst {
    double x, y, z, len, rad, yaw, pitch;
  };

  std::vector<TreeInst> trees;
  std::vector<RockInst> rocks;
  std::vector<LogInst> fallenLogs;
  uint32_t rng = (t.mapId == "swamp_crossing") ? 0x5aa9102u : (snowy ? 0xf105791u : 0x7a16a88u);

  // 1. Все якорные деревья и валуны лебёдки (строго по координатам WinchAnchor!)
  for (const WinchAnchor& a : t.anchors) {
    if (a.kind == "boulder") {
      const double sc = 0.85 + rand01(rng) * 0.45;
      rocks.push_back({a.x, a.y - 0.14, a.z, sc * 1.15, sc * 0.78, sc * 1.0, rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.25, (rand01(rng) - 0.5) * 0.25,
                       snowy ? Color(0xc8d4dc) : Color(0xb2b8b4)});
    } else {
      const double h = 8.5 + rand01(rng) * 4.5;
      const double vTint = 0.82 + rand01(rng) * 0.30;
      Color c;
      c.setRGB(vTint * (snowy ? 0.96 : 0.88), vTint * (snowy ? 1.0 : 0.98), vTint * (snowy ? 1.04 : 0.86));
      trees.push_back({a.x, a.y - 0.08, a.z, h, rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.05, (rand01(rng) - 0.5) * 0.05, c});
    }
  }

  // 2. Густой окружающий таёжный лес по холмам долины (220+ елей) + разбросанные валуны и бурелом
  const int N = OffroadTerrain::GRID_N;
  const double halfSpan = N * OffroadTerrain::CELL_M * 0.5 - 3.0;
  for (int tries = 0; tries < 950 && trees.size() < 245; tries++) {
    const double lx = (rand01(rng) * 2.0 - 1.0) * halfSpan;
    const double lz = (rand01(rng) * 2.0 - 1.0) * halfSpan;
    const double wx = t.originX + lx;
    const double wz = t.originZ + lz;
    int gx = 0, gz = 0;
    if (!t.inGrid(wx, wz, gx, gz)) continue;
    const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
    // Ставим лес на берегах и холмах, не перекрывая саму трассу, реку и чекпоинты
    if (c.surface == OffroadSurface::Mud || c.surface == OffroadSurface::DeepSwamp ||
        c.surface == OffroadSurface::RiverBed || c.surface == OffroadSurface::ThinIce ||
        c.surface == OffroadSurface::ThickIce || c.surface == OffroadSurface::LogBridge)
      continue;
    const double wy = t.cellSurfaceY(gx, gz);
    if (wy < c.waterY + 0.35) continue;
    if (std::hypot(wx - t.spawnX, wz - t.spawnZ) < 10.5) continue;
    bool nearCp = false;
    for (const auto& cp : t.checkpoints)
      if (std::hypot(wx - cp[0], wz - cp[2]) < 9.5) nearCp = true;
    if (nearCp) continue;
    // На frozen_river проверяем, чтобы не ставить деревья прямо на накатанной колее
    if (snowy) {
      const double trailCenter = t.originX + std::sin(lz * 0.032) * 22.0;
      if (std::abs(wx - trailCenter) < 9.0) continue;
    }
    // Минимальный интервал между стволами
    bool tooClose = false;
    for (const TreeInst& o : trees) {
      if (std::hypot(wx - o.x, wz - o.z) < 4.6) {
        tooClose = true;
        break;
      }
    }
    if (tooClose) continue;

    const double h = 6.8 + rand01(rng) * 8.6;
    const double vTint = 0.72 + rand01(rng) * 0.38;
    const double warmShift = (rand01(rng) - 0.5) * 0.14;
    Color tc;
    if (snowy) tc.setRGB(vTint * 0.94, vTint * 0.98, vTint * 1.04);
    else tc.setRGB(std::clamp(vTint * (0.86 + warmShift), 0.45, 1.15), std::clamp(vTint * (0.98 + warmShift * 0.4), 0.5, 1.18), std::clamp(vTint * 0.84, 0.45, 1.08));
    trees.push_back({wx, wy - 0.12, wz, h, rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.07, (rand01(rng) - 0.5) * 0.07, tc});
  }

  // Ещё ~45 колотых замшелых валунов у берегов и на склонах + ~18 поваленных мшистых стволов
  for (int tries = 0; tries < 240 && rocks.size() < 56; tries++) {
    const double wx = t.originX + (rand01(rng) * 2.0 - 1.0) * (halfSpan - 4.0);
    const double wz = t.originZ + (rand01(rng) * 2.0 - 1.0) * (halfSpan - 4.0);
    int gx = 0, gz = 0;
    if (!t.inGrid(wx, wz, gx, gz)) continue;
    const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
    if (c.surface == OffroadSurface::Mud || c.surface == OffroadSurface::LogBridge || c.surface == OffroadSurface::ThickIce) continue;
    if (std::hypot(wx - t.spawnX, wz - t.spawnZ) < 11.0) continue;
    const double wy = t.cellSurfaceY(gx, gz);
    const double sc = 0.45 + rand01(rng) * 1.25;
    const double shade = 0.72 + rand01(rng) * 0.35;
    Color rc;
    rc.setRGB(shade * (snowy ? 0.92 : 0.88), shade * (snowy ? 0.96 : 0.92), shade * (snowy ? 1.02 : 0.86));
    rocks.push_back({wx, wy - 0.12 * sc, wz, sc * (0.9 + rand01(rng) * 0.45), sc * (0.55 + rand01(rng) * 0.4), sc * (0.85 + rand01(rng) * 0.4),
                     rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.4, (rand01(rng) - 0.5) * 0.4, rc});
  }
  for (int tries = 0; tries < 120 && fallenLogs.size() < 18; tries++) {
    const double wx = t.originX + (rand01(rng) * 2.0 - 1.0) * (halfSpan - 8.0);
    const double wz = t.originZ + (rand01(rng) * 2.0 - 1.0) * (halfSpan - 8.0);
    int gx = 0, gz = 0;
    if (!t.inGrid(wx, wz, gx, gz)) continue;
    const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
    if (c.surface != OffroadSurface::Dirt) continue;
    if (std::hypot(wx - t.spawnX, wz - t.spawnZ) < 12.0) continue;
    const double wy = t.cellSurfaceY(gx, gz);
    if (wy < c.waterY + 0.4) continue;
    fallenLogs.push_back({wx, wy + 0.10, wz, 3.2 + rand01(rng) * 3.8, 0.14 + rand01(rng) * 0.10, rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.14});
  }

  // GPU InstancedMesh для всех 245 елей (2 draw call: кора стволов + альфа-хвойные лапы!)
  if (!trees.empty()) {
    const ConiferTemplate& tpl = spruceTemplate();
    static MaterialPtr barkMat = lambert({.color = Color(0xffffff), .map = spruceBarkTexture()});
    MaterialPtr boughMat = makeSpruceBoughMaterial(snowy);

    auto trunkInst = make<InstancedMesh>(tpl.trunkGeo, barkMat, static_cast<int>(trees.size()));
    trunkInst->name = "offroad:forestTrunks";
    trunkInst->castShadow = true;
    trunkInst->receiveShadow = true;

    auto boughInst = make<InstancedMesh>(tpl.boughGeo, boughMat, static_cast<int>(trees.size()));
    boughInst->name = "offroad:forestBoughs";
    boughInst->castShadow = true;
    boughInst->receiveShadow = true;

    Matrix4 m;
    Quaternion q;
    for (size_t i = 0; i < trees.size(); i++) {
      const TreeInst& tr = trees[i];
      q.setFromEuler(Euler(tr.tiltX, tr.yaw, tr.tiltZ, Euler::YXZ));
      const double wScale = tr.h * (0.92 + 0.16 * std::sin(tr.yaw * 3.0));
      m.compose(Vector3(tr.x, tr.y, tr.z), q, Vector3(wScale, tr.h, wScale));
      trunkInst->setMatrixAt(static_cast<int>(i), m);
      boughInst->setMatrixAt(static_cast<int>(i), m);
      boughInst->setColorAt(static_cast<int>(i), tr.tint);
    }
    trunkInst->instanceMatrix->needsUpdate();
    trunkInst->computeBoundingSphere();
    boughInst->instanceMatrix->needsUpdate();
    if (boughInst->instanceColor) boughInst->instanceColor->needsUpdate();
    boughInst->computeBoundingSphere();
    propsGroup_->add(trunkInst, boughInst);
  }

  // GPU InstancedMesh для всех колотых замшелых валунов (1 draw call)
  if (!rocks.empty()) {
    static MaterialPtr rockMat = phong({.color = Color(0xffffff), .map = mossyRockTexture(), .vertexColors = true, .specular = Color(0x202426), .shininess = 18});
    auto rockInst = make<InstancedMesh>(sculptedBoulderGeometry(), rockMat, static_cast<int>(rocks.size()));
    rockInst->name = "offroad:boulders";
    rockInst->castShadow = true;
    rockInst->receiveShadow = true;
    Matrix4 m;
    Quaternion q;
    for (size_t i = 0; i < rocks.size(); i++) {
      const RockInst& rk = rocks[i];
      q.setFromEuler(Euler(rk.pitch, rk.yaw, rk.roll, Euler::YXZ));
      m.compose(Vector3(rk.x, rk.y, rk.z), q, Vector3(rk.sx, rk.sy, rk.sz));
      rockInst->setMatrixAt(static_cast<int>(i), m);
      rockInst->setColorAt(static_cast<int>(i), rk.tint);
    }
    rockInst->instanceMatrix->needsUpdate();
    if (rockInst->instanceColor) rockInst->instanceColor->needsUpdate();
    rockInst->computeBoundingSphere();
    propsGroup_->add(rockInst);
  }

  // GPU InstancedMesh для поваленных замшелых стволов (1 draw call)
  if (!fallenLogs.empty()) {
    static GeometryPtr unitLogGeo = cylinderGeometry(0.92, 1.0, 1.0, 10)->rotateZ(PI * 0.5).shared_from_this();
    static MaterialPtr fallenMat = lambert({.color = Color(0xbaa890), .map = spruceBarkTexture()});
    auto logInst = make<InstancedMesh>(unitLogGeo, fallenMat, static_cast<int>(fallenLogs.size()));
    logInst->name = "offroad:fallenLogs";
    logInst->castShadow = true;
    logInst->receiveShadow = true;
    Matrix4 m;
    Quaternion q;
    for (size_t i = 0; i < fallenLogs.size(); i++) {
      const LogInst& lg = fallenLogs[i];
      q.setFromEuler(Euler(lg.pitch, lg.yaw, 0.0, Euler::YXZ));
      m.compose(Vector3(lg.x, lg.y, lg.z), q, Vector3(lg.len, lg.rad, lg.rad));
      logInst->setMatrixAt(static_cast<int>(i), m);
    }
    logInst->instanceMatrix->needsUpdate();
    logInst->computeBoundingSphere();
    propsGroup_->add(logInst);
  }

  root->add(propsGroup_);
}

// Реальные 3D-брёвна бревенчатой гати вдоль всех ячеек OffroadSurface::LogBridge
void OffroadRenderer::buildLogBridges(const OffroadTerrain& t) {
  const int N = OffroadTerrain::GRID_N;
  struct RowSpan {
    double xMin = 1e9, xMax = -1e9, ySum = 0.0;
    int count = 0;
  };
  std::vector<std::pair<int, RowSpan>> rows;
  for (int gz = 0; gz < N; gz++) {
    RowSpan rs;
    for (int gx = 0; gx < N; gx++) {
      if (t.cellAt(gx, gz).surface != OffroadSurface::LogBridge) continue;
      const double wx = t.worldX(gx);
      rs.xMin = std::min(rs.xMin, wx);
      rs.xMax = std::max(rs.xMax, wx);
      rs.ySum += t.cellSurfaceY(gx, gz);
      rs.count++;
    }
    if (rs.count > 0) rows.push_back({gz, rs});
  }
  if (rows.empty()) return;

  std::vector<Matrix4> logMats;
  std::vector<Color> logCols;
  uint32_t rng = 0xc07d0209u;

  for (const auto& [gz, rs] : rows) {
    const double cx = 0.5 * (rs.xMin + rs.xMax);
    const double spanW = std::max(4.6, (rs.xMax - rs.xMin) + OffroadTerrain::CELL_M * 1.15);
    const double avgY = rs.ySum / rs.count;
    const double wz0 = t.worldZ(gz) - OffroadTerrain::CELL_M * 0.5;
    // 5 плотно уложенных поперечных сосновых брёвен на каждую 1.5 м ячейку гати
    constexpr int LOGS_PER_CELL = 5;
    for (int k = 0; k < LOGS_PER_CELL; k++) {
      const double z = wz0 + (static_cast<double>(k) + 0.5) * (OffroadTerrain::CELL_M / LOGS_PER_CELL);
      const double rad = 0.135 + (rand01(rng) - 0.5) * 0.025;
      const double yawJ = (rand01(rng) - 0.5) * 0.05;
      const double yJ = (rand01(rng) - 0.5) * 0.02;
      Matrix4 m;
      Quaternion q;
      q.setFromEuler(Euler(0.0, yawJ, 0.0, Euler::YXZ));
      m.compose(Vector3(cx, avgY - rad * 0.52 + yJ, z), q, Vector3(spanW + (rand01(rng) - 0.5) * 0.35, rad, rad));
      logMats.push_back(m);
      const double shade = 0.78 + rand01(rng) * 0.34;
      Color c;
      c.setRGB(shade, shade * 0.92, shade * 0.80);
      logCols.push_back(c);
    }
    // Продольные направляющие брёвна-отбойники по обоим краям гати
    for (const double side : {-1.0, 1.0}) {
      Matrix4 m;
      Quaternion q;
      q.setFromEuler(Euler(0.0, PI * 0.5, 0.0, Euler::YXZ));
      m.compose(Vector3(cx + side * (spanW * 0.46), avgY + 0.10, t.worldZ(gz)), q, Vector3(OffroadTerrain::CELL_M * 1.06, 0.13, 0.13));
      logMats.push_back(m);
      logCols.push_back(Color(0x9a8264));
    }
  }

  static GeometryPtr logGeo = cylinderGeometry(0.95, 1.0, 1.0, 10)->rotateZ(PI * 0.5).shared_from_this();
  static MaterialPtr logMat = lambert({.color = Color(0xffffff), .map = spruceBarkTexture()});
  auto bridgeInst = make<InstancedMesh>(logGeo, logMat, static_cast<int>(logMats.size()));
  bridgeInst->name = "offroad:logBridge";
  bridgeInst->castShadow = true;
  bridgeInst->receiveShadow = true;
  for (size_t i = 0; i < logMats.size(); i++) {
    bridgeInst->setMatrixAt(static_cast<int>(i), logMats[i]);
    bridgeInst->setColorAt(static_cast<int>(i), logCols[i]);
  }
  bridgeInst->instanceMatrix->needsUpdate();
  if (bridgeInst->instanceColor) bridgeInst->instanceColor->needsUpdate();
  bridgeInst->computeBoundingSphere();
  root->add(bridgeInst);
}

void OffroadRenderer::buildSprayPool() {
  sprayPool_.assign(MAX_SPRAY, SpraySlot{});
  sprayLive_ = 0;
  sprayNext_ = 0;

  sprayPos_ = attr(std::vector<float>(MAX_SPRAY * 3, 0.0f), 3);
  spraySize_ = attr(std::vector<float>(MAX_SPRAY, 0.0f), 1);
  sprayAlpha_ = attr(std::vector<float>(MAX_SPRAY, 0.0f), 1);
  sprayCol_ = attr(std::vector<float>(MAX_SPRAY * 3, 0.5f), 3);
  sprayKind_ = attr(std::vector<float>(MAX_SPRAY, 0.0f), 1);
  sprayPos_->setDynamic();
  spraySize_->setDynamic();
  sprayAlpha_->setDynamic();
  sprayCol_->setDynamic();
  sprayKind_->setDynamic();

  sprayGeo_ = make<BufferGeometry>();
  sprayGeo_->setAttribute("position", sprayPos_);
  sprayGeo_->setAttribute("aSize", spraySize_);
  sprayGeo_->setAttribute("aAlpha", sprayAlpha_);
  sprayGeo_->setAttribute("aColor", sprayCol_);
  sprayGeo_->setAttribute("aKind", sprayKind_);
  sprayGeo_->setDrawRange(0, 0);

  sprayViewH_ = uniform(720.0);
  const char* const VS = R"GLSL(
attribute float aSize;
attribute float aAlpha;
attribute vec3 aColor;
attribute float aKind;
uniform float uViewH;
varying float vAlpha;
varying vec3 vColor;
varying float vKind;
#include <fog_pars_vertex>
void main() {
  vec4 mvPosition = modelViewMatrix * vec4(position, 1.0);
  gl_Position = projectionMatrix * mvPosition;
  gl_PointSize = clamp(aSize * projectionMatrix[1][1] * 0.5 * uViewH / max(-mvPosition.z, 0.15), 0.0, 96.0);
  vAlpha = aAlpha;
  vColor = aColor;
  vKind = aKind;
  #include <fog_vertex>
}
)GLSL";

  const char* const FS = R"GLSL(
varying float vAlpha;
varying vec3 vColor;
varying float vKind;
#include <fog_pars_fragment>
void main() {
  vec2 d = gl_PointCoord * 2.0 - 1.0;
  float r = length(d);
  if (r > 1.0 || vAlpha <= 0.005) discard;
  float mask = 0.0;
  if (vKind < 0.5) {
    // Органический комок грязи с неровными краями
    float ang = atan(d.y, d.x);
    float edge = 0.78 + 0.16 * sin(ang * 3.0 + 1.2) + 0.08 * cos(ang * 5.0 - 0.7);
    mask = 1.0 - smoothstep(edge * 0.55, edge, r);
  } else if (vKind < 1.5) {
    // Мягкий пушистый снежный шлейф
    mask = pow(max(0.0, 1.0 - r * r), 1.85);
  } else {
    // Водяной всплеск с ярким ободком капель
    float ring = exp(-pow((r - 0.55) * 4.5, 2.0)) * 0.45;
    mask = clamp(pow(max(0.0, 1.0 - r), 1.4) + ring, 0.0, 1.0);
  }
  float a = vAlpha * mask;
  if (a < 0.01) discard;
  gl_FragColor = vec4(vColor, a);
  #include <tonemapping_fragment>
  #include <colorspace_fragment>
  #include <fog_fragment>
}
)GLSL";

  MaterialPtr mat = shaderMaterial(VS, FS, {{"uViewH", sprayViewH_}}, {.transparent = true, .depthWrite = false, .fog = true});
  sprayPoints_ = make<Points>(sprayGeo_, mat);
  sprayPoints_->name = "offroad:sprayPoints";
  sprayPoints_->frustumCulled = false;
  sprayPoints_->renderOrder = 3;
  sprayPoints_->visible = false;
  UniformPtr vh = sprayViewH_;
  sprayPoints_->onBeforeRender = [vh](Renderer& renderer, Scene&, Camera&) {
    vh->value = static_cast<double>(renderer.bufferHeight());
  };
  root->add(sprayPoints_);
}

void OffroadRenderer::updateSprayPool(const std::vector<OffroadSprayEvent>& events, double dt) {
  if (!sprayGeo_ || !sprayPoints_) return;
  for (const OffroadSprayEvent& ev : events) {
    // Порождаем по 2 мягкие частицы на каждое событие пробуксовки/всплеска
    for (int sub = 0; sub < 2; sub++) {
      SpraySlot* slot = nullptr;
      if (sprayLive_ < MAX_SPRAY) slot = &sprayPool_[static_cast<size_t>(sprayLive_++)];
      else {
        slot = &sprayPool_[static_cast<size_t>(sprayNext_)];
        sprayNext_ = (sprayNext_ + 1) % MAX_SPRAY;
      }
      slot->x = ev.x + (rand01(rng_) - 0.5) * 0.25;
      slot->y = ev.y + rand01(rng_) * 0.14;
      slot->z = ev.z + (rand01(rng_) - 0.5) * 0.25;
      slot->vx = ev.vx + (rand01(rng_) - 0.5) * 2.6;
      slot->vy = ev.vy + rand01(rng_) * 1.8;
      slot->vz = ev.vz + (rand01(rng_) - 0.5) * 2.6;
      slot->age = 0.0;
      if (ev.surface == OffroadSurface::DeepSnow) {
        slot->life = 0.65 + rand01(rng_) * 0.55;
        slot->size0 = 0.26;
        slot->size1 = 0.95;
        slot->r = 0.90f;
        slot->g = 0.94f;
        slot->b = 0.98f;
        slot->kind = 1.0f;
      } else if (ev.surface == OffroadSurface::RiverBed) {
        slot->life = 0.55 + rand01(rng_) * 0.45;
        slot->size0 = 0.24;
        slot->size1 = 0.82;
        slot->r = 0.78f;
        slot->g = 0.88f;
        slot->b = 0.95f;
        slot->kind = 2.0f;
      } else {
        slot->life = 0.45 + rand01(rng_) * 0.45;
        slot->size0 = 0.16;
        slot->size1 = 0.34;
        const float tone = static_cast<float>(0.8 + rand01(rng_) * 0.35);
        slot->r = 0.22f * tone;
        slot->g = 0.15f * tone;
        slot->b = 0.09f * tone;
        slot->kind = 0.0f;
      }
    }
  }

  const double h = std::clamp(dt, 0.0, 0.1);
  int n = 0;
  for (int i = 0; i < sprayLive_; i++) {
    SpraySlot& p = sprayPool_[static_cast<size_t>(i)];
    p.age += h;
    if (p.age >= p.life) continue;
    const double drag = std::exp(-h * (p.kind > 0.5f ? 1.8 : 0.9));
    p.vx *= drag;
    p.vz *= drag;
    p.vy = p.vy * drag - (p.kind > 0.5f ? 6.2 : 9.81) * h;
    p.x += p.vx * h;
    p.y += p.vy * h;
    p.z += p.vz * h;
    if (n != i) std::swap(sprayPool_[static_cast<size_t>(i)], sprayPool_[static_cast<size_t>(n)]);
    n++;
  }
  sprayLive_ = n;
  if (sprayNext_ >= n) sprayNext_ = 0;

  for (int i = 0; i < n; i++) {
    const SpraySlot& p = sprayPool_[static_cast<size_t>(i)];
    const double t = p.age / std::max(0.05, p.life);
    const size_t ui = static_cast<size_t>(i);
    sprayPos_->f32[ui * 3 + 0] = static_cast<float>(p.x);
    sprayPos_->f32[ui * 3 + 1] = static_cast<float>(p.y);
    sprayPos_->f32[ui * 3 + 2] = static_cast<float>(p.z);
    spraySize_->f32[ui] = static_cast<float>(p.size0 + (p.size1 - p.size0) * t);
    const double baseA = (p.kind < 0.5f) ? 0.92 : 0.62;
    sprayAlpha_->f32[ui] = static_cast<float>(baseA * std::min(1.0, t * 7.0) * (1.0 - t));
    sprayCol_->f32[ui * 3 + 0] = p.r;
    sprayCol_->f32[ui * 3 + 1] = p.g;
    sprayCol_->f32[ui * 3 + 2] = p.b;
    sprayKind_->f32[ui] = p.kind;
  }
  sprayGeo_->setDrawRange(0, n);
  for (const AttrPtr& a : {sprayPos_, spraySize_, sprayAlpha_, sprayCol_, sprayKind_}) a->needsUpdate();
  sprayPoints_->visible = n > 0;
}

void OffroadRenderer::syncTerrainMesh(OffroadTerrain& t, bool full) {
  if (!terrainGeo_) return;
  AttrPtr p = terrainGeo_->getAttribute("position");
  AttrPtr c = terrainGeo_->getAttribute("color");
  AttrPtr n = terrainGeo_->getAttribute("normal");
  AttrPtr s = terrainGeo_->getAttribute("aSplat");
  if (!p || !c || !n || !s) return;

  const int N = OffroadTerrain::GRID_N;
  const int x0 = full ? 0 : std::max(0, t.dirtyX0);
  const int z0 = full ? 0 : std::max(0, t.dirtyZ0);
  const int x1 = full ? N - 1 : std::min(N - 1, t.dirtyX1);
  const int z1 = full ? N - 1 : std::min(N - 1, t.dirtyZ1);

  for (int gz = z0; gz <= z1; gz++) {
    const double wz = t.worldZ(gz);
    for (int gx = x0; gx <= x1; gx++) {
      const size_t idx = static_cast<size_t>(gz) * N + static_cast<size_t>(gx);
      const double wx = t.worldX(gx);
      const double wy = t.cellSurfaceY(gx, gz);
      p->setXYZ(idx, wx, wy, wz);

      const double hL = t.cellSurfaceY(gx - 1, gz);
      const double hR = t.cellSurfaceY(gx + 1, gz);
      const double hD = t.cellSurfaceY(gx, gz - 1);
      const double hU = t.cellSurfaceY(gx, gz + 1);
      const double dx = (hR - hL) / (2.0 * OffroadTerrain::CELL_M);
      const double dz = (hU - hD) / (2.0 * OffroadTerrain::CELL_M);
      const double inv = 1.0 / std::sqrt(dx * dx + 1.0 + dz * dz);
      n->setXYZ(idx, -dx * inv, inv, -dz * inv);

      float r = 0.4f, g = 0.35f, b = 0.25f;
      float wet = 0.0f, snow = 0.0f, mud = 0.0f, ice = 0.0f;
      surfaceBiomeAndSplat(t.cellAt(gx, gz), wx, wz, 1.0 - inv, r, g, b, wet, snow, mud, ice);
      c->setXYZ(idx, r, g, b);
      s->setXYZW(idx, wet, snow, mud, ice);
    }
  }
  p->needsUpdate();
  c->needsUpdate();
  n->needsUpdate();
  s->needsUpdate();
  if (full) terrainGeo_->computeBoundingSphere();
  t.meshDirty = false;
}

void OffroadRenderer::update(OffroadSession& session, const Vehicle& v, const std::vector<OffroadSprayEvent>& spray, double dt, double now) {
  if (!session.active) return;
  if (session.terrain.meshDirty) syncTerrainMesh(session.terrain, false);

  // Анимация течения и ряби речной воды + покачивание 3D-льдин на frozen_river
  if (uWaterTime_) uWaterTime_->value = now;
  if (iceFloesMesh_ && !iceFloeBase_.empty()) {
    Matrix4 m;
    for (size_t i = 0; i < iceFloeBase_.size(); i++) {
      m = iceFloeBase_[i];
      m.elements[13] += std::sin(now * 1.45 + iceFloePhase_[i]) * 0.025;
      iceFloesMesh_->setMatrixAt(static_cast<int>(i), m);
    }
    iceFloesMesh_->instanceMatrix->needsUpdate();
  }

  // Кольца маршрутных чекпоинтов
  if (cpGroup_) {
    for (size_t i = 0; i < cpGroup_->children.size(); i++) {
      cpGroup_->children[i]->visible = (i >= session.nextCheckpoint);
      if (i == session.nextCheckpoint) {
        const double pulse = 1.0 + 0.08 * std::sin(now * 4.5);
        cpGroup_->children[i]->scale.set(pulse, 1.0, pulse);
      }
    }
  }

  // Трос лебёдки от переднего бампера к активному якорю
  if (winchCable_ && winchRing_) {
    if (session.winch.attached) {
      const double halfL = v.spec.length.value_or(4.6) * 0.48;
      const Vector3 a(v.pos[0] - std::sin(v.yaw) * halfL, v.pos[1] + 0.1, v.pos[2] - std::cos(v.yaw) * halfL);
      const Vector3 b(session.winch.anchor.x, session.winch.anchor.y + 0.85, session.winch.anchor.z);
      const double len = a.distanceTo(b);
      winchCable_->visible = len > 0.2;
      winchCable_->position.set((a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5);
      winchCable_->scale.set(1.0, 1.0, std::max(0.1, len));
      winchCable_->lookAt(b);
      winchRing_->visible = true;
      winchRing_->position.copy(b);
    } else {
      winchCable_->visible = false;
      winchRing_->visible = false;
    }
  }

  // Обновление единого пула брызг грязи/снега/воды
  updateSprayPool(spray, dt);
}

// ----------------------------------------------------------------------------- Живой Blender GLB-внедорожник (ExpVehicleRig)

std::shared_ptr<Group> OffroadRenderer::attachRig(const OffroadRigDef& rig, bool allowGlb) {
  detachRig();
  rigId_ = rig.id;
  rigLastAllowGlb_ = allowGlb;
  rigGroup_ = make<Group>();
  rigGroup_->name = "offroad:rigRoot:" + rig.id;

  // Процедурный фоллбэк создаём только как временную заглушку на время стриминга или для primitive/low
  rigFallback_ = buildRigVisual(rig, true);
  rigGroup_->add(rigFallback_);

  rigExp_ = std::make_unique<ExpVehicleRig>();
  rigExp_->setShowSchoolBranding(false);
  rigGroup_->add(rigExp_->holder);

  if (allowGlb && expvehicle::enabled()) {
    VehicleStream::get().setPinnedAsset(rig.id);
    const bool ok = rigExp_->sync(rig.id, ModelLod::Full, rig.paintHex, nullptr);
    if (ok) {
      rigFallback_->visible = false;
      rigExp_->holder->visible = true;
    }
  }
  return rigGroup_;
}

void OffroadRenderer::syncRig(const OffroadRigDef& rig, const Vehicle& v, bool allowGlb,
                              bool braking, bool reverse, bool lowBeam, bool highBeam, bool blinkL, bool blinkR) {
  if (!rigGroup_ || !rigExp_) return;
  const bool wantGlb = allowGlb && expvehicle::enabled();
  if (wantGlb) {
    rigExp_->setShowSchoolBranding(false);
    const bool ok = rigExp_->sync(rig.id, ModelLod::Full, rig.paintHex, nullptr);
    if (rigFallback_) rigFallback_->visible = !ok;
    if (ok) {
      std::array<double, 4> wyArr{rig.spec.wheelRadius, rig.spec.wheelRadius, rig.spec.wheelRadius, rig.spec.wheelRadius};
      v.getWheelHeights(wyArr.data());
      const std::vector<double> ws = {v.wheels[0].steer, v.wheels[1].steer, v.wheels[2].steer, v.wheels[3].steer};
      const std::vector<double> wsp = {v.wheels[0].spin, v.wheels[1].spin, v.wheels[2].spin, v.wheels[3].spin};
      const std::vector<double> wy = {wyArr[0], wyArr[1], wyArr[2], wyArr[3]};
      // ExpVehicleRig::setWheels автоматически управляет всеми 4/6/8 колёсами и 2-й рулевой осью ML/MR на 8x8!
      rigExp_->setWheels(ws, wsp, wy, rig.spec.wheelRadius);
      rigExp_->setSteeringWheel(v.steerWheelAngle);
      rigExp_->setLamps(lowBeam, highBeam, braking, reverse, blinkL, blinkR);
    }
  } else {
    if (rigExp_->active()) rigExp_->clear();
    if (rigFallback_) rigFallback_->visible = true;
  }
}

void OffroadRenderer::detachRig() {
  if (rigExp_) {
    rigExp_->clear();
    rigExp_.reset();
  }
  rigFallback_.reset();
  rigGroup_.reset();
  rigId_.clear();
}

ExpVehicleRig* OffroadRenderer::activeRig() const {
  return (rigExp_ && rigExp_->active()) ? rigExp_.get() : nullptr;
}

void OffroadRenderer::stashCrewRoot(const std::shared_ptr<Group>& crewRoot, const Vector3& savedEye) {
  if (!hasSavedEye_) {
    savedEye_ = savedEye;
    hasSavedEye_ = true;
  }
  if (crewRoot) {
    stashedCrew_ = crewRoot;
    stashedCrew_->visible = false;
    stashedCrew_->removeFromParent();
  }
}

void OffroadRenderer::restoreCrewRoot(const std::shared_ptr<Group>& hostRoot, Vector3& outEye) {
  if (stashedCrew_ && hostRoot) {
    hostRoot->add(stashedCrew_);
    stashedCrew_->visible = true;
  }
  stashedCrew_.reset();
  if (hasSavedEye_) {
    outEye = savedEye_;
    hasSavedEye_ = false;
  }
}

std::shared_ptr<Group> OffroadRenderer::buildRigVisual(const OffroadRigDef& rig, bool proceduralOnly) {
  auto g = make<Group>();
  g->name = "offroad:rig:" + rig.id;

  // Пытаемся сразу инстанцировать реальный Blender GLB (`offroad_4x4`, `offroad_6x6`, `offroad_8x8`)
  if (!proceduralOnly) {
    ModelLod gotLod = ModelLod::Far;
    std::array<double, 6> box{0, 0, 0, 0, 0, 0};
    gltf::BuiltHierarchy inst = VehicleStream::get().instantiate(
        rig.id, ModelLod::Full,
        [](const std::string& mName) { return VehicleStream::isVehicleRecolorMaterial(mName); },
        &gotLod, &box);
    if (inst.root) {
      const double minY = box[1];
      if (std::abs(minY) > 0.004 && std::abs(minY) < 1.5) inst.root->position.y = -minY;
      for (const MaterialPtr& m : inst.materials) {
        if (m && VehicleStream::isVehicleRecolorMaterial(m->name) && rig.paintHex >= 0) {
          m->color.setHex(rig.paintHex);
        }
      }
      // Гарантированно скрываем любые автошкольные таблички/наклейки на экспедиционных грузовиках
      inst.root->traverse([](Object3D& o) {
        const std::string lo = toLowerStr(o.name);
        if (lo.find("roofsign") != std::string::npos || lo.find("roof_sign") != std::string::npos ||
            lo.find("drivingschool") != std::string::npos || lo.find("decal_drivesim") != std::string::npos) {
          o.visible = false;
        }
      });
      g->add(inst.root);
      return g;
    }
  }

  // Временный процедурный фоллбэк (используется только пока стримится GLB или в режиме primitive/low)
  const double L = rig.spec.length.value_or(4.8);
  const double W = rig.spec.width.value_or(2.0);
  const double wr = rig.spec.wheelRadius;

  MaterialPtr paint = phong({.color = Color(rig.paintHex), .specular = Color(0x404448), .shininess = 24});
  static MaterialPtr steel = lambert({.color = Color(0x25282c)});
  static MaterialPtr tyre = lambert({.color = Color(0x181a1d)});
  static MaterialPtr rim = phong({.color = Color(0x8a929a), .specular = Color(0xffffff), .shininess = 50});
  static MaterialPtr glass = phong({.color = Color(0x486278), .transparent = true, .opacity = 0.65, .specular = Color(0xffffff), .shininess = 80});
  static MaterialPtr led = basic({.color = Color(0xfff4cc)});

  auto chassis = make<Mesh>(boxGeometry(W * 0.58, 0.24, L * 0.92), steel);
  chassis->position.set(0, wr * 1.15, 0);
  g->add(chassis);

  const double deckY = wr * 1.35;
  auto cab = make<Mesh>(boxGeometry(W * 0.92, 1.05, L * 0.38), paint);
  cab->position.set(0, deckY + 0.55, -L * 0.16);
  cab->castShadow = true;
  auto wind = make<Mesh>(boxGeometry(W * 0.82, 0.48, 0.08), glass);
  wind->position.set(0, deckY + 0.74, -L * 0.35);
  auto hood = make<Mesh>(boxGeometry(W * 0.86, 0.52, L * 0.24), paint);
  hood->position.set(0, deckY + 0.28, -L * 0.42);
  auto bed = make<Mesh>(boxGeometry(W * 0.94, 0.62, L * 0.44), rig.axles >= 3 ? steel : paint);
  bed->position.set(0, deckY + 0.35, L * 0.26);
  bed->castShadow = true;
  g->add(cab, wind, hood, bed);

  auto bumper = make<Mesh>(boxGeometry(W * 0.98, 0.28, 0.24), steel);
  bumper->position.set(0, deckY + 0.08, -L * 0.54);
  auto snorkel = make<Mesh>(cylinderGeometry(0.055, 0.055, 1.05, 8), steel);
  snorkel->position.set(W * 0.48, deckY + 0.72, -L * 0.30);
  auto rack = make<Mesh>(boxGeometry(W * 0.80, 0.09, L * 0.30), steel);
  rack->position.set(0, deckY + 1.14, -L * 0.14);
  auto lightbar = make<Mesh>(boxGeometry(W * 0.62, 0.07, 0.07), led);
  lightbar->position.set(0, deckY + 1.18, -L * 0.30);
  g->add(bumper, snorkel, rack, lightbar);

  const double halfT = rig.spec.track * 0.5;
  for (int a = 0; a < rig.axles; a++) {
    const double t = (rig.axles > 1) ? (static_cast<double>(a) / static_cast<double>(rig.axles - 1)) : 0.5;
    const double az = -L * 0.34 + t * (L * 0.68);
    for (const double sx : {-halfT, halfT}) {
      auto tw = make<Mesh>(cylinderGeometry(wr, wr, 0.34, 18)->rotateZ(PI * 0.5).shared_from_this(), tyre);
      tw->position.set(sx, wr, az);
      tw->castShadow = true;
      auto rm = make<Mesh>(cylinderGeometry(wr * 0.52, wr * 0.52, 0.35, 12)->rotateZ(PI * 0.5).shared_from_this(), rim);
      rm->position.set(sx, wr, az);
      g->add(tw, rm);
    }
  }
  return g;
}

}  // namespace fs
