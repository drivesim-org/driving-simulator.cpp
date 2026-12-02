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
#include "editor/tools/baked.h"
#include "game/editor_baked.h"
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
#include "game/mapreports.h"
#include "patch/store_upload.h"
#include "editor/tools/signal.h"
#include "sim/arrows.h"
#include "sim/signals.h"
#include "patch/arearules.h"
#include "sim/pedestrians.h"
#include "sim/traffic.h"
#include "ui/editor/areas.h"
#include "ui/editor/icons.h"
#include "ui/editor/notes.h"
#include "ui/editor/patches.h"
#include "ui/editor/programme.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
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
      else if (id == "objects" && (part->name == "lamps" || part->name.rfind("objects:", 0) == 0)) part->visible = on;
      else if (id == "cars" && part->name == "parkedCars") part->visible = on;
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
    host.author = [&g] { return g.settings.editorAuthor; };
    host.signalChanged = [&g](int controller) { g.editorSignalChanged(controller); };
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
  // (lane C: "Use my patches while playing" off – the stored ones stay out; the work in progress is seen in any case)
  if (settings.editorUseMine) patchStore->addTo(set, app.regionId);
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
        self->tipText = ed::text(sent.ok ? "ed.pm.sent" : sent.unsupported ? "ed.pm.noServer" : "ed.pm.sendFailed", self->settings.lang);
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
        // (while an outline is drawn the picture is free: the panel shuts)
        if (editorAreas && editorAreas->drawing) editorShell->openPanel("");
        else editorShell->refresh();
      };
      ah.goTo = [this](double gx, double gz) {
        if (editorShell) editorShell->lookAt(gx, gz);
      };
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
      editorNotes = std::make_shared<ed::NotesPanel>(std::move(nh));
    }
    shell.more.push_back(ed::ShellMore{"area", "ed.area.title", [this] { editorShell->openPanel("areas"); }});
    shell.more.push_back(ed::ShellMore{"note", "ed.note.title", [this] { editorShell->openPanel("notes"); }});
    shell.panels["areas"] = [this](const dom::El& into) { editorAreas->panel(into); };
    shell.panels["notes"] = [this](const dom::El& into) { editorNotes->panel(into); };
    shell.inspectors["area"] = [this](const dom::El& into, const ed::Thing& thing) { editorAreas->inspector(into, thing); };
    // (one tool at a time takes the taps: an outline being drawn, or the tape)
    shell.placeTap = [this](double px, double py, double pz) { return editorAreas->tapped(px, py, pz) || editorNotes->tapped(px, py, pz); };
    shell.toolBar = [this](const dom::El& into) {
      editorAreas->toolBar(into);
      editorNotes->toolBar(into);
    };
    shell.outlines = [this] {
      std::vector<ed::ShellOutline> all = editorAreas->outlines();
      for (ed::ShellOutline& o : editorNotes->outlines()) all.push_back(std::move(o));
      return all;
    };
    shell.inspectorExtra = [this](const dom::El& into, const ed::Thing& thing) {
      if (thing.kind != "edge" || !app.world || ed::signalNear(*app.world, thing.x, thing.z, 45) < 0) return;
      const double x = thing.x, z = thing.z;
      into.append(ed::iconButton("ed-wide ed-sig-here", "signal", ed::text("ed.sig.here", settings.lang), "", [this, x, z] { editor->selectSignalNear(x, z, 45); }));
    };
    editorShell = std::make_shared<ed::Shell>(std::move(shell));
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
    pm.send = [this](std::string id) {
      const std::string server = mapReportServer(settings.server);
      return patch::sendPatch(patchStore, std::move(id), server, mapReportToken(server));
    };
    editorPatches = std::make_shared<ed::PatchesPanel>(std::move(pm));
    // --- end lane C ---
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
  if (editorPatches) editorPatches->close();
  if (editorAreas && editorAreas->drawing) editorAreas->cancel();
  if (editorNotes && editorNotes->measuring) editorNotes->endMeasure();
  editorRun = false;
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

/**
 * (lane C, S4) A controller's record was changed: the running lights read it again; its green arrows are worked
 * out anew; and where "out of order" is another answer now, its junctions are put together anew – a junction whose
 * lights are out is ruled by its signs (World::lightsOut is asked when a junction is completed).
 */
void Game::editorSignalChanged(int controller) {
  if (!signals || !app.map || !lanes) return;
  signals->reread(controller);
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
  if (signals && app.map && lanes && nowMs - editorDarkAt > 5000) {
    editorDarkAt = nowMs;
    for (const int controller : signals->refreshDark()) signalFollowsDark(controller);
  }
  // (lane C, S7) how much traffic and how many people there are where the player is: the setting times what the
  // area there says (looked at every second; the traffic thins out or fills up by itself)
  if (traffic && app.patches && nowMs - editorAreaAt > 1000) {
    editorAreaAt = nowMs;
    if (!areaRules) areaRules = std::make_shared<patch::AreaRules>();
    areaRules->sync(*app.patches);
    const std::array<double, 2> at = state == "edit" && vehicle ? std::array<double, 2>{mpos[0], mpos[2]} : focus();
    const double cars = areaRules->list.empty() ? 1 : std::max(0.0, std::min(3.0, areaRules->factor("traffic", at[0], at[1])));
    const double people = areaRules->list.empty() ? 1 : std::max(0.0, std::min(3.0, areaRules->factor("people", at[0], at[1])));
    if (cars != areaTraffic || people != areaPeople) {
      areaTraffic = cars;
      areaPeople = people;
      traffic->targetCount = static_cast<int>(jsRound(settings.traffic * 34 * cars));
      traffic->crowd->target = crowdTarget(settings.traffic * people, settings.quality);
    }
  }
  if (state == "edit" && editorRun && signals) signals->update(dt);
  if (state == "edit" && editorProgramme && editor && editor->selected && editor->selected->kind == "signal") editorProgramme->tick();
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

// --- lane B: the baked things patches take away (editor/tools/baked.h), for Game::onTile ---

void editorBakedTile(Game& game, LoadedTile& tile) {
  if (!game.app.tiles || !game.app.patches || game.app.patches->empty()) return;
  ed::maskBaked(*game.app.tiles, *game.app.patches, tile, game.editor ? game.editor->roadRegen() : nullptr);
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
