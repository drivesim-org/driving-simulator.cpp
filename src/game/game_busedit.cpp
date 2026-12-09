// SPDX-License-Identifier: AGPL-3.0-only
// The game's side of the buses' lines changed by patches (2.5.0, lane z – game/railedit.h, patch/busedit.h).
#include <cmath>
#include <memory>
#include <string>

#include "core/geom.h"
#include "editor/tools/busline.h"
#include "game/game.h"
#include "game/railedit.h"
#include "sim/traffic.h"
#include "world/buslines.h"
#include "world/loader.h"
#include "world/netindex.h"
#include "world/world.h"

namespace fs {

namespace {

/** a course of the whole map's network as a polyline (NetIndex::trace's path) */
struct Course {
  std::vector<double> pts;
  void moveTo(double x, double z) { lineTo(x, z); }
  void lineTo(double x, double z) {
    pts.push_back(x);
    pts.push_back(0);
    pts.push_back(z);
  }
};

/** where a call lies on the roads: the loaded world's road there (the editor's new ones among them), else the whole map's */
std::optional<patch::RoadSpotAt> spotOf(Game& g, double x, double z) {
  if (g.app.world && g.app.map && g.app.map->ready(x, z, 40)) {
    SurfaceHit hit;
    if (g.app.world->nearestRoad(x, z, 30, 0, hit) && hit.edge) {
      PolyProjection p;
      projectOnPolyline(hit.edge->pl, x, z, p);
      return patch::RoadSpotAt{hit.edge->id, p.s, hit.edge->len};
    }
  }
  if (const NetIndex* index = g.netIndex.get()) {
    const std::optional<NetSpot> s = index->nearest(x, z, 30);
    if (!s) return std::nullopt;
    Course c;
    index->trace(s->edge, c);
    const Polyline3 pl = makePolyline(std::move(c.pts));
    PolyProjection p;
    projectOnPolyline(pl, x, z, p);
    return patch::RoadSpotAt{s->edge, p.s, pl.len};
  }
  return std::nullopt;
}

/** the stop places as they are now (the patches' among them) */
std::shared_ptr<const StopsJson> stopsNow(RailEditState& st) { return st.edits.result.edited && st.edits.result.stops ? st.edits.result.stops : st.edits.base.stops; }

/** what the router routes on: the network there is, and how many ways it has (the editor's roads come and go) */
std::string routeKey(Game& g) {
  const RouteGraph* rg = g.app.map ? g.routeGraphNow() : nullptr;
  return rg ? std::to_string(rg->n) : std::string("none");
}

/** the headways of the result, in short (what the timetables were read with) */
std::string headwayKey(const patch::BusResult& r) {
  std::string k;
  for (size_t i = 0; i < r.headways.size(); i++)
    if (!r.headways[i].empty() && !r.metres[i].empty()) {
      k += std::to_string(i) + ":" + patch::headwayJson(r.headways[i]).stringify() + "/";
      for (double m : r.metres[i]) k += std::to_string(static_cast<int>(m)) + ",";
      k += ";";
    }
  for (int b : r.broken) k += "b" + std::to_string(b);
  for (int b : r.gone) k += "g" + std::to_string(b);
  return k;
}

void prepare(Game& g, RailEditState& st) {
  if (!st.buses.router) {
    Game* game = &g;
    st.buses.router = [game](const std::vector<patch::LineCall>& calls) -> std::optional<patch::BusRoute> {
      const RouteGraph* rg = game->routeGraphNow();
      if (!rg) return std::nullopt;
      std::vector<patch::RoadSpotAt> at;
      for (const patch::LineCall& c : calls) {
        const std::optional<patch::RoadSpotAt> s = spotOf(*game, c.x, c.z);
        if (!s) return std::nullopt;
        at.push_back(*s);
      }
      return patch::routeOverWays(*rg, at);
    };
    st.buses.routeKey = [game] { return routeKey(*game); };
  }
  st.buses.base.stops = stopsNow(st);
}

/** the game's lines from the result */
void build(Game& g, RailEditState& st) {
  st.busesAt = st.buses.version;
  const patch::BusResult& r = st.buses.result;
  std::shared_ptr<BusLines> lines = r.lines && !r.lines->lines.empty() ? std::make_shared<BusLines>(*r.lines) : nullptr;
  g.busLines = lines;
  if (g.traffic) g.traffic->setBusLines(lines.get());
}

}  // namespace

void busEditRead(Game& g, std::shared_ptr<const BusLinesJson> base) {
  RailEditState& st = railEdit(g);
  st.buses.base.lines = std::move(base);
  st.busesRead = true;
  prepare(g, st);
  if (g.app.patches) {
    st.buses.sync(*g.app.patches);
  } else {
    patch::PatchSet none;
    st.buses.result = patch::applyBusLines(none, st.buses.base, st.buses.router);
    st.buses.version++;
  }
  build(g, st);
}

void busEditFrame(Game& g) {
  if (!g.railEdit || !g.app.patches) return;
  RailEditState& st = *g.railEdit;
  if (!st.busesRead) return;
  prepare(g, st);
  st.buses.sync(*g.app.patches);
  if (st.busesAt != st.buses.version) build(g, st);
  // (the timetables, read with the trams' lines, with the headways now: read again when they changed)
  const std::string key = headwayKey(st.buses.result);
  if (key != st.busTimesBuilt && st.linesAsked && !g.tram) {
    st.busTimesBuilt = key;
    g.linesRead(st.edits.base.lines);
  }
}

std::shared_ptr<const TimetableJson> busEditTimetable(Game& g, std::shared_ptr<const TimetableJson> tt) {
  RailEditState& st = railEdit(g);
  if (!st.busesRead) return tt;
  st.busTimesBuilt = headwayKey(st.buses.result);
  if (st.busTimesBuilt.empty()) return tt;
  auto out = tt ? std::make_shared<TimetableJson>(*tt) : std::make_shared<TimetableJson>();
  if (!tt) out->version = 2;
  patch::addBusHeadways(*out, st.buses.result);
  return out;
}

ed::BusLineEditor* busEditor(Game& g) {
  if (!g.editor) return nullptr;
  RailEditState& st = railEdit(g);
  prepare(g, st);
  if (!st.busEditor || st.busEditorOf != g.editor.get()) {
    st.busEditor = std::make_unique<ed::BusLineEditor>(*g.editor, st.buses);
    st.busEditorOf = g.editor.get();
  }
  return st.busEditor.get();
}

std::optional<ed::Thing> busEditFind(Game& g, const patch::Ref& ref) {
  ed::BusLineEditor* be = busEditor(g);
  return be ? be->find(ref) : std::nullopt;
}

}  // namespace fs
