// SPDX-License-Identifier: AGPL-3.0-only
// 2.6.0, lane c: scene scripts – see scene.h
#include "editor/tools/scene.h"

#include <algorithm>
#include <cmath>

namespace fs::ed {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }
double round4(double v) { return std::round(v * 10000) / 10000; }

patch::Op sceneOp(const std::string& opId, const Scene& s) {
  patch::Op o;
  o.op = "content";
  o.k = "scene";
  o.id = opId;
  o.v = sceneJson(s);
  return o;
}

patch::Op sceneGone(const std::string& p) {
  patch::Op o;
  o.op = "del";
  o.t.k = "scene";
  o.t.p = p;
  return o;
}

std::string words(const std::string& text, size_t most) {
  std::string out = cleanViewName(text);
  if (out.size() > most) {
    out.resize(most);
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
    if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80) != 0) out.pop_back();
  }
  return out;
}

}  // namespace

bool cameraStep(const std::string& k) { return k == "view" || k == "path" || k == "car" || k == "ride" || k == "replay"; }
bool sceneStepKind(const std::string& k) { return cameraStep(k) || k == "title" || k == "drive" || k == "signal" || k == "door"; }

void tidyScene(Scene& s) {
  s.width = std::clamp(s.width, 160, 7680);
  s.height = std::clamp(s.height, 90, 4320);
  // (encoders want even sizes)
  s.width -= s.width % 2;
  s.height -= s.height % 2;
  // (any whole rate from 10 to 120 pictures a second: below 10 a picture's step is longer than the world takes in one)
  s.fps = std::clamp(std::round(std::isfinite(s.fps) ? s.fps : 30.0), 10.0, 120.0);
  std::vector<SceneStep> cams, acts;
  for (SceneStep& st : s.steps) {
    if (!sceneStepKind(st.k)) continue;
    st.d = std::clamp(std::round(st.d * 10) / 10, 0.5, 600.0);
    st.t = std::clamp(std::round(st.t * 10) / 10, 0.0, 3600.0);
    if (st.k == "car" && st.mode != "side" && st.mode != "front" && st.mode != "cockpit") st.mode = "chase";
    if (st.k == "ride" && st.mode != "chase") st.mode = "passenger";
    if (st.k == "door" && st.mode != "open" && st.mode != "shut") st.mode = "toggle";
    if (st.k == "drive") {
      if (st.mode != "route" && st.mode != "to") st.mode = "tour";
      st.n = std::clamp(st.n, 1, 50);
    }
    (cameraStep(st.k) ? cams : acts).push_back(st);
  }
  double t = 0;
  for (SceneStep& st : cams) {
    st.t = t;
    t = std::round((t + st.d) * 10) / 10;
  }
  std::stable_sort(acts.begin(), acts.end(), [](const SceneStep& a, const SceneStep& b) { return a.t < b.t; });
  s.steps = std::move(cams);
  s.steps.insert(s.steps.end(), acts.begin(), acts.end());
}

double sceneDuration(const Scene& s) {
  double end = 0;
  for (const SceneStep& st : s.steps) end = std::max(end, cameraStep(st.k) || st.k == "title" ? st.t + st.d : st.t);
  return end;
}

std::vector<std::string> sceneProblems(const Scene& s, const std::vector<SavedView>& views, const std::vector<CamPath>& paths) {
  std::vector<std::string> out;
  const auto add = [&out](const char* key) {
    if (std::find(out.begin(), out.end(), key) == out.end()) out.push_back(key);
  };
  if (s.steps.empty()) add("ed.c26.scene.bad.empty");
  bool camera = false;
  for (const SceneStep& st : s.steps) {
    camera = camera || cameraStep(st.k);
    if (st.k == "view" && std::find_if(views.begin(), views.end(), [&st](const SavedView& v) { return v.id == st.ref; }) == views.end()) add("ed.c26.scene.bad.noView");
    if (st.k == "path" && std::find_if(paths.begin(), paths.end(), [&st](const CamPath& p) { return p.id == st.ref; }) == paths.end()) add("ed.c26.scene.bad.noPath");
    if (st.k == "ride" && st.ref.empty()) add("ed.c26.scene.bad.noLine");
    if (st.k == "drive" && st.mode == "route" && st.ref.empty()) add("ed.c26.scene.bad.noRoute");
  }
  if (!s.steps.empty() && !camera) add("ed.c26.scene.bad.noCamera");
  return out;
}

