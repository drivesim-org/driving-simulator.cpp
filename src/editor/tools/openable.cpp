// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/openable.h"

#include <algorithm>
#include <cmath>

#include "editor/tools/place3d.h"
#include "patch/object3d.h"
#include "world/assets.h"

namespace fs::ed {

namespace {
double r3(double v) { return std::round(v * 1000) / 1000; }
}  // namespace

bool canOpen(const Thing& t) {
  if (t.kind != "object" || !t.editable()) return false;
  return patch::hasModel(objectOf(t));
}

std::optional<ObjectOpens> opensOf(const Thing& t) {
  if (t.kind != "object" || !t.record.at("op").isObject()) return std::nullopt;
  return objectOf(t).op;
}

const std::vector<std::string>& openWays() {
  static const std::vector<std::string> ways = {"left", "right", "slide", "lift", "up"};
  return ways;
}

std::string openWay(const ObjectOpens& op) {
  if (op.k == "swing" && std::abs(op.ax[1]) > 0.9) return op.ax[1] > 0 ? "left" : "right";
  if (op.k == "swing" && std::abs(op.ax[2]) > 0.9) return "lift";
  if (op.k == "slide" && std::abs(op.ax[0]) > 0.9) return "slide";
  if (op.k == "slide" && std::abs(op.ax[1]) > 0.9) return "up";
  return "";
}

ObjectOpens openPreset(const Thing& t, const std::string& way) {
  const std::array<double, 6> b = patch::objectBounds(objectOf(t));
  const double w = b[3] - b[0], h = b[4] - b[1], midZ = (b[2] + b[5]) / 2;
  ObjectOpens op;
  op.t = 1.5;
  if (way == "right") {
    op.k = "swing";
    op.at = {r3(b[3]), r3(b[1]), r3(midZ)};
    op.ax = {0, -1, 0};
    op.by = 1.5708;
  } else if (way == "slide") {
    op.k = "slide";
    op.at = {0, 0, 0};
    op.ax = {1, 0, 0};
    op.by = r3(std::max(0.2, w));
    op.t = std::clamp(w / 0.8, 1.0, 12.0);
  } else if (way == "lift") {
    // (a barrier's arm: round a level axis through its end, up)
    op.k = "swing";
    op.at = {r3(b[0]), r3(b[1] + h / 2), r3(midZ)};
    op.ax = {0, 0, 1};
    op.by = 1.4;
    op.t = 2.5;
  } else if (way == "up") {
    op.k = "slide";
    op.at = {0, 0, 0};
    op.ax = {0, 1, 0};
    op.by = r3(std::max(0.2, h));
    op.t = std::clamp(h / 0.7, 1.0, 12.0);
  } else {
    op.k = "swing";
    op.at = {r3(b[0]), r3(b[1]), r3(midZ)};
    op.ax = {0, 1, 0};
    op.by = 1.5708;
  }
  op.t = std::round(op.t * 10) / 10;
  return op;
}

bool setOpens(Editor& ed, const std::optional<ObjectOpens>& op) {
  if (!ed.selected || !canOpen(*ed.selected)) return false;
  Json v = Json::makeObject();
  if (op) {
    Json j;
    Json::parse(jsonText(*op), j);
    v.set("op", std::move(j));
  } else {
    if (!ed.selected->record.at("op").isObject()) return false;
    v.set("op", Json());
  }
  return ed.setMembers(v, "ed.g26.step.opens");
}

}  // namespace fs::ed
