// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/place3d.h"

#include <algorithm>
#include <cmath>

#include "editor/tools/attach.h"
#include "render/props.h"
#include "world/assets.h"
#include "spatial/grid.h"
#include "world/parked.h"

namespace fs::ed {

namespace {

const double PI3 = 3.14159265358979323846;

double round2(double v) { return std::round(v * 100) / 100; }
double round3(double v) { return std::round(v * 1000) / 1000; }
double round4(double v) { return std::round(v * 10000) / 10000; }

std::string tileOf(double x, double z) { return tileKey(gridIndex(x, TILE), gridIndex(z, TILE)); }

Json roundedFor(const std::string& key, const Json& value) {
  if (!value.isNumber()) return value;
  if (key == "x" || key == "z") return Json(round2(value.number));
  if (key == "yaw" || key == "pitch" || key == "roll") return Json(round4(value.number));
  return Json(round3(value.number));
}

double deg(double rad) { return rad * 180 / PI3; }
double rad(double degrees) { return degrees * PI3 / 180; }

}  // namespace

TileObject objectOf(const Thing& t) {
  TileObject o;
  if (t.kind == "object") jsonParse(t.record.stringify(), o);
  else if (t.record.at("yaw").isNumber()) o.yaw = t.record.at("yaw").number;
  o.x = t.record.at("x").isNumber() ? t.record.at("x").number : t.x;
  o.z = t.record.at("z").isNumber() ? t.record.at("z").number : t.z;
  o.y = t.record.at("y").isNumber() ? t.record.at("y").number : t.y;
  return o;
}

std::array<double, 6> shapeBounds(const TileObject& o) {
  if (patch::hasModel(o) || o.k == "garage") return patch::objectBounds(o);  // (2.6 lane g: a garage's box – patch/garage.h)
  // (the game's own small things: a post as thick as what a car would hit – a quarter metre at least –, as high as it is drawn)
  const double r = std::max(0.25, propPost(o.k) + 0.1), h = std::max(0.3, propHeight(o.k));
  return {-r, 0, -r, r, h, r};
}

std::optional<patch::ObjectBox> boxOf(const std::string& kind, const Json& record) {
  Thing t;
  t.kind = kind;
  t.record = record;
  t.x = record.at("x").asNum();
  t.y = record.at("y").isNumber() ? record.at("y").number : 0;
  t.z = record.at("z").asNum();
  return boxOf(t);
}

std::optional<patch::ObjectBox> boxOf(const Thing& t) {
  if (t.kind == "object") {
    const TileObject o = objectOf(t);
    const std::array<double, 6> b = shapeBounds(o);
    return patch::objectBox(o, nullptr, &b);
  }
  TileObject o = objectOf(t);
  std::array<double, 6> b{0, 0, 0, 0, 0, 0};
  if (t.kind == "sign") {
    const double h = (t.record.at("h").isNumber() ? t.record.at("h").number : 2.2) + 0.9;
    b = {-0.2, 0, -0.2, 0.2, h, 0.2};
    o.yaw.reset();
  } else if (t.kind == "tree") {
    const double h = t.record.at("h").isNumber() ? t.record.at("h").number : 10;
    const double r = std::max(0.3, h * 0.04);
    b = {-r, 0, -r, r, h, r};
  } else if (t.kind == "parked") {
    const int model = std::clamp(static_cast<int>(t.record.at("model").asNum()), 0, PARKED_MODEL_COUNT - 1);
    const double l = PARKED_MODELS[model].len, w = PARKED_MODELS[model].wid;
    b = {-w / 2, 0, -l / 2, w / 2, PARKED_MODELS[model].hgt, l / 2};
  } else {
    return std::nullopt;
  }
  return patch::objectBox(o, nullptr, &b);
}

std::vector<patch::Op> placeOps(Editor& ed, const Thing& t, const Json& members, patch::Ref* after) {
  std::vector<patch::Op> out;
  if (after) *after = t.ref;
  const bool placed = t.kind == "sign" || t.kind == "object" || t.kind == "tree" || t.kind == "parked";
  if (!t.editable() || !placed || !members.isObject()) return out;
  Json rec = t.record;
  Json set = Json::makeObject(), was = Json::makeObject();
  for (const auto& m : members.object) {
    const std::string key(m.first);
    if (key == "y" || key == "k" || key == "a") continue;
    const bool plain = key == "x" || key == "z" || (key == "yaw" && t.kind != "tree");
    if (!plain && t.kind != "object") continue;
    const Json val = roundedFor(key, m.second);
    if (val.stringify() == rec.at(key).stringify()) continue;
    // (a number the record has within what is written: no change – 1 and 1.0004)
    if (val.isNumber() && rec.at(key).isNumber() && std::abs(val.number - rec.at(key).number) < 1e-9) continue;
    set.set(key, val);
    was.set(key, rec.at(key));
    if (val.isNull()) rec.object.erase(key);
    else rec.set(key, val);
  }
  if (set.object.empty()) return out;
  const double x = rec.at("x").asNum(), z = rec.at("z").asNum();
  const bool moved = set.has("x") || set.has("z");
  if (moved) {
    const double y = ed.standAt(x, z, t.y);
    if (y == y) {
      rec.set("y", Json(round2(y)));
      if (!t.record.at("y").isNumber() || std::abs(t.record.at("y").number - round2(y)) > 1e-9) {
        set.set("y", rec.at("y"));
        was.set("y", t.record.at("y"));
      }
    }
  }
  if (!moved || tileOf(x, z) == tileOf(t.x, t.z)) {
    patch::Op o;
    o.op = "set";
    o.t = t.ref;
    o.v = std::move(set);
    o.was = std::move(was);
    out.push_back(std::move(o));
    return out;
  }
  // into another tile: gone from this one, new in that one
  patch::Op del;
  del.op = "del";
  del.t = t.ref;
  patch::Op add;
  add.op = "add";
  add.id = ed.session.newThingId();
  add.k = t.kind;
  add.v = rec;
  if (after) *after = ed.session.madeRef(t.kind, add.id);
  out.push_back(std::move(del));
  out.push_back(std::move(add));
  return out;
}

// --- the "Position" box ---

Place3d placeIn(const Editor& ed, const Thing& t, PlaceFrame frame, const std::optional<std::array<double, 3>>& previous) {
  const TileObject o = objectOf(t);
  Place3d p;
  p.frame = frame;
  const double yaw = std::fmod(std::fmod(deg(o.yaw.value_or(0)), 360) + 360, 360);
  p.turn = {round2(yaw), round2(deg(o.pitch.value_or(0))), round2(deg(o.roll.value_or(0)))};
  p.size = objectScale(o);
  const double dy = o.dy.value_or(0);
  if (frame == PlaceFrame::Wall) {
    if (o.on && o.on->k == "wall") {
      p.at = {o.on->u, o.on->v, o.on->d};
      return p;
    }
    p.frame = PlaceFrame::Ground;
  }
  if (frame == PlaceFrame::Previous) {
    if (previous) {
      p.at = {round2(o.x - (*previous)[0]), round3(dy - (*previous)[1]), round2(o.z - (*previous)[2])};
      return p;
    }
    p.frame = PlaceFrame::Map;
  }
  (void)ed;
  p.at = {o.x, p.frame == PlaceFrame::Map ? o.y + dy : dy, o.z};
  return p;
}

bool setPlaceValue(Editor& ed, PlaceFrame frame, int part, double value, const std::optional<std::array<double, 3>>& previous) {
  if (!ed.selected || part < 0 || part > 8 || value != value) return false;
  const Thing t = *ed.selected;
  const TileObject o = objectOf(t);
  if (part >= 6) {
    if (!(value > 0)) return false;
    // (its size along one of its axes: `sx` / `sy` / `sz` over `s`)
    const double s = o.s && *o.s > 0 ? *o.s : 1;
    static const char* const KEYS[3] = {"sx", "sy", "sz"};
    Json v = Json::makeObject();
    const double f = std::clamp(value, 0.01, 100.0) / s;
    v.set(KEYS[part - 6], std::abs(f - 1) < 1e-9 ? Json() : Json(f));
    return ed.place(v, "ed.p26.step.place");
  }
  if (part >= 3) {
    static const char* const KEYS[3] = {"yaw", "pitch", "roll"};
    Json v = Json::makeObject();
    const double a = rad(value);
    v.set(KEYS[part - 3], part != 3 && std::abs(a) < 1e-9 ? Json() : Json(a));
    return ed.place(v, "ed.p26.step.place");
  }
  if (frame == PlaceFrame::Wall && o.on && o.on->k == "wall") {
    // along the wall, up it, off it: the anchor says where – the place follows (editor/tools/attach.h)
    if (part == 0) return slideOnWall(ed, value - o.on->u, 0);
    if (part == 1) return slideOnWall(ed, 0, value - o.on->v);
    return setWallDepth(ed, value);
  }
  double to = value;
  if (frame == PlaceFrame::Previous && previous) to = value + (*previous)[static_cast<size_t>(part)];
  // (the map's height: above the ground the thing stands on, that is so much)
  else if (frame == PlaceFrame::Map && part == 1) to = value - o.y;
  Json v = Json::makeObject();
  if (part == 1) v.set("dy", std::abs(to) < 1e-9 ? Json() : Json(to));
  else v.set(part == 0 ? "x" : "z", Json(to));
  // (a thing fixed to something that is put elsewhere by hand stands free again)
  if (o.on) v.set("on", Json());
  return ed.place(v, "ed.p26.step.place");
}

bool copyPlace(Editor& ed) {
  if (!ed.selected || !boxOf(*ed.selected)) return false;
  const TileObject o = objectOf(*ed.selected);
  Json j = Json::makeObject();
  j.set("x", Json(o.x));
  j.set("z", Json(o.z));
  j.set("dy", Json(o.dy.value_or(0)));
  j.set("yaw", Json(o.yaw.value_or(0)));
  j.set("pitch", Json(o.pitch.value_or(0)));
  j.set("roll", Json(o.roll.value_or(0)));
  j.set("s", Json(o.s && *o.s > 0 ? *o.s : 1));
  j.set("sx", Json(o.sx.value_or(1)));
  j.set("sy", Json(o.sy.value_or(1)));
  j.set("sz", Json(o.sz.value_or(1)));
  ed.toolState["position.clip"] = std::move(j);
  return true;
}

bool hasPlaceCopy(const Editor& ed) {
  const auto it = ed.toolState.find("position.clip");
  return it != ed.toolState.end() && it->second.isObject();
}

bool pastePlace(Editor& ed, bool where, bool turned, bool sized) {
  if (!ed.selected || !hasPlaceCopy(ed)) return false;
  const Json& c = ed.toolState["position.clip"];
  const auto orNone = [&](const char* key, double none) { return std::abs(c.at(key).asNum() - none) < 1e-9 ? Json() : Json(c.at(key).asNum()); };
  Json v = Json::makeObject();
  if (where) {
    v.set("x", c.at("x"));
    v.set("z", c.at("z"));
    v.set("dy", orNone("dy", 0));
    v.set("on", Json());
  }
  if (turned) {
    v.set("yaw", c.at("yaw"));
    v.set("pitch", orNone("pitch", 0));
    v.set("roll", orNone("roll", 0));
  }
  if (sized) {
    v.set("s", orNone("s", 1));
    v.set("sx", orNone("sx", 1));
    v.set("sy", orNone("sy", 1));
    v.set("sz", orNone("sz", 1));
  }
  return ed.place(v, "ed.p26.step.place");
}

}  // namespace fs::ed
