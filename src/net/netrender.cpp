// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/net/netrender.ts @ v1.7.7
#include "net/netrender.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "core/js.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "game/vehicles.h"
#include "platform/canvas.h"
#include "render/bike.h"
#include "render/carshapes.h"
#include "render/semitruck.h"
#include "render/truck.h"
#include "sim/vehicle/fleet.h"
#include "sim/vehicle/tuning.h"

namespace fs::net {

namespace {

/** a fresh visual state for the models' update (lamps, wheels) */
CarVisualState visualState() {
  CarVisualState v;
  v.speedKmh = 0;
  v.rpm = 900;
  v.gear = 1;
  v.indicator = 0;
  v.lowBeam = true;
  v.ignition = true;
  v.engineRunning = true;
  v.seatbelt = true;
  v.fuel = 0.6;
  v.automatic = true;
  v.wheelSteer = {0, 0, 0, 0};
  v.wheelSpin = {0, 0, 0, 0};
  v.wheelY = {0.48, 0.48, 0.48, 0.48};
  return v;
}

/** Cut a UTF-8 string to at most `maxChars` code points, appending ".." when shortened. */
std::string clipText(const std::string& text, size_t maxChars) {
  size_t chars = 0;
  size_t i = 0;
  while (i < text.size()) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    const size_t len = (c < 0x80) ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (chars >= maxChars) return text.substr(0, i) + "..";
    i += std::min(len, text.size() - i);
    chars++;
  }
  return text;
}

bool parsePaintHex(const std::string& s, int& out) {
  if (s.size() != 7 || s[0] != '#') return false;
  int v = 0;
  for (size_t i = 1; i < 7; i++) {
    const char c = s[i];
    int d = -1;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else return false;
    v = (v << 4) | d;
  }
  out = v;
  return true;
}

std::string fmtHex(int color) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "#%06x", color & 0xffffff);
  return buf;
}

std::string fmtDist(double d) {
  if (!std::isfinite(d) || d < 0) return "";
  if (d < 1000.0) {
    const int m = std::max(1, static_cast<int>(std::lround(d / 5.0)) * 5);
    return std::to_string(m) + " m";
  }
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.1f km", d / 1000.0);
  return buf;
}

/** A nameplate label: bold player name and an optional second line (speed / distance). */
std::shared_ptr<Sprite> nameTag(const std::string& name, const std::string& sub, const std::string& accentHex) {
  const Canvas c(384, 96);
  const Ctx2D g = c.getContext2D();
  const bool hasSub = !sub.empty();
  g.font(hasSub ? "700 27px system-ui, sans-serif" : "700 32px system-ui, sans-serif");
  const double nameW = g.measureText(name).width;
  double subW = 0;
  if (hasSub) {
    g.font("600 18px system-ui, sans-serif");
    subW = g.measureText(sub).width;
  }
  const double w = std::min(372.0, std::max(nameW, subW) + 36.0);
  const double h = hasSub ? 74.0 : 52.0;
  const double top = (96.0 - h) / 2.0;
  g.fillStyle("rgba(12, 20, 30, 0.78)");
  g.beginPath();
  g.roundRect((384.0 - w) / 2.0, top, w, h, 20);
  g.fill();
  // Thin paint-coloured rim so friends' cars are easy to pick out on the nameplate.
  g.strokeStyle(accentHex.empty() ? "#ffffff" : accentHex);
  g.lineWidth(2.5);
  g.beginPath();
  g.roundRect((384.0 - w) / 2.0 + 1, top + 1, w - 2, h - 2, 19);
  g.stroke();
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle("#ffffff");
  g.font(hasSub ? "700 27px system-ui, sans-serif" : "700 32px system-ui, sans-serif");
  g.fillText(name, 192, hasSub ? top + 26 : 49, 350);
  if (hasSub) {
    g.fillStyle("#9fe0ff");
    g.font("600 18px system-ui, sans-serif");
    g.fillText(sub, 192, top + 54, 350);
  }
  TexturePtr tex = canvasTexture(c);
  tex->srgb = true;
  MaterialParams p;
  p.map = tex;
  p.depthTest = true;
  p.transparent = true;
  auto s = make<Sprite>(spriteMaterial(p));
  s->scale.set(3.0, 0.75, 1);
  s->renderOrder = 5;
  return s;
}

/** A warm speech bubble shown above a player's nameplate for a few seconds. */
std::shared_ptr<Sprite> bubbleTag(const std::string& text) {
  const std::string shown = clipText(text, 52);
  const Canvas c(384, 96);
  const Ctx2D g = c.getContext2D();
  g.font("700 26px system-ui, sans-serif");
  const double tw = g.measureText(shown).width;
  const double w = std::min(366.0, std::max(90.0, tw + 38.0));
  const double x0 = (384.0 - w) / 2.0;
  g.fillStyle("rgba(255, 247, 214, 0.96)");
  g.strokeStyle("#1c2430");
  g.lineWidth(3);
  g.beginPath();
  g.roundRect(x0, 8, w, 58, 18);
  g.fill();
  g.stroke();
  // Speech tail pointing down to the car.
  g.fillStyle("rgba(255, 247, 214, 0.96)");
  g.beginPath();
  g.moveTo(176, 64);
  g.lineTo(192, 86);
  g.lineTo(208, 64);
  g.closePath();
  g.fill();
  g.strokeStyle("#1c2430");
  g.beginPath();
  g.moveTo(176, 65);
  g.lineTo(192, 86);
  g.lineTo(208, 65);
  g.stroke();
  // Cover the seam of the tail against the bubble body.
  g.fillStyle("rgba(255, 247, 214, 0.96)");
  g.fillRect(180, 60, 24, 6);
  g.fillStyle("#151b24");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillText(shown, 192, 38, 340);
  TexturePtr tex = canvasTexture(c);
  tex->srgb = true;
  MaterialParams p;
  p.map = tex;
  p.depthTest = true;
  p.transparent = true;
  auto s = make<Sprite>(spriteMaterial(p));
  s->scale.set(3.4, 0.85, 1);
  s->renderOrder = 6;
  return s;
}

