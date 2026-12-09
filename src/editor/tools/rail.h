// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Rails, stops and lines in the editor (docs/EDITOR.md 5.8 "Rails, stops, lines", 7.3 N3 and N4 – 2.4, lane t): the
 * steps the screen (ui/editor/transit.h) makes, as operations of patch/transit.h.
 *
 * N3 – the tracks:
 *  - **a new track** along places tapped: drawn smooth (a point every 5 m through them), an end near a track joins it –
 *    at its end, or in its middle, where the track is cut (a switch: three pieces meet) and the new one leaves along
 *    it; its rail tops on the ground or sunk into the road it runs in (tools/mapgen/rails.ts `railY`); a **level
 *    crossing** on every road it crosses on the level (CrossingJson of kind XING_TRAM / XING_RAIL, 6 m – as
 *    control.ts makes them), with the St Andrew's crosses (201-50) and, for a railway on a bigger road, the warning
 *    sign 151 140 m before (signs.ts `crossingSigns`) – all in one step;
 *  - **single ↔ double**: a second track 3.6 m beside a piece (to its left), its ends drawn in to the piece's ends
 *    over 30 m (a switch at each); the lines that run the piece against the way it keeps now run the second; "single
 *    track" takes the second away again (the lines go back);
 *  - **heights**: "lay it on what is under it" – the rails on the deck of the road bridge they cross, on the road they
 *    run in, on the ground (rails.ts's rule, but on a deck of any height: the deck nearest the rail before) – and
 *    **a bridge** of its own over a stretch (a straight deck between the heights at its ends, drawn with its slab,
 *    parapets and piers: editor/tools/railpicture.h): what the map's build left lying on the ground of a valley;
 *  - what runs on it (tram, light rail, train), the overhead wire, delete (its level crossings go with it).
 * N4 – stops and lines:
 *  - **a new stop** at a place beside a track or a road: its name, who calls (tram / bus), how it looks (shelter,
 *    bench, bin, departure board, tactile paving, light – STOP_FLAG_*); its name and look changed; deleted;
 *  - **a new line** over stops tapped in order (ref, colour, kind), routed over the tracks, with a **headway
 *    timetable** (every n minutes from … to … each day type) – and the line back the other way, if asked;
 *  - **a line's stops**: one taken out (with or without the stop itself), one put in, the line re-routed over them;
 *    its timetable, ref, colour; the line deleted.
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "patch/transit.h"

namespace fs::ed {

/** 2.5.0 (lane z): how far along a track the points beside one moved follow it (m) */
inline constexpr double PULL_REACH = 40;

/** What a stop has (STOP_FLAG_*), in the order the screen offers them. */
const std::vector<std::pair<int, std::string>>& stopLooks();

/** The editor's rails, stops and lines.  Made by the game, which keeps `edits` following the patches in use. */
class RailEditor {
 public:
  RailEditor(Editor& editor, patch::TransitEdits& edits);

  /** the files as the patches in use (the work in progress among them) have them now */
  const patch::TransitResult& now();

  // --- what is where ---
  /** The piece of track nearest a place within `reach` m (-1: none) – and the metres along it there. */
  int railNear(double x, double z, double reach, double* s = nullptr);
  /** The stop place with a pole (or its middle) nearest a place within `reach` m (-1: none). */
  int stopNear(double x, double z, double reach);
  /** … as the things the editor selects (kind 'rail' | 'stop' | 'line'); none: not there. */
  std::optional<Thing> railThing(int piece, double x, double y, double z);
  std::optional<Thing> stopThing(int place);
  std::optional<Thing> lineThing(int line);
  /** The thing a ref names, as it is now (for the editor's selection after a step). */
  std::optional<Thing> find(const patch::Ref& ref);
  /** The lines that run a piece / call at a stop place (their numbers). */
  std::vector<int> linesOn(int piece);
  std::vector<int> linesAt(int place);
  /** The piece alongside a piece – its second track (-1: it is single). */
  int twinOf(int piece);
  /** The top of a rail at a place: on the ground, or sunk into the road there (rails.ts railY). */
  double railTop(double x, double z);

  // --- N3: the tracks ---
  /**
   * A new track through the places tapped (x, z, …): RAIL kind, with an overhead wire or not.  `why` when not:
   * 'short' (fewer than two places, under 10 m).  The new piece is selected.
   */
  bool addTrack(const std::vector<double>& taps, int kind, bool wire, std::string* why = nullptr);
  /** The line of a new track as `addTrack` would lay it (x, y, z, …) – for the drawing while it is tapped. */
  std::vector<double> trackLine(const std::vector<double>& taps);
  bool deleteTrack(int piece);
  /**
   * 2.5.0 (lane z): point `k` of a piece's line moved to (x, z) – the points within `PULL_REACH` m along it follow,
   * the less the further (its ends stay where they are joined).  One step.  False: no such point, an end, nothing moves.
   */
  bool movePoint(int piece, int k, double x, double z);
  /** The point of a piece's line nearest a place within `reach` m – not its ends (-1: none). */
  int pointNear(int piece, double x, double z, double reach);
  /** 'k' (RAIL kind) | 'e' (the wire: 0 / 1) */
  bool setTrack(int piece, const std::string& key, int value);
  /** single → double: a second track beside it; false (`why`): 'twin' it has one, 'short' under 80 m. */
  bool secondTrack(int piece, std::string* why = nullptr);
  /** double → single: the second track beside it goes. */
  bool singleTrack(int piece);
  /** The rails laid on what is under them (a road's deck, the road, the ground); false: they lie so already. */
  bool layHeights(int piece);
  /** A bridge of its own from `s0` to `s1` metres along the piece (none: `s1` <= `s0` – the bridges of the piece go). */
  bool bridge(int piece, double s0, double s1);
  /** The bridge stretches of a piece now. */
  std::vector<patch::RailDeck> decks(int piece);

  // --- N4: stops and lines ---
  /** A new stop at a place: its name, who calls (STOP_FLAG_TRAM / BUS / RAIL), what it has (the look bits).  The stop is selected. */
  bool addStop(double x, double z, const std::string& name, int kind, int look, std::string* why = nullptr);
  bool renameStop(int place, const std::string& name);
  /** what the stop has: one look bit on or off */
  bool setLook(int place, int bit, bool on);
  bool deleteStop(int place);
  /** Where a tram stops for a stop place: on the track nearest its poles (within 25 m). */
  std::optional<patch::LineCall> callFor(int place);
  /**
   * A new line over the stop places tapped (two at least), routed over the tracks – and `back` the same the other
   * way; a headway timetable.  False (`why`): 'stops' fewer than two, 'way' no way over the tracks between them.
   * The line is selected.
   */
  bool addLine(const std::vector<int>& places, const std::string& ref, const std::string& colour, const patch::Headway& every, bool back, std::string* why = nullptr);
  /** The line's call `k` taken out – and the stop itself (`withStop`).  False: fewer than two would be left. */
  bool removeCall(int line, int k, bool withStop);
  /** A stop place put into the line where it fits best (the least way round). */
  bool addCall(int line, int place);
  /** The line calls at these, in order (re-routed). */
  bool setCalls(int line, const std::vector<patch::LineCall>& calls);
  // (2.6 lane n: `day` – 0 Monday to Friday, 1 Saturday, 2 Sundays and holidays: that day type's timetable alone, the
  //  others as they are; −1: all three alike.  A line that had the map's times gets all three in any case.)
  bool setHeadway(int line, const patch::Headway& every, int day = -1);
  /** 'ref' | 'colour' | 'name' */
  bool setLine(int line, const std::string& key, const std::string& value);
  bool deleteLine(int line);
  /** a ref for a new line nobody has yet ("E1", "E2" …) */
  std::string freeRef();

  /** what the last step said when it could not be made */
  std::string why;
  /** 2.5.0 (lane z): the ground's cover at a place (COVER_*; -1 not known) – none given: the tiles' (TileManager::coverAt) */
  std::function<int(double x, double z)> coverAt;

 private:
  Editor& ed_;
  patch::TransitEdits& te_;
  /** a step of these operations, selecting what `select` names afterwards */
  bool step(const std::string& label, const std::string& what, std::vector<patch::Op> ops, const patch::Ref& select);
  /** 2.5.0 (lane z): the ballast of a track of the map's in the ground's cover, painted over with the cover beside it (none: no ballast there) */
  std::optional<patch::Op> ballastCover(const std::vector<double>& p);
  /** the level crossings (and their signs) where a line of track crosses roads on the level; `remove`: the crossings of it taken away */
  void crossings(const std::vector<double>& line, int kind, bool remove, std::vector<patch::Op>& ops);
};

}  // namespace fs::ed
