// SPDX-License-Identifier: AGPL-3.0-only
// 2.6.0, lane c: the panel "Scenes and movies" – see scene.h
#include "ui/editor/scene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "game/movie.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

std::string fixed1(double v) {
  char b[32];
  std::snprintf(b, sizeof b, "%.1f", v);
  std::string s = b;
  if (s.size() > 2 && s.substr(s.size() - 2) == ".0") s.resize(s.size() - 2);
  return s;
}

}  // namespace

std::string sceneSeconds(double s) {
  if (s < 60) return fixed1(s) + " s";
  const int whole = static_cast<int>(std::floor(s + 0.5));
  const int sec = whole % 60;
  return std::to_string(whole / 60) + ":" + (sec < 10 ? "0" : "") + std::to_string(sec) + " min";
}

SceneUi::SceneUi(SceneUiHost host_) : host(std::move(host_)) {}

std::string SceneUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void SceneUi::again() {
  if (host.redraw) host.redraw();
}

std::optional<CamPath> SceneUi::path() const {
  for (const CamPath& p : allPaths(*host.editor))
    if (p.id == pathId) return p;
  return std::nullopt;
}

std::optional<Scene> SceneUi::scene() const {
  for (const Scene& s : allScenes(*host.editor))
    if (s.id == sceneId) return s;
  return std::nullopt;
}

// ------------------------------------------------------------------ what the buttons do

std::string SceneUi::pathFromViews() {
  const std::vector<SavedView> views = allViews(*host.editor);
  if (views.size() < 2) return "";
  CamPath p = pathOfViews(views, 4);
  p.name = t("ed.c26.path.unnamed", {{"n", static_cast<double>(allPaths(*host.editor).size() + 1)}});
  pathId = savePath(*host.editor, std::move(p));
  return pathId;
}

bool SceneUi::addKey() {
  std::optional<CamPath> p = path();
  EditCamera* cam = host.camera ? host.camera() : nullptr;
  if (!p || !cam) return false;
  CamKey k;
  k.t = p->keys.empty() ? 0 : p->keys.back().t + 4;
  k.pose = viewOfCamera(*cam, "").pose;
  p->keys.push_back(std::move(k));
  return !savePath(*host.editor, std::move(*p)).empty();
}

bool SceneUi::setKeyToCamera(size_t key) {
  std::optional<CamPath> p = path();
  EditCamera* cam = host.camera ? host.camera() : nullptr;
  if (!p || !cam || key >= p->keys.size()) return false;
  p->keys[key].pose = viewOfCamera(*cam, "").pose;
  p->keys[key].view.clear();
  return !savePath(*host.editor, std::move(*p)).empty();
}

bool SceneUi::removeKey(size_t key) {
  std::optional<CamPath> p = path();
  if (!p || key >= p->keys.size() || p->keys.size() <= 2) return false;
  // (the keys after it come that much sooner)
  const double gap = key + 1 < p->keys.size() ? p->keys[key + 1].t - p->keys[key].t : 0;
  p->keys.erase(p->keys.begin() + static_cast<std::ptrdiff_t>(key));
  for (size_t i = key; i < p->keys.size(); i++) p->keys[i].t -= key == 0 ? gap : 0;
  return !savePath(*host.editor, std::move(*p)).empty();
}

bool SceneUi::stretchKey(size_t key, double by) {
  std::optional<CamPath> p = path();
  if (!p || key + 1 >= p->keys.size()) return false;
  const double gap = p->keys[key + 1].t - p->keys[key].t;
  const double now = std::clamp(gap + by, 0.5, 120.0);
  if (now == gap) return false;
  for (size_t i = key + 1; i < p->keys.size(); i++) p->keys[i].t += now - gap;
  return !savePath(*host.editor, std::move(*p)).empty();
}

bool SceneUi::setEase(const std::string& ease) {
  std::optional<CamPath> p = path();
  if (!p || p->ease == ease) return false;
  p->ease = ease;
  return !savePath(*host.editor, std::move(*p)).empty();
}

bool SceneUi::setLook(const std::string& what) {
  std::optional<CamPath> p = path();
  EditCamera* cam = host.camera ? host.camera() : nullptr;
  if (!p) return false;
  CamTarget look;
  if (what == "place") {
    if (!cam) return false;
    look.k = "place";
    look.x = cam->x;
    look.y = cam->y;
    look.z = cam->z;
  } else if (what == "car" || what == "ride") look.k = what;
  p->look = look;
  return !savePath(*host.editor, std::move(*p)).empty();
}

void SceneUi::preview(const std::string& id) {
  previewing = id == previewing ? std::string() : id;
  previewT = 0;
  again();
}

