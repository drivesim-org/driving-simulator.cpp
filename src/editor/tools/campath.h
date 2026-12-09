// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 14: "scripted rendering … at specific camera flight/path"): a camera path.
 *
 * Keyframes – each a camera's place and direction (CamPose, usually taken from a saved view) at a time – and the
 * flight between them: a Catmull-Rom spline through the eyes whose tangents are measured in time (two keys close in
 * time and far apart in space are flown through fast, not overshot), the heading and the pitch the same way (the
 * heading the short way round), eased at the path's ends (`ease`: 'linear' | 'in' | 'out' | 'inout').  With a
 * look-at target – a place, or what the scene says moves (the player's vehicle, the vehicle ridden) – the eye flies
 * the path and looks at the target instead of along its keys' directions.
 *
 * Kept in the patch as a `content` operation of kind `campath` ({id, name, ease, look: {k, x, y, z}, keys: [{t, x,
 * y, z, yaw, pitch, fov, view}]}); written anew when changed, like a view.  Free of the DOM and of the engine.
 */
#pragma once

#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/views.h"

namespace fs::ed {

struct CamKey {
  /** seconds from the path's start */
  double t = 0;
  CamPose pose;
  /** the saved view it was taken from ('' none): a name to show */
  std::string view;
};

struct CamTarget {
  /** '' none (the keys' own directions) | 'place' | 'car' (the player's vehicle) | 'ride' (the vehicle of the line ridden) */
  std::string k;
  double x = 0, y = 0, z = 0;
};

struct CamPath {
  std::string p;
  std::string id;
  std::string name;
  std::vector<CamKey> keys;
  std::string ease = "inout";
  CamTarget look;
};

/** How long the flight is (s): its last key's time (0 with fewer than two keys). */
double pathDuration(const CamPath& path);
/** Where on the way (0 … 1) the flight is after the share u of its time. */
double easeAt(const std::string& ease, double u);
/** The camera `t` seconds after the path's start (before it: the first key; after it: the last). */
CamPose samplePath(const CamPath& path, double t);
/** The pose turned to look at a point (its place stays). */
void lookAtPoint(CamPose& pose, double x, double y, double z);
/** The keys' times put in order, the first at 0, none closer to the one before than 0.1 s. */
void tidyPath(CamPath& path);
/** A path through views in their order, `seconds` from each to the next. */
CamPath pathOfViews(const std::vector<SavedView>& views, double seconds);

Json pathJson(const CamPath& path);
bool pathOf(const Json& j, CamPath& out);

std::vector<CamPath> readPaths(const patch::PatchSet& set);
std::vector<CamPath> allPaths(const Editor& ed);
/** A path saved – a new one (`path.id` empty) or one written anew; one step.  Its id ('' : no name, or fewer than two keys). */
std::string savePath(Editor& ed, CamPath path);
bool removePath(Editor& ed, const std::string& id);

}  // namespace fs::ed
