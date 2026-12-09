// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0 (lane b, the user's request 11 – "sometimes houses have different wall materials"): on the small made-up map
 * of editor_things.h the western house (240…250 east, 150…160 south, 6 m to the eaves, ground at 50 m):
 *
 *  - kept as the map has it, its northern wall's ground storey of facing brick and the storeys above of render in
 *    another colour: the wall's two triangles are cut at 2.9 m – below it every triangle brick, above it render, none
 *    across the line; the other walls and the roof untouched;
 *  - a line up the wall at 4 m: beyond it another material, cut there; a plinth of its own height;
 *  - an imported picture on the storeys above only: those triangles leave the stock mesh and are drawn once, with the
 *    picture; the picture goes with the patch;
 *  - "All walls like this one": the other walls get the same bands; a part back as the rest; the wall back whole;
 *  - a house made anew with a gable roof: brick below, render above, and the gable of its own – the gable's
 *    triangle above the eaves in the gable's material;
 *  - the patch through its text, in a game: the same triangles.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

#include "editor/pick.h"
#include "editor/tools/asset.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/building_roof.h"
#include "editor/tools/facade.h"
#include "editor_b26.h"
#include "editor_things.h"
#include "patch/assets.h"
#include "platform/dom.h"
#include "ui/editor/assets.h"
#include "ui/editor/texts.h"
#include "world/tilefmt.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using b26::Tri;

namespace {

Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  assert(f && "a fixture of tests/fixtures/assets");
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

BuildingSpec now(const Editor& ed) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  return s ? *s : BuildingSpec{};
}

/** what the triangles of a wall are, below and above a height: how many of each style, and how many lie across the height */
struct Split {
  std::map<int, size_t> below, above;
  size_t across = 0;
};
Split splitAt(const std::vector<Tri>& wall, double y) {
  Split s;
  for (const Tri& t : wall) {
    if (t.top() <= y + 0.011) s.below[t.style % 16]++;
    else if (t.foot() >= y - 0.011) s.above[t.style % 16]++;
    else s.across++;
  }
  return s;
}

bool near(const std::array<int, 3>& c, int r, int g, int b, int by = 12) { return std::abs(c[0] - r) <= by && std::abs(c[1] - g) <= by && std::abs(c[2] - b) <= by; }

