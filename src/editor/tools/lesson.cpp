// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's side of lessons and test places (docs/EDITOR.md 5.8; G1, 2.5 – patch/content.h): each is one
 * `content` operation; one that is changed is written anew – the old one deleted, by whichever patch – as a
 * route is (editor/tools/content_edit.cpp), which folds away inside one patch.
 */
#include "editor/tools/lesson.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/editor.h"

namespace fs::ed {

namespace {

constexpr double PI_ = 3.141592653589793;

/** a text as it is kept: one line (an introduction: lines kept), no control characters, at most `max` bytes (whole characters) */
std::string keptWords(const std::string& text, size_t max, bool lines) {
  std::string out;
  for (char c : text) out += c == '\n' && lines ? '\n' : static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
  while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
  size_t from = 0;
  while (from < out.size() && (out[from] == ' ' || out[from] == '\n')) from++;
  out = out.substr(from);
  if (out.size() > max) {
    out.resize(max);
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
    if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80) != 0) out.pop_back();
  }
  return out;
}

double r2(double v) { return std::round(v * 100) / 100; }

void turnOf(const patch::TestPlaceRule& t, double& c, double& s) {
  const double phi = (-PI_ / 2) * t.rot;
  c = std::cos(phi);
  s = std::sin(phi);
  // (exact quarter turns)
  c = std::round(c);
  s = std::round(s);
}

}  // namespace

std::array<double, 2> placeToWorld(const patch::TestPlaceRule& t, double u, double w) {
  double c = 1, s = 0;
  turnOf(t, c, s);
  return {t.x + u * c - w * s, t.z + u * s + w * c};
}

std::array<double, 2> placeToLocal(const patch::TestPlaceRule& t, double x, double z) {
  double c = 1, s = 0;
  turnOf(t, c, s);
  const double dx = x - t.x, dz = z - t.z;
  return {dx * c + dz * s, -dx * s + dz * c};
}

double placeYawToWorld(const patch::TestPlaceRule& t, double yaw) { return yaw + (PI_ / 2) * t.rot; }

std::vector<double> placeOutline(const patch::TestPlaceRule& t) {
  std::vector<double> out;
  for (const auto& [u, w] : std::vector<std::array<double, 2>>{{-t.len / 2, -t.wid / 2}, {t.len / 2, -t.wid / 2}, {t.len / 2, t.wid / 2}, {-t.len / 2, t.wid / 2}}) {
    const std::array<double, 2> p = placeToWorld(t, u, w);
    out.insert(out.end(), {p[0], p[1]});
  }
  return out;
}

std::vector<double> placeGoalOutline(const patch::TestPlaceRule& t) {
  std::vector<double> out;
  const std::array<double, 4>& g = t.goal;
  for (const auto& [u, w] : std::vector<std::array<double, 2>>{{g[0], g[2]}, {g[1], g[2]}, {g[1], g[3]}, {g[0], g[3]}}) {
    const std::array<double, 2> p = placeToWorld(t, u, w);
    out.insert(out.end(), {p[0], p[1]});
  }
  return out;
}

