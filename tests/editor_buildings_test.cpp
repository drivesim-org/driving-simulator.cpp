// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Buildings made anew in the editor (docs/EDITOR.md 4.8, slice B1 – editor/tools/building.h): on the small
 * made-up map of editor_things.h, whose western tile has two houses wall to wall (240…250 and 250…260 east,
 * 150…160 south, 6 m to a flat roof):
 *
 *  - what a house of the map is, measured from its baked triangles (outline, height, roof, colours);
 *  - moved: its baked triangles out (the wall it shares with its neighbour stays), a house made by the
 *    map's mesher in its place as the tile's overlay, its new outline in the collisions, a tap on it finds
 *    it, a tap where it stood meets the ground; the patch's operation says the whole house;
 *  - made shorter, higher, turned, a corner moved: each one step, each wall's facade numbers its new length
 *    and height (the shader fits whole windows to them – none cut, none overlapping), undone and redone;
 *  - a game that only loads the finished patch: the same house, its outline in the collisions, nothing
 *    orphaned; `describe` names its tile and `regen-bldg`.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <map>
#include <string>

#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/facade.h"  // (2.6.x lane editor)
#include "editor/tools/garage.h"  // (2.6.x lane editor)
#include "editor/tools/object.h"
#include "editor_things.h"
#include "world/tilefmt.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;

namespace {

/** what the selected building is now (an empty spec – no corners – when none is selected: a check fails, nothing crashes) */
BuildingSpec now(const Editor& ed) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  return s ? *s : BuildingSpec{{}, 0, 0, "none"};
}

/** the tile's own mesh of buildings (not what was made anew) */
std::shared_ptr<Mesh> bakedOf(LoadedTile& tile) {
  std::shared_ptr<Mesh> out;
  for (const ObjectPtr& c : tile.group->children) {
    if (c->name != "bldg") continue;
    bool overlay = false;
    for (const auto& o : tile.overlays) overlay = overlay || o.second.get() == c.get();
    if (!overlay) out = std::dynamic_pointer_cast<Mesh>(c);
  }
  return out;
}

std::shared_ptr<Mesh> overlayOf(LoadedTile& tile) {
  for (const auto& o : tile.overlays)
    if (o.first == "bldg") return o.second;
  return nullptr;
}

size_t bakedCorners(LoadedTile& tile) {
  const std::shared_ptr<Mesh> m = bakedOf(tile);
  return m && m->geometry && m->geometry->index ? m->geometry->index->length() : 0;
}

size_t madeCorners(LoadedTile& tile) {
  const std::shared_ptr<Mesh> m = overlayOf(tile);
  return m && m->geometry && m->geometry->index ? m->geometry->index->length() : 0;
}

/** the made house's corners in world metres: x0, z0, x1, z1 of their box, and the lowest and highest y */
struct Box {
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300, y0 = 1e300, y1 = -1e300;
};
Box madeBox(LoadedTile& tile) {
  Box b;
  const std::shared_ptr<Mesh> m = overlayOf(tile);
  if (!m) return b;
  const BufferAttribute& p = *m->geometry->position();
  const TileHeader& h = tile.header;
  for (size_t i = 0; i < p.length() / 3; i++) {
    const double x = h.cx + p.at(i * 3) * POS_XZ_SCALE, y = h.yBase + p.at(i * 3 + 1) * POS_Y_SCALE, z = h.cz + p.at(i * 3 + 2) * POS_XZ_SCALE;
    b.x0 = std::min(b.x0, x);
    b.x1 = std::max(b.x1, x);
    b.z0 = std::min(b.z0, z);
    b.z1 = std::max(b.z1, z);
    b.y0 = std::min(b.y0, y);
    b.y1 = std::max(b.y1, y);
  }
  return b;
}

/**
 * The walls of the made house by their facade numbers: every wall corner's u lies within 0 … L and v within
 * 0 … H (+ what a gable reaches above); returns the walls' lengths L (one per wall, sorted) and the height H
 * all of them have (-1: they differ).
 */
std::vector<double> wallLengths(LoadedTile& tile, double& height, bool& inside) {
  std::vector<double> out;
  height = -2;
  inside = true;
  const std::shared_ptr<Mesh> m = overlayOf(tile);
  if (!m) return out;
  const BufferAttribute& st = *m->geometry->getAttribute("astyle");
  const BufferAttribute& uvd = *m->geometry->getAttribute("auvd");
  for (size_t i = 0; i < st.length() / 4; i++) {
    if (st.at(i * 4) >= 8) continue;
    const double u = uvd.at(i * 4) * UV_SCALE, v = uvd.at(i * 4 + 1) * UV_SCALE, L = uvd.at(i * 4 + 2) * UV_SCALE, H = uvd.at(i * 4 + 3) * UV_SCALE;
    inside = inside && u >= -0.02 && u <= L + 0.02 && v >= -0.02 && v <= H + 0.02;
    // (a flat-roofed house's walls are four corners each, one after the other, before the roof's)
    if (i % 4 == 0) out.push_back(L);
    if (height == -2) height = H;
    else if (std::abs(height - H) > 0.03) height = -1;
  }
  std::sort(out.begin(), out.end());
  return out;
}

struct Rings {
  std::vector<float> pts;
  std::vector<uint16_t> cnt;
  std::vector<uint8_t> skip;
  bool any = false;
};
Rings ringsOf(patch::PatchSet& set, LoadedTile& t) {
  Rings r;
  r.any = bakedRings(set, t, r.pts, r.cnt, r.skip);
  return r;
}