void shadows(Object3D& root) {
  root.traverse([](Object3D& o) {
    if (o.type == ObjectType::Mesh) o.castShadow = true;
  });
}

uint32_t hash(const std::string& s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s) h = static_cast<uint32_t>(jsImul(static_cast<int32_t>(h ^ c), 16777619));
  return h;
}

/** Soft multi-lobe billowing cloud texture for remote tyre smoke (64x64 RGBA). */
const TexturePtr& smokeTexture() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 64;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = (y + 0.5) / S * 2.0 - 1.0;
      for (int x = 0; x < S; x++) {
        const double u = (x + 0.5) / S * 2.0 - 1.0;
        const double r = std::hypot(u, v);
        const double lobe = 0.78 + 0.22 * std::sin(u * 7.3 + 0.4) * std::cos(v * 6.1 - 0.7);
        const double radial = std::max(0.0, 1.0 - r / std::max(0.25, 0.92 * lobe));
        const double a = std::pow(radial, 1.6) * 0.88;
        const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
        px[i + 0] = 242;
        px[i + 1] = 246;
        px[i + 2] = 252;
        px[i + 3] = static_cast<uint8_t>(std::clamp(std::lround(a * 255.0), 0L, 255L));
      }
    }
    TexturePtr t = dataTexture(std::move(px), S, S);
    t->minFilter = Filter::Linear;
    t->magFilter = Filter::Linear;
    t->srgb = true;
    t->needsUpdate();
    return t;
  }());
  return *tex;
}

/** Build lightweight 3D tuning accents (wing, lip, flares, diffuser, exhaust tips, calipers) on a remote car. */
size_t buildAccents(const std::shared_ptr<Group>& root, const CarExterior& car, const TuningSpec& ts) {
  if (!root) return 0;
  const CarDims& dim = car.dims;
  const CarShell& sh = car.shell;
  const double hw = sh.halfWidth > 0 ? sh.halfWidth : dim.width * 0.5;
  const double zR = sh.zRear;
  const double zF = sh.zFront;
  const double wb = dim.wheelbase;
  const double tr = dim.track;
  const double wr = dim.wheelRadius;
  const double deckY = std::min(dim.height - 0.08, sh.beltY + (dim.tail == 1 ? 0.14 : dim.tail == 2 ? 0.03 : 0.05));

  const MaterialPtr carbon = lambert({.color = Color(0x14171c)});
  const MaterialPtr dark = lambert({.color = Color(0x22262d)});
  const MaterialPtr chrome = phong({.color = Color(0xd9dee6), .specular = Color(0xffffff), .shininess = 120});
  const MaterialPtr caliper = phong({.color = Color(0xd81e1e), .specular = Color(0x555555), .shininess = 60});
  size_t count = 0;

  const auto addBox = [&](double w, double h, double depth, double x, double y, double z, const MaterialPtr& mat, double rotX = 0) -> std::shared_ptr<Mesh> {
    auto m = make<Mesh>(boxGeometry(w, h, depth), mat);
    m->position.set(x, y, z);
    if (rotX != 0) m->rotation.x = rotX;
    m->castShadow = true;
    root->add(m);
    count++;
    return m;
  };

  // --- rear aero ---
  if (ts.spoiler == "gt_wing") {
    const double span = hw * 1.66;
    const double wingZ = zR - 0.20;
    const double baseY = deckY;
    for (const double sx : {-hw * 0.62, hw * 0.62}) {
      addBox(0.055, 0.30, 0.14, sx, baseY + 0.14, wingZ, carbon);
      addBox(0.12, 0.035, 0.18, sx, baseY + 0.005, wingZ, dark);
    }
    // Cambered main blade + Gurney lip + endplates.
    addBox(span, 0.045, 0.34, 0, baseY + 0.30, wingZ, carbon, -0.13);
    addBox(span, 0.022, 0.07, 0, baseY + 0.33, wingZ + 0.155, dark);
    for (const double sx : {-span / 2, span / 2}) addBox(0.028, 0.16, 0.38, sx, baseY + 0.31, wingZ, carbon);
  } else if (ts.spoiler == "lip") {
    addBox(hw * 1.45, 0.045, 0.15, 0, deckY + 0.025, zR - 0.14, car.paint, 0.18);
    addBox(hw * 0.9, 0.03, 0.10, 0, deckY + 0.045, zR - 0.10, carbon, 0.20);
  }

  // --- widebody arches + side skirts ---
  if (ts.widebody) {
    const double flareX = hw + 0.028;
    const double archH = wr * 0.95;
    for (const double sx : {-1.0, 1.0}) {
      for (const double az : {sh.zAxleF, sh.zAxleR}) {
        addBox(0.065, archH, wr * 2.35 + 0.18, sx * flareX, wr + 0.24, az, car.paint);
      }
      addBox(0.05, 0.10, wb * 0.72, sx * (flareX - 0.005), 0.16, (sh.zAxleF + sh.zAxleR) * 0.5, dark);
    }
    addBox(hw * 1.35, 0.035, 0.20, 0, 0.17, zF + 0.08, dark);
  }

  // --- rear venturi diffuser ---
  if (ts.diffuser) {
    addBox(hw * 1.25, 0.035, 0.24, 0, 0.19, zR - 0.07, carbon, -0.16);
    for (const double f : {-0.36, -0.12, 0.12, 0.36}) {
      addBox(0.025, 0.11, 0.24, hw * f, 0.145, zR - 0.06, carbon, -0.16);
    }
  }

  // --- sport exhaust tips ---
  int pipes = 0;
  double pipeR = 0.05;
  double pipeSpread = hw * 0.56;
  if (ts.exhaust == "big_single") {
    pipes = 1;
    pipeR = 0.068;
  } else if (ts.exhaust == "dual_sport") {
    pipes = 2;
    pipeR = 0.050;
  } else if (ts.exhaust == "quad_w8") {
    pipes = 4;
    pipeR = 0.043;
    pipeSpread = hw * 0.52;
  }
  if (pipes > 0) {
    const double py = std::max(0.20, wr * 0.66);
    const double pz = zR + 0.05;
    const double len = 0.22;
    auto addPipe = [&](double px) {
      auto m = make<Mesh>(cylinderGeometry(pipeR, pipeR, len, 10, 1, false), chrome);
      m->position.set(px, py, pz);
      m->rotation.x = static_cast<double>(M_PI) / 2.0;
      m->castShadow = true;
      root->add(m);
      count++;
    };
    if (pipes == 1) addPipe(pipeSpread * 0.55);
    else if (pipes == 2) {
      addPipe(-pipeSpread);
      addPipe(pipeSpread);
    } else {
      for (const double sx : {-1.0, 1.0}) {
        addPipe(sx * (pipeSpread - 0.10));
        addPipe(sx * (pipeSpread + 0.045));
      }
      addBox(pipeSpread * 2.1, 0.05, 0.12, 0, py, zR - 0.02, dark);
    }
  }

  // --- sport calipers (low profile alloys / big brake kit) ---
  if (ts.lowProfile || ts.sportBrakes) {
    for (const double sx : {-1.0, 1.0}) {
      for (const double az : {sh.zAxleF, sh.zAxleR}) {
        addBox(0.035, wr * 0.52, wr * 0.36, sx * (tr * 0.5 + 0.015), wr * 0.98, az, caliper);
      }
    }
  }

  return count;
}

}  // namespace

