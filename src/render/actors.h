// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Moving things in the scene: traffic cars, pedestrians, cyclists and traffic-light heads.
 *
 * Origin: src/render/actors.ts @ v1.7.7
 */
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "engine/engine.h"
#include "render/car.h"
#include "render/emergency.h"
#include "render/fleet.h"
#include "render/people.h"
#include "sim/hooks.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "world/world.h"

namespace fs {

struct CarDims;

/**
 * Resolves the real GLB fleet asset id rendered for an AI traffic car of `style` and `id`.
 * Real catalog models map to their car GLB; generic traffic styles (0 compact, 1 estate/van,
 * 2 saloon) map deterministically to an appropriate real GLB from `carModels()`.
 */
std::string trafficCarAssetIdFor(int style, int64_t id);

// ------------------------------------------------------------------ cyclists ----
//
// The cyclists' model (render/cyclist.ts) is made by render/cyclist.h's makeCyclistModel; the
// class stands here as what the traffic's drawing calls of it.  `create` lets a test hang a
// model of its own on it (null: makeCyclistModel).  The emergency vehicles are render/emergency.h.

/** render/cyclist.ts */
class CyclistModel {
 public:
  static inline std::function<std::unique_ptr<CyclistModel>(int colour)> create = nullptr;

  virtual ~CyclistModel() = default;
  const std::shared_ptr<Group> group = make<Group>();
  virtual void setColour(int colour) = 0;
  virtual void pose(double phase, double roll, bool down) = 0;
};

// ---------------------------------------------------------------- traffic ----

class TrafficRenderer {
 public:
  const std::shared_ptr<Group> group = make<Group>();
  /** the people on foot (sim/pedestrians.ts), drawn like those at the stops */
  const std::unique_ptr<PeopleRenderer> people;
  /** the camera: those far off, or far behind it, are left out (null: everybody is drawn) */
  Camera* view = nullptr;
  /** is a car's main beam lit (at night on an empty road, or flashing: game/beamplay.ts)?  null: never */
  std::function<bool(int64_t id)> highOf = nullptr;
  /** 3.0.0: "primitive" graphics preset – draws traffic cars as minimal 2-box primitives */
  bool primitive = false;

  TrafficRenderer();
  TrafficRenderer(const TrafficRenderer&) = delete;
  TrafficRenderer& operator=(const TrafficRenderer&) = delete;

  void update(const std::vector<TrafficCar*>& cars, const std::vector<Pedestrian*>& peds, double time, const std::vector<Cyclist*>& cyclists = {});
  /** 2.6 lane perf: the cars' models let go (the next update makes them anew – merged or not, as `mergeTrafficCars` says) */
  void forgetCars();
  /** Current 500 m-snapped anchor XZ for dynamic instanced actors. */
  double anchorX() const { return anchorX_; }
  double anchorZ() const { return anchorZ_; }

 private:
  double anchorX_ = 0.0;
  double anchorZ_ = 0.0;
  /** `Map<number, T>`: the models by the id of what they show, gone through in the order they came (as JavaScript's) */
  template <class T>
  struct ById {
    std::vector<std::pair<int64_t, std::unique_ptr<T>>> list;
    std::unordered_map<int64_t, T*> at;
    T* get(int64_t id) const {
      const auto it = at.find(id);
      return it == at.end() ? nullptr : it->second;
    }
    T* set(int64_t id, std::unique_ptr<T> model) {
      T* m = model.get();
      at[id] = m;
      list.emplace_back(id, std::move(model));
      return m;
    }
  };
  ById<CarExterior> cars_;
  std::unordered_map<int64_t, std::string> carAssetCache_;
  std::unordered_map<int64_t, bool> carShadowCache_;
  /** the cars that went, kept for the next of their body (2.6 lane cars: by their measures – three generic bodies and the real cars) */
  std::unordered_map<const CarDims*, std::vector<std::unique_ptr<CarExterior>>> pool_;
  /** (the original keeps the poses in a pool of objects and hands on a list of them: here the list holds them, and keeps its room) */
  std::vector<PersonPose> shown_;
  Vector3 look_;
  ById<CyclistModel> cyclists_;
  std::vector<std::unique_ptr<CyclistModel>> cyclistPool_;
  /** the city buses of the traffic (the bus one learns with, seen from outside) */
  ById<PlayerBus> buses_;
  std::vector<std::unique_ptr<PlayerBus>> busPool_;
  /** the emergency vehicles – police, ambulance, fire engine, the doctor's car (render/emergency.ts) */
  const std::unique_ptr<EmergencyFleet> emergency_;
  CarVisualState busState_;

