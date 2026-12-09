// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0 (lane c, request 13 – not in 1.7.7): what the wheels throw up besides the skid marks (render/skidmarks.h)
 * and the splash in water (game/wading.h) – in the drive and in its replay, from the same numbers:
 *
 *  - **tyre smoke**: a locked or spinning wheel on a dry, hard road – pale puffs that rise and thin out;
 *  - **dust**: on dry loose ground (gravel, earth, a field track) at speed, more when the wheel slips;
 *  - **spray**: a fine mist behind each wheel on a wet road, from about 30 km/h.
 *
 * One pool of soft round points (as the water's spray), one draw call, nothing sent to the GPU while nothing is
 * in the air.  The draws come from a generator of its own (not the game's): the same wheels give the same cloud,
 * which the movie renderer needs (two renders of a scene are the same pictures).
 */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "engine/engine.h"

namespace fs {

class WheelFx {
 public:
  /** add this to the scene */
  std::shared_ptr<Points> points;
  /** how bright the light is (1 = a clear day) */
  double light = 1;
  const int capacity;

  explicit WheelFx(int capacity = 700);
  WheelFx(const WheelFx&) = delete;
  WheelFx& operator=(const WheelFx&) = delete;

  struct Wheel {
    bool contact = false;
    /** where the tyre touches the ground */
    double x = 0, y = 0, z = 0;
    /** how much rubber it leaves (SkidMarks::strength: 0 … 1) */
    double slide = 0;
    /** its slip ratio (+ spinning, − braking) */
    double slip = 0;
    /** on a road or paved ground */
    bool hard = true;
    /** the water it stands in (m): in water the splash is wading's */
    double water = 0;
  };
  struct Input {
    std::array<Wheel, 4> wheels{};
    /** the vehicle's speed (m/s, − backwards) and heading */
    double speed = 0;
    double yaw = 0;
    /** how wet the road is and how much snow lies (0 … 1) */
    double wet = 0;
    double snow = 0;
  };

  /** Puffs of smoke a second from a wheel sliding with `slide` (0 … 1) on a hard road `wet` (0 … 1). */
  static double smokeRate(double slide, double wet);
  /** Puffs of dust a second from a wheel on loose ground at `speed` m/s slipping by `slip`. */
  static double dustRate(double speed, double slip, double wet, double snow);
  /** Puffs of mist a second from a wheel on a hard road `wet` (0 … 1) at `speed` m/s. */
  static double sprayRate(double speed, double wet);

  /** Once a frame: `in` the wheels (null: none on the ground – the clouds only drift away). */
  void update(double dt, const Input* in);
  /** Gone at once (a new drive, a jump in a replay). */
  void clear();

  /** the particles in the air now – all, and of a kind (0 smoke, 1 dust, 2 spray) */
  int count() const { return live_; }
  int count(int kind) const;

 private:
  struct Particle {
    double x = 0, y = 0, z = 0, vx = 0, vy = 0, vz = 0;
    double age = 1, life = 0, size0 = 0, size1 = 0, alpha = 0;
    int kind = 0;
  };
  void emit(const Particle& p);
  double draw();

  std::vector<Particle> pool_;
  int live_ = 0;
  int next_ = 0;
  uint32_t seed_ = 0x2600c;
  std::array<std::array<double, 3>, 4> carry_{};
  GeometryPtr geo_;
  MaterialPtr mat_;
  AttrPtr pos_, size_, tint_;
  UniformPtr uViewH_ = uniform(800.0);
  UniformPtr uLight_ = uniform(1.0);
};

}  // namespace fs