void SceneUi::frame(double dt) {
  if (previewing.empty()) return;
  EditCamera* cam = host.camera ? host.camera() : nullptr;
  std::optional<CamPath> p;
  for (const CamPath& q : allPaths(*host.editor))
    if (q.id == previewing) p = q;
  if (!cam || !p) {
    previewing.clear();
    again();
    return;
  }
  previewT += std::clamp(dt, 0.0, 0.1);
  SavedView v;
  v.mode = "fly";
  v.pose = samplePath(*p, previewT);
  v.dist = 20;
  cameraToView(*cam, v);
  if (previewT >= pathDuration(*p)) {
    previewing.clear();
    again();
  }
}

std::string SceneUi::newScene(const std::string& name) {
  Scene s;
  s.name = cleanViewName(name);
  if (s.name.empty()) s.name = t("ed.c26.scene.unnamed", {{"n", static_cast<double>(allScenes(*host.editor).size() + 1)}});
  sceneId = saveScene(*host.editor, std::move(s));
  return sceneId;
}

bool SceneUi::addStep(SceneStep step) {
  std::optional<Scene> s = scene();
  if (!s || !sceneStepKind(step.k)) return false;
  if (!cameraStep(step.k) && step.t <= 0 && step.k != "title") step.t = 0;
  s->steps.push_back(std::move(step));
  adding.clear();
  return !saveScene(*host.editor, std::move(*s)).empty();
}

bool SceneUi::removeStep(size_t step) {
  std::optional<Scene> s = scene();
  if (!s || step >= s->steps.size()) return false;
  s->steps.erase(s->steps.begin() + static_cast<std::ptrdiff_t>(step));
  return !saveScene(*host.editor, std::move(*s)).empty();
}

bool SceneUi::nudgeStep(size_t step, double by, bool time) {
  std::optional<Scene> s = scene();
  if (!s || step >= s->steps.size()) return false;
  SceneStep& st = s->steps[step];
  if (time) {
    if (cameraStep(st.k)) return false;
    st.t = std::max(0.0, st.t + by);
  } else st.d = std::max(0.5, st.d + by);
  return !saveScene(*host.editor, std::move(*s)).empty();
}

bool SceneUi::moveStep(size_t step, int by) {
  std::optional<Scene> s = scene();
  if (!s || step >= s->steps.size() || !cameraStep(s->steps[step].k)) return false;
  const long j = static_cast<long>(step) + (by < 0 ? -1 : 1);
  if (j < 0 || j >= static_cast<long>(s->steps.size()) || !cameraStep(s->steps[static_cast<size_t>(j)].k)) return false;
  std::swap(s->steps[step], s->steps[static_cast<size_t>(j)]);
  return !saveScene(*host.editor, std::move(*s)).empty();
}

std::string SceneUi::document(std::string* why) const {
  const std::optional<Scene> s = scene();
  if (!s) {
    if (why) *why = "ed.c26.scene.bad.empty";
    return "";
  }
  const std::vector<SavedView> views = allViews(*host.editor);
  const std::vector<CamPath> paths = allPaths(*host.editor);
  const std::vector<std::string> bad = sceneProblems(*s, views, paths);
  if (!bad.empty()) {
    if (why) *why = bad.front();
    return "";
  }
  return sceneDocument(*s, views, paths).stringify();
}

bool SceneUi::play(bool movie) {
  std::string why;
  const std::string doc = document(&why);
  const std::optional<Scene> s = scene();
  if (doc.empty() || !s || !host.play) {
    if (host.say && !why.empty()) host.say(t(why));
    return false;
  }
  previewing.clear();
  host.play(doc, movie, s->width, s->height, s->fps);
  return true;
}

bool SceneUi::exportScene() {
  std::string why;
  const std::string doc = document(&why);
  const std::optional<Scene> s = scene();
  if (doc.empty() || !s) {
    if (host.say && !why.empty()) host.say(t(why));
    return false;
  }
  SavedView named;
  named.name = s->name;
  std::string file = viewFileName(named);
  // ("view-<name>.png" → "scene-<name>.fsscene.json")
  file = "scene-" + file.substr(5, file.size() - 9) + ".fsscene.json";
  if (!plat::saveFile(file, "application/json", Bytes(doc.begin(), doc.end()))) return false;
  files.push_back(file);
  if (host.say) host.say(t("ed.c26.scene.exported", {{"file", file}}));
  return true;
}

// ------------------------------------------------------------------ the panel

