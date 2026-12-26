// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/props.ts @ v1.7.7
#include "render/props.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "core/js.h"
#include "engine/geometries.h"
#include "world/assets.h"
#include "render/assetmodels.h"
#include "render/tiles.h"

namespace fs {

namespace {

GeometryPtr colored(const GeometryPtr& geo, uint32_t color, double darkenBottom = 0) {
  GeometryPtr g = geo->index ? geo->toNonIndexed() : geo;
  const AttrPtr pos = g->getAttribute("position");
  const Color c(color);
  std::vector<float> arr(pos->count() * 3);
  double minY = JS_INF;
  double maxY = -JS_INF;
  for (size_t i = 0; i < pos->count(); i++) {
    minY = jsMin(minY, pos->getY(i));
    maxY = jsMax(maxY, pos->getY(i));
  }
  for (size_t i = 0; i < pos->count(); i++) {
    const double t = maxY > minY ? (pos->getY(i) - minY) / (maxY - minY) : 1;
    const double f = 1 - darkenBottom * (1 - t);
    arr[i * 3] = static_cast<float>(c.r * f);
    arr[i * 3 + 1] = static_cast<float>(c.g * f);
    arr[i * 3 + 2] = static_cast<float>(c.b * f);
  }
  g->setAttribute("color", attr(std::move(arr), 3));
  g->deleteAttribute("uv");
  return g;
}

GeometryPtr merged(const std::vector<GeometryPtr>& parts) {
  GeometryPtr g = mergeGeometries(parts, false);
  g->computeVertexNormals();
  return g;
}

GeometryPtr lampGeometry() {
  const GeometryPtr pole = colored(cylinderGeometry(0.05, 0.075, 7.2, 6, 1, true)->translate(0, 3.6, 0).shared_from_this(), 0x70757a);
  // arm reaches along -Z (the instance yaw turns it towards the road)
  const GeometryPtr arm = colored(cylinderGeometry(0.035, 0.035, 1.3, 5, 1, true)->rotateX(PI / 2).translate(0, 7.2, -0.6).shared_from_this(), 0x70757a);
  const GeometryPtr head = colored(boxGeometry(0.22, 0.09, 0.55)->translate(0, 7.18, -1.3).shared_from_this(), 0xd8d8d0);
  return merged({pole, arm, head});
}

// ---- 2.2.3, issue #6 item 6 (not in 1.7.7): the street lights at night.
// The glass: a thin plate just under the head (the head is 0.22 × 0.09 × 0.55 at y 7.18, 1.3 m out along the arm).
GeometryPtr glassGeometry() { return boxGeometry(0.19, 0.02, 0.5)->translate(0, 7.125, -1.3).shared_from_this(); }

/** The pool of light a lamp throws on the road: an ellipse round the foot of the light (1.3 m out, a little more towards
 * the road), longer along the road (the lamp's x) than across; its vertex colours fall off softly to 0 at the rim. */
GeometryPtr poolGeometry() {
  const int rings = 6, sides = 20;
  const double ax = 10, az = 7, cz = -2.2, lift = 0.07;
  std::vector<float> pos{0, static_cast<float>(lift), static_cast<float>(cz)};
  std::vector<float> col{1, 1, 1};
  std::vector<uint32_t> idx;
  for (int r = 1; r <= rings; r++) {
    const double t = static_cast<double>(r) / rings;
    const double k = std::pow(1 - t * t, 2);
    for (int i = 0; i < sides; i++) {
      const double a = 2 * PI * i / sides;
      pos.insert(pos.end(), {static_cast<float>(std::cos(a) * ax * t), static_cast<float>(lift), static_cast<float>(cz + std::sin(a) * az * t)});
      col.insert(col.end(), {static_cast<float>(k), static_cast<float>(k), static_cast<float>(k)});
    }
  }
  for (int i = 0; i < sides; i++) idx.insert(idx.end(), {0u, static_cast<uint32_t>(1 + (i + 1) % sides), static_cast<uint32_t>(1 + i)});
  for (int r = 1; r < rings; r++)
    for (int i = 0; i < sides; i++) {
      const uint32_t a = static_cast<uint32_t>(1 + (r - 1) * sides + i), b = static_cast<uint32_t>(1 + (r - 1) * sides + (i + 1) % sides);
      idx.insert(idx.end(), {a, b, a + sides, b, b + sides, a + sides});
    }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("color", attr(std::move(col), 3));
  g->setIndex(idx);
  g->computeBoundingSphere();
  return g;
}

/** 2.7.1: Smooth downward 3D volumetric light cone from a street lamp head (0, 7.10, -1.3) angled slightly over the road. */
GeometryPtr lampConeGeometry() {
  constexpr int SEG = 20;
  constexpr int RINGS = 8;
  const double topY = 7.10, botY = 0.15;
  const double topZ = -1.30, botZ = -2.30;
  const double rTop = 0.22, rBot = 3.55;
  std::vector<float> pos, nor, uv;
  std::vector<uint32_t> idx;
  for (int i = 0; i <= RINGS; i++) {
    const double t = static_cast<double>(i) / RINGS;
    const double y = topY + (botY - topY) * t;
    const double cz = topZ + (botZ - topZ) * t;
    const double r = rTop + (rBot - rTop) * std::pow(t, 0.92);
    for (int j = 0; j <= SEG; j++) {
      const double a = 2.0 * PI * j / SEG;
      const double ca = std::cos(a), sa = std::sin(a);
      // Outward cone normal for view-dependent Fresnel edge softness
      const double nx = ca, ny = 0.42, nz = sa;
      const double nl = std::hypot(nx, ny, nz);
      pos.insert(pos.end(), {static_cast<float>(ca * r), static_cast<float>(y), static_cast<float>(cz + sa * r)});
      nor.insert(nor.end(), {static_cast<float>(nx / nl), static_cast<float>(ny / nl), static_cast<float>(nz / nl)});
      uv.insert(uv.end(), {static_cast<float>(j) / SEG, static_cast<float>(t)});
    }
  }
  for (int i = 0; i < RINGS; i++)
    for (int j = 0; j < SEG; j++) {
      const uint32_t a = static_cast<uint32_t>(i * (SEG + 1) + j);
      const uint32_t b = a + static_cast<uint32_t>(SEG + 1);
      idx.insert(idx.end(), {a, b, a + 1, a + 1, b, b + 1});
    }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("normal", attr(std::move(nor), 3));
  g->setAttribute("uv", attr(std::move(uv), 2));
  g->setIndex(idx);
  g->computeBoundingSphere();
  return g;
}

/** 2.7.1: Unit billboard quad centered at lamp head; expanded in view space per instance for soft luminaire starburst glow. */
GeometryPtr lampCoronaGeometry() {
  std::vector<float> pos = {-1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f};
  std::vector<float> uv = {0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f};
  std::vector<uint32_t> idx = {0, 1, 2, 0, 2, 3};
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("uv", attr(std::move(uv), 2));
  g->setIndex(idx);
  g->boundingSphere = Sphere(Vector3(0, 7.12, -1.3), 12.0);
  return g;
}

MaterialPtr lampConeMaterial(const UniformPtr& uIntensity, const UniformPtr& uHaze) {
  MaterialParams p;
  p.transparent = true;
  p.depthWrite = false;
  p.blending = Blending::Additive;
  p.side = Side::Double;
  p.fog = false;
  p.toneMapped = false;
  return shaderMaterial(
      R"GLSL(
        varying vec3 vNormalW;
        varying vec3 vWorldPos;
        varying float vT;
        void main() {
          vT = uv.y;
          vec4 localP = vec4(position, 1.0);
          vec3 localN = normal;
          #ifdef USE_INSTANCING
            localP = instanceMatrix * localP;
            localN = mat3(instanceMatrix) * localN;
          #endif
          vec4 wp = modelMatrix * localP;
          vWorldPos = wp.xyz;
          vNormalW = normalize(mat3(modelMatrix) * localN);
          gl_Position = projectionMatrix * viewMatrix * wp;
        })GLSL",
      R"GLSL(
        uniform float uIntensity;
        uniform float uHaze;
        varying vec3 vNormalW;
        varying vec3 vWorldPos;
        varying float vT;
        void main() {
          vec3 toCam = cameraPosition - vWorldPos;
          float camDist = length(toCam);
          vec3 viewDir = toCam / max(camDist, 0.001);
          float ndotv = abs(dot(normalize(vNormalW), viewDir));
          float edge = mix(pow(ndotv, 1.85), pow(ndotv, 0.95), uHaze * 0.65);
          float fadeIn = smoothstep(0.0, 0.06, vT);
          float fadeOut = pow(max(0.0, 1.0 - vT), 1.65);
          float distFade = smoothstep(190.0, 95.0, camDist) * smoothstep(2.2, 6.0, camDist);
          float k = uIntensity * edge * fadeIn * fadeOut * distFade;
          if (k < 0.0008) discard;
          vec3 warm = mix(vec3(1.0, 0.87, 0.62), vec3(1.0, 0.78, 0.48), vT);
          gl_FragColor = vec4(warm * k, 1.0);
        })GLSL",
      {{"uIntensity", uIntensity}, {"uHaze", uHaze}}, p);
}

