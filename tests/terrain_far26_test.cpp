// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The ground changed in the editor, where no tile shows it (2.6.0, lane n; docs/EDITOR.md 5.11 – the audit's row
 * "ed-ter-shape … far view and baked buildings do not follow until a bake"):
 *
 *  - the far view follows without a bake: the far points inside a tile whose heights a patch changes are lifted by the
 *    change at their place (game/farfollow.h farLiftOf), the far ground's heights and its chunks follow
 *    (render/far.h FarTerrain::setLift), and go back when the patch is gone;
 *  - houses keep their ground: no change under a building and a metre round it, all of it from 7 m away
 *    (editor/tools/terrain.h RoadKeep::keepRing / keepHouses) – so no house is buried or left in the air.
 *
 * (No "LINK" line: the patches' applier needs every layer.)
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "editor/tools/terrain.h"
#include "game/farfollow.h"
#include "patch/apply.h"
#include "patch/format.h"
#include "patch/terrain.h"
#include "render/far.h"
#include "spatial/far.h"
#include "world/loader.h"

using namespace fs;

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

const int N = 65;

std::shared_ptr<patch::PatchDoc> docOf(const std::string& id, std::vector<patch::Op> ops) {
  auto d = std::make_shared<patch::PatchDoc>();
  d->id = id;
  d->base.push_back(patch::Base{"", "2026-11-12T10:00:00.000Z", ""});
  d->ops = std::move(ops);
  patch::describe(*d);
  return d;
}

/** a plain at 100 m: 6 km × 6 km, a point every 100 m, heights in steps of 10 cm */
FarGround plain() {
  FarGround f;
  f.minX = 0;
  f.minZ = 0;
  f.cell = 100;
  f.w = 60;
  f.h = 60;
  f.base = 0;
  f.step = 0.1;
  f.heights.assign(3600, 1000);
  f.cover.assign(3600, 1);
  return f;
}

patch::HeightPatch raised(const std::string& tile, int i, int j, int w, int h, int cm) {
  patch::HeightPatch p;
  p.tile = tile;
  p.i = i;
  p.j = j;
  p.w = w;
  p.h = h;
  p.cm.assign(static_cast<size_t>(w) * static_cast<size_t>(h), static_cast<int16_t>(cm));
  return p;
}

void farView() {
  const FarGround f = plain();
  TileGrid grid;
  grid.x0 = 0;
  grid.z0 = 0;
  grid.size = 500;
  patch::PatchSet set;
  CHECK(farLiftOf(f, grid, N, set).empty(), "no patch: nothing is lifted");
  // the whole of tile 2_3 (x 1000 … 1500, z 1500 … 2000) raised by 20 m, a single point of tile 5_5 by 10 m
  set.add(docOf("p-far00000000000001", {patch::heightOp(raised("2_3", 0, 0, N, N, 2000)), patch::heightOp(raised("5_5", 32, 32, 1, 1, 1000))}), true);
  const std::unordered_map<size_t, double> lift = farLiftOf(f, grid, N, set);
  // (the far points in the tile: x = 1000 … 1400, z = 1500 … 1900 – one on its far edge belongs to the next tile)
  CHECK(lift.size() == 25, "the far points of the raised tile: %zu", lift.size());
  for (int j = 15; j <= 19; j++)
    for (int i = 10; i <= 14; i++) {
      const auto it = lift.find(static_cast<size_t>(j) * 60 + static_cast<size_t>(i));
      CHECK(it != lift.end() && std::abs(it->second - 20) < 0.01, "point %d, %d: 20 m up", i, j);
    }
  CHECK(!lift.count(static_cast<size_t>(15) * 60 + 15) && !lift.count(static_cast<size_t>(27) * 60 + 27), "not the next tile's; a spike between the far points is not seen from afar");
  // a second patch on the same tile adds up
  set.add(docOf("p-far00000000000002", {patch::heightOp(raised("2_3", 0, 0, N, N, -500))}), true);
  const std::unordered_map<size_t, double> both = farLiftOf(f, grid, N, set);
  CHECK(both.size() == 25 && std::abs(both.begin()->second - 15) < 0.01, "two patches: 15 m (%.2f)", both.empty() ? 0.0 : both.begin()->second);
  // a rectangle that does not fit the tiles' grid is left alone
  CHECK(farLiftOf(f, grid, 33, set).empty(), "heights counted on another grid are not guessed at");

  // the far ground follows
  FarTerrain far;
  far.inner = 100;
  CHECK(far.setLift(lift) == 0 && far.lifted() == 25, "kept until the far ground is read");
  far.set(f);
  CHECK(far.data && far.data->heights[static_cast<size_t>(17) * 60 + 12] == 1200 && far.data->heights[static_cast<size_t>(17) * 60 + 20] == 1000, "the far ground: 120 m there, 100 m beside it");
  CHECK(std::abs(farHeight(*far.data, 1200, 1700) - 120) < 0.01 && std::abs(farHeight(*far.data, 3000, 3000) - 100) < 0.01, "asked by place");
  far.update(4000, 4000, 100);
  const size_t chunks = far.group->children.size();
  CHECK(chunks >= 1, "its chunks are drawn (%zu)", chunks);
  // the patch gone: as the file has it, the chunk that showed the hill made anew
  CHECK(far.setLift({}) == 25 && far.lifted() == 0, "back to the file's heights");
  CHECK(far.data->heights[static_cast<size_t>(17) * 60 + 12] == 1000, "100 m again");
  CHECK(far.group->children.size() < chunks, "the chunk with the hill is dropped (%zu of %zu left)", far.group->children.size(), chunks);
  far.update(4000, 4000, 100);
  CHECK(far.group->children.size() == chunks, "and made anew");
  CHECK(far.setLift(both) == 25 && far.data->heights[static_cast<size_t>(17) * 60 + 12] == 1150, "lifted again: 115 m");
  // a point with no ground stays one
  FarGround holes = f;
  holes.heights[static_cast<size_t>(17) * 60 + 12] = static_cast<uint16_t>(FAR_NONE);
  far.set(holes);
  CHECK(far.data->heights[static_cast<size_t>(17) * 60 + 12] == FAR_NONE && far.data->heights[static_cast<size_t>(17) * 60 + 13] == 1150, "no ground there: none made up; the lift stays on a new far ground");
}

void houses() {
  ed::RoadKeep keep;
  CHECK(keep.weight(50, 50) == 1 && keep.houses() == 0, "nothing keeps the ground");
  // a house 10 m × 8 m
  keep.keepRing({100, 100, 110, 100, 110, 108, 100, 108});
  CHECK(keep.houses() == 1, "a house");
  CHECK(keep.weight(105, 104) == 0, "under the house: no change");
  CHECK(keep.weight(110.8, 104) == 0, "nor within a metre of its wall");
  const double near = keep.weight(114, 104);
  CHECK(std::abs(near - (4.0 - 1) / ed::KEEP_BLEND) < 1e-9, "4 m from the wall: %.2f of the change", near);
  CHECK(keep.weight(110 + 1 + ed::KEEP_BLEND + 0.1, 104) == 1 && keep.weight(300, 300) == 1, "all of it from 7 m on");
  keep.keepRing({0, 0, 1, 1});
  CHECK(keep.houses() == 1, "two points are no outline");
  // (without tiles there are no houses to find)
  CHECK(keep.keepHouses(nullptr, 0, 0, 500, 500) == 0, "no tiles: none");
}

}  // namespace

int main() {
  farView();
  houses();
  if (failures) {
    std::printf("terrain_far26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("terrain_far26_test: ok");
  return 0;
}
