// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/grass.ts @ v1.7.7
#include "render/grass.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/geom.h"
#include "core/js.h"
#include "world/cover.h"

namespace fs {

namespace {

/** A grass blade: a tapered curved quad from root (y=0) to tip (y=1). */
GeometryPtr grassGeometry() {
  auto g = make<BufferGeometry>();
  // Tapered blade quad (two triangles): full width at root, narrowed tip
  std::vector<float> pos = {
      -0.5f, 0.0f, 0.0f, 0.5f, 0.0f, 0.0f, 0.22f, 1.0f, 0.0f,
      -0.5f, 0.0f, 0.0f, 0.22f, 1.0f, 0.0f, -0.22f, 1.0f, 0.0f,
  };
  // The tip leans back gently so each blade reads naturally from above and at eye level
  for (size_t i = 0; i < pos.size(); i += 3) {
    const double y = pos[i + 1];
    pos[i + 2] = static_cast<float>(pos[i + 2] + y * y * 0.35);
  }
  g->setAttribute("position", attr(std::move(pos), 3));
  // 0 at root vertices (0, 1, 3), 1 at tip vertices (2, 4, 5)
  g->setAttribute("bend", attr(std::vector<float>{0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f}, 1));
  g->setAttribute("color", attr(std::vector<float>(18, 1.0f), 3));
  g->setIndex(std::vector<uint32_t>{0, 1, 2, 3, 4, 5});
  return g;
}

const char* const GRASS_VERT = R"GLSL(
        attribute float bend;
        uniform float uTime;
        uniform vec2 uWind;
        uniform float uReach;
        varying vec3 vCol;
        varying float vBend;
        varying float vDist;
        varying vec3 vWorldPos;
        varying vec3 vNormalW;
        #include <fog_pars_vertex>
        void main() {
          vCol = color;
          #ifdef USE_INSTANCING_COLOR
          vCol *= instanceColor;
          #endif
          vBend = bend;
          #ifdef USE_INSTANCING
          vec4 baseW = modelMatrix * instanceMatrix * vec4(0.0, 0.0, 0.0, 1.0);
          vec3 instFwd = normalize((modelMatrix * instanceMatrix * vec4(0.0, 0.0, 1.0, 0.0)).xyz);
          #else
          vec4 baseW = modelMatrix * vec4(0.0, 0.0, 0.0, 1.0);
          vec3 instFwd = normalize((modelMatrix * vec4(0.0, 0.0, 1.0, 0.0)).xyz);
          #endif
          float dist = distance(baseW.xyz, cameraPosition);
          vDist = dist;
          float reachFade = 1.0 - smoothstep(uReach * 0.78, uReach, dist);
          vec3 p = position;
          p.y *= reachFade;
          // Rolling world-space wind wave ripple across the grass cover
          float wave = sin(baseW.x * 0.6 + baseW.z * 0.45 + uTime * 2.1);
          float gust = sin(baseW.x * 0.15 + baseW.z * 0.11 + uTime * 1.4 + 1.3);
          float sway = (wave * 0.14 + gust * 0.07) * bend * bend;
          p.x += uWind.x * sway;
          p.z += uWind.y * sway;
          #ifdef USE_INSTANCING
          vec4 instPos = instanceMatrix * vec4(p, 1.0);
          #else
          vec4 instPos = vec4(p, 1.0);
          #endif
          vec4 wp = modelMatrix * instPos;
          vWorldPos = wp.xyz;
          vNormalW = normalize(mix(instFwd, vec3(0.0, 1.0, 0.0), 0.52 + 0.34 * bend));
          vec4 mvPosition = modelViewMatrix * instPos;
          gl_Position = projectionMatrix * mvPosition;
          #include <fog_vertex>
        }
      )GLSL";
const char* const GRASS_FRAG = R"GLSL(
        uniform vec3 uSunDir;
        uniform vec3 uSunColor;
        uniform vec3 uSkyColor;
        uniform vec3 uGroundColor;
        uniform float uSunIntensity;
        uniform float uReach;
        varying vec3 vCol;
        varying float vBend;
        varying float vDist;
        varying vec3 vWorldPos;
        varying vec3 vNormalW;
        #include <fog_pars_fragment>
        void main() {
          float fade = 1.0 - smoothstep(uReach * 0.78, uReach, vDist);
          if (fade <= 0.01) discard;
          // Grounded linear albedo matching Poly Haven meadow/grass turf
          vec3 base = pow(clamp(vCol * vec3(0.56, 0.64, 0.44), 0.0, 1.0), vec3(2.2));
          base = mix(base * vec3(0.84, 0.94, 0.80), base * vec3(1.12, 1.06, 0.78), vBend);
          vec3 n = normalize(vNormalW);
          if (!gl_FrontFacing) n = normalize(mix(-n, vec3(0.0, 1.0, 0.0), 0.65));
          vec3 viewDir = normalize(cameraPosition - vWorldPos);
          float sunUp = smoothstep(-0.04, 0.16, uSunDir.y) * uSunIntensity;
          // Wrapped sun directional diffuse
          float wrapNdl = clamp((dot(n, uSunDir) + 0.35) / 1.35, 0.0, 1.0);
          vec3 direct = uSunColor * (wrapNdl * 1.15 * sunUp);
          // Hemisphere sky/ground ambient (naturally dims at dusk/night)
          float hemiK = 0.45 + 0.55 * clamp(n.y, 0.0, 1.0);
          vec3 ambient = mix(uGroundColor, uSkyColor, hemiK) * (0.28 + 0.48 * sunUp);
          // Backlit subsurface translucency through sunlit blade tips
          float back = pow(max(dot(viewDir, -uSunDir), 0.0), 3.0) * vBend * 0.35 * sunUp;
          vec3 translucency = uSunColor * vec3(0.95, 1.05, 0.45) * (back * 1.35);
          // Root-to-tip ambient occlusion grounding blades into turf
          float ao = mix(0.42, 1.08, smoothstep(0.0, 0.85, vBend));
          vec3 col = base * (direct + ambient + translucency) * ao;
          gl_FragColor = vec4(col, 1.0);
          #include <tonemapping_fragment>
          #include <colorspace_fragment>
          #include <fog_fragment>
        }
      )GLSL";

}  // namespace