void playRemoteHorn(const AudioContext& ctx, const AudioNode& master, double relX, double relZ, double dist) {
  if (!ctx || !master) return;
  if (ctx.state() != "running") return;
  const double t = ctx.currentTime();
  const double d = std::max(0.0, std::isfinite(dist) ? dist : 0.0);
  if (d > 120.0) return;
  const double atten = std::clamp(1.0 - d / 140.0, 0.12, 1.0);
  const GainNode mix = ctx.createGain();
  mix.gain.value(0.55);
  OscillatorNode oscs[2];
  const double freqs[2] = {415.0, 523.0};
  for (int i = 0; i < 2; i++) {
    const OscillatorNode o = ctx.createOscillator();
    o.type("sawtooth");
    o.frequency.value(freqs[i]);
    const GainNode og = ctx.createGain();
    og.gain.value(0.42);
    o.connect(og).connect(mix);
    oscs[i] = o;
  }
  const BiquadFilterNode lp = ctx.createBiquadFilter();
  lp.type("lowpass");
  lp.frequency.value(2300.0 - d * 9.0);
  lp.Q.value(0.8);
  const GainNode level = ctx.createGain();
  level.gain.setValueAtTime(0.0001, t);
  level.gain.linearRampToValueAtTime(0.46 * atten, t + 0.015);
  level.gain.setValueAtTime(0.46 * atten, t + 0.34);
  level.gain.exponentialRampToValueAtTime(0.0001, t + 0.58);
  mix.connect(lp).connect(level);
  if (ctx.hasStereoPanner()) {
    const StereoPannerNode pan = ctx.createStereoPanner();
    const double horiz = std::hypot(relX, relZ);
    const double p = horiz > 1e-3 ? std::clamp(relX / horiz, -0.85, 0.85) : 0.0;
    pan.pan.value(p);
    level.connect(pan).connect(master);
  } else {
    level.connect(master);
  }
  for (int i = 0; i < 2; i++) {
    oscs[i].start(t);
    oscs[i].stop(t + 0.62);
  }
}

RemotePlayers::RemotePlayers() : people_(std::make_unique<PeopleRenderer>(16)), vs_(visualState()) {
  group->name = "other players";
  group->add(people_->group);
  buildSmokePool();
}

RemotePlayers::~RemotePlayers() = default;

