// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The asset library of the editor (docs/EDITOR.md 5.4, slice B4; lane G – the model: editor/tools/asset.h,
 * editor/tools/polyhaven.h, patch/assets.h).  A panel of "More" with three tabs:
 *
 *  - **Mine**: "Import a file" (a model `.glb` / `.gltf`, a picture PNG / JPEG / WebP), the import sheet (its name,
 *    what it is, its licence – CC0, CC BY, CC BY-SA, own work, not free – with author and source, how many metres of
 *    a wall one picture covers), then the cards of the imported assets: a small picture, name, licence; per card what
 *    can be done with it now (put down, on the walls / roof of the selected building, as the model of the selected
 *    things), its licence changed, deleted; and the stamps (lane F) kept on the device;
 *  - **In this patch**: the assets the work in progress uses, whether each goes with the patch (its licence), and
 *    how large the patch's file becomes (a word of warning from 8 MB, refused by the server from 32 MB);
 *  - **Poly Haven**: search their library (models or textures) through their public API, one tap imports an asset at a
 *    phone-friendly size with its licence (CC0) filled in; always a link to polyhaven.com – a file downloaded there
 *    is imported with "Import a file" and recognised.  "Powered by Poly Haven", as their API's terms ask.
 *
 * Beside it: a model put down where one taps next (the tool "place"), and in the inspectors – of a thing: its
 * model, its size, another model; of a building: the pictures on its walls and roof.
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "editor/editor.h"
#include "editor/tools/asset.h"
#include "editor/tools/look.h"
#include "editor/tools/polyhaven.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

struct AssetsHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew */
  std::function<void()> redraw;
  /** words in the hint line */
  std::function<void(const std::string& words)> say;
  /** the panel opened (the library), or shut ('') */
  std::function<void(const std::string& name)> openPanel;
  /** is this a phone (the smaller limits)? null: no */
  std::function<bool()> phone;
  /** a page of the web opened in a new tab */
  std::function<void(const std::string& url)> openLink;
  // --- 2.6 lane t ---
  /** a picture is to be put on a surface: the selection's, or what is tapped next (ui/editor/surface.h) */
  std::function<void(const std::string& asset)> putPicture;
  /** an HDRI as the sky of this editing session (null: the game's own sky again); false: it cannot be shown here */
  std::function<bool(const PolySky* sky)> setSky;
  // --- 2.8.0: Full Poly Haven world mode button + high-quality radius slider in the editor ---
  std::function<bool()> phWorldOn;
  std::function<double()> phWorldRadius;
  std::function<void(bool on, double radius)> setPhWorld;
  // --- lane t: end ---
};

class AssetsUi {
 public:
  explicit AssetsUi(AssetsHost host);

  /** the tab shown: 'mine' | 'patch' | 'polyhaven' | 'limits' (2.6: the limits for imported files, the detailed materials) */
  std::string tab = "mine";
  /** what a card's main button does: '' put the model down | 'model' the selected things' model | 'walls' | 'roof' the selected building's picture | 'pick' (2.6) a picture for whoever asked (`picked`) */
  std::string mode;
  /** the tool that takes the next tap: '' none | 'place' (the model `placing` goes there) */
  std::string tool;
  std::string placing;
  /** the turn and size the next model is put down with (degrees; 1 as imported) */
  double placeTurn = 0;
  double placeSize = 1;
  /** a file read and waiting for its licence (the import sheet), or what went wrong */
  std::optional<Imported> pending;
  /** the licence being changed of one of mine ('' none) */
  std::string relicence;
  /** Poly Haven: what is looked for, the kind ('models' | 'textures'), what was found, busy, the last word */
  std::string query;
  std::string polyType = "models";
  std::vector<PolyHit> hits;
  bool busy = false;
  std::string status;
  /** (tests) the last import finished: its id ('' none) */
  std::string lastKept;
  // --- 2.6 lane t ---
  /** the link field's text; what the asset a link brought is used for once it is kept ('' nothing | 'use': a model is put down, a picture put on a surface) */
  std::string link;
  std::string afterKeep;
  /** a picture is being chosen for somebody (the Surface row): told its id when one is taken */
  std::function<void(const std::string& asset)> picked;
  /** the maps that belong to the picture waiting in the import sheet (its normal and ARM maps) */
  std::vector<Imported> pendingMaps;
  /** Poly Haven: the category ('' all), the order ('popular' | 'new' | 'name'), the page, how many there are, the view ('browse' | 'favs' | 'used'), the categories of the kind shown */
  std::string polyCategory;
  std::string polySort = "popular";
  size_t polyPageNo = 0;
  size_t polyTotal = 0;
  std::string polyView = "browse";
  std::vector<std::pair<std::string, int>> polyCats;
  std::string polyCatsOf;
  /** the resolution of the next imports ('' the device's: 1k on a phone, 2k else | '1k' | '2k' | '4k') */
  std::string polyRes;
  /** the sky of the session is an HDRI's (its name; '' the game's own) */
  std::string skyName;
  // --- lane t: end ---

