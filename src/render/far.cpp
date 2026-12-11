// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/far.ts @ v1.7.7
#include "render/far.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "core/js.h"
#include "render/glsl_gen.h"
#include "world/cover.h"

namespace fs {

namespace {

/** cells (of 100 m) along a side of a chunk */
constexpr int CHUNK = 32;

const char* const FAR_ATMOS_PARS =
    "varying vec3 vFarWorld;\n"
    "uniform vec3 uFarSunDir;\n"
    "uniform vec3 uFarZenith;\n"
    "uniform vec3 uFarHorizon;\n"
    "uniform vec3 uFarSunCol;\n"
    "uniform float uFarRadius;\n"
    "float fsFarHash( vec2 p ) {\n"
    "\tp = fract( p * vec2( 123.34, 456.21 ) );\n"
    "\tp += dot( p, p + 45.32 );\n"
    "\treturn fract( p.x * p.y );\n"
    "}\n"
    "float fsFarNoise( vec2 p ) {\n"
    "\tvec2 i = floor( p ); vec2 f = fract( p ); f = f * f * ( 3.0 - 2.0 * f );\n"
    "\treturn mix( mix( fsFarHash( i ), fsFarHash( i + vec2( 1.0, 0.0 ) ), f.x ),\n"
    "\t            mix( fsFarHash( i + vec2( 0.0, 1.0 ) ), fsFarHash( i + vec2( 1.0, 1.0 ) ), f.x ), f.y );\n"
    "}\n";

const char* const FAR_MACRO_DETAIL =
    "{\n"
    "\tfloat fDist = length( vFarXZ - uCam );\n"
    "\tfloat detailFade = 1.0 - smoothstep( 2400.0, 9600.0, fDist );\n"
    "\tfloat m1 = fsFarNoise( vFarXZ * 0.0055 );\n"
    "\tfloat m2 = fsFarNoise( vFarXZ * 0.022 + vec2( 13.7, 7.1 ) );\n"
    "\tfloat m3 = fsFarNoise( vFarXZ * 0.085 + vec2( 31.4, 19.2 ) );\n"
    "\tfloat pat = mix( 0.85, 1.15, m1 * 0.55 + m2 * 0.30 + m3 * 0.15 );\n"
    "\tfloat isLand = 1.0 - smoothstep( 0.01, 0.05, diffuseColor.b - diffuseColor.g ) * step( diffuseColor.r + 0.04, diffuseColor.b );\n"
    "\tdiffuseColor.rgb *= mix( 1.0, pat, detailFade * isLand );\n"
    "\tfloat ridge = smoothstep( 180.0, 420.0, vFarWorld.y );\n"
    "\tdiffuseColor.rgb *= mix( vec3( 1.0 ), vec3( 0.94, 0.97, 1.02 ), ridge * 0.24 * isLand );\n"
    "}\n";

const char* const FAR_AERIAL_BLEND =
    "{\n"
    "\tvec3 toFrag = vFarWorld - cameraPosition;\n"
    "\tfloat farDist = length( toFrag );\n"
    "\tvec3 viewRay = toFrag / max( farDist, 1.0 );\n"
    "\tfloat sunCos = max( dot( viewRay, uFarSunDir ), 0.0 );\n"
    "\tfloat dayK = smoothstep( - 0.08, 0.16, uFarSunDir.y );\n"
    "\tfloat baseFog = 0.0;\n"
    "\t#ifdef USE_FOG\n"
    "\t\t#ifdef FOG_EXP2\n"
    "\t\t\tbaseFog = 1.0 - exp( - fogDensity * fogDensity * vFogDepth * vFogDepth );\n"
    "\t\t#else\n"
    "\t\t\tbaseFog = smoothstep( fogNear, fogFar, vFogDepth );\n"
    "\t\t#endif\n"
    "\t#endif\n"
    "\t// Exponential Rayleigh aerial scattering + clean horizon dissolve matching Sky::dome\n"
    "\tfloat aerial = 1.0 - exp( - max( farDist - 400.0, 0.0 ) * 0.00024 );\n"
    "\tfloat outerFade = smoothstep( uFarRadius * 0.62, uFarRadius * 0.96, farDist );\n"
    "\tfloat elevClear = smoothstep( 0.015, 0.12, max( viewRay.y, 0.0 ) );\n"
    "\tfloat hazeFactor = clamp( max( max( baseFog, aerial * mix( 0.80, 0.50, elevClear ) ), outerFade ), 0.0, 1.0 );\n"
    "\tfloat luma = dot( gl_FragColor.rgb, vec3( 0.2126, 0.7152, 0.0722 ) );\n"
    "\tgl_FragColor.rgb = mix( gl_FragColor.rgb, vec3( luma ), aerial * 0.30 );\n"
    "\tvec3 rayleigh = mix( uFarHorizon, mix( uFarHorizon, uFarZenith, 0.24 ), ( 1.0 - outerFade ) * 0.42 * dayK );\n"
    "\tvec3 mieGlow = uFarSunCol * ( pow( sunCos, 4.0 ) * 0.06 + pow( sunCos, 24.0 ) * 0.22 ) * dayK;\n"
    "\tvec3 horizonSky = mix( rayleigh, uFarHorizon, smoothstep( 0.35, 0.95, hazeFactor ) ) + mieGlow * mix( 0.65, 1.0, outerFade );\n"
    "\tgl_FragColor.rgb = mix( gl_FragColor.rgb, horizonSky, hazeFactor );\n"
    "}\n";

}  // namespace

void FarTerrain::setSeason(const std::function<void(Material&)>& patch) {
  if (atmosPatch_ && material_->patch == atmosPatch_ && basePatch_) material_->patch = basePatch_;
  patch(*material_);
  basePatch_ = material_->patch;
  atmosBaseKey_.clear();
  syncAtmosphere();
}

void FarTerrain::setSky(const UniformPtr& sunDir, const UniformPtr& zenith, const UniformPtr& horizon, const UniformPtr& sunColor) {
  const bool changed = (uSunDir_ != sunDir || uZenith_ != zenith || uHorizon_ != horizon || uSunColor_ != sunColor);
  uSunDir_ = sunDir;
  uZenith_ = zenith;
  uHorizon_ = horizon;
  uSunColor_ = sunColor;
  if (changed) atmosBaseKey_.clear();
  syncAtmosphere();
}

void FarTerrain::syncAtmosphere() {
  if (!uSunDir_ || !uZenith_ || !uHorizon_ || !uSunColor_ || !material_) return;
  if (material_->patch != atmosPatch_) basePatch_ = material_->patch;
  if (!basePatch_) return;
  if (material_->patch == atmosPatch_ && atmosBaseKey_ == basePatch_->key) return;
  atmosBaseKey_ = basePatch_->key;
  auto p = std::make_shared<ShaderPatch>(*basePatch_);
  p->key = atmosBaseKey_ + "|fs-far-atmos";
  p->after(ShaderPatch::Vertex, "common", "varying vec3 vFarWorld;\n");
  p->after(ShaderPatch::Vertex, "begin_vertex", "vFarWorld = ( modelMatrix * vec4( transformed, 1.0 ) ).xyz;\n");
  p->after(ShaderPatch::Fragment, "common", FAR_ATMOS_PARS);
  p->after(ShaderPatch::Fragment, "color_fragment", FAR_MACRO_DETAIL);
  p->after(ShaderPatch::Fragment, "opaque_fragment", FAR_AERIAL_BLEND);
  p->replace(ShaderPatch::Fragment, "fog_fragment", "// aerial perspective & fog blended in linear space above\n");
  p->uniform("uFarSunDir", uSunDir_)
      .uniform("uFarZenith", uZenith_)
      .uniform("uFarHorizon", uHorizon_)
      .uniform("uFarSunCol", uSunColor_)
      .uniform("uFarRadius", uFarRadius_);
  atmosPatch_ = std::move(p);
  material_->patch = atmosPatch_;
  material_->needsUpdate();
}

FarTerrain::FarTerrain() {
  group->name = "far ground";
  // (both sides: the skirts that close the gaps between chunks of other steps face either way)
  material_ = lambert({.vertexColors = true, .side = Side::Double, .polygonOffset = true, .polygonOffsetFactor = 2, .polygonOffsetUnits = 4});
  // (the original's hook leaves out what lies within uInner of uCam: the shader is the captured one)
  material_->patch = gamePatch("far");
  material_->patch->uniforms["uInner"] = uInner_;
  material_->patch->uniforms["uCam"] = uCam_;
  Color c;
  const Color haze(0x9fb0bf);
  for (const auto hex : COVER_COLORS) {
    c.setHex(hex).lerp(haze, 0.12);
    colours_.push_back({c.r, c.g, c.b});
  }
}

void FarTerrain::set(std::optional<FarGround> data) {
  this->data = std::move(data);
  for (auto& entry : chunks_) drop(entry.second);
  chunks_.clear();
  // (2.6 lane n: what patches put on the file's heights stays on the new grid's)
  fileHeights_ = this->data ? this->data->heights : std::vector<uint16_t>();
  lifted_.clear();
  applyLift(nullptr);
}

// --- 2.6 lane n ---
void FarTerrain::applyLift(std::unordered_set<size_t>* changed) {
  if (!data || fileHeights_.size() != data->heights.size()) return;
  FarGround& f = *data;
  const auto put = [&](size_t k, uint16_t v) {
    if (f.heights[k] == v) return;
    f.heights[k] = v;
    if (changed) changed->insert(k);
  };
  // (the points that are lifted no more: as the file has them)
  for (const size_t k : lifted_)
    if (k < f.heights.size() && !lift_.count(k)) put(k, fileHeights_[k]);
  lifted_.clear();
  for (const auto& [k, dy] : lift_) {
    if (k >= fileHeights_.size() || fileHeights_[k] == FAR_NONE || !(f.step > 0)) continue;
    const double v = std::round(fileHeights_[k] + dy / f.step);
    put(k, static_cast<uint16_t>(std::clamp(v, 0.0, static_cast<double>(FAR_NONE - 1))));
    lifted_.insert(k);
  }
}

size_t FarTerrain::setLift(const std::unordered_map<size_t, double>& lift) {
  lift_ = lift;
  std::unordered_set<size_t> changed;
  applyLift(&changed);
  if (!data || changed.empty()) return changed.size();
  // the chunks that show one of them (a point on a chunk's edge is the next one's too – and its skirt's): made anew by `update`
  const FarGround& f = *data;
  std::unordered_set<std::string> stale;
  for (const size_t k : changed) {
    const int i = static_cast<int>(k % static_cast<size_t>(f.w)), j = static_cast<int>(k / static_cast<size_t>(f.w));
    for (int cj = (j - 1) / CHUNK - 1; cj <= (j + 1) / CHUNK; cj++)
      for (int ci = (i - 1) / CHUNK - 1; ci <= (i + 1) / CHUNK; ci++)
        if (ci >= 0 && cj >= 0) stale.insert(jsStr(static_cast<double>(ci)) + "_" + jsStr(static_cast<double>(cj)));
  }
  for (const std::string& key : stale) {
    const auto it = chunks_.find(key);
    if (it == chunks_.end()) continue;
    drop(it->second);
    chunks_.erase(it);
  }
  return changed.size();
}
// --- lane n: end ---

void FarTerrain::update(double x, double z, int budget) {
  uInner_->value = inner;
  uFarRadius_->value = radius;
  std::get<Vector2>(uCam_->value).set(x, z);
  syncAtmosphere();
  if (!data || !group->visible) return;
  const FarGround& f = *data;
  const double size = CHUNK * f.cell;
  const double ci0 = std::floor((x - radius - f.minX) / size);
  const double ci1 = std::floor((x + radius - f.minX) / size);
  const double cj0 = std::floor((z - radius - f.minZ) / size);
  const double cj1 = std::floor((z + radius - f.minZ) / size);
  std::unordered_set<std::string> want;
  struct Todo {
    std::string key;
    int i;
    int j;
    double d;
    int step;
  };
  std::vector<Todo> todo;
  // (counted in numbers as the original counts: a camera that is nowhere wants no chunk)
  for (double j = jsMax(0, cj0); j <= cj1 && j * CHUNK < f.h - 1; j++) {
    for (double i = jsMax(0, ci0); i <= ci1 && i * CHUNK < f.w - 1; i++) {
      // the nearest point of the chunk
      const double x0 = f.minX + i * size;
      const double z0 = f.minZ + j * size;
      const double nx = jsMax(x0, jsMin(x0 + size, x));
      const double nz = jsMax(z0, jsMin(z0 + size, z));
      const double d = std::hypot(nx - x, nz - z);
      if (d > radius) continue;
      // (wholly inside the tiles' circle: not needed)
      const double fx = jsMax(std::fabs(x0 - x), std::fabs(x0 + size - x));
      const double fz = jsMax(std::fabs(z0 - z), std::fabs(z0 + size - z));
      if (std::hypot(fx, fz) < inner) continue;
      const int step = d < 5000 ? 1 : d < 14000 ? 2 : 4;
      const std::string key = jsStr(i) + "_" + jsStr(j);
      want.insert(key);
      const auto have = chunks_.find(key);
      if (have == chunks_.end() || have->second.step != step) todo.push_back({key, static_cast<int>(i), static_cast<int>(j), d, step});
    }
  }
  for (auto it = chunks_.begin(); it != chunks_.end();) {
    if (want.count(it->first)) {
      ++it;
      continue;
    }
    drop(it->second);
    it = chunks_.erase(it);
  }
  std::stable_sort(todo.begin(), todo.end(), [](const Todo& a, const Todo& b) { return a.d < b.d; });
  for (size_t k = 0; k < todo.size() && static_cast<double>(k) < budget; k++) {
    const Todo& t = todo[k];
    const auto old = chunks_.find(t.key);
    if (old != chunks_.end()) drop(old->second);
    const std::shared_ptr<Mesh> mesh = build(f, t.i, t.j, t.step);
    if (!mesh) {
      chunks_.erase(t.key);
      continue;
    }
    group->add(mesh);
    chunks_[t.key] = Chunk{mesh, t.step};
  }
}

void FarTerrain::drop(Chunk& ch) {
  group->remove(ch.mesh);
  ch.mesh->geometry->dispose();
}

std::shared_ptr<Mesh> FarTerrain::build(const FarGround& f, int ci, int cj, int step) {
  const int i0 = ci * CHUNK;
  const int j0 = cj * CHUNK;
  const int n = CHUNK / step + 1;
  const double ox = f.minX + i0 * f.cell;
  const double oz = f.minZ + j0 * f.cell;
  std::vector<float> pos(static_cast<size_t>(n * n + 4 * n) * 3);
  std::vector<float> col(static_cast<size_t>(n * n + 4 * n) * 3);
  int known = 0;
  const auto at = [&](int a, int b) {
    const int i = std::min(f.w - 1, i0 + a * step);
    const int j = std::min(f.h - 1, j0 + b * step);
    return static_cast<size_t>(j) * static_cast<size_t>(f.w) + static_cast<size_t>(i);
  };
  for (int b = 0; b < n; b++) {
    for (int a = 0; a < n; a++) {
      const size_t k = at(a, b);
      const double v = f.heights[k];
      const double y = v == FAR_NONE ? JS_NAN : f.base + v * f.step;
      if (!std::isnan(y)) known++;
      const size_t o = static_cast<size_t>(b * n + a) * 3;
      pos[o] = static_cast<float>(a * step * f.cell);
      // (a little below the ground as it is: where both are drawn the tiles win)
      pos[o + 1] = static_cast<float>(std::isnan(y) ? 0 : y - 1.5);
      pos[o + 2] = static_cast<float>(b * step * f.cell);
      const std::array<double, 3>& c = f.cover[k] < colours_.size() ? colours_[f.cover[k]] : colours_[0];
      col[o] = static_cast<float>(c[0]);
      col[o + 1] = static_cast<float>(c[1]);
      col[o + 2] = static_cast<float>(c[2]);
    }
  }
  if (known == 0) return nullptr;
  // the skirt: each edge point again, 40 m lower
  std::vector<uint32_t> edge;
  for (int a = 0; a < n; a++) edge.push_back(static_cast<uint32_t>(a));
  for (int b = 1; b < n; b++) edge.push_back(static_cast<uint32_t>(b * n + n - 1));
  for (int a = n - 2; a >= 0; a--) edge.push_back(static_cast<uint32_t>((n - 1) * n + a));
  for (int b = n - 2; b > 0; b--) edge.push_back(static_cast<uint32_t>(b * n));
  for (size_t e = 0; e < edge.size(); e++) {
    const size_t k = edge[e];
    const size_t o = (static_cast<size_t>(n * n) + e) * 3;
    pos[o] = pos[k * 3];
    pos[o + 1] = static_cast<float>(pos[k * 3 + 1] - 40.0);
    pos[o + 2] = pos[k * 3 + 2];
    col[o] = col[k * 3];
    col[o + 1] = col[k * 3 + 1];
    col[o + 2] = col[k * 3 + 2];
  }
  std::vector<uint32_t> idx;
  for (int b = 0; b + 1 < n; b++) {
    for (int a = 0; a + 1 < n; a++) {
      const uint32_t k = static_cast<uint32_t>(b * n + a);
      const uint32_t un = static_cast<uint32_t>(n);
      idx.insert(idx.end(), {k, k + un, k + 1, k + 1, k + un, k + un + 1});
    }
  }
  for (size_t e = 0; e < edge.size(); e++) {
    const uint32_t a = edge[e];
    const uint32_t b = edge[(e + 1) % edge.size()];
    const uint32_t sa = static_cast<uint32_t>(static_cast<size_t>(n * n) + e);
    const uint32_t sb = static_cast<uint32_t>(static_cast<size_t>(n * n) + ((e + 1) % edge.size()));
    idx.insert(idx.end(), {a, sa, b, b, sa, sb});
  }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  g->setAttribute("color", attr(std::move(col), 3));
  g->setIndex(idx);
  g->computeVertexNormals();
  g->computeBoundingSphere();
  auto mesh = make<Mesh>(g, material_);
  mesh->position.set(ox, 0, oz);
  mesh->matrixAutoUpdate = false;
  mesh->updateMatrix();
  mesh->receiveShadow = false;
  mesh->castShadow = false;
  return mesh;
}

}  // namespace fs
