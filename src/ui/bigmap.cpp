// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/bigmap.ts @ v1.7.7
#include "ui/bigmap.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>

#include "core/date.h"
#include "core/js.h"
#include "game/history.h"
#include "net/netstats.h"
#include "i18n/unicode.h"
#include "platform/frame.h"
#include "platform/geolocation.h"
#include "platform/intl.h"
#include "platform/json.h"
#include "platform/perflog.h"
#include "platform/plat.h"
#include "platform/sensors.h"
#ifndef __EMSCRIPTEN__
#include "platform/native/canvas_native.h"
#include "platform/native/pageview.h"
#endif
#include "geo/utm.h"
#include "geo/geolocate.h"
#include "ui/mapwindow.h"
#include "ui/lessonroutes.h"

namespace fs {

using dom::El;
using dom::el;

namespace {

/** px per metre: the whole map on a phone … one house filling the screen */
const double MIN_SCALE = 0.012;
const double MAX_SCALE = 4;

/** How roads are drawn, by priority tier (see src/world/types.ts): colour, least width in px, from which zoom on. */
struct RoadClass {
  double min;
  double max;
  const char* color;
  double px;
  double from;
};
const RoadClass CLASSES[4] = {
    {0, 1.5, "#55606b", 0.8, 0.11},
    {2, 2.9, "#aab4bd", 1, 0.045},
    {3, 5.5, "#f1f3f5", 1.6, 0},
    {6, 9, "#f5b942", 2.4, 0},
};

// (2.0: how prominent a place is: MapOverview::placeRank – ui/mapoverview.h)

/** `new Date(iso).getTime()` of a time as toISOString writes it ("2026-11-20T16:30:00.000Z") – NaN: it is none */
double dateOfIso(const std::string& iso) {
  int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0, ms = 0;
  const int n = std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d.%d", &y, &mo, &d, &h, &mi, &s, &ms);
  if (n < 3) return JS_NAN;
  return utcMs(y, mo - 1, d, h, mi, s, ms);
}

/** `date.toLocaleDateString(locale)` ("Invalid Date" for a time that is none, as the browser says) */
std::string dateText(double ms, const std::string& locale) {
  try {
    return plat::formatDate(ms, locale);
  } catch (const plat::IntlError&) {
    return "Invalid Date";
  }
}

/** `date.toLocaleTimeString(locale, { hour: '2-digit', minute: '2-digit' })` */
std::string timeText(double ms, const std::string& locale) {
  try {
    return plat::formatDate(ms, locale, {.hour = "2-digit", .minute = "2-digit"});
  } catch (const plat::IntlError&) {
    return "Invalid Date";
  }
}

const std::vector<MapService> NO_SERVICES;
const std::vector<MapEmergency> NO_EMERGENCIES;
const std::vector<StopSource> NO_STOPS;

// 2.0: the globe of the map's bar ("All regions")
const char* const GLOBE_SVG =
    "<svg viewBox=\"0 0 24 24\" width=\"22\" height=\"22\" aria-hidden=\"true\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.8\" stroke-linecap=\"round\">"
    "<circle cx=\"12\" cy=\"12\" r=\"9.2\"/><ellipse cx=\"12\" cy=\"12\" rx=\"4\" ry=\"9.2\"/><path d=\"M2.8 12h18.4M4.6 7h14.8M4.6 17h14.8\"/></svg>";

/** 3.0.0: live remote-player provider registered by net/online for the big map */
BigMapRemoteProvider gExtraRemoteProvider;

}  // namespace

void setBigMapRemoteProvider(BigMapRemoteProvider fn) { gExtraRemoteProvider = std::move(fn); }
BigMapRemoteProvider getBigMapRemoteProvider() { return gExtraRemoteProvider; }

std::vector<BigMapHost::RemotePlayer> BigMap::remoteList() const {
  if (host.remotePlayers) return host.remotePlayers();
  if (gExtraRemoteProvider) return gExtraRemoteProvider();
  return {};
}

void BigMap::RoadPath::stroke(const Ctx2D& g) const {
  g.beginPath();
  for (size_t i = 0; i < starts.size(); i++) {
    const size_t a = starts[i];
    const size_t b = i + 1 < starts.size() ? starts[i + 1] : xy.size();
    g.polyline(xy.data() + a, (b - a) / 2);
  }
  g.stroke();
}

BigMap::BigMap(BigMapHost host_, std::shared_ptr<WorldLayer> world) : host(std::move(host_)), worldLayer(std::move(world)) {
  // 3.0.9: 180-tile cache & 8 concurrent satellite downloads with coalesced redraws on tile arrival.
  photos = std::make_unique<AerialCache>([this] { onAerialTileLoaded(); }, 180, 8);
  {
    TransitMapHost th;
    th.lang = [this] { return host.lang(); };
    th.source = [this]() -> TransitSource* { return host.transit ? host.transit() : nullptr; };
    th.canWatch = [this] { return static_cast<bool>(host.watch) && (host.canTeleport() || (host.menu && host.menu())); };
    th.watch = [this](const WatchRequest& v) {
      if (host.watch) host.watch(v);
    };
    // 2.6 (lane c): "Ride this line" of the card of a line chosen from the list
    if (host.ride)
      th.ride = [this](const LineRideRequest& r) {
        if (host.ride) host.ride(r);
      };
    if (host.clockTo)
      th.clockTo = [this](const LineRideRequest& r) {
        if (host.clockTo) host.clockTo(r);
      };
    th.redraw = [this] {
      // Skip 1s live-transit tick repaints while user is actively panning/pinching or behind an opaque full-screen panel.
      if (!pointers.empty() || plat::nowMs() < mapGestureUntilMs) return;
      if (planExpanded && planBox && !planBox.hidden() && !plannerCfg.panelTransparent && !zoneSelectMode && !zoneDrawMode && !navMapView && !routePreviewOpen) return;
      invalidateMapSnap();
      redraw();
    };
    // [2.2.3 issue #6 item 9] a line from the list: the map fitted to its way, its number and ends in the panel of the place
    th.fit = [this](const std::vector<float>& way) {
      showAll(way);
      redraw();
    };
    th.note = [this](const std::string& text) { note(text); };
    transit = std::make_unique<TransitLayer>(std::move(th));
  }
  PathDrawHost dh;
  dh.lang = [this] { return host.lang(); };
  dh.roads = [this]() -> const RoadSource* { return host.roads ? host.roads() : nullptr; };
  dh.toWorld = [this](double px, double py) -> std::array<double, 2> {
    const dom::Rect r = canvas.el().getBoundingClientRect();
    return {cx + (px - r.left - r.width / 2) / scale, cz + (py - r.top - r.height / 2) / scale};
  };
  dh.pan = [this](double dx, double dy) {
    cx -= dx / scale;
    cz -= dy / scale;
    redraw();
  };
  dh.zoom = [this](double f, double px, double py) { zoom(f, px, py); };
  dh.redraw = [this] { redraw(); };
  // (while drawing, the map is free: the panel for planning and the small windows step aside)
  dh.mode = [this](bool on) {
    planBox.hidden(on);
    spot.reset();
    spotBar.hidden(true);
    if (transit) transit->closePopup();
    if (transit) transit->showLines(false);   // [2.2.3 issue #6 item 9]
    if (!on) fillPlan();
  };
  dh.drive = [this](const TourPreview& way, bool self) { host.startTrip({}, self, &way); };
  drawer = std::make_unique<PathDrawer>(std::move(dh));
  installOfflineAerialCacheHook();
}

BigMap::~BigMap() {
  *alive = false;
  close();
}

std::string BigMap::t(const std::string& key, const TrParams& params) const { return tr(key, host.lang(), params); }

bool BigMap::canPlanNow() const {
  if (host.canPlan) return host.canPlan();
  return host.canTeleport && host.canTeleport();
}

BigMap::Pointer* BigMap::pointer(int id) {
  for (auto& p : pointers)
    if (p.first == id) return &p.second;
  return nullptr;
}

/** (the search field of the map: `load` of its address picker) */
Task<AddressSearchOf<PlaceHit>> BigMap::loadSearch() {
  const std::shared_ptr<bool> guard = alive;
  AddressIndex* idx = co_await host.loadAddresses();
  if (!*guard) co_return nullptr;
  // 2.0: the names of the roads loaded now (those that come later are noted as they come: noteStreets)
  if (streetsSeen != host.world->edges.size()) {
    std::vector<Edge*> all;
    all.reserve(host.world->edges.count());
    for (Edge* e : host.world->edges)
      if (e) all.push_back(e);
    noteStreets(all);
    streetsSeen = host.world->edges.size();
  }
  co_return [this, guard, idx](const std::string& q, size_t n, const std::optional<AddressIndex::Near>& near) -> std::vector<PlaceHit> {
    if (!*guard) return {};
    // (the favourite places first, among the towns)
    std::vector<TownSource> towns;
    for (const FavouriteRecord& f : loadFavourites()) towns.push_back({f.name, "city", f.x, f.z});
    for (const PlaceJson& p : host.world->json.places) towns.push_back({p.name, p.kind, p.x, p.z});
    const std::vector<StopSource>* stopList = host.stops ? host.stops() : nullptr;
    // (2.0: and the streets of the pieces loaded so far – where the map has no address list, all that is known of its streets)
    const AddressSearch addresses = [this, idx](const std::string& qq, size_t nn, const PlaceNear& nr) {
      std::vector<AddressHit> out = idx ? idx->search(qq, nn, nr) : std::vector<AddressHit>();
      for (AddressHit& h : streets.search(qq, nn, nr)) {
        if (out.size() >= nn) break;
        bool known = false;
        for (const AddressHit& o : out)
          if (normaliseAddress(o.street) == normaliseAddress(h.street)) {
            known = true;
            break;
          }
        if (!known) out.push_back(std::move(h));
      }
      return out;
    };
    std::vector<PlaceHit> hits = searchPlaces(q, towns, stopList ? *stopList : NO_STOPS, addresses, n, near, lineSources());
    // 2.0: the regions of the world, after the places of the loaded map (which make room for them)
    if (worldOn()) {
      const std::string word = t("worldRegion");
      const std::vector<PlaceHit> regions =
          searchRegions(q, regionSources(), 3, [&word](const RegionSource& r) { return (r.country.empty() ? r.name : r.name + ", " + r.country) + " · " + word; }, prefs.regionSort);
      if (!regions.empty()) {
        const size_t room = n > regions.size() ? n - regions.size() : 0;
        if (hits.size() > room) hits.resize(room);
        hits.insert(hits.end(), regions.begin(), regions.end());
      }
    }
    return hits;
  };
}

/** (the address field of the panel for planning: `load` of its address picker) */
Task<AddressSearchOf<AddressHit>> BigMap::loadPlanSearch() {
  AddressIndex* idx = co_await host.loadAddresses();
  if (!idx) co_return nullptr;
  co_return [idx](const std::string& q, size_t n, const std::optional<AddressIndex::Near>& near) { return idx->search(q, n, near); };
}

void BigMap::open(const dom::El& parent, bool closeUp) {
  if (node) return;
  const BigMapHost::Car car = host.car();
  cx = car.x;
  cz = car.z;
  scale = closeUp ? 1.6 : 0.22;
  spot.reset();
  // 2.1.2: the order of the regions may have been chosen in the settings meanwhile
  prefs.regionSort = loadMapPrefs().regionSort;
  prefs.searchSort = loadMapPrefs().searchSort;   // 2.1.3

  El o = el("div", "overlay bigmap");
  o.toggleClass("bm-light", prefs.style == "light");   // 2.0
  canvas = Canvas(el("canvas"));
  canvas.el().tabIndex(0);
  El top = el("div", "bm-top");
  El title = el("div", "bm-title");
  title.append(el("b", "", t("mapTitle")), el("small", "", t(host.canTeleport() || (host.menu && host.menu()) ? "mapHint" : "mapHintLesson")));
  El tools = el("div", "bm-tools");
  const auto button = [](const std::string& label, const std::string& title2, std::function<void()> fn, const std::string& cls = "") {
    El b = el("button", trim("btn ghost " + cls), label);
    b.type("button");
    b.title(title2);
    b.setAttribute("aria-label", title2);
    b.onclick(std::move(fn));
    return b;
  };
  tools.append(
      button("◎", t("mapCentre"),
             [this] {
               const BigMapHost::Car c = host.car();
               cx = c.x;
               cz = c.z;
               if (scale < 0.12) scale = 0.22;
               redraw();
             }),
      button("+", "+", [this] { zoom(1.6); }), button("−", "−", [this] { zoom(1 / 1.6); }), button("✕", t("realityClose"), [this] { host.close(); }, "bm-close"));
  // a place to look for – a town, a stop, a street, an address – and where the player is: the map goes there
  AddressPickerOptions<PlaceHit> so;
  so.placeholder = t("mapSearch");
  so.loading = t("realityLoading");
  so.none = t("addressNone");
  so.load = [this] { return loadSearch(); };
  so.near = [this]() -> std::optional<AddressIndex::Near> { return AddressIndex::Near{cx, cz}; };
  // 2.0: every town of the map before anything is typed; the online place search once typing pauses (unless switched off)
  so.browse = [this] { return browsePlaces(); };
  // (asked a moment later: the map may be gone by then)
  so.online = [this, guard = alive](std::string q) { return *guard ? searchOnline(std::move(q)) : noPlaces(); };
  so.onlineOn = [this] { return prefs.online; };
  so.onlineNote = t("map2.onlineCredit");
  so.searching = t("map2.searching");
  so.dim = [](const PlaceHit& h) { return h.what == "far"; };
  // 2.1.3 (issue #2 item 9): the hits in the order the player chooses – as found (the best fits first), nearest to
  // the vehicle (or whoever is played) first, A–Z, by kind; the choice is kept with the map's own preferences
  for (const std::string& id : SEARCH_SORTS) so.sorts.push_back({id, t(id.empty() ? "map2.sortBest" : "map2.sort." + id)});
  so.sortTitle = t("map2.sort");
  so.sortNow = [this] { return prefs.searchSort; };
  so.setSort = [this](const std::string& id) {
    prefs.searchSort = id;
    saveMapPrefs(prefs);
  };
  so.sortHits = [this](std::vector<PlaceHit>& hits) {
    const BigMapHost::Car c = host.car();
    sortPlaceHits(hits, prefs.searchSort, c.x, c.z);
  };
  so.pick = [this](const PlaceHit& hit) {
    searchInput.value("");
    searchInput.blur();
    // 2.0: a place the online search found in another region: that region chosen, the map at the place (its schema comes)
    if (hit.what == "regionPlace") {
      showRegion(hit.region);
      cx = hit.x;
      cz = hit.z;
      scale = std::max(scale, 0.02);
      redraw();
      return;
    }
    // 2.0: … or where the game has no map: the world there
    if (hit.what == "far") {
      cx = hit.x;
      cz = hit.z;
      if (worldOn()) scale = std::min(scale, WorldLayer::WORLD_SCALE * 0.5);
      redraw();
      return;
    }
    // 2.0: a region: shown on the world, and selected
    if (hit.what == "region") {
      showRegion(hit.region);
      return;
    }
    // (a line: show its whole way and go to where it runs)
    if (hit.what == "line" && hit.line) {
      const LineSource& l = *hit.line;
      if (transit) transit->showLine(l.kind, l.index, "#e3000f");
      goTo(l.x, l.z, 0.5, hit.label);
      return;
    }
    goTo(hit.x, hit.z, hit.exact || !hit.street.empty() ? 1.2 : 0.3, hit.label);
  };
  const AddressPicker search = addressPicker<PlaceHit>(std::move(so));
  searchInput = search.input;
  search.node.addClass("bm-search");
  El me = button("⌖", t("myLocation"), nullptr);
  me.onclick([this, me] { locateMe(me).detach(); });
  tools.prepend(me);
  // 2.0: every region there is – the globe goes to them all, and back (hidden until the world is there)
  worldBtn = button("", t("worldAll"), [this] { showAllRegions(); }, "bm-world");
  worldBtn.innerHTML(GLOBE_SVG);
  worldBtn.setAttribute("aria-pressed", "false");
  worldBtn.hidden(!worldOn());
  me.after(worldBtn);
  // 2.0: the light map or the dark one
  styleBtn = button("◐", t("map2.style"), [this] { setStyle(prefs.style == "light" ? "dark" : "light"); }, "bm-style");
  styleBtn.setAttribute("aria-pressed", prefs.style == "light" ? "true" : "false");
  worldBtn.after(styleBtn);
  // 3.1.3: North-Up compass (resets manual rotation & shows current heading) + 2.5D tilt toggle right in the main map toolbar
  compassBtn = button("N↑", t("map2.compassReset"),
                      [this] {
                        setMapRotationRad(0.0);
                      },
                      "bm-compass-btn");
  styleBtn.after(compassBtn);
  tiltToolbarBtn = button("2.5D", t("map2.toggle25d"),
                          [this] {
                            const bool nextOn = navTiltTarget <= 0.04;
                            navPitch25d = nextOn;
                            syncNavCamMode();
                            animateNavTiltTo(nextOn ? std::clamp(navTiltMax, 0.25, 1.0) : 0.0, false);
                            if (node) node.toggleClass("bm-nav-25d", nav25dActive());
                            updateCompassButton();
                            redraw();
                          },
                          "bm-tilt-btn");
  compassBtn.after(tiltToolbarBtn);
  top.append(title, search.node, tools);

  El bottom = el("div", "bm-bottom");
  El pathToggle = el("label", "bm-check");
  El box = el("input");
  box.type("checkbox");
  box.checked(showPath);
  box.onchange([this, box] {
    showPath = box.checked();
    invalidateMapSnap();
    redraw();
  });
  El pathInfo = el("span");
  const std::function<void()> describe = [this, pathInfo] {
    const double km = host.path->length() / 1000;
    pathInfo.textContent(km >= 0.05 ? t("mapPath") + " (" + formatUnit(km, Unit::Kilometer, host.lang(), 1) + ")" : t("mapPath"));
  };
  describe();
  pathToggle.append(box, pathInfo);
  El clear = button(t("mapClearPath"), t("mapClearPath"), [this, describe] {
    host.path->clear();
    describe();
    invalidateMapSnap();
    redraw();
  });
  // the scale, and whose photographs these are
  El scaleBox = el("div", "bm-scale");
  scaleBar = el("i");
  scaleText = el("span");
  credit = el("small");
  scaleBox.append(scaleText, scaleBar, credit);
  // aerial photographs: ticking the box is the player's word that they may be fetched
  // (2.0: the box is in the panel of layers – aerialSwitch(), ui/bigmap_aerial.cpp)
  bottom.append(scaleBox, pathToggle, clear);
  if (host.transit && transit) bottom.append(transit->toggle());
  // [2.2.3 issue #6 item 9] every line of public transport the map knows, as a list: a tap shows its way
  if (host.transit && transit)
    bottom.append(button(
        t("transitLines"), t("transitLines"),
        [this] {
          const bool on = !transit->linesOpen();
          if (on) planBox.hidden(true);
          transit->showLines(on);
        },
        "bm-lbtn"));
  // which layers are shown: structured into Map Layers vs Search & Region List so every control is clear
  El layersBox = el("div", "bm-layers");
  El layersBtn = button(t("mapLayers"), t("mapLayers"), [layersBox] { layersBox.hidden(!layersBox.hidden()); });
  layersBox.hidden(true);
  {
    El mapSec = el("div", "bm-layers-sec");
    mapSec.append(el("span", "bm-layers-head", t("mapLayers.onMap")));
    El mapGrid = el("div", "bm-layers-grid");
    for (const LayerId id : LAYERS) {
      El l = el("label", "bm-check");
      El box2 = el("input");
      box2.type("checkbox");
      box2.checked(layers[id]);
      box2.onchange([this, id, box2] {
        layers[id] = box2.checked();
        saveLayers(layers);
        invalidateMapSnap();
        redraw();
      });
      l.append(box2, el("span", "", t(layerKey(id))));
      mapGrid.append(l);
    }
    if (photos) mapGrid.append(aerialSwitch());
    if (host.exportSource) {
      El l = el("label", "bm-check");
      El box2 = el("input");
      box2.type("checkbox");
      box2.checked(showSavedOfflineLayerAlways);
      box2.onchange([this, box2] {
        showSavedOfflineLayerAlways = box2.checked();
        if (showSavedOfflineLayerAlways) showSavedOfflineOnMap = true;
        invalidateMapSnap();
        redraw();
      });
      l.append(box2, el("span", "", t("mapExport.layerToggle")));
      mapGrid.append(l);
    }
    mapSec.append(mapGrid);
    // 3.1.3: Duplicate Day/Night map style switch inside Map Layers for effortless switching anywhere
    {
      const bool isLight = (prefs.style == "light");
      layersThemeBtn = el("button", isLight ? "btn ghost bm-layers-theme-btn on" : "btn ghost bm-layers-theme-btn",
                          isLight ? ("🌙 " + t("navView.nightTheme")) : ("☀ " + t("navView.dayTheme")));
      layersThemeBtn.type("button");
      layersThemeBtn.setAttribute("aria-pressed", isLight ? "true" : "false");
      layersThemeBtn.onclick([this] { setStyle(prefs.style == "light" ? "dark" : "light"); });
      mapSec.append(layersThemeBtn);
    }
    layersBox.append(mapSec);
  }
  // 2.0 / 2.1.2 / 3.1.2: Search & Region List settings separated clearly from visual map layers
  {
    El searchSec = el("div", "bm-layers-sec bm-layers-search");
    searchSec.append(el("span", "bm-layers-head", t("mapLayers.searchAndRegions")));
    {
      El l = el("label", "bm-check");
      El box2 = el("input");
      box2.type("checkbox");
      box2.checked(prefs.online);
      box2.onchange([this, box2] {
        prefs.online = box2.checked();
        saveMapPrefs(prefs);
      });
      l.append(box2, el("span", "", t("map2.online")));
      searchSec.append(l);
    }
    El row = el("div", "bm-region-sort");
    row.setAttribute("role", "group");
    row.setAttribute("aria-label", t("region.sort"));
    row.append(el("span", "", t("region.sort")));
    auto chips = std::make_shared<std::vector<std::pair<std::string, El>>>();
    const std::pair<const char*, const char*> ORDERS[] = {{"", "region.sortListed"}, {"az", "region.sortAZ"}, {"za", "region.sortZA"}};
    for (const auto& [id, key] : ORDERS) {
      El b = el("button", "btn chip", t(key));
      b.type("button");
      const std::string order = id;
      b.onclick([this, order, all = chips] {
        prefs.regionSort = order;
        saveMapPrefs(prefs);
        for (const auto& [cid, c] : *all) {
          c.toggleClass("on", cid == order);
          c.setAttribute("aria-pressed", cid == order ? "true" : "false");
        }
      });
      b.toggleClass("on", order == prefs.regionSort);
      b.setAttribute("aria-pressed", order == prefs.regionSort ? "true" : "false");
      chips->push_back({order, b});
      row.append(b);
    }
    searchSec.append(row);
    searchSec.append(el("small", "bm-region-sort-hint", t("region.sortHint")));
    layersBox.append(searchSec);
  }
  bottom.append(layersBtn, layersBox);
  // 3.0.0 / 3.1.2: Google Maps / CoMaps-grade Offline Map Areas manager & .tar exporter
  exportCard = el("div", "bm-export");
  exportCard.hidden(true);
  if (host.exportSource) {
    exportBtn = button(
        t("mapExport.btn"), t("mapExport.btn"),
        [this] { setExportMode(!exportMode); },
        "bm-export-btn");
    exportBtn.setAttribute("aria-pressed", "false");
    bottom.append(exportBtn);

    El exHead = el("div", "bm-export-head");
    El exHeadTools = el("div", "bm-head-tools");
    exportCollapseBtn = el("button", "bm-tool bm-export-collapse", "▾");
    exportCollapseBtn.type("button");
    exportCollapseBtn.title(t("mapExport.collapsePanel"));
    exportCollapseBtn.setAttribute("aria-label", t("mapExport.collapsePanel"));
    exportCollapseBtn.setAttribute("aria-expanded", "true");
    exportCollapseBtn.onclick([this] { setExportCollapsed(!exportCollapsed); });
    El exClose = el("button", "bm-x", "✕");
    exClose.type("button");
    exClose.setAttribute("aria-label", t("realityClose"));
    exClose.onclick([this] { setExportMode(false); });
    exHeadTools.append(exportCollapseBtn, exClose);
    exHead.append(el("b", "", "📥 " + t("mapExport.title")), exHeadTools);

    exportMiniBarEl = el("div", "bm-export-mini");
    exportMiniBarEl.hidden(true);

    exportTabsEl = el("div", "bm-export-tabs");
    exportTabDlBtn = el("button", "btn ghost chip bm-export-tab on", t("mapExport.tabDownload"));
    exportTabDlBtn.type("button");
    exportTabDlBtn.onclick([this] {
      if (exportTab == "download") return;
      exportTab = "download";
      renderExportCard();
      redraw();
    });
    exportTabSavedBtn = el("button", "btn ghost chip bm-export-tab", t("mapExport.tabSaved", {{"n", 0.0}}));
    exportTabSavedBtn.type("button");
    exportTabSavedBtn.onclick([this] {
      if (exportTab == "saved") return;
      exportTab = "saved";
      renderExportCard();
      redraw();
    });
    exportTabsEl.append(exportTabDlBtn, exportTabSavedBtn);

    exportBodyEl = el("div", "bm-export-body");
    exportCard.append(exHead, exportMiniBarEl, exportTabsEl, exportBodyEl);
    makeWindowDraggable(exportCard, exHead, o, "drivesim.win.export");
  }
  // a drive is planned here: places by a tap on the map or by their address, or a tour of the streets
  planBox = el("div", "bm-plan bm-plan-shell");
  planBox.hidden(true);
  if (canPlanNow()) {
    El planBtn = button(
        t("planTitle"), t("planTitle"),
        [this] {
          const bool opening = planBox.hidden();
          if (opening) {
            setNavMapView(false);
            closeRoutePreview(false);
            closeBatchRoutesBar(false);
          }
          planBox.hidden(!opening);
          if (transit && opening) transit->showLines(false);   // [2.2.3 issue #6 item 9]
          if (opening) {
            applyPlanViewPrefs();
            fillPlan();
          } else {
            if (plannerCfg.panelVertical && !(host.gpsNavState && host.gpsNavState().active)) {
              plat::setScreenOrientation("auto");
            }
            updateBatchReopenUi();
            redraw();
          }
          if (opening) updateBatchReopenUi();
        },
        "bm-demo");
    scaleBox.after(planBtn);
    openNavTopBtn = button(
        "🧭 " + t("navView.openBtn"), t("navView.openBtn"),
        [this] {
          const bool gpsOn = host.gpsNavState && host.gpsNavState().active;
          if (gpsOn) {
            setNavMapView(true);
            return;
          }
          if (tour || (previewPlan && !previewPlan->days.empty()) || !stops.empty()) {
            openRoutePreview();
            return;
          }
          planTab = "gps";
          planBox.hidden(false);
          applyPlanViewPrefs();
          fillPlan();
          updateBatchReopenUi();
          redraw();
        },
        "bm-open-nav-btn");
    planBtn.after(openNavTopBtn);
    city50TopBtn = button("🏙 " + t("zone.city50Btn"), t("zone.city50Hint"), [this] { openCity50kmPlanner(); }, "bm-city50-btn");
    openNavTopBtn.after(city50TopBtn);
  }
  spotBar = el("div", "bm-spot");
  spotBar.hidden(true);
  // 2.0: the card of a region (its name, its country, "Open this map"): in the column, where the place panel is
  regionBar = el("div", "bm-spot bm-region");
  regionBar.hidden(true);
  chosen.reset();
  worldBack.reset();
  worldFar = false;
  // Everything on top of the map stands in one column – the title and the tools, the panel for
  // planning (it takes what room is left, and scrolls), the chosen place, the switches – so that
  // nothing lies over anything else, however small the screen is.
  El ui = el("div", "bm-ui");
  El mid = el("div", "bm-mid");
  mid.append(planBox);
  // [2.2.3 issue #6 item 9] (the list of lines: where the panel for planning is, one of the two at a time)
  if (transit) {
    transit->showLines(false);
    mid.append(transit->linesPanel());
  }
  // 3.0.3: interactive Zone selector banner + Rain / Touch Screen Lock shield
  // 3.0.6: Live Navigator map-view HUD (top guidance + live replan drawer + bottom dock) & Pre-Trip Route Preview/Editor sheet
  zoneBar = el("div", "bm-zonebar");
  zoneBar.hidden(true);
  navTopBar = el("div", "bm-nav-top");
  navTopBar.hidden(true);
  navReplanBox = el("div", "bm-nav-replan");
  navReplanBox.hidden(true);
  navDockBar = el("div", "bm-nav-dock");
  navDockBar.hidden(true);
  navFabBox = el("div", "bm-nav-fab");
  navFabBox.hidden(true);
  navSpeedoBox = el("div", "bm-nav-speedo");
  navSpeedoBox.hidden(true);
  navHorizonEl = el("div", "bm-nav-horizon");
  navHorizonEl.hidden(true);
  navToastEl = el("div", "bm-nav-toast");
  navToastEl.hidden(true);
  navToastEl.setAttribute("role", "status");
  navToastEl.setAttribute("aria-live", "polite");
  routePreviewBar = el("div", "bm-preview-sheet");
  routePreviewBar.hidden(true);
  trackPreviewBar = el("div", "bm-preview-sheet bm-track-preview-bar");
  trackPreviewBar.hidden(true);
  batchFloatBar = el("div", "bm-batch-float-bar");
  batchFloatBar.hidden(true);
  batchReopenPill = el("button", "bm-batch-reopen-pill");
  batchReopenPill.type("button");
  batchReopenPill.hidden(true);
  batchReopenPill.onclick([this] { reopenLastBatchRoutes(false); });
  batchVisPill = el("button", "bm-batch-vis-pill");
  batchVisPill.type("button");
  batchVisPill.hidden(true);
  batchVisPill.onclick([this] { setBatchLinesHidden(!batchLinesHidden, true); });
  batchFloatBar.append(batchReopenPill, batchVisPill);
  batchRoutesBar = el("div", "bm-preview-sheet bm-batch-routes-bar");
  batchRoutesBar.hidden(true);
  routePickPopup = el("div", "bm-preview-sheet bm-route-pick-popup");
  routePickPopup.hidden(true);
  rainLockOverlay = el("div", "bm-rain-lock");
  rainLockOverlay.hidden(true);
  rainLockOverlay.setAttribute("role", "dialog");
  rainLockOverlay.setAttribute("aria-modal", "true");
  rainHudBox = el("div", "bm-rain-hud");
  El unlockBtn = el("button", "bm-rain-unlock");
  unlockBtn.type("button");
  rainFillEl = el("div", "bm-rain-fill");
  unlockBtn.append(rainFillEl, el("span", "", "🔓 " + t("rainLock.holdUnlock")));
  unlockBtn.on("pointerdown", [this, unlockBtn](dom::Event& e) {
    e.preventDefault();
    e.stopPropagation();
    unlockBtn.setPointerCapture(e.pointerId);
    startRainHold(e.pointerId, e.clientX, e.clientY);
  });
  unlockBtn.on("pointermove", [this](dom::Event& e) {
    if (!rainHolding || e.pointerId != rainHoldPointerId) return;
    if (std::hypot(e.clientX - rainHoldDownX, e.clientY - rainHoldDownY) > 28.0) cancelRainHold();
  });
  const dom::Handler endHold = [this](dom::Event& e) {
    if (rainHolding && e.pointerId == rainHoldPointerId) cancelRainHold();
  };
  unlockBtn.on("pointerup", endHold);
  unlockBtn.on("pointercancel", endHold);
  // Absorb stray raindrop taps anywhere else on the rain shield
  rainLockOverlay.on("pointerdown", [](dom::Event& e) {
    e.preventDefault();
    e.stopPropagation();
  });
  rainLockOverlay.append(rainHudBox, unlockBtn);

  ui.append(top, zoneBar, navTopBar, mid, navReplanBox, navDockBar, routePreviewBar, trackPreviewBar, routePickPopup, batchFloatBar, batchRoutesBar, spotBar, bottom);
  spotBar.after(regionBar);   // 2.0
  regionBar.after(exportCard);  // 3.0.0
  o.append(canvas.el(), navHorizonEl, ui, navFabBox, navSpeedoBox, navToastEl, rainLockOverlay);
  parent.append(o);
  node = o;
  gpuFrame = GpuMapFrame{};
  gpuBaseValid = false;
  gpuAerialRefreshOnly = false;
  batchRoutesBarOpen = false;
  batchSoloMode = false;
  batchListExpanded = false;
  batchLinesHidden = false;
  batchLinesAutoHiddenForSign = false;
  signActionsExpanded = false;
  otherSignMarks.clear();
  routePickCandidates.clear();
  lastRouteBadges.clear();
  // 3.1.8: Warm-load bikeable OSM footpaths around current map centre when cycling/walking/footpaths enabled
  if (host.requestOsmBikePaths &&
      (plannerCfg.transport == "bicycle" || plannerCfg.transport == "ebike" || plannerCfg.transport == "foot" ||
       plannerCfg.filters.includeFootpaths)) {
    host.requestOsmBikePaths(cx - 2200.0, cz - 2200.0, cx + 2200.0, cz + 2200.0);
  }
  lastNavHorizonOpacity.clear();
  lastNavHorizonShown = false;
#ifndef __EMSCRIPTEN__
  if (useGpuMap()) {
    o.addClass("bm-gpu-underlay");
    o.style("background", "transparent");
    pageview::setGpuCanvas(canvas.el().handle());
    sdlGpuUnderlayHook = [this]() -> const GpuMapFrame* { return &gpuFrame; };
    gpuHookOwned = true;
  }
#endif
  drawLayoutRetries = 0;
  mapSnapValid = false;
  mapGestureActive = false;
  mapGestureUntilMs = 0.0;
  mapSettlePending = false;
  mapAerialRedrawPending = false;
  snapPitchY = 1.0;
  snapTimeMs = 0.0;
  lastScaleBarW.clear();
  lastNavFabKey.clear();
  lastNavSpeedoKey.clear();
  lastNavTopStructKey.clear();
  lastNavDockKey.clear();
  lastNavSpeedoStructKey.clear();
  lastBatchReopenUiKey.clear();
  updateBatchReopenUi();
  navTopArrowEl = El();
  navTopHeadEl = El();
  navTopSubEl = El();
  navTopThenEl = El();
  navTopFixAgeEl = El();
  navTopProgFillEl = El();
  navTopPaceTextEl = El();
  navTopHomeTextEl = El();
  navSpeedoDialEl = El();
  navSpeedoValEl = El();
  navSpeedoLimEl = El();
  navSpeedoRoadEl = El();
  lastNavTopHeadStr.clear();
  lastNavTopSubStr.clear();
  lastNavTopArrowStr.clear();
  lastNavTopThenStr.clear();
  lastNavTopFixAgeStr.clear();
  lastNavTopProgW.clear();
  lastNavTopPaceStr.clear();
  lastNavTopHomeStr.clear();
  lastGpsDrawInit = false;
  navTilt = 0.0;
  navTiltStart = 0.0;
  navTiltTarget = 0.0;
  navTiltStartMs = 0.0;
  navTiltLastMs = 0.0;
  navTiltElapsedMs = 0.0;
  navTiltRaf = 0;
  mapUserRotRad = 0.0;
  pinchAngle = 0.0;
  pinchMidY = 0.0;
  shiftDragOrient = false;
  cachedFavsValid = false;
  lastImuUiMs = -1e9;
  gpsBannerArrowEl = El();
  gpsBannerAgeEl = El();
  loadSpeedoPos();
  bindSpeedoDrag();
  updateNavAccessButton();
  updateCompassButton();
  // the small window of a tram, a bus or a stop (before the switches); the bar for drawing a way (under the title)
  if (transit) transit->attach(ui, bottom);
  drawer->attach(o, canvas.el(), ui, top);
  ungrip = addGrip(planBox, t("winResize"));

  const El c = canvas.el();
  c.on("contextmenu", [this, c](dom::Event& e) {
    e.preventDefault();
    const dom::Rect r = c.getBoundingClientRect();
    if (transit) transit->closePopup();
    const auto [wx, wz] = screenToWorld(e.clientX - r.left, e.clientY - r.top, r.width, r.height);
    showSpot(wx, wz);
  });
  c.on("pointerdown", [this, c](dom::Event& e) {
    c.setPointerCapture(e.pointerId);
    if (Pointer* p = pointer(e.pointerId)) *p = {e.clientX, e.clientY};
    else pointers.emplace_back(e.pointerId, Pointer{e.clientX, e.clientY});
    if (pointers.size() == 1) {
      moved = 0;
      shiftDragOrient = e.shiftKey && !zoneDrawMode && !exportMode && !zoneSelectMode;
      if (zoneDrawMode) {
        const dom::Rect r = c.getBoundingClientRect();
        const auto [wx, wz] = screenToWorld(e.clientX - r.left, e.clientY - r.top, r.width, r.height);
        lassoPoints.clear();
        lassoPoints.push_back(wx);
        lassoPoints.push_back(wz);
        lassoDrawing = true;
        exportDrag = 0;
        zoneDrag = 0;
      } else {
        exportDrag = (exportMode && !exporting) ? hitExportHandle(e.clientX, e.clientY) : 0;
        zoneDrag = zoneSelectMode ? hitZoneHandle(e.clientX, e.clientY) : 0;
      }
    } else {
      exportDrag = 0;
      zoneDrag = 0;
      lassoDrawing = false;
      shiftDragOrient = false;
    }
    pinch = 0;
    pinchAngle = 0;
    pinchMidY = 0;
  });
  c.on("pointermove", [this](dom::Event& e) {
    Pointer* p = pointer(e.pointerId);
    if (!p) return;
    const double dx = e.clientX - p->x;
    const double dy = e.clientY - p->y;
    p->x = e.clientX;
    p->y = e.clientY;
    if (pointers.size() == 1) {
      moved += std::abs(dx) + std::abs(dy);
      if (zoneDrawMode && lassoDrawing) {
        const dom::Rect r = canvas.el().getBoundingClientRect();
        const auto [wx, wz] = screenToWorld(e.clientX - r.left, e.clientY - r.top, r.width, r.height);
        if (lassoPoints.size() < 2 ||
            std::hypot(wx - lassoPoints[lassoPoints.size() - 2], wz - lassoPoints.back()) >= (10.0 / std::max(0.01, scale))) {
          lassoPoints.push_back(wx);
          lassoPoints.push_back(wz);
        }
      } else if (shiftDragOrient) {
        // Desktop Shift+drag: horizontal rotates the map, vertical smoothly tilts 2D <-> 2.5D
        setMapRotationRad(mapUserRotRad + dx * 0.008);
        adjustTiltAngle(-dy * 0.0045);
        markMapGesture(140.0);
      } else if (zoneSelectMode && zoneDrag != 0) {
        const dom::Rect r = canvas.el().getBoundingClientRect();
        const auto [w0x, w0z] = screenToWorld(e.clientX - dx - r.left, e.clientY - dy - r.top, r.width, r.height);
        const auto [w1x, w1z] = screenToWorld(e.clientX - r.left, e.clientY - r.top, r.width, r.height);
        const double wx = w1x - w0x;
        const double wz = w1z - w0z;
        if (zoneSpec.kind == "circle") {
          if (zoneDrag == 5) {
            zoneSpec.cx += wx;
            zoneSpec.cz += wz;
          } else if (zoneDrag == 6) {
            zoneSpec.radiusM = std::clamp(std::hypot(w1x - zoneSpec.cx, w1z - zoneSpec.cz), 200.0, 50000.0);
          }
          zoneSpec.minX = zoneSpec.cx - zoneSpec.radiusM;
          zoneSpec.maxX = zoneSpec.cx + zoneSpec.radiusM;
          zoneSpec.minZ = zoneSpec.cz - zoneSpec.radiusM;
          zoneSpec.maxZ = zoneSpec.cz + zoneSpec.radiusM;
        } else if (zoneSpec.kind == "box") {
          constexpr double MIN_SPAN = 300.0;
          if (zoneDrag == 5) {
            zoneSpec.minX += wx;
            zoneSpec.maxX += wx;
            zoneSpec.minZ += wz;
            zoneSpec.maxZ += wz;
          } else {
            if (zoneDrag == 1 || zoneDrag == 3) zoneSpec.minX = std::min(zoneSpec.maxX - MIN_SPAN, zoneSpec.minX + wx);
            if (zoneDrag == 2 || zoneDrag == 4) zoneSpec.maxX = std::max(zoneSpec.minX + MIN_SPAN, zoneSpec.maxX + wx);
            if (zoneDrag == 1 || zoneDrag == 2) zoneSpec.minZ = std::min(zoneSpec.maxZ - MIN_SPAN, zoneSpec.minZ + wz);
            if (zoneDrag == 3 || zoneDrag == 4) zoneSpec.maxZ = std::max(zoneSpec.minZ + MIN_SPAN, zoneSpec.maxZ + wz);
          }
          zoneSpec.cx = 0.5 * (zoneSpec.minX + zoneSpec.maxX);
          zoneSpec.cz = 0.5 * (zoneSpec.minZ + zoneSpec.maxZ);
        }
        updateZoneBar();
      } else if (exportMode && exportDrag != 0) {
        const dom::Rect r = canvas.el().getBoundingClientRect();
        const auto [w0x, w0z] = screenToWorld(e.clientX - dx - r.left, e.clientY - dy - r.top, r.width, r.height);
        const auto [w1x, w1z] = screenToWorld(e.clientX - r.left, e.clientY - r.top, r.width, r.height);
        const double wx = w1x - w0x;
        const double wz = w1z - w0z;
        constexpr double MIN_SPAN = 500.0;
        if (exportDrag == 5) {
          exportBox.minX += wx;
          exportBox.maxX += wx;
          exportBox.minZ += wz;
          exportBox.maxZ += wz;
        } else {
          if (exportDrag == 1 || exportDrag == 3) exportBox.minX = std::min(exportBox.maxX - MIN_SPAN, exportBox.minX + wx);
          if (exportDrag == 2 || exportDrag == 4) exportBox.maxX = std::max(exportBox.minX + MIN_SPAN, exportBox.maxX + wx);
          if (exportDrag == 1 || exportDrag == 2) exportBox.minZ = std::min(exportBox.maxZ - MIN_SPAN, exportBox.minZ + wz);
          if (exportDrag == 3 || exportDrag == 4) exportBox.maxZ = std::max(exportBox.minZ + MIN_SPAN, exportBox.maxZ + wz);
        }
        updateExportCard();
      } else {
        const double effS = activeEffScale();
        const double pyScale = activePitchScaleY();
        const double gx = dx / effS;
        const double gy = (dy / pyScale) / effS;
        const double rotRad = activeMapRotationRad();
        if (std::abs(rotRad) > 1e-4) {
          const double cR = std::cos(rotRad);
          const double sR = std::sin(rotRad);
          cx -= gx * cR - gy * sR;
          cz -= gx * sR + gy * cR;
        } else {
          cx -= gx;
          cz -= gy;
        }
        if (navMapView && !navFreePan && moved > 12.0) {
          navFreePan = true;
          showNavToast(t("navView.followPaused"));
          renderNavMapOverlay();
        }
        markMapGesture(140.0);
      }
    } else if (pointers.size() == 2) {
      // 3.1.3: two-finger pinch-to-zoom, two-finger twist-to-rotate, and two-finger parallel vertical drag to adjust 2.5D tilt!
      const Pointer a = pointers[0].second;
      const Pointer b = pointers[1].second;
      const double d = std::hypot(a.x - b.x, a.y - b.y);
      const double ang = std::atan2(b.y - a.y, b.x - a.x);
      const double midY = 0.5 * (a.y + b.y);
      if (pinch > 0 && d > 0) {
        if (navMapView) navAutoZoom = false;
        markMapGesture(160.0);
        double dAng = ang - pinchAngle;
        while (dAng > M_PI) dAng -= 2.0 * M_PI;
        while (dAng < -M_PI) dAng += 2.0 * M_PI;
        const double dMidY = midY - pinchMidY;
        const double ratio = d / pinch;
        const bool parallelTilt = std::abs(dMidY) > 1.2 && std::abs(ratio - 1.0) < 0.045 &&
                                  std::abs(dAng) < 0.05 && std::abs(a.y - b.y) < std::max(80.0, d * 0.72);
        if (parallelTilt) {
          adjustTiltAngle(-dMidY * 0.0042);
        } else {
          if (std::abs(dAng) > 0.003) setMapRotationRad(mapUserRotRad - dAng);
          zoom(ratio, (a.x + b.x) / 2, (a.y + b.y) / 2);
        }
      }
      pinch = d;
      pinchAngle = ang;
      pinchMidY = midY;
      moved += 100;
    }
    redraw();
  });
  const dom::Handler up = [this](dom::Event& e) {
    bool had = false;
    for (size_t i = 0; i < pointers.size(); i++)
      if (pointers[i].first == e.pointerId) {
        pointers.erase(pointers.begin() + static_cast<long>(i));
        had = true;
        break;
      }
    if (!had) return;
    pinch = 0;
    pinchAngle = 0;
    pinchMidY = 0;
    shiftDragOrient = false;
    const bool wasExportDrag = exportDrag != 0;
    const bool wasZoneDrag = zoneDrag != 0;
    const bool wasLasso = lassoDrawing;
    exportDrag = 0;
    zoneDrag = 0;
    lassoDrawing = false;
    if (pointers.empty() && mapGestureActive) {
      // Finger lifted after smooth snapshot pan/pinch: immediately settle to full crisp map + satellite detail.
      mapGestureUntilMs = 0.0;
      mapGestureActive = false;
      redraw();
    }
    if (zoneDrawMode && wasLasso && e.type == "pointerup" && lassoPoints.size() >= 6) {
      finishLassoZone();
      return;
    }
    // a tap (not a drag): choose that place (a fingertip wobbles a little more than a mouse)
    if (!wasExportDrag && !wasZoneDrag && !wasLasso && !exportMode && !zoneSelectMode && !zoneDrawMode && pointers.empty() && moved < (e.pointerType == "mouse" ? 8 : 16) && e.type == "pointerup") choose(e.clientX, e.clientY);
  };
  c.on("pointerup", up);
  c.on("pointercancel", up);
  c.on(
      "wheel",
      [this](dom::Event& e) {
        e.preventDefault();
        if (navMapView) navAutoZoom = false;
        if (photos && host.aerial()) markMapGesture(150.0);
        zoom(std::exp(-std::max(-120.0, std::min(120.0, e.deltaY)) * 0.004), e.clientX, e.clientY);
      },
      dom::ListenOptions{.passive = false});
  onResize = dom::window().on("resize", [this] {
    if (navMapView) applySpeedoPosition();
    clampMovedWindow(planBox, node);
    clampMovedWindow(batchRoutesBar, node);
    clampMovedWindow(routePreviewBar, node);
    clampMovedWindow(trackPreviewBar, node);
    clampMovedWindow(routePickPopup, node);
    clampMovedWindow(exportCard, node);
    if (transit) clampMovedWindow(transit->linesPanel(), node);
    redraw();
  });
  onKey = dom::window().on("keydown", [this](dom::Event& e) { key(e); }, dom::ListenOptions{.capture = true});
  onFocus = dom::window().on("focus", [this] {
    if (planTab == "gps" && planBox && !planBox.hidden()) refreshGpsPermission();
    // 3.1.3: Auto-refresh stale geolocation right after screen unlock / app resume
    if (host.gpsNavState) {
      const LiveNavState st = host.gpsNavState();
      if (st.active && (!st.hasFix || st.fixAgeSec > 8.0) && host.retryGpsNav) {
        host.retryGpsNav();
      }
      if (st.active) refreshGpsHud();
    }
  });
  // places chosen earlier and not driven to yet: go on planning where it was left
  if (!stops.empty()) plan();
  // 2.0: the world may still be on its way: the map draws itself again when it is there
  if (worldLayer && !worldLayer->ready() && !worldAwaited) {
    worldAwaited = true;
    awaitWorld().detach();
  }
  redraw();
  c.focus();
}

Task<void> BigMap::locateMe(dom::El me) {
  const std::shared_ptr<bool> guard = alive;
  me.disabled(true);
  const WorldMetaJson& m = host.world->json.meta;
  const LocateResult r = co_await locate(MapBounds{m.minX, m.maxX, m.minZ, m.maxZ});
  if (!*guard) co_return;
  me.disabled(false);
  if (r.ok) goTo(r.x, r.z, 1.2, t("myLocation"));
  else note(t(r.why == "outside" ? "myLocationOutside" : r.why == "denied" ? "myLocationDenied" : "myLocationNone"));
}

void BigMap::plan() {
  if (!node || !canPlanNow()) return;
  planBox.hidden(false);
  applyPlanViewPrefs();
  fillPlan();
}

void BigMap::refreshPlan() {
  if (!node) return;
  if (planBox && !planBox.hidden() && !planning) fillPlan();
  redraw();
}

/** (`changed` of fillPlan) */
void BigMap::planChanged() {
  // (a tour belongs to the places it was planned for)
  tour.reset();
  tourNote = "";
  fillPlan();
  redraw();
}

void BigMap::fillPlan() {
  const El box = planBox;
  box.replaceChildren();
  if (box.hidden()) return;
  box.toggleClass("bm-expanded", planExpanded);
  applyPlanViewPrefs();
  const std::string lang = host.lang();
  El closeBtn = el("button", "bm-x", "✕");
  closeBtn.type("button");
  closeBtn.setAttribute("aria-label", t("realityClose"));
  closeBtn.onclick([this, box] {
    planExpanded = false;
    box.removeClass("bm-expanded");
    box.hidden(true);
    stopImuPreview();
    if (plannerCfg.panelVertical && !(host.gpsNavState && host.gpsNavState().active)) {
      plat::setScreenOrientation("auto");
    }
    redraw();
  });
  El head = el("div", "bm-head");
  // 3.0.4 / 3.0.6: Transparency and forced vertical toggles in header; UI scale controls moved to bottom-right (.bm-go)
  El vertBtn = el("button", plannerCfg.panelVertical ? "bm-tool bm-portrait-btn on" : "bm-tool bm-portrait-btn");
  vertBtn.type("button");
  vertBtn.innerHTML(
      plannerCfg.panelVertical
          ? "<svg viewBox=\"0 0 20 20\" width=\"15\" height=\"15\" aria-hidden=\"true\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.8\" stroke-linecap=\"round\" stroke-linejoin=\"round\"><rect x=\"2\" y=\"5\" width=\"16\" height=\"10\" rx=\"2\"/><path d=\"M6 10h8\"/></svg>"
          : "<svg viewBox=\"0 0 20 20\" width=\"15\" height=\"15\" aria-hidden=\"true\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.8\" stroke-linecap=\"round\" stroke-linejoin=\"round\"><rect x=\"5\" y=\"2\" width=\"10\" height=\"16\" rx=\"2\"/><path d=\"M10 6v8\"/></svg>");
  const std::string vertLbl = t(plannerCfg.panelVertical ? "planView.verticalOff" : "planView.verticalOn");
  vertBtn.title(vertLbl);
  vertBtn.setAttribute("aria-label", vertLbl);
  vertBtn.setAttribute("aria-pressed", plannerCfg.panelVertical ? "true" : "false");
  vertBtn.onclick([this] { setPlanVertical(!plannerCfg.panelVertical); });

  El alphaBtn = el("button", plannerCfg.panelTransparent ? "bm-tool bm-alpha-btn on" : "bm-tool bm-alpha-btn");
  alphaBtn.type("button");
  alphaBtn.innerHTML(
      "<svg viewBox=\"0 0 20 20\" width=\"15\" height=\"15\" aria-hidden=\"true\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\">"
      "<rect x=\"3\" y=\"3\" width=\"14\" height=\"14\" rx=\"2.5\"/>"
      "<path d=\"M3 10h7v7H3zM10 3h7v7h-7z\" fill=\"currentColor\" fill-opacity=\"0.42\" stroke=\"none\"/></svg>");
  const std::string alphaLbl = t(plannerCfg.panelTransparent ? "planView.transparentOff" : "planView.transparentOn");
  alphaBtn.title(alphaLbl);
  alphaBtn.setAttribute("aria-label", alphaLbl);
  alphaBtn.setAttribute("aria-pressed", plannerCfg.panelTransparent ? "true" : "false");
  alphaBtn.onclick([this] { setPlanTransparent(!plannerCfg.panelTransparent); });

  El headTools = el("div", "bm-head-tools");
  headTools.append(alphaBtn, vertBtn);

  head.append(el("b", "", t("planTitle")), headTools, closeBtn);
  foldButton(box, head, [this](bool folded) { return t(folded ? "winUnfold" : "winFold"); });
  // 3.0.3 (GitHub issue #12): full-screen expand / restore button beside Fold and Close
  expandButton(
      box, head,
      [this](bool expanded) { return t(expanded ? "planRestore" : "planExpand"); },
      [this](bool expanded) {
        planExpanded = expanded;
        applyPlanViewPrefs();
        redraw();
      });
  box.append(head);
  makeWindowDraggable(box, head, node, "drivesim.win.plan");
  fillPlanTabs(box);
  El body = el("div", "bm-plan-body");
  El go = el("div", "bm-row bm-go");
  if (planTab == "zone") {
    fillPlanZone(body, go);
    appendScaleCorner(go);
    box.append(body, go);
    updateNavAccessButton();
    return;
  }
  if (planTab == "saved") {
    fillPlanSaved(body, go);
    appendScaleCorner(go);
    box.append(body, go);
    updateNavAccessButton();
    return;
  }
  if (planTab == "gps") {
    fillPlanGps(body, go);
    appendScaleCorner(go);
    box.append(body, go);
    updateNavAccessButton();
    syncImuPreview();
    return;
  }
  stopImuPreview();
  if (planTab == "settings") {
    fillPlanSettings(body, go);
    appendScaleCorner(go);
    box.append(body, go);
    updateNavAccessButton();
    return;
  }
  // Tab 1: Route & Tour Planner (default)
  if (transportPromptOpen) body.append(buildTransportPromptBanner());
  body.append(el("small", "", t("planHint")));
  // Transport mode selector pills (car, bicycle, e-bike, foot, tram, motorcycle, bus)
  {
    El tRow = el("div", "bm-tour-presets");
    for (const auto& [mId, key] : std::array<std::pair<const char*, const char*>, 7>{{
             {"car", "planTransport.car"},
             {"bicycle", "planTransport.bicycle"},
             {"ebike", "planTransport.ebike"},
             {"foot", "planTransport.foot"},
             {"tram", "planTransport.tram"},
             {"motorcycle", "planTransport.motorcycle"},
             {"bus", "planTransport.bus"},
         }}) {
      const std::string mode = mId;
      El ch = el("button", plannerCfg.transport == mode ? "bm-chip on" : "bm-chip", t(key));
      ch.type("button");
      ch.onclick([this, mode] { onTransportSelected(mode); });
      tRow.append(ch);
    }
    body.append(tRow);
    if (plannerCfg.transport == "ebike") {
      El spdRow = el("div", "bm-row");
      El spdChips = el("div", "bm-tour-presets");
      for (const double sp : {25.0, 30.0, 35.0, 45.0}) {
        El sch = el("button", std::fabs(plannerCfg.ebikeSpeedKmh - sp) < 1.0 ? "bm-chip on" : "bm-chip",
                    std::to_string(static_cast<int>(sp)) + " km/h");
        sch.type("button");
        sch.onclick([this, sp] {
          plannerCfg.ebikeSpeedKmh = sp;
          savePlannerSettings(plannerCfg);
          fillPlan();
        });
        spdChips.append(sch);
      }
      El spdIn = el("input");
      spdIn.type("number");
      spdIn.set("min", "12");
      spdIn.set("max", "55");
      spdIn.set("step", "1");
      spdIn.value(toFixed(plannerCfg.ebikeSpeedKmh, 0));
      spdIn.setAttribute("aria-label", t("planSpeed.ebike"));
      spdIn.onchange([this, spdIn] {
        const double v = jsNumber(spdIn.value());
        plannerCfg.ebikeSpeedKmh = std::clamp(std::isfinite(v) && v > 0 ? v : 28.0, 12.0, 55.0);
        savePlannerSettings(plannerCfg);
        fillPlan();
      });
      El spdLbl = el("label", "bm-km");
      spdLbl.append(el("span", "", t("planSpeed.ebikeShort")), spdIn, el("span", "", "km/h"));
      spdRow.append(spdChips, spdLbl);
      body.append(spdRow);
    }
    // 3.0.5: Ride ambience profile (Normal / Chill farm tracks) + Elevation preference + one-tap 2.5h Chill E-Bike preset
    {
      El profRow = el("div", "bm-tour-presets");
      for (const auto& [pId, pKey] : std::array<std::pair<const char*, const char*>, 2>{
               {{"normal", "planProfile.normal"}, {"chill", "planProfile.chill"}}}) {
        const std::string pm = pId;
        const bool on = (plannerCfg.rideProfile == pm) || (pm == "chill" && plannerCfg.rideProfile == "chillFirst");
        El ch = el("button", on ? "bm-chip on" : "bm-chip", t(pKey));
        ch.type("button");
        ch.onclick([this, pm] {
          plannerCfg.rideProfile = pm;
          savePlannerSettings(plannerCfg);
          fillPlan();
        });
        profRow.append(ch);
      }
      El chillPreset = el("button", "bm-chip bm-chill-preset-btn", "🌿 " + t("planProfile.chill25Preset"));
      chillPreset.type("button");
      chillPreset.onclick([this] { applyChill25Preset(); });
      profRow.append(chillPreset);
      body.append(profRow);

      El hillRow = el("div", "bm-tour-presets");
      for (const auto& [hId, hKey] : std::array<std::pair<const char*, const char*>, 3>{
               {{"any", "planHill.any"}, {"flat", "planHill.flat"}, {"hilly", "planHill.hilly"}}}) {
        const std::string hm = hId;
        El ch = el("button", plannerCfg.hillMode == hm ? "bm-chip on" : "bm-chip", t(hKey));
        ch.type("button");
        ch.onclick([this, hm] {
          plannerCfg.hillMode = hm;
          savePlannerSettings(plannerCfg);
          fillPlan();
        });
        hillRow.append(ch);
      }
      body.append(hillRow);
    }
  }
  if (!planStatusMsg.empty()) body.append(el("small", "bm-result", planStatusMsg));
  // Toggle to pause/resume counting further driving toward unique-street coverage
  {
    El cntRow = el("div", "bm-row");
    const bool counting = plannerCfg.countUniqueStreets;
    El cntBtn = el("button", counting ? "btn ghost bm-count-toggle-btn" : "btn bm-count-toggle-btn",
                   counting ? ("⏸ " + t("gpsNav.pauseCountBtn")) : ("▶ " + t("gpsNav.resumeCountBtn")));
    cntBtn.type("button");
    cntBtn.onclick([this, counting] { setCountUnique(!counting); });
    cntRow.append(cntBtn);
    if (!counting) cntRow.append(el("span", "bm-badge warn", t("gpsNav.countPausedBadge")));
    body.append(cntRow);
  }
  if (host.tripActive()) {
    // a drive is under way: it can be ended here (starting another one ends it, too)
    El end = el("button", "btn ghost", t("tripEnd"));
    end.type("button");
    end.onclick([this] {
      host.endTrip();
      fillPlan();
    });
    body.append(end);
  }
  AddressPickerOptions<AddressHit> po;
  po.placeholder = t("addressPlaceholder");
  po.loading = t("realityLoading");
  po.none = t("addressNone");
  po.load = [this] { return loadPlanSearch(); };
  po.near = [this]() -> std::optional<AddressIndex::Near> {
    const BigMapHost::Car c = host.car();
    return AddressIndex::Near{c.x, c.z};
  };
  po.pick = [this](const AddressHit& hit) {
    const std::optional<SpawnJson> s = host.spotOf(hit);
    if (!s) return;
    // (kept: offered again at the next visit)
    savePlace({.name = !s->name.empty() ? s->name : hit.label, .x = s->x, .z = s->z, .yaw = s->yaw});
    stops.push_back(*s);
    cx = s->x;
    cz = s->z;
    if (scale < 0.5) scale = 0.5;
    planInput.value("");
    planChanged();
  };
  const AddressPicker picker = addressPicker<AddressHit>(std::move(po));
  planInput = picker.input;
  body.append(picker.node);
  /** a place kept (a favourite, one looked for before) as a stop of the drive */
  const auto stopOf = [](const std::string& name, double x, double z, double yaw) {
    SpawnJson s;
    s.name = name;
    s.x = x;
    s.z = z;
    s.yaw = yaw;
    s.kind = "street";
    s.rough = true;
    return s;
  };
  if (stops.empty()) {
    body.append(el("small", "bm-none", t("demoNone")));
    // the favourite places: a tap adds one to the drive
    const std::vector<FavouriteRecord> favs = loadFavourites();
    if (!favs.empty()) {
      El list = el("details", "bm-tours");
      if (plat::innerHeight() > 540) list.set("open", true);
      list.append(el("summary", "", "★ " + t("favourites")));
      for (const FavouriteRecord& f : favs) {
        El b = el("button", "bm-tour", f.name);
        b.type("button");
        b.onclick([this, f, stopOf] {
          stops.push_back(stopOf(f.name, f.x, f.z, f.yaw));
          cx = f.x;
          cz = f.z;
          if (scale < 0.5) scale = 0.5;
          planChanged();
        });
        list.append(b);
      }
      body.append(list);
    }
    // what was looked for before: the places picked, the ways driven – a tap sets them again
    const std::vector<PlaceRecord> places = loadPlaces();
    const std::vector<WayRecord> ways = loadWays();
    if (!places.empty()) {
      El recent = el("details", "bm-tours");
      recent.append(el("summary", "", t("recentPlaces")));
      for (const PlaceRecord& p : places) {
        El b = el("button", "bm-tour", p.name);
        b.type("button");
        b.onclick([this, p, stopOf] {
          stops.push_back(stopOf(p.name, p.x, p.z, p.yaw));
          cx = p.x;
          cz = p.z;
          if (scale < 0.5) scale = 0.5;
          planChanged();
        });
        recent.append(b);
      }
      body.append(recent);
    }
    if (!ways.empty()) {
      El recent = el("details", "bm-tours");
      recent.append(el("summary", "", t("recentWays")));
      const std::string loc = localeOf(lang);
      for (const WayRecord& w : ways) {
        std::vector<std::string> names;
        for (const NamedPlace& p : w.stops) names.push_back(p.name);
        El b = el("button", "bm-tour", dateText(dateOfIso(w.date), loc) + " · " + join(names, " → "));
        b.type("button");
        b.onclick([this, w, stopOf] {
          stops.clear();
          for (const NamedPlace& p : w.stops) stops.push_back(stopOf(p.name, p.x, p.z, p.yaw));
          planChanged();
        });
        recent.append(b);
      }
      body.append(recent);
    }
  } else {
    El list = el("ol");
    for (size_t i = 0; i < stops.size(); i++) {
      const SpawnJson& stop = stops[i];
      El li = el("li");
      const auto [lat, lon] = host.latLon(stop.x, stop.z);
      li.append(el("span", "", !stop.name.empty() ? stop.name : toFixed(lat, 5) + ", " + toFixed(lon, 5)));
      El del = el("button", "", "✕");
      del.type("button");
      del.setAttribute("aria-label", "✕ " + std::to_string(i + 1));
      del.onclick([this, i] {
        if (i < stops.size()) stops.erase(stops.begin() + static_cast<long>(i));
        planChanged();
      });
      li.append(del);
      list.append(li);
    }
    body.append(list);
  }

  // --- the set routes (game/routepresets.ts) ---
  if (host.startPreset && canPlanNow())
    body.append(routePresetSection([this](const std::string& k, const TrParams& v) { return t(k, v); }, [this](const std::string& id) {
      if (host.startPreset) host.startPreset(id);
    }, host.lang ? host.lang() : std::string() /* 2.6 lane x */));
  // --- a tour of the streets: by distance (km) or by total duration (hours), through as many different streets as possible ---
  El tourBox = el("div", "bm-tour");
  tourBox.append(el("b", "", t("tourTitle")), el("small", "", t(!stops.empty() ? "tourHintTo" : "tourHintRound")));
  const auto fmtHours = [](double h) -> std::string {
    if (std::fabs(h - std::round(h)) < 0.01) return std::to_string(static_cast<int>(std::round(h)));
    if (std::fabs(h * 10.0 - std::round(h * 10.0)) < 0.01) return toFixed(h, 1);
    return toFixed(h, 2);
  };
  El modeRow = el("div", "bm-row");
  El byDistBtn = el("button", !plannerCfg.tourByDuration ? "bm-chip on bm-tour-dist-btn" : "bm-chip bm-tour-dist-btn", t("tourByDist"));
  byDistBtn.type("button");
  byDistBtn.onclick([this] {
    plannerCfg.tourByDuration = false;
    savePlannerSettings(plannerCfg);
    fillPlan();
  });
  El byTimeBtn = el("button", plannerCfg.tourByDuration ? "bm-chip on bm-tour-time-btn" : "bm-chip bm-tour-time-btn", t("tourByTime"));
  byTimeBtn.type("button");
  byTimeBtn.onclick([this] {
    plannerCfg.tourByDuration = true;
    savePlannerSettings(plannerCfg);
    fillPlan();
  });
  modeRow.append(byDistBtn, byTimeBtn);

  El presets = el("div", "bm-tour-presets");
  El row = el("div", "bm-row");
  El targetIn = el("input");
  targetIn.type("number");
  El statusBox = el("div", "bm-tour-status");
  El planBtn = el("button", "btn ghost", t("tourPlan"));
  planBtn.type("button");
  planBtn.onclick([this, targetIn, planBtn, statusBox] { planIt(targetIn, planBtn, statusBox).detach(); });

  El estHint;
  if (plannerCfg.tourByDuration) {
    for (const double ph : {0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 4.0}) {
      El chip = el("button", std::fabs(plannerCfg.tourHours - ph) < 0.06 ? "bm-chip on" : "bm-chip", fmtHours(ph) + " h");
      chip.type("button");
      chip.onclick([this, ph] {
        plannerCfg.tourHours = ph;
        savePlannerSettings(plannerCfg);
        if (tour) planChanged();
        else fillPlan();
      });
      presets.append(chip);
    }
    targetIn.addClass("bm-tour-hours-in");
    targetIn.set("min", "0.25");
    targetIn.set("max", "24");
    targetIn.set("step", "0.25");
    targetIn.set("inputMode", "decimal");
    targetIn.value(fmtHours(plannerCfg.tourHours));
    targetIn.setAttribute("aria-label", t("tourDuration"));
    targetIn.onchange([this, targetIn] {
      const double v = jsNumber(targetIn.value());
      plannerCfg.tourHours = std::clamp(std::isfinite(v) && v > 0 ? v : 2.5, 0.25, 24.0);
      savePlannerSettings(plannerCfg);
      if (tour) planChanged();
      else fillPlan();
    });
    El durLabel = el("label", "bm-km");
    durLabel.append(el("span", "", t("tourDuration")), targetIn, el("span", "", "h"));
    row.append(durLabel, planBtn);

    const double estM = durationHoursToTargetMetres(
        plannerCfg.tourHours, plannerCfg.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh);
    const double effKmh = effectiveSpeedKmh(plannerCfg.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh);
    estHint = el("small", "bm-result bm-tour-est",
                 t("tourDurationEst", {
                     {"km", formatUnit(estM / 1000.0, Unit::Kilometer, lang, 1)},
                     {"speed", toFixed(effKmh, 0)},
                 }));
  } else {
    for (const double pk : {5.0, 15.0, 30.0, 60.0}) {
      El chip = el("button", std::fabs(tourKm - pk) < 0.5 ? "bm-chip on" : "bm-chip", jsStr(pk) + " km");
      chip.type("button");
      chip.onclick([this, pk] {
        tourKm = pk;
        if (tour) planChanged();
        else fillPlan();
      });
      presets.append(chip);
    }
    targetIn.set("min", "1");
    targetIn.set("max", "300");
    targetIn.set("step", "1");
    targetIn.set("inputMode", "numeric");
    targetIn.value(jsStr(tourKm));
    targetIn.setAttribute("aria-label", t("tourLength"));
    targetIn.onchange([this, targetIn] {
      const double v = jsNumber(targetIn.value());
      tourKm = std::max(1.0, std::min(300.0, jsRound(v == v && v != 0 ? v : 10)));
      if (tour) planChanged();
    });
    El kmLabel = el("label", "bm-km");
    kmLabel.append(el("span", "", t("tourLength")), targetIn, el("span", "", "km"));
    row.append(kmLabel, planBtn);
  }
  // what the tour is to lead along: roads left out, the kind of street looked for
  const std::shared_ptr<TourPrefs> prefs = std::make_shared<TourPrefs>(host.tourPrefs());
  El wishes = el("div", "bm-wishes");
  const auto wish = [this, prefs, wishes](bool TourPrefs::* key, const std::string& label) {
    El l = el("label", "bm-check");
    El wb = el("input");
    wb.type("checkbox");
    wb.checked((*prefs).*key);
    wb.onchange([this, prefs, key, wb] {
      (*prefs).*key = wb.checked();
      host.setTourPrefs(*prefs);
    });
    l.append(wb, el("span", "", label));
    wishes.append(l);
  };
  wish(&TourPrefs::noMotorway, t("tourNoMotorway"));
  wish(&TourPrefs::noExpress, t("tourNoExpress"));
  wish(&TourPrefs::noMain, t("tourNoMain"));
  wish(&TourPrefs::avoidDriven, t("tourAvoidDriven"));
  {
    const bool deadOn = prefs->includeDeadEnds && plannerCfg.filters.includeDeadEnds;
    El deadBtn = el("button", deadOn ? "bm-deadend-pill bm-route-deadend on" : "bm-deadend-pill bm-route-deadend");
    deadBtn.type("button");
    deadBtn.append(
        el("span", "bm-deadend-ico", "↶"),
        el("span", "bm-deadend-txt", t("tourIncludeDeadEnds")),
        el("b", "bm-deadend-state", t(deadOn ? "zone.deadEndsOn" : "zone.deadEndsOff")));
    deadBtn.onclick([this, prefs] {
      const bool next = !(prefs->includeDeadEnds && plannerCfg.filters.includeDeadEnds);
      setIncludeDeadEnds(next);
      fillPlan();
    });
    wishes.append(deadBtn);
  }
  El modeSel = el("select");
  const std::pair<const char*, const char*> modes[4] = {
      {"balanced", "tourModeBalanced"},
      {"strict", "tourModeStrict"},
      {"explore", "tourModeExplore"},
      {"scenic", "tourModeScenic"},
  };
  for (const auto& [v, k] : modes) {
    El op = el("option");
    op.value(v);
    op.textContent(t(k));
    modeSel.append(op);
  }
  modeSel.value(prefs->mode);
  modeSel.onchange([this, prefs, modeSel] {
    prefs->mode = modeSel.value();
    host.setTourPrefs(*prefs);
  });
  El modeLbl = el("label", "bm-check");
  modeLbl.append(el("span", "", t("tourMode")), modeSel);
  wishes.append(modeLbl);
  El mostly = el("select");
  const std::pair<const char*, const char*> kinds[4] = {{"any", "tourAny"}, {"small", "tourSmall"}, {"town", "tourTown"}, {"country", "tourCountry"}};
  for (const auto& [v, k] : kinds) {
    El op = el("option");
    op.value(v);
    op.textContent(t(k));
    mostly.append(op);
  }
  mostly.value(prefs->mostly);
  mostly.onchange([this, prefs, mostly] {
    prefs->mostly = mostly.value();
    host.setTourPrefs(*prefs);
  });
  El ml = el("label", "bm-check");
  ml.append(el("span", "", t("tourMostly")), mostly);
  wishes.append(ml);
  const auto f = [&lang](double m) { return formatUnit(m / 1000, Unit::Kilometer, lang, 1); };
  if (tour) {
    const TourPlan& tp = tour->plan;
    const double pct = jsRound((tp.metres > 0 ? tp.uniqueShare : 0.0) * 100.0);
    const double mins = std::max(1.0, jsRound(tp.estSeconds / 60.0));
    const int streets = tp.uniqueStreets > 0 ? tp.uniqueStreets : tp.uniqueEdges;
    const std::string uturnTag = tp.turnaroundCount > 0 ? (" · ↶ " + std::to_string(tp.turnaroundCount)) : "";
    if (streets > 0 && tp.estSeconds > 0) {
      statusBox.append(el("small", "bm-result",
                          t("tourResultRich", {{"km", f(tp.metres)},
                                               {"pct", pct},
                                               {"streets", streets},
                                               {"fresh", f(tp.fresh)},
                                               {"again", f(tp.again)},
                                               {"min", mins}}) + uturnTag));
    } else {
      statusBox.append(el("small", "bm-result", t("tourResult", {{"km", f(tp.metres)}, {"fresh", f(tp.fresh)}, {"again", f(tp.again)}}) + uturnTag));
    }
    if (host.estimateRouteElev && tour->line.size() >= 4) {
      const std::vector<double> dline(tour->line.begin(), tour->line.end());
      const ElevationBatteryStats eb = host.estimateRouteElev(
          dline, plannerCfg.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh, plannerCfg.ebikeBatteryWh);
      if (eb.climbM > 1.0 || plannerCfg.transport == "ebike") {
        std::string extra = "⛰ +" + toFixed(eb.climbM, 0) + " m / −" + toFixed(eb.descentM, 0) + " m";
        if (eb.maxGradePct > 0.5) extra += " (max " + toFixed(eb.maxGradePct, 0) + "%)";
        if (plannerCfg.transport == "ebike" && eb.batteryWh > 1.0) {
          extra += " · 🔋 ~" + toFixed(eb.batteryWh, 0) + " Wh (" + toFixed(eb.batteryPct, 0) + "%)";
        }
        statusBox.append(el("small", "bm-result", extra));
      }
    }
  } else if (!tourNote.empty()) statusBox.append(el("small", "bm-result", tourNote));
  // Put distance presets, Plan button and result/progress FIRST so they are immediately reachable on landscape phones;
  // fold the optional road filters into a collapsible details block on compact screens.
  El opts = el("details", "bm-tours bm-tour-opts");
  if (plat::innerHeight() > 540) opts.set("open", true);
  opts.append(el("summary", "", t("tourOptions")), wishes);
  tourBox.append(modeRow, presets, row);
  if (estHint) tourBox.append(estHint);
  tourBox.append(statusBox, opts);
  // the tours driven before, with their dates: each shown on the map at a tap
  const std::vector<TourRecord> driven = loadTours();
  if (!driven.empty()) {
    El list = el("details", "bm-tours");
    list.append(el("summary", "", t("toursDriven", {{"n", driven.size()}})));
    const std::string loc = localeOf(lang);
    for (size_t i = 0; i < driven.size() && i < 15; i++) {
      const TourRecord& tr_ = driven[i];
      El b = el("button", "bm-tour");
      b.type("button");
      const double d = dateOfIso(tr_.date);
      const std::string pctStr = tr_.planned > 0 && tr_.fresh > 0 ? (" · " + jsStr(jsRound(std::min(100.0, 100.0 * tr_.fresh / tr_.planned))) + "%") : "";
      b.textContent(dateText(d, loc) + " " + timeText(d, loc) + " · " + f(tr_.driven) + " / " + f(tr_.planned) + pctStr + (tr_.done ? " ✓" : ""));
      const std::vector<double> line = tr_.line;
      b.onclick([this, line] {
        pastTour = std::vector<float>(line.begin(), line.end());
        showAll(*pastTour);
        redraw();
      });
      list.append(b);
    }
    tourBox.append(list);
  }
  body.append(tourBox);
  // --- a way drawn on the map with a finger or the mouse, laid onto the roads ---
  if (host.roads) body.append(drawer->section());

  // --- Save for later & GPX export bar (without starting immediately) ---
  const bool ready = !stops.empty() || tour.has_value();
  if (ready) {
    El saveSec = el("div", "bm-sec");
    saveSec.append(el("b", "", t("saved.saveForLater")));
    El nameIn = el("input");
    nameIn.type("text");
    nameIn.set("placeholder", t("saved.planName"));
    nameIn.value(saveTitleInput);
    nameIn.on("input", [this, nameIn](dom::Event&) { saveTitleInput = nameIn.value(); });
    El dateIn = el("input");
    dateIn.type("date");
    dateIn.value(saveDateInput);
    dateIn.onchange([this, dateIn] { saveDateInput = dateIn.value(); });
    El fRow = el("div", "bm-field");
    fRow.append(nameIn, dateIn);
    El bRow = el("div", "bm-row");
    El saveBtn = el("button", "btn ghost", t("saved.saveBtn"));
    saveBtn.type("button");
    saveBtn.onclick([this] { saveCurrentRouteAsPlan(); });
    El gpxBtn = el("button", "btn ghost", t("saved.exportGpx"));
    gpxBtn.type("button");
    gpxBtn.onclick([this] { exportCurrentRouteGpx(); });
    bRow.append(saveBtn, gpxBtn);
    saveSec.append(fRow, bRow);
    body.append(saveSec);
  }

  // --- go: the car drives, or the player, or real-world live GPS navigator ---
  // (stays pinned at the foot of .bm-plan-shell while .bm-plan-body scrolls above it)
  const std::function<void(bool)> start = [this](bool self) {
    const std::vector<SpawnJson> list = stops;
    const std::optional<TourPreview> planned = tour;
    if (!list.empty()) {
      std::vector<NamedPlace> named;
      for (const SpawnJson& p : list) named.push_back({p.name, p.x, p.z, p.yaw});
      saveWay(named, self);
    }
    stops.clear();
    tour.reset();
    host.startTrip(list, self, planned ? &*planned : nullptr);
  };
  El autoBtn = el("button", "btn", t("tripAuto"));
  autoBtn.type("button");
  autoBtn.disabled(!ready);
  autoBtn.onclick([start] { start(false); });
  El self = el("button", "btn ghost", t("tripSelf"));
  self.type("button");
  self.disabled(!ready);
  self.onclick([start] { start(true); });
  go.append(autoBtn, self);
  if (host.startGpsNav) {
    El gpsBtn = el("button", "btn ghost", "🧭 " + t("gpsNav.startShort"));
    gpsBtn.type("button");
    gpsBtn.disabled(!ready);
    gpsBtn.onclick([this] {
      std::vector<double> line;
      double plannedSec = 0.0;
      if (tour) {
        line.assign(tour->line.begin(), tour->line.end());
        plannedSec = tour->plan.estSeconds;
      } else {
        const BigMapHost::Car c = host.car();
        line.push_back(c.x);
        line.push_back(c.z);
        for (const SpawnJson& s : stops) {
          line.push_back(s.x);
          line.push_back(s.z);
        }
      }
      startGpsForLine(line, plannerCfg.transport, !saveTitleInput.empty() ? saveTitleInput : t("planTitle"), "", -1, plannedSec);
    });
    go.append(gpsBtn);
  }
  if (ready) {
    El prevBtn = el("button", "btn ghost bm-preview-route-btn", "👁 " + t("navView.previewEditBtn"));
    prevBtn.type("button");
    prevBtn.onclick([this] { openRoutePreview(); });
    El clear = el("button", "btn ghost bm-clear", t("demoClear"));
    clear.type("button");
    clear.onclick([this] {
      stops.clear();
      planChanged();
    });
    El actRow = el("div", "bm-row");
    actRow.append(prevBtn, clear);
    body.append(actRow);
  }
  appendScaleCorner(go);
  box.append(body, go);
  updateNavAccessButton();
}

/** (the button "plan a tour" of fillPlan) */
Task<void> BigMap::planIt(dom::El km, dom::El planBtn, dom::El statusBox) {
  if (planning) co_return;
  const std::shared_ptr<bool> guard = alive;
  const double v = jsNumber(km.value());
  double targetM = 10000.0;
  if (plannerCfg.tourByDuration) {
    plannerCfg.tourHours = std::clamp(std::isfinite(v) && v > 0 ? v : plannerCfg.tourHours, 0.25, 24.0);
    savePlannerSettings(plannerCfg);
    targetM = durationHoursToTargetMetres(
        plannerCfg.tourHours, plannerCfg.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh);
    tourKm = std::clamp(std::round(targetM / 1000.0), 1.0, 300.0);
  } else {
    tourKm = std::max(1.0, std::min(300.0, jsRound(v == v && v != 0 ? v : 10)));
    targetM = tourKm * 1000.0;
  }
  // a long tour takes a while to work out: a strictly monotonic, informative bar shows how far it is
  planning = true;
  planBtn.disabled(true);
  statusBox.replaceChildren();
  El card = el("div", "bm-progress-card");
  El head = el("div", "bm-progress-head");
  El stageEl = el("span", "bm-progress-stage", t("planStage.tourGraph"));
  El pctEl = el("b", "bm-progress-pct", "0%");
  head.append(stageEl, pctEl);
  El bar = el("div", "bm-progress");
  El fill = el("i");
  bar.append(fill);
  El label = el("small", "bm-progress-detail", t("tourPlanning", {{"p", 0}}));
  card.append(head, bar, label);
  statusBox.append(card);
  std::optional<TourPreview> planned;
  std::exception_ptr failed;
  const double tourT0 = plat::nowMs();
  auto hiTourPct = std::make_shared<double>(0.0);
  try {
    planned = co_await host.planTour(targetM, stops.empty() ? std::nullopt : std::optional<SpawnJson>(stops.back()), [this, guard, fill, pctEl, stageEl, label, tourT0, hiTourPct](double share) {
      if (!*guard) return;
      const double rawP = jsRound(std::max(0.0, std::min(1.0, share)) * 100.0);
      const double p = std::max(*hiTourPct, rawP);
      *hiTourPct = p;
      fill.style("width", jsStr(p) + "%");
      pctEl.textContent(std::to_string(static_cast<int>(p)) + "%");
      stageEl.textContent(p < 20.0 ? t("planStage.tourGraph") : t("planStage.tourOptimizing"));
      const double sec = std::max(0.0, (plat::nowMs() - tourT0) * 0.001);
      std::string det = t("tourPlanning", {{"p", p}});
      if (sec >= 0.4) det += " · " + toFixed(sec, 1) + " s";
      label.textContent(det);
    });
  } catch (...) {
    failed = std::current_exception();
  }
  if (!*guard) co_return;
  planning = false;
  if (failed) std::rethrow_exception(failed);
  tour = std::move(planned);
  // (the roads of the whole map are read in the background after the start: until then, a moment's patience)
  if (tour) {
    tourNote = "";
  } else {
    const std::string whyKey = host.routeFailReason ? host.routeFailReason() : "";
    if (whyKey == "routeWhy.netLoading") tourNote = t(whyKey);
    else if (!whyKey.empty()) tourNote = t("tourNone") + " " + t(whyKey);
    else tourNote = host.roadsKnown() ? t("tourNone") : t("realityLoading");
  }
  if (tour) showAll(tour->line);
  fillPlan();
  redraw();
}

void BigMap::showAll(const std::vector<float>& line) {
  if (line.size() < 4) return;
  double minX = std::numeric_limits<double>::infinity();
  double maxX = -std::numeric_limits<double>::infinity();
  double minZ = std::numeric_limits<double>::infinity();
  double maxZ = -std::numeric_limits<double>::infinity();
  for (size_t i = 0; i + 1 < line.size(); i += 2) {
    minX = jsMin(minX, line[i]);
    maxX = jsMax(maxX, line[i]);
    minZ = jsMin(minZ, line[i + 1]);
    maxZ = jsMax(maxZ, line[i + 1]);
  }
  cx = (minX + maxX) / 2;
  cz = (minZ + maxZ) / 2;
  const dom::Rect r = canvas.el().getBoundingClientRect();
  scale = std::min(MAX_SCALE, std::max(MIN_SCALE, std::min(r.width / (maxX - minX + 200), r.height / (maxZ - minZ + 200)) * 0.8));
}

void BigMap::close() {
  if (!node) return;
  dom::window().off("resize", onResize);
  dom::window().off("keydown", onKey, true);
  dom::window().off("focus", onFocus);
  onResize = onKey = onFocus = 0;
  if (plannerCfg.panelVertical) plat::setScreenOrientation("auto");
  if (transit) transit->detach();
  drawer->detach();
  if (ungrip) ungrip();
  ungrip = nullptr;
  plat::cancelAnimationFrame(frame);
  frame = 0;
  drawLayoutRetries = 0;
  if (navToastRaf) {
    plat::cancelAnimationFrame(navToastRaf);
    navToastRaf = 0;
  }
  navToastUntilMs = 0.0;
  if (navTiltRaf) {
    plat::cancelAnimationFrame(navTiltRaf);
    navTiltRaf = 0;
  }
  navTilt = 0.0;
  navTiltStart = 0.0;
  navTiltTarget = 0.0;
  navTiltElapsedMs = 0.0;
  speedoDragging = false;
  speedoDragPointerId = -1;
  testRouteStarting = false;
  pointers.clear();
  if (exportCancel) *exportCancel = true;
  exportCancel.reset();
  exportMode = false;
  exportCollapsed = false;
  exporting = false;
  exportDrag = 0;
  exportCollapseBtn = El();
  exportTabsEl = El();
  exportMiniBarEl = El();
  layersThemeBtn = El();
  compassBtn = El();
  tiltToolbarBtn = El();
  shiftDragOrient = false;
  pinchAngle = 0;
  pinchMidY = 0;
  mapUserRotRad = 0.0;
  zoneSelectMode = false;
  zoneDrawMode = false;
  lassoDrawing = false;
  lassoPoints.clear();
  zoneDrag = 0;
  mapPickPurpose.clear();
  navMapView = false;
  navReplanDrawerOpen = false;
  transportPromptOpen = false;
  transportPromptFrom.clear();
  transportPromptTo.clear();
  navFreePan = false;
  navAutoZoom = true;
  navHeadingInit = false;
  routePreviewOpen = false;
  routePreviewStreetsOpen = false;
  previewGpsRecord.reset();
  previewGpsUncountedLine.reset();
  navTopBar = El();
  navDockBar = El();
  navReplanBox = El();
  navFabBox = El();
  navSpeedoBox = El();
  navHorizonEl = El();
  navToastEl = El();
  routePreviewBar = El();
  trackPreviewBar = El();
  batchRoutesBar = El();
  batchFloatBar = El();
  batchReopenPill = El();
  batchVisPill = El();
  city50TopBtn = El();
  lastBatchReopenUiKey.clear();
  batchLinesHidden = false;
  batchLinesAutoHiddenForSign = false;
  signActionsExpanded = false;
  otherSignMarks.clear();
  batchProgFillEl = El();
  batchProgPctEl = El();
  batchProgStageEl = El();
  batchProgDetailEl = El();
  zoneProgFillEl = El();
  zoneProgPctEl = El();
  zoneProgStageEl = El();
  zoneProgDetailEl = El();
  batchRoutesBarOpen = false;
  batchAlreadyPulseActive = false;
  batchSoloMode = false;
  batchListExpanded = false;
  routePickPopup = El();
  routePickCandidates.clear();
  lastRouteBadges.clear();
  batchDayCache.clear();
  batchCachePlanSig = 0;
  batchScreenLinesCache.clear();
  batchScreenCacheValid = false;
  gpuFrame.active = false;
  gpuFrame.quads.clear();
  gpuFrame.polylines.clear();
  gpuFrame.circles.clear();
  gpuBaseValid = false;
  gpuAerialRefreshOnly = false;
  lastNavHorizonOpacity.clear();
  lastNavHorizonShown = false;
#ifndef __EMSCRIPTEN__
  if (canvas && pageview::gpuCanvas() == canvas.el().handle()) pageview::setGpuCanvas(0);
  if (gpuHookOwned) {
    sdlGpuUnderlayHook = nullptr;
    gpuHookOwned = false;
  }
#endif
  openNavTopBtn = El();
  cachedZoneStats.reset();
  cachedZoneStatsKey.clear();
  setRainLocked(false);
  stopImuPreview();
  mapSnapValid = false;
  mapSnap = Canvas();
  mapGestureActive = false;
  mapGestureUntilMs = 0.0;
  mapSettlePending = false;
  mapAerialRedrawPending = false;
  snapPitchY = 1.0;
  snapTimeMs = 0.0;
  lastScaleBarW.clear();
  lastNavFabKey.clear();
  lastNavSpeedoKey.clear();
  lastNavTopStructKey.clear();
  lastNavDockKey.clear();
  lastNavSpeedoStructKey.clear();
  lastBatchReopenUiKey.clear();
  updateBatchReopenUi();
  navTopArrowEl = El();
  navTopHeadEl = El();
  navTopSubEl = El();
  navTopThenEl = El();
  navTopFixAgeEl = El();
  navTopProgFillEl = El();
  navTopPaceTextEl = El();
  navTopHomeTextEl = El();
  navSpeedoDialEl = El();
  navSpeedoValEl = El();
  navSpeedoLimEl = El();
  navSpeedoRoadEl = El();
  lastNavTopHeadStr.clear();
  lastNavTopSubStr.clear();
  lastNavTopArrowStr.clear();
  lastNavTopThenStr.clear();
  lastNavTopFixAgeStr.clear();
  lastNavTopProgW.clear();
  lastNavTopPaceStr.clear();
  lastNavTopHomeStr.clear();
  lastGpsDrawInit = false;
  cachedFavsValid = false;
  lastImuUiMs = -1e9;
  gpsHudLastContainer = El();
  gpsHudStructKey.clear();
  gpsBannerArrowEl = El();
  gpsBannerAgeEl = El();
  signMark.reset();  // (v223/b)
  node.remove();
  node = El();
}

void BigMap::key(dom::Event& e) {
  if (rainLocked) {
    if (e.code == "Escape" || e.key == "Escape") {
      const double now = plat::nowMs();
      if (now - lastRainEscMs < 1500.0) {
        setRainLocked(false);
        lastRainEscMs = 0;
      } else {
        lastRainEscMs = now;
      }
    }
    e.preventDefault();
    e.stopPropagation();
    return;
  }
  if ((e.code == "Escape" || e.key == "Escape") && planExpanded && planBox && !planBox.hidden()) {
    planExpanded = false;
    planBox.removeClass("bm-expanded");
    fillPlan();
    redraw();
    e.preventDefault();
    e.stopPropagation();
    return;
  }
  {
    const El target = e.target();
    if (target && target.matches("input") && target.get("type") != "checkbox") return;
  }
  const double step = 90 / std::max(1e-4, activeEffScale());
  const double rotRad = activeMapRotationRad();
  const auto panRel = [&](double rx, double ry) {
    if (std::abs(rotRad) > 1e-4) {
      const double cR = std::cos(rotRad);
      const double sR = std::sin(rotRad);
      cx += rx * cR - ry * sR;
      cz += rx * sR + ry * cR;
    } else {
      cx += rx;
      cz += ry;
    }
  };
  bool used = true;
  if (e.code == "ArrowLeft") panRel(-step, 0);
  else if (e.code == "ArrowRight") panRel(step, 0);
  else if (e.code == "ArrowUp") panRel(0, -step);
  else if (e.code == "ArrowDown") panRel(0, step);
  else if (e.key == "+" || e.code == "NumpadAdd" || e.key == "=") zoom(1.6);
  else if (e.key == "-" || e.code == "NumpadSubtract") zoom(1 / 1.6);
  else if (e.code == "KeyQ") setMapRotationRad(mapUserRotRad - 12.0 * (M_PI / 180.0));
  else if (e.code == "KeyE") setMapRotationRad(mapUserRotRad + 12.0 * (M_PI / 180.0));
  else if (e.code == "KeyN") setMapRotationRad(0.0);
  else if (e.code == "KeyR") adjustTiltAngle(0.12);
  else if (e.code == "KeyF") adjustTiltAngle(-0.12);
  else if (e.code == "Home" && worldOn()) showAllRegions();   // 2.0: every region, and back
  else used = false;
  if (used) {
    // the arrows move the map here, not the car
    e.preventDefault();
    e.stopPropagation();
    redraw();
  }
}

void BigMap::zoom(double factor, std::optional<double> px, std::optional<double> py) {
  const dom::Rect r = canvas.el().getBoundingClientRect();
  const double mx = (px ? *px : r.left + r.width * 0.5) - r.left;
  const double my = (py ? *py : r.top + r.height * activeAnchorYRatio()) - r.top;
  const auto [wx0, wz0] = screenToWorld(mx, my, r.width, r.height);
  // (2.0: minScale() – with the world the map goes out as far as WorldLayer::MIN_SCALE)
  scale = std::min(MAX_SCALE, std::max(minScale(), scale * factor));
  const auto [wx1, wz1] = screenToWorld(mx, my, r.width, r.height);
  // world point under the cursor before and after must be the same (exact in both 2D and 2.5D)
  cx += (wx0 - wx1);
  cz += (wz0 - wz1);
  redraw();
}

// --- v223/b (issue #6 item 8) ---
void BigMap::dismissSignMark(bool hideSpotBar) {
  signMark.reset();
  otherSignMarks.clear();
  signActionsExpanded = false;
  if (batchLinesAutoHiddenForSign) {
    batchLinesAutoHiddenForSign = false;
    batchLinesHidden = false;
  }
  if (hideSpotBar && spotBar) {
    spotBar.removeClass("bm-spot-sign");
    spotBar.hidden(true);
  }
  updateBatchReopenUi();
}

void BigMap::showSign(double x, double z, const std::string& title, std::vector<std::array<double, 2>> otherSame) {
  // 3.3.1: Keep sign centered & completely unobstructed — close batch drawer and temporarily hide City 50 km lines
  // (restored automatically when the sign banner is closed, or toggleable in 1 tap!).
  closeBatchRoutesBar(false);
  if (previewPlan && !previewPlan->days.empty() && !batchLinesHidden) {
    batchLinesHidden = true;
    batchLinesAutoHiddenForSign = true;
  }
  signMark = std::array<double, 2>{x, z};
  otherSignMarks = std::move(otherSame);
  signActionsExpanded = false;
  // (close up, as for the car's own surroundings: the sign among the roads and houses round it)
  goTo(x, z, 1.6, title);
  updateBatchReopenUi();
  redraw();
}
// --- end v223/b ---

void BigMap::choose(double px, double py) {
  const dom::Rect r = canvas.el().getBoundingClientRect();
  if (signMark) dismissSignMark(false);  // (v223/b: a tap elsewhere – the sign's marker goes)
  // 3.0.3 / 3.0.7: picking a departure/home/via/recalc point (exact map coordinates by default when exactMapPin is on)
  if (!mapPickPurpose.empty()) {
    const auto [wx, wz] = screenToWorld(px - r.left, py - r.top, r.width, r.height);
    SpawnJson picked;
    const bool wantRoadSnap = (mapPickPurpose == "addAvoidRoad" || mapPickPurpose == "addAvoidRoadPreview" ||
                               mapPickPurpose == "addAvoidRoadLive");
    if (host.spotAt) {
      if (auto sp = host.spotAt(wx, wz)) {
        picked = *sp;
        if (plannerCfg.exactMapPin && !wantRoadSnap) {
          const double d = std::hypot(sp->x - wx, sp->z - wz);
          picked.x = wx;
          picked.z = wz;
          picked.rough = true;
          if (d > 60.0) picked.name.clear();
        }
      }
    }
    if (picked.kind.empty()) {
      picked.x = wx;
      picked.z = wz;
      picked.kind = "street";
      picked.rough = true;
    }
    const std::string purpose = mapPickPurpose;
    mapPickPurpose.clear();
    spotBar.hidden(true);
    if (purpose == "zoneStart") {
      zoneStartSpot = picked;
      planTab = "zone";
      planBox.hidden(false);
      fillPlan();
      redraw();
      return;
    }
    if (purpose == "addAvoidArea") {
      AvoidSpot sp;
      sp.x = picked.x;
      sp.z = picked.z;
      sp.radiusM = 65.0;
      sp.name = !picked.name.empty() ? picked.name : t("avoid.defaultName");
      plannerCfg.avoidAreas.push_back(std::move(sp));
      savePlannerSettings(plannerCfg);
      planBox.hidden(false);
      planStatusMsg = t("avoid.addedOk", {{"name", plannerCfg.avoidAreas.back().name}});
      fillPlan();
      redraw();
      return;
    }
    if (purpose == "addAvoidRoad" || purpose == "addAvoidRoadPreview" || purpose == "addAvoidRoadLive") {
      AvoidRoad ar;
      if (host.pickRoadAt) {
        if (auto rPick = host.pickRoadAt(wx, wz, avoidRoadEntireStreet)) ar = *rPick;
      }
      if (ar.name.empty() && ar.edgeId < 0) {
        ar.x = picked.x;
        ar.z = picked.z;
        ar.x0 = picked.x - 18.0;
        ar.z0 = picked.z;
        ar.x1 = picked.x + 18.0;
        ar.z1 = picked.z;
        ar.name = !picked.name.empty() ? picked.name : t("avoid.roadDefault");
        ar.entireStreet = !picked.name.empty() && avoidRoadEntireStreet;
      }
      addAvoidRoad(ar, purpose == "addAvoidRoadLive" || purpose == "addAvoidRoadPreview");
      if (purpose == "addAvoidRoadPreview") {
        openRoutePreview();
      } else if (purpose == "addAvoidRoadLive") {
        setNavMapView(true);
      } else {
        planBox.hidden(false);
        fillPlan();
      }
      redraw();
      return;
    }
    if (purpose == "addViaStop") {
      stops.push_back(picked);
      tour.reset();
      openRoutePreview();
      if (host.planTour) {
        const double targetM = plannerCfg.tourByDuration
                                   ? durationHoursToTargetMetres(plannerCfg.tourHours, plannerCfg.transport,
                                                                 plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh)
                                   : tourKm * 1000.0;
        const std::shared_ptr<bool> guard = alive;
        auto job = [this, guard, targetM, picked]() -> Task<void> {
          auto res = co_await host.planTour(targetM, picked, nullptr);
          if (!*guard) co_return;
          if (res) {
            tour = std::move(*res);
            renderRoutePreviewSheet();
            redraw();
          }
        };
        job().detach();
      }
      redraw();
      return;
    }
    if (purpose == "setHome" || purpose == "setHomeAndGo") {
      plannerCfg.home.hasHome = true;
      plannerCfg.home.spot = picked;
      if (plannerCfg.home.spot.name.empty()) plannerCfg.home.spot.name = t("home.defaultName");
      savePlannerSettings(plannerCfg);
      planTab = "gps";
      planBox.hidden(false);
      planStatusMsg = t("home.savedOk", {{"name", plannerCfg.home.spot.name}});
      fillPlan();
      redraw();
      if (purpose == "setHomeAndGo") runRouteHome().detach();
      return;
    }
    if (purpose == "recalcPoint") {
      std::optional<SavedPlan> target;
      for (const SavedPlan& sp : loadSavedPlans())
        if (sp.id == recalcTargetPlanId) target = sp;
      if (!target && previewPlan && previewPlan->id == recalcTargetPlanId) target = previewPlan;
      if (target) {
        runRecalculatePlan(*target, recalcTargetDayIdx, picked).detach();
      } else {
        planBox.hidden(false);
        fillPlan();
      }
      redraw();
      return;
    }
  }
  // 3.0.7: Convert screen tap through screenToWorld so taps work accurately in 2.5D / Heading-Up Navigator mode too.
  const auto [tapWX, tapWZ] = screenToWorld(px - r.left, py - r.top, r.width, r.height);
  // a place asked for (the place of a photo to upload: net/online.ts): handed over, nothing else
  if (extraLayers.pick) {
    // (called on a copy: the one asked may clear extraLayers.pick – and close the map – while it runs)
    const std::function<void(double, double)> pick = extraLayers.pick;
    pick(tapWX, tapWZ);
    return;
  }
  // 2.0: far out, or beside the loaded map, a tap is the world's: it picks a region
  if (worldTap(px - r.left, py - r.top)) return;
  // 3.0.0: an online friend on the map: their card with "Teleport to Player"
  {
    const std::vector<BigMapHost::RemotePlayer> remotes = remoteList();
    if (!remotes.empty()) {
      const double tx = px - r.left;
      const double ty = py - r.top;
      const BigMapHost::RemotePlayer* best = nullptr;
      double bestD = 18.0;
      for (const BigMapHost::RemotePlayer& p : remotes) {
        const auto [sx0, sy0] = worldToScreen(p.x, p.z, r.width, r.height);
        const double d = std::hypot(sx0 - tx, sy0 - ty);
        if (d < bestD) {
          bestD = d;
          best = &p;
        }
      }
      if (best) {
        showRemote(*best);
        redraw();
        return;
      }
    }
  }
  selectedRemote.clear();
  const MapProject projTap = [this, w = r.width, h = r.height](double x, double z) { return worldToScreen(x, z, w, h); };
  // a tram, a bus or a stop there: its small window instead
  if (transit && transit->tap(px - r.left, py - r.top, projTap, r.width, r.height)) {
    spot.reset();
    selectedBuilding.reset();
    ++spotLookupGen;
    spotBar.hidden(true);
    return;
  }
  if (transit) transit->closePopup();
  // 3.1.6 / 3.1.8: Smart touch selection on multi-route batches — instant focus on 1 route,
  // or thumb-friendly overlap disambiguation popover when 2+ routes cross under the finger!
  if (previewPlan && !previewPlan->days.empty() && !batchLinesHidden && !zoneSelectMode && !zoneDrawMode && !exportMode) {
    const std::vector<RouteHit> hits = hitPreviewRoutesAt(px - r.left, py - r.top, r.width, r.height);
    if (hits.size() >= 2) {
      spot.reset();
      selectedBuilding.reset();
      ++spotLookupGen;
      if (spotBar) spotBar.hidden(true);
      openRoutePickPopup(hits);
      redraw();
      return;
    }
    if (hits.size() == 1) {
      closeRoutePickPopup();
      const int hitDay = hits[0].dayIndex;
      spot.reset();
      selectedBuilding.reset();
      ++spotLookupGen;
      if (spotBar) spotBar.hidden(true);
      if (previewDayIndex == hitDay) {
        selectPreviewDay(-1, false);
      } else {
        selectPreviewDay(hitDay, false);
      }
      return;
    }
    if (routePickPopup && !routePickPopup.hidden()) {
      closeRoutePickPopup();
      redraw();
      return;
    }
  }
  // an emergency vehicle, a fuel station or a car wash there
  const MapScale sxf = [this, r](double x) { return r.width / 2 + (x - cx) * scale; };
  const MapScale syf = [this, r](double z) { return r.height / 2 + (z - cz) * scale; };
  const std::vector<MapService>* services = host.services ? host.services() : nullptr;
  const std::vector<MapEmergency>* emergencies = host.emergencies ? host.emergencies() : nullptr;
  const std::optional<LayerIcon> icon = layerIconAt(px - r.left, py - r.top, activeEffScale(), sxf, syf, services ? *services : NO_SERVICES, emergencies ? *emergencies : NO_EMERGENCIES, layers, projTap);
  // (a photo of the players of a server: its viewer)
  if (icon && icon->extra) {
    icon->extra();
    return;
  }
  if (icon && icon->em) {
    spot.reset();
    const El bar = spotBar;
    bar.replaceChildren();
    bar.hidden(false);
    const char* const names[4] = {"emPolice", "emAmbulance", "emFire", "emDoctor"};
    El text = el("div");
    text.append(el("b", "", t(icon->em->kind >= 0 && icon->em->kind < 4 ? names[icon->em->kind] : "emPolice")), el("small", "", t(icon->em->call ? "emOnCall" : "emPatrol")));
    bar.append(text);
    if (host.watchPoint && host.canTeleport()) {
      El w = el("button", "btn", t("transitWatch"));
      w.type("button");
      const int id = icon->em->id;
      w.onclick([this, id] {
        if (host.watchPoint) host.watchPoint(BigMapHost::WatchPoint{.kind = "em", .id = id});
      });
      bar.append(w);
    }
    redraw();
    return;
  }
  if (icon && icon->service) {
    const MapService& sv = *icon->service;
    showSpot(sv.x, sv.z, !sv.name.empty() ? sv.name : !sv.brand.empty() ? sv.brand : t(sv.k == "fuel" ? "layerFuel" : "layerWash"));
    // its prices: today's where the player has a key of the price service, else typical ones
    El prices = el("div", "bm-prices");
    if (sv.k == "fuel") {
      bool live = false;
      const std::vector<std::string> fuels = !sv.fuels.empty() ? sv.fuels : std::vector<std::string>{"e10", "e5", "diesel"};
      for (const std::string& fuel : fuels) {
        if (!host.fuelPrice || !FUELS || !FUELS->count(fuel)) continue;
        const BigMapHost::FuelPrice p = host.fuelPrice(sv, fuel);
        live = live || p.live;
        prices.append(el("span", "", FUELS->at(fuel).label + " " + plat::formatNumber(p.price, localeOf(host.lang()), {.minimumFractionDigits = 3, .maximumFractionDigits = 3}) + " €"));
      }
      prices.append(el("small", "", live ? t("priceToday") + " · " + (host.priceSource ? host.priceSource() : "") : t("priceTypical")));
    } else prices.append(el("span", "", t("layerWash") + " 9,90 €"));
    spotBar.prepend(prices);
    return;
  }
  // roadworks or a demonstration there: what it is, where, until when
  const std::optional<RoadEventInfo> ev = eventAt(px - r.left, py - r.top, r.width, r.height);
  if (ev) {
    spot.reset();
    const El bar = spotBar;
    bar.replaceChildren();
    bar.hidden(false);
    El text = el("div");
    const std::string loc = localeOf(host.lang());
    const auto hm = [&loc](double ms) { return timeText(ms, loc); };
    if (ev->kind == "works")
      text.append(el("b", "", t(ev->detail == "lane" ? "eventWorksLane" : ev->detail == "light" ? "eventWorksLight" : ev->detail == "signs" ? "eventWorksSigns" : "eventWorks")),
                  el("small", "", ev->street));
    else
      text.append(el("b", "", ev->active ? t("eventDemoNow", {{"place", ev->detail}, {"until", hm(ev->until)}}) : t("eventDemo", {{"place", ev->detail}, {"from", hm(ev->from)}, {"until", hm(ev->until)}})),
                  el("small", "", ev->street));
    bar.append(text);
    if (host.watchPoint && host.canTeleport()) {
      El w = el("button", "btn", t("transitWatch"));
      w.type("button");
      const RoadEventInfo info = *ev;
      w.onclick([this, info] {
        if (host.watchPoint) host.watchPoint(BigMapHost::WatchPoint{.kind = "event", .ev = info});
      });
      bar.append(w);
    }
    redraw();
    return;
  }
  showSpot(tapWX, tapWZ);
}

/**
 * The lines of public transport as the search may find them (world/…: trams
 * of lines.json.gz and buses of buslines.json.gz, by their number): each with
 * where its first stop is, for putting the map there.
 */
std::vector<LineSource> BigMap::lineSources() {
  TransitSource* src = host.transit ? host.transit() : nullptr;
  const Timetable* tt = src ? src->timetable() : nullptr;
  if (!src || !tt) return {};
  const BigMapHost::Car car = host.car();
  const auto stopPos = [&](const TimetablePattern& p, double& x, double& z) -> bool {
    // Prefer the exact stop place (tram lineStops / pattern places), never a bare first same-name match.
    const int pl = !p.places.empty() ? p.places[0] : -1;
    if (pl >= 0) {
      if (const StopPlaceInfo* info = stopPlaceInfoOf(*tt, pl)) {
        x = info->x;
        z = info->z;
        return true;
      }
    }
    if (src->stops() && pl >= 0 && pl < static_cast<int>(src->stops()->places.size())) {
      x = src->stops()->places[static_cast<size_t>(pl)].x;
      z = src->stops()->places[static_cast<size_t>(pl)].z;
      return true;
    }
    return false;
  };
  struct Cand {
    LineSource src;
    double dist;
  };
  std::vector<Cand> cands;
  const auto add = [&](const char* kind, const std::vector<std::unique_ptr<TimetableLine>>& list) {
    for (const std::unique_ptr<TimetableLine>& l : list) {
      if (!l || l->patterns.empty()) continue;
      double x = 0, z = 0;
      bool has = false;
      for (const TimetablePattern& p : l->patterns) {
        if (!p.stops.empty() && stopPos(p, x, z)) {
          has = true;
          break;
        }
      }
      if (!has) {
        if (const std::vector<StopSource>* stopList = host.stops ? host.stops() : nullptr) {
          if (!l->patterns.empty() && !l->patterns[0].stops.empty()) {
            for (const StopSource& st : *stopList)
              if (st.name == l->patterns[0].stops[0]) {
                x = st.x;
                z = st.z;
                has = true;
                break;
              }
          }
        }
      }
      cands.push_back(Cand{LineSource{l->ref, kind, has ? x : 0, has ? z : 0, l->index}, has ? std::hypot(x - car.x, z - car.z) : 1e18});
    }
  };
  add("tram", tt->lines);
  add("bus", tt->buses);
  // Real local lines first (near the player/map centre), then by tram before bus, so searching "5"
  // in Baunatal finds the KVG tram 5 / city bus near here, not a distant regional line of another town.
  std::stable_sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
    const bool at = a.dist < 60000.0, bt = b.dist < 60000.0;
    if (at != bt) return at;
    if ((a.src.kind == "tram") != (b.src.kind == "tram")) return a.src.kind == "tram";
    return a.dist < b.dist;
  });
  std::vector<LineSource> out;
  out.reserve(cands.size());
  for (const Cand& c : cands) out.push_back(c.src);
  return out;
}

