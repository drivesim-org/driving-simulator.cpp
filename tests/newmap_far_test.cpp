// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The far view of a map made in the editor (2.5.0, lane z – docs/EDITOR.md 5.8 "New map as built"; world/newmap.h
 * `newMapFar`): the square's own ground in it, round it land rising gently into hills on the horizon, the map's cover
 * near it and woods, fields and meadows further out; the same for the same map; as far.bin through the map's files
 * (MapLoader::far), as the game reads it.
 */
#include <cmath>
#include <cstdio>
#include <set>
#include <string>

#include "platform/native/native.h"
#include "world/cover.h"
#include "spatial/far.h"
#include "world/loader.h"
#include "world/newmap.h"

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

int main() {
  for (const char* ground : {"flat", "hills"}) {
    NewMapSpec m = makeNewMap("Far", 2, ground, "meadow", "middle");
    const FarGround f = newMapFar(m);
    const double half = newMapHalf(m);
    CHECK(f.cell == 100 && f.minX <= -(half + NEW_MAP_FAR) && f.minX + (f.w - 1) * f.cell >= half + NEW_MAP_FAR && f.w == f.h, "%s: the square and %.0f km round it (%d × %d points)", ground, NEW_MAP_FAR / 1000, f.w, f.h);
    // the square's own ground
    double worst = 0;
    for (const double x : {-900.0, -300.0, 0.0, 450.0, 900.0})
      for (const double z : {-900.0, 0.0, 700.0}) worst = std::max(worst, std::abs(farHeight(f, x, z) - newMapGround(m, x, z)));
    CHECK(worst < (std::string(ground) == "hills" ? 8.0 : 0.1), "%s: in the square its own ground (%.2f m off at most)", ground, worst);
    // round it: rising towards the horizon
    double near = 0, far = 0;
    int n = 0;
    for (double a = 0; a < 6.28; a += 0.5) {
      near += farHeight(f, std::cos(a) * (half + 200), std::sin(a) * (half + 200)) - NEW_MAP_GROUND;
      far += farHeight(f, std::cos(a) * (half + 6500), std::sin(a) * (half + 6500)) - NEW_MAP_GROUND;
      n++;
    }
    near /= n;
    far /= n;
    CHECK(std::abs(near) < 12 && far > 30 && far < NEW_MAP_FAR_HILLS + 20, "%s: low by the square (%.1f m), hills on the horizon (%.1f m)", ground, near, far);
    // the cover: the map's at the square, woods and fields further out
    std::set<int> out;
    for (int j = 0; j < f.h; j += 7)
      for (int i = 0; i < f.w; i += 7) {
        const double x = f.minX + i * f.cell, z = f.minZ + j * f.cell;
        if (std::max(std::abs(x), std::abs(z)) > half + 1500) out.insert(f.cover[static_cast<size_t>(j) * f.w + i]);
      }
    CHECK(f.cover[static_cast<size_t>(f.h / 2) * f.w + f.w / 2] == COVER_MEADOW && out.count(COVER_FOREST) && (out.count(COVER_FARMLAND) || out.count(COVER_MEADOW)), "%s: meadow in it; woods and fields round it", ground);
    // the same map, the same far view; packed and read back
    const FarGround again = newMapFar(m);
    CHECK(again.heights == f.heights && again.cover == f.cover, "%s: the same every time", ground);
    const std::optional<FarGround> back = parseFar(packFar(f));
    CHECK(back && back->heights == f.heights && back->w == f.w && back->minX == f.minX, "%s: far.bin written and read", ground);
    // through the map's files, as the game reads it
    std::shared_ptr<MapLoader> map = plat::native::wait(MapLoader::open(newMapFiles(m)));
    const std::shared_ptr<const Bytes> bytes = map ? plat::native::wait(map->far()) : nullptr;
    const std::optional<FarGround> read = bytes ? parseFar(*bytes) : std::nullopt;
    CHECK(read && read->w == f.w && std::abs(farHeight(*read, 0, 0) - newMapGround(m, 0, 0)) < 1.5, "%s: the map's far.bin, as the loader gives it", ground);
  }
  if (failures) {
    std::printf("newmap_far_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("newmap_far_test: ok\n");
  return 0;
}
