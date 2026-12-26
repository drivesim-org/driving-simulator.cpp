// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/fleet.ts @ v1.7.7
#include "render/fleet.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_map>

#include "engine/geometries.h"
#include "render/cabincrew.h"
#include "render/car.h"
#include "render/expvehicle.h"
#include "render/truck.h"
#include "physics/trailer.h"
#include "sim/vehicle/fleet.h"

namespace fs {

namespace {

const MaterialPtr& OFF() {
  static const MaterialPtr* m = new MaterialPtr(lambert({.color = Color(0x3a2d2a)}));
  return *m;
}

/** A mirror on an arm, turned to show the driver the side of the vehicle behind. */
std::unique_ptr<Mirror> sideMirror(Group& root, const Vector3& eye, const Vector3& centre, int side, std::array<double, 2> size, double convex, std::array<int, 2> resolution) {
  Vector3 toEye = eye.clone().sub(centre).normalize();
  const Vector3 back = Vector3(side * 0.06, -0.05, 1).normalize();
  auto mirror = std::make_unique<Mirror>(MirrorSpec{.name = side < 0 ? "left" : "right", .centre = centre, .width = size[0], .height = size[1], .normal = toEye.add(back).normalize(), .convex = convex, .resolution = resolution});
  root.add(mirror->mesh, mirror->makeHousing(0.05, DARK(), 0.02));
  return mirror;
}

/** A steering wheel on its column: `tilt` from upright (rad), centre of the wheel at `at`. */
std::shared_ptr<Group> steeringWheel(Group& group, const Vector3& at, double tilt, double radius, const MaterialPtr& material) {
  auto wheelGroup = make<Group>();
  auto rim = make<Mesh>(torusGeometry(radius, 0.02, 8, 28), material);
  auto spoke = make<Mesh>(boxGeometry(radius * 1.9, 0.035, 0.02), material);
  auto spoke2 = make<Mesh>(boxGeometry(0.035, radius, 0.02), material);
  spoke2->position.y = -radius / 2;
  wheelGroup->add(rim, spoke, spoke2);
  auto column = make<Group>();
  column->position.copy(at);
  column->rotation.x = -tilt;
  column->add(wheelGroup);
  group.add(column);
  return wheelGroup;
}

/** The instruments, as a lit plate facing the driver. */
void dial(Group& group, const TexturePtr& panelTex, const Vector3& at, double w, double tilt) {
  auto m = make<Mesh>(planeGeometry(w, w * 0.3), basic({.map = panelTex, .toneMapped = false}));
  m->name = "dial";
  m->position.copy(at);
  // (a plane faces +z: the driver sits behind it, towards +z)
  m->rotation.x = -tilt;
  group.add(m);
}

// ------------------------------------------------------------------------------------ the bus
const MaterialPtr& BUS_PAINT() {
  static const MaterialPtr* m = new MaterialPtr(lambert({.color = Color(0xf0eee4)}));
  return *m;
}
const MaterialPtr& BUS_STRIPE() {
  static const MaterialPtr* m = new MaterialPtr(lambert({.color = Color(0x1f5fa8)}));
  return *m;
}

/** How much of the display's picture (from the top) the band with the number and the destination takes; below it, the number alone. */
const double BAND = 84.0 / 128;

/** A plate showing part of a picture: u0 … u1 across, v0 … v1 up. */
GeometryPtr platePart(double w, double h, double u0, double u1, double v0, double v1) {
  GeometryPtr g = planeGeometry(w, h);
  const AttrPtr uv = g->getAttribute("uv");
  for (size_t i = 0; i < uv->count(); i++) uv->setXY(i, u0 + uv->getX(i) * (u1 - u0), v0 + uv->getY(i) * (v1 - v0));
  return g;
}

// -------------------------------------------------------------------------------- the tractor
const MaterialPtr& TRACTOR_PAINT() {
  static const MaterialPtr* m = new MaterialPtr(lambert({.color = Color(0xc8442a)}));
  return *m;
}
const MaterialPtr& TRACTOR_RIM() {
  static const MaterialPtr* m = new MaterialPtr(lambert({.color = Color(0xd8d8d0)}));
  return *m;
}

// ------------------------------------------------------------------------- the car's trailer
const MaterialPtr& TRAILER_PAINT() {
  static const MaterialPtr* m = new MaterialPtr(lambert({.color = Color(0x8a9096)}));
  return *m;
}
const MaterialPtr& TARP() {
  static const MaterialPtr* m = new MaterialPtr(lambert({.color = Color(0x2f5d3a)}));
  return *m;
}

double at(const std::vector<double>& v, size_t i, double dflt) { return i < v.size() ? v[i] : dflt; }

std::unordered_map<const void*, bool>& fleetDetailWanted() {
  static auto* m = new std::unordered_map<const void*, bool>();
  return *m;
}

}  // namespace

// ---------------------------------------------------------------------------------- VehicleModel crew

VehicleModel::VehicleModel() = default;
VehicleModel::VehicleModel(const Vector3& eye_) : eye(eye_) {}
VehicleModel::~VehicleModel() = default;

Vector3 VehicleModel::instructorEyeLocal() const {
  if (crew_) return crew_->instructorEyeLocal();
  return Vector3(-eye.x, eye.y, eye.z);
}

bool VehicleModel::dualControlsVisible() const {
  return crew_ && crew_->dualControlsVisible();
}

void VehicleModel::setCrewCrushed(bool crushed) {
  crewCrushed_ = crushed;
  if (crushed && crew_) crew_->root->visible = false;
}

void VehicleModel::updateCrew(const std::string& modelKind, const CabinCrewState& s, double dt, double now, bool isCar) {
  if (crewCrushed_) {
    if (crew_) crew_->root->visible = false;
    return;
  }
  std::string loKind = modelKind;
  for (char& c : loKind) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

  const ExpVehicleRig* rig = experimentalRig();
  const bool rigOffroad = rig && rig->active() && rig->assetId().rfind("offroad_", 0) == 0;
  const bool nonSchoolMode = rigOffroad || loKind.find("offroad") != std::string::npos || loKind.find("race") != std::string::npos ||
                             loKind.find("racing") != std::string::npos || loKind.find("circuit") != std::string::npos ||
                             loKind.find("track") != std::string::npos || loKind.find("drift") != std::string::npos ||
                             loKind.find("rally") != std::string::npos || loKind.find("4x4") != std::string::npos ||
                             loKind.find("6x6") != std::string::npos || loKind.find("8x8") != std::string::npos;

  // Respect showDualControls / showInstructor / showExaminer flags and never leak dual controls into off-road/racing modes.
  CabinCrewState eff = s;
  const bool allowSchoolDual = isCar && !nonSchoolMode;
  if (!allowSchoolDual) {
    eff.showDualControls = false;
    eff.showInstructor = false;
    eff.showExaminer = false;
  }

  const bool wantAny = (eff.showDriver && eff.driverPresent) || eff.showDualControls || eff.showInstructor || eff.showExaminer;
  if (!wantAny) {
    if (crew_) {
      crew_->update(eff, 0.0, now);
      crew_->root->visible = false;
    }
    return;
  }

  Group* host = crewParent();
  if (!host) host = root.get();

  CabinLayout layout = cabinLayoutFor(modelKind, eye, allowSchoolDual);
  if (rig && rig->active()) {
    Vector3 swCenter;
    double swRadius = 0.175;
    if (rig->steeringWheelLocal(swCenter, swRadius)) {
      if (rig->holder && rig->holder->parent == host) swCenter.add(rig->holder->position);
      layout = cabinLayoutWithSteering(layout, swCenter, swRadius, rig->steeringWheelTilt());
    }
  }
  layout.hasDualControls = allowSchoolDual && (eff.showDualControls || eff.showInstructor || eff.showExaminer);

  if (!crew_) {
    crewModelKind_ = modelKind;
    crewEye_ = eye;
    crew_ = std::make_unique<CabinCrew>(layout);
    host->add(crew_->root);
  } else {
    crewModelKind_ = modelKind;
    crewEye_ = eye;
    if (crew_->root && crew_->root->parent != host) host->add(crew_->root);
    crew_->setLayout(layout);
  }
  crew_->root->visible = true;
  // Sync cloned factory GLB steering wheel onto passenger dual controls whenever the experimental vehicle changes
  if (rig && rig->active()) {
    // (… and whenever the driver's wheel was swapped: the instructor has the same one)
    if (rig->buildId() != crewDualWheelBuild_ || rig->steeringWheelRev() != crewDualWheelRev_) {
      crewDualWheelBuild_ = rig->buildId();
      crewDualWheelRev_ = rig->steeringWheelRev();
      crew_->setDualWheelMesh(rig->cloneSteeringWheelMesh());
    }
  } else if (crewDualWheelBuild_ != 0) {
    crewDualWheelBuild_ = 0;
    crew_->setDualWheelMesh(nullptr);
  }
  // Bind independent live instructor rearview mirror (aimed from instructor's eye, independent of driver HUD mirror)
  TexturePtr instMirrorTex;
  if (Mirror* im = instructorMirror()) {
    const Vector3 instEye = crew_->instructorEyeLocal();
    if (!hasInstMirrorAim_ || instEye.distanceToSquared(lastInstEye_) > 1e-6) {
      lastInstEye_.copy(instEye);
      hasInstMirrorAim_ = true;
      const Vector3 pos = CabinCrew::instructorMirrorPos();
      im->setCustomBase(pos, CabinCrew::instructorMirrorGlassW(), CabinCrew::instructorMirrorGlassH(),
                        mirrorNormal(pos, instEye, Vector3(0.0, -0.03, 1.0)));
    }
    if (im->enabled && im->target) instMirrorTex = im->target->texture;
  }
  crew_->setInstructorMirrorTexture(instMirrorTex);
  crew_->update(eff, dt, now);
}

// ---------------------------------------------------------------------------------- the lamps

void Lamps::update(const CarVisualState& s, Object3D* root) {
  if (root) heads_ = lightLamps(*root, lampSwitch(s), brake, heads_);
  else
    for (const std::shared_ptr<Mesh>& l : brake) l->material = s.braking ? LAMP_STOP() : TAIL();
  const bool on = s.blinkOn && s.ignition;
  for (const Indicator& i : indicators) i.mesh->material = on && (s.hazard || s.indicator == i.side) ? AMBER() : OFF();
}

// ---------------------------------------------------------------------------------- the shell

Shell::Shell(MaterialPtr paint)
    : lining(lambert({.color = Color(0x5d636b), .side = Side::Back})), fittings(lambert({.color = Color(0x30343a)})), paint_(std::move(paint)) {}

void Shell::wall(std::string_view facing, double a0, double a1, double b0, double b1, double at, const MaterialPtr& paint) {
  if (std::abs(a1 - a0) < 1e-3 || std::abs(b1 - b0) < 1e-3) return;
  auto outer = panel(facing, a0, a1, b0, b1, at, paint ? paint : paint_);
  outer->castShadow = true;
  group->add(outer, panel(facing, a0, a1, b0, b1, at, lining));
}

void Shell::glass(std::string_view facing, double a0, double a1, double b0, double b1, double at) { group->add(panel(facing, a0, a1, b0, b1, at, GLASS())); }

void Shell::setOpacity(double opacity) {
  const double o = std::isfinite(opacity) ? std::min(1.0, std::max(0.05, opacity)) : 1;
  const bool solid = o >= 0.995;
  for (const MaterialPtr& m : {lining, fittings}) {
    if (m->transparent == solid) m->needsUpdate();
    m->transparent = !solid;
    m->depthWrite = solid;
    m->opacity = solid ? 1 : o;
  }
}

// ------------------------------------------------------------------------------------ the bus

/**
 * The destination display of a city bus: its line and where it goes, amber
 * on black.  One small picture per bus – the band with both above (for the
 * front and the side), the number alone below it (for the back) –, drawn
 * anew only when the line changes.
 */
class Destination {
 public:
  const Canvas canvas{512, 128};
  TexturePtr texture;
  MaterialPtr material;
  std::string text;

