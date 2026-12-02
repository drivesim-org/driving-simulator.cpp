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
#include <memory>
#include <string>

#include "core/js.h"
#include "editor/editor.h"
#include "game/game.h"
#include "game/nav.h"
#include "game/vehicles.h"
#include "sim/rules.h"
#include "game/releases.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "input/input.h"
#include "patch/store.h"
#include "platform/overlay.h"
#include "game/track.h"
#include "render/tiles.h"
#include "sim/vehicle/index.h"
#include "ui/editor/shell.h"
#include "ui/hud.h"
#include "ui/worldtap.h"
#include "world/routeoverlay.h"

namespace fs {

namespace {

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
      else if (id == "objects" && part->name == "lamps") part->visible = on;
      else if (id == "signs" && part->name == "signs") child->visible = on;
    }
  }
}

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
    };
    host.netChanged = [&g] {
      g.editorNetChanged = true;
      // (the way being followed was made of lanes that may be gone: found anew when the drive goes on)
      g.nav->worldChanged(*g.app.world);
    };
    g.editor = std::make_shared<ed::Editor>(std::move(host));
    g.editor->restore();
  }
}


}  // namespace

/** May the editor be opened now?  In a drive of one's own, as teleporting – and only where the page is shown (not in the SDL window, which paints no menus yet). */
bool Game::canEdit() {
  if (!settings.editor || sdlOverlayHook) return false;
  if (state != "drive" || lesson || task || (demo && demo->active) || watcher || showOn) return false;
  return doorT < 0 && !opens.busy();
}

void Game::editorOwnPatches(MapLoader& map, patch::PatchSet& set) {
  if (!patchStore) patchStore = std::make_shared<patch::PatchStore>();
  patchStore->addTo(set, app.regionId);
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
    editorShell = std::make_shared<ed::Shell>(std::move(shell));
  }
  if (worldTap) worldTap->hide();
  state = "edit";
  input->enabled = false;
  hud->hideOverlay();
  hud->setHudVisible(false);
  editorShell->open(x, y, z);
}

void Game::leaveEditor(const std::string& saved) {
  if (state != "edit") return;
  if (editorShell) editorShell->close();
  if (editor) {
    editor->select(std::nullopt);
    // (what was hidden to work is there again for the drive)
    for (const ed::LayerInfo& l : ed::layerList())
      if (!editor->layerShown(l.id)) editor->showLayer(l.id, true);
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

/** Every picture while the editor is open: the layers that are hidden stay hidden on tiles that came or were made anew. */
void Game::editorFrame() {
  if (state != "edit" || !editor || !app.tiles) return;
  for (const ed::LayerInfo& l : ed::layerList()) {
    if (editor->layerShown(l.id)) continue;
    for (auto& entry : app.tiles->tiles) tileLayer(*entry.second, l.id, false);
  }
}

// --- S2: roads a patch changed, for the route planner and the rules ------------------------------------

void Game::editorNetReady() {
  routeOverlay.reset();
  if (!netIndex) return;
  routeOverlay = std::make_unique<RouteOverlay>(netIndex->graph);
  if (!app.patches || app.patches->netTouched.empty() || !app.world || !lanes) return;
  for (const Edge* e : app.world->allEdges)
    if (app.patches->netTouched.count(e->id)) routeOverlay->follow(*lanes, *e);
  routeOverlay->flush();
}

void Game::editorRoadsCame(const WorldChange& c) {
  // R1: the roads whose picture a patch changed are made anew in the tiles (the editor's core does it, opened or not)
  if (app.patches && !app.patches->netBase.empty() && app.tiles && app.map) {
    makeEditor(*this);
    if (editor) editor->roadsCame(c);
  }
  if (!routeOverlay || !lanes) return;
  const auto patched = [&](int id) { return routeOverlay->has(id) || (app.patches && app.patches->netTouched.count(id) > 0); };
  for (const Edge* e : c.edges)
    if (patched(e->id)) routeOverlay->follow(*lanes, *e);
  // (a junction that is whole now: the patched roads at it get their turns)
  for (const Node* n : c.nodes)
    for (const Arm* arm : n->arms)
      if (patched(arm->edge->id)) routeOverlay->follow(*lanes, *arm->edge);
  routeOverlay->flush();
}

void Game::editorVehicle(const VehicleDef& d) {
  int no = NO_ALL;
  const bool bus = d.kind == "bus" || d.kind == "busTrailer" || d.kind == "minibus" || d.kind == "minibusTrailer";
  if (d.kind != "pedestrian") no |= NO_MOTOR;
  if (d.heavy && !bus) no |= NO_HGV;
  if (bus) no |= NO_BUS;
  lanes->noUse = routeFor.noUse = rules->noUse = no;
}

std::array<double, 2> Game::editorFocus() { return editorShell->focus(); }

void Game::editorCamera(Camera& cam) { editorShell->frame(cam); }

}  // namespace fs
