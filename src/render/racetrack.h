// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 9): 3D Nürburgring GP + Nordschleife circuit renderer (100% GLB + PBR окружение):
 *  - Раздельные UV-развёрнутые PBR-слои трассы: гоночный асфальт с накатанной резиновой
 *    траекторией и зонами торможения, бетонные плиты бэнкинга Caracciola-Karussell со швами,
 *    гравийные ловушки, 3D-скошенные красно-белые поребрики;
 *  - Гофрированный металлический отбойник ARMCO W-профиля на оцинкованных стойках каждые 4 м,
 *    красно-белые шинные барьеры в ключевых поворотах и щиты торможения 150м / 100м / 50м;
 *  - Сплошной горный рельеф Айфеля до горизонта и густой инстансированный лес (380+ хвойных
 *    и лиственных 3D-деревьев за 4 draw call через InstancedMesh);
 *  - Архитектурный стартовый комплекс: ферменная арка NÜRBURGRING с 5 козырьковыми F1-светофорами,
 *    ярусная крытая трибуна со зрительскими рядами, пит-здание с 8 боксами и стеклянной башней управления;
 *  - ИИ-соперники на реальных Blender GLB (passat3bg, golf4, bora, e39, a4) с динамическим LOD
 *    и полной 3D-ориентацией по крену бэнкинга и продольному уклону;
 *  - Одно-проходный мягкий текстурированный дым из-под колёс в дрифте (Points).
 */
#pragma once

#include <memory>
#include <vector>

#include "engine/engine.h"
#include "render/car.h"
#include "sim/racing.h"

namespace fs {

class RaceTrackRenderer {
 public:
  const std::shared_ptr<Group> root = make<Group>();

  RaceTrackRenderer();
  ~RaceTrackRenderer();

  /** Построить 3D-трассу Нюрбургринг, горы и лес Айфеля, трибуну, пит-лейн, арку и машины ИИ. */
  void build(const RacingSession& session);

  /** Обновить стартовые огни, 3D-трансформы/GLB/LOD ботов и текстурированный дым в дрифте. */
  void update(const RacingSession& session, const Vehicle& v, double dt, double now);

  void clear();

 private:
  struct SmokeSlot {
    double x = 0, y = 0, z = 0;
    double vx = 0, vy = 0, vz = 0;
    double age = 0.0;
    double life = 1.4;
    double size0 = 0.55;
    double size1 = 2.4;
    double rot = 0.0;
    double rotVel = 0.0;
  };

  void buildTrackLayers(const NuerburgringTrack& track);
  void buildBarriersAndMarkers(const NuerburgringTrack& track);
  void buildEifelTerrainAndForest(const NuerburgringTrack& track);
  void buildStartComplex(const NuerburgringTrack& track);
  void buildSmokePool();
  void updateSmokePool(const RacingSession& session, const Vehicle& v, double dt);

  // Для каждого из 5 стартовых подов храним его верхний и нижний светодиоды
  std::vector<std::vector<MaterialPtr>> startLightMats_;
  std::vector<std::unique_ptr<CarExterior>> botCars_;

  static constexpr int MAX_SMOKE = 180;
  std::vector<SmokeSlot> smokePool_;
  int smokeLive_ = 0;
  int smokeNext_ = 0;
  GeometryPtr smokeGeo_;
  AttrPtr smokePos_, smokeSize_, smokeAlpha_, smokeRot_;
  UniformPtr smokeViewH_;
  std::shared_ptr<Points> smokePoints_;
  double smokeAccum_ = 0.0;
  uint32_t rng_ = 0x99b32026u;
};

}  // namespace fs
