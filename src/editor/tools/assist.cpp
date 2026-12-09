// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/assist.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "editor/tools/building.h"
#include "editor/tools/object.h"
#include "editor/tools/place3d.h"
#include "platform/plat.h"

namespace fs::ed {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }

/** what may be in the way round a place: the boxes of the things, the outlines of the buildings */
struct Around {
  std::vector<Thing> things;
  std::vector<patch::ObjectBox> boxes;
  std::vector<std::vector<double>> rings;
};

Around around(const Editor& ed, double x, double z, double radius, const patch::Ref& self, bool walls) {
  Around a;
  const PickWorld w = ed.world();
  if (!w.tiles) return a;
  PickFilter f;
  f.roads = false;
  f.buildings = false;
  for (Thing& t : thingsNear(w, f, x, z, radius, 400)) {
    if (!self.empty() && patch::sameThing(t.ref, self)) continue;
    if (t.kind == "object" && t.record.at("k").asStr() == "garage") continue;  // (2.6 lane g: a garage is hollow – things stand in it)
    const std::optional<patch::ObjectBox> box = boxOf(t);
    if (!box) continue;
    a.boxes.push_back(*box);
    a.things.push_back(std::move(t));
  }
  if (walls && w.patches) a.rings = standingOutlines(*w.tiles, *w.patches, x - radius, z - radius, x + radius, z + radius, patch::Ref());
  return a;
}

double distToSegment(double px, double pz, double ax, double az, double bx, double bz) {
  const double t = projectOnSegment(px, pz, ax, az, bx, bz);
  return std::hypot(px - (ax + (bx - ax) * t), pz - (az + (bz - az) * t));
}

/** does a box stand in a building's outline, or nearer to its walls than the clearance (seen from above)? */
bool nearWall(const patch::ObjectBox& box, const std::vector<double>& ring, double clear) {
  const size_t n = ring.size() / 2;
  if (n < 3) return false;
  if (pointInRing(box.c[0], box.c[2], ring)) return true;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double ax = ring[i * 2], az = ring[i * 2 + 1], bx = ring[j * 2], bz = ring[j * 2 + 1];
    const double t = projectOnSegment(box.c[0], box.c[2], ax, az, bx, bz);
    const double qx = ax + (bx - ax) * t, qz = az + (bz - az) * t;
    const double d = std::hypot(box.c[0] - qx, box.c[2] - qz);
    if (d < 1e-9) return true;
    // (what the box covers towards the nearest place of the wall)
    const patch::Vec3 dir{(qx - box.c[0]) / d, 0, (qz - box.c[2]) / d};
    if (d < box.reach(dir) + clear - 1e-9) return true;
  }
  return false;
}

/** the record with a height to stand on (`y`), for its box */
Json grounded(const Editor& ed, const Json& record) {
  Json r = record;
  const double y = ed.standAt(record.at("x").asNum(), record.at("z").asNum(), record.at("y").isNumber() ? record.at("y").number : JS_NAN);
  if (y == y) r.set("y", Json(y));
  return r;
}

bool freeAmong(const Around& a, const patch::ObjectBox& box, const AssistSettings& s, std::vector<size_t>* hits = nullptr, bool* wall = nullptr) {
  bool free = true;
  for (size_t i = 0; i < a.boxes.size(); i++)
    if (patch::boxesTooNear(box, a.boxes[i], {s.x, s.y, s.z})) {
      free = false;
      if (!hits) return false;
      hits->push_back(i);
    }
  const double clear = std::max(s.x, s.z);
  for (const std::vector<double>& ring : a.rings)
    if (nearWall(box, ring, clear)) {
      if (wall) *wall = true;
      free = false;
      if (!hits) return false;
    }
  return free;
}

/** is it a thing the assistant looks after: an object that stands free */
bool assisted(const std::string& kind, const Json& record) { return kind == "object" && !record.at("on").isObject(); }

}  // namespace