dom::El SceneUi::stepper(const std::string& cls, const std::string& label, const std::string& value, const std::function<void(int dir)>& go) const {
  const dom::El r = el("div", "ed-row ed-c26-stepper " + cls);
  if (!label.empty()) r.append(el("label", "", label));
  const dom::El box = el("div", "ed-c26-steps");
  box.append(iconButton("ed-c26-less", "left", "", label + " −", [go] { go(-1); }), el("span", "ed-c26-value", value), iconButton("ed-c26-more", "right", "", label + " +", [go] { go(1); }));
  r.append(box);
  return r;
}

std::string SceneUi::stepLabel(const SceneStep& st) const {
  if (st.k == "view") {
    for (const SavedView& v : allViews(*host.editor))
      if (v.id == st.ref) return t("ed.c26.step.view", {{"name", v.name}});
    return t("ed.c26.step.view", {{"name", std::string("?")}});
  }
  if (st.k == "path") {
    for (const CamPath& p : allPaths(*host.editor))
      if (p.id == st.ref) return t("ed.c26.step.path", {{"name", p.name}});
    return t("ed.c26.step.path", {{"name", std::string("?")}});
  }
  if (st.k == "car") return t("ed.c26.step.car." + st.mode);
  if (st.k == "ride") {
    const size_t colon = st.ref.find(':');
    return t("ed.c26.step.ride", {{"line", colon == std::string::npos ? st.ref : st.ref.substr(colon + 1)}, {"to", st.text.empty() ? "…" : st.text}});
  }
  if (st.k == "replay") return t("ed.c26.step.replay");
  if (st.k == "title") return t("ed.c26.step.title", {{"text", st.text}});
  if (st.k == "signal") return t("ed.c26.step.signal");
  if (st.k == "door") return t("ed.c26.step.door." + st.mode);
  if (st.k == "drive") {
    if (st.mode == "route") {
      std::string name = st.ref;
      if (host.routes)
        for (const auto& [id, words] : host.routes())
          if (id == st.ref) name = words;
      return t("ed.c26.step.drive.route", {{"name", name}});
    }
    if (st.mode == "to") return t("ed.c26.step.drive.to");
    return t("ed.c26.step.drive.tour", {{"n", static_cast<double>(st.n)}});
  }
  return st.k;
}

void SceneUi::panel(const dom::El& into) {
  into.append(el("h3", "", t("ed.c26.scene.title")), el("p", "ed-muted", t("ed.c26.scene.hint")));
  if (!sceneId.empty()) {
    if (const std::optional<Scene> s = scene()) {
      sceneEditor(into, *s);
      return;
    }
    sceneId.clear();
  }
  if (!pathId.empty()) {
    if (const std::optional<CamPath> p = path()) {
      pathEditor(into, *p);
      return;
    }
    pathId.clear();
  }
  pathsPart(into);
  scenesPart(into);
}

void SceneUi::pathsPart(const dom::El& into) {
  Editor& ed = *host.editor;
  into.append(el("h4", "", t("ed.c26.path.title")));
  const size_t views = allViews(ed).size();
  const dom::El make = iconButton("ed-wide ed-check ed-c26-path-new", "add", t("ed.c26.path.fromViews"), "", [this] {
    pathFromViews();
    again();
  });
  make.disabled(views < 2);
  into.append(make);
  if (views < 2) into.append(el("p", "ed-muted", t("ed.c26.path.needViews")));
  for (const CamPath& p : allPaths(ed)) {
    const std::string id = p.id;
    const dom::El card = el("div", "ed-card ed-c26-path");
    card.dataset("path", id);
    const dom::El head = el("div", "ed-c26-view-head");
    head.append(el("span", "ed-c26-view-title", p.name), el("span", "ed-muted", t("ed.c26.path.sum", {{"n", static_cast<double>(p.keys.size())}, {"time", sceneSeconds(pathDuration(p))}})));
    card.append(head);
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const bool on = previewing == id;
    acts.append(iconButton(std::string("ed-c26-path-preview") + (on ? " on" : ""), on ? "pause" : "play", t(on ? "ed.c26.path.stop" : "ed.c26.path.preview"), "", [this, id] { preview(id); }),
                iconButton("ed-c26-path-edit", "edit", t("ed.c26.edit"), "", [this, id] {
                  pathId = id;
                  again();
                }),
                iconButton("ed-danger ed-c26-path-delete", "delete", "", t("ed.delete"), [this, id] {
                  if (previewing == id) previewing.clear();
                  removePath(*host.editor, id);
                  again();
                }));
    card.append(acts);
    into.append(card);
  }
}