void remade() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  {
    Place p;
    Editor ed(p.host(&store));
    LoadedTile& t = p.west();
    CHECK(bakedCorners(t) == 60 && !overlayOf(t), "two houses of the map, nothing made anew");
    // --- what the house is ---
    CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "building" && ed.selected->ref.n == 0, "the western house");
    const std::optional<BuildingSpec> was = buildingNow(ed);
    CHECK(was && was->p.size() == 8 && std::abs(was->h - 6) < 0.03 && was->r == 0 && was->roof == "flat" && was->st == 0 && was->rs == 9 && was->rc == "#787876" && was->wc == "#ebe0cc",
          "measured: four corners, 6 m to a flat roof, a house's walls (%zu corners, %.2f m, %s, style %d/%d, %s, %s)", was ? was->p.size() : 0, was ? was->h : 0, was ? was->roof.c_str() : "", was ? was->st : -1, was ? was->rs : -1,
          was ? was->wc.c_str() : "", was ? was->rc.c_str() : "");
    // --- moved 20 m north (a drag) ---
    CHECK(ed.moveTo(245, 135) && ed.session.cursor == 1, "moved");
    CHECK(bakedCorners(t) == 60 - 5 * 6, "its baked roof and its four walls are out – of the two walls on the shared line, the neighbour's (facing into this house) stays (%zu)", bakedCorners(t));
    CHECK(madeCorners(t) == 30, "a house made anew: four walls and a roof of two triangles (%zu corners)", madeCorners(t));
    {
      const Box b = madeBox(t);
      CHECK(std::abs(b.x0 - 240) < 0.03 && std::abs(b.x1 - 250) < 0.03 && std::abs(b.z0 - 130) < 0.03 && std::abs(b.z1 - 140) < 0.03 && std::abs(b.y1 - 56) < 0.03 && std::abs(b.y0 - 50) < 0.03,
            "where it was moved to, 6 m high, its foot as the map has it (2.6.0: the map's own triangles carried along) (%.2f…%.2f, %.2f…%.2f, %.2f…%.2f)", b.x0, b.x1, b.z0, b.z1, b.y0, b.y1);
      double H = 0;
      bool inside = false;
      const std::vector<double> L = wallLengths(t, H, inside);
      CHECK(L.size() == 4 && std::abs(L[0] - 10) < 0.03 && std::abs(L[3] - 10) < 0.03 && std::abs(H - 6) < 0.03 && inside, "its walls' facade numbers: four of 10 m, 6 m high (%zu, %.2f)", L.size(), H);
    }
    {
      const Rings r = ringsOf(*p.set, t);
      CHECK(r.any && r.cnt.size() == 2 && r.pts.size() == 16 && std::abs(r.pts[0] - 250) < 0.05 && *std::min_element(r.pts.begin() + 8, r.pts.end()) > 129.9 && *std::max_element(r.pts.begin() + 9, r.pts.end()) < 250.1,
            "the collisions: the neighbour's outline and the new one (%zu rings)", r.cnt.size());
    }
    CHECK(ed.selected && ed.selected->ref.n == 0 && std::abs(ed.selected->z - 135) < 0.05, "still selected, where it is now");
    CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "ground", "where it stood: the ground");
    CHECK(ed.tap(above(245, 135), DOWN) && ed.selected->kind == "building" && ed.selected->ref.n == 0, "a tap on the new house finds it");
    CHECK(ed.tap(above(255, 155), DOWN) && ed.selected->kind == "building" && ed.selected->ref.n == 1, "the neighbour stands");
    CHECK(ed.tap(above(245, 135), DOWN), "the house again");
    if (!ed.session.steps.empty()) {
      const patch::Op& o = ed.session.steps[0].ops[0];
      CHECK(o.op == "set" && o.t.k == "building" && o.v.at("p").array.size() == 8 && o.v.has("h") && o.v.has("roof") && o.v.has("wc") && o.was.at("p").array.size() == 8 &&
                std::abs(o.was.at("p").array[1].asNum() - 150) < 0.01 + 10,
            "the operation says the whole house, and what it was: %s", o.v.stringify().c_str());
    }
    CHECK(p.set->count(patch::OpState::Applied) == 1 && p.set->count(patch::OpState::Unsupported) == 0 && p.set->count(patch::OpState::Orphaned) == 0, "applied: %s", p.set->reportText().c_str());
    // --- shorter along its long side: 10 → 6 m; the windows follow the walls ---
    CHECK(resizeBuilding(ed, false, -4) && ed.session.cursor == 2, "made shorter");
    if (ed.session.steps.size() > 1) {
      const patch::Op& o = ed.session.steps[1].ops[0];
      CHECK(o.v.object.size() == 1 && o.v.has("p"), "the second change says only the outline: %s", o.v.stringify().c_str());
      double H = 0;
      bool inside = false;
      const std::vector<double> L = wallLengths(t, H, inside);
      CHECK(L.size() == 4 && std::abs(L[0] - 6) < 0.03 && std::abs(L[1] - 6) < 0.03 && std::abs(L[2] - 10) < 0.03 && inside, "two walls of 6 m, two of 10 m (%.2f %.2f %.2f %.2f)", L.size() > 3 ? L[0] : 0, L.size() > 3 ? L[1] : 0, L.size() > 3 ? L[2] : 0,
            L.size() > 3 ? L[3] : 0);
      const Box b = madeBox(t);
      CHECK(std::abs((b.x1 - b.x0) * (b.z1 - b.z0) - 60) < 0.5, "60 m² now (%.2f × %.2f)", b.x1 - b.x0, b.z1 - b.z0);
    }
    // (6 × 10 m now: its long side is the other one – across it is 6 m, and 1 m is too narrow)
  CHECK(!resizeBuilding(ed, true, -5) && ed.session.cursor == 2, "no narrower than 2 m");
    // --- three storeys ---
    CHECK(changeBuilding(ed, [] {
      Json m = Json::makeObject();
      m.set("h", Json(storeysHeight(3)));
      return m;
    }(), "ed.step.height") && storeysOf(now(ed).h) == 3,
          "three storeys");
    {
      double H = 0;
      bool inside = false;
      wallLengths(t, H, inside);
      const Box b = madeBox(t);
      CHECK(std::abs(H - 9.1) < 0.03 && inside && std::abs(b.y1 - 59.1) < 0.03, "9.1 m to the roof, the walls' numbers too (%.2f, %.2f)", H, b.y1);
    }
    // --- turned, a corner moved ---
    const double area = std::abs(ringArea(now(ed).p));
    CHECK(turnBuilding(ed, 15) && std::abs(std::abs(ringArea(now(ed).p)) - area) < 0.2, "turned by 15°, as large");
    {
      const Box b = madeBox(t);
      CHECK((b.x1 - b.x0) * (b.z1 - b.z0) > 70, "turned: its box is larger than its 60 m² (%.2f × %.2f)", b.x1 - b.x0, b.z1 - b.z0);
    }
    const std::vector<double> before = now(ed).p;
    CHECK(moveCorner(ed, 0, before[0] - 1, before[1] - 1) && std::abs(now(ed).p[0] - (before[0] - 1)) < 0.02, "a corner pulled out");
    CHECK(!moveCorner(ed, 0, before[4], before[5]) && ed.session.cursor == 5, "not onto another corner");
    {
      double H = 0;
      bool inside = false;
      const std::vector<double> L = wallLengths(t, H, inside);
      CHECK(L.size() == 4 && inside, "four walls, each with its own numbers");
    }
    // --- undo, redo ---
    CHECK(ed.undo() && ed.undo() && ed.undo() && std::abs(madeBox(t).y1 - 56) < 0.03, "undone to the shorter house");
    CHECK(ed.undo() && ed.undo() && !overlayOf(t) && bakedCorners(t) == 60 && !ringsOf(*p.set, t).any, "undone: the map's house again, nothing made anew");
    CHECK(ed.redo() && ed.redo() && ed.redo() && madeCorners(t) == 30 && std::abs(madeBox(t).y1 - 59.1) < 0.03, "redone");
    // --- hidden: nothing of it shows ---
    CHECK(ed.tap(above(245, 133), DOWN) && ed.selected->kind == "building" && hideThings(ed, {*ed.selected}) && !overlayOf(t) && bakedCorners(t) == 30, "hidden: the house made anew is not there either");
    CHECK(ed.undo() && madeCorners(t) == 30, "back");
    CHECK(ed.finish("houses").has_value() && store.list.size() == 1, "Done");
  }
  // --- a game that only loads the patch ---
  {
    const std::shared_ptr<patch::PatchDoc> doc = store.get(store.list[0].id);
    CHECK(doc && doc->ops.size() >= 1 && std::find(doc->needs.begin(), doc->needs.end(), "regen-bldg") != doc->needs.end() && std::find(doc->tiles.begin(), doc->tiles.end(), tileKey(IX, IZ)) != doc->tiles.end(),
          "the patch needs regen-bldg and names the tile");
    auto set = std::make_shared<patch::PatchSet>();
    store.addTo(*set, "");
    Place p(set);
    LoadedTile& t = p.west();
    maskBaked(*p.tiles, *set, t);
    CHECK(madeCorners(t) == 30 && bakedCorners(t) == 30 && std::abs(madeBox(t).y1 - 59.1) < 0.03, "the game: the house made anew (%zu, %zu)", madeCorners(t), bakedCorners(t));
    CHECK(ringsOf(*set, t).cnt.size() == 2, "its outline in the collisions");
    CHECK(set->count(patch::OpState::Orphaned) == 0 && set->count(patch::OpState::Unsupported) == 0 && set->count(patch::OpState::Pending) == 0, "nothing lost: %s", set->reportText().c_str());
  }
  // --- a deleted house: the patch names its tile and what a game needs ---
  {
    patch::PatchDoc d;
    patch::Op o;
    o.op = "del";
    o.t.k = "building";
    o.t.tile = tileKey(IX, IZ);
    o.t.at = {245, 155};
    o.t.len = 40;
    d.ops = {o};
    patch::describe(d);
    CHECK(d.tiles.size() == 1 && d.tiles[0] == tileKey(IX, IZ) && std::find(d.needs.begin(), d.needs.end(), "mask-bldg") != d.needs.end(), "a deleted building: its tile and mask-bldg (%zu tiles)", d.tiles.size());
  }
  tmap::built = false;
}

