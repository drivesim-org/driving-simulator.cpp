// SPDX-License-Identifier: AGPL-3.0-only
#include "render/tuningkit.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "engine/geometries.h"
#include "platform/canvas.h"
#include "render/car.h"
#include "render/expvehicle.h"
#include "render/skinmat.h"

namespace fs {

namespace {

/** Процедурная текстура диагонального плетения карбона 2x2 twill (64x64). */
TexturePtr carbonTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  Canvas cv(64, 64);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#15171b");
  g.fillRect(0, 0, 64, 64);
  for (int y = 0; y < 64; y += 8) {
    for (int x = 0; x < 64; x += 8) {
      const int phase = ((x / 8) + (y / 8)) & 3;
      if (phase == 0 || phase == 1) {
        g.fillStyle("#2a2f36");
        g.fillRect(x, y, 7, 3);
        g.fillStyle("#1f2329");
        g.fillRect(x, y + 4, 7, 3);
      } else {
        g.fillStyle("#23272e");
        g.fillRect(x, y, 3, 7);
        g.fillStyle("#313740");
        g.fillRect(x + 4, y, 3, 7);
      }
    }
  }
  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->wrapS = tex->wrapT = Wrapping::Repeat;
  tex->anisotropy = 4;
  return tex;
}

/** Процедурная текстура перфорированного тормозного диска с вентиляционными слотами. */
TexturePtr brakeRotorTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 128;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#7d858f");
  g.fillRect(0, 0, S, S);
  const double cx = S * 0.5, cy = S * 0.5;
  // Концентрические следы притирки колодок
  g.strokeStyle("rgba(230,236,242,0.35)");
  g.lineWidth(1.2);
  for (int r = 24; r <= 58; r += 4) {
    g.beginPath();
    g.arc(cx, cy, r, 0, PI * 2.0);
    g.stroke();
  }
  // Центральная ступица (тёмная сталь)
  g.fillStyle("#343940");
  g.beginPath();
  g.arc(cx, cy, 22.0, 0, PI * 2.0);
  g.fill();
  // Перфорация (отверстия сверления по спиральным лучам)
  g.fillStyle("#181b20");
  for (int arm = 0; arm < 10; arm++) {
    const double baseA = (static_cast<double>(arm) / 10.0) * PI * 2.0;
    for (int k = 0; k < 4; k++) {
      const double rad = 28.0 + k * 8.5;
      const double a = baseA + k * 0.11;
      g.beginPath();
      g.arc(cx + std::cos(a) * rad, cy + std::sin(a) * rad, 2.1, 0, PI * 2.0);
      g.fill();
    }
  }
  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->anisotropy = 4;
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

}  // namespace

TuningKitRig::TuningKitRig() { root->name = "tuning:kit"; }

TuningKitRig::~TuningKitRig() {
  if (car_) {
    restoreCarState(car_);
    car_->root->remove(root);
  }
}

void TuningKitRig::restoreCarState(PlayerCar* target) {
  if (!target) return;
  if (ExpVehicleRig* rig = target->exterior.expRig()) {
    rig->setHideWheels(false);
    rig->setBodyRideOffset(0.0);
  }
  target->exterior.group->position.y = 0.0;
  target->cockpit->position.y = 0.0;
  const bool showProcWheels = !target->exterior.experimentalActive() && !target->exterior.primitive();
  for (const auto& w : target->exterior.wheels) {
    if (w) w->visible = showProcWheels;
  }
}

void TuningKitRig::apply(PlayerCar* car, const TuningSpec& spec) {
  if (car_ && car_ != car) {
    restoreCarState(car_);
    car_->root->remove(root);
  }
  car_ = car;
  spec_ = spec;
  rebuild();
}