MaterialPtr lampCoronaMaterial(const UniformPtr& uIntensity) {
  MaterialParams p;
  p.transparent = true;
  p.depthWrite = false;
  p.blending = Blending::Additive;
  p.side = Side::Double;
  p.fog = false;
  p.toneMapped = false;
  return shaderMaterial(
      R"GLSL(
        varying vec2 vUv;
        varying float vFade;
        void main() {
          vUv = uv;
          vec4 head = vec4(0.0, 7.08, -1.30, 1.0);
          #ifdef USE_INSTANCING
            head = instanceMatrix * head;
          #endif
          vec4 mv = modelViewMatrix * head;
          float dist = max(1.0, -mv.z);
          // Scale corona subtly with distance so distant street lamp rows stay crisp luminous points
          float size = mix(1.05, 2.35, clamp((dist - 14.0) / 140.0, 0.0, 1.0));
          mv.xy += position.xy * size;
          vFade = smoothstep(320.0, 160.0, dist);
          gl_Position = projectionMatrix * mv;
        })GLSL",
      R"GLSL(
        uniform float uIntensity;
        varying vec2 vUv;
        varying float vFade;
        void main() {
          vec2 p = vUv * 2.0 - 1.0;
          float d = length(p);
          if (d > 1.0) discard;
          float core = exp(-d * d * 14.0);
          float halo = 0.42 * pow(1.0 - d, 3.6);
          // Subtle soft cross-starburst rays on bright luminaires
          float ray = 0.14 * exp(-abs(p.x) * 14.0) * (1.0 - d) + 0.14 * exp(-abs(p.y) * 14.0) * (1.0 - d);
          float k = uIntensity * vFade * (core + halo + ray);
          if (k < 0.001) discard;
          vec3 col = mix(vec3(1.0, 0.80, 0.48), vec3(1.0, 0.96, 0.86), clamp(core * 1.4, 0.0, 1.0));
          gl_FragColor = vec4(col * k, 1.0);
        })GLSL",
      {{"uIntensity", uIntensity}}, p);
}

// ---- 2.2 (the world editor; not in 1.7.7): the small things beside the road a patch can place.
// Each stands on y = 0 and looks along -Z (the instance's yaw turns it), in colours of its own.

/** A traffic mirror at a blind exit: a round, red-rimmed glass on a post. */
GeometryPtr mirrorGeometry() {
  const GeometryPtr pole = colored(cylinderGeometry(0.04, 0.04, 2.5, 6, 1, true)->translate(0, 1.25, 0).shared_from_this(), 0x8b9094);
  const GeometryPtr rim = colored(cylinderGeometry(0.42, 0.42, 0.05, 20)->rotateX(PI / 2).translate(0, 2.75, -0.02).shared_from_this(), 0xc8281e);
  const GeometryPtr glass = colored(cylinderGeometry(0.34, 0.36, 0.04, 20)->rotateX(PI / 2).translate(0, 2.75, -0.06).shared_from_this(), 0xcfe0ea);
  const GeometryPtr hood = colored(boxGeometry(0.9, 0.04, 0.22)->translate(0, 3.2, -0.08).shared_from_this(), 0xc8281e);
  return merged({pole, rim, glass, hood});
}

/** A bollard: a short post, red and white. */
GeometryPtr bollardGeometry() {
  const GeometryPtr post = colored(cylinderGeometry(0.06, 0.07, 0.9, 8, 1, true)->translate(0, 0.45, 0).shared_from_this(), 0xe8e8e4);
  const GeometryPtr band = colored(cylinderGeometry(0.066, 0.066, 0.22, 8, 1, true)->translate(0, 0.62, 0).shared_from_this(), 0xc8281e);
  const GeometryPtr cap = colored(cylinderGeometry(0.02, 0.06, 0.05, 8)->translate(0, 0.925, 0).shared_from_this(), 0xe8e8e4);
  return merged({post, band, cap});
}

/** A bench: a seat and a back of wood on two feet. */
GeometryPtr benchGeometry() {
  const GeometryPtr seat = colored(boxGeometry(1.8, 0.06, 0.45)->translate(0, 0.45, 0).shared_from_this(), 0x8a6a45);
  const GeometryPtr back = colored(boxGeometry(1.8, 0.4, 0.05)->translate(0, 0.75, 0.22).shared_from_this(), 0x8a6a45);
  const GeometryPtr left = colored(boxGeometry(0.08, 0.45, 0.42)->translate(-0.75, 0.225, 0).shared_from_this(), 0x4a4f54);
  const GeometryPtr right = colored(boxGeometry(0.08, 0.45, 0.42)->translate(0.75, 0.225, 0).shared_from_this(), 0x4a4f54);
  return merged({seat, back, left, right});
}

/** A litter bin on a post. */
GeometryPtr binGeometry() {
  const GeometryPtr post = colored(cylinderGeometry(0.03, 0.03, 1.0, 6, 1, true)->translate(0, 0.5, 0).shared_from_this(), 0x70757a);
  const GeometryPtr bin = colored(cylinderGeometry(0.2, 0.17, 0.5, 10)->translate(0, 0.8, -0.2).shared_from_this(), 0x3d6b46);
  return merged({post, bin});
}

// Auto-tuning state for lookNear / lookRadius per PropRenderer (so setLookTrees
// does not overwrite limits explicitly configured for lamps/benches).
struct LookAutoState {
  size_t lastAutoNear = 24;
  double lastAutoRadius = 110.0;
  bool explicitConfig = false;
  size_t lastChosenNear = 24;
  double lastChosenRadius = 110.0;
};

std::unordered_map<const PropRenderer*, LookAutoState>& lookAutoMap() {
  static auto* m = new std::unordered_map<const PropRenderer*, LookAutoState>();
  return *m;
}

// Merge model submeshes sharing the same material into a single BufferGeometry for GPU InstancedMesh
GeometryPtr mergeLookMaterialGroup(const std::vector<std::pair<std::shared_ptr<Mesh>, Matrix4>>& group) {
  std::vector<float> pos, nor, uv, col;
  std::vector<uint32_t> idx;
  bool anyUv = false, anyCol = false;
  for (const auto& [m, xf] : group) {
    if (!m->geometry) continue;
    if (m->geometry->uv()) anyUv = true;
    if (m->geometry->color()) anyCol = true;
  }
  for (const auto& [m, xf] : group) {
    if (!m->geometry) continue;
    const BufferGeometry& g = *m->geometry;
    const AttrPtr p = g.position();
    if (!p || p->count() == 0) continue;
    const AttrPtr n = g.normal();
    const AttrPtr u = g.uv();
    const AttrPtr c = g.color();
    const bool flip = xf.determinant() < 0.0;
    Matrix3 nmat;
    nmat.getNormalMatrix(xf);
    const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
    const size_t vc = p->count();
    pos.reserve(pos.size() + vc * 3);
    nor.reserve(nor.size() + vc * 3);
    if (anyUv) uv.reserve(uv.size() + vc * 2);
    if (anyCol) col.reserve(col.size() + vc * 3);
    Vector3 v;
    for (size_t i = 0; i < vc; i++) {
      v.set(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(xf);
      pos.push_back(static_cast<float>(v.x));
      pos.push_back(static_cast<float>(v.y));
      pos.push_back(static_cast<float>(v.z));
      if (n && i < n->count()) {
        v.set(n->getX(i), n->getY(i), n->getZ(i)).applyMatrix3(nmat);
        if (v.lengthSq() > 1e-10) v.normalize();
        else v.set(0, 1, 0);
      } else {
        v.set(0, 1, 0);
      }
      nor.push_back(static_cast<float>(v.x));
      nor.push_back(static_cast<float>(v.y));
      nor.push_back(static_cast<float>(v.z));
      if (anyUv) {
        if (u && i < u->count()) {
          uv.push_back(static_cast<float>(u->getX(i)));
          uv.push_back(static_cast<float>(u->getY(i)));
        } else {
          uv.push_back(0.0f);
          uv.push_back(0.0f);
        }
      }
      if (anyCol) {
        if (c && i < c->count()) {
          col.push_back(static_cast<float>(c->getX(i)));
          col.push_back(static_cast<float>(c->getY(i)));
          col.push_back(static_cast<float>(c->getZ(i)));
        } else {
          col.push_back(1.0f);
          col.push_back(1.0f);
          col.push_back(1.0f);
        }
      }
    }
    if (g.index) {
      const size_t ic = g.index->count();
      idx.reserve(idx.size() + ic);
      for (size_t i = 0; i + 2 < ic; i += 3) {
        const uint32_t i0 = base + static_cast<uint32_t>(g.index->at(i));
        const uint32_t i1 = base + static_cast<uint32_t>(g.index->at(i + 1));
        const uint32_t i2 = base + static_cast<uint32_t>(g.index->at(i + 2));
        idx.push_back(i0);
        idx.push_back(flip ? i2 : i1);
        idx.push_back(flip ? i1 : i2);
      }
    } else {
      idx.reserve(idx.size() + vc);
      for (size_t i = 0; i + 2 < vc; i += 3) {
        const uint32_t i0 = base + static_cast<uint32_t>(i);
        const uint32_t i1 = base + static_cast<uint32_t>(i + 1);
        const uint32_t i2 = base + static_cast<uint32_t>(i + 2);
        idx.push_back(i0);
        idx.push_back(flip ? i2 : i1);
        idx.push_back(flip ? i1 : i2);
      }
    }
  }
  auto out = make<BufferGeometry>();
  out->setAttribute("position", attr(std::move(pos), 3));
  out->setAttribute("normal", attr(std::move(nor), 3));
  if (anyUv && !uv.empty()) out->setAttribute("uv", attr(std::move(uv), 2));
  if (anyCol && !col.empty()) out->setAttribute("color", attr(std::move(col), 3));
  out->setIndex(idx);
  out->computeBoundingSphere();
  return out;
}

}  // namespace

