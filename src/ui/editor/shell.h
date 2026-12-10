// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor's screen (docs/EDITOR.md 5.1): a bar at the top (leave, undo, redo, the
 * view, add, layers, changes, Done), the inspector of what is selected (a sheet at the bottom
 * on a phone, a column at the side on a wide screen), the panels of layers and changes, and
 * the hands on the picture: a tap selects, a drag turns or moves the view, two fingers move
 * and zoom, and with "Move" on, a drag puts the selected thing somewhere else.
 *
 * Everything is built from the editor's own small set of elements and classes (web/css/editor.css),
 * with buttons of 44 px and more; no keyboard is needed except to type a name.
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/task.h"
#include "editor/camera.h"
#include "editor/editor.h"
#include "engine/engine.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/cards.h"
#include "ui/editor/commands.h"
#include "ui/editor/selbox.h"  // (2.6 lane x)

namespace fs::ed {

class SignUi;
class ThingsUi;
/** (lane C, S7) An entry of the panel "More": an icon (ui/editor/icons.h), an editor text, what it does. */
struct ShellMore {
  std::string icon;
  std::string key;
  std::function<void()> run;
};

/** (lane C, S7) An outline on the ground drawn over the picture: x, z, … of its corners. */
struct ShellOutline {
  std::vector<double> xz;
  bool closed = true;
  /** the selected one, or the one being drawn */
  bool active = false;
  /** its corners are marked (the one being drawn) */
  bool corners = false;
  /** (S6) one place, drawn as a pin (a note) – `active`: not dealt with yet */
  bool pin = false;
  /** (S7) the corner of that place in the outline is the one in hand: drawn larger (-1: none) */
  int mark = -1;
  /** (S7) a set route or a measured line: drawn dashed */
  bool dashed = false;
  /** a class of its own for the drawing ('warn': a finding of the validation – lane D, R6; 'coll', 'coll own': the Collision layer – lane F, B3) */
  std::string cls;
  // --- 2.6 lane x: a dimension line's length, written at its middle ('' none) ---
  std::string label;
  // --- 2.6 lane x: end ---
};

struct ShellHost {
  /** where the screen goes (the game's #ui element), and the picture */
  dom::El ui;
  dom::El canvas;
  std::shared_ptr<Camera> camera;
  Editor* editor = nullptr;
  /** the language in use now */
  std::function<std::string()> lang;
  /** the terrain's height (NaN: not loaded) */
  std::function<double(double x, double z)> heightAt;
  /** the editor is left; `saved`: the file that was just handed out ('' none) */
  std::function<void(const std::string& saved)> leave;
  // --- lane C (S5): what "Done" does, and the patch manager ---
  /** 'download+server' | 'download' | 'server' | 'ask' | 'device' (null: 'download') */
  std::function<std::string()> saveMode;
  /** can a patch be sent (a server is set)?  Has the player agreed to the licence sent edits are put under? */
  std::function<bool()> canSend;
  std::function<bool()> licenceOk;
  /** "Done" sends: the stored patch of that id goes to the server (pressing the button agreed to the licence) */
  std::function<void(const std::string& id)> send;
  /** "My patches" of the panel "More" (null: the entry is not shown) */
  std::function<void()> patches;
  /** (S4) kinds whose inspector is drawn by somebody else under the heading (the lights' programme …) */
  std::unordered_map<std::string, std::function<void(const dom::El& into, const Thing& thing)>> inspectors;
  /** (S4) more for the inspector of any thing that can be changed, under its own rows ("Traffic lights here" …) */
  std::function<void(const dom::El& into, const Thing& thing)> inspectorExtra;
  /** (2.6.13 lane trees) what a thing's sheet shows first, under its head (a tree's "Replace with a model…") */
  std::function<void(const dom::El& into, const Thing& thing)> inspectorLead;
  /** (S7) more entries of the panel "More", under "My patches" */
  std::vector<ShellMore> more;
  /** (S7) panels of others under the bar, by name (Shell::openPanel) */
  std::unordered_map<std::string, std::function<void(const dom::El& into)>> panels;
  /** (S7) a tool that takes the taps on the ground while it is armed (true: it took this one) */
  std::function<bool(double x, double y, double z)> placeTap;
  /**
   * (S7) a tool that takes a drag on the ground while it is armed (a corner of an outline pulled somewhere else):
   * `phase` 0 – a finger went down there and begins to move (true: the tool takes this drag; false: it moves the
   * view as ever), 1 – it moved on, 2 – it was lifted, 3 – the drag was broken off
   */
  std::function<bool(int phase, double x, double y, double z)> placeDrag;
  /**
   * (S6) snapping: where a place that was tapped or dragged to is put (null: where the finger is) – asked for the
   * taps and drags of the tools and for a thing that is moved
   */
  std::function<std::array<double, 2>(double x, double z)> snap;
  /** (S7) the armed tool's own small bar under the top bar (it appends nothing: no bar) */
  std::function<void(const dom::El& into)> toolBar;
  /** (S7) outlines on the ground to draw over the picture, asked every picture */
  std::function<std::vector<ShellOutline>()> outlines;
  // --- end lane C ---
  // --- 2.6 lane p: a tool that takes a tap by its ray – a wall is met where the ray meets it, not on the ground behind it; asked before `placeTap` (true: it took the tap) ---
  std::function<bool(const Vector3& origin, const Vector3& dir)> rayTap;
  /** while the selected thing is dragged: may it not stand at (x, z)?  (true: its mark there is drawn red – the placing aid; null: never) */
  std::function<bool(double x, double z)> moveBlocked;
  /**
   * while the selected thing is dragged ("Move"): the ray through the finger and the place on the ground under it
   * (null: none) – for a ghost of the thing where it would land (a wall the ray meets: on the wall)
   */
  std::function<void(const Vector3& origin, const Vector3& dir, const std::array<double, 3>* at)> moveDrag;
  /** … the finger was lifted (`cancelled`: the drag was broken off).  True: the drop was done by whoever was asked (the thing fixed to the wall) – the shell moves nothing. */
  std::function<bool(bool cancelled)> moveDrop;
  // --- 2.6 lane p: end ---
  // --- 2.6.x maps lane: a drag taken by its ray, not by the ground under the finger – a bridge's deck pulled up or down
  //     (editor/tools/deckdrag.h).  `phase` as placeDrag's (0: asked once when a drag begins – true: the tool takes it; 1
  //     on, 2 lifted, 3 broken off); asked before placeDrag ---
  std::function<bool(int phase, const Vector3& origin, const Vector3& dir)> rayDrag;
  // --- maps lane: end ---
  // --- 2.6 lane s: what the search of the panel "More" finds beside its own entries (ui/editor/commands.h): things
  //     that are no entry of a panel – "Collision" of a thing's sheet, "Door" of a house's, "Select several" of the bar ---
  std::vector<ShellCommand> commands;
  // --- 2.6 lane s: end ---
  // --- 2.6 lane x: "The world runs" of the panel "More" – the traffic, the people and the lights move while one
  //     edits, or stand still (null: no such switch) ---
  std::function<bool()> worldRuns;
  std::function<void(bool on)> setWorldRuns;
  // --- 2.6 lane x: end ---
  // --- lane D (R6): a button of the bar of somebody else's (the findings), before "More" (null: none) ---
  std::function<dom::El()> barExtra;
  // --- lane D: end ---
};

class Shell {
 public:
  explicit Shell(ShellHost host);
  ~Shell();
  // (the page's listeners name this object: it stays where it is)
  Shell(const Shell&) = delete;
  Shell& operator=(const Shell&) = delete;

