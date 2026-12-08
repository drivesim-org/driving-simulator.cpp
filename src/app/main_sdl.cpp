// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The entry point of the game in a window of its own (SDL3, experimental – docs/SDL.md).
 *
 * The page's address is made of the command line: every `--name=value` becomes
 * `?name=value` (`--start=free --vehicle=car` → `?start=free&vehicle=car`), so the game
 * starts as the browser does with that address.  Without --start it starts a free drive
 * (`--start=` with nothing: the menu – which is not painted yet, see docs/SDL.md).
 *
 * The program's own options (not handed to the game):
 *   --region=ID      the region to open (settings: region – its map comes from the network)
 *   --map=DIR        the site's own map (map.json and its tiles); otherwise MAP_DIR, or the
 *                    original's public/map beside the repository; with none on disk, the map
 *                    over the network (MAP_URLS: drivesim.org's, else the 1.7.7 site's)
 *   --site=DIR       the site's other files (signs/, parts/, lang/, data/: web/ beside the program
 *                    when it is packaged – docs/SDL.md –, else the repository's web/)
 *   --offline        nothing from the network (only what lies on disk)
 *   --size=WxH       the window's size (1280x720)
 *   --frames=N       stop N pictures after the game is ready
 *   --shot=PATH      … and write the last one as a PNG first (N: 120 when not given)
 *   --mute, --novsync
 *   --touch          the pointer counts as coarse (a touch screen): the touch controls are shown
 *                    from the start and work with the mouse too (on Android always)
 *   --net-check[=URL] (2.4) only check the network: HTTPS and wss:// to the server (drivesim.org),
 *                    printed, the answer 0 when both worked (plat::native::networkCheck); on
 *                    Android the property debug.drivesim.netcheck=1 has it checked (and logged)
 *                    before the game starts
 *
 * On Android (src/app/main_android.cpp starts this) the site's files and the fonts are the APK's
 * assets (web/, fonts/), the map comes over the network, and localStorage is kept in SDL's
 * folder for the app (as on the desktop).  The desktop packages (docs/SDL.md: Linux, Windows,
 * macOS) carry web/ and fonts/ beside the program (SDL_GetBasePath: in a macOS .app, Resources/).
 */
#include <cstdio>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "core/js.h"
#include "core/task.h"
#include "engine/gpu.h"
#include "game/game.h"
#include "ui/sdlhud.h"
#include "platform/overlay.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/native/canvas_fonts.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "platform/sdl/sdl_host.h"

using namespace fs;