  Destination() {
    texture = canvasTexture(canvas);
    texture->srgb = true;
    texture->anisotropy = 4;
    material = basic({.map = texture});
  }

  void draw(const std::string& ref, const std::string& to) {
    const Ctx2D g = canvas.getContext2D();
    if (!g) return;
    const double band = 128 * BAND;
    g.fillStyle("#0b0b0b");
    g.fillRect(0, 0, 512, 128);
    g.fillStyle("#ffb21a");
    g.textBaseline("middle");
    g.textAlign("left");
    double x = 14;
    if (!ref.empty()) {
      g.font("bold 62px \"Arial Narrow\", Arial, sans-serif");
      const double w = std::min(150.0, g.measureText(ref).width);
      g.fillText(ref, x, band / 2 + 2, 150);
      x += w + 24;
    }
    g.font("bold 44px \"Arial Narrow\", Arial, sans-serif");
    g.fillText(to, x, band / 2 + 2, 512 - x - 12);
    g.textAlign("center");
    g.font("bold 38px \"Arial Narrow\", Arial, sans-serif");
    g.fillText(ref, 64, (band + 128) / 2 + 1, 116);
    texture->needsUpdate();
  }
};

PlayerBus::PlayerBus() : PlayerBus(BUS) {}
PlayerBus::~PlayerBus() { fleetDetailWanted().erase(this); }

PlayerBus::PlayerBus(const VehicleSpec& spec) : VehicleModel(Vector3(-0.72, 2.02, -4.75)), shell_(BUS_PAINT()), spec_(spec) {
  const VehicleSpec& s = spec_;
  Group& root = *this->root;
  root.name = "bus";
  const double hw = s.width.value_or(2.55) / 2 - 0.01;
  const double axle = s.wheelbase / 2;
  const bool long_ = s.length.value_or(12) > 9;
  // overhangs: 2.7 m at the front of the big bus, 1.2 m of the minibus
  const double zf = -(axle + (long_ ? 2.7 : 1.2));
  const double zr = zf + s.length.value_or(12);
  const double y0 = long_ ? 0.32 : 0.36;
  const double sill = long_ ? 1.18 : 1.1;
  const double top = long_ ? 2.62 : 2.32;
  const double y1 = long_ ? 3.0 : 2.7;
  eye.set(-0.62, long_ ? 2.02 : 1.75, zf + (long_ ? 0.9 : 1.15));
  baseEye_.copy(eye);
  Shell& sh = shell_;
  // --- front: below and above the big windscreen, pillars at its sides
  sh.wall("z-", -hw, hw, y0, 1.0, zf);
  sh.wall("z-", -hw, hw, 2.86, y1, zf);
  for (const int side : {-1, 1}) sh.wall("z-", side * hw, side * (hw - 0.09), 1.0, 2.86, zf);
  sh.glass("z-", -hw + 0.09, hw - 0.09, 1.0, 2.86, zf + 0.01);
  // --- the sides: below the windows (with arches over the wheels), the windows, above them
  const double arches[] = {-axle, axle};
  for (const int side : {-1, 1}) {
    const Facing f = side > 0 ? "x+" : "x-";
    const double x = side * hw;
    // below the windows, and the stripe on it
    double z = zf;
    for (const double a : {arches[0], arches[1], zr + 1}) {
      const double from = std::min(a - 0.62, zr);
      sh.wall(f, z, from, y0, sill, x);
      root.add(panel(f, z, from, 0.62, 0.78, x + side * 0.004, BUS_STRIPE()));
      if (a < zr) sh.wall(f, a - 0.62, a + 0.62, 1.08, sill, x);
      z = a + 0.62;
    }
    sh.wall(f, zf, zr, top, y1, x);
    // windows between pillars – on the right the doors take their place (front and middle)
    std::vector<std::array<double, 2>> doors;
    if (side > 0) {
      if (long_) doors = {{zf + 0.25, zf + 1.45}, {-0.65, 0.65}};
      else doors = {{zf + 1.6, zf + 2.6}};
    }
    double z0 = zf + 0.1;
    while (z0 < zr - 1.7) {
      const double z1 = std::min(z0 + 1.55, zr - 1.7);
      sh.wall(f, z0, z0 + 0.1, sill, top, x);
      const bool door = std::any_of(doors.begin(), doors.end(), [&](const std::array<double, 2>& d) { return z0 + 0.1 < d[1] && z1 > d[0]; });
      if (!door) sh.glass(f, z0 + 0.1, z1, sill, top, x - side * 0.01);
      z0 = z1;
    }
    sh.wall(f, z0, zr, sill, top, x);
    for (const auto& [a, b] : doors) {
      // a door: glass almost down to the floor, in a dark frame
      sh.wall(f, a, b, y0, sill, x, DARK());
      sh.glass(f, a + 0.05, b - 0.05, 0.42, top - 0.04, x + side * 0.006);
    }
  }
  // --- the back: the engine, no window below the roof edge but a narrow one
  sh.wall("z+", -hw, hw, y0, 2.1, zr);
  sh.wall("z+", -hw, hw, 2.7, y1, zr);
  for (const int side : {-1, 1}) sh.wall("z+", side * hw, side * (hw - 0.12), 2.1, 2.7, zr);
  sh.glass("z+", -hw + 0.12, hw - 0.12, 2.1, 2.7, zr - 0.01);
  sh.wall("y+", -hw, hw, zf, zr, y1);
  sh.wall("y-", -hw, hw, zf, zr, y0);
  root.add(sh.group);
  // roof equipment, bumpers, the destination display
  if (long_) root.add(box(-hw + 0.25, hw - 0.25, y1, y1 + 0.32, -1.2, 2.4, FRAME()));
  root.add(box(-hw, hw, 0.28, 0.55, zf - 0.06, zf + 0.05, DARK()));
  root.add(box(-hw, hw, 0.28, 0.55, zr - 0.05, zr + 0.06, DARK()));
  auto sign = lettering(BRAND, 1.9, 0.24);
  sign->position.set(0, top + 0.12, zf - 0.012);
  sign->rotation.y = PI;
  root.add(sign);
  brand_ = sign;
  // (the port's, 2.1.3: the site on every side – a strip under the windscreen, between the lamps, which stays when the
  //  destination display takes the place of the sign above; and one on the back, over the engine's lid)
  {
    auto low = lettering(BRAND, 1.3, 0.17);
    low->position.set(0, 0.89, zf - 0.012);
    low->rotation.y = PI;
    low->name = "lettering front";
    root.add(low);
    auto back = lettering(BRAND, 1.9, 0.24);
    back->position.set(0, 1.75, zr + 0.012);
    back->name = "lettering rear";
    root.add(back);
  }
  body_ = Body{hw, top, y1, zf, zr, long_};
  for (const int side : {-1, 1}) {
    auto plate = lettering(BRAND, long_ ? 4.2 : 2.6, long_ ? 0.42 : 0.3);
    plate->position.set(side * (hw + 0.008), 0.95, long_ ? 1.6 : zf + 4.4);
    plate->rotation.y = (side * PI) / 2;
    plate->name = side < 0 ? "lettering left" : "lettering right";
    root.add(plate);
  }
  // --- lamps
  for (const int side : {-1, 1}) {
    root.add(box(side * (hw - 0.35) - 0.2, side * (hw - 0.35) + 0.2, 0.6, 0.78, zf - 0.03, zf, LAMP(), false));
    auto stop = box(side * (hw - 0.25) - 0.12, side * (hw - 0.25) + 0.12, 1.0, 1.45, zr, zr + 0.03, TAIL(), false);
    lamps_.brake.push_back(stop);
    root.add(stop);
    const double zy[2][2] = {
        {zf - 0.03, 0.85},
        {zr + 0.03, 1.6},
    };
    for (const auto& [z, y] : zy) {
      auto ind = box(side * (hw - 0.2) - 0.08, side * (hw - 0.2) + 0.08, y, y + 0.14, z - 0.015, z + 0.015, OFF(), false);
      lamps_.indicators.push_back({ind, side});
      root.add(ind);
    }
  }
  // --- wheels: single at the front, twin at the back
  const double t = s.track / 2;
  const double wheelsAt[4][3] = {
      {-t, -axle, 0.3},
      {t, -axle, 0.3},
      {-t + 0.08, axle, 0.6},
      {t - 0.08, axle, 0.6},
  };
  for (const auto& [x, z, w] : wheelsAt) {
    auto g = wheel(s.wheelRadius, w);
    g->position.set(x, s.wheelRadius, z);
    wheels_.push_back(g);
    root.add(g);
  }
  // --- inside: the floor, rows of seats, the driver's place
  auto inside = make<Group>();
  const MaterialPtr& fit = sh.fittings;
  for (double z = zf + 3.2; z < zr - 0.8; z += 0.85) {
    if (long_ && z > -1.1 && z < 1.1) continue;  // the space at the middle door
    for (const int side : {-1, 1}) {
      inside->add(box(side * 0.55 - 0.42, side * 0.55 + 0.42, 0.75, 0.88, z, z + 0.45, fit, false));
      inside->add(box(side * 0.55 - 0.42, side * 0.55 + 0.42, 0.88, 1.5, z + 0.4, z + 0.48, fit, false));
    }
  }
  const double ex = eye.x;
  inside->add(box(-hw + 0.04, 0.3, 0.75, 1.32, zf + 0.04, zf + 0.55, fit, false));  // dashboard
  dial(root, panelTex_.texture, Vector3(ex, 1.36, zf + 0.62), 0.5, 1.15);
  steering_ = steeringWheel(*inside, Vector3(ex, 1.38, zf + 0.82), 1.05, 0.26, fit);
  inside->add(box(ex - 0.28, ex + 0.28, 0.95, 1.12, zf + 1.1, zf + 1.65, fit, false));  // seat
  inside->add(box(ex - 0.28, ex + 0.28, 1.12, 2.0, zf + 1.55, zf + 1.69, fit, false));
  // the screen with the map, on an arm from the dashboard right of the wheel – low in the driver's view
  const double sy = std::max(1.42, eye.y - 0.445 * (eye.z - zf - 0.18));
  screen_ = std::make_unique<NavScreen>(0.26);
  const Vector3 mount(-0.1, 1.32, zf + 0.22);
  screen_->place(root, Vector3(-0.1, sy, zf + 0.18), eye, &mount);
  navScreen = screen_.get();
  root.add(inside);
  // --- mirrors on arms in front of the windscreen
  for (const int side : {-1, 1}) {
    const Vector3 c(side * (hw + 0.32), 2.2, zf - 0.32);
    mirrors.push_back(sideMirror(root, eye, c, side, {0.24, 0.42}, side < 0 ? 1.35 : 1.7, {256, 448}));
    root.add(box(side * hw - (side < 0 ? 0.34 : 0), side * hw + (side > 0 ? 0.34 : 0), 2.62, 2.66, zf - 0.34, zf + 0.02, DARK(), false));
  }
}

void PlayerBus::setCabinOpacity(double opacity) {
  shell_.setOpacity(opacity);
  if (expRig_ && expRig_->active()) expRig_->setOpacity(opacity);
}

void PlayerBus::ensurePlates() {
  if (dest_) return;
  dest_ = std::make_unique<Destination>();
  const auto [hw, top, roof, zf, zr, long_] = body_;
  plateSize_ = {{{long_ ? 2.0 : 1.7, long_ ? 0.33 : 0.28}, {1.3, 0.215}, {0.6, 0.205}}};
  auto front = make<Mesh>(platePart(plateSize_[0][0], plateSize_[0][1], 0, 1, 1 - BAND, 1), dest_->material);
  front->rotation.y = PI;
  auto side = make<Mesh>(platePart(plateSize_[1][0], plateSize_[1][1], 0, 1, 1 - BAND, 1), dest_->material);
  side->rotation.y = PI / 2;
  auto back = make<Mesh>(platePart(plateSize_[2][0], plateSize_[2][1], 0, 0.25, 0, 1 - BAND), dest_->material);
  for (const std::shared_ptr<Mesh>& p : {front, side, back}) p->name = "display";
  plates_ = {front, side, back};
  root->add(front, side, back);
  dest_->draw("", "");
}

void PlayerBus::setLine(const std::string& ref, const std::string& to) {
  const std::string text = !ref.empty() || !to.empty() ? ref + "\n" + to : "";
  if (text == (dest_ ? dest_->text : "")) return;
  ensurePlates();
  dest_->draw(ref, to);
  dest_->text = text;
  placePlates();
}

void PlayerBus::placePlates() {
  const bool onLine = dest_ && !dest_->text.empty();
  // The Blender model has displays of its own, with one line painted on them for good ("10 Rasenallee"): the plates
  // lie on those, each as large as the display under it – saying the line this bus runs, or dark when it runs none.
  struct Box {
    Vector3 lo{1e9, 1e9, 1e9}, hi{-1e9, -1e9, -1e9};
    bool any = false;
  };
  std::array<Box, 3> own;
  const bool model = expHidden_ && expRig_ && expRig_->active();
  if (model) {
    root->updateMatrixWorld(true);
    const Matrix4 inv = root->matrixWorld.clone().invert();
    expRig_->holder->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      auto& m = static_cast<Mesh&>(o);
      const std::string mat = m.material ? m.material->name : "";
      const int which = mat == "matrix_front" ? 0 : (mat == "matrix_side" ? 1 : (mat == "matrix_rear" ? 2 : -1));
      const AttrPtr p = which >= 0 && m.geometry ? m.geometry->getAttribute("position") : nullptr;
      if (!p) return;
      Matrix4 rel;
      rel.multiplyMatrices(inv, m.matrixWorld);
      Vector3 v;
      for (size_t i = 0; i < p->count(); i++) {
        v.set(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(rel);
        own[static_cast<size_t>(which)].lo.min(v);
        own[static_cast<size_t>(which)].hi.max(v);
        own[static_cast<size_t>(which)].any = true;
      }
    });
  }
  const bool ownDisplays = own[0].any || own[1].any || own[2].any;
  if (ownDisplays) ensurePlates();
  // (the lettering over the windscreen belongs to the body built in code: not on the Blender model, not beside a display)
  brand_->visible = !onLine && !expHidden_;
  if (plates_.size() != 3) return;
  const auto [hw, top, roof, zf, zr, long_] = body_;
  const std::array<Vector3, 3> builtIn = {Vector3(0, top + 0.12, zf - 0.016), Vector3(hw + 0.012, (top + roof) / 2, zf + (long_ ? 2.3 : 3.2)),
                                          Vector3(0, long_ ? (2.7 + roof) / 2 : roof - 0.2, zr + 0.012)};
  for (size_t i = 0; i < 3; i++) {
    Mesh& plate = *plates_[i];
    if (model && own[i].any) {
      const Vector3 mid = own[i].lo.clone().add(own[i].hi).multiplyScalar(0.5);
      const double w = i == 1 ? own[i].hi.z - own[i].lo.z : own[i].hi.x - own[i].lo.x;
      const double h = own[i].hi.y - own[i].lo.y;
      // (a hair proud of the display, on its outer face)
      if (i == 0) plate.position.set(mid.x, mid.y, own[i].lo.z - 0.006);
      else if (i == 1) plate.position.set(own[i].hi.x + 0.006, mid.y, mid.z);
      else plate.position.set(mid.x, mid.y, own[i].hi.z + 0.006);
      plate.scale.set(w / plateSize_[i][0], h / plateSize_[i][1], 1);
      plate.visible = true;
    } else {
      // (the body built in code – or a model without a display there: shown only while on a line)
      plate.position.copy(builtIn[i]);
      plate.scale.set(1, 1, 1);
      plate.visible = onLine && !(model && ownDisplays);
    }
  }
}

