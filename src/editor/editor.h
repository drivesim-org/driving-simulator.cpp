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

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/task.h"
#include "editor/pick.h"
#include "editor/schema.h"
#include "editor/session.h"
#include "editor/tools/roadregen.h"
#include "patch/apply.h"
#include "patch/arearules.h"
#include "patch/content.h"
#include "patch/store.h"
#include "render/tiles.h"
#include "world/loader.h"

namespace fs::ed {

/** (lane C, S6) A source changes are traced from – the aerial picture shown while they are made (docs/EDITOR.md 4.12). */
struct TraceSource {
  /** short and unique in a patch ("he", "own", "file") */
  std::string id;
  std::string name;
  std::string licence;
  /** may map data be derived from it: -1 not said, 0 no, 1 yes */
  int derive = -1;
};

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
  /** (lane C, S4) a signal controller's record was replaced in the world: the running lights read it again */
  std::function<void(int controller)> signalChanged;
  /** (lane C, S5) the name put into the patches made here ('' or null: none) */
  std::function<std::string()> author;
  /** a layer was shown or hidden ('signs' | 'objects' | 'trees' | 'cars' | 'roads' | 'buildings') */
  std::function<void(const std::string& layer, bool on)> showLayer;
  /** roads were changed (the lanes and whoever follows them know already): for what keeps to a road by itself */
  std::function<void()> netChanged;
  /** (lane H, N7) where the viewer is (x, z): what is near is made anew first; null: the middle of the loaded tiles */
  std::function<std::array<double, 2>()> viewer;
  // --- 2.4, lane t: things the editor does not keep itself (rails, stops, lines – editor/tools/rail.h), found again by their ref ---
  std::function<std::optional<Thing>(const patch::Ref& ref)> findMore;
  // --- lane t: end ---
  /** (2.4, lane x – N2) the collision walls of the roads made anew in a tile (bridges' parapets, cuttings', tubes' walls: x1, z1, x2, z2, y each); null: none there any more */
  std::function<void(const std::string& key, const std::vector<double>* walls)> roadWalls;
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
  /**
   * (lane C, S6) What the changes made now are traced from (null or empty: nothing – no picture is shown): the
   * first is the one whose picture lies where the view looks; every operation of a step made meanwhile names it
   * (`src`), and the patch lists them (`sources`).
   */
  std::function<std::vector<TraceSource>()> tracing;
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
  /** A new thing of a kind ('sign' | 'object' | 'tree' | 'parked') at a place, with the members given (others: usual ones) – selected afterwards. */
  bool add(const std::string& kind, double x, double z, Json v = Json());

  // --- lane B (signs, things): a step of several operations, made by a tool (editor/tools) ---
  /**
   * A step as a tool made it – any operations the applier knows, on any things – put in force like the
   * changes above.  Afterwards `select` is selected (an empty ref: what was selected, found again).
   * False: the step is empty, or it changes a road on a map that has no chunks to change it through.
   */
  bool apply(Step step, const patch::Ref& select = patch::Ref());
  /** the height a thing stands at there (the roadside, a pavement, the terrain; NaN: not known) */
  double standAt(double x, double z, double yRef = JS_NAN) const { return groundAt(x, z, yRef); }
  // (several things selected: `others`, `adding`, `all()` – above, with S2)
  /**
   * Operations taken out of a patch of the player's again, as if they had never been made (the "Hidden" list's
   * "bring back": the `hide` goes) – out of the work in progress (`patchId` '' or its id), or out of a finished
   * patch kept on the device.  Not a step: there is nothing to undo.  What they touched is made anew.  How many went.
   */
  int dropOps(const std::string& patchId, const std::function<bool(const patch::Op&)>& which);
  /** The baked things patches take away (buildings, road paint – editor/tools/baked.h): the loaded tiles' pictures follow. */
  void maskBakedTiles();
  // --- end lane B ---

