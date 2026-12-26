// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/reality.ts @ v1.7.7
/**
 * The reality view: "what does this place really look like?"
 *
 * Shows real street-level pictures of where the car is – the player's own
 * files (360° panoramas saved with a street-view download tool, photos) and,
 * if switched on, pictures from Panoramax, KartaView and Mapillary – plus
 * links that open the same place on the web sites of the imagery services.
 *
 * (The port's: own pictures are chosen with the device's file dialog – files or a folder – as in the original;
 * 2.4, lane p: or dropped onto the panel, which only a desktop browser can – plat::dropFiles.)
 */
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "core/task.h"
#include "engine/renderer.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/plat.h"
#include "reality/local.h"
#include "reality/providers.h"
#include "reality/types.h"
#include "reality/panorama.h"

namespace fs {

struct RealityPlace {
  double lat = 0;
  double lon = 0;
  /** compass direction the car faces, degrees */
  double heading = 0;
  /** street name, may be empty */
  std::string name;
};

struct RealityHost {
  Settings* settings = nullptr;
  std::function<void()> saveSettings;
  std::function<void()> close;
  /** can this position be meant (is it on the map)? */
  std::function<bool(double lat, double lon)> plausible;
  /** widest texture the graphics chip takes */
  int maxTexture = 4096;
  /** the map with aerial photographs, close up on where the car is */
  std::function<void()> openAerial;
  /** pictures of other sources near a place – the players' photos on a server (net/online.ts); null: none */
  std::function<Task<std::vector<StreetImage>>(double lat, double lon)> extraImages;
  /** (the port's: for tests) how the services are asked – null: plat::fetch */
  std::function<Task<plat::Response>(plat::Request)> fetch;
};

class RealityPanel {
 public:
  PanoramaView pano;

  RealityPanel(dom::El root, RealityHost host);
  ~RealityPanel();

  bool isOpen() const { return static_cast<bool>(node_); }

  void open(const RealityPlace& place);
  void close();

  /**
   * Draw the panorama, if one is showing.  (While the panel is open the world
   * is hidden behind it and need not be drawn at all.)
   */
  void render(Renderer& renderer, const dom::El& canvas);

  /** Take over pictures (and the lists lying next to them) from the player's machine. Nothing is uploaded. */
  Task<void> importFiles(std::vector<plat::ChosenFile> files);

  /** For the automated check of the page: what is showing right now (a JSON object). */
  Json debugInfo() const;

  // (the port's: what a test looks at)
  const std::vector<StreetImagePtr>& ownImages() const { return own_; }
  StreetImagePtr currentImage() const { return current_; }
  const dom::El& node() const { return node_; }

 private:
  dom::El root_;
  RealityHost host_;
  dom::El node_;
  dom::El view_, photo_, message_, caption_, thumbs_, noteNode_;
  std::map<std::string, dom::El> statusNodes_;
  RealityPlace place_;
  /** a number of its own for every opening (the original compares the place object) */
  int placeId_ = 0;
  /** what each service answered for the current place */
  std::map<std::string, std::vector<StreetImagePtr>> found_;
  std::map<std::string, std::string> status_;
  std::map<std::string, std::vector<StreetImagePtr>> cache_;
  /** the player's own pictures; kept while the page is open */
  std::vector<StreetImagePtr> own_;
  /** the own pictures' names (the original's `files`) */
  std::set<std::string> files_;
  std::map<std::string, std::shared_ptr<Task<std::string>>> thumbJobs_;
  bool hostedLoaded_ = false;
  StreetImagePtr current_;
  struct Zoom {
    double k = 1, x = 0, y = 0;
  } zoom_;
  double radius_ = 0;
  std::string note_;
  /** the player chose a picture: no more switching to a better match on our own */
  bool picked_ = false;
  double openedAt_ = 0;
  /** the panorama is shown (the original's class 'pano' of the view) */
  bool panoShown_ = false;
  /** 2.4 (lane p): the panel is still there (a drop awaited after it went does nothing) */
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  std::string t(const std::string& key, const TrParams& p = {}) const;
  std::string token() const;
  void build();
  dom::El sourceRow(const std::string& s);
  std::string cacheKey(const std::string& s, double radius) const;
  void cacheDrop(const std::string& s);
  Task<void> search(std::string s);
  Task<void> loadExtra(RealityPlace place, int id);
  Task<void> loadHosted();
  Task<void> pickAndImport(bool folder);
  /** 2.4 (lane p): the files dropped onto the panel `node`, taken over as chosen ones, while it is open */
  Task<void> takeDrops(dom::El node, std::shared_ptr<bool> alive);
  std::shared_ptr<Task<std::string>> ownThumb(StreetImagePtr img);
  std::vector<StreetImagePtr> all() const;
  void refresh();
  dom::El thumbButton(const StreetImagePtr& image, const std::string& distance);
  void showEmpty();
  void select(StreetImagePtr image);
  Task<void> showPano(StreetImagePtr image);
  void refreshMarks();
  void showFlat(const StreetImagePtr& image);
  void setCaption(const StreetImagePtr& image);
  void applyZoom();
  void bindView();
};

}  // namespace fs
