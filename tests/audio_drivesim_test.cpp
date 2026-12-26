// SPDX-License-Identifier: AGPL-3.0-only
// LINK: audio core platform
/**
 * Unit tests for DriveSim-specific audio modules moved out of Progressive Engine:
 * German DIN 14610 Martinshorn (`audio/siren.h`) and railway level-crossing bell (`audio/crossingbell.h`).
 */
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <vector>

#include "audio/audio.h"
#include "audio/crossingbell.h"
#include "audio/siren.h"
#include "platform/audio.h"
#include "platform/native/audio_native.h"
#include "platform/native/native.h"

using namespace fs;

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();

struct Emergency {
  bool call = true;
  double pitch = 1, phase = 0;
};
struct Car {
  int id = 0;
  double x = 0, z = 0, yaw = 0, v = 0;
  std::optional<Emergency> em = std::nullopt;
};
struct Ear {
  struct {
    double x = 0, y = 0, z = 0;
  } position;
  struct {
    std::array<double, 16> elements = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  } matrixWorld;
};

void theHorn() {
  assert(sirenTone(0.1) == SIREN_HIGH);
  assert(sirenTone(0.1 + SIREN_TONE) == SIREN_LOW);
  assert(sirenTone(0.1 + 2 * SIREN_TONE) == SIREN_HIGH);
  assert(std::abs(SIREN_HIGH / SIREN_LOW - 4.0 / 3) < 0.002);
  assert(doppler(20, 0) > 1.05 && doppler(-20, 0) < 0.95);
  assert(std::abs(doppler(0, 0) - 1) < 1e-9);
  assert(doppler(0, 15) > 1);
  assert(sirenLevel(5) == 1);
  assert(std::abs(sirenLevel(48) - 0.25) < 1e-9);

  GameAudio a;
  Sirens sirens;
  Ear ear;
  std::vector<Car> cars = {
      Car{1, 0, -100, 0, 20, Emergency{true, 1, 0}},
      Car{2, 60, 0, 0, 0, Emergency{false, 1, 0}},
      Car{3, 300, 0, 0, 0, std::nullopt},
      Car{4, 40, 0, 0, 0, Emergency{true, 1.02, 0.3}},
      Car{5, -200, 0, 0, 0, Emergency{true, 1, 0}},
      Car{6, 0, 900, 0, 0, Emergency{true, 1, 0}},
      Car{7, 0, 5000, 0, 0, Emergency{true, 1, 0}},
  };
  sirens.update(a.context(), a.masterGain(), cars, ear, false);
  a.start();
  const AudioContext ctx = a.context();
  const int made = audioNative::created(ctx);
  a.suspend();
  sirens.update(ctx, a.masterGain(), cars, ear, false);
  assert(audioNative::created(ctx) == made);
  a.start();
  plat::native::advance(100);
  sirens.update(ctx, a.masterGain(), cars, ear, false, 0, 0);
  assert(audioNative::created(ctx) == made + 3 * 9);
  const std::vector<const audioNative::NodeInfo*> all = audioNative::nodes(ctx);
  std::vector<const audioNative::NodeInfo*> horns, pans, levels;
  for (size_t i = all.size() - 27; i < all.size(); i++) {
    if (all[i]->kind == "osc") horns.push_back(all[i]);
    if (all[i]->kind == "panner") pans.push_back(all[i]);
  }
  assert(horns.size() == 6 && pans.size() == 3);
  for (const audioNative::NodeInfo* h : horns) assert(h->started == 0 && !h->released);
  const double now = ctx.currentTime();
  {
    const audioNative::ParamEvent* f = horns[0]->param("frequency").last("target");
    assert(f && std::abs(f->value - sirenTone(now + 0.3, 1.02)) < 1e-9 && f->time == now);
    assert(horns[0]->type == "sawtooth" && horns[1]->type == "square");
    assert(std::abs(horns[1]->param("frequency").last("target")->value - f->value * 1.007) < 1e-9);
    assert(std::abs(pans[0]->param("pan").last("target")->value - 0.8) < 1e-12);
  }
  {
    const audioNative::ParamEvent* f = horns[2]->param("frequency").last("target");
    const double source = (-std::sin(0.0) * 0 - std::cos(0.0) * 1) * 20;
    assert(f && std::abs(f->value - sirenTone(now, 1) * doppler(source, 0)) < 1e-9);
    assert(std::abs(pans[1]->param("pan").last("target")->value) < 1e-12);
  }
  assert(std::abs(pans[2]->param("pan").last("target")->value - -0.8) < 1e-12);
  for (size_t i = all.size() - 27; i < all.size(); i++)
    if (all[i]->kind == "gain" && all[i]->param("gain").count("target") > 0) levels.push_back(all[i]);
  assert(levels.size() == 3);
  assert(std::abs(levels[0]->param("gain").last("target")->value - sirenLevel(40) * 0.22) < 1e-12);
  assert(std::abs(levels[1]->param("gain").last("target")->value - sirenLevel(100) * 0.22) < 1e-12);
  plat::native::advance(16);
  sirens.update(ctx, a.masterGain(), cars, ear, true, 0, 0);
  assert(audioNative::created(ctx) == made + 27);
  assert(std::abs(levels[0]->param("gain").last("target")->value - sirenLevel(40) * 0.12) < 1e-12);
  for (Car& c : cars) c.em.reset();
  for (int i = 0; i < 60; i++) {
    plat::native::advance(50);
    sirens.update(ctx, a.masterGain(), cars, ear, true);
  }
  for (const audioNative::NodeInfo* h : horns) assert(h->stopped >= 0 && h->outputs.empty() && h->released);
  for (const audioNative::NodeInfo* p : pans) assert(p->outputs.empty() && p->released);
  cars[0].em = Emergency{true, 1, 0};
  plat::native::advance(16);
  sirens.update(ctx, a.masterGain(), cars, ear, false);
  assert(audioNative::created(ctx) == made + 36);
  sirens.stop();
  const std::vector<const audioNative::NodeInfo*> after = audioNative::nodes(ctx);
  for (size_t i = after.size() - 9; i < after.size(); i++) assert(after[i]->released);
  std::vector<const Car*> byPointer = {&cars[0]};
  sirens.update(ctx, a.masterGain(), byPointer, ear, false);
  assert(audioNative::created(ctx) == made + 45);
  sirens.stop();
}

