// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4.0 (lane B, slices B1 and B2 – editor/tools/building_roof.h, editor/tools/facade.h): on the small made-up map of
 * editor_things.h, whose western tile has two houses wall to wall (240…250 and 250…260 east, 150…160 south, 6 m to a
 * flat roof, on ground at 50 m):
 *
 *  - every roof form on the western house – flat, gable, hipped, half-hipped, pent, mansard, pyramid: the roof's top
 *    where its height says, its planes covering the house's ground once (no gap, no plane over another: the area of
 *    what faces up is the footprint's), the walls up to the roof's line (a pent roof's high wall); eaves out over the
 *    walls: the roof grown by them on every side, and boards under them; a pent roof turned four ways; a pyramid on an
 *    outline of five corners, a pent roof not; all undone;
 *  - the wall view: its wall's length, height, storeys and gable; a window, a door, a balcony and a shop front tapped
 *    onto a wall, each where it was tapped, kept on the wall and on nothing else; one taken away again; a window of
 *    the row not; the wall's columns, storeys and windows' size; the steps; the wall back to the building's rule; the
 *    wall against the neighbour blank and not changed; on every wall of every size nothing overlaps or leaves it;
 *  - the patch in a game: the same roof and facade, the record kept through the patch's text.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>

#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/building_roof.h"
#include "editor/tools/facade.h"
#include "editor_things.h"
#include "world/tilefmt.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;

namespace {

std::shared_ptr<Mesh> overlayOf(LoadedTile& tile, const char* layer = "bldg") {
  for (const auto& o : tile.overlays)
    if (o.first == layer) return o.second;
  return nullptr;
}

/** the corners of the made buildings in world metres, with their style and facade numbers */
struct Corner {
  double x, y, z;
  int style;
  double u, v, L, H;
};
std::vector<Corner> corners(LoadedTile& tile) {
  std::vector<Corner> out;
  const std::shared_ptr<Mesh> m = overlayOf(tile);
  if (!m) return out;
  const BufferAttribute& p = *m->geometry->position();
  const BufferAttribute& st = *m->geometry->getAttribute("astyle");
  const BufferAttribute& uvd = *m->geometry->getAttribute("auvd");
  const TileHeader& h = tile.header;
  for (size_t i = 0; i < p.length() / 3; i++)
    out.push_back({h.cx + p.at(i * 3) * POS_XZ_SCALE, h.yBase + p.at(i * 3 + 1) * POS_Y_SCALE, h.cz + p.at(i * 3 + 2) * POS_XZ_SCALE, static_cast<int>(st.at(i * 4)), uvd.at(i * 4) * UV_SCALE,
                   uvd.at(i * 4 + 1) * UV_SCALE, uvd.at(i * 4 + 2) * UV_SCALE, uvd.at(i * 4 + 3) * UV_SCALE});
  return out;
}

/** the area seen from above of the roof's triangles that face up (`up`) or down, and the highest corner */
double roofArea(LoadedTile& tile, bool up, double* top = nullptr) {
  const std::shared_ptr<Mesh> m = overlayOf(tile);
  if (!m) return 0;
  const std::vector<Corner> c = corners(tile);
  const BufferAttribute& ix = *m->geometry->index;
  double a = 0;
  if (top) *top = -1e300;
  for (size_t t = 0; t + 2 < ix.length(); t += 3) {
    const Corner& p = c[static_cast<size_t>(ix.at(t))];
    const Corner& q = c[static_cast<size_t>(ix.at(t + 1))];
    const Corner& r = c[static_cast<size_t>(ix.at(t + 2))];
    if (p.style < 8 || p.style >= 16) continue;
    // (the normal's y: (q − p) × (r − p) – the winding three.js draws the front by)
    const double ny = (q.z - p.z) * (r.x - p.x) - (q.x - p.x) * (r.z - p.z);
    if ((ny > 1e-9) != up) continue;
    a += std::abs(ny) / 2;
    if (top) *top = std::max({*top, p.y, q.y, r.y});
  }
  return a;
}

/** the highest corner of a wall (style below 8, or a blank one: + 16) */
double wallTop(LoadedTile& tile) {
  double y = -1e300;
  for (const Corner& c : corners(tile))
    if (c.style < 8 || (c.style >= 16 && c.style < 24)) y = std::max(y, c.y);
  return y;
}

/** the rectangles of a wall's details: none overlaps another, none leaves the wall */
bool tidy(const gen::ObservedWall& w, double L, double H, std::string& why) {
  std::vector<std::array<double, 4>> r = w.windows;
  r.insert(r.end(), w.doors.begin(), w.doors.end());
  r.insert(r.end(), w.shopfront.begin(), w.shopfront.end());
  for (const auto& q : r)
    if (q[0] < -1e-9 || q[2] > L + 1e-9 || q[1] < -1e-9 || q[3] > H + 1e-9 || q[2] - q[0] < 0.1 || q[3] - q[1] < 0.1) {
      why = "a rectangle leaves the wall";
      return false;
    }
  for (size_t i = 0; i < r.size(); i++)
    for (size_t j = i + 1; j < r.size(); j++)
      if (r[i][0] < r[j][2] - 1e-9 && r[j][0] < r[i][2] - 1e-9 && r[i][1] < r[j][3] - 1e-9 && r[j][1] < r[i][3] - 1e-9) {
        why = "two rectangles overlap";
        return false;
      }
  for (size_t i = 0; i < w.balconies.size(); i++) {
    const auto& b = w.balconies[i];
    if (b[0] < -1e-9 || b[1] > L + 1e-9 || b[2] + 1.0 > H + 1e-9) {
      why = "a balcony leaves the wall";
      return false;
    }
    for (size_t j = i + 1; j < w.balconies.size(); j++)
      if (std::abs(w.balconies[j][2] - b[2]) < 1e-9 && w.balconies[j][0] < b[1] - 1e-9 && b[0] < w.balconies[j][1] - 1e-9) {
        why = "two balconies overlap";
        return false;
      }
  }
  return true;
}

BuildingSpec now(const Editor& ed) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  return s ? *s : BuildingSpec{};
}

size_t fdetIndex(LoadedTile& t) {
  const std::shared_ptr<Mesh> m = overlayOf(t, "fdet");
  return m && m->geometry && m->geometry->index ? m->geometry->index->count() : 0;
}

void roofs() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  LoadedTile& t = p.west();
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "building", "the western house");
  CHECK(roofForms().size() == 7 && knownRoof("mansard") && !knownRoof("dome"), "seven forms");
  // (flat last: the house is flat as the map has it, a flat roof first would change nothing)
  for (const std::string form : {"gable", "hip", "halfhip", "pent", "mansard", "pyramid", "flat"}) {
    CHECK(setRoofForm(ed, form) || now(ed).roof == form, "%s: set", form.c_str());
    CHECK(now(ed).roof == form, "%s: the house has it (%s)", form.c_str(), now(ed).roof.c_str());
    double top = 0;
    const double area = roofArea(t, true, &top);
    const double want = form == "flat" ? 56 : 59.5;
    CHECK(std::abs(area - 100) < 0.6, "%s: the roof covers the house's ground once (%.2f m² facing up)", form.c_str(), area);
    CHECK(std::abs(top - want) < 0.05, "%s: its top %.2f m (%.2f)", form.c_str(), want, top);
    CHECK(roofArea(t, false) < 0.01, "%s: nothing under it without eaves", form.c_str());
    // (the walls reach the roof's line: a pent roof's high wall, a gable; a hipped, mansard and pyramid roof stand on the eaves)
    const double wt = wallTop(t);
    const bool high = form == "pent" || form == "gable" || form == "halfhip";
    CHECK(high ? wt > 57 : std::abs(wt - 56) < 0.05, "%s: the walls up to %.2f", form.c_str(), wt);
  }
  // a pent roof: its high side four ways round
  CHECK(setRoofForm(ed, "pent"), "a pent roof again");
  {
    std::vector<int> ways;
    for (int i = 0; i < 4; i++) {
      CHECK(turnRidge(ed), "turned");
      ways.push_back(now(ed).dir);
    }
    std::sort(ways.begin(), ways.end());
    CHECK(ways == (std::vector<int>{0, 1, 2, 3}), "four ways");
  }
  // eaves out over the walls: half a metre on every side, boards under them
  CHECK(setOverhang(ed, 0.5) && std::abs(now(ed).ov - 0.5) < 1e-9, "eaves 0.5 m");
  for (const std::string form : {"pent", "gable", "hip", "mansard", "pyramid", "flat"}) {
    setRoofForm(ed, form);
    const double up = roofArea(t, true), down = roofArea(t, false);
    CHECK(std::abs(up - 121) < 1.2 && down > 100, "%s with eaves: %.2f m² of roof (121), %.2f under", form.c_str(), up, down);
  }
  CHECK(!setOverhang(ed, 0.5) && setOverhang(ed, 0) && now(ed).ov == 0, "no eaves again");
  // five corners: a pyramid, no pent roof
  {
    Json m = Json::makeObject();
    Json arr = Json::makeArray();
    for (const double v : {240.0, 150.0, 250.0, 150.0, 250.0, 160.0, 245.0, 163.0, 240.0, 160.0}) arr.push(Json(v));
    m.set("p", std::move(arr));
    CHECK(changeBuilding(ed, m, "ed.step.corner"), "five corners");
    CHECK(!setRoofForm(ed, "pent") && !setRoofForm(ed, "mansard") && setRoofForm(ed, "pyramid") && now(ed).roof == "pyramid", "a pyramid, no pent roof");
    double top = 0;
    CHECK(roofArea(t, true, &top) > 100 && top > 57, "the pyramid stands (%.2f)", top);
    CHECK(!roofFits({0, 0, 10, 0, 5, 3, 10, 10, 0, 10}, "pyramid") && convexRing({0, 0, 10, 0, 10, 10, 0, 10}), "not on an outline with a corner inwards");
  }
  // the record keeps the form and the eaves
  {
    BuildingSpec s = now(ed);
    s.ov = 0.75;
    BuildingSpec r;
    specMembers(r, specRecord(s));
    CHECK(r.roof == "pyramid" && std::abs(r.ov - 0.75) < 1e-9, "the record says it all");
    Json bad = Json::makeObject();
    bad.set("roof", Json("dome"));
    specMembers(r, bad);
    CHECK(r.roof == "pyramid", "an unknown form is passed over");
  }
  while (ed.session.cursor > 0) ed.undo();
  CHECK(!overlayOf(t), "all undone");
  tmap::built = false;
}