  // --- 2.6 lane p: placing in 3D (docs/EDITOR.md 5.8.1; editor/tools/{attach,assist,group}.h, asset_place.cpp) ---
  /**
   * Assisted placing (editor/tools/assist.h sets it; null: a thing stands where it is put): asked by `add`, `moveTo`
   * and `duplicate` with the record the thing will have (its place in it: x, z, and dy if any) and, for a thing that
   * is there already, its ref (so that it is not in its own way).  It may change x, z and dy of the record – the
   * nearest place that keeps the clearances.  False: no place near – the thing is not put (the step is not made).
   */
  std::function<bool(const std::string& kind, Json& record, const patch::Ref& self)> placeAssist;
  /**
   * What follows the things a step changes (editor/tools/attach.h sets it: the things fixed to a building that is
   * moved, turned or resized go with it; null: nothing): called by `commit` after the step is in force, with the
   * step's operations – it returns the operations to add to that very step (empty: none), put in force at once.
   */
  std::function<std::vector<patch::Op>(const std::vector<patch::Op>& ops)> followers;
  /**
   * State a tool keeps with the editor, by the tool's name ("assist", "position.clip", "group", lanes g / t / b:
   * "<lane>.<name>") – so that a new tool needs no member here (this header is included nearly everywhere).
   */
  std::unordered_map<std::string, Json> toolState;
  /**
   * A place in 3D for the selected thing: the members of `v` – x, z, yaw (a sign, an object, a parked car; a tree x, z)
   * and, an object's only, dy, pitch, roll, s, sx, sy, sz, on, g (null: the member goes) – set in one step; `y` (the
   * ground there) follows a move, and a move into another tile is written as del + add.  `assist` false: where it
   * says, whatever stands there.  False: nothing changes.  (Several things together: editor/tools/group.h.)
   */
  bool place(const Json& v, const std::string& label = "ed.p26.step.place", bool assist = false);
  /** A new thing as `add`, at a height above the ground and with any of the members above. */
  bool addAt(const std::string& kind, double x, double z, Json v, bool assist);
  // --- 2.6 lane p: end ---

  bool undo();
  bool redo();

  // --- the layers ---
  bool layerShown(const std::string& id) const;
  void showLayer(const std::string& id, bool on);

  /**
   * "Done": the steps in force as a patch – kept on the device, handed to the player as a file, and
   * applied from now on as one of the player's own; a new, empty session begins.  None: nothing was changed.
   */
  std::optional<Finished> finish(const std::string& title = "", bool download = true);

  // --- lane C (S5): the player's patches on the device (editor/patches.cpp) ---
  /** A stored patch of this map becomes the work in progress again.  False: there is work in progress, or no such patch. */
  bool openPatch(const std::string& id);
  /** Is that patch the one being worked on now? */
  bool editing(const std::string& id) const { return session.id == id && !session.empty(); }
  /** The list's switch: the patch applies, or does not – at once. */
  bool setPatchOn(const std::string& id, bool on);
  /** Gone from the device (not the one being worked on). */
  bool deletePatch(const std::string& id);
  bool renamePatch(const std::string& id, const std::string& title);
  /** A patch from a file: kept and, if it is of this map, applied.  Its id ('' and `why`: it was not taken). */
  std::string importPatch(const Bytes& file, std::string* why = nullptr);
  /**
   * Several stored patches of this map become one (patch/refresh.h mergePatches): kept in their place – in the
   * order they were made –, switched on if any of them was, and the world as before where they did not contradict
   * each other.  The id of the new one ('' and `why`: fewer than two, one is not of this map or is being worked
   * on, or the result could not be kept – then nothing is changed).
   */
  std::string mergePatches(const std::vector<std::string>& ids, const std::string& title = "", std::string* why = nullptr);
  /** A stored patch handed to the player as a file again – or, `share`, to another app (plat::shareFile, 2.5); its name ('' it could not be done). */
  std::string exportPatch(const std::string& id, bool share = false);
  const EditorHost& host() const { return host_; }

  // --- 2.6 lane x: one change of the list "Changes" taken back by itself (docs/EDITOR.md 5.4; editor/revert.cpp) ---
  /**
   * The changes in force after `step` that build on it – about the same thing, a thing it made, or (a change of the
   * roads' network) any later change of roads: they cannot stay without it and go with it.  In their order.
   */
  std::vector<size_t> stepFollowers(size_t step) const;
  /**
   * That change taken back, with those that build on it: the world as without them, the other changes untouched.
   * They become the next ones "Redo" does again (in their order).  False: no such change in force.
   */
  bool revertStep(size_t step);
  /**
   * (notes of 2.6: a kind, the thing it is about, "to myself only" – editor/tools/note_edit.cpp) A note put down as
   * given (`patch` and `id` are made here), and a note replaced by another state
   * of itself – its place and what it is about stay.  False: no words, no such note, or nothing changed.
   */
  bool addNote(const patch::Note& note);
  bool putNote(const std::string& p, const patch::Note& now);
  /** the kinds a note can be of, the plain one ('') first */
  static const std::vector<std::string>& noteCats();
  // --- 2.6 lane x: end ---

