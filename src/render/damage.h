// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 7): Подкапотная механика и реалистичная мягкотельная деформация (BeamNG / Wreckfest):
 *  - Внутренняя силовая структура (передний/задний усилители бампера, лонжероны, радиатор +
 *    вращающийся электровентилятор, подвеска McPherson и нижние рычаги; для процедурных машин —
 *    блок ДВС и бачки, для GLB с собственным Engine_* — без дублирующих коробок и z-fighting);
 *  - Локальное мягкотельное сминание вершин процедурных и Blender GLB кузовов с отслеживанием
 *    `expRig->buildId()`, автоматическим перезахватом при смене LOD и переприменением повреждений,
 *    а также эффектом содранной краски и оголённого металла (vertex colors) при деформации > 0.04 м;
 *  - Настоящий отрыв смятых деталей GLB (`hood`, `door_fl`, `door_fr`, `door_rl`, `door_rr`, `trunk`)
 *    и колёс через `cloneDetachedPart()` / `setPartDetached()` / `setWheelDamage()`;
 *  - Обновлённые спецэффекты: аддитивные вытянутые по скорости искры, мягкие текстурированные
 *    облака пара/дыма (billboard Sprite), органичные глянцевые лужи охлаждайки/масла и `addFluidSpill()`.
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "sim/vehicle/health.h"

namespace fs {

class ExpVehicleRig;
class PlayerCar;
class VehicleModel;

class VehicleDamageRig {
 public:
  /** Контейнер мировых спецэффектов (отлетевшие детали, искры, пар/дым, осколки стекла, лужи). */
  const std::shared_ptr<Group> worldGroup = make<Group>();

  VehicleDamageRig();
  ~VehicleDamageRig();
  VehicleDamageRig(const VehicleDamageRig&) = delete;
  VehicleDamageRig& operator=(const VehicleDamageRig&) = delete;

  /** Прикрепить силовую структуру и слой трещин стекла к модели автомобиля `model`. */
  void attachTo(VehicleModel* model, double length = 4.68, double width = 1.76, double height = 1.46);

  /** Прикрепить напрямую к произвольной группе и `ExpVehicleRig` (например, встречному авто в краш-тесте). */
  void attachToGroup(const std::shared_ptr<Group>& rootGroup, ExpVehicleRig* expRig = nullptr,
                     double length = 4.68, double width = 1.76, double height = 1.46);

  /** Применить локальный удар: смять сетку, содрать краску, выпустить искры/стекло и оторвать панели/колёса. */
  void onImpact(const LocalImpact& imp, const VehicleHealth& health, const Vector3& carWorldPos,
                const Quaternion& carWorldQuat, const Vector3& carVel, int paintHex = 0xf4f4f0);

  /** Шаг симуляции: вентилятор, пар/дым, искры, обломки, лужи, синхронизация колёс и смены LOD GLB. */
  void step(const VehicleHealth& health, const Vector3& carWorldPos, const Quaternion& carWorldQuat,
            double dt, double now, const std::function<double(double, double)>& heightAt = nullptr);

  /** Мгновенный разлив жидкости (брызги + органичные глянцевые лужи), например при ударе по бочкам краш-теста. */
  void addFluidSpill(const Vector3& worldPt, int colorHex = 0x1e6040, double radius = 0.0, double groundY = -1e9);

  /** Полное восстановление геометрии, окраски, деталей и колёс (вызывается по клавише T). */
  void repair();

  /** Диагностические метрики для тестов и телеметрии краш-теста. */
  size_t deformedMeshCount() const { return tracks_.size(); }
  size_t activeDebrisCount() const { return debris_.size(); }
  size_t activePuddleCount() const { return puddles_.size(); }
  double totalVertexDisplacement() const { return totalDisp_; }

 private:
  enum class ParticleKind { Spark, Glass, Smoke, Splash };

  struct MeshTrack {
    std::weak_ptr<Mesh> mesh;
    GeometryPtr geom;
    AttrPtr restPos;
    AttrPtr restNor;
    AttrPtr restCol;
    bool hadOrigColor = false;
    bool scuffReady = false;
    bool allowScuff = true;
    MaterialPtr origMat;
    std::vector<MaterialPtr> origMats;
    Matrix4 toRoot;    // перевод из локальной СК меша в локальную СК root автомобиля
    Matrix4 fromRoot;
  };
  struct DebrisPiece {
    std::shared_ptr<Group> obj;
    Vector3 vel;
    Vector3 angVel;
    double radius = 0.25;
    double life = 18.0;
  };
  struct Particle {
    ObjectPtr obj;
    MaterialPtr mat;
    ParticleKind kind = ParticleKind::Spark;
    Vector3 vel;
    double life = 1.0;
    double maxLife = 1.0;
    double baseScale = 1.0;
    double grow = 0.0;
    double baseOpacity = 1.0;
    double spin = 0.0;
    bool gravity = true;
  };

  ExpVehicleRig* resolveExpRig() const;
  void syncTargetRig();
  void clearTracks();
  void buildInternals();
  void captureDeformableMeshes();
  void applyDeformation(const LocalImpact& imp);
  bool tryDetachGlbPart(const std::string& glbPart, const Vector3& fallbackLocalPos, const Vector3& carPos,
                        const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnDebris(const std::string& partName, const Vector3& localPos, const Vector3& dims, int colorHex,
                   const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnTrimFragments(const std::string& tag, const Vector3& localPos, int colorHex, int count,
                          const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnWheelDebris(int corner, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel);
  void spawnSparks(const Vector3& worldPt, const Vector3& worldNormal, int count);
  void spawnGlassShards(const Vector3& worldPt, const Vector3& carVel, int count);
  void spawnFluidSplash(const Vector3& worldPt, int colorHex, int count);
  void spawnFluidPuddle(const Vector3& worldPt, int colorHex, double radius, double groundY);

  VehicleModel* target_ = nullptr;
  std::weak_ptr<Group> targetRoot_;
  ExpVehicleRig* explicitExpRig_ = nullptr;
  uint64_t lastExpBuildId_ = 0;
  bool lastExpActive_ = false;
  bool hasGlbEngine_ = false;

  double length_ = 4.68;
  double width_ = 1.76;
  double height_ = 1.46;
  double zFront_ = -2.34;
  double zRear_ = 2.34;

  std::shared_ptr<Group> internals_;
  std::shared_ptr<Group> fanBlade_;
  std::shared_ptr<Mesh> crackOverlay_;
  MaterialPtr crackMat_;

  std::vector<MeshTrack> tracks_;
  std::vector<LocalImpact> impactHistory_;
  std::vector<DebrisPiece> debris_;
  std::vector<Particle> particles_;
  std::vector<std::shared_ptr<Mesh>> puddles_;
  // 0:frontBumper, 1:rearBumper, 2:hood, 3:fenderL, 4:fenderR, 5:doorFL, 6:doorFR, 7:trunk, 8:doorRL, 9:doorRR
  std::array<bool, 10> detachedFlags_{};
  std::array<bool, 4> detachedWheels_{false, false, false, false};
  double steamAccum_ = 0.0;
  double puddleAccum_ = 0.0;
  double totalDisp_ = 0.0;
  uint32_t rng_ = 0x51a7c0deu;
};

}  // namespace fs
