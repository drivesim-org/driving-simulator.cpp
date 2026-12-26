// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/windscreen.ts @ v1.7.7
#include "render/windscreen.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "core/js.h"
#include "engine/renderer.h"
#include "render/car.h"
#include "render/fleet.h"
#include "render/truck.h"

/**
 * @file windscreen.cpp
 * Implementation of windscreen overlay mesh extraction (`findGlass`), procedural
 * raindrop/blur/snow/wiper GLSL shader, and clean-background capture (`WindscreenView`).
 */
namespace fs {

namespace {

/**
 * Inward normal offset (metres) placing the weather overlay 14 mm inside the
 * vehicle's physical windscreen glass so interior A-pillars, dashboard, and
 * steering wheel cleanly depth-occlude the effect without coplanar z-fighting.
 */
constexpr double INSET = 0.014;

/**
 * Triangulate a regular grid of surface points `rows` (bottom to top, left to
 * right as seen from the driver's seat) displaced by `inward * INSET`.
 * Assigns normalized `[0, 1]^2` UVs (`u` left-to-right, `v` bottom-to-top)
 * matching the `Windscreen` simulation grid (`48 x 24`) and wiper pivot space.
 */
GeometryPtr sheet(const std::vector<std::vector<Vector3>>& rows, const Vector3& inward) {
  std::vector<float> pos;
  std::vector<float> uv;
  std::vector<uint32_t> idx;
  const size_t n = rows[0].size();
  for (size_t j = 0; j < rows.size(); j++) {
    for (size_t i = 0; i < rows[j].size(); i++) {
      const Vector3& p = rows[j][i];
      pos.insert(pos.end(), {static_cast<float>(p.x + inward.x * INSET), static_cast<float>(p.y + inward.y * INSET), static_cast<float>(p.z + inward.z * INSET)});
      uv.insert(uv.end(), {static_cast<float>(static_cast<double>(i) / static_cast<double>(n - 1)), static_cast<float>(static_cast<double>(j) / static_cast<double>(rows.size() - 1))});
    }
  }
  for (size_t j = 0; j + 1 < rows.size(); j++) {
    for (size_t i = 0; i + 1 < n; i++) {
      const uint32_t a = static_cast<uint32_t>(j * n + i);
      const uint32_t m = static_cast<uint32_t>(n);
      idx.insert(idx.end(), {a, a + 1, a + m + 1, a, a + m + 1, a + m});
    }
  }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("uv", attr(std::move(uv), 2));
  g->setIndex(idx);
  return g;
}

/**
 * Construct a crowned 3x2 windscreen surface for `PlayerCar` directly from its
 * `CarShell` dimensions (`cowlY`/`cowlCrownY` at `zCowl` up to `roofY` at `zRoofFront`).
 * Horizontally narrowed by `k = 0.93` to stay cleanly inside the A-pillars; computes
 * the raked inward normal `(0, -dz, dy)` oriented toward `+Z` (the cabin).
 */
GlassShape carGlass(const CarShell& sh) {
  const double hw = sh.halfWidth;
  // (kept clear of the A pillars standing on its edges)
  const double k = 0.93;
  const std::vector<Vector3> foot = {Vector3(-hw * 0.9 * k, sh.cowlY, sh.zCowl), Vector3(0, sh.cowlCrownY, sh.zCowl), Vector3(hw * 0.9 * k, sh.cowlY, sh.zCowl)};
  const std::vector<Vector3> top = {Vector3(-hw * 0.74 * k, sh.roofY - 0.055, sh.zRoofFront), Vector3(0, sh.roofY - 0.004, sh.zRoofFront),
                                    Vector3(hw * 0.74 * k, sh.roofY - 0.055, sh.zRoofFront)};
  const double dy = top[1].y - foot[1].y;
  const double dz = top[1].z - foot[1].z;
  Vector3 inward = Vector3(0, -dz, dy).normalize();
  if (inward.z < 0) inward.negate();
  return {sheet({foot, top}, inward), hw * (0.9 + 0.74) * k, std::hypot(dy, dz)};
}

/** An upright pane across the front of a cab: x0 … x1, y0 … y1, standing at z (the cab behind it, +z). */
GlassShape flatGlass(double x0, double x1, double y0, double y1, double z) {
  const std::vector<Vector3> foot = {Vector3(x0, y0, z), Vector3(x1, y0, z)};
  const std::vector<Vector3> top = {Vector3(x0, y1, z), Vector3(x1, y1, z)};
  return {sheet({foot, top}, Vector3(0, 0, 1)), x1 - x0, y1 - y0};
}

/** The target the scene behind the glass is drawn into for its blur: kept at the drawing size, reused between frames. */
RenderTargetPtr ensureTarget(RenderTargetPtr t, int w, int h) {
  if (t && t->width == w && t->height == h) return t;
  if (t) t->dispose();
  auto next = std::make_shared<RenderTarget>(w, h, true);
  next->texture->minFilter = Filter::Linear;
  next->texture->magFilter = Filter::Linear;
  next->texture->generateMipmaps = false;
  return next;
}

/**
 * Windscreen overlay vertex and fragment shaders (`VERT`, `FRAG`).
 *
 * Fragment shading stages (operating in metric glass coordinates `p = vUv * uSize`):
 *  1. State & generation lookup: reads linearly filtered `uState` (R=film, G=snow,
 *     B=dirt+smear, A=drop density) and nearest-filtered integer wipe count `gen`
 *     from `uGen`. Incrementing `gen` on every wiper sweep shifts the hash seeds in
 *     `drops()` and flake placement so new precipitation spawns in fresh positions.
 *  2. Three-layer procedural raindrops (`drops()`):
 *     - Two static circular layers (`9 mm` and `5.5 mm` cells, scaled by `1 - 0.8*uRun`);
 *     - One wind-advected streaking layer (`12 mm` cells offset by `-uFlow`, elongated
 *       vertically by `stretch = (0.75, 1 + 1.6*uRun)` as vehicle speed rises).
 *     Each droplet outputs its lens slope `xy = (d / r) * mask` and coverage `z`.
 *  3. Refraction & 9-tap rotated disc blur (`behind()`):
 *     Offsets screen UV `sp = gl_FragCoord.xy / uRes` by `-n * 0.022` (inverting the
 *     image through each convex droplet lens) and averages 1 center + 8 aspect-corrected
 *     golden-ratio-distributed taps rotated per-pixel by `hash(gl_FragCoord.xy)` with
 *     blur radius `(film*16 + grime*7 + snow*10 + dm*2) / uRes.y`.
 *  4. Water veil, arc-shaped dry-wiper grime (`sin(length(p - uArm0.xy) * 1500)`),
 *     and internal droplet caustics (lower-edge bright refraction + top-edge glint).
 *  5. Snow cover: combines discrete 6 mm hashed flakes with 3 cm value-noise patches
 *     that coalesce continuously as `snow` rises, tinted by daylight `uLight`.
 *  6. Analytic anti-aliased wiper arms & blades (`wiper()`): evaluates exact distance
 *     to each arm ray from `arm.xy` at angle `arm.z` (`fwidth(off)` anti-aliasing),
 *     drawing a 7 mm bar from `0..rOut` and an 11 mm rubber blade from `rIn..rOut`.
 *     Parked wipers pass `arm.w = 0`, letting the vehicle's own 3D parked blades show.
 */
const char* const VERT = R"GLSL(
varying vec2 vUv;
void main() {
  vUv = uv;
  gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0);
}
)GLSL";
const char* const FRAG = R"GLSL(
uniform sampler2D uState;
uniform sampler2D uGen;
uniform sampler2D uBg;
uniform vec2 uSize;
uniform vec2 uRes;
uniform float uHaveBg;
uniform float uLight;
uniform vec2 uFlow;
uniform float uRun;
uniform float uGravity;
uniform vec4 uArm0;
uniform vec4 uArm1;
uniform vec2 uIn;
uniform sampler2D uCrack;
uniform float uCrackLevel;
varying vec2 vUv;

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
vec2 hash2(vec2 p) { return fract(sin(vec2(dot(p, vec2(127.1, 311.7)), dot(p, vec2(269.5, 183.3)))) * 43758.5453); }