void BigMap::goTo(double x, double z, double scale_, const std::string& name) {
  cx = x;
  cz = z;
  scale = std::max(scale, scale_);
  if (transit) transit->closePopup();
  showSpot(x, z, name);
}

void BigMap::note(const std::string& text) {
  spot.reset();
  const El bar = spotBar;
  bar.removeClass("bm-spot-sign");
  bar.replaceChildren();
  bar.hidden(false);
  El closeBtn = el("button", "btn ghost bm-spot-close", "✕");
  closeBtn.type("button");
  closeBtn.title(t("realityClose"));
  closeBtn.setAttribute("aria-label", t("realityClose"));
  closeBtn.onclick([this, bar] {
    bar.hidden(true);
    redraw();
  });
  bar.append(closeBtn, el("span", "", text));
  redraw();
}

bool BigMap::isNavigatorOrPlanContext() const {
  if (navMapView || routePreviewOpen || !mapPickPurpose.empty()) return true;
  if (planBox && !planBox.hidden()) return true;
  if (host.gpsNavState && host.gpsNavState().active) return true;
  return false;
}

void BigMap::showSpot(double x, double z, const std::string& name) {
  // 2.0: the place panel takes the place of a region's card
  selectedRemote.clear();
  if (chosen) {
    chosen.reset();
    fillRegion();
  }
  foreignSpot.reset();   // 2.0
  const uint64_t lookupGen = ++spotLookupGen;

  // 3.1.9: Detect tapped building footprint & resolve its exact house address synchronously when loaded.
  std::optional<Footprints::BuildingHit> bldg;
  if (host.buildings) {
    if (const Footprints* fp = host.buildings()) {
      bldg = fp->buildingAt(x, z, 2.0);
    }
  }
  selectedBuilding = bldg;

  std::optional<AddressHit> houseHit;
  if (name.empty() && host.addressesNow) {
    if (const AddressIndex* idx = host.addressesNow()) {
      if (bldg) {
        auto inPoly = [&bldg](double hx, double hz) { return bldg->contains(hx, hz); };
        houseHit = idx->nearestHouse(x, z, 38.0, inPoly);
        if (!houseHit) houseHit = idx->nearestHouse(bldg->cx, bldg->cz, 38.0, inPoly);
      } else {
        houseHit = idx->nearestHouse(x, z, 18.0);
      }
    }
  }

  const bool navCtx = isNavigatorOrPlanContext();
  const bool useExactPin = plannerCfg.exactMapPin && navCtx;
  if (useExactPin) {
    SpawnJson exact;
    exact.x = x;
    exact.z = z;
    exact.kind = "street";
    exact.rough = true;
    if (host.spotAt) {
      if (auto near = host.spotAt(x, z)) {
        exact.yaw = near->yaw;
        if (std::hypot(near->x - x, near->z - z) <= 60.0 && !near->name.empty()) {
          exact.name = near->name;
        }
      }
    }
    if (!name.empty()) exact.name = name;
    else if (houseHit) exact.name = houseHit->label;
    spot = std::move(exact);
  } else {
    spot = host.spotAt ? host.spotAt(x, z) : std::nullopt;
    if (!spot && (bldg || houseHit || signMark)) {
      SpawnJson fallback;
      fallback.x = signMark ? (*signMark)[0] : (bldg ? bldg->cx : x);
      fallback.z = signMark ? (*signMark)[1] : (bldg ? bldg->cz : z);
      fallback.kind = "street";
      fallback.rough = true;
      spot = std::move(fallback);
    }
    if (spot) {
      if (!name.empty()) spot->name = name;
      else if (houseHit) spot->name = houseHit->label;
    }
  }
  const El bar = spotBar;
  const bool isSignView = signMark.has_value();
  bar.toggleClass("bm-spot-sign", isSignView);
  bar.replaceChildren();
  bar.hidden(false);
  // (a way out of the panel without choosing anything: close it)
  El closeBtn = el("button", "btn ghost bm-spot-close", "✕");
  closeBtn.type("button");
  closeBtn.title(t("realityClose"));
  closeBtn.setAttribute("aria-label", t("realityClose"));
  closeBtn.onclick([this, bar] {
    spot.reset();
    selectedBuilding.reset();
    ++spotLookupGen;
    if (signMark) dismissSignMark(false);
    bar.removeClass("bm-spot-sign");
    bar.hidden(true);
    redraw();
  });
  if (!isSignView) bar.append(closeBtn);
  selectedRemote.clear();
  if (!spot) {
    if (isSignView) bar.append(closeBtn);
    bar.append(el("span", "", t("addressNoRoad")));
  } else {
    const SpawnJson s = *spot;
    const double pinX = isSignView ? (*signMark)[0] : (bldg ? bldg->cx : (useExactPin ? x : s.x));
    const double pinZ = isSignView ? (*signMark)[1] : (bldg ? bldg->cz : (useExactPin ? z : s.z));
    const auto [lat, lon] = host.latLon(pinX, pinZ);
    const bool isHouseDisplay = !isSignView && (bldg.has_value() || houseHit.has_value());
    const std::string initialLabel = !s.name.empty() ? s.name : (bldg ? t("mapBuilding") : t("mapPlace"));
    const std::string coordsText = toFixed(lat, 5) + ", " + toFixed(lon, 5);
    El text = el("div", isSignView ? "bm-spot-sign-info" : "");
    std::string prefix = isSignView ? "⚠️ " : (isHouseDisplay ? "🏠 " : "");
    std::string subStr = (bldg && !houseHit && name.empty()) ? (t("mapAddressLoading") + " · " + coordsText) : coordsText;
    if (isSignView && !otherSignMarks.empty()) {
      subStr += " · " + t("signMap.othersNearby", {{"n", static_cast<double>(otherSignMarks.size())}});
    }
    El titleEl = el("b", "", prefix + initialLabel);
    El subEl = el("small", "bm-spot-addr-sub", subStr);
    text.append(titleEl, subEl);

    El actionsHost = bar;
    if (isSignView) {
      El signHead = el("div", "bm-spot-sign-row");
      signHead.append(closeBtn, text);
      if (previewPlan && !previewPlan->days.empty()) {
        El visBtn = el("button", batchLinesHidden ? "btn ghost bm-spot-vis-btn on" : "btn ghost bm-spot-vis-btn",
                       batchLinesHidden ? ("👁 " + t("batch.showLinesShort")) : ("🙈 " + t("batch.hideLinesShort")));
        visBtn.type("button");
        visBtn.title(t(batchLinesHidden ? "batch.showLines" : "batch.hideLines"));
        visBtn.onclick([this, x, z, name] {
          batchLinesAutoHiddenForSign = false;
          setBatchLinesHidden(!batchLinesHidden, false);
          showSpot(x, z, name);
        });
        signHead.append(visBtn);
      }
      El moreBtn = el("button", signActionsExpanded ? "btn ghost bm-spot-more-btn on" : "btn ghost bm-spot-more-btn",
                      signActionsExpanded ? "▴" : "⋯");
      moreBtn.type("button");
      moreBtn.title(t("signMap.moreActions"));
      moreBtn.setAttribute("aria-label", t("signMap.moreActions"));
      moreBtn.onclick([this, x, z, name] {
        signActionsExpanded = !signActionsExpanded;
        showSpot(x, z, name);
      });
      signHead.append(moreBtn);
      bar.append(signHead);

      El actionsWrap = el("div", "bm-spot-actions");
      actionsWrap.hidden(!signActionsExpanded);
      bar.append(actionsWrap);
      actionsHost = actionsWrap;
    } else {
      bar.append(text);
    }

    El copyBtn = el("button", "btn ghost bm-spot-copy", "📋");
    copyBtn.type("button");
    copyBtn.title(t("mapCopyAddress"));
    copyBtn.setAttribute("aria-label", t("mapCopyAddress"));
    copyBtn.hidden(!houseHit && s.name.empty());
    copyBtn.onclick([this, copyBtn, s] {
      const std::string addr = (spot && !spot->name.empty()) ? spot->name : s.name;
      if (addr.empty()) return;
      plat::copyText(addr);
      copyBtn.textContent("✓");
    });
    actionsHost.append(copyBtn);

    const auto currentSpot = [this, s]() -> SpawnJson { return spot ? *spot : s; };
    const bool hasNavAction = static_cast<bool>(host.startGpsNav || host.planHomeRoute);
    if (navMapView) {
      if (hasNavAction) {
        El navBtn = el("button", "btn bm-spot-nav-btn", "🧭 " + t("navView.navHereBtn"));
        navBtn.type("button");
        navBtn.onclick([this, currentSpot, bar] {
          bar.hidden(true);
          navigateToSpot(currentSpot()).detach();
        });
        actionsHost.append(navBtn);
      }
      El addVia = el("button", "btn ghost", t("planAdd"));
      addVia.type("button");
      addVia.onclick([this, currentSpot, bar] {
        stops.push_back(currentSpot());
        spot.reset();
        selectedBuilding.reset();
        tour.reset();
        tourNote = "";
        bar.hidden(true);
        openRoutePreview();
      });
      actionsHost.append(addVia);
    } else if (host.canTeleport()) {
      // (the aeroplane: in the air there, at the height chosen beside the button)
      const bool air = host.flying && host.flying() && host.teleportAir;
      El go = el("button", "btn", t(air ? "mapTeleportPlane" : "mapTeleport"));
      go.type("button");
      go.onclick([this, air, currentSpot] {
        const SpawnJson cur = currentSpot();
        if (air) {
          if (host.teleportAir) host.teleportAir(cur, airHeight);
        } else host.teleport(cur);
      });
      // … or drive there (or have the car drive there by itself)
      El add = el("button", "btn ghost", t("planAdd"));
      add.type("button");
      add.onclick([this, currentSpot, bar] {
        stops.push_back(currentSpot());
        spot.reset();
        selectedBuilding.reset();
        tour.reset();
        tourNote = "";
        bar.hidden(true);
        planTab = "route";
        planBox.hidden(false);
        fillPlan();
        redraw();
      });
      if (air) {
        El h = el("label", "bm-height");
        El sel = el("select");
        for (const int m : {150, 300, 600, 1000, 1500, 2000, 3000}) {
          El op = el("option", "", std::to_string(m) + " m (" + jsStr(jsRound((m * 3.28084) / 50) * 50) + " ft)");
          op.value(std::to_string(m));
          sel.append(op);
        }
        sel.value(jsStr(airHeight));
        sel.onchange([this, sel] { airHeight = jsNumber(sel.value()); });
        h.append(el("span", "", t("planeHeight")), sel);
        actionsHost.append(h, go);
      } else actionsHost.append(go, add);
      // (v223/b, issue #6 item 5: somebody walking there – the camera goes with them)
      if (const int who = host.watchPoint && host.personNear ? host.personNear(s.x, s.z) : 0) {
        El w = el("button", "btn ghost bm-watch-person", "🚶 " + t("watchPersonHere"));
        w.type("button");
        w.onclick([this, who] {
          if (host.watchPoint) host.watchPoint(BigMapHost::WatchPoint{.kind = "ped", .id = who});
        });
        actionsHost.append(w);
      }
      // … or straight there by the autopilot (the aeroplane flies there and circles – or lands, if it is an airfield)
      El autoBtn = el("button", "btn", t(host.flying && host.flying() ? "autoFlyHere" : "autoDriveHere"));
      autoBtn.type("button");
      autoBtn.onclick([this, currentSpot] {
        stops.clear();
        tour.reset();
        host.startTrip({currentSpot()}, false, nullptr);
      });
      actionsHost.append(autoBtn);
      if (navCtx && hasNavAction) {
        El navBtn = el("button", "btn ghost bm-spot-nav-btn", "🧭 " + t("navView.navHereBtn"));
        navBtn.type("button");
        navBtn.onclick([this, currentSpot, bar] {
          bar.hidden(true);
          navigateToSpot(currentSpot()).detach();
        });
        actionsHost.append(navBtn);
      }
    } else if (host.menu && host.menu()) {
      // (from the main menu: start here, add as a destination, or drive straight there)
      El go = el("button", "btn", t("mapTeleport"));
      go.type("button");
      go.onclick([this, currentSpot] { host.teleport(currentSpot()); });
      actionsHost.append(go);
      if (canPlanNow()) {
        El add = el("button", "btn ghost", t("planAdd"));
        add.type("button");
        add.onclick([this, currentSpot, bar] {
          stops.push_back(currentSpot());
          spot.reset();
          selectedBuilding.reset();
          tour.reset();
          tourNote = "";
          bar.hidden(true);
          planTab = "route";
          planBox.hidden(false);
          fillPlan();
          redraw();
        });
        El autoBtn = el("button", "btn", t("autoDriveHere"));
        autoBtn.type("button");
        autoBtn.onclick([this, currentSpot] {
          stops.clear();
          tour.reset();
          host.startTrip({currentSpot()}, false, nullptr);
        });
        actionsHost.append(add, autoBtn);
      }
      if (navCtx && hasNavAction) {
        El navBtn = el("button", "btn ghost bm-spot-nav-btn", "🧭 " + t("navView.navHereBtn"));
        navBtn.type("button");
        navBtn.onclick([this, currentSpot, bar] {
          bar.hidden(true);
          navigateToSpot(currentSpot()).detach();
        });
        actionsHost.append(navBtn);
      }
    } else if (navCtx) {
      if (canPlanNow()) {
        El add = el("button", "btn ghost", t("planAdd"));
        add.type("button");
        add.onclick([this, currentSpot, bar] {
          stops.push_back(currentSpot());
          spot.reset();
          selectedBuilding.reset();
          tour.reset();
          tourNote = "";
          bar.hidden(true);
          planTab = "route";
          planBox.hidden(false);
          fillPlan();
          redraw();
        });
        actionsHost.append(add);
      }
      if (hasNavAction) {
        El navBtn = el("button", "btn bm-spot-nav-btn", "🧭 " + t("navView.navHereBtn"));
        navBtn.type("button");
        navBtn.onclick([this, currentSpot, bar] {
          bar.hidden(true);
          navigateToSpot(currentSpot()).detach();
        });
        actionsHost.append(navBtn);
      }
    }
    {
      El setHomeBtn = el("button", "btn ghost bm-spot-home-btn", "🏠 " + t("home.setHereBtn"));
      setHomeBtn.type("button");
      setHomeBtn.onclick([this, currentSpot, bar] {
        const SpawnJson cur = currentSpot();
        plannerCfg.home.hasHome = true;
        plannerCfg.home.spot = cur;
        if (plannerCfg.home.spot.name.empty()) plannerCfg.home.spot.name = t("home.defaultName");
        savePlannerSettings(plannerCfg);
        syncGpsHomeAndBudget();
        planStatusMsg = t("home.savedOk", {{"name", plannerCfg.home.spot.name}});
        bar.hidden(true);
        if (planBox && !planBox.hidden()) fillPlan();
        if (navMapView) renderNavMapOverlay();
        redraw();
      });
      actionsHost.append(setHomeBtn);
    }
    // 3.3.4: 1-tap "Use as start point" for zone / City 50 km planning (the departure and return point of the routes)
    if (canPlanNow() || navCtx) {
      El startBtn = el("button", "btn ghost bm-spot-start-btn", "📍 " + t("zone.useAsStart"));
      startBtn.type("button");
      startBtn.onclick([this, currentSpot, bar] {
        SpawnJson cur = currentSpot();
        if (cur.name.empty()) cur.name = t("zone.customStart");
        zoneStartSpot = cur;
        planStatusMsg = t("zone.startSet", {{"name", cur.name}});
        bar.hidden(true);
        if (planBox && !planBox.hidden()) fillPlan();
        redraw();
      });
      actionsHost.append(startBtn);
    }
    // 3.3.1: 1-tap "Can't pass here" / "Allow road" toggle for any tapped road/spot (persists to avoidRoads & replans!)
    if (canPlanNow() || navCtx) {
      const int blockedIdx = findAvoidRoadIndexNear(s.x, s.z, s.name);
      El blkBtn = el("button", blockedIdx >= 0 ? "btn bm-spot-block-btn on" : "btn ghost bm-spot-block-btn",
                     blockedIdx >= 0 ? ("✓ " + t("avoid.unblockBtn")) : ("🚫 " + t("avoid.cantPassBtn")));
      blkBtn.type("button");
      blkBtn.title(t(blockedIdx >= 0 ? "avoid.unblockBtn" : "avoid.cantPassHint"));
      blkBtn.onclick([this, currentSpot, x, z, name, navCtx] {
        const SpawnJson cur = currentSpot();
        toggleBlockRoadAt(cur.x, cur.z, cur.name, navCtx);
        showSpot(x, z, name);
      });
      actionsHost.append(blkBtn);
    }
    // a car put down here (on foot, at a crane): only on the area in memory, inside the dashed line
    const std::string can = (!navMapView && host.canSpawnCar) ? host.canSpawnCar(x, z) : "no";
    if (can == "ok") {
      El carBtn = el("button", "btn ghost", t("mapSpawnCar"));
      carBtn.type("button");
      carBtn.onclick([this, x, z] {
        if (host.spawnCar) host.spawnCar(x, z);
      });
      actionsHost.append(carBtn);
    } else if (can == "outside") actionsHost.append(el("small", "", t("spawnCarOutside")));
    // a favourite place: kept on this device, a star on the map, in the list of the plan panel
    std::optional<FavouriteRecord> fav;
    for (const FavouriteRecord& fr : loadFavourites())
      if (std::hypot(fr.x - s.x, fr.z - s.z) <= 20) {
        fav = fr;
        break;
      }
    El star = el("button", "btn ghost", fav ? "★ " + t("favRemove") : "☆ " + t("favAdd"));
    star.type("button");
    star.onclick([this, fav, currentSpot, x, z, name] {
      const SpawnJson cur = currentSpot();
      if (fav) removeFavourite(fav->x, fav->z);
      else saveFavourite({.name = !cur.name.empty() ? cur.name : t("mapPlace"), .x = cur.x, .z = cur.z, .yaw = cur.yaw});
      cachedFavsValid = false;
      invalidateMapSnap();
      showSpot(x, z, name);
      if (!planBox.hidden()) fillPlan();
    });
    actionsHost.append(star);

    // 3.1.9: If no exact house number was resolved synchronously, fetch local AddressIndex and/or Photon reverse geocode asynchronously.
    if (name.empty() && !houseHit) {
      resolveSpotAddressAsync(lookupGen, x, z, bldg, titleEl, subEl, copyBtn).detach();
    }
  }
  redraw();
}

