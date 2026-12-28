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
#include <limits>
#include <unordered_map>

#include "core/js.h"
#include "geo/utm.h"
#include "platform/frame.h"
#include "platform/geolocation.h"
#include "platform/perflog.h"
#include "platform/plat.h"
#include "platform/sensors.h"
#include "ui/mapwindow.h"

namespace fs {

using dom::El;
using dom::el;

namespace {

// 3.1.6: 16 maximally distinct bright high-contrast colors for multi-route batches (City 50 km),
// paired with golden-angle HSL synthesis for 17+ routes so every single loop pops unmistakably on the map.
constexpr const char* ROUTE_BATCH_PALETTE[16] = {
    "#00d4ff", "#ff3b7f", "#39ff14", "#ff8c00",
    "#ffd60a", "#b44cff", "#ff2e2e", "#00f5b8",
    "#ff55e6", "#3b82f6", "#c8ff00", "#ff6b57",
    "#14b8a6", "#fbbf24", "#a855f7", "#22c55e",
};

void hslToRgb(double hDeg, double s, double l, float& r, float& g, float& b) {
  const double h = std::fmod(std::fmod(hDeg, 360.0) + 360.0, 360.0) / 60.0;
  const double c = (1.0 - std::abs(2.0 * l - 1.0)) * s;
  const double x = c * (1.0 - std::abs(std::fmod(h, 2.0) - 1.0));
  double r1 = 0, g1 = 0, b1 = 0;
  if (h < 1.0) { r1 = c; g1 = x; }
  else if (h < 2.0) { r1 = x; g1 = c; }
  else if (h < 3.0) { g1 = c; b1 = x; }
  else if (h < 4.0) { g1 = x; b1 = c; }
  else if (h < 5.0) { r1 = x; b1 = c; }
  else { r1 = c; b1 = x; }
  const double m = l - c * 0.5;
  r = static_cast<float>(std::clamp(r1 + m, 0.0, 1.0));
  g = static_cast<float>(std::clamp(g1 + m, 0.0, 1.0));
  b = static_cast<float>(std::clamp(b1 + m, 0.0, 1.0));
}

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

std::string fmtArrivalClock(double etaSec) {
  const double nowMs = plat::dateMs();
  if (nowMs <= 0.0 || !std::isfinite(etaSec) || etaSec < 1.0) return "";
  const std::time_t arr = static_cast<std::time_t>((nowMs * 0.001) + etaSec);
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &arr);
#else
  localtime_r(&arr, &tm);
#endif
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
  return buf;
}

double wrapDeg180(double d) {
  while (d > 180.0) d -= 360.0;
  while (d <= -180.0) d += 360.0;
  return d;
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

/** 3.1.3: Human-readable geolocation freshness indicator (e.g. "GPS · 2 s" or "⚠ Stale · 42 s"). */
std::string fmtFixAge(double ageSec, bool stale, bool simulating, const std::string& lang) {
  if (simulating) return "🧪 " + tr("navView.testBadge", lang);
  if (!std::isfinite(ageSec) || ageSec < 0.0) return "📡 " + tr("gpsNav.waitingFix", lang);
  const int sec = std::max(0, static_cast<int>(std::lround(ageSec)));
  std::string age;
  if (sec < 60) {
    age = tr("gpsNav.fixAgeSec", lang, {{"s", static_cast<double>(sec)}});
  } else {
    age = tr("gpsNav.fixAgeMin", lang, {{"m", static_cast<double>(sec / 60)}, {"s", static_cast<double>(sec % 60)}});
  }
  if (stale) return "⚠ " + tr("gpsNav.fixStale", lang, {{"age", age}});
  return "📡 " + age;
}

int tiltToDegrees(double tilt01) {
  return static_cast<int>(std::lround(std::clamp(tilt01, 0.0, 1.0) * 60.0));
}

}  // namespace

std::string formatRouteTimecode(int minute) {
  const int m = std::max(0, minute);
  if (m < 60) return std::to_string(m) + "m";
  const int h = m / 60;
  const int rem = m % 60;
  if (rem == 0) return std::to_string(h) + "h";
  return std::to_string(h) + "h" + (rem < 10 ? "0" : "") + std::to_string(rem);
}

std::vector<RouteTimecode> extractRouteTimecodes(const std::vector<double>& worldLine,
                                                 const std::vector<float>& screenLine,
                                                 double estSeconds, double fallbackSpeedKmh,
                                                 double W, double H, bool offsetStart) {
  std::vector<RouteTimecode> out;
  const size_t nPts = std::min(worldLine.size(), screenLine.size()) / 2;
  if (nPts < 2) return out;

  std::vector<double> cumW(nPts, 0.0);
  double totalScreenPx = 0.0;
  for (size_t i = 1; i < nPts; ++i) {
    const double wx0 = worldLine[(i - 1) * 2], wz0 = worldLine[(i - 1) * 2 + 1];
    const double wx1 = worldLine[i * 2], wz1 = worldLine[i * 2 + 1];
    const double sx0 = screenLine[(i - 1) * 2], sy0 = screenLine[(i - 1) * 2 + 1];
    const double sx1 = screenLine[i * 2], sy1 = screenLine[i * 2 + 1];
    double dw = 0.0;
    if (std::isfinite(wx0) && std::isfinite(wz0) && std::isfinite(wx1) && std::isfinite(wz1)) {
      dw = std::hypot(wx1 - wx0, wz1 - wz0);
    }
    cumW[i] = cumW[i - 1] + dw;
    if (std::isfinite(sx0) && std::isfinite(sy0) && std::isfinite(sx1) && std::isfinite(sy1)) {
      totalScreenPx += std::hypot(sx1 - sx0, sy1 - sy0);
    }
  }

  const double totalWorldM = cumW.back();
  if (totalWorldM < 25.0 || totalScreenPx < 24.0) return out;

  const double speedMs = std::max(3.0, fallbackSpeedKmh) / 3.6;
  const double totalSec = (estSeconds > 1.0 && std::isfinite(estSeconds)) ? estSeconds : (totalWorldM / speedMs);
  const double totalMin = totalSec / 60.0;
  if (totalMin < 0.5) return out;

  const double pxPerMin = totalScreenPx / std::max(0.5, totalMin);
  static constexpr int kSteps[] = {1, 2, 5, 10, 15, 30, 60};
  int stepMin = 60;
  for (int cand : kSteps) {
    if (static_cast<double>(cand) * pxPerMin >= 54.0) {
      stepMin = cand;
      break;
    }
  }

  auto sampleAtWorldDist = [&](double targetW, double& sxOut, double& syOut) -> bool {
    const double clamped = std::clamp(targetW, 0.0, totalWorldM);
    auto it = std::lower_bound(cumW.begin(), cumW.end(), clamped);
    size_t idx = static_cast<size_t>(it - cumW.begin());
    if (idx == 0) {
      sxOut = screenLine[0];
      syOut = screenLine[1];
      return std::isfinite(sxOut) && std::isfinite(syOut);
    }
    if (idx >= nPts) idx = nPts - 1;
    const double d0 = cumW[idx - 1], d1 = cumW[idx];
    const double t = (d1 > d0 + 1e-6) ? std::clamp((clamped - d0) / (d1 - d0), 0.0, 1.0) : 0.0;
    const double x0 = screenLine[(idx - 1) * 2], y0 = screenLine[(idx - 1) * 2 + 1];
    const double x1 = screenLine[idx * 2], y1 = screenLine[idx * 2 + 1];
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) return false;
    sxOut = x0 + (x1 - x0) * t;
    syOut = y0 + (y1 - y0) * t;
    return true;
  };

  auto tryEmit = [&](double targetW, int minute, bool isStart, bool isEnd) {
    if (out.size() >= 90) return;
    double sx = 0.0, sy = 0.0;
    if (!sampleAtWorldDist(targetW, sx, sy)) return;
    if (sx < -24.0 || sx > W + 24.0 || sy < -16.0 || sy > H + 16.0) return;
    const double minSep = isStart ? 0.0 : 44.0;
    for (const RouteTimecode& prev : out) {
      if (std::hypot(sx - prev.sx, sy - prev.sy) < minSep) return;
    }
    out.push_back(RouteTimecode{sx, sy, minute, isStart, isEnd});
  };

  // Emit 0m start marker (nudged slightly forward along the ribbon on round trips so it clears the green S depot dot).
  const double startOffsetW = (offsetStart && totalScreenPx >= 60.0)
                                  ? std::min(totalWorldM * 0.08, (20.0 / std::max(1.0, totalScreenPx)) * totalWorldM)
                                  : 0.0;
  tryEmit(startOffsetW, 0, true, false);

  const int maxMin = static_cast<int>(std::floor(totalMin));
  for (int m = stepMin; m <= maxMin; m += stepMin) {
    const double targetW = (static_cast<double>(m) / totalMin) * totalWorldM;
    tryEmit(targetW, m, false, m == maxMin);
  }
  const int endMin = static_cast<int>(std::lround(totalMin));
  if (endMin > 0 && (out.empty() || out.back().minute != endMin)) {
    const double endW = offsetStart ? totalWorldM * 0.985 : totalWorldM;
    tryEmit(endW, endMin, false, true);
  }
  return out;
}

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
    plat::setScreenOrientation(plannerCfg.panelVertical ? "portrait" : "auto");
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
  redraw();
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
  invalidateZoneStatsCache();
  if (showCoverageOverlay && host.zoneCoverageOverlay && zoneSpec.valid()) {
    coverageCache = host.zoneCoverageOverlay(zoneSpec, plannerCfg.filters, plannerCfg.transport);
  } else {
    coverageCache.reset();
  }
}

void BigMap::invalidateZoneStatsCache() {
  cachedZoneStats.reset();
  cachedZoneStatsKey.clear();
}

void BigMap::setIncludeDeadEnds(bool on) {
  plannerCfg.filters.includeDeadEnds = on;
  savePlannerSettings(plannerCfg);
  if (host.tourPrefs && host.setTourPrefs) {
    TourPrefs tp = host.tourPrefs();
    if (tp.includeDeadEnds != on) {
      tp.includeDeadEnds = on;
      host.setTourPrefs(tp);
    }
  }
  invalidateZoneStatsCache();
}

void BigMap::onOsmBikePathsLoaded() {
  invalidateMapSnap();
  invalidateZoneStatsCache();
  if (showCoverageOverlay) refreshCoverageCache();
  if (planBox && !planBox.hidden()) fillPlan();
  redraw();
}

ZoneRoadStats BigMap::getCachedZoneStats(bool force) {
  if (!host.analyzeZone) return ZoneRoadStats{};
  char kbuf[256];
  const int fbits = (plannerCfg.filters.includeMotorway ? 1 : 0) |
                    (plannerCfg.filters.includeExpress ? 2 : 0) |
                    (plannerCfg.filters.includeMain ? 4 : 0) |
                    (plannerCfg.filters.includeResidential ? 8 : 0) |
                    (plannerCfg.filters.includeCycleways ? 16 : 0) |
                    (plannerCfg.filters.includeFootpaths ? 32 : 0) |
                    (plannerCfg.filters.includeService ? 64 : 0) |
                    (plannerCfg.filters.includeParkingAisles ? 1024 : 0) |
                    (plannerCfg.filters.includeTracks ? 128 : 0) |
                    (plannerCfg.filters.excludeAlreadyDriven ? 256 : 0) |
                    (plannerCfg.filters.strictEdgeOverlapMatch ? 2048 : 0) |
                    (plannerCfg.filters.includeDeadEnds ? 512 : 0) |
                    (plannerCfg.filters.stitchDisconnectedStubs ? 4096 : 0) |
                    (plannerCfg.filters.allowOneWayDeadEndUturn ? 8192 : 0) |
                    (plannerCfg.filters.includeMotorRestrictedForBike ? 16384 : 0);
  const int stitchR = static_cast<int>(std::llround(plannerCfg.filters.disconnectedStitchRadiusM));
  const int osmVer = (host.osmBikePaths && host.osmBikePaths()) ? host.osmBikePaths()->version : 0;
  size_t polyPts = 0;
  for (const ZonePolygon& zp : zoneSpec.polygons) polyPts += zp.outer.size();
  uint64_t avHash = 1469598103934665603ULL;
  auto mixAv = [&](uint64_t v) { avHash = (avHash ^ v) * 1099511628211ULL; };
  for (const AvoidRoad& ar : plannerCfg.avoidRoads) {
    mixAv(static_cast<uint64_t>(ar.edgeId + 1000003));
    mixAv(static_cast<uint64_t>(std::llround(ar.x)));
    mixAv(static_cast<uint64_t>(std::llround(ar.z)));
    mixAv(ar.entireStreet ? 1ULL : 2ULL);
  }
  for (const AvoidSpot& sp : plannerCfg.avoidAreas) {
    mixAv(static_cast<uint64_t>(std::llround(sp.x)));
    mixAv(static_cast<uint64_t>(std::llround(sp.z)));
    mixAv(static_cast<uint64_t>(std::llround(sp.radiusM)));
  }
  std::snprintf(kbuf, sizeof(kbuf), "%s|%.0f|%.0f|%.0f|%.0f|%.0f|%.0f|%.0f|%zu|%s|%d|%d|%s|%llu|%d|%llu",
                zoneSpec.kind.c_str(), zoneSpec.cx, zoneSpec.cz, zoneSpec.radiusM,
                zoneSpec.minX, zoneSpec.maxX, zoneSpec.minZ, zoneSpec.maxZ,
                polyPts, zoneSpec.boundarySource.c_str(), fbits, stitchR, plannerCfg.transport.c_str(),
                static_cast<unsigned long long>(gpsTracksRevision()), osmVer,
                static_cast<unsigned long long>(avHash));
  const std::string key(kbuf);
  if (!force && cachedZoneStats && cachedZoneStatsKey == key) {
    return *cachedZoneStats;
  }
  ZoneRoadStats st = host.analyzeZone(zoneSpec, plannerCfg.filters, plannerCfg.transport);
  cachedZoneStats = st;
  cachedZoneStatsKey = key;
  return st;
}

void BigMap::setBatchLinesHidden(bool hidden, bool notify) {
  batchLinesHidden = hidden;
  if (!hidden) batchLinesAutoHiddenForSign = false;
  if (hidden) {
    lastRouteBadges.clear();
    closeRoutePickPopup();
  }
  if (batchRoutesBarOpen) renderBatchRoutesBar();
  updateBatchReopenUi();
  if (notify) {
    showNavToast(t(hidden ? "batch.linesHiddenToast" : "batch.linesShownToast"), 1800.0);
  }
  redraw();
}

int BigMap::findAvoidRoadIndexNear(double wx, double wz, const std::string& streetName, int edgeId) const {
  int best = -1;
  double bestD = 26.0;
  for (size_t i = 0; i < plannerCfg.avoidRoads.size(); ++i) {
    const AvoidRoad& ar = plannerCfg.avoidRoads[i];
    if (edgeId >= 0 && ar.edgeId == edgeId) return static_cast<int>(i);
    if (ar.entireStreet && !streetName.empty() && !ar.name.empty() && ar.name == streetName) {
      return static_cast<int>(i);
    }
    const double d = std::hypot(ar.x - wx, ar.z - wz);
    if (d < bestD) {
      bestD = d;
      best = static_cast<int>(i);
    }
  }
  return best;
}

void BigMap::removeAvoidRoadAt(size_t idx, bool replanIfActive) {
  if (idx >= plannerCfg.avoidRoads.size()) return;
  const std::string removedName =
      !plannerCfg.avoidRoads[idx].name.empty() ? plannerCfg.avoidRoads[idx].name : t("avoid.roadDefault");
  plannerCfg.avoidRoads.erase(plannerCfg.avoidRoads.begin() + static_cast<long>(idx));
  savePlannerSettings(plannerCfg);
  invalidateZoneStatsCache();
  activeBatchBaseSig.clear();
  cachedBatchDeadOn.reset();
  cachedBatchDeadOff.reset();
  planStatusMsg = t("avoid.unblockedOk", {{"name", removedName}});
  showNavToast(planStatusMsg, 2200.0);
  if (replanIfActive && ((host.gpsNavState && host.gpsNavState().active) || routePreviewOpen)) {
    runLiveReplan(true, false).detach();
  }
  if (planBox && !planBox.hidden()) fillPlan();
  redraw();
}

void BigMap::toggleBlockRoadAt(double wx, double wz, const std::string& fallbackName, bool replanIfActive) {
  AvoidRoad ar;
  if (host.pickRoadAt) {
    if (auto picked = host.pickRoadAt(wx, wz, false)) ar = *picked;
  }
  const int existing = findAvoidRoadIndexNear(wx, wz, !ar.name.empty() ? ar.name : fallbackName, ar.edgeId);
  if (existing >= 0) {
    removeAvoidRoadAt(static_cast<size_t>(existing), replanIfActive);
    return;
  }
  if (ar.name.empty() && ar.edgeId < 0) {
    ar.x = wx;
    ar.z = wz;
    ar.x0 = wx - 16.0;
    ar.z0 = wz;
    ar.x1 = wx + 16.0;
    ar.z1 = wz;
    ar.name = !fallbackName.empty() ? fallbackName : t("avoid.roadDefault");
    ar.entireStreet = false;
  }
  addAvoidRoad(ar, replanIfActive);
  showNavToast(planStatusMsg, 2400.0);
  if (planBox && !planBox.hidden()) fillPlan();
  redraw();
}

void BigMap::addAvoidRoad(const AvoidRoad& ar, bool replanIfActive) {
  // Deduplicate by edgeId or matching street name
  for (const AvoidRoad& ex : plannerCfg.avoidRoads) {
    if (ar.entireStreet && ex.entireStreet && !ar.name.empty() && ex.name == ar.name) {
      planStatusMsg = t("avoid.roadAddedOk", {{"name", ar.name}});
      if (replanIfActive) runLiveReplan(true, false).detach();
      return;
    }
    if (!ar.entireStreet && ar.edgeId >= 0 && ex.edgeId == ar.edgeId) {
      planStatusMsg = t("avoid.roadAddedOk", {{"name", ar.name}});
      if (replanIfActive) runLiveReplan(true, false).detach();
      return;
    }
  }
  plannerCfg.avoidRoads.push_back(ar);
  savePlannerSettings(plannerCfg);
  invalidateZoneStatsCache();
  activeBatchBaseSig.clear();
  cachedBatchDeadOn.reset();
  cachedBatchDeadOff.reset();
  planStatusMsg = t("avoid.roadAddedOk", {{"name", !ar.name.empty() ? ar.name : t("avoid.roadDefault")}});
  if (replanIfActive) {
    if (host.gpsNavState && host.gpsNavState().active) {
      runLiveReplan(true, false).detach();
    } else if (routePreviewOpen) {
      runLiveReplan(true, false).detach();
    }
  }
}

void BigMap::appendScaleCorner(const dom::El& go) {
  const int scalePct = static_cast<int>(std::lround(plannerCfg.panelScale * 100.0));
  El sc = el("div", "bm-scale-corner");
  El zoomOut = el("button", "bm-tool bm-zoom-out", "−");
  zoomOut.type("button");
  zoomOut.title(t("planView.scaleDown") + " (" + std::to_string(scalePct) + "%)");
  zoomOut.setAttribute("aria-label", t("planView.scaleDown"));
  zoomOut.disabled(plannerCfg.panelScale <= 0.71);
  zoomOut.onclick([this] { setPlanScale(plannerCfg.panelScale - 0.10); });

  El zoomVal = el("button", "bm-tool bm-zoom-val", std::to_string(scalePct) + "%");
  zoomVal.type("button");
  zoomVal.title(t("planView.scaleReset"));
  zoomVal.setAttribute("aria-label", t("planView.scaleReset"));
  zoomVal.onclick([this] { setPlanScale(1.0); });

  El zoomIn = el("button", "bm-tool bm-zoom-in", "+");
  zoomIn.type("button");
  zoomIn.title(t("planView.scaleUp") + " (" + std::to_string(scalePct) + "%)");
  zoomIn.setAttribute("aria-label", t("planView.scaleUp"));
  zoomIn.disabled(plannerCfg.panelScale >= 1.59);
  zoomIn.onclick([this] { setPlanScale(plannerCfg.panelScale + 0.10); });

  sc.append(zoomOut, zoomVal, zoomIn);
  go.append(sc);
}

void BigMap::updateNavAccessButton() {
  if (!openNavTopBtn) return;
  const bool gpsOn = host.gpsNavState && host.gpsNavState().active;
  const bool hasRoute = tour.has_value() || (previewPlan && !previewPlan->days.empty()) || !stops.empty();
  openNavTopBtn.toggleClass("live", gpsOn);
  openNavTopBtn.toggleClass("ready", !gpsOn && hasRoute);
  openNavTopBtn.textContent(gpsOn ? ("🧭 " + t("navView.openMapBtn")) : ("🧭 " + t("navView.openBtn")));
}

bool BigMap::nav25dActive() const {
  // 3.0.8 / 3.1.3: Works both in Live Navigator and directly on the main map whenever 2.5D tilt is enabled.
  return navMapView ? navPitch25d : (navTiltTarget > 0.02);
}

double BigMap::activePitchScaleY() const {
  // 3.1.3: Wider continuous tilt range (1.0 flat 2D -> 0.48 steep 2.5D ~60 deg) so angle changes are clearly visible!
  return 1.0 - 0.52 * std::clamp(navTilt, 0.0, 1.0);
}

double BigMap::activePitchZoom() const {
  return 1.0 + 0.16 * std::clamp(navTilt, 0.0, 1.0);
}

double BigMap::activeEffScale() const {
  return scale * activePitchZoom();
}

void BigMap::animateNavTiltTo(double target, bool immediate) {
  const double clamped = std::clamp(target, 0.0, 1.0);
  if (navTiltRaf) {
    plat::cancelAnimationFrame(navTiltRaf);
    navTiltRaf = 0;
  }
  navTiltTarget = clamped;
  if (immediate || !node || std::abs(navTilt - clamped) <= 1e-3) {
    navTilt = clamped;
    navTiltStart = clamped;
    navTiltElapsedMs = navTiltDurationMs;
    if (navHorizonEl) {
      const bool showH = navTilt > 0.01;
      navHorizonEl.hidden(!showH);
      if (showH) navHorizonEl.style("opacity", toFixed(navTilt, 2));
    }
    return;
  }
  navTiltStart = navTilt;
  navTiltStartMs = plat::nowMs();
  navTiltLastMs = navTiltStartMs;
  navTiltElapsedMs = 0.0;
  const std::shared_ptr<bool> guard = alive;
  navTiltRaf = plat::requestAnimationFrame([this, guard](double) {
    navTiltRaf = 0;
    if (*guard) stepNavTilt();
  });
}

void BigMap::stepNavTilt() {
  if (!node) {
    navTilt = navTiltTarget;
    navTiltRaf = 0;
    return;
  }
  const double now = plat::nowMs();
  const double wallDt = now - navTiltLastMs;
  navTiltLastMs = now;
  // Use real wall-clock delta in production; advance smoothly by 20 ms per frame under frozen manualClock unit tests.
  navTiltElapsedMs += (wallDt > 0.5) ? std::min(wallDt, 80.0) : 20.0;
  const double u = std::clamp(navTiltElapsedMs / std::max(80.0, navTiltDurationMs), 0.0, 1.0);
  const double eased = (u < 0.5) ? (4.0 * u * u * u) : (1.0 - std::pow(-2.0 * u + 2.0, 3.0) * 0.5);
  navTilt = navTiltStart + (navTiltTarget - navTiltStart) * eased;
  if (navHorizonEl) {
    const bool showH = navTilt > 0.01;
    navHorizonEl.hidden(!showH);
    if (showH) navHorizonEl.style("opacity", toFixed(std::clamp(navTilt, 0.0, 1.0), 2));
  }
  if (u >= 1.0 || std::abs(navTilt - navTiltTarget) <= 1e-3) {
    navTilt = navTiltTarget;
    updateCompassButton();
    invalidateMapSnap();
    redraw();
    return;
  }
  redraw();
  const std::shared_ptr<bool> guard = alive;
  navTiltRaf = plat::requestAnimationFrame([this, guard](double) {
    navTiltRaf = 0;
    if (*guard) stepNavTilt();
  });
}

double BigMap::activeMapRotationRad() const {
  if (!navMapView || navNorthUp) return mapUserRotRad;
  return navSmoothHeadingDeg * (M_PI / 180.0) + mapUserRotRad;
}

void BigMap::setMapRotationRad(double rad) {
  double r = std::fmod(rad + M_PI, 2.0 * M_PI);
  if (r < 0.0) r += 2.0 * M_PI;
  r -= M_PI;
  if (std::abs(r) < 1e-4) r = 0.0;
  mapUserRotRad = r;
  updateCompassButton();
  invalidateMapSnap();
  redraw();
}

void BigMap::adjustTiltAngle(double delta) {
  const double next = std::clamp(navTilt + delta, 0.0, 1.0);
  if (navTiltRaf) {
    plat::cancelAnimationFrame(navTiltRaf);
    navTiltRaf = 0;
  }
  navTilt = next;
  navTiltStart = next;
  navTiltTarget = next;
  navPitch25d = next > 0.04;
  if (next >= 0.20) navTiltMax = next;
  syncNavCamMode();
  if (node) node.toggleClass("bm-nav-25d", nav25dActive());
  if (navHorizonEl) {
    const bool showH = navTilt > 0.01;
    navHorizonEl.hidden(!showH);
    if (showH) navHorizonEl.style("opacity", toFixed(std::clamp(navTilt, 0.0, 1.0), 2));
  }
  updateCompassButton();
  if (navMapView) {
    showNavToast(t("navView.tiltAngleToast", {{"deg", static_cast<double>(tiltToDegrees(navTilt))}}));
    renderNavMapOverlay();
  }
  invalidateMapSnap();
  redraw();
}

void BigMap::updateCompassButton() {
  if (compassBtn) {
    const double rotRad = activeMapRotationRad();
    const bool rotated = std::abs(rotRad) > 0.02;
    const int deg = static_cast<int>(std::lround(std::fmod(rotRad * (180.0 / M_PI) + 360.0, 360.0))) % 360;
    compassBtn.textContent(rotated ? ("N " + std::to_string(deg) + "°") : "N↑");
    compassBtn.toggleClass("on", rotated);
    compassBtn.setAttribute("aria-pressed", rotated ? "true" : "false");
  }
  if (tiltToolbarBtn) {
    const double showTilt = (navTiltTarget > 0.04) ? navTiltTarget : navTilt;
    const bool tiltedNow = showTilt > 0.04;
    tiltToolbarBtn.textContent(tiltedNow ? ("2.5D " + std::to_string(tiltToDegrees(showTilt)) + "°") : "2D");
    tiltToolbarBtn.toggleClass("on", tiltedNow);
    tiltToolbarBtn.setAttribute("aria-pressed", tiltedNow ? "true" : "false");
  }
}

double BigMap::activeAnchorYRatio() const {
  return 0.50 + 0.14 * std::clamp(navTilt, 0.0, 1.0);
}

std::pair<double, double> BigMap::worldToScreen(double wx, double wz, double W, double H) const {
  const double effS = activeEffScale();
  const double dx = (wx - cx) * effS;
  const double dz = (wz - cz) * effS;
  const double rotRad = activeMapRotationRad();
  const double ay = H * activeAnchorYRatio();
  const double pyScale = activePitchScaleY();
  if (std::abs(rotRad) <= 1e-4) {
    return {W * 0.5 + dx, ay + dz * pyScale};
  }
  const double c = std::cos(-rotRad);
  const double sn = std::sin(-rotRad);
  return {W * 0.5 + dx * c - dz * sn, ay + (dx * sn + dz * c) * pyScale};
}

std::pair<double, double> BigMap::screenToWorld(double px, double py, double W, double H) const {
  const double effS = activeEffScale();
  const double pyScale = activePitchScaleY();
  const double rx = px - W * 0.5;
  const double ry = (py - H * activeAnchorYRatio()) / pyScale;
  const double rotRad = activeMapRotationRad();
  if (std::abs(rotRad) <= 1e-4) {
    return {cx + rx / effS, cz + ry / effS};
  }
  const double c = std::cos(rotRad);
  const double sn = std::sin(rotRad);
  return {cx + (rx * c - ry * sn) / effS, cz + (rx * sn + ry * c) / effS};
}

void BigMap::syncNavCamMode() {
  if (navNorthUp) navCamMode = "north";
  else navCamMode = navPitch25d ? "25d" : "heading";
}

void BigMap::showNavToast(const std::string& text, double durationMs) {
  if (!navToastEl || text.empty()) return;
  navToastEl.textContent(text);
  navToastEl.hidden(false);
  navToastUntilMs = plat::nowMs() + std::clamp(durationMs, 800.0, 8000.0);
  if (!navToastRaf) tickNavToast();
}

void BigMap::tickNavToast() {
  if (!navToastEl || navToastUntilMs <= 0.0) {
    navToastRaf = 0;
    return;
  }
  if (plat::nowMs() >= navToastUntilMs) {
    navToastEl.hidden(true);
    navToastUntilMs = 0.0;
    navToastRaf = 0;
    return;
  }
  const std::shared_ptr<bool> guard = alive;
  navToastRaf = plat::requestAnimationFrame([this, guard](double) {
    navToastRaf = 0;
    if (*guard) tickNavToast();
  });
}

void BigMap::toggleNav25d() {
  navPitch25d = !navPitch25d;
  syncNavCamMode();
  if (node) node.toggleClass("bm-nav-25d", nav25dActive());
  // 3.1.1 / 3.1.3: Glide smoothly between 2D (0.0) and user-selected 2.5D tilt angle (navTiltMax) at 60 FPS!
  animateNavTiltTo(navPitch25d ? std::clamp(navTiltMax, 0.25, 1.0) : 0.0, false);
  updateCompassButton();
  showNavToast(t(navPitch25d ? "navView.toast25d" : "navView.toast2d"));
  renderNavMapOverlay();
  redraw();
}

void BigMap::toggleNavNorthUp() {
  navNorthUp = !navNorthUp;
  mapUserRotRad = 0.0;
  syncNavCamMode();
  updateCompassButton();
  showNavToast(t(navNorthUp ? "navView.toastNorthUp" : "navView.toastHeadingUp"));
  renderNavMapOverlay();
  redraw();
}

void BigMap::cycleNavCamMode() {
  toggleNav25d();
}

void BigMap::loadSpeedoPos() {
  speedoCustomPos = false;
  speedoPosX = 0.025;
  speedoPosY = 0.18;
  const auto raw = plat::localStorage().getItem("fahrsim.navSpeedoPos.v1");
  Json j;
  if (!raw || !Json::parse(*raw, j) || !j.isObject()) return;
  if (j.has("custom") && j.at("custom").isBool() && j.at("custom").boolean &&
      j.has("x") && j.at("x").isNumber() && j.has("y") && j.at("y").isNumber()) {
    speedoCustomPos = true;
    speedoPosX = std::clamp(j.at("x").number, 0.0, 0.95);
    speedoPosY = std::clamp(j.at("y").number, 0.0, 0.95);
  }
}

void BigMap::saveSpeedoPos() const {
  Json j = Json::makeObject();
  j.set("custom", speedoCustomPos);
  j.set("x", speedoPosX);
  j.set("y", speedoPosY);
  plat::localStorage().setItem("fahrsim.navSpeedoPos.v1", j.stringify());
}

void BigMap::applySpeedoPosition() {
  if (!navSpeedoBox || !node) return;
  const dom::Rect mr = node.getBoundingClientRect();
  const double mapW = mr.width > 10.0 ? mr.width : plat::innerWidth();
  const double mapH = mr.height > 10.0 ? mr.height : plat::innerHeight();
  const dom::Rect sr = navSpeedoBox.getBoundingClientRect();
  const double spW = sr.width > 10.0 ? sr.width : 126.0;
  const double spH = sr.height > 10.0 ? sr.height : 62.0;

  double safeTop = 10.0;
  if (navTopBar && !navTopBar.hidden()) {
    const dom::Rect tr = navTopBar.getBoundingClientRect();
    if (tr.height > 10.0) safeTop = std::max(safeTop, (tr.top - mr.top) + tr.height + 10.0);
    else safeTop = 104.0;
  }
  double safeBottom = 76.0;
  if (navDockBar && !navDockBar.hidden()) {
    const dom::Rect dr = navDockBar.getBoundingClientRect();
    if (dr.height > 10.0) safeBottom = std::max(safeBottom, dr.height + 16.0);
  }
  const double safeLeft = 10.0;
  const double safeRight = 64.0;  // keep clear of right-edge FAB stack by default

  if (!speedoCustomPos) {
    navSpeedoBox.style("bottom", "auto");
    navSpeedoBox.style("right", "auto");
    navSpeedoBox.style("left", toFixed(safeLeft, 1) + "px");
    const double defTop = std::clamp(safeTop, 10.0, std::max(10.0, mapH - spH - safeBottom));
    navSpeedoBox.style("top", toFixed(defTop, 1) + "px");
    return;
  }

  const double maxLeft = std::max(8.0, mapW - spW - 8.0);
  const double maxTop = std::max(8.0, mapH - spH - 8.0);
  double px = std::clamp(speedoPosX * mapW, 8.0, maxLeft);
  double py = std::clamp(speedoPosY * mapH, 8.0, maxTop);
  // Prevent the dial from landing directly underneath the right FAB column if viewport shrunk
  if (px + spW > mapW - safeRight && py > mapH * 0.25 && py < mapH * 0.78 && mapW > spW + safeRight + 20.0) {
    px = std::max(8.0, mapW - safeRight - spW);
  }
  navSpeedoBox.style("bottom", "auto");
  navSpeedoBox.style("right", "auto");
  navSpeedoBox.style("left", toFixed(px, 1) + "px");
  navSpeedoBox.style("top", toFixed(py, 1) + "px");
}

void BigMap::bindSpeedoDrag() {
  if (!navSpeedoBox) return;
  navSpeedoBox.on("pointerdown", [this](dom::Event& e) {
    e.preventDefault();
    e.stopPropagation();
    navSpeedoBox.setPointerCapture(e.pointerId);
    speedoDragging = true;
    speedoDragPointerId = e.pointerId;
    speedoDragStartX = e.clientX;
    speedoDragStartY = e.clientY;
    speedoDragMoved = 0.0;
    const dom::Rect mr = node ? node.getBoundingClientRect() : dom::Rect{};
    const dom::Rect sr = navSpeedoBox.getBoundingClientRect();
    speedoBoxStartLeft = sr.left - mr.left;
    speedoBoxStartTop = sr.top - mr.top;
    navSpeedoBox.addClass("dragging");
  });
  navSpeedoBox.on("pointermove", [this](dom::Event& e) {
    if (!speedoDragging || e.pointerId != speedoDragPointerId) return;
    e.preventDefault();
    e.stopPropagation();
    const double dx = e.clientX - speedoDragStartX;
    const double dy = e.clientY - speedoDragStartY;
    speedoDragMoved = std::max(speedoDragMoved, std::hypot(dx, dy));
    if (speedoDragMoved < 4.0) return;
    const dom::Rect mr = node ? node.getBoundingClientRect() : dom::Rect{};
    const dom::Rect sr = navSpeedoBox.getBoundingClientRect();
    const double mapW = mr.width > 10.0 ? mr.width : plat::innerWidth();
    const double mapH = mr.height > 10.0 ? mr.height : plat::innerHeight();
    const double spW = sr.width > 10.0 ? sr.width : 126.0;
    const double spH = sr.height > 10.0 ? sr.height : 62.0;
    const double nextLeft = std::clamp(speedoBoxStartLeft + dx, 8.0, std::max(8.0, mapW - spW - 8.0));
    const double nextTop = std::clamp(speedoBoxStartTop + dy, 8.0, std::max(8.0, mapH - spH - 8.0));
    speedoCustomPos = true;
    speedoPosX = mapW > 1.0 ? (nextLeft / mapW) : 0.025;
    speedoPosY = mapH > 1.0 ? (nextTop / mapH) : 0.18;
    navSpeedoBox.style("bottom", "auto");
    navSpeedoBox.style("right", "auto");
    navSpeedoBox.style("left", toFixed(nextLeft, 1) + "px");
    navSpeedoBox.style("top", toFixed(nextTop, 1) + "px");
  });
  const dom::Handler endDrag = [this](dom::Event& e) {
    if (!speedoDragging || e.pointerId != speedoDragPointerId) return;
    e.preventDefault();
    e.stopPropagation();
    speedoDragging = false;
    speedoDragPointerId = -1;
    navSpeedoBox.removeClass("dragging");
    if (speedoDragMoved >= 4.0) {
      saveSpeedoPos();
      speedoLastTapMs = 0.0;
    } else {
      const double now = plat::nowMs();
      if (speedoCustomPos && speedoLastTapMs > 0.0 && (now - speedoLastTapMs) < 380.0) {
        speedoCustomPos = false;
        saveSpeedoPos();
        applySpeedoPosition();
        showNavToast(t("navView.speedoReset"));
        speedoLastTapMs = 0.0;
      } else {
        speedoLastTapMs = now;
      }
    }
  };
  navSpeedoBox.on("pointerup", endDrag);
  navSpeedoBox.on("pointercancel", endDrag);
}

