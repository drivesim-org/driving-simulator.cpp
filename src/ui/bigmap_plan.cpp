// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim 3.0.3 upgraded Plan-a-Drive panel tabs, interactive Zone selector &
 * multi-day unique-street campaign planner, Saved Plans & GPX manager,
 * Live Real-World GPS + 3D IMU Navigator HUD, in-panel Settings, and Rain / Touch Lock.
 */
#include "ui/bigmap.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>

#include "core/js.h"
#include "geo/utm.h"
#include "platform/frame.h"
#include "platform/geolocation.h"
#include "platform/plat.h"
#include "platform/sensors.h"

namespace fs {

using dom::El;
using dom::el;

namespace {

constexpr const char* DAY_COLORS[8] = {
    "#38b6ff", "#ff8a3d", "#2ee66b", "#e066ff",
    "#ffd43b", "#ff5c8a", "#4dd0e1", "#a3e635",
};

const std::pair<const char*, const char*> TRANSPORTS[7] = {
    {"car", "planTransport.car"},
    {"bicycle", "planTransport.bicycle"},
    {"ebike", "planTransport.ebike"},
    {"foot", "planTransport.foot"},
    {"tram", "planTransport.tram"},
    {"motorcycle", "planTransport.motorcycle"},
    {"bus", "planTransport.bus"},
};

std::string fmtHoursShort(double h) {
  if (std::fabs(h - std::round(h)) < 0.01) return std::to_string(static_cast<int>(std::round(h)));
  if (std::fabs(h * 10.0 - std::round(h * 10.0)) < 0.01) return toFixed(h, 1);
  return toFixed(h, 2);
}

std::string todayYmd() {
  const std::time_t secs = static_cast<std::time_t>(plat::dateMs() / 1000.0);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &secs);
#else
  gmtime_r(&secs, &tm);
#endif
  char buf[48];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
  return buf;
}

std::string nowIsoStr() {
  const std::time_t secs = static_cast<std::time_t>(plat::dateMs() / 1000.0);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &secs);
#else
  gmtime_r(&secs, &tm);
#endif
  char buf[80];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                tm.tm_hour, tm.tm_min, tm.tm_sec);
  return buf;
}

std::string makeLocalPlanId() {
  static int seq = 0;
  char buf[48];
  std::snprintf(buf, sizeof(buf), "plan_%lld_%d", static_cast<long long>(plat::dateMs()), ++seq);
  return buf;
}

std::string fmtDuration(double sec) {
  const int s = std::max(0, static_cast<int>(std::lround(sec)));
  const int h = s / 3600;
  const int m = (s % 3600) / 60;
  const int r = s % 60;
  char buf[32];
  if (h > 0) std::snprintf(buf, sizeof(buf), "%dh %02dm", h, m);
  else if (m > 0) std::snprintf(buf, sizeof(buf), "%dm %02ds", m, r);
  else std::snprintf(buf, sizeof(buf), "%ds", r);
  return buf;
}

std::string fmtKm(double metres, const std::string& lang) {
  if (metres >= 1000.0) return formatUnit(metres / 1000.0, Unit::Kilometer, lang, 1);
  return formatUnit(std::round(metres), Unit::Meter, lang, 0);
}

std::string fmtShortKm(double metres) {
  char buf[32];
  if (metres >= 1000.0) std::snprintf(buf, sizeof(buf), "%.2f km", metres * 0.001);
  else std::snprintf(buf, sizeof(buf), "%.0f m", metres);
  return buf;
}

std::vector<float> toFloatLine(const std::vector<double>& d) {
  return std::vector<float>(d.begin(), d.end());
}

std::string asciiLower(const std::string& s) {
  std::string out = s;
  for (char& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return out;
}

}  // namespace

void BigMap::ensureZoneInit() {
  if (zoneInit) return;
  zoneInit = true;
  const BigMapHost::Car c = host.car();
  zoneSpec.kind = "circle";
  zoneSpec.name = host.world ? host.world->json.meta.name : "";
  zoneSpec.cx = c.x;
  zoneSpec.cz = c.z;
  zoneSpec.radiusM = 2000.0;
  zoneSpec.minX = c.x - 1500.0;
  zoneSpec.maxX = c.x + 1500.0;
  zoneSpec.minZ = c.z - 1500.0;
  zoneSpec.maxZ = c.z + 1500.0;
  if (zoneDateInput.empty()) zoneDateInput = todayYmd();
  if (saveDateInput.empty()) saveDateInput = todayYmd();
}

void BigMap::applyPlanViewPrefs() {
  const double sc = std::clamp(plannerCfg.panelScale, 0.70, 1.60);
  const std::string fsPx = toFixed(14.0 * sc, 2) + "px";
  const double bgAlpha = std::clamp(plannerCfg.panelBgOpacity, 0.20, 0.95);
  if (planBox) {
    planBox.toggleClass("bm-portrait", plannerCfg.panelVertical);
    planBox.toggleClass("bm-transparent", plannerCfg.panelTransparent);
    planBox.style("font-size", fsPx);
    if (plannerCfg.panelTransparent) {
      planBox.style("background-color", "rgba(14, 22, 32, " + toFixed(bgAlpha, 2) + ")");
    } else {
      planBox.style("background-color", "");
    }
  }
  if (rainHudBox) {
    rainHudBox.style("font-size", fsPx);
  }
  if (planBox && !planBox.hidden()) {
    plat::setScreenOrientation(plannerCfg.panelVertical ? "portrait" : "landscape");
  }
}

void BigMap::setPlanVertical(bool on) {
  plannerCfg.panelVertical = on;
  savePlannerSettings(plannerCfg);
  applyPlanViewPrefs();
  fillPlan();
  redraw();
}

void BigMap::setPlanScale(double nextScale) {
  const double clamped = std::clamp(std::round(nextScale * 20.0) / 20.0, 0.70, 1.60);
  plannerCfg.panelScale = clamped;
  savePlannerSettings(plannerCfg);
  applyPlanViewPrefs();
  fillPlan();
}

void BigMap::setPlanTransparent(bool on) {
  plannerCfg.panelTransparent = on;
  savePlannerSettings(plannerCfg);
  applyPlanViewPrefs();
  fillPlan();
}

void BigMap::setPlanBgOpacity(double opacity) {
  plannerCfg.panelBgOpacity = std::clamp(opacity, 0.20, 0.95);
  plannerCfg.panelTransparent = true;
  savePlannerSettings(plannerCfg);
  applyPlanViewPrefs();
}

void BigMap::setCountUnique(bool on) {
  plannerCfg.countUniqueStreets = on;
  savePlannerSettings(plannerCfg);
  GpsTrackerConfig gcfg = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
  gcfg.countForUnique = on;
  saveGpsConfig(gcfg);
  if (host.setGpsConfig) host.setGpsConfig(gcfg);
  if (host.setCountUnique) host.setCountUnique(on);
  planStatusMsg = t(on ? "gpsNav.resumeCountBtn" : "gpsNav.countPausedBadge");
  fillPlan();
  redraw();
}

void BigMap::refreshCoverageCache() {
  ensureZoneInit();
  if (showCoverageOverlay && host.zoneCoverageOverlay && zoneSpec.valid()) {
    coverageCache = host.zoneCoverageOverlay(zoneSpec, plannerCfg.filters, plannerCfg.transport);
  } else {
    coverageCache.reset();
  }
}

void BigMap::syncGpsHomeAndBudget() {
  if (!host.setGpsHomeBudget) return;
  const bool hasHome = plannerCfg.home.hasHome;
  const double hx = hasHome ? plannerCfg.home.spot.x : 0.0;
  const double hz = hasHome ? plannerCfg.home.spot.z : 0.0;
  const double cruise = effectiveSpeedKmh(plannerCfg.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh);
  host.setGpsHomeBudget(hasHome, hx, hz, cruise, plannerCfg.tripTimeBudgetHours * 3600.0, plannerCfg.returnBufferMin * 60.0);
}

void BigMap::applyChill25Preset() {
  plannerCfg.transport = "ebike";
  plannerCfg.filters = defaultFiltersForTransport("ebike");
  plannerCfg.filters.includeTracks = true;
  plannerCfg.filters.includeCycleways = true;
  plannerCfg.ebikeSpeedKmh = 25.0;
  plannerCfg.bikeSafety.enabled = true;
  plannerCfg.rideProfile = (planTab == "zone") ? "chillFirst" : "chill";
  plannerCfg.tourByDuration = true;
  plannerCfg.tourHours = 2.5;
  plannerCfg.splitMode = "totalHours";
  plannerCfg.splitByKm = false;
  plannerCfg.totalTargetHours = 2.5;
  plannerCfg.defaultDays = 1;
  plannerCfg.tripTimeBudgetHours = 2.5;
  savePlannerSettings(plannerCfg);
  syncGpsHomeAndBudget();
  fillPlan();
  redraw();
}

void BigMap::setZoneDrawMode(bool on) {
  ensureZoneInit();
  zoneDrawMode = on;
  lassoDrawing = false;
  lassoPoints.clear();
  if (on) {
    zoneSelectMode = false;
    planBox.hidden(true);
    spot.reset();
    spotBar.hidden(true);
    if (zoneBar) {
      zoneBar.hidden(false);
      zoneBar.replaceChildren();
      zoneBar.append(el("b", "", t("zone.drawHint")));
      El cancelBtn = el("button", "btn ghost", t("realityClose"));
      cancelBtn.type("button");
      cancelBtn.onclick([this] { setZoneDrawMode(false); });
      zoneBar.append(cancelBtn);
    }
  } else {
    if (zoneBar) zoneBar.hidden(true);
    planBox.hidden(false);
    planTab = "zone";
    refreshCoverageCache();
    fillPlan();
  }
  redraw();
}

void BigMap::finishLassoZone() {
  if (lassoPoints.size() < 6) {
    setZoneDrawMode(false);
    return;
  }
  const std::vector<double> ring = simplifyPolygonRing(lassoPoints, std::max(8.0, 12.0 / std::max(0.05, scale)));
  PlanZone z;
  z.kind = "polygon";
  z.name = t("zone.shapeDraw");
  z.adminLevel = "drawn";
  z.boundarySource = "drawn";
  ZonePolygon zp;
  zp.outer = ring;
  z.polygons.push_back(std::move(zp));
  finalizePolygonZone(z);
  if (z.valid()) {
    zoneSpec = std::move(z);
    zoneInit = true;
    planStatusMsg = t("zone.drawDone");
  }
  setZoneDrawMode(false);
}

void BigMap::exportBackupNow() {
  const std::string data = exportPlannerBackupJson();
  const std::vector<uint8_t> bytes(data.begin(), data.end());
  const bool ok = plat::saveFile("drivesim-backup-" + todayYmd() + ".json", "application/json", bytes);
  planStatusMsg = t(ok ? "saved.backupExported" : "saved.backupFail");
  fillPlan();
}

void BigMap::importBackupNow() {
  const std::shared_ptr<bool> guard = alive;
  auto task = [this, guard]() -> Task<void> {
    auto picked = co_await plat::pickFile(".json,application/json");
    if (!*guard || !picked || picked->bytes.empty()) co_return;
    const std::string text(picked->bytes.begin(), picked->bytes.end());
    const BackupImportResult res = importPlannerBackupJson(text);
    if (res.ok) {
      plannerCfg = loadPlannerSettings();
      if (host.setGpsConfig) host.setGpsConfig(loadGpsConfig());
      syncGpsHomeAndBudget();
      refreshCoverageCache();
      planStatusMsg = t("saved.backupImported", {{"plans", static_cast<double>(res.plansImported)}, {"tracks", static_cast<double>(res.tracksImported)}});
    } else {
      planStatusMsg = t("saved.backupFail");
    }
    fillPlan();
    redraw();
  };
  task().detach();
}

void BigMap::fitZoneOnMap() {
  ensureZoneInit();
  std::vector<float> pts;
  if (zoneSpec.kind == "polygon" && !zoneSpec.polygons.empty()) {
    for (const ZonePolygon& poly : zoneSpec.polygons) {
      for (double v : poly.outer) pts.push_back(static_cast<float>(v));
    }
  } else {
    pts = {
        static_cast<float>(zoneSpec.minX), static_cast<float>(zoneSpec.minZ),
        static_cast<float>(zoneSpec.maxX), static_cast<float>(zoneSpec.maxZ),
    };
  }
  if (pts.size() >= 4) {
    showAll(pts);
    redraw();
  }
}

void BigMap::applyAdminBoundaryHit(const AdminBoundaryHit& hit) {
  auto toWorld = [this](double lat, double lon) -> std::pair<double, double> {
    if (host.worldFromLatLon) return host.worldFromLatLon(lat, lon);
    return latLonToWorld(lat, lon);
  };
  PlanZone z = zoneFromAdminBoundary(hit, toWorld);
  if (!z.valid()) return;
  zoneSpec = std::move(z);
  zoneInit = true;
  citySearchInput = zoneSpec.name;
  cityBoundaryStatus = t("zone.cityLoadedOsm", {
      {"name", zoneSpec.name},
      {"area", toFixed(zoneSpec.areaSqKm, 1)},
  });
  fitZoneOnMap();
  fillPlan();
  redraw();
}

Task<void> BigMap::fetchCityBoundary(std::string query, std::optional<PlaceJson> fallbackPlace) {
  const std::string trimmed = trim(query);
  if (trimmed.empty()) co_return;
  const std::shared_ptr<bool> guard = alive;
  citySearching = true;
  citySearchInput = trimmed;
  cityBoundaryStatus = t("zone.citySearching");
  fillPlan();

  std::optional<std::pair<double, double>> near;
  if (host.latLon) {
    const double refX = fallbackPlace ? fallbackPlace->x : cx;
    const double refZ = fallbackPlace ? fallbackPlace->z : cz;
    near = host.latLon(refX, refZ);
  }

  std::vector<AdminBoundaryHit> hits;
  try {
    hits = co_await searchAdminBoundaries(trimmed, near, 6, host.lang());
  } catch (...) {
    hits.clear();
  }
  if (!*guard) co_return;
  citySearching = false;
  cityCandidates = hits;

  if (!hits.empty()) {
    applyAdminBoundaryHit(hits[0]);
    co_return;
  }

  // Offline / no-polygon fallback: find matching local settlement and build clipped Voronoi boundary.
  std::optional<PlaceJson> match = fallbackPlace;
  if (!match && host.world) {
    const std::string lowQ = asciiLower(trimmed);
    for (const PlaceJson& p : host.world->json.places) {
      if (asciiLower(p.name) == lowQ) {
        match = p;
        break;
      }
    }
    if (!match) {
      for (const PlaceJson& p : host.world->json.places) {
        if (asciiLower(p.name).find(lowQ) != std::string::npos) {
          match = p;
          break;
        }
      }
    }
  }
  if (match && host.world) {
    zoneSpec = buildOfflineCityBoundary(*match, host.world->json.places);
    zoneInit = true;
    cityBoundaryStatus = t("zone.cityLoadedOffline", {
        {"name", zoneSpec.name},
        {"area", toFixed(zoneSpec.areaSqKm, 1)},
    });
    fitZoneOnMap();
  } else {
    cityBoundaryStatus = t("zone.cityNotFound");
  }
  fillPlan();
  redraw();
}

void BigMap::refreshGpsPermission() {
  gpsPermQueried = true;
  const plat::Geolocation* geo = plat::geolocation();
  if (!geo) {
    gpsPermState = "unsupported";
    if (planBox && !planBox.hidden() && planTab == "gps") fillPlan();
    return;
  }
  if (!geo->queryPermission) {
    if (host.gpsNavState && host.gpsNavState().hasFix) gpsPermState = "granted";
    else if (host.gpsNavState && host.gpsNavState().errorCode == 1) gpsPermState = "denied";
    else if (gpsPermState == "unknown") gpsPermState = "prompt";
    return;
  }
  const std::shared_ptr<bool> guard = alive;
  geo->queryPermission([this, guard](const std::string& state) {
    if (!*guard) return;
    const bool changed = (gpsPermState != state);
    gpsPermState = state;
    if (state == "granted" && host.gpsNavState && host.gpsNavState().active && host.gpsNavState().errorCode == 1 && host.retryGpsNav) {
      host.retryGpsNav();
    }
    if (changed && planBox && !planBox.hidden() && planTab == "gps") fillPlan();
  });
}

void BigMap::requestGpsPermission() {
  if (gpsPermRequesting) return;
  const plat::Geolocation* geo = plat::geolocation();
  if (!geo) {
    gpsPermState = "unsupported";
    fillPlan();
    return;
  }
  const std::shared_ptr<bool> guard = alive;
  gpsPermRequesting = true;
  fillPlan();

  auto onDone = [this, guard](const std::string& state) {
    if (!*guard) return;
    gpsPermRequesting = false;
    gpsPermQueried = true;
    gpsPermState = state;
    if (state == "granted") {
      planStatusMsg = t("gpsNav.permGranted");
      if (host.gpsNavState && host.gpsNavState().active && host.retryGpsNav) {
        host.retryGpsNav();
      }
    } else if (state == "denied") {
      planStatusMsg = t("gpsNav.permDeniedHint");
    }
    if (planBox && !planBox.hidden() && planTab == "gps") fillPlan();
  };

  if (geo->requestPermission) {
    geo->requestPermission(onDone);
    return;
  }
  if (geo->getCurrentPosition) {
    plat::GeoOptions opt;
    opt.enableHighAccuracy = true;
    opt.timeout = 15000.0;
    opt.maximumAge = 60000.0;
    geo->getCurrentPosition(
        [onDone](const plat::GeoPosition&) { onDone("granted"); },
        [onDone](const plat::GeoError& e) { onDone(e.code == 1 ? "denied" : "prompt"); },
        opt);
    return;
  }
  onDone("unsupported");
}

