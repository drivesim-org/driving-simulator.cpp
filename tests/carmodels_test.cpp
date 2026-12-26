// LINK: game sim render i18n audio input engine world core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 lane cars: the real cars of issue #9 (sim/vehicle/carmodels.h, render/carshapes.h).
 *
 *  - their bodies: as long, wide and high as the real car's data sheet says, the wheelbase too; the shell's landmarks
 *    in their order; the glass above the belt line; the lamps and the grille on the flat end faces, inside each face's
 *    outline; the shell built once per body;
 *  - their parts: merged by material they are drawn with as many meshes as the driving-school compact (the budget of
 *    docs/VEHICLE-PARTS.md) – printed per car;
 *  - their physics: the mass, the measures and the power of the data sheet; the top speed within 12 % of the real
 *    car's and the time to 100 km/h within reason; they pull away, stop and stay upright in a tight bend, with every
 *    gearbox and their weakest and strongest engine;
 *  - the traffic: each car by its share, the same car for the same number, no random number drawn;
 *  - the game: the car of class B as a real car (measures, circles, powers kept under its own key), the setting
 *    saved and read back.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "game/settings.h"
#include "game/vehicles.h"
#include "render/car.h"
#include "render/carBody.h"
#include "render/carshapes.h"
#include "sim/traffic.h"
#include "sim/vehicle/carmodels.h"
#include "physics/vehicle/index.h"
#include "tests/vehicle_harness.h"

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

