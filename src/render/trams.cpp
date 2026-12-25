// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/trams.ts @ v1.7.7
#include "render/trams.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_set>

#include "core/js.h"
#include "engine/geometries.h"
#include "platform/canvas.h"
#include "render/expvehicle.h"

namespace fs {

namespace {

using Rgb = std::array<float, 3>;
using P3 = std::array<double, 3>;

struct Livery {
  Rgb body;
  Rgb accent;
};
const Livery& liveryOf(int kind) {
  static const auto* t = new std::map<int, Livery>{
      {RAIL_TRAM, {{0.93f, 0.93f, 0.9f}, {0.1f, 0.36f, 0.68f}}},
      {RAIL_LIGHT, {{0.93f, 0.93f, 0.9f}, {0.05f, 0.52f, 0.52f}}},
      {RAIL_TRAIN, {{0.88f, 0.88f, 0.86f}, {0.68f, 0.13f, 0.12f}}},
  };
  auto it = t->find(kind);
  return it != t->end() ? it->second : t->at(RAIL_TRAM);
}
constexpr Rgb GLASS = {0.07f, 0.1f, 0.13f};
constexpr Rgb ROOF = {0.52f, 0.54f, 0.56f};
constexpr Rgb DARK = {0.12f, 0.12f, 0.13f};
constexpr Rgb LAMP = {1, 0.97f, 0.82f};
constexpr Rgb TAIL = {0.8f, 0.08f, 0.06f};
/** inside an open door: the walls of the doorway – as dark as the inside seen through the windows –, and its threshold (a metal plate) */
constexpr Rgb INSIDE = {0.075f, 0.08f, 0.085f};
constexpr Rgb SILL = {0.55f, 0.56f, 0.57f};

/** the floor of the bodies over the top of the rail (low-floor: the doors open at its height) */
constexpr double FLOOR = 0.34;

/** the height of the contact wire over the top of the rail (render/stopmodels.ts CONTACT_WIRE_HEIGHT) */
constexpr double CONTACT_WIRE_HEIGHT = 5.6;

/** Heights of the bands of a side wall: skirt, belt, windows, the band above the windows, where the roof begins. */
std::vector<double> wallBands(double top) { return {FLOOR, FLOOR + 0.62, FLOOR + 0.98, top - 1.02, top - 0.42}; }

/** how far the slanted end of a body with a driver's cab reaches back */
double capTaper(double len) { return std::min(1.5, len * 0.14); }

/**
 * The passenger doors: double plug doors with an opening this wide, a frame
 * round it in the livery's accent colour.  A leaf is this thick; opening, it
 * first comes this far out of the wall, then slides along the wall by its
 * own width, which clears the opening.
 */
constexpr double DOOR_WIDTH = 1.3;
constexpr double DOOR_FRAME = 0.07;
constexpr double LEAF_THICK = 0.04;
constexpr double LEAF_OUT = 0.07;
constexpr double LEAF_SLIDE = DOOR_WIDTH / 2;

/** How high the opening of a door reaches: to the top of the window band, but not much over two metres. */
double doorTop(const std::vector<double>& bands) { return std::min(bands[3], FLOOR + 2.25); }

/** Collects coloured triangles; flat shading comes from not sharing vertices. */
struct Tris {
  std::vector<float> pos;
  std::vector<float> col;

  void tri(const P3& a, const P3& b, const P3& c, const Rgb& colour) {
    for (const P3* p : {&a, &b, &c})
      for (double v : *p) pos.push_back(static_cast<float>(v));
    for (int i = 0; i < 3; i++) col.insert(col.end(), colour.begin(), colour.end());
  }

  /** a, b, c, d counter-clockwise seen from outside */
  void quad(const P3& a, const P3& b, const P3& c, const P3& d, const Rgb& colour) {
    tri(a, b, c, colour);
    tri(a, c, d, colour);
  }

  /** a flat face a, b, c, d (in order round it, either way) turned to look along `n` */
  void face(const P3& a, const P3& b, const P3& c, const P3& d, const P3& n, const Rgb& colour) {
    const double ux = b[0] - a[0];
    const double uy = b[1] - a[1];
    const double uz = b[2] - a[2];
    const double vx = c[0] - a[0];
    const double vy = c[1] - a[1];
    const double vz = c[2] - a[2];
    const double along = (uy * vz - uz * vy) * n[0] + (uz * vx - ux * vz) * n[1] + (ux * vy - uy * vx) * n[2];
    if (along >= 0) quad(a, b, c, d, colour);
    else quad(d, c, b, a, colour);
  }

  /** an upright box, x0…x1, y0…y1, z0…z1 */
  void box(double x0, double x1, double y0, double y1, double z0, double z1, const Rgb& colour) {
    const auto p = [](double x, double y, double z) { return P3{x, y, z}; };
    quad(p(x0, y0, z1), p(x1, y0, z1), p(x1, y1, z1), p(x0, y1, z1), colour);   // back (+z)
    quad(p(x1, y0, z0), p(x0, y0, z0), p(x0, y1, z0), p(x1, y1, z0), colour);   // front (-z)
    quad(p(x0, y0, z0), p(x0, y0, z1), p(x0, y1, z1), p(x0, y1, z0), colour);   // left
    quad(p(x1, y0, z1), p(x1, y0, z0), p(x1, y1, z0), p(x1, y1, z1), colour);   // right
    quad(p(x0, y1, z1), p(x1, y1, z1), p(x1, y1, z0), p(x0, y1, z0), colour);   // top
    quad(p(x0, y0, z0), p(x1, y0, z0), p(x1, y0, z1), p(x0, y0, z1), colour);   // bottom
  }

