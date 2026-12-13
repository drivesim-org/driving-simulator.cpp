// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/healthpanel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace fs {

using dom::El;
using dom::el;

namespace {

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

int pctInt(double v01) { return static_cast<int>(std::lround(clamp01(v01) * 100.0)); }

int roundInt(double v) { return static_cast<int>(std::lround(v)); }

std::string fmtDeg(double rad) {
  char buf[24];
  const double deg = rad * (180.0 / 3.14159265358979323846);
  std::snprintf(buf, sizeof buf, "%+.1f\xC2\xB0", deg);
  return std::string(buf);
}

std::string escapeXml(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&apos;"; break;
      default: out += c; break;
    }
  }
  return out;
}

std::string lerpHex(int r0, int g0, int b0, int r1, int g1, int b1, double t) {
  const double u = clamp01(t);
  const int r = static_cast<int>(std::lround(r0 + (r1 - r0) * u));
  const int g = static_cast<int>(std::lround(g0 + (g1 - g0) * u));
  const int b = static_cast<int>(std::lround(b0 + (b1 - b0) * u));
  char buf[16];
  std::snprintf(buf, sizeof buf, "#%02x%02x%02x", std::clamp(r, 0, 255), std::clamp(g, 0, 255), std::clamp(b, 0, 255));
  return std::string(buf);
}

void setText(const El& node, const std::string& text) {
  if (node && node.textContent() != text) node.textContent(text);
}

std::string lampClass(LampLevel lvl) {
  switch (lvl) {
    case LampLevel::Amber: return "amber";
    case LampLevel::Red: return "red";
    case LampLevel::Critical: return "red urgent";
    default: return "";
  }
}

void setMetric(const El& valueEl, const El& barEl, const std::string& text, double ratio01, const std::string& color) {
  setText(valueEl, text);
  if (barEl) {
    barEl.style("width", std::to_string(pctInt(ratio01)) + "%");
    barEl.style("background", color);
  }
}

}  // namespace

// -----------------------------------------------------------------------------
// Warning lamp evaluation & ISO automotive SVG icons
// -----------------------------------------------------------------------------

HealthLampStates evaluateHealthLamps(const VehicleHealth& h) {
  HealthLampStates st;

  // 1. Coolant Overheat / Fan Lamp: coolantTemp > 105 C or radiatorHealth < 0.55 or fanHealth < 0.45 (or leak / low level)
  if (h.coolantTemp > 115.0 || h.coolantLevel < 0.20) {
    st.coolant = LampLevel::Critical;
  } else if (h.coolantTemp > 105.0) {
    st.coolant = LampLevel::Red;
  } else if (h.radiatorHealth < 0.55 || h.fanHealth < 0.45 || h.coolantLevel < 0.35 || h.fluidLeakCoolant) {
    st.coolant = LampLevel::Amber;
  }

  // 2. Oil Pressure / Temperature Lamp: oilWarn or oilLevel < 0.35 or oilTemp > 128 C or oil leak
  if (h.oilLevel < 0.20 || h.oilTemp > 130.0) {
    st.oil = LampLevel::Critical;
  } else if (h.oilWarn || h.oilLevel < 0.35 || h.oilTemp > 128.0 || h.oilHealth < 0.25 || h.fluidLeakOil) {
    st.oil = LampLevel::Red;
  }

  // 3. Brake Wear / Fade Lamp: brakeFadeWarn or any brakeTemp > 380 C or any brakePad < 0.25
  bool anyBrakeFade = h.brakeFadeWarn;
  bool anyPadLow = false;
  bool anyPadCrit = false;
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    if (h.brakeTemp[idx] > 380.0) anyBrakeFade = true;
    if (h.brakePad[idx] < 0.10) anyPadCrit = true;
    if (h.brakePad[idx] < 0.25) anyPadLow = true;
  }
  if (anyBrakeFade || anyPadCrit) {
    st.brake = LampLevel::Critical;
  } else if (anyPadLow) {
    st.brake = LampLevel::Amber;
  }

  // 4. Engine / Check Engine (MIL) Lamp: engineHealth < 0.70 or coolantTemp > 115 C limp mode
  if (h.engineHealth < 0.25 || h.coolantTemp >= 126.0) {
    st.engine = LampLevel::Critical;
  } else if (h.coolantTemp > 115.0) {
    st.engine = LampLevel::Amber;
  } else if (h.engineHealth < 0.70) {
    st.engine = LampLevel::Amber;
  }

  // 5. Tyre / TPMS / Blowout Lamp: any tyreBlown or tyreWear > 0.75 or wheelDetached
  bool anyBlown = false;
  bool anyWearWarn = false;
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    if (h.tyreBlown[idx] || h.wheelDetached[idx]) anyBlown = true;
    if (h.tyreWear[idx] > 0.75) anyWearWarn = true;
  }
  if (anyBlown) {
    st.tyre = LampLevel::Critical;
  } else if (anyWearWarn) {
    st.tyre = LampLevel::Amber;
  }

  // 6. SRS Airbag Lamp: red when airbagDeployed
  if (h.airbagDeployed) {
    st.airbag = LampLevel::Red;
  }

  return st;
}

const char* HealthLampIcons::coolantSvg() {
  return "<svg viewBox=\"0 0 28 24\" aria-hidden=\"true\">"
         "<path d=\"M14 3v10.5M14 6h3.5M14 9h3.5M14 12h3.5\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\"/>"
         "<circle cx=\"14\" cy=\"15.5\" r=\"2.6\" fill=\"currentColor\"/>"
         "<path d=\"M4.5 18.5c2-1.4 3.8 1.4 5.8 0M17.7 18.5c2-1.4 3.8 1.4 5.8 0M5.5 21.5c2.4-1.3 4.4 1.3 6.8 0 2.4-1.3 4.4 1.3 6.8 0 1.4-.7 2.4-.2 3.4.2\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.8\" stroke-linecap=\"round\"/>"
         "</svg>";
}

const char* HealthLampIcons::oilSvg() {
  return "<svg viewBox=\"0 0 32 24\" aria-hidden=\"true\">"
         "<path d=\"M5 12h4l2-3h8v3h3l5-3.2 1.2 1.8-6.4 6.4H7.5L5 12z\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linejoin=\"round\"/>"
         "<path d=\"M12 6.5h6M15 6.5V9M2.5 11.5h3v3\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.9\" stroke-linecap=\"round\"/>"
         "<path d=\"M28.2 13.8c1.1 1.8 1.7 3 1.7 3.9a1.7 1.7 0 0 1-3.4 0c0-.9.6-2.1 1.7-3.9z\" fill=\"currentColor\"/>"
         "</svg>";
}

const char* HealthLampIcons::brakeSvg() {
  return "<svg viewBox=\"0 0 30 24\" aria-hidden=\"true\">"
         "<circle cx=\"15\" cy=\"12\" r=\"6.6\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\"/>"
         "<path d=\"M5.6 6.2a9.8 9.8 0 0 0 0 11.6M24.4 6.2a9.8 9.8 0 0 1 0 11.6\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2.2\" stroke-linecap=\"round\" stroke-dasharray=\"3 2.5\"/>"
         "<path d=\"M15 8.2v4.6\" stroke=\"currentColor\" stroke-width=\"2.2\" stroke-linecap=\"round\"/>"
         "<circle cx=\"15\" cy=\"15.4\" r=\"1.2\" fill=\"currentColor\"/>"
         "</svg>";
}

const char* HealthLampIcons::engineSvg() {
  return "<svg viewBox=\"0 0 32 24\" aria-hidden=\"true\">"
         "<path d=\"M10 6h9M14.5 6v3M8 9h12l2.5 2.5H26v6.5h-2.5L21 20H10.5L8 17.5H6V11.5L8 9zM3 11.5v6M3 14.5h3M26 11v7.5\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.9\" stroke-linecap=\"round\" stroke-linejoin=\"round\"/>"
         "</svg>";
}

