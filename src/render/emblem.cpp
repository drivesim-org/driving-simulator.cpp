// SPDX-License-Identifier: AGPL-3.0-only
#include "render/emblem.h"

#include "render/partmount.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "core/geom.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#include "platform/canvas.h"
#include "render/car.h"
#include "render/expvehicle.h"
#include "render/skinmat.h"

namespace fs {

namespace {

constexpr size_t MAX_CUSTOM_2D_BYTES = 12u * 1024u * 1024u;
constexpr size_t MAX_CUSTOM_3D_BYTES = 20u * 1024u * 1024u;
constexpr size_t DECIMATE_3D_THRESHOLD = 60000u;
constexpr size_t HARD_MAX_3D_TRIANGLES = 500000u;
constexpr size_t HARD_MAX_3D_VERTICES = 600000u;

std::string toLowerCopy(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool containsAny(const std::string& lo, std::initializer_list<const char*> keys) {
  for (const char* k : keys)
    if (lo.find(k) != std::string::npos) return true;
  return false;
}

bool isFiniteVec(const Vector3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// -----------------------------------------------------------------------------
// Shared in-memory cache for uploaded custom 2D & 3D emblem blobs
// -----------------------------------------------------------------------------

struct EmblemCache {
  std::mutex mu;
  Bytes img2d;
  std::string mime2d;
  Bytes model3d;
  std::atomic<uint64_t> ver{1};
  bool loadedFromBlobs = false;
};

EmblemCache& cache() {
  static auto* c = new EmblemCache();
  return *c;
}

// -----------------------------------------------------------------------------
// Finish PBR materials & procedural brand emblem Canvas2D textures
// -----------------------------------------------------------------------------

MaterialPtr makePbrFinish(const std::string& finish, int bodyHex, const TexturePtr& map = nullptr, Side side = Side::Front) {
  int hex = 0xf0f4f8;
  double rough = 0.08;
  double metal = 0.96;
  if (finish == "matte_black") {
    hex = 0x16181c;
    rough = 0.86;
    metal = 0.08;
  } else if (finish == "gloss_black") {
    hex = 0x0d1014;
    rough = 0.09;
    metal = 0.24;
  } else if (finish == "gold") {
    hex = 0xe2b842;
    rough = 0.14;
    metal = 0.94;
  } else if (finish == "body_color") {
    hex = bodyHex >= 0 ? (bodyHex & 0xffffff) : 0x1b3252;
    rough = 0.15;
    metal = 0.16;
  }
  MaterialParams mp;
  mp.color = Color(map ? 0xffffff : hex);
  mp.map = map;
  mp.side = side;
  return skinmat::make(mp, [rough, metal] {
    skinmat::Maps m;
    m.roughness = rough;
    m.metallic = metal;
    m.allowNoMap = true;
    return m;
  });
}

MaterialPtr makeEnamelMat(const TexturePtr& map, double rough = 0.14, double metal = 0.08) {
  MaterialParams mp;
  mp.color = Color(0xffffff);
  mp.map = map;
  mp.side = Side::Front;
  return skinmat::make(mp, [rough, metal] {
    skinmat::Maps m;
    m.roughness = rough;
    m.metallic = metal;
    m.allowNoMap = true;
    return m;
  });
}

/** Crisp 256x256 BMW-style blue/white 4-quadrant enamel roundel texture. */
TexturePtr bmwRoundelTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 256;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();
  const double c = S * 0.5;
  g.fillStyle("#0e1217");
  g.fillRect(0, 0, S, S);
  // Outer glossy black ring
  g.fillStyle("#0d1016");
  g.beginPath();
  g.arc(c, c, 124, 0, PI * 2.0);
  g.fill();
  // Inner chrome separator ring
  g.strokeStyle("#dce4ee");
  g.lineWidth(6);
  g.beginPath();
  g.arc(c, c, 84, 0, PI * 2.0);
  g.stroke();
  // 4 quadrants: top-left & bottom-right Bavarian blue, top-right & bottom-left pearl white
  const auto quad = [&](double a0, double a1, const char* col) {
    g.fillStyle(col);
    g.beginPath();
    g.moveTo(c, c);
    g.arc(c, c, 80, a0, a1);
    g.closePath();
    g.fill();
  };
  quad(PI, PI * 1.5, "#0066b1");
  quad(PI * 1.5, PI * 2.0, "#f5f8fc");
  quad(0.0, PI * 0.5, "#0066b1");
  quad(PI * 0.5, PI, "#f5f8fc");
  // Crisp metallic crosshairs
  g.strokeStyle("#d8e0ea");
  g.lineWidth(4.5);
  g.beginPath();
  g.moveTo(c - 82, c);
  g.lineTo(c + 82, c);
  g.moveTo(c, c - 82);
  g.lineTo(c, c + 82);
  g.stroke();
  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->anisotropy = 8;
  return tex;
}

/** Crisp 256x256 sculpted gold/crimson/obsidian heraldic crest texture (Porsche-inspired). */
TexturePtr porscheCrestTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 256;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();
  // Rich brushed heraldic gold base
  g.fillStyle("#cfa33a");
  g.fillRect(0, 0, S, S);
  // Top-left & bottom-right gold quadrants with black horizontal heraldic bars
  g.fillStyle("#18191d");
  for (int i = 0; i < 3; i++) {
    g.fillRect(16, 46 + i * 24, 108, 10);
    g.fillRect(132, 140 + i * 24, 108, 10);
  }
  // Top-right & bottom-left crimson/black alternating heraldic stripes
  for (int i = 0; i < 4; i++) {
    g.fillStyle((i % 2 == 0) ? "#b81d24" : "#18191d");
    g.fillRect(132, 40 + i * 21, 108, 21);
    g.fillRect(16, 134 + i * 21, 108, 21);
  }
  // Central gold inescutcheon shield highlight
  g.fillStyle("#e5be54");
  g.strokeStyle("#221b0c");
  g.lineWidth(4);
  g.fillRect(98, 96, 60, 68);
  g.strokeRect(98, 96, 60, 68);
  // Stylized dark rearing silhouette inside central shield
  g.fillStyle("#161618");
  g.beginPath();
  g.arc(128, 122, 13, 0, PI * 2.0);
  g.fill();
  g.fillRect(120, 128, 16, 22);
  // Gold crest cross & upper header bar
  g.fillStyle("#d9b044");
  g.fillRect(0, 0, S, 36);
  g.strokeStyle("#1b160c");
  g.lineWidth(5);
  g.beginPath();
  g.moveTo(0, 36);
  g.lineTo(S, 36);
  g.moveTo(128, 36);
  g.lineTo(128, S);
  g.moveTo(0, 130);
  g.lineTo(S, 130);
  g.stroke();
  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->anisotropy = 8;
  return tex;
}

/** High-contrast 256x256 DriveSim.org cobalt-blue & crimson steering-wheel emblem texture. */
TexturePtr drivesimBadgeTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 256;
  Canvas cv(S, S);
  Ctx2D g = cv.getContext2D();
  const double c = S * 0.5;
  // Deep cobalt automotive enamel disc
  g.fillStyle("#0e2544");
  g.fillRect(0, 0, S, S);
  g.fillStyle("#14396b");
  g.beginPath();
  g.arc(c, c, 118, 0, PI * 2.0);
  g.fill();
  // Accent crimson lower horizon arc
  g.strokeStyle("#d8222a");
  g.lineWidth(12);
  g.beginPath();
  g.arc(c, c, 98, PI * 0.14, PI * 0.86);
  g.stroke();
  // Crisp white/silver steering-wheel emblem icon
  g.strokeStyle("#f2f6fb");
  g.lineWidth(14);
  g.beginPath();
  g.arc(c, c - 6, 56, 0, PI * 2.0);
  g.stroke();
  g.lineWidth(11);
  g.beginPath();
  g.moveTo(c - 52, c - 10);
  g.lineTo(c + 52, c - 10);
  g.moveTo(c, c - 6);
  g.lineTo(c, c + 48);
  g.stroke();
  g.fillStyle("#d8222a");
  g.beginPath();
  g.arc(c, c - 6, 15, 0, PI * 2.0);
  g.fill();
  g.strokeStyle("#ffffff");
  g.lineWidth(3);
  g.stroke();
  // Bold DriveSim.org lettering along bottom arc
  g.fillStyle("#ffffff");
  g.font("800 22px system-ui, sans-serif");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillText("DriveSim.org", c, c + 78);
  tex = canvasTexture(cv);
  tex->srgb = true;
  tex->anisotropy = 8;
  return tex;
}

/** Async-decoded TexturePtr for arbitrary PNG/JPG/WebP/SVG bytes (compatible with Web & Native). */
Task<void> decodeIntoTexture(TexturePtr tex, Bytes bytes, std::string mime) {
  fs::Image img = co_await decodeImage(std::move(bytes), mime.empty() ? "image/png" : mime);
  if (!img) co_return;
  if (tex->ownsImage && tex->image > 0) {
    fs::Image old;
    old.handle = tex->image;
    freeImage(old);
  }
  tex->image = img.handle;
  tex->ownsImage = true;
  tex->releaseSourceAfterUpload = true;
  tex->width = img.width;
  tex->height = img.height;
  tex->needsUpdate();
}

/** Parse width/height aspect from SVG text or binary PNG/JPG/WebP headers. */
bool probeImageAspect(const Bytes& bytes, const std::string& mime, double& outAspect) {
  outAspect = 1.0;
  if (bytes.empty()) return false;
  int w = 0, h = 0;
  if (gltf::imageSize(bytes, w, h) && w > 0 && h > 0) {
    outAspect = std::clamp(static_cast<double>(w) / static_cast<double>(h), 0.35, 3.0);
    return true;
  }
  if (mime == "image/svg+xml" || (bytes.size() >= 4 && std::string_view(reinterpret_cast<const char*>(bytes.data()), std::min<size_t>(bytes.size(), 256)).find("<svg") != std::string_view::npos)) {
    const std::string head(reinterpret_cast<const char*>(bytes.data()), std::min<size_t>(bytes.size(), 1024));
    const size_t vb = head.find("viewBox");
    if (vb != std::string::npos) {
      const size_t q0 = head.find_first_of("\"'", vb);
      const size_t q1 = q0 != std::string::npos ? head.find_first_of("\"'", q0 + 1) : std::string::npos;
      if (q0 != std::string::npos && q1 != std::string::npos && q1 > q0 + 1) {
        double vx = 0, vy = 0, vw = 0, vh = 0;
        const std::string sub = head.substr(q0 + 1, q1 - q0 - 1);
        if (std::sscanf(sub.c_str(), "%lf %lf %lf %lf", &vx, &vy, &vw, &vh) == 4 && vw > 0 && vh > 0) {
          outAspect = std::clamp(vw / vh, 0.35, 3.0);
          return true;
        }
      }
    }
    return true;
  }
  return false;
}

/** Chamfered rounded-rectangle 2D shape centered at origin. */
Shape makeRoundedRectShape(double w, double h, double r) {
  const double hw = w * 0.5;
  const double hh = h * 0.5;
  const double cr = std::min({r, hw * 0.45, hh * 0.45});
  Shape s;
  s.moveTo(-hw + cr, -hh);
  s.lineTo(hw - cr, -hh);
  s.absarc(hw - cr, -hh + cr, cr, -PI * 0.5, 0.0, false);
  s.lineTo(hw, hh - cr);
  s.absarc(hw - cr, hh - cr, cr, 0.0, PI * 0.5, false);
  s.lineTo(-hw + cr, hh);
  s.absarc(-hw + cr, hh - cr, cr, PI * 0.5, PI, false);
  s.lineTo(-hw, -hh + cr);
  s.absarc(-hw + cr, -hh + cr, cr, PI, PI * 1.5, false);
  s.closePath();
  return s;
}

/** Build a circular beveled medallion base facing +Z with `faceTex` mapped cleanly onto the front face. */
void appendCircularMedallion(Group& dst, double radius, double depthM, const MaterialPtr& bezelMat, const TexturePtr& faceTex) {
  // Backplate cylinder along Z
  GeometryPtr backGeo = cylinderGeometry(radius * 0.96, radius * 1.00, depthM, 36);
  backGeo->rotateX(PI * 0.5);
  auto back = make<Mesh>(backGeo, bezelMat);
  back->position.z = depthM * 0.5;
  back->castShadow = true;

  // Beveled metallic rim torus
  const double tubeR = std::max(0.0025, radius * 0.085);
  GeometryPtr rimGeo = torusGeometry(radius - tubeR * 0.55, tubeR, 12, 36);
  auto rim = make<Mesh>(rimGeo, bezelMat);
  rim->position.z = depthM;
  rim->castShadow = true;

  // Front enamel/image disc (UVs already circular [0..1] on circleGeometry!)
  GeometryPtr faceGeo = circleGeometry(radius * 0.89, 36);
  MaterialPtr faceMat = makeEnamelMat(faceTex, 0.16, 0.06);
  auto face = make<Mesh>(faceGeo, faceMat);
  face->position.z = depthM + 0.0012;

  dst.add(back, rim, face);
}

/** Build a rounded-rectangle beveled medallion for non-square 2D custom images. */
void appendRectMedallion(Group& dst, double width, double height, double depthM, const MaterialPtr& bezelMat, const TexturePtr& faceTex) {
  const double cr = std::min(width, height) * 0.16;
  Shape sh = makeRoundedRectShape(width, height, cr);
  GeometryPtr plateGeo = extrudeGeometry(sh, {.depth = depthM, .bevelEnabled = true, .bevelThickness = 0.0022, .bevelSize = 0.0022, .bevelSegments = 2});
  auto plate = make<Mesh>(plateGeo, bezelMat);
  plate->castShadow = true;

  GeometryPtr faceGeo = planeGeometry(width * 0.88, height * 0.88);
  MaterialPtr faceMat = makeEnamelMat(faceTex, 0.16, 0.06);
  auto face = make<Mesh>(faceGeo, faceMat);
  face->position.z = depthM + 0.0028;

  dst.add(plate, face);
}

// -----------------------------------------------------------------------------
// Procedural 3D Brand Presets (centered at (0,0,0), facing +Z)
// -----------------------------------------------------------------------------

void buildAudiRings(Group& dst, double R, double depthM, const MaterialPtr& mat) {
  // 4 interlocked metallic tori spanning horizontally
  const double ringR = R * 0.44;
  const double tubeR = std::max(0.0022, ringR * 0.165);
  const double spacing = ringR * 1.44;
  GeometryPtr ringGeo = torusGeometry(ringR, tubeR, 14, 28);
  for (int i = 0; i < 4; i++) {
    const double x = (static_cast<double>(i) - 1.5) * spacing;
    auto m = make<Mesh>(ringGeo, mat);
    m->position.set(x, 0.0, depthM * 0.55 + ((i & 1) ? 0.0006 : 0.0));
    m->scale.z = std::clamp(depthM / 0.010, 0.5, 2.5);
    m->castShadow = true;
    dst.add(m);
  }
}

void buildBmwRoundel(Group& dst, double R, double depthM, const MaterialPtr& bezelMat) {
  appendCircularMedallion(dst, R, depthM, bezelMat, bmwRoundelTexture());
}

void buildMercedesStar(Group& dst, double R, double depthM, const MaterialPtr& mat) {
  const double tubeR = std::max(0.0024, R * 0.088);
  auto ring = make<Mesh>(torusGeometry(R - tubeR * 0.5, tubeR, 14, 36), mat);
  ring->position.z = depthM * 0.55;
  ring->castShadow = true;
  dst.add(ring);

  // Sculpted 3-pointed beveled star meeting at a proud raised central apex
  const double tipR = R * 0.90;
  const double baseW = R * 0.145;
  const double apexZ = depthM * 1.15;
  const double rimZ = depthM * 0.30;
  std::vector<float> pos;
  std::vector<uint32_t> idx;
  const auto pushTri = [&](const Vector3& a, const Vector3& b, const Vector3& c) {
    const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
    pos.insert(pos.end(), {static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z),
                           static_cast<float>(b.x), static_cast<float>(b.y), static_cast<float>(b.z),
                           static_cast<float>(c.x), static_cast<float>(c.y), static_cast<float>(c.z)});
    idx.insert(idx.end(), {base, base + 1, base + 2});
  };
  const Vector3 apex(0.0, 0.0, apexZ);
  const Vector3 backCenter(0.0, 0.0, 0.0);
  for (int i = 0; i < 3; i++) {
    const double a = PI * 0.5 + static_cast<double>(i) * (2.0 * PI / 3.0);
    const double aL = a + PI / 3.0;
    const double aR = a - PI / 3.0;
    const Vector3 tip(std::cos(a) * tipR, std::sin(a) * tipR, rimZ);
    const Vector3 left(std::cos(aL) * baseW, std::sin(aL) * baseW, rimZ);
    const Vector3 right(std::cos(aR) * baseW, std::sin(aR) * baseW, rimZ);
    // Two proud beveled upper facets per blade + underside cap
    pushTri(apex, right, tip);
    pushTri(apex, tip, left);
    pushTri(backCenter, tip, right);
    pushTri(backCenter, left, tip);
  }
  auto starGeo = make<BufferGeometry>();
  starGeo->setAttribute("position", attr(std::move(pos), 3));
  starGeo->setIndex(idx);
  starGeo->computeVertexNormals();
  starGeo->computeBoundingSphere();
  auto star = make<Mesh>(starGeo, mat);
  star->castShadow = true;
  dst.add(star);
}

