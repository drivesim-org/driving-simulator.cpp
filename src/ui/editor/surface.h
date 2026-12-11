// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 5): the "Surface" rows of the inspector and the tool that puts a picture on what is tapped –
 * the screen of editor/tools/surface.h.
 *
 *  - **Inspector** of a road, a junction, an area, a thing drawn with an imported model: a box "Surface" with one row
 *    per part (carriageway, pavements, kerbs, verges, everything; the ground inside an area; a model's materials) –
 *    the picture that lies there or "Choose a picture" (the library opens: Mine, Poly Haven, or a pasted link; the
 *    picture taken there comes back here), and for a picture that lies there: how many metres one picture covers
 *    (− / +), its turn, away with it.
 *  - **The tool** (a card's "Put on a surface", or a picture that a pasted link brought): with something selected
 *    that has surfaces, a bar offers its parts; else "tap a road, a junction, an area or the ground" – a tap on a
 *    road gives its carriageway the picture, on a building its walls, on the bare ground a square of it (an area that
 *    can be reshaped like any area).
 */
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "editor/editor.h"
#include "core/task.h"
#include "editor/tools/polyhaven.h"
#include "editor/tools/surface.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

// --- 2.6 fix ---
/**
 * Is a picture of the library for this kind of surface?  `words` as Quick look asks Poly Haven for a part ("asphalt"
 * a carriageway, "pavement", "concrete" kerbs, "grass" / "ground", "wall", "roof"): one of the Poly Haven look's
 * textures by what its table uses it for, another by the words of its name and source (asphalt, paving … for a road,
 * plaster, brick, wood … for walls, roof, slate … for roofs, grass, soil … for the ground); one whose name says
 * nothing of the kind is offered for anything.
 */
bool textureFits(const patch::AssetMeta& m, const std::string& words);
// --- 2.6 fix: end ---

class AssetsUi;

struct SurfaceHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  std::function<void(const std::string& words)> say;
  /** the library, to choose a picture from */
  AssetsUi* assets = nullptr;
  /** is this a phone (the smaller imports)? null: no */
  std::function<bool()> phone;
  /** the view locked or free again (Quick look: the camera stays) */
  std::function<void(bool locked)> lockView;
};

class SurfaceUi {
 public:
  explicit SurfaceUi(SurfaceHost host);

  /** the tool that takes the next tap: '' none | 'put' (the picture `asset` goes onto what is tapped) */
  std::string tool;
  std::string asset;
  /** the side of the square a tap on the bare ground (or a patch piece) makes (metres; down to 0.10 m = 10 cm) */
  double square = 12;
  /** (2.8.0) drop a draped texture piece anywhere (even on roads/pavements) instead of retexturing the whole road */
  bool patchMode = false;
  /** (2.8.0) random sub-crop UV offset [0..1) inside the texture on each dropped patch */
  bool randomCrop = true;
  /** (2.8.0) how many distinct random-crop pieces to scatter on one tap (1, 3, 5, 8) */
  int patchCount = 1;
  uint32_t cropSeq = 1;

  /** under the inspector of one thing: its surfaces */
  void extra(const dom::El& into, const Thing& thing);
  /** a picture is to be put somewhere: the tool armed (the bar offers the selection's parts) */
  void put(const std::string& asset);
  /** a tap while the tool is armed (true: taken) */
  bool tapped(double x, double y, double z);
  void toolBar(const dom::El& into);
  void cancel();
  /** a part's name on the screen ("Carriageway"; a model's material by its own name) */
  std::string partName(const std::string& part) const;

  // --- 2.6 lane t (request 16): "Quick look" – the camera stays, one thing after another is tapped and given its look ---
  /**
   * The mode: while on, the bar at the screen's edge shows – for whatever was tapped last (the shell selects it as
   * always; nothing moves the camera) – what of it can be dressed (a house: walls, roof; a road: carriageway,
   * pavements, kerbs, verges; an area: its ground; a tree or a thing: its model) and a strip of choices: the last
   * used, the library's, the favourites of Poly Haven and what Poly Haven has for that kind of surface.  One tap on a
   * choice puts it on (a Poly Haven one is fetched, kept with its licence and put on); "All like this" does the
   * same for the whole street, the houses nearby, every thing of that kind; "Undo" takes the last one back.
   */
  bool dress = false;
  /** the camera is held while the mode is on (no drag, pinch or wheel moves it) – "Unlock camera" in the bar lets it go */
  bool dressLock = true;
  void setDressLock(bool locked);
  /** the part chosen per kind of thing ("building" → "walls" …) */
  std::unordered_map<std::string, std::string> dressPart;
  /** Poly Haven's offers per kind of surface (asked for once each), and which are being asked for */
  std::unordered_map<std::string, std::vector<PolyHit>> dressHits;
  std::string dressBusy;
  std::string dressStatus;
  /** how many steps the last choice made (what "Undo" takes back) */
  int dressSteps = 0;
  void setDress(bool on);
  /** the parts of a thing in this mode ('walls', 'roof', a surface's part, 'model') */
  std::vector<std::string> dressParts(const Thing& thing) const;
  /** what Poly Haven is asked for a part: its kind ('textures' | 'models') and the words */
  std::pair<std::string, std::string> dressQuery(const Thing& thing, const std::string& part) const;
  /** A choice put on a thing's part: an asset of the library (true: done; the steps it made counted). */
  bool dressApply(const Thing& thing, const std::string& part, const std::string& asset);
  /**
   * … on every thing like it: the street of a road; the houses of the loaded tiles with the same kind of wall (for
   * the walls: the map's style of them – house, commercial, brick …) or the same kind of roof (for the roof: its form
   * and covering) within 300 m; every thing of its kind in the loaded tiles.  How many got it.
   */
  int dressAll(const Thing& thing, const std::string& part, const std::string& asset);
  /** One of Poly Haven's fetched, kept and put on (`all`: on every thing like it). */
  Task<void> dressImport(Thing thing, std::string part, std::string type, std::string slug, bool all);
  /** Poly Haven's offers for a part asked for (once per kind of surface). */
  Task<void> dressOffers(std::string type, std::string words);
  /** the assets last put on something, the newest first (kept on the device) */
  std::vector<std::string> dressRecent() const;
  /** the asset last put on something through this mode ('' none): what "All like this" spreads */
  std::string dressLast;
  // --- lane t: end ---

 private:
  SurfaceHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
  void done(bool ok, const std::string& part);
  void dressBar(const dom::El& into);
  void remember(const std::string& asset);
  // --- 2.6 fix: the status line said of the thing it is of; the small pictures made where missing ---
  static std::string dressKey(const std::optional<Thing>& thing);
  std::string dressFor_;
  std::vector<std::string> thumbing_;
  Task<void> thumbThen(std::string id);
  // --- 2.6 fix: end ---
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace fs::ed