std::string AssistSettings::toText() const {
  Json j = Json::makeObject();
  j.set("on", Json(on));
  j.set("x", Json(x));
  j.set("y", Json(y));
  j.set("z", Json(z));
  j.set("walls", Json(walls));
  j.set("stick", Json(stick));
  j.set("blank", Json(blank));
  return j.stringify();
}

AssistSettings AssistSettings::fromText(const std::string& text) {
  AssistSettings s;
  Json j;
  if (!Json::parse(text, j) || !j.isObject()) return s;
  if (j.at("on").isBool()) s.on = j.at("on").boolean;
  if (j.at("walls").isBool()) s.walls = j.at("walls").boolean;
  if (j.at("stick").isBool()) s.stick = j.at("stick").boolean;
  if (j.at("blank").isBool()) s.blank = j.at("blank").boolean;
  const auto len = [&](const char* key, double& into) {
    if (j.at(key).isNumber()) into = std::clamp(j.at(key).number, 0.0, 50.0);
  };
  len("x", s.x);
  len("y", s.y);
  len("z", s.z);
  return s;
}

AssistSettings assistOf(const Editor& ed) {
  const auto it = ed.toolState.find("assist");
  if (it != ed.toolState.end() && it->second.isObject()) return AssistSettings::fromText(it->second.stringify());
  if (const std::optional<std::string> kept = plat::localStorage().getItem(ASSIST_KEY)) return AssistSettings::fromText(*kept);
  return AssistSettings();
}

void setAssist(Editor& ed, const AssistSettings& s) {
  const std::string text = s.toText();
  Json j;
  Json::parse(text, j);
  ed.toolState["assist"] = std::move(j);
  plat::localStorage().setItem(ASSIST_KEY, text);
}

InTheWay tooNear(const Editor& ed, const std::string& kind, const Json& record, const patch::Ref& self, const AssistSettings& s) {
  InTheWay out;
  const Json rec = grounded(ed, record);
  const std::optional<patch::ObjectBox> box = boxOf(kind, rec);
  if (!box) return out;
  const double reach = std::max({box->reach({1, 0, 0}), box->reach({0, 0, 1}), 1.0}) + std::max({s.x, s.z, 0.0}) + 8;
  const Around a = around(ed, box->c[0], box->c[2], reach, self, s.walls);
  std::vector<size_t> hits;
  freeAmong(a, *box, s, &hits, &out.wall);
  for (const size_t i : hits) out.things.push_back(a.things[i]);
  return out;
}

bool nextFreePlace(const Editor& ed, const std::string& kind, Json& record, const patch::Ref& self, const AssistSettings& s, double within) {
  const double x0 = record.at("x").asNum(), z0 = record.at("z").asNum();
  if (x0 != x0 || z0 != z0) return false;
  const Json first = grounded(ed, record);
  const std::optional<patch::ObjectBox> box0 = boxOf(kind, first);
  if (!box0) return true;
  const double size = std::max({box0->reach({1, 0, 0}), box0->reach({0, 0, 1}), 1.0});
  const Around a = around(ed, x0, z0, within + size + std::max({s.x, s.z, 0.0}) + 8, self, s.walls);
  if (freeAmong(a, *box0, s)) return true;
  // rings round the place, a quarter metre apart: the first place that is free, the nearest of its ring to where
  // the thing was asked for (the directions begin where the model looks, so that a row grows to one side)
  const double step = 0.25;
  for (double r = step; r <= within + 1e-9; r += step) {
    const int n = std::max(8, static_cast<int>(std::ceil(2 * 3.14159265358979 * r / step)));
    for (int k = 0; k < n; k++) {
      const double a0 = 2 * 3.14159265358979 * k / n;
      const double x = round2(x0 + r * std::cos(a0)), z = round2(z0 + r * std::sin(a0));
      Json rec = record;
      rec.set("x", Json(x));
      rec.set("z", Json(z));
      // (the ground may be another there: a kerb, a slope)
      rec.object.erase("y");
      const std::optional<patch::ObjectBox> box = boxOf(kind, grounded(ed, rec));
      if (!box || !freeAmong(a, *box, s)) continue;
      record.set("x", Json(x));
      record.set("z", Json(z));
      return true;
    }
  }
  return false;
}

