// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render engine sim world game core platform geo
// Origin: tests/sim/pedestrians.test.ts @ v1.7.7 (the case of the looks)
/**
 * Who they are follows from how they look: render/people decides the look, sim/pedestrians reads the
 * age from the look number – the two are held together here.  And the renderer shows a crowd.
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "render/expvehicle.h"
#include "render/people.h"
#include "sim/pedestrians.h"
#include "tests/vehicle_harness.h"

using namespace fs;
using fs::harness::ok;
using fs::harness::test;

int main() {
  std::printf("render_people_test (tests/sim/pedestrians.test.ts: the looks)\n");
  test("who they are follows from how they look: the old walk slower, children quicker (render/people decides the look)");
  for (int id = 0; id < 3000; id += 7) {
    const Look L = lookOf(id);
    const int age = ageOfLook(id);
    ok((age == AGE::CHILD) == (L.scale < 0.89), "child or not: look " + std::to_string(id));
    ok((age == AGE::OLD) == (L.stoop >= 0.1), "old or not: look " + std::to_string(id));
  }
  test("the renderer poses a crowd: six parts, as many instances as people (and what they carry)");
  expvehicle::setEnabled(false);
  PeopleRenderer r(8);
  std::vector<PersonPose> people;
  for (int i = 0; i < 5; i++) {
    PersonPose p;
    p.x = i * 2.0;
    p.z = -i;
    p.walk = i % 2 == 0 ? i * 3.1 : -1;
    p.look = i * 101;
    p.umbrella = i == 3;
    people.push_back(p);
  }
  r.update(people, 1.5);
  ok(r.group->children.size() == 6, "six parts");
  int shown = 0;
  for (const auto& c : r.group->children) shown += c->visible ? 1 : 0;
  ok(shown >= 5, "the body parts are shown");

  test("walking stride swings the forward leg strictly ahead along (-sin yaw, -cos yaw), and standing has no frozen stride");
  const Look L0 = lookOf(42);
  // Choose walk so phase = (walk / scale / stride) * 2*pi + seed * 6.283 = pi/2 (right thigh at max forward swing, sin = +1).
  constexpr double PI_V = 3.14159265358979323846;
  const double targetPhase = PI_V * 0.5 + 4.0 * PI_V;
  const double walkForwardR = ((targetPhase - L0.seed * 6.283) / (2.0 * PI_V)) * L0.scale * L0.stride;
  for (const double yaw : {0.0, PI_V * 0.5, PI_V, -PI_V / 3.0}) {
    PersonPose p;
    p.x = 12.0;
    p.y = 0.0;
    p.z = -8.0;
    p.yaw = yaw;
    p.walk = walkForwardR;
    p.look = 42;
    r.update({p}, 0.0);
    const auto kneeR = r.kneeWorldPos(0, true);
    const auto kneeL = r.kneeWorldPos(0, false);
    const auto ankleR = r.ankleWorldPos(0, true);
    const auto ankleL = r.ankleWorldPos(0, false);
    ok(kneeR && kneeL && ankleR && ankleL, "leg joint positions available");
    const double fx = -std::sin(yaw);
    const double fz = -std::cos(yaw);
    const double kAdvR = (kneeR->x - p.x) * fx + (kneeR->z - p.z) * fz;
    const double kAdvL = (kneeL->x - p.x) * fx + (kneeL->z - p.z) * fz;
    const double aAdvR = (ankleR->x - p.x) * fx + (ankleR->z - p.z) * fz;
    const double aAdvL = (ankleL->x - p.x) * fx + (ankleL->z - p.z) * fz;
    ok(kAdvR > 0.05 && kAdvL < -0.05 && kAdvR > kAdvL + 0.15, "right knee swings ahead along facing direction");
    ok(aAdvR > aAdvL + 0.2, "right foot leads left foot along facing direction");
  }
  {
    PersonPose stand;
    stand.x = 5.0;
    stand.z = -3.0;
    stand.yaw = 0.7;
    stand.walk = -1;
    stand.look = 42;
    r.update({stand}, 0.0);
    const auto kneeR = r.kneeWorldPos(0, true);
    const auto kneeL = r.kneeWorldPos(0, false);
    ok(kneeR && kneeL, "standing knee positions available");
    const double fx = -std::sin(stand.yaw);
    const double fz = -std::cos(stand.yaw);
    const double diff = std::abs(((kneeR->x - kneeL->x) * fx) + ((kneeR->z - kneeL->z) * fz));
    ok(diff < 0.08, "standing person has no frozen walking stride");
  }

  r.update({}, 2);
  for (const auto& c : r.group->children) ok(!c->visible, "nobody: nothing shown");
  std::printf("ok\n");
  return 0;
}
