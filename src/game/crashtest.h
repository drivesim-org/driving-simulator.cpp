// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 7): Интерактивный режим краш-теста (полигон Euro NCAP / BeamNG).
 *
 * Поддерживает 7 инженерных препятствий Euro NCAP (`concreteWall`, `offsetBarrier`, `rigidPole`,
 * `oncomingCar`, `oncomingTruck`, `rampWall`, `fluidBarrels`), разгон автомобиля игрока (10..250 км/ч)
 * и встречного транспорта (0..160 км/ч), реальные 3D Blender GLB встречные автомобили (`golf4`/`bora`,
 * `box_truck_12t`) с собственной живой мягкотельной деформацией (`VehicleDamageRig`), замедление времени
 * (F8), телеметрию удара и мгновенный ремонт (T).
 */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "sim/vehicle/health.h"
#include "sim/vehicle/vehicle.h"

namespace fs {

class ExpVehicleRig;
class VehicleDamageRig;

struct CrashTestConfig {
  /** 'concreteWall' | 'offsetBarrier' | 'rigidPole' | 'oncomingCar' | 'oncomingTruck' | 'rampWall' | 'fluidBarrels' */
  std::string obstacle = "concreteWall";
  /** скорость запуска автомобиля игрока (км/ч, 10..250) */
  double vehicleSpeedKmh = 70.0;
  /** скорость встречного автомобиля/грузовика (км/ч, 0..160) */
  double obstacleSpeedKmh = 50.0;
  /** коэффициент замедления времени (1.0 | 0.25 | 0.10), переключается клавишей F8 */
  double timeScale = 1.0;
};

const std::vector<std::string>& crashTestObstacles();

class CrashTestSession {
 public:
  const std::shared_ptr<Group> root = make<Group>();
  CrashTestConfig config;
  bool active = false;
  bool launched = false;
  bool impacted = false;

  CrashTestSession();
  ~CrashTestSession();

  /** Построить полосу полигона Euro NCAP и препятствие впереди `(originX, originY, originZ)` по курсу `yaw`. */
  void setup(double originX, double originY, double originZ, double yaw, const CrashTestConfig& cfg);

  /** Запустить автомобиль игрока со скоростью `config.vehicleSpeedKmh` на препятствие (и встречный транспорт). */
  void launch(Vehicle& v);

  /** Шаг физики препятствия и проверка столкновения; возвращает `LocalImpact` для автомобиля игрока. */
  std::vector<LocalImpact> step(Vehicle& v, double dt, std::vector<Vector3>* outSpillPts = nullptr);

  /** Переключить режим замедления (1.0 -> 0.25 -> 0.10 -> 1.0). */
  double cycleSlowMo();

  /** Очистить объекты полигона и выйти из режима краш-теста. */
  void stop();

  /** Строка телеметрии краш-теста для HUD. */
  std::string telemetryLine(const VehicleHealth& health) const;

  /** Диагностика состояния встречного автомобиля (для тестов и отладки). */
  const VehicleHealth& oncomingHealth() const { return oncomingHealth_; }
  bool oncomingGlbActive() const;
  const VehicleDamageRig* oncomingDamage() const { return oncomingDamage_.get(); }

 private:
  void buildProvingGroundMarkings();
  void buildObstacleVisuals();
  void buildOncomingFallback(bool isTruck);
  void syncOncomingRig(double dt);

  double ox_ = 0, oy_ = 0, oz_ = 0, yaw_ = 0;
  double fx_ = 0, fz_ = -1;  // единичный вектор вперёд
  double rx_ = 1, rz_ = 0;   // единичный вектор вправо
  double obsDist_ = 44.0;    // дистанция до препятствия вдоль оси полигона
  double obsLat_ = 0.0;      // поперечное смещение (40% ODB и трамплин)
  double obsVel_ = 0.0;      // скорость препятствия навстречу игроку (м/с)
  double obsHalfW_ = 1.6;
  double obsHalfL_ = 0.7;
  bool obsPole_ = false;
  bool obsRamp_ = false;
  bool obsBarrels_ = false;
  bool obsOncoming_ = false;
  bool hitHandled_ = false;

  std::shared_ptr<Group> obstacleObj_;
  std::shared_ptr<Group> honeycombBlock_;
  std::shared_ptr<Group> oncomingVisualRoot_;
  std::shared_ptr<Group> oncomingFallback_;
  std::vector<std::shared_ptr<Group>> oncomingFallbackWheels_;

  // Порядок важен: oncomingDamage_ уничтожается раньше oncomingRig_!
  std::unique_ptr<ExpVehicleRig> oncomingRig_;
  VehicleHealth oncomingHealth_;
  std::unique_ptr<VehicleDamageRig> oncomingDamage_;

  std::string oncomingAssetId_;
  int oncomingPaint_ = 0x1e4d8c;
  std::array<double, 3> oncomingTargetLWH_{4.40, 1.76, 1.46};
  double oncomingWheelSpin_ = 0.0;
  double oncomingWheelRadius_ = 0.32;
  double oncomingYawOffset_ = 0.0;
  double oncomingYawRate_ = 0.0;
  double elapsedTime_ = 0.0;
  uint32_t setupCounter_ = 0;

  struct Barrel {
    std::shared_ptr<Group> group;
    Vector3 vel;
    Vector3 angVel;
    int fluidHex = 0x1e6040;
    bool hit = false;
  };
  std::vector<Barrel> barrels_;
};

}  // namespace fs
