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

/**
 * A scripted run through the interface (--script): the steps one after another, each frame asked whether the one
 * at hand is done.  Taps are fingers as SDL tells of them (sdl::touch): the same way into the page as a real one.
 */
class UiScript {
 public:
  UiScript(const std::string& text, const std::string& shot) {
    std::string cur;
    for (char c : text + ";") {
      if (c == ';') {
        if (!cur.empty()) steps_.push_back(cur);
        cur.clear();
      } else cur += c;
    }
    const size_t slash = shot.find_last_of("/\\");
    dir_ = slash == std::string::npos ? std::string() : shot.substr(0, slash + 1);
  }
  bool active() const { return at_ < steps_.size() || (!steps_.empty() && !said_); }

  /** -1: going on; 0: done; 1: a step failed */
  int step(Game& game) {
    if (at_ >= steps_.size()) {
      said_ = true;
      std::printf("fahrsim-sdl: script: done\n");
      return 0;
    }
    const double now = plat::nowMs();
    if (since_ < 0) {
      since_ = now;
      phase_ = 0;
      std::printf("fahrsim-sdl: script: %s\n", steps_[at_].c_str());
    }
    const std::string& s = steps_[at_];
    const size_t colon = s.find(':');
    const std::string what = s.substr(0, colon), arg = colon == std::string::npos ? "" : s.substr(colon + 1);
    const size_t bar = arg.find('|');
    const std::string sel = arg.substr(0, bar), text = bar == std::string::npos ? "" : arg.substr(bar + 1);
    const double waited = now - since_;
    auto next = [&] {
      at_++;
      since_ = -1;
      return -1;
    };
    auto fail = [&](const std::string& why) {
      std::printf("fahrsim-sdl: script FAILED at step %zu (%s): %s\n", at_ + 1, s.c_str(), why.c_str());
      // (what was there: the page as laid out, and the picture)
      std::printf("fahrsim-sdl: the page shown:\n%s", pageview::describe().c_str());
#if !defined(SDL_PLATFORM_ANDROID)
      sdl::screenshot(dir_ + "failed.png");
#endif
      said_ = true;
      at_ = steps_.size();
      return 1;
    };
    if (what == "wait") return waited >= std::atof(arg.c_str()) ? next() : -1;
    if (what == "log") {
      std::printf("fahrsim-sdl: script: %s\n", arg.c_str());
      return next();
    }
    if (what == "state") {
      if (game.state == arg) return next();
      return waited > 300000 ? fail("the game is in state " + game.state) : -1;
    }
    if (what == "until") {
      double x, y;
      int h;
      if (pageview::find(sel, text, x, y, h)) return next();
      return waited > 180000 ? fail("not shown") : -1;
    }
    if (what == "tapif") {
      // (a tap where it is shown within 8 s – a page that may come or not: "What's new" after an update)
      double x, y;
      int h;
      if (phase_ == 0 && !pageview::find(sel, text, x, y, h)) return waited > 8000 ? next() : -1;
      steps_[at_] = "tap:" + arg;
      return -1;
    }
    if (what == "key") {
      dom::native::key(arg, "", true);
      dom::native::key(arg, "", false);
      return next();
    }
    if (what == "shot") {
#if defined(SDL_PLATFORM_ANDROID)
      // (adb takes the screen: the line says when, the pause gives it the time)
      if (phase_ == 0) {
        std::printf("fahrsim-sdl: script: shot %s\n", arg.c_str());
        phase_ = 1;
      }
      return waited > 6000 ? next() : -1;
#else
      if (waited < 600) return -1;   // (a few pictures: what changed is painted)
      const std::string path = dir_ + arg + ".png";
      std::printf("fahrsim-sdl: script: %s %s\n", sdl::screenshot(path) ? "wrote" : "could not write", path.c_str());
      return next();
#endif
    }
    if (what == "tapat" || what == "tapground") {
      // (2.5, lane d – G5: a finger on the 3D view: at X,Y per cent of the window, or on the ground M metres ahead of
      //  the vehicle – away from the camera – where the camera of the moment shows it)
      if (phase_ == 0) {
        double x = -1, y = -1;
        if (what == "tapat") {
          double px = 50, py = 50;
          std::sscanf(arg.c_str(), "%lf,%lf", &px, &py);
          x = plat::innerWidth() * px / 100;
          y = plat::innerHeight() * py / 100;
        } else if (game.vehicle && game.app.camera) {
          double at[3];
          game.vehicle->getModelPosition(at);
          const Vector3& eye = game.app.camera->position;
          const double dx = at[0] - eye.x, dz = at[2] - eye.z, d = std::hypot(dx, dz);
          if (d > 0.1) {
            const double ahead = std::atof(arg.c_str());
            Vector3 p(at[0] + dx / d * ahead, at[1], at[2] + dz / d * ahead);
            game.app.camera->updateMatrixWorld(true);
            p.project(*game.app.camera);
            if (p.z < 1 && std::abs(p.x) < 1 && std::abs(p.y) < 1) {
              x = (p.x + 1) / 2 * plat::innerWidth();
              y = (1 - p.y) / 2 * plat::innerHeight();
            }
          }
        }
        if (x < 0) return waited > 60000 ? fail("no place to tap") : -1;
        x_ = x;
        y_ = y;
        std::printf("fahrsim-sdl: script: a finger at %.0f, %.0f\n", x, y);
        // (down and up at once: a tap on the 3D view is short – a slow picture between would make it a hold)
        sdl::touch("down", x, y);
        sdl::touch("up", x, y);
        phase_ = 2;
        return -1;
      }
      return waited > 400 ? next() : -1;
    }
    if (what == "tap") {
      if (phase_ == 0) {
        double x, y;
        int h;
        if (!pageview::find(sel, text, x, y, h)) return waited > 60000 ? fail("nothing to tap") : -1;
        x_ = x;
        y_ = y;
        std::printf("fahrsim-sdl: script: tap %s at %.0f, %.0f\n", sel.c_str(), x, y);
        // (2.5: down and up at once – on a slow machine a picture between them can take seconds, and a screen drawn
        //  anew meanwhile (the world editor's after each change) takes the element away from under the finger)
        sdl::touch("down", x, y);
        sdl::touch("up", x, y);
        phase_ = 2;
        return -1;
      }
      return waited > 400 ? next() : -1;
    }
    return fail("what is " + what + "?");
  }

 private:
  std::vector<std::string> steps_;
  std::string dir_;
  size_t at_ = 0;
  double since_ = -1;
  int phase_ = 0;
  double x_ = 0, y_ = 0;
  bool said_ = false;
};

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
  if (char* pref = SDL_GetPrefPath("MaurerAnton", "fahrsim2")) {
    plat::native::keepLocalStorage(std::string(pref) + "localStorage.txt");
    // (2.3, editor B4: the large files – imported models and pictures – beside it)
    plat::native::keepBlobs(std::string(pref) + "blobs");
    SDL_free(pref);
  }
  // (2.3, editor B4; 2.5, G5: files chosen, saved and shared through the system's dialogs and share sheet – sdl_files.cpp)
  sdl::installFiles();
  // 3.0.2: native GPS geolocation provider (Android LocationManager + runtime permission prompt)
  sdl::installGeolocation();
  // 3.0.3: native 3D IMU / accelerometer / gyroscope provider (Android NDK ASensorManager)
  sdl::installImu();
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
      UiScript run(script, shot);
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
          const int said = run.step(*game);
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