namespace {

/**
 * the map when there is none on disk: the one drivesim.org serves (2.x's home), else the one the 1.7.7
 * site serves (as the test site on GitHub Pages takes it) – the first whose map.json answers
 */
const char* const MAP_URLS[] = {"https://drivesim.org/map/", "https://drivesim-org.github.io/driving-simulator.ts/map/"};

/** the first of MAP_URLS whose map.json is there (one byte of it asked for); the last when none answers */
std::string pickMapUrl() {
  const size_t n = sizeof MAP_URLS / sizeof MAP_URLS[0];
  for (size_t i = 0; i + 1 < n; i++) {
    plat::Request r;
    r.url = std::string(MAP_URLS[i]) + "map.json";
    // (not compressed: one byte of a gzipped answer cannot be unpacked – Android's HttpURLConnection fails on it)
    r.headers = {{"Range", "bytes=0-0"}, {"Accept-Encoding", "identity"}};
    r.cache = "no-store";
    plat::Response res;
    try {
      res = plat::native::wait(plat::fetch(std::move(r)));
    } catch (const std::exception&) {
    }
    if (res.ok() && res.contentType.find("html") == std::string::npos) return MAP_URLS[i];
    std::printf("fahrsim-sdl: %smap.json answers %d – the next map address\n", MAP_URLS[i], res.status);
  }
  return MAP_URLS[n - 1];
}

/** a folder beside the program (a package's web/, fonts/), or "" */
std::string besideProgram(const char* name, const char* mustHave) {
  const char* base = SDL_GetBasePath();
  if (!base) return "";
  const std::string dir = std::string(base) + name;
  return std::filesystem::exists(dir + "/" + mustHave) ? dir : "";
}

bool isMapDir(const std::string& dir) {
  return !dir.empty() && (std::filesystem::exists(dir + "/map.json") || std::filesystem::exists(dir + "/world.json"));
}

std::string findMap(const std::string& asked) {
  std::vector<std::string> dirs;
  if (!asked.empty()) dirs.push_back(asked);
  if (const char* d = std::getenv("MAP_DIR")) dirs.push_back(d);
  dirs.push_back("public/map");
  dirs.push_back(std::string(FS_SOURCE_DIR) + "/../driving-simulator/public/map");
  if (const char* home = std::getenv("HOME")) dirs.push_back(std::string(home) + "/driving-simulator/public/map");
  for (std::string d : dirs) {
    while (d.size() > 1 && d.back() == '/') d.pop_back();
    if (isMapDir(d)) return d + "/";
  }
  return "";
}

/** the device's languages, as navigator.languages has them ("de-DE", "en") */
std::vector<std::string> deviceLanguages() {
  std::vector<std::string> out;
  int n = 0;
  if (SDL_Locale** locales = SDL_GetPreferredLocales(&n)) {
    for (int i = 0; i < n; i++) {
      if (!locales[i] || !locales[i]->language) continue;
      std::string l = locales[i]->language;
      if (locales[i]->country) out.push_back(l + "-" + locales[i]->country);
      out.push_back(l);
    }
    SDL_free(locales);
  }
  if (out.empty()) out = {"de-DE", "de", "en"};
  return out;
}

/** game.boot, and what went wrong (main_web.cpp's bootGame) */
Task<void> boot(Game* game, std::string search, std::string* failed) {
  try {
    co_await game->boot(URLSearchParams(search));
  } catch (const std::exception& e) {
    *failed = e.what();
  }
}

int usage() {
  std::printf(
      "fahrsim-sdl [--start=free] [--vehicle=car] [--region=ID] [--lang=de] [--NAME=VALUE …]\n"
      "            [--map=DIR] [--site=DIR] [--offline] [--size=WxH] [--frames=N] [--shot=PATH] [--mute] [--novsync] [--touch]\n"
      "            [--net-check[=URL]]\n"
      "Every --NAME=VALUE the program does not take itself is handed to the game as ?NAME=VALUE.\n");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
#if defined(SDL_PLATFORM_ANDROID)
  // (the APK's assets: SDL reads a relative path there – web/ is the site, fonts/ the canvas's fonts)
  std::string site = "web";
  plat::native::setFileReader([](const std::string& path, Bytes& out) {
    size_t n = 0;
    void* data = SDL_LoadFile(path.c_str(), &n);
    if (!data) return false;
    out.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + n);
    SDL_free(data);
    return true;
  });
  canvasFonts::useFontDir("fonts");
  plat::native::setNetwork(sdl::androidFetch);
  // (2.4, lane w: wss:// through Java's TLS – android_tls.cpp)
  plat::native::setSecureStreams(sdl::androidSecureStream);
#else
  // (what it says reaches a log at once, also when it is piped – CI – or the program falls)
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // (a package: web/ and fonts/ beside the program; a build: the repository's)
  std::string site = besideProgram("web", "index.html");
  if (site.empty()) site = std::string(FS_SOURCE_DIR) + "/web";
  if (const std::string fonts = besideProgram("fonts", "NotoSans-400.ttf"); !fonts.empty()) canvasFonts::useFontDir(fonts);
#endif
  std::string search, mapAsked, region, shot;
  bool offline = false, startGiven = false, touch = false;
  std::string netCheck;   // (2.4, lane w: the server to check the network with – --net-check)
  int frames = -1;
  sdl::Options options;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    if (a == "-h" || a == "--help") return usage();
    if (a.rfind("--", 0) != 0) {
      std::fprintf(stderr, "fahrsim-sdl: what is %s? (--help)\n", a.c_str());
      return 2;
    }
    a = a.substr(2);
    const size_t eq = a.find('=');
    const std::string name = a.substr(0, eq), value = eq == std::string::npos ? "" : a.substr(eq + 1);
    if (name == "map") mapAsked = value;
    else if (name == "site") site = value;
    else if (name == "region") region = value;
    else if (name == "offline") offline = true;
    else if (name == "touch") touch = true;
    else if (name == "net-check") netCheck = value.empty() ? "https://drivesim.org" : value;
    else if (name == "mute") options.audio = false;
    else if (name == "novsync") options.vsync = false;
    else if (name == "frames") frames = std::atoi(value.c_str());
    else if (name == "shot") shot = value;
    else if (name == "size") std::sscanf(value.c_str(), "%dx%d", &options.width, &options.height);
    else {
      if (name == "start") startGiven = true;
      search += (search.empty() ? "?" : "&") + encodeURIComponent(name) + (eq == std::string::npos ? "" : "=" + encodeURIComponent(value));
    }
  }
  if (!startGiven) search += std::string(search.empty() ? "?" : "&") + "start=free";
  if (!shot.empty() && frames < 0) frames = 120;

  // (2.4, lane w: the network checked – alone, before any window, on the desktop; on Android when the
  //  property asks for it, before the game starts: CI's emulator – android.yml)