void RemotePlayers::buildSmokePool() {
  constexpr int MAX_SMOKE = 160;
  smokePool_.assign(MAX_SMOKE, SmokeSlot{});
  smokeLive_ = 0;
  smokeNext_ = 0;
  smokeAccum_ = 0;
  smokePos_ = attr(std::vector<float>(MAX_SMOKE * 3, 0.0f), 3);
  smokeSize_ = attr(std::vector<float>(MAX_SMOKE, 0.0f), 1);
  smokeAlpha_ = attr(std::vector<float>(MAX_SMOKE, 0.0f), 1);
  smokeRot_ = attr(std::vector<float>(MAX_SMOKE, 0.0f), 1);
  smokeShade_ = attr(std::vector<float>(MAX_SMOKE, 0.92f), 1);
  smokePos_->setDynamic();
  smokeSize_->setDynamic();
  smokeAlpha_->setDynamic();
  smokeRot_->setDynamic();
  smokeShade_->setDynamic();
  smokeGeo_ = make<BufferGeometry>();
  smokeGeo_->setAttribute("position", smokePos_);
  smokeGeo_->setAttribute("aSize", smokeSize_);
  smokeGeo_->setAttribute("aAlpha", smokeAlpha_);
  smokeGeo_->setAttribute("aRot", smokeRot_);
  smokeGeo_->setAttribute("aShade", smokeShade_);
  smokeGeo_->setDrawRange(0, 0);
  smokeViewH_ = uniform(720.0);
  const char* const VS = R"GLSL(
attribute float aSize;
attribute float aAlpha;
attribute float aRot;
attribute float aShade;
uniform float uViewH;
varying float vAlpha;
varying float vRot;
varying float vShade;
#include <fog_pars_vertex>
void main() {
  vec4 mvPosition = modelViewMatrix * vec4(position, 1.0);
  gl_Position = projectionMatrix * mvPosition;
  gl_PointSize = clamp(aSize * projectionMatrix[1][1] * 0.5 * uViewH / max(-mvPosition.z, 0.2), 0.0, 420.0);
  vAlpha = aAlpha;
  vRot = aRot;
  vShade = aShade;
  #include <fog_vertex>
}
)GLSL";
  const char* const FS = R"GLSL(
uniform sampler2D uSmokeTex;
varying float vAlpha;
varying float vRot;
varying float vShade;
#include <fog_pars_fragment>
void main() {
  if (vAlpha <= 0.005) discard;
  vec2 p = gl_PointCoord - 0.5;
  float c = cos(vRot), s = sin(vRot);
  vec2 ruv = vec2(p.x * c - p.y * s, p.x * s + p.y * c) + 0.5;
  if (ruv.x < 0.0 || ruv.x > 1.0 || ruv.y < 0.0 || ruv.y > 1.0) discard;
  vec4 texel = texture2D(uSmokeTex, ruv);
  float a = texel.a * vAlpha;
  if (a < 0.01) discard;
  vec3 tint = mix(vec3(0.85, 0.87, 0.91), vec3(1.0, 1.0, 1.0), vShade);
  gl_FragColor = vec4(texel.rgb * tint, a);
  #include <tonemapping_fragment>
  #include <colorspace_fragment>
  #include <fog_fragment>
}
)GLSL";
  MaterialPtr mat = shaderMaterial(VS, FS, {{"uViewH", smokeViewH_}, {"uSmokeTex", uniform(smokeTexture())}},
                                   {.transparent = true, .depthWrite = false, .fog = true});
  smokePoints_ = make<Points>(smokeGeo_, mat);
  smokePoints_->name = "net:remoteDriftSmoke";
  smokePoints_->frustumCulled = false;
  smokePoints_->renderOrder = 3;
  smokePoints_->visible = false;
  UniformPtr vh = smokeViewH_;
  smokePoints_->onBeforeRender = [vh](Renderer& renderer, Scene&, Camera&) { vh->value = static_cast<double>(renderer.bufferHeight()); };
  group->add(smokePoints_);
}

double RemotePlayers::rand01() {
  smokeRng_ = smokeRng_ * 1664525u + 1013904223u;
  return static_cast<double>(smokeRng_ >> 8) / 16777215.0;
}

void RemotePlayers::spawnSmoke(double wx, double wy, double wz, double vx, double vz, double drift, bool plume) {
  const int MAX_SMOKE = static_cast<int>(smokePool_.size());
  if (MAX_SMOKE <= 0) return;
  SmokeSlot* sl = nullptr;
  if (smokeLive_ < MAX_SMOKE) sl = &smokePool_[static_cast<size_t>(smokeLive_++)];
  else {
    sl = &smokePool_[static_cast<size_t>(smokeNext_)];
    smokeNext_ = (smokeNext_ + 1) % MAX_SMOKE;
  }
  sl->x = wx + (rand01() - 0.5) * (plume ? 0.5 : 0.22);
  sl->y = wy + (plume ? (0.14 + rand01() * 0.28) : (0.04 + rand01() * 0.10));
  sl->z = wz + (rand01() - 0.5) * (plume ? 0.5 : 0.22);
  sl->vx = (rand01() - 0.5) * 1.5 - vx * (plume ? 0.05 : 0.01);
  sl->vy = (plume ? 1.0 : 0.48) + rand01() * 0.85;
  sl->vz = (rand01() - 0.5) * 1.5 - vz * (plume ? 0.05 : 0.01);
  sl->age = 0.0;
  sl->life = (plume ? 1.55 : 0.95) + rand01() * 0.75;
  sl->size0 = (plume ? 0.92 : 0.62) + 0.36 * drift;
  sl->size1 = (plume ? 4.1 : 2.3) + 1.5 * drift;
  sl->rot = rand01() * 2.0 * M_PI;
  sl->rotVel = (rand01() - 0.5) * 1.1;
  sl->shade = 0.65 + rand01() * 0.35;
  smokeEmitted_++;
}