GrassRenderer::GrassRenderer() : geo_(grassGeometry()) {
  // Vertex colours enabled so ShaderMaterial receives built-in `color` and `instanceColor`
  mat_ = shaderMaterial(
      GRASS_VERT, GRASS_FRAG,
      {{"uTime", uTime_},
       {"uWind", uWind_},
       {"uSunDir", uSunDir_},
       {"uSunColor", uSunColor_},
       {"uSkyColor", uSkyColor_},
       {"uGroundColor", uGroundColor_},
       {"uSunIntensity", uSunIntensity_},
       {"uReach", uReach_}},
      {.vertexColors = true, .side = Side::Double, .fog = true});
}

void GrassRenderer::setLight(const Vector3& sunDir, const Color& sunColor, double sunIntensity,
                             const Color& skyColor, const Color& groundColor) {
  std::get<Vector3>(uSunDir_->value).copy(sunDir);
  std::get<Color>(uSunColor_->value).copy(sunColor);
  uSunIntensity_->value = std::clamp(sunIntensity, 0.0, 1.5);
  std::get<Color>(uSkyColor_->value).copy(skyColor);
  std::get<Color>(uGroundColor_->value).copy(groundColor);
}

void GrassRenderer::setEnabled(bool on) {
  if (enabled_ == on) return;
  enabled_ = on;
  for (auto& [key, t] : perTile_)
    for (Patch& g : t.patches) g.mesh->visible = on;
}