Task<void> BigMap::startTestRouteNav() {
  if (testRouteStarting || !host.startTestNav) co_return;
  testRouteStarting = true;
  const std::shared_ptr<bool> guard = alive;

  std::vector<double> line;
  std::string title = t("navView.testRouteTitle");
  if (tour && tour->line.size() >= 4) {
    line.assign(tour->line.begin(), tour->line.end());
  } else if (previewPlan && !previewPlan->days.empty()) {
    const int idx = std::clamp(previewDayIndex >= 0 ? previewDayIndex : 0, 0, static_cast<int>(previewPlan->days.size()) - 1);
    line = previewPlan->days[static_cast<size_t>(idx)].line;
  } else if (host.gpsActiveRouteLine) {
    const auto active = host.gpsActiveRouteLine();
    if (active.size() >= 4) line = active;
  }

  // If no route is planned yet, plan a quick ~1.6 km loop on real local roads (with clean synthetic loop fallback)
  if (line.size() < 4 && host.planTour && host.roadsKnown && host.roadsKnown()) {
    showNavToast(t("navView.testPreparing"));
    auto res = co_await host.planTour(1600.0, std::nullopt, nullptr);
    if (!*guard) co_return;
    if (res && res->line.size() >= 4) {
      tour = std::move(*res);
      line.assign(tour->line.begin(), tour->line.end());
    }
  }
  if (line.size() < 4) {
    const BigMapHost::Car car = host.car();
    const double ox = std::isfinite(car.x) ? car.x : cx;
    const double oz = std::isfinite(car.z) ? car.z : cz;
    // Crisp 720 m rectangular demo loop with 4 turns so turn arrows, speedo, and 2.5D rotation work immediately
    line = {
        ox, oz,
        ox, oz - 180.0,
        ox + 180.0, oz - 180.0,
        ox + 180.0, oz,
        ox, oz,
    };
  }

  testRouteStarting = false;
  if (!*guard || !host.startTestNav) co_return;
  const bool ok = host.startTestNav(line, plannerCfg.transport, title);
  if (ok) {
    routePreviewOpen = false;
    if (routePreviewBar) routePreviewBar.hidden(true);
    setNavMapView(true);
    showNavToast(t("navView.testStarted"));
  }
}

void BigMap::recenterNavigator() {
  navFreePan = false;
  navAutoZoom = true;
  if (host.gpsNavState) {
    const LiveNavState s = host.gpsNavState();
    if (s.active && s.hasFix) {
      cx = s.x;
      cz = s.z;
      if (s.hasHeading) {
        navSmoothHeadingDeg = s.headingDeg;
        navHeadingInit = true;
      }
      scale = std::max(scale, 0.85);
      renderNavMapOverlay();
      redraw();
      return;
    }
  }
  if (host.gpsActiveRouteLine) {
    const auto line = host.gpsActiveRouteLine();
    if (line.size() >= 4) showAll(toFloatLine(line));
  }
  renderNavMapOverlay();
  redraw();
}

void BigMap::setNavMapView(bool on) {
  navMapView = on;
  if (on) {
    routePreviewOpen = false;
    navFreePan = false;
    navAutoZoom = true;
    if (routePreviewBar) routePreviewBar.hidden(true);
    if (trackPreviewBar) trackPreviewBar.hidden(true);
    if (planBox) planBox.hidden(true);
    if (spotBar) spotBar.hidden(true);
    if (navTopBar) navTopBar.hidden(false);
    if (navDockBar) navDockBar.hidden(false);
    if (navFabBox) navFabBox.hidden(false);
    if (navSpeedoBox) navSpeedoBox.hidden(false);
    if (navReplanBox) navReplanBox.hidden(!navReplanDrawerOpen);
    // Initialize smooth heading from live GPS fix or initial segment of active route so 2.5D faces forward right away
    if (host.gpsNavState) {
      const LiveNavState st = host.gpsNavState();
      if (st.active && st.hasHeading) {
        navSmoothHeadingDeg = st.headingDeg;
        navHeadingInit = true;
      } else if (!navHeadingInit && host.gpsActiveRouteLine) {
        const auto line = host.gpsActiveRouteLine();
        if (line.size() >= 4) {
          const double dx = line[2] - line[0];
          const double dz = line[3] - line[1];
          if (dx * dx + dz * dz > 1.0) {
            navSmoothHeadingDeg = std::fmod(std::atan2(dx, -dz) * (180.0 / M_PI) + 360.0, 360.0);
            navHeadingInit = true;
          }
        }
      }
      if (st.active && st.hasFix) {
        cx = st.x;
        cz = st.z;
        if (scale < 0.65) scale = 0.88;
      } else if (host.gpsActiveRouteLine) {
        const auto line = host.gpsActiveRouteLine();
        if (line.size() >= 4) showAll(toFloatLine(line));
      }
    }
    if (node) {
      node.toggleClass("bm-nav-mode", true);
      node.toggleClass("bm-nav-25d", nav25dActive());
    }
    animateNavTiltTo(navPitch25d ? std::clamp(navTiltMax, 0.25, 1.0) : 0.0, false);
    updateCompassButton();
    renderNavMapOverlay();
  } else {
    navReplanDrawerOpen = false;
    navFreePan = false;
    if (node) {
      node.toggleClass("bm-nav-mode", false);
      node.toggleClass("bm-nav-25d", navTilt > 0.02);
    }
    animateNavTiltTo(0.0, true);
    updateCompassButton();
    if (navHorizonEl) navHorizonEl.hidden(true);
    if (navToastEl) navToastEl.hidden(true);
    if (navTopBar) navTopBar.hidden(true);
    if (navDockBar) navDockBar.hidden(true);
    if (navFabBox) navFabBox.hidden(true);
    if (navSpeedoBox) navSpeedoBox.hidden(true);
    if (navReplanBox) navReplanBox.hidden(true);
  }
  syncImuPreview();
  updateNavAccessButton();
  if (!on) invalidateMapSnap();
  redraw();
}

void BigMap::renderNavSideControls(const LiveNavState& st) {
  // 1. Right-edge floating action buttons (2.5D/Heading/North, Day/Night theme, Satellite, Voice mute, +/- zoom)
  // 3.0.9 perf: Rebuild FAB DOM only when button toggle states actually change (avoids 4x/sec full layout churn).
  const bool hasSat = photos && host.aerial && host.setAerial;
  const bool satOn = hasSat && host.aerial();
  const GpsTrackerConfig gcfg = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
  const std::string fabKey =
      std::string(navPitch25d ? "1" : "0") + "/" + std::to_string(tiltToDegrees(navTilt)) + "/" +
      (navNorthUp ? "1" : "0") + (prefs.style == "light" ? "1" : "0") +
      (hasSat ? (satOn ? "2" : "1") : "0") + (gcfg.voiceGuidance ? "1" : "0") + ":" + host.lang();
  if (navFabBox && (fabKey != lastNavFabKey || navFabBox.childElementCount() == 0)) {
    lastNavFabKey = fabKey;
    navFabBox.replaceChildren();
    const auto addFab = [&](const std::string& label, const std::string& tip, const std::string& cls, std::function<void()> fn) {
      El b = el("button", cls, label);
      b.type("button");
      b.title(tip);
      b.setAttribute("aria-label", tip);
      b.onclick(std::move(fn));
      navFabBox.append(b);
    };
    const std::string camLbl = navPitch25d ? "2.5D" : "2D";
    const std::string camTip = t(navPitch25d ? "navView.cam25d" : "navView.cam2d");
    addFab(camLbl, camTip, navPitch25d ? "bm-fab-btn bm-nav-cam-btn on" : "bm-fab-btn bm-nav-cam-btn",
           [this] { toggleNav25d(); });

    // 3.1.3: Dedicated 2.5D tilt angle +/- controls when 2.5D is active
    if (navPitch25d) {
      addFab("∠+", t("navView.tiltMore"), "bm-fab-btn bm-nav-tilt-up", [this] { adjustTiltAngle(0.14); });
      addFab("∠−", t("navView.tiltLess"), "bm-fab-btn bm-nav-tilt-dn", [this] { adjustTiltAngle(-0.14); });
    }

    // 3.0.8: Separate dedicated North-Up alignment button
    const std::string northTip = t(navNorthUp ? "navView.camNorth" : "navView.camHeading");
    addFab("N↑", northTip, navNorthUp ? "bm-fab-btn bm-nav-north-btn on" : "bm-fab-btn bm-nav-north-btn",
           [this] { toggleNavNorthUp(); });

    const bool isLight = (prefs.style == "light");
    addFab(isLight ? "🌙" : "☀", t(isLight ? "navView.nightTheme" : "navView.dayTheme"),
           isLight ? "bm-fab-btn bm-nav-theme-btn on" : "bm-fab-btn bm-nav-theme-btn",
           [this] { setStyle(prefs.style == "light" ? "dark" : "light"); });

    if (hasSat) {
      addFab("🛰", t("navView.satellite"),
             satOn ? "bm-fab-btn bm-nav-sat-btn on" : "bm-fab-btn bm-nav-sat-btn",
             [this] {
               host.setAerial(!host.aerial());
               invalidateMapSnap();
               renderNavMapOverlay();
               redraw();
             });
    }

    addFab(gcfg.voiceGuidance ? "🔊" : "🔇",
           t(gcfg.voiceGuidance ? "navView.voiceOn" : "navView.voiceOff"),
           gcfg.voiceGuidance ? "bm-fab-btn bm-nav-voice-btn on" : "bm-fab-btn bm-nav-voice-btn",
           [this] {
             GpsTrackerConfig next = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
             next.voiceGuidance = !next.voiceGuidance;
             saveGpsConfig(next);
             if (host.setGpsConfig) host.setGpsConfig(next);
             renderNavMapOverlay();
           });

    addFab("+", "+", "bm-fab-btn bm-nav-zoom-in", [this] {
      navAutoZoom = false;
      zoom(1.45);
    });
    addFab("−", "−", "bm-fab-btn bm-nav-zoom-out", [this] {
      navAutoZoom = false;
      zoom(1.0 / 1.45);
    });
  }

  // 2. Non-overlapping draggable speedometer + European speed-limit sign + current street pill
  // 3.1.1 perf: Update speed & road labels IN PLACE when structure is unchanged (no DOM destruction or getBoundingClientRect).
  if (navSpeedoBox) {
    const int spdInt = static_cast<int>(std::lround(std::max(0.0, st.speedKmh)));
    const int limInt = st.currentSpeedLimitKmh >= 5.0 ? static_cast<int>(std::lround(st.currentSpeedLimitKmh)) : 0;
    const bool overLimit = (st.currentSpeedLimitKmh >= 5.0) && (st.speedKmh > st.currentSpeedLimitKmh + 5.0);
    const std::string speedoKey = std::to_string(spdInt) + "/" + std::to_string(limInt) + "/" +
                                  (overLimit ? "1" : "0") + "/" + st.currentRoadName;
    if (speedoKey != lastNavSpeedoKey || navSpeedoBox.childElementCount() == 0) {
      lastNavSpeedoKey = speedoKey;
      const std::string structKey = std::string(limInt > 0 ? "1" : "0") + "/" +
                                    (!st.currentRoadName.empty() ? "1" : "0") + "/" + host.lang();
      if (structKey == lastNavSpeedoStructKey && navSpeedoDialEl && navSpeedoValEl && navSpeedoDialEl.isConnected()) {
        navSpeedoDialEl.toggleClass("over", overLimit);
        const std::string spdStr = std::to_string(spdInt);
        if (navSpeedoValEl.textContent() != spdStr) navSpeedoValEl.textContent(spdStr);
        if (limInt > 0 && navSpeedoLimEl) {
          navSpeedoLimEl.toggleClass("over", overLimit);
          const std::string limStr = std::to_string(limInt);
          if (navSpeedoLimEl.textContent() != limStr) navSpeedoLimEl.textContent(limStr);
        }
        if (!st.currentRoadName.empty() && navSpeedoRoadEl && navSpeedoRoadEl.textContent() != st.currentRoadName) {
          navSpeedoRoadEl.textContent(st.currentRoadName);
        }
      } else {
        lastNavSpeedoStructKey = structKey;
        navSpeedoBox.replaceChildren();
        navSpeedoBox.title(t("navView.speedoDragHint"));
        El spdCard = el("div", overLimit ? "bm-speedo-dial over" : "bm-speedo-dial");
        El valEl = el("b", "", std::to_string(spdInt));
        spdCard.append(el("span", "bm-speedo-grip", "⋮⋮"), valEl, el("small", "", "km/h"));
        navSpeedoBox.append(spdCard);
        navSpeedoDialEl = spdCard;
        navSpeedoValEl = valEl;
        navSpeedoLimEl = El();
        navSpeedoRoadEl = El();
        if (limInt > 0) {
          El lim = el("div", overLimit ? "bm-speed-limit over" : "bm-speed-limit", std::to_string(limInt));
          navSpeedoBox.append(lim);
          navSpeedoLimEl = lim;
        }
        if (!st.currentRoadName.empty()) {
          El rd = el("div", "bm-nav-road-pill", st.currentRoadName);
          navSpeedoBox.append(rd);
          navSpeedoRoadEl = rd;
        }
        if (!speedoDragging) applySpeedoPosition();
      }
    }
  }
}

void BigMap::renderNavMapOverlay() {
  if (!navMapView || !navTopBar || !navDockBar) return;
  const std::string lang = host.lang();
  const LiveNavState st = host.gpsNavState ? host.gpsNavState() : LiveNavState{};

  if (node) {
    node.toggleClass("bm-nav-mode", true);
    node.toggleClass("bm-nav-25d", nav25dActive());
  }
  if (navHorizonEl) {
    const bool showH = navTilt > 0.01;
    navHorizonEl.hidden(!showH);
    if (showH) navHorizonEl.style("opacity", toFixed(std::clamp(navTilt, 0.0, 1.0), 2));
  }

  // Compute current top guidance text values upfront so unchanged ticks perform ZERO DOM mutations!
  const std::string arrowStr = st.active ? st.nextTurnArrow : "🧭";
  std::string headLine;
  std::string subLine;
  const bool showThen = st.active && st.hasFix && !st.offRoute && st.thenTurnKind != "none" && !st.thenTurnArrow.empty();
  const std::string thenStr = showThen ? (t("navView.thenTurn") + " " + st.thenTurnArrow) : "";
  const bool showTestBadge = st.active && st.hasFix && !st.offRoute && st.simulating;
  const bool showFixAge = st.active && !st.simulating;
  const std::string fixAgeStr = showFixAge ? fmtFixAge(st.fixAgeSec, st.fixStale, st.simulating, lang) : "";
  const std::string fixAgeCls = st.fixStale ? "bm-gps-age stale" : (st.fixAgeSec >= 8.0 ? "bm-gps-age warn" : "bm-gps-age fresh");
  if (!st.active) {
    headLine = t("gpsNav.idleTitle");
    subLine = t("gpsNav.idleHint");
  } else if (st.errorCode == 1) {
    headLine = t("myLocationDenied");
    subLine = t("gpsNav.checkPerm");
  } else if (!st.hasFix) {
    headLine = t("gpsNav.waitingFix");
    subLine = t("gpsNav.waitingHint");
  } else if (st.offRoute) {
    headLine = t("gpsNav.offRoute", {{"m", std::round(st.offRouteM)}});
    subLine = t("gpsNav.offRouteHint");
  } else {
    const std::string turnLbl = t("gpsNav.turn." + (st.nextTurnKind.empty() ? std::string("none") : st.nextTurnKind));
    headLine = turnLbl;
    if (st.nextTurnDistM > 1.0) headLine += " · " + fmtKm(st.nextTurnDistM, lang);
    if (!st.nextTurnRoadName.empty()) headLine += " → " + st.nextTurnRoadName;
    if (st.routeTotalM > 1.0) {
      subLine = fmtKm(st.distanceLeftM, lang) + " · " + fmtDuration(st.etaSec);
      const std::string arr = fmtArrivalClock(st.etaSec);
      if (!arr.empty()) subLine += " · " + t("navView.arriveAt", {{"time", arr}});
    } else {
      subLine = fmtKm(st.distanceDoneM, lang) + " · " + fmtDuration(st.elapsedSec);
    }
  }
  const bool showProg = st.active && st.routeTotalM > 1.0;
  const std::string progW = showProg ? (toFixed(std::clamp(st.progressPct, 0.0, 100.0), 1) + "%") : "";
  const bool showPace = st.active && st.paceActive && st.paceStatus != "none";
  const bool showPaceBtn = showPace && (st.paceStatus == "behind" || st.paceStatus == "unreachable") && static_cast<bool>(host.adaptRouteForPace);
  std::string paceStr;
  if (showPace) {
    const int dMin = std::max(1, static_cast<int>(std::lround(std::abs(st.paceDeltaSec) / 60.0)));
    if (st.paceStatus == "ahead") paceStr = "⚡ " + t("gpsNav.pace.ahead", {{"min", static_cast<double>(dMin)}});
    else if (st.paceStatus == "behind") paceStr = "⏳ " + t("gpsNav.pace.behind", {{"min", static_cast<double>(dMin)}});
    else if (st.paceStatus == "unreachable") paceStr = "⚠ " + t("gpsNav.pace.unreachable", {{"min", static_cast<double>(dMin)}});
    else paceStr = "✓ " + t("gpsNav.pace.onTrack", {{"eta", fmtDuration(st.projectedTotalSec)}});
  }
  const bool showHome = st.active && st.returnHomeAlert;
  std::string homeStr;
  if (showHome) {
    const int homeMin = std::max(1, static_cast<int>(std::lround(st.etaHomeSec / 60.0)));
    homeStr = "🏠 " + t("gpsNav.returnHomeAlert", {
                          {"min", static_cast<double>(homeMin)},
                          {"budget", fmtDuration(st.timeBudgetSec)},
                      });
  }

  // 3.1.1 perf: Fast in-place text update for navTopBar (eliminates 4x/sec replaceChildren + full-page CSS layout!)
  const std::string topStructKey =
      lang + "|" + (st.active ? "1" : "0") + "|" + std::to_string(st.errorCode) + "|" +
      (st.hasFix ? "1" : "0") + "|" + (st.offRoute ? "1" : "0") + "|" +
      (showTestBadge ? "1" : "0") + "|" + (showFixAge ? "1" : "0") + "|" + (showThen ? "1" : "0") + "|" + (showProg ? "1" : "0") + "|" +
      (showPace ? st.paceStatus : "none") + "|" + (showPaceBtn ? (paceAdjusting ? "2" : "1") : "0") + "|" +
      (showHome ? (host.planHomeRoute ? "2" : "1") : "0") + "|" +
      (transportPromptOpen ? (transportPromptFrom + ">" + transportPromptTo) : "0") + "|" +
      (paceAdjusting ? "1" : "0");
  if (topStructKey == lastNavTopStructKey && navTopArrowEl && navTopHeadEl && navTopSubEl && navTopHeadEl.isConnected()) {
    if (arrowStr != lastNavTopArrowStr) {
      lastNavTopArrowStr = arrowStr;
      navTopArrowEl.textContent(arrowStr);
    }
    if (headLine != lastNavTopHeadStr) {
      lastNavTopHeadStr = headLine;
      navTopHeadEl.textContent(headLine);
    }
    if (subLine != lastNavTopSubStr) {
      lastNavTopSubStr = subLine;
      navTopSubEl.textContent(subLine);
    }
    if (showThen && navTopThenEl && thenStr != lastNavTopThenStr) {
      lastNavTopThenStr = thenStr;
      navTopThenEl.textContent(thenStr);
    }
    if (showFixAge && navTopFixAgeEl) {
      if (fixAgeStr != lastNavTopFixAgeStr) {
        lastNavTopFixAgeStr = fixAgeStr;
        navTopFixAgeEl.textContent(fixAgeStr);
      }
      navTopFixAgeEl.toggleClass("stale", st.fixStale);
      navTopFixAgeEl.toggleClass("warn", !st.fixStale && st.fixAgeSec >= 8.0);
      navTopFixAgeEl.toggleClass("fresh", !st.fixStale && st.fixAgeSec < 8.0);
    }
    if (showProg && navTopProgFillEl && progW != lastNavTopProgW) {
      lastNavTopProgW = progW;
      navTopProgFillEl.style("width", progW);
    }
    if (showPace && navTopPaceTextEl && paceStr != lastNavTopPaceStr) {
      lastNavTopPaceStr = paceStr;
      navTopPaceTextEl.textContent(paceStr);
    }
    if (showHome && navTopHomeTextEl && homeStr != lastNavTopHomeStr) {
      lastNavTopHomeStr = homeStr;
      navTopHomeTextEl.textContent(homeStr);
    }
  } else {
    lastNavTopStructKey = topStructKey;
    lastNavTopArrowStr = arrowStr;
    lastNavTopHeadStr = headLine;
    lastNavTopSubStr = subLine;
    lastNavTopThenStr = thenStr;
    lastNavTopFixAgeStr = fixAgeStr;
    lastNavTopProgW = progW;
    lastNavTopPaceStr = paceStr;
    lastNavTopHomeStr = homeStr;
    navTopArrowEl = El();
    navTopHeadEl = El();
    navTopSubEl = El();
    navTopThenEl = El();
    navTopFixAgeEl = El();
    navTopProgFillEl = El();
    navTopPaceTextEl = El();
    navTopHomeTextEl = El();

    navTopBar.replaceChildren();
    El topRow = el("div", st.offRoute ? "bm-nav-top-main offroute" : "bm-nav-top-main");
    navTopArrowEl = el("div", "bm-nav-arrow", arrowStr);
    topRow.append(navTopArrowEl);
    El txt = el("div", "bm-nav-top-text");
    navTopHeadEl = el("b", "", headLine);
    navTopSubEl = el("small", "", subLine);
    txt.append(navTopHeadEl);
    if (showTestBadge || showThen || showFixAge) {
      El subRow = el("div", "bm-nav-sub-row");
      if (showTestBadge) subRow.append(el("span", "bm-nav-test-badge", "🧪 " + t("navView.testBadge")));
      if (showThen) {
        navTopThenEl = el("span", "bm-nav-then", thenStr);
        subRow.append(navTopThenEl);
      }
      if (showFixAge) {
        navTopFixAgeEl = el("button", fixAgeCls, fixAgeStr);
        navTopFixAgeEl.type("button");
        navTopFixAgeEl.title(t("gpsNav.fixAgeTapRefresh"));
        navTopFixAgeEl.onclick([this] {
          if (host.retryGpsNav) host.retryGpsNav();
          showNavToast(t("gpsNav.refreshingGps"));
        });
        subRow.append(navTopFixAgeEl);
      }
      subRow.append(navTopSubEl);
      txt.append(subRow);
    } else {
      txt.append(navTopSubEl);
    }
    topRow.append(txt);

    El closeNavBtn = el("button", "bm-nav-exit-btn", "✕");
    closeNavBtn.type("button");
    closeNavBtn.title(t("realityClose"));
    closeNavBtn.setAttribute("aria-label", t("realityClose"));
    closeNavBtn.onclick([this] { setNavMapView(false); });
    topRow.append(closeNavBtn);
    navTopBar.append(topRow);

    if (showProg) {
      El prog = el("div", "bm-nav-prog");
      navTopProgFillEl = el("i");
      navTopProgFillEl.style("width", progW);
      prog.append(navTopProgFillEl);
      navTopBar.append(prog);
    }

    if (showPace) {
      El pRow = el("div", "bm-nav-pace-strip " + st.paceStatus);
      navTopPaceTextEl = el("span", "", paceStr);
      pRow.append(navTopPaceTextEl);
      if (showPaceBtn) {
        El aBtn = el("button", "btn bm-nav-pace-btn", paceAdjusting ? "…" : ("⚡ " + t("gpsNav.pace.adjustBtn")));
        aBtn.type("button");
        aBtn.disabled(paceAdjusting);
        aBtn.onclick([this] { runPaceAdapt().detach(); });
        pRow.append(aBtn);
      }
      navTopBar.append(pRow);
    }

    if (showHome) {
      El hRow = el("div", "bm-nav-pace-strip unreachable");
      navTopHomeTextEl = el("span", "", homeStr);
      hRow.append(navTopHomeTextEl);
      if (host.planHomeRoute) {
        El hb = el("button", "btn", "🏠 " + t("home.short"));
        hb.type("button");
        hb.onclick([this] { runRouteHome().detach(); });
        hRow.append(hb);
      }
      navTopBar.append(hRow);
    }

    if (transportPromptOpen) {
      navTopBar.append(buildTransportPromptBanner());
    }
  }

  // Optional mid-navigation Replan drawer (change transport/hills/chill/avoid roads right on the live map!)
  if (navReplanBox) {
    navReplanBox.hidden(!navReplanDrawerOpen);
    if (navReplanDrawerOpen) {
      navReplanBox.replaceChildren();
      El rHead = el("div", "bm-day-head");
      rHead.append(el("b", "", "🔄 " + t("navView.replanTitle")));
      El rX = el("button", "bm-x", "✕");
      rX.type("button");
      rX.onclick([this] {
        navReplanDrawerOpen = false;
        renderNavMapOverlay();
      });
      rHead.append(rX);
      navReplanBox.append(rHead);

      // 3.1.2: Quick transport mode switch directly inside Live Navigator Replan drawer
      El tChips = el("div", "bm-tour-presets");
      for (const auto& [mId, mKey] : TRANSPORTS) {
        const std::string mode = mId;
        El ch = el("button", plannerCfg.transport == mode ? "bm-chip on" : "bm-chip", t(mKey));
        ch.type("button");
        ch.onclick([this, mode] { onTransportSelected(mode); });
        tChips.append(ch);
      }
      navReplanBox.append(tChips);
      if (transportPromptOpen) navReplanBox.append(buildTransportPromptBanner());

      El hChips = el("div", "bm-tour-presets");
      for (const auto& [hId, hKey] : std::array<std::pair<const char*, const char*>, 3>{
               {{"any", "planHill.any"}, {"flat", "planHill.flat"}, {"hilly", "planHill.hilly"}}}) {
        const std::string hm = hId;
        El ch = el("button", plannerCfg.hillMode == hm ? "bm-chip on" : "bm-chip", t(hKey));
        ch.type("button");
        ch.onclick([this, hm] {
          plannerCfg.hillMode = hm;
          savePlannerSettings(plannerCfg);
          renderNavMapOverlay();
        });
        hChips.append(ch);
      }
      for (const auto& [pId, pKey] : std::array<std::pair<const char*, const char*>, 2>{
               {{"normal", "planProfile.normal"}, {"chill", "planProfile.chill"}}}) {
        const std::string pm = pId;
        const bool on = (plannerCfg.rideProfile == pm) || (pm == "chill" && plannerCfg.rideProfile == "chillFirst");
        El ch = el("button", on ? "bm-chip on" : "bm-chip", t(pKey));
        ch.type("button");
        ch.onclick([this, pm] {
          plannerCfg.rideProfile = pm;
          savePlannerSettings(plannerCfg);
          renderNavMapOverlay();
        });
        hChips.append(ch);
      }
      navReplanBox.append(hChips);

      El actRow = el("div", "bm-row");
      El applyBtn = el("button", "btn bm-live-replan-btn",
                       paceAdjusting ? t("gpsNav.pace.adjusting") : ("🔄 " + t("navView.replanNow")));
      applyBtn.type("button");
      applyBtn.disabled(paceAdjusting || !host.adaptRouteForPace);
      applyBtn.onclick([this] { runLiveReplan(true, true).detach(); });
      El avRoadBtn = el("button", "btn ghost", "🚫 " + t("avoid.roadBtn"));
      avRoadBtn.type("button");
      avRoadBtn.onclick([this] {
        navReplanDrawerOpen = false;
        navReplanBox.hidden(true);
        mapPickPurpose = "addAvoidRoadLive";
        note(t("avoid.roadTapHint"));
      });
      actRow.append(applyBtn, avRoadBtn);
      if (st.active && st.hasFix) {
        El blkHereBtn = el("button", "btn ghost bm-nav-block-here-btn", "⛔ " + t("avoid.cantPassBtn"));
        blkHereBtn.type("button");
        blkHereBtn.onclick([this, sx = st.x, sz = st.z, rname = st.currentRoadName] {
          navReplanDrawerOpen = false;
          navReplanBox.hidden(true);
          toggleBlockRoadAt(sx, sz, rname, true);
          renderNavMapOverlay();
        });
        actRow.append(blkHereBtn);
      }
      navReplanBox.append(actRow);
      if (!planStatusMsg.empty()) navReplanBox.append(el("small", "bm-result", planStatusMsg));
    }
  }

  // Bottom compact live navigator action dock (rebuilt ONLY when button states change — zero per-tick DOM churn!)
  const bool showTestBtn = static_cast<bool>(host.startTestNav) && (!st.active || (!st.hasFix && !st.simulating));
  const bool cntNow = st.active ? st.countingUnique : plannerCfg.countUniqueStreets;
  const std::string dockKey =
      lang + "|" + (showTestBtn ? "1" : "0") + "|" + (navFreePan ? "1" : "0") + "|" +
      (navReplanDrawerOpen ? "1" : "0") + "|" + (host.planHomeRoute ? "1" : "0") + "|" +
      (cntNow ? "1" : "0") + "|" + (st.active ? (st.simulating ? "2" : "1") : "0") + "|" + (st.paused ? "1" : "0");
  if (dockKey != lastNavDockKey || navDockBar.childElementCount() == 0) {
    lastNavDockKey = dockKey;
    navDockBar.replaceChildren();
    const auto dockBtn = [&](const std::string& lbl, const std::string& cls, std::function<void()> fn) {
      El b = el("button", cls, lbl);
      b.type("button");
      b.onclick(std::move(fn));
      navDockBar.append(b);
    };
    if (showTestBtn) {
      dockBtn("🧪 " + t("navView.testRouteBtn"), "btn bm-test-nav-btn", [this] {
        startTestRouteNav().detach();
      });
    }
    dockBtn("🎯 " + t(navFreePan ? "navView.recenter" : "navView.centerMe"),
            navFreePan ? "btn bm-nav-recenter-btn" : "btn ghost bm-nav-recenter-btn",
            [this] { recenterNavigator(); });
    dockBtn("🔄 " + t("planHill.title"), navReplanDrawerOpen ? "btn bm-nav-replan-toggle" : "btn ghost bm-nav-replan-toggle", [this] {
      navReplanDrawerOpen = !navReplanDrawerOpen;
      renderNavMapOverlay();
    });
    dockBtn("🚫 " + t("avoid.cantPassShort"), "btn ghost bm-nav-block-btn", [this] {
      navReplanDrawerOpen = false;
      if (navReplanBox) navReplanBox.hidden(true);
      mapPickPurpose = "addAvoidRoadLive";
      note(t("avoid.roadTapHint"));
      showNavToast(t("avoid.roadTapHint"), 2600.0);
    });
    if (host.planHomeRoute) {
      dockBtn("🏠 " + t("home.short"), "btn ghost", [this] { runRouteHome().detach(); });
    }
    dockBtn(cntNow ? ("⏸ " + t("gpsNav.pauseCountShort")) : ("▶ " + t("gpsNav.resumeCountShort")),
            cntNow ? "btn ghost" : "btn", [this, cntNow] {
              setCountUnique(!cntNow);
              renderNavMapOverlay();
            });
    dockBtn("🔒", "btn ghost", [this] { setRainLocked(true); });
    dockBtn("⚙ " + t("navView.menuBtn"), "btn ghost bm-nav-menu-btn", [this] {
      setNavMapView(false);
      planTab = "gps";
      planBox.hidden(false);
      applyPlanViewPrefs();
      fillPlan();
      redraw();
    });
    if (st.active && host.pauseGpsNav) {
      // 3.3.6 (issue #17): pause the navigation by hand, next to Stop
      dockBtn(st.paused ? ("▶ " + t("gpsNav.resumeNavShort")) : ("⏸ " + t("gpsNav.pauseNavShort")),
              st.paused ? "btn bm-nav-pause-btn" : "btn ghost bm-nav-pause-btn", [this, paused = st.paused] {
                host.pauseGpsNav(!paused);
                showNavToast(t(paused ? "gpsNav.resumedToast" : "gpsNav.pausedToast"));
                renderNavMapOverlay();
              });
    }
    if (st.active) {
      dockBtn("⏹ " + t("navView.stopShort"), "btn ghost", [this, sim = st.simulating] {
        if (host.stopGpsNav) host.stopGpsNav(!sim);
        if (sim) {
          showNavToast(t("navView.testStopped"));
          setNavMapView(false);
          redraw();
          return;
        }
        setNavMapView(false);
        planStatusMsg = t("gpsNav.savedTrack");
        planTab = "saved";
        planBox.hidden(false);
        fillPlan();
        redraw();
      });
    }
  }

  renderNavSideControls(st);
}

void BigMap::openRoutePreview() {
  routePreviewOpen = true;
  setNavMapView(false);
  if (planBox) planBox.hidden(true);
  if (spotBar) spotBar.hidden(true);
  if (routePreviewBar) routePreviewBar.hidden(false);
  renderRoutePreviewSheet();
  // Frame the whole route cleanly on the map above the preview sheet
  if (tour && tour->line.size() >= 4) {
    showAll(tour->line);
  } else if (previewPlan && !previewPlan->days.empty()) {
    const int idx = std::clamp(previewDayIndex >= 0 ? previewDayIndex : 0, 0, static_cast<int>(previewPlan->days.size()) - 1);
    if (previewPlan->days[static_cast<size_t>(idx)].line.size() >= 4) {
      showAll(toFloatLine(previewPlan->days[static_cast<size_t>(idx)].line));
    }
  }
  syncImuPreview();
  updateNavAccessButton();
  invalidateMapSnap();
  redraw();
}

void BigMap::closeRoutePreview(bool reopenPlan) {
  routePreviewOpen = false;
  routePreviewStreetsOpen = false;
  if (routePreviewBar) routePreviewBar.hidden(true);
  if (reopenPlan && planBox) {
    planBox.hidden(false);
    applyPlanViewPrefs();
    fillPlan();
  }
  syncImuPreview();
  updateNavAccessButton();
  invalidateMapSnap();
  redraw();
}

void BigMap::reverseActivePreviewRoute() {
  if (tour && tour->line.size() >= 4) {
    std::vector<float> rev;
    rev.reserve(tour->line.size());
    for (ptrdiff_t i = static_cast<ptrdiff_t>(tour->line.size()) - 2; i >= 0; i -= 2) {
      rev.push_back(tour->line[static_cast<size_t>(i)]);
      rev.push_back(tour->line[static_cast<size_t>(i + 1)]);
    }
    tour->line = std::move(rev);
    std::reverse(tour->plan.ways.begin(), tour->plan.ways.end());
    for (int& w : tour->plan.ways) w ^= 1;
  } else if (previewPlan && !previewPlan->days.empty()) {
    const int idx = std::clamp(previewDayIndex >= 0 ? previewDayIndex : 0, 0, static_cast<int>(previewPlan->days.size()) - 1);
    DayPlan& dp = previewPlan->days[static_cast<size_t>(idx)];
    if (dp.line.size() >= 4) {
      std::vector<double> rev;
      rev.reserve(dp.line.size());
      for (ptrdiff_t i = static_cast<ptrdiff_t>(dp.line.size()) - 2; i >= 0; i -= 2) {
        rev.push_back(dp.line[static_cast<size_t>(i)]);
        rev.push_back(dp.line[static_cast<size_t>(i + 1)]);
      }
      dp.line = std::move(rev);
    }
    std::reverse(dp.ways.begin(), dp.ways.end());
    for (int& w : dp.ways) w ^= 1;
  } else if (stops.size() >= 2) {
    std::reverse(stops.begin(), stops.end());
  }
  if (routePreviewOpen) renderRoutePreviewSheet();
  redraw();
}