const std::vector<std::string>& propKinds() {
  // (never destroyed: asked for while the program ends, too)
  static const auto* kinds = new std::vector<std::string>{"lamp", "mirror", "bollard", "bench", "bin"};
  return *kinds;
}

double propHeight(const std::string& kind) { return kind == "lamp" ? 7.3 : kind == "mirror" ? 3.2 : kind == "bollard" ? 0.95 : kind == "bench" ? 0.95 : kind == "bin" ? 1.05 : 1.2; }

double propPost(const std::string& kind) { return kind == "lamp" ? 0.09 : kind == "mirror" ? 0.05 : kind == "bollard" ? 0.08 : kind == "bin" ? 0.2 : kind == "bench" ? 0.5 : 0; }

std::vector<std::array<double, 4>> deduplicateLamps(const std::vector<std::array<double, 4>>& lamps, double minSpacing) {
  const double minSq = minSpacing * minSpacing;
  std::vector<std::array<double, 4>> kept;
  kept.reserve(lamps.size());
  const double cell = std::max(1.0, minSpacing);
  std::unordered_map<int64_t, std::vector<size_t>> grid;
  auto cellKey = [](int64_t gx, int64_t gz) -> int64_t { return (gx << 32) ^ (gz & 0xFFFFFFFFLL); };
  for (const auto& l : lamps) {
    const int64_t gx = static_cast<int64_t>(std::floor(l[0] / cell));
    const int64_t gz = static_cast<int64_t>(std::floor(l[2] / cell));
    bool clash = false;
    for (int64_t dx = -1; dx <= 1 && !clash; dx++) {
      for (int64_t dz = -1; dz <= 1 && !clash; dz++) {
        auto it = grid.find(cellKey(gx + dx, gz + dz));
        if (it == grid.end()) continue;
        for (size_t idx : it->second) {
          const auto& k = kept[idx];
          const double ddx = l[0] - k[0];
          const double ddz = l[2] - k[2];
          if (ddx * ddx + ddz * ddz < minSq) {
            clash = true;
            break;
          }
        }
      }
    }
    if (!clash) {
      const size_t newIdx = kept.size();
      kept.push_back(l);
      grid[cellKey(gx, gz)].push_back(newIdx);
    }
  }
  return kept;
}

double treeWidth(int kind, double h, double r) {
  if (kind != 0) return h * (0.85 + 0.4 * r);
  const double crown = jsMin(14, 0.6 * h + 2.2) * (0.9 + 0.2 * r);
  return jsMax(h * 0.85, crown / 0.6);
}

PropRenderer::TreeGeometries PropRenderer::treeGeometries() {
  const auto trunk = [](double h, double r) -> GeometryPtr {
    return colored(cylinderGeometry(r * 0.7, r, h, 5, 1, true)->translate(0, h / 2, 0).shared_from_this(), 0x4a3b2c);
  };
  const auto blob = [](double y, double rx, double ry, int detail, uint32_t color) -> GeometryPtr {
    return colored(icosahedronGeometry(1, detail)->scale(rx, ry, rx).translate(0, y, 0).shared_from_this(), color, 0.35);
  };
  const auto cone = [](double y0, double y1, double r, uint32_t color, int sides) -> GeometryPtr {
    return colored(coneGeometry(r, y1 - y0, sides, 1, true)->translate(0, (y0 + y1) / 2, 0).shared_from_this(), color, 0.3);
  };
  TreeGeometries geos;
  geos.hi = {
      // (broadleaf: drawn wider than high – treeWidth – so its trunk is slim in the unit shape)
      merged({trunk(0.42, 0.02), blob(0.66, 0.3, 0.34, 1, 0x4c7a36)}),
      merged({trunk(0.2, 0.03), cone(0.14, 0.62, 0.23, 0x2f5a34, 7), cone(0.42, 1.0, 0.16, 0x356338, 7)}),
      merged({blob(0.5, 0.62, 0.5, 1, 0x4f7a3a)}),
      merged({trunk(0.5, 0.04), blob(0.72, 0.36, 0.3, 1, 0x5d8c3d)}),
  };
  geos.lo = {
      merged({blob(0.6, 0.3, 0.4, 0, 0x4c7a36)}),
      merged({cone(0.1, 1.0, 0.21, 0x31603a, 5)}),
      merged({blob(0.5, 0.62, 0.5, 0, 0x4f7a3a)}),
      merged({blob(0.68, 0.36, 0.33, 0, 0x5d8c3d)}),
  };
  return geos;
}

PropRenderer::PropRenderer()
    : geos_(treeGeometries()),
      lampGeo_(lampGeometry()),
      lampMat_(lambert({.vertexColors = true})),
      glassGeo_(glassGeometry()),
      poolGeo_(poolGeometry()),
      coneGeo_(lampConeGeometry()),
      coronaGeo_(lampCoronaGeometry()),
      glassMat_(basic({.color = Color(0x8c8c86), .toneMapped = false})),
      poolMat_(basic({.vertexColors = true,
                      .transparent = true,
                      .depthWrite = false,
                      .toneMapped = false,
                      .blending = Blending::Additive,
                      .polygonOffset = true,
                      .polygonOffsetFactor = -2,
                      .polygonOffsetUnits = -4})),
      coneMat_(lampConeMaterial(uConeIntensity_, uConeHaze_)),
      coronaMat_(lampCoronaMaterial(uCoronaIntensity_)) {
  thingGeos_ = {{"mirror", mirrorGeometry()}, {"bollard", bollardGeometry()}, {"bench", benchGeometry()}, {"bin", binGeometry()}};
  for (int i = 0; i < 4; i++) treeMats_.push_back(lambert({.vertexColors = true}));
  // (2.6.13 lane trees: a tree whose model is not here yet is drawn as the stock tree of its kind)
  treeModels.stock = [this](int kind) { return std::pair<GeometryPtr, MaterialPtr>(geos_.hi[static_cast<size_t>(std::clamp(kind, 0, 3))], treeMats_[static_cast<size_t>(std::clamp(kind, 0, 3))]); };
  lookAutoMap()[this] = LookAutoState{lookNear, lookRadius, false, lookNear, lookRadius};
}

void PropRenderer::setSeason(const std::function<void(Material&, TreeMaterialKind)>& patch) {
  patch(*treeMats_[0], TreeMaterialKind::Deciduous);
  patch(*treeMats_[1], TreeMaterialKind::Evergreen);
  patch(*treeMats_[2], TreeMaterialKind::Deciduous);
  patch(*treeMats_[3], TreeMaterialKind::Orchard);
}

void PropRenderer::setShadows(bool on) {
  if (shadows_ == on) return;
  shadows_ = on;
  treeModels.setShadows(on);  // (2.6.13 / 2.7.0 lane trees)
  const bool effShad = on && !transparentTrees_;
  for (auto& p : perTile_)
    for (TreeMesh& t : p.second.trees) t.mesh->castShadow = effShad;
}

void PropRenderer::setTreeTransparency(bool on) {
  if (transparentTrees_ == on) return;
  transparentTrees_ = on;
  for (const MaterialPtr& m : treeMats_) {
    if (!m) continue;
    m->transparent = on;
    m->opacity = on ? 0.36 : 1.0;
    m->depthWrite = !on;
    m->needsUpdate();
  }
  const bool effShad = shadows_ && !transparentTrees_;
  for (auto& p : perTile_)
    for (TreeMesh& t : p.second.trees) t.mesh->castShadow = effShad;
  treeModels.setTransparent(on);
}

void PropRenderer::setTreeHeightScale(double scale) {
  const double clamped = std::clamp(std::isfinite(scale) ? scale : 1.0, 0.25, 2.5);
  if (std::abs(treeHeightScale_ - clamped) < 1e-4) return;
  treeHeightScale_ = clamped;
  Matrix4 m4;
  for (auto& [key, tileProps] : perTile_) {
    (void)key;
    for (TreeMesh& tm : tileProps.trees) {
      if (!tm.mesh) continue;
      const int n = static_cast<int>(tm.baseH.size());
      for (int i = 0; i < n; ++i) {
        tm.mesh->getMatrixAt(i, m4);
        m4.elements[5] = static_cast<double>(tm.baseH[static_cast<size_t>(i)]) * treeHeightScale_;
        tm.mesh->setMatrixAt(i, m4);
      }
      tm.mesh->instanceMatrix->needsUpdate();
      tm.mesh->computeBoundingSphere();
    }
  }
  treeModels.setHeightScale(clamped);
}

