// SPDX-License-Identifier: AGPL-3.0-only
// 2.6.0, lane c: saved views – see views.h
#include "editor/tools/views.h"

#include <algorithm>
#include <cmath>

#include "platform/plat.h"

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

}  // namespace fs::ed