void installAssist(Editor& ed) {
  Editor* e = &ed;
  ed.placeAssist = [e](const std::string& kind, Json& record, const patch::Ref& self) {
    const AssistSettings s = assistOf(*e);
    if (!s.on || !assisted(kind, record)) return true;
    // (no free place near: where it was put – better there than nowhere; the screen shows what it touches)
    nextFreePlace(*e, kind, record, self, s);
    return true;
  };
}

bool moveToFree(Editor& ed) {
  if (!ed.selected || !ed.selected->editable() || !boxOf(*ed.selected)) return false;
  const Thing t = *ed.selected;
  AssistSettings s = assistOf(ed);
  Json rec = t.record;
  if (!nextFreePlace(ed, t.kind, rec, t.ref, s)) return false;
  Json v = Json::makeObject();
  v.set("x", rec.at("x"));
  v.set("z", rec.at("z"));
  return ed.place(v, "ed.step.move");
}

bool alignThings(Editor& ed, const std::vector<Thing>& things, const std::string& how) {
  std::vector<Thing> placed;
  for (const Thing& t : things)
    if (t.editable() && boxOf(t)) placed.push_back(t);
  if (placed.size() < 2) return false;
  const Thing& a = placed.front();
  const Thing& b = placed.back();
  const double lx = b.x - a.x, lz = b.z - a.z, len = std::hypot(lx, lz);
  std::vector<Json> to(placed.size(), Json::makeObject());
  if (how == "x" || how == "z") {
    for (size_t i = 1; i < placed.size(); i++) to[i].set(how, Json(how == "x" ? a.x : a.z));
  } else if (how == "height") {
    const Json dy = a.record.at("dy").isNumber() ? a.record.at("dy") : Json();
    for (size_t i = 1; i < placed.size(); i++) to[i].set("dy", dy);
  } else if (how == "line" || how == "gaps") {
    if (len < 0.05) return false;
    const double ux = lx / len, uz = lz / len;
    // where each is along the line
    std::vector<std::pair<double, size_t>> along;
    for (size_t i = 0; i < placed.size(); i++) along.push_back({(placed[i].x - a.x) * ux + (placed[i].z - a.z) * uz, i});
    if (how == "gaps") {
      std::sort(along.begin(), along.end());
      // what each covers along the line; the room between the first and the last shared out equally
      std::vector<double> half;
      double covered = 0;
      for (const auto& [s, i] : along) {
        const patch::ObjectBox box = *boxOf(placed[i]);
        half.push_back(box.reach({ux, 0, uz}));
        covered += 2 * half.back();
      }
      const double s0 = along.front().first - half.front(), s1 = along.back().first + half.back();
      const double gap = (s1 - s0 - covered) / static_cast<double>(along.size() - 1);
      double at = s0;
      for (size_t k = 0; k < along.size(); k++) {
        along[k].first = at + half[k];
        at += 2 * half[k] + gap;
      }
    }
    for (const auto& [s, i] : along) {
      to[i].set("x", Json(round2(a.x + ux * s)));
      to[i].set("z", Json(round2(a.z + uz * s)));
    }
  } else {
    return false;
  }
  Step step;
  step.label = "ed.p26.step.together";
  for (size_t i = 0; i < placed.size(); i++) {
    if (to[i].object.empty()) continue;
    // (put elsewhere by hand: a thing fixed to something stands free again)
    if (placed[i].record.at("on").isObject() && (to[i].has("x") || to[i].has("z") || to[i].has("dy"))) to[i].set("on", Json());
    for (patch::Op& o : placeOps(ed, placed[i], to[i])) step.ops.push_back(std::move(o));
  }
  if (step.ops.empty()) return false;
  step.what = std::to_string(placed.size());
  return ed.apply(std::move(step));
}

}  // namespace fs::ed