const char* HealthLampIcons::tyreSvg() {
  return "<svg viewBox=\"0 0 28 24\" aria-hidden=\"true\">"
         "<path d=\"M8.5 5.2a8.2 8.2 0 0 0-2.6 12.2l1.8 1.6h12.6l1.8-1.6a8.2 8.2 0 0 0-2.6-12.2\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\"/>"
         "<path d=\"M9 21.5h2M13 21.5h2M17 21.5h2\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\"/>"
         "<path d=\"M14 7.8v5.2\" stroke=\"currentColor\" stroke-width=\"2.3\" stroke-linecap=\"round\"/>"
         "<circle cx=\"14\" cy=\"15.8\" r=\"1.3\" fill=\"currentColor\"/>"
         "</svg>";
}

const char* HealthLampIcons::airbagSvg() {
  return "<svg viewBox=\"0 0 28 24\" aria-hidden=\"true\">"
         "<circle cx=\"17.5\" cy=\"5.5\" r=\"2.4\" fill=\"currentColor\"/>"
         "<path d=\"M17.5 9.5l-2.4 6.2H22\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2.2\" stroke-linecap=\"round\" stroke-linejoin=\"round\"/>"
         "<path d=\"M14 15.7l-3.8 4.8\" stroke=\"currentColor\" stroke-width=\"2.2\" stroke-linecap=\"round\"/>"
         "<circle cx=\"9.4\" cy=\"10.8\" r=\"4.2\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\"/>"
         "</svg>";
}

// -----------------------------------------------------------------------------
// Color ramps & Top-Down Automotive SVG Blueprint
// -----------------------------------------------------------------------------

std::string HealthPanel::colorForHealth(double health01) {
  const double h = clamp01(health01);
  if (h >= 0.72) {
    // Green (#37c871) -> Yellow-Green (#c7d934)
    return lerpHex(199, 217, 52, 55, 200, 113, (h - 0.72) / 0.28);
  }
  if (h >= 0.42) {
    // Orange (#ff8c24) -> Yellow (#f2cf2c)
    return lerpHex(255, 140, 36, 242, 207, 44, (h - 0.42) / 0.30);
  }
  // Red (#ff3b30) -> Orange (#ff8c24)
  return lerpHex(255, 59, 48, 255, 140, 36, h / 0.42);
}

std::string HealthPanel::colorForDamage(double damage01) {
  const double d = clamp01(damage01);
  if (d <= 0.03) return "#243548";
  if (d <= 0.35) {
    // Intact steel-blue -> Amber-Yellow
    return lerpHex(45, 78, 108, 232, 194, 42, d / 0.35);
  }
  if (d <= 0.70) {
    // Amber-Yellow -> Bright Orange
    return lerpHex(232, 194, 42, 255, 122, 34, (d - 0.35) / 0.35);
  }
  // Bright Orange -> Deep Crimson
  return lerpHex(255, 122, 34, 224, 42, 42, (d - 0.70) / 0.30);
}

std::string HealthPanel::colorForTemp(double tempC, double warnC, double critC) {
  if (tempC >= critC) return "#ff3b30";
  if (tempC >= warnC) {
    const double t = (tempC - warnC) / std::max(1.0, critC - warnC);
    return lerpHex(255, 176, 32, 255, 59, 48, t);
  }
  return "#4bd487";
}