  // --- lane C (S4): traffic lights (editor/tools/signal_edit.cpp) ---
  /** The controller of that number becomes the selection (kind 'signal'); false: it is not loaded. */
  bool selectSignal(int controller);
  /** … the one of the junction with lights nearest to a place. */
  bool selectSignalNear(double x, double z, double within = 30);
  /** Several members of the selected thing's record in one step (one operation); a null value takes a member away. */
  bool setMembers(const Json& values, const std::string& label = "");
  /** The selected controller as the map's own file has it – one step, like any other change. */
  Task<bool> restoreSignal();
  // --- 2.4 (N5): separate arrow signals per turn (editor/tools/signal_edit.cpp) ---
  /**
   * The selected controller: approach `arm` of junction `node` gets an arrow signal of its own for `turn` (0
   * straight on, 1 left, 2 right; a U-turn goes with the left) – a group of the controller with a phase of its own
   * before the approach's green (`withTurnGroup`, `green` seconds) – or loses it (`on` false: the group goes from
   * the programme if nobody else has it).  One step: a `set` of the controller's phases and groups, and one of the
   * junction's arms (`tg`).  False: nothing to change, or not possible here.
   */
  bool setTurnSignal(int node, int arm, int turn, bool on, double green = 8);

  // --- lane C (S7): areas with rules (editor/tools/area_edit.cpp) ---
  /** The areas there are: those of every patch in use and of the work in progress. */
  std::vector<patch::AreaRule> areas() const;
  /** A new area – its outline (x, z, …: three corners or more) and its rules – selected afterwards. */
  bool addArea(const std::vector<double>& outline, const Json& rule);
  /** The area a ref names becomes the selection. */
  bool selectArea(const std::string& p);
  /** A rule of the selected area gets another value (null: the area has that rule no more); one step. */
  bool setAreaRule(const std::string& name, const Json& value);
  /** The selected area is gone. */
  bool removeArea();
  /** The signs of the selected area's zone put up where roads cross its edge (one step); how many. */
  int placeZoneSigns();

  /** The selected area gets another outline (x, z, …) – its rules stay; written anew: one step. */
  bool setAreaOutline(const std::vector<double>& outline);
  /** The area a place lies in – the smallest of them ('' none). */
  std::string areaAt(double x, double z) const;

  // --- lane C (S7, second part): game content – prices, set routes, road-works sites (editor/tools/content_edit.cpp) ---
  /** What the patches in use and the work in progress say of them. */
  const patch::Content& content() const;
  /** A station's price of a fuel (euros; none: as the game has it again) – one step.  False: it is that already, or no price. */
  bool setFuelPrice(const std::string& osm, double x, double z, const std::string& fuel, std::optional<double> price);
  /**
   * A set route made (`route.p` empty; an empty `route.id` gets one) or changed (`route.p` names the one it is
   * written in place of) – one step.  False: fewer than two places (unless it only switches one of the game's off).
   */
  bool putRoute(patch::RouteRule route);
  bool removeRoute(const std::string& p);
  /** A road-works site at a place beside a road's middle, `len` metres long; changed (another length, moved to the other side: another place); taken away. */
  bool addWorks(double x, double z, double len);
  bool setWorks(const std::string& p, double x, double z, double len);
  bool removeWorks(const std::string& p);

  // --- 2.5, G1: lessons and test places (editor/tools/lesson.cpp; docs/EDITOR.md 5.8 "Lessons") ---
  /**
   * A lesson made (`l.p` empty; an empty `l.id` gets one) or changed (`l.p` names the one it is written in place
   * of) – one step.  One of the game's own changed or switched off: `l.replaces` its id.  False: nothing to do in it.
   */
  bool putLesson(patch::LessonRule l);
  bool removeLesson(const std::string& p);
  /** A test place made or changed (the same way) – one step.  False: its goal box is not on it. */
  bool putTestPlace(patch::TestPlaceRule t);
  bool removeTestPlace(const std::string& p);
  /** an id for something new of the game's content: `prefix` and ten letters and digits */
  static std::string newContentId(const std::string& prefix);
  // --- 2.5, G1: end ---

  // --- lane C (S6): notes at a place (editor/tools/note_edit.cpp) ---
  /** The notes there are: those of every patch in use and of the work in progress. */
  std::vector<patch::Note> notes() const;
  /** A new note at a place.  False: it has no text. */
  bool addNote(double x, double z, const std::string& text);
  /** A note ("<patch id>:<its id>") gets another text or is dealt with / open again (written anew: one step). */
  bool setNote(const std::string& p, const std::string& text, bool done);
  bool removeNote(const std::string& p);
  // --- end lane C ---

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

