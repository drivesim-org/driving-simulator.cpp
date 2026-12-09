// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0 (lane b, the user's request 7 – "I can not add a door to an existing house, only to a new one, or I do not
 * know how"): on the small made-up map of editor_things.h, whose western tile has two houses wall to wall (240…250
 * and 250…260 east, 150…160 south, 6 m to a flat roof, on ground at 50 m; with `detailed` a measured window on each
 * northern wall):
 *
 *  - a door tapped onto the western house's northern wall: the house is **kept** – what is drawn of it are the tile's
 *    own triangles (the roof's corners, style and colour as the map has them; the other walls untouched), not the
 *    map's extrusion of its outline; only the wall with the door has its windows as geometry – the ones the shader
 *    drew there, but for the two the door stands in; the neighbour stays whole; the record says `keep`;
 *  - one more step up to that door, a garage's door beside it; undone and done again;
 *  - the kept house moved, made longer and higher: its own triangles carried along (the roof still the map's, the
 *    walls' facade numbers to the new sizes); another roof form makes it anew; "Its measured shape again" brings the
 *    map's back with what was added;
 *  - the patch in a game draws the same;
 *  - walls against a neighbour: blank only along the stretch where it stands; the windows the map's shader draws;
 *  - a row of houses: three more of the house wall to wall, the walls between them blank, none into a house that
 *    stands; undone as one step;
 *  - the screens: the inspector opens with "Add to this house" – Door pressed, the wall tapped: the door is there;
 *    a window likewise; the wall view's materials one press away.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>

#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/building_keep.h"
#include "editor/tools/building_paint.h"
#include "editor/tools/building_roof.h"
#include "editor/tools/facade.h"
#include "editor_b26.h"
#include "editor_things.h"
#include "engine/engine.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/editor/library.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "world/tilefmt.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using b26::Tri;
using dom::El;

namespace {

BuildingSpec now(const Editor& ed) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  return s ? *s : BuildingSpec{};
}

/** the roof's triangles of what is made anew, and whether they are the map's: level at `y`, over x0 … x1, z0 … z1, the map's style and colour */
bool mapsRoof(const std::vector<Tri>& all, double y, double x0, double x1, double z0, double z1, std::string& why) {
  size_t n = 0;
  for (const Tri& t : all) {
    if (!t.roof()) continue;
    n++;
    if (t.style != 9 || t.colour != std::array<int, 3>{120, 120, 118}) {
      why = "a roof's triangle of style " + std::to_string(t.style);
      return false;
    }
    for (const b26::P& p : {t.a, t.b, t.c})
      if (std::abs(p.y - y) > 0.011 || (std::abs(p.x - x0) > 0.021 && std::abs(p.x - x1) > 0.021) || (std::abs(p.z - z0) > 0.021 && std::abs(p.z - z1) > 0.021)) {
        why = "a roof's corner at " + std::to_string(p.x) + " " + std::to_string(p.y) + " " + std::to_string(p.z);
        return false;
      }
  }
  if (n != 2) {
    why = std::to_string(n) + " triangles of roof";
    return false;
  }
  return true;
}

size_t count(const std::vector<Tri>& all, const std::function<bool(const Tri&)>& which) { return static_cast<size_t>(std::count_if(all.begin(), all.end(), which)); }

void kept() {
  forgetDevice();
  tmap::built = true;
  tmap::detailed = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  LoadedTile& t = p.west();
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected && ed.selected->kind == "building", "the western house");
  const BuildingSpec first = now(ed);
  const size_t N = b26::wallNear(first, 245, 150);
  CHECK(first.keep && first.kept && mapBuilding(ed), "a house of the map is the map's own");
  CHECK(first.kept && first.kept->windows.size() == 4 && first.kept->windows[N].size() == 8 && !first.kept->measured[N], "its northern wall: the eight windows the shader draws (%zu)",
        first.kept ? first.kept->windows[N].size() : 0);
  CHECK(b26::own(t).size() == 20 && b26::made(t, "bldg").empty(), "nothing made anew yet");
  const size_t details = b26::own(t, "fdet").size();

  // --- a door on its northern wall ---
  CHECK(tapWall(ed, N, "door", 5, 1), "a door on the northern wall");
  {
    const std::vector<Tri> own = b26::own(t), made = b26::made(t, "bldg");
    CHECK(own.size() == 10, "the tile's own triangles of the house are out, the neighbour's stay (%zu left)", own.size());
    CHECK(made.size() == 10, "the house drawn again: its ten triangles (%zu)", made.size());
    std::string why;
    CHECK(mapsRoof(made, 56, 240, 250, 150, 160, why), "the roof is the map's, untouched: %s", why.c_str());
    const std::vector<Tri> north = b26::onPlane(made, true, 150);
    CHECK(north.size() == 2 && north[0].style == 16 && north[1].style == 16, "the wall with the door: no window grid of the shader's (%zu triangles)", north.size());
    CHECK(count(made, [](const Tri& x) { return x.upright() && x.style == 0; }) == 6, "the other walls as the map has them");
    CHECK(!north.empty() && std::abs(north[0].uvd[2] - 10) < 0.05 && std::abs(north[0].uvd[3] - 6) < 0.05, "the wall's numbers: 10 m long, 6 m high (%.2f, %.2f)", north.empty() ? 0 : north[0].uvd[2], north.empty() ? 0 : north[0].uvd[3]);
    const BuildingSpec s = now(ed);
    CHECK(s.keep && s.roof == "flat" && s.fw.count(N) && s.fw.at(N).doors.size() == 1, "kept, and its wall says the door");
    CHECK(specRecord(s).at("keep").asNum() == 1, "the record says keep");
    const std::optional<WallView> view = wallView(ed, N);
    CHECK(view && view->kept && view->layout.w.doors.size() == 1 && view->layout.w.windows.size() == 6, "the wall view: the door and the six windows it does not stand in (%zu)",
          view ? view->layout.w.windows.size() : 0);
    // (the door: 1 m wide in the middle of the wall, on the ground)
    const std::vector<Tri> fdet = b26::made(t, "fdet");
    CHECK(fdet.size() >= 14, "the door and the windows as geometry (%zu triangles)", fdet.size());
    bool out = false;
    for (const Tri& d : fdet) out = out || d.middle().z > 150.6 || d.middle().x < 239.5 || d.middle().x > 250.5;
    CHECK(!out, "all of it on the northern wall");
    // (the measured window the map has on that wall stays: nothing new lies on it)
    if (details > 0) {
      // (its two triangles: 2 m × 2 m from 52 m up, 5 cm out of the wall)
      const size_t window = count(fdet, [](const Tri& d) {
        return std::abs(d.a.z - 149.95) < 0.021 && std::abs(d.b.z - 149.95) < 0.021 && std::abs(d.c.z - 149.95) < 0.021 && std::abs(d.foot() - 52) < 0.011 && std::abs(d.top() - 54) < 0.011 && std::min({d.a.x, d.b.x, d.c.x}) > 242.97 &&
               std::max({d.a.x, d.b.x, d.c.x}) < 245.03;
      });
      CHECK(window == 2, "the map's measured window is still there (%zu triangles of it among %zu)", window, fdet.size());
      CHECK(b26::own(t, "fdet").size() == details - 2, "… drawn once: the tile's own of it is out (%zu of %zu)", b26::own(t, "fdet").size(), details);
    }
  }
  // --- a step up to it, a garage's door beside it ---
  CHECK(tapWall(ed, N, "steps", 5.2, 0.5) && now(ed).fw.at(N).doors[0][3] == 1, "one step up to the door");
  CHECK(tapWall(ed, N, "garage", 8.2, 1) && now(ed).fw.at(N).doors.size() == 2 && std::abs(now(ed).fw.at(N).doors[1][1] - 2.5) < 1e-9, "a garage's door, 2.5 m wide");
  CHECK(!tapWall(ed, N, "garage", 5, 1), "none where the door is");
  {
    std::string why;
    CHECK(mapsRoof(b26::made(t, "bldg"), 56, 240, 250, 150, 160, why), "the roof still the map's: %s", why.c_str());
  }
  CHECK(ed.undo() && ed.undo() && ed.undo() && b26::own(t).size() == 20 && b26::made(t, "bldg").empty(), "undone: the house of the map");
  CHECK(ed.redo() && ed.redo() && ed.redo() && b26::own(t).size() == 10 && now(ed).fw.at(N).doors.size() == 2, "done again");

  // --- moved, longer, higher: the map's own triangles carried along ---
  CHECK(moveBuilding(ed, 0, -20) && now(ed).keep, "moved 20 m north: still the map's own");
  {
    std::string why;
    CHECK(mapsRoof(b26::made(t, "bldg"), 56, 240, 250, 130, 140, why), "its roof with it: %s", why.c_str());
    bool with = true;
    for (const Tri& d : b26::made(t, "fdet")) with = with && d.middle().z < 141;
    CHECK(with && !b26::made(t, "fdet").empty(), "its door, windows and the measured window with it");
  }
  CHECK(resizeBuilding(ed, false, 2) && now(ed).keep, "2 m longer: still kept");
  {
    const std::vector<Tri> made = b26::made(t, "bldg");
    double longest = 0;
    for (const Tri& x : made)
      if (x.upright()) longest = std::max(longest, x.uvd[2]);
    CHECK(made.size() == 10 && std::abs(longest - 12) < 0.05, "the same ten triangles, the long walls' number 12 m (%.2f)", longest);
  }
  {
    Json m = Json::makeObject();
    m.set("h", Json(9));
    CHECK(changeBuilding(ed, m, "ed.step.height") && now(ed).keep, "9 m to the eaves: still kept");
    double top = -1e300, foot = 1e300;
    for (const Tri& x : b26::made(t, "bldg")) {
      top = std::max(top, x.top());
      foot = std::min(foot, x.foot());
    }
    CHECK(std::abs(top - 59) < 0.011 && std::abs(foot - 50) < 0.011, "walls and roof up to 59 m, the foot where it was (%.2f, %.2f)", top, foot);
  }
  // --- another roof: made anew; the measured shape again ---
  CHECK(setRoofForm(ed, "gable") && !now(ed).keep, "a gable roof: the house is made anew");
  {
    double top = -1e300;
    for (const Tri& x : b26::made(t, "bldg")) top = std::max(top, x.top());
    CHECK(top > 59.5 && b26::made(t, "bldg").size() > 10, "a ridge above the eaves (%.2f)", top);
  }
  CHECK(keepBuilding(ed) && now(ed).keep && !keepBuilding(ed), "its measured shape again");
  {
    std::string why;
    CHECK(mapsRoof(b26::made(t, "bldg"), 56, 240, 250, 150, 160, why), "the map's roof where it was measured: %s", why.c_str());
    CHECK(now(ed).fw.count(N) && now(ed).fw.at(N).doors.size() == 2 && !b26::made(t, "fdet").empty(), "what was added stays");
  }
  // --- a flat roof chosen on the kept house is that form too: the map's extrusion ---
  CHECK(setRoofForm(ed, "flat") && !now(ed).keep && ed.undo() && now(ed).keep, "a form chosen replaces the measured roof; undone");
  // --- the game ---
  const size_t bldg = b26::made(t, "bldg").size(), fdet = b26::made(t, "fdet").size();
  CHECK(ed.finish("door").has_value(), "Done");
  {
    auto set = std::make_shared<patch::PatchSet>();
    store.addTo(*set, "");
    for (auto& entry : set->patches) {
      const std::string text = patch::patchText(*entry.doc);
      auto back = std::make_shared<patch::PatchDoc>();
      std::string why;
      CHECK(patch::parsePatch(text, *back, &why), "read back: %s", why.c_str());
      entry.doc = back;
    }
    Place g(set);
    LoadedTile& gt = g.west();
    maskBaked(*g.tiles, *set, gt);
    std::string why;
    CHECK(b26::made(gt, "bldg").size() == bldg && b26::made(gt, "fdet").size() == fdet && b26::own(gt).size() == 10 && mapsRoof(b26::made(gt, "bldg"), 56, 240, 250, 150, 160, why),
          "the game: the same house (%zu of %zu, %zu of %zu) %s", b26::made(gt, "bldg").size(), bldg, b26::made(gt, "fdet").size(), fdet, why.c_str());
    CHECK(set->count(patch::OpState::Orphaned) == 0, "%s", set->reportText().c_str());
  }
  tmap::built = false;
  tmap::detailed = false;
}

/** (asked by lane p) a rectangle of a wall made plain where a model is attached: the map's window there is not drawn */
void blank() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  LoadedTile& t = p.west();
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected && ed.selected->kind == "building", "the western house");
  const patch::Ref house = ed.selected->ref;
  const BuildingSpec first = now(ed);
  const size_t N = b26::wallNear(first, 245, 150);
  ed.select(std::nullopt);
  CHECK(!ed.selected && buildingOf(ed, house) && buildingOf(ed, house)->keep && first.kept && first.kept->windows[N].size() == 8, "the house by its ref, not selected");
  if (!first.kept || first.kept->windows[N].empty()) return;
  // (one of the windows the map draws on the northern wall, upper storey)
  std::array<double, 4> w = first.kept->windows[N][0];
  for (const auto& q : first.kept->windows[N])
    if (q[1] > 2.9) w = q;
  CHECK(blankFacadeAt(ed, house, N, w[0] - 0.1, w[2] + 0.1, w[1] - 0.1, w[3] + 0.1), "the wall plain where that window is");
  CHECK(!blankFacadeOp(ed, house, N, w[0] - 0.1, w[2] + 0.1, w[1] - 0.1, w[3] + 0.1) && !blankFacadeOp(ed, house, 9, 1, 2, 1, 2) && !blankFacadeOp(ed, house, N, 1, 1.01, 1, 2), "not twice, not on a wall that is not there, not a line");
  {
    const std::optional<BuildingSpec> s = buildingOf(ed, house);
    CHECK(s && s->keep && s->fw.count(N) && s->fw.at(N).blank.size() == 1 && s->detailedWall(N) && !s->detailedWall((N + 2) % 4), "the house kept; its wall says the rectangle");
    const std::vector<Tri> made = b26::made(t, "bldg"), fdet = b26::made(t, "fdet");
    std::string why;
    CHECK(made.size() == 10 && b26::own(t).size() == 10 && mapsRoof(made, 56, 240, 250, 150, 160, why), "drawn again as the map has it, the roof untouched: %s", why.c_str());
    CHECK(s && wallLayout(*s, N, 10, 6).w.windows.size() == 7, "seven of the eight windows are left (%zu)", s ? wallLayout(*s, N, 10, 6).w.windows.size() : 0);
    // (2.6 fix – the look check: a crate fixed to a wall hid the whole window, four times its size) a model over a
    // corner of another window only: that window stays, the model stands in front of it; one over its middle: gone
    if (s) {
      std::array<double, 4> q = first.kept->windows[N][0];
      for (const auto& c : first.kept->windows[N])
        if (c[1] < 2.9) q = c;
      BuildingSpec corner = *s, middle = *s;
      corner.fw[N].blank.push_back({q[0] - 0.5, q[3] - 0.3, q[0] + 0.3, q[3] + 0.5});
      const double cu = (q[0] + q[2]) / 2, cv = (q[1] + q[3]) / 2;
      middle.fw[N].blank.push_back({cu - 0.2, cv - 0.2, cu + 0.2, cv + 0.2});
      const auto has = [&](const BuildingSpec& b) {
        for (const auto& c : wallLayout(b, N, 10, 6).w.windows)
          if (std::abs(c[0] - q[0]) < 1e-6 && std::abs(c[1] - q[1]) < 1e-6) return true;
        return false;
      };
      CHECK(has(*s) && has(corner) && wallLayout(corner, N, 10, 6).w.windows.size() == 7, "a model over a corner of a window: the window stays (%zu windows)", wallLayout(corner, N, 10, 6).w.windows.size());
      CHECK(!has(middle) && wallLayout(middle, N, 10, 6).w.windows.size() == 6, "a model over its middle, even a small one: that window is not drawn");
    }
    // (no detail is drawn in the rectangle: along the wall from its first corner, up from 50 m)
    const double x0 = s->p[N * 2], dir = s->p[((N + 1) % 4) * 2] > x0 ? 1 : -1;
    const double xa = std::min(x0 + dir * w[0], x0 + dir * w[2]), xb = std::max(x0 + dir * w[0], x0 + dir * w[2]);
    size_t in = 0;
    for (const Tri& d : fdet) in += d.middle().x > xa && d.middle().x < xb && d.middle().y > 50 + w[1] && d.middle().y < 50 + w[3] ? 1 : 0;
    CHECK(!fdet.empty() && in == 0, "nothing drawn where the model stands (%zu triangles there, %zu in all)", in, fdet.size());
  }
  // in a step of the caller's own, with something else: undone together
  {
    const std::optional<patch::Op> back = unblankFacadeOp(ed, house, N, w[0] - 0.1, w[2] + 0.1, w[1] - 0.1, w[3] + 0.1);
    CHECK(back && back->op == "set" && back->t.k == "building", "the operation that takes the rectangle away");
    if (back) {
      Step step;
      step.label = "ed.step.facade";
      step.ops = {*back};
      CHECK(ed.apply(std::move(step)) && buildingOf(ed, house) && !buildingOf(ed, house)->fw.count(N), "applied: the wall says nothing any more");
      CHECK(b26::made(t, "fdet").empty() && b26::onPlane(b26::made(t, "bldg"), true, 150).size() == 2 && b26::onPlane(b26::made(t, "bldg"), true, 150)[0].style == 0, "the shader draws the wall's windows again");
    }
  }
  CHECK(ed.undo() && buildingOf(ed, house)->fw.count(N) && ed.undo() && b26::own(t).size() == 20 && b26::made(t, "bldg").empty(), "undone: the rectangle again, then the house of the map");
  tmap::built = false;
}