// one layer of drops: cells of 'cell' metres, a drop in a cell when its number is under the density
// returns the slope of the drop's surface (xy), coverage (z) and normalized radius squared (w)
vec4 drops(vec2 p, float cell, float den, float gen, vec2 stretch, float seed) {
  vec2 id = floor(p / cell);
  vec2 f = fract(p / cell) - 0.5;
  vec2 h = hash2(id + seed + gen * 7.13);
  float there = step(hash(id * 1.37 + seed + gen * 3.71), den);
  float r = mix(0.14, 0.38, h.x * h.x);
  vec2 c = (hash2(id + 11.0 + gen) - 0.5) * (1.0 - 2.0 * r);
  vec2 d = (f - c) / stretch;
  float q = dot(d, d) / (r * r);
  float body = 1.0 - smoothstep(0.78, 1.0, q);
  float m = there * body;
  // Subtle gravity-drawn tail below each drop: elongated vertical smear beneath the bead
  vec2 tailD = d + vec2(0.0, 0.55);
  float tailQ = dot(tailD / vec2(0.32, 1.0), tailD / vec2(0.32, 1.0)) / (r * r);
  float tail = there * (1.0 - smoothstep(0.05, 1.0, tailQ)) * smoothstep(0.25, 0.75, h.y) * 0.35;
  return vec4(d / r * max(m, tail * 0.5), clamp(m + tail, 0.0, 1.0), q);
}

