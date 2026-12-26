// SPDX-License-Identifier: AGPL-3.0-only
#include "render/treemodels.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_set>

#include "core/geom.h"
#include "engine/gpu.h"
#include "engine/renderer.h"
#include "patch/treemodel.h"
#include "render/assetmodels.h"
#include "render/props.h"

namespace fs {

namespace {

size_t trianglesOf(const BufferGeometry& g) {
  if (g.index) return g.index->count() / 3;
  const AttrPtr pos = g.getAttribute("position");
  return pos ? pos->count() / 3 : 0;
}

bool seeThrough(const Material& m) { return m.alphaTest > 0 || m.transparent || m.alphaMap != nullptr; }

bool isFoliageMaterial(const Material& m) { return seeThrough(m) || (m.side == Side::Double && m.map != nullptr); }

const UniformPtr& defaultTreeSunDir() {
  static const UniformPtr u = uniform(Vector3(0.4, 0.7, 0.3).normalize());
  return u;
}

const UniformPtr& defaultTreeSunCol() {
  static const UniformPtr u = uniform(Color(0xfff2d0));
  return u;
}

const char* const TREE_LOOK_FOG =
    "#ifdef USE_FOG\n"
    "\t#ifdef FOG_EXP2\n"
    "\t\tfloat fogFactor = 1.0 - exp( - fogDensity * fogDensity * vFogDepth * vFogDepth );\n"
    "\t#else\n"
    "\t\tfloat fogFactor = smoothstep( fogNear, fogFar, vFogDepth );\n"
    "\t#endif\n"
    "\tfogFactor = max( fogFactor, ( 1.0 - exp( - vFogDepth * 0.0006 ) ) * 0.3 );\n"
    "\tfloat fsPhS = max( dot( normalize( vFsWorld - cameraPosition ), fsPhSunDir ), 0.0 );\n"
    "\tvec3 fsPhFog = fogColor + fsPhSunCol * ( pow( fsPhS, 4.0 ) * 0.06 + pow( fsPhS, 24.0 ) * 0.22 ) * 0.8;\n"
    "\tgl_FragColor.rgb = mix( gl_FragColor.rgb, fsPhFog, fogFactor );\n"
    "#endif\n";

const char* const FOLIAGE_WRAP_LAMBERT =
    "void RE_Direct_FsFoliage( const in IncidentLight directLight, const in vec3 geometryPosition, const in vec3 geometryNormal, const in vec3 geometryViewDir, const in vec3 geometryClearcoatNormal, const in LambertMaterial material, inout ReflectedLight reflectedLight ) {\n"
    "\tfloat dotNL = dot( geometryNormal, directLight.direction );\n"
    "\tfloat wrapNL = saturate( ( dotNL + 0.35 ) / 1.35 );\n"
    "\tfloat backLight = pow( max( dot( -geometryViewDir, directLight.direction ), 0.0 ), 3.0 );\n"
    "\tfloat transMask = mix( 0.35, 1.0, saturate( -dotNL * 0.5 + 0.5 ) );\n"
    "\tvec3 sssCol = material.diffuseColor * vec3( 1.15, 1.24, 0.68 );\n"
    "\treflectedLight.directDiffuse += ( wrapNL * BRDF_Lambert( material.diffuseColor ) + backLight * transMask * 0.42 * BRDF_Lambert( sssCol ) ) * directLight.color;\n"
    "}\n"
    "#undef RE_Direct\n#define RE_Direct RE_Direct_FsFoliage\n";

const char* const FOLIAGE_WRAP_PHONG =
    "void RE_Direct_FsFoliagePhong( const in IncidentLight directLight, const in vec3 geometryPosition, const in vec3 geometryNormal, const in vec3 geometryViewDir, const in vec3 geometryClearcoatNormal, const in BlinnPhongMaterial material, inout ReflectedLight reflectedLight ) {\n"
    "\tfloat dotNL = dot( geometryNormal, directLight.direction );\n"
    "\tfloat wrapNL = saturate( ( dotNL + 0.35 ) / 1.35 );\n"
    "\tfloat backLight = pow( max( dot( -geometryViewDir, directLight.direction ), 0.0 ), 3.0 );\n"
    "\tfloat transMask = mix( 0.35, 1.0, saturate( -dotNL * 0.5 + 0.5 ) );\n"
    "\tvec3 sssCol = material.diffuseColor * vec3( 1.15, 1.24, 0.68 );\n"
    "\treflectedLight.directDiffuse += ( wrapNL * BRDF_Lambert( material.diffuseColor ) + backLight * transMask * 0.42 * BRDF_Lambert( sssCol ) ) * directLight.color;\n"
    "\tfloat specNL = saturate( dotNL );\n"
    "\tfloat specNV = dot( geometryNormal, geometryViewDir );\n"
    "\tif ( specNL > 0.001 && specNV > 0.001 ) {\n"
    "\t\tvec3 h = normalize( directLight.direction + geometryViewDir );\n"
    "\t\tfloat nh = saturate( dot( geometryNormal, h ) );\n"
    "\t\tfloat nv = specNV + 1e-4;\n"
    "\t\tfloat a = max( fsSkinRough * fsSkinRough, 0.04 );\n"
    "\t\tfloat a2 = a * a;\n"
    "\t\tfloat dDen = nh * nh * ( a2 - 1.0 ) + 1.0;\n"
    "\t\tfloat k = a * 0.5;\n"
    "\t\tfloat vis = 0.25 / ( ( specNL * ( 1.0 - k ) + k ) * ( nv * ( 1.0 - k ) + k ) );\n"
    "\t\tvec3 F = fsSkinF0 + ( vec3( 1.0 ) - fsSkinF0 ) * pow( 1.0 - saturate( dot( geometryViewDir, h ) ), 5.0 );\n"
    "\t\treflectedLight.directSpecular += ( specNL * directLight.color ) * min( a2 / ( PI * dDen * dDen ) * vis, 16.0 ) * F;\n"
    "\t}\n"
    "}\n"
    "#define RE_Direct RE_Direct_FsFoliagePhong";

const char* const FOLIAGE_WRAP_PLAIN_PHONG =
    "void RE_Direct_FsFoliagePlainPhong( const in IncidentLight directLight, const in vec3 geometryPosition, const in vec3 geometryNormal, const in vec3 geometryViewDir, const in vec3 geometryClearcoatNormal, const in BlinnPhongMaterial material, inout ReflectedLight reflectedLight ) {\n"
    "\tfloat dotNL = dot( geometryNormal, directLight.direction );\n"
    "\tfloat wrapNL = saturate( ( dotNL + 0.35 ) / 1.35 );\n"
    "\tfloat backLight = pow( max( dot( -geometryViewDir, directLight.direction ), 0.0 ), 3.0 );\n"
    "\tfloat transMask = mix( 0.35, 1.0, saturate( -dotNL * 0.5 + 0.5 ) );\n"
    "\tvec3 sssCol = material.diffuseColor * vec3( 1.15, 1.24, 0.68 );\n"
    "\treflectedLight.directDiffuse += ( wrapNL * BRDF_Lambert( material.diffuseColor ) + backLight * transMask * 0.42 * BRDF_Lambert( sssCol ) ) * directLight.color;\n"
    "}\n"
    "#undef RE_Direct\n#define RE_Direct RE_Direct_FsFoliagePlainPhong\n";

/** Impostor bake patch: volumetric crown radial AO + vertical canopy shading + linear-to-sRGB transfer before 8-bit RenderTarget quantization. */
ShaderPatchPtr makeBakeCrownAoPatch(const Vector3& crownCenter, const Vector3& crownBounds, bool foliage) {
  auto sp = std::make_shared<ShaderPatch>();
  sp->key = "fstree-bake-srgb-ao";
  sp->after(ShaderPatch::Vertex, "common", "varying vec3 vFsBakePos;\n");
  sp->after(ShaderPatch::Vertex, "project_vertex", "vFsBakePos = ( modelMatrix * vec4( transformed, 1.0 ) ).xyz;\n");
  sp->after(ShaderPatch::Fragment, "common",
            "varying vec3 vFsBakePos;\n"
            "uniform vec3 fsBakeCenter;\n"
            "uniform vec3 fsBakeBounds;\n"
            "uniform float fsBakeFoliage;\n");
  sp->replace(ShaderPatch::Fragment, "colorspace_fragment",
              "vec3 fsCol = max( gl_FragColor.rgb, vec3( 0.0 ) );\n"
              "if ( fsBakeFoliage > 0.5 ) {\n"
              "\tvec3 fsD = vFsBakePos - fsBakeCenter;\n"
              "\tfloat fsRad = clamp( length( vec3( fsD.x, fsD.y * 0.85, fsD.z ) ) / max( fsBakeBounds.x, 0.25 ), 0.0, 1.0 );\n"
              "\tfloat fsH = clamp( ( vFsBakePos.y - fsBakeBounds.y ) / fsBakeBounds.z, 0.0, 1.0 );\n"
              "\tfloat fsAo = mix( 0.44, 0.92, clamp( fsRad * 0.42 + fsH * 0.58, 0.0, 1.0 ) );\n"
              "\tfsCol *= fsAo * vec3( 0.90, 0.92, 0.88 );\n"
              "} else {\n"
              "\tfsCol *= 0.86;\n"
              "}\n"
              "gl_FragColor = sRGBTransferOETF( vec4( fsCol, gl_FragColor.a ) );\n");
  sp->uniform("fsBakeCenter", uniform(crownCenter));
  sp->uniform("fsBakeBounds", uniform(crownBounds));
  sp->uniform("fsBakeFoliage", uniform(foliage ? 1.0 : 0.0));
  return sp;
}

/**
 * Apply the foliage shader patch (wrap lighting + backlit subsurface translucency)
 * and LOOK_FOG atmospheric haze to a tree/impostor material.
 */
void patchTreeMaterial(Material& mat, bool foliageWrap, const UniformPtr& sunDir, const UniformPtr& sunColor) {
  auto patch = mat.patch ? std::make_shared<ShaderPatch>(*mat.patch) : std::make_shared<ShaderPatch>();
  const std::string tag = foliageWrap ? "|fsfoliage" : "|fstreefog";
  if (patch->key.find(tag) != std::string::npos) return;
  patch->key += tag;
  patch->after(ShaderPatch::Vertex, "common", "varying vec3 vFsWorld;\n");
  patch->after(ShaderPatch::Vertex, "project_vertex",
               "{\n"
               "\tvec4 fsTreeW = vec4( transformed, 1.0 );\n"
               "\t#ifdef USE_INSTANCING\n"
               "\t\tfsTreeW = instanceMatrix * fsTreeW;\n"
               "\t#endif\n"
               "\tvFsWorld = ( modelMatrix * fsTreeW ).xyz;\n"
               "}\n");
  patch->after(ShaderPatch::Fragment, "common", "varying vec3 vFsWorld;\nuniform vec3 fsPhSunDir;\nuniform vec3 fsPhSunCol;\n");
  patch->replace(ShaderPatch::Fragment, "fog_fragment", TREE_LOOK_FOG);
  if (foliageWrap) {
    if (mat.type == MaterialType::Phong && mat.patch && mat.patch->key.rfind("fspbr", 0) == 0) {
      patch->replaceText(ShaderPatch::Fragment, "#define RE_Direct RE_Direct_FsSkin", FOLIAGE_WRAP_PHONG);
    } else if (mat.type == MaterialType::Phong) {
      patch->after(ShaderPatch::Fragment, "lights_phong_pars_fragment", FOLIAGE_WRAP_PLAIN_PHONG);
    } else if (mat.type == MaterialType::Lambert) {
      patch->after(ShaderPatch::Fragment, "lights_lambert_pars_fragment", FOLIAGE_WRAP_LAMBERT);
    }
  }
  patch->uniform("fsPhSunDir", sunDir ? sunDir : defaultTreeSunDir());
  patch->uniform("fsPhSunCol", sunColor ? sunColor : defaultTreeSunCol());
  mat.patch = patch;
  mat.needsUpdate();
}

/**
 * Spherical canopy normal smoothing: blends 65% outward direction from the canopy center (+0.35 upward)
 * so foliage is shaded volumetrically rather than with harsh dark facets.
 */
GeometryPtr blendCrownNormals(const BufferGeometry& src, const Matrix4& meshWorld, const Vector3& crownCenter) {
  GeometryPtr g = src.clone();
  const AttrPtr pos = g->getAttribute("position");
  if (!pos || pos->count() == 0) return g;
  if (!g->getAttribute("normal")) g->computeVertexNormals();
  const AttrPtr nor = g->getAttribute("normal");
  if (!nor || nor->count() != pos->count()) return g;

  Matrix3 nMat;
  nMat.getNormalMatrix(meshWorld);
  Matrix4 invWorld;
  invWorld.copy(meshWorld).invert();
  Matrix3 invNMat;
  invNMat.getNormalMatrix(invWorld);

  std::vector<float> blended(pos->count() * 3);
  Vector3 wp, radial, nModel;
  for (size_t i = 0; i < pos->count(); i++) {
    wp.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(meshWorld);
    radial.set(wp.x - crownCenter.x, wp.y - crownCenter.y, wp.z - crownCenter.z);
    if (radial.lengthSq() > 1e-8) radial.normalize();
    else radial.set(0, 1, 0);
    radial.y += 0.35;
    radial.normalize();

    nModel.set(nor->getX(i), nor->getY(i), nor->getZ(i)).applyMatrix3(nMat);
    if (nModel.lengthSq() > 1e-8) nModel.normalize();
    else nModel.copy(radial);

    nModel.multiplyScalar(0.35).addScaledVector(radial, 0.65);
    if (nModel.lengthSq() > 1e-8) nModel.normalize();
    else nModel.copy(radial);

    nModel.applyMatrix3(invNMat);
    if (nModel.lengthSq() > 1e-8) nModel.normalize();
    else nModel.set(0, 1, 0);

    blended[i * 3] = static_cast<float>(nModel.x);
    blended[i * 3 + 1] = static_cast<float>(nModel.y);
    blended[i * 3 + 2] = static_cast<float>(nModel.z);
  }
  g->setAttribute("normal", attr(std::move(blended), 3));
  g->computeBoundingSphere();
  return g;
}

/** Does a vertex-pair of two triangles share at least two positions (i.e. a genuine quad)? */
bool sharesEdge(const BufferAttribute& pos, const size_t a[3], const size_t b[3]) {
  int shared = 0;
  for (int i = 0; i < 3; i++) {
    const double ax = pos.getX(a[i]), ay = pos.getY(a[i]), az = pos.getZ(a[i]);
    for (int j = 0; j < 3; j++) {
      const double dx = ax - pos.getX(b[j]), dy = ay - pos.getY(b[j]), dz = az - pos.getZ(b[j]);
      if (dx * dx + dy * dy + dz * dz < 1e-6) {
        shared++;
        break;
      }
    }
  }
  return shared >= 2;
}

/** Spatial vertex-grid clustering decimation for opaque meshes (trunks / branches): reduces triangles with zero holes. */
GeometryPtr gridCluster(const BufferGeometry& g, double keep) {
  const AttrPtr pos = g.getAttribute("position"), nor = g.getAttribute("normal"), uv = g.getAttribute("uv");
  auto out = make<BufferGeometry>();
  if (!pos || pos->count() == 0) return out;
  const size_t tris = trianglesOf(g);
  const auto corner = [&](size_t k) { return g.index ? static_cast<size_t>(g.index->getX(k)) : k; };
  if (keep >= 0.99 || tris < 32) return g.clone();

  double x0 = 1e18, y0 = 1e18, z0 = 1e18, x1 = -1e18, y1 = -1e18, z1 = -1e18;
  for (size_t i = 0; i < pos->count(); i++) {
    x0 = std::min(x0, pos->getX(i)), x1 = std::max(x1, pos->getX(i));
    y0 = std::min(y0, pos->getY(i)), y1 = std::max(y1, pos->getY(i));
    z0 = std::min(z0, pos->getZ(i)), z1 = std::max(z1, pos->getZ(i));
  }
  const double span = std::max({x1 - x0, y1 - y0, z1 - z0, 1e-4});
  const size_t wantTris = std::max<size_t>(12, static_cast<size_t>(std::round(static_cast<double>(tris) * keep)));

  // Pick a cell resolution targeting ~wantTris surviving triangles via up to 3 quick adjustments.
  double res = std::clamp(std::sqrt(static_cast<double>(wantTris)) * 0.85, 4.0, 256.0);
  struct Cell {
    double px = 0, py = 0, pz = 0;
    double nx = 0, ny = 0, nz = 0;
    double u = 0, v = 0;
    uint32_t count = 0;
    uint32_t outIdx = 0;
  };
  auto runAt = [&](double r, std::vector<uint32_t>& vertCell, std::vector<Cell>& cells) -> size_t {
    const double inv = r / span;
    std::unordered_map<uint64_t, uint32_t> table;
    table.reserve(std::min<size_t>(pos->count(), 65536));
    cells.clear();
    vertCell.assign(pos->count(), 0);
    for (size_t i = 0; i < pos->count(); i++) {
      const uint64_t gx = static_cast<uint64_t>(std::clamp(static_cast<int64_t>(std::floor((pos->getX(i) - x0) * inv)), int64_t{0}, int64_t{1048575}));
      const uint64_t gy = static_cast<uint64_t>(std::clamp(static_cast<int64_t>(std::floor((pos->getY(i) - y0) * inv)), int64_t{0}, int64_t{1048575}));
      const uint64_t gz = static_cast<uint64_t>(std::clamp(static_cast<int64_t>(std::floor((pos->getZ(i) - z0) * inv)), int64_t{0}, int64_t{1048575}));
      const uint64_t key = (gx << 40) | (gy << 20) | gz;
      auto [it, ins] = table.emplace(key, static_cast<uint32_t>(cells.size()));
      if (ins) cells.emplace_back();
      const uint32_t cid = it->second;
      vertCell[i] = cid;
      Cell& c = cells[cid];
      c.px += pos->getX(i), c.py += pos->getY(i), c.pz += pos->getZ(i);
      if (nor && i < nor->count()) c.nx += nor->getX(i), c.ny += nor->getY(i), c.nz += nor->getZ(i);
      if (uv && i < uv->count()) c.u += uv->getX(i), c.v += uv->getY(i);
      c.count++;
    }
    size_t kept = 0;
    for (size_t t = 0; t < tris; t++) {
      const size_t i0 = corner(t * 3), i1 = corner(t * 3 + 1), i2 = corner(t * 3 + 2);
      if (i0 >= pos->count() || i1 >= pos->count() || i2 >= pos->count()) continue;
      const uint32_t c0 = vertCell[i0], c1 = vertCell[i1], c2 = vertCell[i2];
      if (c0 != c1 && c1 != c2 && c2 != c0) kept++;
    }
    return kept;
  };

  std::vector<uint32_t> vertCell;
  std::vector<Cell> cells;
  size_t kept = runAt(res, vertCell, cells);
  for (int iter = 0; iter < 3; iter++) {
    if (kept >= wantTris * 7 / 10 && kept <= wantTris * 14 / 10) break;
    const double ratio = std::sqrt(static_cast<double>(wantTris) / std::max<double>(1.0, static_cast<double>(kept)));
    const double next = std::clamp(res * std::clamp(ratio, 0.45, 2.2), 3.0, 512.0);
    if (std::abs(next - res) < 0.25) break;
    res = next;
    kept = runAt(res, vertCell, cells);
  }
  if (kept == 0) return g.clone();

  std::vector<float> p, n, t;
  std::vector<uint32_t> idx;
  p.reserve(cells.size() * 3);
  if (nor) n.reserve(cells.size() * 3);
  if (uv) t.reserve(cells.size() * 2);
  idx.reserve(kept * 3);

  std::vector<uint32_t> remap(cells.size(), UINT32_MAX);
  const auto emitCell = [&](uint32_t cid) -> uint32_t {
    if (remap[cid] != UINT32_MAX) return remap[cid];
    const uint32_t outId = static_cast<uint32_t>(p.size() / 3);
    remap[cid] = outId;
    const Cell& c = cells[cid];
    const double inv = 1.0 / std::max<uint32_t>(1, c.count);
    p.insert(p.end(), {static_cast<float>(c.px * inv), static_cast<float>(c.py * inv), static_cast<float>(c.pz * inv)});
    if (nor) {
      const double nl = std::hypot(c.nx, c.ny, c.nz);
      if (nl > 1e-6) n.insert(n.end(), {static_cast<float>(c.nx / nl), static_cast<float>(c.ny / nl), static_cast<float>(c.nz / nl)});
      else n.insert(n.end(), {0.f, 1.f, 0.f});
    }
    if (uv) t.insert(t.end(), {static_cast<float>(c.u * inv), static_cast<float>(c.v * inv)});
    return outId;
  };

  for (size_t tri = 0; tri < tris; tri++) {
    const size_t i0 = corner(tri * 3), i1 = corner(tri * 3 + 1), i2 = corner(tri * 3 + 2);
    if (i0 >= pos->count() || i1 >= pos->count() || i2 >= pos->count()) continue;
    const uint32_t c0 = vertCell[i0], c1 = vertCell[i1], c2 = vertCell[i2];
    if (c0 == c1 || c1 == c2 || c2 == c0) continue;
    idx.push_back(emitCell(c0));
    idx.push_back(emitCell(c1));
    idx.push_back(emitCell(c2));
  }

  out->setAttribute("position", attr(std::move(p), 3));
  if (nor && n.size() == out->getAttribute("position")->count() * 3) out->setAttribute("normal", attr(std::move(n), 3));
  else out->computeVertexNormals();
  if (uv && t.size() == out->getAttribute("position")->count() * 2) out->setAttribute("uv", attr(std::move(t), 2));
  out->setIndex(idx);
  out->computeBoundingSphere();
  return out;
}

/**
 * Three upright quads 60° apart round the vertical axis through (cx, cz) – each `hw` wide to either side,
 * from y0 to y1.  Each quad maps its own 1/3 slice of the 3-angle impostor atlas (0°, 60°, 120°) and uses
 * outward-tilted radial + upward normals on both front and back faces so the sun's direction genuinely lights
 * the sunlit side of the crown and shades the back side.
 */
GeometryPtr crossedQuads(double cx, double cz, double hw, double y0, double y1, int sliceSide) {
  std::vector<float> pos, nor, uv;
  std::vector<uint32_t> idx;
  const double pad = 0.5 / std::max(16, sliceSide);
  for (int q = 0; q < 3; q++) {
    const double a = q * M_PI / 3.0;
    const double c = std::cos(a), s = std::sin(a);
    // Tangent along +u is (c, 0, -s); front face normal is (s, 0, c).
    for (int side = 0; side < 2; side++) {
      const double sign = side == 0 ? 1.0 : -1.0;
      const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
      for (const auto& [u, v] : std::vector<std::pair<double, double>>{{0, 0}, {1, 0}, {1, 1}, {0, 1}}) {
        const double x = (u * 2.0 - 1.0) * hw;
        const double y = y0 + v * (y1 - y0);
        pos.insert(pos.end(), {static_cast<float>(cx + x * c), static_cast<float>(y), static_cast<float>(cz - x * s)});
        // Smooth spherical/radial crown normal: outward along the quad plane with gentle face bias
        // so intersecting quads meet seamlessly at the center axis while the sun lights the crown directionally.
        const double hSign = u * 2.0 - 1.0;
        double nx = c * hSign * 0.62 + s * sign * 0.15;
        double ny = 0.55 + 0.32 * v;
        double nz = -s * hSign * 0.62 + c * sign * 0.15;
        const double nl = std::hypot(nx, ny, nz);
        nor.insert(nor.end(), {static_cast<float>(nx / nl), static_cast<float>(ny / nl), static_cast<float>(nz / nl)});
        const double uSlice = (static_cast<double>(q) + pad + u * (1.0 - 2.0 * pad)) / 3.0;
        uv.insert(uv.end(), {static_cast<float>(uSlice), static_cast<float>(v)});
      }
      if (side == 0) idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
      else idx.insert(idx.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
    }
  }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("normal", attr(std::move(nor), 3));
  g->setAttribute("uv", attr(std::move(uv), 2));
  g->setIndex(idx);
  g->computeBoundingSphere();
  return g;
}

/**
 * Dilate opaque pixel RGB into adjacent transparent pixels inside one `side × side` impostor slice.
 * Prevents dark or green haloing during linear/mipmap filtering on any tree color (birch, autumn, blossoms, bark).
 */
void dilateSlice(std::vector<uint8_t>& px, int side) {
  std::vector<uint8_t> filled(static_cast<size_t>(side) * static_cast<size_t>(side), 0);
  for (int i = 0; i < side * side; i++)
    if (px[static_cast<size_t>(i) * 4 + 3] > 20) filled[static_cast<size_t>(i)] = 1;
  std::vector<uint8_t> nextPx = px;
  std::vector<uint8_t> nextFilled = filled;
  static constexpr int DX[4] = {-1, 1, 0, 0};
  static constexpr int DY[4] = {0, 0, -1, 1};
  for (int pass = 0; pass < 4; pass++) {
    bool changed = false;
    for (int y = 0; y < side; y++) {
      for (int x = 0; x < side; x++) {
        const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(side) + static_cast<size_t>(x);
        if (filled[idx]) continue;
        int r = 0, g = 0, b = 0, n = 0;
        for (int d = 0; d < 4; d++) {
          const int nx = x + DX[d], ny = y + DY[d];
          if (nx < 0 || nx >= side || ny < 0 || ny >= side) continue;
          const size_t ni = static_cast<size_t>(ny) * static_cast<size_t>(side) + static_cast<size_t>(nx);
          if (!filled[ni]) continue;
          r += px[ni * 4];
          g += px[ni * 4 + 1];
          b += px[ni * 4 + 2];
          n++;
        }
        if (n > 0) {
          nextPx[idx * 4] = static_cast<uint8_t>(r / n);
          nextPx[idx * 4 + 1] = static_cast<uint8_t>(g / n);
          nextPx[idx * 4 + 2] = static_cast<uint8_t>(b / n);
          nextFilled[idx] = 1;
          changed = true;
        }
      }
    }
    px.swap(nextPx);
    filled.swap(nextFilled);
    if (!changed) break;
    nextPx = px;
    nextFilled = filled;
  }
  // Gently reinforce foliage edge alpha so thin branches resist mipmap alpha erosion at distance.
  for (int i = 0; i < side * side; i++) {
    uint8_t& a = px[static_cast<size_t>(i) * 4 + 3];
    if (a > 16 && a < 255) a = static_cast<uint8_t>(std::min(255, static_cast<int>(a) * 115 / 100));
  }
}

Color seasonalMultiplier(const TreeSeasonTint& s, bool evergreen) {
  // Summer baseline: (1, 1, 1)
  double r = 1.0, g = 1.0, b = 1.0;
  const double sp = std::clamp(s.spring, 0.0, 1.0);
  const double bl = std::clamp(s.blossom, 0.0, 1.0);
  const double au = std::clamp(s.autumn, 0.0, 1.0);
  const double sn = std::clamp(s.snow, 0.0, 1.0);
  if (!evergreen) {
    // Spring: fresher yellow-green; blossom: bright soft warmth
    r *= 1.0 + 0.05 * sp + 0.14 * bl;
    g *= 1.0 + 0.07 * sp + 0.06 * bl;
    b *= 1.0 - 0.10 * sp + 0.08 * bl;
    // Autumn: warm amber / gold-copper shift on deciduous leaves
    r *= 1.0 + 0.22 * au;
    g *= 1.0 - 0.14 * au;
    b *= 1.0 - 0.44 * au;
  }
  // Winter snow / frost dusting cools and slightly brightens foliage
  if (sn > 0.01) {
    const double k = evergreen ? sn * 0.28 : sn * 0.35;
    r = r * (1.0 - k) + 0.92 * k;
    g = g * (1.0 - k) + 0.95 * k;
    b = b * (1.0 - k) + 1.00 * k;
  }
  return Color(r, g, b);
}

std::shared_ptr<InstancedMesh> instanced(const GeometryPtr& g, const MaterialPtr& m, int capacity, const std::string& name, bool castShad, bool recvShad = true) {
  auto mesh = make<InstancedMesh>(g, m, std::max(1, capacity));
  mesh->count = 0;
  mesh->castShadow = castShad;
  mesh->receiveShadow = recvShad;
  mesh->frustumCulled = true;
  mesh->name = name;
  return mesh;
}

}  // namespace

int treeFullCount(double triangles, bool phone) {
  const double budget = phone ? TREE_FULL_BUDGET_PHONE : TREE_FULL_BUDGET_DESKTOP;
  return static_cast<int>(std::clamp(std::floor(budget / std::max(1.0, triangles)), 1.0, 48.0));
}

int treeFullCount(double triangles, bool phone, bool simplified) {
  if (phone) return static_cast<int>(std::clamp(std::floor(TREE_FULL_BUDGET_PHONE / std::max(1.0, triangles)), 1.0, 16.0));
  if (simplified) return static_cast<int>(std::clamp(std::floor(TREE_FULL_BUDGET_HIGH / std::max(1.0, triangles)), 1.0, 16.0));
  return static_cast<int>(std::clamp(std::floor(TREE_FULL_BUDGET_DESKTOP / std::max(1.0, triangles)), 1.0, 32.0));
}

GeometryPtr thinned(const BufferGeometry& g, double keep, bool grow) {
  const AttrPtr pos = g.getAttribute("position"), nor = g.getAttribute("normal"), uv = g.getAttribute("uv");
  auto out = make<BufferGeometry>();
  if (!pos) return out;
  keep = std::clamp(keep, 0.0, 1.0);
  if (!grow) return gridCluster(g, keep);
  const double f = keep > 0 ? std::min(2.5, 1.0 / std::sqrt(keep)) : 1.0;
  const size_t tris = trianglesOf(g);
  const auto corner = [&](size_t k) { return g.index ? static_cast<size_t>(g.index->getX(k)) : k; };
  std::vector<float> p, n, t;
  p.reserve(static_cast<size_t>(static_cast<double>(tris) * keep * 9 * 1.1) + 9);
  const auto emitGroup = [&](size_t first, size_t last) {
    double cx = 0, cy = 0, cz = 0;
    int nc = 0;
    for (size_t tri = first; tri < last; tri++)
      for (size_t c = 0; c < 3; c++) {
        const size_t v = corner(tri * 3 + c);
        if (v >= pos->count()) continue;
        cx += pos->getX(v), cy += pos->getY(v), cz += pos->getZ(v);
        nc++;
      }
    if (nc == 0) return;
    cx /= nc, cy /= nc, cz /= nc;
    for (size_t tri = first; tri < last; tri++) {
      bool ok = true;
      for (size_t c = 0; c < 3; c++) ok = ok && corner(tri * 3 + c) < pos->count();
      if (!ok) continue;
      for (size_t c = 0; c < 3; c++) {
        const size_t v = corner(tri * 3 + c);
        p.insert(p.end(), {static_cast<float>(cx + (pos->getX(v) - cx) * f), static_cast<float>(cy + (pos->getY(v) - cy) * f), static_cast<float>(cz + (pos->getZ(v) - cz) * f)});
        if (nor && v < nor->count()) n.insert(n.end(), {static_cast<float>(nor->getX(v)), static_cast<float>(nor->getY(v)), static_cast<float>(nor->getZ(v))});
        if (uv && v < uv->count()) t.insert(t.end(), {static_cast<float>(uv->getX(v)), static_cast<float>(uv->getY(v))});
      }
    }
  };
  for (size_t first = 0; first < tris;) {
    bool isQuad = false;
    if (first + 1 < tris) {
      size_t a[3] = {corner(first * 3), corner(first * 3 + 1), corner(first * 3 + 2)};
      size_t b[3] = {corner((first + 1) * 3), corner((first + 1) * 3 + 1), corner((first + 1) * 3 + 2)};
      if (a[0] < pos->count() && a[1] < pos->count() && a[2] < pos->count() && b[0] < pos->count() && b[1] < pos->count() && b[2] < pos->count())
        isQuad = sharesEdge(*pos, a, b);
    }
    if (isQuad) {
      if (hash01(static_cast<double>(first / 2) * 7 + 3) < keep) emitGroup(first, first + 2);
      first += 2;
    } else {
      if (hash01(static_cast<double>(first) * 7 + 3) < keep) emitGroup(first, first + 1);
      first += 1;
    }
  }
  const size_t verts = p.size() / 3;
  out->setAttribute("position", attr(std::move(p), 3));
  if (n.size() == verts * 3) out->setAttribute("normal", attr(std::move(n), 3));
  else out->computeVertexNormals();
  if (t.size() == verts * 2 && verts > 0) out->setAttribute("uv", attr(std::move(t), 2));
  out->computeBoundingSphere();
  return out;
}

TreeModelRenderer::TreeModelRenderer() { group->name = "tree models"; }

TreeModelRenderer::~TreeModelRenderer() {
  for (auto& [a, m] : models_) disposeModel(m);
  for (const auto& s : stock_)
    if (s) s->dispose();
}

void TreeModelRenderer::disposeModel(Model& m) {
  for (Part& p : m.full) {
    group->remove(p.mesh);
    p.mesh->dispose();
  }
  for (Part& p : m.mid) {
    group->remove(p.mesh);
    p.mesh->dispose();
  }
  if (m.far) {
    group->remove(m.far);
    m.far->dispose();
  }
  m.full.clear();
  m.mid.clear();
  m.far.reset();
  m.picture.reset();
  m.atlas.reset();
}

void TreeModelRenderer::pruneUnused() {
  std::unordered_set<std::string> used;
  for (const auto& [tile, list] : perTile_)
    for (const Tree& t : list) used.insert(t.asset);
  for (auto it = models_.begin(); it != models_.end();) {
    if (!used.count(it->first)) {
      disposeModel(it->second);
      it = models_.erase(it);
    } else {
      ++it;
    }
  }
}

void TreeModelRenderer::setShadows(bool on) {
  if (shadows == on) return;
  shadows = on;
  dirty_ = true;
  const bool effShad = on && !transparent_;
  const bool trunkOnly = phone || simplified;
  for (auto& [a, m] : models_) {
    // Only near full LOD casts shadows; on High/iGPU and phone only opaque trunks cast shadows
    // (skipping alpha-tested leaf-card shadow discard overdraw); mid LOD never casts shadows.
    for (Part& p : m.full) p.mesh->castShadow = effShad && (!trunkOnly || !p.foliage);
    for (Part& p : m.mid) p.mesh->castShadow = false;
  }
  for (const auto& s : stock_)
    if (s) s->castShadow = effShad;
}

void TreeModelRenderer::applyTransparency(Model& m) const {
  const bool effShad = shadows && !transparent_;
  const bool trunkOnly = phone || simplified;
  auto applyParts = [&](std::vector<Part>& parts, bool allowShadow) {
    for (Part& p : parts) {
      if (!p.mesh || !p.mesh->material) continue;
      Material& mat = *p.mesh->material;
      mat.transparent = transparent_ ? true : p.origTransparent;
      mat.opacity = transparent_ ? 0.36 : p.origOpacity;
      mat.depthWrite = transparent_ ? false : p.origDepthWrite;
      mat.needsUpdate();
      p.mesh->castShadow = allowShadow && effShad && (!trunkOnly || !p.foliage);
    }
  };
  applyParts(m.full, true);
  applyParts(m.mid, false);
  if (m.far && m.far->material) {
    m.far->material->transparent = transparent_;
    m.far->material->opacity = transparent_ ? 0.38 : 1.0;
    m.far->material->depthWrite = !transparent_;
    m.far->material->needsUpdate();
  }
}

void TreeModelRenderer::setTransparent(bool on) {
  if (transparent_ == on) return;
  transparent_ = on;
  for (auto& [a, m] : models_) {
    if (m.made) applyTransparency(m);
  }
  for (const auto& s : stock_)
    if (s) s->castShadow = shadows && !transparent_;
}

void TreeModelRenderer::setHeightScale(double scale) {
  const double clamped = std::clamp(std::isfinite(scale) ? scale : 1.0, 0.25, 2.5);
  if (std::abs(heightScale_ - clamped) < 1e-4) return;
  heightScale_ = clamped;
  dirty_ = true;
}

bool TreeModelRenderer::pickAlong(double ox, double oy, double oz, double dx, double dy, double dz, double maxDist, PickHit& out) const {
  const double dl = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (!(dl > 1e-6)) return false;
  const double ux = dx / dl, uy = dy / dl, uz = dz / dl;
  bool hit = false;
  for (const auto& [tile, list] : perTile_) {
    (void)tile;
    for (const Tree& t : list) {
      const double h = std::max(1.5, t.h * heightScale_);
      const double rad = std::clamp(h * 0.34, 1.2, 6.5);
      const double cy = t.y + h * 0.52;
      const double vx = t.x - ox, vy = cy - oy, vz = t.z - oz;
      const double along = vx * ux + vy * uy + vz * uz;
      if (along < 0.5 || along > maxDist || along > out.dist + rad) continue;
      const double rx = ox + ux * along;
      const double ry = oy + uy * along;
      const double rz = oz + uz * along;
      const double clampedY = std::clamp(ry, t.y, t.y + h);
      const double crownFrac = (clampedY - t.y) / h;
      const double effRad = crownFrac < 0.25 ? std::max(0.7, rad * 0.38) : rad;
      const double errH = std::hypot(rx - t.x, rz - t.z);
      const double errV = std::abs(ry - clampedY);
      if (errH <= effRad && errV <= std::max(1.0, effRad * 0.65)) {
        const double hitDist = std::max(0.1, along - effRad * 0.5);
        if (hitDist < out.dist) {
          out = PickHit{hitDist, t.x, t.y, t.z, h};
          hit = true;
        }
      }
    }
  }
  return hit;
}

void TreeModelRenderer::forEachTreeInBox(
    double minX, double minZ, double maxX, double maxZ,
    const std::function<void(double x, double baseY, double z, double h, double crownR)>& fn) const {
  if (!fn) return;
  for (const auto& [tile, list] : perTile_) {
    (void)tile;
    for (const Tree& t : list) {
      if (t.x < minX || t.x > maxX || t.z < minZ || t.z > maxZ) continue;
      const double h = std::max(1.5, t.h * heightScale_);
      const double rad = std::clamp(h * 0.36, 1.3, 6.8);
      fn(t.x, t.y, t.z, h, rad);
    }
  }
}

void TreeModelRenderer::setReflectionMode(bool on) {
  for (auto& [a, m] : models_) {
    // Skip full-detail crowns in planar water reflections; on High/phone also skip mid-LOD crowns
    // so the 512x320 rippled reflection renders impostor cards / low-poly stock trees without spiking GPU load.
    const bool hideFull = on && (!m.mid.empty() || m.far != nullptr || !stock_.empty());
    const bool hideMid = on && (phone || simplified);
    for (Part& p : m.full)
      if (p.mesh) p.mesh->visible = !hideFull;
    for (Part& p : m.mid)
      if (p.mesh) p.mesh->visible = !hideMid;
  }
}

void TreeModelRenderer::setSky(const UniformPtr& sunDir, const UniformPtr& sunColor) {
  if (sunDir_ == sunDir && sunColor_ == sunColor) return;
  sunDir_ = sunDir;
  sunColor_ = sunColor;
  const UniformPtr sd = sunDir_ ? sunDir_ : defaultTreeSunDir();
  const UniformPtr sc = sunColor_ ? sunColor_ : defaultTreeSunCol();
  const auto syncMat = [&](const MaterialPtr& mat) {
    if (!mat || !mat->patch) return;
    if (mat->patch->uniforms.count("fsPhSunDir")) mat->patch->uniforms["fsPhSunDir"] = sd;
    if (mat->patch->uniforms.count("fsPhSunCol")) mat->patch->uniforms["fsPhSunCol"] = sc;
  };
  for (auto& [a, m] : models_) {
    for (Part& p : m.full)
      if (p.mesh) syncMat(p.mesh->material);
    for (Part& p : m.mid)
      if (p.mesh) syncMat(p.mesh->material);
    if (m.far) syncMat(m.far->material);
  }
}

void TreeModelRenderer::applySeason(Model& m) const {
  const Color mult = seasonalMultiplier(season_, m.evergreen);
  auto tintParts = [&](std::vector<Part>& parts) {
    for (Part& p : parts) {
      if (!p.foliage || !p.mesh || !p.mesh->material) continue;
      p.mesh->material->color.setRGB(p.baseColor.r * mult.r, p.baseColor.g * mult.g, p.baseColor.b * mult.b);
    }
  };
  tintParts(m.full);
  tintParts(m.mid);
  if (m.far && m.far->material) {
    // Impostor combines trunk + foliage: apply a balanced 75% share of the seasonal tint.
    m.far->material->color.setRGB(0.25 + 0.75 * mult.r, 0.25 + 0.75 * mult.g, 0.25 + 0.75 * mult.b);
  }
}

void TreeModelRenderer::setSeason(const TreeSeasonTint& tint) {
  if (std::abs(season_.spring - tint.spring) < 1e-4 && std::abs(season_.blossom - tint.blossom) < 1e-4 && std::abs(season_.autumn - tint.autumn) < 1e-4 &&
      std::abs(season_.snow - tint.snow) < 1e-4)
    return;
  season_ = tint;
  for (auto& [a, m] : models_)
    if (m.made) applySeason(m);
}

void TreeModelRenderer::add(const std::string& tile, const std::vector<TileObject>& objects) {
  std::vector<Tree> list;
  for (const TileObject& o : objects) {
    Tree t;
    if (!patch::treeOf(o, t.kind, t.h) || !o.a || o.a->empty()) continue;
    t.asset = *o.a;
    t.x = o.x;
    t.y = objectY(o);
    t.z = o.z;
    t.pitch = o.pitch.value_or(0);
    t.yaw = o.yaw.value_or(0);
    t.roll = o.roll.value_or(0);
    const std::array<double, 3> sc = objectScale(o);
    t.sx = sc[0];
    t.sy = sc[1];
    t.sz = sc[2];
    list.push_back(std::move(t));
    if (!models_.count(list.back().asset)) {
      Model m;
      m.asset = list.back().asset;
      models_.emplace(m.asset, std::move(m));
      // (asked for once: its bytes are fetched if a patch names them at an address – AssetModels makes it when they come)
      AssetModels::get().instance(list.back().asset);
    }
  }
  if (list.empty()) {
    if (perTile_.erase(tile)) {
      pruneUnused();
      dirty_ = true;
    }
    return;
  }
  perTile_[tile] = std::move(list);
  dirty_ = true;
}

void TreeModelRenderer::remove(const std::string& tile) {
  if (perTile_.erase(tile)) {
    pruneUnused();
    dirty_ = true;
  }
}

bool TreeModelRenderer::hideNear(const std::string& tile, double x, double z, double maxDist) {
  auto it = perTile_.find(tile);
  if (it == perTile_.end()) return false;
  double bestD2 = maxDist * maxDist;
  Tree* best = nullptr;
  for (Tree& t : it->second) {
    if (t.hidden) continue;
    const double dx = t.x - x;
    const double dz = t.z - z;
    const double d2 = dx * dx + dz * dz;
    if (d2 <= bestD2) {
      bestD2 = d2;
      best = &t;
    }
  }
  if (!best) return false;
  best->hidden = true;
  dirty_ = true;
  lastX_ = 1e18;
  return true;
}

void TreeModelRenderer::restoreHidden() {
  bool any = false;
  for (auto& [tile, list] : perTile_) {
    (void)tile;
    for (Tree& t : list) {
      if (t.hidden) {
        t.hidden = false;
        any = true;
      }
    }
  }
  if (any) {
    dirty_ = true;
    lastX_ = 1e18;
  }
}

bool TreeModelRenderer::build(Model& m) {
  if (m.made || !AssetModels::get().ready(m.asset)) return false;
  ObjectPtr model = AssetModels::get().instance(m.asset);
  model->updateMatrixWorld(true);
  std::vector<std::shared_ptr<Mesh>> meshes;
  model->traverse([&](Object3D& o) {
    if (o.type == ObjectType::Mesh && static_cast<Mesh&>(o).geometry && static_cast<Mesh&>(o).material) meshes.push_back(std::static_pointer_cast<Mesh>(o.shared_from_this()));
  });
  if (meshes.empty()) return false;
  // Determine if this model is primarily used for evergreen conifers (kind == 1).
  size_t conifer = 0, total = 0;
  for (const auto& [tile, list] : perTile_)
    for (const Tree& t : list)
      if (t.asset == m.asset) {
        total++;
        if (t.kind == 1) conifer++;
      }
  m.evergreen = total > 0 && conifer * 2 > total;
  // the bounds in the model's frame, and its triangles (plus a separate canopy bbox for spherical foliage normals)
  m.x0 = m.y0 = m.z0 = 1e18;
  m.x1 = m.y1 = m.z1 = -1e18;
  double fx0 = 1e18, fy0 = 1e18, fz0 = 1e18;
  double fx1 = -1e18, fy1 = -1e18, fz1 = -1e18;
  bool hasFoliageBox = false;
  m.triangles = 0;
  Vector3 v;
  for (const auto& mesh : meshes) {
    const BufferGeometry& g = *mesh->geometry;
    m.triangles += static_cast<double>(trianglesOf(g));
    const AttrPtr pos = g.getAttribute("position");
    if (!pos) continue;
    const bool isFol = isFoliageMaterial(*mesh->material);
    for (size_t i = 0; i < pos->count(); i++) {
      v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(mesh->matrixWorld);
      m.x0 = std::min(m.x0, v.x), m.x1 = std::max(m.x1, v.x);
      m.y0 = std::min(m.y0, v.y), m.y1 = std::max(m.y1, v.y);
      m.z0 = std::min(m.z0, v.z), m.z1 = std::max(m.z1, v.z);
      if (isFol) {
        fx0 = std::min(fx0, v.x), fx1 = std::max(fx1, v.x);
        fy0 = std::min(fy0, v.y), fy1 = std::max(fy1, v.y);
        fz0 = std::min(fz0, v.z), fz1 = std::max(fz1, v.z);
        hasFoliageBox = true;
      }
    }
  }
  if (!(m.y1 > m.y0)) return false;
  const Vector3 crownCenter = hasFoliageBox
      ? Vector3((fx0 + fx1) * 0.5, fy0 + (fy1 - fy0) * 0.45, (fz0 + fz1) * 0.5)
      : Vector3((m.x0 + m.x1) * 0.5, m.y0 + (m.y1 - m.y0) * 0.55, (m.z0 + m.z1) * 0.5);
  // the lighter copy: opaque trunks kept whole when they fit budget (else spatially clustered cleanly), foliage thinned & grown
  const double target = phone ? TREE_MID_TRIANGLES_PHONE : (simplified ? TREE_MID_TRIANGLES_HIGH : TREE_MID_TRIANGLES_DESKTOP);
  double opaqueSmall = 0, rest = 0;
  for (const auto& mesh : meshes) {
    const double t = static_cast<double>(trianglesOf(*mesh->geometry));
    const bool keepWhole = !seeThrough(*mesh->material) && (t <= target * 0.35 || t < 0.12 * m.triangles);
    (keepWhole ? opaqueSmall : rest) += t;
  }
  const double keep = m.triangles <= target ? 1.0 : std::clamp((target - std::min(opaqueSmall, target * 0.5)) / std::max(1.0, rest), 0.01, 1.0);
  // Keep mid LOD active down to 4% retention (leaf growth clamped at 2.5×) so heavy Poly Haven trees still transition smoothly.
  const bool lighter = keep >= 0.04;
  m.midTriangles = 0;
  for (const auto& mesh : meshes) {
    const double t = static_cast<double>(trianglesOf(*mesh->geometry));
    const bool foliage = isFoliageMaterial(*mesh->material);
    const bool growThin = seeThrough(*mesh->material);
    // Clone the material so foliage/fog patches and seasonal tinting do not mutate shared AssetModels materials.
    const MaterialPtr mat = mesh->material->clone();
    mat->patch = mesh->material->patch;
    patchTreeMaterial(*mat, foliage, sunDir_, sunColor_);
    const Color baseCol = mesh->material->color;
    // Smooth canopy normals spherically for foliage and disable receiveShadow (eliminates black self-shadowing).
    const GeometryPtr fullGeo = foliage ? blendCrownNormals(*mesh->geometry, mesh->matrixWorld, crownCenter) : mesh->geometry;
    const bool recvShad = !foliage;
    const bool castShad = shadows && !transparent_ && (!(phone || simplified) || !foliage);
    const bool origTrans = mat->transparent;
    const double origOpac = mat->opacity;
    const bool origDw = mat->depthWrite;
    m.full.push_back({instanced(fullGeo, mat, 4, "trees:model:full", castShad, recvShad), mesh->matrixWorld, baseCol, foliage, origTrans, origOpac, origDw});
    group->add(m.full.back().mesh);
    if (!lighter) continue;
    const bool whole = keep >= 1.0 || (!growThin && (t <= target * 0.35 || t < 0.12 * m.triangles));
    const GeometryPtr light = whole ? fullGeo : thinned(*fullGeo, keep, growThin);
    m.midTriangles += static_cast<double>(trianglesOf(*light));
    // Mid LOD does not cast shadows (only full LOD casts) and foliage does not receive shadows.
    m.mid.push_back({instanced(light, mat, 8, "trees:model:mid", false, recvShad), mesh->matrixWorld, baseCol, foliage, origTrans, origOpac, origDw});
    group->add(m.mid.back().mesh);
  }
  m.made = true;
  applySeason(m);
  if (transparent_) applyTransparency(m);
  return true;
}

bool TreeModelRenderer::makePicture(Model& m) {
  if (!renderer || !renderer->available() || !m.made || m.pictureFailed) return false;
  // Detect GPU context loss: discard stale handles so the impostor rebakes cleanly.
  if (m.picture && m.pictureContext != gpu::contextGeneration()) {
    if (m.far) {
      group->remove(m.far);
      m.far->dispose();
      m.far.reset();
    }
    m.picture.reset();
    m.atlas.reset();
    m.pictureUntextured = false;
    m.pictureWaits = 0;
  }
  bool decoded = true;
  for (const Part& p : m.full)
    if (const TexturePtr& t = p.mesh->material->map; t && !t->image && !t->data && !t->canvas) decoded = false;
  // If already baked, only re-bake when textures finished decoding after an untextured fallback.
  if (m.picture) {
    if (!m.pictureUntextured || !decoded) return false;
  } else {
    if (!decoded && ++m.pictureWaits < 30) return false;
  }

  const int side = phone ? 128 : 256;
  auto target = make<RenderTarget>(side, side, true);
  target->texture->generateMipmaps = false;
  target->texture->minFilter = Filter::Linear;
  target->texture->magFilter = Filter::Linear;

  const double cx = (m.x0 + m.x1) / 2.0, cz = (m.z0 + m.z1) / 2.0;
  const double hw = std::max({(m.x1 - m.x0) / 2.0, (m.z1 - m.z0) / 2.0, 0.05});
  const Vector3 bakeCenter(cx, m.y0 + (m.y1 - m.y0) * 0.56, cz);
  const Vector3 bakeBounds(hw, m.y0, std::max(0.1, m.y1 - m.y0));

  auto scene = make<Scene>();
  for (const Part& p : m.full) {
    const Material& src = *p.mesh->material;
    // Use un-tinted baseColor so seasonal tinting can be applied dynamically on the impostor quads.
    MaterialParams mp;
    mp.color = p.baseColor;
    mp.map = src.map;
    mp.alphaMap = src.alphaMap;
    mp.vertexColors = src.vertexColors;
    mp.side = Side::Double;
    mp.fog = false;
    mp.toneMapped = false;
    if (src.alphaTest > 0) mp.alphaTest = src.alphaTest;
    else if (src.transparent || src.alphaMap) mp.alphaTest = 0.25;
    if (src.transparent && !src.alphaTest) {
      mp.transparent = true;
      mp.opacity = src.opacity;
    }
    MaterialPtr flat = basic(mp);
    // Bake volumetric crown radial AO + vertical canopy shading and encode linear-to-sRGB before 8-bit quantization.
    flat->patch = makeBakeCrownAoPatch(bakeCenter, bakeBounds, p.foliage);
    auto mesh = make<Mesh>(p.mesh->geometry, flat);
    mesh->matrixAutoUpdate = false;
    mesh->matrix.copy(p.at);
    mesh->frustumCulled = false;
    scene->add(mesh);
  }

  const double rad = std::hypot((m.x1 - m.x0) / 2.0, (m.z1 - m.z0) / 2.0);
  const double depth = rad + 1.0;
  auto camera = orthographicCamera(-hw, hw, m.y1, m.y0, 0.01, depth * 2.0 + 1.0);
  scene->updateMatrixWorld(true);

  const RenderTargetPtr before = renderer->getRenderTarget();
  const Color clear = renderer->getClearColor();
  const double alpha = renderer->getClearAlpha();
  const bool autoClear = renderer->autoClear;

  renderer->setRenderTarget(target);
  renderer->setClearColor(Color(0, 0, 0), 0);
  renderer->autoClear = true;

  // Render 3 angles (60°, 120°, and 0° last so `target` keeps the front 0° view for pictureOf()).
  const int atlasW = side * 3;
  std::vector<uint8_t> atlasPx(static_cast<size_t>(atlasW) * static_cast<size_t>(side) * 4, 0);
  std::vector<uint8_t> slicePx(static_cast<size_t>(side) * static_cast<size_t>(side) * 4, 0);
  static constexpr int ORDER[3] = {1, 2, 0};
  for (int q : ORDER) {
    const double a = q * M_PI / 3.0;
    camera->position.set(cx + depth * std::sin(a), 0, cz + depth * std::cos(a));
    camera->up.set(0, 1, 0);
    camera->lookAt(cx, 0, cz);
    camera->updateMatrixWorld(true);
    camera->updateProjectionMatrix();
    renderer->render(*scene, *camera);
    renderer->readPixels(0, 0, side, side, slicePx.data());
    dilateSlice(slicePx, side);
    for (int y = 0; y < side; y++) {
      const uint8_t* srcRow = slicePx.data() + static_cast<size_t>(y) * static_cast<size_t>(side) * 4;
      uint8_t* dstRow = atlasPx.data() + (static_cast<size_t>(y) * static_cast<size_t>(atlasW) + static_cast<size_t>(q * side)) * 4;
      std::copy(srcRow, srcRow + static_cast<size_t>(side) * 4, dstRow);
    }
  }

  renderer->setRenderTarget(before);
  renderer->setClearColor(clear, alpha);
  renderer->autoClear = autoClear;

  // Atlas is encoded in sRGB (sRGBTransferOETF during baking), so srgb = true prevents dark conifers from crushing to black.
  TexturePtr atlas = dataTexture(std::move(atlasPx), atlasW, side, PixelFormat::RGBA);
  atlas->srgb = true;
  atlas->flipY = false;
  atlas->generateMipmaps = true;
  atlas->minFilter = Filter::LinearMipmapLinear;
  atlas->magFilter = Filter::Linear;
  atlas->wrapS = Wrapping::ClampToEdge;
  atlas->wrapT = Wrapping::ClampToEdge;
  atlas->anisotropy = 4;

  m.picture = target;
  m.atlas = atlas;
  m.pictureContext = gpu::contextGeneration();
  m.pictureUntextured = !decoded;
  if (m.far) {
    m.far->material->map = atlas;
    m.far->material->needsUpdate();
  } else {
    MaterialPtr mat = lambert({.map = atlas, .alphaTest = 0.3});
    patchTreeMaterial(*mat, true, sunDir_, sunColor_);
    m.far = instanced(crossedQuads(cx, cz, hw, m.y0, m.y1, side), mat, 16, "trees:model:far", false, false);
    group->add(m.far);
  }
  applySeason(m);
  if (transparent_) applyTransparency(m);
  return true;
}

void TreeModelRenderer::grow(std::vector<Part>& parts, size_t need) {
  for (Part& p : parts) {
    if (static_cast<size_t>(p.mesh->capacity()) >= need) continue;
    const std::shared_ptr<InstancedMesh> old = p.mesh;
    p.mesh = instanced(old->geometry, old->material, static_cast<int>(std::max(need, static_cast<size_t>(old->capacity()) * 2)), old->name, old->castShadow, old->receiveShadow);
    group->remove(old);
    old->dispose();
    group->add(p.mesh);
  }
}

void TreeModelRenderer::growFar(Model& m, size_t need) {
  if (!m.far || static_cast<size_t>(m.far->capacity()) >= need) return;
  const std::shared_ptr<InstancedMesh> old = m.far;
  m.far = instanced(old->geometry, old->material, static_cast<int>(std::max(need, static_cast<size_t>(old->capacity()) * 2)), old->name, false, false);
  group->remove(old);
  old->dispose();
  group->add(m.far);
}

void TreeModelRenderer::update(double x, double z, double fx, double fz) {
  const double flen = std::hypot(fx, fz);
  const bool hasDir = flen > 1e-4;
  if (hasDir) fx /= flen, fz /= flen;
  bool made = false;
  for (auto& [a, m] : models_) {
    if (!m.made && build(m)) made = true;
    if (m.made && renderer && !m.pictureFailed) {
      if (makePicture(m)) made = true;
      else if (!m.picture) m.pictureFailed = !renderer->available();
    }
  }
  const bool turned = !cinemaMode && hasDir && (fx * lastFx_ + fz * lastFz_ < 0.85);
  const bool optsChanged = nearReach != lastNear_ || midReach != lastMid_ || density != lastDensity_ ||
                           simplified != lastSimplified_ || cinemaMode != lastCinemaMode_ || fullCapOverride != lastFullCapOverride_;
  if (!made && !dirty_ && !turned && !optsChanged && std::hypot(x - lastX_, z - lastZ_) < 4) return;
  dirty_ = false;
  lastX_ = x;
  lastZ_ = z;
  lastNear_ = nearReach;
  lastMid_ = midReach;
  lastDensity_ = density;
  lastSimplified_ = simplified;
  lastCinemaMode_ = cinemaMode;
  lastFullCapOverride_ = fullCapOverride;
  if (hasDir) lastFx_ = fx, lastFz_ = fz;
  struct Near {
    double d;
    double score;
    const Tree* t;
    Model* m;
  };
  std::vector<Near> allNear;
  std::unordered_map<std::string, std::vector<const Tree*>> fullBy, midBy, farBy;
  std::vector<std::vector<const Tree*>> stockBy(patch::TREE_KINDS);
  for (const auto& [key, list] : perTile_)
    for (const Tree& t : list) {
      if (t.hidden) continue;
      const auto it = models_.find(t.asset);
      if (it == models_.end() || !it->second.made) stockBy[static_cast<size_t>(std::clamp(t.kind, 0, patch::TREE_KINDS - 1))].push_back(&t);
      else {
        const double dx = t.x - x, dz = t.z - z;
        const double d = std::hypot(dx, dz);
        // Trees behind the viewer are deprioritized in realtime gameplay; in cinemaMode keep radial symmetry to eliminate pan pop-in.
        double score = d;
        if (!cinemaMode && hasDir && d > 4.0) {
          const double dot = (dx * fx + dz * fz) / d;
          if (dot < -0.15) score = d * 2.5;
        }
        allNear.push_back({d, score, &t, &it->second});
      }
    }
  // Global cross-model sorting & triangle budgeting: nearest visible trees across all species share a single
  // triangle budget instead of multiplying per-model budgets by 4-5x.
  std::sort(allNear.begin(), allNear.end(), [](const Near& p, const Near& r) { return p.score < r.score; });
  const bool useGlobalBudget = !cinemaMode && fullCapOverride == 0;
  const double globalFullBudget = phone ? TREE_GLOBAL_FULL_BUDGET_PHONE : (simplified ? TREE_GLOBAL_FULL_BUDGET_HIGH : TREE_GLOBAL_FULL_BUDGET_DESKTOP);
  const double globalMidBudget = phone ? TREE_GLOBAL_MID_BUDGET_PHONE : (simplified ? TREE_GLOBAL_MID_BUDGET_HIGH : TREE_GLOBAL_MID_BUDGET_DESKTOP);
  double usedFullTris = 0.0;
  double usedMidTris = 0.0;
  std::unordered_map<const Model*, std::pair<size_t, size_t>> caps;
  for (auto& [a, m] : models_) {
    m.full_ = m.mid_ = m.far_ = 0;
    const size_t fullCap = fullCapOverride > 0
                               ? fullCapOverride
                               : (cinemaMode ? size_t(20000) : static_cast<size_t>(treeFullCount(m.triangles, phone, simplified)));
    const size_t midBudgetCap = cinemaMode ? size_t(20000) : ((phone || simplified) ? TREE_MID_CAP_HIGH : TREE_MID_CAP_DESKTOP);
    const size_t midCap = std::min(midCount, midBudgetCap);
    caps[&m] = {fullCap, midCap};
  }
  for (const Near& n : allNear) {
    Model& m = *n.m;
    const auto [fullCap, midCap] = caps[&m];
    const bool pictures = m.far != nullptr;
    const double midFar = pictures ? midReach : (cinemaMode ? std::max(midReach, 3500.0) : 400.0);
    auto& full = fullBy[m.asset];
    auto& mid = midBy[m.asset];
    auto& far = farBy[m.asset];
    const double triFull = std::max(1.0, m.triangles);
    const double triMid = std::max(1.0, m.midTriangles);
    const bool fullFits = !useGlobalBudget || full.empty() || (usedFullTris + triFull <= globalFullBudget);
    const bool midFits = !useGlobalBudget || (usedMidTris + triMid <= globalMidBudget);
    if (n.d < nearReach && full.size() < fullCap && fullFits) {
      full.push_back(n.t);
      usedFullTris += triFull;
    } else if (!m.mid.empty() && n.d < midFar && mid.size() < midCap && midFits) {
      mid.push_back(n.t);
      usedMidTris += triMid;
    } else if (pictures) {
      // (far off, a share of them – as the stock trees: render/props.cpp PropRenderer::update – disabled in cinemaMode)
      if (!cinemaMode) {
        const double share = (n.d < 420 ? 1 : n.d < 800 ? 0.55 : n.d < 1200 ? 0.3 : 0.16) * density;
        if (share < 1 && hash01(std::floor(n.t->x * 4) * 7919 + std::floor(n.t->z * 4)) >= share) continue;
      }
      far.push_back(n.t);
    } else {
      // Fall back to low-poly stock tree while impostor picture is pending so triangle budgets stay bounded.
      stockBy[static_cast<size_t>(std::clamp(n.t->kind, 0, patch::TREE_KINDS - 1))].push_back(n.t);
    }
  }
  Matrix4 inst, out;
  Quaternion q;
  const Vector3 up(0, 1, 0);
  const auto place = [&](const Tree& t, double yOffset) {
    if (std::abs(t.pitch) > 1e-6 || std::abs(t.roll) > 1e-6) q.setFromEuler(Euler(t.pitch, t.yaw, t.roll, Euler::YXZ));
    else q.setFromAxisAngle(up, t.yaw);
    const double syEff = t.sy * heightScale_;
    inst.compose(Vector3(t.x, t.y + yOffset * syEff, t.z), q, Vector3(t.sx, syEff, t.sz));
  };
  const bool trunkOnlyShadows = phone || simplified;
  for (auto& [a, m] : models_) {
    if (!m.made) continue;
    const auto& full = fullBy[a];
    const auto& mid = midBy[a];
    const auto& far = farBy[a];
    // Ground models whose geometry floats above local y = 0.
    const double yOff = m.y0 > 0.02 ? -m.y0 : 0.0;
    grow(m.full, full.size());
    grow(m.mid, mid.size());
    const auto lay = [&](std::vector<Part>& parts, const std::vector<const Tree*>& trees, bool castShad) {
      for (Part& p : parts) {
        for (size_t i = 0; i < trees.size(); i++) {
          place(*trees[i], yOff);
          p.mesh->setMatrixAt(static_cast<int>(i), out.multiplyMatrices(inst, p.at));
        }
        p.mesh->count = static_cast<int>(trees.size());
        p.mesh->castShadow = castShad && (!trunkOnlyShadows || !p.foliage);
        p.mesh->instanceMatrix->needsUpdate();
        p.mesh->computeBoundingSphere();
      }
    };
    lay(m.full, full, shadows && !transparent_);
    lay(m.mid, mid, false);
    if (m.far) {
      growFar(m, far.size());
      for (size_t i = 0; i < far.size(); i++) {
        place(*far[i], yOff);
        m.far->setMatrixAt(static_cast<int>(i), inst);
      }
      m.far->count = static_cast<int>(far.size());
      m.far->instanceMatrix->needsUpdate();
      m.far->computeBoundingSphere();
    }
    m.full_ = full.size();
    m.mid_ = mid.size();
    m.far_ = far.size();
  }
  // the trees whose model is not here (yet): as the stock tree of their kind and height (respecting shadows and far thinning)
  stockShown_ = 0;
  if (stock) {
    if (stock_.size() < static_cast<size_t>(patch::TREE_KINDS)) stock_.resize(patch::TREE_KINDS);
    for (int k = 0; k < patch::TREE_KINDS; k++) {
      std::vector<const Tree*> trees;
      trees.reserve(stockBy[static_cast<size_t>(k)].size());
      for (const Tree* t : stockBy[static_cast<size_t>(k)]) {
        if (!cinemaMode) {
          const double d = std::hypot(t->x - x, t->z - z);
          const double share = (d < 420 ? 1 : d < 800 ? 0.55 : d < 1200 ? 0.3 : 0.16) * density;
          if (share < 1 && hash01(std::floor(t->x * 4) * 7919 + std::floor(t->z * 4)) >= share) continue;
        }
        trees.push_back(t);
      }
      std::shared_ptr<InstancedMesh>& mesh = stock_[static_cast<size_t>(k)];
      if (trees.empty() && !mesh) continue;
      if (!mesh || static_cast<size_t>(mesh->capacity()) < trees.size()) {
        const auto [geo, mat] = stock(k);
        if (!geo || !mat) continue;
        if (mesh) {
          group->remove(mesh);
          mesh->dispose();
        }
        mesh = instanced(geo, mat, static_cast<int>(std::max<size_t>(16, trees.size() * 2)), "trees:model:stock", shadows, true);
        group->add(mesh);
      }
      for (size_t i = 0; i < trees.size(); i++) {
        const Tree& t = *trees[i];
        const double wide = treeWidth(k, t.h, 0.5);
        q.setFromAxisAngle(up, t.yaw);
        inst.compose(Vector3(t.x, t.y - 0.15, t.z), q, Vector3(wide, t.h * heightScale_, wide));
        mesh->setMatrixAt(static_cast<int>(i), inst);
      }
      mesh->count = static_cast<int>(trees.size());
      mesh->castShadow = shadows && !transparent_;
      mesh->instanceMatrix->needsUpdate();
      mesh->computeBoundingSphere();
      stockShown_ += trees.size();
    }
  }
}

RenderTargetPtr TreeModelRenderer::pictureOf(const std::string& asset) const {
  const auto it = models_.find(asset);
  return it == models_.end() ? nullptr : it->second.picture;
}

TreeModelRenderer::Stats TreeModelRenderer::stats() const {
  Stats s;
  for (const auto& [key, list] : perTile_) s.trees += list.size();
  for (const auto& [a, m] : models_) {
    s.full += m.full_;
    s.mid += m.mid_;
    s.far += m.far_;
    if (m.made) s.models++;
    if (m.far) s.pictures++;
    s.triangles += static_cast<double>(m.full_) * m.triangles + static_cast<double>(m.mid_) * m.midTriangles + static_cast<double>(m.far_) * 12;
  }
  s.stock = stockShown_;
  return s;
}

}  // namespace fs
