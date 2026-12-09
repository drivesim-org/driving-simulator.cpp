// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 14): a scene script played – what the camera is and what is due at a time of the scene's
 * clock.  Free of the game: the game (game_scene.cpp) asks it every picture, puts the camera there and does the
 * actions; the movie renderer steps the clock by exactly one picture's time.
 */
#pragma once

#include <string>
#include <vector>

#include "editor/tools/campath.h"
#include "editor/tools/scene.h"
#include "editor/tools/views.h"

namespace fs {

/** What the picture at a time of a scene is. */
struct SceneShot {
  /** 'pose' (the camera stands at `pose`) | 'car' | 'ride' | 'replay' (the camera is the game's: `mode` says which) | '' (before any camera step: the game's own) */
  std::string cam;
  ed::CamPose pose;
  /** a 'pose' that is to look at what moves: 'car' | 'ride' ('' : as `pose` says) */
  std::string look;
  std::string mode;
  /** the camera step it is in (null: none), and how far into it the clock is (s) */
  const ed::SceneStep* step = nullptr;
  double into = 0;
  /** the words over the picture now ('' none) and how strongly they show (0 … 1: they fade in and out) */
  std::string title;
  std::string sub;
  double titleAlpha = 0;
};

class SceneRun {
 public:
  SceneRun(ed::Scene scene, std::vector<ed::SavedView> views, std::vector<ed::CamPath> paths);

  const ed::Scene scene;
  const double duration;
  /** the scene's clock (s) */
  double t = 0;
  bool ended() const { return t >= duration; }

  /** The picture at a time. */
  SceneShot at(double time) const;
  /**
   * The steps that begin in (from, to] – at `from` = −1 also those at 0: the actions, and the camera steps that
   * start something (a ride, a replay).
   */
  std::vector<const ed::SceneStep*> due(double from, double to) const;

 private:
  const std::vector<ed::SavedView> views_;
  const std::vector<ed::CamPath> paths_;
};

/** How many pictures a movie of `seconds` at `fps` has. */
int movieFrames(double seconds, double fps);
/** The name of picture `index` (from 0) of a movie: "frame-000001.png". */
std::string movieFrameName(int index);
/** What makes a movie file of the pictures in a folder (said when they are written). */
std::string ffmpegLine(const std::string& dir, double fps, const std::string& out = "movie.mp4");

}  // namespace fs
