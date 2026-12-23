// SPDX-License-Identifier: AGPL-3.0-only
#include "game/gpstracker.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <limits>

#include "platform/plat.h"

namespace fs {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEarthR = 6371000.0;
constexpr size_t kMaxRamImuSamples = 60000;
constexpr size_t kMaxStoredImuSamples = 400;
constexpr size_t kMaxStoredTracks = 30;

std::string nowIsoUtc() {
  const double ms = plat::dateMs();
  const std::time_t secs = static_cast<std::time_t>(ms / 1000.0);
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

std::string makeTrackId() {
  static int seq = 0;
  const long long ms = static_cast<long long>(plat::dateMs());
  char buf[48];
  std::snprintf(buf, sizeof(buf), "gps_%lld_%d", ms, ++seq);
  return buf;
}

double wrapDeg180(double d) {
  while (d > 180.0) d -= 360.0;
  while (d < -180.0) d += 360.0;
  return d;
}

double transportSpeedMs(const std::string& transport) {
  if (transport == "foot") return 1.35;
  if (transport == "bicycle") return 5.0;
  if (transport == "ebike") return 7.8;
  if (transport == "tram") return 7.5;
  if (transport == "bus") return 8.0;
  if (transport == "motorcycle") return 13.0;
  return 11.5;
}

std::string turnArrowFor(const std::string& kind) {
  if (kind == "arrive") return "🏁";
  if (kind == "slight_left") return "↖";
  if (kind == "left") return "←";
  if (kind == "sharp_left") return "↙";
  if (kind == "slight_right") return "↗";
  if (kind == "right") return "→";
  if (kind == "sharp_right") return "↘";
  if (kind == "u_turn") return "↺";
  return "↑";
}

double jnum(const Json& j, const char* k, double def = 0) {
  if (!j.isObject() || !j.has(k)) return def;
  const Json& v = j.at(k);
  return (v.isNumber() && std::isfinite(v.number)) ? v.number : def;
}

bool jbool(const Json& j, const char* k, bool def = false) {
  if (!j.isObject() || !j.has(k)) return def;
  const Json& v = j.at(k);
  return v.isBool() ? v.boolean : def;
}

std::string jstr(const Json& j, const char* k, const std::string& def = "") {
  if (!j.isObject() || !j.has(k)) return def;
  const Json& v = j.at(k);
  return v.isString() ? v.str : def;
}

}  // namespace

double RealWorldNavigator::haversineM(double lat1, double lon1, double lat2, double lon2) {
  const double dLat = (lat2 - lat1) * kPi / 180.0;
  const double dLon = (lon2 - lon1) * kPi / 180.0;
  const double a = std::sin(dLat * 0.5) * std::sin(dLat * 0.5) +
                   std::cos(lat1 * kPi / 180.0) * std::cos(lat2 * kPi / 180.0) *
                   std::sin(dLon * 0.5) * std::sin(dLon * 0.5);
  return 2.0 * kEarthR * std::atan2(std::sqrt(a), std::sqrt(std::max(0.0, 1.0 - a)));
}

double RealWorldNavigator::bearingDeg(double lat1, double lon1, double lat2, double lon2) {
  const double p1 = lat1 * kPi / 180.0;
  const double p2 = lat2 * kPi / 180.0;
  const double dl = (lon2 - lon1) * kPi / 180.0;
  const double y = std::sin(dl) * std::cos(p2);
  const double x = std::cos(p1) * std::sin(p2) - std::sin(p1) * std::cos(p2) * std::cos(dl);
  double deg = std::atan2(y, x) * 180.0 / kPi;
  if (deg < 0) deg += 360.0;
  return deg;
}

RealWorldNavigator::~RealWorldNavigator() {
  *alive_ = false;
  if (state_.active) plat::setKeepScreenOn(false);
  stopSensors();
}

bool RealWorldNavigator::start(
    const GpsTrackerConfig& config,
    const std::vector<double>& routeLine,
    const std::string& transport,
    const std::string& title,
    const std::string& planId,
    int dayIndex,
    LiveNavCallbacks callbacks) {
  stopSensors();
  cfg_ = config;
  cb_ = std::move(callbacks);
  worldLine_.clear();
  countedWorldLine_.clear();
  uncountedWorldLine_.clear();
  hasLatestImu_ = false;
  pollInFlight_ = false;
  pollAccumMs_ = 0;
  uiNotifyAccum_ = 0;
  lastFixMs_ = 0;
  lastRecalcTriggerMs_ = 0;
  lastSpokenDistBucket_ = -1;
  lastSpokenTurn_.clear();
  arrivedSpoken_ = false;
  lowSpeedSec_ = 0;
  lastReturnAlertSpokenMs_ = 0;

  state_ = LiveNavState{};
  state_.active = true;
  state_.recording = true;
  state_.countingUnique = cfg_.countForUnique;
  state_.hasHomeTarget = hasHomeTarget_;
  state_.timeBudgetSec = std::max(0.0, cfg_.tripTimeBudgetSec);
  state_.timeBudgetLeftSec = state_.timeBudgetSec;
  state_.planId = planId;
  state_.dayIndex = dayIndex;
  state_.transport = transport.empty() ? "car" : transport;

  rec_ = GpsTrackRecord{};
  rec_.id = makeTrackId();
  rec_.title = title.empty() ? ("GPS Track " + nowIsoUtc().substr(0, 16)) : title;
  rec_.startIso = nowIsoUtc();
  rec_.transport = state_.transport;
  rec_.planId = planId;
  rec_.dayIndex = dayIndex;
  rec_.countForUnique = cfg_.countForUnique;

  updateActiveRoute(routeLine, planId, dayIndex);
  if (cfg_.keepScreenOn) plat::setKeepScreenOn(true);
  startSensors();
  if (cb_.onUpdate) cb_.onUpdate(state_);
  return true;
}

std::optional<GpsTrackRecord> RealWorldNavigator::stop(bool save) {
  if (!state_.active) return std::nullopt;
  stopSensors();
  plat::setKeepScreenOn(false);
  state_.active = false;
  state_.recording = false;
  state_.autoPaused = false;
  state_.returnHomeAlert = false;

  rec_.endIso = nowIsoUtc();
  rec_.durationSec = (cfg_.autoPause && state_.movingSec > 1.0) ? state_.movingSec : state_.elapsedSec;
  rec_.distanceM = state_.distanceDoneM;
  rec_.avgSpeedMs = (rec_.durationSec > 1.0) ? (rec_.distanceM / rec_.durationSec) : 0.0;
  bool anyCounted = false;
  for (const GpxTrackPoint& pt : rec_.points) {
    if (pt.counted) {
      anyCounted = true;
      break;
    }
  }
  rec_.countForUnique = anyCounted;

  std::optional<GpsTrackRecord> result;
  if (!rec_.points.empty() || !rec_.imuLog.empty()) {
    lastFinished_ = rec_;
    result = rec_;
    if (save) saveGpsTrack(rec_);
  }
  if (cb_.onUpdate) cb_.onUpdate(state_);
  return result;
}

void RealWorldNavigator::applyConfig(const GpsTrackerConfig& config) {
  const bool needRestart =
      state_.active &&
      (cfg_.pollIntervalMs != config.pollIntervalMs ||
       std::abs(cfg_.minDistanceM - config.minDistanceM) > 1e-3 ||
       cfg_.highAccuracy != config.highAccuracy ||
       cfg_.logImu != config.logImu ||
       cfg_.imuRateHz != config.imuRateHz);
  const bool prevCount = cfg_.countForUnique;
  const bool prevWake = cfg_.keepScreenOn;
  cfg_ = config;
  state_.timeBudgetSec = std::max(0.0, cfg_.tripTimeBudgetSec);
  if (state_.active && prevCount != cfg_.countForUnique) {
    setCountingUnique(cfg_.countForUnique);
  }
  if (state_.active && prevWake != cfg_.keepScreenOn) {
    plat::setKeepScreenOn(cfg_.keepScreenOn);
  }
  if (state_.active) updateTimeBudgetAlert();
  if (needRestart) {
    stopSensors();
    startSensors();
  }
}

int RealWorldNavigator::uncountLastSeconds(double seconds) {
  if (seconds <= 0.0 || rec_.points.empty()) return 0;
  const double latestMs = rec_.points.back().timeMs > 0.0 ? rec_.points.back().timeMs : plat::dateMs();
  const double cutoffMs = latestMs - seconds * 1000.0;
  int uncounted = 0;
  for (ptrdiff_t i = static_cast<ptrdiff_t>(rec_.points.size()) - 1; i >= 0; --i) {
    GpxTrackPoint& pt = rec_.points[static_cast<size_t>(i)];
    const double t = pt.timeMs > 0.0 ? pt.timeMs : latestMs;
    if (t < cutoffMs) break;
    if (pt.counted) {
      pt.counted = false;
      ++uncounted;
    }
  }
  if (uncounted > 0) {
    rebuildSplitWorldLines();
    if (cb_.onUpdate) cb_.onUpdate(state_);
  }
  return uncounted;
}

void RealWorldNavigator::rebuildSplitWorldLines() {
  countedWorldLine_.clear();
  uncountedWorldLine_.clear();
  if (!cb_.worldFromLatLon) return;
  const double qnan = std::numeric_limits<double>::quiet_NaN();
  bool prevCountedValid = false;
  bool prevUncountedValid = false;
  for (const GpxTrackPoint& pt : rec_.points) {
    const auto [wx, wz] = cb_.worldFromLatLon(pt.lat, pt.lon);
    if (pt.counted) {
      if (prevUncountedValid) {
        uncountedWorldLine_.push_back(qnan);
        uncountedWorldLine_.push_back(qnan);
        prevUncountedValid = false;
      }
      if (countedWorldLine_.size() < 2 || !std::isfinite(countedWorldLine_.back()) ||
          std::hypot(wx - countedWorldLine_[countedWorldLine_.size() - 2], wz - countedWorldLine_.back()) >= 0.5) {
        countedWorldLine_.push_back(wx);
        countedWorldLine_.push_back(wz);
      }
      prevCountedValid = true;
    } else {
      if (prevCountedValid) {
        countedWorldLine_.push_back(qnan);
        countedWorldLine_.push_back(qnan);
        prevCountedValid = false;
      }
      if (uncountedWorldLine_.size() < 2 || !std::isfinite(uncountedWorldLine_.back()) ||
          std::hypot(wx - uncountedWorldLine_[uncountedWorldLine_.size() - 2], wz - uncountedWorldLine_.back()) >= 0.5) {
        uncountedWorldLine_.push_back(wx);
        uncountedWorldLine_.push_back(wz);
      }
      prevUncountedValid = true;
    }
  }
}

void RealWorldNavigator::setHomeTarget(bool hasHome, double homeX, double homeZ, double cruiseSpeedKmh) {
  hasHomeTarget_ = hasHome;
  homeX_ = homeX;
  homeZ_ = homeZ;
  if (cruiseSpeedKmh >= 2.0) customCruiseKmh_ = cruiseSpeedKmh;
  state_.hasHomeTarget = hasHome;
  if (state_.active) updateTimeBudgetAlert();
}

void RealWorldNavigator::setTripTimeBudget(double budgetSec, double bufferSec) {
  cfg_.tripTimeBudgetSec = std::max(0.0, budgetSec);
  cfg_.returnBufferSec = std::clamp(bufferSec, 60.0, 3600.0);
  state_.timeBudgetSec = cfg_.tripTimeBudgetSec;
  if (state_.active) updateTimeBudgetAlert();
}

void RealWorldNavigator::updateTimeBudgetAlert() {
  state_.hasHomeTarget = hasHomeTarget_;
  state_.timeBudgetSec = std::max(0.0, cfg_.tripTimeBudgetSec);
  if (state_.timeBudgetSec > 0.0) {
    state_.timeBudgetLeftSec = state_.timeBudgetSec - state_.elapsedSec;
  } else {
    state_.timeBudgetLeftSec = 0.0;
  }
  if (hasHomeTarget_ && state_.hasFix) {
    // Real road network detour factor (~1.28x straight-line) + 0.90 junction cadence factor
    const double straightM = std::hypot(state_.x - homeX_, state_.z - homeZ_);
    state_.homeDistEstM = straightM * 1.28;
    const double nomSpeed = (customCruiseKmh_ >= 2.0) ? (customCruiseKmh_ / 3.6) : transportSpeedMs(state_.transport);
    const double effReturnSpeed = std::max(1.0, nomSpeed * 0.90);
    state_.etaHomeSec = state_.homeDistEstM / effReturnSpeed;
  } else {
    state_.homeDistEstM = 0.0;
    state_.etaHomeSec = 0.0;
  }
  const bool shouldAlert =
      state_.active && state_.hasFix && hasHomeTarget_ && state_.timeBudgetSec > 60.0 &&
      state_.homeDistEstM > 120.0 &&
      (state_.timeBudgetLeftSec - state_.etaHomeSec) <= std::max(60.0, cfg_.returnBufferSec);
  state_.returnHomeAlert = shouldAlert;
  if (shouldAlert && cfg_.voiceGuidance && cb_.onSpeak) {
    const double nowMs = plat::dateMs();
    if (lastReturnAlertSpokenMs_ <= 0.0 || (nowMs - lastReturnAlertSpokenMs_) >= 180000.0) {
      lastReturnAlertSpokenMs_ = nowMs;
      cb_.onSpeak("return_home", state_.etaHomeSec);
    }
  }
}

void RealWorldNavigator::setCountingUnique(bool count) {
  cfg_.countForUnique = count;
  if (!state_.active) {
    state_.countingUnique = count;
    return;
  }
  if (state_.countingUnique != count) {
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    if (!countedWorldLine_.empty() && std::isfinite(countedWorldLine_.back())) {
      countedWorldLine_.push_back(qnan);
      countedWorldLine_.push_back(qnan);
    }
    if (!uncountedWorldLine_.empty() && std::isfinite(uncountedWorldLine_.back())) {
      uncountedWorldLine_.push_back(qnan);
      uncountedWorldLine_.push_back(qnan);
    }
    state_.countingUnique = count;
    if (count) rec_.countForUnique = true;
    if (cb_.onUpdate) cb_.onUpdate(state_);
  }
}

void RealWorldNavigator::retrySensors() {
  if (!state_.active) return;
  state_.errorCode = 0;
  stopSensors();
  startSensors();
  if (cb_.onUpdate) cb_.onUpdate(state_);
}

void RealWorldNavigator::updateActiveRoute(const std::vector<double>& routeLine, const std::string& planId, int dayIndex) {
  routeLine_ = routeLine;
  if (!planId.empty()) {
    state_.planId = planId;
    rec_.planId = planId;
  }
  if (dayIndex >= 0) {
    state_.dayIndex = dayIndex;
    rec_.dayIndex = dayIndex;
  }
  routeCumDist_.clear();
  double total = 0;
  const size_t n = routeLine_.size() / 2;
  if (n > 0) {
    routeCumDist_.reserve(n);
    routeCumDist_.push_back(0.0);
    for (size_t i = 1; i < n; ++i) {
      total += std::hypot(routeLine_[i * 2] - routeLine_[(i - 1) * 2],
                          routeLine_[i * 2 + 1] - routeLine_[(i - 1) * 2 + 1]);
      routeCumDist_.push_back(total);
    }
  }
  state_.routeTotalM = total;
  lastSpokenDistBucket_ = -1;
  lastSpokenTurn_.clear();
  arrivedSpoken_ = false;
  if (state_.hasFix) updateGuidance();
}

void RealWorldNavigator::startSensors() {
  const plat::Geolocation* geo = plat::geolocation();
  std::shared_ptr<bool> alive = alive_;
  if (geo) {
    plat::GeoOptions opt;
    opt.enableHighAccuracy = cfg_.highAccuracy;
    opt.timeout = std::max(4000.0, static_cast<double>(std::max(1000, cfg_.pollIntervalMs * 4)));
    opt.maximumAge = (cfg_.pollIntervalMs <= 500) ? 0.0 : static_cast<double>(cfg_.pollIntervalMs / 2);
    opt.minTimeMs = std::max(0, cfg_.pollIntervalMs);
    opt.minDistanceM = std::max(0.0, cfg_.minDistanceM);

    if (geo->watchPosition) {
      geoWatchId_ = geo->watchPosition(
          [this, alive](const plat::GeoPosition& p) {
            if (*alive) onGeoFix(p);
          },
          [this, alive](const plat::GeoError& e) {
            if (*alive) onGeoError(e);
          },
          opt);
    }
    if (geoWatchId_ <= 0 && geo->getCurrentPosition) {
      // Immediate first fix + continuous polling in step()
      requestPollOnce();
    }
  } else {
    state_.errorCode = 2;
  }

  // Enable 3D spatial attitude + accelerometer/gyroscope logging when configured or in max-precision mode
  const bool wantImu = cfg_.logImu || cfg_.pollIntervalMs <= 250;
  if (wantImu && plat::hasImu()) {
    const int rate = std::clamp(cfg_.imuRateHz, 1, 100);
    imuHandle_ = plat::startImu(rate, [this, alive](const plat::ImuSample& s) {
      if (*alive) onImuSample(s);
    });
  }
}

void RealWorldNavigator::stopSensors() {
  if (geoWatchId_ > 0) {
    if (const plat::Geolocation* geo = plat::geolocation(); geo && geo->clearWatch) {
      geo->clearWatch(geoWatchId_);
    }
    geoWatchId_ = 0;
  }
  if (imuHandle_ > 0) {
    plat::stopImu(imuHandle_);
    imuHandle_ = 0;
  }
  pollInFlight_ = false;
}

void RealWorldNavigator::requestPollOnce() {
  if (pollInFlight_) return;
  const plat::Geolocation* geo = plat::geolocation();
  if (!geo || !geo->getCurrentPosition) return;
  pollInFlight_ = true;
  plat::GeoOptions opt;
  opt.enableHighAccuracy = cfg_.highAccuracy;
  opt.timeout = 8000.0;
  opt.maximumAge = (cfg_.pollIntervalMs <= 500) ? 0.0 : static_cast<double>(cfg_.pollIntervalMs / 2);
  opt.minTimeMs = std::max(0, cfg_.pollIntervalMs);
  opt.minDistanceM = std::max(0.0, cfg_.minDistanceM);
  std::shared_ptr<bool> alive = alive_;
  geo->getCurrentPosition(
      [this, alive](const plat::GeoPosition& p) {
        if (!*alive) return;
        pollInFlight_ = false;
        onGeoFix(p);
      },
      [this, alive](const plat::GeoError& e) {
        if (!*alive) return;
        pollInFlight_ = false;
        onGeoError(e);
      },
      opt);
}

void RealWorldNavigator::step(double dt) {
  if (!state_.active) return;
  const double cdt = std::clamp(dt, 0.0, 1.0);
  state_.elapsedSec += cdt;
  if (cfg_.autoPause && state_.hasFix) {
    if (state_.speedKmh < std::max(0.5, cfg_.autoPauseSpeedKmh)) {
      lowSpeedSec_ += cdt;
      if (lowSpeedSec_ >= 4.0) state_.autoPaused = true;
    } else {
      lowSpeedSec_ = 0.0;
      state_.autoPaused = false;
    }
  } else {
    state_.autoPaused = false;
  }
  if (!state_.autoPaused) state_.movingSec += cdt;
  updateTimeBudgetAlert();

  // Fallback polling when watchPosition is unavailable
  if (geoWatchId_ <= 0) {
    pollAccumMs_ += cdt * 1000.0;
    const double cadence = std::max(100.0, static_cast<double>(cfg_.pollIntervalMs));
    if (pollAccumMs_ >= cadence) {
      pollAccumMs_ = 0;
      requestPollOnce();
    }
  }

  uiNotifyAccum_ += cdt;
  if (uiNotifyAccum_ >= 0.25) {
    uiNotifyAccum_ = 0;
    if (cb_.onUpdate) cb_.onUpdate(state_);
  }
}

void RealWorldNavigator::onGeoError(const plat::GeoError& err) {
  state_.errorCode = err.code;
  if (cb_.onUpdate) cb_.onUpdate(state_);
}

void RealWorldNavigator::onGeoFix(const plat::GeoPosition& pos) {
  if (!state_.active) return;
  const plat::GeoCoords& c = pos.coords;
  if (!std::isfinite(c.latitude) || !std::isfinite(c.longitude)) return;

  // Accuracy gate (never reject the very first fix so the user sees where they are)
  if (state_.hasFix && cfg_.maxAccuracyM > 0 && c.accuracy > cfg_.maxAccuracyM) return;

  const double nowMs = (c.timestampMs > 0) ? c.timestampMs : plat::dateMs();

  // Compute step displacement & derived speed/heading when hardware does not provide them
  double stepM = 0;
  double speedMs = c.hasSpeed ? std::max(0.0, c.speed) : 0.0;
  double headingDeg = c.hasHeading ? c.heading : state_.headingDeg;
  bool hasHeading = c.hasHeading || state_.hasHeading;

  if (!rec_.points.empty()) {
    const GpxTrackPoint& prev = rec_.points.back();
    stepM = haversineM(prev.lat, prev.lon, c.latitude, c.longitude);
    const double dtSec = (nowMs > prev.timeMs) ? (nowMs - prev.timeMs) * 0.001 : 0.0;
    if (!c.hasSpeed && dtSec > 0.05 && stepM < 250.0) {
      speedMs = stepM / dtSec;
    }
    if (!c.hasHeading && stepM >= 1.5) {
      headingDeg = bearingDeg(prev.lat, prev.lon, c.latitude, c.longitude);
      hasHeading = true;
    }
    // Respect minimum displacement filter for logging (still update live position)
    if (cfg_.minDistanceM > 0 && stepM < cfg_.minDistanceM &&
        (nowMs - lastFixMs_) < std::max(1000.0, static_cast<double>(cfg_.pollIntervalMs))) {
      state_.accuracyM = c.accuracy;
      state_.errorCode = 0;
      return;
    }
    // Reject obvious GPS teleport spikes (> 120 m/s)
    if (dtSec > 0.05 && stepM / dtSec <= 120.0) {
      state_.distanceDoneM += stepM;
    }
  }

  lastFixMs_ = nowMs;
  state_.hasFix = true;
  state_.errorCode = 0;
  state_.lat = c.latitude;
  state_.lon = c.longitude;
  state_.ele = c.altitude;
  state_.hasEle = c.hasAltitude;
  state_.accuracyM = c.accuracy;
  state_.speedMs = speedMs;
  state_.speedKmh = speedMs * 3.6;
  if (cfg_.autoPause) {
    if (state_.speedKmh >= std::max(0.5, cfg_.autoPauseSpeedKmh) || stepM >= 3.0) {
      lowSpeedSec_ = 0.0;
      state_.autoPaused = false;
    }
  } else {
    state_.autoPaused = false;
  }
  state_.headingDeg = headingDeg;
  state_.hasHeading = hasHeading;
  if (speedMs > rec_.maxSpeedMs && speedMs < 120.0) rec_.maxSpeedMs = speedMs;

  if (cb_.worldFromLatLon) {
    const auto [wx, wz] = cb_.worldFromLatLon(c.latitude, c.longitude);
    state_.x = wx;
    state_.z = wz;
    if (worldLine_.size() < 2 ||
        std::hypot(wx - worldLine_[worldLine_.size() - 2], wz - worldLine_.back()) >= 0.5) {
      worldLine_.push_back(wx);
      worldLine_.push_back(wz);
    }
    std::vector<double>& bucket = state_.countingUnique ? countedWorldLine_ : uncountedWorldLine_;
    const bool needAdd = bucket.size() < 2 || !std::isfinite(bucket.back()) ||
                         std::hypot(wx - bucket[bucket.size() - 2], wz - bucket.back()) >= 0.5;
    if (needAdd) {
      bucket.push_back(wx);
      bucket.push_back(wz);
    }
  }

  // Append GPX track point with latest 3D attitude + accel/gyro snapshot
  GpxTrackPoint pt;
  pt.counted = state_.countingUnique;
  pt.lat = c.latitude;
  pt.lon = c.longitude;
  pt.ele = c.altitude;
  pt.hasEle = c.hasAltitude;
  pt.timeMs = nowMs;
  pt.accuracy = c.accuracy;
  pt.speedMs = speedMs;
  pt.hasSpeed = true;
  pt.headingDeg = headingDeg;
  pt.hasHeading = hasHeading;
  if (hasLatestImu_) {
    pt.hasImu = true;
    pt.ax = latestImu_.ax;
    pt.ay = latestImu_.ay;
    pt.az = latestImu_.az;
    pt.lax = latestImu_.lax;
    pt.lay = latestImu_.lay;
    pt.laz = latestImu_.laz;
    pt.gx = latestImu_.gx;
    pt.gy = latestImu_.gy;
    pt.gz = latestImu_.gz;
    pt.pitchDeg = latestImu_.pitchDeg;
    pt.rollDeg = latestImu_.rollDeg;
    pt.yawDeg = latestImu_.yawDeg;
    pt.qx = latestImu_.qx;
    pt.qy = latestImu_.qy;
    pt.qz = latestImu_.qz;
    pt.qw = latestImu_.qw;
  }
  rec_.points.push_back(pt);
  state_.gpsPointsLogged = static_cast<int>(rec_.points.size());

  updateGuidance();
  updateTimeBudgetAlert();
  if (cb_.onUpdate) cb_.onUpdate(state_);
}

void RealWorldNavigator::onImuSample(const plat::ImuSample& s) {
  if (!state_.active) return;
  latestImu_ = s;
  hasLatestImu_ = true;

  state_.hasImu = true;
  if (s.hasOrientation) {
    state_.pitchDeg = s.pitchDeg;
    state_.rollDeg = s.rollDeg;
    state_.yawDeg = s.yawDeg;
    state_.qx = s.qx;
    state_.qy = s.qy;
    state_.qz = s.qz;
    state_.qw = s.qw;
  }
  if (s.hasAccel) {
    state_.ax = s.ax;
    state_.ay = s.ay;
    state_.az = s.az;
    state_.accelG = std::sqrt(s.ax * s.ax + s.ay * s.ay + s.az * s.az) / 9.80665;
  }
  if (s.hasLinearAccel) {
    state_.lax = s.lax;
    state_.lay = s.lay;
    state_.laz = s.laz;
  }
  if (s.hasGyro) {
    state_.gx = s.gx;
    state_.gy = s.gy;
    state_.gz = s.gz;
  }

  rec_.totalImuSamples++;
  state_.imuSamplesLogged = rec_.totalImuSamples;
  if (rec_.imuLog.size() < kMaxRamImuSamples) {
    rec_.imuLog.push_back(s);
  }
}

void RealWorldNavigator::updateGuidance() {
  const size_t n = routeLine_.size() / 2;
  if (n < 2 || routeCumDist_.size() != n) {
    state_.distanceLeftM = 0;
    state_.progressPct = 0;
    state_.etaSec = 0;
    state_.offRouteM = 0;
    state_.offRoute = false;
    state_.nextTurnKind = "none";
    state_.nextTurnArrow = "↑";
    state_.nextTurnDistM = 0;
    return;
  }

  // Project live (x, z) onto closest segment of routeLine_
  double bestD2 = 1e30;
  size_t bestSeg = 0;
  double bestT = 0;
  for (size_t i = 0; i + 1 < n; ++i) {
    const double ax = routeLine_[i * 2];
    const double az = routeLine_[i * 2 + 1];
    const double bx = routeLine_[(i + 1) * 2];
    const double bz = routeLine_[(i + 1) * 2 + 1];
    const double dx = bx - ax;
    const double dz = bz - az;
    const double len2 = dx * dx + dz * dz;
    const double t = (len2 > 1e-6) ? std::clamp(((state_.x - ax) * dx + (state_.z - az) * dz) / len2, 0.0, 1.0) : 0.0;
    const double px = ax + dx * t;
    const double pz = az + dz * t;
    const double d2 = (state_.x - px) * (state_.x - px) + (state_.z - pz) * (state_.z - pz);
    if (d2 < bestD2) {
      bestD2 = d2;
      bestSeg = i;
      bestT = t;
    }
  }

  const double segLen = routeCumDist_[bestSeg + 1] - routeCumDist_[bestSeg];
  const double alongM = routeCumDist_[bestSeg] + bestT * segLen;
  const double totalM = routeCumDist_.back();
  const double leftM = std::max(0.0, totalM - alongM);
  const double offM = std::sqrt(bestD2);

  state_.distanceLeftM = leftM;
  state_.progressPct = (totalM > 1.0) ? std::clamp(100.0 * alongM / totalM, 0.0, 100.0) : 0.0;
  state_.offRouteM = offM;

  const double offThresh = (cfg_.autoRecalcOffRouteM > 0) ? cfg_.autoRecalcOffRouteM : 35.0;
  state_.offRoute = offM > offThresh;

  const double effSpeed = (state_.speedMs > 0.7) ? state_.speedMs : transportSpeedMs(state_.transport);
  state_.etaSec = leftM / std::max(0.5, effSpeed);

  // Scan ahead for next turn bend >= 32 deg
  std::string turnKind = "straight";
  double turnDistM = leftM;
  if (leftM <= 22.0) {
    turnKind = "arrive";
    turnDistM = leftM;
  } else {
    const double curDx = routeLine_[(bestSeg + 1) * 2] - routeLine_[bestSeg * 2];
    const double curDz = routeLine_[(bestSeg + 1) * 2 + 1] - routeLine_[bestSeg * 2 + 1];
    double prevAng = std::atan2(curDx, -curDz) * 180.0 / kPi;

    for (size_t i = bestSeg + 1; i + 1 < n; ++i) {
      const double distAhead = routeCumDist_[i] - alongM;
      if (distAhead > 450.0) break;
      const double dx = routeLine_[(i + 1) * 2] - routeLine_[i * 2];
      const double dz = routeLine_[(i + 1) * 2 + 1] - routeLine_[i * 2 + 1];
      if (dx * dx + dz * dz < 4.0) continue;
      const double ang = std::atan2(dx, -dz) * 180.0 / kPi;
      const double delta = wrapDeg180(ang - prevAng);
      if (std::abs(delta) >= 32.0 && distAhead >= 5.0) {
        turnDistM = distAhead;
        if (std::abs(delta) >= 145.0) turnKind = "u_turn";
        else if (delta < -105.0) turnKind = "sharp_left";
        else if (delta < -50.0) turnKind = "left";
        else if (delta < -32.0) turnKind = "slight_left";
        else if (delta > 105.0) turnKind = "sharp_right";
        else if (delta > 50.0) turnKind = "right";
        else turnKind = "slight_right";
        break;
      }
      prevAng = ang;
    }
  }

  state_.nextTurnKind = turnKind;
  state_.nextTurnArrow = turnArrowFor(turnKind);
  state_.nextTurnDistM = turnDistM;

  // Voice guidance trigger at clean distance milestones (150 m, 40 m, arrive)
  if (cfg_.voiceGuidance && cb_.onSpeak) {
    if (turnKind == "arrive" && !arrivedSpoken_) {
      arrivedSpoken_ = true;
      cb_.onSpeak("arrive", turnDistM);
    } else if (turnKind != "straight" && turnKind != "none" && turnKind != "arrive") {
      const double bucket = (turnDistM <= 45.0) ? 40.0 : (turnDistM <= 165.0 ? 150.0 : -1.0);
      if (bucket > 0 && (turnKind != lastSpokenTurn_ || bucket != lastSpokenDistBucket_)) {
        lastSpokenTurn_ = turnKind;
        lastSpokenDistBucket_ = bucket;
        cb_.onSpeak(turnKind, turnDistM);
      }
    }
  }

  // Optional automatic recalculation when off-route persists (15 s cooldown)
  if (cfg_.autoRecalcOffRouteM > 0 && offM > cfg_.autoRecalcOffRouteM && cb_.onAutoRecalc) {
    const double nowMs = plat::dateMs();
    if (nowMs - lastRecalcTriggerMs_ >= 15000.0) {
      lastRecalcTriggerMs_ = nowMs;
      cb_.onAutoRecalc(state_.x, state_.z, offM);
    }
  }
}

std::optional<GpsTrackRecord> RealWorldNavigator::currentRecordSnapshot() const {
  if (state_.active) {
    GpsTrackRecord snap = rec_;
    snap.endIso = nowIsoUtc();
    snap.durationSec = state_.elapsedSec;
    snap.distanceM = state_.distanceDoneM;
    snap.avgSpeedMs = (snap.durationSec > 1.0) ? (snap.distanceM / snap.durationSec) : 0.0;
    return snap;
  }
  return lastFinished_;
}

std::optional<GpsTrackRecord> RealWorldNavigator::fromGpx(
    const GpxDocument& doc,
    const std::string& fallbackTitle,
    const std::string& fallbackTransport) {
  std::vector<GpxTrackPoint> pts;
  std::vector<plat::ImuSample> imu;
  std::string trkName = !doc.name.empty() ? doc.name : fallbackTitle;
  std::string trkType = fallbackTransport.empty() ? "bicycle" : fallbackTransport;
  for (const GpxTrack& t : doc.tracks) {
    if (trkName.empty() && !t.name.empty()) trkName = t.name;
    if (!t.type.empty()) trkType = t.type;
    for (const GpxTrackPoint& p : t.points) {
      GpxTrackPoint copy = p;
      copy.counted = true;
      pts.push_back(copy);
    }
    for (const plat::ImuSample& s : t.imuLog) {
      if (imu.size() < kMaxStoredImuSamples) imu.push_back(s);
    }
  }
  if (pts.size() < 2 && doc.waypoints.size() >= 2) {
    for (const GpxWaypoint& w : doc.waypoints) {
      GpxTrackPoint p;
      p.lat = w.lat;
      p.lon = w.lon;
      p.ele = w.ele;
      p.hasEle = w.hasEle;
      p.counted = true;
      pts.push_back(p);
    }
  }
  if (pts.size() < 2) return std::nullopt;

  GpsTrackRecord rec;
  rec.id = makeTrackId();
  rec.title = trkName.empty() ? "Imported Track" : trkName;
  rec.startIso = nowIsoUtc();
  rec.endIso = rec.startIso;
  rec.transport = trkType;
  rec.countForUnique = true;
  double dist = 0.0;
  double maxSpd = 0.0;
  for (size_t i = 1; i < pts.size(); ++i) {
    const double d = haversineM(pts[i - 1].lat, pts[i - 1].lon, pts[i].lat, pts[i].lon);
    if (std::isfinite(d) && d < 5000.0) dist += d;
    if (pts[i].hasSpeed && pts[i].speedMs > maxSpd && pts[i].speedMs < 120.0) maxSpd = pts[i].speedMs;
  }
  rec.distanceM = dist;
  if (pts.front().timeMs > 0 && pts.back().timeMs > pts.front().timeMs) {
    rec.durationSec = (pts.back().timeMs - pts.front().timeMs) * 0.001;
  } else {
    rec.durationSec = dist / std::max(1.0, transportSpeedMs(trkType));
  }
  rec.maxSpeedMs = maxSpd;
  rec.avgSpeedMs = rec.durationSec > 1.0 ? (dist / rec.durationSec) : 0.0;
  rec.points = std::move(pts);
  rec.totalImuSamples = static_cast<int>(imu.size());
  rec.imuLog = std::move(imu);
  return rec;
}

GpxDocument RealWorldNavigator::toGpx(const GpsTrackRecord& rec) {
  GpxDocument doc;
  doc.name = rec.title.empty() ? "DriveSim GPS Track" : rec.title;
  char desc[160];
  std::snprintf(desc, sizeof(desc),
                "DriveSim 3.0.5 GPS track (%s) - %.2f km, %d GPS points, %d IMU samples",
                rec.transport.c_str(), rec.distanceM * 0.001,
                static_cast<int>(rec.points.size()),
                std::max(rec.totalImuSamples, static_cast<int>(rec.imuLog.size())));
  doc.desc = desc;
  doc.timeMs = !rec.points.empty() ? rec.points.front().timeMs : plat::dateMs();

  if (!rec.points.empty()) {
    GpxWaypoint startWpt;
    startWpt.lat = rec.points.front().lat;
    startWpt.lon = rec.points.front().lon;
    startWpt.ele = rec.points.front().ele;
    startWpt.hasEle = rec.points.front().hasEle;
    startWpt.name = "Start";
    doc.waypoints.push_back(std::move(startWpt));
    if (rec.points.size() > 1) {
      GpxWaypoint endWpt;
      endWpt.lat = rec.points.back().lat;
      endWpt.lon = rec.points.back().lon;
      endWpt.ele = rec.points.back().ele;
      endWpt.hasEle = rec.points.back().hasEle;
      endWpt.name = "Finish";
      doc.waypoints.push_back(std::move(endWpt));
    }
  }

  GpxTrack trk;
  trk.name = doc.name;
  trk.desc = doc.desc;
  trk.type = rec.transport;
  trk.points = rec.points;
  trk.imuLog = rec.imuLog;
  doc.tracks.push_back(std::move(trk));
  return doc;
}

// --- Persistence & JSON Serialization ----------------------------------------

GpsTrackerConfig loadGpsConfig() {
  GpsTrackerConfig cfg;
  const auto raw = plat::localStorage().getItem(GPS_CONFIG_KEY);
  Json j;
  if (!raw || !Json::parse(*raw, j) || !j.isObject()) return cfg;
  cfg.pollIntervalMs = std::clamp(static_cast<int>(jnum(j, "pollIntervalMs", cfg.pollIntervalMs)), 0, 30000);
  cfg.minDistanceM = std::clamp(jnum(j, "minDistanceM", cfg.minDistanceM), 0.0, 50.0);
  cfg.maxAccuracyM = std::clamp(jnum(j, "maxAccuracyM", cfg.maxAccuracyM), 0.0, 500.0);
  cfg.highAccuracy = jbool(j, "highAccuracy", cfg.highAccuracy);
  cfg.logImu = jbool(j, "logImu", cfg.logImu);
  cfg.imuRateHz = std::clamp(static_cast<int>(jnum(j, "imuRateHz", cfg.imuRateHz)), 1, 100);
  cfg.autoRecalcOffRouteM = std::clamp(jnum(j, "autoRecalcOffRouteM", cfg.autoRecalcOffRouteM), 0.0, 300.0);
  cfg.voiceGuidance = jbool(j, "voiceGuidance", cfg.voiceGuidance);
  cfg.syncToAccount = jbool(j, "syncToAccount", cfg.syncToAccount);
  cfg.followOnMap = jbool(j, "followOnMap", cfg.followOnMap);
  cfg.countForUnique = jbool(j, "countForUnique", cfg.countForUnique);
  cfg.autoPause = jbool(j, "autoPause", cfg.autoPause);
  cfg.autoPauseSpeedKmh = std::clamp(jnum(j, "autoPauseSpeedKmh", cfg.autoPauseSpeedKmh), 0.5, 10.0);
  cfg.keepScreenOn = jbool(j, "keepScreenOn", cfg.keepScreenOn);
  cfg.tripTimeBudgetSec = std::clamp(jnum(j, "tripTimeBudgetSec", cfg.tripTimeBudgetSec), 0.0, 86400.0);
  cfg.returnBufferSec = std::clamp(jnum(j, "returnBufferSec", cfg.returnBufferSec), 60.0, 3600.0);
  return cfg;
}

void saveGpsConfig(const GpsTrackerConfig& cfg) {
  Json j = Json::makeObject();
  j.set("pollIntervalMs", cfg.pollIntervalMs);
  j.set("minDistanceM", cfg.minDistanceM);
  j.set("maxAccuracyM", cfg.maxAccuracyM);
  j.set("highAccuracy", cfg.highAccuracy);
  j.set("logImu", cfg.logImu);
  j.set("imuRateHz", cfg.imuRateHz);
  j.set("autoRecalcOffRouteM", cfg.autoRecalcOffRouteM);
  j.set("voiceGuidance", cfg.voiceGuidance);
  j.set("syncToAccount", cfg.syncToAccount);
  j.set("followOnMap", cfg.followOnMap);
  j.set("countForUnique", cfg.countForUnique);
  j.set("autoPause", cfg.autoPause);
  j.set("autoPauseSpeedKmh", cfg.autoPauseSpeedKmh);
  j.set("keepScreenOn", cfg.keepScreenOn);
  j.set("tripTimeBudgetSec", cfg.tripTimeBudgetSec);
  j.set("returnBufferSec", cfg.returnBufferSec);
  plat::localStorage().setItem(GPS_CONFIG_KEY, j.stringify());
}

Json gpsTrackToJson(const GpsTrackRecord& rec, bool compactForSync) {
  Json o = Json::makeObject();
  o.set("id", rec.id);
  o.set("title", rec.title);
  o.set("startIso", rec.startIso);
  o.set("endIso", rec.endIso);
  o.set("transport", rec.transport);
  o.set("planId", rec.planId);
  o.set("dayIndex", rec.dayIndex);
  o.set("distanceM", rec.distanceM);
  o.set("durationSec", rec.durationSec);
  o.set("maxSpeedMs", rec.maxSpeedMs);
  o.set("avgSpeedMs", rec.avgSpeedMs);
  o.set("totalImuSamples", std::max(rec.totalImuSamples, static_cast<int>(rec.imuLog.size())));
  if (!rec.countForUnique) o.set("countForUnique", false);

  // Thin GPS points slightly if huge (sync budget <= 600 pts/track; local <= 2500 pts/track)
  const size_t maxPts = compactForSync ? 600 : 2500;
  const size_t step = (rec.points.size() > maxPts) ? ((rec.points.size() + maxPts - 1) / maxPts) : 1;
  Json pts = Json::makeArray();
  for (size_t i = 0; i < rec.points.size(); i += step) {
    const GpxTrackPoint& p = rec.points[i];
    Json jp = Json::makeObject();
    jp.set("lat", p.lat);
    jp.set("lon", p.lon);
    if (p.hasEle) jp.set("ele", p.ele);
    if (p.timeMs > 0) jp.set("t", p.timeMs);
    if (p.accuracy > 0) jp.set("acc", p.accuracy);
    if (p.hasSpeed) jp.set("spd", p.speedMs);
    if (p.hasHeading) jp.set("hdg", p.headingDeg);
    if (!p.counted) jp.set("cnt", false);
    if (p.hasImu && !compactForSync) {
      jp.set("pit", p.pitchDeg);
      jp.set("rol", p.rollDeg);
      jp.set("yaw", p.yawDeg);
      jp.set("ax", p.ax);
      jp.set("ay", p.ay);
      jp.set("az", p.az);
      jp.set("gx", p.gx);
      jp.set("gy", p.gy);
      jp.set("gz", p.gz);
    }
    pts.push(std::move(jp));
  }
  if (step > 1 && !rec.points.empty() && ((rec.points.size() - 1) % step != 0)) {
    const GpxTrackPoint& p = rec.points.back();
    Json jp = Json::makeObject();
    jp.set("lat", p.lat);
    jp.set("lon", p.lon);
    if (p.hasEle) jp.set("ele", p.ele);
    if (p.timeMs > 0) jp.set("t", p.timeMs);
    if (!p.counted) jp.set("cnt", false);
    pts.push(std::move(jp));
  }
  o.set("points", std::move(pts));

  // Keep a decimated IMU log locally (omitted in compact account sync to stay well under 900 KB)
  if (!compactForSync && !rec.imuLog.empty()) {
    const size_t iStep = (rec.imuLog.size() > kMaxStoredImuSamples)
                             ? ((rec.imuLog.size() + kMaxStoredImuSamples - 1) / kMaxStoredImuSamples)
                             : 1;
    Json imu = Json::makeArray();
    for (size_t i = 0; i < rec.imuLog.size(); i += iStep) {
      const plat::ImuSample& s = rec.imuLog[i];
      Json js = Json::makeObject();
      js.set("t", s.tMs);
      js.set("ax", s.ax);
      js.set("ay", s.ay);
      js.set("az", s.az);
      js.set("lax", s.lax);
      js.set("lay", s.lay);
      js.set("laz", s.laz);
      js.set("gx", s.gx);
      js.set("gy", s.gy);
      js.set("gz", s.gz);
      js.set("pit", s.pitchDeg);
      js.set("rol", s.rollDeg);
      js.set("yaw", s.yawDeg);
      imu.push(std::move(js));
    }
    o.set("imuLog", std::move(imu));
  }
  return o;
}

std::optional<GpsTrackRecord> gpsTrackFromJson(const Json& j) {
  if (!j.isObject()) return std::nullopt;
  GpsTrackRecord rec;
  rec.id = jstr(j, "id");
  if (rec.id.empty()) return std::nullopt;
  rec.title = jstr(j, "title", rec.id);
  rec.startIso = jstr(j, "startIso");
  rec.endIso = jstr(j, "endIso");
  rec.transport = jstr(j, "transport", "car");
  rec.planId = jstr(j, "planId");
  rec.dayIndex = static_cast<int>(jnum(j, "dayIndex", -1));
  rec.distanceM = jnum(j, "distanceM");
  rec.durationSec = jnum(j, "durationSec");
  rec.maxSpeedMs = jnum(j, "maxSpeedMs");
  rec.avgSpeedMs = jnum(j, "avgSpeedMs");
  rec.totalImuSamples = static_cast<int>(jnum(j, "totalImuSamples", 0));
  rec.countForUnique = jbool(j, "countForUnique", true);

  if (j.has("points") && j.at("points").isArray()) {
    for (const Json& jp : j.at("points").array) {
      if (!jp.isObject()) continue;
      GpxTrackPoint p;
      p.lat = jnum(jp, "lat");
      p.lon = jnum(jp, "lon");
      if (jp.has("ele")) {
        p.ele = jnum(jp, "ele");
        p.hasEle = true;
      }
      p.timeMs = jnum(jp, "t");
      p.accuracy = jnum(jp, "acc");
      if (jp.has("spd")) {
        p.speedMs = jnum(jp, "spd");
        p.hasSpeed = true;
      }
      if (jp.has("hdg")) {
        p.headingDeg = jnum(jp, "hdg");
        p.hasHeading = true;
      }
      p.counted = jbool(jp, "cnt", true);
      if (jp.has("pit") || jp.has("ax")) {
        p.hasImu = true;
        p.pitchDeg = jnum(jp, "pit");
        p.rollDeg = jnum(jp, "rol");
        p.yawDeg = jnum(jp, "yaw");
        p.ax = jnum(jp, "ax");
        p.ay = jnum(jp, "ay");
        p.az = jnum(jp, "az");
        p.gx = jnum(jp, "gx");
        p.gy = jnum(jp, "gy");
        p.gz = jnum(jp, "gz");
      }
      rec.points.push_back(p);
    }
  }
  if (j.has("imuLog") && j.at("imuLog").isArray()) {
    for (const Json& js : j.at("imuLog").array) {
      if (!js.isObject()) continue;
      plat::ImuSample s;
      s.tMs = jnum(js, "t");
      s.ax = jnum(js, "ax");
      s.ay = jnum(js, "ay");
      s.az = jnum(js, "az");
      s.hasAccel = true;
      s.lax = jnum(js, "lax");
      s.lay = jnum(js, "lay");
      s.laz = jnum(js, "laz");
      s.hasLinearAccel = js.has("lax");
      s.gx = jnum(js, "gx");
      s.gy = jnum(js, "gy");
      s.gz = jnum(js, "gz");
      s.hasGyro = js.has("gx");
      s.pitchDeg = jnum(js, "pit");
      s.rollDeg = jnum(js, "rol");
      s.yawDeg = jnum(js, "yaw");
      s.hasOrientation = js.has("pit");
      rec.imuLog.push_back(s);
    }
  }
  return rec;
}

std::vector<GpsTrackRecord> loadGpsTracks() {
  std::vector<GpsTrackRecord> out;
  const auto raw = plat::localStorage().getItem(GPS_TRACKS_KEY);
  Json j;
  if (!raw || !Json::parse(*raw, j) || !j.isArray()) return out;
  for (const Json& item : j.array) {
    if (auto rec = gpsTrackFromJson(item)) out.push_back(std::move(*rec));
  }
  return out;
}

void saveGpsTrack(const GpsTrackRecord& rec) {
  std::vector<GpsTrackRecord> all = loadGpsTracks();
  auto it = std::find_if(all.begin(), all.end(), [&](const GpsTrackRecord& r) { return r.id == rec.id; });
  if (it != all.end()) *it = rec;
  else all.insert(all.begin(), rec);
  if (all.size() > kMaxStoredTracks) all.resize(kMaxStoredTracks);
  Json arr = Json::makeArray();
  for (const GpsTrackRecord& r : all) arr.push(gpsTrackToJson(r, false));
  plat::localStorage().setItem(GPS_TRACKS_KEY, arr.stringify());
}

void deleteGpsTrack(const std::string& id) {
  std::vector<GpsTrackRecord> all = loadGpsTracks();
  all.erase(std::remove_if(all.begin(), all.end(), [&](const GpsTrackRecord& r) { return r.id == id; }), all.end());
  Json arr = Json::makeArray();
  for (const GpsTrackRecord& r : all) arr.push(gpsTrackToJson(r, false));
  plat::localStorage().setItem(GPS_TRACKS_KEY, arr.stringify());
}

}  // namespace fs