void rules() {
  // a wall against a neighbour for a stretch: blank only there
  const std::vector<double> house{0, 0, 10, 0, 10, 10, 0, 10};
  {
    const auto against = wallsAgainst(house, {{10, 2, 20, 2, 20, 6, 10, 6}});
    CHECK(against.size() == 1 && against.count(1) && against.at(1).size() == 1, "one wall, one stretch");
    if (against.count(1) && !against.at(1).empty()) {
      const auto& s = against.at(1)[0];
      CHECK(std::abs(s[0] - 2) < 0.3 && std::abs(s[1] - 6) < 0.3 && !whollyAgainst(against.at(1), 10), "from 2 m to 6 m along it (%.2f … %.2f)", s[0], s[1]);
      BuildingSpec spec;
      spec.p = house;
      spec.h = 6;
      spec.win = defaultWindows();
      const size_t free = wallLayout(spec, 1, 10, 6).w.windows.size();
      spec.against = against;
      const WallLayout lay = wallLayout(spec, 1, 10, 6);
      bool in = false;
      for (const auto& w : lay.w.windows) in = in || (w[2] > s[0] && w[0] < s[1]);
      CHECK(!in && !lay.w.windows.empty() && lay.w.windows.size() < free, "windows beside the neighbour, none where it stands (%zu of %zu)", lay.w.windows.size(), free);
      spec.fw[1].doors = {{4, 1.0, 2.1, 0}};
      CHECK(wallLayout(spec, 1, 10, 6).w.doors.empty(), "no door against the neighbour");
    }
    const auto whole = wallsAgainst(house, {{10, 0, 20, 0, 20, 10, 10, 10}});
    CHECK(whole.count(1) && whollyAgainst(whole.at(1), 10) && partyWalls(house, {{10, 0, 20, 0, 20, 10, 10, 10}})[1], "a wall against its neighbour from end to end");
  }
  // the windows the shader draws: a house's wall 10 m × 6 m has 4 × 2, none cut
  {
    const auto w = shaderWindows(0, 10, 6);
    bool inside = true;
    for (const auto& r : w) inside = inside && r[0] > 0 && r[2] < 10 && r[1] > 0 && r[3] < 6 && std::abs(r[2] - r[0] - 1.15) < 1e-9;
    CHECK(w.size() == 8 && inside && shaderWindows(5, 10, 6).empty() && shaderWindows(0, 1.5, 6).empty(), "the shader's grid (%zu)", w.size());
  }
  // a record of a wall's materials, there and back
  {
    WallFacade f;
    f.mat.st = 6;
    f.band[BAND_GABLE].wc = "#806040";
    f.band[BAND_PLINTH].st = 5;
    f.plinth = 0.8;
    f.split = 4;
    f.beyond.wt = "a-0123";
    const WallFacade g = wallFacadeOf(wallFacadeRecord(f));
    CHECK(g.mat == f.mat && g.band == f.band && std::abs(g.plinth - 0.8) < 1e-9 && std::abs(g.split - 4) < 1e-9 && g.beyond == f.beyond && g.painted() && !g.detailed() && !g.empty(), "a wall's materials through its record");
    CHECK(WallFacade{}.empty() && !WallFacade{}.painted(), "nothing said: nothing kept");
  }
}