std::string HealthPanel::buildDiagramSvg(const VehicleHealth& h, const HealthDiagramLabels& labels) {
  std::ostringstream s;
  const VehicleHealthModifiers mod = h.modifiers();

  s << "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 380 460\" width=\"380\" height=\"460\">";

  // Blueprint background + subtle engineering grid
  s << "<rect x=\"1\" y=\"1\" width=\"378\" height=\"458\" rx=\"12\" fill=\"#0b131d\" stroke=\"#243548\" stroke-width=\"1.5\"/>";
  for (int gx = 30; gx < 380; gx += 30) {
    s << "<line x1=\"" << gx << "\" y1=\"8\" x2=\"" << gx << "\" y2=\"452\" stroke=\"#122030\" stroke-width=\"1\"/>";
  }
  for (int gy = 30; gy < 460; gy += 30) {
    s << "<line x1=\"8\" y1=\"" << gy << "\" x2=\"372\" y2=\"" << gy << "\" stroke=\"#122030\" stroke-width=\"1\"/>";
  }
  // Centerline
  s << "<line x1=\"190\" y1=\"36\" x2=\"190\" y2=\"418\" stroke=\"#1d3147\" stroke-width=\"1\" stroke-dasharray=\"5 4\"/>";

  // FRONT & REAR orientation markers
  s << "<polygon points=\"190,11 184,20 196,20\" fill=\"#ffcc00\"/>";
  s << "<text x=\"190\" y=\"34\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"10.5\" font-weight=\"700\" fill=\"#9ab0c7\">" << escapeXml(labels.front) << "</text>";
  s << "<text x=\"190\" y=\"426\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"10.5\" font-weight=\"700\" fill=\"#7088a1\">" << escapeXml(labels.rear) << "</text>";

  // ---- 9 Structural Body Crush Zones (0=FL, 1=FC, 2=FR, 3=L, 4=R, 5=RL, 6=RC, 7=RR, 8=Roof) ----
  const auto zCol = [&](size_t idx) { return colorForDamage(h.zoneCrush[idx]); };
  const auto zStroke = [&](size_t idx) { return h.zoneCrush[idx] > 0.25 ? "#ffcf70" : "#4b6987"; };

  // Outer drop shadow / underbody frame
  s << "<rect x=\"134\" y=\"62\" width=\"112\" height=\"336\" rx=\"26\" fill=\"#070d14\" stroke=\"#334d68\" stroke-width=\"2\"/>";

  // Front-Left (0), Front-Center (1), Front-Right (2)
  s << "<path d=\"M164,66 L170,66 L170,140 L138,140 L138,90 Q138,66 164,66 Z\" fill=\"" << zCol(0) << "\" stroke=\"" << zStroke(0) << "\" stroke-width=\"1.2\"/>";
  s << "<rect x=\"170\" y=\"65\" width=\"40\" height=\"75\" rx=\"2\" fill=\"" << zCol(1) << "\" stroke=\"" << zStroke(1) << "\" stroke-width=\"1.2\"/>";
  s << "<path d=\"M210,66 L216,66 Q242,66 242,90 L242,140 L210,140 Z\" fill=\"" << zCol(2) << "\" stroke=\"" << zStroke(2) << "\" stroke-width=\"1.2\"/>";

  // Left doors/sill (3) & Right doors/sill (4)
  s << "<rect x=\"138\" y=\"140\" width=\"24\" height=\"178\" fill=\"" << zCol(3) << "\" stroke=\"" << zStroke(3) << "\" stroke-width=\"1.2\"/>";
  s << "<rect x=\"218\" y=\"140\" width=\"24\" height=\"178\" fill=\"" << zCol(4) << "\" stroke=\"" << zStroke(4) << "\" stroke-width=\"1.2\"/>";

  // Side mirrors (aesthetic automotive contour)
  s << "<rect x=\"128\" y=\"160\" width=\"10\" height=\"16\" rx=\"4\" fill=\"" << zCol(3) << "\" stroke=\"#567799\" stroke-width=\"1\"/>";
  s << "<rect x=\"242\" y=\"160\" width=\"10\" height=\"16\" rx=\"4\" fill=\"" << zCol(4) << "\" stroke=\"#567799\" stroke-width=\"1\"/>";

  // Cabin Roof (8)
  s << "<rect x=\"162\" y=\"186\" width=\"56\" height=\"102\" rx=\"8\" fill=\"" << zCol(8) << "\" stroke=\"" << zStroke(8) << "\" stroke-width=\"1.3\"/>";

  // Rear-Left (5), Rear-Center (6), Rear-Right (7)
  s << "<path d=\"M138,318 L170,318 L170,394 L164,394 Q138,394 138,370 Z\" fill=\"" << zCol(5) << "\" stroke=\"" << zStroke(5) << "\" stroke-width=\"1.2\"/>";
  s << "<rect x=\"170\" y=\"318\" width=\"40\" height=\"77\" rx=\"2\" fill=\"" << zCol(6) << "\" stroke=\"" << zStroke(6) << "\" stroke-width=\"1.2\"/>";
  s << "<path d=\"M210,318 L242,318 L242,370 Q242,394 216,394 L210,394 Z\" fill=\"" << zCol(7) << "\" stroke=\"" << zStroke(7) << "\" stroke-width=\"1.2\"/>";

  // ---- Windscreen & Progressive Spiderweb Cracks ----
  const std::string glassFill = h.windscreenCrack > 0.35 ? "#5a7c96" : "#254d6e";
  const std::string glassStroke = h.windscreenCrack > 0.10 ? "#cceeff" : "#6ea8d6";
  s << "<polygon points=\"160,185 166,143 214,143 220,185\" fill=\"" << glassFill << "\" stroke=\"" << glassStroke << "\" stroke-width=\"1.4\"/>";
  if (h.windscreenCrack > 0.05) {
    s << "<g stroke=\"#eef8ff\" stroke-width=\"1.1\" fill=\"none\" opacity=\"0.92\">";
    s << "<path d=\"M184,162 L171,148 M184,162 L198,147 M184,162 L174,179 M184,162 L203,174\"/>";
    if (h.windscreenCrack > 0.32) {
      s << "<path d=\"M184,162 L164,167 M184,162 L212,158 M175,154 L194,154 L199,169 L179,173 Z\"/>";
    }
    if (h.windscreenCrack > 0.62) {
      s << "<path d=\"M168,145 L214,182 M212,145 L165,182 M190,143 L190,185\"/>";
    }
    s << "</g>";
  }
  // Rear window
  s << "<polygon points=\"164,290 216,290 212,318 168,318\" fill=\"#1d3d57\" stroke=\"#567fa3\" stroke-width=\"1.2\"/>";

  // ---- 4 Exterior Corner Lamps (0=FL, 1=FR, 2=RL, 3=RR) ----
  struct LampRect { int x, y, w, h; bool front; };
  const std::array<LampRect, 4> lampBoxes = {{
      {141, 67, 23, 8, true},
      {216, 67, 23, 8, true},
      {141, 385, 23, 8, false},
      {216, 385, 23, 8, false},
  }};
  for (int i = 0; i < 4; i++) {
    const auto& lb = lampBoxes[static_cast<size_t>(i)];
    if (!h.lampKilled[static_cast<size_t>(i)]) {
      s << "<rect x=\"" << lb.x << "\" y=\"" << lb.y << "\" width=\"" << lb.w << "\" height=\"" << lb.h << "\" rx=\"3\" fill=\""
        << (lb.front ? "#fff0a8" : "#ff4545") << "\" stroke=\"" << (lb.front ? "#ffe066" : "#ff8888") << "\" stroke-width=\"1\"/>";
    } else {
      s << "<rect x=\"" << lb.x << "\" y=\"" << lb.y << "\" width=\"" << lb.w << "\" height=\"" << lb.h << "\" rx=\"3\" fill=\"#1b222c\" stroke=\"#ff4a3a\" stroke-width=\"1.2\"/>";
      s << "<line x1=\"" << (lb.x + 4) << "\" y1=\"" << (lb.y + 1) << "\" x2=\"" << (lb.x + lb.w - 4) << "\" y2=\"" << (lb.y + lb.h - 1) << "\" stroke=\"#ff4a3a\" stroke-width=\"1.5\"/>";
      s << "<line x1=\"" << (lb.x + lb.w - 4) << "\" y1=\"" << (lb.y + 1) << "\" x2=\"" << (lb.x + 4) << "\" y2=\"" << (lb.y + lb.h - 1) << "\" stroke=\"#ff4a3a\" stroke-width=\"1.5\"/>";
    }
  }

  // ---- Under-Hood Mechanical Indicators (Radiator/Fan, Engine/Oil, Leaks) ----
  const double coolIntegrity = std::min(h.radiatorHealth, h.fanHealth);
  const std::string radCol = (h.coolantTemp > 105.0) ? colorForTemp(h.coolantTemp, 105.0, 118.0) : colorForHealth(coolIntegrity);
  s << "<rect x=\"172\" y=\"78\" width=\"36\" height=\"10\" rx=\"3\" fill=\"" << radCol << "\" stroke=\"#0b131d\" stroke-width=\"1\" opacity=\"0.92\"/>";
  // Engine block icon inside bay
  const std::string engCol = (h.coolantTemp > 115.0) ? "#ff3b30" : colorForHealth(h.engineHealth);
  s << "<rect x=\"175\" y=\"93\" width=\"30\" height=\"32\" rx=\"5\" fill=\"#101a26\" stroke=\"" << engCol << "\" stroke-width=\"2\"/>";
  s << "<text x=\"190\" y=\"113\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"9.5\" font-weight=\"800\" fill=\"" << engCol << "\">" << pctInt(h.engineHealth) << "%</text>";

  if (h.fluidLeakCoolant) {
    s << "<circle cx=\"176\" cy=\"72\" r=\"4.5\" fill=\"#2ad4ff\" stroke=\"#0b131d\" stroke-width=\"1\"/>";
  }
  if (h.fluidLeakOil) {
    s << "<circle cx=\"204\" cy=\"72\" r=\"4.5\" fill=\"#ff9e1b\" stroke=\"#0b131d\" stroke-width=\"1\"/>";
  }

  // ---- SRS Airbag Deployed Indicator inside Driver Cabin ----
  if (h.airbagDeployed) {
    s << "<circle cx=\"177\" cy=\"212\" r=\"12\" fill=\"#ff3b30\" stroke=\"#ffffff\" stroke-width=\"1.5\"/>";
    s << "<text x=\"177\" y=\"215.5\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"8.5\" font-weight=\"800\" fill=\"#ffffff\">SRS</text>";
  }

  // ---- Crush Zone % Badges for noticeably crushed zones ----
  struct ZonePt { int x, y; };
  const std::array<ZonePt, 9> zonePts = {{
      {154, 112}, {190, 136}, {226, 112},
      {150, 232}, {230, 232},
      {154, 354}, {190, 354}, {226, 354},
      {190, 244},
  }};
  for (size_t z = 0; z < 9; z++) {
    if (h.zoneCrush[z] >= 0.04) {
      const auto& pt = zonePts[z];
      s << "<rect x=\"" << (pt.x - 13) << "\" y=\"" << (pt.y - 7) << "\" width=\"26\" height=\"13\" rx=\"3\" fill=\"#081018\" opacity=\"0.86\"/>";
      s << "<text x=\"" << pt.x << "\" y=\"" << (pt.y + 3) << "\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"8.5\" font-weight=\"700\" fill=\"#fff0c2\">"
        << pctInt(h.zoneCrush[z]) << "%</text>";
    }
  }

  // ---- 4 Wheels, Brakes, Suspension Struts & Telemetry Callout Cards ----
  struct CornerLayout {
    const char* code;
    int wx, wy;       // wheel center
    int cx, cy;       // callout card top-left
    int hubX, railX;  // suspension strut endpoints
    int discX;        // brake rotor bar x
    bool leftSide;
  };
  const std::array<CornerLayout, 4> corners = {{
      {"FL", 122, 120, 6, 56, 134, 148, 134, true},
      {"FR", 258, 120, 278, 56, 246, 232, 241, false},
      {"RL", 122, 340, 6, 286, 134, 148, 134, true},
      {"RR", 258, 340, 278, 286, 246, 232, 241, false},
  }};

  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    const CornerLayout& c = corners[idx];
    const double tread01 = clamp01(1.0 - h.tyreWear[idx]);
    const double pad01 = clamp01(h.brakePad[idx]);
    const double bend01 = clamp01(std::max(h.suspBend[idx], h.wheelDamage[idx]));
    const bool blown = h.tyreBlown[idx];
    const bool detached = h.wheelDetached[idx];
    const bool brakeFade = h.brakeTemp[idx] > 380.0;
    const bool suspBent = bend01 > 0.15;

    const std::string tyreCol = (blown || detached) ? "#ff3b30" : colorForHealth(tread01);
    const std::string brakeCol = brakeFade ? "#ff3226" : colorForHealth(pad01);
    const std::string suspCol = colorForHealth(1.0 - bend01);

    // Suspension wishbone / control arm link
    s << "<line x1=\"" << c.hubX << "\" y1=\"" << (c.wy - 7) << "\" x2=\"" << c.railX << "\" y2=\"" << (c.wy - 12) << "\" stroke=\"" << suspCol << "\" stroke-width=\"2.6\" stroke-linecap=\"round\"/>";
    s << "<line x1=\"" << c.hubX << "\" y1=\"" << (c.wy + 7) << "\" x2=\"" << c.railX << "\" y2=\"" << (c.wy + 12) << "\" stroke=\"" << suspCol << "\" stroke-width=\"2.6\" stroke-linecap=\"round\"/>";

    // Brake disc / caliper glow bar next to wheel hub
    const std::string rotorFill = brakeFade ? "#ff3b30" : (h.brakeTemp[idx] > 220.0 ? "#ff9b26" : "#8aa0b8");
    s << "<rect x=\"" << c.discX << "\" y=\"" << (c.wy - 14) << "\" width=\"5\" height=\"28\" rx=\"2\" fill=\"" << rotorFill << "\" stroke=\"#0b131d\" stroke-width=\"0.8\"/>";

    // Wheel graphic (rotated slightly by toe bend so suspension damage is visible!)
    const double toeDeg = std::clamp(h.wheelToeRad[idx] * (180.0 / 3.14159265358979323846), -18.0, 18.0);
    s << "<g transform=\"rotate(" << roundInt(toeDeg) << " " << c.wx << " " << c.wy << ")\">";
    if (detached) {
      s << "<rect x=\"" << (c.wx - 11) << "\" y=\"" << (c.wy - 26) << "\" width=\"22\" height=\"52\" rx=\"5\" fill=\"#2a0e12\" stroke=\"#ff453a\" stroke-width=\"2\" stroke-dasharray=\"4 3\"/>";
      s << "<line x1=\"" << (c.wx - 7) << "\" y1=\"" << (c.wy - 14) << "\" x2=\"" << (c.wx + 7) << "\" y2=\"" << (c.wy + 14) << "\" stroke=\"#ff453a\" stroke-width=\"2.4\"/>";
      s << "<line x1=\"" << (c.wx + 7) << "\" y1=\"" << (c.wy - 14) << "\" x2=\"" << (c.wx - 7) << "\" y2=\"" << (c.wy + 14) << "\" stroke=\"#ff453a\" stroke-width=\"2.4\"/>";
    } else {
      s << "<rect x=\"" << (c.wx - 11) << "\" y=\"" << (c.wy - 26) << "\" width=\"22\" height=\"52\" rx=\"6\" fill=\"" << tyreCol << "\" stroke=\"#0b131d\" stroke-width=\"1.6\"/>";
      // Tread grooves
      s << "<line x1=\"" << (c.wx - 7) << "\" y1=\"" << (c.wy - 14) << "\" x2=\"" << (c.wx + 7) << "\" y2=\"" << (c.wy - 14) << "\" stroke=\"#0b131d\" stroke-width=\"1.2\" opacity=\"0.45\"/>";
      s << "<line x1=\"" << (c.wx - 7) << "\" y1=\"" << c.wy << "\" x2=\"" << (c.wx + 7) << "\" y2=\"" << c.wy << "\" stroke=\"#0b131d\" stroke-width=\"1.2\" opacity=\"0.45\"/>";
      s << "<line x1=\"" << (c.wx - 7) << "\" y1=\"" << (c.wy + 14) << "\" x2=\"" << (c.wx + 7) << "\" y2=\"" << (c.wy + 14) << "\" stroke=\"#0b131d\" stroke-width=\"1.2\" opacity=\"0.45\"/>";
      if (blown) {
        s << "<polygon points=\"" << (c.wx - 5) << "," << (c.wy - 7) << " " << (c.wx + 5) << "," << (c.wy - 2) << " " << (c.wx - 3) << "," << (c.wy + 8)
          << "\" fill=\"#ffffff\" stroke=\"#111\" stroke-width=\"0.8\"/>";
      }
    }
    s << "</g>";

    // Leader line from callout card to wheel
    const int leadX0 = c.leftSide ? (c.cx + 96) : c.cx;
    const int leadX1 = c.leftSide ? (c.wx - 12) : (c.wx + 12);
    s << "<line x1=\"" << leadX0 << "\" y1=\"" << c.wy << "\" x2=\"" << leadX1 << "\" y2=\"" << c.wy << "\" stroke=\"#385069\" stroke-width=\"1.2\"/>";

    // Corner Callout Telemetry Card (96 x 116 px)
    const bool anyCornerCrit = detached || blown || brakeFade || tread01 < 0.25 || pad01 < 0.25;
    const bool anyCornerWarn = suspBent || tread01 < 0.50 || pad01 < 0.45 || h.tyreTemp[idx] > 110.0;
    const std::string cardBorder = anyCornerCrit ? "#ff4a3a" : anyCornerWarn ? "#ffb020" : "#2b4159";
    s << "<rect x=\"" << c.cx << "\" y=\"" << c.cy << "\" width=\"96\" height=\"116\" rx=\"7\" fill=\"#111c29\" stroke=\"" << cardBorder << "\" stroke-width=\"1.4\"/>";

    // Card header: corner code + priority status badge
    s << "<text x=\"" << (c.cx + 7) << "\" y=\"" << (c.cy + 15) << "\" font-family=\"sans-serif\" font-size=\"11\" font-weight=\"800\" fill=\"#eef4fa\">" << c.code << "</text>";
    std::string cornerBadge;
    std::string cornerBadgeCol = "#37c871";
    if (detached) {
      cornerBadge = labels.detached;
      cornerBadgeCol = "#ff3b30";
    } else if (blown) {
      cornerBadge = labels.blown;
      cornerBadgeCol = "#ff3b30";
    } else if (brakeFade) {
      cornerBadge = labels.fade;
      cornerBadgeCol = "#ff3b30";
    } else if (suspBent) {
      cornerBadge = labels.bent;
      cornerBadgeCol = "#ffb020";
    } else {
      cornerBadge = labels.ok;
      cornerBadgeCol = "#37c871";
    }
    s << "<rect x=\"" << (c.cx + 30) << "\" y=\"" << (c.cy + 4) << "\" width=\"60\" height=\"14\" rx=\"4\" fill=\"" << cornerBadgeCol << "\" opacity=\"0.22\"/>";
    s << "<text x=\"" << (c.cx + 60) << "\" y=\"" << (c.cy + 14) << "\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"8.2\" font-weight=\"800\" fill=\"" << cornerBadgeCol << "\">"
      << escapeXml(cornerBadge) << "</text>";

    // Tyre tread % + carcass temp C + mini bar
    const int treadPct = detached ? 0 : pctInt(tread01);
    const int tyreC = roundInt(h.tyreTemp[idx]);
    s << "<text x=\"" << (c.cx + 7) << "\" y=\"" << (c.cy + 31) << "\" font-family=\"sans-serif\" font-size=\"8.5\" fill=\"#9ab0c7\">" << escapeXml(labels.tyre) << "</text>";
    s << "<text x=\"" << (c.cx + 89) << "\" y=\"" << (c.cy + 31) << "\" text-anchor=\"end\" font-family=\"sans-serif\" font-size=\"8.8\" font-weight=\"700\" fill=\"" << tyreCol << "\">"
      << treadPct << "% " << tyreC << "\xC2\xB0" << "C</text>";
    s << "<rect x=\"" << (c.cx + 7) << "\" y=\"" << (c.cy + 35) << "\" width=\"82\" height=\"5\" rx=\"2.5\" fill=\"#1d2c3d\"/>";
    s << "<rect x=\"" << (c.cx + 7) << "\" y=\"" << (c.cy + 35) << "\" width=\"" << static_cast<int>(std::lround(82.0 * (detached ? 0.0 : tread01))) << "\" height=\"5\" rx=\"2.5\" fill=\"" << tyreCol << "\"/>";

    // Brake pad % + rotor temp C + mini bar
    const int padPct = pctInt(pad01);
    const int brkC = roundInt(h.brakeTemp[idx]);
    s << "<text x=\"" << (c.cx + 7) << "\" y=\"" << (c.cy + 56) << "\" font-family=\"sans-serif\" font-size=\"8.5\" fill=\"#9ab0c7\">" << escapeXml(labels.brake) << "</text>";
    s << "<text x=\"" << (c.cx + 89) << "\" y=\"" << (c.cy + 56) << "\" text-anchor=\"end\" font-family=\"sans-serif\" font-size=\"8.8\" font-weight=\"700\" fill=\"" << brakeCol << "\">"
      << padPct << "% " << brkC << "\xC2\xB0" << "C</text>";
    s << "<rect x=\"" << (c.cx + 7) << "\" y=\"" << (c.cy + 60) << "\" width=\"82\" height=\"5\" rx=\"2.5\" fill=\"#1d2c3d\"/>";
    s << "<rect x=\"" << (c.cx + 7) << "\" y=\"" << (c.cy + 60) << "\" width=\"" << static_cast<int>(std::lround(82.0 * pad01)) << "\" height=\"5\" rx=\"2.5\" fill=\"" << brakeCol << "\"/>";

    // Suspension corner integrity + camber/toe bend info
    const int suspPct = pctInt(1.0 - bend01);
    s << "<text x=\"" << (c.cx + 7) << "\" y=\"" << (c.cy + 81) << "\" font-family=\"sans-serif\" font-size=\"8.5\" fill=\"#9ab0c7\">" << escapeXml(labels.susp) << "</text>";
    s << "<text x=\"" << (c.cx + 89) << "\" y=\"" << (c.cy + 81) << "\" text-anchor=\"end\" font-family=\"sans-serif\" font-size=\"8.8\" font-weight=\"700\" fill=\"" << suspCol << "\">"
      << suspPct << "%</text>";
    s << "<rect x=\"" << (c.cx + 7) << "\" y=\"" << (c.cy + 85) << "\" width=\"82\" height=\"5\" rx=\"2.5\" fill=\"#1d2c3d\"/>";
    s << "<rect x=\"" << (c.cx + 7) << "\" y=\"" << (c.cy + 85) << "\" width=\"" << static_cast<int>(std::lround(82.0 * (1.0 - bend01))) << "\" height=\"5\" rx=\"2.5\" fill=\"" << suspCol << "\"/>";

    // Camber / Toe angle micro-readout
    std::string alignTxt;
    if (std::abs(h.wheelCamberRad[idx]) > 0.005 || std::abs(h.wheelToeRad[idx]) > 0.005) {
      alignTxt = "C " + fmtDeg(h.wheelCamberRad[idx]) + "  T " + fmtDeg(h.wheelToeRad[idx]);
    } else if (suspBent) {
      alignTxt = labels.bent + " " + std::to_string(pctInt(bend01)) + "%";
    } else {
      alignTxt = "0.0\xC2\xB0 / 0.0\xC2\xB0";
    }
    s << "<text x=\"" << (c.cx + 48) << "\" y=\"" << (c.cy + 106) << "\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"8\" fill=\""
      << (suspBent ? "#ffb020" : "#6b8299") << "\">" << escapeXml(alignTxt) << "</text>";
  }

  // ---- Steering Pull Warning Banner at bottom of diagram ----
  if (std::abs(mod.steerPull) > 0.015) {
    const bool pullRight = mod.steerPull > 0.0;
    const std::string pullLabel = pullRight ? (labels.pullRight + " \xE2\x96\xB6\xE2\x96\xB6") : ("\xE2\x97\x80\xE2\x97\x80 " + labels.pullLeft);
    s << "<rect x=\"64\" y=\"434\" width=\"252\" height=\"20\" rx=\"6\" fill=\"#3b1a14\" stroke=\"#ff6a3a\" stroke-width=\"1.2\"/>";
    s << "<text x=\"190\" y=\"447.5\" text-anchor=\"middle\" font-family=\"sans-serif\" font-size=\"10\" font-weight=\"700\" fill=\"#ffd299\">" << escapeXml(pullLabel) << "</text>";
  }

  s << "</svg>";
  return s.str();
}

