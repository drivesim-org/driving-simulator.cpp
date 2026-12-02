// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor without its screens (docs/EDITOR.md 4): what is selected, the changes the
 * player makes to it – each one a step of the session, applied at once through the patches'
 * applier – undo and redo, the layers, and "Done": the patch stored on the device and handed
 * to the player as a file.
 *
 * How a change reaches the world: the session's operations are one patch of the map's set
 * (the player's own, the last to apply).  After a step the things it touched are made anew
 * from the map's own records: a tile's lists through TileManager::retile, a road through its
 * chunk's file, the applier and MapLoader::edit.  Undo is the same with one step less.
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/task.h"
#include "editor/pick.h"
#include "editor/schema.h"
#include "editor/session.h"
#include "editor/tools/roadregen.h"
#include "patch/apply.h"
#include "patch/store.h"
#include "render/tiles.h"
#include "world/loader.h"

namespace fs::ed {

struct EditorHost {
  TileManager* tiles = nullptr;
  std::shared_ptr<MapLoader> map;
  std::shared_ptr<patch::PatchSet> patches;
  /** the player's patches on the device (null: nothing is kept) */
  patch::PatchStore* store = nullptr;
  /** the region of map-assets the map is ('' the site's own map), the game's version */
  std::string region;
  std::string game;
  /** the height a thing stands at (a pavement, the roadside, the terrain); null: the terrain's */
  std::function<double(double x, double z, double yRef)> ground;
  /** a layer was shown or hidden ('signs' | 'objects' | 'trees' | 'roads' | 'buildings') */
  std::function<void(const std::string& layer, bool on)> showLayer;
  /** roads were changed (the lanes and whoever follows them know already): for what keeps to a road by itself */
  std::function<void()> netChanged;
};

/** What "Done" made. */
struct Finished {
  std::shared_ptr<patch::PatchDoc> doc;
  std::string fileName;
  Bytes file;
  /** kept on the device / handed to the player as a file */
  bool stored = false;
  bool saved = false;
};

class Editor {
 public:
  explicit Editor(EditorHost host);
  ~Editor();
  Editor(const Editor&) = delete;
  Editor& operator=(const Editor&) = delete;

  Session session;
  std::optional<Thing> selected;
  // --- S2: several things selected at once ---
  /** what is selected beside `selected` (things of its kind; empty: one thing or none) */
  std::vector<Thing> others;
  /** a tap adds what it meets to the selection – or takes it out again (the "+" of the bar) */
  bool adding = false;
  /** everything selected: `selected` first */
  std::vector<Thing> all() const;
  /** how many things are selected */
  size_t selectedCount() const { return selected ? 1 + others.size() : 0; }
  /** Roads: the selection grows by the roads that belong to the one selected – to the next junctions, or (`street`) the whole street of its name.  Returns how many were added. */
  int selectConnected(bool street);
  /** the value all selected things have for a member – null where they differ ("mixed") */
  Json common(const std::string& key) const;
  // --- S2: end ---
  /** something changed (the selection, a value, the steps): the screens draw themselves anew */
  std::function<void()> onChange;
  /** how many changes of roads are still on their way into the world (their chunk's file is being read) */
  int netBusy = 0;

  PickWorld world() const;

  /** A tap along a ray: what it meets is selected (nothing met: nothing selected).  Returns whether something is. */
  bool tap(const Vector3& origin, const Vector3& dir);
  void select(std::optional<Thing> thing);

  // --- changes of what is selected (false: there is nothing to change, or it cannot be changed) ---
  /** a member of its record */
  bool set(const std::string& key, const Json& value);
  /** to another place (a sign, an object, a tree) */
  bool moveTo(double x, double z);
  bool remove();
  /** another one like it, a few metres beside it – selected afterwards */
  bool duplicate();
  /** A new thing of a kind ('sign' | 'object' | 'tree') at a place, with the members given (others: usual ones) – selected afterwards. */
  bool add(const std::string& kind, double x, double z, Json v = Json());

  bool undo();
  bool redo();

  // --- the layers ---
  bool layerShown(const std::string& id) const;
  void showLayer(const std::string& id, bool on);

  /**
   * "Done": the steps in force as a patch – kept on the device, handed to the player as a file, and
   * applied from now on as one of the player's own; a new, empty session begins.  None: nothing was changed.
   */
  std::optional<Finished> finish(const std::string& title = "");

  /** The session kept on the device from the last time (if it is of this map): its steps are in force again. */
  bool restore();

  /**
   * R1: roads came into the world (a piece of the map was read, with the patches applied): those whose picture a
   * patch changed are made anew in the tiles, as when they are changed here.
   */
  void roadsCame(const WorldChange& came);
  /** R1: the roads whose picture was made anew (null: none yet) */
  RoadRegen* roadRegen() const { return roads_.get(); }

  /** Wait until the changes of roads on their way are in the world (tests). */
  Task<void> settled();

 private:
  EditorHost host_;
  std::unordered_map<std::string, bool> hidden_;
  /** the chunks of the road network as their files have them: the last few asked for */
  std::vector<std::pair<std::string, std::shared_ptr<const WorldChunkJson>>> chunks_;
  /** the roads whose change waits for the one before to be done */
  std::vector<patch::Ref> netQueue_;
  bool netRunning_ = false;
  /** R1: a change on its way shows in the roads' picture; the roads made anew */
  bool netShows_ = false;
  std::unique_ptr<RoadRegen> roads_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  /** S2: a member of every thing selected / of the roads selected (the road tool says which members that sets) */
  bool setAll(const std::string& key, const Json& value);
  bool setRoads(const std::string& key, const Json& value);
  /** A step is made: kept, put in force, and what it touched made anew. */
  void commit(Step step);
  /** The session's operations in force are the map's last patch. */
  void sync();
  /** Make anew what these operations touch. */
  void regen(const std::vector<patch::Op>& ops);
  Task<void> regenNet();
  Task<std::shared_ptr<const WorldChunkJson>> chunk(std::string key);
  double groundAt(double x, double z, double yRef) const;
  void changed();
  /** the thing selected, found again after the world was made anew */
  void reselect(const patch::Ref& ref);
  /** S2: the others selected, found again */
  void reselectOthers();
  void watchTiles();
};

}  // namespace fs::ed
