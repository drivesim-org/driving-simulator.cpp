// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The game's side of rails, stops and lines changed by patches (docs/EDITOR.md 7.3 N3, N4 – 2.4, lane t): the files
 * the map gives (Game::railsRead, linesRead, stopsRead and the timetable read with the lines) are the base of
 * patch/transit.h; what the patches in use make of them is what the trams, their lines, the stops' furniture, the
 * departure boards and the level crossings are built from – in play as in the editor, made anew whenever a step
 * changes them (not while the player drives a tram: then once the tram is left).  The tracks' picture follows
 * (editor/tools/railpicture.h).
 */
#pragma once

#include <memory>
#include <optional>
#include <string>

#include "editor/pick.h"
#include "patch/busedit.h"
#include "patch/transit.h"
#include "world/types.h"

namespace fs {

class Game;
class BusLines;
namespace ed {
class BusLineEditor;
class RailEditor;
class RailPicture;
}  // namespace ed

struct RailEditState {
  patch::TransitEdits edits;
  /** the version of `edits` each part of the game was last built from */
  uint64_t railsAt = 0, linesAt = 0, stopsAt = 0, pictureAt = 0;
  /** … and what from: the operations and the map's files ('' the map's own, nothing edited) */
  std::string railsBuilt, linesBuilt, stopsBuilt;
  /** has the game read that file of the map yet (with nothing in it, perhaps)? */
  bool railsAsked = false, linesAsked = false, stopsAsked = false;
  /** the picture: what is drawn anew, what of the tiles' taken away */
  std::unique_ptr<ed::RailPicture> picture;
  /** the editor's side (made with the editor) */
  std::unique_ptr<ed::RailEditor> editor;
  const void* editorOf = nullptr;
  // --- 2.5.0, lane z: the buses' lines changed by patches (patch/busedit.h, game/game_busedit.cpp) ---
  patch::BusEdits buses;
  /** the map's file has been read (with no lines, perhaps); the version of `buses` the game's lines were built from */
  bool busesRead = false;
  uint64_t busesAt = 0;
  /** what the lines' timetable was last read with ('' none of them had one) */
  std::string busTimesBuilt;
  std::unique_ptr<ed::BusLineEditor> busEditor;
  const void* busEditorOf = nullptr;
  // --- lane z: end ---
  ~RailEditState();
};

/** The game's state of it (made when first asked). */
RailEditState& railEdit(Game& g);
/** The files the game is about to build from: the map's (`base`, kept as the base) as the patches have them. */
std::shared_ptr<const std::vector<RailJson>> railEditRails(Game& g, std::shared_ptr<const std::vector<RailJson>> base);
std::shared_ptr<const LinesJson> railEditLines(Game& g, std::shared_ptr<const LinesJson> base);
std::shared_ptr<const StopsJson> railEditStops(Game& g, std::shared_ptr<const StopsJson> base);
std::shared_ptr<const TimetableJson> railEditTimetable(Game& g, std::shared_ptr<const TimetableJson> base);
/** Every picture: the game follows the patches (what changed is built anew). */
void railEditFrame(Game& g);
/** A tile came: its part of the tracks' picture. */
void railEditTile(Game& g, const std::string& key);
/** The editor's rails, stops and lines (null: no editor yet). */
ed::RailEditor* railEditor(Game& g);
/** (FS_RAIL_TRACE) said on stdout during the pictures after the tracks were read again – where a test stands */
void railTrace(const char* where);

// --- 2.5.0, lane z: the buses' lines ---
/** The map's bus lines (null: none, or for another build) as the patches have them – the game's lines from now on. */
void busEditRead(Game& g, std::shared_ptr<const BusLinesJson> base);
/** Every picture: the lines built anew when a step changed them (and the timetables read again when their headways did). */
void busEditFrame(Game& g);
/** The timetables as read, with the buses of the edited lines' headways. */
std::shared_ptr<const TimetableJson> busEditTimetable(Game& g, std::shared_ptr<const TimetableJson> tt);
/** The editor's bus lines (null: no editor yet). */
ed::BusLineEditor* busEditor(Game& g);
std::optional<ed::Thing> busEditFind(Game& g, const patch::Ref& ref);
// --- lane z: end ---

/** A piece, a stop or a line by its ref, as the editor selects it. */
std::optional<ed::Thing> railEditFind(Game& g, const patch::Ref& ref);

}  // namespace fs
