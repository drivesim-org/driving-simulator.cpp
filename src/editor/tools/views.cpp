// SPDX-License-Identifier: AGPL-3.0-only
// 2.6.0, lane c: saved views – see views.h
#include "editor/tools/views.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "platform/plat.h"
#include "world/world.h"

namespace fs::ed {

namespace {

const char* const DEVICE_KEY = "fs.ed.views";

double round2(double v) { return std::round(v * 100) / 100; }
double round4(double v) { return std::round(v * 10000) / 10000; }

patch::Op viewOp(const std::string& opId, const SavedView& v) {
  patch::Op o;
  o.op = "content";
  o.k = "view";
  o.id = opId;
  o.v = viewJson(v);
  return o;
}

patch::Op viewGone(const std::string& p) {
  patch::Op o;
  o.op = "del";
  o.t.k = "view";
  o.t.p = p;
  return o;
}

void sortViews(std::vector<SavedView>& list) {
  std::stable_sort(list.begin(), list.end(), [](const SavedView& a, const SavedView& b) { return a.n < b.n; });
}

/** the list written where each view is kept: the device's at once, the patch's as operations of one step */
bool writeBack(Editor& ed, const std::vector<SavedView>& before, const std::vector<SavedView>& now, const std::string& label, const std::string& what) {
  std::vector<SavedView> device;
  Step s;
  s.label = label;
  s.what = what;
  for (const SavedView& v : now) {
    if (v.device) {
      device.push_back(v);
      continue;
    }
    const auto old = std::find_if(before.begin(), before.end(), [&v](const SavedView& b) { return b.id == v.id && !b.device; });
    if (old != before.end() && viewJson(*old).stringify() == viewJson(v).stringify()) continue;
    if (old != before.end() && !old->p.empty()) s.ops.push_back(viewGone(old->p));
    s.ops.push_back(viewOp(ed.session.newThingId(), v));
  }
  // (gone from the patch: deleted, or kept on the device from now on)
  for (const SavedView& b : before) {
    if (b.device || b.p.empty()) continue;
    const auto still = std::find_if(now.begin(), now.end(), [&b](const SavedView& v) { return v.id == b.id && !v.device; });
    if (still == now.end()) s.ops.push_back(viewGone(b.p));
  }
  std::vector<SavedView> deviceBefore;
  for (const SavedView& b : before)
    if (b.device) deviceBefore.push_back(b);
  bool changed = false;
  if (device.size() != deviceBefore.size()) changed = true;
  for (size_t i = 0; !changed && i < device.size(); i++) changed = viewJson(device[i]).stringify() != viewJson(deviceBefore[i]).stringify();
  if (changed) keepDeviceViews(ed.host().region, device);
  if (!s.ops.empty()) changed = ed.apply(std::move(s)) || changed;
  return changed;
}

}  // namespace

Json viewJson(const SavedView& v) {
  Json j = Json::makeObject();
  j.set("id", Json(v.id));
  j.set("name", Json(v.name));
  j.set("n", Json(v.n));
  j.set("mode", Json(v.mode));
  j.set("x", Json(round2(v.pose.x)));
  j.set("y", Json(round2(v.pose.y)));
  j.set("z", Json(round2(v.pose.z)));
  j.set("yaw", Json(round4(v.pose.yaw)));
  j.set("pitch", Json(round4(v.pose.pitch)));
  j.set("fov", Json(round2(v.pose.fov)));
  j.set("dist", Json(round2(v.dist)));
  if (v.hour >= 0) j.set("hour", Json(round2(v.hour)));
  return j;
}

bool viewOf(const Json& j, SavedView& out) {
  if (!j.isObject()) return false;
  SavedView v;
  v.id = j.at("id").asStr();
  v.name = j.at("name").asStr();
  const double n = j.at("n").asNum();
  v.n = n == n ? static_cast<int>(n) : 0;
  const std::string mode = j.at("mode").asStr();
  v.mode = mode == "top" || mode == "fly" || mode == "walk" ? mode : "orbit";
  v.pose.x = j.at("x").asNum();
  v.pose.y = j.at("y").asNum();
  v.pose.z = j.at("z").asNum();
  v.pose.yaw = j.at("yaw").asNum();
  v.pose.pitch = j.at("pitch").asNum();
  const double fov = j.at("fov").asNum();
  v.pose.fov = fov == fov ? std::clamp(fov, 5.0, 120.0) : 50;
  const double dist = j.at("dist").asNum();
  v.dist = dist == dist ? std::clamp(dist, 1.0, 5000.0) : 60;
  const double hour = j.at("hour").asNum();
  v.hour = hour == hour && hour >= 0 && hour <= 24 ? hour : -1;
  if (v.id.empty() || !(v.pose.x == v.pose.x) || !(v.pose.y == v.pose.y) || !(v.pose.z == v.pose.z) || !(v.pose.yaw == v.pose.yaw) || !(v.pose.pitch == v.pose.pitch)) return false;
  out = std::move(v);
  return true;
}

SavedView viewOfCamera(const EditCamera& cam, const std::string& name) {
  SavedView v;
  v.name = cleanViewName(name);
  v.mode = cam.mode();
  cam.eye(v.pose.x, v.pose.y, v.pose.z);
  v.pose.yaw = cam.yaw;
  // (the editor's camera counts its pitch downwards; straight down in the top view)
  v.pose.pitch = cam.top ? -1.5533 : -cam.pitch;
  v.pose.fov = cam.fov();
  v.dist = cam.dist;
  return v;
}

void cameraToView(EditCamera& cam, const SavedView& v) {
  cam.top = v.mode == "top";
  cam.walk = v.mode == "walk";
  cam.fly = v.mode == "fly" || cam.walk;
  cam.dist = std::clamp(v.dist, EditCamera::MIN_DIST, EditCamera::MAX_DIST);
  if (!cam.top) cam.pitch = cam.fly ? std::clamp(-v.pose.pitch, -1.3, 1.5) : std::clamp(-v.pose.pitch, 0.12, 1.5);
  cam.setEye(v.pose.x, v.pose.y, v.pose.z, v.pose.yaw, cam.top ? cam.pitch : -v.pose.pitch);
}

std::string cleanViewName(const std::string& name) {
  std::string out;
  for (char c : name) out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
  while (!out.empty() && out.back() == ' ') out.pop_back();
  size_t from = 0;
  while (from < out.size() && out[from] == ' ') from++;
  out = out.substr(from);
  if (out.size() > 240) {
    out.resize(240);
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
    if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80) != 0) out.pop_back();
  }
  return out;
}

