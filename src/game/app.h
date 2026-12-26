// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What every picture needs: the renderer, the scene, the camera, the sky – and
 * the map that is open (the road network around the player, its tiles).
 *
 * Origin: src/game/app.ts @ v1.7.7
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "core/task.h"
#include "engine/engine.h"
#include "engine/lighting_gi.h"
#include "engine/renderer.h"
#include "platform/dom.h"
#include "engine/sky.h"
#include "patch/apply.h"
#include "render/tiles.h"
#include "world/loader.h"
#include "world/mapsource.h"
#include "world/regions.h"
#include "spatial/regiontiles.h"
#include "world/world.h"

namespace fs {

class App {
 public:
  /** the canvas of the page the picture is drawn on */
  const dom::El canvas;
  Renderer renderer;
  LightingGiPipeline lightingGi;
  const std::shared_ptr<Scene> scene = make<Scene>();
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 1, 0.08, 4500);
  Sky sky;
  std::shared_ptr<MapLoader> map;
  World* world = nullptr;
  std::unique_ptr<TileManager> tiles;
  /** 2.2: the editor's patches applied to the map as it loads (patch/apply.h) */
  std::shared_ptr<patch::PatchSet> patches;
  /** 2.2: asked once a map is opened, before its listed patches are read: the player's own patches are put into the set here */
  std::function<void(MapLoader& map, patch::PatchSet& set)> ownPatches;
  /** where the map's files are (ends in "map/") */
  std::string baseUrl;
  double pixelRatioCap = 1.5;
  /** fraction of the screen's pixels that is drawn (below 1: a softer picture that costs less) */
  double renderScale = 1;

  explicit App(const dom::El& canvasElement);
  ~App();

  /**
   * Open the map: its index and the first piece of the road network; `onProgress` names what
   * is being fetched.  `region`: a region of the regions' index (world/regions.h) to open in
   * place of the site's own map – its index and network come from the map-assets of the
   * original repository, its tiles one by one out of the parts there (world/regiontiles.h).
   * (1.7.7 hands in a LoadedRegion with a source and keeps a PartCache beside it; here the
   * region itself is enough.)
   */
  Task<void> loadWorld(std::function<void(std::string)> onProgress = nullptr, std::optional<Region> region = std::nullopt);
  /**
   * (the port's, 2.2) The site's map/map.json may point elsewhere instead of being a map – `{"base": "<address>"}`:
   * the map's files are then read from there (drivesim.org serves no map of its own; its map.json names the one on
   * GitHub).  Asked once, by loadWorld; `baseUrl` follows the pointer.  A real map's map.json (one with "meta") is
   * kept for its first read, so it is not fetched twice.
   */
  Task<void> followMapPointer();
  /** the region that is open ("": the site's own map; 2.5, lane nm: "new:<id>" a map made in the editor – world/newmap.h) */
  std::string regionId;
  /** non-empty when a requested region failed to open and loadWorld fell back to the site's map */
  std::string regionLoadError;
  /** 2.4 (lane r): the map stored in this device from files to read in place of the site's (settings.mapPack; '' none –
   *  world/mappack.h); asked when loadWorld opens the site's map */
  std::string mapPackId;
  /** the open region's tiles (null: the site's own map) */
  std::shared_ptr<RegionTiles> regionTiles;
  /** Phase 2: unified map asset source (seamless all-Germany MacroWorldManager + Backbone or regional RegionTiles). */
  std::unique_ptr<MapSource> mapSource;
  /** (2.2) followMapPointer asked already; the site's map.json as it was read then, when it was a map */
  bool mapPointerAsked = false;
  std::optional<Bytes> siteMapJson;
  void resize();
  /**
   * The sun's shadows: `mapSize` pixels square (0: none) over `reach` metres around the player.
   */
  void setShadows(int mapSize, double reach);
  void render(const Vector3& focus);
  /**
   * 3.0.0 Sierra Water: optional hook invoked by `render()` right after the
   * main scene pass (used to refresh the planar water reflection target with
   * the freshly rendered shadow map from this frame – zero extra shadow pass
   * and zero feedback loop, with the new reflection visible next frame).
   */
  std::function<void()> onAfterMainRender;

 private:
  int resizeListener_ = 0;
};

}  // namespace fs