void PlayerBus::setDoors(double open, double ramp) {
  doorsOpen_ = open;
  rampOpen_ = ramp;
  if (expRig_ && expRig_->active()) expRig_->setBusDoors(open, ramp);
}

void PlayerBus::update(const CarVisualState& s, double dt, double now) {
  if (expvehicle::enabled()) {
    if (!expRig_) {
      expRig_ = std::make_unique<ExpVehicleRig>();
      root->add(expRig_->holder);
      for (const std::unique_ptr<Mirror>& m : mirrors) {
        if (!m) continue;
        const int which = m->spec.name == "inside" ? 0 : (m->spec.name == "left" ? -1 : 1);
        m->beforeRender = [this, which](bool hide) {
          if (expRig_) expRig_->setMirrorRenderHidden(which, hide);
        };
      }
    }
    const std::string assetId = body_.long_ ? "bus_citaro" : "minibus_sprinter";
    const bool ok = expRig_->sync(assetId, wantedLod_, -1);
    const bool wantHide = ok || !VehicleStream::get().failed(assetId, wantedLod_);
    if (wantHide != expHidden_) {
      const auto keepInExp = [&](const ObjectPtr& ch) {
        if (ch == expRig_->holder || (screen_ && ch == screen_->group) || ch->name == "cabin:crew") return true;
        if (ch->name == "display") return true;   // (the line's display: placed and shown by placePlates)
        for (const auto& m : mirrors)
          if (m && m->mesh == ch) return true;
        return false;
      };
      for (const ObjectPtr& ch : root->children) {
        if (!ch || keepInExp(ch)) continue;
        ch->visible = !wantHide;
      }
      expHidden_ = wantHide;
      placePlates();
      const bool want = fleetDetailWanted().count(this) ? fleetDetailWanted()[this] : false;
      if (detail_) detail_->show(want && !expHidden_);
      else if (!expHidden_ && want) setDetail(true);
    }
    if (ok) {
      if (detail_) detail_->show(false);
      // 3.1.5: Anchor driver eye cleanly inside the GLB cab (minibus_sprinter / bus_citaro) behind the real steering wheel.
      Vector3 swC;
      double swR = 0.2;
      if (expRig_->steeringWheelLocal(swC, swR)) {
        if (body_.long_) eye.set(swC.x, swC.y + 0.57, swC.z + 0.44);
        else eye.set(swC.x, swC.y + 0.40, swC.z + 0.40);
      } else {
        if (body_.long_) eye.set(-0.74, 1.60, -4.60);
        else eye.set(-0.415, 1.44, -0.14);
      }
      expRig_->setWheels(s.wheelSteer, s.wheelSpin, s.wheelY, spec_.wheelRadius);
      expRig_->setSteeringWheel(s.steerWheel);
      expRig_->setColumnStalks(s.indicator, s.wiperLevel, s.lowBeam, s.highBeam, dt);
      expRig_->setLamps(s.lowBeam, s.highBeam, s.braking, s.reversing, s.blinkOn && (s.hazard || s.indicator < 0), s.blinkOn && (s.hazard || s.indicator > 0));
      expRig_->setBusDoors(doorsOpen_, rampOpen_);
      expRig_->bindCluster(panelTex_.texture);
      if (screen_) {
        Object3D* builtIn = expRig_->navScreenMesh();
        if (builtIn) {
          expRig_->bindNavScreen(screen_->activeTexture(), screen_->isLive());
          screen_->setExternalHitMesh(builtIn);
          screen_->group->visible = false;
        } else {
          screen_->setExternalHitMesh(nullptr);
          screen_->group->visible = body_.long_;
        }
      }
      bool fallbackSideLive = false;
      for (const std::unique_ptr<Mirror>& m : mirrors) {
        if (!m) continue;
        const bool isLeft = m->spec.name == "left";
        const bool bound = expRig_->bindLiveSideMirror(isLeft, m->target ? m->target->texture : nullptr, m->enabled);
        if (bound) {
          m->externalGlass = m->enabled;
          if (m->mesh) m->mesh->visible = false;
        } else {
          m->externalGlass = false;
          if (m->mesh) m->mesh->visible = m->enabled;
          if (m->enabled && m->mesh && m->mesh->visible) fallbackSideLive = true;
        }
        for (const ObjectPtr& a : m->attached)
          if (a) a->visible = false;
      }
      expRig_->setLiveMirrorsActive(fallbackSideLive);
      if (expRig_->buildId() != expMirrorBuild_) {
        expMirrorBuild_ = expRig_->buildId();
        for (const std::unique_ptr<Mirror>& m : mirrors) {
          if (!m) continue;
          const bool isLeft = m->spec.name == "left";
          std::array<double, 6> b{};
          if (expRig_->mirrorGlassBox(isLeft, b)) {
            const double side = isLeft ? -1.0 : 1.0;
            const Vector3 c((b[0] + b[3]) * 0.5, (b[1] + b[4]) * 0.5, b[5] + 0.006);
            const double w = std::clamp((b[3] - b[0]) * 0.94, 0.10, 0.28);
            const double h = std::clamp((b[4] - b[1]) * 0.94, 0.14, 0.56);
            const Vector3 opticalN = mirrorNormal(c, eye, Vector3(side * 0.10, -0.04, 1.0));
            const double yaw = std::clamp(std::atan2(opticalN.x, std::max(0.05, opticalN.z)), -0.21, 0.21);
            const double pitch = std::clamp(std::asin(std::clamp(opticalN.y, -0.5, 0.5)), -0.15, 0.15);
            const Vector3 physN(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch));
            m->setCustomBase(c, w, h, opticalN, &physN);
          }
          for (const ObjectPtr& a : m->attached) a->visible = false;
        }
      }
    }
  } else if (expHidden_) {
    if (expRig_) expRig_->clear();
    eye.copy(baseEye_);
    expMirrorBuild_ = 0;
    for (const std::unique_ptr<Mirror>& m : mirrors) {
      if (!m) continue;
      m->externalGlass = false;
      m->restoreInitialBase();
      if (m->mesh) m->mesh->visible = true;
    }
    if (screen_) {
      screen_->setExternalHitMesh(nullptr);
      screen_->group->visible = true;
    }
    for (const ObjectPtr& ch : root->children)
      if (ch && (!expRig_ || ch != expRig_->holder)) ch->visible = true;
    expHidden_ = false;
    placePlates();
    const bool want = fleetDetailWanted().count(this) ? fleetDetailWanted()[this] : false;
    if (detail_) detail_->show(want);
    else if (want) setDetail(true);
  }
  for (size_t i = 0; i < 4; i++) {
    Group& w = *wheels_[i];
    // (wheelY is the height of the wheel's centre above the ground under the bus)
    w.position.y = at(s.wheelY, i, spec_.wheelRadius);
    w.rotation.set(-at(s.wheelSpin, i, 0), i < 2 ? -at(s.wheelSteer, i, 0) : 0, 0, Euler::YXZ);
  }
  steering_->rotation.z = -s.steerWheel;
  lamps_.update(s, root.get());
  panelTex_.update(s, now);
  if (detail_) {
    if (expHidden_) detail_->show(false);
    else detail_->update();
  }
}

