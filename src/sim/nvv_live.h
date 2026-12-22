// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Real-time public transport sync with NVV (Nordhessischer VerkehrsVerbund) HAFAS.
 *
 * Fetches live tram, RegioTram and bus positions, 120-second track/road motion trajectories
 * (`JourneyGeoPos`), and real-time stop departure prognoses (`LocGeoPos` + `StationBoard`)
 * directly from `https://auskunft.nvv.de/auskunft/bin/mgate.exe` (which exposes CORS `*` for
 * `Content-Type: text/plain`, working identically across Web WASM, Desktop SDL, and Android APK).
 *
 * All parsing, polyline decoding, interpolation, and track/road matching helpers are pure
 * functions covered by unit tests (`tests/nvv_live_test.cpp`).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/task.h"
#include "sim/rail.h"
#include "sim/timetable.h"
#include "world/buslines.h"
#include "world/types.h"

namespace fs {

/** One timestamped real-time position sample along a vehicle's trajectory. */
struct NvvLiveKeyframe {
  double timeMs = 0;
  double lat = 0;
  double lon = 0;
  double x = 0;
  double z = 0;
  double yaw = 0;
  int proc = 0;
  bool standing = false;
};

/** One live tram or bus reported by NVV HAFAS `JourneyGeoPos`. */
struct NvvLiveVehicle {
  std::string jid;
  TransitKind kind;        // "tram" | "bus"
  std::string ref;         // e.g. "5", "52", "RT5", "10"
  std::string dest;        // headsign / dirTxt
  double lat = 0;
  double lon = 0;
  double x = 0;
  double z = 0;
  double yaw = 0;
  /** Signed real-time delay in seconds (+120 = 2 min late, 0 = on time). */
  int delaySec = 0;
  bool hasRealtime = false;
  bool standing = false;
  bool cancelled = false;
  std::string fromStop;
  std::string nextStop;
  /** Real-time arrival/departure at nextStop (seconds since local midnight, < 0 if unknown). */
  double nextStopSec = -1;
  std::vector<NvvLiveKeyframe> frames;

  /** Smoothly interpolated world pose at epoch `nowMs`. */
  NvvLiveKeyframe sampleAt(double nowMs) const;
};

/** One real-time departure row returned by NVV HAFAS `StationBoard`. */
struct NvvLiveDeparture {
  TransitKind kind;        // "tram" | "bus"
  std::string ref;
  std::string dest;
  double schedSec = 0;     // scheduled seconds after Kassel midnight
  double rtSec = 0;        // real-time seconds after Kassel midnight
  double waitSec = 0;      // seconds from now until departure
  int delaySec = 0;        // rtSec - schedSec
  bool realtime = false;
  bool cancelled = false;
};

/** Best projection of a live NVV tram onto the loaded `RailTraffic` track network. */
struct NvvTramMatch {
  int line = 0;
  int path = 0;
  double s = 0;
  int dir = 1;
  int k = 0;
  double x = 0;
  double z = 0;
  double yaw = 0;
  double dist = 0;
};

/** Best projection of a live NVV bus onto a loaded `BusLine` road sequence. */
struct NvvBusMatch {
  int line = 0;
  int k = 0;
  double along = 0;
  double x = 0;
  double z = 0;
  double yaw = 0;
  double dist = 0;
};

// ---------------------------------------------------------------- pure helpers (unit-tested)

/** Decode Google/HAFAS encoded polyline (`1e-5` degrees) into `(lat, lon)` pairs. */
std::vector<std::pair<double, double>> decodeHafasPolyline(const std::string& enc);

/** Parse HAFAS time string `"HHMMSS"` or `"DDHHMMSS"` into seconds since service midnight. */
std::optional<double> parseHafasTimeSec(const std::string& raw);

/** Convert HAFAS 32-direction `dirGeo` (0 = east, counterclockwise) into DriveSim yaw (0 = north, + = left). */
double hafasDirGeoToYaw(int dirGeo);

/** True if the loaded map's WGS84 bounding box overlaps the NVV North Hesse / Kassel service area. */
bool worldOverlapsNvv(const WorldMetaJson& meta);

/** Build JSON POST payload for NVV HAFAS `JourneyGeoPos`. */
std::string buildNvvJourneyGeoPosRequest(double nowMs, double minLat, double minLon, double maxLat, double maxLon, int maxJny = 250);

/** Build JSON POST payload for NVV HAFAS `LocGeoPos` (nearest stop lookup). */
std::string buildNvvLocGeoPosRequest(double lat, double lon, int maxDistM = 300, int maxLoc = 6);

/** Build JSON POST payload for NVV HAFAS `StationBoard` (live stop departures). */
std::string buildNvvStationBoardRequest(double nowMs, const std::string& extId, int maxJny = 8);

/** Parse NVV HAFAS `JourneyGeoPos` JSON response into live trams & buses with world trajectories. */
std::vector<NvvLiveVehicle> parseNvvJourneyGeoPos(const std::string& jsonText, double fetchedAtMs);

/** Choose the best matching NVV stop `extId` from a `LocGeoPos` response. */
std::string pickNvvStopExtId(const std::string& jsonText, const std::string& wantName);

/** Parse NVV HAFAS `StationBoard` JSON response into real-time departures. */
std::vector<NvvLiveDeparture> parseNvvStationBoard(const std::string& jsonText, double nowMs);

/** Project a live NVV tram onto the best-matching `RailLine` track segment (nullopt if > maxDistM away). */
std::optional<NvvTramMatch> matchNvvTramToRail(const NvvLiveVehicle& lv, const RailTraffic& rail, double maxDistM = 120.0);

/** Project a live NVV bus onto the best-matching `BusLine` road segment (nullopt if > maxDistM away). */
std::optional<NvvBusMatch> matchNvvBusToLine(
    const NvvLiveVehicle& lv,
    const BusLines& busLines,
    const std::function<std::shared_ptr<const std::vector<float>>(int way)>& wayCourse,
    double maxDistM = 120.0);

// ---------------------------------------------------------------- live feed controller

/**
 * Polls NVV HAFAS periodically in the background when real-time clock is active inside the NVV area,
 * keeping a smoothly interpolatable live vehicle snapshot and caching real-time stop departures.
 */
class NvvLiveFeed {
 public:
  static constexpr const char* ENDPOINT = "https://auskunft.nvv.de/auskunft/bin/mgate.exe";
  static constexpr double POLL_MS = 20000.0;
  static constexpr double MAX_AGE_MS = 95000.0;
  static constexpr double STOP_CACHE_MS = 15000.0;

