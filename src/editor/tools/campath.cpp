// SPDX-License-Identifier: AGPL-3.0-only
// 2.6.0, lane c: camera paths – see campath.h
#include "editor/tools/campath.h"

#include <algorithm>
#include <cmath>

namespace fs::ed {

namespace {

const double PI = 3.14159265358979323846;

double round2(double v) { return std::round(v * 100) / 100; }
double round4(double v) { return std::round(v * 10000) / 10000; }

/** Hermite between a and b over a piece `h` seconds long, with the slopes ma, mb (per second), at its share s */
double hermite(double a, double b, double ma, double mb, double h, double s) {
  const double s2 = s * s, s3 = s2 * s;
  return (2 * s3 - 3 * s2 + 1) * a + (s3 - 2 * s2 + s) * h * ma + (-2 * s3 + 3 * s2) * b + (s3 - s2) * h * mb;
}

/** the slope at key i of the values v at the times t: the mean of the slopes to its neighbours (an end: the one it has) */
double slopeAt(const std::vector<double>& v, const std::vector<double>& t, size_t i) {
  const size_t n = v.size();
  const double before = i > 0 && t[i] > t[i - 1] ? (v[i] - v[i - 1]) / (t[i] - t[i - 1]) : 0;
  const double after = i + 1 < n && t[i + 1] > t[i] ? (v[i + 1] - v[i]) / (t[i + 1] - t[i]) : 0;
  if (i == 0) return after;
  if (i + 1 == n) return before;
  return (before + after) / 2;
}

patch::Op pathOp(const std::string& opId, const CamPath& path) {
  patch::Op o;
  o.op = "content";
  o.k = "campath";
  o.id = opId;
  o.v = pathJson(path);
  return o;
}

patch::Op pathGone(const std::string& p) {
  patch::Op o;
  o.op = "del";
  o.t.k = "campath";
  o.t.p = p;
  return o;
}

}  // namespace

double pathDuration(const CamPath& path) { return path.keys.size() < 2 ? 0 : std::max(0.0, path.keys.back().t - path.keys.front().t); }

double easeAt(const std::string& ease, double u) {
  u = std::clamp(u, 0.0, 1.0);
  if (ease == "in") return u * u;
  if (ease == "out") return 1 - (1 - u) * (1 - u);
  if (ease == "inout") return u * u * (3 - 2 * u);
  return u;
}

void lookAtPoint(CamPose& pose, double x, double y, double z) {
  const double dx = x - pose.x, dy = y - pose.y, dz = z - pose.z;
  const double flat = std::hypot(dx, dz);
  if (flat < 1e-6 && std::abs(dy) < 1e-6) return;
  // (yaw 0 looks towards −z; a positive pitch looks up)
  if (flat >= 1e-6) pose.yaw = std::atan2(-dx, -dz);
  pose.pitch = std::atan2(dy, flat);
}

CamPose samplePath(const CamPath& path, double t) {
  const std::vector<CamKey>& k = path.keys;
  if (k.empty()) return CamPose();
  CamPose out = k.front().pose;
  const size_t n = k.size();
  if (n >= 2) {
    const double t0 = k.front().t, total = pathDuration(path);
    const double at = total > 0 ? t0 + easeAt(path.ease, (t) / total) * total : t0;
    size_t i = 0;
    while (i + 2 < n && k[i + 1].t <= at) i++;
    const double h = std::max(1e-6, k[i + 1].t - k[i].t);
    const double s = std::clamp((at - k[i].t) / h, 0.0, 1.0);
    // the values of all keys (the heading unwrapped: each the short way from the one before)
    std::vector<double> times(n), xs(n), ys(n), zs(n), yaws(n), pitches(n), fovs(n);
    for (size_t j = 0; j < n; j++) {
      times[j] = k[j].t;
      xs[j] = k[j].pose.x;
      ys[j] = k[j].pose.y;
      zs[j] = k[j].pose.z;
      pitches[j] = k[j].pose.pitch;
      fovs[j] = k[j].pose.fov;
      double yaw = k[j].pose.yaw;
      if (j > 0) {
        double d = yaw - yaws[j - 1];
        d -= 2 * PI * std::floor((d + PI) / (2 * PI));
        yaw = yaws[j - 1] + d;
      }
      yaws[j] = yaw;
    }
    const auto mid = [&](const std::vector<double>& v) { return hermite(v[i], v[i + 1], slopeAt(v, times, i), slopeAt(v, times, i + 1), h, s); };
    out.x = mid(xs);
    out.y = mid(ys);
    out.z = mid(zs);
    out.yaw = mid(yaws);
    out.pitch = std::clamp(mid(pitches), -1.55, 1.55);
    out.fov = std::clamp(mid(fovs), 5.0, 120.0);
  }
  if (path.look.k == "place") lookAtPoint(out, path.look.x, path.look.y, path.look.z);
  return out;
}

void tidyPath(CamPath& path) {
  std::stable_sort(path.keys.begin(), path.keys.end(), [](const CamKey& a, const CamKey& b) { return a.t < b.t; });
  if (path.keys.empty()) return;
  const double first = path.keys.front().t;
  double last = -1;
  for (CamKey& k : path.keys) {
    k.t = std::round((k.t - first) * 100) / 100;
    if (last >= 0 && k.t < last + 0.1) k.t = std::round((last + 0.1) * 100) / 100;
    last = k.t;
  }
}

CamPath pathOfViews(const std::vector<SavedView>& views, double seconds) {
  CamPath p;
  double t = 0;
  for (const SavedView& v : views) {
    CamKey k;
    k.t = t;
    k.pose = v.pose;
    k.view = v.name;
    p.keys.push_back(std::move(k));
    t += std::max(0.1, seconds);
  }
  return p;
}

Json pathJson(const CamPath& path) {
  Json j = Json::makeObject();
  j.set("id", Json(path.id));
  j.set("name", Json(path.name));
  j.set("ease", Json(path.ease));
  if (!path.look.k.empty()) {
    Json l = Json::makeObject();
    l.set("k", Json(path.look.k));
    if (path.look.k == "place") {
      l.set("x", Json(round2(path.look.x)));
      l.set("y", Json(round2(path.look.y)));
      l.set("z", Json(round2(path.look.z)));
    }
    j.set("look", std::move(l));
  }
  Json keys = Json::makeArray();
  for (const CamKey& k : path.keys) {
    Json e = Json::makeObject();
    e.set("t", Json(round2(k.t)));
    e.set("x", Json(round2(k.pose.x)));
    e.set("y", Json(round2(k.pose.y)));
    e.set("z", Json(round2(k.pose.z)));
    e.set("yaw", Json(round4(k.pose.yaw)));
    e.set("pitch", Json(round4(k.pose.pitch)));
    e.set("fov", Json(round2(k.pose.fov)));
    if (!k.view.empty()) e.set("view", Json(k.view));
    keys.push(std::move(e));
  }
  j.set("keys", std::move(keys));
  return j;
}

bool pathOf(const Json& j, CamPath& out) {
  if (!j.isObject() || !j.at("keys").isArray()) return false;
  CamPath p;
  p.id = j.at("id").asStr();
  p.name = j.at("name").asStr();
  const std::string ease = j.at("ease").asStr();
  p.ease = ease == "linear" || ease == "in" || ease == "out" ? ease : "inout";
  const Json& l = j.at("look");
  if (l.isObject()) {
    const std::string k = l.at("k").asStr();
    if (k == "place" || k == "car" || k == "ride") p.look.k = k;
    if (k == "place") {
      p.look.x = l.at("x").asNum();
      p.look.y = l.at("y").asNum();
      p.look.z = l.at("z").asNum();
      if (!(p.look.x == p.look.x) || !(p.look.y == p.look.y) || !(p.look.z == p.look.z)) p.look.k.clear();
    }
  }
  for (const Json& e : j.at("keys").array) {
    CamKey k;
    k.t = e.at("t").asNum();
    k.pose.x = e.at("x").asNum();
    k.pose.y = e.at("y").asNum();
    k.pose.z = e.at("z").asNum();
    k.pose.yaw = e.at("yaw").asNum();
    k.pose.pitch = e.at("pitch").asNum();
    const double fov = e.at("fov").asNum();
    k.pose.fov = fov == fov ? std::clamp(fov, 5.0, 120.0) : 50;
    k.view = e.at("view").asStr();
    if (!(k.t == k.t) || !(k.pose.x == k.pose.x) || !(k.pose.y == k.pose.y) || !(k.pose.z == k.pose.z) || !(k.pose.yaw == k.pose.yaw) || !(k.pose.pitch == k.pose.pitch)) continue;
    p.keys.push_back(std::move(k));
  }
  if (p.id.empty() || p.keys.size() < 2) return false;
  tidyPath(p);
  out = std::move(p);
  return true;
}

std::vector<CamPath> readPaths(const patch::PatchSet& set) {
  std::vector<CamPath> out;
  std::vector<std::string> gone;
  for (const patch::Loaded& l : set.patches)
    for (const patch::Op& o : l.doc->ops)
      if (o.op == "del" && o.t.k == "campath" && !o.t.p.empty()) gone.push_back(o.t.p);
  for (const patch::Loaded& l : set.patches) {
    for (const patch::Op& o : l.doc->ops) {
      if (o.op != "content" || o.k != "campath" || o.id.empty()) continue;
      const std::string p = l.doc->id + ":" + o.id;
      if (std::find(gone.begin(), gone.end(), p) != gone.end()) continue;
      CamPath path;
      if (!pathOf(o.v, path)) continue;
      path.p = p;
      const auto same = std::find_if(out.begin(), out.end(), [&path](const CamPath& b) { return b.id == path.id; });
      if (same != out.end()) *same = std::move(path);
      else out.push_back(std::move(path));
    }
  }
  return out;
}

std::vector<CamPath> allPaths(const Editor& ed) { return ed.host().patches ? readPaths(*ed.host().patches) : std::vector<CamPath>(); }

std::string savePath(Editor& ed, CamPath path) {
  path.name = cleanViewName(path.name);
  tidyPath(path);
  if (path.name.empty() || path.keys.size() < 2) return "";
  Step s;
  s.what = path.name;
  s.label = "ed.step.add";
  for (const CamPath& old : allPaths(ed)) {
    if (path.id.empty() || old.id != path.id) continue;
    if (pathJson(old).stringify() == pathJson(path).stringify()) return path.id;
    s.ops.push_back(pathGone(old.p));
    s.label = "ed.step.set";
  }
  if (path.id.empty()) path.id = Editor::newContentId("c-");
  s.ops.push_back(pathOp(ed.session.newThingId(), path));
  return ed.apply(std::move(s)) ? path.id : "";
}

bool removePath(Editor& ed, const std::string& id) {
  for (const CamPath& old : allPaths(ed)) {
    if (old.id != id) continue;
    Step s;
    s.label = "ed.step.delete";
    s.what = old.name;
    s.ops.push_back(pathGone(old.p));
    return ed.apply(std::move(s));
  }
  return false;
}

}  // namespace fs::ed
