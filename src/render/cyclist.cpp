// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/cyclist.ts @ v1.7.7
#include "render/cyclist.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <vector>

#include "engine/geometries.h"

namespace fs {

namespace {
constexpr double CYC_PI = 3.14159265358979323846;
constexpr double WHEEL_R = 0.34;
constexpr double AXLE = 0.53;
/** the bottom bracket, the hips and the lengths of the legs (m) */
constexpr double BB_Y = 0.3;
constexpr double BB_Z = 0.06;
constexpr double HIP_Y = 0.94;
constexpr double HIP_Z = 0.24;
constexpr double THIGH = 0.45;
constexpr double SHIN = 0.47;
constexpr double CRANK = 0.17;

GeometryPtr tint(const GeometryPtr& geo, uint32_t hex) {
  const Color c(hex);
  const size_t n = geo->getAttribute("position")->count();
  std::vector<float> col(n * 3);
  for (size_t i = 0; i < n; i++) {
    col[i * 3] = static_cast<float>(c.r);
    col[i * 3 + 1] = static_cast<float>(c.g);
    col[i * 3 + 2] = static_cast<float>(c.b);
  }
  geo->setAttribute("color", attr(std::move(col), 3));
  return geo;
}

using P3 = std::array<double, 3>;

/** A round bar from one point to another. */
GeometryPtr tube(const P3& a, const P3& b, double r, uint32_t hex) {
  Vector3 d(b[0] - a[0], b[1] - a[1], b[2] - a[2]);
  const double len = d.length();
  GeometryPtr g = cylinderGeometry(r, r, len, 6);
  g->applyQuaternion(Quaternion().setFromUnitVectors(Vector3(0, 1, 0), d.normalize()));
  g->translate((a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2);
  return tint(g, hex);
}

GeometryPtr box(double w, double h, double l, double x, double y, double z, uint32_t hex, double rx = 0) {
  GeometryPtr g = boxGeometry(w, h, l);
  if (rx != 0) g->rotateX(rx);
  g->translate(x, y, z);
  return tint(g, hex);
}

struct Shared {
  GeometryPtr frame;
  GeometryPtr wheel;
  GeometryPtr cranks;
  GeometryPtr torso;
  GeometryPtr head;
  GeometryPtr thigh;
  GeometryPtr shin;
  MaterialPtr painted;
  MaterialPtr cloth;
  MaterialPtr lamps;
  GeometryPtr lampGeo;
  std::map<int, MaterialPtr> shirts;
};

Shared* build() {
  const uint32_t FRAME = 0x3a4046;
  const uint32_t DARK = 0x16181b;
  const P3 head = {0, 0.86, -0.4};
  const P3 seat = {0, 0.82, 0.22};
  const P3 bb = {0, BB_Y, BB_Z};
  const P3 rear = {0, WHEEL_R, AXLE};
  const P3 front = {0, WHEEL_R, -AXLE};
  const GeometryPtr frame = mergeGeometries({
      tube(seat, head, 0.02, FRAME),
      tube(head, bb, 0.022, FRAME),
      tube(bb, {0, 0.9, 0.25}, 0.02, FRAME),
      tube(bb, rear, 0.014, FRAME),
      tube(seat, rear, 0.012, FRAME),
      tube({0, 0.98, -0.37}, front, 0.016, FRAME),
      // handlebar, saddle, mudguard stay, luggage rack
      tube({-0.26, 1.0, -0.36}, {0.26, 1.0, -0.36}, 0.014, DARK),
      box(0.15, 0.05, 0.26, 0, 0.92, 0.27, DARK),
      box(0.14, 0.02, 0.36, 0, 0.72, 0.55, DARK),
      tube({0, 0.72, 0.7}, rear, 0.008, DARK),
  });
  // a wheel: the tyre, and spokes that show that it turns (the axle along x, the wheel around the origin)
  GeometryPtr torus = torusGeometry(WHEEL_R - 0.025, 0.025, 6, 18);
  torus->rotateY(CYC_PI / 2);
  const GeometryPtr tyre = tint(torus, DARK);
  std::vector<GeometryPtr> wheelParts = {tyre};
  for (int i = 0; i < 4; i++) wheelParts.push_back(box(0.008, (WHEEL_R - 0.03) * 2, 0.008, 0, 0, 0, 0x9aa0a6, (i * CYC_PI) / 4));
  const GeometryPtr wheel = mergeGeometries(wheelParts);
  // the cranks with their pedals, around the bottom bracket
  const GeometryPtr cranks = mergeGeometries({
      tube({-0.09, 0, 0}, {-0.09, -CRANK, 0}, 0.012, DARK),
      tube({0.09, 0, 0}, {0.09, CRANK, 0}, 0.012, DARK),
      box(0.1, 0.02, 0.08, -0.15, -CRANK, 0, DARK),
      box(0.1, 0.02, 0.08, 0.15, CRANK, 0, DARK),
      tube({-0.1, 0, 0}, {0.1, 0, 0}, 0.014, DARK),
  });
  // the rider's upper body leans forward on to the handlebar (white: takes the colour of the shirt)
  const double lean = 0.5;
  const GeometryPtr torso = mergeGeometries({
      box(0.38, 0.56, 0.22, 0, HIP_Y + std::cos(lean) * 0.27, HIP_Z - std::sin(lean) * 0.27, 0xffffff, -lean),
      tube({-0.21, 1.4, 0.02}, {-0.25, 1.02, -0.34}, 0.045, 0xffffff),
      tube({0.21, 1.4, 0.02}, {0.25, 1.02, -0.34}, 0.045, 0xffffff),
  });
  GeometryPtr skullGeo = sphereGeometry(0.115, 10, 8);
  skullGeo->translate(0, 1.58, -0.08);
  const GeometryPtr skull = tint(skullGeo, 0xd9a989);
  GeometryPtr helmetGeo = sphereGeometry(0.135, 10, 6, 0, CYC_PI * 2, 0, CYC_PI * 0.5);
  helmetGeo->translate(0, 1.6, -0.075);
  const GeometryPtr helmet = tint(helmetGeo, 0xe8e8e8);
  const GeometryPtr headGeo = mergeGeometries({skull, helmet, box(0.07, 0.07, 0.09, -0.25, 1.01, -0.36, 0xd9a989), box(0.07, 0.07, 0.09, 0.25, 1.01, -0.36, 0xd9a989)});
  GeometryPtr thigh = boxGeometry(0.14, THIGH, 0.15);
  thigh->translate(0, -THIGH / 2, 0);
  GeometryPtr shin = boxGeometry(0.11, SHIN, 0.12);
  shin->translate(0, -SHIN / 2, 0);
  // a white lamp at the front and a red one at the back
  const GeometryPtr lampGeo = mergeGeometries({box(0.05, 0.05, 0.03, 0, 0.9, -0.44, 0xfff6d8), box(0.05, 0.04, 0.02, 0, 0.7, 0.74, 0xff2a1a)});
  return new Shared{
      .frame = frame,
      .wheel = wheel,
      .cranks = cranks,
      .torso = torso,
      .head = headGeo,
      .thigh = thigh,
      .shin = shin,
      .painted = lambert({.vertexColors = true}),
      .cloth = lambert({.color = Color(0x2a2d33)}),
      .lamps = basic({.vertexColors = true}),
      .lampGeo = lampGeo,
      .shirts = {},
  };
}

Shared& shared() {
  static Shared* s = build();
  return *s;
}

class CyclistShapes final : public CyclistModel {
 public:
  explicit CyclistShapes(int colour) {
    Shared& s = shared();
    body->add(make<Mesh>(s.frame, s.painted), make<Mesh>(s.lampGeo, s.lamps), make<Mesh>(s.head, s.painted));
    for (const double z : {-AXLE, AXLE}) {
      auto w = make<Mesh>(s.wheel, s.painted);
      w->position.set(0, WHEEL_R, z);
      wheels.push_back(w);
      body->add(w);
    }
    cranks = make<Mesh>(s.cranks, s.painted);
    cranks->position.set(0, BB_Y, BB_Z);
    shirt = make<Mesh>(s.torso, s.cloth);
    body->add(cranks, shirt);
    for (const double side : {-1.0, 1.0}) {
      auto thigh = make<Mesh>(s.thigh, s.cloth);
      thigh->position.set(side * 0.12, HIP_Y, HIP_Z);
      auto shin = make<Mesh>(s.shin, s.cloth);
      thighs.push_back(thigh);
      shins.push_back(shin);
      body->add(thigh, shin);
    }
    group->add(body);
    setColour(colour);
  }

  void setColour(int colour) override {
    Shared& s = shared();
    MaterialPtr& m = s.shirts[colour];
    if (!m) m = lambert({.color = Color(static_cast<uint32_t>(colour)), .vertexColors = true});
    shirt->material = m;
  }

  /**
   * `phase`: how far the pedals have turned (rad), `roll`: how far the wheels
   * (rad), `down`: lies on the ground.
   */
  void pose(double phase, double roll, bool down) override {
    body->rotation.z = down ? -1.42 : 0;
    body->position.y = down ? 0.12 : 0;
    for (const auto& w : wheels) w->rotation.x = -roll;
    cranks->rotation.x = -phase;
    for (size_t i = 0; i < 2; i++) {
      // the foot on its pedal (the left one half a turn behind the right one)
      const double a = phase + (i == 0 ? CYC_PI : 0);
      const double fy = BB_Y + std::cos(a) * CRANK + 0.06;
      const double fz = BB_Z - std::sin(a) * CRANK;
      double dy = fy - HIP_Y;
      double dz = fz - HIP_Z;
      const double d = std::min(std::hypot(dy, dz), THIGH + SHIN - 0.004);
      double l = std::hypot(dy, dz);
      if (l == 0) l = 1;
      dy /= l;
      dz /= l;
      // the knee: where the two parts of the leg meet, on the forward side
      const double k = std::acos(std::max(-1.0, std::min(1.0, (THIGH * THIGH + d * d - SHIN * SHIN) / (2 * THIGH * d))));
      const double ky = dy * std::cos(k) - dz * std::sin(k);
      const double kz = dy * std::sin(k) + dz * std::cos(k);
      Mesh& thigh = *thighs[i];
      thigh.rotation.x = std::atan2(-kz, -ky);
      Mesh& shin = *shins[i];
      const double knY = HIP_Y + ky * THIGH;
      const double knZ = HIP_Z + kz * THIGH;
      shin.position.set(thigh.position.x, knY, knZ);
      shin.rotation.x = std::atan2(-(fz - knZ), -(fy - knY));
    }
  }

 private:
  /** everything that falls over together */
  const std::shared_ptr<Group> body = make<Group>();
  std::vector<std::shared_ptr<Mesh>> wheels;
  std::shared_ptr<Mesh> cranks;
  std::shared_ptr<Mesh> shirt;
  std::vector<std::shared_ptr<Mesh>> thighs;
  std::vector<std::shared_ptr<Mesh>> shins;
};
}  // namespace

std::unique_ptr<CyclistModel> makeCyclistModel(int colour) { return std::make_unique<CyclistShapes>(colour); }

namespace {

/** Detailed 28" spoked bicycle wheel centered at origin, axle along +X. */
GeometryPtr buildPlayerWheel(bool electricHub) {
  const uint32_t TYRE = 0x16181c;
  const uint32_t RIM = 0xbfc6ce;
  const uint32_t SPOKE = 0x9aa2aa;
  const uint32_t HUB = electricHub ? 0x262d36 : 0x555c66;

  GeometryPtr tyre = torusGeometry(WHEEL_R - 0.024, 0.024, 8, 24);
  tyre->rotateY(CYC_PI / 2);
  tint(tyre, TYRE);

  GeometryPtr rim = torusGeometry(WHEEL_R - 0.044, 0.010, 6, 24);
  rim->rotateY(CYC_PI / 2);
  tint(rim, RIM);

  GeometryPtr hub = cylinderGeometry(electricHub ? 0.072 : 0.024, electricHub ? 0.072 : 0.024, 0.075, 12);
  hub->rotateZ(CYC_PI / 2);
  tint(hub, HUB);

  GeometryPtr disc = cylinderGeometry(0.085, 0.085, 0.004, 14);
  disc->rotateZ(CYC_PI / 2);
  disc->translate(-0.026, 0, 0);
  tint(disc, 0xc8cfd6);

  std::vector<GeometryPtr> parts = {tyre, rim, hub, disc};
  for (int i = 0; i < 6; ++i) {
    parts.push_back(box(0.006, (WHEEL_R - 0.048) * 2.0, 0.006, 0, 0, 0, SPOKE, (i * CYC_PI) / 6.0));
  }
  return mergeGeometries(parts);
}

}  // namespace

PlayerBicycle::PlayerBicycle(bool electricIn) : VehicleModel(Vector3(0, 1.56, -0.10)), electric(electricIn) {
  const uint32_t FRAME = electric ? 0x118a6b : 0x1e6ab8;
  const uint32_t ACCENT = electric ? 0x22d3ee : 0xf2f5f8;
  const uint32_t DARK = 0x181c22;
  const uint32_t METAL = 0x9aa3ad;
  const uint32_t JACKET = electric ? 0x0f766e : 0x2266b8;
  const uint32_t PANTS = 0x232730;
  const uint32_t SKIN = 0xd9a989;
  const uint32_t HELMET = electric ? 0x0ea5e9 : 0xe8edf2;

  const P3 headTop = {0, 0.90, -0.39};
  const P3 headBot = {0, 0.76, -0.425};
  const P3 seatTop = {0, 0.84, 0.22};
  const P3 bb = {0, BB_Y, BB_Z};
  const P3 rearAxle = {0, WHEEL_R, AXLE};
  const P3 frontAxle = {0, WHEEL_R, -AXLE};

  // Head-tube rake angle (pivot at headTop)
  rake_ = std::atan2(std::fabs(frontAxle[2] - headTop[2]), headTop[1] - frontAxle[1]);
  steerAxis_ = Vector3(0, std::cos(rake_), std::sin(rake_)).normalize();

  MaterialPtr paintedMat = lambert({.vertexColors = true});
  MaterialPtr jacketMat = lambert({.color = Color(JACKET)});
  MaterialPtr pantsMat = lambert({.color = Color(PANTS)});
  MaterialPtr shoeMat = lambert({.color = Color(0x1e2228)});
  headLampMat_ = basic({.color = Color(0xfff9e2)});
  tailMat_ = basic({.color = Color(0xc81e1e)});

  // Rear diamond frame, saddle, rear mudguard, luggage rack, chainring, plus e-bike down-tube battery
  std::vector<GeometryPtr> frameParts = {
      tube(seatTop, headTop, electric ? 0.022 : 0.019, FRAME),
      tube(headBot, bb, electric ? 0.028 : 0.022, FRAME),
      tube(headBot, headTop, 0.024, FRAME),
      tube(bb, {0, 0.93, 0.255}, 0.020, FRAME),
      tube(bb, {-0.045, WHEEL_R, AXLE}, 0.013, FRAME),
      tube(bb, {0.045, WHEEL_R, AXLE}, 0.013, FRAME),
      tube(seatTop, {-0.045, WHEEL_R, AXLE}, 0.012, FRAME),
      tube(seatTop, {0.045, WHEEL_R, AXLE}, 0.012, FRAME),
      // Seatpost clamp & saddle
      tube({0, 0.84, 0.22}, {0, 0.94, 0.255}, 0.015, METAL),
      box(0.15, 0.045, 0.26, 0, 0.955, 0.265, DARK),
      // Rear luggage rack & mudguard
      box(0.14, 0.02, 0.38, 0, 0.74, 0.56, DARK),
      tube({-0.06, 0.74, 0.70}, {-0.05, WHEEL_R, AXLE}, 0.008, DARK),
      tube({0.06, 0.74, 0.70}, {0.05, WHEEL_R, AXLE}, 0.008, DARK),
      tube({-0.06, 0.74, 0.40}, seatTop, 0.008, DARK),
      tube({0.06, 0.74, 0.40}, seatTop, 0.008, DARK),
      // Chainring & chain guard
      box(0.02, 0.14, 0.14, 0.055, BB_Y, BB_Z, DARK),
      box(0.018, 0.045, 0.44, 0.055, BB_Y + 0.02, (BB_Z + AXLE) * 0.5, DARK),
  };
  if (electric) {
    // Sleek integrated e-bike down-tube battery pack + cyan charge indicator strip
    const P3 batA = {0, 0.73, -0.34};
    const P3 batB = {0, 0.41, -0.05};
    frameParts.push_back(tube(batA, batB, 0.046, 0x151a22));
    frameParts.push_back(tube({0, 0.67, -0.285}, {0, 0.55, -0.175}, 0.012, ACCENT));
  }
  auto frameMesh = make<Mesh>(mergeGeometries(frameParts), paintedMat);
  frameMesh->castShadow = true;
  body_->add(frameMesh);

  // Rear red tail/brake lamp
  auto tailLamp = make<Mesh>(boxGeometry(0.055, 0.042, 0.026), tailMat_);
  tailLamp->position.set(0, 0.74, 0.76);
  body_->add(tailLamp);

  // Rear spoked wheel
  GeometryPtr rearWheelGeo = buildPlayerWheel(electric);
  auto rearWheelMesh = make<Mesh>(rearWheelGeo, paintedMat);
  rearWheelMesh->castShadow = true;
  rearWheel_->position.set(0, WHEEL_R, AXLE);
  rearWheel_->add(rearWheelMesh);
  body_->add(rearWheel_);

  // Steerable front assembly pivoted at headTop (0, 0.90, -0.39)
  front_->position.set(headTop[0], headTop[1], headTop[2]);
  const double fy = frontAxle[1] - headTop[1];
  const double fz = frontAxle[2] - headTop[2];
  std::vector<GeometryPtr> forkParts = {
      // Fork crown & twin fork legs
      tube({0, -0.04, -0.01}, {-0.052, fy, fz}, 0.014, FRAME),
      tube({0, -0.04, -0.01}, {0.052, fy, fz}, 0.014, FRAME),
      // Stem & flat/trekking handlebar
      tube({0, 0.0, 0.0}, {0, 0.13, 0.03}, 0.016, DARK),
      tube({-0.29, 0.145, 0.045}, {0.29, 0.145, 0.045}, 0.014, DARK),
      // Rubber grips & brake levers
      tube({-0.29, 0.145, 0.045}, {-0.18, 0.145, 0.045}, 0.019, 0x101317),
      tube({0.18, 0.145, 0.045}, {0.29, 0.145, 0.045}, 0.019, 0x101317),
      box(0.08, 0.014, 0.035, -0.20, 0.135, 0.012, METAL),
      box(0.08, 0.014, 0.035, 0.20, 0.135, 0.012, METAL),
      // Headlight housing
      box(0.06, 0.055, 0.075, 0, -0.02, -0.055, DARK),
  };
  if (electric) {
    // E-bike handlebar computer display with cyan glow accent
    forkParts.push_back(box(0.075, 0.025, 0.055, 0, 0.17, 0.025, 0x10151e, -0.45));
    forkParts.push_back(box(0.058, 0.008, 0.038, 0, 0.182, 0.022, ACCENT, -0.45));
  }
  auto forkMesh = make<Mesh>(mergeGeometries(forkParts), paintedMat);
  forkMesh->castShadow = true;
  front_->add(forkMesh);

  auto frontLamp = make<Mesh>(boxGeometry(0.048, 0.042, 0.016), headLampMat_);
  frontLamp->position.set(0, -0.02, -0.095);
  front_->add(frontLamp);

  GeometryPtr frontWheelGeo = buildPlayerWheel(false);
  auto frontWheelMesh = make<Mesh>(frontWheelGeo, paintedMat);
  frontWheelMesh->castShadow = true;
  frontWheel_->position.set(0, fy, fz);
  frontWheel_->add(frontWheelMesh);
  front_->add(frontWheel_);
  body_->add(front_);

  // Crankset + pedals at bottom bracket
  const GeometryPtr crankGeo = mergeGeometries({
      tube({-0.095, 0, 0}, {-0.095, -CRANK, 0}, 0.012, METAL),
      tube({0.095, 0, 0}, {0.095, CRANK, 0}, 0.012, METAL),
      box(0.10, 0.022, 0.085, -0.15, -CRANK, 0, DARK),
      box(0.10, 0.022, 0.085, 0.15, CRANK, 0, DARK),
      tube({-0.105, 0, 0}, {0.105, 0, 0}, 0.015, DARK),
  });
  cranks_->position.set(0, BB_Y, BB_Z);
  cranks_->add(make<Mesh>(crankGeo, paintedMat));
  body_->add(cranks_);

  // Rider upper body (cycling jacket + backpack)
  const double torsoLean = 0.46;
  const GeometryPtr torsoGeo = mergeGeometries({
      box(0.36, 0.54, 0.21, 0, HIP_Y + std::cos(torsoLean) * 0.26, HIP_Z - std::sin(torsoLean) * 0.26, 0xffffff, -torsoLean),
      // Cycling backpack for realistic silhouette
      box(0.26, 0.36, 0.11, 0, HIP_Y + 0.30, HIP_Z + 0.04, 0x262c36, -torsoLean),
  });
  auto torsoMesh = make<Mesh>(torsoGeo, jacketMat);
  torsoMesh->castShadow = true;
  riderGroup_->add(torsoMesh);

  // Head + cycling helmet (hidden in first-person cockpit POV via setCabinOpacity)
  GeometryPtr skullGeo = sphereGeometry(0.112, 10, 8);
  skullGeo->translate(0, 1.56, -0.07);
  tint(skullGeo, SKIN);
  GeometryPtr helmetGeo = sphereGeometry(0.135, 12, 8, 0, CYC_PI * 2, 0, CYC_PI * 0.54);
  helmetGeo->translate(0, 1.585, -0.065);
  tint(helmetGeo, HELMET);
  GeometryPtr visorGeo = box(0.14, 0.025, 0.08, 0, 1.60, -0.19, DARK, 0.18);
  auto headMesh = make<Mesh>(mergeGeometries({skullGeo, helmetGeo, visorGeo}), paintedMat);
  headMesh->castShadow = true;
  headGroup_->add(headMesh);
  riderGroup_->add(headGroup_);

  // Dynamic arms (oriented from shoulders to live steered handlebar grips every frame)
  GeometryPtr armGeo = cylinderGeometry(0.042, 0.036, 1.0, 8);
  armGeo->translate(0, 0.5, 0);
  // Legs + shoes
  GeometryPtr thighGeo = boxGeometry(0.135, THIGH, 0.145);
  thighGeo->translate(0, -THIGH / 2, 0);
  GeometryPtr shinGeo = boxGeometry(0.105, SHIN, 0.115);
  shinGeo->translate(0, -SHIN / 2, 0);
  GeometryPtr shoeGeo = boxGeometry(0.10, 0.07, 0.22);
  shoeGeo->translate(0, -0.03, -0.04);

  for (int i = 0; i < 2; ++i) {
    const double side = i == 0 ? -1.0 : 1.0;
    arms_[i] = make<Mesh>(armGeo, jacketMat);
    arms_[i]->castShadow = true;
    riderGroup_->add(arms_[i]);

    thighs_[i] = make<Mesh>(thighGeo, pantsMat);
    thighs_[i]->position.set(side * 0.125, HIP_Y, HIP_Z);
    thighs_[i]->castShadow = true;
    shins_[i] = make<Mesh>(shinGeo, pantsMat);
    shins_[i]->castShadow = true;
    shoes_[i] = make<Mesh>(shoeGeo, shoeMat);
    riderGroup_->add(thighs_[i], shins_[i], shoes_[i]);
  }

  body_->add(riderGroup_);
  root->add(body_);

  CarVisualState init;
  init.speedKmh = 0;
  update(init, 0, 0);
}

void PlayerBicycle::setCabinOpacity(double opacity) {
  cabinOpacity_ = opacity;
  headGroup_->visible = riderOn_ && cabinOpacity_ >= 0.5;
}

void PlayerBicycle::setLean(double angle) { lean_ = angle; }

void PlayerBicycle::setRider(bool on) {
  riderOn_ = on;
  riderGroup_->visible = on;
  headGroup_->visible = on && cabinOpacity_ >= 0.5;
}

double PlayerBicycle::leaning() const { return leanDrawn_ + (riderOn_ ? -0.06 * still_ : 0.0); }

void PlayerBicycle::update(const CarVisualState& s, double dt, double) {
  const double h = std::isfinite(dt) && dt > 0 ? std::min(dt, 0.1) : 0.0;
  leanDrawn_ += (lean_ - leanDrawn_) * std::min(1.0, h * 6.0);

  const double speedMs = s.speedKmh / 3.6;
  const double targetStill = (speedMs < 0.7 && !s.reversing) ? 1.0 : 0.0;
  still_ += (targetStill - still_) * std::min(1.0, h * 5.0);

  // Smooth banking into turns + subtle tilt onto left foot when stopped
  const double roll = -(leanDrawn_ + (riderOn_ ? -0.06 * still_ : 0.0));
  body_->rotation.z = roll;

  // Front fork + handlebar steering
  double steer = 0.0;
  if (s.wheelSteer.size() >= 2) steer = 0.5 * (s.wheelSteer[0] + s.wheelSteer[1]);
  else if (!s.wheelSteer.empty()) steer = s.wheelSteer[0];
  const double bar = std::clamp(steer / std::max(0.5, std::cos(rake_)), -0.78, 0.78);
  front_->quaternion.setFromAxisAngle(steerAxis_, -bar);
  front_->updateMatrix();

  // Rolling wheels
  if (s.wheelSpin.size() >= 4) {
    frontWheel_->rotation.x = -0.5 * (s.wheelSpin[0] + s.wheelSpin[1]);
    rearWheel_->rotation.x = -0.5 * (s.wheelSpin[2] + s.wheelSpin[3]);
  } else {
    wheelRoll_ += (s.reversing ? -speedMs : speedMs) * h / WHEEL_R;
    frontWheel_->rotation.x = -wheelRoll_;
    rearWheel_->rotation.x = -wheelRoll_;
  }

  // Pedaling crank rotation (pedals turn while accelerating/cruising forward, coast when braking or stopped)
  if (speedMs > 0.5 && !s.reversing && !s.braking) {
    pedalPhase_ += std::clamp(speedMs * 1.15, 2.2, 8.5) * h;
  }
  cranks_->rotation.x = -pedalPhase_;

  // Update rider arms so hands stay glued to the steered handlebar grips
  for (int i = 0; i < 2; ++i) {
    const double side = i == 0 ? -1.0 : 1.0;
    const Vector3 sh(side * 0.20, 1.38, 0.04);
    Vector3 grip(side * 0.24, 0.145, 0.045);
    grip.applyMatrix4(front_->matrix);
    Vector3 d = grip.clone().sub(sh);
    const double len = std::max(0.15, d.length());
    arms_[i]->position.copy(sh);
    arms_[i]->scale.set(1, len, 1);
    arms_[i]->quaternion.setFromUnitVectors(Vector3(0, 1, 0), d.normalize());
  }

  // Update rider legs: 2-bone IK onto rotating pedals, left foot stepping smoothly onto the road when stopped
  for (int i = 0; i < 2; ++i) {
    const double side = i == 0 ? -1.0 : 1.0;
    const double a = pedalPhase_ + (i == 0 ? CYC_PI : 0.0);
    double fx = side * 0.135;
    double fy = BB_Y + std::cos(a) * CRANK + 0.06;
    double fz = BB_Z - std::sin(a) * CRANK;
    if (i == 0 && still_ > 1e-3) {
      // Left foot plants cleanly on the road when stationary
      const double e = still_ * still_ * (3.0 - 2.0 * still_);
      fx = fx + (-0.28 - fx) * e;
      fy = fy + (0.07 - fy) * e;
      fz = fz + (0.12 - fz) * e;
    }
    const double hipY = HIP_Y;
    const double hipZ = HIP_Z;
    double dy = fy - hipY;
    double dz = fz - hipZ;
    const double rawLen = std::hypot(dy, dz);
    const double d = std::min(rawLen, THIGH + SHIN - 0.005);
    const double invL = rawLen > 1e-6 ? 1.0 / rawLen : 1.0;
    dy *= invL;
    dz *= invL;
    const double cosK = std::clamp((THIGH * THIGH + d * d - SHIN * SHIN) / (2.0 * THIGH * d), -1.0, 1.0);
    const double k = std::acos(cosK);
    const double ky = dy * std::cos(k) - dz * std::sin(k);
    const double kz = dy * std::sin(k) + dz * std::cos(k);
    const double knY = hipY + ky * THIGH;
    const double knZ = hipZ + kz * THIGH;
    thighs_[i]->position.set(fx * 0.85, hipY, hipZ);
    thighs_[i]->rotation.x = std::atan2(-kz, -ky);
    shins_[i]->position.set(fx * 0.92, knY, knZ);
    shins_[i]->rotation.x = std::atan2(-(fz - knZ), -(fy - knY));
    shoes_[i]->position.set(fx, fy, fz);
  }

  // Headlight + brake tail lamp illumination
  if (tailMat_) tailMat_->color.setHex(s.braking || s.brake > 0.1 ? 0xff2211 : (s.lowBeam ? 0xd92018 : 0x7a1212));
  if (headLampMat_) headLampMat_->color.setHex((s.lowBeam || s.highBeam) ? 0xffffff : 0xdfd8bc);
}

}  // namespace fs