vec3 behind(vec2 sp, float rad) {
  if (uHaveBg < 0.5) return vec3(0.4, 0.43, 0.47) * uLight;
  vec3 c = texture2D(uBg, sp).rgb;
  if (rad < 0.0006) return c;
  float a0 = hash(gl_FragCoord.xy) * 6.2832;
  float asp = uRes.x / uRes.y;
  for (int i = 0; i < 8; i++) {
    float a = a0 + float(i) * 0.7854;
    float r = rad * (0.45 + 0.55 * fract(float(i) * 0.618 + 0.3));
    c += texture2D(uBg, clamp(sp + vec2(cos(a) / asp, sin(a)) * r, 0.001, 0.999)).rgb;
  }
  return c / 9.0;
}

// a wiper: its arm from the pivot, the rubber of the blade along it
float wiper(vec2 p, vec4 arm, float rIn) {
  vec2 d = vec2(cos(arm.z), sin(arm.z));
  vec2 q = p - arm.xy;
  float along = dot(q, d);
  float off = abs(q.x * d.y - q.y * d.x);
  float aa = fwidth(off) + 0.0005;
  float bar = (1.0 - smoothstep(0.007, 0.007 + aa, off)) * step(0.0, along) * step(along, arm.w);
  float blade = (1.0 - smoothstep(0.011, 0.011 + aa, off)) * step(rIn, along) * step(along, arm.w);
  return max(bar, blade * 0.9);
}

