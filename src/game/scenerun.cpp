// SPDX-License-Identifier: AGPL-3.0-only
// 2.6.0, lane c: a scene script played – see scenerun.h
#include "game/scenerun.h"

#include "game/movie.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace fs {

SceneRun::SceneRun(ed::Scene s, std::vector<ed::SavedView> views, std::vector<ed::CamPath> paths)
    : scene(std::move(s)), duration(ed::sceneDuration(scene)), views_(std::move(views)), paths_(std::move(paths)) {}

SceneShot SceneRun::at(double time) const {
  SceneShot shot;
  // the camera step the time lies in (after the last one: the last one, at its end)
  const ed::SceneStep* in = nullptr;
  for (const ed::SceneStep& st : scene.steps) {
    if (!ed::cameraStep(st.k)) continue;
    if (st.t <= time || !in) in = &st;
  }
  if (in) {
    shot.step = in;
    shot.into = std::clamp(time - in->t, 0.0, in->d);
    shot.mode = in->mode;
    if (in->k == "view") {
      for (const ed::SavedView& v : views_)
        if (v.id == in->ref) {
          shot.cam = "pose";
          shot.pose = v.pose;
        }
    } else if (in->k == "path") {
      for (const ed::CamPath& p : paths_)
        if (p.id == in->ref) {
          shot.cam = "pose";
          // (the path's own time stretched over the step)
          const double total = ed::pathDuration(p);
          shot.pose = ed::samplePath(p, in->d > 0 ? shot.into / in->d * total : 0);
          if (p.look.k == "car" || p.look.k == "ride") shot.look = p.look.k;
        }
    } else shot.cam = in->k;
  }
  for (const ed::SceneStep& st : scene.steps) {
    if (st.k != "title" || time < st.t || time > st.t + st.d) continue;
    shot.title = st.text;
    shot.sub = st.sub;
    const double fade = std::min(0.5, st.d / 4);
    shot.titleAlpha = std::clamp(std::min(time - st.t, st.t + st.d - time) / std::max(1e-6, fade), 0.0, 1.0);
  }
  return shot;
}

std::vector<const ed::SceneStep*> SceneRun::due(double from, double to) const {
  std::vector<const ed::SceneStep*> out;
  for (const ed::SceneStep& st : scene.steps)
    if (st.t > from && st.t <= to && st.k != "view" && st.k != "path") out.push_back(&st);
  return out;
}

int movieFrames(double seconds, double fps) { return seconds > 0 && fps > 0 ? std::max(1, static_cast<int>(std::floor(seconds * fps + 0.5))) : 0; }

std::string movieFrameName(int index) {
  char name[32];
  std::snprintf(name, sizeof name, "frame-%06d.png", index + 1);
  return name;
}

std::string ffmpegLine(const std::string& dir, double fps, const std::string& out) {
  char rate[32];
  std::snprintf(rate, sizeof rate, "%g", fps);
  return std::string("ffmpeg -framerate ") + rate + " -i " + (dir.empty() ? std::string() : dir + "/") + "frame-%06d.png -c:v libx264 -pix_fmt yuv420p -crf 18 " + out;
}

}  // namespace fs

namespace fs {

std::string movieEta(int done, int total, double elapsedMs) {
  if (done < 5 || total <= done || !(elapsedMs >= 1000)) return "";
  const double left = std::ceil(elapsedMs / done * (total - done) / 1000);
  if (!std::isfinite(left) || left > 359999) return "";
  const int s = static_cast<int>(left);
  char text[24];
  if (s >= 3600) std::snprintf(text, sizeof text, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
  else std::snprintf(text, sizeof text, "%d:%02d", s / 60, s % 60);
  return text;
}

MovieParts movieParts(int width, int height, int most) {
  MovieParts p;
  most = std::max(16, most);
  p.nx = std::max(1, (width + most - 1) / most);
  p.ny = std::max(1, (height + most - 1) / most);
  p.tw = (width + p.nx - 1) / p.nx;
  p.th = (height + p.ny - 1) / p.ny;
  return p;
}

double movieMemoryMb(int width, int height) {
  // (the canvas's drawing buffer with its samples, the pictures the encoder holds, the textures of a picture that size)
  return static_cast<double>(width) * height * 4 * 12 / 1e6;
}

}  // namespace fs