void SceneUi::pathEditor(const dom::El& into, const CamPath& p) {
  const std::string id = p.id;
  into.append(iconButton("ed-wide ed-c26-back", "back", t("ed.signs.back"), "", [this] {
    pathId.clear();
    again();
  }));
  const dom::El name = el("input", "ed-text ed-c26-path-name");
  name.type("text");
  name.value(p.name);
  name.setAttribute("maxlength", "60");
  name.setAttribute("aria-label", t("ed.prop.name"));
  name.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  name.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  name.on("change", [this, name](dom::Event&) {
    if (std::optional<CamPath> q = path()) {
      q->name = name.value();
      savePath(*host.editor, std::move(*q));
      again();
    }
  });
  into.append(name);
  const bool on = previewing == id;
  into.append(iconButton(std::string("ed-wide ed-check ed-c26-path-preview") + (on ? " on" : ""), on ? "pause" : "play", t(on ? "ed.c26.path.stop" : "ed.c26.path.preview"), "", [this, id] { preview(id); }));
  into.append(el("p", "ed-muted", t("ed.c26.path.sum", {{"n", static_cast<double>(p.keys.size())}, {"time", sceneSeconds(pathDuration(p))}})));
  for (size_t i = 0; i < p.keys.size(); i++) {
    const CamKey& k = p.keys[i];
    const dom::El card = el("div", "ed-card ed-c26-key");
    card.dataset("key", std::to_string(i));
    card.append(el("span", "ed-c26-view-title", k.view.empty() ? t("ed.c26.path.key", {{"n", static_cast<double>(i + 1)}}) : k.view));
    const dom::El acts = el("div", "ed-actions ed-wrap");
    acts.append(iconButton("ed-c26-key-go", "goto", "", t("ed.pm.goto"), [this, k] {
                  if (EditCamera* cam = host.camera ? host.camera() : nullptr) {
                    SavedView v;
                    v.mode = "fly";
                    v.pose = k.pose;
                    v.dist = 20;
                    cameraToView(*cam, v);
                  }
                }),
                iconButton("ed-c26-key-set", "edit", t("ed.c26.path.setKey"), "", [this, i] {
                  setKeyToCamera(i);
                  again();
                }));
    const dom::El del = iconButton("ed-danger ed-c26-key-delete", "delete", "", t("ed.delete"), [this, i] {
      removeKey(i);
      again();
    });
    del.disabled(p.keys.size() <= 2);
    acts.append(del);
    card.append(acts);
    if (i + 1 < p.keys.size())
      card.append(stepper("ed-c26-key-time", t("ed.c26.path.toNext"), sceneSeconds(p.keys[i + 1].t - k.t), [this, i](int dir) {
        stretchKey(i, dir * 0.5);
        again();
      }));
    into.append(card);
  }
  into.append(iconButton("ed-wide ed-check ed-c26-key-add", "add", t("ed.c26.path.addKey"), "", [this] {
    addKey();
    again();
  }));
  const auto choices = [&](const char* name, const std::string& label, const std::string& is, const std::vector<std::pair<std::string, std::string>>& list, const std::function<void(const std::string&)>& set) {
    const dom::El r = el("div", std::string("ed-row ed-c26-choice ed-c26-") + name);
    r.append(el("label", "", label));
    const dom::El row = el("div", "ed-choices");
    for (const auto& [value, words] : list) {
      const std::string v = value;
      const dom::El b = iconButton(std::string("ed-choice") + (is == v ? " on" : ""), "", words, "", [this, set, v] {
        set(v);
        again();
      });
      b.dataset("value", v);
      b.setAttribute("aria-pressed", is == v ? "true" : "false");
      row.append(b);
    }
    r.append(row);
    into.append(r);
  };
  choices("ease", t("ed.c26.path.ease"), p.ease, {{"inout", t("ed.c26.path.ease.inout")}, {"linear", t("ed.c26.path.ease.linear")}, {"in", t("ed.c26.path.ease.in")}, {"out", t("ed.c26.path.ease.out")}},
          [this](const std::string& v) { setEase(v); });
  choices("look", t("ed.c26.path.look"), p.look.k.empty() ? "keys" : p.look.k,
          {{"keys", t("ed.c26.path.look.keys")}, {"place", t("ed.c26.path.look.place")}, {"car", t("ed.c26.path.look.car")}, {"ride", t("ed.c26.path.look.ride")}}, [this](const std::string& v) { setLook(v); });
}

