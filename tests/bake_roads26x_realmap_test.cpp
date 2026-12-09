// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The roads lane's bake (2.6.x roads) on the real map: the city buses' lines (docs/BAKE.md "The city buses' lines",
 * editor/bake.h `BakeWorld::readBuses`) and the world rules `gen.kerbR` / `gen.woodEdge` inside an area:
 *
 *  - a new line between two bus stops of the map (`add busline` with its calls and a headway every 20 minutes) is
 *    routed over the roads in the world with the patch as the game routes it: it has ways, and calls at both stops;
 *  - the bake: the operation is baked (not left), the part holds `buslines.json.gz` and `timetable.json.gz`, the
 *    proof holds (the lines and the timetable's buses are compared too);
 *  - the map with the part and without the patch: its lines' file fits the map (its build, its stop places – what
 *    the game checks before it runs them), the new line is in it with the same ways, and the timetable has its buses;
 *  - the same patch has an area round the line with the rules "kerb radius 12 m" and "no trees at wood edges": both are
 *    baked (not left), a junction in the area has rounder corners in the part's chunks – without the patch.
 *
 * (Reads the real map – MAP_DIR, `realMapDir` –: CI's job "Real map".  No "LINK" line: the bake needs every layer.)
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "editor/bake.h"
#include "game_realmap.h"
#include "patch/busedit.h"
#include "patch/format.h"
#include "platform/native/native.h"
#include "world/buslines.h"
#include "world/mapfiles.h"
#include "world/mappart.h"
#include "world/world.h"

using namespace fs;
using namespace fs::ed;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

const BusLineJson* lineOf(const BusLinesJson* f, const std::string& ref) {
  if (!f) return nullptr;
  for (const BusLineJson& l : f->lines)
    if (l.ref == ref) return &l;
  return nullptr;
}

int busTimes(const TimetableJson* tt) {
  if (!tt || !tt->bus) return 0;
  return static_cast<int>(tt->bus->lines.size());
}

}  // namespace