void GrassRenderer::add(LoadedTile& tile) {
  if (perTile_.count(tile.key)) return;
  const TileHeader& h = tile.header;
  const int cn = h.coverN;
  const std::vector<uint8_t>& cov = tile.cover;
  const int n = h.terrainN;
  const double step = h.size / (n - 1);
  const double half = h.size / 2;
  const std::vector<float>& heights = tile.heights;
  // Build a lightweight per-tile road/sidewalk exclusion bitmap from the tile's `ground` mesh (with ~1.5 m padding)
  // so 3D grass blades never spawn on road asphalt, kerbs, or sidewalks even where coarse coverN cells bleed across curbs.
  constexpr int MASK_N = 256;
  const double maskCell = h.size > 0.0 ? (h.size / MASK_N) : 1.0;
  std::vector<uint8_t> roadMask;
  if (tile.group && h.size > 0.0) {
    const Mesh* groundMesh = nullptr;
    for (const ObjectPtr& ch : tile.group->children) {
      if (ch && ch->name == "ground" && ch->type == ObjectType::Mesh) {
        groundMesh = static_cast<const Mesh*>(ch.get());
        break;
      }
    }
    if (groundMesh && groundMesh->geometry && groundMesh->geometry->position()) {
      const BufferAttribute& gp = *groundMesh->geometry->position();
      const AttrPtr gmat = groundMesh->geometry->getAttribute("amat");
      const AttrPtr gidx = groundMesh->geometry->index;
      const size_t nVerts = gp.count();
      const auto isPavedMat = [](int m) -> bool {
        return (m <= GM_KERB && m != GM_GRASS) || m == GM_ASPHALT_OLD || m == GM_PATH || m == GM_CYCLE || m == GM_BAY;
      };
      std::vector<uint8_t> rawMask(static_cast<size_t>(MASK_N * MASK_N), 0);
      bool anyPaved = false;
      const auto markCell = [&](double lx, double lz) {
        if (lx < -half - 2.0 || lx > half + 2.0 || lz < -half - 2.0 || lz > half + 2.0) return;
        const int ix = std::clamp(static_cast<int>(std::floor((lx + half) / maskCell)), 0, MASK_N - 1);
        const int iz = std::clamp(static_cast<int>(std::floor((lz + half) / maskCell)), 0, MASK_N - 1);
        rawMask[static_cast<size_t>(iz * MASK_N + ix)] = 1;
        anyPaved = true;
      };
      if (gidx && gidx->count() >= 3) {
        const size_t nTris = gidx->count() / 3;
        for (size_t t = 0; t < nTris; t++) {
          const size_t i0 = static_cast<size_t>(gidx->at(t * 3));
          const size_t i1 = static_cast<size_t>(gidx->at(t * 3 + 1));
          const size_t i2 = static_cast<size_t>(gidx->at(t * 3 + 2));
          if (i0 >= nVerts || i1 >= nVerts || i2 >= nVerts) continue;
          if (gmat && !isPavedMat(static_cast<int>(gmat->at(i0))) &&
              !isPavedMat(static_cast<int>(gmat->at(i1))) &&
              !isPavedMat(static_cast<int>(gmat->at(i2)))) continue;
          const double x0 = gp.at(i0 * 3) * POS_XZ_SCALE, z0 = gp.at(i0 * 3 + 2) * POS_XZ_SCALE;
          const double x1 = gp.at(i1 * 3) * POS_XZ_SCALE, z1 = gp.at(i1 * 3 + 2) * POS_XZ_SCALE;
          const double x2 = gp.at(i2 * 3) * POS_XZ_SCALE, z2 = gp.at(i2 * 3 + 2) * POS_XZ_SCALE;
          markCell(x0, z0);
          markCell(x1, z1);
          markCell(x2, z2);
          const double minX = std::min({x0, x1, x2}), maxX = std::max({x0, x1, x2});
          const double minZ = std::min({z0, z1, z2}), maxZ = std::max({z0, z1, z2});
          const int ix0 = std::clamp(static_cast<int>(std::floor((minX + half) / maskCell)), 0, MASK_N - 1);
          const int ix1 = std::clamp(static_cast<int>(std::floor((maxX + half) / maskCell)), 0, MASK_N - 1);
          const int iz0 = std::clamp(static_cast<int>(std::floor((minZ + half) / maskCell)), 0, MASK_N - 1);
          const int iz1 = std::clamp(static_cast<int>(std::floor((maxZ + half) / maskCell)), 0, MASK_N - 1);
          const double area = (x1 - x0) * (z2 - z0) - (x2 - x0) * (z1 - z0);
          if (std::abs(area) < 1e-6) continue;
          const double sgn = area > 0.0 ? 1.0 : -1.0;
          for (int iz = iz0; iz <= iz1; iz++) {
            const double cz = -half + (iz + 0.5) * maskCell;
            for (int ix = ix0; ix <= ix1; ix++) {
              const double cx = -half + (ix + 0.5) * maskCell;
              const double e0 = ((x1 - x0) * (cz - z0) - (z1 - z0) * (cx - x0)) * sgn;
              const double e1 = ((x2 - x1) * (cz - z1) - (z2 - z1) * (cx - x1)) * sgn;
              const double e2 = ((x0 - x2) * (cz - z2) - (z0 - z2) * (cx - x2)) * sgn;
              if (e0 >= -1e-4 && e1 >= -1e-4 && e2 >= -1e-4) {
                rawMask[static_cast<size_t>(iz * MASK_N + ix)] = 1;
                anyPaved = true;
              }
            }
          }
        }
      } else {
        for (size_t i = 0; i < nVerts; i++) {
          if (gmat && !isPavedMat(static_cast<int>(gmat->at(i)))) continue;
          markCell(gp.at(i * 3) * POS_XZ_SCALE, gp.at(i * 3 + 2) * POS_XZ_SCALE);
        }
      }
      if (anyPaved) {
        const int pad = std::clamp(static_cast<int>(std::ceil(1.5 / maskCell)), 1, 10);
        roadMask.assign(static_cast<size_t>(MASK_N * MASK_N), 0);
        for (int iz = 0; iz < MASK_N; iz++) {
          for (int ix = 0; ix < MASK_N; ix++) {
            if (!rawMask[static_cast<size_t>(iz * MASK_N + ix)]) continue;
            const int z0 = std::max(0, iz - pad), z1 = std::min(MASK_N - 1, iz + pad);
            const int x0 = std::max(0, ix - pad), x1 = std::min(MASK_N - 1, ix + pad);
            for (int nz = z0; nz <= z1; nz++) {
              for (int nx = x0; nx <= x1; nx++) {
                roadMask[static_cast<size_t>(nz * MASK_N + nx)] = 1;
              }
            }
          }
        }
      }
    }
  }
  // (a blade about every 3.5 m in each direction – a meadow one can see the ground through,
  //  not a wall of grass: one InstancedMesh per tile, thinned further with the distance)
  const double spacing = 3.5;
  const int stride = std::max(1, static_cast<int>(jsRound(spacing / (h.size / cn))));
  struct Spot {
    double x, y, z, r;
  };
  std::vector<Spot> spots;
  for (int j = 0; j < cn; j += stride) {
    for (int i = 0; i < cn; i += stride) {
      const size_t c = static_cast<size_t>(j) * static_cast<size_t>(cn) + static_cast<size_t>(i);
      if (c >= cov.size() || cov[c] != COVER_GRASS) continue;
      const double fx = (i + 0.5) / cn;
      const double fz = (j + 0.5) / cn;
      const double lx = (fx - 0.5) * h.size;
      const double lz = (fz - 0.5) * h.size;
      if (!roadMask.empty()) {
        const int mi = std::clamp(static_cast<int>(std::floor((lx + half) / maskCell)), 0, MASK_N - 1);
        const int mj = std::clamp(static_cast<int>(std::floor((lz + half) / maskCell)), 0, MASK_N - 1);
        if (roadMask[static_cast<size_t>(mj * MASK_N + mi)]) continue;
      }
      // (the ground under it: the terrain grid, nearest sample)
      const int ti = static_cast<int>(std::min(static_cast<double>(n - 1), std::max(0.0, jsRound((lx + half) / step))));
      const int tj = static_cast<int>(std::min(static_cast<double>(n - 1), std::max(0.0, jsRound((lz + half) / step))));
      const size_t hi = static_cast<size_t>(tj) * static_cast<size_t>(n) + static_cast<size_t>(ti);
      spots.push_back({h.cx + lx, hi < heights.size() ? static_cast<double>(heights[hi]) : JS_NAN, h.cz + lz, hash01(i * 7 + j * 13 + h.ix)});
    }
  }
  // 2.6 lane perf: in cells of CELL metres, each its own mesh, its blades in an even mix so that drawing the first n of
  // them thins the cell evenly (2.6.0: one mesh for the whole tile, its blades row by row)
  TileGrass tg;
  tg.reach = reach;
  std::vector<std::vector<Spot>> cells(1);
  std::vector<std::pair<double, double>> mids{{h.cx, h.cz}};
  if (reach > 0) {
    const int nc = std::max(1, static_cast<int>(std::ceil(h.size / CELL - 1e-9)));
    const double cs = h.size / nc;
    cells.assign(static_cast<size_t>(nc * nc), {});
    mids.clear();
    for (int cj = 0; cj < nc; cj++)
      for (int ci = 0; ci < nc; ci++) mids.push_back({h.cx - half + (ci + 0.5) * cs, h.cz - half + (cj + 0.5) * cs});
    for (const Spot& s : spots) {
      const int ci = std::clamp(static_cast<int>((s.x - (h.cx - half)) / cs), 0, nc - 1);
      const int cj = std::clamp(static_cast<int>((s.z - (h.cz - half)) / cs), 0, nc - 1);
      cells[static_cast<size_t>(cj * nc + ci)].push_back(s);
    }
    for (std::vector<Spot>& c : cells)
      std::stable_sort(c.begin(), c.end(), [](const Spot& a, const Spot& b) { return hash01(a.x * 0.37 + a.z * 1.31) < hash01(b.x * 0.37 + b.z * 1.31); });
  } else cells[0] = std::move(spots);
  Matrix4 m4;
  Quaternion q;
  const Vector3 up(0, 1, 0);
  Color col;
  Vector3 sc;
  for (size_t ci = 0; ci < cells.size(); ci++) {
    const std::vector<Spot>& cell = cells[ci];
    if (cell.empty() && reach > 0) continue;
    const int total = static_cast<int>(cell.size());
    auto mesh = std::make_shared<InstancedMesh>(geo_, mat_, std::max(1, total));
    mesh->position.set(h.cx, h.yBase, h.cz);
    mesh->updateMatrix();
    for (int k = 0; k < total; k++) {
      const Spot& s = cell[static_cast<size_t>(k)];
      q.setFromAxisAngle(up, s.r * 6.283);
      const double hh = 0.22 + s.r * 0.16;
      sc.set(0.05 + s.r * 0.03, hh, 1);
      m4.compose(Vector3(s.x - h.cx, s.y - h.yBase, s.z - h.cz), q, sc);
      mesh->setMatrixAt(k, m4);
      // (a little colour apart: darker at the root, lighter at the tip, a touch of yellow)
      const double v = 0.7 + s.r * 0.5;
      col.setRGB(v * 0.82, v, v * 0.55);
      mesh->setColorAt(k, col);
    }
    mesh->instanceMatrix->needsUpdate();
    if (mesh->instanceColor) mesh->instanceColor->needsUpdate();
    mesh->computeBoundingSphere();
    mesh->name = "grass";
    mesh->visible = enabled_;
    // (no blades drawn before the first update says how many)
    if (reach > 0) mesh->count = 0;
    tile.group->add(mesh);
    tg.patches.push_back({mesh, mids[ci].first, mids[ci].second, total});
  }
  perTile_[tile.key] = std::move(tg);
  tileRev_++;
}

