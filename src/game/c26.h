// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c: the state of what this lane adds to the game – the wheels' effects in a drive and in its replay,
 * the editor's saved views and their pictures, a scene being played, a movie being rendered, a line being ridden –
 * kept beside Game (game.h names it only), so that game.h, which nearly everything includes, changes rarely.
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "editor/tools/views.h"
#include "engine/engine.h"
#include "game/game.h"
#include "game/lineride.h"
#include "game/movie.h"
#include "game/replay.h"
#include "game/scenerun.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/plat.h"
#include "render/wheelfx.h"

namespace fs {

namespace ed {
class ViewsUi;
class SceneUi;
}  // namespace ed

struct Game::C26 {
  // --- the wheels (game_wheelfx.cpp) ---
  /** tyre smoke, dust, road spray (render/wheelfx.h; in the scene from the first frame) */
  std::unique_ptr<WheelFx> wheelFx;
  /** the wheels of the replay now (none: not recorded, or no replay) */
  std::optional<ReplayFx> fx;
  /** the replay's seeks seen (ReplayView::seeks): on a new one what was laid goes */
  int seeks = 0;
  /** the replay's sound runs */
  bool sound = false;

  // --- the editor's views (game_views.cpp) ---
  std::shared_ptr<ed::ViewsUi> views;
  std::shared_ptr<ed::SceneUi> scenes;
  /** a picture asked for: the view to go to first (none: as the camera stands), how many pictures it has waited */
  struct Shot {
    bool on = false;
    std::optional<ed::SavedView> view;
    std::function<void(Bytes png)> done;
    int waited = 0;
  };
  Shot shot;

  // --- a scene played (game_scene.cpp) ---
  std::unique_ptr<SceneRun> scene;
  /** the scene's clock at the last picture (−1: before its first) */
  double sceneAt = -1;
  /** what was as it was before the scene: the camera mode, the HUD, the world's clock */
  std::string sceneView;
  bool sceneClockReal = true;
  /** the camera step whose start was acted on last */
  const ed::SceneStep* sceneStep = nullptr;
  /** the words over the picture: a plate in front of the camera, drawn into the picture itself (a movie has them) */
  std::shared_ptr<Mesh> titlePlate;
  /** its one canvas and texture, drawn anew for other words (a texture made anew each time was not always sent to the GPU) */
  std::unique_ptr<Canvas> titleCanvas;
  TexturePtr titleTexture;
  std::string titleShown;
  /** the bar while a scene plays or a movie renders (progress, cancel) */
  dom::El sceneBar;
  /** asked by the editor: back into it when the scene is over */
  bool sceneFromEditor = false;
  /** a line ridden from its sheet in the editor ("Rails, stops and lines"): back into the editor, at that line, when the ride is over */
  bool rideFromEditor = false;
  /** the editor's drive-check camera along a road (editor/tools/views.h laneCourse) and how far it is (m; < 0: not driving) */
  std::vector<ed::LaneRidePoint> roadCourse;
  double roadAt = -1;
  /** a scene's "next phase" of a light: the controllers still to be put forward (an amber or a phase just begun waits), and how many pictures each was tried */
  std::vector<std::pair<int, int>> signalAsks;
  std::array<double, 2> rideEditorAt{0, 0};
  /** startPreset has the autopilot drive (a scene's "drive") */
  bool presetByItself = false;
  /** what the scene's end is told to (the tool, the tests) */
  std::function<void()> sceneEnded;

  // --- a movie rendered (game_movie.cpp) ---
  struct Movie {
    bool on = false;
    MovieJob job;
    int frame = 0;
    int total = 0;
    /** the frame's clock (ms): each picture one step of 1000 / fps on */
    double clock = 0;
    /** the world's moment at the movie's start */
    double worldMs = 0;
    /** the real moment it began (ms) – for telling how long the rest takes */
    double began = 0;
    /** 'png' (pictures into a folder – natively) | 'webcodecs' | 'recorder' */
    std::string how;
    /** the canvas as it was */
    int wasW = 0, wasH = 0;
    double wasRatio = 1;
    int written = 0;
    /** the parts a picture is drawn in (one: at once), and the canvas's size meanwhile – a part's, or the picture's */
    MovieParts parts;
    int canvasW = 0, canvasH = 0;
    /** natively, in parts: the whole picture as it is put together (RGBA, rows from the bottom) */
    std::vector<uint8_t> whole;
    /** the world's clock was the real one and the scene names no hour: the sun stays where the drive has it */
    bool keepsSun = false;
  };
  Movie movie;

  // --- a line ridden (game_lineride.cpp) ---
  std::unique_ptr<LineRide> ride;
};

/** game_movie.cpp: after a picture of a movie is drawn, it is kept (a file, the encoder) and the next one is due. */
void movieAfterPicture(Game& game, double dt);
/** game_movie.cpp: the frame's time while a movie renders – each picture exactly one step on (`now` otherwise). */
double movieFrameTime(Game& game, double now, bool& skip);
/** game_movie.cpp: a scene to try the movie renderer with – a flight round the player's vehicle, then the camera behind it, a title; `seconds` long. */
std::string movieDemoScene(Game& game, double seconds, int width = 1280, int height = 720, double fps = 30);
/** game_scene.cpp: the words over the picture put in front of the camera (just before the picture is drawn). */
void scenePlate(Game& game);
/** game_lineride.cpp: a ride's step – where it is by the clock, its strip, its end. */
void rideStep(Game& game, double dt);
/** game_scene.cpp: the scene's bar (progress, cancel) drawn anew. */
void sceneBarDraw(Game& game);

}  // namespace fs