std::optional<PropRenderer::TreeHit> PropRenderer::pickTreeAlong(double ox, double oy, double oz, double dx, double dy, double dz, double maxDist) const {
  if (primitive || density <= 0.001) return std::nullopt;
  const double dl = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (!(dl > 1e-6)) return std::nullopt;
  const double ux = dx / dl, uy = dy / dl, uz = dz / dl;
  TreeHit best;
  bool found = false;
  // 1. Check Poly Haven / replaced 3D tree models first
  TreeModelRenderer::PickHit mhit;
  if (treeModels.pickAlong(ox, oy, oz, ux, uy, uz, maxDist, mhit)) {
    best = TreeHit{mhit.dist, mhit.x, mhit.y, mhit.z, mhit.h};
    found = true;
  }
  // 2. Check procedural stock trees across loaded tiles
  for (const auto& [key, tp] : perTile_) {
    (void)key;
    if (std::hypot(tp.cx - ox, tp.cz - oz) > maxDist + 450.0) continue;
    for (const TileProps::StockTree& st : tp.stockTrees) {
      const double h = std::max(1.5, static_cast<double>(st.h) * treeHeightScale_);
      const double rad = std::clamp(treeWidth(st.kind, st.h, 0.5) * 0.42, 1.1, 6.5);
      const double cy = static_cast<double>(st.y) + h * 0.52;
      const double vx = static_cast<double>(st.x) - ox;
      const double vy = cy - oy;
      const double vz = static_cast<double>(st.z) - oz;
      const double along = vx * ux + vy * uy + vz * uz;
      if (along < 0.5 || along > maxDist || along > best.dist + rad) continue;
      const double rx = ox + ux * along;
      const double ry = oy + uy * along;
      const double rz = oz + uz * along;
      const double clampedY = std::clamp(ry, static_cast<double>(st.y), static_cast<double>(st.y) + h);
      const double crownFrac = (clampedY - static_cast<double>(st.y)) / h;
      const double effRad = crownFrac < 0.25 ? std::max(0.7, rad * 0.38) : rad;
      if (std::hypot(rx - static_cast<double>(st.x), rz - static_cast<double>(st.z)) <= effRad &&
          std::abs(ry - clampedY) <= std::max(1.0, effRad * 0.65)) {
        const double hitDist = std::max(0.1, along - effRad * 0.5);
        if (hitDist < best.dist) {
          best = TreeHit{hitDist, st.x, st.y, st.z, h};
          found = true;
        }
      }
    }
  }
  return found ? std::optional<TreeHit>(best) : std::nullopt;
}

void PropRenderer::forEachTreeInBox(
    double minX, double minZ, double maxX, double maxZ,
    const std::function<void(double x, double baseY, double z, double h, double crownR)>& fn) const {
  if (!fn || primitive || density <= 0.001) return;
  treeModels.forEachTreeInBox(minX, minZ, maxX, maxZ, fn);
  const double cx = 0.5 * (minX + maxX);
  const double cz = 0.5 * (minZ + maxZ);
  const double halfSpan = std::hypot(0.5 * (maxX - minX), 0.5 * (maxZ - minZ)) + 450.0;
  for (const auto& [key, tp] : perTile_) {
    (void)key;
    if (std::hypot(tp.cx - cx, tp.cz - cz) > halfSpan) continue;
    for (const TileProps::StockTree& st : tp.stockTrees) {
      if (st.x < minX || st.x > maxX || st.z < minZ || st.z > maxZ) continue;
      const double h = std::max(1.5, static_cast<double>(st.h) * treeHeightScale_);
      const double rad = std::clamp(treeWidth(st.kind, st.h, 0.5) * 0.44, 1.2, 6.8);
      fn(st.x, st.y, st.z, h, rad);
    }
  }
}

void PropRenderer::add(LoadedTile& tile) {
  auto group = make<Group>();
  TileProps props;
  props.group = group;
  const double tileCx = tile.header.cx;
  const double tileYBase = tile.header.yBase;
  const double tileCz = tile.header.cz;
  props.cx = tileCx;
  props.yBase = tileYBase;
  props.cz = tileCz;
  const SectionArray* treesSection = tile.data.get("trees");
  if (treesSection) {
    const std::vector<float>& trees = treesSection->f32;
    const size_t n = trees.size() / 5;
    // shuffle once so that drawing only the first k instances thins the stand evenly
    std::vector<uint32_t> order(n);
    for (size_t i = 0; i < n; i++) order[i] = static_cast<uint32_t>(i);
    for (size_t i = n; i-- > 1;) {
      const size_t j = static_cast<size_t>(std::floor(hash01(static_cast<double>(i) * 7919 + tile.header.ix * 31 + tile.header.iz) * static_cast<double>(i + 1)));
      const uint32_t t = order[i];
      order[i] = order[j];
      order[j] = t;
    }
    // 2.2: a tree a patch of the world editor planted (tilefmt.h UnpackedTile::treeIds: -2 and below) comes first –
    // on the lower graphics levels, and far away, only the first share of a tile's trees is drawn, and a tree
    // somebody planted on purpose is to be among them
    {
      const std::vector<int32_t>& ids = tile.data.treeIds;
      if (ids.size() == n) std::stable_partition(order.begin(), order.end(), [&ids](uint32_t i) { return ids[i] <= -2; });
    }
    // (a kind that is none of the four has no mesh: such a tree is not drawn)
    const auto kindOf = [&trees](size_t i) { return jsInt32(trees[i * 5 + 4]); };
    props.stockTrees.reserve(n);
    int counts[4] = {0, 0, 0, 0};
    for (size_t i = 0; i < n; i++) {
      if (treeSkip && treeSkip(trees[i * 5], trees[i * 5 + 2])) continue;
      const int kind = kindOf(i);
      if (kind >= 0 && kind < 4) {
        counts[kind]++;
        props.stockTrees.push_back({trees[i * 5], trees[i * 5 + 1], trees[i * 5 + 2], trees[i * 5 + 3], kind});
      }
    }
    Matrix4 m4;
    Quaternion q;
    const Vector3 up(0, 1, 0);
    Color col;
    for (int kind = 0; kind < 4; kind++) {
      if (!counts[kind]) continue;
      auto mesh = make<InstancedMesh>(geos_.hi[static_cast<size_t>(kind)], treeMats_[static_cast<size_t>(kind)], counts[kind]);
      mesh->position.set(tileCx, tileYBase, tileCz);
      mesh->updateMatrix();
      int k = 0;
      std::vector<float> baseH;
      baseH.reserve(static_cast<size_t>(counts[kind]));
      for (size_t oi = 0; oi < n; oi++) {
        const size_t i = order[oi];
        if (kindOf(i) != kind || (treeSkip && treeSkip(trees[i * 5], trees[i * 5 + 2]))) continue;
        const double h = trees[i * 5 + 3];
        baseH.push_back(static_cast<float>(h));
        const double r = hash01(static_cast<double>(i) * 13 + kind);
        q.setFromAxisAngle(up, r * 6.283);
        const double wide = treeWidth(kind, h, hash01(static_cast<double>(i) * 29 + 5));
        m4.compose(Vector3(trees[i * 5] - tileCx, trees[i * 5 + 1] - 0.15 - tileYBase, trees[i * 5 + 2] - tileCz), q, Vector3(wide, h * treeHeightScale_, wide));
        mesh->setMatrixAt(k, m4);
        const double v = 0.82 + 0.36 * hash01(static_cast<double>(i) * 3 + 11);
        col.setRGB(v * (0.94 + 0.12 * r), v, v * (0.9 + 0.1 * r));
        mesh->setColorAt(k, col);
        k++;
      }
      mesh->instanceMatrix->needsUpdate();
      if (mesh->instanceColor) mesh->instanceColor->needsUpdate();
      mesh->computeBoundingSphere();
      mesh->castShadow = shadows_ && !transparentTrees_;
      mesh->name = "trees" + std::to_string(kind);
      group->add(mesh);
      props.trees.push_back({mesh, kind, counts[kind], std::move(baseH)});
    }
  }
  std::vector<const TileObject*> lamps;
  for (const TileObject& o : tile.header.objects) {
    if (o.k != "lamp" || patch::hasModel(o)) continue;
    // Skip procedural lamps inside landmark clear zones / custom plazas.
    const bool skippedByZone = (lampSkip && lampSkip(o.x, o.z)) || (treeSkip && treeSkip(o.x, o.z));
    if (skippedByZone) continue;
    // Global cross-tile spatial-hash deduplication against already-placed lamps (>= MIN_LAMP_SPACING_M).
    const double minSq = MIN_LAMP_SPACING_M * MIN_LAMP_SPACING_M;
    bool clash = false;
    for (const auto& [otherKey, otherProps] : perTile_) {
      if (std::hypot(otherProps.cx - o.x, otherProps.cz - o.z) > 1500.0) continue;
      for (const auto& q : otherProps.lampXZ) {
        const double dx = o.x - q[0];
        const double dz = o.z - q[1];
        if (dx * dx + dz * dz < minSq) {
          clash = true;
          break;
        }
      }
      if (clash) break;
    }
    if (clash) continue;
    // Deduplicate within this tile as well.
    bool localClash = false;
    for (const TileObject* prev : lamps) {
      const double dx = o.x - prev->x;
      const double dz = o.z - prev->z;
      if (dx * dx + dz * dz < minSq) {
        localClash = true;
        break;
      }
    }
    if (localClash) continue;
    lamps.push_back(&o);
  }
  if (!lamps.empty()) {
    auto mesh = make<InstancedMesh>(lampGeo_, lampMat_, static_cast<int>(lamps.size()));
    mesh->position.set(tileCx, tileYBase, tileCz);
    mesh->updateMatrix();
    Matrix4 m4;
    Quaternion q;
    const Vector3 up(0, 1, 0);
    for (size_t i = 0; i < lamps.size(); i++) {
      const TileObject& l = *lamps[i];
      q.setFromAxisAngle(up, l.yaw.value_or(0));
      m4.compose(Vector3(l.x - tileCx, objectY(l) - tileYBase, l.z - tileCz), q, Vector3(1, 1, 1));  // (2.6 lane p: its height above the ground)
      mesh->setMatrixAt(static_cast<int>(i), m4);
    }
    mesh->instanceMatrix->needsUpdate();
    mesh->computeBoundingSphere();
    mesh->name = "lamps";
    group->add(mesh);
    props.stock.emplace_back("lamp", mesh);  // (2.6.x lane look, look-2)
    // 2.2.3 / 2.7.1: lamp glass, road light pool, 3D Fresnel downward volumetric cone, and luminaire glow corona
    auto glass = make<InstancedMesh>(glassGeo_, glassMat_, static_cast<int>(lamps.size()));
    auto pools = make<InstancedMesh>(poolGeo_, poolMat_, static_cast<int>(lamps.size()));
    auto cones = make<InstancedMesh>(coneGeo_, coneMat_, static_cast<int>(lamps.size()));
    auto coronas = make<InstancedMesh>(coronaGeo_, coronaMat_, static_cast<int>(lamps.size()));
    glass->position.set(tileCx, tileYBase, tileCz);
    glass->updateMatrix();
    pools->position.set(tileCx, tileYBase, tileCz);
    pools->updateMatrix();
    // cones and coronas are children of pools, so they inherit pools' tile-local position.
    const Vector3 head(0, 7.12, -1.3);
    for (size_t i = 0; i < lamps.size(); i++) {
      Matrix4 m;
      mesh->getMatrixAt(static_cast<int>(i), m);
      glass->setMatrixAt(static_cast<int>(i), m);
      pools->setMatrixAt(static_cast<int>(i), m);
      cones->setMatrixAt(static_cast<int>(i), m);
      coronas->setMatrixAt(static_cast<int>(i), m);
      Vector3 headWorld = head.clone().applyMatrix4(m);
      headWorld.x += tileCx;
      headWorld.y += tileYBase;
      headWorld.z += tileCz;
      props.heads.push_back(headWorld);
      props.lampXZ.push_back({lamps[i]->x, lamps[i]->z});
    }
    for (const std::shared_ptr<InstancedMesh>& x : {glass, pools, cones, coronas}) {
      x->instanceMatrix->needsUpdate();
      x->computeBoundingSphere();
    }
    glass->name = "lamp glass";
    pools->name = "lamp light";
    cones->name = "lamp volumetric cones";
    coronas->name = "lamp coronas";
    // (after the road and its markings, like the headlights' pool)
    pools->renderOrder = 2;
    pools->visible = poolsShown_;
    cones->renderOrder = 4;
    cones->visible = conesShown_;
    coronas->renderOrder = 5;
    coronas->frustumCulled = false;
    coronas->visible = coronasShown_;
    pools->add(cones, coronas);
    group->add(glass, pools);
    props.glass = glass;
    props.pools = pools;
    props.cones = cones;
    props.coronas = coronas;
  }
  // 2.2: the other small things (a tile of the map build has none: the world editor's patches place them)
  for (const auto& [kind, geo] : thingGeos_) {
    std::vector<const TileObject*> mine;
    for (const TileObject& o : tile.header.objects)
      if (o.k == kind && !patch::hasModel(o)) mine.push_back(&o);
    if (mine.empty()) continue;
    auto mesh = make<InstancedMesh>(geo, lampMat_, static_cast<int>(mine.size()));
    mesh->position.set(tileCx, tileYBase, tileCz);
    mesh->updateMatrix();
    Matrix4 m4;
    Quaternion q;
    const Vector3 up(0, 1, 0);
    for (size_t i = 0; i < mine.size(); i++) {
      // --- 2.6 lane p: a thing of the game's own shapes in 3D too – lifted, tipped, sized ---
      const std::array<double, 3> size = objectScale(*mine[i]);
      q.setFromEuler(Euler(mine[i]->pitch.value_or(0), mine[i]->yaw.value_or(0), mine[i]->roll.value_or(0), Euler::YXZ));
      m4.compose(Vector3(mine[i]->x - tileCx, objectY(*mine[i]) - tileYBase, mine[i]->z - tileCz), q, Vector3(size[0], size[1], size[2]));
      // --- 2.6 lane p: end ---
      mesh->setMatrixAt(static_cast<int>(i), m4);
    }
    mesh->instanceMatrix->needsUpdate();
    mesh->computeBoundingSphere();
    mesh->name = "objects:" + kind;
    group->add(mesh);
    props.stock.emplace_back(kind, mesh);  // (2.6.x lane look, look-2)
  }
  // 2.3 (editor B4): the things drawn with an imported model – a model placed as a thing, or a lamp, a bench … whose
  // model was replaced (render/assetmodels.h: the model's meshes shared, a stand-in until its bytes are here)
  for (const TileObject& o : tile.header.objects) {
    if (!patch::hasModel(o)) continue;
    if (patch::isTreeModel(o)) continue;  // (2.6.13 lane trees: drawn with the trees – treeModels, below)
    // --- 2.6 lane t --- (the pictures a thing put on its model's materials: TileObject::tex, render/assetmodels.h)
    ObjectPtr m = AssetModels::get().instance(o.a.value_or(""), o.tex ? &*o.tex : nullptr);
    // --- lane t: end ---
    // --- 2.6 lane p: where it is in 3D – above the ground, tipped, sized along each of its axes (world/tilefmt.h) ---
    const std::array<double, 3> size = objectScale(o);
    m->position.set(o.x, objectY(o), o.z);
    m->rotation.set(o.pitch.value_or(0), o.yaw.value_or(0), o.roll.value_or(0), Euler::YXZ);
    m->scale.set(size[0], size[1], size[2]);
    // --- 2.6 lane p: end ---
    m->name = "objects:model";
    group->add(m);
  }
  for (const TileObject& o : tile.header.objects)
    if (patch::isTreeModel(o)) props.manualTreeObjs.push_back(o);
  syncTileLookTrees(tile.key, props);
  parked.add(tile, group);
  tile.group->add(group);
  perTile_[tile.key] = std::move(props);
  propTileRev_++;
  lookDirty_ = true;  // (2.6.x lane look, look-2)
  lookTreesDirty_ = true;
}

