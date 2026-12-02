// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/schema.h"

namespace fs::ed {

namespace {

struct Tables {
  std::vector<Property> sign, object, tree, edge, none;
  std::vector<LayerInfo> layers;
};

Property number(const char* key, const char* label, double min, double max, double step, const char* unit) {
  Property p;
  p.key = key;
  p.label = label;
  p.type = PropType::Number;
  p.min = min;
  p.max = max;
  p.step = step;
  p.unit = unit;
  return p;
}

Property typed(const char* key, const char* label, PropType type) {
  Property p;
  p.key = key;
  p.label = label;
  p.type = type;
  return p;
}

Property choice(const char* key, const char* label, std::vector<PropOption> options) {
  Property p = typed(key, label, PropType::Choice);
  p.options = std::move(options);
  return p;
}

const Tables& tables() {
  // (never destroyed: asked for while the program ends, too)
  static const auto* t = [] {
    auto* made = new Tables();
    made->sign = {typed("s", "ed.prop.plates", PropType::Plates), typed("yaw", "ed.prop.facing", PropType::Angle), number("h", "ed.prop.mount", 0.3, 6, 0.1, "m"), typed("big", "ed.prop.big", PropType::Toggle)};
    made->object = {typed("yaw", "ed.prop.facing", PropType::Angle)};
    made->tree = {number("h", "ed.prop.height", 2, 40, 1, "m"),
                  choice("kind", "ed.prop.treeKind", {{0, "ed.tree.broadleaf"}, {1, "ed.tree.conifer"}, {2, "ed.tree.shrub"}, {3, "ed.tree.fruit"}})};
    const std::vector<PropOption> zones = {{0, "ed.none"}, {30, "30", true}, {20, "20", true}, {10, "10", true}, {7, "ed.zone.walk"}, {5, "5", true}};
    // (S2: everything of a road that is an attribute – editor/tools/road.h says what a change sets)
    made->edge = {typed("n", "ed.prop.name", PropType::Text),
                  typed("r", "ed.prop.ref", PropType::Text),
                  number("mf", "ed.prop.limitF", 0, 130, 10, "km/h"),
                  number("mb", "ed.prop.limitB", 0, 130, 10, "km/h"),
                  choice("z", "ed.prop.zone", zones),
                  choice("dir", "ed.prop.direction", {{0, "ed.dir.both"}, {1, "ed.dir.forward"}, {2, "ed.dir.backward"}}),
                  number("lf", "ed.prop.lanesF", 0, 6, 1, ""),
                  number("lb", "ed.prop.lanesB", 0, 6, 1, ""),
                  // (R1: the cross-section – the picture is made anew, editor/tools/roadregen.h)
                  number("w", "ed.prop.width", 2.5, 30, 0.25, "m"),
                  number("sl", "ed.prop.walkL", 0, 8, 0.25, "m"),
                  number("sr", "ed.prop.walkR", 0, 8, 0.25, "m"),
                  choice("ac", "ed.prop.access", {{0, "ed.access.all"}, {1, "ed.access.residents"}, {2, "ed.access.private"}, {3, "ed.access.farm"}}),
                  typed("closed", "ed.prop.closed", PropType::Toggle),
                  typed("no&2", "ed.prop.noMotor", PropType::Toggle),
                  typed("no&4", "ed.prop.noHgv", PropType::Toggle),
                  typed("no&8", "ed.prop.noBus", PropType::Toggle),
                  typed("no&16", "ed.prop.noBicycle", PropType::Toggle),
                  typed("no&32", "ed.prop.noPedestrian", PropType::Toggle),
                  typed("f&256", "ed.prop.urban", PropType::Toggle),
                  typed("f&16", "ed.prop.lit", PropType::Toggle)};
    made->layers = {{"signs", "ed.layer.signs"}, {"objects", "ed.layer.objects"}, {"trees", "ed.layer.trees"}, {"roads", "ed.layer.roads"}, {"buildings", "ed.layer.buildings"}};
    return made;
  }();
  return *t;
}

}  // namespace

const std::vector<Property>& propertiesOf(const std::string& kind) {
  const Tables& t = tables();
  if (kind == "sign") return t.sign;
  if (kind == "object") return t.object;
  if (kind == "tree") return t.tree;
  if (kind == "edge") return t.edge;
  return t.none;
}

std::string kindLabel(const std::string& kind) { return "ed.kind." + kind; }

const std::vector<LayerInfo>& layerList() { return tables().layers; }

}  // namespace fs::ed
