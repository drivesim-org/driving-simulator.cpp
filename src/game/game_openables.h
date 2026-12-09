// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The game's side of the things that open (2.6, lane g – game/openables.h; docs/EDITOR.md 5.8.2):
 *
 *  - a tile comes: its garages are drawn (render/garages.h, hung into the tile's picture), its things that open are
 *    found among the tile's models, their walls and doors go into the collisions (a source of their own a tile,
 *    made anew while a door moves: the collider follows the door);
 *  - in the drive a tap or click on a garage or on a thing that opens toggles it (asked before the road signs'
 *    cards), so does the key "." (the input action 'open') on foot before it or in a vehicle that stands before it –
 *    the HUD's tip line says so and is the button on a touch screen –, and the demonstration drive's car has a shut
 *    garage door before it opened; the door is seen moving and heard;
 *  - what was done when is kept: a replay shows every door as it was at its clock's time.
 *
 * Playing together: what one player does to a door is sent to the others as the session's world event "door" (its
 * name – the tile, its place, the bay – and open or shut); one whose tile they have not got yet stands so when it
 * comes.  A player who joins later is told by the session's host what was moved before (the world event "doors",
 * 2.6.x lane editor).
 */
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "platform/json.h"
#include "game/openables.h"
#include "render/garages.h"

namespace fs {

class Game;
struct LoadedTile;
struct HudState;

struct OpenablesState {
  Openables all;
  /** what is drawn for a tile's things that open, in the order `Openable::thing` counts them: a garage's model, or the object of a model that opens */
  struct Shown {
    std::shared_ptr<GarageModel> garage;
    ObjectPtr node;
  };
  std::unordered_map<std::string, std::vector<Shown>> shown;
  /** the tiles whose collisions are to be made anew */
  std::vector<std::string> dirty;
  /** was the game showing a replay at the last picture? */
  bool replaying = false;
};

/** The game's state of it (made when first asked). */
OpenablesState& openables(Game& g);
/** Is a thing one of them (the tile's own collisions leave it to them)? */
bool openableThing(const TileObject& o);
/** A tile came or went. */
void openablesTile(Game& g, LoadedTile& tile, bool loaded);
/** Every picture: the doors move on, the pictures and the collisions follow; a replay's doors are put as they were. */
void openablesFrame(Game& g, double dt);
/** A tap in the drive along a ray: the garage or thing it meets is toggled (true: it was one). */
bool openablesTap(Game& g, double ox, double oy, double oz, double dx, double dy, double dz);
/** The key ".": the door before the person on foot, or before the standing vehicle, is toggled (true: there was one). */
bool openablesKey(Game& g);
/** The HUD's tip: what the key would do here ('' in `hs.tip` already: left alone unless a door is nearer than anything). */
void openablesHud(Game& g, HudState& hs, bool touch);
/**
 * For a scene's script (lane c's `toggle` action) and whoever else wants a door moved: the thing that opens nearest
 * to a place within `reach` metres is opened, shut (`open`) or toggled (none).  False: none there.
 */
bool openablesToggleAt(Game& g, double x, double z, std::optional<bool> open = std::nullopt, double reach = 12);
/** The world event of a door ("door", {"id": …, "open": true|false}) – what one player does is sent to the others of the session. */
inline constexpr const char* DOOR_EVENT = "door";
Json doorEvent(const std::string& id, bool open);
/** Another player's world event: a door is moved as they moved it (other kinds: nothing).  True: it was a door's. */
bool openablesHeard(Game& g, const std::string& kind, const Json& data);
// --- 2.6.x lane editor: a player who joins later is told the doors' state ---
/** The world event of what was moved before ("doors", {"list": [[id, open], …]}) – each event within the server's 8 KB. */
inline constexpr const char* DOORS_EVENT = "doors";
/** The events that tell a newcomer what the doors are now (`Openables::chosen`; at most `most` events, none if nothing was moved). */
std::vector<Json> doorsEvents(const Openables& all, size_t most = 4);
/** A player joined the session: the host sends them the doors' state (true: something was sent). */
bool openablesJoined(Game& g, const std::string& who);
// --- 2.6.x lane editor: end ---

}  // namespace fs