/** the made house's corners at its highest: are they on a line along x (true) or along z? (-1: neither / none) */
int ridgeAlongX(LoadedTile& tile, double top) {
  const std::shared_ptr<Mesh> m = overlayOf(tile);
  if (!m) return -1;
  const BufferAttribute& p = *m->geometry->position();
  const TileHeader& h = tile.header;
  double x0 = 1e300, x1 = -1e300, z0 = 1e300, z1 = -1e300;
  for (size_t i = 0; i < p.length() / 3; i++) {
    if (std::abs(h.yBase + p.at(i * 3 + 1) * POS_Y_SCALE - top) > 0.03) continue;
    const double x = h.cx + p.at(i * 3) * POS_XZ_SCALE, z = h.cz + p.at(i * 3 + 2) * POS_XZ_SCALE;
    x0 = std::min(x0, x);
    x1 = std::max(x1, x);
    z0 = std::min(z0, z);
    z1 = std::max(z1, z);
  }
  if (x0 > x1) return -1;
  if (z1 - z0 < 0.05 && x1 - x0 > 0.05) return 1;
  if (x1 - x0 < 0.05 && z1 - z0 > 0.05) return 0;
  return -1;
}

/** the styles of the made house's corners: how many of each */
std::map<int, int> stylesOf(LoadedTile& tile) {
  std::map<int, int> out;
  const std::shared_ptr<Mesh> m = overlayOf(tile);
  if (!m) return out;
  const BufferAttribute& st = *m->geometry->getAttribute("astyle");
  for (size_t i = 0; i < st.length() / 4; i++) out[static_cast<int>(st.at(i * 4))]++;
  return out;
}