int main() {
  const std::string dir = realMapDir();
  if (dir.empty()) {
    std::puts("bake_roads26x_realmap_test: SKIP (no map)");
    return 0;
  }
  std::shared_ptr<MapFiles> files = diskFiles(dir);
  auto doc = std::make_shared<patch::PatchDoc>();
  doc->id = "p-bakebus26x";
  doc->title = "a bus line baked";
  double ax = 0, az = 0, bx = 0, bz = 0;
  std::string an, bn;
  int timesBefore = 0;
  int junction = -1;
  std::vector<double> frBefore;
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
    World& world = w->map->world;
    doc->base.push_back(patch::Base{"", world.json.meta.generated, world.json.meta.patched});
    plat::native::wait(w->readTransit());
    plat::native::wait(w->readBuses());
    timesBefore = busTimes(w->timetableWithBuses().get());
    const StopsJson* stops = w->stopsNow();
    CHECK(stops && !stops->places.empty(), "the map has stops");
    double x = 0, z = 0;
    if (!world.json.spawns.empty()) {
      x = world.json.spawns[0].x;
      z = world.json.spawns[0].z;
    }
    // two bus stops 300 … 900 m apart, near the start
    std::vector<size_t> bus;
    if (stops)
      for (size_t i = 0; i < stops->places.size(); i++) {
        const auto& [name, town, kind, px, pz] = stops->places[i];
        if ((kind & STOP_FLAG_BUS) && std::hypot(px - x, pz - z) < 2500) bus.push_back(i);
      }
    bool found = false;
    for (size_t i = 0; i < bus.size() && !found; i++)
      for (size_t j = 0; j < bus.size() && !found; j++) {
        const auto& p = stops->places[bus[i]];
        const auto& q = stops->places[bus[j]];
        const double d = std::hypot(std::get<3>(p) - std::get<3>(q), std::get<4>(p) - std::get<4>(q));
        if (d < 300 || d > 900) continue;
        ax = std::get<3>(p);
        az = std::get<4>(p);
        an = std::get<0>(p);
        bx = std::get<3>(q);
        bz = std::get<4>(q);
        bn = std::get<0>(q);
        found = true;
      }
    CHECK(found, "two bus stops 300 … 900 m apart (%zu bus stops near the start)", bus.size());
    if (!found) {
      std::printf("bake_roads26x_realmap_test: %d failure(s)\n", failures);
      return 1;
    }
    std::printf("  a line from %s (%.0f, %.0f) to %s (%.0f, %.0f)\n", an.c_str(), ax, az, bn.c_str(), bx, bz);
    // a junction of three roads or more in the area round it whose corners are rounded less than 12 m
    plat::native::wait(w->loadAround((ax + bx) / 2, (az + bz) / 2, 900));
    double best = 1e9;
    for (const Node* n : world.allNodes) {
      if (!n || n->stub || n->arms.size() < 3 || n->ctrl == CTRL_ROUNDABOUT) continue;
      const double d = std::hypot(n->x - (ax + bx) / 2, n->z - (az + bz) / 2);
      if (d > 200 || d >= best) continue;
      bool fits = true, round = false;
      for (const Arm* a : n->arms) fits = fits && !a->edge->mouth && !(a->edge->flags & (EF_BRIDGE | EF_TUNNEL));
      for (const double r : n->fr) round = round || (r > 2 && r < 9);
      if (!fits || !round) continue;
      best = d;
      junction = n->id;
      frBefore = n->fr;
    }
    CHECK(junction >= 0, "a junction near the line's middle");
  }
  {
    patch::Op o;
    o.op = "add";
    o.k = "busline";
    o.id = "1";
    o.v = Json::makeObject();
    o.v.set("ref", Json(std::string("B26")));
    o.v.set("colour", Json(std::string("#0069b4")));
    Json calls = Json::makeArray();
    for (const auto& [x, z, n] : {std::tuple{ax, az, an}, std::tuple{bx, bz, bn}}) {
      Json c = Json::makeArray();
      c.push(Json(x));
      c.push(Json(z));
      c.push(Json(n));
      calls.push(std::move(c));
    }
    o.v.set("calls", std::move(calls));
    Json tt = Json::makeArray();
    for (int day = 0; day < 3; day++) {
      Json h = Json::makeArray();
      h.push(Json(6 * 3600));
      h.push(Json(20 * 3600));
      h.push(Json(20));
      tt.push(std::move(h));
    }
    o.v.set("tt", std::move(tt));
    doc->ops.push_back(std::move(o));
  }
  // the area round the line's middle and the two rules in it
  {
    const double mx = (ax + bx) / 2, mz = (az + bz) / 2, h = 250;
    patch::Op area;
    area.op = "area";
    area.id = "a1";
    area.p = {mx - h, mz - h, mx + h, mz - h, mx + h, mz + h, mx - h, mz + h};
    // (an area of "Areas and rules" says something itself: road works as often as anywhere – no road changes by it)
    area.rule = Json::makeObject();
    area.rule.set("roadworks", Json(1));
    doc->ops.push_back(std::move(area));
    for (const auto& [id, key, v] : {std::tuple{"r1", "gen.kerbR", 12.0}, std::tuple{"r2", "gen.woodEdge", 0.0}}) {
      patch::Op o;
      o.op = "rule";
      o.id = id;
      o.k = key;
      o.v = Json(v);
      Json in = Json::makeObject();
      in.set("area", Json(doc->id + ":a1"));
      o.more = Json::makeObject();
      o.more.set("in", std::move(in));
      doc->ops.push_back(std::move(o));
    }
  }
  patch::describe(*doc);
  const std::vector<std::shared_ptr<const patch::PatchDoc>> patches{doc};
  // the world with the patch: the line routed as the game routes it
  std::vector<int> ways;
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, patches));
    plat::native::wait(w->readTransit());
    plat::native::wait(w->loadAround((ax + bx) / 2, (az + bz) / 2, 900));
    plat::native::wait(w->readBuses());
    const BusLineJson* l = lineOf(w->busLinesNow().get(), "B26");
    CHECK(w->buses.edited && l && !l->w.empty(), "routed over the roads (%zu ways)", l ? l->w.size() : 0);
    CHECK(l && l->st.size() == 6, "it calls at both stops (%zu numbers)", l ? l->st.size() : 0);
    CHECK(w->buses.broken.empty(), "no line without a way (%zu)", w->buses.broken.size());
    if (l) ways = l->w;
    CHECK(busTimes(w->timetableWithBuses().get()) > timesBefore, "its buses in the timetable (%d → %d lines)", timesBefore, busTimes(w->timetableWithBuses().get()));
  }
  // the bake
  BakeOptions options;
  options.n = 1;
  options.file = "parts/1.tar";
  options.title = "a bus line";
  const BakeResult r = plat::native::wait(bake(files, patches, options));
  CHECK(r.ok, "baked (%s)", r.error.c_str());
  for (const BakeOp& o : r.left) std::printf("  LEFT %s %s: %s\n", o.patch.c_str(), o.what.c_str(), o.why.c_str());
  CHECK(r.left.empty() && r.rest.empty(), "the line, the area and its two rules baked, nothing left (%zu)", r.left.size());
  std::string written;
  for (const std::string& p : r.transitWritten) written += p + " ";
  CHECK(written.find("buslines.json.gz") != std::string::npos && written.find("timetable.json.gz") != std::string::npos, "the part holds the lines and the timetable (%s)", written.c_str());
  for (const std::string& n : r.notes) std::printf("  note: %s\n", n.c_str());
  size_t shots = 0;
  const std::string diff = plat::native::wait(proveBake(files, patches, r, &shots));
  CHECK(diff.empty(), "the proof holds (%zu tiles):\n%s", shots, diff.c_str());
  // the map with the part, without the patch
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(filesWithPart(files, r), {}));
    plat::native::wait(w->readTransit());
    plat::native::wait(w->readBuses());
    const BusLinesJson* f = w->busBase.lines.get();
    CHECK(f, "the part's lines' file fits the map (its build and stop places)");
    const BusLineJson* l = lineOf(f, "B26");
    CHECK(l && l->w == ways, "the line in it, with the same ways (%zu)", l ? l->w.size() : 0);
    CHECK(!w->buses.edited, "nothing to apply");
    CHECK(busTimes(w->timetableWithBuses().get()) > timesBefore, "the timetable has its buses (%d)", busTimes(w->timetableWithBuses().get()));
    // the junction's corners as the rule made them, from the part's chunks
    plat::native::wait(w->loadAround((ax + bx) / 2, (az + bz) / 2, 900));
    const Node* n = junction >= 0 ? w->map->world.nodes[junction] : nullptr;
    int rounder = 0;
    for (size_t i = 0; n && i < n->fr.size() && i < frBefore.size(); i++) rounder += n->fr[i] > frBefore[i] + 1 ? 1 : 0;
    CHECK(rounder >= 1, "the junction's corners rounder in the part (%d)", rounder);
  }
  if (failures) {
    std::printf("bake_roads26x_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("bake_roads26x_realmap_test: all passed\n");
  return 0;
}