  // --- lane A (R2): the network's structure (editor/tools/roadnet_edit.cpp) ---
  /** The roads selected are taken away (one step).  False: no road is selected. */
  bool deleteRoads();
  /** The road selected gets another centre line (x, y, z, …; its ends stay at its junctions) – one step. */
  bool reshapeRoad(std::vector<double> line);
  /** The road selected is cut in two at the place on it nearest to (x, z): a new junction there (one step). */
  bool splitRoad(double x, double z);
  /** The two roads of a junction with two arms become one (one step; the road selected afterwards). */
  bool joinAt(int node);
  /** Junction `from` is made one with junction `into`: its roads end there (one step). */
  bool weldNodes(int from, int into);
  /** The junction (other than `but`) within `within` metres of a junction that it could be made one with – -1: none. */
  int weldCandidate(int node, double within = 25) const;
  /**
   * "Make one road of both directions" (the separation removed): the other carriageway of a dual road beside the
   * road `edge` – a one-way road the other way, alongside, within 40 m – or -1: none.
   */
  int carriagewayPartner(int edge) const;
  /**
   * The road selected (a one-way carriageway) and its partner become one road with the lanes of both: in the middle
   * between them, as wide as both, the outer sides of each; the junctions at its ends in the middle, the other
   * carriageway's junctions made one with them (the side roads move over); the median gone.  One step.  False: no
   * partner, or they do not end at the same cross roads (`why` says so: 'ends').
   */
  bool mergeCarriageways(std::string* why = nullptr);
  /**
   * A new road along the places drawn (x, z, …) of a kind ('street' | 'main' | 'oneway' | 'living' | 'service' |
   * 'track' | 'footway' | 'path' – roadKinds()): an end on a junction or on a road joins it there (the road is cut and
   * gets a junction), and so does every road it crosses on its way.  One step.  False: fewer than two places, or
   * shorter than 3 m (`why`: 'short').
   */
  bool addRoad(const std::vector<double>& xz, const std::string& kind, std::string* why = nullptr);
  /** The kinds a new road can be of, in the order they are offered. */
  static const std::vector<std::string>& roadKinds();
  /** A road / junction as a patch names it (a road a patch made: by the patch's name for it). */
  patch::Ref roadRef(const Edge& e) const;
  patch::Ref junctionRef(const Node& n) const;
  /**
   * (R2, the section strip) Every road selected gets what `change` says of it (the members of its record to set –
   * editor/tools/section.h `sectionChange`; empty: nothing), the junctions at their ends follow a change of width as
   * for the inspector's rows: one step.  False: nothing changes.
   */
  bool changeRoads(const std::function<Json(const Thing& road)>& change);
  // --- lane A (R2): end ---

  // --- lane H (N7): world rules (editor/tools/rules_edit.cpp, patch/worldrules.h) ---
  /** The world rules in force: those of every patch in use and of the work in progress. */
  const patch::WorldRules& worldRules() const;
  /**
   * A new rule (one step): its key (patch::ruleDefs), its value, where it holds.  What it reaches in the loaded world
   * is made anew.  False: no such rule, a value it cannot have, an area that is not there.
   */
  bool addRule(const std::string& key, double value, const patch::RuleScope& in);
  /** A rule in force ("<patch id>:<its id>") gets another value – written anew, one step.  False: no such rule, the same value. */
  bool setRule(const std::string& p, double value);
  /** … is taken away (one step). */
  bool removeRule(const std::string& p);
  /** What a rule as it would be changes in the loaded world: one place per road whose value it changes. */
  std::vector<patch::RulePlace> rulePreview(const std::string& key, double value, const patch::RuleScope& in) const;
  /** The verges of a road as the rules have them (beside no pavement, behind a pavement – RoadRegen::verges). */
  std::array<double, 2> ruleVerges(const Edge& e) const;
  /**
   * The roads a rule reaches are made anew a piece of the map at a time, those nearest the viewer first, a picture
   * in between (rules_edit.cpp regenRules): how many of how many are done.  {0, 0}: nothing waits.
   */
  std::pair<size_t, size_t> ruleProgress() const { return {ruleDone_, ruleDone_ + ruleQueue_.size()}; }
  /** Roads whose picture waits for their tile to come (they lie where no tile is loaded) – made anew when it comes. */
  size_t picturesLater() const { return pictureLater_.size(); }
  // --- lane H: end ---