void SceneUi::scenesPart(const dom::El& into) {
  Editor& ed = *host.editor;
  into.append(el("h4", "", t("ed.c26.scene.list")));
  const dom::El input = el("input", "ed-text ed-c26-scene-name");
  input.type("text");
  input.placeholder(t("ed.c26.scene.name"));
  input.setAttribute("maxlength", "60");
  input.value(typedName);
  input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  input.on("input", [this, input](dom::Event&) { typedName = input.value(); });
  input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  into.append(input);
  into.append(iconButton("ed-wide ed-check ed-c26-scene-new", "add", t("ed.c26.scene.new"), "", [this, input] {
    newScene(input.value());
    typedName.clear();
    again();
  }));
  // 1-click film preset: the whole Baunatal red-zone tour, saved and opened right away for Play / Render Movie
  into.append(iconButton("ed-wide ed-check ed-c26-scene-preset-redzone", "movie", "Baunatal Red-Zone Film", "Baunatal Red-Zone All-Streets Tour", [this] {
    Json doc;
    Scene s;
    std::vector<SavedView> vs;
    std::vector<CamPath> ps;
    if (Json::parse(baunatalRedZoneMoviePreset(), doc) && readSceneDocument(doc, s, vs, ps)) {
      s.id.clear();
      s.p.clear();
      sceneId = saveScene(*host.editor, std::move(s));
      previewing.clear();
      pathId.clear();
      typedName.clear();
      adding.clear();
      again();
    }
  }));
  // 1-click film preset: 3.5-minute one-take 6-DOF FPV acrobatic drone film across the red zone
  into.append(iconButton("ed-wide ed-check ed-c26-scene-preset-fpv", "movie", "Baunatal FPV Drone Film", "6-DOF One-Take FPV Drone Tour", [this] {
    Json doc;
    Scene s;
    std::vector<SavedView> vs;
    std::vector<CamPath> ps;
    if (Json::parse(baunatalFpvDroneMoviePreset(), doc) && readSceneDocument(doc, s, vs, ps)) {
      s.id.clear();
      s.p.clear();
      sceneId = saveScene(*host.editor, std::move(s));
      previewing.clear();
      pathId.clear();
      typedName.clear();
      adding.clear();
      again();
    }
  }));
  const std::vector<SavedView> views = allViews(ed);
  const std::vector<CamPath> paths = allPaths(ed);
  for (const Scene& s : allScenes(ed)) {
    const std::string id = s.id;
    const dom::El card = el("div", "ed-card ed-c26-scene");
    card.dataset("scene", id);
    const dom::El head = el("div", "ed-c26-view-head");
    head.append(el("span", "ed-c26-view-title", s.name), el("span", "ed-muted", t("ed.c26.scene.sum", {{"n", static_cast<double>(s.steps.size())}, {"time", sceneSeconds(sceneDuration(s))}})));
    card.append(head);
    for (const std::string& bad : sceneProblems(s, views, paths)) card.append(el("p", "ed-warn ed-c26-bad", t(bad)));
    const dom::El acts = el("div", "ed-actions ed-wrap");
    acts.append(iconButton("ed-c26-scene-edit", "edit", t("ed.c26.edit"), "", [this, id] {
                  sceneId = id;
                  adding.clear();
                  again();
                }),
                iconButton("ed-danger ed-c26-scene-delete", "delete", "", t("ed.delete"), [this, id] {
                  removeScene(*host.editor, id);
                  again();
                }));
    card.append(acts);
    into.append(card);
  }
}

