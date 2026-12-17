// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 14: "making movie at specific resolution"): a scene rendered as a movie.
 *
 * The scene is played with a fixed step – every picture is exactly 1 / fps of the scene's and the world's time,
 * however long it takes to draw – on a canvas of the size chosen, and each picture is kept:
 *
 *  - natively (the tool `fs_movie`, the app's `--scene=… --out=dir`): a PNG file each ("frame-000001.png" …) in a
 *    folder, and the ffmpeg line that makes a movie of them is said;
 *  - in the browser: encoded as it goes – WebCodecs' VideoEncoder into a WebM file where the browser has it (every
 *    picture exactly once, as slow as it must be), else MediaRecorder on the canvas's stream (in real time: a
 *    device too slow for the size chosen drops pictures; the game says which of the two it is) – and handed to
 *    the player as a file at the end.
 *
 * A picture need not fit the screen or the graphics device: beyond 4096 pixels a side it is drawn in parts, each a
 * window of the whole (Camera::setViewOffset), and put together (MovieJob::tile).
 *
 * Left for a later release: sound in the movie, depth of field, motion blur.
 */
#pragma once

#include <functional>
#include <string>

namespace fs {

struct MovieJob {
  /** the scene: a scene document as text (editor/tools/scene.h sceneDocument) */
  std::string scene;
  /** the pictures' size and rate (0: the scene's own) */
  int width = 0;
  int height = 0;
  double fps = 0;
  /** natively: the folder the pictures are written into ('' : none are – the scene is only stepped) */
  std::string out;
  /**
   * A picture larger than this (its longer side, pixels) is drawn in parts – each a window of the whole picture, as
   * large as the canvas is meanwhile – and put together: a picture need not fit the screen, nor what the graphics
   * device draws at once (0: 4096, or the device's largest if that is less).  Such a picture is the world's alone:
   * what is laid over it on the glass (rain on the windscreen, the zoomed mirror) is not in it.
   */
  int tile = 0;
  /** at most this many pictures (0: the whole scene) */
  int maxFrames = 0;
  /** the movie file's name in the browser */
  std::string file = "movie.webm";
  /** pictures done of how many */
  std::function<void(int done, int total)> progress;
  /** over: `ok` and what was made (the folder or the file), or why not */
  std::function<void(bool ok, const std::string& what)> finished;
};

/** The sizes offered ("720p" … "8K"): their names, and the size of one. */
struct MovieSize {
  const char* name;
  int width;
  int height;
};
inline constexpr MovieSize MOVIE_SIZES[] = {{"720p", 1280, 720}, {"1080p", 1920, 1080}, {"1440p", 2560, 1440}, {"4K", 3840, 2160}, {"8K", 7680, 4320}};
/** The largest picture of a movie (8K). */
inline constexpr int MOVIE_MAX_W = 7680, MOVIE_MAX_H = 4320;
/**
 * How long the rest of a movie takes, as text ("0:42", "12:05", "1:03:20"): `done` of `total` pictures took
 * `elapsedMs`.  Empty while that cannot be told (the first pictures, which carry the loading of the world).
 */
std::string movieEta(int done, int total, double elapsedMs);
/**
 * The parts a picture of `width` × `height` is drawn in where a part's sides are at most `most`: `nx` × `ny` of
 * them, each `tw` × `th` (all the same size; the last of a row or column may reach beyond the picture).
 * One part: the picture is drawn at once.
 */
struct MovieParts {
  int nx = 1, ny = 1, tw = 0, th = 0;
};
MovieParts movieParts(int width, int height, int most);
/** How much memory a movie of that size takes while it renders (MB, roughly: the drawing buffers and the encoder's queue) – to warn by. */
double movieMemoryMb(int width, int height);

/**
 * 1-click film preset: "Baunatal Red-Zone Tour" – a ready-to-play / ready-to-render `fsscene` v1 document
 * driving the whole Baunatal red-zone all-streets tour (route "baunatalRedZone") on autopilot with a chase camera,
 * starting at Theodor-Heuss-Allee 7 (801, 198) at 14:30 in clear weather, 1920x1080 at 30 fps.
 */
std::string baunatalRedZoneMoviePreset(int width = 1920, int height = 1080, double fps = 30);

/**
 * 1-click FPV acrobatic drone film preset: "Baunatal Red-Zone FPV Drone Film" -
 * a ready-to-play / ready-to-render `fsscene` v1 document driving a 6-DOF one-take
 * flight across all seven Baunatal sectors (implementation in fpv_drone_script.cpp).
 */
std::string baunatalFpvDroneMoviePreset(int width = 1920, int height = 1080, double fps = 60);

}  // namespace fs
