// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/signart.ts @ v1.7.7
#include "render/signart.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string_view>
#include <unordered_map>

#include "core/js.h"
#include "engine/math/mathutils.h"

namespace fs {

namespace {

const char* const FONT =
    "\"DIN 1451 Std\", \"DIN Alternate\", \"Bahnschrift\", \"Roboto Condensed\", \"Arial Narrow\", \"Liberation Sans Narrow\", \"Helvetica Neue\", Arial, sans-serif";

const char* const RED = "#c1121c";
const char* const BLUE = "#1b5fa8";
const char* const YELLOW = "#f6d417";
const char* const BLACK = "#111";
const char* const WHITE = "#fff";

using G = const Ctx2D&;

// ------------------------------------------------------------------ the regular expressions of the original, by hand

/** /^\d+$/ */
bool isDigits(std::string_view s) {
  if (s.empty()) return false;
  for (const char c : s)
    if (c < '0' || c > '9') return false;
  return true;
}

/** `prefix`, then digits to the end: /^605-\d+$/ is numbered(s, "605-") */
bool numbered(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix && isDigits(s.substr(prefix.size())); }

/** [ … ].includes(s) */
bool oneOf(std::string_view s, std::initializer_list<std::string_view> list) { return std::find(list.begin(), list.end(), s) != list.end(); }

/** s.length: the text's length as JavaScript counts it (UTF-16 code units) */
size_t jsLength(std::string_view s) {
  size_t n = 0;
  for (const char c : s) {
    const unsigned char b = static_cast<unsigned char>(c);
    if ((b & 0xc0) != 0x80) n += b >= 0xf0 ? 2 : 1;
  }
  return n;
}

/** `v || fallback` */
std::string orElse(const std::string& v, const char* fallback) { return v.empty() ? std::string(fallback) : v; }

// ------------------------------------------------------------------ pictograms (in a box of 100 × 100, centred)

/** A pictogram, drawn in the current colour into the box (0, 0) … (100, 100). */
using Glyph = void (*)(G g);

void wheel(G g, double x, double y, double r) {
  g.beginPath();
  g.arc(x, y, r, 0, PI * 2);
  g.fill();
}

void poly(G g, std::initializer_list<double> pts) {
  const double* p = pts.begin();
  g.beginPath();
  for (size_t i = 0; i < pts.size(); i += 2) {
    if (i == 0) g.moveTo(p[i], p[i + 1]);
    else g.lineTo(p[i], p[i + 1]);
  }
  g.closePath();
  g.fill();
}

void line(G g, double width, std::initializer_list<double> pts) {
  const double* p = pts.begin();
  g.lineWidth(width);
  g.lineCap("round");
  g.lineJoin("round");
  g.beginPath();
  for (size_t i = 0; i < pts.size(); i += 2) {
    if (i == 0) g.moveTo(p[i], p[i + 1]);
    else g.lineTo(p[i], p[i + 1]);
  }
  g.stroke();
}

void car(G g) {
  poly(g, {8, 62, 10, 50, 26, 46, 36, 32, 66, 32, 78, 46, 92, 50, 94, 62});
  wheel(g, 27, 63, 9);
  wheel(g, 75, 63, 9);
}

void truck(G g) {
  // the box, the cab in front (right), the wheels
  g.fillRect(4, 24, 62, 38);
  poly(g, {69, 62, 69, 32, 86, 32, 96, 46, 96, 62});
  wheel(g, 20, 66, 8);
  wheel(g, 38, 66, 8);
  wheel(g, 82, 66, 8);
}

void bus(G g) {
  poly(g, {4, 64, 4, 28, 90, 28, 96, 40, 96, 64});
  g.save();
  g.globalCompositeOperation("destination-out");
  for (int x = 10; x < 82; x += 15) g.fillRect(x, 33, 11, 11);
  g.restore();
  wheel(g, 22, 66, 8);
  wheel(g, 78, 66, 8);
}

void bike(G g) {
  g.lineWidth(5);
  for (const double x : {24.0, 76.0}) {
    g.beginPath();
    g.arc(x, 62, 17, 0, PI * 2);
    g.stroke();
  }
  line(g, 5, {24, 62, 40, 36, 66, 36, 76, 62});
  line(g, 5, {40, 36, 50, 62, 66, 36});
  line(g, 5, {36, 30, 46, 30});
  line(g, 5, {66, 36, 62, 26, 70, 24});
}

void motorbike(G g) {
  wheel(g, 22, 64, 14);
  wheel(g, 80, 64, 14);
  poly(g, {22, 58, 36, 40, 62, 40, 72, 30, 80, 32, 82, 64, 60, 60, 44, 64});
  // the rider
  poly(g, {40, 40, 48, 18, 58, 18, 62, 40});
  wheel(g, 56, 12, 7);
}

void moped(G g) {
  bike(g);
  g.fillRect(40, 50, 18, 12);
}

void person(G g) {
  wheel(g, 52, 12, 9);
  line(g, 9, {51, 24, 47, 56});
  line(g, 7, {47, 56, 36, 92});
  line(g, 7, {47, 56, 62, 92});
  line(g, 6, {50, 28, 36, 50});
  line(g, 6, {50, 28, 64, 46});
}

void children(G g) {
  g.save();
  g.translate(-14, 0);
  person(g);
  g.restore();
  g.save();
  g.translate(48, 22);
  g.scale(0.72, 0.78);
  person(g);
  g.restore();
}

void cow(G g) {
  poly(g, {16, 34, 72, 34, 80, 26, 94, 30, 92, 42, 82, 44, 78, 58, 18, 58, 12, 44});
  for (const double x : {20.0, 30.0, 62.0, 72.0}) g.fillRect(x, 56, 6, 26);
  line(g, 4, {14, 38, 6, 60});
}

void deer(G g) {
  poly(g, {14, 52, 30, 34, 58, 30, 70, 20, 74, 8, 80, 20, 90, 22, 84, 32, 70, 40, 62, 50, 40, 52});
  line(g, 5, {74, 8, 70, 0, 66, 6});
  line(g, 5, {74, 8, 82, 0, 86, 6});
  line(g, 6, {22, 50, 8, 70});
  line(g, 6, {30, 50, 22, 74});
  line(g, 6, {58, 48, 76, 68});
  line(g, 6, {64, 46, 86, 60});
}

void horse(G g) {
  poly(g, {14, 42, 26, 34, 62, 34, 72, 20, 80, 12, 92, 18, 88, 26, 80, 30, 76, 50, 64, 56, 24, 56});
  line(g, 6, {22, 54, 14, 84});
  line(g, 6, {30, 54, 30, 84});
  line(g, 6, {60, 54, 62, 84});
  line(g, 6, {68, 52, 76, 82});
}

void rider(G g) {
  horse(g);
  poly(g, {36, 34, 42, 10, 52, 10, 54, 34});
  wheel(g, 48, 4, 6);
}

void tram(G g) {
  poly(g, {8, 70, 8, 30, 92, 30, 92, 70});
  g.save();
  g.globalCompositeOperation("destination-out");
  for (int x = 14; x < 86; x += 18) g.fillRect(x, 36, 12, 14);
  g.restore();
  line(g, 4, {40, 30, 50, 14, 60, 30});
  line(g, 4, {34, 14, 66, 14});
  wheel(g, 24, 72, 6);
  wheel(g, 76, 72, 6);
}

void tractor(G g) {
  g.lineWidth(6);
  g.beginPath();
  g.arc(28, 60, 20, 0, PI * 2);
  g.stroke();
  wheel(g, 80, 70, 10);
  poly(g, {16, 40, 16, 16, 44, 16, 50, 40, 92, 44, 92, 60, 48, 60});
}

void trailerCar(G g) {
  g.save();
  g.translate(32, 10);
  g.scale(0.68, 0.8);
  car(g);
  g.restore();
  g.fillRect(4, 40, 26, 22);
  wheel(g, 17, 64, 6);
  line(g, 4, {28, 58, 40, 58});
}

void trailerTruck(G g) {
  g.save();
  g.translate(36, 12);
  g.scale(0.64, 0.8);
  truck(g);
  g.restore();
  g.fillRect(2, 32, 32, 30);
  wheel(g, 10, 66, 6);
  wheel(g, 25, 66, 6);
}

void camper(G g) {
  poly(g, {4, 64, 4, 22, 66, 22, 74, 34, 90, 40, 96, 52, 96, 64});
  wheel(g, 22, 66, 8);
  wheel(g, 78, 66, 8);
}

void scooter(G g) {
  wheel(g, 22, 80, 8);
  wheel(g, 78, 80, 8);
  line(g, 7, {22, 78, 78, 78});
  line(g, 7, {70, 78, 60, 18});
  line(g, 7, {50, 18, 70, 18});
}

void cargoBike(G g) {
  bike(g);
  g.fillRect(2, 32, 26, 14);
}

void wheelchair(G g) {
  wheel(g, 44, 10, 8);
  line(g, 9, {44, 24, 44, 50, 70, 50, 80, 74});
  g.lineWidth(6);
  g.beginPath();
  g.arc(44, 64, 24, -0.5, PI * 1.6);
  g.stroke();
}

void plane(G g) {
  poly(g, {6, 52, 30, 46, 78, 44, 94, 36, 96, 44, 84, 52, 78, 58, 30, 56});
  poly(g, {44, 46, 60, 18, 70, 18, 62, 46});
  poly(g, {46, 56, 58, 82, 68, 82, 64, 56});
}

void hazardPlate(G g) {
  g.fillStyle("#f08a00");
  g.fillRect(14, 26, 72, 48);
  g.strokeStyle(BLACK);
  g.lineWidth(4);
  g.strokeRect(14, 26, 72, 48);
  line(g, 4, {14, 50, 86, 50});
}

void drops(G g) {
  car(g);
  const double at[3][2] = {
      {30, 86},
      {52, 92},
      {74, 86},
  };
  for (const auto& [x, y] : at) {
    g.beginPath();
    g.moveTo(x, y - 12);
    g.quadraticCurveTo(x + 7, y, x, y + 4);
    g.quadraticCurveTo(x - 7, y, x, y - 12);
    g.fill();
  }
}

/** A pictogram scaled into the rectangle (x, y, w, h), keeping its proportions; `flip`: mirrored. */
void glyphIn(G g, Glyph glyph, double x, double y, double w, double h, const char* color = BLACK, bool flip = false) {
  const double s = jsMin(w, h) / 100;
  g.save();
  g.translate(x + w / 2, y + h / 2);
  g.scale(flip ? -s : s, s);
  g.translate(-50, -50);
  g.fillStyle(color);
  g.strokeStyle(color);
  glyph(g);
  g.restore();
}

// ------------------------------------------------------------------ plates

/** Text fitted into a width: as large as `size`, smaller if it would not fit. */
void text(G g, const std::string& t, double cx, double cy, double maxW, double size, const char* color = BLACK, const char* weight = "bold") {
  g.fillStyle(color);
  g.textAlign("center");
  g.textBaseline("middle");
  g.font(std::string(weight) + " " + jsStr(size) + "px " + FONT);
  const double w = g.measureText(t).width;
  if (w > maxW) g.font(std::string(weight) + " " + jsStr(jsMax(6, (size * maxW) / w)) + "px " + FONT);
  g.fillText(t, cx, cy);
}

/** A rectangle with rounded corners as a path (a plain one where the browser has no roundRect: the host sees to that). */
void rrect(G g, double x, double y, double w, double h, double r) {
  g.beginPath();
  g.roundRect(x, y, w, h, jsMax(0, r));
}

/** A white panel with a black edge (Zusatzzeichen), filling (x, y, w, h). */
void panel(G g, double x, double y, double w, double h) {
  const double r = jsMin(w, h) * 0.06;
  g.fillStyle(BLACK);
  rrect(g, x, y, w, h, r);
  g.fill();
  const double b = jsMax(2, jsMin(w, h) * 0.035);
  g.fillStyle(WHITE);
  rrect(g, x + b, y + b, w - 2 * b, h - 2 * b, jsMax(1, r - b));
  g.fill();
}

/** Lines of text on a panel, each as large as fits. */
void panelLines(G g, const std::vector<std::string>& lines, double x, double y, double w, double h) {
  const double n = static_cast<double>(lines.size());
  const double pad = h * 0.1;
  const double lh = (h - 2 * pad) / n;
  const double size = jsMin(lh * 0.86, h * 0.44);
  for (size_t i = 0; i < lines.size(); i++) text(g, lines[i], x + w / 2, y + pad + lh * (static_cast<double>(i) + 0.53), w * 0.88, size);
}

enum class Ring { Ban, Blue };

/** A round sign: white with a red rim (a prohibition) or blue with a white rim (a mandatory sign). */
void round(G g, double cx, double cy, double r, Ring kind) {
  g.beginPath();
  g.arc(cx, cy, r, 0, PI * 2);
  g.fillStyle(kind == Ring::Ban ? RED : WHITE);
  g.fill();
  g.beginPath();
  g.arc(cx, cy, r * (kind == Ring::Ban ? 0.8 : 0.93), 0, PI * 2);
  g.fillStyle(kind == Ring::Ban ? WHITE : BLUE);
  g.fill();
}

/** A danger sign: the red triangle on its base, white inside. */
void triangle(G g, double x, double y, double w, double h) {
  g.fillStyle(RED);
  g.beginPath();
  g.moveTo(x + w / 2, y);
  g.lineTo(x + w, y + h);
  g.lineTo(x, y + h);
  g.closePath();
  g.fill();
  const double k = 0.17;
  g.fillStyle(WHITE);
  g.beginPath();
  g.moveTo(x + w / 2, y + h * k * 1.25);
  g.lineTo(x + w * (1 - k * 0.9), y + h * (1 - k * 0.55));
  g.lineTo(x + w * k * 0.9, y + h * (1 - k * 0.55));
  g.closePath();
  g.fill();
}

/** A blue rectangle with a white edge (a sign of guidance: parking, a dead end …). */
void blueSquare(G g, double x, double y, double w, double h) {
  g.fillStyle(WHITE);
  rrect(g, x, y, w, h, jsMin(w, h) * 0.06);
  g.fill();
  const double b = jsMin(w, h) * 0.04;
  g.fillStyle(BLUE);
  rrect(g, x + b, y + b, w - 2 * b, h - 2 * b, jsMin(w, h) * 0.04);
  g.fill();
}

/** A yellow board with a black edge (the signs of a detour). */
void yellowBoard(G g, double x, double y, double w, double h) {
  g.fillStyle(BLACK);
  g.fillRect(x, y, w, h);
  const double b = jsMin(w, h) * 0.05;
  g.fillStyle(YELLOW);
  g.fillRect(x + b, y + b, w - 2 * b, h - 2 * b);
}

/** Red and white stripes, slanting (beacons, barriers): `dir` +1 down to the right, −1 down to the left. */
void stripes(G g, double x, double y, double w, double h, int dir, int n) {
  g.save();
  g.beginPath();
  g.rect(x, y, w, h);
  g.clip();
  g.fillStyle(WHITE);
  g.fillRect(x, y, w, h);
  g.fillStyle(RED);
  const double step = jsMax(w, h) / n;
  const double span = w + h;
  for (double k = -span; k < span * 2; k += step * 2) {
    g.beginPath();
    if (dir > 0) {
      g.moveTo(x + k, y);
      g.lineTo(x + k + step, y);
      g.lineTo(x + k + step - h, y + h);
      g.lineTo(x + k - h, y + h);
    } else {
      g.moveTo(x + k, y);
      g.lineTo(x + k + step, y);
      g.lineTo(x + k + step + h, y + h);
      g.lineTo(x + k + h, y + h);
    }
    g.closePath();
    g.fill();
  }
  g.restore();
}

/** An arrow pointing along `angle` (0 = up, clockwise in radians), centred at (cx, cy). */
void arrow(G g, double cx, double cy, double len, double angle, const char* color, double width) {
  g.save();
  g.translate(cx, cy);
  g.rotate(angle);
  g.fillStyle(color);
  g.fillRect(-width / 2, -len * 0.2, width, len * 0.7);
  g.beginPath();
  g.moveTo(0, -len / 2);
  g.lineTo(width * 1.6, -len * 0.18);
  g.lineTo(-width * 1.6, -len * 0.18);
  g.closePath();
  g.fill();
  g.restore();
}
/** (`width = len * 0.18`) */
void arrow(G g, double cx, double cy, double len, double angle, const char* color) { arrow(g, cx, cy, len, angle, color, len * 0.18); }

// ---- 2.2 (the world editor): shields and boards whose words the map – or the player – gives

const char* const GREEN = "#1f7a3d";
const char* const NEON_GOST = "#d4ff00";
const char* const POLISH_YELLOW = "#ffd000";

void board(G g, double x, double y, double w, double h, const char* edge, const char* fill);
void panelWords(G g, const std::vector<std::string>& lines, double x, double y, double w, double h, const char* color);
std::vector<std::string> guideLines(const std::string& arg);

/** Draw a warning plate: either equilateral triangle (Vienna Convention) or 45-deg diamond (US MUTCD). */
void styledWarningPlate(G g, double x, double y, double w, double h, const CountrySignStyle& style, bool withNeonFrame) {
  double px = x, py = y, pw = w, ph = h;
  if (withNeonFrame) {
    const double rad = jsMin(w, h) * 0.08;
    g.fillStyle(BLACK);
    rrect(g, x, y, w, h, rad);
    g.fill();
    const double rim = jsMax(1.5, jsMin(w, h) * 0.028);
    g.fillStyle(NEON_GOST);
    rrect(g, x + rim, y + rim, w - 2 * rim, h - 2 * rim, jsMax(1.0, rad - rim));
    g.fill();
    // Inset warning triangle nicely inside the neon yellow-green GOST backing plate
    const double padX = w * 0.10;
    const double padY = h * 0.11;
    px = x + padX;
    py = y + padY;
    pw = w - 2 * padX;
    ph = h - 2 * padY;
  }
  if (style.warningDiamond) {
    const double cx = px + pw / 2;
    const double cy = py + ph / 2;
    const double rx = pw * 0.48;
    const double ry = ph * 0.48;
    g.fillStyle(style.warningFill);
    poly(g, {cx, cy - ry, cx + rx, cy, cx, cy + ry, cx - rx, cy});
    g.strokeStyle(style.warningBorder);
    g.lineWidth(jsMax(2.0, jsMin(pw, ph) * 0.045));
    g.beginPath();
    g.moveTo(cx, cy - ry * 0.87);
    g.lineTo(cx + rx * 0.87, cy);
    g.lineTo(cx, cy + ry * 0.87);
    g.lineTo(cx - rx * 0.87, cy);
    g.closePath();
    g.stroke();
    return;
  }
  g.fillStyle(style.warningBorder);
  g.beginPath();
  g.moveTo(px + pw / 2, py);
  g.lineTo(px + pw, py + ph);
  g.lineTo(px, py + ph);
  g.closePath();
  g.fill();
  const double k = 0.175;
  g.fillStyle(style.warningFill);
  g.beginPath();
  g.moveTo(px + pw / 2, py + ph * k * 1.28);
  g.lineTo(px + pw * (1 - k * 0.92), py + ph * (1 - k * 0.54));
  g.lineTo(px + pw * k * 0.92, py + ph * (1 - k * 0.54));
  g.closePath();
  g.fill();
}

/** Crisp architectural town skyline silhouette (for Polish D-42, Czech IS 12a, Baltic built-up signs). */
void drawTownSkyline(G g, double x, double y, double w, double h, const char* color) {
  g.fillStyle(color);
  // Ground baseline
  g.fillRect(x + w * 0.04, y + h * 0.86, w * 0.92, h * 0.12);
  // Left house with pitched roof
  g.fillRect(x + w * 0.08, y + h * 0.48, w * 0.16, h * 0.40);
  poly(g, {x + w * 0.06, y + h * 0.49, x + w * 0.16, y + h * 0.24, x + w * 0.26, y + h * 0.49});
  // Mid-left tall apartment block
  g.fillRect(x + w * 0.27, y + h * 0.26, w * 0.15, h * 0.62);
  // Center church tower & spire
  g.fillRect(x + w * 0.46, y + h * 0.34, w * 0.09, h * 0.54);
  poly(g, {x + w * 0.45, y + h * 0.35, x + w * 0.505, y + h * 0.06, x + w * 0.56, y + h * 0.35});
  // Mid-right house with pitched roof
  g.fillRect(x + w * 0.58, y + h * 0.44, w * 0.16, h * 0.44);
  poly(g, {x + w * 0.56, y + h * 0.45, x + w * 0.66, y + h * 0.22, x + w * 0.76, y + h * 0.45});
  // Right factory / hall + chimney
  g.fillRect(x + w * 0.77, y + h * 0.46, w * 0.15, h * 0.42);
  g.fillRect(x + w * 0.86, y + h * 0.16, w * 0.04, h * 0.32);
}

/** Crisp motorway overpass pictogram (Zeichen 330.1 / GOST 5.1 / CH 4.01 / PL D-9 / FR C207). */
void drawMotorwayIcon(G g, double x, double y, double w, double h, const char* bg, const char* ink, bool endSlash) {
  board(g, x, y, w, h, ink, bg);
  const double cx = x + w / 2;
  g.fillStyle(ink);
  // Left carriageway perspective trapezoid
  poly(g, {x + w * 0.17, y + h * 0.86, x + w * 0.43, y + h * 0.86, x + w * 0.46, y + h * 0.16, x + w * 0.35, y + h * 0.16});
  // Right carriageway perspective trapezoid
  poly(g, {x + w * 0.57, y + h * 0.86, x + w * 0.83, y + h * 0.86, x + w * 0.65, y + h * 0.16, x + w * 0.54, y + h * 0.16});
  // Overpass bridge cutout & white deck
  g.fillStyle(bg);
  g.fillRect(x + w * 0.12, y + h * 0.38, w * 0.76, h * 0.16);
  g.fillStyle(ink);
  g.fillRect(x + w * 0.13, y + h * 0.41, w * 0.74, h * 0.10);
  // Bridge abutment pillars
  g.fillRect(x + w * 0.15, y + h * 0.49, w * 0.08, h * 0.12);
  g.fillRect(x + w * 0.77, y + h * 0.49, w * 0.08, h * 0.12);
  (void)cx;
  if (endSlash) {
    g.strokeStyle(RED);
    line(g, jsMin(w, h) * 0.11, {x + w * 0.12, y + h * 0.88, x + w * 0.88, y + h * 0.12});
  }
}

/** Crisp pedestrian crossing sign (Zeichen 350 / PL D-6 / GOST 5.19.1 with neon yellow-green border / US W11-2). */
void drawCrosswalkSign(G g, double x, double y, double w, double h, const CountrySignStyle& style, bool mirror) {
  if (style.warningDiamond) {
    // US MUTCD yellow-green/yellow pedestrian crossing diamond
    CountrySignStyle pedStyle = style;
    pedStyle.warningFill = "#d8e800";
    styledWarningPlate(g, x, y, w, h, pedStyle, false);
    glyphIn(g, person, x + w * 0.28, y + h * 0.24, w * 0.44, h * 0.52, BLACK, mirror);
    return;
  }
  double ix = x, iy = y, iw = w, ih = h;
  if (style.neonCrosswalkBorder) {
    // GOST R 52290: unmistakable fluorescent yellow-green outer plate around blue 5.19.1 sign
    const double rad = jsMin(w, h) * 0.07;
    g.fillStyle(BLACK);
    rrect(g, x, y, w, h, rad);
    g.fill();
    const double rim = jsMax(1.5, jsMin(w, h) * 0.025);
    g.fillStyle(NEON_GOST);
    rrect(g, x + rim, y + rim, w - 2 * rim, h - 2 * rim, jsMax(1.0, rad - rim));
    g.fill();
    const double pad = jsMin(w, h) * 0.135;
    ix = x + pad;
    iy = y + pad;
    iw = w - 2 * pad;
    ih = h - 2 * pad;
  }
  // Blue square with crisp white rim
  board(g, ix, iy, iw, ih, WHITE, style.crosswalkBg);
  // White equilateral triangle inside
  g.fillStyle(WHITE);
  poly(g, {ix + iw * 0.50, iy + ih * 0.13, ix + iw * 0.88, iy + ih * 0.86, ix + iw * 0.12, iy + ih * 0.86});
  // Black zebra bars along the base of the triangle
  g.fillStyle(BLACK);
  for (int i = 0; i < 5; i++) {
    const double bx = ix + iw * (0.24 + i * 0.115);
    const double bw = iw * 0.07;
    g.fillRect(bx, iy + ih * 0.72, bw, ih * 0.10);
  }
  // Striding pedestrian above the zebra stripes
  glyphIn(g, person, ix + iw * 0.34, iy + ih * 0.33, iw * 0.32, ih * 0.40, BLACK, mirror);
}

/** Crisp living-street / residential-yard sign (DE 325.1 / PL D-40 / RU GOST 5.21). */
void drawLivingStreetSign(G g, double x, double y, double w, double h, bool endSlash) {
  board(g, x, y, w, h, WHITE, BLUE);
  g.fillStyle(WHITE);
  // House on left
  g.fillRect(x + w * 0.10, y + h * 0.36, w * 0.24, h * 0.46);
  poly(g, {x + w * 0.07, y + h * 0.38, x + w * 0.22, y + h * 0.16, x + w * 0.37, y + h * 0.38});
  // Adult + child playing ball in center
  glyphIn(g, person, x + w * 0.38, y + h * 0.30, w * 0.20, h * 0.52, WHITE);
  glyphIn(g, person, x + w * 0.54, y + h * 0.48, w * 0.14, h * 0.34, WHITE);
  // Car on right
  glyphIn(g, car, x + w * 0.68, y + h * 0.44, w * 0.24, h * 0.38, WHITE);
  if (endSlash) {
    g.strokeStyle(RED);
    line(g, jsMin(w, h) * 0.11, {x + w * 0.10, y + h * 0.88, x + w * 0.90, y + h * 0.12});
  }
}

/** Crisp town-entry / town-exit sign (DE 310, PL E-17a+D-42, RU 5.23.1, CH, FR EB10, AT, NL, GB, US). */
void drawTownSign(G g, const std::string& base, const std::string& arg, double x, double y, double w, double h, const CountrySignStyle& style) {
  const std::vector<std::string> parts = split(arg, "|");
  const std::string l1 = !parts.empty() && !parts[0].empty() ? parts[0] : std::string(style.plateCode);
  const std::string l2 = parts.size() > 1 ? parts[1] : "";
  const bool isExit = (base == "311");
  const double cx = x + w / 2;
  const double cy = y + h / 2;

  if (style.family == CountrySignFamily::Polish) {
    // Poland: iconic green E-17a plate (upper 64%) + white D-42 built-up skyline plate (lower 36%)
    const double hTop = h * 0.63;
    const double hBot = h - hTop;
    board(g, x, y, w, hTop, WHITE, style.townEntryBg);
    text(g, l1, cx, y + hTop * 0.52, w * 0.86, hTop * 0.46, style.townEntryInk);
    panel(g, x, y + hTop, w, hBot);
    drawTownSkyline(g, x + w * 0.08, y + hTop + hBot * 0.10, w * 0.84, hBot * 0.80, BLACK);
    if (isExit) {
      g.strokeStyle(RED);
      line(g, h * 0.09, {x + w * 0.06, y + h * 0.92, x + w * 0.94, y + h * 0.08});
    }
    return;
  }

  // Outer border & background plate
  const double rad = jsMin(w, h) * 0.07;
  g.fillStyle(style.townEntryBorder);
  rrect(g, x, y, w, h, rad);
  g.fill();
  const double b = jsMax(3.0, jsMin(w, h) * (style.family == CountrySignFamily::French ? 0.085 : 0.055));
  g.fillStyle(style.townEntryBg);
  rrect(g, x + b, y + b, w - 2 * b, h - 2 * b, jsMax(1.0, rad - b));
  g.fill();

  if (style.family == CountrySignFamily::GostCis) {
    // GOST 5.23.1: crisp white inner plate with thin black secondary hairline & crisp town name
    g.strokeStyle(BLACK);
    g.lineWidth(jsMax(1.2, h * 0.02));
    rrect(g, x + b * 1.45, y + b * 1.45, w - 2.9 * b, h - 2.9 * b, jsMax(1.0, rad - b));
    g.stroke();
    text(g, l1, cx, cy, w * 0.84, h * 0.38, style.townEntryInk);
  } else if (style.townHasSkyline) {
    // CZ / SK / BE / DK / Baltics: town name above crisp built-up skyline
    text(g, l1, cx, y + h * 0.34, w * 0.84, h * 0.32, style.townEntryInk);
    drawTownSkyline(g, x + w * 0.14, y + h * 0.56, w * 0.72, h * 0.34, style.townEntryInk);
  } else if (style.family == CountrySignFamily::German) {
    if (!isExit) {
      text(g, l1, cx, !l2.empty() ? y + h * 0.38 : cy, w * 0.86, h * 0.33, style.townEntryInk);
      if (!l2.empty()) text(g, l2, cx, y + h * 0.72, w * 0.84, h * 0.17, style.townEntryInk);
    } else {
      g.fillStyle(BLACK);
      g.fillRect(x + b, cy - 1.5, w - 2 * b, 3.0);
      text(g, l1, cx, y + h * 0.72, w * 0.86, h * 0.28, style.townEntryInk);
    }
  } else {
    text(g, l1, cx, !l2.empty() ? y + h * 0.40 : cy, w * 0.84, h * 0.35, style.townEntryInk);
    if (!l2.empty()) text(g, l2, cx, y + h * 0.73, w * 0.80, h * 0.16, style.townEntryInk);
  }

  if (isExit) {
    g.strokeStyle(RED);
    line(g, h * 0.085, {x + w * 0.08, y + h * 0.90, x + w * 0.92, y + h * 0.10});
  }
}

/** Crisp border-crossing country welcome plaque ("border:<ISO>"). */
void drawBorderWelcomeSign(G g, const std::string& iso, double x, double y, double w, double h) {
  const CountryRules& cr = countryRulesFor(iso);
  const double cx = x + w / 2;
  const std::string up = cr.iso;
  const bool euMember = oneOf(up, {"DE", "PL", "CZ", "SK", "AT", "FR", "NL", "BE", "DK", "LT", "LV", "EE"});
  if (euMember) {
    board(g, x, y, w, h, WHITE, BLUE);
    // 12 golden EU stars arranged in a ring around the country name
    const double rx = w * 0.34;
    const double ry = h * 0.35;
    const double cy = y + h * 0.50;
    const double sr = jsMin(w, h) * 0.042;
    g.fillStyle("#ffd500");
    for (int i = 0; i < 12; i++) {
      const double a = (i * PI * 2.0) / 12.0 - PI / 2.0;
      wheel(g, cx + std::cos(a) * rx, cy + std::sin(a) * ry, sr);
    }
    text(g, cr.name, cx, cy, w * 0.54, h * 0.24, WHITE);
  } else if (up == "CH") {
    board(g, x, y, w, h, WHITE, RED);
    // Swiss cross on left + country label
    const double sx = x + w * 0.22;
    const double sy = y + h * 0.50;
    const double arm = jsMin(w, h) * 0.14;
    g.fillStyle(WHITE);
    g.fillRect(sx - arm * 0.36, sy - arm, arm * 0.72, arm * 2.0);
    g.fillRect(sx - arm, sy - arm * 0.36, arm * 2.0, arm * 0.72);
    text(g, "SCHWEIZ", x + w * 0.63, y + h * 0.42, w * 0.56, h * 0.24, WHITE);
    text(g, "SUISSE", x + w * 0.63, y + h * 0.68, w * 0.50, h * 0.18, WHITE);
  } else if (up == "RU") {
    board(g, x, y, w, h, BLACK, WHITE);
    const double b = jsMax(2.0, jsMin(w, h) * 0.06);
    const double iw = w - 2 * b;
    const double band = h * 0.11;
    g.fillStyle(WHITE);
    g.fillRect(x + b, y + b, iw, band);
    g.fillStyle(BLUE);
    g.fillRect(x + b, y + b + band, iw, band);
    g.fillStyle(RED);
    g.fillRect(x + b, y + b + 2 * band, iw, band);
    text(g, "RUSSIA", cx, y + h * 0.62, w * 0.80, h * 0.26, BLACK);
    text(g, "60 / 90 / 110", cx, y + h * 0.84, w * 0.76, h * 0.14, BLUE);
  } else if (up == "GB") {
    board(g, x, y, w, h, WHITE, BLUE);
    text(g, "UNITED KINGDOM", cx, y + h * 0.44, w * 0.84, h * 0.21, WHITE);
    text(g, "30 / 60 / 70 mph", cx, y + h * 0.74, w * 0.76, h * 0.16, "#ffd500");
  } else {
    board(g, x, y, w, h, WHITE, cr.signStyle.motorwayBg);
    text(g, cr.name, cx, y + h * 0.46, w * 0.84, h * 0.24, WHITE);
    text(g, cr.trafficCode, cx, y + h * 0.76, w * 0.76, h * 0.15, WHITE);
  }
}

/** True if `base` is one of the primary warning codes rendered with country warning styling. */
bool isCountryWarningCode(const std::string& base) {
  if (oneOf(base, {"101", "102", "103-10", "103-20", "105-10", "105-20", "112", "114", "120", "121-10", "121-20",
                   "123", "124", "125", "131", "133-10", "133-20", "136-10", "136-20", "138-10", "138-20",
                   "140-10", "140-20", "142-10", "142-20", "144-10", "144-20", "151", "301"}))
    return true;
  if (numbered(base, "108-") || numbered(base, "110-") || base == "117-10" || base == "117-20") return true;
  return false;
}

/** Draw warning pictogram inside the active warning box (bx, by, bw, bh). */
void drawWarningSymbol(G g, const std::string& base, double bx, double by, double bw, double bh) {
  const double cx = bx + bw / 2;
  const double cy = by + bh / 2;
  if (base == "101") {
    g.fillStyle(BLACK);
    g.fillRect(cx - bw * 0.06, by + bh * 0.12, bw * 0.12, bh * 0.50);
    wheel(g, cx, by + bh * 0.78, bw * 0.08);
  } else if (base == "102") {
    g.strokeStyle(BLACK);
    line(g, bw * 0.11, {bx + bw * 0.20, by + bh * 0.20, bx + bw * 0.80, by + bh * 0.80});
    line(g, bw * 0.11, {bx + bw * 0.80, by + bh * 0.20, bx + bw * 0.20, by + bh * 0.80});
  } else if (base == "103-10" || base == "103-20") {
    const bool right = (base == "103-20");
    g.save();
    if (!right) {
      g.translate(2 * cx, 0);
      g.scale(-1, 1);
    }
    g.strokeStyle(BLACK);
    line(g, bw * 0.13, {bx + bw * 0.34, by + bh * 0.85, bx + bw * 0.34, by + bh * 0.45, bx + bw * 0.66, by + bh * 0.22});
    g.fillStyle(BLACK);
    poly(g, {bx + bw * 0.78, by + bh * 0.14, bx + bw * 0.52, by + bh * 0.16, bx + bw * 0.68, by + bh * 0.36});
    g.restore();
  } else if (base == "105-10" || base == "105-20") {
    const bool right = (base == "105-20");
    g.save();
    if (!right) {
      g.translate(2 * cx, 0);
      g.scale(-1, 1);
    }
    g.strokeStyle(BLACK);
    line(g, bw * 0.11, {bx + bw * 0.30, by + bh * 0.85, bx + bw * 0.64, by + bh * 0.58, bx + bw * 0.34, by + bh * 0.38, bx + bw * 0.62, by + bh * 0.18});
    g.restore();
  } else if (base == "112") {
    g.fillStyle(BLACK);
    g.fillRect(bx + bw * 0.12, by + bh * 0.68, bw * 0.76, bh * 0.10);
    wheel(g, bx + bw * 0.34, by + bh * 0.68, bw * 0.14);
    wheel(g, bx + bw * 0.66, by + bh * 0.68, bw * 0.14);
  } else if (base == "114") {
    glyphIn(g, car, bx + bw * 0.22, by + bh * 0.08, bw * 0.56, bh * 0.44);
    g.strokeStyle(BLACK);
    line(g, bw * 0.06, {bx + bw * 0.32, by + bh * 0.52, bx + bw * 0.24, by + bh * 0.68, bx + bw * 0.38, by + bh * 0.86});
    line(g, bw * 0.06, {bx + bw * 0.64, by + bh * 0.52, bx + bw * 0.56, by + bh * 0.68, bx + bw * 0.70, by + bh * 0.86});
  } else if (base == "120" || base == "121-10" || base == "121-20") {
    g.strokeStyle(BLACK);
    const double lTop = (base == "121-10") ? 0.30 : 0.38;
    const double rTop = (base == "121-20") ? 0.70 : 0.62;
    line(g, bw * 0.09, {bx + bw * 0.22, by + bh * 0.86, bx + bw * 0.22, by + bh * 0.54, bx + bw * lTop, by + bh * 0.34, bx + bw * lTop, by + bh * 0.14});
    line(g, bw * 0.09, {bx + bw * 0.78, by + bh * 0.86, bx + bw * 0.78, by + bh * 0.54, bx + bw * rTop, by + bh * 0.34, bx + bw * rTop, by + bh * 0.14});
  } else if (base == "123") {
    // Roadworks worker + dirt pile
    glyphIn(g, person, bx + bw * 0.36, by + bh * 0.12, bw * 0.42, bh * 0.64);
    g.fillStyle(BLACK);
    poly(g, {bx + bw * 0.14, by + bh * 0.82, bx + bw * 0.30, by + bh * 0.58, bx + bw * 0.48, by + bh * 0.82});
  } else if (base == "131") {
    // Traffic light ahead (red / amber / green dots in black box)
    g.fillStyle(BLACK);
    rrect(g, cx - bw * 0.17, by + bh * 0.10, bw * 0.34, bh * 0.76, bw * 0.06);
    g.fill();
    g.fillStyle(RED);
    wheel(g, cx, by + bh * 0.25, bw * 0.10);
    g.fillStyle("#f6c817");
    wheel(g, cx, by + bh * 0.48, bw * 0.10);
    g.fillStyle(GREEN);
    wheel(g, cx, by + bh * 0.71, bw * 0.10);
  } else if (base == "133-10" || base == "133-20") {
    glyphIn(g, person, bx + bw * 0.22, by + bh * 0.10, bw * 0.56, bh * 0.68, BLACK, base == "133-20");
    g.fillStyle(BLACK);
    for (int i = 0; i < 4; i++) g.fillRect(bx + bw * (0.18 + i * 0.18), by + bh * 0.80, bw * 0.10, bh * 0.08);
  } else if (base == "136-10" || base == "136-20") {
    glyphIn(g, children, bx + bw * 0.10, by + bh * 0.12, bw * 0.80, bh * 0.74, BLACK, base == "136-20");
  } else if (base == "138-10" || base == "138-20") {
    glyphIn(g, bike, bx + bw * 0.14, by + bh * 0.18, bw * 0.72, bh * 0.66, BLACK, base == "138-20");
  } else if (base == "140-10" || base == "140-20") {
    glyphIn(g, cow, bx + bw * 0.14, by + bh * 0.18, bw * 0.72, bh * 0.66, BLACK, base == "140-20");
  } else if (base == "142-10" || base == "142-20") {
    glyphIn(g, deer, bx + bw * 0.14, by + bh * 0.14, bw * 0.72, bh * 0.70, BLACK, base == "142-20");
  } else if (base == "144-10" || base == "144-20") {
    glyphIn(g, plane, bx + bw * 0.14, by + bh * 0.16, bw * 0.72, bh * 0.66, BLACK, base == "144-20");
  } else if (base == "151") {
    glyphIn(g, tram, bx + bw * 0.16, by + bh * 0.18, bw * 0.68, bh * 0.64);
  } else if (base == "301") {
    // Priority at next intersection: thick vertical rocket arrow crossed by thin horizontal side road
    g.fillStyle(BLACK);
    g.fillRect(cx - bw * 0.08, by + bh * 0.30, bw * 0.16, bh * 0.56);
    poly(g, {cx, by + bh * 0.10, cx + bw * 0.22, by + bh * 0.34, cx - bw * 0.22, by + bh * 0.34});
    g.fillRect(bx + bw * 0.22, by + bh * 0.54, bw * 0.56, bh * 0.09);
  } else if (numbered(base, "108-") || numbered(base, "110-")) {
    const bool up = startsWith(base, "110-");
    g.fillStyle(BLACK);
    poly(g, {bx + bw * 0.14, by + bh * 0.80, bx + bw * 0.86, by + bh * 0.80, up ? bx + bw * 0.86 : bx + bw * 0.14, by + bh * 0.44});
    text(g, base.substr(4) + " %", cx + (up ? -bw * 0.12 : bw * 0.12), by + bh * 0.36, bw * 0.44, bh * 0.24);
  } else {
    text(g, "!", cx, cy + bh * 0.08, bw * 0.6, bh * 0.7);
  }
}

/** Draw national styled sign (`true` if handled by country-specific renderer). */
bool drawStyled(G g, const std::string& base, const std::string& arg, double x, double y, double w, double h, const CountrySignStyle& style) {
  const double cx = x + w / 2;
  const double cy = y + h / 2;
  const double r = jsMin(w, h) / 2;

  // ---- border-crossing country welcome plaque ("border:<ISO>")
  if (base == "border") {
    drawBorderWelcomeSign(g, arg.empty() ? "DE" : arg, x, y, w, h);
    return true;
  }

  // ---- town entry / exit (310, 311)
  if (base == "310" || base == "311") {
    drawTownSign(g, base, arg, x, y, w, h, style);
    return true;
  }

  // ---- pedestrian crossing (350, 350-10, 350-20)
  if (base == "350" || base == "350-10" || base == "350-20") {
    drawCrosswalkSign(g, x, y, w, h, style, base == "350-20");
    return true;
  }

  // ---- living street / residential yard (325.1, 325.2)
  if (base == "325.1" || base == "325.2") {
    drawLivingStreetSign(g, x, y, w, h, base == "325.2");
    return true;
  }

  // ---- motorway start / end (330.1, 330.2) — BLUE in DE/PL/FR/GB/NL/AT vs GREEN in CH/CZ/SK/RU/BY/UA/DK/US
  if (base == "330.1" || base == "330.2") {
    drawMotorwayIcon(g, x, y, w, h, style.motorwayBg, style.motorwayInk, base == "330.2");
    return true;
  }

  // ---- expressway start / end (331.1, 331.2)
  if (base == "331.1" || base == "331.2") {
    const char* bg = (style.family == CountrySignFamily::AlpineGreen) ? GREEN : BLUE;
    board(g, x, y, w, h, WHITE, bg);
    glyphIn(g, car, x + w * 0.16, y + h * 0.20, w * 0.68, h * 0.62, WHITE);
    if (base == "331.2") {
      g.strokeStyle(RED);
      line(g, jsMin(w, h) * 0.11, {x + w * 0.12, y + h * 0.88, x + w * 0.88, y + h * 0.12});
    }
    return true;
  }

  // ---- warning signs (yellow in PL, neon yellow-green border in RU/BY/UA for children/peds, diamond in US)
  if (isCountryWarningCode(base)) {
    const bool neon = style.neonChildrenBorder && (startsWith(base, "133-") || startsWith(base, "136-"));
    styledWarningPlate(g, x, y, w, h, style, neon);
    if (style.warningDiamond) {
      drawWarningSymbol(g, base, x + w * 0.24, y + h * 0.24, w * 0.52, h * 0.52);
    } else if (neon) {
      drawWarningSymbol(g, base, x + w * 0.30, y + h * 0.36, w * 0.40, h * 0.44);
    } else {
      drawWarningSymbol(g, base, x + w * 0.26, y + h * 0.34, w * 0.48, h * 0.52);
    }
    return true;
  }

  // ---- yield (205): Polish yellow A-7, French CEDEZ LE PASSAGE subplate, UK GIVE WAY, US YIELD
  if (base == "205") {
    const bool hasSubPlate = (style.yieldText[0] != '\0' && !style.yieldTextInside);
    const double triH = hasSubPlate ? h * 0.72 : h;
    const double triW = hasSubPlate ? jsMin(w, triH * 1.14) : w;
    const double tx = x + (w - triW) / 2;
    const char* fill = (style.family == CountrySignFamily::Polish) ? POLISH_YELLOW : WHITE;
    g.fillStyle(RED);
    poly(g, {tx, y, tx + triW, y, tx + triW / 2, y + triH});
    g.fillStyle(fill);
    poly(g, {tx + triW * 0.17, y + triH * 0.11, tx + triW * 0.83, y + triH * 0.11, tx + triW * 0.50, y + triH * 0.78});
    if (style.yieldText[0] != '\0') {
      if (style.yieldTextInside) {
        const std::string yt(style.yieldText);
        const char* ink = (style.family == CountrySignFamily::American) ? RED : BLACK;
        const size_t sp = yt.find(' ');
        if (sp != std::string::npos) {
          text(g, yt.substr(0, sp), tx + triW / 2, y + triH * 0.27, triW * 0.48, triH * 0.17, ink);
          text(g, yt.substr(sp + 1), tx + triW / 2, y + triH * 0.45, triW * 0.34, triH * 0.17, ink);
        } else {
          text(g, yt, tx + triW / 2, y + triH * 0.32, triW * 0.48, triH * 0.19, ink);
        }
      } else {
        // French M9c white plate underneath: "CEDEZ LE PASSAGE"
        const double py = y + triH + h * 0.03;
        const double ph = h - (py - y);
        panel(g, x + w * 0.04, py, w * 0.92, ph);
        text(g, style.yieldText, cx, py + ph * 0.52, w * 0.82, ph * 0.48, BLACK);
      }
    }
    return true;
  }

  // ---- stop (206)
  if (base == "206") {
    const double s = jsMin(w, h);
    const double sx = cx - s / 2;
    const double sy = cy - s / 2;
    const double o = 0.293;
    const double in = 0.035;
    g.fillStyle(WHITE);
    poly(g, {sx + o * s, sy, sx + (1 - o) * s, sy, sx + s, sy + o * s, sx + s, sy + (1 - o) * s,
             sx + (1 - o) * s, sy + s, sx + o * s, sy + s, sx, sy + (1 - o) * s, sx, sy + o * s});
    g.fillStyle(RED);
    poly(g, {sx + (o + in * 0.4) * s, sy + in * s, sx + (1 - o - in * 0.4) * s, sy + in * s,
             sx + (1 - in) * s, sy + (o + in * 0.4) * s, sx + (1 - in) * s, sy + (1 - o - in * 0.4) * s,
             sx + (1 - o - in * 0.4) * s, sy + (1 - in) * s, sx + (o + in * 0.4) * s, sy + (1 - in) * s,
             sx + in * s, sy + (1 - o - in * 0.4) * s, sx + in * s, sy + (o + in * 0.4) * s});
    text(g, "STOP", cx, cy + s * 0.02, s * 0.78, s * 0.34, WHITE);
    return true;
  }

  // ---- priority road diamond (306 / 307: DE 306, PL D-1, RU GOST 2.1, CH 3.03, FR AB6)
  if (base == "306" || base == "307") {
    const double s = jsMin(w, h);
    const double sx = cx - s / 2;
    const double sy = cy - s / 2;
    g.fillStyle(BLACK);
    poly(g, {cx, sy, sx + s, cy, cx, sy + s, sx, cy});
    const double rim = s * 0.03;
    g.fillStyle(WHITE);
    poly(g, {cx, sy + rim, sx + s - rim, cy, cx, sy + s - rim, sx + rim, cy});
    const double k = s * 0.16;
    g.fillStyle("#f6c817");
    poly(g, {cx, sy + k, sx + s - k, cy, cx, sy + s - k, sx + k, cy});
    if (base == "307") {
      g.strokeStyle(BLACK);
      for (int i = -1; i <= 1; i++) {
        const double off = i * s * 0.06;
        line(g, s * 0.03, {sx + s * 0.24 + off, sy + s * 0.76 + off, sx + s * 0.76 + off, sy + s * 0.24 + off});
      }
    }
    return true;
  }

  // ---- speed limits (274-*, 274.1, 274.2, 278-*, 282)
  if (startsWith(base, "274-")) {
    const std::string rawVal = base.substr(4);
    const double numKmh = jsNumber(rawVal, false);
    const std::string disp = (style.speedInMph && numKmh > 0.0) ? std::to_string(kmhToPostedMph(numKmh)) : rawVal;
    if (style.speedRectangular) {
      // US MUTCD white rectangular SPEED LIMIT plate
      panel(g, x, y, w, h);
      text(g, "SPEED", cx, y + h * 0.22, w * 0.80, h * 0.16, BLACK);
      text(g, "LIMIT", cx, y + h * 0.39, w * 0.80, h * 0.16, BLACK);
      text(g, disp, cx, y + h * 0.72, w * 0.82, h * 0.42, BLACK);
      return true;
    }
    const bool showRappel = style.speedShowRappel && (arg == "rappel" || numKmh >= 70.0);
    if (showRappel) {
      // French circular speed limit + crisp white "RAPPEL" reminder sub-plate underneath
      const double cr = jsMin(w * 0.48, h * 0.36);
      const double ccy = y + cr + h * 0.02;
      round(g, cx, ccy, cr, Ring::Ban);
      text(g, disp, cx, ccy + cr * 0.03, cr * 1.4, cr * (disp.size() >= 3 ? 0.78 : 0.96), BLACK);
      const double py = y + cr * 2 + h * 0.06;
      const double ph = h - (py - y);
      panel(g, x + w * 0.08, py, w * 0.84, ph);
      text(g, "RAPPEL", cx, py + ph * 0.53, w * 0.74, ph * 0.54, BLACK);
      return true;
    }
    round(g, cx, cy, r - 1, Ring::Ban);
    text(g, disp, cx, cy + r * 0.04, r * 1.4, r * (disp.size() >= 3 ? 0.78 : 0.96), BLACK);
    return true;
  }

  if (startsWith(base, "274.") || startsWith(base, "290")) {
    panel(g, x, y, w, h);
    const bool ends = startsWith(base, "274.2") || base == "290.2";
    const double numKmh = endsWith(base, "-20") ? 20.0 : 30.0;
    const std::string disp = style.speedInMph ? std::to_string(kmhToPostedMph(numKmh)) : (endsWith(base, "-20") ? "20" : "30");
    const double rr = jsMin(w, h) * 0.30;
    g.beginPath();
    g.arc(cx, y + h * 0.38, rr, 0, PI * 2);
    g.fillStyle(ends ? "#777" : RED);
    g.fill();
    g.beginPath();
    g.arc(cx, y + h * 0.38, rr * 0.76, 0, PI * 2);
    g.fillStyle(WHITE);
    g.fill();
    text(g, disp, cx, y + h * 0.39, rr * 1.3, rr * 0.85, ends ? "#777" : BLACK);
    const char* zoneWord = (style.family == CountrySignFamily::Polish) ? "STREFA"
                         : (style.family == CountrySignFamily::GostCis) ? "ZONA"
                                                                        : "ZONE";
    text(g, zoneWord, cx, y + h * 0.82, w * 0.78, h * 0.17, ends ? "#777" : BLACK);
    if (ends) {
      g.strokeStyle("#333");
      line(g, w * 0.05, {x + w * 0.10, y + h * 0.92, x + w * 0.90, y + h * 0.08});
    }
    return true;
  }

  // ---- national highway & route shields (401 federal/primary, 405 motorway, 448/449 exit boards, 415/418/430 directional arrows)
  if (base == "401") {
    const std::string num = orElse(arg, "7");
    if (style.family == CountrySignFamily::German) {
      yellowBoard(g, x, y, w, h);
      text(g, num, cx, cy, w * 0.80, h * 0.62, BLACK);
    } else if (style.family == CountrySignFamily::British) {
      board(g, x, y, w, h, WHITE, style.primaryRoadBg);
      text(g, num, cx, cy, w * 0.82, h * 0.60, "#ffd500");
    } else {
      board(g, x, y, w, h, WHITE, style.primaryRoadBg);
      text(g, num, cx, cy, w * 0.82, h * 0.60, style.primaryRoadInk);
    }
    return true;
  }

  if (base == "405") {
    const std::string num = orElse(arg, "1");
    if (style.family == CountrySignFamily::German) {
      g.fillStyle(WHITE);
      poly(g, {x + w * 0.2, y, x + w * 0.8, y, x + w, cy, x + w * 0.8, y + h, x + w * 0.2, y + h, x, cy});
      g.fillStyle(BLUE);
      const double b = h * 0.06;
      poly(g, {x + w * 0.22, y + b, x + w * 0.78, y + b, x + w - b * 1.2, cy, x + w * 0.78, y + h - b, x + w * 0.22, y + h - b, x + b * 1.2, cy});
      text(g, num, cx, cy, w * 0.62, h * 0.58, WHITE);
    } else if (style.family == CountrySignFamily::American) {
      // US Interstate shield: red crown, blue lower body, white rim
      board(g, x, y, w, h, WHITE, BLUE);
      const double b = jsMax(2.0, jsMin(w, h) * 0.06);
      g.fillStyle(RED);
      g.fillRect(x + b, y + b, w - 2 * b, h * 0.26);
      text(g, "INTERSTATE", cx, y + b + h * 0.13, w * 0.76, h * 0.14, WHITE);
      text(g, num, cx, y + h * 0.66, w * 0.72, h * 0.44, WHITE);
    } else if (style.family == CountrySignFamily::Polish || style.family == CountrySignFamily::French || style.family == CountrySignFamily::AlpineGreen) {
      // PL (A2), FR (A6), CH/CZ/SK (A1/D1): crisp red motorway shield with white border
      board(g, x, y, w, h, WHITE, RED);
      text(g, num, cx, cy, w * 0.80, h * 0.58, WHITE);
    } else {
      // RU/BY/UA green motorway shield (M-11) or GB blue motorway shield (M1)
      board(g, x, y, w, h, WHITE, style.motorwayBg);
      text(g, num, cx, cy, w * 0.80, h * 0.58, style.motorwayInk);
    }
    return true;
  }

  if (base == "448" || base == "449") {
    const std::vector<std::string> lines = guideLines(arg);
    board(g, x, y, w, h, WHITE, style.motorwayBg);
    panelWords(g, lines.empty() ? std::vector<std::string>{"Exit"} : lines, x, y, w, h, style.motorwayInk);
    return true;
  }

  if (startsWith(base, "415-") || startsWith(base, "418-") || startsWith(base, "419-") || startsWith(base, "430-") || startsWith(base, "432-")) {
    const std::vector<std::string> lines = guideLines(arg);
    const std::string first = lines.empty() ? std::string() : lines[0];
    const std::string family = base.substr(0, 3);
    const bool left = base.size() >= 5 && base[4] == '1';
    const bool toMotorway = (family == "430");
    const bool localWhite = (family == "432" || family == "419");
    const char* back = toMotorway ? style.motorwayBg : localWhite ? WHITE : style.primaryRoadBg;
    const char* ink = toMotorway ? style.motorwayInk : localWhite ? BLACK : style.primaryRoadInk;
    const char* rim = (toMotorway || (!localWhite && std::string_view(style.primaryRoadInk) == "#ffffff")) ? WHITE : BLACK;
    const double tip = h * 0.5;
    const auto shape = [&](double in) {
      if (left) poly(g, {x + in * 1.6, cy, x + tip, y + in, x + w - in, y + in, x + w - in, y + h - in, x + tip, y + h - in});
      else poly(g, {x + in, y + in, x + w - tip, y + in, x + w - in * 1.6, cy, x + w - tip, y + h - in, x + in, y + h - in});
    };
    g.fillStyle(rim);
    shape(0);
    g.fillStyle(back);
    shape(h * 0.07);
    const double tx = left ? x + tip + (w - tip) / 2 : x + (w - tip) / 2;
    if (lines.size() > 1) {
      text(g, lines[0], tx, y + h * 0.34, (w - tip) * 0.86, h * 0.36, ink);
      text(g, lines[1], tx, y + h * 0.70, (w - tip) * 0.86, h * 0.24, ink, "normal");
    } else {
      text(g, orElse(first, "City"), tx, cy, (w - tip) * 0.86, h * 0.50, ink);
    }
    return true;
  }

  // ---- no entry (267) and parking (314)
  if (base == "267") {
    g.beginPath();
    g.arc(cx, cy, r - 1, 0, PI * 2);
    g.fillStyle(WHITE);
    g.fill();
    g.beginPath();
    g.arc(cx, cy, r * 0.94, 0, PI * 2);
    g.fillStyle(RED);
    g.fill();
    g.fillStyle(WHITE);
    g.fillRect(cx - r * 0.66, cy - r * 0.14, r * 1.32, r * 0.28);
    return true;
  }
  if (base == "314") {
    blueSquare(g, x, y, w, h);
    text(g, "P", cx, cy + h * 0.03, w * 0.60, h * 0.66, WHITE);
    return true;
  }

  return false;
}

/** A board of one colour with an edge of another, round-cornered. */
void board(G g, double x, double y, double w, double h, const char* edge, const char* fill) {
  const double r = jsMin(w, h) * 0.1;
  g.fillStyle(edge);
  rrect(g, x, y, w, h, r);
  g.fill();
  const double b = jsMax(2, jsMin(w, h) * 0.06);
  g.fillStyle(fill);
  rrect(g, x + b, y + b, w - 2 * b, h - 2 * b, jsMax(1, r - b));
  g.fill();
}

/** Lines of words on a board, in one colour. */
void panelWords(G g, const std::vector<std::string>& lines, double x, double y, double w, double h, const char* color) {
  const double n = static_cast<double>(lines.size());
  const double pad = h * 0.12;
  const double lh = (h - 2 * pad) / n;
  const double size = jsMin(lh * 0.8, h * 0.4);
  for (size_t i = 0; i < lines.size(); i++) text(g, lines[i], x + w / 2, y + pad + lh * (static_cast<double>(i) + 0.53), w * 0.84, size, color);
}

/** "Kassel|12 km" → its lines (at most three) */
std::vector<std::string> guideLines(const std::string& arg) {
  std::vector<std::string> out;
  std::string line;
  for (size_t i = 0; i <= arg.size(); i++) {
    if (i == arg.size() || arg[i] == '|') {
      if (!line.empty() && out.size() < 3) out.push_back(line);
      line.clear();
    } else line += arg[i];
  }
  return out;
}

/** The plate of a shield or board drawn here with words of one's own: its width / height (none: it is not one). */
std::optional<double> guideAspect(const std::string& base) {
  if (base == "401") return 1.5;
  if (base == "405") return 1.45;
  if (base == "406") return 1.3;
  if (base == "410") return 1.8;
  if (base == "437") return 4.0;
  if (base == "385") return 1.6;
  if (base == "448" || base == "449") return 1.4;
  for (const char* family : {"415", "418", "419", "430", "432"})
    if (base == std::string(family) + "-10" || base == std::string(family) + "-20") return 3.6;
  return std::nullopt;
}

// ------------------------------------------------------------------ what each sign shows

using Lines = std::vector<std::string>;

/** "7.5" → "7,5" (the comma of German plates) */
std::string de(const std::string& v) {
  std::string out = v;
  const size_t dot = out.find('.');
  if (dot != std::string::npos) out[dot] = ',';
  return out;
}

/** a value with its unit: "150" → "150 m"; "1 km" stays */
std::string withUnit(const std::string& v, const char* unit) {
  // /[a-z]/i.test(v)
  for (const char c : v)
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) return v;
  return de(v) + " " + unit;
}

/** The panels with words, by their number (VzKat 2017; the older number where only that one is in use). */
const std::unordered_map<std::string, Lines> WORDS = {
    {"1006-31", {"Unfallgefahr"}},
    {"1007-30", {"Ölspur"}},
    {"1007-31", {"Rauch"}},
    {"1007-32", {"Rollsplitt"}},
    {"1007-33", {"Baustellen-", "ausfahrt"}},
    {"1007-34", {"Straßen-", "schäden"}},
    {"1007-35", {"Verschmutzte", "Fahrbahn"}},
    {"1007-36", {"Spreng-", "arbeiten"}},
    {"1007-37", {"Ausfahrt"}},
    {"1007-38", {"Baustellen-", "verkehr"}},
    {"1007-39", {"fehlende", "Fahrbahn-", "markierung"}},
    {"1007-50", {"Unfall"}},
    {"1007-51", {"Hochwasser"}},
    {"1007-52", {"neuer", "Fahrbahnbelag"}},
    {"1007-53", {"Spurrinnen"}},
    {"1007-54", {"Linksabbieger"}},
    {"1007-55", {"Skiabfahrt", "kreuzt"}},
    {"1007-56", {"Skiwanderweg", "kreuzt"}},
    {"1007-57", {"Kuppe"}},
    {"1007-58", {"Polizei-", "kontrolle"}},
    {"1007-59", {"Ende", "Seitenstreifen", "in 200 m"}},
    {"1007-60", {"Seitenstreifen", "nicht befahrbar"}},
    {"1007-61", {"Nebel"}},
    {"1007-62", {"Zufahrt"}},
    {"1008-31", {"Verkehrsführung", "geändert"}},
    {"1008-32", {"Industriegebiet", "Schienenfahrzeuge", "haben Vorrang"}},
    {"1008-33", {"Hafengebiet", "Schienenfahrzeuge", "haben Vorrang"}},
    {"1010-70", {"Carsharing"}},
    {"1012-33", {"keine Mofas"}},
    {"1012-35", {"bei Rot", "hier halten"}},
    {"1012-36", {"Lärmschutz"}},
    {"1012-37", {"Zufluss-", "regelung"}},
    {"1012-38", {"Nebenstrecke"}},
    {"1012-50", {"Schule"}},
    {"1012-51", {"Kindergarten"}},
    {"1012-52", {"Altenheim"}},
    {"1012-53", {"Krankenhaus"}},
    {"1012-54", {"Seniorenheim"}},
    {"1013-50", {"Seitenstreifen", "befahren"}},
    {"1013-51", {"Seitenstreifen", "räumen"}},
    {"1020-13", {"Inline-Skaten und", "Rollschuhfahren", "frei"}},
    {"1020-14", {"Wintersport", "frei"}},
    {"1020-31", {"Anlieger oder", "Parken frei"}},
    {"1022-13", {"E-Bikes frei"}},
    {"1022-16", {"Elektrokleinst-", "fahrzeuge frei"}},
    {"1024-20", {"Elektro-", "fahrzeuge frei"}},
    {"1024-21", {"Carsharing-", "fahrzeuge frei"}},
    {"1024-22", {"mehrfach besetzte", "Pkw frei"}},
    {"1026-30", {"Taxi frei"}},
    {"1026-31", {"Kraftomnibusse im", "Gelegenheits-", "verkehr frei"}},
    {"1026-32", {"Linienverkehr", "frei"}},
    {"1026-33", {"Einsatz-", "fahrzeuge frei"}},
    {"1026-34", {"Kranken-", "fahrzeuge frei"}},
    {"1026-35", {"Lieferverkehr", "frei"}},
    {"1026-36", {"Landwirtschaft-", "licher Verkehr", "frei"}},
    {"1026-37", {"Forstwirtschaft-", "licher Verkehr", "frei"}},
    {"1026-38", {"Land- und forst-", "wirtschaftlicher", "Verkehr frei"}},
    {"1026-39", {"Betriebs- und", "Versorgungsdienst", "frei"}},
    {"1026-60", {"Elektrofahrzeuge", "während des Lade-", "vorgangs frei"}},
    {"1026-61", {"Elektro-", "fahrzeuge frei"}},
    {"1026-62", {"Gülletransport", "frei"}},
    {"1026-63", {"E-Bikes frei"}},
    {"1028-30", {"Baustellen-", "fahrzeuge frei"}},
    {"1028-31", {"bis Baustelle", "frei"}},
    {"1028-32", {"Anlieger bis", "Baustelle frei"}},
    {"1028-34", {"Fährbenutzer", "frei"}},
    {"1040-32", {"2 Std."}},
    {"1040-33", {"Parken mit", "Parkscheibe", "2 Std."}},
    {"1042-30", {"werktags"}},
    {"1042-31", {"werktags", "18–19 h"}},
    {"1042-32", {"werktags", "8.30–11.30 h", "16–18 h"}},
    {"1042-34", {"Di, Do, Fr", "16–18 h"}},
    {"1042-35", {"6–22 h", "an Sonn- und", "Feiertagen"}},
    {"1042-36", {"Schulbus", "Mo–Fr", "7–8.30 h, 13–16 h"}},
    {"1042-37", {"Parken", "Sa und So", "erlaubt"}},
    {"1042-38", {"werktags", "außer samstags"}},
    {"1042-51", {"Sa und So"}},
    {"1042-52", {"Sa, So und", "an Feiertagen"}},
    {"1044-30", {"Bewohner mit", "Parkausweis", "Nr. … frei"}},
    {"1048-14", {"nur Sattel-", "kraftfahrzeuge"}},
    {"1048-15", {"nur Sattelkraft-", "fahrzeuge und Züge"}},
    {"1048-18", {"nur Schienenbahn"}},
    {"1049-12", {"nur militärische", "Kettenfahrzeuge"}},
    {"1050-30", {"Taxi"}},
    {"1050-32", {"Elektrofahrzeuge", "während des", "Ladevorgangs"}},
    {"1050-33", {"Elektrofahrzeuge"}},
    {"1052-33", {"nur mit", "Parkschein"}},
    {"1052-34", {"gebühren-", "pflichtig"}},
    {"1052-37", {"Haltverbot auch", "auf dem", "Seitenstreifen"}},
    {"1052-38", {"schlechter", "Fahrbahnrand"}},
    {"1052-39", {"auf dem", "Seitenstreifen"}},
    {"1053-30", {"Parken in", "gekennzeichneten", "Flächen erlaubt"}},
    {"1053-31", {"mit Parkschein"}},
    {"1053-32", {"gebühren-", "pflichtig"}},
    {"1053-34", {"auf dem", "Seitenstreifen"}},
    {"1053-36", {"Durchgangs-", "verkehr"}},
    {"1053-38", {"Durchgangs-", "verkehr"}},
    {"1053-52", {"nur innerhalb", "gekennzeichneter", "Parkflächen"}},
    {"1053-53", {"Parken mit Park-", "schein in gekenn-", "zeichneten Flächen"}},
    {"1053-54", {"während des", "Ladevorgangs"}},
    {"1060-30", {"Streugut"}},
    {"1060-31", {"Haltverbot auch", "auf dem", "Seitenstreifen"}},
    {"1060-32", {"auch Kraftomnibusse", "und Pkw", "mit Anhänger"}},
    {"1060-34", {"Haltverbot auch", "auf dem Seiten-", "streifen links"}},
};

/** Panels that show a value with words around it: the lines, given the value ('' where the map has none). */
const std::unordered_map<std::string, Lines (*)(const std::string& v)> VALUED = {
    {"1001-30", [](const std::string& v) -> Lines { return {"auf " + withUnit(orElse(v, "…"), "m")}; }},
    {"1001-31", [](const std::string& v) -> Lines { return {"auf " + withUnit(orElse(v, "…"), "km")}; }},
    {"1001-32", [](const std::string& v) -> Lines { return {"noch " + withUnit(orElse(v, "…"), "m")}; }},
    {"1001-33", [](const std::string& v) -> Lines { return {"noch " + withUnit(orElse(v, "…"), "km")}; }},
    {"1004-30", [](const std::string& v) -> Lines { return {withUnit(orElse(v, "100"), "m")}; }},
    {"1004-31", [](const std::string& v) -> Lines { return {withUnit(orElse(v, "…"), "km")}; }},
    {"1004-32", [](const std::string& v) -> Lines { return {withUnit(orElse(v, "200"), "m")}; }},
    {"1004-33", [](const std::string& v) -> Lines { return {withUnit(orElse(v, "400"), "m")}; }},
    {"1004-34", [](const std::string& v) -> Lines { return {withUnit(orElse(v, "600"), "m")}; }},
    {"1004-35", [](const std::string& v) -> Lines { return {withUnit(orElse(v, "2"), "km")}; }},
    {"1005-30", [](const std::string& v) -> Lines { return {"Reißverschluss", "erst in " + withUnit(orElse(v, "200"), "m")}; }},
    {"1005-31", [](const std::string& v) -> Lines { return {"Ende in " + withUnit(orElse(v, "…"), "m")}; }},
    {"1012-34", [](const std::string& v) -> Lines { return {"Grüne Welle", "bei " + orElse(v, "50") + " km/h"}; }},
    {"1013-52", [](const std::string& v) -> Lines { return {"Ende in " + withUnit(orElse(v, "…"), "m")}; }},
    {"1020-32", [](const std::string& v) -> Lines { return {"Bewohner mit", "Parkausweis", "Nr. " + orElse(v, "…") + " frei"}; }},
    {"1028-33", [](const std::string& v) -> Lines { return {"Zufahrt bis", orElse(v, "…"), "frei"}; }},
    {"1040-34", [](const std::string& v) -> Lines { return {"ab " + orElse(v, "…") + " h"}; }},
    {"1050-31", [](const std::string& v) -> Lines { return {orElse(v, "…") + " Taxen"}; }},
    {"1052-35", [](const std::string& v) -> Lines { return {withUnit(orElse(v, "7.5"), "t")}; }},
    {"1053-33", [](const std::string& v) -> Lines { return {withUnit(orElse(v, "7.5"), "t")}; }},
    {"1053-37", [](const std::string& v) -> Lines { return {withUnit(orElse(v, "12"), "t")}; }},
    {"1060-33", [](const std::string& v) -> Lines { return {withUnit(orElse(v, "2.8"), "t")}; }},
};

/** Panels with a pictogram (and words beside it). */
struct Pictured {
  Glyph glyph;
  Lines words = {};
  /** ('': none) */
  std::string before = {};
  bool flip = false;
};
const std::unordered_map<std::string, Pictured> PICTURED = {
    {"1010-50", {.glyph = car}},
    {"1010-51", {.glyph = truck}},
    {"1010-53", {.glyph = person}},
    {"1010-54", {.glyph = rider}},
    {"1010-55", {.glyph = cow}},
    {"1010-56", {.glyph = tram}},
    {"1010-57", {.glyph = bus}},
    {"1010-59", {.glyph = trailerCar}},
    {"1010-60", {.glyph = trailerTruck}},
    {"1010-61", {.glyph = tractor}},
    {"1010-62", {.glyph = motorbike}},
    {"1010-63", {.glyph = moped}},
    {"1010-64", {.glyph = horse}},
    {"1010-65", {.glyph = bike, .words = {"E"}}},
    {"1010-66", {.glyph = car, .words = {"E"}}},
    {"1010-67", {.glyph = camper}},
    {"1010-68", {.glyph = scooter}},
    {"1010-69", {.glyph = cargoBike}},
    {"1010-71", {.glyph = car, .words = {"2+"}}},
    {"1010-72", {.glyph = motorbike, .words = {"+ Pkw"}}},
    {"1020-11", {.glyph = wheelchair, .words = {"mit Parkausweis", "Nr. … frei"}}},
    {"1022-11", {.glyph = moped, .words = {"frei"}}},
    {"1022-12", {.glyph = motorbike, .words = {"frei"}}},
    {"1022-14", {.glyph = moped, .words = {"und Rad", "frei"}}},
    {"1022-15", {.glyph = moped, .words = {"und E-Bikes", "frei"}}},
    {"1022-17", {.glyph = cargoBike, .words = {"frei"}}},
    {"1024-11", {.glyph = trailerCar, .words = {"frei"}}},
    {"1024-12", {.glyph = truck, .words = {"frei"}}},
    {"1024-13", {.glyph = trailerTruck, .words = {"frei"}}},
    {"1024-14", {.glyph = bus, .words = {"frei"}}},
    {"1024-15", {.glyph = tram, .words = {"frei"}}},
    {"1024-16", {.glyph = tram, .words = {"frei"}}},
    {"1024-17", {.glyph = tractor, .words = {"frei"}}},
    {"1024-18", {.glyph = horse, .words = {"frei"}}},
    {"1024-19", {.glyph = camper, .words = {"bis 7,5 t", "frei"}}},
    {"1044-10", {.glyph = wheelchair}},
    {"1044-11", {.glyph = wheelchair, .words = {"mit Parkausweis", "Nr. …"}}},
    {"1044-12", {.glyph = wheelchair}},
    {"1046-11", {.glyph = moped, .before = "nur"}},
    {"1046-12", {.glyph = motorbike, .before = "nur"}},
    {"1048-10", {.glyph = car, .before = "nur"}},
    {"1048-11", {.glyph = trailerCar, .before = "nur"}},
    {"1048-13", {.glyph = trailerTruck, .before = "nur"}},
    {"1048-16", {.glyph = bus, .before = "nur"}},
    {"1048-17", {.glyph = camper, .before = "nur"}},
    {"1048-19", {.glyph = tram, .before = "nur"}},
    {"1048-20", {.glyph = trailerCar, .words = {"und Lkw"}, .before = "nur"}},
    {"1049-10", {.glyph = tractor, .before = "nur"}},
    {"1049-11", {.glyph = tractor, .words = {"darf überholt", "werden"}}},
    {"1049-13", {.glyph = truck, .words = {"Bus, Pkw", "mit Anhänger"}, .before = "nur"}},
    {"1052-30", {.glyph = hazardPlate}},
    {"1052-31", {.glyph = drops}},
};

/** Prohibitions for one kind of road user: the red ring round a pictogram. */
const std::unordered_map<std::string, Glyph> BANNED = {
    {"256", moped},
    {"257-50", moped},
    {"257-51", rider},
    {"257-52", horse},
    {"257-53", cow},
    {"257-54", bus},
    {"257-55", car},
    {"257-56", trailerCar},
    {"257-57", trailerTruck},
    {"257-58", tractor},
    {"257-59", scooter},
    {"258", rider},
    {"261", hazardPlate},
    {"269", drops},
};

/** Danger signs with a pictogram: the triangle round it (the -20 numbers face the other way). */
struct Danger {
  Glyph glyph;
  bool flip = false;
};
const std::unordered_map<std::string, Danger> DANGER = {
    {"133-20", {.glyph = person, .flip = true}},
    {"136-20", {.glyph = children, .flip = true}},
    {"138-20", {.glyph = bike, .flip = true}},
    {"140-10", {.glyph = cow}},
    {"140-20", {.glyph = cow, .flip = true}},
    {"142-20", {.glyph = deer, .flip = true}},
    {"144-10", {.glyph = plane}},
    {"144-20", {.glyph = plane, .flip = true}},
};

/** Codes drawn on a panel of 600 × 330 (one or two lines) – or taller, 600 × 450 / 600 × 600, for more lines. */
std::optional<Lines> panelLinesOf(const std::string& base, const std::string& arg) {
  if (startsWith(base, "1040-") || startsWith(base, "1042-")) {
    if (!arg.empty()) {
      const std::optional<TimeWindow> w = parseTimeWindow(arg);
      Lines lines = w ? windowLines(*w) : Lines{arg};
      if (base == "1040-35") lines.insert(lines.begin(), "Lärmschutz");
      else if (base == "1040-36" || base == "1042-53") lines.insert(lines.begin(), "Schulweg");
      return lines;
    }
    if (base == "1040-35") return Lines{"Lärmschutz"};
    if (base == "1040-36" || base == "1042-53") return Lines{"Schulweg"};
  }
  const auto v = VALUED.find(base);
  if (v != VALUED.end()) return v->second(arg);
  const auto words = WORDS.find(base);
  if (words != WORDS.end()) return words->second;
  return std::nullopt;
}

/** width / height of a panel with so many lines */
double panelAspect(size_t lines) { return lines <= 2 ? 600.0 / 330 : lines == 3 ? 600.0 / 450 : 1; }

/** What drawSignArt draws (true: this file knows the sign); the state of `g` is kept and put back around it. */
bool draw(G g, const std::string& base, const std::string& arg, double x, double y, double w, double h) {
  const double cx = x + w / 2;
  const double cy = y + h / 2;
  const double r = jsMin(w, h) / 2;
  // ---- panels with words, values, times
  const std::optional<Lines> lines = panelLinesOf(base, arg);
  if (lines) {
    panel(g, x, y, w, h);
    panelLines(g, *lines, x, y, w, h);
    return true;
  }
  const auto pic = PICTURED.find(base);
  if (pic != PICTURED.end()) {
    panel(g, x, y, w, h);
    const Lines& words = pic->second.words;
    if (!pic->second.before.empty()) {
      // "nur" and the pictogram, what else is meant beneath
      const double hh = words.size() > 0 ? 0.56 : 0.78;
      text(g, pic->second.before, x + w * 0.2, y + h * (0.1 + hh / 2), w * 0.3, h * jsMin(0.42, hh * 0.6));
      glyphIn(g, pic->second.glyph, x + w * 0.36, y + h * 0.1, w * 0.5, h * hh);
      if (words.size() > 0) text(g, join(words, " "), cx, y + h * 0.82, w * 0.86, h * 0.2);
    } else if (words.size() == 0) {
      glyphIn(g, pic->second.glyph, x + w * 0.15, y + h * 0.1, w * 0.7, h * 0.8, BLACK, pic->second.flip);
    } else if (words.size() == 1 && jsLength(words[0]) <= 6) {
      glyphIn(g, pic->second.glyph, x + w * 0.06, y + h * 0.1, w * 0.5, h * 0.8);
      text(g, words[0], x + w * 0.76, cy, w * 0.4, h * 0.36);
    } else {
      glyphIn(g, pic->second.glyph, x + w * 0.2, y + h * 0.06, w * 0.6, h * 0.46);
      for (size_t i = 0; i < words.size(); i++)
        text(g, words[i], cx, y + h * (0.62 + (0.3 * static_cast<double>(i)) / jsMax(1, static_cast<double>(words.size()) - 0.5)), w * 0.86, h * 0.17);
    }
    return true;
  }
  // ---- prohibitions with a pictogram
  const auto banned = BANNED.find(base);
  if (banned != BANNED.end()) {
    round(g, cx, cy, r - 1, Ring::Ban);
    glyphIn(g, banned->second, cx - r * 0.62, cy - r * 0.62, r * 1.24, r * 1.24);
    return true;
  }
  const auto danger = DANGER.find(base);
  if (danger != DANGER.end()) {
    triangle(g, x, y, w, h);
    glyphIn(g, danger->second.glyph, x + w * 0.3, y + h * 0.36, w * 0.4, h * 0.46, BLACK, danger->second.flip);
    return true;
  }
  // ---- gradients (108 down, 110 up): the slope and its percentage
  // /^(108|110)-(\d+)$/
  if (numbered(base, "108-") || numbered(base, "110-")) {
    const std::string grade1 = base.substr(0, 3);
    const std::string grade2 = base.substr(4);
    triangle(g, x, y, w, h);
    g.fillStyle(BLACK);
    const bool up = grade1 == "110";
    g.beginPath();
    g.moveTo(x + w * 0.3, y + h * 0.78);
    g.lineTo(x + w * 0.7, y + h * 0.78);
    g.lineTo(up ? x + w * 0.7 : x + w * 0.3, y + h * 0.56);
    g.closePath();
    g.fill();
    text(g, grade2 + " %", cx + (up ? -w * 0.07 : w * 0.07), y + h * 0.5, w * 0.24, h * 0.13);
    return true;
  }
  if (base == "117-10" || base == "117-20") {
    // side wind: a windsock
    triangle(g, x, y, w, h);
    g.save();
    if (base == "117-20") {
      g.translate(2 * cx, 0);
      g.scale(-1, 1);
    }
    g.fillStyle(BLACK);
    g.fillRect(x + w * 0.36, y + h * 0.42, w * 0.03, h * 0.38);
    poly(g, {x + w * 0.39, y + h * 0.43, x + w * 0.66, y + h * 0.5, x + w * 0.66, y + h * 0.56, x + w * 0.39, y + h * 0.6});
    g.restore();
    return true;
  }
  // ---- mandatory signs and others in a ring
  if (base == "238") {
    round(g, cx, cy, r - 1, Ring::Blue);
    glyphIn(g, rider, cx - r * 0.6, cy - r * 0.6, r * 1.2, r * 1.2, WHITE);
    return true;
  }
  if (base == "268") {
    // snow chains: a tyre with its chain
    round(g, cx, cy, r - 1, Ring::Blue);
    g.strokeStyle(WHITE);
    g.lineWidth(r * 0.12);
    g.beginPath();
    g.arc(cx, cy, r * 0.48, 0, PI * 2);
    g.stroke();
    for (int k = 0; k < 8; k++) {
      const double a = (k * PI) / 4;
      line(g, r * 0.06, {cx + std::cos(a) * r * 0.3, cy + std::sin(a) * r * 0.3, cx + std::cos(a) * r * 0.66, cy + std::sin(a) * r * 0.66});
    }
    return true;
  }
  // /^275(-\d+)?$/, /^279(-\d+)?$/
  if (base == "275" || numbered(base, "275-") || base == "279" || numbered(base, "279-")) {
    // minimum speed (and its end)
    round(g, cx, cy, r - 1, Ring::Blue);
    // arg || base.split('-')[1] || '30'
    const std::vector<std::string> parts = split(base, "-");
    text(g, !arg.empty() ? arg : parts.size() > 1 && !parts[1].empty() ? parts[1] : "30", cx, cy + r * 0.04, r * 1.3, r * 0.9, WHITE);
    if (startsWith(base, "279")) {
      g.strokeStyle(RED);
      line(g, r * 0.14, {cx - r * 0.66, cy + r * 0.66, cx + r * 0.66, cy - r * 0.66});
    }
    return true;
  }
  if (oneOf(base, {"262", "263", "264", "265", "266"})) {
    round(g, cx, cy, r - 1, Ring::Ban);
    const char* unit = base == "262" || base == "263" ? "t" : "m";
    const std::string v = withUnit(orElse(arg, "…"), unit);
    g.fillStyle(BLACK);
    if (base == "264") {
      // the width between two arrowheads
      poly(g, {cx - r * 0.62, cy, cx - r * 0.42, cy - r * 0.16, cx - r * 0.42, cy + r * 0.16});
      poly(g, {cx + r * 0.62, cy, cx + r * 0.42, cy - r * 0.16, cx + r * 0.42, cy + r * 0.16});
      text(g, v, cx, cy, r * 0.8, r * 0.42);
    } else if (base == "265") {
      poly(g, {cx, cy - r * 0.64, cx - r * 0.18, cy - r * 0.42, cx + r * 0.18, cy - r * 0.42});
      poly(g, {cx, cy + r * 0.64, cx - r * 0.18, cy + r * 0.42, cx + r * 0.18, cy + r * 0.42});
      text(g, v, cx, cy, r * 1.1, r * 0.42);
    } else if (base == "266") {
      glyphIn(g, truck, cx - r * 0.5, cy - r * 0.62, r, r * 0.7);
      text(g, v, cx, cy + r * 0.35, r * 1.1, r * 0.36);
    } else if (base == "263") {
      text(g, v, cx, cy - r * 0.12, r * 1.1, r * 0.42);
      // the axle beneath
      g.fillRect(cx - r * 0.45, cy + r * 0.28, r * 0.9, r * 0.08);
      wheel(g, cx - r * 0.38, cy + r * 0.38, r * 0.12);
      wheel(g, cx + r * 0.38, cy + r * 0.38, r * 0.12);
    } else text(g, v, cx, cy, r * 1.2, r * 0.5);
    return true;
  }
  if (base == "273") {
    // keep the distance: two cars and the metres between them
    round(g, cx, cy, r - 1, Ring::Ban);
    glyphIn(g, car, cx - r * 0.66, cy - r * 0.46, r * 0.56, r * 0.5);
    glyphIn(g, car, cx + r * 0.1, cy - r * 0.46, r * 0.56, r * 0.5);
    text(g, orElse(arg, "70") + " m", cx, cy + r * 0.3, r * 1.0, r * 0.36);
    return true;
  }
  if (base == "277.1") {
    // no overtaking of single-track vehicles
    round(g, cx, cy, r - 1, Ring::Ban);
    glyphIn(g, motorbike, cx - r * 0.66, cy - r * 0.4, r * 0.62, r * 0.62);
    glyphIn(g, car, cx + r * 0.02, cy - r * 0.4, r * 0.64, r * 0.62, RED);
    return true;
  }
  if (base == "270.1" || base == "270.2") {
    // the environmental zone: a panel with the ring and "Umwelt", "ZONE" beneath
    panel(g, x, y, w, h);
    const double rr = w * 0.32;
    round(g, cx, y + h * 0.36, rr, Ring::Ban);
    text(g, "Umwelt", cx, y + h * 0.36, rr * 1.4, rr * 0.4);
    text(g, "ZONE", cx, y + h * 0.8, w * 0.7, h * 0.14);
    if (base == "270.2") {
      g.strokeStyle("rgba(17,17,17,0.85)");
      line(g, w * 0.05, {x + w * 0.1, y + h * 0.92, x + w * 0.9, y + h * 0.08});
    }
    return true;
  }
  // ---- zones and guidance
  // /^(244|314)\.([1-4])$/
  if (base.size() == 5 && (startsWith(base, "244.") || startsWith(base, "314.")) && base[4] >= '1' && base[4] <= '4') {
    const std::string zone1 = base.substr(0, 3);
    const char zone2 = base[4];
    panel(g, x, y, w, h);
    if (zone1 == "244") {
      const double rr = w * 0.3;
      round(g, cx, y + h * 0.4, rr, Ring::Blue);
      glyphIn(g, bike, cx - rr * 0.7, y + h * 0.4 - rr * 0.7, rr * 1.4, rr * 1.4, WHITE);
    } else {
      blueSquare(g, x + w * 0.24, y + h * 0.1, w * 0.52, h * 0.52);
      text(g, "P", cx, y + h * 0.37, w * 0.4, h * 0.4, WHITE);
    }
    text(g, "ZONE", cx, y + h * 0.82, w * 0.7, h * 0.18);
    const bool ends = zone1 == "244" ? zone2 == '4' : zone2 == '2';
    if (ends) {
      g.strokeStyle("rgba(17,17,17,0.85)");
      line(g, w * 0.05, {x + w * 0.1, y + h * 0.92, x + w * 0.9, y + h * 0.08});
    }
    return true;
  }
  // /^357-5([0-2])$/
  if (base == "357-50" || base == "357-51" || base == "357-52") {
    // a dead end, open for cyclists (-50), people on foot (-51) or both (-52)
    blueSquare(g, x, y, w, h);
    g.fillStyle(WHITE);
    g.fillRect(x + w * 0.42, y + h * 0.36, w * 0.16, h * 0.54);
    g.fillStyle(RED);
    g.fillRect(x + w * 0.2, y + h * 0.2, w * 0.6, h * 0.16);
    const char k = base[5];
    if (k != '1') glyphIn(g, bike, x + w * 0.04, y + h * 0.04, w * 0.3, h * 0.3, WHITE);
    if (k != '0') glyphIn(g, person, x + w * 0.66, y + h * 0.02, w * 0.3, h * 0.3, WHITE);
    return true;
  }
  if (base == "354") {
    // water protection area: waves on white
    blueSquare(g, x, y, w, h);
    g.fillStyle(WHITE);
    g.fillRect(x + w * 0.16, y + h * 0.16, w * 0.68, h * 0.68);
    g.strokeStyle(BLUE);
    for (int k = 0; k < 3; k++) {
      g.lineWidth(h * 0.05);
      g.beginPath();
      const double yy = y + h * (0.38 + k * 0.14);
      g.moveTo(x + w * 0.22, yy);
      for (int i = 1; i <= 4; i++) g.quadraticCurveTo(x + w * (0.22 + (i - 0.5) * 0.14), yy + (i % 2 ? -1 : 1) * h * 0.07, x + w * (0.22 + i * 0.14), yy);
      g.stroke();
    }
    return true;
  }
  if (base == "356" || base == "358" || base == "363" || numbered(base, "365-")) {
    // a service sign: blue with a white square
    blueSquare(g, x, y, w, h);
    g.fillStyle(WHITE);
    g.fillRect(x + w * 0.16, y + h * 0.16, w * 0.68, h * 0.68);
    if (base == "358") {
      g.fillStyle(RED);
      g.fillRect(x + w * 0.42, y + h * 0.24, w * 0.16, h * 0.52);
      g.fillRect(x + w * 0.24, y + h * 0.42, w * 0.52, h * 0.16);
    } else if (base == "363") text(g, "POLIZEI", cx, cy, w * 0.6, h * 0.16);
    else if (base == "356") glyphIn(g, person, x + w * 0.22, y + h * 0.2, w * 0.56, h * 0.6);
    else glyphIn(g, car, x + w * 0.2, y + h * 0.2, w * 0.6, h * 0.6);
    return true;
  }
  // ---- detours: yellow boards
  // /^454-([12])0$/
  if (base == "454-10" || base == "454-20") {
    yellowBoard(g, x, y, w, h);
    const bool left = base[4] == '1';
    arrow(g, left ? x + w * 0.24 : x + w * 0.76, cy, h * 0.7, left ? -PI / 2 : PI / 2, BLACK);
    text(g, "U", left ? x + w * 0.66 : x + w * 0.34, cy, w * 0.3, h * 0.6);
    return true;
  }
  // /^455\.1-(\d)(\d)$/
  const bool announce = base.size() == 8 && startsWith(base, "455.1-") && isDigits(std::string_view(base).substr(6));
  if (announce || base == "457.1" || base == "457.2") {
    yellowBoard(g, x, y, w, h);
    text(g, base == "457.2" ? "Ende der" : "Umleitung", cx, y + h * (base == "457.2" ? 0.32 : 0.3), w * 0.84, h * 0.24);
    if (base == "457.2") text(g, "Umleitung", cx, y + h * 0.66, w * 0.84, h * 0.24);
    else if (announce) {
      const char d = base[6];
      const double angle = d == '1' ? -PI / 2 : d == '2' ? PI / 2 : 0;
      arrow(g, cx, y + h * 0.7, h * 0.42, angle, BLACK);
    } else text(g, "→", cx, y + h * 0.7, w * 0.6, h * 0.3);
    return true;
  }
  // ---- 2.2 (the world editor; not in 1.7.7): shields and boards with words of one's own
  if (const std::optional<double> guide = guideAspect(base)) {
    const std::vector<std::string> lines = guideLines(arg);
    const std::string first = lines.empty() ? std::string() : lines[0];
    if (base == "401") {
      // the number of a federal road: black on yellow
      yellowBoard(g, x, y, w, h);
      text(g, orElse(first, "7"), cx, cy, w * 0.8, h * 0.62);
    } else if (base == "405") {
      // the number of a motorway: white on a blue shield with six corners
      g.fillStyle(WHITE);
      poly(g, {x + w * 0.2, y, x + w * 0.8, y, x + w, cy, x + w * 0.8, y + h, x + w * 0.2, y + h, x, cy});
      g.fillStyle(BLUE);
      const double b = h * 0.06;
      poly(g, {x + w * 0.22, y + b, x + w * 0.78, y + b, x + w - b * 1.2, cy, x + w * 0.78, y + h - b, x + w * 0.22, y + h - b, x + b * 1.2, cy});
      text(g, orElse(first, "7"), cx, cy, w * 0.62, h * 0.58, WHITE);
    } else if (base == "406") {
      // the number of a motorway junction: blue on a white round-cornered plate with a blue edge
      board(g, x, y, w, h, BLUE, WHITE);
      text(g, orElse(first, "1"), cx, cy, w * 0.74, h * 0.6, BLUE);
    } else if (base == "410") {
      // a European route: white on green
      board(g, x, y, w, h, WHITE, GREEN);
      text(g, "E " + orElse(first, "45"), cx, cy, w * 0.84, h * 0.6, WHITE);
    } else if (base == "437") {
      // a street's name
      board(g, x, y, w, h, BLACK, WHITE);
      text(g, orElse(first, "Straße"), cx, cy, w * 0.9, h * 0.56);
    } else if (base == "385") {
      // a place's name on a green board (a hamlet, a river)
      board(g, x, y, w, h, YELLOW, GREEN);
      panelWords(g, lines.empty() ? std::vector<std::string>{"Ort"} : lines, x, y, w, h, YELLOW);
    } else if (base == "448" || base == "449") {
      // a board before a motorway's exit or fork: lines of white on blue
      board(g, x, y, w, h, WHITE, BLUE);
      panelWords(g, lines.empty() ? std::vector<std::string>{"Ausfahrt"} : lines, x, y, w, h, WHITE);
    } else {
      // a direction sign with a point: yellow (main roads), white (the town's own places), blue (to the motorway)
      const std::string family = base.substr(0, 3);
      const bool left = base.size() >= 5 && base[4] == '1';
      const char* back = family == "430" ? BLUE : family == "432" || family == "419" ? WHITE : YELLOW;
      const char* ink = family == "430" ? WHITE : BLACK;
      const double tip = h * 0.5;
      const auto shape = [&](double in) {
        if (left) poly(g, {x + in * 1.6, cy, x + tip, y + in, x + w - in, y + in, x + w - in, y + h - in, x + tip, y + h - in});
        else poly(g, {x + in, y + in, x + w - tip, y + in, x + w - in * 1.6, cy, x + w - tip, y + h - in, x + in, y + h - in});
      };
      g.fillStyle(family == "430" ? WHITE : BLACK);
      shape(0);
      g.fillStyle(back);
      shape(h * 0.07);
      const double tx = left ? x + tip + (w - tip) / 2 : x + (w - tip) / 2;
      if (lines.size() > 1) {
        text(g, lines[0], tx, y + h * 0.34, (w - tip) * 0.86, h * 0.36, ink);
        text(g, lines[1], tx, y + h * 0.7, (w - tip) * 0.86, h * 0.24, ink, "normal");
      } else text(g, orElse(first, "Ort"), tx, cy, (w - tip) * 0.86, h * 0.5, ink);
    }
    return true;
  }
  // ---- beacons and barriers
  // (the stripes fall towards the side traffic passes: -1x to the left, -2x to the right)
  // /^605-(\d)\d*$/
  if (numbered(base, "605-")) {
    stripes(g, x, y, w, h, base[4] == '1' ? -1 : 1, 7);
    return true;
  }
  // /^626-(\d)\d*$/
  const bool plate = numbered(base, "626-");
  if (plate || base == "600") {
    stripes(g, x, y, w, h, plate && base[4] == '1' ? -1 : 1, 9);
    return true;
  }
  return false;
}

}  // namespace

