// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Streams map tiles around the viewer and turns them into scene objects:
 * terrain (with ground-cover texture and 3 detail levels), road surfaces,
 * paint, structures and buildings.  Also answers terrain height queries for
 * the physics.
 *
 * Origin: src/render/tiles.ts @ v1.7.7
 */
#pragma once

#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/task.h"
#include "engine/engine.h"
#include "world/assets.h"
#include "world/loader.h"
#include "world/tilefmt.h"

namespace fs {

struct LoadedTile {
  std::string key;
  TileHeader header;
  std::shared_ptr<Group> group;
  /** terrain heights in metres (terrainN × terrainN), absolute */
  std::vector<float> heights;
  /** ground-cover raster (coverN × coverN) */
  std::vector<uint8_t> cover;
  /**
   * the tile's sections – without the arrays that went to the graphics card
   * (the positions, indices and per-vertex bytes of ground, mark, struct and
   * bldg: those are the attributes of the meshes named so in `group`)
   */
  UnpackedTile data;
  /** the terrain's material (its hook runs on the main thread when the tile is installed) */
  MaterialPtr terrainMaterial;
  /** the measured details of its walls (render/facadedetail): not built (yet) while `detailBuilt` is false */
  std::shared_ptr<Group> detail;
  bool detailBuilt = false;
  /** 3.0.0: 2D ground-projected building footprints for the "primitive" graphics preset (built lazily) */
  std::shared_ptr<Mesh> bldg2d;
  bool bldg2dBuilt = false;
  /**
   * 2.4 (N6): the mask of the details' triangles (TileManager::maskFaces of the layer "fdet": the details of
   * buildings a patch changed or took away) – kept, so that details built later (facades switched on) get it too
   */
  std::function<bool(double x, double y, double z, double nx, double ny, double nz)> detailGone;
  /**
   * 2.2 (the world editor): the tile's lists as its file has them – before any patch, and before the game
   * moved posts out of lanes or added signs of its own – kept where patches are applied (`patchTile` is set),
   * so that the lists can be made anew from them (TileManager::retile)
   */
  struct Base {
    std::vector<SignPost> signs;
    std::vector<TileObject> objects;
    std::vector<float> trees;
    /** (lane B) the cars parked there */
    std::vector<ParkedCar> cars;
  };
  std::unique_ptr<Base> base;
  /** 2.2: how many parts of `group` are the tile's own (its terrain and meshes): what hangs behind them was put there by whoever listens to the tiles */
  size_t ownParts = 0;
  /** 2.2: the whole index of a layer's mesh ("bldg", "ground" …) while some of its triangles are masked out */
  std::vector<std::pair<std::string, AttrPtr>> fullIndex;
  /** 2.2 (R1): the meshes made anew for a layer ("ground", "mark", "struct") – drawn beside the baked one, with its material and under its name */
  std::vector<std::pair<std::string, std::shared_ptr<Mesh>>> overlays;
  /** Cached per-vertex connected building/wall component roots for whole-component masking of "bldg"/"fdet". */
  struct MaskCompCache {
    AttrPtr whole;
    std::vector<uint32_t> roots;
  };
  std::unordered_map<std::string, MaskCompCache> maskCompCache;
};

/**
 * 2.2: the triangles of an indexed mesh that stay when those `gone` says are taken away: `gone(x, y, z)` is
 * asked with the middle of each triangle (in the units of `position`).  Returns the index of what stays
 * (of the same width as `index`), and in `taken` how many triangles went.
 */
AttrPtr maskedIndex(const BufferAttribute& position, const BufferAttribute& index, const std::function<bool(double x, double y, double z)>& gone, size_t* taken = nullptr);

// --- 2.6 lane t: the Poly Haven look of the tiles' own materials ---
/**
 * Textures for the tiles' stock materials (editor/tools/look.h says which; render/tiles_patch.cpp draws them): the
 * shaders of the ground, the terrain and the buildings are the game's own – with their season, their wetness and
 * snow – and only what they take as the surface's colour is the texture's (the ground) or is given the texture's
 * detail (the terrain's cover colours, the walls' and roofs' colours).  A member that is null is drawn as the game
 * draws it.
 */
struct TileLook {
  /** changes with what it holds: two looks with the same key are the same */
  std::string key;
  struct Slot {
    TexturePtr colour;
    /** metres one picture covers */
    double metres = 2;
    /** (2.6 fix) a regular pattern (bricks, pavers, roof tiles): drawn as it is, not as shifted copies that hide its repeats */
    bool pattern = false;
    /** (2.6.x look-1) its normal map (null: flat) – the ground's few and the walls' and roofs' */
    TexturePtr normal;
    bool on() const { return colour != nullptr; }
  };
  /** the ground: per row the materials it is for (a bit per GroundMat), its texture and – for a few – its normal map */
  struct Ground : Slot {
    uint32_t mats = 0;
    /** (2.6 fix) the texture's detail (its brightness over its mean) over the stock colour, not its colour */
    bool detail = false;
  };
  std::vector<Ground> ground;
  Slot grass, soil;
  Slot brick, plaster, concrete, roofTiles, roofFlat, roofMetal;
  /** 2.8.0: optional per-building variety textures (empty unless Full Poly Haven world mode is on) */
  Slot plaster2, stone, roofTiles2, roofSlate;
  /** 3.0.0: shared THA-7 photorealistic 4x2 window atlas & glass-only night mask (High / Ultra / No Mercy) */
  TexturePtr winAtlas, winMask;
  // --- 2.6.x lane look (look-1): the light of the look ---
  /**
   * The sky the look's light reflects and its fog fits: the game's Sky's own uniforms (the weather and the night reach
   * in there) – the sun's direction (world), the sky overhead and at the horizon, the sun's colour.  Null: a fixed day.
   */
  UniformPtr sunDir, zenith, horizon, sunColor;
  /** a phone's cheaper light (no normal maps on walls and roofs, a smaller map of what shades the ground) */
  bool cheap = false;
  /** 3.0.0: deterministic map seed for per-parcel / per-building Poly Haven material distribution */
  double seed = 0;
  /** 3.0.0 (Medium preset): courtyard buildings stay procedural vector until player approaches within `courtyardRadius` m */
  bool selectiveCourtyard = false;
  double courtyardRadius = 26.0;
  UniformPtr playerPos;
  // --- lane look: end ---
};
// --- lane t: end ---

/** which of the tiles' materials (for what teaches them the season and the wet) */
enum class TileMaterialKind { Terrain, Ground, Paint, Struct, Building };

using TileListener = std::function<void(LoadedTile& tile, bool loaded)>;

class TileManager {
 public:
  const std::shared_ptr<Group> group = make<Group>();
  /** the tiles that are loaded, by key */
  std::unordered_map<std::string, std::unique_ptr<LoadedTile>> tiles;
  /** tiles are kept within this distance (metres) of the viewer */
  double viewRadius = 1400;
  int maxConcurrent = 3;
  /** the share of the tiles around the current position that are there (0 … 1: for a progress bar) */
  double progress = 0;