  /** Show the editor, looking at a place (from where the camera stands now). */
  void open(double x, double y, double z);
  void close();
  bool shown() const { return on; }

  /** Everything drawn anew from what the editor holds (it calls this itself when something changes). */
  void refresh();
  /** Every picture: the camera put where the view is, the mark of what is selected. */
  void frame(Camera& cam);
  /** (lane C, S7) A panel of somebody else's (ShellHost::panels) opened under the bar ('' shuts whatever is open). */
  void openPanel(const std::string& name);
  /** (lane C) Look at another place, from where the view stands now. */
  void lookAt(double x, double z);
  /** (lane C, S6) How many metres one pixel of the page is on the ground at the place looked at (0: not known). */
  double metresPerPixel() const;
  /** (lane C, S6) More to draw every picture, after the camera is put where the view is (the picture from the air). */
  std::function<void(Camera& cam)> onFrame;
  /** (lane C) Words shown in the hint line until the screen is next drawn anew. */
  void say(const std::string& words);
  // --- 2.6 lane t --- (Quick look: the camera stays – no drag, pinch or wheel moves the view while this is set)
  bool lockView = false;
  // --- lane t: end ---
  /** where the view looks: the world loads round it */
  std::array<double, 2> focus() const { return {view.x, view.z}; }

  // --- lane B (signs, things): what the screens of the tools need of the shell ---
  Editor* editor() const { return host.editor; }
  /** a text of the editor in the player's language */
  std::string phrase(const std::string& key, const TrParams& params = {}) const { return t(key, params); }
  /** a button of the editor's kind (`key`: its title, '' none) */
  dom::El makeButton(const std::string& cls, const std::string& icon, const std::string& key, std::function<void()> run) { return button(cls, icon, key, std::move(run)); }
  /** the sign changer (ui/editor/signs.h) */
  std::unique_ptr<SignUi> signs;
  /** adding, selecting several, the list of things, the tools that draw on the picture (ui/editor/library.h) */
  std::unique_ptr<ThingsUi> things;
  dom::El selectBtn, listBtn;
  const ShellHost& hostOf() const { return host; }
  void closePanel() {
    open_.clear();
    folded_.clear();
  }
  /** the name of the panel open under the bar ('' when none) */
  const std::string& openedPanel() const { return open_; }
  // --- end lane B ---

