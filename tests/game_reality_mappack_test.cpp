// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4 (lane r) on the real map: a map stored from files (world/mappack.h) and the reality view (ui/reality.h)
 * as a player meets them.
 *
 *  1. The game started from the site's map: where the car stands, which tiles it loads.
 *  2. A map pack made of that map – the files of a release as a player downloads them: map.tar in two parts
 *     (map.json, the road network and its chunks, the small files, the tiles round the start), stored from
 *     the picked files; chosen in the settings.
 *  3. The game started again with the site's map gone: everything comes from the pack – the map opens, the car
 *     stands where it stood, every tile round it is one of the pack's.
 *  4. ?reality=test: the reality view opens once the drive has begun, the drawn test panorama is taken over as
 *     an own picture, placed by its name and shown; the pause key closes the view into the pause menu.
 *
 * The map is not part of the repository: without it (the original's public/map) the test is skipped.
 */
#include <execinfo.h>
#include <unistd.h>

#include <cmath>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include "game/game.h"
#include "physics/vehicle/vehicle.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "spatial/grid.h"
#include "world/loader.h"
#include "spatial/mappack.h"
#include "world/mappart.h"
#include "world/tilefmt.h"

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

Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/** the pack's files for the loader, as the App takes them (game/app.cpp PackFiles) */
class PackFilesT : public MapFiles {
 public:
  explicit PackFilesT(std::shared_ptr<MapPack> p) : pack(std::move(p)) {}
  std::shared_ptr<MapPack> pack;
  Task<std::optional<Bytes>> bytes(std::string path) override {
    std::optional<Bytes> b = co_await pack->file(path);
    if (!b) co_return std::nullopt;
    if (plat::isGzip(*b)) co_return plat::gunzip(*b);
    co_return std::move(*b);
  }
};

struct Run {
  std::string state;
  double x = 0, z = 0;
  std::set<std::string> tiles;
  size_t edges = 0;
};

/** a game started with `query`, driven until its tiles have come; `then` looks at it before it goes */
Run play(const std::string& query, const std::function<void(Game&, const std::function<void()>&)>& then = nullptr) {
  Run r;
  const dom::El canvas = dom::el("canvas");
  const dom::El ui = dom::el("div");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 450});
  dom::native::setRect(ui, {0, 0, 800, 450});
  {
    Game game(canvas, ui);
    std::printf("  boot %s\n", query.c_str());
    plat::native::wait(game.boot(URLSearchParams(query)));
    std::printf("  booted: %s\n", game.state.c_str());
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 60;
      game.frame(now);
    };
    for (int i = 0; i < 20000 && game.state != "drive" && game.state != "reality"; i++) picture();
    r.state = game.state;
    std::printf("  state %s\n", game.state.c_str());
    if (game.state == "drive" || game.state == "reality") {
      for (int i = 0; i < 900 && !game.app.tiles->settled(); i++) picture();
      game.vehicle->getModelPosition(game.mpos.data());
      r.x = game.mpos[0];
      r.z = game.mpos[2];
      for (const auto& [key, t] : game.app.tiles->tiles) r.tiles.insert(key);
      r.edges = game.app.world ? game.app.world->edges.count() : 0;
      std::printf("  tiles settled: %d (%zu)\n", game.app.tiles->settled() ? 1 : 0, r.tiles.size());
      if (then) then(game, picture);
      std::printf("  looked at\n");
    }
  }
  canvas.remove();
  ui.remove();
  return r;
}

}  // namespace

