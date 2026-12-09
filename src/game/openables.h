// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The things of the world that open (2.6, lane g – docs/EDITOR.md 5.8.2): the doors of garages (patch/garage.h: one
 * per bay) and every thing whose record says how it opens (TileObject::op – a gate, a barrier, an imported door
 * fixed to a wall).  Free of the game: what there is, which one a ray or a place means, how far open each is now and
 * where it is going, what each stops in the collisions while it moves, what was done when (for a replay), and what
 * is kept for the session (a door stays as it was left when its tile comes again).
 *
 * The game's side – the pictures, the collider, the taps, the key, the sound – is game/game_openables.cpp.
 *
 * (New in 2.6: there is no file of the original.)
 */
#pragma once

#include <array>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "patch/garage.h"
#include "patch/object3d.h"
#include "world/tilefmt.h"

namespace fs {

/** One thing that opens. */
struct Openable {
  /** its name for the session: the tile, the thing's place to a centimetre, the bay */
  std::string id;
  std::string tile;
  /** the thing as its tile lists it, and its place in the tile's list of things that open (for whoever draws it) */
  TileObject o;
  int thing = 0;
  /** a garage's door: which bay; a thing that opens by its `op`: -1 */
  int bay = -1;
  patch::GarageSpec spec;
  /** how far open it is now (0 shut … 1 open), and where it is going */
  double v = 0;
  bool open = false;
  /** how long the whole way takes (s) */
  double t = 1.5;
  /** the middle of the door at its foot, in the world: where one stands before it */
  patch::Vec3 at{0, 0, 0};

  bool garage() const { return bay >= 0; }
  bool moving() const { return v != (open ? 1.0 : 0.0); }
  /** open when the game starts */
  bool usual() const { return o.op && o.op->open; }
};

class Openables {
 public:
  std::vector<Openable> list;

  /** Does a thing open (a garage, or a thing drawn with a model whose record says how)? */
  static bool opens(const TileObject& o);
  /** A tile's things came (again): those that open are listed, each as it was left this session (else as its record says). */
  void tile(const std::string& key, const std::vector<TileObject>& objects);
  void remove(const std::string& key);

  /** The one of that name (-1: none). */
  int find(const std::string& id) const;
  /** The one a ray (origin, unit direction) meets first within `max` metres: a door, or any part of a garage – its nearest door (-1: none). */
  int pick(const patch::Vec3& origin, const patch::Vec3& dir, double max = 80) const;
  /** The one nearest to a place, within `reach` metres on the ground and a storey in height (-1: none). */
  int near(double x, double y, double z, double reach) const;

  /** Open ↔ shut: it begins to move (noted with the time, for a replay).  False: no such thing. */
  bool toggle(int i, double time);
  bool set(int i, bool open, double time);
  /**
   * Another player opened or shut one (playing together: the session's world event "door"): moved as if done here;
   * one whose tile is not here yet is noted and stands so when its tile comes.  False: not here (noted).
   */
  bool told(const std::string& id, bool open, double time);
  // --- 2.6.x lane editor: a player who joins later is told the doors' state ---
  /**
   * What was done to the doors this session that a newcomer would not see (here or told by others, the tiles here
   * or not): each by its id, open or shut – only those that differ from what their record says.
   */
  std::vector<std::pair<std::string, bool>> chosen() const;
  // --- 2.6.x lane editor: end ---
  /** One step: those that move go on.  Returns the ones that moved, and in `arrived` those that came to rest. */
  std::vector<int> step(double dt, std::vector<int>* arrived = nullptr);

  /** The box a ray is tested against: a door where it stands when shut; a thing where it is now. */
  patch::ObjectBox box(const Openable& d) const;
  /**
   * What a tile's things that open stop now (sim/collision.h tallWalls: x1, z1, x2, z2, y0, y1): the garages' walls,
   * their doors as far as they are shut, the things' boxes where they are now.
   */
  void walls(const std::string& key, std::vector<double>& tallWalls) const;

  // --- a replay: what was done when ---
  struct Event {
    double t = 0;
    std::string id;
    bool open = false;
  };
  std::vector<Event> log;
  /** Every door goes to where it was at a time of the drive (the log up to then; `t` infinite: as it was left). */
  void showAt(double t);

 private:
  /** what was last chosen for a thing this session, and the usual state it was chosen against (another one: forgotten) */
  struct Kept {
    bool open = false;
    bool usual = false;
  };
  std::unordered_map<std::string, Kept> kept_;
  /** what other players did to things whose tiles are not here */
  std::unordered_map<std::string, bool> told_;
};

}  // namespace fs