void RemotePlayers::updateSmoke(double dt) {
  if (!smokeGeo_ || !smokePoints_) return;
  const double h = std::clamp(dt, 0.0, 0.1);
  int n = 0;
  for (int i = 0; i < smokeLive_; i++) {
    SmokeSlot& p = smokePool_[static_cast<size_t>(i)];
    p.age += h;
    if (p.age >= p.life) continue;
    const double drag = std::exp(-h * 1.25);
    p.vx *= drag;
    p.vz *= drag;
    p.vy = p.vy * std::exp(-h * 0.60) + 0.24 * h;
    p.x += p.vx * h;
    p.y += p.vy * h;
    p.z += p.vz * h;
    p.rot += p.rotVel * h;
    if (n != i) std::swap(smokePool_[static_cast<size_t>(i)], smokePool_[static_cast<size_t>(n)]);
    n++;
  }
  smokeLive_ = n;
  if (smokeNext_ >= n) smokeNext_ = 0;
  for (int i = 0; i < n; i++) {
    const SmokeSlot& p = smokePool_[static_cast<size_t>(i)];
    const double t = p.age / std::max(0.05, p.life);
    const size_t ui = static_cast<size_t>(i);
    smokePos_->f32[ui * 3 + 0] = static_cast<float>(p.x);
    smokePos_->f32[ui * 3 + 1] = static_cast<float>(p.y);
    smokePos_->f32[ui * 3 + 2] = static_cast<float>(p.z);
    smokeSize_->f32[ui] = static_cast<float>(p.size0 + (p.size1 - p.size0) * std::pow(t, 0.55));
    smokeAlpha_->f32[ui] = static_cast<float>(0.86 * std::min(1.0, t * 9.0) * std::pow(1.0 - t, 1.15));
    smokeRot_->f32[ui] = static_cast<float>(p.rot);
    smokeShade_->f32[ui] = static_cast<float>(p.shade);
  }
  smokeGeo_->setDrawRange(0, n);
  for (const AttrPtr& a : {smokePos_, smokeSize_, smokeAlpha_, smokeRot_, smokeShade_}) a->needsUpdate();
  smokePoints_->visible = n > 0;
}

void RemotePlayers::showBubble(const std::string& id, const std::string& text, double nowSec, double duration) {
  const std::string trimmed = clipText(text, 70);
  if (id.empty() || trimmed.empty()) return;
  bubbles_[id] = BubbleState{trimmed, nowSec + std::max(0.2, duration)};
}

bool RemotePlayers::hasBubble(const std::string& id, double nowSec) const {
  auto it = bubbles_.find(id);
  return it != bubbles_.end() && nowSec < it->second.until;
}

std::string RemotePlayers::bubbleText(const std::string& id) const {
  auto it = bubbles_.find(id);
  return it == bubbles_.end() ? std::string() : it->second.text;
}

std::vector<RemoteHorn> RemotePlayers::takeHorns() {
  std::vector<RemoteHorn> out;
  out.swap(pendingHorns_);
  return out;
}

std::vector<EmoteNotice> RemotePlayers::takeEmoteNotices() {
  std::vector<EmoteNotice> out;
  out.swap(emoteNotices_);
  return out;
}

int RemotePlayers::paintHexOf(const std::string& id) const {
  auto it = drawn_.find(id);
  if (it == drawn_.end()) return 0;
  int v = 0;
  return parsePaintHex(it->second.paintHex, v) ? v : 0;
}

std::string RemotePlayers::bodyOf(const std::string& id) const {
  auto it = drawn_.find(id);
  return it == drawn_.end() ? std::string() : it->second.bodyId;
}

size_t RemotePlayers::accentCountOf(const std::string& id) const {
  auto it = drawn_.find(id);
  return it == drawn_.end() ? 0 : it->second.accentCount;
}