void buildOpelBlitz(Group& dst, double R, double depthM, const MaterialPtr& mat) {
  const double tubeR = std::max(0.0024, R * 0.088);
  auto ring = make<Mesh>(torusGeometry(R - tubeR * 0.5, tubeR, 14, 36), mat);
  ring->position.z = depthM * 0.52;
  ring->castShadow = true;
  dst.add(ring);

  // Diagonal 3D lightning bolt piercing cleanly across the chrome circle
  Shape bolt;
  bolt.moveTo(-R * 1.18, -R * 0.14);
  bolt.lineTo(R * 0.08, R * 0.24);
  bolt.lineTo(-R * 0.04, R * 0.02);
  bolt.lineTo(R * 1.18, R * 0.14);
  bolt.lineTo(-R * 0.08, -R * 0.24);
  bolt.lineTo(R * 0.04, -R * 0.02);
  bolt.closePath();
  GeometryPtr boltGeo = extrudeGeometry(bolt, {.depth = depthM * 0.85, .bevelEnabled = true, .bevelThickness = 0.0018, .bevelSize = 0.0018, .bevelSegments = 2});
  auto blitz = make<Mesh>(boltGeo, mat);
  blitz->position.z = depthM * 0.22;
  blitz->castShadow = true;
  dst.add(blitz);
}

