// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3D license plate click/tap picker: a short primary click on the 3D scene
 * ray-tests the player vehicle's front/rear plates via plate::pickPlateNdc.
 * Drags beyond maxMovePx (camera orbit, stage swipe), long presses, secondary
 * buttons, multi-touch, and clicks on HUD/menu controls never trigger it.
 */
#pragma once

#include <functional>
#include <memory>
#include <unordered_map>

#include "engine/engine.h"
#include "platform/dom.h"
#include "render/plate_editor.h"

namespace fs {

struct PlateClickHost {
  dom::El canvas;
  std::shared_ptr<Camera> camera;
  /** active vehicle root to hit-test (null: no vehicle to edit now) */
  std::function<Object3D*()> root;
  /** may the plate editor be opened right now (drive/menu state, no modal/map/panel open)? */
  std::function<bool()> allowed;
  std::function<void(double cx, double cy, const plate::PlateHit& hit)> tapped;
  /** optional hover hint: true while the pointer rests over a plate */
  std::function<void(bool onPlate)> hovered;
  /** pointer movement beyond this many pixels is a drag, not a click */
  double maxMovePx = 6.0;
  double maxTapMs = 450.0;
};

class PlateClickPicker {
 public:
  explicit PlateClickPicker(PlateClickHost host);
  ~PlateClickPicker();
  PlateClickPicker(const PlateClickPicker&) = delete;
  PlateClickPicker& operator=(const PlateClickPicker&) = delete;

  bool hoverOnPlate() const { return hover_; }
  void hideHover() { setHover(false); }

 private:
  struct Down {
    double x = 0;
    double y = 0;
    double t = 0;
    int button = 0;
    bool allowed = false;
  };

  const PlateClickHost host_;
  std::unordered_map<int, Down> downs_;
  bool multi_ = false;
  bool hover_ = false;
  int winDownId_ = 0;
  int winUpId_ = 0;
  int winCancelId_ = 0;
  int winMoveId_ = 0;

  bool targetIsScene(const dom::El& target) const;
  bool pickAt(double cx, double cy, plate::PlateHit* out);
  void setHover(bool on);
  void updateHover(double cx, double cy);
};

}  // namespace fs