bool placeTap(patch::TestPlaceRule& t, const std::string& kind, double x, double z, std::vector<double>& first) {
  const std::array<double, 2> l = placeToLocal(t, x, z);
  const double u = r2(l[0]), w = r2(l[1]);
  if (!t.inside(u, w)) return false;
  if (kind == "cone" || kind == "car") {
    if (t.pieces.size() >= 200) return false;
    patch::YardPiece p;
    p.k = kind;
    p.u = u;
    p.w = w;
    // (a parked car stands along the place)
    p.yaw = kind == "car" ? -PI_ / 2 : 0;
    t.pieces.push_back(p);
    return true;
  }
  if (kind == "line" || kind == "kerb" || kind == "ramp") {
    if (first.size() < 2) {
      first = {u, w};
      return true;
    }
    if (t.pieces.size() >= 200 || std::hypot(u - first[0], w - first[1]) < 1) return false;
    patch::YardPiece p;
    p.k = kind;
    p.u = first[0];
    p.w = first[1];
    p.u1 = u;
    p.w1 = w;
    if (kind == "ramp") {
      // (the two taps are the ends of the ramp's middle line; it is 4 m wide and 1 m high)
      const double a = std::min(p.u, p.u1), b = std::max(p.u, p.u1), mid = (p.w + p.w1) / 2;
      p.u = a;
      p.u1 = b;
      p.w = r2(mid - 2);
      p.w1 = r2(mid + 2);
      p.h = 1;
      // (one ramp on a place: a second one takes the place of the first)
      std::erase_if(t.pieces, [](const patch::YardPiece& q) { return q.k == "ramp"; });
    }
    t.pieces.push_back(p);
    first.clear();
    return true;
  }
  if (kind == "start") {
    t.su = u;
    t.sw = w;
    // facing the goal box
    const double gu = (t.goal[0] + t.goal[1]) / 2, gw = (t.goal[2] + t.goal[3]) / 2;
    const double du = gu - u, dw = gw - w;
    // (a heading of the frame: 0 along −w, −π/2 along +u – game/drills.h EAST)
    t.syaw = std::round(std::atan2(-du, -dw) * 1000) / 1000;
    return true;
  }
  if (kind == "goal") {
    const double hu = (t.goal[1] - t.goal[0]) / 2, hw = (t.goal[3] - t.goal[2]) / 2;
    const double cu = std::max(-t.len / 2 + hu, std::min(t.len / 2 - hu, u)), cw = std::max(-t.wid / 2 + hw, std::min(t.wid / 2 - hw, w));
    t.goal = {r2(cu - hu), r2(cu + hu), r2(cw - hw), r2(cw + hw)};
    return true;
  }
  return false;
}

int pieceNear(const patch::TestPlaceRule& t, double x, double z, double within) {
  const std::array<double, 2> l = placeToLocal(t, x, z);
  int best = -1;
  double bestD = within;
  for (size_t i = 0; i < t.pieces.size(); i++) {
    const patch::YardPiece& p = t.pieces[i];
    double d;
    if (p.k == "cone" || p.k == "car") d = std::hypot(l[0] - p.u, l[1] - p.w);
    else {
      const double du = p.u1 - p.u, dw = p.w1 - p.w, l2 = du * du + dw * dw;
      const double s = l2 > 0 ? std::max(0.0, std::min(1.0, ((l[0] - p.u) * du + (l[1] - p.w) * dw) / l2)) : 0;
      d = std::hypot(l[0] - p.u - du * s, l[1] - p.w - dw * s);
      if (p.k == "ramp" && l[0] >= p.u && l[0] <= p.u1 && l[1] >= std::min(p.w, p.w1) && l[1] <= std::max(p.w, p.w1)) d = 0;
    }
    if (d <= bestD) {
      bestD = d;
      best = static_cast<int>(i);
    }
  }
  return best;
}

bool lessonUsable(const patch::LessonRule& l) {
  if (l.off) return !l.replaces.empty();
  if (l.kind == "route" || l.kind == "exam") return !l.targets.empty() || !l.route.empty() || l.way.size() >= 2 /* 2.6.x lane editor */;
  if (l.kind == "yard") return !l.drills.empty() || (!l.tasks.empty() && l.yard.empty());
  if (l.kind == "place") return !l.yard.empty();
  return false;
}

std::string Editor::newContentId(const std::string& prefix) {
  const std::string id = patch::newPatchId();
  std::string out = prefix;
  for (size_t i = 2; i < id.size() && out.size() < prefix.size() + 10; i++) out += id[i];
  return out;
}