  NvvLiveFeed() = default;
  ~NvvLiveFeed() { *alive_ = false; }
  NvvLiveFeed(const NvvLiveFeed&) = delete;
  NvvLiveFeed& operator=(const NvvLiveFeed&) = delete;

  /** Invoked on the main thread whenever a fresh vehicle snapshot arrives. */
  std::function<void()> onUpdate;

  /** Poll NVV when `realClock` is true and `meta` overlaps NVV. Non-blocking; safe to call every frame. */
  void tick(double nowMs, bool realClock, const WorldMetaJson& meta);

  /** True if we have a recent live NVV vehicle snapshot usable at `nowMs`. */
  bool fresh(double nowMs) const;

  /** All live NVV vehicles interpolated to `nowMs`. */
  std::vector<NvvLiveVehicle> vehiclesAt(double nowMs) const;

  /** Look up a single live vehicle by `jid` interpolated to `nowMs`. */
  std::optional<NvvLiveVehicle> findAt(const std::string& jid, double nowMs) const;

  /** Cached real-time departures for `placeId` if still fresh (nullopt if not cached/stale). */
  std::optional<std::vector<NvvLiveDeparture>> cachedStopDepartures(int placeId, double nowMs) const;

  /** Fetch (or return cached) real-time departures for a stop from NVV HAFAS. */
  Task<std::vector<NvvLiveDeparture>> fetchStopDepartures(int placeId, double lat, double lon, const std::string& stopName, double nowMs);

  const std::vector<NvvLiveVehicle>& rawVehicles() const { return vehicles_; }
  uint64_t generation() const { return generation_; }
  double fetchedAtMs() const { return fetchedAtMs_; }

  /** Inject a synthetic snapshot (for unit tests without network). */
  void injectSnapshot(std::vector<NvvLiveVehicle> vehicles, double fetchedAtMs);

 private:
  struct StopCacheEntry {
    double fetchedAtMs = 0;
    std::vector<NvvLiveDeparture> list;
  };

  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::vector<NvvLiveVehicle> vehicles_;
  double fetchedAtMs_ = 0;
  double lastPollStartMs_ = -1e18;
  bool polling_ = false;
  uint64_t generation_ = 0;
  std::unordered_map<int, std::string> stopExtIds_;
  std::unordered_map<int, StopCacheEntry> stopCache_;

  Task<void> poll(double reqMs, double minLat, double minLon, double maxLat, double maxLon);
};

}  // namespace fs