void SceneUi::sceneEditor(const dom::El& into, const Scene& s) {
  Editor& ed = *host.editor;
  into.append(iconButton("ed-wide ed-c26-back", "back", t("ed.signs.back"), "", [this] {
    sceneId.clear();
    adding.clear();
    again();
  }));
  const dom::El name = el("input", "ed-text ed-c26-scene-rename");
  name.type("text");
  name.value(s.name);
  name.setAttribute("maxlength", "60");
  name.setAttribute("aria-label", t("ed.prop.name"));
  name.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  name.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  name.on("change", [this, name](dom::Event&) {
    if (std::optional<Scene> q = scene()) {
      q->name = name.value();
      saveScene(*host.editor, std::move(*q));
      again();
    }
  });
  into.append(name);
  const std::vector<std::string> bad = sceneProblems(s, allViews(ed), allPaths(ed));
  for (const std::string& b : bad) into.append(el("p", "ed-warn ed-c26-bad", t(b)));

  // ---- play, render, export
  {
    const dom::El acts = el("div", "ed-actions ed-wrap ed-c26-run");
    const dom::El playBtn = iconButton("ed-c26-scene-play", "play", t("ed.c26.scene.play"), "", [this] { play(false); });
    const dom::El movieBtn = iconButton("ed-c26-scene-movie", "movie", t("ed.c26.scene.movie"), "", [this] { play(true); });
    const dom::El exportBtn = iconButton("ed-c26-scene-export", "download", t("ed.c26.scene.export"), "", [this] { exportScene(); });
    const std::string how = host.encoder ? host.encoder() : "";
    playBtn.disabled(!bad.empty());
    movieBtn.disabled(!bad.empty() || how.empty());
    exportBtn.disabled(!bad.empty());
    acts.append(playBtn, movieBtn, exportBtn);
    into.append(acts);
    into.append(el("p", "ed-muted ed-c26-how",
                   t(how == "webcodecs" ? "ed.c26.movie.how.webcodecs" : how == "recorder" ? "ed.c26.movie.how.recorder" : how == "png" ? "ed.c26.movie.how.png" : "ed.c26.movie.how.none")));
  }

  // ---- the movie's size and rate
  {
    const dom::El r = el("div", "ed-row ed-c26-choice ed-c26-size");
    r.append(el("label", "", t("ed.c26.movie.size")));
    const dom::El row = el("div", "ed-choices");
    for (const MovieSize& m : MOVIE_SIZES) {
      const bool is = s.width == m.width && s.height == m.height;
      const int w = m.width, h = m.height;
      const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", m.name, "", [this, w, h] {
        if (std::optional<Scene> q = scene()) {
          q->width = w;
          q->height = h;
          saveScene(*host.editor, std::move(*q));
          again();
        }
      });
      b.dataset("value", m.name);
      b.setAttribute("aria-pressed", is ? "true" : "false");
      row.append(b);
    }
    r.append(row);
    into.append(r);
    const double mb = movieMemoryMb(s.width, s.height);
    if (mb >= 150) into.append(el("p", "ed-warn ed-c26-memory", t("ed.c26.movie.memory", {{"mb", std::round(mb / 50) * 50}})));
    const dom::El f = el("div", "ed-row ed-c26-choice ed-c26-fps");
    f.append(el("label", "", t("ed.c26.movie.fps")));
    const dom::El frow = el("div", "ed-choices");
    for (const double fps : {24.0, 30.0, 60.0}) {
      const bool is = s.fps == fps;
      const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", std::to_string(static_cast<int>(fps)), "", [this, fps] {
        if (std::optional<Scene> q = scene()) {
          q->fps = fps;
          saveScene(*host.editor, std::move(*q));
          again();
        }
      });
      b.dataset("value", std::to_string(static_cast<int>(fps)));
      b.setAttribute("aria-pressed", is ? "true" : "false");
      frow.append(b);
    }
    f.append(frow);
    into.append(f);
    // … or any size and rate of one's own: width x height (even, 160 x 90 to 7680 x 4320) and 10 to 120 pictures a second
    const dom::El own = el("div", "ed-row ed-c26-choice ed-c26-own");
    const auto number = [&](const char* cls, double value, double lo, double hi, const std::string& label, const std::function<void(Scene&, double)>& put) {
      const dom::El field = el("input", std::string("ed-text ed-c26-num ") + cls);
      field.type("number");
      field.setAttribute("min", std::to_string(static_cast<int>(lo)));
      field.setAttribute("max", std::to_string(static_cast<int>(hi)));
      field.setAttribute("step", "1");
      field.setAttribute("inputmode", "numeric");
      field.setAttribute("aria-label", label);
      field.setAttribute("title", label);
      field.value(std::to_string(static_cast<int>(value)));
      field.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
      field.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
      field.on("change", [this, field, lo, hi, put](dom::Event&) {
        const double v = std::strtod(field.value().c_str(), nullptr);
        if (std::optional<Scene> q = scene(); q && std::isfinite(v)) {
          put(*q, std::clamp(v, lo, hi));
          saveScene(*host.editor, std::move(*q));
        }
        again();
      });
      return field;
    };
    own.append(number("ed-c26-w", s.width, 160, 7680, t("ed.c26.movie.size"), [](Scene& q, double v) { q.width = static_cast<int>(v); }),
               el("span", "ed-muted", "×"),
               number("ed-c26-h", s.height, 90, 4320, t("ed.c26.movie.size"), [](Scene& q, double v) { q.height = static_cast<int>(v); }),
               el("span", "ed-muted", "@"),
               number("ed-c26-rate", s.fps, 10, 120, t("ed.c26.movie.fps"), [](Scene& q, double v) { q.fps = v; }));
    into.append(own);
  }

  // ---- the start
  const auto flag = [&](const char* fname, const std::string& words, bool is, const std::function<void(Scene&)>& turn) {
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-c26-flag") + (is ? " on" : ""), is ? "check" : "", words, "", [this, turn] {
      if (std::optional<Scene> q = scene()) {
        turn(*q);
        saveScene(*host.editor, std::move(*q));
        again();
      }
    });
    b.dataset("flag", fname);
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", is ? "true" : "false");
    into.append(b);
  };
  flag("placed", t("ed.c26.scene.placed"), s.placed, [this](Scene& q) {
    EditCamera* cam = host.camera ? host.camera() : nullptr;
    q.placed = !q.placed && cam;
    if (q.placed) {
      q.x = cam->x;
      q.z = cam->z;
      q.yaw = cam->yaw;
    }
  });
  if (host.hourNow)
    flag("hour", t("ed.c26.scene.hour"), s.hour >= 0, [this](Scene& q) { q.hour = q.hour >= 0 ? -1 : host.hourNow(); });

  // ---- the steps
  into.append(el("h4", "", t("ed.c26.scene.steps", {{"time", sceneSeconds(sceneDuration(s))}})));
  if (s.steps.empty()) into.append(el("p", "ed-muted", t("ed.c26.scene.noSteps")));
  for (size_t i = 0; i < s.steps.size(); i++) {
    const SceneStep& st = s.steps[i];
    const bool cam = cameraStep(st.k);
    const dom::El card = el("div", std::string("ed-card ed-c26-step ed-c26-step-") + st.k);
    card.dataset("step", std::to_string(i));
    const dom::El head = el("div", "ed-c26-view-head");
    head.append(el("span", "ed-c26-view-title", stepLabel(st)), el("span", "ed-muted", t("ed.c26.scene.at", {{"time", sceneSeconds(st.t)}})));
    card.append(head);
    if (cam || st.k == "title")
      card.append(stepper("ed-c26-step-length", t("ed.c26.scene.length"), sceneSeconds(st.d), [this, i](int dir) {
        nudgeStep(i, dir * 0.5, false);
        again();
      }));
    if (!cam)
      card.append(stepper("ed-c26-step-time", t("ed.c26.scene.when"), sceneSeconds(st.t), [this, i](int dir) {
        nudgeStep(i, dir * 0.5, true);
        again();
      }));
    const dom::El acts = el("div", "ed-actions ed-wrap");
    if (cam) {
      const dom::El up = iconButton("ed-c26-step-up", "up", "", t("ed.signs.up"), [this, i] {
        moveStep(i, -1);
        again();
      });
      up.disabled(i == 0);
      const dom::El down = iconButton("ed-c26-step-down", "down", "", t("ed.signs.down"), [this, i] {
        moveStep(i, 1);
        again();
      });
      down.disabled(i + 1 >= s.steps.size() || !cameraStep(s.steps[i + 1].k));
      acts.append(up, down);
    }
    acts.append(iconButton("ed-danger ed-c26-step-delete", "delete", "", t("ed.delete"), [this, i] {
      removeStep(i);
      again();
    }));
    card.append(acts);
    into.append(card);
  }
  addPart(into, s);
}