/** (a crash says where it happened: the frames, for addr2line) */
void onCrash(int sig) {
  void* frames[64];
  const int n = backtrace(frames, 64);
  std::fprintf(stderr, "signal %d – the frames:\n", sig);
  backtrace_symbols_fd(frames, n, 2);
  _exit(128 + sig);
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::signal(SIGSEGV, onCrash);
  std::signal(SIGABRT, onCrash);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  const std::string base = plat::locationBase() + "map/";
  plat::native::mount(base, mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_reality_mappack_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  {
    Settings s = loadSettings();
    s.mapPack = "";
    saveSettings(s);
  }

  // 1. from the site's map
  const Run site = play("?start=free&vehicle=car");
  CHECK(site.state == "drive", "the drive began (%s)", site.state.c_str());
  CHECK(!site.tiles.empty(), "tiles round the car");
  if (failures) return 1;
  std::printf("  site: car at %.0f, %.0f; %zu tiles, %zu roads\n", site.x, site.z, site.tiles.size(), site.edges);

  // 2. the pack: the map's files as a release has them (map/… in map.tar, cut in two parts)
  std::vector<TarFile> files;
  for (const auto& e : std::filesystem::directory_iterator(mapDir)) {
    if (!e.is_regular_file()) continue;
    files.push_back({"map/" + e.path().filename().string(), read(e.path().string())});
  }
  for (const auto& e : std::filesystem::directory_iterator(mapDir + "w"))
    if (e.is_regular_file()) files.push_back({"map/w/" + e.path().filename().string(), read(e.path().string())});
  // (the tiles round the start – a release has them all; nine hundred megabytes are more than a test needs)
  const int cx = gridIndex(site.x, TILE), cz = gridIndex(site.z, TILE);
  std::set<std::string> packed;
  for (int ix = cx - 7; ix <= cx + 7; ix++)
    for (int iz = cz - 7; iz <= cz + 7; iz++) {
      const std::string key = tileKey(ix, iz);
      const std::string path = mapDir + "tiles/" + key + ".fsb";
      if (!std::filesystem::exists(path)) continue;
      files.push_back({"map/tiles/" + key + ".fsb", read(path)});
      packed.insert(key);
    }
  for (const std::string& k : site.tiles) CHECK(packed.count(k), "tile %s of the start is in the pack", k.c_str());
  const Bytes tar = writeTar(files);
  const size_t cut = tar.size() / 2;
  plat::native::filesToPick = {{"map.tar.00", Bytes(tar.begin(), tar.begin() + static_cast<long>(cut))}, {"map.tar.01", Bytes(tar.begin() + static_cast<long>(cut), tar.end())}};
  const std::vector<plat::ChosenFile> chosen = plat::native::wait(plat::pickFiles("", false, 0, ""));
  const PackInfo info = plat::native::wait(importMapPack(chosen, nullptr));
  std::printf("  pack %s: %.0f files, %.1f MB, %d pieces – %s\n", info.id.c_str(), info.files, info.size / 1048576, info.pieces, info.map ? info.map->c_str() : "(no name)");
  CHECK(info.files == static_cast<double>(files.size()), "every file of the archive is in the pack (%.0f of %zu)", info.files, files.size());
  CHECK(info.map.has_value(), "the map's name read from its map.json");
  {
    Settings s = loadSettings();
    s.mapPack = info.id;
    saveSettings(s);
  }

  // (the pack alone first: opened, a file read, the map opened from it, a tile through mapFetch)
  {
    std::printf("  use the pack\n");
    const bool used = plat::native::wait(useMapPack(info.id, base));
    CHECK(used, "the pack opens");
    if (!used) return 1;
    const std::optional<Bytes> mj = plat::native::wait(activeMapPack()->file("map.json"));
    std::printf("  map.json from the pack: %zu bytes\n", mj ? mj->size() : size_t(0));
    std::shared_ptr<MapLoader> m = plat::native::wait(MapLoader::open(std::make_shared<PackFilesT>(activeMapPack())));
    std::printf("  the map opened from the pack: %zu roads\n", m ? m->world.edges.count() : size_t(0));
    plat::Request q;
    q.url = base + "tiles/" + *site.tiles.begin() + ".fsb";
    const plat::Response r = plat::native::wait(mapFetch(q));
    std::printf("  a tile through mapFetch: %d, %zu bytes\n", r.status, r.body.size());
    CHECK(r.status == 200, "a tile of the pack");
  }

  // 3. and 4.: the site's map gone – the game reads the pack; the reality view with the drawn panorama
  plat::native::unmount(base);
  plat::native::mount(base, "/nonexistent-map-folder/");
  std::string realityState, currentTitle, stateAfter;
  bool panelOpen = false, pano = false;
  const Run fromPack = play("?start=free&vehicle=car&reality=test", [&](Game& game, const std::function<void()>& picture) {
    CHECK(activeMapPack() && activeMapPack()->info.id == info.id, "the map is read from the pack");
    for (int i = 0; i < 300 && game.state != "reality"; i++) picture();
    realityState = game.state;
    std::printf("  reality: %s\n", realityState.c_str());
    for (int i = 0; i < 300 && !(game.reality->currentImage() && game.reality->pano.active()); i++) picture();
    panelOpen = game.reality->isOpen() && static_cast<bool>(game.ui.querySelector(".overlay.reality"));
    if (StreetImagePtr cur = game.reality->currentImage()) {
      currentTitle = cur->title;
      pano = cur->pano;
    }
    std::printf("  panel %d, picture %s\n", panelOpen ? 1 : 0, currentTitle.c_str());
    game.onAction("pause");
    stateAfter = game.state;
  });
  CHECK(fromPack.state == "drive" || fromPack.state == "reality", "the drive began from the pack (%s)", fromPack.state.c_str());
  CHECK(std::hypot(fromPack.x - site.x, fromPack.z - site.z) < 60, "the car stands where it stood (%.0f, %.0f)", fromPack.x, fromPack.z);
  CHECK(!fromPack.tiles.empty(), "tiles from the pack");
  for (const std::string& k : fromPack.tiles) CHECK(packed.count(k), "tile %s came from the pack", k.c_str());
  CHECK(fromPack.edges > 0, "the roads came from the pack");
  CHECK(realityState == "reality", "?reality=test opened the reality view (%s)", realityState.c_str());
  CHECK(panelOpen, "its panel is on the page");
  CHECK(currentTitle.rfind("testpano_", 0) == 0 && pano, "the drawn panorama is shown (%s)", currentTitle.c_str());
  CHECK(stateAfter == "pause", "the pause key closes it into the pause menu (%s)", stateAfter.c_str());

  {
    Settings s = loadSettings();
    s.mapPack = "";
    saveSettings(s);
  }
  plat::native::wait(removeMapPack(info.id));
  if (failures) {
    std::printf("game_reality_mappack_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_reality_mappack_test: ok");
  return 0;
}
