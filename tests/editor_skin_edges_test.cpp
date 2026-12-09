// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0 (lane b, request 10 – "textures are drawn on top of the stock textures, I see them at the edges, for example
 * the roof"): on the small made-up map of editor_things.h the western house (240…250 east, 150…160 south) gets a gable
 * roof with eaves half a metre out, then an imported picture on the roof and on the walls.  What is drawn is looked at
 * – the tile's overlays "bldg" (the stock look) and "skin:<asset>" (the picture's):
 *
 *  - under no triangle of the picture lies a triangle of the stock look (before: the house was drawn whole in its
 *    stock look and the picture 2 cm over it, with polygonOffset – at every ridge, eave and corner the two parted and
 *    the stock showed);
 *  - the picture's triangles are the house's own: every corner of them is a corner of the house as it is made without
 *    a picture – the ridge, the eaves, the walls' corners (before: each pushed out along its own face's normal, so the
 *    faces did not meet any more);
 *  - nothing is drawn twice and nothing is lost: the triangles of the stock look and of the pictures together are the
 *    house's;
 *  - the boards under the eaves and the eaves' edge keep their plain colour (before: the roof's picture laid flat from
 *    above over an upright board – streaks); the gable is wall and has the walls' picture;
 *  - without the pictures the house is whole in its stock look again; undone as one step each.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "editor/pick.h"
#include "editor/tools/asset.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/building_roof.h"
#include "editor_things.h"
#include "patch/assets.h"
#include "platform/dom.h"
#include "ui/editor/assets.h"
#include "ui/editor/texts.h"
#include "world/tilefmt.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;

