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
 *   --script=STEPS   a run through the interface, step by step (`;` between them – CI's checks): wait:MS,
 *                    until:SELECTOR[|TEXT] (shown), tap:SELECTOR[|TEXT] (a finger on its middle), state:NAME
 *                    (the game's: menu, drive, pause …), tapif:SELECTOR[|TEXT] (a tap if it is shown within
 *                    8 s, else nothing), shot:NAME (a picture NAME.png beside --shot; on
 *                    Android a line in the log and a pause for adb's screencap), key:CODE, log:TEXT,
 *                    (2.5) tapat:X,Y (a finger at X %, Y % of the window), tapground:M (a finger on the ground M
 *                    metres ahead of the vehicle, as the camera shows it – the 3D view: the world editor's offer).  When it
 *                    is done the program ends (on Android it goes on); a step that times out ends it with 1.
 *   --editor-save=MODE (2.5) what the world editor's Done does (the setting "editorSave": download, device, server,
 *                    download+server, ask) – kept; CI's scripted runs say "download" (no test patch to the server)
 *   --scene=FILE|demo --out=DIR (2.6, lane c) render a scene (a scene document: the editor's "Export"; demo: a flight
 *                    round the vehicle) as PNG pictures into DIR with a fixed step, say the ffmpeg line, and end;
 *                    --scene-frames=N: at most N pictures; the pictures' size is the scene's (demo: --size)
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
#include <cmath>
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
#include <fstream>
#include <sstream>

#include "game/c26.h"
#include "game/game.h"
#include "physics/vehicle/vehicle.h"
#include "platform/native/pageview.h"
#include "platform/overlay.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/native/canvas_fonts.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "platform/sdl/sdl_host.h"
#include "platform/sdl/ui_script.h"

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
      "            [--script=STEP;STEP…]   (wait:MS until:SEL[|TEXT] tap:SEL[|TEXT] tapat:X%,Y% tapground:M state:NAME shot:NAME key:CODE log:TEXT)\n"
      "            [--net-check[=URL]] [--editor-save=download|device|server|download+server|ask]\n"
      "Every --NAME=VALUE the program does not take itself is handed to the game as ?NAME=VALUE.\n");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
#if defined(SDL_PLATFORM_ANDROID)
  std::string site = "web";
  sdl::installAndroidPlatform("fonts");
#else
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::string site = sdl::besideProgram("web", "index.html");
  if (site.empty()) site = std::string(FS_SOURCE_DIR) + "/web";
  if (const std::string fonts = sdl::besideProgram("fonts", "NotoSans-400.ttf"); !fonts.empty()) canvasFonts::useFontDir(fonts);
#endif
  std::string search, mapAsked, region, shot, script;
  std::string editorSave;   // (2.5, G5: what the world editor's Done does – CI's runs keep their patches off the server)
  bool offline = false, touch = false;
  std::string netCheck;   // (2.4, lane w: the server to check the network with – --net-check)
  int frames = -1;
  // --- 2.6 lane c: --scene, --out, --scene-frames ---
  std::string sceneFile, sceneOut;
  int sceneFrames = 0;
  bool sceneBegun = false, sceneOver = false, sceneOk = false;
  std::string sceneSaid;
  // --- end 2.6 lane c ---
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
    else if (name == "script") script = value;
    else if (name == "editor-save") editorSave = value;
    // --- 2.6 lane c ---
    else if (name == "scene") sceneFile = value;
    else if (name == "out") sceneOut = value;
    else if (name == "scene-frames") sceneFrames = std::atoi(value.c_str());
    // --- end 2.6 lane c ---
    else if (name == "size") std::sscanf(value.c_str(), "%dx%d", &options.width, &options.height);
    else search += (search.empty() ? "?" : "&") + encodeURIComponent(name) + (eq == std::string::npos ? "" : "=" + encodeURIComponent(value));
  }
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
  sdl::installStorage("MaurerAnton", "fahrsim2");
  // (2.3, editor B4; 2.5, G5: files chosen, saved and shared through the system's dialogs and share sheet – sdl_files.cpp)
  sdl::installFiles();
  // 3.0.2: native GPS geolocation provider (Android LocationManager + runtime permission prompt)
  sdl::installGeolocation();
  // 3.0.3: native 3D IMU / accelerometer / gyroscope provider (Android NDK ASensorManager)
  sdl::installImu();
  plat::native::setLanguages(sdl::deviceLanguages({"de-DE", "de", "en"}));
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
  touch = true;