Task<void> BigMap::resolveSpotAddressAsync(uint64_t gen, double tapX, double tapZ,
                                           std::optional<Footprints::BuildingHit> bldg,
                                           dom::El titleEl, dom::El subEl, dom::El copyBtn) {
  const std::shared_ptr<bool> guard = alive;
  const double qx = bldg ? bldg->cx : tapX;
  const double qz = bldg ? bldg->cz : tapZ;
  const auto [lat, lon] = host.latLon(qx, qz);
  const std::string coordsText = toFixed(lat, 5) + ", " + toFixed(lon, 5);

  std::string resolved;
  bool exactHouse = false;

  if (host.loadAddresses) {
    try {
      AddressIndex* idx = co_await host.loadAddresses();
      if (!*guard || spotLookupGen != gen) co_return;
      if (idx) {
        std::optional<AddressHit> hit;
        if (bldg) {
          auto inPoly = [&bldg](double hx, double hz) { return bldg->contains(hx, hz); };
          hit = idx->nearestHouse(tapX, tapZ, 38.0, inPoly);
          if (!hit) hit = idx->nearestHouse(bldg->cx, bldg->cz, 38.0, inPoly);
        } else {
          hit = idx->nearestHouse(tapX, tapZ, 18.0);
        }
        if (hit && !hit->label.empty()) {
          resolved = hit->label;
          exactHouse = true;
        }
      }
    } catch (...) {
    }
  }

  if (!exactHouse && (bldg.has_value() || (spot && spot->name.empty()))) {
    try {
      const std::optional<ReverseAddressHit> rev = co_await reverseGeocodePhoton(lat, lon, host.lang());
      if (!*guard || spotLookupGen != gen) co_return;
      if (rev && !rev->label.empty()) {
        resolved = rev->label;
        exactHouse = rev->hasHouseNumber;
      }
    } catch (...) {
    }
  }

  if (!*guard || spotLookupGen != gen) co_return;
  if (!resolved.empty()) {
    if (spot) spot->name = resolved;
    if (titleEl) titleEl.textContent(((bldg || exactHouse) ? "🏠 " : "") + resolved);
    if (copyBtn) copyBtn.hidden(false);
  }
  if (subEl) subEl.textContent(coordsText);
}

