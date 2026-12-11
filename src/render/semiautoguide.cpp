// SPDX-License-Identifier: AGPL-3.0-only
#include "render/semiautoguide.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace fs {

namespace {

const char* const RIBBON_VERT = R"GLSL(
varying vec2 vUv;
void main() {
  vUv = uv;
  gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0);
}
)GLSL";

const char* const RIBBON_FRAG = R"GLSL(
uniform vec3 uColor;
uniform float uTime;
uniform float uAlpha;
varying vec2 vUv;

void main() {
  // vUv.x: 0 = left edge .. 1 = right edge, vUv.y: distance ahead in metres (normalized 0..1)
  float across = abs(vUv.x - 0.5) * 2.0;
  float fadeNear = smoothstep(0.0, 0.08, vUv.y);
  float fadeFar = pow(max(0.0, 1.0 - vUv.y), 1.35);
  // Crisp glowing twin guide rails + subtle moving forward chevrons down the center
  float rail = smoothstep(0.76, 0.90, across) * (1.0 - smoothstep(0.95, 1.0, across));
  float centerBand = 1.0 - smoothstep(0.0, 0.78, across);
  float chevCoord = fract(vUv.y * 14.0 - uTime * 1.45 + across * 0.42);
  float chevron = smoothstep(0.18, 0.30, chevCoord) * (1.0 - smoothstep(0.36, 0.50, chevCoord)) * (1.0 - smoothstep(0.38, 0.78, across));
  float body = centerBand * 0.24 + chevron * 0.46 + rail * 0.82;
  float a = uAlpha * fadeNear * fadeFar * body;
  if (a < 0.008) discard;
  vec3 col = mix(uColor, vec3(1.0), clamp(chevron * 0.35 + rail * 0.28, 0.0, 0.6));
  gl_FragColor = vec4(col, a);
}
)GLSL";

Color guideColor(const SemiAutoState& st) {
  if (st.brakeAssist > 0.25 || st.reason == "obstacle" || st.reason == "overspeed") return Color(0xff3830);
  if (st.brakeAssist > 0.04 || st.reason == "curve" || st.reason == "limit" || st.reason == "edge") return Color(0xffae20);
  if (st.targetBranch != 0 || st.reason == "turn") return Color(0x36b8ff);
  return Color(0x22e59b);
}

}  // namespace

SemiAutoGuide::SemiAutoGuide() {
  group->name = "semi_auto_guide";
  group->visible = false;
  uColor_ = uniform(Color(0x22e59b));
  uTime_ = uniform(0.0);
  uAlpha_ = uniform(0.78);

  MaterialParams p;
  p.transparent = true;
  p.depthWrite = false;
  p.side = Side::Double;
  p.fog = true;
  p.toneMapped = false;
  p.polygonOffset = true;
  p.polygonOffsetFactor = -3;
  p.polygonOffsetUnits = -8;
  MaterialPtr mat = shaderMaterial(RIBBON_VERT, RIBBON_FRAG, {{"uColor", uColor_}, {"uTime", uTime_}, {"uAlpha", uAlpha_}}, p);

  auto geo = make<BufferGeometry>();
  ribbon_ = make<Mesh>(geo, mat);
  ribbon_->name = "semi_auto_ribbon";
  ribbon_->renderOrder = 3;
  ribbon_->frustumCulled = false;
  group->add(ribbon_);
}

void SemiAutoGuide::hide() { group->visible = false; }

void SemiAutoGuide::update(const SemiAutoState& st, bool visible, double time, const std::function<double(double, double)>& heightAt) {
  if (!visible || st.planPath.size() < 2) {
    group->visible = false;
    return;
  }

  const auto& pts = st.planPath;
  const size_t n = pts.size();
  const double halfW = std::clamp(st.laneWidth * 0.36, 0.72, 1.30);

  std::vector<float> pos;
  std::vector<float> uv;
  std::vector<uint32_t> idx;
  pos.reserve(n * 2 * 3);
  uv.reserve(n * 2 * 2);
  idx.reserve((n - 1) * 6);

  double totalLen = 0.0;
  std::vector<double> dists(n, 0.0);
  for (size_t i = 1; i < n; i++) {
    totalLen += std::hypot(pts[i][0] - pts[i - 1][0], pts[i][1] - pts[i - 1][1]);
    dists[i] = totalLen;
  }
  const double invLen = totalLen > 1e-3 ? 1.0 / totalLen : 1.0;

  double lastValidY = 0.0;
  bool haveY = false;
  for (size_t i = 0; i < n; i++) {
    const double x = pts[i][0], z = pts[i][1];
    double tx = 0.0, tz = -1.0;
    if (i + 1 < n) {
      tx = pts[i + 1][0] - x;
      tz = pts[i + 1][1] - z;
    } else if (i > 0) {
      tx = x - pts[i - 1][0];
      tz = z - pts[i - 1][1];
    }
    const double tl = std::hypot(tx, tz);
    if (tl > 1e-5) {
      tx /= tl;
      tz /= tl;
    }
    // Right vector perpendicular to tangent (tx, tz)
    const double rx = -tz;
    const double rz = tx;
    const double lx = x - rx * halfW, lz = z - rz * halfW;
    const double rxp = x + rx * halfW, rzp = z + rz * halfW;
    double yL = heightAt ? heightAt(lx, lz) : 0.0;
    double yR = heightAt ? heightAt(rxp, rzp) : 0.0;
    if (!std::isfinite(yL)) yL = haveY ? lastValidY : 0.0;
    else {
      lastValidY = yL;
      haveY = true;
    }
    if (!std::isfinite(yR)) yR = lastValidY;

    const float v = static_cast<float>(dists[i] * invLen);
    pos.insert(pos.end(), {static_cast<float>(lx), static_cast<float>(yL + 0.095), static_cast<float>(lz)});
    pos.insert(pos.end(), {static_cast<float>(rxp), static_cast<float>(yR + 0.095), static_cast<float>(rzp)});
    uv.insert(uv.end(), {0.0f, v, 1.0f, v});
  }

  for (size_t i = 0; i + 1 < n; i++) {
    const uint32_t a = static_cast<uint32_t>(i * 2);
    idx.insert(idx.end(), {a, a + 1, a + 3, a, a + 3, a + 2});
  }

  BufferGeometry& geo = *ribbon_->geometry;
  geo.setAttribute("position", attr(std::move(pos), 3));
  geo.setAttribute("uv", attr(std::move(uv), 2));
  geo.setIndex(idx);
  geo.computeBoundingSphere();

  std::get<Color>(uColor_->value).copy(guideColor(st));
  uTime_->value = time;
  uAlpha_->value = st.active ? 0.84 : 0.62;
  group->visible = true;
}

}  // namespace fs
