// SPDX-License-Identifier: AGPL-3.0-only
#include "geo/proj.h"

#include <algorithm>
#include <cmath>

namespace fs {

namespace {

constexpr double PI_P = 3.14159265358979323846;
constexpr double DEG2RAD = PI_P / 180.0;
constexpr double RAD2DEG = 180.0 / PI_P;

// WGS84 ellipsoid constants (identical to tools/germany/projection.mjs for bit-level parity).
constexpr double WGS84_A = 6378137.0;
constexpr double WGS84_F = 1.0 / 298.257223563;
constexpr double WGS84_E2 = WGS84_F * (2.0 - WGS84_F);

struct LccParams {
  double e = 0.0;
  double n = 0.0;
  double F = 0.0;
  double rho0 = 0.0;
  double lam0 = 0.0;

  double mOf(double phi) const {
    const double s = std::sin(phi);
    return std::cos(phi) / std::sqrt(1.0 - WGS84_E2 * s * s);
  }

  double tOf(double phi) const {
    const double es = e * std::sin(phi);
    return std::tan(PI_P * 0.25 - phi * 0.5) / std::pow((1.0 - es) / (1.0 + es), e * 0.5);
  }
};

const LccParams& eurasiaParams() {
  static const LccParams p = [] {
    LccParams c;
    c.e = std::sqrt(WGS84_E2);
    const double phi1 = LCC_EURASIA_PHI1_DEG * DEG2RAD;
    const double phi2 = LCC_EURASIA_PHI2_DEG * DEG2RAD;
    const double phi0 = LCC_EURASIA_PHI0_DEG * DEG2RAD;
    c.lam0 = LCC_EURASIA_LAM0_DEG * DEG2RAD;
    const double m1 = c.mOf(phi1);
    const double m2 = c.mOf(phi2);
    const double t1 = c.tOf(phi1);
    const double t2 = c.tOf(phi2);
    const double t0 = c.tOf(phi0);
    c.n = (std::log(m1) - std::log(m2)) / (std::log(t1) - std::log(t2));
    c.F = m1 / (c.n * std::pow(t1, c.n));
    c.rho0 = WGS84_A * c.F * std::pow(t0, c.n);
    return c;
  }();
  return p;
}

double wrapDeltaLonRad(double dLam) {
  while (dLam > PI_P) dLam -= 2.0 * PI_P;
  while (dLam < -PI_P) dLam += 2.0 * PI_P;
  return dLam;
}

}  // namespace

ProjectionKind parseProjection(std::string_view name) {
  if (name == "lcc_eurasia" || name == "eurasia" || name == "lcc") return ProjectionKind::LccEurasia;
  return ProjectionKind::Utm32N;
}

const char* projectionName(ProjectionKind kind) {
  switch (kind) {
    case ProjectionKind::LccEurasia:
      return "lcc_eurasia";
    case ProjectionKind::Utm32N:
    default:
      return "utm32n";
  }
}

std::pair<double, double> lccEurasiaLatLonToWorld(double latDeg, double lonDeg) {
  const LccParams& c = eurasiaParams();
  const double phi = std::clamp(latDeg, -85.0, 89.5) * DEG2RAD;
  const double dLam = wrapDeltaLonRad(lonDeg * DEG2RAD - c.lam0);
  const double rho = WGS84_A * c.F * std::pow(c.tOf(phi), c.n);
  const double theta = c.n * dLam;
  const double x = rho * std::sin(theta);
  const double north = c.rho0 - rho * std::cos(theta);
  return {x, -north};
}

std::pair<double, double> lccEurasiaWorldToLatLon(double x, double z) {
  const LccParams& c = eurasiaParams();
  const double north = -z;
  const double dy = c.rho0 - north;
  const double rho = std::hypot(x, dy);
  if (rho < 1e-9) return {90.0, LCC_EURASIA_LAM0_DEG};
  const double theta = std::atan2(x, dy);
  const double lam = c.lam0 + theta / c.n;
  const double t = std::pow(rho / (WGS84_A * c.F), 1.0 / c.n);
  double phi = PI_P * 0.5 - 2.0 * std::atan(t);
  for (int iter = 0; iter < 8; iter++) {
    const double es = c.e * std::sin(phi);
    const double next = PI_P * 0.5 - 2.0 * std::atan(t * std::pow((1.0 - es) / (1.0 + es), c.e * 0.5));
    if (std::abs(next - phi) < 1e-14) {
      phi = next;
      break;
    }
    phi = next;
  }
  double lonDeg = lam * RAD2DEG;
  while (lonDeg > 180.0) lonDeg -= 360.0;
  while (lonDeg < -180.0) lonDeg += 360.0;
  return {phi * RAD2DEG, lonDeg};
}

double lccEurasiaConvergenceRad(double lonDeg) {
  const LccParams& c = eurasiaParams();
  return c.n * wrapDeltaLonRad(lonDeg * DEG2RAD - c.lam0);
}

double lccEurasiaScaleFactor(double latDeg) {
  const LccParams& c = eurasiaParams();
  const double phi = std::clamp(latDeg, -85.0, 89.5) * DEG2RAD;
  const double m = c.mOf(phi);
  if (m < 1e-12) return 1.0;
  const double rho = WGS84_A * c.F * std::pow(c.tOf(phi), c.n);
  return (rho * c.n) / (WGS84_A * m);
}

std::pair<double, double> WorldProjection::latLonToWorld(double latDeg, double lonDeg) const {
  if (kind == ProjectionKind::LccEurasia) return lccEurasiaLatLonToWorld(latDeg, lonDeg);
  const auto [e, n] = latLonToUtm32(latDeg, lonDeg);
  return {e - originE, -(n - originN)};
}

std::pair<double, double> WorldProjection::worldToLatLon(double x, double z) const {
  if (kind == ProjectionKind::LccEurasia) return lccEurasiaWorldToLatLon(x, z);
  return utm32ToLatLon(x + originE, originN - z);
}

double WorldProjection::convergenceRad(double latDeg, double lonDeg) const {
  if (kind == ProjectionKind::LccEurasia) return lccEurasiaConvergenceRad(lonDeg);
  // First-order UTM zone 32N convergence: atan(tan(lon - 9 deg) * sin(lat)).
  const double dLam = wrapDeltaLonRad((lonDeg - 9.0) * DEG2RAD);
  return std::atan(std::tan(dLam) * std::sin(latDeg * DEG2RAD));
}

double WorldProjection::scaleFactor(double latDeg, double lonDeg) const {
  if (kind == ProjectionKind::LccEurasia) return lccEurasiaScaleFactor(latDeg);
  // Transverse Mercator scale factor k = k0 / sqrt(1 - (cos(lat) * sin(dLam))^2).
  const double dLam = wrapDeltaLonRad((lonDeg - 9.0) * DEG2RAD);
  const double c = std::cos(latDeg * DEG2RAD) * std::sin(dLam);
  const double d = std::max(1e-6, 1.0 - c * c);
  return 0.9996 / std::sqrt(d);
}

}  // namespace fs