// -----------------------------------------------------------------------------
// HealthPanel implementation
// -----------------------------------------------------------------------------

HealthPanel::HealthPanel(const El& panelParent, const El& hudParent, std::function<std::string()> langFn) : lang_(std::move(langFn)) {
  // ---- Full Interactive Workshop & Diagnostics Panel ----
  backdrop_ = el("div", "hp-backdrop");
  backdrop_.hidden(true);
  backdrop_.onclick([this](dom::Event& e) {
    if (e.target() == backdrop_) setOpen(false);
  });

  panel_ = el("div", "hp-panel");
  panel_.style("paddingBottom", "28px");
  panel_.onclick([](dom::Event& e) { e.stopPropagation(); });

  // Header
  El head = el("div", "hp-head");
  El titleWrap = el("div", "hp-title-wrap");
  titleEl_ = el("h2", "hp-title");
  subtitleEl_ = el("div", "hp-subtitle");
  titleWrap.append(titleEl_, subtitleEl_);

  El headBadges = el("div", "hp-head-badges");
  integrityPill_ = el("span", "hp-pill ok");
  alertPill_ = el("span", "hp-pill ok");
  modePill_ = el("span", "hp-pill mode-wear");
  headBadges.append(integrityPill_, alertPill_, modePill_);

  El headActs = el("div", "hp-head-acts");
  miniToggleBtn_ = el("button", "btn ghost hp-mini-btn");
  miniToggleBtn_.type("button");
  miniToggleBtn_.onclick([this] { setMiniHudEnabled(!miniHudOn_); });

  repairAllHeaderBtn_ = el("button", "btn hp-repair-top");
  repairAllHeaderBtn_.type("button");
  repairAllHeaderBtn_.onclick([this] {
    if (actions.repairAll) actions.repairAll();
  });

  closeBtn_ = el("button", "x-close hp-close", "\xE2\x9C\x95");
  closeBtn_.type("button");
  closeBtn_.onclick([this] { setOpen(false); });

  headActs.append(miniToggleBtn_, repairAllHeaderBtn_, closeBtn_);
  head.append(titleWrap, headBadges, headActs);

  // 6 Warning Lamp Cluster Strip
  El lampStrip = el("div", "hp-lamps-strip");
  lampCoolant_ = makeLampPill(lampStrip, HealthLampIcons::coolantSvg());
  lampOil_ = makeLampPill(lampStrip, HealthLampIcons::oilSvg());
  lampBrake_ = makeLampPill(lampStrip, HealthLampIcons::brakeSvg());
  lampEngine_ = makeLampPill(lampStrip, HealthLampIcons::engineSvg());
  lampTyre_ = makeLampPill(lampStrip, HealthLampIcons::tyreSvg());
  lampAirbag_ = makeLampPill(lampStrip, HealthLampIcons::airbagSvg());

  // Main 2-column body
  El body = el("div", "hp-body");

  // Left: Live Top-Down SVG Blueprint Card
  El diagCard = el("div", "hp-diagram-card");
  diagramTitle_ = el("div", "hp-sec-title");
  diagramBox_ = el("div", "hp-diagram-svg");
  El legend = el("div", "hp-legend");
  legendOk_ = el("span", "hp-leg ok");
  legendWarn_ = el("span", "hp-leg warn");
  legendCrit_ = el("span", "hp-leg crit");
  legend.append(legendOk_, legendWarn_, legendCrit_);
  diagCard.append(diagramTitle_, diagramBox_, legend);

  // Right: Powertrain, Cooling, Oil, Clutch, Body/Dirt Telemetry Cards
  El cards = el("div", "hp-cards");

  // 1. Engine Card
  El cEng = el("div", "hp-card");
  El cEngHead = el("div", "hp-card-head");
  engineCardTitle_ = el("b");
  engineBadge_ = el("span", "hp-badge ok");
  cEngHead.append(engineCardTitle_, engineBadge_);
  cEng.append(cEngHead);
  rowEngineHealth_ = makeMetricRow(cEng);
  rowEngineTorque_ = makeMetricRow(cEng);

  // 2. Cooling System Card
  El cCool = el("div", "hp-card");
  El cCoolHead = el("div", "hp-card-head");
  coolingCardTitle_ = el("b");
  coolingBadge_ = el("span", "hp-badge ok");
  cCoolHead.append(coolingCardTitle_, coolingBadge_);
  cCool.append(cCoolHead);
  rowCoolantTemp_ = makeMetricRow(cCool);
  rowCoolantLevel_ = makeMetricRow(cCool);
  rowRadiator_ = makeMetricRow(cCool);
  rowFan_ = makeMetricRow(cCool);

  // 3. Engine Oil Card
  El cOil = el("div", "hp-card");
  El cOilHead = el("div", "hp-card-head");
  oilCardTitle_ = el("b");
  oilBadge_ = el("span", "hp-badge ok");
  cOilHead.append(oilCardTitle_, oilBadge_);
  cOil.append(cOilHead);
  rowOilLevel_ = makeMetricRow(cOil);
  rowOilQuality_ = makeMetricRow(cOil);
  rowOilTemp_ = makeMetricRow(cOil);
  rowOilPan_ = makeMetricRow(cOil);

  // 4. Clutch Card
  El cClutch = el("div", "hp-card");
  El cClutchHead = el("div", "hp-card-head");
  clutchCardTitle_ = el("b");
  clutchBadge_ = el("span", "hp-badge ok");
  cClutchHead.append(clutchCardTitle_, clutchBadge_);
  cClutch.append(cClutchHead);
  rowClutchLife_ = makeMetricRow(cClutch);
  rowClutchTemp_ = makeMetricRow(cClutch);

  // 5. Body, Glass & Dirt Card
  El cBody = el("div", "hp-card");
  El cBodyHead = el("div", "hp-card-head");
  bodyCardTitle_ = el("b");
  bodyBadge_ = el("span", "hp-badge ok");
  cBodyHead.append(bodyCardTitle_, bodyBadge_);
  cBody.append(cBodyHead);
  rowBodyDamage_ = makeMetricRow(cBody);
  rowBodyDirt_ = makeMetricRow(cBody);
  rowWindscreen_ = makeMetricRow(cBody);
  bodyMeta_ = el("div", "hp-body-meta");
  cBody.append(bodyMeta_);

  cards.append(cEng, cCool, cOil, cClutch, cBody);
  body.append(diagCard, cards);

  // Workshop Repair Footer Bar
  El workshop = el("div", "hp-workshop");
  workshop.style("paddingBottom", "12px");
  workshop.style("flexShrink", "0");
  workshopTitle_ = el("div", "hp-sec-title");
  El wBtns = el("div", "hp-workshop-btns");

  auto makeRepairBtn = [&](const std::string& cls, std::function<void()> fn) {
    El b = el("button", cls);
    b.type("button");
    b.onclick(std::move(fn));
    wBtns.append(b);
    return b;
  };
  btnRepairTyres_ = makeRepairBtn("btn ghost hp-wbtn", [this] {
    if (actions.repairTyres) actions.repairTyres();
  });
  btnRepairBrakes_ = makeRepairBtn("btn ghost hp-wbtn", [this] {
    if (actions.repairBrakes) actions.repairBrakes();
  });
  btnRepairClutch_ = makeRepairBtn("btn ghost hp-wbtn", [this] {
    if (actions.repairClutch) actions.repairClutch();
  });
  btnRepairCoolingOil_ = makeRepairBtn("btn ghost hp-wbtn", [this] {
    if (actions.repairCoolingAndOil) actions.repairCoolingAndOil();
  });
  btnRepairBodySusp_ = makeRepairBtn("btn ghost hp-wbtn", [this] {
    if (actions.repairBodyAndSuspension) actions.repairBodyAndSuspension();
  });
  btnRepairAll_ = makeRepairBtn("btn hp-wbtn-all", [this] {
    if (actions.repairAll) actions.repairAll();
  });

  workshop.append(workshopTitle_, wBtns);
  panel_.append(head, lampStrip, body, workshop);
  backdrop_.append(panel_);
  if (panelParent) panelParent.append(backdrop_);

  // ---- Compact Toggleable Corner Mini-HUD Widget (OFF by default) ----
  miniRoot_ = el("div", "hp-mini");
  miniRoot_.hidden(true);
  miniRoot_.onclick([this] { setOpen(true); });

  miniTitle_ = el("div", "hp-mini-head");
  El miniGrid = el("div", "hp-mini-grid");
  static constexpr std::array<const char*, 4> CORNER_NAMES = {"FL", "FR", "RL", "RR"};
  for (int i = 0; i < 4; i++) {
    MiniCorner& mc = miniCorners_[static_cast<size_t>(i)];
    mc.box = el("div", "hp-mini-corner");
    mc.tag = el("span", "hp-mini-tag", CORNER_NAMES[static_cast<size_t>(i)]);
    El tBar = el("span", "hp-mini-bar");
    mc.tyreFill = el("i");
    tBar.append(mc.tyreFill);
    El bBar = el("span", "hp-mini-bar");
    mc.brakeFill = el("i");
    bBar.append(mc.brakeFill);
    mc.box.append(mc.tag, tBar, bBar);
    miniGrid.append(mc.box);
  }
  El miniTemps = el("div", "hp-mini-temps");
  miniCoolant_ = el("span", "hp-mini-temp");
  miniOil_ = el("span", "hp-mini-temp");
  miniTemps.append(miniCoolant_, miniOil_);
  miniRoot_.append(miniTitle_, miniGrid, miniTemps);
  if (hudParent) {
    hudParent.append(miniRoot_);
    // Prevent bottom-right Faults pill from overlapping the rightmost HUD warning lamps at 1280x800
    if (El scoreEl = hudParent.querySelector(".score")) {
      scoreEl.style("right", "14px");
      scoreEl.style("bottom", "214px");
    }
  }

  applyLanguage();
}