  // --- lane C (R3): junctions and what lies along a road (editor/tools/junction_edit.cpp, editor/tools/junction.h) ---
  /** A junction becomes the selection (kind 'node'); false: it is not loaded, or it is only the end of a loaded road. */
  bool selectJunction(int node);
  /**
   * The selected junction: who gives way on arm `arm` (ROLE_PRIORITY, ROLE_YIELD, ROLE_STOP, ROLE_RBL) – its control
   * follows (all right before left: CTRL_RBL; else signs), and so do the signs at its arms where the tiles are loaded
   * (205, 206, 306 put up, replaced or taken away – junctionSignOps).  One step.
   */
  bool setArmRole(int arm, int role);
  /** The selected junction: may who comes on arm `from` leave on arm `to` (the road's `bn`)?  One step. */
  bool setTurnAllowed(int from, int to, bool allowed);
  /** The selected junction: the radius of corner `corner` (between arm i and i+1, m; 0: sharp) – where its roads end follows.  One step. */
  bool setCornerRadius(int corner, double radius);
  /** The selected junction: how far from it the stop / give-way line of arm `arm` lies (m; 0: at the junction's rim). */
  bool setStopLine(int arm, double metres);
  /** The selected junction to another place – the ends of its roads go with it (one step; not into another piece of the network). */
  bool moveJunction(double x, double z);
  /** The crossing for people on foot over arm `arm` of the selected junction: XING_UNMARKED, XING_ZEBRA, or -1 none.  One step. */
  bool setArmCrossing(int arm, int kind);
  /**
   * Along the selected road (docs/EDITOR.md 5.5 (d)): a crossing ('zebra' | 'crossing'), traffic calming ('hump' |
   * 'table' | 'bump' | 'cushion') or a build-out ('buildout', on side +1 left of a → b or −1 right) at `s` metres from
   * its start; moved to another station; taken away.  One step each.  `index`: its place among the road's of its
   * family (editor/tools/junction.h roadFeatures).
   */
  bool addRoadFeature(const std::string& kind, double s, int side = -1);
  bool moveRoadFeature(const std::string& kind, int index, double s);
  bool removeRoadFeature(const std::string& kind, int index);
  // --- lane C (R3): end ---