void BigMap::renderRoutePreviewSheet() {
  if (!routePreviewOpen || !routePreviewBar) return;
  routePreviewBar.replaceChildren();
  const std::string lang = host.lang();

  std::vector<double> line;
  std::vector<int> ways;
  std::string title = t("planTitle");
  std::string transport = plannerCfg.transport;
  std::string planId;
  int dayIdx = -1;
  double metres = 0, estSec = 0, uniqPct = 0;

  if (tour && tour->line.size() >= 4) {
    line.assign(tour->line.begin(), tour->line.end());
    ways = tour->plan.ways;
    title = !saveTitleInput.empty() ? saveTitleInput : t("tourTitle");
    metres = tour->plan.metres;
    estSec = tour->plan.estSeconds;
    uniqPct = tour->plan.uniqueShare * 100.0;
  } else if (previewPlan && !previewPlan->days.empty()) {
    dayIdx = std::clamp(previewDayIndex >= 0 ? previewDayIndex : 0, 0, static_cast<int>(previewPlan->days.size()) - 1);
    const DayPlan& dp = previewPlan->days[static_cast<size_t>(dayIdx)];
    line = dp.line;
    ways = dp.ways;
    title = previewPlan->title + " · " + dp.title;
    transport = previewPlan->transport;
    planId = previewPlan->id;
    metres = dp.metres;
    estSec = dp.estSeconds;
    uniqPct = dp.metres > 1.0 ? (100.0 * dp.fresh / dp.metres) : 100.0;
  } else if (!stops.empty()) {
    const BigMapHost::Car c = host.car();
    line.push_back(c.x);
    line.push_back(c.z);
    double px = c.x, pz = c.z;
    for (const SpawnJson& s : stops) {
      metres += std::hypot(s.x - px, s.z - pz);
      line.push_back(s.x);
      line.push_back(s.z);
      px = s.x;
      pz = s.z;
    }
    estSec = metres / std::max(1.0, effectiveSpeedKmh(transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh) / 3.6);
    uniqPct = 100.0;
  }

  El head = el("div", "bm-day-head");
  head.append(el("b", "", "🗺 " + title));
  El backBtn = el("button", "btn ghost", "← " + t("navView.backToPlan"));
  backBtn.type("button");
  backBtn.onclick([this] { closeRoutePreview(true); });
  head.append(backBtn);
  routePreviewBar.append(head);
  addWindowControls(routePreviewBar, head, node, "drivesim.win.preview", t("winFold"), t("winUnfold"), t("planExpand"), t("planRestore"));

  std::string summary = fmtKm(metres, lang) + " · " + fmtDuration(estSec);
  if (uniqPct > 1.0) summary += " · " + toFixed(uniqPct, 0) + "%";
  if (host.estimateRouteElev && line.size() >= 4) {
    const ElevationBatteryStats eb = host.estimateRouteElev(
        line, transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh, plannerCfg.ebikeBatteryWh);
    if (eb.climbM >= 1.0 || transport == "ebike") {
      summary += " · ⛰ +" + toFixed(eb.climbM, 0) + " m / −" + toFixed(eb.descentM, 0) + " m";
      if (transport == "ebike" && eb.batteryWh > 1.0) {
        summary += " · 🔋 " + toFixed(eb.batteryWh, 0) + " Wh (" + toFixed(eb.batteryPct, 0) + "%)";
      }
    }
  }
  routePreviewBar.append(el("small", "bm-result", summary));

  // 3.1.2: Transport mode selector + confirmation banner right inside Route Preview
  {
    El tChips = el("div", "bm-tour-presets");
    for (const auto& [mId, mKey] : TRANSPORTS) {
      const std::string mode = mId;
      El ch = el("button", plannerCfg.transport == mode ? "bm-chip on" : "bm-chip", t(mKey));
      ch.type("button");
      ch.onclick([this, mode] { onTransportSelected(mode); });
      tChips.append(ch);
    }
    routePreviewBar.append(tChips);
    if (transportPromptOpen) routePreviewBar.append(buildTransportPromptBanner());
  }

  // Quick pre-trip edit row: Hills, Chill, +Via point, Avoid road on map, Reverse, Replan
  El editChips = el("div", "bm-tour-presets");
  for (const auto& [hId, hKey] : std::array<std::pair<const char*, const char*>, 3>{
           {{"any", "planHill.any"}, {"flat", "planHill.flat"}, {"hilly", "planHill.hilly"}}}) {
    const std::string hm = hId;
    El ch = el("button", plannerCfg.hillMode == hm ? "bm-chip on" : "bm-chip", t(hKey));
    ch.type("button");
    ch.onclick([this, hm] {
      plannerCfg.hillMode = hm;
      savePlannerSettings(plannerCfg);
      renderRoutePreviewSheet();
    });
    editChips.append(ch);
  }
  El chillCh = el("button", (plannerCfg.rideProfile == "chill" || plannerCfg.rideProfile == "chillFirst") ? "bm-chip on" : "bm-chip",
                  "🌿 " + t("planProfile.chill"));
  chillCh.type("button");
  chillCh.onclick([this] {
    plannerCfg.rideProfile = (plannerCfg.rideProfile == "chill" || plannerCfg.rideProfile == "chillFirst") ? "normal" : "chill";
    savePlannerSettings(plannerCfg);
    renderRoutePreviewSheet();
  });
  editChips.append(chillCh);
  routePreviewBar.append(editChips);

  El toolRow = el("div", "bm-row");
  El replanBtn = el("button", "btn ghost bm-preview-replan-btn",
                    paceAdjusting ? t("gpsNav.pace.adjusting") : ("🔄 " + t("navView.replanNow")));
  replanBtn.type("button");
  replanBtn.disabled(paceAdjusting || !host.adaptRouteForPace);
  replanBtn.onclick([this] { runLiveReplan(true, false).detach(); });

  El viaBtn = el("button", "btn ghost", t("navView.addViaBtn"));
  viaBtn.type("button");
  viaBtn.onclick([this] {
    routePreviewBar.hidden(true);
    mapPickPurpose = "addViaStop";
    note(t("navView.tapViaHint"));
  });

  El avBtn = el("button", "btn ghost", "🚫 " + t("avoid.roadBtn"));
  avBtn.type("button");
  avBtn.onclick([this] {
    routePreviewBar.hidden(true);
    mapPickPurpose = "addAvoidRoadPreview";
    note(t("avoid.roadTapHint"));
  });

  El revBtn = el("button", "btn ghost", "⇄ " + t("navView.reverseBtn"));
  revBtn.type("button");
  revBtn.onclick([this] { reverseActivePreviewRoute(); });
  toolRow.append(replanBtn, viaBtn, avBtn, revBtn);
  routePreviewBar.append(toolRow);

  // Expandable street-by-street editor with 1-tap road blacklist button
  if (host.routeStreets && (!ways.empty() || line.size() >= 4)) {
    const std::vector<RouteStreetItem> streets = host.routeStreets(ways, line);
    if (!streets.empty()) {
      El stToggle = el("button", "bm-chip bm-streets-toggle",
                       "🛣 " + t("navView.streetsList", {{"n", static_cast<double>(streets.size())}}) +
                           (routePreviewStreetsOpen ? " ▴" : " ▾"));
      stToggle.type("button");
      stToggle.onclick([this] {
        routePreviewStreetsOpen = !routePreviewStreetsOpen;
        renderRoutePreviewSheet();
      });
      routePreviewBar.append(stToggle);
      if (routePreviewStreetsOpen) {
        El stList = el("div", "bm-street-list");
        for (size_t i = 0; i < streets.size() && i < 40; ++i) {
          const RouteStreetItem& item = streets[i];
          El row = el("div", "bm-street-row");
          std::string desc = item.name + " · " + fmtKm(item.metres, lang);
          if (item.climbM >= 3.0) desc += " · ↗+" + toFixed(item.climbM, 0) + "m";
          row.append(el("span", "", desc));
          El blk = el("button", item.avoided ? "bm-chip on" : "bm-chip", "🚫");
          blk.type("button");
          blk.title(t("avoid.roadBtn"));
          blk.onclick([this, item] {
            AvoidRoad ar;
            ar.name = item.name;
            ar.edgeId = item.edgeId;
            ar.x = item.mx;
            ar.z = item.mz;
            ar.x0 = item.x0;
            ar.z0 = item.z0;
            ar.x1 = item.x1;
            ar.z1 = item.z1;
            ar.entireStreet = avoidRoadEntireStreet;
            addAvoidRoad(ar, true);
            renderRoutePreviewSheet();
            redraw();
          });
          row.append(blk);
          stList.append(row);
        }
        routePreviewBar.append(stList);
      }
    }
  }

  if (!planStatusMsg.empty()) routePreviewBar.append(el("small", "bm-result", planStatusMsg));

  // Primary launch row: Go (Live Navigator on Map) + 3D Sim
  El goRow = el("div", "bm-row");
  if (host.startGpsNav && line.size() >= 4) {
    El startNav = el("button", "btn bm-start-nav-btn", "🧭 " + t("navView.startNavBtn"));
    startNav.type("button");
    startNav.onclick([this, line, transport, title, planId, dayIdx, estSec] {
      routePreviewOpen = false;
      routePreviewBar.hidden(true);
      startGpsForLine(line, transport, title, planId, dayIdx, estSec);
    });
    goRow.append(startNav);
  }
  if (host.startTestNav) {
    El testNav = el("button", "btn ghost bm-test-nav-btn", "🧪 " + t("navView.testRouteBtn"));
    testNav.type("button");
    testNav.onclick([this] { startTestRouteNav().detach(); });
    goRow.append(testNav);
  }
  if (previewPlan && dayIdx >= 0 && host.startSavedDay) {
    El simBtn = el("button", "btn ghost", "▶ " + t("saved.startSim"));
    simBtn.type("button");
    simBtn.onclick([this, plan = *previewPlan, dayIdx] {
      if (host.startSavedDay) host.startSavedDay(plan, dayIdx, true);
    });
    El autoBtn = el("button", "btn ghost bm-autopilot-3d-btn", "🤖 " + t("saved.autopilotIn3d"));
    autoBtn.type("button");
    autoBtn.onclick([this, plan = *previewPlan, dayIdx] {
      if (host.startSavedDay) host.startSavedDay(plan, dayIdx, false);
    });
    goRow.append(simBtn, autoBtn);
  }
  routePreviewBar.append(goRow);
}

void BigMap::closeTrackPreview(bool reopenSaved) {
  if (trackPreviewBar) trackPreviewBar.hidden(true);
  if (reopenSaved && planBox) {
    planTab = "saved";
    planBox.hidden(false);
    applyPlanViewPrefs();
    fillPlan();
  }
  invalidateMapSnap();
  redraw();
}

void BigMap::openTrackPreview(const GpsTrackRecord& rec) {
  std::vector<float> countedLine;
  std::vector<float> uncountedLine;
  std::vector<float> allPts;
  const float nanF = std::numeric_limits<float>::quiet_NaN();
  bool lastWasCounted = false;
  bool lastWasUncounted = false;
  for (const GpxTrackPoint& pt : rec.points) {
    const auto [wx, wz] = host.worldFromLatLon ? host.worldFromLatLon(pt.lat, pt.lon) : latLonToWorld(pt.lat, pt.lon);
    if (!std::isfinite(wx) || !std::isfinite(wz)) continue;
    const float fx = static_cast<float>(wx);
    const float fz = static_cast<float>(wz);
    allPts.push_back(fx);
    allPts.push_back(fz);
    const bool isCounted = rec.countForUnique && pt.counted;
    if (isCounted) {
      if (!lastWasCounted && !countedLine.empty()) {
        countedLine.push_back(nanF);
        countedLine.push_back(nanF);
      }
      countedLine.push_back(fx);
      countedLine.push_back(fz);
      lastWasCounted = true;
      lastWasUncounted = false;
    } else {
      if (!lastWasUncounted && !uncountedLine.empty()) {
        uncountedLine.push_back(nanF);
        uncountedLine.push_back(nanF);
      }
      uncountedLine.push_back(fx);
      uncountedLine.push_back(fz);
      lastWasUncounted = true;
      lastWasCounted = false;
    }
  }
  if (allPts.size() < 4) {
    planStatusMsg = t("saved.trackTooShort");
    if (planBox && !planBox.hidden()) fillPlan();
    return;
  }
  previewGpsRecord = rec;
  if (countedLine.size() >= 4) previewGpsLine = std::move(countedLine);
  else previewGpsLine.reset();
  if (uncountedLine.size() >= 4) previewGpsUncountedLine = std::move(uncountedLine);
  else previewGpsUncountedLine.reset();

  // Hide covering panels so the map & track are immediately visible!
  setNavMapView(false);
  closeRoutePreview(false);
  if (planBox) planBox.hidden(true);
  if (spotBar) spotBar.hidden(true);

  if (trackPreviewBar) {
    const std::string lang = host.lang();
    trackPreviewBar.replaceChildren();
    El head = el("div", "bm-day-head");
    head.append(el("b", "", "🗺 " + rec.title));
    El closeRow = el("div", "bm-head-tools");
    El backBtn = el("button", "btn ghost", "← " + t("planTab.saved"));
    backBtn.type("button");
    backBtn.onclick([this] { closeTrackPreview(true); });
    El xBtn = el("button", "bm-x", "✕");
    xBtn.type("button");
    xBtn.setAttribute("aria-label", t("realityClose"));
    xBtn.onclick([this] {
      previewGpsLine.reset();
      previewGpsUncountedLine.reset();
      previewGpsRecord.reset();
      closeTrackPreview(false);
    });
    closeRow.append(backBtn, xBtn);
    head.append(closeRow);
    trackPreviewBar.append(head);
    addWindowControls(trackPreviewBar, head, node, "drivesim.win.track", t("winFold"), t("winUnfold"), t("planExpand"), t("planRestore"));

    El metaRow = el("div", "bm-row");
    metaRow.append(el("small", "bm-result",
                      fmtKm(rec.distanceM, lang) + " · " + fmtDuration(rec.durationSec) + " · " +
                          std::to_string(rec.points.size()) + " GPS"));
    if (previewGpsLine && !previewGpsLine->empty()) {
      metaRow.append(el("span", "bm-badge bm-legend-counted", "● " + t("saved.legendCounted")));
    }
    if (previewGpsUncountedLine && !previewGpsUncountedLine->empty()) {
      metaRow.append(el("span", "bm-badge warn bm-legend-excluded", "⊘ " + t("saved.legendExcluded")));
    }
    trackPreviewBar.append(metaRow);

    El actRow = el("div", "bm-row");
    if (host.startGpsTrackIn3d) {
      El drvBtn = el("button", "btn bm-track-3d-btn", "▶ " + t("saved.driveIn3d"));
      drvBtn.type("button");
      drvBtn.onclick([this, rec] {
        if (host.startGpsTrackIn3d) host.startGpsTrackIn3d(rec, true);
      });
      El autoBtn = el("button", "btn ghost bm-autopilot-3d-btn", "🤖 " + t("saved.autopilotIn3d"));
      autoBtn.type("button");
      autoBtn.onclick([this, rec] {
        if (host.startGpsTrackIn3d) host.startGpsTrackIn3d(rec, false);
      });
      actRow.append(drvBtn, autoBtn);
    }
    El toggleCnt = el("button", "btn ghost bm-track-count-btn",
                      t(rec.countForUnique ? "saved.excludeUnique" : "saved.includeUnique"));
    toggleCnt.type("button");
    toggleCnt.onclick([this, rec] {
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
      openTrackPreview(copy);
    });
    actRow.append(toggleCnt);
    trackPreviewBar.append(actRow);
    trackPreviewBar.hidden(false);
  }
  showAll(allPts);
  invalidateMapSnap();
  redraw();
}

void BigMap::openSavedPlanPreview(const SavedPlan& plan) {
  previewPlan = plan;
  previewDayIndex = -1;
  previewGpsRecord.reset();
  std::vector<float> allPts;
  for (const DayPlan& d : plan.days)
    for (double v : d.line) allPts.push_back(static_cast<float>(v));
  setNavMapView(false);
  closeRoutePreview(false);
  if (planBox) planBox.hidden(true);
  if (spotBar) spotBar.hidden(true);

  if (trackPreviewBar) {
    const std::string lang = host.lang();
    double totalM = 0.0;
    for (const DayPlan& d : plan.days) totalM += d.metres;
    trackPreviewBar.replaceChildren();
    El head = el("div", "bm-day-head");
    head.append(el("b", "", "🗺 " + plan.title + " (" + std::to_string(plan.days.size()) + " " + t("zone.daysUnit") + ")"));
    El closeRow = el("div", "bm-head-tools");
    El backBtn = el("button", "btn ghost", "← " + t("planTab.saved"));
    backBtn.type("button");
    backBtn.onclick([this] { closeTrackPreview(true); });
    El xBtn = el("button", "bm-x", "✕");
    xBtn.type("button");
    xBtn.setAttribute("aria-label", t("realityClose"));
    xBtn.onclick([this] { closeTrackPreview(false); });
    closeRow.append(backBtn, xBtn);
    head.append(closeRow);
    trackPreviewBar.append(head);
    addWindowControls(trackPreviewBar, head, node, "drivesim.win.track", t("winFold"), t("winUnfold"), t("planExpand"), t("planRestore"));

    trackPreviewBar.append(el("small", "bm-result",
                              t("planTransport." + plan.transport) + " · " + fmtKm(totalM, lang)));
    El actRow = el("div", "bm-row");
    if (!plan.days.empty()) {
      El editBtn = el("button", "btn ghost", "👁 " + t("navView.previewEditBtn"));
      editBtn.type("button");
      editBtn.onclick([this] {
        if (trackPreviewBar) trackPreviewBar.hidden(true);
        previewDayIndex = 0;
        openRoutePreview();
      });
      actRow.append(editBtn);
      if (host.startSavedDay) {
        El drvBtn = el("button", "btn", "▶ " + t("saved.startSim"));
        drvBtn.type("button");
        drvBtn.onclick([this, plan] {
          if (host.startSavedDay) host.startSavedDay(plan, 0, true);
        });
        El autoBtn = el("button", "btn ghost bm-autopilot-3d-btn", "🤖 " + t("saved.autopilotIn3d"));
        autoBtn.type("button");
        autoBtn.onclick([this, plan] {
          if (host.startSavedDay) host.startSavedDay(plan, 0, false);
        });
        actRow.append(drvBtn, autoBtn);
      }
    }
    trackPreviewBar.append(actRow);
    trackPreviewBar.hidden(false);
  }
  if (allPts.size() >= 4) showAll(allPts);
  invalidateMapSnap();
  redraw();
}

void BigMap::routeBatchColorRgb(size_t idx, float& r, float& g, float& b) {
  if (idx < 16) {
    const char* hex = ROUTE_BATCH_PALETTE[idx];
    auto nib = [](char ch) -> int {
      if (ch >= '0' && ch <= '9') return ch - '0';
      if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
      if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
      return 0;
    };
    r = static_cast<float>((nib(hex[1]) << 4) | nib(hex[2])) / 255.0f;
    g = static_cast<float>((nib(hex[3]) << 4) | nib(hex[4])) / 255.0f;
    b = static_cast<float>((nib(hex[5]) << 4) | nib(hex[6])) / 255.0f;
    return;
  }
  const double hue = std::fmod(static_cast<double>(idx) * 137.50776405 + 24.0, 360.0);
  hslToRgb(hue, 0.95, 0.56, r, g, b);
}

std::string BigMap::routeBatchColorHex(size_t idx) {
  if (idx < 16) return ROUTE_BATCH_PALETTE[idx];
  float r = 0, g = 0, b = 0;
  routeBatchColorRgb(idx, r, g, b);
  char buf[16];
  std::snprintf(buf, sizeof buf, "#%02x%02x%02x",
                static_cast<int>(std::lround(r * 255.0f)),
                static_cast<int>(std::lround(g * 255.0f)),
                static_cast<int>(std::lround(b * 255.0f)));
  return buf;
}

namespace {

inline int popcount64(uint64_t x) {
  x = x - ((x >> 1) & 0x5555555555555555ULL);
  x = (x & 0x3333333333333333ULL) + ((x >> 2) & 0x3333333333333333ULL);
  return static_cast<int>((((x + (x >> 4)) & 0x0f0f0f0f0f0f0f0fULL) * 0x0101010101010101ULL) >> 56);
}

inline uint64_t hashBatchCorridor(double x0, double z0, double x1, double z1) {
  const int64_t ax = static_cast<int64_t>(std::llround(x0 / 14.0));
  const int64_t az = static_cast<int64_t>(std::llround(z0 / 14.0));
  const int64_t bx = static_cast<int64_t>(std::llround(x1 / 14.0));
  const int64_t bz = static_cast<int64_t>(std::llround(z1 / 14.0));
  const bool flip = (ax > bx) || (ax == bx && az > bz);
  const uint64_t h1 = static_cast<uint64_t>((flip ? bx : ax) * 73856093LL) ^ static_cast<uint64_t>((flip ? bz : az) * 19349663LL);
  const uint64_t h2 = static_cast<uint64_t>((flip ? ax : bx) * 83492791LL) ^ static_cast<uint64_t>((flip ? az : bz) * 2971215073LL);
  return (h1 * 0x9e3779b97f4a7c15ULL) ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
}

uint64_t fingerprintPreviewPlan(const SavedPlan& plan) {
  uint64_t h = 1469598103934665603ULL;
  auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ULL; };
  for (unsigned char c : plan.id) mix(static_cast<uint64_t>(c));
  mix(plan.roundTrip ? 1ULL : 2ULL);
  mix(static_cast<uint64_t>(plan.days.size()));
  mix(static_cast<uint64_t>(std::llround(plan.start.x * 10.0)));
  mix(static_cast<uint64_t>(std::llround(plan.start.z * 10.0)));
  for (const DayPlan& dp : plan.days) {
    mix(static_cast<uint64_t>(dp.line.size()));
    mix(static_cast<uint64_t>(std::llround(dp.metres * 10.0)));
    if (dp.line.size() >= 4) {
      mix(static_cast<uint64_t>(std::llround(dp.line[0] * 10.0)));
      mix(static_cast<uint64_t>(std::llround(dp.line[1] * 10.0)));
      const size_t mid = (dp.line.size() / 4) * 2;
      mix(static_cast<uint64_t>(std::llround(dp.line[mid] * 10.0)));
      mix(static_cast<uint64_t>(std::llround(dp.line[mid + 1] * 10.0)));
      mix(static_cast<uint64_t>(std::llround(dp.line[dp.line.size() - 2] * 10.0)));
      mix(static_cast<uint64_t>(std::llround(dp.line.back() * 10.0)));
    }
  }
  return h == 0 ? 1ULL : h;
}

}  // namespace

void BigMap::ensureBatchCache() const {
  if (!previewPlan || previewPlan->days.empty()) {
    if (batchCachePlanSig != 0 || !batchDayCache.empty()) {
      batchCachePlanSig = 0;
      batchDayCache.clear();
      batchScreenLinesCache.clear();
      batchScreenCacheValid = false;
    }
    return;
  }
  const uint64_t sig = fingerprintPreviewPlan(*previewPlan);
  if (sig == batchCachePlanSig && batchDayCache.size() == previewPlan->days.size()) return;

  const size_t nDays = previewPlan->days.size();
  batchDayCache.assign(nDays, BatchDayCache{});
  const double depX = previewPlan->start.x;
  const double depZ = previewPlan->start.z;
  size_t totalSegs = 0;

  constexpr size_t kChunkPts = 64;
  for (size_t di = 0; di < nDays; ++di) {
    const DayPlan& dp = previewPlan->days[di];
    BatchDayCache& dc = batchDayCache[di];
    const size_t nPts = dp.line.size() / 2;
    dc.nPts = nPts;
    if (nPts < 2) continue;
    totalSegs += (nPts - 1);

    float rMinX = 1e30f, rMaxX = -1e30f, rMinZ = 1e30f, rMaxZ = -1e30f;
    dc.cumWorldM.assign(nPts, 0.0);
    size_t bestBadgeIdx = nPts / 2;
    double bestBadgeD2 = -1.0;
    const size_t badgeStep = std::max<size_t>(1, nPts / 64);

    dc.chunks.reserve((nPts + kChunkPts - 1) / kChunkPts);
    for (size_t cStart = 0; cStart + 1 < nPts; cStart += kChunkPts) {
      const size_t cEnd = std::min(nPts - 1, cStart + kChunkPts);
      BatchChunkBox ch;
      ch.startPt = cStart;
      ch.endPt = cEnd;
      ch.minX = 1e30f;
      ch.maxX = -1e30f;
      ch.minZ = 1e30f;
      ch.maxZ = -1e30f;
      for (size_t i = cStart; i <= cEnd; ++i) {
        const double wx = dp.line[i * 2];
        const double wz = dp.line[i * 2 + 1];
        if (!std::isfinite(wx) || !std::isfinite(wz)) continue;
        const float fx = static_cast<float>(wx);
        const float fz = static_cast<float>(wz);
        if (fx < ch.minX) ch.minX = fx;
        if (fx > ch.maxX) ch.maxX = fx;
        if (fz < ch.minZ) ch.minZ = fz;
        if (fz > ch.maxZ) ch.maxZ = fz;
      }
      if (ch.minX <= ch.maxX) {
        if (ch.minX < rMinX) rMinX = ch.minX;
        if (ch.maxX > rMaxX) rMaxX = ch.maxX;
        if (ch.minZ < rMinZ) rMinZ = ch.minZ;
        if (ch.maxZ > rMaxZ) rMaxZ = ch.maxZ;
        dc.chunks.push_back(ch);
      }
    }
    dc.minX = rMinX;
    dc.maxX = rMaxX;
    dc.minZ = rMinZ;
    dc.maxZ = rMaxZ;

    for (size_t i = 0; i < nPts; ++i) {
      const double wx = dp.line[i * 2];
      const double wz = dp.line[i * 2 + 1];
      if (i > 0) {
        const double px = dp.line[(i - 1) * 2];
        const double pz = dp.line[(i - 1) * 2 + 1];
        const double dw = (std::isfinite(wx) && std::isfinite(wz) && std::isfinite(px) && std::isfinite(pz))
                              ? std::hypot(wx - px, wz - pz)
                              : 0.0;
        dc.cumWorldM[i] = dc.cumWorldM[i - 1] + dw;
      }
      if (previewPlan->roundTrip && (i % badgeStep == 0) && std::isfinite(wx) && std::isfinite(wz)) {
        const double d2 = (wx - depX) * (wx - depX) + (wz - depZ) * (wz - depZ);
        if (d2 > bestBadgeD2) {
          bestBadgeD2 = d2;
          bestBadgeIdx = i;
        }
      }
    }
    if (bestBadgeIdx < nPts && std::isfinite(dp.line[bestBadgeIdx * 2]) && std::isfinite(dp.line[bestBadgeIdx * 2 + 1])) {
      dc.badgeWx = dp.line[bestBadgeIdx * 2];
      dc.badgeWz = dp.line[bestBadgeIdx * 2 + 1];
      dc.hasBadge = true;
    }
    dc.turnarounds = extractRouteTurnarounds(dp.line);
  }

  // Precompute static world-space metro-map lateral shifts & congested-stem overdraw deduplication ONCE per batch!
  if (nDays >= 2) {
    const size_t maxTracked = std::min<size_t>(nDays, 63);
    std::unordered_map<uint64_t, uint64_t> segMask;
    segMask.reserve(std::min<size_t>(totalSegs, 131072));
    for (size_t di = 0; di < maxTracked; ++di) {
      const std::vector<double>& ln = previewPlan->days[di].line;
      const size_t nPts = ln.size() / 2;
      const uint64_t bit = 1ULL << di;
      for (size_t i = 0; i + 1 < nPts; ++i) {
        const double x0 = ln[i * 2], z0 = ln[i * 2 + 1];
        const double x1 = ln[(i + 1) * 2], z1 = ln[(i + 1) * 2 + 1];
        if (!std::isfinite(x0) || !std::isfinite(z0) || !std::isfinite(x1) || !std::isfinite(z1)) continue;
        segMask[hashBatchCorridor(x0, z0, x1, z1)] |= bit;
      }
    }

    constexpr float kRibbonSpacingPx = 4.6f;
    constexpr float kMaxOffsetPx = 15.0f;
    constexpr int kMaxCongestedRibbons = 8;
    for (size_t di = 0; di < maxTracked; ++di) {
      const std::vector<double>& ln = previewPlan->days[di].line;
      BatchDayCache& dc = batchDayCache[di];
      const size_t nPts = dc.nPts;
      if (nPts < 2) continue;

      std::vector<float> rawShift(nPts, 0.0f);
      std::vector<uint8_t> hasShift(nPts, 0);
      dc.congestedSkip.assign(nPts - 1, 0);
      const uint64_t lowerMask = (1ULL << di) - 1ULL;
      for (size_t i = 0; i + 1 < nPts; ++i) {
        const double x0 = ln[i * 2], z0 = ln[i * 2 + 1];
        const double x1 = ln[(i + 1) * 2], z1 = ln[(i + 1) * 2 + 1];
        if (!std::isfinite(x0) || !std::isfinite(z0) || !std::isfinite(x1) || !std::isfinite(z1)) continue;
        const auto it = segMask.find(hashBatchCorridor(x0, z0, x1, z1));
        if (it == segMask.end()) continue;
        const uint64_t mask = it->second;
        const int total = popcount64(mask);
        if (total <= 1) continue;
        const int slot = popcount64(mask & lowerMask);
        const float step = std::min(kRibbonSpacingPx, (2.0f * kMaxOffsetPx) / static_cast<float>(total - 1));
        const float sh = (static_cast<float>(slot) - 0.5f * static_cast<float>(total - 1)) * step;
        rawShift[i] = hasShift[i] ? (0.5f * (rawShift[i] + sh)) : sh;
        hasShift[i] = 1;
        rawShift[i + 1] = sh;
        hasShift[i + 1] = 1;

        if (total > kMaxCongestedRibbons) {
          const bool keepRibbon = (slot == 0) || (slot == total - 1) ||
                                  (((slot * kMaxCongestedRibbons) / total) != (((slot - 1) * kMaxCongestedRibbons) / total));
          if (!keepRibbon) dc.congestedSkip[i] = 1;
        }
      }
      dc.shiftPx.resize(nPts);
      for (size_t i = 0; i < nPts; ++i) {
        if (i > 0 && i + 1 < nPts) {
          dc.shiftPx[i] = 0.25f * rawShift[i - 1] + 0.5f * rawShift[i] + 0.25f * rawShift[i + 1];
        } else {
          dc.shiftPx[i] = rawShift[i];
        }
      }
    }
  }

  batchCachePlanSig = sig;
  batchScreenCacheValid = false;
}

void BigMap::computeRouteBadgeAnchors(double W, double H) {
  lastRouteBadges.clear();
  if (!previewPlan || previewPlan->days.empty()) return;
  ensureBatchCache();
  const auto pt = [this, W, H](double x, double z) { return worldToScreen(x, z, W, H); };
  for (size_t di = 0; di < batchDayCache.size(); ++di) {
    const BatchDayCache& dc = batchDayCache[di];
    if (!dc.hasBadge) continue;
    auto [bx, by] = pt(dc.badgeWx, dc.badgeWz);
    if (bx < -42.0 || bx > W + 42.0 || by < -42.0 || by > H + 42.0) continue;
    // Nudge slightly if overlapping another visible route's badge
    for (int tries = 0; tries < 6; ++tries) {
      bool collide = false;
      for (const RouteBadgeAnchor& prev : lastRouteBadges) {
        if (std::hypot(bx - prev.x, by - prev.y) < 23.0) {
          collide = true;
          const double ang = static_cast<double>(di) * 1.15 + tries * 0.85;
          bx += std::cos(ang) * 18.0;
          by += std::sin(ang) * 18.0;
          break;
        }
      }
      if (!collide) break;
    }
    lastRouteBadges.push_back(RouteBadgeAnchor{static_cast<int>(di), bx, by});
  }
}

const std::vector<std::vector<float>>& BigMap::getBatchScreenLines(double W, double H, bool fastInteractive) const {
  ensureBatchCache();
  if (!previewPlan || previewPlan->days.empty()) {
    batchScreenLinesCache.clear();
    batchScreenCacheValid = false;
    return batchScreenLinesCache;
  }

  const BatchScreenCacheKey key{
      batchCachePlanSig, W, H, cx, cz, scale,
      activeMapRotationRad(), activeAnchorYRatio(), activePitchScaleY(), activePitchZoom(),
      previewDayIndex, batchSoloMode, fastInteractive,
  };
  if (batchScreenCacheValid && batchScreenKey == key && batchScreenLinesCache.size() == previewPlan->days.size()) {
    return batchScreenLinesCache;
  }

  const size_t nDays = previewPlan->days.size();
  batchScreenLinesCache.resize(nDays);

  // Conservative world-space viewport AABB (handles 2D, rotated, and tilted 2.5D perspective views cleanly)
  const double padPx = 56.0;
  const double corners[4][2] = {{-padPx, -padPx}, {W + padPx, -padPx}, {-padPx, H + padPx}, {W + padPx, H + padPx}};
  double wMinX = 1e30, wMaxX = -1e30, wMinZ = 1e30, wMaxZ = -1e30;
  for (const auto& pt : corners) {
    const auto [wx, wz] = screenToWorld(pt[0], pt[1], W, H);
    if (wx < wMinX) wMinX = wx;
    if (wx > wMaxX) wMaxX = wx;
    if (wz < wMinZ) wMinZ = wz;
    if (wz > wMaxZ) wMaxZ = wz;
  }
  const double extraWorld = 24.0 / std::max(1e-4, scale);
  const float vMinX = static_cast<float>(wMinX - extraWorld);
  const float vMaxX = static_cast<float>(wMaxX + extraWorld);
  const float vMinZ = static_cast<float>(wMinZ - extraWorld);
  const float vMaxZ = static_cast<float>(wMaxZ + extraWorld);

  const float qnan = std::numeric_limits<float>::quiet_NaN();
  for (size_t di = 0; di < nDays; ++di) {
    std::vector<float>& dst = batchScreenLinesCache[di];
    dst.clear();
    const bool sel = (previewDayIndex < 0 || previewDayIndex == static_cast<int>(di));
    if (!sel && batchSoloMode) continue;
    if (di >= batchDayCache.size()) continue;
    const BatchDayCache& dc = batchDayCache[di];
    if (dc.nPts < 2) continue;
    if (dc.maxX < vMinX || dc.minX > vMaxX || dc.maxZ < vMinZ || dc.minZ > vMaxZ) continue;

    const std::vector<double>& ln = previewPlan->days[di].line;
    const bool singleSel = (previewDayIndex == static_cast<int>(di));
    const float minSegPx = singleSel
                               ? (fastInteractive ? 2.4f : 1.4f)
                               : (sel ? (fastInteractive ? 4.4f : (nDays >= 8 ? 2.8f : 1.9f))
                                      : (fastInteractive ? 5.8f : 3.6f));
    const float minSegPx2 = minSegPx * minSegPx;
    const float turnDevPx = singleSel ? 0.85f : (fastInteractive ? 2.2f : 1.25f);
    const bool useOffset = (previewDayIndex < 0 && nDays >= 2 && dc.shiftPx.size() == dc.nPts);
    const bool useCongestSkip =
        (previewDayIndex < 0 && nDays > 8 && dc.congestedSkip.size() + 1 == dc.nPts && (scale < 0.35 || fastInteractive));

    bool inRun = false;
    size_t lastVisPt = std::numeric_limits<size_t>::max();
    float lastEmitX = 0.0f, lastEmitY = 0.0f;
    float prevRawX = 0.0f, prevRawY = 0.0f;
    float prevDirX = 0.0f, prevDirY = 0.0f;
    bool hasPrevDir = false;

    auto applyShift = [&](float px, float py, float tdx, float tdy, float sh, float& outX, float& outY) {
      if (std::fabs(sh) <= 0.05f) {
        outX = px;
        outY = py;
        return;
      }
      const float sl = std::hypot(tdx, tdy);
      if (sl < 0.35f) {
        outX = px;
        outY = py;
        return;
      }
      if (tdx < -1e-3f || (std::fabs(tdx) <= 1e-3f && tdy < 0.0f)) {
        tdx = -tdx;
        tdy = -tdy;
      }
      outX = px + (-tdy / sl) * sh;
      outY = py + (tdx / sl) * sh;
    };

    for (const BatchChunkBox& ch : dc.chunks) {
      if (ch.maxX < vMinX || ch.minX > vMaxX || ch.maxZ < vMinZ || ch.minZ > vMaxZ) {
        inRun = false;
        hasPrevDir = false;
        continue;
      }
      for (size_t i = ch.startPt; i <= ch.endPt; ++i) {
        if (inRun && i == lastVisPt) continue;
        const double wx = ln[i * 2];
        const double wz = ln[i * 2 + 1];
        if (!std::isfinite(wx) || !std::isfinite(wz)) {
          inRun = false;
          hasPrevDir = false;
          continue;
        }
        if (useCongestSkip) {
          const bool skipPrev = (i == 0) || (dc.congestedSkip[i - 1] != 0);
          const bool skipNext = (i + 1 >= dc.nPts) || (dc.congestedSkip[i] != 0);
          if (skipPrev && skipNext) {
            inRun = false;
            hasPrevDir = false;
            continue;
          }
        }

        const auto [pxD, pyD] = worldToScreen(wx, wz, W, H);
        const float px = static_cast<float>(pxD);
        const float py = static_cast<float>(pyD);

        if (!inRun) {
          if (!dst.empty()) {
            dst.push_back(qnan);
            dst.push_back(qnan);
          }
          float ex = px, ey = py;
          if (useOffset && std::fabs(dc.shiftPx[i]) > 0.05f && i + 1 < dc.nPts &&
              std::isfinite(ln[(i + 1) * 2]) && std::isfinite(ln[(i + 1) * 2 + 1])) {
            const auto [nxD, nyD] = worldToScreen(ln[(i + 1) * 2], ln[(i + 1) * 2 + 1], W, H);
            applyShift(px, py, static_cast<float>(nxD) - px, static_cast<float>(nyD) - py, dc.shiftPx[i], ex, ey);
          }
          dst.push_back(ex);
          dst.push_back(ey);
          inRun = true;
          lastEmitX = px;
          lastEmitY = py;
          prevRawX = px;
          prevRawY = py;
          hasPrevDir = false;
          lastVisPt = i;
          continue;
        }

        const bool forceEnd = (i == ch.endPt) || (i + 1 == dc.nPts) ||
                              (useCongestSkip && i + 1 < dc.nPts && dc.congestedSkip[i] != 0);
        const float dx = px - lastEmitX;
        const float dy = py - lastEmitY;
        const float d2 = dx * dx + dy * dy;
        if (!forceEnd && d2 < minSegPx2) {
          const float perp = hasPrevDir ? std::fabs(dx * prevDirY - dy * prevDirX) : 0.0f;
          if (perp < turnDevPx) {
            prevRawX = px;
            prevRawY = py;
            lastVisPt = i;
            continue;
          }
        }
        float ex = px, ey = py;
        if (useOffset) {
          float tdx = px - prevRawX;
          float tdy = py - prevRawY;
          if (tdx * tdx + tdy * tdy < 0.25f) {
            tdx = dx;
            tdy = dy;
          }
          applyShift(px, py, tdx, tdy, dc.shiftPx[i], ex, ey);
        }
        dst.push_back(ex);
        dst.push_back(ey);
        if (d2 > 0.25f) {
          const float invL = 1.0f / std::sqrt(d2);
          prevDirX = dx * invL;
          prevDirY = dy * invL;
          hasPrevDir = true;
        }
        lastEmitX = px;
        lastEmitY = py;
        prevRawX = px;
        prevRawY = py;
        lastVisPt = i;
        if (useCongestSkip && i + 1 < dc.nPts && dc.congestedSkip[i] != 0) {
          inRun = false;
          hasPrevDir = false;
        }
      }
    }
  }

  batchScreenKey = key;
  batchScreenCacheValid = true;
  return batchScreenLinesCache;
}