#endif
  plat::native::setCoarsePointer(touch);
  {
    // (no guess of the region from the IP address: the region is asked for on the command line, or the site's map opens)
    Settings s = loadSettings();
    s.regionAsked = true;
    if (!region.empty()) s.region = region;
    if (!editorSave.empty()) s.editorSave = editorSave;
    saveSettings(s);
  }

  int status = 0;
  bool wantReload = false;
  plat::native::reloadHook = [&wantReload] { wantReload = true; };

  for (;;) {
    wantReload = false;
    dom::El canvas = dom::el("canvas"), ui = dom::el("div");
    canvas.id("view");
    ui.id("ui");
    dom::body().append(canvas, ui);
    sdl::attach(canvas);
    // (2.4, lane n: the page – menus, the HUD, the touch controls – laid out with the site's sheets and painted over the
    //  3D view; a finger or the mouse on it is the page's)
    pageview::install(canvas, plat::locationBase());

    {
      std::unique_ptr<Game> game;
      sdl::UiScript run(script, shot);
      sdl::UiScriptHooks scriptHooks;
      scriptHooks.stateQuery = [&game] { return game ? game->state : std::string(); };
      scriptHooks.projectGroundTap = [&game](double ahead, double& outX, double& outY) {
        if (!game || !game->vehicle || !game->app.camera) return false;
        double at[3];
        game->vehicle->getModelPosition(at);
        const Vector3& eye = game->app.camera->position;
        const double dx = at[0] - eye.x, dz = at[2] - eye.z, d = std::hypot(dx, dz);
        if (d <= 0.1) return false;
        Vector3 p(at[0] + dx / d * ahead, at[1], at[2] + dz / d * ahead);
        game->app.camera->updateMatrixWorld(true);
        p.project(*game->app.camera);
        if (!(p.z < 1 && std::abs(p.x) < 1 && std::abs(p.y) < 1)) return false;
        outX = (p.x + 1) / 2 * plat::innerWidth();
        outY = (1 - p.y) / 2 * plat::innerHeight();
        return true;
      };
      try {
        game = std::make_unique<Game>(canvas, ui);
      } catch (const std::exception& e) {
        std::fprintf(stderr, "fahrsim-sdl: the game could not be made: %s\n", e.what());
        pageview::uninstall();
        plat::native::reloadHook = nullptr;
        plat::native::forgetPage();
        dom::native::reset();
        sdl::close();
        gpu::forgetContext();
        return 1;
      }
      std::string failed;
      boot(game.get(), plat::locationSearch(), &failed).detach();
      long readyAt = -1;
      std::string titleLang;
      while (!wantReload && sdl::frame()) {
        if (wantReload) break;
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
        if (game->ready && readyAt < 0) {
          readyAt = sdl::picturesShown();
          std::printf("fahrsim-sdl: ready after %ld pictures (%s)\n", readyAt, game->state.c_str());
        }
        if (readyAt >= 0 && run.active()) {
          const int said = run.step(scriptHooks);
          if (said >= 0) {
            status = said;
#if defined(SDL_PLATFORM_ANDROID)
            // (on a phone the app goes on: the run's end is a line in the log)
            if (said != 0) break;
#else
            break;
#endif
          }
        }
        // --- 2.6 lane c: a scene rendered as pictures (two seconds after the game is ready: the world round the start is there) ---
        if (!sceneFile.empty() && readyAt >= 0 && !sceneBegun && game->state == "drive" && sdl::picturesShown() - readyAt >= 120) {
          sceneBegun = true;
          MovieJob job;
          if (sceneFile == "demo") job.scene = movieDemoScene(*game, 4, options.width, options.height, 30);
          else {
            std::ifstream f(sceneFile, std::ios::binary);
            std::stringstream text;
            text << f.rdbuf();
            job.scene = text.str();
          }
          job.out = sceneOut;
          job.maxFrames = sceneFrames;
          job.finished = [&sceneOver, &sceneOk, &sceneSaid](bool ok, const std::string& what) {
            sceneOver = true;
            sceneOk = ok;
            sceneSaid = what;
          };
          std::string why;
          if (!game->renderMovie(job, &why)) {
            std::fprintf(stderr, "fahrsim-sdl: the scene cannot be rendered: %s\n", why.c_str());
            status = 1;
            break;
          }
        }
        if (sceneOver) {
          if (sceneOk) std::printf("fahrsim-sdl: scene: %d pictures in %s\n%s\n", game->c26 ? game->c26->movie.written : 0, sceneSaid.c_str(), ffmpegLine(sceneSaid, 30).c_str());
          else std::fprintf(stderr, "fahrsim-sdl: the scene was not rendered: %s\n", sceneSaid.c_str());
          status = sceneOk ? 0 : 1;
          break;
        }
        // --- end 2.6 lane c ---
        if (frames >= 0 && readyAt >= 0 && sdl::picturesShown() - readyAt >= frames && !run.active()) {
          if (!shot.empty()) std::printf("fahrsim-sdl: %s %s\n", sdl::screenshot(shot) ? "wrote" : "could not write", shot.c_str());
          break;
        }
      }
      // (the game's GL objects go while the context is still there)
      pageview::uninstall();
      game.reset();
    }
    plat::native::flushLocalStorage();
    // (2.2.3: the page goes with the game.  On Android main runs again in the same process when the activity is
    //  made anew – the screen turned: what the old game left on the page and in the host's queues – handlers on
    //  window and document, timers, answers still on the network, animation frames – would run into it, gone)
    plat::native::forgetPage();
    dom::native::reset();
    if (!wantReload) break;
    std::printf("fahrsim-sdl: reloading game in-process\n");
  }
  plat::native::reloadHook = nullptr;
  sdl::close();
  // (… and the OpenGL context has gone with the window: what objects that outlive the game – static geometries and
  //  materials – hold of it is made anew in the next one, and what waited to be freed is not freed there)
  gpu::forgetContext();
  return status;
}