  // --- 2.3, lane A: turn lanes, the control of a junction, a stretch of a road (editor/tools/turns_edit.cpp, turns.h) ---
  /**
   * The arrows of a lane – of road `edge` driven a → b (`fwd`) or b → a, lane `lane` from the left as who drives sees
   * them – TURN_BIT_* (0: none): where it may go at the junction ahead.  One step; the lanes' paths, the arrows on the
   * road, the traffic and the rule monitor follow.  False: no such lane, or it has them already.
   */
  bool setLaneTurns(int edge, bool fwd, int lane, int bits);
  /** The selected junction: the arrows of lane `lane` (from the left) of who comes on arm `arm`. */
  bool setArmLaneTurns(int arm, int lane, int bits);
  /** The selected junction: the lanes of every arm with more than one lane get the arrows a usual junction has (`on`) – or none.  One step. */
  bool setUsualArrows(bool on);
  /**
   * The selected junction is ruled by "signs" (the road through has priority, the others give way – the signs
   * follow), "rbl" (right before left – the priority signs go) or "lights" (a controller made with the map build's
   * programme, the arms' groups; its programme is changed in the lights' sheet).  One step.  False: it is so already,
   * or cannot be made so here (a roundabout, a merge, a junction of two roads).
   */
  bool setControl(const std::string& kind);
  /**
   * The selected road changed over a stretch only – from `s0` to `s1` metres from its start (docs/EDITOR.md 5.5
   * "Applies to"): cut at both stations (none at an end), the part between gets what `change` says of the road's
   * record.  One step; the part between is selected afterwards.  False: the stretch is too short, or nothing changes.
   */
  bool changeStretch(double s0, double s1, const std::function<Json(const Thing& road)>& change);
  /**
   * 2.5.0 (lane z, editor/tools/passing_edit.cpp): the selected road becomes a 2+1 road – cut into stretches of about
   * `PASSING_STRETCH` m (two at least, each `PASSING_MIN` m at least), each of three lanes (`presetSection("twoPlusOne")`),
   * the overtaking lane alternately forwards and backwards (the first one as `firstForward` says), the centre line
   * double, EF_PASSING.  One step; the first stretch is selected afterwards.  False: the road is too short, not one
   * road, or one of its stretches would be no road (a bridge's).
   */
  bool makeTwoPlusOne(bool firstForward = true);
  /**
   * "Pavement only up to the junction": the pavements of the selected road end where the roads it meets at its end
   * `atB` (false: its start) begin – the last metres of it, inside the other roads' pavements, are cut off as a
   * stretch without pavement.  One step.  False: nothing of it lies in the other roads' pavements.
   */
  bool trimWalksAt(bool atB);
  /**
   * The selected junction becomes a roundabout: each of its roads is cut where it meets a ring round the junction's
   * middle (its part inside goes, and so does the junction), the ring is one-way roads between the cuts, driven
   * anticlockwise (EF_ROUNDABOUT – the applier gives the ring priority and has who comes give way), each road coming
   * in gets a post with 205 and 215.  One step.  False (`why`): 'arms' – fewer than three roads; 'short' – a road too
   * short for the ring; 'close' – two roads too close together on the ring; 'chunk' – the ring would reach into
   * another piece of the network; 'already' – it is one.
   */
  bool makeRoundabout(std::string* why = nullptr);
  // --- 2.6.x roads --- (docs/EDITOR.md 5.5 "As built (2.6.x, roads)")
  /**
   * The same with `lanes` (1 or 2) on the ring (two: 8 m wide, a larger ring) and, with `splitters`, a splitter island
   * on each road driven both ways that is long enough: the road ends at a fork 16 m out from the ring, its two halves
   * (one-way, the way in on the right) meet the ring at junctions of their own either side of it, grass between them
   * with 222 at its nose.  removeRoundabout takes the islands with the ring.
   */
  bool makeRoundabout(int lanes, bool splitters, std::string* why = nullptr);
  // --- roads: end ---
  // --- 2.6 lane n: a roundabout taken away (editor/tools/turns_edit.cpp) ---
  /**
   * The ring the selected junction is on (its roads EF_ROUNDABOUT, the map's or one made by makeRoundabout) goes: its
   * junctions are made one (`weld` – the ring's roads between them go with it), that one is moved to the ring's middle
   * (`set` x, z – the roads coming in end there) and is an ordinary junction again (the applier's roles); the posts
   * with 215 round it go.  One step.  False (`why`): 'none' – the junction is not on a ring; 'open' – the ring does
   * not close (it leaves the loaded part or the network's piece); 'chunk' – the ring reaches into another piece.
   */
  bool removeRoundabout(std::string* why = nullptr);
  // --- 2.6 lane n: end ---
  // --- 2.3, lane A: end ---
  // --- lane B (R4): pavements, paths, parking areas, the ground's cover (editor/tools/ground_edit.cpp) ---
  /** made into the next step `commit` makes, then forgotten: a tool's own operations in the step of another (a footway's members, the path it replaces) */
  std::function<void(Step& step)> nextStep;
  /** The path the map's build drew into the ground at a place becomes the selection (kind 'path' – editor/tools/footpath.h); false: none there. */
  bool selectPathAt(double x, double z);
  /** The selected path of the ground is taken away (one step). */
  bool removePath();
  /**
   * The selected path of the ground becomes a footway of the network along its middle line – as wide, of the same
   * material, its ends at the roads near them –, the strip of the ground taken away: one step.
   */
  bool replacePath(std::string* why = nullptr);
  /** A new footway (or pavement drawn anywhere) along the places drawn (x, z, …), `width` metres in all, of a ground material (GM_*): one step. */
  bool addFootpath(const std::vector<double>& xz, double width, int material, std::string* why = nullptr);
  /** The footways selected get another width in all and / or material (none: as they are) – one step.  False: none of them is a footway. */
  bool setFootpaths(std::optional<double> width, std::optional<int> material);
  /** A member of the selected parking area's rule `parking` gets another value (null: it goes) – the area written anew: one step. */
  bool setParking(const std::string& member, const Json& value);
  /** The ground's cover painted along a stroke (x, z, …) `width` metres wide – an area with the rule `cover` (patch/apply.cpp): one step. */
  bool paintCover(const std::vector<double>& stroke, double width, const std::string& cover);
  // --- lane B (R4): end ---