void main() {
  vec2 p = vUv * uSize;
  vec4 st = texture2D(uState, vUv);
  float gen = floor(texture2D(uGen, vUv).r * 255.0 + 0.5);
  float film = st.r;
  float snow = st.g;
  float grime = st.b;
  float den = st.a;
  float still = 1.0 - 0.8 * uRun;
  // Gravity drainage: at standstill every drop runs strictly downward (-Y). When driving fast the
  // airflow tears drops upward/sideways along uFlow instead.
  vec2 grav = vec2(0.0, uGravity * (1.0 - uRun));
  // Three layers: medium beads (9 mm), tiny mist beads (5.5 mm), and fast gravity/airflow streaks (12 mm).
  vec4 a = drops(p + grav, 0.009, den * still, gen, vec2(1.0), 0.0);
  vec4 b = drops(p + vec2(0.0031, 0.0047) + grav * 0.8, 0.0055, den * 0.72 * still, gen, vec2(1.0), 5.0);
  vec4 c = drops(p + grav * 1.2 - uFlow * uRun, 0.013, den * mix(0.30, 1.0, uRun), gen, vec2(0.62, 1.0 + 2.2 * uRun), 9.0);
  vec2 n = a.xy + b.xy + c.xy;
  float dm = clamp(a.z + b.z + c.z, 0.0, 1.0);
  float dropQ = min(min(a.w, b.w), c.w);
  vec2 sp = gl_FragCoord.xy / uRes;
  vec4 crk = texture2D(uCrack, vUv);
  float crackA = clamp(crk.r * uCrackLevel, 0.0, 1.0);
  vec2 crackN = (crk.gb * 2.0 - 1.0) * crackA;
  float pvbIntact = mix(1.0, crk.a, step(0.01, uCrackLevel));
  // water film blurs softly; a drop is a small clear lens that flips/refracts the scene behind it
  float rad = (film * 11.0 + grime * 6.0 + snow * 10.0 + dm * 0.8 + crackA * 5.0) / uRes.y;
  vec3 col = behind(sp - n * 0.017 - crackN * 0.014, rad);
  // subtle grey veil of water and dirt; the dirt wiped dry lies in arcs
  float streak = 0.7 + 0.3 * sin(length(p - uArm0.xy) * 1500.0);
  float g = clamp(grime * streak, 0.0, 1.0);
  col = mix(col, col * 0.86 + vec3(0.055, 0.065, 0.075) * uLight, film * 0.32);
  col = mix(col, col * 0.82 + vec3(0.07, 0.065, 0.055) * uLight, g * 0.45);
  // Realistic translucent droplet optics:
  //  - lower meniscus: subtle dark refractive crescent along the bottom rim
  //  - upper/outer rim: faint cool caustic brightening
  //  - crisp small white specular highlight near the upper-left/top of the bead
  float lowerDark = smoothstep(0.15, 0.95, -n.y);
  float rimEdge = smoothstep(0.55, 1.0, sqrt(min(dropQ, 1.0)));
  float upperGlint = smoothstep(0.55, 0.98, n.y) * smoothstep(0.65, 0.15, abs(n.x));
  float sideSheen = smoothstep(0.45, 0.95, abs(n.x)) * smoothstep(0.75, 0.15, abs(n.y - 0.25));
  col *= 1.0 - 0.42 * lowerDark * dm - 0.18 * rimEdge * dm;
  col += vec3(0.75, 0.85, 0.95) * uLight * (0.10 * upperGlint + 0.14 * sideSheen) * dm;
  col += vec3(1.0, 1.0, 1.02) * (0.85 * upperGlint + 0.20 * upperGlint * rimEdge) * (0.35 + 0.65 * uLight) * dm;
  // Core is mostly clear (world shows through); only the meniscus/edge is more opaque.
  float dropAlpha = dm * (0.16 + 0.26 * rimEdge + 0.16 * lowerDark);
  float alpha = max(max(film * 0.34, dropAlpha), g * 0.42);
  // snow: single flakes first, then a cover that grows together in patches
  vec2 fid = floor(p / 0.006);
  vec2 fh = hash2(fid + gen * 2.1);
  float fr = mix(0.12, 0.35, fh.y);
  float flake = step(hash(fid + 4.4 + gen), snow * 2.5) * (1.0 - smoothstep(fr * 0.6, fr, length(fract(p / 0.006) - 0.5 - (fh - 0.5) * 0.3)));
  vec2 cid = p / 0.03;
  vec2 ci = floor(cid);
  vec2 cf = smoothstep(0.0, 1.0, fract(cid));
  float nz = mix(mix(hash(ci), hash(ci + vec2(1.0, 0.0)), cf.x), mix(hash(ci + vec2(0.0, 1.0)), hash(ci + 1.0), cf.x), cf.y);
  float cover = smoothstep(0.32, 0.8, snow + (nz - 0.5) * 0.35);
  float s = max(cover, flake * 0.9);
  vec3 snowCol = vec3(0.9, 0.92, 0.95) * (0.12 + 0.88 * uLight) * (0.9 + 0.1 * nz) + col * 0.15;
  col = mix(col, snowCol, s);
  alpha = max(alpha, s);
  // 3.2.0 (PE 0.3.0): Laminated PVB spiderweb cracks & bevel glints (drawn under animated wiper blades!)
  float crackGlint = clamp(length(crackN) * 1.45, 0.0, 1.0);
  vec3 crackCol = mix(vec3(0.76, 0.84, 0.90), vec3(0.98, 0.99, 1.0), crackGlint) * (0.28 + 0.72 * uLight);
  col = mix(col, crackCol, crackA * 0.84);
  alpha = max(alpha, crackA * 0.90);
  // Torn PVB punch-through aperture leaves a clean open hole through the fractured glass
  alpha *= pvbIntact;
  float arm = max(wiper(p, uArm0, uIn.x), wiper(p, uArm1, uIn.y));
  col = mix(col, vec3(0.02), arm);
  alpha = max(alpha, arm);
  if (alpha < 0.004) discard;
  gl_FragColor = vec4(col, alpha);
}
)GLSL";