void roof() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  LoadedTile& t = p.west();
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "building", "the western house");
  // a gable roof on the flat one: a ridge as the map's build gives a footprint of 10 m (3.5 m), tiles
  CHECK(setRoofForm(ed, "gable") && now(ed).roof == "gable" && std::abs(now(ed).r - 3.5) < 0.01 && now(ed).rs == BS_ROOF_TILES, "a gable roof");
  CHECK(std::abs(madeBox(t).y1 - 59.5) < 0.03 && stylesOf(t)[BS_ROOF_TILES] == 8, "its ridge 3.5 m above the eaves, two planes of tiles (%.2f)", madeBox(t).y1);
  const int along = ridgeAlongX(t, 59.5);
  CHECK(along >= 0, "the ridge is a line along a side");
  {
    // (the gable ends: walls above the eaves – their facade numbers reach the ridge, the windows fit under the eaves)
    double H = 0;
    bool inside = false;
    wallLengths(t, H, inside);
    CHECK(std::abs(H - 6) < 0.03, "the walls' height for the windows stays the eaves' (%.2f)", H);
  }
  CHECK(turnRidge(ed) && ridgeAlongX(t, 59.5) == 1 - along && now(ed).dir >= 0, "the ridge turned");
  CHECK(changeBuilding(ed, [] {
    Json m = Json::makeObject();
    m.set("r", Json(2));
    return m;
  }(), "ed.step.roof") && std::abs(madeBox(t).y1 - 58) < 0.03, "a lower ridge");
  CHECK(setRoofForm(ed, "hip") && std::abs(madeBox(t).y1 - 58) < 0.03 && stylesOf(t)[BS_ROOF_TILES] == 4 + 4 + 3 + 3, "hipped: two planes and two hipped ends (%d roof corners)", stylesOf(t)[BS_ROOF_TILES]);
  {
    Json m = Json::makeObject();
    m.set("rs", Json(static_cast<int>(BS_ROOF_METAL)));
    m.set("rc", Json("#9aa0a4"));
    m.set("st", Json(static_cast<int>(BS_WALL_BRICK)));
    m.set("wc", Json("#b4583e"));
    CHECK(changeBuilding(ed, m, "ed.step.look") && stylesOf(t)[BS_ROOF_METAL] == 14 && stylesOf(t)[BS_WALL_BRICK] == 12 && stylesOf(t)[BS_WALL_BRICK + 16] == 4, "a metal roof, brick walls (the one against the neighbour blank)");
    const std::shared_ptr<Mesh> o = overlayOf(t);
    const BufferAttribute& st = *o->geometry->getAttribute("astyle");
    bool red = false;
    for (size_t i = 0; i < st.length() / 4; i++) red = red || (st.at(i * 4) == BS_WALL_BRICK && std::abs(st.at(i * 4 + 1) - 180 * 0.94) < 9 && std::abs(st.at(i * 4 + 2) - 88 * 0.94) < 5);
    CHECK(red, "the walls in the colour chosen (a little darker or lighter by the way they face)");
  }
  CHECK(setRoofForm(ed, "flat") && std::abs(madeBox(t).y1 - 56) < 0.03, "flat again");
  // an outline of five corners has a flat roof only
  const std::vector<double> five = {240, 150, 250, 150, 250, 160, 245, 163, 240, 160};
  {
    Json m = Json::makeObject();
    Json arr = Json::makeArray();
    for (const double v : five) arr.push(Json(v));
    m.set("p", std::move(arr));
    CHECK(changeBuilding(ed, m, "ed.step.corner") && !canPitch(*buildingNow(ed)) && !setRoofForm(ed, "gable"), "five corners: no gable roof");
  }
  const size_t steps = ed.session.cursor;
  while (ed.session.cursor > 0) ed.undo();
  CHECK(steps == 7 && !overlayOf(t) && bakedCorners(t) == 60, "all undone (%zu steps)", steps);
  tmap::built = false;
}

/** the rectangles of a wall's details (windows, doors, the balconies' slabs as a band 0.2 m high): none overlaps another, none leaves the wall */
bool tidy(const gen::ObservedWall& w, double L, double H, std::string& why) {
  std::vector<std::array<double, 4>> r = w.windows;
  r.insert(r.end(), w.doors.begin(), w.doors.end());
  for (const auto& q : r)
    if (q[0] < -1e-9 || q[2] > L + 1e-9 || q[1] < -1e-9 || q[3] > H + 1e-9 || q[2] - q[0] < 0.1 || q[3] - q[1] < 0.1) {
      why = "a rectangle leaves the wall";
      return false;
    }
  for (size_t i = 0; i < r.size(); i++)
    for (size_t j = i + 1; j < r.size(); j++)
      if (r[i][0] < r[j][2] && r[j][0] < r[i][2] && r[i][1] < r[j][3] && r[j][1] < r[i][3]) {
        why = "two rectangles overlap";
        return false;
      }
  for (const auto& b : w.balconies)
    if (b[0] < -1e-9 || b[1] > L + 1e-9 || b[2] + 1.0 > H + 1e-9) {
      why = "a balcony leaves the wall";
      return false;
    }
  return true;
}