void PlayerBus::setDetail(bool on) {
  fleetDetailWanted()[this] = on;
  const bool showNow = on && !expHidden_;
  if (showNow && !detail_ && busDetail) detail_ = busDetail(BusParts{root, &spec_, &wheels_});
  if (detail_) detail_->show(showNow);
}

// -------------------------------------------------------------------------------- the tractor

PlayerTractor::PlayerTractor() : VehicleModel(Vector3(0, 2.42, 0.62)), shell_(TRACTOR_PAINT()), baseEye_(eye) {
  const VehicleSpec& s = TRACTOR;
  Group& root = *this->root;
  root.name = "tractor";
  const double axle = s.wheelbase / 2;
  // --- bonnet with grille and lamps, the chassis under it, weights at the front
  root.add(box(-0.46, 0.46, 0.85, 1.62, -2.25, -0.35, TRACTOR_PAINT()));
  root.add(box(-0.5, 0.5, 0.55, 0.9, -2.35, 0.9, FRAME()));
  root.add(box(-0.44, 0.44, 0.9, 1.5, -2.27, -2.24, DARK()));    // grille
  root.add(box(-0.55, 0.55, 0.45, 0.95, -2.42, -2.25, FRAME()));  // front weights
  for (const int side : {-1, 1}) root.add(box(side * 0.3 - 0.09, side * 0.3 + 0.09, 1.38, 1.52, -2.28, -2.25, LAMP(), false));
  // exhaust pipe at the right front corner of the cab
  root.add(box(0.36, 0.44, 1.6, 3.05, -0.42, -0.34, DARK()));
  // --- the cab: posts at the corners, glass all round, a roof
  Shell& sh = shell_;
  const double cx = 0.68;
  const double z0 = -0.38;
  const double z1 = 1.12;
  const double floor = 1.3;
  const double roof = 2.95;
  sh.wall("y-", -cx, cx, z0, z1, floor);
  sh.wall("y+", -cx - 0.08, cx + 0.08, z0 - 0.08, z1 + 0.08, roof);
  for (const int side : {-1, 1}) {
    const Facing f = side > 0 ? "x+" : "x-";
    sh.wall(f, z0, z1, floor, 1.52, side * cx);  // below the glass
    sh.glass(f, z0 + 0.06, z1 - 0.06, 1.52, roof - 0.05, side * cx);
    for (const double z : {z0, z1 - 0.06}) root.add(box(side * cx - 0.035, side * cx + 0.035, floor, roof, z, z + 0.06, DARK(), false));
  }
  sh.wall("z-", -cx, cx, floor, 1.6, z0);
  sh.glass("z-", -cx + 0.04, cx - 0.04, 1.6, roof - 0.05, z0);
  sh.wall("z+", -cx, cx, floor, 1.55, z1);
  sh.glass("z+", -cx + 0.04, cx - 0.04, 1.55, roof - 0.05, z1);
  root.add(sh.group);
  // (the port's, 2.1.3: the site on every side – along the bonnet, over the grille, under the cab's rear window)
  for (const int side : {-1, 1}) {
    auto plate = lettering(BRAND, 1.5, 0.24);
    plate->position.set(side * 0.462, 1.25, -1.3);
    plate->rotation.y = (side * PI) / 2;
    plate->name = side < 0 ? "lettering left" : "lettering right";
    root.add(plate);
  }
  {
    auto front = lettering(BRAND, 0.8, 0.1);
    front->position.set(0, 1.56, -2.252);
    front->rotation.y = PI;
    front->name = "lettering front";
    root.add(front);
    auto back = lettering(BRAND, 1.2, 0.2);
    back->position.set(0, 1.42, z1 + 0.012);
    back->name = "lettering rear";
    root.add(back);
  }
  // --- mudguards over the rear wheels and a step to the door on the left
  for (const int side : {-1, 1}) {
    root.add(box(side * 0.68, side * 0.68 + side * 0.62, 1.58, 1.64, axle - 0.85, axle + 0.75, TRACTOR_PAINT()));
    root.add(box(side * 0.68 - 0.03, side * 0.68 + 0.03, 0.95, 1.6, axle - 0.85, axle - 0.15, TRACTOR_PAINT()));
  }
  root.add(box(-0.95, -0.7, 0.62, 0.66, -0.25, 0.3, DARK()));
  // --- lamps at the back (on the mudguards) and indicators on the cab corners
  for (const int side : {-1, 1}) {
    auto stop = box(side * 1.12 - 0.08, side * 1.12 + 0.08, 1.48, 1.58, axle + 0.74, axle + 0.77, TAIL(), false);
    lamps_.brake.push_back(stop);
    root.add(stop);
    for (const double z : {z0 - 0.04, axle + 0.78}) {
      auto ind = box(side * (z < 0 ? cx + 0.05 : 1.12) - 0.05, side * (z < 0 ? cx + 0.05 : 1.12) + 0.05, z < 0 ? 2.8 : 1.36, z < 0 ? 2.9 : 1.46, z - 0.02, z + 0.02, OFF(), false);
      lamps_.indicators.push_back({ind, side});
      root.add(ind);
    }
  }
  // --- wheels: small and narrow at the front, big and wide at the back
  const double wheelsAt[4][4] = {
      {-0.93, -axle, 0.38, radii_[0]},
      {0.93, -axle, 0.38, radii_[1]},
      {-0.92, axle, 0.55, radii_[2]},
      {0.92, axle, 0.55, radii_[3]},
  };
  for (const auto& [x, z, w, r] : wheelsAt) {
    auto g = wheel(r, w);
    // (light rims, and the lugs of a tractor tyre as a darker ring)
    std::static_pointer_cast<Mesh>(g->children[1])->material = TRACTOR_RIM();
    g->position.set(x, r, z);
    wheels_.push_back(g);
    root.add(g);
  }
  // --- inside: the seat in the middle, the wheel before it, the instruments on the column
  auto inside = make<Group>();
  const MaterialPtr& fit = sh.fittings;
  inside->add(box(-0.27, 0.27, 1.62, 1.76, 0.42, 0.92, fit, false));
  inside->add(box(-0.27, 0.27, 1.76, 2.35, 0.86, 0.98, fit, false));
  inside->add(box(-0.18, 0.18, floor, 2.0, z0 + 0.02, z0 + 0.32, fit, false));  // the console before the wheel
  dial(root, panelTex_.texture, Vector3(0, 2.02, z0 + 0.36), 0.36, 0.55);
  steering_ = steeringWheel(*inside, Vector3(0, 2.0, 0.02), 0.62, 0.21, fit);
  // the screen with the map, on an arm from the right front post of the cab
  screen_ = std::make_unique<NavScreen>(0.22);
  const Vector3 mount(cx - 0.04, 2.16, z0 + 0.03);
  screen_->place(root, Vector3(0.47, 2.16, z0 + 0.22), eye, &mount);
  navScreen = screen_.get();
  root.add(inside);
  // --- mirrors on arms at the front corners of the cab
  for (const int side : {-1, 1}) {
    const Vector3 c(side * (cx + 0.42), 2.35, z0 - 0.05);
    mirrors.push_back(sideMirror(root, eye, c, side, {0.2, 0.3}, 1.4, {192, 288}));
    root.add(box(side * cx - (side < 0 ? 0.4 : 0), side * cx + (side > 0 ? 0.4 : 0), 2.5, 2.53, z0 - 0.07, z0 - 0.03, DARK(), false));
  }
}