void PropRenderer::remove(const LoadedTile& tile) {
  auto p = perTile_.find(tile.key);
  if (p == perTile_.end()) return;
  parked.remove(tile);
  treeModels.remove(tile.key);  // (2.6.13 lane trees)
  if (p->second.group && tile.group) tile.group->remove(p->second.group);
  for (TreeMesh& t : p->second.trees) t.mesh->dispose();
  if (p->second.cones) p->second.cones->dispose();
  if (p->second.coronas) p->second.coronas->dispose();
  for (const ObjectPtr& c : p->second.group->children)
    if (c->type == ObjectType::InstancedMesh) static_cast<InstancedMesh&>(*c).dispose();
  perTile_.erase(p);
  destroyedProps_.erase(
      std::remove_if(destroyedProps_.begin(), destroyedProps_.end(),
                     [&](const DestroyedProp& d) { return d.tileKey == tile.key || d.mesh.expired(); }),
      destroyedProps_.end());
  propTileRev_++;
  lookDirty_ = true;  // (2.6.x lane look, look-2)
  lookTreesDirty_ = true;
}

bool PropRenderer::isDestroyedPropAt(const InstancedMesh* mesh, int index) const {
  if (!mesh) return false;
  for (const DestroyedProp& d : destroyedProps_) {
    if (d.index == index && d.mesh.lock().get() == mesh) return true;
  }
  return false;
}