void materials() {
  forgetDevice();
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  LoadedTile& t = p.west();
  // a picture in the library
  AssetsHost host;
  host.editor = &ed;
  host.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  host.openPanel = [](const std::string&) {};
  host.phone = [] { return true; };
  host.openLink = [](const std::string&) {};
  AssetsUi ui(host);
  plat::native::wait(ui.readFile("brick_wall_02_diff_1k.png", read("tests/fixtures/assets/brick.png")));
  if (ui.pending && ui.pending->meta.licence.spdx.empty()) {
    ui.pending->meta.licence.spdx = "CC0-1.0";
    ui.pending->meta.licence.own = true;
  }
  const std::string pic = ui.keepPending();
  CHECK(!pic.empty(), "a picture in the library");
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected && ed.selected->kind == "building", "the western house");
  const size_t N = b26::wallNear(now(ed), 245, 150), S = b26::wallNear(now(ed), 245, 160);

  // --- brick below, render above ---
  WallMaterial brick;
  brick.st = BS_WALL_BRICK;
  brick.wc = "#b4583e";
  WallMaterial render;
  render.st = BS_WALL_HOUSE;
  render.wc = "#f0e8c8";
  CHECK(paintWall(ed, N, "ground", brick) && paintWall(ed, N, "upper", render), "the northern wall: brick below, render above");
  CHECK(!paintWall(ed, N, "ground", brick) && !paintWall(ed, N, "beyond", brick) && !paintWall(ed, N, "attic", brick), "the same again, a part that is not there: nothing");
  {
    const BuildingSpec s = now(ed);
    CHECK(s.keep && s.fw.count(N) && s.fw.at(N).band[BAND_GROUND] == brick && s.fw.at(N).painted() && !s.detailed(), "the house kept; its wall says the bands; no geometry of windows for it");
    const std::vector<Tri> made = b26::made(t, "bldg"), north = b26::onPlane(made, true, 150);
    const Split sp = splitAt(north, 52.9);
    CHECK(sp.across == 0 && sp.below.size() == 1 && sp.below.count(BS_WALL_BRICK) && sp.above.size() == 1 && sp.above.count(BS_WALL_HOUSE), "cut at 2.9 m: brick below (%zu), render above (%zu), none across (%zu)",
          sp.below.count(BS_WALL_BRICK) ? sp.below.at(BS_WALL_BRICK) : 0, sp.above.count(BS_WALL_HOUSE) ? sp.above.at(BS_WALL_HOUSE) : 0, sp.across);
    bool colours = !north.empty();
    for (const Tri& w : north) colours = colours && (w.top() <= 52.911 ? near(w.colour, 180, 88, 62, 16) : near(w.colour, 240, 232, 200, 16));
    CHECK(colours, "each piece in its colour");
    // (the pieces cover the wall once: 10 m × 6 m)
    double area = 0;
    for (const Tri& w : north) {
      const double ux = w.b.x - w.a.x, uy = w.b.y - w.a.y, vx = w.c.x - w.a.x, vy = w.c.y - w.a.y;
      area += std::abs(ux * vy - uy * vx) / 2;
    }
    CHECK(std::abs(area - 60) < 0.1, "the pieces are the wall: %.2f m² of 60", area);
    // (the facade numbers go with the pieces: the wall's length and height stay its own)
    bool numbers = true;
    for (const Tri& w : north) numbers = numbers && std::abs(w.uvd[2] - 10) < 0.05 && std::abs(w.uvd[3] - 6) < 0.05;
    CHECK(numbers, "every piece knows the wall's 10 m × 6 m");
    const std::vector<Tri> south = b26::onPlane(made, true, 160);
    CHECK(south.size() == 2 && south[0].style == 0 && near(south[0].colour, 230, 220, 200, 2), "the southern wall as the map has it");
    size_t roof = 0;
    for (const Tri& w : made) roof += w.roof() && w.style == 9 && std::abs(w.top() - 56) < 0.011 ? 1 : 0;
    CHECK(roof == 2 && b26::own(t).size() == 10, "the roof the map's own; the neighbour untouched");
    const std::optional<WallView> view = wallView(ed, N);
    CHECK(view && view->look[BAND_GROUND].st == BS_WALL_BRICK && view->look[BAND_UPPER].wc == "#f0e8c8" && view->look[BAND_GABLE].st == 0, "the wall view knows what each band is");
  }
  // --- a line up the wall, a plinth ---
  CHECK(splitWall(ed, N, 4) && std::abs(now(ed).fw.at(N).split - 4) < 1e-9 && !now(ed).fw.at(N).beyond.empty(), "a line 4 m along the wall");
  {
    WallMaterial plain;
    plain.st = BS_WALL_PLAIN;
    plain.wc = "#909090";
    CHECK(paintWall(ed, N, "plinth", plain) && setPlinth(ed, N, 0.8), "a plinth 0.8 m high");
    const std::vector<Tri> north = b26::onPlane(b26::made(t, "bldg"), true, 150);
    // (which way the wall runs: its first corner is at 240 or at 250)
    const BuildingSpec s = now(ed);
    const double x0 = s.p[N * 2], dir = s.p[((N + 1) % 4) * 2] > x0 ? 1 : -1, line = x0 + dir * 4;
    size_t across = 0, plinth = 0, low = 0;
    for (const Tri& w : north) {
      const double lo = std::min({w.a.x, w.b.x, w.c.x}), hi = std::max({w.a.x, w.b.x, w.c.x});
      if (lo < line - 0.021 && hi > line + 0.021) across++;
      if (w.top() <= 50.811) {
        low++;
        plinth += w.style % 16 == BS_WALL_PLAIN ? 1 : 0;
      }
    }
    CHECK(across == 0 && low >= 2 && plinth == low, "cut at the line and at the plinth's top (%zu across, %zu of %zu plinth)", across, plinth, low);
    CHECK(!splitWall(ed, N, 4) && splitWall(ed, N, 20) && std::abs(now(ed).fw.at(N).split - 9.5) < 1e-9 && splitWall(ed, N, -1) && now(ed).fw.at(N).split < 0, "the line kept on the wall; taken away");
    CHECK(clearWallPaint(ed, N, "plinth") && now(ed).fw.at(N).band[BAND_PLINTH].empty(), "the plinth as the rest again");
  }
  // --- a picture on the storeys above only ---
  {
    WallMaterial pictured;
    pictured.wt = pic;
    CHECK(paintWall(ed, N, "upper", pictured), "a picture on the upper storeys of the northern wall");
    const std::vector<Tri> skin = b26::made(t, "skin:" + pic), north = b26::onPlane(b26::made(t, "bldg"), true, 150);
    bool above = !skin.empty();
    for (const Tri& w : skin) above = above && w.foot() >= 52.889 && w.top() <= 56.011 && std::abs(w.middle().z - 150) < 0.03;
    CHECK(above, "the picture's triangles: the wall from 2.9 m to the eaves (%zu)", skin.size());
    size_t left = 0;
    for (const Tri& w : north) left += w.top() > 52.911 ? 1 : 0;
    CHECK(left == 0 && !north.empty(), "… and no stock triangle is left there (%zu)", left);
    const std::vector<std::string> named = patch::assetsNamed(*ed.session.doc(true));
    CHECK(std::find(named.begin(), named.end(), pic) != named.end(), "the patch names the picture of the band");
    WallMaterial none;
    none.wt = "-";
    CHECK(paintWall(ed, N, "upper", none) && b26::made(t, "skin:" + pic).empty(), "no picture there again");
  }
  // --- all walls like this one ---
  CHECK(paintAllWalls(ed, N) && !paintAllWalls(ed, N), "all walls like this one");
  {
    const BuildingSpec s = now(ed);
    CHECK(s.fw.size() == 4 && s.fw.at(S).band[BAND_GROUND] == brick, "every wall says the bands");
    const Split sp = splitAt(b26::onPlane(b26::made(t, "bldg"), true, 160), 52.9);
    CHECK(sp.across == 0 && sp.below.count(BS_WALL_BRICK) && sp.above.count(BS_WALL_HOUSE), "the southern wall: brick below, render above");
    CHECK(clearWallPaint(ed, S, "") && !now(ed).fw.count(S) && b26::onPlane(b26::made(t, "bldg"), true, 160).size() == 2, "the southern wall whole again");
  }
  // --- a house made anew with a gable: brick below, render above, another gable ---
  CHECK(setRoofForm(ed, "gable") && !now(ed).keep, "a gable roof (the house is made anew)");
  {
    const BuildingSpec s = now(ed);
    long g = -1;
    for (size_t w = 0; w < 4; w++) {
      double top = 0;
      for (const auto& q : roofLine(s.p, s.roof, s.r, s.dir, w)) top = std::max(top, q[1]);
      if (top > 0.5 && g < 0 && w != N) g = static_cast<long>(w);
    }
    CHECK(g >= 0, "a wall with a gable");
    const size_t G = static_cast<size_t>(std::max(0L, g));
    WallMaterial timber;
    timber.st = BS_WALL_PLAIN;
    timber.wc = "#806040";
    WallMaterial clinker = brick, lime = render;
    clinker.wc = "#a0523a";
    lime.wc = "#e0e0d0";
    CHECK(paintWall(ed, G, "ground", clinker) && paintWall(ed, G, "upper", lime) && paintWall(ed, G, "gable", timber), "its wall: brick, render, and the gable of its own");
    // (the gable wall's plane: one of the outline's sides)
    const size_t j = (G + 1) % 4;
    const bool alongX = std::abs(s.p[G * 2 + 1] - s.p[j * 2 + 1]) < 0.01;
    const std::vector<Tri> wall = b26::onPlane(b26::made(t, "bldg"), alongX, alongX ? s.p[G * 2 + 1] : s.p[G * 2]);
    const Split low = splitAt(wall, 52.9), eaves = splitAt(wall, 56);
    CHECK(low.across == 0 && eaves.across == 0, "cut at the storey and at the eaves");
    CHECK(low.below.size() == 1 && low.below.count(BS_WALL_BRICK), "brick below");
    CHECK(eaves.above.size() == 1 && eaves.above.count(BS_WALL_PLAIN), "the gable of its own (%zu triangles)", eaves.above.count(BS_WALL_PLAIN) ? eaves.above.at(BS_WALL_PLAIN) : 0);
    size_t mid = 0;
    for (const Tri& w : wall) mid += w.foot() >= 52.889 && w.top() <= 56.011 && w.style % 16 == BS_WALL_HOUSE ? 1 : 0;
    CHECK(mid >= 1, "render between");
    bool gableColour = false;
    for (const Tri& w : wall) gableColour = gableColour || (w.foot() >= 55.989 && near(w.colour, 128, 96, 64, 14));
    CHECK(gableColour, "the gable in its colour");
  }
  // --- the patch through its text, in a game ---
  const size_t bldg = b26::made(t, "bldg").size();
  CHECK(ed.finish("materials").has_value(), "Done");
  {
    auto set = std::make_shared<patch::PatchSet>();
    store.addTo(*set, "");
    for (auto& entry : set->patches) {
      const std::string text = patch::patchText(*entry.doc);
      CHECK(text.find("\"bands\"") != std::string::npos, "the patch's text says the bands");
      auto back = std::make_shared<patch::PatchDoc>();
      std::string why;
      CHECK(patch::parsePatch(text, *back, &why), "read back: %s", why.c_str());
      entry.doc = back;
    }
    Place g(set);
    LoadedTile& gt = g.west();
    maskBaked(*g.tiles, *set, gt);
    CHECK(b26::made(gt, "bldg").size() == bldg, "the game: the same pieces (%zu of %zu)", b26::made(gt, "bldg").size(), bldg);
    CHECK(set->count(patch::OpState::Orphaned) == 0, "%s", set->reportText().c_str());
  }
  tmap::built = false;
}

}  // namespace

int main() {
  materials();
  if (tmap::failures) {
    std::printf("editor_wall_materials_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("editor_wall_materials_test: ok");
  return 0;
}
