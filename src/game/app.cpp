// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/app.ts @ v1.7.7
#include "game/app.h"

#include <cmath>

#include "core/date.h"
#include "core/js.h"
#include "game/clock.h"
#include "patch/attach.h"
#include "platform/plat.h"
#include "sim/signals.h"
#include "spatial/mappack.h"  // 2.4 (lane r)
#include "world/mappart.h"
#include "world/newmap.h"  // 2.5 (lane nm)

namespace fs {

namespace {

/** the share of the traffic lights that are out of order on a day (the original's LIGHTS_OUT) */
const double LIGHTS_OUT = 0.06;

/** `new URLSearchParams(location.search).get(name)` ('' when it is not there; `has` says whether it is) */
std::string searchParam(const std::string& name, bool* has = nullptr) {
  std::string q = plat::locationSearch();
  if (has) *has = false;
  if (!q.empty() && q[0] == '?') q = q.substr(1);
  for (const std::string& part : split(q, "&")) {
    size_t eq = part.find('=');
    std::string k = decodeURIComponent(replaceAll(part.substr(0, eq), "+", " "));
    if (k != name) continue;
    if (has) *has = true;
    return eq == std::string::npos ? "" : decodeURIComponent(replaceAll(part.substr(eq + 1), "+", " "));
  }
  return "";
}

/** (the port's, 2.1.3 / 3.0.0) how long a 150-450 KB road chunk may take before it aborts and retries (well below the 40 s stall watch) */
constexpr double CHUNK_TIMEOUT_MS = 15000;

/** The files of the map the site serves, by their path under `base` (and the map's build once it is known). */
class SiteFiles : public MapFiles {
 public:
  explicit SiteFiles(std::string base) : base_(std::move(base)) {}
  std::string version;
  /** (2.2) map.json as App::followMapPointer read it: handed out at its first read */
  std::optional<Bytes> mapJson;

  Task<std::optional<Bytes>> bytes(std::string path) override {
    if (path == "map.json" && mapJson) {
      std::optional<Bytes> first = std::move(mapJson);
      mapJson.reset();
      co_return first;
    }
    plat::Request req;
    req.url = base_ + path + (version.empty() ? "" : "?v=" + version);
    if (path == "map.json") {
      req.cache = "no-cache";
      req.timeoutMs = 20000;
    }
    const bool isChunk = path.rfind("w/", 0) == 0;
    if (isChunk) req.timeoutMs = CHUNK_TIMEOUT_MS;
    // (the port's, 2.1.3 / 3.0.0: a road chunk whose answer does not come within 15 s aborts cleanly and is retried)
    Task<plat::Response> asked = plat::fetch(std::move(req));
    if (isChunk) asked = plat::within(std::move(asked), CHUNK_TIMEOUT_MS + 500);
    plat::Response res = co_await std::move(asked);
    // (a server that answers every unknown address with its start page: that is "not there")
    if (res.status == 404 || res.contentType.find("text/html") != std::string::npos) co_return std::nullopt;
    if (res.status == 0) throw std::runtime_error(path + ": timeout or network error");
    if (!res.ok()) throw std::runtime_error(path + ": HTTP " + std::to_string(res.status));
    if (plat::isGzip(res.body)) co_return plat::gunzip(res.body);
    co_return std::move(res.body);
  }

 private:
  std::string base_;
};

/**
 * The files of a region: its map.json, road network and network chunks, kept under
 * regions/<id>/ of the map-assets (world/regionfiles.ts' regionFiles over regionFetchSource).
 */
class RegionFiles : public MapFiles {
 public:
  RegionFiles(std::string root, std::string id) : root_(std::move(root)), id_(std::move(id)) {}