void buildPorscheCrest(Group& dst, double R, double depthM, const MaterialPtr& bezelMat) {
  // Sculpted heraldic crest shield silhouette
  const double w = R * 1.56;
  const double h = R * 1.92;
  const double hw = w * 0.5;
  const double hh = h * 0.5;
  Shape crest;
  crest.moveTo(-hw * 0.94, hh);
  crest.lineTo(hw * 0.94, hh);
  crest.lineTo(hw, hh * 0.72);
  crest.lineTo(hw * 0.92, -hh * 0.08);
  crest.lineTo(hw * 0.56, -hh * 0.66);
  crest.lineTo(0.0, -hh);
  crest.lineTo(-hw * 0.56, -hh * 0.66);
  crest.lineTo(-hw * 0.92, -hh * 0.08);
  crest.lineTo(-hw, hh * 0.72);
  crest.closePath();

  MaterialPtr goldMat = makePbrFinish("gold", 0xe2b842);
  GeometryPtr bodyGeo = extrudeGeometry(crest, {.depth = depthM, .bevelEnabled = true, .bevelThickness = 0.0024, .bevelSize = 0.0024, .bevelSegments = 2});
  auto shield = make<Mesh>(bodyGeo, bezelMat ? bezelMat : goldMat);
  shield->castShadow = true;

  // Front heraldic enamel face mapped cleanly inside the shield
  Shape inner;
  inner.moveTo(-hw * 0.82, hh * 0.88);
  inner.lineTo(hw * 0.82, hh * 0.88);
  inner.lineTo(hw * 0.86, hh * 0.64);
  inner.lineTo(hw * 0.78, -hh * 0.06);
  inner.lineTo(hw * 0.46, -hh * 0.56);
  inner.lineTo(0.0, -hh * 0.86);
  inner.lineTo(-hw * 0.46, -hh * 0.56);
  inner.lineTo(-hw * 0.78, -hh * 0.06);
  inner.lineTo(-hw * 0.86, hh * 0.64);
  inner.closePath();
  GeometryPtr faceGeo = extrudeGeometry(inner, {.depth = 0.0012, .bevelEnabled = false});
  // Normalize front-face UVs into [0..1]
  if (AttrPtr uv = faceGeo->getAttribute("uv")) {
    for (size_t i = 0; i + 1 < uv->f32.size(); i += 2) {
      uv->f32[i] = static_cast<float>(std::clamp((uv->f32[i] + hw) / std::max(1e-4, w), 0.0, 1.0));
      uv->f32[i + 1] = static_cast<float>(std::clamp((uv->f32[i + 1] + hh) / std::max(1e-4, h), 0.0, 1.0));
    }
    uv->needsUpdate();
  }
  auto enamel = make<Mesh>(faceGeo, makeEnamelMat(porscheCrestTexture(), 0.16, 0.20));
  enamel->position.z = depthM + 0.0022;
  dst.add(shield, enamel);
}

