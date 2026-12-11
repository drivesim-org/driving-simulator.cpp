// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 8): Mud / SnowRunner 3D Renderer (100% GLB + PBR окружение).
 *  - Живой деформируемый рельеф (128×128) с мировыми UV, PBR-текстурированием
 *    (грязь, мох, гравий, зернистый снег, треснувший речной лёд), картой нормалей
 *    и живым усилением влажного блеска (Fresnel + specular) в нарезанных колеях;
 *  - Внешняя долина-юбка тайги до горизонта (без обрыва в пустоту);
 *  - Анимированный шейдер речной/болотной воды (Fresnel + двух-октавная рябь по течению
 *    flowX/flowZ, береговая пена и 3D-льдины на frozen_river);
 *  - Реалистичные 3D-хвойные деревья (текстурированная кора + многоярусные альфа-лапы
 *    с мягким освещением, 2 draw call через InstancedMesh), колотые замшелые валуны,
 *    поваленные брёвна и 3D-бревенчатая гать по ячейкам OffroadSurface::LogBridge;
 *  - Единый одно-проходный Points-шейдер брызг грязи, снега и воды;
 *  - Реальные Blender GLB-внедорожники (offroad_4x4, offroad_6x6, offroad_8x8) через
 *    ExpVehicleRig (8 колёс + 2 рулевые оси, руль, фары) с процедурным фоллбэком
 *    только на время стриминга или в режиме primitive/low.
 */
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "sim/offroad.h"

namespace fs {

class ExpVehicleRig;

class OffroadRenderer {
 public:
  const std::shared_ptr<Group> root = make<Group>();

  OffroadRenderer();
  ~OffroadRenderer();

  /** Построить PBR-рельеф, воду, таёжный лес, валуны, бревенчатую гать, чекпоинты и трос лебёдки. */
  void build(OffroadSession& session);

  /** Обновить грязные вершины колеи/льда, шейдер воды, брызги (Points), чекпоинты и трос лебёдки. */
  void update(OffroadSession& session, const Vehicle& v, const std::vector<OffroadSprayEvent>& spray, double dt, double now);

  /**
   * Построить 3D-модель внедорожника (`offroad_4x4`, `offroad_6x6`, `offroad_8x8`).
   * По умолчанию загружает реальный Blender GLB из VehicleStream (с перекраской и
   * посадкой на Y=0), используя процедурную заготовку лишь при `proceduralOnly = true`
   * или отсутствии GLB.
   */
  static std::shared_ptr<Group> buildRigVisual(const OffroadRigDef& rig, bool proceduralOnly = false);

  /** Подготовить живой управляемый контейнер внедорожника (ExpVehicleRig + фоллбэк) для игры. */
  std::shared_ptr<Group> attachRig(const OffroadRigDef& rig, bool allowGlb);

  /** Синхронизировать живой ExpVehicleRig каждый кадр (колёса 4x4/6x6/8x8, руль, оптика). */
  void syncRig(const OffroadRigDef& rig, const Vehicle& v, bool allowGlb,
               bool braking = false, bool reverse = false,
               bool lowBeam = true, bool highBeam = false,
               bool blinkL = false, bool blinkR = false);

  /** Освободить управляемый контейнер внедорожника. */
  void detachRig();

  /** Активный ExpVehicleRig (или nullptr, если показан фоллбэк). */
  ExpVehicleRig* activeRig() const;

  /** Сохранить и временно скрыть/открепить CabinCrew (двойное управление и инструктор автошколы). */
  void stashCrewRoot(const std::shared_ptr<Group>& crewRoot, const Vector3& savedEye);
  void restoreCrewRoot(const std::shared_ptr<Group>& hostRoot, Vector3& outEye);
  bool hasSavedEye() const { return hasSavedEye_; }

  void clear();

 private:
  struct SpraySlot {
    double x = 0, y = 0, z = 0;
    double vx = 0, vy = 0, vz = 0;
    double age = 0, life = 0.7;
    double size0 = 0.16, size1 = 0.34;
    float r = 0.25f, g = 0.17f, b = 0.10f;
    float kind = 0.0f;  // 0 = комок грязи, 1 = снежный шлейф, 2 = водяные брызги
  };

  void syncTerrainMesh(OffroadTerrain& terrain, bool full);
  void buildHorizonSkirt(const OffroadTerrain& terrain);
  void buildForestAndRocks(const OffroadTerrain& terrain);
  void buildLogBridges(const OffroadTerrain& terrain);
  void buildWater(const OffroadTerrain& terrain);
  void buildSprayPool();
  void updateSprayPool(const std::vector<OffroadSprayEvent>& events, double dt);

  GeometryPtr terrainGeo_;
  std::shared_ptr<Mesh> terrainMesh_;
  std::shared_ptr<Mesh> skirtMesh_;
  std::shared_ptr<Mesh> waterMesh_;
  UniformPtr uWaterTime_;
  UniformPtr uWaterFlow_;
  std::shared_ptr<InstancedMesh> iceFloesMesh_;
  std::vector<Matrix4> iceFloeBase_;
  std::vector<double> iceFloePhase_;
  std::shared_ptr<Group> propsGroup_;
  std::shared_ptr<Group> cpGroup_;
  std::shared_ptr<Mesh> winchCable_;
  std::shared_ptr<Mesh> winchRing_;

  // Единый пул частиц грязи/снега/воды (1 draw call)
  static constexpr int MAX_SPRAY = 256;
  std::vector<SpraySlot> sprayPool_;
  int sprayLive_ = 0;
  int sprayNext_ = 0;
  GeometryPtr sprayGeo_;
  AttrPtr sprayPos_, spraySize_, sprayAlpha_, sprayCol_, sprayKind_;
  UniformPtr sprayViewH_;
  std::shared_ptr<Points> sprayPoints_;

  // Живой Blender GLB-внедорожник (ExpVehicleRig) + временный фоллбэк
  std::unique_ptr<ExpVehicleRig> rigExp_;
  std::shared_ptr<Group> rigGroup_;
  std::shared_ptr<Group> rigFallback_;
  std::string rigId_;
  bool rigLastAllowGlb_ = true;

  // Откреплённый на время оффроада CabinCrew автошколы и сохранённая точка глаз водителя
  std::shared_ptr<Group> stashedCrew_;
  Vector3 savedEye_{};
  bool hasSavedEye_ = false;

  uint32_t rng_ = 0x7a16a001u;
};

}  // namespace fs