HealthPanel::~HealthPanel() {
  if (backdrop_) backdrop_.remove();
  if (miniRoot_) miniRoot_.remove();
}

std::string HealthPanel::t(const std::string& key, const TrParams& p) const {
  const std::string lg = lang_ ? lang_() : "en";
  return tr(key, lg, p);
}

HealthPanel::MetricRow HealthPanel::makeMetricRow(const El& parent) {
  MetricRow r;
  r.root = el("div", "hp-metric");
  El top = el("div", "hp-metric-top");
  r.label = el("span", "hp-metric-lbl");
  r.value = el("span", "hp-metric-val");
  top.append(r.label, r.value);
  El track = el("div", "hp-bar");
  r.barFill = el("i");
  track.append(r.barFill);
  r.root.append(top, track);
  parent.append(r.root);
  return r;
}

HealthPanel::LampPill HealthPanel::makeLampPill(const El& parent, const char* svg) {
  LampPill p;
  p.box = el("div", "hp-lamp-pill");
  El ico = el("span", "hp-lamp-ico");
  ico.innerHTML(svg);
  El txt = el("div", "hp-lamp-txt");
  p.label = el("b");
  p.status = el("small");
  txt.append(p.label, p.status);
  p.box.append(ico, txt);
  parent.append(p.box);
  return p;
}

