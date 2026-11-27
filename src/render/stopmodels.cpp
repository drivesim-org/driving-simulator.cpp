// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/stopmodels.ts @ v1.7.7
#include "render/stopmodels.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "engine/curves.h"
#include "engine/geometries.h"
#include "render/people.h"

namespace fs {

namespace {

constexpr double PI_ = 3.14159265358979323846;

constexpr uint32_t GALVANISED = 0xa3a8ac;
constexpr uint32_t ANTHRACITE = 0x3a3f44;
constexpr uint32_t SIGN_BACK = 0x8d9296;
constexpr uint32_t WOOD = 0x8d6239;

/** painted metal, concrete, wood: lit, a colour per vertex */
MaterialPtr PAINT() {
  static const MaterialPtr m = lambert({.vertexColors = true});
  return m;
}

/** the faces of signs: unlit like the traffic signs (render/signs), so that they read alike in sun and shade */
MaterialPtr FACE() {
  static const MaterialPtr m = basic({.vertexColors = true});
  return m;
}

/** A geometry made ready for one of the merged meshes: no index, no uv, one colour (RGBA with `alpha`). */
GeometryPtr coloured(GeometryPtr g, uint32_t hex, std::optional<double> alpha = std::nullopt) {
  const GeometryPtr geo = g->index ? g->toNonIndexed() : g;
  if (geo->hasAttribute("uv")) geo->deleteAttribute("uv");
  if (!geo->hasAttribute("normal")) geo->computeVertexNormals();
  const size_t n = geo->position()->count();
  const Color c(hex);
  const int size = alpha ? 4 : 3;
  std::vector<float> colour(n * static_cast<size_t>(size));
  for (size_t i = 0; i < n; i++) {
    colour[i * static_cast<size_t>(size)] = static_cast<float>(c.r);
    colour[i * static_cast<size_t>(size) + 1] = static_cast<float>(c.g);
    colour[i * static_cast<size_t>(size) + 2] = static_cast<float>(c.b);
    if (alpha) colour[i * static_cast<size_t>(size) + 3] = static_cast<float>(*alpha);
  }
  geo->setAttribute("color", attr(std::move(colour), size));
  return geo;
}

/** `geometry.rotateX(angle).translate(x, y, z)`, which the original writes in one line */
GeometryPtr lean(GeometryPtr g, double angle, double x, double y, double z) {
  g->rotateX(angle);
  g->translate(x, y, z);
  return g;
}

/**
 * `geometry.translate(x, y, z)`, which the original writes on the result of a geometry factory
 * call: the engine's helpers give back a reference, and the Kit wants a shared geometry.
 */
GeometryPtr moved(GeometryPtr g, double x, double y, double z) {
  g->translate(x, y, z);
  return g;
}

/** `geometry.scale(x, y, z)`, for the same reason. */
GeometryPtr scaled(GeometryPtr g, double x, double y, double z) {
  g->scale(x, y, z);
  return g;
}

GeometryPtr merged(std::vector<GeometryPtr>& parts) {
  const GeometryPtr g = mergeGeometries(parts, false);
  if (!g) throw std::runtime_error("stopmodels: pieces that do not fit together");
  g->computeBoundingSphere();
  return g;
}

/** Collects coloured pieces into one geometry (one draw call). */
class Kit {
 public:
  Kit& add(GeometryPtr g, uint32_t hex, std::optional<double> alpha = std::nullopt) {
    parts_.push_back(coloured(std::move(g), hex, alpha));
    return *this;
  }

