// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2.3, issue #6 item 10 (not in 1.7.7): skid marks – a tyre that slides on the asphalt (drifting, a locked or
 * nearly locked wheel under hard braking) leaves a dark strip of rubber that stays on the road for a while.
 *
 * How it is drawn, cheaply and in bounded memory: one mesh of `CAPACITY` short quads, used as a ring – the oldest
 * piece is laid anew when all are taken – lying just above the road (polygon offset, like the snow tracks), its
 * alpha in the vertex colours: as dark as the tyre slid, then, after `hold` seconds, fading out over `fade` seconds
 * (the alphas are worked out again twice a second).  One draw call; nothing is built when no tyre slides.
 *
 * Which wheels: those of the vehicle the player drives (sim/vehicle's four, whatever the vehicle – car, van, truck,
 * bus, tractor, motorcycle), where the ground under the tyre is a road or paved (`paved`).
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <vector>

#include "engine/engine.h"
#include "sim/vehicle/types.h"

namespace fs {

class SkidMarks {
 public:
  /** how many pieces of a mark there are at most (each 0.3 – 0.6 m of one tyre's track) */
  static constexpr int CAPACITY = 2400;
  /** add this to the scene */
  std::shared_ptr<Mesh> mesh;
  /** how long a mark stays as dark as it was laid (s), and how long it then takes to fade away (s) */
  double hold = 90;
  double fade = 60;

  SkidMarks();
  SkidMarks(const SkidMarks&) = delete;
  SkidMarks& operator=(const SkidMarks&) = delete;

  /** what update needs of the vehicle (null wheels: no vehicle on its wheels – on foot, flying, a tram) */
  struct Wheels {
    const std::array<WheelState, 4>* wheels = nullptr;
    double wheelRadius = 0.3;
    /** the tyres' width (m) */
    double width = 0.2;
    /** the tyre's slip ratio at its peak grip (VehicleSpec::slipRatioPeak): beyond it a braking wheel leaves rubber */
    double slipRatioPeak = 0.1;
    /** the vehicle's speed (m/s) */
    double speed = 0;
  };

  /**
   * Once a frame: the game's time (s), the wheels, and whether a point is on a road or paved ground (a mark is
   * laid only there; null: everywhere).
   */
  void update(double time, const Wheels& w, const std::function<bool(double x, double y, double z)>& paved);

  /** How much rubber a wheel leaves now (0 none … 1 a full slide). */
  static double strength(const WheelState& wh, double slipRatioPeak, double speed);

  /** Every mark gone (a new map, a jump elsewhere). */
  void clear();
  /** how many pieces are on the road now (fully faded ones not counted) */
  int count() const;

 private:
  struct Trail {
    bool on = false;
    double x = 0, y = 0, z = 0, a = 0;
  };
  void lay(int wheel, double x, double y, double z, double a, double width, double time);
  void refade(double time);

  std::array<Trail, 4> trail_{};
  AttrPtr pos_, col_;
  std::vector<double> born_;
  std::vector<float> alpha_;
  int next_ = 0;
  int used_ = 0;
  double fadedAt_ = -1;
};

}  // namespace fs