  /** the panel "Assets" */
  void panel(const dom::El& into);
  /** a tap on the ground while a tool is armed (true: taken) */
  bool tapped(double x, double y, double z);
  /** the armed tool's bar */
  void toolBar(const dom::El& into);
  /** under the inspector of one thing: its model, its size; of a building: its pictures */
  void extra(const dom::El& into, const Thing& thing);
  /** in the inspector of several things: their model */
  void many(const dom::El& into, const std::vector<Thing>& things);
  /** the tile of "Add": a model of the library */
  void addTiles(const dom::El& grid, const std::function<void()>& close);
  void cancel();

  /** "Import a file": a file picked and read into the import sheet */
  Task<void> importFile();
  /** a picked file's bytes read into the import sheet (what importFile does after the pick; tests) */
  Task<void> readFile(std::string name, Bytes bytes);
  /** the import sheet's asset kept in the library (with the licence chosen there); its id ('' not kept – `pending.why` says) */
  std::string keepPending();
  /** Poly Haven: search; import one */
  Task<void> search();
  Task<void> importPoly(std::string slug);
  /** the card's main action for an asset in the current mode (true: done) */
  bool use(const std::string& id);
  // --- 2.6 lane t ---
  /**
   * A pasted link opened: a Poly Haven page – its asset imported (the sheet with its licence filled in; once kept, a
   * model is armed for placing, a picture asks where it goes; an HDRI becomes the session's sky) –, an address of a
   * file – fetched and read into the sheet.  Not a link: said (`status`).
   */
  Task<void> openLink(std::string text);
  /** "Paste": the clipboard's text put into the link field and opened (plat::pasteText; nothing there, or not allowed: said) */
  Task<void> pasteLink();
  /** The library opened to choose a picture for somebody: `then` is told the one taken (a card's "Use here", or the next picture kept). */
  void pick(std::function<void(const std::string& asset)> then);
  /** Poly Haven: the page shown asked anew (category, order, page); everything the search shows imported and kept (up to the device's memory); the categories of the kind */
  Task<void> browse();
  Task<void> importAll();
  Task<void> loadCategories();
  /** the import sheet's "Reduce": its pictures drawn smaller (half their longest side) */
  Task<void> reducePending();
  /** (request 17) the Poly Haven look switched on or off; its missing textures fetched (the progress in `lookStatus`) */
  void setLook(bool on);
  Task<void> fetchLook();
  std::string lookStatus;
  bool lookBusy = false;
  // --- lane t: end ---

 private:
  AssetsHost host;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
  bool phone() const { return host.phone && host.phone(); }
  void tabs(const dom::El& into);
  void minePanel(const dom::El& into);
  void patchPanel(const dom::El& into);
  void polyPanel(const dom::El& into);
  void limitsPanel(const dom::El& into);
  void phWorldBox(const dom::El& into);
  void linkRow(const dom::El& into);
  void afterKept(const std::string& id);
  void sheet(const dom::El& into);
  void licenceRows(const dom::El& into, patch::Licence& l, const std::function<void()>& changed);
  dom::El card(const patch::AssetMeta& m);
  std::string licenceLabel(const patch::Licence& l) const;
  Task<void> makeThumb(std::string id);
};

}  // namespace fs::ed
