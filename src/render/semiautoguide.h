// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.2: In-world 3D visual trajectory guide for Semi-Autopilot.
 *
 * Projects a sleek, translucent, color-coded, road-hugging guidance ribbon
 * along the exact lane/exit path SemiAutopilot is targeting ahead of the car.
 */
#pragma once

#include <functional>
#include <memory>

#include "engine/engine.h"
#include "sim/semiauto.h"

namespace fs {

class SemiAutoGuide {
 public:
  const std::shared_ptr<Group> group = make<Group>();

  SemiAutoGuide();
  ~SemiAutoGuide() = default;
  SemiAutoGuide(const SemiAutoGuide&) = delete;
  SemiAutoGuide& operator=(const SemiAutoGuide&) = delete;

  /**
   * Update the 3D road-hugging guidance ribbon from the live `SemiAutoState`.
   * Pass `visible = false` when semi-autopilot is off or the player is not driving on roads.
   */
  void update(const SemiAutoState& st, bool visible, double time, const std::function<double(double, double)>& heightAt);

  void hide();

  bool shown() const { return group->visible; }

 private:
  std::shared_ptr<Mesh> ribbon_;
  std::shared_ptr<Mesh> edgeL_;
  std::shared_ptr<Mesh> edgeR_;
  UniformPtr uColor_;
  UniformPtr uTime_;
  UniformPtr uAlpha_;
};

}  // namespace fs
