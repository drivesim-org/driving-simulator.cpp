// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/roadline.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"

namespace fs::ed {

namespace {

double rnd(double v) { return std::round(v * 100) / 100; }

}  // namespace

double shiftRamp(double cut) { return std::max(0.0, cut) + 6; }

std::vector<double> shiftedLine(const std::vector<double>& line, double d, double rampA, double rampB) {
  const size_t n = line.size() / 3;
  if (n < 2 || std::abs(d) < 1e-6) return line;
  const Polyline3 pl = makePolyline(line);
  const double len = pl.len;
  if (!(len > 0.5)) return line;
  // (a short road: the easing of both ends shares it)
  rampA = std::max(0.5, rampA);
  rampB = std::max(0.5, rampB);
  if (rampA + rampB > len * 0.9) {
    const double k = len * 0.9 / (rampA + rampB);
    rampA *= k;
    rampB *= k;
  }
  // the points, with one more where the easing ends (unless one lies within 0.3 m of it)
  std::vector<double> pts;
  std::vector<double> at;
  const auto put = [&](double x, double y, double z, double s) {
    pts.insert(pts.end(), {x, y, z});
    at.push_back(s);
  };
  const double marks[2] = {rampA, len - rampB};
  for (size_t i = 0; i < n; i++) {
    const double s = pl.cum[i];
    if (i > 0) {
      const double s0 = pl.cum[i - 1];
      for (const double m : marks)
        if (m > s0 + 0.3 && m < s - 0.3) {
          PolySample p;
          samplePolyline(pl, m, p);
          put(p.x, p.y, p.z, m);
        }
    }
    put(line[i * 3], line[i * 3 + 1], line[i * 3 + 2], s);
  }
  const size_t m = at.size();
  std::vector<double> out = pts;
  for (size_t i = 1; i + 1 < m; i++) {
    const double w = std::clamp(std::min(at[i] / rampA, (len - at[i]) / rampB), 0.0, 1.0);
    // (the way the line runs there: from the point before to the one after)
    double tx = pts[(i + 1) * 3] - pts[(i - 1) * 3];
    double tz = pts[(i + 1) * 3 + 2] - pts[(i - 1) * 3 + 2];
    const double l = std::hypot(tx, tz);
    if (l < 1e-9) continue;
    tx /= l;
    tz /= l;
    // (left of the way it runs: (tz, −tx), as the mesher's offsets)
    out[i * 3] = rnd(pts[i * 3] + tz * d * w);
    out[i * 3 + 2] = rnd(pts[i * 3 + 2] - tx * d * w);
  }
  return out;
}

double sideOf(const std::vector<double>& line, double x, double z) {
  if (line.size() < 6) return 0;
  const Polyline3 pl = makePolyline(line);
  PolyProjection p;
  projectOnPolyline(pl, x, z, p);
  return p.off;
}

std::vector<double> kerbLine(const std::vector<double>& line, double off) {
  std::vector<double> out;
  if (line.size() < 6) return out;
  const std::vector<double> o = offsetPolyline(line, off);
  for (size_t i = 0; i + 2 < o.size(); i += 3) out.insert(out.end(), {o[i], o[i + 2]});
  return out;
}

KerbMove kerbMoved(double width, int side, double by, double minWidth) {
  KerbMove k;
  k.width = rnd(std::max(minWidth, width + by));
  // (the other kerb stays: the middle moves half of what the width grew, towards the kerb that moved)
  k.shift = rnd((k.width - width) / 2 * (side > 0 ? 1 : -1));
  return k;
}

}  // namespace fs::ed