std::string viewFileName(const SavedView& v) {
  std::string slug;
  for (char c : v.name) {
    const unsigned char u = static_cast<unsigned char>(c);
    if ((u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || u >= 0x80) slug += c;
    else if (!slug.empty() && slug.back() != '-') slug += '-';
  }
  while (!slug.empty() && slug.back() == '-') slug.pop_back();
  if (slug.empty()) slug = v.id.empty() ? "picture" : v.id;
  return "view-" + slug + ".png";
}

std::vector<SavedView> readViews(const patch::PatchSet& set) {
  std::vector<SavedView> out;
  std::vector<std::string> gone;
  for (const patch::Loaded& l : set.patches)
    for (const patch::Op& o : l.doc->ops)
      if (o.op == "del" && o.t.k == "view" && !o.t.p.empty()) gone.push_back(o.t.p);
  for (const patch::Loaded& l : set.patches) {
    for (const patch::Op& o : l.doc->ops) {
      if (o.op != "content" || o.k != "view" || o.id.empty()) continue;
      const std::string p = l.doc->id + ":" + o.id;
      if (std::find(gone.begin(), gone.end(), p) != gone.end()) continue;
      SavedView v;
      if (!viewOf(o.v, v)) continue;
      v.p = p;
      v.device = false;
      // (of one id the later holds)
      const auto same = std::find_if(out.begin(), out.end(), [&v](const SavedView& b) { return b.id == v.id; });
      if (same != out.end()) *same = std::move(v);
      else out.push_back(std::move(v));
    }
  }
  sortViews(out);
  return out;
}

std::vector<SavedView> deviceViews(const std::string& map) {
  std::vector<SavedView> out;
  const std::optional<std::string> kept = plat::localStorage().getItem(DEVICE_KEY);
  Json all;
  if (!kept || !Json::parse(*kept, all) || !all.isObject()) return out;
  const Json& list = all.at(map.empty() ? "-" : map);
  if (!list.isArray()) return out;
  for (const Json& j : list.array) {
    SavedView v;
    if (!viewOf(j, v)) continue;
    v.device = true;
    out.push_back(std::move(v));
  }
  sortViews(out);
  return out;
}

void keepDeviceViews(const std::string& map, const std::vector<SavedView>& views) {
  Json all;
  const std::optional<std::string> kept = plat::localStorage().getItem(DEVICE_KEY);
  if (!kept || !Json::parse(*kept, all) || !all.isObject()) all = Json::makeObject();
  Json list = Json::makeArray();
  for (const SavedView& v : views) list.push(viewJson(v));
  all.set(map.empty() ? "-" : map, std::move(list));
  plat::localStorage().setItem(DEVICE_KEY, all.stringify());
}

std::vector<SavedView> allViews(const Editor& ed) {
  std::vector<SavedView> out = ed.host().patches ? readViews(*ed.host().patches) : std::vector<SavedView>();
  for (SavedView& v : deviceViews(ed.host().region)) {
    // (one kept in a patch too: the patch's is the one)
    if (std::find_if(out.begin(), out.end(), [&v](const SavedView& b) { return b.id == v.id; }) == out.end()) out.push_back(std::move(v));
  }
  sortViews(out);
  return out;
}

std::string saveView(Editor& ed, SavedView v) {
  v.name = cleanViewName(v.name);
  if (v.name.empty()) return "";
  const std::vector<SavedView> before = allViews(ed);
  std::vector<SavedView> now = before;
  const auto old = std::find_if(now.begin(), now.end(), [&v](const SavedView& b) { return !v.id.empty() && b.id == v.id; });
  const bool overwrote = old != now.end();
  if (overwrote) {
    v.n = old->n;
    v.p = old->p;
    *old = v;
  } else {
    if (v.id.empty()) v.id = Editor::newContentId("v-");
    v.n = before.empty() ? 1 : before.back().n + 1;
    v.p.clear();
    now.push_back(v);
  }
  writeBack(ed, before, now, overwrote ? "ed.step.set" : "ed.step.add", v.name);
  return v.id;
}

bool removeView(Editor& ed, const std::string& id) {
  const std::vector<SavedView> before = allViews(ed);
  std::vector<SavedView> now;
  std::string name;
  for (const SavedView& v : before) {
    if (v.id == id) name = v.name;
    else now.push_back(v);
  }
  if (now.size() == before.size()) return false;
  return writeBack(ed, before, now, "ed.step.delete", name);
}

bool moveView(Editor& ed, const std::string& id, int by) {
  const std::vector<SavedView> before = allViews(ed);
  std::vector<SavedView> now = before;
  for (size_t i = 0; i < now.size(); i++) {
    if (now[i].id != id) continue;
    const long j = static_cast<long>(i) + (by < 0 ? -1 : 1);
    if (j < 0 || j >= static_cast<long>(now.size())) return false;
    // (their places in the list change hands – equal ones are told apart first)
    for (size_t k = 0; k < now.size(); k++) now[k].n = static_cast<int>(k) + 1;
    std::swap(now[i].n, now[static_cast<size_t>(j)].n);
    sortViews(now);
    return writeBack(ed, before, now, "ed.step.set", before[i].name);
  }
  return false;
}

namespace {

/** the ground-plane heading of an edge at station s, as a unit vector along a→b */
void tangentAt(const Edge& e, double s, double& tx, double& tz) {
  PolySample p;
  samplePolyline(e.pl, std::clamp(s, 0.0, e.pl.len), p);
  tx = p.tx;
  tz = p.tz;
}

bool drivable(const Edge& e, int dir) {
  // (a road whose lanes are not known is taken both ways)
  if (e.lanesF == 0 && e.lanesB == 0) return true;
  return dir > 0 ? e.lanesF > 0 : e.lanesB > 0;
}

}  // namespace

std::vector<LaneRidePoint> laneCourse(World& world, double x, double z, double yaw, double maxLen) {
  std::vector<LaneRidePoint> out;
  SurfaceHit hit;
  if (!world.nearestRoad(x, z, 40, 0, hit) || !hit.edge || hit.edge->pl.len <= 0) return out;
  const Edge* e = hit.edge;
  double tx = 0, tz = 0;
  tangentAt(*e, hit.s, tx, tz);
  // the way the camera looks: forward is (−sin yaw, −cos yaw)
  int dir = tx * -std::sin(yaw) + tz * -std::cos(yaw) >= 0 ? 1 : -1;
  if (!drivable(*e, dir)) dir = -dir;
  double s = hit.s;
  std::vector<const Edge*> seen;
  double m = 0;
  while (e && m < maxLen) {
    seen.push_back(e);
    const int lanes = dir > 0 ? e->lanesF : e->lanesB;
    const int other = dir > 0 ? e->lanesB : e->lanesF;
    const double lw = e->laneW > 0 ? e->laneW : 3.0;
    // (the right-hand lane: half a lane right of the middle on a two-way road; on a one-way road its rightmost lane)
    const double right = other > 0 || (lanes == 0 && other == 0) ? lw * 0.5 : std::max(0, lanes - 1) * lw * 0.5;
    const double limit = dir > 0 ? e->maxF : e->maxB;
    const double speed = std::clamp(limit > 0 ? limit : 50.0, 10.0, 130.0) / 3.6;
    const double end = dir > 0 ? e->pl.len : 0;
    for (;;) {
      PolySample p;
      samplePolyline(e->pl, s, p);
      const double dx = p.tx * dir, dz = p.tz * dir;
      LaneRidePoint q;
      // (right of the way driven: (−dz, dx))
      q.x = p.x - dz * right;
      q.z = p.z + dx * right;
      q.y = p.y;
      q.speed = speed;
      if (!out.empty()) m += std::hypot(q.x - out.back().x, q.z - out.back().z);
      q.m = m;
      out.push_back(q);
      if (s == end || m >= maxLen) break;
      s = dir > 0 ? std::min(end, s + 2) : std::max(end, s - 2);
    }
    if (m >= maxLen) break;
    // on through the junction: the road that turns least
    const Node* n = dir > 0 ? e->b : e->a;
    if (!n) break;
    tangentAt(*e, end, tx, tz);
    const double hx = tx * dir, hz = tz * dir;
    const Edge* next = nullptr;
    int nextDir = 1;
    double best = 2.1;  // (about 120°)
    for (const Arm* a : n->arms) {
      if (!a || !a->edge || a->edge == e || a->edge->pl.len <= 0) continue;
      if (std::find(seen.begin(), seen.end(), a->edge) != seen.end()) continue;
      const int d = a->out ? 1 : -1;
      if (!drivable(*a->edge, d)) continue;
      double ax = 0, az = 0;
      tangentAt(*a->edge, a->out ? 0 : a->edge->pl.len, ax, az);
      const double turn = std::abs(std::atan2(hx * az * d - hz * ax * d, hx * ax * d + hz * az * d));
      if (turn < best) {
        best = turn;
        next = a->edge;
        nextDir = d;
      }
    }
    e = next;
    dir = nextDir;
    if (e) s = dir > 0 ? 0 : e->pl.len;
  }
  if (out.size() < 2) out.clear();
  return out;
}

bool laneCourseAt(const std::vector<LaneRidePoint>& c, double m, double& x, double& y, double& z, double& yaw, double& speed) {
  if (c.size() < 2 || m > c.back().m || m < 0) return false;
  const auto at = [&c](double mm, double& px, double& py, double& pz, double& sp) {
    mm = std::clamp(mm, 0.0, c.back().m);
    size_t i = static_cast<size_t>(std::upper_bound(c.begin(), c.end(), mm, [](double v, const LaneRidePoint& p) { return v < p.m; }) - c.begin());
    i = std::clamp<size_t>(i, 1, c.size() - 1);
    const LaneRidePoint& a = c[i - 1];
    const LaneRidePoint& b = c[i];
    const double u = b.m > a.m ? (mm - a.m) / (b.m - a.m) : 0;
    px = a.x + (b.x - a.x) * u;
    py = a.y + (b.y - a.y) * u;
    pz = a.z + (b.z - a.z) * u;
    sp = a.speed;
  };
  at(m, x, y, z, speed);
  // (the heading from a little behind to a little ahead: smooth through the junctions)
  double ax = 0, ay = 0, az = 0, bx = 0, by = 0, bz = 0, s2 = 0;
  at(m - 4, ax, ay, az, s2);
  at(m + 6, bx, by, bz, s2);
  if (std::hypot(bx - ax, bz - az) > 1e-6) yaw = std::atan2(-(bx - ax), -(bz - az));
  return true;
}

}  // namespace fs::ed