/**
 * The picture behind the glass, as the shader reads it.  (In the original it is a copy of a target drawn in
 * sRGB – its numbers are sRGB, and the shader writes what it mixes of them as they are.  This renderer draws a
 * target in linear numbers: they are brought to sRGB as they are read, and the shader's own arithmetic stays
 * as it is.)
 */
std::string fragment() {
  std::string fs = FRAG;
  fs = replaceAll(fs, "texture2D(uBg, ", "fsBgTexel(");
  const std::string after = "varying vec2 vUv;\n";
  const size_t at = fs.find(after);
  fs.insert(at + after.size(), "vec4 fsBgTexel(vec2 p) { return sRGBTransferOETF(texture2D(uBg, p)); }\n");
  return fs;
}

constexpr int STATE_COLS = 48;
constexpr int STATE_ROWS = 24;

/** Per-view gravity drainage offset (metres) for drops falling straight down (-Y) on the glass. */
std::unordered_map<const void*, double>& fallOffsets() {
  static auto* m = new std::unordered_map<const void*, double>();
  return *m;
}
double& fallOffset(const void* view) { return fallOffsets()[view]; }

/** Shader uniform shared by windowscreen views: how far drops have slid down the glass (mod 50 m). */
UniformPtr gravityUniform() {
  static UniformPtr u = uniform(0.0);
  return u;
}

}  // namespace

/**
 * Locate or synthesize the windscreen `GlassShape` for `model`.
 *
 * For non-car, non-tram vehicles, walks all child meshes sharing the global
 * `GLASS()` material, transforms their bounding boxes into `root`-local space,
 * and picks the largest thin (`dz <= 0.12 m`), wide (`w >= 0.6 m`) front pane
 * positioned at least `0.2 m` ahead of `model.eye` and straddling `eye.y`,
 * inset 2 cm from frame edges and +1 cm toward the cabin.
 */
std::optional<GlassShape> findGlass(VehicleModel& model) {
  if (auto* car = dynamic_cast<PlayerCar*>(&model)) return carGlass(car->exterior.shell);
  Group& root = *model.root;
  // the tram's cab has no glass of its own: the opening between its pillars (render/fleet.h TramCab)
  if (root.name == "tram cab") return flatGlass(-1.05, 1.05, 1.27, 2.78, -4.62);
  root.updateMatrixWorld(true);
  const Matrix4 inv = Matrix4().copy(root.matrixWorld).invert();
  const Vector3& eye = model.eye;
  std::optional<Box3> best;
  double bestArea = 0;
  const Material* glass = GLASS().get();
  root.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    Mesh& m = static_cast<Mesh&>(o);
    if (m.material.get() != glass || !m.geometry) return;
    BufferGeometry& g = *m.geometry;
    if (!g.boundingBox) g.computeBoundingBox();
    if (!g.boundingBox) return;
    Box3 b = *g.boundingBox;
    b.applyMatrix4(Matrix4().multiplyMatrices(inv, m.matrixWorld));
    const double w = b.max.x - b.min.x;
    const double h = b.max.y - b.min.y;
    // a pane across the front, ahead of the eyes, at their height
    if (b.max.z - b.min.z > 0.12 || w < 0.6 || b.max.z > eye.z - 0.2 || b.max.y < eye.y || b.min.y > eye.y) return;
    if (w * h > bestArea) {
      bestArea = w * h;
      best = b;
    }
  });
  if (!best) return std::nullopt;
  const Box3& b = *best;
  return flatGlass(b.min.x + 0.02, b.max.x - 0.02, b.min.y + 0.02, b.max.y - 0.02, b.max.z + 0.01);
}

/**
 * Initialize the reusable `48 x 24` simulation data textures and `ShaderMaterial`.
 *
 * Texture filter invariants:
 *  - `stateTex_` uses `Filter::Linear` so film/snow/grime transitions smoothly across cells.
 *  - `genTex_` MUST use `Filter::Nearest`: interpolating integer generation IDs
 *    between adjacent cells would produce spurious intermediate hash seeds along
 *    wiper sweep boundaries.
 *  - Material sets `transparent = true`, `depthWrite = false`, `fog = false`,
 *    and `toneMapped = false` because `uBg` is already converted via `sRGBTransferOETF`
 *    inside `fragment()` and blended directly onto the final cockpit view.
 */
