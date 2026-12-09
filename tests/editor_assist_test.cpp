// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Assisted placing (2.6, lane p – editor/tools/assist.h; docs/EDITOR.md 5.8.1), on the small made-up map of
 * editor_things.h with its two houses (240…260 east, 150…160 south):
 *
 *  - five crates dropped on the same spot stand half a metre apart from each other, none far from the spot;
 *  - the clearance set per axis: two metres along x and z; none; one upwards for a thing above another;
 *  - a crate dropped at a house's wall, and one dropped inside the house, stand outside, the clearance from the wall;
 *  - a crate moved onto another lands beside it; "free": it stands where it is put, and what it touches is said;
 *    "next free place" then moves it clear;
 *  - a thing fixed to something is not pushed about; signs, trees and cars are put where they are put;
 *  - several things aligned: onto one x, onto a line, with equal gaps, to one height;
 *  - the settings kept on the device.
 */
#include <algorithm>
#include <cmath>
#include <string>

#include "core/geom.h"
#include "editor/tools/assist.h"
#include "editor/tools/attach.h"
#include "editor/tools/object.h"
#include "editor_place3d.h"
#include "platform/plat.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using namespace p3d;

namespace {

/** the crates of the loaded tiles */
std::vector<TileObject> crates(Place& p) {
  std::vector<TileObject> out;
  for (const TileObject& o : modelsIn(p))
    if (o.a.value_or("") == CRATE) out.push_back(o);
  return out;
}

/** how many pairs of them stand nearer than the clearances */
int tooNearPairs(const std::vector<TileObject>& things, double cx, double cy, double cz) {
  int n = 0;
  for (size_t i = 0; i < things.size(); i++)
    for (size_t j = i + 1; j < things.size(); j++)
      if (patch::boxesTooNear(patch::objectBox(things[i]), patch::objectBox(things[j]), {cx, cy, cz})) n++;
  return n;
}

/** how far a place is from the nearest wall of the two houses (negative: inside one) */
double fromHouses(double x, double z) {
  double best = 1e300;
  bool inside = false;
  for (const double x0 : {240.0, 250.0}) {
    const std::vector<double> ring{x0, 150, x0 + 10, 150, x0 + 10, 160, x0, 160};
    inside = inside || pointInRing(x, z, ring);
    for (size_t i = 0; i < 4; i++) {
      const size_t j = (i + 1) % 4;
      const double t = projectOnSegment(x, z, ring[i * 2], ring[i * 2 + 1], ring[j * 2], ring[j * 2 + 1]);
      best = std::min(best, std::hypot(x - (ring[i * 2] + (ring[j * 2] - ring[i * 2]) * t), z - (ring[i * 2 + 1] + (ring[j * 2 + 1] - ring[i * 2 + 1]) * t)));
    }
  }
  return inside ? -best : best;
}

void assist() {
  forgetDevice();
  plat::localStorage().removeItem(ASSIST_KEY);
  tmap::built = true;
  models();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  installAssist(ed);
  installAttach(ed);
  const PickWorld world = ed.world();
  {
    const AssistSettings s = assistOf(ed);
    CHECK(s.on && near(s.x, 0.5) && near(s.y, 0) && near(s.z, 0.5) && s.walls, "as it comes: on, half a metre along x and z");
  }

  // --- five crates dropped on one spot: nobody has to care ---
  for (int i = 0; i < 5; i++) CHECK(placeModel(ed, CRATE, 150, 100), "crate %d put down", i + 1);
  {
    const std::vector<TileObject> all = crates(p);
    CHECK(all.size() == 5, "five crates (%zu)", all.size());
    CHECK(tooNearPairs(all, 0.49, 0, 0.49) == 0, "each half a metre from every other (%d pairs nearer)", tooNearPairs(all, 0.49, 0, 0.49));
    bool first = false;
    double far = 0;
    for (const TileObject& o : all) {
      first = first || (near(o.x, 150) && near(o.z, 100));
      far = std::max(far, std::hypot(o.x - 150, o.z - 100));
    }
    CHECK(first, "the first one where it was put");
    CHECK(far < 4.5, "none far from the spot (%.2f m)", far);
    // (and close: the second stands a metre and a half from the first – a metre of crate, half a metre of air)
    double nearest = 1e300;
    for (const TileObject& o : all)
      if (!(near(o.x, 150) && near(o.z, 100))) nearest = std::min(nearest, std::hypot(o.x - 150, o.z - 100));
    CHECK(near(nearest, 1.5, 0.02), "the nearest a metre and a half away (%.2f)", nearest);
  }

  // --- the clearance per axis ---
  {
    AssistSettings s = assistOf(ed);
    s.x = 2;
    s.z = 2;
    setAssist(ed, s);
    CHECK(placeModel(ed, CRATE, 150, 100), "a sixth, two metres asked for");
    const TileObject sixth = selectedObject(ed);
    int nearer = 0;
    for (const TileObject& o : crates(p))
      if (!(near(o.x, sixth.x) && near(o.z, sixth.z)) && patch::boxesTooNear(patch::objectBox(o), patch::objectBox(sixth), {1.99, 0, 1.99})) nearer++;
    CHECK(nearer == 0, "two metres from every other (%d nearer)", nearer);
    CHECK(ed.undo(), "taken back");
    // along x only: beside a crate two metres, before it none
    s.x = 2;
    s.z = 0;
    setAssist(ed, s);
    Json rec = Json::makeObject();
    rec.set("k", Json("model"));
    rec.set("a", Json(CRATE));
    rec.set("x", Json(300));
    rec.set("z", Json(100));
    CHECK(ed.addAt("object", 300, 100, rec, true), "a crate alone");
    Json beside = rec, before = rec;
    beside.set("x", Json(302.5));
    before.set("z", Json(101));
    CHECK(tooNear(ed, "object", beside, patch::Ref(), s).things.size() == 1, "1.5 m of air along x: too near for two metres");
    CHECK(!tooNear(ed, "object", before, patch::Ref(), s).any(), "touching along z: free, none asked for there");
    // upwards: a crate over it, a metre and a quarter above its top – free unless a clearance up is asked for
    Json over = rec;
    over.set("dy", Json(2.25));
    CHECK(!tooNear(ed, "object", over, patch::Ref(), s).any(), "above it: free");
    s.y = 1.5;
    CHECK(tooNear(ed, "object", over, patch::Ref(), s).things.size() == 1, "1.5 m asked for upwards: too near");
    s = AssistSettings();
    setAssist(ed, s);
  }

  // --- walls ---
  {
    CHECK(placeModel(ed, CRATE, 245, 149.8), "a crate dropped at the house's wall");
    TileObject o = selectedObject(ed);
    CHECK(fromHouses(o.x, o.z) >= 0.99, "it stands clear of the wall: %.2f m from it (%.2f, %.2f)", fromHouses(o.x, o.z), o.x, o.z);
    CHECK(std::hypot(o.x - 245, o.z - 149.8) < 2, "near where it was dropped");
    CHECK(placeModel(ed, CRATE, 245, 155), "one dropped inside the house");
    o = selectedObject(ed);
    CHECK(fromHouses(o.x, o.z) >= 0.99, "it stands outside: %.2f m from the wall (%.2f, %.2f)", fromHouses(o.x, o.z), o.x, o.z);
    // walls not minded: it may stand in the house
    AssistSettings s = assistOf(ed);
    s.walls = false;
    setAssist(ed, s);
    CHECK(placeModel(ed, CRATE, 255, 155) && near(selectedObject(ed).x, 255) && near(selectedObject(ed).z, 155), "walls not minded: where it was put");
    s.walls = true;
    setAssist(ed, s);
  }

  // --- moved onto another; free; next free place ---
  {
    CHECK(placeModel(ed, CRATE, 180, 60) && placeModel(ed, CRATE, 190, 60), "two crates ten metres apart");
    CHECK(near(selectedObject(ed).x, 190), "the second where it was put");
    CHECK(ed.moveTo(180.2, 60), "moved onto the first");
    TileObject moved = selectedObject(ed);
    CHECK(std::hypot(moved.x - 180, moved.z - 60) >= 1.49 && std::hypot(moved.x - 180.2, moved.z - 60) < 2.5, "it lands beside it (%.2f, %.2f)", moved.x, moved.z);
    // "free": where it is put, whatever stands there – and what it touches is said
    AssistSettings s = assistOf(ed);
    s.on = false;
    setAssist(ed, s);
    CHECK(ed.moveTo(180.3, 60.2) && near(selectedObject(ed).x, 180.3) && near(selectedObject(ed).z, 60.2), "free: exactly where it is put");
    const InTheWay touches = tooNear(ed, "object", ed.selected->record, ed.selected->ref, s);
    CHECK(touches.things.size() == 1 && !touches.wall && near(touches.things[0].x, 180), "it touches the first crate (%zu)", touches.things.size());
    // "next free place"
    CHECK(moveToFree(ed), "next free place");
    CHECK(!tooNear(ed, "object", ed.selected->record, ed.selected->ref, s).any(), "clear now");
    CHECK(!moveToFree(ed), "it stands free: nothing to do");
    s.on = true;
    setAssist(ed, s);
  }

  // --- what is not pushed about ---
  {
    // a window on the wall touches the wall: meant so
    const std::optional<WallHit> hit = pickWall(Vector3(245, 54.5, 140), Vector3(0, 0, 1), world);
    CHECK(hit.has_value() && placeModel(ed, WINDOW, 245, 120), "a window, a wall");
    if (hit) {
      CHECK(attachToWall(ed, *hit) && near(selectedObject(ed).z, 149.95), "fixed flush to the wall");
      CHECK(slideOnWall(ed, 1, 0) && near(selectedObject(ed).z, 149.95), "and slid along it");
    }
    // a tree planted beside a crate stays where it is planted
    CHECK(ed.add("tree", 150.2, 100.1) && near(ed.selected->x, 150.2) && near(ed.selected->z, 100.1), "a tree is planted where one says");
  }

  // --- several in a line ---
  {
    AssistSettings s = assistOf(ed);
    s.on = false;
    setAssist(ed, s);
    std::vector<patch::Ref> refs;
    for (const auto& [x, z] : std::vector<std::pair<double, double>>{{400, 100}, {402, 103}, {410, 100}}) {
      CHECK(placeModel(ed, CRATE, x, z), "a crate at %.0f, %.0f", x, z);
      refs.push_back(ed.selected->ref);
    }
    const auto now = [&] {
      std::vector<Thing> out;
      for (const patch::Ref& r : refs)
        if (std::optional<Thing> t = findThing(r, world)) out.push_back(std::move(*t));
      return out;
    };
    const size_t cursor = ed.session.cursor;
    CHECK(alignThings(ed, now(), "line") && ed.session.cursor == cursor + 1, "onto the line from the first to the last: one step");
    CHECK(near(now()[1].x, 402) && near(now()[1].z, 100), "the middle one onto it (%.2f, %.2f)", now()[1].x, now()[1].z);
    CHECK(alignThings(ed, now(), "gaps") && near(now()[1].x, 405) && near(now()[0].x, 400) && near(now()[2].x, 410), "equal gaps: the middle one half way (%.2f)", now()[1].x);
    CHECK(!alignThings(ed, now(), "gaps"), "they have equal gaps already");
    CHECK(alignThings(ed, now(), "x") && near(now()[1].x, 400) && near(now()[2].x, 400) && near(now()[2].z, 100), "all onto the first one's x");
    ed.select(now()[0]);
    Json up = Json::makeObject();
    up.set("dy", Json(1.25));
    CHECK(ed.place(up) && alignThings(ed, now(), "height") && near(objectOf(now()[2]).dy.value_or(0), 1.25), "all at the first one's height");
    CHECK(!alignThings(ed, {now()[0]}, "x") && !alignThings(ed, now(), "nonsense"), "one thing is no row; no such way");
  }

  // --- kept on the device ---
  {
    AssistSettings s;
    s.on = false;
    s.x = 1.25;
    s.y = 0.3;
    s.z = 2;
    s.walls = false;
    setAssist(ed, s);
    Editor other(p.host(&store));
    const AssistSettings kept = assistOf(other);
    CHECK(!kept.on && near(kept.x, 1.25) && near(kept.y, 0.3) && near(kept.z, 2) && !kept.walls, "the settings the next time");
    CHECK(AssistSettings::fromText("nonsense").on && near(AssistSettings::fromText("{\"x\":-4}").x, 0), "what is not understood: the defaults; no negative distance");
    plat::localStorage().removeItem(ASSIST_KEY);
  }
  tmap::built = false;
}

}  // namespace

int main() {
  assist();
  if (tmap::failures) {
    std::printf("editor_assist_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("editor_assist_test: ok");
  return 0;
}