void row() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  LoadedTile& t = p.west();
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected && ed.selected->kind == "building", "the western house");
  const BuildingSpec s = now(ed);
  const size_t W = b26::wallNear(s, 240, 155), E = b26::wallNear(s, 250, 155);
  CHECK(!rowOfHouses(ed, E, 2), "no row into the neighbour");
  CHECK(rowOfHouses(ed, W, 3), "three more to the west");
  {
    size_t fresh = 0;
    std::vector<double> xs;
    for (const Remade& m : remadeBuildings(*p.set, t))
      if (m.fresh()) {
        fresh++;
        double x = 0;
        for (size_t i = 0; i + 1 < m.spec.p.size(); i += 2) x += m.spec.p[i] / (static_cast<double>(m.spec.p.size()) / 2);
        xs.push_back(x);
      }
    std::sort(xs.begin(), xs.end());
    CHECK(fresh == 3 && std::abs(xs[0] - 215) < 0.05 && std::abs(xs[1] - 225) < 0.05 && std::abs(xs[2] - 235) < 0.05, "three new houses, wall to wall (%zu)", fresh);
    CHECK(b26::own(t).size() == 20, "the house of the map itself is not changed");
    const std::vector<Tri> made = b26::made(t, "bldg");
    // (the walls between them – at 220, 230 – and the one against the house of the map, at 240: blank)
    for (const double x : {220.0, 230.0, 240.0}) {
      const std::vector<Tri> wall = b26::onPlane(made, false, x);
      const size_t blank = count(wall, [](const Tri& w) { return w.style >= 16; });
      CHECK(!wall.empty() && blank == wall.size(), "the walls at %.0f m are party walls (%zu of %zu blank)", x, blank, wall.size());
    }
    const std::vector<Tri> end = b26::onPlane(made, false, 210);
    CHECK(!end.empty() && count(end, [](const Tri& w) { return w.style >= 16; }) == 0, "the row's end has its windows");
  }
  CHECK(ed.undo() && remadeBuildings(*p.set, t).empty() && b26::made(t, "bldg").empty(), "undone as one step");
  tmap::built = false;
}