namespace {

Box3 boxOf(const BufferGeometry& g) {
  Box3 box;
  const AttrPtr p = g.getAttribute("position");
  for (size_t i = 0; i < p->count(); i++) box.expandByPoint(Vector3(p->getX(i), p->getY(i), p->getZ(i)));
  return box;
}

bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

/** half the width of a flat end face at height y (its outline bottom → top, as car.cpp halfWidthAt); 0: above or below it */
double halfWidthAt(const std::vector<std::array<double, 2>>& outline, double y) {
  double w = 1e9;
  for (size_t i = 0; i + 1 < outline.size(); i++) {
    const auto& [x0, y0] = outline[i];
    const auto& [x1, y1] = outline[i + 1];
    if (y0 == y1 || y < std::min(y0, y1) || y > std::max(y0, y1)) continue;
    w = std::min(w, x0 + ((x1 - x0) * (y - y0)) / (y1 - y0));
  }
  return w == 1e9 ? 0 : w;
}

int meshes(Object3D& top) {
  int n = 0;
  top.traverse([&n](Object3D& o) {
    if (o.visible && (o.type == ObjectType::Mesh || o.type == ObjectType::InstancedMesh)) n++;
  });
  return n;
}

/** the real car's top speed (km/h) and time to 100 km/h (s), engine as it comes – from its data sheet */
struct Sheet {
  double vmax;
  double to100;
};
const std::map<std::string, Sheet> SHEETS = {
    {"golf4", {188, 11.0}}, {"golf4v", {186, 11.4}}, {"bora", {192, 11.4}}, {"polo3", {160, 14.9}}, {"lupo", {152, 18.0}},
    {"t4", {158, 17.6}},    {"sharan", {180, 13.9}}, {"a3", {192, 10.9}},   {"a4", {205, 10.5}},    {"a4avant", {200, 10.9}},
    // part G
    {"e39", {220, 10.2}},   {"e39t", {218, 10.6}},   {"e38", {227, 9.6}},    {"w202", {200, 11.0}},   {"w210", {206, 11.4}},
    {"w140", {230, 9.4}},   {"astrag", {188, 11.5}}, {"astragc", {185, 12.0}}, {"zafira", {180, 12.5}}, {"vectrab", {200, 11.0}},
    {"corsab", {158, 14.0}}, {"omegab", {212, 10.9}}, {"omegabc", {208, 11.4}},
    // 2.7.0 / 3.0.0
    {"passat3b", {196, 11.3}}, {"passat3bg", {208, 9.9}}, {"kastenwagen", {156, 15.5}},
    // RWD burnout/donut hero car
    {"e39m5", {250, 5.3}},
};

void bodies() {
  std::printf("bodies\n");
  for (size_t i = 0; i < carModels().size(); i++) {
    const CarModel& m = carModels()[i];
    const CarDims* d = carModelDims(static_cast<int>(i));
    CHECK(d && d->shape && std::string(d->shape->id) == m.id, "%s: a body of its own shape", m.id.c_str());
    if (!d || !d->shape) continue;
    CHECK(carModelDims(m.id) == d, "%s: found by its id", m.id.c_str());
    const CarShell sh = buildCarShell(*d);
    const Box3 paint = boxOf(*sh.paint);
    CHECK(near(paint.max.z - paint.min.z, m.length, 0.005) && near(sh.zRear - sh.zFront, m.length, 1e-6), "%s: %.3f m long, the real car %.3f", m.id.c_str(), paint.max.z - paint.min.z, m.length);
    CHECK(near(paint.max.x - paint.min.x, m.width, 0.005), "%s: %.3f m wide, the real car %.3f", m.id.c_str(), paint.max.x - paint.min.x, m.width);
    CHECK(near(paint.max.y, m.height, 0.005) && paint.min.y > -1e-6, "%s: %.3f m high, the real car %.3f", m.id.c_str(), paint.max.y, m.height);
    CHECK(near(sh.zAxleR - sh.zAxleF, m.wheelbase, 1e-6), "%s: wheelbase %.3f", m.id.c_str(), sh.zAxleR - sh.zAxleF);
    CHECK(sh.zFront < sh.zAxleF && sh.zAxleF < sh.zCowl && sh.zCowl < sh.zRoofFront && sh.zRoofFront < sh.zPillarB && sh.zPillarB < sh.zRoofRear && sh.zRoofRear <= sh.zTail &&
              sh.zTail < sh.zRear - 0.1,
          "%s: the landmarks in their order (%.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f)", m.id.c_str(), sh.zFront, sh.zAxleF, sh.zCowl, sh.zRoofFront, sh.zPillarB, sh.zRoofRear, sh.zTail,
          sh.zRear);
    const Box3 glass = boxOf(*sh.glass);
    CHECK(glass.min.y > sh.cowlY - 0.05 && glass.max.y < sh.roofY + 1e-6 && glass.min.z > sh.zCowl - 1e-6 && glass.max.z < sh.zTail + 1e-6, "%s: the glass above the belt, inside the body",
          m.id.c_str());
    CHECK(sh.beltY > m.wheelRadius && sh.beltY < sh.roofY, "%s: belt line %.2f", m.id.c_str(), sh.beltY);
    // every point of the body along it within the car's measures
    const auto at = bodyProfile(*d);
    bool inside = true;
    for (double z = sh.zFront; z <= sh.zRear; z += 0.1)
      for (const auto& q : at(z)) inside = inside && q[0] >= 0 && q[0] <= m.width / 2 + 1e-9 && q[1] > 0.15 && q[1] <= m.height + 1e-9;
    CHECK(inside, "%s: the body's outline within its measures", m.id.c_str());
    // the lamps and the grille on the faces: inside each face's outline at their top and bottom
    const BodyShape& s = *d->shape;
    const double hw = m.width / 2;
    const auto onFace = [&](const BodyShape::Lamp& l, const std::vector<std::array<double, 2>>& outline, const char* what) {
      const double top = outline.back()[1];
      const double outer = l.x * hw + l.w / 2;
      const double room = std::min(halfWidthAt(outline, l.y - l.h / 2), halfWidthAt(outline, l.y + l.h / 2));
      CHECK(l.w > 0 && l.h > 0 && l.y - l.h / 2 > outline.front()[1] && l.y + l.h / 2 < top && outer <= room + 0.012, "%s: the %s on its face (out to %.3f of %.3f, %.2f…%.2f under %.2f)",
            m.id.c_str(), what, outer, room, l.y - l.h / 2, l.y + l.h / 2, top);
    };
    CHECK(s.faceLamps, "%s: its own lamps", m.id.c_str());
    onFace(s.head, sh.noseOutline, "headlamp");
    onFace(s.blink, sh.noseOutline, "front indicator");
    onFace(s.grille, sh.noseOutline, "grille");
    onFace(s.tail, sh.tailOutline, "tail lamp");
    onFace(s.tailBlink, sh.tailOutline, "rear indicator");
    onFace(s.reverse, sh.tailOutline, "reversing lamp");
    // the lettering strips below the lamps (they would hide them)
    for (const BodyShape::Lamp* l : {&s.head, &s.blink, &s.grille})
      CHECK(s.letterFront[1] <= l->y - l->h / 2 + 1e-9, "%s: the front lettering below the lamps", m.id.c_str());
    for (const BodyShape::Lamp* l : {&s.tail, &s.tailBlink, &s.reverse})
      CHECK(s.letterRear[1] <= l->y - l->h / 2 + 1e-9 || s.letterRear[0] >= l->y + l->h / 2 - 1e-9, "%s: the rear lettering clear of the lamps", m.id.c_str());
  }
}

void parts() {
  std::printf("parts: merged by material, as the traffic draws them (lettering on, no plates)\n");
  const auto count = [](const CarDims* d, bool merged) {
    CarExterior e(0x8c1d1d, CarExteriorOptions{.dims = d, .lettering = LETTERING, .merged = merged});
    return meshes(*e.group);
  };
  const int compact = count(nullptr, true);
  const int compactPlain = count(nullptr, false);
  std::printf("  driving-school compact: %d meshes (%d before merging)\n", compact, compactPlain);
  for (size_t i = 0; i < carModels().size(); i++) {
    const CarDims* d = carModelDims(static_cast<int>(i));
    const int plain = count(d, false);
    const int merged = count(d, true);
    std::printf("  %-20s %d meshes (%d before merging)\n", carModels()[i].name.c_str(), merged, plain);
    CHECK(merged == compact && plain == compactPlain, "%s: the compact's budget (%d / %d meshes, the compact %d / %d)", carModels()[i].id.c_str(), merged, plain, compact, compactPlain);
    // (and with the far level of the traffic – docs/VEHICLE-PARTS.md §3: near and far, as the compact's)
    CarExterior withFar(0x8c1d1d, CarExteriorOptions{.dims = d, .lettering = LETTERING, .merged = true, .far = 40});
    CarExterior compactFar(0x8c1d1d, CarExteriorOptions{.lettering = LETTERING, .merged = true, .far = 40});
    CHECK(meshes(*withFar.group) == meshes(*compactFar.group), "%s: near and far levels as the compact's (%d, the compact %d)", carModels()[i].id.c_str(), meshes(*withFar.group),
          meshes(*compactFar.group));
  }
  // the same body twice: the same shell (built once), the same merged geometry
  const CarDims* d = carModelDims(0);
  CarExterior a(0xffffff, CarExteriorOptions{.dims = d, .lettering = LETTERING, .merged = true});
  CarExterior b(0x000000, CarExteriorOptions{.dims = d, .lettering = LETTERING, .merged = true});
  CHECK(&a.shell == &b.shell, "one shell per body");
  // and the player's car in a real body: its exterior is that body
  PlayerCar p(d);
  CHECK(&p.exterior.dims == d && std::string(p.exterior.shell.paint ? "x" : "") == "x", "the player's car in a real body");
}

void physics() {
  std::printf("physics\n");
  for (const CarModel& m : carModels()) {
    const VehicleSpec& s = m.spec;
    CHECK(s.mass > 800 && s.mass < 2100 && s.wheelbase == m.wheelbase && s.track == m.track && s.wheelRadius == m.wheelRadius, "%s: measures in its physics", m.id.c_str());
    CHECK(s.length && *s.length == m.length && s.width && *s.width == m.width, "%s: its outline", m.id.c_str());
    CHECK(std::fabs(peakPowerPs(s) - m.power) < 1.5, "%s: %.1f PS, the data sheet %g", m.id.c_str(), peakPowerPs(s), m.power);
    CHECK(std::find(m.powers.begin(), m.powers.end(), m.power) != m.powers.end(), "%s: comes with one of its engines", m.id.c_str());
    for (const double ps : m.powers) CHECK(std::fabs(peakPowerPs(carModelSpec(m, "manual", ps)) - ps) < 1.5, "%s with %g PS", m.id.c_str(), ps);
    CHECK(carModelSpec(m, "automatic", m.power).transmission == "automatic" && carModelSpec(m, "assist", m.power).autoClutch, "%s: the gearboxes", m.id.c_str());
    CHECK(carModelPower(m, 9999) == m.power, "%s: a power it was not sold with is the one it comes with", m.id.c_str());

    // the time to 100 km/h: the test driver of tests/vehicle_test.cpp (clutch slipped off the line, shifts near the cut-off)
    const Sheet sheet = SHEETS.at(m.id);
    double to100 = -1;
    {
      const VehicleSpec manual = carModelSpec(m, "manual", m.power);
      harness::PlaneGround g;
      Vehicle v = harness::makeCar(g, manual);
      harness::sprintDriver d(manual.limiterRpm * 0.93);
      for (double t = 0; t < 60 && to100 < 0; t += harness::DT) {
        v.step(harness::DT, d(t, v));
        if (v.speed * 3.6 >= 100) to100 = t;
      }
    }
    // flat out through the gears (the clutch worked for the driver): the top speed
    VehicleSpec spec = carModelSpec(m, "assist", m.power);
    harness::PlaneGround g;
    Vehicle v = harness::makeCar(g, spec);
    int gear = 1;
    const int n = static_cast<int>(spec.gearRatios.size());
    for (double t = 0; t < 160; t += harness::DT) {
      if (v.rpm > spec.limiterRpm * 0.93 && gear < n) gear++;
      v.step(harness::DT, DriverInput{.throttle = 1, .gear = gear});
    }
    const double vmax = v.speed * 3.6;
    std::printf("  %-20s %4.0f kg %5.1f PS: %5.1f km/h (data sheet %g), 0-100 %4.1f s (%g)\n", m.name.c_str(), s.mass, peakPowerPs(s), vmax, sheet.vmax, to100, sheet.to100);
    CHECK(std::fabs(vmax - sheet.vmax) <= sheet.vmax * 0.12, "%s: top speed %.1f km/h, the real car %g", m.id.c_str(), vmax, sheet.vmax);
    CHECK(to100 > sheet.to100 * 0.6 && to100 < sheet.to100 * 1.8, "%s: 0-100 in %.1f s, the real car %g", m.id.c_str(), to100, sheet.to100);

    // with every gearbox, its weakest and strongest engine: away, stopped, held, away again; upright in a tight bend
    for (const std::string tr : {"automatic", "assist"})
      for (const double ps : {m.powers.front(), m.powers.back()}) {
        harness::PlaneGround g2;
        Vehicle w = harness::makeCar(g2, carModelSpec(m, tr, ps));
        const auto go = [&](double secs, double throttle, double brake) {
          for (int i = 0; i < secs / harness::DT; i++) w.step(harness::DT, DriverInput{.throttle = throttle, .brake = brake, .gear = 1});
        };
        go(6, 0.6, 0);
        const double away = w.speed * 3.6;
        go(6, 0, 0.6);
        const double stopped = std::fabs(w.speed);
        go(4, 0.5, 0);
        CHECK(away > 20 && stopped < 0.1 && w.engineRunning && w.speed * 3.6 > 8, "%s %s %g PS: away %.0f km/h, stopped %.2f m/s, again %.0f km/h", m.id.c_str(), tr.c_str(), ps, away,
              stopped, w.speed * 3.6);
      }
    harness::PlaneGround g3;
    Vehicle b = harness::makeCar(g3, carModelSpec(m, "automatic", m.power));
    for (int i = 0; i < 25 / harness::DT && b.speed * 3.6 < 30; i++) b.step(harness::DT, DriverInput{.throttle = 0.6, .gear = 1});
    double upright = 1;
    for (int i = 0; i < 6 / harness::DT; i++) {
      b.step(harness::DT, DriverInput{.steer = 0.7, .throttle = b.speed * 3.6 < 30 ? 0.4 : 0.0, .gear = 1});
      upright = std::min(upright, b.upright);
    }
    CHECK(upright > 0.9 && std::isfinite(b.speed), "%s: upright in a tight bend (%.2f)", m.id.c_str(), upright);
  }
}

void traffic() {
  std::printf("traffic\n");
  const std::vector<CarModel>& all = carModels();
  double total = TRAFFIC_GENERIC_SHARE;
  for (const CarModel& m : all) total += m.traffic;
  std::vector<int> seen(all.size(), 0);
  int generic = 0;
  const int N = 40000;
  for (int64_t id = 1; id <= N; id++) {
    const int k = trafficModelFor(id);
    CHECK(k == trafficModelFor(id), "the same car for the same number");
    if (k < 0) generic++;
    else seen[static_cast<size_t>(k)]++;
    CHECK(carModelOfStyle(k < 0 ? 0 : CAR_MODEL_STYLE + k) == k, "its style says which car it is");
  }
  std::printf("  generic bodies %.1f %% (share %.1f %%)\n", 100.0 * generic / N, 100 * TRAFFIC_GENERIC_SHARE / total);
  CHECK(std::fabs(static_cast<double>(generic) / N - TRAFFIC_GENERIC_SHARE / total) < 0.02, "the generic bodies by their share");
  for (size_t i = 0; i < all.size(); i++) {
    const double want = all[i].traffic / total;
    std::printf("  %-20s %.1f %% (share %.1f %%)\n", all[i].name.c_str(), 100.0 * seen[i] / N, 100 * want);
    CHECK(std::fabs(static_cast<double>(seen[i]) / N - want) < 0.02 + want * 0.15, "%s by its share", all[i].id.c_str());
  }
  CHECK(carModelOfStyle(BUS_STYLE) < 0 && carModelOfStyle(1) < 0 && carModelOfStyle(CAR_MODEL_STYLE + static_cast<int>(all.size())) < 0, "other styles are no real car");
}

void drivetrains() {
  std::printf("drivetrains\n");
  const std::vector<std::string> rwd = {"e39", "e39t", "e39m5", "e38", "w202", "w210", "w140", "omegab", "omegabc", "kastenwagen"};
  for (const std::string& id : rwd) {
    const CarModel* m = findCarModel(id);
    CHECK(m != nullptr, "%s exists in catalog", id.c_str());
    if (!m) continue;
    CHECK(m->spec.rearDrive && !m->spec.awd, "%s catalog spec is RWD (rearDrive=%d awd=%d)", id.c_str(), m->spec.rearDrive, m->spec.awd);
    for (const std::string& trans : {"manual", "automatic"}) {
      const VehicleSpec sp = carModelSpec(*m, trans, m->power);
      CHECK(sp.rearDrive && !sp.awd, "%s (%s) runtime VehicleSpec is RWD", id.c_str(), trans.c_str());
    }
  }
  const std::vector<std::string> fwd = {"golf4", "golf4v", "passat3b", "passat3bg", "polo3", "bora", "a4", "a3"};
  for (const std::string& id : fwd) {
    const CarModel* m = findCarModel(id);
    CHECK(m != nullptr, "%s exists in catalog", id.c_str());
    if (!m) continue;
    const VehicleSpec sp = carModelSpec(*m, "manual", m->power);
    CHECK(!sp.rearDrive && !sp.awd, "%s remains FWD (rearDrive=%d awd=%d)", id.c_str(), sp.rearDrive, sp.awd);
  }
}

void game() {
  std::printf("game\n");
  const VehicleDef& car = VEHICLES.at("car");
  CHECK(&withCarModel(car, "") == &car && &withCarModel(car, "nonsense") == &car && &withCarModel(VEHICLES.at("truck"), "golf4") == &VEHICLES.at("truck"), "the compact, the truck stay");
  for (const CarModel& m : carModels()) {
    const VehicleDef* d = carModelDef(m.id);
    CHECK(d && &withCarModel(car, m.id) == d, "%s: its row", m.id.c_str());
    if (!d) continue;
    CHECK(d->kind == "car" && d->licence == "B" && d->model == "car" && d->body == m.id, "%s: the car of class B", m.id.c_str());
    CHECK(near(d->outline.front + d->outline.rear, m.length, 1e-9) && near(d->outline.hw * 2, m.width, 1e-9) && near(d->axles[0] - d->axles[1], m.wheelbase, 1e-9), "%s: its outline",
          m.id.c_str());
    CHECK(d->circles.size() >= 2 && d->circles.front() - d->radius >= -d->outline.front - 0.01 && d->circles.back() + d->radius <= d->outline.rear + 0.01, "%s: its circles within it",
          m.id.c_str());
    CHECK(d->powers == m.powers && d->power == m.power && powerKey(*d) == "car:" + m.id, "%s: its engines", m.id.c_str());
    const VehicleSpec s = d->spec("manual", m.power);
    CHECK(s.mass == m.spec.mass && s.gearRatios == m.spec.gearRatios, "%s: its physics", m.id.c_str());
    // a power chosen for it is its own, not the compact's
    std::map<std::string, double> chosen{{"car", 150}, {"car:" + m.id, m.powers.front()}};
    CHECK(powerOf(*d, chosen) == m.powers.front() && powerOf(car, chosen) == 150, "%s: its power kept apart", m.id.c_str());
  }
  // the setting: saved, read back; an unknown car forgotten
  Settings s = loadSettings();
  s.carModel = "a4avant";
  s.powers["car:a4avant"] = 150;
  saveSettings(s);
  const Settings back = loadSettings();
  CHECK(back.carModel == "a4avant" && back.powers.count("car:a4avant") && back.powers.at("car:a4avant") == 150, "the car chosen is kept (%s)", back.carModel.c_str());
  s.carModel = "nonsense";
  saveSettings(s);
  CHECK(loadSettings().carModel.empty(), "an unknown car is forgotten");
  s.carModel = "";
  saveSettings(s);
}

}  // namespace

int main() {
  std::printf("carmodels_test\n");
  bodies();
  parts();
  physics();
  traffic();
  drivetrains();
  game();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("ok\n");
  return 0;
}