PlayerTractor::~PlayerTractor() { fleetDetailWanted().erase(this); }

void PlayerTractor::setCabinOpacity(double opacity) {
  shell_.setOpacity(opacity);
  if (expRig_ && expRig_->active()) expRig_->setOpacity(opacity);
}

void PlayerTractor::update(const CarVisualState& s, double dt, double now) {
  if (expvehicle::enabled()) {
    if (!expRig_) {
      expRig_ = std::make_unique<ExpVehicleRig>();
      root->add(expRig_->holder);
      for (const std::unique_ptr<Mirror>& m : mirrors) {
        if (!m) continue;
        const int which = m->spec.name == "inside" ? 0 : (m->spec.name == "left" ? -1 : 1);
        m->beforeRender = [this, which](bool hide) {
          if (expRig_) expRig_->setMirrorRenderHidden(which, hide);
        };
      }
    }
    const bool ok = expRig_->sync("tractor_fendt", ModelLod::Full, -1);
    if (ok != expHidden_) {
      const auto keepInExp = [&](const ObjectPtr& ch) {
        if (ch == expRig_->holder || (screen_ && ch == screen_->group) || ch->name == "cabin:crew") return true;
        for (const auto& m : mirrors)
          if (m && m->mesh == ch) return true;
        return false;
      };
      for (const ObjectPtr& ch : root->children) {
        if (!ch || keepInExp(ch)) continue;
        ch->visible = !ok;
      }
      expHidden_ = ok;
      const bool want = fleetDetailWanted().count(this) ? fleetDetailWanted()[this] : false;
      if (detail_) detail_->show(want && !expHidden_);
      else if (!expHidden_ && want) setDetail(true);
    }
    if (ok) {
      if (detail_) detail_->show(false);
      // 3.1.5: tractor_fendt GLB includes its rear trailer, placing the tractor cab forward around Z=-2.34..-1.40.
      Vector3 swC;
      double swR = 0.2;
      if (expRig_->steeringWheelLocal(swC, swR)) eye.set(swC.x, swC.y + 0.31, swC.z + 0.40);
      else eye.set(0.0, 2.42, -1.94);
      expRig_->setWheels(s.wheelSteer, s.wheelSpin, s.wheelY, TRACTOR.wheelRadius);
      expRig_->setSteeringWheel(s.steerWheel);
      expRig_->setLamps(s.lowBeam, s.highBeam, s.braking, s.reversing, s.blinkOn && (s.hazard || s.indicator < 0), s.blinkOn && (s.hazard || s.indicator > 0));
      expRig_->bindCluster(panelTex_.texture);
      if (screen_) {
        Object3D* builtIn = expRig_->navScreenMesh();
        if (builtIn) {
          expRig_->bindNavScreen(screen_->activeTexture(), screen_->isLive());
          screen_->setExternalHitMesh(builtIn);
          screen_->group->visible = false;
        } else {
          screen_->setExternalHitMesh(nullptr);
          screen_->group->position.set(0.0, 0.0, -2.35);
          screen_->group->visible = true;
        }
      }
      if (expRig_->buildId() != expMirrorBuild_) {
        expMirrorBuild_ = expRig_->buildId();
        for (const std::unique_ptr<Mirror>& m : mirrors) {
          if (!m) continue;
          const bool isLeft = m->spec.name == "left";
          const double side = isLeft ? -1.0 : 1.0;
          std::array<double, 6> b{};
          if (expRig_->mirrorGlassBox(isLeft, b)) {
            const Vector3 c((b[0] + b[3]) * 0.5, (b[1] + b[4]) * 0.5, b[5] + 0.006);
            const double w = std::clamp((b[3] - b[0]) * 0.94, 0.12, 0.26);
            const double h = std::clamp((b[4] - b[1]) * 0.94, 0.18, 0.36);
            m->setCustomBase(c, w, h, mirrorNormal(c, eye, Vector3(side * 0.08, -0.04, 1.0)));
          } else {
            const Vector3 c(side * 1.12, 2.35, -2.78);
            m->setCustomBase(c, 0.20, 0.30, mirrorNormal(c, eye, Vector3(side * 0.08, -0.04, 1.0)));
          }
        }
      }
    }
  } else if (expHidden_) {
    if (expRig_) expRig_->clear();
    eye.copy(baseEye_);
    expMirrorBuild_ = 0;
    for (const std::unique_ptr<Mirror>& m : mirrors) {
      if (!m) continue;
      m->externalGlass = false;
      m->restoreInitialBase();
      if (m->mesh) m->mesh->visible = true;
    }
    if (screen_) {
      screen_->setExternalHitMesh(nullptr);
      screen_->group->position.set(0.0, 0.0, 0.0);
      screen_->group->visible = true;
    }
    for (const ObjectPtr& ch : root->children)
      if (ch && (!expRig_ || ch != expRig_->holder)) ch->visible = true;
    expHidden_ = false;
    const bool want = fleetDetailWanted().count(this) ? fleetDetailWanted()[this] : false;
    if (detail_) detail_->show(want);
    else if (want) setDetail(true);
  }
  for (size_t i = 0; i < 4; i++) {
    Group& w = *wheels_[i];
    // (the physics' wheels are all of one size, and wheelY is where their centres are: the drawn ones,
    // of two sizes, move up and down with them and keep touching the ground)
    w.position.y = at(s.wheelY, i, TRACTOR.wheelRadius) - TRACTOR.wheelRadius + radii_[i];
    // the big wheels turn more slowly for the same speed
    const double spin = at(s.wheelSpin, i, 0) * (TRACTOR.wheelRadius / radii_[i]);
    w.rotation.set(-spin, i < 2 ? -at(s.wheelSteer, i, 0) : 0, 0, Euler::YXZ);
  }
  steering_->rotation.z = -s.steerWheel;
  lamps_.update(s, root.get());
  panelTex_.update(s, now);
  if (detail_) {
    if (expHidden_) detail_->show(false);
    else detail_->update();
  }
}