void BigMap::showRemote(const BigMapHost::RemotePlayer& p) {
  selectedRemote = p.id;
  if (chosen) {
    chosen.reset();
    fillRegion();
  }
  foreignSpot.reset();
  spot.reset();
  if (signMark) dismissSignMark(false);
  const El bar = spotBar;
  bar.removeClass("bm-spot-sign");
  bar.replaceChildren();
  bar.hidden(false);
  El closeBtn = el("button", "btn ghost bm-spot-close", "✕");
  closeBtn.type("button");
  closeBtn.title(t("realityClose"));
  closeBtn.setAttribute("aria-label", t("realityClose"));
  closeBtn.onclick([this, bar] {
    selectedRemote.clear();
    spot.reset();
    bar.hidden(true);
    redraw();
  });
  bar.append(closeBtn);
  const std::string paint = p.paint.empty() ? std::string("#38b6ff") : p.paint;
  const std::string displayName = p.name.empty() ? std::string("Player") : p.name;
  El swatch = el("span", "");
  swatch.style("display", "inline-block");
  swatch.style("width", "11px");
  swatch.style("height", "11px");
  swatch.style("border-radius", "50%");
  swatch.style("background", paint);
  swatch.style("border", "1.5px solid #fff");
  swatch.style("margin-right", "6px");
  swatch.style("vertical-align", "middle");
  El text = el("div");
  El titleEl = el("b", "");
  titleEl.append(swatch, displayName);
  std::string info = "Online player";
  if (std::isfinite(p.speedKmh) && p.speedKmh > 0.5) info += " · " + std::to_string(static_cast<int>(std::lround(p.speedKmh))) + " km/h";
  if (!p.vehicleKind.empty() && p.vehicleKind != "car") info += " · " + p.vehicleKind;
  if (host.latLon) {
    const auto [lat, lon] = host.latLon(p.x, p.z);
    info += " · " + toFixed(lat, 5) + ", " + toFixed(lon, 5);
  }
  text.append(titleEl, el("small", "", info));
  bar.append(text);
  const bool canGo = host.canTeleport ? host.canTeleport() : false;
  if (canGo && host.teleport) {
    SpawnJson dest;
    if (host.spotAt) {
      if (std::optional<SpawnJson> s = host.spotAt(p.x, p.z)) dest = *s;
    }
    if (dest.name.empty()) dest.name = displayName;
    if (dest.kind.empty()) dest.kind = "street";
    if (!host.spotAt || (std::hypot(dest.x - p.x, dest.z - p.z) > 2.0)) {
      dest.x = p.x;
      dest.z = p.z;
      dest.yaw = p.yaw;
      dest.rough = true;
    }
    El go = el("button", "btn bm-remote-teleport", "Teleport to " + displayName);
    go.type("button");
    go.onclick([this, dest] {
      if (host.teleport) host.teleport(dest);
    });
    bar.append(go);
  }
  redraw();
}