void RemotePlayers::update(const std::vector<Shown>& list, double time, double dt, double ownX, double ownZ) {
  const bool ownKnown = std::isfinite(ownX) && std::isfinite(ownZ);
  const double h = std::clamp(dt, 0.0, 0.1);
  // Drop expired speech bubbles.
  for (auto it = bubbles_.begin(); it != bubbles_.end();) {
    if (time >= it->second.until) it = bubbles_.erase(it);
    else ++it;
  }
  std::vector<std::string> seen;
  std::vector<std::string> seenTags;
  size_t np = 0;
  boxes.clear();
  const bool blink = static_cast<long>(std::floor(time * 3)) % 2 == 0;
  for (const Shown& p : list) {
    const Snapshot& s = p.s;
    // Emote carried in Snapshot::more.emote: activate a speech bubble + HUD toast once per change.
    {
      const Json& ej = s.more.at("emote");
      EmoteSeen& seenEmote = emoteSeen_[p.id];
      if (ej.isString() && !ej.str.empty()) {
        const std::string et = clipText(ej.str, 70);
        double stamp = 0.0;
        if (s.more.at("emoteAt").isNumber()) stamp = s.more.at("emoteAt").number;
        else if (s.more.at("emoteT").isNumber()) stamp = s.more.at("emoteT").number;
        const bool changed = !seenEmote.set || seenEmote.text != et || (stamp != 0.0 && stamp != seenEmote.stamp);
        if (changed) {
          seenEmote = EmoteSeen{et, stamp, true};
          showBubble(p.id, et, time, 5.0);
          emoteNotices_.push_back(EmoteNotice{p.id, et});
        }
      } else {
        seenEmote.set = false;
        seenEmote.text.clear();
      }
    }
    const std::string kind = vehicleKind(s.kind).value_or("car");
    const VehicleDef* def = VEHICLES.find(kind);
    if (!def) def = &VEHICLES.at("car");
    const bool bubbleActive = hasBubble(p.id, time);
    if (kind == "pedestrian" || def->model == "walker") {
      if (np >= 16) continue;
      if (poses_.size() <= np) poses_.emplace_back();
      PersonPose& q = poses_[np++];
      q = PersonPose();
      q.x = s.x;
      q.y = s.y;
      q.z = s.z;
      q.yaw = s.yaw;
      q.walk = s.walker && s.moving ? (s.walkKnown ? s.walk : time * 1.4) : -1;
      q.look = static_cast<int>(hash(p.id) % 60) + 1;
      tag(p.id, p.name, s.x, s.y + 2.1, s.z, seenTags);
      boxes.push_back(PlayerBox{s.x, s.y, s.z, s.yaw, 0.6, 0.6, s.speed});
      continue;
    }
    seen.push_back(p.id);

    // Real paint colour: prefer Snapshot::paint, with a safe fallback for older peers.
    int paintInt = 0xc8ccd2;
    if (!parsePaintHex(s.paint, paintInt)) {
      // (some older relays may carry the colour inside `more`; ignore if invalid)
      if (!parsePaintHex(s.more.at("paint").asStr(), paintInt)) paintInt = 0xc8ccd2;
    }
    const std::string paint = fmtHex(paintInt);

    // Chosen real car body model id ('' = compact default).
    std::string bodyId;
    if (def->model == "car") {
      const Json& bj = s.more.at("body");
      if (bj.isString() && !bj.str.empty()) {
        const std::string rawBody = bj.str.substr(0, 32);
        if (carModelDims(rawBody)) bodyId = rawBody;
      }
    }

    // Tuning specification (serialized string from settings.tuning).
    std::string tuningStr;
    const Json& tj = s.more.at("tuning");
    if (tj.isString()) tuningStr = tj.str.substr(0, 240);

    const bool isCar = def->model == "car";
    const std::string carKey = isCar ? (bodyId.empty() ? "car" : "car:" + bodyId) : "car:none";
    auto it = drawn_.find(p.id);
    if (it != drawn_.end() && (it->second.def != def || (isCar && (it->second.key != carKey || it->second.bodyId != bodyId)))) {
      drop(p.id);
      it = drawn_.end();
    }
    if (it == drawn_.end()) {
      Drawn d;
      d.def = def;
      const std::string& m = def->model;
      const auto one = [&](const std::string& key, std::unique_ptr<VehicleModel> model) {
        for (auto& mirror : model->mirrors) mirror->setEnabled(false);
        shadows(*model->root);
        d.key = key;
        d.root = model->root;
        d.model = std::move(model);
      };
      if (m == "car") {
        CarExteriorOptions opts;
        opts.dims = bodyId.empty() ? nullptr : carModelDims(bodyId);
        d.car = std::make_unique<CarExterior>(paintInt, opts);
        d.key = carKey;
        d.bodyId = bodyId;
        // Keep a wrapper root so the car body can drop on coilovers without overwriting root y.
        auto wrapper = make<Group>();
        wrapper->add(d.car->group);
        d.root = wrapper;
      } else if (m == "bus") one("bus", std::make_unique<PlayerBus>());
      else if (m == "minibus") one("minibus", std::make_unique<PlayerBus>(MINIBUS));
      else if (m == "truck") one("truck", std::make_unique<PlayerTruck>());
      else if (m == "truckLight") one("truckLight", std::make_unique<PlayerTruck>(LIGHT_TRUCK));
      else if (m == "truckHeavy") one("truckHeavy", std::make_unique<PlayerRigid>());
      else if (m == "semi") one("semi", std::make_unique<PlayerSemi>());
      else if (m == "tractor") one("tractor", std::make_unique<PlayerTractor>());
      else if (m == "motorcycle") {
        const std::string v = def->kind == "moped" ? "moped" : def->kind == "motorcycle125" ? "light" : def->kind == "motorcycle35" ? "mid" : "big";
        one("bike:" + v, std::make_unique<PlayerBike>(v));
      } else {
        // a block of the vehicle's size (what has no light model: the tram, the aeroplane, the cranes, the forklift)
        const Outline& o = def->outline;
        const double len = std::max(1.0, o.front + o.rear);
        const double h = m == "tram" ? 3.4 : m == "plane" ? 2.2 : 2.6;
        MaterialParams mp;
        mp.color = Color(paintInt);
        auto mesh = make<Mesh>(boxGeometry(o.hw * 2, h, len), lambert(mp));
        mesh->position.set(0, h / 2, (o.rear - o.front) / 2);
        mesh->castShadow = true;
        auto g = make<Group>();
        g->add(mesh);
        d.key = "block:" + def->kind;
        d.root = g;
      }
      d.paintHex = paint;
      d.tuningKey.clear();  // (first update builds any tuning accents for the incoming tuning string)
      d.tag = nameTag(p.name, "", paint);
      d.tagText = p.name;
      d.tagSub = "";
      group->add(d.root, d.tag);
      it = drawn_.emplace(p.id, std::move(d)).first;
    }
    Drawn& d = it->second;

    if (d.car) {
      if (d.paintHex != paint) d.car->setPaint(paintInt);
      // Rebuild 3D tuning accents only when the tuning string actually changed.
      if (d.tuningKey != tuningStr || (d.car && !d.accentGroup)) {
        if (d.accentGroup) {
          d.car->group->remove(d.accentGroup);
          d.accentGroup.reset();
          d.accentCount = 0;
        }
        const TuningSpec ts = TuningSpec::parse(tuningStr);
        const double dropY = std::clamp(ts.rideHeightMm, -50.0, 30.0) * 0.001;
        d.car->setBodyDropY(dropY);
        d.accentGroup = make<Group>();
        d.accentGroup->name = "net:tuning";
        d.accentCount = buildAccents(d.accentGroup, *d.car, ts);
        if (std::abs(dropY) > 0.001) d.accentCount++;
        d.car->group->add(d.accentGroup);
        d.tuningKey = tuningStr;
      }
    }

    // Nameplate: update periodically with live speed and distance to the local player.
    const double tagY = s.y + (def->model == "car" || def->model == "motorcycle" ? 2.1 : 4.2);
    if (d.paintHex != paint || time >= d.tagNext) {
      d.paintHex = paint;
      d.tagNext = time + 0.30;
      std::string sub;
      const double kmh = std::abs(s.speed) * 3.6;
      if (ownKnown) {
        const double dist = std::hypot(s.x - ownX, s.z - ownZ);
        sub = fmtDist(dist) + " · " + std::to_string(static_cast<int>(std::lround(kmh))) + " km/h";
      } else if (kmh >= 1.0) {
        sub = std::to_string(static_cast<int>(std::lround(kmh))) + " km/h";
      }
      if (sub != d.tagSub || p.name != d.tagText) {
        group->remove(d.tag);
        d.tag = nameTag(p.name, sub, paint);
        d.tagText = p.name;
        d.tagSub = sub;
        group->add(d.tag);
      }
    }
    d.root->position.set(s.x, s.y, s.z);
    d.root->rotation.set(s.pitch, s.yaw, s.roll, Euler::YXZ);
    d.tag->position.set(s.x, tagY, s.z);

    // Chat/emote speech bubble above the nameplate.
    if (bubbleActive) {
      const std::string btext = bubbleText(p.id);
      if (!d.bubble || d.bubbleShown != btext) {
        if (d.bubble) group->remove(d.bubble);
        d.bubble = bubbleTag(btext);
        d.bubbleShown = btext;
        group->add(d.bubble);
      }
      d.bubble->position.set(s.x, tagY + 0.78, s.z);
    } else if (d.bubble) {
      group->remove(d.bubble);
      d.bubble.reset();
      d.bubbleShown.clear();
    }

    const Outline& o = def->outline;
    d.spin += (s.speed / 0.33) * dt;
    const bool low = (s.lights & LIGHT_LOW) != 0;
    const bool hazard = (s.lights & LIGHT_HAZARD) != 0;
    if (d.car) {
      const double r = d.car->dims.wheelRadius;
      const double st = s.steer * 0.6;
      d.car->setWheels({st, st, 0, 0}, {d.spin, d.spin, d.spin, d.spin}, {r, r, r, r});
      CarExterior::Lamps l;
      l.low = low;
      l.high = (s.lights & LIGHT_HIGH) != 0;
      l.brake = s.brake;
      l.reverse = (s.lights & LIGHT_REVERSE) != 0;
      l.left = blink && (hazard || s.signal < 0);
      l.right = blink && (hazard || s.signal > 0);
      d.car->setLamps(l);
    } else if (d.model) {
      CarVisualState& v = vs_;
      v.speedKmh = std::abs(s.speed) * 3.6;
      std::fill(v.wheelSpin.begin(), v.wheelSpin.end(), d.spin);
      v.wheelSteer[0] = v.wheelSteer[1] = s.steer * 0.6;
      v.indicator = s.signal;
      v.hazard = hazard;
      v.blinkOn = blink;
      v.lowBeam = low;
      v.highBeam = (s.lights & LIGHT_HIGH) != 0;
      v.braking = s.brake;
      v.reversing = (s.lights & LIGHT_REVERSE) != 0;
      d.model->update(v, dt, time);
    }

    // Drift/burnout tyre smoke: billowing white plumes from the rear wheels when drift > 0.4.
    double drift = 0.0;
    const Json& dj = s.more.at("drift");
    if (dj.isNumber() && std::isfinite(dj.number)) drift = std::clamp(dj.number, 0.0, 1.0);
    if (drift > 0.4) {
      const CarDims* cd = d.car ? &d.car->dims : nullptr;
      const double halfT = (cd ? cd->track : 1.5) * 0.5;
      const double halfWb = (cd ? cd->wheelbase : 2.5) * 0.5;
      const double fwdX = -std::sin(s.yaw), fwdZ = -std::cos(s.yaw);
      const double rgtX = std::cos(s.yaw), rgtZ = -std::sin(s.yaw);
      const double rearCx = s.x - fwdX * halfWb;
      const double rearCz = s.z - fwdZ * halfWb;
      const double vx = fwdX * s.speed, vz = fwdZ * s.speed;
      smokeAccum_ += h * (54.0 * drift);
      while (smokeAccum_ >= 1.0) {
        smokeAccum_ -= 1.0;
        for (const int side : {-1, 1}) {
          const double wx = rearCx + rgtX * (halfT * side);
          const double wz = rearCz + rgtZ * (halfT * side);
          const double wy = s.y + 0.22;
          spawnSmoke(wx, wy, wz, vx, vz, drift, false);
          spawnSmoke(wx, wy, wz, vx, vz, drift, true);
        }
      }
    }

    // Remote horn: rising edge only, within 120 m of the local player when known.
    const bool prevHorn = hornHeld_[p.id];
    hornHeld_[p.id] = s.horn;
    if (s.horn && !prevHorn) {
      const double dist = ownKnown ? std::hypot(s.x - ownX, s.z - ownZ) : 0.0;
      if (dist <= 120.0) pendingHorns_.push_back(RemoteHorn{p.id, p.name, s.x, s.y, s.z, s.yaw, s.speed, dist});
    }

    // (the box: the middle of its length, measured from the model's origin)
    const double mid = (o.rear - o.front) / 2;
    boxes.push_back(PlayerBox{s.x + std::sin(s.yaw) * mid, s.y, s.z + std::cos(s.yaw) * mid, s.yaw, o.front + o.rear, o.hw * 2, s.speed});
  }
  poses_.resize(np);
  people_->update(poses_, time);
  updateSmoke(dt);
  std::vector<std::string> gone;
  for (const auto& [id, d] : drawn_)
    if (std::find(seen.begin(), seen.end(), id) == seen.end()) gone.push_back(id);
  for (const std::string& id : gone) {
    drop(id);
    hornHeld_.erase(id);
    emoteSeen_.erase(id);
  }
  std::vector<std::string> goneTags;
  for (const auto& [id, t] : tags_)
    if (std::find(seenTags.begin(), seenTags.end(), id) == seenTags.end()) goneTags.push_back(id);
  for (const std::string& id : goneTags) {
    group->remove(tags_[id].tag);
    tags_.erase(id);
  }
  // Drop horn/emote state for players no longer present in the list (pedestrians are in `seenTags`).
  for (auto it = hornHeld_.begin(); it != hornHeld_.end();) {
    const bool present = std::find(seen.begin(), seen.end(), it->first) != seen.end() || std::find(seenTags.begin(), seenTags.end(), it->first) != seenTags.end();
    if (!present) it = hornHeld_.erase(it);
    else ++it;
  }
}