void HealthPanel::setOpen(bool open) {
  if (open_ == open) return;
  open_ = open;
  backdrop_.hidden(!open_);
  if (open_) {
    lastDom_ = -1e9;
    applyLanguage();
    if (hasTelemetry_) renderPanel(lastTelemetry_);
    else renderPanel(HealthTelemetry{});
  } else {
    if (onClose) onClose();
  }
}

void HealthPanel::setMiniHudEnabled(bool on) {
  miniHudOn_ = on;
  miniToggleBtn_.toggleClass("on", miniHudOn_);
  setText(miniToggleBtn_, t(miniHudOn_ ? "health.miniOn" : "health.miniOff"));
  const bool showMini = miniHudOn_ && (!hasTelemetry_ || lastTelemetry_.drivingVehicle);
  miniRoot_.hidden(!showMini);
  if (showMini) {
    renderMiniHud(hasTelemetry_ ? lastTelemetry_ : HealthTelemetry{});
  }
}

void HealthPanel::applyLanguage() {
  const std::string lg = lang_ ? lang_() : "en";
  if (lg == lastLang_) return;
  lastLang_ = lg;
  lastSvg_.clear();

  setText(titleEl_, t("health.title"));
  setText(miniToggleBtn_, t(miniHudOn_ ? "health.miniOn" : "health.miniOff"));
  setText(repairAllHeaderBtn_, t("health.repairAll"));
  closeBtn_.title(t("back"));
  closeBtn_.setAttribute("aria-label", t("back"));

  setText(lampCoolant_.label, t("health.lamp.coolant"));
  setText(lampOil_.label, t("health.lamp.oil"));
  setText(lampBrake_.label, t("health.lamp.brake"));
  setText(lampEngine_.label, t("health.lamp.engine"));
  setText(lampTyre_.label, t("health.lamp.tyre"));
  setText(lampAirbag_.label, t("health.lamp.airbag"));

  setText(diagramTitle_, t("health.diagram"));
  setText(legendOk_, t("health.ok"));
  setText(legendWarn_, t("health.warn"));
  setText(legendCrit_, t("health.critical"));

  setText(engineCardTitle_, t("health.engine"));
  setText(rowEngineHealth_.label, t("health.engineHealth"));
  setText(rowEngineTorque_.label, t("health.torque"));

  setText(coolingCardTitle_, t("health.cooling"));
  setText(rowCoolantTemp_.label, t("health.coolantTemp"));
  setText(rowCoolantLevel_.label, t("health.coolantLevel"));
  setText(rowRadiator_.label, t("health.radiator"));
  setText(rowFan_.label, t("health.fan"));

  setText(oilCardTitle_, t("health.oil"));
  setText(rowOilLevel_.label, t("health.oilLevel"));
  setText(rowOilQuality_.label, t("health.oilQuality"));
  setText(rowOilTemp_.label, t("health.oilTemp"));
  setText(rowOilPan_.label, t("health.oilPan"));

  setText(clutchCardTitle_, t("health.clutch"));
  setText(rowClutchLife_.label, t("health.clutchLife"));
  setText(rowClutchTemp_.label, t("health.clutchTemp"));

  setText(bodyCardTitle_, t("health.body"));
  setText(rowBodyDamage_.label, t("health.damage"));
  setText(rowBodyDirt_.label, t("health.dirt"));
  setText(rowWindscreen_.label, t("health.windscreen"));

  setText(workshopTitle_, t("health.workshop"));
  setText(btnRepairTyres_, t("health.repairTyres"));
  setText(btnRepairBrakes_, t("health.repairBrakes"));
  setText(btnRepairClutch_, t("health.repairClutch"));
  setText(btnRepairCoolingOil_, t("health.repairCoolingOil"));
  setText(btnRepairBodySusp_, t("health.repairBodySusp"));
  setText(btnRepairAll_, t("health.repairAll"));

  setText(miniTitle_, t("health.miniHud"));
  miniRoot_.title(t("health.title"));
}