void BigMap::fillPlanTabs(const dom::El& box) {
  El tabs = el("div", "bm-plan-tabs");
  tabs.setAttribute("role", "tablist");
  const bool gpsActive = host.gpsNavState && host.gpsNavState().active;
  const std::pair<const char*, const char*> TABS[5] = {
      {"route", "planTab.route"},
      {"zone", "planTab.zone"},
      {"saved", "planTab.saved"},
      {"gps", "planTab.gps"},
      {"settings", "planTab.settings"},
  };
  for (const auto& [id, key] : TABS) {
    const std::string tabId = id;
    std::string cls = "bm-plan-tab";
    if (planTab == tabId) cls += " on";
    if (tabId == "gps" && gpsActive) cls += " gps-live";
    El b = el("button", cls, (tabId == "gps" && gpsActive ? "● " : "") + t(key));
    b.type("button");
    b.setAttribute("role", "tab");
    b.setAttribute("aria-selected", planTab == tabId ? "true" : "false");
    b.onclick([this, tabId] {
      planTab = tabId;
      planStatusMsg.clear();
      if (tabId == "gps") gpsPermQueried = false;
      if (tabId != "zone" && zoneSelectMode) setZoneSelectMode(false);
      fillPlan();
      redraw();
    });
    tabs.append(b);
  }
  box.append(tabs);
}

void BigMap::saveCurrentRouteAsPlan() {
  if (stops.empty() && !tour) return;
  SavedPlan p;
  p.id = makeLocalPlanId();
  p.createdIso = nowIsoStr();
  p.scheduledDate = saveDateInput;
  p.transport = plannerCfg.transport;
  p.bikeSafety = plannerCfg.bikeSafety;
  p.filters = plannerCfg.filters;
  p.roundTrip = stops.empty();
  const BigMapHost::Car c = host.car();
  p.start.x = c.x;
  p.start.z = c.z;
  p.start.yaw = c.yaw;
  p.start.kind = "street";
  p.stops = stops;

  if (tour) {
    p.kind = "tour";
    p.title = !saveTitleInput.empty() ? saveTitleInput : (t("tourTitle") + " " + fmtShortKm(tour->plan.metres));
    DayPlan d;
    d.dayIndex = 0;
    d.title = p.title;
    d.scheduledDate = saveDateInput;
    d.ways = tour->plan.ways;
    d.line.assign(tour->line.begin(), tour->line.end());
    d.metres = tour->plan.metres;
    d.fresh = tour->plan.fresh;
    d.again = tour->plan.again;
    d.uniqueStreets = tour->plan.uniqueStreets > 0 ? tour->plan.uniqueStreets : tour->plan.uniqueEdges;
    d.estSeconds = tour->plan.estSeconds;
    d.riskScore = tour->plan.riskScore;
    d.majorCrossings = tour->plan.majorCrossings;
    p.days.push_back(std::move(d));
    p.totalZoneM = tour->plan.metres;
    p.coveredZoneM = tour->plan.fresh;
  } else {
    p.kind = "stops";
    std::string autoName;
    for (size_t i = 0; i < stops.size(); ++i) {
      if (i > 0) autoName += " → ";
      autoName += !stops[i].name.empty() ? stops[i].name : ("Stop " + std::to_string(i + 1));
    }
    p.title = !saveTitleInput.empty() ? saveTitleInput : autoName;
    DayPlan d;
    d.dayIndex = 0;
    d.title = p.title;
    d.scheduledDate = saveDateInput;
    d.line.push_back(c.x);
    d.line.push_back(c.z);
    double total = 0;
    double px = c.x, pz = c.z;
    for (const SpawnJson& s : stops) {
      total += std::hypot(s.x - px, s.z - pz);
      d.line.push_back(s.x);
      d.line.push_back(s.z);
      px = s.x;
      pz = s.z;
    }
    d.metres = total;
    d.fresh = total;
    d.estSeconds = total / std::max(1.0, nominalSpeedMs(p.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh));
    p.days.push_back(std::move(d));
    p.totalZoneM = total;
    p.coveredZoneM = total;
  }
  saveSavedPlan(p);
  previewPlan = p;
  previewDayIndex = 0;
  planStatusMsg = t("saved.savedOk", {{"name", p.title}});
  fillPlan();
  redraw();
}

void BigMap::exportCurrentRouteGpx() {
  if (!host.latLon) return;
  GpxDocument doc;
  doc.name = !saveTitleInput.empty() ? saveTitleInput : t("planTitle");
  doc.timeMs = plat::dateMs();
  if (tour) {
    GpxTrack trk;
    trk.name = doc.name;
    trk.type = plannerCfg.transport;
    trk.points = gpxPointsFromWorldLine(tour->line, host.latLon);
    doc.tracks.push_back(std::move(trk));
  } else if (!stops.empty()) {
    const BigMapHost::Car c = host.car();
    std::vector<double> line = {c.x, c.z};
    for (size_t i = 0; i < stops.size(); ++i) {
      const auto [lat, lon] = host.latLon(stops[i].x, stops[i].z);
      GpxWaypoint w;
      w.lat = lat;
      w.lon = lon;
      w.name = !stops[i].name.empty() ? stops[i].name : ("Stop " + std::to_string(i + 1));
      doc.waypoints.push_back(std::move(w));
      line.push_back(stops[i].x);
      line.push_back(stops[i].z);
    }
    GpxTrack trk;
    trk.name = doc.name;
    trk.type = plannerCfg.transport;
    trk.points = gpxPointsFromWorldLine(line, host.latLon);
    doc.tracks.push_back(std::move(trk));
  } else {
    return;
  }
  const bool ok = exportGpxFile(doc.name, doc, false);
  planStatusMsg = t(ok ? "saved.gpxOk" : "saved.gpxFail");
  fillPlan();
}

void BigMap::startGpsForLine(
    const std::vector<double>& line,
    const std::string& transport,
    const std::string& title,
    const std::string& planId,
    int dayIndex) {
  if (!host.startGpsNav) return;
  host.startGpsNav(line, transport, title, planId, dayIndex);
  planTab = "gps";
  if (line.size() >= 4) showAll(toFloatLine(line));
  fillPlan();
  redraw();
}

// -----------------------------------------------------------------------------
// Tab 2: Zone Analysis & Multi-Day Unique-Street Campaign Planner
// -----------------------------------------------------------------------------

