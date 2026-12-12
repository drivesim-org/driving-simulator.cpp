// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/levelcrossings.ts @ v1.7.7
/**
 * @file levelcrossings.h
 * Distance-streamed 3D renderer and audio bell coordinator for railway and
 * tramway level crossings (`LevelCrossingRenderer`).
 *
 * Architectural role and caller integration:
 *  - Owned by `Game::crossingView` (`src/game/game.h`, initialized in `game.cpp`
 *    with `audio.get()` for the spatialized `CrossingBell`) and mounted once
 *    into `app.scene`.
 *  - Driven every frame from `Game` (`src/game/game_frame.cpp`) via
 *    `update(*levelCrossings, signs.get(), cam.x, cam.z, time)` using live
 *    phase/barrier state computed by `LevelCrossings` (`src/sim/levelcrossing.h`).
 *  - Cooperates with `SignRenderer` (`render/signs.h`): `Game` registers
 *    `signs->editPost = levelCrossings->editPost(...)` so static map-baked signs
 *    are suppressed where this renderer builds dynamic crossing masts, St Andrew's
 *    crosses (Zeichen 201), and distance beacons (Zeichen 156, 159, 162).
 *
 * Equipment variants & animation:
 *  - Streams installations within `REACH = 700 m` of the camera, skipping purely
 *    passive crossings that have no beacons (already represented by map signs).
 *  - Supports German modern `yellowRed` two-aspect signal heads (3 s yellow ->
 *    steady red) and legacy `blink` (`Blinklicht`, red flashing lamp on round
 *    white backing plate at 1 Hz / 55% duty cycle), plus `half` or `full`
 *    red-and-white striped barrier booms with three flashing red boom lamps
 *    and motorized yellow drive cabinets.
 *  - Tracks the closest actively ringing installation (`ringing(c)`) each frame
 *    and forwards its distance to `CrossingBell::update()`.
 */
#pragma once

#include <map>
#include <memory>
#include <vector>

#include "engine/engine.h"

namespace fs {

class AudioOut;
class CrossingBell;
class LevelCrossings;
struct LevelCrossing;
class SignRenderer;

/**
 * Manages live 3D crossing hardware (masts, light heads, barrier drives/booms,
 * boom lamps, and delegated `SignRenderer` crosses/beacons) plus the shared
 * crossing-bell audio emitter for all installations near the camera.
 */
class LevelCrossingRenderer {
 public:
  /** Scene root group added once to `app.scene`; holds one child `Group` per active site. */
  const std::shared_ptr<Group> group = make<Group>();

  /** Construct shared materials/geometries and optional `CrossingBell` (`audio == nullptr` runs silent). */
  explicit LevelCrossingRenderer(AudioOut* audio = nullptr);
  ~LevelCrossingRenderer();

  /**
   * Synchronize active crossing sites within `REACH` (700 m) of `(camX, camZ)`:
   * builds newly entered (or refreshed) crossings, drops out-of-range sites and
   * releases their `SignRenderer` groups, animates lamp states and boom pitch
   * angles from `LevelCrossing::phase` / `lower`, and updates `bell` with the
   * shortest distance to any currently ringing crossing.
   */
  void update(LevelCrossings& lx, SignRenderer* signs, double camX, double camZ, double time);

 private:
  /** Animated lamp and barrier handles for one traffic approach (`dir = +1` or `-1`). */
  struct Side {
    /** Yellow aspect disc on `yellowRed` installations (null for `blink` or no-light crossings). */
    std::shared_ptr<Mesh> yellow;
    /** Red aspect disc(s) swapped between dark `offRed` (`Lambert`) and self-lit `onRed` (`Basic`). */
    std::vector<std::shared_ptr<Mesh>> red;
    /** Pivot child rotated around local Z (`(1 - c.lower) * 1.48` rad) to raise/lower the boom. */
    ObjectPtr arm;
    /** Three small spherical red marker lamps mounted along the top edge of the barrier boom. */
    std::vector<std::shared_ptr<Mesh>> boomLamps;
  };
  /** Live scene subtree and ownership record for one streamed `LevelCrossing` installation. */
  struct Site {
    /** Non-owning pointer used to detect `LevelCrossings::refresh()` object replacement. */
    const LevelCrossing* c = nullptr;
    std::shared_ptr<Group> group;
    std::vector<Side> sides;
    /** SignRenderer that built `signs` (released via `signsBy->release(*signs)` on `drop()`). */
    SignRenderer* signsBy = nullptr;
    std::shared_ptr<Group> signs;
  };
  /** Active sites keyed by `LevelCrossing::id`. */
  std::map<int, Site> sites;
  std::unique_ptr<CrossingBell> bell;
  /** Shared hardware materials: `off*` are shaded Lambert dark bulbs; `on*` are unlit Basic self-glowing lamps. */
  MaterialPtr mastMat, housingMat, plateMat, driveMat, boomMat;
  MaterialPtr offRed, offYellow, onRed, onYellow;
  /** Shared reusable primitive geometries: 21 cm main lamp disc, 10 cm boom lamp sphere, unit-height mast cylinder. */
  GeometryPtr lampGeo, smallLampGeo, mastGeo;

  /** Detach a site's scene group, clear side handles, and return its sign meshes to `SignRenderer`. */
  void drop(Site& site);
  /**
   * Apply current signal-head lamp states, boom lamp flashing, and barrier arm
   * rotation from `site.c->phase` and `site.c->lower` at simulation time `time` (s).
   */
  void pose(Site& site, double time);
  /** Construct the local-origin `Site` group, all active approach `Side`s, and delegated road signs. */
  Site build(LevelCrossings& lx, const LevelCrossing& c, SignRenderer* signs);
  /**
   * Build the mast, aspect light head (`yellowRed` or `blink`), and optional
   * barrier drive + striped boom on the right-hand shoulder of traffic moving
   * in direction `dir` (`+1` forward, `-1` backward along `c.edge`).
   */
  Side side(LevelCrossings& lx, const LevelCrossing& c, int dir, Group& group, double y0);
};

}  // namespace fs