bool PropRenderer::hidePropNear(const std::string& tileKey, double x, double z, const std::string& kind, double maxDist) {
  auto it = perTile_.find(tileKey);
  if (it == perTile_.end()) return false;
  TileProps& tp = it->second;
  const Matrix4 zero = Matrix4().makeScale(0, 0, 0);
  const double maxD2 = maxDist * maxDist;

  if (kind == "tree") {
    bool hidAny = treeModels.hideNear(tileKey, x, z, maxDist);
    Matrix4 m;
    double bestD2 = maxD2;
    std::shared_ptr<InstancedMesh> bestMesh;
    int bestIdx = -1;
    Matrix4 bestWas;
    for (TreeMesh& tm : tp.trees) {
      if (!tm.mesh) continue;
      const double mx = tm.mesh->position.x;
      const double mz = tm.mesh->position.z;
      for (int i = 0; i < tm.total; ++i) {
        if (isDestroyedPropAt(tm.mesh.get(), i)) continue;
        tm.mesh->getMatrixAt(i, m);
        const double ddx = (m.elements[12] + mx) - x;
        const double ddz = (m.elements[14] + mz) - z;
        const double d2 = ddx * ddx + ddz * ddz;
        if (d2 <= bestD2) {
          bestD2 = d2;
          bestMesh = tm.mesh;
          bestIdx = i;
          bestWas = m;
        }
      }
    }
    if (bestMesh && bestIdx >= 0) {
      bestMesh->setMatrixAt(bestIdx, zero);
      bestMesh->instanceMatrix->needsUpdate();
      destroyedProps_.push_back(DestroyedProp{tileKey, kind, x, z, bestMesh, bestIdx, bestWas, {}, {}, {}, {}});
      hidAny = true;
    }
    return hidAny;
  }

  Matrix4 m;
  double bestD2 = maxD2;
  std::shared_ptr<InstancedMesh> bestMesh;
  int bestIdx = -1;
  Matrix4 bestWas;
  for (const auto& [sk, mesh] : tp.stock) {
    if (sk != kind || !mesh) continue;
    const double mx = mesh->position.x;
    const double mz = mesh->position.z;
    for (int i = 0; i < mesh->count; ++i) {
      if (isDestroyedPropAt(mesh.get(), i)) continue;
      mesh->getMatrixAt(i, m);
      double wx = m.elements[12] + mx;
      double wz = m.elements[14] + mz;
      // If `lookChoose` currently hid this stock instance for a Poly Haven model, inspect its saved transform.
      Matrix4 orig = m;
      if (m.elements[0] == 0.0 && m.elements[5] == 0.0 && m.elements[10] == 0.0) {
        bool foundHidden = false;
        for (const Hidden& h : hidden_) {
          if (h.index == i && h.mesh.lock().get() == mesh.get()) {
            orig = h.was;
            wx = orig.elements[12] + mx;
            wz = orig.elements[14] + mz;
            foundHidden = true;
            break;
          }
        }
        if (!foundHidden) continue;
      }
      const double ddx = wx - x;
      const double ddz = wz - z;
      const double d2 = ddx * ddx + ddz * ddz;
      if (d2 <= bestD2) {
        bestD2 = d2;
        bestMesh = mesh;
        bestIdx = i;
        bestWas = orig;
      }
    }
  }
  if (!bestMesh || bestIdx < 0) return false;
  bestMesh->setMatrixAt(bestIdx, zero);
  bestMesh->instanceMatrix->needsUpdate();
  DestroyedProp rec{tileKey, kind, x, z, bestMesh, bestIdx, bestWas, {}, {}, {}, {}};
  if (kind == "lamp") {
    if (tp.glass && bestIdx < tp.glass->count) {
      tp.glass->setMatrixAt(bestIdx, zero);
      tp.glass->instanceMatrix->needsUpdate();
      rec.lampGlass = tp.glass;
    }
    if (tp.pools && bestIdx < tp.pools->count) {
      tp.pools->setMatrixAt(bestIdx, zero);
      tp.pools->instanceMatrix->needsUpdate();
      rec.lampPools = tp.pools;
    }
    if (tp.cones && bestIdx < tp.cones->count) {
      tp.cones->setMatrixAt(bestIdx, zero);
      tp.cones->instanceMatrix->needsUpdate();
      rec.lampCones = tp.cones;
    }
    if (tp.coronas && bestIdx < tp.coronas->count) {
      tp.coronas->setMatrixAt(bestIdx, zero);
      tp.coronas->instanceMatrix->needsUpdate();
      rec.lampCoronas = tp.coronas;
    }
  }
  destroyedProps_.push_back(std::move(rec));
  lookDirty_ = true;  // Immediately strip any Poly Haven replacement model sitting over this destroyed prop.
  return true;
}

void PropRenderer::restoreDestroyedProps() {
  for (const DestroyedProp& d : destroyedProps_) {
    if (auto mesh = d.mesh.lock()) {
      mesh->setMatrixAt(d.index, d.was);
      mesh->instanceMatrix->needsUpdate();
    }
    if (auto g = d.lampGlass.lock()) {
      g->setMatrixAt(d.index, d.was);
      g->instanceMatrix->needsUpdate();
    }
    if (auto p = d.lampPools.lock()) {
      p->setMatrixAt(d.index, d.was);
      p->instanceMatrix->needsUpdate();
    }
    if (auto c = d.lampCones.lock()) {
      c->setMatrixAt(d.index, d.was);
      c->instanceMatrix->needsUpdate();
    }
    if (auto r = d.lampCoronas.lock()) {
      r->setMatrixAt(d.index, d.was);
      r->instanceMatrix->needsUpdate();
    }
  }
  destroyedProps_.clear();
  treeModels.restoreHidden();
  lookDirty_ = true;
}

void PropRenderer::setNight(double dark, bool pools, int detail, double visibility) {
  // (on from dusk: a little after the headlights would be wanted, fully at night)
  const double on = std::clamp((dark - 0.05) / 0.45, 0.0, 1.0);
  lampsOn_ = on;
  const double haze = std::clamp((520.0 - visibility) / 440.0, 0.0, 1.0);
  // the glass: grey by day, warm bright sodium/LED white at night
  glassMat_->color.setRGB(0.26 + 0.74 * on, 0.26 + 0.65 * on, 0.25 + 0.44 * on);
  // Keep strong warm pool on low/medium (no 3D PointLights), and softer balanced fill on high/ultra/nomercy where real 3D PointLights illuminate the road
  const double poolScale = detail >= 3 ? 0.44 : 1.08;
  poolMat_->color.setRGB(0.36 * poolScale * on, 0.27 * poolScale * on, 0.16 * poolScale * on);
  const double coneBoost = detail >= 5 ? 1.12 : (detail >= 4 ? 1.0 : 0.85);
  uConeHaze_->value = haze;
  uConeIntensity_->value = on * (0.075 + 0.20 * haze) * coneBoost;
  uCoronaIntensity_->value = on * (detail >= 3 ? 0.85 : 0.72) * (1.0 + 0.22 * haze);

  const bool shownPools = pools && on > 0.01;
  const bool shownCones = pools && detail >= 2 && on > 0.01;
  const bool shownCoronas = pools && detail >= 1 && on > 0.01;
  if (shownPools == poolsShown_ && shownCones == conesShown_ && shownCoronas == coronasShown_) return;
  poolsShown_ = shownPools;
  conesShown_ = shownCones;
  coronasShown_ = shownCoronas;
  for (auto& p : perTile_) {
    if (p.second.pools) p.second.pools->visible = shownPools;
    if (p.second.cones) p.second.cones->visible = shownCones;
    if (p.second.coronas) p.second.coronas->visible = shownCoronas;
  }
}

std::vector<Vector3> PropRenderer::lampsNear(double x, double z, size_t max, double radius) const {
  std::vector<std::pair<double, Vector3>> found;
  for (const auto& entry : perTile_) {
    const TileProps& p = entry.second;
    if (p.heads.empty() || std::hypot(p.cx - x, p.cz - z) > radius + 400) continue;
    for (const Vector3& h : p.heads) {
      const double d = std::hypot(h.x - x, h.z - z);
      if (d < radius) found.emplace_back(d, h);
    }
  }
  std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<Vector3> out;
  for (size_t i = 0; i < found.size() && i < max; i++) out.push_back(found[i].second);
  return out;
}

void PropRenderer::update(double x, double z, double fx, double fz) {
  // (the low preset draws a fifth of the trees: its parked cars are plain boxes)
  parked.detail = !primitive && density >= 0.5;
  parked.update(x, z);
  const double sdx = x - stockLodX_;
  const double sdz = z - stockLodZ_;
  if (stockLodRev_ != propTileRev_ || stockLodPrimitive_ != primitive || stockLodCinema_ != cinemaNoThinning ||
      std::abs(stockLodDensity_ - density) > 1e-6 || (sdx * sdx + sdz * sdz) > 16.0) {
    stockLodRev_ = propTileRev_;
    stockLodPrimitive_ = primitive;
    stockLodCinema_ = cinemaNoThinning;
    stockLodDensity_ = density;
    stockLodX_ = x;
    stockLodZ_ = z;
    for (auto& entry : perTile_) {
      TileProps& p = entry.second;
      const double d = std::hypot(p.cx - x, p.cz - z);
      const bool near = cinemaNoThinning || d < 420;
      const double frac = cinemaNoThinning ? density : (d < 420 ? 1 : d < 800 ? 0.55 : d < 1200 ? 0.3 : 0.16) * density;
      for (TreeMesh& t : p.trees) {
        const GeometryPtr& geo = near ? geos_.hi[static_cast<size_t>(t.kind)] : geos_.lo[static_cast<size_t>(t.kind)];
        if (t.mesh->geometry != geo) t.mesh->geometry = geo;
        t.mesh->count = (primitive || density <= 0.001) ? 0 : static_cast<int>(jsMax(1, jsMin(t.total, jsRound(t.total * frac))));
      }
      for (const auto& [kind, mesh] : p.stock)
        if (mesh) mesh->visible = !primitive;
    }
  }
  // --- 2.8.0: check if any automatic Poly Haven tree models newly finished building ---
  bool treeReadyChanged = false;
  for (int k = 0; k < 4; k++) {
    bool nowReady = false;
    if (!lookTreeAssets_[static_cast<size_t>(k)].empty()) {
      AssetModels::get().touch(lookTreeAssets_[static_cast<size_t>(k)]);
      if (!AssetModels::get().ready(lookTreeAssets_[static_cast<size_t>(k)])) (void)AssetModels::get().instance(lookTreeAssets_[static_cast<size_t>(k)]);
      nowReady = AssetModels::get().ready(lookTreeAssets_[static_cast<size_t>(k)]);
    }
    if (nowReady != lookTreeReady_[static_cast<size_t>(k)]) {
      lookTreeReady_[static_cast<size_t>(k)] = nowReady;
      treeReadyChanged = true;
    }
  }
  for (size_t e = 0; e < lookBroadleafExtras_.size(); e++) {
    bool nowReady = false;
    const std::string& id = lookBroadleafExtras_[e];
    if (!id.empty()) {
      AssetModels::get().touch(id);
      if (!AssetModels::get().ready(id)) (void)AssetModels::get().instance(id);
      nowReady = AssetModels::get().ready(id);
    }
    if (e < lookBroadleafExtrasReady_.size() && nowReady != lookBroadleafExtrasReady_[e]) {
      lookBroadleafExtrasReady_[e] = nowReady;
      treeReadyChanged = true;
    }
  }
  if (treeReadyChanged || lookTreesDirty_) syncAllLookTrees();
  // --- 2.8.0: end ---
  treeModels.density = density;  // (2.6.13 / 2.7.0 lane trees)
  treeModels.update(x, z, fx, fz);
  // --- 2.6.x lane look (look-2) ---
  if (!look_.empty() || !hidden_.empty()) lookChoose(x, z);
  // --- lane look: end ---
}