void HealthPanel::update(const HealthTelemetry& telemetry, double now) {
  lastTelemetry_ = telemetry;
  hasTelemetry_ = true;
  const bool showMini = miniHudOn_ && telemetry.drivingVehicle;
  if (miniRoot_.hidden() == showMini) miniRoot_.hidden(!showMini);
  if (!open_ && !showMini) return;
  if (now - lastDom_ < 0.09) return;
  lastDom_ = now;
  applyLanguage();
  if (open_) renderPanel(telemetry);
  if (showMini) renderMiniHud(telemetry);
}

void HealthPanel::forceRefresh(const HealthTelemetry& telemetry) {
  lastTelemetry_ = telemetry;
  hasTelemetry_ = true;
  lastDom_ = -1e9;
  applyLanguage();
  if (open_) renderPanel(telemetry);
  const bool showMini = miniHudOn_ && telemetry.drivingVehicle;
  miniRoot_.hidden(!showMini);
  if (showMini) renderMiniHud(telemetry);
}

void HealthPanel::renderPanel(const HealthTelemetry& telemetry) {
  const VehicleHealth& h = telemetry.health;
  const VehicleHealthModifiers mod = h.modifiers();
  const HealthLampStates lamps = evaluateHealthLamps(h);

  setText(subtitleEl_, telemetry.vehicleName);
  subtitleEl_.hidden(telemetry.vehicleName.empty());

  const double integrity = clamp01(1.0 - h.totalDamage);
  setText(integrityPill_, t("health.integrity") + ": " + std::to_string(pctInt(integrity)) + "%");
  integrityPill_.className(std::string("hp-pill ") + (integrity < 0.50 ? "crit" : integrity < 0.85 ? "warn" : "ok"));

  const auto alerts = h.activeAlerts();
  const int alertN = static_cast<int>(alerts.size());
  setText(alertPill_, alertN > 0 ? t("health.alerts", {{"n", alertN}}) : t("health.noAlerts"));
  alertPill_.className(std::string("hp-pill ") + (alertN > 0 ? (lamps.anyWarning() ? "crit" : "warn") : "ok"));

  const std::string mode = (telemetry.damageMode == "off" || telemetry.damageMode == "realistic") ? telemetry.damageMode : "wear";
  setText(modePill_, t("damageMode." + mode));
  modePill_.className("hp-pill mode-" + mode);

  // Update 6 instrument-cluster lamp pills
  auto setPill = [&](LampPill& pill, LampLevel lvl, const std::string& detail) {
    const std::string cls = lampClass(lvl);
    pill.box.className(std::string("hp-lamp-pill") + (cls.empty() ? "" : " " + cls));
    setText(pill.status, detail);
  };
  setPill(lampCoolant_, lamps.coolant, std::to_string(roundInt(h.coolantTemp)) + "\xC2\xB0" + "C" + (h.fluidLeakCoolant ? " · " + t("health.leak") : ""));
  setPill(lampOil_, lamps.oil, std::to_string(pctInt(h.oilLevel)) + "% · " + std::to_string(roundInt(h.oilTemp)) + "\xC2\xB0" + "C");
  double maxBrkT = 0.0, minPad = 1.0;
  for (int i = 0; i < 4; i++) {
    maxBrkT = std::max(maxBrkT, h.brakeTemp[static_cast<size_t>(i)]);
    minPad = std::min(minPad, h.brakePad[static_cast<size_t>(i)]);
  }
  setPill(lampBrake_, lamps.brake, std::to_string(pctInt(minPad)) + "% · " + std::to_string(roundInt(maxBrkT)) + "\xC2\xB0" + "C");
  setPill(lampEngine_, lamps.engine, mod.forceStall ? t("health.stall") : (h.coolantTemp > 115.0 ? t("health.limp") : std::to_string(pctInt(h.engineHealth)) + "%"));
  double minTread = 1.0;
  bool anyDetached = false, anyBlown = false;
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    if (h.wheelDetached[idx]) anyDetached = true;
    if (h.tyreBlown[idx]) anyBlown = true;
    minTread = std::min(minTread, h.wheelDetached[idx] ? 0.0 : clamp01(1.0 - h.tyreWear[idx]));
  }
  setPill(lampTyre_, lamps.tyre, anyDetached ? t("health.detached") : anyBlown ? t("health.blown") : std::to_string(pctInt(minTread)) + "%");
  setPill(lampAirbag_, lamps.airbag, h.airbagDeployed ? t("health.airbagDeployed") : t("health.ok"));

  // Update Live Top-Down SVG Blueprint (only touch innerHTML when SVG changes)
  HealthDiagramLabels dLbl;
  dLbl.front = t("health.front");
  dLbl.rear = t("health.rear");
  dLbl.tyre = t("health.tyre");
  dLbl.brake = t("health.brake");
  dLbl.susp = t("health.susp");
  dLbl.ok = t("health.ok");
  dLbl.blown = t("health.blown");
  dLbl.detached = t("health.detached");
  dLbl.fade = t("health.fade");
  dLbl.bent = t("health.bent");
  dLbl.pullLeft = t("health.pullLeft");
  dLbl.pullRight = t("health.pullRight");
  dLbl.leak = t("health.leak");
  const std::string svg = buildDiagramSvg(h, dLbl);
  if (svg != lastSvg_) {
    lastSvg_ = svg;
    diagramBox_.innerHTML(svg);
  }

  // ---- Card 1: Engine & Powertrain ----
  setMetric(rowEngineHealth_.value, rowEngineHealth_.barFill, std::to_string(pctInt(h.engineHealth)) + "%", h.engineHealth, colorForHealth(h.engineHealth));
  setMetric(rowEngineTorque_.value, rowEngineTorque_.barFill, std::to_string(pctInt(mod.engineTorqueMul)) + "%", mod.engineTorqueMul, colorForHealth(mod.engineTorqueMul));
  if (mod.forceStall) {
    setText(engineBadge_, t("health.stall"));
    engineBadge_.className("hp-badge crit");
  } else if (h.coolantTemp > 115.0) {
    setText(engineBadge_, t("health.limp"));
    engineBadge_.className("hp-badge crit");
  } else if (h.engineHealth < 0.70) {
    setText(engineBadge_, t("health.warn"));
    engineBadge_.className("hp-badge warn");
  } else {
    setText(engineBadge_, t("health.ok"));
    engineBadge_.className("hp-badge ok");
  }

  // ---- Card 2: Cooling System ----
  const double coolBar = clamp01((h.coolantTemp - 20.0) / 115.0);
  setMetric(rowCoolantTemp_.value, rowCoolantTemp_.barFill, std::to_string(roundInt(h.coolantTemp)) + " \xC2\xB0" + "C", coolBar, colorForTemp(h.coolantTemp, 102.0, 115.0));
  setMetric(rowCoolantLevel_.value, rowCoolantLevel_.barFill, std::to_string(pctInt(h.coolantLevel)) + "%", h.coolantLevel, colorForHealth(h.coolantLevel));
  setMetric(rowRadiator_.value, rowRadiator_.barFill, std::to_string(pctInt(h.radiatorHealth)) + "%", h.radiatorHealth, colorForHealth(h.radiatorHealth));
  setMetric(rowFan_.value, rowFan_.barFill, std::to_string(pctInt(h.fanHealth)) + "%", h.fanHealth, colorForHealth(h.fanHealth));
  if (h.fluidLeakCoolant) {
    setText(coolingBadge_, t("health.leak"));
    coolingBadge_.className("hp-badge crit");
  } else if (lamps.coolant == LampLevel::Critical || lamps.coolant == LampLevel::Red) {
    setText(coolingBadge_, t("health.critical"));
    coolingBadge_.className("hp-badge crit");
  } else if (lamps.coolant == LampLevel::Amber) {
    setText(coolingBadge_, t("health.warn"));
    coolingBadge_.className("hp-badge warn");
  } else {
    setText(coolingBadge_, t("health.ok"));
    coolingBadge_.className("hp-badge ok");
  }

  // ---- Card 3: Engine Oil ----
  setMetric(rowOilLevel_.value, rowOilLevel_.barFill, std::to_string(pctInt(h.oilLevel)) + "%", h.oilLevel, colorForHealth(h.oilLevel));
  setMetric(rowOilQuality_.value, rowOilQuality_.barFill, std::to_string(pctInt(h.oilHealth)) + "%", h.oilHealth, colorForHealth(h.oilHealth));
  const double oilBar = clamp01((h.oilTemp - 20.0) / 125.0);
  setMetric(rowOilTemp_.value, rowOilTemp_.barFill, std::to_string(roundInt(h.oilTemp)) + " \xC2\xB0" + "C", oilBar, colorForTemp(h.oilTemp, 116.0, 128.0));
  setMetric(rowOilPan_.value, rowOilPan_.barFill, std::to_string(pctInt(h.oilPanHealth)) + "%", h.oilPanHealth, colorForHealth(h.oilPanHealth));
  if (h.fluidLeakOil) {
    setText(oilBadge_, t("health.leak"));
    oilBadge_.className("hp-badge crit");
  } else if (lamps.oil != LampLevel::Off) {
    setText(oilBadge_, t("health.critical"));
    oilBadge_.className("hp-badge crit");
  } else {
    setText(oilBadge_, t("health.ok"));
    oilBadge_.className("hp-badge ok");
  }

  // ---- Card 4: Clutch ----
  const double clutchLife = clamp01(1.0 - h.clutchWear);
  setMetric(rowClutchLife_.value, rowClutchLife_.barFill, std::to_string(pctInt(clutchLife)) + "%", clutchLife, colorForHealth(clutchLife));
  const double clutchBar = clamp01((h.clutchTemp - 20.0) / 340.0);
  setMetric(rowClutchTemp_.value, rowClutchTemp_.barFill, std::to_string(roundInt(h.clutchTemp)) + " \xC2\xB0" + "C", clutchBar, colorForTemp(h.clutchTemp, 210.0, 240.0));
  if (!telemetry.manualTransmission) {
    setText(clutchBadge_, t("health.clutchAuto"));
    clutchBadge_.className("hp-badge muted");
  } else if (h.clutchTemp > 240.0) {
    setText(clutchBadge_, t("health.fade"));
    clutchBadge_.className("hp-badge crit");
  } else if (h.clutchWear > 0.60) {
    setText(clutchBadge_, t("health.warn"));
    clutchBadge_.className("hp-badge warn");
  } else {
    setText(clutchBadge_, t("health.ok"));
    clutchBadge_.className("hp-badge ok");
  }

  // ---- Card 5: Body, Glass & Dirt ----
  const double dmg = clamp01(h.totalDamage);
  setMetric(rowBodyDamage_.value, rowBodyDamage_.barFill, std::to_string(pctInt(dmg)) + "%", dmg, colorForHealth(1.0 - dmg));
  const double dirt01 = clamp01(telemetry.dirt);
  setMetric(rowBodyDirt_.value, rowBodyDirt_.barFill, std::to_string(pctInt(dirt01)) + "%", dirt01, lerpHex(75, 196, 130, 186, 126, 62, dirt01));
  const double glassOk = clamp01(1.0 - h.windscreenCrack);
  setMetric(rowWindscreen_.value, rowWindscreen_.barFill, std::to_string(pctInt(glassOk)) + "%", glassOk, colorForHealth(glassOk));

  int lampsOk = 4;
  for (bool k : h.lampKilled) {
    if (k) lampsOk--;
  }
  std::string meta = t("health.lamps") + ": " + std::to_string(lampsOk) + "/4";
  if (h.airbagDeployed) meta += " · " + t("health.airbagDeployed");
  if (h.maxCrushCm > 0.5 || h.peakG > 0.5) {
    char buf[64];
    std::snprintf(buf, sizeof buf, " · %.1f G · %.0f cm", h.peakG, h.maxCrushCm);
    meta += buf;
  }
  setText(bodyMeta_, meta);
  if (h.airbagDeployed || dmg > 0.45) {
    setText(bodyBadge_, t("health.critical"));
    bodyBadge_.className("hp-badge crit");
  } else if (dmg > 0.12 || lampsOk < 4 || h.windscreenCrack > 0.10) {
    setText(bodyBadge_, t("health.warn"));
    bodyBadge_.className("hp-badge warn");
  } else {
    setText(bodyBadge_, t("health.ok"));
    bodyBadge_.className("hp-badge ok");
  }
}

