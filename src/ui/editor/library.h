// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The screens of the things that stand in the world (docs/EDITOR.md 4.4, 4.7, 4.8, 5.3; slice S3):
 *
 *  - "Add": every kind the game can place, by name – a sign, a lamp, a mirror, a bollard, a
 *    bench, a bin, a tree, a parked car –, a wood drawn into an area, and what was copied;
 *  - "Select": several things – a tap adds or takes away, a box or a lasso drawn on the picture,
 *    everything like the selected thing (near by, or as far as the world is loaded);
 *  - the inspector of several things: what they have in common changed for all, moved, copied,
 *    repeated along a line or as rows, hidden for now, deleted;
 *  - "Things here": the list of what stands near the place looked at, by kind, to be selected
 *    from the list.
 *
 * The hands on the picture while one of its tools is armed: a finger draws the box, the lasso or
 * the wood's outline; a tap says where the line ends or where the copies go.
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "editor/tools/object.h"
#include "engine/engine.h"
#include "platform/dom.h"

namespace fs::ed {

class Shell;

class ThingsUi {
 public:
  explicit ThingsUi(Shell& shell);

  /**
   * the tool that has the fingers: '' none | 'box' | 'lasso' | 'forest' | 'line' | 'paste' | 'corner' (a building's corner goes
   * where one taps) | 'door' | 'balcony' | 'shop' (on the building's wall nearest the tap) | 'house' (a new house: each tap a corner) | 'wall' (B2: the wall nearest the tap into the wall view)
   */
  std::string tool;
  /** what was copied */
  std::vector<Clip> clipboard;
  /** a wood: how dense (0 dense, 1 light, 2 single trees) and of what (0 broadleaf, 1 conifers, 2 mixed, 3 fruit trees, 4 shrubs) */
  int density = 1;
  int mix = 2;
  /** copies along a line: how far apart (m); rows: how many each way */
  double spacing = 20;
  int columns = 2;
  int rows = 2;
  /** the list of things here: the kind shown ('' every kind) */
  std::string listKind;
  /** the list shows what is hidden for now instead of what stands here */
  bool listHidden = false;
  /** the copy to be put down is turned by so much (degrees, counter-clockwise seen from above) */
  double pasteTurn = 0;
  /** the line tool along the road: on which side (0 this, 1 the other, 2 both in turn; -1: a straight line to the tap) */
  int roadSide = -1;
  /** road paint is taken away within so many metres of the place tapped */
  double paintRadius = 3;
  /** (B1) a new house: the corners tapped so far (x, z, …), its storeys and its roof ('flat' | 'gable' | 'hip') */
  std::vector<double> house;
  int houseStoreys = 2;
  std::string houseRoof = "gable";
  // --- lane B (B2, 2.4.0): the wall view ---
  /** the wall of the selected building shown flat (its first corner's place; -1: none chosen yet – the first) */
  long wall = -1;
  /** what a tap on the wall view does: 'window' | 'door' | 'balcony' | 'shop' | 'erase' */
  std::string wallBrush = "window";
  /** (v24-fix3) the drawing's size: a factor on its smallest scale (ed-wallview: 18 px a metre), and how far it is
   *  scrolled sideways (kept over the redraws a tap makes; for the wall `wallScrollOf`) */
  double wallZoom = 1;
  double wallScroll = 0;
  /** (… and upwards: -1 at its foot) */
  double wallScrollY = -1;
  long wallScrollOf = -1;
  // --- lane F (B5): the area tool fills with more than trees ---
  /** what an outline drawn with the area tool is filled with: 'tree' (a wood: `density`, `mix`), 'object:<kind>', 'parked', 'copy' (what was copied) */
  std::string fillWhat = "tree";
  /** … how far apart (m), how far off its point each lies (0 none, 1 a little, 2 much), in rows (else scattered), the rows turned (degrees) */
  double fillSpacing = 6;
  int fillJitter = 0;
  bool fillRows = true;
  double fillTurn = 0;
  // --- 2.6 lane p: a box or lasso takes the buildings and the patches' collision shapes too (editor/tools/group.h) ---
  bool boxSolids = false;
  // --- 2.6 lane p: end ---
  // --- lane F (B3, B5): what others add to these screens ---
  /** more tiles of "Add" (collision shapes, stamps) */
  std::function<void(const dom::El& grid)> addMore;
  /** more of the inspector of several things (collision, mirror, a stamp, a facade) */
  std::function<void(const dom::El& inspector, const std::vector<Thing>& things)> manyMore;
  /** more of what can be done with one placed thing */
  std::function<void(const dom::El& inspector)> oneMore;
  // --- lane F: end ---
  // --- 2.6 lane g: "Fill an area" with random things of a set (`fillWhat` 'set' – ui/editor/scatter.h) ---
  /** what the tool's panel shows of the set (null: "Random from a set" is not offered) */
  std::function<void(const dom::El& panel)> setPanel;
  /** an outline was drawn: filled (false: nothing came of it – said in the hint line) */
  std::function<bool(const std::vector<double>& outline)> setFill;
  // --- 2.6 lane g: end ---

  void arm(const std::string& which);
  /** does a finger on the picture draw (a box, a lasso, an outline) / does a tap say a place? */
  bool draws() const { return tool == "box" || tool == "lasso" || tool == "forest"; }
  bool places() const { return tool == "line" || tool == "paste" || tool == "corner" || tool == "door" || tool == "balcony" || tool == "shop" || tool == "house" || tool == "wall" || tool.rfind("b26:", 0) == 0 /* --- 2.6 lane b: the building inspector's tools (ui/editor/building.h) --- */; }
  /** the words under the bar while a tool is armed ('' none) */
  std::string hint() const;

  void drawAdd(const dom::El& panel);
  void drawSelect(const dom::El& panel);
  void drawList(const dom::El& panel);
  /** the inspector of several things (the whole sheet) */
  void drawMany(const dom::El& inspector);
  /** what can be done with one placed thing beside moving and deleting it: copy, repeat, like it, hide */
  void drawOne(const dom::El& inspector);
  /** a building of the map / the paint of the road that is selected: hide for now, delete */
  void drawBaked(const dom::El& inspector);
  /** the list of what is hidden for now: go there, bring back, delete for good; bring back all */
  void drawHidden(const dom::El& panel);
  /** the settings of the armed tool (a wood's density and kinds, the spacing of a line), under the bar */
  void drawTool(const dom::El& panel);

  // the fingers (page coordinates)
  /** the finger went from where it came down (x0, y0) to here */
  void dragTo(double x0, double y0, double cx, double cy);
  void dragEnd(bool cancelled);
  /** a tap on the picture while a tool that places is armed */
  void tapAt(double cx, double cy);
  /** every picture: the marks of the other selected things */
  void frame(Camera& cam);

  /** a point of the world on the page (false: behind the camera) */
  bool project(double x, double y, double z, double& cx, double& cy) const;
  /** where a point of the page meets the ground */
  bool ground(double cx, double cy, std::array<double, 3>& out) const;

 private:
  Shell& shell_;
  /** the path of the finger, on the page */
  std::vector<std::array<double, 2>> path_;
  dom::El trace_;
  std::vector<dom::El> marks_;
  /** (B1) the new house's corners and sides on the picture */
  dom::El houseTrace_;

  void drawTrace();
  void drawHouse();
  void finishDrag();
  dom::El stepper(const std::string& label, const std::string& value, std::function<void(int)> by);
};

}  // namespace fs::ed