void GrassRenderer::remove(const std::string& key) {
  auto it = perTile_.find(key);
  if (it == perTile_.end()) return;
  for (Patch& p : it->second.patches) p.mesh->removeFromParent();
  perTile_.erase(it);
  tileRev_++;
}

void GrassRenderer::update(double x, double z, double dt) {
  time_ += dt;
  uTime_->value = time_;
  uReach_->value = reach > 0 ? reach : 900.0;
  if (!enabled_) return;
  const double dx = x - lastX_;
  const double dz = z - lastZ_;
  if (lastTileRev_ == tileRev_ && std::abs(density - lastDensity_) < 1e-6 && (dx * dx + dz * dz) <= 6.25) return;
  lastTileRev_ = tileRev_;
  lastDensity_ = density;
  lastX_ = x;
  lastZ_ = z;
  for (auto& [key, t] : perTile_)
    for (Patch& g : t.patches) {
      const double d = std::hypot(g.cx - x, g.cz - z);
      double frac;
      if (t.reach <= 0) frac = (d < 260 ? 1 : d < 500 ? 0.5 : d < 900 ? 0.2 : 0) * density;
      else {
        // (2.6 lane perf: by the cell's nearest corner – all of it near, fewer towards the reach, none beyond)
        const double nearest = std::max(0.0, d - CELL * 0.7072);
        frac = (nearest < t.reach * 0.5 ? 1 : nearest < t.reach ? 1 - (nearest - t.reach * 0.5) / t.reach : 0) * density;
      }
      g.mesh->count = static_cast<int>(std::max(0.0, std::min(static_cast<double>(g.total), jsRound(g.total * frac))));
    }
}

void GrassRenderer::dispose() {
  std::vector<std::string> keys;
  for (const auto& [key, g] : perTile_) keys.push_back(key);
  for (const std::string& key : keys) remove(key);
  geo_->dispose();
  mat_->dispose();
}

const InstancedMesh* GrassRenderer::meshOf(const std::string& key) const {
  auto it = perTile_.find(key);
  if (it == perTile_.end() || it->second.patches.empty()) return nullptr;
  // (2.6 lane perf: of a tile in cells, the one with the most blades drawn)
  const Patch* best = &it->second.patches[0];
  for (const Patch& p : it->second.patches)
    if (p.mesh->count > best->mesh->count) best = &p;
  return best->mesh.get();
}

}  // namespace fs