void PlayerTractor::setDetail(bool on) {
  fleetDetailWanted()[this] = on;
  const bool showNow = on && !expHidden_;
  if (showNow && !detail_ && tractorDetail) detail_ = tractorDetail(TractorParts{root, &wheels_, radii_});
  if (detail_) detail_->show(showNow);
}

// ------------------------------------------------------------------------- the car's trailer

CarTrailerModel::CarTrailerModel() {
  const TrailerSpec& t = CAR_TRAILER;
  Group& g = *group;
  g.name = "car trailer";
  const double hw = t.width / 2;
  const double front = -(t.hitchToAxle - t.bodyFront);
  const double rear = t.length - t.hitchToAxle;
  const double midZ = (front + rear) * 0.5;
  const double hitchY = t.hitch ? t.hitch->height : 0.45;
  const double wallT = 0.04;
  // 3.0.0: Hollow cargo bed with wood deck, 3 fixed drop-sides, and hinged rear tailgate (works both open and with tarp!)
  static MaterialPtr deckMat = lambert({.color = Color(0x6e543c)});
  static MaterialPtr bowMat = lambert({.color = Color(0x9ca4ac)});
  g.add(box(-hw, hw, 0.55, 0.61, front, rear, deckMat));                                         // plywood floor
  g.add(box(-hw, -hw + wallT, 0.61, 0.98, front, rear, TRAILER_PAINT()));                        // left drop-side
  g.add(box(hw - wallT, hw, 0.61, 0.98, front, rear, TRAILER_PAINT()));                          // right drop-side
  g.add(box(-hw + wallT, hw - wallT, 0.61, 0.98, front, front + wallT, TRAILER_PAINT()));        // front headboard
  // Hinged rear tailgate (pivots at bottom edge y=0.61, z=rear)
  tailgatePivot_ = make<Group>();
  tailgatePivot_->name = "trailer tailgate";
  tailgatePivot_->position.set(0, 0.61, rear - wallT * 0.5);
  auto gateMesh = box(-hw + wallT, hw - wallT, 0.0, 0.37, -wallT * 0.5, wallT * 0.5, TRAILER_PAINT());
  tailgatePivot_->add(gateMesh);
  g.add(tailgatePivot_);
  // Removable canopy aluminum bows + 2-part rollable tarp (Full / Partial / Removed)
  tarpBows_ = make<Group>();
  tarpBows_->name = "trailer bows";
  const double bowH = t.height - 0.02;
  for (int i = 0; i < 4; i++) {
    const double bz = front + 0.06 + (rear - front - 0.12) * (static_cast<double>(i) / 3.0);
    tarpBows_->add(box(-hw + 0.02, -hw + 0.05, 0.98, bowH, bz - 0.015, bz + 0.015, bowMat));
    tarpBows_->add(box(hw - 0.05, hw - 0.02, 0.98, bowH, bz - 0.015, bz + 0.015, bowMat));
    tarpBows_->add(box(-hw + 0.02, hw - 0.02, bowH - 0.03, bowH, bz - 0.015, bz + 0.015, bowMat));
  }
  for (const double sx : {-hw + 0.035, 0.0, hw - 0.035})
    tarpBows_->add(box(sx - 0.015, sx + 0.015, bowH - 0.03, bowH, front + 0.04, rear - 0.04, bowMat));
  g.add(tarpBows_);
  tarpFront_ = make<Group>();
  tarpFront_->name = "trailer tarp front";
  tarpFront_->add(box(-hw + 0.01, -hw + 0.03, 0.95, t.height, front + 0.01, midZ, TARP()));
  tarpFront_->add(box(hw - 0.03, hw - 0.01, 0.95, t.height, front + 0.01, midZ, TARP()));
  tarpFront_->add(box(-hw + 0.01, hw - 0.01, t.height - 0.03, t.height, front + 0.01, midZ, TARP()));
  tarpFront_->add(box(-hw + 0.01, hw - 0.01, 0.95, t.height, front + 0.01, front + 0.03, TARP()));
  g.add(tarpFront_);
  tarpRear_ = make<Group>();
  tarpRear_->name = "trailer tarp rear";
  tarpRear_->add(box(-hw + 0.01, -hw + 0.03, 0.95, t.height, midZ, rear - 0.01, TARP()));
  tarpRear_->add(box(hw - 0.03, hw - 0.01, 0.95, t.height, midZ, rear - 0.01, TARP()));
  tarpRear_->add(box(-hw + 0.01, hw - 0.01, t.height - 0.03, t.height, midZ, rear - 0.01, TARP()));
  tarpRear_->add(box(-hw + 0.01, hw - 0.01, 0.95, t.height, rear - 0.03, rear - 0.01, TARP()));
  g.add(tarpRear_);
  g.add(box(-0.6, 0.6, 0.42, 0.55, front - 0.1, rear - 0.2, FRAME()));
  // the drawbar (an A-frame) up to the coupling head
  for (const int side : {-1, 1}) {
    auto bar = box(-0.04, 0.04, hitchY - 0.05, hitchY + 0.05, -t.hitchToAxle + 0.15, front + 0.05, FRAME());
    bar->position.x = side * 0.32;
    bar->rotation.y = side * 0.27;
    g.add(bar);
  }
  g.add(box(-0.07, 0.07, hitchY - 0.06, hitchY + 0.08, -t.hitchToAxle - 0.05, -t.hitchToAxle + 0.3, DARK()));
  // wheels with mudguards
  for (const int side : {-1, 1}) {
    for (const double z : {-t.axleSpread / 2, t.axleSpread / 2}) {
      auto w = wheel(t.wheelRadius, 0.2);
      w->position.set(side * (t.track / 2), t.wheelRadius, z);
      wheels_.push_back(w);
      g.add(w);
    }
    g.add(box(side * (hw - 0.02) - 0.11, side * (hw - 0.02) + 0.11, 0.66, 0.69, -0.85, 0.85, DARK()));
    auto stop = box(side * (hw - 0.22) - 0.1, side * (hw - 0.22) + 0.1, 0.62, 0.74, rear, rear + 0.03, TAIL(), false);
    lamps_.brake.push_back(stop);
    g.add(stop);
    auto ind = box(side * (hw - 0.06) - 0.05, side * (hw - 0.06) + 0.05, 0.62, 0.74, rear, rear + 0.035, OFF(), false);
    lamps_.indicators.push_back({ind, side});
    g.add(ind);
  }
}