void TuningKitRig::rebuild() {
  root->clear();
  sportWheels_.clear();
  sportWheelSpinners_.clear();
  activeParts_ = 0;
  if (!car_) return;

  // Убеждаемся, что контейнер тюнинга прикреплён к PlayerCar::root.
  bool attached = false;
  for (const ObjectPtr& ch : car_->root->children)
    if (ch == root) attached = true;
  if (!attached) car_->root->add(root);

  ExpVehicleRig* rig = car_->exterior.expRig();
  const bool expActive = car_->exterior.experimentalActive() && rig != nullptr;
  builtForExp_ = expActive;
  builtExpBuildId_ = expActive ? rig->buildId() : 0;

  const CarDims& d = car_->exterior.dims;
  const CarShell& sh = car_->exterior.shell;

  // Считываем реальные габариты GLB (если активна 3D-модель Blender) либо процедурной оболочки.
  Vector3 bMin, bMax;
  const bool hasGlbBounds = expActive && rig->localBounds(bMin, bMax);
  const double width = hasGlbBounds ? std::max(1.35, bMax.x - bMin.x) : d.width;
  const double hw = width * 0.5;
  const double minY = hasGlbBounds ? bMin.y : 0.0;
  // Ограничиваем высоту кузова по паспортной высоте, чтобы знак FAHRSCHULE на крыше не задирал спойлер вверх.
  const double bodyH = hasGlbBounds ? std::min(bMax.y - bMin.y, d.height * 1.04) : d.height;
  const double zFront = hasGlbBounds ? bMin.z : sh.zFront;
  const double zRear = hasGlbBounds ? bMax.z : sh.zRear;
  const double length = std::max(2.6, zRear - zFront);

  // Реальные координаты 4 колёс и радиусы шин из GLB (или процедурные оси).
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    Vector3 wp;
    double wr = d.wheelRadius;
    if (expActive && rig->wheelLocalPos(i, wp, wr)) {
      wheelRestX_[idx] = wp.x;
      wheelRestZ_[idx] = wp.z;
      wheelRestR_[idx] = wr;
    } else {
      const double sx = (i % 2 == 0) ? -1.0 : 1.0;
      wheelRestX_[idx] = sx * (d.track * 0.5);
      wheelRestZ_[idx] = (i < 2) ? sh.zAxleF : sh.zAxleR;
      wheelRestR_[idx] = d.wheelRadius;
    }
  }
  const double wb = std::max(1.8, wheelRestZ_[2] - wheelRestZ_[0]);
  const double wrAvg = 0.5 * (wheelRestR_[0] + wheelRestR_[2]);

  // Применяем и сохраняем кастомную окраску кузова (в том числе на свежезагруженный GLB).
  const int bodyHex = spec_.paint >= 0 ? spec_.paint : car_->exterior.paint->color.getHex();
  if (spec_.paint >= 0) car_->exterior.setPaint(spec_.paint);

  static MaterialPtr carbon = makePbrMat(0xdce2e8, 0.24, 0.12, carbonTexture());
  static MaterialPtr chrome = makePbrMat(0xe8edf2, 0.08, 0.96);
  static MaterialPtr darkInner = lambert({.color = Color(0x0b0c0e)});
  static MaterialPtr barrelDark = makePbrMat(0x282d35, 0.30, 0.82, nullptr, Side::Double);
  static MaterialPtr alloySilver = makePbrMat(0xd2d8e0, 0.18, 0.90);
  static MaterialPtr rotorMat = makePbrMat(0xd8e0e8, 0.24, 0.92, brakeRotorTexture(), Side::Double);
  static MaterialPtr rotorEdgeMat = makePbrMat(0x7c848e, 0.34, 0.85);
  static MaterialPtr tyreMat = lambert({.color = Color(0x1a1c20), .side = Side::Double});
  static MaterialPtr caliperRed = makePbrMat(0xe02222, 0.24, 0.22);
  MaterialPtr bodyMat = makePbrMat(bodyHex, 0.16, 0.08);

  // Определяем тип кузова: седан (Passat, Bora, A4, E39) vs хэтчбек/универсал (Golf IV, Polo, Avant),
  // чтобы задний спойлер никогда не прорезал крышу или заднее стекло.
  const bool hasTrunkLid = expActive && rig->node("Trunk_Lid_Pivot") != nullptr;
  const bool hasTailgate = expActive && rig->node("Tailgate_Pivot") != nullptr;
  const bool isSaloon = hasTrunkLid || (!hasTailgate && d.tail == 2);
  const bool isWagon = (d.tail == 1);

  // 1. Задний спойлер (лип-спойлер или карбоновое GT-антикрыло с учётом типа кузова)
  if (spec_.spoiler == "lip") {
    const double lipW = isSaloon ? (width * 0.78) : (width * 0.70);
    const double lipY = isSaloon ? (minY + bodyH * 0.640) : (minY + bodyH * 0.965);
    const double lipZ = isSaloon ? (zRear - 0.16) : (isWagon ? (zRear - 0.22) : (zRear - 0.34));
    auto lip = make<Mesh>(boxGeometry(lipW, 0.052, 0.14), bodyMat);
    lip->name = "tuning:spoiler_lip";
    lip->position.set(0, lipY, lipZ);
    lip->rotation.x = isSaloon ? 0.22 : 0.12;
    lip->castShadow = true;
    root->add(lip);
    activeParts_++;
  } else if (spec_.spoiler == "gt_wing") {
    auto wingGrp = make<Group>();
    wingGrp->name = "tuning:spoiler_gt";
    const double deckY = isSaloon ? (minY + bodyH * 0.635) : (minY + bodyH * 0.960);
    const double wingZ = isSaloon ? (zRear - 0.20) : (isWagon ? (zRear - 0.24) : (zRear - 0.35));
    const double wingH = isSaloon ? 0.19 : 0.11;
    const double bladeW = isSaloon ? (width * 0.92) : (width * 0.84);
    auto blade = make<Mesh>(boxGeometry(bladeW, 0.030, 0.22), carbon);
    blade->position.set(0, deckY + wingH, wingZ + 0.04);
    blade->rotation.x = 0.11;
    blade->castShadow = true;
    wingGrp->add(blade);
    for (const double sx : {-0.32, 0.32}) {
      auto strut = make<Mesh>(boxGeometry(0.022, wingH + 0.03, 0.12), carbon);
      strut->position.set(sx * width * 0.5, deckY + wingH * 0.5 - 0.01, wingZ);
      strut->rotation.x = -0.16;
      wingGrp->add(strut);
    }
    for (const double sx : {-1.0, 1.0}) {
      auto endPlate = make<Mesh>(boxGeometry(0.016, 0.120, 0.27), carbon);
      endPlate->position.set(sx * bladeW * 0.5, deckY + wingH, wingZ + 0.04);
      wingGrp->add(endPlate);
    }
    root->add(wingGrp);
    activeParts_++;
  }

  // 2. Расширители арок (widebody) + пороги + передний карбоновый сплиттер вплотную к панелям кузова
  if (spec_.widebody) {
    auto wbGrp = make<Group>();
    wbGrp->name = "tuning:widebody";
    const double flareW = 0.072;
    for (int i = 0; i < 4; i++) {
      const size_t idx = static_cast<size_t>(i);
      const double sx = (i % 2 == 0) ? -1.0 : 1.0;
      const double wr = wheelRestR_[idx];
      auto arch = make<Mesh>(torusGeometry(wr + 0.064, 0.046, 10, 22, PI), bodyMat);
      arch->position.set(sx * (hw - 0.028), minY + wr + 0.015, wheelRestZ_[idx]);
      arch->rotation.y = PI * 0.5;
      arch->castShadow = true;
      wbGrp->add(arch);
    }
    // Пороги строго между передней и задней колёсными арками, вплотную к нижнему канту дверей
    const double skirtZ0 = wheelRestZ_[0] + wheelRestR_[0] + 0.08;
    const double skirtZ1 = wheelRestZ_[2] - wheelRestR_[2] - 0.08;
    const double skirtLen = std::max(0.8, skirtZ1 - skirtZ0);
    const double skirtMidZ = 0.5 * (skirtZ0 + skirtZ1);
    for (const double sx : {-1.0, 1.0}) {
      auto skirt = make<Mesh>(boxGeometry(0.115, 0.082, skirtLen), carbon);
      skirt->position.set(sx * (hw - 0.036), minY + 0.165, skirtMidZ);
      wbGrp->add(skirt);
    }
    // Передний карбоновый сплиттер: задняя часть утоплена под нижнюю губу бампера, передняя аккуратно выступает на ~4 см
    auto splitter = make<Mesh>(boxGeometry(width * 0.88, 0.026, 0.30), carbon);
    splitter->position.set(0, minY + 0.155, zFront + 0.19);
    wbGrp->add(splitter);
    for (const double sx : {-1.0, 1.0}) {
      auto rod = make<Mesh>(cylinderGeometry(0.005, 0.005, 0.11, 8), chrome);
      rod->position.set(sx * width * 0.22, minY + 0.21, zFront + 0.04);
      rod->rotation.x = 0.32;
      wbGrp->add(rod);
    }
    root->add(wbGrp);
    activeParts_++;
    (void)flareW;
  }

  // 3. Задний диффузор Вентури с 5 вертикальными рёбрами (интегрирован в нижнюю юбку заднего бампера)
  if (spec_.diffuser) {
    auto difGrp = make<Group>();
    difGrp->name = "tuning:diffuser";
    auto tray = make<Mesh>(boxGeometry(width * 0.62, 0.105, 0.26), carbon);
    tray->position.set(0, minY + 0.205, zRear - 0.25);
    difGrp->add(tray);
    for (int f = -2; f <= 2; f++) {
      auto fin = make<Mesh>(boxGeometry(0.016, 0.105, 0.22), carbon);
      fin->position.set(f * (width * 0.105), minY + 0.200, zRear - 0.21);
      fin->rotation.x = 0.16;
      difGrp->add(fin);
    }
    root->add(difGrp);
    activeParts_++;
  }

  // 4. Спортивный выхлоп из PBR-хрома (big_single / dual_sport / Passat W8 quad_w8) заподлицо с бампером
  if (spec_.exhaust != "stock") {
    auto exhGrp = make<Group>();
    exhGrp->name = "tuning:exhaust_" + spec_.exhaust;
    auto addTip = [&](double x, double rOuter) {
      auto pipe = make<Mesh>(cylinderGeometry(rOuter, rOuter, 0.26, 16)->rotateX(PI * 0.5).shared_from_this(), chrome);
      pipe->position.set(x, minY + 0.205, zRear - 0.20);
      auto bore = make<Mesh>(cylinderGeometry(rOuter * 0.78, rOuter * 0.78, 0.014, 12)->rotateX(PI * 0.5).shared_from_this(), darkInner);
      bore->position.set(x, minY + 0.205, zRear - 0.068);
      exhGrp->add(pipe, bore);
    };
    if (spec_.exhaust == "big_single") {
      addTip(-hw * 0.44, 0.054);
    } else if (spec_.exhaust == "dual_sport") {
      addTip(-hw * 0.46, 0.044);
      addTip(hw * 0.46, 0.044);
    } else if (spec_.exhaust == "quad_w8") {
      // Фирменный четырёхтрубный хромированный выхлоп VW Passat B5 GP W8
      addTip(-hw * 0.50, 0.036);
      addTip(-hw * 0.39, 0.036);
      addTip(hw * 0.39, 0.036);
      addTip(hw * 0.50, 0.036);
    }
    root->add(exhGrp);
    activeParts_++;
  }

  // 5. 18" низкопрофильные спортивные диски (полый профиль шины + 7 сдвоенных спиц + перфорированный тормозной диск + красный суппорт)
  if (spec_.lowProfile) {
    const double widen = spec_.widebody ? 0.042 : 0.012;
    const double wWidth = 0.240;
    for (int i = 0; i < 4; i++) {
      const size_t idx = static_cast<size_t>(i);
      const double sx = (i % 2 == 0) ? -1.0 : 1.0;
      const double wr = wheelRestR_[idx];
      const double rimR = wr * 0.78;
      const double rotorR = rimR * 0.76;
      wheelRestX_[idx] = wheelRestX_[idx] + sx * widen;

      auto steerGrp = make<Group>();
      steerGrp->name = "tuning:sportWheel_" + std::to_string(i);
      steerGrp->position.set(wheelRestX_[idx], wr, wheelRestZ_[idx]);

      // Неподвижный относительно вращения колеса красный 6-поршневой суппорт (виден сквозь открытые спицы)
      auto cal = make<Mesh>(boxGeometry(0.054, 0.145, 0.088), caliperRed);
      cal->position.set(sx * 0.056, 0.025, (i < 2 ? 0.130 : -0.130));
      steerGrp->add(cal);

      // Вращающийся узел колеса: полая шина с боковинами, открытый обод, хромированная полка, 7 Y-пар спиц и перфорированный диск
      auto spinGrp = make<Group>();
      spinGrp->name = "tuning:sportWheelSpin_" + std::to_string(i);
      auto tyreTread = make<Mesh>(cylinderGeometry(wr, wr, wWidth, 28, 1, true)->rotateZ(PI * 0.5).shared_from_this(), tyreMat);
      tyreTread->castShadow = true;
      auto sideOuter = make<Mesh>(ringGeometry(rimR, wr, 28)->rotateY(PI * 0.5).shared_from_this(), tyreMat);
      sideOuter->position.x = sx * (wWidth * 0.495);
      auto sideInner = make<Mesh>(ringGeometry(rimR, wr, 28)->rotateY(PI * 0.5).shared_from_this(), tyreMat);
      sideInner->position.x = -sx * (wWidth * 0.495);

      auto barrel = make<Mesh>(cylinderGeometry(rimR, rimR, wWidth * 0.92, 24, 1, true)->rotateZ(PI * 0.5).shared_from_this(), barrelDark);
      auto lipRing = make<Mesh>(torusGeometry(rimR, 0.014, 10, 28)->rotateY(PI * 0.5).shared_from_this(), chrome);
      lipRing->position.x = sx * (wWidth * 0.465);
      auto hubRing = make<Mesh>(cylinderGeometry(0.054, 0.058, 0.036, 16)->rotateZ(PI * 0.5).shared_from_this(), alloySilver);
      hubRing->position.x = sx * (wWidth * 0.34);
      auto centerCap = make<Mesh>(cylinderGeometry(0.030, 0.030, 0.042, 14)->rotateZ(PI * 0.5).shared_from_this(), chrome);
      centerCap->position.x = sx * (wWidth * 0.355);

      // Перфорированный тормозной диск (лицевая грань с радиальным UV сверления + толщина диска)
      auto rotorFace = make<Mesh>(circleGeometry(rotorR, 28)->rotateY(sx > 0 ? PI * 0.5 : -PI * 0.5).shared_from_this(), rotorMat);
      rotorFace->position.x = sx * 0.044;
      auto rotorBody = make<Mesh>(cylinderGeometry(rotorR, rotorR, 0.022, 24)->rotateZ(PI * 0.5).shared_from_this(), rotorEdgeMat);
      rotorBody->position.x = sx * 0.030;
      spinGrp->add(tyreTread, sideOuter, sideInner, barrel, lipRing, hubRing, centerCap, rotorFace, rotorBody);

      // 7 сдвоенных радиальных спортивных спиц от ступицы до хромированной полки обода
      const double spokeLen = rimR * 0.84;
      for (int sp = 0; sp < 7; sp++) {
        const double a = (static_cast<double>(sp) / 7.0) * 2.0 * PI;
        for (const double pairOff : {-0.12, 0.12}) {
          const double sa = a + pairOff;
          auto spoke = make<Mesh>(boxGeometry(0.018, spokeLen, 0.015), alloySilver);
          spoke->position.set(sx * (wWidth * 0.39), std::cos(sa) * (rimR * 0.53), std::sin(sa) * (rimR * 0.53));
          spoke->rotation.x = sa;
          spinGrp->add(spoke);
        }
      }

      steerGrp->add(spinGrp);
      root->add(steerGrp);
      sportWheels_.push_back(steerGrp);
      sportWheelSpinners_.push_back(spinGrp);
    }
    if (rig) rig->setHideWheels(true);
    for (const auto& w : car_->exterior.wheels)
      if (w) w->visible = false;
    activeParts_++;
  } else {
    if (rig) rig->setHideWheels(false);
    const bool showProcWheels = !expActive && !car_->exterior.primitive();
    for (const auto& w : car_->exterior.wheels)
      if (w) w->visible = showProcWheels;
  }

  // 6. Реальное занижение кузова койловерами (колёса остаются на дороге)
  const double dropY = std::clamp(spec_.rideHeightMm, -50.0, 30.0) * 0.001;
  if (expActive && rig) {
    rig->setBodyRideOffset(dropY);
    car_->exterior.group->position.y = 0.0;
    car_->cockpit->position.y = 0.0;
  } else {
    if (rig) rig->setBodyRideOffset(0.0);
    car_->exterior.group->position.y = dropY;
    car_->cockpit->position.y = dropY;
  }
  if (std::abs(dropY) > 0.001) {
    for (const ObjectPtr& ch : root->children) {
      if (ch && ch->name.rfind("tuning:sportWheel_", 0) != 0) ch->position.y += dropY;
    }
    activeParts_++;
  }
  (void)length;
  (void)wb;
  (void)wrAvg;
}