Json sceneJson(const Scene& s) {
  Json j = Json::makeObject();
  j.set("id", Json(s.id));
  j.set("name", Json(s.name));
  if (s.placed) {
    Json at = Json::makeObject();
    at.set("x", Json(round2(s.x)));
    at.set("z", Json(round2(s.z)));
    at.set("yaw", Json(round4(s.yaw)));
    j.set("start", std::move(at));
  }
  if (s.hour >= 0) j.set("hour", Json(round2(s.hour)));
  if (!s.weather.empty()) j.set("weather", Json(s.weather));
  j.set("w", Json(s.width));
  j.set("h", Json(s.height));
  j.set("fps", Json(s.fps));
  Json steps = Json::makeArray();
  for (const SceneStep& st : s.steps) {
    Json e = Json::makeObject();
    e.set("k", Json(st.k));
    e.set("t", Json(round2(st.t)));
    if (cameraStep(st.k) || st.k == "title") e.set("d", Json(round2(st.d)));
    if (!st.ref.empty()) e.set("ref", Json(st.ref));
    if (!st.mode.empty()) e.set("mode", Json(st.mode));
    if (!st.text.empty()) e.set("text", Json(st.text));
    if (!st.sub.empty()) e.set("sub", Json(st.sub));
    if (st.k == "drive" && st.mode == "to") {
      e.set("x", Json(round2(st.x)));
      e.set("z", Json(round2(st.z)));
    }
    if (st.k == "drive" && st.mode == "tour") e.set("n", Json(st.n));
    if (st.k == "signal" || st.k == "door") {
      e.set("x", Json(round2(st.x)));
      e.set("z", Json(round2(st.z)));
    }
    steps.push(std::move(e));
  }
  j.set("steps", std::move(steps));
  return j;
}

bool sceneOf(const Json& j, Scene& out) {
  if (!j.isObject() || !j.at("steps").isArray()) return false;
  Scene s;
  s.id = j.at("id").asStr();
  s.name = words(j.at("name").asStr(), 240);
  const Json& at = j.at("start");
  if (at.isObject() && at.at("x").isNumber() && at.at("z").isNumber()) {
    s.placed = true;
    s.x = at.at("x").number;
    s.z = at.at("z").number;
    s.yaw = at.at("yaw").isNumber() ? at.at("yaw").number : 0;
  }
  const double hour = j.at("hour").asNum();
  s.hour = hour == hour && hour >= 0 && hour <= 24 ? hour : -1;
  s.weather = words(j.at("weather").asStr(), 24);
  if (j.at("w").isNumber()) s.width = static_cast<int>(j.at("w").number);
  if (j.at("h").isNumber()) s.height = static_cast<int>(j.at("h").number);
  if (j.at("fps").isNumber()) s.fps = j.at("fps").number;
  for (const Json& e : j.at("steps").array) {
    if (!e.isObject()) continue;
    SceneStep st;
    st.k = e.at("k").asStr();
    if (!sceneStepKind(st.k)) continue;
    const double t = e.at("t").asNum(), d = e.at("d").asNum();
    st.t = t == t ? t : 0;
    st.d = d == d ? d : 4;
    st.ref = words(e.at("ref").asStr(), 120);
    st.mode = words(e.at("mode").asStr(), 24);
    st.text = words(e.at("text").asStr(), 400);
    st.sub = words(e.at("sub").asStr(), 400);
    if (e.at("x").isNumber()) st.x = e.at("x").number;
    if (e.at("z").isNumber()) st.z = e.at("z").number;
    if (e.at("n").isNumber()) st.n = static_cast<int>(e.at("n").number);
    s.steps.push_back(std::move(st));
  }
  if (s.id.empty()) return false;
  tidyScene(s);
  out = std::move(s);
  return true;
}