std::vector<std::vector<float>> BigMap::buildBatchScreenLines(double W, double H) const {
  return getBatchScreenLines(W, H, false);
}

std::vector<RouteTimecode> BigMap::extractCachedRouteTimecodes(size_t dayIndex, double estSeconds, double fallbackSpeedKmh,
                                                               double W, double H, bool offsetStart) const {
  std::vector<RouteTimecode> out;
  ensureBatchCache();
  if (!previewPlan || dayIndex >= previewPlan->days.size() || dayIndex >= batchDayCache.size()) return out;
  const DayPlan& dp = previewPlan->days[dayIndex];
  const BatchDayCache& dc = batchDayCache[dayIndex];
  const size_t nPts = dc.nPts;
  if (nPts < 2 || dc.cumWorldM.size() != nPts) return out;

  const double totalWorldM = dc.cumWorldM.back();
  const double totalScreenPx = totalWorldM * scale * activePitchZoom();
  if (totalWorldM < 25.0 || totalScreenPx < 24.0) return out;

  const double speedMs = std::max(3.0, fallbackSpeedKmh) / 3.6;
  const double totalSec = (estSeconds > 1.0 && std::isfinite(estSeconds)) ? estSeconds : (totalWorldM / speedMs);
  const double totalMin = totalSec / 60.0;
  if (totalMin < 0.5) return out;

  const double pxPerMin = totalScreenPx / std::max(0.5, totalMin);
  static constexpr int kSteps[] = {1, 2, 5, 10, 15, 30, 60};
  int stepMin = 60;
  for (int cand : kSteps) {
    if (static_cast<double>(cand) * pxPerMin >= 54.0) {
      stepMin = cand;
      break;
    }
  }

  auto sampleAtWorldDist = [&](double targetW, double& sxOut, double& syOut) -> bool {
    const double clamped = std::clamp(targetW, 0.0, totalWorldM);
    auto it = std::lower_bound(dc.cumWorldM.begin(), dc.cumWorldM.end(), clamped);
    size_t idx = static_cast<size_t>(it - dc.cumWorldM.begin());
    double wx = 0.0, wz = 0.0;
    if (idx == 0) {
      wx = dp.line[0];
      wz = dp.line[1];
    } else {
      if (idx >= nPts) idx = nPts - 1;
      const double d0 = dc.cumWorldM[idx - 1], d1 = dc.cumWorldM[idx];
      const double t = (d1 > d0 + 1e-6) ? std::clamp((clamped - d0) / (d1 - d0), 0.0, 1.0) : 0.0;
      const double x0 = dp.line[(idx - 1) * 2], z0 = dp.line[(idx - 1) * 2 + 1];
      const double x1 = dp.line[idx * 2], z1 = dp.line[idx * 2 + 1];
      if (!std::isfinite(x0) || !std::isfinite(z0) || !std::isfinite(x1) || !std::isfinite(z1)) return false;
      wx = x0 + (x1 - x0) * t;
      wz = z0 + (z1 - z0) * t;
    }
    if (!std::isfinite(wx) || !std::isfinite(wz)) return false;
    const auto [sx, sy] = worldToScreen(wx, wz, W, H);
    sxOut = sx;
    syOut = sy;
    return std::isfinite(sxOut) && std::isfinite(syOut);
  };

  auto tryEmit = [&](double targetW, int minute, bool isStart, bool isEnd) {
    if (out.size() >= 90) return;
    double sx = 0.0, sy = 0.0;
    if (!sampleAtWorldDist(targetW, sx, sy)) return;
    if (sx < -24.0 || sx > W + 24.0 || sy < -16.0 || sy > H + 16.0) return;
    const double minSep = isStart ? 0.0 : 44.0;
    for (const RouteTimecode& prev : out) {
      if (std::hypot(sx - prev.sx, sy - prev.sy) < minSep) return;
    }
    out.push_back(RouteTimecode{sx, sy, minute, isStart, isEnd});
  };

  const double startOffsetW = (offsetStart && totalScreenPx >= 60.0)
                                  ? std::min(totalWorldM * 0.08, (20.0 / std::max(1.0, totalScreenPx)) * totalWorldM)
                                  : 0.0;
  tryEmit(startOffsetW, 0, true, false);

  const int maxMin = static_cast<int>(std::floor(totalMin));
  for (int m = stepMin; m <= maxMin; m += stepMin) {
    const double targetW = (static_cast<double>(m) / totalMin) * totalWorldM;
    tryEmit(targetW, m, false, m == maxMin);
  }
  const int endMin = static_cast<int>(std::lround(totalMin));
  if (endMin > 0 && (out.empty() || out.back().minute != endMin)) {
    const double endW = offsetStart ? totalWorldM * 0.985 : totalWorldM;
    tryEmit(endW, endMin, false, true);
  }
  return out;
}

std::vector<BigMap::RouteHit> BigMap::hitPreviewRoutesAt(double px, double py, double W, double H) const {
  std::vector<RouteHit> hits;
  if (!previewPlan || previewPlan->days.empty()) return hits;
  ensureBatchCache();
  const size_t nDays = previewPlan->days.size();
  std::vector<double> bestPerDay(nDays, 1e9);

  // 1. Check numbered route badges first (generous 28 px smartphone thumb radius)
  for (const RouteBadgeAnchor& ba : lastRouteBadges) {
    if (ba.dayIndex < 0 || static_cast<size_t>(ba.dayIndex) >= nDays) continue;
    if (batchSoloMode && previewDayIndex >= 0 && ba.dayIndex != previewDayIndex) continue;
    const double d = std::hypot(px - ba.x, py - ba.y);
    if (d <= 28.0) {
      bestPerDay[static_cast<size_t>(ba.dayIndex)] = std::min(bestPerDay[static_cast<size_t>(ba.dayIndex)], d * 0.72);
    }
  }

  // 2. Check distance to cached projected (& laterally offset) colored polyline segments (30 px touch tolerance)
  const std::vector<std::vector<float>>& screenLines = getBatchScreenLines(W, H, false);
  for (size_t di = 0; di < nDays; ++di) {
    if (batchSoloMode && previewDayIndex >= 0 && static_cast<int>(di) != previewDayIndex) continue;
    if (di >= screenLines.size()) continue;
    const std::vector<float>& spts = screenLines[di];
    const size_t nPts = spts.size() / 2;
    if (nPts < 2) continue;
    double minD = bestPerDay[di];
    bool hasPrev = false;
    double x0 = 0.0, y0 = 0.0;
    for (size_t i = 0; i < nPts; ++i) {
      const double x1 = static_cast<double>(spts[i * 2]);
      const double y1 = static_cast<double>(spts[i * 2 + 1]);
      if (!std::isfinite(x1) || !std::isfinite(y1)) {
        hasPrev = false;
        continue;
      }
      if (hasPrev) {
        const double vx = x1 - x0, vy = y1 - y0;
        const double len2 = vx * vx + vy * vy;
        const double tSeg = len2 > 1e-6 ? std::clamp(((px - x0) * vx + (py - y0) * vy) / len2, 0.0, 1.0) : 0.0;
        const double d = std::hypot(px - (x0 + vx * tSeg), py - (y0 + vy * tSeg));
        if (d < minD) minD = d;
      }
      x0 = x1;
      y0 = y1;
      hasPrev = true;
    }
    if (minD <= 30.0) bestPerDay[di] = minD;
  }

  // 3. For congested stems (>8 overlapping routes) where display deduplication omitted interior ribbons,
  //    check cached world-space chunks near the tap point so EVERY overlapping route remains selectable!
  if (previewDayIndex < 0 && nDays > 8) {
    const auto [tapWx, tapWz] = screenToWorld(px, py, W, H);
    const double tolWorld = 34.0 / std::max(1e-4, scale);
    const float qMinX = static_cast<float>(tapWx - tolWorld);
    const float qMaxX = static_cast<float>(tapWx + tolWorld);
    const float qMinZ = static_cast<float>(tapWz - tolWorld);
    const float qMaxZ = static_cast<float>(tapWz + tolWorld);
    for (size_t di = 0; di < nDays && di < batchDayCache.size(); ++di) {
      if (bestPerDay[di] <= 30.0) continue;
      const BatchDayCache& dc = batchDayCache[di];
      if (dc.maxX < qMinX || dc.minX > qMaxX || dc.maxZ < qMinZ || dc.minZ > qMaxZ) continue;
      const std::vector<double>& ln = previewPlan->days[di].line;
      double minD = bestPerDay[di];
      for (const BatchChunkBox& ch : dc.chunks) {
        if (ch.maxX < qMinX || ch.minX > qMaxX || ch.maxZ < qMinZ || ch.minZ > qMaxZ) continue;
        for (size_t i = ch.startPt; i < ch.endPt; ++i) {
          const auto [ax, ay] = worldToScreen(ln[i * 2], ln[i * 2 + 1], W, H);
          const auto [bx, by] = worldToScreen(ln[(i + 1) * 2], ln[(i + 1) * 2 + 1], W, H);
          const double vx = bx - ax, vy = by - ay;
          const double len2 = vx * vx + vy * vy;
          const double tSeg = len2 > 1e-6 ? std::clamp(((px - ax) * vx + (py - ay) * vy) / len2, 0.0, 1.0) : 0.0;
          const double d = std::hypot(px - (ax + vx * tSeg), py - (ay + vy * tSeg));
          if (d < minD) minD = d;
        }
      }
      if (minD <= 30.0) bestPerDay[di] = minD;
    }
  }

  for (size_t di = 0; di < nDays; ++di) {
    if (bestPerDay[di] <= 30.0) {
      hits.push_back(RouteHit{static_cast<int>(di), bestPerDay[di]});
    }
  }
  std::sort(hits.begin(), hits.end(), [](const RouteHit& a, const RouteHit& b) {
    if (std::fabs(a.distPx - b.distPx) > 1e-3) return a.distPx < b.distPx;
    return a.dayIndex < b.dayIndex;
  });
  return hits;
}

int BigMap::hitPreviewRouteAt(double px, double py, double W, double H) const {
  const std::vector<RouteHit> hits = hitPreviewRoutesAt(px, py, W, H);
  return hits.empty() ? -1 : hits[0].dayIndex;
}

void BigMap::closeRoutePickPopup() {
  routePickCandidates.clear();
  if (routePickPopup) routePickPopup.hidden(true);
}

void BigMap::selectPreviewDay(int dayIndex, bool fitView) {
  closeRoutePickPopup();
  if (!previewPlan || previewPlan->days.empty()) return;
  batchLinesHidden = false;
  batchLinesAutoHiddenForSign = false;
  if (dayIndex < 0 || dayIndex >= static_cast<int>(previewPlan->days.size())) {
    previewDayIndex = -1;
    batchSoloMode = false;
    if (fitView) {
      std::vector<float> allPts;
      for (const DayPlan& dp : previewPlan->days)
        for (double v : dp.line) allPts.push_back(static_cast<float>(v));
      if (allPts.size() >= 4) showAll(allPts);
    }
  } else {
    previewDayIndex = dayIndex;
    if (fitView) {
      const std::vector<float> fpts = toFloatLine(previewPlan->days[static_cast<size_t>(dayIndex)].line);
      if (fpts.size() >= 4) showAll(fpts);
    }
  }
  if (planBox && !planBox.hidden()) {
    fillPlan();
  } else {
    openBatchRoutesBar();
  }
  redraw();
}

void BigMap::stepPreviewDay(int delta) {
  if (!previewPlan || previewPlan->days.empty()) return;
  const int n = static_cast<int>(previewPlan->days.size());
  int next = 0;
  if (previewDayIndex < 0) {
    next = (delta >= 0) ? 0 : (n - 1);
  } else {
    next = (previewDayIndex + delta + n) % n;
  }
  selectPreviewDay(next, true);
}

void BigMap::openRoutePickPopup(const std::vector<RouteHit>& hits) {
  if (!routePickPopup || !previewPlan || hits.empty()) return;
  routePickCandidates.clear();
  routePickPopup.replaceChildren();
  routePickPopup.hidden(false);
  const std::string lang = host.lang();

  El head = el("div", "bm-batch-head");
  head.append(el("b", "", t("batch.overlapTitle", {{"n", static_cast<double>(hits.size())}})));
  El xBtn = el("button", "bm-x", "✕");
  xBtn.type("button");
  xBtn.onclick([this] {
    closeRoutePickPopup();
    redraw();
  });
  head.append(xBtn);
  routePickPopup.append(head);
  makeWindowDraggable(routePickPopup, head, node, "");

  El list = el("div", "bm-route-pick-list");
  for (const RouteHit& h : hits) {
    if (h.dayIndex < 0 || static_cast<size_t>(h.dayIndex) >= previewPlan->days.size()) continue;
    routePickCandidates.push_back(h.dayIndex);
    const size_t di = static_cast<size_t>(h.dayIndex);
    const DayPlan& dp = previewPlan->days[di];
    const std::string col = routeBatchColorHex(di);
    const int dUniq = dp.metres > 1.0 ? static_cast<int>(std::clamp(std::round(100.0 * dp.fresh / dp.metres), 0.0, 100.0)) : 0;
    const int mins = std::max(1, static_cast<int>(std::lround(dp.estSeconds / 60.0)));
    const int uTurns = dp.turnaroundCount > 0 ? dp.turnaroundCount : static_cast<int>(extractRouteTurnarounds(dp.line).size());

    El item = el("button", previewDayIndex == h.dayIndex ? "bm-route-pick-item on" : "bm-route-pick-item");
    item.type("button");
    item.style("border-left-color", col);
    El mainCol = el("div", "bm-batch-list-main");
    std::string sub = fmtKm(dp.metres, lang) + " · " + std::to_string(dUniq) + "% " + t("zone.unique") + " · " +
                      std::to_string(mins) + " min";
    if (uTurns > 0) sub += " · ↶ " + std::to_string(uTurns);
    mainCol.append(el("b", "", "#" + std::to_string(h.dayIndex + 1) + " · " + dp.title), el("small", "", sub));
    El badge = el("span", "bm-batch-dot");
    badge.style("background", col);
    item.append(mainCol, badge);
    const int pickIdx = h.dayIndex;
    item.onclick([this, pickIdx] {
      selectPreviewDay(pickIdx, true);
    });
    list.append(item);
  }
  routePickPopup.append(list);

  // Quick footer action: show all routes side-by-side
  El foot = el("div", "bm-batch-acts");
  El showAllBtn = el("button", "btn ghost", t("zone.showAllDays"));
  showAllBtn.type("button");
  showAllBtn.onclick([this] { selectPreviewDay(-1, false); });
  foot.append(showAllBtn);
  routePickPopup.append(foot);
}

void BigMap::openBatchRoutesBar() {
  batchRoutesBarOpen = true;
  if (planExpanded) {
    planExpanded = false;
    if (planBox) planBox.removeClass("bm-expanded");
  }
  if (planBox) planBox.hidden(true);
  closeRoutePreview(false);
  closeTrackPreview(false);
  if (spotBar) spotBar.hidden(true);
  renderBatchRoutesBar();
  updateBatchReopenUi();
}

void BigMap::closeBatchRoutesBar(bool clearPreview) {
  batchRoutesBarOpen = false;
  batchAlreadyPulseActive = false;
  closeRoutePickPopup();
  if (batchRoutesBar) {
    batchRoutesBar.removeClass("bm-batch-already-pulse");
    batchRoutesBar.hidden(true);
  }
  if (clearPreview) {
    // 3.2.0: Hide active overlay lines on map while keeping `lastGeneratedBatch` & dead-end caches intact
    // so the user can return to the City 50 km window in 1 tap without regenerating!
    if (previewPlan && !previewPlan->days.empty() && !lastGeneratedBatch) {
      lastGeneratedBatch = *previewPlan;
    }
    previewPlan.reset();
    previewDayIndex = -1;
    batchSoloMode = false;
    batchListExpanded = false;
    lastRouteBadges.clear();
  }
  updateBatchReopenUi();
}

std::string BigMap::buildBatchBaseSignature(bool forceCity50) const {
  auto q10 = [](double v) -> long long { return static_cast<long long>(std::llround(v / 10.0)); };
  auto q15 = [](double v) -> long long { return static_cast<long long>(std::llround(v / 15.0)); };
  std::string sig;
  sig.reserve(192);
  sig += zoneSpec.kind + "|" + zoneSpec.name + "|";
  if (zoneSpec.kind == "circle") {
    sig += std::to_string(q10(zoneSpec.cx)) + "," + std::to_string(q10(zoneSpec.cz)) + "," + std::to_string(q10(zoneSpec.radiusM));
  } else {
    sig += std::to_string(q10(zoneSpec.minX)) + "," + std::to_string(q10(zoneSpec.minZ)) + "," +
           std::to_string(q10(zoneSpec.maxX)) + "," + std::to_string(q10(zoneSpec.maxZ));
    if (zoneSpec.kind == "polygon") {
      size_t vcnt = 0;
      long long h = 0;
      for (const ZonePolygon& p : zoneSpec.polygons) {
        vcnt += p.outer.size();
        for (size_t i = 0; i < p.outer.size(); i += 8) {
          h = h * 131 + q10(p.outer[i]);
        }
      }
      sig += ",P" + std::to_string(zoneSpec.polygons.size()) + ":" + std::to_string(vcnt) + ":" + std::to_string(h);
    }
  }
  double sx = 0.0, sz = 0.0;
  if (zoneStartSpot) {
    sx = zoneStartSpot->x;
    sz = zoneStartSpot->z;
  } else if (host.car) {
    const BigMapHost::Car c = host.car();
    sx = c.x;
    sz = c.z;
  }
  sig += "|S" + std::to_string(q15(sx)) + "," + std::to_string(q15(sz));
  sig += "|T" + plannerCfg.transport;
  if (forceCity50) {
    sig += "|MkmPerDay:50|RT1|EX1";
  } else {
    const std::string sm = !plannerCfg.splitMode.empty() ? plannerCfg.splitMode : (plannerCfg.splitByKm ? "kmPerDay" : "days");
    sig += "|M" + sm + ":";
    if (sm == "kmPerDay") sig += std::to_string(static_cast<int>(std::llround(plannerCfg.targetKmPerDay)));
    else if (sm == "hoursPerDay") sig += std::to_string(static_cast<int>(std::llround(plannerCfg.targetHoursPerDay * 100.0)));
    else if (sm == "totalHours") sig += std::to_string(static_cast<int>(std::llround(plannerCfg.totalTargetHours * 100.0)));
    else sig += std::to_string(plannerCfg.defaultDays);
    sig += std::string("|RT") + (plannerCfg.roundTrip ? "1" : "0");
    sig += std::string("|EX") + (plannerCfg.filters.excludeAlreadyDriven ? "1" : "0");
  }
  // Encode all road filters EXCEPT includeDeadEnds so ON and OFF share the same base signature!
  const ZoneFilters& f = plannerCfg.filters;
  const int fBits = (f.includeMotorway ? 1 : 0) | (f.includeExpress ? 2 : 0) | (f.includeMain ? 4 : 0) |
                    (f.includeResidential ? 8 : 0) | (f.includeCycleways ? 16 : 0) | (f.includeFootpaths ? 32 : 0) |
                    (f.includeService ? 64 : 0) | (f.includeTracks ? 128 : 0) | (f.includeParkingAisles ? 256 : 0) |
                    (f.strictEdgeOverlapMatch ? 512 : 0) | (f.stitchDisconnectedStubs ? 1024 : 0) |
                    (f.allowOneWayDeadEndUturn ? 2048 : 0) | (f.includeMotorRestrictedForBike ? 4096 : 0) | (f.mainViaSidewalk ? 8192 : 0) | (f.trackSurface == "avoidSoft" ? 16384 : 0) | (f.trackSurface == "pavedOnly" ? 32768 : 0);
  sig += "|KV" + std::to_string(f.knownAvoidPct);
  if (f.mixOn)
    sig += "|MX" + std::to_string(f.mixFarmPct) + ":" + std::to_string(f.mixMainPct) + ":" + std::to_string(f.mixSidePct) + f.mixFarmAt + f.mixMainAt +
           f.mixSideAt + std::to_string(f.mixRoutes);
  sig += "|TD" + std::to_string(f.trackSurface == "any" ? 0 : f.trackSurfaceDays);
  sig += "|F" + std::to_string(fBits) + ":" + std::to_string(static_cast<int>(std::llround(f.disconnectedStitchRadiusM)));
  sig += "|BS" + std::string(plannerCfg.bikeSafety.enabled ? "1" : "0") +
         ":" + std::to_string(static_cast<int>(std::llround(plannerCfg.bikeSafety.avoidMultiLaneCrossings))) +
         ":" + std::to_string(static_cast<int>(std::llround(plannerCfg.bikeSafety.preferCycleInfra)));
  sig += "|RP" + plannerCfg.rideProfile + "|HM" + plannerCfg.hillMode;
  {
    const RepeatTune rt = resolveRepeatTune(f);
    sig += "|RW" + std::to_string(static_cast<int>(std::llround(rt.weight * 100.0))) + ":" +
           std::to_string(static_cast<int>(std::llround(rt.freeShare * 100.0)));
  }
  uint64_t avHash = 1469598103934665603ULL;
  auto mixAv = [&](uint64_t v) { avHash = (avHash ^ v) * 1099511628211ULL; };
  for (const AvoidRoad& ar : plannerCfg.avoidRoads) {
    mixAv(static_cast<uint64_t>(ar.edgeId + 1000003));
    mixAv(static_cast<uint64_t>(q10(ar.x)));
    mixAv(static_cast<uint64_t>(q10(ar.z)));
    mixAv(ar.entireStreet ? 1ULL : 2ULL);
    for (unsigned char c : ar.name) mixAv(static_cast<uint64_t>(c));
  }
  for (const AvoidSpot& sp : plannerCfg.avoidAreas) {
    mixAv(static_cast<uint64_t>(q10(sp.x)));
    mixAv(static_cast<uint64_t>(q10(sp.z)));
    mixAv(static_cast<uint64_t>(q10(sp.radiusM)));
  }
  sig += "|AV" + std::to_string(plannerCfg.avoidAreas.size()) + ":" + std::to_string(plannerCfg.avoidRoads.size()) +
         ":" + std::to_string(avHash);
  return sig;
}

void BigMap::storeBatchInCache(const SavedPlan& plan, const std::string& baseSig, bool includeDeadEnds) {
  SavedPlan copy = plan;
  copy.filters.includeDeadEnds = includeDeadEnds;
  lastGeneratedBatch = copy;
  if (!baseSig.empty()) {
    if (baseSig != activeBatchBaseSig) {
      activeBatchBaseSig = baseSig;
      cachedBatchDeadOn.reset();
      cachedBatchDeadOff.reset();
    }
    if (includeDeadEnds) cachedBatchDeadOn = copy;
    else cachedBatchDeadOff = copy;
  }
  updateBatchReopenUi();
}

void BigMap::triggerBatchAlreadyAnimation(const SavedPlan& plan) {
  const std::string lang = host.lang();
  double totM = 0.0;
  for (const DayPlan& d : plan.days) totM += d.metres;
  batchAlreadyPulseActive = true;
  batchAlreadyNotice = t("batch.alreadyGenerated", {
      {"days", static_cast<double>(plan.days.size())},
      {"km", fmtKm(totM, lang)},
  });
  const int tok = ++batchPulseToken;
  const std::shared_ptr<bool> guard = alive;
  if (city50TopBtn) {
    city50TopBtn.removeClass("bm-batch-already-pulse");
    city50TopBtn.addClass("bm-batch-already-pulse");
  }
  renderBatchRoutesBar();
  showNavToast(batchAlreadyNotice, 2400.0);
  plat::setTimeout(
      [this, guard, tok]() {
        if (!*guard || tok != batchPulseToken) return;
        batchAlreadyPulseActive = false;
        if (batchRoutesBar) batchRoutesBar.removeClass("bm-batch-already-pulse");
        if (city50TopBtn) city50TopBtn.removeClass("bm-batch-already-pulse");
        if (batchRoutesBarOpen && !multiDayPlanning) renderBatchRoutesBar();
      },
      2400.0);
}

void BigMap::reopenLastBatchRoutes(bool animateAlready) {
  const std::optional<SavedPlan>* chosenPlan = nullptr;
  if (previewPlan && !previewPlan->days.empty()) {
    chosenPlan = &previewPlan;
  } else {
    const std::optional<SavedPlan>& slot = plannerCfg.filters.includeDeadEnds ? cachedBatchDeadOn : cachedBatchDeadOff;
    if (slot && !slot->days.empty()) chosenPlan = &slot;
    else if (lastGeneratedBatch && !lastGeneratedBatch->days.empty()) chosenPlan = &lastGeneratedBatch;
  }
  if (!chosenPlan || !(*chosenPlan)) return;

  previewPlan = **chosenPlan;
  lastGeneratedBatch = *previewPlan;
  previewDayIndex = -1;
  batchLinesHidden = false;
  batchLinesAutoHiddenForSign = false;
  if (signMark) dismissSignMark(true);
  std::vector<float> allPts;
  for (const DayPlan& d : previewPlan->days) {
    for (double v : d.line) allPts.push_back(static_cast<float>(v));
  }
  if (allPts.size() >= 4) showAll(allPts);
  openBatchRoutesBar();
  if (animateAlready) triggerBatchAlreadyAnimation(*previewPlan);
  redraw();
}

void BigMap::updateBatchReopenUi() {
  if (!city50TopBtn && !batchReopenPill && !batchVisPill) return;
  const bool hasActivePreview = previewPlan && !previewPlan->days.empty();
  const SavedPlan* batch = hasActivePreview
                               ? &*previewPlan
                               : ((lastGeneratedBatch && !lastGeneratedBatch->days.empty()) ? &*lastGeneratedBatch : nullptr);
  const int nDays = batch ? static_cast<int>(batch->days.size()) : 0;
  const std::string title = batch ? batch->title : "";
  const bool planVisible = planBox && !planBox.hidden();
  const bool showPill = (nDays > 0) && !batchRoutesBarOpen && !multiDayPlanning && !navMapView && !exportMode &&
                        !routePreviewOpen && !planVisible && !signMark.has_value();
  const bool showVis = hasActivePreview && !batchRoutesBarOpen && !multiDayPlanning && !navMapView && !exportMode &&
                       !planVisible && !signMark.has_value();
  const std::string key = std::to_string(nDays) + "|" + title + "|" + (showPill ? "1" : "0") + "|" +
                          (showVis ? "1" : "0") + "|" + (batchLinesHidden ? "1" : "0") + "|" + host.lang();
  if (key == lastBatchReopenUiKey) return;
  lastBatchReopenUiKey = key;

  if (city50TopBtn) {
    if (nDays > 0) {
      city50TopBtn.addClass("has-batch");
      city50TopBtn.textContent("🏙 " + t("zone.city50Btn") + " (" + std::to_string(nDays) + ")");
    } else {
      city50TopBtn.removeClass("has-batch");
      city50TopBtn.textContent("🏙 " + t("zone.city50Btn"));
    }
  }
  if (batchFloatBar) {
    batchFloatBar.hidden(!showPill && !showVis);
  }
  if (batchReopenPill) {
    if (showPill) {
      batchReopenPill.hidden(false);
      std::string shortTitle = title.empty() ? t("zone.city50Btn") : title;
      if (shortTitle.size() > 24) shortTitle = shortTitle.substr(0, 23) + "…";
      batchReopenPill.textContent("🗺 " + shortTitle + " · " + t("batch.reopenBtn", {{"n", static_cast<double>(nDays)}}) + " ↗");
    } else {
      batchReopenPill.hidden(true);
    }
  }
  if (batchVisPill) {
    if (showVis) {
      batchVisPill.hidden(false);
      batchVisPill.toggleClass("on", batchLinesHidden);
      batchVisPill.textContent(batchLinesHidden ? ("👁 " + t("batch.showLinesShort")) : ("🙈 " + t("batch.hideLinesShort")));
      batchVisPill.title(t(batchLinesHidden ? "batch.showLines" : "batch.hideLines"));
      batchVisPill.setAttribute("aria-label", t(batchLinesHidden ? "batch.showLines" : "batch.hideLines"));
    } else {
      batchVisPill.hidden(true);
    }
  }
}

std::string BigMap::formatPlanStageText(const PlanProgressInfo& info) const {
  if (info.stage == "net") return t("planStage.net");
  if (info.stage == "boundary") return t("planStage.boundary");
  if (info.stage == "osm") return t("planStage.osm");
  if (info.stage == "mopup") {
    return t("planStage.mopup", {{"cur", static_cast<double>(std::max(1, info.currentRoute))}});
  }
  if (info.stage == "deadends") {
    if (info.estimatedRoutes > 0) {
      return t("planStage.deadends", {
          {"cur", static_cast<double>(std::max(1, info.currentRoute))},
          {"est", static_cast<double>(std::max(1, info.estimatedRoutes))},
      });
    }
    return t("batch.deadEndsUpdating");
  }
  if (info.currentRoute > 0) {
    return t("planStage.routing", {
        {"cur", static_cast<double>(info.currentRoute)},
        {"est", static_cast<double>(std::max(info.currentRoute, info.estimatedRoutes))},
    });
  }
  return t("tourPlanning", {{"p", static_cast<double>(multiDayProgressPct)}});
}

std::string BigMap::formatPlanDetailText(const PlanProgressInfo& info) const {
  const std::string lang = host.lang();
  std::string out;
  if (info.totalM > 10.0) {
    const int covPct = static_cast<int>(std::clamp(std::round(100.0 * info.coveredM / info.totalM), 0.0, 100.0));
    out = fmtKm(info.coveredM, lang) + " / " + fmtKm(info.totalM, lang) + " (" + std::to_string(covPct) + "%)";
  } else if (!planStatusMsg.empty()) {
    out = planStatusMsg;
  }
  if (multiDayStartMs > 0.0) {
    const double sec = std::max(0.0, (plat::nowMs() - multiDayStartMs) * 0.001);
    if (sec >= 0.3) {
      if (!out.empty()) out += " · ";
      out += toFixed(sec, 1) + " s";
    }
  }
  return out;
}

void BigMap::updatePlanningProgress(int jobId, const PlanProgressInfo& info) {
  if (jobId != multiDayJobId || !multiDayPlanning) return;
  const int rawPct = static_cast<int>(jsRound(std::clamp(info.share, 0.0, 1.0) * 100.0));
  // Strict monotonic high-water mark so the progress bar NEVER jumps backwards!
  const int clampedPct = std::max(multiDayProgressPct, std::clamp(rawPct, 0, 100));
  multiDayProgressPct = clampedPct;
  multiDayProgressInfo = info;
  multiDayProgressInfo.share = static_cast<double>(clampedPct) * 0.01;

  const std::string pctStr = std::to_string(clampedPct) + "%";
  const std::string widthStr = std::to_string(std::clamp(clampedPct, 2, 100)) + "%";
  const std::string stageStr = formatPlanStageText(multiDayProgressInfo);
  const std::string detailStr = formatPlanDetailText(multiDayProgressInfo);
  planStatusMsg = stageStr + (detailStr.empty() ? "" : " · " + detailStr);

  if (batchProgFillEl) batchProgFillEl.style("width", widthStr);
  if (batchProgPctEl) batchProgPctEl.textContent(pctStr);
  if (batchProgStageEl) batchProgStageEl.textContent(stageStr);
  if (batchProgDetailEl) batchProgDetailEl.textContent(detailStr);

  if (zoneProgFillEl) zoneProgFillEl.style("width", widthStr);
  if (zoneProgPctEl) zoneProgPctEl.textContent(pctStr);
  if (zoneProgStageEl) zoneProgStageEl.textContent(stageStr);
  if (zoneProgDetailEl) zoneProgDetailEl.textContent(detailStr);
}

Task<void> BigMap::runFastDeadEndToggle(bool wantDeadEnds) {
  if (multiDayPlanning || !host.togglePlanDeadEnds) co_return;
  const SavedPlan* base = (previewPlan && !previewPlan->days.empty())
                              ? &*previewPlan
                              : ((lastGeneratedBatch && !lastGeneratedBatch->days.empty()) ? &*lastGeneratedBatch : nullptr);
  if (!base) co_return;
  const SavedPlan baseCopy = *base;
  const std::string baseSig = !activeBatchBaseSig.empty() ? activeBatchBaseSig : buildBatchBaseSignature(false);
  const std::shared_ptr<bool> guard = alive;

  multiDayPlanning = true;
  const int jobId = ++multiDayJobId;
  multiDayStartMs = plat::nowMs();
  multiDayProgressPct = 4;
  multiDayProgressInfo = PlanProgressInfo{};
  multiDayProgressInfo.stage = "deadends";
  multiDayProgressInfo.share = 0.04;
  multiDayProgressInfo.totalM = baseCopy.totalZoneM;
  batchRoutesBarOpen = true;
  renderBatchRoutesBar();
  redraw();

  std::optional<SavedPlan> updated;
  try {
    updated = co_await host.togglePlanDeadEnds(
        baseCopy, wantDeadEnds, plannerCfg,
        [this, guard, jobId](const PlanProgressInfo& info) {
          if (!*guard) return;
          updatePlanningProgress(jobId, info);
        });
  } catch (...) {
    updated.reset();
  }
  if (!*guard) co_return;
  multiDayPlanning = false;
  multiDayProgressPct = 100;
  if (updated && !updated->days.empty()) {
    updated->filters.includeDeadEnds = wantDeadEnds;
    previewPlan = *updated;
    previewDayIndex = -1;
    storeBatchInCache(*updated, baseSig, wantDeadEnds);
    planStatusMsg = t("zone.planReady", {{"days", static_cast<double>(updated->days.size())}});
    openBatchRoutesBar();
    redraw();
  } else if (host.planMultiDay && zoneSpec.valid()) {
    // Graceful fallback if cached graph wasn't ready yet
    co_await runZoneMultiDayPlan(dom::El{}, dom::El{}, true, false);
  } else {
    renderBatchRoutesBar();
    redraw();
  }
}

