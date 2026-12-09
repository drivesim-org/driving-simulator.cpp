// LINK: game sim render world core platform engine i18n audio input geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 13): the wheels' part of a replay's frame – written and read back, read between two
 * frames, refused when it is of a layout this version does not know – and a drive recorded without it (2.5.0 and
 * before: no `fx` in any frame) still plays: the vehicle, the traffic, the trams, only no wheel effects.  The
 * packed look between two frames: the wheels turn on, the flags and gears stay the earlier frame's.
 */
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "game/replay.h"
#include "render/wheelfx.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

static ReplayPart part(std::vector<float> v) { return std::make_shared<const std::vector<float>>(std::move(v)); }

static ReplayFx wheelsAt(double x, double skid) {
  ReplayFx fx;
  fx.speed = 12;
  fx.yaw = 0.3;
  fx.lean = 0.2;
  fx.dirt = 0.4;
  fx.wet = 0.5;
  fx.rpm = 3000;
  fx.load = 0.5;
  fx.engine = true;
  fx.radius = 0.32;
  for (size_t i = 0; i < 4; i++) {
    WheelState& w = fx.wheels[i];
    w.contact = i != 3;
    w.skid = skid;
    w.slipRatio = -0.25;
    w.hx = x + (i % 2 ? 0.75 : -0.75);
    w.hy = 0.32;
    w.hz = i < 2 ? -1.3 : 1.3;
    w.grip = 0.9;
    fx.water[i] = 0.1 * static_cast<double>(i);
    fx.hard[i] = i != 2;
  }
  return fx;
}

