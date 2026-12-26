// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The picture from the air in the editor (docs/EDITOR.md 4.12; lane C, S6): the world seen from
 * above, compared with an aerial photograph of the same place.
 *
 * Where the picture comes from:
 *   'open'  the game's own layer (reality/aerial.h, docs/AERIAL.md): the open orthophotos of the German
 *           states' surveys, each with its licence, and Sentinel-2 where no state has any;
 *   'own'   the player's own service – a WMS that speaks EPSG:25832, or tiles by {z}/{x}/{y} (Web
 *           Mercator) –, its address (with a key, if it needs one) kept on this device only;
 *   'file'  a picture file of the player's (JPEG, PNG), placed by its world file (.jgw/.pgw, in
 *           ETRS89 / UTM 32N) or by two places tapped in the picture and in the world.
 *
 * How it is shown, in the view from above (where a picture lies true to scale): over the world with
 * an opacity (a slider), beside it (a divider that can be dragged), or alone until a button is held
 * ("blink").  It is a layer of the page over the game's picture, drawn for the place the view looks
 * at – flat: on hilly ground, and for what stands high, it is a metre or two off towards the edge of
 * the screen (the true drape onto the terrain is the design's next stage).
 *
 * What is made while the picture is shown is traced from it: `tracing()` names the source, its
 * licence and whether map data may be derived from it – the editor writes that into the patch
 * (`sources`, and `src` of every operation), so that the map's admin can decide.
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "editor/camera.h"
#include "editor/editor.h"
#include "engine/engine.h"
#include "i18n/index.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/plat.h"
#include "reality/aerial.h"
#include "reality/aerialdrape.h"  // (2.6.x lane editor)
#include "ui/editor/shell.h"  // (2.6 lane x: ShellOutline)

namespace fs::ed {

inline constexpr const char* AERIAL_KEY = "fahrsim2.editor.aerial";

/** What the player chose, kept on the device (never in a patch). */
struct AerialPrefs {
  /** 'open' | 'own' | 'file' */
  std::string source = "open";
  /** the player's own service: its address (a WMS's base, or tiles with {z}, {x}, {y}), a WMS's layer, what it is called and its licence */
  std::string address;
  std::string layer;
  std::string name;
  std::string licence;
  /** may map data be derived from the player's own service: -1 not said, 0 no, 1 yes */
  int derive = -1;
  /** 'over' | 'swipe' | 'blink'; how strong the picture is over the world (0.1 … 1); where the divider stands (0 … 1 of the width) */
  std::string mode = "over";
  double opacity = 0.6;
  double swipe = 0.5;
  // --- 2.6 lane x ---
  /** the frame the player's WMS is asked in: 'EPSG:25832' (the map's) | 'EPSG:3857' (Web Mercator) | 'EPSG:4326' (latitude, longitude) */
  std::string crs = "EPSG:25832";
  /** the world's outlines (buildings, kerbs) drawn over the picture */
  bool outlines = true;
  /** the player's picture file kept on the device (its bytes: AERIAL_PICTURE_BLOB): its name, how it lies, may map data be derived from it */
  std::string file;
  std::optional<std::array<double, 6>> fileFit;
  int fileDerive = -1;
  // --- 2.6 lane x: end ---

  std::string toText() const;
  static AerialPrefs fromText(const std::string& text);
};

/** Is it an address the own service can be asked at: http(s), and for tiles all of {z}, {x} and {y}? */
bool aerialAddressOk(const std::string& address);
/** Is the address one of tiles ({z}/{x}/{y}), not a WMS? */
bool aerialAddressTiles(const std::string& address);

// --- 2.6 lane x: other services – WMTS capabilities, a WMS in another frame, the open services of the neighbouring countries ---
/** where the player's picture file is kept between visits (plat::blobs) */
inline constexpr const char* AERIAL_PICTURE_BLOB = "ed/aerial/picture";
/** a layer a WMTS offers in Web Mercator: its id, its title, its tiles as an address with {z}, {x} and {y} */
struct WmtsLayer {
  std::string id;
  std::string title;
  std::string tiles;
};
/** The layers of a WMTS's capabilities (GetCapabilities, XML) that can be shown: those with a tile matrix set in Web Mercator (EPSG:3857 / GoogleMapsCompatible). */
std::vector<WmtsLayer> parseWmtsCapabilities(const std::string& xml);
/** Is it the address of a WMTS's capabilities ("…WMTSCapabilities.xml", "SERVICE=WMTS")? */
bool wmtsAddress(const std::string& address);
/** A WMS asked in another frame than the map's, as an address of tiles ({bbox} – EPSG:3857, {bbox4326} – EPSG:4326, WMS 1.3.0's axis order). */
std::string wmsTiles(const std::string& base, const std::string& layer, const std::string& crs);
/** an open service of orthophotos of a neighbouring country (tiles in Web Mercator) */
struct AerialAbroad {
  /** ISO 3166-1 */
  std::string country;
  std::string name;
  std::string address;
  std::string licence;
};
const std::vector<AerialAbroad>& AERIAL_ABROAD();
// --- 2.6 lane x: end ---

/** The numbers of a world file (six lines: A, D, B, E, C, F); none: it is not one. */
std::optional<std::array<double, 6>> parseWorldFile(const std::string& text);

/**
 * A picture laid into the world: pixel (px, py) is at x = m[0]·px + m[1]·py + m[2], z = m[3]·px + m[4]·py + m[5].
 */
using PictureFit = std::array<double, 6>;
/** … by a world file in UTM 32N, the world's origin given. */
PictureFit fitFromWorldFile(const std::array<double, 6>& w, double originE, double originN);
/** … moved, turned and scaled so that the place a1 comes to lie at a2 and b1 at b2 (world metres; none: a1 and b1 are one place). */
std::optional<PictureFit> refit(const PictureFit& fit, const std::array<double, 2>& a1, const std::array<double, 2>& a2, const std::array<double, 2>& b1, const std::array<double, 2>& b2);

struct AerialHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  /** the editor's screen (the layer is put under everything else of it) and the game's picture it lies over */
  dom::El root;
  /** an element of the screen that takes no fingers and lies over the layer that does: the divider and the credits go under it (none: on top) */
  dom::El above;
  dom::El ui;
  dom::El canvas;
  /** the view: where it looks, how it is turned, whether it is the one from above */
  std::function<const EditCamera*()> view;
  std::function<void(bool top)> setTop;
  /** metres a pixel of the page is on the ground where the view looks */
  std::function<double()> metresPerPixel;
  /** the world's origin in UTM 32N (the map's meta) */
  std::function<std::array<double, 2>()> origin;
  /** how a picture of a service is fetched (null: as the maps do – reality/aerial.h; a test hands its own) */
  std::function<Task<Image>(std::string url)> load;
  /** a file of the player's (null: plat::pickFile) */
  std::function<Task<std::optional<plat::PickedFile>>(std::string accept)> pick;
  // --- 2.6.x lane editor: the picture laid onto the ground – the scene it hangs in, the ground's height (NaN: not loaded) ---
  std::shared_ptr<Object3D> scene;
  std::function<double(double x, double z)> heightAt;
  // --- 2.6.x lane editor: end ---
};

class AerialPanel {
 public:
  explicit AerialPanel(AerialHost host);
  ~AerialPanel();
  AerialPanel(const AerialPanel&) = delete;
  AerialPanel& operator=(const AerialPanel&) = delete;

  /** the picture is shown (off whenever the editor is opened: the player switches it on) */
  bool on = false;
  AerialPrefs prefs;
  /** "blink": the button is held – the world alone */
  bool held = false;
  /** the player's picture file: its name, how it lies in the world (none: no picture yet) */
  std::string fileName;
  std::optional<PictureFit> fit;
  int fileDerive = -1;
  std::string message;

  void setOn(bool now);
  /** The panel "Picture from the air". */
  void panel(const dom::El& into);
  /** Every picture: the layer put where the view looks (hidden while the view is not from above). */
  void frame(Camera& cam);
  /** The editor is left. */
  void close();

  /** "Fit by two points": the taps are, in turn, a place in the picture and where it is in the world – twice. */
  bool fitting = false;
  std::vector<double> fitTaps;
  void beginFit();
  void cancelFit();
  bool tapped(double x, double y, double z);
  void toolBar(const dom::El& into);

  // --- 2.6 lane x ---
  /** The world's outlines over the picture: buildings and the kerbs of the roads round the place looked at (none while it is off). */
  std::vector<ShellOutline> outlines() const;
  /** The layers of a WMTS asked for (its capabilities): read, and the one chosen taken as the own service's tiles. */
  std::vector<WmtsLayer> wmtsLayers;
  Task<bool> readWmts();
  void takeWmts(const WmtsLayer& layer);
  /** One of the neighbouring countries' open services taken as the own service. */
  void takeAbroad(const AerialAbroad& a);
  /** The kept picture file read back (at the start of a visit); forgotten. */
  Task<bool> restorePicture();
  void forgetPicture();
  // --- 2.6 lane x: end ---

  // --- 2.6.x lane editor: the mode "ground" – the picture draped onto the terrain, seen from any view ---
  /** the grid on the ground (null until the mode is first used) */
  AerialDrape* drape() const { return drape_.get(); }
  // --- 2.6.x lane editor: end ---

  /** What changes made now are traced from (empty: no picture is shown). */
  std::vector<TraceSource> tracing() const;
  /** The credits of what is on the screen. */
  std::string credits() const { return credit_; }

  /** Where a place of the world lies on the page by the layer's own reckoning (for the tests: the camera's must agree). */
  std::array<double, 2> pageOf(double x, double z) const;
  /** A picture file taken (its bytes) / its world file; false and `message`: not usable. */
  Task<bool> takePicture(plat::PickedFile file);
  bool takeWorldFile(const std::string& text);

  // (the elements, for the tests)
  dom::El layer, picture, divider, creditEl;
  /** (first look) "alone": the button on the picture that shows the world alone while it is held */
  dom::El holdEl;

 private:
  const AerialHost host;
  std::unique_ptr<AerialCache> cache_;
  AerialSource own_;
  Image image_;
  bool dirty_ = true;
  std::string drawn_;
  std::string credit_;
  /** the last picture's reckoning: the middle, CSS pixels per metre, the page's place of the picture's middle */
  double cx_ = 0, cz_ = 0, scale_ = 0, midX_ = 0, midY_ = 0;
  /** … and how its pixels lie on the page (a turn, nearly: the columns of a 2 × 2 matrix) */
  std::array<double, 4> m_{1, 0, 0, 1};
  bool dragging_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  // --- 2.6.x lane editor ---
  std::unique_ptr<AerialDrape> drape_;
  /** the square the drape covers (its middle, its side) and when it was laid with ground missing (-1: complete) */
  double dropSide_ = 0;
  double dropAgainAt_ = -1;
  void frameGround(const EditCamera& view);
  void hideGround();
  // --- 2.6.x lane editor: end ---

  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  void save() const;
  void newCache();
  void draw(double size, double dpr);
  std::vector<std::string> drawOwn(const Ctx2D& g, const AerialView& v);
  void drawFile(const Ctx2D& g, const AerialView& v);
  Task<void> pickPicture();
  Task<void> pickWorldFile();
};

}  // namespace fs::ed
