// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2 (not in 1.7.7): the world editor – the game's side (docs/EDITOR.md 4.1).
 *
 * With the setting "World editor" on (it is, unless the player switches it off), a tap on the
 * picture offers "Edit" beside "Teleport here" (ui/worldtap.h).  Pressed, the game goes into
 * the state `edit`: the drive stands still as in a pause (no step of the vehicle, the traffic
 * or the rules), the HUD is away, the camera is the editor's (ui/editor/shell.h) and the world
 * loads round the place it looks at.  The thing that was tapped is selected.  Leaving – ✕, the
 * Escape key, or "Done" – goes back to the drive; after roads were changed the vehicle is put
 * into its lane anew, since what it kept of the road is of the road before.
 *
 * The player's patches: those kept on the device (patch/store.h) and the session in progress
 * are put into the map's set before the map's first piece is read (App::ownPatches), so the
 * player plays on the world as they changed it.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <string>

#include "world/newmap.h"  // (2.5, lane nm)
#include "editor/mapshare.h"  // (2.5, lane nm)
#include "ui/editor/newmap.h"  // (2.5, lane nm)
#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/baked.h"
#include "editor/tools/parking.h"  // (2.6 lane s)
#include "editor/tools/streetthings.h"  // (2.6 lane n)
#include "game/farfollow.h"  // (2.6 lane n)
#include "render/far.h"  // (2.6 lane n)
#include "patch/assets.h"  // (lane G, B4)
#include "game/clock.h"
#include "game/editor_baked.h"
#include "game/game.h"
#include "game/nav.h"
#include "game/vehicles.h"
#include "physics/collision.h"
#include "sim/rules.h"
#include "game/releases.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "input/input.h"
#include "patch/store.h"
#include "platform/intl.h"
#include "platform/overlay.h"
#include "game/track.h"
#include "render/tiles.h"
#include "physics/vehicle/index.h"
#include "game/mapreports.h"
#include "patch/store_upload.h"
#include "editor/tools/signal.h"
#include "sim/arrows.h"
#include "sim/signals.h"
#include "patch/arearules.h"
#include "patch/parking.h"  // (2.6.x lane editor: the bays for the disabled)
#include "sim/pedestrians.h"
#include "sim/rail.h"  // (2.6 lane x: stepEditWorld)
#include "sim/traffic.h"
#include "game/lessonextra.h"
#include "game/testplace.h"
#include "game/routeextra.h"
#include "ui/pathdraw.h"  // (2.6.x lane editor: a route drawn with the finger)
#include "world/netindex.h"
#include "world/routegraph.h"
#include "game/serviceworld.h"
#include "patch/content.h"
#include "sim/roadevents.h"
#include "sim/workssites.h"
#include "editor/snap.h"
#include "ui/editor/lessons.h"
#include "ui/editor/mapsui.h"  // (2.5, G3)
#include "ui/worldlayer.h"  // (2.5, G3)
#include "world/regions.h"  // (2.5, G3)
#include "world/worldjson.h"  // (2.5, G3)
#include "ui/editor/aerial.h"
#include "ui/editor/findings.h"  // (lane D, R6)
#include "ui/editor/dimensions.h"  // (2.6 lane x)
#include "platform/plat.h"
#include "ui/editor/areas.h"
#include "ui/editor/rules.h"  // (lane H, N7)
#include "ui/editor/ground.h"  // (lane B, R4)
#include "ui/editor/assets.h"  // (lane G, B4)
#include "ui/editor/surface.h"  // (2.6, lane t)
#include "ui/editor/trees.h"  // (2.6.13 lane trees)
#include "editor/tools/treemodel.h"
#include "render/props.h"
#include "core/js.h"  // (2.6, lane t)
#include "editor/tools/look.h"  // (2.6, lane t)
#include "editor/tools/phworld.h"  // (2.8.0: Full Poly Haven world mode)
#include "render/assetmodels.h"  // (2.6, lane t)
#include "render/landmarks.h"    // (3.0.0: streamed 3D landmarks)
#include "ui/editor/texts.h"  // (2.6, lane t)
#include "engine/skinmat.h"  // (2.6, lane t)
#include "render/props.h"  // (2.6.x lane look, look-2)
#include "engine/geometries.h"  // (2.6, lane t: the sky of an HDRI)
#include "ui/editor/collision.h"
// --- 2.6 lane p ---
#include "editor/tools/assist.h"
#include "editor/tools/attach.h"
#include "ui/editor/assist.h"
#include "ui/editor/garage.h"   // (2.6 lane g)
#include "ui/editor/placedped.h"  // (2.8.0: placeable posed/zone pedestrians)
#include "ui/editor/placedveh.h"  // (3.0.0: placeable vehicles, doors, cargo & vehicle-anchored people)
#include "ui/editor/scatter.h"  // (2.6 lane g)
#include "ui/editor/position.h"
// --- 2.6 lane p: end ---
#include "ui/editor/library.h"
#include "ui/editor/pattern.h"
#include "ui/editor/gamedata.h"
#include "world/fixedprices.h"
#include "core/geom.h"  // (2.6 lane x)
#include "patch/worldrules.h"
#include "world/mappart.h"
#include "world/services.h"
#include "ui/editor/icons.h"
#include "ui/editor/notes.h"
#include "ui/editor/patches.h"
#include "ui/editor/programme.h"
#include "ui/editor/junction.h"
#include "ui/editor/roadnet.h"
#include "game/railedit.h"  // (2.4, lane t)
#include "ui/editor/transit.h"  // (2.4, lane t)
#include "ui/editor/buslines.h"  // (2.5.0, lane z)
#include "ui/editor/shell.h"
#include "ui/editor/terrain.h"  // (lane C, R5)
#include "ui/editor/texts.h"
#include "editor/tools/deckdrag.h"  // (2.6.x maps lane)
#include "ui/hud.h"
#include "ui/worldtap.h"
#include "world/routeoverlay.h"