void layout() {
  BuildingSpec s;
  s.p = {0, 0, 10, 0, 10, 10, 0, 10};
  s.win = defaultWindows();
  // a wall of 10 m and 6 m: two storeys of four windows, whole and centred
  gen::ObservedWall w = wallDetails(s, 0, 10, 6);
  CHECK(w.windows.size() == 8 && std::abs(w.windows[0][0] - (10 - w.windows[3][2])) < 1e-9, "two storeys of four windows, centred (%zu)", w.windows.size());
  // a door in the middle with three steps: it is raised, the windows beside it give way
  s.door = std::array<double, 4>{0, 5, 1, 2.1};
  s.steps = 3;
  w = wallDetails(s, 0, 10, 6);
  CHECK(w.doors.size() == 1 && std::abs(w.doors[0][1] - 0.51) < 1e-9 && w.windows.size() == 6, "the door raised by its steps, two windows give way (%zu windows)", w.windows.size());
  CHECK(wallDetails(s, 1, 10, 6).doors.empty(), "the other walls have no door");
  // every size of wall, every window, a door anywhere, balconies: nothing overlaps, nothing leaves the wall
  int bad = 0;
  std::string why;
  for (double L = 0.5; L < 25; L += 0.7)
    for (double H = 2.2; H < 16; H += 0.9)
      for (const double ww : {0.5, 1.1, 2.4})
        for (const double gap : {0.3, 1.4, 3.0})
          for (const double du : {-1.0, 0.1, 3.0, 40.0}) {
            BuildingSpec t = s;
            t.win = std::array<double, 4>{ww, 1.4, 0.8, gap};
            t.door = std::array<double, 4>{0, du, 1.2, 2.3};
            t.steps = static_cast<int>(L) % 7;
            t.balc = std::array<double, 4>{0, du, 3, 1.2};
            const gen::ObservedWall x = wallDetails(t, 0, L, H);
            if (!tidy(x, L, H, why) && bad++ < 3) std::printf("  wall %.1f × %.1f, windows %.1f / %.1f, door at %.1f: %s\n", L, H, ww, gap, du, why.c_str());
          }
  CHECK(bad == 0, "no window cut or overlapping on any wall (%d walls wrong)", bad);
}

void facade() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  LoadedTile& t = p.west();
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "building", "the western house");
  const auto detail = [&]() -> size_t {
    for (const auto& o : t.overlays)
      if (o.first == "fdet" && o.second->geometry && o.second->geometry->index) return o.second->geometry->index->count();
    return 0;
  };
  // windows laid out here: geometry, and the walls flagged so that the shader draws no grid of its own
  {
    Json m = Json::makeObject();
    Json a = Json::makeArray();
    for (const double v : defaultWindows()) a.push(Json(v));
    m.set("win", std::move(a));
    CHECK(changeBuilding(ed, m, "ed.step.facade") && detail() > 0 && stylesOf(t)[16] == 12, "windows as geometry (%zu), the three free walls' style + 16 – the one against the neighbour as the map has it (%d)", detail(), stylesOf(t)[16]);
  }
  const size_t windows = detail();
  // a door on the northern wall, where the tap is; three steps
  CHECK(placeDoor(ed, 246, 149.6) && now(ed).door && (std::abs(now(ed).door->at(1) - 6) < 0.05 || std::abs(now(ed).door->at(1) - 4) < 0.05), "a door on the wall nearest the tap, where it was tapped");
  {
    Json m = Json::makeObject();
    m.set("steps", Json(3));
    CHECK(changeBuilding(ed, m, "ed.step.facade") && now(ed).steps == 3 && detail() > windows, "three steps up to it (%zu)", detail());
  }
  CHECK(placeBalcony(ed, 245, 160.5) && now(ed).balc, "balconies on the southern wall");
  const size_t beside = detail();
  // moved away from its neighbour: the details go with it, and the wall that stood against the neighbour has them now too
  CHECK(ed.moveTo(ed.selected->x, ed.selected->z - 20) && detail() > beside, "moved, its details with it, the wall that was blank too (%zu, %zu)", detail(), beside);
  const size_t all = detail();
  // the patch, in a game
  CHECK(ed.finish("facade").has_value(), "Done");
  auto set = std::make_shared<patch::PatchSet>();
  store.addTo(*set, "");
  Place g(set);
  LoadedTile& gt = g.west();
  maskBaked(*g.tiles, *set, gt);
  size_t there = 0;
  for (const auto& o : gt.overlays)
    if (o.first == "fdet" && o.second->geometry && o.second->geometry->index) there = o.second->geometry->index->count();
  CHECK(there == all, "the game: the same facade (%zu of %zu)", there, all);
  tmap::built = false;
}

/**
 * (the browser's black tile, round 2) A mask of a layer while the tile has a mesh made anew of that name (lane A's
 * roads made anew: "mark", "ground"): the mask is the tile's own mesh's, the overlay keeps its own index – before,
 * `mask` took the last mesh of the name, the overlay, and gave it back the baked mesh's whole index: corners it does
 * not have, drawn as large dark triangles over the tile, and undo gave it the same again.
 */