// --- 2.6.x lane look (look-2): street furniture drawn with Poly Haven's models ---
void PropRenderer::setLookModels(std::vector<LookModel> models) {
  LookAutoState& st = lookAutoMap()[this];
  if (lookNear != st.lastAutoNear || std::abs(lookRadius - st.lastAutoRadius) > 0.5) st.explicitConfig = true;
  bool same = models.size() == look_.size();
  for (size_t i = 0; same && i < models.size(); i++)
    same = models[i].kind == look_[i].model.kind && models[i].asset == look_[i].model.asset && models[i].metres == look_[i].model.metres;
  if (same) return;
  for (LookKind& k : look_)
    for (auto& [mesh, at] : k.parts) {
      lookGroup->remove(mesh);
      mesh->dispose();
    }
  look_.clear();
  for (LookModel& m : models) {
    LookKind k;
    k.model = std::move(m);
    look_.push_back(std::move(k));
  }
  lookDirty_ = true;
}

size_t PropRenderer::lookShown() const {
  size_t n = 0;
  for (const LookKind& k : look_) n += k.shown;
  return n;
}

/**
 * The model's meshes as instanced meshes, each with its place in the model brought to the stock thing's frame: its
 * foot (the middle of its lowest tenth) at the origin, scaled to `metres` high, and a lamp turned so that its arm
 * (the middle of its highest sixth, seen from the foot) points along -z as the stock lamp's head does.
 */
bool PropRenderer::lookMake(LookKind& k) {
  if (!k.parts.empty()) return true;
  // (asking for an instance makes the model from its bytes – or has them fetched; until it is made: the stand-in, not used)
  ObjectPtr model = AssetModels::get().instance(k.model.asset);
  if (!AssetModels::get().ready(k.model.asset)) return false;
  model = AssetModels::get().instance(k.model.asset);
  model->updateMatrixWorld(true);
  std::vector<std::shared_ptr<Mesh>> meshes;
  model->traverse([&](Object3D& o) {
    if (o.type == ObjectType::Mesh) meshes.push_back(std::static_pointer_cast<Mesh>(o.shared_from_this()));
  });
  double lo = 1e18, hi = -1e18;
  const auto eachVertex = [&](const std::function<void(const Vector3&)>& fn) {
    Vector3 v;
    for (const auto& m : meshes) {
      const BufferAttribute* pos = m->geometry ? m->geometry->position().get() : nullptr;
      if (!pos) continue;
      for (size_t i = 0; i < pos->count(); i++) fn(v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(m->matrixWorld));
    }
  };
  eachVertex([&](const Vector3& v) {
    lo = std::min(lo, v.y);
    hi = std::max(hi, v.y);
  });
  if (meshes.empty() || !(hi > lo)) return false;
  const double H = hi - lo;
  double fx = 0, fz = 0, tx = 0, tz = 0;
  int nf = 0, nt = 0;
  eachVertex([&](const Vector3& v) {
    if (v.y < lo + 0.1 * H) fx += v.x, fz += v.z, nf++;
    if (v.y > hi - H / 6) tx += v.x, tz += v.z, nt++;
  });
  fx /= std::max(1, nf), fz /= std::max(1, nf), tx /= std::max(1, nt), tz /= std::max(1, nt);
  const double scale = k.model.metres > 0 ? k.model.metres / H : 1;
  // (a lamp: its arm towards -z; the turn that brings (tx - fx, tz - fz) there)
  const double turn = k.model.kind == "lamp" && std::hypot(tx - fx, tz - fz) > 0.05 * H ? std::atan2(tx - fx, tz - fz) - PI : 0;
  Matrix4 fix, t;
  fix.makeScale(scale, scale, scale).multiply(t.makeRotationY(-turn)).multiply(Matrix4().makeTranslation(-fx, -lo, -fz));

  // Count total model triangles and group submeshes by material
  // into a minimal number of GPU InstancedMesh objects (~1-2 draw calls instead of dozens).
  size_t modelTris = 0;
  std::vector<MaterialPtr> matOrder;
  std::unordered_map<const Material*, std::vector<std::pair<std::shared_ptr<Mesh>, Matrix4>>> byMat;
  for (const auto& m : meshes) {
    if (!m->geometry || !m->material) continue;
    const size_t cnt = m->geometry->index ? m->geometry->index->count()
                                          : (m->geometry->position() ? m->geometry->position()->count() : 0);
    modelTris += cnt / 3;
    const Material* key = m->material.get();
    if (!byMat.count(key)) matOrder.push_back(m->material);
    byMat[key].emplace_back(m, Matrix4().multiplyMatrices(fix, m->matrixWorld));
  }
  // Skip shadow-map rendering for heavy high-poly furniture (e.g. 30,600-tri Poly Haven street_lamp_01),
  // while letting lightweight bundled German LED street lamps (~356 tris) cast crisp shadows.
  const bool heavyModel = (modelTris > 2000);

  for (const MaterialPtr& mat : matOrder) {
    const auto& grp = byMat[mat.get()];
    if (grp.empty()) continue;
    GeometryPtr geo;
    Matrix4 partOffset;
    if (grp.size() == 1) {
      geo = grp[0].first->geometry;
      if (geo && !geo->boundingSphere) geo->computeBoundingSphere();
      partOffset = grp[0].second;
    } else {
      geo = mergeLookMaterialGroup(grp);
      // The fix * matrixWorld transform is already baked into the merged geometry
      partOffset.identity();
    }
    auto inst = make<InstancedMesh>(geo, mat, static_cast<int>(std::max<size_t>(1, lookNear)));
    inst->count = 0;
    inst->visible = false;
    inst->castShadow = !heavyModel;
    inst->receiveShadow = true;
    inst->frustumCulled = true;
    inst->boundingSphere = Sphere(Vector3(0, 0, 0), 0);
    inst->name = "look:" + k.model.kind;
    k.parts.emplace_back(inst, partOffset);
    lookGroup->add(inst);
  }
  return !k.parts.empty();
}

void PropRenderer::lookChoose(double x, double z) {
  LookAutoState& st = lookAutoMap()[this];
  if (lookNear != st.lastChosenNear || std::abs(lookRadius - st.lastChosenRadius) > 0.5) {
    lookDirty_ = true;
  }
  bool made = false;
  for (LookKind& k : look_) {
    if (!k.parts.empty() && k.parts[0].first && k.parts[0].first->capacity() < static_cast<int>(std::max<size_t>(1, lookNear))) {
      for (auto& [mesh, at] : k.parts) {
        lookGroup->remove(mesh);
        mesh->dispose();
      }
      k.parts.clear();
    }
    made = (k.parts.empty() && lookMake(k)) || made;
  }
  if (!made && !lookDirty_ && std::hypot(x - lookX_, z - lookZ_) < 6) return;
  lookDirty_ = false;
  lookX_ = x;
  lookZ_ = z;
  st.lastChosenNear = lookNear;
  st.lastChosenRadius = lookRadius;
  // the stock ones hidden before as they were
  for (const Hidden& h : hidden_)
    if (const auto mesh = h.mesh.lock()) {
      if (isDestroyedPropAt(mesh.get(), h.index)) continue;
      mesh->setMatrixAt(h.index, h.was);
      mesh->instanceMatrix->needsUpdate();
    }
  hidden_.clear();
  const double anchorX = std::floor(x / 500.0) * 500.0;
  const double anchorZ = std::floor(z / 500.0) * 500.0;
  lookGroup->position.set(anchorX, 0.0, anchorZ);
  lookGroup->updateMatrix();
  const Matrix4 none = Matrix4().makeScale(0, 0, 0);
  Matrix4 m, mRel, out;
  for (LookKind& k : look_) {
    k.shown = 0;
    if (k.parts.empty()) continue;
    struct Near {
      double d;
      std::shared_ptr<InstancedMesh> mesh;
      int index;
    };
    std::vector<Near> near;
    if (lookNear > 0 && lookRadius > 0) {
      for (auto& [key, p] : perTile_) {
        if (std::hypot(p.cx - x, p.cz - z) > lookRadius + 400) continue;
        for (const auto& [kind, mesh] : p.stock) {
          if (kind != k.model.kind || !mesh) continue;
          const double mx = mesh->position.x;
          const double mz = mesh->position.z;
          for (int i = 0; i < mesh->count; i++) {
            if (isDestroyedPropAt(mesh.get(), i)) continue;
            mesh->getMatrixAt(i, m);
            const double d = std::hypot((m.elements[12] + mx) - x, (m.elements[14] + mz) - z);
            if (d < lookRadius) near.push_back({d, mesh, i});
          }
        }
      }
      std::sort(near.begin(), near.end(), [](const Near& a, const Near& b) { return a.d < b.d; });
      if (near.size() > lookNear) near.resize(lookNear);
      for (const Near& n : near) {
        n.mesh->getMatrixAt(n.index, m);
        hidden_.push_back({n.mesh, n.index, m});
        n.mesh->setMatrixAt(n.index, none);
        n.mesh->instanceMatrix->needsUpdate();
        mRel.copy(m);
        mRel.elements[12] += n.mesh->position.x - anchorX;
        mRel.elements[13] += n.mesh->position.y;
        mRel.elements[14] += n.mesh->position.z - anchorZ;
        for (auto& [inst, at] : k.parts) inst->setMatrixAt(static_cast<int>(k.shown), out.multiplyMatrices(mRel, at));
        k.shown++;
      }
    }
    for (auto& [inst, at] : k.parts) {
      inst->count = static_cast<int>(k.shown);
      inst->visible = k.shown > 0;
      inst->instanceMatrix->needsUpdate();
      // Actual bounding sphere of all active instances for frustum culling
      if (k.shown > 0) inst->computeBoundingSphere();
      else inst->boundingSphere = Sphere(Vector3(0, 0, 0), 0);
    }
  }
}
// --- lane look: end ---

