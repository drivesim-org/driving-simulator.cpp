// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/schema.h"

#include "render/props.h"
#include "world/parked.h"

namespace fs::ed {

namespace {

struct Tables {
  std::vector<Property> sign, object, tree, edge, none;
  /** (lane B) */
  std::vector<Property> parked;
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
    // (lane B: what kind of thing it is – replaced by another kind in its place; the cars parked for good)
    {
      Property kind = typed("k", "ed.prop.objectKind", PropType::Choice);
      for (const std::string& k : propKinds()) kind.options.push_back({0, "ed.object." + k, false, k});
      made->object = {kind, typed("yaw", "ed.prop.facing", PropType::Angle)};
      Property model = typed("model", "ed.prop.carModel", PropType::Choice);
      for (int i = 0; i < PARKED_MODEL_COUNT; i++) model.options.push_back({static_cast<double>(i), std::string("ed.car.") + PARKED_MODELS[i].name});
      Property colour = typed("colour", "ed.prop.colour", PropType::Choice);
      for (int i = 0; i < PARKED_COLOUR_COUNT; i++) colour.options.push_back({static_cast<double>(i), "", true, "", static_cast<int>(PARKED_COLOURS[i])});
      made->parked = {typed("yaw", "ed.prop.facing", PropType::Angle), model, colour};
    }
    made->tree = {number("h", "ed.prop.height", 2, 40, 1, "m"),
                  choice("kind", "ed.prop.treeKind", {{0, "ed.tree.broadleaf"}, {1, "ed.tree.conifer"}, {2, "ed.tree.shrub"}, {3, "ed.tree.fruit"}})};
    const std::vector<PropOption> zones = {{0, "ed.none"}, {30, "30", true}, {20, "20", true}, {10, "10", true}, {7, "ed.zone.walk"}, {5, "5", true}};
    made->edge = {typed("n", "ed.prop.name", PropType::Text),
                  number("mf", "ed.prop.limitF", 0, 130, 10, "km/h"),
                  number("mb", "ed.prop.limitB", 0, 130, 10, "km/h"),
                  choice("z", "ed.prop.zone", zones),
                  choice("ac", "ed.prop.access", {{0, "ed.access.all"}, {1, "ed.access.residents"}, {2, "ed.access.private"}, {3, "ed.access.farm"}})};
    made->layers = {{"signs", "ed.layer.signs"}, {"objects", "ed.layer.objects"}, {"trees", "ed.layer.trees"}, {"cars", "ed.layer.cars"}, {"roads", "ed.layer.roads"}, {"buildings", "ed.layer.buildings"}};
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
  if (kind == "parked") return t.parked;
  if (kind == "edge") return t.edge;
  return t.none;
}

std::string kindLabel(const std::string& kind) {
  // (lane B: a small thing beside the road is named by what it is – "object:mirror")
  if (kind.rfind("object:", 0) == 0) return "ed.object." + kind.substr(7);
  return "ed.kind." + kind;
}

const std::vector<LayerInfo>& layerList() { return tables().layers; }

}  // namespace fs::ed