void BigMap::renderBatchRoutesBar() {
  if (!batchRoutesBar) return;
  if (!batchRoutesBarOpen || (!multiDayPlanning && (!previewPlan || previewPlan->days.empty()))) {
    batchRoutesBar.hidden(true);
    batchProgFillEl = El();
    batchProgPctEl = El();
    batchProgStageEl = El();
    batchProgDetailEl = El();
    return;
  }
  batchRoutesBar.replaceChildren();
  batchRoutesBar.hidden(false);
  if (batchListExpanded) batchRoutesBar.addClass("bm-batch-list-open");
  else batchRoutesBar.removeClass("bm-batch-list-open");
  if (batchAlreadyPulseActive && !multiDayPlanning) batchRoutesBar.addClass("bm-batch-already-pulse");
  else batchRoutesBar.removeClass("bm-batch-already-pulse");
  const std::string lang = host.lang();

  // Live informative monotonic progress mode while City 50 km or fast dead-end update is running!
  if (multiDayPlanning) {
    El head = el("div", "bm-batch-head");
    const std::string title = !zoneTitleInput.empty() ? zoneTitleInput
                              : (!zoneSpec.name.empty() ? zoneSpec.name : t("zone.city50Btn"));
    head.append(el("b", "", "🏙 " + title));
    El cancelX = el("button", "bm-x", "✕");
    cancelX.type("button");
    cancelX.onclick([this] {
      closeBatchRoutesBar(false);
      redraw();
    });
    head.append(cancelX);

    El pCard = el("div", "bm-progress-card");
    El pHead = el("div", "bm-progress-head");
    batchProgStageEl = el("span", "bm-progress-stage", formatPlanStageText(multiDayProgressInfo));
    batchProgPctEl = el("b", "bm-progress-pct", std::to_string(std::clamp(multiDayProgressPct, 0, 100)) + "%");
    pHead.append(batchProgStageEl, batchProgPctEl);
    El bar = el("div", "bm-progress");
    batchProgFillEl = el("i");
    batchProgFillEl.style("width", std::to_string(std::clamp(multiDayProgressPct, 2, 100)) + "%");
    bar.append(batchProgFillEl);
    batchProgDetailEl = el("small", "bm-progress-detail", formatPlanDetailText(multiDayProgressInfo));
    pCard.append(pHead, bar, batchProgDetailEl);
    batchRoutesBar.append(head, pCard);
    addWindowControls(batchRoutesBar, head, node, "drivesim.win.batch", t("winFold"), t("winUnfold"), t("planExpand"), t("planRestore"));
    return;
  }
  batchProgFillEl = El();
  batchProgPctEl = El();
  batchProgStageEl = El();
  batchProgDetailEl = El();

  const SavedPlan& plan = *previewPlan;
  const int nDays = static_cast<int>(plan.days.size());
  double totM = 0.0, totFresh = 0.0;
  for (const DayPlan& d : plan.days) {
    totM += d.metres;
    totFresh += d.fresh;
  }
  const int uniqPct = totM > 1.0 ? static_cast<int>(std::clamp(std::round(100.0 * totFresh / totM), 0.0, 100.0)) : 0;

  El head = el("div", "bm-batch-head");
  El titleWrap = el("div", "bm-batch-title");
  titleWrap.append(
      el("b", "", "🏙 " + plan.title + " · " + std::to_string(plan.days.size()) + " " + t("zone.daysUnit")),
      el("small", "", fmtKm(totM, lang) + " · " + std::to_string(uniqPct) + "% " + t("zone.unique")));
  head.append(titleWrap);

  El headBtns = el("div", "bm-batch-head-btns");
  // 3.1.8: Thumb-friendly ◀ #N/M ▶ stepper so mobile users can cycle overlapping tracks without fighting taps!
  if (nDays > 1) {
    El stepper = el("div", "bm-batch-stepper");
    El prevBtn = el("button", "bm-batch-step-btn bm-batch-prev-btn", "◀");
    prevBtn.type("button");
    prevBtn.onclick([this] { stepPreviewDay(-1); });
    const std::string stepTxt = previewDayIndex >= 0 ? ("#" + std::to_string(previewDayIndex + 1) + "/" + std::to_string(nDays))
                                                     : ("1-" + std::to_string(nDays));
    El lbl = el("span", "bm-batch-step-lbl", stepTxt);
    El nextBtn = el("button", "bm-batch-step-btn bm-batch-next-btn", "▶");
    nextBtn.type("button");
    nextBtn.onclick([this] { stepPreviewDay(+1); });
    stepper.append(prevBtn, lbl, nextBtn);
    headBtns.append(stepper);
  }
  // 3.3.1: 1-tap temporary Hide/Show toggle for City 50 km route polylines (keeps batch intact!)
  {
    El visBtn = el("button", batchLinesHidden ? "bm-chip on bm-batch-vis-btn" : "bm-chip bm-batch-vis-btn",
                   batchLinesHidden ? ("👁 " + t("batch.showLinesShort")) : ("🙈 " + t("batch.hideLinesShort")));
    visBtn.type("button");
    visBtn.title(t(batchLinesHidden ? "batch.showLines" : "batch.hideLines"));
    visBtn.onclick([this] { setBatchLinesHidden(!batchLinesHidden, true); });
    headBtns.append(visBtn);
  }
  // 3.1.8: 1-tap Solo isolation toggle (hide overlapping tracks completely vs dimmed background)
  if (previewDayIndex >= 0 && nDays > 1) {
    El soloBtn = el("button", batchSoloMode ? "bm-chip on bm-batch-solo-btn" : "bm-chip bm-batch-solo-btn",
                    "👁 " + t(batchSoloMode ? "batch.soloOn" : "batch.soloOff"));
    soloBtn.type("button");
    soloBtn.onclick([this] {
      batchSoloMode = !batchSoloMode;
      renderBatchRoutesBar();
      redraw();
    });
    headBtns.append(soloBtn);
  }
  // 3.1.9: Prominent 1-tap Dead-Ends (cul-de-sac + U-turn) toggle directly in the City 50 km / Batch bar!
  {
    const bool deadOn = plannerCfg.filters.includeDeadEnds;
    El deadBtn = el("button", deadOn ? "bm-deadend-pill bm-batch-deadend on" : "bm-deadend-pill bm-batch-deadend");
    deadBtn.type("button");
    deadBtn.title(t("zone.includeDeadEnds"));
    deadBtn.append(
        el("span", "bm-deadend-ico", "↶"),
        el("span", "bm-deadend-txt", t("zone.deadEndsShort")),
        el("b", "bm-deadend-state", t(deadOn ? "zone.deadEndsOn" : "zone.deadEndsOff")));
    deadBtn.onclick([this] {
      const bool wantDead = !plannerCfg.filters.includeDeadEnds;
      setIncludeDeadEnds(wantDead);
      // 3.2.0: 0 ms paired-cache hit first!
      const std::string curBase = buildBatchBaseSignature(false);
      const std::optional<SavedPlan>& slot = wantDead ? cachedBatchDeadOn : cachedBatchDeadOff;
      if (slot && !slot->days.empty() && !activeBatchBaseSig.empty() &&
          (curBase == activeBatchBaseSig || (previewPlan && previewPlan->zone.has_value()))) {
        previewPlan = *slot;
        lastGeneratedBatch = *slot;
        previewDayIndex = -1;
        renderBatchRoutesBar();
        showNavToast(t("batch.deadEndsInstant"), 1800.0);
        redraw();
        return;
      }
      // Fast incremental strip/splice directly on the active RouteGraph (avoids full regeneration!)
      if (host.togglePlanDeadEnds && previewPlan && !previewPlan->days.empty()) {
        runFastDeadEndToggle(wantDead).detach();
        return;
      }
      if (host.planMultiDay && zoneSpec.valid()) {
        runZoneMultiDayPlan(dom::El{}, dom::El{}, true, false).detach();
      } else {
        renderBatchRoutesBar();
        redraw();
      }
    });
    headBtns.append(deadBtn);
  }
  El allBtn = el("button", previewDayIndex < 0 ? "bm-chip on bm-batch-all-btn" : "bm-chip bm-batch-all-btn", t("zone.showAllDays"));
  allBtn.type("button");
  allBtn.onclick([this] { selectPreviewDay(-1, true); });
  // 3.1.8: Toggle vertical full-details list drawer for narrow portrait smartphone screens
  if (nDays > 1) {
    El listBtn = el("button", batchListExpanded ? "bm-chip on bm-batch-list-btn" : "bm-chip bm-batch-list-btn",
                    batchListExpanded ? "▾" : "☰");
    listBtn.type("button");
    listBtn.title(t("batch.listToggle"));
    listBtn.onclick([this] {
      batchListExpanded = !batchListExpanded;
      renderBatchRoutesBar();
    });
    headBtns.append(listBtn);
  }
  El editBtn = el("button", "bm-x bm-batch-edit-btn", "⚙");
  editBtn.type("button");
  editBtn.title(t("planTitle"));
  editBtn.onclick([this] {
    closeBatchRoutesBar(false);
    planTab = "zone";
    if (planBox) {
      planBox.hidden(false);
      applyPlanViewPrefs();
    }
    fillPlan();
    redraw();
  });
  El closeBtn = el("button", "bm-x bm-batch-close-btn", "✕");
  closeBtn.type("button");
  closeBtn.title(t("realityClose"));
  closeBtn.onclick([this] {
    closeBatchRoutesBar(true);
    redraw();
  });
  headBtns.append(allBtn, editBtn, closeBtn);
  head.append(headBtns);
  batchRoutesBar.append(head);
  addWindowControls(batchRoutesBar, head, node, "drivesim.win.batch", t("winFold"), t("winUnfold"), t("planExpand"), t("planRestore"));

  if (batchAlreadyPulseActive && !batchAlreadyNotice.empty()) {
    batchRoutesBar.append(el("div", "bm-batch-already-banner", "✓ " + batchAlreadyNotice));
  }

  // Selected route crisp summary strip when one route is focused
  if (previewDayIndex >= 0 && previewDayIndex < nDays) {
    const size_t si = static_cast<size_t>(previewDayIndex);
    const DayPlan& sd = plan.days[si];
    const std::string col = routeBatchColorHex(si);
    const int dUniq = sd.metres > 1.0 ? static_cast<int>(std::clamp(std::round(100.0 * sd.fresh / sd.metres), 0.0, 100.0)) : 0;
    const int mins = std::max(1, static_cast<int>(std::lround(sd.estSeconds / 60.0)));
    const int uTurns = sd.turnaroundCount > 0 ? sd.turnaroundCount : static_cast<int>(extractRouteTurnarounds(sd.line).size());
    El card = el("div", "bm-batch-sel-card");
    card.style("border-left-color", col);
    std::string summary = "#" + std::to_string(previewDayIndex + 1) + " · " + fmtKm(sd.metres, lang) + " (" +
                          fmtKm(sd.fresh, lang) + " · " + std::to_string(dUniq) + "%) · " + std::to_string(mins) + " min";
    if (sd.climbM > 5.0) summary += " · ↗ " + std::to_string(static_cast<int>(std::lround(sd.climbM))) + " m";
    if (uTurns > 0) summary += " · ↶ " + std::to_string(uTurns);
    card.append(el("b", "", summary));
    batchRoutesBar.append(card);
  }

  if (batchListExpanded) {
    // Vertical smartphone-friendly list of every route with large touch targets
    El list = el("div", "bm-batch-list");
    for (size_t i = 0; i < plan.days.size(); ++i) {
      const DayPlan& d = plan.days[i];
      const int idx = static_cast<int>(i);
      const bool active = (previewDayIndex == idx);
      const std::string col = routeBatchColorHex(i);
      const int dUniq = d.metres > 1.0 ? static_cast<int>(std::clamp(std::round(100.0 * d.fresh / d.metres), 0.0, 100.0)) : 0;
      const int mins = std::max(1, static_cast<int>(std::lround(d.estSeconds / 60.0)));
      const int uTurns = d.turnaroundCount > 0 ? d.turnaroundCount : static_cast<int>(extractRouteTurnarounds(d.line).size());
      El row = el("button", active ? "bm-batch-list-row on" : "bm-batch-list-row");
      row.type("button");
      row.style("border-left-color", col);
      El m = el("div", "bm-batch-list-main");
      std::string sub = fmtKm(d.metres, lang) + " · " + std::to_string(dUniq) + "% " + t("zone.unique") + " · " + std::to_string(mins) + " min";
      if (d.climbM > 5.0) sub += " · ↗ " + std::to_string(static_cast<int>(std::lround(d.climbM))) + " m";
      if (uTurns > 0) sub += " · ↶ " + std::to_string(uTurns);
      m.append(el("b", "", "#" + std::to_string(i + 1) + " · " + d.title), el("small", "", sub));
      El dot = el("i", "bm-batch-dot");
      dot.style("background", col);
      row.append(m, dot);
      row.onclick([this, idx] {
        selectPreviewDay(previewDayIndex == idx ? -1 : idx, true);
      });
      list.append(row);
    }
    batchRoutesBar.append(list);
  } else {
    // Horizontal scrollable strip of vivid uniquely colored route pills matching every polyline on the map!
    El pills = el("div", "bm-batch-pills");
    for (size_t i = 0; i < plan.days.size(); ++i) {
      const DayPlan& d = plan.days[i];
      const int idx = static_cast<int>(i);
      const bool active = (previewDayIndex == idx);
      const std::string col = routeBatchColorHex(i);
      const int dUniq = d.metres > 1.0 ? static_cast<int>(std::clamp(std::round(100.0 * d.fresh / d.metres), 0.0, 100.0)) : 0;
      El pill = el("button", active ? "bm-batch-pill on" : "bm-batch-pill");
      pill.type("button");
      pill.style("border-color", col);
      if (active) pill.style("box-shadow", "0 0 0 2px " + col);
      El dot = el("i", "bm-batch-dot");
      dot.style("background", col);
      pill.append(dot, el("span", "", "#" + std::to_string(i + 1) + " · " + fmtKm(d.metres, lang) + " · " + std::to_string(dUniq) + "%"));
      pill.onclick([this, idx] {
        selectPreviewDay(previewDayIndex == idx ? -1 : idx, true);
      });
      pills.append(pill);
    }
    batchRoutesBar.append(pills);
  }

  // Quick 1-tap action bar for the selected route (or Route #1 when showing all)
  const int actIdx = std::clamp(previewDayIndex >= 0 ? previewDayIndex : 0, 0, static_cast<int>(plan.days.size()) - 1);
  const std::string tag = " #" + std::to_string(actIdx + 1);
  El acts = el("div", "bm-batch-acts");
  if (host.startGpsNav) {
    El navBtn = el("button", "btn bm-batch-nav-btn", "🧭 " + t("gpsNav.startShort") + tag);
    navBtn.type("button");
    navBtn.onclick([this, actIdx] {
      if (!previewPlan || actIdx >= static_cast<int>(previewPlan->days.size())) return;
      saveSavedPlan(*previewPlan);
      const DayPlan& dp = previewPlan->days[static_cast<size_t>(actIdx)];
      closeBatchRoutesBar(false);
      startGpsForLine(dp.line, previewPlan->transport, previewPlan->title + " - #" + std::to_string(actIdx + 1), previewPlan->id, actIdx, dp.estSeconds);
    });
    acts.append(navBtn);
  }
  if (host.startSavedDay) {
    El simBtn = el("button", "btn ghost bm-batch-drive-btn", "▶ " + t("saved.startSim") + tag);
    simBtn.type("button");
    simBtn.onclick([this, actIdx] {
      if (previewPlan && host.startSavedDay) host.startSavedDay(*previewPlan, actIdx, true);
    });
    acts.append(simBtn);
  }
  if (host.planOverlapStats) {
    El statsBtn = el("button", batchStatsOpen ? "btn bm-batch-stats-btn on" : "btn ghost bm-batch-stats-btn", "📊 " + t("stats.title"));
    statsBtn.type("button");
    statsBtn.onclick([this] {
      batchStatsOpen = !batchStatsOpen;
      renderBatchRoutesBar();
    });
    acts.append(statsBtn);
  }
  El saveBtn = el("button", "btn ghost bm-batch-save-btn", "💾 " + t("saved.saveCampaign"));
  saveBtn.type("button");
  saveBtn.onclick([this] {
    if (!previewPlan) return;
    saveSavedPlan(*previewPlan);
    showNavToast(t("saved.savedOk", {{"name", previewPlan->title}}));
  });
  acts.append(saveBtn);
  if (batchStatsOpen && host.planOverlapStats) batchRoutesBar.append(buildOverlapStatsCard(plan));
  batchRoutesBar.append(acts);
}

/** 3.3.4: Overlap statistics card: km driven once / twice / ..., repeat share and the busiest places (tap to zoom there). */
dom::El BigMap::buildOverlapStatsCard(const SavedPlan& plan) {
  El card = el("div", "bm-batch-stats");
  const std::string lang = host.lang();
  double sumM = 0.0;
  size_t sumWays = 0;
  for (const DayPlan& d : plan.days) {
    sumM += d.metres;
    sumWays += d.ways.size();
  }
  const std::string key = plan.id + "|" + std::to_string(plan.days.size()) + "|" + std::to_string(sumWays) + "|" +
                          std::to_string(static_cast<long long>(std::llround(sumM)));
  if (!overlapStatsCache || overlapStatsKey != key) {
    overlapStatsCache = host.planOverlapStats(plan);
    overlapStatsKey = key;
  }
  if (!overlapStatsCache || overlapStatsCache->totalM < 1.0) {
    card.append(el("small", "", t("stats.none")));
    return card;
  }
  const PlanOverlapStats& st = *overlapStatsCache;
  card.append(el("b", "bm-stats-sum",
                 t("stats.summary", {{"total", fmtKm(st.totalM, lang)}, {"unique", fmtKm(st.uniqueM, lang)},
                                     {"repeat", fmtKm(st.repeatM, lang)}, {"share", toFixed(st.repeatShare * 100.0, 0)}})));
  double maxBucket = 1.0;
  for (double m : st.metresByPasses) maxBucket = std::max(maxBucket, m);
  const size_t nb = st.metresByPasses.size();
  for (size_t i = 0; i < nb; ++i) {
    const double m = st.metresByPasses[i];
    if (m < 1.0) continue;
    const std::string label = (i + 1 < nb) ? t("stats.passes", {{"n", std::to_string(i + 1)}})
                                           : t("stats.passesMore", {{"n", std::to_string(i + 1)}});
    El bar = el("i", "bm-stats-bar");
    bar.style("width", toFixed(std::max(2.0, 100.0 * m / maxBucket), 0) + "%");
    El track = el("span", "bm-stats-track");
    track.append(bar);
    El row = el("div", "bm-stats-row");
    row.append(el("span", "bm-stats-lbl", label), track, el("span", "bm-stats-val", fmtKm(m, lang)));
    card.append(row);
  }
  if (!st.hotspots.empty()) {
    card.append(el("small", "bm-stats-head", t("stats.hotspots")));
    for (const OverlapHotspot& h : st.hotspots) {
      std::string text = "🔥 " + (h.street.empty() ? t("stats.place") : h.street) + " · " + t("stats.hotRoutes", {{"n", std::to_string(h.routes)}});
      std::string ids;
      int shown = 0;
      for (int ri : h.routeIdx) {
        if (shown++ >= 8) {
          ids += " …";
          break;
        }
        ids += (ids.empty() ? "#" : " #") + std::to_string(ri + 1);
      }
      El btn = el("button", "bm-stats-hot");
      btn.type("button");
      btn.append(el("b", "", text), el("small", "", ids));
      const double hx = h.x, hz = h.z;
      btn.onclick([this, hx, hz] {
        const float x = static_cast<float>(hx), z = static_cast<float>(hz);
        showAll({x - 140.0f, z - 140.0f, x + 140.0f, z + 140.0f});
        redraw();
      });
      card.append(btn);
    }
  }
  return card;
}

void BigMap::openCity50kmPlanner() {
  runCity50kmAutoPlan().detach();
}

Task<void> BigMap::runCity50kmAutoPlan() {
  ensureZoneInit();
  setNavMapView(false);
  closeRoutePreview(false);
  closeTrackPreview(false);
  if (signMark) dismissSignMark(true);
  batchLinesHidden = false;
  batchLinesAutoHiddenForSign = false;
  if (exportMode) setExportMode(false);
  if (transit) transit->showLines(false);
  // 3.1.6: Keep the map completely unobstructed! Collapse/hide planBox and show our compact floating batch bar.
  planTab = "zone";
  if (planExpanded) {
    planExpanded = false;
    if (planBox) planBox.removeClass("bm-expanded");
  }
  if (planBox) planBox.hidden(true);
  if (multiDayPlanning) {
    openBatchRoutesBar();
    redraw();
    co_return;
  }

  const std::shared_ptr<bool> guard = alive;

  // Configure 50 km unique round-trip loops all departing from & returning to the same start point
  // while respecting the user's `excludeAlreadyDriven` filter preference (default ON).
  plannerCfg.splitMode = "kmPerDay";
  plannerCfg.splitByKm = true;
  plannerCfg.targetKmPerDay = 50.0;
  plannerCfg.roundTrip = true;
  savePlannerSettings(plannerCfg);

  if (!zoneStartSpot) {
    if (plannerCfg.home.hasHome) {
      zoneStartSpot = plannerCfg.home.spot;
    } else if (host.gpsNavState && host.gpsNavState().active && host.gpsNavState().hasFix) {
      const LiveNavState gs = host.gpsNavState();
      SpawnJson sp;
      sp.x = gs.x;
      sp.z = gs.z;
      sp.kind = "street";
      sp.name = t("myLocation");
      zoneStartSpot = sp;
    } else {
      const BigMapHost::Car c = host.car();
      SpawnJson sp;
      sp.x = c.x;
      sp.z = c.z;
      sp.yaw = c.yaw;
      sp.kind = "street";
      zoneStartSpot = sp;
    }
  }

  const double refX = zoneStartSpot ? zoneStartSpot->x : cx;
  const double refZ = zoneStartSpot ? zoneStartSpot->z : cz;
  const bool reuseCity =
      zoneSpec.kind == "polygon" && zoneSpec.valid() && !zoneSpec.name.empty() && zoneContains(zoneSpec, refX, refZ);

  // 3.2.0: Idempotency check BEFORE regenerating! If the exact same City 50 km batch is already generated/cached,
  // immediately reveal the floating batch window + play the "already generated" pulse animation instead of replanning!
  auto tryReuseExistingCity50 = [&]() -> int {
    // Returns: 0 = no cache match, 1 = exact hit restored, 2 = opposite dead-end slot hit (use fast toggle!)
    if (!zoneSpec.valid()) return 0;
    const std::string candBase = buildBatchBaseSignature(true);
    if (candBase.empty() || candBase != activeBatchBaseSig) return 0;
    const std::optional<SavedPlan>& slot = plannerCfg.filters.includeDeadEnds ? cachedBatchDeadOn : cachedBatchDeadOff;
    if (slot && !slot->days.empty()) {
      multiDayPlanning = false;
      previewPlan = *slot;
      lastGeneratedBatch = *slot;
      reopenLastBatchRoutes(/*animateAlready=*/true);
      return 1;
    }
    const std::optional<SavedPlan>& oppSlot = plannerCfg.filters.includeDeadEnds ? cachedBatchDeadOff : cachedBatchDeadOn;
    if (host.togglePlanDeadEnds && oppSlot && !oppSlot->days.empty()) {
      multiDayPlanning = false;
      previewPlan = *oppSlot;
      lastGeneratedBatch = *oppSlot;
      return 2;
    }
    return 0;
  };
  {
    const int hit = tryReuseExistingCity50();
    if (hit == 1) co_return;
    if (hit == 2) {
      co_await runFastDeadEndToggle(plannerCfg.filters.includeDeadEnds);
      co_return;
    }
  }

  std::string cityName = zoneSpec.name;
  std::optional<PlaceJson> bestPlace;
  if (!reuseCity) {
    int bestRank = -1;
    double bestDist = 1e30;
    if (host.world) {
      for (const PlaceJson& p : host.world->json.places) {
        if (p.name.empty()) continue;
        const int rk = MapOverview::placeRank(p.kind);
        const double d = std::hypot(p.x - refX, p.z - refZ);
        if (rk > bestRank || (rk == bestRank && d < bestDist)) {
          bestRank = rk;
          bestDist = d;
          bestPlace = p;
        }
      }
    }
    cityName = bestPlace ? bestPlace->name
                         : (host.world && !host.world->json.meta.name.empty() ? host.world->json.meta.name : std::string("Baunatal"));
    zoneSpec.kind = "polygon";
    zoneSpec.boundarySource.clear();
    citySearchInput = cityName;
  }

  zoneTitleInput = cityName + " (50 km)";
  planStatusMsg = t("zone.city50Ready", {{"city", cityName}});

  // Start ONE unified monotonic planning job spanning boundary resolution + routing (zero resets!)
  multiDayPlanning = true;
  const int jobId = ++multiDayJobId;
  multiDayStartMs = plat::nowMs();
  multiDayProgressPct = reuseCity ? 4 : 2;
  multiDayProgressInfo = PlanProgressInfo{};
  multiDayProgressInfo.stage = reuseCity ? "routing" : "boundary";
  multiDayProgressInfo.share = static_cast<double>(multiDayProgressPct) * 0.01;
  batchRoutesBarOpen = true;
  renderBatchRoutesBar();
  redraw();

  if (!reuseCity) {
    co_await fetchCityBoundary(cityName, bestPlace);
    if (!*guard) co_return;
    PlanProgressInfo bDone;
    bDone.stage = "boundary";
    bDone.share = 0.08;
    updatePlanningProgress(jobId, bDone);
  }

  // Guard against distant homonym polygons from online lookup or empty polygons outside the loaded road network:
  // if the resolved zone has no eligible roads in the map (or sits far away from the departure point without containing it),
  // fall back to the local offline boundary / city box so City 50 km always plans from home!
  if (zoneSpec.valid()) {
    const double zDist = std::hypot(zoneSpec.cx - refX, zoneSpec.cz - refZ);
    const bool farMismatch = (!zoneContains(zoneSpec, refX, refZ) && zDist > 30000.0);
    bool emptyRoads = false;
    if (!farMismatch && host.analyzeZone) {
      const ZoneRoadStats st = host.analyzeZone(zoneSpec, plannerCfg.filters, plannerCfg.transport);
      if (st.totalM < 100.0) emptyRoads = true;
    }
    if (farMismatch || emptyRoads) {
      zoneSpec = PlanZone{};
      if (bestPlace && host.world) {
        PlanZone off = buildOfflineCityBoundary(*bestPlace, host.world->json.places);
        if (off.valid()) {
          bool offOk = true;
          if (host.analyzeZone) {
            offOk = host.analyzeZone(off, plannerCfg.filters, plannerCfg.transport).totalM >= 100.0;
          }
          if (offOk) {
            zoneSpec = std::move(off);
            zoneInit = true;
          }
        }
      }
    }
  }

  if (!zoneSpec.valid()) {
    // Offline fallback when neither online admin boundary lookup nor local settlement metadata returned a valid polygon:
    // keep a 9 km city box around the departure point (and include nearby loaded world bounds on small test maps).
    double minX = refX - 4500.0, maxX = refX + 4500.0, minZ = refZ - 4500.0, maxZ = refZ + 4500.0;
    if (host.world && !host.world->json.nodes.empty()) {
      double wMinX = 1e30, wMaxX = -1e30, wMinZ = 1e30, wMaxZ = -1e30;
      for (const NodeJson& n : host.world->json.nodes) {
        wMinX = std::min(wMinX, n.x);
        wMaxX = std::max(wMaxX, n.x);
        wMinZ = std::min(wMinZ, n.z);
        wMaxZ = std::max(wMaxZ, n.z);
      }
      if (refX >= wMinX - 1000.0 && refX <= wMaxX + 1000.0 && refZ >= wMinZ - 1000.0 && refZ <= wMaxZ + 1000.0) {
        minX = std::min(minX, wMinX - 40.0);
        maxX = std::max(maxX, wMaxX + 40.0);
        minZ = std::min(minZ, wMinZ - 40.0);
        maxZ = std::max(maxZ, wMaxZ + 40.0);
      }
    }
    zoneSpec = PlanZone{};
    zoneSpec.kind = "box";
    zoneSpec.name = cityName;
    zoneSpec.minX = minX;
    zoneSpec.maxX = maxX;
    zoneSpec.minZ = minZ;
    zoneSpec.maxZ = maxZ;
    zoneSpec.cx = 0.5 * (minX + maxX);
    zoneSpec.cz = 0.5 * (minZ + maxZ);
    zoneInit = true;
  }

  if (zoneSpec.valid()) {
    // Re-check idempotency after boundary resolution in case the resolved city polygon matches the cached batch!
    const int hitAfter = tryReuseExistingCity50();
    if (hitAfter == 1) co_return;
    if (hitAfter == 2) {
      co_await runFastDeadEndToggle(plannerCfg.filters.includeDeadEnds);
      co_return;
    }
    fitZoneOnMap();
    if (!zoneSpec.name.empty()) cityName = zoneSpec.name;
    // Immediately split the whole city into ~50 km unique round-trip loops and display ALL colorful routes on the live map!
    if (host.planMultiDay) {
      zoneTitleInput = cityName + " (50 km)";
      co_await runZoneMultiDayPlan(dom::El{}, dom::El{}, /*openMapBatchBar=*/true, /*continuingJob=*/true);
      if (!*guard) co_return;
    } else {
      multiDayPlanning = false;
      planStatusMsg = t("zone.city50Ready", {{"city", cityName}});
      renderBatchRoutesBar();
      redraw();
    }
  } else {
    multiDayPlanning = false;
    closeBatchRoutesBar(false);
    redraw();
  }
}

bool BigMap::hasActiveOrPlannedRoute() const {
  if (host.gpsNavState && host.gpsNavState().active) return true;
  if (tour && tour->line.size() >= 4) return true;
  if (previewPlan && !previewPlan->days.empty()) return true;
  if (!stops.empty()) return true;
  return false;
}

std::string BigMap::transportLabel(const std::string& mode) const {
  for (const auto& [mId, mKey] : TRANSPORTS) {
    if (mode == mId) return t(mKey);
  }
  return mode.empty() ? t("planTransport.car") : mode;
}

void BigMap::onTransportSelected(const std::string& nextMode) {
  const LiveNavState st = host.gpsNavState ? host.gpsNavState() : LiveNavState{};
  const std::string prevActive = (st.active && !st.transport.empty()) ? st.transport : plannerCfg.transport;
  const std::string prevCfg = plannerCfg.transport;

  plannerCfg.transport = nextMode;
  plannerCfg.filters = defaultFiltersForTransport(nextMode);
  savePlannerSettings(plannerCfg);
  invalidateZoneStatsCache();
  syncGpsHomeAndBudget();

  const bool hasRoute = hasActiveOrPlannedRoute();
  const bool changedFromActive = (nextMode != prevActive) || (nextMode != prevCfg);
  if (hasRoute && changedFromActive) {
    if (plannerCfg.autoRecalcOnTransportChange) {
      transportPromptOpen = false;
      transportPromptFrom.clear();
      transportPromptTo.clear();
      applyTransportChangeAndRecalc(nextMode).detach();
      return;
    }
    transportPromptOpen = true;
    transportPromptFrom = prevActive;
    transportPromptTo = nextMode;
  } else {
    transportPromptOpen = false;
    transportPromptFrom.clear();
    transportPromptTo.clear();
  }

  if (navMapView) renderNavMapOverlay();
  if (routePreviewOpen) renderRoutePreviewSheet();
  if (planBox && !planBox.hidden()) fillPlan();
  redraw();
}

dom::El BigMap::buildTransportPromptBanner() {
  El box = el("div", "bm-transport-prompt");
  box.setAttribute("role", "alert");
  const std::string fromLbl = transportLabel(transportPromptFrom);
  const std::string toLbl = transportLabel(transportPromptTo);
  box.append(el("span", "bm-transport-prompt-msg",
                "🚲 " + t("navView.transportPrompt", {{"from", fromLbl}, {"to", toLbl}})));
  El acts = el("div", "bm-row");
  El recalcBtn = el("button", "btn bm-transport-recalc-btn",
                    paceAdjusting ? t("gpsNav.pace.adjusting")
                                  : ("🔄 " + t("navView.transportRecalcBtn", {{"mode", toLbl}})));
  recalcBtn.type("button");
  recalcBtn.disabled(paceAdjusting);
  const std::string targetMode = transportPromptTo;
  recalcBtn.onclick([this, targetMode] { applyTransportChangeAndRecalc(targetMode).detach(); });

  El keepBtn = el("button", "btn ghost bm-transport-keep-btn", t("navView.transportKeepBtn"));
  keepBtn.type("button");
  keepBtn.onclick([this, toLbl] {
    transportPromptOpen = false;
    transportPromptFrom.clear();
    transportPromptTo.clear();
    planStatusMsg = t("navView.transportKept", {{"mode", toLbl}});
    if (navMapView) {
      showNavToast(planStatusMsg, 2800.0);
      renderNavMapOverlay();
    }
    if (routePreviewOpen) renderRoutePreviewSheet();
    if (planBox && !planBox.hidden()) fillPlan();
    redraw();
  });
  acts.append(recalcBtn, keepBtn);
  box.append(acts);
  return box;
}

Task<void> BigMap::applyTransportChangeAndRecalc(std::string nextMode) {
  transportPromptOpen = false;
  transportPromptFrom.clear();
  transportPromptTo.clear();
  plannerCfg.transport = nextMode;
  plannerCfg.filters = defaultFiltersForTransport(nextMode);
  savePlannerSettings(plannerCfg);
  invalidateZoneStatsCache();
  syncGpsHomeAndBudget();

  const double cruise = effectiveSpeedKmh(nextMode, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh);
  if (host.setGpsTransport) host.setGpsTransport(nextMode, cruise);
  if (previewPlan) previewPlan->transport = nextMode;

  if (host.adaptRouteForPace) {
    co_await runLiveReplan(true, true);
    co_return;
  }

  planStatusMsg = t("navView.transportSwitchedOnly", {{"mode", transportLabel(nextMode)}});
  if (navMapView) {
    showNavToast(planStatusMsg, 3200.0);
    renderNavMapOverlay();
  }
  if (routePreviewOpen) renderRoutePreviewSheet();
  if (planBox && !planBox.hidden()) fillPlan();
  redraw();
}

