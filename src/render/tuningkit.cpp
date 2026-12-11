// SPDX-License-Identifier: AGPL-3.0-only
#include "render/tuningkit.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "engine/geometries.h"
#include "render/car.h"

namespace fs {

TuningKitRig::TuningKitRig() { root->name = "tuning:kit"; }

TuningKitRig::~TuningKitRig() {
  if (car_) car_->root->remove(root);
}

void TuningKitRig::apply(PlayerCar* car, const TuningSpec& spec) {
  if (car_ && car_ != car) {
    car_->root->remove(root);
    for (const auto& w : car_->exterior.wheels)
      if (w) w->visible = true;
  }
  car_ = car;
  spec_ = spec;
  root->clear();
  sportWheels_.clear();
  activeParts_ = 0;
  if (!car_) return;

  // Ensure root is attached to PlayerCar::root
  bool attached = false;
  for (const ObjectPtr& ch : car_->root->children)
    if (ch == root) attached = true;
  if (!attached) car_->root->add(root);

  const CarDims& d = car_->exterior.dims;
  const double hl = d.length * 0.5;
  const double hw = d.width * 0.5;
  const double wb = d.wheelbase;
  const double track = d.track;
  const double wr = d.wheelRadius;
  const int bodyHex = spec.paint >= 0 ? spec.paint : car_->exterior.paint->color.getHex();
  if (spec.paint >= 0) car_->exterior.setPaint(spec.paint);

  static MaterialPtr carbon = phong({.color = Color(0x1e2024), .specular = Color(0x4a5058), .shininess = 48});
  static MaterialPtr chrome = phong({.color = Color(0xd2d8de), .specular = Color(0xffffff), .shininess = 90});
  static MaterialPtr darkInner = lambert({.color = Color(0x0d0e10)});
  static MaterialPtr gunmetal = phong({.color = Color(0x525862), .specular = Color(0xc8d0d8), .shininess = 72});
  static MaterialPtr tyreMat = lambert({.color = Color(0x1b1d20)});
  static MaterialPtr caliperRed = phong({.color = Color(0xd62424), .specular = Color(0xff7777), .shininess = 50});
  MaterialPtr bodyMat = phong({.color = Color(bodyHex), .specular = Color(0x555b62), .shininess = 38});

  // 1. Rear Spoiler (Trunk lip or tall GT Wing)
  if (spec.spoiler == "lip") {
    auto lip = make<Mesh>(boxGeometry(d.width * 0.80, 0.055, 0.14), bodyMat);
    lip->name = "tuning:spoiler_lip";
    lip->position.set(0, d.height * 0.66, hl - 0.12);
    lip->rotation.x = 0.22;
    lip->castShadow = true;
    root->add(lip);
    activeParts_++;
  } else if (spec.spoiler == "gt_wing") {
    auto wingGrp = make<Group>();
    wingGrp->name = "tuning:spoiler_gt";
    const double deckY = d.height * 0.66;
    const double wingZ = hl - 0.14;
    const double wingH = 0.26;
    auto blade = make<Mesh>(boxGeometry(d.width * 0.96, 0.036, 0.26), carbon);
    blade->position.set(0, deckY + wingH, wingZ + 0.04);
    blade->rotation.x = 0.12;
    blade->castShadow = true;
    wingGrp->add(blade);
    for (const double sx : {-0.38, 0.38}) {
      auto strut = make<Mesh>(boxGeometry(0.024, wingH, 0.14), carbon);
      strut->position.set(sx * d.width * 0.5, deckY + wingH * 0.5, wingZ);
      strut->rotation.x = -0.18;
      wingGrp->add(strut);
    }
    for (const double sx : {-1.0, 1.0}) {
      auto endPlate = make<Mesh>(boxGeometry(0.018, 0.14, 0.32), carbon);
      endPlate->position.set(sx * d.width * 0.48, deckY + wingH, wingZ + 0.04);
      wingGrp->add(endPlate);
    }
    root->add(wingGrp);
    activeParts_++;
  }

  // 2. Widebody Fender Flares + Side Skirts + Front Chin Splitter
  if (spec.widebody) {
    auto wbGrp = make<Group>();
    wbGrp->name = "tuning:widebody";
    const double flareW = 0.085;
    for (int i = 0; i < 4; i++) {
      const double sx = (i % 2 == 0) ? -1.0 : 1.0;
      const double sz = (i < 2) ? -wb * 0.5 : wb * 0.5;
      // Sculpted arch flare ring around each wheel well
      auto arch = make<Mesh>(torusGeometry(wr + 0.08, 0.055, 8, 18, PI), bodyMat);
      arch->position.set(sx * (hw + flareW * 0.38), wr + 0.03, sz);
      arch->rotation.y = PI * 0.5;
      arch->castShadow = true;
      wbGrp->add(arch);
    }
    // Lower aero side skirts
    for (const double sx : {-1.0, 1.0}) {
      auto skirt = make<Mesh>(boxGeometry(flareW * 1.1, 0.10, wb - wr * 1.6), carbon);
      skirt->position.set(sx * (hw + flareW * 0.35), 0.20, 0.0);
      wbGrp->add(skirt);
    }
    // Front chin splitter lip
    auto splitter = make<Mesh>(boxGeometry(d.width + flareW * 1.4, 0.035, 0.24), carbon);
    splitter->position.set(0, 0.19, -hl - 0.06);
    wbGrp->add(splitter);
    root->add(wbGrp);
    activeParts_++;
  }

  // 3. Rear Venturi Diffuser with 5 vertical aero fins
  if (spec.diffuser) {
    auto difGrp = make<Group>();
    difGrp->name = "tuning:diffuser";
    auto tray = make<Mesh>(boxGeometry(d.width * 0.78, 0.13, 0.22), carbon);
    tray->position.set(0, 0.24, hl - 0.14);
    difGrp->add(tray);
    for (int f = -2; f <= 2; f++) {
      auto fin = make<Mesh>(boxGeometry(0.022, 0.14, 0.26), carbon);
      fin->position.set(f * (d.width * 0.14), 0.22, hl - 0.09);
      fin->rotation.x = 0.18;
      difGrp->add(fin);
    }
    root->add(difGrp);
    activeParts_++;
  }

  // 4. Large Sport Exhaust (big cannon single / dual sport / authentic Passat W8 quad chrome)
  if (spec.exhaust != "stock") {
    auto exhGrp = make<Group>();
    exhGrp->name = "tuning:exhaust_" + spec.exhaust;
    auto addTip = [&](double x, double rOuter) {
      auto pipe = make<Mesh>(cylinderGeometry(rOuter, rOuter, 0.26, 14)->rotateX(PI * 0.5).shared_from_this(), chrome);
      pipe->position.set(x, 0.23, hl - 0.08);
      auto bore = make<Mesh>(cylinderGeometry(rOuter * 0.78, rOuter * 0.78, 0.02, 12)->rotateX(PI * 0.5).shared_from_this(), darkInner);
      bore->position.set(x, 0.23, hl + 0.045);
      exhGrp->add(pipe, bore);
    };
    if (spec.exhaust == "big_single") {
      addTip(-hw * 0.58, 0.064);  // large 128 mm sport cannon
    } else if (spec.exhaust == "dual_sport") {
      addTip(-hw * 0.62, 0.052);
      addTip(hw * 0.62, 0.052);
    } else if (spec.exhaust == "quad_w8") {
      // Iconic VW Passat B5 GP W8 quad twin-double chrome exhaust
      addTip(-hw * 0.66, 0.042);
      addTip(-hw * 0.54, 0.042);
      addTip(hw * 0.54, 0.042);
      addTip(hw * 0.66, 0.042);
    }
    root->add(exhGrp);
    activeParts_++;
  }

  // 5. Low-Profile 18" Deep-Dish Sport Wheels + Red Performance Brake Calipers
  if (spec.lowProfile) {
    const double widen = spec.widebody ? 0.065 : 0.015;
    const double rimR = wr * 0.78;  // large alloy rim, thin low-profile sidewall!
    const double wWidth = 0.255;
    for (int i = 0; i < 4; i++) {
      const double sx = (i % 2 == 0) ? -1.0 : 1.0;
      const double sz = (i < 2) ? -wb * 0.5 : wb * 0.5;
      wheelRestX_[static_cast<size_t>(i)] = sx * (track * 0.5 + widen);
      wheelRestZ_[static_cast<size_t>(i)] = sz;

      auto wg = make<Group>();
      wg->name = "tuning:sportWheel_" + std::to_string(i);
      wg->position.set(wheelRestX_[static_cast<size_t>(i)], wr, sz);

      auto tyre = make<Mesh>(cylinderGeometry(wr, wr, wWidth, 24)->rotateZ(PI * 0.5).shared_from_this(), tyreMat);
      auto barrel = make<Mesh>(cylinderGeometry(rimR, rimR, wWidth * 0.92, 20)->rotateZ(PI * 0.5).shared_from_this(), gunmetal);
      auto lipRing = make<Mesh>(torusGeometry(rimR, 0.014, 8, 24)->rotateY(PI * 0.5).shared_from_this(), chrome);
      lipRing->position.x = sx * (wWidth * 0.46);
      wg->add(tyre, barrel, lipRing);
      // 7-spoke Y-alloy face
      for (int sp = 0; sp < 7; sp++) {
        const double a = (static_cast<double>(sp) / 7.0) * 2.0 * PI;
        auto spoke = make<Mesh>(boxGeometry(0.022, rimR * 0.88, 0.028), gunmetal);
        spoke->position.set(sx * (wWidth * 0.36), std::sin(a) * rimR * 0.44, std::cos(a) * rimR * 0.44);
        spoke->rotation.x = -a;
        wg->add(spoke);
      }
      // Red performance brake caliper visible inside the rim
      auto cal = make<Mesh>(boxGeometry(0.06, 0.14, 0.09), caliperRed);
      cal->position.set(sx * 0.04, 0.04, (i < 2 ? 0.12 : -0.12));
      wg->add(cal);

      root->add(wg);
      sportWheels_.push_back(wg);
    }
    activeParts_++;
  }

  // Visual coilover drop applied subtly to tuning body attachments (wheel heights stay grounded!)
  const double dropY = std::clamp(spec.rideHeightMm, -50.0, 30.0) * 0.001;
  if (std::abs(dropY) > 0.001) {
    for (const ObjectPtr& ch : root->children) {
      if (ch && ch->name.rfind("tuning:sportWheel_", 0) != 0) ch->position.y += dropY;
    }
    activeParts_++;
  }
}

void TuningKitRig::update(const CarVisualState& s) {
  if (!car_ || sportWheels_.size() != 4) return;
  const double wr = car_->exterior.dims.wheelRadius;
  for (size_t i = 0; i < 4; i++) {
    auto& wg = sportWheels_[i];
    if (!wg) continue;
    const double wy = i < s.wheelY.size() ? s.wheelY[i] : wr;
    const double ws = i < s.wheelSteer.size() ? s.wheelSteer[i] : 0.0;
    const double wspin = i < s.wheelSpin.size() ? s.wheelSpin[i] : 0.0;
    wg->position.set(wheelRestX_[i], wy, wheelRestZ_[i]);
    wg->rotation.set(-wspin, i < 2 ? -ws : 0.0, 0.0, Euler::YXZ);
    // Keep stock procedural wheel hidden when sport alloys are active (unless stock wheel is hidden by detachment!)
    if (i < car_->exterior.wheels.size() && car_->exterior.wheels[i]) {
      wg->visible = car_->exterior.wheels[i]->visible;
    }
  }
}

}  // namespace fs