void SceneUi::addPart(const dom::El& into, const Scene& s) {
  Editor& ed = *host.editor;
  into.append(el("h4", "", t("ed.c26.add.title")));
  const auto pick = [&](const std::string& cls, const std::string& icon, const std::string& words, std::function<void()> run) {
    const dom::El b = iconButton("ed-wide ed-check ed-c26-add " + cls, icon, words, "", [this, run = std::move(run)] {
      run();
      again();
    });
    into.append(b);
    return b;
  };
  const auto step = [](const std::string& k, const std::string& ref = "", const std::string& mode = "") {
    SceneStep st;
    st.k = k;
    st.ref = ref;
    st.mode = mode;
    return st;
  };
  if (adding.empty()) {
    pick("ed-c26-add-view", "camera", t("ed.c26.add.view"), [this] { adding = "view"; }).disabled(allViews(ed).empty());
    pick("ed-c26-add-path", "route", t("ed.c26.add.path"), [this] { adding = "path"; }).disabled(allPaths(ed).empty());
    pick("ed-c26-add-car", "kindCar", t("ed.c26.add.car"), [this] { adding = "car"; });
    pick("ed-c26-add-ride", "line", t("ed.c26.add.ride"), [this] { adding = "ride"; });
    pick("ed-c26-add-replay", "repeat", t("ed.c26.step.replay"), [this, step] { addStep(step("replay")); });
    pick("ed-c26-add-title", "roadText", t("ed.c26.add.titleStep"), [this] { adding = "title"; });
    pick("ed-c26-add-drive", "play", t("ed.c26.add.drive"), [this] { adding = "drive"; });
    pick("ed-c26-add-door", "kindBuilding", t("ed.c26.add.door"), [this] { adding = "door"; });
    // (the traffic light where the camera looks goes on to its next phase – at a time of its own)
    pick("ed-c26-add-signal", "signal", t("ed.c26.add.signal"), [this, step] {
      EditCamera* cam = host.camera ? host.camera() : nullptr;
      if (!cam) return;
      if (host.signalNear && !host.signalNear(cam->x, cam->z)) {
        if (host.say) host.say(t("ed.c26.add.noSignal"));
        return;
      }
      SceneStep st = step("signal");
      st.x = cam->x;
      st.z = cam->z;
      addStep(std::move(st));
    });
    return;
  }
  pick("ed-c26-add-cancel", "back", t("ed.cancel"), [this] { adding.clear(); });
  if (adding == "view") {
    for (const SavedView& v : allViews(ed)) pick("ed-c26-add-one", "camera", v.name, [this, step, id = v.id] { addStep(step("view", id)); }).dataset("ref", v.id);
  } else if (adding == "path") {
    for (const CamPath& p : allPaths(ed)) {
      const double d = pathDuration(p);
      pick("ed-c26-add-one", "route", p.name, [this, step, id = p.id, d] {
        SceneStep st = step("path", id);
        st.d = d;
        addStep(std::move(st));
      }).dataset("ref", p.id);
    }
  } else if (adding == "car") {
    for (const char* m : {"chase", "side", "front", "cockpit"}) pick("ed-c26-add-one", "kindCar", t(std::string("ed.c26.step.car.") + m), [this, step, mode = std::string(m)] { addStep(step("car", "", mode)); }).dataset("ref", m);
  } else if (adding == "ride") {
    const std::vector<SceneLine> lines = host.lines ? host.lines() : std::vector<SceneLine>();
    if (lines.empty()) into.append(el("p", "ed-muted", t("ed.c26.add.noLines")));
    for (const SceneLine& l : lines) {
      pick("ed-c26-add-one", "line", l.label, [this, step, l] {
        SceneStep st = step("ride", l.ref, "passenger");
        st.text = l.to;
        st.d = 30;
        addStep(std::move(st));
      }).dataset("ref", l.ref);
    }
  } else if (adding == "title") {
    const auto field = [&](const char* cls, const std::string& hint, std::string& typed) {
      const dom::El input = el("input", std::string("ed-text ") + cls);
      input.type("text");
      input.placeholder(hint);
      input.setAttribute("maxlength", "100");
      input.value(typed);
      input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
      std::string* into_ = &typed;
      input.on("input", [into_, input](dom::Event&) { *into_ = input.value(); });
      input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
      into.append(input);
    };
    field("ed-c26-title-text", t("ed.c26.add.titleText"), typedTitle);
    field("ed-c26-title-sub", t("ed.c26.add.titleSub"), typedSub);
    const double at = sceneDuration(s);
    pick("ed-c26-add-one", "add", t("ed.c26.add.titleAdd"), [this, step, at] {
      if (cleanViewName(typedTitle).empty()) return;
      SceneStep st = step("title");
      st.text = typedTitle;
      st.sub = typedSub;
      st.t = 0;
      st.d = std::min(4.0, std::max(2.0, at));
      typedTitle.clear();
      typedSub.clear();
      addStep(std::move(st));
    });
  } else if (adding == "door") {
    // (the garage door nearest where the camera looks, 12 m at most, opens, shuts or goes the other way)
    for (const char* m : {"open", "shut", "toggle"})
      pick("ed-c26-add-one", "kindBuilding", t(std::string("ed.c26.step.door.") + m), [this, step, mode = std::string(m)] {
        EditCamera* cam = host.camera ? host.camera() : nullptr;
        if (!cam) return;
        SceneStep st = step("door", "", mode);
        st.x = cam->x;
        st.z = cam->z;
        addStep(std::move(st));
      }).dataset("ref", m);
  } else if (adding == "drive") {
    pick("ed-c26-add-one", "repeat", t("ed.c26.step.drive.tour", {{"n", 3.0}}), [this, step] {
      SceneStep st = step("drive", "", "tour");
      st.n = 3;
      addStep(std::move(st));
    }).dataset("ref", "tour");
    pick("ed-c26-add-one", "goto", t("ed.c26.add.driveHere"), [this, step] {
      EditCamera* cam = host.camera ? host.camera() : nullptr;
      if (!cam) return;
      SceneStep st = step("drive", "", "to");
      st.x = cam->x;
      st.z = cam->z;
      addStep(std::move(st));
    }).dataset("ref", "to");
    if (host.routes)
      for (const auto& [id, words] : host.routes()) pick("ed-c26-add-one", "route", t("ed.c26.step.drive.route", {{"name", words}}), [this, step, rid = id] { addStep(step("drive", rid, "route")); }).dataset("ref", id);
  }
}

}  // namespace fs::ed
