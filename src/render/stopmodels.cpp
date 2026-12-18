// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/stopmodels.ts @ v1.7.7
#include "render/stopmodels.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

#include "core/js.h"
#include "engine/curves.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "platform/canvas.h"
#include "render/glsl_gen.h"
#include "render/people.h"

namespace fs {

namespace {

constexpr double PI_ = 3.14159265358979323846;

constexpr uint32_t GALVANISED = 0xa3a8ac;
constexpr uint32_t ANTHRACITE = 0x3a3f44;
constexpr uint32_t HOUSING = 0x17191b;
constexpr uint32_t SIGN_BACK = 0x8d9296;
constexpr uint32_t WOOD = 0x8d6239;
constexpr uint32_t MAST_GREY = 0x6e767b;
constexpr uint32_t CONCRETE = 0x9b9a93;

const Vector3 UP(0, 1, 0);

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

/** the glass of the shelters: colour and opacity per vertex (the frosted band on it is less clear) */
MaterialPtr GLASS() {
  // (`forceSinglePass` of the original: the renderer draws a double-sided material in one pass anyway)
  static const MaterialPtr m =
      phong({.vertexColors = true, .transparent = true, .side = Side::Double, .depthWrite = false, .specular = Color(0x8a9aa6), .shininess = 90});
  return m;
}

/** the platforms: kerb, tactile strip and slabs drawn by the shader (the original's, captured: tools/glsl/stops.mjs) */
MaterialPtr PLATFORM() {
  static const MaterialPtr m = [] {
    const MaterialPtr p = lambert({.color = Color(0xffffff)});
    p->patch = gamePatch("platform");
    return p;
  }();
  return m;
}

/** the wires of the overhead line */
MaterialPtr WIRE() {
  static const MaterialPtr m = lineBasic({.color = Color(0x23272a)});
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

  /** a round bar from a to b */
  Kit& rod(const std::array<double, 3>& a, const std::array<double, 3>& b, double r, uint32_t hex, int sides = 8) {
    Vector3 d(b[0] - a[0], b[1] - a[1], b[2] - a[2]);
    const GeometryPtr g = cylinderGeometry(r, r, d.length(), sides);
    g->applyQuaternion(Quaternion().setFromUnitVectors(UP, d.normalize()));
    return add(moved(g, (a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2), hex);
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

/** A copy of a geometry seen from its other side (winding and normals turned round). */
GeometryPtr flipped(const GeometryPtr& g) {
  const GeometryPtr geo = g->index ? g->toNonIndexed() : g->clone();
  for (const char* name : {"position", "normal", "uv"}) {
    const AttrPtr a = geo->getAttribute(name);
    if (!a) continue;
    for (size_t i = 0; i + 2 < a->count(); i += 3) {
      for (int k = 0; k < a->itemSize; k++) {
        // (getComponent / setComponent)
        const size_t s1 = (i + 1) * static_cast<size_t>(a->itemSize) + static_cast<size_t>(k);
        const size_t s2 = (i + 2) * static_cast<size_t>(a->itemSize) + static_cast<size_t>(k);
        const double t = a->at(s1);
        a->put(s1, a->at(s2));
        a->put(s2, t);
      }
    }
  }
  const AttrPtr n = geo->normal();
  if (n)
    for (size_t i = 0; i < n->count(); i++) n->setXYZ(i, -n->getX(i), -n->getY(i), -n->getZ(i));
  return geo;
}

/** A hood over a lamp: half a tube above the lens (at z0), reaching `len` forwards (−z); seen from above and below. */
void visor(Kit& kit, double y, double z0, double r, double len) {
  const GeometryPtr g = cylinderGeometry(r, r, len, 14, 1, true, PI_ / 2, PI_);
  g->rotateX(PI_ / 2);
  g->translate(0, y, z0 - len / 2);
  kit.add(flipped(g), HOUSING);
  kit.add(g, HOUSING);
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

const char* const FONT =
    "\"DIN 1451 Std\", \"DIN Alternate\", \"Bahnschrift\", \"Roboto Condensed\", \"Arial Narrow\", \"Liberation Sans Narrow\", \"Helvetica Neue\", Arial, sans-serif";

TexturePtr pageTexture(const Canvas& canvas) {
  const TexturePtr t = canvasTexture(canvas);
  t->srgb = true;
  t->anisotropy = 8;
  return t;
}

/** The outline of a circle, counter-clockwise. */
std::vector<Vector2> circle(double r, int segments = 40) {
  std::vector<Vector2> pts;
  for (int i = 0; i < segments; i++) {
    const double a = (static_cast<double>(i) / segments) * PI_ * 2;
    pts.emplace_back(std::cos(a) * r, std::sin(a) * r);
  }
  return pts;
}

// ------------------------------------------------------------------------------------ merging and releasing (the bookkeeping)
/** The materials whose meshes `mergeStatic` folds together (pages of names join when they are made). */
std::set<const Material*>& MERGEABLE() {
  static std::set<const Material*> s = {PAINT().get(), FACE().get(), GLASS().get(), WIRE().get(), PLATFORM().get()};
  return s;
}

/**
 * What an object holds for itself alone and gives back in `releaseModel` (the original's `userData.release`): by the
 * object's id, marked on the object with `userData["release"]`.
 */
std::unordered_map<uint32_t, std::function<void()>>& releases() {
  static std::unordered_map<uint32_t, std::function<void()>> r;
  return r;
}

void onRelease(Object3D& o, std::function<void()> release) {
  o.userData["release"] = 1;
  releases()[o.id] = std::move(release);
}

/** the release of an object, taken off it (null: it has none) */
std::function<void()> takeRelease(Object3D& o) {
  if (!o.userData.contains("release")) return nullptr;
  o.userData.erase("release");
  const auto it = releases().find(o.id);
  if (it == releases().end()) return nullptr;
  std::function<void()> r = std::move(it->second);
  releases().erase(it);
  return r;
}

// ------------------------------------------------------------------------------------ the stop sign
constexpr double POLE_R = 0.038;
/** the faces of the plates, in front of and behind the pole */
constexpr double PLATE_Z = POLE_R + 0.014;
constexpr double SIGN_Y = 2.3;
constexpr double SIGN_R = 0.225;
constexpr double SYMBOL_H = 0.2;
constexpr double SYMBOL_Y = SIGN_Y - SIGN_R - 0.03 - SYMBOL_H / 2;
constexpr double NAME_W = 0.7;
constexpr double NAME_H = 0.2;
constexpr double NAME_Y = SYMBOL_Y - SYMBOL_H / 2 - 0.025 - NAME_H / 2;
/** the timetable in its case on the front of the pole */
constexpr double TIMETABLE_Y = 1.2;
constexpr double TIMETABLE_Z = POLE_R + 0.05;

double symbolWidth(StopKind kind) { return kind == StopKind::Both ? 0.56 : 0.42; }

const char* kindName(StopKind kind) { return kind == StopKind::Bus ? "bus" : kind == StopKind::Tram ? "tram" : "both"; }

/**
 * Zeichen 224 on both sides of the pole, from the official drawing: a yellow
 * disc with a thin yellow rim, a green ring and a green H.
 */
GeometryPtr sign224() {
  Kit kit;
  const double R = SIGN_R;
  const uint32_t yellow = 0xf0c900;
  const uint32_t green = 0x008754;
  // the H (from the drawing: stems 0.157 R wide, 1.035 R high, the bar 0.139 R high)
  const double hx = 0.3698 * R;
  const double hy = 0.5177 * R;
  const double st = 0.2126 * R;
  const double bar = 0.0693 * R;
  const std::vector<Vector2> h = {{-hx, -hy}, {-st, -hy}, {-st, -bar}, {st, -bar}, {st, -hy}, {hx, -hy},
                                  {hx, hy},   {st, hy},   {st, bar},   {-st, bar}, {-st, hy}, {-hx, hy}};
  std::vector<Vector2> hReversed = h;
  std::reverse(hReversed.begin(), hReversed.end());
  for (const bool front : {true, false}) {
    const double z = front ? -PLATE_Z : PLATE_Z;
    kit.add(face(shapeOf(circle(R, 48), {circle(0.952 * R, 48)}), 0, SIGN_Y, z, front), yellow);
    kit.add(face(shapeOf(circle(0.952 * R, 48), {circle(0.7014 * R, 48)}), 0, SIGN_Y, z, front), green);
    kit.add(face(shapeOf(circle(0.7014 * R, 48), {hReversed}), 0, SIGN_Y, z, front), yellow);
    kit.add(face(shapeOf(h), 0, SIGN_Y, z, front), green);
  }
  return kit.geometry();
}

/** The pole with the plates' edges and backs, the clamps and the case of the timetable. */
GeometryPtr signPost(StopKind kind) {
  Kit kit;
  kit.cyl(0, 0, 0, 2.56, POLE_R, POLE_R, GALVANISED);
  kit.cyl(0, 0, 2.56, 2.585, POLE_R + 0.004, POLE_R + 0.004, ANTHRACITE);
  const double sw = symbolWidth(kind);
  for (const double side : {-1.0, 1.0}) {
    const double zFace = side * PLATE_Z;
    const double zBack = side * (POLE_R + 0.002);
    plate(kit, circle(SIGN_R, 40), 0, SIGN_Y, zFace, zBack, SIGN_BACK);
    plate(kit, rect(sw, SYMBOL_H), 0, SYMBOL_Y, zFace, zBack, SIGN_BACK);
    plate(kit, rect(NAME_W, NAME_H), 0, NAME_Y, zFace, zBack, SIGN_BACK);
  }
  // the clamps that hold the plates to the pole
  for (const double y : {SIGN_Y + 0.12, SIGN_Y - 0.12, SYMBOL_Y, NAME_Y}) kit.box(-0.05, 0.05, y - 0.015, y + 0.015, -POLE_R - 0.002, POLE_R + 0.002, ANTHRACITE);
  // the case of the timetable: a frame round the paper, its back behind it
  const double w = 0.44;
  const double h = 0.6;
  const double b = 0.03;
  const double z0 = -(POLE_R + 0.002);
  const double z1 = -(POLE_R + 0.065);
  kit.box(-w / 2, w / 2, TIMETABLE_Y + h / 2 - b, TIMETABLE_Y + h / 2, z1, z0, ANTHRACITE);
  kit.box(-w / 2, w / 2, TIMETABLE_Y - h / 2, TIMETABLE_Y - h / 2 + b, z1, z0, ANTHRACITE);
  kit.box(-w / 2, -w / 2 + b, TIMETABLE_Y - h / 2 + b, TIMETABLE_Y + h / 2 - b, z1, z0, ANTHRACITE);
  kit.box(w / 2 - b, w / 2, TIMETABLE_Y - h / 2 + b, TIMETABLE_Y + h / 2 - b, z1, z0, ANTHRACITE);
  kit.box(-w / 2 + b, w / 2 - b, TIMETABLE_Y - h / 2 + b, TIMETABLE_Y + h / 2 - b, -(POLE_R + 0.03), z0, ANTHRACITE);
  return kit.geometry();
}

// ---- the pages that hold the pictures of the plates: the pictograms, a timetable and the names
constexpr int PAGE = 1024;

struct Rect {
  double x;
  double y;
  double w;
  double h;
};

const Rect& SYMBOL_RECTS(StopKind kind) {
  static const std::array<Rect, 3> r = {{{0, 0, 340, 160}, {340, 0, 340, 160}, {680, 0, 344, 160}}};
  return r[kind == StopKind::Bus ? 0 : kind == StopKind::Tram ? 1 : 2];
}
constexpr Rect TIMETABLE_RECT = {0, 160, 256, 368};
const std::vector<Rect>& NAME_RECTS() {
  static const std::vector<Rect> r = [] {
    std::vector<Rect> v;
    for (int row = 0; row < 3; row++) v.push_back({256, 160.0 + 96 * row, 512, 96});
    for (int row = 0; row < 5; row++)
      for (int c = 0; c < 2; c++) v.push_back({c * 512.0, 528.0 + 96 * row, 512, 96});
    return v;
  }();
  return r;
}

/** A white plate with a black edge, like an additional sign (Zusatzzeichen). */
void plateBackground(const Ctx2D& c, const Rect& r) {
  c.fillStyle("#f4f4f0");
  c.fillRect(r.x, r.y, r.w, r.h);
  const double m = jsRound(r.h * 0.06);
  c.strokeStyle("#141414");
  c.lineWidth(std::max(3.0, r.h * 0.035));
  c.beginPath();
  c.roundRect(r.x + m, r.y + m, r.w - 2 * m, r.h - 2 * m, r.h * 0.07);
  c.stroke();
}

/** A bus seen from the side, facing left: `s` is its height. */
void drawBus(const Ctx2D& c, double cx, double cy, double s) {
  const double L = 2.0 * s;
  const double H = 0.78 * s;
  const double x0 = cx - L / 2;
  const double y0 = cy - H / 2 - 0.06 * s;
  c.fillStyle("#141414");
  c.beginPath();
  c.roundRect(x0, y0, L, H, {0.24 * s, 0.08 * s, 0.05 * s, 0.05 * s});
  c.fill();
  c.fillStyle("#f4f4f0");
  c.beginPath();
  c.roundRect(x0 + 0.06 * s, y0 + 0.11 * s, 0.24 * s, 0.36 * s, {0.14 * s, 0.02 * s, 0.02 * s, 0.02 * s});
  c.fill();
  const double wx0 = x0 + 0.38 * s;
  const double wx1 = x0 + L - 0.08 * s;
  const double gap = 0.06 * s;
  const double ww = (wx1 - wx0 - gap * 4) / 5;
  for (int i = 0; i < 5; i++) c.fillRect(wx0 + i * (ww + gap), y0 + 0.11 * s, ww, 0.3 * s);
  for (const double wx : {x0 + 0.45 * s, x0 + L - 0.45 * s}) {
    c.fillStyle("#f4f4f0");
    c.beginPath();
    c.arc(wx, y0 + H, 0.2 * s, 0, PI_ * 2);
    c.fill();
    c.fillStyle("#141414");
    c.beginPath();
    c.arc(wx, y0 + H, 0.155 * s, 0, PI_ * 2);
    c.fill();
  }
}

/** A tram seen from the side, facing left, with its pantograph under the wire: `s` is the height of its body. */
void drawTram(const Ctx2D& c, double cx, double cy, double s) {
  const double L = 2.3 * s;
  const double H = 0.74 * s;
  const double x0 = cx - L / 2;
  const double y0 = cy - H / 2 + 0.06 * s;
  c.fillStyle("#141414");
  c.beginPath();
  c.roundRect(x0, y0, L, H, {0.22 * s, 0.22 * s, 0.04 * s, 0.04 * s});
  c.fill();
  c.fillStyle("#f4f4f0");
  c.beginPath();
  c.roundRect(x0 + 0.05 * s, y0 + 0.1 * s, 0.22 * s, 0.34 * s, {0.13 * s, 0.02 * s, 0.02 * s, 0.02 * s});
  c.fill();
  const double wx0 = x0 + 0.36 * s;
  const double wx1 = x0 + L - 0.3 * s;
  const double gap = 0.06 * s;
  const double ww = (wx1 - wx0 - gap * 4) / 5;
  for (int i = 0; i < 5; i++) c.fillRect(wx0 + i * (ww + gap), y0 + 0.1 * s, ww, 0.3 * s);
  c.beginPath();
  c.roundRect(x0 + L - 0.22 * s, y0 + 0.1 * s, 0.17 * s, 0.34 * s, {0.02 * s, 0.13 * s, 0.02 * s, 0.02 * s});
  c.fill();
  // the bogies
  c.fillStyle("#141414");
  for (const double bx : {x0 + 0.42 * s, x0 + L - 0.42 * s}) {
    for (const double dx : {-0.13, 0.13}) {
      c.beginPath();
      c.arc(bx + dx * s, y0 + H + 0.03 * s, 0.09 * s, 0, PI_ * 2);
      c.fill();
    }
  }
  // the pantograph and the wire
  c.strokeStyle("#141414");
  c.lineWidth(0.05 * s);
  c.lineJoin("round");
  const double top = y0 - 0.34 * s;
  c.beginPath();
  c.moveTo(cx - 0.2 * s, y0);
  c.lineTo(cx + 0.06 * s, y0 - 0.17 * s);
  c.lineTo(cx - 0.12 * s, top);
  c.moveTo(cx - 0.26 * s, top);
  c.lineTo(cx + 0.04 * s, top);
  c.stroke();
  c.lineWidth(0.025 * s);
  c.beginPath();
  c.moveTo(x0 - 0.05 * s, top - 0.04 * s);
  c.lineTo(x0 + L + 0.05 * s, top - 0.04 * s);
  c.stroke();
}

void drawSymbols(const Ctx2D& c, StopKind kind) {
  const Rect& r = SYMBOL_RECTS(kind);
  plateBackground(c, r);
  const double cy = r.y + r.h * 0.52;
  if (kind == StopKind::Bus) drawBus(c, r.x + r.w / 2, cy, r.h * 0.5);
  else if (kind == StopKind::Tram) drawTram(c, r.x + r.w / 2, cy + r.h * 0.04, r.h * 0.44);
  else {
    drawTram(c, r.x + r.w * 0.28, cy + r.h * 0.04, r.h * 0.36);
    drawBus(c, r.x + r.w * 0.75, cy, r.h * 0.4);
  }
}

/** The official KVG Kassel line colours (for the timetable legend). */
const char* kvgColour(const std::string& ref) {
  if (ref == "1") return "#00954b";
  if (ref == "2") return "#0069b4";
  if (ref == "3") return "#95c11f";
  if (ref == "4") return "#f08100";
  if (ref == "5") return "#7f5ca3";
  if (ref == "6") return "#8a4f38";
  if (ref == "7") return "#fbba00";
  if (ref == "8") return "#00a5df";
  return "#2c3e57";
}

/** A timetable page: the real lines serving this stop (never invented times). */
void drawTimetable(const Ctx2D& c, const std::vector<std::string>& lines = {}) {
  const Rect& r = TIMETABLE_RECT;
  c.fillStyle("#f6f6f2");
  c.fillRect(r.x, r.y, r.w, r.h);
  c.fillStyle("#2c3e57");
  c.fillRect(r.x, r.y, r.w, 40);
  c.fillStyle("#f6f6f2");
  c.font(std::string("bold 24px ") + FONT);
  c.textBaseline("middle");
  c.textAlign("left");
  c.fillText("Linien", r.x + 12, r.y + 21);
  c.font(std::string("13px ") + FONT);
  c.textAlign("right");
  c.fillText("NVV / KVG", r.x + r.w - 10, r.y + 21);
  std::vector<std::string> shown = lines;
  if (shown.empty()) {
    // Neutral legend of the real Kassel tram network (no per-stop data known for this sign).
    shown = {"1", "2", "3", "4", "5", "6", "7", "8", "RT1", "RT4", "RT5"};
  }
  const int maxRows = 15;
  for (int i = 0; i < static_cast<int>(shown.size()) && i < maxRows; i++) {
    const double y = r.y + 60 + i * 21.0;
    if (i % 2 == 0) {
      c.fillStyle("#e4e6ea");
      c.fillRect(r.x + 6, y - 9, r.w - 12, 18);
    }
    const std::string& ref = shown[static_cast<size_t>(i)];
    const std::string colour = kvgColour(ref);
    c.fillStyle(colour);
    c.beginPath();
    c.roundRect(r.x + 12, y - 8, 54, 16, 4);
    c.fill();
    c.fillStyle("#ffffff");
    c.font(std::string("bold 12px ") + FONT);
    c.textAlign("center");
    c.fillText(ref.size() > 3 ? ref.substr(0, 3) : ref, r.x + 39, y + 1);
    c.fillStyle("#141414");
    c.font(std::string("13px ") + FONT);
    c.textAlign("left");
    const bool rt = ref == "RT1" || ref == "RT4" || ref == "RT5";
    c.fillText(rt ? "RegioTram Kassel" : "KVG Linie " + ref, r.x + 78, y + 1);
  }
}

/** `string.trim()` (the white space a name can have round a break) */
std::string trimmed(const std::string& s) {
  const size_t a = s.find_first_not_of(" \t\n\r\f\v");
  if (a == std::string::npos) return "";
  const size_t b = s.find_last_not_of(" \t\n\r\f\v");
  return s.substr(a, b - a + 1);
}

/** The name of the stop: one line if it fits, else two, made smaller until it fits. */
void drawName(const Ctx2D& c, const Rect& r, const std::string& name) {
  plateBackground(c, r);
  c.fillStyle("#141414");
  c.textAlign("center");
  c.textBaseline("middle");
  const double room = r.w * 0.9;
  const auto fit = [&](const std::vector<std::string>& lines, double size) {
    c.font("bold " + jsStr(size) + "px " + FONT);
    double w = -INFINITY;
    for (const std::string& l : lines) w = std::max(w, c.measureText(l).width);
    return w > room ? (size * room) / w : size;
  };
  const double one = fit({name}, r.h * 0.5);
  std::vector<std::string> lines = {name};
  double size = one;
  if (one < r.h * 0.36) {
    // two lines, broken where they come out most even (before a bracket, after a dash, at a space)
    // (the characters looked at are ASCII: a byte of UTF-8 is one of them only where it is the whole character)
    std::optional<std::vector<std::string>> best;
    double bestW = INFINITY;
    for (size_t i = 1; i < name.size(); i++) {
      const char ch = name[i];
      const char prev = name[i - 1];
      if (ch != ' ' && ch != '(' && prev != '-' && prev != '/') continue;
      const std::string a = trimmed(name.substr(0, i));
      const std::string b = trimmed(name.substr(i));
      if (a.empty() || b.empty()) continue;
      c.font(std::string("bold 10px ") + FONT);
      const double w = std::max(c.measureText(a).width, c.measureText(b).width);
      if (w < bestW) {
        bestW = w;
        best = std::vector<std::string>{a, b};
      }
    }
    if (best) {
      const double two = fit(*best, r.h * 0.36);
      if (two > one) {
        lines = *best;
        size = two;
      }
    }
  }
  c.font("bold " + jsStr(size) + "px " + FONT);
  const double step = size * 1.08;
  for (size_t i = 0; i < lines.size(); i++)
    c.fillText(lines[i], r.x + r.w / 2, r.y + r.h / 2 + (static_cast<double>(i) - (static_cast<double>(lines.size()) - 1) / 2) * step + size * 0.04);
}

/** A page of plate pictures (1024 × 1024): the pictograms, a timetable, and 13 places for names. */
class SignPage {
 public:
  MaterialPtr material;
  /** free places for names, the next one last */
  std::vector<int> free;

  explicit SignPage(const std::vector<std::string>& lines = {}) : canvas_(PAGE, PAGE) {
    ctx_ = canvas_.getContext2D();
    ctx_.fillStyle("#8d9296");
    ctx_.fillRect(0, 0, PAGE, PAGE);
    for (const StopKind kind : {StopKind::Bus, StopKind::Tram, StopKind::Both}) drawSymbols(ctx_, kind);
    drawTimetable(ctx_, lines);
    texture_ = pageTexture(canvas_);
    material = basic({.map = texture_});
    const int n = static_cast<int>(NAME_RECTS().size());
    for (int i = 0; i < n; i++) free.push_back(n - 1 - i);
    MERGEABLE().insert(material.get());
  }

  void write(int slot, const std::string& name) {
    drawName(ctx_, NAME_RECTS()[static_cast<size_t>(slot)], name);
    texture_->needsUpdate();
  }

 private:
  Canvas canvas_;
  Ctx2D ctx_;
  TexturePtr texture_;
};

struct NameSlot {
  SignPage* page;
  int slot;
  int users;
};

std::string linesSignature(const std::vector<std::string>& lines) {
  std::string key;
  for (const std::string& l : lines) key += l + "\x1f";
  return key;
}

/** (the pages live as long as the program: their materials stand in MERGEABLE) */
std::map<std::string, std::vector<std::unique_ptr<SignPage>>>& pages() {
  static std::map<std::string, std::vector<std::unique_ptr<SignPage>>> p;
  return p;
}
std::unordered_map<std::string, NameSlot>& names() {
  static std::unordered_map<std::string, NameSlot> n;
  return n;
}

NameSlot& takeName(const std::string& name, const std::vector<std::string>& lines = {}) {
  const std::string sig = linesSignature(lines);
  const std::string cacheKey = sig + "\x1e" + name;
  auto it = names().find(cacheKey);
  if (it == names().end()) {
    std::vector<std::unique_ptr<SignPage>>& pool = pages()[sig];
    SignPage* page = nullptr;
    for (const std::unique_ptr<SignPage>& p : pool)
      if (!p->free.empty()) {
        page = p.get();
        break;
      }
    if (!page) {
      pool.push_back(std::make_unique<SignPage>(lines));
      page = pool.back().get();
    }
    const int slot = page->free.back();
    page->free.pop_back();
    page->write(slot, name);
    it = names().emplace(cacheKey, NameSlot{page, slot, 0}).first;
  }
  it->second.users++;
  return it->second;
}

void releaseName(const std::string& name, const std::vector<std::string>& lines = {}) {
  const std::string cacheKey = linesSignature(lines) + "\x1e" + name;
  const auto it = names().find(cacheKey);
  if (it == names().end() || --it->second.users > 0) return;
  it->second.page->free.push_back(it->second.slot);
  names().erase(it);
}

/** A picture from a page on a plate w × h at (x, y, z), facing −z (`front`) or +z. */
GeometryPtr pictureQuad(const Rect& r, double w, double h, double x, double y, double z, bool front) {
  const GeometryPtr g = planeGeometry(w, h);
  const float u0 = static_cast<float>((r.x + 3) / PAGE);
  const float u1 = static_cast<float>((r.x + r.w - 3) / PAGE);
  const float v1 = static_cast<float>(1 - (r.y + 3) / PAGE);
  const float v0 = static_cast<float>(1 - (r.y + r.h - 3) / PAGE);
  g->setAttribute("uv", attr(std::vector<float>{u0, v1, u1, v1, u0, v0, u1, v0}, 2));
  if (front) g->rotateY(PI_);
  g->translate(x, y, z);
  return g->toNonIndexed();
}

/** The pictures on the plates of a sign: pictograms and name on both sides, the timetable in front. */
GeometryPtr signPictures(StopKind kind, int slot) {
  std::vector<GeometryPtr> parts;
  for (const bool front : {true, false}) {
    const double z = front ? -PLATE_Z : PLATE_Z;
    parts.push_back(pictureQuad(SYMBOL_RECTS(kind), symbolWidth(kind), SYMBOL_H, 0, SYMBOL_Y, z, front));
    parts.push_back(pictureQuad(NAME_RECTS()[static_cast<size_t>(slot)], NAME_W, NAME_H, 0, NAME_Y, z, front));
  }
  parts.push_back(pictureQuad(TIMETABLE_RECT, 0.38, 0.54, 0, TIMETABLE_Y, -TIMETABLE_Z, true));
  return merged(parts);
}

// ------------------------------------------------------------------------------------ shelter, bench, bin
constexpr double SHELTER_DEPTH = 1.55;
constexpr double ROOF_Y = 2.4;

// The posters of the shelters, on one page shared by all: a network map inside, a landscape outside.
constexpr int POSTER_W = 512;
constexpr int POSTER_H = 992;
/** v of the white strip at the foot of the page (for the lamp under the roof) */
constexpr double WHITE_V = 1 - 1012.0 / 1024;

void drawNetworkMap(const Ctx2D& c, double x0) {
  c.save();
  c.translate(x0, 0);
  c.fillStyle("#f3f2ec");
  c.fillRect(0, 0, POSTER_W, POSTER_H);
  // Fulda river in Kassel and parks
  c.strokeStyle("#a9cbe0");
  c.lineWidth(28);
  c.beginPath();
  c.moveTo(-10, 300);
  c.bezierCurveTo(180, 380, 360, 250, 530, 340);
  c.stroke();
  c.fillStyle("#cfe3c0");
  c.beginPath();
  c.roundRect(330, 90, 140, 110, 30);
  c.fill();
  // Real KVG Kassel tram network schematic: 1-8 and RegioTram RT1/RT4/RT5.
  struct Line {
    const char* ref;
    const char* colour;
    std::vector<std::array<double, 2>> pts;
  };
  // Shared spine: Holländische Straße, Königsplatz, Rathaus, Auestadion, Mattenberg, Baunsberg, VW-Werk, Stadtmitte, Großenritte.
  const std::vector<Line> lines = {
      {"1", "#00954b", {{90, 60}, {110, 250}, {160, 430}, {250, 600}, {250, 780}}},
      {"2", "#0069b4", {{250, 600}, {290, 700}, {330, 780}, {410, 860}}},
      {"3", "#95c11f", {{250, 130}, {250, 400}, {250, 600}, {330, 780}}},
      {"4", "#f08100", {{420, 60}, {300, 300}, {250, 600}, {170, 820}, {80, 920}}},
      {"5", "#7f5ca3", {{250, 130}, {250, 400}, {250, 600}, {330, 780}, {410, 860}, {460, 930}}},
      {"6", "#8a4f38", {{110, 250}, {250, 400}, {250, 600}, {170, 820}}},
      {"7", "#fbba00", {{60, 130}, {250, 400}, {330, 500}, {420, 600}, {460, 700}}},
      {"8", "#00a5df", {{380, 60}, {330, 250}, {250, 400}, {170, 520}, {110, 640}}},
      {"RT1", "#e3000f", {{420, 60}, {330, 250}, {250, 400}, {250, 600}, {170, 820}}},
      {"RT4", "#7a2fb0", {{460, 700}, {330, 500}, {250, 400}, {160, 250}}},
      {"RT5", "#0069b4", {{250, 130}, {250, 400}, {330, 500}}},
  };
  c.lineJoin("round");
  c.lineCap("round");
  for (const Line& l : lines) {
    if (std::string(l.ref).rfind("RT", 0) == 0) {
      c.setLineDash({12, 8});
      c.lineWidth(6);
    } else {
      c.setLineDash({});
      c.lineWidth(10);
    }
    c.strokeStyle(l.colour);
    c.beginPath();
    for (size_t i = 0; i < l.pts.size(); i++) {
      if (i == 0) c.moveTo(l.pts[i][0], l.pts[i][1]);
      else c.lineTo(l.pts[i][0], l.pts[i][1]);
    }
    c.stroke();
  }
  c.setLineDash({});
  // Real key stops with names.
  struct Stop {
    const char* name;
    double x, y;
  };
  const std::vector<Stop> stops = {
      {"Holländische Str.", 250, 130}, {"Königsplatz", 250, 400}, {"Rathaus", 330, 500}, {"Auestadion", 420, 600},
      {"Mattenberg", 250, 600}, {"Baunsberg", 330, 780}, {"VW-Werk", 410, 860}, {"Stadtmitte", 350, 800},
      {"Großenritte", 460, 930}, {"Vellmar", 90, 60}, {"Wilhelmshöhe", 420, 60}, {"Hess. Lichtenau", 80, 920},
  };
  c.font(std::string("bold 17px ") + FONT);
  c.textBaseline("middle");
  for (const Stop& st : stops) {
    c.fillStyle("#ffffff");
    c.strokeStyle("#222");
    c.lineWidth(3);
    c.beginPath();
    c.arc(st.x, st.y, 9, 0, PI_ * 2);
    c.fill();
    c.stroke();
    c.fillStyle("#141414");
    c.textAlign(st.x > 330 ? "right" : "left");
    c.fillText(st.name, st.x + (st.x > 330 ? -13 : 13), st.y);
  }
  // Header and legend with real line numbers/colours.
  c.fillStyle("#2c3e57");
  c.fillRect(0, 0, POSTER_W, 58);
  c.fillStyle("#ffffff");
  c.font(std::string("bold 38px ") + FONT);
  c.textAlign("left");
  c.fillText("Liniennetz Kassel / Baunatal", 20, 31);
  c.font(std::string("bold 20px ") + FONT);
  for (size_t i = 0; i < lines.size(); i++) {
    const double x = 18 + static_cast<double>(i % 6) * 82;
    const double y = 955 + static_cast<double>(i / 6) * 26;
    c.fillStyle(lines[i].colour);
    c.fillRect(x, y, 64, 20);
    c.fillStyle("#ffffff");
    c.textAlign("center");
    c.fillText(lines[i].ref, x + 32, y + 10);
  }
  c.restore();
}

void drawLandscape(const Ctx2D& c, double x0) {
  c.save();
  c.translate(x0, 0);
  const CanvasGradient sky = c.createLinearGradient(0, 0, 0, 560);
  sky.addColorStop(0, "#5d97d0");
  sky.addColorStop(1, "#e6eef2");
  c.fillStyle(sky);
  c.fillRect(0, 0, POSTER_W, POSTER_H);
  c.fillStyle("#fff3c4");
  c.beginPath();
  c.arc(370, 230, 62, 0, PI_ * 2);
  c.fill();
  const auto hill = [&c](double y, double amp, const char* colour, double phase) {
    c.fillStyle(colour);
    c.beginPath();
    c.moveTo(0, POSTER_H);
    for (double x = 0; x <= POSTER_W; x += 16) c.lineTo(x, y - amp * std::sin(x / 90 + phase) - amp * 0.5 * std::sin(x / 37 + phase * 2));
    c.lineTo(POSTER_W, POSTER_H);
    c.fill();
  };
  hill(520, 40, "#a6c08e", 0.5);
  hill(600, 34, "#7da35e", 2.1);
  // a forest edge
  c.fillStyle("#3f6b3a");
  for (double x = -10; x < POSTER_W + 20; x += 22) {
    const double h = 50 + 25 * std::sin(x * 0.7);
    c.beginPath();
    c.moveTo(x - 16, 690);
    c.lineTo(x, 690 - h);
    c.lineTo(x + 16, 690);
    c.fill();
  }
  hill(740, 22, "#6e9a55", 4.0);
  // a path through the meadow
  c.fillStyle("#ddd2ab");
  c.beginPath();
  c.moveTo(220, POSTER_H);
  c.bezierCurveTo(250, 860, 330, 800, 300, 700);
  c.lineTo(312, 700);
  c.bezierCurveTo(360, 800, 330, 880, 330, POSTER_H);
  c.fill();
  c.restore();
}

MaterialPtr posters() {
  static const MaterialPtr posterMaterial = [] {
    const Canvas canvas(1024, 1024);
    const Ctx2D c = canvas.getContext2D();
    c.fillStyle("#ffffff");
    c.fillRect(0, 0, 1024, 1024);
    drawNetworkMap(c, 0);
    drawLandscape(c, 512);
    // (a little dimmer than white: a lit poster, not a lamp)
    const MaterialPtr m = basic({.color = Color(0xdedede), .map = pageTexture(canvas)});
    MERGEABLE().insert(m.get());
    return m;
  }();
  return posterMaterial;
}

/** A poster on the panel: a quad w × h at (x, y, z) facing +x (`side` 1) or −x. */
GeometryPtr posterQuad(double u0, double w, double h, double x, double y, double z, double side) {
  const GeometryPtr g = planeGeometry(w, h);
  const double u1 = u0 + (POSTER_W - 4) / 1024.0;
  const double v0 = 1 - (POSTER_H - 2) / 1024.0;
  g->setAttribute("uv", attr(std::vector<float>{static_cast<float>(u0), 1, static_cast<float>(u1), 1, static_cast<float>(u0), static_cast<float>(v0),
                                                static_cast<float>(u1), static_cast<float>(v0)},
                             2));
  g->rotateY((side * PI_) / 2);
  g->translate(x, y, z);
  return g->toNonIndexed();
}

GeometryPtr shelterFrame(double width) {
  Kit kit;
  const double hw = width / 2;
  const double hd = SHELTER_DEPTH / 2;
  const double p = 0.035;
  // posts at the corners, one more in the middle of the back of a long one
  std::vector<std::array<double, 2>> posts = {{-hw + p, -hd + p}, {hw - p, -hd + p}, {-hw + p, hd - p}, {hw - p, hd - p}};
  if (width > 3) posts.push_back({0, hd - p});
  for (const auto& [x, z] : posts) kit.box(x - p, x + p, 0, ROOF_Y, z - p, z + p, ANTHRACITE);
  // rails at the top and the foot of the glass walls
  for (const double y : {0.06, ROOF_Y - 0.08}) {
    kit.box(-hw + p, hw - p, y, y + 0.06, hd - p - 0.02, hd - p + 0.02, ANTHRACITE);
    kit.box(hw - p - 0.02, hw - p + 0.02, y, y + 0.06, -hd + p, hd - p, ANTHRACITE);
  }
  kit.box(-hw + p, hw - p, ROOF_Y - 0.08, ROOF_Y, -hd + p - 0.02, -hd + p + 0.02, ANTHRACITE);
  // the rim of the roof (its glass is with the glass)
  const double rx0 = -hw - 0.1;
  const double rx1 = hw + 0.1;
  const double rz0 = -hd - 0.22;
  const double rz1 = hd + 0.08;
  const double t = 0.07;
  kit.box(rx0, rx1, ROOF_Y, ROOF_Y + 0.12, rz0, rz0 + t, ANTHRACITE);
  kit.box(rx0, rx1, ROOF_Y, ROOF_Y + 0.12, rz1 - t, rz1, ANTHRACITE);
  kit.box(rx0, rx0 + t, ROOF_Y, ROOF_Y + 0.12, rz0 + t, rz1 - t, ANTHRACITE);
  kit.box(rx1 - t, rx1, ROOF_Y, ROOF_Y + 0.12, rz0 + t, rz1 - t, ANTHRACITE);
  for (const double x : {-hw / 2, 0.0, hw / 2}) kit.box(x - 0.025, x + 0.025, ROOF_Y + 0.04, ROOF_Y + 0.1, rz0 + t, rz1 - t, ANTHRACITE);
  // the poster panel at the left end: a box, its two big faces left open for the posters, with a border round them
  const double ax = -hw;
  const double az0 = -0.62;
  const double az1 = 0.66;
  const double ay0 = 0.14;
  const double ay1 = 2.2;
  const double d = 0.065;
  const double b = 0.05;
  kit.box(ax - d, ax + d, ay1 - 0.001, ay1 + 0.04, az0, az1, ANTHRACITE);
  kit.box(ax - d, ax + d, ay0 - 0.04, ay0 + 0.001, az0, az1, ANTHRACITE);
  kit.box(ax - d, ax + d, ay0, ay1, az0 - 0.04, az0, ANTHRACITE);
  kit.box(ax - d, ax + d, ay0, ay1, az1, az1 + 0.04, ANTHRACITE);
  for (const double s : {-1.0, 1.0}) {
    const double xf = ax + s * d;
    const double fx0 = std::min(xf, xf + s * 0.004);
    const double fx1 = std::max(xf, xf + s * 0.004);
    kit.box(fx0, fx1, ay1 - b, ay1, az0, az1, ANTHRACITE);
    kit.box(fx0, fx1, ay0, ay0 + b, az0, az1, ANTHRACITE);
    kit.box(fx0, fx1, ay0 + b, ay1 - b, az0, az0 + b, ANTHRACITE);
    kit.box(fx0, fx1, ay0 + b, ay1 - b, az1 - b, az1, ANTHRACITE);
  }
  for (const double z : {az0 + 0.15, az1 - 0.15}) kit.box(ax - 0.03, ax + 0.03, 0, ay0 - 0.04, z - 0.03, z + 0.03, ANTHRACITE);
  // the bench along the back: wooden slats on two brackets
  const double bx0 = -hw + 0.32;
  const double bx1 = hw - 0.12;
  const double sz0 = hd - 0.47;
  const double sz1 = hd - 0.08;
  const double slat = (sz1 - sz0 - 0.04) / 3;
  for (int i = 0; i < 3; i++) {
    const double z = sz0 + i * (slat + 0.02);
    kit.box(bx0, bx1, SEAT_HEIGHT - 0.035, SEAT_HEIGHT, z, z + slat, WOOD);
  }
  for (const double x : {bx0 + 0.35, bx1 - 0.35}) {
    kit.box(x - 0.025, x + 0.025, 0, SEAT_HEIGHT - 0.035, hd - 0.3, hd - 0.25, ANTHRACITE);
    kit.box(x - 0.025, x + 0.025, SEAT_HEIGHT - 0.075, SEAT_HEIGHT - 0.035, sz0 + 0.02, sz1, ANTHRACITE);
    kit.box(x - 0.08, x + 0.08, 0, 0.012, hd - 0.36, hd - 0.19, ANTHRACITE);
  }
  return kit.geometry();
}

GeometryPtr shelterGlass(double width) {
  Kit kit;
  const double hw = width / 2;
  const double hd = SHELTER_DEPTH / 2;
  const double p = 0.035;
  const double y0 = 0.12;
  const double y1 = ROOF_Y - 0.08;
  const uint32_t tint = 0xc4d4dc;
  const auto pane = [&kit](double w, double h, double x, double y, double z, double turn, uint32_t colour, double alpha) {
    const GeometryPtr g = planeGeometry(w, h);
    g->rotateY(turn);
    g->translate(x, y, z);
    kit.add(g, colour, alpha);
  };
  const std::vector<std::array<double, 2>> back =
      width > 3 ? std::vector<std::array<double, 2>>{{-hw + 2 * p, -p}, {p, hw - 2 * p}} : std::vector<std::array<double, 2>>{{-hw + 2 * p, hw - 2 * p}};
  for (const auto& [a, b] : back) {
    pane(b - a, y1 - y0, (a + b) / 2, (y0 + y1) / 2, hd - p, 0, tint, 0.2);
    // a frosted band at eye height, so that nobody walks into the glass
    pane(b - a, 0.09, (a + b) / 2, 1.5, hd - p, 0, 0xf2f4f4, 0.55);
  }
  pane(SHELTER_DEPTH - 4 * p, y1 - y0, hw - p, (y0 + y1) / 2, 0, PI_ / 2, tint, 0.2);
  pane(SHELTER_DEPTH - 4 * p, 0.09, hw - p, 1.5, 0, PI_ / 2, 0xf2f4f4, 0.55);
  // the roof: glass, a little milky
  kit.add(lean(planeGeometry(width + 0.06, SHELTER_DEPTH + 0.16), -PI_ / 2, 0, ROOF_Y + 0.07, -0.07), 0xe4ecef, 0.42);
  return kit.geometry();
}

/** The posters on both faces of the panel, and the white lamp under the front of the roof. */
GeometryPtr shelterLights(double width) {
  const double hw = width / 2;
  const double hd = SHELTER_DEPTH / 2;
  const double w = 0.66 + 0.62 - 0.1;
  const double h = 2.2 - 0.14 - 0.1;
  const double zc = (0.66 - 0.62) / 2;
  const double yc = (2.2 + 0.14) / 2;
  const GeometryPtr lamp = moved(boxGeometry(width - 0.3, 0.025, 0.04), 0, ROOF_Y - 0.02, -hd + 0.035)->toNonIndexed();
  const AttrPtr uv = lamp->uv();
  for (size_t i = 0; i < uv->count(); i++) uv->setXY(i, 0.5, WHITE_V);
  std::vector<GeometryPtr> parts = {posterQuad(2 / 1024.0, w, h, -hw + 0.0655, yc, zc, 1), posterQuad(514 / 1024.0, w, h, -hw - 0.0655, yc, zc, -1), lamp};
  return merged(parts);
}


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

// ------------------------------------------------------------------------------------ light signals
// The lit symbols of the tram signals: white on black, with a soft glow, on one shared page of
// 4 × 2 cells: bar, point, triangle, A, angle, short bar.
constexpr int GLOW_CELL = 128;

Canvas drawGlows() {
  const Canvas canvas(GLOW_CELL * 4, GLOW_CELL * 2);
  const Ctx2D c = canvas.getContext2D();
  c.fillStyle("#000000");
  c.fillRect(0, 0, canvas.width(), canvas.height());
  const auto cell = [&c](int i, const std::function<void()>& draw) {
    c.save();
    c.translate((i % 4) * GLOW_CELL + GLOW_CELL / 2.0, std::floor(i / 4.0) * GLOW_CELL + GLOW_CELL / 2.0);
    c.fillStyle("#ffffff");
    c.strokeStyle("#ffffff");
    // a faint halo, a narrow bright one, the light itself: little glow, so that the shape still
    // shows when the symbol is only a few pixels big
    for (const auto& [blur, alpha] : std::vector<std::array<double, 2>>{{14, 0.45}, {5, 0.9}, {0, 1}}) {
      c.shadowColor("rgba(255, 255, 255, " + jsStr(alpha) + ")");
      c.shadowBlur(blur);
      draw();
    }
    c.restore();
  };
  const double C = GLOW_CELL;
  // the bar (0.30 × 0.07 m in a 0.40 m cell)
  cell(0, [&] {
    c.beginPath();
    c.roundRect(-0.375 * C, -0.085 * C, 0.75 * C, 0.17 * C, 0.05 * C);
    c.fill();
  });
  // the point (0.10 m in a 0.24 m cell)
  cell(1, [&] {
    c.beginPath();
    c.arc(0, 0, 0.21 * C, 0, PI_ * 2);
    c.fill();
  });
  // the triangle pointing down (0.24 m wide in a 0.36 m cell)
  cell(2, [&] {
    c.beginPath();
    c.moveTo(-0.34 * C, -0.22 * C);
    c.lineTo(0.34 * C, -0.22 * C);
    c.lineTo(0, 0.37 * C);
    c.closePath();
    c.fill();
  });
  // the A
  cell(3, [&] {
    c.font("bold " + jsStr(0.62 * C) + "px " + FONT);
    c.textAlign("center");
    c.textBaseline("middle");
    c.fillText("A", 0, 0.03 * C);
  });
  // the angle, its tip up (0.16 m wide in a 0.26 m cell)
  cell(4, [&] {
    c.lineWidth(0.12 * C);
    c.lineJoin("miter");
    c.lineCap("butt");
    c.beginPath();
    c.moveTo(-0.3 * C, 0.2 * C);
    c.lineTo(0, -0.18 * C);
    c.lineTo(0.3 * C, 0.2 * C);
    c.stroke();
  });
  // the short bar below the angle
  cell(5, [&] { c.fillRect(-0.3 * C, -0.06 * C, 0.6 * C, 0.12 * C); });
  return canvas;
}

/** the height of the picture being drawn (pixels): set before each lit symbol is drawn */
const UniformPtr& glowView() {
  static const UniformPtr u = std::make_shared<Uniform>(1080.0);
  return u;
}

/**
 * The material of the lit symbols: added light, not tone-mapped.  Far off a
 * symbol grows and comes a little towards the viewer, as a bright light
 * glares: so much that the bar of a tram signal stays some 11 pixels long
 * (up to five times its size) – its direction can still be told at 100 m,
 * where the head itself is only a few pixels wide.  Near by (in a 60° view of
 * 1080 pixels: closer than about 26 m) it keeps its own size.
 * (The shader is the original's, captured: tools/glsl/stops.mjs.)
 */
MaterialPtr glows() {
  static const MaterialPtr glowMaterial = [] {
    const TexturePtr tex = pageTexture(drawGlows());
    const MaterialPtr m =
        basic({.color = Color(0xfff6ea), .map = tex, .transparent = true, .depthWrite = false, .toneMapped = false, .blending = Blending::Additive});
    m->patch = gamePatch("signalGlow");
    m->patch->uniforms["uFsViewH"] = glowView();
    return m;
  }();
  return glowMaterial;
}

/** A lit symbol: a quad `size` wide facing −z, around its middle, showing cell i of the glow page. */
GeometryPtr glowQuad(int i, double size) {
  return sharedGeometry("glow:" + std::to_string(i) + ":" + jsStr(size), [i, size] {
    const GeometryPtr g = planeGeometry(size, size);
    const double u0 = ((i % 4) * GLOW_CELL + 1.0) / (GLOW_CELL * 4);
    const double u1 = ((i % 4) * GLOW_CELL + GLOW_CELL - 1.0) / (GLOW_CELL * 4);
    const double v1 = 1 - (std::floor(i / 4.0) * GLOW_CELL + 1) / (GLOW_CELL * 2);
    const double v0 = 1 - (std::floor(i / 4.0) * GLOW_CELL + GLOW_CELL - 1) / (GLOW_CELL * 2);
    g->setAttribute("uv", attr(std::vector<float>{static_cast<float>(u0), static_cast<float>(v1), static_cast<float>(u1), static_cast<float>(v1),
                                                  static_cast<float>(u0), static_cast<float>(v0), static_cast<float>(u1), static_cast<float>(v0)},
                               2));
    g->rotateY(PI_);
    return g;
  });
}

std::shared_ptr<Mesh> glowMesh(int i, double size, double x, double y, double z) {
  const std::shared_ptr<Mesh> m = make<Mesh>(glowQuad(i, size), glows());
  m->position.set(x, y, z);
  m->visible = false;
  m->onBeforeRender = [](Renderer& renderer, Scene&, Camera&) {
    Vector4 viewport;
    glowView()->value = renderer.getCurrentViewport(viewport).w;
  };
  // (after the glass of the shelters, like the other added light)
  m->renderOrder = 2;
  return m;
}

/** The heights of the lamps of a tram signal's head (above its middle) and the depth of its housing. */
constexpr double TRAM_LAMP_Y = 0.24;
constexpr double TRAM_POINT_Y = -0.15;
constexpr double TRAM_A_Y = -0.38;
constexpr double TRAM_DEPTH = 0.2;
constexpr double TRAM_BACK_H = 1.16;
constexpr double TRAM_POLE = 3.5;

/** the slant of the bar: as the driver sees it, F 2 rises to the right and F 3 to the left */
double BAR_ANGLE(TramAspect a) {
  return a == TramAspect::F1 ? PI_ / 2 : a == TramAspect::F2 ? -PI_ / 4 : a == TramAspect::F3 ? PI_ / 4 : 0;
}

GeometryPtr tramHead() {
  Kit kit;
  // the back plate: black with a white rim, so that the head stands out against anything behind it
  const double bw = 0.62;
  const double bh = TRAM_BACK_H;
  const double r = 0.045;
  kit.box(-bw / 2 + r, bw / 2 - r, -bh / 2 + r, bh / 2 - r, 0, 0.02, HOUSING);
  kit.box(-bw / 2, bw / 2, bh / 2 - r, bh / 2, 0, 0.02, 0xe8e8e4);
  kit.box(-bw / 2, bw / 2, -bh / 2, -bh / 2 + r, 0, 0.02, 0xe8e8e4);
  kit.box(-bw / 2, -bw / 2 + r, -bh / 2 + r, bh / 2 - r, 0, 0.02, 0xe8e8e4);
  kit.box(bw / 2 - r, bw / 2, -bh / 2 + r, bh / 2 - r, 0, 0.02, 0xe8e8e4);
  // the housing, the lenses (black when dark), the hoods over them
  kit.box(-0.21, 0.21, -0.5, 0.52, -TRAM_DEPTH, 0, HOUSING);
  for (const auto& [y, rl, len] : std::vector<std::array<double, 3>>{{TRAM_LAMP_Y, 0.18, 0.2}, {TRAM_POINT_Y, 0.1, 0.13}, {TRAM_A_Y, 0.085, 0.1}}) {
    const GeometryPtr lens = circleGeometry(rl, 24);
    lens->rotateY(PI_);
    lens->translate(0, y, -TRAM_DEPTH - 0.004);
    kit.add(lens, 0x0b0c0d);
    visor(kit, y, -TRAM_DEPTH, rl + 0.015, len);
  }
  return kit.geometry();
}

constexpr double SWITCH_Y = 1.42;
constexpr double SWITCH_DEPTH = 0.15;

GeometryPtr switchHead() {
  Kit kit;
  kit.box(-0.17, 0.17, -0.18, 0.18, -SWITCH_DEPTH, 0, HOUSING);
  const GeometryPtr lens = circleGeometry(0.14, 24);
  lens->rotateY(PI_);
  lens->translate(0, 0, -SWITCH_DEPTH - 0.004);
  kit.add(lens, 0x0b0c0d);
  visor(kit, 0, -SWITCH_DEPTH, 0.155, 0.1);
  return kit.geometry();
}

// ------------------------------------------------------------------------------------ departure board
/** The housing (width, height, top edge in m), the rows it shows, and its picture (pixels, about the shape of its screens). */
struct BoardDims {
  double w, h, top;
  int rows, cw, ch;
};
const BoardDims& BOARD_DIMS(BoardSize size) {
  static const BoardDims board{1.0, 0.42, 2.72, 3, 512, 192};
  static const BoardDims small{0.62, 0.25, 2.25, 2, 384, 128};
  return size == BoardSize::Board ? board : small;
}

/** What a display shows while it sleeps (too far away to be read): a dark screen, one material for all of them. */
MaterialPtr DARK_SCREEN() {
  static const MaterialPtr m = basic({.color = Color(0x070707), .toneMapped = false});
  return m;
}

GeometryPtr departurePost(bool pole, BoardSize size) {
  const BoardDims& D = BOARD_DIMS(size);
  const double w = D.w;
  const double h = D.h;
  const double top = D.top;
  Kit kit;
  const double y0 = top - h;
  const double r = size == BoardSize::Board ? 0.05 : 0.04;
  if (pole) kit.cyl(0, 0, 0, y0 + 0.05, r, r, ANTHRACITE);
  const double d = 0.07;
  const double b = 0.04;
  // the housing: a frame round the two screens, a little roof on top
  kit.box(-w / 2, w / 2, top - b, top, -d, d, ANTHRACITE);
  kit.box(-w / 2, w / 2, y0, y0 + b, -d, d, ANTHRACITE);
  kit.box(-w / 2, -w / 2 + b, y0 + b, top - b, -d, d, ANTHRACITE);
  kit.box(w / 2 - b, w / 2, y0 + b, top - b, -d, d, ANTHRACITE);
  kit.box(-w / 2 + b, w / 2 - b, y0 + b, top - b, -d + 0.02, d - 0.02, 0x101112);
  kit.box(-w / 2 - 0.03, w / 2 + 0.03, top, top + 0.025, -d - 0.04, d + 0.04, ANTHRACITE);
  return kit.geometry();
}

GeometryPtr departureScreens(BoardSize size) {
  const BoardDims& D = BOARD_DIMS(size);
  std::vector<GeometryPtr> parts;
  for (const bool front : {true, false}) {
    const GeometryPtr g = planeGeometry(D.w - 0.08, D.h - 0.08);
    if (front) g->rotateY(PI_);
    g->translate(0, D.top - D.h / 2, front ? -0.0705 : 0.0705);
    parts.push_back(g->toNonIndexed());
  }
  return merged(parts);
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

// ------------------------------------------------------------------------------------ overhead line
/** the distance between the droppers that hang the contact wire from the messenger */
constexpr double DROPPER = 4.5;

/** `geometry.rotateZ(angle).translate(x, y, z)`, which the original writes in one line */
GeometryPtr turnedZ(GeometryPtr g, double angle, double x, double y, double z) {
  g->rotateZ(angle);
  g->translate(x, y, z);
  return g;
}

GeometryPtr mastShape(double arm) {
  Kit kit;
  const double top = 7.0;
  const double yArm = CONTACT_WIRE_HEIGHT + MESSENGER_ABOVE + 0.05;
  kit.box(-0.25, 0.25, -0.02, 0.1, -0.25, 0.25, CONCRETE);
  kit.cyl(0, 0, 0.1, 0.13, 0.17, 0.17, MAST_GREY, 14);
  kit.cyl(0, 0, 0.13, top, 0.12, 0.085, MAST_GREY, 14);
  kit.cyl(0, 0, top, top + 0.04, 0.095, 0.095, ANTHRACITE, 14);
  // the bracket arm, its stay, the insulators near the mast
  const double x0 = 0.08;
  const double x1 = std::max(0.4, arm + 0.12);
  kit.rod({x0, yArm, 0}, {x1, yArm, 0}, 0.03, MAST_GREY);
  kit.rod({x0, yArm + 0.62, 0}, {std::max(0.35, arm * 0.72), yArm + 0.02, 0}, 0.022, MAST_GREY);
  kit.cyl(0, 0, yArm - 0.06, yArm + 0.7, 0.13, 0.13, ANTHRACITE, 14);
  kit.add(turnedZ(cylinderGeometry(0.048, 0.048, 0.22, 10), PI_ / 2, 0.32, yArm, 0), 0x6b4f3f);
  // where the wires hang: the clamp of the messenger, the dropper, the clamp of the contact wire,
  // and a light registration arm that holds the contact wire sideways
  kit.box(arm - 0.03, arm + 0.03, yArm - 0.08, yArm - 0.03, -0.05, 0.05, ANTHRACITE);
  kit.rod({arm, yArm - 0.05, 0}, {arm, CONTACT_WIRE_HEIGHT + 0.02, 0}, 0.007, 0x50565c, 5);
  kit.box(arm - 0.02, arm + 0.02, CONTACT_WIRE_HEIGHT - 0.01, CONTACT_WIRE_HEIGHT + 0.03, -0.04, 0.04, ANTHRACITE);
  const double xr = std::max(0.3, arm - 0.6);
  kit.rod({xr, CONTACT_WIRE_HEIGHT + 0.25, 0}, {arm, CONTACT_WIRE_HEIGHT + 0.02, 0}, 0.012, 0x50565c, 6);
  kit.rod({x0, CONTACT_WIRE_HEIGHT + 0.25, 0}, {xr, CONTACT_WIRE_HEIGHT + 0.25, 0}, 0.016, MAST_GREY, 6);
  kit.add(turnedZ(cylinderGeometry(0.04, 0.04, 0.18, 10), PI_ / 2, std::min(xr, 0.3), CONTACT_WIRE_HEIGHT + 0.25, 0), 0x6b4f3f);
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

// --- 2.6 lane n --- (a stop's tactile paving and its lamp: STOP_FLAG_TACTILE, STOP_FLAG_LIT – the editor's "Tactile paving" / "Lit")
namespace {

GeometryPtr tactileShape() {
  // white ribbed slabs along the kerb: 4 m long, 0.3 m deep, the ribs across the way people walk to the door
  Kit kit;
  kit.box(-2.0, 2.0, 0.0, 0.015, -0.15, 0.15, 0xdedcd4);
  for (int i = 0; i < 4; i++) {
    const double z = -0.105 + i * 0.07;
    kit.box(-2.0, 2.0, 0.015, 0.03, z - 0.012, z + 0.012, 0xf3f1ea);
  }
  return kit.geometry();
}

GeometryPtr stopLampPost() {
  Kit kit;
  kit.cyl(0, 0, 0, 0.14, 0.1, 0.1, 0x2a2e31, 12);
  kit.cyl(0, 0, 0.14, 4.2, 0.06, 0.045, 0x50565c, 12);
  // the arm with the lamp's housing, out over where people wait (towards the road: −z)
  kit.box(-0.04, 0.04, 4.16, 4.22, -0.75, 0.05, 0x50565c);
  kit.box(-0.16, 0.16, 4.1, 4.2, -0.95, -0.45, 0x2a2e31);
  return kit.geometry();
}

GeometryPtr stopLampGlassShape() { return moved(boxGeometry(0.26, 0.03, 0.42), 0, 4.085, -0.7); }

GeometryPtr stopLampPoolShape() {
  const GeometryPtr g = circleGeometry(3.4, 28);
  g->rotateX(-PI_ / 2);
  g->translate(0, 0.04, -0.7);
  return g;
}

/** the glass: grey by day, warm white at night (unlit: its colour is what is seen) – as the street lamps' (render/props.cpp) */
MaterialPtr stopLampGlass() {
  static const MaterialPtr m = basic({.color = Color(0x8c8c86), .toneMapped = false});
  return m;
}

/** the light it throws on the ground: nothing by day */
MaterialPtr stopLampPool() {
  static const MaterialPtr m = basic({.color = Color(0x000000),
                                      .transparent = true,
                                      .depthWrite = false,
                                      .toneMapped = false,
                                      .blending = Blending::Additive,
                                      .polygonOffset = true,
                                      .polygonOffsetFactor = -2,
                                      .polygonOffsetUnits = -4});
  return m;
}

double stopLampsOn = 0;

}  // namespace

std::shared_ptr<Group> tactilePaving() {
  const std::shared_ptr<Group> g = make<Group>();
  g->name = "stop tactile paving";
  g->add(meshOf(sharedGeometry("stop-tactile", tactileShape), PAINT(), false, true));
  return g;
}

std::shared_ptr<Group> stopLamp() {
  const std::shared_ptr<Group> g = make<Group>();
  g->name = "stop lamp";
  g->add(meshOf(sharedGeometry("stop-lamp-post", stopLampPost), PAINT()));
  const std::shared_ptr<Mesh> glass = meshOf(sharedGeometry("stop-lamp-glass", stopLampGlassShape), stopLampGlass(), false, false);
  glass->name = "stop lamp glass";
  g->add(glass);
  const std::shared_ptr<Mesh> pool = meshOf(sharedGeometry("stop-lamp-pool", stopLampPoolShape), stopLampPool(), false, false);
  pool->name = "stop lamp light";
  g->add(pool);
  return g;
}

void stopLampsNight(double dark) {
  const double on = std::clamp((dark - 0.05) / 0.45, 0.0, 1.0);
  stopLampsOn = on;
  stopLampGlass()->color.setRGB(0.26 + 0.74 * on, 0.26 + 0.6 * on, 0.25 + 0.39 * on);
  stopLampPool()->color.setRGB(0.3 * on, 0.25 * on, 0.17 * on);
}

double stopLampsLit() { return stopLampsOn; }
// --- lane n: end ---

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

std::shared_ptr<Group> stopSign(StopKind kind, const std::string& name, const std::vector<std::string>& lines) {
  const std::shared_ptr<Group> g = make<Group>();
  g->name = "stop sign " + name;
  g->add(meshOf(sharedGeometry(std::string("sign-post:") + kindName(kind), [kind] { return signPost(kind); }), PAINT()));
  g->add(meshOf(sharedGeometry("sign-224", sign224), FACE(), false, false));
  const NameSlot& n = takeName(name, lines);
  const int slot = n.slot;
  const std::string materialKey = std::string("sign-pictures:") + kindName(kind) + ":" + std::to_string(slot) + ":" + std::to_string(reinterpret_cast<uintptr_t>(n.page));
  g->add(meshOf(sharedGeometry(materialKey, [kind, slot] { return signPictures(kind, slot); }), n.page->material, false, false));
  const std::shared_ptr<bool> released = std::make_shared<bool>(false);
  onRelease(*g, [released, name, lines] {
    if (*released) return;
    *released = true;
    releaseName(name, lines);
  });
  return g;
}

std::shared_ptr<Group> mergeStatic(Object3D& root) {
  root.updateMatrixWorld(true);
  Matrix4 toRoot = root.matrixWorld;
  toRoot.invert();
  const std::shared_ptr<Group> out = make<Group>();
  out->name = !root.name.empty() ? root.name + " (merged)" : "merged";
  out->position = root.position;
  out->quaternion = root.quaternion;
  out->scale = root.scale;
  struct Entry {
    MaterialPtr material;
    std::vector<GeometryPtr> geos;
    bool lines;
    bool cast;
    bool receive;
    int order;
  };
  // (in the order the materials are met: a Map of the original)
  std::vector<Entry> byMaterial;
  std::vector<std::function<void()>> released;
  std::vector<ObjectPtr> keep;
  Matrix4 m;
  const auto drawn = [](const Object3D& o) {
    return o.type == ObjectType::Mesh || o.type == ObjectType::InstancedMesh || o.type == ObjectType::Line || o.type == ObjectType::LineSegments ||
           o.type == ObjectType::Points || o.type == ObjectType::Sprite;
  };
  const std::function<void(Object3D&)> visit = [&](Object3D& o) {
    if (&o != &root && o.userData.contains("dynamic") && o.userData.at("dynamic") != 0) {
      keep.push_back(o.shared_from_this());
      return;
    }
    if (std::function<void()> r = takeRelease(o)) released.push_back(std::move(r));
    const bool isMesh = o.type == ObjectType::Mesh;
    const bool isLines = o.type == ObjectType::LineSegments;
    Mesh* mesh = isMesh || isLines ? static_cast<Mesh*>(&o) : nullptr;
    if (mesh && mesh->material && mesh->materials.empty() && MERGEABLE().contains(mesh->material.get())) {
      const MaterialPtr& material = mesh->material;
      auto entry = std::find_if(byMaterial.begin(), byMaterial.end(), [&](const Entry& e) { return e.material == material; });
      if (entry == byMaterial.end()) {
        byMaterial.push_back(Entry{material, {}, isLines, false, false, o.renderOrder});
        entry = byMaterial.end() - 1;
      }
      const GeometryPtr& geo = mesh->geometry;
      const GeometryPtr copy = geo->index ? geo->toNonIndexed() : geo->clone();
      copy->applyMatrix4(m.multiplyMatrices(toRoot, o.matrixWorld));
      entry->geos.push_back(copy);
      entry->cast = entry->cast || o.castShadow;
      entry->receive = entry->receive || o.receiveShadow;
    } else if (&o != &root && drawn(o)) {
      keep.push_back(o.shared_from_this());
      return;
    }
    const std::vector<ObjectPtr> children = o.children;
    for (const ObjectPtr& c : children) visit(*c);
  };
  visit(root);
  for (Entry& e : byMaterial) {
    const GeometryPtr geo = mergeGeometries(e.geos, false);
    e.geos.clear();
    if (!geo) continue;
    geo->computeBoundingSphere();
    std::shared_ptr<Mesh> obj;
    if (e.lines) obj = make<LineSegments>(geo, e.material);
    else obj = meshOf(geo, e.material, e.cast, e.receive);
    obj->renderOrder = e.order;
    out->add(obj);
  }
  for (const ObjectPtr& o : keep) {
    // the same place relative to the root as before
    m.multiplyMatrices(toRoot, o->matrixWorld);
    o->removeFromParent();
    m.decompose(o->position, o->quaternion, o->scale);
    out->add(o);
  }
  root.clear();
  if (!released.empty())
    onRelease(*out, [list = std::move(released)]() mutable {
      for (const std::function<void()>& r : list) r();
      list.clear();
    });
  return out;
}

void releaseModel(Object3D& object) {
  object.traverse([](Object3D& o) {
    if (std::function<void()> release = takeRelease(o)) release();
  });
}

std::shared_ptr<Group> catenaryMast(double arm) {
  const double a = jsRound(std::max(0.0, arm) * 20) / 20;
  const std::shared_ptr<Group> g = make<Group>();
  g->name = "overhead line mast";
  // Thin catenary masts skip shadow casting to avoid hundreds of sub-texel shadow draws.
  g->add(meshOf(sharedGeometry("mast:" + jsStr(a), [a] { return mastShape(a); }), PAINT(), false, true));
  return g;
}

MaterialPtr contactWireMaterial() { return WIRE(); }

void appendContactWireSegments(const std::vector<float>& points, bool messenger, double ox, double oy, double oz, std::vector<float>& seg) {
  const size_t n = points.size() / 3;
  if (n < 2) return;
  const auto push = [&seg](double x0, double y0, double z0, double x1, double y1, double z1) {
    for (const double v : {x0, y0, z0, x1, y1, z1}) seg.push_back(static_cast<float>(v));
  };
  double next = DROPPER / 2;
  for (size_t i = 0; i + 1 < n; i++) {
    const double ax = points[i * 3] - ox;
    const double ay = points[i * 3 + 1] - oy;
    const double az = points[i * 3 + 2] - oz;
    const double bx = points[i * 3 + 3] - ox;
    const double by = points[i * 3 + 4] - oy;
    const double bz = points[i * 3 + 5] - oz;
    push(ax, ay, az, bx, by, bz);
    if (!messenger) continue;
    push(ax, ay + MESSENGER_ABOVE, az, bx, by + MESSENGER_ABOVE, bz);
    const double len = std::hypot(bx - ax, by - ay, bz - az);
    for (; next <= len; next += DROPPER) {
      const double t = next / len;
      const double x = ax + (bx - ax) * t;
      const double y = ay + (by - ay) * t;
      const double z = az + (bz - az) * t;
      push(x, y, z, x, y + MESSENGER_ABOVE, z);
    }
    next -= len;
  }
}

ObjectPtr contactWire(const std::vector<float>& points, bool messenger) {
  const size_t n = points.size() / 3;
  const double ox = n > 0 ? points[0] : 0;
  const double oy = n > 0 ? points[1] : 0;
  const double oz = n > 0 ? points[2] : 0;
  std::vector<float> seg;
  appendContactWireSegments(points, messenger, ox, oy, oz, seg);
  const GeometryPtr g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(seg), 3));
  const std::shared_ptr<LineSegments> lines = make<LineSegments>(g, WIRE());
  lines->position.set(ox, oy, oz);
  lines->name = "overhead line";
  return lines;
}

std::shared_ptr<Group> shelter(double width) {
  const double w = std::max(1.8, jsRound(width * 10) / 10);
  const std::shared_ptr<Group> g = make<Group>();
  g->name = "shelter";
  g->add(meshOf(sharedGeometry("shelter-frame:" + jsStr(w), [w] { return shelterFrame(w); }), PAINT()));
  g->add(meshOf(sharedGeometry("shelter-lights:" + jsStr(w), [w] { return shelterLights(w); }), posters(), false, false));
  const std::shared_ptr<Mesh> glass = meshOf(sharedGeometry("shelter-glass:" + jsStr(w), [w] { return shelterGlass(w); }), GLASS(), false, false);
  // (drawn after what stands behind it)
  glass->renderOrder = 1;
  g->add(glass);
  return g;
}

TramSignal::TramSignal(bool pole) {
  group->name = "tram signal";
  group->userData["dynamic"] = 1;
  const double z = -TRAM_DEPTH - 0.012;
  bar = glowMesh(0, 0.4, 0, TRAM_LAMP_Y, z);
  triangle = glowMesh(2, 0.36, 0, TRAM_LAMP_Y, z);
  point = glowMesh(1, 0.24, 0, TRAM_POINT_Y, z);
  request = glowMesh(3, 0.17, 0, TRAM_A_Y, z);
  head->add(bar, triangle, point, request);
  if (pole) {
    // Combine pole and static head into one shared mesh (no shadow casting on thin 6 cm post).
    group->add(meshOf(sharedGeometry("tram-head-poled", [] {
                        GeometryPtr h = tramHead();
                        h->translate(0, TRAM_POLE - TRAM_BACK_H / 2, -0.06);
                        GeometryPtr p = Kit().cyl(0, 0, 0, TRAM_POLE, 0.06, 0.05, 0x4a4f54).cyl(0, 0, 0, 0.04, 0.12, 0.12, 0x4a4f54).geometry();
                        return mergeGeometries({h->index ? h->toNonIndexed() : h, p->index ? p->toNonIndexed() : p}, false);
                      }),
                      PAINT(), false, true));
    head->position.set(0, TRAM_POLE - TRAM_BACK_H / 2, -0.06);
  } else {
    head->add(meshOf(sharedGeometry("tram-head", tramHead), PAINT(), false, true));
  }
  group->add(head);
}

void TramSignal::set(TramAspect a) {
  current = a;
  const bool isBar = a == TramAspect::F0 || a == TramAspect::F1 || a == TramAspect::F2 || a == TramAspect::F3;
  bar->visible = isBar;
  if (isBar) bar->rotation.z = BAR_ANGLE(a);
  triangle->visible = a == TramAspect::F5;
  point->visible = a == TramAspect::F4;
}

void TramSignal::setRequest(bool on) { request->visible = on; }

SwitchSignal::SwitchSignal(bool pole) {
  group->name = "points signal";
  group->userData["dynamic"] = 1;
  angle = glowMesh(4, 0.24, 0, 0.025, -SWITCH_DEPTH - 0.012);
  bar = glowMesh(5, 0.24, 0, -0.085, -SWITCH_DEPTH - 0.012);
  head->add(angle, bar);
  if (pole) {
    // Combine thin 4 cm post and static head into one shared mesh to halve points-signal draw calls.
    group->add(meshOf(sharedGeometry("switch-head-poled", [] {
                        GeometryPtr h = switchHead();
                        h->translate(0, SWITCH_Y, -0.045);
                        GeometryPtr p = Kit().cyl(0, 0, 0, SWITCH_Y, 0.04, 0.04, GALVANISED).geometry();
                        return mergeGeometries({h->index ? h->toNonIndexed() : h, p->index ? p->toNonIndexed() : p}, false);
                      }),
                      PAINT(), false, true));
    head->position.set(0, SWITCH_Y, -0.045);
  } else {
    head->add(meshOf(sharedGeometry("switch-head", switchHead), PAINT(), false, true));
  }
  group->add(head);
}

void SwitchSignal::set(SwitchAspect a) {
  current = a;
  angle->visible = a != SwitchAspect::Dark;
  // (seen by the driver: to the right is −x)
  angle->rotation.z = a == SwitchAspect::W2 || a == SwitchAspect::W12 ? PI_ / 2 : a == SwitchAspect::W3 || a == SwitchAspect::W13 ? -PI_ / 2 : 0;
  bar->visible = a == SwitchAspect::W11 || a == SwitchAspect::W12 || a == SwitchAspect::W13;
}

std::shared_ptr<Mesh> platform(const std::vector<std::array<double, 3>>& centreline, double width, double height, int edgeSide) {
  using V3 = std::array<double, 3>;
  // (points closer than 1 cm together are one)
  std::vector<V3> pts;
  for (const V3& p : centreline) {
    if (pts.empty() || std::hypot(p[0] - pts.back()[0], p[2] - pts.back()[2]) > 0.01) pts.push_back(p);
  }
  const GeometryPtr g = make<BufferGeometry>();
  const std::shared_ptr<Mesh> mesh = make<Mesh>(g, PLATFORM());
  mesh->name = "platform";
  mesh->castShadow = true;
  mesh->receiveShadow = true;
  if (pts.size() < 2) {
    g->setAttribute("position", attr(std::vector<float>{}, 3));
    return mesh;
  }
  const auto [ox, oy, oz] = pts[0];
  const size_t n = pts.size();
  const double hw = width / 2;
  // each point: its place, the direction across (to the right), how far along, the edges
  std::vector<V3> dirs;
  for (size_t i = 0; i + 1 < n; i++) {
    const double dx = pts[i + 1][0] - pts[i][0];
    const double dz = pts[i + 1][2] - pts[i][2];
    const double l = std::hypot(dx, dz);
    dirs.push_back({dx / l, dz / l, l});
  }
  std::vector<V3> L;
  std::vector<V3> R;
  std::vector<V3> right;
  std::vector<double> along;
  double s = 0;
  for (size_t i = 0; i < n; i++) {
    const V3& a = dirs[i > 0 ? i - 1 : 0];
    const V3& b = dirs[std::min(n - 2, i)];
    double tx = a[0] + b[0];
    double tz = a[1] + b[1];
    double tl = std::hypot(tx, tz);
    if (tl == 0) tl = 1;
    tx /= tl;
    tz /= tl;
    // the mitre: wider where the line bends, so that the edges stay parallel
    const double miter = 1 / std::max(0.5, tx * b[0] + tz * b[1]);
    const double rx = -tz * miter;
    const double rz = tx * miter;
    const auto [px, py, pz] = pts[i];
    right.push_back({-tz, 0, tx});
    L.push_back({px - ox - rx * hw, py - oy, pz - oz - rz * hw});
    R.push_back({px - ox + rx * hw, py - oy, pz - oz + rz * hw});
    along.push_back(s);
    if (i + 1 < n) s += dirs[i][2];
  }
  std::vector<float> pos;
  std::vector<float> nor;
  std::vector<float> pf;
  std::vector<float> side;
  const auto vert = [&](const V3& p, double y, double nx, double ny, double nz, double u, double v, double k) {
    for (const double x : {p[0], y, p[2]}) pos.push_back(static_cast<float>(x));
    for (const double x : {nx, ny, nz}) nor.push_back(static_cast<float>(x));
    pf.push_back(static_cast<float>(u));
    pf.push_back(static_cast<float>(v));
    side.push_back(static_cast<float>(k));
  };
  const double deep = height + 0.15;
  // across the top: distance from the edge at the track
  const double vL = edgeSide > 0 ? width : 0;
  const double vR = edgeSide > 0 ? 0 : width;
  const auto top = [height](const V3& p) { return p[1] + height; };
  const auto bot = [](const V3& p) { return p[1] - 0.15; };
  for (size_t i = 0; i + 1 < n; i++) {
    const size_t j = i + 1;
    // the top
    vert(L[i], top(L[i]), 0, 1, 0, along[i], vL, 0);
    vert(R[i], top(R[i]), 0, 1, 0, along[i], vR, 0);
    vert(R[j], top(R[j]), 0, 1, 0, along[j], vR, 0);
    vert(L[i], top(L[i]), 0, 1, 0, along[i], vL, 0);
    vert(R[j], top(R[j]), 0, 1, 0, along[j], vR, 0);
    vert(L[j], top(L[j]), 0, 1, 0, along[j], vL, 0);
    // the right side, facing right
    const double ax = right[i][0];
    const double az = right[i][2];
    const double bx = right[j][0];
    const double bz = right[j][2];
    vert(R[i], bot(R[i]), ax, 0, az, along[i], deep, 1);
    vert(R[j], bot(R[j]), bx, 0, bz, along[j], deep, 1);
    vert(R[j], top(R[j]), bx, 0, bz, along[j], 0, 1);
    vert(R[i], bot(R[i]), ax, 0, az, along[i], deep, 1);
    vert(R[j], top(R[j]), bx, 0, bz, along[j], 0, 1);
    vert(R[i], top(R[i]), ax, 0, az, along[i], 0, 1);
    // the left side, facing left
    vert(L[i], bot(L[i]), -ax, 0, -az, along[i], deep, 1);
    vert(L[j], top(L[j]), -bx, 0, -bz, along[j], 0, 1);
    vert(L[j], bot(L[j]), -bx, 0, -bz, along[j], deep, 1);
    vert(L[i], bot(L[i]), -ax, 0, -az, along[i], deep, 1);
    vert(L[i], top(L[i]), -ax, 0, -az, along[i], 0, 1);
    vert(L[j], top(L[j]), -bx, 0, -bz, along[j], 0, 1);
  }
  // the two ends
  for (const auto& [i, out] : std::vector<std::pair<size_t, int>>{{0, -1}, {n - 1, 1}}) {
    const V3& d = dirs[std::min(n - 2, i)];
    const double nx = d[0] * out;
    const double nz = d[1] * out;
    const double lb = L[i][1] - 0.15;
    const double rb = R[i][1] - 0.15;
    const double lt = L[i][1] + height;
    const double rt = R[i][1] + height;
    struct Q {
      const V3* p;
      double y, u, v;
    };
    const std::array<Q, 6> quad =
        out < 0 ? std::array<Q, 6>{{{&L[i], lb, 0, deep}, {&R[i], rb, width, deep}, {&R[i], rt, width, 0}, {&L[i], lb, 0, deep}, {&R[i], rt, width, 0}, {&L[i], lt, 0, 0}}}
                : std::array<Q, 6>{{{&L[i], lb, 0, deep}, {&R[i], rt, width, 0}, {&R[i], rb, width, deep}, {&L[i], lb, 0, deep}, {&L[i], lt, 0, 0}, {&R[i], rt, width, 0}}};
    for (const Q& q : quad) vert(*q.p, q.y, nx, 0, nz, q.u, q.v, 1);
  }
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("normal", attr(std::move(nor), 3));
  g->setAttribute("aPf", attr(std::move(pf), 2));
  g->setAttribute("aSide", attr(std::move(side), 1));
  g->computeBoundingSphere();
  mesh->position.set(ox, oy, oz);
  return mesh;
}

DepartureBoard::DepartureBoard(bool pole, BoardSize size_, bool awake) : size(size_) {
  group->name = size == BoardSize::Board ? "departure board" : "small departure display";
  group->userData["dynamic"] = 1;
  const std::weak_ptr<bool> alive = alive_;
  onRelease(*group, [this, alive] {
    if (!alive.expired()) dispose();
  });
  group->add(meshOf(sharedGeometry(std::string("departure-post:") + (pole ? "true" : "false") + ":" + (size == BoardSize::Board ? "board" : "small"),
                                   [pole, s = size] { return departurePost(pole, s); }),
                    PAINT()));
  screen = meshOf(sharedGeometry(std::string("departure-screens:") + (size == BoardSize::Board ? "board" : "small"), [s = size] { return departureScreens(s); }),
                  DARK_SCREEN(), false, false);
  group->add(screen);
  if (awake) wake(true);
}

DepartureBoard::~DepartureBoard() {
  // (its release goes with it: nothing is left in the table of releases)
  takeRelease(*group);
}

void DepartureBoard::wake(bool on) {
  if (on == this->awake()) return;
  if (on) {
    const BoardDims& D = BOARD_DIMS(size);
    canvas = Canvas(D.cw, D.ch);
    ctx = canvas.getContext2D();
    texture = pageTexture(canvas);
    material = basic({.map = texture, .toneMapped = false});
    screen->material = material;
    shown = std::string(1, '\0');
    set(rows, clock);
    return;
  }
  screen->material = DARK_SCREEN();
  canvas = Canvas();
  ctx = Ctx2D();
  texture = nullptr;
  material = nullptr;
}

void DepartureBoard::set(const std::vector<DepartureRow>& rows_, const std::string& clock_) {
  rows = rows_;
  clock = clock_;
  if (!awake()) return;
  const size_t n = static_cast<size_t>(BOARD_DIMS(size).rows);
  std::string key = size == BoardSize::Board ? clock : "";
  const std::vector<DepartureRow> first(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(std::min(n, rows.size())));
  for (const DepartureRow& r : first) key += "\n" + r.line + "\t" + r.destination + "\t" + (r.text ? *r.text : jsStr(r.minutes)) + "\t" + std::to_string(r.late);
  if (key == shown) return;
  shown = key;
  draw(first, clock);
}

void DepartureBoard::dispose() { wake(false); }

void DepartureBoard::draw(const std::vector<DepartureRow>& list, const std::string& clockText) {
  const Ctx2D& c = ctx;
  if (!c || !canvas || !texture) return;
  const double W = canvas.width();
  const double H = canvas.height();
  const bool big = size == BoardSize::Board;
  c.fillStyle("#050505");
  c.fillRect(0, 0, W, H);
  const char* const amber = "#ffb02e";
  c.fillStyle(amber);
  c.textBaseline("middle");
  if (big) {
    c.font(std::string("bold 30px ") + FONT);
    c.textAlign("right");
    c.fillText(clockText, W - 14, 26);
  }
  // (columns: the line, where it goes, the minutes)
  const std::array<double, 7> cols = big ? std::array<double, 7>{76, 46, 34, 14, 70, 96, 120} : std::array<double, 7>{34, 60, 36, 10, 62, 80, 92};
  const auto [first, step, sz, edge, lineW, destX, minW] = cols;
  for (size_t i = 0; i < list.size(); i++) {
    const DepartureRow& r = list[i];
    const double y = first + static_cast<double>(i) * step;
    c.fillStyle(amber);
    c.textAlign("left");
    c.font("bold " + jsStr(sz) + "px " + FONT);
    c.fillText(r.line, edge, y, lineW);
    const std::string minutes = !r.text ? (r.minutes <= 0 ? std::string("sofort") : jsStr(jsRound(r.minutes)) + " min") : *r.text;
    c.textAlign("right");
    c.fillText(minutes, W - edge, y, minW);
    // [2.2.3 issue #6 item 1] a late one: how late, between where it goes and the minutes (as the boards in Kassel do)
    const double lateW = r.late > 0 ? sz * 1.7 : 0;
    if (r.late > 0) {
      c.font("bold " + jsStr(jsRound(sz * 0.72)) + "px " + FONT);
      c.fillText("+" + std::to_string(r.late), W - edge - minW - 4, y, lateW);
      c.font("bold " + jsStr(sz) + "px " + FONT);
    }
    c.textAlign("left");
    c.fillText(r.destination, destX, y, W - destX - minW - lateW - 2 * edge - 2);
  }
  // the grid of the light-emitting diodes
  c.fillStyle("rgba(0, 0, 0, 0.55)");
  for (double x = 0; x < W; x += 3) c.fillRect(x, 0, 1, H);
  for (double y = 0; y < H; y += 3) c.fillRect(0, y, W, 1);
  texture->needsUpdate();
}

}  // namespace fs