  Task<std::optional<Bytes>> bytes(std::string path) override {
    plat::Request req;
    req.url = root_ + std::string(REGIONS_DIR) + "/" + id_ + "/" + path;
    const bool isChunk = path.rfind("w/", 0) == 0;
    if (isChunk) req.timeoutMs = CHUNK_TIMEOUT_MS;
    Task<plat::Response> asked = plat::fetch(std::move(req));
    if (isChunk) asked = plat::within(std::move(asked), CHUNK_TIMEOUT_MS + 500);
    plat::Response res = co_await std::move(asked);
    if (res.status == 0) throw std::runtime_error(path + ": timeout or network error");
    if (!res.ok()) co_return std::nullopt;
    if (plat::isGzip(res.body)) {
      // (a file that only looks like gzip is given as it is, as the original does)
      Bytes plain = plat::gunzip(res.body);
      if (!plain.empty()) co_return plain;
    }
    co_return std::move(res.body);
  }

 private:
  std::string root_, id_;
};

/** 2.4 (lane r): the files of a map stored in this device from files (world/mappack.h) – the site's map as it is there. */
class PackFiles : public MapFiles {
 public:
  explicit PackFiles(std::shared_ptr<MapPack> pack) : pack_(std::move(pack)) {}

  Task<std::optional<Bytes>> bytes(std::string path) override {
    std::optional<Bytes> b = co_await pack_->file(path);
    // (a file the pack has not got is not there – not one of the site's map, which would belong to another map)
    if (!b) co_return std::nullopt;
    if (plat::isGzip(*b)) co_return plat::gunzip(*b);
    co_return std::move(*b);
  }