std::pair<std::string, std::string> splitCode(const std::string& code) {
  const size_t i = code.find(':');
  return i == std::string::npos ? std::pair<std::string, std::string>{code, ""} : std::pair<std::string, std::string>{code.substr(0, i), code.substr(i + 1)};
}

std::optional<double> artAspect(const std::string& code) {
  const auto [base, arg] = splitCode(code);
  const std::optional<Lines> lines = panelLinesOf(base, arg);
  if (lines) return panelAspect(lines->size());
  const auto pic = PICTURED.find(base);
  if (pic != PICTURED.end()) return panelAspect(pic->second.words.size() > 1 ? 3 : 1);
  const bool danger = DANGER.count(base) > 0;
  if (BANNED.count(base) > 0 || danger) return danger ? 847.0 / 744 : 1;
  if (numbered(base, "108-") || numbered(base, "110-") || base == "117-10" || base == "117-20") return 847.0 / 744;
  // … || /^27[59](-\d+)?$/
  if (oneOf(base, {"238", "262", "263", "264", "265", "266", "268", "273", "277.1"}) || base == "275" || base == "279" || numbered(base, "275-") ||
      numbered(base, "279-"))
    return 1;
  if (base == "270.1" || base == "270.2") return 600.0 / 750;
  // /^244\.[34]$/, /^314\.[12]$/
  if (base == "244.3" || base == "244.4" || base == "314.1" || base == "314.2") return 1;
  // /^357-5[0-2]$/ … /^365-\d+$/
  if (base == "357-50" || base == "357-51" || base == "357-52" || base == "354" || base == "356" || base == "358" || base == "363" || numbered(base, "365-")) return 1;
  // /^454-[12]0$/
  if (base == "454-10" || base == "454-20") return 2;
  // /^455\.1-\d+$/
  if (numbered(base, "455.1-") || base == "457.1" || base == "457.2") return 1.6;
  if (numbered(base, "605-")) return 0.25;
  if (numbered(base, "626-") || base == "600") return 4;
  if (const std::optional<double> guide = guideAspect(base)) return guide;
  return std::nullopt;
}

