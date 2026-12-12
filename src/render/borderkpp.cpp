// SPDX-License-Identifier: AGPL-3.0-only
#include "render/borderkpp.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

#include "engine/geometries.h"
#include "platform/canvas.h"
#include "render/vehiclestream.h"
#include "sim/country_rules.h"

namespace fs {

namespace {

constexpr double PI_R = 3.14159265358979323846;
constexpr double DEG2RAD_R = PI_R / 180.0;
constexpr double DROP_RADIUS_M = KppLayout::STREAM_RADIUS_M + 35.0;

std::shared_ptr<Mesh> addBox(Group& parent, double w, double h, double d, const MaterialPtr& mat,
                             double x, double y, double z, bool shadow = true) {
  auto m = make<Mesh>(boxGeometry(w, h, d), mat);
  m->position.set(x, y, z);
  m->castShadow = shadow;
  m->receiveShadow = true;
  parent.add(m);
  return m;
}

std::shared_ptr<Mesh> addCyl(Group& parent, double rt, double rb, double h, int segs, const MaterialPtr& mat,
                             double x, double y, double z, bool shadow = true) {
  auto m = make<Mesh>(cylinderGeometry(rt, rb, h, segs), mat);
  m->position.set(x, y, z);
  m->castShadow = shadow;
  m->receiveShadow = true;
  parent.add(m);
  return m;
}

void drawEuStars(const Ctx2D& g, double cx, double cy, double radius, double starR) {
  g.fillStyle("#ffd200");
  for (int i = 0; i < 12; i++) {
    const double ang = static_cast<double>(i) * (2.0 * PI_R / 12.0) - PI_R * 0.5;
    const double sx = cx + std::cos(ang) * radius;
    const double sy = cy + std::sin(ang) * radius;
    g.beginPath();
    for (int k = 0; k < 10; k++) {
      const double r = (k % 2 == 0) ? starR : starR * 0.42;
      const double a = -PI_R * 0.5 + static_cast<double>(k) * (PI_R / 5.0);
      const double px = sx + std::cos(a) * r;
      const double py = sy + std::sin(a) * r;
      if (k == 0) g.moveTo(px, py);
      else g.lineTo(px, py);
    }
    g.closePath();
    g.fill();
  }
}

bool isEuMember(const std::string& iso) {
  return iso == "DE" || iso == "PL" || iso == "CZ" || iso == "SK" || iso == "AT" ||
         iso == "FR" || iso == "NL" || iso == "BE" || iso == "DK" || iso == "LT" ||
         iso == "LV" || iso == "EE";
}

std::string countryBoardName(const std::string& iso) {
  if (iso == "DE") return "DEUTSCHLAND";
  if (iso == "PL") return "POLSKA";
  if (iso == "CZ") return "CESKA REPUBLIKA";
  if (iso == "AT") return "OSTERREICH";
  if (iso == "CH") return "SCHWEIZ / SUISSE";
  if (iso == "FR") return "FRANCE";
  if (iso == "NL") return "NEDERLAND";
  if (iso == "LT") return "LIETUVA";
  if (iso == "BY") return "BELARUS";
  if (iso == "UA") return "UKRAINA";
  if (iso == "RU") return "ROSSIYA";
  return iso;
}

std::string patrolServiceTitle(const BorderCheckpoint& cp) {
  if (cp.fromCountry == "PL" || cp.toCountry == "PL") return "ZOLL / STRAZ GRANICZNA";
  if (cp.fromCountry == "BY" || cp.toCountry == "BY" || cp.toCountry == "RU") return "CUSTOMS / BORDER PATROL";
  if (cp.toCountry == "CH") return "ZOLL / DOUANE";
  return "ZOLL / BUNDESPOLIZEI";
}

TexturePtr makeWeatheredAsphaltTex() {
  const Canvas c(512, 512);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#343940");
  g.fillRect(0, 0, 512, 512);
  // Subtle aggregate mineral speckles and tarmac tonal variation.
  uint32_t s = 0x51a7c3d1u;
  auto rnd = [&]() -> double {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return static_cast<double>(s & 0xffffu) / 65536.0;
  };
  for (int i = 0; i < 6500; i++) {
    const double x = rnd() * 512.0;
    const double y = rnd() * 512.0;
    const int shade = 40 + static_cast<int>(rnd() * 36.0);
    const double sz = 1.0 + rnd() * 2.6;
    char buf[32];
    std::snprintf(buf, sizeof buf, "rgb(%d,%d,%d)", shade, shade + 2, shade + 5);
    g.fillStyle(buf);
    g.fillRect(x, y, sz, sz);
  }
  // Subtle longitudinal tyre-wear darkening bands.
  for (const double tx : {110.0, 220.0, 340.0, 445.0}) {
    CanvasGradient gr = g.createLinearGradient(tx - 34, 0, tx + 34, 0);
    gr.addColorStop(0.0, "rgba(18,20,24,0.0)");
    gr.addColorStop(0.5, "rgba(18,20,24,0.22)");
    gr.addColorStop(1.0, "rgba(18,20,24,0.0)");
    g.fillStyle(gr);
    g.fillRect(tx - 34, 0, 68, 512);
  }
  // Hairline tar repair seams.
  g.strokeStyle("rgba(22,24,28,0.45)");
  g.lineWidth(2);
  g.beginPath();
  g.moveTo(0, 148);
  g.lineTo(190, 152);
  g.lineTo(512, 144);
  g.moveTo(0, 384);
  g.lineTo(310, 390);
  g.lineTo(512, 382);
  g.stroke();

  TexturePtr t = canvasTexture(c);
  t->wrapS = Wrapping::Repeat;
  t->wrapT = Wrapping::Repeat;
  t->repeat.set(4, 9);
  t->srgb = true;
  t->anisotropy = 8;
  return t;
}

TexturePtr makePrecastConcreteTex() {
  const Canvas c(256, 256);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#b4bac0");
  g.fillRect(0, 0, 256, 256);
  uint32_t s = 0x19283746u;
  auto rnd = [&]() -> double {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return static_cast<double>(s & 0xffffu) / 65536.0;
  };
  for (int i = 0; i < 2400; i++) {
    const int sh = 158 + static_cast<int>(rnd() * 38.0);
    char buf[32];
    std::snprintf(buf, sizeof buf, "rgb(%d,%d,%d)", sh, sh + 2, sh + 4);
    g.fillStyle(buf);
    g.fillRect(rnd() * 256.0, rnd() * 256.0, 2.0, 2.0);
  }
  g.strokeStyle("rgba(70,76,84,0.38)");
  g.lineWidth(2);
  g.strokeRect(1, 1, 126, 126);
  g.strokeRect(129, 1, 126, 126);
  g.strokeRect(1, 129, 126, 126);
  g.strokeRect(129, 129, 126, 126);
  TexturePtr t = canvasTexture(c);
  t->wrapS = Wrapping::Repeat;
  t->wrapT = Wrapping::Repeat;
  t->srgb = true;
  t->anisotropy = 4;
  return t;
}

TexturePtr makeTerminalWindowTex() {
  const Canvas c(512, 256);
  const Ctx2D g = c.getContext2D();
  // Dark anthracite aluminum curtain-wall frame.
  g.fillStyle("#232a33");
  g.fillRect(0, 0, 512, 256);

  // 4 illuminated architectural office bays with warm/cool lit interiors & blinds.
  for (int bay = 0; bay < 4; bay++) {
    const double x = 10.0 + bay * 124.0;
    const double w = 112.0;
    const bool warmRoom = (bay % 2 == 0);
    CanvasGradient wg = g.createLinearGradient(x, 12, x, 244);
    if (warmRoom) {
      wg.addColorStop(0.0, "#f5e3b0");
      wg.addColorStop(0.42, "#d2b980");
      wg.addColorStop(1.0, "#6a6864");
    } else {
      wg.addColorStop(0.0, "#d4ecff");
      wg.addColorStop(0.45, "#8cb6d6");
      wg.addColorStop(1.0, "#3b5166");
    }
    g.fillStyle(wg);
    g.fillRect(x, 12, w, 232);

    // Interior ceiling fluorescent glow strip.
    g.fillStyle(warmRoom ? "#fff8de" : "#eff8ff");
    g.fillRect(x + 14, 22, w - 28, 12);

    // Horizontal venetian blind slats near top of window.
    g.fillStyle("rgba(28,36,46,0.28)");
    for (int sy = 42; sy < 92; sy += 9) {
      g.fillRect(x, sy, w, 3);
    }

    // Subtle interior office desk / monitor silhouette near bottom.
    g.fillStyle("rgba(22,28,36,0.52)");
    g.fillRect(x + 16, 178, w - 32, 66);
    g.fillStyle("#54c6ff");
    g.fillRect(x + 36, 152, 34, 22);

    // Subtle diagonal glass sky reflection highlight.
    g.fillStyle("rgba(255,255,255,0.14)");
    g.beginPath();
    g.moveTo(x, 12);
    g.lineTo(x + 48, 12);
    g.lineTo(x + 12, 244);
    g.lineTo(x, 244);
    g.closePath();
    g.fill();

    // Inner vertical mullion.
    g.fillStyle("#2a323d");
    g.fillRect(x + w * 0.5 - 3, 12, 6, 232);
    g.fillRect(x, 128, w, 5);
  }

  TexturePtr t = canvasTexture(c);
  t->wrapS = Wrapping::Repeat;
  t->wrapT = Wrapping::ClampToEdge;
  t->srgb = true;
  t->anisotropy = 8;
  return t;
}

TexturePtr makeWeighDeckTex() {
  const Canvas c(256, 512);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#4b535d");
  g.fillRect(0, 0, 256, 512);
  // Transverse steel scale-plate seams & diamond tread pattern.
  g.strokeStyle("#282e35");
  g.lineWidth(4);
  for (int y = 0; y <= 512; y += 64) {
    g.beginPath();
    g.moveTo(0, y);
    g.lineTo(256, y);
    g.stroke();
  }
  g.fillStyle("rgba(255,255,255,0.12)");
  for (int y = 10; y < 512; y += 20) {
    for (int x = 22; x < 234; x += 24) {
      g.fillRect(x, y, 8, 3);
    }
  }
  // Yellow-black hazard safety borders along both outer edges of the scale.
  for (int y = 0; y < 512; y += 32) {
    g.fillStyle((y / 32) % 2 == 0 ? "#f2be00" : "#171a20");
    g.fillRect(0, y, 18, 32);
    g.fillRect(238, y, 18, 32);
  }
  // Painted "WAAGE / SCALE" legend on deck.
  g.fillStyle("#f2f4f7");
  g.textAlign("center");
  g.textBaseline("middle");
  g.font("700 32px sans-serif");
  g.fillText("LKW WAAGE", 128, 256);

  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return t;
}

TexturePtr makeWeighLedTex() {
  const Canvas c(512, 256);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#0b0f14");
  g.fillRect(0, 0, 512, 256);
  g.strokeStyle("#303844");
  g.lineWidth(10);
  g.strokeRect(8, 8, 496, 240);

  g.fillStyle("#f2be00");
  g.textAlign("center");
  g.textBaseline("middle");
  g.font("700 34px sans-serif");
  g.fillText("LKW-WAAGE / AXLE SCALE", 256, 52);

  g.fillStyle("#00ff6a");
  g.font("700 84px sans-serif");
  g.fillText("38.4 t", 256, 138);

  g.fillStyle("#7de6ff");
  g.font("700 30px sans-serif");
  g.fillText("TIR MANIFEST OK  |  MAX 40.0 t", 256, 214);

  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return t;
}

TexturePtr makeChainLinkTex() {
  const Canvas c(128, 128);
  const Ctx2D g = c.getContext2D();
  g.clearRect(0, 0, 128, 128);
  g.strokeStyle("rgba(182, 192, 202, 0.92)");
  g.lineWidth(3.0);
  for (int i = -128; i <= 256; i += 16) {
    g.beginPath();
    g.moveTo(i, 0);
    g.lineTo(i + 128, 128);
    g.moveTo(i, 128);
    g.lineTo(i + 128, 0);
    g.stroke();
  }
  TexturePtr t = canvasTexture(c);
  t->wrapS = Wrapping::Repeat;
  t->wrapT = Wrapping::Repeat;
  t->repeat.set(8, 3);
  t->srgb = true;
  t->anisotropy = 4;
  return t;
}

TexturePtr makePatrolLiveryTex() {
  const Canvas c(512, 128);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#cfd6de");
  g.fillRect(0, 0, 512, 128);
  // Crisp European Zoll / Border Patrol blue-yellow reflective hi-vis livery stripe.
  g.fillStyle("#0e4694");
  g.fillRect(0, 26, 512, 66);
  g.fillStyle("#ffe118");
  for (int x = 0; x < 512; x += 48) {
    g.fillRect(x, 86, 30, 12);
    g.fillRect(x + 12, 18, 24, 8);
  }
  g.fillStyle("#ffffff");
  g.textAlign("center");
  g.textBaseline("middle");
  g.font("700 44px sans-serif");
  g.fillText("ZOLL  |  BORDER", 256, 59);
  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return t;
}

TexturePtr makeBoomStripeTex() {
  const Canvas c(128, 16);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#f8f8f5");
  g.fillRect(0, 0, 128, 16);
  g.fillStyle("#d9161e");
  g.fillRect(0, 0, 64, 16);
  g.fillStyle("rgba(255,255,255,0.22)");
  g.fillRect(0, 2, 128, 3);
  TexturePtr t = canvasTexture(c);
  t->wrapS = Wrapping::Repeat;
  t->wrapT = Wrapping::ClampToEdge;
  t->srgb = true;
  t->anisotropy = 8;
  return t;
}

TexturePtr makeChevronTex() {
  const Canvas c(128, 128);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#f2be00");
  g.fillRect(0, 0, 128, 128);
  g.fillStyle("#15181d");
  for (int i = -128; i < 256; i += 36) {
    g.beginPath();
    g.moveTo(i, 0);
    g.lineTo(i + 18, 0);
    g.lineTo(i + 18 - 128, 128);
    g.lineTo(i - 128, 128);
    g.closePath();
    g.fill();
  }
  TexturePtr t = canvasTexture(c);
  t->wrapS = Wrapping::Repeat;
  t->wrapT = Wrapping::Repeat;
  t->srgb = true;
  t->anisotropy = 4;
  return t;
}

TexturePtr makeMatrixTex(bool greenArrow) {
  const Canvas c(256, 256);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#090c10");
  g.fillRect(0, 0, 256, 256);

  g.strokeStyle("#222a34");
  g.lineWidth(8);
  g.strokeRect(6, 6, 244, 244);

  g.fillStyle("#12171e");
  for (int y = 20; y <= 236; y += 12) {
    for (int x = 20; x <= 236; x += 12) {
      g.beginPath();
      g.arc(x, y, 2.2, 0, 2.0 * PI_R);
      g.fill();
    }
  }

  if (greenArrow) {
    g.fillStyle("rgba(0, 255, 102, 0.24)");
    g.beginPath();
    g.moveTo(100, 32);
    g.lineTo(156, 32);
    g.lineTo(156, 124);
    g.lineTo(208, 124);
    g.lineTo(128, 224);
    g.lineTo(48, 124);
    g.lineTo(100, 124);
    g.closePath();
    g.fill();

    g.fillStyle("#00ff66");
    g.beginPath();
    g.moveTo(108, 42);
    g.lineTo(148, 42);
    g.lineTo(148, 132);
    g.lineTo(192, 132);
    g.lineTo(128, 212);
    g.lineTo(64, 132);
    g.lineTo(108, 132);
    g.closePath();
    g.fill();

    g.fillStyle("#b8ffcf");
    for (int y = 52; y <= 200; y += 14) {
      for (int x = 76; x <= 180; x += 14) {
        const bool inShaft = (x >= 112 && x <= 144 && y <= 134);
        const bool inHead = (y >= 134 && std::abs(x - 128) <= static_cast<int>((208 - y) * 0.80));
        if (inShaft || inHead) {
          g.beginPath();
          g.arc(x, y, 3.0, 0, 2.0 * PI_R);
          g.fill();
        }
      }
    }
  } else {
    g.strokeStyle("rgba(255, 28, 28, 0.28)");
    g.lineWidth(38);
    g.lineCap("round");
    g.beginPath();
    g.moveTo(56, 56);
    g.lineTo(200, 200);
    g.moveTo(200, 56);
    g.lineTo(56, 200);
    g.stroke();

    g.strokeStyle("#ff2020");
    g.lineWidth(24);
    g.beginPath();
    g.moveTo(56, 56);
    g.lineTo(200, 200);
    g.moveTo(200, 56);
    g.lineTo(56, 200);
    g.stroke();

    g.strokeStyle("#ffb4b4");
    g.lineWidth(7);
    g.beginPath();
    g.moveTo(58, 58);
    g.lineTo(198, 198);
    g.moveTo(198, 58);
    g.lineTo(58, 198);
    g.stroke();
  }

  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return t;
}

TexturePtr makeLaneRoleTex(KppLaneRole role) {
  const Canvas c(512, 160);
  const Ctx2D g = c.getContext2D();

  const char* bg = "#104596";
  if (role == KppLaneRole::AllPassports) bg = "#1b2e4a";
  else if (role == KppLaneRole::Bus) bg = "#134e8e";
  else if (role == KppLaneRole::TirTrucks) bg = "#0c5e34";

  g.fillStyle(bg);
  g.fillRect(0, 0, 512, 160);
  g.strokeStyle("#ffffff");
  g.lineWidth(7);
  g.strokeRect(8, 8, 496, 144);

  g.fillStyle("#ffffff");
  g.textBaseline("middle");

  if (role == KppLaneRole::EuCars) {
    drawEuStars(g, 82, 80, 40, 7.5);
    g.fillStyle("#ffffff");
    g.font("700 44px sans-serif");
    g.textAlign("center");
    g.fillText("EU", 82, 82);
    g.textAlign("left");
    g.font("700 46px sans-serif");
    g.fillText("EU / PKW", 156, 62);
    g.fillStyle("#d7e8ff");
    g.font("600 26px sans-serif");
    g.fillText("EEA / CH CARS", 158, 110);
  } else if (role == KppLaneRole::AllPassports) {
    g.strokeStyle("#ffd200");
    g.lineWidth(5);
    g.strokeRect(46, 40, 56, 80);
    g.beginPath();
    g.arc(74, 76, 15, 0, 2.0 * PI_R);
    g.stroke();
    g.fillStyle("#ffffff");
    g.textAlign("left");
    g.font("700 40px sans-serif");
    g.fillText("ALL PASSPORTS", 128, 64);
    g.fillStyle("#cdd9e8");
    g.font("600 25px sans-serif");
    g.fillText("CARS / CUSTOMS", 130, 110);
  } else if (role == KppLaneRole::Bus) {
    g.fillStyle("#ffffff");
    g.fillRect(42, 54, 92, 46);
    g.fillStyle(bg);
    g.fillRect(50, 62, 22, 16);
    g.fillRect(78, 62, 22, 16);
    g.fillRect(106, 62, 20, 16);
    g.fillStyle("#ffffff");
    g.beginPath();
    g.arc(62, 104, 9, 0, 2.0 * PI_R);
    g.arc(114, 104, 9, 0, 2.0 * PI_R);
    g.fill();
    g.textAlign("left");
    g.font("700 48px sans-serif");
    g.fillText("BUS / COACH", 158, 64);
    g.fillStyle("#d7e8ff");
    g.font("600 26px sans-serif");
    g.fillText("PASSENGER LINES", 160, 110);
  } else {
    g.fillStyle("#0e4494");
    g.fillRect(34, 42, 106, 76);
    g.strokeStyle("#ffffff");
    g.lineWidth(5);
    g.strokeRect(34, 42, 106, 76);
    g.fillStyle("#ffffff");
    g.textAlign("center");
    g.font("700 42px sans-serif");
    g.fillText("TIR", 87, 82);

    g.textAlign("left");
    g.font("700 42px sans-serif");
    g.fillText("LKW / TIR", 164, 62);
    g.fillStyle("#d4ffe4");
    g.font("700 27px sans-serif");
    g.fillText("WAAGE / CUSTOMS", 166, 110);
  }

  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return t;
}

TexturePtr makeMonitorTex() {
  const Canvas c(256, 160);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#081d34");
  g.fillRect(0, 0, 256, 160);
  g.fillStyle("#12487a");
  g.fillRect(0, 0, 256, 26);
  g.fillStyle("#7fe3ff");
  g.font("700 14px sans-serif");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillText("SIS-II / PASSPORT CONTROL", 10, 13);
  g.fillStyle("#1d6499");
  g.fillRect(14, 40, 64, 82);
  g.fillStyle("#8cd9ff");
  g.beginPath();
  g.arc(46, 68, 14, 0, 2.0 * PI_R);
  g.fill();
  g.fillRect(28, 86, 36, 28);
  g.fillStyle("#3ce88a");
  g.fillRect(92, 42, 144, 14);
  g.fillStyle("#68c4ff");
  g.fillRect(92, 66, 118, 10);
  g.fillRect(92, 84, 132, 10);
  g.fillRect(92, 102, 96, 10);
  g.fillStyle("#00e676");
  g.fillRect(14, 132, 228, 16);
  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  return t;
}

TexturePtr makeFlagTex(const std::string& iso) {
  const Canvas c(256, 160);
  const Ctx2D g = c.getContext2D();

  const auto hStripes = [&](const std::vector<const char*>& cols) {
    const double h = 160.0 / static_cast<double>(cols.size());
    for (size_t i = 0; i < cols.size(); i++) {
      g.fillStyle(cols[i]);
      g.fillRect(0, static_cast<double>(i) * h, 256, h + 1.0);
    }
  };
  const auto vStripes = [&](const std::vector<const char*>& cols) {
    const double w = 256.0 / static_cast<double>(cols.size());
    for (size_t i = 0; i < cols.size(); i++) {
      g.fillStyle(cols[i]);
      g.fillRect(static_cast<double>(i) * w, 0, w + 1.0, 160);
    }
  };

  if (iso == "EU") {
    g.fillStyle("#003399");
    g.fillRect(0, 0, 256, 160);
    drawEuStars(g, 128, 80, 48, 8.5);
  } else if (iso == "DE") {
    hStripes({"#141414", "#dd0000", "#ffce00"});
  } else if (iso == "PL") {
    hStripes({"#f7f7f7", "#dc143c"});
  } else if (iso == "CZ") {
    hStripes({"#f7f7f7", "#d7141a"});
    g.fillStyle("#11457e");
    g.beginPath();
    g.moveTo(0, 0);
    g.lineTo(128, 80);
    g.lineTo(0, 160);
    g.closePath();
    g.fill();
  } else if (iso == "AT") {
    hStripes({"#ed2939", "#f7f7f7", "#ed2939"});
  } else if (iso == "CH") {
    g.fillStyle("#da291c");
    g.fillRect(0, 0, 256, 160);
    g.fillStyle("#ffffff");
    g.fillRect(108, 32, 40, 96);
    g.fillRect(80, 60, 96, 40);
  } else if (iso == "FR") {
    vStripes({"#002395", "#f7f7f7", "#ed2939"});
  } else if (iso == "NL") {
    hStripes({"#ae1c28", "#f7f7f7", "#21468b"});
  } else if (iso == "LT") {
    hStripes({"#fdb913", "#006a44", "#c1272d"});
  } else if (iso == "BY") {
    g.fillStyle("#c8313e");
    g.fillRect(0, 0, 256, 107);
    g.fillStyle("#4aa657");
    g.fillRect(0, 107, 256, 53);
    g.fillStyle("#ffffff");
    g.fillRect(0, 0, 32, 160);
    g.fillStyle("#c8313e");
    for (int y = 8; y < 152; y += 22) {
      g.beginPath();
      g.moveTo(16, y);
      g.lineTo(26, y + 9);
      g.lineTo(16, y + 18);
      g.lineTo(6, y + 9);
      g.closePath();
      g.fill();
    }
  } else if (iso == "UA") {
    hStripes({"#0057b7", "#ffd700"});
  } else if (iso == "RU") {
    hStripes({"#f7f7f7", "#0039a6", "#d52b1e"});
  } else {
    g.fillStyle("#15458a");
    g.fillRect(0, 0, 256, 160);
  }

  CanvasGradient gr = g.createLinearGradient(0, 0, 256, 0);
  gr.addColorStop(0.0, "rgba(0,0,0,0.12)");
  gr.addColorStop(0.3, "rgba(255,255,255,0.06)");
  gr.addColorStop(0.65, "rgba(0,0,0,0.08)");
  gr.addColorStop(1.0, "rgba(255,255,255,0.04)");
  g.fillStyle(gr);
  g.fillRect(0, 0, 256, 160);

  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return t;
}

TexturePtr makeSpeedRingSignTex(int kmh) {
  const Canvas c(256, 256);
  const Ctx2D g = c.getContext2D();
  g.clearRect(0, 0, 256, 256);
  g.fillStyle("#c8141c");
  g.beginPath();
  g.arc(128, 128, 122, 0, 2.0 * PI_R);
  g.fill();
  g.fillStyle("#ffffff");
  g.beginPath();
  g.arc(128, 128, 92, 0, 2.0 * PI_R);
  g.fill();
  g.fillStyle("#111316");
  g.textAlign("center");
  g.textBaseline("middle");
  g.font("700 108px sans-serif");
  g.fillText(std::to_string(kmh), 128, 134);
  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 4;
  return t;
}

void drawDownArrow(const Ctx2D& g, double cx, double yTop, double yBot, double hw) {
  g.fillStyle("#ffffff");
  const double midY = yTop + (yBot - yTop) * 0.56;
  g.beginPath();
  g.moveTo(cx - hw * 0.38, yTop);
  g.lineTo(cx + hw * 0.38, yTop);
  g.lineTo(cx + hw * 0.38, midY);
  g.lineTo(cx + hw, midY);
  g.lineTo(cx, yBot);
  g.lineTo(cx - hw, midY);
  g.lineTo(cx - hw * 0.38, midY);
  g.closePath();
  g.fill();
}

}  // namespace

BorderKppRenderer::BorderKppRenderer() {
  group->name = "border checkpoints";
}

BorderKppRenderer::~BorderKppRenderer() {
  clear();
}

void BorderKppRenderer::ensureSharedMaterials() {
  if (matConcrete_) return;

  matAsphaltApron_ = lambert({.map = makeWeatheredAsphaltTex(), .polygonOffset = true, .polygonOffsetFactor = -1.0, .polygonOffsetUnits = -2.0});
  matConcrete_ = lambert({.map = makePrecastConcreteTex()});
  matConcreteDark_ = lambert({.color = Color(0x697078)});
  matPaintWhite_ = lambert({.color = Color(0xeeeff2), .polygonOffset = true, .polygonOffsetFactor = -2.0, .polygonOffsetUnits = -4.0});
  matPaintYellow_ = lambert({.color = Color(0xf0be18), .polygonOffset = true, .polygonOffsetFactor = -2.0, .polygonOffsetUnits = -4.0});
  matRumbleRed_ = lambert({.color = Color(0xc82420), .polygonOffset = true, .polygonOffsetFactor = -2.0, .polygonOffsetUnits = -4.0});
  matSteelDark_ = phong({.color = Color(0x282e37), .specular = Color(0x46505e), .shininess = 42});
  matSteelGalv_ = phong({.color = Color(0x9ea7b0), .specular = Color(0x707c88), .shininess = 50});
  matSteelSilver_ = phong({.color = Color(0xc4cbd3), .specular = Color(0x8894a0), .shininess = 60});
  matCanopySoffit_ = lambert({.color = Color(0xdce1e8)});
  matCanopyNavy_ = phong({.color = Color(0x163462), .specular = Color(0x344a6e), .shininess = 32});
  matCanopyLight_ = basic({.color = Color(0xf4f9ff)});
  matBoothWall_ = phong({.color = Color(0xd9dfe6), .specular = Color(0x404850), .shininess = 24});
  matBoothTrim_ = phong({.color = Color(0x193c70), .specular = Color(0x304868), .shininess = 36});
  matBoothGlass_ = phong({.color = Color(0x8cbcd8), .transparent = true, .opacity = 0.36, .depthWrite = false, .specular = Color(0xd8f0ff), .shininess = 110});
  matDeskWood_ = lambert({.color = Color(0x8c6d4e)});
  matMonitorGlow_ = basic({.map = makeMonitorTex()});
  matOfficerNavy_ = lambert({.color = Color(0x192c4b)});
  matOfficerSkin_ = lambert({.color = Color(0xdcb08a)});
  matOfficerHiVis_ = basic({.color = Color(0xf2d418)});
  matDriveYellow_ = phong({.color = Color(0xe69c14), .specular = Color(0x554422), .shininess = 34});
  matBoomStripe_ = phong({.map = makeBoomStripeTex(), .specular = Color(0x505050), .shininess = 48});
  matBoomSkirt_ = lambert({.color = Color(0xe8ecef)});
  matChevron_ = lambert({.map = makeChevronTex()});
  matHousingBlack_ = phong({.color = Color(0x181b20), .specular = Color(0x383d46), .shininess = 28});
  matGoldFinial_ = phong({.color = Color(0xe5b732), .specular = Color(0xfff0aa), .shininess = 90});

  matTerminalWall_ = phong({.color = Color(0xdbe0e6), .specular = Color(0x384048), .shininess = 20});
  matTerminalWindow_ = basic({.map = makeTerminalWindowTex()});
  matWeighDeck_ = phong({.map = makeWeighDeckTex(), .specular = Color(0x55606e), .shininess = 38});
  matWeighLed_ = basic({.map = makeWeighLedTex()});
  matFenceMesh_ = lambert({.map = makeChainLinkTex(), .transparent = true, .side = Side::Double, .alphaTest = 0.25});
  matFloodLens_ = basic({.color = Color(0xfff6dd)});
  matFloodHalo_ = basic({.color = Color(0xffe9b5), .transparent = true, .opacity = 0.14, .side = Side::Double, .depthWrite = false, .blending = Blending::Additive});
  matPatrolBody_ = phong({.color = Color(0xcfd6de), .specular = Color(0x90a0b0), .shininess = 75});
  matPatrolStripe_ = phong({.map = makePatrolLiveryTex(), .specular = Color(0x607080), .shininess = 60});
  matPatrolGlass_ = phong({.color = Color(0x203244), .specular = Color(0x98c2e0), .shininess = 100});
  matTyreBlack_ = lambert({.color = Color(0x1b1d20)});
  matBlueOn_ = basic({.color = Color(0x1e88ff)});
  matBlueOff_ = lambert({.color = Color(0x0c244a)});

  matMatrixGreen_ = basic({.map = makeMatrixTex(true)});
  matMatrixRed_ = basic({.map = makeMatrixTex(false)});
  matLampRedOn_ = basic({.color = Color(0xff2018)});
  matLampRedOff_ = lambert({.color = Color(0x3b0e0e)});
  matLampGreenOn_ = basic({.color = Color(0x00f562)});
  matLampGreenOff_ = lambert({.color = Color(0x0b361a)});
  matBeaconOff_ = lambert({.color = Color(0x4a3812)});
  matBeaconAmber_ = basic({.color = Color(0xffb314)});
  matBeaconRed_ = basic({.color = Color(0xff1a1a)});

  matLaneRole_[0] = basic({.map = makeLaneRoleTex(KppLaneRole::EuCars)});
  matLaneRole_[1] = basic({.map = makeLaneRoleTex(KppLaneRole::AllPassports)});
  matLaneRole_[2] = basic({.map = makeLaneRoleTex(KppLaneRole::Bus)});
  matLaneRole_[3] = basic({.map = makeLaneRoleTex(KppLaneRole::TirTrucks)});
}

MaterialPtr BorderKppRenderer::flagMaterialFor(const std::string& iso) {
  auto it = flagMaterials_.find(iso);
  if (it != flagMaterials_.end()) return it->second;
  MaterialPtr m = lambert({.map = makeFlagTex(iso), .side = Side::Double});
  flagMaterials_[iso] = m;
  return m;
}

MaterialPtr BorderKppRenderer::makeCanopyBannerMat(const BorderCheckpoint& cp, bool exitSide) {
  const Canvas c(2048, 256);
  const Ctx2D g = c.getContext2D();

  CanvasGradient bg = g.createLinearGradient(0, 0, 0, 256);
  bg.addColorStop(0.0, "#10284d");
  bg.addColorStop(0.55, "#17396e");
  bg.addColorStop(1.0, "#0f2445");
  g.fillStyle(bg);
  g.fillRect(0, 0, 2048, 256);

  g.fillStyle("#d8e0e8");
  g.fillRect(0, 0, 2048, 12);
  g.fillRect(0, 244, 2048, 12);
  g.fillStyle("#ffd200");
  g.fillRect(0, 232, 2048, 10);

  if (isEuMember(cp.fromCountry) || isEuMember(cp.toCountry)) {
    drawEuStars(g, 130, 124, 62, 11.0);
    g.fillStyle("#ffffff");
    g.textAlign("center");
    g.textBaseline("middle");
    g.font("700 44px sans-serif");
    g.fillText(cp.fromCountry, 130, 126);

    drawEuStars(g, 1918, 124, 62, 11.0);
    g.fillStyle("#ffffff");
    g.fillText(cp.toCountry, 1918, 126);
  } else {
    g.strokeStyle("#ffd200");
    g.lineWidth(8);
    g.strokeRect(56, 56, 148, 136);
    g.strokeRect(1844, 56, 148, 136);
    g.fillStyle("#ffffff");
    g.textAlign("center");
    g.textBaseline("middle");
    g.font("700 58px sans-serif");
    g.fillText(cp.fromCountry, 130, 126);
    g.fillText(cp.toCountry, 1918, 126);
  }

  g.textAlign("center");
  g.textBaseline("middle");
  if (!exitSide) {
    const std::string title = kppCanopyBanner(cp);
    g.fillStyle("#ffffff");
    g.font("700 72px sans-serif");
    g.fillText(title, 1024, 96, 1560);

    const std::string sub = cp.name + "   |   " + cp.highway;
    g.fillStyle("#ffd94a");
    g.font("600 42px sans-serif");
    g.fillText(sub, 1024, 178, 1520);
  } else {
    const std::string welcome = "WELCOME TO " + countryBoardName(cp.toCountry);
    g.fillStyle("#ffffff");
    g.font("700 76px sans-serif");
    g.fillText(welcome, 1024, 98, 1560);

    const std::string sub = cp.highway + "   |   SAFE JOURNEY / GUTE FAHRT";
    g.fillStyle("#c8e2ff");
    g.font("600 42px sans-serif");
    g.fillText(sub, 1024, 178, 1520);
  }

  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return basic({.map = t});
}

MaterialPtr BorderKppRenderer::makeApproachGantryMat(const BorderCheckpoint& cp) {
  const Canvas c(2048, 384);
  const Ctx2D g = c.getContext2D();

  // Highway gantry blue background (or emerald green for alpine/CIS motorways).
  const CountryRules& dst = countryRulesFor(cp.toCountry);
  g.fillStyle(dst.signStyle.motorwayBg ? dst.signStyle.motorwayBg : "#154f9c");
  g.fillRect(0, 0, 2048, 384);
  g.strokeStyle("#ffffff");
  g.lineWidth(12);
  g.strokeRect(10, 10, 2028, 364);

  // Top international corridor header bar.
  g.fillStyle("#0e2548");
  g.fillRect(16, 16, 2016, 98);
  g.fillStyle("#ffd200");
  g.fillRect(16, 112, 2016, 6);

  g.fillStyle("#ffffff");
  g.textAlign("center");
  g.textBaseline("middle");
  g.font("700 54px sans-serif");
  const std::string header = "BORDER CONTROL  " + cp.fromCountry + " -> " + cp.toCountry + "   |   " +
                             cp.name + "   |   " + cp.highway;
  g.fillText(header, 1024, 65, 1940);

  // 4 aligned overhead lane-assignment columns matching KppLayout::LANE_X!
  const char* titles[4] = {"EU / PKW", "ALL PASSPORTS", "BUS / COACH", "LKW / TIR / WAAGE"};
  const double colX[4] = {280.0, 740.0, 1210.0, 1720.0};
  for (int i = 0; i < 4; i++) {
    if (i > 0) {
      g.fillStyle("rgba(255,255,255,0.45)");
      g.fillRect(colX[i] - 235.0, 128, 4, 232);
    }
    g.fillStyle("#ffffff");
    g.font("700 44px sans-serif");
    g.fillText(titles[i], colX[i], 182, 420);
    drawDownArrow(g, colX[i], 224, 342, 42);
  }

  // Crisp 40 km/h speed limit ring on left & right shoulders of the gantry plate.
  for (const double sx : {76.0, 1972.0}) {
    g.fillStyle("#c8141c");
    g.beginPath();
    g.arc(sx, 250, 56, 0, 2.0 * PI_R);
    g.fill();
    g.fillStyle("#ffffff");
    g.beginPath();
    g.arc(sx, 250, 42, 0, 2.0 * PI_R);
    g.fill();
    g.fillStyle("#111316");
    g.font("700 46px sans-serif");
    g.fillText("40", sx, 253);
  }

  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return lambert({.map = t});
}

MaterialPtr BorderKppRenderer::makeExitGantryMat(const BorderCheckpoint& cp) {
  const Canvas c(2048, 320);
  const Ctx2D g = c.getContext2D();
  const CountryRules& dst = countryRulesFor(cp.toCountry);

  g.fillStyle("#104496");
  g.fillRect(0, 0, 2048, 320);
  g.strokeStyle("#ffffff");
  g.lineWidth(12);
  g.strokeRect(10, 10, 2028, 300);

  if (isEuMember(cp.toCountry)) {
    drawEuStars(g, 190, 160, 86, 14.0);
    g.fillStyle("#ffffff");
    g.textAlign("center");
    g.textBaseline("middle");
    g.font("700 52px sans-serif");
    g.fillText(cp.toCountry, 190, 162);
  } else {
    g.fillStyle("#ffd200");
    g.textAlign("center");
    g.textBaseline("middle");
    g.font("700 84px sans-serif");
    g.fillText(cp.toCountry, 190, 162);
  }

  g.fillStyle("#ffffff");
  g.textAlign("center");
  g.textBaseline("middle");
  g.font("700 82px sans-serif");
  g.fillText(countryBoardName(cp.toCountry), 1024, 114, 1300);

  char limits[128];
  const int mw = dst.motorwayKmh > 0.0 ? static_cast<int>(std::lround(dst.motorwayKmh))
                                       : static_cast<int>(std::lround(dst.advisoryMotorwayKmh));
  std::snprintf(limits, sizeof limits, "URBAN %d  |  RURAL %d  |  MOTORWAY %d km/h%s",
                static_cast<int>(std::lround(dst.urbanKmh)),
                static_cast<int>(std::lround(dst.ruralKmh)),
                mw,
                dst.daytimeLightsMandatory ? "  |  LIGHTS 24/7" : "");
  g.fillStyle("#ffd94a");
  g.font("700 40px sans-serif");
  g.fillText(limits, 1024, 226, 1520);

  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return lambert({.map = t});
}

MaterialPtr BorderKppRenderer::makeTerminalSignMat(const BorderCheckpoint& cp) {
  const Canvas c(1024, 160);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#122c56");
  g.fillRect(0, 0, 1024, 160);
  g.fillStyle("#ffd200");
  g.fillRect(0, 146, 1024, 14);
  g.fillStyle("#ffffff");
  g.textAlign("center");
  g.textBaseline("middle");
  g.font("700 54px sans-serif");
  g.fillText("ZOLL / CUSTOMS / PASSPORT OFFICE", 512, 66, 960);
  g.fillStyle("#c8e2ff");
  g.font("600 32px sans-serif");
  g.fillText(patrolServiceTitle(cp) + "  |  24H CONTROL", 512, 118, 940);
  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return basic({.map = t});
}

MaterialPtr BorderKppRenderer::makeWelcomeBoardMat(const BorderCheckpoint& cp) {
  const Canvas c(512, 680);
  const Ctx2D g = c.getContext2D();

  const CountryRules& rules = countryRulesFor(cp.toCountry);

  g.fillStyle("#124ca6");
  g.fillRect(0, 0, 512, 680);
  g.strokeStyle("#ffffff");
  g.lineWidth(14);
  g.strokeRect(14, 14, 484, 652);

  g.textAlign("center");
  g.textBaseline("middle");
  if (isEuMember(cp.toCountry)) {
    drawEuStars(g, 256, 86, 48, 8.5);
    g.fillStyle("#ffffff");
    g.font("700 32px sans-serif");
    g.fillText(cp.toCountry, 256, 88);
    g.font("700 38px sans-serif");
    g.fillText(countryBoardName(cp.toCountry), 256, 166, 440);
  } else {
    g.fillStyle("#ffd200");
    g.font("700 48px sans-serif");
    g.fillText(cp.toCountry, 256, 76);
    g.fillStyle("#ffffff");
    g.font("700 40px sans-serif");
    g.fillText(countryBoardName(cp.toCountry), 256, 146, 440);
  }

  g.fillStyle("#ffffff");
  g.fillRect(36, 198, 440, 4);

  const auto drawLimitRow = [&](double rowY, const char* label, double kmh, bool advisoryBlue) {
    g.fillStyle("#ffffff");
    g.textAlign("left");
    g.font("700 30px sans-serif");
    g.fillText(label, 52, rowY);

    const double cx = 384.0;
    if (advisoryBlue) {
      g.fillStyle("#1565c0");
      g.fillRect(cx - 46, rowY - 40, 92, 80);
      g.strokeStyle("#ffffff");
      g.lineWidth(6);
      g.strokeRect(cx - 46, rowY - 40, 92, 80);
      g.fillStyle("#ffffff");
      g.textAlign("center");
      g.font("700 42px sans-serif");
      g.fillText(std::to_string(static_cast<int>(std::lround(kmh))), cx, rowY + 2);
    } else {
      g.fillStyle("#c8141c");
      g.beginPath();
      g.arc(cx, rowY, 44, 0, 2.0 * PI_R);
      g.fill();
      g.fillStyle("#ffffff");
      g.beginPath();
      g.arc(cx, rowY, 33, 0, 2.0 * PI_R);
      g.fill();
      g.fillStyle("#111316");
      g.textAlign("center");
      g.font("700 36px sans-serif");
      g.fillText(std::to_string(static_cast<int>(std::lround(kmh))), cx, rowY + 2);
    }
  };

  drawLimitRow(268, "URBAN", rules.urbanKmh, false);
  drawLimitRow(368, "RURAL", rules.ruralKmh, false);
  drawLimitRow(468, "EXPRESS", rules.expresswayKmh, false);
  if (rules.motorwayKmh > 0.0) {
    drawLimitRow(568, "MOTORWAY", rules.motorwayKmh, false);
  } else {
    drawLimitRow(568, "AUTOBAHN", rules.advisoryMotorwayKmh, true);
  }

  if (rules.daytimeLightsMandatory) {
    g.fillStyle("#ffd200");
    g.fillRect(36, 620, 440, 34);
    g.fillStyle("#11161e");
    g.textAlign("center");
    g.font("700 22px sans-serif");
    g.fillText("LOW BEAMS MANDATORY 24/7", 256, 638);
  } else {
    g.fillStyle("#cfe2ff");
    g.textAlign("center");
    g.font("600 21px sans-serif");
    g.fillText(rules.trafficCode, 256, 638);
  }

  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  return lambert({.map = t});
}

void BorderKppRenderer::buildApproachAndExitGantries(Group& g, Site& site, const BorderCheckpoint& cp) {
  const auto buildTrussPortal = [&](double gz, double signH, const MaterialPtr& signMat, bool addBeacons) {
    const double leftX = -14.2;
    const double rightX = 14.5;
    const double span = rightX - leftX;
    const double cx = (leftX + rightX) * 0.5;
    const double towerH = 8.4;

    // Grounded concrete footings + galvanized twin steel lattice portal towers.
    for (const double tx : {leftX, rightX}) {
      addBox(g, 1.35, 1.8, 1.35, matConcreteDark_, tx, -0.45, gz);
      addBox(g, 0.72, 0.9, 0.72, matChevron_, tx, 0.85, gz, false);
      // Twin vertical legs + cross braces per tower.
      addCyl(g, 0.14, 0.16, towerH, 10, matSteelGalv_, tx, towerH * 0.5, gz - 0.36);
      addCyl(g, 0.14, 0.16, towerH, 10, matSteelGalv_, tx, towerH * 0.5, gz + 0.36);
      for (double h = 1.4; h <= 7.4; h += 1.5) {
        addBox(g, 0.14, 0.10, 0.82, matSteelGalv_, tx, h, gz, false);
      }
    }

    // Horizontal steel space-frame bridge chords spanning all 4 lanes (clear headroom 6.0 m).
    addBox(g, span + 0.6, 0.18, 0.18, matSteelGalv_, cx, 6.25, gz - 0.36);
    addBox(g, span + 0.6, 0.18, 0.18, matSteelGalv_, cx, 6.25, gz + 0.36);
    addBox(g, span + 0.6, 0.18, 0.18, matSteelGalv_, cx, 7.95, gz - 0.36);
    addBox(g, span + 0.6, 0.18, 0.18, matSteelGalv_, cx, 7.95, gz + 0.36);
    for (double bx = leftX + 1.0; bx <= rightX - 1.0; bx += 2.2) {
      addBox(g, 0.10, 1.70, 0.10, matSteelGalv_, bx, 7.10, gz - 0.36, false);
      addBox(g, 0.10, 1.70, 0.10, matSteelGalv_, bx, 7.10, gz + 0.36, false);
      addBox(g, 0.10, 0.10, 0.78, matSteelGalv_, bx, 6.25, gz, false);
      addBox(g, 0.10, 0.10, 0.78, matSteelGalv_, bx, 7.95, gz, false);
    }

    // Main highway gantry plate facing oncoming traffic (+Z).
    const double plateW = 24.4;
    addBox(g, plateW + 0.2, signH + 0.18, 0.12, matSteelSilver_, cx, 7.15, gz + 0.44);
    auto face = make<Mesh>(planeGeometry(plateW, signH), signMat);
    face->position.set(cx, 7.15, gz + 0.52);
    g.add(face);

    if (addBeacons) {
      for (const double bx : {cx - 11.4, cx + 11.4}) {
        addCyl(g, 0.10, 0.12, 0.24, 10, matHousingBlack_, bx, 8.22, gz + 0.44, false);
        auto b = make<Mesh>(sphereGeometry(0.14, 10, 8), matBeaconAmber_);
        b->position.set(bx, 8.40, gz + 0.44);
        g.add(b);
        site.gantryBeacons.push_back(b);
      }
    }
  };

  // Approach gantry at z = +33.0 m (lane-assignment + national 40 km/h + flashing beacons).
  buildTrussPortal(33.0, 2.85, makeApproachGantryMat(cp), true);
  // Exit gantry at z = -23.0 m (destination welcome + speed summary).
  buildTrussPortal(-23.0, 2.35, makeExitGantryMat(cp), false);
}

void BorderKppRenderer::buildCustomsTerminalAndAnnex(Group& g, const BorderCheckpoint& cp) {
  // 1. Right-side two-storey Customs Control Building / Passport Terminal (x = +20.2 m, z = -9 .. +11 m).
  {
    const double bx = 20.2;
    const double bz = 1.0;
    const double bw = 9.4;
    const double bd = 21.0;
    // Deep grounded granite foundation plinth preventing any gap on sloped embankments.
    addBox(g, bw + 0.6, 2.2, bd + 0.6, matConcreteDark_, bx, -0.45, bz);
    // Main two-storey insulated architectural block.
    addBox(g, bw, 6.4, bd, matTerminalWall_, bx, 3.85, bz);
    // Deep navy customs fascia bands (mid floor & parapet).
    addBox(g, bw + 0.16, 0.55, bd + 0.16, matCanopyNavy_, bx, 3.85, bz, false);
    addBox(g, bw + 0.24, 0.72, bd + 0.24, matCanopyNavy_, bx, 6.80, bz, false);
    addBox(g, bw + 0.42, 0.16, bd + 0.42, matSteelSilver_, bx, 7.22, bz, false);

    // Two rows of illuminated architectural office windows facing the plaza (-X) AND approach (+Z).
    for (const double wy : {2.25, 5.25}) {
      auto winPlaza = make<Mesh>(planeGeometry(bd - 2.6, 1.55), matTerminalWindow_);
      winPlaza->position.set(bx - bw * 0.5 - 0.04, wy, bz);
      winPlaza->rotation.y = -PI_R * 0.5;
      g.add(winPlaza);

      auto winFront = make<Mesh>(planeGeometry(bw - 1.8, 1.55), matTerminalWindow_);
      winFront->position.set(bx, wy, bz + bd * 0.5 + 0.04);
      g.add(winFront);
    }

    // Vertical aluminum architectural pilasters along plaza facade.
    for (double pz = bz - bd * 0.5 + 1.0; pz <= bz + bd * 0.5 - 0.5; pz += 4.5) {
      addBox(g, 0.18, 6.4, 0.22, matSteelSilver_, bx - bw * 0.5 - 0.06, 3.85, pz, false);
    }

    // Cantilevered glass entrance porch & steps facing the checkpoint lanes (-X).
    addBox(g, 2.2, 0.18, 4.4, matSteelDark_, bx - bw * 0.5 - 1.1, 3.15, bz + 2.5);
    addBox(g, 1.8, 0.06, 3.6, matCanopyLight_, bx - bw * 0.5 - 1.0, 3.04, bz + 2.5, false);
    addBox(g, 0.12, 2.55, 2.6, matBoothGlass_, bx - bw * 0.5 - 0.08, 1.92, bz + 2.5, false);
    addBox(g, 1.6, 0.48, 3.8, matConcrete_, bx - bw * 0.5 - 0.8, 0.24, bz + 2.5);

    // Illuminated rooftop customs signage facing BOTH the lanes (-X) and oncoming traffic (+Z).
    const MaterialPtr termSign = makeTerminalSignMat(cp);
    addBox(g, 0.24, 1.25, 11.4, matCanopyNavy_, bx - bw * 0.5 + 0.3, 7.90, bz);
    auto signPlaza = make<Mesh>(planeGeometry(11.0, 1.12), termSign);
    signPlaza->position.set(bx - bw * 0.5 + 0.15, 7.90, bz);
    signPlaza->rotation.y = -PI_R * 0.5;
    g.add(signPlaza);

    addBox(g, 8.6, 1.15, 0.24, matCanopyNavy_, bx, 7.85, bz + bd * 0.5 - 0.2);
    auto signFront = make<Mesh>(planeGeometry(8.2, 1.05), termSign);
    signFront->position.set(bx, 7.85, bz + bd * 0.5 - 0.06);
    g.add(signFront);

    // Rooftop HVAC chiller boxes, communications lattice mast & satellite dish.
    addBox(g, 2.6, 1.1, 3.4, matSteelGalv_, bx + 1.4, 7.80, bz - 4.5);
    addBox(g, 1.8, 0.9, 2.2, matSteelGalv_, bx + 1.4, 7.70, bz + 3.5);
    addCyl(g, 0.08, 0.14, 5.2, 8, matSteelSilver_, bx - 1.2, 9.85, bz - 6.0);
    addCyl(g, 0.55, 0.18, 0.25, 14, matBoothWall_, bx - 1.2, 11.4, bz - 5.5);
  }

  // 2. Left-side Secondary Vehicle Inspection Bay & Guard Annex (x = -19.2 m, z = -3 .. +11 m).
  {
    const double lx = -19.2;
    const double lz = 4.0;
    addBox(g, 7.6, 1.8, 15.0, matConcreteDark_, lx, -0.85, lz);
    // Guardhouse annex block at rear of bay.
    addBox(g, 6.2, 3.6, 5.6, matTerminalWall_, lx, 1.85, lz - 4.2);
    addBox(g, 6.4, 0.42, 5.8, matCanopyNavy_, lx, 3.65, lz - 4.2, false);
    auto annexWin = make<Mesh>(planeGeometry(4.4, 1.35), matTerminalWindow_);
    annexWin->position.set(lx + 3.14, 2.15, lz - 4.2);
    annexWin->rotation.y = PI_R * 0.5;
    g.add(annexWin);
    // Open steel-framed secondary search bay canopy in front of annex.
    for (const double px : {lx - 3.0, lx + 3.0}) {
      for (const double pz : {lz + 0.5, lz + 6.5}) {
        addBox(g, 0.30, 4.4, 0.30, matSteelDark_, px, 2.2, pz);
      }
    }
    addBox(g, 6.8, 0.42, 7.8, matCanopyNavy_, lx, 4.55, lz + 3.4);
    addBox(g, 6.6, 0.08, 7.4, matCanopySoffit_, lx, 4.32, lz + 3.4, false);
    addBox(g, 1.4, 0.05, 5.4, matCanopyLight_, lx, 4.28, lz + 3.4, false);
  }
}

void BorderKppRenderer::buildWeighbridge(Group& g) {
  // Heavy Truck Weighbridge (LKW-Waage) embedded cleanly in Lane 3 approach (z = +13.5 .. +24.5 m).
  const double wx = KppLayout::LANE_X[3];
  const double wz = 19.0;
  auto deck = make<Mesh>(boxGeometry(3.65, 0.07, 11.2), matWeighDeck_);
  deck->position.set(wx, 0.055, wz);
  deck->receiveShadow = true;
  g.add(deck);

  // Guard kerbs & wheel guide rails flanking the scale deck.
  for (const double side : {-1.92, 1.92}) {
    addBox(g, 0.18, 0.16, 11.4, matChevron_, wx + side, 0.10, wz, false);
  }

  // Roadside illuminated digital LED axle-load display tower on the right edge of Lane 3.
  const double tx = wx + 3.45;
  const double tz = 15.8;
  addBox(g, 0.55, 0.40, 0.55, matConcreteDark_, tx, 0.20, tz);
  addCyl(g, 0.09, 0.11, 3.6, 10, matSteelDark_, tx, 2.0, tz);
  auto ledHead = make<Group>();
  ledHead->position.set(tx, 3.65, tz);
  ledHead->rotation.y = -0.20;
  addBox(*ledHead, 2.15, 1.15, 0.26, matHousingBlack_, 0.0, 0.0, 0.0);
  auto screen = make<Mesh>(planeGeometry(1.98, 0.98), matWeighLed_);
  screen->position.set(0.0, 0.0, 0.145);
  ledHead->add(screen);
  g.add(ledHead);
}

void BorderKppRenderer::buildFenceAndFloodlights(Group& g) {
  // 1. Perimeter chain-link security fence (h = 2.65 m) with angled barbed-wire Y-arms along both flanks.
  const double fenceH = 2.60;
  for (const double fx : {-25.2, 26.4}) {
    const double zStart = -28.0;
    const double zEnd = 40.0;
    const double totalLen = zEnd - zStart;
    const double zMid = (zStart + zEnd) * 0.5;

    // Semi-transparent diamond chain-link mesh run.
    auto meshRun = make<Mesh>(planeGeometry(totalLen, fenceH), matFenceMesh_);
    meshRun->position.set(fx, fenceH * 0.5, zMid);
    meshRun->rotation.y = PI_R * 0.5;
    g.add(meshRun);

    // Top & bottom tension rails.
    addBox(g, 0.06, 0.06, totalLen, matSteelGalv_, fx, fenceH, zMid, false);
    addBox(g, 0.08, 0.12, totalLen, matConcreteDark_, fx, 0.06, zMid, false);

    // Galvanized fence posts every 4.0 m + angled security Y-arms & barbed strands.
    for (double pz = zStart; pz <= zEnd + 0.1; pz += 4.0) {
      addCyl(g, 0.045, 0.055, fenceH + 0.85, 6, matSteelGalv_, fx, fenceH * 0.5 - 0.35, pz, false);
      for (const double ang : {-0.55, 0.55}) {
        auto arm = make<Mesh>(boxGeometry(0.04, 0.55, 0.04), matSteelGalv_);
        arm->position.set(fx + (ang > 0 ? 0.14 : -0.14), fenceH + 0.22, pz);
        arm->rotation.z = ang;
        g.add(arm);
      }
    }
    // 3 horizontal security tension wires along the top Y-arms.
    for (const double ox : {-0.24, 0.0, 0.24}) {
      addBox(g, 0.02, 0.02, totalLen, matSteelSilver_, fx + ox, fenceH + 0.42, zMid, false);
    }
  }

  // 2. Six tall apron floodlight masts (h = 14.5 m) casting warm-cool light across the border plaza.
  const std::array<std::pair<double, double>, 6> masts{{
      {-14.8, -16.0},
      {-14.8, 8.0},
      {-14.8, 28.0},
      {15.2, -16.0},
      {15.2, 13.0},
      {15.2, 28.0},
  }};
  for (const auto& [mx, mz] : masts) {
    const double mastH = 14.5;
    const double inward = (mx < 0.0) ? 1.0 : -1.0;
    addBox(g, 0.85, 1.5, 0.85, matConcreteDark_, mx, -0.45, mz);
    addCyl(g, 0.11, 0.24, mastH, 10, matSteelGalv_, mx, mastH * 0.5, mz);
    // Top luminaire crossbar headframe facing inward toward the lanes.
    addBox(g, 0.36, 0.20, 3.1, matSteelDark_, mx + inward * 0.35, mastH - 0.15, mz, false);
    for (const double oz : {-1.1, -0.36, 0.36, 1.1}) {
      auto head = addBox(g, 0.52, 0.26, 0.44, matHousingBlack_, mx + inward * 0.58, mastH - 0.18, mz + oz, false);
      head->rotation.z = inward * 0.42;
      auto lens = make<Mesh>(planeGeometry(0.42, 0.34), matFloodLens_);
      lens->position.set(mx + inward * 0.72, mastH - 0.32, mz + oz);
      lens->rotation.x = PI_R * 0.5;
      lens->rotation.y = inward * 0.45;
      g.add(lens);
    }
    // Subtle volumetric floodlight halo cone below the luminaire headframe.
    auto halo = make<Mesh>(coneGeometry(4.2, 9.5, 12, 1, true), matFloodHalo_);
    halo->position.set(mx + inward * 2.4, mastH - 5.2, mz);
    halo->rotation.z = inward * 0.26;
    g.add(halo);
  }
}

void BorderKppRenderer::buildBorderPatrolVehicle(Group& g, Site& site, const BorderCheckpoint& cp) {
  (void)cp;
  auto veh = make<Group>();
  // Parked neatly on the customs apron beside the Customs Control Terminal, overlooking the approach lanes.
  veh->position.set(13.85, 0.03, 9.0);
  veh->rotation.y = 0.42;  // Facing diagonally toward approaching lanes.

  // Prefer the real Blender Police/Border Patrol Passat B5 GP GLB when available locally.
  std::array<double, 6> box{0, 0, 0, 0, 0, 0};
  gltf::BuiltHierarchy glb = VehicleStream::get().instantiate("em_police_passat_3bg", ModelLod::Full, nullptr, nullptr, &box);
  double roofY = 1.48;
  if (glb.root) {
    glb.root->position.y = -box[1];
    roofY = std::max(1.42, box[4] - box[1] - 0.04);
    veh->add(glb.root);
  } else {
    // Crisp procedural silver-blue European ZOLL / Border Patrol estate fallback (always available in WASM).
    // Main lower body + side ZOLL / BORDER reflective livery panels.
    addBox(*veh, 1.82, 0.62, 4.68, matPatrolBody_, 0.0, 0.62, 0.0);
    auto sideL = make<Mesh>(planeGeometry(3.7, 0.42), matPatrolStripe_);
    sideL->position.set(-0.92, 0.66, 0.0);
    sideL->rotation.y = -PI_R * 0.5;
    veh->add(sideL);
    auto sideR = make<Mesh>(planeGeometry(3.7, 0.42), matPatrolStripe_);
    sideR->position.set(0.92, 0.66, 0.0);
    sideR->rotation.y = PI_R * 0.5;
    veh->add(sideR);
    // Glazed estate cabin & roof.
    addBox(*veh, 1.56, 0.54, 2.55, matPatrolGlass_, 0.0, 1.18, 0.35);
    addBox(*veh, 1.52, 0.08, 2.30, matPatrolBody_, 0.0, 1.46, 0.38);
    // Headlights & taillights.
    addBox(*veh, 0.36, 0.16, 0.06, matFloodLens_, -0.64, 0.68, -2.35, false);
    addBox(*veh, 0.36, 0.16, 0.06, matFloodLens_, 0.64, 0.68, -2.35, false);
    addBox(*veh, 0.34, 0.16, 0.06, matLampRedOn_, -0.66, 0.68, 2.35, false);
    addBox(*veh, 0.34, 0.16, 0.06, matLampRedOn_, 0.66, 0.68, 2.35, false);
    // 4 rubber tyres with metallic alloy rims.
    for (const double wx : {-0.84, 0.84}) {
      for (const double wz : {-1.42, 1.38}) {
        auto tyre = make<Mesh>(cylinderGeometry(0.32, 0.32, 0.22, 14), matTyreBlack_);
        tyre->rotation.z = PI_R * 0.5;
        tyre->position.set(wx, 0.32, wz);
        tyre->castShadow = true;
        veh->add(tyre);
        auto rim = make<Mesh>(cylinderGeometry(0.20, 0.20, 0.23, 12), matSteelSilver_);
        rim->rotation.z = PI_R * 0.5;
        rim->position.set(wx, 0.32, wz);
        veh->add(rim);
      }
    }
    roofY = 1.52;
  }

  // Animated dual-module European blue LED roof lightbar.
  addBox(*veh, 1.18, 0.09, 0.24, matHousingBlack_, 0.0, roofY + 0.04, 0.12, false);
  auto blueL = make<Mesh>(boxGeometry(0.38, 0.11, 0.22), matBlueOn_);
  blueL->position.set(-0.36, roofY + 0.06, 0.12);
  veh->add(blueL);
  auto blueR = make<Mesh>(boxGeometry(0.38, 0.11, 0.22), matBlueOff_);
  blueR->position.set(0.36, roofY + 0.06, 0.12);
  veh->add(blueR);
  site.patrolBlueL = blueL;
  site.patrolBlueR = blueR;

  g.add(veh);
}

BorderKppRenderer::Site BorderKppRenderer::buildSite(const BorderCheckpoint& cp, double groundHeight) {
  ensureSharedMaterials();

  Site site;
  site.id = cp.id;
  site.anchorSig = cp.fromCountry + "|" + cp.toCountry + "|" + cp.name;
  site.anchorX = cp.x;
  site.anchorZ = cp.z;
  site.anchorYaw = cp.yaw;
  site.root = make<Group>();
  site.root->name = "kpp:" + cp.id;
  site.root->position.set(cp.x, groundHeight, cp.z);
  site.root->rotation.y = cp.yaw;

  Group& g = *site.root;

  // 1. Grounded concrete/weathered-asphalt customs plaza apron + acoustic rumble strips & markings.
  {
    // Solid 1.35 m deep foundation skirt beneath the plaza so outer edges never float on highway embankments.
    addBox(g, 52.0, 1.35, 72.0, matConcreteDark_, 0.5, -0.665, 6.0, false);

    auto apron = make<Mesh>(planeGeometry(51.4, 71.2), matAsphaltApron_);
    apron->rotation.x = -PI_R * 0.5;
    apron->position.set(0.5, 0.025, 6.0);
    apron->receiveShadow = true;
    g.add(apron);

    // Painted STOP bars, yellow booth alignment strips, and dashed lane guides.
    for (int i = 0; i < KppLayout::LANE_COUNT; i++) {
      const double lx = KppLayout::LANE_X[static_cast<size_t>(i)];
      const double lw = KppLayout::LANE_WIDTH[static_cast<size_t>(i)];

      auto stopBar = make<Mesh>(planeGeometry(lw - 0.35, 0.48), matPaintWhite_);
      stopBar->rotation.x = -PI_R * 0.5;
      stopBar->position.set(lx, 0.036, KppLayout::STOP_LINE_Z);
      g.add(stopBar);

      auto boothStrip = make<Mesh>(planeGeometry(0.18, 4.2), matPaintYellow_);
      boothStrip->rotation.x = -PI_R * 0.5;
      boothStrip->position.set(lx - lw * 0.5 + 0.14, 0.036, 0.0);
      g.add(boothStrip);

      // Dashed guide lines approaching & exiting each lane.
      for (double z = 9.0; z <= 37.0; z += 4.2) {
        auto dash = make<Mesh>(planeGeometry(0.18, 2.0), matPaintWhite_);
        dash->rotation.x = -PI_R * 0.5;
        dash->position.set(lx, 0.036, z);
        g.add(dash);
      }
      for (double z = -10.0; z >= -26.0; z -= 4.2) {
        auto dash = make<Mesh>(planeGeometry(0.18, 2.0), matPaintWhite_);
        dash->rotation.x = -PI_R * 0.5;
        dash->position.set(lx, 0.036, z);
        g.add(dash);
      }
    }

    // Transverse yellow-red acoustic speed-reduction rumble strips across the approach funnel.
    for (const double rz : {38.0, 32.0, 26.0, 14.0}) {
      for (int k = 0; k < 3; k++) {
        auto strip = make<Mesh>(planeGeometry(21.6, 0.28), (k == 1) ? matRumbleRed_ : matPaintYellow_);
        strip->rotation.x = -PI_R * 0.5;
        strip->position.set(0.15, 0.038, rz + k * 0.52);
        g.add(strip);
      }
    }

    // Approach lane-funnel concrete Jersey dividers & reflective red-white bollards between lanes.
    for (int ii = 1; ii <= 3; ii++) {
      const double ix = KppLayout::ISLAND_X[static_cast<size_t>(ii)];
      for (double jz = 11.2; jz <= 22.0; jz += 3.6) {
        addBox(g, 0.48, 0.26, 2.8, matConcrete_, ix, 0.13, jz);
        addBox(g, 0.22, 0.52, 2.8, matConcrete_, ix, 0.52, jz);
        addBox(g, 0.24, 0.08, 0.42, matChevron_, ix, 0.80, jz, false);
      }
      for (double bz = 25.0; bz <= 31.0; bz += 3.0) {
        addCyl(g, 0.07, 0.08, 0.82, 8, matChevron_, ix, 0.41, bz, false);
      }
    }
  }

  // 2. Five raised concrete islands with yellow-black crash cushions, bollards, booths, and canopy columns.
  const double islandH = 0.24;
  for (int ii = 0; ii < 5; ii++) {
    const double ix = KppLayout::ISLAND_X[static_cast<size_t>(ii)];
    addBox(g, KppLayout::ISLAND_WIDTH, islandH, KppLayout::ISLAND_LENGTH, matConcrete_, ix, islandH * 0.5, 0.0);
    addBox(g, KppLayout::ISLAND_WIDTH + 0.06, 0.05, KppLayout::ISLAND_LENGTH + 0.06, matConcreteDark_, ix, islandH + 0.02, 0.0, false);

    for (const double dir : {1.0, -1.0}) {
      const double nz = dir * (KppLayout::ISLAND_LENGTH * 0.5 + 0.65);
      addBox(g, 1.12, 0.88, 1.25, matChevron_, ix, islandH + 0.44, nz);
      addBox(g, 1.18, 0.08, 1.32, matSteelDark_, ix, islandH + 0.90, nz, false);
      const double bz = dir * (KppLayout::ISLAND_LENGTH * 0.5 + 1.55);
      addCyl(g, 0.085, 0.095, 0.92, 10, matChevron_, ix - 0.34, 0.46, bz);
      addCyl(g, 0.085, 0.095, 0.92, 10, matChevron_, ix + 0.34, 0.46, bz);
    }

    for (const double cz : {5.4, -5.6}) {
      addBox(g, 0.58, 0.65, 0.58, matConcreteDark_, ix, islandH + 0.325, cz);
      addBox(g, 0.46, 0.48, 0.46, matChevron_, ix, islandH + 0.89, cz);
      addBox(g, 0.38, 4.78, 0.38, matSteelDark_, ix, islandH + 3.52, cz);
      addBox(g, 0.68, 0.16, 0.68, matSteelSilver_, ix, 5.76, cz, false);
    }

    if (ii < KppLayout::LANE_COUNT) {
      const double by = islandH;
      addBox(g, 1.32, 0.96, 3.20, matBoothWall_, ix, by + 0.48, 0.0);
      addBox(g, 1.35, 0.20, 3.24, matBoothTrim_, ix, by + 0.88, 0.0, false);

      for (const double sx : {-0.62, 0.62}) {
        for (const double sz : {-1.56, 1.56}) {
          addBox(g, 0.08, 1.62, 0.08, matSteelDark_, ix + sx, by + 1.77, sz);
        }
      }
      addBox(g, 0.06, 1.62, 0.06, matSteelDark_, ix + 0.62, by + 1.77, -0.45, false);
      addBox(g, 0.06, 1.62, 0.06, matSteelDark_, ix + 0.62, by + 1.77, 0.45, false);
      addBox(g, 0.24, 0.06, 0.96, matSteelSilver_, ix + 0.72, by + 1.18, 0.0, false);

      addBox(g, 1.24, 1.52, 3.08, matBoothGlass_, ix, by + 1.74, 0.0, false);

      addBox(g, 0.56, 0.06, 2.40, matDeskWood_, ix + 0.28, by + 1.05, 0.0, false);
      auto mon1 = addBox(g, 0.06, 0.26, 0.42, matHousingBlack_, ix + 0.42, by + 1.32, -0.58, false);
      mon1->rotation.y = 0.25;
      auto monScreen = make<Mesh>(planeGeometry(0.38, 0.22), matMonitorGlow_);
      monScreen->position.set(ix + 0.38, by + 1.32, -0.58);
      monScreen->rotation.y = -PI_R * 0.5 + 0.25;
      g.add(monScreen);

      auto mon2 = addBox(g, 0.06, 0.26, 0.42, matHousingBlack_, ix + 0.42, by + 1.32, 0.62, false);
      mon2->rotation.y = -0.22;
      auto monScreen2 = make<Mesh>(planeGeometry(0.38, 0.22), matMonitorGlow_);
      monScreen2->position.set(ix + 0.38, by + 1.32, 0.62);
      monScreen2->rotation.y = -PI_R * 0.5 - 0.22;
      g.add(monScreen2);

      auto passReader = make<Mesh>(planeGeometry(0.36, 0.20), matMonitorGlow_);
      passReader->position.set(ix + 0.52, by + 1.22, 0.0);
      passReader->rotation.y = PI_R * 0.5;
      g.add(passReader);

      addBox(g, 0.72, 0.04, 1.85, matCanopyLight_, ix, by + 2.52, 0.0, false);

      addBox(g, 0.32, 0.52, 0.44, matOfficerNavy_, ix - 0.14, by + 1.28, 0.02, false);
      addBox(g, 0.34, 0.06, 0.46, matOfficerHiVis_, ix - 0.14, by + 1.54, 0.02, false);
      auto head = make<Mesh>(sphereGeometry(0.115, 10, 8), matOfficerSkin_);
      head->position.set(ix - 0.10, by + 1.69, 0.02);
      g.add(head);
      addCyl(g, 0.135, 0.115, 0.075, 10, matOfficerNavy_, ix - 0.10, by + 1.78, 0.02, false);

      addBox(g, 1.58, 0.24, 3.60, matBoothWall_, ix, by + 2.70, 0.0);
      addBox(g, 1.62, 0.08, 3.66, matBoothTrim_, ix, by + 2.84, 0.0, false);
      addCyl(g, 0.11, 0.13, 0.08, 12, matSteelSilver_, ix, by + 2.92, 0.85, false);
      auto beacon = make<Mesh>(cylinderGeometry(0.085, 0.105, 0.20, 12), matBeaconOff_);
      beacon->position.set(ix, by + 3.06, 0.85);
      g.add(beacon);
      site.lanes[static_cast<size_t>(ii)].roofBeacon = beacon;
    } else {
      const double by = islandH;
      addBox(g, 1.38, 2.76, 4.40, matBoothWall_, ix, by + 1.38, 0.0);
      addBox(g, 1.42, 0.32, 4.46, matBoothTrim_, ix, by + 2.66, 0.0, false);
      addBox(g, 1.44, 0.90, 2.40, matBoothGlass_, ix, by + 1.75, 0.0, false);
    }
  }

  // 3. Sweeping Steel & Concrete Border Canopy spanning all 4 lanes (y = 5.85 .. 7.45 m).
  {
    const double canopyW = 25.4;
    const double canopyD = 16.4;
    const double canopyCx = 0.15;
    addBox(g, canopyW, 0.18, canopyD, matCanopySoffit_, canopyCx, 5.92, 0.0);
    addBox(g, canopyW + 0.16, 1.36, canopyD + 0.16, matCanopyNavy_, canopyCx, 6.68, 0.0);
    addBox(g, canopyW + 0.42, 0.14, canopyD + 0.42, matSteelSilver_, canopyCx, 7.42, 0.0);
    addBox(g, canopyW + 0.30, 0.10, canopyD + 0.30, matSteelSilver_, canopyCx, 5.84, 0.0, false);

    for (const double gz : {-5.6, 0.0, 5.4}) {
      addBox(g, canopyW - 0.8, 0.24, 0.30, matSteelDark_, canopyCx, 5.74, gz, false);
    }

    for (int i = 0; i < KppLayout::LANE_COUNT; i++) {
      const double lx = KppLayout::LANE_X[static_cast<size_t>(i)];
      for (const double lz : {-3.4, 2.6}) {
        addBox(g, 1.25, 0.06, 3.6, matCanopyLight_, lx, 5.80, lz, false);
      }
    }

    auto approachSign = make<Mesh>(planeGeometry(24.0, 1.24), makeCanopyBannerMat(cp, false));
    approachSign->position.set(canopyCx, 6.68, canopyD * 0.5 + 0.10);
    g.add(approachSign);

    auto exitSign = make<Mesh>(planeGeometry(24.0, 1.24), makeCanopyBannerMat(cp, true));
    exitSign->position.set(canopyCx, 6.68, -(canopyD * 0.5 + 0.10));
    exitSign->rotation.y = PI_R;
    g.add(exitSign);
  }

  // 4. Per-lane overhead role boards, dynamic Green/Red LED matrixes, booth signals & pivoting Schlagbaum barriers.
  for (int i = 0; i < KppLayout::LANE_COUNT; i++) {
    const double lx = KppLayout::LANE_X[static_cast<size_t>(i)];
    const double lw = KppLayout::LANE_WIDTH[static_cast<size_t>(i)];
    const double leftIslandX = KppLayout::ISLAND_X[static_cast<size_t>(i)];
    const double rightIslandX = KppLayout::ISLAND_X[static_cast<size_t>(i + 1)];
    LaneVisual& lv = site.lanes[static_cast<size_t>(i)];

    const double roleW = std::min(lw - 0.12, 3.55);
    addBox(g, roleW + 0.12, 0.78, 0.12, matHousingBlack_, lx, 5.44, 8.20, false);
    auto roleFace = make<Mesh>(planeGeometry(roleW, 0.70), matLaneRole_[static_cast<size_t>(i)]);
    roleFace->position.set(lx, 5.44, 8.28);
    g.add(roleFace);

    addBox(g, 0.90, 0.86, 0.24, matHousingBlack_, lx, 4.62, 8.22, false);
    addBox(g, 0.90, 0.05, 0.34, matHousingBlack_, lx, 5.04, 8.38, false);
    addBox(g, 0.05, 0.55, 0.30, matHousingBlack_, lx - 0.43, 4.78, 8.36, false);
    addBox(g, 0.05, 0.55, 0.30, matHousingBlack_, lx + 0.43, 4.78, 8.36, false);

    auto matrixFace = make<Mesh>(planeGeometry(0.78, 0.76), matMatrixGreen_);
    matrixFace->position.set(lx, 4.62, 8.35);
    g.add(matrixFace);
    lv.matrixFace = matrixFace;
    lv.showingGreen = true;

    const double sigX = leftIslandX + 0.54;
    const double sigZ = KppLayout::BARRIER_Z + 0.65;
    addCyl(g, 0.045, 0.05, 2.35, 8, matSteelDark_, sigX, islandH + 1.175, sigZ);
    addBox(g, 0.34, 0.72, 0.20, matHousingBlack_, sigX, islandH + 2.24, sigZ, false);
    auto rLamp = make<Mesh>(circleGeometry(0.11, 14), matLampRedOn_);
    rLamp->position.set(sigX, islandH + 2.41, sigZ + 0.11);
    g.add(rLamp);
    auto gLamp = make<Mesh>(circleGeometry(0.11, 14), matLampGreenOff_);
    gLamp->position.set(sigX, islandH + 2.07, sigZ + 0.11);
    g.add(gLamp);
    lv.boothLampRed = rLamp;
    lv.boothLampGreen = gLamp;

    const double driveX = leftIslandX + 0.50;
    const double bz = KppLayout::BARRIER_Z;
    addBox(g, 0.42, 1.12, 0.42, matDriveYellow_, driveX, islandH + 0.56, bz);
    addBox(g, 0.46, 0.08, 0.46, matSteelDark_, driveX, islandH + 1.14, bz, false);

    const double catchX = rightIslandX - 0.54;
    addCyl(g, 0.04, 0.05, 0.94, 8, matSteelSilver_, catchX, islandH + 0.47, bz);
    addBox(g, 0.14, 0.06, 0.18, matDriveYellow_, catchX, islandH + 0.94, bz, false);

    const double pivotX = driveX + 0.16;
    const double pivotY = islandH + 0.98;
    const double boomLen = std::max(2.6, (catchX - pivotX) + 0.08);
    auto pivot = make<Object3D>();
    pivot->position.set(pivotX, pivotY, bz);
    g.add(pivot);

    auto cw = make<Mesh>(boxGeometry(0.68, 0.16, 0.12), matSteelDark_);
    cw->position.set(-0.34, 0.0, 0.0);
    cw->castShadow = true;
    pivot->add(cw);

    GeometryPtr boomGeo = boxGeometry(boomLen, 0.11, 0.075);
    boomGeo->translate(boomLen * 0.5, 0.0, 0.0);
    if (AttrPtr uv = boomGeo->getAttribute("uv")) {
      for (size_t ui = 0; ui < uv->count(); ui++) {
        uv->setX(ui, uv->getX(ui) * (boomLen / 0.85));
      }
    }
    auto boomMesh = make<Mesh>(boomGeo, matBoomStripe_);
    boomMesh->castShadow = true;
    pivot->add(boomMesh);

    const double skirtH = 0.52;
    const int slats = std::max(5, static_cast<int>(std::floor(boomLen / 0.55)));
    for (int s = 1; s < slats; s++) {
      const double sx = (static_cast<double>(s) / static_cast<double>(slats)) * (boomLen - 0.25);
      auto slat = make<Mesh>(boxGeometry(0.032, skirtH, 0.024), matBoomSkirt_);
      slat->position.set(sx, -skirtH * 0.5 - 0.04, 0.0);
      pivot->add(slat);
    }
    auto skirtRail = make<Mesh>(boxGeometry(boomLen - 0.55, 0.035, 0.026), matBoomSkirt_);
    skirtRail->position.set((boomLen - 0.25) * 0.5, -skirtH - 0.04, 0.0);
    pivot->add(skirtRail);

    for (const double frac : {0.28, 0.56, 0.84}) {
      auto bl = make<Mesh>(sphereGeometry(0.055, 8, 6), matLampRedOn_);
      bl->position.set(boomLen * frac, 0.085, 0.0);
      pivot->add(bl);
      lv.boomLamps.push_back(bl);
    }

    lv.barrierPivot = pivot;
  }

  // 5. Outer concrete Jersey barriers framing the approach and exit plaza.
  for (const double sideX : {-12.55, 12.85}) {
    for (double segZ = -26.0; segZ <= 36.0; segZ += 4.2) {
      // Leave clean entrance opening on right side for the Customs Control Terminal & patrol apron.
      if (sideX > 0.0 && segZ > -2.0 && segZ < 11.5) continue;
      if (sideX < 0.0 && segZ > -1.0 && segZ < 10.5) continue;
      addBox(g, 0.62, 0.34, 4.0, matConcrete_, sideX, 0.17, segZ);
      addBox(g, 0.32, 0.64, 4.0, matConcrete_, sideX, 0.66, segZ);
      addBox(g, 0.36, 0.08, 0.45, matChevron_, sideX, 0.98, segZ, false);
    }
  }

  // 6. Approach speed-funnel signs (40 km/h on outer pillars at z = +24 m and 20 km/h at z = +12 m).
  {
    const MaterialPtr mat40 = lambert({.map = makeSpeedRingSignTex(40), .transparent = true, .alphaTest = 0.4});
    const MaterialPtr mat20 = lambert({.map = makeSpeedRingSignTex(20), .transparent = true, .alphaTest = 0.4});
    for (const double sx : {-11.7, 12.0}) {
      addCyl(g, 0.045, 0.05, 3.1, 8, matSteelSilver_, sx, 1.55, 24.0);
      auto d40 = make<Mesh>(planeGeometry(0.92, 0.92), mat40);
      d40->position.set(sx, 2.75, 24.06);
      g.add(d40);

      addCyl(g, 0.045, 0.05, 3.0, 8, matSteelSilver_, sx, 1.50, 12.0);
      auto d20 = make<Mesh>(planeGeometry(0.84, 0.84), mat20);
      d20->position.set(sx, 2.65, 12.06);
      g.add(d20);
    }
  }

  // 7. National Country-Info Welcome Board (live speed limits from countryRulesFor(cp.toCountry)).
  {
    auto boardGrp = make<Group>();
    boardGrp->position.set(14.2, 0.0, 21.5);
    boardGrp->rotation.y = -0.24;
    addCyl(*boardGrp, 0.065, 0.075, 4.65, 10, matSteelSilver_, -0.72, 2.325, -0.06);
    addCyl(*boardGrp, 0.065, 0.075, 4.65, 10, matSteelSilver_, 0.72, 2.325, -0.06);
    auto backPanel = make<Mesh>(boxGeometry(2.36, 3.08, 0.10), matSteelSilver_);
    backPanel->position.set(0.0, 3.15, 0.0);
    backPanel->castShadow = true;
    boardGrp->add(backPanel);
    auto frontFace = make<Mesh>(planeGeometry(2.30, 3.02), makeWelcomeBoardMat(cp));
    frontFace->position.set(0.0, 3.15, 0.06);
    boardGrp->add(frontFace);
    g.add(boardGrp);
  }

  // 8. Animated National Flagpoles (fromCountry, toCountry, and EU flag).
  const auto addFlagpole = [&](double fx, double fz, const std::string& iso, double phase) {
    const double poleH = 10.2;
    addBox(g, 0.54, 0.45, 0.54, matConcreteDark_, fx, 0.20, fz);
    addCyl(g, 0.045, 0.095, poleH, 10, matSteelSilver_, fx, poleH * 0.5, fz);
    auto finial = make<Mesh>(sphereGeometry(0.11, 10, 8), matGoldFinial_);
    finial->position.set(fx, poleH + 0.08, fz);
    g.add(finial);

    const double fw = 2.55;
    const double fh = 1.58;
    GeometryPtr fgeo = planeGeometry(fw, fh, 10, 4);
    fgeo->translate(fw * 0.5 + 0.06, 0.0, 0.0);
    AttrPtr pos = fgeo->position();
    pos->setDynamic();

    WavingFlag wf;
    wf.geo = fgeo;
    wf.phase = phase;
    wf.width = fw;
    wf.basePos = pos->f32;
    site.flags.push_back(std::move(wf));

    auto fmesh = make<Mesh>(fgeo, flagMaterialFor(iso));
    fmesh->position.set(fx, poleH - fh * 0.5 - 0.18, fz);
    fmesh->rotation.y = 0.25;
    fmesh->castShadow = true;
    g.add(fmesh);
  };

  addFlagpole(-13.8, 16.5, cp.fromCountry, 0.0);
  if (isEuMember(cp.fromCountry) || isEuMember(cp.toCountry)) {
    addFlagpole(-13.8, 11.5, "EU", 1.7);
  }
  addFlagpole(14.3, 15.2, cp.toCountry, 3.1);

  // 9. Rich border-crossing infrastructure: gantries, terminal, weighbridge, fence, floodlights & patrol car!
  buildApproachAndExitGantries(g, site, cp);
  buildCustomsTerminalAndAnnex(g, cp);
  buildWeighbridge(g);
  buildFenceAndFloodlights(g);
  buildBorderPatrolVehicle(g, site, cp);

  group->add(site.root);
  return site;
}

void BorderKppRenderer::animateSite(Site& site, const BorderCheckpoint& cp, double time) {
  for (int i = 0; i < KppLayout::LANE_COUNT; i++) {
    const KppLane& lane = cp.lanes[static_cast<size_t>(i)];
    LaneVisual& lv = site.lanes[static_cast<size_t>(i)];

    if (lv.barrierPivot) {
      lv.barrierPivot->rotation.z = lane.barrierAngle * DEG2RAD_R;
    }

    const bool alarmActive = lane.alarmTimer > 0.0;
    const bool showGreen = (lane.status != KppLaneStatus::Closed) && !alarmActive;
    if (lv.matrixFace) {
      lv.matrixFace->material = showGreen ? matMatrixGreen_ : matMatrixRed_;
      lv.showingGreen = showGreen;
    }

    const bool barrierOpen = (lane.status == KppLaneStatus::OpenPass) ||
                             (lane.barrierCleared && lane.barrierAngle >= 30.0);
    if (lv.boothLampRed) lv.boothLampRed->material = barrierOpen ? matLampRedOff_ : matLampRedOn_;
    if (lv.boothLampGreen) lv.boothLampGreen->material = barrierOpen ? matLampGreenOn_ : matLampGreenOff_;

    const bool boomLit = (lane.barrierAngle < KppLayout::BARRIER_BREACH_DEG) &&
                         (alarmActive ? (std::fmod(time * 5.0, 1.0) < 0.55) : true);
    for (const auto& bl : lv.boomLamps) {
      if (bl) bl->material = boomLit ? matLampRedOn_ : matLampRedOff_;
    }

    if (lv.roofBeacon) {
      if (alarmActive) {
        const bool flash = std::fmod(time * 6.0, 1.0) < 0.55;
        lv.roofBeacon->material = flash ? matBeaconRed_ : matBeaconOff_;
      } else if (lane.inspectElapsed > 0.0 && !lane.barrierCleared) {
        const bool pulse = std::fmod(time * 2.4, 1.0) < 0.55;
        lv.roofBeacon->material = pulse ? matBeaconAmber_ : matBeaconOff_;
      } else {
        lv.roofBeacon->material = matBeaconOff_;
      }
    }
  }

  // Flashing amber warning beacons on approach highway gantry.
  const bool gantryBlink = std::fmod(time * 1.8, 1.0) < 0.55;
  for (const auto& gb : site.gantryBeacons) {
    if (gb) gb->material = gantryBlink ? matBeaconAmber_ : matBeaconOff_;
  }

  // Alternating blue LED roof beacons on parked Border Patrol / Zoll vehicle.
  const bool patrolPhase = std::fmod(time * 3.4, 1.0) < 0.50;
  if (site.patrolBlueL) site.patrolBlueL->material = patrolPhase ? matBlueOn_ : matBlueOff_;
  if (site.patrolBlueR) site.patrolBlueR->material = patrolPhase ? matBlueOff_ : matBlueOn_;

  // Smooth wind-wave deformation on all national flagpoles.
  for (WavingFlag& wf : site.flags) {
    if (!wf.geo) continue;
    AttrPtr pos = wf.geo->position();
    if (!pos || pos->f32.size() != wf.basePos.size()) continue;
    const size_t n = pos->count();
    for (size_t vi = 0; vi < n; vi++) {
      const double bx = static_cast<double>(wf.basePos[vi * 3 + 0]);
      const double by = static_cast<double>(wf.basePos[vi * 3 + 1]);
      const double u = std::clamp((bx - 0.06) / std::max(0.1, wf.width), 0.0, 1.0);
      const double wave = std::sin(u * 5.2 - time * 4.8 + wf.phase) * 0.17 * u +
                          std::sin(u * 9.5 - time * 7.2 + wf.phase * 1.4 + by * 1.2) * 0.045 * u;
      pos->f32[vi * 3 + 0] = static_cast<float>(bx - 0.04 * u * u);
      pos->f32[vi * 3 + 1] = static_cast<float>(by + 0.03 * std::sin(u * 4.0 - time * 3.8 + wf.phase) * u);
      pos->f32[vi * 3 + 2] = static_cast<float>(wave);
    }
    pos->needsUpdate();
  }
}

void BorderKppRenderer::dropSite(Site& site) {
  if (site.root) group->remove(site.root);
  site = Site{};
}

void BorderKppRenderer::update(const BorderKppSystem& sys, double camX, double camZ, double time,
                               const std::function<double(double, double)>& groundY) {
  std::set<std::string> keep;
  for (const BorderCheckpoint& cp : sys.checkpoints()) {
    const double dist = std::hypot(cp.x - camX, cp.z - camZ);
    const bool alreadyBuilt = sites_.count(cp.id) > 0;
    const double threshold = alreadyBuilt ? DROP_RADIUS_M : KppLayout::STREAM_RADIUS_M;
    if (dist > threshold) continue;

    keep.insert(cp.id);
    auto it = sites_.find(cp.id);
    const std::string sig = cp.fromCountry + "|" + cp.toCountry + "|" + cp.name;
    const bool moved = (it != sites_.end()) &&
                       (it->second.anchorSig != sig ||
                        std::hypot(it->second.anchorX - cp.x, it->second.anchorZ - cp.z) > 0.5 ||
                        std::abs(it->second.anchorYaw - cp.yaw) > 1e-3);
    if (it == sites_.end() || moved) {
      if (it != sites_.end()) dropSite(it->second);
      double gy = cp.y;
      if (groundY) {
        const double sampled = groundY(cp.x, cp.z);
        if (std::isfinite(sampled)) gy = sampled;
      }
      it = sites_.insert_or_assign(cp.id, buildSite(cp, gy)).first;
    }
    animateSite(it->second, cp, time);
  }

  for (auto it = sites_.begin(); it != sites_.end();) {
    if (keep.count(it->first)) {
      ++it;
      continue;
    }
    dropSite(it->second);
    it = sites_.erase(it);
  }
}

double BorderKppRenderer::barrierPivotRad(const std::string& id, int laneIndex) const {
  auto it = sites_.find(id);
  if (it == sites_.end() || laneIndex < 0 || laneIndex >= KppLayout::LANE_COUNT) return 0.0;
  const auto& piv = it->second.lanes[static_cast<size_t>(laneIndex)].barrierPivot;
  return piv ? static_cast<double>(piv->rotation.z) : 0.0;
}

bool BorderKppRenderer::laneMatrixGreen(const std::string& id, int laneIndex) const {
  auto it = sites_.find(id);
  if (it == sites_.end() || laneIndex < 0 || laneIndex >= KppLayout::LANE_COUNT) return false;
  return it->second.lanes[static_cast<size_t>(laneIndex)].showingGreen;
}

void BorderKppRenderer::clear() {
  for (auto& [id, site] : sites_) {
    if (site.root) group->remove(site.root);
  }
  sites_.clear();
}

}  // namespace fs