  /**
   * The people on foot (as the traffic has them, or as a replay recorded
   * them: the look number as their colour, metres walked as the step – −1
   * standing): drawn like those at the stops.  Those more than 220 m off are
   * left out, and those further than 45 m behind the camera (a mirror may
   * show the nearer ones).
   */
  void drawPeople(const std::vector<Pedestrian*>& peds, double time);
};

// ---------------------------------------------------------------- signals ----

/** where a head stands, which way it faces and which light it shows (the timers over them: ui/signaltimers.ts) */
struct HeadSpot {
  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
  int controller = 0;
  int group = 0;
  /** the green arrow that hangs beside it (null: none) */
  const Arm* arrow = nullptr;
  /** 2.4 (N5): the head of an arrow signal of its own for a turn (TURN: 0 straight on, 1 left, 2 right), -1: a main head */
  int turn = -1;
};

/** All traffic-light heads of the map (a few hundred instances at most). */
class SignalRenderer {
 public:
  const std::shared_ptr<Group> group = make<Group>();
  /** positions of the poles for the collision system: x, y, z, radius */
  std::vector<double> poles;
  /** where each head stands, which way it faces and which light it shows (the timers over them: ui/signaltimers.ts) */
  std::vector<HeadSpot> spots;

  explicit SignalRenderer(const World& world, const SignalSystem* signals = nullptr);
  SignalRenderer(const SignalRenderer&) = delete;
  SignalRenderer& operator=(const SignalRenderer&) = delete;

  /**
   * Set the heads up anew: for the signals of the roads that are loaded now
   * (the network comes in pieces).  With `signals`, the green arrows it
   * knows of are hung beside the heads of their approaches.
   */
  void rebuild(const World& world, const SignalSystem* signals = nullptr);

  void update(const SignalSystem& signals, double camX = NAN, double camZ = NAN);
  /** 3.2.0: Hide a struck static traffic-signal pole and its 3 lamps for live destructible swap. */
  bool hidePoleNear(double x, double z, double maxDist = 0.95);
  /** Restore all traffic-signal poles hidden by `hidePoleNear()`. */
  void restoreHiddenPoles();

 private:
  struct Head {
    int controller = 0;
    int group = 0;
    /** index of the first of the three lamp instances */
    int lamp = 0;
    int state = 0;
    /** bucketed lamp mesh (null falls back to lamps_) */
    InstancedMesh* mesh = nullptr;
    int bucket = -1;
  };
  struct Bucket {
    double cx = 0.0;
    double cz = 0.0;
    double radius = 0.0;
    std::shared_ptr<InstancedMesh> housing;
    std::shared_ptr<InstancedMesh> lamps;
    std::vector<size_t> headIndices;
    bool visible = true;
  };
  /** The green arrow beside a head: an amber and a green arrow lamp. */
  struct ArrowHead {
    const Arm* arm = nullptr;
    /** index of the first of its two lamp instances */
    int lamp = 0;
    int state = 0;
  };
  std::vector<Head> heads_;
  std::shared_ptr<InstancedMesh> lamps_;
  std::shared_ptr<InstancedMesh> housing_;
  std::vector<std::shared_ptr<InstancedMesh>> bucketMeshes_;
  std::vector<Bucket> buckets_;
  std::vector<InstancedMesh*> dirtyLamps_;
  /** the green arrows beside some of the heads */
  std::vector<ArrowHead> arrowHeads_;
  std::shared_ptr<InstancedMesh> arrowLamps_;
  std::shared_ptr<InstancedMesh> arrowHousing_;
  // --- 2.4 (N5): the heads of arrow signals per turn – three arrow lamps (red, amber, green) beside the main head ---
  std::vector<Head> turnHeads_;
  std::shared_ptr<InstancedMesh> turnLamps_;
  std::shared_ptr<InstancedMesh> turnHousing_;
  struct HiddenPole {
    std::weak_ptr<InstancedMesh> housing;
    std::weak_ptr<InstancedMesh> lamps;
    int housingIdx = 0;
    Matrix4 savedHousing;
    std::array<Matrix4, 3> savedLamps{};
  };
  std::vector<HiddenPole> hiddenPoles_;

 public:
  /** (for the tests) how many heads of arrow signals per turn stand, and what lamp `k` (0 red, 1 amber, 2 green) of head `i` shows now – its colour as 0xRRGGBB */
  size_t turnHeadCount() const { return turnHeads_.size(); }
  int turnLampColour(size_t i, int k) const;
};

}  // namespace fs