namespace {

Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  assert(f && "a fixture of tests/fixtures/assets");
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct V {
  double x, y, z;
};
struct Tri {
  V a, b, c;
  /** the corners as the mesh has them (whole numbers) */
  std::array<std::tuple<long, long, long>, 3> q;
  int style = -1;
  V normal() const {
    const double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
    V n{uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx};
    const double l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    if (l > 1e-12) n = {n.x / l, n.y / l, n.z / l};
    return n;
  }
  V middle() const { return {(a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, (a.z + b.z + c.z) / 3}; }
};

/** the triangles of one of the tile's meshes made anew, in world metres */
std::vector<Tri> trianglesOf(LoadedTile& tile, const std::string& layer) {
  std::vector<Tri> out;
  for (const auto& o : tile.overlays) {
    if (o.first != layer || !o.second || !o.second->geometry || !o.second->geometry->index) continue;
    const BufferAttribute& p = *o.second->geometry->position();
    const BufferAttribute& ix = *o.second->geometry->index;
    const AttrPtr st = o.second->geometry->getAttribute("astyle");
    const TileHeader& h = tile.header;
    const auto at = [&](size_t i) { return V{h.cx + p.at(i * 3) * POS_XZ_SCALE, h.yBase + p.at(i * 3 + 1) * POS_Y_SCALE, h.cz + p.at(i * 3 + 2) * POS_XZ_SCALE}; };
    const auto raw = [&](size_t i) { return std::tuple<long, long, long>{std::lround(p.at(i * 3)), std::lround(p.at(i * 3 + 1)), std::lround(p.at(i * 3 + 2))}; };
    for (size_t t = 0; t + 2 < ix.length(); t += 3) {
      const size_t i = static_cast<size_t>(ix.at(t)), j = static_cast<size_t>(ix.at(t + 1)), k = static_cast<size_t>(ix.at(t + 2));
      Tri tri{at(i), at(j), at(k), {raw(i), raw(j), raw(k)}, st ? static_cast<int>(st->at(i * 4)) : -1};
      out.push_back(tri);
    }
  }
  return out;
}

/** does a point of a triangle's plane lie in it (seen along the plane's normal)? */
bool holds(const Tri& t, const V& n, const V& p) {
  const auto side = [&](const V& a, const V& b) {
    const double ex = b.x - a.x, ey = b.y - a.y, ez = b.z - a.z, px = p.x - a.x, py = p.y - a.y, pz = p.z - a.z;
    return (ey * pz - ez * py) * n.x + (ez * px - ex * pz) * n.y + (ex * py - ey * px) * n.z;
  };
  const double s0 = side(t.a, t.b), s1 = side(t.b, t.c), s2 = side(t.c, t.a);
  return (s0 >= -1e-6 && s1 >= -1e-6 && s2 >= -1e-6) || (s0 <= 1e-6 && s1 <= 1e-6 && s2 <= 1e-6);
}

/** how many triangles of the picture have a triangle of the stock look under them (in their plane, to 5 cm, at their middle) */
size_t stockUnder(const std::vector<Tri>& skin, const std::vector<Tri>& stock) {
  size_t n = 0;
  for (const Tri& s : skin) {
    const V sn = s.normal(), m = s.middle();
    bool under = false;
    for (const Tri& b : stock) {
      const V bn = b.normal();
      if (std::abs(sn.x * bn.x + sn.y * bn.y + sn.z * bn.z) < 0.99) continue;
      const double off = (m.x - b.a.x) * bn.x + (m.y - b.a.y) * bn.y + (m.z - b.a.z) * bn.z;
      if (std::abs(off) > 0.05) continue;
      if (holds(b, bn, V{m.x - bn.x * off, m.y - bn.y * off, m.z - bn.z * off})) under = true;
    }
    n += under ? 1 : 0;
  }
  return n;
}

std::set<std::tuple<long, long, long>> cornersOf(const std::vector<Tri>& tris) {
  std::set<std::tuple<long, long, long>> out;
  for (const Tri& t : tris)
    for (const auto& q : t.q) out.insert(q);
  return out;
}

size_t strangers(const std::vector<Tri>& skin, const std::set<std::tuple<long, long, long>>& house) {
  size_t n = 0;
  for (const Tri& t : skin)
    for (const auto& q : t.q) n += house.count(q) ? 0 : 1;
  return n;
}

/** (a picture whose name says nothing of where it is from: the player's own work) */
void own(AssetsUi& ui) {
  if (!ui.pending || !ui.pending->meta.licence.spdx.empty()) return;
  ui.pending->meta.licence.spdx = "CC0-1.0";
  ui.pending->meta.licence.own = true;
}

void edges() {
  forgetDevice();
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  LoadedTile& t = p.west();
  // two pictures in the library (the same file twice: one for the roof, one for the walls)
  AssetsHost host;
  host.editor = &ed;
  host.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  host.openPanel = [](const std::string&) {};
  host.phone = [] { return true; };
  host.openLink = [](const std::string&) {};
  AssetsUi ui(host);
  plat::native::wait(ui.readFile("roof_tiles_14_diff_1k.png", read("tests/fixtures/assets/brick.png")));
  own(ui);
  const std::string roofPic = ui.keepPending();
  plat::native::wait(ui.readFile("brick_wall_02_diff_1k.png", read("tests/fixtures/assets/textures/crate_diff.png")));
  own(ui);
  const std::string wallPic = ui.keepPending();
  CHECK(!roofPic.empty() && !wallPic.empty() && roofPic != wallPic, "two pictures in the library");
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected && ed.selected->kind == "building", "the western house");
  CHECK(setRoofForm(ed, "gable") && setOverhang(ed, 0.5), "a gable roof, its eaves half a metre out");
  const std::vector<Tri> plain = trianglesOf(t, "bldg");
  const std::set<std::tuple<long, long, long>> house = cornersOf(plain);
  CHECK(plain.size() > 12 && trianglesOf(t, "skin:" + roofPic).empty(), "the house in its stock look: %zu triangles", plain.size());
  double ridge = -1e300;
  for (const Tri& tri : plain) ridge = std::max({ridge, tri.a.y, tri.b.y, tri.c.y});

