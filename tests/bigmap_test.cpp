// LINK: ui reality i18n game sim audio world geo core platform net
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The big map of a loaded road network, as 1.7.7 has it (without the world of all regions, which
 * worldmap_test and mapview_test look at): it opens over the game with its title in the player's
 * language, draws the roads, where the car has been and the car itself, follows a finger that
 * drags it and the keys (arrows move it, + and - zoom), a tap on a road shows that place with
 * "Put the car here", the panel for planning a drive takes the places tapped and starts the
 * drive, and the ✕ asks the game to close the map.
 *
 * (Ported from the first draft's tests/bigmap_test.cpp – its checks, on today's interfaces.
 * Origin of those: tests/ui/bigmap.test.ts @ ff37c5d, v0.7.0, and src/ui/bigmap.ts.)
 *
 *   tools/t.sh bigmap_test
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/task.h"
#include "game/address.h"
#include "game/track.h"
#include "i18n/index.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/native/canvas_native.h"
#include "platform/native/dom_native.h"
#include "platform/native/maps_native.h"
#include "platform/native/native.h"
#include "platform/native/sensors_native.h"
#include "platform/plat.h"
#include "sim/timetable.h"
#include "tests/town.h"
#include "ui/bigmap.h"
#include "ui/onlinesearch.h"
#include "ui/maplayers.h"
#include "ui/transitmap.h"

using namespace fs;
using dom::El;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
  }
}

constexpr double W = 400;
constexpr double H = 600;

void settle() {
  for (int i = 0; i < 8; i++) {
    plat::native::drain();
    plat::native::runFrames();
  }
}

std::string rgb(const uint8_t* p) {
  char b[40];
  std::snprintf(b, sizeof b, "(rgb %d %d %d)", p[0], p[1], p[2]);
  return b;
}

void pointer(const El& c, const std::string& type, double x, double y) {
  dom::Event e;
  e.type = type;
  e.clientX = x;
  e.clientY = y;
  e.pointerId = 1;
  e.pointerType = "touch";
  dom::native::dispatch(c, e);
}

/** the picture on the map's canvas: RGBA, the top row first */
struct Picture {
  std::vector<uint8_t> px;
  int w = 0, h = 0;
  const uint8_t* at(int x, int y) const { return &px[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4]; }
  /** pixels brighter than the dark map's ground and land (roads, the path, the car) */
  int bright() const {
    int n = 0;
    for (size_t i = 0; i < px.size(); i += 4)
      if (px[i] > 0x40 || px[i + 1] > 0x48 || px[i + 2] > 0x50) n++;
    return n;
  }
};
Picture picture(const El& canvasEl) {
  Picture p;
  check(canvasNative::pixels(canvasEl.handle(), p.px, p.w, p.h), "the map's canvas has pixels");
  return p;
}

/**
 * Is `after` the picture `before` moved by (dx, dy) pixels?  Compared in the middle of the map
 * (the scale bar and whatever else stays in its corner aside): the share of the pixels that are the same.
 */
double sameMoved(const Picture& before, const Picture& after, int dx, int dy) {
  int same = 0, all = 0;
  for (int y = before.h / 4; y < before.h * 3 / 4; y++)
    for (int x = before.w / 4; x < before.w * 3 / 4; x++) {
      const uint8_t* a = before.at(x, y);
      const uint8_t* b = after.at(x + dx, y + dy);
      all++;
      if (a[0] == b[0] && a[1] == b[1] && a[2] == b[2]) same++;
    }
  return static_cast<double>(same) / all;
}

}  // namespace

