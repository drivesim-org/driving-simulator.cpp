// SPDX-License-Identifier: AGPL-3.0-only
// The port's own (see tramdesk.h); drawn as render/instruments.cpp draws the car's cluster.
#include "render/tramdesk.h"

#include <cmath>
#include <functional>
#include <string>

#include "core/js.h"

namespace fs {

namespace {

const int W = 768;
const int H = 256;
const std::string FONT = "\"DIN Alternate\", \"Bahnschrift\", \"Roboto Condensed\", \"Arial Narrow\", \"Helvetica Neue\", Arial, sans-serif";
/** the two dials: the controller left, the speedometer right (where the car's rev counter and speedometer are) */
const double DIAL_R = 116;
const double LEFT_X = 150;
const double RIGHT_X = W - 150;
const double DIAL_Y = 128;

}  // namespace

std::string tramNotch(double lever, bool emergency, bool reverseGear) {
  if (emergency) return "!";
  if (reverseGear) {
    if (lever > 0.02) return "R+" + jsStr(jsRound(lever * 100));
    if (lever < -0.02) return "R−" + jsStr(jsRound(-lever * 100));
    return "R";
  }
  return lever > 0.02 ? "+" + jsStr(jsRound(lever * 100)) : lever < -0.02 ? "−" + jsStr(jsRound(-lever * 100)) : "0";
}

TramDesk::TramDesk() : canvas(W, H), face(W, H) {
  ctx_ = canvas.getContext2D();
  drawFace();
  // never a blank desk: until the first update it shows the dials
  ctx_.drawImage(face, 0, 0);
  texture = canvasTexture(canvas);
  texture->srgb = true;
  texture->anisotropy = 4;
}

void TramDesk::drawFace() {
  const Ctx2D c = face.getContext2D();
  c.fillStyle("#07090b");
  c.fillRect(0, 0, W, H);
  const double a0 = PI * 0.75;
  const double span = PI * 1.5;
  /** a round dial from `lo` to `hi`, its scale coloured by `colour` */
  const auto dial = [&](double cx, double lo, double hi, double major, double minor, const std::function<std::string(double)>& label, const std::string& unit,
                        const std::function<std::string(double)>& colour) {
    const double r = DIAL_R, cy = DIAL_Y;
    c.beginPath();
    c.arc(cx, cy, r, 0, PI * 2);
    c.fillStyle("#101418");
    c.fill();
    c.lineWidth(3);
    c.strokeStyle("#3a4047");
    c.stroke();
    const int steps = static_cast<int>(std::lround((hi - lo) / minor));
    for (int i = 0; i <= steps; i++) {
      const double v = lo + i * minor;
      const double a = a0 + ((v - lo) / (hi - lo)) * span;
      const bool isMajor = std::fabs(v / major - jsRound(v / major)) < 1e-6;
      const double r0 = r * (isMajor ? 0.8 : 0.87);
      c.beginPath();
      c.moveTo(cx + std::cos(a) * r0, cy + std::sin(a) * r0);
      c.lineTo(cx + std::cos(a) * r * 0.94, cy + std::sin(a) * r * 0.94);
      c.lineWidth(isMajor ? 3.2 : 1.6);
      c.strokeStyle(colour(v));
      c.stroke();
      if (isMajor) {
        c.fillStyle(colour(v));
        c.font("600 " + jsStr(jsRound(r * 0.17)) + "px " + FONT);
        c.textAlign("center");
        c.textBaseline("middle");
        c.fillText(label(v), cx + std::cos(a) * r * 0.65, cy + std::sin(a) * r * 0.65);
      }
    }
    c.fillStyle("#9aa3ab");
    c.font("500 " + jsStr(jsRound(r * 0.13)) + "px " + FONT);
    c.textAlign("center");
    c.fillText(unit, cx, cy + r * 0.38);
  };
  // the controller: braking (back, red) … coasting … power (forward, green), in per cent
  dial(LEFT_X, -100, 100, 50, 10, [](double v) { return v > 0 ? "+" + jsStr(v) : v < 0 ? "−" + jsStr(-v) : std::string("0"); }, "%",
       [](double v) { return v < 0 ? std::string("#ff6a55") : v > 0 ? std::string("#5bd17a") : std::string("#e8ecef"); });
  // the speedometer up to a little above the tram's top speed (70 km/h: red from there)
  dial(RIGHT_X, 0, SPEED_MAX, 10, 5, [](double v) { return jsStr(v); }, "km/h", [](double v) { return v >= 70 ? std::string("#e03a2a") : std::string("#e8ecef"); });
}

void TramDesk::update(const TramDeskState& s, double now) {
  // (a clock that starts below zero or jumps back must not stop the instruments)
  const double since = now - last_;
  if (since >= 0 && since < 0.045) return;
  last_ = now;
  const Ctx2D& c = ctx_;
  c.drawImage(face, 0, 0);
  const auto needle = [&c](double cx, double frac) {
    const double r = DIAL_R, cy = DIAL_Y;
    const double a = PI * 0.75 + jsMax(-0.02, jsMin(1.02, frac)) * PI * 1.5;
    c.save();
    c.translate(cx, cy);
    c.rotate(a);
    c.beginPath();
    c.moveTo(-r * 0.16, -3.5);
    c.lineTo(r * 0.9, -1.2);
    c.lineTo(r * 0.9, 1.2);
    c.lineTo(-r * 0.16, 3.5);
    c.closePath();
    c.fillStyle("#ff5a2a");
    c.fill();
    c.restore();
    c.beginPath();
    c.arc(cx, cy, r * 0.1, 0, PI * 2);
    c.fillStyle("#22272c");
    c.fill();
  };
  // (the emergency brake: the handle beyond full brake)
  needle(LEFT_X, ((s.emergency ? -1.02 : jsMax(-1, jsMin(1, s.lever))) + 1) / 2);
  needle(RIGHT_X, std::abs(s.speedKmh) / SPEED_MAX);

  // the centre display: the speed, and the controller's notch where a car shows its gear
  const double cx = W / 2.0;
  c.fillStyle("#0b1014");
  c.fillRect(cx - 100, 28, 200, 200);
  c.textAlign("center");
  c.textBaseline("middle");
  c.fillStyle("#e8ecef");
  c.font("600 62px " + FONT);
  c.fillText(jsStr(jsRound(std::abs(s.speedKmh))), cx, 92);
  c.font("500 18px " + FONT);
  c.fillStyle("#9aa3ab");
  c.fillText("km/h", cx, 132);
  c.font("600 30px " + FONT);
  c.fillStyle(s.emergency ? "#ff3b30" : s.reverseGear ? "#46c8ff" : s.lever < -0.02 ? "#ff8a6a" : s.lever > 0.02 ? "#7be08f" : "#ffd24a");
  c.fillText(tramNotch(s.lever, s.emergency, s.reverseGear), cx, 172);

  // telltales
  const auto lamp = [&c](double x, double y, bool on, const std::string& colour, const std::function<void()>& draw) {
    c.save();
    c.translate(x, y);
    c.globalAlpha(on ? 1 : 0.07);
    c.fillStyle(colour);
    c.strokeStyle(colour);
    c.lineWidth(3);
    draw();
    c.restore();
  };
  const auto arrow = [&c](int dir) {
    return [&c, dir] {
      c.beginPath();
      c.moveTo(dir * 16, 0);
      c.lineTo(0, -13);
      c.lineTo(0, -6);
      c.lineTo(-dir * 14, -6);
      c.lineTo(-dir * 14, 6);
      c.lineTo(0, 6);
      c.lineTo(0, 13);
      c.closePath();
      c.fill();
    };
  };
  // the way asked for at the next switch (the indicator stalk: steady, it is a request, not a signal)
  lamp(cx - 78, 18, s.wish > 0, "#35d04a", arrow(-1));
  lamp(cx + 78, 18, s.wish < 0, "#35d04a", arrow(1));
  // the pantograph: green at the wire, amber on its way, red down under the wire (no power) – dark off the wire
  const bool atWire = s.wired && s.panto >= 0.999;
  const bool rising = s.wired && !atWire && s.pantoUp;
  const bool noPower = s.wired && !s.pantoUp;
  lamp(cx - 60, 208, s.wired, atWire ? "#35d04a" : rising ? "#ffb020" : noPower ? "#ff3b30" : "#35d04a", [&c] {
    c.beginPath();
    c.moveTo(-14, -12);
    c.lineTo(14, -12);
    c.moveTo(0, -12);
    c.lineTo(-9, -1);
    c.lineTo(0, 10);
    c.moveTo(-12, 12);
    c.lineTo(12, 12);
    c.stroke();
  });
  // the doors open / closing / interlock telltale (amber steady when open, flashing red/amber on warning or interlock block)
  const bool doorActive = s.doorsOpen || s.doorPhase != 0;
  const bool doorFlash = (s.doorInterlock || s.doorPhase == 3) && (static_cast<long long>(std::floor(now * 5.0)) % 2 == 0);
  const std::string doorColor = s.doorInterlock ? (doorFlash ? "#ff3b30" : "#ffb020") : (s.doorPhase == 3 && doorFlash ? "#ff6a2a" : "#ffb020");
  lamp(cx, 208, doorActive, doorColor, [&c, &s, doorActive] {
    c.strokeRect(-12, -13, 24, 26);
    c.beginPath();
    c.moveTo(0, -13);
    c.lineTo(0, 13);
    c.stroke();
    if (doorActive) {
      c.font("700 11px " + FONT);
      c.textAlign("center");
      c.textBaseline("middle");
      c.fillText(s.doorSide < 0 ? "L" : s.doorSide > 0 ? "R" : "L·R", 0, -21);
    }
  });
  // the emergency brake with the track brake (red)
  lamp(cx + 60, 208, s.emergency, "#ff3b30", [&c] {
    c.beginPath();
    c.arc(0, 0, 11, 0, PI * 2);
    c.stroke();
    c.fillRect(-1.5, -7, 3, 9);
    c.fillRect(-1.5, 4, 3, 3);
  });
  texture->needsUpdate();
}

}  // namespace fs