void walls() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  LoadedTile& t = p.west();
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "building", "the western house");
  const long north = wallAt(ed, 245, 149.5), party = wallAt(ed, 250.3, 155);
  CHECK(north >= 0 && party >= 0 && north != party, "its northern wall and the one against the neighbour");
  const size_t N = static_cast<size_t>(north);
  {
    const std::optional<WallView> v = wallView(ed, N);
    CHECK(v && v->walls == 4 && std::abs(v->length - 10) < 0.01 && std::abs(v->height - 6) < 0.01 && v->layout.storeys == 2 && !v->party, "the wall: 10 m, 6 m, two storeys");
    CHECK(v && v->top.size() == 2 && v->top[0][1] == 0 && v->top[1][1] == 0, "a flat roof: nothing above the eaves");
    const std::optional<WallView> pv = wallView(ed, static_cast<size_t>(party));
    CHECK(pv && pv->party && pv->layout.w.windows.empty(), "the wall against the neighbour is blank");
    CHECK(!tapWall(ed, static_cast<size_t>(party), "window", 5, 4), "and nothing is put on it");
  }
  // a window of its own on the upper storey, a door, a balcony, a shop front
  CHECK(tapWall(ed, N, "window", 2, 4.5), "a window tapped on");
  {
    const std::optional<WallView> v = wallView(ed, N);
    const auto& lay = v->layout;
    const auto it = std::find(lay.winFrom.begin(), lay.winFrom.end(), "one:0");
    CHECK(it != lay.winFrom.end(), "the window of its own is there");
    if (it != lay.winFrom.end()) {
      const auto& w = lay.w.windows[static_cast<size_t>(it - lay.winFrom.begin())];
      CHECK(std::abs((w[0] + w[2]) / 2 - 2) < 0.01 && std::abs((w[1] + w[3]) / 2 - 4.5) < 0.01, "where it was tapped (%.2f, %.2f)", (w[0] + w[2]) / 2, (w[1] + w[3]) / 2);
    }
    CHECK(now(ed).detailed() && fdetIndex(t) > 0, "drawn as geometry (%zu)", fdetIndex(t));
  }
  CHECK(tapWall(ed, N, "door", 5, 1), "a door");
  CHECK(tapWall(ed, N, "balcony", 7.5, 3.5), "a balcony on the first floor");
  CHECK(tapWall(ed, N, "shop", 5, 1), "a shop front beside the door");
  CHECK(!tapWall(ed, N, "door", 5, 1), "no second door on the first");
  {
    const std::optional<WallView> v = wallView(ed, N);
    const gen::ObservedWall& w = v->layout.w;
    CHECK(w.balconies.size() == 1 && std::abs(w.balconies[0][2] - 2.9) < 1e-9, "the balcony on the first floor");
    CHECK(w.shopfront.size() == 1 && (w.shopfront[0][2] <= w.doors[0][0] || w.shopfront[0][0] >= w.doors[0][2]), "the shop front beside the door");
    std::string why;
    CHECK(tidy(w, v->length, v->height, why), "nothing overlaps: %s", why.c_str());
    CHECK(v->facade.doors.size() == 1 && v->facade.balc.size() == 1 && v->facade.shops.size() == 1 && v->facade.one.size() == 1, "the wall says them");
  }
  CHECK(setWallSteps(ed, N, 3) && wallView(ed, N)->layout.steps[0] == 3, "three steps up to the door");
  CHECK(tapWall(ed, N, "erase", 2, 4.5) && wallView(ed, N)->facade.one.empty(), "the window taken away again");
  {
    // a window of the row: not alone
    const std::optional<WallView> v = wallView(ed, N);
    double u = -1, vv = -1;
    // (one of the ground storey: the balcony's place above is not in the way)
    for (size_t i = 0; i < v->layout.winFrom.size(); i++)
      if (v->layout.winFrom[i].empty() && v->layout.w.windows[i][3] < 2.9) {
        u = (v->layout.w.windows[i][0] + v->layout.w.windows[i][2]) / 2;
        vv = (v->layout.w.windows[i][1] + v->layout.w.windows[i][3]) / 2;
      }
    CHECK(u >= 0 && !tapWall(ed, N, "erase", u, vv), "a window of the row stays");
  }
  // the windows by rule: no columns, two, only the upper storey, smaller
  const auto grid = [&]() {
    size_t n = 0;
    for (const std::string& f : wallView(ed, N)->layout.winFrom) n += f.empty() ? 1 : 0;
    return n;
  };
  CHECK(setWallColumns(ed, N, 0) && grid() == 0, "a wall without windows by rule");
  CHECK(setWallColumns(ed, N, 2) && grid() >= 1 && grid() <= 4, "two columns (%zu windows)", grid());
  CHECK(setWallRows(ed, N, 1, -1) && grid() <= 2, "only the upper storey (%zu)", grid());
  CHECK(setWallWindows(ed, N, std::array<double, 4>{0.8, 1.0, 1.0, 1.2}) && std::abs(wallView(ed, N)->win[0] - 0.8) < 1e-9, "smaller windows");
  // another wall: a door put on, then the wall back to the building's rule
  {
    const long south = wallAt(ed, 245, 160.5);
    CHECK(south >= 0 && south != north && tapWall(ed, static_cast<size_t>(south), "door", 3, 1) && wallView(ed, static_cast<size_t>(south))->facade.doors.size() == 1, "a door on the southern wall");
    CHECK(south >= 0 && clearWall(ed, static_cast<size_t>(south)) && wallView(ed, static_cast<size_t>(south))->facade.empty() && !now(ed).fw.count(static_cast<size_t>(south)), "the wall as the rule makes it");
    CHECK(south >= 0 && !clearWall(ed, static_cast<size_t>(south)), "nothing more to clear");
  }
  // moved: what is on the wall goes with it
  const size_t detail = fdetIndex(t);
  CHECK(ed.moveTo(ed.selected->x, ed.selected->z - 20), "moved away from its neighbour");
  CHECK(fdetIndex(t) > 0 && wallView(ed, N) && wallView(ed, N)->facade.doors.size() == 1, "its facade with it (%zu, was %zu)", fdetIndex(t), detail);
  const size_t all = fdetIndex(t);
  // the patch: through its text, in a game
  CHECK(ed.finish("walls").has_value(), "Done");
  {
    auto set = std::make_shared<patch::PatchSet>();
    store.addTo(*set, "");
    // (the document written out and read back: the walls' records survive the text)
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
    CHECK(fdetIndex(gt) == all, "the game: the same facade (%zu of %zu)", fdetIndex(gt), all);
    CHECK(set->count(patch::OpState::Orphaned) == 0, "%s", set->reportText().c_str());
  }
  // every wall of every size, with every kind of thing on it: nothing overlaps, nothing leaves the wall
  {
    int bad = 0;
    std::string why;
    BuildingSpec s;
    s.p = {0, 0, 10, 0, 10, 10, 0, 10};
    for (double L = 0.5; L < 24; L += 1.3)
      for (double H = 2.2; H < 15; H += 1.7)
        for (const int cols : {-1, 0, 1, 3, 9})
          for (const double du : {-1.0, 0.3, 2.5, 6.0, 30.0}) {
            WallFacade f;
            f.cols = cols;
            f.one = {{du, 1.5, 1.2, 1.2}, {du + 1, 4.0, 0.8, 1.6}};
            f.doors = {{du, 1.0, 2.1, 2}, {du + 2, 1.2, 2.4, 0}};
            f.balc = {{du, 1, 2.5, 1.2}, {du + 1, 2, 3, 1}, {du, 1, 1.5, 1}};
            f.shops = {{du + 1, 4, 2.6}};
            s.fw[0] = f;
            s.door = std::array<double, 4>{0, du + 3, 1, 2.1};
            s.steps = static_cast<int>(L) % 7;
            const gen::ObservedWall w = wallDetails(s, 0, L, H);
            if (!tidy(w, L, H, why) && bad++ < 3) std::printf("  wall %.1f × %.1f, %d columns, at %.1f: %s\n", L, H, cols, du, why.c_str());
          }
    CHECK(bad == 0, "nothing cut or overlapping on any wall (%d walls wrong)", bad);
  }
  tmap::built = false;
}

}  // namespace

int main() {
  roofs();
  walls();
  if (tmap::failures) {
    std::printf("editor_roofs_walls_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("editor_roofs_walls_test: ok");
  return 0;
}