void buildSkodaArrow(Group& dst, double R, double depthM, const MaterialPtr& mat) {
  const double tubeR = std::max(0.0024, R * 0.088);
  auto ring = make<Mesh>(torusGeometry(R - tubeR * 0.5, tubeR, 14, 36), mat);
  ring->position.z = depthM * 0.55;
  ring->castShadow = true;

  // Gloss dark recessed backplate for contrast
  GeometryPtr backGeo = cylinderGeometry(R * 0.90, R * 0.90, depthM * 0.55, 32);
  backGeo->rotateX(PI * 0.5);
  auto back = make<Mesh>(backGeo, makePbrFinish("gloss_black", 0x0d1014));
  back->position.z = depthM * 0.28;

  // Stylized winged arrow silhouette pointing left-to-right (classic crest geometry)
  Shape arrow;
  arrow.moveTo(-R * 0.68, -R * 0.08);
  arrow.lineTo(R * 0.10, R * 0.44);
  arrow.lineTo(R * 0.58, R * 0.48);
  arrow.lineTo(R * 0.28, R * 0.16);
  arrow.lineTo(R * 0.66, R * 0.16);
  arrow.lineTo(R * 0.22, -R * 0.06);
  arrow.lineTo(R * 0.56, -R * 0.12);
  arrow.lineTo(R * 0.08, -R * 0.34);
  arrow.lineTo(-R * 0.34, -R * 0.22);
  arrow.closePath();
  GeometryPtr arrowGeo = extrudeGeometry(arrow, {.depth = depthM * 0.65, .bevelEnabled = true, .bevelThickness = 0.0015, .bevelSize = 0.0015, .bevelSegments = 2});
  auto wing = make<Mesh>(arrowGeo, mat);
  wing->position.z = depthM * 0.48;
  wing->castShadow = true;

  // Signature small round eye eyelet
  auto eye = make<Mesh>(torusGeometry(R * 0.10, R * 0.032, 8, 18), mat);
  eye->position.set(-R * 0.10, -R * 0.04, depthM * 1.15);

  dst.add(back, ring, wing, eye);
}

void buildDriveSimEmblem(Group& dst, double R, double depthM, const MaterialPtr& bezelMat) {
  appendCircularMedallion(dst, R, depthM, bezelMat, drivesimBadgeTexture());
  // Subtle 3D metallic mini steering-wheel relief atop the enamel face
  auto hub = make<Mesh>(torusGeometry(R * 0.38, std::max(0.0018, R * 0.055), 10, 28), bezelMat);
  hub->position.set(0.0, R * 0.05, depthM + 0.0026);
  dst.add(hub);
}

// -----------------------------------------------------------------------------
// Badge node detection & fallback anchor probing on vehicles
// -----------------------------------------------------------------------------

bool isExteriorBadgeName(const std::string& lo) {
  if (!containsAny(lo, {"trunk_vw", "front_vw", "grille_vw", "vw_emblem", "vw_badge", "emblem", "badge", "logo"})) return false;
  if (containsAny(lo, {"steering", "wheel", "hub", "rim", "caliper", "cap", "interior", "dash", "cockpit", "cluster", "decal", "drivesim"})) return false;
  return true;
}

struct BadgeAnchor {
  bool valid = false;
  Vector3 pos;  // holder-local position
  double radius = emblem::BASE_EMBLEM_RADIUS;
  std::shared_ptr<Group> attachParent;  // e.g. Trunk_Lid_Pivot if rear badge sits on trunk lid
};

bool computeMeshBoundsIn(const Mesh& mesh, const Matrix4& invRef, Vector3& outMin, Vector3& outMax) {
  if (!mesh.geometry) return false;
  const AttrPtr pos = mesh.geometry->position();
  if (!pos || pos->count() == 0) return false;
  Matrix4 rel;
  rel.multiplyMatrices(invRef, mesh.matrixWorld);
  outMin.set(1e9, 1e9, 1e9);
  outMax.set(-1e9, -1e9, -1e9);
  bool any = false;
  for (size_t i = 0; i < pos->count(); i++) {
    Vector3 v(pos->getX(i), pos->getY(i), pos->getZ(i));
    v.applyMatrix4(rel);
    if (!isFiniteVec(v)) continue;
    outMin.x = std::min(outMin.x, v.x);
    outMin.y = std::min(outMin.y, v.y);
    outMin.z = std::min(outMin.z, v.z);
    outMax.x = std::max(outMax.x, v.x);
    outMax.y = std::max(outMax.y, v.y);
    outMax.z = std::max(outMax.z, v.z);
    any = true;
  }
  return any;
}

}  // namespace

// -----------------------------------------------------------------------------
// emblem namespace persistent blob cache
// -----------------------------------------------------------------------------