WindscreenView::WindscreenView() {
  stateTex_ = dataTexture(std::vector<uint8_t>(STATE_COLS * STATE_ROWS * 4), STATE_COLS, STATE_ROWS, PixelFormat::RGBA);
  genTex_ = dataTexture(std::vector<uint8_t>(STATE_COLS * STATE_ROWS), STATE_COLS, STATE_ROWS, PixelFormat::Red);
  emptyCrackTex_ = dataTexture(std::vector<uint8_t>{0, 128, 128, 255}, 1, 1, PixelFormat::RGBA);
  stateTex_->magFilter = Filter::Linear;
  stateTex_->minFilter = Filter::Linear;
  genTex_->magFilter = Filter::Nearest;
  genTex_->minFilter = Filter::Nearest;
  emptyCrackTex_->magFilter = Filter::Linear;
  emptyCrackTex_->minFilter = Filter::Linear;
  fallOffset(this) = 0.0;
  u_.uState = uniform(stateTex_);
  u_.uGen = uniform(genTex_);
  u_.uCrack = uniform(emptyCrackTex_);
  material_ = shaderMaterial(VERT, fragment(),
                             {{"uState", u_.uState},
                              {"uGen", u_.uGen},
                              {"uBg", u_.uBg},
                              {"uSize", u_.uSize},
                              {"uRes", u_.uRes},
                              {"uHaveBg", u_.uHaveBg},
                              {"uLight", u_.uLight},
                              {"uFlow", u_.uFlow},
                              {"uRun", u_.uRun},
                              {"uGravity", gravityUniform()},
                              {"uArm0", u_.uArm0},
                              {"uArm1", u_.uArm1},
                              {"uIn", u_.uIn},
                              {"uCrack", u_.uCrack},
                              {"uCrackLevel", u_.uCrackLevel}},
                             {.transparent = true, .side = Side::Double, .depthWrite = false, .fog = false, .toneMapped = false});
}

WindscreenView::~WindscreenView() { attach(nullptr); }

WiperMode WindscreenView::cycle() {
  mode = nextWiperMode(mode);
  if (screen) screen->wipers.set(mode);
  return mode;
}

double WindscreenView::obscured() const {
  return std::max(screen ? screen->obscured() : 0.0, lastCrackObscuration_);
}

/**
 * Per-frame windscreen simulation update, GPU upload, and clean background capture.
 *
 * Kinematics estimation:
 *  - Derives forward speed and relative crosswind by differentiating `root.matrixWorld`
 *    position across consecutive frames and projecting onto vehicle `fwd = (0, 0, -1)`
 *    and `right = (1, 0, 0)`. Spikes > `120 m/s` (respawns/teleports) are clamped to `0`.
 *  - Skips GPU texture uploads and off-screen capture outside the driver's seat
 *    (`!f.cockpit`), while still stepping `Windscreen` so weather accumulates realistically
 *    when switching between chase and cockpit cameras.
 *  - Calls `keepPicture()` only when `obscured > 0.002` or wipers are actively moving,
 *    saving a full extra scene pass in dry weather.
 */