std::vector<SignArtInfo> signArtList() {
  std::vector<SignArtInfo> out;
  const auto joined = [](const Lines& lines) {
    std::string words;
    for (const std::string& l : lines) {
      // ("Baustellen-" + "ausfahrt": one word again)
      if (!words.empty() && words.back() == '-' && !l.empty() && l[0] >= 'a' && l[0] <= 'z') words.pop_back();
      else if (!words.empty()) words += ' ';
      words += l;
    }
    return words;
  };
  for (const auto& [code, lines] : WORDS) out.push_back({code, joined(lines), SignArtValue::None});
  for (const auto& [code, make] : VALUED) out.push_back({code, joined(make("")), startsWith(code, "104") ? SignArtValue::Time : SignArtValue::Number});
  for (const auto& [code, pic] : PICTURED) out.push_back({code, joined(pic.words), SignArtValue::None});
  for (const auto& [code, glyph] : BANNED) out.push_back({code, "", SignArtValue::None});
  for (const auto& [code, danger] : DANGER) out.push_back({code, "", SignArtValue::None});
  for (const char* code : {"262", "263", "264", "265", "266", "273"}) out.push_back({code, "", SignArtValue::Number});
  for (const char* code : {"238", "268", "277.1", "270.1", "270.2", "244.3", "244.4", "314.1", "314.2", "354", "356", "357-50", "357-51", "357-52", "358", "363", "454-10", "454-20", "457.1", "457.2", "600",
                           "605-10", "605-20", "626-10", "626-20"})
    out.push_back({code, "", SignArtValue::None});
  for (const char* code : {"401", "405", "406", "410", "437", "385", "448", "449", "415-10", "415-20", "418-10", "418-20", "419-10", "419-20", "430-10", "430-20", "432-10", "432-20"})
    out.push_back({code, "", SignArtValue::Text});
  std::sort(out.begin(), out.end(), [](const SignArtInfo& a, const SignArtInfo& b) { return a.code < b.code; });
  return out;
}