void BigMap::fillPlanZone(const dom::El& body, const dom::El& go) {
  ensureZoneInit();
  const std::string lang = host.lang();

  // Transport selector row
  El secTrans = el("div", "bm-sec");
  secTrans.append(el("b", "", t("planTransport.title")));
  El tRow = el("div", "bm-tour-presets");
  for (const auto& [mode, key] : TRANSPORTS) {
    const std::string m = mode;
    El chip = el("button", plannerCfg.transport == m ? "bm-chip on" : "bm-chip", t(key));
    chip.type("button");
    chip.onclick([this, m] {
      plannerCfg.transport = m;
      plannerCfg.filters = defaultFiltersForTransport(m);
      savePlannerSettings(plannerCfg);
      fillPlan();
      redraw();
    });
    tRow.append(chip);
  }
  secTrans.append(tRow);
  if (plannerCfg.transport == "ebike") {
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
    El spdField = el("label", "bm-field");
    spdField.append(el("span", "", t("planSpeed.ebike")));
    El spdIn = el("input");
    spdIn.type("number");
    spdIn.set("min", "12");
    spdIn.set("max", "55");
    spdIn.set("step", "1");
    spdIn.value(toFixed(plannerCfg.ebikeSpeedKmh, 0));
    spdIn.onchange([this, spdIn] {
      const double v = jsNumber(spdIn.value());
      plannerCfg.ebikeSpeedKmh = std::clamp(std::isfinite(v) && v > 0 ? v : 28.0, 12.0, 55.0);
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    spdField.append(spdIn, el("span", "", "km/h"));
    secTrans.append(spdChips, spdField);
  }
  if (plannerCfg.transport == "bicycle" || plannerCfg.transport == "ebike") {
    El bikeRow = el("div", "bm-row");
    El bikeLbl = el("label", "bm-check");
    El bikeChk = el("input");
    bikeChk.type("checkbox");
    bikeChk.checked(plannerCfg.bikeSafety.enabled);
    bikeChk.onchange([this, bikeChk] {
      plannerCfg.bikeSafety.enabled = bikeChk.checked();
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    bikeLbl.append(bikeChk, el("span", "", t("bikeSafe.enable")));
    El tuneBtn = el("button", "btn ghost", t("planTab.settings"));
    tuneBtn.type("button");
    tuneBtn.onclick([this] {
      planTab = "settings";
      fillPlan();
    });
    bikeRow.append(bikeLbl, tuneBtn);
    secTrans.append(bikeRow);
  }
  // 3.0.5: Ride style (Normal / Chill / Chill-first) + Elevation mode (Any / Min / Max hills) + Chill 2.5h preset
  {
    El profRow = el("div", "bm-tour-presets");
    for (const auto& [pId, pKey] : std::array<std::pair<const char*, const char*>, 3>{
             {{"normal", "planProfile.normal"}, {"chill", "planProfile.chill"}, {"chillFirst", "planProfile.chillFirst"}}}) {
      const std::string pm = pId;
      El ch = el("button", plannerCfg.rideProfile == pm ? "bm-chip on" : "bm-chip", t(pKey));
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
    secTrans.append(profRow);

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
    secTrans.append(hillRow);
  }

  // Zone definition section: shape (circle / box / city boundary / freehand drawn polygon)
  El secZone = el("div", "bm-sec");
  secZone.append(el("b", "", t("zone.title")));
  El shapeRow = el("div", "bm-row");
  for (const auto& [kind, key] : std::array<std::pair<const char*, const char*>, 3>{
           {{"circle", "zone.shapeCircle"}, {"box", "zone.shapeBox"}, {"polygon", "zone.shapeCity"}}}) {
    const std::string k = kind;
    const bool active = zoneSpec.kind == k && !(k == "polygon" && zoneSpec.boundarySource == "drawn");
    El b = el("button", active ? "bm-chip on" : "bm-chip", t(key));
    b.type("button");
    b.onclick([this, k] {
      zoneSpec.kind = k;
      if (k == "polygon" && zoneSpec.boundarySource == "drawn") zoneSpec.boundarySource.clear();
      if (k == "box" && (zoneSpec.maxX <= zoneSpec.minX + 100.0)) {
        const double r = std::max(500.0, zoneSpec.radiusM);
        zoneSpec.minX = zoneSpec.cx - r;
        zoneSpec.maxX = zoneSpec.cx + r;
        zoneSpec.minZ = zoneSpec.cz - r;
        zoneSpec.maxZ = zoneSpec.cz + r;
      } else if (k == "circle") {
        zoneSpec.cx = 0.5 * (zoneSpec.minX + zoneSpec.maxX);
        zoneSpec.cz = 0.5 * (zoneSpec.minZ + zoneSpec.maxZ);
        zoneSpec.radiusM = std::max(300.0, 0.25 * ((zoneSpec.maxX - zoneSpec.minX) + (zoneSpec.maxZ - zoneSpec.minZ)));
      } else if (k == "polygon" && zoneSpec.polygons.empty() && host.world && !host.world->json.places.empty()) {
        // Pre-fill search with the map's primary town/city name when entering City Boundary mode
        if (citySearchInput.empty()) {
          const PlaceJson* best = nullptr;
          for (const PlaceJson& p : host.world->json.places) {
            if (p.name.empty()) continue;
            if (!best || MapOverview::placeRank(p.kind) > MapOverview::placeRank(best->kind)) best = &p;
          }
          if (best) citySearchInput = best->name;
        }
      }
      refreshCoverageCache();
      fillPlan();
      redraw();
    });
    shapeRow.append(b);
  }
  El drawPolyBtn = el("button", (zoneSpec.kind == "polygon" && zoneSpec.boundarySource == "drawn") ? "bm-chip on bm-draw-poly-btn" : "bm-chip bm-draw-poly-btn", "✏️ " + t("zone.shapeDraw"));
  drawPolyBtn.type("button");
  drawPolyBtn.onclick([this] { setZoneDrawMode(true); });
  shapeRow.append(drawPolyBtn);
  if (zoneSpec.kind != "polygon") {
    El drawZoneBtn = el("button", "btn ghost", t("zone.pickOnMap"));
    drawZoneBtn.type("button");
    drawZoneBtn.onclick([this] { setZoneSelectMode(true); });
    shapeRow.append(drawZoneBtn);
  } else if (zoneSpec.valid()) {
    El fitBtn = el("button", "btn ghost", t("zone.fitCityOnMap"));
    fitBtn.type("button");
    fitBtn.onclick([this] {
      if (planExpanded) {
        planExpanded = false;
        planBox.removeClass("bm-expanded");
      }
      fitZoneOnMap();
      fillPlan();
    });
    shapeRow.append(fitBtn);
  }
  secZone.append(shapeRow);

  // 3.0.4: Administrative city / municipality boundary search + local town quick-picks
  if (zoneSpec.kind == "polygon") {
    El searchRow = el("div", "bm-field");
    El cityIn = el("input");
    cityIn.type("text");
    cityIn.set("placeholder", t("zone.cityPlaceholder"));
    cityIn.value(citySearchInput);
    cityIn.on("input", [this, cityIn](dom::Event&) { citySearchInput = cityIn.value(); });
    cityIn.on("keydown", [this, cityIn](dom::Event& e) {
      if (e.key == "Enter" || e.code == "Enter") {
        e.preventDefault();
        fetchCityBoundary(cityIn.value(), std::nullopt).detach();
      }
    });
    El findBtn = el("button", "btn", citySearching ? t("zone.citySearching") : t("zone.findCityBtn"));
    findBtn.type("button");
    findBtn.disabled(citySearching);
    findBtn.onclick([this, cityIn] { fetchCityBoundary(cityIn.value(), std::nullopt).detach(); });
    searchRow.append(cityIn, findBtn);
    secZone.append(searchRow);

    // Quick-pick cities / towns / districts present on the loaded map
    if (host.world && !host.world->json.places.empty()) {
      std::vector<const PlaceJson*> sorted;
      for (const PlaceJson& p : host.world->json.places) {
        if (!p.name.empty()) sorted.push_back(&p);
      }
      std::stable_sort(sorted.begin(), sorted.end(), [](const PlaceJson* a, const PlaceJson* b) {
        return MapOverview::placeRank(a->kind) > MapOverview::placeRank(b->kind);
      });
      El pField = el("label", "bm-field");
      pField.append(el("span", "", t("zone.cityFromMap")));
      El sel = el("select");
      El ph = el("option", "", t("zone.chooseCityOption"));
      ph.value("");
      sel.append(ph);
      for (size_t i = 0; i < sorted.size() && i < 80; ++i) {
        El op = el("option", "", sorted[i]->name);
        op.value(std::to_string(i));
        if (zoneSpec.name == sorted[i]->name) op.set("selected", true);
        sel.append(op);
      }
      sel.onchange([this, sel, sorted] {
        const std::string v = sel.value();
        if (v.empty()) return;
        const size_t idx = static_cast<size_t>(std::max(0, std::atoi(v.c_str())));
        if (idx < sorted.size()) {
          PlaceJson copy = *sorted[idx];
          fetchCityBoundary(copy.name, copy).detach();
        }
      });
      pField.append(sel);
      secZone.append(pField);
    }

    // Multiple Nominatim candidates (lets user pick municipality vs city vs district)
    if (cityCandidates.size() > 1) {
      El candList = el("div", "bm-city-list");
      for (size_t i = 0; i < cityCandidates.size() && i < 5; ++i) {
        const AdminBoundaryHit hit = cityCandidates[i];
        const std::string lbl = hit.name + " (" + hit.adminType + ")" +
                                (!hit.displayName.empty() && hit.displayName != hit.name ? (" · " + hit.displayName) : "");
        El cb = el("button", zoneSpec.name == hit.name && zoneSpec.adminLevel == hit.adminType ? "bm-city-hit on" : "bm-city-hit", lbl);
        cb.type("button");
        cb.onclick([this, hit] { applyAdminBoundaryHit(hit); });
        candList.append(cb);
      }
      secZone.append(candList);
    }

    if (zoneSpec.valid()) {
      size_t ptsCount = 0;
      for (const ZonePolygon& zp : zoneSpec.polygons) ptsCount += zp.outer.size() / 2;
      El info = el("div", "bm-city-info");
      info.append(
          el("b", "", zoneSpec.name + (zoneSpec.adminLevel.empty() ? "" : (" (" + zoneSpec.adminLevel + ")"))),
          el("small", "",
             toFixed(zoneSpec.areaSqKm, 1) + " km² · " +
                 std::to_string(zoneSpec.polygons.size()) + " poly · " +
                 std::to_string(ptsCount) + " pts · " +
                 (zoneSpec.boundarySource == "osm" ? "OSM" : t("zone.citySourceOffline"))));
      secZone.append(info);
    }
    if (!cityBoundaryStatus.empty()) {
      secZone.append(el("small", "bm-result", cityBoundaryStatus));
    }
  } else if (host.world && !host.world->json.places.empty()) {
    // Place / settlement picker + radius (circle / box modes)
    El pField = el("label", "bm-field");
    pField.append(el("span", "", t("zone.place")));
    El sel = el("select");
    El curOpt = el("option", "", t("zone.currentCenter"));
    curOpt.value("__center__");
    sel.append(curOpt);
    std::vector<const PlaceJson*> sorted;
    for (const PlaceJson& p : host.world->json.places) {
      if (!p.name.empty()) sorted.push_back(&p);
    }
    std::stable_sort(sorted.begin(), sorted.end(), [](const PlaceJson* a, const PlaceJson* b) {
      return MapOverview::placeRank(a->kind) > MapOverview::placeRank(b->kind);
    });
    for (size_t i = 0; i < sorted.size() && i < 80; ++i) {
      El op = el("option", "", sorted[i]->name);
      op.value(std::to_string(i));
      if (zoneSpec.name == sorted[i]->name) op.set("selected", true);
      sel.append(op);
    }
    sel.onchange([this, sel, sorted] {
      const std::string v = sel.value();
      if (v == "__center__") {
        zoneSpec.cx = cx;
        zoneSpec.cz = cz;
        zoneSpec.name = "";
      } else {
        const size_t idx = static_cast<size_t>(std::max(0, std::atoi(v.c_str())));
        if (idx < sorted.size()) {
          zoneSpec.cx = sorted[idx]->x;
          zoneSpec.cz = sorted[idx]->z;
          zoneSpec.name = sorted[idx]->name;
          cx = zoneSpec.cx;
          cz = zoneSpec.cz;
        }
      }
      const double r = std::max(300.0, zoneSpec.radiusM);
      zoneSpec.minX = zoneSpec.cx - r;
      zoneSpec.maxX = zoneSpec.cx + r;
      zoneSpec.minZ = zoneSpec.cz - r;
      zoneSpec.maxZ = zoneSpec.cz + r;
      fillPlan();
      redraw();
    });
    pField.append(sel);
    secZone.append(pField);
  }

  if (zoneSpec.kind == "circle") {
    El rField = el("label", "bm-field");
    rField.append(el("span", "", t("zone.radiusKm")));
    El rIn = el("input");
    rIn.type("number");
    rIn.set("min", "0.2");
    rIn.set("max", "50");
    rIn.set("step", "0.5");
    rIn.value(toFixed(zoneSpec.radiusM * 0.001, 1));
    rIn.onchange([this, rIn] {
      const double km = std::clamp(jsNumber(rIn.value()), 0.2, 50.0);
      zoneSpec.radiusM = km * 1000.0;
      zoneSpec.minX = zoneSpec.cx - zoneSpec.radiusM;
      zoneSpec.maxX = zoneSpec.cx + zoneSpec.radiusM;
      zoneSpec.minZ = zoneSpec.cz - zoneSpec.radiusM;
      zoneSpec.maxZ = zoneSpec.cz + zoneSpec.radiusM;
      fillPlan();
      redraw();
    });
    rField.append(rIn, el("span", "", "km"));
    secZone.append(rField);

    El rChips = el("div", "bm-tour-presets");
    for (const double rKm : {0.5, 1.0, 2.0, 5.0, 10.0, 20.0}) {
      El ch = el("button", std::fabs(zoneSpec.radiusM * 0.001 - rKm) < 0.15 ? "bm-chip on" : "bm-chip",
                 (rKm < 1.0 ? "0.5" : std::to_string(static_cast<int>(rKm))) + " km");
      ch.type("button");
      ch.onclick([this, rKm] {
        zoneSpec.radiusM = rKm * 1000.0;
        zoneSpec.minX = zoneSpec.cx - zoneSpec.radiusM;
        zoneSpec.maxX = zoneSpec.cx + zoneSpec.radiusM;
        zoneSpec.minZ = zoneSpec.cz - zoneSpec.radiusM;
        zoneSpec.maxZ = zoneSpec.cz + zoneSpec.radiusM;
        fillPlan();
        redraw();
      });
      rChips.append(ch);
    }
    secZone.append(rChips);
  }

  // Live Road-km Breakdown card
  El secStats = el("div", "bm-sec");
  secStats.append(el("b", "", t("zone.roadStats")));
  const ZoneRoadStats st = host.analyzeZone
                               ? host.analyzeZone(zoneSpec, plannerCfg.filters, plannerCfg.transport)
                               : ZoneRoadStats{};
  // 3.0.5: Live city/zone coverage progress bar + Fog-of-War map overlay toggle
  if (st.totalM > 10.0) {
    const double covPct = std::clamp(100.0 * st.coveredM / st.totalM, 0.0, 100.0);
    El progWrap = el("div", "bm-city-progress");
    El pHead = el("div", "bm-city-progress-head");
    pHead.append(
        el("b", "", !zoneSpec.name.empty() ? zoneSpec.name : t("zone.title")),
        el("small", "", t("zone.cityProgress", {{"pct", toFixed(covPct, 1)}, {"done", fmtKm(st.coveredM, lang)}, {"total", fmtKm(st.totalM, lang)}})));
    El pBar = el("div", "bm-progress");
    El pFill = el("i");
    pFill.style("width", toFixed(covPct, 1) + "%");
    pBar.append(pFill);
    progWrap.append(pHead, pBar);
    secStats.append(progWrap);
  }
  {
    El covRow = el("div", "bm-row");
    El covBtn = el("button", showCoverageOverlay ? "btn bm-coverage-btn" : "btn ghost bm-coverage-btn",
                   "🗺 " + t(showCoverageOverlay ? "zone.hideCoverage" : "zone.showCoverage"));
    covBtn.type("button");
    covBtn.onclick([this] {
      showCoverageOverlay = !showCoverageOverlay;
      refreshCoverageCache();
      fillPlan();
      redraw();
    });
    covRow.append(covBtn);
    secStats.append(covRow);
  }
  El grid = el("div", "bm-zone-stats");
  const auto addStat = [&](const std::string& val, const std::string& lbl) {
    El p = el("div", "bm-stat-pill");
    p.append(el("b", "", val), el("small", "", lbl));
    grid.append(p);
  };
  addStat(fmtKm(st.totalM, lang), t("zone.statTotal"));
  addStat(fmtKm(st.remainingM, lang), t("zone.statRemaining"));
  if (st.coveredM > 10.0) addStat(fmtKm(st.coveredM, lang), t("zone.statCovered"));
  if (st.mainM > 10.0) addStat(fmtKm(st.mainM, lang), t("zone.catMain"));
  if (st.residentialM > 10.0) addStat(fmtKm(st.residentialM, lang), t("zone.catResidential"));
  if (st.cyclewayM > 10.0) addStat(fmtKm(st.cyclewayM, lang), t("zone.catCycleways"));
  if (st.footpathM > 10.0 || st.trackM > 10.0) addStat(fmtKm(st.footpathM + st.trackM, lang), t("zone.catFootTracks"));
  if (st.motorwayM + st.expressM > 10.0) addStat(fmtKm(st.motorwayM + st.expressM, lang), t("zone.catMotorway"));
  if (st.tramM > 10.0) addStat(fmtKm(st.tramM, lang), t("zone.catTram"));
  secStats.append(grid);

  // Category inclusion filter checkboxes
  El filtDet = el("details", "bm-tours");
  if (planExpanded) filtDet.set("open", true);
  filtDet.append(el("summary", "", t("zone.filters")));
  El filtBox = el("div", "bm-wishes");
  const auto addFilter = [&](bool ZoneFilters::* field, const std::string& label) {
    El l = el("label", "bm-check");
    El cb = el("input");
    cb.type("checkbox");
    cb.checked(plannerCfg.filters.*field);
    cb.onchange([this, field, cb] {
      plannerCfg.filters.*field = cb.checked();
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    l.append(cb, el("span", "", label));
    filtBox.append(l);
  };
  addFilter(&ZoneFilters::includeMotorway, t("zone.catMotorway"));
  addFilter(&ZoneFilters::includeExpress, t("zone.catExpress"));
  addFilter(&ZoneFilters::includeMain, t("zone.catMain"));
  addFilter(&ZoneFilters::includeResidential, t("zone.catResidential"));
  addFilter(&ZoneFilters::includeCycleways, t("zone.catCycleways"));
  addFilter(&ZoneFilters::includeFootpaths, t("zone.catFootpaths"));
  addFilter(&ZoneFilters::includeService, t("zone.catService"));
  addFilter(&ZoneFilters::includeTracks, t("zone.catTracks"));
  addFilter(&ZoneFilters::excludeAlreadyDriven, t("zone.excludeDriven"));
  filtDet.append(filtBox);
  secStats.append(filtDet);

  // 3.0.5: Blacklisted areas / streets to avoid during planning
  {
    El avRow = el("div", "bm-row");
    avRow.append(el("small", "", "🚫 " + t("avoid.title") + " (" + std::to_string(plannerCfg.avoidAreas.size()) + ")"));
    El addAvBtn = el("button", "btn ghost bm-avoid-add-btn", t("avoid.addBtn"));
    addAvBtn.type("button");
    addAvBtn.onclick([this] {
      mapPickPurpose = "addAvoidArea";
      planBox.hidden(true);
      note(t("avoid.tapHint"));
    });
    avRow.append(addAvBtn);
    secStats.append(avRow);
    if (!plannerCfg.avoidAreas.empty()) {
      El avList = el("div", "bm-tour-presets");
      for (size_t ai = 0; ai < plannerCfg.avoidAreas.size(); ++ai) {
        const AvoidSpot& sp = plannerCfg.avoidAreas[ai];
        El chip = el("button", "bm-chip", "🚫 " + (!sp.name.empty() ? sp.name : t("avoid.defaultName")) + " ✕");
        chip.type("button");
        chip.onclick([this, ai] {
          if (ai < plannerCfg.avoidAreas.size()) {
            plannerCfg.avoidAreas.erase(plannerCfg.avoidAreas.begin() + static_cast<long>(ai));
            savePlannerSettings(plannerCfg);
            fillPlan();
            redraw();
          }
        });
        avList.append(chip);
      }
      secStats.append(avList);
    }
  }

  // Departure point + multi-day split configuration
  El secSplit = el("div", "bm-sec");
  secSplit.append(el("b", "", t("zone.multiDayTitle")));

  El startRow = el("div", "bm-row");
  const std::string startDesc = zoneStartSpot
                                    ? (!zoneStartSpot->name.empty() ? zoneStartSpot->name : t("zone.customStart"))
                                    : t("zone.startAtCar");
  startRow.append(el("small", "", t("zone.startPoint") + ": " + startDesc));
  El pickStartBtn = el("button", "btn ghost", t("zone.pickStart"));
  pickStartBtn.type("button");
  pickStartBtn.onclick([this] {
    mapPickPurpose = "zoneStart";
    planBox.hidden(true);
    note(t("zone.tapMapForStart"));
  });
  El resetStartBtn = el("button", "btn ghost", t("zone.startAtCar"));
  resetStartBtn.type("button");
  resetStartBtn.onclick([this] {
    zoneStartSpot.reset();
    fillPlan();
  });
  startRow.append(pickStartBtn, resetStartBtn);
  secSplit.append(startRow);

  const std::string curSplit = !plannerCfg.splitMode.empty()
                                   ? plannerCfg.splitMode
                                   : (plannerCfg.splitByKm ? std::string("kmPerDay") : std::string("days"));
  El splitModeRow = el("div", "bm-tour-presets");
  for (const auto& [sId, sKey] : std::array<std::pair<const char*, const char*>, 4>{
           {{"days", "zone.splitByDays"},
            {"kmPerDay", "zone.splitByKm"},
            {"hoursPerDay", "zone.splitByHoursDay"},
            {"totalHours", "zone.splitByTotalHours"}}}) {
    const std::string sm = sId;
    El ch = el("button", curSplit == sm ? "bm-chip on" : "bm-chip", t(sKey));
    ch.type("button");
    ch.onclick([this, sm] {
      plannerCfg.splitMode = sm;
      plannerCfg.splitByKm = (sm == "kmPerDay");
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    splitModeRow.append(ch);
  }
  secSplit.append(splitModeRow);

  const double effKmh = effectiveSpeedKmh(plannerCfg.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh);
  if (curSplit == "days") {
    El dField = el("label", "bm-field");
    dField.append(el("span", "", t("zone.numDays")));
    El dIn = el("input");
    dIn.type("number");
    dIn.set("min", "1");
    dIn.set("max", "30");
    dIn.value(std::to_string(plannerCfg.defaultDays));
    dIn.onchange([this, dIn] {
      plannerCfg.defaultDays = std::clamp(static_cast<int>(jsRound(jsNumber(dIn.value()))), 1, 30);
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    dField.append(dIn);
    secSplit.append(dField);
  } else if (curSplit == "kmPerDay") {
    El kField = el("label", "bm-field");
    kField.append(el("span", "", t("zone.kmPerDay")));
    El kIn = el("input");
    kIn.type("number");
    kIn.set("min", "2");
    kIn.set("max", "200");
    kIn.set("step", "1");
    kIn.value(toFixed(plannerCfg.targetKmPerDay, 0));
    kIn.onchange([this, kIn] {
      plannerCfg.targetKmPerDay = std::clamp(jsNumber(kIn.value()), 2.0, 200.0);
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    kField.append(kIn, el("span", "", "km"));
    secSplit.append(kField);
  } else if (curSplit == "hoursPerDay") {
    El hChips = el("div", "bm-tour-presets");
    for (const double ph : {1.0, 1.5, 2.0, 2.5, 3.0, 4.0}) {
      El ch = el("button", std::fabs(plannerCfg.targetHoursPerDay - ph) < 0.06 ? "bm-chip on" : "bm-chip", fmtHoursShort(ph) + " h");
      ch.type("button");
      ch.onclick([this, ph] {
        plannerCfg.targetHoursPerDay = ph;
        savePlannerSettings(plannerCfg);
        fillPlan();
      });
      hChips.append(ch);
    }
    El hField = el("label", "bm-field");
    hField.append(el("span", "", t("zone.hoursPerDay")));
    El hIn = el("input");
    hIn.type("number");
    hIn.set("min", "0.25");
    hIn.set("max", "16");
    hIn.set("step", "0.25");
    hIn.set("inputMode", "decimal");
    hIn.value(fmtHoursShort(plannerCfg.targetHoursPerDay));
    hIn.onchange([this, hIn] {
      const double v = jsNumber(hIn.value());
      plannerCfg.targetHoursPerDay = std::clamp(std::isfinite(v) && v > 0 ? v : 2.5, 0.25, 16.0);
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    hField.append(hIn, el("span", "", "h"));
    const double dayM = durationHoursToTargetMetres(
        plannerCfg.targetHoursPerDay, plannerCfg.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh);
    secSplit.append(hChips, hField,
                    el("small", "bm-result",
                       t("tourDurationEst", {{"km", fmtKm(dayM, lang)}, {"speed", toFixed(effKmh, 0)}})));
  } else {
    // totalHours: fixed total time budget (e.g. 2.5 h in total on a brisk e-bike across 1 or N days)
    El hChips = el("div", "bm-tour-presets");
    for (const double ph : {1.0, 1.5, 2.0, 2.5, 3.0, 4.0, 6.0}) {
      El ch = el("button", std::fabs(plannerCfg.totalTargetHours - ph) < 0.06 ? "bm-chip on" : "bm-chip", fmtHoursShort(ph) + " h");
      ch.type("button");
      ch.onclick([this, ph] {
        plannerCfg.totalTargetHours = ph;
        savePlannerSettings(plannerCfg);
        fillPlan();
      });
      hChips.append(ch);
    }
    El hField = el("label", "bm-field");
    hField.append(el("span", "", t("zone.totalHours")));
    El hIn = el("input");
    hIn.type("number");
    hIn.set("min", "0.25");
    hIn.set("max", "100");
    hIn.set("step", "0.25");
    hIn.set("inputMode", "decimal");
    hIn.value(fmtHoursShort(plannerCfg.totalTargetHours));
    hIn.onchange([this, hIn] {
      const double v = jsNumber(hIn.value());
      plannerCfg.totalTargetHours = std::clamp(std::isfinite(v) && v > 0 ? v : 2.5, 0.25, 100.0);
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    hField.append(hIn, el("span", "", "h"));

    El dField = el("label", "bm-field");
    dField.append(el("span", "", t("zone.numDays")));
    El dIn = el("input");
    dIn.type("number");
    dIn.set("min", "1");
    dIn.set("max", "30");
    dIn.value(std::to_string(plannerCfg.defaultDays));
    dIn.onchange([this, dIn] {
      plannerCfg.defaultDays = std::clamp(static_cast<int>(jsRound(jsNumber(dIn.value()))), 1, 30);
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    dField.append(dIn);

    const double totM = durationHoursToTargetMetres(
        plannerCfg.totalTargetHours, plannerCfg.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh);
    secSplit.append(hChips, hField, dField,
                    el("small", "bm-result",
                       t("tourDurationEst", {{"km", fmtKm(totM, lang)}, {"speed", toFixed(effKmh, 0)}})));
  }

  El rtLbl = el("label", "bm-check");
  El rtChk = el("input");
  rtChk.type("checkbox");
  rtChk.checked(plannerCfg.roundTrip);
  rtChk.onchange([this, rtChk] {
    plannerCfg.roundTrip = rtChk.checked();
    savePlannerSettings(plannerCfg);
  });
  rtLbl.append(rtChk, el("span", "", t("zone.roundTrip")));
  secSplit.append(rtLbl);

  El titleField = el("label", "bm-field");
  titleField.append(el("span", "", t("saved.planName")));
  El tIn = el("input");
  tIn.type("text");
  tIn.set("placeholder", zoneSpec.name.empty() ? t("zone.defaultTitle") : zoneSpec.name);
  tIn.value(zoneTitleInput);
  tIn.on("input", [this, tIn](dom::Event&) { zoneTitleInput = tIn.value(); });
  titleField.append(tIn);
  secSplit.append(titleField);

  El dateField = el("label", "bm-field");
  dateField.append(el("span", "", t("saved.startDate")));
  El dateIn = el("input");
  dateIn.type("date");
  dateIn.value(zoneDateInput);
  dateIn.onchange([this, dateIn] { zoneDateInput = dateIn.value(); });
  dateField.append(dateIn);
  secSplit.append(dateField);

  El statusBox = el("div", "bm-tour-status");
  if (!planStatusMsg.empty()) statusBox.append(el("small", "bm-result", planStatusMsg));
  secSplit.append(statusBox);

  // Two-column responsive container when expanded fullscreen
  El cols = el("div", "bm-plan-cols");
  El colA = el("div");
  colA.style("display", "grid");
  colA.style("gap", "8px");
  colA.append(secTrans, secZone);
  El colB = el("div");
  colB.style("display", "grid");
  colB.style("gap", "8px");
  colB.append(secStats, secSplit);
  cols.append(colA, colB);
  body.append(cols);

  // Generated zone preview cards (both single-day and multi-day zone campaigns)
  if (previewPlan && (previewPlan->kind == "multiday" || previewPlan->zone.has_value()) && !previewPlan->days.empty()) {
    El secPrev = el("div", "bm-sec");
    double totM = 0, totFresh = 0, totSec = 0;
    for (const DayPlan& d : previewPlan->days) {
      totM += d.metres;
      totFresh += d.fresh;
      totSec += d.estSeconds;
    }
    const double uniqPct = totM > 0 ? std::round(100.0 * totFresh / totM) : 0.0;
    secPrev.append(el("b", "", previewPlan->title + " (" + std::to_string(previewPlan->days.size()) + " " + t("zone.daysUnit") + ")"),
                   el("small", "bm-result",
                      fmtKm(totM, lang) + " · " + fmtDuration(totSec) + " · " + std::to_string(static_cast<int>(uniqPct)) + "% " + t("zone.unique")));
    El allChip = el("button", previewDayIndex < 0 ? "bm-chip on" : "bm-chip", t("zone.showAllDays"));
    allChip.type("button");
    allChip.onclick([this] {
      previewDayIndex = -1;
      fillPlan();
      redraw();
    });
    El prevActs = el("div", "bm-row");
    prevActs.append(allChip);
    El saveBtn = el("button", "btn", t("saved.saveCampaign"));
    saveBtn.type("button");
    saveBtn.onclick([this] {
      if (!previewPlan) return;
      saveSavedPlan(*previewPlan);
      planStatusMsg = t("saved.savedOk", {{"name", previewPlan->title}});
      fillPlan();
    });
    El gpxBtn = el("button", "btn ghost", t("saved.exportGpx"));
    gpxBtn.type("button");
    gpxBtn.onclick([this] {
      if (!previewPlan || !host.latLon) return;
      const bool ok = exportGpxFile(previewPlan->title, savedPlanToGpx(*previewPlan, -1, host.latLon), false);
      planStatusMsg = t(ok ? "saved.gpxOk" : "saved.gpxFail");
      fillPlan();
    });
    prevActs.append(saveBtn, gpxBtn);
    secPrev.append(prevActs);

    for (size_t i = 0; i < previewPlan->days.size(); ++i) {
      const DayPlan& d = previewPlan->days[i];
      El card = el("div", previewDayIndex == static_cast<int>(i) ? "bm-day-card on" : "bm-day-card");
      card.style("border-inline-start-color", DAY_COLORS[i % 8]);
      El dh = el("div", "bm-day-head");
      dh.append(el("b", "", d.title + (d.scheduledDate.empty() ? "" : " · " + d.scheduledDate)));
      if (previewPlan->transport == "bicycle" || previewPlan->transport == "ebike") {
        El bdg = el("span", d.majorCrossings > 2 ? "bm-badge warn" : "bm-badge",
                    std::to_string(static_cast<int>(std::round(d.safeShare * 100.0))) + "% " + t("bikeSafe.safeShort"));
        dh.append(bdg);
      }
      card.append(dh);
      std::string dayLine = fmtKm(d.metres, lang) + " · " + fmtDuration(d.estSeconds) +
                            " · " + std::to_string(d.uniqueStreets) + " " + t("zone.streets");
      if (d.climbM > 1.0) {
        dayLine += " · ⛰ +" + toFixed(d.climbM, 0) + " m";
        if (d.maxGradePct > 0.5) dayLine += " (" + toFixed(d.maxGradePct, 0) + "%)";
      }
      if (previewPlan->transport == "ebike" && d.batteryWh > 1.0) {
        dayLine += " · 🔋 ~" + toFixed(d.batteryPct, 0) + "%";
      }
      card.append(el("small", "", dayLine));
      El da = el("div", "bm-day-acts");
      const int idx = static_cast<int>(i);
      El showBtn = el("button", "btn ghost", t("zone.previewDay"));
      showBtn.type("button");
      showBtn.onclick([this, idx] {
        previewDayIndex = idx;
        if (previewPlan && idx < static_cast<int>(previewPlan->days.size())) {
          showAll(toFloatLine(previewPlan->days[static_cast<size_t>(idx)].line));
        }
        fillPlan();
        redraw();
      });
      da.append(showBtn);
      if (host.startSavedDay) {
        El simBtn = el("button", "btn ghost", t("saved.startSim"));
        simBtn.type("button");
        simBtn.onclick([this, idx] {
          if (previewPlan && host.startSavedDay) host.startSavedDay(*previewPlan, idx, true);
        });
        da.append(simBtn);
      }
      if (host.startGpsNav) {
        El navBtn = el("button", "btn", t("gpsNav.startShort"));
        navBtn.type("button");
        navBtn.onclick([this, idx] {
          if (!previewPlan || idx >= static_cast<int>(previewPlan->days.size())) return;
          saveSavedPlan(*previewPlan);
          const DayPlan& dp = previewPlan->days[static_cast<size_t>(idx)];
          startGpsForLine(dp.line, previewPlan->transport, previewPlan->title + " - " + dp.title, previewPlan->id, idx);
        });
        da.append(navBtn);
      }
      card.append(da);
      secPrev.append(card);
    }
    body.append(secPrev);
  }

  // Footer button: Generate Multi-Day Campaign
  El genBtn = el("button", "btn", t("zone.generateBtn"));
  genBtn.type("button");
  genBtn.disabled(multiDayPlanning || !host.planMultiDay);
  genBtn.onclick([this, statusBox, genBtn] { runZoneMultiDayPlan(statusBox, genBtn).detach(); });
  go.append(genBtn);
}

Task<void> BigMap::runZoneMultiDayPlan(dom::El statusBox, dom::El runBtn) {
  if (multiDayPlanning || !host.planMultiDay) co_return;
  ensureZoneInit();
  const std::shared_ptr<bool> guard = alive;
  multiDayPlanning = true;
  runBtn.disabled(true);
  statusBox.replaceChildren();
  El bar = el("div", "bm-progress");
  El fill = el("i");
  El label = el("small", "", t("tourPlanning", {{"p", 0}}));
  bar.append(fill);
  statusBox.append(bar, label);

  MultiDayRequest req;
  req.title = !zoneTitleInput.empty() ? zoneTitleInput
                                      : (!zoneSpec.name.empty() ? zoneSpec.name : t("zone.defaultTitle"));
  req.scheduledDate = zoneDateInput;
  req.transport = plannerCfg.transport;
  req.zone = zoneSpec;
  req.filters = plannerCfg.filters;
  req.bikeSafety = plannerCfg.bikeSafety;
  if (zoneStartSpot) {
    req.start = *zoneStartSpot;
  } else {
    const BigMapHost::Car c = host.car();
    req.start.x = c.x;
    req.start.z = c.z;
    req.start.yaw = c.yaw;
    req.start.kind = "street";
  }
  req.roundTrip = plannerCfg.roundTrip;
  req.numDays = plannerCfg.defaultDays;
  req.splitMode = !plannerCfg.splitMode.empty() ? plannerCfg.splitMode : (plannerCfg.splitByKm ? "kmPerDay" : "days");
  req.splitByKm = (req.splitMode == "kmPerDay");
  req.targetKmPerDay = plannerCfg.targetKmPerDay;
  req.targetHoursPerDay = plannerCfg.targetHoursPerDay;
  req.totalTargetHours = plannerCfg.totalTargetHours;
  req.ebikeSpeedKmh = plannerCfg.ebikeSpeedKmh;
  req.customSpeedKmh = plannerCfg.customSpeedKmh;
  req.rideProfile = plannerCfg.rideProfile;
  req.hillMode = plannerCfg.hillMode;
  req.ebikeBatteryWh = plannerCfg.ebikeBatteryWh;
  req.avoidAreas = plannerCfg.avoidAreas;
  req.strategy = "strict";

  std::optional<SavedPlan> planned;
  try {
    planned = co_await host.planMultiDay(std::move(req), [this, guard, fill, label](double share) {
      if (!*guard) return;
      const double p = jsRound(std::clamp(share, 0.0, 1.0) * 100.0);
      fill.style("width", jsStr(p) + "%");
      label.textContent(t("tourPlanning", {{"p", p}}));
    });
  } catch (...) {
    planned.reset();
  }
  if (!*guard) co_return;
  multiDayPlanning = false;
  if (planned && !planned->days.empty()) {
    previewPlan = *planned;
    previewDayIndex = -1;
    planStatusMsg = t("zone.planReady", {{"days", static_cast<double>(planned->days.size())}});
    std::vector<float> allPts;
    for (const DayPlan& d : planned->days) {
      for (double v : d.line) allPts.push_back(static_cast<float>(v));
    }
    if (allPts.size() >= 4) showAll(allPts);
  } else {
    planStatusMsg = t("tourNone");
  }
  fillPlan();
  redraw();
}

// -----------------------------------------------------------------------------
// Tab 3: Saved Routes, Multi-Day Campaigns, Recorded GPS Tracks & GPX Import
// -----------------------------------------------------------------------------

void BigMap::fillPlanSaved(const dom::El& body, const dom::El& go) {
  const std::string lang = host.lang();
  if (!planStatusMsg.empty()) body.append(el("small", "bm-result", planStatusMsg));

  // Section 1: Saved Routes & Multi-Day Campaigns
  El secPlans = el("div", "bm-sec");
  const std::vector<SavedPlan> plans = loadSavedPlans();
  secPlans.append(el("b", "", t("saved.plansTitle") + " (" + std::to_string(plans.size()) + ")"));
  if (plans.empty()) {
    secPlans.append(el("small", "", t("saved.noPlans")));
  } else {
    for (const SavedPlan& p : plans) {
      El card = el("div", "bm-day-card");
      int doneDays = 0;
      double totalM = 0;
      for (const DayPlan& d : p.days) {
        if (d.completed) doneDays++;
        totalM += d.metres;
      }
      El head = el("div", "bm-day-head");
      head.append(el("b", "", p.title));
      head.append(el("span", "bm-badge",
                     t("planTransport." + p.transport) + " · " + fmtKm(totalM, lang)));
      card.append(head);
      std::string meta = std::to_string(doneDays) + "/" + std::to_string(p.days.size()) + " " + t("zone.daysUnit");
      if (!p.scheduledDate.empty()) meta += " · " + p.scheduledDate;
      card.append(el("small", "", meta));

      El acts = el("div", "bm-day-acts");
      El showBtn = el("button", "btn ghost", t("saved.showOnMap"));
      showBtn.type("button");
      showBtn.onclick([this, p] {
        previewPlan = p;
        previewDayIndex = -1;
        std::vector<float> allPts;
        for (const DayPlan& d : p.days)
          for (double v : d.line) allPts.push_back(static_cast<float>(v));
        if (allPts.size() >= 4) showAll(allPts);
        redraw();
      });
      El gpxAll = el("button", "btn ghost", t("saved.exportGpx"));
      gpxAll.type("button");
      gpxAll.onclick([this, p] {
        if (!host.latLon) return;
        const bool ok = exportGpxFile(p.title, savedPlanToGpx(p, -1, host.latLon), false);
        planStatusMsg = t(ok ? "saved.gpxOk" : "saved.gpxFail");
        fillPlan();
      });
      El delBtn = el("button", "btn ghost", t("saved.delete"));
      delBtn.type("button");
      delBtn.onclick([this, id = p.id] {
        deleteSavedPlan(id);
        if (previewPlan && previewPlan->id == id) previewPlan.reset();
        fillPlan();
        redraw();
      });
      acts.append(showBtn, gpxAll, delBtn);
      card.append(acts);

      // Per-day controls inside collapsible details
      El det = el("details", "bm-tours");
      if (p.days.size() <= 3 || planExpanded) det.set("open", true);
      det.append(el("summary", "", t("saved.daysList")));
      for (size_t di = 0; di < p.days.size(); ++di) {
        const DayPlan& d = p.days[di];
        const int dayIdx = static_cast<int>(di);
        El dc = el("div", d.completed ? "bm-day-card done" : "bm-day-card");
        dc.style("border-inline-start-color", DAY_COLORS[di % 8]);
        El dh = el("div", "bm-day-head");
        El chk = el("input");
        chk.type("checkbox");
        chk.checked(d.completed);
        chk.onchange([this, p, dayIdx, chk] {
          SavedPlan copy = p;
          if (dayIdx >= 0 && dayIdx < static_cast<int>(copy.days.size())) {
            copy.days[static_cast<size_t>(dayIdx)].completed = chk.checked();
            saveSavedPlan(copy);
            if (previewPlan && previewPlan->id == copy.id) previewPlan = copy;
            fillPlan();
          }
        });
        dh.append(chk, el("b", "", d.title + (d.scheduledDate.empty() ? "" : " · " + d.scheduledDate)));
        dc.append(dh);
        dc.append(el("small", "", fmtKm(d.metres, lang) + " · " + fmtDuration(d.estSeconds)));

        El da = el("div", "bm-day-acts");
        if (host.startSavedDay) {
          El simSelf = el("button", "btn ghost", t("saved.startSim"));
          simSelf.type("button");
          simSelf.onclick([this, p, dayIdx] {
            if (host.startSavedDay) host.startSavedDay(p, dayIdx, true);
          });
          da.append(simSelf);
        }
        if (host.startGpsNav) {
          El navBtn = el("button", "btn", t("gpsNav.startShort"));
          navBtn.type("button");
          navBtn.onclick([this, p, dayIdx] {
            if (dayIdx < static_cast<int>(p.days.size())) {
              previewPlan = p;
              previewDayIndex = dayIdx;
              const DayPlan& dp = p.days[static_cast<size_t>(dayIdx)];
              startGpsForLine(dp.line, p.transport, p.title + " - " + dp.title, p.id, dayIdx);
            }
          });
          da.append(navBtn);
        }
        if (host.recalculatePlan) {
          El recBtn = el("button", "btn ghost", t("saved.recalcAdapt"));
          recBtn.type("button");
          recBtn.onclick([this, p, dayIdx] {
            // If live GPS fix exists, recalculate immediately from live GPS; else let user tap map
            if (host.gpsNavState) {
              const LiveNavState st = host.gpsNavState();
              if (st.active && st.hasFix) {
                SpawnJson sp;
                sp.x = st.x;
                sp.z = st.z;
                sp.kind = "street";
                runRecalculatePlan(p, dayIdx, sp).detach();
                return;
              }
            }
            mapPickPurpose = "recalcPoint";
            recalcTargetPlanId = p.id;
            recalcTargetDayIdx = dayIdx;
            planBox.hidden(true);
            note(t("saved.tapMapRecalc"));
          });
          da.append(recBtn);
        }
        El gpxDay = el("button", "btn ghost", "GPX");
        gpxDay.type("button");
        gpxDay.onclick([this, p, dayIdx] {
          if (!host.latLon) return;
          const bool ok = exportGpxFile(p.title + "_" + std::to_string(dayIdx + 1), savedPlanToGpx(p, dayIdx, host.latLon), false);
          planStatusMsg = t(ok ? "saved.gpxOk" : "saved.gpxFail");
          fillPlan();
        });
        da.append(gpxDay);
        dc.append(da);
        det.append(dc);
      }
      card.append(det);
      secPlans.append(card);
    }
  }

  // Section 2: Recorded Real-World GPS + IMU Tracks
  El secTracks = el("div", "bm-sec");
  const std::vector<GpsTrackRecord> tracks = loadGpsTracks();
  secTracks.append(el("b", "", t("saved.tracksTitle") + " (" + std::to_string(tracks.size()) + ")"));
  if (tracks.empty()) {
    secTracks.append(el("small", "", t("saved.noTracks")));
  } else {
    for (const GpsTrackRecord& rec : tracks) {
      El card = el("div", "bm-day-card");
      card.style("border-inline-start-color", rec.countForUnique ? "#2ee66b" : "#94a3b8");
      El head = el("div", "bm-day-head");
      head.append(el("b", "", rec.title));
      head.append(el("span", "bm-badge", fmtKm(rec.distanceM, lang)));
      if (!rec.countForUnique) head.append(el("span", "bm-badge warn", t("saved.uncountedBadge")));
      card.append(head);
      card.append(el("small", "",
                     fmtDuration(rec.durationSec) + " · " +
                         std::to_string(rec.points.size()) + " GPS · " +
                         std::to_string(std::max(rec.totalImuSamples, static_cast<int>(rec.imuLog.size()))) + " IMU"));
      El acts = el("div", "bm-day-acts");
      El showTrk = el("button", "btn ghost", t("saved.showOnMap"));
      showTrk.type("button");
      showTrk.onclick([this, rec] {
        std::vector<float> line;
        line.reserve(rec.points.size() * 2);
        for (const GpxTrackPoint& pt : rec.points) {
          const auto [wx, wz] = host.worldFromLatLon ? host.worldFromLatLon(pt.lat, pt.lon) : latLonToWorld(pt.lat, pt.lon);
          line.push_back(static_cast<float>(wx));
          line.push_back(static_cast<float>(wz));
        }
        if (line.size() >= 4) {
          previewGpsLine = std::move(line);
          showAll(*previewGpsLine);
          redraw();
        }
      });
      El expBtn = el("button", "btn ghost", t("saved.exportGpx"));
      expBtn.type("button");
      expBtn.onclick([this, rec] {
        const bool ok = exportGpxFile(rec.title, RealWorldNavigator::toGpx(rec), false);
        planStatusMsg = t(ok ? "saved.gpxOk" : "saved.gpxFail");
        fillPlan();
      });
      El shareBtn = el("button", "btn ghost", t("saved.shareGpx"));
      shareBtn.type("button");
      shareBtn.onclick([this, rec] {
        const bool ok = exportGpxFile(rec.title, RealWorldNavigator::toGpx(rec), true);
        planStatusMsg = t(ok ? "saved.gpxOk" : "saved.gpxFail");
        fillPlan();
      });
      El cntTrk = el("button", "btn ghost bm-track-count-btn",
                     t(rec.countForUnique ? "saved.excludeUnique" : "saved.includeUnique"));
      cntTrk.type("button");
      cntTrk.onclick([this, rec] {
        GpsTrackRecord copy = rec;
        copy.countForUnique = !copy.countForUnique;
        if (copy.countForUnique) {
          bool anyCounted = false;
          for (const GpxTrackPoint& pt : copy.points) {
            if (pt.counted) {
              anyCounted = true;
              break;
            }
          }
          if (!anyCounted) {
            for (GpxTrackPoint& pt : copy.points) pt.counted = true;
          }
        }
        saveGpsTrack(copy);
        fillPlan();
        redraw();
      });
      El delTrk = el("button", "btn ghost", t("saved.delete"));
      delTrk.type("button");
      delTrk.onclick([this, id = rec.id] {
        deleteGpsTrack(id);
        fillPlan();
      });
      if (host.startGpsTrackIn3d) {
        El drive3dBtn = el("button", "btn ghost bm-track-3d-btn", "▶ " + t("saved.driveIn3d"));
        drive3dBtn.type("button");
        drive3dBtn.onclick([this, rec] {
          if (host.startGpsTrackIn3d) host.startGpsTrackIn3d(rec, true);
        });
        acts.append(drive3dBtn);
      }
      acts.append(showTrk, cntTrk, expBtn, shareBtn, delTrk);
      card.append(acts);
      secTracks.append(card);
    }
  }

  El cols = el("div", "bm-plan-cols");
  cols.append(secPlans, secTracks);
  body.append(cols);

  // Footer: Import GPX file from filesystem
  El importBtn = el("button", "btn ghost", t("saved.importGpx"));
  importBtn.type("button");
  importBtn.onclick([this] {
    const std::shared_ptr<bool> guard = alive;
    auto task = [this, guard]() -> Task<void> {
      std::optional<std::string> xml;
      std::string fname = "Imported GPX";
      if (host.pickGpxFile) {
        xml = co_await host.pickGpxFile();
      } else {
        auto picked = co_await plat::pickFile(".gpx,application/gpx+xml,text/xml");
        if (picked && !picked->bytes.empty()) {
          fname = picked->name;
          xml = std::string(picked->bytes.begin(), picked->bytes.end());
        }
      }
      if (!*guard || !xml || xml->empty()) co_return;
      const GpxDocument doc = parseGpx(*xml);
      if (doc.tracks.empty() && doc.waypoints.empty()) {
        planStatusMsg = t("saved.gpxFail");
        fillPlan();
        co_return;
      }
      SavedPlan p;
      p.id = makeLocalPlanId();
      p.title = !doc.name.empty() ? doc.name : fname;
      p.createdIso = nowIsoStr();
      p.scheduledDate = todayYmd();
      p.transport = !doc.tracks.empty() && !doc.tracks[0].type.empty() ? doc.tracks[0].type : plannerCfg.transport;
      p.kind = doc.tracks.size() > 1 ? "multiday" : "tour";
      for (size_t ti = 0; ti < doc.tracks.size(); ++ti) {
        const GpxTrack& trk = doc.tracks[ti];
        DayPlan dp;
        dp.dayIndex = static_cast<int>(ti);
        dp.title = !trk.name.empty() ? trk.name : ("Day " + std::to_string(ti + 1));
        double total = 0;
        for (size_t pi = 0; pi < trk.points.size(); ++pi) {
          const auto [wx, wz] = host.worldFromLatLon ? host.worldFromLatLon(trk.points[pi].lat, trk.points[pi].lon)
                                                     : latLonToWorld(trk.points[pi].lat, trk.points[pi].lon);
          if (pi > 0) total += std::hypot(wx - dp.line[dp.line.size() - 2], wz - dp.line.back());
          dp.line.push_back(wx);
          dp.line.push_back(wz);
        }
        dp.metres = total;
        dp.fresh = total;
        dp.estSeconds = total / std::max(1.0, nominalSpeedMs(p.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh));
        p.totalZoneM += total;
        p.days.push_back(std::move(dp));
      }
      if (p.days.empty() && !doc.waypoints.empty()) {
        DayPlan dp;
        dp.dayIndex = 0;
        dp.title = p.title;
        for (const GpxWaypoint& w : doc.waypoints) {
          const auto [wx, wz] = host.worldFromLatLon ? host.worldFromLatLon(w.lat, w.lon) : latLonToWorld(w.lat, w.lon);
          dp.line.push_back(wx);
          dp.line.push_back(wz);
          SpawnJson sp;
          sp.name = w.name;
          sp.x = wx;
          sp.z = wz;
          sp.kind = "street";
          p.stops.push_back(sp);
        }
        p.days.push_back(std::move(dp));
      }
      if (!p.days.empty() && p.days[0].line.size() >= 2) {
        p.start.x = p.days[0].line[0];
        p.start.z = p.days[0].line[1];
      }
      saveSavedPlan(p);
      previewPlan = p;
      previewDayIndex = -1;
      planStatusMsg = t("saved.gpxImported", {{"name", p.title}});
      fillPlan();
      redraw();
    };
    task().detach();
  });
  go.append(importBtn);
  // 3.0.5: Import external GPX (Strava / Komoot / OsmAnd) directly as a counted driven track
  El importTrkBtn = el("button", "btn ghost bm-import-gpx-track-btn", t("saved.importGpxTrack"));
  importTrkBtn.type("button");
  importTrkBtn.onclick([this] {
    const std::shared_ptr<bool> guard = alive;
    auto task = [this, guard]() -> Task<void> {
      std::optional<std::string> xml;
      std::string fname = "Imported Track";
      if (host.pickGpxFile) {
        xml = co_await host.pickGpxFile();
      } else {
        auto picked = co_await plat::pickFile(".gpx,application/gpx+xml,text/xml");
        if (picked && !picked->bytes.empty()) {
          fname = picked->name;
          xml = std::string(picked->bytes.begin(), picked->bytes.end());
        }
      }
      if (!*guard || !xml || xml->empty()) co_return;
      const GpxDocument doc = parseGpx(*xml);
      auto rec = RealWorldNavigator::fromGpx(doc, fname, plannerCfg.transport);
      if (!rec) {
        planStatusMsg = t("saved.gpxFail");
        fillPlan();
        co_return;
      }
      saveGpsTrack(*rec);
      refreshCoverageCache();
      planStatusMsg = t("saved.gpxTrackImported", {{"name", rec->title}});
      fillPlan();
      redraw();
    };
    task().detach();
  });
  El expBackupBtn = el("button", "btn ghost bm-backup-export-btn", "💾 " + t("saved.exportBackup"));
  expBackupBtn.type("button");
  expBackupBtn.onclick([this] { exportBackupNow(); });
  El impBackupBtn = el("button", "btn ghost bm-backup-import-btn", "📂 " + t("saved.importBackup"));
  impBackupBtn.type("button");
  impBackupBtn.onclick([this] { importBackupNow(); });
  go.append(importTrkBtn, expBackupBtn, impBackupBtn);
}

Task<void> BigMap::runRecalculatePlan(SavedPlan plan, int dayIndex, SpawnJson fromSpot) {
  if (!host.recalculatePlan) co_return;
  const std::shared_ptr<bool> guard = alive;
  std::vector<double> actual = host.gpsCountedLine
                                   ? host.gpsCountedLine()
                                   : (host.gpsRecordedLine ? host.gpsRecordedLine() : std::vector<double>{});
  planStatusMsg = t("saved.recalculating");
  fillPlan();

  std::optional<SavedPlan> updated;
  try {
    updated = co_await host.recalculatePlan(plan, dayIndex, fromSpot, actual, nullptr);
  } catch (...) {
    updated.reset();
  }
  if (!*guard) co_return;
  if (updated) {
    saveSavedPlan(*updated);
    previewPlan = *updated;
    previewDayIndex = dayIndex;
    if (host.updateGpsNavRoute && host.gpsNavState && host.gpsNavState().active &&
        dayIndex >= 0 && dayIndex < static_cast<int>(updated->days.size())) {
      host.updateGpsNavRoute(updated->days[static_cast<size_t>(dayIndex)].line, updated->id, dayIndex);
    }
    planStatusMsg = t("saved.recalcDone");
  } else {
    planStatusMsg = t("tourNone");
  }
  planBox.hidden(false);
  fillPlan();
  redraw();
}

// -----------------------------------------------------------------------------
// Tab 4: Real-World Live GPS Navigator & 3D Smartphone Orientation / IMU HUD
// -----------------------------------------------------------------------------

void BigMap::renderGpsHudInto(const dom::El& container, bool forRainLock) {
  container.replaceChildren();
  container.toggleClass("bm-rain-lg", forRainLock);
  const std::string lang = host.lang();
  const LiveNavState st = host.gpsNavState ? host.gpsNavState() : LiveNavState{};

  // Turn-by-turn guidance banner
  El banner = el("div", st.offRoute ? "bm-gps-banner offroute" : "bm-gps-banner");
  banner.append(el("div", "bm-gps-arrow", st.active ? st.nextTurnArrow : "⌖"));
  El bText = el("div");
  bText.style("flex", "1 1 auto");
  bText.style("min-width", "0");
  if (!st.active) {
    bText.append(el("b", "", t("gpsNav.idleTitle")), el("small", "", t("gpsNav.idleHint")));
  } else if (st.errorCode == 1) {
    bText.append(el("b", "", t("myLocationDenied")), el("small", "", t("gpsNav.checkPerm")));
  } else if (!st.hasFix) {
    bText.append(el("b", "", t("gpsNav.waitingFix")), el("small", "", t("gpsNav.waitingHint")));
  } else if (st.offRoute) {
    bText.append(el("b", "", t("gpsNav.offRoute", {{"m", std::round(st.offRouteM)}})),
                 el("small", "", t("gpsNav.offRouteHint")));
  } else {
    const std::string turnLbl = t("gpsNav.turn." + (st.nextTurnKind.empty() ? std::string("none") : st.nextTurnKind));
    bText.append(el("b", "", turnLbl + (st.nextTurnDistM > 1.0 ? (" · " + fmtKm(st.nextTurnDistM, lang)) : "")));
    char accBuf[64];
    std::snprintf(accBuf, sizeof(accBuf), "±%.0f m · %.5f, %.5f", st.accuracyM, st.lat, st.lon);
    bText.append(el("small", "", accBuf));
  }
  banner.append(bText);
  container.append(banner);
  if ((st.active && !st.countingUnique) || (!st.active && !plannerCfg.countUniqueStreets) || st.autoPaused) {
    El pauseRow = el("div", "bm-row");
    if ((st.active && !st.countingUnique) || (!st.active && !plannerCfg.countUniqueStreets)) {
      pauseRow.append(el("span", "bm-badge warn", "⏸ " + t("gpsNav.countPausedBadge")));
    }
    if (st.autoPaused) {
      pauseRow.append(el("span", "bm-badge warn", "⏸ " + t("gpsNav.autoPausedBadge")));
    }
    container.append(pauseRow);
  }
  // 3.0.5: Outing time-budget monitor (total trip including return home) + "Time to head home" alert banner
  if (st.active && st.timeBudgetSec > 60.0) {
    const double leftClamped = std::max(0.0, st.timeBudgetLeftSec);
    if (st.returnHomeAlert) {
      El alertBox = el("div", "bm-return-alert");
      const int homeMin = std::max(1, static_cast<int>(std::lround(st.etaHomeSec / 60.0)));
      alertBox.append(el("b", "", "🏠 " + t("gpsNav.returnHomeAlert", {
                                              {"min", static_cast<double>(homeMin)},
                                              {"budget", fmtDuration(st.timeBudgetSec)},
                                          })));
      if (!forRainLock && host.planHomeRoute) {
        El nowHome = el("button", "btn bm-go-home-btn", "🏠 " + t("home.goBtn"));
        nowHome.type("button");
        nowHome.onclick([this] { runRouteHome().detach(); });
        alertBox.append(nowHome);
      }
      container.append(alertBox);
    } else {
      El budRow = el("div", "bm-row");
      budRow.append(el("span", "bm-badge",
                       "⏱ " + t("gpsNav.budgetStatus", {
                                  {"left", fmtDuration(leftClamped)},
                                  {"home", st.etaHomeSec > 5.0 ? fmtDuration(st.etaHomeSec) : "—"},
                              })));
      container.append(budRow);
    }
  }

  // Speed, distance done, distance left / ETA
  El metrics = el("div", "bm-gps-metrics");
  const auto addMet = [&](const std::string& val, const std::string& lbl) {
    El c = el("div", "bm-stat-pill");
    c.append(el("b", "", val), el("small", "", lbl));
    metrics.append(c);
  };
  char spdBuf[24];
  std::snprintf(spdBuf, sizeof(spdBuf), "%.1f km/h", st.speedKmh);
  addMet(spdBuf, t("gpsNav.speed"));
  addMet(fmtKm(st.distanceDoneM, lang), t("gpsNav.done"));
  addMet(st.routeTotalM > 1.0 ? (fmtKm(st.distanceLeftM, lang) + " · " + fmtDuration(st.etaSec)) : fmtDuration(st.elapsedSec),
         st.routeTotalM > 1.0 ? t("gpsNav.remainingEta") : t("gpsNav.elapsed"));
  container.append(metrics);

  // 3D Smartphone spatial attitude & accelerometer / gyro telemetry
  if (!forRainLock || st.hasImu) {
    El imuBox = el("div", "bm-imu-grid");
    char b1[32], b2[32], b3[32], b4[32], b5[32], b6[32];
    std::snprintf(b1, sizeof(b1), "%.1f°", st.pitchDeg);
    std::snprintf(b2, sizeof(b2), "%.1f°", st.rollDeg);
    std::snprintf(b3, sizeof(b3), "%.0f°", st.yawDeg);
    std::snprintf(b4, sizeof(b4), "%.2f g", st.accelG);
    std::snprintf(b5, sizeof(b5), "%.1f/%.1f/%.1f", st.ax, st.ay, st.az);
    std::snprintf(b6, sizeof(b6), "%d / %d", st.gpsPointsLogged, st.imuSamplesLogged);
    const auto addCell = [&](const std::string& v, const std::string& k) {
      El cell = el("div", "bm-imu-cell");
      cell.append(el("b", "", v), el("small", "", k));
      imuBox.append(cell);
    };
    addCell(b1, t("gpsNav.pitch"));
    addCell(b2, t("gpsNav.roll"));
    addCell(b3, t("gpsNav.yaw"));
    if (!forRainLock) {
      addCell(b4, t("gpsNav.accelG"));
      addCell(b5, "ax/ay/az");
      addCell(b6, "GPS / IMU");
    }
    container.append(imuBox);
  }
}

void BigMap::setHomeFromCurrentPosition() {
  SpawnJson sp;
  if (host.gpsNavState) {
    const LiveNavState st = host.gpsNavState();
    if (st.active && st.hasFix) {
      sp.x = st.x;
      sp.z = st.z;
      sp.kind = "street";
    }
  }
  if (sp.kind.empty()) {
    const BigMapHost::Car c = host.car();
    if (host.spotAt) {
      if (auto snapped = host.spotAt(c.x, c.z)) sp = *snapped;
    }
    if (sp.kind.empty()) {
      sp.x = c.x;
      sp.z = c.z;
      sp.yaw = c.yaw;
      sp.kind = "street";
    }
  }
  if (sp.name.empty()) sp.name = t("home.defaultName");
  plannerCfg.home.hasHome = true;
  plannerCfg.home.spot = sp;
  savePlannerSettings(plannerCfg);
  syncGpsHomeAndBudget();
  planStatusMsg = t("home.savedOk", {{"name", sp.name}});
  fillPlan();
  redraw();
}

Task<void> BigMap::runRouteHome() {
  if (homeRouting || !host.planHomeRoute) co_return;

  // Resolve target Home spot: saved Home -> active plan start -> zone start -> ask user to tap Home on map.
  std::optional<SpawnJson> homeTarget;
  if (plannerCfg.home.hasHome) {
    homeTarget = plannerCfg.home.spot;
  } else if (previewPlan && !previewPlan->start.kind.empty()) {
    homeTarget = previewPlan->start;
    if (homeTarget->name.empty()) homeTarget->name = t("home.defaultName");
  } else if (zoneStartSpot) {
    homeTarget = *zoneStartSpot;
  } else {
    mapPickPurpose = "setHomeAndGo";
    planBox.hidden(true);
    note(t("home.tapMapPrompt"));
    co_return;
  }

  // Resolve origin: live GPS fix when available, else current vehicle position.
  SpawnJson fromSpot;
  const LiveNavState st = host.gpsNavState ? host.gpsNavState() : LiveNavState{};
  if (st.active && st.hasFix) {
    fromSpot.x = st.x;
    fromSpot.z = st.z;
    fromSpot.kind = "street";
  } else {
    const BigMapHost::Car c = host.car();
    fromSpot.x = c.x;
    fromSpot.z = c.z;
    fromSpot.yaw = c.yaw;
    fromSpot.kind = "street";
  }

  const std::shared_ptr<bool> guard = alive;
  homeRouting = true;
  planStatusMsg = t("home.planning");
  fillPlan();

  HomeRouteRequest req;
  req.from = fromSpot;
  req.home = *homeTarget;
  req.transport = plannerCfg.transport;
  req.filters = plannerCfg.filters;
  req.bikeSafety = plannerCfg.bikeSafety;
  req.homeCfg = plannerCfg.home;
  req.ebikeSpeedKmh = plannerCfg.ebikeSpeedKmh;
  req.customSpeedKmh = plannerCfg.customSpeedKmh;
  req.rideProfile = plannerCfg.rideProfile;
  req.hillMode = plannerCfg.hillMode;
  req.ebikeBatteryWh = plannerCfg.ebikeBatteryWh;
  req.avoidAreas = plannerCfg.avoidAreas;
  if (host.gpsCountedLine) req.actualTrackLine = host.gpsCountedLine();
  else if (host.gpsRecordedLine) req.actualTrackLine = host.gpsRecordedLine();

  std::optional<HomeRouteResult> res;
  try {
    res = co_await host.planHomeRoute(std::move(req));
  } catch (...) {
    res.reset();
  }
  if (!*guard) co_return;
  homeRouting = false;

  if (!res || res->route.line.size() < 4) {
    planStatusMsg = t("home.routeNone");
    fillPlan();
    co_return;
  }

  SavedPlan hp;
  hp.id = makeLocalPlanId();
  hp.title = t("home.routeTitle") + (homeTarget->name.empty() ? "" : (" → " + homeTarget->name));
  hp.createdIso = nowIsoStr();
  hp.scheduledDate = todayYmd();
  hp.transport = plannerCfg.transport;
  hp.kind = "tour";
  hp.start = fromSpot;
  hp.roundTrip = false;
  hp.filters = plannerCfg.filters;
  hp.bikeSafety = plannerCfg.bikeSafety;
  hp.days.push_back(res->route);
  hp.totalZoneM = res->route.metres;
  hp.coveredZoneM = res->route.fresh;
  previewPlan = hp;
  previewDayIndex = 0;

  const std::string lang = host.lang();
  planStatusMsg = t("home.routeReady", {
      {"dist", fmtKm(res->route.metres, lang)},
      {"time", fmtDuration(res->route.estSeconds)},
      {"uniq", std::to_string(static_cast<int>(std::lround(res->uniqueShare * 100.0)))},
      {"safe", std::to_string(static_cast<int>(std::lround(res->route.safeShare * 100.0)))},
  });

  // Switch active GPS navigator to the route home seamlessly (keeping track/IMU recording), or start it right away.
  if (host.gpsNavState && host.gpsNavState().active && host.updateGpsNavRoute) {
    host.updateGpsNavRoute(res->route.line, hp.id, 0);
    showAll(toFloatLine(res->route.line));
    fillPlan();
    redraw();
  } else if (host.startGpsNav) {
    startGpsForLine(res->route.line, plannerCfg.transport, hp.title, hp.id, 0);
  } else {
    showAll(toFloatLine(res->route.line));
    fillPlan();
    redraw();
  }
}

void BigMap::fillPlanGps(const dom::El& body, const dom::El& go) {
  const LiveNavState st = host.gpsNavState ? host.gpsNavState() : LiveNavState{};
  GpsTrackerConfig gcfg = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();

  // 3.0.4: Explicit GPS permission card + one-tap grant button when permission has not been granted yet
  const plat::Geolocation* geo = plat::geolocation();
  if (geo && gpsPermState == "unsupported") {
    gpsPermState = "prompt";
    gpsPermQueried = false;
  }
  if (!gpsPermQueried) refreshGpsPermission();
  if (st.hasFix) gpsPermState = "granted";
  else if (st.errorCode == 1) gpsPermState = "denied";

  const bool permGranted = (gpsPermState == "granted") && (st.errorCode != 1);
  if (!permGranted) {
    const bool isDenied = (gpsPermState == "denied" || st.errorCode == 1);
    const bool isUnsupported = (!geo || gpsPermState == "unsupported");
    El permCard = el("div", isDenied ? "bm-perm-card denied" : "bm-perm-card");
    El pText = el("div", "bm-perm-text");
    pText.append(
        el("b", "",
           isUnsupported ? t("gpsNav.permUnsupported")
                         : (isDenied ? t("gpsNav.permDeniedTitle") : t("gpsNav.permNotGranted"))),
        el("small", "",
           isUnsupported ? t("myLocationNone")
                         : (isDenied ? t("gpsNav.permDeniedHint") : t("gpsNav.permHint"))));
    permCard.append(pText);
    if (!isUnsupported) {
      El pActs = el("div", "bm-row");
      El grantBtn = el("button", "btn bm-gps-perm-btn",
                       gpsPermRequesting ? t("gpsNav.permRequesting") : t("gpsNav.requestPermBtn"));
      grantBtn.type("button");
      grantBtn.disabled(gpsPermRequesting);
      grantBtn.onclick([this] { requestGpsPermission(); });
      pActs.append(grantBtn);
      if (isDenied && geo && geo->openAppSettings) {
        El openSetBtn = el("button", "btn ghost bm-gps-settings-btn", t("gpsNav.openSettingsBtn"));
        openSetBtn.type("button");
        openSetBtn.onclick([geo] { geo->openAppSettings(); });
        pActs.append(openSetBtn);
      }
      permCard.append(pActs);
    }
    body.append(permCard);
  } else {
    El grantedRow = el("div", "bm-row");
    grantedRow.append(el("span", "bm-badge", "✓ " + t("gpsNav.permGranted")));
    body.append(grantedRow);
  }

  gpsHudBox = el("div");
  gpsHudBox.style("display", "grid");
  gpsHudBox.style("gap", "8px");
  renderGpsHudInto(gpsHudBox, false);
  body.append(gpsHudBox);

  // One-tap toggle: pause/resume counting further movement toward unique-street coverage
  const bool countingNow = st.active ? st.countingUnique : plannerCfg.countUniqueStreets;
  {
    El secCnt = el("div", "bm-sec");
    El cRow = el("div", "bm-row");
    El cntBtn = el("button", countingNow ? "btn ghost bm-count-toggle-btn" : "btn bm-count-toggle-btn",
                   countingNow ? ("⏸ " + t("gpsNav.pauseCountBtn")) : ("▶ " + t("gpsNav.resumeCountBtn")));
    cntBtn.type("button");
    cntBtn.onclick([this, countingNow] { setCountUnique(!countingNow); });
    cRow.append(cntBtn);
    if (!countingNow) cRow.append(el("span", "bm-badge warn", t("gpsNav.countPausedBadge")));
    secCnt.append(cRow);
    if (!countingNow) secCnt.append(el("small", "", t("gpsNav.countPausedHint")));
    // 3.0.5: Retroactively uncount last 5 / 10 / 15 min if user forgot to pause earlier
    if (st.active && host.uncountLastSeconds) {
      El rbRow = el("div", "bm-tour-presets");
      rbRow.append(el("small", "", t("gpsNav.rollbackLabel")));
      for (const int mins : {5, 10, 15}) {
        El rb = el("button", "bm-chip bm-rollback-btn", "↩ −" + std::to_string(mins) + " min");
        rb.type("button");
        rb.onclick([this, mins] {
          if (!host.uncountLastSeconds) return;
          const int n = host.uncountLastSeconds(static_cast<double>(mins) * 60.0);
          planStatusMsg = t("gpsNav.rollbackDone", {{"min", static_cast<double>(mins)}, {"n", static_cast<double>(n)}});
          fillPlan();
          redraw();
        });
        rbRow.append(rb);
      }
      secCnt.append(rbRow);
    }
    body.append(secCnt);
  }
  // 3.0.5: Outing total time budget selector (full trip including return home)
  {
    El secBud = el("div", "bm-sec");
    secBud.append(el("b", "", "⏱ " + t("gpsNav.budgetTitle")));
    El bChips = el("div", "bm-tour-presets");
    for (const double bh : {0.0, 1.0, 1.5, 2.0, 2.5, 3.0, 4.0}) {
      const bool on = std::fabs(plannerCfg.tripTimeBudgetHours - bh) < 0.06;
      El ch = el("button", on ? "bm-chip on" : "bm-chip", bh <= 0.01 ? t("gpsNav.budgetOff") : (fmtHoursShort(bh) + " h"));
      ch.type("button");
      ch.onclick([this, bh] {
        plannerCfg.tripTimeBudgetHours = bh;
        savePlannerSettings(plannerCfg);
        GpsTrackerConfig next = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
        next.tripTimeBudgetSec = bh * 3600.0;
        saveGpsConfig(next);
        if (host.setGpsConfig) host.setGpsConfig(next);
        syncGpsHomeAndBudget();
        fillPlan();
      });
      bChips.append(ch);
    }
    secBud.append(bChips);
    body.append(secBud);
  }

  // 3.0.4: Smart "Go Home" navigator card (unique, safe, fast/short flexible route back home)
  El secHome = el("div", "bm-sec bm-home-sec");
  {
    El hHead = el("div", "bm-day-head");
    hHead.append(el("b", "", "🏠 " + t("home.title")));
    const std::string homeDesc =
        plannerCfg.home.hasHome
            ? (!plannerCfg.home.spot.name.empty() ? plannerCfg.home.spot.name : t("home.defaultName"))
            : (previewPlan && !previewPlan->start.kind.empty() ? t("home.usingPlanStart") : t("home.notSet"));
    hHead.append(el("span", plannerCfg.home.hasHome ? "bm-badge" : "bm-badge warn", homeDesc));
    secHome.append(hHead);

    // Quick priority mode chips (Fastest / Shortest / Balanced / Unique)
    El prioChips = el("div", "bm-tour-presets");
    for (const auto& [pId, pKey] : std::array<std::pair<const char*, const char*>, 4>{
             {{"fastest", "home.prioFastest"},
              {"shortest", "home.prioShortest"},
              {"balanced", "home.prioBalanced"},
              {"unique", "home.prioUnique"}}}) {
      const std::string pm = pId;
      El ch = el("button", plannerCfg.home.priority == pm ? "bm-chip on" : "bm-chip", t(pKey));
      ch.type("button");
      ch.onclick([this, pm] {
        plannerCfg.home.priority = pm;
        savePlannerSettings(plannerCfg);
        fillPlan();
      });
      prioChips.append(ch);
    }
    secHome.append(prioChips);

    // 3.0.4: Address input with autocomplete (map streets/houses + online Photon search) to set Home by address
    {
      AddressPickerOptions<PlaceHit> ho;
      ho.placeholder = t("home.addrPlaceholder");
      ho.loading = t("realityLoading");
      ho.none = t("addressNone");
      ho.load = [this] { return loadSearch(); };
      ho.near = [this]() -> std::optional<AddressIndex::Near> {
        const BigMapHost::Car c = host.car();
        return AddressIndex::Near{c.x, c.z};
      };
      ho.online = [this](std::string q) { return searchOnline(std::move(q)); };
      ho.onlineOn = [this] { return prefs.online; };
      ho.onlineNote = t("map2.onlineCredit");
      ho.searching = t("map2.searching");
      ho.dim = [](const PlaceHit& h) { return h.what == "far" || h.what == "region" || h.what == "line"; };
      ho.pick = [this](const PlaceHit& hit) {
        if (hit.what == "far" || hit.what == "region" || hit.what == "line") return;
        SpawnJson sp;
        if (host.spotAt) {
          if (auto snapped = host.spotAt(hit.x, hit.z)) sp = *snapped;
        }
        if (sp.kind.empty()) {
          sp.x = hit.x;
          sp.z = hit.z;
          sp.kind = "street";
        }
        if (!hit.label.empty()) sp.name = hit.label;
        else if (sp.name.empty()) sp.name = t("home.defaultName");
        plannerCfg.home.hasHome = true;
        plannerCfg.home.spot = sp;
        savePlannerSettings(plannerCfg);
        cx = sp.x;
        cz = sp.z;
        if (scale < 0.4) scale = 0.4;
        planStatusMsg = t("home.savedOk", {{"name", sp.name}});
        fillPlan();
        redraw();
      };
      const AddressPicker homePick = addressPicker<PlaceHit>(std::move(ho));
      homePick.node.addClass("bm-home-addr");
      secHome.append(homePick.node);
    }

    El hActs = el("div", "bm-row");
    El goHomeBtn = el("button", "btn bm-go-home-btn",
                      homeRouting ? t("home.planning") : ("🏠 " + t("home.goBtn")));
    goHomeBtn.type("button");
    goHomeBtn.disabled(homeRouting || !host.planHomeRoute);
    goHomeBtn.onclick([this] { runRouteHome().detach(); });
    El pickHomeBtn = el("button", "btn ghost", t("home.pickOnMap"));
    pickHomeBtn.type("button");
    pickHomeBtn.onclick([this] {
      mapPickPurpose = "setHome";
      planBox.hidden(true);
      note(t("home.tapMapPrompt"));
    });
    El hereHomeBtn = el("button", "btn ghost", t("home.useHere"));
    hereHomeBtn.type("button");
    hereHomeBtn.onclick([this] { setHomeFromCurrentPosition(); });
    hActs.append(goHomeBtn, pickHomeBtn, hereHomeBtn);
    secHome.append(hActs);
  }
  body.append(secHome);

  // Quick polling precision presets (Battery -> Continuous Max + 50Hz IMU)
  El secPrec = el("div", "bm-sec");
  secPrec.append(el("b", "", t("gpsNav.precisionTitle")));
  El pChips = el("div", "bm-tour-presets");
  struct Preset {
    const char* key;
    int pollMs;
    bool imu;
    int hz;
  };
  const Preset PRESETS[4] = {
      {"gpsNav.presetBattery", 5000, false, 10},
      {"gpsNav.presetBalanced", 1000, false, 25},
      {"gpsNav.presetHigh", 500, true, 25},
      {"gpsNav.presetMax", 0, true, 50},
  };
  for (const Preset& pr : PRESETS) {
    const bool on = gcfg.pollIntervalMs == pr.pollMs && gcfg.logImu == pr.imu;
    El ch = el("button", on ? "bm-chip on" : "bm-chip", t(pr.key));
    ch.type("button");
    ch.onclick([this, pr] {
      GpsTrackerConfig next = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
      next.pollIntervalMs = pr.pollMs;
      next.highAccuracy = pr.pollMs <= 1000;
      next.minDistanceM = pr.pollMs == 0 ? 0.0 : (pr.pollMs <= 500 ? 0.5 : 2.0);
      next.logImu = pr.imu;
      next.imuRateHz = pr.hz;
      saveGpsConfig(next);
      if (host.setGpsConfig) host.setGpsConfig(next);
      fillPlan();
    });
    pChips.append(ch);
  }
  secPrec.append(pChips);

  // Mid-trip recalculation & future-day adaptation actions
  if (host.recalculatePlan) {
    El recRow = el("div", "bm-row");
    El recHere = el("button", "btn ghost", t("gpsNav.recalcHere"));
    recHere.type("button");
    recHere.disabled(!st.active || !st.hasFix || (!previewPlan && st.planId.empty()));
    recHere.onclick([this, st] {
      std::optional<SavedPlan> target = previewPlan;
      if (!target && !st.planId.empty()) {
        for (const SavedPlan& sp : loadSavedPlans())
          if (sp.id == st.planId) target = sp;
      }
      if (!target) return;
      SpawnJson from;
      from.x = st.x;
      from.z = st.z;
      from.kind = "street";
      runRecalculatePlan(*target, std::max(0, st.dayIndex), from).detach();
    });
    El recPick = el("button", "btn ghost", t("gpsNav.recalcPick"));
    recPick.type("button");
    recPick.disabled(!previewPlan && st.planId.empty());
    recPick.onclick([this, st] {
      recalcTargetPlanId = !st.planId.empty() ? st.planId : (previewPlan ? previewPlan->id : "");
      recalcTargetDayIdx = std::max(0, st.dayIndex >= 0 ? st.dayIndex : previewDayIndex);
      if (recalcTargetPlanId.empty()) return;
      mapPickPurpose = "recalcPoint";
      planBox.hidden(true);
      note(t("saved.tapMapRecalc"));
    });
    recRow.append(recHere, recPick);
    secPrec.append(recRow);
  }

  // Rain Lock & GPX export quick row
  El utilRow = el("div", "bm-row");
  El rainBtn = el("button", "btn ghost", "🔒 " + t("rainLock.activate"));
  rainBtn.type("button");
  rainBtn.onclick([this] { setRainLocked(true); });
  El expGpxBtn = el("button", "btn ghost", t("saved.exportGpx"));
  expGpxBtn.type("button");
  expGpxBtn.onclick([this] {
    if (!host.currentGpsRecord) return;
    if (auto rec = host.currentGpsRecord()) {
      const bool ok = exportGpxFile(rec->title, RealWorldNavigator::toGpx(*rec), false);
      planStatusMsg = t(ok ? "saved.gpxOk" : "saved.gpxFail");
      fillPlan();
    }
  });
  utilRow.append(rainBtn, expGpxBtn);
  secPrec.append(utilRow);
  if (!planStatusMsg.empty()) secPrec.append(el("small", "bm-result", planStatusMsg));
  body.append(secPrec);

  // Footer: Start / Stop Live GPS Navigation
  if (!st.active) {
    El startBtn = el("button", "btn", t("gpsNav.startBtn"));
    startBtn.type("button");
    startBtn.disabled(!host.startGpsNav);
    startBtn.onclick([this] {
      std::vector<double> line;
      std::string title = t("gpsNav.freeTrack");
      std::string planId;
      int dayIdx = -1;
      if (tour) {
        line.assign(tour->line.begin(), tour->line.end());
        title = t("tourTitle");
      } else if (previewPlan && !previewPlan->days.empty()) {
        dayIdx = std::clamp(previewDayIndex >= 0 ? previewDayIndex : 0, 0, static_cast<int>(previewPlan->days.size()) - 1);
        line = previewPlan->days[static_cast<size_t>(dayIdx)].line;
        title = previewPlan->title + " - " + previewPlan->days[static_cast<size_t>(dayIdx)].title;
        planId = previewPlan->id;
      }
      startGpsForLine(line, plannerCfg.transport, title, planId, dayIdx);
    });
    go.append(startBtn);
  } else {
    El stopBtn = el("button", "btn", t("gpsNav.stopSaveBtn"));
    stopBtn.type("button");
    stopBtn.onclick([this] {
      if (host.stopGpsNav) host.stopGpsNav(true);
      planStatusMsg = t("gpsNav.savedTrack");
      fillPlan();
      redraw();
    });
    El homeFoot = el("button", "btn ghost bm-go-home-foot", "🏠 " + t("home.short"));
    homeFoot.type("button");
    homeFoot.disabled(homeRouting || !host.planHomeRoute);
    homeFoot.onclick([this] { runRouteHome().detach(); });
    El cntFoot = el("button", countingNow ? "btn ghost bm-count-toggle-foot" : "btn bm-count-toggle-foot",
                    countingNow ? ("⏸ " + t("gpsNav.pauseCountShort")) : ("▶ " + t("gpsNav.resumeCountShort")));
    cntFoot.type("button");
    cntFoot.onclick([this, countingNow] { setCountUnique(!countingNow); });
    El lockNow = el("button", "btn ghost", "🔒 " + t("rainLock.short"));
    lockNow.type("button");
    lockNow.onclick([this] { setRainLocked(true); });
    go.append(stopBtn, cntFoot, homeFoot, lockNow);
  }
}

void BigMap::refreshGpsHud() {
  if (!node) return;
  // Sync permission state with live navigator status (e.g. if fix arrived or OS reported PERMISSION_DENIED)
  if (host.gpsNavState) {
    const LiveNavState st = host.gpsNavState();
    const std::string prevPerm = gpsPermState;
    if (st.hasFix) gpsPermState = "granted";
    else if (st.errorCode == 1) gpsPermState = "denied";
    if (prevPerm != gpsPermState && !planBox.hidden() && planTab == "gps") {
      fillPlan();
    }
  }
  if (rainLocked && rainHudBox) renderGpsHudInto(rainHudBox, true);
  if (!planBox.hidden() && planTab == "gps" && gpsHudBox) renderGpsHudInto(gpsHudBox, false);
  // Follow live GPS position on map when enabled
  if (host.gpsNavState) {
    const LiveNavState st = host.gpsNavState();
    const GpsTrackerConfig gcfg = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
    if (st.active && st.hasFix && gcfg.followOnMap) {
      cx = st.x;
      cz = st.z;
    }
  }
  redraw();
}

// -----------------------------------------------------------------------------
// Tab 5: Comprehensive Planner, Cyclist Safety, GPS/IMU & Rain Lock Settings
// -----------------------------------------------------------------------------

void BigMap::fillPlanSettings(const dom::El& body, const dom::El& go) {
  GpsTrackerConfig gcfg = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();

  const auto saveGps = [this](const GpsTrackerConfig& next) {
    saveGpsConfig(next);
    if (host.setGpsConfig) host.setGpsConfig(next);
  };

  // 1. Cyclist Safety Mode Settings
  El secBike = el("div", "bm-sec");
  secBike.append(el("b", "", t("bikeSafe.title")), el("small", "", t("bikeSafe.desc")));
  {
    El l = el("label", "bm-check");
    El cb = el("input");
    cb.type("checkbox");
    cb.checked(plannerCfg.bikeSafety.enabled);
    cb.onchange([this, cb] {
      plannerCfg.bikeSafety.enabled = cb.checked();
      savePlannerSettings(plannerCfg);
    });
    l.append(cb, el("span", "", t("bikeSafe.enable")));
    secBike.append(l);
  }
  const auto addSlider = [&](const El& parent, const std::string& label, double val, double minV, double maxV, double step, std::function<void(double)> onCh) {
    El f = el("label", "bm-field");
    El valLbl = el("b", "", toFixed(val, step < 1.0 ? 1 : 0));
    El r = el("input");
    r.type("range");
    r.set("min", jsStr(minV));
    r.set("max", jsStr(maxV));
    r.set("step", jsStr(step));
    r.value(jsStr(val));
    r.on("input", [valLbl, r, step, onCh](dom::Event&) {
      const double v = jsNumber(r.value());
      valLbl.textContent(toFixed(v, step < 1.0 ? 1 : 0));
      onCh(v);
    });
    f.append(el("span", "", label), r, valLbl);
    parent.append(f);
  };
  addSlider(secBike, t("bikeSafe.avoidCrossings"), plannerCfg.bikeSafety.avoidMultiLaneCrossings, 0, 10, 1, [this](double v) {
    plannerCfg.bikeSafety.avoidMultiLaneCrossings = v;
    savePlannerSettings(plannerCfg);
  });
  addSlider(secBike, t("bikeSafe.preferSafe"), plannerCfg.bikeSafety.preferSafeCrossings, 0, 10, 1, [this](double v) {
    plannerCfg.bikeSafety.preferSafeCrossings = v;
    savePlannerSettings(plannerCfg);
  });
  addSlider(secBike, t("bikeSafe.preferCycle"), plannerCfg.bikeSafety.preferCycleInfra, 0, 10, 1, [this](double v) {
    plannerCfg.bikeSafety.preferCycleInfra = v;
    savePlannerSettings(plannerCfg);
  });
  addSlider(secBike, t("bikeSafe.avoidSpeed"), plannerCfg.bikeSafety.avoidHighSpeed, 0, 10, 1, [this](double v) {
    plannerCfg.bikeSafety.avoidHighSpeed = v;
    savePlannerSettings(plannerCfg);
  });
  addSlider(secBike, t("bikeSafe.maxSafeKmh"), plannerCfg.bikeSafety.maxSafeSpeedKmh, 20, 80, 10, [this](double v) {
    plannerCfg.bikeSafety.maxSafeSpeedKmh = v;
    savePlannerSettings(plannerCfg);
  });
  {
    El l = el("label", "bm-check");
    El cb = el("input");
    cb.type("checkbox");
    cb.checked(plannerCfg.bikeSafety.allowSafeBridgeRepeat);
    cb.onchange([this, cb] {
      plannerCfg.bikeSafety.allowSafeBridgeRepeat = cb.checked();
      savePlannerSettings(plannerCfg);
    });
    l.append(cb, el("span", "", t("bikeSafe.allowBridgeRepeat")));
    secBike.append(l);
  }
  secBike.append(el("b", "", t("planSpeed.title")));
  addSlider(secBike, t("planSpeed.ebike"), plannerCfg.ebikeSpeedKmh, 12, 55, 1, [this](double v) {
    plannerCfg.ebikeSpeedKmh = std::clamp(v, 12.0, 55.0);
    savePlannerSettings(plannerCfg);
  });
  addSlider(secBike, t("planSpeed.custom"), plannerCfg.customSpeedKmh, 0, 120, 1, [this](double v) {
    plannerCfg.customSpeedKmh = std::clamp(v, 0.0, 120.0);
    savePlannerSettings(plannerCfg);
  });
  addSlider(secBike, t("planSpeed.batteryWh"), plannerCfg.ebikeBatteryWh, 200, 1500, 50, [this](double v) {
    plannerCfg.ebikeBatteryWh = std::clamp(v, 200.0, 1500.0);
    savePlannerSettings(plannerCfg);
  });
  addSlider(secBike, t("gpsNav.returnBufferMin"), plannerCfg.returnBufferMin, 2, 30, 1, [this](double v) {
    plannerCfg.returnBufferMin = std::clamp(v, 2.0, 30.0);
    savePlannerSettings(plannerCfg);
    syncGpsHomeAndBudget();
  });

  // 2. GPS & 3D IMU Telemetry Precision Settings
  El secGps = el("div", "bm-sec");
  secGps.append(el("b", "", t("gpsNav.settingsTitle")));
  {
    El f = el("label", "bm-field");
    f.append(el("span", "", t("gpsNav.pollInterval")));
    El sel = el("select");
    for (const int ms : {0, 100, 200, 500, 1000, 2000, 5000, 10000}) {
      El op = el("option", "", ms == 0 ? t("gpsNav.continuous") : (std::to_string(ms) + " ms"));
      op.value(std::to_string(ms));
      if (gcfg.pollIntervalMs == ms) op.set("selected", true);
      sel.append(op);
    }
    sel.onchange([this, sel, saveGps] {
      GpsTrackerConfig next = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
      next.pollIntervalMs = std::atoi(sel.value().c_str());
      if (next.pollIntervalMs <= 250) {
        next.highAccuracy = true;
        next.logImu = true;
      }
      saveGps(next);
      fillPlan();
    });
    f.append(sel);
    secGps.append(f);
  }
  {
    El f = el("label", "bm-field");
    f.append(el("span", "", t("gpsNav.imuRate")));
    El sel = el("select");
    for (const int hz : {10, 25, 50, 100}) {
      El op = el("option", "", std::to_string(hz) + " Hz");
      op.value(std::to_string(hz));
      if (gcfg.imuRateHz == hz) op.set("selected", true);
      sel.append(op);
    }
    sel.onchange([this, sel, saveGps] {
      GpsTrackerConfig next = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
      next.imuRateHz = std::atoi(sel.value().c_str());
      saveGps(next);
    });
    f.append(sel);
    secGps.append(f);
  }
  addSlider(secGps, t("gpsNav.minDistM"), gcfg.minDistanceM, 0, 15, 0.5, [this, saveGps](double v) {
    GpsTrackerConfig next = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
    next.minDistanceM = v;
    saveGps(next);
  });
  addSlider(secGps, t("gpsNav.maxAccM"), gcfg.maxAccuracyM, 0, 120, 10, [this, saveGps](double v) {
    GpsTrackerConfig next = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
    next.maxAccuracyM = v;
    saveGps(next);
  });
  addSlider(secGps, t("gpsNav.autoRecalcM"), gcfg.autoRecalcOffRouteM, 0, 150, 15, [this, saveGps](double v) {
    GpsTrackerConfig next = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
    next.autoRecalcOffRouteM = v;
    saveGps(next);
  });

  const auto addGpsToggle = [&](bool GpsTrackerConfig::* field, const std::string& lbl) {
    El l = el("label", "bm-check");
    El cb = el("input");
    cb.type("checkbox");
    cb.checked(gcfg.*field);
    cb.onchange([this, field, cb, saveGps] {
      GpsTrackerConfig next = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
      next.*field = cb.checked();
      saveGps(next);
    });
    l.append(cb, el("span", "", lbl));
    secGps.append(l);
  };
  addGpsToggle(&GpsTrackerConfig::highAccuracy, t("gpsNav.highAcc"));
  addGpsToggle(&GpsTrackerConfig::logImu, t("gpsNav.logImu"));
  addGpsToggle(&GpsTrackerConfig::voiceGuidance, t("gpsNav.voice"));
  addGpsToggle(&GpsTrackerConfig::followOnMap, t("gpsNav.followMap"));
  addGpsToggle(&GpsTrackerConfig::autoPause, t("gpsNav.autoPause"));
  addGpsToggle(&GpsTrackerConfig::keepScreenOn, t("gpsNav.keepScreenOn"));

  // 3. Panel display (forced vertical mode & scale), Rain Lock & Account Sync
  El secSync = el("div", "bm-sec");
  secSync.append(el("b", "", t("planView.title")));
  {
    El l = el("label", "bm-check");
    El cb = el("input");
    cb.type("checkbox");
    cb.checked(plannerCfg.panelVertical);
    cb.onchange([this, cb] { setPlanVertical(cb.checked()); });
    l.append(cb, el("span", "", t("planView.vertical")));
    secSync.append(l);
  }
  addSlider(secSync, t("planView.scaleLabel"), std::round(plannerCfg.panelScale * 100.0), 70, 160, 5, [this](double pct) {
    plannerCfg.panelScale = std::clamp(pct / 100.0, 0.70, 1.60);
    savePlannerSettings(plannerCfg);
    applyPlanViewPrefs();
  });
  {
    El l = el("label", "bm-check");
    El cb = el("input");
    cb.type("checkbox");
    cb.checked(plannerCfg.panelTransparent);
    cb.onchange([this, cb] { setPlanTransparent(cb.checked()); });
    l.append(cb, el("span", "", t("planView.transparent")));
    secSync.append(l);
  }
  addSlider(secSync, t("planView.bgOpacity"), std::round(plannerCfg.panelBgOpacity * 100.0), 25, 95, 5, [this](double pct) {
    setPlanBgOpacity(pct / 100.0);
  });
  // 3.0.4: Flexible "Go Home" navigator settings
  secSync.append(el("b", "", "🏠 " + t("home.settingsTitle")));
  {
    AddressPickerOptions<PlaceHit> ho;
    ho.placeholder = t("home.addrPlaceholder");
    ho.loading = t("realityLoading");
    ho.none = t("addressNone");
    ho.load = [this] { return loadSearch(); };
    ho.near = [this]() -> std::optional<AddressIndex::Near> {
      const BigMapHost::Car c = host.car();
      return AddressIndex::Near{c.x, c.z};
    };
    ho.online = [this](std::string q) { return searchOnline(std::move(q)); };
    ho.onlineOn = [this] { return prefs.online; };
    ho.onlineNote = t("map2.onlineCredit");
    ho.searching = t("map2.searching");
    ho.dim = [](const PlaceHit& h) { return h.what == "far" || h.what == "region" || h.what == "line"; };
    ho.pick = [this](const PlaceHit& hit) {
      if (hit.what == "far" || hit.what == "region" || hit.what == "line") return;
      SpawnJson sp;
      if (host.spotAt) {
        if (auto snapped = host.spotAt(hit.x, hit.z)) sp = *snapped;
      }
      if (sp.kind.empty()) {
        sp.x = hit.x;
        sp.z = hit.z;
        sp.kind = "street";
      }
      if (!hit.label.empty()) sp.name = hit.label;
      else if (sp.name.empty()) sp.name = t("home.defaultName");
      plannerCfg.home.hasHome = true;
      plannerCfg.home.spot = sp;
      savePlannerSettings(plannerCfg);
      planStatusMsg = t("home.savedOk", {{"name", sp.name}});
      fillPlan();
      redraw();
    };
    const AddressPicker homePick = addressPicker<PlaceHit>(std::move(ho));
    homePick.node.addClass("bm-home-addr");
    secSync.append(homePick.node);
  }
  {
    El hRow = el("div", "bm-row");
    El pBtn = el("button", "btn ghost", t("home.pickOnMap"));
    pBtn.type("button");
    pBtn.onclick([this] {
      mapPickPurpose = "setHome";
      planBox.hidden(true);
      note(t("home.tapMapPrompt"));
    });
    El uBtn = el("button", "btn ghost", t("home.useHere"));
    uBtn.type("button");
    uBtn.onclick([this] { setHomeFromCurrentPosition(); });
    hRow.append(pBtn, uBtn);
    if (plannerCfg.home.hasHome) {
      El clrBtn = el("button", "btn ghost", t("home.clearBtn"));
      clrBtn.type("button");
      clrBtn.onclick([this] {
        plannerCfg.home.hasHome = false;
        plannerCfg.home.spot = SpawnJson{};
        savePlannerSettings(plannerCfg);
        fillPlan();
        redraw();
      });
      hRow.append(clrBtn);
    }
    secSync.append(hRow);
  }
  {
    El f = el("label", "bm-field");
    f.append(el("span", "", t("home.priorityLabel")));
    El sel = el("select");
    for (const auto& [pId, pKey] : std::array<std::pair<const char*, const char*>, 4>{
             {{"fastest", "home.prioFastest"},
              {"shortest", "home.prioShortest"},
              {"balanced", "home.prioBalanced"},
              {"unique", "home.prioUnique"}}}) {
      El op = el("option", "", t(pKey));
      op.value(pId);
      if (plannerCfg.home.priority == pId) op.set("selected", true);
      sel.append(op);
    }
    sel.onchange([this, sel] {
      plannerCfg.home.priority = sel.value();
      savePlannerSettings(plannerCfg);
    });
    f.append(sel);
    secSync.append(f);
  }
  addSlider(secSync, t("home.uniqueWeight"), plannerCfg.home.uniqueWeight, 0, 10, 1, [this](double v) {
    plannerCfg.home.uniqueWeight = v;
    savePlannerSettings(plannerCfg);
  });
  addSlider(secSync, t("home.safetyWeight"), plannerCfg.home.safetyWeight, 0, 10, 1, [this](double v) {
    plannerCfg.home.safetyWeight = v;
    savePlannerSettings(plannerCfg);
  });
  addSlider(secSync, t("home.maxDetour"), plannerCfg.home.maxDetourFactor, 1.05, 2.0, 0.05, [this](double v) {
    plannerCfg.home.maxDetourFactor = std::clamp(v, 1.05, 2.0);
    savePlannerSettings(plannerCfg);
  });
  secSync.append(el("b", "", t("rainLock.syncTitle")));
  addSlider(secSync, t("rainLock.holdSec"), plannerCfg.rainLockHoldSec, 1.0, 4.0, 0.5, [this](double v) {
    plannerCfg.rainLockHoldSec = v;
    savePlannerSettings(plannerCfg);
  });
  {
    El l = el("label", "bm-check");
    El cb = el("input");
    cb.type("checkbox");
    cb.checked(plannerCfg.syncToAccount);
    cb.onchange([this, cb] {
      plannerCfg.syncToAccount = cb.checked();
      savePlannerSettings(plannerCfg);
    });
    l.append(cb, el("span", "", t("saved.syncPlans")));
    secSync.append(l);
  }
  addGpsToggle(&GpsTrackerConfig::syncToAccount, t("saved.syncTracks"));
  {
    El bkRow = el("div", "bm-row");
    El bkExp = el("button", "btn ghost", "💾 " + t("saved.exportBackup"));
    bkExp.type("button");
    bkExp.onclick([this] { exportBackupNow(); });
    El bkImp = el("button", "btn ghost", "📂 " + t("saved.importBackup"));
    bkImp.type("button");
    bkImp.onclick([this] { importBackupNow(); });
    bkRow.append(bkExp, bkImp);
    secSync.append(bkRow);
  }
  // Also attach sync section into colB
  El cols = el("div", "bm-plan-cols");
  El colB = el("div");
  colB.style("display", "grid");
  colB.style("gap", "8px");
  colB.append(secGps, secSync);
  cols.append(secBike, colB);
  body.append(cols);

  // Footer: Reset defaults
  El resetBtn = el("button", "btn ghost", t("gpsNav.resetDefaults"));
  resetBtn.type("button");
  resetBtn.onclick([this, saveGps] {
    plannerCfg = PlannerSettings{};
    savePlannerSettings(plannerCfg);
    saveGps(GpsTrackerConfig{});
    applyPlanViewPrefs();
    fillPlan();
  });
  go.append(resetBtn);
}

// -----------------------------------------------------------------------------
// Interactive Map Zone Selector + Canvas Rendering (Zone, Multi-Day, Live GPS)
// -----------------------------------------------------------------------------

void BigMap::setZoneSelectMode(bool on) {
  ensureZoneInit();
  zoneSelectMode = on;
  zoneDrag = 0;
  if (on) {
    planBox.hidden(true);
    spot.reset();
    spotBar.hidden(true);
    if (zoneBar) {
      zoneBar.hidden(false);
      updateZoneBar();
    }
  } else {
    if (zoneBar) zoneBar.hidden(true);
    planBox.hidden(false);
    planTab = "zone";
    fillPlan();
  }
  redraw();
}

void BigMap::updateZoneBar() {
  if (!zoneBar) return;
  zoneBar.replaceChildren();
  const ZoneRoadStats st = host.analyzeZone
                               ? host.analyzeZone(zoneSpec, plannerCfg.filters, plannerCfg.transport)
                               : ZoneRoadStats{};
  const std::string summary =
      zoneSpec.kind == "circle"
          ? ("R = " + toFixed(zoneSpec.radiusM * 0.001, 1) + " km · " + fmtKm(st.remainingM, host.lang()))
          : (zoneSpec.kind == "polygon"
                 ? (zoneSpec.name + " · " + toFixed(zoneSpec.areaSqKm, 1) + " km² · " + fmtKm(st.remainingM, host.lang()))
                 : (toFixed((zoneSpec.maxX - zoneSpec.minX) * 0.001, 1) + "×" +
                    toFixed((zoneSpec.maxZ - zoneSpec.minZ) * 0.001, 1) + " km · " + fmtKm(st.remainingM, host.lang())));
  zoneBar.append(el("b", "", t("zone.dragHint")), el("small", "", summary));
  El doneBtn = el("button", "btn", t("zone.donePick"));
  doneBtn.type("button");
  doneBtn.onclick([this] { setZoneSelectMode(false); });
  zoneBar.append(doneBtn);
}

int BigMap::hitZoneHandle(double px, double py) const {
  if (!zoneSelectMode || !canvas) return 0;
  if (zoneSpec.kind == "polygon") return 0;
  const dom::Rect r = canvas.el().getBoundingClientRect();
  if (zoneSpec.kind == "circle") {
    const double scx = r.left + r.width / 2.0 + (zoneSpec.cx - cx) * scale;
    const double scy = r.top + r.height / 2.0 + (zoneSpec.cz - cz) * scale;
    const double radPx = zoneSpec.radiusM * scale;
    const double d = std::hypot(px - scx, py - scy);
    if (std::abs(d - radPx) <= 22.0) return 6;  // drag radius rim
    if (d <= radPx) return 5;                   // drag circle center
    return 0;
  }
  const double sx0 = r.left + r.width / 2.0 + (zoneSpec.minX - cx) * scale;
  const double sx1 = r.left + r.width / 2.0 + (zoneSpec.maxX - cx) * scale;
  const double sy0 = r.top + r.height / 2.0 + (zoneSpec.minZ - cz) * scale;
  const double sy1 = r.top + r.height / 2.0 + (zoneSpec.maxZ - cz) * scale;
  const std::array<std::pair<double, double>, 4> corners = {{{sx0, sy0}, {sx1, sy0}, {sx0, sy1}, {sx1, sy1}}};
  for (int i = 0; i < 4; ++i) {
    if (std::hypot(px - corners[static_cast<size_t>(i)].first, py - corners[static_cast<size_t>(i)].second) <= 24.0) {
      return i + 1;
    }
  }
  if (px >= sx0 && px <= sx1 && py >= sy0 && py <= sy1) return 5;
  return 0;
}

void BigMap::drawZoneOverlay(const Ctx2D& g, double W, double H, double s) {
  if (!zoneInit) return;
  const bool showZone = zoneSelectMode || (!planBox.hidden() && planTab == "zone");
  if (!showZone) return;
  const auto sx = [&](double x) { return W / 2.0 + (x - cx) * s; };
  const auto sy = [&](double z) { return H / 2.0 + (z - cz) * s; };
  g.save();
  if (zoneSpec.kind == "circle") {
    const double rx = sx(zoneSpec.cx);
    const double ry = sy(zoneSpec.cz);
    const double rp = std::max(8.0, zoneSpec.radiusM * s);
    g.fillStyle("rgba(46, 230, 107, 0.14)");
    g.beginPath();
    g.arc(rx, ry, rp, 0, M_PI * 2);
    g.fill();
    g.strokeStyle("#2ee66b");
    g.lineWidth(2.5);
    g.setLineDash({10, 6});
    g.stroke();
    g.setLineDash({});
    // Center dot + east radius handle
    g.fillStyle("#ffffff");
    g.strokeStyle("#0a1929");
    g.lineWidth(2);
    g.beginPath();
    g.arc(rx, ry, 5, 0, M_PI * 2);
    g.fill();
    g.stroke();
    g.beginPath();
    g.arc(rx + rp, ry, 7, 0, M_PI * 2);
    g.fill();
    g.stroke();
  } else if (zoneSpec.kind == "polygon" && !zoneSpec.polygons.empty()) {
    for (const ZonePolygon& poly : zoneSpec.polygons) {
      if (poly.outer.size() < 6) continue;
      g.beginPath();
      for (size_t i = 0; i + 1 < poly.outer.size(); i += 2) {
        const double px = sx(poly.outer[i]), py = sy(poly.outer[i + 1]);
        if (i == 0) g.moveTo(px, py);
        else g.lineTo(px, py);
      }
      g.closePath();
      g.fillStyle("rgba(46, 230, 107, 0.14)");
      g.fill();
      g.strokeStyle("#2ee66b");
      g.lineWidth(2.75);
      g.setLineDash({10, 5});
      g.stroke();
      g.setLineDash({});
      // Draw inner holes (enclaves excluded from the city boundary)
      for (const auto& hole : poly.holes) {
        if (hole.size() < 6) continue;
        g.beginPath();
        for (size_t i = 0; i + 1 < hole.size(); i += 2) {
          const double px = sx(hole[i]), py = sy(hole[i + 1]);
          if (i == 0) g.moveTo(px, py);
          else g.lineTo(px, py);
        }
        g.closePath();
        g.strokeStyle("#ff8a3d");
        g.lineWidth(2.0);
        g.setLineDash({6, 4});
        g.stroke();
        g.setLineDash({});
      }
    }
    // Centroid pin & city name badge
    const double rx = sx(zoneSpec.cx), ry = sy(zoneSpec.cz);
    g.fillStyle("#ffffff");
    g.strokeStyle("#0a1929");
    g.lineWidth(2);
    g.beginPath();
    g.arc(rx, ry, 5, 0, M_PI * 2);
    g.fill();
    g.stroke();
  } else {
    const double x0 = sx(zoneSpec.minX), x1 = sx(zoneSpec.maxX);
    const double y0 = sy(zoneSpec.minZ), y1 = sy(zoneSpec.maxZ);
    g.fillStyle("rgba(46, 230, 107, 0.14)");
    g.fillRect(x0, y0, x1 - x0, y1 - y0);
    g.strokeStyle("#2ee66b");
    g.lineWidth(2.5);
    g.setLineDash({10, 6});
    g.strokeRect(x0, y0, x1 - x0, y1 - y0);
    g.setLineDash({});
    for (const auto& [hx, hy] : std::array<std::pair<double, double>, 4>{{{x0, y0}, {x1, y0}, {x0, y1}, {x1, y1}}}) {
      g.fillStyle("#ffffff");
      g.strokeStyle("#0a1929");
      g.lineWidth(2);
      g.fillRect(hx - 5, hy - 5, 10, 10);
      g.strokeRect(hx - 5, hy - 5, 10, 10);
    }
  }
  g.restore();
}

void BigMap::drawMultiDayAndGps(const Ctx2D& g, double W, double H, double s) {
  const auto sx = [&](double x) { return W / 2.0 + (x - cx) * s; };
  const auto sy = [&](double z) { return H / 2.0 + (z - cz) * s; };

  // 0. 3.0.5: Fog-of-War Zone Coverage overlay (remaining uncovered streets in orange, covered in green)
  if (showCoverageOverlay) {
    if (!coverageCache) refreshCoverageCache();
    if (coverageCache) {
      const auto drawSegs = [&](const std::vector<float>& segs, const char* col, double width, double alpha) {
        if (segs.size() < 4) return;
        g.save();
        g.strokeStyle(col);
        g.lineWidth(width);
        g.globalAlpha(alpha);
        g.lineCap("round");
        g.beginPath();
        for (size_t i = 0; i + 3 < segs.size(); i += 4) {
          g.moveTo(sx(segs[i]), sy(segs[i + 1]));
          g.lineTo(sx(segs[i + 2]), sy(segs[i + 3]));
        }
        g.stroke();
        g.restore();
      };
      drawSegs(coverageCache->remainingSegs, "#ff8a3d", 3.4, 0.86);
      drawSegs(coverageCache->coveredSegs, "#2ee66b", 2.8, 0.78);
    }
  }

  // 0b. 3.0.5: Live freehand lasso polygon while user outlines a custom zone
  if (zoneDrawMode && lassoPoints.size() >= 4) {
    g.save();
    g.fillStyle("rgba(56, 182, 255, 0.16)");
    g.strokeStyle("#38b6ff");
    g.lineWidth(3.0);
    g.setLineDash({8, 5});
    g.beginPath();
    for (size_t i = 0; i + 1 < lassoPoints.size(); i += 2) {
      if (i == 0) g.moveTo(sx(lassoPoints[i]), sy(lassoPoints[i + 1]));
      else g.lineTo(sx(lassoPoints[i]), sy(lassoPoints[i + 1]));
    }
    g.closePath();
    g.fill();
    g.stroke();
    g.setLineDash({});
    g.restore();
  }

  // 0c. 3.0.5: User-blacklisted avoid areas (red crossed circles)
  if (!plannerCfg.avoidAreas.empty()) {
    g.save();
    for (const AvoidSpot& sp : plannerCfg.avoidAreas) {
      const double ax = sx(sp.x), ay = sy(sp.z);
      const double rp = std::max(10.0, sp.radiusM * s);
      g.fillStyle("rgba(255, 92, 92, 0.22)");
      g.strokeStyle("#ff5c5c");
      g.lineWidth(2.2);
      g.beginPath();
      g.arc(ax, ay, rp, 0, M_PI * 2);
      g.fill();
      g.stroke();
      g.beginPath();
      g.moveTo(ax - 5.5, ay - 5.5);
      g.lineTo(ax + 5.5, ay + 5.5);
      g.moveTo(ax + 5.5, ay - 5.5);
      g.lineTo(ax - 5.5, ay + 5.5);
      g.stroke();
    }
    g.restore();
  }

  // 1. Multi-day campaign preview lines (color-coded per day)
  if (previewPlan && !previewPlan->days.empty()) {
    g.save();
    g.lineCap("round");
    g.lineJoin("round");
    for (size_t di = 0; di < previewPlan->days.size(); ++di) {
      const DayPlan& dp = previewPlan->days[di];
      if (dp.line.size() < 4) continue;
      const bool sel = (previewDayIndex < 0 || previewDayIndex == static_cast<int>(di));
      g.strokeStyle(DAY_COLORS[di % 8]);
      g.globalAlpha(sel ? 0.9 : 0.25);
      g.lineWidth(sel ? 4.5 : 2.5);
      g.beginPath();
      for (size_t i = 0; i + 1 < dp.line.size(); i += 2) {
        if (i == 0) g.moveTo(sx(dp.line[i]), sy(dp.line[i + 1]));
        else g.lineTo(sx(dp.line[i]), sy(dp.line[i + 1]));
      }
      g.stroke();
    }
    g.restore();
  }

  // 2. Previewed recorded GPS track from Saved tab
  if (previewGpsLine && previewGpsLine->size() >= 4) {
    g.save();
    g.strokeStyle("#2ee66b");
    g.lineWidth(4.0);
    g.globalAlpha(0.9);
    g.beginPath();
    for (size_t i = 0; i + 1 < previewGpsLine->size(); i += 2) {
      if (i == 0) g.moveTo(sx((*previewGpsLine)[i]), sy((*previewGpsLine)[i + 1]));
      else g.lineTo(sx((*previewGpsLine)[i]), sy((*previewGpsLine)[i + 1]));
    }
    g.stroke();
    g.restore();
  }

  // 3. Live real-world GPS breadcrumb trail (counted in bright teal, uncounted in dashed slate) + accuracy halo + puck
  const auto drawSegmentedTrail = [&](const std::vector<double>& line, const char* color, double width, double alpha, bool dashed) {
    if (line.size() < 4) return;
    g.save();
    g.strokeStyle(color);
    g.lineWidth(width);
    g.globalAlpha(alpha);
    if (dashed) g.setLineDash({6, 6});
    g.beginPath();
    bool penDown = false;
    for (size_t i = 0; i + 1 < line.size(); i += 2) {
      if (!std::isfinite(line[i]) || !std::isfinite(line[i + 1])) {
        penDown = false;
        continue;
      }
      if (!penDown) {
        g.moveTo(sx(line[i]), sy(line[i + 1]));
        penDown = true;
      } else {
        g.lineTo(sx(line[i]), sy(line[i + 1]));
      }
    }
    g.stroke();
    if (dashed) g.setLineDash({});
    g.restore();
  };
  if (host.gpsCountedLine || host.gpsUncountedLine) {
    if (host.gpsUncountedLine) drawSegmentedTrail(host.gpsUncountedLine(), "#94a3b8", 3.5, 0.78, true);
    if (host.gpsCountedLine) drawSegmentedTrail(host.gpsCountedLine(), "#00f0a8", 4.0, 0.92, false);
  } else if (host.gpsRecordedLine) {
    drawSegmentedTrail(host.gpsRecordedLine(), "#00f0a8", 4.0, 0.92, false);
  }
  if (host.gpsNavState) {
    const LiveNavState st = host.gpsNavState();
    if (st.active && st.hasFix) {
      const double gx = sx(st.x);
      const double gy = sy(st.z);
      g.save();
      if (st.accuracyM > 1.0) {
        g.fillStyle("rgba(56, 182, 255, 0.18)");
        g.strokeStyle("rgba(56, 182, 255, 0.55)");
        g.lineWidth(1.5);
        g.beginPath();
        g.arc(gx, gy, std::clamp(st.accuracyM * s, 8.0, 160.0), 0, M_PI * 2);
        g.fill();
        g.stroke();
      }
      if (st.hasHeading) {
        const double rad = (st.headingDeg - 90.0) * M_PI / 180.0;
        g.fillStyle("rgba(56, 182, 255, 0.45)");
        g.beginPath();
        g.moveTo(gx, gy);
        g.arc(gx, gy, 24.0, rad - 0.45, rad + 0.45);
        g.closePath();
        g.fill();
      }
      g.fillStyle("#1d9bf0");
      g.strokeStyle("#ffffff");
      g.lineWidth(3.0);
      g.beginPath();
      g.arc(gx, gy, 8.5, 0, M_PI * 2);
      g.fill();
      g.stroke();
      g.restore();
    }
  }
  // 4. Saved Home marker pin on the map
  if (plannerCfg.home.hasHome) {
    const double hx = sx(plannerCfg.home.spot.x);
    const double hy = sy(plannerCfg.home.spot.z);
    g.save();
    g.fillStyle("#2ee66b");
    g.strokeStyle("#ffffff");
    g.lineWidth(2.5);
    g.beginPath();
    g.arc(hx, hy, 10.0, 0, M_PI * 2);
    g.fill();
    g.stroke();
    // Simple crisp house roof + base inside the pin
    g.fillStyle("#06131c");
    g.beginPath();
    g.moveTo(hx, hy - 5.5);
    g.lineTo(hx + 5.5, hy);
    g.lineTo(hx + 3.5, hy);
    g.lineTo(hx + 3.5, hy + 4.5);
    g.lineTo(hx - 3.5, hy + 4.5);
    g.lineTo(hx - 3.5, hy);
    g.lineTo(hx - 5.5, hy);
    g.closePath();
    g.fill();
    g.restore();
  }
}

// -----------------------------------------------------------------------------
// Rain / Touch Screen Lock Shield
// -----------------------------------------------------------------------------

void BigMap::setRainLocked(bool on) {
  if (!rainLockOverlay) return;
  if (on == rainLocked) return;
  rainLocked = on;
  cancelRainHold();
  if (on) {
    rainWasPlanOpen = planBox && !planBox.hidden();
    if (planBox) planBox.hidden(true);
    if (rainHudBox) renderGpsHudInto(rainHudBox, true);
  } else {
    if (rainWasPlanOpen && planBox) {
      planBox.hidden(false);
      fillPlan();
    }
    rainWasPlanOpen = false;
  }
  rainLockOverlay.hidden(!on);
}

void BigMap::startRainHold(int pointerId, double px, double py) {
  if (!rainLocked) return;
  rainHolding = true;
  rainHoldPointerId = pointerId;
  rainHoldStartMs = plat::nowMs();
  rainHoldDownX = px;
  rainHoldDownY = py;
  if (rainFillEl) rainFillEl.style("width", "0%");
  tickRainHold();
}

void BigMap::cancelRainHold() {
  rainHolding = false;
  rainHoldPointerId = -1;
  if (rainHoldRaf) {
    plat::cancelAnimationFrame(rainHoldRaf);
    rainHoldRaf = 0;
  }
  if (rainFillEl) rainFillEl.style("width", "0%");
}

void BigMap::tickRainHold() {
  if (!rainHolding || !rainLocked) return;
  const double needMs = std::clamp(plannerCfg.rainLockHoldSec, 1.0, 5.0) * 1000.0;
  const double pct = std::clamp((plat::nowMs() - rainHoldStartMs) / needMs, 0.0, 1.0);
  if (rainFillEl) rainFillEl.style("width", jsStr(std::round(pct * 100.0)) + "%");
  if (pct >= 1.0) {
    setRainLocked(false);
    return;
  }
  const std::shared_ptr<bool> guard = alive;
  rainHoldRaf = plat::requestAnimationFrame([this, guard](double) {
    rainHoldRaf = 0;
    if (*guard) tickRainHold();
  });
}

}  // namespace fs