namespace emblem {

uint64_t assetVersion() { return cache().ver.load(std::memory_order_relaxed); }

std::string detectImageMime(const Bytes& bytes, const std::string& filename) {
  const std::string sniff = gltf::imageMime(bytes);
  if (!sniff.empty()) return sniff;
  if (!bytes.empty()) {
    const std::string_view head(reinterpret_cast<const char*>(bytes.data()), std::min<size_t>(bytes.size(), 256));
    if (head.find("<svg") != std::string_view::npos || head.find("<?xml") != std::string_view::npos) {
      return "image/svg+xml";
    }
  }
  const std::string lo = toLowerCopy(filename);
  if (lo.size() >= 4 && lo.compare(lo.size() - 4, 4, ".svg") == 0) return "image/svg+xml";
  if (lo.size() >= 4 && lo.compare(lo.size() - 4, 4, ".png") == 0) return "image/png";
  if ((lo.size() >= 4 && lo.compare(lo.size() - 4, 4, ".jpg") == 0) ||
      (lo.size() >= 5 && lo.compare(lo.size() - 5, 5, ".jpeg") == 0))
    return "image/jpeg";
  if (lo.size() >= 5 && lo.compare(lo.size() - 5, 5, ".webp") == 0) return "image/webp";
  return "";
}

bool setCustom2dMemory(Bytes bytes, std::string mime, std::string* why) {
  if (bytes.empty()) {
    if (why) *why = "Empty image file.";
    return false;
  }
  if (bytes.size() > MAX_CUSTOM_2D_BYTES) {
    if (why) *why = "Image exceeds 12 MB safety limit.";
    return false;
  }
  const std::string resolved = !mime.empty() ? mime : detectImageMime(bytes);
  double aspect = 1.0;
  if (resolved.empty() || !probeImageAspect(bytes, resolved, aspect)) {
    if (why) *why = "Unsupported or invalid image (expected PNG, JPG, WebP, or SVG).";
    return false;
  }
  {
    std::lock_guard<std::mutex> lk(cache().mu);
    cache().img2d = std::move(bytes);
    cache().mime2d = resolved;
  }
  cache().ver.fetch_add(1, std::memory_order_relaxed);
  return true;
}

bool setCustom3dMemory(Bytes bytes, std::string* why) {
  EmblemTuning probeTuning;
  probeTuning.preset = "custom_3d";
  if (!buildCustom3dEmblem(bytes, probeTuning, 0x1b3252, BASE_EMBLEM_RADIUS, why)) {
    return false;
  }
  {
    std::lock_guard<std::mutex> lk(cache().mu);
    cache().model3d = std::move(bytes);
  }
  cache().ver.fetch_add(1, std::memory_order_relaxed);
  return true;
}

Task<bool> saveCustom2d(Bytes bytes, std::string mime, std::string* why) {
  const std::string resolved = !mime.empty() ? mime : detectImageMime(bytes);
  if (!setCustom2dMemory(bytes, resolved, why)) co_return false;
  const bool stored = co_await plat::blobs().put(EMBLEM_BLOB_2D, std::move(bytes));
  if (!stored && why) *why = "Could not persist 2D emblem in browser/device storage.";
  co_return true;
}

Task<bool> saveCustom3d(Bytes bytes, std::string* why) {
  if (!setCustom3dMemory(bytes, why)) co_return false;
  const bool stored = co_await plat::blobs().put(EMBLEM_BLOB_3D, std::move(bytes));
  if (!stored && why) *why = "Could not persist 3D emblem in browser/device storage.";
  co_return true;
}

Task<void> loadStoredBlobs() {
  {
    std::lock_guard<std::mutex> lk(cache().mu);
    if (cache().loadedFromBlobs) co_return;
    cache().loadedFromBlobs = true;
  }
  if (std::optional<Bytes> b2 = co_await plat::blobs().get(EMBLEM_BLOB_2D); b2 && !b2->empty()) {
    setCustom2dMemory(std::move(*b2), "");
  }
  if (std::optional<Bytes> b3 = co_await plat::blobs().get(EMBLEM_BLOB_3D); b3 && !b3->empty()) {
    setCustom3dMemory(std::move(*b3));
  }
}

const Bytes& cachedCustom2dBytes() {
  std::lock_guard<std::mutex> lk(cache().mu);
  return cache().img2d;
}

const std::string& cachedCustom2dMime() {
  std::lock_guard<std::mutex> lk(cache().mu);
  return cache().mime2d;
}

const Bytes& cachedCustom3dBytes() {
  std::lock_guard<std::mutex> lk(cache().mu);
  return cache().model3d;
}

void clearCustomMemory() {
  std::lock_guard<std::mutex> lk(cache().mu);
  cache().img2d.clear();
  cache().mime2d.clear();
  cache().model3d.clear();
  cache().loadedFromBlobs = false;
  cache().ver.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace emblem

// -----------------------------------------------------------------------------
// Custom 3D `.glb`/`.gltf` auto-normalizing emblem builder
// -----------------------------------------------------------------------------

ObjectPtr buildCustom3dEmblem(const Bytes& bytes, const EmblemTuning& tuningIn, int bodyPaintHex,
                              double targetRadius, std::string* why) {
  EmblemTuning t = tuningIn;
  t.clamp();
  if (bytes.empty()) {
    if (why) *why = "Empty 3D model file.";
    return nullptr;
  }
  if (bytes.size() > MAX_CUSTOM_3D_BYTES) {
    if (why) *why = "3D model exceeds 20 MB safety limit.";
    return nullptr;
  }

  ObjectPtr builtRaw;
  std::string parseErr;

  const auto makeMatMaker = [&](const std::string& finish, int paintHex) -> gltf::MaterialMaker {
    if (finish == "chrome") return nullptr;  // Keep original GLB PBR materials/textures intact by default
    MaterialPtr overrideMat = makePbrFinish(finish, paintHex);
    return [overrideMat](const MaterialParams&, const gltf::Material&) -> MaterialPtr { return overrideMat; };
  };

  if (gltf::isGlb(bytes)) {
    gltf::HierarchyModel hm;
    if (!gltf::parseGlbHierarchy(bytes, hm, &parseErr)) {
      if (why) *why = parseErr.empty() ? "Invalid or truncated .glb file." : parseErr;
      return nullptr;
    }
    if (hm.triangles == 0 || hm.vertices == 0) {
      if (why) *why = "GLB contains no triangle geometry.";
      return nullptr;
    }
    if (hm.triangles > HARD_MAX_3D_TRIANGLES || hm.vertices > HARD_MAX_3D_VERTICES) {
      if (why) *why = "GLB exceeds safety geometry cap (max 500k triangles).";
      return nullptr;
    }
    // Automatically decimate heavy user GLBs so vehicle rendering stays silky smooth!
    if (hm.triangles > DECIMATE_3D_THRESHOLD) {
      Bytes reduced = gltf::decimateGlb(bytes, 30000);
      if (!reduced.empty()) {
        gltf::HierarchyModel hmDec;
        if (gltf::parseGlbHierarchy(reduced, hmDec) && hmDec.triangles > 0) hm = std::move(hmDec);
      }
    }
    gltf::BuiltHierarchy built = gltf::buildHierarchy(hm, makeMatMaker(t.finish, bodyPaintHex));
    builtRaw = built.root;
  } else {
    // Try standalone JSON `.gltf` (self-contained with embedded data: URIs)
    size_t firstNonWs = 0;
    while (firstNonWs < bytes.size() && std::isspace(static_cast<unsigned char>(bytes[firstNonWs]))) firstNonWs++;
    if (firstNonWs >= bytes.size() || bytes[firstNonWs] != '{') {
      if (why) *why = "Unrecognized 3D file (expected .glb or self-contained .gltf).";
      return nullptr;
    }
    gltf::Model m;
    const std::string_view jsonView(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!gltf::parseGltf(jsonView, nullptr, m, &parseErr)) {
      if (why) *why = parseErr.empty() ? "Invalid .gltf JSON." : parseErr;
      return nullptr;
    }
    if (m.triangles == 0 || m.vertices == 0) {
      if (why) *why = "glTF contains no triangle geometry.";
      return nullptr;
    }
    if (m.triangles > HARD_MAX_3D_TRIANGLES || m.vertices > HARD_MAX_3D_VERTICES) {
      if (why) *why = "glTF exceeds safety geometry cap.";
      return nullptr;
    }
    builtRaw = gltf::buildObject(m, makeMatMaker(t.finish, bodyPaintHex));
  }

  if (!builtRaw) {
    if (why) *why = "Failed to instantiate 3D model scene graph.";
    return nullptr;
  }

  // Compute exact tight AABB across all finite vertices of the instantiated hierarchy
  builtRaw->updateMatrixWorld(true);
  Vector3 bMin(1e30, 1e30, 1e30);
  Vector3 bMax(-1e30, -1e30, -1e30);
  size_t validVerts = 0;
  builtRaw->traverse([&](Object3D& obj) {
    if (obj.type != ObjectType::Mesh) return;
    auto& mesh = static_cast<Mesh&>(obj);
    if (!mesh.geometry) return;
    const AttrPtr pos = mesh.geometry->position();
    if (!pos || pos->count() == 0) return;
    for (size_t i = 0; i < pos->count(); i++) {
      Vector3 v(pos->getX(i), pos->getY(i), pos->getZ(i));
      v.applyMatrix4(mesh.matrixWorld);
      if (!isFiniteVec(v)) continue;
      bMin.x = std::min(bMin.x, v.x);
      bMin.y = std::min(bMin.y, v.y);
      bMin.z = std::min(bMin.z, v.z);
      bMax.x = std::max(bMax.x, v.x);
      bMax.y = std::max(bMax.y, v.y);
      bMax.z = std::max(bMax.z, v.z);
      validVerts++;
    }
  });

  if (validVerts < 3 || !isFiniteVec(bMin) || !isFiniteVec(bMax)) {
    if (why) *why = "3D model has no finite vertices.";
    return nullptr;
  }
  const double spanX = bMax.x - bMin.x;
  const double spanY = bMax.y - bMin.y;
  const double spanZ = bMax.z - bMin.z;
  const double maxHalf = 0.5 * std::max({spanX, spanY, spanZ});
  if (!(maxHalf > 1e-6) || !std::isfinite(maxHalf)) {
    if (why) *why = "3D model has degenerate zero-size bounds.";
    return nullptr;
  }

  // Auto-normalize & center around (0,0,0) with tight half-extent = targetRadius * emblemScale!
  const double R = std::max(0.01, targetRadius) * static_cast<double>(t.scale);
  const double normScale = R / maxHalf;
  const Vector3 center(0.5 * (bMin.x + bMax.x), 0.5 * (bMin.y + bMax.y), 0.5 * (bMin.z + bMax.z));

  auto root = make<Group>();
  root->name = "emblem:custom_3d";
  auto inner = make<Group>();
  inner->name = "emblem:custom_3d_norm";
  inner->scale.set(normScale, normScale, normScale * static_cast<double>(t.depth));
  // Shift centered model slightly forward (+Z) so back face rests flush on grille/trunk without clipping
  const double backHalfZ = 0.5 * spanZ * normScale * static_cast<double>(t.depth);
  inner->position.set(-center.x * normScale, -center.y * normScale, -center.z * normScale * static_cast<double>(t.depth) + backHalfZ);
  inner->add(builtRaw);
  root->rotation.z = static_cast<double>(t.yawDeg) * (PI / 180.0);
  root->add(inner);
  return root;
}

// -----------------------------------------------------------------------------
// Unified Emblem Builder (All Presets + Custom 2D + Custom 3D)
// -----------------------------------------------------------------------------

ObjectPtr buildEmblemObject(const EmblemTuning& tuningIn, int bodyPaintHex, double targetRadius,
                            const Bytes* custom2dBytes, const std::string& custom2dMime,
                            const Bytes* custom3dBytes, std::string* diag) {
  EmblemTuning t = tuningIn;
  t.clamp();
  const double R = std::max(0.01, targetRadius) * static_cast<double>(t.scale);
  const double depthM = 0.010 * static_cast<double>(t.depth);
  const std::string effectiveFinish = (t.preset == "matte_black" && t.finish == "chrome") ? "matte_black" : t.finish;
  MaterialPtr bezelMat = makePbrFinish(effectiveFinish, bodyPaintHex);

  const EmblemStyle style = t.style();
  if (style == EmblemStyle::Custom3D) {
    const Bytes* src3d = custom3dBytes ? custom3dBytes : &emblem::cachedCustom3dBytes();
    std::string err3d;
    if (src3d && !src3d->empty()) {
      if (ObjectPtr custom = buildCustom3dEmblem(*src3d, t, bodyPaintHex, targetRadius, &err3d)) {
        return custom;
      }
      if (diag) *diag = err3d;
    } else if (diag) {
      *diag = "No custom 3D model uploaded yet; showing fallback medallion.";
    }
    // Graceful fallback medallion so rendering never crashes or leaves an empty hole
    auto fb = make<Group>();
    fb->name = "emblem:custom_3d_fallback";
    appendCircularMedallion(*fb, R, depthM, bezelMat, drivesimBadgeTexture());
    fb->rotation.z = static_cast<double>(t.yawDeg) * (PI / 180.0);
    return fb;
  }

  auto root = make<Group>();
  root->name = std::string("emblem:") + t.preset;

  switch (style) {
    case EmblemStyle::BrandAudi:
      buildAudiRings(*root, R, depthM, bezelMat);
      break;
    case EmblemStyle::BrandBmw:
      buildBmwRoundel(*root, R, depthM, bezelMat);
      break;
    case EmblemStyle::BrandMercedes:
      buildMercedesStar(*root, R, depthM, bezelMat);
      break;
    case EmblemStyle::BrandOpel:
      buildOpelBlitz(*root, R, depthM, bezelMat);
      break;
    case EmblemStyle::BrandPorsche:
      buildPorscheCrest(*root, R, depthM, bezelMat);
      break;
    case EmblemStyle::BrandSkoda:
      buildSkodaArrow(*root, R, depthM, bezelMat);
      break;
    case EmblemStyle::Custom2D: {
      const Bytes* src2d = custom2dBytes ? custom2dBytes : &emblem::cachedCustom2dBytes();
      const std::string mime = !custom2dMime.empty() ? custom2dMime : (custom2dBytes ? emblem::detectImageMime(*custom2dBytes) : emblem::cachedCustom2dMime());
      double aspect = 1.0;
      if (src2d && !src2d->empty() && !mime.empty() && probeImageAspect(*src2d, mime, aspect)) {
        auto tex = make<Texture>();
        tex->srgb = true;
        tex->flipY = true;
        tex->anisotropy = 8;
        tex->minFilter = Filter::Linear;
        tex->magFilter = Filter::Linear;
        decodeIntoTexture(tex, *src2d, mime).detach();
        if (aspect >= 0.78 && aspect <= 1.28) {
          appendCircularMedallion(*root, R, depthM, bezelMat, tex);
        } else {
          const double h = R * 1.75 / std::sqrt(aspect);
          const double w = h * aspect;
          appendRectMedallion(*root, w, h, depthM, bezelMat, tex);
        }
      } else {
        if (diag) *diag = "No valid custom 2D image; using fallback medallion.";
        appendCircularMedallion(*root, R, depthM, bezelMat, drivesimBadgeTexture());
      }
      break;
    }
    case EmblemStyle::DriveSim:
    case EmblemStyle::Stock:
    case EmblemStyle::MatteBlack:
    case EmblemStyle::Oversized:
    default:
      buildDriveSimEmblem(*root, R, depthM, bezelMat);
      break;
  }

  root->rotation.z = static_cast<double>(t.yawDeg) * (PI / 180.0);
  return root;
}

// -----------------------------------------------------------------------------
// EmblemRig — live attachment onto PlayerCar / ExpVehicleRig
// -----------------------------------------------------------------------------

EmblemRig::~EmblemRig() { restore(); }

void EmblemRig::restore() {
  for (Mounted& m : mounted_) {
    if (auto p = m.parent.lock(); p && m.node) {
      p->remove(m.node);
    }
  }
  mounted_.clear();

  for (StockSnap& s : stockSnaps_) {
    if (auto mesh = s.mesh.lock()) {
      mesh->visible = s.visible;
      mesh->material = s.material;
      mesh->position.copy(s.position);
      mesh->scale.copy(s.scale);
      mesh->rotation.copy(s.rotation);
    }
  }
  stockSnaps_.clear();
}

void EmblemRig::apply(PlayerCar* car, const std::shared_ptr<Group>& tuningRoot, const EmblemTuning& tuningIn, int bodyPaintHex) {
  restore();
  builtAssetVer_ = emblem::assetVersion();
  if (!car || !tuningRoot) return;

  EmblemTuning t = tuningIn;
  t.clamp();
  // Zero overhead fast-path: leave stock vehicle badge completely untouched!
  if (t.isStock()) return;

  ExpVehicleRig* rig = car->exterior.expRig();
  const bool expActive = car->exterior.experimentalActive() && rig != nullptr && rig->holder != nullptr;
  const CarDims& d = car->exterior.dims;
  const CarShell& sh = car->exterior.shell;

  std::vector<std::shared_ptr<Mesh>> frontStockMeshes;
  std::vector<std::shared_ptr<Mesh>> rearStockMeshes;
  BadgeAnchor frontAnchor, rearAnchor;

  if (expActive) {
    rig->holder->updateMatrixWorld(true);
    Matrix4 invHolder = rig->holder->matrixWorld.clone().invert();

    Vector3 fMin(1e9, 1e9, 1e9), fMax(-1e9, -1e9, -1e9);
    Vector3 rMin(1e9, 1e9, 1e9), rMax(-1e9, -1e9, -1e9);
    bool gotFrontBadge = false, gotRearBadge = false;

    rig->holder->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      const std::string selfLo = toLowerCopy(o.name);
      const std::string parentLo = o.parent ? toLowerCopy(o.parent->name) : std::string();
      if (!isExteriorBadgeName(selfLo) && !isExteriorBadgeName(parentLo)) return;
      auto sp = std::dynamic_pointer_cast<Mesh>(o.shared_from_this());
      if (!sp) return;
      Vector3 mMin, mMax;
      if (!computeMeshBoundsIn(*sp, invHolder, mMin, mMax)) return;
      const double cz = 0.5 * (mMin.z + mMax.z);
      if (cz < 0.0) {
        frontStockMeshes.push_back(sp);
        fMin.x = std::min(fMin.x, mMin.x);
        fMin.y = std::min(fMin.y, mMin.y);
        fMin.z = std::min(fMin.z, mMin.z);
        fMax.x = std::max(fMax.x, mMax.x);
        fMax.y = std::max(fMax.y, mMax.y);
        fMax.z = std::max(fMax.z, mMax.z);
        gotFrontBadge = true;
      } else {
        rearStockMeshes.push_back(sp);
        rMin.x = std::min(rMin.x, mMin.x);
        rMin.y = std::min(rMin.y, mMin.y);
        rMin.z = std::min(rMin.z, mMin.z);
        rMax.x = std::max(rMax.x, mMax.x);
        rMax.y = std::max(rMax.y, mMax.y);
        rMax.z = std::max(rMax.z, mMax.z);
        gotRearBadge = true;
      }
    });

    if (gotFrontBadge) {
      frontAnchor.valid = true;
      frontAnchor.pos.set(0.5 * (fMin.x + fMax.x), 0.5 * (fMin.y + fMax.y), fMin.z);
      frontAnchor.radius = std::clamp(0.5 * std::max(fMax.x - fMin.x, fMax.y - fMin.y), 0.042, 0.095);
    }
    if (gotRearBadge) {
      rearAnchor.valid = true;
      rearAnchor.pos.set(0.5 * (rMin.x + rMax.x), 0.5 * (rMin.y + rMax.y), rMax.z);
      rearAnchor.radius = std::clamp(0.5 * std::max(rMax.x - rMin.x, rMax.y - rMin.y), 0.040, 0.088);
    }

    // Fallback anchor probing along vehicle centerline (x ~ 0) for GLBs without named badge nodes
    Vector3 bMin, bMax;
    const bool hasBounds = rig->localBounds(bMin, bMax);
    const double minY = hasBounds ? bMin.y : 0.0;
    const double bodyH = hasBounds ? std::max(1.1, bMax.y - bMin.y) : d.height;
    const double zFront = hasBounds ? bMin.z : sh.zFront;
    const double zRear = hasBounds ? bMax.z : sh.zRear;
    if (!frontAnchor.valid) {
      frontAnchor.valid = true;
      frontAnchor.pos.set(0.0, minY + bodyH * 0.455, zFront - 0.004);
      frontAnchor.radius = emblem::BASE_EMBLEM_RADIUS;
    }
    if (!rearAnchor.valid) {
      rearAnchor.valid = true;
      rearAnchor.pos.set(0.0, minY + bodyH * 0.575, zRear + 0.004);
      rearAnchor.radius = emblem::BASE_EMBLEM_RADIUS * 0.88;
    }
  } else {
    // Procedural CarExterior clean fallback front grille & rear trunk anchors
    frontAnchor.valid = true;
    frontAnchor.pos.set(0.0, d.height * 0.44, sh.zFront - 0.006);
    frontAnchor.radius = emblem::BASE_EMBLEM_RADIUS;

    rearAnchor.valid = true;
    rearAnchor.pos.set(0.0, d.height * 0.56, sh.zRear + 0.006);
    rearAnchor.radius = emblem::BASE_EMBLEM_RADIUS * 0.88;
  }