  // --- 2.6 lane s: the search of "More" and the first-use cards ---
  /** what is typed into the search of the panel "More" ('' the panel's own entries) */
  std::string cmdQuery;
  /** … set, and the list under the field drawn anew (the field keeps the fingers) */
  void search(const std::string& query);
  /** the commands the search knows: the entries of "More" and ShellHost::commands */
  std::vector<ShellCommand> allCommands() const;
  /** the card shown now ('' none), its element, and which were seen */
  std::string card;
  dom::El cards, cmdList;
  Cards tips;
  // --- 2.6 lane s: end ---
  // --- 2.6 lane x: the list "Changes" – one change taken back by itself (Editor::revertStep).  The change whose
  //     "Take back" was pressed and waits for a second press, because later changes go with it (-1: none) ---
  int revertAsk = -1;
  /** the box of what is selected, drawn in three dimensions over the picture (ui/editor/selbox.h): what it was made for, and it */
  std::string selBoxFor;
  std::optional<SelBox> selBox;
  // --- 2.6 lane x: end ---

  EditCamera view;
  /** a drag moves the selected thing (the "Move" button) */
  bool moving = false;

  // (the elements, for the tests to press)
  dom::El root, bar, leaveBtn, undoBtn, redoBtn, viewBtn, addBtn, layersBtn, changesBtn, moreBtn, doneBtn, count;
  dom::El inspector, panel, hint, mark, dialog;
  /** (lane C, S7) the armed tool's bar, and the layer the outlines are drawn on */
  dom::El tool, outlineLayer;
  /** the layer over the whole picture that takes the fingers while the editor is open (nothing else of the page gets them) */
  dom::El touch;

 private:
  const ShellHost host;
  bool on = false;
  /** which panel is open: '' | 'add' | 'layers' | 'changes' | 'more' | 'select' | 'list' */
  std::string open_;
  /** (v24-fix3) a panel folded away while the sheet of what was chosen from it is open ('' none), and what was
   *  selected when the panel was opened (that one's sheet does not fold it) */
  std::string folded_, openedWith_;
  /** (v26-look) the panel last drawn: another one begins at its top ("More" opened scrolled down, its search out of sight) */
  std::string drawn_;
  /** (v26-look) a refresh asked for while one is drawing (an answer that came at once, as Quick look's offers from
   *  the cache): done after it, not inside it – inside, the tool bar was drawn twice, one under the other */
  bool refreshing_ = false, refreshAgain_ = false;
  void refreshOnce();
  std::string selectionKey() const;
  void drawCards();     // (2.6 lane s)
  void drawCommands();  // (2.6 lane s)
  void foldForSheet();
  struct Down {
    double x = 0, y = 0, x0 = 0, y0 = 0, t = 0;
    bool mouseOther = false;
  };
  std::unordered_map<int, Down> downs;
  bool dragged = false;
  /** where the thing being moved would stand now */
  std::optional<std::array<double, 3>> moveAt;
  Raycaster ray;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  // --- 2.4, lane e: the sheet's height on a phone held upright – dragged by its grip (a share of the picture; 0: as its kind has it) ---
  double sheetShare = 0;
  dom::El sheetGrip();
  // --- lane e: end ---

  std::string t(const std::string& key, const TrParams& params = {}) const;
  /** the words of a language fetched, and the screen drawn with them */
  Task<void> words(std::string lang);
  dom::El button(const std::string& cls, const std::string& icon, const std::string& key, std::function<void()> run);
  /** (lane C) a button of the bar: a drawn icon (ui/editor/icons.h), its meaning as title and name */
  dom::El barButton(const std::string& cls, const std::string& iconName, const std::string& key, std::function<void()> run);
  /** "Done" in ask mode: what the player switched on */
  bool askDownload = true, askSend = true;
  /** (S7) a tool was asked whether the drag is its own, and it is */
  bool toolAsked = false, toolDrag = false;
  bool rayDragging = false;  // (2.6.x maps lane: a drag rayDrag took)
  std::array<double, 3> toolAt{};
  /** the ground under a point of the page (none: the sky) */
  std::optional<std::array<double, 3>> groundUnder(double cx, double cy);
  std::array<double, 3> snapped(const std::array<double, 3>& at);
  /** (S7) the outlines as they were last drawn (drawn anew only when they changed) */
  std::string outlinesDrawn;
  /** (first look) the thing the inspector was last drawn for: another one's sheet begins at its top */
  std::string inspected;
  void drawOutlines(Camera& cam);
  void drawBar();
  void drawInspector();
  void drawPanel();
  void askDone();
  void askLeave();
  void closeDialog();
  /** the ray through a point of the page */
  bool rayAt(double cx, double cy);
  void tap(double cx, double cy);
  void pointerDown(dom::Event& e);
  void pointerMove(dom::Event& e);
  void pointerUp(dom::Event& e, bool cancelled);
};

}  // namespace fs::ed
