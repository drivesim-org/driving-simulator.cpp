// SPDX-License-Identifier: AGPL-3.0-only
// The game's side of rails, stops and lines changed by patches (N3, N4 – 2.4, lane t; game/railedit.h).
#include "game/railedit.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "editor/editor.h"
#include "editor/tools/busline.h"  // (2.5.0, lane z)
#include "editor/tools/rail.h"
#include "editor/tools/railpicture.h"
#include "game/game.h"
#include "render/trams.h"
#include "sim/levelcrossing.h"
#include "render/tiles.h"
#include "world/loader.h"
#include "world/world.h"

namespace fs {

RailEditState::~RailEditState() = default;

namespace {

/** (FS_RAIL_TRACE=1: what is built anew, said on stdout – for the real-map test in CI) */
bool tracing() {
  static const bool on = std::getenv("FS_RAIL_TRACE") != nullptr;
  return on;
}
void trace(const char* what) {
  if (tracing()) std::printf("[rail] %s\n", what);
}
/** pictures left to say where the frame is (after the tracks were read again) */
int traceFrames = 0;

std::string ptrKey(const void* p) { return std::to_string(reinterpret_cast<uintptr_t>(p)); }

/** what a part of the game was built from: the operations and the bases it depends on */
std::string keyOf(const RailEditState& st, const char* part) {
  const patch::TransitBase& b = st.edits.base;
  std::string k = st.edits.seen() + "|" + ptrKey(b.rails.get()) + "|" + ptrKey(b.stops.get());
  if (part[0] != 's') k += "|" + ptrKey(b.lines.get());
  return k;
}

void follow(Game& g, RailEditState& st) {
  if (g.app.patches) st.edits.sync(*g.app.patches);
}

}  // namespace

RailEditState& railEdit(Game& g) {
  if (!g.railEdit) {
    g.railEdit = std::make_shared<RailEditState>();
    // (the level crossings point to the crossings of the roads: a road put in anew by an edit – a level crossing
    //  made or taken away, the patch applied anew when the editor is done – has new ones; they follow at once)
    if (g.app.map) {
      Game* game = &g;
      g.app.map->listen(MapListener{.added = [game](const WorldChange&) {
                                      if (game->levelCrossings) game->levelCrossings->refresh();
                                    },
                                    .removed = nullptr});
    }
  }
  return *g.railEdit;
}

std::shared_ptr<const std::vector<RailJson>> railEditRails(Game& g, std::shared_ptr<const std::vector<RailJson>> base) {
  RailEditState& st = railEdit(g);
  st.railsAsked = true;
  st.edits.base.rails = base;
  follow(g, st);
  st.railsAt = st.edits.version;
  st.railsBuilt = st.edits.result.edited ? keyOf(st, "rails") : std::string();
  return st.edits.result.edited ? st.edits.result.rails : base;
}

std::shared_ptr<const LinesJson> railEditLines(Game& g, std::shared_ptr<const LinesJson> base) {
  RailEditState& st = railEdit(g);
  st.linesAsked = true;
  st.edits.base.lines = base;
  follow(g, st);
  st.linesAt = st.edits.version;
  st.linesBuilt = st.edits.result.edited ? keyOf(st, "lines") : std::string();
  return st.edits.result.edited ? st.edits.result.lines : base;
}

std::shared_ptr<const StopsJson> railEditStops(Game& g, std::shared_ptr<const StopsJson> base) {
  RailEditState& st = railEdit(g);
  st.stopsAsked = true;
  st.edits.base.stops = base;
  follow(g, st);
  st.stopsAt = st.edits.version;
  st.stopsBuilt = st.edits.result.edited ? keyOf(st, "stops") : std::string();
  return st.edits.result.edited ? st.edits.result.stops : base;
}

std::shared_ptr<const TimetableJson> railEditTimetable(Game& g, std::shared_ptr<const TimetableJson> base) {
  RailEditState& st = railEdit(g);
  st.edits.base.timetable = base;
  follow(g, st);
  // (the lines read with it are of this version too: the timetable is all that came after them)
  st.linesAt = st.edits.version;
  return st.edits.result.edited ? st.edits.result.timetable : base;
}

void railEditFrame(Game& g) {
  if (!g.app.patches || !g.railEdit) return;
  RailEditState& st = *g.railEdit;
  if (!st.railsAsked && !st.linesAsked && !st.stopsAsked) return;
  // (whose picture or files a step changed – read again; nothing of it while the player drives a tram on them)
  follow(g, st);
  const uint64_t v = st.edits.version;
  if (g.tram) return;
  const bool edited = st.edits.result.edited;
  // (built from the map's own and still nothing edited: nothing to do but to note it)
  // (read again – railsRead and the others note what they were built from)
  const auto due = [&](uint64_t& at, const std::string& built, const char* part) {
    if (at == v) return false;
    if (edited ? keyOf(st, part) == built : built.empty()) {
      at = v;
      return false;
    }
    return true;
  };
  if (st.railsAsked && due(st.railsAt, st.railsBuilt, "rails")) {
    trace("tracks read anew");
    traceFrames = 4;
    g.railsRead(st.edits.base.rails);
    // (the trams drawn are known by their vehicles' numbers – those of the tracks before: the new ones count from 1
    //  again with other cars; they are drawn anew)
    if (g.railActors) {
      const bool on = g.railActors->detail();
      g.railActors->detail(!on);
      g.railActors->detail(on);
    }
    trace("tracks done");
  }
  if (st.linesAsked && due(st.linesAt, st.linesBuilt, "lines")) {
    trace("lines read anew");
    g.linesRead(st.edits.base.lines);
    trace("lines done");
  }
  if (st.stopsAsked && g.hud && due(st.stopsAt, st.stopsBuilt, "stops")) {
    trace("stops read anew");
    g.stopsRead(st.edits.base.stops);
    trace("stops done");
  }
  if (st.pictureAt != v && g.app.tiles) {
    st.pictureAt = v;
    if (!st.picture && edited) {
      Game* game = &g;
      st.picture = std::make_unique<ed::RailPicture>(
          *g.app.tiles, [game](double x, double z) { return game->app.tiles->heightAt(x, z); },
          [game](double x, double z, double y) {
            if (!game->app.world) return false;
            SurfaceHit hit;
            return game->app.world->surfaceAt(x, z, y + 1.2, hit) && hit.zone == 0 && std::abs(hit.y - y) < 1.2;
          });
    }
    trace("picture");
    if (st.picture) st.picture->set(st.edits.result);
    trace("picture done");
  }
}

void railTrace(const char* where) {
  if (traceFrames > 0) trace(where);
  if (traceFrames > 0 && where[0] == '#') traceFrames--;
}

void railEditTile(Game& g, const std::string& key) {
  if (g.railEdit && g.railEdit->picture) g.railEdit->picture->tileCame(key);
}

ed::RailEditor* railEditor(Game& g) {
  if (!g.editor) return nullptr;
  RailEditState& st = railEdit(g);
  if (!st.editor || st.editorOf != g.editor.get()) {
    st.editor = std::make_unique<ed::RailEditor>(*g.editor, st.edits);
    st.editorOf = g.editor.get();
  }
  return st.editor.get();
}

std::optional<ed::Thing> railEditFind(Game& g, const patch::Ref& ref) {
  ed::RailEditor* re = railEditor(g);
  return re ? re->find(ref) : std::nullopt;
}

}  // namespace fs