CarTrailerModel::~CarTrailerModel() = default;

void CarTrailerModel::setRearOpen(double open) {
  rearOpen_ = std::clamp(open, 0.0, 1.0);
  if (tailgatePivot_) tailgatePivot_->rotation.x = rearOpen_ * (PI * 0.54);
  if (expRig_ && expRig_->active()) expRig_->setRearDoors(rearOpen_);
}

void CarTrailerModel::setTarp(int mode) {
  tarpMode_ = std::clamp(mode, 0, 2);
  if (tarpBows_) tarpBows_->visible = (tarpMode_ != 2);
  if (tarpFront_) tarpFront_->visible = (tarpMode_ != 2);
  if (tarpRear_) tarpRear_->visible = (tarpMode_ == 0);
  if (expRig_ && expRig_->active()) expRig_->setTrailerTarp(tarpMode_);
}

void CarTrailerModel::place(double x, double y, double z, double yaw, double pitch, double wheelSpin, const CarVisualState* s) {
  group->position.set(x, y, z);
  group->rotation.set(pitch, yaw, 0, Euler::YXZ);
  for (const std::shared_ptr<Group>& w : wheels_) w->rotation.x = -wheelSpin;
  if (s) lamps_.update(*s);
  // 3.0.0: when tarp is Partial or Removed, show our hollow open/partial-tarp trailer mesh (unless a dedicated open GLB is available)
  const bool useExp = expvehicle::enabled() && tarpMode_ == 0;
  if (useExp) {
    if (!expRig_) {
      expRig_ = std::make_unique<ExpVehicleRig>();
      group->add(expRig_->holder);
    }
    const bool ok = expRig_->sync("car_trailer", ModelLod::Full, -1);
    if (ok != expHidden_) {
      for (const ObjectPtr& ch : group->children) {
        if (!ch || ch == expRig_->holder) continue;
        ch->visible = !ok;
      }
      expHidden_ = ok;
    }
    if (ok) {
      expRig_->setWheels({}, {wheelSpin, wheelSpin, wheelSpin, wheelSpin});
      expRig_->setRearDoors(rearOpen_);
      expRig_->setTrailerTarp(tarpMode_);
      if (s) expRig_->setLamps(s->lowBeam, s->highBeam, s->braking, s->reversing, s->blinkOn && (s->hazard || s->indicator < 0), s->blinkOn && (s->hazard || s->indicator > 0));
    }
  } else if (expHidden_) {
    if (expRig_) expRig_->clear();
    for (const ObjectPtr& ch : group->children)
      if (ch && (!expRig_ || ch != expRig_->holder)) ch->visible = true;
    expHidden_ = false;
    setTarp(tarpMode_);
  }
}