void BigMap::drawEvents(const Ctx2D& g, double W, double H, double s) {
  const std::vector<RoadEventInfo>* all = host.events ? host.events() : nullptr;
  std::vector<const RoadEventInfo*> list;
  if (all)
    for (const RoadEventInfo& e : *all)
      if (e.kind == "works" ? layers.works : layers.demos) list.push_back(&e);
  if (list.empty()) return;
  const auto proj = [this, W, H](double x, double z) { return worldToScreen(x, z, W, H); };
  g.save();
  for (const RoadEventInfo* e : list) {
    if (e->kind != "demo" || e->line.size() < 4) continue;
    g.strokeStyle(e->active ? "rgba(230, 40, 40, 0.9)" : "rgba(230, 40, 40, 0.45)");
    g.lineWidth(std::max(3.0, std::min(8.0, 6 * s)));
    g.setLineDash({8, 6});
    g.beginPath();
    for (size_t i = 0; i + 1 < e->line.size(); i += 2) {
      const auto [px, py] = proj(e->line[i], e->line[i + 1]);
      if (i == 0) g.moveTo(px, py);
      else g.lineTo(px, py);
    }
    g.stroke();
  }
  g.setLineDash({});
  g.textAlign("center");
  g.textBaseline("middle");
  for (const RoadEventInfo* e : list) {
    const auto [x, y] = proj(e->x, e->z);
    if (x < -20 || y < -20 || x > W + 20 || y > H + 20) continue;
    // (a warning triangle: orange for works, red for a demonstration – faded when it is not on now; always upright!)
    g.globalAlpha(e->active || e->kind == "works" ? 1 : 0.55);
    g.fillStyle(e->kind == "works" ? "#ff9f1a" : "#e62828");
    g.strokeStyle("#1b1208");
    g.lineWidth(2);
    g.beginPath();
    g.moveTo(x, y - 11);
    g.lineTo(x + 11, y + 8);
    g.lineTo(x - 11, y + 8);
    g.closePath();
    g.fill();
    g.stroke();
    g.fillStyle(e->kind == "works" ? "#1b1208" : "#ffffff");
    g.font("700 11px system-ui, sans-serif");
    g.fillText(e->kind == "works" ? "⚒" : "!", x, y + 2);
  }
  g.restore();
}

std::optional<RoadEventInfo> BigMap::eventAt(double px, double py, double W, double H) {
  const std::vector<RoadEventInfo>* all = host.events ? host.events() : nullptr;
  if (!all) return std::nullopt;
  const RoadEventInfo* best = nullptr;
  double bestD = 18;
  for (const RoadEventInfo& e : *all) {
    if (!(e.kind == "works" ? layers.works : layers.demos)) continue;
    const auto [ex, ey] = worldToScreen(e.x, e.z, W, H);
    const double d = std::hypot(ex - px, ey - py);
    if (d < bestD) {
      bestD = d;
      best = &e;
    }
  }
  if (!best) return std::nullopt;
  return *best;
}

void BigMap::markMapGesture(double holdMs) {
  const double until = plat::nowMs() + holdMs;
  if (until > mapGestureUntilMs) mapGestureUntilMs = until;
  if (mapSettlePending || !node) return;
  mapSettlePending = true;
  const std::shared_ptr<bool> guard = alive;
  auto checkSettle = std::make_shared<std::function<void()>>();
  std::weak_ptr<std::function<void()>> again = checkSettle;
  *checkSettle = [this, guard, again] {
    if (!*guard || !node) {
      mapSettlePending = false;
      return;
    }
    const double now = plat::nowMs();
    if (!pointers.empty() || now < mapGestureUntilMs) {
      const double waitMs = !pointers.empty() ? 80.0 : std::clamp(mapGestureUntilMs - now + 10.0, 20.0, 160.0);
      if (auto fn = again.lock()) plat::setTimeout([fn] { (*fn)(); }, waitMs);
      return;
    }
    mapSettlePending = false;
    if (mapGestureActive) {
      mapGestureActive = false;
      redraw();
    }
  };
  plat::setTimeout([checkSettle] { (*checkSettle)(); }, holdMs + 10.0);
}

void BigMap::onAerialTileLoaded() {
  if (useGpuMap() && gpuBaseValid) {
    // 3.1.6 GPU pipeline: newly decoded satellite tiles upload directly to the GLES 3.0 texture pool
    // without invalidating or re-rasterizing the cached vector base map!
    gpuAerialRefreshOnly = true;
  } else {
    invalidateMapSnap();
  }
  if (!node) return;
  if (pointers.empty() && photos && photos->loadingNow() == 0) {
    mapAerialRedrawPending = false;
    redraw();
    return;
  }
  if (mapAerialRedrawPending) return;
  mapAerialRedrawPending = true;
  const std::shared_ptr<bool> guard = alive;
  plat::setTimeout(
      [this, guard] {
        if (!*guard) return;
        mapAerialRedrawPending = false;
        if (node) redraw();
      },
      useGpuMap() ? 45.0 : 110.0);
}

void BigMap::redraw() {
  if (!node) return;
  updateBatchReopenUi();
  if (frame) return;
  frame = plat::requestAnimationFrame([this](double) {
    frame = 0;
    draw();
  });
}

/** (the end of draw(): the scale, and whose pictures these are) */
void BigMap::drawScale(double W, double s, bool aerial) {
  // scale: a round number of metres that is about a fifth of the width
  const double want = std::min(W / 5, 150.0) / s;
  const double pow = std::pow(10.0, std::floor(std::log10(want)));
  const double metres = (want / pow >= 5 ? 5 : want / pow >= 2 ? 2 : 1) * pow;
  const std::string lang = host.lang();
  const std::string barW = jsStr(jsRound(metres * s)) + "px";
  if (barW != lastScaleBarW) {
    lastScaleBarW = barW;
    scaleBar.style("width", barW);
  }
  const std::string label = metres >= 1000 ? formatUnit(metres / 1000, Unit::Kilometer, lang) : formatUnit(metres, Unit::Meter, lang);
  if (scaleText.textContent() != label) scaleText.textContent(label);
  // whose pictures these are
  // 2.0: the credits of the sources on the screen (drawAerialLayer)
  const std::string creditText = aerial && photos ? aerialCredit : "";
  if (credit.textContent() != creditText) credit.textContent(creditText);
}

void BigMap::drawBuildings(
    const Ctx2D& g, double W, double H, double s,
    double minX, double minZ, double maxX, double maxZ,
    bool aerial, bool pass25d) {
  if (!layers[LayerId::buildings]) return;
  const MapStyle& st = style();

  if (!pass25d) {
    // 1. Coarse built-up urban density shading from FarGround (covers the full map beyond loaded tiles)
    if (!aerial && host.farGround && s >= 0.025) {
      const FarGround* fg = host.farGround();
      if (fg && fg->buildings && fg->cell > 0 && fg->w > 0 && fg->h > 0 &&
          fg->buildings->size() >= static_cast<size_t>(fg->w) * static_cast<size_t>(fg->h)) {
        const int ix0 = std::max(0, static_cast<int>(std::floor((minX - fg->minX) / fg->cell)));
        const int ix1 = std::min(fg->w - 1, static_cast<int>(std::ceil((maxX - fg->minX) / fg->cell)));
        const int iz0 = std::max(0, static_cast<int>(std::floor((minZ - fg->minZ) / fg->cell)));
        const int iz1 = std::min(fg->h - 1, static_cast<int>(std::ceil((maxZ - fg->minZ) / fg->cell)));
        if (ix0 <= ix1 && iz0 <= iz1) {
          const int spanX = ix1 - ix0 + 1;
          const int spanZ = iz1 - iz0 + 1;
          int stride = 1;
          while ((spanX / stride) * (spanZ / stride) > 2400) stride *= 2;
          const double cellW = static_cast<double>(fg->cell * stride);
          g.save();
          g.fillStyle(st.builtArea);
          g.beginPath();
          bool any = false;
          for (int iz = iz0; iz <= iz1; iz += stride) {
            const size_t row = static_cast<size_t>(iz) * static_cast<size_t>(fg->w);
            const double wz = fg->minZ + iz * fg->cell;
            for (int ix = ix0; ix <= ix1; ix += stride) {
              if ((*fg->buildings)[row + static_cast<size_t>(ix)] > 0) {
                g.rect(fg->minX + ix * fg->cell, wz, cellW, cellW);
                any = true;
              }
            }
          }
          if (any) g.fill();
          g.restore();
        }
      }
    }

    // 2. Crisp 2D building footprints from loaded tiles (drawn beneath roads so street geometry stays clear)
    if (navTilt <= 0.02 && s >= 0.14 && host.buildings) {
      const Footprints* fp = host.buildings();
      if (fp && !fp->empty()) {
        g.save();
        g.globalAlpha(aerial ? 0.28 : 1.0);
        g.fillStyle(st.buildingFill);
        g.strokeStyle(st.buildingStroke);
        g.lineWidth(std::max(0.8 / s, 0.55));
        g.lineJoin("miter");
        g.beginPath();
        int drawn = 0;
        fp->forEachInBox(minX, minZ, maxX, maxZ, [&](const double* pts, size_t cnt, float) {
          if (drawn >= 1200 || cnt < 3) return;
          g.polyline(pts, cnt, true);
          ++drawn;
        });
        if (drawn > 0) {
          g.fill();
          if (s >= 0.28) g.stroke();
        }
        // 3.1.9: Highlight tapped building footprint clearly so the user sees which house's address is shown.
        if (selectedBuilding && selectedBuilding->ring.size() >= 6) {
          g.globalAlpha(1.0);
          g.fillStyle("rgba(245, 158, 11, 0.34)");
          g.strokeStyle("#f59e0b");
          g.lineWidth(std::max(2.2 / s, 1.0));
          g.beginPath();
          g.polyline(selectedBuilding->ring.data(), selectedBuilding->ring.size() / 2, true);
          g.fill();
          g.stroke();
        }
        g.restore();
      }
    }
    return;
  }

  // Pass 2: 2.5D extruded perspective buildings in screen space (smoothly rises with navTilt in [0..1])
  if (navTilt <= 0.02 || s < 0.14 || !host.buildings) return;
  const Footprints* fp = host.buildings();
  if (!fp || fp->empty()) return;

  if (s < 0.26) {
    g.save();
    g.globalAlpha(aerial ? 0.26 : 0.86);
    g.fillStyle(st.buildingFill);
    g.beginPath();
    std::vector<double> poly;
    int drawn = 0;
    fp->forEachInBox(minX, minZ, maxX, maxZ, [&](const double* pts, size_t cnt, float) {
      if (drawn >= 600 || cnt < 3) return;
      poly.resize(cnt * 2);
      for (size_t i = 0; i < cnt; ++i) {
        const auto [sx0, sy0] = worldToScreen(pts[i * 2], pts[i * 2 + 1], W, H);
        poly[i * 2] = sx0;
        poly[i * 2 + 1] = sy0;
      }
      g.polyline(poly, true);
      ++drawn;
    });
    if (drawn > 0) g.fill();
    g.restore();
    return;
  }

  struct Bldg25D {
    std::vector<double> base;
    std::vector<double> roof;
    double sortY = 0.0;
    double area2 = 0.0;
  };
  const size_t maxBldgs = (s < 0.45) ? 180u : 280u;
  std::vector<Bldg25D> list;
  list.reserve(maxBldgs);

  fp->forEachInBox(minX, minZ, maxX, maxZ, [&](const double* pts, size_t cnt, float heightM) {
    if (list.size() >= maxBldgs || cnt < 3) return;
    Bldg25D b;
    b.base.resize(cnt * 2);
    b.roof.resize(cnt * 2);
    double bxMin = 1e30, bxMax = -1e30, byMin = 1e30, byMax = -1e30;
    double sumY = 0.0;
    for (size_t i = 0; i < cnt; ++i) {
      const auto [sx0, sy0] = worldToScreen(pts[i * 2], pts[i * 2 + 1], W, H);
      b.base[i * 2] = sx0;
      b.base[i * 2 + 1] = sy0;
      bxMin = std::min(bxMin, sx0);
      bxMax = std::max(bxMax, sx0);
      byMin = std::min(byMin, sy0);
      byMax = std::max(byMax, sy0);
      sumY += sy0;
    }
    if (bxMax < -48.0 || bxMin > W + 48.0 || byMax < -48.0 || byMin > H + 64.0) return;

    double a2 = 0.0;
    for (size_t i = 0; i < cnt; ++i) {
      const size_t j = (i + 1) % cnt;
      a2 += b.base[i * 2] * b.base[j * 2 + 1] - b.base[j * 2] * b.base[i * 2 + 1];
    }
    if (std::fabs(a2) < 26.0) return;

    const double lift = std::clamp(static_cast<double>(heightM) * s * 0.52, 3.5, 42.0) * navTilt;
    for (size_t i = 0; i < cnt; ++i) {
      const double bx = b.base[i * 2];
      const double by = b.base[i * 2 + 1];
      b.roof[i * 2] = bx + (bx - W * 0.5) * 0.002 * lift;
      b.roof[i * 2 + 1] = by - lift;
    }
    b.sortY = sumY / static_cast<double>(cnt);
    b.area2 = a2;
    list.push_back(std::move(b));
  });

  if (list.empty()) return;
  std::sort(list.begin(), list.end(), [](const Bldg25D& a, const Bldg25D& b) { return a.sortY < b.sortY; });

  const bool strokeRoofs = (s >= 0.45) && !navTiltAnimating();
  g.save();
  g.globalAlpha(aerial ? 0.36 : 0.90);
  g.lineWidth(0.85);
  g.lineJoin("round");
  for (const Bldg25D& b : list) {
    const size_t n = b.base.size() / 2;
    const double sign = (b.area2 >= 0.0) ? 1.0 : -1.0;
    // Batch all wallA faces into one fill and all wallB faces into one fill per building (2-3x fewer rasterizer calls)
    for (int side = 0; side < 2; ++side) {
      bool any = false;
      for (size_t i = 0; i < n; ++i) {
        const size_t j = (i + 1) % n;
        const double x0 = b.base[i * 2], y0 = b.base[i * 2 + 1];
        const double x1 = b.base[j * 2], y1 = b.base[j * 2 + 1];
        const double dx = x1 - x0;
        const double dy = y1 - y0;
        const double outNx = sign * dy;
        const double outNy = -sign * dx;
        const double mx = 0.5 * (x0 + x1);
        if (outNy + outNx * ((W * 0.5 - mx) * 0.002) <= 0.0) continue;
        if ((outNx >= 0.0 ? 0 : 1) != side) continue;
        if (!any) {
          g.beginPath();
          any = true;
        }
        g.moveTo(x0, y0);
        g.lineTo(x1, y1);
        g.lineTo(b.roof[j * 2], b.roof[j * 2 + 1]);
        g.lineTo(b.roof[i * 2], b.roof[i * 2 + 1]);
        g.closePath();
      }
      if (any) {
        g.fillStyle(side == 0 ? st.buildingWallA : st.buildingWallB);
        g.fill();
      }
    }
    g.fillStyle(st.buildingRoof);
    g.beginPath();
    g.polyline(b.roof, true);
    g.fill();
    if (strokeRoofs) {
      g.strokeStyle(st.buildingStroke);
      g.stroke();
    }
  }
  // 3.1.9: Highlight tapped building footprint & extruded roof in 2.5D navigator view too.
  if (selectedBuilding && selectedBuilding->ring.size() >= 6) {
    const size_t cnt = selectedBuilding->ring.size() / 2;
    std::vector<double> base(cnt * 2), roof(cnt * 2);
    const double lift = std::clamp(static_cast<double>(selectedBuilding->heightM) * s * 0.52, 3.5, 42.0) * navTilt;
    for (size_t i = 0; i < cnt; ++i) {
      const auto [sx0, sy0] = worldToScreen(selectedBuilding->ring[i * 2], selectedBuilding->ring[i * 2 + 1], W, H);
      base[i * 2] = sx0;
      base[i * 2 + 1] = sy0;
      roof[i * 2] = sx0 + (sx0 - W * 0.5) * 0.002 * lift;
      roof[i * 2 + 1] = sy0 - lift;
    }
    g.globalAlpha(1.0);
    g.fillStyle("rgba(245, 158, 11, 0.36)");
    g.strokeStyle("#f59e0b");
    g.lineWidth(2.2);
    g.beginPath();
    g.polyline(base, true);
    g.fill();
    g.stroke();
    g.beginPath();
    g.polyline(roof, true);
    g.fill();
    g.stroke();
  }
  g.restore();
}

bool BigMap::useGpuMap() const {
#ifdef __EMSCRIPTEN__
  return false;
#else
  return sdlGpuUnderlaySupported;
#endif
}

namespace {

bool parseHexColorCss(const char* hex, float& r, float& g, float& b) {
  if (!hex || hex[0] != '#') return false;
  auto nib = [](char ch) -> int {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
  };
  const size_t len = std::strlen(hex);
  if (len == 7) {
    const int r0 = nib(hex[1]), r1 = nib(hex[2]), g0 = nib(hex[3]), g1 = nib(hex[4]), b0 = nib(hex[5]), b1 = nib(hex[6]);
    if (r0 < 0 || r1 < 0 || g0 < 0 || g1 < 0 || b0 < 0 || b1 < 0) return false;
    r = static_cast<float>((r0 << 4) | r1) / 255.0f;
    g = static_cast<float>((g0 << 4) | g1) / 255.0f;
    b = static_cast<float>((b0 << 4) | b1) / 255.0f;
    return true;
  }
  return false;
}

/** Crisp hardware-vector stroke glyphs ('0'-'9', 'S') for GPU map badges (zero font rasterization, sharp at 120 FPS). */
void appendGpuBadgeText(std::vector<GpuMapPolyline>& out, float cx, float cy, const std::string& text,
                        float heightPx, float r, float g, float b, float a) {
  if (text.empty()) return;
  const float charW = heightPx * 0.58f;
  const float gap = heightPx * 0.22f;
  const float totalW = static_cast<float>(text.size()) * charW + static_cast<float>(text.size() - 1) * gap;
  float x0 = cx - totalW * 0.5f;
  const float y0 = cy - heightPx * 0.5f;
  const float strokeW = std::max(1.35f, heightPx * 0.17f);

  auto emitPoly = [&](const std::initializer_list<std::pair<float, float>>& pts) {
    GpuMapPolyline pl;
    pl.width = strokeW;
    pl.r = r;
    pl.g = g;
    pl.b = b;
    pl.a = a;
    pl.pts.reserve(pts.size() * 2);
    for (const auto& [ux, uy] : pts) {
      pl.pts.push_back(x0 + ux * charW);
      pl.pts.push_back(y0 + uy * heightPx);
    }
    out.push_back(std::move(pl));
  };

  for (char ch : text) {
    switch (ch) {
      case '0': emitPoly({{0.15f, 0.0f}, {0.85f, 0.0f}, {1.0f, 0.2f}, {1.0f, 0.8f}, {0.85f, 1.0f}, {0.15f, 1.0f}, {0.0f, 0.8f}, {0.0f, 0.2f}, {0.15f, 0.0f}}); break;
      case '1': emitPoly({{0.22f, 0.22f}, {0.55f, 0.0f}, {0.55f, 1.0f}}); emitPoly({{0.18f, 1.0f}, {0.88f, 1.0f}}); break;
      case '2': emitPoly({{0.05f, 0.22f}, {0.25f, 0.0f}, {0.80f, 0.0f}, {0.98f, 0.20f}, {0.95f, 0.42f}, {0.04f, 1.0f}, {1.0f, 1.0f}}); break;
      case '3': emitPoly({{0.08f, 0.12f}, {0.28f, 0.0f}, {0.82f, 0.0f}, {0.98f, 0.20f}, {0.82f, 0.48f}, {0.35f, 0.48f}}); emitPoly({{0.82f, 0.48f}, {1.0f, 0.72f}, {0.82f, 1.0f}, {0.25f, 1.0f}, {0.05f, 0.86f}}); break;
      case '4': emitPoly({{0.78f, 1.0f}, {0.78f, 0.0f}, {0.02f, 0.68f}, {1.0f, 0.68f}}); break;
      case '5': emitPoly({{0.94f, 0.0f}, {0.12f, 0.0f}, {0.08f, 0.44f}, {0.78f, 0.44f}, {0.98f, 0.64f}, {0.96f, 0.86f}, {0.76f, 1.0f}, {0.20f, 1.0f}, {0.04f, 0.86f}}); break;
      case '6': emitPoly({{0.88f, 0.08f}, {0.65f, 0.0f}, {0.22f, 0.05f}, {0.04f, 0.35f}, {0.04f, 0.82f}, {0.25f, 1.0f}, {0.80f, 1.0f}, {0.98f, 0.80f}, {0.96f, 0.56f}, {0.76f, 0.44f}, {0.22f, 0.44f}, {0.04f, 0.58f}}); break;
      case '7': emitPoly({{0.04f, 0.0f}, {1.0f, 0.0f}, {0.34f, 1.0f}}); break;
      case '8': emitPoly({{0.22f, 0.48f}, {0.06f, 0.26f}, {0.24f, 0.0f}, {0.76f, 0.0f}, {0.94f, 0.26f}, {0.78f, 0.48f}, {0.22f, 0.48f}, {0.04f, 0.74f}, {0.22f, 1.0f}, {0.78f, 1.0f}, {0.96f, 0.74f}, {0.78f, 0.48f}}); break;
      case '9': emitPoly({{0.96f, 0.42f}, {0.78f, 0.56f}, {0.24f, 0.56f}, {0.04f, 0.38f}, {0.06f, 0.16f}, {0.26f, 0.0f}, {0.78f, 0.0f}, {0.96f, 0.20f}, {0.96f, 0.70f}, {0.76f, 1.0f}, {0.28f, 1.0f}, {0.10f, 0.90f}}); break;
      case 'S': emitPoly({{0.94f, 0.16f}, {0.76f, 0.0f}, {0.24f, 0.0f}, {0.06f, 0.18f}, {0.08f, 0.38f}, {0.28f, 0.48f}, {0.74f, 0.54f}, {0.95f, 0.68f}, {0.94f, 0.86f}, {0.74f, 1.0f}, {0.24f, 1.0f}, {0.05f, 0.84f}}); break;
      case 'm': emitPoly({{0.0f, 1.0f}, {0.0f, 0.28f}, {0.22f, 0.28f}, {0.50f, 0.50f}, {0.50f, 1.0f}}); emitPoly({{0.50f, 0.50f}, {0.78f, 0.28f}, {1.0f, 0.28f}, {1.0f, 1.0f}}); break;
      case 'h': emitPoly({{0.08f, 0.0f}, {0.08f, 1.0f}}); emitPoly({{0.08f, 0.44f}, {0.36f, 0.28f}, {0.78f, 0.28f}, {0.94f, 0.46f}, {0.94f, 1.0f}}); break;
      case ':': emitPoly({{0.50f, 0.22f}, {0.50f, 0.38f}}); emitPoly({{0.50f, 0.66f}, {0.50f, 0.82f}}); break;
      default: break;
    }
    x0 += charW + gap;
  }
}

/** Draws a dark high-contrast timecode pill + crisp white vector label strictly inside `polylines` (exact painter's order!). */
void appendGpuTimecodePill(std::vector<GpuMapPolyline>& out, float cx, float cy, const std::string& label,
                           float br, float bg, float bb, bool isStart) {
  if (label.empty()) return;
  const float textH = 8.4f;
  const float charW = textH * 0.58f;
  const float gap = textH * 0.22f;
  const float textW = static_cast<float>(label.size()) * charW + static_cast<float>(label.size() - 1) * gap;
  const float halfSpan = std::max(8.5f, textW * 0.5f + 5.5f);
  GpuMapPolyline pill;
  pill.width = 14.2f;
  pill.casingWidth = 17.6f;
  pill.r = isStart ? 0.05f : 0.045f;
  pill.g = isStart ? 0.17f : 0.075f;
  pill.b = isStart ? 0.11f : 0.130f;
  pill.a = 0.94f;
  pill.cr = isStart ? 0.18f : br;
  pill.cg = isStart ? 0.90f : bg;
  pill.cb = isStart ? 0.42f : bb;
  pill.ca = 0.98f;
  pill.pts = {cx - halfSpan, cy, cx + halfSpan, cy};
  out.push_back(std::move(pill));
  appendGpuBadgeText(out, cx, cy, label, textH, isStart ? 0.55f : 0.98f, 1.0f, isStart ? 0.72f : 1.0f, 0.99f);
}

/** 3.1.8: Hardware-vector U-turn / cul-de-sac turnaround symbol (amber circular badge with 180-deg horseshoe arrow). */
void appendGpuUturnMarker(GpuMapFrame& frame, float cx, float cy, float dirSx, float dirSy, float radius = 10.0f) {
  GpuMapCircle bg;
  bg.x = cx;
  bg.y = cy;
  bg.radius = radius;
  bg.borderWidth = 2.4f;
  bg.r = 0.96f;
  bg.g = 0.62f;
  bg.b = 0.05f;
  bg.a = 0.98f;
  bg.br = 0.04f;
  bg.bg = 0.07f;
  bg.bb = 0.12f;
  bg.ba = 0.98f;
  frame.circles.push_back(bg);

  const float dl = std::hypot(dirSx, dirSy);
  const float fy = dl > 1e-3f ? (dirSy / dl) : -1.0f;
  const float fx = dl > 1e-3f ? (dirSx / dl) : 0.0f;
  const float rx = -fy;
  const float ry = fx;
  const float sc = radius * 0.115f;

  auto toPt = [&](float lx, float ly) -> std::pair<float, float> {
    return {cx + (lx * rx + ly * fx) * sc, cy + (lx * ry + ly * fy) * sc};
  };

  GpuMapPolyline arch;
  arch.width = std::max(1.8f, radius * 0.21f);
  arch.r = 0.04f;
  arch.g = 0.07f;
  arch.b = 0.12f;
  arch.a = 1.0f;
  auto pushLocal = [&](GpuMapPolyline& dst, float lx, float ly) {
    const auto [px, py] = toPt(lx, ly);
    dst.pts.push_back(px);
    dst.pts.push_back(py);
  };
  pushLocal(arch, -2.5f, -4.4f);
  pushLocal(arch, -2.5f, 1.0f);
  for (int i = 0; i <= 8; ++i) {
    const float a = static_cast<float>(M_PI) * (1.0f - static_cast<float>(i) / 8.0f);
    pushLocal(arch, std::cos(a) * 2.5f, 1.0f + std::sin(a) * 2.5f);
  }
  pushLocal(arch, 2.5f, -3.4f);
  frame.polylines.push_back(std::move(arch));

  GpuMapPolyline head;
  head.width = std::max(1.8f, radius * 0.21f);
  head.r = 0.04f;
  head.g = 0.07f;
  head.b = 0.12f;
  head.a = 1.0f;
  pushLocal(head, 0.3f, -1.6f);
  pushLocal(head, 2.5f, -4.3f);
  pushLocal(head, 4.7f, -1.6f);
  frame.polylines.push_back(std::move(head));
}

/** 3.1.8: Emit periodic white direction chevrons along a screen-space polyline on GPU. */
void appendGpuDirectionChevrons(std::vector<GpuMapPolyline>& out, const std::vector<float>& spts,
                                double W, double H, float spacingPx = 92.0f) {
  const size_t n = spts.size() / 2;
  if (n < 2) return;
  float accum = spacingPx * 0.45f;
  int emitted = 0;
  for (size_t i = 0; i + 1 < n && emitted < 32; ++i) {
    const float x0 = spts[i * 2], y0 = spts[i * 2 + 1];
    const float x1 = spts[(i + 1) * 2], y1 = spts[(i + 1) * 2 + 1];
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) continue;
    const float dx = x1 - x0, dy = y1 - y0;
    const float seg = std::hypot(dx, dy);
    if (seg < 2.0f) continue;
    accum += seg;
    if (accum < spacingPx) continue;
    accum = 0.0f;
    const float mx = 0.5f * (x0 + x1), my = 0.5f * (y0 + y1);
    if (mx < 16.0f || mx > static_cast<float>(W) - 16.0f || my < 16.0f || my > static_cast<float>(H) - 16.0f) continue;
    const float ux = dx / seg, uy = dy / seg;
    const float nx = -uy, ny = ux;
    GpuMapPolyline chev;
    chev.width = 2.0f;
    chev.r = 1.0f;
    chev.g = 1.0f;
    chev.b = 1.0f;
    chev.a = 0.94f;
    chev.pts = {mx - ux * 3.8f + nx * 3.8f, my - uy * 3.8f + ny * 3.8f,
                mx + ux * 3.2f, my + uy * 3.2f,
                mx - ux * 3.8f - nx * 3.8f, my - uy * 3.8f - ny * 3.8f};
    out.push_back(std::move(chev));
    emitted++;
  }
}

}  // namespace