bool drawSignArt(const Ctx2D& g, const std::string& code, double x, double y, double w, double h) {
  const auto [base, arg] = splitCode(code);
  bool known = false;
  g.save();
  try {
    known = draw(g, base, arg, x, y, w, h);
  } catch (...) {
    // (a canvas that cannot do something: the simple drawing of render/signs instead)
    known = false;
  }
  g.restore();
  return known;
}

bool hasCountrySignArt(const std::string& code, const CountrySignStyle& style) {
  const auto [base, arg] = splitCode(code);
  if (base == "border") return true;
  if (base == "310" || base == "311") return true;
  if (base == "350" || base == "350-10" || base == "350-20") return true;
  if (base == "325.1" || base == "325.2") return true;
  if (base == "330.1" || base == "330.2" || base == "331.1" || base == "331.2") return true;
  if (isCountryWarningCode(base)) return true;
  if (base == "205" || base == "206" || base == "306" || base == "307" || base == "267" || base == "314") return true;
  if (startsWith(base, "274-") || startsWith(base, "274.") || startsWith(base, "290")) return true;
  if (base == "401" || base == "405" || base == "448" || base == "449") return true;
  if (startsWith(base, "415-") || startsWith(base, "418-") || startsWith(base, "419-") || startsWith(base, "430-") || startsWith(base, "432-")) return true;
  (void)arg;
  (void)style;
  return false;
}

