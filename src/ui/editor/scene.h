// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 14): the panel "Scenes and movies" of the world editor.
 *
 *  - **Camera paths**: a flight through keyframes.  "New path through the saved views" makes one of the views of
 *    the panel "Views" (four seconds from each to the next); a path's keys can be given another time, be set to
 *    where the camera stands now, be added and deleted; the flight eases in and out or not; the camera looks the
 *    way its keys look, or at a place, at the player's vehicle, at the vehicle of a line ridden.  "Preview" flies
 *    the editor's camera along it.
 *  - **Scenes**: a list of steps – the camera at a view, along a path, on the player's vehicle, riding a line,
 *    a replay; words over the picture; the autopilot driving – with a start (where the vehicle is put, the hour).
 *    "Play" leaves the editor and plays it in the world; "Render movie" does the same with a fixed step at the
 *    size and frame rate chosen and keeps every picture (game/movie.h); "Export" hands the scene out as a file
 *    for the tool `fs_movie`.
 *
 * Every change is a step of the editor (undone like any other): paths and scenes are in the patch.
 */
#pragma once

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "editor/camera.h"
#include "editor/editor.h"
#include "editor/tools/campath.h"
#include "editor/tools/scene.h"
#include "editor/tools/views.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

/** A line a scene's camera can ride: what the step keeps (`ref`: "tram:4", `to`: where it goes) and what the list shows. */
struct SceneLine {
  std::string ref;
  std::string to;
  std::string label;
};

struct SceneUiHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  std::function<void(const std::string& words)> say;
  std::function<EditCamera*()> camera;
  std::function<double()> hourNow;
  /** the set routes there are: id, name */
  std::function<std::vector<std::pair<std::string, std::string>>()> routes;
  /** the lines that can be ridden */
  std::function<std::vector<SceneLine>()> lines;
  /** how a movie is made here: 'webcodecs' | 'recorder' | '' (no encoder: natively, pictures by the tool) */
  std::function<std::string()> encoder;
  /** the scene (a scene document as text) played in the world – or rendered as a movie of that size and rate */
  std::function<void(const std::string& doc, bool movie, int width, int height, double fps)> play;
  /** is there a traffic light within 60 m of a place (a scene's step "next phase" is put there)? */
  std::function<bool(double x, double z)> signalNear;
};

class SceneUi {
 public:
  explicit SceneUi(SceneUiHost host);

  void panel(const dom::El& into);
  /** Every picture while the editor is open: a path's preview moves the camera on. */
  void frame(double dt);

  // (what the buttons do – for the tests too)
  /** A path through all saved views, in their order; its id ('' : fewer than two views). */
  std::string pathFromViews();
  /** The camera as it stands as a key at the end of the path being edited. */
  bool addKey();
  bool setKeyToCamera(size_t key);
  bool removeKey(size_t key);
  /** The time from key `key` to the next one made longer or shorter (s). */
  bool stretchKey(size_t key, double by);
  bool setEase(const std::string& ease);
  /** 'keys' | 'place' (where the camera looks now) | 'car' | 'ride' */
  bool setLook(const std::string& what);
  /** The preview of a path begins ('' ends it). */
  void preview(const std::string& pathId);

  std::string newScene(const std::string& name);
  /** A step at the end of the scene being edited (camera steps before the actions). */
  bool addStep(SceneStep step);
  bool removeStep(size_t step);
  /** Its duration (a camera step, a title) or its time (an action) changed by `by` seconds. */
  bool nudgeStep(size_t step, double by, bool time);
  /** A camera step one place up or down among the camera steps. */
  bool moveStep(size_t step, int by);
  /** The scene being edited as a scene document ('' : it cannot be played – `why` an editor text's key). */
  std::string document(std::string* why = nullptr) const;
  bool play(bool movie);
  bool exportScene();

  /** the path and the scene being edited ('' none) */
  std::string pathId;
  std::string sceneId;
  /** the path being previewed, and how far it is (s) */
  std::string previewing;
  double previewT = 0;
  /** what "Add a step" is choosing from ('' : the kinds) */
  std::string adding;
  std::string typedName, typedTitle, typedSub;
  /** the files handed out (their names) */
  std::vector<std::string> files;

 private:
  const SceneUiHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  std::optional<CamPath> path() const;
  std::optional<Scene> scene() const;
  void pathsPart(const dom::El& into);
  void pathEditor(const dom::El& into, const CamPath& p);
  void scenesPart(const dom::El& into);
  void sceneEditor(const dom::El& into, const Scene& s);
  void addPart(const dom::El& into, const Scene& s);
  std::string stepLabel(const SceneStep& st) const;
  dom::El stepper(const std::string& cls, const std::string& label, const std::string& value, const std::function<void(int dir)>& go) const;
};

/** Seconds as the panel writes them: "4 s", "1:05 min". */
std::string sceneSeconds(double s);

}  // namespace fs::ed