  /** a box from x0…x1, y0…y1, z0…z1 */
  Kit& box(double x0, double x1, double y0, double y1, double z0, double z1, uint32_t hex) {
    return add(moved(boxGeometry(x1 - x0, y1 - y0, z1 - z0), (x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2), hex);
  }

  /** an upright round post from y0 to y1, r0 thick at the foot and r1 at the top */
  Kit& cyl(double x, double z, double y0, double y1, double r0, double r1, uint32_t hex, int sides = 12) {
    return add(moved(cylinderGeometry(r1, r0, y1 - y0, sides), x, (y0 + y1) / 2, z), hex);
  }

  bool empty() const { return parts_.empty(); }

  GeometryPtr geometry() {
    std::vector<GeometryPtr> parts = std::move(parts_);
    parts_.clear();
    return merged(parts);
  }

 private:
  std::vector<GeometryPtr> parts_;
};

/** A rectangle w × h around its middle, counter-clockwise. */
std::vector<Vector2> rect(double w, double h, double x = 0, double y = 0) {
  return {{x - w / 2, y - h / 2}, {x + w / 2, y - h / 2}, {x + w / 2, y + h / 2}, {x - w / 2, y + h / 2}};
}

/** A shape from an outline and holes. */
Shape shapeOf(const std::vector<Vector2>& outline, const std::vector<std::vector<Vector2>>& holes = {}) {
  Shape s(outline);
  for (const std::vector<Vector2>& h : holes) s.holes.push_back(make<Path>(h));
  return s;
}

/**
 * The flat face of a sign: a shape, its middle at (x, y), lying at z and facing −z (`front`) or
 * +z.  Shapes must be symmetric left and right (turning a face round mirrors it).
 */
GeometryPtr face(const Shape& s, double x, double y, double z, bool front, int curve = 40) {
  GeometryPtr g = shapeGeometry(s, curve);
  if (front) g->rotateY(PI_);
  g->translate(x, y, z);
  return g;
}

/**
 * The plate behind a face: its edges and its back, between the face at zFace and the back at
 * zBack – but no front (the face is the front, so nothing lies on top of anything else and
 * nothing flickers from afar).
 */
void plate(Kit& kit, const std::vector<Vector2>& outline, double x, double y, double zFace, double zBack, uint32_t hex) {
  std::vector<Vector2> pts = outline;
  if (ShapeUtils::isClockWise(pts)) std::reverse(pts.begin(), pts.end());
  const double z0 = std::min(zFace, zBack);
  const double z1 = std::max(zFace, zBack);
  std::vector<float> pos;
  pos.reserve(pts.size() * 18);
  for (size_t i = 0; i < pts.size(); i++) {
    const Vector2& a = pts[i];
    const Vector2& b = pts[(i + 1) % pts.size()];
    const std::array<std::array<double, 3>, 6> six = {{{x + a.x, y + a.y, z0},
                                                       {x + b.x, y + b.y, z0},
                                                       {x + b.x, y + b.y, z1},
                                                       {x + a.x, y + a.y, z0},
                                                       {x + b.x, y + b.y, z1},
                                                       {x + a.x, y + a.y, z1}}};
    for (const std::array<double, 3>& p : six) pos.insert(pos.end(), {static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])});
  }
  const GeometryPtr sides = make<BufferGeometry>();
  sides->setAttribute("position", attr(std::move(pos), 3));
  sides->computeVertexNormals();
  kit.add(sides, hex);
  kit.add(face(Shape(pts), x, y, zBack, zBack < zFace), hex);
}

std::shared_ptr<Mesh> meshOf(const GeometryPtr& geo, const MaterialPtr& material, bool cast = true, bool receive = true) {
  const std::shared_ptr<Mesh> m = make<Mesh>(geo, material);
  m->castShadow = cast;
  m->receiveShadow = receive;
  return m;
}

/** A geometry made once and shared by all objects that use it (never disposed: `shared` of the original). */
GeometryPtr sharedGeometry(const std::string& key, const std::function<GeometryPtr()>& makeIt) {
  static std::map<std::string, GeometryPtr> shapes;
  const auto known = shapes.find(key);
  if (known != shapes.end()) return known->second;
  const GeometryPtr g = makeIt();
  shapes.emplace(key, g);
  return g;
}

// ------------------------------------------------------------------------------------ shelter, bench, bin
constexpr double SHELTER_DEPTH = 1.55;

GeometryPtr benchShape() {
  Kit kit;
  for (int i = 0; i < 3; i++) {
    const double z = -0.2 + i * 0.145;
    kit.box(-0.92, 0.92, SEAT_HEIGHT - 0.04, SEAT_HEIGHT, z, z + 0.125, WOOD);
  }
  // the back: two slats, leaning back a little
  for (const double y : {0.6, 0.76}) {
    kit.add(lean(boxGeometry(1.84, 0.11, 0.035), -0.18, 0, y, 0.29 + (y - 0.6) * 0.18), WOOD);
  }
  // the two cast frames: legs, the bearer under the seat, the post of the back, an armrest
  for (const double x : {-0.8, 0.8}) {
    kit.box(x - 0.03, x + 0.03, 0, SEAT_HEIGHT - 0.04, -0.2, -0.15, ANTHRACITE);
    kit.box(x - 0.03, x + 0.03, SEAT_HEIGHT - 0.08, SEAT_HEIGHT - 0.04, -0.21, 0.27, ANTHRACITE);
    kit.add(lean(boxGeometry(0.06, 0.88, 0.05), -0.18, x, 0.44, 0.25), ANTHRACITE);
    kit.box(x - 0.03, x + 0.03, 0.64, 0.68, -0.18, 0.28, ANTHRACITE);
    kit.box(x - 0.03, x + 0.03, SEAT_HEIGHT - 0.04, 0.64, -0.16, -0.12, ANTHRACITE);
  }
  return kit.geometry();
}

GeometryPtr binShape() {
  Kit kit;
  kit.cyl(0, 0, 0, 0.05, 0.17, 0.16, 0x2a2e31, 14);
  kit.cyl(0, 0, 0.05, 0.84, 0.205, 0.225, 0x46524b, 16);
  kit.cyl(0, 0, 0.84, 0.87, 0.235, 0.235, 0x2a2e31, 16);
  kit.add(moved(scaled(sphereGeometry(0.235, 16, 4, 0, PI_ * 2, 0, PI_ / 2), 1, 0.32, 1), 0, 0.87, 0), 0x2a2e31);
  // the opening at the front
  kit.box(-0.11, 0.11, 0.7, 0.8, -0.235, -0.2, 0x0e0f10);
  return kit.geometry();
}

// ------------------------------------------------------------------------------------ Sh 7
constexpr double BOARD_Y = 2.0;

GeometryPtr boardPost() {
  Kit kit;
  kit.cyl(0, 0, 0, BOARD_Y + 0.32, 0.035, 0.035, GALVANISED);
  kit.cyl(0, 0, BOARD_Y + 0.32, BOARD_Y + 0.34, 0.039, 0.039, ANTHRACITE);
  plate(kit, rect(0.5, 0.6), 0, BOARD_Y, -0.049, -0.037, SIGN_BACK);
  for (const double y : {BOARD_Y - 0.2, BOARD_Y + 0.2}) kit.box(-0.045, 0.045, y - 0.015, y + 0.015, -0.04, 0.04, ANTHRACITE);
  return kit.geometry();
}

GeometryPtr boardFace() {
  Kit kit;
  const double z = -0.049;
  const std::vector<Vector2> inner = rect(0.44, 0.54);
  const double hx = 0.13;
  const double hy = 0.19;
  const double st = 0.07;
  const double bar = 0.028;
  const std::vector<Vector2> h = {{-hx, -hy}, {-st, -hy}, {-st, -bar}, {st, -bar}, {st, -hy}, {hx, -hy},
                                  {hx, hy},   {st, hy},   {st, bar},   {-st, bar}, {-st, hy}, {-hx, hy}};
  std::vector<Vector2> innerHole = inner;
  std::reverse(innerHole.begin(), innerHole.end());
  std::vector<Vector2> hHole = h;
  std::reverse(hHole.begin(), hHole.end());
  kit.add(face(shapeOf(rect(0.5, 0.6), {innerHole}), 0, BOARD_Y, z, true), 0x111111);
  kit.add(face(shapeOf(inner, {hHole}), 0, BOARD_Y, z, true), 0xf2f2ee);
  kit.add(face(shapeOf(h), 0, BOARD_Y, z, true), 0x111111);
  return kit.geometry();
}

// ------------------------------------------------------------------------------------ pantograph signs
constexpr double DIAMOND_Y = 2.95;
constexpr double DIAMOND = 0.354;
constexpr double DIAMOND_Z = -0.054;

/** The outline of a diamond with its points r from the middle (up, right, down, left). */
std::vector<Vector2> diamond(double r) { return {{0, -r}, {r, 0}, {0, r}, {-r, 0}}; }

GeometryPtr pantographPost() {
  Kit kit;
  kit.cyl(0, 0, 0, DIAMOND_Y + 0.42, 0.04, 0.04, GALVANISED);
  kit.cyl(0, 0, DIAMOND_Y + 0.42, DIAMOND_Y + 0.44, 0.044, 0.044, ANTHRACITE);
  plate(kit, diamond(DIAMOND), 0, DIAMOND_Y, DIAMOND_Z, -0.042, SIGN_BACK);
  for (const double y : {DIAMOND_Y - 0.17, DIAMOND_Y + 0.17}) kit.box(-0.05, 0.05, y - 0.015, y + 0.015, -0.045, 0.045, ANTHRACITE);
  return kit.geometry();
}

/** A blue diamond with a white rim and a white stripe, upright (`raise`) or across. */
GeometryPtr pantographFace(bool raise) {
  Kit kit;
  const double inner = DIAMOND - 0.035;
  // the stripe, 0.075 m wide, cut to the diamond (a hair short of its corners)
  const double w = 0.0375;
  const double t = inner - 0.004;
  std::vector<Vector2> stripe = {{0, -t}, {w, -t + w}, {w, t - w}, {0, t}, {-w, t - w}, {-w, -t + w}};
  if (!raise)
    for (Vector2& p : stripe) p = Vector2(-p.y, p.x);
  kit.add(face(shapeOf(diamond(DIAMOND), {diamond(inner)}), 0, DIAMOND_Y, DIAMOND_Z, true), 0xf2f2ee);
  kit.add(face(shapeOf(diamond(inner), {stripe}), 0, DIAMOND_Y, DIAMOND_Z, true), 0x1f4f9a);
  kit.add(face(shapeOf(stripe), 0, DIAMOND_Y, DIAMOND_Z, true), 0xf2f2ee);
  return kit.geometry();
}

}  // namespace