std::optional<double> artAspectForCountry(const std::string& code, const CountrySignStyle& style) {
  const auto [base, arg] = splitCode(code);
  if (base == "border") return 1.55;
  if (base == "310" || base == "311") return style.family == CountrySignFamily::Polish ? 1.35 : 1.5;
  if (base == "350" || base == "350-10" || base == "350-20") return 1.0;
  if (base == "325.1" || base == "325.2") return 1.45;
  if (base == "330.1" || base == "330.2" || base == "331.1" || base == "331.2") return 1.0;
  if (isCountryWarningCode(base)) {
    if (style.warningDiamond) return 1.0;
    if (style.neonChildrenBorder && (startsWith(base, "133-") || startsWith(base, "136-"))) return 1.0;
    return 847.0 / 744.0;
  }
  if (base == "205") {
    return (style.yieldText[0] != '\0' && !style.yieldTextInside) ? 0.90 : 1.14;
  }
  if (base == "206" || base == "306" || base == "307" || base == "267" || base == "314") return 1.0;
  if (startsWith(base, "274-")) {
    if (style.speedRectangular) return 0.78;
    const double numKmh = jsNumber(base.substr(4), false);
    if (style.speedShowRappel && (arg == "rappel" || numKmh >= 70.0)) return 0.78;
    return 1.0;
  }
  if (startsWith(base, "274.") || startsWith(base, "290")) return 0.85;
  return artAspect(code);
}

bool drawSignArtForCountry(const Ctx2D& g, const std::string& code, double x, double y, double w, double h, const CountrySignStyle& style) {
  const auto [base, arg] = splitCode(code);
  bool known = false;
  g.save();
  try {
    known = drawStyled(g, base, arg, x, y, w, h, style);
    if (!known) known = draw(g, base, arg, x, y, w, h);
  } catch (...) {
    known = false;
  }
  g.restore();
  return known;
}

bool drawSignArtForCountry(const Ctx2D& g, const std::string& code, double x, double y, double w, double h, std::string_view countryIso) {
  return drawSignArtForCountry(g, code, x, y, w, h, countryRulesFor(countryIso).signStyle);
}

}  // namespace fs