void maskLeavesOverlays() {
  forgetDevice();
  tmap::built = true;
  Place p;
  LoadedTile& t = p.west();
  const auto indexOf = [&](bool overlay) -> size_t {
    for (const ObjectPtr& c : t.group->children) {
      if (c->name != "mark") continue;
      bool isOverlay = false;
      for (const auto& o : t.overlays) isOverlay = isOverlay || o.second.get() == c.get();
      if (isOverlay == overlay) return std::dynamic_pointer_cast<Mesh>(c)->geometry->index->length();
    }
    return 0;
  };
  // the paint masked once (a bar of it taken away), then a road made anew puts a "mark" of its own into the tile
  CHECK(p.tiles->mask(t.key, "mark", [](double x, double, double) { return std::abs(x - 140) < 2; }) == 2 && indexOf(false) == 12, "a bar of paint out");
  const std::vector<double> pos = {120, 50.05, 290, 121, 50.05, 290, 121, 50.05, 291};
  CHECK(p.tiles->overlay(t.key, "mark", pos, {0, 1, 2}, {0, 0, 0}) && indexOf(true) == 3, "a road's paint made anew");
  // masked again (another step), and nothing masked (undo): the overlay keeps its one triangle, the baked paint its own
  p.tiles->mask(t.key, "mark", [](double x, double, double) { return std::abs(x - 160) < 2; });
  CHECK(indexOf(true) == 3 && indexOf(false) == 12, "masked again: the overlay keeps its own (%zu), the paint loses another bar (%zu)", indexOf(true), indexOf(false));
  p.tiles->mask(t.key, "mark", nullptr);
  CHECK(indexOf(true) == 3 && indexOf(false) == 18, "nothing masked: the overlay as it was (%zu), the paint whole (%zu)", indexOf(true), indexOf(false));
  tmap::built = false;
}

void plain() {
  // an outline of the map with corners on its sides and a sliver: made plain
  const std::vector<double> ring = {0, 0, 0, 10, 0.05, 10.02, 5, 10.03, 10, 10, 10, 0, 5, 0};
  const std::vector<double> p = plainRing(ring);
  CHECK(p.size() == 8 && ringArea(p) > 0, "four corners, counter-clockwise (%zu)", p.size());
  CHECK(storeysOf(storeysHeight(4)) == 4 && std::abs(storeysHeight(2) - 6.2) < 1e-9, "storeys and heights");
}

/** how many corners of the made walls are blank (style + 16: no windows of the shader's) */
int blankCorners(LoadedTile& tile) {
  int n = 0;
  for (const auto& [st, c] : stylesOf(tile))
    if (st >= 16 && st < 24) n += c;
  return n;
}

double maxX(const std::vector<double>& p) {
  double m = -1e300;
  for (size_t i = 0; i + 1 < p.size(); i += 2) m = std::max(m, p[i]);
  return m;
}
double minX(const std::vector<double>& p) {
  double m = 1e300;
  for (size_t i = 0; i + 1 < p.size(); i += 2) m = std::min(m, p[i]);
  return m;
}

/** B1: terraced houses – a house moved against its neighbour ends at the neighbour's wall, the wall there is blank */
void terraced() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  LoadedTile& t = p.west();
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "building" && ed.selected->ref.n == 0, "the western house");
  // recoloured where it stands: its wall against the neighbour is blank, its own old one out, the neighbour's stays
  {
    Json m = Json::makeObject();
    m.set("wc", Json("#c08060"));
    CHECK(changeBuilding(ed, m, "ed.step.look") && bakedCorners(t) == 30 && blankCorners(t) == 0, "drawn again in place (2.6.0: kept – its walls as the map has them, none blanked: %d), the baked house out but the neighbour whole (%zu)", blankCorners(t), bakedCorners(t));
  }
  // moved 3 m into the neighbour: cut back at its wall
  CHECK(moveBuilding(ed, 3, 0), "moved 3 m east");
  {
    const BuildingSpec s = now(ed);
    CHECK(std::abs(maxX(s.p) - 250) < 0.02 && std::abs(minX(s.p) - 243) < 0.02 && std::abs(std::abs(ringArea(s.p)) - 70) < 0.5, "it ends at the neighbour's wall (%.2f … %.2f)", minX(s.p), maxX(s.p));
    CHECK(blankCorners(t) == 0 && s.keep, "still the map's own house, made narrower (%d corners blank)", blankCorners(t));
  }
  // away from it: nothing blank; the neighbour keeps its wall (its own triangles stay)
  CHECK(moveBuilding(ed, -6, 0) && maxX(now(ed).p) < 245 && blankCorners(t) == 0 && bakedCorners(t) == 30, "moved away: no blank wall, the neighbour closed (%d, %zu)", blankCorners(t), bakedCorners(t));
  // into the neighbour as a whole: no
  const size_t cursor = ed.session.cursor;
  CHECK(!moveBuilding(ed, 14, 0) && ed.session.cursor == cursor, "not into the neighbour");
  // the pick: a tap where it stood (now ground) is not taken for it, a tap on the neighbour is the neighbour
  CHECK(ed.tap(above(249.5, 155), DOWN) && ed.selected->kind != "building", "where it stood: not the moved house (%s)", ed.selected ? ed.selected->kind.c_str() : "none");
  CHECK(ed.tap(above(250.4, 155), DOWN) && ed.selected->kind == "building" && ed.selected->ref.n == 1, "beside its old wall: the neighbour");
  // the list of the things here: both houses, the moved one where it stands now
  {
    int houses = 0;
    bool movedThere = false;
    for (const Thing& th : thingsNear(ed.world(), {}, 245, 155, 40))
      if (th.kind == "building") {
        houses++;
        movedThere = movedThere || (th.ref.n == 0 && th.x < 242);
      }
    CHECK(houses == 2 && movedThere, "Things here: two houses, the moved one at its new place (%d)", houses);
  }
  tmap::built = false;
}

