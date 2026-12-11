// SPDX-License-Identifier: AGPL-3.0-only
#include "game/game_placedvehs.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "engine/geometries.h"
#include "game/game.h"
#include "render/carshapes.h"
#include "render/expvehicle.h"

namespace fs {

namespace {

const char* carModelIdFor(const std::string& m) {
  if (m == "passat_b5_gp") return "passat3bg";
  if (m == "passat_b5") return "passat3b";
  if (m == "golf4") return "golf4v";
  if (m == "bora") return "bora";
  if (m == "polo3") return "polo3";
  if (m == "t4") return "t4";
  if (m == "kastenwagen") return "kastenwagen";
  return "";
}

const char* expAssetFor(const std::string& m) {
  if (m == "passat_b5_gp") return "passat_b5_gp";
  if (m == "passat_b5") return "passat_b5";
  if (m == "golf4") return "golf4_variant";
  if (m == "bora") return "bora_1j";
  if (m == "polo3") return "polo_6n";
  if (m == "t4") return "t4_van";
  if (m == "kastenwagen") return "kastenwagen";
  return "";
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
  if (kind == "crate") {
    static MaterialPtr wood = lambert({.color = Color(0xb58954)});
    static MaterialPtr slat = lambert({.color = Color(0x8e6437)});
    auto core = make<Mesh>(boxGeometry(0.46, 0.36, 0.46), wood);
    core->position.set(0, 0.18, 0);
    core->castShadow = true;
    auto band1 = make<Mesh>(boxGeometry(0.48, 0.05, 0.48), slat);
    band1->position.set(0, 0.08, 0);
    auto band2 = make<Mesh>(boxGeometry(0.48, 0.05, 0.48), slat);
    band2->position.set(0, 0.28, 0);
    g->add(core, band1, band2);
  } else if (kind == "suitcase") {
    static MaterialPtr shell = phong({.color = Color(0x274c77), .specular = Color(0x556677), .shininess = 32});
    static MaterialPtr trim = lambert({.color = Color(0x1f2226)});
    auto body = make<Mesh>(boxGeometry(0.44, 0.24, 0.32), shell);
    body->position.set(0, 0.12, 0);
    body->castShadow = true;
    auto handle = make<Mesh>(boxGeometry(0.14, 0.04, 0.03), trim);
    handle->position.set(0, 0.25, 0);
    g->add(body, handle);
  } else if (kind == "pallet") {
    static MaterialPtr wood = lambert({.color = Color(0xc19a6b)});
    static MaterialPtr wrap = lambert({.color = Color(0xc84b31)});
    auto base = make<Mesh>(boxGeometry(0.74, 0.10, 0.56), wood);
    base->position.set(0, 0.05, 0);
    auto load = make<Mesh>(boxGeometry(0.68, 0.36, 0.50), wrap);
    load->position.set(0, 0.28, 0);
    load->castShadow = true;
    g->add(base, load);
  } else if (kind == "barrel") {
    static MaterialPtr drum = phong({.color = Color(0x1e6091), .specular = Color(0x88aacc), .shininess = 40});
    static MaterialPtr rib = lambert({.color = Color(0x143d59)});
    auto cyl = make<Mesh>(cylinderGeometry(0.18, 0.18, 0.56, 14), drum);
    cyl->position.set(0, 0.28, 0);
    cyl->castShadow = true;
    auto r1 = make<Mesh>(cylinderGeometry(0.19, 0.19, 0.03, 14), rib);
    r1->position.set(0, 0.16, 0);
    auto r2 = make<Mesh>(cylinderGeometry(0.19, 0.19, 0.03, 14), rib);
    r2->position.set(0, 0.40, 0);
    g->add(cyl, r1, r2);
  } else if (kind == "luggage") {
    // Roof luggage box / travel bag
    static MaterialPtr roofBox = phong({.color = Color(0x2b2f36), .specular = Color(0x707880), .shininess = 45});
    auto bx = make<Mesh>(boxGeometry(0.64, 0.28, 1.32), roofBox);
    bx->position.set(0, 0.14, 0);
    bx->castShadow = true;
    g->add(bx);
  } else {
    // Default cardboard shipping "box"
    static MaterialPtr card = lambert({.color = Color(0xc8a472)});
    static MaterialPtr tape = lambert({.color = Color(0x8f6f47)});
    auto bx = make<Mesh>(boxGeometry(0.40, 0.32, 0.38), card);
    bx->position.set(0, 0.16, 0);
    bx->castShadow = true;
    auto tp = make<Mesh>(boxGeometry(0.405, 0.02, 0.06), tape);
    tp->position.set(0, 0.315, 0);
    g->add(bx, tp);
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
  for (auto& [key, list] : st.byTile) {
    for (auto& inst : list) {
      if (!inst) continue;
      if (inst->car) {
        inst->car->setPrimitive(prim);
        const char* asset = expAssetFor(inst->spec.model);
        if (!prim && asset[0] && expvehicle::enabled()) {
          const bool ok = inst->car->exterior.syncExperimental(asset, ModelLod::Mid, inst->spec.paint);
          if (ok && inst->car->exterior.expRig()) inst->car->exterior.expRig()->setCarOpenings(inst->doorState);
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
