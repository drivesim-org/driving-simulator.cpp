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

#include "core/task.h"
#include "editor/camera.h"
#include "editor/editor.h"
#include "engine/engine.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

class SignUi;
class ThingsUi;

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
  /** where the view looks: the world loads round it */
  std::array<double, 2> focus() const { return {view.x, view.z}; }

  // --- lane B (signs, things): what the screens of the tools need of the shell ---
  Editor* editor() const { return host.editor; }
  /** a text of the editor in the player's language */
  std::string say(const std::string& key, const TrParams& params = {}) const { return t(key, params); }
  /** a button of the editor's kind (`key`: its title, '' none) */
  dom::El makeButton(const std::string& cls, const std::string& icon, const std::string& key, std::function<void()> run) { return button(cls, icon, key, std::move(run)); }
  /** the sign changer (ui/editor/signs.h) */
  std::unique_ptr<SignUi> signs;
  /** adding, selecting several, the list of things, the tools that draw on the picture (ui/editor/library.h) */
  std::unique_ptr<ThingsUi> things;
  dom::El selectBtn, listBtn;
  const ShellHost& hostOf() const { return host; }
  void closePanel() { open_.clear(); }
  // --- end lane B ---

  EditCamera view;
  /** a drag moves the selected thing (the "Move" button) */
  bool moving = false;

  // (the elements, for the tests to press)
  dom::El root, bar, leaveBtn, undoBtn, redoBtn, viewBtn, addBtn, layersBtn, changesBtn, doneBtn, count;
  dom::El inspector, panel, hint, mark, dialog;
  /** the layer over the whole picture that takes the fingers while the editor is open (nothing else of the page gets them) */
  dom::El touch;

 private:
  const ShellHost host;
  bool on = false;
  /** which panel is open: '' | 'add' | 'layers' | 'changes' | 'select' | 'list' */
  std::string open_;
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

  std::string t(const std::string& key, const TrParams& params = {}) const;
  /** the words of a language fetched, and the screen drawn with them */
  Task<void> words(std::string lang);
  dom::El button(const std::string& cls, const std::string& icon, const std::string& key, std::function<void()> run);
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