/** B1: a new house from an outline tapped on the ground */
void newHouse() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  {
    Place p;
    Editor ed(p.host(&store));
    LoadedTile& t = p.west();
    // the outline: three taps a little off a right angle – a rectangle of 12 × 10 m
    const std::vector<double> o = houseOutline({200, 140, 212, 140.4, 212, 150});
    CHECK(o.size() == 8 && std::abs(std::abs(ringArea(o)) - 115.2) < 1, "three corners at a right angle: a rectangle (%zu corners, %.1f m²)", o.size() / 2, std::abs(ringArea(o)));
    CHECK(houseOutline({200, 140, 201, 140}).empty() && houseOutline({200, 140, 210, 140, 205, 140.1}).empty(), "no outline from two corners or a line");
    const std::array<double, 2> c = snapCorner({0, 0, 10, 0}, 10.5, 8);
    CHECK(std::abs(c[0] - 10) < 1e-9 && std::abs(c[1] - 8) < 1e-9, "a corner near the right angle is put at it");
    CHECK(addBuilding(ed, {200, 140, 212, 140.4, 212, 150}, 2, "gable") && ed.session.cursor == 1, "a new house");
    CHECK(ed.selected && ed.selected->kind == "building" && !ed.selected->ref.p.empty(), "it is selected (%s)", ed.selected ? ed.selected->ref.p.c_str() : "none");
    CHECK(madeCorners(t) > 0 && bakedCorners(t) == 60, "made by the mesher; the map's houses untouched (%zu, %zu)", madeCorners(t), bakedCorners(t));
    CHECK(now(ed).roof == "gable" && storeysOf(now(ed).h) == 2 && std::abs(madeBox(t).y1 - (50 + 6.2 + now(ed).r)) < 0.05, "two storeys, a gable roof (%.2f)", madeBox(t).y1);
    CHECK(ringsOf(*p.set, t).cnt.size() == 3, "its outline in the collisions");
    CHECK(ed.tap(above(206, 145), DOWN) && ed.selected->kind == "building" && !ed.selected->ref.p.empty(), "a tap on it finds it");
    bool listed = false;
    for (const Thing& th : thingsNear(ed.world(), {}, 206, 145, 20)) listed = listed || (th.kind == "building" && !th.ref.p.empty());
    CHECK(listed, "Things here lists it");
    // a storey more, moved: changes of the new house
    {
      Json m = Json::makeObject();
      m.set("h", Json(storeysHeight(3)));
      CHECK(changeBuilding(ed, m, "ed.step.height") && storeysOf(now(ed).h) == 3 && ed.session.cursor == 2, "a storey more");
    }
    CHECK(ed.moveTo(ed.selected->x - 20, ed.selected->z) && minX(now(ed).p) < 181, "moved 20 m west");
    CHECK(ed.undo() && ed.undo() && storeysOf(now(ed).h) == 2 && ed.undo() && !overlayOf(t) && ringsOf(*p.set, t).cnt.size() == 0, "undone: no new house");
    CHECK(ed.tap(above(206, 145), DOWN) && ed.selected->kind != "building", "a tap there meets the ground");
    CHECK(ed.redo() && ed.redo() && ed.redo() && madeCorners(t) > 0 && ed.tap(above(186, 145), DOWN) && ed.selected->kind == "building" && storeysOf(now(ed).h) == 3, "redone (where it was moved to)");
    // against the eastern house of the map: cut back at its wall, the wall there blank
    CHECK(addBuilding(ed, {255, 150, 268, 150, 268, 160}, 1, "flat") && std::abs(minX(now(ed).p) - 260) < 0.02, "a house drawn into the neighbour ends at its wall (%.2f)", minX(now(ed).p));
    CHECK(blankCorners(t) == 4, "its wall against the neighbour blank (%d)", blankCorners(t));
    CHECK(!addBuilding(ed, {251, 151, 259, 151, 259, 159}, 1, "flat"), "not inside another house");
    // deleted again within the session: nothing of it in the patch
    CHECK(removeThings(ed, {*ed.selected}) && ringsOf(*p.set, t).cnt.size() == 3, "the second one deleted");
    CHECK(ed.finish("new houses").has_value() && store.list.size() == 1, "Done");
  }
  {
    const std::shared_ptr<patch::PatchDoc> doc = store.get(store.list[0].id);
    CHECK(doc && doc->ops.size() == 1 && doc->ops[0].op == "add" && doc->ops[0].k == "building" && std::abs(doc->ops[0].v.at("h").asNum() - storeysHeight(3)) < 0.01, "the patch: one house added, as it is now (%zu ops)", doc ? doc->ops.size() : 0);
    CHECK(doc && std::find(doc->needs.begin(), doc->needs.end(), "regen-bldg") != doc->needs.end() && std::find(doc->tiles.begin(), doc->tiles.end(), tileKey(IX, IZ)) != doc->tiles.end(), "it needs regen-bldg and names the tile");
    auto set = std::make_shared<patch::PatchSet>();
    store.addTo(*set, "");
    Place p(set);
    LoadedTile& t = p.west();
    maskBaked(*p.tiles, *set, t);
    CHECK(madeCorners(t) > 0 && bakedCorners(t) == 60 && ringsOf(*set, t).cnt.size() == 3, "the game: the new house, in the collisions");
    CHECK(set->count(patch::OpState::Applied) == 1 && set->count(patch::OpState::Unsupported) == 0 && set->count(patch::OpState::Pending) == 0, "applied: %s", set->reportText().c_str());
  }
  tmap::built = false;
}

}  // namespace