void RemotePlayers::tag(const std::string& id, const std::string& name, double x, double y, double z, std::vector<std::string>& seen) {
  auto it = tags_.find(id);
  if (it != tags_.end() && it->second.text != name) {
    group->remove(it->second.tag);
    tags_.erase(it);
    it = tags_.end();
  }
  if (it == tags_.end()) {
    it = tags_.emplace(id, Tag{nameTag(name, "", ""), name}).first;
    group->add(it->second.tag);
  }
  it->second.tag->position.set(x, y, z);
  seen.push_back(id);
}

void RemotePlayers::drop(const std::string& id) {
  auto it = drawn_.find(id);
  if (it == drawn_.end()) return;
  // (the models are small to keep: let them go – a player who comes back gets a new one)
  if (it->second.bubble) group->remove(it->second.bubble);
  group->remove(it->second.root);
  group->remove(it->second.tag);
  drawn_.erase(it);
}

void RemotePlayers::clear() {
  update({}, 0, 0);
  bubbles_.clear();
  emoteSeen_.clear();
  hornHeld_.clear();
  pendingHorns_.clear();
  emoteNotices_.clear();
  smokeLive_ = 0;
  smokeNext_ = 0;
  smokeAccum_ = 0;
  smokeEmitted_ = 0;
  if (smokeGeo_) smokeGeo_->setDrawRange(0, 0);
  if (smokePoints_) smokePoints_->visible = false;
}

std::vector<float> RemotePlayers::segments() const {
  std::vector<float> out;
  out.reserve(boxes.size() * 20);
  for (const PlayerBox& b : boxes) {
    const double s = std::sin(b.yaw);
    const double c = std::cos(b.yaw);
    // (forward = (−sin, −cos); right = (cos, −sin))
    const double hl = b.length / 2;
    const double hw = b.width / 2;
    const auto corner = [&](double f, double r) { return std::array<double, 2>{b.x - s * f + c * r, b.z - c * f - s * r}; };
    const std::array<std::array<double, 2>, 4> pts = {corner(hl, -hw), corner(hl, hw), corner(-hl, hw), corner(-hl, -hw)};
    for (int k = 0; k < 4; k++) {
      const auto& a = pts[k];
      const auto& e = pts[(k + 1) % 4];
      out.push_back(static_cast<float>(a[0]));
      out.push_back(static_cast<float>(a[1]));
      out.push_back(static_cast<float>(e[0]));
      out.push_back(static_cast<float>(e[1]));
      out.push_back(static_cast<float>(b.y));
    }
  }
  return out;
}

}  // namespace fs::net