void BigMap::buildGpuForegroundOverlays(double W, double H, double s, double rotRad, bool aerial, bool fastInteractive) {
  gpuFrame.polylines.clear();
  gpuFrame.circles.clear();
  const auto proj = [this, W, H](double x, double z) { return worldToScreen(x, z, W, H); };

  // 3.1.8: Render bikeable OSM footpaths / park & pedestrian paths in GPU mode (emerald tracks underneath routes)
  if (s >= 0.06 && host.osmBikePaths) {
    if (const OsmPathNetwork* bp = host.osmBikePaths()) {
      const double halfW = (W * 0.65) / std::max(1e-4, s);
      const double halfH = (H * 0.65) / std::max(1e-4, s);
      const float vMinX = static_cast<float>(cx - halfW);
      const float vMaxX = static_cast<float>(cx + halfW);
      const float vMinZ = static_cast<float>(cz - halfH);
      const float vMaxZ = static_cast<float>(cz + halfH);
      size_t drawnWays = 0;
      for (const OsmPathWay& pw : bp->ways) {
        if (pw.pts.size() < 4) continue;
        if (pw.maxX < vMinX || pw.minX > vMaxX || pw.maxZ < vMinZ || pw.minZ > vMaxZ) continue;
        if (++drawnWays > 900) break;
        GpuMapPolyline pl;
        pl.width = pw.bikeDesignated ? 2.4f : 1.9f;
        pl.r = aerial ? 0.24f : (prefs.style == "light" ? 0.05f : 0.17f);
        pl.g = aerial ? 0.94f : (prefs.style == "light" ? 0.58f : 0.84f);
        pl.b = aerial ? 0.70f : (prefs.style == "light" ? 0.38f : 0.60f);
        pl.a = aerial ? 0.84f : 0.74f;
        pl.pts.reserve(pw.pts.size());
        for (size_t i = 0; i + 1 < pw.pts.size(); i += 2) {
          const auto [px, py] = proj(static_cast<double>(pw.pts[i]), static_cast<double>(pw.pts[i + 1]));
          pl.pts.push_back(static_cast<float>(px));
          pl.pts.push_back(static_cast<float>(py));
        }
        gpuFrame.polylines.push_back(std::move(pl));
      }
    }
  }

  auto pushLine = [&](const auto& line, float width, float r, float g, float b, float a, float casingW = 0.0f,
                      float cr = 0.03f, float cg = 0.06f, float cb = 0.10f, float ca = 0.90f) {
    if (line.size() < 4) return;
    GpuMapPolyline pl;
    pl.width = width;
    pl.r = r;
    pl.g = g;
    pl.b = b;
    pl.a = a;
    pl.casingWidth = casingW;
    pl.cr = cr;
    pl.cg = cg;
    pl.cb = cb;
    pl.ca = ca;
    pl.pts.reserve(line.size());
    for (size_t i = 0; i + 1 < line.size(); i += 2) {
      const double wx = static_cast<double>(line[i]);
      const double wz = static_cast<double>(line[i + 1]);
      if (!std::isfinite(wx) || !std::isfinite(wz)) {
        pl.pts.push_back(std::numeric_limits<float>::quiet_NaN());
        pl.pts.push_back(std::numeric_limits<float>::quiet_NaN());
        continue;
      }
      const auto [px, py] = proj(wx, wz);
      pl.pts.push_back(static_cast<float>(px));
      pl.pts.push_back(static_cast<float>(py));
    }
    gpuFrame.polylines.push_back(std::move(pl));
  };

  // Zone boundary outline (dashed/crisp emerald border visible around City 50 km batches & zone selector)
  if (zoneSpec.valid() && (zoneSelectMode || batchRoutesBarOpen || (planBox && !planBox.hidden() && planTab == "zone"))) {
    if (zoneSpec.kind == "polygon" && !zoneSpec.polygons.empty()) {
      for (const ZonePolygon& poly : zoneSpec.polygons) {
        if (poly.outer.size() < 6) continue;
        std::vector<double> closed = poly.outer;
        closed.push_back(poly.outer[0]);
        closed.push_back(poly.outer[1]);
        pushLine(closed, 2.4f, 0.18f, 0.90f, 0.42f, 0.78f, 4.4f, 0.03f, 0.08f, 0.06f, 0.65f);
      }
    } else if (zoneSpec.kind == "box" || zoneSpec.kind == "circle") {
      std::vector<double> ring;
      if (zoneSpec.kind == "circle") {
        constexpr int SEGS = 48;
        for (int i = 0; i <= SEGS; ++i) {
          const double ang = (2.0 * M_PI * i) / SEGS;
          ring.push_back(zoneSpec.cx + std::cos(ang) * zoneSpec.radiusM);
          ring.push_back(zoneSpec.cz + std::sin(ang) * zoneSpec.radiusM);
        }
      } else {
        ring = {zoneSpec.minX, zoneSpec.minZ, zoneSpec.maxX, zoneSpec.minZ, zoneSpec.maxX, zoneSpec.maxZ, zoneSpec.minX, zoneSpec.maxZ, zoneSpec.minX, zoneSpec.minZ};
      }
      pushLine(ring, 2.4f, 0.18f, 0.90f, 0.42f, 0.78f, 4.4f, 0.03f, 0.08f, 0.06f, 0.65f);
    }
  }

  // Driven path, pastTour, single planned tour
  if (showPath && host.path && host.path->points.size() >= 4) {
    pushLine(host.path->points, static_cast<float>(std::clamp(2.5 * s, 3.0, 6.0)), 0.22f, 0.71f, 1.0f, 0.92f, 0.0f);
  }
  if (pastTour && pastTour->size() >= 4) {
    pushLine(*pastTour, static_cast<float>(std::clamp(3.5 * s, 4.0, 7.0)), 0.50f, 0.83f, 1.0f, 0.85f, 0.0f);
  }
  if (tour && tour->line.size() >= 4) {
    pushLine(tour->line, static_cast<float>(std::clamp(3.5 * s, 4.5, 7.5)), 1.0f, 0.54f, 0.24f, 0.94f, static_cast<float>(std::clamp(3.5 * s, 4.5, 7.5) + 3.0));
    std::vector<TurnaroundPoint> uturns = tour->plan.turnarounds;
    if (uturns.empty()) {
      std::vector<double> dline(tour->line.begin(), tour->line.end());
      uturns = extractRouteTurnarounds(dline);
    }
    for (const TurnaroundPoint& tp : uturns) {
      const auto [ux, uy] = proj(tp.x, tp.z);
      if (ux < -20.0 || ux > W + 20.0 || uy < -20.0 || uy > H + 20.0) continue;
      const auto [ax, ay] = proj(tp.x + tp.dirX * 10.0, tp.z + tp.dirZ * 10.0);
      appendGpuUturnMarker(gpuFrame, static_cast<float>(ux), static_cast<float>(uy), static_cast<float>(ax - ux), static_cast<float>(ay - uy), 9.5f);
    }
  }

  // 3.3.1: Render user-blacklisted impassable roads & avoid areas directly on the GPU map too!
  if (!plannerCfg.avoidAreas.empty() || !plannerCfg.avoidRoads.empty()) {
    for (const AvoidRoad& ar : plannerCfg.avoidRoads) {
      if (std::hypot(ar.x1 - ar.x0, ar.z1 - ar.z0) > 1.0) {
        const std::array<double, 4> seg = {ar.x0, ar.z0, ar.x1, ar.z1};
        pushLine(seg, 5.2f, 1.0f, 0.23f, 0.19f, 0.96f, 8.2f, 0.08f, 0.02f, 0.02f, 0.88f);
      }
      const auto [ax, ay] = proj(ar.x, ar.z);
      GpuMapCircle bc;
      bc.x = static_cast<float>(ax);
      bc.y = static_cast<float>(ay);
      bc.radius = 8.5f;
      bc.borderWidth = 2.0f;
      bc.r = 1.0f;
      bc.g = 0.23f;
      bc.b = 0.19f;
      bc.a = 0.94f;
      bc.br = 1.0f;
      bc.bg = 1.0f;
      bc.bb = 1.0f;
      bc.ba = 1.0f;
      gpuFrame.circles.push_back(bc);
      GpuMapPolyline slash;
      slash.width = 2.2f;
      slash.r = 1.0f;
      slash.g = 1.0f;
      slash.b = 1.0f;
      slash.a = 1.0f;
      slash.pts = {bc.x - 4.4f, bc.y - 4.4f, bc.x + 4.4f, bc.y + 4.4f};
      gpuFrame.polylines.push_back(std::move(slash));
    }
    for (const AvoidSpot& sp : plannerCfg.avoidAreas) {
      const auto [ax, ay] = proj(sp.x, sp.z);
      GpuMapCircle ac;
      ac.x = static_cast<float>(ax);
      ac.y = static_cast<float>(ay);
      ac.radius = static_cast<float>(std::max(10.0, sp.radiusM * s));
      ac.borderWidth = 2.2f;
      ac.r = 1.0f;
      ac.g = 0.36f;
      ac.b = 0.36f;
      ac.a = 0.20f;
      ac.br = 1.0f;
      ac.bg = 0.36f;
      ac.bb = 0.36f;
      ac.ba = 0.92f;
      gpuFrame.circles.push_back(ac);
    }
  }

  // Multi-route / City 50 km vivid uniquely colored polylines + metro-map parallel separation + U-turn badges + S depot
  if (batchLinesHidden) {
    lastRouteBadges.clear();
  } else {
    computeRouteBadgeAnchors(W, H);
  }
  if (previewPlan && !previewPlan->days.empty() && !batchLinesHidden) {
    ensureBatchCache();
    const std::vector<std::vector<float>>& screenLines = getBatchScreenLines(W, H, fastInteractive);
    const size_t nBatchDays = previewPlan->days.size();
    const bool lightGestureCasing = fastInteractive && previewDayIndex < 0 && nBatchDays >= 6;
    auto pushScreenLine = [&](const std::vector<float>& spts, float width, float r, float g, float b, float a, float casingW = 0.0f,
                              float cr = 0.03f, float cg = 0.06f, float cb = 0.10f, float ca = 0.90f) {
      if (spts.size() < 4) return;
      GpuMapPolyline pl;
      pl.width = width;
      pl.r = r;
      pl.g = g;
      pl.b = b;
      pl.a = a;
      pl.casingWidth = casingW;
      pl.cr = cr;
      pl.cg = cg;
      pl.cb = cb;
      pl.ca = ca;
      pl.pts = spts;
      gpuFrame.polylines.push_back(std::move(pl));
    };

    // Draw dimmed non-selected routes first (skipped when batchSoloMode is active!), then vivid selected/all routes ON TOP!
    for (int pass = 0; pass < 2; ++pass) {
      for (size_t di = 0; di < nBatchDays; ++di) {
        if (di >= screenLines.size() || screenLines[di].size() < 4) continue;
        const bool sel = (previewDayIndex < 0 || previewDayIndex == static_cast<int>(di));
        if (!sel && batchSoloMode) continue;
        if ((pass == 0) == sel) continue;
        float r = 0, g = 0, b = 0;
        routeBatchColorRgb(di, r, g, b);
        const bool singleSel = (previewDayIndex == static_cast<int>(di));
        const float coreW = singleSel ? 6.4f : (sel ? (nBatchDays >= 10 ? 4.2f : 4.8f) : 2.2f);
        const float caseW = singleSel ? 10.4f : ((sel && !lightGestureCasing) ? (nBatchDays >= 10 ? 6.8f : 7.8f) : 0.0f);
        const float alpha = sel ? 0.98f : 0.22f;
        pushScreenLine(screenLines[di], coreW, r, g, b, alpha, caseW, 0.03f, 0.055f, 0.095f, caseW > 0.0f ? 0.92f : 0.0f);
        if (singleSel) {
          pushScreenLine(screenLines[di], 1.7f, 1.0f, 1.0f, 1.0f, 0.62f, 0.0f);
          appendGpuDirectionChevrons(gpuFrame.polylines, screenLines[di], W, H, 92.0f);
          const DayPlan& dp = previewPlan->days[di];
          const double fbKmh = previewPlan->transport == "ebike" ? std::clamp(plannerCfg.ebikeSpeedKmh, 15.0, 45.0)
                             : previewPlan->transport == "bicycle" ? 18.0
                             : previewPlan->transport == "foot" ? 5.0
                             : previewPlan->transport == "bus" ? 30.0
                             : previewPlan->transport == "tram" ? 24.0 : 45.0;
          const std::vector<RouteTimecode> tcs =
              extractCachedRouteTimecodes(di, dp.estSeconds, fbKmh, W, H, previewPlan->roundTrip);
          for (const RouteTimecode& tc : tcs) {
            appendGpuTimecodePill(gpuFrame.polylines, static_cast<float>(tc.sx), static_cast<float>(tc.sy),
                                  formatRouteTimecode(tc.minute), r, g, b, tc.isStart);
          }
        }
      }
    }
    // 3.1.8 / 3.3.3: Draw cached U-turn turnaround symbols (0 ms extraction + viewport AABB culling!)
    for (size_t di = 0; di < nBatchDays && di < batchDayCache.size(); ++di) {
      const bool singleSel = (previewDayIndex == static_cast<int>(di));
      const bool showAllUturns = (previewDayIndex < 0 && !fastInteractive && (nBatchDays <= 3 || s >= 0.14));
      if (!singleSel && !showAllUturns) continue;
      if (di < screenLines.size() && screenLines[di].empty()) continue;
      const std::vector<TurnaroundPoint>& uturns = batchDayCache[di].turnarounds;
      for (const TurnaroundPoint& tp : uturns) {
        const auto [ux, uy] = proj(tp.x, tp.z);
        if (ux < -20.0 || ux > W + 20.0 || uy < -20.0 || uy > H + 20.0) continue;
        const auto [ax, ay] = proj(tp.x + tp.dirX * 10.0, tp.z + tp.dirZ * 10.0);
        appendGpuUturnMarker(gpuFrame, static_cast<float>(ux), static_cast<float>(uy),
                             static_cast<float>(ax - ux), static_cast<float>(ay - uy), singleSel ? 10.5f : 8.5f);
      }
    }
    // Vivid numbered circular badges on each loop
    for (const RouteBadgeAnchor& ba : lastRouteBadges) {
      const size_t di = static_cast<size_t>(ba.dayIndex);
      const bool sel = (previewDayIndex < 0 || previewDayIndex == ba.dayIndex);
      if (!sel && batchSoloMode) continue;
      float r = 0, g = 0, b = 0;
      routeBatchColorRgb(di, r, g, b);
      const float lum = 0.299f * r + 0.587f * g + 0.114f * b;
      const float ink = lum > 0.58f ? 0.04f : 1.0f;
      GpuMapCircle c;
      c.x = static_cast<float>(ba.x);
      c.y = static_cast<float>(ba.y);
      c.radius = sel ? 11.5f : 8.0f;
      c.borderWidth = sel ? 2.8f : 1.6f;
      c.r = r;
      c.g = g;
      c.b = b;
      c.a = sel ? 1.0f : 0.36f;
      c.br = 0.03f;
      c.bg = 0.06f;
      c.bb = 0.11f;
      c.ba = sel ? 0.96f : 0.36f;
      gpuFrame.circles.push_back(c);
      if (sel) {
        appendGpuBadgeText(gpuFrame.polylines, c.x, c.y, std::to_string(ba.dayIndex + 1),
                           (ba.dayIndex + 1 >= 10) ? 9.0f : 10.5f, ink, ink, ink, 0.98f);
      }
    }
    // Shared start/finish depot S marker
    if (previewPlan->roundTrip) {
      const auto [sx, sy] = proj(previewPlan->start.x, previewPlan->start.z);
      GpuMapCircle sc;
      sc.x = static_cast<float>(sx);
      sc.y = static_cast<float>(sy);
      sc.radius = 11.0f;
      sc.borderWidth = 3.0f;
      sc.r = 0.18f;
      sc.g = 0.90f;
      sc.b = 0.42f;
      sc.a = 1.0f;
      sc.br = 0.04f;
      sc.bg = 0.10f;
      sc.bb = 0.16f;
      sc.ba = 1.0f;
      gpuFrame.circles.push_back(sc);
      appendGpuBadgeText(gpuFrame.polylines, sc.x, sc.y, "S", 10.5f, 0.04f, 0.10f, 0.16f, 1.0f);
    }
  }

  // Active live GPS navigation route + destination pin
  if (host.gpsActiveRouteLine) {
    const std::vector<double> navLine = host.gpsActiveRouteLine();
    if (navLine.size() >= 4) {
      const float coreW = navMapView ? 6.5f : 5.2f;
      pushLine(navLine, coreW, 0.10f, 0.64f, 1.0f, 0.98f, coreW + 4.4f, 0.03f, 0.17f, 0.36f, 0.92f);
      // 3.1.8: U-turn turnaround markers along active GPS navigation route
      for (const TurnaroundPoint& tp : extractRouteTurnarounds(navLine)) {
        const auto [ux, uy] = proj(tp.x, tp.z);
        if (ux < -20.0 || ux > W + 20.0 || uy < -20.0 || uy > H + 20.0) continue;
        const auto [ax, ay] = proj(tp.x + tp.dirX * 10.0, tp.z + tp.dirZ * 10.0);
        appendGpuUturnMarker(gpuFrame, static_cast<float>(ux), static_cast<float>(uy),
                             static_cast<float>(ax - ux), static_cast<float>(ay - uy), 10.5f);
      }
      const auto [dx, dy] = proj(navLine[navLine.size() - 2], navLine.back());
      GpuMapCircle pin;
      pin.x = static_cast<float>(dx);
      pin.y = static_cast<float>(dy);
      pin.radius = 8.5f;
      pin.borderWidth = 2.6f;
      pin.r = 1.0f;
      pin.g = 0.27f;
      pin.b = 0.23f;
      pin.a = 1.0f;
      pin.br = 1.0f;
      pin.bg = 1.0f;
      pin.bb = 1.0f;
      pin.ba = 1.0f;
      gpuFrame.circles.push_back(pin);
    }
  }

  // Previewed & live recorded GPS trails (counted = emerald/teal, excluded = vivid orange-red)
  if (previewGpsUncountedLine && previewGpsUncountedLine->size() >= 4) {
    pushLine(*previewGpsUncountedLine, 4.5f, 1.0f, 0.42f, 0.21f, 0.95f, 7.6f, 0.06f, 0.09f, 0.16f, 0.90f);
  }
  if (previewGpsLine && previewGpsLine->size() >= 4) {
    pushLine(*previewGpsLine, 4.5f, 0.18f, 0.90f, 0.42f, 0.95f, 7.4f, 0.02f, 0.09f, 0.07f, 0.85f);
  }
  if (host.gpsCountedLine || host.gpsUncountedLine) {
    if (host.gpsUncountedLine) pushLine(host.gpsUncountedLine(), 4.5f, 1.0f, 0.42f, 0.21f, 0.95f, 7.6f, 0.06f, 0.09f, 0.16f, 0.90f);
    if (host.gpsCountedLine) pushLine(host.gpsCountedLine(), 4.2f, 0.0f, 0.94f, 0.66f, 0.95f, 7.0f, 0.02f, 0.09f, 0.07f, 0.85f);
  } else if (host.gpsRecordedLine) {
    pushLine(host.gpsRecordedLine(), 4.2f, 0.0f, 0.94f, 0.66f, 0.95f, 7.0f, 0.02f, 0.09f, 0.07f, 0.85f);
  }

  // Planned demonstration stops (numbered circles)
  for (size_t i = 0; i < stops.size(); ++i) {
    const auto [x, y] = proj(stops[i].x, stops[i].z);
    GpuMapCircle sc;
    sc.x = static_cast<float>(x);
    sc.y = static_cast<float>(y);
    sc.radius = 11.0f;
    sc.borderWidth = 2.4f;
    sc.r = 0.22f;
    sc.g = 0.71f;
    sc.b = 1.0f;
    sc.a = 1.0f;
    sc.br = 0.02f;
    sc.bg = 0.07f;
    sc.bb = 0.11f;
    sc.ba = 1.0f;
    gpuFrame.circles.push_back(sc);
    appendGpuBadgeText(gpuFrame.polylines, sc.x, sc.y, std::to_string(i + 1), 10.0f, 0.02f, 0.07f, 0.11f, 1.0f);
  }

  // 3.3.1: Secondary markers for other nearby posts carrying the same sign code
  for (const std::array<double, 2>& om : otherSignMarks) {
    const auto [ox, oy] = proj(om[0], om[1]);
    if (ox < -24.0 || ox > W + 24.0 || oy < -24.0 || oy > H + 24.0) continue;
    GpuMapCircle oc;
    oc.x = static_cast<float>(ox);
    oc.y = static_cast<float>(oy);
    oc.radius = 7.5f;
    oc.borderWidth = 2.2f;
    oc.r = 1.0f;
    oc.g = 0.85f;
    oc.b = 0.20f;
    oc.a = 0.94f;
    oc.br = 0.85f;
    oc.bg = 0.14f;
    oc.bb = 0.14f;
    oc.ba = 1.0f;
    gpuFrame.circles.push_back(oc);
  }

  // 3.3.1: Road sign marker on the GPU map — glowing red target halo + post + white/red warning triangle!
  if (signMark) {
    const auto [sx, sy] = proj((*signMark)[0], (*signMark)[1]);
    const float x = static_cast<float>(sx);
    const float y = static_cast<float>(sy);
    GpuMapCircle outerHalo;
    outerHalo.x = x;
    outerHalo.y = y;
    outerHalo.radius = 25.0f;
    outerHalo.borderWidth = 2.6f;
    outerHalo.r = 1.0f;
    outerHalo.g = 0.22f;
    outerHalo.b = 0.18f;
    outerHalo.a = 0.22f;
    outerHalo.br = 1.0f;
    outerHalo.bg = 0.24f;
    outerHalo.bb = 0.18f;
    outerHalo.ba = 0.92f;
    gpuFrame.circles.push_back(outerHalo);

    GpuMapCircle groundDot;
    groundDot.x = x;
    groundDot.y = y;
    groundDot.radius = 4.6f;
    groundDot.borderWidth = 1.8f;
    groundDot.r = 0.08f;
    groundDot.g = 0.10f;
    groundDot.b = 0.14f;
    groundDot.a = 1.0f;
    groundDot.br = 1.0f;
    groundDot.bg = 1.0f;
    groundDot.bb = 1.0f;
    groundDot.ba = 1.0f;
    gpuFrame.circles.push_back(groundDot);

    GpuMapPolyline post;
    post.width = 3.2f;
    post.casingWidth = 5.4f;
    post.r = 0.12f;
    post.g = 0.14f;
    post.b = 0.18f;
    post.a = 1.0f;
    post.cr = 1.0f;
    post.cg = 1.0f;
    post.cb = 1.0f;
    post.ca = 0.92f;
    post.pts = {x, y, x, y - 18.0f};
    gpuFrame.polylines.push_back(std::move(post));

    // White plate backing + crisp red warning triangle above post
    GpuMapCircle plateBg;
    plateBg.x = x;
    plateBg.y = y - 26.5f;
    plateBg.radius = 11.5f;
    plateBg.borderWidth = 0.0f;
    plateBg.r = 1.0f;
    plateBg.g = 1.0f;
    plateBg.b = 1.0f;
    plateBg.a = 0.98f;
    gpuFrame.circles.push_back(plateBg);

    GpuMapPolyline tri;
    tri.width = 3.6f;
    tri.casingWidth = 5.6f;
    tri.r = 0.86f;
    tri.g = 0.12f;
    tri.b = 0.12f;
    tri.a = 1.0f;
    tri.cr = 1.0f;
    tri.cg = 1.0f;
    tri.cb = 1.0f;
    tri.ca = 0.95f;
    tri.pts = {x, y - 41.0f, x + 13.5f, y - 18.0f, x - 13.5f, y - 18.0f, x, y - 41.0f};
    gpuFrame.polylines.push_back(std::move(tri));
  }

  // Selected spot pin
  if (spot && !signMark) {
    const auto [x, y] = proj(spot->x, spot->z);
    GpuMapCircle sp;
    sp.x = static_cast<float>(x);
    sp.y = static_cast<float>(y);
    sp.radius = 8.5f;
    sp.borderWidth = 2.4f;
    sp.r = 1.0f;
    sp.g = 0.32f;
    sp.b = 0.32f;
    sp.a = 1.0f;
    sp.br = 1.0f;
    sp.bg = 1.0f;
    sp.bb = 1.0f;
    sp.ba = 1.0f;
    gpuFrame.circles.push_back(sp);
  }

  // Saved Home marker
  if (plannerCfg.home.hasHome) {
    const auto [hx, hy] = proj(plannerCfg.home.spot.x, plannerCfg.home.spot.z);
    GpuMapCircle hc;
    hc.x = static_cast<float>(hx);
    hc.y = static_cast<float>(hy);
    hc.radius = 9.5f;
    hc.borderWidth = 2.6f;
    hc.r = 0.18f;
    hc.g = 0.90f;
    hc.b = 0.42f;
    hc.a = 1.0f;
    hc.br = 1.0f;
    hc.bg = 1.0f;
    hc.bb = 1.0f;
    hc.ba = 1.0f;
    gpuFrame.circles.push_back(hc);
  }

  // Live GPS puck OR player vehicle marker
  bool drewLiveGps = false;
  if (host.gpsNavState) {
    const LiveNavState st = host.gpsNavState();
    if (st.active && st.hasFix) {
      drewLiveGps = true;
      const auto [gx, gy] = proj(st.x, st.z);
      if (st.accuracyM > 1.0) {
        GpuMapCircle acc;
        acc.x = static_cast<float>(gx);
        acc.y = static_cast<float>(gy);
        acc.radius = static_cast<float>(std::clamp(st.accuracyM * s, 10.0, 140.0));
        acc.borderWidth = 1.5f;
        acc.r = 0.11f;
        acc.g = 0.61f;
        acc.b = 0.94f;
        acc.a = 0.18f;
        acc.br = 0.22f;
        acc.bg = 0.71f;
        acc.bb = 1.0f;
        acc.ba = 0.55f;
        gpuFrame.circles.push_back(acc);
      }
      GpuMapCircle puck;
      puck.x = static_cast<float>(gx);
      puck.y = static_cast<float>(gy);
      puck.radius = 13.5f;
      puck.borderWidth = 2.6f;
      puck.r = 0.10f;
      puck.g = 0.45f;
      puck.b = 0.91f;
      puck.a = 1.0f;
      puck.br = 1.0f;
      puck.bg = 1.0f;
      puck.bb = 1.0f;
      puck.ba = 1.0f;
      gpuFrame.circles.push_back(puck);
      const double ang = st.hasHeading ? (st.headingDeg * (M_PI / 180.0) - rotRad) : 0.0;
      const float ca = static_cast<float>(std::cos(ang));
      const float sa = static_cast<float>(std::sin(ang));
      GpuMapPolyline chev;
      chev.width = 2.8f;
      chev.r = 1.0f;
      chev.g = 1.0f;
      chev.b = 1.0f;
      chev.a = 1.0f;
      auto rotPt = [&](float lx, float ly) {
        chev.pts.push_back(static_cast<float>(gx) + lx * ca - ly * sa);
        chev.pts.push_back(static_cast<float>(gy) + lx * sa + ly * ca);
      };
      rotPt(-5.2f, 4.2f);
      rotPt(0.0f, -6.5f);
      rotPt(5.2f, 4.2f);
      gpuFrame.polylines.push_back(std::move(chev));
    }
  }
  if (!drewLiveGps) {
    const BigMapHost::Car car = host.car();
    const auto [carX, carY] = proj(car.x, car.z);
    GpuMapCircle cc;
    cc.x = static_cast<float>(carX);
    cc.y = static_cast<float>(carY);
    cc.radius = 10.5f;
    cc.borderWidth = 2.6f;
    cc.r = 1.0f;
    cc.g = 0.80f;
    cc.b = 0.0f;
    cc.a = 1.0f;
    cc.br = 0.06f;
    cc.bg = 0.10f;
    cc.bb = 0.15f;
    cc.ba = 1.0f;
    gpuFrame.circles.push_back(cc);
    const double ang = -car.yaw - rotRad;
    const float ca = static_cast<float>(std::cos(ang));
    const float sa = static_cast<float>(std::sin(ang));
    GpuMapPolyline chev;
    chev.width = 2.5f;
    chev.r = 0.06f;
    chev.g = 0.10f;
    chev.b = 0.15f;
    chev.a = 1.0f;
    auto rotPt = [&](float lx, float ly) {
      chev.pts.push_back(static_cast<float>(carX) + lx * ca - ly * sa);
      chev.pts.push_back(static_cast<float>(carY) + lx * sa + ly * ca);
    };
    rotPt(-4.2f, 3.2f);
    rotPt(0.0f, -5.5f);
    rotPt(4.2f, 3.2f);
    gpuFrame.polylines.push_back(std::move(chev));
  }
}

