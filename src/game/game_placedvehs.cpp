// SPDX-License-Identifier: AGPL-3.0-only
#include "game/game_placedvehs.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "engine/geometries.h"
#include "game/game.h"
#include "platform/canvas.h"
#include "render/carshapes.h"
#include "render/expvehicle.h"
#include "render/vehiclestream.h"

namespace fs {

namespace {

// Сопоставление редакторских ID моделей с габаритами carModelDims()
const char* carModelIdFor(const std::string& m) {
  if (m == "passat_b5_gp" || m == "passat3bg") return "passat3bg";
  if (m == "passat_b5" || m == "passat3b") return "passat3b";
  if (m == "golf4" || m == "golf4_variant" || m == "golf4v") return "golf4v";
  if (m == "bora" || m == "bora_1j") return "bora";
  if (m == "polo3" || m == "polo_6n") return "polo3";
  if (m == "t4" || m == "t4_van") return "t4";
  if (m == "kastenwagen") return "kastenwagen";
  return "";
}

// Сопоставление всех 7 размещаемых моделей редактора с реальными Blender GLB-ассетами VehicleStream
const char* expAssetFor(const std::string& m) {
  if (m == "passat_b5_gp" || m == "passat3bg") return "passat3bg";
  if (m == "passat_b5" || m == "passat3b") return "passat3b";
  if (m == "golf4" || m == "golf4_variant" || m == "golf4v") return "golf4v";
  if (m == "bora" || m == "bora_1j") return "bora";
  if (m == "polo3" || m == "polo_6n") return "polo3";
  if (m == "t4" || m == "t4_van") return "t4";
  if (m == "kastenwagen") return "kastenwagen";
  if (m == "compact") return "golf4";
  return "";
}

// ----------------------------------------------------------------------------- Детализированные текстуры грузов редактора

const TexturePtr& crateWoodTexture() {
  static const auto* tex = new TexturePtr([] {
    Canvas cv(256, 256);
    Ctx2D g = cv.getContext2D();
    g.fillStyle("#b68a52");
    g.fillRect(0, 0, 256, 256);
    // Доски ящика с волокнами древесины и стыками
    for (int row = 0; row < 5; row++) {
      const double y = row * 51.2;
      g.fillStyle((row % 2 == 0) ? "#bc9058" : "#ab7e48");
      g.fillRect(0, y, 256, 49);
      g.fillStyle("#6f4c24");
      g.fillRect(0, y + 48, 256, 3);
      for (int gr = 0; gr < 7; gr++) {
        g.fillStyle((gr % 2 == 0) ? "rgba(92,58,24,0.16)" : "rgba(235,204,155,0.14)");
        g.fillRect(0, y + 4 + gr * 6.2, 256, 2.2);
      }
    }
    // Наружная рамка и диагональный раскос
    g.strokeStyle("#845b30");
    g.lineWidth(16);
    g.strokeRect(8, 8, 240, 240);
    g.beginPath();
    g.moveTo(16, 240);
    g.lineTo(240, 16);
    g.stroke();
    // Трафаретная маркировка груза
    g.font("700 22px system-ui, sans-serif");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("rgba(32,22,14,0.72)");
    g.fillText("FRAGILE ▲▲", 128, 128);
    TexturePtr t = canvasTexture(cv);
    t->srgb = true;
    t->anisotropy = 4;
    return t;
  }());
  return *tex;
}

const TexturePtr& cardboardBoxTexture() {
  static const auto* tex = new TexturePtr([] {
    Canvas cv(256, 256);
    Ctx2D g = cv.getContext2D();
    g.fillStyle("#c69f6b");
    g.fillRect(0, 0, 256, 256);
    // Волокнистая фактура гофрокартона
    for (int i = 0; i < 64; i++) {
      g.fillStyle((i % 2 == 0) ? "rgba(130,96,54,0.12)" : "rgba(230,202,158,0.12)");
      g.fillRect(0, i * 4, 256, 2);
    }
    // Клапанный стык и клейкая лента
    g.fillStyle("#947144");
    g.fillRect(0, 114, 256, 28);
    g.strokeStyle("rgba(70,50,28,0.35)");
    g.lineWidth(2);
    g.strokeRect(3, 3, 250, 250);
    // Белая накладная со штрихкодом
    g.fillStyle("#f2f2ee");
    g.fillRect(24, 26, 94, 58);
    g.fillStyle("#22262b");
    for (int b = 0; b < 14; b++) {
      g.fillRect(32 + b * 5.5, 52, (b % 3 == 0) ? 3.2 : 1.6, 22);
    }
    g.font("700 13px system-ui, sans-serif");
    g.textAlign("left");
    g.fillText("DE-34117 KS", 30, 42);
    // Маркировка «верх / не кантовать»
    g.fillStyle("#2b221a");
    g.font("700 20px system-ui, sans-serif");
    g.fillText("▲▲", 184, 214);
    TexturePtr t = canvasTexture(cv);
    t->srgb = true;
    t->anisotropy = 4;
    return t;
  }());
  return *tex;
}

const TexturePtr& barrelSteelTexture() {
  static const auto* tex = new TexturePtr([] {
    Canvas cv(256, 256);
    Ctx2D g = cv.getContext2D();
    g.fillStyle("#1d5a8a");
    g.fillRect(0, 0, 256, 256);
    // Металлическая шагрень и лёгкие потёртости краски
    for (int i = 0; i < 48; i++) {
      g.fillStyle((i % 2 == 0) ? "rgba(255,255,255,0.05)" : "rgba(10,20,32,0.08)");
      g.fillRect(0, i * 5.3, 256, 2.5);
    }
    // Центральная белая маркировочная полоса с жёлтым ромбом опасности
    g.fillStyle("#e8ecee");
    g.fillRect(0, 96, 256, 64);
    g.fillStyle("#c83024");
    g.fillRect(0, 92, 256, 6);
    g.fillRect(0, 158, 256, 6);
    g.fillStyle("#e8b620");
    g.beginPath();
    g.moveTo(128, 102);
    g.lineTo(154, 128);
    g.lineTo(128, 154);
    g.lineTo(102, 128);
    g.closePath();
    g.fill();
    g.strokeStyle("#1b1f24");
    g.lineWidth(3);
    g.stroke();
    g.font("700 18px system-ui, sans-serif");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("#1b1f24");
    g.fillText("200L", 52, 128);
    g.fillText("OIL", 204, 128);
    TexturePtr t = canvasTexture(cv);
    t->srgb = true;
    t->anisotropy = 4;
    return t;
  }());
  return *tex;
}

const TexturePtr& suitcaseShellTexture() {
  static const auto* tex = new TexturePtr([] {
    Canvas cv(256, 256);
    Ctx2D g = cv.getContext2D();
    g.fillStyle("#264a72");
    g.fillRect(0, 0, 256, 256);
    // Ребристая фактура жёсткого поликарбонатного корпуса
    for (int i = 0; i < 16; i++) {
      const double x = i * 16.0;
      g.fillStyle("rgba(255,255,255,0.12)");
      g.fillRect(x, 0, 4, 256);
      g.fillStyle("rgba(10,18,28,0.22)");
      g.fillRect(x + 6, 0, 5, 256);
    }
    TexturePtr t = canvasTexture(cv);
    t->srgb = true;
    return t;
  }());
  return *tex;
}

const TexturePtr& palletWrapTexture() {
  static const auto* tex = new TexturePtr([] {
    Canvas cv(256, 256);
    Ctx2D g = cv.getContext2D();
    g.fillStyle("#b88856");
    g.fillRect(0, 0, 256, 256);
    // Сложенные коробки под полупрозрачной стрейч-плёнкой
    g.strokeStyle("#6b4b28");
    g.lineWidth(4);
    g.strokeRect(4, 4, 120, 120);
    g.strokeRect(130, 4, 122, 120);
    g.strokeRect(4, 130, 120, 122);
    g.strokeRect(130, 130, 122, 122);
    // Блеск диагональной стрейч-плёнки
    g.fillStyle("rgba(236,244,252,0.26)");
    g.fillRect(0, 22, 256, 212);
    g.strokeStyle("rgba(255,255,255,0.34)");
    g.lineWidth(8);
    g.beginPath();
    g.moveTo(0, 60);
    g.lineTo(256, 35);
    g.moveTo(0, 145);
    g.lineTo(256, 120);
    g.moveTo(0, 220);
    g.lineTo(256, 198);
    g.stroke();
    TexturePtr t = canvasTexture(cv);
    t->srgb = true;
    return t;
  }());
  return *tex;
}

void rebuildCargoGroup(PlacedVehInstance& inst) {
  inst.cargoGroup->clear();
  std::unordered_map<std::string, int> slotCount;
  for (const patch::PlacedCargoItem& item : inst.spec.cargo) {
    const int idx = slotCount[item.slot]++;
    const std::array<double, 3> pt = patch::placedVehCargoAnchor(inst.spec.model, item.slot, idx);
    auto mesh = makePlacedCargoMesh(item.kind);
    mesh->position.set(pt[0], pt[1], pt[2]);
    inst.cargoGroup->add(mesh);
  }
}

}  // namespace

std::shared_ptr<Group> makePlacedCargoMesh(const std::string& kind) {
  auto g = make<Group>();
  g->name = "cargo:" + kind;
  static MaterialPtr darkSteel = phong({.color = Color(0x282c32), .specular = Color(0x707882), .shininess = 55});
  static MaterialPtr chromeMat = phong({.color = Color(0xc8d0d8), .specular = Color(0xffffff), .shininess = 90});
  static MaterialPtr strapMat = lambert({.color = Color(0x1f242b)});

  if (kind == "crate") {
    static MaterialPtr wood = lambert({.color = Color(0xffffff), .map = crateWoodTexture()});
    static MaterialPtr slat = lambert({.color = Color(0x8a6134)});
    auto core = make<Mesh>(boxGeometry(0.46, 0.36, 0.46), wood);
    core->position.set(0, 0.18, 0);
    core->castShadow = true;
    auto band1 = make<Mesh>(boxGeometry(0.48, 0.045, 0.48), slat);
    band1->position.set(0, 0.055, 0);
    auto band2 = make<Mesh>(boxGeometry(0.48, 0.045, 0.48), slat);
    band2->position.set(0, 0.305, 0);
    // Металлические уголки жёсткости на 4 рёбрах ящика
    for (const double sx : {-0.232, 0.232}) {
      for (const double sz : {-0.232, 0.232}) {
        auto corner = make<Mesh>(boxGeometry(0.032, 0.37, 0.032), darkSteel);
        corner->position.set(sx, 0.18, sz);
        g->add(corner);
      }
    }
    g->add(core, band1, band2);
  } else if (kind == "suitcase") {
    static MaterialPtr shell = phong({.color = Color(0xffffff), .map = suitcaseShellTexture(), .specular = Color(0x788ea8), .shininess = 48});
    auto body = make<Mesh>(boxGeometry(0.44, 0.24, 0.32), shell);
    body->position.set(0, 0.125, 0);
    body->castShadow = true;
    // Центральная молния-окантовка, алюминиевые накладки углов, выдвижная ручка и замки TSA
    auto zipSeam = make<Mesh>(boxGeometry(0.448, 0.024, 0.328), darkSteel);
    zipSeam->position.set(0, 0.125, 0);
    auto handle = make<Mesh>(boxGeometry(0.14, 0.032, 0.035), darkSteel);
    handle->position.set(0, 0.26, 0);
    for (const double sx : {-0.14, 0.14}) {
      auto latch = make<Mesh>(boxGeometry(0.042, 0.035, 0.025), chromeMat);
      latch->position.set(sx, 0.242, 0.155);
      g->add(latch);
    }
    for (const double sx : {-0.21, 0.21}) {
      for (const double sz : {-0.15, 0.15}) {
        auto bump = make<Mesh>(boxGeometry(0.036, 0.036, 0.036), chromeMat);
        bump->position.set(sx, 0.232, sz);
        g->add(bump);
      }
    }
    g->add(body, zipSeam, handle);
  } else if (kind == "pallet") {
    static MaterialPtr wood = lambert({.color = Color(0xbd9562), .map = crateWoodTexture()});
    static MaterialPtr wrap = phong({.color = Color(0xffffff), .map = palletWrapTexture(), .specular = Color(0xc8d8e8), .shininess = 62});
    // Настоящий европоддон (EPAL): нижние полозья, 9 шашек и верхний реечный настил
    for (const double sz : {-0.23, 0.0, 0.23}) {
      auto runner = make<Mesh>(boxGeometry(0.74, 0.022, 0.09), wood);
      runner->position.set(0, 0.011, sz);
      g->add(runner);
      for (const double sx : {-0.31, 0.0, 0.31}) {
        auto blk = make<Mesh>(boxGeometry(0.09, 0.056, 0.09), wood);
        blk->position.set(sx, 0.050, sz);
        g->add(blk);
      }
    }
    for (int d = -2; d <= 2; d++) {
      auto plank = make<Mesh>(boxGeometry(0.74, 0.022, 0.095), wood);
      plank->position.set(0, 0.089, d * 0.112);
      g->add(plank);
    }
    auto load = make<Mesh>(boxGeometry(0.68, 0.36, 0.50), wrap);
    load->position.set(0, 0.28, 0);
    load->castShadow = true;
    // Утяжные ремни с трещотками поверх паллеты
    for (const double sx : {-0.20, 0.20}) {
      auto strap = make<Mesh>(boxGeometry(0.028, 0.375, 0.515), strapMat);
      strap->position.set(sx, 0.28, 0);
      g->add(strap);
    }
    g->add(load);
  } else if (kind == "barrel") {
    static MaterialPtr drum = phong({.color = Color(0xffffff), .map = barrelSteelTexture(), .specular = Color(0x9ac0dc), .shininess = 58});
    static MaterialPtr rib = phong({.color = Color(0x164262), .specular = Color(0x88a8c4), .shininess = 48});
    auto cyl = make<Mesh>(cylinderGeometry(0.18, 0.18, 0.56, 18), drum);
    cyl->position.set(0, 0.28, 0);
    cyl->castShadow = true;
    // Закатанные кромки (chimes), два рёбра жёсткости и пробки заливной горловины сверху
    for (const double ry : {0.015, 0.18, 0.38, 0.545}) {
      auto r = make<Mesh>(torusGeometry(0.182, 0.014, 8, 18)->rotateX(PI * 0.5).shared_from_this(), rib);
      r->position.set(0, ry, 0);
      g->add(r);
    }
    auto bungMain = make<Mesh>(cylinderGeometry(0.024, 0.024, 0.022, 10), chromeMat);
    bungMain->position.set(0.08, 0.565, 0.03);
    auto bungVent = make<Mesh>(cylinderGeometry(0.014, 0.014, 0.018, 8), chromeMat);
    bungVent->position.set(-0.08, 0.563, -0.02);
    g->add(cyl, bungMain, bungVent);
  } else if (kind == "luggage") {
    // Аэродинамический автобокс на крышу со скошенным носом, глянцем, замками и поперечинами багажника
    static MaterialPtr roofBox = phong({.color = Color(0x23272e), .specular = Color(0x9aa4b0), .shininess = 78});
    static MaterialPtr roofBase = lambert({.color = Color(0x181a1f)});
    auto base = make<Mesh>(boxGeometry(0.64, 0.09, 1.24), roofBase);
    base->position.set(0, 0.08, 0);
    auto lid = make<Mesh>(boxGeometry(0.62, 0.16, 1.12), roofBox);
    lid->position.set(0, 0.18, 0.03);
    lid->castShadow = true;
    auto nose = make<Mesh>(boxGeometry(0.56, 0.12, 0.24), roofBox);
    nose->position.set(0, 0.145, -0.58);
    nose->rotation.x = 0.26;
    auto strip = make<Mesh>(boxGeometry(0.645, 0.018, 1.16), chromeMat);
    strip->position.set(0, 0.122, 0.02);
    // Алюминиевые дуги крепления под боксом
    for (const double bz : {-0.36, 0.36}) {
      auto bar = make<Mesh>(boxGeometry(0.76, 0.028, 0.048), chromeMat);
      bar->position.set(0, 0.022, bz);
      g->add(bar);
    }
    g->add(base, lid, nose, strip);
  } else {
    // Гофрокартонная посылка со скотчем, накладной со штрихкодом и упаковочными стропами
    static MaterialPtr card = lambert({.color = Color(0xffffff), .map = cardboardBoxTexture()});
    auto bx = make<Mesh>(boxGeometry(0.40, 0.32, 0.38), card);
    bx->position.set(0, 0.16, 0);
    bx->castShadow = true;
    for (const double sx : {-0.11, 0.11}) {
      auto strap = make<Mesh>(boxGeometry(0.016, 0.328, 0.388), strapMat);
      strap->position.set(sx, 0.16, 0);
      g->add(strap);
    }
    g->add(bx);
  }
  return g;
}

PlacedVehState::PlacedVehState() { root->name = "placed:vehicles"; }

PlacedVehState& placedVehs(Game& g) {
  if (!g.placedVehs) g.placedVehs = std::make_shared<PlacedVehState>();
  return *g.placedVehs;
}

void placedVehsTile(Game& g, LoadedTile& tile, bool loaded) {
  PlacedVehState& st = placedVehs(g);
  if (auto it = st.byTile.find(tile.key); it != st.byTile.end()) {
    for (const auto& inst : it->second)
      if (inst && inst->holder) st.root->remove(inst->holder);
    st.byTile.erase(it);
  }
  if (!loaded) return;

  std::vector<std::unique_ptr<PlacedVehInstance>> list;
  for (const TileObject& o : tile.header.objects) {
    if (!patch::isPlacedVeh(o)) continue;
    auto inst = std::make_unique<PlacedVehInstance>();
    inst->x = o.x;
    inst->y = objectY(o);
    inst->z = o.z;
    inst->yaw = o.yaw.value_or(0.0);
    inst->spec = patch::placedVehFrom(o.p);
    inst->holder->name = "placedveh:" + inst->spec.model;
    inst->holder->position.set(inst->x, inst->y, inst->z);
    inst->holder->rotation.set(0, inst->yaw, 0, Euler::YXZ);

    if (inst->spec.model == "trailer") {
      inst->trailer = std::make_unique<CarTrailerModel>();
      inst->trailer->setTarp(inst->spec.tarp);
      inst->trailer->setRearOpen((inst->spec.doors & 32u) ? 1.0 : 0.0);
      inst->trailer->place(0, 0, 0, 0, 0, 0, nullptr);
      inst->holder->add(inst->trailer->group);
    } else {
      const char* cid = carModelIdFor(inst->spec.model);
      const CarDims* dims = cid[0] ? carModelDims(cid) : nullptr;
      inst->car = std::make_unique<PlayerCar>(dims);
      inst->car->exterior.setPaint(inst->spec.paint);
      inst->holder->add(inst->car->root);
      for (int i = 0; i < 6; i++) inst->doorState[static_cast<size_t>(i)] = ((inst->spec.doors >> i) & 1u) ? 1.0 : 0.0;
      if (inst->spec.doors != 0) inst->car->setOpenings(inst->doorState);
    }

    rebuildCargoGroup(*inst);
    inst->holder->add(inst->cargoGroup);
    st.root->add(inst->holder);
    list.push_back(std::move(inst));
  }
  if (!list.empty()) st.byTile[tile.key] = std::move(list);
}

void placedVehsFrame(Game& g, double dt, double now) {
  (void)dt;
  (void)now;
  if (!g.placedVehs) return;
  PlacedVehState& st = *g.placedVehs;
  if (!st.addedToScene && g.app.scene) {
    g.app.scene->add(st.root);
    st.addedToScene = true;
  }
  const bool prim = primitiveGraphics(g.settings.quality);
  const Vector3 camPos = g.app.camera ? g.app.camera->position : Vector3(0, 0, 0);
  for (auto& [key, list] : st.byTile) {
    for (auto& inst : list) {
      if (!inst) continue;
      if (inst->car) {
        inst->car->setPrimitive(prim);
        const char* asset = expAssetFor(inst->spec.model);
        if (!prim && asset[0] && expvehicle::enabled()) {
          const double dist = std::hypot(inst->x - camPos.x, inst->z - camPos.z);
          const ModelLod lod = VehicleStream::pickLod(dist, false);
          const bool ok = inst->car->exterior.syncExperimental(asset, lod, inst->spec.paint);
          if (ok && inst->car->exterior.expRig()) {
            inst->car->exterior.expRig()->setShowSchoolBranding(false);
            inst->car->exterior.expRig()->setCarOpenings(inst->doorState);
          }
        } else if (inst->car->exterior.experimentalActive()) {
          inst->car->exterior.syncExperimental("", ModelLod::Mid, inst->spec.paint);
        }
      } else if (inst->trailer) {
        inst->trailer->setTarp(inst->spec.tarp);
        inst->trailer->setRearOpen((inst->spec.doors & 32u) ? 1.0 : 0.0);
        inst->trailer->place(0, 0, 0, 0, 0, 0, nullptr);
      }
    }
  }
}

}  // namespace fs