int main() {
  plat::native::manualClock(true);
  dom::native::reset();

  // a town of 4 × 4 junctions 100 m apart (x and z from 0 to 300); the car on the second street along z, halfway
  TownOptions opt;
  Town town = makeTown(opt);
  World& world = *town.world;
  const double carX = 100, carZ = 150;
  DrivenPath path(nullptr);
  // (driven in steps of 10 m: a jump of more than 60 m is the car put somewhere else – the line breaks there)
  for (double z = 0; z <= carZ; z += 10) path.add(carX, z);

  bool closeAsked = false;
  std::vector<SpawnJson> teleported;
  std::vector<std::pair<double, double>> asked;
  std::vector<std::vector<SpawnJson>> trips;
  std::vector<bool> tripSelf;

  BigMapHost host;
  host.world = &world;
  host.net = []() -> NetIndex* { return nullptr; };
  host.lang = [] { return std::string("de"); };
  host.car = [&] { return BigMapHost::Car{carX, carZ, 0}; };
  host.path = &path;
  // the place on the nearest street of the grid
  host.spotAt = [&asked](double x, double z) -> std::optional<SpawnJson> {
    asked.emplace_back(x, z);
    const double rx = std::round(x / 100) * 100, rz = std::round(z / 100) * 100;
    if (std::min(std::fabs(x - rx), std::fabs(z - rz)) > 30) return std::nullopt;
    SpawnJson s;
    s.kind = "street";
    s.name = "Teststraße";
    if (std::fabs(x - rx) < std::fabs(z - rz)) {
      s.x = rx;
      s.z = z;
    } else {
      s.x = x;
      s.z = rz;
    }
    return s;
  };
  host.canTeleport = [] { return true; };
  host.teleport = [&teleported](const SpawnJson& s) { teleported.push_back(s); };
  host.loadAddresses = []() -> Task<AddressIndex*> { co_return nullptr; };
  host.spotOf = [](const AddressHit&) -> std::optional<SpawnJson> { return std::nullopt; };
  host.startTrip = [&](const std::vector<SpawnJson>& stops, bool self, const TourPreview*) {
    trips.push_back(stops);
    tripSelf.push_back(self);
  };
  host.planTour = [](double, std::optional<SpawnJson>, std::function<void(double)>) -> Task<std::optional<TourPreview>> { co_return std::nullopt; };
  host.roadsKnown = [] { return false; };
  host.tourPrefs = [] { return TourPrefs{}; };
  host.setTourPrefs = [](const TourPrefs&) {};
  host.tripActive = [] { return false; };
  host.endTrip = [] {};
  host.latLon = [](double x, double z) { return std::pair<double, double>(51.25 - z * 1e-5, 9.4 + x * 1e-5); };
  host.aerial = [] { return false; };
  host.setAerial = [](bool) {};
  host.close = [&closeAsked] { closeAsked = true; };

  BigMap map(host);
  check(!map.isOpen() && !dom::body().querySelector(".bigmap"), "not open at first");

  // ---- open: the overlay, its title in the player's language ----
  map.open(dom::body());
  check(map.isOpen(), "open");
  El overlay = dom::body().querySelector(".bigmap");
  check(static_cast<bool>(overlay), "the overlay is on the page");
  El title = dom::body().querySelector(".bigmap .bm-title b");
  check(title && dom::native::text(title) == "Karte", "the title says what it is, in German");
  check(title && dom::native::text(dom::body().querySelector(".bigmap .bm-title small")) == tr("mapHint", "de"), "… and how to use it (a free drive: a car can be put anywhere)");
  El c = dom::body().querySelector(".bigmap canvas");
  dom::native::setRect(c, {0, 0, W, H});
  settle();

  // ---- the picture: the roads, the path and the car ----
  // (zoomed in twice: the town – 300 m – nearly as wide as the screen)
  dom::native::key("Equal", "=");
  dom::native::key("Equal", "=");
  settle();
  const double scale = 0.22 * 1.6 * 1.6;
  Picture first = picture(c);
  check(first.w == static_cast<int>(W) && first.h == static_cast<int>(H), "the canvas is as big as the map on the screen");
  // the eight streets of the grid alone, 300 m long and at least a pixel wide, are more than 8 × 300 × scale pixels
  check(first.bright() > 8 * 300 * scale, "the roads are drawn");
  {
    // the car in the middle (where it is), in its yellow
    const uint8_t* car = first.at(static_cast<int>(W / 2), static_cast<int>(H / 2) + 2);
    check(car[0] > 0xe0 && car[1] > 0xb0 && car[2] < 0x40, "the car is drawn where it stands");
    // where it has been: in blue along the street behind it (z = 40: 110 m north of the car)
    const uint8_t* trail = first.at(static_cast<int>(W / 2), static_cast<int>(std::lround(H / 2 - 110 * scale)));
    check(trail[0] < 0x60 && trail[2] > 0xe0, "the way it has come is drawn " + rgb(trail));
    // a street of the grid it has not driven: in the colour of a small road
    const uint8_t* road = first.at(static_cast<int>(std::lround(W / 2 + 100 * scale)), static_cast<int>(std::lround(H / 2 + 100 * scale / 2)));
    // (a small street is a light grey, 213 219 224 in the day style – not the path's blue, 56 182 255)
    check(road[0] > 0x80 && std::abs(road[2] - road[0]) < 0x30, "a street not driven: grey " + rgb(road));
  }

  // ---- a finger drags the map: the picture follows it ----
  pointer(c, "pointerdown", 200, 300);
  pointer(c, "pointermove", 220, 310);
  pointer(c, "pointermove", 240, 330);
  pointer(c, "pointerup", 240, 330);
  settle();
  Picture dragged = picture(c);
  check(dragged.px != first.px, "dragged: the picture changed");
  check(sameMoved(first, dragged, 40, 30) > 0.97, "dragged: the picture moved with the finger (40, 30 px)");
  check(asked.empty(), "a drag is not a tap");

  // ---- the keys: an arrow moves the map by 90 px, + and - zoom ----
  dom::native::key("ArrowRight");
  settle();
  Picture right = picture(c);
  check(sameMoved(dragged, right, -90, 0) > 0.97, "→ moves the map 90 px");
  dom::native::key("Equal", "=");
  settle();
  Picture closer = picture(c);
  check(closer.bright() > right.bright(), "+ zooms in: the roads drawn wider");
  dom::native::key("Minus", "-");
  settle();
  Picture back = picture(c);
  check(back.px == right.px, "- zooms out again: the same picture as before");
  // (back to the car: the arrow and the finger undone)
  dom::native::key("ArrowLeft");
  pointer(c, "pointerdown", 240, 330);
  pointer(c, "pointermove", 220, 320);
  pointer(c, "pointermove", 200, 300);
  pointer(c, "pointerup", 200, 300);
  settle();
  check(picture(c).px == first.px, "moved back: the picture of the start");

  // ---- a tap on a road: that place, with "Put the car here" ----
  El bar = dom::body().querySelector(".bm-spot");
  check(bar && bar.hidden(), "no place chosen yet");
  pointer(c, "pointerdown", W / 2 + 100 * scale, H / 2 + 20 * scale);
  pointer(c, "pointerup", W / 2 + 100 * scale, H / 2 + 20 * scale);
  settle();
  check(asked.size() == 1 && std::fabs(asked[0].first - 200) < 0.5 && std::fabs(asked[0].second - 170) < 0.5, "the tap asks the game for the place on the road there (200, 170)");
  check(!bar.hidden(), "the place panel is shown");
  const std::string barText = dom::native::text(bar);
  check(barText.find("Teststraße") != std::string::npos, "… with the street's name");
  check(barText.find("51.24830, 9.40200") != std::string::npos, "… and where it is on the globe");
  El put = dom::native::find(bar, tr("mapTeleport", "de"), "button");
  check(static_cast<bool>(put), "… and \"Put the car here\"");
  if (put) put.click();
  settle();
  check(teleported.size() == 1 && teleported[0].x == 200 && teleported[0].z == 170 && teleported[0].name == "Teststraße", "Put the car here: the game puts it there");
  // a tap beside the roads: no place there (150, 150 – the middle of a block, 50 m from every street)
  pointer(c, "pointerdown", W / 2 + 50 * scale, H / 2);
  pointer(c, "pointerup", W / 2 + 50 * scale, H / 2);
  settle();
  check(dom::native::text(bar).find(tr("addressNoRoad", "de")) != std::string::npos, "a tap beside the roads: no road there");

  // ---- planning a drive: two places tapped, then off ----
  El planBox = dom::body().querySelector(".bm-plan");
  check(planBox && planBox.hidden(), "the planning panel is closed at first");
  map.plan();
  settle();
  check(!planBox.hidden() && dom::native::text(planBox).find(tr("planTitle", "de")) != std::string::npos, "plan(): the planning panel opens");
  El go = dom::native::find(planBox, tr("tripAuto", "de"), "button");
  check(go && go.disabled(), "no places yet: nothing to start");
  const auto addStop = [&](double x, double z) {
    pointer(c, "pointerdown", W / 2 + (x - carX) * scale, H / 2 + (z - carZ) * scale);
    pointer(c, "pointerup", W / 2 + (x - carX) * scale, H / 2 + (z - carZ) * scale);
    settle();
    El add = dom::native::find(bar, tr("planAdd", "de"), "button");
    check(static_cast<bool>(add), "the place panel offers to add the place to the drive");
    if (add) add.click();
    settle();
  };
  addStop(300, 100);
  addStop(0, 200);
  check(dom::native::text(planBox.querySelector("ol")).find("Teststraße") != std::string::npos && planBox.querySelectorAll("ol li").size() == 2, "two places on the list");
  go = dom::native::find(planBox, tr("tripAuto", "de"), "button");
  check(go && !go.disabled(), "… now the drive can start");
  if (go) go.click();
  settle();
  check(trips.size() == 1 && trips[0].size() == 2 && !tripSelf[0], "the car is to drive itself to the two places");
  check(trips.size() == 1 && std::hypot(trips[0][0].x - 300, trips[0][0].z - 100) < 0.5 && std::hypot(trips[0][1].x, trips[0][1].z - 200) < 0.5, "… in the order they were added" + (trips.size() == 1 && trips[0].size() == 2 ? " (" + std::to_string(trips[0][0].x) + ", " + std::to_string(trips[0][0].z) + " / " + std::to_string(trips[0][1].x) + ", " + std::to_string(trips[0][1].z) + ")" : std::string()));

  // ---- closing: the ✕ asks the game; close() takes the overlay away ----
  El x = dom::body().querySelector(".bigmap .bm-close");
  check(static_cast<bool>(x), "the ✕ of the map");
  if (x) x.click();
  check(closeAsked, "the ✕: the game is asked to close the map");
  map.close();
  check(!map.isOpen() && !dom::body().querySelector(".bigmap"), "closed: the overlay is gone");
  map.close();   // (twice: nothing happens)
  // open again: as it was (the place panel closed)
  map.open(dom::body());
  check(map.isOpen() && dom::body().querySelector(".bm-spot").hidden(), "open again");
  map.close();

  // ---- v24-fix3: a place picked for a photo (net/online.h pickOnMap) – the game's pick clears itself and
  //  closes the map while it runs (the crash from the main menu): the map calls it on a copy, so what the
  //  pick holds is still there when it goes on
  {
    // (each copy of what the pick holds says when it goes: the one that runs must not be among them)
    static std::vector<const void*> gone;
    struct Held {
      ~Held() { gone.push_back(this); }
    };
    map.open(dom::body());
    El c2 = dom::body().querySelector(".bigmap canvas");
    dom::native::setRect(c2, {0, 0, W, H});
    settle();
    int picked = 0;
    bool aliveAfterClear = false;
    extraLayers.pick = [&map, &picked, &aliveAfterClear, held = Held()](double, double) {
      const void* me = &held;
      gone.clear();
      extraLayers.pick = nullptr;  // (as the game's does: the pick that was asked goes …)
      aliveAfterClear = std::find(gone.begin(), gone.end(), me) == gone.end();
      map.close();                 // (… and the map with it)
      picked++;
    };
    pointer(c2, "pointerdown", W / 2, H / 2);
    pointer(c2, "pointerup", W / 2, H / 2);
    settle();
    check(picked == 1, "a tap hands the place to the pick");
    check(aliveAfterClear, "the pick runs on, held, after it cleared itself");
    check(!extraLayers.pick && !map.isOpen(), "the pick is done and the map closed");
    extraLayers.pick = nullptr;
  }

  // ---- v3.0.2: main-menu route planning (canTeleport false, canPlan true) and pinned shell ----
  {
    host.canTeleport = [] { return false; };
    host.canPlan = [] { return true; };
    map.open(dom::body());
    El c3 = dom::body().querySelector(".bigmap canvas");
    dom::native::setRect(c3, {0, 0, W, H});
    settle();
    El planBtn = dom::native::find(dom::body(), tr("planTitle", "de"), "button");
    check(static_cast<bool>(planBtn), "main menu map shows Plan a drive button when canPlan is true");
    if (planBtn) planBtn.click();
    settle();
    El shell = dom::body().querySelector(".bm-plan.bm-plan-shell");
    El body = dom::body().querySelector(".bm-plan-body");
    El goBar = dom::body().querySelector(".bm-plan .bm-go");
    check(static_cast<bool>(shell) && !shell.hidden(), "planning panel uses bm-plan-shell");
    check(static_cast<bool>(body) && static_cast<bool>(goBar), "planning panel separates scrollable body from pinned footer");
    map.refreshPlan();
    settle();
    check(!shell.hidden(), "refreshPlan keeps open planning panel visible");

    // ---- v3.0.3: Fullscreen expand button (GitHub issue #12), 5 tabs, and Rain Lock ----
    El expBtn = dom::body().querySelector(".bm-plan .bm-head .bm-expand");
    check(static_cast<bool>(expBtn), "Plan a drive panel has fullscreen expand button");
    if (expBtn) expBtn.click();
    settle();
    check(shell.hasClass("bm-expanded"), "clicking expand button switches Plan a drive to fullscreen (.bm-expanded)");
    dom::native::key("Escape", "Escape");
    settle();
    check(!shell.hasClass("bm-expanded"), "Escape restores fullscreen Plan a drive panel");
    const std::vector<El> tabs = dom::body().querySelectorAll(".bm-plan .bm-plan-tab");
    check(tabs.size() == 5, "Plan a drive exposes all 5 tabs (Route, Zone, Saved, GPS Nav, Settings)");
    if (tabs.size() >= 4) {
      tabs[3].click();  // GPS Nav tab
      settle();
      El rainBtn = dom::native::find(dom::body().querySelector(".bm-plan"), tr("rainLock.activate", "de"), "button");
      check(static_cast<bool>(rainBtn), "GPS Nav tab exposes Rain / Touch Lock button");
      if (rainBtn) {
        rainBtn.click();
        settle();
        El rainOverlay = dom::body().querySelector(".bm-rain-lock");
        check(rainOverlay && !rainOverlay.hidden(), "Rain Lock shield activates over the screen");
        // Double Escape unlocks Rain Lock
        dom::native::key("Escape", "Escape");
        dom::native::key("Escape", "Escape");
        settle();
        check(rainOverlay.hidden(), "double Escape unlocks Rain Lock cleanly");
      }
    }
    // ---- v3.0.4: Nominatim administrative boundary parser, vertical mode, panel scale, GPS permission button ----
    {
      // 1. Nominatim GeoJSON Polygon & MultiPolygon parsing + prioritization
      const std::string nomJson = R"([
        {"name":"Baunatal Road","display_name":"Baunatal Road, Hessen","class":"highway","type":"residential","lat":"51.25","lon":"9.41","geojson":{"type":"LineString","coordinates":[[9.40,51.25],[9.42,51.25]]}},
        {"name":"Baunatal","display_name":"Baunatal, Landkreis Kassel, Hessen, Deutschland","class":"boundary","type":"administrative","addresstype":"municipality","lat":"51.257","lon":"9.416","geojson":{"type":"Polygon","coordinates":[[[9.38,51.23],[9.45,51.23],[9.45,51.28],[9.38,51.28],[9.38,51.23]]]}}
      ])";
      const std::vector<AdminBoundaryHit> hits = parseNominatimBoundaries(nomJson);
      check(hits.size() == 1 && hits[0].name == "Baunatal" && hits[0].adminType == "municipality",
            "parseNominatimBoundaries extracts administrative polygon and skips non-polygon hits");
      if (!hits.empty()) {
        const PlanZone z = zoneFromAdminBoundary(hits[0], [](double lat, double lon) {
          return std::pair<double, double>{(lon - 9.4) * 70000.0, (51.25 - lat) * 111000.0};
        });
        check(z.valid() && z.kind == "polygon" && z.areaSqKm > 10.0 && z.boundarySource == "osm",
              "zoneFromAdminBoundary builds valid world-coordinate city boundary polygon");
      }

      // 2. Forced vertical mode in header & interface scaling buttons moved to bottom-right (.bm-go .bm-scale-corner)
      El zoomIn = dom::body().querySelector(".bm-plan .bm-go .bm-scale-corner .bm-zoom-in");
      El zoomOut = dom::body().querySelector(".bm-plan .bm-go .bm-scale-corner .bm-zoom-out");
      El zoomVal = dom::body().querySelector(".bm-plan .bm-go .bm-scale-corner .bm-zoom-val");
      El vertBtn = dom::body().querySelector(".bm-plan .bm-head .bm-portrait-btn");
      check(static_cast<bool>(zoomIn) && static_cast<bool>(zoomOut) && static_cast<bool>(zoomVal) && static_cast<bool>(vertBtn),
            "Plan a drive exposes scale (- / % / +) in bottom-right corner and forced vertical mode in header");
      if (zoomIn) zoomIn.click();
      settle();
      El zoomValAfter = dom::body().querySelector(".bm-plan .bm-go .bm-scale-corner .bm-zoom-val");
      check(zoomValAfter && zoomValAfter.textContent() == "110%", "clicking + scales Plan a drive panel to 110%");
      check(shell.style("font-size") == "15.40px", "panel font-size updates proportionally to 110% scale");
      if (zoomValAfter) zoomValAfter.click();
      settle();
      El zoomValReset = dom::body().querySelector(".bm-plan .bm-go .bm-scale-corner .bm-zoom-val");
      check(zoomValReset && zoomValReset.textContent() == "100%", "clicking scale badge resets panel to 100%");

      El vertBtnNow = dom::body().querySelector(".bm-plan .bm-head .bm-portrait-btn");
      if (vertBtnNow) vertBtnNow.click();
      settle();
      check(shell.hasClass("bm-portrait"), "vertical mode button enables .bm-portrait on Plan a drive panel");
      check(plat::native::lastRequestedOrientation() == "portrait", "vertical mode requests portrait screen orientation");
      El vertBtnBack = dom::body().querySelector(".bm-plan .bm-head .bm-portrait-btn");
      if (vertBtnBack) vertBtnBack.click();
      settle();
      check(!shell.hasClass("bm-portrait"), "clicking vertical mode button again restores normal layout");
      check(plat::native::lastRequestedOrientation() == "auto", "turning off vertical mode restores free auto orientation");

      // 2b. Optional transparent panel background toggle
      El alphaBtn = dom::body().querySelector(".bm-plan .bm-head .bm-alpha-btn");
      check(static_cast<bool>(alphaBtn), "Plan a drive header exposes optional background transparency toggle");
      if (alphaBtn) alphaBtn.click();
      settle();
      check(shell.hasClass("bm-transparent"), "clicking transparency toggle enables .bm-transparent on panel");
      check(shell.style("background-color").find("rgba(") == 0, "transparent mode sets translucent rgba background-color");
      El alphaBtnOff = dom::body().querySelector(".bm-plan .bm-head .bm-alpha-btn");
      if (alphaBtnOff) alphaBtnOff.click();
      settle();
      check(!shell.hasClass("bm-transparent"), "clicking transparency toggle again restores solid panel background");
      check(shell.style("background-color").empty(), "solid mode clears inline rgba background-color");

      // 3. Zone tab -> City boundary shape chip
      const std::vector<El> tabs4 = dom::body().querySelectorAll(".bm-plan .bm-plan-tab");
      if (tabs4.size() >= 2) {
        tabs4[1].click();  // Zone tab
        settle();
        El cityChip = dom::native::find(dom::body().querySelector(".bm-plan"), tr("zone.shapeCity", "de"), "button");
        check(static_cast<bool>(cityChip), "Zone tab exposes City boundary selector chip");
        if (cityChip) {
          cityChip.click();
          settle();
          El findBtn = dom::native::find(dom::body().querySelector(".bm-plan"), tr("zone.findCityBtn", "de"), "button");
          check(static_cast<bool>(findBtn), "City boundary mode shows Find boundary search button");
        }
      }

      // 4. GPS Nav tab -> one-tap GPS permission request button + smart Go Home button
      map.close();
      plat::native::clearGeolocation();
      plat::native::setGeolocationPermission("prompt", "granted");
      int retryCalls = 0;
      int homeRouteCalls = 0;
      int navRouteUpdates = 0;
      LiveNavState mockGps;
      mockGps.active = true;
      mockGps.errorCode = 1;
      BigMapHost gpsHost = host;
      gpsHost.gpsNavState = [&] { return mockGps; };
      gpsHost.retryGpsNav = [&] {
        retryCalls++;
        mockGps.errorCode = 0;
      };
      gpsHost.updateGpsNavRoute = [&](const std::vector<double>&, const std::string&, int) { navRouteUpdates++; };
      gpsHost.setCountUnique = [&](bool on) { mockGps.countingUnique = on; };
      gpsHost.planHomeRoute = [&](HomeRouteRequest req) -> Task<std::optional<HomeRouteResult>> {
        homeRouteCalls++;
        HomeRouteResult hr;
        hr.route.metres = 1250.0;
        hr.route.fresh = 1100.0;
        hr.route.estSeconds = 250.0;
        hr.route.safeShare = 0.94;
        hr.route.line = {req.from.x, req.from.z, req.home.x, req.home.z};
        hr.uniqueShare = 0.88;
        hr.detourRatio = 1.12;
        co_return hr;
      };
      BigMap gpsMap(gpsHost);
      gpsMap.open(dom::body());
      El c4 = dom::body().querySelector(".bigmap canvas");
      dom::native::setRect(c4, {0, 0, W, H});
      gpsMap.plan();
      settle();
      const std::vector<El> tabsGps = dom::body().querySelectorAll(".bm-plan .bm-plan-tab");
      if (tabsGps.size() >= 4) {
        tabsGps[3].click();  // GPS Nav tab
        settle();
        El permCard = dom::body().querySelector(".bm-plan .bm-perm-card");
        El permBtn = dom::body().querySelector(".bm-plan .bm-gps-perm-btn");
        check(static_cast<bool>(permCard) && static_cast<bool>(permBtn),
              "GPS Nav tab shows permission card and grant button when GPS permission is not granted");
        if (permBtn) {
          permBtn.click();
          settle();
          check(plat::native::geoPermissionRequests() == 1, "clicking GPS permission button triggers platform requestPermission()");
          check(retryCalls == 1, "granting GPS permission immediately retries active navigator sensors");
          El permCardAfter = dom::body().querySelector(".bm-plan .bm-perm-card");
          check(!static_cast<bool>(permCardAfter), "permission prompt card disappears once GPS permission is granted");
        }
        // Set Home from address picker / current location & press Home button to route home
        El homeAddrIn = dom::body().querySelector(".bm-plan .bm-home-addr input");
        check(static_cast<bool>(homeAddrIn), "GPS Nav tab exposes address search input for setting Home");
        El useHereBtn = dom::native::find(dom::body().querySelector(".bm-plan"), tr("home.useHere", "de"), "button");
        check(static_cast<bool>(useHereBtn), "GPS Nav tab exposes Use current location as Home button");
        if (useHereBtn) useHereBtn.click();
        settle();
        El goHomeBtn = dom::body().querySelector(".bm-plan .bm-go-home-btn");
        check(static_cast<bool>(goHomeBtn), "GPS Nav tab exposes Go Home button");
        if (goHomeBtn) goHomeBtn.click();
        settle();
        check(homeRouteCalls == 1 && navRouteUpdates == 1,
              "clicking Go Home computes a home route and updates active GPS navigation seamlessly");

        // Pause & resume counting further driving toward unique streets
        El cntToggle = dom::body().querySelector(".bm-plan .bm-count-toggle-btn");
        El cntFoot = dom::body().querySelector(".bm-plan .bm-count-toggle-foot");
        check(static_cast<bool>(cntToggle) && static_cast<bool>(cntFoot),
              "GPS Nav tab exposes Don't count further trip toggle in panel and active footer");
        if (cntToggle) cntToggle.click();
        settle();
        check(!loadPlannerSettings().countUniqueStreets && !loadGpsConfig().countForUnique,
              "clicking Don't count further persists paused unique-street counting");
        El cntResume = dom::body().querySelector(".bm-plan .bm-count-toggle-btn");
        if (cntResume) cntResume.click();
        settle();
        check(loadPlannerSettings().countUniqueStreets && loadGpsConfig().countForUnique,
              "clicking Resume counting re-enables unique-street counting");

        // 3.0.6: Adaptive Pace HUD banner (unreachable pace -> one-tap smart route adjustment)
        int paceAdaptCalls = 0;
        int paceNoted = 0;
        mockGps.paceActive = true;
        mockGps.paceStatus = "unreachable";
        mockGps.paceTargetSec = 9000.0;
        mockGps.paceDeltaSec = -840.0;
        mockGps.projectedTotalSec = 9840.0;
        mockGps.requiredKmh = 28.5;
        mockGps.expectedPaceKmh = 22.1;
        mockGps.remainClimbM = 180.0;
        mockGps.remainDescentM = 140.0;
        mockGps.paceAdjustRecommended = true;
        gpsHost.adaptRouteForPace = [&](PaceAdjustRequest) -> Task<std::optional<PaceAdjustResult>> {
          paceAdaptCalls++;
          PaceAdjustResult r;
          r.predictedSec = 4200.0;
          r.savedSec = 900.0;
          r.fitsBudget = true;
          r.route.line = {0.0, 0.0, 200.0, 0.0, 400.0, 0.0};
          r.route.metres = 400.0;
          r.route.estSeconds = 4200.0;
          co_return r;
        };
        gpsHost.notePaceAdjusted = [&](double) { paceNoted++; };
        gpsMap.close();
        BigMap paceMap(gpsHost);
        paceMap.open(dom::body());
        El cp = dom::body().querySelector(".bigmap canvas");
        dom::native::setRect(cp, {0, 0, W, H});
        paceMap.plan();
        settle();
        const std::vector<El> pTabs = dom::body().querySelectorAll(".bm-plan .bm-plan-tab");
        if (pTabs.size() >= 4) pTabs[3].click();
        settle();
        El paceCard = dom::body().querySelector(".bm-plan .bm-pace-card.unreachable");
        El paceAdjBtn = dom::body().querySelector(".bm-plan .bm-pace-adjust-btn");
        check(static_cast<bool>(paceCard) && static_cast<bool>(paceAdjBtn),
              "GPS Nav HUD displays unreachable pace alert card and smart route adjustment button");
        if (paceAdjBtn) paceAdjBtn.click();
        settle();
        check(paceAdaptCalls == 1 && paceNoted == 1,
              "clicking Smart adjust route invokes host.adaptRouteForPace and updates live navigator");

        // 3.0.6: Scale controls moved to bottom-right (.bm-go .bm-scale-corner), live replan section,
        //        full-screen Live Navigator map overlay, and specific road blacklist button
        check(static_cast<bool>(dom::body().querySelector(".bm-plan .bm-go .bm-scale-corner .bm-zoom-in")) &&
                  static_cast<bool>(dom::body().querySelector(".bm-plan .bm-go .bm-scale-corner .bm-zoom-out")),
              "interface scale controls are placed in the bottom-right footer (.bm-go .bm-scale-corner)");
        check(static_cast<bool>(dom::body().querySelector(".bm-plan .bm-live-replan .bm-live-replan-btn")),
              "GPS Nav tab exposes mid-navigation Replan on the go controls");
        El openNavMapBtn = dom::body().querySelector(".bm-plan .bm-open-nav-map-btn");
        check(static_cast<bool>(openNavMapBtn), "GPS Nav tab exposes 1-tap Open navigator map button");
        if (openNavMapBtn) openNavMapBtn.click();
        settle();
        El navTop = dom::body().querySelector(".bigmap .bm-nav-top");
        El navDock = dom::body().querySelector(".bigmap .bm-nav-dock");
        El navFab = dom::body().querySelector(".bigmap .bm-nav-fab");
        El navSpeedo = dom::body().querySelector(".bigmap .bm-nav-speedo");
        check(static_cast<bool>(navTop) && !navTop.hidden() && static_cast<bool>(navDock) && !navDock.hidden() &&
                  static_cast<bool>(navFab) && !navFab.hidden() && static_cast<bool>(navSpeedo) && !navSpeedo.hidden(),
              "opening live navigator view hides planner panel and shows full-screen map HUD, FABs, speedometer, and bottom dock");
        // Verify 2.5D / Heading-up / North-up camera mode toggle + Day/Night theme toggle + Voice toggle on Live Navigator
        El camBtn = dom::body().querySelector(".bigmap .bm-nav-cam-btn");
        El themeBtn = dom::body().querySelector(".bigmap .bm-nav-theme-btn");
        El voiceBtn = dom::body().querySelector(".bigmap .bm-nav-voice-btn");
        El bigMapRoot = dom::body().querySelector(".bigmap");
        check(static_cast<bool>(camBtn) && camBtn.textContent() == "2.5D" &&
                  static_cast<bool>(bigMapRoot) && bigMapRoot.hasClass("bm-nav-25d") &&
                  static_cast<bool>(themeBtn) && static_cast<bool>(voiceBtn),
              "live navigator starts in 2.5D perspective with camera, day/night theme, and voice FABs");
        if (camBtn) camBtn.click();
        settle();
        El camBtn2 = dom::body().querySelector(".bigmap .bm-nav-cam-btn");
        check(static_cast<bool>(camBtn2) && camBtn2.textContent() == "2D" && !bigMapRoot.hasClass("bm-nav-25d"),
              "tapping camera FAB switches from 2.5D to 2D view");
        El northFab1 = dom::body().querySelector(".bigmap .bm-nav-north-btn");
        check(static_cast<bool>(northFab1) && northFab1.textContent() == "N↑" && !northFab1.hasClass("on"),
              "dedicated North-Up FAB starts in Heading-Up mode");
        if (northFab1) northFab1.click();
        settle();
        El northFab2 = dom::body().querySelector(".bigmap .bm-nav-north-btn");
        check(static_cast<bool>(northFab2) && northFab2.hasClass("on"),
              "tapping dedicated North-Up FAB aligns map to North");
        if (themeBtn) {
          const bool wasLight = bigMapRoot.hasClass("bm-light");
          dom::body().querySelector(".bigmap .bm-nav-theme-btn").click();
          settle();
          check(bigMapRoot.hasClass("bm-light") != wasLight,
                "tapping day/night FAB toggles light/dark navigator theme live");
        }
        El navReplanToggle = dom::body().querySelector(".bigmap .bm-nav-replan-toggle");
        if (navReplanToggle) navReplanToggle.click();
        settle();
        El navReplanBox = dom::body().querySelector(".bigmap .bm-nav-replan");
        check(static_cast<bool>(navReplanBox) && !navReplanBox.hidden(),
              "live navigator dock toggles mid-navigation hill/style replan drawer right over the map");
        paceMap.close();
      }

      // 5. Duration-based tour planning & fast E-Bike mode (Route tab + Zone tab total duration)
      {
        double plannedMetres = 0.0;
        MultiDayRequest capturedMultiReq;
        bool multiCalled = false;
        BigMapHost durHost = host;
        durHost.planTour = [&](double metres, std::optional<SpawnJson>, std::function<void(double)>) -> Task<std::optional<TourPreview>> {
          plannedMetres = metres;
          co_return std::nullopt;
        };
        durHost.planMultiDay = [&](MultiDayRequest req, std::function<void(double)>) -> Task<std::optional<SavedPlan>> {
          capturedMultiReq = req;
          multiCalled = true;
          co_return std::nullopt;
        };
        gpsMap.close();
        BigMap durMap(durHost);
        durMap.open(dom::body());
        El c5 = dom::body().querySelector(".bigmap canvas");
        dom::native::setRect(c5, {0, 0, W, H});
        durMap.plan();
        settle();

        El ebChip = dom::native::find(dom::body().querySelector(".bm-plan"), tr("planTransport.ebike", "de"), "button");
        check(static_cast<bool>(ebChip), "Route tab exposes fast E-Bike transport mode chip");
        if (ebChip) ebChip.click();
        settle();
        El spd35 = dom::native::find(dom::body().querySelector(".bm-plan"), "35 km/h", "button");
        check(static_cast<bool>(spd35), "selecting E-Bike reveals quick cruise speed chips (e.g. 35 km/h)");
        if (spd35) spd35.click();
        settle();
        El byTime = dom::body().querySelector(".bm-plan .bm-tour-time-btn");
        check(static_cast<bool>(byTime), "Route tab exposes By duration tour toggle");
        if (byTime) byTime.click();
        settle();
        auto findExactBtn = [](const El& root, const std::string& label) -> El {
          for (const El& b : root.querySelectorAll("button")) {
            if (b.textContent() == label) return b;
          }
          return El();
        };
        El chip25h = findExactBtn(dom::body().querySelector(".bm-plan"), "2.5 h");
        check(static_cast<bool>(chip25h), "duration mode exposes 2.5 h preset chip");
        if (chip25h) chip25h.click();
        settle();
        El estLbl = dom::body().querySelector(".bm-plan .bm-tour-est");
        check(static_cast<bool>(estLbl), "duration mode shows live distance estimate at chosen speed");
        El planTourBtn = dom::native::find(dom::body().querySelector(".bm-plan"), tr("tourPlan", "de"), "button");
        if (planTourBtn) planTourBtn.click();
        settle();
        const double expectedM = durationHoursToTargetMetres(2.5, "ebike", 35.0, 0.0);
        check(std::fabs(plannedMetres - expectedM) < 10.0,
              "planning a 2.5 h fast ebike tour passes duration-derived target metres to host.planTour");

        // Switch to Zone tab -> Total duration split mode, Fog-of-War toggle, Draw polygon & Chill 2.5h preset
        const std::vector<El> zTabs = dom::body().querySelectorAll(".bm-plan .bm-plan-tab");
        if (zTabs.size() >= 2) {
          zTabs[1].click();
          settle();
          El chillPreset = dom::body().querySelector(".bm-plan .bm-chill-preset-btn");
          El covBtn = dom::body().querySelector(".bm-plan .bm-coverage-btn");
          El drawPolyBtn = dom::body().querySelector(".bm-plan .bm-draw-poly-btn");
          El avoidAddBtn = dom::body().querySelector(".bm-plan .bm-avoid-add-btn");
          check(static_cast<bool>(chillPreset) && static_cast<bool>(covBtn) &&
                    static_cast<bool>(drawPolyBtn) && static_cast<bool>(avoidAddBtn),
                "Zone tab exposes Chill 2.5h preset, Fog-of-War coverage toggle, Draw polygon, and Avoid blacklist");
          El totDurChip = dom::native::find(dom::body().querySelector(".bm-plan"), tr("zone.splitByTotalHours", "de"), "button");
          check(static_cast<bool>(totDurChip), "Zone tab exposes Total duration split mode");
          if (totDurChip) totDurChip.click();
          settle();
          El z25h = findExactBtn(dom::body().querySelector(".bm-plan"), "2.5 h");
          if (z25h) z25h.click();
          settle();
          El genBtn = dom::native::find(dom::body().querySelector(".bm-plan"), tr("zone.generateBtn", "de"), "button");
          if (genBtn) genBtn.click();
          settle();
          check(multiCalled && capturedMultiReq.transport == "ebike" &&
                    capturedMultiReq.splitMode == "totalHours" &&
                    std::fabs(capturedMultiReq.totalTargetHours - 2.5) < 1e-6 &&
                    std::fabs(capturedMultiReq.ebikeSpeedKmh - 35.0) < 1e-6,
                "Zone tab submits ebike + splitMode=totalHours + 2.5 h + 35 km/h in MultiDayRequest");
          // Now tap the one-click Chill 2.5h @ 25 km/h preset and verify it configures chillFirst + 25 km/h + 2.5h budget
          El chillTap = dom::body().querySelector(".bm-plan .bm-chill-preset-btn");
          if (chillTap) chillTap.click();
          settle();
          const PlannerSettings chillCfg = loadPlannerSettings();
          check(chillCfg.rideProfile == "chillFirst" &&
                    std::fabs(chillCfg.ebikeSpeedKmh - 25.0) < 1e-6 &&
                    std::fabs(chillCfg.tripTimeBudgetHours - 2.5) < 1e-6,
                "clicking Chill 2.5h preset configures chillFirst + 25 km/h + 2.5 h full-trip budget");
        }
        // Saved tab -> GPX driven track import + full JSON backup export/import buttons
        const std::vector<El> sTabs = dom::body().querySelectorAll(".bm-plan .bm-plan-tab");
        if (sTabs.size() >= 3) {
          sTabs[2].click();
          settle();
          check(static_cast<bool>(dom::body().querySelector(".bm-plan .bm-import-gpx-track-btn")) &&
                    static_cast<bool>(dom::body().querySelector(".bm-plan .bm-backup-export-btn")) &&
                    static_cast<bool>(dom::body().querySelector(".bm-plan .bm-backup-import-btn")),
                "Saved tab exposes Import GPX as driven track and JSON backup export/restore buttons");
        }
        durMap.close();
      }
      // 6. 3.0.7: Portrait viewport, 2D & 2.5D schematic map buildings, and exact map pin placement by default in Navigator mode
      {
        Footprints fp;
        const std::vector<float> bPts = {
            // Building 1: 40x30 m block near (120, 120)
            100.0f, 105.0f, 140.0f, 105.0f, 140.0f, 135.0f, 100.0f, 135.0f,
            // Building 2: 35x35 m tower near (180, 180)
            162.0f, 162.0f, 198.0f, 162.0f, 198.0f, 198.0f, 162.0f, 198.0f,
        };
        const std::vector<uint16_t> bCnt = {4, 4};
        const std::vector<float> bHeights = {12.0f, 26.0f};
        fp.set("tile_0_0", &bPts, &bCnt, &bHeights);

        FarGround fg;
        fg.minX = 0;
        fg.minZ = 0;
        fg.cell = 100;
        fg.w = 5;
        fg.h = 5;
        fg.heights.assign(25, 0);
        fg.cover.assign(25, 0);
        fg.buildings = std::vector<uint8_t>(25, 20);

        LiveNavState navSt;
        navSt.active = true;
        navSt.hasFix = true;
        navSt.hasHeading = true;
        navSt.x = carX;
        navSt.z = carZ;
        navSt.headingDeg = 0.0;
        std::vector<double> activeNavLine = {carX, carZ, 300.0, 150.0};
        std::vector<double> startedNavLine;
        SpawnJson routedGoal;
        bool navStarted = false;

        BigMapHost h307 = host;
        h307.buildings = [&] { return &fp; };
        h307.farGround = [&] { return &fg; };
        h307.gpsNavState = [&] { return navSt; };
        h307.gpsActiveRouteLine = [&] { return activeNavLine; };
        h307.planHomeRoute = [&](HomeRouteRequest req) -> Task<std::optional<HomeRouteResult>> {
          routedGoal = req.home;
          HomeRouteResult r;
          r.route.line = {req.from.x, req.from.z, req.home.x, req.home.z};
          r.route.metres = std::hypot(req.home.x - req.from.x, req.home.z - req.from.z);
          r.route.estSeconds = 60.0;
          co_return r;
        };
        h307.updateGpsNavRoute = [&](const std::vector<double>& line, const std::string&, int) {
          activeNavLine = line;
          startedNavLine = line;
          navStarted = true;
        };
        h307.startGpsNav = [&](const std::vector<double>& line, const std::string&, const std::string&, const std::string&, int) {
          activeNavLine = line;
          startedNavLine = line;
          navStarted = true;
          return true;
        };

        // Ensure default building layer is enabled & exactMapPin is enabled
        LayerFlags lf = loadLayers();
        lf.buildings = true;
        saveLayers(lf);
        PlannerSettings p307 = loadPlannerSettings();
        p307.exactMapPin = true;
        p307.home.hasHome = false;
        savePlannerSettings(p307);

        BigMap m307(h307);
        m307.open(dom::body());
        El c6 = dom::body().querySelector(".bigmap canvas");
        // Test portrait viewport dimensions (typical Android phone portrait 390x844)
        const double PW = 390.0, PH = 844.0;
        dom::native::setRect(c6, {0, 0, PW, PH});
        settle();
        // Zoom in so 2D buildings render prominently
        dom::native::key("Equal", "=");
        dom::native::key("Equal", "=");
        settle();
        const auto pic2dWithBldg = picture(c6);

        // Toggle Buildings layer off via layers panel and confirm visible pixel change in 2D
        El layBtn = dom::native::find(dom::body().querySelector(".bigmap"), tr("mapLayers", "de"), "button");
        if (layBtn) layBtn.click();
        settle();
        El bldgToggle;
        for (const El& lbl : dom::body().querySelectorAll(".bigmap .bm-layers label")) {
          if (dom::native::text(lbl).find(tr("layerBuildings", "de")) != std::string::npos) {
            bldgToggle = lbl.querySelector("input");
            break;
          }
        }
        check(static_cast<bool>(bldgToggle) && bldgToggle.checked(), "Layers menu exposes Buildings toggle enabled by default");
        if (bldgToggle) {
          bldgToggle.checked(false);
          dom::Event ch;
          ch.type = "change";
          dom::native::dispatch(bldgToggle, ch);
        }
        settle();
        const auto pic2dNoBldg = picture(c6);
        check(pic2dWithBldg.px != pic2dNoBldg.px, "2D schematic map visibly renders building footprints when Buildings layer is enabled");
        if (bldgToggle) {
          bldgToggle.checked(true);
          dom::Event ch;
          ch.type = "change";
          dom::native::dispatch(bldgToggle, ch);
        }
        settle();

        // Enter Live Navigator 2.5D mode and verify 2.5D extruded buildings render visibly
        El openNav = dom::body().querySelector(".bigmap .bm-open-nav-btn");
        if (openNav) openNav.click();
        settle();
        El root307 = dom::body().querySelector(".bigmap");
        check(root307 && root307.hasClass("bm-nav-mode") && root307.hasClass("bm-nav-25d"),
              "3.0.7 portrait Live Navigator enters 2.5D mode cleanly");
        const auto pic25dWithBldg = picture(c6);
        lf = loadLayers();
        lf.buildings = false;
        saveLayers(lf);
        // Reopen with buildings off to compare 2.5D pixels cleanly
        m307.close();
        BigMap m307NoBldg(h307);
        m307NoBldg.open(dom::body());
        El c7 = dom::body().querySelector(".bigmap canvas");
        dom::native::setRect(c7, {0, 0, PW, PH});
        settle();
        dom::native::key("Equal", "=");
        dom::native::key("Equal", "=");
        settle();
        El openNav2 = dom::body().querySelector(".bigmap .bm-open-nav-btn");
        if (openNav2) openNav2.click();
        settle();
        const auto pic25dNoBldg = picture(c7);
        check(pic25dWithBldg.px != pic25dNoBldg.px, "2.5D Live Navigator visibly renders extruded buildings when enabled");
        m307NoBldg.close();

        // Re-enable buildings layer & test exact off-road map pin placement in Navigator mode
        lf.buildings = true;
        saveLayers(lf);
        BigMap mPin(h307);
        mPin.open(dom::body());
        El c8 = dom::body().querySelector(".bigmap canvas");
        dom::native::setRect(c8, {0, 0, W, H});
        settle();
        // Enter Live Navigator mode, switch camera to North-Up (simple screen->world at center) and tap off-road (150, 150)
        El openNav3 = dom::body().querySelector(".bigmap .bm-open-nav-btn");
        if (openNav3) openNav3.click();
        settle();
        El camBtn = dom::body().querySelector(".bigmap .bm-nav-cam-btn");
        if (camBtn) camBtn.click();  // 2.5D -> 2D
        settle();
        El northBtn = dom::body().querySelector(".bigmap .bm-nav-north-btn");
        check(static_cast<bool>(northBtn), "3.0.8 Live Navigator exposes a dedicated separate North-Up button");
        if (northBtn) northBtn.click();  // Heading-Up -> North-Up
        settle();
        // Center is (carX=100, carZ=150), scale=0.88 -> tap 50 m east = (150, 150) where host.spotAt returns nullopt!
        const double tapX = W * 0.5 + 50.0 * 0.88;
        const double tapY = H * 0.5;
        pointer(c8, "pointerdown", tapX, tapY);
        pointer(c8, "pointerup", tapX, tapY);
        settle();
        El spotCard = dom::body().querySelector(".bigmap .bm-spot");
        check(spotCard && !spotCard.hidden(), "tapping off-road in Navigator mode opens the spot card");
        check(dom::native::text(spotCard).find(tr("addressNoRoad", "de")) == std::string::npos,
              "exact map pin mode accepts off-road points without failing with addressNoRoad");
        El setHomeBtn = dom::body().querySelector(".bigmap .bm-spot .bm-spot-home-btn");
        El navHereBtn = dom::body().querySelector(".bigmap .bm-spot .bm-spot-nav-btn");
        check(static_cast<bool>(setHomeBtn) && static_cast<bool>(navHereBtn),
              "Navigator exact pin card exposes Navigate here and Set as Home buttons");
        if (setHomeBtn) setHomeBtn.click();
        settle();
        const PlannerSettings afterHome = loadPlannerSettings();
        check(afterHome.home.hasHome && std::hypot(afterHome.home.spot.x - 150.0, afterHome.home.spot.z - 150.0) < 2.0,
              "Set as Home from exact off-road pin saves exact coordinates (150, 150) without road snapping");

        // Tap off-road again and click Navigate here -> routes to exact (150, 150)
        pointer(c8, "pointerdown", tapX, tapY);
        pointer(c8, "pointerup", tapX, tapY);
        settle();
        El navHereBtn2 = dom::body().querySelector(".bigmap .bm-spot .bm-spot-nav-btn");
        if (navHereBtn2) navHereBtn2.click();
        settle();
        check(navStarted && std::hypot(routedGoal.x - 150.0, routedGoal.z - 150.0) < 2.0 &&
                  startedNavLine.size() >= 4 &&
                  std::hypot(startedNavLine[startedNavLine.size() - 2] - 150.0, startedNavLine.back() - 150.0) < 2.0,
              "Navigate here routes directly to the exact tapped off-road coordinates");
        mPin.close();

        // 7. 3.0.8: 2.5D stays active when panning + toast, separate North-Up button, draggable speedo,
        //           Start test route button, and blank 0x0 initial canvas auto-redraw recovery
        {
          bool testNavCalled = false;
          std::vector<double> testNavLine;
          LiveNavState simState;
          simState.active = false;
          BigMapHost h308 = h307;
          h308.gpsNavState = [&]() -> LiveNavState { return simState; };
          h308.gpsActiveRouteLine = [&]() -> std::vector<double> { return testNavLine; };
          h308.startTestNav = [&](const std::vector<double>& line, const std::string&, const std::string&) -> bool {
            testNavCalled = true;
            testNavLine = line;
            simState.active = true;
            simState.simulating = true;
            simState.hasFix = true;
            simState.x = line.size() >= 2 ? line[0] : 100.0;
            simState.z = line.size() >= 2 ? line[1] : 150.0;
            simState.speedKmh = 38.0;
            simState.hasHeading = true;
            simState.headingDeg = 90.0;
            simState.routeTotalM = 720.0;
            simState.distanceLeftM = 720.0;
            simState.nextTurnKind = "right";
            simState.nextTurnArrow = "→";
            simState.nextTurnDistM = 180.0;
            return true;
          };
          h308.stopGpsNav = [&](bool) -> std::optional<GpsTrackRecord> {
            simState.active = false;
            simState.simulating = false;
            return std::nullopt;
          };
          plat::localStorage().removeItem("fahrsim.navSpeedoPos.v1");

          BigMap m308(h308);
          m308.open(dom::body());
          El root308 = dom::body().querySelector(".bigmap");
          El c308 = dom::body().querySelector(".bigmap canvas");
          // Simulate initial 0x0 pre-layout frame: draw() must retry automatically once real dimensions arrive!
          dom::native::setRect(c308, {0, 0, 0, 0});
          plat::native::runFrames();
          check(c308.width() == 0, "0x0 canvas does not lock into a blank frame");
          dom::native::setRect(root308, {0, 0, PW, PH});
          dom::native::setRect(c308, {0, 0, PW, PH});
          settle();
          check(c308.width() > 0 && c308.height() > 0, "map canvas auto-paints as soon as CSS layout assigns real dimensions");

          // Open Navigator -> opens GPS Nav tab -> click "Start test route" button
          El openNavBtn = dom::body().querySelector(".bigmap .bm-open-nav-btn");
          if (openNavBtn) openNavBtn.click();
          settle();
          El testBtn = dom::body().querySelector(".bigmap .bm-test-nav-btn");
          check(static_cast<bool>(testBtn), "3.0.8 exposes Start test route button in GPS Nav tab");
          if (testBtn) testBtn.click();
          settle();
          check(testNavCalled && testNavLine.size() >= 4 && root308.hasClass("bm-nav-mode") && root308.hasClass("bm-nav-25d"),
                "Start test route launches simulated navigation straight into 2.5D Live Navigator");
          El testBadge = dom::body().querySelector(".bigmap .bm-nav-test-badge");
          check(static_cast<bool>(testBadge), "Live Navigator top bar displays TEST badge during simulated test route");

          // Pan > 30px on the map: 2.5D MUST stay active (no silent drop to 2D) and toast must appear!
          pointer(c308, "pointerdown", 180, 420);
          pointer(c308, "pointermove", 240, 460);
          pointer(c308, "pointerup", 240, 460);
          settle();
          El toast = dom::body().querySelector(".bigmap .bm-nav-toast");
          check(root308.hasClass("bm-nav-25d"), "panning in Live Navigator keeps 2.5D active without silently switching to 2D");
          check(toast && !toast.hidden() && !toast.textContent().empty(),
                "panning shows visible follow-paused toast notification");

          // Separate North-Up button toggles North-Up independently of 2.5D tilt
          El northFab = dom::body().querySelector(".bigmap .bm-nav-north-btn");
          check(northFab && !northFab.hasClass("on"), "North-Up button starts inactive in Heading-Up mode");
          if (northFab) northFab.click();
          settle();
          northFab = dom::body().querySelector(".bigmap .bm-nav-north-btn");
          check(northFab && northFab.hasClass("on") && root308.hasClass("bm-nav-25d"),
                "toggling North-Up activates North-Up independently while preserving 2.5D tilt");

          // Draggable speedometer moves cleanly on pointer drag and persists position
          El speedo = dom::body().querySelector(".bigmap .bm-nav-speedo");
          check(static_cast<bool>(speedo) && !speedo.hidden(), "speedometer visible in Live Navigator");
          dom::native::setRect(speedo, {10, 120, 120, 62});
          pointer(speedo, "pointerdown", 50, 145);
          pointer(speedo, "pointermove", 190, 345);
          pointer(speedo, "pointerup", 190, 345);
          settle();
          const auto savedSpeedo = plat::localStorage().getItem("fahrsim.navSpeedoPos.v1");
          check(savedSpeedo.has_value() && savedSpeedo->find("\"custom\":true") != std::string::npos,
                "dragging speedometer moves it and persists custom position in localStorage");
          m308.close();
        }

        // 8. 3.0.9: Live hardware IMU preview updates accelerometer/attitude cells in GPS Nav tab
        // even before tapping Start Live Navigation, and smooth snapshot pan/pinch settles cleanly.
        {
          plat::native::setImuAvailable(true);
          BigMapHost h309 = h307;
          h309.gpsNavState = []() -> LiveNavState { return LiveNavState{}; };
          BigMap m309(h309);
          m309.open(dom::body());
          El c309 = dom::body().querySelector(".bigmap canvas");
          dom::native::setRect(c309, {0, 0, 420, 760});
          settle();

          // Open GPS Nav tab while navigator is idle: IMU preview stream must start and update cells live!
          El openNav309 = dom::body().querySelector(".bigmap .bm-open-nav-btn");
          if (openNav309) openNav309.click();
          settle();
          plat::ImuSample s1;
          s1.hasAccel = true;
          s1.ax = 1.5;
          s1.ay = 0.8;
          s1.az = 9.6;
          s1.hasOrientation = true;
          s1.pitchDeg = 12.4;
          s1.rollDeg = -4.5;
          s1.yawDeg = 215.0;
          plat::native::emitImu(s1);
          settle();
          const std::string hudTxt = dom::native::text(dom::body().querySelector(".bigmap .bm-imu-grid"));
          check(hudTxt.find("12.4°") != std::string::npos && hudTxt.find("-4.5°") != std::string::npos &&
                    hudTxt.find("1.5/0.8/9.6") != std::string::npos && hudTxt.find("0 / 1") != std::string::npos,
                "3.0.9 GPS Nav tab displays live accelerometer & attitude telemetry even while navigator is idle");

          // Close Plan panel and verify smooth pan + 2-finger pinch gesture uses snapshot path and settles cleanly
          El closePlan = dom::body().querySelector(".bigmap .bm-plan .bm-x");
          if (closePlan) closePlan.click();
          settle();
          pointer(c309, "pointerdown", 200, 360);
          pointer(c309, "pointermove", 250, 400);
          settle();
          pointer(c309, "pointerup", 250, 400);
          settle();
          check(c309.width() > 0 && c309.height() > 0, "3.0.9 smooth snapshot pan gesture settles with valid map canvas");

          m309.close();
          plat::native::setImuAvailable(false);
        }

        // 9. 3.1.1: Smooth multi-frame 2D <-> 2.5D tilt animation, in-place nav HUD updates (no DOM rebuild churn),
        // and zero-redraw stationary GPS ticks.
        {
          LiveNavState liveSt;
          liveSt.active = true;
          liveSt.hasFix = true;
          liveSt.x = 120.0;
          liveSt.z = 140.0;
          liveSt.speedKmh = 24.0;
          liveSt.speedMs = 24.0 / 3.6;
          liveSt.headingDeg = 45.0;
          liveSt.hasHeading = true;
          liveSt.routeTotalM = 800.0;
          liveSt.distanceDoneM = 120.0;
          liveSt.distanceLeftM = 680.0;
          liveSt.progressPct = 15.0;
          liveSt.etaSec = 102.0;
          liveSt.nextTurnKind = "left";
          liveSt.nextTurnArrow = "←";
          liveSt.nextTurnDistM = 160.0;
          liveSt.nextTurnRoadName = "Friedrich-Ebert-Allee";
          liveSt.currentRoadName = "Marktplatz";
          liveSt.currentSpeedLimitKmh = 30.0;
          liveSt.gpsPointsLogged = 5;

          BigMapHost h311 = h307;
          h311.gpsNavState = [&]() -> LiveNavState { return liveSt; };
          h311.gpsActiveRouteLine = []() -> std::vector<double> { return {120.0, 140.0, 120.0, 20.0, 20.0, 20.0}; };

          BigMap m311(h311);
          m311.open(dom::body());
          El root311 = dom::body().querySelector(".bigmap");
          El c311 = dom::body().querySelector(".bigmap canvas");
          dom::native::setRect(root311, {0, 0, 420, 760});
          dom::native::setRect(c311, {0, 0, 420, 760});
          settle();

          // Launch Live Navigator (since liveSt.active is true, clicking openNavTopBtn opens Live Navigator map view)
          El openNav311 = dom::body().querySelector(".bigmap .bm-open-nav-btn");
          if (openNav311) openNav311.click();
          // Run 25 frames so the smooth 340 ms tilt animation settles cleanly to 2.5D (1.0)
          for (int i = 0; i < 25; ++i) {
            plat::native::drain();
            plat::native::runFrames();
          }
          El horizon311 = dom::body().querySelector(".bigmap .bm-nav-horizon");
          check(root311.hasClass("bm-nav-mode") && root311.hasClass("bm-nav-25d") && horizon311 && !horizon311.hidden(),
                "3.1.1 Live Navigator glides into 2.5D mode with visible horizon");

          // Toggle 2.5D -> 2D and verify multi-frame smooth transition (intermediate opacity between 0 and 1, then hidden)
          El camFab = dom::body().querySelector(".bigmap .bm-nav-cam-btn");
          check(static_cast<bool>(camFab), "3.1.1 2.5D/2D FAB button present");
          if (camFab) camFab.click();
          // After 4 frames (~80 ms of 340 ms), tilt must be mid-transition (horizon still visible with partial opacity < 1.0)
          for (int i = 0; i < 4; ++i) {
            plat::native::drain();
            plat::native::runFrames();
          }
          const bool midVisible = horizon311 && !horizon311.hidden();
          for (int i = 0; i < 24; ++i) {
            plat::native::drain();
            plat::native::runFrames();
          }
          check(midVisible && horizon311.hidden() && !root311.hasClass("bm-nav-25d"),
                "3.1.1 toggling 2.5D -> 2D animates smoothly over multiple frames before hiding horizon");

          // Verify in-place DOM preservation in navTopBar & navDockBar across live HUD updates (no replaceChildren churn!)
          El topHeadBefore = dom::body().querySelector(".bigmap .bm-nav-top .bm-nav-top-text b");
          El dockBtnBefore = dom::body().querySelector(".bigmap .bm-nav-dock .bm-nav-recenter-btn");
          El speedValBefore = dom::body().querySelector(".bigmap .bm-speedo-dial b");
          const int topHeadHandle = topHeadBefore ? topHeadBefore.handle() : 0;
          const int dockBtnHandle = dockBtnBefore ? dockBtnBefore.handle() : 0;
          const int speedValHandle = speedValBefore ? speedValBefore.handle() : 0;

          liveSt.nextTurnDistM = 140.0;
          liveSt.distanceLeftM = 660.0;
          liveSt.speedKmh = 27.0;
          m311.refreshGpsHud();
          settle();

          El topHeadAfter = dom::body().querySelector(".bigmap .bm-nav-top .bm-nav-top-text b");
          El dockBtnAfter = dom::body().querySelector(".bigmap .bm-nav-dock .bm-nav-recenter-btn");
          El speedValAfter = dom::body().querySelector(".bigmap .bm-speedo-dial b");
          check(topHeadHandle != 0 && topHeadAfter && topHeadAfter.handle() == topHeadHandle &&
                    dockBtnHandle != 0 && dockBtnAfter && dockBtnAfter.handle() == dockBtnHandle &&
                    speedValHandle != 0 && speedValAfter && speedValAfter.handle() == speedValHandle &&
                    speedValAfter.textContent() == "27",
                "3.1.1 refreshGpsHud updates top banner, dock, and speedometer IN PLACE without destroying DOM nodes");

          // Stationary refreshGpsHud tick with unchanged position/heading must trigger ZERO redundant canvas redraws!
          const Ctx2D ctx311 = Canvas(c311).getContext2D();
          canvasNative::forget(ctx311);
          m311.refreshGpsHud();
          settle();
          check(canvasNative::calls(ctx311) == 0,
                "3.1.1 stationary refreshGpsHud with unchanged GPS/camera state performs zero wasted canvas redraws");

          m311.close();
        }

        // 10. 3.1.2: Live Car -> Bicycle switch prompt & route recalculation, clarified region.sortHint in Layers,
        // and upgraded Google Maps / CoMaps Offline Map Areas drawer (tabs, layers, satellite tiers, Fit View).
        {
          PlannerSettings p312 = loadPlannerSettings();
          p312.transport = "car";
          p312.autoRecalcOnTransportChange = false;
          savePlannerSettings(p312);

          LiveNavState nav312;
          nav312.active = true;
          nav312.hasFix = true;
          nav312.transport = "car";
          nav312.x = 120.0;
          nav312.z = 140.0;
          nav312.speedKmh = 35.0;
          nav312.routeTotalM = 900.0;
          nav312.distanceLeftM = 750.0;
          nav312.etaSec = 85.0;
          nav312.nextTurnKind = "right";
          nav312.nextTurnArrow = "→";
          nav312.nextTurnDistM = 120.0;

          std::string replannedTransport;
          std::string gpsSwitchedTransport;
          bool navRouteUpdated = false;
          std::vector<double> activeLine = {120.0, 140.0, 120.0, 20.0, 20.0, 20.0};

          BigMapHost h312 = h307;
          h312.gpsNavState = [&]() -> LiveNavState { return nav312; };
          h312.gpsActiveRouteLine = [&]() -> std::vector<double> { return activeLine; };
          h312.setGpsTransport = [&](const std::string& trMode, double) {
            gpsSwitchedTransport = trMode;
            nav312.transport = trMode;
          };
          h312.updateGpsNavRoute = [&](const std::vector<double>& line, const std::string&, int) {
            activeLine = line;
            navRouteUpdated = true;
          };
          h312.adaptRouteForPace = [&](PaceAdjustRequest req) -> Task<std::optional<PaceAdjustResult>> {
            replannedTransport = req.transport;
            PaceAdjustResult res;
            res.route.line = {req.from.x, req.from.z, 60.0, 80.0, req.goal.x, req.goal.z};
            res.route.metres = 920.0;
            res.route.fresh = 920.0;
            res.route.estSeconds = 210.0;
            res.predictedSec = 210.0;
            co_return res;
          };
          h312.exportSource = [&]() -> RegionExportSource {
            RegionExportSource src;
            src.meta = world.json.meta;
            src.meta.originE = 528000.0;
            src.meta.originN = 5678000.0;
            src.meta.tileSize = TILE;
            src.places = world.json.places;
            src.spawns = world.json.spawns;
            src.tileGrid.x0 = -GRID_OFFSET;
            src.tileGrid.z0 = -GRID_OFFSET;
            src.tileGrid.size = TILE;
            src.tileGrid.has = [](int ix, int iz) { return ix >= 398 && ix <= 406 && iz >= 398 && iz <= 406; };
            return src;
          };

          BigMap m312(h312);
          m312.open(dom::body());
          El root312 = dom::body().querySelector(".bigmap");
          El c312 = dom::body().querySelector(".bigmap canvas");
          dom::native::setRect(root312, {0, 0, 420, 760});
          dom::native::setRect(c312, {0, 0, 420, 760});
          settle();

          // A. Feature 2: Layers menu separates Search & Region List and includes clear explanatory region.sortHint
          El layBtn312 = dom::native::find(root312, tr("mapLayers", "de"), "button");
          if (layBtn312) layBtn312.click();
          settle();
          El sortHintEl = root312.querySelector(".bm-layers .bm-region-sort-hint");
          El searchSecEl = root312.querySelector(".bm-layers .bm-layers-search");
          check(static_cast<bool>(searchSecEl) && static_cast<bool>(sortHintEl) &&
                    !dom::native::text(sortHintEl).empty(),
                "3.1.2 Layers panel separates Search & Region List and renders explanatory region.sortHint");
          if (layBtn312) layBtn312.click();
          settle();

          // B. Feature 1: Live Car -> Bicycle switch inside Live Navigator prompts user, then recalculates for bicycle
          El openNav312 = root312.querySelector(".bm-open-nav-btn");
          if (openNav312) openNav312.click();
          settle();
          El replanToggle = root312.querySelector(".bm-nav-replan-toggle");
          check(static_cast<bool>(replanToggle), "3.1.2 Live Navigator exposes Replan drawer button");
          if (replanToggle) replanToggle.click();
          settle();

          El bikeChip = dom::native::find(root312.querySelector(".bm-nav-replan"), tr("planTransport.bicycle", "de"), "button");
          check(static_cast<bool>(bikeChip), "3.1.2 Live Navigator Replan drawer exposes Bicycle transport chip");
          if (bikeChip) bikeChip.click();
          settle();

          El promptBox = root312.querySelector(".bm-transport-prompt");
          El recalcBtn = root312.querySelector(".bm-transport-recalc-btn");
          check(static_cast<bool>(promptBox) && static_cast<bool>(recalcBtn) && replannedTransport.empty(),
                "3.1.2 switching Car -> Bicycle during active navigation shows route recalculation confirmation prompt");

          if (recalcBtn) recalcBtn.click();
          settle();
          check(replannedTransport == "bicycle" && gpsSwitchedTransport == "bicycle" && navRouteUpdated &&
                    !root312.querySelector(".bm-transport-prompt"),
                "3.1.2 confirming transport prompt recalculates active route for bicycle and updates live navigator");

          // Exit Live Navigator and verify Feature 3: Upgraded Offline Map Areas manager UI
          El exitNav = root312.querySelector(".bm-nav-exit-btn");
          if (exitNav) exitNav.click();
          settle();
          El expBtn = root312.querySelector(".bm-export-btn");
          check(static_cast<bool>(expBtn), "3.1.2 Offline Maps button present when exportSource is wired");
          if (expBtn) expBtn.click();
          settle();
          El expCard = root312.querySelector(".bm-export");
          check(expCard && !expCard.hidden() &&
                    static_cast<bool>(expCard.querySelector(".bm-export-fit-btn")) &&
                    static_cast<bool>(expCard.querySelector(".bm-export-save-btn")) &&
                    static_cast<bool>(expCard.querySelector(".bm-export-tar-btn")) &&
                    static_cast<bool>(expCard.querySelector(".bm-export-sat-row")) &&
                    static_cast<bool>(expCard.querySelector(".bm-export-name input")),
                "3.1.2 Offline Maps drawer exposes area name, Fit View, layer & satellite tier selectors, Save to device, and .tar export");

          // Switch to Saved areas tab and verify it opens cleanly
          const auto tabs = expCard.querySelectorAll(".bm-export-tab");
          check(tabs.size() == 2, "3.1.2 Offline Maps drawer renders Download area and Saved areas tabs");
          if (tabs.size() == 2) tabs[1].click();
          settle();
          check(static_cast<bool>(expCard.querySelector(".bm-offline-quota")),
                "3.1.2 Saved areas tab displays storage quota summary");

          // 11. 3.1.3: Map rotation & adjustable 2.5D tilt, Show GPS Track preview bar + Autopilot 3D + Share GPX,
          // Day/Night switch in Layers & Settings, Language picker in Settings, Offline panel collapse,
          // GPS freshness pill, and 1-tap City 50 km planner jump!
          {
            // A. Offline Map Area collapse / expand (Item #17)
            if (tabs.size() == 2) tabs[0].click();
            settle();
            El colBtn = expCard.querySelector(".bm-export-collapse");
            check(static_cast<bool>(colBtn) && static_cast<bool>(expCard.querySelector(".bm-export-adjust-btn")),
                  "3.1.3 Offline Maps exposes collapse and Adjust-on-map buttons");
            if (colBtn) colBtn.click();
            settle();
            El miniBar = expCard.querySelector(".bm-export-mini");
            El bodyEl = expCard.querySelector(".bm-export-body");
            check(expCard.hasClass("collapsed") && miniBar && !miniBar.hidden() && bodyEl && bodyEl.hidden(),
                  "3.1.3 collapsing Offline Maps minimizes panel to 1-row bar exposing the map");
            El expandMini = expCard.querySelector(".bm-export-expand-btn");
            if (expandMini) expandMini.click();
            settle();
            check(!expCard.hasClass("collapsed") && bodyEl && !bodyEl.hidden(),
                  "3.1.3 expanding Offline Maps restores full sheet");
            if (expBtn) expBtn.click();  // close offline drawer
            settle();
          }

          m312.close();
        }

        // 11b. 3.1.3 dedicated BigMap checks (Rotation, 2.5D tilt angle, Show Track / Autopilot 3D / Excluded,
        // Day/Night duplicate, Language picker, GPS freshness pill, City 50 km jump)
        {
          LiveNavState nav313;
          nav313.active = true;
          nav313.hasFix = true;
          nav313.transport = "bicycle";
          nav313.x = 120.0;
          nav313.z = 140.0;
          nav313.speedKmh = 24.0;
          nav313.fixAgeSec = 22.0;
          nav313.fixStale = true;
          nav313.routeTotalM = 800.0;
          nav313.distanceLeftM = 600.0;
          nav313.etaSec = 95.0;
          nav313.nextTurnKind = "left";
          nav313.nextTurnArrow = "←";
          nav313.nextTurnDistM = 80.0;

          std::string curLang313 = "de";
          std::string switchedLang313;
          bool retriedGps = false;
          bool track3dSelf = true;
          int track3dCalls = 0;

          BigMapHost h313 = h307;
          h313.lang = [&]() { return curLang313; };
          h313.setLang = [&](const std::string& l) {
            switchedLang313 = l;
            curLang313 = l;
          };
          h313.gpsNavState = [&]() { return nav313; };
          h313.retryGpsNav = [&]() { retriedGps = true; };
          h313.gpsUncountedLine = []() -> std::vector<double> { return {100.0, 100.0, 160.0, 100.0, 220.0, 140.0}; };
          h313.startGpsTrackIn3d = [&](const GpsTrackRecord&, bool self) {
            track3dCalls++;
            track3dSelf = self;
          };

          // Save a test recorded GPS track containing BOTH counted and excluded segments
          GpsTrackRecord rec313;
          rec313.id = "trk_v313_test";
          rec313.title = "Baunatal Test Track";
          rec313.transport = "bicycle";
          rec313.distanceM = 1250.0;
          rec313.durationSec = 240.0;
          rec313.countForUnique = true;
          for (int i = 0; i < 6; ++i) {
            GpxTrackPoint pt;
            const auto [lat, lon] = h313.latLon(100.0 + i * 25.0, 120.0);
            pt.lat = lat;
            pt.lon = lon;
            pt.counted = (i < 3);
            rec313.points.push_back(pt);
          }
          saveGpsTrack(rec313);

          BigMap m313(h313);
          m313.open(dom::body());
          El root313 = dom::body().querySelector(".bigmap");
          El c313 = dom::body().querySelector(".bigmap canvas");
          dom::native::setRect(root313, {0, 0, 460, 780});
          dom::native::setRect(c313, {0, 0, 460, 780});
          settle();

          // A. Map rotation via Q/E/N & compass button + 2.5D toggle right on main map toolbar (Items #5 & #6)
          El compBtn = root313.querySelector(".bm-compass-btn");
          El tiltBtn = root313.querySelector(".bm-tilt-btn");
          check(static_cast<bool>(compBtn) && static_cast<bool>(tiltBtn),
                "3.1.3 main map toolbar exposes compass rotation reset and 2.5D tilt buttons");
          dom::Event kRot;
          kRot.type = "keydown";
          kRot.code = "KeyE";
          dom::native::dispatch(dom::window(), kRot);
          settle();
          check(compBtn && compBtn.hasClass("on"), "3.1.3 rotating map activates compass heading indicator");
          if (compBtn) compBtn.click();
          settle();
          check(compBtn && !compBtn.hasClass("on"), "3.1.3 tapping compass resets map cleanly to North-Up");
          if (tiltBtn) tiltBtn.click();
          settle();
          check(tiltBtn && tiltBtn.hasClass("on") && root313.hasClass("bm-nav-25d"),
                "3.1.3 tapping 2.5D toolbar button enables 2.5D view directly on the main map");

          // B. Duplicate Day/Night toggle in Map Layers (Item #14)
          El layBtn = dom::native::find(root313, tr("mapLayers", "de"), "button");
          if (layBtn) layBtn.click();
          settle();
          El layTheme = root313.querySelector(".bm-layers .bm-layers-theme-btn");
          check(static_cast<bool>(layTheme), "3.1.3 Map Layers includes duplicate Day/Night map theme button");
          const bool wasLight = root313.hasClass("bm-light");
          if (layTheme) layTheme.click();
          settle();
          check(root313.hasClass("bm-light") != wasLight,
                "3.1.3 Map Layers Day/Night button toggles map theme immediately");
          if (layBtn) layBtn.click();
          settle();

          // C. GPS freshness timer pill in Live Navigator + tilt angle +/- FAB buttons (Items #6 & #18)
          El openNav = root313.querySelector(".bm-open-nav-btn");
          if (openNav) openNav.click();
          settle();
          El ageBtn = root313.querySelector(".bm-nav-top .bm-gps-age.stale");
          El tiltUp = root313.querySelector(".bm-nav-fab .bm-nav-tilt-up");
          El tiltDn = root313.querySelector(".bm-nav-fab .bm-nav-tilt-dn");
          check(static_cast<bool>(ageBtn), "3.1.3 Live Navigator displays stale GPS freshness timer badge");
          check(static_cast<bool>(tiltUp) && static_cast<bool>(tiltDn),
                "3.1.3 Live Navigator FABs expose 2.5D tilt angle +/- controls");
          if (ageBtn) ageBtn.click();
          settle();
          check(retriedGps, "3.1.3 tapping stale GPS freshness badge triggers fresh geolocation request");
          El exitNav313 = root313.querySelector(".bm-nav-exit-btn");
          if (exitNav313) exitNav313.click();
          settle();

          // D. Saved tab: Show GPS Track collapses Plan panel & opens Track Preview bar with Counted/Excluded legend,
          // Autopilot 3D button, and distinct Share GPX action (Items #8, #9, #10, #11)
          m313.plan();
          settle();
          El savedTab = dom::native::find(root313.querySelector(".bm-plan"), tr("planTab.saved", "de"), "button");
          if (savedTab) savedTab.click();
          settle();
          El showTrkBtn = root313.querySelector(".bm-track-show-btn");
          El shareTrkBtn = root313.querySelector(".bm-track-share-btn");
          El autoTrkBtn = root313.querySelector(".bm-autopilot-3d-btn");
          check(static_cast<bool>(showTrkBtn) && static_cast<bool>(shareTrkBtn) && static_cast<bool>(autoTrkBtn),
                "3.1.3 Saved GPS track card exposes Show on Map, Share GPX, and Autopilot (3D)");
          if (shareTrkBtn) shareTrkBtn.click();
          settle();
          check(dom::native::text(root313.querySelector(".bm-plan .bm-result")).find(tr("saved.gpxCopied", "de")) != std::string::npos ||
                    dom::native::text(root313.querySelector(".bm-plan .bm-result")).find(tr("saved.gpxShared", "de")) != std::string::npos,
                "3.1.3 Share GPX performs share/clipboard action distinct from plain export");
          if (showTrkBtn) showTrkBtn.click();
          settle();
          El planPanel = root313.querySelector(".bm-plan");
          El trkBar = root313.querySelector(".bm-track-preview-bar");
          check(planPanel && planPanel.hidden() && trkBar && !trkBar.hidden() &&
                    static_cast<bool>(trkBar.querySelector(".bm-legend-counted")) &&
                    static_cast<bool>(trkBar.querySelector(".bm-legend-excluded")),
                "3.1.3 Show GPS Track hides covering Plan panel and opens Track Preview bar with counted/excluded legend");
          El barAuto = trkBar ? trkBar.querySelector(".bm-autopilot-3d-btn") : El();
          if (barAuto) barAuto.click();
          settle();
          check(track3dCalls == 1 && !track3dSelf,
                "3.1.3 Autopilot (3D) launches saved GPS track with self=false");

          // E. Navigator Settings: Day/Night toggle + Language selector + 2.5D tilt slider (Items #6, #14, #15)
          m313.plan();
          settle();
          El setTab = dom::native::find(root313.querySelector(".bm-plan"), tr("planTab.settings", "de"), "button");
          if (setTab) setTab.click();
          settle();
          El dayChip = root313.querySelector(".bm-settings-day-btn");
          El nightChip = root313.querySelector(".bm-settings-night-btn");
          El langSel = root313.querySelector(".bm-nav-lang-select");
          El tiltSl = root313.querySelector(".bm-tilt-slider");
          check(static_cast<bool>(dayChip) && static_cast<bool>(nightChip) &&
                    static_cast<bool>(langSel) && static_cast<bool>(tiltSl),
                "3.1.3 Navigator Settings exposes Day/Night buttons, Language picker, and 2.5D tilt slider");
          if (langSel) {
            langSel.value("en");
            dom::Event ch;
            ch.type = "change";
            dom::native::dispatch(langSel, ch);
            settle();
          }
          check(switchedLang313 == "en", "3.1.3 Language picker in Navigator Settings switches app language via host.setLang");

          // F. 1-tap City 50 km unique-segments shortcut immediately splits the city into 50 km round-trip loops (3.1.4)
          int city50PlanCalls = 0;
          MultiDayRequest capturedCity50Req;
          BigMapHost hCity50 = h313;
          hCity50.planMultiDay = [&](MultiDayRequest req, std::function<void(double)> prog) -> Task<std::optional<SavedPlan>> {
            city50PlanCalls++;
            capturedCity50Req = req;
            if (prog) prog(1.0);
            SavedPlan sp;
            sp.id = "city50_auto_plan";
            sp.title = req.title;
            sp.kind = "multiday";
            sp.transport = req.transport;
            sp.start = req.start;
            sp.roundTrip = req.roundTrip;
            sp.zone = req.zone;
            sp.totalZoneM = 95000.0;
            sp.coveredZoneM = 89000.0;
            for (int d = 0; d < 2; ++d) {
              DayPlan dp;
              dp.dayIndex = d;
              dp.title = "Day " + std::to_string(d + 1);
              dp.metres = 48500.0;
              dp.fresh = 44500.0;
              dp.again = 4000.0;
              dp.estSeconds = 7200.0;
              dp.uniqueStreets = 85;
              dp.line = {req.start.x, req.start.z, req.start.x + 80.0 * (d == 0 ? 1.0 : -1.0), req.start.z - 80.0, req.start.x, req.start.z};
              sp.days.push_back(std::move(dp));
            }
            co_return sp;
          };
          m313.close();
          BigMap mCity50(hCity50);
          mCity50.open(dom::body());
          El rootC50 = dom::body().querySelector(".bigmap");
          El cC50 = dom::body().querySelector(".bigmap canvas");
          dom::native::setRect(rootC50, {0, 0, 460, 780});
          dom::native::setRect(cC50, {0, 0, 460, 780});
          settle();

          El city50 = rootC50.querySelector(".bm-city50-btn");
          check(static_cast<bool>(city50), "3.1.3 bottom bar exposes 1-tap City 50 km shortcut button");
          if (city50) city50.click();
          for (int i = 0; i < 20; ++i) {
            plat::native::advance(30.0);
            plat::native::drain();
            plat::native::runFrames();
          }
          const PlannerSettings after50 = loadPlannerSettings();
          check(after50.splitMode == "kmPerDay" && std::fabs(after50.targetKmPerDay - 50.0) < 0.5 &&
                    after50.roundTrip && after50.filters.excludeAlreadyDriven,
                "3.1.3 City 50 km shortcut configures 50 km round-trip unique segments from a fixed start point");
          check(city50PlanCalls == 1 && capturedCity50Req.roundTrip &&
                    capturedCity50Req.splitMode == "kmPerDay" && std::fabs(capturedCity50Req.targetKmPerDay - 50.0) < 0.5 &&
                    capturedCity50Req.zone.valid(),
                "3.1.4 City 50 km button immediately triggers multi-day 50 km round-trip city split");
          // 3.1.6: City 50 km keeps planBox hidden so the colorful multi-route map is immediately visible,
          // opens the compact floating legend bar with uniquely colored pills, and synthesizes 24+ unique colors.
          El planBox50 = rootC50.querySelector(".bm-plan");
          El batchBar50 = rootC50.querySelector(".bm-batch-routes-bar");
          const std::vector<El> batchPills50 = rootC50.querySelectorAll(".bm-batch-pill");
          check(planBox50 && planBox50.hidden(), "3.1.6 City 50 km keeps planBox hidden so the map is unobstructed");
          check(batchBar50 && !batchBar50.hidden() && batchPills50.size() == 2,
                "3.1.6 City 50 km immediately shows compact floating route batch legend bar with one pill per route");
          El editBatch50 = rootC50.querySelector(".bm-batch-edit-btn");
          if (editBatch50) editBatch50.click();
          settle();
          check(dom::body().querySelectorAll(".bigmap .bm-plan .bm-day-card").size() == 2,
                "3.1.4 City 50 km displays generated 50 km round-trip route cards when opening Zone settings");
          std::set<std::string> uniqCols;
          for (size_t ci = 0; ci < 24; ++ci) {
            const std::string hx = BigMap::routeBatchColorHex(ci);
            if (hx.size() == 7 && hx[0] == '#') uniqCols.insert(hx);
          }
          check(uniqCols.size() == 24, "3.1.6 routeBatchColorHex produces 24 distinct high-contrast hex colors");

          // 3.1.6 GPU map pipeline verification: simulate native GLES 3.0 underlay support and confirm
          // BigMap registers sdlGpuUnderlayHook, emits colored City 50 km GPU polylines + markers,
          // and handles pan gestures via GPU quad transforms with ZERO CPU canvas re-rasterization!
          {
            mCity50.close();
            sdlGpuUnderlaySupported = true;
            BigMap mGpu(hCity50);
            mGpu.open(dom::body());
            El rootG = dom::body().querySelector(".bigmap");
            El cG = dom::body().querySelector(".bigmap canvas");
            dom::native::setRect(rootG, {0, 0, 460, 780});
            dom::native::setRect(cG, {0, 0, 460, 780});
            settle();
            check(rootG && rootG.hasClass("bm-gpu-underlay") && static_cast<bool>(sdlGpuUnderlayHook),
                  "3.1.6 BigMap activates GPU map underlay hook & transparent container when GLES 3.0 host is active");
            El city50G = rootG.querySelector(".bm-city50-btn");
            if (city50G) city50G.click();
            for (int i = 0; i < 20; ++i) {
              plat::native::advance(30.0);
              plat::native::drain();
              plat::native::runFrames();
            }
            const GpuMapFrame* gf = sdlGpuUnderlayHook ? sdlGpuUnderlayHook() : nullptr;
            check(gf && gf->active && !gf->quads.empty() && gf->polylines.size() >= 2 && gf->circles.size() >= 3,
                  "3.1.6 GPU map frame emits base quad, colored City 50 km polylines, route badges, and depot S circle");
            // Perform a touch pan drag and confirm BigMap uses the GPU fast composite path (0 extra CPU canvas calls!)
            const Ctx2D gpuCtx = Canvas(cG).getContext2D();
            const long callsBeforePan = canvasNative::calls(gpuCtx);
            pointer(cG, "pointerdown", 230.0, 390.0);
            pointer(cG, "pointermove", 280.0, 420.0);
            plat::native::advance(16.0);
            plat::native::drain();
            plat::native::runFrames();
            const long callsDuringPan = canvasNative::calls(gpuCtx);
            pointer(cG, "pointerup", 280.0, 420.0);
            check(callsDuringPan == callsBeforePan,
                  "3.1.6 GPU fast pan path transforms map quad on GPU with zero CPU canvas draw calls");
            mGpu.close();
            check(!sdlGpuUnderlayHook, "3.1.6 closing BigMap detaches sdlGpuUnderlayHook cleanly");
            sdlGpuUnderlaySupported = false;
          }

          deleteGpsTrack("trk_v313_test");
        }

        // 11c. 3.1.4: Clicking a public transit vehicle on the map (including rotated 2D & 2.5D views)
        // must hit cleanly with zero dangling-reference projection bugs and trigger camera attach (`host.watch`).
        {
          struct MockTransitSrc : public TransitSource {
            Timetable tt;
            Stops st{StopsJson{}};
            ServiceTime at{.s = 28801.0, .day = 0, .prev = 0, .next = 0};
            const Timetable* timetable() override { return &tt; }
            ServiceTime now() override { return at; }
            const LineJson* tramLine(int) override { return nullptr; }
            std::optional<Spot> tramSpot(int, const std::pair<int, double>&, const std::pair<int, double>&, double) override {
              return std::nullopt;
            }
            TransitCourse tramCourse(int) override { return nullptr; }
            BusLines* busLines() override { return nullptr; }
            TransitCourse wayCourse(int) override { return nullptr; }
            Stops* stops() override { return &st; }
          };

          MockTransitSrc tsrc;
          tsrc.st.places.push_back(StopPlace{.id = 0, .name = "Marktplatz", .town = "Baunatal", .kind = STOP_FLAG_TRAM, .x = carX, .z = carZ});
          tsrc.st.places.push_back(StopPlace{.id = 1, .name = "Stadtmitte", .town = "Baunatal", .kind = STOP_FLAG_TRAM, .x = carX + 360.0, .z = carZ});
          auto tl = std::make_unique<TimetableLine>();
          tl->kind = "tram";
          tl->index = 0;
          tl->ref = "5";
          tl->colour = "#7f5ca3";
          TimetablePattern pat;
          pat.line = tl.get();
          pat.stops = {"Marktplatz", "Stadtmitte"};
          pat.lineStops = {-1, -1};
          pat.places = {0, 1};
          pat.arr = {0.0, 600.0};
          pat.dep = {0.0, 600.0};
          pat.to = "Kassel Holl. Platz";
          pat.starts[0] = {28800.0};
          tl->patterns.push_back(std::move(pat));
          tsrc.tt.lines.push_back(std::move(tl));

          std::optional<WatchRequest> watched;
          BigMapHost h314 = h307;
          h314.transit = [&]() -> TransitSource* { return &tsrc; };
          h314.canTeleport = [] { return true; };
          h314.watch = [&](const WatchRequest& w) { watched = w; };

          BigMap m314(h314);
          m314.open(dom::body());
          El root314 = dom::body().querySelector(".bigmap");
          El c314 = dom::body().querySelector(".bigmap canvas");
          const double TW = 460.0, TH = 780.0;
          dom::native::setRect(root314, {0, 0, TW, TH});
          dom::native::setRect(c314, {0, 0, TW, TH});
          settle();

          // Rotate map by +24 deg (KeyE twice) so non-identity projection is active across frames!
          dom::Event kRot;
          kRot.type = "keydown";
          kRot.code = "KeyE";
          dom::native::dispatch(dom::window(), kRot);
          dom::native::dispatch(dom::window(), kRot);
          settle();

          // Tram 5 sits at the map centre (carX, carZ) -> screen centre (TW/2, TH/2) even under rotation.
          // Tap 6 px off-centre to verify fingertip hit radius and popup creation after draw() stack returned.
          pointer(c314, "pointerdown", TW * 0.5 + 6.0, TH * 0.5 - 4.0);
          pointer(c314, "pointerup", TW * 0.5 + 6.0, TH * 0.5 - 4.0);
          settle();
          El pop314 = root314.querySelector(".bm-pop.bm-ctx");
          check(pop314 && !pop314.hidden(),
                "3.1.4 tapping a tram on the rotated map opens its transit vehicle popup cleanly");
          El attachBtn = pop314 ? dom::native::find(pop314, tr("transitAttach", "de"), "button") : El();
          check(static_cast<bool>(attachBtn) && !attachBtn.disabled(),
                "3.1.4 transit popup offers enabled Attach camera button");
          if (attachBtn) attachBtn.click();
          settle();
          check(watched.has_value() && watched->kind == "tram" && watched->ref == "5",
                "3.1.4 clicking Attach camera in transit popup invokes host.watch for Tram 5");

          // Also verify clicking works while 2.5D tilt is enabled (anchor shifts vertically to ~0.60 * TH).
          watched.reset();
          pointer(c314, "pointerdown", 12.0, 12.0);
          pointer(c314, "pointerup", 12.0, 12.0);
          settle();
          El tiltBtn314 = root314.querySelector(".bm-tilt-btn");
          if (tiltBtn314) tiltBtn314.click();
          for (int i = 0; i < 24; ++i) {
            plat::native::advance(25.0);
            plat::native::drain();
            plat::native::runFrames();
          }
          // With navTilt == navTiltMax (0.72), activeAnchorYRatio() == 0.50 + 0.14 * 0.72 = 0.6008.
          const double tiltedY = TH * (0.50 + 0.14 * 0.72);
          pointer(c314, "pointerdown", TW * 0.5, tiltedY);
          pointer(c314, "pointerup", TW * 0.5, tiltedY);
          settle();
          El pop25d = root314.querySelector(".bm-pop.bm-ctx");
          El attach25d = pop25d ? dom::native::find(pop25d, tr("transitAttach", "de"), "button") : El();
          if (attach25d) attach25d.click();
          settle();
          check(watched.has_value() && watched->kind == "tram" && watched->ref == "5",
                "3.1.4 tapping Tram 5 in tilted 2.5D rotated view opens popup and attaches camera");

          m314.close();
        }

        // 11d. 3.1.8: Smartphone overlapping multi-track disambiguation popover, Solo/Stepper/List controls,
        // U-turn turnaround markers on CPU & GPU, dead-end checkbox, and bikeable OSM footpath rendering!
        {
          OsmPathNetwork mockPaths;
          mockPaths.version = 1;
          mockPaths.minX = carX - 500.0;
          mockPaths.maxX = carX + 500.0;
          mockPaths.minZ = carZ - 500.0;
          mockPaths.maxZ = carZ + 500.0;
          OsmPathWay parkWay;
          parkWay.osmId = 777;
          parkWay.kind = "footway";
          parkWay.name = "Stadtpark";
          parkWay.pts = {static_cast<float>(carX - 80.0), static_cast<float>(carZ - 60.0),
                         static_cast<float>(carX + 80.0), static_cast<float>(carZ - 60.0)};
          parkWay.minX = static_cast<float>(carX - 80.0);
          parkWay.maxX = static_cast<float>(carX + 80.0);
          parkWay.minZ = static_cast<float>(carZ - 60.0);
          parkWay.maxZ = static_cast<float>(carZ - 60.0);
          mockPaths.ways.push_back(parkWay);

          BigMapHost h318 = h307;
          h318.osmBikePaths = [&]() -> const OsmPathNetwork* { return &mockPaths; };
          h318.planMultiDay = [&](MultiDayRequest req, std::function<void(double)> prog) -> Task<std::optional<SavedPlan>> {
            if (prog) prog(1.0);
            SavedPlan sp;
            sp.id = "city50_v318_overlap";
            sp.title = "Baunatal 3.1.8";
            sp.kind = "multiday";
            sp.transport = "ebike";
            sp.start = req.start;
            sp.roundTrip = true;
            sp.zone = req.zone;
            sp.totalZoneM = 120000.0;
            sp.coveredZoneM = 112000.0;
            // All 3 routes share the exact same departure corridor east from (carX, carZ) -> (carX+90, carZ),
            // and Route #1 includes a crisp 180-deg dead-end cul-de-sac turnaround!
            for (int d = 0; d < 3; ++d) {
              DayPlan dp;
              dp.dayIndex = d;
              dp.title = "Day " + std::to_string(d + 1);
              dp.metres = 49000.0;
              dp.fresh = 45000.0;
              dp.again = 4000.0;
              dp.estSeconds = 7100.0;
              dp.uniqueStreets = 72;
              dp.turnaroundCount = (d == 0) ? 1 : 0;
              const double lobeZ = (d == 0) ? -90.0 : (d == 1 ? 90.0 : -150.0);
              if (d == 0) {
                // Includes explicit 180-deg cul-de-sac spur at (carX+150, carZ-90)
                dp.line = {carX, carZ, carX + 90.0, carZ, carX + 90.0, carZ + lobeZ,
                           carX + 150.0, carZ + lobeZ, carX + 90.0, carZ + lobeZ, carX, carZ};
              } else {
                dp.line = {carX, carZ, carX + 90.0, carZ, carX + 90.0, carZ + lobeZ, carX, carZ};
              }
              sp.days.push_back(std::move(dp));
            }
            co_return sp;
          };

          sdlGpuUnderlaySupported = true;
          BigMap m318(h318);
          m318.open(dom::body());
          El root318 = dom::body().querySelector(".bigmap");
          El c318 = dom::body().querySelector(".bigmap canvas");
          const double MW = 460.0, MH = 780.0;
          dom::native::setRect(root318, {0, 0, MW, MH});
          dom::native::setRect(c318, {0, 0, MW, MH});
          settle();

          // Launch City 50 km -> produces 3 overlapping routes + GPU bike footpath + GPU U-turn marker
          El city50_318 = root318.querySelector(".bm-city50-btn");
          if (city50_318) city50_318.click();
          for (int i = 0; i < 20; ++i) {
            plat::native::advance(30.0);
            plat::native::drain();
            plat::native::runFrames();
          }
          const GpuMapFrame* gfAll = sdlGpuUnderlayHook ? sdlGpuUnderlayHook() : nullptr;
          const size_t polysAll = gfAll ? gfAll->polylines.size() : 0;
          const size_t circlesAll = gfAll ? gfAll->circles.size() : 0;
          check(gfAll && gfAll->active && polysAll >= 5 && circlesAll >= 5,
                "3.1.8 GPU frame renders OSM bikeable footpath, 3 parallel-offset routes, U-turn turnaround badge, route badges, and depot S");

          // Tap the shared overlapping departure stem near screen centre -> must open overlap disambiguation sheet!
          // (Center of fitted 3-route bounding box sits near carX+45..carX+75; tap along the shared stem!)
          // Find the exact screen pixel of midpoint (carX + 45, carZ) by using stepper/zoom or tapping centre after centering:
          El prevBtn = root318.querySelector(".bm-batch-prev-btn");
          El nextBtn = root318.querySelector(".bm-batch-next-btn");
          El listBtn = root318.querySelector(".bm-batch-list-btn");
          check(static_cast<bool>(prevBtn) && static_cast<bool>(nextBtn) && static_cast<bool>(listBtn),
                "3.1.8 floating batch bar exposes thumb-friendly Prev/Next stepper and vertical List toggle");

          // Toggle vertical smartphone List view and verify all 3 routes render as tall rows
          if (listBtn) listBtn.click();
          settle();
          check(root318.querySelectorAll(".bm-batch-list-row").size() == 3,
                "3.1.8 vertical List drawer renders one touch-friendly row per route in the batch");

          // Use Next stepper to focus Route #1, then toggle Solo mode and verify GPU frame hides non-selected routes!
          if (nextBtn) nextBtn.click();
          settle();
          El soloBtn = root318.querySelector(".bm-batch-solo-btn");
          check(static_cast<bool>(soloBtn), "3.1.8 focusing a route reveals 1-tap Solo isolation toggle");
          const size_t circlesFocusedAll = sdlGpuUnderlayHook ? sdlGpuUnderlayHook()->circles.size() : 0;
          if (soloBtn) soloBtn.click();
          settle();
          const size_t circlesSolo = sdlGpuUnderlayHook ? sdlGpuUnderlayHook()->circles.size() : 0;
          check(circlesSolo < circlesFocusedAll,
                "3.1.8 Solo mode hides unselected overlapping routes and their badges cleanly");

          // Return to All routes, zoom in on shared stem at (carX, carZ) via openRoutePickPopup trigger
          El allBtn318 = root318.querySelector(".bm-batch-all-btn");
          if (allBtn318) allBtn318.click();
          settle();
          // Re-center on car so (carX, carZ) is dead-center (MW/2, MH/2) where all 3 routes overlap!
          El centerBtn = dom::native::find(root318, "◎", "button");
          if (centerBtn) centerBtn.click();
          settle();
          pointer(c318, "pointerdown", MW * 0.5 + 8.0, MH * 0.5);
          pointer(c318, "pointerup", MW * 0.5 + 8.0, MH * 0.5);
          settle();
          El pickPop = root318.querySelector(".bm-route-pick-popup");
          const std::vector<El> pickItems = root318.querySelectorAll(".bm-route-pick-item");
          check(pickPop && !pickPop.hidden() && pickItems.size() >= 2,
                "3.1.8 tapping where multiple tracks overlap opens thumb-friendly disambiguation sheet listing those tracks");
          if (pickItems.size() >= 2) {
            pickItems[1].click();
            settle();
            check(pickPop.hidden() && static_cast<bool>(root318.querySelector(".bm-batch-sel-card")),
                  "3.1.8 choosing a route from the overlap picker selects it and closes the picker");
          }

          // Open Zone filters via gear button and confirm prominent dead-end pill is visible & ON by default (3.1.9)
          El batchDeadBtn = root318.querySelector(".bm-batch-deadend");
          check(static_cast<bool>(batchDeadBtn) && batchDeadBtn.hasClass("on"),
                "3.1.9 floating City 50 km batch bar exposes prominent dead-end toggle ON by default");
          El edit318 = root318.querySelector(".bm-batch-edit-btn");
          if (edit318) edit318.click();
          settle();
          El zoneDeadBtn = root318.querySelector(".bm-zone-deadend");
          check(static_cast<bool>(zoneDeadBtn) && zoneDeadBtn.hasClass("on"),
                "3.1.9 Zone panel exposes prominent always-visible dead-end toggle pill ON by default");
          if (zoneDeadBtn) {
            zoneDeadBtn.click();
            settle();
            El zoneDeadAfter = root318.querySelector(".bm-zone-deadend");
            check(static_cast<bool>(zoneDeadAfter) && !zoneDeadAfter.hasClass("on"),
                  "3.1.9 clicking Zone dead-end pill toggles dead-end routing OFF cleanly");
            if (zoneDeadAfter) zoneDeadAfter.click();
            settle();
          }

          m318.close();
          sdlGpuUnderlaySupported = false;

          // 11e. 3.1.9: Tapping directly on a building footprint displays its exact house address & copy button
          {
            Footprints fp319;
            const std::vector<float> bPts = {
                static_cast<float>(carX - 10.0), static_cast<float>(carZ - 10.0),
                static_cast<float>(carX + 10.0), static_cast<float>(carZ - 10.0),
                static_cast<float>(carX + 10.0), static_cast<float>(carZ + 10.0),
                static_cast<float>(carX - 10.0), static_cast<float>(carZ + 10.0),
            };
            const std::vector<uint16_t> bCnts = {4};
            const std::vector<float> bHts = {10.5f};
            fp319.set("b_0", &bPts, &bCnts, &bHts);
            AddressJson aj319;
            aj319.version = 1;
            aj319.streets.push_back(AddressJson::Street{
                .n = "Max-Kolbe-Straße",
                .c = "Baunatal",
                .x = carX,
                .z = carZ - 18.0,
                .h = {std::string("12"), carX + 2.0, carZ + 1.0},
            });
            const AddressIndex idx319(aj319);

            BigMapHost h319 = h307;
            h319.buildings = [&]() -> const Footprints* { return &fp319; };
            h319.addressesNow = [&]() -> const AddressIndex* { return &idx319; };
            h319.spotAt = [&](double x, double z) -> std::optional<SpawnJson> {
              SpawnJson sp;
              sp.x = x;
              sp.z = z;
              sp.kind = "street";
              sp.name = "Max-Kolbe-Straße";
              return sp;
            };
            BigMap m319(h319);
            m319.open(dom::body());
            El root319 = dom::body().querySelector(".bigmap");
            El c319 = dom::body().querySelector(".bigmap canvas");
            dom::native::setRect(root319, {0, 0, MW, MH});
            dom::native::setRect(c319, {0, 0, MW, MH});
            settle();

            // Tap dead-center (carX, carZ) which is inside the building footprint!
            pointer(c319, "pointerdown", MW * 0.5, MH * 0.5);
            pointer(c319, "pointerup", MW * 0.5, MH * 0.5);
            settle();
            El spotTitle = root319.querySelector(".bm-spot b");
            El copyAddr = root319.querySelector(".bm-spot-copy");
            check(spotTitle && spotTitle.textContent().find("Max-Kolbe-Straße 12, Baunatal") != std::string::npos &&
                      copyAddr && !copyAddr.hidden(),
                  "3.1.9 tapping a building on the map displays its exact house number & address with a copy button");
            m319.close();
          }

          // 11f. 3.2.0: Idempotent City 50 km + pulse animation + reopen pill across window & map close + fast dead-end toggle + monotonic progress
          {
            int planCalls320 = 0;
            int fastToggleCalls320 = 0;
            std::vector<int> observedProgPcts;
            BigMapHost h320 = h307;
            h320.planMultiDay = [&](MultiDayRequest req, std::function<void(double)> prog) -> Task<std::optional<SavedPlan>> {
              planCalls320++;
              // Deliberately emit an out-of-order dip (0.45 -> 0.20 -> 0.85 -> 1.0) to prove UI progress NEVER jumps backwards!
              auto emitStep = [&](const std::string& stg, double sh, int curR, int estR, double covM) {
                if (req.detailedProgress) {
                  PlanProgressInfo pi;
                  pi.stage = stg;
                  pi.share = sh;
                  pi.currentRoute = curR;
                  pi.estimatedRoutes = estR;
                  pi.coveredM = covM;
                  pi.totalM = 120000.0;
                  pi.completedRoutes = std::max(0, curR - 1);
                  req.detailedProgress(pi);
                } else if (prog) {
                  prog(sh);
                }
              };
              emitStep("routing", 0.45, 1, 2, 42000.0);
              co_await plat::sleep(10);
              {
                El pctEl = dom::body().querySelector(".bigmap .bm-batch-routes-bar .bm-progress-pct");
                if (pctEl) observedProgPcts.push_back(std::atoi(pctEl.textContent().c_str()));
              }
              emitStep("routing", 0.20, 1, 2, 42000.0);  // Backward dip must be clamped!
              co_await plat::sleep(10);
              {
                El pctEl = dom::body().querySelector(".bigmap .bm-batch-routes-bar .bm-progress-pct");
                if (pctEl) observedProgPcts.push_back(std::atoi(pctEl.textContent().c_str()));
              }
              emitStep("routing", 0.85, 2, 2, 108000.0);
              co_await plat::sleep(10);
              {
                El pctEl = dom::body().querySelector(".bigmap .bm-batch-routes-bar .bm-progress-pct");
                if (pctEl) observedProgPcts.push_back(std::atoi(pctEl.textContent().c_str()));
              }
              emitStep("done", 1.0, 2, 2, 120000.0);

              SavedPlan sp;
              sp.id = "city50_v320";
              sp.title = req.title;
              sp.kind = "multiday";
              sp.transport = req.transport;
              sp.start = req.start;
              sp.roundTrip = true;
              sp.zone = req.zone;
              sp.filters = req.filters;
              sp.totalZoneM = 120000.0;
              sp.coveredZoneM = 119500.0;
              for (int d = 0; d < 2; ++d) {
                DayPlan dp;
                dp.dayIndex = d;
                dp.title = "Day " + std::to_string(d + 1);
                dp.metres = 49000.0;
                dp.fresh = 43000.0;
                dp.again = 6000.0;
                dp.estSeconds = 7200.0;
                dp.turnaroundCount = req.filters.includeDeadEnds ? 6 : 0;
                dp.line = {req.start.x, req.start.z, req.start.x + 80.0 * (d == 0 ? 1.0 : -1.0), req.start.z - 60.0, req.start.x, req.start.z};
                sp.days.push_back(std::move(dp));
              }
              co_return sp;
            };
            h320.togglePlanDeadEnds = [&](const SavedPlan& base, bool includeDeadEnds, const PlannerSettings&,
                                          std::function<void(const PlanProgressInfo&)> prog) -> Task<std::optional<SavedPlan>> {
              fastToggleCalls320++;
              if (prog) {
                PlanProgressInfo pi;
                pi.stage = "deadends";
                pi.share = 1.0;
                pi.currentRoute = static_cast<int>(base.days.size());
                pi.estimatedRoutes = static_cast<int>(base.days.size());
                prog(pi);
              }
              SavedPlan out = base;
              out.id = includeDeadEnds ? "city50_v320_on" : "city50_v320_off";
              out.filters.includeDeadEnds = includeDeadEnds;
              for (DayPlan& dp : out.days) dp.turnaroundCount = includeDeadEnds ? 6 : 0;
              co_return out;
            };

            BigMap m320(h320);
            m320.open(dom::body());
            El root320 = dom::body().querySelector(".bigmap");
            El c320 = dom::body().querySelector(".bigmap canvas");
            dom::native::setRect(root320, {0, 0, MW, MH});
            dom::native::setRect(c320, {0, 0, MW, MH});
            settle();

            // 1. Initial City 50 km click -> plans once with strictly monotonic progress!
            El btn320 = root320.querySelector(".bm-city50-btn");
            if (btn320) btn320.click();
            for (int i = 0; i < 30; ++i) {
              plat::native::advance(20.0);
              plat::native::drain();
              plat::native::runFrames();
            }
            bool uiProgMonotonic = (observedProgPcts.size() >= 3);
            for (size_t i = 1; i < observedProgPcts.size(); ++i) {
              if (observedProgPcts[i] < observedProgPcts[i - 1]) uiProgMonotonic = false;
            }
            check(planCalls320 == 1 && uiProgMonotonic,
                  "3.2.0 City 50 km planning progress bar stays strictly monotonic and never jumps backwards");

            // 2. Second click on City 50 km right away -> MUST NOT regenerate; plays pulse animation + already-generated banner!
            if (btn320) btn320.click();
            settle();
            El batch320 = root320.querySelector(".bm-batch-routes-bar");
            El alreadyBanner = root320.querySelector(".bm-batch-already-banner");
            check(planCalls320 == 1 && batch320 && !batch320.hidden() &&
                      batch320.hasClass("bm-batch-already-pulse") && static_cast<bool>(alreadyBanner),
                  "3.2.0 clicking City 50 km when already generated does NOT replan and shows pulse animation + banner");

            // 3. Close the batch bar via X -> reopen pill appears on the live map HUD!
            El closeX320 = root320.querySelector(".bm-batch-close-btn");
            if (closeX320) closeX320.click();
            settle();
            El reopenPill = root320.querySelector(".bm-batch-reopen-pill");
            check(batch320 && batch320.hidden() && reopenPill && !reopenPill.hidden(),
                  "3.2.0 closing City 50 km batch bar keeps a 1-tap reopen pill on the map HUD");

            // 4. Close the ENTIRE map and reopen it -> reopen pill persists and restores the City 50 km window without replanning!
            m320.close();
            m320.open(dom::body());
            El root320b = dom::body().querySelector(".bigmap");
            El c320b = dom::body().querySelector(".bigmap canvas");
            dom::native::setRect(root320b, {0, 0, MW, MH});
            dom::native::setRect(c320b, {0, 0, MW, MH});
            settle();
            El reopenAfterMap = root320b.querySelector(".bm-batch-reopen-pill");
            El city50AfterMap = root320b.querySelector(".bm-city50-btn");
            check(reopenAfterMap && !reopenAfterMap.hidden() && city50AfterMap && city50AfterMap.hasClass("has-batch"),
                  "3.2.0 City 50 km reopen pill and button badge persist even after closing and reopening the map");
            if (reopenAfterMap) reopenAfterMap.click();
            settle();
            El batchRestored = root320b.querySelector(".bm-batch-routes-bar");
            check(planCalls320 == 1 && batchRestored && !batchRestored.hidden() &&
                      root320b.querySelectorAll(".bm-batch-pill").size() == 2,
                  "3.2.0 tapping the reopen pill restores the City 50 km floating window instantly without regenerating");

            // 5. Toggle Dead-Ends OFF -> uses fast incremental toggle (NOT full planMultiDay!), then ON -> 0 ms cache hit!
            El deadToggle = root320b.querySelector(".bm-batch-deadend");
            if (deadToggle) deadToggle.click();
            for (int i = 0; i < 15; ++i) {
              plat::native::advance(20.0);
              plat::native::drain();
              plat::native::runFrames();
            }
            El deadToggleOff = root320b.querySelector(".bm-batch-deadend");
            check(planCalls320 == 1 && fastToggleCalls320 == 1 && deadToggleOff && !deadToggleOff.hasClass("on"),
                  "3.2.0 toggling Dead-Ends OFF uses fast incremental toggle instead of full regeneration");
            if (deadToggleOff) deadToggleOff.click();
            settle();
            El deadToggleBackOn = root320b.querySelector(".bm-batch-deadend");
            check(planCalls320 == 1 && fastToggleCalls320 == 1 && deadToggleBackOn && deadToggleBackOn.hasClass("on"),
                  "3.2.0 toggling Dead-Ends back ON hits the paired cache in 0 ms with zero re-computation");

            // 6. 3.3.1: 1-tap temporary Hide/Show toggle for City 50 km routes (preserves batch with zero replanning!)
            El visBtn = root320b.querySelector(".bm-batch-vis-btn");
            check(static_cast<bool>(visBtn) && !visBtn.hasClass("on"),
                  "3.3.1 City 50 km batch bar exposes a 1-tap Hide/Show routes toggle");
            if (visBtn) visBtn.click();
            settle();
            El visBtnHidden = root320b.querySelector(".bm-batch-vis-btn");
            check(planCalls320 == 1 && visBtnHidden && visBtnHidden.hasClass("on") && batchRestored && !batchRestored.hidden(),
                  "3.3.1 hiding City 50 km lines marks toggle active without closing or discarding the batch");
            if (visBtnHidden) visBtnHidden.click();
            settle();
            El visBtnShown = root320b.querySelector(".bm-batch-vis-btn");
            check(planCalls320 == 1 && visBtnShown && !visBtnShown.hasClass("on"),
                  "3.3.1 showing City 50 km lines restores them instantly without regenerating");

            // 7. 3.3.1: Sign-on-Map opens compact non-obstructive banner, temporarily hides City 50 km lines,
            //    tracks nearby matching signs, and restores lines on close!
            m320.showSign(200.0, 100.0, "Sign 205: Give way", {{240.0, 100.0}, {160.0, 100.0}});
            settle();
            El spotSign = root320b.querySelector(".bm-spot");
            El signActions = root320b.querySelector(".bm-spot-actions");
            El signMore = root320b.querySelector(".bm-spot-more-btn");
            check(m320.signMark.has_value() && m320.otherSignMarks.size() == 2 &&
                      spotSign && !spotSign.hidden() && spotSign.hasClass("bm-spot-sign") &&
                      signActions && signActions.hidden(),
                  "3.3.1 showSign opens compact sign strip with extra actions collapsed and tracks other same signs");
            if (signMore) signMore.click();
            settle();
            El signActionsOpen = root320b.querySelector(".bm-spot-actions");
            check(signActionsOpen && !signActionsOpen.hidden(),
                  "3.3.1 clicking more button in compact sign strip expands extra actions on demand");
            El signClose = root320b.querySelector(".bm-spot-close");
            if (signClose) signClose.click();
            settle();
            check(!m320.signMark.has_value() && m320.otherSignMarks.empty() && spotSign && spotSign.hidden(),
                  "3.3.1 closing sign strip clears sign markers and hides spot bar");
            El visPillAfterSign = root320b.querySelector(".bm-batch-vis-pill");
            check(visPillAfterSign && !visPillAfterSign.hidden() && !visPillAfterSign.hasClass("on"),
                  "3.3.1 closing sign strip restores auto-hidden City 50 km lines and exposes quick map visibility pill");

            // 8. 3.3.1: Toggle floating visibility pill to hide lines (taps pass through to roads underneath!)
            //    and test 1-tap "Can't pass here" button on spotBar adding/removing AvoidRoad cleanly!
            {
              if (visPillAfterSign) visPillAfterSign.click();
              settle();
              El visPillOn = root320b.querySelector(".bm-batch-vis-pill");
              check(visPillOn && visPillOn.hasClass("on"),
                    "3.3.1 tapping floating visibility pill hides City 50 km lines from the map");
              PlannerSettings clearCfg = loadPlannerSettings();
              clearCfg.avoidRoads.clear();
              savePlannerSettings(clearCfg);
              pointer(c320b, "pointerdown", MW * 0.5, MH * 0.5);
              pointer(c320b, "pointerup", MW * 0.5, MH * 0.5);
              settle();
              El blkBtn = root320b.querySelector(".bm-spot-block-btn");
              check(static_cast<bool>(blkBtn) && !blkBtn.hasClass("on"),
                    "3.3.1 tapping a road with hidden batch lines opens spot bar with 1-tap Can't pass here button");
              if (blkBtn) blkBtn.click();
              settle();
              El blkBtnOn = root320b.querySelector(".bm-spot-block-btn");
              const size_t afterBlock = loadPlannerSettings().avoidRoads.size();
              check(afterBlock == 1 && blkBtnOn && blkBtnOn.hasClass("on"),
                    "3.3.1 tapping Can't pass here persists blocked road into avoidRoads");
              if (blkBtnOn) blkBtnOn.click();
              settle();
              const size_t afterUnblock = loadPlannerSettings().avoidRoads.size();
              check(afterUnblock == 0,
                    "3.3.1 tapping Allow road removes the road from avoidRoads");
            }

            m320.close();
          }

          // 11g. 3.3.3: Draggable floating map windows (including folded/minimized Plan a drive & City 50 km bar)
          //      and high-FPS overlapping multi-route rendering optimization (LOD + chunk AABB culling + overdraw cap)
          {
            plat::localStorage().removeItem("drivesim.win.plan");
            plat::localStorage().removeItem("drivesim.win.batch");
            BigMapHost h333 = h307;
            h333.gpsActiveRouteLine = nullptr;
            h333.planMultiDay = [&](MultiDayRequest req, std::function<void(double)> prog) -> Task<std::optional<SavedPlan>> {
              if (prog) prog(1.0);
              SavedPlan sp;
              sp.id = "city50_v333_perf24";
              sp.title = "Baunatal 3.3.3 Perf24";
              sp.kind = "multiday";
              sp.transport = "ebike";
              sp.start = req.start;
              sp.roundTrip = true;
              sp.zone = req.zone;
              sp.totalZoneM = 840000.0;
              sp.coveredZoneM = 820000.0;
              // 24 dense overlapping routes (360 vertices each = 8,640 total vertices) positioned inside
              // the 300x300 m test town: all share a 60-vertex congested depot stem, then fan out into 24 radial petals!
              for (int d = 0; d < 24; ++d) {
                DayPlan dp;
                dp.dayIndex = d;
                dp.title = "Day " + std::to_string(d + 1);
                dp.metres = 48000.0;
                dp.fresh = 44000.0;
                dp.again = 4000.0;
                dp.estSeconds = 7200.0;
                dp.uniqueStreets = 80;
                dp.line.reserve(360 * 2);
                // 60 vertices along shared congested stem (150, 150) -> (180, 150)
                for (int k = 0; k < 60; ++k) {
                  dp.line.push_back(150.0 + static_cast<double>(k) * 0.5);
                  dp.line.push_back(150.0);
                }
                // 240 vertices forming a dense outer radial loop (stays within [10, 290] town reach!)
                const double baseAng = (static_cast<double>(d) / 24.0) * 6.28318530718;
                const double lobeCx = 150.0 + std::cos(baseAng) * 116.0;
                const double lobeCz = 150.0 + std::sin(baseAng) * 116.0;
                for (int k = 0; k < 240; ++k) {
                  const double a = (static_cast<double>(k) / 240.0) * 6.28318530718;
                  dp.line.push_back(lobeCx + std::cos(a) * 22.0);
                  dp.line.push_back(lobeCz + std::sin(a) * 22.0);
                }
                // 60 vertices returning along shared stem
                for (int k = 59; k >= 0; --k) {
                  dp.line.push_back(150.0 + static_cast<double>(k) * 0.5);
                  dp.line.push_back(150.0);
                }
                sp.days.push_back(std::move(dp));
              }
              co_return sp;
            };

            sdlGpuUnderlaySupported = true;
            BigMap m333(h333);
            m333.open(dom::body());
            El root333 = dom::body().querySelector(".bigmap");
            El c333 = dom::body().querySelector(".bigmap canvas");
            const double W3 = 460.0, H3 = 780.0;
            dom::native::setRect(root333, {0, 0, W3, H3});
            dom::native::setRect(c333, {0, 0, W3, H3});
            settle();

            // A. Draggable Plan a drive panel — BOTH folded (minimized) AND unfolded, plus double-tap reset!
            El openPlanBtn = root333.querySelector(".bm-demo");
            if (openPlanBtn) openPlanBtn.click();
            settle();
            El planBox333 = root333.querySelector(".bm-plan");
            El planHead333 = planBox333 ? planBox333.querySelector(".bm-head") : El();
            El foldBtn333 = planBox333 ? planBox333.querySelector(".bm-fold") : El();
            check(planBox333 && !planBox333.hidden() && planHead333 && planHead333.hasClass("bm-drag-handle") &&
                      static_cast<bool>(planHead333.querySelector(".bm-win-grip")),
                  "3.3.3 Plan a drive header exposes drag handle and grip indicator");
            // Minimize (fold) Plan a drive, then drag the minimized title bar to a new screen position!
            if (foldBtn333) foldBtn333.click();
            settle();
            check(planBox333 && planBox333.hasClass("bm-folded"), "3.3.3 Plan a drive folds cleanly");
            dom::native::setRect(planBox333, {8.0, 64.0, 260.0, 48.0});
            pointer(planHead333, "pointerdown", 60.0, 82.0);
            pointer(planHead333, "pointermove", 190.0, 420.0);
            pointer(planHead333, "pointerup", 190.0, 420.0);
            settle();
            check(planBox333.hasClass("bm-moved") && !planBox333.style("left").empty() && !planBox333.style("top").empty() &&
                      plat::localStorage().getItem("drivesim.win.plan").has_value(),
                  "3.3.3 minimized/folded Plan a drive window can be dragged freely and persists its moved position");
            // Unfold button inside the drag handle still works cleanly while keeping moved position!
            if (foldBtn333) foldBtn333.click();
            settle();
            check(!planBox333.hasClass("bm-folded") && planBox333.hasClass("bm-moved"),
                  "3.3.3 tapping fold button inside moved drag handle unfolds window while keeping custom position");
            // Double-tap on the header resets window back to default docked layout
            plat::native::advance(500.0);
            pointer(planHead333, "pointerdown", 200.0, 420.0);
            pointer(planHead333, "pointerup", 200.0, 420.0);
            plat::native::advance(120.0);
            pointer(planHead333, "pointerdown", 200.0, 420.0);
            pointer(planHead333, "pointerup", 200.0, 420.0);
            settle();
            check(!planBox333.hasClass("bm-moved") && !plat::localStorage().getItem("drivesim.win.plan").has_value(),
                  "3.3.3 double-tapping dragged window header resets position back to default docked layout");

            // B. Overlapping 24-route City 50 km rendering optimization:
            //    LOD decimation + congested-stem deduplication + fastInteractive casing skip + chunk viewport culling!
            El city50_333 = root333.querySelector(".bm-city50-btn");
            if (city50_333) city50_333.click();
            for (int i = 0; i < 20; ++i) {
              plat::native::advance(30.0);
              plat::native::drain();
              plat::native::runFrames();
            }
            El batchBar333 = root333.querySelector(".bm-batch-routes-bar");
            El batchHead333 = batchBar333 ? batchBar333.querySelector(".bm-batch-head") : El();
            check(batchHead333 && batchHead333.hasClass("bm-drag-handle"),
                  "3.3.3 floating City 50 km route batch bar is also draggable by its header");

            const GpuMapFrame* gfSettled = sdlGpuUnderlayHook ? sdlGpuUnderlayHook() : nullptr;
            size_t settledVerts = 0;
            size_t settledCased = 0;
            if (gfSettled) {
              for (const GpuMapPolyline& pl : gfSettled->polylines) {
                if (pl.width >= 3.5f) {
                  settledVerts += pl.pts.size() / 2;
                  if (pl.casingWidth > 0.0f) settledCased++;
                }
              }
            }
            // Raw input is 24 * 360 = 8,640 vertices; LOD + overdraw dedup must compress dramatically (< 40% of raw!)
            check(gfSettled && gfSettled->active && settledVerts >= 100 && settledVerts < 3400 && settledCased >= 16,
                  "3.3.3 24 overlapping routes use LOD + stem deduplication (emitted " + std::to_string(settledVerts) +
                      " verts vs 8640 raw, cased=" + std::to_string(settledCased) + ")");

            // Active touch pan gesture on 24 routes skips redundant dark casing pass & keeps 0 CPU canvas calls!
            const Ctx2D gpuCtx333 = Canvas(c333).getContext2D();
            const long callsBefore333 = canvasNative::calls(gpuCtx333);
            pointer(c333, "pointerdown", 230.0, 390.0);
            pointer(c333, "pointermove", 260.0, 405.0);
            plat::native::advance(16.0);
            plat::native::drain();
            plat::native::runFrames();
            const long callsDuring333 = canvasNative::calls(gpuCtx333);
            const GpuMapFrame* gfPan = sdlGpuUnderlayHook ? sdlGpuUnderlayHook() : nullptr;
            size_t panCasedRoutes = 0;
            size_t panVerts = 0;
            if (gfPan) {
              for (const GpuMapPolyline& pl : gfPan->polylines) {
                if (pl.width >= 3.5f) {
                  panVerts += pl.pts.size() / 2;
                  if (pl.casingWidth > 0.0f) panCasedRoutes++;
                }
              }
            }
            pointer(c333, "pointerup", 260.0, 405.0);
            check(callsDuring333 == callsBefore333 && panCasedRoutes == 0 && panVerts > 0 && panVerts <= settledVerts + 200,
                  "3.3.3 active pan on 24 overlapping routes skips redundant casing pass with zero CPU canvas redraws (calls=" +
                      std::to_string(callsDuring333 - callsBefore333) + " cased=" + std::to_string(panCasedRoutes) +
                      " panVerts=" + std::to_string(panVerts) + " settled=" + std::to_string(settledVerts) + ")");

            // Zooming closely onto the NE outer corner (via wheel zoom inside town reach) viewport-culls distant routes!
            plat::native::advance(260.0);
            settle();
            for (int zi = 0; zi < 6; ++zi) {
              dom::Event we;
              we.type = "wheel";
              we.deltaY = -120.0;
              we.clientX = 380.0;
              we.clientY = 240.0;
              dom::native::dispatch(c333, we);
            }
            plat::native::advance(320.0);
            settle();
            const GpuMapFrame* gfZoom = sdlGpuUnderlayHook ? sdlGpuUnderlayHook() : nullptr;
            size_t zoomedRoutePolys = 0;
            if (gfZoom) {
              for (const GpuMapPolyline& pl : gfZoom->polylines) {
                if (pl.width >= 3.5f) zoomedRoutePolys++;
              }
            }
            check(zoomedRoutePolys >= 1 && zoomedRoutePolys <= 10,
                  "3.3.3 zoomed-in viewport AABB culling skips off-screen routes (rendered " +
                      std::to_string(zoomedRoutePolys) + "/24)");

            m333.close();
            sdlGpuUnderlaySupported = false;
            plat::localStorage().removeItem("drivesim.win.plan");
            plat::localStorage().removeItem("drivesim.win.batch");
          }
        }
      }
      plat::native::clearGeolocation();
    }
  }

  // ---- Route minute timecodes ("0m", "1m", "2m", ..., "1h", "1h05") along focused City 50 km route ribbon
  {
    check(formatRouteTimecode(0) == "0m" && formatRouteTimecode(1) == "1m" && formatRouteTimecode(59) == "59m",
          "formatRouteTimecode formats 0m..59m");
    check(formatRouteTimecode(60) == "1h" && formatRouteTimecode(65) == "1h05" && formatRouteTimecode(150) == "2h30",
          "formatRouteTimecode formats >= 60m cleanly as hours+minutes");
    // 10-minute straight route spanning 800 screen px (80 px/min -> step = 1 min -> 0m, 1m, 2m, ...)
    std::vector<double> wLine;
    std::vector<float> sLineZoomIn;
    std::vector<float> sLineZoomOut;
    for (int i = 0; i <= 10; ++i) {
      wLine.push_back(static_cast<double>(i) * 300.0);
      wLine.push_back(0.0);
      sLineZoomIn.push_back(40.0f + static_cast<float>(i) * 80.0f);
      sLineZoomIn.push_back(200.0f);
      sLineZoomOut.push_back(40.0f + static_cast<float>(i) * 14.0f);
      sLineZoomOut.push_back(200.0f);
    }
    const std::vector<RouteTimecode> tcIn = extractRouteTimecodes(wLine, sLineZoomIn, 600.0, 18.0, 900.0, 400.0, false);
    check(tcIn.size() >= 8 && tcIn.front().minute == 0 && tcIn.front().isStart && tcIn[1].minute == 1 && tcIn[2].minute == 2,
          "extractRouteTimecodes emits per-minute markers (0m, 1m, 2m, ...) when zoomed in");
    for (size_t i = 1; i < tcIn.size(); ++i) {
      check(tcIn[i].minute > tcIn[i - 1].minute && std::hypot(tcIn[i].sx - tcIn[i - 1].sx, tcIn[i].sy - tcIn[i - 1].sy) >= 43.9,
            "extractRouteTimecodes strictly increases and declutters adjacent timecodes");
    }
    const std::vector<RouteTimecode> tcOut = extractRouteTimecodes(wLine, sLineZoomOut, 600.0, 18.0, 900.0, 400.0, false);
    check(tcOut.size() >= 2 && tcOut.size() < tcIn.size() && tcOut.front().minute == 0 && tcOut[1].minute >= 5,
          "extractRouteTimecodes adapts interval smoothly when zoomed out");
  }

  if (failures) {
    std::fprintf(stderr, "bigmap_test: %d failed\n", failures);
    return 1;
  }
  std::printf("bigmap_test: ok\n");
  return 0;
}