void HealthPanel::renderMiniHud(const HealthTelemetry& telemetry) {
  const VehicleHealth& h = telemetry.health;
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    MiniCorner& mc = miniCorners_[idx];
    const double tread = h.wheelDetached[idx] ? 0.0 : clamp01(1.0 - h.tyreWear[idx]);
    const double pad = clamp01(h.brakePad[idx]);
    const bool tyreAlert = h.tyreBlown[idx] || h.wheelDetached[idx];
    const bool brakeFade = h.brakeTemp[idx] > 380.0;
    mc.tyreFill.style("width", std::to_string(pctInt(tread)) + "%");
    mc.tyreFill.style("background", tyreAlert ? "#ff3b30" : colorForHealth(tread));
    mc.brakeFill.style("width", std::to_string(pctInt(pad)) + "%");
    mc.brakeFill.style("background", brakeFade ? "#ff3b30" : colorForHealth(pad));
    mc.box.toggleClass("alert", tyreAlert || brakeFade);
  }
  setText(miniCoolant_, "H2O " + std::to_string(roundInt(h.coolantTemp)) + "\xC2\xB0" + "C");
  miniCoolant_.style("color", colorForTemp(h.coolantTemp, 105.0, 115.0));
  setText(miniOil_, "OIL " + std::to_string(roundInt(h.oilTemp)) + "\xC2\xB0" + "C " + std::to_string(pctInt(h.oilLevel)) + "%");
  miniOil_.style("color", (h.oilWarn || h.oilLevel < 0.35) ? "#ff4a3a" : colorForTemp(h.oilTemp, 118.0, 128.0));
}

}  // namespace fs