double WindscreenView::frame(const WindscreenFrame& f) {
  VehicleModel* model = f.detail ? f.model : nullptr;
  if (model != model_) attach(model);
  Windscreen* s = screen.get();
  Mesh* mesh = mesh_.get();
  if (!s || !mesh || !model) {
    blindFor = 0;
    return 0;
  }
  // how the vehicle moves: from where its model was a frame ago
  const Group& root = *model->root;
  Vector3 pos;
  pos.setFromMatrixPosition(root.matrixWorld);
  const double dt = std::max(1e-3, f.dt);
  double speed = 0;
  double cross = 0;
  if (havePos_) {
    const double vx = (pos.x - lastPos_.x) / dt;
    const double vz = (pos.z - lastPos_.z) / dt;
    Vector3 fwd(0, 0, -1);
    fwd.transformDirection(root.matrixWorld);
    Vector3 right(1, 0, 0);
    right.transformDirection(root.matrixWorld);
    speed = vx * fwd.x + vz * fwd.z;
    // (a jump – a new place, a reset – is no speed)
    if (std::abs(speed) > 120) speed = 0;
    // the air across the glass, as the vehicle meets it
    cross = (f.windX - vx) * right.x + (f.windZ - vz) * right.z;
    if (!std::isfinite(cross) || std::abs(cross) > 60) cross = 0;
  }
  lastPos_.copy(pos);
  havePos_ = true;
  const ScreenWeather w = {.rain = f.rain, .snow = f.snow, .temperature = f.temperature, .roadWet = f.roadWet, .speed = speed, .crossWind = cross, .heater = f.heater};
  s->wipers.set(mode);
  s->step(f.dt, w, f.washer);
  // Dry weather (no rain, no snow, no washer jet): never leave stale water beads or film on the
  // glass.  A real windscreen left in dry air clears its remaining drops long before the next
  // drive; here we clear them immediately so no water is drawn when there is no precipitation.
  const bool dry = f.rain <= 0.001 && f.snow <= 0.001 && !f.washer;
  if (dry) {
    std::fill(s->drops.begin(), s->drops.end(), 0.0f);
    std::fill(s->film.begin(), s->film.end(), 0.0f);
    std::fill(s->snow.begin(), s->snow.end(), 0.0f);
    std::fill(s->dirt.begin(), s->dirt.end(), 0.0f);
    std::fill(s->smear.begin(), s->smear.end(), 0.0f);
  }
  const double crackLvl = (f.crackTex && f.crackIntensity > 0.005) ? std::clamp(f.crackIntensity, 0.0, 1.0) : 0.0;
  lastCrackObscuration_ = std::clamp(f.crackObscuration, 0.0, 1.0);
  const double ob = std::max(s->obscured(), lastCrackObscuration_);
  blindFor = f.cockpit && ob > 0.6 && speed > 2 ? blindFor + f.dt : 0;
  // Hide the weather overlay entirely when the glass is dry, intact, and the wipers are parked.
  const bool hasWeather = ob > 0.0005 || s->wipers.running() || crackLvl > 0.005;
  mesh->visible = f.cockpit && (!dry || hasWeather);
  if (!f.cockpit) return speed;
  upload(*s);
  u_.uCrack->value = (crackLvl > 0.005 && f.crackTex) ? f.crackTex : emptyCrackTex_;
  u_.uCrackLevel->value = crackLvl;
  u_.uLight->value = std::max(0.05, std::min(1.0, f.light));
  const double run = std::clamp(s->running, 0.0, 1.0);
  // At standstill (zero vehicle speed / uRun = 0) rain must drain strictly downward (-Y); never
  // let crossWind drift the drops sideways. Only airflow at speed (uRun > 0) advects along flow.
  const Vector2 flow(std::fmod(s->flow.x, 50.0), std::fmod(s->flow.y, 50.0));
  std::get<Vector2>(u_.uFlow->value).set(run > 0.01 ? flow.x : 0.0, run > 0.01 ? flow.y : 0.0);
  u_.uRun->value = run;
  // Drops drain down the glass even when parked: advance gravity offset (mod 50 m).
  double& fo = fallOffset(this);
  if (f.cockpit && f.dt > 0) fo = std::fmod(fo + std::clamp(f.dt, 0.0, 0.25) * 0.22 * (1.0 - run), 50.0);
  gravityUniform()->value = fo;
  Vector4* arms[2] = {&std::get<Vector4>(u_.uArm0->value), &std::get<Vector4>(u_.uArm1->value)};
  for (int k = 0; k < 2 && k < static_cast<int>(s->arms.size()); k++) {
    const WiperArm& a = s->arms[static_cast<size_t>(k)];
    // (parked they lie at the foot of the glass, where the model has its own)
    arms[k]->set(a.px, a.py, s->armAngle(k), s->wipers.running() ? a.rOut : 0);
  }
  std::get<Vector2>(u_.uIn->value).set(s->arms.size() > 0 ? s->arms[0].rIn : 0, s->arms.size() > 1 ? s->arms[1].rIn : 0);
  // the picture just drawn: what the glass blurs/refracts in the next frame (only while there is something on it)
  if ((ob > 0.002 || s->wipers.running() || crackLvl > 0.005) && f.renderer && f.scene && f.camera) keepPicture(*f.renderer, *f.scene, *f.camera);
  return speed;
}

/**
 * Attach the overlay mesh and a freshly sized `Windscreen` grid to `model` (or
 * clean up when `model == nullptr` / `findGlass()` returns none).
 * Sets `renderOrder = 20` (after exterior rain at `10` and vehicle glass at `5`),
 * disables frustum culling (parented directly to `model->root`), and disables shadow
 * casting/receiving.
 */