int main() {
  // ---- the wheels' part: written, read back
  {
    const ReplayFx a = wheelsAt(100, 0.8);
    const std::vector<float> p = packFx(a);
    CHECK(p.size() == static_cast<size_t>(FX_HEAD + 4 * FX_WHEEL_FIELDS), "%zu numbers", p.size());
    ReplayFx b;
    CHECK(unpackFx(p, b), "the part is not read back");
    CHECK(std::abs(b.speed - 12) < 1e-6 && std::abs(b.lean - 0.2) < 1e-6 && std::abs(b.dirt - 0.4) < 1e-6 && std::abs(b.wet - 0.5) < 1e-6 && b.engine && std::abs(b.radius - 0.32) < 1e-6,
          "the head: %.2f %.2f %.2f %.2f", b.speed, b.lean, b.dirt, b.wet);
    CHECK(b.wheels[0].contact && !b.wheels[3].contact && std::abs(b.wheels[1].hx - 100.75) < 1e-4 && std::abs(b.wheels[0].skid - 0.8) < 1e-6 && std::abs(b.wheels[0].slipRatio + 0.25) < 1e-6,
          "the wheels: %.2f %.2f", b.wheels[1].hx, b.wheels[0].skid);
    CHECK(b.hard[0] && !b.hard[2] && std::abs(b.water[3] - 0.3) < 1e-6, "ground and water");
    // a newer layout, a cut-off part: not read (the replay then plays without the wheels' effects)
    std::vector<float> newer = p;
    newer[0] = static_cast<float>(REPLAY_FX_VERSION + 1);
    CHECK(!unpackFx(newer, b), "a newer layout was read");
    std::vector<float> cut(p.begin(), p.begin() + 20);
    CHECK(!unpackFx(cut, b), "a cut-off part was read");
    // between two: the places and the slide in between, what is on the ground as in the first
    const ReplayFx m = mixFx(a, wheelsAt(104, 0.2), 0.25);
    CHECK(std::abs(m.wheels[0].hx - 100.25) < 1e-6 && std::abs(m.wheels[0].skid - 0.65) < 1e-6 && m.wheels[0].contact && !m.wheels[3].contact, "mixed: %.3f %.3f", m.wheels[0].hx, m.wheels[0].skid);
  }

  // ---- a drive recorded by 2.5.0: no frame has the wheels – it plays as it did
  {
    Recorder r;
    r.clear("car");
    VisualPacker& look = r.look;
    double speedKmh = 30;
    std::string gear = "D";
    bool braking = false;
    std::vector<double> wheelSpin = {0, 0, 0, 0};
    const PackedFields fields = {{"speedKmh", &speedKmh}, {"gear", &gear}, {"braking", &braking}, {"wheelSpin", &wheelSpin}};
    for (int i = 0; i <= 20; i++) {
      ReplayFrame f;
      f.t = i * 0.1;
      f.pose = {static_cast<float>(i), 0, 0, 0, 0, 0, 1};
      speedKmh = 30 + i;
      wheelSpin = {i * 2.0, i * 2.0, i * 2.0, i * 2.0};
      braking = i >= 10;
      gear = i >= 10 ? "N" : "D";
      f.look = part(look.pack(fields));
      if (i % 2 == 0) f.cars = part({7, 0, static_cast<float>(10 + i), 0, 0, 0, 0, 0, 0, 0, 10, 255, -1});
      r.push(std::move(f));
    }
    ReplayView v(r);
    CHECK(v.seeks == 0, "seeks %d", v.seeks);
    v.seek(0.95);
    CHECK(v.seeks == 1, "a seek is not counted (%d)", v.seeks);
    const auto fr = v.frame();
    CHECK(fr && std::abs(v.pose[0] - 9.5) < 1e-4, "the vehicle at %.2f", v.pose[0]);
    v.traffic();
    CHECK(v.carList.size() == 1 && std::abs(v.carList[0]->x - 19.5) < 0.01, "the traffic: %zu cars", v.carList.size());
    CHECK(!v.fx(), "wheels where none were recorded");
    // the look between the frames 9 and 10: the wheels and the needle in between, the gear and the brake light of frame 9
    if (fr) {
      const std::vector<float> mixed = look.mix(*fr->a->look, *fr->b->look, fr->u, {"speedKmh", "wheelSpin", "gear", "braking"});
      look.unpack(mixed, fields);
      CHECK(std::abs(speedKmh - 39.5) < 1e-4 && std::abs(wheelSpin[2] - 19) < 1e-4, "the look is not in between: %.2f km/h, the wheel at %.2f", speedKmh, wheelSpin[2]);
      CHECK(gear == "D" && !braking, "the gear (%s) or the brake light was mixed", gear.c_str());
      // (nothing named: the earlier frame's look)
      look.unpack(look.mix(*fr->a->look, *fr->b->look, fr->u, {}), fields);
      CHECK(speedKmh == 39 && wheelSpin[2] == 18, "nothing named: %.2f", speedKmh);
    }
    // played to its end
    v.seek(0);
    for (int i = 0; i < 200 && v.playing; i++) v.advance(1.0 / 60);
    CHECK(!v.playing && std::abs(v.t - 2.0) < 1e-9, "it ends at %.2f", v.t);
  }

  // ---- with the wheels: between two frames, and whole where the next frame has none
  {
    Recorder r;
    r.clear("car");
    for (int i = 0; i < 3; i++) {
      ReplayFrame f;
      f.t = i * 0.1;
      if (i < 2) f.fx = part(packFx(wheelsAt(100 + i * 2.0, i ? 0.4 : 0.8)));
      r.push(std::move(f));
    }
    ReplayView v(r);
    v.seek(0.05);
    const auto fx = v.fx();
    CHECK(fx && std::abs(fx->wheels[0].hx - 100.25) < 1e-4 && std::abs(fx->wheels[0].skid - 0.6) < 1e-5, "between two: %.3f", fx ? fx->wheels[0].hx : -1);
    v.seek(0.15);
    const auto last = v.fx();
    CHECK(last && std::abs(last->wheels[0].hx - 101.25) < 1e-4, "the next frame has none: as recorded (%.3f)", last ? last->wheels[0].hx : -1);
    v.seek(0.2);
    CHECK(!v.fx(), "a frame without wheels gave some");
  }

  // ---- the smoke, the dust and the spray the wheels make: how much, where, and the same twice
  {
    CHECK(WheelFx::smokeRate(0.2, 0) == 0 && WheelFx::smokeRate(0.9, 0) > 20 && WheelFx::smokeRate(0.9, 0.7) == 0, "smoke: a slide on a dry road only");
    CHECK(WheelFx::dustRate(15, 0, 0, 0) > 8 && WheelFx::dustRate(15, 0, 0.5, 0) == 0 && WheelFx::dustRate(15, 0, 0, 0.5) == 0 && WheelFx::dustRate(1, 0, 0, 0) == 0 && WheelFx::dustRate(1, 0.5, 0, 0) > 5,
          "dust: dry loose ground, at speed or spinning");
    CHECK(WheelFx::sprayRate(20, 0.8) > 10 && WheelFx::sprayRate(20, 0.1) == 0 && WheelFx::sprayRate(4, 0.8) == 0, "spray: a wet road at speed");
    const auto run = [](bool hard, double wet, double slide, int kind) {
      WheelFx fx;
      WheelFx::Input in;
      in.speed = 18;
      in.wet = wet;
      for (size_t i = 0; i < 4; i++) in.wheels[i] = WheelFx::Wheel{.contact = true, .x = i % 2 ? 0.8 : -0.8, .y = 0, .z = i < 2 ? -1.3 : 1.3, .slide = slide, .slip = 0, .hard = hard, .water = 0};
      for (int f = 0; f < 30; f++) fx.update(1.0 / 60, &in);
      const int n = fx.count(kind);
      const int all = fx.count();
      // (the vehicle gone: the cloud thins out and is gone)
      for (int f = 0; f < 60 * 5; f++) fx.update(1.0 / 60, nullptr);
      return std::array<int, 3>{n, all, fx.count()};
    };
    const auto smoke = run(true, 0, 0.9, 0), dust = run(false, 0, 0, 1), spray = run(true, 0.8, 0, 2), none = run(true, 0, 0, 0);
    std::printf("in half a second: %d smoke, %d dust, %d spray; a rolling tyre on a dry road %d\n", smoke[0], dust[0], spray[0], none[1]);
    CHECK(smoke[0] > 20 && smoke[0] == smoke[1], "a slide on a dry road: %d puffs of smoke of %d", smoke[0], smoke[1]);
    CHECK(dust[0] > 10 && dust[0] == dust[1], "loose ground: %d of dust of %d", dust[0], dust[1]);
    CHECK(spray[0] > 10 && spray[0] == spray[1], "a wet road: %d of spray of %d", spray[0], spray[1]);
    CHECK(none[1] == 0, "a rolling tyre on a dry road throws up %d", none[1]);
    CHECK(smoke[2] == 0 && dust[2] == 0 && spray[2] == 0, "the clouds never go: %d %d %d", smoke[2], dust[2], spray[2]);
    CHECK(run(true, 0, 0.9, 0) == smoke, "the same wheels gave another cloud");
  }

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("replay_format: ok\n");
  return 0;
}
