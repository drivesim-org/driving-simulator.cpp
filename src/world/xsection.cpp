// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/xsection.ts @ v1.7.7
/**
 * Implementation of road cross-section lateral band computation (`sideLayout`, `sideInner`,
 * `sideOuter`), driveway kerb lowering (`drivewayFactor`), gutter widths (`gutterWidth`),
 * and dual-carriageway median tag parsing (`medianBits`).
 *
 * Key dimensional defaults:
 * - Parking depth by orientation (`parkDepth`): parallel 2.0 m, perpendicular 5.0 m, diagonal 5.3 m.
 * - Cycle lane (carriageway): 1.5 m; cycle track (beyond kerb): 1.6 m.
 * - Raised/lowered/flush kerb heights: 0.12 m / 0.03 m / 0.00 m (overridable via `kh`).
 * - Walk strip suppression threshold: `outerEdge - out > 0.3 m` (slivers <= 30 cm are omitted).
 */
#include "world/xsection.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"

namespace fs {

namespace {
/** `!v` of a field that may be missing: missing, 0 and NaN are nothing */
bool nothing(const std::optional<double>& v) { return !v || *v == 0 || *v != *v; }
bool nothing(const std::optional<int>& v) { return !v || *v == 0; }
}  // namespace

double parkDepth(int orient) { return orient == ORIENT_PERPENDICULAR ? 5.0 : orient == ORIENT_DIAGONAL ? 5.3 : 2.0; }

double parkWidth(const RoadSideJson* s) {
  if (!s || nothing(s->p)) return 0;
  return s->pw ? *s->pw : parkDepth(s->po ? *s->po : ORIENT_PARALLEL);
}

double sideInner(const RoadSideJson* s) {
  if (!s) return 0;
  const double pw = parkWidth(s);
  double w = s->c == CYCLE_LANE ? (s->cw ? *s->cw : 1.5) : 0;
  if (s->p == PARK_LANE || s->p == PARK_STREET_SIDE || s->p == PARK_SHOULDER) w += pw;
  else if (s->p == PARK_HALF_ON_KERB) w += pw / 2;
  return w;
}

double sideOuter(const RoadSideJson* s) {
  if (!s) return 0;
  const double pw = parkWidth(s);
  double w = s->p == PARK_ON_KERB ? pw : s->p == PARK_HALF_ON_KERB ? pw / 2 : 0;
  w += s->v ? *s->v : 0;
  if (s->c == CYCLE_TRACK) w += s->cw ? *s->cw : 1.6;
  return w;
}

double kerbHeight(const RoadSideJson* s) {
  // (lane H, N7: a world rule's height)
  if (s && s->kh) return *s->kh;
  const int k = s && s->k ? *s->k : 0;
  // (a kind the list does not have: the raised kerb)
  return k >= 0 && k <= 2 ? KERB_HEIGHTS[k] : KERB_HEIGHTS[0];
}

/**
 * Compute remaining kerb height fraction in `[KERB_LOWERED / kerbH, 1.0]` at station `at`
 * along a side containing lowered-kerb driveway intervals `dw = [from0, to0, from1, to1, ...]`.
 * Linearly ramps back to `1.0` over `DRIVEWAY_RAMP` (0.5 m) outside each interval; takes the
 * minimum if adjacent driveways overlap.
 */
double drivewayFactor(const RoadSideJson* s, double kerbH, double at) {
  if (!s || !s->dw || !(kerbH > KERB_HEIGHTS[KERB_LOWERED])) return 1;
  const std::vector<double>& d = *s->dw;
  // (the lowest the kerb is at that station: inside a driveway lowered, beside it up its ramp)
  double f = 1;
  const double low = KERB_HEIGHTS[KERB_LOWERED] / kerbH;
  for (size_t i = 0; i + 1 < d.size(); i += 2) {
    const double out = at < d[i] ? d[i] - at : at > d[i + 1] ? at - d[i + 1] : 0;
    if (out >= DRIVEWAY_RAMP) continue;
    f = std::min(f, low + (1 - low) * out / DRIVEWAY_RAMP);
  }
  return f;
}

bool sideIsPlain(const RoadSideJson* s) {
  if (!s) return true;
  return !(s->p || s->po || s->pw || s->pm || s->pq || s->c || s->cw || s->cr || s->ca || s->cs || s->v || s->k || s->g || s->el || s->vp ||
           s->vt || s->pt || s->ft || s->fh || s->fo || s->wm || s->kh || s->dw);
}

/**
 * Partition one side of a road (`[0, half + beyond]`) into non-overlapping lateral intervals:
 * packs parking and on-road cycle lane inward from `kerb = half` to determine `laneEdge`,
 * then packs off-road parking, verge, cycle track, and sidewalk outward to `outer = half + beyond`.
 */
SideLayout sideLayout(double half, double beyond, const RoadSideJson* s) {
  const double pw = parkWidth(s);
  const double kerb = half;
  double inner = kerb;
  std::optional<std::array<double, 2>> park;
  if (s && !nothing(s->p)) {
    if (s->p == PARK_HALF_ON_KERB) park = {kerb - pw / 2, kerb + pw / 2};
    else if (s->p == PARK_ON_KERB) park = {kerb, kerb + pw};
    else park = {kerb - pw, kerb};
    inner = jsMin(inner, (*park)[0]);
  }
  std::optional<std::array<double, 2>> cycleLane;
  if (s && s->c == CYCLE_LANE) {
    const double cw = s->cw ? *s->cw : 1.5;
    cycleLane = {inner - cw, inner};
    inner -= cw;
  }
  double out = s && (s->p == PARK_ON_KERB || s->p == PARK_HALF_ON_KERB) && park ? (*park)[1] : kerb;
  const double outerEdge = kerb + jsMax(0, beyond);
  std::optional<std::array<double, 2>> verge;
  if (s && !nothing(s->v) && *s->v > 0) {
    verge = {out, jsMin(outerEdge, out + *s->v)};
    out = (*verge)[1];
  }
  std::optional<std::array<double, 2>> track;
  if (s && s->c == CYCLE_TRACK) {
    track = {out, jsMin(outerEdge, out + (s->cw ? *s->cw : 1.6))};
    out = (*track)[1];
  }
  std::optional<std::array<double, 2>> walk;
  if (outerEdge - out > 0.3) walk = {out, outerEdge};
  SideLayout l;
  l.kerb = kerb;
  l.kerbH = beyond > 0 ? kerbHeight(s) : 0;
  l.laneEdge = inner;
  l.cycleLane = cycleLane;
  l.park = park;
  l.verge = verge;
  l.track = track;
  l.walk = walk;
  l.outer = outerEdge;
  return l;
}

double gutterWidth(const RoadSideJson* s, bool urban, double kerbH) {
  if (kerbH < 0.005 || (s && s->p == PARK_STREET_SIDE)) return 0;
  if (s && s->g) return *s->g;
  return urban && kerbH >= 0.08 ? GUTTER_DEFAULT : 0;
}

bool edgeLineOn(const RoadSideJson* s, bool byClass) { return s && s->el ? *s->el == 1 : byClass; }

int medianBits(const std::string& v) {
  if (v.empty()) return 0;
  int bits = 0;
  for (const std::string& part : split(v, ";")) {
    const std::string p = toLowerAscii(trim(part));
    if (p == "grass") bits |= MEDIAN_GRASS;
    else if (p == "parking") bits |= MEDIAN_PARKING;
    else if (p == "hedge") bits |= MEDIAN_HEDGE;
    else if (p == "trees" || p == "tree") bits |= MEDIAN_TREES;
    else if (p == "paving_stones" || p == "paved" || p == "sett" || p == "cobblestone") bits |= MEDIAN_PAVED;
  }
  return bits;
}

}  // namespace fs
