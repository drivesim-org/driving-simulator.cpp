// SPDX-License-Identifier: AGPL-3.0-only
#include "game/crashtest.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>

#include "core/geom.h"
#include "engine/geometries.h"
#include "platform/canvas.h"
#include "render/damage.h"
#include "render/expvehicle.h"
#include "engine/skinmat.h"

namespace fs {

namespace {

uint32_t hashStep(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return s;
}

double rand01(uint32_t& s) { return static_cast<double>(hashStep(s) & 0x00ffffffu) / static_cast<double>(0x01000000u); }

/** Weathered reinforced concrete (formwork seams, tie holes, aggregate grain, and streaks). */
TexturePtr weatheredConcreteTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 256;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#959a9f");
  g.fillRect(0, 0, S, S);

  // Non-uniform surface texture and fine aggregate
  uint32_t rng = 0xc0c4e7e1u;
  for (int i = 0; i < 2400; i++) {
    const double x = rand01(rng) * S;
    const double y = rand01(rng) * S;
    const double sz = 1.0 + rand01(rng) * 3.5;
    const int shade = 115 + static_cast<int>(rand01(rng) * 62.0);
    char css[64];
    std::snprintf(css, sizeof css, "rgba(%d,%d,%d,0.34)", shade, shade + 1, shade - 1);
    g.fillStyle(css);
    g.fillRect(x, y, sz, sz);
  }
  // Vertical dark moisture streaks from the top edge and scuffs near the base
  CanvasGradient damp = g.createLinearGradient(0, 0, 0, S);
  damp.addColorStop(0.0, "rgba(38,42,46,0.22)");
  damp.addColorStop(0.18, "rgba(38,42,46,0.0)");
  damp.addColorStop(0.75, "rgba(32,36,40,0.0)");
  damp.addColorStop(1.0, "rgba(28,30,34,0.34)");
  g.fillStyle(damp);
  g.fillRect(0, 0, S, S);

  // Formwork panel joints and tie-rod holes
  g.strokeStyle("rgba(55,58,62,0.45)");
  g.lineWidth(2.0);
  g.beginPath();
  g.moveTo(0, S * 0.5);
  g.lineTo(S, S * 0.5);
  g.moveTo(S * 0.5, 0);
  g.lineTo(S * 0.5, S);
  g.stroke();

  g.fillStyle("rgba(42,45,48,0.68)");
  for (const double cx : {S * 0.25, S * 0.75}) {
    for (const double cy : {S * 0.25, S * 0.75}) {
      g.beginPath();
      g.arc(cx, cy, 4.0, 0, PI * 2.0);
      g.fill();
    }
  }
  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->wrapS = tex->wrapT = Wrapping::Repeat;
  tex->anisotropy = 4;
  return tex;
}

/** High-contrast black-and-yellow Euro NCAP chevrons with light scuffs and border. */
TexturePtr euroNcapChevronTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int W = 256, H = 128;
  Canvas cv(W, H);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#f2bc1b");
  g.fillRect(0, 0, W, H);

  g.fillStyle("#181b20");
  const double stripeW = 28.0;
  for (double x = -H; x < W + H; x += stripeW * 2.0) {
    g.beginPath();
    g.moveTo(x, 0);
    g.lineTo(x + stripeW, 0);
    g.lineTo(x + stripeW + H * 0.85, H);
    g.lineTo(x + H * 0.85, H);
    g.closePath();
    g.fill();
  }
  // Light service scuffs of rubber/paint
  uint32_t rng = 0x57a1be99u;
  for (int i = 0; i < 180; i++) {
    g.fillStyle(i % 2 == 0 ? "rgba(25,27,30,0.16)" : "rgba(245,245,240,0.12)");
    g.fillRect(rand01(rng) * W, rand01(rng) * H, 2.0 + rand01(rng) * 9.0, 1.5 + rand01(rng) * 3.0);
  }
  g.strokeStyle("#121418");
  g.lineWidth(5.0);
  g.strokeRect(2.5, 2.5, W - 5.0, H - 5.0);

  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->wrapS = tex->wrapT = Wrapping::Repeat;
  tex->anisotropy = 4;
  return tex;
}

/** Euro NCAP load-cell wall plate (grid of 128 load cells on the front face of the wall). */
TexturePtr loadCellGridTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int W = 256, H = 128;
  Canvas cv(W, H);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#7f8790");
  g.fillRect(0, 0, W, H);

  const int cols = 8, rows = 4;
  const double cw = static_cast<double>(W) / cols;
  const double ch = static_cast<double>(H) / rows;
  for (int r = 0; r < rows; r++) {
    for (int c = 0; c < cols; c++) {
      g.fillStyle(((r + c) & 1) ? "#8a929b" : "#788089");
      g.fillRect(c * cw + 2, r * ch + 2, cw - 4, ch - 4);
      g.strokeStyle("rgba(30,34,40,0.65)");
      g.lineWidth(1.5);
      g.strokeRect(c * cw + 1, r * ch + 1, cw - 2, ch - 2);
      // Four mounting bolts on each load-cell tile
      g.fillStyle("#343942");
      for (const double bx : {c * cw + 6.0, (c + 1) * cw - 6.0}) {
        for (const double by : {r * ch + 6.0, (r + 1) * ch - 6.0}) {
          g.beginPath();
          g.arc(bx, by, 1.8, 0, PI * 2.0);
          g.fill();
        }
      }
    }
  }
  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->anisotropy = 4;
  return tex;
}

/** Hexagonal aluminum honeycomb of the Euro NCAP 40% ODB deformable barrier. */
TexturePtr aluminumHoneycombTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 256;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#b4bcc6");
  g.fillRect(0, 0, S, S);

  const double r = 9.0;
  const double dx = r * 1.5;
  const double dy = r * std::sqrt(3.0);
  for (int col = -1; col < static_cast<int>(S / dx) + 2; col++) {
    for (int row = -1; row < static_cast<int>(S / dy) + 2; row++) {
      const double cx = col * dx;
      const double cy = row * dy + ((col & 1) ? dy * 0.5 : 0.0);
      // Deep shaded cell cavity
      g.beginPath();
      for (int k = 0; k < 6; k++) {
        const double a = k * PI / 3.0;
        const double px = cx + std::cos(a) * (r * 0.80);
        const double py = cy + std::sin(a) * (r * 0.80);
        if (k == 0) g.moveTo(px, py);
        else g.lineTo(px, py);
      }
      g.closePath();
      g.fillStyle("#383e47");
      g.fill();
      // Bright aluminum-foil wall facet
      g.strokeStyle("#d5dce4");
      g.lineWidth(1.6);
      g.stroke();
    }
  }
  // Diagonal honeycomb seam and frame border
  g.strokeStyle("rgba(220,228,236,0.45)");
  g.lineWidth(3.0);
  g.strokeRect(2.0, 2.0, S - 4.0, S - 4.0);

  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->wrapS = tex->wrapT = Wrapping::Repeat;
  tex->anisotropy = 4;
  return tex;
}

/** Galvanized structural steel (for trusses, buttresses, ODB trolley, and base plate). */
TexturePtr galvanizedSteelTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 128;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#889099");
  g.fillRect(0, 0, S, S);
  uint32_t rng = 0x9a1fa012u;
  for (int i = 0; i < 420; i++) {
    const int sh = 112 + static_cast<int>(rand01(rng) * 58.0);
    char css[64];
    std::snprintf(css, sizeof css, "rgba(%d,%d,%d,0.38)", sh, sh + 3, sh + 7);
    g.fillStyle(css);
    g.fillRect(rand01(rng) * S, rand01(rng) * S, 4.0 + rand01(rng) * 14.0, 4.0 + rand01(rng) * 14.0);
  }
  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->wrapS = tex->wrapT = Wrapping::Repeat;
  tex->anisotropy = 4;
  return tex;
}

/** High-visibility striped coating for the 254 mm Euro NCAP rigid pole with height ticks. */
TexturePtr poleHazardStripeTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int W = 128, H = 256;
  Canvas cv(W, H);
  Ctx2D g = cv.getContext2D();
  const int bands = 8;
  const double bh = static_cast<double>(H) / bands;
  for (int i = 0; i < bands; i++) {
    g.fillStyle((i % 2 == 0) ? "#d83024" : "#eef2f5");
    g.fillRect(0, i * bh, W, bh);
    g.fillStyle("#181b20");
    g.fillRect(0, i * bh, W, 3.0);
  }
  // Vertical calibration ticks for high-speed cameras
  g.fillStyle("#14171c");
  for (int i = 0; i < bands; i++) {
    g.fillRect(W * 0.44, i * bh + bh * 0.42, W * 0.12, 4.0);
  }
  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->anisotropy = 4;
  return tex;
}

/** Wrap texture for a ribbed 200-liter steel drum with safety band and fluid markings. */
TexturePtr drumSteelTexture(int bodyHex, const char* label) {
  static std::unordered_map<int, TexturePtr> cache;
  auto it = cache.find(bodyHex);
  if (it != cache.end()) return it->second;

  constexpr int W = 256, H = 256;
  Canvas cv(W, H);
  Ctx2D g = cv.getContext2D();
  char bodyCss[16];
  std::snprintf(bodyCss, sizeof bodyCss, "#%06x", bodyHex & 0xffffff);
  g.fillStyle(bodyCss);
  g.fillRect(0, 0, W, H);

  // Horizontal shading from stiffening rolling hoops
  g.fillStyle("rgba(10,14,20,0.34)");
  g.fillRect(0, 74, W, 10);
  g.fillRect(0, 172, W, 10);
  g.fillStyle("rgba(255,255,255,0.18)");
  g.fillRect(0, 70, W, 4);
  g.fillRect(0, 168, W, 4);

  // Central yellow-and-black safety band
  g.fillStyle("#f2be1a");
  g.fillRect(0, 92, W, 72);
  g.fillStyle("#181b20");
  g.fillRect(0, 92, W, 8);
  g.fillRect(0, 156, W, 8);
  g.font("700 22px system-ui, sans-serif");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillText(label, W * 0.5, 128);

  // Minor steel scuffs
  uint32_t rng = static_cast<uint32_t>(bodyHex ^ 0x44ab12cdu);
  for (int i = 0; i < 90; i++) {
    g.fillStyle("rgba(230,236,242,0.16)");
    g.fillRect(rand01(rng) * W, rand01(rng) * H, 4.0 + rand01(rng) * 14.0, 1.5);
  }

  auto tex = canvasTexture(cv);
  tex->srgb = true;
  tex->anisotropy = 4;
  cache[bodyHex] = tex;
  return tex;
}