// --------------------------------------------------------------------------------- the tram's cab

TramCab::TramCab() : VehicleModel(Vector3(0, 2.15, -3.35)), shell_(FRAME()), baseEye_(eye) {
  Group& root = *this->root;
  root.name = "tram cab";
  Shell& sh = shell_;
  const double hw = 1.17;
  const double zf = -4.62;
  const double zb = -2.1;
  const double floor = 0.95;
  const double sill = 1.35;
  const double top = 2.7;
  const double roof = 3.2;
  // (only the lining: the paint outside is the tram's own)
  const auto lining = [&sh](Facing facing, double a0, double a1, double b0, double b1, double at) { sh.group->add(panel(facing, a0, a1, b0, b1, at, sh.lining)); };
  lining("z-", -hw, hw, floor, sill - 0.1, zf);
  lining("z-", -hw, hw, top + 0.1, roof, zf);
  for (const int side : {-1, 1}) {
    const Facing f = side > 0 ? "x+" : "x-";
    lining(f, zf, zb, floor, sill, side * hw);
    lining(f, zf, zb, top, roof, side * hw);
    // the pillars beside the windscreen
    lining("z-", side * hw, side * (hw - 0.12), sill - 0.1, top + 0.1, zf);
  }
  lining("y+", -hw, hw, zf, zb, roof);
  lining("y-", -hw, hw, zf, zb, floor);
  // the wall behind the driver, with the door to the passengers
  lining("z+", -hw, -0.4, floor, roof, zb);
  lining("z+", 0.4, hw, floor, roof, zb);
  lining("z+", -0.4, 0.4, 2.2, roof, zb);
  root.add(sh.group);
  const MaterialPtr& fit = sh.fittings;
  // the desk across the cab, the instruments on it, the controller on its left
  root.add(box(-0.95, 0.95, floor, 1.62, zf + 0.05, zf + 0.62, fit, false));
  dial(root, desk_.texture, Vector3(0.18, 1.7, zf + 0.5), 0.42, 0.7);
  handle_->position.set(-0.55, 1.62, zf + 0.42);
  auto stick = box(-0.025, 0.025, 0, 0.2, -0.025, 0.025, DARK(), false);
  auto knob = box(-0.05, 0.05, 0.2, 0.26, -0.04, 0.04, fit, false);
  handle_->add(stick, knob);
  root.add(handle_);
  // the seat
  root.add(box(-0.28, 0.28, floor + 0.55, floor + 0.68, zf + 1.05, zf + 1.6, fit, false));
  root.add(box(-0.28, 0.28, floor + 0.68, floor + 1.45, zf + 1.52, zf + 1.66, fit, false));
  // the screen with the map, on the desk right of the instruments
  screen_ = std::make_unique<NavScreen>(0.26);
  const Vector3 mount(0.6, 1.62, zf + 0.46);
  screen_->place(root, Vector3(0.6, 1.8, zf + 0.42), eye, &mount);
  navScreen = screen_.get();
}

void TramCab::setCabinOpacity(double opacity) { shell_.setOpacity(opacity); }

void TramCab::setLever(double lever) { handle_->rotation.x = -lever * 0.55; }

void TramCab::update(const CarVisualState&, double, double now) { desk_.update(deskState_, now); }

void TramCab::syncExperimentalRig(ExpVehicleRig* tramRig) {
  const bool on = expvehicle::enabled() && tramRig && tramRig->active();
  if (on) {
    // 2.7.3: Hide ALL procedural grey TramCab shell/desk/seat/handle geometry so NOTHING protrudes
    // outside the native 3D tram in 3rd-person, and seat the driver inside `tram_ngt6c`'s real `Cab_A_Root`!
    for (const ObjectPtr& ch : root->children) {
      if (ch && ch->name != "cabin:crew") ch->visible = false;
    }
    eye.set(0.0, 1.88, -3.55);
    tramRig->bindCluster(desk_.texture);
    if (screen_) {
      Object3D* builtIn = tramRig->navScreenMesh();
      if (builtIn) {
        tramRig->bindNavScreen(screen_->activeTexture(), screen_->isLive());
        screen_->setExternalHitMesh(builtIn);
      } else {
        screen_->setExternalHitMesh(nullptr);
      }
    }
    expCabActive_ = true;
  } else if (expCabActive_) {
    for (const ObjectPtr& ch : root->children) {
      if (ch) ch->visible = true;
    }
    eye.copy(baseEye_);
    if (screen_) screen_->setExternalHitMesh(nullptr);
    expCabActive_ = false;
  }
}

}  // namespace fs