 private:
  std::shared_ptr<MapPack> pack_;
};

/** "…/tiles/412_398.fsb?v=…" → "412_398" ("" when the address is not a tile's) */
std::string tileKeyOf(const std::string& url) {
  const size_t at = url.rfind("tiles/");
  if (at == std::string::npos) return "";
  const size_t from = at + 6, dot = url.find(".fsb", from);
  return dot == std::string::npos ? "" : url.substr(from, dot - from);
}

}  // namespace

App::App(const dom::El& canvasElement) : canvas(canvasElement) {
  baseUrl = plat::locationBase() + "map/";
  // (the page may say where the map is: the test site takes the 1.7.7 site's – web/index.html, <meta name="fahrsim-map">)
  if (dom::El meta = dom::querySelector("meta[name='fahrsim-map']")) {
    const std::string at = meta.getAttribute("content");
    if (!at.empty()) baseUrl = plat::locationBase() + at;
  }
  renderer.init();
  renderer.toneMapping = true;   // THREE.ACESFilmicToneMapping
  renderer.toneMappingExposure = 0.85;
  renderer.shadowMap.enabled = true;
  // (2.6 lane perf, part C: while the sun's shadow camera stands still, its map is drawn every second picture – render/renderer.h)
  renderer.shadowMap.every = 2;
  scene->fog = sky.fog;
  scene->add(sky.dome, sky.sun, sky.sun->target, sky.hemi);
  resize();
  resizeListener_ = dom::window().on("resize", [this] { resize(); });
}

App::~App() { dom::window().off("resize", resizeListener_); }

Task<void> App::followMapPointer() {
  if (mapPointerAsked) co_return;
  mapPointerAsked = true;
  plat::Request req;
  req.url = baseUrl + "map.json";
  req.cache = "no-cache";
  plat::Response res = co_await plat::within(plat::fetch(std::move(req)), CHUNK_TIMEOUT_MS);
  // (not there, or a server's start page: the map is looked for as before)
  if (!res.ok() || res.contentType.find("text/html") != std::string::npos) co_return;
  Bytes body = plat::isGzip(res.body) ? plat::gunzip(res.body) : std::move(res.body);
  Json j;
  if (body.size() < 16384 && Json::parse(std::string_view(reinterpret_cast<const char*>(body.data()), body.size()), j) && j.isObject() &&
      j.at("base").isString() && !j.at("meta").isObject()) {
    std::string to = j.at("base").str;
    if (!to.empty()) {
      if (to.back() != '/') to += '/';
      baseUrl = to.find("://") != std::string::npos ? to : baseUrl + to;
      plat::log("[map] the site's map.json points to " + baseUrl);
      co_return;
    }
  }
  siteMapJson = std::move(body);
}

Task<void> App::loadWorld(std::function<void(std::string)> onProgress, std::optional<Region> region) {
  if (onProgress) onProgress("world");
  co_await followMapPointer();
  // a few traffic lights are out of order every day (others each day); ?lightsout=0…1 sets the share
  bool asked = false;
  const double share0 = jsNumber(searchParam("lightsout", &asked));
  const double share = asked && std::isfinite(share0) ? std::max(0.0, std::min(1.0, share0)) : LIGHTS_OUT;
  // (2.3, T1: which of the map's parts – world/mappart.h; ?part=base none, ?part=N that one, else the newest modified)
  setPartChoice(searchParam("part"));
  const DateFields today = plat::localFields(plat::dateMs());
  const int day = today.year * 372 + today.month * 31 + today.date;
  WorldOptions options;
  // 2.2 (editor lane C, S4): which lights are out.  The day's lot of 1.7.7 (lightsOutBy(day, share)) was never wired
  // in the port, and stays off unless ?lightsout= asks for a share – but what the world editor says of a controller
  // counts: its own rate (with the original's share as "elsewhere") and the hours it is switched off.
  std::shared_ptr<const World*> loaded = std::make_shared<const World*>(nullptr);
  options.lightsOut = lightsOutWith(
      day, asked ? share : 0, LIGHTS_OUT, [loaded](int i) -> const SignalControllerJson* { return *loaded ? (**loaded).signals[i] : nullptr; },
      [] {
        const DateFields f = plat::localFields(gameClock.ms());
        return f.hours + f.minutes / 60.0;
      });
  // a region chosen (settings: region) comes from map-assets: its own map.json and network.  The
  // world frame stays the shared one every region was built in, so no origin is set here.
  regionId.clear();
  if (region) regionLoadError.clear();
  regionTiles = nullptr;
  mapSource = std::make_unique<MapSource>();
  std::shared_ptr<SiteFiles> site;
  bool fromSeamless = false;
  // --- 2.5 (lane nm – G2): a map made from nothing in the editor, if one is played (world/newmap.h): its files are made
  // here, its patches are kept under its own "region" (new:<id>) – no region, no stored map, not the site's map ---
  std::optional<NewMapSpec> own;
  if (const std::string id = activeNewMap(); !id.empty()) own = newMapById(id);
  if (own) {
    region.reset();
    map = co_await MapLoader::open(newMapFiles(*own), options);
    regionId = newMapRegion(own->id);
  }
  // --- lane nm: end ---
  // Phase 2 Seamless All-Germany: ?world=<url> or seamless region (id == "germany", worldUrl, seamless: true)
  const std::string worldParam = searchParam("world");
  if (!own && (!worldParam.empty() || (region && region->isSeamless()))) {
    const std::string worldUrl = !worldParam.empty() ? worldParam : MapSource::seamlessWorldUrlFor(*region);
    if (co_await mapSource->openSeamlessWorld(worldUrl)) {
      std::string why;
      try {
        map = co_await MapLoader::open(mapSource->mapFiles(), options);
      } catch (const std::exception& e) {
        why = e.what();
      }
      if (why.empty() && map) {
        fromSeamless = true;
        regionId = region ? region->id : "germany";
        if (region) {
          for (const MapPatchJson& p : region->patches) map->world.json.patches.push_back(p);
        }
      } else {
        map = nullptr;
        mapSource->setMacroWorld(nullptr);
        plat::warn("[seamless] " + worldUrl + ": map could not be opened (" + why + "): falling back");
      }
    } else {
      plat::warn("[seamless] " + worldUrl + ": manifest could not be read: falling back");
    }
  }
  if (!own && !fromSeamless && region && !region->isSeamless()) {
    // 2.0: its tiles are fetched one at a time out of the parts (1.7.7 downloads whole parts)
    auto parts = std::make_shared<RegionTiles>(plat::locationBase() + "parts/", MAP_ASSETS_URL);
    // (a few regions' index names the wrong parts: parts/regions.json says which really hold their tiles –
    // tools/build-region-parts.mjs)
    std::vector<std::string> partFiles = region->tiles;
    {
      plat::Response fixes = co_await plat::fetch(plat::locationBase() + "parts/regions.json");
      if (fixes.ok()) {
        // (no correction for it, or none readable: the index's own list)
        Json j;
        if (Json::parse(fixes.text(), j) && j.isObject()) {
          const Json& f = j.at("fixes").at(region->id);
          if (f.isArray() && !f.array.empty()) {
            partFiles.clear();
            for (const Json& p : f.array) partFiles.push_back(p.str);
          }
        }
      }
    }
    if (co_await parts->open(partFiles)) {
      // (the region's own index or network unreadable – offline, a file missing: the site's map, as when its parts are)
      std::string why;
      try {
        map = co_await MapLoader::open(std::make_shared<RegionFiles>(MAP_ASSETS_URL, region->id), options);
      } catch (const std::exception& e) {
        why = e.what();
      }
      if (why.empty() && map) {
        regionTiles = parts;
        mapSource->setRegionTiles(parts);
        regionId = region->id;
        // (2.2, editor lane C: the patches the region's entry in regions.json lists apply after its map's own)
        for (const MapPatchJson& p : region->patches) map->world.json.patches.push_back(p);
      } else {
        map = nullptr;
        const std::string label = region->name.empty() ? region->id : (region->name + " (" + region->id + ")");
        regionLoadError = label + ": " + (why.empty() ? "map could not be opened" : why);
        plat::warn("[region] " + region->id + ": its map could not be opened (" + why + "): the site's map is loaded");
      }
    } else {
      const std::string label = region->name.empty() ? region->id : (region->name + " (" + region->id + ")");
      regionLoadError = label + ": tile index could not be read";
      plat::warn("[region] " + region->id + ": the index of its tiles could not be read: the site's map is loaded");
    }
  }
  // 2.4 (lane r): a map stored in this device from files, if one is chosen: its files then come from there (world/mappack.h)
  bool fromPack = false;
  if (!own && !fromSeamless && !regionTiles && !mapPackId.empty()) fromPack = co_await useMapPack(mapPackId, baseUrl);
  if (own || fromSeamless) {
    // (opened above)
  } else if (fromPack) map = co_await MapLoader::open(std::make_shared<PackFiles>(activeMapPack()), options);
  else if (!regionTiles) {
    site = std::make_shared<SiteFiles>(baseUrl);
    site->mapJson = std::move(siteMapJson);
    siteMapJson.reset();
    std::exception_ptr siteErr;
    try {
      map = co_await MapLoader::open(site, options);
    } catch (...) {
      siteErr = std::current_exception();
    }
    if (siteErr) {
      // Seamless world.json fallback when no regional map.json exists at baseUrl.
      if (co_await mapSource->openSeamlessWorld(baseUrl + "world.json")) {
        map = co_await MapLoader::open(mapSource->mapFiles(), options);
        fromSeamless = true;
        regionId = "germany";
        site = nullptr;
      } else {
        std::rethrow_exception(siteErr);
      }
    }
  }
  // (a breath for the page between the big steps, so that the loading screen is drawn)
  co_await plat::sleep(0);
  if (site) site->version = map->version;
  world = &map->world;
  *loaded = world;
  // (2.2: the editor's patches – those the map's index lists; the player's own are put into the set before this)
  if (!patches) patches = std::make_shared<patch::PatchSet>();
  // (another map: its own patches, and the player's for it)
  patches->patches.clear();
  if (ownPatches) ownPatches(*map, *patches);
  co_await patch::attach(map, patches);
  // (2.3, T1: the roads a baked part changed or made are, to the route planner, roads a patch changed)
  if (map->part)
    for (const int id : map->part->bake.edges) patches->netTouched.insert(id);
  if (fromSeamless && mapSource && mapSource->isSeamless()) {
    tiles = std::make_unique<TileManager>(mapSource->tileGrid(), mapSource->macroWorld()->baseUrl(), map->version);
  } else {
    tiles = std::make_unique<TileManager>(map->tiles, baseUrl, map->version);
  }
  {
    std::shared_ptr<patch::PatchSet> set = patches;
    tiles->patchTile = [set](UnpackedTile& t) { set->applyTile(t); };
  }
  if (fromSeamless && mapSource && mapSource->isSeamless()) {
    tiles->fetch = mapSource->tileFetcher();
  } else if (regionTiles) {
    // the region's tiles come from its parts; anything else the renderer asks for, from the site
    std::shared_ptr<RegionTiles> parts = regionTiles;
    tiles->fetch = [parts](std::string url) -> Task<plat::Response> {
      const std::string key = tileKeyOf(url);
      if (key.empty()) return plat::fetch(std::move(url));
      return parts->fetch(key);
    };
  }
  // 2.4 (lane r): the tiles of a stored map come from it (a tile it has not got is not there)
  if (fromPack)
    tiles->fetch = [](std::string url) -> Task<plat::Response> {
      plat::Request q;
      q.url = std::move(url);
      return mapFetch(std::move(q));
    };
  // (2.5, lane nm: the ground of a new map is made as its tiles are asked for)
  if (own) {
    const NewMapSpec spec = *own;
    tiles->fetch = [spec](std::string url) -> Task<plat::Response> { return newMapTileFetch(spec, std::move(url)); };
  }
  // (2.3, T1: the tiles the map's part holds come from it)
  if (map->part) tiles->fetch = partTileFetch(map->part, tiles->fetch);
  scene->add(tiles->group);
}

void App::resize() {
  const double cw = canvas ? canvas.clientWidth() : 0, ch = canvas ? canvas.clientHeight() : 0;
  const int w = static_cast<int>(cw > 0 ? cw : plat::innerWidth());
  const int h = static_cast<int>(ch > 0 ? ch : plat::innerHeight());
  const double dpr = plat::devicePixelRatio();
  renderer.setPixelRatio(std::min(dpr > 0 ? dpr : 1.0, pixelRatioCap) * renderScale);
  renderer.setSize(w, h);
  // v23-old: a window of no width or height (minimised, not laid out) keeps the camera's last shape – an aspect of
  // 0 made the projection 0/0 = NaN (frustum, picking and the map's view all read it), found by app_test
  if (w > 0 && h > 0) camera->aspect = static_cast<double>(w) / static_cast<double>(h);
  camera->updateProjectionMatrix();
}

void App::setShadows(int mapSize, double reach) {
  Light& sun = *sky.sun;
  sun.castShadow = mapSize > 0;
  if (mapSize == 0) return;
  Camera& cam = *sun.shadow.camera;
  cam.left = -reach;
  cam.right = reach;
  cam.top = reach;
  cam.bottom = -reach;
  cam.near = 60;
  cam.far = 640;
  cam.updateProjectionMatrix();
  if (sun.shadow.mapSize.x != mapSize) {
    sun.shadow.mapSize.set(mapSize, mapSize);
    sun.shadow.map = nullptr;
  }
  // One texel of the shadow map covers this many metres: the bias along the normal that
  // keeps a surface from shadowing itself grows with it.
  const double texel = (2 * reach) / mapSize;
  sun.shadow.bias = -0.0004;
  sun.shadow.normalBias = std::max(0.05, texel * 1.6);
  sun.shadow.radius = 1.6;
}

void App::render(const Vector3& focus) {
  sky.follow(*camera, focus);
  renderer.setWorldOrigin(camera->position.x, camera->position.z);
  if (tiles) tiles->detailFor(camera->position.x, camera->position.z);   // (2.6 lane perf)
  const Vector3& sunDir = std::get<Vector3>(sky.uSunDir->value);
  lightingGi.render(renderer, *scene, *camera, sunDir, sky.sun->color, sky.sun->intensity);
  if (onAfterMainRender) onAfterMainRender();
}

}  // namespace fs