#if defined(SDL_PLATFORM_ANDROID)
  {
    char value[PROP_VALUE_MAX] = {0};
    if (__system_property_get("debug.drivesim.netcheck", value) > 0 && value[0] == '1') {
      plat::native::useNetwork(true);
      plat::native::networkCheck();
    }
  }
#endif
  if (!netCheck.empty()) {
    plat::native::useNetwork(true);
    return plat::native::networkCheck(netCheck) ? 0 : 1;
  }

  std::string why;
  if (!sdl::open(options, &why)) {
    std::fprintf(stderr, "fahrsim-sdl: no window (%s)\n", why.c_str());
    return 1;
  }
  std::printf("fahrsim-sdl: %s, drawn by %s; the address: %s\n", sdl::videoDriver().c_str(), sdl::rendererName().c_str(), search.c_str());

  // the site: its files from disk, the map from its folder, the rest (regions) from the network
  plat::native::setSearch(search);
  plat::native::mount(plat::locationBase(), site);
  plat::native::useNetwork(!offline);
  const std::string mapDir = findMap(mapAsked);
  if (!mapDir.empty()) plat::native::mount(plat::locationBase() + "map/", mapDir);
  else if (!offline) {
    const std::string mapUrl = pickMapUrl();
    std::printf("fahrsim-sdl: no map on disk (--map=DIR or MAP_DIR): the map comes from %s\n", mapUrl.c_str());
    plat::native::mount(plat::locationBase() + "map/", mapUrl);
  } else std::fprintf(stderr, "fahrsim-sdl: no map on disk (--map=DIR or MAP_DIR) and --offline: nothing can be opened\n");
  // localStorage (the settings, the progress …) kept in the app's own folder
  if (char* pref = SDL_GetPrefPath("MaurerAnton", "fahrsim2")) {
    plat::native::keepLocalStorage(std::string(pref) + "localStorage.txt");
    // (2.3, editor B4: the large files – imported models and pictures – beside it)
    plat::native::keepBlobs(std::string(pref) + "blobs");
    SDL_free(pref);
  }
  // (2.3, editor B4: a file is chosen in the system's dialog – SDL answers on a thread of its own, the game asks again each 50 ms)
  plat::native::pickHook = [](std::string accept) -> Task<std::optional<plat::PickedFile>> {
    struct Answer {
      SDL_Mutex* lock = SDL_CreateMutex();
      bool done = false;
      std::string path;
    };
    auto* answer = new Answer();
    // ".glb,.png" → "glb;png"
    std::string pattern;
    for (size_t i = 0; i <= accept.size(); i++) {
      const char c = i < accept.size() ? accept[i] : ',';
      if (c == ',') {
        if (!pattern.empty() && pattern.back() != ';') pattern += ';';
      } else if (c != '.' && c != ' ' && c != '*') pattern += c;
    }
    while (!pattern.empty() && pattern.back() == ';') pattern.pop_back();
    const std::string filter = pattern.empty() ? std::string("*") : pattern;
    const SDL_DialogFileFilter filters[] = {{"", filter.c_str()}};
    SDL_ShowOpenFileDialog(
        [](void* user, const char* const* list, int) {
          auto* a = static_cast<Answer*>(user);
          SDL_LockMutex(a->lock);
          if (list && list[0]) a->path = list[0];
          a->done = true;
          SDL_UnlockMutex(a->lock);
        },
        answer, nullptr, filters, 1, nullptr, false);
    for (;;) {
      SDL_LockMutex(answer->lock);
      const bool done = answer->done;
      SDL_UnlockMutex(answer->lock);
      if (done) break;
      co_await plat::sleep(50);
    }
    const std::string path = answer->path;
    SDL_DestroyMutex(answer->lock);
    delete answer;
    if (path.empty()) co_return std::nullopt;
    plat::PickedFile f;
    f.name = std::filesystem::path(path).filename().string();
    if (!plat::native::readFile(path, f.bytes)) co_return std::nullopt;
    co_return f;
  };
  plat::native::setLanguages(deviceLanguages());
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
  touch = true;