void theCrossingBell() {
  GameAudio a;
  CrossingBell bell(a);
  bell.update(20);
  a.start();
  const AudioContext ctx = a.context();
  plat::native::advance(20000);
  plat::native::drain();
  const int ended0 = audioDetail::endedCount();

  int made = audioNative::created(ctx);
  const int osc0 = audioNative::made(ctx, "osc");
  for (int i = 0; i < 120; i++) {
    plat::native::advance(1000.0 / 60);
    bell.update(30);
  }
  const int strokes = (audioNative::made(ctx, "osc") - osc0) / 2;
  assert(strokes >= 6 && strokes <= 8);
  assert(audioNative::created(ctx) == made + strokes * 5);
  {
    const std::vector<const audioNative::NodeInfo*> all = audioNative::nodes(ctx);
    const audioNative::NodeInfo* g = all[all.size() - 5];
    const audioNative::ParamInfo& env = g->param("gain");
    assert(g->kind == "gain" && env.count("linear") == 1 && env.count("exp") == 1);
    assert(std::abs(env.last("linear")->value - 0.11 * (14.0 / 30)) < 1e-12);
    assert(all[all.size() - 4]->kind == "osc" && all[all.size() - 4]->param("frequency").value == 1480 && all[all.size() - 2]->kind == "osc" && all[all.size() - 2]->param("frequency").value == 3960);
  }
  made = audioNative::created(ctx);
  for (int i = 0; i < 60; i++) {
    plat::native::advance(1000.0 / 60);
    bell.update(500);
    bell.update(INF);
  }
  assert(audioNative::created(ctx) == made);
  assert(audioDetail::endedCount() == ended0 + strokes);
  plat::native::drain();
  assert(audioDetail::endedCount() == ended0);
  {
    const std::vector<const audioNative::NodeInfo*> all = audioNative::nodes(ctx);
    for (size_t i = 45; i < all.size(); i++)
      if (all[i]->kind == "osc") assert(all[i]->outputs.empty() && all[i]->released);
  }
}

}  // namespace

int main() {
  theHorn();
  theCrossingBell();
  std::printf("audio_drivesim_test: ok\n");
  return 0;
}