  /** `version`: which build of the map (see MapLoader.version) – part of the address of each tile */
  TileManager(const TileGrid& grid, const std::string& baseUrl, const std::string& version = "");

  /** The season and the weather on the tiles' materials: the shared ones now, each tile's terrain as it loads. */
  void setMaterialHook(std::function<void(Material&, TileMaterialKind)> hook);
  /** Buildings with their windows, doors and roof tiles – or plain (graphics setting). */
  void setFacades(bool on);
  void onTile(TileListener l) { listeners_.push_back(std::move(l)); }
  /** True when every tile wanted for the current position has arrived. */
  bool settled() const { return loading_.empty() && wantCount_ == 0 && pendingTiles_.empty() && asyncTileJobs_.empty(); }
  /** Interactive driving: defer fetched tile unpack/mesh build to update() (max 1 tile per frame). */
  void setInteractiveBudget(bool on) { interactiveBudget_ = on; }
  bool interactiveBudget() const { return interactiveBudget_; }
  /** Behind the loading screen: allow higher concurrency and up to 4 tile installs per frame. */
  void setLoadingBurst(bool on) { loadingBurst_ = on; }
  bool loadingBurst() const { return loadingBurst_; }
  /** True when every non-failed map tile within `radius` metres of `(x, z)` is loaded. */
  bool readyAround(double x, double z, double radius) const;
  /** Fraction (0..1) of map tiles within `radius` metres of `(x, z)` that are loaded. */
  double progressAround(double x, double z, double radius, int* outHave = nullptr, int* outTotal = nullptr) const;
  size_t inflightCount() const { return loading_.size(); }
  size_t pendingBuildCount() const { return pendingTiles_.size() + asyncTileJobs_.size(); }
  int wantedTotal() const { return lastKeepTotal_; }
  int loadedInView() const { return lastKeepHave_; }
  void update(double x, double z);
  /** 2.6 lane perf: the layers' level of detail for a camera there (render/tilelod.h) */
  void detailFor(double x, double z, bool mirror = false);
  /** 2.6 lane perf (part C): the facades' details shown or not (a mirror's picture goes without them) */
  void showFacadeDetail(bool on);
  /** Ground-cover class at a world position (COVER.MEADOW if the tile is not loaded). */
  int coverAt(double x, double z);
  /** Terrain height at a world position, or NaN if that tile is not loaded. */
  double heightAt(double x, double z);
  /**
   * 3.0.0 Sierra Water: find the nearest COVER_WATER cell to (x, z) within
   * `radius` metres among loaded tiles and return the rendered water surface
   * elevation (`terrain height at the water cell - WATER_DROP`).  Scans at a
   * coarse cell stride; cheap (< 0.05 ms) and returns false on dry sectors.
   */
  bool waterSurfaceNear(double x, double z, double radius, double& waterY);
  /** how a tile's bytes are fetched (the game sets it: a stored map pack, a region's part – world/mappack) */
  std::function<Task<plat::Response>(std::string url)> fetch;
  /**
   * 2.2: a tile as it was read, before it is built – the editor's patches change its lists here
   * (patch/apply.h PatchSet::applyTile)
   */
  std::function<void(UnpackedTile& tile)> patchTile;
  /**
   * 2.2: make a loaded tile's lists anew – from the lists of its file through `patchTile` – and tell the
   * listeners that the tile went and came (so that signs, props, collisions … are made anew).  Its meshes
   * stay as they are.  False: no such tile is loaded.
   */
  bool retile(const std::string& key);
  /**
   * 2.2: take triangles out of a layer's mesh of a loaded tile ("bldg", "ground", "mark", "struct"): those
   * whose middle (world metres) `gone` says.  The triangles taken out before come back first, so the mask is
   * always this one alone; `gone` null: nothing is masked any more.  Returns how many triangles are out.
   */
  size_t mask(const std::string& key, const std::string& layer, const std::function<bool(double x, double y, double z)>& gone);
  /** (lane B, B1) … the same, `gone` asked with each triangle's middle and its normal (by its winding; world metres, not of unit length) */
  size_t maskFaces(const std::string& key, const std::string& layer, const std::function<bool(double x, double y, double z, double nx, double ny, double nz)>& gone);
  /**
   * 2.2 (R1, docs/EDITOR.md 4.9): geometry made anew for a layer of a loaded tile ("ground", "mark": one byte of
   * material per corner; "struct": r, g, b) – a mesh of its own beside the baked one, with the same material, in
   * place of the one set before.  `pos`: x, y, z in world metres; `idx`: triangles; `a8`: the bytes per corner.
   * Nothing (`idx` empty): the layer's overlay goes.  False: no such tile is loaded.
   */
  bool overlay(const std::string& key, const std::string& layer, const std::vector<double>& pos, const std::vector<uint32_t>& idx, const std::vector<double>& a8);
  // --- 2.4, lane t: a second mask beside the one `mask` is given (the tracks patches take away – editor/tools/railpicture.h) ---
  /**
   * Triangles of a layer's mesh that are out besides those of the last `mask` of that tile and layer (null: none) –
   * asked with the layer's name and each triangle's middle.  `remask` puts both in force again for a loaded tile.
   */
  std::function<bool(const std::string& layer, double x, double y, double z)> maskAlso;
  void remask(const std::string& key, const std::string& layer);
  // --- lane t: end ---
  // --- 2.6 lane t: pictures on the ground's surfaces (docs/EDITOR.md 5.4 "A picture on any surface") ---
  /**
   * The pictures that lie on the ground from now on (patch/assets.h `surfacePictures`).  In every loaded tile – and
   * every tile that comes – the triangles of the ground's mesh (the tile's own and the one made anew, "ground") whose
   * middle lies in a picture's outline and whose material it takes are **taken out of that mesh and drawn with the
   * picture instead** (a mesh "skin:<asset>" of the tile, an overlay under the name "skin:<asset>#s"; the same
   * triangles, so nothing of the stock surface shows beside or through it); a picture that takes the terrain gets a
   * mesh laid on it.  Whenever the ground's mask or its overlay changes, this is done again over it.
   */
  void setSurfaces(std::vector<patch::SurfacePicture> list);
  const std::vector<patch::SurfacePicture>& surfaces() const { return surfaces_; }
  /** the version of the patch set the pictures were last taken from (whoever feeds them keeps it here) */
  uint64_t surfacesOf = ~0ull;
  /** How many triangles of a loaded tile's ground are drawn with a picture instead of their own material. */
  size_t surfaced(const std::string& key) const;
  /**
   * The Poly Haven look (null: off – the materials as the game makes them): put on the ground's, the buildings' and
   * every loaded tile's terrain material, and on those of tiles that come.  `lookFollow` (every picture; cheap)
   * puts it on again where somebody gave a material another shader meanwhile (the season, the water) and on the
   * terrain of tiles that came.  How many materials wear it: `looked`.
   */
  void setLook(std::shared_ptr<const TileLook> look);
  void lookFollow();
  /** (2.6.x look-1) the same, with where the camera is: the map of what shades the ground (houses) is kept round it */
  void lookFollow(double x, double z);
  size_t looked() const;
  /** what the look was last made of (whoever feeds it keeps its stamp here) */
  uint64_t lookOf = ~0ull;
  const std::shared_ptr<const TileLook>& look() const { return look_; }
  /** The shader text the look adds to a kind of material (tests; '' nothing): 'ground' | 'terrain' | 'building'. */
  static std::string lookShader(const TileLook& look, const std::string& kind);
  /** 3.0.0: shared lazy loader for THA-7 4x2 photorealistic window atlas & glass-only night mask. */
  static bool sharedWindowAtlas(TexturePtr& atlas, TexturePtr& mask);
  static uint64_t sharedWindowAtlasVersion();
  // --- lane t: end ---
  // (the port's, 2.1.3 – what the loading screen tells when the surroundings do not come: game/game_drive.cpp loadWatch)
  /** Is there a tile of the map at this place at all?  False: the place lies outside the map's area – nothing will come there. */
  bool covers(double x, double z) const;
  /** Has the tile at this place failed for good (asked for five times without an answer that could be read)? */
  bool lost(double x, double z) const;
  /** The tiles that failed are asked for again (a "Try again" of the loading screen). */
  void retry() { failed_.clear(); }
  /** Live diagnostic lines for any non-loaded tiles within `radius` metres of `(x, z)`. */
  std::vector<std::string> diagnosticLines(double x, double z, double radius) const;
  /** a fetch that does not answer in this time (ms) counts as failed – and is tried again – instead of holding the loading for ever */
  double fetchTimeoutMs = 20000;