bool Editor::putLesson(patch::LessonRule l) {
  l.title = keptWords(l.title, 120, false);
  l.intro = keptWords(l.intro, 1200, true);
  for (auto it = l.words.begin(); it != l.words.end();) {
    it->second.first = keptWords(it->second.first, 120, false);
    it->second.second = keptWords(it->second.second, 1200, true);
    if (it->second.first.empty() && it->second.second.empty()) it = l.words.erase(it);
    else ++it;
  }
  if (l.targets.size() > 12) l.targets.resize(12);
  if (l.drills.size() > 8) l.drills.resize(8);
  // (the test place's own task is the lesson of kind 'place'; a yard of the map's is for the tasks of class CE as well)
  if (!l.yard.empty() && l.kind == "yard") l.tasks.clear();
  if (l.kind != "route" && l.kind != "exam") {
    l.targets.clear();
    l.route.clear();
    l.way.clear();  // (2.6.x lane editor)
  }
  // (2.6.x lane editor: its own route – 2 … 40 places, rounded to a centimetre; it takes the place of a set route)
  if (l.way.size() > 40) l.way.resize(40);
  if (l.way.size() < 2) l.way.clear();
  for (patch::RoutePlace& p : l.way) {
    p.x = std::round(p.x * 100) / 100;
    p.z = std::round(p.z * 100) / 100;
  }
  if (!l.way.empty()) l.route.clear();
  if (l.kind != "yard") {
    l.drills.clear();
    l.tasks.clear();
  }
  if (l.kind != "yard" && l.kind != "place") l.yard.clear();
  if (!lessonUsable(l)) return false;
  const patch::LessonRule* old = nullptr;
  for (const patch::LessonRule& r : content().lessons)
    if (!l.p.empty() && r.p == l.p) old = &r;
  if (!l.p.empty() && !old) return false;
  if (l.id.empty()) l.id = old ? old->id : !l.replaces.empty() ? l.replaces : newContentId("u-");
  if (!patch::validContentId(l.id)) return false;
  Step s;
  s.label = old ? "ed.step.set" : "ed.step.add";
  s.what = "lesson";
  if (old) s.ops.push_back(patch::contentGone("lesson", old->p, JS_NAN, JS_NAN));
  s.ops.push_back(patch::lessonOp(session.newThingId(), l));
  commit(std::move(s));
  changed();
  return true;
}

bool Editor::removeLesson(const std::string& p) {
  for (const patch::LessonRule& r : content().lessons) {
    if (r.p != p || p.empty()) continue;
    Step s;
    s.label = "ed.step.delete";
    s.what = "lesson";
    s.ops = {patch::contentGone("lesson", p, JS_NAN, JS_NAN)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

bool Editor::putTestPlace(patch::TestPlaceRule t) {
  t.name = keptWords(t.name, 120, false);
  t.rot = ((t.rot % 4) + 4) % 4;
  t.len = std::max(20.0, std::min(300.0, t.len));
  t.wid = std::max(10.0, std::min(200.0, t.wid));
  if (t.edge != "kerb") t.edge = "line";
  // (what no longer lies on it after it was made smaller goes)
  std::erase_if(t.pieces, [&](const patch::YardPiece& p) { return !t.inside(p.u, p.w) || ((p.k == "line" || p.k == "kerb" || p.k == "ramp") && !t.inside(p.u1, p.w1)); });
  if (!(t.goal[1] > t.goal[0] && t.goal[3] > t.goal[2]) || !t.inside(t.goal[0], t.goal[2]) || !t.inside(t.goal[1], t.goal[3])) return false;
  if (!t.inside(t.su, t.sw)) {
    t.su = -t.len / 2 + 6;
    t.sw = 0;
  }
  if (!(t.x == t.x) || !(t.z == t.z)) return false;
  const patch::TestPlaceRule* old = nullptr;
  for (const patch::TestPlaceRule& r : content().places)
    if (!t.p.empty() && r.p == t.p) old = &r;
  if (!t.p.empty() && !old) return false;
  if (t.id.empty()) t.id = old ? old->id : newContentId("y-");
  if (!patch::validContentId(t.id)) return false;
  Step s;
  s.label = old ? "ed.step.set" : "ed.step.add";
  s.what = "yard";
  if (old) s.ops.push_back(patch::contentGone("yard", old->p, old->x, old->z));
  s.ops.push_back(patch::testPlaceOp(session.newThingId(), t));
  commit(std::move(s));
  changed();
  return true;
}

bool Editor::removeTestPlace(const std::string& p) {
  for (const patch::TestPlaceRule& r : content().places) {
    if (r.p != p || p.empty()) continue;
    Step s;
    s.label = "ed.step.delete";
    s.what = "yard";
    s.ops = {patch::contentGone("yard", p, r.x, r.z)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

}  // namespace fs::ed