#endif
  plat::native::setCoarsePointer(touch);
  {
    // (no guess of the region from the IP address: the region is asked for on the command line, or the site's map opens)
    Settings s = loadSettings();
    s.regionAsked = true;
    if (!region.empty()) s.region = region;
    saveSettings(s);
  }

  dom::El canvas = dom::el("canvas"), ui = dom::el("div");
  canvas.id("view");
  ui.id("ui");
  dom::body().append(canvas, ui);
  sdl::attach(canvas);

  int status = 0;
  {
    std::unique_ptr<Game> game;
    const void* hudShown = nullptr;
    try {
      game = std::make_unique<Game>(canvas, ui);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "fahrsim-sdl: the game could not be made: %s\n", e.what());
      sdl::close();
      return 1;
    }
    std::string failed;
    boot(game.get(), search, &failed).detach();
    long readyAt = -1;
    std::string titleLang;
    while (sdl::frame()) {
      // the window is named as the page is: the game's name in the player's language
      if (game->settings.lang != titleLang) {
        titleLang = game->settings.lang;
        sdl::setTitle(gameName(titleLang));
      }
      if (!failed.empty()) {
        std::fprintf(stderr, "fahrsim-sdl: the game did not start: %s\n", failed.c_str());
        status = 1;
        break;
      }
      // the small display drawn over the picture (ui/sdlhud: the street, the speed, the tips, the corner map):
      // as soon as boot has made the Hud – boot itself goes on a while after the game is ready
      if (game->hud && game->hud.get() != (const void*)hudShown) {
        installSdlHud(*game->hud);
        hudShown = game->hud.get();
      }
      if (game->ready && readyAt < 0) {
        readyAt = sdl::picturesShown();
        std::printf("fahrsim-sdl: ready after %ld pictures (%s)\n", readyAt, game->state.c_str());
      }
      if (frames >= 0 && readyAt >= 0 && sdl::picturesShown() - readyAt >= frames) {
        if (!shot.empty()) std::printf("fahrsim-sdl: %s %s\n", sdl::screenshot(shot) ? "wrote" : "could not write", shot.c_str());
        break;
      }
    }
    // (the game's GL objects go while the context is still there)
    sdlOverlayHook = nullptr;   // (it reads the Hud that goes with the game)
    sdlOverlayPointerHook = nullptr;
    game.reset();
  }
  // (2.2.3: the page goes with the game.  On Android main runs again in the same process when the activity is
  //  made anew – the screen turned: what the old game left on the page and in the host's queues – handlers on
  //  window and document, timers, answers still on the network, animation frames – would run into it, gone)
  plat::native::forgetPage();
  dom::native::reset();
  sdl::close();
  // (… and the OpenGL context has gone with the window: what objects that outlive the game – static geometries and
  //  materials – hold of it is made anew in the next one, and what waited to be freed is not freed there)
  gpu::forgetContext();
  return status;
}