std::vector<std::array<double, 2>> shelterSeats(double width) {
  const double x0 = -width / 2 + 0.75;
  const double x1 = width / 2 - 0.4;
  const int n = std::max(1, static_cast<int>(std::floor((x1 - x0) / 0.6)) + 1);
  const double step = n > 1 ? (x1 - x0) / (n - 1) : 0;
  std::vector<std::array<double, 2>> out;
  for (int i = 0; i < n; i++) out.push_back({x0 + i * step, SHELTER_DEPTH / 2 - 0.24});
  return out;
}

std::vector<std::array<double, 2>> benchSeats() { return {{{-0.55, 0.11}, {0, 0.11}, {0.55, 0.11}}}; }

std::shared_ptr<Group> bench() {
  const std::shared_ptr<Group> g = make<Group>();
  g->name = "bench";
  g->add(meshOf(sharedGeometry("bench", benchShape), PAINT()));
  return g;
}

std::shared_ptr<Group> bin() {
  const std::shared_ptr<Group> g = make<Group>();
  g->name = "bin";
  g->add(meshOf(sharedGeometry("bin", binShape), PAINT()));
  return g;
}

std::shared_ptr<Group> stopBoard() {
  const std::shared_ptr<Group> g = make<Group>();
  g->name = "stop board Sh 7";
  g->add(meshOf(sharedGeometry("board-post", boardPost), PAINT()));
  g->add(meshOf(sharedGeometry("board-face", boardFace), FACE(), false, false));
  return g;
}

std::shared_ptr<Group> pantographSign(bool raise) {
  const std::shared_ptr<Group> g = make<Group>();
  g->name = raise ? "St 6 raise pantograph" : "St 5 lower pantograph";
  g->add(meshOf(sharedGeometry("pantograph-post", pantographPost), PAINT()));
  g->add(meshOf(sharedGeometry(std::string("pantograph-face:") + (raise ? "1" : "0"), [raise] { return pantographFace(raise); }), FACE(), false, false));
  return g;
}

}  // namespace fs