void BigMap::draw() {
  const bool logPerf = perfLog().enabled();
  const double tDraw0 = logPerf ? plat::nowMs() : 0.0;
  const El c = canvas.el();
  const Ctx2D g = canvas.getContext2D();
  if (!g || !node) return;
  // 3.0.6 perf: skip full 2D map rasterization while an opaque full-screen Plan-a-Drive panel covers the canvas
  if (planExpanded && planBox && !planBox.hidden() && !plannerCfg.panelTransparent && !zoneSelectMode && !zoneDrawMode && !navMapView && !routePreviewOpen) {
    gpuFrame.active = false;
    return;
  }
  const bool gpuMode = useGpuMap();
#ifdef __EMSCRIPTEN__
  const double dprCap = 2.0;
#else
  // 3.1.6: On high-DPI phones, cap CPU vector-base DPR to 1.25 while GPU satellite tiles, GPU routes & UI remain full sharpness.
  const double dprCap = (gpuMode && plat::devicePixelRatio() >= 2.0) ? 1.25 : 1.5;
#endif
  const double dpr = std::min(dprCap, plat::devicePixelRatio() > 0 ? plat::devicePixelRatio() : 1.0);
  const double W = c.clientWidth();
  const double H = c.clientHeight();
  // 3.0.8: Wait for initial CSS layout to assign non-zero dimensions so the map never stays blank until interaction
  if (W < 2.0 || H < 2.0) {
    if (drawLayoutRetries < 30) {
      drawLayoutRetries++;
      redraw();
    }
    return;
  }
  drawLayoutRetries = 0;
  if (canvas.width() != jsRound(W * dpr) || canvas.height() != jsRound(H * dpr)) {
    canvas.width(static_cast<int>(jsRound(W * dpr)));
    canvas.height(static_cast<int>(jsRound(H * dpr)));
    gpuBaseValid = false;
    mapSnapValid = false;
  }
  const World& world = *host.world;
  const WorldMetaJson& m = world.json.meta;
  // do not lose the map: its middle stays within reach
  // (2.0: reach() – the loaded map, and with the world everything it shows)
  const std::array<double, 4> lim = reach();
  cx = std::min(lim[2], std::max(lim[0], cx));
  cz = std::min(lim[3], std::max(lim[1], cz));
  const double s = activeEffScale();
  const double rotRad = activeMapRotationRad();
  const double anchorYRatio = activeAnchorYRatio();
  const double pyScale = activePitchScaleY();
  const double ay = H * anchorYRatio;
  const bool tilted = (std::abs(rotRad) > 1e-4) || (std::abs(anchorYRatio - 0.5) > 1e-4) || (pyScale < 0.9999);
  const double nowMs = plat::nowMs();
  const bool tiltAnim = navTiltAnimating();
  const bool gesturing = (!zoneDrawMode && !lassoDrawing && zoneDrag == 0 && exportDrag == 0 && !exportMode) &&
                         (!pointers.empty() || tiltAnim || (photos && host.aerial() && nowMs < mapGestureUntilMs) || (gpuMode && nowMs < mapGestureUntilMs));
  const bool navFollowFast = (!gesturing && navMapView && !zoneDrawMode && !lassoDrawing && zoneDrag == 0 &&
                              exportDrag == 0 && !exportMode && (nowMs - snapTimeMs) < 650.0);

  // 3.1.6 perf: Avoid per-frame DOM mutations while actively gesturing so pageview hits its 0 ms cache!
  if (!gesturing) {
    if (node) {
      node.toggleClass("bm-nav-25d", nav25dActive());
      node.toggleClass("bm-nav-mode", navMapView);
    }
    if (navHorizonEl) {
      const bool showH = navTilt > 0.01;
      if (showH != lastNavHorizonShown) {
        lastNavHorizonShown = showH;
        navHorizonEl.hidden(!showH);
      }
      if (showH) {
        const std::string op = toFixed(std::clamp(navTilt, 0.0, 1.0), 2);
        if (op != lastNavHorizonOpacity) {
          lastNavHorizonOpacity = op;
          navHorizonEl.style("opacity", op);
        }
      }
    }
  }

  // (2.0: the colours of the style chosen – ui/mapstyle.h; the dark one is 1.7.7's)
  const MapStyle& st = style();
  const bool aerial = photos && host.aerial();

  // 3.1.6: Hardware OpenGL ES 3.0 GPU Map Fast Composite Path (<0.4 ms per frame, ZERO CPU canvas redraw, ZERO DOM repaint!)
  if (gpuMode && gpuBaseValid && (gesturing || navFollowFast || gpuAerialRefreshOnly) &&
      std::abs(gpuBaseW - W) < 0.5 && std::abs(gpuBaseH - H) < 0.5 &&
      gpuBaseAerial == aerial && gpuBaseStyle == prefs.style) {
    const double zr = s / std::max(1e-9, gpuBaseScale);
    const double cosR = std::cos(-rotRad);
    const double sinR = std::sin(-rotRad);
    const double shiftX = ((gpuBaseCx - cx) * cosR - (gpuBaseCz - cz) * sinR) * s;
    const double shiftY = ((gpuBaseCx - cx) * sinR + (gpuBaseCz - cz) * cosR) * s * pyScale;
    const double dRot = std::fmod(rotRad - gpuBaseRot + M_PI * 3.0, M_PI * 2.0) - M_PI;
    const bool aerialOnly = gpuAerialRefreshOnly && !gesturing && !navFollowFast;
    const double minZr = gesturing ? 0.34 : 0.78;
    const double maxZr = gesturing ? 2.95 : 1.32;
    const double maxShiftRatio = gesturing ? 0.62 : 0.25;
    const double maxDRot = gesturing ? 1.35 : 0.25;
    if (aerialOnly || (zr >= minZr && zr <= maxZr && std::abs(shiftX) < W * maxShiftRatio && std::abs(shiftY) < H * maxShiftRatio && std::abs(dRot) <= maxDRot)) {
      gpuAerialRefreshOnly = false;
      gpuFrame.active = true;
      gpuFrame.cssWidth = static_cast<float>(W);
      gpuFrame.cssHeight = static_cast<float>(H);
      parseHexColorCss(st.background, gpuFrame.bgR, gpuFrame.bgG, gpuFrame.bgB);
      gpuFrame.bgA = 1.0f;
      gpuFrame.quads.clear();
      const double tAer0 = logPerf ? plat::nowMs() : 0.0;
      if (aerial) collectAerialLayerGpuQuads(W, H, dpr, gesturing, gpuFrame.quads);
      const double aerMs = logPerf ? (plat::nowMs() - tAer0) : 0.0;
      // Map the 4 corners of the cached vector canvas through inverse(gpuBaseCamera) -> liveCamera on GPU!
      const double c0 = std::cos(gpuBaseRot), s0 = std::sin(gpuBaseRot);
      const double invBaseScale = 1.0 / std::max(1e-9, gpuBaseScale);
      const double invBasePitch = 1.0 / std::max(0.2, gpuBasePitchY);
      const double baseAy = H * gpuBaseAnchorY;
      const double srcCorners[4][2] = {{0.0, 0.0}, {W, 0.0}, {W, H}, {0.0, H}};
      GpuMapQuad baseQ;
      baseQ.handle = c.handle();
      baseQ.fromCanvas = true;
      baseQ.version = gpuBaseVersion;
      baseQ.alpha = 1.0f;
      baseQ.linear = true;
      for (int i = 0; i < 4; ++i) {
        const double rx0 = srcCorners[i][0] - W * 0.5;
        const double ry0 = (srcCorners[i][1] - baseAy) * invBasePitch;
        const double wx = gpuBaseCx + (rx0 * c0 - ry0 * s0) * invBaseScale;
        const double wz = gpuBaseCz + (rx0 * s0 + ry0 * c0) * invBaseScale;
        const auto [dx, dy] = worldToScreen(wx, wz, W, H);
        baseQ.dst[i * 2 + 0] = static_cast<float>(dx);
        baseQ.dst[i * 2 + 1] = static_cast<float>(dy);
      }
      gpuFrame.quads.push_back(baseQ);
      const double tFg0 = logPerf ? plat::nowMs() : 0.0;
      buildGpuForegroundOverlays(W, H, s, rotRad, aerial, gesturing);
      if (logPerf) {
        const double tEnd = plat::nowMs();
        MapDrawPerfSample smp;
        smp.mode = MapDrawMode::GpuFast;
        smp.totalMs = tEnd - tDraw0;
        smp.aerialMs = aerMs;
        smp.overlayFgMs = tEnd - tFg0;
        smp.quads = static_cast<uint32_t>(gpuFrame.quads.size());
        smp.polylines = static_cast<uint32_t>(gpuFrame.polylines.size());
        smp.circles = static_cast<uint32_t>(gpuFrame.circles.size());
        smp.gesturing = gesturing;
        smp.tilted25d = nav25dActive();
        smp.aerial = aerial;
        smp.navMode = navMapView;
        perfLog().recordMapDraw(smp);
      }
      if (gesturing && !tiltAnim) mapGestureActive = true;
      return;
    }
  }
  gpuAerialRefreshOnly = false;
  g.setTransform(dpr, 0, 0, dpr, 0, 0);

  // CPU snapshot fallback for Web / non-GPU hosts
  if (!gpuMode && (gesturing || navFollowFast) && mapSnapValid && mapSnap &&
      std::abs(snapW - W) < 0.5 && std::abs(snapH - H) < 0.5 && std::abs(snapDpr - dpr) < 1e-3 &&
      snapAerial == aerial && snapStyle == prefs.style) {
    const double zr = s / std::max(1e-9, snapScale);
    const double cosR = std::cos(-rotRad);
    const double sinR = std::sin(-rotRad);
    const double shiftX = ((snapCx - cx) * cosR - (snapCz - cz) * sinR) * s;
    const double shiftY = ((snapCx - cx) * sinR + (snapCz - cz) * cosR) * s * pyScale;
    const double dRot = std::fmod(rotRad - snapRot + M_PI * 3.0, M_PI * 2.0) - M_PI;
    const double minZr = gesturing ? 0.48 : 0.82;
    const double maxZr = gesturing ? 2.15 : 1.24;
    const double maxShiftRatio = gesturing ? 0.44 : 0.18;
    const double maxDRot = gesturing ? 0.85 : 0.18;
    if (zr >= minZr && zr <= maxZr && std::abs(shiftX) < W * maxShiftRatio && std::abs(shiftY) < H * maxShiftRatio &&
        std::abs(dRot) <= maxDRot) {
      g.fillStyle(st.background);
      g.fillRect(0, 0, W, H);
      const double snapAy = H * snapAnchorY;
      g.save();
      g.translate(W * 0.5, ay);
      if (pyScale < 0.9999) g.scale(1.0, pyScale);
      if (std::abs(rotRad) > 1e-4) g.rotate(-rotRad);
      g.scale(zr, zr);
      g.translate((snapCx - cx) * snapScale, (snapCz - cz) * snapScale);
      if (std::abs(snapRot) > 1e-4) g.rotate(snapRot);
      if (snapPitchY < 0.9999) g.scale(1.0, 1.0 / std::max(0.2, snapPitchY));
      g.translate(-W * 0.5, -snapAy);
      g.imageSmoothingEnabled(false);
      g.drawImage(mapSnap, 0, 0, W, H);
      g.imageSmoothingEnabled(true);
      g.restore();
      g.setTransform(dpr, 0, 0, dpr, 0, 0);
      const double tFg0 = logPerf ? plat::nowMs() : 0.0;
      drawMapForegroundOverlays(g, W, H, s, rotRad, aerial);
      if (logPerf) {
        const double tEnd = plat::nowMs();
        MapDrawPerfSample smp;
        smp.mode = MapDrawMode::CpuFast;
        smp.totalMs = tEnd - tDraw0;
        smp.overlayFgMs = tEnd - tFg0;
        smp.gesturing = gesturing;
        smp.tilted25d = nav25dActive();
        smp.aerial = aerial;
        smp.navMode = navMapView;
        perfLog().recordMapDraw(smp);
      }
      if (gesturing && !tiltAnim) mapGestureActive = true;
      return;
    }
  }
  mapGestureActive = gesturing && !tiltAnim;

  if (gpuMode && aerial) {
    // Transparent canvas so GPU satellite tile quads shine crisply underneath roads, buildings, and labels!
    g.clearRect(0, 0, W, H);
  } else {
    g.fillStyle(st.background);
    g.fillRect(0, 0, W, H);
  }
  // 2.0: the world beneath the map's own roads: land and sea, the borders, every region there is.
  // Below WORLD_SCALE it is the whole picture – the roads of one region are no more than a speck there.
  const bool withWorld = worldOn();
  const bool far = withWorld && s < WorldLayer::WORLD_SCALE;
  if (worldBtn) worldBtn.hidden(!withWorld);
  if (far != worldFar) {
    worldFar = far;
    fillRegion();
  }
  // 2.0: the view as the overviews take it, and the names written so far (none is to lie on another, across the maps drawn)
  MapView mv;
  mv.cx = cx;
  mv.cz = cz;
  mv.scale = s;
  mv.width = W;
  mv.height = H;
  std::vector<LabelBox> taken;
  if (withWorld) {
    const std::string current = currentRegion();
    // 2.0: the aerial photographs on the land, under the borders and the regions (ui/bigmap_aerial.cpp)
    const bool aerialHere = photos && host.aerial();
    g.save();
    if (tilted) {
      g.translate(W * 0.5, ay);
      if (pyScale < 0.9999) g.scale(1.0, pyScale);
      if (std::abs(rotRad) > 1e-4) g.rotate(-rotRad);
      g.translate(-W * 0.5, -H * 0.5);
    }
    worldLayer->draw(g, mv, current, chosen ? *chosen : current, host.lang(), st,
                     (aerialHere && !gpuMode) ? std::function<void()>([&] { drawAerialLayer(g, W, H, dpr, gesturing); }) : nullptr,
                     gpuMode && aerialHere);
    // … and on it the regions one has zoomed into: their roads and places (fetched once they fill enough of the picture).
    // (1.7.7's map ended here far out; now the loaded map's own schema is drawn at every zoom, below)
    drawForeign(g, mv, dpr, st, taken);
    g.restore();
  }
  // world → screen (supports smooth Heading-Up rotation and 2.5D vertical pitch + anchor shift in Live Navigator mode)
  g.translate(W * 0.5, ay);
  if (pyScale < 0.9999) g.scale(1.0, pyScale);
  if (std::abs(rotRad) > 1e-4) g.rotate(-rotRad);
  g.scale(s, s);
  g.translate(-cx, -cz);
  // 3.1.1: Exact 4-corner viewport world bounding box (cuts fetched/stroked roads, tiles & buildings by ~40% in 2.5D!)
  double minX = 1e30, maxX = -1e30, minZ = 1e30, maxZ = -1e30;
  if (tilted) {
    const double pad = 16.0;
    const double corners[4][2] = {{-pad, -pad}, {W + pad, -pad}, {-pad, H + pad}, {W + pad, H + pad}};
    for (const auto& pt : corners) {
      const auto [wx, wz] = screenToWorld(pt[0], pt[1], W, H);
      minX = std::min(minX, wx);
      maxX = std::max(maxX, wx);
      minZ = std::min(minZ, wz);
      maxZ = std::max(maxZ, wz);
    }
  } else {
    minX = cx - W / 2 / s;
    maxX = cx + W / 2 / s;
    minZ = cz - H / 2 / s;
    maxZ = cz + H / 2 / s;
  }

  // the area the map covers (2.0: with the world, the land is drawn already and the loaded region outlined)
  if (!withWorld && !(gpuMode && aerial)) {
    g.fillStyle(st.area);
    g.fillRect(m.minX, m.minZ, m.maxX - m.minX, m.maxZ - m.minZ);
  }

  // aerial photographs under the roads (2.0: Germany and beyond, ui/bigmap_aerial.cpp – in GPU mode, emitted as hardware GLES quads!)
  if (aerial && !withWorld && !gpuMode) drawAerialLayer(g, W, H, dpr, gesturing);

  // 3.0.7: Schematic map buildings (coarse FarGround urban shading + crisp 2D loaded-tile footprints beneath roads)
  drawBuildings(g, W, H, s, minX, minZ, maxX, maxZ, aerial, false);

  g.lineCap("round");
  g.lineJoin("round");
  // over a photograph the roads are only hinted at
  g.globalAlpha(aerial ? 0.38 : 1);
  // one path per class and width: roads of a class are drawn at their real width once that is more than the least
  std::vector<std::pair<double, RoadPath>> paths[4];
  const auto pathFor = [&](double tier, double width) -> RoadPath* {
    int ci = -1;
    for (int i = 0; i < 4; i++)
      if (tier >= CLASSES[i].min && tier <= CLASSES[i].max) {
        ci = i;
        break;
      }
    if (ci < 0 || s < CLASSES[ci].from) return nullptr;
    const double w = std::max(CLASSES[ci].px / s, jsRound(width));
    for (auto& p : paths[ci])
      if (p.first == w) return &p.second;
    paths[ci].emplace_back(w, RoadPath());
    return &paths[ci].back().second;
  };
  const NetIndex* net = host.net();
  // 2.0: zoomed out, the whole network from the overview's bands (ui/mapoverview.h): the big roads first, the small ones as one zooms in
  if (net && s < MapOverview::BAND_SCALE && !tilted) ownOverview().drawRoads(g, mv, dpr, st, aerial ? 0.38 : 1);
  else if (net) {
    // the roads of the whole map (most of them are not loaded): from the file that holds them all in a few points
    const std::vector<uint8_t>& cls = net->net->edgeCls;
    net->edgesInBox(
        minX, minZ, maxX, maxZ,
        [&](int e) {
          const double tier = CLASS_TIER[cls[static_cast<size_t>(e)]];
          RoadPath* path = pathFor(tier, tier >= 6 ? 11 : tier >= 4 ? 7.5 : tier >= 3 ? 6.5 : tier >= 2 ? 5.5 : 3.5);
          if (path) net->trace(e, *path);
        },
        s < CLASSES[1].from);
  } else {
    world.edgesInBox(minX, minZ, maxX, maxZ, [&](const Edge& e) {
      RoadPath* path = pathFor(e.tier, e.width);
      if (!path) return;
      const std::vector<double>& p = e.pl.pts;
      path->moveTo(p[0], p[2]);
      for (size_t i = 3; i + 2 < p.size(); i += 3) path->lineTo(p[i], p[i + 2]);
    });
  }
  // (2.0: the style's colours for the four classes; the light map draws a rim round every road first)
  const RoadKind KIND_OF[4] = {RoadKind::minor, RoadKind::tertiary, RoadKind::secondary, RoadKind::motorway};
  for (int ci = 0; ci < 4; ci++) {
    const char* rim = st.casing[static_cast<int>(KIND_OF[ci])];
    if (!rim) continue;
    g.strokeStyle(rim);
    for (const auto& [w, path] : paths[ci]) {
      g.lineWidth(w + 1.6 / s);
      path.stroke(g);
    }
  }
  for (int ci = 0; ci < 4; ci++) {
    g.strokeStyle(st.road[static_cast<int>(KIND_OF[ci])]);
    for (const auto& [w, path] : paths[ci]) {
      g.lineWidth(w);
      path.stroke(g);
    }
  }

  g.globalAlpha(1);

  // 3.1.8: Bikeable OSM footpaths / park & pedestrian paths (crisp dashed emerald lines on schematic & satellite maps)
  if (s >= 0.05 && host.osmBikePaths) {
    const OsmPathNetwork* bp = host.osmBikePaths();
    if (bp && !bp->empty()) {
      g.save();
      g.lineCap("round");
      g.lineJoin("round");
      const double dashA = std::max(5.5 / s, 3.0);
      const double dashB = std::max(4.0 / s, 2.2);
      g.setLineDash({dashA, dashB});
      if (aerial) {
        g.strokeStyle("rgba(6, 16, 22, 0.72)");
        g.lineWidth(std::max(3.8 / s, 2.8));
        g.globalAlpha(0.75);
        g.beginPath();
        for (const OsmPathWay& pw : bp->ways) {
          if (pw.pts.size() < 4 || pw.maxX < minX || pw.minX > maxX || pw.maxZ < minZ || pw.minZ > maxZ) continue;
          g.moveTo(pw.pts[0], pw.pts[1]);
          for (size_t i = 2; i + 1 < pw.pts.size(); i += 2) g.lineTo(pw.pts[i], pw.pts[i + 1]);
        }
        g.stroke();
      }
      g.strokeStyle(aerial ? "#3ef0b2" : (prefs.style == "light" ? "#0d9460" : "#2bd498"));
      g.lineWidth(std::max(2.1 / s, 1.8));
      g.globalAlpha(aerial ? 0.90 : 0.80);
      g.beginPath();
      for (const OsmPathWay& pw : bp->ways) {
        if (pw.pts.size() < 4 || pw.maxX < minX || pw.minX > maxX || pw.maxZ < minZ || pw.minZ > maxZ) continue;
        g.moveTo(pw.pts[0], pw.pts[1]);
        for (size_t i = 2; i + 1 < pw.pts.size(); i += 2) g.lineTo(pw.pts[i], pw.pts[i + 1]);
      }
      g.stroke();
      g.setLineDash({});
      g.restore();
    }
    if (host.requestOsmBikePaths && s >= 0.08 &&
        (plannerCfg.transport == "bicycle" || plannerCfg.transport == "ebike" || plannerCfg.transport == "foot" ||
         plannerCfg.filters.includeFootpaths)) {
      if (!bp || !bp->coversBox(minX, minZ, maxX, maxZ, 120.0)) {
        host.requestOsmBikePaths(minX, minZ, maxX, maxZ);
      }
    }
  }

  // the tram tracks: where a tram can go (one path for all of them, made once)
  const BigMapHost::Tramways* trams = host.tramways ? host.tramways() : nullptr;
  if (trams) {
    if (!tramPath || tramVersion != trams->version) {
      RoadPath p;
      for (const std::vector<float>& track : trams->tracks) {
        if (track.size() < 2) continue;
        p.moveTo(track[0], track[1]);
        for (size_t i = 2; i + 1 < track.size(); i += 2) p.lineTo(track[i], track[i + 1]);
      }
      tramPath = std::move(p);
      tramVersion = trams->version;
    }
    g.strokeStyle("#c070f0");
    g.lineWidth(std::max(2.4 / s, 1.6));
    g.globalAlpha(aerial ? 0.9 : 0.8);
    tramPath->stroke(g);
    g.globalAlpha(1);
  }

  // 3.1.3: Driven path, pastTour, and planned tour are rendered in drawMapForegroundOverlays()
  // so they never clip or break at viewport edges during fast pan/zoom/follow snapshot composites!

  // from here on in screen pixels (proj() maps world coordinates cleanly through active heading-up / rotation / 2.5D transform;
  // capture W, H by value because TransitLayer stores proj across frames for tap hit-testing!)
  const auto proj = [this, W, H](double x, double z) { return worldToScreen(x, z, W, H); };
  const auto sx = [&](double x) { return W / 2 + (x - cx) * s; };
  const auto sy = [&](double z) { return H / 2 + (z - cz) * s; };
  g.setTransform(dpr, 0, 0, dpr, 0, 0);

  // the tram stops: a dot each, their names when one is close enough to read them
  if (trams && s > 0.05) {
    g.fillStyle("#ffffff");
    g.strokeStyle("#7a2fb0");
    g.lineWidth(2);
    const bool named = s > 0.6;
    g.font("600 12px system-ui, sans-serif");
    g.textAlign("left");
    g.textBaseline("middle");
    for (const BigMapHost::Tramways::Stop& st : trams->stops) {
      const auto [x, y] = proj(st.x, st.z);
      if (x < -40 || y < -20 || x > W + 40 || y > H + 20) continue;
      g.beginPath();
      g.arc(x, y, named ? 4.5 : 3, 0, M_PI * 2);
      g.fill();
      g.stroke();
      if (named) {
        g.lineWidth(3);
        g.strokeStyle("rgba(12, 18, 24, 0.85)");
        g.strokeText(st.name, x + 7, y);
        g.fillStyle("#e8d4ff");
        g.fillText(st.name, x + 7, y);
        g.fillStyle("#ffffff");
        g.strokeStyle("#7a2fb0");
        g.lineWidth(2);
      }
    }
  }

  // 3.1.3: All place names, road event icons, service/emergency icons, and bus/tram badges are projected
  // individually into 1:1 screen pixels via proj() so they stay 100% upright even in 2.5D and rotated views!
  const BigMapHost::Car car = host.car();
  const auto [carAvoidX, carAvoidY] = proj(car.x, car.z);
  ownOverview().drawNames(g, mv, st, taken, carAvoidX, carAvoidY, proj);
  // the roadworks and demonstrations of the day, the fuel stations and car washes, the emergency vehicles
  drawEvents(g, W, H, s);
  {
    const std::vector<MapService>* services = host.services ? host.services() : nullptr;
    const std::vector<MapEmergency>* emergencies = host.emergencies ? host.emergencies() : nullptr;
    drawLayerIcons(g, W, H, s, sx, sy, services ? *services : NO_SERVICES, emergencies ? *emergencies : NO_EMERGENCIES, layers, std::fmod(std::floor(plat::nowMs() / 400), 2) == 0, proj);
  }
  // the area of the world in memory (where a car may be put down): a dashed line round it
  const std::vector<float>* area = host.loadedArea ? host.loadedArea() : nullptr;
  if (area && !area->empty()) {
    g.save();
    g.strokeStyle("rgba(56,182,255,0.9)");
    g.lineWidth(2);
    g.setLineDash({8, 6});
    g.beginPath();
    for (size_t i = 0; i + 3 < area->size(); i += 4) {
      const auto [ax0, ay0] = proj((*area)[i], (*area)[i + 1]);
      const auto [ax1, ay1] = proj((*area)[i + 2], (*area)[i + 3]);
      g.moveTo(ax0, ay0);
      g.lineTo(ax1, ay1);
    }
    g.stroke();
    g.restore();
  }
  // the trams and buses with their stops (upright icons + rotated heading arrows!)
  if (transit) transit->draw(g, W, H, s, cx, cz, proj, rotRad);
  g.save();
  if (tilted) {
    g.translate(W * 0.5, ay);
    if (pyScale < 0.9999) g.scale(1.0, pyScale);
    if (std::abs(rotRad) > 1e-4) g.rotate(-rotRad);
    g.translate(-W * 0.5, -H * 0.5);
  }
  drawer->draw(g, W, H, s, cx, cz);
  g.restore();

  // the favourite places: gold stars (always upright in screen space; cached to avoid localStorage JSON parse every frame)
  if (!cachedFavsValid) {
    cachedFavs.clear();
    for (const FavouriteRecord& f : loadFavourites()) cachedFavs.push_back({f.x, f.z});
    cachedFavsValid = true;
  }
  if (!cachedFavs.empty()) {
    g.save();
    g.textAlign("center");
    g.textBaseline("middle");
    g.font("700 18px system-ui, sans-serif");
    for (const CachedFav& fav : cachedFavs) {
      const auto [fx, fy] = proj(fav.x, fav.z);
      if (fx < -12 || fy < -12 || fx > W + 12 || fy > H + 12) continue;
      g.lineWidth(3);
      g.strokeStyle("#1b1208");
      g.strokeText("★", fx, fy);
      g.fillStyle("#ffcc00");
      g.fillText("★", fx, fy);
    }
    g.restore();
  }
  // 3.0.7: 2.5D extruded perspective buildings above road surface and beneath active navigation overlays
  drawBuildings(g, W, H, s, minX, minZ, maxX, maxZ, aerial, true);

  // 3.1.6: On native OpenGL ES 3.0 GPU mode, hand satellite tiles + base vector canvas + live GPU vector overlays straight to GLES 3.0!
  if (gpuMode) {
    if (showSavedOfflineOnMap && (exportMode || showSavedOfflineLayerAlways)) {
      drawSavedOfflineAreas(g, W, H, s);
    }
    if (exportMode && exportTab == "download") drawExportBox(g, W, H, s);
    if (zoneSelectMode || zoneDrawMode) drawZoneOverlay(g, W, H, s);
#ifndef __EMSCRIPTEN__
    gpuBaseVersion = canvasNative::version(g);
#else
    gpuBaseVersion++;
#endif
    gpuBaseValid = true;
    gpuBaseCx = cx;
    gpuBaseCz = cz;
    gpuBaseScale = s;
    gpuBaseRot = rotRad;
    gpuBaseAnchorY = anchorYRatio;
    gpuBasePitchY = pyScale;
    gpuBaseW = W;
    gpuBaseH = H;
    gpuBaseAerial = aerial;
    gpuBaseStyle = prefs.style;
    snapTimeMs = nowMs;

    gpuFrame.active = true;
    gpuFrame.cssWidth = static_cast<float>(W);
    gpuFrame.cssHeight = static_cast<float>(H);
    parseHexColorCss(st.background, gpuFrame.bgR, gpuFrame.bgG, gpuFrame.bgB);
    gpuFrame.bgA = 1.0f;
    const double tVecEnd = logPerf ? plat::nowMs() : 0.0;
    gpuFrame.quads.clear();
    const double tAer0 = logPerf ? plat::nowMs() : 0.0;
    if (aerial) collectAerialLayerGpuQuads(W, H, dpr, gesturing, gpuFrame.quads);
    const double aerMs = logPerf ? (plat::nowMs() - tAer0) : 0.0;
    GpuMapQuad baseQ;
    baseQ.handle = c.handle();
    baseQ.fromCanvas = true;
    baseQ.version = gpuBaseVersion;
    baseQ.dst[0] = 0.0f;
    baseQ.dst[1] = 0.0f;
    baseQ.dst[2] = static_cast<float>(W);
    baseQ.dst[3] = 0.0f;
    baseQ.dst[4] = static_cast<float>(W);
    baseQ.dst[5] = static_cast<float>(H);
    baseQ.dst[6] = 0.0f;
    baseQ.dst[7] = static_cast<float>(H);
    baseQ.alpha = 1.0f;
    baseQ.linear = true;
    gpuFrame.quads.push_back(baseQ);
    const double tFg0 = logPerf ? plat::nowMs() : 0.0;
    buildGpuForegroundOverlays(W, H, s, rotRad, aerial, gesturing);
    if (!gesturing) drawScale(W, s, aerial);
    if (logPerf) {
      const double tEnd = plat::nowMs();
      MapDrawPerfSample smp;
      smp.mode = MapDrawMode::GpuRebuild;
      smp.totalMs = tEnd - tDraw0;
      smp.vectorMs = tVecEnd - tDraw0;
      smp.aerialMs = aerMs;
      smp.overlayFgMs = tEnd - tFg0;
      smp.quads = static_cast<uint32_t>(gpuFrame.quads.size());
      smp.polylines = static_cast<uint32_t>(gpuFrame.polylines.size());
      smp.circles = static_cast<uint32_t>(gpuFrame.circles.size());
      smp.gesturing = gesturing;
      smp.tilted25d = nav25dActive();
      smp.aerial = aerial;
      smp.navMode = navMapView;
      perfLog().recordMapDraw(smp);
    }
    return;
  }

  // 3.0.9: Snapshot the rendered base map (satellite + buildings + roads + labels) for Web / non-GPU pan/pinch transforms.
  if (W >= 16.0 && H >= 16.0 && !exportMode && !zoneSelectMode && !zoneDrawMode) {
    const int cw = canvas.width();
    const int ch = canvas.height();
    if (cw > 0 && ch > 0) {
      if (!mapSnap) mapSnap = Canvas(cw, ch);
      if (mapSnap.width() != cw || mapSnap.height() != ch) {
        mapSnap.width(cw);
        mapSnap.height(ch);
      }
      const Ctx2D sg = mapSnap.getContext2D();
      if (sg) {
        sg.setTransform(1, 0, 0, 1, 0, 0);
        sg.globalCompositeOperation("copy");
        sg.drawImage(canvas, 0, 0);
        sg.globalCompositeOperation("source-over");
        mapSnapValid = true;
        snapCx = cx;
        snapCz = cz;
        snapScale = s;
        snapRot = rotRad;
        snapAnchorY = anchorYRatio;
        snapPitchY = pyScale;
        snapTimeMs = nowMs;
        snapW = W;
        snapH = H;
        snapDpr = dpr;
        snapAerial = aerial;
        snapStyle = prefs.style;
      }
    }
  }

  if (showSavedOfflineOnMap && (exportMode || showSavedOfflineLayerAlways)) {
    drawSavedOfflineAreas(g, W, H, s);
  }
  if (exportMode && exportTab == "download") drawExportBox(g, W, H, s);
  drawZoneOverlay(g, W, H, s);
  const double tFg0 = logPerf ? plat::nowMs() : 0.0;
  drawMapForegroundOverlays(g, W, H, s, rotRad, aerial);
  if (logPerf) {
    const double tEnd = plat::nowMs();
    MapDrawPerfSample smp;
    smp.mode = MapDrawMode::CpuFull;
    smp.totalMs = tEnd - tDraw0;
    smp.vectorMs = tFg0 - tDraw0;
    smp.overlayFgMs = tEnd - tFg0;
    smp.gesturing = gesturing;
    smp.tilted25d = nav25dActive();
    smp.aerial = aerial;
    smp.navMode = navMapView;
    perfLog().recordMapDraw(smp);
  }
}