void screens() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const El ui = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 390, 844});
  dom::native::setRect(ui, {0, 0, 390, 844});
  const auto camera = perspectiveCamera(60, 390.0 / 844.0, 0.1, 3000);
  camera->position.set(245, 250, 150.5);
  camera->lookAt(245, 50, 150);
  camera->updateMatrixWorld();
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [&p](double x, double z) { return p.tiles->heightAt(x, z); };
  Shell shell(host);
  shell.open(245, 50, 150);
  shell.viewBtn.click();
  shell.frame(*camera);
  ThingsUi& things = *shell.things;
  const auto press = [&](const char* attr, const std::string& value) {
    for (const El& b : shell.inspector.querySelectorAll(".ed-btn"))
      if (b.dataset(attr) == value) {
        b.click();
        return true;
      }
    return false;
  };
  const El layer = shell.touch;
  const auto tapAt = [&](double x, double z) {
    double cx = 0, cy = 0;
    things.project(x, 50, z, cx, cy);
    for (const char* type : {"pointerdown", "pointerup"}) {
      dom::Event e;
      e.type = type;
      e.clientX = cx;
      e.clientY = cy;
      e.pointerId = 3;
      e.pointerType = "touch";
      dom::native::dispatch(layer, e);
    }
  };
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected && ed.selected->kind == "building", "the western house");
  shell.refresh();
  const size_t N = b26::wallNear(now(ed), 245, 150);
  // the inspector opens with what can be added
  {
    const std::string words = shell.inspector.textContent();
    const size_t add = words.find("Add to this house"), turn = words.find("Turn");
    CHECK(add != std::string::npos && (turn == std::string::npos || add < turn), "the inspector opens with \"Add to this house\"");
    size_t offered = 0;
    for (const El& b : shell.inspector.querySelectorAll(".ed-btn"))
      if (!b.dataset("add").empty()) offered++;
    CHECK(offered == 6, "door, window, balcony, steps, garage door, shop front (%zu)", offered);
  }
  // (2.6 fix: the sheet showed every house as "Turn 15°, Length 0.5 m, Width 0.5 m" – the steps, not the house)
  const auto shown = [&](const char* act) {
    for (const El& row : shell.inspector.querySelectorAll(".ed-line"))
      if (row.dataset("act") == act)
        if (const El out = row.querySelector("output")) return out.textContent();
    return std::string();
  };
  CHECK(shown("length") == "10 m" && shown("width") == "10 m" && (shown("turn") == "0°" || shown("turn") == "90°"), "the house's own measures: %s, %s, %s", shown("turn").c_str(), shown("length").c_str(), shown("width").c_str());
  {
    // (2.6 fix – the look check: right to left the wall view's length read "m 15.7") the measure kept left to right on its own
    const El which = shell.inspector.querySelector(".ed-wall-which");
    CHECK(which && which.textContent().find("\xE2\x81\xA6" "10 m" "\xE2\x81\xA9") != std::string::npos, "the wall's length as one left-to-right piece (%s)", which ? which.textContent().c_str() : "-");
  }
  CHECK(press("add", "door") && things.tool == "b26:door" && shell.hint.textContent() == "Tap the wall of the house where it goes", "Door: the tool is armed (%s)", shell.hint.textContent().c_str());
  tapAt(245, 149.6);
  CHECK(now(ed).keep && now(ed).fw.count(N) && now(ed).fw.at(N).doors.size() == 1 && things.tool.empty() && things.wall == static_cast<long>(N), "a tap on the wall: the door is there, the house kept");
  CHECK(now(ed).fw.count(N) && std::abs(now(ed).fw.at(N).doors[0][0] - 5) < 0.6, "where it was tapped (%.2f m along the wall)", now(ed).fw.count(N) ? now(ed).fw.at(N).doors[0][0] : -1.0);
  shell.refresh();
  CHECK(shown("length") == "10 m" && shown("width") == "10 m", "a kept house: its measures too (%s, %s)", shown("length").c_str(), shown("width").c_str());
  CHECK(press("add", "window"), "Window");
  tapAt(242, 149.6);
  CHECK(now(ed).fw.at(N).one.size() == 1, "a window of its own beside the door");
  CHECK(press("add", "steps"), "Steps");
  tapAt(245.3, 149.6);
  CHECK(now(ed).fw.at(N).doors[0][3] == 1, "a step up to the door");
  // what the wall is made of: the ground storey of facing brick
  CHECK(press("part", "ground") && press("style", "6"), "Ground floor, Brick");
  CHECK(now(ed).fw.at(N).band[BAND_GROUND].st == 6 && now(ed).fw.at(N).band[BAND_UPPER].empty() && now(ed).keep, "the wall's ground storey is brick");
  CHECK(press("act", "paintAll") && now(ed).fw.size() >= 3, "all walls like this one (%zu walls)", now(ed).fw.size());
  CHECK(shell.inspector.textContent().find("What the wall is made of") != std::string::npos && shell.inspector.textContent().find("Houses in a row") != std::string::npos, "the materials and the row of houses are in the inspector");
  shell.close();
  ui.remove();
  canvas.remove();
  tmap::built = false;
}

}  // namespace

int main() {
  kept();
  blank();
  rules();
  row();
  screens();
  if (tmap::failures) {
    std::printf("editor_house_details_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("editor_house_details_test: ok");
  return 0;
}