Task<void> BigMap::runLiveReplan(bool honorHillMode, bool announce) {
  if (paceAdjusting || !host.adaptRouteForPace) co_return;
  const LiveNavState st = host.gpsNavState ? host.gpsNavState() : LiveNavState{};

  SpawnJson fromSpot;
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

  std::optional<SavedPlan> activePlan = previewPlan;
  int dayIdx = (st.dayIndex >= 0) ? st.dayIndex : std::max(0, previewDayIndex);
  if (!activePlan && !st.planId.empty()) {
    for (const SavedPlan& sp : loadSavedPlans()) {
      if (sp.id == st.planId) {
        activePlan = sp;
        break;
      }
    }
  }
  SpawnJson goalSpot;
  if (activePlan && !activePlan->days.empty()) {
    const int ci = std::clamp(dayIdx, 0, static_cast<int>(activePlan->days.size()) - 1);
    if (activePlan->roundTrip && !activePlan->start.kind.empty()) {
      goalSpot = activePlan->start;
    } else if (activePlan->days[static_cast<size_t>(ci)].line.size() >= 2) {
      const auto& dl = activePlan->days[static_cast<size_t>(ci)].line;
      goalSpot.x = dl[dl.size() - 2];
      goalSpot.z = dl.back();
      goalSpot.kind = "street";
    }
  } else if (tour && !tour->end.kind.empty()) {
    goalSpot = tour->end;
  } else if (!stops.empty()) {
    goalSpot = stops.back();
  } else if (st.active && host.gpsActiveRouteLine) {
    const auto activeLine = host.gpsActiveRouteLine();
    if (activeLine.size() >= 4) {
      goalSpot.x = activeLine[activeLine.size() - 2];
      goalSpot.z = activeLine.back();
      goalSpot.kind = "street";
    }
  }
  if (goalSpot.kind.empty() && plannerCfg.home.hasHome) {
    goalSpot = plannerCfg.home.spot;
  } else if (goalSpot.kind.empty() && zoneStartSpot) {
    goalSpot = *zoneStartSpot;
  } else if (goalSpot.kind.empty()) {
    goalSpot = fromSpot;  // Round trip from current position
  }

  const std::shared_ptr<bool> guard = alive;
  paceAdjusting = true;
  transportPromptOpen = false;
  const std::string targetTransport = plannerCfg.transport.empty() ? std::string("car") : plannerCfg.transport;
  const bool transportChanged = st.active && !st.transport.empty() && st.transport != targetTransport;
  planStatusMsg = t("gpsNav.pace.adjusting");
  if (navMapView) renderNavMapOverlay();
  else if (routePreviewOpen) renderRoutePreviewSheet();
  else fillPlan();

  PaceAdjustRequest req;
  req.from = fromSpot;
  req.goal = goalSpot;
  // 3.1.2: Always honor the user's currently chosen plannerCfg.transport (including mid-trip Car -> Bicycle switches!)
  req.transport = targetTransport;
  req.filters = plannerCfg.filters;
  req.bikeSafety = plannerCfg.bikeSafety;
  req.ebikeSpeedKmh = plannerCfg.ebikeSpeedKmh;
  req.customSpeedKmh = plannerCfg.customSpeedKmh;
  req.rideProfile = plannerCfg.rideProfile;
  req.hillMode = plannerCfg.hillMode;
  req.honorHillMode = honorHillMode;
  req.ebikeBatteryWh = plannerCfg.ebikeBatteryWh;
  req.avoidAreas = plannerCfg.avoidAreas;
  req.avoidRoads = plannerCfg.avoidRoads;
  const double targetCruiseKmh = effectiveSpeedKmh(req.transport, req.ebikeSpeedKmh, req.customSpeedKmh);
  req.pace = (st.active && !transportChanged)
                 ? st.paceProfile
                 : RiderPaceProfile::makeDefault(req.transport, targetCruiseKmh);
  req.currentRemainingEtaSec = st.active ? st.etaSec : (tour ? tour->plan.estSeconds : 3600.0);
  double remBudget = 3600.0;
  if (st.active && st.paceTargetSec > 60.0) {
    remBudget = std::max(180.0, st.paceTargetSec - st.elapsedSec);
  } else if (plannerCfg.tripTimeBudgetHours > 0.05) {
    remBudget = std::max(180.0, plannerCfg.tripTimeBudgetHours * 3600.0 - (st.active ? st.elapsedSec : 0.0));
  } else if (tour && tour->plan.estSeconds > 60.0) {
    remBudget = tour->plan.estSeconds;
  } else if (plannerCfg.tourByDuration) {
    remBudget = plannerCfg.tourHours * 3600.0;
  } else {
    remBudget = (tourKm * 1000.0) / std::max(1.0, targetCruiseKmh / 3.6);
  }
  req.remainingBudgetSec = remBudget;
  if (host.gpsCountedLine) req.actualTrackLine = host.gpsCountedLine();
  else if (host.gpsRecordedLine) req.actualTrackLine = host.gpsRecordedLine();
  if (activePlan) {
    req.activePlan = *activePlan;
    req.activePlan->transport = req.transport;
    req.activeDayIndex = dayIdx;
    req.zone = activePlan->zone;
  } else if (zoneInit && zoneSpec.valid()) {
    req.zone = zoneSpec;
  }

  std::optional<PaceAdjustResult> res;
  try {
    res = co_await host.adaptRouteForPace(std::move(req));
  } catch (...) {
    res.reset();
  }
  if (!*guard) co_return;
  paceAdjusting = false;

  if (!res || res->route.line.size() < 4) {
    planStatusMsg = t("tourNone");
    if (navMapView) {
      showNavToast(planStatusMsg, 3000.0);
      renderNavMapOverlay();
    } else if (routePreviewOpen) {
      renderRoutePreviewSheet();
    } else {
      fillPlan();
    }
    co_return;
  }

  std::string pid = st.planId;
  int dIdx = dayIdx;
  if (res->updatedPlan) {
    res->updatedPlan->transport = targetTransport;
    saveSavedPlan(*res->updatedPlan);
    previewPlan = *res->updatedPlan;
    previewDayIndex = std::clamp(dayIdx, 0, static_cast<int>(res->updatedPlan->days.size()) - 1);
    pid = res->updatedPlan->id;
  } else if (tour && !st.active) {
    tour->plan.ways = res->route.ways;
    tour->plan.metres = res->route.metres;
    tour->plan.fresh = res->route.fresh;
    tour->plan.again = res->route.again;
    tour->plan.uniqueStreets = res->route.uniqueStreets;
    tour->plan.uniqueShare = res->route.metres > 1.0 ? (res->route.fresh / res->route.metres) : 1.0;
    tour->plan.estSeconds = res->predictedSec;
    tour->line = toFloatLine(res->route.line);
  } else {
    SavedPlan ap;
    ap.id = makeLocalPlanId();
    ap.title = t("gpsNav.pace.adaptedTitle");
    ap.createdIso = nowIsoStr();
    ap.scheduledDate = todayYmd();
    ap.transport = targetTransport;
    ap.kind = "tour";
    ap.start = fromSpot;
    ap.roundTrip = false;
    ap.filters = plannerCfg.filters;
    ap.bikeSafety = plannerCfg.bikeSafety;
    ap.days.push_back(res->route);
    ap.totalZoneM = res->route.metres;
    ap.coveredZoneM = res->route.fresh;
    previewPlan = ap;
    previewDayIndex = 0;
    pid = ap.id;
    dIdx = 0;
  }

  const std::string lang = host.lang();
  planStatusMsg = t("navView.transportRecalcDone", {
      {"mode", transportLabel(targetTransport)},
      {"dist", fmtKm(res->route.metres, lang)},
      {"time", fmtDuration(res->predictedSec)},
  });

  if (host.gpsNavState && host.gpsNavState().active) {
    if (host.setGpsTransport) host.setGpsTransport(targetTransport, targetCruiseKmh);
    if (host.updateGpsNavRoute) {
      host.updateGpsNavRoute(res->route.line, pid, dIdx);
      if (announce && host.notePaceAdjusted) host.notePaceAdjusted(res->savedSec);
    }
  }
  if (!navMapView) showAll(toFloatLine(res->route.line));
  if (navMapView) {
    navReplanDrawerOpen = false;
    showNavToast(planStatusMsg, 3600.0);
    renderNavMapOverlay();
  } else if (routePreviewOpen) {
    renderRoutePreviewSheet();
  } else {
    fillPlan();
  }
  redraw();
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
  if (batchRoutesBarOpen) renderBatchRoutesBar();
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
    int dayIndex,
    double plannedDurationSec) {
  if (!host.startGpsNav) return;
  host.startGpsNav(line, transport, title, planId, dayIndex);
  if (plannedDurationSec > 60.0 && host.setGpsPlannedDuration) {
    host.setGpsPlannedDuration(plannedDurationSec);
  }
  planTab = "gps";
  if (line.size() >= 4) showAll(toFloatLine(line));
  // 3.0.6: Automatically switch into live full-screen map Navigator view so user immediately sees where to go!
  setNavMapView(true);
}

// -----------------------------------------------------------------------------
// Tab 2: Zone Analysis & Multi-Day Unique-Street Campaign Planner
// -----------------------------------------------------------------------------