void BigMap::drawMapForegroundOverlays(const Ctx2D& g, double W, double H, double s, double rotRad, bool aerial) {
  const auto proj = [this, W, H](double x, double z) { return worldToScreen(x, z, W, H); };
  const BigMapHost::Car car = host.car();
  const auto [carX, carY] = proj(car.x, car.z);

  // 3.1.3: Render driven path, pastTour, and planned tour live in screen space so they NEVER clip or break during pan/zoom!
  if (showPath && host.path && host.path->points.size() >= 4) {
    const std::vector<double>& p = host.path->points;
    g.save();
    g.lineCap("round");
    g.lineJoin("round");
    g.strokeStyle("#38b6ff");
    g.lineWidth(std::max(3.0, std::min(6.0, 2.5 * s)));
    g.beginPath();
    bool pen = false;
    for (size_t i = 0; i + 1 < p.size(); i += 2) {
      if (!std::isfinite(p[i]) || !std::isfinite(p[i + 1])) {
        pen = false;
        continue;
      }
      const auto [px, py] = proj(p[i], p[i + 1]);
      if (pen) g.lineTo(px, py);
      else g.moveTo(px, py);
      pen = true;
    }
    g.stroke();
    g.restore();
  }
  if (pastTour && pastTour->size() >= 4) {
    const std::vector<float>& p = *pastTour;
    g.save();
    g.lineCap("round");
    g.lineJoin("round");
    g.strokeStyle("#7fd4ff");
    g.lineWidth(std::max(4.0, std::min(7.0, 3.5 * s)));
    g.globalAlpha(0.85);
    g.setLineDash({10, 7});
    g.beginPath();
    bool pen = false;
    for (size_t i = 0; i + 1 < p.size(); i += 2) {
      if (!std::isfinite(p[i]) || !std::isfinite(p[i + 1])) {
        pen = false;
        continue;
      }
      const auto [px, py] = proj(p[i], p[i + 1]);
      if (pen) g.lineTo(px, py);
      else g.moveTo(px, py);
      pen = true;
    }
    g.stroke();
    g.setLineDash({});
    g.restore();
  }
  if (tour && tour->line.size() >= 4) {
    const std::vector<float>& p = tour->line;
    g.save();
    g.lineCap("round");
    g.lineJoin("round");
    g.strokeStyle("#ff8a3d");
    g.lineWidth(std::max(4.0, std::min(7.5, 3.5 * s)));
    g.globalAlpha(0.88);
    g.beginPath();
    bool pen = false;
    for (size_t i = 0; i + 1 < p.size(); i += 2) {
      if (!std::isfinite(p[i]) || !std::isfinite(p[i + 1])) {
        pen = false;
        continue;
      }
      const auto [px, py] = proj(p[i], p[i + 1]);
      if (pen) g.lineTo(px, py);
      else g.moveTo(px, py);
      pen = true;
    }
    g.stroke();
    g.restore();
    // 3.1.8: U-turn turnaround markers along single planned tour
    std::vector<TurnaroundPoint> uturns = tour->plan.turnarounds;
    if (uturns.empty()) {
      std::vector<double> dline(tour->line.begin(), tour->line.end());
      uturns = extractRouteTurnarounds(dline);
    }
    for (const TurnaroundPoint& tp : uturns) {
      const auto [ux, uy] = proj(tp.x, tp.z);
      if (ux < -20.0 || ux > W + 20.0 || uy < -20.0 || uy > H + 20.0) continue;
      const auto [ax, ay] = proj(tp.x + tp.dirX * 10.0, tp.z + tp.dirZ * 10.0);
      const double ang = std::atan2(ay - uy, ax - ux) + M_PI * 0.5;
      g.save();
      g.translate(ux, uy);
      g.fillStyle("#f59e0b");
      g.strokeStyle("#080e18");
      g.lineWidth(2.4);
      g.beginPath();
      g.arc(0, 0, 10.0, 0, M_PI * 2);
      g.fill();
      g.stroke();
      g.rotate(ang);
      g.strokeStyle("#081018");
      g.lineWidth(2.1);
      g.lineCap("round");
      g.lineJoin("round");
      g.beginPath();
      g.moveTo(-2.7, 4.6);
      g.lineTo(-2.7, -1.1);
      g.arc(0.0, -1.1, 2.7, M_PI, 0.0, false);
      g.lineTo(2.7, 3.6);
      g.stroke();
      g.beginPath();
      g.moveTo(0.4, 1.7);
      g.lineTo(2.7, 4.6);
      g.lineTo(5.0, 1.7);
      g.stroke();
      g.restore();
    }
  }

  drawMultiDayAndGps(g, W, H, s);
  g.textAlign("center");
  g.textBaseline("middle");

  // the places of a demonstration drive, numbered in their order
  for (size_t i = 0; i < stops.size(); i++) {
    const auto [x, y] = proj(stops[i].x, stops[i].z);
    g.fillStyle("#38b6ff");
    g.strokeStyle("#06131c");
    g.lineWidth(2);
    g.beginPath();
    g.arc(x, y, 11, 0, M_PI * 2);
    g.fill();
    g.stroke();
    g.fillStyle("#06131c");
    g.font("700 13px system-ui, sans-serif");
    g.fillText(std::to_string(i + 1), x, y + 0.5);
  }

  // 3.3.1: Other loaded posts carrying the same sign code (secondary markers)
  for (const std::array<double, 2>& om : otherSignMarks) {
    const auto [ox, oy] = proj(om[0], om[1]);
    if (ox < -24.0 || ox > W + 24.0 || oy < -24.0 || oy > H + 24.0) continue;
    g.fillStyle("#ffd633");
    g.strokeStyle("#d32020");
    g.lineWidth(2.4);
    g.beginPath();
    g.arc(ox, oy, 7.0, 0, M_PI * 2);
    g.fill();
    g.stroke();
  }

  // (v223/b, issue #6 item 8; 3.3.1 high-contrast halo) the road sign asked for: target ring + white/red triangle on post
  if (signMark) {
    const auto [x, y] = proj((*signMark)[0], (*signMark)[1]);
    g.fillStyle("rgba(255, 56, 46, 0.22)");
    g.strokeStyle("rgba(255, 61, 46, 0.92)");
    g.lineWidth(2.6);
    g.beginPath();
    g.arc(x, y, 24.0, 0, M_PI * 2);
    g.fill();
    g.stroke();
    g.strokeStyle("#111");
    g.lineWidth(3);
    g.beginPath();
    g.moveTo(x, y);
    g.lineTo(x, y - 18);
    g.stroke();
    g.fillStyle("#fff");
    g.strokeStyle("#d32020");
    g.lineWidth(3.2);
    g.beginPath();
    g.moveTo(x, y - 40);
    g.lineTo(x + 13, y - 18);
    g.lineTo(x - 13, y - 18);
    g.closePath();
    g.fill();
    g.stroke();
    g.fillStyle("#111");
    g.strokeStyle("#fff");
    g.lineWidth(1.6);
    g.beginPath();
    g.arc(x, y, 4.2, 0, M_PI * 2);
    g.fill();
    g.stroke();
  }

  // the chosen place  (v223/b: not over the sign's marker – its place panel is the sign's)
  if (spot && !signMark) {
    const auto [x, y] = proj(spot->x, spot->z);
    g.fillStyle("#ff5252");
    g.strokeStyle("#fff");
    g.lineWidth(2);
    g.beginPath();
    g.arc(x, y - 14, 8, M_PI, 0);
    g.lineTo(x, y);
    g.closePath();
    g.fill();
    g.stroke();
  }

  // 3.0.0: online friends on the big map (directional paint-coloured car icons + name badges)
  {
    const std::vector<BigMapHost::RemotePlayer> remotes = remoteList();
    if (!remotes.empty()) {
      bool stillThere = false;
      for (const BigMapHost::RemotePlayer& rp : remotes) {
        if (!selectedRemote.empty() && rp.id == selectedRemote) stillThere = true;
        const auto [rx, ry] = proj(rp.x, rp.z);
        if (rx < -30 || ry < -30 || rx > W + 30 || ry > H + 30) continue;
        std::string col = "#38b6ff";
        if (rp.paint.size() == 7 && rp.paint[0] == '#') {
          bool ok = true;
          for (size_t k = 1; k < 7; k++)
            if (!std::isxdigit(static_cast<unsigned char>(rp.paint[k]))) ok = false;
          if (ok) col = rp.paint;
        }
        const bool sel = !selectedRemote.empty() && rp.id == selectedRemote;
        g.save();
        if (sel) {
          g.strokeStyle("#ffffff");
          g.lineWidth(2.5);
          g.beginPath();
          g.arc(rx, ry, 17, 0, M_PI * 2);
          g.stroke();
        }
        g.translate(rx, ry);
        g.rotate(-rp.yaw - rotRad);
        g.fillStyle(col);
        g.strokeStyle("#ffffff");
        g.lineWidth(2.4);
        g.beginPath();
        g.moveTo(0, -12);
        g.lineTo(7.5, 8.5);
        g.lineTo(0, 4.5);
        g.lineTo(-7.5, 8.5);
        g.closePath();
        g.fill();
        g.stroke();
        g.restore();
        const std::string label = rp.name.empty() ? std::string("Player") : rp.name;
        g.save();
        g.font("700 12px system-ui, sans-serif");
        g.textAlign("left");
        g.textBaseline("middle");
        g.lineWidth(3.2);
        g.strokeStyle("rgba(8, 14, 22, 0.92)");
        g.strokeText(label, rx + 12, ry - 9);
        g.fillStyle("#ffffff");
        g.fillText(label, rx + 12, ry - 9);
        g.restore();
      }
      if (!stillThere) selectedRemote.clear();
      g.textAlign("center");
      g.textBaseline("middle");
    }
  }

  // the car (hidden when real-world GPS navigator is active with a live fix so chevron stands out cleanly)
  const bool gpsFixActive = navMapView && host.gpsNavState && host.gpsNavState().active && host.gpsNavState().hasFix;
  if (!gpsFixActive) {
    g.save();
    g.translate(carX, carY);
    g.rotate(-car.yaw - rotRad);
    g.fillStyle("#ffcc00");
    g.strokeStyle("#111");
    g.lineWidth(2);
    g.beginPath();
    g.moveTo(0, -13);
    g.lineTo(8, 9);
    g.lineTo(0, 5);
    g.lineTo(-8, 9);
    g.closePath();
    g.fill();
    g.stroke();
    g.restore();
  }

  if (!mapGestureActive) drawScale(W, s, aerial);
}

// ---------------------------------------------------------------------------------------------
// 2.0: one map for all regions (docs/WORLD-MAP.md).  Nothing below is in the original.
// ---------------------------------------------------------------------------------------------

bool BigMap::worldOn() const { return worldLayer && worldLayer->ready() && worldLayer->hasRegions(); }

double BigMap::minScale() const { return worldOn() ? WorldLayer::MIN_SCALE : MIN_SCALE; }

std::string BigMap::currentRegion() const { return host.region ? host.region() : std::string(WorldLayer::SITE); }

MapView BigMap::view() const {
  MapView v;
  v.cx = cx;
  v.cz = cz;
  v.scale = scale;
  if (canvas) {
    const dom::Rect r = canvas.el().getBoundingClientRect();
    v.width = r.width;
    v.height = r.height;
  }
  return v;
}

std::array<double, 4> BigMap::reach() const {
  const WorldMetaJson& m = host.world->json.meta;
  std::array<double, 4> box = {m.minX, m.minZ, m.maxX, m.maxZ};
  if (!worldOn()) return box;
  const auto take = [&box](const std::array<double, 4>& b) {
    box[0] = std::min(box[0], b[0]);
    box[1] = std::min(box[1], b[1]);
    box[2] = std::max(box[2], b[2]);
    box[3] = std::max(box[3], b[3]);
  };
  for (const Region& r : worldLayer->regions()) take(r.box);
  if (!worldLayer->outline().empty()) take(worldLayer->outline().box);
  return box;
}

Task<void> BigMap::awaitWorld() {
  const std::shared_ptr<bool> guard = alive;
  const std::shared_ptr<WorldLayer> layer = worldLayer;
  co_await layer->whenReady();
  if (*guard && node) redraw();
}

void BigMap::setWorld(std::shared_ptr<WorldLayer> world) {
  worldLayer = std::move(world);
  worldAwaited = false;
  chosen.reset();
  worldBack.reset();
  if (!node) return;
  if (worldLayer && !worldLayer->ready()) {
    worldAwaited = true;
    awaitWorld().detach();
  }
  fillRegion();
  redraw();
}

const Region* BigMap::chosenRegion() const {
  if (!chosen || !worldOn()) return nullptr;
  return worldLayer->byId(*chosen);
}

void BigMap::showAllRegions() {
  if (!node || !worldOn()) return;
  if (worldBack) {
    // again: back to the view before
    cx = worldBack->cx;
    cz = worldBack->cz;
    scale = worldBack->scale;
    worldBack.reset();
  } else {
    worldBack = View{cx, cz, scale};
    const dom::Rect r = canvas.el().getBoundingClientRect();
    const MapView v = worldLayer->fitAll(r.width, r.height);
    cx = v.cx;
    cz = v.cz;
    // (the world's picture, also where the regions lie close together)
    scale = std::max(WorldLayer::MIN_SCALE, std::min(v.scale, WorldLayer::WORLD_SCALE * 0.75));
    spot.reset();
    spotBar.hidden(true);
    if (transit) transit->closePopup();
  }
  worldBtn.setAttribute("aria-pressed", worldBack ? "true" : "false");
  redraw();
}

void BigMap::showRegion(const std::string& id) {
  if (!node || !worldOn()) return;
  const Region* r = worldLayer->byId(id);
  if (!r) return;
  if (r->id == currentRegion()) {
    backToMap();
    return;
  }
  // (the globe then leads back to where the player was)
  if (!worldBack && scale >= WorldLayer::WORLD_SCALE) {
    worldBack = View{cx, cz, scale};
    worldBtn.setAttribute("aria-pressed", "true");
  }
  const dom::Rect rect = canvas.el().getBoundingClientRect();
  const MapView v = worldLayer->fit(*r, rect.width, rect.height);
  cx = v.cx;
  cz = v.cz;
  scale = std::max(WorldLayer::MIN_SCALE, std::min(v.scale, WorldLayer::WORLD_SCALE * 0.75));
  chooseRegion(*r);
}

bool BigMap::worldTap(double x, double y) {
  if (!worldOn()) return false;
  const MapView v = view();
  const bool far = scale < WorldLayer::WORLD_SCALE;
  const std::string current = currentRegion();
  if (!far) {
    // close up, a tap on the loaded map is the map's own: a place on a road
    const Region* own = worldLayer->byId(current);
    const WorldMetaJson& m = host.world->json.meta;
    const std::array<double, 4> box = own ? own->box : std::array<double, 4>{m.minX, m.minZ, m.maxX, m.maxZ};
    if (boxContains(box, v.wx(x), v.wz(y))) return false;
  }
  // a road of a region that is not loaded, where its schema is drawn: put the car there
  if (foreignTap(x, y)) return true;
  const Region* r = worldLayer->regionAt(v, x, y);
  if (!r) {
    if (!far) return false;
    // (a tap on the sea, or on land without a map: nothing is chosen any more)
    chosen.reset();
    fillRegion();
    redraw();
    return true;
  }
  if (r->id == current) {
    if (!far) return false;
    backToMap();
    return true;
  }
  chooseRegion(*r);
  return true;
}

void BigMap::chooseRegion(const Region& r) {
  chosen = r.id;
  spot.reset();
  spotBar.hidden(true);
  if (transit) transit->closePopup();
  fillRegion();
  // (with keys: Enter opens it)
  const El open = regionBar.querySelector(".bm-region-open");
  if (open) open.focus();
  redraw();
}

void BigMap::backToMap() {
  chosen.reset();
  if (worldBack && worldBack->scale >= WorldLayer::WORLD_SCALE) {
    cx = worldBack->cx;
    cz = worldBack->cz;
    scale = worldBack->scale;
  } else {
    const BigMapHost::Car c = host.car();
    cx = c.x;
    cz = c.z;
    scale = 0.22;
  }
  worldBack.reset();
  if (worldBtn) worldBtn.setAttribute("aria-pressed", "false");
  fillRegion();
  redraw();
}

void BigMap::fillRegion() {
  const El bar = regionBar;
  if (!bar) return;
  bar.replaceChildren();
  const bool on = worldOn();
  const bool far = on && scale < WorldLayer::WORLD_SCALE;
  const Region* r = chosenRegion();
  if (!on || (!r && !far)) {
    bar.hidden(true);
    return;
  }
  bar.hidden(false);
  if (r) {
    El closeBtn = el("button", "btn ghost bm-spot-close", "✕");
    closeBtn.type("button");
    closeBtn.title(t("realityClose"));
    closeBtn.setAttribute("aria-label", t("realityClose"));
    closeBtn.onclick([this] {
      chosen.reset();
      fillRegion();
      redraw();
    });
    // its name, its country, and how much there is to download where that is known
    El text = el("div");
    text.append(el("b", "", r->name));
    std::string sub = worldLayer->countryOf(*r, host.lang());
    if (const std::optional<double> bytes = worldLayer->downloadBytes(*r)) {
      if (!sub.empty()) sub += " · ";
      sub += t("worldSize", {{"mb", std::max(1.0, jsRound(*bytes / 1e6))}});
    }
    if (!sub.empty()) text.append(el("small", "", sub));
    El open = el("button", "btn bm-region-open", t("worldOpen"));
    open.type("button");
    const std::string id = r->id;
    open.onclick([this, id] {
      const Region* now = worldOn() ? worldLayer->byId(id) : nullptr;
      if (!now || !host.onOpenRegion) return;
      // (copies: the game may load the region at once, and take this map away with the old one)
      const Region region = *now;
      const std::function<void(const Region&)> openIt = host.onOpenRegion;
      openIt(region);
    });
    bar.append(closeBtn, text, open);
  } else bar.append(el("span", "bm-region-hint", t("worldHint")));
  if (far) {
    // far out: the way back into the map that is loaded
    const Region* own = worldLayer->byId(currentRegion());
    El back = el("button", "btn ghost bm-region-back", t("worldBack", {{"name", own ? own->name : host.world->json.meta.name}}));
    back.type("button");
    back.onclick([this] { backToMap(); });
    bar.append(back);
  }
}

void BigMap::setStyle(const std::string& name) {
  prefs.style = name == "light" ? "light" : "dark";
  saveMapPrefs(prefs);
  const bool isLight = (prefs.style == "light");
  if (styleBtn) styleBtn.setAttribute("aria-pressed", isLight ? "true" : "false");
  if (layersThemeBtn) {
    layersThemeBtn.textContent(isLight ? ("🌙 " + t("navView.nightTheme")) : ("☀ " + t("navView.dayTheme")));
    layersThemeBtn.toggleClass("on", isLight);
    layersThemeBtn.setAttribute("aria-pressed", isLight ? "true" : "false");
  }
  if (node) node.toggleClass("bm-light", isLight);
  invalidateMapSnap();
  if (navMapView) renderNavMapOverlay();
  if (planBox && !planBox.hidden() && planTab == "settings") fillPlan();
  redraw();
}

std::vector<RegionSource> BigMap::regionSources() const {
  std::vector<RegionSource> out;
  if (!worldOn()) return out;
  const std::string lang = host.lang();
  for (const Region& r : worldLayer->regions()) out.push_back({r.id, r.name, worldLayer->countryOf(r, lang), (r.box[0] + r.box[2]) / 2, (r.box[1] + r.box[3]) / 2});
  return out;
}

// ---------------------------------------------------------------------------------------------
// 2.0: the schema of the whole map, the search that finds everything, the regions not loaded
// ---------------------------------------------------------------------------------------------

MapOverview& BigMap::ownOverview() {
  const NetIndex* ni = host.net ? host.net() : nullptr;
  const std::shared_ptr<const NetData> net = ni ? ni->net : nullptr;
  if (!own || own->net() != net.get() || own->places().size() != host.world->json.places.size()) own = std::make_unique<MapOverview>(net, host.world->json.places);
  return *own;
}

void BigMap::noteStreets(const std::vector<Edge*>& edges) {
  MapOverview& ov = ownOverview();
  for (const Edge* e : edges) {
    if (!e || e->name.empty() || e->pl.pts.size() < 3) continue;
    // (the middle of the road; a street goes by the town nearest to it)
    const std::vector<double>& p = e->pl.pts;
    const size_t mid = (p.size() / 3 / 2) * 3;
    const double x = p[mid], z = p[mid + 2];
    if (streets.near(e->name, x, z, 1500)) continue;
    const PlaceJson* town = ov.nearestPlace(x, z, 6000);
    streets.add(e->name, x, z, town ? town->name : "");
  }
}

std::vector<PlaceHit> BigMap::browsePlaces() {
  // the cities and towns first, then the villages and the parts of towns – each kind the nearest first
  const std::vector<PlaceJson>& all = host.world->json.places;
  std::vector<const PlaceJson*> list;
  for (const PlaceJson& p : all)
    if (MapOverview::placeRank(p.kind) >= 2) list.push_back(&p);
  std::stable_sort(list.begin(), list.end(), [this](const PlaceJson* a, const PlaceJson* b) {
    const int ra = std::min(4, MapOverview::placeRank(a->kind)), rb = std::min(4, MapOverview::placeRank(b->kind));
    if (ra != rb) return ra > rb;
    return std::hypot(a->x - cx, a->z - cz) < std::hypot(b->x - cx, b->z - cz);
  });
  std::vector<PlaceHit> out;
  for (size_t i = 0; i < list.size() && i < 200; i++) {
    PlaceHit h;
    h.label = list[i]->name;
    h.street = "";
    h.x = list[i]->x;
    h.z = list[i]->z;
    h.exact = false;
    h.what = "town";
    out.push_back(std::move(h));
  }
  // … then the streets nearest to the middle of the map (those of the pieces loaded so far)
  for (AddressHit& a : streets.nearest(cx, cz, 60)) {
    PlaceHit h;
    static_cast<AddressHit&>(h) = std::move(a);
    h.what = "address";
    out.push_back(std::move(h));
  }
  return out;
}

Task<std::vector<PlaceHit>> BigMap::noPlaces() { co_return std::vector<PlaceHit>(); }

Task<std::vector<PlaceHit>> BigMap::searchOnline(std::string q) {
  const std::shared_ptr<bool> guard = alive;
  const std::pair<double, double> near = host.latLon(cx, cz);
  const std::string lang = host.lang();
  const std::vector<OnlinePlace> found = co_await searchPhoton(q, near, 6, lang);
  std::vector<PlaceHit> out;
  if (!*guard) co_return out;
  const WorldMetaJson& m = host.world->json.meta;
  const std::array<double, 4> ownBox = {m.minX, m.minZ, m.maxX, m.maxZ};
  const std::string current = currentRegion();
  for (const OnlinePlace& p : found) {
    const auto [x, z] = latLonToWorld(p.lat, p.lon);
    PlaceHit h;
    h.street = "";
    h.x = x;
    h.z = z;
    h.exact = false;
    const std::string label = p.detail.empty() ? p.name : p.name + ", " + p.detail;
    // in the loaded map: the map goes there; in another region: that region; else only listed (greyed)
    const Region* in = nullptr;
    if (!boxContains(ownBox, x, z) && worldOn())
      for (const Region& r : worldLayer->regions())
        if (r.id != current && boxContains(r.box, x, z) && (!in || (r.box[2] - r.box[0]) * (r.box[3] - r.box[1]) < (in->box[2] - in->box[0]) * (in->box[3] - in->box[1]))) in = &r;
    if (boxContains(ownBox, x, z)) {
      h.what = "online";
      h.label = label;
    } else if (in) {
      h.what = "regionPlace";
      h.region = in->id;
      h.label = label + " · " + in->name;
    } else {
      h.what = "far";
      h.label = label + " · " + t("map2.outside");
    }
    out.push_back(std::move(h));
  }
  co_return out;
}

BigMap::Foreign* BigMap::foreignOf(const std::string& id) {
  for (const std::shared_ptr<Foreign>& f : foreign)
    if (f->id == id) return f.get();
  return nullptr;
}

void BigMap::drawForeign(const Ctx2D& g, const MapView& v, double dpr, const MapStyle& st, std::vector<LabelBox>& taken) {
  if (!worldOn()) return;
  const std::string current = currentRegion();
  const WorldMetaJson& m = host.world->json.meta;
  /** the area of a box's part in the rectangle */
  const auto overlap = [](double x0, double z0, double x1, double z1, double a0, double b0, double a1, double b1) {
    return std::max(0.0, std::min(x1, a1) - std::max(x0, a0)) * std::max(0.0, std::min(z1, b1) - std::max(z0, b0));
  };
  // (held here for the frame: a region the cache lets go of below may already be drawn, and its names come later)
  std::vector<std::shared_ptr<Foreign>> shown;
  std::string loading;
  // (where a region overlaps the loaded map, the loaded map's own roads are drawn: the other's are kept out of its box)
  g.save();
  g.beginPath();
  g.moveTo(0, 0);
  g.lineTo(v.width, 0);
  g.lineTo(v.width, v.height);
  g.lineTo(0, v.height);
  g.closePath();
  g.moveTo(v.sx(m.minX), v.sy(m.minZ));
  g.lineTo(v.sx(m.minX), v.sy(m.maxZ));
  g.lineTo(v.sx(m.maxX), v.sy(m.maxZ));
  g.lineTo(v.sx(m.maxX), v.sy(m.minZ));
  g.closePath();
  g.clip();
  for (const Region& r : worldLayer->regions()) {
    if (r.id == current) continue;
    // the part of its box in the picture
    const double x0 = std::max(v.wx(0), r.box[0]), x1 = std::min(v.wx(v.width), r.box[2]);
    const double z0 = std::max(v.wz(0), r.box[1]), z1 = std::min(v.wz(v.height), r.box[3]);
    if (x1 <= x0 || z1 <= z0) continue;
    std::shared_ptr<Foreign> f;
    for (const std::shared_ptr<Foreign>& c : foreign)
      if (c->id == r.id) f = c;
    if (!f) {
      // fetched once it fills enough of the picture – beside the loaded map – and its main roads are drawn at that scale
      const double share = ((x1 - x0) * (z1 - z0) - overlap(x0, z0, x1, z1, m.minX, m.minZ, m.maxX, m.maxZ)) * v.scale * v.scale / std::max(1.0, v.width * v.height);
      if (share < 0.15 || v.scale < MapOverview::roadFrom(RoadKind::primary)) continue;
      const std::string base = host.regionFiles ? host.regionFiles(r.id) : r.id.empty() ? std::string() : std::string(MAP_ASSETS_URL) + REGIONS_DIR + "/" + r.id + "/";
      if (base.empty()) continue;
      // (the last few are kept: a region's network is some megabytes)
      if (foreign.size() >= 3) {
        size_t oldest = 0;
        for (size_t i = 1; i < foreign.size(); i++)
          if (foreign[i]->used < foreign[oldest]->used) oldest = i;
        foreign.erase(foreign.begin() + static_cast<long>(oldest));
      }
      auto nf = std::make_shared<Foreign>();
      nf->id = r.id;
      foreign.push_back(nf);
      loadForeign(nf, base).detach();
      f = nf;
    }
    f->used = plat::nowMs();
    if (f->loading) {
      loading = r.name;
      continue;
    }
    if (!f->ov) continue;
    f->ov->drawRoads(g, v, dpr, st);
    shown.push_back(f);
  }
  for (const std::shared_ptr<Foreign>& s : shown) s->ov->drawNames(g, v, st, taken);
  g.restore();
  if (!loading.empty()) {
    // a small note while a region's roads are on their way
    g.save();
    g.textAlign("center");
    g.textBaseline("middle");
    g.font("600 13px system-ui, sans-serif");
    g.lineJoin("round");
    g.lineWidth(4);
    g.strokeStyle(st.halo);
    const std::string text = t("map2.loading", {{"name", loading}});
    g.strokeText(text, v.width / 2, v.height - 70);
    g.fillStyle(st.bigName);
    g.fillText(text, v.width / 2, v.height - 70);
    g.restore();
  }
}

Task<void> BigMap::loadForeign(std::shared_ptr<Foreign> f, std::string base) {
  const std::shared_ptr<bool> guard = alive;
  Task<plat::Response> netAsked = plat::fetch(base + "net.bin.gz");
  plat::Response mapRes = co_await plat::fetch(base + "map.json");
  plat::Response netRes = co_await std::move(netAsked);
  const auto plain = [](Bytes b) {
    if (plat::isGzip(b)) {
      Bytes p = plat::gunzip(b);
      if (!p.empty()) return p;
    }
    return b;
  };
  std::shared_ptr<const NetData> net;
  if (netRes.ok()) {
    try {
      net = std::make_shared<const NetData>(unpackNet(plain(std::move(netRes.body))));
    } catch (const std::exception& e) {
      plat::warn(std::string("[map] the roads of ") + f->id + " could not be read: " + e.what());
    }
  }
  std::vector<PlaceJson> places;
  if (mapRes.ok()) {
    const Bytes b = plain(std::move(mapRes.body));
    Json j;
    if (Json::parse(std::string(b.begin(), b.end()), j) && j.at("places").isArray())
      for (const Json& p : j.at("places").array) {
        if (!p.at("name").isString() || !p.at("x").isNumber() || !p.at("z").isNumber()) continue;
        places.push_back({p.at("name").str, p.at("kind").isString() ? p.at("kind").str : "", p.at("x").number, p.at("z").number});
      }
  }
  f->loading = false;
  f->failed = !net;
  if (net || !places.empty()) f->ov = std::make_unique<MapOverview>(net, std::move(places));
  if (*guard && node) redraw();
}

bool BigMap::foreignTap(double px, double py) {
  if (!worldOn() || scale < MapOverview::roadFrom(RoadKind::secondary)) return false;
  const MapView v = view();
  const double x = v.wx(px), z = v.wz(py);
  const std::string current = currentRegion();
  for (const std::shared_ptr<Foreign>& f : foreign) {
    if (!f->ov || !f->ov->net() || f->id == current) continue;
    const Region* r = worldLayer->byId(f->id);
    if (!r || !boxContains(r->box, x, z)) continue;
    // (within a finger's reach of a road)
    const std::optional<OverviewSpot> at = f->ov->nearest(x, z, 28 / scale);
    if (!at) continue;
    showForeignSpot(*r, *at);
    return true;
  }
  return false;
}

void BigMap::showForeignSpot(const Region& r, const OverviewSpot& at) {
  if (chosen) {
    chosen.reset();
    fillRegion();
  }
  if (transit) transit->closePopup();
  Foreign* f = foreignOf(r.id);
  const PlaceJson* town = f && f->ov ? f->ov->nearestPlace(at.x, at.z, 6000) : nullptr;
  SpawnJson s;
  s.name = town ? town->name : "";
  s.x = at.x;
  s.z = at.z;
  s.yaw = at.yaw;
  s.kind = "street";
  // (taken from the overview: put into a lane of that road once the region's roads are loaded there)
  s.rough = true;
  spot = s;
  foreignSpot = r.id;
  const El bar = spotBar;
  bar.replaceChildren();
  bar.hidden(false);
  El closeBtn = el("button", "btn ghost bm-spot-close", "✕");
  closeBtn.type("button");
  closeBtn.title(t("realityClose"));
  closeBtn.setAttribute("aria-label", t("realityClose"));
  closeBtn.onclick([this, bar] {
    spot.reset();
    foreignSpot.reset();
    bar.hidden(true);
    redraw();
  });
  const auto [lat, lon] = host.latLon(s.x, s.z);
  El text = el("div");
  text.append(el("b", "", !s.name.empty() ? s.name : t("mapPlace")), el("small", "", t("map2.regionPlace", {{"name", r.name}}) + " · " + toFixed(lat, 5) + ", " + toFixed(lon, 5)));
  bar.append(closeBtn, text);
  // "Put the car here": that region is loaded and the drive begins there (no autopilot: it cannot drive across maps)
  if (host.startInRegion && (host.canTeleport() || (host.menu && host.menu()))) {
    El go = el("button", "btn", t("mapTeleport"));
    go.type("button");
    const Region region = r;
    go.onclick([this, region, s] {
      // (copies: the game reloads, and takes this map away with it)
      const std::function<void(const Region&, const SpawnJson&)> startIt = host.startInRegion;
      startIt(region, s);
    });
    bar.append(go);
  }
  redraw();
}

// 2.4 (lane p)
void BigMap::setHidden(bool hidden) {
  if (node) node.hidden(hidden);
}

void BigMap::photosCame() {
  if (node) redraw();
}

}  // namespace fs