void WindscreenView::attach(VehicleModel* model) {
  if (mesh_) {
    mesh_->removeFromParent();
    mesh_->geometry->dispose();
    mesh_.reset();
  }
  model_ = model;
  screen.reset();
  havePos_ = false;
  blindFor = 0;
  fallOffset(this) = 0.0;
  if (!model) return;
  std::optional<GlassShape> shape = findGlass(*model);
  if (!shape) return;
  screen = std::make_unique<Windscreen>(shape->width, shape->height, STATE_COLS, STATE_ROWS);
  screen->wipers.set(mode);
  std::get<Vector2>(u_.uSize->value).set(shape->width, shape->height);
  auto mesh = make<Mesh>(shape->geometry, material_);
  mesh->name = "windscreen weather";
  mesh->renderOrder = 20;
  mesh->frustumCulled = false;
  mesh->castShadow = false;
  mesh->receiveShadow = false;
  mesh->visible = false;
  model->root->add(mesh);
  mesh_ = mesh;
}

/**
 * Pack the CPU `48 x 24` floating-point fields into RGBA8 (`stateTex_`) and R8
 * (`genTex_`) textures and flag both for GPU upload.
 * Channel packing: R = `film`, G = `snow`, B = `min(1, dirt + smear)`, A = `drops`.
 */
void WindscreenView::upload(const Windscreen& s) {
  std::vector<uint8_t>& d = *stateTex_->data;
  const int n = STATE_COLS * STATE_ROWS;
  for (int k = 0; k < n; k++) {
    const size_t o = static_cast<size_t>(k) * 4;
    const size_t i = static_cast<size_t>(k);
    d[o] = static_cast<uint8_t>(jsRound(s.film[i] * 255.0));
    d[o + 1] = static_cast<uint8_t>(jsRound(s.snow[i] * 255.0));
    d[o + 2] = static_cast<uint8_t>(jsRound(std::min(1.0, static_cast<double>(s.dirt[i]) + s.smear[i]) * 255));
    d[o + 3] = static_cast<uint8_t>(jsRound(s.drops[i] * 255.0));
  }
  std::copy(s.gen.begin(), s.gen.begin() + std::min<size_t>(s.gen.size(), genTex_->data->size()), genTex_->data->begin());
  stateTex_->needsUpdate();
  genTex_->needsUpdate();
}

/**
 * Render the scene behind the windscreen into `offscreen_` with `mesh_` hidden,
 * giving the next frame a clean un-blurred `uBg` texture free of recursive
 * water/wiper feedback. Guards against nested off-screen passes (`getRenderTarget() != nullptr`)
 * and resets `uHaveBg = 0` on viewport resize until the new target is populated.
 */
void WindscreenView::keepPicture(Renderer& renderer, Scene& scene, Camera& camera) {
  if (renderer.getRenderTarget() != nullptr) return;
  const int w = renderer.bufferWidth();
  const int h = renderer.bufferHeight();
  if (w < 2 || h < 2) return;
  if (!offscreen_ || offscreen_->width != w || offscreen_->height != h) {
    u_.uHaveBg->value = 0.0;
    std::get<Vector2>(u_.uRes->value).set(w, h);
  }
  // (the glass itself is in the picture just drawn: it must not be captured,
  //  or the blur would show last frame's water.  Draw the scene behind the
  //  glass once into a target of its own – the picture the player sees keeps
  //  the glass – and read that.  The original copies the target into a texture
  //  of its own; here the target's own picture is read.)
  const bool wasVisible = mesh_ ? mesh_->visible : false;
  if (mesh_) mesh_->visible = false;
  offscreen_ = ensureTarget(offscreen_, w, h);
  u_.uBg->value = offscreen_->texture;
  renderer.setRenderTarget(offscreen_);
  renderer.render(scene, camera);
  renderer.setRenderTarget(nullptr);
  if (mesh_) mesh_->visible = wasVisible;
  u_.uHaveBg->value = 1.0;
}

void WindscreenView::dispose() {
  attach(nullptr);
  fallOffsets().erase(this);
  material_->dispose();
  stateTex_->dispose();
  genTex_->dispose();
  if (emptyCrackTex_) emptyCrackTex_->dispose();
  if (offscreen_) offscreen_->dispose();
  offscreen_.reset();
}

}  // namespace fs