// --- 2.6.x lane editor: windows after a resize; a painted garage made a real one ---
void lane26x() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  {
    Place p;
    Editor ed(p.host(&store));
    CHECK(addBuilding(ed, {200, 140, 212, 140, 212, 150}, 2, "flat"), "a house of 12 × 10 m");
    std::optional<BuildingSpec> s = buildingNow(ed);
    CHECK(s && wallMisfits(*s).empty(), "nothing put on it: nothing misfits");
    // a window of its own near the end of the long wall, a door near its start
    size_t lw = 0;
    double longest = 0;
    for (size_t i = 0; s && i < s->p.size() / 2; i++) {
      const size_t j = (i + 1) % (s->p.size() / 2);
      const double l = std::hypot(s->p[j * 2] - s->p[i * 2], s->p[j * 2 + 1] - s->p[i * 2 + 1]);
      if (l > longest) {
        longest = l;
        lw = i;
      }
    }
    CHECK(std::abs(longest - 12) < 0.05, "its long wall is 12 m (%.2f)", longest);
    CHECK(changeWall(ed, lw, [](WallFacade& f, const BuildingSpec&) {
            f.one.push_back({10.5, 1.0, 1.2, 1.3});
            f.doors.push_back({1.0, 1.0, 2.1, 0});
            return true;
          }),
          "a window and a door on the long wall");
    s = buildingNow(ed);
    CHECK(s && wallMisfits(*s).empty(), "they fit the 12 m wall");
    // the house made shorter by 4 m: wall 0 is 8 m now – the window at 10.5 m sticks out (the door at 1 m may have moved with it)
    CHECK(resizeBuilding(ed, false, -4), "made 4 m shorter");
    s = buildingNow(ed);
    const std::vector<WallMisfit> bad = s ? wallMisfits(*s) : std::vector<WallMisfit>();
    bool window = false;
    for (const WallMisfit& m : bad) window = window || (m.what == "one" && m.movable);
    CHECK(window, "after the resize the window no longer fits its wall (%zu misfits)", bad.size());
    const size_t steps = ed.session.cursor;
    CHECK(fitWalls(ed, false) && ed.session.cursor == steps + 1, "fitted: one step");
    s = buildingNow(ed);
    CHECK(s && wallMisfits(*s).empty() && s->fw.count(lw) && s->fw.at(lw).one.size() == 1, "the window is on the wall again, kept (%zu misfits)", s ? wallMisfits(*s).size() : 99);
    // smaller still: 2.5 m – the window (1.2 m) would fit somewhere, but here it is taken away
    // (its long side is the other one now: the wall shortened again is "across" it)
    CHECK(resizeBuilding(ed, true, -5.5), "made 5.5 m shorter again");
    s = buildingNow(ed);
    CHECK(s && !wallMisfits(*s).empty(), "it sticks out again");
    CHECK(fitWalls(ed, true), "what does not fit taken away");
    s = buildingNow(ed);
    CHECK(s && wallMisfits(*s).empty() && (s->fw.count(lw) == 0 || s->fw.at(lw).one.empty()), "the window is gone");
    CHECK(!fitWalls(ed, false), "nothing more to fit");
  }
  {
    Place p;
    Editor ed(p.host(&store));
    // a garage of the map: a small building whose walls are painted as a garage's (BS_WALL_GARAGE) – 6.2 × 5.6 m
    CHECK(addBuilding(ed, {230, 140, 236.2, 140, 236.2, 145.6}, 1, "flat"), "a small building");
    CHECK(!paintedGarage(ed), "a house's walls: no garage");
    Json st = Json::makeObject();
    st.set("st", Json(static_cast<double>(BS_WALL_GARAGE)));
    CHECK(changeBuilding(ed, st, "ed.step.look") && paintedGarage(ed), "its walls a garage's: a painted garage");
    const size_t steps = ed.session.cursor;
    CHECK(makeGarageReal(ed) && ed.session.cursor == steps + 1, "made a real one: one step");
    CHECK(ed.selected && garageThing(*ed.selected), "the garage is selected");
    if (ed.selected && garageThing(*ed.selected)) {
      const patch::GarageSpec g = garageOf(*ed.selected);
      CHECK(g.n == 2 && g.body && std::abs(ed.selected->x - 233.1) < 0.3 && std::abs(ed.selected->z - 142.8) < 0.3, "two bays on its footprint (%d bays at %.2f, %.2f)", g.n, ed.selected->x, ed.selected->z);
      CHECK(std::abs(patch::garageWidth(g) - 6.2) < 0.6, "as long as the building (%.2f m)", patch::garageWidth(g));
    }
    bool house = false;
    for (const patch::Op& o : ed.session.steps.back().ops) house = house || (o.op == "del" && o.t.k == "building");
    CHECK(house, "the painted building goes in the same step");
    ed.undo();
    CHECK(paintedGarage(ed) || !ed.selected, "undone: the building is back");
  }
  tmap::built = false;
}
// --- 2.6.x lane editor: end ---

int main() {
  lane26x();  // (2.6.x lane editor)
  plain();
  maskLeavesOverlays();
  layout();
  remade();
  roof();
  facade();
  terraced();
  newHouse();
  if (failures) {
    std::printf("editor_buildings_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_buildings_test: ok");
  return 0;
}