  GeometryPtr geometry() {
    auto g = make<BufferGeometry>();
    g->setAttribute("position", attr(std::move(pos), 3));
    g->setAttribute("color", attr(std::move(col), 3));
    g->computeVertexNormals();
    g->computeBoundingSphere();
    return g;
  }
};

/** what a stretch of a side wall between two sections of the loft is: plain wall, the frame beside a door, a door's opening */
constexpr int WALL = 0;
constexpr int FRAME = 1;
constexpr int OPENING = 2;

/**
 * The doorway behind the opening of a door on side `s` (the wall at `x`):
 * its back `depth` into the body, its sides, its ceiling, the threshold.
 * Its back and sides are cut at the levels of the wall beside them, so that
 * they meet it corner to corner.
 */
void doorway(Tris& t, int s, double x, double depth, double z, const std::vector<double>& levels, double top) {
  const double xi = x - s * depth;
  const double za = z - DOOR_WIDTH / 2;
  const double zb = z + DOOR_WIDTH / 2;
  for (size_t j = 0; j + 1 < levels.size() && levels[j + 1] <= top; j++) {
    const double y0 = levels[j];
    const double y1 = levels[j + 1];
    t.face({xi, y0, za}, {xi, y0, zb}, {xi, y1, zb}, {xi, y1, za}, {static_cast<double>(s), 0, 0}, INSIDE);
    t.face({x, y0, za}, {xi, y0, za}, {xi, y1, za}, {x, y1, za}, {0, 0, 1}, INSIDE);
    t.face({x, y0, zb}, {xi, y0, zb}, {xi, y1, zb}, {x, y1, zb}, {0, 0, -1}, INSIDE);
  }
  t.face({x, top, za}, {xi, top, za}, {xi, top, zb}, {x, top, zb}, {0, -1, 0}, INSIDE);
  t.face({x, FLOOR, za}, {xi, FLOOR, za}, {xi, FLOOR, zb}, {x, FLOOR, zb}, {0, 1, 0}, SILL);
}

/**
 * One leaf of the door at `z` on side `s` (its face in the wall at `x`),
 * shut: the one that slides towards `way` (-1 the front, 1 the back).  A
 * panel in the body colour with a window from `window` up, dark seals where
 * the leaves meet and round the edge.  `edges`: its thin sides too – a leaf
 * out of the wall shows them; shut in the wall only its face is seen.
 */
void doorLeaf(Tris& t, int s, int way, double x, double z, double top, double window, const Rgb& body, bool edges, const Rgb* skirt = nullptr) {
  const double w = DOOR_WIDTH / 2;
  /** a part of its face: across it from where the leaves meet (0) to the frame (w), and from y0 up to y1 */
  const auto part = [&](double u0, double u1, double y0, double y1, const Rgb& colour) {
    const double a = z + way * u0;
    const double b = z + way * u1;
    t.face({x, y0, a}, {x, y0, b}, {x, y1, b}, {x, y1, a}, {static_cast<double>(s), 0, 0}, colour);
  };
  const double seal = 0.03;
  const double rim = 0.025;
  const double stile = 0.06;
  const double head = top - rim - 0.1;
  part(0, seal, FLOOR, top, DARK);
  part(w - rim, w, FLOOR, top, DARK);
  part(seal, w - rim, top - rim, top, DARK);
  if (skirt) {
    const double skirtTop = std::min(window, FLOOR + 0.62);
    part(seal, w - rim, FLOOR, skirtTop, *skirt);
    if (window > skirtTop) part(seal, w - rim, skirtTop, window, body);
  } else {
    part(seal, w - rim, FLOOR, window, body);
  }
  part(seal, w - rim, head, top - rim, body);
  part(seal, seal + stile, window, head, body);
  part(w - rim - stile, w - rim, window, head, body);
  part(seal + stile, w - rim - stile, window, head, GLASS);
  if (!edges) return;
  const double xi = x - s * LEAF_THICK;
  const double zb = z + way * w;
  t.face({x, top, z}, {xi, top, z}, {xi, top, zb}, {x, top, zb}, {0, 1, 0}, DARK);
  t.face({x, FLOOR, z}, {xi, FLOOR, z}, {xi, FLOOR, zb}, {x, FLOOR, zb}, {0, -1, 0}, DARK);
  t.face({x, FLOOR, z}, {xi, FLOOR, z}, {xi, top, z}, {x, top, z}, {0, 0, static_cast<double>(-way)}, DARK);
  t.face({x, FLOOR, zb}, {xi, FLOOR, zb}, {xi, top, zb}, {x, top, zb}, {0, 0, static_cast<double>(way)}, DARK);
}

/**
 * One car body.  Local frame like every vehicle of the game: x right, y up
 * from the top of the rail, the front towards -z.  `role` (sim/rail.ts
 * carLayout): a driver's cab at its front or back end – both on a unit of
 * one section –, whether its lamps are those of the end of the whole
 * consist, bellows to the next section, a trailer car.  `mode`: its doors
 * ('none' | 'shut' | 'open').
 */
GeometryPtr buildCar(const Consist& c, int kind, const CarRole& role, bool coupler, const std::string& mode) {
  Tris t;
  // Match the DriveSim Transit / KVG low-floor palette on trailer cars so a Beiwagen blends seamlessly behind 3D GLB motor units.
  const Rgb body = role.trailer ? Rgb{0.94f, 0.95f, 0.96f} : liveryOf(kind).body;
  const Rgb accent = (role.trailer && kind == RAIL_TRAM) ? Rgb{0.08f, 0.38f, 0.70f} : liveryOf(kind).accent;
  const Rgb roofCol = role.trailer ? Rgb{0.76f, 0.78f, 0.80f} : ROOF;
  const Rgb stripeCol = (kind == RAIL_LIGHT) ? Rgb{0.45f, 0.78f, 0.78f} : Rgb{0.46f, 0.73f, 0.91f};
  const double hw = c.width / 2;
  const double L = role.len;
  const bool bellows = role.bellows;
  const double floor = FLOOR;
  const double top = c.height;
  // heights of the bands of the side wall: skirt, belt, windows, band above the windows
  const std::vector<double> bands = wallBands(top);
  const std::array<Rgb, 4> sideColours = {accent, body, GLASS, body};
  // The doors: where along the body (none on the plain body).  The wall is cut at the top of
  // their openings and of their frames too – all along the body, so that the stretches of the
  // wall meet corner to corner and no crack opens between them.
  std::vector<double> doors;
  if (mode != "none")
    for (const DoorPlace& d : carDoors(role))
      if (d.side > 0) doors.push_back(d.z);
  const double opening = doorTop(bands);
  const double frameTop = std::min(opening + DOOR_FRAME, bands[4]);
  std::vector<double> levels = bands;
  if (!doors.empty()) {
    std::set<double> all(bands.begin(), bands.end());
    all.insert(opening);
    all.insert(frameTop);
    levels.assign(all.begin(), all.end());
  }
  // the band of each piece of the side wall between two levels (0 skirt … 3 above the windows)
  std::vector<int> bandOf;
  for (size_t li = 0; li + 1 < levels.size(); li++) {
    const double y = levels[li];
    size_t j = 0;
    while (j + 1 < bands.size() - 1 && bands[j + 1] <= y) j++;
    bandOf.push_back(static_cast<int>(j));
  }

  /** the outline of the body at a place along the car: points from the lower left over the roof to the lower right */
  const auto section = [&](double z, double squeeze, double drop) {
    const double w = hw * squeeze;
    std::vector<P3> pts;
    for (double y : levels) pts.push_back({-w, y - (y > floor + 1 ? drop * ((y - floor) / (top - floor)) : 0), z});
    pts.push_back({-w * 0.84, top - drop, z});
    pts.push_back({w * 0.84, top - drop, z});
    for (size_t i = levels.size(); i-- > 0;) {
      const double y = levels[i];
      pts.push_back({w, y - (y > floor + 1 ? drop * ((y - floor) / (top - floor)) : 0), z});
    }
    return pts;
  };
  // faces between two sections, in the order of the outline: the band of each (4 the edge of the roof, 5 its top) and its colour
  std::vector<int> segBand = bandOf;
  segBand.insert(segBand.end(), {4, 5, 4});
  segBand.insert(segBand.end(), bandOf.rbegin(), bandOf.rend());
  std::vector<Rgb> colours;
  for (int b : segBand) colours.push_back(b < 4 ? sideColours[static_cast<size_t>(b)] : roofCol);
  const size_t nSide = levels.size() - 1;
  // Open: in each opening a shallow doorway on the active side(s) only, so closed-side walls stay solid.
  const bool openL = (mode == "open" || mode == "openL");
  const bool openR = (mode == "open" || mode == "openR");
  const auto loft = [&](const std::vector<P3>& a, const std::vector<P3>& b, int stretch) {
    for (size_t i = 0; i + 1 < a.size(); i++) {
      Rgb colour = colours[i];
      if (stretch != WALL && (i < nSide || i >= nSide + 3)) {
        // a side wall at a door: i < nSide is left (-X), i >= nSide + 3 is right (+X)
        const bool isLeftWall = i < nSide;
        const bool sideOpen = isLeftWall ? openL : openR;
        const double y1 = levels[(isLeftWall ? i : 2 * nSide + 2 - i) + 1];
        if (stretch == OPENING && sideOpen && y1 <= opening) continue;
        if (y1 <= frameTop) colour = accent;
      }
      t.quad(a[i], a[i + 1], b[i + 1], b[i], colour);
    }
    // the floor
    t.quad(a[a.size() - 1], a[0], b[0], b[b.size() - 1], DARK);
  };
  /** close the body at an end; `front`: the end looks towards -z; `painted`: exterior end wall (cab or trailer); `cab`: glazed full windshield */
  const auto cap = [&](const std::vector<P3>& s, bool front, bool painted, bool cab) {
    const size_t n = s.size();
    const P3 mid = {0, (floor + top) / 2, s[0][2]};
    for (size_t i = 0; i + 1 < n; i++) {
      // a driver's end has windscreen across bands 2..3; a trailer end has a panoramic window in band 2 and painted header in band 3
      const int band = segBand[i];
      const Rgb colour = !painted
                             ? DARK
                             : (band == 2 || (cab && band == 3))
                                   ? GLASS
                                   : (band == 1 || band == 3)
                                         ? body
                                         : band == 0
                                               ? accent
                                               : roofCol;
      if (front) t.tri(mid, s[i], s[i + 1], colour);
      else t.tri(mid, s[i + 1], s[i], colour);
    }
    if (front) t.tri(mid, s[n - 1], s[0], DARK);
    else t.tri(mid, s[0], s[n - 1], DARK);
  };

  const double z0 = -L / 2;
  const double z1 = L / 2;
  const double taper = capTaper(L);
  const double half = DOOR_WIDTH / 2;
  const double trailerTaper = std::min(0.45, L * 0.04);
  const bool bevelTrailer = role.trailer && trailerTaper > 0.05 &&
                            (doors.empty() || (z0 + trailerTaper < doors.front() - half - DOOR_FRAME - 0.05 && z1 - trailerTaper > doors.back() + half + DOOR_FRAME + 0.05));
  // the sections along the body: where, how much narrower and lower than the body it is there (at a
  // slanted cab end), and what the stretch of wall that begins there is (WALL, FRAME, OPENING)
  struct Station {
    double z, squeeze, drop;
    int stretch;
  };
  std::vector<Station> stations;
  if (role.front) {
    stations.push_back({z0, 0.8, 0.3, WALL});
    stations.push_back({z0 + taper, 1, 0, WALL});
  } else if (bevelTrailer) {
    stations.push_back({z0, 0.94, 0.08, WALL});
    stations.push_back({z0 + trailerTaper, 1, 0, WALL});
  } else stations.push_back({z0, 1, 0, WALL});
  for (double z : doors) {
    stations.push_back({z - half - DOOR_FRAME, 1, 0, FRAME});
    stations.push_back({z - half, 1, 0, OPENING});
    stations.push_back({z + half, 1, 0, FRAME});
    stations.push_back({z + half + DOOR_FRAME, 1, 0, WALL});
  }
  if (role.back) {
    stations.push_back({z1 - taper, 1, 0, WALL});
    stations.push_back({z1, 0.8, 0.3, WALL});
  } else if (bevelTrailer) {
    stations.push_back({z1 - trailerTaper, 1, 0, WALL});
    stations.push_back({z1, 0.94, 0.08, WALL});
  } else stations.push_back({z1, 1, 0, WALL});
  std::vector<std::vector<P3>> sections;
  for (const Station& st : stations) sections.push_back(section(st.z, st.squeeze, st.drop));
  // (lofting from the front to the back keeps the faces looking outwards)
  for (size_t i = 0; i + 1 < sections.size(); i++) loft(sections[i + 1], sections[i], stations[i].stretch);
  cap(sections[0], true, role.front || role.trailer, role.front);
  cap(sections.back(), false, role.back || role.trailer, role.back);

  // Open: in each opening on the active side(s) a shallow doorway; on shut side(s) solid closed leaves.
  const double depth = hw * 0.25;
  const Rgb* leafSkirt = role.trailer ? &accent : nullptr;
  for (double z : doors) {
    for (int s : {-1, 1}) {
      const bool sideOpen = (s < 0) ? openL : openR;
      if (sideOpen) {
        doorway(t, s, s * hw, depth, z, levels, opening);
        continue;
      }
      const double xb = s * (hw - depth);
      t.face({xb, floor, z - half}, {xb, floor, z + half}, {xb, opening, z + half}, {xb, opening, z - half}, {static_cast<double>(s), 0, 0}, INSIDE);
      for (int way : {-1, 1}) doorLeaf(t, s, way, s * hw, z, opening, bands[1], body, false, leafSkirt);
    }
  }

  // lamps: white ahead, red behind at the ends of the whole consist – dark at a cab that faces a coupled unit
  const auto lamps = [&](double z, const Rgb& colour, double out) {
    for (int side : {-1, 1}) {
      const double x = side * hw * 0.5;
      t.box(x - 0.16, x + 0.16, floor + 0.66, floor + 0.86, std::min(z, z + out), std::max(z, z + out), colour);
    }
  };
  if (role.front) lamps(z0, role.lampsFront ? LAMP : DARK, -0.03);
  if (role.back || (role.trailer && role.lampsBack)) lamps(z1, role.lampsBack ? TAIL : DARK, 0.03);

  if (role.trailer) {
    // Low-floor passenger Beiwagen trim: side livery stripes, panoramic window mullions, bumpers, roof shroud, and detailed wheelsets.
    const double wallA = z0 + (bevelTrailer ? trailerTaper : 0.02);
    const double wallB = z1 - (bevelTrailer ? trailerTaper : 0.02);
    std::vector<std::pair<double, double>> wallSpans;
    double cur = wallA;
    for (double dz : doors) {
      const double da = dz - half - DOOR_FRAME - 0.01;
      const double db = dz + half + DOOR_FRAME + 0.01;
      if (da > cur + 0.05) wallSpans.emplace_back(cur, da);
      cur = std::max(cur, db);
    }
    if (wallB > cur + 0.05) wallSpans.emplace_back(cur, wallB);
    for (int s : {-1, 1}) {
      const double xo = s * (hw + 0.008);
      for (const auto& [za, zb] : wallSpans) {
        // Pale sky-blue belt pinstripe just above the dark blue skirt
        t.face({xo, bands[1], za}, {xo, bands[1], zb}, {xo, bands[1] + 0.11, zb}, {xo, bands[1] + 0.11, za}, {static_cast<double>(s), 0, 0}, stripeCol);
        // Thin accent stripe above the windows
        t.face({xo, bands[3] + 0.08, za}, {xo, bands[3] + 0.08, zb}, {xo, bands[3] + 0.16, zb}, {xo, bands[3] + 0.16, za}, {static_cast<double>(s), 0, 0}, accent);
        // Dark vertical window mullions dividing the glass into modern passenger bays
        const double span = zb - za;
        const int bays = std::max(1, static_cast<int>(std::round(span / 1.55)));
        for (int b = 1; b < bays; ++b) {
          const double zm = za + (span * b) / bays;
          t.face({xo, bands[2], zm - 0.045}, {xo, bands[2], zm + 0.045}, {xo, bands[3], zm + 0.045}, {xo, bands[3], zm - 0.045}, {static_cast<double>(s), 0, 0}, DARK);
        }
      }
    }
    // Front & rear bumpers, end pinstripe, corner marker/turn lamps
    const double endW = hw * (bevelTrailer ? 0.92 : 0.98);
    t.box(-endW, endW, floor, floor + 0.28, z0 - 0.08, z0 + 0.02, DARK);
    t.box(-endW, endW, floor, floor + 0.28, z1 - 0.02, z1 + 0.08, DARK);
    t.face({-endW, bands[1], z0 - 0.012}, {endW, bands[1], z0 - 0.012}, {endW, bands[1] + 0.11, z0 - 0.012}, {-endW, bands[1] + 0.11, z0 - 0.012}, {0, 0, -1}, stripeCol);
    t.face({-endW, bands[1], z1 + 0.012}, {endW, bands[1], z1 + 0.012}, {endW, bands[1] + 0.11, z1 + 0.012}, {-endW, bands[1] + 0.11, z1 + 0.012}, {0, 0, 1}, stripeCol);
    const Rgb amber = {0.95f, 0.58f, 0.08f};
    for (int side : {-1, 1}) {
      const double xm = side * endW * 0.78;
      t.box(xm - 0.09, xm + 0.09, floor + 0.68, floor + 0.84, z0 - 0.03, z0, LAMP);
      t.box(xm - 0.09, xm + 0.09, floor + 0.68, floor + 0.84, z1, z1 + 0.03, amber);
    }
    // Modern low-profile white side roof fairings & compact HVAC pod (no pantograph on an unpowered Beiwagen)
    const double roofZ = L * 0.40;
    for (int side : {-1, 1}) {
      const double x0 = side > 0 ? hw * 0.68 : -hw * 0.80;
      const double x1 = side > 0 ? hw * 0.80 : -hw * 0.68;
      t.box(x0, x1, top - 0.02, top + 0.14, -roofZ, roofZ, body);
    }
    t.box(-hw * 0.48, hw * 0.48, top, top + 0.20, -1.25, 1.25, ROOF);
    // Detailed twin-axle bogies with axle boxes, steel wheels, and central underframe box
    const Rgb rim = {0.62f, 0.65f, 0.68f};
    for (double k : {-0.34, 0.34}) {
      const double bz = k * L;
      t.box(-hw * 0.76, hw * 0.76, 0.06, floor + 0.08, bz - 1.15, bz + 1.15, DARK);
      for (double az : {-0.72, 0.72}) {
        for (int side : {-1, 1}) {
          const double wx0 = side > 0 ? hw * 0.56 : -hw * 0.80;
          const double wx1 = side > 0 ? hw * 0.80 : -hw * 0.56;
          t.box(wx0, wx1, 0.02, 0.46, bz + az - 0.26, bz + az + 0.26, DARK);
          const double hx0 = side > 0 ? hw * 0.76 : -hw * 0.82;
          const double hx1 = side > 0 ? hw * 0.82 : -hw * 0.76;
          t.box(hx0, hx1, 0.14, 0.34, bz + az - 0.12, bz + az + 0.12, rim);
        }
      }
    }
    t.box(-hw * 0.56, hw * 0.56, 0.22, floor + 0.04, -1.7, 1.7, DARK);
  } else {
    // running gear
    for (double k : {-0.36, 0.36}) t.box(-hw * 0.72, hw * 0.72, 0.02, floor + 0.08, k * L - 1.05, k * L + 1.05, DARK);
    // what sits on the roof (a trailer car has no equipment up there)
    t.box(-hw * 0.55, hw * 0.55, top, top + 0.26, -L * 0.28, L * 0.28, ROOF);
  }
  // the coupler to the next unit or the trailer (rendered dynamically by CarParts::coupler so 3D GLB & procedural units stay joined)
  (void)bellows;
  if (coupler) t.box(-0.18, 0.18, floor + 0.2, floor + 0.5, z1, z1 + c.couple.value_or(1.3), DARK);
  return t.geometry();
}

GeometryPtr buildCoupler() {
  Tris t;
  // Unit-length Scharfenberg automatic coupling bar centered at z in [-0.5, +0.5], scaled along Z to exact bumper-to-bumper span.
  t.box(-0.075, 0.075, FLOOR + 0.22, FLOOR + 0.35, -0.50, 0.50, DARK);
  const Rgb steel = {0.22f, 0.23f, 0.25f};
  t.box(-0.18, 0.18, FLOOR + 0.16, FLOOR + 0.42, -0.14, 0.14, steel);
  t.box(-0.13, 0.13, FLOOR + 0.42, FLOOR + 0.50, -0.09, 0.09, DARK);
  t.box(-0.14, 0.14, FLOOR + 0.18, FLOOR + 0.39, -0.49, -0.40, DARK);
  t.box(-0.14, 0.14, FLOOR + 0.18, FLOOR + 0.39, 0.40, 0.49, DARK);
  t.box(-0.04, 0.04, FLOOR + 0.10, FLOOR + 0.16, -0.36, 0.36, Rgb{0.07f, 0.07f, 0.08f});
  return t.geometry();
}

GeometryPtr buildBellows(const Consist& c) {
  Tris t;
  const double hw = c.width * 0.42;
  const double halfL = (c.gap + 0.34) * 0.5;
  // Ribbed dark accordion folds spanning the joint between articulated car sections
  const int ribs = 5;
  for (int i = 0; i < ribs; i++) {
    const double z0 = -halfL + (2.0 * halfL * i) / ribs;
    const double z1 = -halfL + (2.0 * halfL * (i + 1)) / ribs;
    const double zm = 0.5 * (z0 + z1);
    const double wOut = hw;
    const double wIn = hw * 0.94;
    const Rgb col = (i % 2 == 0) ? DARK : Rgb{0.17f, 0.17f, 0.18f};
    t.box(-wOut, wOut, FLOOR + 0.10, c.height - 0.24, z0, zm, col);
    t.box(-wIn, wIn, FLOOR + 0.12, c.height - 0.26, zm, z1, DARK);
  }
  return t.geometry();
}

/** The leaves of the doors of a body on side `side` that slide towards `way`, shut: one mesh moves them all. */
GeometryPtr buildLeaves(const Consist& c, int kind, const CarRole& role, int side, int way) {
  Tris t;
  const Rgb body = role.trailer ? Rgb{0.94f, 0.95f, 0.96f} : liveryOf(kind).body;
  const Rgb accent = (role.trailer && kind == RAIL_TRAM) ? Rgb{0.08f, 0.38f, 0.70f} : liveryOf(kind).accent;
  const Rgb* skirt = role.trailer ? &accent : nullptr;
  const std::vector<double> bands = wallBands(c.height);
  for (const DoorPlace& d : carDoors(role))
    if (d.side == side) doorLeaf(t, side, way, (side * c.width) / 2, d.z, doorTop(bands), bands[1], body, true, skirt);
  return t.geometry();
}

/** the four groups of leaves of a body: (side, way) – left and right, sliding to the front and to the back */
constexpr std::array<std::array<int, 2>, 4> LEAF_GROUPS = {{{-1, -1}, {-1, 1}, {1, -1}, {1, 1}}};

double ease(double x) { return x <= 0 ? 0 : x >= 1 ? 1 : x * x * (3 - 2 * x); }

/** The roof of a body and the top of its roof equipment, where a pantograph stands. */
constexpr double PANTO_FOOT = 0.26;

std::string bit(bool b) { return b ? "1" : "0"; }

double wrapAngle(double a) {
  while (a > PI) a -= PI * 2.0;
  while (a < -PI) a += PI * 2.0;
  return a;
}

Matrix4 composeRigidPose(const Vector3& pos, double pitch, double yaw) {
  Quaternion q;
  q.setFromEuler(Euler(pitch, yaw, 0.0, Euler::YXZ));
  Matrix4 m;
  m.compose(pos, q, Vector3(1.0, 1.0, 1.0));
  return m;
}

Vector3 rigidBackDir(double pitch, double yaw) {
  const double cp = std::cos(pitch);
  return Vector3(std::sin(yaw) * cp, -std::sin(pitch), std::cos(yaw) * cp);
}

Vector3 carEndWorld(const RailCar& car, double signedHalfLen) {
  Vector3 p(car.x, car.y, car.z);
  p.addScaledVector(rigidBackDir(car.pitch, car.yaw), signedHalfLen);
  return p;
}

struct TramSectionPoses {
  bool valid = false;
  Vector3 oA, oB, oC, oJ1, oJ2;
  double yawA = 0, pitchA = 0;
  double yawB = 0, pitchB = 0;
  double yawC = 0, pitchC = 0;
  double yawJ1 = 0, pitchJ1 = 0;
  double yawJ2 = 0, pitchJ2 = 0;
  std::array<double, 4> bogieSteer{0, 0, 0, 0};
};

TramSectionPoses solveTramSections(const RailVehicle& v, double unitStart, bool isN8c) {
  TramSectionPoses out;
  if (v.trail.count < 4) return out;

  const auto samplePt = [&](double d, Vector3& p) -> bool {
    double x = 0, y = 0, z = 0;
    if (!railTrailSample(v, d, x, y, z)) return false;
    p.set(x, y, z);
    return true;
  };
  const auto tangentYaw = [&](double d, double fallbackYaw) -> double {
    Vector3 pF, pR;
    if (!samplePt(std::max(0.0, d - 0.9), pF) || !samplePt(d + 0.9, pR)) return fallbackYaw;
    const double fx = pF.x - pR.x, fz = pF.z - pR.z;
    return std::hypot(fx, fz) > 1e-5 ? std::atan2(-fx, -fz) : fallbackYaw;
  };
  const auto dirToAngles = [](const Vector3& fwd, double& yaw, double& pitch) {
    const double flat = std::hypot(fwd.x, fwd.z);
    if (flat > 1e-6) {
      yaw = std::atan2(-fwd.x, -fwd.z);
      pitch = std::atan2(fwd.y, flat);
    }
  };

  const double halfLen = isN8c ? 13.80 : 14.42;
  const double zJ1 = isN8c ? -3.20 : -3.85;
  const double zJ2 = isN8c ? +3.20 : +3.85;
  Vector3 fwdA, fwdB, fwdC, j1, j2;

  if (isN8c) {
    // DUEWAG N8C: 4 bogies all ride directly on rails (Bogie1=-9.60, Jacobs2=-3.20, Jacobs3=+3.20, Bogie4=+9.60).
    const double s1 = unitStart + (halfLen - 9.60);
    const double s2 = unitStart + (halfLen - 3.20);
    const double s3 = unitStart + (halfLen + 3.20);
    const double s4 = unitStart + (halfLen + 9.60);
    Vector3 p1, p2, p3, p4;
    if (!samplePt(s1, p1) || !samplePt(s2, p2) || !samplePt(s3, p3) || !samplePt(s4, p4)) return out;
    fwdB.subVectors(p2, p3);
    if (fwdB.lengthSq() < 1e-6) return out;
    fwdB.normalize();
    out.oB.addVectors(p2, p3).multiplyScalar(0.5);
    // Pin joint endpoints exactly onto Section B's rigid length so Sections A & C meet B with zero seam gap.
    j1.copy(out.oB).addScaledVector(fwdB, -zJ1);
    j2.copy(out.oB).addScaledVector(fwdB, -zJ2);
    fwdA.subVectors(p1, j1);
    fwdC.subVectors(j2, p4);
    if (fwdA.lengthSq() < 1e-6 || fwdC.lengthSq() < 1e-6) return out;
    fwdA.normalize();
    fwdC.normalize();
    out.oA.copy(j1).addScaledVector(fwdA, zJ1);
    out.oC.copy(j2).addScaledVector(fwdC, zJ2);
    dirToAngles(fwdA, out.yawA, out.pitchA);
    dirToAngles(fwdB, out.yawB, out.pitchB);
    dirToAngles(fwdC, out.yawC, out.pitchC);
    Vector3 fwdJ1 = fwdA.clone().add(fwdB);
    Vector3 fwdJ2 = fwdB.clone().add(fwdC);
    fwdJ1 = fwdJ1.lengthSq() > 1e-6 ? fwdJ1.normalize() : fwdB;
    fwdJ2 = fwdJ2.lengthSq() > 1e-6 ? fwdJ2.normalize() : fwdB;
    dirToAngles(fwdJ1, out.yawJ1, out.pitchJ1);
    dirToAngles(fwdJ2, out.yawJ2, out.pitchJ2);
    out.oJ1.copy(j1).addScaledVector(fwdJ1, zJ1);
    out.oJ2.copy(j2).addScaledVector(fwdJ2, zJ2);
    out.bogieSteer[0] = std::clamp(wrapAngle(tangentYaw(s1, out.yawA) - out.yawA), -0.45, 0.45);
    out.bogieSteer[1] = std::clamp(wrapAngle(tangentYaw(s2, out.yawJ1) - out.yawJ1), -0.45, 0.45);
    out.bogieSteer[2] = std::clamp(wrapAngle(tangentYaw(s3, out.yawJ2) - out.yawJ2), -0.45, 0.45);
    out.bogieSteer[3] = std::clamp(wrapAngle(tangentYaw(s4, out.yawC) - out.yawC), -0.45, 0.45);
  } else {
    // DUEWAG NGT6C: Section B rides on central EEF bogie (z=0), Section A spans Bogie A (z=-10.20) to Joint 1 (-3.85),
    // and Section C spans Joint 2 (+3.85) to Bogie C (z=+10.20).
    const double sA = unitStart + (halfLen - 10.20);
    const double sB = unitStart + halfLen;
    const double sC = unitStart + (halfLen + 10.20);
    Vector3 pA, pBf, pBr, pBm, pC;
    if (!samplePt(sA, pA) || !samplePt(std::max(0.0, sB - 1.5), pBf) || !samplePt(sB + 1.5, pBr) || !samplePt(sB, pBm) || !samplePt(sC, pC)) return out;
    fwdB.subVectors(pBf, pBr);
    if (fwdB.lengthSq() < 1e-6) return out;
    fwdB.normalize();
    out.oB.copy(pBm);
    j1.copy(out.oB).addScaledVector(fwdB, -zJ1);
    j2.copy(out.oB).addScaledVector(fwdB, -zJ2);
    fwdA.subVectors(pA, j1);
    fwdC.subVectors(j2, pC);
    if (fwdA.lengthSq() < 1e-6 || fwdC.lengthSq() < 1e-6) return out;
    fwdA.normalize();
    fwdC.normalize();
    out.oA.copy(j1).addScaledVector(fwdA, zJ1);
    out.oC.copy(j2).addScaledVector(fwdC, zJ2);
    dirToAngles(fwdA, out.yawA, out.pitchA);
    dirToAngles(fwdB, out.yawB, out.pitchB);
    dirToAngles(fwdC, out.yawC, out.pitchC);
    Vector3 fwdJ1 = fwdA.clone().add(fwdB);
    Vector3 fwdJ2 = fwdB.clone().add(fwdC);
    fwdJ1 = fwdJ1.lengthSq() > 1e-6 ? fwdJ1.normalize() : fwdB;
    fwdJ2 = fwdJ2.lengthSq() > 1e-6 ? fwdJ2.normalize() : fwdB;
    dirToAngles(fwdJ1, out.yawJ1, out.pitchJ1);
    dirToAngles(fwdJ2, out.yawJ2, out.pitchJ2);
    out.oJ1.copy(j1).addScaledVector(fwdJ1, zJ1);
    out.oJ2.copy(j2).addScaledVector(fwdJ2, zJ2);
    out.bogieSteer[0] = std::clamp(wrapAngle(tangentYaw(sA, out.yawA) - out.yawA), -0.45, 0.45);
    out.bogieSteer[1] = std::clamp(wrapAngle(tangentYaw(sB, out.yawB) - out.yawB), -0.45, 0.45);
    out.bogieSteer[2] = std::clamp(wrapAngle(tangentYaw(sC, out.yawC) - out.yawC), -0.45, 0.45);
    out.bogieSteer[3] = 0.0;
  }
  out.valid = true;
  return out;
}

}  // namespace

bool tramFrontSectionPose(const RailVehicle& v, bool isN8c, double& x, double& y, double& z, double& yaw, double& pitch) {
  const TramSectionPoses sp = solveTramSections(v, 0.0, isN8c);
  if (!sp.valid) return false;
  // Nominal proxy center sits 4.70 m behind the front nose so `TramCab::eye` (z=-3.55) aligns inside `Cab_A_Root`.
  const double halfLen = isN8c ? 13.80 : 14.42;
  const double zLocal = -(halfLen - 4.70);
  const Matrix4 wA = composeRigidPose(sp.oA, sp.pitchA, sp.yawA);
  Vector3 pt(0.0, 0.0, zLocal);
  pt.applyMatrix4(wA);
  x = pt.x;
  y = pt.y;
  z = pt.z;
  yaw = sp.yawA;
  pitch = sp.pitchA;
  return true;
}

std::vector<DoorPlace> carDoors(const CarRole& role) {
  const double L = role.len;
  const double taper = capTaper(L);
  // the straight part of the side wall, between the slanted cab ends
  const double from = -L / 2 + (role.front ? taper : 0);
  const double to = L / 2 - (role.back ? taper : 0);
  const double half = DOOR_WIDTH / 2 + DOOR_FRAME;
  std::vector<DoorPlace> out;
  for (double k : {-0.25, 0.25}) {
    const double z = k * L;
    if (z - half < from + 0.05 || z + half > to - 0.05 || std::abs(z) < half + 0.05) continue;
    for (int side : {-1, 1}) out.push_back(DoorPlace{z, side, DOOR_WIDTH});
  }
  return out;
}

RailActors::RailActors() : group(make<Group>()), material_(lambert({.vertexColors = true})) {
  group->name = "rail vehicles";
  // A pantograph in two parts: the frame of arms, one metre high (it is stretched to the height the
  // pantograph stands at), and the head with the collector bow that slides along the wire (moved to
  // the top of the arms).
  Tris a;
  // the lower and upper arm, seen from the side a flat "Z" – as two bars rising from the frame
  a.box(-0.05, 0.05, 0, 1, -0.62, -0.52, DARK);
  a.box(-0.05, 0.05, 0, 1, 0.22, 0.32, DARK);
  a.box(-0.45, 0.45, 0, 0.05, -0.7, 0.4, DARK);
  Tris h;
  h.box(-0.78, 0.78, 0, 0.07, -0.08, 0.08, DARK);
  h.box(-0.05, 0.05, -0.06, 0, -0.6, 0.3, DARK);
  pantoArm_ = a.geometry();
  pantoHead_ = h.geometry();
  couplerGeo_ = buildCoupler();
  displayGeo_ = planeGeometry(1.7, 0.32);
}

void RailActors::detail(bool on) {
  if (on == detailOn_) return;
  detailOn_ = on;
  for (auto& [id, s] : shown_) group->remove(s.g);
  shown_.clear();
  showing_.clear();
  if (!on) doorGeometries_.clear();
}

GeometryPtr RailActors::carGeometry(const Consist& c, int kind, const CarRole& role, bool coupler, const std::string& mode) {
  const std::string key = std::to_string(kind) + ":" + jsStr(role.len) + ":" + bit(role.front) + bit(role.back) + bit(role.lampsFront) + bit(role.lampsBack) + bit(role.trailer) + bit(role.bellows) + bit(coupler);
  auto& cache = mode == "none" ? geometries_ : doorGeometries_;
  const std::string k = mode == "none" ? key : key + ":" + mode;
  auto it = cache.find(k);
  if (it != cache.end()) return it->second;
  GeometryPtr g = buildCar(c, kind, role, coupler, mode);
  cache[k] = g;
  return g;
}

GeometryPtr RailActors::bellowsGeometry(const Consist& c) {
  const std::string k = "bellows:" + jsStr(c.width) + ":" + jsStr(c.height) + ":" + jsStr(c.gap);
  auto it = geometries_.find(k);
  if (it != geometries_.end()) return it->second;
  GeometryPtr g = buildBellows(c);
  geometries_[k] = g;
  return g;
}

GeometryPtr RailActors::leafGeometry(const Consist& c, int kind, const CarRole& role, int side, int way) {
  const std::string key = std::to_string(kind) + ":" + jsStr(role.len) + ":" + bit(role.front) + bit(role.back) + bit(role.trailer) + ":leaves" + std::to_string(side) + std::to_string(way);
  auto it = doorGeometries_.find(key);
  if (it != doorGeometries_.end()) return it->second;
  GeometryPtr g = buildLeaves(c, kind, role, side, way);
  doorGeometries_[key] = g;
  return g;
}

MaterialPtr RailActors::displayMaterial(const std::string& text) {
  auto it = displays_.find(text);
  if (it != displays_.end()) return it->second;
  const Canvas c(512, 96);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#0b0b0b");
  g.fillRect(0, 0, 512, 96);
  g.fillStyle("#ffb21a");
  g.font("bold 56px \"Arial Narrow\", Arial, sans-serif");
  g.textBaseline("middle");
  const size_t nl = text.find('\n');
  const std::string ref = text.substr(0, nl);
  std::string rest = nl == std::string::npos ? "" : text.substr(nl + 1);
  std::replace(rest.begin(), rest.end(), '\n', ' ');
  g.textAlign("left");
  g.fillText(ref, 14, 50, 110);
  g.textAlign("left");
  g.font("bold 46px \"Arial Narrow\", Arial, sans-serif");
  g.fillText(rest, 140, 50, 360);
  TexturePtr tex = canvasTexture(c);
  tex->srgb = true;
  tex->anisotropy = 4;
  MaterialPtr m = basic({.map = tex});
  displays_[text] = m;
  return m;
}

TexturePtr RailActors::displayTextureGltf(const std::string& text) {
  auto it = gltfDisplays_.find(text);
  if (it != gltfDisplays_.end()) return it->second;
  const Canvas c(512, 96);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#0b0b0b");
  g.fillRect(0, 0, 512, 96);
  if (!text.empty()) {
    g.fillStyle("#ffb21a");
    g.textBaseline("middle");
    const size_t nl = text.find('\n');
    const std::string ref = text.substr(0, nl);
    std::string rest = nl == std::string::npos ? "" : text.substr(nl + 1);
    std::replace(rest.begin(), rest.end(), '\n', ' ');
    if (rest.empty()) {
      g.font("bold 60px \"Arial Narrow\", Arial, sans-serif");
      g.textAlign("center");
      g.fillText(ref, 256, 50, 480);
    } else {
      g.font("bold 62px \"Arial Narrow\", Arial, sans-serif");
      g.textAlign("left");
      g.fillText(ref, 16, 50, 116);
      g.font("bold 44px \"Arial Narrow\", Arial, sans-serif");
      g.fillText(rest, 142, 50, 356);
    }
  }
  TexturePtr tex = canvasTexture(c);
  // glTF meshes (`led_front_8`, `led_side_8`, `matrix_front`, `matrix_side`) use top-left UV origin (`v=0` top).
  tex->flipY = false;
  tex->srgb = true;
  tex->anisotropy = 4;
  gltfDisplays_[text] = tex;
  return tex;
}

void RailActors::placeLeaves(Shown& s, double open, int doorSide) {
  const double out = LEAF_OUT * ease(open / 0.25);
  // (sliding starts when a leaf is clear of the wall)
  const double slide = LEAF_SLIDE * ease((open - 0.2) / 0.8);
  for (CarParts& p : s.cars) {
    if (!p.doors) continue;
    if (open <= 0) {
      p.mesh->geometry = p.doors->shut;
    } else if (doorSide > 0) {
      p.mesh->geometry = p.doors->openR;
    } else if (doorSide < 0) {
      p.mesh->geometry = p.doors->openL;
    } else {
      p.mesh->geometry = p.doors->open;
    }
    for (size_t k = 0; k < LEAF_GROUPS.size(); k++) {
      const int side = LEAF_GROUPS[k][0];
      const int way = LEAF_GROUPS[k][1];
      Mesh& leaf = *p.doors->leaves[k];
      const bool active = (doorSide == 0) || (doorSide > 0 ? side > 0 : side < 0);
      leaf.visible = open > 0 && active;
      leaf.position.set(active ? side * out : 0.0, 0, active ? way * slide : 0.0);
      leaf.updateMatrix();
    }
  }
}

void RailActors::update(const std::vector<std::unique_ptr<RailVehicle>>& vehicles, const std::vector<RailLine>& lines) {
  std::vector<const RailVehicle*> list;
  list.reserve(vehicles.size());
  for (const auto& vp : vehicles) list.push_back(vp.get());
  update(list, lines);
}

void RailActors::update(const std::vector<const RailVehicle*>& vehicles, const std::vector<RailLine>& lines) {
  std::unordered_set<int> seen;
  for (const RailVehicle* vp : vehicles) {
    const RailVehicle& v = *vp;
    seen.insert(v.id);
    auto found = shown_.find(v.id);
    if (found == shown_.end()) {
      Shown s;
      s.g = make<Group>();
      const std::vector<CarRole>& roles = carLayout(*v.consist);
      for (size_t i = 0; i < roles.size(); i++) {
        const CarRole& role = roles[i];
        // Coupling bars between units and before a Beiwagen trailer are rendered dynamically via `p.coupler`.
        const bool coupler = false;
        // (with the detail a body with doors, drawn shut – see placeLeaves)
        const bool doors = detailOn_ && !carDoors(role).empty();
        CarParts p;
        p.mesh = make<Mesh>(carGeometry(*v.consist, v.kind, role, coupler, doors ? "shut" : "none"), material_);
        p.mesh->name = role.trailer ? "tram_trailer_car" : "tram_car";
        p.mesh->castShadow = true;
        p.mesh->rotation.order(Euler::YXZ);
        if (role.panto && !role.trailer && v.kind != RAIL_TRAIN) {
          // the pantograph of this unit: its arms and its head, raised and lowered with v.panto
          p.arm = make<Mesh>(pantoArm_, material_);
          p.head = make<Mesh>(pantoHead_, material_);
          p.arm->name = "pantograph";
          p.head->name = "pantograph head";
          p.arm->position.set(0, v.consist->height + PANTO_FOOT, 0);
          p.head->position.set(0, v.consist->height + PANTO_FOOT, 0);
          p.mesh->add(p.arm, p.head);
        }
        if (doors) {
          // the leaves, in four groups that each move one way; drawn only while the doors are not shut
          CarDoors d;
          for (size_t k = 0; k < LEAF_GROUPS.size(); k++) {
            auto leaf = make<Mesh>(leafGeometry(*v.consist, v.kind, role, LEAF_GROUPS[k][0], LEAF_GROUPS[k][1]), material_);
            leaf->name = "door leaves";
            leaf->visible = false;
            // (moved only when the doors move)
            leaf->matrixAutoUpdate = false;
            p.mesh->add(leaf);
            d.leaves[k] = leaf;
          }
          d.shut = p.mesh->geometry;
          d.open = carGeometry(*v.consist, v.kind, role, coupler, "open");
          d.openR = carGeometry(*v.consist, v.kind, role, coupler, "openR");
          d.openL = carGeometry(*v.consist, v.kind, role, coupler, "openL");
          p.doors = std::move(d);
        }
        s.g->add(p.mesh);
        if (role.bellows && i + 1 < roles.size()) {
          p.bellows = make<Mesh>(bellowsGeometry(*v.consist), material_);
          p.bellows->name = "bellows";
          p.bellows->castShadow = true;
          p.bellows->rotation.order(Euler::YXZ);
          s.g->add(p.bellows);
        }
        if (i > 0 && role.unit != roles[i - 1].unit) {
          p.coupler = make<Mesh>(couplerGeo_, material_);
          p.coupler->name = "coupler";
          p.coupler->castShadow = true;
          p.coupler->rotation.order(Euler::YXZ);
          s.g->add(p.coupler);
        }
        s.cars.push_back(std::move(p));
      }
      group->add(s.g);
      found = shown_.emplace(v.id, std::move(s)).first;
    }
    Shown& s = found->second;
    s.g->visible = &v != hidden;
    // (lowered it lies folded on the roof; raised it presses its head against the wire)
    const double reach = CONTACT_WIRE_HEIGHT - v.consist->height - PANTO_FOOT;
    const double up = 0.16 + (reach - 0.16) * std::max(0.0, std::min(1.0, v.panto));
    const std::vector<CarRole>& rolesAll = carLayout(*v.consist);
    for (size_t i = 0; i < v.cars.size() && i < s.cars.size(); i++) {
      const RailCar& car = v.cars[i];
      CarParts& p = s.cars[i];
      p.mesh->position.set(car.x, car.y, car.z);
      p.mesh->rotation.set(car.pitch, car.yaw, 0);
      if (p.bellows && i + 1 < v.cars.size() && i < rolesAll.size() && i + 1 < rolesAll.size()) {
        const RailCar& nextCar = v.cars[i + 1];
        const double hA = rolesAll[i].len * 0.5;
        const double hB = rolesAll[i + 1].len * 0.5;
        const double ax = car.x + std::sin(car.yaw) * std::cos(car.pitch) * hA;
        const double ay = car.y - std::sin(car.pitch) * hA;
        const double az = car.z + std::cos(car.yaw) * std::cos(car.pitch) * hA;
        const double bx = nextCar.x - std::sin(nextCar.yaw) * std::cos(nextCar.pitch) * hB;
        const double by = nextCar.y + std::sin(nextCar.pitch) * hB;
        const double bz = nextCar.z - std::cos(nextCar.yaw) * std::cos(nextCar.pitch) * hB;
        p.bellows->position.set(0.5 * (ax + bx), 0.5 * (ay + by), 0.5 * (az + bz));
        const double dyaw = wrapAngle(nextCar.yaw - car.yaw);
        p.bellows->rotation.set(0.5 * (car.pitch + nextCar.pitch), car.yaw + 0.5 * dyaw, 0.0);
      }
      if (p.arm && p.arm->scale.y != up) {
        p.arm->scale.y = up;
        p.head->position.y = v.consist->height + PANTO_FOOT + up;
      }
    }
    // 3.0.9: Resolve live line number and destination before syncing experimental 3D tram rigs so
    // GLB LED destination boards (`led_front_8`, `led_side_8`, `matrix_front`, `matrix_side`) always
    // display the tram's real line (e.g. "5") instead of baked placeholder numbers ("8" / "7").
    const RailLine* line = v.line && v.line->index >= 0 && v.line->index < static_cast<int>(lines.size()) ? &lines[static_cast<size_t>(v.line->index)] : nullptr;
    const std::string& dest = !v.dest.empty() ? v.dest : (line ? line->to : std::string());
    const std::string text = line ? line->ref + "\n" + dest : "";
    const TexturePtr gltfDispTex = (expvehicle::enabled() && v.kind != RAIL_TRAIN && !v.cars.empty()) ? displayTextureGltf(text) : nullptr;
    // 2.7.3: Authentic 1:1-scale experimental 3D articulated trams (DUEWAG NGT6C / N8C) — one rig per
    // coupled motor unit (never distorted/stretched on double sets!), nose anchored cleanly flush with `cars[0]`,
    // full LOD0 interior cab for the player's driven tram, and Beiwagen trailer cars kept visible & coupled behind!
    bool expActive = false;
    std::vector<Vector3> unitFrontPos;
    std::vector<Vector3> unitRearPos;
    std::vector<bool> unitHasPose;
    if (expvehicle::enabled() && v.kind != RAIL_TRAIN && !v.cars.empty()) {
      const bool isPlayerTram = (&v == player);
      const std::vector<CarRole>& roles = carLayout(*v.consist);
      const int unitCount = std::max(1, v.consist->units.value_or(1));
      unitFrontPos.resize(static_cast<size_t>(unitCount));
      unitRearPos.resize(static_cast<size_t>(unitCount));
      unitHasPose.assign(static_cast<size_t>(unitCount), false);
      while (static_cast<int>(s.expRigs.size()) < unitCount) {
        auto r = std::make_shared<ExpVehicleRig>();
        r->holder->rotation.order(Euler::YXZ);
        s.g->add(r->holder);
        s.expRigs.push_back(std::move(r));
      }
      while (static_cast<int>(s.expRigs.size()) > unitCount) {
        s.g->remove(s.expRigs.back()->holder);
        s.expRigs.pop_back();
      }
      const std::string assetId = (isPlayerTram || v.id % 2 == 0) ? "tram_ngt6c" : "tram_n8c";
      const double halfGlbLen = (assetId == "tram_ngt6c") ? 14.22 : 13.27;
      bool allOk = true;
      for (int u = 0; u < unitCount; ++u) {
        size_t firstIdx = v.cars.size(), lastIdx = 0;
        for (size_t i = 0; i < v.cars.size() && i < roles.size(); ++i) {
          if (roles[i].trailer) continue;
          if (roles[i].unit == u) {
            if (firstIdx == v.cars.size()) firstIdx = i;
            lastIdx = i;
          }
        }
        if (firstIdx >= v.cars.size()) continue;
        const RailCar& front = v.cars[firstIdx];
        const RailCar& back = v.cars[lastIdx];
        const RailCar& mid = v.cars[(firstIdx + lastIdx) / 2];
        const bool isN8c = (assetId == "tram_n8c");
        ExpVehicleRig& rig = *s.expRigs[static_cast<size_t>(u)];
        TramArticulation art;
        art.wheelSpin = v.wheelSpin;
        const TramSectionPoses sp = solveTramSections(v, roles[firstIdx].start, isN8c);
        if (sp.valid) {
          rig.holder->position.copy(sp.oB);
          rig.holder->rotation.set(sp.pitchB, sp.yawB, 0);
          const Matrix4 wB = composeRigidPose(sp.oB, sp.pitchB, sp.yawB);
          const Matrix4 invWB = wB.clone().invert();
          art.active = true;
          art.holderMats[0].multiplyMatrices(invWB, composeRigidPose(sp.oA, sp.pitchA, sp.yawA));
          art.holderMats[1].identity();
          art.holderMats[2].multiplyMatrices(invWB, composeRigidPose(sp.oC, sp.pitchC, sp.yawC));
          art.holderMats[3].multiplyMatrices(invWB, composeRigidPose(sp.oJ1, sp.pitchJ1, sp.yawJ1));
          art.holderMats[4].multiplyMatrices(invWB, composeRigidPose(sp.oJ2, sp.pitchJ2, sp.yawJ2));
          art.bogieSteer = sp.bogieSteer;
          unitFrontPos[static_cast<size_t>(u)] = sp.oA.clone().addScaledVector(rigidBackDir(sp.pitchA, sp.yawA), -halfGlbLen);
          unitRearPos[static_cast<size_t>(u)] = sp.oC.clone().addScaledVector(rigidBackDir(sp.pitchC, sp.yawC), halfGlbLen);
          unitHasPose[static_cast<size_t>(u)] = true;
        } else {
          const double yaw = (lastIdx > firstIdx) ? std::atan2(back.x - front.x, back.z - front.z) : front.yaw;
          const double frontHalf = roles[firstIdx].len * 0.5;
          const double shiftBack = halfGlbLen - frontHalf;
          const Vector3 bdir = rigidBackDir(mid.pitch, yaw);
          rig.holder->position.set(front.x + bdir.x * shiftBack, mid.y, front.z + bdir.z * shiftBack);
          rig.holder->rotation.set(mid.pitch, yaw, 0);
          unitFrontPos[static_cast<size_t>(u)] = rig.holder->position.clone().addScaledVector(bdir, -halfGlbLen);
          unitRearPos[static_cast<size_t>(u)] = rig.holder->position.clone().addScaledVector(bdir, halfGlbLen);
          unitHasPose[static_cast<size_t>(u)] = true;
        }
        const double dist = view ? std::hypot(front.x - view->position.x, front.z - view->position.z) : 30.0;
        const ModelLod lod = (isPlayerTram && u == 0) ? ModelLod::Full : VehicleStream::pickLod(dist, false);
        const bool ok = rig.sync(assetId, lod, -1, nullptr);
        if (ok) {
          rig.setTramArticulation(art);
          rig.setTramState(std::clamp(v.doors, 0.0, 1.0), std::clamp(v.panto, 0.0, 1.0), v.doorSide, v.doorPhase, v.reversing);
          rig.setTramDisplay(gltfDispTex, gltfDispTex);
        } else {
          allOk = false;
        }
      }
      expActive = allOk;
      // 3.1.9: Stream & sync authentic 3D GLB Beiwagen (`tram_trailer`) for any trailing trailer car!
      size_t trailerIdx = v.cars.size();
      for (size_t i = 0; i < v.cars.size() && i < roles.size(); ++i) {
        if (roles[i].trailer) {
          trailerIdx = i;
          break;
        }
      }
      bool trailerOk = false;
      if (trailerIdx < v.cars.size()) {
        if (!s.trailerRig) {
          s.trailerRig = std::make_shared<ExpVehicleRig>();
          s.trailerRig->holder->rotation.order(Euler::YXZ);
          s.g->add(s.trailerRig->holder);
        }
        const RailCar& tc = v.cars[trailerIdx];
        const CarRole& tr = roles[trailerIdx];
        s.trailerRig->holder->position.set(tc.x, tc.y, tc.z);
        s.trailerRig->holder->rotation.set(tc.pitch, tc.yaw, 0.0);
        const double zScale = std::clamp(tr.len / 12.4, 0.85, 1.25);
        s.trailerRig->holder->scale.set(1.0, 1.0, zScale);
        const double tDist = view ? std::hypot(tc.x - view->position.x, tc.z - view->position.z) : 30.0;
        const ModelLod tLod = isPlayerTram ? ModelLod::Full : VehicleStream::pickLod(tDist, false);
        trailerOk = s.trailerRig->sync("tram_trailer", tLod, -1, nullptr);
        if (trailerOk) {
          TramArticulation tArt;
          tArt.wheelSpin = v.wheelSpin;
          if (v.trail.count >= 4) {
            const double midS = tr.start + tr.len * 0.5;
            const auto bogieYaw = [&](double sPos) -> double {
              double fx = 0, fy = 0, fz = 0, rx = 0, ry = 0, rz = 0;
              if (!railTrailSample(v, std::max(0.0, sPos - 0.9), fx, fy, fz) || !railTrailSample(v, sPos + 0.9, rx, ry, rz)) return tc.yaw;
              const double dx = fx - rx, dz = fz - rz;
              return std::hypot(dx, dz) > 1e-5 ? std::atan2(-dx, -dz) : tc.yaw;
            };
            const double bogieOff = 4.15 * zScale;
            tArt.active = true;
            tArt.bogieSteer[0] = std::clamp(wrapAngle(bogieYaw(midS - bogieOff) - tc.yaw), -0.45, 0.45);
            tArt.bogieSteer[1] = std::clamp(wrapAngle(bogieYaw(midS + bogieOff) - tc.yaw), -0.45, 0.45);
          }
          s.trailerRig->setTramArticulation(tArt);
          s.trailerRig->setTramState(std::clamp(v.doors, 0.0, 1.0), 0.0, v.doorSide, v.doorPhase, v.reversing);
          s.trailerRig->setTramDisplay(gltfDispTex, gltfDispTex);
        }
      } else if (s.trailerRig) {
        s.trailerRig->clear();
        s.g->remove(s.trailerRig->holder);
        s.trailerRig.reset();
      }
      if (allOk || trailerOk) {
        for (size_t i = 0; i < s.cars.size(); ++i) {
          const bool isTrailer = i < roles.size() && roles[i].trailer;
          if (isTrailer) {
            s.cars[i].mesh->visible = !trailerOk;
          } else {
            s.cars[i].mesh->visible = !allOk;
            if (s.cars[i].bellows) s.cars[i].bellows->visible = !allOk;
          }
        }
        s.expHidden = allOk;
        s.trailerExpHidden = trailerOk;
      } else if (s.expHidden || s.trailerExpHidden) {
        for (CarParts& p : s.cars) {
          p.mesh->visible = true;
          if (p.bellows) p.bellows->visible = true;
        }
        s.expHidden = false;
        s.trailerExpHidden = false;
      }
    } else if (s.expHidden || s.trailerExpHidden || !s.expRigs.empty() || s.trailerRig) {
      for (const auto& r : s.expRigs) {
        if (r) {
          r->clear();
          s.g->remove(r->holder);
        }
      }
      s.expRigs.clear();
      if (s.trailerRig) {
        s.trailerRig->clear();
        s.g->remove(s.trailerRig->holder);
        s.trailerRig.reset();
      }
      for (CarParts& p : s.cars) {
        p.mesh->visible = true;
        if (p.bellows) p.bellows->visible = true;
      }
      s.expHidden = false;
      s.trailerExpHidden = false;
    }
    // Position dynamic Scharfenberg coupling bars between coupled motor units and before Beiwagen trailer cars.
    for (size_t i = 1; i < v.cars.size() && i < s.cars.size() && i < rolesAll.size(); ++i) {
      CarParts& p = s.cars[i];
      if (!p.coupler) continue;
      const RailCar& prevCar = v.cars[i - 1];
      const RailCar& curCar = v.cars[i];
      const int prevUnit = rolesAll[i - 1].unit;
      const int curUnit = rolesAll[i].unit;
      const Vector3 a = (expActive && !rolesAll[i - 1].trailer && prevUnit >= 0 && static_cast<size_t>(prevUnit) < unitHasPose.size() && unitHasPose[static_cast<size_t>(prevUnit)])
                            ? unitRearPos[static_cast<size_t>(prevUnit)]
                            : carEndWorld(prevCar, rolesAll[i - 1].len * 0.5);
      const Vector3 b = (expActive && !rolesAll[i].trailer && curUnit >= 0 && static_cast<size_t>(curUnit) < unitHasPose.size() && unitHasPose[static_cast<size_t>(curUnit)])
                            ? unitFrontPos[static_cast<size_t>(curUnit)]
                            : carEndWorld(curCar, -rolesAll[i].len * 0.5);
      const Vector3 midPt = a.clone().add(b).multiplyScalar(0.5);
      const Vector3 diff = b.clone().sub(a);
      const double dist = diff.length();
      const double flat = std::hypot(diff.x, diff.z);
      p.coupler->position.copy(midPt);
      if (dist > 1e-4) p.coupler->rotation.set(std::atan2(-diff.y, flat), std::atan2(diff.x, diff.z), 0.0);
      p.coupler->scale.set(1.0, 1.0, std::max(0.25, dist + 0.30));
      p.coupler->visible = true;
    }
    // --- 2.6 lane perf (part B, issue #8 item 12): far off (beyond `farFrom` of the camera) the doors are drawn shut, without
    //     their leaves, and the destination displays are left out – both unreadable there ---
    bool far = false;
    if (view && farFrom > 0 && !v.cars.empty()) {
      const Vector3& c = view->position;
      far = std::hypot(v.cars[0].x - c.x, v.cars[0].z - c.z) > farFrom;
    }
    if (far != s.far) {
      s.far = far;
      s.doorsAt = -1;
      for (CarParts& p : s.cars)
        if (p.display) p.display->visible = !far;
    }
    // --- lane perf: end ---
    // the doors: only when they have moved since the last picture
    const double open = far ? 0.0 : std::max(0.0, std::min(1.0, v.doors));
    if (s.doorsAt != open || s.doorSideAt != v.doorSide) {
      s.doorsAt = open;
      s.doorSideAt = v.doorSide;
      placeLeaves(s, open, v.doorSide);
    }
    // the line and its destination over the windscreen (and at the back of the last car)
    auto sh = showing_.find(v.id);
    if (sh == showing_.end() || sh->second != text) {
      showing_[v.id] = text;
      // (over the windscreen at the front, and at the back of the last car – including a rear Beiwagen trailer)
      const std::vector<CarRole>& roles = carLayout(*v.consist);
      size_t last = roles.size() - 1;
      if (!roles[last].trailer) {
        while (last > 0 && !roles[last].back) last--;
      }
      for (size_t idx : {static_cast<size_t>(0), last}) {
        CarParts& p = s.cars[idx];
        if (p.display) {
          p.mesh->remove(p.display);
          p.display.reset();
        }
      }
      if (!text.empty()) {
        const Consist& c = *v.consist;
        auto front = make<Mesh>(displayGeo_, displayMaterial(text));
        front->name = "display";
        front->visible = !s.far;   // (2.6 lane perf)
        front->position.set(0, c.height - 0.42, -roles[0].len / 2 - 0.035);
        front->rotation.y = M_PI;
        s.cars[0].mesh->add(front);
        s.cars[0].display = front;
        if (last > 0) {
          auto back = make<Mesh>(displayGeo_, displayMaterial(text));
          back->name = "display";
          back->visible = !s.far;   // (2.6 lane perf)
          const double backY = roles[last].trailer ? (c.height - 0.70) : (c.height - 0.42);
          back->position.set(0, backY, roles[last].len / 2 + 0.035);
          s.cars[last].mesh->add(back);
          s.cars[last].display = back;
        }
      }
    }
  }
  for (auto it = shown_.begin(); it != shown_.end();) {
    if (seen.count(it->first)) {
      ++it;
      continue;
    }
    group->remove(it->second.g);
    showing_.erase(it->first);
    it = shown_.erase(it);
  }
}

void RailActors::dispose() {
  geometries_.clear();
  doorGeometries_.clear();
}

ExpVehicleRig* RailActors::playerRig() const {
  if (!player) return nullptr;
  auto it = shown_.find(player->id);
  if (it == shown_.end() || it->second.expRigs.empty()) return nullptr;
  ExpVehicleRig* r = it->second.expRigs.front().get();
  return (r && r->active()) ? r : nullptr;
}

}  // namespace fs