 private:
  /** (2.4, lane t) what the last `mask` of a tile's layer left ("key\nlayer"): the whole index it was made of, and the index left */
  std::unordered_map<std::string, std::pair<AttrPtr, AttrPtr>> lastMask_;
  /** … and the second mask (`maskAlso`) over it: the index put in force; how many triangles that took out */
  size_t maskAlsoOver(LoadedTile& tile, const std::string& layer, BufferGeometry& g, const AttrPtr& whole, const AttrPtr& left);
  // --- 2.6 lane t ---
  std::vector<patch::SurfacePicture> surfaces_;
  bool surfaceListens_ = false;
  /** what `surface` did to a tile: the meshes it took triangles out of with their index before, whether it noted the tile's own whole index, how many it took */
  struct Surfaced {
    std::vector<std::pair<std::weak_ptr<Mesh>, AttrPtr>> before;
    bool addedFull = false;
    size_t triangles = 0;
  };
  std::unordered_map<std::string, Surfaced> surfaced_;
  std::shared_ptr<const TileLook> look_;
  /** the materials the look was put on: what they had before, what they have now */
  struct Looked {
    std::weak_ptr<Material> material;
    ShaderPatchPtr base, mine;
    int kind = 0;
    std::string key;
  };
  std::vector<Looked> looked_;
  void lookOn(const MaterialPtr& material, int kind);
  // --- 2.6.x lane look (look-1): what shades the ground – the houses' footprints round the camera, blurred ---
  TexturePtr aoTex_;
  UniformPtr aoMap_ = uniform(dataTexture(std::vector<uint8_t>(16, 0), 4, 4, PixelFormat::Red));
  UniformPtr aoAt_ = uniform(Vector4(0, 0, 0, 0));
  /** 3.0.0: live viewer/player XZ uniform for Medium preset courtyard vector->raster transition */
  UniformPtr playerPos_ = uniform(Vector3(0, 0, 0));
  static void lookSkyUniforms(ShaderPatch& patch, const TileLook& look);
  double aoX_ = 0, aoZ_ = 0;
  bool aoHave_ = false;
  size_t aoStamp_ = 0;
  void lookAo(double x, double z);
  // --- lane look: end ---
  /** the ground's meshes as they were before `surface`, its pictures' meshes away */
  void unsurface(LoadedTile& tile);
  void surface(LoadedTile& tile);
  // --- lane t: end ---
  /**
   * The tile `heightAt` / `coverAt` looked up last – by its grid indices, so
   * that the ground under the wheels (many lookups a frame, nearly all in the
   * same tile) needs no key string and no map lookup.  Forgotten whenever a
   * tile comes or goes (`forgetLast`).
   */
  bool lastValid_ = false;
  int lastIx_ = 0, lastIz_ = 0;
  LoadedTile* lastTile_ = nullptr;
  std::unordered_set<std::string> loading_;
  /** Interactive streaming: raw fetched tile bytes awaiting time-sliced unpack/build in update() (max 1/frame). */
  struct PendingTile {
    std::string key;
    Bytes bytes;
  };
  std::vector<PendingTile> pendingTiles_;
  bool interactiveBudget_ = false;
  bool loadingBurst_ = false;
  int lastKeepTotal_ = 0;
  int lastKeepHave_ = 0;
  bool buildFetchedTile(const std::string& key, const Bytes& buf);
  void drainPendingTiles();
  // --- Multithreading: tiles are unpacked, patched and meshed on the ThreadPool; only the
  // --- scene-graph finishing (materials hook, skins, details) and installation happen on the main thread.
  struct AsyncTileJob {
    std::string key;
    std::future<std::unique_ptr<LoadedTile>> future;
    std::shared_ptr<std::string> error;
  };
  std::vector<AsyncTileJob> asyncTileJobs_;
  /** serializes patchTile() calls between worker builds and main-thread retile/remask */
  std::mutex patchMutex_;
  std::atomic<bool> shuttingDown_{false};
  /** guards the material/hook/facade/primitive configuration read by worker builds */
  mutable std::shared_mutex configMutex_;
  void startAsyncTileBuild(const std::string& key, Bytes buf);
  void pollAsyncTiles(bool waitAll = false);
  void finishBuiltTile(const std::string& key, std::unique_ptr<LoadedTile> tile);
  static constexpr size_t MAX_ASYNC_TILE_BUILDS = 2;
  /** tiles that could not be fetched: how often it was tried, and when last (they are asked for again a few times) */
  struct Failed {
    int n = 0;
    double at = 0;
  };
  std::unordered_map<std::string, Failed> failed_;
  /** where the tiles lie and which there are */
  TileGrid grid_;
  std::string baseUrl_;
  std::string query_;
  MaterialPtr groundMat_, paintMat_, structMat_, bldgMat_, plainMat_;
  /** 2.4 (N6): the measured details of walls (render/facadedetail) – the tile's own and those of buildings made anew */
  MaterialPtr detailMat_;
  /** 2.5.0 (lane z): what shines by itself (a tunnel's lamps): unlit, in its vertex colours */
  MaterialPtr glowMat_;
  std::function<void(Material&, TileMaterialKind)> materialHook_;
  /** buildings with windows, doors and roof tiles (false: plain walls and roofs) */
  bool facades_ = true;
  /** 3.0.0: "primitive" graphics preset – 2D building footprints on ground, hiding 3D walls/roofs */
  bool primitive_ = false;
  MaterialPtr bldg2dMat_;
  std::vector<TileListener> listeners_;
  int wantCount_ = 0;
  /** (what `this` is still alive for, when an answer arrives late) */
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  /** May a tile be asked for (again)?  After a failure only after a while, and not for ever: a connection on the road comes and goes. */
  bool mayLoad(const std::string& key);
  Task<void> load(std::string key);
  void unload(LoadedTile& tile);
  void forgetLast();
  /** The loaded tile with these grid indices (or null), remembered for the next call. */
  LoadedTile* tileAt(int ix, int iz);
  std::unique_ptr<LoadedTile> build(const std::string& key, UnpackedTile data);
  /** 2.4 (N6): the measured details of a tile's walls into its group (as 1.7.7's addDetail), masked as `detailGone` says */
  void addDetail(LoadedTile& tile);
  /** 3.0.0: lazy 2D building footprint mesh on ground for the "primitive" graphics preset */
  void addBuilding2D(LoadedTile& tile);
  /** 2.4 (N6): the imported pictures a bake put on the tile's buildings (header `skins`, sections `skin_*`): a mesh each, among the tile's own */
  void addSkins(Group& group, UnpackedTile& data);

 public:
  /** 3.0.0: switch between 3D buildings and flat 2D ground building footprints ("primitive" preset). */
  void setPrimitive(bool on);
  bool primitive() const { return primitive_; }
  /** 2.4 (N6): the material of the walls' details (the editor's buildings made anew are drawn with it too) */
  const MaterialPtr& detailMaterial() const { return detailMat_; }
  ~TileManager();
};

}  // namespace fs