namespace fs {

namespace {

// --- 2.6 lane s --- the cars of the roads' parking strips patches changed (editor/tools/parking.h)
std::unordered_map<const Game*, ed::StripWatch>& stripWatches() {
  static auto* all = new std::unordered_map<const Game*, ed::StripWatch>();
  return *all;
}
/** The tiles whose parked cars were listed before a road's strip was as it is now: their lists made anew. */
void editorStripCars(Game& g) {
  if (!g.app.patches || !g.app.tiles || !g.app.world || !g.app.patches->stripCars) return;
  if (g.app.patches->netBase.empty() && g.app.patches->netGone.empty() && !stripWatches().count(&g)) return;
  for (const std::string& key : stripWatches()[&g].stale(*g.app.world, *g.app.patches)) g.app.tiles->retile(key);
}
// --- 2.6 lane s: end ---

// --- 2.6 lane n --- the lamps and trees along the roads patches changed (editor/tools/streetthings.h)
std::unordered_map<const Game*, ed::StreetWatch>& streetWatches() {
  static auto* all = new std::unordered_map<const Game*, ed::StreetWatch>();
  return *all;
}
/** The tiles whose lamps and trees were listed before a road was as it is now: their lists made anew. */
void editorStreetThings(Game& g) {
  if (!g.app.patches || !g.app.tiles || !g.app.world || !g.app.patches->streetThings) return;
  if (g.app.patches->netBase.empty() && g.app.patches->streetBase.empty()) return;
  for (const std::string& key : streetWatches()[&g].stale(*g.app.world, *g.app.patches)) g.app.tiles->retile(key);
}

// the far view follows the ground the patches changed (game/farfollow.h): looked at twice a second
struct FarFollow {
  uint64_t version = ~static_cast<uint64_t>(0);
  uint64_t ops = 0;
  const void* data = nullptr;
  int n = 0;
  double at = 0;
};
std::unordered_map<const Game*, FarFollow>& farFollows() {
  static auto* all = new std::unordered_map<const Game*, FarFollow>();
  return *all;
}
void editorFarFollow(Game& g, double nowMs) {
  if (!g.far || !g.far->data || !g.app.patches || !g.app.tiles || !g.app.map) return;
  FarFollow& s = farFollows()[&g];
  if (nowMs - s.at < 500 && s.at > 0) return;
  s.at = nowMs;
  // (the points across a tile's heights: every tile of a map has as many)
  int n = 0;
  for (const auto& entry : g.app.tiles->tiles)
    if (entry.second && entry.second->header.terrainN > 1) {
      n = entry.second->header.terrainN;
      break;
    }
  if (n < 2) return;
  // (what the changes of heights are now: their number and their codes – a patch in the making changes in place)
  uint64_t ops = 0;
  for (const patch::Loaded& l : g.app.patches->patches) {
    if (!l.doc) continue;
    for (const patch::Op& o : l.doc->ops)
      if (o.op == "raster") ops = ops * 1099511628211ull + static_cast<uint64_t>(std::hash<std::string>()(o.t.tile + (o.v.at("d").isString() ? o.v.at("d").str : std::string()))) + 1;
  }
  const void* data = g.far->data->heights.data();
  if (s.version == g.app.patches->version && s.ops == ops && s.data == data && s.n == n) return;
  const bool had = g.far->lifted() > 0;
  s.version = g.app.patches->version;
  s.ops = ops;
  s.data = data;
  s.n = n;
  if (ops == 0 && !had) return;
  g.far->setLift(farLiftOf(*g.far->data, g.app.map->tiles, n, *g.app.patches));
}
// --- lane n: end ---

/** One layer of a tile's picture shown or hidden: its meshes by the names the renderers give them. */
void tileLayer(LoadedTile& tile, const std::string& id, bool on) {
  if (!tile.group) return;
  for (const ObjectPtr& child : tile.group->children) {
    if (!child) continue;
    const std::string& name = child->name;
    if (id == "buildings" && name == "bldg") child->visible = on;
    else if (id == "roads" && (name == "ground" || name == "mark")) child->visible = on;
    // (what stands on the tile hangs in groups of its own: the trees and lamps of the props, the posts and plates of the signs)
    for (const ObjectPtr& part : child->children) {
      if (!part) continue;
      if (id == "trees" && part->name.rfind("trees", 0) == 0) part->visible = on;
      else if (id == "objects" && (part->name == "lamps" || part->name.rfind("objects:", 0) == 0)) part->visible = on;
      else if (id == "cars" && part->name == "parkedCars") part->visible = on;
      else if (id == "signs" && part->name == "signs") child->visible = on;
    }
  }
}

/**
 * (lane C, S7 second part and S6) What joined the editor's screen after the hub's header (game/game.h, read by
 * nearly everything) was last touched: kept by the screen that shows it – the shell's entries hold it – and found
 * by the game here.  (To be folded into the Game's fields when game.h is next changed anyway.)
 */
struct EditorMore {
  std::shared_ptr<ed::GameDataPanel> data;
  /** (S6) the picture from the air (made when the screen is: it lies in it) */
  std::shared_ptr<ed::AerialPanel> aerial;
  /** (lane A, R2) a road's structure: delete, its line, cut, join, junctions made one */
  std::shared_ptr<ed::RoadNetTool> roads;
  /** (lane C, R3) the junction view and the strip along a road */
  std::shared_ptr<ed::JunctionUi> junctions;
  /** (lane B, R4) parking, paths and pavements, the ground's cover */
  std::shared_ptr<ed::GroundUi> ground;
  /** (lane F, B3, B5) collision; patterns and stamps */
  std::shared_ptr<ed::CollisionUi> coll;
  std::shared_ptr<ed::PatternsUi> patterns;
  // --- 2.6 lane p: placing in 3D (the "Position" box, attach to, several together) and assisted placing ---
  std::shared_ptr<ed::PlaceUi> place;
  std::shared_ptr<ed::AssistUi> assist;
  // --- 2.6 lane p: end ---
  // --- 2.6 lane g: garages and things that open; bulk filling ---
  std::shared_ptr<ed::GarageUi> garages;
  std::shared_ptr<ed::ScatterUi> scatter;
  std::shared_ptr<ed::PlacedPedUi> placedPeds;  // (2.8.0)
  std::shared_ptr<ed::PlacedVehUi> placedVehs;  // (3.0.0)
  // --- 2.6 lane g: end ---
  /** (lane D, R6) the findings of the validation */
  std::shared_ptr<ed::FindingsUi> findings;
  /** (2.6 lane x) the dimension lines of what is selected */
  std::shared_ptr<ed::DimensionsUi> dims;
  /** (lane H, N7) the world rules */
  std::shared_ptr<ed::RulesUi> rules;
  /** (lane C, R5) the terrain */
  std::shared_ptr<ed::TerrainUi> terrain;
  /** (lane G, B4) the asset library: imported models and pictures, Poly Haven */
  std::shared_ptr<ed::AssetsUi> assets;
  /** (2.6, lane t) a picture on any surface: the inspector's rows, the tool; the dome of an HDRI's sky */
  std::shared_ptr<ed::SurfaceUi> surface;
  /** (2.6.13 lane trees) a tree's "Replace with a model…", its picker, "All trees like this" */
  std::shared_ptr<ed::TreesUi> trees;
  std::shared_ptr<Mesh> skyDome;
  /** (2.4, lane t) rails, stops and lines */
  std::shared_ptr<ed::TransitUi> transit;
  std::shared_ptr<ed::BusLinesUi> buses;  // (2.5.0, lane z)
  /** (2.5, G1) lessons and test places */
  std::shared_ptr<ed::LessonsUi> lessons;
  /** (2.5, G3) the overlap page: maps combined and split – the plans; the world's regions it is drawn on */
  std::shared_ptr<ed::MapsUi> maps;
  std::shared_ptr<WorldLayer> mapsWorld;
  /** (2.5, lane nm – G2) "This map" on a map made in the editor */
  std::shared_ptr<ed::NewMapUi> newmap;
};
std::unordered_map<const Game*, std::weak_ptr<EditorMore>>& editorMores() {
  static auto* all = new std::unordered_map<const Game*, std::weak_ptr<EditorMore>>();
  return *all;
}
std::shared_ptr<EditorMore> editorMore(const Game& g) {
  const auto it = editorMores().find(&g);
  return it == editorMores().end() ? nullptr : it->second.lock();
}

// --- 2.5, G3: the overlap page's reads (named coroutines: emscripten's clang has crashed on lambda coroutines) ---
/** the world's regions for the page, then the page drawn anew (while the editor's screen is still there) */
Task<void> mapsWorldLoad(std::shared_ptr<WorldLayer> layer, std::array<double, 4> box, std::string name, std::weak_ptr<EditorMore> alive, Game* game) {
  co_await layer->load(plat::locationBase(), box, name);
  if (alive.lock() && game->editorShell) game->editorShell->refresh();
}
/** a region's map.json (none: it cannot be read) */
Task<std::optional<MapIndexJson>> mapsIndexRead(std::string url) {
  const plat::Response res = co_await plat::fetch(url);
  MapIndexJson index;
  if (!res.ok() || !parseMapIndexJson(res.text(), index)) co_return std::nullopt;
  co_return index;
}
// --- G3: end ---

/**
 * (lane C, S7) The game content of the patches in use reaches the game through three doors that ask by
 * themselves: a station's price of a fuel (world/fixedprices.h), the set routes (game/routeextra.h), a road-works
 * site at an exact place (sim/workssites.h).  They hold the set, not the game: set anew whenever a map is opened.
 */
void contentHooks(const std::shared_ptr<patch::PatchSet>& patches) {
  const std::weak_ptr<patch::PatchSet> set = patches;
  const auto content = std::make_shared<patch::Content>();
  const auto read = [set, content]() -> const patch::Content* {
    const std::shared_ptr<patch::PatchSet> s = set.lock();
    if (!s) return nullptr;
    content->sync(*s);
    return content.get();
  };
  svc::fixedPriceHook() = [read](const std::string& osm, double x, double z, const std::string& fuel) -> std::optional<double> {
    const patch::Content* c = read();
    return c && !c->prices.empty() ? c->price(osm, x, z, fuel) : std::nullopt;
  };
  // --- 2.6 lane x: an offset from the price it would have; what a station sells ---
  svc::priceOffsetHook() = [read](const std::string& osm, double x, double z, const std::string& fuel) -> double {
    const patch::Content* c = read();
    return c && !c->prices.empty() ? c->offset(osm, x, z, fuel) : 0;
  };
  svc::stationSellsHook() = [read](const std::string& osm, double x, double z) -> std::optional<std::vector<std::string>> {
    const patch::Content* c = read();
    return c && !c->prices.empty() ? c->sells(osm, x, z) : std::nullopt;
  };
  // --- 2.6 lane x: end ---
  // --- 2.6.x lane editor: the price sign moved ---
  svc::stationSignHook() = [read](const std::string& osm, double x, double z) -> std::optional<std::array<double, 3>> {
    const patch::Content* c = read();
    const patch::FuelPriceRule* r = c && !c->prices.empty() ? c->station(osm, x, z) : nullptr;
    return r ? r->sign : std::nullopt;
  };
  // --- 2.6.x lane editor: end ---
  const auto routes = std::make_shared<CustomRoutes>();
  const auto seen = std::make_shared<uint64_t>(~0ull);
  customRoutesHook() = [read, routes, seen]() -> const CustomRoutes* {
    const patch::Content* c = read();
    if (!c) return nullptr;
    if (*seen != c->version) {
      *seen = c->version;
      routes->version++;
      routes->list.clear();
      for (const patch::RouteRule& r : c->routes) {
        CustomRoute out;
        out.preset.id = r.id;
        for (const patch::RoutePlace& p : r.points) out.preset.points.push_back(RoutePoint{.x = p.x, .z = p.z, .road = p.road});
        out.name = r.name;
        out.desc = r.desc;
        out.replaces = r.replaces;
        out.off = r.off;
        // (2.6 lane x: its kind, its words in other languages)
        out.kind = r.kind;
        for (const auto& [lang, w] : r.words) out.words[lang] = w;
        routes->list.push_back(std::move(out));
      }
    }
    return routes.get();
  };
  // (2.5, G1: the lessons and test places of the patches, and their words – game/testplace.h)
  lessonHooks(read);
  fixedWorksHook() = [read](const Edge& e) -> std::optional<FixedWorks> {
    const patch::Content* c = read();
    if (!c || c->works.empty() || !e.a || !e.b) return std::nullopt;
    std::optional<FixedWorks> best;
    for (const patch::WorksSite& s : c->works) {
      // (not near this road at all)
      if (std::hypot(s.x - e.a->x, s.z - e.a->z) > e.len + 30) continue;
      const std::optional<FixedWorks> f = worksSiteOn(e, s.x, s.z, s.len, e.width / 2 + 2);
      if (f) best = f;
    }
    return best;
  };
}

// --- 2.4, lane x (N1): the ways one can drive around on, anew when the planner's network changed – a road drawn
// joins them (Drive there, the big map's places; NetIndex::main is the map's alone else, and shorter than the graph) ---
static void editorMainAnew(Game& g, bool changed) {
  if (changed && g.netIndex) g.netIndex->main = mainWays(g.netIndex->graph);
}
// --- 2.4, lane x: end ---

// --- lane A (R2): roads patches took away, or made and no more, are shut in the route planner's network ---
void editorCloseGone(Game& g) {
  if (!g.routeOverlay || !g.app.patches || !g.app.world) return;
  const World& w = *g.app.world;
  bool any = false;
  for (const auto& entry : g.app.patches->netGone)
    if (!w.edges[entry.first]) {
      g.routeOverlay->closeEdge(entry.first);
      any = true;
    }
  // (a road a patch made that is not there now – its step undone, or its chunk far away: not to be planned over)
  const int made = g.app.patches->firstEdge;
  if (made >= 0)
    for (int id = made; id < g.routeOverlay->ways() / 2; id++)
      if (!w.edges[id]) {
        g.routeOverlay->closeEdge(id);
        any = true;
      }
  if (any) editorMainAnew(g, g.routeOverlay->flush());  // (2.4, lane x: and the main ways)
}
// --- lane A (R2): end ---

/** The editor without its screen: made when the map's first patched roads come, or when the editor is first opened. */
void makeEditor(Game& g) {
  if (!g.app.tiles || !g.app.map) return;
  // (another map was opened since: the editor of the map before is not this map's)
  if (g.editor && g.editor->world().tiles != g.app.tiles.get()) {
    g.editorShell.reset();
    g.editor.reset();
  }
  if (!g.editor) {
    if (!g.patchStore) g.patchStore = std::make_shared<patch::PatchStore>();
    ed::EditorHost host;
    host.tiles = g.app.tiles.get();
    host.map = g.app.map;
    host.patches = g.app.patches;
    host.store = g.patchStore.get();
    host.region = g.app.regionId;
    host.game = VERSION;
    host.ground = [&g](double gx, double gz, double yRef) { return g.footGround(gx, gz, std::isfinite(yRef) ? yRef + 1.5 : g.app.tiles->heightAt(gx, gz) + 3); };
    host.showLayer = [&g](const std::string& id, bool on) {
      for (auto& entry : g.app.tiles->tiles) tileLayer(*entry.second, id, on);
      if (id == "buildings" && g.landmarks) g.landmarks->setLayerVisible(on);
    };
    host.netChanged = [&g] {
      g.editorNetChanged = true;
      editorStripCars(g);  // (2.6 lane s)
      editorStreetThings(g);  // (2.6 lane n)
      // (lane A, R2: the roads that are gone are shut in the planner's network)
      editorCloseGone(g);
      // (the way being followed was made of lanes that may be gone: found anew when the drive goes on)
      g.nav->worldChanged(*g.app.world);
      // (whoever was on a road that went – cars, cyclists, people on foot, the rule monitor, the vehicle that drives
      //  itself – was told as it went and let go of it: sim/follow.h, game/roadsgone.h.  The others stay where they are.)
    };
    // (lane H, N7: what world rules reach is made anew near the camera first)
    host.viewer = [&g]() -> std::array<double, 2> {
      if (!g.app.camera) return {0, 0};
      return {g.app.camera->position.x, g.app.camera->position.z};
    };
    host.author = [&g] { return g.settings.editorAuthor; };
    host.signalChanged = [&g](int controller) { g.editorSignalChanged(controller); };
    // (2.4, lane t; 2.5.0, lane z: a bus line)
    host.findMore = [&g](const patch::Ref& ref) { return ref.k == "busline" ? busEditFind(g, ref) : railEditFind(g, ref); };
    // --- 2.4, lane x (N2): the walls of bridges and tunnels made anew – beside the tile's own, under a key of their own ---
    host.roadWalls = [&g](const std::string& key, const std::vector<double>* walls) {
      if (!g.collider) return;
      g.collider->remove("regen " + key);
      if (!walls) return;
      const std::vector<float> f(walls->begin(), walls->end());
      g.collider->add({.key = "regen " + key, .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr, .segments = &f, .discs = {}});
    };
    // --- lane x: end ---
    g.editor = std::make_shared<ed::Editor>(std::move(host));
    g.editor->restore();
  }
}


}  // namespace

/** May the editor be opened now?  In a drive of one's own, as teleporting – and only where the page is shown (not in the SDL window, which paints no menus yet). */
bool Game::canEdit() {
  // (2.5, lane d – G5: the desktop and Android apps paint the page themselves, the editor with it: offered there too)
  if (!settings.editor) return false;
  if (state != "drive" || lesson || task || (demo && demo->active) || watcher || showOn) return false;
  return doorT < 0 && !opens.busy();
}

void Game::editorOwnPatches(MapLoader& map, patch::PatchSet& set) {
  // (lane C, S7: prices, set routes and road-works sites of the patches of this map)
  if (app.patches && app.patches.get() == &set) contentHooks(app.patches);
  // (lane H, N7: the street lamps of the tiles are laid along this world's roads where a world rule says another spacing)
  if (app.patches && app.patches.get() == &set) app.patches->rulesWorld = [this]() -> const World* { return app.world; };
  // --- 2.6 lane s --- (a road's parking strip laid or changed by a patch: its cars into the tiles' lists)
  if (app.patches && app.patches.get() == &set) {
    stripWatches().erase(this);
    app.patches->stripCars = [this](double cx, double cz, double size, const std::vector<SignPost>& signs, const std::vector<TileObject>& objects, std::vector<ParkedCar>& cars,
                                    std::vector<int32_t>& carIds) {
      if (app.world && app.patches) ed::stripCarsIntoTile(*app.world, *app.patches, cx, cz, size, signs, objects, cars, carIds);
    };
  }
  // --- 2.6 lane s: end ---
  // --- 2.6 lane n --- (a road's lighting, its verges', median's, build-outs' and bulbs' trees changed by a patch: the lamps and trees of the tiles' lists follow)
  if (app.patches && app.patches.get() == &set) {
    streetWatches().erase(this);
    app.patches->streetThings = [this](double cx, double cz, double size, std::vector<TileObject>& objects, std::vector<float>& trees, std::vector<int32_t>& treeIds) {
      if (app.world && app.patches) ed::streetThingsIntoTile(*app.world, *app.patches, cx, cz, size, objects, trees, treeIds);
    };
  }
  // --- lane n: end ---
  if (!patchStore) patchStore = std::make_shared<patch::PatchStore>();
  // (lane G, B4: the player's imported assets – known at once, their bytes read from the device's store meanwhile)
  patch::Assets::get().loadDevice().detach();
  // (lane C: "Use my patches while playing" off – the stored ones stay out; the work in progress is seen in any case)
  // (2.5, lane nm: on a map made in the editor its patches are the map – they are applied whatever the setting says)
  if (settings.editorUseMine || !newMapOfRegion(app.regionId).empty()) patchStore->addTo(set, app.regionId);
  // (the session in progress: what was changed and not yet finished with "Done" is in force as well)
  ed::Session session(app.regionId, map.world.json.meta.generated, map.world.json.meta.patched);
  if (session.restore() && !session.empty()) set.add(session.doc(false, VERSION), true);
}

void Game::editAt(double cx, double cy, double x, double y, double z) {
  if (!canEdit()) return;
  enterEditor(x, y, z);
  // the thing that was tapped (by the camera the tap was made with: the editor's own begins with the next picture)
  if (editor && editorShell) {
    const dom::Rect r = app.canvas.getBoundingClientRect();
    if (r.width > 0 && r.height > 0) {
      Raycaster ray;
      ray.setFromCamera(Vector2(((cx - r.left) / r.width) * 2 - 1, -((cy - r.top) / r.height) * 2 + 1), *app.camera);
      editor->tap(ray.ray.origin, ray.ray.direction);
    }
  }
}

void Game::enterEditor(double x, double y, double z) {
  if (state != "drive" || !app.tiles || !app.map) return;
  // (another map was opened since: the editor of the map before is not this map's)
  if (editor && editor->world().tiles != app.tiles.get()) {
    editorNotes.reset();
    editorAreas.reset();
    editorProgramme.reset();
    editorPatches.reset();
    editorShell.reset();
    editor.reset();
  }
  makeEditor(*this);
  if (!editorShell) {
    ed::ShellHost shell;
    shell.ui = ui;
    shell.canvas = app.canvas;
    shell.camera = app.camera;
    shell.editor = editor.get();
    shell.lang = [this] { return settings.lang; };
    shell.heightAt = [this](double hx, double hz) { return app.tiles ? app.tiles->heightAt(hx, hz) : JS_NAN; };
    shell.leave = [this](const std::string& saved) { leaveEditor(saved); };
    // --- lane C (S5): what "Done" does, sending, the patch manager ---
    shell.saveMode = [this] { return settings.editorSave; };
    shell.canSend = [this] { return !mapReportServer(settings.server).empty(); };
    shell.licenceOk = [this] { return settings.editorLicenceOk; };
    shell.send = [this](const std::string& id) {
      // (pressing "Done" under the licence's line agreed to it)
      if (!settings.editorLicenceOk) {
        settings.editorLicenceOk = true;
        saveSettings(settings);
      }
      [](Game* self, std::shared_ptr<patch::PatchStore> store, std::string which, std::string server) -> Task<void> {
        const patch::PatchSent sent = co_await patch::sendPatch(store, which, server, mapReportToken(server));
        // (said where the player is by now: in the drive as a tip)
        if (self->state != "drive") co_return;
        self->tipText = sent.error == "not_derivable" ? ed::text("ed.x26.derive.noSend", self->settings.lang, {{"name", sent.detail}}) /* 2.6 lane x */
                                                      : ed::text(sent.ok ? "ed.pm.sent" : sent.unsupported ? "ed.pm.noServer" : "ed.pm.sendFailed", self->settings.lang);
        self->tipUntil = self->time + 6;
      }(this, patchStore, id, mapReportServer(settings.server))
          .detach();
    };
    shell.patches = [this] {
      if (editorPatches) editorPatches->open();
    };
    // --- lane C (S4): the lights' programme as the inspector of a controller; "Traffic lights here" on a road ---
    {
      ed::ProgrammeHost ph;
      ph.editor = editor.get();
      ph.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      ph.cycleTime = [this](int controller) { return signals ? signals->cycleTime(controller) : JS_NAN; };
      ph.running = [this] { return editorRun; };
      ph.setRunning = [this](bool on) { editorRun = on; };
      editorProgramme = std::make_shared<ed::ProgrammePanel>(std::move(ph));
    }
    shell.inspectors["signal"] = [this](const dom::El& into, const ed::Thing& thing) { editorProgramme->draw(into, thing); };
    // --- lane C (S7): areas with rules – "Areas and rules" of the panel More, drawing an outline, an area's inspector ---
    {
      ed::AreasHost ah;
      ah.editor = editor.get();
      ah.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      ah.redraw = [this] {
        if (!editorShell) return;
        // (while an outline is drawn – or changed – the picture is free: the panel shuts)
        if (editorAreas && (editorAreas->drawing || editorAreas->reshaping)) editorShell->openPanel("");
        else editorShell->refresh();
      };
      ah.goTo = [this](double gx, double gz) {
        if (editorShell) editorShell->lookAt(gx, gz);
      };
      // (a finger's width – some 22 px – on the ground where the view looks)
      // (first look: never less than 0.6 m – close to the ground from the side a finger's width at the place looked at is a hand's width of ground)
      ah.reach = [this] { return editorShell ? std::max(0.6, editorShell->metresPerPixel() * 22) : 3.0; };
      editorAreas = std::make_shared<ed::AreasPanel>(std::move(ah));
    }
    // --- lane C (S6): notes and the measuring tape ---
    {
      ed::NotesHost nh;
      nh.editor = editor.get();
      nh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      nh.redraw = [this] {
        if (!editorShell) return;
        if (editorNotes && editorNotes->measuring) editorShell->openPanel("");
        else editorShell->refresh();
      };
      nh.goTo = [this](double gx, double gz) {
        if (editorShell) editorShell->lookAt(gx, gz);
      };
      nh.center = [this] { return editorShell ? editorShell->focus() : std::array<double, 2>{0, 0}; };
      // (S6, richer measuring: how wide the road under a point of the tape is)
      nh.roadWidth = [this](double px, double pz) -> double {
        if (!app.world || !app.tiles) return JS_NAN;
        SurfaceHit hit;
        const double y = app.tiles->heightAt(px, pz);
        return app.world->surfaceAt(px, pz, std::isfinite(y) ? y : 0, hit) && hit.edge && hit.zone == 0 ? hit.edge->width : JS_NAN;
      };
      editorNotes = std::make_shared<ed::NotesPanel>(std::move(nh));
    }
    // --- lane C (S7, second part): fuel prices, set routes, road works at an exact place ---
    const std::shared_ptr<EditorMore> more = std::make_shared<EditorMore>();
    editorMores()[this] = more;
    // --- lane A (R2): a road's structure ---
    {
      ed::RoadNetHost rh;
      rh.editor = editor.get();
      rh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      rh.redraw = [this] {
        if (!editorShell) return;
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        // (while a line is changed the picture is free: the panel shuts)
        if (m && m->roads && (m->roads->reshaping || m->roads->drawing)) editorShell->openPanel("");
        else editorShell->refresh();
      };
      rh.reach = [this] { return editorShell ? std::max(0.6, editorShell->metresPerPixel() * 22) : 3.0; };
      more->roads = std::make_shared<ed::RoadNetTool>(std::move(rh));
    }
    // --- lane A (R2): end ---
    // --- lane C (R3): junctions, and what lies along a road ---
    {
      ed::JunctionUiHost jh;
      jh.editor = editor.get();
      jh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      jh.moving = [this] { return editorShell && editorShell->moving; };
      jh.setMoving = [this](bool on) {
        if (editorShell) editorShell->moving = on;
      };
      jh.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      more->junctions = std::make_shared<ed::JunctionUi>(std::move(jh));
    }
    shell.inspectors["node"] = [more](const dom::El& into, const ed::Thing& thing) { more->junctions->inspector(into, thing); };
    // --- lane C (R3): end ---
    // --- lane F (B3, B5): collision; patterns and stamps ---
    {
      ed::CollisionHost ch;
      ch.editor = editor.get();
      ch.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      ch.redraw = [this] {
        if (!editorShell) return;
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        // (while a tap is awaited the picture is free: the panel shuts)
        if (m && m->coll && m->coll->tool == "place") editorShell->openPanel("");
        else editorShell->refresh();
      };
      ch.reach = [this] { return editorShell ? std::max(0.6, editorShell->metresPerPixel() * 22) : 3.0; };
      ch.center = [this] { return editorShell ? editorShell->focus() : std::array<double, 2>{0, 0}; };
      more->coll = std::make_shared<ed::CollisionUi>(std::move(ch));
      ed::PatternHost ph;
      ph.editor = editor.get();
      ph.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      ph.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      ph.paste = [this](const std::vector<ed::Clip>& clips) {
        if (!editorShell || !editorShell->things) return;
        ed::ThingsUi& th = *editorShell->things;
        th.clipboard = clips;
        th.tool.clear();
        th.arm("paste");
        editorShell->openPanel("");
      };
      ph.say = [this](const std::string& words) {
        if (editorShell) editorShell->say(words);
      };
      more->patterns = std::make_shared<ed::PatternsUi>(std::move(ph));
    }
    // --- 2.6 lane p: placing in 3D – things fixed to a wall follow their house, a thing put down keeps its distance; the screens ---
    {
      ed::installAttach(*editor);
      ed::installAssist(*editor);
      ed::PlaceHost ph;
      ph.editor = editor.get();
      ph.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      ph.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      ph.say = [this](const std::string& words) {
        if (editorShell) editorShell->say(words);
      };
      ph.placing = [this] {
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        return m && m->assets && m->assets->tool == "place" ? m->assets->placing : std::string();
      };
      ph.placingSize = [this] {
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        return m && m->assets ? m->assets->placeSize : 1.0;
      };
      ph.placed = [this] {
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        if (m && m->assets) m->assets->tool.clear();
      };
      ph.selectSeveral = [this] {
        if (editorShell) editorShell->openPanel("select");
      };
      ph.scene = [this]() -> Object3D* { return app.scene.get(); };
      more->place = std::make_shared<ed::PlaceUi>(std::move(ph));
      ed::AssistHost sh;
      sh.editor = editor.get();
      sh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      sh.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      sh.say = [this](const std::string& words) {
        if (editorShell) editorShell->say(words);
      };
      more->assist = std::make_shared<ed::AssistUi>(std::move(sh));
    }
    shell.more.push_back(ed::ShellMore{"snap", "ed.p26.assist.title", [this] { editorShell->openPanel("assist"); }});
    shell.panels["assist"] = [more](const dom::El& into) { more->assist->panel(into); };
    shell.rayTap = [more](const Vector3& origin, const Vector3& dir) { return more->place->rayTapped(origin, dir); };
    shell.moveBlocked = [more](double px, double pz) { return more->assist->blockedAt(px, pz); };
    shell.moveDrag = [more](const Vector3& origin, const Vector3& dir, const std::array<double, 3>* at) { more->place->dragging(origin, dir, at); };
    shell.moveDrop = [more](bool cancelled) { return more->place->dropped(cancelled); };
    // --- 2.6 lane p: end ---
    // --- 2.6 lane g: garages, things that open, bulk filling (ui/editor/garage.h, scatter.h) ---
    {
      ed::GarageHost gh;
      gh.editor = editor.get();
      gh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      gh.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      gh.say = [this](const std::string& words) {
        if (editorShell) editorShell->say(words);
      };
      gh.openPanel = [this](const std::string& name) {
        if (editorShell) editorShell->openPanel(name);
      };
      more->garages = std::make_shared<ed::GarageUi>(std::move(gh));
      ed::PlacedPedHost pph;
      pph.editor = editor.get();
      pph.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      pph.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      pph.say = [this](const std::string& words) {
        if (editorShell) editorShell->say(words);
      };
      more->placedPeds = std::make_shared<ed::PlacedPedUi>(std::move(pph));
      ed::PlacedVehHost pvh;
      pvh.editor = editor.get();
      pvh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      pvh.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      pvh.say = [this](const std::string& words) {
        if (editorShell) editorShell->say(words);
      };
      more->placedVehs = std::make_shared<ed::PlacedVehUi>(std::move(pvh));
      ed::ScatterHost sc;
      sc.editor = editor.get();
      sc.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      sc.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      sc.say = [this](const std::string& words) {
        if (editorShell) editorShell->say(words);
      };
      sc.openPanel = [this](const std::string& name) {
        if (editorShell) editorShell->openPanel(name);
      };
      sc.phone = [] { return plat::matchMedia("(pointer: coarse)"); };  // (2.6.x lane editor: a Poly Haven category's models at the device's size)
      more->scatter = std::make_shared<ed::ScatterUi>(std::move(sc));
    }
    shell.more.push_back(ed::ShellMore{"fill", "ed.g26.fill.title", [this] { editorShell->openPanel("scatter"); }});
    shell.panels["scatter"] = [more](const dom::El& into) { more->scatter->panel(into); };
    shell.panels["garage"] = [more](const dom::El& into) { more->garages->panel(into); };
    {
      // (a garage's door on a wall: the wall is met by the ray, before lane p's own tools are asked)
      auto before = shell.rayTap;
      shell.rayTap = [more, before](const Vector3& origin, const Vector3& dir) { return more->garages->rayTapped(origin, dir) || (before && before(origin, dir)); };
    }
    // --- 2.6 lane g: end ---
    shell.inspectors["collider"] = [more](const dom::El& into, const ed::Thing& thing) { more->coll->inspector(into, thing); };
    shell.inspectors["wall"] = [more](const dom::El& into, const ed::Thing& thing) { more->coll->inspector(into, thing); };
    shell.more.push_back(ed::ShellMore{"stamp", "ed.stamp.title", [this] { editorShell->openPanel("stamps"); }});
    // --- lane G (B4): the asset library ---
    {
      ed::AssetsHost ah;
      ah.editor = editor.get();
      ah.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      ah.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      ah.say = [this](const std::string& words) {
        if (editorShell) editorShell->say(words);
      };
      ah.openPanel = [this](const std::string& name) {
        if (editorShell) editorShell->openPanel(name);
      };
      ah.phone = [] { return plat::matchMedia("(pointer: coarse)"); };
      ah.openLink = [](const std::string& url) { plat::openTab(url); };
      // --- 2.6 lane t --- (a picture onto a surface; an HDRI as the sky while editing; the detailed materials' default)
      const std::weak_ptr<EditorMore> weakMore = more;
      ah.putPicture = [weakMore](const std::string& asset) {
        if (const std::shared_ptr<EditorMore> m = weakMore.lock(); m && m->surface) m->surface->put(asset);
      };
      ah.setSky = [this, weakMore](const ed::PolySky* sky) {
        const std::shared_ptr<EditorMore> m = weakMore.lock();
        if (!m || !app.sky.dome) return false;
        if (m->skyDome) app.sky.dome->remove(m->skyDome);
        m->skyDome = nullptr;
        if (!sky) return true;
        if (!sky->ok()) return false;
        auto picture = std::make_shared<Texture>();
        picture->data = sky->rgba;
        picture->width = sky->w;
        picture->height = sky->h;
        picture->srgb = true;
        picture->flipY = true;
        picture->wrapS = Wrapping::Repeat;
        picture->generateMipmaps = false;
        picture->minFilter = Filter::Linear;
        picture->needsUpdate();
        // (a ball round the eye, inside the game's own dome and drawn right after it: seen from inside, never in anything's way)
        auto dome = make<Mesh>(sphereGeometry(50, 48, 24), basic({.map = picture, .side = Side::Back, .depthWrite = false, .depthTest = false, .fog = false, .toneMapped = false}));
        dome->frustumCulled = false;
        dome->renderOrder = -999;
        dome->name = "sky:hdri";
        app.sky.dome->add(dome);
        m->skyDome = dome;
        return true;
      };
      ah.phWorldOn = [this] { return effectivePolyHavenTier(settings) != PolyHavenTier::None; };
      ah.phWorldRadius = [this] { return settings.polyhavenRadius; };
      ah.setPhWorld = [this](bool on, double radius) {
        if (!lowGraphics(settings.quality)) {
          settings.polyhavenWorld = on;
          settings.polyhavenWorldSet = true;
        }
        settings.polyhavenRadius = std::clamp(std::round(radius), 30.0, 250.0);
        saveSettings(settings);
        applySettings();
      };
      skinmat::setPhone(plat::matchMedia("(pointer: coarse)"));
      // --- lane t: end ---
      more->assets = std::make_shared<ed::AssetsUi>(std::move(ah));
      // --- 2.6 lane t ---
      {
        ed::SurfaceHost sh;
        sh.editor = editor.get();
        sh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
        sh.redraw = [this] {
          if (editorShell) editorShell->refresh();
        };
        sh.say = [this](const std::string& words) {
          if (editorShell) editorShell->say(words);
        };
        sh.assets = more->assets.get();
        sh.phone = [] { return plat::matchMedia("(pointer: coarse)"); };
        sh.lockView = [this](bool locked) {
          if (editorShell) editorShell->lockView = locked;
        };
        more->surface = std::make_shared<ed::SurfaceUi>(std::move(sh));
      }
      // --- lane t: end ---
      // --- 2.6.13 lane trees ---
      {
        ed::TreesHost th;
        th.editor = editor.get();
        th.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
        th.redraw = [this] {
          if (editorShell) editorShell->refresh();
        };
        th.say = [this](const std::string& words) {
          if (editorShell) editorShell->say(words);
        };
        th.openPanel = [this](const std::string& name) {
          if (editorShell) editorShell->openPanel(name);
        };
        th.openLimits = [this, wm = std::weak_ptr<EditorMore>(more)] {
          const std::shared_ptr<EditorMore> m = wm.lock();
          if (!m || !editorShell) return;
          m->assets->tab = "limits";
          editorShell->openPanel("assets");
        };
        th.phone = [] { return plat::matchMedia("(pointer: coarse)"); };
        th.view = [this]() -> std::vector<double> {
          if (!app.camera) return {};
          app.camera->updateMatrixWorld(true);
          const double y = app.tiles->heightAt(app.camera->position.x, app.camera->position.z);
          return ed::viewOutline(*app.camera, y == y ? y : 0, 400);
        };
        more->trees = std::make_shared<ed::TreesUi>(std::move(th));
      }
      // --- lane trees: end ---
    }
    shell.more.push_back(ed::ShellMore{"asset", "ed.asset.title", [this] { editorShell->openPanel("assets"); }});
    // --- 2.6 lane t (request 16): "Quick look" – tap one thing after another and give it its look; the camera stays ---
    shell.more.push_back(ed::ShellMore{"brush", "ed.t26.dress.title", [this, more] {
                                         more->surface->setDress(true);
                                         if (editorShell) editorShell->openPanel("");
                                       }});
    // --- lane t: end ---
    shell.panels["assets"] = [more](const dom::El& into) { more->assets->panel(into); };
    shell.panels["trees"] = [more](const dom::El& into) { more->trees->panel(into); };  // (2.6.13 lane trees)
    shell.inspectorLead = [more](const dom::El& into, const ed::Thing& thing) { more->trees->extra(into, thing); };
    // --- lane G: end ---
    shell.panels["stamps"] = [more](const dom::El& into) { more->patterns->panel(into); };
    // --- lane F: end ---
    // --- lane D (R6): the findings of the validation – the bar's button, its panel, the marks, in the inspectors ---
    {
      ed::FindingsHost fh;
      fh.editor = editor.get();
      fh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      fh.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      fh.goTo = [this](double gx, double gz) {
        if (editorShell) editorShell->lookAt(gx, gz);
      };
      fh.center = [this] { return editorShell ? editorShell->focus() : std::array<double, 2>{0, 0}; };
      fh.openPanel = [this] {  // the bar's Findings button: a second tap shuts the panel, as the other bar buttons do
        if (editorShell) editorShell->openPanel(editorShell->openedPanel() == "findings" ? "" : "findings");
      };
      more->findings = std::make_shared<ed::FindingsUi>(std::move(fh));
      // --- 2.6 lane x: the game's own set routes, for the check of a lesson's route ---
      more->findings->validator.gameRoute = [](const std::string& id) {
        for (const RoutePreset& r : routePresets())
          if (r.id == id) return true;
        return false;
      };
      // --- 2.6 lane x: end ---
    }
    // --- 2.6 lane x: the dimension lines of what is selected ---
    {
      ed::DimensionsHost dh;
      dh.editor = editor.get();
      dh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      dh.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      more->dims = std::make_shared<ed::DimensionsUi>(std::move(dh));
    }
    // --- 2.6 lane x: end ---
    shell.panels["findings"] = [more](const dom::El& into) { more->findings->panel(into); };
    // --- lane H (N7): world rules – the sheet of the panel More, its marks on the picture ---
    {
      ed::RulesHost rh;
      rh.editor = editor.get();
      rh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      rh.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      rh.goTo = [this](double gx, double gz) {
        if (editorShell) editorShell->lookAt(gx, gz);
      };
      more->rules = std::make_shared<ed::RulesUi>(std::move(rh));
    }
    shell.more.push_back(ed::ShellMore{"rules", "ed.rules.title", [this] { editorShell->openPanel("rules"); }});
    shell.panels["rules"] = [more](const dom::El& into) { more->rules->panel(into); };
    // --- lane H: end ---
    shell.barExtra = [more] { return more->findings->barButton(); };
    shell.inspectors["node"] = [more](const dom::El& into, const ed::Thing& thing) {
      more->junctions->inspector(into, thing);
      more->findings->inspector(into, thing);
    };
    // --- lane D: end ---
    {
      ed::GameDataHost dh;
      dh.editor = editor.get();
      dh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      dh.redraw = [this] {
        if (!editorShell) return;
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        // (while a route's places are tapped the picture is free: the panel shuts)
        if (m && m->data->drawing) editorShell->openPanel("");
        else editorShell->refresh();
      };
      dh.goTo = [this](double gx, double gz) {
        if (editorShell) editorShell->lookAt(gx, gz);
      };
      dh.center = [this] { return editorShell ? editorShell->focus() : std::array<double, 2>{0, 0}; };
      dh.stations = [this] {
        std::vector<ed::StationInfo> out;
        if (!services) return out;
        for (const svc::ServiceSite& s : services->sites()) {
          if (s.k != "fuel") continue;
          ed::StationInfo info;
          info.osm = s.osm;
          info.name = !s.brand.empty() ? s.brand : s.name;
          info.x = s.x;
          info.z = s.z;
          info.sign = s.sign;  // (2.6.x lane editor: the map's price sign)
          for (const std::string& f : svc::sellsAt(s.osm, s.x, s.z, s.sells))  // (2.6 lane x: what a patch says it sells)
            if (svc::FUELS->count(f)) info.fuels.push_back(f);
          out.push_back(std::move(info));
        }
        return out;
      };
      dh.fuelName = [](const std::string& fuel) {
        const auto it = svc::FUELS->find(fuel);
        return it == svc::FUELS->end() ? fuel : it->second.label;
      };
      dh.price = [](const ed::StationInfo& s, const std::string& fuel) { return svc::priceAt(s.osm, s.x, s.z, fuel); };
      dh.number = [this](double v, int digits) { return plat::formatNumber(v, localeOf(settings.lang), {.minimumFractionDigits = digits, .maximumFractionDigits = digits}); };
      dh.ownRoutes = [this] {
        std::vector<std::pair<std::string, std::string>> out;
        for (const RoutePreset& r : ROUTE_PRESETS) out.emplace_back(r.id, tr("routes." + r.id + ".name", settings.lang));
        return out;
      };
      dh.routeLength = [this](const std::vector<patch::RoutePlace>& places) -> double {
        const RouteGraph* g = routeGraphNow();
        if (!g || !netIndex || places.size() < 2) return -1;
        RoutePreset preset;
        for (const patch::RoutePlace& p : places) preset.points.push_back(RoutePoint{.x = p.x, .z = p.z, .road = p.road});
        const std::vector<int> from = snapPoint(*g, preset.points[0], netIndex->main);
        if (from.empty()) return JS_NAN;
        const std::optional<PresetPlan> plan = planPreset(*g, from[0], preset, netIndex->main);
        return plan ? plan->metres : JS_NAN;
      };
      dh.roadKind = [this](double px, double pz) -> std::string {
        if (!app.world || !app.tiles) return "street";
        SurfaceHit hit;
        const double y = app.tiles->heightAt(px, pz);
        return app.world->surfaceAt(px, pz, std::isfinite(y) ? y : 0, hit) && hit.edge && hit.edge->cls == MOTORWAY ? "motorway" : "street";
      };
      // (can the game set a work zone up for a site there?  Asked of the road itself: the zones of the day are made
      //  when the drive goes on, the answer is wanted now)
      // --- 2.6 lane x: every fuel a station may sell; the languages a route's name is given in ---
      dh.allFuels = [] { return svc::FUEL_ORDER(); };
      dh.languages = [] {
        std::vector<std::pair<std::string, std::string>> out;
        for (const LangInfo& l : LANGS) out.emplace_back(l.code, l.name);
        return out;
      };
      // --- 2.6 lane x: end ---
      // --- 2.6.x lane editor: a line drawn with the finger laid onto the roads (ui/pathdraw.h matchStroke), its places
      //     along it: where it begins, every 300 m (more on a long one – at most 40), where it ends ---
      dh.strokePlaces = [this](const std::vector<double>& line) {
        std::vector<patch::RoutePlace> out;
        RouteGraph* g = routeGraphNow();
        if (!g || !app.world || line.size() < 4) return out;
        const RoadSource src = roadSource(*g, netIndex.get(), *app.world);
        const std::optional<MatchedPath> m = matchStroke(line, src);
        if (!m || m->line.size() < 4) return out;
        const std::vector<float>& l = m->line;
        double total = 0;
        for (size_t i = 2; i + 1 < l.size(); i += 2) total += std::hypot(l[i] - l[i - 2], l[i + 1] - l[i - 1]);
        const double every = std::max(300.0, total / 38);
        const auto put = [&](double px, double pz) {
          patch::RoutePlace p;
          p.x = std::round(px * 100) / 100;
          p.z = std::round(pz * 100) / 100;
          SurfaceHit hit;
          const double y = app.tiles ? app.tiles->heightAt(px, pz) : 0;
          if (app.world->surfaceAt(px, pz, std::isfinite(y) ? y : 0, hit) && hit.edge && hit.edge->cls == MOTORWAY) p.road = "motorway";
          out.push_back(std::move(p));
        };
        put(l[0], l[1]);
        double run = 0, last = 0;
        for (size_t i = 2; i + 1 < l.size(); i += 2) {
          run += std::hypot(l[i] - l[i - 2], l[i + 1] - l[i - 1]);
          if (run - last >= every && total - run >= every / 2) {
            put(l[i], l[i + 1]);
            last = run;
          }
        }
        put(l[l.size() - 2], l[l.size() - 1]);
        return out;
      };
      // --- 2.6.x lane editor: end ---
      dh.worksShown = [this](double px, double pz) {
        if (!app.world || !lanes) return true;
        bool can = false, road = false;
        app.world->segmentsInBox(px - 12, pz - 12, px + 12, pz + 12, [&](Edge& e, int) {
          if (can) return;
          const std::optional<FixedWorks> site = worksSiteOn(e, px, pz, 30, e.width / 2 + 2);
          if (!site) return;
          road = true;
          can = lanes->edgeLanes[e.id] != nullptr && worksAt(e, *lanes, *site) != nullptr;
        });
        return can || !road;
      };
      more->data = std::make_shared<ed::GameDataPanel>(std::move(dh));
    }
    // --- 2.5, G1: lessons and test places – the panel of More, a lesson's sheet, a test place's with its kit ---
    {
      ed::LessonsHost lh;
      lh.editor = editor.get();
      lh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      lh.redraw = [this] {
        if (!editorShell) return;
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        // (while pieces are put on a test place the picture is free: the panel shuts)
        if (m && m->lessons && !m->lessons->tool.empty()) editorShell->openPanel("");
        else if (m && m->lessons && m->lessons->reopen) {
          m->lessons->reopen = false;
          editorShell->openPanel("lessons");
        } else editorShell->refresh();
      };
      lh.goTo = [this](double gx, double gz) {
        if (editorShell) editorShell->lookAt(gx, gz);
      };
      lh.center = [this] { return editorShell ? editorShell->focus() : std::array<double, 2>{0, 0}; };
      lh.ownLessons = [this] {
        std::vector<std::pair<std::string, std::string>> out;
        for (const LessonDef& l : LESSONS) out.emplace_back(l.id, tr("lesson." + l.id + ".title", settings.lang));
        return out;
      };
      lh.ownLesson = [](const std::string& id) {
        patch::LessonRule r;
        for (const LessonDef& l : LESSONS) {
          if (l.id != id) continue;
          r.kind = l.kind == "exam" ? "exam" : l.kind == "yard" ? "yard" : "route";
          for (const std::string& tg : l.targets)
            if (std::find(patch::LESSON_TARGETS.begin(), patch::LESSON_TARGETS.end(), tg) != patch::LESSON_TARGETS.end()) r.targets.push_back(tg);
          if (l.drills) r.drills = *l.drills;
          if (l.tasks) r.tasks = *l.tasks;
          if (l.vehicles) r.vehicles = *l.vehicles;
          else if (l.vehicle) r.vehicles = {*l.vehicle};
          // (the basics, the tram, the bus: no steps of these kinds – a change of them is a lesson on the road)
          if (r.kind == "route" && r.targets.empty()) r.targets = {"rbl", "home"};
        }
        return r;
      };
      lh.routes = [this] {
        std::vector<std::pair<std::string, std::string>> out;
        for (const RoutePreset& r : routePresets()) out.emplace_back(r.id, routeNameOf(r.id, settings.lang) ? *routeNameOf(r.id, settings.lang) : tr("routes." + r.id + ".name", settings.lang));
        return out;
      };
      lh.drillName = [this](const std::string& id) { return tr("drill." + id + ".name", settings.lang); };
      lh.vehicleName = [this](const std::string& kind) {
        const VehicleDef* d = VEHICLES.find(kind);
        return d ? tr(d->name, settings.lang) : kind;
      };
      lh.faultName = [this](const std::string& id) { return tr("v." + id + ".title", settings.lang); };  // (2.6 lane x: a lesson's pass conditions)
      lh.taskName = [this](const std::string& id) {
        const std::string lesson = id == "couple" ? "ceCouple" : id == "corner" ? "ceCorner" : "ceRamp";
        return tr("lesson." + lesson + ".title", settings.lang);
      };
      lh.languages = [] {
        std::vector<std::pair<std::string, std::string>> out;
        for (const LangInfo& l : LANGS) out.emplace_back(l.code, l.name);
        return out;
      };
      // --- 2.6.x lane editor: a lesson's own route – drawn (or tapped) with the route tool of "Set routes" ---
      lh.drawRoute = [this](std::function<void(std::vector<patch::RoutePlace>)> done) {
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        if (m && m->data) m->data->beginRouteFor(std::move(done));
      };
      // --- 2.6.x lane editor: end ---
      lh.play = [this](const std::string& id) {
        // (the work in progress is in force while playing: the lesson is there as it is now)
        leaveEditor("");
        begin(id, 0, false);
      };
      more->lessons = std::make_shared<ed::LessonsUi>(std::move(lh));
    }
    // --- 2.5, G1: end ---
    // --- 2.5, G3: the overlap page – maps combined and split, the plan handed out for maptool ---
    {
      ed::MapsHost mh;
      mh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      mh.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      mh.lang = [this] { return settings.lang; };
      mh.world = [this]() -> std::shared_ptr<WorldLayer> {
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        if (!m) return nullptr;
        if (!m->mapsWorld) {
          // (a layer of its own: the big map's is made and handed to it when the map is first opened)
          m->mapsWorld = std::make_shared<WorldLayer>();
          const bool site = app.regionId.empty() && app.world;
          const WorldMetaJson meta = site ? app.world->json.meta : WorldMetaJson{};
          const std::weak_ptr<EditorMore> weak = m;
          mapsWorldLoad(m->mapsWorld, site ? std::array<double, 4>{meta.minX, meta.minZ, meta.maxX, meta.maxZ} : std::array<double, 4>{0, 0, 0, 0}, site ? meta.name : std::string(), weak, this).detach();
        }
        return m->mapsWorld;
      };
      mh.index = [this](const ed::PlanRegion& r) -> Task<std::optional<MapIndexJson>> {
        const std::string url = r.id.empty() ? app.baseUrl + "map.json" : std::string(MAP_ASSETS_URL) + r.map;
        return mapsIndexRead(url);
      };
      more->maps = std::make_shared<ed::MapsUi>(std::move(mh));
    }
    // --- 2.5, G3: end ---
    // --- lane B (R4): parking, paths and pavements, the ground's cover ---
    {
      ed::GroundUiHost gh;
      gh.editor = editor.get();
      gh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      gh.redraw = [this] {
        if (!editorShell) return;
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        // (while something is drawn the picture is free: the panel shuts)
        if (m && m->ground && !m->ground->tool.empty()) editorShell->openPanel("");
        else editorShell->refresh();
      };
      gh.goTo = [this](double gx, double gz) {
        if (editorShell) editorShell->lookAt(gx, gz);
      };
      gh.reach = [this] { return editorShell ? std::max(0.6, editorShell->metresPerPixel() * 22) : 3.0; };
      gh.viewYaw = [this] { return editorShell ? editorShell->view.yaw : 0.0; };
      gh.areaInspector = [this](const dom::El& into, const ed::Thing& thing) { editorAreas->inspector(into, thing); };
      gh.reshape = [this] { return editorAreas->beginReshape(); };
      more->ground = std::make_shared<ed::GroundUi>(std::move(gh));
    }
    // --- 2.6 lane x: the world runs or stands still while one edits ---
    shell.worldRuns = [this] { return editorWorldRuns; };
    shell.setWorldRuns = [this](bool on) { editorWorldRuns = on; };
    shell.commands.push_back(ed::ShellCommand{"ed.x26.world.runs", "ed.x26.world.hint", "world runs traffic people lights time pause stand still move simulate", "tickOn", [this] {
                                                editorWorldRuns = !editorWorldRuns;
                                                if (editorShell) editorShell->say(ed::text(editorWorldRuns ? "ed.x26.world.on" : "ed.x26.world.off", settings.lang));
                                              }});
    // --- 2.6 lane x: end ---
    // --- 2.6 lane s: what the search of "More" finds that is no entry of a panel (ui/editor/commands.h) – the things
    //     the user asked for and did not find: a thing's collision, a door in a house, several things moved together ---
    shell.commands.push_back(ed::ShellCommand{"ed.s26.cmd.collision", "ed.s26.cmd.collisionHint", "collision collide hitbox box collider obstacle barrier", "collision", [this] {
                                                if (editor && !editor->layerShown("collision")) editor->showLayer("collision", true);
                                              }});
    shell.commands.push_back(ed::ShellCommand{"ed.s26.cmd.door", "ed.s26.cmd.doorHint", "door entrance window balcony house building wall", "edit", nullptr});
    shell.commands.push_back(ed::ShellCommand{"ed.s26.cmd.several", "ed.s26.cmd.severalHint", "select several multiple many multi group move together", "move", [this] {
                                                if (editorShell && editorShell->selectBtn) editorShell->selectBtn.click();
                                              }});
    shell.commands.push_back(ed::ShellCommand{"ed.layers", "", "layers show hide visible collision", "tickOn", [this] {
                                                if (editorShell && editorShell->layersBtn) editorShell->layersBtn.click();
                                              }});
    shell.commands.push_back(ed::ShellCommand{"ed.s26.cmd.tips", "", "help tips hints cards first use", "check", [this] {
                                                if (!editorShell) return;
                                                editorShell->tips.forget();
                                                editorShell->refresh();
                                              }});
    // --- 2.6 lane s: end ---
    shell.more.push_back(ed::ShellMore{"parking", "ed.park.title", [this] { editorShell->openPanel("parking"); }});
    shell.more.push_back(ed::ShellMore{"path", "ed.path.title", [this] { editorShell->openPanel("paths"); }});
    shell.more.push_back(ed::ShellMore{"brush", "ed.ground.title", [this] { editorShell->openPanel("ground"); }});
    shell.panels["parking"] = [more](const dom::El& into) { more->ground->parkingPanel(into); };
    shell.panels["paths"] = [more](const dom::El& into) { more->ground->pathsPanel(into); };
    shell.panels["ground"] = [more](const dom::El& into) { more->ground->groundPanel(into); };
    shell.inspectors["path"] = [more](const dom::El& into, const ed::Thing& thing) { more->ground->pathInspector(into, thing); };
    // --- lane B (R4): end ---
    // --- lane C (R5): the terrain – brushes, mountains, ramps; the ground under a road ---
    {
      ed::TerrainUiHost th;
      th.editor = editor.get();
      th.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      th.redraw = [this] {
        if (!editorShell) return;
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        // (while a tool is armed the picture is free: the panel shuts)
        if (m && m->terrain && !m->terrain->tool.empty()) editorShell->openPanel("");
        else editorShell->refresh();
      };
      more->terrain = std::make_shared<ed::TerrainUi>(std::move(th));
    }
    shell.more.push_back(ed::ShellMore{"mountain", "ed.ter.title", [this] { editorShell->openPanel("terrain"); }});
    shell.panels["terrain"] = [more](const dom::El& into) { more->terrain->panel(into); };
    // --- lane C (R5): end ---
    // --- 2.4, lane t: rails, stops and lines – the panel of More, the sheets of a track, a stop, a line ---
    {
      ed::TransitUiHost th;
      th.editor = editor.get();
      th.rails = [this] { return railEditor(*this); };
      th.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      th.redraw = [this] {
        if (!editorShell) return;
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        // (while places are tapped the picture is free: the panel shuts)
        if (m && m->transit && !m->transit->tool.empty()) editorShell->openPanel("");
        else editorShell->refresh();
      };
      th.goTo = [this](double gx, double gz) {
        if (editorShell) editorShell->lookAt(gx, gz);
      };
      th.reach = [this] { return editorShell ? std::max(0.6, editorShell->metresPerPixel() * 22) : 3.0; };
      th.streetName = [this](double px, double pz) -> std::string {
        if (!app.world) return "";
        SurfaceHit near;
        return app.world->nearestRoad(px, pz, 60, 0, near) && near.edge ? near.edge->name : "";
      };
      th.onRoad = [this](double px, double py, double pz) {
        if (!app.world) return false;
        SurfaceHit hit;
        return app.world->surfaceAt(px, pz, py + 1.5, hit) && hit.zone == 0;
      };
      more->transit = std::make_shared<ed::TransitUi>(std::move(th));
    }
    shell.more.push_back(ed::ShellMore{"rail", "ed.tr.title", [this] { editorShell->openPanel("transit"); }});
    // --- 2.5.0, lane z: the buses' lines – in the same panel, their sheet ---
    {
      ed::BusLinesUiHost bh;
      bh.editor = editor.get();
      bh.buses = [this] { return busEditor(*this); };
      bh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      bh.redraw = [this] {
        if (!editorShell) return;
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        // (while stops are tapped the picture is free: the panel shuts)
        if (m && m->buses && !m->buses->tool.empty()) editorShell->openPanel("");
        else editorShell->refresh();
      };
      bh.view = [this]() -> std::array<double, 2> {
        if (!editorShell) return {0, 0};
        return {editorShell->view.x, editorShell->view.z};
      };
      bh.reach = [this] { return editorShell ? std::max(0.6, editorShell->metresPerPixel() * 22) : 3.0; };
      // --- 2.6 lane n --- (a stop of a line where no bus stop is: made with the line, a bus stop with what stops have)
      bh.newStop = [this](double px, double pz) {
        ed::RailEditor* re = railEditor(*this);
        if (!re) return false;
        std::string name;
        SurfaceHit near;
        if (app.world && app.world->nearestRoad(px, pz, 60, 0, near) && near.edge) name = near.edge->name;
        if (name.empty()) name = ed::text("ed.kind.stop", settings.lang);
        if (!re->addStop(px, pz, name, STOP_FLAG_BUS, STOP_FLAG_SHELTER | STOP_FLAG_BENCH | STOP_FLAG_BIN | STOP_FLAG_BOARD | STOP_FLAG_LIT)) return false;
        re->now();
        return true;
      };
      // --- lane n: end ---
      more->buses = std::make_shared<ed::BusLinesUi>(std::move(bh));
    }
    shell.panels["transit"] = [more](const dom::El& into) {
      more->transit->panel(into);
      more->buses->panel(into);
    };
    shell.inspectors["busline"] = [more](const dom::El& into, const ed::Thing& thing) { more->buses->lineInspector(into, thing); };
    // --- lane z: end ---
    shell.inspectors["rail"] = [more](const dom::El& into, const ed::Thing& thing) { more->transit->railInspector(into, thing); };
    shell.inspectors["stop"] = [more](const dom::El& into, const ed::Thing& thing) { more->transit->stopInspector(into, thing); };
    shell.inspectors["line"] = [more](const dom::El& into, const ed::Thing& thing) { more->transit->lineInspector(into, thing); };
    // --- lane t: end ---
    // (lane A, R2: a new road – from a street to a footway)
    shell.more.push_back(ed::ShellMore{"road", "ed.road.new", [more] { more->roads->beginNew(); }});
    shell.more.push_back(ed::ShellMore{"area", "ed.area.title", [this] { editorShell->openPanel("areas"); }});
    shell.more.push_back(ed::ShellMore{"fuel", "ed.kind.price", [this] { editorShell->openPanel("prices"); }});
    shell.more.push_back(ed::ShellMore{"route", "ed.route.title", [this] { editorShell->openPanel("routes"); }});
    shell.more.push_back(ed::ShellMore{"lesson", "ed.les.title", [this] { editorShell->openPanel("lessons"); }});  // (2.5, G1)
    shell.panels["lessons"] = [more](const dom::El& into) { more->lessons->panel(into); };  // (2.5, G1)
    shell.more.push_back(ed::ShellMore{"join", "ed.maps.title", [this] { editorShell->openPanel("maps"); }});  // (2.5, G3)
    shell.panels["maps"] = [more](const dom::El& into) { more->maps->panel(into); };  // (2.5, G3)
    // --- 2.5 (lane nm – G2): "This map" on a map made in the editor (world/newmap.h, ui/editor/newmap.h) ---
    if (const std::string mapId = newMapOfRegion(app.regionId); !mapId.empty()) {
      ed::NewMapUiHost nh;
      nh.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      nh.redraw = [this] {
        if (editorShell) editorShell->refresh();
      };
      nh.id = mapId;
      nh.center = [this] { return editorShell ? editorShell->focus() : std::array<double, 2>{0, 0}; };
      nh.viewYaw = [this] { return editorShell ? editorShell->view.yaw : 0.0; };
      nh.changed = [this](const NewMapSpec& m) {
        // (the next drive starts there – the map's index is made of the map when it is next loaded)
        if (!app.world) return;
        app.world->json.meta.name = m.name;
        std::vector<SpawnJson>& spawns = app.world->json.spawns;
        if (spawns.empty()) spawns.emplace_back();
        spawns[0].name = m.name;
        spawns[0].x = m.startX;
        spawns[0].z = m.startZ;
        spawns[0].yaw = m.startYaw;
        spawns[0].kind = "street";
      };
      nh.share = [this](const NewMapSpec& m) {
        if (!patchStore) patchStore = std::make_shared<patch::PatchStore>();
        std::shared_ptr<const patch::PatchDoc> work = editor && !editor->session.empty() ? editor->session.doc(true, VERSION) : nullptr;
        return ed::newMapShare(m, *patchStore, std::move(work), VERSION);
      };
      nh.canSend = [this] { return !mapReportServer(settings.server).empty(); };
      nh.send = [this, mapId](std::shared_ptr<const patch::PatchDoc> doc) {
        const std::string server = mapReportServer(settings.server);
        return ed::sendNewMap(std::move(doc), newMapRegion(mapId), server, mapReportToken(server));
      };
      // --- 2.6 lane x: another player's map file merged into this one ---
      nh.merge = [this, mapId](const Bytes& file, std::string* why) -> std::optional<NewMapSpec> {
        if (!patchStore) patchStore = std::make_shared<patch::PatchStore>();
        const std::optional<NewMapSpec> now = newMapById(mapId);
        if (!now) return std::nullopt;
        return ed::mergeNewMapFile(*now, file, *patchStore, why);
      };
      // --- 2.6 lane x: end ---
      more->newmap = std::make_shared<ed::NewMapUi>(std::move(nh));
      shell.more.push_back(ed::ShellMore{"map", "ed.nm.title", [this] { editorShell->openPanel("newmap"); }});
      shell.panels["newmap"] = [more](const dom::El& into) {
        if (more->newmap) more->newmap->panel(into);
      };
    }
    // --- lane nm: end ---
    shell.panels["prices"] = [more](const dom::El& into) { more->data->pricesPanel(into); };
    shell.panels["routes"] = [more](const dom::El& into) { more->data->routesPanel(into); };
    shell.placeDrag = [this, more](int phase, double px, double py, double pz) {
      if (more->coll->dragged(phase, px, py, pz)) return true;  // (2.6 lane x: a corner of the selected collision box pulled)
      if (more->data->dragged(phase, px, py, pz)) return true;  // (2.6.x lane editor: a route drawn with the finger)
      return more->terrain->dragged(phase, px, py, pz) || more->ground->dragged(phase, px, py, pz) || more->roads->dragged(phase, px, py, pz) || editorAreas->dragged(phase, px, py, pz);  // (lane B, R4: painting the ground)
    };
    // --- 2.6.x maps lane: the selected bridge's deck (tunnel's road) taken in the picture and pulled up or down ---
    shell.rayDrag = [this, deck = std::make_shared<ed::DeckDrag>()](int phase, const Vector3& o, const Vector3& d) {
      return editor && ed::deckDragged(*editor, *deck, phase, o, d, [this](double by) {
               if (!editorShell) return;
               char m[24];
               std::snprintf(m, sizeof m, "%+.1f", by);
               editorShell->say(ed::text("ed.mp.deckBy", settings.lang, {{"m", std::string(m)}}));
             });
    };
    // --- maps lane: end ---
    shell.more.push_back(ed::ShellMore{"note", "ed.note.title", [this] { editorShell->openPanel("notes"); }});
    // --- lane C (S6, second part): the picture from the air, the snapping sheet ---
    shell.more.push_back(ed::ShellMore{"aerial", "ed.aerial.title", [this] { editorShell->openPanel("aerial"); }});
    shell.more.push_back(ed::ShellMore{"snap", "ed.snap.title", [this] { editorShell->openPanel("snap"); }});
    shell.panels["aerial"] = [more](const dom::El& into) {
      if (more->aerial) more->aerial->panel(into);
    };
    shell.panels["snap"] = [this](const dom::El& into) { editorNotes->snapPanel(into); };
    shell.snap = [this, more](double px, double pz) -> std::array<double, 2> {
      const ed::SnapSettings& snap = editorNotes->snap;
      if (!snap.any() || !editorShell) return {px, pz};
      // the corners there are to cling to: of every area, of the outline being drawn or changed (but not the corner in hand)
      std::vector<double> corners, before;
      if (snap.corners) {
        for (const patch::AreaRule& a : editor->areas()) corners.insert(corners.end(), a.ring.begin(), a.ring.end());
        corners.insert(corners.end(), editorAreas->points.begin(), editorAreas->points.end());
        for (size_t i = 0; i + 1 < editorAreas->shape.size(); i += 2)
          if (static_cast<int>(i / 2) != editorAreas->corner) corners.insert(corners.end(), {editorAreas->shape[i], editorAreas->shape[i + 1]});
      }
      // the line being drawn, for the angle's steps: an outline, the tape, a route's places
      if (editorAreas->drawing) before = editorAreas->points;
      else if (editorNotes->measuring)
        for (size_t i = 0; i + 2 < editorNotes->tape.size(); i += 3) before.insert(before.end(), {editorNotes->tape[i], editorNotes->tape[i + 2]});
      else if (more->data->drawing)
        for (const patch::RoutePlace& p : more->data->places) before.insert(before.end(), {p.x, p.z});
      const ed::Snapped to = ed::snapPlace(app.world, snap, px, pz, editorShell->metresPerPixel() * 16, corners, before);
      return {to.x, to.z};
    };
    shell.panels["areas"] = [this](const dom::El& into) { editorAreas->panel(into); };
    shell.panels["notes"] = [this](const dom::El& into) { editorNotes->panel(into); };
    // (lane B, R4: a parking area has an inspector of its own – the others lane C's)
    shell.inspectors["area"] = [more](const dom::El& into, const ed::Thing& thing) { more->ground->areaInspector(into, thing); };
    // (one tool at a time takes the taps: an outline being drawn, or the tape)
    // (the tools that are armed come first – a route being laid, the tape –; an area's line is picked last)
    shell.placeTap = [this, more](double px, double py, double pz) {
      if (more->placedVehs->tapped(px, py, pz)) return true;  // (3.0.0: placed vehicle)
      if (more->placedPeds->tapped(px, py, pz)) return true;  // (2.8.0: placed pedestrian)
      if (more->garages->tapped(px, py, pz)) return true;  // (2.6 lane g: a garage put down where one taps)
      if (more->assets->tapped(px, py, pz)) return true;  // (lane G, B4: a model put down where one taps)
      if (more->surface->tapped(px, py, pz)) return true;  // (2.6, lane t: a picture onto what is tapped)
      // (lane F: a box or post being put down or moved takes the tap first; the Collision layer's lines before an area's.
      //  2.3.0: one chain – the merges of lanes B and C had put a return of their own above this, so it never ran)
      if (!more->coll->tool.empty()) return more->coll->tapped(px, py, pz);
      if (more->lessons->tapped(px, py, pz)) return true;  // (2.5, G1: a piece of the kit put on a test place)
      return (more->aerial && more->aerial->tapped(px, py, pz)) || more->terrain->tapped(px, py, pz) || more->ground->tapped(px, py, pz) ||
             more->roads->tapped(px, py, pz) || more->data->tapped(px, py, pz) || editorNotes->tapped(px, py, pz) || more->coll->tapped(px, py, pz) ||
             editorAreas->tapped(px, py, pz) || more->buses->tapped(px, py, pz) /* 2.5.0, lane z */ || more->transit->tapped(px, py, pz);  // (2.4, lane t: a tool of the tracks – or a track, a stop beside the roads)
    };
    shell.toolBar = [this, more](const dom::El& into) {
      more->roads->toolBar(into);
      more->ground->toolBar(into);  // (lane B, R4)
      more->terrain->toolBar(into);  // (lane C, R5)
      editorAreas->toolBar(into);
      editorNotes->toolBar(into);
      more->data->toolBar(into);
      if (more->aerial) more->aerial->toolBar(into);
      more->coll->toolBar(into);  // (lane F)
      more->assets->toolBar(into);  // (lane G, B4)
      more->surface->toolBar(into);  // (2.6, lane t)
      more->transit->toolBar(into);  // (2.4, lane t)
      more->buses->toolBar(into);  // (2.5.0, lane z)
      more->lessons->toolBar(into);  // (2.5, G1)
      more->place->toolBar(into);  // (2.6 lane p: "tap the wall")
      more->garages->toolBar(into);  // (2.6 lane g: a garage or a garage's door being put down)
      more->placedPeds->toolBar(into);  // (2.8.0: placing a pedestrian)
      more->placedVehs->toolBar(into);  // (3.0.0: placing a vehicle)
    };
    shell.outlines = [this, more] {
      std::vector<ed::ShellOutline> all = editorAreas->outlines();
      for (ed::ShellOutline& o : more->roads->outlines()) all.push_back(std::move(o));
      for (ed::ShellOutline& o : more->junctions->outlines()) all.push_back(std::move(o));
      for (ed::ShellOutline& o : editorNotes->outlines()) all.push_back(std::move(o));
      for (ed::ShellOutline& o : more->data->outlines()) all.push_back(std::move(o));
      for (ed::ShellOutline& o : more->ground->outlines()) all.push_back(std::move(o));  // (lane B, R4)
      for (ed::ShellOutline& o : more->terrain->outlines()) all.push_back(std::move(o));  // (lane C, R5)
      for (ed::ShellOutline& o : more->coll->outlines()) all.push_back(std::move(o));  // (lane F)
      for (ed::ShellOutline& o : more->findings->outlines()) all.push_back(std::move(o));  // (lane D, R6)
      for (ed::ShellOutline& o : more->dims->outlines()) all.push_back(std::move(o));  // (2.6 lane x)
      if (more->aerial)
        for (ed::ShellOutline& o : more->aerial->outlines()) all.push_back(std::move(o));  // (2.6 lane x: the world's outlines over the picture)
      for (ed::ShellOutline& o : more->rules->outlines()) all.push_back(std::move(o));  // (lane H, N7)
      for (ed::ShellOutline& o : more->transit->outlines()) all.push_back(std::move(o));  // (2.4, lane t)
      for (ed::ShellOutline& o : more->buses->outlines()) all.push_back(std::move(o));  // (2.5.0, lane z)
      for (ed::ShellOutline& o : more->lessons->outlines()) all.push_back(std::move(o));  // (2.5, G1)
      for (ed::ShellOutline& o : more->assist->outlines()) all.push_back(std::move(o));  // (2.6 lane p: what the selected thing stands too near to)
      for (ed::ShellOutline& o : more->placedPeds->outlines()) all.push_back(std::move(o));  // (2.8.0: zone outline for selected zone pedestrian)
      return all;
    };
    shell.inspectorExtra = [this, more](const dom::El& into, const ed::Thing& thing) {
      // (lane A, R2: a road's structure – delete, its line, cut, join, junctions made one)
      more->roads->inspector(into, thing);
      // (lane C, R3: its junctions, and what lies along it)
      more->junctions->roadExtra(into, thing);
      // (lane B, R4: a footway's width and surface)
      more->ground->roadExtra(into, thing);
      // (lane C, R5: the ground under it, and it onto the ground)
      more->terrain->roadExtra(into, thing);
      // (S7: road works exactly here; the area this lies in; the fuel station this stands at)
      more->data->roadExtra(into, thing);
      editorAreas->extra(into, thing);
      more->data->stationExtra(into, thing, [this] { editorShell->openPanel("prices"); });
      // (lane F: its collision; the cross-section of this road onto the others selected)
      more->coll->extra(into, thing);
      more->assets->extra(into, thing);  // (lane G, B4: its model, its size; a building's pictures)
      // --- 2.6 lane p: what it stands too near to; its exact place, attach to, select several ---
      more->assist->extra(into, thing);
      more->place->extra(into, thing);
      // --- 2.6 lane p: end ---
      more->surface->extra(into, thing);  // (2.6, lane t: a picture on its surfaces)
      // --- 2.6 lane g: a garage's choices, a model's "It opens"; "Fill this garage", a filling's things ---
      more->garages->extra(into, thing);
      more->placedPeds->extra(into, thing);  // (2.8.0: placed pedestrian pose / periodic / zone / timeline controls)
      more->placedVehs->extra(into, thing);  // (3.0.0: placed vehicle doors / tarp / cargo / people controls)
      more->scatter->extra(into, thing);
      // --- 2.6 lane g: end ---
      more->patterns->roadExtra(into, thing);
      more->findings->inspector(into, thing);  // (lane D, R6: its findings and their fixes)
      more->dims->extra(into, thing);  // (2.6 lane x: its distances to the kerb, the wall, the nearest thing)
      more->transit->roadExtra(into, thing);  // (2.4, lane t: the track that runs in it)
      if (thing.kind != "edge" || !app.world || ed::signalNear(*app.world, thing.x, thing.z, 45) < 0) return;
      const double x = thing.x, z = thing.z;
      into.append(ed::iconButton("ed-wide ed-sig-here", "signal", ed::text("ed.sig.here", settings.lang), "", [this, x, z] { editor->selectSignalNear(x, z, 45); }));
    };
    // --- 2.6 lane c: the panels "Views" (saved cameras, pictures) and "Scenes and movies", the bar's camera button ---
    editorLaneC(shell);
    // --- end 2.6 lane c ---
    editorShell = std::make_shared<ed::Shell>(std::move(shell));
    // --- lane F (B3, B5): "Add" gets the barrier, the post and the stamps; several things their collision, mirror, a stamp, a facade ---
    {
      const std::weak_ptr<EditorMore> weak = more;
      const auto close = [this] {
        if (editorShell) editorShell->closePanel();
      };
      editorShell->things->addMore = [weak, close](const dom::El& grid) {
        if (const std::shared_ptr<EditorMore> m = weak.lock()) {
          m->coll->addTiles(grid, close);
          m->patterns->addTiles(grid, close);
          m->assets->addTiles(grid, close);  // (lane G, B4)
          m->garages->addTiles(grid, close);  // (2.6 lane g: a garage, a garage's door on a wall)
          m->placedPeds->addTiles(grid, close);  // (2.8.0: placeable person)
          m->placedVehs->addTiles(grid, close);  // (3.0.0: placeable vehicle)
        }
      };
      editorShell->things->manyMore = [weak](const dom::El& into, const std::vector<ed::Thing>& things) {
        if (const std::shared_ptr<EditorMore> m = weak.lock()) {
          m->coll->many(into, things);
          m->patterns->many(into, things);
          m->assets->many(into, things);  // (lane G, B4)
          m->place->many(into, things);  // (2.6 lane p: offset, turn, size, line, group)
        }
      };
      // --- 2.6 lane g: "Fill an area" with random things of a set ---
      editorShell->things->setPanel = [weak](const dom::El& into) {
        if (const std::shared_ptr<EditorMore> m = weak.lock()) m->scatter->areaTool(into);
      };
      editorShell->things->setFill = [weak](const std::vector<double>& outline) {
        const std::shared_ptr<EditorMore> m = weak.lock();
        return m && m->scatter->fillOutline(outline);
      };
      // --- 2.6 lane g: end ---
      editorShell->things->oneMore = [weak](const dom::El& into) {
        if (const std::shared_ptr<EditorMore> m = weak.lock()) m->patterns->one(into);
      };
    }
    // --- lane F: end ---
    // --- lane C (S6, second part): the picture from the air – a layer of the screen, under everything else of it ---
    {
      ed::AerialHost ah;
      ah.editor = editor.get();
      ah.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
      ah.redraw = [this] {
        if (!editorShell) return;
        const std::shared_ptr<EditorMore> m = editorMore(*this);
        // (while the picture is fitted by taps the panel is out of the way)
        if (m && m->aerial && m->aerial->fitting) editorShell->openPanel("");
        else editorShell->refresh();
      };
      ah.root = editorShell->root;
      ah.above = editorShell->outlineLayer;
      ah.ui = ui;
      ah.canvas = app.canvas;
      ah.view = [this]() -> const ed::EditCamera* { return editorShell ? &editorShell->view : nullptr; };
      ah.setTop = [this](bool top) {
        if (editorShell) editorShell->view.setTop(top);
      };
      ah.metresPerPixel = [this] { return editorShell ? editorShell->metresPerPixel() : 0.0; };
      ah.origin = [this] { return app.world ? std::array<double, 2>{app.world->json.meta.originE, app.world->json.meta.originN} : std::array<double, 2>{0, 0}; };
      // --- 2.6.x lane editor: the picture laid onto the ground ---
      ah.scene = app.scene;
      ah.heightAt = [this](double hx, double hz) { return app.tiles ? app.tiles->heightAt(hx, hz) : JS_NAN; };
      // --- 2.6.x lane editor: end ---
      more->aerial = std::make_shared<ed::AerialPanel>(std::move(ah));
      const std::weak_ptr<EditorMore> weak = more;
      editorShell->onFrame = [weak](Camera& cam) {
        const std::shared_ptr<EditorMore> m = weak.lock();
        if (m && m->aerial) m->aerial->frame(cam);
        // (lane D, R6: the validation goes on a little every picture)
        if (m && m->findings) m->findings->tick(plat::nowMs());
      };
      // (what is made while the picture is shown is traced from it: the patch says so)
      editor->tracing = [weak]() -> std::vector<ed::TraceSource> {
        const std::shared_ptr<EditorMore> m = weak.lock();
        return m && m->aerial ? m->aerial->tracing() : std::vector<ed::TraceSource>();
      };
    }
    ed::PatchesHost pm;
    pm.editor = editor.get();
    pm.into = editorShell->dialog;
    pm.t = [this](const std::string& key, const TrParams& params) { return ed::text(key, settings.lang, params); };
    pm.goTo = [this](double gx, double gz) {
      if (editorShell) editorShell->lookAt(gx, gz);
    };
    pm.prefs = [this] { return ed::SavePrefs{settings.editorSave, settings.editorUseMine, settings.editorAuthor, settings.editorLicenceOk}; };
    pm.setPrefs = [this](const ed::SavePrefs& p) {
      settings.editorSave = p.mode;
      settings.editorUseMine = p.useMine;
      settings.editorAuthor = p.author.substr(0, 80);
      settings.editorLicenceOk = p.licenceOk;
      saveSettings(settings);
    };
    pm.hasServer = [this] { return !mapReportServer(settings.server).empty(); };
    // (S5, second part: the server's word on the patches that were sent – and its list of those that are part of the map)
    pm.refreshStates = [this]() -> Task<int> {
      const std::string server = mapReportServer(settings.server);
      return patch::refreshPatchStates(patchStore, server, mapReportToken(server));
    };
    pm.send = [this](std::string id) {
      const std::string server = mapReportServer(settings.server);
      return patch::sendPatch(patchStore, std::move(id), server, mapReportToken(server));
    };
    editorPatches = std::make_shared<ed::PatchesPanel>(std::move(pm));
    // --- end lane C ---
  }
  // (lane C, S5 second part: what the server says of the patches that were sent – asked whenever the editor is opened;
  //  nothing is asked while none was sent)
  if (const std::string server = mapReportServer(settings.server); !server.empty() && patchStore) patch::refreshPatchStates(patchStore, server, mapReportToken(server)).detach();
  if (worldTap) worldTap->hide();
  state = "edit";
  input->enabled = false;
  hud->hideOverlay();
  hud->setHudVisible(false);
  editorShell->open(x, y, z);
}

// --- G4 (2.5): the review queue's "Look on the map" ---
std::string Game::reviewPatch(const std::string& region, const Bytes& file, bool hasBox, double x, double z) {
  if (!app.tiles || !app.map || state == "menu" || state == "loading") return "net.pq.lookNoMap";
  if (region != app.regionId) return "net.pq.lookOtherMap";
  patch::PatchDoc peek;
  if (!patch::readPatch(file, peek)) return "net.pq.notPatch";
  if (!settings.editor) return "net.pq.lookNotNow";
  // (from the pause menu, where the settings and so the admin's panels are: the drive goes on first)
  if (state == "pause") resume();
  if (state != "edit") {
    if (!canEdit()) return "net.pq.lookNotNow";
    // (a patch without a box: where the player is)
    const std::array<double, 2> at = hasBox ? std::array<double, 2>{x, z} : std::array<double, 2>{mpos[0], mpos[2]};
    const double y = app.tiles->heightAt(at[0], at[1]);
    enterEditor(at[0], std::isfinite(y) ? y : mpos[1], at[1]);
  } else if (hasBox && editorShell) {
    editorShell->lookAt(x, z);
  }
  if (!editor || !patchStore) return "net.pq.lookNotNow";
  // (the admin's own patch of that id is not replaced by the queue's copy: it is looked at as it is)
  const patch::StoredPatch* have = patchStore->byId(peek.id);
  std::string id = peek.id;
  if (!have || have->review) {
    std::string why;
    id = editor->importPatch(file, &why);
    if (id.empty()) {
      plat::warn("[review] " + peek.id + " could not be looked at: " + why);
      return "net.pq.lookFailed";
    }
    patchStore->markReview(id);
  }
  // (the patch manager with the applier's report of this patch on this map)
  if (editorPatches) editorPatches->openOn(id);
  return "";
}

void Game::reviewDone(const std::string& id) {
  const patch::StoredPatch* have = patchStore ? patchStore->byId(id) : nullptr;
  if (!have || !have->review) return;
  if (editor) editor->deletePatch(id);
  else patchStore->remove(id);
  if (editorPatches && editorPatches->shown()) editorPatches->draw();
}
// --- end G4 ---

void Game::leaveEditor(const std::string& saved) {
  if (state != "edit") return;
  if (editorPatches) editorPatches->close();
  if (editorAreas && editorAreas->drawing) editorAreas->cancel();
  if (editorAreas && editorAreas->reshaping) editorAreas->cancelReshape();
  if (const std::shared_ptr<EditorMore> more = editorMore(*this)) {
    if (more->data->drawing) more->data->cancelRoute();
    if (more->aerial) more->aerial->close();
    if (more->assets) more->assets->cancel();  // (lane G, B4)
    if (more->surface) more->surface->cancel();  // (2.6, lane t)
    if (more->surface) more->surface->dress = false;
    if (editorShell) editorShell->lockView = false;
    // (2.6, lane t: an HDRI was the sky of the editing session only – the game's own sky again)
    if (more->skyDome) {
      if (app.sky.dome) app.sky.dome->remove(more->skyDome);
      more->skyDome = nullptr;
      if (more->assets) more->assets->skyName.clear();
    }
    if (more->lessons && !more->lessons->tool.empty()) more->lessons->cancel();  // (2.5, G1)
  }
  if (editorNotes && editorNotes->measuring) editorNotes->endMeasure();
  editorRun = false;
  editorWorldRuns = false;  // (2.6 lane x)
  if (editorShell) editorShell->close();
  if (editor) {
    editor->select(std::nullopt);
    // (what was hidden to work is there again for the drive)
    for (const ed::LayerInfo& l : ed::layerList())
      if (!editor->layerShown(l.id) && l.id != "collision") editor->showLayer(l.id, true);
  }
  hud->setHudVisible(true);
  input->enabled = true;
  state = "drive";
  camSnap = true;
  app.canvas.focus();
  if (editorNetChanged) {
    editorNetChanged = false;
    // the roads under the vehicle may be other roads now: into its lane anew, where it stands
    if (!walker && !aircraft && !tram && vehicle) {
      vehicle->getModelPosition(mpos.data());
      const std::optional<Spot> spot = freeSpot(mpos[0], mpos[2], vehicle->yaw, 0);
      if (spot && std::isfinite(spot->y) && jsHypot(spot->x - mpos[0], spot->z - mpos[2]) < 30) {
        putOnRoad(*spot);
        path->breakLine();
      }
    }
  }
  if (!saved.empty()) {
    tipText = saved;
    tipUntil = time + 6;
  }
}

/**
 * (lane C, S4) A controller's record was changed: the running lights read it again; its green arrows are worked
 * out anew; and where "out of order" is another answer now, its junctions are put together anew – a junction whose
 * lights are out is ruled by its signs (World::lightsOut is asked when a junction is completed).
 */
void Game::editorSignalChanged(int controller) {
  if (!signals || !app.map || !lanes) return;
  signals->reread(controller);
  // (2.4, N5: where an approach has arrow signals of its own, who gives way to whom depends on the programme – which
  // groups have green together: worked out again when next asked)
  for (const Node* n : app.map->world.nodes) {
    if (!n || n->sc != controller || n->stub) continue;
    bool turns = false;
    for (const Arm* a : n->arms) turns = turns || a->turnLamps();
    if (turns) lanes->unresolve(n->id);
  }
  signalFollowsDark(controller);
}

void Game::signalFollowsDark(int controller) {
  World& world = app.map->world;
  const bool dark = signals->isDark(controller);
  WorldChunkJson put;
  std::vector<Node*> same;
  for (Node* n : world.nodes) {
    if (!n || n->sc != controller || n->stub) continue;
    if (n->dark != dark) put.nodes.emplace_back(n->id, world.nodeRecord(*n));
    else same.push_back(n);
  }
  // (put together anew: the lanes and the arrows follow as for any change of the network – sim/follow.h)
  if (!put.nodes.empty()) app.map->edit(put);
  if (!same.empty()) {
    dropArrows(*signals, same);
    markArrows(world, *lanes, *signals, same);
  }
}

/**
 * Every picture: lights that are switched off by the hour go off and come on (looked at every few seconds, in the
 * drive as in the editor); while the editor is open, the lights run if the player lets them, the mark on the
 * programme's timeline moves, and the layers that are hidden stay hidden on tiles that came or were made anew.
 */
void Game::editorFrame() {
  const double nowMs = plat::nowMs();
  const double dt = editorFrameAt > 0 ? std::min(0.1, std::max(0.0, (nowMs - editorFrameAt) / 1000)) : 0;
  editorFrameAt = nowMs;
  editorFarFollow(*this, nowMs);  // (2.6 lane n: the far view follows the ground patches changed)
  if (signals && app.map && lanes && nowMs - editorDarkAt > 5000) {
    editorDarkAt = nowMs;
    for (const int controller : signals->refreshDark()) signalFollowsDark(controller);
  }
  // (lane C, S7) how much traffic and how many people there are where the player is: the setting times what the
  // area there says (looked at every second; the traffic thins out or fills up by itself)
  bool areasNew = false;
  if (traffic && app.patches) {
    if (!areaRules) areaRules = std::make_shared<patch::AreaRules>();
    areasNew = areaRules->sync(*app.patches);
  }
  if (traffic && app.patches && (areasNew || nowMs - editorAreaAt > 1000)) {
    editorAreaAt = nowMs;
    // --- 2.6.x lane editor: the bays for the disabled of the parking areas in use, for the rule monitor ---
    if (rules && (areasNew || !rules->disabledBayAt)) {
      auto bays = std::make_shared<std::vector<std::vector<double>>>();
      for (const patch::AreaRule& a : areaRules->list)
        if (patch::isParking(a.rule))
          for (const patch::ParkBay& b : patch::parkingBays(a.ring, a.rule.at("parking")))
            if (b.kind == patch::BAY_DISABLED) bays->push_back(b.corners());
      if (bays->empty()) rules->disabledBayAt = nullptr;
      else
        rules->disabledBayAt = [bays](double x, double z) {
          for (const std::vector<double>& c : *bays)
            if (pointInRing(x, z, c)) return true;
          return false;
        };
    }
    // --- 2.6.x lane editor: end ---
    // (2.6 lane x: with the world running in the editor the traffic lives round the place looked at)
    const std::array<double, 2> at = state == "edit" && vehicle && !editorWorldRuns ? std::array<double, 2>{mpos[0], mpos[2]} : focus();
    // --- 2.6 lane x: the density inside the areas – the count round the player is the setting times the mean of what
    // the places round them say (the ring the traffic comes into being in; the people nearer by), and a car or a
    // person comes into being at a place by what that place says (Traffic::density, Crowd::density).  It was one
    // number for the whole world, by where the player stood. ---
    const patch::AreaDensity carsBy = patch::areaDensity(*areaRules, "traffic", at[0], at[1], traffic->spawnRadius);
    const patch::AreaDensity peopleBy = patch::areaDensity(*areaRules, "people", at[0], at[1], 140);
    const double cars = carsBy.mean, people = peopleBy.mean;
    // (second pass: the world rule "traffic" – a share of the setting on the roads of a class, in or out of town, in an
    //  area: a car comes into being on such a road by what the rule says, times what the area says)
    const patch::WorldRules& worldRules = app.patches->rules();
    const bool classRule = worldRules.has("traffic");
    double classMost = 1;
    for (const patch::WorldRule& r : worldRules.list)
      if (r.key == "traffic") classMost = std::max(classMost, r.v);
    if (areaRules->list.empty() && !classRule) {
      traffic->density = nullptr;
      traffic->crowd->density = nullptr;
    } else {
      const std::shared_ptr<patch::AreaRules> rules = areaRules;
      traffic->density = [this, rules, classRule](double x, double z) {
        double f = rules->list.empty() ? 1 : patch::areaFactor(*rules, "traffic", x, z);
        if (classRule && app.world && app.patches) {
          const Edge* best = nullptr;
          double bestD2 = 30 * 30;
          app.world->edgesInBox(x - 30, z - 30, x + 30, z + 30, [&](const Edge& e) {
            if (e.lanesF + e.lanesB <= 0) return;
            PolyProjection pr;
            projectOnPolyline(e.pl, x, z, pr);
            if (pr.d2 < bestD2) {
              bestD2 = pr.d2;
              best = &e;
            }
          });
          if (best) f *= app.patches->rules().value("traffic", best->cls, (best->flags & EF_URBAN) != 0, x, z);
        }
        return f;
      };
      if (!traffic->crowd->density) traffic->crowd->density = [rules](double x, double z) { return patch::areaFactor(*rules, "people", x, z); };
    }
    traffic->densityMax = std::max(0.05, carsBy.most * (classRule ? classMost : 1));
    traffic->crowd->densityMax = std::max(0.05, peopleBy.most);
    // --- 2.6 lane x: end ---
    if (cars != areaTraffic || people != areaPeople) {
      areaTraffic = cars;
      areaPeople = people;
      // (2.2.3: "very low" halves both – as Game::applySettings does)
      const double fewer = settings.quality == "verylow" ? VERY_LOW.traffic : 1;
      traffic->targetCount = static_cast<int>(jsRound(settings.traffic * fewer * 34 * cars));
      traffic->crowd->target = crowdTarget(settings.traffic * fewer * people, settings.quality);
    }
  }
  // --- 2.6 lane t --- (the pictures the patches' areas put on the ground's surfaces, whenever the patches changed:
  // in the editor and in a game played with them – render/tiles.h setSurfaces)
  if (app.tiles && app.patches && app.tiles->surfacesOf != app.patches->version) {
    app.tiles->surfacesOf = app.patches->version;
    app.tiles->setSurfaces(patch::surfacePictures(*app.patches));
  }
  // (the Poly Haven look – request 17: the tiles' stock materials given the textures that are on the device; its
  //  table is the site's data/polyhaven-look.json, asked for once; its switch among the graphics settings, its credits in "About")
  if (app.tiles) {
    static bool asked = false;
    if (!asked) {
      asked = true;
      ed::lookLoad().detach();
    }
    // --- 2.6.x lane look (look-1): the look was on before this version – the normal maps it draws now (walls, roofs,
    //     setts) of its pictures that are here are fetched once (a desktop: a phone draws none) ---
    static bool normalsAsked = false;
    if (!normalsAsked && ed::lookOn() && skinmat::detailed() && ed::lookHave() >= ed::lookTable().textures.size()) {
      normalsAsked = true;
      const bool phone = plat::matchMedia("(pointer: coarse)");
      if (ed::lookMissingBytes(ed::lookRes(phone), true, phone) > 0) ed::lookFetch(phone, true).detach();
      // (look-2: and the street furniture's models)
      if (ed::lookModelsHave() < ed::lookTable().models.size()) ed::lookFetchModels(phone).detach();
    }
    // --- lane look: end ---
    const bool phone = plat::matchMedia("(pointer: coarse)");
    // --- 2.8.0 / 3.0.0: Quality-tier Poly Haven world sync (None on low/verylow/primitive; Selective on medium; Simplified on high; Full on ultra/nomercy) ---
    const PolyHavenTier phTier = effectivePolyHavenTier(settings);
    const bool phActive = phTier != PolyHavenTier::None;
    // (the map's trees and street furniture with the Poly Haven models: High and above – ed::phWorldTreesFor)
    const bool phFull = ed::phWorldTreesFor(phTier);
    const bool phNormals = skinmat::detailed() && phTier == PolyHavenTier::Full;
    const double effRadius = effectivePolyHavenRadius(settings);
    // Deterministic per-map seed for consistent Poly Haven material & tree assignment (with optional user worldSeed override)
    uint32_t mapSeed = 2166136261u;
    for (unsigned char ch : settings.region) {
      mapSeed ^= ch;
      mapSeed *= 16777619u;
    }
    if (settings.worldSeed != 0) {
      mapSeed ^= static_cast<uint32_t>(settings.worldSeed) * 2654435761u;
      mapSeed *= 16777619u;
    }
    static const Game* phLastGame = nullptr;
    static PolyHavenTier phLastTier = PolyHavenTier::None;
    static bool phLastNormals = false;
    static double phWorldLastRadius = -1;
    static double phLastFetchEndSec = -1e9;
    static bool phWasBusy = false;
    if (phLastGame != this) {
      phLastGame = this;
      phLastTier = PolyHavenTier::None;
      phLastNormals = false;
      phWorldLastRadius = -1;
      phLastFetchEndSec = -1e9;
      phWasBusy = false;
    }
    const double nowSec = nowMs / 1000.0;
    if (phActive) {
      if (!ed::lookOn()) ed::setLookOn(true);
      const ed::PhWorldStatus st = ed::phWorldStatus();
      if (phWasBusy && !st.busy) phLastFetchEndSec = nowSec;
      phWasBusy = st.busy;
      const bool missingNormals = phNormals && ed::lookMissingBytes(ed::lookRes(phone), true, phone) > 0;
      const bool missing = st.texturesHave < st.texturesTotal || (phFull && st.modelsHave < st.modelsTotal) || missingNormals;
      const bool tierUpgraded = (phLastTier == PolyHavenTier::None) || (phFull && phLastTier == PolyHavenTier::Selective) || (phNormals && !phLastNormals);
      if (!st.busy && missing && (tierUpgraded || (nowSec - phLastFetchEndSec) >= 15.0)) {
        phLastFetchEndSec = nowSec;
        // Separate 3D props/trees (loadProps=phFull) from normal maps (maps=phNormals),
        // so High also loads street lamps, benches, and 3D trees.
        // Never capture raw Game* here: the detached fetch can resume after Game is destroyed.
        const std::weak_ptr<ed::Shell> weakShell = editorShell;
        ed::phWorldFetch(phone, phNormals, [weakShell] {
          if (const std::shared_ptr<ed::Shell> shell = weakShell.lock()) shell->refresh();
        }, phFull).detach();
      }
    } else if (phLastTier != PolyHavenTier::None) {
      phWasBusy = false;
      ed::setLookOn(false);
      if (props) {
        props->setLookTrees({}, effRadius);
        props->setLookModels({});
      }
      ed::phWorldMaintain(false, effRadius, phone, nowSec, true);
    }
    const bool tierChanged = (phTier != phLastTier);
    phLastTier = phTier;
    phLastNormals = phNormals;
    const bool radiusMoved = std::abs(effRadius - phWorldLastRadius) > 0.5 || tierChanged;
    if (radiusMoved) {
      phWorldLastRadius = effRadius;
      if (props) {
        props->treeModels.simplified = (phTier == PolyHavenTier::Simplified || phTier == PolyHavenTier::Selective);
        props->treeModels.setSky(app.sky.uSunDir, app.sky.uSunColor);
        props->lookTreeSeed = mapSeed;
        props->setLookBroadleafVariants(phFull ? ed::phWorldBroadleafVariants() : std::vector<std::string>{});
        props->setLookTrees(phFull ? ed::phWorldTreeAssets() : std::array<std::string, 4>{}, effRadius);
      }
    }
    // Manual editor Look toggle (ed::lookOn()) still works on Medium+ when auto Poly Haven World is opted out.
    const bool manualLook = !lowGraphics(settings.quality) && ed::lookOn();
    const bool wantLook = phActive || manualLook;
    const bool wantFurniture = phFull || (!phActive && manualLook);
    const bool lookNormals = phActive ? phNormals : skinmat::detailed();
    // On High/Medium, bias texture resolution tighter (like phone) for strong memory/GPU simplification vs Ultra/No Mercy
    const bool simplifyTex = phone || phTier == PolyHavenTier::Simplified || phTier == PolyHavenTier::Selective;
    ed::phWorldMaintain(wantLook, effRadius, simplifyTex, nowSec, radiusMoved);
    // --- 2.8.0 / 3.0.0: end ---
    const bool wantWinAtlas = phFull || (wantLook && (settings.quality == "high" || settings.quality == "ultra" || settings.quality == "nomercy"));
    TexturePtr winAtlasTex, winMaskTex;
    const bool haveWinAtlas = wantWinAtlas && TileManager::sharedWindowAtlas(winAtlasTex, winMaskTex);
    const uint64_t now = ed::lookVersion() * 1000003ull + patch::Assets::get().version * 4 + ed::phWorldVersion() * 1009ull +
                         static_cast<uint64_t>(phTier) * 17ull + (lookNormals ? 1ull : 0ull) + (wantLook ? 3ull : 0ull) +
                         (haveWinAtlas ? 7ull : 0ull) + TileManager::sharedWindowAtlasVersion() * 31ull +
                         static_cast<uint64_t>(mapSeed % 97u) * 257ull;
    if (app.tiles->lookOf != now) {
      app.tiles->lookOf = now;
      const ed::LookSpec spec = wantLook ? ed::lookSpec(lookNormals) : ed::LookSpec{};
      const std::string had = app.tiles->look() ? app.tiles->look()->key : std::string();
      if (spec.empty() && !haveWinAtlas) {
        if (!had.empty()) app.tiles->setLook(nullptr);
      } else {
        auto look = std::make_shared<TileLook>();
        look->key = spec.key + "|t" + std::to_string(static_cast<int>(phTier)) + "|s" + std::to_string(mapSeed % 997u);
        look->seed = static_cast<double>((mapSeed % 997u) + 1u);
        look->selectiveCourtyard = (phTier == PolyHavenTier::Selective);
        look->courtyardRadius = 26.0;
        if (haveWinAtlas) {
          look->winAtlas = winAtlasTex;
          look->winMask = winMaskTex;
          look->key += "|win4x2";
        }
        const auto slot = [](const ed::LookSpec::Use& u, TileLook::Slot& into) {
          into.colour = AssetModels::get().texture(u.asset);
          into.metres = u.metres;
          into.pattern = u.pattern;
          // --- 2.6.x lane look (look-1): the walls' and roofs' normal maps too ---
          if (!u.normal.empty()) into.normal = AssetModels::get().map(u.normal);
          // --- lane look: end ---
        };
        for (const ed::LookSpec::Use& u : spec.ground) {
          TileLook::Ground g;
          slot(u, g);
          g.mats = u.mats;
          g.detail = u.detail;
          look->ground.push_back(std::move(g));
        }
        const auto named = [&](const std::map<std::string, ed::LookSpec::Use>& from, const char* name, TileLook::Slot& into) {
          const auto it = from.find(name);
          if (it != from.end()) slot(it->second, into);
        };
        named(spec.terrain, "grass", look->grass);
        named(spec.terrain, "soil", look->soil);
        named(spec.buildings, "brick", look->brick);
        named(spec.buildings, "plaster", look->plaster);
        named(spec.buildings, "concrete", look->concrete);
        named(spec.buildings, "roofTiles", look->roofTiles);
        named(spec.buildings, "roofFlat", look->roofFlat);
        named(spec.buildings, "roofMetal", look->roofMetal);
        // --- 2.8.0 / 3.0.0: per-building architectural variety slots in Simplified/Full Poly Haven world mode ---
        if (phFull) ed::phWorldFillLook(*look, lookNormals);
        // --- 2.6.x lane look (look-1): the sky its light reflects and its fog fits; cheaper light on phone/medium/high ---
        look->sunDir = app.sky.uSunDir;
        look->zenith = app.sky.uZenith;
        look->horizon = app.sky.uHorizon;
        look->sunColor = app.sky.uSunColor;
        look->cheap = !lookNormals;
        // --- lane look: end ---
        if (look->key != had) app.tiles->setLook(std::move(look));
      }
      // --- 2.6.x lane look (look-1): the look's sky with it ---
      app.sky.setLook(!spec.empty(), !lookNormals);
      // --- lane look: end ---
      // --- 2.6.x lane look (look-2) & 2.8.0/3.0.0: street furniture & automatic 3D Poly Haven trees ---
      if (props) {
        std::vector<PropRenderer::LookModel> furniture;
        if (wantFurniture) {
          const std::vector<ed::LookFurniture> list = phFull ? ed::phWorldFurniture() : ed::lookFurniture();
          for (const ed::LookFurniture& f : list) furniture.push_back({f.use, f.asset, f.metres});
        }
        props->lookNear = phFull
                              ? static_cast<size_t>(std::clamp(std::round(effRadius * (phTier == PolyHavenTier::Simplified ? 0.18 : 0.26)), 6.0, 48.0))
                              : (wantFurniture ? 24 : 0);
        props->lookRadius = phFull ? std::clamp(effRadius, 30.0, 250.0) : (wantFurniture ? 120.0 : 0.0);
        props->setLookModels(std::move(furniture));
        if (!props->lookGroup->parent) app.scene->add(props->lookGroup);
        props->lookTreeSeed = mapSeed;
        props->treeModels.simplified = (phTier == PolyHavenTier::Simplified || phTier == PolyHavenTier::Selective);
        props->treeModels.setSky(app.sky.uSunDir, app.sky.uSunColor);
        props->setLookBroadleafVariants(phFull ? ed::phWorldBroadleafVariants() : std::vector<std::string>{});
        props->setLookTrees(phFull ? ed::phWorldTreeAssets() : std::array<std::string, 4>{}, effRadius);
        if (!props->treeModels.group->parent) app.scene->add(props->treeModels.group);
      }
      // --- lane look: end ---
    }
    app.tiles->lookFollow(app.camera->position.x, app.camera->position.z);
  }
  if (hud && !hud->settingsLook) {
    hud->settingsLook = [this](dom::El into) {
      const std::string lang = settings.lang;
      ed::loadTexts(lang).detach();
      const bool phone = plat::matchMedia("(pointer: coarse)");
      const dom::El row = dom::el("div", "row");
      const dom::El box = dom::el("input");
      box.type("checkbox");
      box.checked(ed::lookOn());
      const dom::El label = dom::el("label", "", ed::text("ed.t26.look.toggle", lang));
      label.style("minWidth", "0");
      label.style("flex", "1");
      const dom::El note = dom::el("p", "hint");
      const auto say = [note, lang, phone] {
        const size_t have = ed::lookHave(), total = ed::lookTable().textures.size();
        note.textContent(have >= total ? ed::text("ed.t26.look.here", lang, {{"total", static_cast<double>(total)}})
                                       : ed::text(ed::lookOn() ? "ed.t26.look.missing" : "ed.t26.look.size", lang,
                                                  {{"size", jsNumberText(std::round((ed::lookMissingBytes(ed::lookRes(phone), skinmat::detailed(), phone) + (skinmat::detailed() ? ed::lookModelsMissingBytes(ed::lookRes(phone), phone) : 0)) / (1 << 20) * 10) / 10) + " MB"}, {"have", static_cast<double>(have)}, {"total", static_cast<double>(total)}}));
      };
      say();
      box.onchange([box, say, phone] {
        ed::setLookOn(box.checked());
        say();
        // (look-1: also when only normal maps the look draws now are missing)
        if (!box.checked() || ed::lookMissingBytes(ed::lookRes(phone), skinmat::detailed(), phone) + (skinmat::detailed() ? ed::lookModelsMissingBytes(ed::lookRes(phone), phone) : 0) <= 0) return;
        // (what is missing is fetched now; the line under the switch counts along; look-2: then the furniture's models,
        //  where the detailed materials are on)
        [](std::function<void()> told, bool onPhone) -> Task<void> {
          co_await ed::lookFetch(onPhone, skinmat::detailed(), [told](size_t, size_t, const std::string&) { told(); });
          if (skinmat::detailed()) co_await ed::lookFetchModels(onPhone);
          told();
        }(say, phone).detach();
      });
      row.append(box, label);
      into.append(row, note);
    };
    hud->aboutLook = [this](dom::El into) {
      const std::string lang = settings.lang;
      into.append(dom::el("h2", "", "Poly Haven"), dom::el("p", "", ed::text("ed.t26.look.credit", lang)));
      const dom::El ul = dom::el("ul", "about-edits-list");
      for (const std::string& line : ed::lookCredits()) ul.append(dom::el("li", "", line));
      for (const std::string& line : ed::lookModelCredits()) ul.append(dom::el("li", "", line));  // (look-2)
      for (const std::string& line : ed::phWorldCredits()) ul.append(dom::el("li", "", line));  // (2.8.0)
      into.append(ul);
    };
    hud->polyhavenWorldStatus = [this]() -> std::string {
      const ed::PhWorldStatus st = ed::phWorldStatus();
      if (st.busy && !st.current.empty()) {
        return ed::text("ed.phworld.busy", settings.lang,
                        {{"name", st.current},
                         {"have", static_cast<double>(st.texturesHave + st.modelsHave)},
                         {"total", static_cast<double>(st.texturesTotal + st.modelsTotal)}});
      }
      if (effectivePolyHavenTier(settings) == PolyHavenTier::None && st.texturesHave == 0 && st.modelsHave == 0) return "";
      return ed::text("ed.phworld.status", settings.lang,
                      {{"th", static_cast<double>(st.texturesHave)},
                       {"tt", static_cast<double>(st.texturesTotal)},
                       {"mh", static_cast<double>(st.modelsHave)},
                       {"mt", static_cast<double>(st.modelsTotal)},
                       {"mb", std::round(st.vramMb)}});
    };
  }
  // --- lane t: end ---
  // --- 2.6 lane x: the whole world runs (its lights with it) ---
  if (state == "edit" && editorWorldRuns && dt > 0) stepEditWorld(dt);
  else
  // --- 2.6 lane x: end ---
  if (state == "edit" && editorRun && signals) {
    signals->setWorldClock(gameNow(), plat::timezoneOffsetMin(gameNow()));
    signals->update(dt);
  }
  if (state == "edit" && editorProgramme && editor && editor->selected && editor->selected->kind == "signal") editorProgramme->tick();
  // (2.4, lane t: rails, stops and lines as the patches have them – game/railedit.h)
  railEditFrame(*this);
  busEditFrame(*this);  // (2.5.0, lane z: the buses' lines)
  if (state != "edit" || !editor || !app.tiles) return;
  for (const ed::LayerInfo& l : ed::layerList()) {
    if (editor->layerShown(l.id)) continue;
    for (auto& entry : app.tiles->tiles) tileLayer(*entry.second, l.id, false);
  }
}

// --- 2.6 lane x: the world runs while one edits --------------------------------------------------------------------

/**
 * A step of the world without a driver (as Game::stepWatch steps it round what is watched): the lights, the trams
 * and trains, the traffic and the people – round the place the editor looks at, 40 m above it (nobody brakes for the
 * camera).  The player's own vehicle stands where it was left, and the traffic keeps clear of it.
 */
void Game::stepEditWorld(double dt) {
  if (!traffic || !rail || !signals || !editorShell || !app.tiles) return;
  const std::array<double, 2> f = editorShell->focus();
  double y = app.tiles->heightAt(f[0], f[1]);
  if (!(y == y)) y = mpos[1];
  PlayerState g;
  g.x = f[0];
  g.y = y + 40;
  g.z = f[1];
  g.length = 0.2;
  g.width = 0.2;
  gameClock.tick(dt);
  signals->setWorldClock(gameNow(), plat::timezoneOffsetMin(gameNow()));
  signals->update(dt);
  std::vector<RailObstacle>& others = railOthers;
  others.clear();
  for (const TrafficCar* car : traffic->cars) others.push_back(RailObstacle{car->x, car->z, 1.3});
  if (roadEvents) roadEvents->railBlocks(others);
  rail->people.clear();
  if (traffic->crowd)
    for (const Walker* p : traffic->crowd->people()) rail->people.push_back(RailObstacle{p->x, p->z, 0.35});
  rail->update(dt, RailPlayer{g.x, g.y, g.z, g.yaw, g.length, g.width}, others);
  rail->waitsFor(traffic->railWaits);
  if (traffic->crowd) rail->waitsFor(traffic->crowd->railWaits, 3);
  std::vector<PlayerState>& boxes = railBoxes;
  boxes.clear();
  for (const auto& rv : rail->vehicles) {
    const std::vector<CarRole>& roles = carLayout(*rv->consist);
    for (size_t i = 0; i < rv->cars.size() && i < roles.size(); i++) {
      const RailCar& rc = rv->cars[i];
      PlayerState b;
      b.x = rc.x;
      b.y = rc.y;
      b.z = rc.z;
      b.yaw = rc.yaw;
      b.speed = rv->speed;
      b.length = roles[i].len;
      b.width = rv->consist->width;
      boxes.push_back(b);
    }
  }
  // (the player's own vehicle, standing: parked in the traffic's way or beside it)
  if (vehicle && def && !tram) {
    PlayerState b;
    b.x = mpos[0];
    b.y = mpos[1];
    b.z = mpos[2];
    b.yaw = vehicle->yaw;
    b.length = vehicle->spec.length.value_or(4.4);
    b.width = vehicle->spec.width.value_or(1.8);
    b.parked = true;
    boxes.push_back(b);
  }
  traffic->obstacles.clear();
  for (PlayerState& b : boxes) traffic->obstacles.push_back(&b);
  traffic->update(dt, g);
}

// --- S2: roads a patch changed, for the route planner and the rules ------------------------------------

void Game::editorNetReady() {
  routeOverlay.reset();
  if (!netIndex) return;
  routeOverlay = std::make_unique<RouteOverlay>(netIndex->graph);
  // --- 2.3, T1: the roads a baked part took away are shut for the planner (world/mappart.h BakeInfo) ---
  if (app.map && app.map->part && !app.map->part->bake.gone.empty()) {
    for (const int id : app.map->part->bake.gone) routeOverlay->closeEdge(id);
    editorMainAnew(*this, routeOverlay->flush());  // (2.4, lane x: and the main ways)
  }
  // --- 2.3, T1: end ---
  if (!app.patches || app.patches->netTouched.empty() || !app.world || !lanes) return;
  for (const Edge* e : app.world->allEdges)
    if (app.patches->netTouched.count(e->id)) routeOverlay->follow(*lanes, *e);
  editorMainAnew(*this, routeOverlay->flush());  // (2.4, lane x: and the main ways)
  editorCloseGone(*this);  // (lane A, R2)
}

// --- lane B: the baked things patches take away (editor/tools/baked.h), for Game::onTile ---

void editorBakedTile(Game& game, LoadedTile& tile) {
  if (!game.app.tiles || !game.app.patches || game.app.patches->empty()) return;
  ed::maskBaked(*game.app.tiles, *game.app.patches, tile, game.editor ? game.editor->roadRegen() : nullptr);
  if (game.landmarks) game.landmarks->onTile(*game.app.tiles, tile.key, true);
}

bool editorBakedRings(Game& game, const LoadedTile& tile, std::vector<float>& pts, std::vector<uint16_t>& cnt, std::vector<uint8_t>& skip) {
  if (!game.app.patches || game.app.patches->empty()) return false;
  return ed::bakedRings(*game.app.patches, tile, pts, cnt, skip);
}

void Game::editorRoadsCame(const WorldChange& c) {
  // R1: the roads whose picture a patch changed are made anew in the tiles (the editor's core does it, opened or not)
  if (app.patches && !app.patches->netBase.empty() && app.tiles && app.map) {
    makeEditor(*this);
    if (editor) editor->roadsCame(c);
  }
  editorStripCars(*this);  // (2.6 lane s: the tiles came before their roads – the strips' cars are listed now)
  editorStreetThings(*this);  // (2.6 lane n: … and the lamps and trees along the roads patches changed)
  if (!routeOverlay || !lanes) return;
  const auto patched = [&](int id) { return routeOverlay->has(id) || (app.patches && app.patches->netTouched.count(id) > 0); };
  for (const Edge* e : c.edges)
    if (patched(e->id)) routeOverlay->follow(*lanes, *e);
  // (a junction that is whole now: the patched roads at it get their turns)
  for (const Node* n : c.nodes)
    for (const Arm* arm : n->arms)
      if (patched(arm->edge->id)) routeOverlay->follow(*lanes, *arm->edge);
  editorMainAnew(*this, routeOverlay->flush());  // (2.4, lane x: and the main ways)
  // (lane A, R2: a chunk read with roads a patch took away – they are shut for the planner too)
  if (app.patches && !app.patches->netGone.empty()) editorCloseGone(*this);
}

void Game::editorVehicle(const VehicleDef& d) {
  int no = NO_ALL;
  const bool bus = d.kind == "bus" || d.kind == "busTrailer" || d.kind == "minibus" || d.kind == "minibusTrailer";
  // (2.6 lane s: how high it is – what a collision shape with a height must reach into to stop it)
  if (collider) collider->bodyHeight = d.kind == "pedestrian" ? SceneryCollider::PERSON_HEIGHT : d.heavy ? 3.6 : bus ? 3.1 : 1.6;
  if (d.kind != "pedestrian") no |= NO_MOTOR;
  if (d.heavy && !bus) no |= NO_HGV;
  if (bus) no |= NO_BUS;
  // 2.4 (lane u): a road for buses only is shut to everything else
  else if (d.kind != "pedestrian") no |= NO_NOT_BUS;
  lanes->noUse = routeFor.noUse = rules->noUse = no;
}

// --- 2.6.13 lane trees: the pictures (window._fsx_trees – app/main_web.cpp) ---
namespace {
Task<void> treesShotRun(Game* g, std::string slug) {
  const auto fail = [g](const std::string& why) {
    plat::warn("[trees] " + why);
    g->treesShotState = -1;
  };
  // the view of the drive: its ground, and the commonest kind of tree of the map in it
  g->app.camera->updateMatrixWorld(true);
  const double cx = g->app.camera->position.x, cz = g->app.camera->position.z;
  const double gy = g->app.tiles->heightAt(cx, cz);
  const std::vector<double> view = ed::viewOutline(*g->app.camera, gy == gy ? gy : 0, 300);
  // the model: the limits "large" for it (Poly Haven's trees are over a computer's preset), fetched at 1k, kept
  patch::setImportLimits(patch::limitsPreset("large"));
  std::string asset;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.from == "polyhaven:" + slug && patch::Assets::get().bytes(m.id)) asset = m.id;
  if (asset.empty()) {
    ed::PolyOptions how;
    how.res = "1k";
    how.maps = false;
    plat::log("[trees] fetching " + slug);
    ed::PolySet set = co_await ed::polyImportSet(slug, "models", how);
    if (!set.main.ok() || set.main.bytes.empty()) co_return fail("not fetched: " + set.main.why);
    std::string why;
    const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(set.main.meta, set.main.bytes, false, &why);
    if (!kept) co_return fail("not kept: " + why);
    asset = kept->id;
    plat::log("[trees] kept " + kept->name + ": " + std::to_string(kept->triangles) + " triangles, " + std::to_string(kept->bytes) + " bytes");
  }
  double x0 = 1e18, z0 = 1e18, x1 = -1e18, z1 = -1e18;
  for (size_t i = 0; i + 1 < view.size(); i += 2) x0 = std::min(x0, view[i]), x1 = std::max(x1, view[i]), z0 = std::min(z0, view[i + 1]), z1 = std::max(z1, view[i + 1]);
  size_t count[4] = {0, 0, 0, 0};
  for (const auto& [key, tile] : g->app.tiles->tiles)
    if (const SectionArray* t = tile->data.get("trees"))
      for (size_t i = 0; i * 5 + 4 < t->f32.size(); i++) {
        const float* v = &t->f32[i * 5];
        const int k = static_cast<int>(v[4]);
        if (k >= 0 && k < 4 && v[0] >= x0 && v[0] <= x1 && v[2] >= z0 && v[2] <= z1 && pointInRing(v[0], v[2], view)) count[k]++;
      }
  int kind = 0;
  for (int k = 1; k < 4; k++)
    if (count[k] > count[kind]) kind = k;
  plat::log("[trees] in the view: " + std::to_string(count[0]) + " broadleaf, " + std::to_string(count[1]) + " conifers, " + std::to_string(count[2]) + " shrubs, " + std::to_string(count[3]) + " fruit trees");
  g->game_treesEdit(view, kind, asset);
  g->treesShotState = 2;
}
}  // namespace

