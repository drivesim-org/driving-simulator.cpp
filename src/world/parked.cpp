// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/parked.ts @ v1.7.7
/**
 * Implementation of parked-car quantization (`packParked`, `unpackParked`), oriented
 * footprint corners (`parkedOutline`), 5 cm inset collision wall generation (`carWalls`),
 * and surgical editor collision-wall diffing (`patchCarWalls`, `world/parked.h`).
 */
#include "world/parked.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "world/tilefmt.h"

namespace fs {

namespace {
const double YAW_SCALE = 1e-4;
const double PI_ = 3.14159265358979323846;
}  // namespace

PackedParked packParked(const std::vector<ParkedCar>& cars, double cx, double cz, double yBase) {
  PackedParked out;
  out.parked.assign(cars.size() * 4, 0);
  out.parkedK.assign(cars.size(), 0);
  const auto q = [](double v) { return static_cast<int16_t>(std::max(-32767.0, std::min(32767.0, jsRound(v)))); };
  for (size_t i = 0; i < cars.size(); i++) {
    const ParkedCar& c = cars[i];
    double yaw = std::fmod(c.yaw, PI_ * 2);
    if (yaw > PI_) yaw -= PI_ * 2;
    if (yaw < -PI_) yaw += PI_ * 2;
    out.parked[i * 4] = q((c.x - cx) / POS_XZ_SCALE);
    out.parked[i * 4 + 1] = q((c.z - cz) / POS_XZ_SCALE);
    out.parked[i * 4 + 2] = q((c.y - yBase) / POS_Y_SCALE);
    out.parked[i * 4 + 3] = q(yaw / YAW_SCALE);
    out.parkedK[i] = static_cast<uint8_t>((c.model & 15) * 16 + (c.colour & 15));
  }
  return out;
}

std::vector<ParkedCar> unpackParked(const std::vector<int16_t>* parked, const std::vector<uint8_t>* parkedK, double cx, double cz, double yBase) {
  std::vector<ParkedCar> out;
  if (!parked || !parkedK) return out;
  const size_t n = std::min(parked->size() >> 2, parkedK->size());
  out.reserve(n);
  for (size_t i = 0; i < n; i++) {
    ParkedCar c;
    c.x = cx + (*parked)[i * 4] * POS_XZ_SCALE;
    c.z = cz + (*parked)[i * 4 + 1] * POS_XZ_SCALE;
    c.y = yBase + (*parked)[i * 4 + 2] * POS_Y_SCALE;
    c.yaw = (*parked)[i * 4 + 3] * YAW_SCALE;
    c.model = std::min(PARKED_MODEL_COUNT - 1, (*parkedK)[i] >> 4);
    c.colour = std::min(PARKED_COLOUR_COUNT - 1, (*parkedK)[i] & 15);
    out.push_back(c);
  }
  return out;
}

std::vector<double> parkedOutline(const ParkedCar& c, double inset) {
  const ParkedModel& m = c.model >= 0 && c.model < PARKED_MODEL_COUNT ? PARKED_MODELS[c.model] : PARKED_MODELS[1];
  const double fx = -std::sin(c.yaw);
  const double fz = -std::cos(c.yaw);
  // right of forward
  const double rx = -fz;
  const double rz = fx;
  const double hl = m.len / 2 - inset;
  const double hw = m.wid / 2 - inset;
  return {
      c.x + fx * hl + rx * hw, c.z + fz * hl + rz * hw,
      c.x + fx * hl - rx * hw, c.z + fz * hl - rz * hw,
      c.x - fx * hl - rx * hw, c.z - fz * hl - rz * hw,
      c.x - fx * hl + rx * hw, c.z - fz * hl + rz * hw,
  };
}

std::vector<float> carWalls(const ParkedCar& c) {
  const std::vector<double> p = parkedOutline(c, 0.05);
  std::vector<float> out;
  for (size_t i = 0; i < 4; i++) {
    const size_t j = (i + 1) % 4;
    out.insert(out.end(), {static_cast<float>(p[i * 2]), static_cast<float>(p[i * 2 + 1]), static_cast<float>(p[j * 2]), static_cast<float>(p[j * 2 + 1]), static_cast<float>(c.y)});
  }
  return out;
}

bool patchCarWalls(const std::vector<float>* walls, const std::vector<ParkedCar>& base, const std::vector<ParkedCar>& now, const std::vector<int32_t>& ids, std::vector<float>& out) {
  const auto same = [](const ParkedCar& a, const ParkedCar& b) { return std::abs(a.x - b.x) < 0.02 && std::abs(a.z - b.z) < 0.02 && std::abs(a.yaw - b.yaw) < 0.002 && a.model == b.model; };
  // which of the file's cars stand as they stood, and which of today's are not the file's
  std::vector<char> kept(base.size(), 0);
  std::vector<const ParkedCar*> came;
  for (size_t i = 0; i < now.size(); i++) {
    const int32_t id = i < ids.size() ? ids[i] : static_cast<int32_t>(i);
    if (id >= 0 && static_cast<size_t>(id) < base.size() && same(base[static_cast<size_t>(id)], now[i])) kept[static_cast<size_t>(id)] = 1;
    else came.push_back(&now[i]);
  }
  std::vector<float> gone;
  for (size_t i = 0; i < base.size(); i++) {
    if (kept[i]) continue;
    const std::vector<float> w = carWalls(base[i]);
    gone.insert(gone.end(), w.begin(), w.end());
  }
  if (gone.empty() && came.empty()) return false;
  out.clear();
  if (walls) {
    // (the file's numbers are those of the map build, rounded: a wall is the same one within a hand's breadth)
    const double near = 0.12;
    for (size_t i = 0; i + 4 < walls->size(); i += 5) {
      const float* w = &(*walls)[i];
      bool drop = false;
      for (size_t g = 0; g + 4 < gone.size() && !drop; g += 5)
        drop = std::abs(w[0] - gone[g]) < near && std::abs(w[1] - gone[g + 1]) < near && std::abs(w[2] - gone[g + 2]) < near && std::abs(w[3] - gone[g + 3]) < near;
      if (!drop) out.insert(out.end(), w, w + 5);
    }
  }
  for (const ParkedCar* c : came) {
    const std::vector<float> w = carWalls(*c);
    out.insert(out.end(), w.begin(), w.end());
  }
  return true;
}

}  // namespace fs
