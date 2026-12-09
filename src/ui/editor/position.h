// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The screens of placing in 3D (2.6, lane p – docs/EDITOR.md 5.8.1; the model: editor/tools/place3d.h, attach.h,
 * group.h):
 *
 *  - the inspector's "Position" box of a placed thing: x, its height, z, and an object's angles and its size along
 *    each of its axes – every value with − / + (in steps of 1 cm, 10 cm or 1 m; 1°, 15° or 90°) and typed (the
 *    phone's number keyboard); "relative to": the map, the ground here, the wall it is fixed to, the thing selected
 *    before; a place copied and pasted;
 *  - "Attach to": a wall (the next tap on a house: the model turns to the wall and sits flush on it, clinging to the
 *    storeys, the window grid and its neighbours there), on top of another thing or a roof, on the ground again;
 *    a model that is being put down (the library's "Put down") and tapped onto a wall is fixed to it at once;
 *  - for several things selected: moved by a typed offset (dx, dy, dz), turned round their middle, made larger or
 *    smaller from it, put in a line or at equal gaps, kept as a named group;
 *  - "Select several" where one looks for it: a button under every placed thing.
 */
#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"
#include "editor/tools/place3d.h"
#include "engine/engine.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

struct PlaceHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew */
  std::function<void()> redraw;
  /** words in the hint line */
  std::function<void(const std::string& words)> say;
  /** the model that is being put down by the library's tool ('' none), the turn (degrees) and size it gets */
  std::function<std::string()> placing;
  std::function<double()> placingSize;
  /** … was put down (the library's tool lets go) */
  std::function<void()> placed;
  /** "Select several" was pressed: the bar's panel opens */
  std::function<void()> selectSeveral;
  /** where the ghost of a thing that is dragged is drawn (the game's scene; null: no ghost) */
  std::function<Object3D*()> scene;
};

class PlaceUi {
 public:
  explicit PlaceUi(PlaceHost host);
  ~PlaceUi();
  PlaceUi(const PlaceUi&) = delete;
  PlaceUi& operator=(const PlaceUi&) = delete;

  /** what the box's values are relative to */
  PlaceFrame frame = PlaceFrame::Ground;
  /** the step of − / +: lengths (m) and angles (degrees) */
  double lenStep = 0.1;
  double angStep = 15;
  /** the tool that takes the next tap: '' none | 'wall' (the selected thing is fixed to the wall tapped) | 'top' (put on the thing or roof tapped) */
  std::string tool;
  /** several things: the offset typed (dx, dy up, dz – m), the turn (degrees), the size (per cent) */
  std::array<double, 3> offset{0, 0, 0};
  double turnBy = 15;
  double sizeBy = 110;

  /** Under the inspector of one placed thing: the "Position" box. */
  void extra(const dom::El& into, const Thing& thing);
  /** In the inspector of several things: offset, turn, size, line, group. */
  void many(const dom::El& into, const std::vector<Thing>& things);
  /** A tap along a ray while a tool is armed – or a model being put down meets a wall (true: taken). */
  bool rayTapped(const Vector3& origin, const Vector3& dir);
  /** The armed tool's bar. */
  void toolBar(const dom::El& into);
  void cancel();
  /**
   * The selected thing is dragged (the shell's "Move"): the ray through the finger and the ground under it (null:
   * none).  Where the ray meets a wall first, the thing would be fixed to it there (as "Attach to" does – with the
   * placing aid's "fixed to the wall" on); else it would stand where the placing aid puts it.  A model is drawn
   * there meanwhile – the ghost (`ghost()`).
   */
  void dragging(const Vector3& origin, const Vector3& dir, const std::array<double, 3>* at);
  /** The finger was lifted.  True: the drop was done here – fixed to the wall, or taken off what it was fixed to. */
  bool dropped(bool cancelled);
  /** the ghost as it is drawn now (null: none) – its place, turn and size are the thing's where it would land */
  ObjectPtr ghost() const { return ghost_; }
  /** … and the object it stands for */
  const std::optional<TileObject>& ghostObject() const { return ghostAs_; }

 private:
  PlaceHost host;
  /** the thing the box was last drawn for, its place then, and the place of the one before it (for "relative to: the previous thing") */
  std::string shown_;
  std::array<double, 3> shownAt_{0, 0, 0};
  std::optional<std::array<double, 3>> previous_;
  /** the ghost: the model drawn where the dragged thing would land; the wall it would be fixed to (none: the ground) and the place on the ground */
  ObjectPtr ghost_;
  std::string ghostOf_;
  std::optional<TileObject> ghostAs_;
  std::optional<WallHit> ghostWall_;
  std::optional<std::array<double, 2>> ghostAt_;
  void endGhost();
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
  /** a row: its label, − , the value typed, + , its unit */
  dom::El numberRow(const std::string& key, const std::string& label, double value, double step, const std::string& unit, int decimals, std::function<void(double)> put) const;
};

/** A number as somebody types it ("1,25", " 3.5 m"): NaN where it is none. */
double typedNumber(const std::string& text);

}  // namespace fs::ed