  // --- the picture on the roof ---
  CHECK(setBuildingPicture(ed, true, roofPic), "a picture on the roof");
  {
    const std::vector<Tri> skin = trianglesOf(t, "skin:" + roofPic), stock = trianglesOf(t, "bldg");
    CHECK(skin.size() >= 4, "the roof's picture has triangles (%zu)", skin.size());
    const size_t under = stockUnder(skin, stock);
    CHECK(under == 0, "no stock triangle under the roof's picture (%zu of %zu have one)", under, skin.size());
    const size_t off = strangers(skin, house);
    CHECK(off == 0, "the picture's corners are the roof's own – ridge, eaves, corners meet (%zu corners are not)", off);
    CHECK(skin.size() + stock.size() == plain.size(), "nothing twice, nothing lost: %zu of the picture + %zu stock = %zu", skin.size(), stock.size(), plain.size());
    // (the ridge: where the two sides of the roof meet – both reach it)
    size_t atRidge = 0, upright = 0, down = 0;
    for (const Tri& s : skin) {
      const V n = s.normal();
      if (std::max({s.a.y, s.b.y, s.c.y}) > ridge - 0.011) atRidge++;
      if (std::abs(n.y) < 0.1) upright++;
      if (n.y < -0.1) down++;
    }
    CHECK(atRidge >= 2, "both sides of the roof reach the ridge at %.2f m (%zu triangles)", ridge, atRidge);
    CHECK(upright == 0 && down == 0, "the eaves' edge and the boards under them keep their plain colour (%zu upright, %zu facing down in the picture)", upright, down);
    // (they are still drawn, in the stock look)
    size_t boards = 0;
    for (const Tri& s : stock)
      if (s.style >= 8 && s.style < 16 && s.normal().y < 0.1) boards++;
    CHECK(boards >= 4, "the boards and the edge are drawn (%zu triangles)", boards);
  }
  // --- and on the walls ---
  CHECK(setBuildingPicture(ed, false, wallPic), "a picture on the walls");
  {
    const std::vector<Tri> roof = trianglesOf(t, "skin:" + roofPic), walls = trianglesOf(t, "skin:" + wallPic), stock = trianglesOf(t, "bldg");
    CHECK(walls.size() >= 8, "the walls' picture has triangles (%zu)", walls.size());
    std::vector<Tri> skin = roof;
    skin.insert(skin.end(), walls.begin(), walls.end());
    const size_t under = stockUnder(skin, stock);
    CHECK(under == 0, "no stock triangle under a picture (%zu of %zu have one)", under, skin.size());
    const size_t off = strangers(skin, house);
    CHECK(off == 0, "the pictures' corners are the house's own (%zu are not)", off);
    CHECK(skin.size() + stock.size() == plain.size(), "nothing twice, nothing lost: %zu + %zu = %zu", skin.size(), stock.size(), plain.size());
    // (the gable is wall: the walls' picture reaches the ridge)
    size_t gable = 0;
    for (const Tri& s : walls)
      if (std::abs(s.normal().y) < 0.1 && std::max({s.a.y, s.b.y, s.c.y}) > ridge - 0.011) gable++;
    CHECK(gable >= 2, "the gables have the walls' picture (%zu triangles up to the ridge)", gable);
    // (no wall of the house is left in the stock look)
    size_t wallsLeft = 0;
    for (const Tri& s : stock)
      if (s.style < 8 || s.style >= 16) wallsLeft++;
    CHECK(wallsLeft == 0, "no wall left in the stock look (%zu triangles)", wallsLeft);
  }
  // --- taken away: the house whole in its stock look again ---
  CHECK(setBuildingPicture(ed, false, "") && setBuildingPicture(ed, true, ""), "the pictures taken away");
  CHECK(trianglesOf(t, "bldg").size() == plain.size() && trianglesOf(t, "skin:" + roofPic).empty() && trianglesOf(t, "skin:" + wallPic).empty(), "whole in its stock look again");
  CHECK(ed.undo() && ed.undo() && !trianglesOf(t, "skin:" + roofPic).empty() && !trianglesOf(t, "skin:" + wallPic).empty(), "undone: the pictures again");
  // --- the game: the same from the patch ---
  {
    CHECK(ed.finish("pictures").has_value(), "Done");
    auto set = std::make_shared<patch::PatchSet>();
    store.addTo(*set, "");
    Place g(set);
    LoadedTile& gt = g.west();
    maskBaked(*g.tiles, *set, gt);
    std::vector<Tri> skin = trianglesOf(gt, "skin:" + roofPic);
    const std::vector<Tri> walls = trianglesOf(gt, "skin:" + wallPic), stock = trianglesOf(gt, "bldg");
    skin.insert(skin.end(), walls.begin(), walls.end());
    CHECK(!skin.empty() && stockUnder(skin, stock) == 0 && skin.size() + stock.size() == plain.size(), "the game draws it so too (%zu + %zu of %zu)", skin.size(), stock.size(), plain.size());
  }
  tmap::built = false;
}

}  // namespace

int main() {
  edges();
  if (tmap::failures) {
    std::printf("editor_skin_edges_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("editor_skin_edges_test: ok");
  return 0;
}
