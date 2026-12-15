// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Region loading (BUG B regressions):
 *  1. An explicit ?region=<id> query parameter overrides a stored settings.region.
 *  2. A region whose map.json has spawns: [] (such as norwegen-gjesdal) synthesizes a
 *     rough fallback spawn inside its covered tiles & road chunks instead of defaulting
 *     to (0, 0) in Nordhessen, and ignores stale lastStart.address outside its tiles.
 *  3. A missing or unreadable region records app.regionLoadError and shows a visible
 *     warning banner on the UI root instead of silently falling back to the site's map.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "game/game.h"
#include "game/settings.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "world/regions.h"

using namespace fs;

namespace {

int failures = 0;
#define CHECK(cond, ...)                         \
  do {                                           \
    if (!(cond)) {                               \
      std::fprintf(stderr, "FAIL %s: ", #cond);  \
      std::fprintf(stderr, __VA_ARGS__);         \
      std::fprintf(stderr, "\n");                \
      failures++;                                \
    }                                            \
  } while (0)

void writeText(const std::filesystem::path& p, const std::string& text) {
  std::filesystem::create_directories(p.parent_path());
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f.write(text.data(), static_cast<std::streamsize>(text.size()));
}

}  // namespace

int main() {
  const std::filesystem::path root = std::filesystem::temp_directory_path() / "drivesim_game_region_test";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);

  // Site's own map: small Nordhessen box round (0, 0), tile (400, 400), chunk (50, 50).
  writeText(
      root / "site" / "map" / "map.json",
      R"({"version":2,"meta":{"name":"Nordhessen","generated":"2026-12-14T00:00:00Z","minX":-1000,"maxX":1000,"minZ":-1000,"maxZ":1000,"tileSize":500,"originE":528000,"originN":5678000},"places":[{"name":"Baunatal","kind":"town","x":0,"z":0}],"spawns":[{"name":"Baunatal","x":0,"z":0,"yaw":0,"kind":"street"}],"tiles":{"x0":400,"z0":400,"w":1,"h":1,"bits":"AQ=="},"chunks":{"x0":50,"z0":50,"w":1,"h":1,"bits":"AQ=="},"nodes":0,"edges":0})");

  // Regions index containing Nordhessen ("he"), Gjesdal ("norwegen-gjesdal"), and a region whose tile index is missing.
  const std::string regionsJson =
      R"({"latest":"he","regions":[)"
      R"({"id":"he","name":"Hessen","box":[-65000,-46000,59000,60000],"tiles":["1.tar"]},)"
      R"({"id":"norwegen-gjesdal","name":"Gjesdal","box":[-175000,-865000,-160000,-850000],"tiles":["1041.tar"]},)"
      R"({"id":"broken-tiles","name":"Broken Tiles","box":[10000,10000,20000,20000],"tiles":["9999.tar"]})"
      R"(]})";
  writeText(root / "site" / "regions.json", regionsJson);
  writeText(root / "assets" / "regions.json", regionsJson);

  // Tile index for norwegen-gjesdal covering (-166500, -857500) -> tile (67, -1315), chunk (8, -165).
  writeText(root / "site" / "parts" / "1041.json", R"({"file":"1041.tar","tiles":{"67_-1315":[0,64]}})");

  // Gjesdal map.json with spawns: [] (the real shape that caused fallback to (0, 0) outside the map).
  writeText(
      root / "assets" / "regions" / "norwegen-gjesdal" / "map.json",
      R"({"version":2,"meta":{"name":"Gjesdal","generated":"2026-12-14T00:00:00Z","minX":-175000,"maxX":-160000,"minZ":-865000,"maxZ":-850000,"tileSize":500,"originE":528000,"originN":5678000},"places":[{"name":"OutsidePlace","kind":"town","x":-174500,"z":-864500},{"name":"Hunnemoen","kind":"hamlet","x":-166250,"z":-857250}],"spawns":[],"tiles":{"x0":67,"z0":-1315,"w":1,"h":1,"bits":"AQ=="},"chunks":{"x0":8,"z0":-165,"w":1,"h":1,"bits":"AQ=="},"nodes":0,"edges":0})");

  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  const bool gl = plat::gl::createContext("game_region_test", 640, 360);
  if (!gl) {
    std::printf("SKIP: no OpenGL ES here\n");
    std::filesystem::remove_all(root, ec);
    return 0;
  }