// --- 2.8.0: Full Poly Haven world mode automatic 3D trees & radius-driven LODs ---
void PropRenderer::setLookTrees(const std::array<std::string, 4>& assets, double radius) {
  LookAutoState& st = lookAutoMap()[this];
  if (lookNear != st.lastAutoNear || std::abs(lookRadius - st.lastAutoRadius) > 0.5) st.explicitConfig = true;
  const double clamped = std::clamp(radius, 30.0, 250.0);
  const bool radiusChanged = std::abs(clamped - lookTreeRadius_) > 0.5;
  const bool assetsChanged = assets != lookTreeAssets_;
  lookTreeRadius_ = clamped;
  // Drive foreground full-3D reach, mid-LOD reach/budget, and street furniture reach directly from the radius slider
  // unless uncapped cinema mode is explicitly enabled (eliminating tree LOD pop-in).
  if (!treeModels.cinemaMode) {
    treeModels.nearReach = std::clamp(clamped * 0.45, 16.0, 110.0);
    treeModels.midReach = std::clamp(clamped * 1.15, 40.0, 260.0);
    treeModels.midCount = static_cast<size_t>(std::clamp(std::round(clamped * 1.1), 32.0, 160.0));
  }
  if (radiusChanged) {
    // Do not overwrite lookNear / lookRadius if they were explicitly configured earlier for lamps/benches
    if (!st.explicitConfig) {
      lookRadius = clamped;
      lookNear = static_cast<size_t>(std::clamp(std::round(clamped * 0.26), 8.0, 48.0));
      st.lastAutoRadius = lookRadius;
      st.lastAutoNear = lookNear;
    }
    lookDirty_ = true;
  }
  if (!assetsChanged && !radiusChanged) return;
  lookTreeAssets_ = assets;
  for (int k = 0; k < 4; k++) {
    const std::string& id = lookTreeAssets_[static_cast<size_t>(k)];
    if (!id.empty()) {
      AssetModels::get().touch(id);
      if (!AssetModels::get().ready(id)) (void)AssetModels::get().instance(id);
      lookTreeReady_[static_cast<size_t>(k)] = AssetModels::get().ready(id);
    } else {
      lookTreeReady_[static_cast<size_t>(k)] = false;
    }
  }
  syncAllLookTrees();
}

void PropRenderer::setCinemaTreeRange(double nearReach, double midReach, size_t fullCap, size_t midCap) {
  cinemaNoThinning = true;
  treeModels.cinemaMode = true;
  treeModels.nearReach = std::max(30.0, nearReach);
  treeModels.midReach = std::max(treeModels.nearReach, midReach);
  treeModels.fullCapOverride = fullCap;
  treeModels.midCount = std::max<size_t>(1, midCap);
  stockLodCinema_ = false;  // force immediate resync on next update()
}

void PropRenderer::setLookBroadleafVariants(std::vector<std::string> variants) {
  if (variants == lookBroadleafExtras_) return;
  lookBroadleafExtras_ = std::move(variants);
  lookBroadleafExtrasReady_.assign(lookBroadleafExtras_.size(), false);
  for (size_t e = 0; e < lookBroadleafExtras_.size(); e++) {
    const std::string& id = lookBroadleafExtras_[e];
    if (!id.empty()) {
      AssetModels::get().touch(id);
      if (!AssetModels::get().ready(id)) (void)AssetModels::get().instance(id);
      lookBroadleafExtrasReady_[e] = AssetModels::get().ready(id);
    }
  }
  syncAllLookTrees();
}

void PropRenderer::syncTileLookTrees(const std::string& key, TileProps& p) {
  bool anyActive = false;
  std::array<std::array<double, 6>, 4> boxes{};
  for (int k = 0; k < 4; k++) {
    const size_t ku = static_cast<size_t>(k);
    if (!lookTreeAssets_[ku].empty() && lookTreeReady_[ku]) {
      if (const auto m = AssetModels::get().model(lookTreeAssets_[ku])) {
        boxes[ku] = m->box;
        anyActive = true;
      }
    }
  }
  struct ExtraSpecies {
    std::string id;
    std::array<double, 6> box{};
  };
  std::vector<ExtraSpecies> broadleafPool;
  if (!lookTreeAssets_[0].empty() && lookTreeReady_[0]) {
    broadleafPool.push_back({lookTreeAssets_[0], boxes[0]});
    for (size_t e = 0; e < lookBroadleafExtras_.size(); e++) {
      if (e < lookBroadleafExtrasReady_.size() && lookBroadleafExtrasReady_[e] && !lookBroadleafExtras_[e].empty()) {
        if (const auto m = AssetModels::get().model(lookBroadleafExtras_[e])) {
          broadleafPool.push_back({lookBroadleafExtras_[e], m->box});
        }
      }
    }
  }
  for (TreeMesh& t : p.trees) {
    const bool replaced = t.kind >= 0 && t.kind < 4 && !lookTreeAssets_[static_cast<size_t>(t.kind)].empty() && lookTreeReady_[static_cast<size_t>(t.kind)];
    t.mesh->visible = !replaced;
  }
  if (!anyActive) {
    treeModels.add(key, p.manualTreeObjs);
    return;
  }
  std::vector<TileObject> combined = p.manualTreeObjs;
  combined.reserve(p.manualTreeObjs.size() + p.stockTrees.size());
  for (size_t i = 0; i < p.stockTrees.size(); i++) {
    const TileProps::StockTree& st = p.stockTrees[i];
    if (st.kind < 0 || st.kind >= 4) continue;
    const size_t ku = static_cast<size_t>(st.kind);
    if (lookTreeAssets_[ku].empty() || !lookTreeReady_[ku]) continue;
    const double seedOff = static_cast<double>(lookTreeSeed % 9973u) * 0.173;
    const double yaw = hash01(static_cast<double>(i) * 13.0 + static_cast<double>(st.kind) + seedOff) * 6.2831853;
    const double factor = 0.92 + 0.16 * hash01(static_cast<double>(i) * 29.0 + 7.0 + seedOff * 1.3);
    const std::string* chosenAsset = &lookTreeAssets_[ku];
    const std::array<double, 6>* chosenBox = &boxes[ku];
    if (st.kind == 0 && broadleafPool.size() > 1) {
      const double spH = hash01(static_cast<double>(st.x) * 0.37 + static_cast<double>(st.z) * 0.61 + seedOff * 1.7);
      const size_t spIdx = std::min(broadleafPool.size() - 1, static_cast<size_t>(std::floor(spH * static_cast<double>(broadleafPool.size()))));
      chosenAsset = &broadleafPool[spIdx].id;
      chosenBox = &broadleafPool[spIdx].box;
    }
    TileObject t;
    t.k = "model";
    t.x = std::round(st.x * 100.0) / 100.0;
    t.y = std::round(st.y * 100.0) / 100.0;
    t.z = std::round(st.z * 100.0) / 100.0;
    t.a = *chosenAsset;
    const double bh = std::max(0.05, (*chosenBox)[4] - std::min(0.0, (*chosenBox)[1]));
    const double s = std::round(std::clamp(std::clamp(st.h / bh, 0.05, 50.0) * factor, 0.05, 50.0) * 10000.0) / 10000.0;
    if (std::abs(s - 1.0) > 1e-9) t.s = s;
    t.yaw = std::round(std::remainder(yaw, 2.0 * M_PI) * 10000.0) / 10000.0;
    t.p = patch::treeTag(st.kind, st.h);
    combined.push_back(std::move(t));
  }
  treeModels.add(key, combined);
}

void PropRenderer::syncAllLookTrees() {
  lookTreesDirty_ = false;
  size_t active = 0;
  for (auto& [key, p] : perTile_) {
    syncTileLookTrees(key, p);
    for (const TileProps::StockTree& st : p.stockTrees)
      if (st.kind >= 0 && st.kind < 4 && !lookTreeAssets_[static_cast<size_t>(st.kind)].empty() && lookTreeReady_[static_cast<size_t>(st.kind)]) active++;
  }
  lookTreesActive_ = active;
}
// --- 2.8.0: end ---

}  // namespace fs