void TuningKitRig::update(const CarVisualState& s) {
  if (!car_) return;
  ExpVehicleRig* rig = car_->exterior.expRig();
  const bool expNow = car_->exterior.experimentalActive() && rig != nullptr;
  const uint64_t bidNow = expNow ? rig->buildId() : 0;

  // Если GLB подгрузился лениво уже после apply(), автоматически перепривязываем тюнинг, колёса, клиренс и окраску.
  if (expNow != builtForExp_ || bidNow != builtExpBuildId_) {
    rebuild();
    rig = car_->exterior.expRig();
  }

  // Поддерживаем пользовательскую окраску, если её сбросила переинициализация.
  if (spec_.paint >= 0 && expNow && rig) {
    rig->setPaint(spec_.paint);
  }

  if (!spec_.lowProfile || sportWheels_.size() != 4 || sportWheelSpinners_.size() != 4) return;
  if (rig) rig->setHideWheels(true);

  for (size_t i = 0; i < 4; i++) {
    auto& steerGrp = sportWheels_[i];
    auto& spinGrp = sportWheelSpinners_[i];
    if (!steerGrp || !spinGrp) continue;
    const double wy = i < s.wheelY.size() ? s.wheelY[i] : wheelRestR_[i];
    const double ws = i < s.wheelSteer.size() ? s.wheelSteer[i] : 0.0;
    const double wspin = i < s.wheelSpin.size() ? s.wheelSpin[i] : 0.0;

    // Учитываем отрыв и развал погнутого колеса из ExpVehicleRig / процедурной подвески.
    const bool detached = rig ? rig->wheelDetached(static_cast<int>(i)) : false;
    double camber = rig ? rig->wheelCamber(static_cast<int>(i)) : 0.0;
    if (!expNow && i < car_->exterior.wheels.size() && car_->exterior.wheels[i]) {
      camber = car_->exterior.wheels[i]->rotation.z;
      car_->exterior.wheels[i]->visible = false;
    }

    steerGrp->position.set(wheelRestX_[i], wy, wheelRestZ_[i]);
    steerGrp->rotation.set(0.0, i < 2 ? -ws : 0.0, camber, Euler::YXZ);
    spinGrp->rotation.set(-wspin, 0.0, 0.0, Euler::YXZ);
    steerGrp->visible = !detached;
  }
}

}  // namespace fs