void BigMap::fillPlanZone(const dom::El& body, const dom::El& go) {
  ensureZoneInit();
  const std::string lang = host.lang();

  // Transport selector row
  if (transportPromptOpen) body.append(buildTransportPromptBanner());
  El secTrans = el("div", "bm-sec");
  secTrans.append(el("b", "", t("planTransport.title")));
  El tRow = el("div", "bm-tour-presets");
  for (const auto& [mode, key] : TRANSPORTS) {
    const std::string m = mode;
    El chip = el("button", plannerCfg.transport == m ? "bm-chip on" : "bm-chip", t(key));
    chip.type("button");
    chip.onclick([this, m] { onTransportSelected(m); });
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
    for (const auto& [pId, pKey] : std::array<std::pair<const char*, const char*>, 6>{
             {{"normal", "planProfile.normal"}, {"chill", "planProfile.chill"}, {"chillFirst", "planProfile.chillFirst"}, {"deepen", "planProfile.deepen"}, {"mainFirst", "planProfile.mainFirst"}, {"mainLast", "planProfile.mainLast"}}}) {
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
  El city50Chip = el("button", "bm-chip bm-city50-chip", "🏙 " + t("zone.city50Btn"));
  city50Chip.type("button");
  city50Chip.title(t("zone.city50Hint"));
  city50Chip.onclick([this] { openCity50kmPlanner(); });
  shapeRow.append(city50Chip);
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

    // Quick-pick cities / towns / districts present on the loaded map (cached once for fast UI)
    if (host.world && !host.world->json.places.empty()) {
      if (!sortedPlacesBuilt) {
        cachedSortedPlaces.clear();
        for (const PlaceJson& p : host.world->json.places) {
          if (!p.name.empty()) cachedSortedPlaces.push_back(p);
        }
        std::stable_sort(cachedSortedPlaces.begin(), cachedSortedPlaces.end(), [](const PlaceJson& a, const PlaceJson& b) {
          return MapOverview::placeRank(a.kind) > MapOverview::placeRank(b.kind);
        });
        sortedPlacesBuilt = true;
      }
      El pField = el("label", "bm-field");
      pField.append(el("span", "", t("zone.cityFromMap")));
      El sel = el("select");
      El ph = el("option", "", t("zone.chooseCityOption"));
      ph.value("");
      sel.append(ph);
      for (size_t i = 0; i < cachedSortedPlaces.size() && i < 80; ++i) {
        El op = el("option", "", cachedSortedPlaces[i].name);
        op.value(std::to_string(i));
        if (zoneSpec.name == cachedSortedPlaces[i].name) op.set("selected", true);
        sel.append(op);
      }
      sel.onchange([this, sel] {
        const std::string v = sel.value();
        if (v.empty()) return;
        const size_t idx = static_cast<size_t>(std::max(0, std::atoi(v.c_str())));
        if (idx < cachedSortedPlaces.size()) {
          PlaceJson copy = cachedSortedPlaces[idx];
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
    // Place / settlement picker + radius (circle / box modes; uses cached sorted places)
    if (!sortedPlacesBuilt) {
      cachedSortedPlaces.clear();
      for (const PlaceJson& p : host.world->json.places) {
        if (!p.name.empty()) cachedSortedPlaces.push_back(p);
      }
      std::stable_sort(cachedSortedPlaces.begin(), cachedSortedPlaces.end(), [](const PlaceJson& a, const PlaceJson& b) {
        return MapOverview::placeRank(a.kind) > MapOverview::placeRank(b.kind);
      });
      sortedPlacesBuilt = true;
    }
    El pField = el("label", "bm-field");
    pField.append(el("span", "", t("zone.place")));
    El sel = el("select");
    El curOpt = el("option", "", t("zone.currentCenter"));
    curOpt.value("__center__");
    sel.append(curOpt);
    for (size_t i = 0; i < cachedSortedPlaces.size() && i < 80; ++i) {
      El op = el("option", "", cachedSortedPlaces[i].name);
      op.value(std::to_string(i));
      if (zoneSpec.name == cachedSortedPlaces[i].name) op.set("selected", true);
      sel.append(op);
    }
    sel.onchange([this, sel] {
      const std::string v = sel.value();
      if (v == "__center__") {
        zoneSpec.cx = cx;
        zoneSpec.cz = cz;
        zoneSpec.name = "";
      } else {
        const size_t idx = static_cast<size_t>(std::max(0, std::atoi(v.c_str())));
        if (idx < cachedSortedPlaces.size()) {
          zoneSpec.cx = cachedSortedPlaces[idx].x;
          zoneSpec.cz = cachedSortedPlaces[idx].z;
          zoneSpec.name = cachedSortedPlaces[idx].name;
          cx = zoneSpec.cx;
          cz = zoneSpec.cz;
        }
      }
      const double r = std::max(300.0, zoneSpec.radiusM);
      zoneSpec.minX = zoneSpec.cx - r;
      zoneSpec.maxX = zoneSpec.cx + r;
      zoneSpec.minZ = zoneSpec.cz - r;
      zoneSpec.maxZ = zoneSpec.cz + r;
      invalidateZoneStatsCache();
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

  // Live Road-km Breakdown card (3.0.6: cached so clicking unrelated chips is instant!)
  El secStats = el("div", "bm-sec");
  secStats.append(el("b", "", t("zone.roadStats")));
  const ZoneRoadStats st = getCachedZoneStats(false);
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
  if (st.serviceM > 10.0) addStat(fmtKm(st.serviceM, lang), t("zone.catService"));
  if (st.cyclewayM > 10.0) addStat(fmtKm(st.cyclewayM, lang), t("zone.catCycleways"));
  if (st.footpathM > 10.0 || st.trackM > 10.0) addStat(fmtKm(st.footpathM + st.trackM, lang), t("zone.catFootTracks"));
  if (st.motorwayM + st.expressM > 10.0) addStat(fmtKm(st.motorwayM + st.expressM, lang), t("zone.catMotorway"));
  if (st.tramM > 10.0) addStat(fmtKm(st.tramM, lang), t("zone.catTram"));
  secStats.append(grid);

  // 3.1.9: Prominent, always-visible Dead-Ends (cul-de-sacs + U-turn) toggle outside the collapsed Road Categories spoiler
  {
    const bool deadOn = plannerCfg.filters.includeDeadEnds;
    El deadBtn = el("button", deadOn ? "bm-deadend-pill bm-zone-deadend on" : "bm-deadend-pill bm-zone-deadend");
    deadBtn.type("button");
    deadBtn.append(
        el("span", "bm-deadend-ico", "↶"),
        el("span", "bm-deadend-txt", t("zone.includeDeadEnds")),
        el("b", "bm-deadend-state", t(deadOn ? "zone.deadEndsOn" : "zone.deadEndsOff")));
    deadBtn.onclick([this] {
      setIncludeDeadEnds(!plannerCfg.filters.includeDeadEnds);
      fillPlan();
    });
    secStats.append(deadBtn);
  }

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
      if (field == &ZoneFilters::includeDeadEnds) {
        setIncludeDeadEnds(cb.checked());
      } else {
        plannerCfg.filters.*field = cb.checked();
        savePlannerSettings(plannerCfg);
        invalidateZoneStatsCache();
        if (showCoverageOverlay) refreshCoverageCache();
      }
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
  addFilter(&ZoneFilters::includeParkingAisles, t("zone.catParkingAisles"));
  addFilter(&ZoneFilters::includeTracks, t("zone.catTracks"));
  addFilter(&ZoneFilters::excludeAlreadyDriven, t("zone.excludeDriven"));
  addFilter(&ZoneFilters::strictEdgeOverlapMatch, t("zone.strictDrivenMatch"));
  addFilter(&ZoneFilters::includeDeadEnds, "↶ " + t("zone.includeDeadEnds"));
  addFilter(&ZoneFilters::allowOneWayDeadEndUturn, t("zone.oneWayDeadEnds"));
  addFilter(&ZoneFilters::includeMotorRestrictedForBike, t("zone.motorRestrictedBike"));
  addFilter(&ZoneFilters::mainViaSidewalk, t("zone.mainViaSidewalk"));
  addFilter(&ZoneFilters::stitchDisconnectedStubs, t("zone.stitchStubs"));
  if (plannerCfg.filters.stitchDisconnectedStubs) {
    El radRow = el("div", "bm-tour-presets");
    radRow.append(el("small", "", t("zone.stitchRadius") + ":"));
    for (int rm : {8, 16, 25, 35}) {
      const bool on = static_cast<int>(std::llround(plannerCfg.filters.disconnectedStitchRadiusM)) == rm;
      El chip = el("button", on ? "bm-chip on" : "bm-chip", std::to_string(rm) + " m");
      chip.type("button");
      chip.onclick([this, rm] {
        plannerCfg.filters.disconnectedStitchRadiusM = static_cast<double>(rm);
        savePlannerSettings(plannerCfg);
        invalidateZoneStatsCache();
        fillPlan();
      });
      radRow.append(chip);
    }
    filtBox.append(radRow);
  }
  // 3.3.5: Farm roads by surface (any / avoid soft / paved only)
  {
    El trRow = el("div", "bm-tour-presets");
    trRow.append(el("small", "", t("zone.trackSurface") + ":"));
    struct TrChip {
      const char* mode;
      const char* key;
    };
    const TrChip trChips[] = {{"any", "zone.trackAny"}, {"avoidSoft", "zone.trackAvoidSoft"}, {"pavedOnly", "zone.trackPaved"}};
    for (const TrChip& tc : trChips) {
      const std::string mode = tc.mode;
      El chip = el("button", plannerCfg.filters.trackSurface == mode ? "bm-chip on" : "bm-chip", t(tc.key));
      chip.type("button");
      chip.onclick([this, mode] {
        plannerCfg.filters.trackSurface = mode;
        savePlannerSettings(plannerCfg);
        invalidateZoneStatsCache();
        fillPlan();
      });
      trRow.append(chip);
    }
    filtBox.append(trRow);
    if (plannerCfg.filters.trackSurface != "any") {
      El scRow = el("div", "bm-tour-presets");
      scRow.append(el("small", "", t("zone.trackScope") + ":"));
      for (int n : {0, 1, 2, 3}) {
        const std::string lbl = n == 0 ? t("zone.trackScopeAll") : (n == 1 ? t("zone.trackScopeFirst") : t("zone.trackScopeFirstN", {{"n", std::to_string(n)}}));
        El chip = el("button", plannerCfg.filters.trackSurfaceDays == n ? "bm-chip on" : "bm-chip", lbl);
        chip.type("button");
        chip.onclick([this, n] {
          plannerCfg.filters.trackSurfaceDays = n;
          savePlannerSettings(plannerCfg);
          fillPlan();
        });
        scRow.append(chip);
      }
      filtBox.append(scRow);
    }
  }
  // 3.3.6: how hard new routes keep away from roads already driven (own tracks, imported GPX files)
  {
    El kvRow = el("div", "bm-tour-presets");
    kvRow.append(el("small", "", t("zone.knownAvoid") + ":"));
    struct KvChip {
      int pct;
      const char* key;
    };
    const KvChip kvChips[] = {{0, "zone.knownOff"}, {50, "zone.knownLow"}, {100, "zone.knownNormal"}, {250, "zone.knownHigh"}};
    for (const KvChip& kc : kvChips) {
      const int pct = kc.pct;
      El chip = el("button", plannerCfg.filters.knownAvoidPct == pct ? "bm-chip on" : "bm-chip", t(kc.key));
      chip.type("button");
      chip.onclick([this, pct] {
        plannerCfg.filters.knownAvoidPct = pct;
        savePlannerSettings(plannerCfg);
        fillPlan();
      });
      kvRow.append(chip);
    }
    filtBox.append(kvRow);
  }
  // 3.3.6 (issue #17): compose the first routes by road type: sliders for the shares, where each type lies, how many routes
  {
    El mixBox = el("div", "bm-mix");
    El mixLbl = el("label", "bm-check");
    El mixCb = el("input");
    mixCb.type("checkbox");
    mixCb.checked(plannerCfg.filters.mixOn);
    mixCb.onchange([this, mixCb] {
      plannerCfg.filters.mixOn = mixCb.checked();
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    mixLbl.append(mixCb, el("span", "", t("zone.mixOn")));
    mixBox.append(mixLbl);
    if (plannerCfg.filters.mixOn) {
      int* const pcts[3] = {&plannerCfg.filters.mixFarmPct, &plannerCfg.filters.mixMainPct, &plannerCfg.filters.mixSidePct};
      std::string* const ats[3] = {&plannerCfg.filters.mixFarmAt, &plannerCfg.filters.mixMainAt, &plannerCfg.filters.mixSideAt};
      const std::string names[3] = {t("zone.trackSurface"), t("zone.mixMain"), t("zone.mixSide")};
      if (*pcts[0] + *pcts[1] + *pcts[2] != 100) {
        // (old or hand-edited settings: bring the shares back to 100)
        const int sum = std::max(1, *pcts[0] + *pcts[1] + *pcts[2]);
        *pcts[0] = static_cast<int>(std::llround(100.0 * *pcts[0] / sum));
        *pcts[1] = static_cast<int>(std::llround(100.0 * *pcts[1] / sum));
        *pcts[2] = 100 - *pcts[0] - *pcts[1];
      }
      std::array<El, 3> sliders;
      std::array<El, 3> labels;
      for (int i = 0; i < 3; ++i) {
        El row = el("div", "bm-mix-row");
        labels[static_cast<size_t>(i)] = el("b", "bm-mix-val", std::to_string(*pcts[i]) + "%");
        El r = el("input", "bm-mix-slider");
        r.type("range");
        r.set("min", "0");
        r.set("max", "100");
        r.set("step", "5");
        r.value(std::to_string(*pcts[i]));
        sliders[static_cast<size_t>(i)] = r;
        row.append(el("span", "bm-mix-name", names[i]), r, labels[static_cast<size_t>(i)]);
        mixBox.append(row);
      }
      for (int i = 0; i < 3; ++i) {
        sliders[static_cast<size_t>(i)].on("input", [this, i, sliders, labels](dom::Event&) {
          int* const p[3] = {&plannerCfg.filters.mixFarmPct, &plannerCfg.filters.mixMainPct, &plannerCfg.filters.mixSidePct};
          const int v = std::clamp(static_cast<int>(std::llround(jsNumber(sliders[static_cast<size_t>(i)].value()))), 0, 100);
          const int a = (i + 1) % 3, b = (i + 2) % 3;
          const int oa = *p[a], ob = *p[b];
          const int rest = 100 - v;
          const int na = (oa + ob) > 0 ? static_cast<int>(std::llround(static_cast<double>(oa) * rest / (oa + ob))) : rest / 2;
          *p[i] = v;
          *p[a] = na;
          *p[b] = rest - na;
          for (size_t k = 0; k < 3; ++k) {
            sliders[k].value(std::to_string(*p[k]));
            labels[k].textContent(std::to_string(*p[k]) + "%");
          }
          savePlannerSettings(plannerCfg);
        });
      }
      // where along the route each type should lie
      for (int i = 0; i < 3; ++i) {
        El atRow = el("div", "bm-tour-presets");
        atRow.append(el("small", "", names[i] + ":"));
        struct AtChip {
          const char* v;
          const char* key;
        };
        const AtChip chips[] = {{"start", "zone.mixAtStart"}, {"any", "zone.mixAtAny"}, {"end", "zone.mixAtEnd"}};
        for (const AtChip& ac : chips) {
          const std::string v = ac.v;
          El chip = el("button", *ats[i] == v ? "bm-chip on" : "bm-chip", t(ac.key));
          chip.type("button");
          chip.onclick([this, i, v] {
            std::string* const q[3] = {&plannerCfg.filters.mixFarmAt, &plannerCfg.filters.mixMainAt, &plannerCfg.filters.mixSideAt};
            *q[i] = v;
            savePlannerSettings(plannerCfg);
            fillPlan();
          });
          atRow.append(chip);
        }
        mixBox.append(atRow);
      }
      El scRow = el("div", "bm-tour-presets");
      scRow.append(el("small", "", t("zone.trackScope") + ":"));
      for (int n : {0, 1, 2, 3}) {
        const std::string lbl = n == 0 ? t("zone.trackScopeAll") : (n == 1 ? t("zone.trackScopeFirst") : t("zone.trackScopeFirstN", {{"n", std::to_string(n)}}));
        El chip = el("button", plannerCfg.filters.mixRoutes == n ? "bm-chip on" : "bm-chip", lbl);
        chip.type("button");
        chip.onclick([this, n] {
          plannerCfg.filters.mixRoutes = n;
          savePlannerSettings(plannerCfg);
          fillPlan();
        });
        scRow.append(chip);
      }
      mixBox.append(scRow);
      mixBox.append(el("small", "bm-repeat-hint", t("zone.mixHint")));
    }
    filtBox.append(mixBox);
  }
  // 3.3.4: Repeat policy – how hard overlapping km between routes are punished (presets + custom formula)
  {
    El polRow = el("div", "bm-tour-presets bm-repeat-policy");
    polRow.append(el("small", "", t("zone.repeatPolicy") + ":"));
    struct ModeChip {
      const char* mode;
      const char* key;
    };
    const ModeChip chips[] = {{"minimize", "zone.repeatMinimize"}, {"balanced", "zone.repeatBalanced"},
                              {"tolerant", "zone.repeatTolerant"}, {"custom", "zone.repeatCustom"}};
    for (const ModeChip& mc : chips) {
      const std::string mode = mc.mode;
      El chip = el("button", plannerCfg.filters.repeatMode == mode ? "bm-chip on" : "bm-chip", t(mc.key));
      chip.type("button");
      chip.onclick([this, mode] {
        plannerCfg.filters.repeatMode = mode;
        savePlannerSettings(plannerCfg);
        fillPlan();
      });
      polRow.append(chip);
    }
    filtBox.append(polRow);
    if (plannerCfg.filters.repeatMode == "custom") {
      El wRow = el("div", "bm-tour-presets");
      wRow.append(el("small", "", t("zone.repeatWeight") + ":"));
      for (double wv : {0.0, 0.25, 0.5, 1.0, 2.0, 4.0}) {
        const bool on = std::fabs(plannerCfg.filters.repeatWeight - wv) < 0.01;
        El chip = el("button", on ? "bm-chip on" : "bm-chip", "×" + toFixed(wv, (wv > 0.0 && wv < 1.0) ? 2 : 0));
        chip.type("button");
        chip.onclick([this, wv] {
          plannerCfg.filters.repeatWeight = wv;
          savePlannerSettings(plannerCfg);
          fillPlan();
        });
        wRow.append(chip);
      }
      filtBox.append(wRow);
      El fRow = el("div", "bm-tour-presets");
      fRow.append(el("small", "", t("zone.repeatFree") + ":"));
      for (int pc : {0, 5, 10, 20, 40}) {
        const bool on = static_cast<int>(std::llround(plannerCfg.filters.repeatFreeShare * 100.0)) == pc;
        El chip = el("button", on ? "bm-chip on" : "bm-chip", std::to_string(pc) + "%");
        chip.type("button");
        chip.onclick([this, pc] {
          plannerCfg.filters.repeatFreeShare = static_cast<double>(pc) / 100.0;
          savePlannerSettings(plannerCfg);
          fillPlan();
        });
        fRow.append(chip);
      }
      filtBox.append(fRow);
    }
    filtBox.append(el("small", "bm-repeat-hint", t("zone.repeatHint")));
  }
  filtDet.append(filtBox);
  secStats.append(filtDet);

  // 3.0.5 / 3.0.6: Blacklisted specific roads (tap road, search by street name, or quick class toggle) & avoid areas
  {
    const size_t totalAvoid = plannerCfg.avoidAreas.size() + plannerCfg.avoidRoads.size();
    El avDet = el("details", "bm-tours bm-avoid-box");
    if (totalAvoid > 0 || planExpanded) avDet.set("open", true);
    avDet.append(el("summary", "", "🚫 " + t("avoid.title") + " (" + std::to_string(totalAvoid) + ")"));

    El avModeRow = el("div", "bm-tour-presets");
    El entBtn = el("button", avoidRoadEntireStreet ? "bm-chip on" : "bm-chip", t("avoid.entireStreet"));
    entBtn.type("button");
    entBtn.onclick([this] {
      avoidRoadEntireStreet = true;
      fillPlan();
    });
    El segBtn = el("button", !avoidRoadEntireStreet ? "bm-chip on" : "bm-chip", t("avoid.onlySegment"));
    segBtn.type("button");
    segBtn.onclick([this] {
      avoidRoadEntireStreet = false;
      fillPlan();
    });
    avModeRow.append(entBtn, segBtn);

    El avRow = el("div", "bm-row");
    El addRoadBtn = el("button", "btn ghost bm-avoid-road-btn", "🛣 " + t("avoid.roadBtn"));
    addRoadBtn.type("button");
    addRoadBtn.onclick([this] {
      mapPickPurpose = "addAvoidRoad";
      planBox.hidden(true);
      note(t("avoid.roadTapHint"));
    });
    El addAvBtn = el("button", "btn ghost bm-avoid-add-btn", "⭕ " + t("avoid.addBtn"));
    addAvBtn.type("button");
    addAvBtn.onclick([this] {
      mapPickPurpose = "addAvoidArea";
      planBox.hidden(true);
      note(t("avoid.tapHint"));
    });
    avRow.append(addRoadBtn, addAvBtn);
    avDet.append(avModeRow, avRow);

    // Way 2: Search street name to blacklist entire road instantly
    {
      AddressPickerOptions<PlaceHit> ao;
      ao.placeholder = t("avoid.searchPlaceholder");
      ao.loading = t("realityLoading");
      ao.none = t("addressNone");
      ao.load = [this] { return loadSearch(); };
      ao.near = [this]() -> std::optional<AddressIndex::Near> {
        return AddressIndex::Near{zoneSpec.cx, zoneSpec.cz};
      };
      ao.dim = [](const PlaceHit& h) { return h.what == "far" || h.what == "region" || h.what == "line"; };
      ao.pick = [this](const PlaceHit& hit) {
        if (hit.what == "far" || hit.what == "region" || hit.what == "line") return;
        AvoidRoad ar;
        if (host.pickRoadAt) {
          if (auto picked = host.pickRoadAt(hit.x, hit.z, true)) ar = *picked;
        }
        if (!hit.street.empty()) ar.name = hit.street;
        else if (!hit.label.empty()) ar.name = hit.label;
        if (ar.name.empty()) ar.name = t("avoid.roadDefault");
        if (ar.x == 0 && ar.z == 0) {
          ar.x = hit.x;
          ar.z = hit.z;
        }
        ar.entireStreet = true;
        addAvoidRoad(ar, false);
        fillPlan();
        redraw();
      };
      const AddressPicker avoidPick = addressPicker<PlaceHit>(std::move(ao));
      avoidPick.node.addClass("bm-avoid-search");
      avDet.append(avoidPick.node);
    }

    // Way 3: One-tap road-class quick exclusions
    El quickRow = el("div", "bm-tour-presets");
    El noMainChip = el("button", !plannerCfg.filters.includeMain ? "bm-chip on" : "bm-chip", "🚫 " + t("avoid.quickNoMain"));
    noMainChip.type("button");
    noMainChip.onclick([this] {
      plannerCfg.filters.includeMain = !plannerCfg.filters.includeMain;
      savePlannerSettings(plannerCfg);
      invalidateZoneStatsCache();
      fillPlan();
    });
    El noMwChip = el("button", !plannerCfg.filters.includeMotorway ? "bm-chip on" : "bm-chip", "🚫 " + t("avoid.quickNoMotorway"));
    noMwChip.type("button");
    noMwChip.onclick([this] {
      plannerCfg.filters.includeMotorway = !plannerCfg.filters.includeMotorway;
      savePlannerSettings(plannerCfg);
      invalidateZoneStatsCache();
      fillPlan();
    });
    El noTrkChip = el("button", !plannerCfg.filters.includeTracks ? "bm-chip on" : "bm-chip", "🚫 " + t("avoid.quickNoTracks"));
    noTrkChip.type("button");
    noTrkChip.onclick([this] {
      plannerCfg.filters.includeTracks = !plannerCfg.filters.includeTracks;
      savePlannerSettings(plannerCfg);
      invalidateZoneStatsCache();
      fillPlan();
    });
    quickRow.append(noMainChip, noMwChip, noTrkChip);
    avDet.append(quickRow);

    if (!plannerCfg.avoidRoads.empty() || !plannerCfg.avoidAreas.empty()) {
      El avList = el("div", "bm-tour-presets");
      for (size_t ri = 0; ri < plannerCfg.avoidRoads.size(); ++ri) {
        const AvoidRoad& ar = plannerCfg.avoidRoads[ri];
        const std::string tag = ar.entireStreet ? "" : (" (" + t("avoid.onlySegment") + ")");
        El chip = el("button", "bm-chip", "🛣 " + (!ar.name.empty() ? ar.name : t("avoid.roadDefault")) + tag + " ✕");
        chip.type("button");
        chip.onclick([this, ri] {
          if (ri < plannerCfg.avoidRoads.size()) {
            plannerCfg.avoidRoads.erase(plannerCfg.avoidRoads.begin() + static_cast<long>(ri));
            savePlannerSettings(plannerCfg);
            fillPlan();
            redraw();
          }
        });
        avList.append(chip);
      }
      for (size_t ai = 0; ai < plannerCfg.avoidAreas.size(); ++ai) {
        const AvoidSpot& sp = plannerCfg.avoidAreas[ai];
        El chip = el("button", "bm-chip", "⭕ " + (!sp.name.empty() ? sp.name : t("avoid.defaultName")) + " ✕");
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
      avDet.append(avList);
    }
    secStats.append(avDet);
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
  if (multiDayPlanning) {
    El pCard = el("div", "bm-progress-card");
    El pHead = el("div", "bm-progress-head");
    zoneProgStageEl = el("span", "bm-progress-stage", formatPlanStageText(multiDayProgressInfo));
    zoneProgPctEl = el("b", "bm-progress-pct", std::to_string(std::clamp(multiDayProgressPct, 0, 100)) + "%");
    pHead.append(zoneProgStageEl, zoneProgPctEl);
    El bar = el("div", "bm-progress");
    zoneProgFillEl = el("i");
    zoneProgFillEl.style("width", std::to_string(std::clamp(multiDayProgressPct, 2, 100)) + "%");
    bar.append(zoneProgFillEl);
    zoneProgDetailEl = el("small", "bm-progress-detail", formatPlanDetailText(multiDayProgressInfo));
    pCard.append(pHead, bar, zoneProgDetailEl);
    statusBox.append(pCard);
  } else {
    zoneProgFillEl = El();
    zoneProgPctEl = El();
    zoneProgStageEl = El();
    zoneProgDetailEl = El();
    if (!planStatusMsg.empty()) statusBox.append(el("small", "bm-result", planStatusMsg));
  }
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

  // 3.2.0: Even if the floating batch bar was closed earlier, offer a 1-tap button to reopen the last generated batch!
  if ((!previewPlan || previewPlan->days.empty()) && lastGeneratedBatch && !lastGeneratedBatch->days.empty()) {
    El secReopen = el("div", "bm-sec");
    El reopenBtn = el("button", "btn bm-zone-reopen-batch-btn",
                      "🗺 " + lastGeneratedBatch->title + " · " +
                          t("batch.reopenBtn", {{"n", static_cast<double>(lastGeneratedBatch->days.size())}}));
    reopenBtn.type("button");
    reopenBtn.onclick([this] { reopenLastBatchRoutes(false); });
    secReopen.append(reopenBtn);
    body.append(secReopen);
  }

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
    const double covPct = previewPlan->totalZoneM > 1.0 ? std::clamp(std::round(100.0 * previewPlan->coveredZoneM / previewPlan->totalZoneM), 0.0, 100.0) : 0.0;
    std::string summaryLine = fmtKm(totM, lang) + " · " + fmtDuration(totSec) + " · " +
                              std::to_string(static_cast<int>(uniqPct)) + "% " + t("zone.unique");
    if (previewPlan->totalZoneM > 1.0) {
      summaryLine += " · " + fmtKm(previewPlan->coveredZoneM, lang) + " / " + fmtKm(previewPlan->totalZoneM, lang) +
                     " (" + std::to_string(static_cast<int>(covPct)) + "%)";
    }
    secPrev.append(el("b", "", previewPlan->title + " (" + std::to_string(previewPlan->days.size()) + " " + t("zone.daysUnit") + ")"),
                   el("small", "bm-result", summaryLine));
    El allChip = el("button", previewDayIndex < 0 ? "bm-chip on" : "bm-chip", t("zone.showAllDays"));
    allChip.type("button");
    allChip.onclick([this] {
      previewDayIndex = -1;
      fillPlan();
      redraw();
    });
    El prevActs = el("div", "bm-row");
    El mapViewBtn = el("button", "btn bm-show-batch-map-btn", "🗺 " + t("zone.viewOnMap"));
    mapViewBtn.type("button");
    mapViewBtn.onclick([this] {
      previewDayIndex = -1;
      if (previewPlan) {
        std::vector<float> allPts;
        for (const DayPlan& d : previewPlan->days)
          for (double v : d.line) allPts.push_back(static_cast<float>(v));
        if (allPts.size() >= 4) showAll(allPts);
      }
      openBatchRoutesBar();
      redraw();
    });
    prevActs.append(mapViewBtn, allChip);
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
      card.style("border-inline-start-color", routeBatchColorHex(i));
      El dh = el("div", "bm-day-head");
      dh.append(el("b", "", d.title + (d.scheduledDate.empty() ? "" : " · " + d.scheduledDate)));
      if (previewPlan->transport == "bicycle" || previewPlan->transport == "ebike") {
        El bdg = el("span", d.majorCrossings > 2 ? "bm-badge warn" : "bm-badge",
                    std::to_string(static_cast<int>(std::round(d.safeShare * 100.0))) + "% " + t("bikeSafe.safeShort"));
        dh.append(bdg);
      }
      card.append(dh);
      const int dayUniqPct = d.metres > 1.0 ? static_cast<int>(std::clamp(std::round(100.0 * d.fresh / d.metres), 0.0, 100.0)) : 0;
      std::string dayLine = fmtKm(d.metres, lang) + " · " + fmtDuration(d.estSeconds) +
                            " · " + std::to_string(dayUniqPct) + "% " + t("zone.unique") +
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
        El simBtn = el("button", "btn ghost", "▶ " + t("saved.startSim"));
        simBtn.type("button");
        simBtn.onclick([this, idx] {
          if (previewPlan && host.startSavedDay) host.startSavedDay(*previewPlan, idx, true);
        });
        El autoBtn = el("button", "btn ghost bm-autopilot-3d-btn", "🤖 " + t("saved.autopilotIn3d"));
        autoBtn.type("button");
        autoBtn.onclick([this, idx] {
          if (previewPlan && host.startSavedDay) host.startSavedDay(*previewPlan, idx, false);
        });
        da.append(simBtn, autoBtn);
      }
      if (host.startGpsNav) {
        El prevBtn = el("button", "btn ghost bm-preview-route-btn", "👁 " + t("navView.previewEditBtn"));
        prevBtn.type("button");
        prevBtn.onclick([this, idx] {
          previewDayIndex = idx;
          openRoutePreview();
        });
        da.append(prevBtn);
        El navBtn = el("button", "btn", "🧭 " + t("gpsNav.startShort"));
        navBtn.type("button");
        navBtn.onclick([this, idx] {
          if (!previewPlan || idx >= static_cast<int>(previewPlan->days.size())) return;
          saveSavedPlan(*previewPlan);
          const DayPlan& dp = previewPlan->days[static_cast<size_t>(idx)];
          startGpsForLine(dp.line, previewPlan->transport, previewPlan->title + " - " + dp.title, previewPlan->id, idx, dp.estSeconds);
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
  genBtn.onclick([this, statusBox, genBtn] { runZoneMultiDayPlan(statusBox, genBtn, false).detach(); });
  go.append(genBtn);
}

Task<void> BigMap::runZoneMultiDayPlan(dom::El statusBox, dom::El runBtn, bool openMapBatchBar, bool continuingJob) {
  if ((multiDayPlanning && !continuingJob) || !host.planMultiDay) co_return;
  ensureZoneInit();
  const std::shared_ptr<bool> guard = alive;
  const std::string reqBaseSig = buildBatchBaseSignature(false);
  const bool reqDeadEnds = plannerCfg.filters.includeDeadEnds;

  // 3.2.0: If an identical campaign is already cached for these exact zone/settings, restore immediately without replanning!
  if (!continuingJob && !reqBaseSig.empty() && reqBaseSig == activeBatchBaseSig) {
    const std::optional<SavedPlan>& slot = reqDeadEnds ? cachedBatchDeadOn : cachedBatchDeadOff;
    if (slot && !slot->days.empty()) {
      previewPlan = *slot;
      lastGeneratedBatch = *slot;
      if (openMapBatchBar) {
        reopenLastBatchRoutes(/*animateAlready=*/true);
      } else {
        previewDayIndex = -1;
        fillPlan();
        showNavToast(t("batch.alreadyGenerated", {
            {"days", static_cast<double>(slot->days.size())},
            {"km", fmtKm(slot->coveredZoneM > 1.0 ? slot->coveredZoneM : slot->days.front().metres, host.lang())},
        }));
        redraw();
      }
      co_return;
    }
    const std::optional<SavedPlan>& oppSlot = reqDeadEnds ? cachedBatchDeadOff : cachedBatchDeadOn;
    if (host.togglePlanDeadEnds && oppSlot && !oppSlot->days.empty()) {
      previewPlan = *oppSlot;
      lastGeneratedBatch = *oppSlot;
      co_await runFastDeadEndToggle(reqDeadEnds);
      if (!openMapBatchBar) {
        closeBatchRoutesBar(false);
        fillPlan();
        redraw();
      }
      co_return;
    }
  }

  int jobId = multiDayJobId;
  if (!continuingJob) {
    multiDayPlanning = true;
    jobId = ++multiDayJobId;
    multiDayStartMs = plat::nowMs();
    multiDayProgressPct = 2;
    multiDayProgressInfo = PlanProgressInfo{};
    multiDayProgressInfo.stage = "routing";
    multiDayProgressInfo.share = 0.02;
  }
  if (openMapBatchBar) {
    batchRoutesBarOpen = true;
    renderBatchRoutesBar();
  }
  if (runBtn) runBtn.disabled(true);
  if (statusBox) {
    statusBox.replaceChildren();
    El pCard = el("div", "bm-progress-card");
    El pHead = el("div", "bm-progress-head");
    zoneProgStageEl = el("span", "bm-progress-stage", formatPlanStageText(multiDayProgressInfo));
    zoneProgPctEl = el("b", "bm-progress-pct", std::to_string(std::clamp(multiDayProgressPct, 0, 100)) + "%");
    pHead.append(zoneProgStageEl, zoneProgPctEl);
    El bar = el("div", "bm-progress");
    zoneProgFillEl = el("i");
    zoneProgFillEl.style("width", std::to_string(std::clamp(multiDayProgressPct, 2, 100)) + "%");
    bar.append(zoneProgFillEl);
    zoneProgDetailEl = el("small", "bm-progress-detail", formatPlanDetailText(multiDayProgressInfo));
    pCard.append(pHead, bar, zoneProgDetailEl);
    statusBox.append(pCard);
  } else if (!openMapBatchBar) {
    fillPlan();
  }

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
  req.avoidRoads = plannerCfg.avoidRoads;
  req.strategy = "strict";

  // Map downstream [0..1] progress seamlessly above any prior boundary-fetch progress!
  const double startFloor = continuingJob ? std::clamp(static_cast<double>(multiDayProgressPct) * 0.01, 0.0, 0.15) : 0.0;
  req.detailedProgress = [this, guard, jobId, startFloor](const PlanProgressInfo& raw) {
    if (!*guard) return;
    PlanProgressInfo mapped = raw;
    mapped.share = startFloor + std::clamp(raw.share, 0.0, 1.0) * (1.0 - startFloor);
    updatePlanningProgress(jobId, mapped);
  };

  const double tRoute0 = perfLog().enabled() ? plat::nowMs() : 0.0;
  std::optional<SavedPlan> planned;
  try {
    planned = co_await host.planMultiDay(std::move(req), [this, guard, jobId, startFloor](double share) {
      if (!*guard) return;
      PlanProgressInfo info = multiDayProgressInfo;
      info.share = startFloor + std::clamp(share, 0.0, 1.0) * (1.0 - startFloor);
      if (info.stage.empty()) info.stage = "routing";
      updatePlanningProgress(jobId, info);
    });
  } catch (...) {
    planned.reset();
  }
  if (!*guard) co_return;
  multiDayPlanning = false;
  multiDayProgressPct = 100;
  if (planned && !planned->days.empty()) {
    planned->filters.includeDeadEnds = reqDeadEnds;
    if (perfLog().enabled()) {
      double totM = 0.0, totF = 0.0;
      for (const DayPlan& d : planned->days) {
        totM += d.metres;
        totF += d.fresh;
      }
      const int fPct = totM > 1.0 ? static_cast<int>(std::round(100.0 * totF / totM)) : 0;
      perfLog().recordRouteEvent(openMapBatchBar ? "city50" : "zone", true, plat::nowMs() - tRoute0,
                                 static_cast<int>(planned->days.size()), totM * 0.001, fPct);
    }
    previewPlan = *planned;
    previewDayIndex = -1;
    storeBatchInCache(*planned, reqBaseSig, reqDeadEnds);
    planStatusMsg = t("zone.planReady", {{"days", static_cast<double>(planned->days.size())}});
    std::vector<float> allPts;
    for (const DayPlan& d : planned->days) {
      for (double v : d.line) allPts.push_back(static_cast<float>(v));
    }
    if (allPts.size() >= 4) showAll(allPts);
    fillPlan();
    if (openMapBatchBar) {
      openBatchRoutesBar();
    }
  } else {
    if (perfLog().enabled()) {
      perfLog().recordRouteEvent(openMapBatchBar ? "city50" : "zone", false, plat::nowMs() - tRoute0, 0, 0.0, 0, "none");
    }
    planStatusMsg = t("tourNone");
    if (openMapBatchBar) {
      closeBatchRoutesBar(false);
      showNavToast(t("tourNone"));
      if (planBox) {
        planBox.hidden(false);
        applyPlanViewPrefs();
      }
    }
    fillPlan();
  }
  updateBatchReopenUi();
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
      showBtn.onclick([this, p] { openSavedPlanPreview(p); });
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
        dc.style("border-inline-start-color", routeBatchColorHex(di));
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
          El simSelf = el("button", "btn ghost", "▶ " + t("saved.startSim"));
          simSelf.type("button");
          simSelf.onclick([this, p, dayIdx] {
            if (host.startSavedDay) host.startSavedDay(p, dayIdx, true);
          });
          El simAuto = el("button", "btn ghost bm-autopilot-3d-btn", "🤖 " + t("saved.autopilotIn3d"));
          simAuto.type("button");
          simAuto.onclick([this, p, dayIdx] {
            if (host.startSavedDay) host.startSavedDay(p, dayIdx, false);
          });
          da.append(simSelf, simAuto);
        }
        if (host.startGpsNav) {
          El prevBtn = el("button", "btn ghost", "👁 " + t("navView.previewEditBtn"));
          prevBtn.type("button");
          prevBtn.onclick([this, p, dayIdx] {
            previewPlan = p;
            previewDayIndex = dayIdx;
            openRoutePreview();
          });
          da.append(prevBtn);
          El navBtn = el("button", "btn", "🧭 " + t("gpsNav.startShort"));
          navBtn.type("button");
          navBtn.onclick([this, p, dayIdx] {
            if (dayIdx < static_cast<int>(p.days.size())) {
              previewPlan = p;
              previewDayIndex = dayIdx;
              const DayPlan& dp = p.days[static_cast<size_t>(dayIdx)];
              startGpsForLine(dp.line, p.transport, p.title + " - " + dp.title, p.id, dayIdx, dp.estSeconds);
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
      El showTrk = el("button", "btn ghost bm-track-show-btn", t("saved.showOnMap"));
      showTrk.type("button");
      showTrk.onclick([this, rec] { openTrackPreview(rec); });
      El expBtn = el("button", "btn ghost", t("saved.exportGpx"));
      expBtn.type("button");
      expBtn.onclick([this, rec] {
        const bool ok = exportGpxFile(rec.title, RealWorldNavigator::toGpx(rec), false);
        planStatusMsg = t(ok ? "saved.gpxOk" : "saved.gpxFail");
        fillPlan();
      });
      El shareBtn = el("button", "btn ghost bm-track-share-btn", t("saved.shareGpx"));
      shareBtn.type("button");
      shareBtn.onclick([this, rec] {
        const GpxDocument doc = RealWorldNavigator::toGpx(rec);
        if (plat::canShareFiles()) {
          const bool ok = exportGpxFile(rec.title, doc, true);
          planStatusMsg = t(ok ? "saved.gpxShared" : "saved.gpxFail");
        } else {
          plat::copyText(serializeGpx(doc));
          planStatusMsg = t("saved.gpxCopied");
        }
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
        El auto3dBtn = el("button", "btn ghost bm-autopilot-3d-btn", "🤖 " + t("saved.autopilotIn3d"));
        auto3dBtn.type("button");
        auto3dBtn.onclick([this, rec] {
          if (host.startGpsTrackIn3d) host.startGpsTrackIn3d(rec, false);
        });
        acts.append(drive3dBtn, auto3dBtn);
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
      // 3.3.6: any number of GPX files at once (a Strava / Komoot export); every ride counts as driven
      std::vector<std::pair<std::string, std::string>> files;  // name, xml
      if (host.pickGpxFile) {
        std::optional<std::string> one = co_await host.pickGpxFile();
        if (one && !one->empty()) files.emplace_back("Imported Track", std::move(*one));
      } else {
        std::vector<plat::ChosenFile> picked = co_await plat::pickFiles(".gpx,application/gpx+xml,text/xml", false, 0, "\\.gpx$");
        for (const plat::ChosenFile& f : picked) {
          if (f.bytes.empty()) continue;
          std::string title = f.name;
          if (const size_t slash = title.find_last_of('/'); slash != std::string::npos) title = title.substr(slash + 1);
          if (title.size() > 4 && (title.compare(title.size() - 4, 4, ".gpx") == 0 || title.compare(title.size() - 4, 4, ".GPX") == 0)) title.resize(title.size() - 4);
          files.emplace_back(title, std::string(f.bytes.begin(), f.bytes.end()));
        }
      }
      if (!*guard || files.empty()) co_return;
      std::vector<GpsTrackRecord> have = loadGpsTracks();
      int added = 0, duplicates = 0, unreadable = 0;
      double metres = 0.0;
      for (const auto& [title, xml] : files) {
        const GpxDocument doc = parseGpx(xml);
        std::optional<GpsTrackRecord> rec = RealWorldNavigator::fromGpx(doc, title, plannerCfg.transport);
        if (!rec) {
          ++unreadable;
          continue;
        }
        thinImportedTrack(*rec, 8.0);
        bool same = false;
        for (const GpsTrackRecord& h : have)
          if (sameImportedTrack(*rec, h)) {
            same = true;
            break;
          }
        if (same) {
          ++duplicates;
          continue;
        }
        saveGpsTrack(*rec);
        have.push_back(*rec);
        ++added;
        metres += rec->distanceM;
      }
      refreshCoverageCache();
      planStatusMsg = t("saved.gpxManyImported", {{"n", std::to_string(added)}, {"km", fmtKm(metres, host.lang())},
                                                  {"dup", std::to_string(duplicates)}, {"bad", std::to_string(unreadable)}});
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

void BigMap::stopImuPreview() {
  if (imuPreviewHandle > 0) {
    plat::stopImu(imuPreviewHandle);
    imuPreviewHandle = 0;
  }
}

void BigMap::syncImuPreview() {
  const bool gpsTabOpen = node && planBox && !planBox.hidden() && planTab == "gps";
  const bool navActive = host.gpsNavState && host.gpsNavState().active;
  const bool navHasImu = navActive && host.gpsNavState().hasImu;
  // 3.1.1 perf: Only stream idle IMU preview when IMU telemetry is actually visible (GPS Nav tab or Rain Lock).
  const bool wantPreview = node && (gpsTabOpen || rainLocked) && !navHasImu && plat::hasImu();
  if (!wantPreview) {
    stopImuPreview();
    return;
  }
  if (imuPreviewHandle > 0) return;
  const std::shared_ptr<bool> guard = alive;
  imuPreviewHandle = plat::startImu(15, [this, guard](const plat::ImuSample& s) {
    if (!*guard || !node) return;
    const bool firstSample = !imuPreviewHas;
    imuPreviewSample = s;
    imuPreviewHas = true;
    imuPreviewCount++;
    const double now = plat::nowMs();
    if (!firstSample && now - lastImuUiMs < 160.0) return;
    lastImuUiMs = now;
    if (planBox && !planBox.hidden() && planTab == "gps" && gpsHudBox) {
      LiveNavState st = host.gpsNavState ? host.gpsNavState() : LiveNavState{};
      updateGpsImuCellsInPlace(st);
    } else if (rainLocked && rainHudBox) {
      renderGpsHudInto(rainHudBox, true);
    }
  });
}

void BigMap::updateGpsImuCellsInPlace(const LiveNavState& baseSt) {
  LiveNavState st = baseSt;
  if (!st.hasImu && imuPreviewHas) {
    st.hasImu = true;
    if (imuPreviewSample.hasOrientation) {
      st.pitchDeg = imuPreviewSample.pitchDeg;
      st.rollDeg = imuPreviewSample.rollDeg;
      st.yawDeg = imuPreviewSample.yawDeg;
    }
    if (imuPreviewSample.hasAccel) {
      st.ax = imuPreviewSample.ax;
      st.ay = imuPreviewSample.ay;
      st.az = imuPreviewSample.az;
      st.accelG = std::sqrt(st.ax * st.ax + st.ay * st.ay + st.az * st.az) / 9.80665;
    }
    if (st.imuSamplesLogged <= 0) st.imuSamplesLogged = imuPreviewCount;
  }
  if (!gpsImuValEls[0] || !gpsImuValEls[0].isConnected()) {
    if (gpsHudBox) renderGpsHudInto(gpsHudBox, false);
    return;
  }
  char b1[32], b2[32], b3[32], b4[32], b5[32], b6[32];
  std::snprintf(b1, sizeof(b1), "%.1f°", st.pitchDeg);
  std::snprintf(b2, sizeof(b2), "%.1f°", st.rollDeg);
  std::snprintf(b3, sizeof(b3), "%.0f°", st.yawDeg);
  std::snprintf(b4, sizeof(b4), "%.2f g", st.accelG);
  std::snprintf(b5, sizeof(b5), "%.1f/%.1f/%.1f", st.ax, st.ay, st.az);
  std::snprintf(b6, sizeof(b6), "%d / %d", st.gpsPointsLogged, st.imuSamplesLogged);
  const char* vals[6] = {b1, b2, b3, b4, b5, b6};
  for (size_t i = 0; i < 6; ++i) {
    if (gpsImuValEls[i]) gpsImuValEls[i].textContent(vals[i]);
  }
}

void BigMap::renderGpsHudInto(const dom::El& container, bool forRainLock) {
  const std::string lang = host.lang();
  LiveNavState st = host.gpsNavState ? host.gpsNavState() : LiveNavState{};
  if (!st.hasImu && imuPreviewHas) {
    st.hasImu = true;
    if (imuPreviewSample.hasOrientation) {
      st.pitchDeg = imuPreviewSample.pitchDeg;
      st.rollDeg = imuPreviewSample.rollDeg;
      st.yawDeg = imuPreviewSample.yawDeg;
    }
    if (imuPreviewSample.hasAccel) {
      st.ax = imuPreviewSample.ax;
      st.ay = imuPreviewSample.ay;
      st.az = imuPreviewSample.az;
      st.accelG = std::sqrt(st.ax * st.ax + st.ay * st.ay + st.az * st.az) / 9.80665;
    }
    if (st.imuSamplesLogged <= 0) st.imuSamplesLogged = imuPreviewCount;
  }

  // 3.0.9 perf: Fast in-place text update when HUD structure is unchanged (avoids replaceChildren() + full CSS layout 4x/sec).
  const std::string structKey =
      std::string(forRainLock ? "R" : "P") + ":" + lang + ":" + (st.active ? "1" : "0") + ":" + std::to_string(st.errorCode) + ":" +
      (st.hasFix ? "1" : "0") + ":" + (st.offRoute ? "1" : "0") + ":" +
      ((st.active ? st.countingUnique : plannerCfg.countUniqueStreets) ? "1" : "0") + ":" + (st.autoPaused ? "1" : "0") + (st.paused ? "P" : "") +
      ":" + (st.returnHomeAlert ? "1" : "0") + ":" + (st.timeBudgetSec > 60.0 ? "1" : "0") + ":" +
      (st.paceActive ? st.paceStatus : "none") + ":" + (st.routeTotalM > 1.0 ? "1" : "0") + ":" +
      (st.hasImu ? "1" : "0") + ":" + (paceAdjusting ? "1" : "0");
  if (!forRainLock && gpsHudLastContainer && gpsHudLastContainer == container && structKey == gpsHudStructKey &&
      gpsImuValEls[0] && gpsImuValEls[0].isConnected() && gpsMetricValEls[0] && gpsMetricValEls[0].isConnected() &&
      !(st.active && st.timeBudgetSec > 60.0) && !(st.active && st.paceActive && st.paceStatus != "none")) {
    if (gpsBannerArrowEl) gpsBannerArrowEl.textContent(st.active ? st.nextTurnArrow : "⌖");
    if (st.active && st.hasFix && !st.offRoute && gpsBannerTitleEl && gpsBannerSubEl) {
      const std::string turnLbl = t("gpsNav.turn." + (st.nextTurnKind.empty() ? std::string("none") : st.nextTurnKind));
      gpsBannerTitleEl.textContent(turnLbl + (st.nextTurnDistM > 1.0 ? (" · " + fmtKm(st.nextTurnDistM, lang)) : ""));
      char accBuf[64];
      std::snprintf(accBuf, sizeof(accBuf), "±%.0f m · %.5f, %.5f", st.accuracyM, st.lat, st.lon);
      gpsBannerSubEl.textContent(accBuf);
    }
    if (st.active && gpsBannerAgeEl) {
      gpsBannerAgeEl.textContent(fmtFixAge(st.fixAgeSec, st.fixStale, st.simulating, lang));
      gpsBannerAgeEl.toggleClass("stale", st.fixStale);
      gpsBannerAgeEl.toggleClass("warn", !st.fixStale && st.fixAgeSec >= 8.0);
      gpsBannerAgeEl.toggleClass("fresh", !st.fixStale && st.fixAgeSec < 8.0);
    }
    char spdBuf[24];
    std::snprintf(spdBuf, sizeof(spdBuf), "%.1f km/h", st.speedKmh);
    gpsMetricValEls[0].textContent(spdBuf);
    gpsMetricValEls[1].textContent(fmtKm(st.distanceDoneM, lang));
    gpsMetricValEls[2].textContent(
        st.routeTotalM > 1.0 ? (fmtKm(st.distanceLeftM, lang) + " · " + fmtDuration(st.etaSec)) : fmtDuration(st.elapsedSec));
    updateGpsImuCellsInPlace(st);
    return;
  }

  container.replaceChildren();
  container.toggleClass("bm-rain-lg", forRainLock);
  if (!forRainLock) {
    gpsHudLastContainer = container;
    gpsHudStructKey = structKey;
    gpsBannerArrowEl = El();
    gpsBannerTitleEl = El();
    gpsBannerSubEl = El();
    gpsBannerAgeEl = El();
    for (El& e : gpsMetricValEls) e = El();
    for (El& e : gpsImuValEls) e = El();
  }

  // Turn-by-turn guidance banner
  El banner = el("div", st.offRoute ? "bm-gps-banner offroute" : "bm-gps-banner");
  El arrowEl = el("div", "bm-gps-arrow", st.active ? st.nextTurnArrow : "⌖");
  if (!forRainLock) gpsBannerArrowEl = arrowEl;
  banner.append(arrowEl);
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
    El bt = el("b", "", turnLbl + (st.nextTurnDistM > 1.0 ? (" · " + fmtKm(st.nextTurnDistM, lang)) : ""));
    char accBuf[64];
    std::snprintf(accBuf, sizeof(accBuf), "±%.0f m · %.5f, %.5f", st.accuracyM, st.lat, st.lon);
    El bs = el("small", "", accBuf);
    if (!forRainLock) {
      gpsBannerTitleEl = bt;
      gpsBannerSubEl = bs;
    }
    bText.append(bt, bs);
  }
  banner.append(bText);
  if (st.active) {
    const std::string ageCls = st.simulating ? "bm-gps-age sim"
                                             : (st.fixStale ? "bm-gps-age stale" : (st.fixAgeSec >= 8.0 ? "bm-gps-age warn" : "bm-gps-age fresh"));
    El agePill = el("button", ageCls, fmtFixAge(st.fixAgeSec, st.fixStale, st.simulating, lang));
    agePill.type("button");
    agePill.title(t("gpsNav.fixAgeTapRefresh"));
    if (!forRainLock) {
      agePill.onclick([this] {
        if (host.retryGpsNav) host.retryGpsNav();
        planStatusMsg = t("gpsNav.refreshingGps");
        refreshGpsHud();
      });
      gpsBannerAgeEl = agePill;
    }
    banner.append(agePill);
  }
  container.append(banner);
  if ((st.active && !st.countingUnique) || (!st.active && !plannerCfg.countUniqueStreets) || st.autoPaused || st.paused) {
    El pauseRow = el("div", "bm-row");
    if (st.paused) pauseRow.append(el("span", "bm-badge warn", "⏸ " + t("gpsNav.pausedBadge")));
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

  // 3.0.6: Live Adaptive Pace Monitor (ahead / on track / behind / unreachable) + smart route adjustment
  if (st.active && st.paceActive && st.paceStatus != "none") {
    const int deltaMin = std::max(1, static_cast<int>(std::lround(std::abs(st.paceDeltaSec) / 60.0)));
    const std::string pCls = "bm-pace-card " + st.paceStatus;
    El paceBox = el("div", pCls);
    std::string headline;
    if (st.paceStatus == "ahead") {
      headline = "⚡ " + t("gpsNav.pace.ahead", {{"min", static_cast<double>(deltaMin)}});
    } else if (st.paceStatus == "behind") {
      headline = "⏳ " + t("gpsNav.pace.behind", {{"min", static_cast<double>(deltaMin)}});
    } else if (st.paceStatus == "unreachable") {
      headline = "⚠ " + t("gpsNav.pace.unreachable", {{"min", static_cast<double>(deltaMin)}});
    } else {
      headline = "✓ " + t("gpsNav.pace.onTrack", {{"eta", fmtDuration(st.projectedTotalSec)}});
    }
    paceBox.append(el("b", "", headline));
    char paceSub[160];
    if (st.remainClimbM >= 5.0 || st.remainDescentM >= 5.0) {
      std::snprintf(paceSub, sizeof(paceSub), "%s · ↗ +%.0f m ↘ −%.0f m",
                    t("gpsNav.pace.speedInfo", {
                        {"req", toFixed(st.requiredKmh, 1)},
                        {"exp", toFixed(st.expectedPaceKmh, 1)},
                    }).c_str(),
                    st.remainClimbM, st.remainDescentM);
    } else {
      std::snprintf(paceSub, sizeof(paceSub), "%s",
                    t("gpsNav.pace.speedInfo", {
                        {"req", toFixed(st.requiredKmh, 1)},
                        {"exp", toFixed(st.expectedPaceKmh, 1)},
                    }).c_str());
    }
    paceBox.append(el("small", "", paceSub));
    if (!forRainLock && (st.paceStatus == "behind" || st.paceStatus == "unreachable") && host.adaptRouteForPace) {
      El adjBtn = el("button", st.paceStatus == "unreachable" ? "btn bm-pace-adjust-btn" : "btn ghost bm-pace-adjust-btn",
                     paceAdjusting ? t("gpsNav.pace.adjusting") : ("⚡ " + t("gpsNav.pace.adjustBtn")));
      adjBtn.type("button");
      adjBtn.disabled(paceAdjusting);
      adjBtn.onclick([this] { runPaceAdapt().detach(); });
      paceBox.append(adjBtn);
    }
    container.append(paceBox);
  }

  // Speed, distance done, distance left / ETA
  El metrics = el("div", "bm-gps-metrics");
  size_t metIdx = 0;
  const auto addMet = [&](const std::string& val, const std::string& lbl) {
    El c = el("div", "bm-stat-pill");
    El vEl = el("b", "", val);
    if (!forRainLock && metIdx < gpsMetricValEls.size()) gpsMetricValEls[metIdx] = vEl;
    metIdx++;
    c.append(vEl, el("small", "", lbl));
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
    size_t imuIdx = 0;
    const auto addCell = [&](const std::string& v, const std::string& k) {
      El cell = el("div", "bm-imu-cell");
      El vEl = el("b", "", v);
      if (!forRainLock && imuIdx < gpsImuValEls.size()) gpsImuValEls[imuIdx] = vEl;
      imuIdx++;
      cell.append(vEl, el("small", "", k));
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
  req.avoidRoads = plannerCfg.avoidRoads;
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
    startGpsForLine(res->route.line, plannerCfg.transport, hp.title, hp.id, 0, res->route.estSeconds);
  } else {
    showAll(toFloatLine(res->route.line));
    fillPlan();
    redraw();
  }
}

Task<void> BigMap::navigateToSpot(SpawnJson target) {
  if (!host.startGpsNav && !host.planHomeRoute) co_return;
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
  std::vector<double> routeLine;
  double estSec = 0.0;
  if (host.planHomeRoute) {
    HomeRouteRequest req;
    req.from = fromSpot;
    req.home = target;
    req.transport = plannerCfg.transport;
    req.filters = plannerCfg.filters;
    req.bikeSafety = plannerCfg.bikeSafety;
    req.homeCfg = plannerCfg.home;
    req.homeCfg.hasHome = true;
    req.homeCfg.spot = target;
    req.ebikeSpeedKmh = plannerCfg.ebikeSpeedKmh;
    req.customSpeedKmh = plannerCfg.customSpeedKmh;
    req.rideProfile = plannerCfg.rideProfile;
    req.hillMode = plannerCfg.hillMode;
    req.ebikeBatteryWh = plannerCfg.ebikeBatteryWh;
    req.avoidAreas = plannerCfg.avoidAreas;
    req.avoidRoads = plannerCfg.avoidRoads;
    if (host.gpsCountedLine) req.actualTrackLine = host.gpsCountedLine();
    else if (host.gpsRecordedLine) req.actualTrackLine = host.gpsRecordedLine();
    try {
      if (auto res = co_await host.planHomeRoute(std::move(req))) {
        if (res->route.line.size() >= 4) {
          routeLine = std::move(res->route.line);
          estSec = res->route.estSeconds;
        }
      }
    } catch (...) {
    }
    if (!*guard) co_return;
  }
  if (routeLine.size() < 4) {
    routeLine = {fromSpot.x, fromSpot.z, target.x, target.z};
    const double d = std::hypot(target.x - fromSpot.x, target.z - fromSpot.z);
    const double kmh = effectiveSpeedKmh(plannerCfg.transport, plannerCfg.ebikeSpeedKmh, plannerCfg.customSpeedKmh);
    estSec = d / std::max(1.0, kmh / 3.6);
  }
  const std::string title = !target.name.empty() ? target.name : t("mapPlace");
  const std::string pid = makeLocalPlanId();
  spot.reset();
  if (spotBar) spotBar.hidden(true);
  if (host.gpsNavState && host.gpsNavState().active && host.updateGpsNavRoute) {
    host.updateGpsNavRoute(routeLine, pid, 0);
    if (host.setGpsPlannedDuration && estSec > 0.0) host.setGpsPlannedDuration(estSec);
    setNavMapView(true);
  } else if (host.startGpsNav) {
    startGpsForLine(routeLine, plannerCfg.transport, title, pid, 0, estSec);
  } else {
    showAll(toFloatLine(routeLine));
    redraw();
  }
}

Task<void> BigMap::runPaceAdapt() {
  if (paceAdjusting || !host.adaptRouteForPace) co_return;
  const LiveNavState st = host.gpsNavState ? host.gpsNavState() : LiveNavState{};

  SpawnJson fromSpot;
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

  // Resolve target goal: active plan start/end -> Home -> tour end
  std::optional<SavedPlan> activePlan = previewPlan;
  int dayIdx = (st.dayIndex >= 0) ? st.dayIndex : std::max(0, previewDayIndex);
  if (!activePlan && !st.planId.empty()) {
    for (const SavedPlan& sp : loadSavedPlans()) {
      if (sp.id == st.planId) {
        activePlan = sp;
        break;
      }
    }
  }
  SpawnJson goalSpot;
  if (activePlan && !activePlan->days.empty()) {
    const int ci = std::clamp(dayIdx, 0, static_cast<int>(activePlan->days.size()) - 1);
    if (activePlan->roundTrip && !activePlan->start.kind.empty()) {
      goalSpot = activePlan->start;
    } else if (activePlan->days[static_cast<size_t>(ci)].line.size() >= 2) {
      const auto& dl = activePlan->days[static_cast<size_t>(ci)].line;
      goalSpot.x = dl[dl.size() - 2];
      goalSpot.z = dl.back();
      goalSpot.kind = "street";
    }
  }
  if (goalSpot.kind.empty() && plannerCfg.home.hasHome) {
    goalSpot = plannerCfg.home.spot;
  } else if (goalSpot.kind.empty() && tour && !tour->end.kind.empty()) {
    goalSpot = tour->end;
  } else if (goalSpot.kind.empty() && zoneStartSpot) {
    goalSpot = *zoneStartSpot;
  }
  if (goalSpot.kind.empty()) {
    planStatusMsg = t("tourNone");
    fillPlan();
    co_return;
  }

  const std::shared_ptr<bool> guard = alive;
  paceAdjusting = true;
  planStatusMsg = t("gpsNav.pace.adjusting");
  fillPlan();

  PaceAdjustRequest req;
  req.from = fromSpot;
  req.goal = goalSpot;
  req.transport = st.active ? st.transport : plannerCfg.transport;
  req.filters = plannerCfg.filters;
  req.bikeSafety = plannerCfg.bikeSafety;
  req.ebikeSpeedKmh = plannerCfg.ebikeSpeedKmh;
  req.customSpeedKmh = plannerCfg.customSpeedKmh;
  req.rideProfile = plannerCfg.rideProfile;
  req.hillMode = plannerCfg.hillMode;
  req.ebikeBatteryWh = plannerCfg.ebikeBatteryWh;
  req.avoidAreas = plannerCfg.avoidAreas;
  req.avoidRoads = plannerCfg.avoidRoads;
  req.pace = st.paceProfile;
  req.currentRemainingEtaSec = st.etaSec;
  const double targetBudget = (st.paceTargetSec > 60.0)
                                  ? st.paceTargetSec
                                  : (plannerCfg.tripTimeBudgetHours > 0.05 ? plannerCfg.tripTimeBudgetHours * 3600.0 : 3600.0);
  req.remainingBudgetSec = std::max(120.0, targetBudget - st.elapsedSec);
  if (host.gpsCountedLine) req.actualTrackLine = host.gpsCountedLine();
  else if (host.gpsRecordedLine) req.actualTrackLine = host.gpsRecordedLine();
  if (activePlan) {
    req.activePlan = *activePlan;
    req.activeDayIndex = dayIdx;
    req.zone = activePlan->zone;
  } else if (zoneInit && zoneSpec.valid()) {
    req.zone = zoneSpec;
  }

  std::optional<PaceAdjustResult> res;
  try {
    res = co_await host.adaptRouteForPace(std::move(req));
  } catch (...) {
    res.reset();
  }
  if (!*guard) co_return;
  paceAdjusting = false;

  if (!res || res->route.line.size() < 4) {
    planStatusMsg = t("tourNone");
    fillPlan();
    co_return;
  }

  std::string pid = st.planId;
  int dIdx = dayIdx;
  if (res->updatedPlan) {
    saveSavedPlan(*res->updatedPlan);
    previewPlan = *res->updatedPlan;
    previewDayIndex = std::clamp(dayIdx, 0, static_cast<int>(res->updatedPlan->days.size()) - 1);
    pid = res->updatedPlan->id;
  } else {
    SavedPlan ap;
    ap.id = makeLocalPlanId();
    ap.title = t("gpsNav.pace.adaptedTitle");
    ap.createdIso = nowIsoStr();
    ap.scheduledDate = todayYmd();
    ap.transport = req.transport;
    ap.kind = "tour";
    ap.start = fromSpot;
    ap.roundTrip = false;
    ap.filters = plannerCfg.filters;
    ap.bikeSafety = plannerCfg.bikeSafety;
    ap.days.push_back(res->route);
    ap.totalZoneM = res->route.metres;
    ap.coveredZoneM = res->route.fresh;
    previewPlan = ap;
    previewDayIndex = 0;
    pid = ap.id;
    dIdx = 0;
  }

  const std::string lang = host.lang();
  const int savedMin = std::max(0, static_cast<int>(std::lround(res->savedSec / 60.0)));
  planStatusMsg = t("gpsNav.pace.adjustedOk", {
      {"dist", fmtKm(res->route.metres, lang)},
      {"time", fmtDuration(res->predictedSec)},
      {"saved", static_cast<double>(savedMin)},
  });

  if (host.gpsNavState && host.gpsNavState().active && host.updateGpsNavRoute) {
    host.updateGpsNavRoute(res->route.line, pid, dIdx);
    if (host.notePaceAdjusted) host.notePaceAdjusted(res->savedSec);
  }
  showAll(toFloatLine(res->route.line));
  fillPlan();
  redraw();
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

  // 3.1.2: Quick transport switcher + live route recalculation prompt inside GPS Nav tab
  {
    El trSec = el("div", "bm-sec");
    trSec.append(el("b", "", t("planTransport.title")));
    El tRow = el("div", "bm-tour-presets");
    for (const auto& [mId, mKey] : TRANSPORTS) {
      const std::string mode = mId;
      El ch = el("button", plannerCfg.transport == mode ? "bm-chip on" : "bm-chip", t(mKey));
      ch.type("button");
      ch.onclick([this, mode] { onTransportSelected(mode); });
      tRow.append(ch);
    }
    trSec.append(tRow);
    if (transportPromptOpen) trSec.append(buildTransportPromptBanner());
    body.append(trSec);
  }

  // 3.0.6: Direct 1-tap launch into full-screen Live Map Navigator + Mid-Navigation Replan controls (e.g. More Hills)
  {
    El navActSec = el("div", "bm-sec bm-live-replan");
    El topBtns = el("div", "bm-row");
    if (st.active) {
      El mapNavBtn = el("button", "btn bm-open-nav-map-btn", "🧭 " + t("navView.openMapBtn"));
      mapNavBtn.type("button");
      mapNavBtn.onclick([this] { setNavMapView(true); });
      topBtns.append(mapNavBtn);
    } else if (tour || (previewPlan && !previewPlan->days.empty()) || !stops.empty()) {
      El prevBtn = el("button", "btn ghost bm-preview-route-btn", "👁 " + t("navView.previewEditBtn"));
      prevBtn.type("button");
      prevBtn.onclick([this] { openRoutePreview(); });
      topBtns.append(prevBtn);
    }
    if (topBtns.childElementCount() > 0 || st.active) navActSec.append(topBtns);

    navActSec.append(el("b", "", "🔄 " + t("navView.replanTitle")));
    El hRow = el("div", "bm-tour-presets");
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
      hRow.append(ch);
    }
    El chChill = el("button", (plannerCfg.rideProfile == "chill" || plannerCfg.rideProfile == "chillFirst") ? "bm-chip on" : "bm-chip",
                    "🌿 " + t("planProfile.chill"));
    chChill.type("button");
    chChill.onclick([this] {
      plannerCfg.rideProfile = (plannerCfg.rideProfile == "chill" || plannerCfg.rideProfile == "chillFirst") ? "normal" : "chill";
      savePlannerSettings(plannerCfg);
      fillPlan();
    });
    hRow.append(chChill);
    navActSec.append(hRow);

    El rActs = el("div", "bm-row");
    El rNow = el("button", "btn ghost bm-live-replan-btn",
                 paceAdjusting ? t("gpsNav.pace.adjusting") : ("🔄 " + t("navView.replanNow")));
    rNow.type("button");
    rNow.disabled(paceAdjusting || !host.adaptRouteForPace);
    rNow.onclick([this] { runLiveReplan(true, true).detach(); });
    El avRoad = el("button", "btn ghost", "🚫 " + t("avoid.roadBtn"));
    avRoad.type("button");
    avRoad.onclick([this, active = st.active] {
      mapPickPurpose = active ? "addAvoidRoadLive" : "addAvoidRoad";
      planBox.hidden(true);
      note(t("avoid.roadTapHint"));
    });
    rActs.append(rNow, avRoad);
    navActSec.append(rActs);
    body.append(navActSec);
  }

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
      {"gpsNav.presetBalanced", 1000, true, 20},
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
      double plannedSec = 0.0;
      if (tour) {
        line.assign(tour->line.begin(), tour->line.end());
        title = t("tourTitle");
        plannedSec = tour->plan.estSeconds;
      } else if (previewPlan && !previewPlan->days.empty()) {
        dayIdx = std::clamp(previewDayIndex >= 0 ? previewDayIndex : 0, 0, static_cast<int>(previewPlan->days.size()) - 1);
        line = previewPlan->days[static_cast<size_t>(dayIdx)].line;
        title = previewPlan->title + " - " + previewPlan->days[static_cast<size_t>(dayIdx)].title;
        planId = previewPlan->id;
        plannedSec = previewPlan->days[static_cast<size_t>(dayIdx)].estSeconds;
      }
      startGpsForLine(line, plannerCfg.transport, title, planId, dayIdx, plannedSec);
    });
    go.append(startBtn);
    if (host.startTestNav) {
      El testBtn = el("button", "btn ghost bm-test-nav-btn", "🧪 " + t("navView.testRouteBtn"));
      testBtn.type("button");
      testBtn.disabled(testRouteStarting);
      testBtn.onclick([this] { startTestRouteNav().detach(); });
      go.append(testBtn);
    }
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
    if (st.active && host.pauseGpsNav) {
      El pauseFoot = el("button", st.paused ? "btn bm-nav-pause-btn" : "btn ghost bm-nav-pause-btn",
                        st.paused ? ("▶ " + t("gpsNav.resumeNavBtn")) : ("⏸ " + t("gpsNav.pauseNavBtn")));
      pauseFoot.type("button");
      pauseFoot.onclick([this, paused = st.paused] {
        host.pauseGpsNav(!paused);
        fillPlan();
        redraw();
      });
      go.append(stopBtn, pauseFoot, cntFoot, homeFoot, lockNow);
    } else {
      go.append(stopBtn, cntFoot, homeFoot, lockNow);
    }
  }
}

void BigMap::refreshGpsHud() {
  if (!node) return;
  LiveNavState st{};
  const bool hasState = static_cast<bool>(host.gpsNavState);
  if (hasState) {
    st = host.gpsNavState();
    const std::string prevPerm = gpsPermState;
    if (st.hasFix) gpsPermState = "granted";
    else if (st.errorCode == 1) gpsPermState = "denied";
    if (prevPerm != gpsPermState && !planBox.hidden() && planTab == "gps") {
      fillPlan();
    }
  }
  if (rainLocked && rainHudBox) renderGpsHudInto(rainHudBox, true);
  if (navMapView) renderNavMapOverlay();
  if (!planBox.hidden() && planTab == "gps" && gpsHudBox) renderGpsHudInto(gpsHudBox, false);
  syncImuPreview();
  updateNavAccessButton();

  // Follow live GPS position, smooth heading-up rotation, and speed/turn-adaptive auto-zoom
  bool mapChanged = !lastGpsDrawInit;
  if (hasState) {
    const GpsTrackerConfig gcfg = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
    if (st.active && st.hasFix) {
      if (st.hasHeading) {
        if (!navHeadingInit) {
          navSmoothHeadingDeg = st.headingDeg;
          navHeadingInit = true;
          mapChanged = true;
        } else {
          const double diff = wrapDeg180(st.headingDeg - navSmoothHeadingDeg);
          if (std::abs(diff) > 0.25) {
            navSmoothHeadingDeg = std::fmod(navSmoothHeadingDeg + diff * 0.35 + 360.0, 360.0);
            mapChanged = true;
          }
        }
      }
      if (gcfg.followOnMap && !navFreePan) {
        if (std::hypot(cx - st.x, cz - st.z) > 0.2) {
          cx = st.x;
          cz = st.z;
          mapChanged = true;
        }
        if (navMapView && navAutoZoom) {
          double targetScale = 0.88;
          const bool nearTurn = (st.nextTurnKind != "none" && st.nextTurnKind != "straight" && st.nextTurnDistM > 1.0 && st.nextTurnDistM < 130.0);
          if (nearTurn) targetScale = 1.25;
          else if (st.speedKmh <= 12.0) targetScale = 1.12;
          else if (st.speedKmh <= 35.0) targetScale = 0.88;
          else if (st.speedKmh <= 65.0) targetScale = 0.62;
          else targetScale = 0.42;
          if (std::abs(targetScale - scale) > 0.008) {
            scale += (targetScale - scale) * 0.18;
            mapChanged = true;
          }
        }
      }
    }
    const size_t routeSz = host.gpsActiveRouteLine ? host.gpsActiveRouteLine().size() : 0;
    if (!lastGpsDrawInit || st.active != lastGpsDrawActive || st.hasFix != lastGpsDrawHasFix ||
        std::hypot(st.x - lastGpsDrawX, st.z - lastGpsDrawZ) > 0.2 ||
        std::abs(wrapDeg180(st.headingDeg - lastGpsDrawHeading)) > 0.5 ||
        std::abs(st.accuracyM - lastGpsDrawAcc) > 1.0 ||
        st.gpsPointsLogged != lastGpsDrawPts || routeSz != lastGpsDrawRouteSz) {
      mapChanged = true;
    }
    lastGpsDrawInit = true;
    lastGpsDrawActive = st.active;
    lastGpsDrawHasFix = st.hasFix;
    lastGpsDrawX = st.x;
    lastGpsDrawZ = st.z;
    lastGpsDrawHeading = st.headingDeg;
    lastGpsDrawAcc = st.accuracyM;
    lastGpsDrawPts = st.gpsPointsLogged;
    lastGpsDrawRouteSz = routeSz;
  }
  // 3.1.1 perf: Skip redundant full-map redraws when stationary or behind an opaque full-screen panel.
  const bool coveredOpaque = planExpanded && planBox && !planBox.hidden() && !plannerCfg.panelTransparent &&
                             !zoneSelectMode && !zoneDrawMode && !navMapView && !routePreviewOpen;
  if (mapChanged && !coveredOpaque) redraw();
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

  // 0. 3.1.3: Map Theme (Day/Night), Language Picker, & 2.5D Tilt Angle right in Navigator Settings
  El secMapLang = el("div", "bm-sec bm-map-lang-sec");
  secMapLang.append(el("b", "", t("planSettings.mapAndLang")));
  {
    const bool isLight = (prefs.style == "light");
    El themeRow = el("div", "bm-tour-presets");
    El dayBtn = el("button", isLight ? "bm-chip bm-settings-day-btn on" : "bm-chip bm-settings-day-btn", "☀ " + t("navView.dayTheme"));
    dayBtn.type("button");
    dayBtn.setAttribute("aria-pressed", isLight ? "true" : "false");
    dayBtn.onclick([this] { setStyle("light"); });
    El nightBtn = el("button", !isLight ? "bm-chip bm-settings-night-btn on" : "bm-chip bm-settings-night-btn", "🌙 " + t("navView.nightTheme"));
    nightBtn.type("button");
    nightBtn.setAttribute("aria-pressed", !isLight ? "true" : "false");
    nightBtn.onclick([this] { setStyle("dark"); });
    themeRow.append(dayBtn, nightBtn);
    secMapLang.append(themeRow);
  }
  {
    El lf = el("label", "bm-field");
    lf.append(el("span", "", t("language")));
    El sel = el("select", "bm-nav-lang-select");
    sel.setAttribute("aria-label", t("language"));
    const std::string curLang = host.lang();
    for (const LangInfo& l : LANGS) {
      El op = el("option", "", l.name);
      op.value(l.code);
      op.lang(l.code);
      if (curLang == l.code) op.set("selected", true);
      sel.append(op);
    }
    sel.onchange([this, sel] {
      const std::string nextLang = sel.value();
      if (nextLang.empty()) return;
      if (host.setLang) host.setLang(nextLang);
      // Immediately re-label the open map controls, tabs, and overlays in the newly selected language!
      if (layersThemeBtn) {
        const bool isLight = (prefs.style == "light");
        layersThemeBtn.textContent(isLight ? ("🌙 " + t("navView.nightTheme")) : ("☀ " + t("navView.dayTheme")));
      }
      updateNavAccessButton();
      updateCompassButton();
      if (navMapView) renderNavMapOverlay();
      fillPlan();
      redraw();
    });
    lf.append(sel);
    secMapLang.append(lf);
  }
  {
    El f = el("label", "bm-field");
    const int curDeg = tiltToDegrees(navTiltMax);
    El valLbl = el("b", "", std::to_string(curDeg) + "°");
    El r = el("input", "bm-tilt-slider");
    r.type("range");
    r.set("min", "15");
    r.set("max", "60");
    r.set("step", "3");
    r.value(std::to_string(curDeg));
    r.on("input", [this, valLbl, r](dom::Event&) {
      const double deg = std::clamp(jsNumber(r.value()), 15.0, 60.0);
      valLbl.textContent(std::to_string(static_cast<int>(std::lround(deg))) + "°");
      navTiltMax = std::clamp(deg / 60.0, 0.25, 1.0);
      if (navTilt > 0.04 || navMapView) {
        adjustTiltAngle(navTiltMax - navTilt);
      }
    });
    f.append(el("span", "", t("planSettings.tiltAngle")), r, valLbl);
    secMapLang.append(f);
  }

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
  addGpsToggle(&GpsTrackerConfig::paceAlerts, t("gpsNav.pace.alertsToggle"));
  addGpsToggle(&GpsTrackerConfig::autoPaceAdjust, t("gpsNav.pace.autoAdjustToggle"));
  {
    El l = el("label", "bm-check");
    El cb = el("input");
    cb.type("checkbox");
    cb.checked(plannerCfg.exactMapPin);
    cb.onchange([this, cb] {
      plannerCfg.exactMapPin = cb.checked();
      savePlannerSettings(plannerCfg);
    });
    l.append(cb, el("span", "", t("gpsNav.exactMapPin")));
    secGps.append(l);
  }
  {
    El l = el("label", "bm-check");
    El cb = el("input");
    cb.type("checkbox");
    cb.checked(plannerCfg.autoRecalcOnTransportChange);
    cb.onchange([this, cb] {
      plannerCfg.autoRecalcOnTransportChange = cb.checked();
      savePlannerSettings(plannerCfg);
    });
    l.append(cb, el("span", "", t("gpsNav.autoRecalcTransport")));
    secGps.append(l);
  }
  addSlider(secGps, t("gpsNav.pace.thresholdMin"), gcfg.paceBehindThresholdMin, 2, 20, 1, [this, saveGps](double v) {
    GpsTrackerConfig next = host.gpsConfig ? host.gpsConfig() : loadGpsConfig();
    next.paceBehindThresholdMin = std::clamp(v, 2.0, 20.0);
    saveGps(next);
  });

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
      if (plannerCfg.exactMapPin || sp.kind.empty()) {
        sp.x = hit.x;
        sp.z = hit.z;
        if (sp.kind.empty()) sp.kind = "street";
        sp.rough = true;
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
  El colA = el("div");
  colA.style("display", "grid");
  colA.style("gap", "8px");
  colA.append(secMapLang, secBike);
  El colB = el("div");
  colB.style("display", "grid");
  colB.style("gap", "8px");
  colB.append(secGps, secSync);
  cols.append(colA, colB);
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
  const double now = plat::nowMs();
  const bool forceNow = (zoneDrag == 0) || (now - lastZoneBarAnalyzeMs >= 180.0);
  if (forceNow) lastZoneBarAnalyzeMs = now;
  const ZoneRoadStats st = (forceNow || !cachedZoneStats) ? getCachedZoneStats(false) : *cachedZoneStats;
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
  const double lx = px - r.left;
  const double ly = py - r.top;
  if (zoneSpec.kind == "circle") {
    const auto [scx, scy] = worldToScreen(zoneSpec.cx, zoneSpec.cz, r.width, r.height);
    const double radPx = zoneSpec.radiusM * activeEffScale();
    const double d = std::hypot(lx - scx, ly - scy);
    if (std::abs(d - radPx) <= 22.0) return 6;  // drag radius rim
    if (d <= radPx) return 5;                   // drag circle center
    return 0;
  }
  const std::array<std::pair<double, double>, 4> corners = {{
      worldToScreen(zoneSpec.minX, zoneSpec.minZ, r.width, r.height),
      worldToScreen(zoneSpec.maxX, zoneSpec.minZ, r.width, r.height),
      worldToScreen(zoneSpec.minX, zoneSpec.maxZ, r.width, r.height),
      worldToScreen(zoneSpec.maxX, zoneSpec.maxZ, r.width, r.height),
  }};
  for (int i = 0; i < 4; ++i) {
    if (std::hypot(lx - corners[static_cast<size_t>(i)].first, ly - corners[static_cast<size_t>(i)].second) <= 24.0) {
      return i + 1;
    }
  }
  const auto [wx, wz] = screenToWorld(lx, ly, r.width, r.height);
  if (wx >= zoneSpec.minX && wx <= zoneSpec.maxX && wz >= zoneSpec.minZ && wz <= zoneSpec.maxZ) return 5;
  return 0;
}

void BigMap::drawZoneOverlay(const Ctx2D& g, double W, double H, double s) {
  if (!zoneInit) return;
  const bool showZone = zoneSelectMode || (!planBox.hidden() && planTab == "zone");
  if (!showZone) return;
  const auto pt = [this, W, H](double x, double z) { return worldToScreen(x, z, W, H); };
  g.save();
  if (zoneSpec.kind == "circle") {
    const auto [rx, ry] = pt(zoneSpec.cx, zoneSpec.cz);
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
        const auto [px, py] = pt(poly.outer[i], poly.outer[i + 1]);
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
          const auto [px, py] = pt(hole[i], hole[i + 1]);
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
    const auto [rx, ry] = pt(zoneSpec.cx, zoneSpec.cz);
    g.fillStyle("#ffffff");
    g.strokeStyle("#0a1929");
    g.lineWidth(2);
    g.beginPath();
    g.arc(rx, ry, 5, 0, M_PI * 2);
    g.fill();
    g.stroke();
  } else {
    const auto p00 = pt(zoneSpec.minX, zoneSpec.minZ);
    const auto p10 = pt(zoneSpec.maxX, zoneSpec.minZ);
    const auto p11 = pt(zoneSpec.maxX, zoneSpec.maxZ);
    const auto p01 = pt(zoneSpec.minX, zoneSpec.maxZ);
    g.beginPath();
    g.moveTo(p00.first, p00.second);
    g.lineTo(p10.first, p10.second);
    g.lineTo(p11.first, p11.second);
    g.lineTo(p01.first, p01.second);
    g.closePath();
    g.fillStyle("rgba(46, 230, 107, 0.14)");
    g.fill();
    g.strokeStyle("#2ee66b");
    g.lineWidth(2.5);
    g.setLineDash({10, 6});
    g.stroke();
    g.setLineDash({});
    for (const auto& [hx, hy] : std::array<std::pair<double, double>, 4>{{p00, p10, p01, p11}}) {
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
  const auto pt = [this, W, H](double x, double z) { return worldToScreen(x, z, W, H); };
  const double rotRad = activeMapRotationRad();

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
          const auto [x0, y0] = pt(segs[i], segs[i + 1]);
          const auto [x1, y1] = pt(segs[i + 2], segs[i + 3]);
          g.moveTo(x0, y0);
          g.lineTo(x1, y1);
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
      const auto [px, py] = pt(lassoPoints[i], lassoPoints[i + 1]);
      if (i == 0) g.moveTo(px, py);
      else g.lineTo(px, py);
    }
    g.closePath();
    g.fill();
    g.stroke();
    g.setLineDash({});
    g.restore();
  }

  // 0c. 3.0.5 / 3.0.6: User-blacklisted avoid areas (red circles) and specific avoid roads (bold red dashed line)
  if (!plannerCfg.avoidAreas.empty() || !plannerCfg.avoidRoads.empty()) {
    g.save();
    for (const AvoidRoad& ar : plannerCfg.avoidRoads) {
      const auto [ax, ay] = pt(ar.x, ar.z);
      if (std::hypot(ar.x1 - ar.x0, ar.z1 - ar.z0) > 1.0) {
        const auto [p0x, p0y] = pt(ar.x0, ar.z0);
        const auto [p1x, p1y] = pt(ar.x1, ar.z1);
        g.strokeStyle("#ff3b30");
        g.lineWidth(5.5);
        g.lineCap("round");
        g.setLineDash({8, 5});
        g.beginPath();
        g.moveTo(p0x, p0y);
        g.lineTo(p1x, p1y);
        g.stroke();
        g.setLineDash({});
      }
      g.fillStyle("rgba(255, 59, 48, 0.90)");
      g.strokeStyle("#ffffff");
      g.lineWidth(1.8);
      g.beginPath();
      g.arc(ax, ay, 7.5, 0, M_PI * 2);
      g.fill();
      g.stroke();
      g.beginPath();
      g.moveTo(ax - 4.0, ay - 4.0);
      g.lineTo(ax + 4.0, ay + 4.0);
      g.stroke();
    }
    for (const AvoidSpot& sp : plannerCfg.avoidAreas) {
      const auto [ax, ay] = pt(sp.x, sp.z);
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

  // 3.1.8: Shared crisp 2D canvas U-turn turnaround symbol (amber circular badge with 180-deg horseshoe arrow)
  const auto drawUturnSymbol = [&](double wx, double wz, double dirX, double dirZ, double radius) {
    const auto [ux, uy] = pt(wx, wz);
    if (ux < -20.0 || ux > W + 20.0 || uy < -20.0 || uy > H + 20.0) return;
    const auto [ax, ay] = pt(wx + dirX * 10.0, wz + dirZ * 10.0);
    const double ang = std::atan2(ay - uy, ax - ux) + M_PI * 0.5;
    const double sc = radius / 10.0;
    g.save();
    g.translate(ux, uy);
    g.fillStyle("#f59e0b");
    g.strokeStyle("#080e18");
    g.lineWidth(2.4 * sc);
    g.beginPath();
    g.arc(0, 0, radius, 0, M_PI * 2);
    g.fill();
    g.stroke();
    g.rotate(ang);
    g.strokeStyle("#081018");
    g.lineWidth(2.1 * sc);
    g.lineCap("round");
    g.lineJoin("round");
    g.beginPath();
    g.moveTo(-2.7 * sc, 4.6 * sc);
    g.lineTo(-2.7 * sc, -1.1 * sc);
    g.arc(0.0, -1.1 * sc, 2.7 * sc, M_PI, 0.0, false);
    g.lineTo(2.7 * sc, 3.6 * sc);
    g.stroke();
    g.beginPath();
    g.moveTo(0.4 * sc, 1.7 * sc);
    g.lineTo(2.7 * sc, 4.6 * sc);
    g.lineTo(5.0 * sc, 1.7 * sc);
    g.stroke();
    g.restore();
  };

  // 0d. 3.0.6: Highlight active GPS navigation route prominently so the rider always sees where to go
  if (host.gpsActiveRouteLine && host.gpsNavState && host.gpsNavState().active) {
    const std::vector<double> navLine = host.gpsActiveRouteLine();
    if (navLine.size() >= 4) {
      g.save();
      g.lineCap("round");
      g.lineJoin("round");
      // Crisp dark-blue outer casing + bright Google-Maps cyan-blue navigator ribbon on top
      g.strokeStyle("rgba(10, 62, 130, 0.88)");
      g.lineWidth(navMapView ? 10.5 : 8.5);
      g.beginPath();
      for (size_t i = 0; i + 1 < navLine.size(); i += 2) {
        const auto [px, py] = pt(navLine[i], navLine[i + 1]);
        if (i == 0) g.moveTo(px, py);
        else g.lineTo(px, py);
      }
      g.stroke();
      g.strokeStyle("#1aa3ff");
      g.lineWidth(navMapView ? 6.5 : 5.2);
      g.stroke();
      // 3.1.8: U-turn turnaround markers along active GPS navigation route
      for (const TurnaroundPoint& tp : extractRouteTurnarounds(navLine)) {
        drawUturnSymbol(tp.x, tp.z, tp.dirX, tp.dirZ, 10.5);
      }
      // 3.0.7: Crisp exact destination pin at the end of the active navigation route
      const auto [dx, dy] = pt(navLine[navLine.size() - 2], navLine.back());
      g.fillStyle("#ff453a");
      g.strokeStyle("#ffffff");
      g.lineWidth(2.2);
      g.beginPath();
      g.arc(dx, dy - 12.0, 7.5, M_PI, 0);
      g.lineTo(dx, dy);
      g.closePath();
      g.fill();
      g.stroke();
      g.fillStyle("#ffffff");
      g.beginPath();
      g.arc(dx, dy - 12.0, 2.7, 0, M_PI * 2);
      g.fill();
      g.restore();
    }
  }

  // 1. Multi-day / City 50 km preview lines: bright unique colors + metro-map parallel separation + Solo focus + U-turns!
  if (batchLinesHidden) {
    lastRouteBadges.clear();
  } else {
    computeRouteBadgeAnchors(W, H);
  }
  if (previewPlan && !previewPlan->days.empty() && !batchLinesHidden) {
    ensureBatchCache();
    const bool fastInteractive = mapGestureActive;
    const std::vector<std::vector<float>>& screenLines = getBatchScreenLines(W, H, fastInteractive);
    const size_t nBatchDays = previewPlan->days.size();
    const bool lightGestureCasing = fastInteractive && previewDayIndex < 0 && nBatchDays >= 6;
    g.save();
    g.lineCap("round");
    g.lineJoin("round");
    // Draw dimmed non-selected routes first (hidden in Solo mode!), then vivid selected/all routes ON TOP!
    for (int pass = 0; pass < 2; ++pass) {
      for (size_t di = 0; di < nBatchDays; ++di) {
        if (di >= screenLines.size() || screenLines[di].size() < 4) continue;
        const bool sel = (previewDayIndex < 0 || previewDayIndex == static_cast<int>(di));
        if (!sel && batchSoloMode) continue;
        if ((pass == 0) == sel) continue;
        const bool singleSel = (previewDayIndex == static_cast<int>(di));
        const std::string col = routeBatchColorHex(di);
        const std::vector<float>& spts = screenLines[di];
        g.beginPath();
        bool penDown = false;
        for (size_t i = 0; i + 1 < spts.size(); i += 2) {
          const float sx = spts[i], sy = spts[i + 1];
          if (!std::isfinite(sx) || !std::isfinite(sy)) {
            penDown = false;
            continue;
          }
          if (!penDown) {
            g.moveTo(sx, sy);
            penDown = true;
          } else {
            g.lineTo(sx, sy);
          }
        }
        if (sel && !lightGestureCasing) {
          // Dark high-contrast casing so vivid colors remain unmistakable over light, dark, and satellite maps
          g.strokeStyle("rgba(8, 14, 24, 0.90)");
          g.globalAlpha(0.94);
          g.lineWidth(singleSel ? 10.2 : (nBatchDays >= 10 ? 6.8 : 7.8));
          g.stroke();
        }
        // Vivid unique route core (soft thin background ribbon when unfocused)
        g.strokeStyle(col);
        g.globalAlpha(sel ? 0.98 : 0.22);
        g.lineWidth(singleSel ? 6.2 : (sel ? (nBatchDays >= 10 ? 4.2 : 4.6) : 2.2));
        g.stroke();
        if (singleSel) {
          g.strokeStyle("rgba(255, 255, 255, 0.62)");
          g.globalAlpha(0.75);
          g.lineWidth(1.6);
          g.stroke();
          // Periodic crisp direction chevrons along the focused route
          g.strokeStyle("#ffffff");
          g.globalAlpha(0.94);
          g.lineWidth(2.0);
          const size_t nPts = spts.size() / 2;
          double accum = 40.0;
          int emitted = 0;
          for (size_t i = 0; i + 1 < nPts && emitted < 32; ++i) {
            const double x0 = spts[i * 2], y0 = spts[i * 2 + 1];
            const double x1 = spts[(i + 1) * 2], y1 = spts[(i + 1) * 2 + 1];
            if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) continue;
            const double dx = x1 - x0, dy = y1 - y0;
            const double seg = std::hypot(dx, dy);
            if (seg < 2.0) continue;
            accum += seg;
            if (accum < 92.0) continue;
            accum = 0.0;
            const double mx = 0.5 * (x0 + x1), my = 0.5 * (y0 + y1);
            if (mx < 16.0 || mx > W - 16.0 || my < 16.0 || my > H - 16.0) continue;
            const double ux = dx / seg, uy = dy / seg;
            const double nx = -uy, ny = ux;
            g.beginPath();
            g.moveTo(mx - ux * 3.8 + nx * 3.8, my - uy * 3.8 + ny * 3.8);
            g.lineTo(mx + ux * 3.2, my + uy * 3.2);
            g.lineTo(mx - ux * 3.8 - nx * 3.8, my - uy * 3.8 - ny * 3.8);
            g.stroke();
            emitted++;
          }
          // Periodic elapsed-minute timecode pills ("0m", "1m", "2m", ...) along the focused City 50 km route ribbon
          const DayPlan& dp = previewPlan->days[di];
          const double fbKmh = previewPlan->transport == "ebike" ? std::clamp(plannerCfg.ebikeSpeedKmh, 15.0, 45.0)
                             : previewPlan->transport == "bicycle" ? 18.0
                             : previewPlan->transport == "foot" ? 5.0
                             : previewPlan->transport == "bus" ? 30.0
                             : previewPlan->transport == "tram" ? 24.0 : 45.0;
          const std::vector<RouteTimecode> tcs =
              extractCachedRouteTimecodes(di, dp.estSeconds, fbKmh, W, H, previewPlan->roundTrip);
          if (!tcs.empty()) {
            g.save();
            g.font("800 10px system-ui, sans-serif");
            g.textAlign("center");
            g.textBaseline("middle");
            g.globalAlpha(0.96);
            for (const RouteTimecode& tc : tcs) {
              const std::string lbl = formatRouteTimecode(tc.minute);
              const double pillH = 16.0;
              const double pillR = pillH * 0.5;
              const double pillW = std::max(24.0, static_cast<double>(lbl.size()) * 6.4 + 12.0);
              const double xL = tc.sx - pillW * 0.5 + pillR;
              const double xR = tc.sx + pillW * 0.5 - pillR;
              g.beginPath();
              g.arc(xL, tc.sy, pillR, M_PI * 0.5, M_PI * 1.5);
              g.arc(xR, tc.sy, pillR, -M_PI * 0.5, M_PI * 0.5);
              g.closePath();
              g.fillStyle(tc.isStart ? "rgba(12, 42, 28, 0.94)" : "rgba(10, 18, 30, 0.92)");
              g.fill();
              g.strokeStyle(tc.isStart ? "#2ee66b" : col);
              g.lineWidth(1.8);
              g.stroke();
              g.fillStyle(tc.isStart ? "#8cffba" : "#ffffff");
              g.fillText(lbl, tc.sx, tc.sy + 0.5);
            }
            g.restore();
          }
        }
      }
    }
    // 3.1.8 / 3.3.3: Cached U-turn turnaround markers at cul-de-sac tips (0 ms extraction + viewport culling)
    for (size_t di = 0; di < nBatchDays && di < batchDayCache.size(); ++di) {
      const bool singleSel = (previewDayIndex == static_cast<int>(di));
      const bool showAllUturns = (previewDayIndex < 0 && !fastInteractive && (nBatchDays <= 3 || s >= 0.14));
      if (!singleSel && !showAllUturns) continue;
      if (di < screenLines.size() && screenLines[di].empty()) continue;
      for (const TurnaroundPoint& tp : batchDayCache[di].turnarounds) {
        drawUturnSymbol(tp.x, tp.z, tp.dirX, tp.dirZ, singleSel ? 10.5 : 8.5);
      }
    }
    // Numbered circular route badges (#1, #2, #3...) placed directly on each loop
    g.textAlign("center");
    g.textBaseline("middle");
    for (const RouteBadgeAnchor& ba : lastRouteBadges) {
      const size_t di = static_cast<size_t>(ba.dayIndex);
      const bool sel = (previewDayIndex < 0 || previewDayIndex == ba.dayIndex);
      if (!sel && batchSoloMode) continue;
      float rr = 0, gg = 0, bb = 0;
      routeBatchColorRgb(di, rr, gg, bb);
      const float lum = 0.299f * rr + 0.587f * gg + 0.114f * bb;
      g.globalAlpha(sel ? 1.0 : 0.36);
      g.fillStyle(routeBatchColorHex(di));
      g.strokeStyle("#080e18");
      g.lineWidth(sel ? 2.6 : 1.6);
      g.beginPath();
      g.arc(ba.x, ba.y, sel ? 11.0 : 8.0, 0, M_PI * 2);
      g.fill();
      g.stroke();
      if (sel) {
        g.fillStyle(lum > 0.58f ? "#081018" : "#ffffff");
        g.font("800 11px system-ui, sans-serif");
        g.fillText(std::to_string(ba.dayIndex + 1), ba.x, ba.y + 0.5);
      }
    }
    // 3.1.4: Draw shared start/finish depot marker (S) when all loops depart from & return to one point
    if (previewPlan->roundTrip) {
      const auto [sx, sy] = pt(previewPlan->start.x, previewPlan->start.z);
      g.globalAlpha(1.0);
      g.fillStyle("#2ee66b");
      g.strokeStyle("#0a1929");
      g.lineWidth(2.8);
      g.beginPath();
      g.arc(sx, sy, 10.5, 0, M_PI * 2);
      g.fill();
      g.stroke();
      g.fillStyle("#0a1929");
      g.font("800 11px system-ui, sans-serif");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillText("S", sx, sy + 0.5);
    }
    g.restore();
  }

  // 3.1.3: High-contrast trail renderer for counted (emerald/teal) vs excluded (orange-red dashed + periodic ⊘ markers!)
  bool anyExcludedDrawn = false;
  const auto drawCountedRibbon = [&](const auto& line, const char* color, double width, double alpha) {
    if (line.size() < 4) return;
    g.save();
    g.lineCap("round");
    g.lineJoin("round");
    g.globalAlpha(alpha);
    // Dark outline casing for crisp legibility over both daylight & satellite imagery
    g.strokeStyle("rgba(6, 24, 18, 0.82)");
    g.lineWidth(width + 2.8);
    g.beginPath();
    bool penDown = false;
    for (size_t i = 0; i + 1 < line.size(); i += 2) {
      if (!std::isfinite(line[i]) || !std::isfinite(line[i + 1])) {
        penDown = false;
        continue;
      }
      const auto [px, py] = pt(static_cast<double>(line[i]), static_cast<double>(line[i + 1]));
      if (!penDown) {
        g.moveTo(px, py);
        penDown = true;
      } else {
        g.lineTo(px, py);
      }
    }
    g.stroke();
    g.strokeStyle(color);
    g.lineWidth(width);
    g.stroke();
    g.restore();
  };

  const auto drawExcludedRibbon = [&](const auto& line) {
    if (line.size() < 4) return;
    anyExcludedDrawn = true;
    g.save();
    g.lineCap("round");
    g.lineJoin("round");
    // 1) Solid dark casing + 2) vivid orange-red dashed core so excluded tracks unmistakably stand out from unique routes
    g.strokeStyle("rgba(15, 23, 42, 0.90)");
    g.lineWidth(7.6);
    g.setLineDash({11, 8});
    g.beginPath();
    bool penDown = false;
    std::vector<std::pair<double, double>> markers;
    double accumPx = 45.0;
    double lastPx = 0.0, lastPy = 0.0;
    for (size_t i = 0; i + 1 < line.size(); i += 2) {
      if (!std::isfinite(line[i]) || !std::isfinite(line[i + 1])) {
        penDown = false;
        continue;
      }
      const auto [px, py] = pt(static_cast<double>(line[i]), static_cast<double>(line[i + 1]));
      if (!penDown) {
        g.moveTo(px, py);
        penDown = true;
        lastPx = px;
        lastPy = py;
      } else {
        g.lineTo(px, py);
        const double seg = std::hypot(px - lastPx, py - lastPy);
        accumPx += seg;
        if (accumPx >= 92.0 && px >= 12.0 && px <= W - 12.0 && py >= 12.0 && py <= H - 12.0 && markers.size() < 28) {
          markers.push_back({px, py});
          accumPx = 0.0;
        }
        lastPx = px;
        lastPy = py;
      }
    }
    g.stroke();
    g.strokeStyle("#ff6b35");
    g.lineWidth(4.5);
    g.stroke();
    g.setLineDash({});
    // 3) Crisp circular ⊘ exclusion badges along the path
    for (const auto& [mx, my] : markers) {
      g.fillStyle("#ff6b35");
      g.strokeStyle("#0f172a");
      g.lineWidth(1.8);
      g.beginPath();
      g.arc(mx, my, 6.8, 0, M_PI * 2);
      g.fill();
      g.stroke();
      g.strokeStyle("#ffffff");
      g.lineWidth(1.8);
      g.beginPath();
      g.arc(mx, my, 4.0, 0, M_PI * 2);
      g.moveTo(mx - 2.8, my - 2.8);
      g.lineTo(mx + 2.8, my + 2.8);
      g.stroke();
    }
    g.restore();
  };

  // 2. Previewed recorded GPS track from Saved tab (counted segments in emerald green, excluded segments in orange-red ⊘)
  if (previewGpsUncountedLine && previewGpsUncountedLine->size() >= 4) {
    drawExcludedRibbon(*previewGpsUncountedLine);
  }
  if (previewGpsLine && previewGpsLine->size() >= 4) {
    drawCountedRibbon(*previewGpsLine, "#2ee66b", 4.5, 0.94);
  }

  // 3. Live real-world GPS breadcrumb trail (counted in bright teal, excluded in high-contrast orange-red dashed + ⊘)
  if (host.gpsCountedLine || host.gpsUncountedLine) {
    if (host.gpsUncountedLine) drawExcludedRibbon(host.gpsUncountedLine());
    if (host.gpsCountedLine) drawCountedRibbon(host.gpsCountedLine(), "#00f0a8", 4.2, 0.94);
  } else if (host.gpsRecordedLine) {
    drawCountedRibbon(host.gpsRecordedLine(), "#00f0a8", 4.2, 0.94);
  }
  if (anyExcludedDrawn) {
    const std::string leg = "⊘ " + t("saved.legendExcluded");
    g.save();
    g.font("700 11.5px system-ui, sans-serif");
    const double padX = 10.0;
    const double pillW = std::max(96.0, static_cast<double>(leg.size()) * 6.8 + padX * 2.0);
    const double lx = 12.0;
    const double ly = navMapView ? 92.0 : 58.0;
    g.fillStyle("rgba(15, 23, 42, 0.88)");
    g.strokeStyle("#ff6b35");
    g.lineWidth(1.5);
    g.beginPath();
    g.roundRect(lx, ly, pillW, 24.0, 12.0);
    g.fill();
    g.stroke();
    g.fillStyle("#ffd6c2");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillText(leg, lx + pillW * 0.5, ly + 12.5);
    g.restore();
  }
  if (host.gpsNavState) {
    const LiveNavState st = host.gpsNavState();
    if (st.active && st.hasFix) {
      const auto [gx, gy] = pt(st.x, st.z);
      g.save();
      if (st.accuracyM > 1.0) {
        g.fillStyle("rgba(29, 155, 240, 0.16)");
        g.strokeStyle("rgba(56, 182, 255, 0.52)");
        g.lineWidth(1.5);
        g.beginPath();
        g.arc(gx, gy, std::clamp(st.accuracyM * s, 10.0, 140.0), 0, M_PI * 2);
        g.fill();
        g.stroke();
      }
      const double chevAngle = st.hasHeading ? (st.headingDeg * (M_PI / 180.0) - rotRad) : 0.0;
      if (st.hasHeading) {
        const double coneRad = chevAngle - M_PI * 0.5;
        g.fillStyle("rgba(29, 155, 240, 0.36)");
        g.beginPath();
        g.moveTo(gx, gy);
        g.arc(gx, gy, 34.0, coneRad - 0.42, coneRad + 0.42);
        g.closePath();
        g.fill();
      }
      // Crisp Google-Maps-style directional navigation chevron inside a bright white puck
      g.translate(gx, gy);
      g.fillStyle("rgba(0, 0, 0, 0.30)");
      g.beginPath();
      g.arc(0, 2.5, 14.5, 0, M_PI * 2);
      g.fill();
      g.fillStyle("#ffffff");
      g.strokeStyle("rgba(10, 62, 130, 0.55)");
      g.lineWidth(1.5);
      g.beginPath();
      g.arc(0, 0, 14.0, 0, M_PI * 2);
      g.fill();
      g.stroke();
      g.rotate(chevAngle);
      g.fillStyle("#1a73e8");
      g.beginPath();
      g.moveTo(0, -10.5);
      g.lineTo(8.2, 8.0);
      g.lineTo(0, 4.2);
      g.lineTo(-8.2, 8.0);
      g.closePath();
      g.fill();
      g.restore();
    }
  }
  // 4. Saved Home marker pin on the map
  if (plannerCfg.home.hasHome) {
    const auto [hx, hy] = pt(plannerCfg.home.spot.x, plannerCfg.home.spot.z);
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
  syncImuPreview();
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
