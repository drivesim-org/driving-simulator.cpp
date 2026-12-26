// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/audio/siren.ts @ v1.7.7
/**
 * The two-tone horn of the emergency vehicles – the German Einsatzhorn
 * ("Martinshorn"): two tones a pure fourth apart in turn, here a′ and d″
 * (440 and 587 Hz), within the range the standard (DIN 14610) allows.
 */
#pragma once

#include <cmath>
#include <map>
#include <unordered_set>
#include <vector>

#include "audio/doppler.h"
#include "platform/audio.h"

namespace fs {

/** the two tones (Hz): a′ and d″, a pure fourth */
inline constexpr double SIREN_LOW = 440;
inline constexpr double SIREN_HIGH = 587.33;
/** how long each of the two tones lasts (s) */
inline constexpr double SIREN_TONE = 0.7;

/** The tone of a horn `t` seconds into its play (Hz, before the Doppler effect): the high one first, then the low one. */
double sirenTone(double t, double pitch = 1);

/** How loud a horn is heard `d` metres away (1 within 12 m, then 6 dB less for each doubling of the distance). */
double sirenLevel(double d);

namespace sirenDetail {

/** `car.em`, however the car keeps it (an optional, a pointer): a pointer to it, or null */
template <class Em>
auto emOf(const Em& em) -> decltype(&*em) {
  return em ? &*em : nullptr;
}

}  // namespace sirenDetail

class Sirens {
 public:
  /**
   * Every frame: the cars of the traffic (those on a call sound), the
   * listener, whether the listener sits in a closed cab, and how the
   * listener moves (m/s, x and z).
   */
  template <class Cars, SirenEar Ear>
  void update(const AudioContext& ctx, const AudioNode& out, const Cars& cars, const Ear& ear, bool inside, double vx = 0, double vz = 0) {
    if (!ctx || !out || ctx.state() != "running") return;
    const double ex = ear.position.x;
    const double ez = ear.position.z;
    std::vector<Near>& near = near_;
    near.clear();
    for (const auto& item : cars) {
      const auto& car = sirenDetail::carOf(item);
      const auto* em = sirenDetail::emOf(car.em);
      if (!em || !em->call) continue;
      const double d = std::hypot(car.x - ex, car.z - ez);
      if (d < 1200) near.push_back(Near{static_cast<int>(car.id), car.x, car.z, car.yaw, car.v, em->phase, em->pitch, d});
    }
    // the listener's right, along the ground (the camera's x axis)
    const auto& m = ear.matrixWorld.elements;
    sound(ctx, out, ex, ez, m[0], m[2], inside, vx, vz);
  }

  /** Silence every horn at once (the drive is over). */
  void stop();

 private:
  struct Voice {
    std::vector<OscillatorNode> osc;
    BiquadFilterNode body;
    BiquadFilterNode dull;
    GainNode level;
    /** (empty: the browser has no panner) */
    StereoPannerNode pan;
    double phase = 0;
    double pitch = 1;
    double quiet = 0;
  };
  struct Near {
    int id;
    double x, z, yaw, v;
    double phase, pitch;
    double d;
  };

  std::map<int, Voice> voices_;
  std::vector<Near> near_;
  std::unordered_set<int> heard_;
  double last_ = 0;

  void sound(const AudioContext& ctx, const AudioNode& out, double ex, double ez, double m0, double m2, bool inside, double vx, double vz);
  Voice voice(const AudioContext& ctx, const AudioNode& out, double phase, double pitch);
};

}  // namespace fs