  plat::native::mount(plat::locationBase(), (root / "site").string() + "/");
  plat::native::mount(std::string(MAP_ASSETS_URL), (root / "assets").string() + "/");

  // Case 1: stored settings.region = "he" + stale Nordhessen lastStart.address,
  //         explicit ?region=norwegen-gjesdal must win and synthesize a spawn inside Gjesdal's covered tile.
  {
    Settings s = DEFAULT_SETTINGS();
    s.region = "he";
    s.regionAsked = true;
    s.lastStart.address = AddressHit{.label = "Baunatal Old", .street = "Allee", .x = 0, .z = 0, .exact = true};
    saveSettings(s);
    plat::native::setSearch("?region=norwegen-gjesdal");

    dom::El ui = dom::el("div");
    Game game(dom::el("canvas"), ui);
    plat::native::wait(game.boot(URLSearchParams("?region=norwegen-gjesdal")));
    game.looping = false;

    CHECK(game.app.regionId == "norwegen-gjesdal", "expected regionId norwegen-gjesdal, got '%s'", game.app.regionId.c_str());
    CHECK(game.app.regionLoadError.empty(), "unexpected regionLoadError: '%s'", game.app.regionLoadError.c_str());
    CHECK(!game.app.world->json.spawns.empty(), "expected synthesized fallback spawn for spawns: []");
    if (!game.app.world->json.spawns.empty()) {
      const SpawnJson& sp = game.app.world->json.spawns[0];
      CHECK(sp.name == "Hunnemoen", "expected covered place Hunnemoen, got '%s'", sp.name.c_str());
      CHECK(sp.rough, "synthesized fallback spawn must be marked rough");
      CHECK(std::fabs(sp.x - (-166250)) < 1 && std::fabs(sp.z - (-857250)) < 1, "unexpected spawn coords (%.1f, %.1f)", sp.x, sp.z);
    }
    CHECK(!game.settings.lastStart.address.has_value(), "stale out-of-region lastStart.address should be cleared");
    CHECK(!ui.querySelector(".region-load-error"), "no error banner expected on valid region");
    plat::native::forgetPage();
  }

  // Case 2: region with missing tile index records regionLoadError and displays visible warning banner.
  {
    dom::native::reset();
    plat::native::setSearch("");
    Settings s = DEFAULT_SETTINGS();
    s.region = "";
    s.regionAsked = true;
    saveSettings(s);

    dom::El ui = dom::el("div");
    Game game(dom::el("canvas"), ui);
    plat::native::wait(game.boot(URLSearchParams("?region=broken-tiles")));
    game.looping = false;

    CHECK(game.app.regionId.empty(), "failed region should fall back to site map, got '%s'", game.app.regionId.c_str());
    CHECK(game.app.regionLoadError.find("broken-tiles") != std::string::npos,
          "regionLoadError should name broken-tiles, got '%s'", game.app.regionLoadError.c_str());
    CHECK(static_cast<bool>(ui.querySelector(".region-load-error")), "expected visible .region-load-error banner on menu");
    plat::native::forgetPage();
  }

  // Case 3: unknown region id not in regions.json records regionLoadError and displays banner.
  {
    dom::native::reset();
    dom::El ui = dom::el("div");
    Game game(dom::el("canvas"), ui);
    plat::native::wait(game.boot(URLSearchParams("?region=nonexistent-fjord")));
    game.looping = false;

    CHECK(game.app.regionId.empty(), "unknown region should fall back to site map");
    CHECK(game.app.regionLoadError.find("nonexistent-fjord") != std::string::npos,
          "regionLoadError should name nonexistent-fjord, got '%s'", game.app.regionLoadError.c_str());
    CHECK(static_cast<bool>(ui.querySelector(".region-load-error")), "expected visible .region-load-error banner for unknown region");
    plat::native::forgetPage();
  }

  std::filesystem::remove_all(root, ec);
  if (failures) {
    std::fprintf(stderr, "game_region_test: %d failed\n", failures);
    return 1;
  }
  std::printf("game_region_test: ok\n");
  return 0;
}