  const auto snapshotList = [&](const std::vector<std::shared_ptr<Mesh>>& list) {
    for (const auto& m : list) {
      StockSnap s;
      s.mesh = m;
      s.visible = m->visible;
      s.material = m->material;
      s.position.copy(m->position);
      s.scale.copy(m->scale);
      s.rotation.copy(m->rotation.euler());
      stockSnaps_.push_back(std::move(s));
    }
  };
  snapshotList(frontStockMeshes);
  snapshotList(rearStockMeshes);

  const bool modifyStockDirectly =
      (t.preset == "stock" || t.preset == "matte_black" || t.preset == "oversized");

  const std::string effectiveFinish = (t.preset == "matte_black" && t.finish == "chrome") ? "matte_black" : t.finish;
  MaterialPtr stockOverrideMat = (effectiveFinish != "chrome") ? makePbrFinish(effectiveFinish, bodyPaintHex) : nullptr;

  const auto applyToSide = [&](bool enabled, bool isFront, const std::vector<std::shared_ptr<Mesh>>& stockList,
                               const BadgeAnchor& anchor) {
    if (!enabled) {
      // "Front emblem" / "Rear emblem" unticked: that end carries no badge at all – the stock one is taken off
      // (hidden; restore() shows it again), and nothing is put in its place
      for (const auto& m : stockList) m->visible = false;
      return;
    }
    if (modifyStockDirectly && !stockList.empty()) {
      for (const auto& m : stockList) {
        if (stockOverrideMat) m->material = stockOverrideMat;
        // Compute badge mesh's own local bounding-box center so scaling/rotation pivots cleanly in place
        Vector3 cLocal(0.0, 0.0, 0.0);
        if (m->geometry) {
          if (const AttrPtr pa = m->geometry->position(); pa && pa->count() > 0) {
            Vector3 lo(1e9, 1e9, 1e9), hi(-1e9, -1e9, -1e9);
            bool any = false;
            for (size_t i = 0; i < pa->count(); i++) {
              Vector3 v(pa->getX(i), pa->getY(i), pa->getZ(i));
              if (!isFiniteVec(v)) continue;
              lo.x = std::min(lo.x, v.x); lo.y = std::min(lo.y, v.y); lo.z = std::min(lo.z, v.z);
              hi.x = std::max(hi.x, v.x); hi.y = std::max(hi.y, v.y); hi.z = std::max(hi.z, v.z);
              any = true;
            }
            if (any) cLocal.set(0.5 * (lo.x + hi.x), 0.5 * (lo.y + hi.y), 0.5 * (lo.z + hi.z));
          }
        }
        const Vector3 s0 = m->scale;
        const Quaternion q0 = m->quaternion;
        const Vector3 oldCenter = Vector3(s0.x * cLocal.x, s0.y * cLocal.y, s0.z * cLocal.z).applyQuaternion(q0);

        m->scale.set(s0.x * static_cast<double>(t.scale), s0.y * static_cast<double>(t.scale), s0.z * static_cast<double>(t.depth));
        if (std::abs(t.yawDeg) >= 0.25f) {
          m->rotation.z += static_cast<double>(t.yawDeg) * (PI / 180.0);
        }
        const Quaternion q1 = m->quaternion;
        const Vector3 newCenter = Vector3(m->scale.x * cLocal.x, m->scale.y * cLocal.y, m->scale.z * cLocal.z).applyQuaternion(q1);
        m->position.add(oldCenter).sub(newCenter);
        m->position.y += static_cast<double>(t.offsetY);
      }
      return;
    }

    // Hide stock badge meshes on this side before mounting the replacement 3D emblem
    for (const auto& m : stockList) m->visible = false;

    if (!anchor.valid) return;
    ObjectPtr badgeObj = buildEmblemObject(t, bodyPaintHex, anchor.radius);
    if (!badgeObj) return;

    auto mount = make<Group>();
    mount->name = isFront ? "tuning:emblem_front" : "tuning:emblem_rear";
    mount->position.set(anchor.pos.x, anchor.pos.y + static_cast<double>(t.offsetY), anchor.pos.z);
    // Front emblem faces -Z (outward from grille), rear emblem faces +Z (outward from trunk)
    mount->rotation.y = isFront ? PI : 0.0;
    mount->add(badgeObj);

    tuningRoot->add(mount);
    // the rear badge sits on the trunk lid / tailgate: it swings open with it
    Vector3 lidPos;
    Quaternion lidQuat;
    if (const std::shared_ptr<Group> lid = (!isFront && expActive) ? rig->trunkPivot(&lidPos, &lidQuat) : nullptr) {
      mountOnPivot(mount, *tuningRoot, lid, lidPos, lidQuat);
      mounted_.push_back(Mounted{lid, mount});
    } else {
      mounted_.push_back(Mounted{tuningRoot, mount});
    }
  };

  applyToSide(t.applyFront, true, frontStockMeshes, frontAnchor);
  applyToSide(t.applyRear, false, rearStockMeshes, rearAnchor);
}

}  // namespace fs
