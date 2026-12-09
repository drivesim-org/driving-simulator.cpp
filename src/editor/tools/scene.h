// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 14: "scripted rendering. For making movie at specific resolution, at specific camera
 * flight/path, show scripted scenes"): a scene script.
 *
 * A scene is a list of steps on one clock (seconds from its start):
 *
 *   camera steps, one after the other – each lasts `d` seconds and begins where the one before ends:
 *     view    the camera stands at a saved view (`ref`: its id) – a cut to it
 *     path    it flies a camera path (`ref`) in `d` seconds (the path's own time stretched to fit)
 *     car     it is on the player's vehicle (`mode`: 'chase' | 'side' | 'front' | 'cockpit')
 *     ride    it rides a line of the timetable (`ref`: the line's name as the list shows it, `text`: towards –
 *             '' any; `mode`: 'passenger' | 'chase'), on a vehicle placed at once (game/lineride.h)
 *     replay  the drive recorded so far is played again from its start, seen from behind
 *   actions, each at its own time `t`:
 *     title   words over the picture for `d` seconds (`text`, a second line `sub`)
 *     drive   the autopilot drives the player's vehicle (`mode`: 'route' – the set route `ref`; 'to' – to the
 *             place (`x`, `z`); 'tour' – a round tour of `n` kilometres)
 *
 * and a head: a name, where the player's vehicle is put at the start (none: where it is), the hour of the day
 * (none: as it is), the weather (none: as it is), and what a movie of it is like – its size and frame rate.
 *
 * In the patch it is a `content` operation of kind `scene`.  For the movie renderer – the tool `fs_movie`, the
 * app's `--scene=` – a scene travels as one self-contained document with the views and paths it uses
 * (`sceneDocument`): {"fsscene": 1, "scene": {…}, "views": […], "paths": […]}.
 *
 * Left for a later release: sound in the movie, depth of field and motion blur, a timeline with tracks, people
 * acting to a script, a traffic light's phase and lane g's garage doors as actions (the lights have no call that
 * sets a phase; the doors' call is not in this branch).
 */
#pragma once

#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/campath.h"
#include "editor/tools/views.h"

namespace fs::ed {

struct SceneStep {
  /** 'view' | 'path' | 'car' | 'ride' | 'replay' | 'title' | 'drive' | 'signal' (the traffic light nearest x, z goes on to its next phase) | 'door' (the garage door or thing that opens nearest x, z: mode 'open' | 'shut' | 'toggle') */
  std::string k;
  /** when it begins (s; a camera step's is worked out: tidyScene) and how long it lasts */
  double t = 0;
  double d = 4;
  std::string ref;
  std::string mode;
  std::string text;
  std::string sub;
  double x = 0, z = 0;
  int n = 0;
};

/** Is it a step the camera is in (they follow each other) – not an action at a time of its own? */
bool cameraStep(const std::string& k);
bool sceneStepKind(const std::string& k);

struct Scene {
  std::string p;
  std::string id;
  std::string name;
  /** where the player's vehicle is put at the start (`placed` false: where it stands) */
  bool placed = false;
  double x = 0, z = 0, yaw = 0;
  /** the hour of the day (−1: as it is) and the weather ('' as it is; the settings' names: 'off', 'rain', 'snow', 'fog' …) */
  double hour = -1;
  std::string weather;
  /** a movie of it */
  int width = 1920;
  int height = 1080;
  double fps = 30;
  std::vector<SceneStep> steps;
};

/** The camera steps one after the other from 0, the actions in the order of their times, numbers within their bounds. */
void tidyScene(Scene& s);
/** How long it is (s): the end of its last camera step – or of its last action, if that is later. */
double sceneDuration(const Scene& s);
/**
 * What is wrong with it, as editor texts' keys ("ed.c26.scene.bad.noCamera", "….noView", "….noPath", "….empty"):
 * no step, no camera step, a view or a path it names that is not there.  Empty: it can be played.
 */
std::vector<std::string> sceneProblems(const Scene& s, const std::vector<SavedView>& views, const std::vector<CamPath>& paths);

Json sceneJson(const Scene& s);
bool sceneOf(const Json& j, Scene& out);

/** The scene with the views and paths it names, as one document – and read back (false and `why`: not one). */
Json sceneDocument(const Scene& s, const std::vector<SavedView>& views, const std::vector<CamPath>& paths);
bool readSceneDocument(const Json& doc, Scene& s, std::vector<SavedView>& views, std::vector<CamPath>& paths, std::string* why = nullptr);

std::vector<Scene> readScenes(const patch::PatchSet& set);
std::vector<Scene> allScenes(const Editor& ed);
/** A scene saved – a new one (`s.id` empty) or one written anew; one step.  Its id ('' : it has no name). */
std::string saveScene(Editor& ed, Scene s);
bool removeScene(Editor& ed, const std::string& id);

}  // namespace fs::ed