/** Euro NCAP photogrammetry target (four-quadrant black-and-yellow fiducial disc). */
TexturePtr photogrammetryTargetTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 128;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();
  g.clearRect(0, 0, S, S);
  const double c = S * 0.5, r = S * 0.46;
  for (int q = 0; q < 4; q++) {
    g.beginPath();
    g.moveTo(c, c);
    g.arc(c, c, r, q * PI * 0.5, (q + 1) * PI * 0.5);
    g.closePath();
    g.fillStyle((q % 2 == 0) ? "#f2be1a" : "#15181d");
    g.fill();
  }
  g.strokeStyle("#15181d");
  g.lineWidth(4.0);
  g.beginPath();
  g.arc(c, c, r, 0, PI * 2.0);
  g.stroke();
  tex = canvasTexture(cv);
  tex->srgb = true;
  return tex;
}

/** Floor lane calibration markings (`10m` / `20m` / `30m` / `IMPACT`) with camera crosshairs. */
TexturePtr floorCalibrationMarkTexture(const std::string& label) {
  static std::unordered_map<std::string, TexturePtr> cache;
  auto it = cache.find(label);
  if (it != cache.end()) return it->second;

  constexpr int W = 512, H = 192;
  Canvas cv(W, H);
  Ctx2D g = cv.getContext2D();
  g.clearRect(0, 0, W, H);

  // Transverse calibration line
  const bool isImpact = (label == "IMPACT");
  g.fillStyle(isImpact ? "rgba(244, 190, 24, 0.94)" : "rgba(235, 240, 244, 0.88)");
  g.fillRect(16, H * 0.5 - 6, W - 32, 12);

  // Central backing plate and large stenciled distance text
  g.fillStyle("rgba(22, 26, 32, 0.86)");
  g.fillRect(W * 0.5 - 92, H * 0.5 - 42, 184, 84);
  g.strokeStyle(isImpact ? "#f4be18" : "#e8edf2");
  g.lineWidth(4.0);
  g.strokeRect(W * 0.5 - 92, H * 0.5 - 42, 184, 84);

  g.fillStyle(isImpact ? "#f4be18" : "#f4f7fa");
  g.font("700 48px system-ui, sans-serif");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillText(label, W * 0.5, H * 0.5 + 2);

  // Side photogrammetry targets at the line edges
  for (const double cx : {58.0, W - 58.0}) {
    const double cy = H * 0.5;
    for (int q = 0; q < 4; q++) {
      g.beginPath();
      g.moveTo(cx, cy);
      g.arc(cx, cy, 30.0, q * PI * 0.5, (q + 1) * PI * 0.5);
      g.closePath();
      g.fillStyle((q % 2 == 0) ? "#f4be18" : "#15181d");
      g.fill();
    }
    g.strokeStyle("#eef2f6");
    g.lineWidth(3.0);
    g.beginPath();
    g.arc(cx, cy, 30.0, 0, PI * 2.0);
    g.stroke();
  }

  auto tex = canvasTexture(cv);
  tex->srgb = true;
  tex->anisotropy = 4;
  cache[label] = tex;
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

/** Add an inclined steel beam between points `a` and `b` with cross-section `w x h`. */
void addStrutBeam(Group& parent, const Vector3& a, const Vector3& b, double w, double h, const MaterialPtr& mat) {
  Vector3 delta(b.x - a.x, b.y - a.y, b.z - a.z);
  const double len = delta.length();
  if (len < 1e-4) return;
  auto beam = make<Mesh>(boxGeometry(w, h, len), mat);
  beam->position.set((a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5);
  beam->lookAt(b.x, b.y, b.z);
  beam->castShadow = true;
  parent.add(beam);
}

}  // namespace

const std::vector<std::string>& crashTestObstacles() {
  static const auto* v = new std::vector<std::string>{
      "concreteWall", "offsetBarrier", "rigidPole", "sideTBone", "sideTBoneRight", "rearEnd",
      "oncomingCar", "oncomingTruck", "rampWall", "fluidBarrels",
  };
  return *v;
}

namespace {

/** The barrier trolley comes to the standing vehicle: from the left, from the right, or from behind. */
bool isTrolleyTest(const std::string& obstacle) {
  return obstacle == "sideTBone" || obstacle == "sideTBoneRight" || obstacle == "rearEnd";
}

constexpr double TROLLEY_START = 14.0;

/** How far ahead of the vehicle the obstacle is put: the run-up grows with the speed above 120 km/h. */
double obstacleDistanceFor(const CrashTestConfig& cfg) {
  if (isTrolleyTest(cfg.obstacle)) return 0.0;
  const bool oncoming = (cfg.obstacle == "oncomingCar" || cfg.obstacle == "oncomingTruck");
  const double speed = std::clamp(cfg.vehicleSpeedKmh, 10.0, 300.0);
  return (oncoming ? 68.0 : 44.0) + std::max(0.0, (speed - 120.0) / 180.0) * 46.0;
}

}  // namespace

CrashTestPlan crashTestPlan(const CrashTestConfig& cfg) {
  CrashTestPlan p;
  if (isTrolleyTest(cfg.obstacle)) {
    p.vehicleMoves = false;
    p.side = cfg.obstacle == "sideTBone" ? 1 : (cfg.obstacle == "sideTBoneRight" ? 2 : 3);
    p.obstacleDist = 0.0;
    // (the trolley is 3 m long and starts 14 m away)
    p.space = TROLLEY_START + 3.0;
    p.speedKmh = std::clamp(cfg.obstacleSpeedKmh > 1.0 ? cfg.obstacleSpeedKmh : cfg.vehicleSpeedKmh, 15.0, 160.0);
    return p;
  }
  p.vehicleMoves = true;
  p.side = 0;
  p.obstacleDist = obstacleDistanceFor(cfg);
  // (behind a wall or a post a few metres more: the sled and its ballast; an oncoming vehicle is up to 8 m long)
  const bool oncoming = (cfg.obstacle == "oncomingCar" || cfg.obstacle == "oncomingTruck");
  p.space = p.obstacleDist + (oncoming ? 8.0 : 4.0);
  p.speedKmh = std::clamp(cfg.vehicleSpeedKmh, 10.0, 300.0);
  return p;
}

CrashTestSession::CrashTestSession() { root->name = "crashtest:arena"; }

CrashTestSession::~CrashTestSession() { stop(); }

bool CrashTestSession::oncomingGlbActive() const {
  return oncomingRig_ && oncomingRig_->active();
}

void CrashTestSession::setup(double originX, double originY, double originZ, double yaw, const CrashTestConfig& cfg) {
  // Safely detach the secondary damage rig from any previous oncoming vehicle first
  if (oncomingDamage_) oncomingDamage_->attachToGroup(nullptr, nullptr);
  if (oncomingRig_) oncomingRig_->clear();
  oncomingHealth_.repairAll();

  config = cfg;
  config.vehicleSpeedKmh = std::clamp(config.vehicleSpeedKmh, 10.0, 300.0);
  config.obstacleSpeedKmh = std::clamp(config.obstacleSpeedKmh, 0.0, 160.0);
  ox_ = originX;
  oy_ = originY;
  oz_ = originZ;
  yaw_ = yaw;
  fx_ = -std::sin(yaw);
  fz_ = -std::cos(yaw);
  rx_ = std::cos(yaw);
  rz_ = -std::sin(yaw);

  obsOncoming_ = (cfg.obstacle == "oncomingCar" || cfg.obstacle == "oncomingTruck");
  obsSideTBone_ = isTrolleyTest(cfg.obstacle);
  trolleyFace_ = cfg.obstacle == "sideTBoneRight" ? 1 : (cfg.obstacle == "rearEnd" ? 2 : 0);
  // (the way the trolley rolls: to the right, to the left, or forward)
  tdx_ = trolleyFace_ == 0 ? rx_ : (trolleyFace_ == 1 ? -rx_ : fx_);
  tdz_ = trolleyFace_ == 0 ? rz_ : (trolleyFace_ == 1 ? -rz_ : fz_);
  // Scale proving-ground runway smoothly for 120..300 km/h hyper-velocity approaches (keeps <=120 km/h exact!)
  obsDist_ = obstacleDistanceFor(config);
  obsLat_ = (cfg.obstacle == "offsetBarrier") ? -0.62 : (cfg.obstacle == "rampWall" ? -0.58 : (obsSideTBone_ ? -TROLLEY_START : 0.0));
  obsVel_ = 0.0;
  obsPole_ = (cfg.obstacle == "rigidPole");
  obsRamp_ = (cfg.obstacle == "rampWall");
  obsBarrels_ = (cfg.obstacle == "fluidBarrels");
  sideTrolleyX_ = -14.0;
  sideTrolleyVel_ = 0.0;
  oncomingWheelSpin_ = 0.0;
  oncomingYawOffset_ = 0.0;
  oncomingYawRate_ = 0.0;
  elapsedTime_ = 0.0;
  hitHandled_ = false;
  prevVDist_ = 0.0;
  prevVLat_ = 0.0;
  prevObsDist_ = obsDist_;
  hasPrevDist_ = false;
  launched = false;
  impacted = false;
  active = true;
  setupCounter_++;
  buildObstacleVisuals();
}

void CrashTestSession::buildProvingGroundMarkings() {
  auto lane = make<Group>();
  lane->name = "crashtest:calibrationGrid";
  lane->position.set(ox_, oy_, oz_);
  lane->rotation.y = yaw_;

  static MaterialPtr yellowPaint = lambert({.color = Color(0xf2bc1b), .polygonOffset = true, .polygonOffsetFactor = -2, .polygonOffsetUnits = -4});
  static MaterialPtr darkPaint = lambert({.color = Color(0x181b20), .polygonOffset = true, .polygonOffsetFactor = -2, .polygonOffsetUnits = -4});
  static MaterialPtr whitePaint = lambert({.color = Color(0xe8edf2), .polygonOffset = true, .polygonOffsetFactor = -2, .polygonOffsetUnits = -4});
  static MaterialPtr railSlotMat = makePbrMat(0x3a4048, 0.45, 0.78, galvanizedSteelTexture());
  static MaterialPtr targetMat = lambert({.color = Color(0xffffff), .map = photogrammetryTargetTexture(), .transparent = true, .side = Side::Double, .depthWrite = false});
  static MaterialPtr poleSteel = makePbrMat(0x5a626c, 0.42, 0.80, galvanizedSteelTexture());

  const double laneEnd = obsDist_ + 4.0;

  // 1. Concrete calibration corridor: outer white lines, central tow-sled rail, and camera fiducial stripes
  const double edgeX = 2.55;
  for (const double sx : {-edgeX, edgeX}) {
    auto line = make<Mesh>(planeGeometry(0.14, laneEnd + 4.0), whitePaint);
    line->rotation.x = -PI * 0.5;
    line->position.set(sx, 0.015, -(laneEnd - 2.0) * 0.5);
    lane->add(line);
  }
  // Central steel Euro NCAP tow-cable guide channel
  auto towRail = make<Mesh>(boxGeometry(0.12, 0.014, laneEnd + 2.0), railSlotMat);
  towRail->position.set(0.0, 0.008, -(laneEnd - 2.0) * 0.5);
  lane->add(towRail);

  // High-contrast 2 m black-and-yellow photogrammetry stripes along both edges of the launch lane
  for (double d = -2.0; d < laneEnd; d += 2.0) {
    const int idx = static_cast<int>(std::floor((d + 4.0) * 0.5));
    const MaterialPtr& mat = (idx % 2 == 0) ? yellowPaint : darkPaint;
    for (const double sx : {-2.26, 2.26}) {
      auto seg = make<Mesh>(planeGeometry(0.32, 1.96), mat);
      seg->rotation.x = -PI * 0.5;
      seg->position.set(sx, 0.016, -(d + 1.0));
      lane->add(seg);
    }
  }

  // 2. Crisp distance calibration grid on concrete (`0m`, `10m`, `20m`, `30m`, and `IMPACT` zone ahead of the barrier)
  const auto addCalMark = [&](double distM, const std::string& label) {
    MaterialPtr mat = lambert({.color = Color(0xffffff),
                               .map = floorCalibrationMarkTexture(label),
                               .transparent = true,
                               .depthWrite = false,
                               .polygonOffset = true,
                               .polygonOffsetFactor = -3,
                               .polygonOffsetUnits = -6});
    auto mk = make<Mesh>(planeGeometry(4.2, 1.55), mat);
    mk->rotation.x = -PI * 0.5;
    mk->position.set(0.0, 0.019, -distM);
    mk->renderOrder = 2;
    lane->add(mk);
  };
  addCalMark(0.0, "0m");
  addCalMark(10.0, "10m");
  addCalMark(20.0, "20m");
  addCalMark(30.0, "30m");
  for (const double dm : {40.0, 50.0, 60.0, 70.0, 80.0}) {
    if (dm < obsDist_ - 5.5) {
      addCalMark(dm, std::to_string(static_cast<int>(dm)) + "m");
    }
  }
  if (!obsOncoming_) {
    addCalMark(std::max(34.0, obsDist_ - 3.2), "IMPACT");
  }

  // 3. Side tripods/stands with photogrammetry targets at the impact zone (high-speed camera references)
  const double zoneD = obsOncoming_ ? 34.0 : (obsDist_ - 2.0);
  for (const double sx : {-3.65, 3.65}) {
    auto stand = make<Mesh>(cylinderGeometry(0.045, 0.055, 1.75, 10), poleSteel);
    stand->position.set(sx, 0.875, -zoneD);
    stand->castShadow = true;
    auto foot = make<Mesh>(boxGeometry(0.42, 0.08, 0.42), darkPaint);
    foot->position.set(sx, 0.04, -zoneD);
    auto disc = make<Mesh>(planeGeometry(0.42, 0.42), targetMat);
    disc->position.set(sx, 1.52, -zoneD + 0.06);
    lane->add(stand, foot, disc);
  }

  root->add(lane);
}

void CrashTestSession::buildOncomingFallback(bool isTruck) {
  oncomingFallback_ = make<Group>();
  oncomingFallback_->name = "crashtest:oncomingFallback";
  oncomingFallbackWheels_.clear();

  static MaterialPtr glassMat = makePbrMat(0x1f2a36, 0.12, 0.15);
  static MaterialPtr darkTrim = lambert({.color = Color(0x1d2025)});
  static MaterialPtr tyreMat = lambert({.color = Color(0x1b1d20)});
  static MaterialPtr rimMat = makePbrMat(0xbcc4cc, 0.28, 0.85);
  static MaterialPtr headLampOn = basic({.color = Color(0xfff5d4), .toneMapped = false});
  static MaterialPtr tailRed = lambert({.color = Color(0x9a1814)});

  const auto makeWheel = [&](double x, double y, double z, double r, double w) {
    auto wg = make<Group>();
    wg->position.set(x, y, z);
    auto t = make<Mesh>(cylinderGeometry(r, r, w, 16)->rotateZ(PI / 2).shared_from_this(), tyreMat);
    auto rm = make<Mesh>(cylinderGeometry(r * 0.62, r * 0.62, w * 1.04, 12)->rotateZ(PI / 2).shared_from_this(), rimMat);
    t->castShadow = true;
    wg->add(t, rm);
    oncomingFallback_->add(wg);
    oncomingFallbackWheels_.push_back(wg);
  };

  if (isTruck) {
    MaterialPtr cabMat = makePbrMat(0xbe3428, 0.34, 0.28);
    MaterialPtr boxMat = makePbrMat(0xe2e6ea, 0.55, 0.12);
    auto cab = make<Mesh>(boxGeometry(2.44, 2.15, 2.05), cabMat);
    cab->position.set(0, 1.56, -2.60);
    cab->castShadow = true;
    auto wind = make<Mesh>(boxGeometry(2.18, 0.88, 0.08), glassMat);
    wind->position.set(0, 2.05, -3.60);
    auto grille = make<Mesh>(boxGeometry(1.96, 0.62, 0.08), darkTrim);
    grille->position.set(0, 1.15, -3.62);
    auto bumper = make<Mesh>(boxGeometry(2.46, 0.36, 0.22), darkTrim);
    bumper->position.set(0, 0.58, -3.64);
    auto cargo = make<Mesh>(boxGeometry(2.50, 2.65, 5.45), boxMat);
    cargo->position.set(0, 1.98, 1.15);
    cargo->castShadow = true;
    for (const double sx : {-0.92, 0.92}) {
      auto hl = make<Mesh>(boxGeometry(0.32, 0.18, 0.06), headLampOn);
      hl->position.set(sx, 0.82, -3.66);
      oncomingFallback_->add(hl);
    }
    oncomingFallback_->add(cab, wind, grille, bumper, cargo);
    makeWheel(-1.08, 0.48, -2.35, 0.48, 0.30);
    makeWheel(1.08, 0.48, -2.35, 0.48, 0.30);
    makeWheel(-1.08, 0.48, 2.05, 0.48, 0.38);
    makeWheel(1.08, 0.48, 2.05, 0.48, 0.38);
  } else {
    MaterialPtr bodyMat = makePbrMat(oncomingPaint_ >= 0 ? oncomingPaint_ : 0x1e4d8c, 0.28, 0.35);
    auto lower = make<Mesh>(boxGeometry(1.76, 0.62, 4.38), bodyMat);
    lower->position.set(0, 0.58, 0);
    lower->castShadow = true;
    auto cabin = make<Mesh>(boxGeometry(1.48, 0.54, 2.02), bodyMat);
    cabin->position.set(0, 1.14, 0.15);
    cabin->castShadow = true;
    auto wind = make<Mesh>(boxGeometry(1.38, 0.46, 0.08), glassMat);
    wind->position.set(0, 1.12, -0.86);
    wind->rotation.x = -0.58;
    auto grille = make<Mesh>(boxGeometry(0.92, 0.20, 0.06), darkTrim);
    grille->position.set(0, 0.62, -2.19);
    auto bumper = make<Mesh>(boxGeometry(1.78, 0.26, 0.16), bodyMat);
    bumper->position.set(0, 0.36, -2.18);
    for (const double sx : {-0.64, 0.64}) {
      auto hl = make<Mesh>(boxGeometry(0.32, 0.16, 0.06), headLampOn);
      hl->position.set(sx, 0.64, -2.20);
      auto tl = make<Mesh>(boxGeometry(0.30, 0.16, 0.06), tailRed);
      tl->position.set(sx, 0.68, 2.20);
      oncomingFallback_->add(hl, tl);
    }
    oncomingFallback_->add(lower, cabin, wind, grille, bumper);
    makeWheel(-0.82, 0.32, -1.32, 0.32, 0.21);
    makeWheel(0.82, 0.32, -1.32, 0.32, 0.21);
    makeWheel(-0.82, 0.32, 1.32, 0.32, 0.21);
    makeWheel(0.82, 0.32, 1.32, 0.32, 0.21);
  }
}

void CrashTestSession::syncOncomingRig(double dt) {
  if (!obsOncoming_ || !oncomingRig_) return;
  const bool ok = oncomingRig_->sync(oncomingAssetId_, ModelLod::Full, oncomingPaint_, &oncomingTargetLWH_);
  if (oncomingFallback_) oncomingFallback_->visible = !ok;

  if (ok) {
    // Synchronize collision dimensions with the actual loaded GLB bounds
    Vector3 bMin, bMax;
    if (oncomingRig_->localBounds(bMin, bMax)) {
      obsHalfW_ = std::clamp((bMax.x - bMin.x) * 0.5, 0.78, 1.35);
      obsHalfL_ = std::clamp((bMax.z - bMin.z) * 0.5, 1.95, 4.30);
    }
    Vector3 wp;
    double wRad = oncomingWheelRadius_;
    if (oncomingRig_->wheelLocalPos(0, wp, wRad) && wRad > 0.20) {
      oncomingWheelRadius_ = wRad;
    }
    // Wheel spin and lighting (low+high beams on approach, brake lights and hazard flashers after impact!)
    if (dt > 0.0 && std::abs(obsVel_) > 0.05) {
      oncomingWheelSpin_ += (obsVel_ * dt) / std::max(0.20, oncomingWheelRadius_);
    }
    oncomingRig_->setWheels({0.0, 0.0}, {oncomingWheelSpin_, oncomingWheelSpin_, oncomingWheelSpin_, oncomingWheelSpin_});
    const bool hazardBlink = impacted && (std::fmod(elapsedTime_ * 2.4, 1.0) < 0.52);
    oncomingRig_->setLamps(true, !impacted, impacted, false, hazardBlink, hazardBlink);
  } else if (dt > 0.0 && std::abs(obsVel_) > 0.05) {
    oncomingWheelSpin_ += (obsVel_ * dt) / std::max(0.20, oncomingWheelRadius_);
    for (const auto& wg : oncomingFallbackWheels_) {
      if (wg) wg->rotation.x = -oncomingWheelSpin_;
    }
  }
}

void CrashTestSession::buildObstacleVisuals() {
  root->clear();
  barrels_.clear();
  honeycombBlock_.reset();
  oncomingVisualRoot_.reset();
  oncomingFallback_.reset();
  oncomingFallbackWheels_.clear();

  buildProvingGroundMarkings();

  obstacleObj_ = make<Group>();
  obstacleObj_->name = "crashtest:obstacle:" + config.obstacle;
  obstacleObj_->position.set(ox_ + fx_ * obsDist_ + rx_ * obsLat_, oy_, oz_ + fz_ * obsDist_ + rz_ * obsLat_);
  obstacleObj_->rotation.y = yaw_;
  if (obsSideTBone_) {
    // (the trolley's honeycomb face looks the way it rolls)
    obstacleObj_->position.set(ox_ - tdx_ * TROLLEY_START, oy_, oz_ - tdz_ * TROLLEY_START);
    obstacleObj_->rotation.y = yaw_ + (trolleyFace_ == 1 ? PI : (trolleyFace_ == 2 ? PI * 0.5 : 0.0));
  }

  static MaterialPtr concreteMat = makePbrMat(0xd6dadf, 0.88, 0.02, weatheredConcreteTexture());
  static MaterialPtr concreteDarkMat = makePbrMat(0xa6abb2, 0.90, 0.02, weatheredConcreteTexture());
  static MaterialPtr chevronMat = makePbrMat(0xffffff, 0.44, 0.08, euroNcapChevronTexture());
  static MaterialPtr loadCellMat = makePbrMat(0xdce2e8, 0.36, 0.78, loadCellGridTexture());
  static MaterialPtr honeycombMat = makePbrMat(0xe0e6ec, 0.34, 0.80, aluminumHoneycombTexture());
  static MaterialPtr galvSteelMat = makePbrMat(0xc8d0d8, 0.42, 0.82, galvanizedSteelTexture());
  static MaterialPtr darkSteelMat = makePbrMat(0x2d3238, 0.48, 0.76);
  static MaterialPtr boltSteelMat = makePbrMat(0xb6bec8, 0.28, 0.92);
  static MaterialPtr poleStripeMat = makePbrMat(0xffffff, 0.32, 0.42, poleHazardStripeTexture());
  static MaterialPtr targetMat = lambert({.color = Color(0xffffff), .map = photogrammetryTargetTexture(), .transparent = true, .side = Side::Double, .depthWrite = false});
  static MaterialPtr rampDeckMat = makePbrMat(0x3a4048, 0.56, 0.65, galvanizedSteelTexture());
  static MaterialPtr yellowTrimMat = makePbrMat(0xf0b81c, 0.42, 0.12);

  if (config.obstacle == "rigidPole") {
    // 1. Euro NCAP 254 mm diameter rigid pole (R = 0.127 m) seated into a flush recessed asphalt foundation socket
    obsHalfW_ = 0.16;
    obsHalfL_ = 0.127;

    // Flush circular concrete foundation ring embedded cleanly into the asphalt (zero raised box slab clipping tires!)
    auto flushRing = make<Mesh>(cylinderGeometry(0.42, 0.44, 0.014, 28), concreteDarkMat);
    flushRing->position.set(0, 0.007, 0);
    flushRing->receiveShadow = true;

    // Low-profile galvanized steel anchor flange collar with 8 recessed hex bolts
    auto collar = make<Mesh>(cylinderGeometry(0.24, 0.25, 0.018, 24), galvSteelMat);
    collar->position.set(0, 0.017, 0);
    collar->receiveShadow = true;
    for (int b = 0; b < 8; b++) {
      const double a = (static_cast<double>(b) / 8.0) * 2.0 * PI + PI / 8.0;
      auto bolt = make<Mesh>(cylinderGeometry(0.016, 0.016, 0.018, 6), boltSteelMat);
      bolt->position.set(std::cos(a) * 0.195, 0.028, std::sin(a) * 0.195);
      obstacleObj_->add(bolt);
    }
    // 4 compact flush weld-tabs seated tightly around the 254 mm shaft base
    for (int g = 0; g < 4; g++) {
      const double a = g * PI * 0.5;
      auto gusset = make<Mesh>(boxGeometry(0.024, 0.09, 0.075), darkSteelMat);
      gusset->position.set(std::sin(a) * 0.155, 0.062, std::cos(a) * 0.155);
      gusset->rotation.y = a;
      gusset->castShadow = true;
      obstacleObj_->add(gusset);
    }
    // The 254 mm steel pole extending directly out of the flush socket with striped calibration markings and top cap
    auto pole = make<Mesh>(cylinderGeometry(0.127, 0.127, 2.94, 24), poleStripeMat);
    pole->position.set(0, 1.49, 0);
    pole->castShadow = true;
    auto cap = make<Mesh>(cylinderGeometry(0.155, 0.155, 0.045, 18), darkSteelMat);
    cap->position.set(0, 2.98, 0);
    obstacleObj_->add(flushRing, collar, pole, cap);

  } else if (config.obstacle == "offsetBarrier") {
    // 2. Euro NCAP 40% ODB deformable barrier: aluminum honeycomb mounted on a heavy steel test trolley
    obsHalfW_ = 0.88;
    obsHalfL_ = 0.68;

    // Steel trolley base with side chevrons and hold-down shoes
    auto sledBase = make<Mesh>(boxGeometry(1.94, 0.22, 1.68), galvSteelMat);
    sledBase->position.set(0, 0.11, -0.18);
    sledBase->castShadow = true;
    for (const double sx : {-0.98, 0.98}) {
      auto sideWarn = make<Mesh>(boxGeometry(0.03, 0.18, 1.56), chevronMat);
      sideWarn->position.set(sx, 0.12, -0.18);
      obstacleObj_->add(sideWarn);
    }
    // Heavy steel backing wall + concrete ballast block + rear steel struts
    auto backPlate = make<Mesh>(boxGeometry(1.86, 1.44, 0.16), darkSteelMat);
    backPlate->position.set(0, 0.94, -0.10);
    backPlate->castShadow = true;
    auto ballast = make<Mesh>(boxGeometry(1.78, 1.12, 0.72), concreteMat);
    ballast->position.set(0, 0.78, -0.58);
    ballast->castShadow = true;
    for (const double sx : {-0.76, 0.76}) {
      addStrutBeam(*obstacleObj_, Vector3(sx, 1.50, -0.16), Vector3(sx, 0.22, -0.98), 0.10, 0.12, galvSteelMat);
    }
    // Two-tier deformable ODB aluminum honeycomb block (crushes on impact!)
    honeycombBlock_ = make<Group>();
    honeycombBlock_->name = "crashtest:odbHoneycomb";
    honeycombBlock_->position.set(0, 0, -0.02);
    auto mainBlock = make<Mesh>(boxGeometry(1.66, 0.66, 0.46), honeycombMat);
    mainBlock->position.set(0, 0.66, 0.23);
    mainBlock->castShadow = true;
    // Protruding lower bumper honeycomb element of the Euro NCAP ODB barrier
    auto bumperNose = make<Mesh>(boxGeometry(1.66, 0.32, 0.20), honeycombMat);
    bumperNose->position.set(0, 0.44, 0.56);
    bumperNose->castShadow = true;
    // Aluminum mounting-frame trim and calibration markers
    auto topTrim = make<Mesh>(boxGeometry(1.74, 0.06, 0.48), yellowTrimMat);
    topTrim->position.set(0, 1.01, 0.24);
    honeycombBlock_->add(mainBlock, bumperNose, topTrim);

    // Top header plate with chevrons and photogrammetry fiducials
    auto topChevron = make<Mesh>(boxGeometry(1.86, 0.32, 0.05), chevronMat);
    topChevron->position.set(0, 1.46, 0.01);
    for (const double sx : {-0.72, 0.72}) {
      auto t = make<Mesh>(planeGeometry(0.24, 0.24), targetMat);
      t->position.set(sx, 1.46, 0.045);
      obstacleObj_->add(t);
    }
    obstacleObj_->add(sledBase, backPlate, ballast, honeycombBlock_, topChevron);

  } else if (obsSideTBone_) {
    // Euro NCAP AE-MDB Moving Deformable Barrier Trolley: into the left flank (-X -> +X), the right one, or the tail
    obsHalfW_ = 0.85;
    obsHalfL_ = 0.90;
    auto sled = make<Mesh>(boxGeometry(2.25, 0.24, 1.72), galvSteelMat);
    sled->position.set(-0.22, 0.34, 0.0);
    sled->castShadow = true;
    auto ballast = make<Mesh>(boxGeometry(1.30, 0.72, 1.56), darkSteelMat);
    ballast->position.set(-0.62, 0.82, 0.0);
    ballast->castShadow = true;
    auto chevronSide = make<Mesh>(boxGeometry(2.15, 0.22, 1.76), chevronMat);
    chevronSide->position.set(-0.22, 0.35, 0.0);
    // 4 rubber trolley wheels
    for (const double wx : {-0.98, 0.48}) {
      for (const double wz : {-0.76, 0.76}) {
        auto wh = make<Mesh>(cylinderGeometry(0.24, 0.24, 0.18, 16)->rotateX(PI * 0.5).shared_from_this(), darkSteelMat);
        wh->position.set(wx, 0.24, wz);
        wh->castShadow = true;
        obstacleObj_->add(wh);
      }
    }
    // Deformable AE-MDB aluminum honeycomb bumper block on the +X impact face (faces vehicle's left B-pillar!)
    honeycombBlock_ = make<Group>();
    honeycombBlock_->name = "crashtest:sideAemdbHoneycomb";
    honeycombBlock_->position.set(0.88, 0.0, 0.0);
    auto face = make<Mesh>(boxGeometry(0.50, 0.62, 1.68), honeycombMat);
    face->position.set(0.25, 0.64, 0.0);
    face->castShadow = true;
    auto lowerLip = make<Mesh>(boxGeometry(0.18, 0.26, 1.68), yellowTrimMat);
    lowerLip->position.set(0.54, 0.44, 0.0);
    honeycombBlock_->add(face, lowerLip);
    obstacleObj_->add(sled, ballast, chevronSide, honeycombBlock_);

  } else if (config.obstacle == "oncomingCar" || config.obstacle == "oncomingTruck") {
    // 3 & 4. Real Blender GLB oncoming vehicles (`golf4` / `bora` and `box_truck_12t`) with live `VehicleDamageRig`!
    const bool isTruck = (config.obstacle == "oncomingTruck");
    obsHalfW_ = isTruck ? 1.26 : 0.88;
    obsHalfL_ = isTruck ? 3.85 : 2.22;

    if (isTruck) {
      oncomingAssetId_ = "box_truck_12t";
      oncomingPaint_ = -1;  // factory Mercedes-Benz Actros 12t livery
      oncomingTargetLWH_ = {7.80, 2.50, 3.25};
      oncomingWheelRadius_ = 0.48;
    } else {
      oncomingAssetId_ = (setupCounter_ % 2 == 1) ? "golf4" : "bora";
      oncomingPaint_ = (setupCounter_ % 2 == 1) ? 0x1e4d8c : 0x9c2224;
      oncomingTargetLWH_ = {4.42, 1.76, 1.46};
      oncomingWheelRadius_ = 0.32;
    }

    oncomingVisualRoot_ = make<Group>();
    oncomingVisualRoot_->name = "crashtest:oncomingVehicle:" + oncomingAssetId_;
    // Rotate 180 deg so the vehicle nose (-Z) faces the player (+Z in obstacle space)
    oncomingVisualRoot_->rotation.y = PI;

    if (!oncomingRig_) oncomingRig_ = std::make_unique<ExpVehicleRig>();
    oncomingRig_->clear();
    oncomingVisualRoot_->add(oncomingRig_->holder);

    buildOncomingFallback(isTruck);
    oncomingVisualRoot_->add(oncomingFallback_);
    obstacleObj_->add(oncomingVisualRoot_);

    syncOncomingRig(0.0);

    // Attach full secondary soft-body deformation for the oncoming vehicle!
    if (!oncomingDamage_) oncomingDamage_ = std::make_unique<VehicleDamageRig>();
    oncomingDamage_->attachToGroup(oncomingVisualRoot_, oncomingRig_.get(),
                                   oncomingTargetLWH_[0], oncomingTargetLWH_[1], oncomingTargetLWH_[2]);
    root->add(oncomingDamage_->worldGroup);

  } else if (config.obstacle == "rampWall") {
    // 5. Rollover launch ramp on a heavy galvanized steel space truss + concrete abutment (no floating planks!)
    obsHalfW_ = 0.84;
    obsHalfL_ = 1.98;

    // Concrete rear abutment supporting the high end of the ramp flush with the deck
    auto abutment = make<Mesh>(boxGeometry(1.78, 1.18, 0.92), concreteMat);
    abutment->position.set(0, 0.59, -1.78);
    abutment->castShadow = true;
    abutment->receiveShadow = true;
    auto abutCap = make<Mesh>(boxGeometry(1.82, 0.08, 0.96), concreteDarkMat);
    abutCap->position.set(0, 1.20, -1.78);
    obstacleObj_->add(abutment, abutCap);

    // Inclined steel deck (front lip near ground y ~= 0.05 at z = +1.92, rear end resting on the abutment)
    constexpr double slopeRad = 0.285;
    auto deck = make<Mesh>(boxGeometry(1.62, 0.09, 3.72), rampDeckMat);
    deck->position.set(0, 0.58, 0.10);
    deck->rotation.x = slopeRad;
    deck->castShadow = true;
    deck->receiveShadow = true;
    obstacleObj_->add(deck);

    // Side chevron guard rails along the deck edges and steel entry wedge at ground level
    for (const double sx : {-0.79, 0.79}) {
      auto kerb = make<Mesh>(boxGeometry(0.08, 0.14, 3.66), chevronMat);
      kerb->position.set(sx, 0.61, 0.12);
      kerb->rotation.x = slopeRad;
      kerb->castShadow = true;
      obstacleObj_->add(kerb);
    }
    auto lip = make<Mesh>(boxGeometry(1.64, 0.05, 0.26), yellowTrimMat);
    lip->position.set(0, 0.025, 1.96);
    obstacleObj_->add(lip);

    // Galvanized steel space truss spanning beneath the entire ramp deck
    const auto deckUndersideY = [&](double z) { return std::max(0.08, 0.54 - z * std::sin(slopeRad)); };
    const double colZs[3] = {1.05, 0.12, -0.82};
    for (const double sx : {-0.68, 0.68}) {
      // Lower steel chord beam resting on the asphalt
      auto sill = make<Mesh>(boxGeometry(0.11, 0.08, 3.30), galvSteelMat);
      sill->position.set(sx, 0.04, 0.28);
      sill->castShadow = true;
      obstacleObj_->add(sill);

      // Longitudinal inclined stringer beneath the deck
      addStrutBeam(*obstacleObj_, Vector3(sx, 0.08, 1.82), Vector3(sx, deckUndersideY(-1.28), -1.28), 0.09, 0.11, galvSteelMat);

      // Vertical posts and diagonal Warren-truss braces
      for (int i = 0; i < 3; i++) {
        const double zc = colZs[i];
        const double topY = deckUndersideY(zc);
        auto col = make<Mesh>(boxGeometry(0.09, topY - 0.06, 0.09), galvSteelMat);
        col->position.set(sx, 0.06 + (topY - 0.06) * 0.5, zc);
        col->castShadow = true;
        obstacleObj_->add(col);
      }
      addStrutBeam(*obstacleObj_, Vector3(sx, 0.08, 1.05), Vector3(sx, deckUndersideY(0.12), 0.12), 0.065, 0.065, galvSteelMat);
      addStrutBeam(*obstacleObj_, Vector3(sx, 0.08, 0.12), Vector3(sx, deckUndersideY(-0.82), -0.82), 0.065, 0.065, galvSteelMat);
      addStrutBeam(*obstacleObj_, Vector3(sx, deckUndersideY(0.12), 0.12), Vector3(sx, 0.08, -0.82), 0.065, 0.065, galvSteelMat);
      addStrutBeam(*obstacleObj_, Vector3(sx, 0.08, -0.82), Vector3(sx, deckUndersideY(-1.30), -1.30), 0.065, 0.065, galvSteelMat);
    }
    // Cross bracing between the left and right trusses
    for (const double zc : colZs) {
      addStrutBeam(*obstacleObj_, Vector3(-0.68, 0.08, zc), Vector3(0.68, 0.08, zc), 0.07, 0.07, darkSteelMat);
      addStrutBeam(*obstacleObj_, Vector3(-0.68, deckUndersideY(zc) - 0.04, zc), Vector3(0.68, deckUndersideY(zc) - 0.04, zc), 0.07, 0.07, darkSteelMat);
    }

  } else if (config.obstacle == "fluidBarrels") {
    // 6. Ribbed industrial 200-liter steel drums (with rolling hoops, chimes, lid, and bungs)
    obsHalfW_ = 1.55;
    obsHalfL_ = 1.45;

    MaterialPtr blueDrumMat = makePbrMat(0xffffff, 0.36, 0.54, drumSteelTexture(0x1b62a0, "WATER 200L"));
    MaterialPtr tealDrumMat = makePbrMat(0xffffff, 0.36, 0.54, drumSteelTexture(0x167862, "COOLANT"));
    static MaterialPtr lidMat = makePbrMat(0x28323c, 0.42, 0.72);
    static MaterialPtr hoopMat = makePbrMat(0x232a32, 0.38, 0.78);
    static MaterialPtr bungMat = makePbrMat(0xd6a622, 0.30, 0.85);

    int barrelIdx = 0;
    for (int r = 0; r < 3; r++) {
      for (int c = -r; c <= r; c += 2) {
        const bool coolant = (barrelIdx % 2 == 1);
        auto bg = make<Group>();
        bg->name = "crashtest:barrel_" + std::to_string(barrelIdx);
        bg->position.set(c * 0.40, 0.45, (1 - r) * 0.70);

        auto shell = make<Mesh>(cylinderGeometry(0.285, 0.285, 0.88, 22, 1, true), coolant ? tealDrumMat : blueDrumMat);
        shell->castShadow = true;
        auto topLid = make<Mesh>(cylinderGeometry(0.278, 0.278, 0.02, 20), lidMat);
        topLid->position.y = 0.43;
        auto botLid = make<Mesh>(cylinderGeometry(0.278, 0.278, 0.02, 20), lidMat);
        botLid->position.y = -0.43;
        bg->add(shell, topLid, botLid);

        // Two rolled end chimes + two corrugated rolling hoops around the drum shell
        for (const double ry : {-0.435, -0.155, 0.155, 0.435}) {
          const double rad = (std::abs(ry) > 0.3) ? 0.288 : 0.296;
          auto hoop = make<Mesh>(torusGeometry(rad, 0.015, 7, 22)->rotateX(PI * 0.5).shared_from_this(), hoopMat);
          hoop->position.y = ry;
          bg->add(hoop);
        }
        // Two bung fittings with plugs on the top head (2" fill bung and 3/4" vent)
        auto bungBig = make<Mesh>(cylinderGeometry(0.036, 0.036, 0.032, 10), bungMat);
        bungBig->position.set(0.12, 0.45, 0.06);
        auto bungSmall = make<Mesh>(cylinderGeometry(0.020, 0.020, 0.028, 10), boltSteelMat);
        bungSmall->position.set(-0.14, 0.448, -0.05);
        bg->add(bungBig, bungSmall);

        obstacleObj_->add(bg);
        barrels_.push_back(Barrel{bg, Vector3(0, 0, 0), Vector3(0, 0, 0), coolant ? 0x1e6040 : 0x226898, false});
        barrelIdx++;
      }
    }

    // Attach VFX container for instant splashes and glossy puddles when barrels burst
    if (!oncomingDamage_) oncomingDamage_ = std::make_unique<VehicleDamageRig>();
    oncomingDamage_->attachToGroup(nullptr, nullptr);
    root->add(oncomingDamage_->worldGroup);

  } else {
    // 7. Full-width rigid reinforced-concrete Euro NCAP wall with load-cell plate, chevrons, and steel buttresses
    obsHalfW_ = 2.70;
    obsHalfL_ = 0.88;

    // Massive weathered reinforced-concrete monolith + lower plinth + top cap slab
    auto wall = make<Mesh>(boxGeometry(5.40, 2.24, 1.66), concreteMat);
    wall->position.set(0, 1.12, 0);
    wall->castShadow = true;
    wall->receiveShadow = true;
    auto plinth = make<Mesh>(boxGeometry(5.68, 0.16, 1.92), concreteDarkMat);
    plinth->position.set(0, 0.08, 0);
    auto topCap = make<Mesh>(boxGeometry(5.52, 0.10, 1.76), concreteDarkMat);
    topCap->position.set(0, 2.28, 0);
    obstacleObj_->add(wall, plinth, topCap);

    // Front impact face (+Z): steel Euro NCAP load-cell plate + high-contrast black-and-yellow chevrons
    auto loadPlate = make<Mesh>(boxGeometry(4.60, 1.06, 0.06), loadCellMat);
    loadPlate->position.set(0, 0.78, 0.85);
    loadPlate->receiveShadow = true;
    auto topChevron = make<Mesh>(boxGeometry(5.36, 0.42, 0.05), chevronMat);
    topChevron->position.set(0, 1.62, 0.85);
    for (const double sx : {-2.48, 2.48}) {
      auto sideChevron = make<Mesh>(boxGeometry(0.40, 1.18, 0.06), chevronMat);
      sideChevron->position.set(sx, 0.80, 0.85);
      auto target = make<Mesh>(planeGeometry(0.34, 0.34), targetMat);
      target->position.set(sx * 0.90, 2.04, 0.86);
      obstacleObj_->add(sideChevron, target);
    }
    obstacleObj_->add(loadPlate, topChevron);

    // Rear steel buttresses (3 heavy triangular I-beam supports behind the monolith at -Z)
    for (const double sx : {-1.95, 0.0, 1.95}) {
      auto vCol = make<Mesh>(boxGeometry(0.20, 2.08, 0.22), galvSteelMat);
      vCol->position.set(sx, 1.08, -0.92);
      vCol->castShadow = true;
      auto pad = make<Mesh>(boxGeometry(0.56, 0.16, 0.64), concreteDarkMat);
      pad->position.set(sx, 0.08, -2.18);
      auto tie = make<Mesh>(boxGeometry(0.18, 0.14, 1.32), darkSteelMat);
      tie->position.set(sx, 0.15, -1.52);
      addStrutBeam(*obstacleObj_, Vector3(sx, 2.04, -0.92), Vector3(sx, 0.16, -2.18), 0.18, 0.22, galvSteelMat);
      addStrutBeam(*obstacleObj_, Vector3(sx, 1.08, -0.92), Vector3(sx, 0.16, -1.56), 0.12, 0.14, darkSteelMat);
      obstacleObj_->add(vCol, pad, tie);
    }
    auto rearCross = make<Mesh>(boxGeometry(4.20, 0.16, 0.16), darkSteelMat);
    rearCross->position.set(0, 1.16, -1.50);
    rearCross->castShadow = true;
    obstacleObj_->add(rearCross);
  }
  root->add(obstacleObj_);
}

void CrashTestSession::launch(Vehicle& v) {
  if (!active) return;
  v.teleport(ox_, oy_ + 0.06, oz_, yaw_);
  v.resetDrivetrain(true);
  if (obsSideTBone_) {
    // Target vehicle sits stationary at impact zone while AE-MDB side barrier trolley charges broadside from left!
    v.vel = {0.0, 0.0, 0.0};
    v.speed = 0.0;
    const double spdKmh = (config.obstacleSpeedKmh > 1.0) ? config.obstacleSpeedKmh : config.vehicleSpeedKmh;
    sideTrolleyX_ = -TROLLEY_START;
    sideTrolleyVel_ = std::clamp(spdKmh, 15.0, 160.0) / 3.6;
    obsLat_ = sideTrolleyX_;
    obsVel_ = 0.0;
  } else {
    const double vms = config.vehicleSpeedKmh / 3.6;
    v.vel = {fx_ * vms, 0.0, fz_ * vms};
    v.speed = vms;
    if (obsOncoming_) {
      obsVel_ = config.obstacleSpeedKmh / 3.6;
    } else {
      obsVel_ = 0.0;
    }
  }
  launched = true;
  impacted = false;
  hitHandled_ = false;
  impactStopPen_ = 0.0;
  prevVDist_ = 0.0;
  prevVLat_ = 0.0;
  prevObsDist_ = obsDist_;
  hasPrevDist_ = true;
}

std::vector<LocalImpact> CrashTestSession::step(Vehicle& v, double dt, std::vector<Vector3>* outSpillPts) {
  std::vector<LocalImpact> hits;
  if (!active) return hits;
  const double h = std::clamp(dt, 0.0, 0.1);
  if (h <= 0.0) return hits;
  elapsedTime_ += h;

  const double stepStartObsDist = obsDist_;

  // Oncoming vehicle motion before and after impact (with realistic braking and yaw spin on offset impacts)
  if (obsOncoming_) {
    if (launched && !impacted && obsVel_ > 0.0) {
      obsDist_ -= obsVel_ * h;
    } else if (impacted) {
      if (std::abs(obsVel_) > 0.05) {
        obsDist_ -= obsVel_ * h;
        const double decel = 14.0 * h;
        if (obsVel_ > 0.0) obsVel_ = std::max(0.0, obsVel_ - decel);
        else obsVel_ = std::min(0.0, obsVel_ + decel);
      }
      if (std::abs(oncomingYawRate_) > 0.01) {
        oncomingYawOffset_ += oncomingYawRate_ * h;
        oncomingYawRate_ *= std::max(0.0, 1.0 - 3.6 * h);
      }
    }
    if (obstacleObj_) {
      obstacleObj_->position.set(ox_ + fx_ * obsDist_ + rx_ * obsLat_, oy_, oz_ + fz_ * obsDist_ + rz_ * obsLat_);
      obstacleObj_->rotation.y = yaw_ + oncomingYawOffset_;
    }
    syncOncomingRig(h);

    // Step secondary damage rig for the oncoming vehicle (JBeam cage, tumbling GLB hood/wheel, steam, puddles)
    if (oncomingDamage_ && obstacleObj_) {
      const Vector3 obsPos = obstacleObj_->position;
      Quaternion obsQuat;
      obsQuat.setFromAxisAngle(Vector3(0, 1, 0), yaw_ + oncomingYawOffset_ + PI);
      oncomingDamage_->step(oncomingHealth_, obsPos, obsQuat, h, elapsedTime_, [this](double, double) { return oy_; });
      oncomingDamage_->syncToHealth(oncomingHealth_);
    }
  }

  // Physics of flying dented 200-liter barrels + splash/puddle animation
  if (obsBarrels_) {
    for (Barrel& b : barrels_) {
      if (!b.hit || !b.group) continue;
      b.vel.y -= 9.81 * h;
      b.group->position.x += b.vel.x * h;
      b.group->position.y += b.vel.y * h;
      b.group->position.z += b.vel.z * h;
      if (b.group->position.y < 0.30) {
        b.group->position.y = 0.30;
        if (b.vel.y < -0.5) b.vel.y = -b.vel.y * 0.35;
        else b.vel.y = 0.0;
        const double damp = std::max(0.0, 1.0 - 3.8 * h);
        b.vel.x *= damp;
        b.vel.z *= damp;
        b.angVel.multiplyScalar(damp);
      }
      b.group->rotation.x += b.angVel.x * h;
      b.group->rotation.y += b.angVel.y * h;
      b.group->rotation.z += b.angVel.z * h;
    }
    if (oncomingDamage_ && obstacleObj_) {
      oncomingDamage_->step(oncomingHealth_, obstacleObj_->position, Quaternion(), h, elapsedTime_, [this](double, double) { return oy_; });
    }
  }

  // The AE-MDB trolley rolling at the standing vehicle: into its left flank, its right flank or its tail
  if (obsSideTBone_) {
    if (launched && !impacted && sideTrolleyVel_ > 0.0) {
      sideTrolleyX_ += sideTrolleyVel_ * h;
      obsLat_ = sideTrolleyX_;
    } else if (impacted && std::abs(sideTrolleyVel_) > 0.05) {
      sideTrolleyX_ += sideTrolleyVel_ * h;
      obsLat_ = sideTrolleyX_;
      const double decel = 18.0 * h;
      sideTrolleyVel_ = (sideTrolleyVel_ > 0.0) ? std::max(0.0, sideTrolleyVel_ - decel)
                                                : std::min(0.0, sideTrolleyVel_ + decel);
    }
    if (obstacleObj_) {
      obstacleObj_->position.set(ox_ + tdx_ * sideTrolleyX_, oy_, oz_ + tdz_ * sideTrolleyX_);
    }
    if (!hitHandled_) {
      const double dx = v.pos[0] - ox_;
      const double dz = v.pos[2] - oz_;
      // (where the vehicle is along the trolley's way, and how far its body reaches toward the trolley)
      const double vAlong = dx * tdx_ + dz * tdz_;
      const double carHalfW = v.spec.width.value_or(1.76) * 0.5;
      const double carHalfL = v.spec.length.value_or(4.6) * 0.5;
      const double carReach = trolleyFace_ == 2 ? carHalfL : carHalfW;
      const double carH = std::clamp(v.spec.cgHeight * 2.55, 1.35, 3.60);
      const double trolleyFrontX = sideTrolleyX_ + 1.48;  // leading honeycomb face
      const double targetFace = vAlong - carReach;
      if (trolleyFrontX >= targetFace - 0.04 && sideTrolleyVel_ > 1.5) {
        impacted = true;
        hitHandled_ = true;
        const double closing = sideTrolleyVel_;
        const double trolleyMass = 1400.0;
        const double vehMass = std::max(700.0, v.spec.mass);
        const double massRatio = trolleyMass / (vehMass + trolleyMass);
        const double dv = closing * massRatio;
        const double j = vehMass * dv * 1.15;
        const double wx = v.pos[0] - tdx_ * carReach;
        const double wz = v.pos[2] - tdz_ * carReach;
        if (trolleyFace_ == 2) {
          // (shunted from behind, at the height of the middle of the vehicle's mass: it is pushed on, not rolled)
          v.applyImpulse(wx, v.pos[1], wz, tdx_ * j, 0.0, tdz_ * j);
        } else {
          v.applyImpulse(wx, v.pos[1] + carH * 0.42, wz, tdx_ * j, 0.0, tdz_ * j);
          v.angVel[2] += (trolleyFace_ == 0 ? -1.0 : 1.0) * std::min(3.2, dv * 0.22);
        }
        sideTrolleyVel_ *= 0.22;
        if (honeycombBlock_) {
          honeycombBlock_->scale.x = std::clamp(1.0 - closing / 32.0, 0.35, 0.85);
        }
        if (trolleyFace_ == 2) {
          hits.push_back(LocalImpact{
              .lx = 0.0, .ly = 0.58, .lz = carHalfL - 0.12,
              .nx = 0.0, .ny = 0.0, .nz = -1.0,
              .speed = closing, .impulse = j, .pole = false, .roof = false,
              .geometry = ImpactGeometry::RearEnd, .contactWidth = 0.85,
          });
        } else {
          const double sideSign = trolleyFace_ == 0 ? -1.0 : 1.0;
          hits.push_back(LocalImpact{
              .lx = sideSign * carHalfW, .ly = std::min(1.05, carH * 0.46), .lz = 0.05,
              .nx = -sideSign, .ny = 0.0, .nz = 0.0,
              .speed = closing, .impulse = j, .pole = false, .roof = false,
              .geometry = ImpactGeometry::SideTBone, .contactWidth = 1.55,
          });
        }
      }
    }
    return hits;
  }

  // Project the player vehicle onto crash-test lane coordinates (swept-segment anti-tunneling for 200-300 km/h!)
  const double dx = v.pos[0] - ox_;
  const double dz = v.pos[2] - oz_;
  const double vDist = dx * fx_ + dz * fz_;
  const double vLat = dx * rx_ + dz * rz_;
  const double carHalfL = v.spec.length.value_or(4.6) * 0.5;
  const double carHalfW = v.spec.width.value_or(1.76) * 0.5;

  // Continuous post-impact hard non-penetration stop against fixed barriers/poles:
  // prevents the vehicle COM from ever sliding past the rigid pole or clipping into the concrete wall after impact!
  if (hitHandled_) {
    if (!obsRamp_ && !obsBarrels_ && !obsOncoming_ && !obsSideTBone_) {
      const bool stillOverlapping = std::abs(vLat - obsLat_) < (carHalfW + obsHalfW_);
      const double maxNoseDist = (obsDist_ - obsHalfL_) + impactStopPen_;
      const double pen = (vDist + carHalfL) - maxNoseDist;
      if (stillOverlapping && pen > 0.0) {
        v.pos[0] -= fx_ * pen;
        v.pos[2] -= fz_ * pen;
        const double vFwd = v.vel[0] * fx_ + v.vel[2] * fz_;
        if (vFwd > 0.0) {
          v.vel[0] -= fx_ * vFwd;
          v.vel[2] -= fz_ * vFwd;
        }
      }
    }
    return hits;
  }

  const double prevGapZ = hasPrevDist_ ? ((stepStartObsDist - obsHalfL_) - (prevVDist_ + carHalfL)) : 1e9;
  const double gapZ = (obsDist_ - obsHalfL_) - (vDist + carHalfL);
  const bool crossedPlane = (gapZ <= 0.05) || (hasPrevDist_ && prevGapZ > 0.0 && gapZ <= 0.05);
  double hitLat = vLat;
  if (hasPrevDist_ && prevGapZ > 0.0 && gapZ < 0.0) {
    const double alpha = std::clamp(prevGapZ / std::max(1e-6, prevGapZ - gapZ), 0.0, 1.0);
    hitLat = prevVLat_ + (vLat - prevVLat_) * alpha;
  }
  const bool latOverlap = std::abs(hitLat - obsLat_) < (carHalfW + obsHalfW_);

  prevVDist_ = vDist;
  prevVLat_ = vLat;
  prevObsDist_ = obsDist_;
  hasPrevDist_ = true;

  if (crossedPlane && latOverlap) {
    const double closing = std::max(0.0, (v.vel[0] * fx_ + v.vel[2] * fz_) + obsVel_);
    if (closing > 1.5) {
      impacted = true;
      hitHandled_ = true;
      // Prevent hyper-velocity (200-300 km/h) tunneling past rigid barriers during a single physics tick,
      // and calibrate post-impact rigid-body crush allowance so the pole/wall sits cleanly against the crumpled pocket!
      if (!obsRamp_ && !obsBarrels_ && !obsOncoming_) {
        const double normV = std::min(1.45, closing / 19.0);
        const double hyperT = (closing > 28.0) ? std::clamp((closing - 28.0) / 55.3, 0.0, 1.0) : 0.0;
        const double lenScale = std::clamp((carHalfL * 2.0) / 4.68, 0.72, 1.55);
        if (obsPole_) {
          // Match rigid-body nose embed to the JBeam pole pocket depth so the pole always hugs the bent V-bumper!
          const double estPoleDepth =
              (hyperT > 0.0) ? ((0.96 + 1.54 * std::pow(hyperT, 0.78)) * lenScale) : (0.64 * std::pow(normV, 1.15) * lenScale);
          impactStopPen_ = std::clamp(estPoleDepth * 0.82, 0.06, carHalfL * 0.66);
        } else {
          const double estWallDepth =
              (hyperT > 0.0) ? ((0.80 + 1.62 * std::pow(hyperT, 0.80)) * lenScale) : (0.50 * std::pow(normV, 1.20) * lenScale);
          impactStopPen_ = std::clamp(estWallDepth * 0.55, 0.04, carHalfL * 0.55);
        }
        const double maxNoseDist = (obsDist_ - obsHalfL_) + impactStopPen_;
        const double overPen = (vDist + carHalfL) - maxNoseDist;
        if (overPen > 0.0) {
          v.pos[0] -= fx_ * overPen;
          v.pos[2] -= fz_ * overPen;
        } else if (gapZ < -0.04) {
          const double pushBack = -gapZ - 0.02;
          v.pos[0] -= fx_ * pushBack;
          v.pos[2] -= fz_ * pushBack;
        }
      } else if (gapZ < -0.04 && !obsRamp_ && !obsBarrels_) {
        const double pushBack = -gapZ - 0.02;
        v.pos[0] -= fx_ * pushBack;
        v.pos[2] -= fz_ * pushBack;
      }
      const double localHitX = std::clamp(obsLat_ - hitLat, -carHalfW * 0.9, carHalfW * 0.9);
      const double localHitZ = -carHalfL + 0.12;

      if (obsRamp_) {
        // Launch one side upward for a realistic rollover and roof-crush test
        v.vel[1] += closing * 0.34;
        v.angVel[2] += (localHitX < 0 ? 4.8 : -4.8) * std::min(1.6, closing / 16.0);
        v.angVel[0] += 1.2;
        hits.push_back(LocalImpact{.lx = localHitX, .ly = 0.35, .lz = localHitZ, .nx = 0, .ny = 0.45, .nz = 0.89,
                                   .speed = closing * 0.45, .impulse = v.spec.mass * closing * 0.3});
      } else if (obsBarrels_) {
        // Dent and scatter 200-liter drums, instant splash burst, and glossy coolant/water puddles!
        const double slowFactor = 0.52;
        v.vel[0] *= slowFactor;
        v.vel[2] *= slowFactor;
        for (size_t i = 0; i < barrels_.size(); i++) {
          barrels_[i].hit = true;
          const double spread = (static_cast<double>(i % 3) - 1.0) * 4.8 + (i % 2 == 0 ? -0.8 : 0.8);
          barrels_[i].vel.set(spread, 3.8 + (i % 2) * 2.4, -closing * 0.82);
          barrels_[i].angVel.set(5.2 + (i % 3) * 1.8, (i % 2 == 0 ? 3.5 : -3.5), (i % 2 == 0 ? -4.2 : 4.2));
          if (barrels_[i].group) {
            // Visual denting of the barrel shell from bumper impact
            barrels_[i].group->scale.set(0.86, 1.04, 0.72);
            if (obstacleObj_) {
              Vector3 wp = barrels_[i].group->position.clone();
              wp.applyAxisAngle(Vector3(0, 1, 0), yaw_).add(obstacleObj_->position);
              wp.y = oy_;
              if (outSpillPts) outSpillPts->push_back(wp);
              if (oncomingDamage_) oncomingDamage_->addFluidSpill(wp, barrels_[i].fluidHex, 0.62, oy_);
            }
          }
        }
        hits.push_back(LocalImpact{.lx = localHitX, .ly = 0.55, .lz = localHitZ, .nx = 0, .ny = 0, .nz = 1.0,
                                   .speed = closing * 0.58, .impulse = v.spec.mass * closing * 0.48});
      } else {
        // Head-on / offset collision with rigid barrier, ODB honeycomb, or oncoming GLB traffic
        // Multi-vehicle momentum scaling (supports Polo III, Passat, Kastenwagen, Citaro Bus, Actros Truck!)
        const double vehMass = std::max(700.0, v.spec.mass);
        double massRatio = 1.0;
        if (config.obstacle == "oncomingCar") {
          massRatio = 1480.0 / (vehMass + 1480.0);
        } else if (config.obstacle == "oncomingTruck") {
          massRatio = 11800.0 / (vehMass + 11800.0);
        }
        const double dv = closing * massRatio;
        const double j = v.spec.mass * dv * 1.12;
        const double wx = v.pos[0] + fx_ * carHalfL + rx_ * localHitX;
        const double wz = v.pos[2] + fz_ * carHalfL + rz_ * localHitX;
        v.applyImpulse(wx, v.pos[1], wz, -fx_ * j, 0.0, -fz_ * j);
        // Clamp any residual forward velocity on rigid fixed barriers so a 300 km/h wreck never penetrates the wall
        if (!obsOncoming_) {
          const double vFwdAfter = v.vel[0] * fx_ + v.vel[2] * fz_;
          if (vFwdAfter > 0.0) {
            const double rebound = std::min(2.6, dv * 0.06);
            v.vel[0] -= fx_ * (vFwdAfter + rebound);
            v.vel[2] -= fz_ * (vFwdAfter + rebound);
          }
        }
        if (std::abs(localHitX) > 0.25) v.angVel[1] += (localHitX < 0 ? -1.0 : 1.0) * std::min(4.2, dv * 0.14);

        // Visual compression of the Euro NCAP 40% ODB deformable honeycomb block on impact
        if (honeycombBlock_) {
          const double crush = std::clamp(dv / 26.0, 0.22, 0.68);
          honeycombBlock_->scale.z = 1.0 - crush;
        }

        // Head-on impact with oncoming GLB vehicle: physically crumple BOTH vehicles!
        if (obsOncoming_ && oncomingDamage_ && obstacleObj_) {
          const bool isTruck = (config.obstacle == "oncomingTruck");
          const double obsMassRatio = isTruck ? 0.36 : 0.52;
          const double obsDv = closing * obsMassRatio;
          const double obsLocalX = std::clamp(-(vLat - obsLat_), -obsHalfW_ * 0.85, obsHalfW_ * 0.85);
          LocalImpact obsImp;
          obsImp.lx = obsLocalX;
          obsImp.ly = isTruck ? 0.92 : 0.56;
          obsImp.lz = -obsHalfL_ + 0.12;
          obsImp.nx = 0.0;
          obsImp.ny = 0.0;
          obsImp.nz = 1.0;
          obsImp.speed = obsDv;
          obsImp.impulse = (isTruck ? 7500.0 : 1450.0) * obsDv;
          obsImp.pole = false;
          obsImp.roof = false;
          obsImp.geometry = ImpactGeometry::VehicleHit;
          obsImp.contactWidth = std::min(carHalfW, obsHalfW_);

          oncomingHealth_.applyImpact(obsImp, oncomingTargetLWH_[0], oncomingTargetLWH_[1], oncomingTargetLWH_[2]);
          if (oncomingHealth_.radiatorHealth < 0.72) oncomingHealth_.coolantTemp = 114.0;

          const Vector3 obsPos = obstacleObj_->position;
          Quaternion obsQuat;
          obsQuat.setFromAxisAngle(Vector3(0, 1, 0), yaw_ + oncomingYawOffset_ + PI);
          const Vector3 obsVelVec(-fx_ * obsVel_, 0.0, -fz_ * obsVel_);
          oncomingDamage_->onImpact(obsImp, oncomingHealth_, obsPos, obsQuat, obsVelVec,
                                    oncomingPaint_ >= 0 ? oncomingPaint_ : 0xc83228);

          // Mild rebound and yaw spin of the oncoming vehicle on impact
          obsVel_ = isTruck ? (obsVel_ * 0.42) : (-dv * 0.22);
          if (std::abs(obsLocalX) > 0.20) {
            oncomingYawRate_ = (obsLocalX < 0 ? 1.0 : -1.0) * std::min(2.6, obsDv * 0.12);
          }
        } else {
          obsVel_ *= 0.18;
        }

        ImpactGeometry impGeom = ImpactGeometry::FlatWall;
        double impWidth = carHalfW;
        if (obsPole_) {
          impGeom = ImpactGeometry::RigidPole;
          impWidth = 0.145;
        } else if (config.obstacle == "offsetBarrier") {
          impGeom = ImpactGeometry::OffsetBarrier;
          impWidth = obsHalfW_;
        } else if (obsOncoming_) {
          impGeom = ImpactGeometry::VehicleHit;
          impWidth = std::min(carHalfW, obsHalfW_);
        }

        hits.push_back(LocalImpact{
            .lx = localHitX, .ly = 0.58, .lz = localHitZ,
            .nx = 0.0, .ny = 0.0, .nz = 1.0,
            .speed = dv, .impulse = j, .pole = obsPole_, .roof = false,
            .geometry = impGeom, .contactWidth = impWidth,
        });
      }
    }
  }
  return hits;
}

double CrashTestSession::cycleSlowMo() {
  if (config.timeScale > 0.6) config.timeScale = 0.25;
  else if (config.timeScale > 0.15) config.timeScale = 0.10;
  else config.timeScale = 1.0;
  return config.timeScale;
}

void CrashTestSession::stop() {
  if (oncomingDamage_) oncomingDamage_->attachToGroup(nullptr, nullptr);
  if (oncomingRig_) oncomingRig_->clear();
  oncomingHealth_.repairAll();
  active = false;
  launched = false;
  impacted = false;
  hitHandled_ = false;
  obsOncoming_ = false;
  obsSideTBone_ = false;
  config.timeScale = 1.0;
  root->clear();
  barrels_.clear();
  honeycombBlock_.reset();
  oncomingVisualRoot_.reset();
  oncomingFallback_.reset();
  oncomingFallbackWheels_.clear();
  obstacleObj_.reset();
}

std::string CrashTestSession::telemetryLine(const VehicleHealth& health) const {
  char buf[220];
  const int dmgPct = static_cast<int>(std::round(health.totalDamage * 100.0));
  std::snprintf(buf, sizeof buf, "CRASH-TEST · %.0f km/h · Peak %.1f G · Crush %.0f cm · Dmg %d%% · %.2fx (F8 slow-mo, T repair)",
                health.lastImpactKmh > 1.0 ? health.lastImpactKmh : config.vehicleSpeedKmh,
                health.peakG, health.maxCrushCm, dmgPct, config.timeScale);
  return buf;
}

}  // namespace fs