  // --- 2.4, lane x (N1, N2): new roads and motorways, bridges and tunnels (editor/tools/roadnet_edit.cpp, newroad_edit.cpp, newroad.h) ---
  /**
   * A new road as `addRoad` makes it, meeting the roads it crosses as `crossing` says: "join" (a junction at each),
   * "over" (it passes over them: the stretch that stands clear of the ground a bridge), "under" (under them: the
   * stretch deep enough a tunnel).  Kind "motorway": two carriageways of `motorwayLanes` lanes, one each way, each on
   * its side of the line drawn; "ramp": a slip road, one way as drawn (where it ends on a carriageway: a merge).  The
   * signs of its junctions (editor/tools/newroad.h `junctionPosts`) come into the same step once the world has them.
   */
  bool addRoadWith(const std::vector<double>& xz, const std::string& kind, const std::string& crossing, std::string* why = nullptr);
  /** how many lanes each carriageway of a new motorway has (2 … 4) */
  int motorwayLanes = 2;
  /**
   * The selected road becomes a bridge ("bridge") or a tunnel ("tunnel") from `s0` to `s1` metres from its start: cut
   * there, the part between spans straight from one end to the other (a deck, a tube), over (under) the roads it
   * crosses with their headroom, the rest of the road ramps to it.  One step; the part between selected.  False
   * (`why`): 'short' – under 6 m; 'already' – it is one.
   */
  bool makeStructure(const std::string& kind, double s0, double s1, std::string* why = nullptr);
  /** The selected bridge's deck (tunnel's road) `by` metres higher (lower: negative) – the roads beyond its ends ramp to it.  One step. */
  bool liftStructure(double by);
  /** The ramps to the selected bridge or tunnel `metres` long (on the roads beyond its ends) – one step. */
  bool setRamps(double metres);
  /** how long the ramps of a bridge or tunnel are made (0: as its class – motorways 4 %, main roads 6 %, others 8 % over the height) */
  double rampMetres = 0;
  /**
   * The selected bridge raised (tunnel lowered) as far as the roads under (over) it need (tools/mapgen/elevation.ts:
   * 5.4 m over a road of standing, 3.6 m over a lesser one).  False (`why` 'clear'): it clears them already.
   */
  bool clearBeneath(std::string* why = nullptr);
  /** The selected bridge or tunnel is a road on the ground again (its heights and its ramps the terrain's).  One step. */
  bool removeStructure();
  /** How much room there is under a bridge (over a tunnel's road) where another road crosses – the least; NaN: none crosses. */
  double clearanceOf(const Edge& e) const;
  // --- lane x: end ---
  /**
   * 2.5.0 (lane z, editor/tools/interchange.{h,cpp}): an interchange where a motorway crosses a road near (x, z) – a
   * diamond: on each side a slip road off the carriageway before the crossing to the road crossed, and one from there
   * back onto it after the crossing (`planInterchange`).  One step, with the signs of its junctions.  False (`why`):
   * 'crossing' – no motorway crossing a road there; 'room' – no room for the slip roads (the carriageways or the road
   * crossed do not reach far enough, or only on bridges).
   */
  bool makeInterchange(double x, double z, std::string* why = nullptr);
  // --- 2.6.x roads --- (of a shape: 0 the diamond, 1 a half cloverleaf, 2 a cloverleaf – editor/tools/interchange.h InterchangeShape)
  bool makeInterchange(double x, double z, int shape, std::string* why = nullptr);
  // --- roads: end ---
  // --- 2.4 (lane e): the leftovers of R2 / R3 / R4 (editor/tools/along_edit.cpp, roadline_edit.cpp, junction_edit.cpp) ---
  /** Along the selected road: zigzags or a driveway (`kind`) of `index` made `len` metres long.  One step. */
  bool resizeRoadFeature(const std::string& kind, int index, double len);
  /** Along the selected road: road text `index` says `text` (capitals A–Z, 0–9), read going a → b (`dir` +1) or b → a (−1).  One step. */
  bool setRoadText(int index, const std::string& text, int dir);
  /** The selected junction: where the road of arm `arm` ends (its cut, m from the junction's middle – the corners follow as the map's build lays them).  One step. */
  bool setArmCut(int arm, double metres);
  /** The selected junction: the road of arm `arm` meets its junctions over a continuous pavement (a lowered kerb across its mouth, `mk`) – or not.  One step. */
  bool setArmMouth(int arm, bool on);
  /** The selected junction: the crossing over arm `arm` `w` metres wide (2 … 10).  One step. */
  bool setArmCrossingWidth(int arm, double w);
  /**
   * The selected road's middle line becomes `line` (as reshapeRoad) and, in the same step, its carriageway `width`
   * metres from kerb to kerb (the lanes share it; the junctions' corners follow) – "Widen / narrow to the picture".
   */
  bool fitRoad(std::vector<double> line, double width);
  // --- lane e: end ---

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
  /** (lane A) makes `roads_`, told which paint the patches take away */
  void makeRoads();
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  /** (lane C, R3) members of a road's record set in one step (`v`; what they are now: `was`) – the road selected afterwards */
  bool setRoadMembers(const Edge& e, Json v, Json was, const std::string& label);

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
  /** (lane C, S4) a controller's record made anew from its chunk's file and the patches, and put into the world */
  Task<void> applySignal(patch::Ref ref);
  /** (lane C, S7) the game content of the set, read anew when the set changed */
  mutable patch::Content content_;
  /** (lane C, S7) the road at a place is made anew (a road-works site came or went) */
  void queueRoadAt(double x, double z);
  // --- lane A (R2): a change of the network's structure reaches the roads round what it names ---
  /** the structure changed: the roads and junctions named (by number or by a patch's name), and places whose chunks are read */
  bool netWide_ = false;
  std::vector<patch::Ref> netWideRefs_;
  std::vector<std::array<double, 2>> netPlaces_;
  Task<void> regenWide(std::vector<int> edges, bool shows);
  // --- lane A (R2): end ---
  /** (lane H, N7) a world rule came or went (its `rule`, or the `del` of it): the roads it may reach are queued, the tiles of its lamps noted */
  void ruleCameOrWent(const patch::Op& o, std::set<std::string>& tiles);
  /** (lane H) the roads a rule reaches, waiting to be made anew; whether their picture changes */
  std::vector<int> ruleQueue_;
  std::set<int> ruleShows_;
  size_t ruleDone_ = 0;
  bool ruleRunning_ = false;
  /** (lane H) works off `ruleQueue_`: a piece of the map at a time, nearest the viewer first, a picture in between */
  Task<void> regenRules();
  /** (lane H) roads whose picture changed where no tile is loaded: made anew when one of their tiles comes */
  std::set<int> pictureLater_;
  /** (lane H) a tile came: the roads of `pictureLater_` in it are made anew */
  void pictureCame(const std::string& key);
  /** (lane H) Does a road lie (partly) in a loaded tile? */
  bool inPicture(const Edge& e) const;
  /** what the tiles show of roads patches changed (their records as the map's files have them: netBase) is made anew */
  void pictureOf(const std::vector<int>& ids);
  /** (lane H) where the viewer is (EditorHost::viewer; without one: the middle of the loaded tiles) */
  std::array<double, 2> viewerAt() const;
  /** (2.3, lane A) a thing a step makes, to be selected once the world has it (a stretch cut out of a road) */
  patch::Ref pendingSelect_;
  /** (lane B, R4) what a tap met, looked at again: a car of a parking area means the area, a path of the ground the path */
  void tappedR4(const Thing& hit);
  /** (lane B, R4) the members of a footway put into the new roads of a step, the path it replaces taken away with them */
  void footwayStep(const Json& members, const patch::Ref& replaces);
  // --- 2.4, lane x (N1, N2) ---
  /** a new road's operations along a line (x, z, …) into a step; `made`: the refs of the roads it makes */
  /** (2.5.0, lane z) a cut of a road several lines of one step make: made by `emitCuts` once they all have theirs */
  struct SharedCut {
    int edge = -1;
    double s = 0;
    std::string id;
  };
  bool roadLine(Step& step, std::vector<double> xz, const Json& record, const std::string& mode, std::string* why, std::vector<patch::Ref>* made, std::vector<SharedCut>* shared = nullptr);
  /** (2.5.0, lane z) the cuts the lines of a step collected, as `split` operations put in at `at` – each road's in the order along it */
  void emitCuts(Step& step, size_t at, std::vector<SharedCut> cuts);
  /** the signs of the junctions of the roads a step made, once they are in the world – into that step */
  Task<void> signNewRoads(size_t step, std::vector<patch::Ref> made);
  int signsPending_ = 0;
  /** a bridge's or tunnel's road given these heights (one per point of its line) – its ends, and the roads beyond them ramped over `ramp` m */
  void structureOps(const Edge& e, const std::vector<double>& heights, double ramp, Step& step);
  // --- lane x: end ---
  /** (lane C) a stored patch into or out of the map's set – the work in progress stays the last to apply – and what it touches made anew */
  void usePatch(const std::shared_ptr<patch::PatchDoc>& doc, bool on);
};

}  // namespace fs::ed