bool Game::treesShot(int what) {
  static const char* const SLUGS[] = {"pine_sapling_small", "fir_sapling", "quiver_tree_02", "jacaranda_tree"};
  if (what < 0 || what > 3 || state != "drive" || treesShotState == 1) return false;
  treesShotState = 1;
  treesShotRun(this, SLUGS[what]).detach();
  return true;
}

void Game::game_treesEdit(const std::vector<double>& view, int kind, const std::string& asset) {
  // as the editor's "All trees like this" in the view does: one area with the rule, kept as a patch; back in the drive
  const std::string camMode = cameraMode;
  enterEditor(mpos[0], mpos[1], mpos[2]);
  if (!editor) return;
  const patch::TreeModelRule rule = ed::treeRule(kind, {asset}, false, 0.15, true, 26);
  const bool ok = ed::replaceAllLike(*editor, view, rule);
  editor->finish("trees for the pictures", false);
  leaveEditor("");
  cameraMode = camMode;
  plat::log(std::string("[trees] ") + (ok ? "replaced" : "not replaced") + ": " + std::to_string(props->treeModels.stats().trees) + " trees drawn with the model");
}
// --- lane trees: end ---

std::array<double, 2> Game::editorFocus() { return editorShell->focus(); }

void Game::editorCamera(Camera& cam) { editorShell->frame(cam); }

}  // namespace fs