Json sceneDocument(const Scene& s, const std::vector<SavedView>& views, const std::vector<CamPath>& paths) {
  Json doc = Json::makeObject();
  doc.set("fsscene", Json(1));
  doc.set("scene", sceneJson(s));
  Json vs = Json::makeArray(), ps = Json::makeArray();
  std::vector<std::string> done;
  for (const SceneStep& st : s.steps) {
    if (st.ref.empty() || std::find(done.begin(), done.end(), st.k + " " + st.ref) != done.end()) continue;
    done.push_back(st.k + " " + st.ref);
    if (st.k == "view")
      for (const SavedView& v : views)
        if (v.id == st.ref) vs.push(viewJson(v));
    if (st.k == "path")
      for (const CamPath& p : paths)
        if (p.id == st.ref) ps.push(pathJson(p));
  }
  doc.set("views", std::move(vs));
  doc.set("paths", std::move(ps));
  return doc;
}

bool readSceneDocument(const Json& doc, Scene& s, std::vector<SavedView>& views, std::vector<CamPath>& paths, std::string* why) {
  const auto no = [why](const char* w) {
    if (why) *why = w;
    return false;
  };
  if (!doc.isObject() || !doc.at("fsscene").isNumber()) return no("not a scene document (no \"fsscene\")");
  if (doc.at("fsscene").number >= 2) return no("a scene document of a newer game");
  if (!sceneOf(doc.at("scene"), s)) return no("the document's scene has no id or no steps");
  views.clear();
  paths.clear();
  if (doc.at("views").isArray())
    for (const Json& j : doc.at("views").array) {
      SavedView v;
      if (viewOf(j, v)) views.push_back(std::move(v));
    }
  if (doc.at("paths").isArray())
    for (const Json& j : doc.at("paths").array) {
      CamPath p;
      if (pathOf(j, p)) paths.push_back(std::move(p));
    }
  const std::vector<std::string> bad = sceneProblems(s, views, paths);
  if (!bad.empty()) {
    static std::string kept;
    kept = "the scene cannot be played: " + bad.front();
    return no(kept.c_str());
  }
  return true;
}

std::vector<Scene> readScenes(const patch::PatchSet& set) {
  std::vector<Scene> out;
  std::vector<std::string> gone;
  for (const patch::Loaded& l : set.patches)
    for (const patch::Op& o : l.doc->ops)
      if (o.op == "del" && o.t.k == "scene" && !o.t.p.empty()) gone.push_back(o.t.p);
  for (const patch::Loaded& l : set.patches) {
    for (const patch::Op& o : l.doc->ops) {
      if (o.op != "content" || o.k != "scene" || o.id.empty()) continue;
      const std::string p = l.doc->id + ":" + o.id;
      if (std::find(gone.begin(), gone.end(), p) != gone.end()) continue;
      Scene s;
      if (!sceneOf(o.v, s)) continue;
      s.p = p;
      const auto same = std::find_if(out.begin(), out.end(), [&s](const Scene& b) { return b.id == s.id; });
      if (same != out.end()) *same = std::move(s);
      else out.push_back(std::move(s));
    }
  }
  return out;
}

std::vector<Scene> allScenes(const Editor& ed) { return ed.host().patches ? readScenes(*ed.host().patches) : std::vector<Scene>(); }

std::string saveScene(Editor& ed, Scene s) {
  s.name = cleanViewName(s.name);
  if (s.name.empty()) return "";
  tidyScene(s);
  Step step;
  step.what = s.name;
  step.label = "ed.step.add";
  for (const Scene& old : allScenes(ed)) {
    if (s.id.empty() || old.id != s.id) continue;
    if (sceneJson(old).stringify() == sceneJson(s).stringify()) return s.id;
    step.ops.push_back(sceneGone(old.p));
    step.label = "ed.step.set";
  }
  if (s.id.empty()) s.id = Editor::newContentId("s-");
  step.ops.push_back(sceneOp(ed.session.newThingId(), s));
  return ed.apply(std::move(step)) ? s.id : "";
}

bool removeScene(Editor& ed, const std::string& id) {
  for (const Scene& old : allScenes(ed)) {
    if (old.id != id) continue;
    Step step;
    step.label = "ed.step.delete";
    step.what = old.name;
    step.ops.push_back(sceneGone(old.p));
    return ed.apply(std::move(step));
  }
  return false;
}

}  // namespace fs::ed
