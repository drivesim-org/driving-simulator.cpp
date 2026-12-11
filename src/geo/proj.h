// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Pan-Eurasian coordinate projections for seamless continental maps:
 *   - "utm32n":      Legacy ETRS89 / UTM zone 32N (EPSG:25832) anchored at Baunatal/Kassel.
 *   - "lcc_eurasia": WGS84 Lambert Conformal Conic (2SP) with standard parallels
 *                    phi1 = 47.0 deg N, phi2 = 60.0 deg N, origin (51.2535 deg N, 9.4000 deg E),
 *                    maintaining < 1.2% scale error across 5,500+ km from Western Europe
 *                    through Germany, Poland, Belarus, Ukraine, Moscow, Kazan, Yekaterinburg,
 *                    and Omsk up to the western approach of Novosibirsk (~82.5 deg E).
 *
 * World frame (metres): +X = east, +Y = up (metres ASL), +Z = south (-Z = grid north).
 */
#pragma once

#include <string>
#include <string_view>
#include <utility>

#include "geo/utm.h"

namespace fs {

enum class ProjectionKind {
  Utm32N = 0,
  LccEurasia = 1,
};

/** Standard WGS84 Lambert Conformal Conic parameters for pan-Eurasian seamless maps. */
inline constexpr double LCC_EURASIA_PHI1_DEG = 47.0;
inline constexpr double LCC_EURASIA_PHI2_DEG = 60.0;
inline constexpr double LCC_EURASIA_PHI0_DEG = 51.2535;
inline constexpr double LCC_EURASIA_LAM0_DEG = 9.4000;

/** Parse a manifest projection identifier ("lcc_eurasia" | "utm32n"; defaults to Utm32N). */
ProjectionKind parseProjection(std::string_view name);

/** Canonical manifest string for a projection kind ("utm32n" or "lcc_eurasia"). */
const char* projectionName(ProjectionKind kind);

/** WGS84 (latDeg, lonDeg) -> pan-Eurasian LCC world coordinates (x east, z south) in metres. */
std::pair<double, double> lccEurasiaLatLonToWorld(double latDeg, double lonDeg);

/** Pan-Eurasian LCC world coordinates (x east, z south) -> WGS84 (latDeg, lonDeg). */
std::pair<double, double> lccEurasiaWorldToLatLon(double x, double z);

/** Exact analytical meridian convergence angle gamma (radians) = n * (lon - lam0). */
double lccEurasiaConvergenceRad(double lonDeg);

/** Exact local conformal scale factor k(lat) along the WGS84 ellipsoid. */
double lccEurasiaScaleFactor(double latDeg);

/** Active map projection descriptor (supports both legacy UTM 32N and pan-Eurasian LCC). */
struct WorldProjection {
  ProjectionKind kind = ProjectionKind::Utm32N;
  double originE = WORLD_ORIGIN_E;
  double originN = WORLD_ORIGIN_N;

  static WorldProjection fromName(std::string_view name, double originE = WORLD_ORIGIN_E, double originN = WORLD_ORIGIN_N) {
    WorldProjection p;
    p.kind = parseProjection(name);
    p.originE = originE;
    p.originN = originN;
    return p;
  }

  std::pair<double, double> latLonToWorld(double latDeg, double lonDeg) const;
  std::pair<double, double> worldToLatLon(double x, double z) const;
  double convergenceRad(double latDeg, double lonDeg) const;
  double scaleFactor(double latDeg, double lonDeg) const;
};

}  // namespace fs
