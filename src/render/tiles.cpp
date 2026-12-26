// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/tiles.ts @ v1.7.7
#include "render/tiles.h"
#include "spatial/tilelod.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>

#include "core/js.h"
#include "core/threadpool.h"
#include "platform/canvas.h"
#include "platform/plat.h"
#include "render/assetmodels.h"
#include "render/coveredge.h"
#include "render/facadedetail.h"
#include "render/materials.h"
#include "render/water.h"
#include "world/cover.h"
#ifndef __EMSCRIPTEN__
#include "platform/native/canvas_native.h"
#endif

namespace fs {

namespace {

/** Fetches raw tile bytes (gzip decompression runs on the ThreadPool worker during tile build). */
Task<Bytes> fetchTile(std::function<Task<plat::Response>(std::string)> fetch, std::string url, double timeoutMs) {
  // (from a map stored in this browser, if one is in use: world/mappack)
  // (the port's, 2.1.3 / 3.0.0: one that does not answer aborts cleanly and retries instead of holding loading forever)
  Task<plat::Response> asked;
  if (fetch) {
    asked = fetch(url);
  } else {
    plat::Request req;
    req.url = url;
    req.timeoutMs = timeoutMs;
    asked = plat::fetch(std::move(req));
  }
  plat::Response res = co_await plat::within(std::move(asked), timeoutMs + 500);
  if (res.status == 0) throw std::runtime_error(url + ": timeout or network error");
  if (!res.ok()) throw std::runtime_error(url + ": HTTP " + std::to_string(res.status));
  co_return std::move(res.body);
}

/** a section's array as an attribute of a geometry (the array moves: the section is left empty) */
AttrPtr attrOf(SectionArray* s, int itemSize, bool normalized = false) {
  if (!s) return nullptr;
  switch (s->type) {
    case SectionType::U8: return attr(std::move(s->u8), itemSize, normalized);
    case SectionType::I8: return attr(std::move(s->i8), itemSize, normalized);
    case SectionType::U16: return attr(std::move(s->u16), itemSize, normalized);
    case SectionType::I16: return attr(std::move(s->i16), itemSize, normalized);
    case SectionType::U32: return attr(std::move(s->u32), itemSize, normalized);
    case SectionType::I32: return attr(std::move(s->i32), itemSize, normalized);
    case SectionType::F32: return attr(std::move(s->f32), itemSize, normalized);
  }
  return nullptr;
}

/**
 * Synthesize a 14 cm horizontal granite kerb cap (GM_KERB) for prebuilt .fsb tiles
 * (e.g., the real Kassel map) where kerbs only had vertical face triangles,
 * and compute contact AO at the kerb base (`aKerbAo`) for all tiles.
 */
void enhanceGroundKerbs(BufferGeometry& g) {
  const AttrPtr pos = g.position();
  const AttrPtr idx = g.index;
  const AttrPtr amat = g.getAttribute("amat");
  if (!pos || !idx || !amat || amat->type != AttrType::U8) return;
  if (pos->type != AttrType::I16 && pos->type != AttrType::F32) return;
  const size_t nVerts = pos->count();
  const size_t nTris = idx->count() / 3;
  if (nVerts == 0 || nTris == 0 || amat->u8.size() < nVerts) return;

  struct TopEdge {
    double x0, y0, z0;
    double x1, y1, z1;
    double wx, wz;  // direction inward toward the sidewalk (away from the carriageway)
  };
  std::vector<TopEdge> topEdges;
  std::vector<uint8_t> kerbAo(nVerts, 0);
  size_t vertKerbTris = 0;
  size_t horizKerbTris = 0;
  bool anyKerb = false;

  const auto posM = [&](size_t v, double& x, double& y, double& z) {
    if (pos->type == AttrType::I16) {
      x = static_cast<double>(pos->i16[v * 3]) * POS_XZ_SCALE;
      y = static_cast<double>(pos->i16[v * 3 + 1]) * POS_Y_SCALE;
      z = static_cast<double>(pos->i16[v * 3 + 2]) * POS_XZ_SCALE;
    } else {
      x = static_cast<double>(pos->f32[v * 3]) * POS_XZ_SCALE;
      y = static_cast<double>(pos->f32[v * 3 + 1]) * POS_Y_SCALE;
      z = static_cast<double>(pos->f32[v * 3 + 2]) * POS_XZ_SCALE;
    }
  };

  for (size_t t = 0; t < nTris; t++) {
    const size_t v[3] = {
        static_cast<size_t>(idx->at(t * 3)),
        static_cast<size_t>(idx->at(t * 3 + 1)),
        static_cast<size_t>(idx->at(t * 3 + 2)),
    };
    if (v[0] >= nVerts || v[1] >= nVerts || v[2] >= nVerts) continue;
    if (amat->u8[v[0]] != GM_KERB || amat->u8[v[1]] != GM_KERB || amat->u8[v[2]] != GM_KERB) continue;
    anyKerb = true;

    double px[3], py[3], pz[3];
    for (int k = 0; k < 3; k++) posM(v[k], px[k], py[k], pz[k]);
    const double ux = px[1] - px[0], uy = py[1] - py[0], uz = pz[1] - pz[0];
    const double vx = px[2] - px[0], vy = py[2] - py[0], vz = pz[2] - pz[0];
    const double nx = uy * vz - uz * vy;
    const double ny = uz * vx - ux * vz;
    const double nz = ux * vy - uy * vx;
    const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (!(len > 1e-6)) continue;
    const double absNy = std::abs(ny) / len;
    if (absNy > 0.5) {
      horizKerbTris++;
      continue;
    }
    if (absNy >= 0.35) continue;
    vertKerbTris++;

    // Mark lower vertices of the vertical kerb face for gutter contact AO.
    const double minY = std::min({py[0], py[1], py[2]});
    const double maxY = std::max({py[0], py[1], py[2]});
    if (maxY - minY >= 0.03) {
      for (int k = 0; k < 3; k++) {
        if (py[k] <= minY + 0.02) kerbAo[v[k]] = 255;
      }
    }

    const double hLen = std::hypot(nx, nz);
    if (!(hLen > 1e-6)) continue;
    // Vertical kerb normal points toward the carriageway; opposite points toward the sidewalk.
    const double wx = -nx / hLen;
    const double wz = -nz / hLen;

    // Find the top horizontal edge of the vertical triangle (two vertices higher than the third).
    for (int e = 0; e < 3; e++) {
      const int a = e, b = (e + 1) % 3, c = (e + 2) % 3;
      const double edgeH = std::hypot(px[b] - px[a], pz[b] - pz[a]);
      if (edgeH < 0.04 || edgeH > 30.0) continue;
      if (std::abs(py[b] - py[a]) > 0.35 * edgeH + 0.02) continue;
      const double topY = 0.5 * (py[a] + py[b]);
      const double dh = topY - py[c];
      if (dh >= 0.03 && dh <= 0.45) {
        topEdges.push_back({px[a], py[a], pz[a], px[b], py[b], pz[b], wx, wz});
        break;
      }
    }
  }

  if (!anyKerb) return;

  // If this is a legacy tile (vertical GM_KERB triangles only), add a lightweight 14 cm chamfered granite cap.
  if (!topEdges.empty() && horizKerbTris * 4 < vertKerbTris) {
    constexpr double CHAMF_W = 0.02;  // 2 cm chamfer
    constexpr double CAP_W = 0.14;    // 14 cm total granite cap width
    constexpr double CAP_LIFT = 0.01; // +1 cm (1 POS_Y_SCALE unit) above existing sidewalk without z-fighting

    std::vector<uint32_t> newIdx;
    newIdx.reserve(idx->count() + topEdges.size() * 12);
    for (size_t i = 0; i < idx->count(); i++) newIdx.push_back(static_cast<uint32_t>(idx->at(i)));

    const auto q16 = [](double v) -> int16_t {
      return static_cast<int16_t>(std::clamp(std::floor(v + 0.5), -32767.0, 32767.0));
    };
    const auto addVert = [&](double x, double y, double z) -> uint32_t {
      const uint32_t id = static_cast<uint32_t>(amat->u8.size());
      if (pos->type == AttrType::I16) {
        pos->i16.push_back(q16(x / POS_XZ_SCALE));
        pos->i16.push_back(q16(y / POS_Y_SCALE));
        pos->i16.push_back(q16(z / POS_XZ_SCALE));
      } else {
        pos->f32.push_back(static_cast<float>(x / POS_XZ_SCALE));
        pos->f32.push_back(static_cast<float>(y / POS_Y_SCALE));
        pos->f32.push_back(static_cast<float>(z / POS_XZ_SCALE));
      }
      amat->u8.push_back(static_cast<uint8_t>(GM_KERB));
      kerbAo.push_back(0);
      return id;
    };
    const auto pushQuadUp = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                                double ax, double az, double bx, double bz, double cx, double cz) {
      // Ensure winding order produces an upward (+Y) normal.
      const double cy = (bz - az) * (cx - ax) - (bx - ax) * (cz - az);
      if (cy >= 0.0) newIdx.insert(newIdx.end(), {a, b, c, a, c, d});
      else newIdx.insert(newIdx.end(), {a, c, b, a, d, c});
    };

    if (pos->type == AttrType::I16) pos->i16.reserve(pos->i16.size() + topEdges.size() * 18);
    else pos->f32.reserve(pos->f32.size() + topEdges.size() * 18);
    amat->u8.reserve(amat->u8.size() + topEdges.size() * 6);
    kerbAo.reserve(kerbAo.size() + topEdges.size() * 6);

    for (const TopEdge& e : topEdges) {
      const double cx0 = e.x0 + e.wx * CHAMF_W, cz0 = e.z0 + e.wz * CHAMF_W;
      const double cx1 = e.x1 + e.wx * CHAMF_W, cz1 = e.z1 + e.wz * CHAMF_W;
      const double bx0 = e.x0 + e.wx * CAP_W, bz0 = e.z0 + e.wz * CAP_W;
      const double bx1 = e.x1 + e.wx * CAP_W, bz1 = e.z1 + e.wz * CAP_W;
      // 2 cm chamfer from top edge of vertical kerb to +1 cm
      const uint32_t f0 = addVert(e.x0, e.y0, e.z0);
      const uint32_t f1 = addVert(e.x1, e.y1, e.z1);
      const uint32_t c0 = addVert(cx0, e.y0 + CAP_LIFT, cz0);
      const uint32_t c1 = addVert(cx1, e.y1 + CAP_LIFT, cz1);
      pushQuadUp(f0, f1, c1, c0, e.x0, e.z0, e.x1, e.z1, cx1, cz1);
      // 12 cm horizontal granite top shelf
      const uint32_t t0 = addVert(cx0, e.y0 + CAP_LIFT, cz0);
      const uint32_t t1 = addVert(cx1, e.y1 + CAP_LIFT, cz1);
      const uint32_t b0 = addVert(bx0, e.y0 + CAP_LIFT, bz0);
      const uint32_t b1 = addVert(bx1, e.y1 + CAP_LIFT, bz1);
      pushQuadUp(t0, t1, b1, b0, cx0, cz0, cx1, cz1, bx1, bz1);
    }

    pos->needsUpdate();
    amat->needsUpdate();
    if (idx->type == AttrType::U16 && amat->u8.size() <= 65535) {
      g.setIndex(std::make_shared<BufferAttribute>(std::vector<uint16_t>(newIdx.begin(), newIdx.end()), 1));
    } else {
      g.setIndex(std::make_shared<BufferAttribute>(std::move(newIdx), 1));
    }
  }

  g.setAttribute("aKerbAo", std::make_shared<BufferAttribute>(std::move(kerbAo), 1, true));
}

/**
 * Remove degenerate GM_VERGE (9) grass-embankment miter spikes that shoot strictly inside
 * a GM_ASPHALT / GM_SETT road carriageway at road elevation (pre-baked junction corner artifact).
 */
void sanitizeGroundVergeSpikes(BufferGeometry& g, double tileSize) {
  const AttrPtr pos = g.position();
  const AttrPtr idx = g.index;
  const AttrPtr amat = g.getAttribute("amat");
  if (!pos || !idx || !amat || amat->type != AttrType::U8) return;
  const size_t nVerts = pos->count();
  const size_t nTris = idx->count() / 3;
  if (nVerts == 0 || nTris == 0 || amat->u8.size() < nVerts) return;

  struct RoadTri {
    double x[3], z[3], yMean;
    double minx, maxx, minz, maxz;
    double sign;
  };
  std::vector<RoadTri> roads;
  roads.reserve(nTris / 3);
  const double half = std::max(50.0, tileSize * 0.5);
  constexpr int GN = 64;
  const double invCell = static_cast<double>(GN) / (2.0 * half);
  std::vector<std::vector<uint32_t>> grid(static_cast<size_t>(GN) * static_cast<size_t>(GN));

  auto toCell = [&](double v) -> int {
    return std::clamp(static_cast<int>(std::floor((v + half) * invCell)), 0, GN - 1);
  };

  for (size_t t = 0; t < nTris; t++) {
    const uint32_t i0 = static_cast<uint32_t>(idx->at(t * 3));
    const uint32_t i1 = static_cast<uint32_t>(idx->at(t * 3 + 1));
    const uint32_t i2 = static_cast<uint32_t>(idx->at(t * 3 + 2));
    if (i0 >= nVerts || i1 >= nVerts || i2 >= nVerts) continue;
    const int m = static_cast<int>(amat->u8[i0]);
    if (m != GM_ASPHALT && m != GM_SETT) continue;
    RoadTri r;
    const uint32_t ids[3] = {i0, i1, i2};
    double ySum = 0.0;
    for (int k = 0; k < 3; k++) {
      r.x[k] = pos->at(ids[k] * 3) * POS_XZ_SCALE;
      ySum += pos->at(ids[k] * 3 + 1) * POS_Y_SCALE;
      r.z[k] = pos->at(ids[k] * 3 + 2) * POS_XZ_SCALE;
    }
    const double area2 = (r.x[1] - r.x[0]) * (r.z[2] - r.z[0]) - (r.z[1] - r.z[0]) * (r.x[2] - r.x[0]);
    if (std::abs(area2) < 1e-4) continue;
    r.sign = area2 > 0.0 ? 1.0 : -1.0;
    r.yMean = ySum / 3.0;
    r.minx = std::min({r.x[0], r.x[1], r.x[2]});
    r.maxx = std::max({r.x[0], r.x[1], r.x[2]});
    r.minz = std::min({r.z[0], r.z[1], r.z[2]});
    r.maxz = std::max({r.z[0], r.z[1], r.z[2]});
    const uint32_t rId = static_cast<uint32_t>(roads.size());
    roads.push_back(r);
    const int x0 = toCell(r.minx), x1 = toCell(r.maxx);
    const int z0 = toCell(r.minz), z1 = toCell(r.maxz);
    for (int cz = z0; cz <= z1; cz++)
      for (int cx = x0; cx <= x1; cx++) grid[static_cast<size_t>(cz * GN + cx)].push_back(rId);
  }
  if (roads.empty()) return;

  auto ptStrictlyInRoad = [](double px, double pz, const RoadTri& r, double margin) -> bool {
    if (px < r.minx || px > r.maxx || pz < r.minz || pz > r.maxz) return false;
    auto edgeDist = [](double x1, double z1, double x2, double z2, double qx, double qz) -> double {
      const double ex = x2 - x1, ez = z2 - z1;
      const double len = std::hypot(ex, ez);
      return len > 1e-6 ? (ex * (qz - z1) - ez * (qx - x1)) / len : -1e9;
    };
    return (r.sign * edgeDist(r.x[0], r.z[0], r.x[1], r.z[1], px, pz) > margin) &&
           (r.sign * edgeDist(r.x[1], r.z[1], r.x[2], r.z[2], px, pz) > margin) &&
           (r.sign * edgeDist(r.x[2], r.z[2], r.x[0], r.z[0], px, pz) > margin);
  };

  bool modified = false;
  for (size_t t = 0; t < nTris; t++) {
    const uint32_t i0 = static_cast<uint32_t>(idx->at(t * 3));
    const uint32_t i1 = static_cast<uint32_t>(idx->at(t * 3 + 1));
    const uint32_t i2 = static_cast<uint32_t>(idx->at(t * 3 + 2));
    if (i0 >= nVerts || i1 >= nVerts || i2 >= nVerts) continue;
    if (amat->u8[i0] != GM_VERGE && amat->u8[i1] != GM_VERGE && amat->u8[i2] != GM_VERGE) continue;
    const uint32_t ids[3] = {i0, i1, i2};
    double vx[3], vy[3], vz[3];
    for (int k = 0; k < 3; k++) {
      vx[k] = pos->at(ids[k] * 3) * POS_XZ_SCALE;
      vy[k] = pos->at(ids[k] * 3 + 1) * POS_Y_SCALE;
      vz[k] = pos->at(ids[k] * 3 + 2) * POS_XZ_SCALE;
    }
    const double pts[4][3] = {
        {(vx[0] + vx[1] + vx[2]) / 3.0, (vy[0] + vy[1] + vy[2]) / 3.0, (vz[0] + vz[1] + vz[2]) / 3.0},
        {vx[0], vy[0], vz[0]},
        {vx[1], vy[1], vz[1]},
        {vx[2], vy[2], vz[2]},
    };
    bool bad = false;
    for (int p = 0; p < 4 && !bad; p++) {
      const int cx = toCell(pts[p][0]), cz = toCell(pts[p][2]);
      for (uint32_t rId : grid[static_cast<size_t>(cz * GN + cx)]) {
        const RoadTri& r = roads[rId];
        if (!ptStrictlyInRoad(pts[p][0], pts[p][2], r, 0.25)) continue;
        if (pts[p][1] > r.yMean - 0.15 && pts[p][1] < r.yMean + 0.60) {
          bad = true;
          break;
        }
      }
    }
    if (bad) {
      if (idx->type == AttrType::U16) {
        idx->u16[t * 3 + 1] = idx->u16[t * 3];
        idx->u16[t * 3 + 2] = idx->u16[t * 3];
      } else if (idx->type == AttrType::U32) {
        idx->u32[t * 3 + 1] = idx->u32[t * 3];
        idx->u32[t * 3 + 2] = idx->u32[t * 3];
      }
      modified = true;
    }
  }
  if (modified) idx->needsUpdate();
}

/**
 * Split road carriageway triangles along T-junction edges (typically where a 2-lane edge strip meets
 * a wider junction polygon whose boundary edge omits the centreline/gutter vertices, leaving a 1-pixel
 * rasterization crack after int16 POS_XZ_SCALE quantization that lets green terrain peek through).
 */
void weldRoadTJunctions(BufferGeometry& g, double tileSize) {
  const AttrPtr pos = g.position();
  const AttrPtr idx = g.index;
  const AttrPtr amat = g.getAttribute("amat");
  if (!pos || !idx || !amat || amat->type != AttrType::U8) return;
  if (idx->type != AttrType::U16 && idx->type != AttrType::U32) return;
  const size_t nVerts = pos->count();
  if (nVerts == 0 || idx->count() < 3 || amat->u8.size() < nVerts) return;

  const auto isCarriageway = [](uint8_t m) -> bool {
    return m == GM_ASPHALT || m == GM_CONCRETE || m == GM_PAVING || m == GM_SETT || m == GM_ASPHALT_OLD;
  };

  const double half = std::max(50.0, tileSize * 0.5);
  constexpr int GN = 64;
  const double invCell = static_cast<double>(GN) / (2.0 * half);
  const auto toCell = [&](double v) -> int {
    return std::clamp(static_cast<int>(std::floor((v + half) * invCell)), 0, GN - 1);
  };

  std::vector<double> vx(nVerts), vy(nVerts), vz(nVerts);
  for (size_t i = 0; i < nVerts; i++) {
    vx[i] = pos->at(i * 3) * POS_XZ_SCALE;
    vy[i] = pos->at(i * 3 + 1) * POS_Y_SCALE;
    vz[i] = pos->at(i * 3 + 2) * POS_XZ_SCALE;
  }

  // Index unique carriageway vertices by quantized position into a 64x64 spatial grid
  std::vector<std::vector<uint32_t>> vgrid(static_cast<size_t>(GN) * static_cast<size_t>(GN));
  std::vector<uint8_t> used(nVerts, 0);
  const size_t origIdxCount = idx->count();
  for (size_t i = 0; i < origIdxCount; i++) {
    const uint32_t vi = static_cast<uint32_t>(idx->at(i));
    if (vi < nVerts && isCarriageway(amat->u8[vi])) used[vi] = 1;
  }
  std::unordered_map<uint64_t, uint32_t> uniquePos;
  uniquePos.reserve(nVerts / 2);
  for (uint32_t vi = 0; vi < static_cast<uint32_t>(nVerts); vi++) {
    if (!used[vi]) continue;
    const int64_t qx = static_cast<int64_t>(std::llround(vx[vi] / POS_XZ_SCALE)) + 32768;
    const int64_t qy = static_cast<int64_t>(std::llround(vy[vi] / POS_Y_SCALE)) + 32768;
    const int64_t qz = static_cast<int64_t>(std::llround(vz[vi] / POS_XZ_SCALE)) + 32768;
    const uint64_t key = (static_cast<uint64_t>(qx & 0xFFFFF) << 40) |
                         (static_cast<uint64_t>(qz & 0xFFFFF) << 20) |
                         (static_cast<uint64_t>(qy & 0xFFFF) << 4) |
                         static_cast<uint64_t>(amat->u8[vi] & 0xF);
    if (!uniquePos.emplace(key, vi).second) continue;
    const int cx = toCell(vx[vi]), cz = toCell(vz[vi]);
    vgrid[static_cast<size_t>(cz * GN + cx)].push_back(vi);
  }

  std::vector<uint32_t> tris;
  tris.resize(origIdxCount);
  for (size_t i = 0; i < origIdxCount; i++) tris[i] = static_cast<uint32_t>(idx->at(i));

  bool anySplit = false;
  std::vector<std::pair<double, uint32_t>> splits;
  std::vector<uint32_t> nextTris;

  for (int pass = 0; pass < 2; pass++) {
    bool passSplit = false;
    nextTris.clear();
    nextTris.reserve(tris.size() + 256);

    for (size_t t = 0; t + 2 < tris.size(); t += 3) {
      const uint32_t tri[3] = {tris[t], tris[t + 1], tris[t + 2]};
      if (tri[0] >= nVerts || tri[1] >= nVerts || tri[2] >= nVerts ||
          tri[0] == tri[1] || tri[1] == tri[2] || tri[2] == tri[0]) {
        nextTris.insert(nextTris.end(), {tri[0], tri[1], tri[2]});
        continue;
      }
      const uint8_t mat = amat->u8[tri[0]];
      if (!isCarriageway(mat) || amat->u8[tri[1]] != mat || amat->u8[tri[2]] != mat) {
        nextTris.insert(nextTris.end(), {tri[0], tri[1], tri[2]});
        continue;
      }

      int splitEdge = -1;
      splits.clear();
      for (int e = 0; e < 3; e++) {
        const uint32_t a = tri[e];
        const uint32_t b = tri[(e + 1) % 3];
        const uint32_t opp = tri[(e + 2) % 3];
        const double ex = vx[b] - vx[a], ez = vz[b] - vz[a];
        const double len2 = ex * ex + ez * ez;
        if (len2 < 1.44) continue;  // skip short edges (< 1.2 m)
        const double len = std::sqrt(len2);
        const double invLen = 1.0 / len;
        const double invLen2 = 1.0 / len2;

        const int x0 = std::max(0, toCell(std::min(vx[a], vx[b]) - 0.05));
        const int x1 = std::min(GN - 1, toCell(std::max(vx[a], vx[b]) + 0.05));
        const int z0 = std::max(0, toCell(std::min(vz[a], vz[b]) - 0.05));
        const int z1 = std::min(GN - 1, toCell(std::max(vz[a], vz[b]) + 0.05));

        splits.clear();
        for (int cz = z0; cz <= z1; cz++) {
          for (int cx = x0; cx <= x1; cx++) {
            for (uint32_t k : vgrid[static_cast<size_t>(cz * GN + cx)]) {
              if (k == a || k == b || k == opp || amat->u8[k] != mat) continue;
              const double dx = vx[k] - vx[a], dz = vz[k] - vz[a];
              const double proj = (dx * ex + dz * ez) * invLen2;
              if (proj <= 0.004 || proj >= 0.996) continue;
              if (proj * len < 0.04 || (1.0 - proj) * len < 0.04) continue;
              const double perp = std::abs(dx * ez - dz * ex) * invLen;
              if (perp > 0.035) continue;
              const double yExp = vy[a] + proj * (vy[b] - vy[a]);
              if (std::abs(vy[k] - yExp) > 0.06) continue;
              splits.emplace_back(proj, k);
            }
          }
        }
        if (!splits.empty()) {
          splitEdge = e;
          break;
        }
      }

      if (splitEdge < 0) {
        nextTris.insert(nextTris.end(), {tri[0], tri[1], tri[2]});
        continue;
      }

      std::sort(splits.begin(), splits.end(), [](const auto& p, const auto& q) { return p.first < q.first; });
      const uint32_t a = tri[splitEdge];
      const uint32_t b = tri[(splitEdge + 1) % 3];
      const uint32_t opp = tri[(splitEdge + 2) % 3];
      const double len = std::hypot(vx[b] - vx[a], vz[b] - vz[a]);

      uint32_t prev = a;
      double prevT = 0.0;
      for (const auto& [pt, vi] : splits) {
        if ((pt - prevT) * len < 0.03) continue;
        // Preserve original triangle winding (a -> b -> opp)
        nextTris.insert(nextTris.end(), {prev, vi, opp});
        prev = vi;
        prevT = pt;
      }
      nextTris.insert(nextTris.end(), {prev, b, opp});
      passSplit = true;
      anySplit = true;
    }

    tris.swap(nextTris);
    if (!passSplit) break;
  }

  if (!anySplit) return;
  if (idx->type == AttrType::U16) {
    idx->u16.resize(tris.size());
    for (size_t i = 0; i < tris.size(); i++) idx->u16[i] = static_cast<uint16_t>(tris[i]);
  } else {
    idx->u32 = std::move(tris);
  }
  idx->needsUpdate();
}

}  // namespace

TileManager::TileManager(const TileGrid& grid, const std::string& baseUrl, const std::string& version)
    : grid_(grid), baseUrl_(baseUrl), query_(version.empty() ? "" : "?v=" + version) {
  groundMat_ = makeGroundMaterial(false);
  paintMat_ = makeGroundMaterial(true);
  structMat_ = makeStructMaterial();
  bldgMat_ = makeBuildingMaterial();
  plainMat_ = makeBuildingMaterial(true);
  detailMat_ = makeDetailMaterial();
  glowMat_ = basic({.vertexColors = true});
  glowMat_->name = "glow";
  group->name = "tiles";
}

TileManager::~TileManager() {
  shuttingDown_ = true;
  for (AsyncTileJob& job : asyncTileJobs_) {
    if (job.future.valid()) job.future.wait();
  }
  asyncTileJobs_.clear();
  *alive_ = false;
}

void TileManager::setMaterialHook(std::function<void(Material&, TileMaterialKind)> hook) {
  std::unique_lock<std::shared_mutex> cfgLock(configMutex_);
  materialHook_ = std::move(hook);
  materialHook_(*groundMat_, TileMaterialKind::Ground);
  materialHook_(*paintMat_, TileMaterialKind::Paint);
  materialHook_(*structMat_, TileMaterialKind::Struct);
  materialHook_(*bldgMat_, TileMaterialKind::Building);
  materialHook_(*plainMat_, TileMaterialKind::Building);
  // (1.7.7 hooks the details' material as the structures' one)
  materialHook_(*detailMat_, TileMaterialKind::Struct);
}

void TileManager::setFacades(bool on) {
  std::unique_lock<std::shared_mutex> cfgLock(configMutex_);
  if (on == facades_) return;
  facades_ = on;
  const MaterialPtr& mat = on ? bldgMat_ : plainMat_;
  group->traverse([&](Object3D& o) {
    if (o.name == "bldg" && o.type == ObjectType::Mesh) static_cast<Mesh&>(o).material = mat;
  });
  // the measured details of walls: only with facades (built for the tiles that came without)
  for (auto& kv : tiles) {
    if (on && !primitive_ && !kv.second->detailBuilt) addDetail(*kv.second);
    if (kv.second->detail) kv.second->detail->visible = on && !primitive_;
  }
}

void TileManager::setPrimitive(bool on) {
  std::unique_lock<std::shared_mutex> cfgLock(configMutex_);
  if (on == primitive_) return;
  primitive_ = on;
  for (auto& [key, tile] : tiles) {
    if (on && !tile->bldg2dBuilt) addBuilding2D(*tile);
    for (const ObjectPtr& child : tile->group->children) {
      if (child->name == "bldg") child->visible = !on;
      else if (child->name == "bldg_2d") child->visible = on;
    }
    if (tile->detail) tile->detail->visible = facades_ && !on;
    if (!on && facades_ && !tile->detailBuilt) addDetail(*tile);
  }
}

void TileManager::addBuilding2D(LoadedTile& tile) {
  tile.bldg2dBuilt = true;
  if (!bldg2dMat_) {
    bldg2dMat_ = lambert({.color = Color(0xffffff), .vertexColors = true, .polygonOffset = true, .polygonOffsetFactor = -1, .polygonOffsetUnits = -1});
    bldg2dMat_->name = "building (2d footprint)";
  }
  std::shared_ptr<Mesh> bldgMesh;
  for (const ObjectPtr& c : tile.group->children) {
    if (c->name == "bldg" && c->type == ObjectType::Mesh) {
      bldgMesh = std::static_pointer_cast<Mesh>(c);
      break;
    }
  }
  if (!bldgMesh || !bldgMesh->geometry || !bldgMesh->geometry->position() || !bldgMesh->geometry->index) return;
  const BufferAttribute& pos = *bldgMesh->geometry->position();
  const BufferAttribute& idx = *bldgMesh->geometry->index;
  const AttrPtr styleAttr = bldgMesh->geometry->getAttribute("astyle");
  const TileHeader& h = tile.header;
  std::vector<float> outPos;
  std::vector<float> outNor;
  std::vector<float> outCol;
  const size_t tris = idx.count() / 3;
  outPos.reserve(tris * 3);
  outNor.reserve(tris * 3);
  outCol.reserve(tris * 3);
  const auto tileHeight = [&](double lx, double lz) -> double {
    const int tn = h.terrainN;
    if (tn < 2 || tile.heights.size() < static_cast<size_t>(tn * tn)) return h.yBase;
    const double ts = grid_.size;
    const double step = ts / (tn - 1);
    const double fx = std::clamp((lx + ts * 0.5) / step, 0.0, tn - 1.0001);
    const double fz = std::clamp((lz + ts * 0.5) / step, 0.0, tn - 1.0001);
    const int i = static_cast<int>(std::floor(fx));
    const int j = static_cast<int>(std::floor(fz));
    const double tx = fx - i, tz = fz - j;
    const size_t k = static_cast<size_t>(j * tn + i);
    const double h00 = tile.heights[k], h10 = tile.heights[k + 1];
    const double h01 = tile.heights[k + static_cast<size_t>(tn)], h11 = tile.heights[k + static_cast<size_t>(tn) + 1];
    return tx + tz <= 1 ? h00 + (h10 - h00) * tx + (h01 - h00) * tz : h11 + (h01 - h11) * (1 - tx) + (h10 - h11) * (1 - tz);
  };
  for (size_t t = 0; t < tris; t++) {
    const size_t i0 = static_cast<size_t>(idx.at(t * 3));
    const size_t i1 = static_cast<size_t>(idx.at(t * 3 + 1));
    const size_t i2 = static_cast<size_t>(idx.at(t * 3 + 2));
    // Project upward-facing roof triangles down onto the terrain as flat 2D building footprints
    const double x0 = pos.at(i0 * 3) * POS_XZ_SCALE, y0 = pos.at(i0 * 3 + 1) * POS_Y_SCALE, z0 = pos.at(i0 * 3 + 2) * POS_XZ_SCALE;
    const double x1 = pos.at(i1 * 3) * POS_XZ_SCALE, y1 = pos.at(i1 * 3 + 1) * POS_Y_SCALE, z1 = pos.at(i1 * 3 + 2) * POS_XZ_SCALE;
    const double x2 = pos.at(i2 * 3) * POS_XZ_SCALE, y2 = pos.at(i2 * 3 + 1) * POS_Y_SCALE, z2 = pos.at(i2 * 3 + 2) * POS_XZ_SCALE;
    const double ny = (z1 - z0) * (x2 - x0) - (x1 - x0) * (z2 - z0);
    const double nx = (y1 - y0) * (z2 - z0) - (z1 - z0) * (y2 - y0);
    const double nz = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (!(len > 1e-6) || (ny / len) < 0.35) continue;
    float r = 0.62f, g = 0.60f, b = 0.56f;
    if (styleAttr && i0 * 4 + 3 < styleAttr->count() * 4) {
      r = static_cast<float>(std::clamp(styleAttr->at(i0 * 4 + 1) / 255.0 * 0.85, 0.25, 0.82));
      g = static_cast<float>(std::clamp(styleAttr->at(i0 * 4 + 2) / 255.0 * 0.85, 0.25, 0.82));
      b = static_cast<float>(std::clamp(styleAttr->at(i0 * 4 + 3) / 255.0 * 0.85, 0.25, 0.82));
    }
    const double xs[3] = {x0, x1, x2};
    const double zs[3] = {z0, z1, z2};
    for (int k = 0; k < 3; k++) {
      const double gh = tileHeight(xs[k], zs[k]);
      const double fy = std::isfinite(gh) ? (gh - h.yBase + 0.08) : 0.08;
      outPos.push_back(static_cast<float>(xs[k]));
      outPos.push_back(static_cast<float>(fy));
      outPos.push_back(static_cast<float>(zs[k]));
      outNor.push_back(0.0f);
      outNor.push_back(1.0f);
      outNor.push_back(0.0f);
      outCol.push_back(r);
      outCol.push_back(g);
      outCol.push_back(b);
    }
  }
  if (outPos.empty()) return;
  auto geo = make<BufferGeometry>();
  geo->setAttribute("position", attr(std::move(outPos), 3));
  geo->setAttribute("normal", attr(std::move(outNor), 3));
  geo->setAttribute("color", attr(std::move(outCol), 3));
  geo->computeBoundingSphere();
  auto m = make<Mesh>(geo, bldg2dMat_);
  m->position.set(h.cx, h.yBase, h.cz);
  m->updateMatrix();
  m->matrixAutoUpdate = false;
  m->name = "bldg_2d";
  m->visible = primitive_;
  tile.bldg2d = m;
  tile.group->add(m);
}

void TileManager::update(double x, double z) {
  drainPendingTiles();
  const double minX = grid_.x0, minZ = grid_.z0, tileSize = grid_.size;
  const double r = viewRadius;
  const int ix0 = static_cast<int>(std::floor((x - r - minX) / tileSize));
  const int ix1 = static_cast<int>(std::floor((x + r - minX) / tileSize));
  const int iz0 = static_cast<int>(std::floor((z - r - minZ) / tileSize));
  const int iz1 = static_cast<int>(std::floor((z + r - minZ) / tileSize));
  struct Want {
    std::string key;
    double d;
  };
  std::vector<Want> wanted;
  std::unordered_set<std::string> keep;
  for (int iz = iz0; iz <= iz1; iz++) {
    for (int ix = ix0; ix <= ix1; ix++) {
      if (!grid_.has(ix, iz)) continue;
      std::string key = tileKey(ix, iz);
      const double cx = minX + (ix + 0.5) * tileSize;
      const double cz = minZ + (iz + 0.5) * tileSize;
      const double d = std::hypot(cx - x, cz - z);
      if (d > r + tileSize * 0.75) continue;
      keep.insert(key);
      if (!tiles.count(key) && !loading_.count(key) && mayLoad(key)) wanted.push_back({key, d});
    }
  }
  std::stable_sort(wanted.begin(), wanted.end(), [](const Want& a, const Want& b) { return a.d < b.d; });
  wantCount_ = static_cast<int>(wanted.size());
  int have = 0;
  for (const std::string& key : keep)
    if (tiles.count(key)) have++;
  lastKeepTotal_ = static_cast<int>(keep.size());
  lastKeepHave_ = have;
  progress = keep.empty() ? 1 : static_cast<double>(have) / static_cast<double>(keep.size());
  const int effMaxConcurrent = loadingBurst_ ? std::max(maxConcurrent, 6) : maxConcurrent;
  for (const Want& w : wanted) {
    if (static_cast<int>(loading_.size()) >= effMaxConcurrent) break;
    wantCount_--;
    load(w.key).detach();
  }
  std::vector<LoadedTile*> gone;
  for (auto& kv : tiles) {
    if (keep.count(kv.first)) continue;
    const double dx = kv.second->header.cx - x;
    const double dz = kv.second->header.cz - z;
    if (std::hypot(dx, dz) > r + tileSize * 1.6) gone.push_back(kv.second.get());
  }
  for (LoadedTile* t : gone) unload(*t);
}

// --- 2.6 lane perf: the tile layers' level of detail (render/tilelod.h) ---
void TileManager::showFacadeDetail(bool on) {
  for (auto& [key, tile] : tiles)
    if (tile->detail) tile->detail->visible = on && facades_;
}

void TileManager::detailFor(double x, double z, bool mirror) {
  for (auto& [key, tile] : tiles) {
    const TileHeader& h = tile->header;
    const double half = grid_.size / 2;
    const double dx = std::max(0.0, std::abs(x - h.cx) - half), dz = std::max(0.0, std::abs(z - h.cz) - half);
    const double dist = std::hypot(dx, dz);
    const double baseThin = !tileLayerLod ? 0 : mirror ? thinForMirror(dist) : thinFor(dist);
    for (const ObjectPtr& c : tile->group->children) {
      if (c->type != ObjectType::Mesh || !c->userData.count("thickFirst")) continue;
      // Do not cull thin road-marking and kerb triangles in mirrors at near/mid distances.
      double thin = baseThin;
      if (mirror && (c->name == "mark" || c->name == "ground")) {
        thin = dist < 200.0 ? 0.0 : std::min(baseThin, 0.08);
      }
      BufferGeometry& g = *static_cast<Mesh&>(*c).geometry;
      g.renderCount = thin > 0 ? indicesThicker(g, POS_XZ_SCALE, POS_Y_SCALE, POS_XZ_SCALE, thin) : INT_MAX;
    }
  }
}
// --- lane perf: end ---

bool TileManager::covers(double x, double z) const {
  const int ix = static_cast<int>(std::floor((x - grid_.x0) / grid_.size));
  const int iz = static_cast<int>(std::floor((z - grid_.z0) / grid_.size));
  return std::isfinite(x) && std::isfinite(z) && grid_.has(ix, iz);
}

bool TileManager::lost(double x, double z) const {
  if (!covers(x, z)) return false;
  const int ix = static_cast<int>(std::floor((x - grid_.x0) / grid_.size));
  const int iz = static_cast<int>(std::floor((z - grid_.z0) / grid_.size));
  const std::string key = tileKey(ix, iz);
  if (tiles.count(key)) return false;
  const auto f = failed_.find(key);
  return f != failed_.end() && f->second.n >= 5;
}

std::vector<std::string> TileManager::diagnosticLines(double x, double z, double radius) const {
  std::vector<std::string> out;
  const double s = grid_.size;
  if (!(s > 0.0)) return out;
  const int ix0 = static_cast<int>(std::floor((x - radius - grid_.x0) / s));
  const int ix1 = static_cast<int>(std::floor((x + radius - grid_.x0) / s));
  const int iz0 = static_cast<int>(std::floor((z - radius - grid_.z0) / s));
  const int iz1 = static_cast<int>(std::floor((z + radius - grid_.z0) / s));
  for (int iz = iz0; iz <= iz1; iz++) {
    for (int ix = ix0; ix <= ix1; ix++) {
      if (!grid_.has(ix, iz)) continue;
      const double cx = grid_.x0 + (ix + 0.5) * s;
      const double cz = grid_.z0 + (iz + 0.5) * s;
      if (std::hypot(cx - x, cz - z) > radius + s * 0.72) continue;
      const std::string key = tileKey(ix, iz);
      if (tiles.count(key)) continue;
      if (loading_.count(key)) {
        out.push_back("tiles/" + key + ".fsb: downloading/building");
      } else if (const auto f = failed_.find(key); f != failed_.end()) {
        out.push_back("tiles/" + key + ".fsb: failed " + std::to_string(f->second.n) + "/5");
      } else {
        out.push_back("tiles/" + key + ".fsb: queued");
      }
      if (out.size() >= 8) return out;
    }
  }
  return out;
}

bool TileManager::mayLoad(const std::string& key) {
  auto f = failed_.find(key);
  return f == failed_.end() || (f->second.n < 5 && plat::nowMs() - f->second.at > 1500 * std::pow(2.0, f->second.n - 1));
}

bool TileManager::buildFetchedTile(const std::string& key, const Bytes& buf) {
  try {
    UnpackedTile unpacked = unpackTile(plat::isGzip(buf) ? plat::gunzip(buf) : buf);
    std::unique_ptr<LoadedTile::Base> base;
    {
      std::lock_guard<std::mutex> pl(patchMutex_);
      if (patchTile) {
        base = std::make_unique<LoadedTile::Base>();
        base->signs = unpacked.header.signs;
        base->objects = unpacked.header.objects;
        if (const SectionArray* trees = unpacked.get("trees")) base->trees = trees->f32;
        base->cars = unpacked.parkedCars();
        patchTile(unpacked);
      }
    }
    std::unique_ptr<LoadedTile> tile;
    {
      std::shared_lock<std::shared_mutex> cfgLock(configMutex_);
      tile = build(key, std::move(unpacked));
    }
    tile->base = std::move(base);
    finishBuiltTile(key, std::move(tile));
    return true;
  } catch (const std::exception& err) {
    plat::warn("tile failed " + key + " " + err.what());
    Failed& f = failed_[key];
    f.n++;
    f.at = plat::nowMs();
    return false;
  }
}

void TileManager::finishBuiltTile(const std::string& key, std::unique_ptr<LoadedTile> tile) {
  failed_.erase(key);
  // Main-thread post steps that touch shared material/asset state (the material hook, skins,
  // 2D footprints and measured facade details) and the scene graph installation.
  if (tile->terrainMaterial && materialHook_) materialHook_(*tile->terrainMaterial, TileMaterialKind::Terrain);
  addSkins(*tile->group, tile->data);
  if (primitive_) addBuilding2D(*tile);
  else if (facades_) addDetail(*tile);
  tile->ownParts = tile->group->children.size();
  LoadedTile& t = *tile;
  tiles[key] = std::move(tile);
  forgetLast();
  group->add(t.group);
  for (const TileListener& l : listeners_) l(t, true);
}

void TileManager::startAsyncTileBuild(const std::string& key, Bytes buf) {
  auto promise = std::make_shared<std::promise<std::unique_ptr<LoadedTile>>>();
  auto error = std::make_shared<std::string>();
  asyncTileJobs_.push_back(AsyncTileJob{key, promise->get_future(), error});
  ThreadPool::get().submit([this, key, buf = std::move(buf), promise, error]() mutable {
    std::unique_ptr<LoadedTile> tile;
    try {
      if (!shuttingDown_.load()) {
        if (plat::isGzip(buf)) buf = plat::gunzip(buf);
        UnpackedTile unpacked = unpackTile(std::move(buf));
        std::unique_ptr<LoadedTile::Base> base;
        {
          std::lock_guard<std::mutex> pl(patchMutex_);
          if (patchTile && !shuttingDown_.load()) {
            base = std::make_unique<LoadedTile::Base>();
            base->signs = unpacked.header.signs;
            base->objects = unpacked.header.objects;
            if (const SectionArray* trees = unpacked.get("trees")) base->trees = trees->f32;
            base->cars = unpacked.parkedCars();
            patchTile(unpacked);
          }
        }
        if (!shuttingDown_.load()) {
          {
            std::shared_lock<std::shared_mutex> cfgLock(configMutex_);
            tile = build(key, std::move(unpacked));
          }
          if (tile) tile->base = std::move(base);
        }
      }
    } catch (const std::exception& err) {
      if (error) *error = err.what();
      tile.reset();
    }
    promise->set_value(std::move(tile));
  });
}

bool TileManager::readyAround(double x, double z, double radius) const {
  const double minX = grid_.x0, minZ = grid_.z0, tileSize = grid_.size;
  const double r = std::max(0.0, radius);
  const int ix0 = static_cast<int>(std::floor((x - r - minX) / tileSize));
  const int ix1 = static_cast<int>(std::floor((x + r - minX) / tileSize));
  const int iz0 = static_cast<int>(std::floor((z - r - minZ) / tileSize));
  const int iz1 = static_cast<int>(std::floor((z + r - minZ) / tileSize));
  for (int iz = iz0; iz <= iz1; iz++) {
    for (int ix = ix0; ix <= ix1; ix++) {
      if (!grid_.has(ix, iz)) continue;
      const double cx = minX + (ix + 0.5) * tileSize;
      const double cz = minZ + (iz + 0.5) * tileSize;
      if (std::hypot(cx - x, cz - z) > r + tileSize * 0.75) continue;
      const std::string key = tileKey(ix, iz);
      if (tiles.count(key)) continue;
      if (loading_.count(key)) return false;
      auto fit = failed_.find(key);
      if (fit != failed_.end() && fit->second.n >= 3) continue;
      return false;
    }
  }
  return true;
}

double TileManager::progressAround(double x, double z, double radius, int* outHave, int* outTotal) const {
  const double minX = grid_.x0, minZ = grid_.z0, tileSize = grid_.size;
  const double r = std::max(0.0, radius);
  const int ix0 = static_cast<int>(std::floor((x - r - minX) / tileSize));
  const int ix1 = static_cast<int>(std::floor((x + r - minX) / tileSize));
  const int iz0 = static_cast<int>(std::floor((z - r - minZ) / tileSize));
  const int iz1 = static_cast<int>(std::floor((z + r - minZ) / tileSize));
  int have = 0;
  int total = 0;
  for (int iz = iz0; iz <= iz1; iz++) {
    for (int ix = ix0; ix <= ix1; ix++) {
      if (!grid_.has(ix, iz)) continue;
      const double cx = minX + (ix + 0.5) * tileSize;
      const double cz = minZ + (iz + 0.5) * tileSize;
      if (std::hypot(cx - x, cz - z) > r + tileSize * 0.75) continue;
      total++;
      if (tiles.count(tileKey(ix, iz))) have++;
    }
  }
  if (outHave) *outHave = have;
  if (outTotal) *outTotal = total;
  return total == 0 ? 1.0 : static_cast<double>(have) / static_cast<double>(total);
}

void TileManager::pollAsyncTiles(bool waitAll) {
  size_t installed = 0;
  const size_t installBudget = loadingBurst_ ? 4u : 1u;
  for (size_t i = 0; i < asyncTileJobs_.size();) {
    if (!waitAll && interactiveBudget_ && installed >= installBudget) break;
    if (waitAll) {
      if (asyncTileJobs_[i].future.valid()) asyncTileJobs_[i].future.wait();
    } else if (asyncTileJobs_[i].future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      ++i;
      continue;
    }
    AsyncTileJob job = std::move(asyncTileJobs_[i]);
    asyncTileJobs_.erase(asyncTileJobs_.begin() + static_cast<long>(i));
    installed++;
    std::unique_ptr<LoadedTile> tile;
    try {
      tile = job.future.get();
    } catch (...) {
      tile.reset();
    }
    loading_.erase(job.key);
    if (tile) {
      finishBuiltTile(job.key, std::move(tile));
    } else if (!shuttingDown_.load()) {
      const std::string why = job.error ? *job.error : std::string("build failed");
      plat::warn("tile failed " + job.key + " " + why);
      Failed& f = failed_[job.key];
      f.n++;
      f.at = plat::nowMs();
    }
  }
}

void TileManager::drainPendingTiles() {
  if (!interactiveBudget_) {
    // Settle/QA mode: wait for any in-flight worker builds and drain pending tiles immediately.
    pollAsyncTiles(true);
    while (!pendingTiles_.empty()) {
      PendingTile pt = std::move(pendingTiles_.front());
      pendingTiles_.erase(pendingTiles_.begin());
      buildFetchedTile(pt.key, pt.bytes);
      loading_.erase(pt.key);
    }
    return;
  }
  pollAsyncTiles(false);
  if (pendingTiles_.empty()) return;
  const size_t maxAsync = loadingBurst_ ? 4u : MAX_ASYNC_TILE_BUILDS;
  while (!pendingTiles_.empty() && threadsAvailable() && asyncTileJobs_.size() < maxAsync) {
    PendingTile pt = std::move(pendingTiles_.front());
    pendingTiles_.erase(pendingTiles_.begin());
    startAsyncTileBuild(pt.key, std::move(pt.bytes));
  }
  if (pendingTiles_.empty() || threadsAvailable()) return;
  // Single-threaded fallback: unpack and build up to 1 tile/frame while driving (or 2 behind loading screen).
  const size_t syncBudget = loadingBurst_ ? 2u : 1u;
  for (size_t built = 0; built < syncBudget && !pendingTiles_.empty(); ++built) {
    PendingTile pt = std::move(pendingTiles_.front());
    pendingTiles_.erase(pendingTiles_.begin());
    buildFetchedTile(pt.key, pt.bytes);
    loading_.erase(pt.key);
  }
}

Task<void> TileManager::load(std::string key) {
  loading_.insert(key);
  std::shared_ptr<bool> alive = alive_;
  Bytes buf;
  try {
    buf = co_await fetchTile(fetch, baseUrl_ + "tiles/" + key + ".fsb" + query_, fetchTimeoutMs);
  } catch (const std::exception& err) {
    if (*alive) {
      plat::warn("tile failed " + key + " " + err.what());
      Failed& f = failed_[key];
      f.n++;
      f.at = plat::nowMs();
      loading_.erase(key);
    }
    co_return;
  }
  if (!*alive) co_return;
  const size_t maxAsync = loadingBurst_ ? 4u : MAX_ASYNC_TILE_BUILDS;
  if (interactiveBudget_ && threadsAvailable() && asyncTileJobs_.size() < maxAsync) {
    // Live play with the ThreadPool: unpack, patch, decode and mesh the tile off the main thread.
    startAsyncTileBuild(key, std::move(buf));
    co_return;
  }
  if (interactiveBudget_) {
    // Never unpack/build a tile synchronously inside the fetch completion callback in live play.
    pendingTiles_.push_back(PendingTile{std::move(key), std::move(buf)});
    co_return;
  }
  buildFetchedTile(key, buf);
  loading_.erase(key);
}

void TileManager::unload(LoadedTile& tile) {
  for (const TileListener& l : listeners_) l(tile, false);
  group->remove(tile.group);
  // (its geometries, the cover texture and the terrain's material go with the last reference to them)
  tiles.erase(tile.key);
  forgetLast();
}

void TileManager::forgetLast() {
  lastValid_ = false;
  lastTile_ = nullptr;
}

LoadedTile* TileManager::tileAt(int ix, int iz) {
  if (lastValid_ && ix == lastIx_ && iz == lastIz_) return lastTile_;
  auto it = tiles.find(tileKey(ix, iz));
  lastIx_ = ix;
  lastIz_ = iz;
  lastValid_ = true;
  lastTile_ = it == tiles.end() ? nullptr : it->second.get();
  return lastTile_;
}

std::unique_ptr<LoadedTile> TileManager::build(const std::string& key, UnpackedTile data) {
  const TileHeader& h = data.header;
  auto group = make<Group>();
  group->name = "tile " + key;

  // ---- terrain ----------------------------------------------------------
  const int n = h.terrainN;
  const SectionArray* hgtS = data.get("hgt");
  if (!hgtS || n < 2) throw std::runtime_error("a tile without heights");
  const std::vector<uint16_t>& hgt = hgtS->u16;
  std::vector<float> heights(static_cast<size_t>(n) * static_cast<size_t>(n));
  for (size_t i = 0; i < heights.size(); i++) heights[i] = static_cast<float>(h.terrainMin + hgt[i] * h.terrainScale);
  const double step = h.size / (n - 1);
  const double half = h.size / 2;
  const int skirtBase = n * n;
  std::vector<float> pos(static_cast<size_t>(n * n + 4 * n) * 3);
  std::vector<float> nor(static_cast<size_t>(n * n + 4 * n) * 3);
  std::vector<float> uv(static_cast<size_t>(n * n + 4 * n) * 2);
  for (int j = 0; j < n; j++) {
    for (int i = 0; i < n; i++) {
      const size_t k = static_cast<size_t>(j * n + i);
      pos[k * 3] = static_cast<float>(-half + i * step);
      pos[k * 3 + 1] = static_cast<float>(heights[k] - h.yBase);
      pos[k * 3 + 2] = static_cast<float>(-half + j * step);
      uv[k * 2] = static_cast<float>(static_cast<double>(i) / (n - 1));
      uv[k * 2 + 1] = static_cast<float>(static_cast<double>(j) / (n - 1));
      const double hl = heights[static_cast<size_t>(j * n + std::max(0, i - 1))];
      const double hr = heights[static_cast<size_t>(j * n + std::min(n - 1, i + 1))];
      const double hu = heights[static_cast<size_t>(std::max(0, j - 1) * n + i)];
      const double hd = heights[static_cast<size_t>(std::min(n - 1, j + 1) * n + i)];
      const double sx = (i > 0 && i < n - 1 ? 2 : 1) * step;
      const double sz = (j > 0 && j < n - 1 ? 2 : 1) * step;
      const double nx = -(hr - hl) / sx;
      const double nz = -(hd - hu) / sz;
      const double l = std::hypot(nx, 1.0, nz);
      nor[k * 3] = static_cast<float>(nx / l);
      nor[k * 3 + 1] = static_cast<float>(1 / l);
      nor[k * 3 + 2] = static_cast<float>(nz / l);
    }
  }
  // skirt vertices (copies of the rim, pushed down) hide cracks between detail levels
  auto rim = [n](int side, int t) { return side == 0 ? t : side == 1 ? (n - 1) * n + t : side == 2 ? t * n : t * n + n - 1; };
  for (int side = 0; side < 4; side++) {
    for (int t = 0; t < n; t++) {
      const size_t src = static_cast<size_t>(rim(side, t));
      const size_t dst = static_cast<size_t>(skirtBase + side * n + t);
      pos[dst * 3] = pos[src * 3];
      pos[dst * 3 + 1] = pos[src * 3 + 1] - 12;
      pos[dst * 3 + 2] = pos[src * 3 + 2];
      nor[dst * 3] = nor[src * 3];
      nor[dst * 3 + 1] = nor[src * 3 + 1];
      nor[dst * 3 + 2] = nor[src * 3 + 2];
      uv[dst * 2] = uv[src * 2];
      uv[dst * 2 + 1] = uv[src * 2 + 1];
    }
  }
  AttrPtr posAttr = attr(std::move(pos), 3);
  AttrPtr norAttr = attr(std::move(nor), 3);
  AttrPtr uvAttr = attr(std::move(uv), 2);
  auto indexFor = [&](int stride) -> AttrPtr {
    const int m = (n - 1) / stride;
    std::vector<uint32_t> idx;
    idx.reserve(static_cast<size_t>(m) * static_cast<size_t>(m) * 6 + static_cast<size_t>(4 * (n - 1) / stride) * 12);
    for (int j = 0; j < m; j++) {
      for (int i = 0; i < m; i++) {
        const uint32_t a = static_cast<uint32_t>(j * stride * n + i * stride);
        const uint32_t b = a + static_cast<uint32_t>(stride);
        const uint32_t c = a + static_cast<uint32_t>(stride * n);
        const uint32_t d = c + static_cast<uint32_t>(stride);
        // diagonal b–c: must match TerrainGrid.at / heightAt
        idx.insert(idx.end(), {a, c, b, b, c, d});
      }
    }
    for (int side = 0; side < 4; side++) {
      for (int t = 0; t < n - 1; t += stride) {
        const uint32_t a = static_cast<uint32_t>(rim(side, t));
        const uint32_t b = static_cast<uint32_t>(rim(side, t + stride));
        const uint32_t sa = static_cast<uint32_t>(skirtBase + side * n + t);
        const uint32_t sb = static_cast<uint32_t>(skirtBase + side * n + t + stride);
        idx.insert(idx.end(), {a, b, sa, b, sb, sa, a, sa, b, b, sa, sb});   // both windings: visible from either side
      }
    }
    return attr(std::move(idx), 1);
  };
  const SectionArray* covS = data.get("cov");
  if (!covS) throw std::runtime_error("a tile without ground cover");
  std::vector<uint8_t> cov = covS->u8;
  const int cn = h.coverN;
  std::vector<uint8_t> tex(static_cast<size_t>(cn) * static_cast<size_t>(cn) * 4);
  // (alpha: how far the cell's centre lies inside its class, for smooth edges – render/coveredge; 0 where the map has none)
  const SectionArray* cedge = data.get("cedge");
  const size_t classes = sizeof(COVER_COLORS) / sizeof(COVER_COLORS[0]);
  for (size_t i = 0; i < static_cast<size_t>(cn) * static_cast<size_t>(cn); i++) {
    const uint32_t c = COVER_COLORS[cov[i] < classes ? cov[i] : 0];
    tex[i * 4] = static_cast<uint8_t>((c >> 16) & 255);
    tex[i * 4 + 1] = static_cast<uint8_t>((c >> 8) & 255);
    tex[i * 4 + 2] = static_cast<uint8_t>(c & 255);
    tex[i * 4 + 3] = static_cast<uint8_t>(coverEdgeAlpha(cedge && i < cedge->u8.size() ? cedge->u8[i] : 0));
  }
  TexturePtr coverTex = dataTexture(std::move(tex), cn, cn, PixelFormat::RGBA);
  coverTex->srgb = true;
  coverTex->magFilter = Filter::Linear;
  coverTex->minFilter = Filter::LinearMipmapLinear;
  coverTex->generateMipmaps = true;
  coverTex->needsUpdate();
  MaterialPtr terrainMat = makeTerrainMaterial(coverTex);
  auto lod = make<LOD>();
  const std::vector<int> strides = (n - 1) % 4 == 0 ? std::vector<int>{1, 2, 4} : std::vector<int>{1};
  const double dists[3] = {0, 650, 1150};
  for (size_t li = 0; li < strides.size(); li++) {
    auto g = make<BufferGeometry>();
    g->setAttribute("position", posAttr);
    g->setAttribute("normal", norAttr);
    g->setAttribute("uv", uvAttr);
    g->setIndex(indexFor(strides[li]));
    g->computeBoundingSphere();
    auto mesh = make<Mesh>(g, terrainMat);
    mesh->receiveShadow = true;
    mesh->matrixAutoUpdate = false;
    lod->addLevel(mesh, dists[li]);
  }
  lod->position.set(h.cx, h.yBase, h.cz);
  lod->updateMatrix();
  lod->matrixAutoUpdate = false;
  group->add(lod);

  // ---- indexed meshes ---------------------------------------------------
  auto mesh = [&](const std::string& name, const MaterialPtr& mat, const std::function<void(BufferGeometry&)>& setup) -> std::shared_ptr<Mesh> {
    SectionArray* p = data.get(name + "_pos");
    SectionArray* idx = data.get(name + "_idx");
    if (!p || !idx || p->size() == 0 || idx->size() == 0) return nullptr;
    auto g = make<BufferGeometry>();
    g->setAttribute("position", attrOf(p, 3));
    g->setIndex(attrOf(idx, 1));
    if (setup) setup(*g);
    g->computeVertexNormals();
    g->computeBoundingSphere();
    // --- 2.6 lane perf: the triangles thickest first, for the level of detail (render/tilelod.h; the normals are made) ---
    sortThickestFirst(*g, POS_XZ_SCALE, POS_Y_SCALE, POS_XZ_SCALE);
    // --- lane perf: end ---
    auto m = make<Mesh>(g, mat);
    m->position.set(h.cx, h.yBase, h.cz);
    m->scale.set(POS_XZ_SCALE, POS_Y_SCALE, POS_XZ_SCALE);
    m->updateMatrix();
    m->matrixAutoUpdate = false;
    m->name = name;
    m->userData["thickFirst"] = 1;   // (2.6 lane perf)
    group->add(m);
    return m;
  };
  auto a8 = [&](const std::string& name) { return data.get(name + "_a8"); };
  // (a tile of a part: its ground's mesh is as the bake wrote it – the work the load does on a tile's ground (below)
  //  is in it already, and is not done a second time)
  const bool groundBaked = h.meshes && std::find(h.meshes->begin(), h.meshes->end(), "ground") != h.meshes->end();
  auto ground = mesh("ground", groundMat_, [&](BufferGeometry& g) {
    g.setAttribute("amat", attrOf(a8("ground"), 1));
    if (!groundBaked) {
      sanitizeGroundVergeSpikes(g, h.size);
      weldRoadTJunctions(g, h.size);
      enhanceGroundKerbs(g);
    }
  });
  if (ground) ground->receiveShadow = true;
  // Depress terrain render-mesh vertices directly beneath paved roads/sidewalks by 8 cm so coarse terrain triangles
  // never poke through road asphalt at intersection dips or curb corners (tile.heights stays untouched for physics).
  if (ground && ground->geometry && ground->geometry->position() && n >= 2 && posAttr && posAttr->type == AttrType::F32) {
    const BufferAttribute& gp = *ground->geometry->position();
    const AttrPtr gmat = ground->geometry->getAttribute("amat");
    const AttrPtr gidx = ground->geometry->index;
    const size_t nVerts = gp.count();
    const auto isPavedMat = [](int m) -> bool {
      return (m <= GM_KERB && m != GM_GRASS) || m == GM_ASPHALT_OLD || m == GM_PATH || m == GM_CYCLE || m == GM_BAY;
    };
    const int cellsN = n - 1;
    std::vector<float> cellMinY(static_cast<size_t>(cellsN) * static_cast<size_t>(cellsN), std::numeric_limits<float>::infinity());
    const auto recordRoadPt = [&](double gx, double gy, double gz) {
      if (gx < -half - 0.5 || gx > half + 0.5 || gz < -half - 0.5 || gz > half + 0.5) return;
      const int ci = std::clamp(static_cast<int>(std::floor((gx + half) / step)), 0, cellsN - 1);
      const int cj = std::clamp(static_cast<int>(std::floor((gz + half) / step)), 0, cellsN - 1);
      // Skip subsurface tunnel/underpass road samples sitting far below the terrain hill above
      const float approxTerrY = posAttr->f32[static_cast<size_t>(cj * n + ci) * 3u + 1u];
      if (approxTerrY - static_cast<float>(gy) > 1.5f) return;
      float& slot = cellMinY[static_cast<size_t>(cj * cellsN + ci)];
      if (static_cast<float>(gy) < slot) slot = static_cast<float>(gy);
    };
    for (size_t i = 0; i < nVerts; i++) {
      if (gmat && !isPavedMat(static_cast<int>(gmat->at(i)))) continue;
      recordRoadPt(gp.at(i * 3) * POS_XZ_SCALE, gp.at(i * 3 + 1) * POS_Y_SCALE, gp.at(i * 3 + 2) * POS_XZ_SCALE);
    }
    if (gidx) {
      const size_t nTris = gidx->count() / 3;
      for (size_t t = 0; t < nTris; t++) {
        const size_t i0 = static_cast<size_t>(gidx->at(t * 3));
        const size_t i1 = static_cast<size_t>(gidx->at(t * 3 + 1));
        const size_t i2 = static_cast<size_t>(gidx->at(t * 3 + 2));
        if (i0 >= nVerts || i1 >= nVerts || i2 >= nVerts) continue;
        if (gmat && !isPavedMat(static_cast<int>(gmat->at(i0))) &&
            !isPavedMat(static_cast<int>(gmat->at(i1))) &&
            !isPavedMat(static_cast<int>(gmat->at(i2)))) continue;
        const double x0 = gp.at(i0 * 3) * POS_XZ_SCALE, y0 = gp.at(i0 * 3 + 1) * POS_Y_SCALE, z0 = gp.at(i0 * 3 + 2) * POS_XZ_SCALE;
        const double x1 = gp.at(i1 * 3) * POS_XZ_SCALE, y1 = gp.at(i1 * 3 + 1) * POS_Y_SCALE, z1 = gp.at(i1 * 3 + 2) * POS_XZ_SCALE;
        const double x2 = gp.at(i2 * 3) * POS_XZ_SCALE, y2 = gp.at(i2 * 3 + 1) * POS_Y_SCALE, z2 = gp.at(i2 * 3 + 2) * POS_XZ_SCALE;
        recordRoadPt((x0 + x1 + x2) / 3.0, (y0 + y1 + y2) / 3.0, (z0 + z1 + z2) / 3.0);
        const double ex[3][2] = {{x0, x1}, {x1, x2}, {x2, x0}};
        const double ey[3][2] = {{y0, y1}, {y1, y2}, {y2, y0}};
        const double ez[3][2] = {{z0, z1}, {z1, z2}, {z2, z0}};
        for (int e = 0; e < 3; e++) {
          const double elen = std::hypot(ex[e][1] - ex[e][0], ez[e][1] - ez[e][0]);
          if (elen > step * 0.75) {
            const int subs = std::min(16, static_cast<int>(std::ceil(elen / (step * 0.5))));
            for (int s = 1; s < subs; s++) {
              const double f = static_cast<double>(s) / static_cast<double>(subs);
              recordRoadPt(ex[e][0] + (ex[e][1] - ex[e][0]) * f,
                           ey[e][0] + (ey[e][1] - ey[e][0]) * f,
                           ez[e][0] + (ez[e][1] - ez[e][0]) * f);
            }
          }
        }
      }
    }
    bool depressedAny = false;
    for (int j = 0; j < n; j++) {
      for (int i = 0; i < n; i++) {
        float roadY = std::numeric_limits<float>::infinity();
        for (int dj = -1; dj <= 0; dj++) {
          const int cj = j + dj;
          if (cj < 0 || cj >= cellsN) continue;
          for (int di = -1; di <= 0; di++) {
            const int ci = i + di;
            if (ci < 0 || ci >= cellsN) continue;
            const float cy = cellMinY[static_cast<size_t>(cj * cellsN + ci)];
            if (cy < roadY) roadY = cy;
          }
        }
        if (!std::isfinite(roadY)) continue;
        const size_t k = static_cast<size_t>(j * n + i);
        float& terrY = posAttr->f32[k * 3u + 1u];
        if (terrY > roadY - 0.08f && (terrY - roadY) <= 1.5f) {
          terrY = roadY - 0.08f;
          depressedAny = true;
        }
      }
    }
    if (depressedAny) {
      for (int side = 0; side < 4; side++) {
        for (int t = 0; t < n; t++) {
          const size_t src = static_cast<size_t>(rim(side, t));
          const size_t dst = static_cast<size_t>(skirtBase + side * n + t);
          posAttr->f32[dst * 3u + 1u] = posAttr->f32[src * 3u + 1u] - 12.0f;
        }
      }
      posAttr->needsUpdate();
    }
  }
  auto mark = mesh("mark", paintMat_, [&](BufferGeometry& g) { g.setAttribute("amat", attrOf(a8("mark"), 1)); });
  if (mark) {
    mark->renderOrder = 1;
    mark->receiveShadow = true;
  }
  auto strct = mesh("struct", structMat_, [&](BufferGeometry& g) { g.setAttribute("color", attrOf(a8("struct"), 3, true)); });
  if (strct) {
    strct->castShadow = true;
    strct->receiveShadow = true;
  }
  // (the facades' section is worked out from the buildings' corners when it is first asked for:
  // ask before mesh() moves the corners into the geometry – the original moves nothing)
  SectionArray* bldgA16 = data.get("bldg_a16");
  // --- 3.0.0: classify courtyard vs roadside building vertices (<= ~18 m from road carriageway) for Medium selective raster ---
  std::vector<uint8_t> courtyardFlag;
  std::vector<uint8_t> bldgHash;
  if (SectionArray* bPos = data.get("bldg_pos"); bPos && bPos->size() >= 3) {
    const size_t bVerts = bPos->size() / 3;
    courtyardFlag.assign(bVerts, 0);
    bldgHash.assign(bVerts, 128);
    auto coordAt = [&](size_t idx) -> double {
      if (bPos->type == SectionType::I16) return static_cast<double>(bPos->i16[idx]) * POS_XZ_SCALE;
      if (bPos->type == SectionType::F32) return static_cast<double>(bPos->f32[idx]) * POS_XZ_SCALE;
      return 0.0;
    };

    // Per-building connected-component union-find (triangles + shared 10 cm XZ footprint corners)
    // so every wall & roof triangle of a building shares ONE seamless Poly Haven material & courtyard flag.
    std::vector<uint32_t> parent(bVerts);
    for (size_t i = 0; i < bVerts; i++) parent[i] = static_cast<uint32_t>(i);
    auto findRoot = [&](uint32_t x) -> uint32_t {
      while (parent[x] != x) {
        parent[x] = parent[parent[x]];
        x = parent[x];
      }
      return x;
    };
    auto unite = [&](uint32_t a, uint32_t b) {
      a = findRoot(a);
      b = findRoot(b);
      if (a != b) parent[b] = a;
    };
    if (SectionArray* bIdx = data.get("bldg_idx")) {
      const size_t nIdx = bIdx->size();
      auto idxAt = [&](size_t k) -> uint32_t {
        if (bIdx->type == SectionType::U16) return bIdx->u16[k];
        if (bIdx->type == SectionType::U32) return bIdx->u32[k];
        return 0;
      };
      for (size_t k = 0; k + 2 < nIdx; k += 3) {
        const uint32_t v0 = idxAt(k), v1 = idxAt(k + 1), v2 = idxAt(k + 2);
        if (v0 < bVerts && v1 < bVerts && v2 < bVerts) {
          unite(v0, v1);
          unite(v1, v2);
        }
      }
    }
    std::unordered_map<uint64_t, uint32_t> xzFirst;
    xzFirst.reserve(bVerts);
    for (size_t i = 0; i < bVerts; i++) {
      const int32_t qx = static_cast<int32_t>(std::llround(coordAt(i * 3) * 10.0));
      const int32_t qz = static_cast<int32_t>(std::llround(coordAt(i * 3 + 2) * 10.0));
      const uint64_t keyXZ = (static_cast<uint64_t>(static_cast<uint32_t>(qx)) << 32) | static_cast<uint32_t>(qz);
      auto it = xzFirst.find(keyXZ);
      if (it == xzFirst.end()) xzFirst.emplace(keyXZ, static_cast<uint32_t>(i));
      else unite(it->second, static_cast<uint32_t>(i));
    }

    if (ground && ground->geometry && ground->geometry->position()) {
      constexpr int GN = 64;
      const double halfSpan = std::max(100.0, grid_.size * 0.55);
      const double cell = (2.0 * halfSpan) / GN;
      std::vector<uint8_t> roadGrid(GN * GN, 0);
      const BufferAttribute& gp = *ground->geometry->position();
      const AttrPtr gmat = ground->geometry->getAttribute("amat");
      bool anyRoad = false;
      for (size_t i = 0; i < gp.count(); i++) {
        if (gmat && gmat->at(i) > 3.5) continue;  // carriageway materials (asphalt, concrete, paving, sett)
        const double gx = gp.at(i * 3) * POS_XZ_SCALE;
        const double gz = gp.at(i * 3 + 2) * POS_XZ_SCALE;
        const int cx = std::clamp(static_cast<int>(std::floor((gx + halfSpan) / cell)), 0, GN - 1);
        const int cz = std::clamp(static_cast<int>(std::floor((gz + halfSpan) / cell)), 0, GN - 1);
        roadGrid[static_cast<size_t>(cz * GN + cx)] = 1;
        anyRoad = true;
      }
      if (anyRoad) {
        // Dilate by 2 cells (~16-18 m) so street-facing facades are roadside (0) and interior courtyard buildings are marked (255)
        std::vector<uint8_t> nearRoad(GN * GN, 0);
        for (int z = 0; z < GN; z++) {
          for (int x = 0; x < GN; x++) {
            if (!roadGrid[static_cast<size_t>(z * GN + x)]) continue;
            for (int dz = -2; dz <= 2; dz++) {
              const int nz = z + dz;
              if (nz < 0 || nz >= GN) continue;
              for (int dx = -2; dx <= 2; dx++) {
                const int nx = x + dx;
                if (nx >= 0 && nx < GN) nearRoad[static_cast<size_t>(nz * GN + nx)] = 1;
              }
            }
          }
        }
        for (size_t i = 0; i < bVerts; i++) {
          const double bx = coordAt(i * 3);
          const double bz = coordAt(i * 3 + 2);
          const int cx = std::clamp(static_cast<int>(std::floor((bx + halfSpan) / cell)), 0, GN - 1);
          const int cz = std::clamp(static_cast<int>(std::floor((bz + halfSpan) / cell)), 0, GN - 1);
          courtyardFlag[i] = nearRoad[static_cast<size_t>(cz * GN + cx)] ? 0 : 255;
        }
      }
    }

    struct CompAcc {
      double sumX = 0.0, sumZ = 0.0;
      uint32_t count = 0;
      bool touchesRoad = false;
    };
    std::unordered_map<uint32_t, CompAcc> comps;
    comps.reserve(bVerts / 16 + 1);
    for (size_t i = 0; i < bVerts; i++) {
      const uint32_t r = findRoot(static_cast<uint32_t>(i));
      CompAcc& acc = comps[r];
      acc.sumX += coordAt(i * 3);
      acc.sumZ += coordAt(i * 3 + 2);
      acc.count++;
      if (courtyardFlag[i] == 0) acc.touchesRoad = true;
    }
    std::unordered_map<uint32_t, uint8_t> compHash;
    compHash.reserve(comps.size());
    for (const auto& [r, acc] : comps) {
      const double wCx = h.cx + (acc.count ? acc.sumX / acc.count : 0.0);
      const double wCz = h.cz + (acc.count ? acc.sumZ / acc.count : 0.0);
      const int32_t hx = static_cast<int32_t>(std::llround(wCx * 0.5));
      const int32_t hz = static_cast<int32_t>(std::llround(wCz * 0.5));
      uint32_t hv = (static_cast<uint32_t>(hx) * 374761393u) ^ (static_cast<uint32_t>(hz) * 668265263u);
      hv = (hv ^ (hv >> 13)) * 1274126177u;
      hv ^= (hv >> 16);
      // 1..255 (reserving 0 for unattributed fallback geometry)
      compHash.emplace(r, static_cast<uint8_t>(1u + (hv % 255u)));
    }
    for (size_t i = 0; i < bVerts; i++) {
      const uint32_t r = findRoot(static_cast<uint32_t>(i));
      bldgHash[i] = compHash[r];
      courtyardFlag[i] = comps[r].touchesRoad ? 0 : 255;
    }
  }
  // (walls with measured details: no window grid of the shader's – render/facadedetail)
  if (SectionArray* styles = a8("bldg"); styles && styles->type == SectionType::U8) flagObservedWalls(&styles->u8, data.get("bldg_obs"));
  auto bldg = mesh("bldg", facades_ ? bldgMat_ : plainMat_, [&](BufferGeometry& g) {
    g.setAttribute("astyle", attrOf(a8("bldg"), 4));
    g.setAttribute("auvd", attrOf(bldgA16, 4));
    if (!courtyardFlag.empty()) g.setAttribute("aCourtyard", std::make_shared<BufferAttribute>(std::move(courtyardFlag), 1, true));
    if (!bldgHash.empty()) g.setAttribute("aBldgHash", std::make_shared<BufferAttribute>(std::move(bldgHash), 1, true));
  });
  if (bldg) {
    bldg->castShadow = true;
    bldg->receiveShadow = true;
    if (primitive_) bldg->visible = false;
  }
  group->matrixAutoUpdate = false;
  auto tile = std::make_unique<LoadedTile>();
  tile->key = key;
  tile->header = h;
  tile->group = group;
  tile->heights = std::move(heights);
  tile->cover = std::move(cov);
  tile->data = std::move(data);
  tile->terrainMaterial = terrainMat;
  return tile;
}

void TileManager::addDetail(LoadedTile& tile) {
  tile.detailBuilt = true;
  tile.detail = buildFacadeDetail(tile.data, tile.header, detailMat_);
  if (!tile.detail) return;
  tile.detail->visible = facades_;
  tile.group->add(tile.detail);
  // (built after a patch masked some: the mask holds for them too)
  if (tile.detailGone && tiles.count(tile.key)) maskFaces(tile.key, "fdet", tile.detailGone);
}

void TileManager::addSkins(Group& group, UnpackedTile& data) {
  const TileHeader& h = data.header;
  if (!h.skins || h.skins->empty()) return;
  SectionArray* pos = data.get("skin_pos");
  SectionArray* idx = data.get("skin_idx");
  SectionArray* uv = data.get("skin_uv");
  const SectionArray* run = data.get("skin_run");
  if (!pos || !idx || !uv || !run || pos->type != SectionType::I16 || uv->type != SectionType::F32 || uv->size() * 3 != pos->size() * 2) return;
  const AttrPtr position = attrOf(pos, 3);
  const AttrPtr uvs = attrOf(uv, 2);
  std::vector<uint32_t> all;
  for (size_t i = 0; i < idx->size(); i++) all.push_back(static_cast<uint32_t>(idx->at(i)));
  for (size_t s = 0; s < h.skins->size() && s * 2 + 1 < run->size(); s++) {
    const size_t first = static_cast<size_t>(run->at(s * 2)), n = static_cast<size_t>(run->at(s * 2 + 1));
    if (first + n > all.size() || n < 3) continue;
    auto g = make<BufferGeometry>();
    g->setAttribute("position", position);
    g->setAttribute("uv", uvs);
    g->setIndex(attr(std::vector<uint32_t>(all.begin() + static_cast<long>(first), all.begin() + static_cast<long>(first + n)), 1));
    g->computeVertexNormals();
    g->computeBoundingSphere();
    // (the picture's material: render/assetmodels.h – the part's assets are known before its tiles come, patch/attach.h)
    auto m = make<Mesh>(g, AssetModels::get().skin((*h.skins)[s]));
    m->position.set(h.cx, h.yBase, h.cz);
    m->scale.set(POS_XZ_SCALE, POS_Y_SCALE, POS_XZ_SCALE);
    m->updateMatrix();
    m->matrixAutoUpdate = false;
    m->name = "skin:" + (*h.skins)[s];
    m->castShadow = m->receiveShadow = true;
    group.add(m);
  }
}

int TileManager::coverAt(double x, double z) {
  const double minX = grid_.x0, minZ = grid_.z0, tileSize = grid_.size;
  const int ix = static_cast<int>(std::floor((x - minX) / tileSize));
  const int iz = static_cast<int>(std::floor((z - minZ) / tileSize));
  LoadedTile* tile = tileAt(ix, iz);
  if (!tile) return 0;
  const int cn = tile->header.coverN;
  const int cx = std::max(0, std::min(cn - 1, static_cast<int>(std::floor(((x - (minX + ix * tileSize)) / tileSize) * cn))));
  const int cz = std::max(0, std::min(cn - 1, static_cast<int>(std::floor(((z - (minZ + iz * tileSize)) / tileSize) * cn))));
  return tile->cover[static_cast<size_t>(cz * cn + cx)];
}

double TileManager::heightAt(double x, double z) {
  const double minX = grid_.x0, minZ = grid_.z0, tileSize = grid_.size;
  const int ix = static_cast<int>(std::floor((x - minX) / tileSize));
  const int iz = static_cast<int>(std::floor((z - minZ) / tileSize));
  LoadedTile* tile = tileAt(ix, iz);
  if (!tile) return JS_NAN;
  const int n = tile->header.terrainN;
  const double step = tileSize / (n - 1);
  const double fx = std::max(0.0, std::min(n - 1.0001, (x - (minX + ix * tileSize)) / step));
  const double fz = std::max(0.0, std::min(n - 1.0001, (z - (minZ + iz * tileSize)) / step));
  const int i = static_cast<int>(std::floor(fx));
  const int j = static_cast<int>(std::floor(fz));
  const double tx = fx - i;
  const double tz = fz - j;
  const std::vector<float>& hh = tile->heights;
  const size_t k = static_cast<size_t>(j * n + i);
  const double h00 = hh[k];
  const double h10 = hh[k + 1];
  const double h01 = hh[k + static_cast<size_t>(n)];
  const double h11 = hh[k + static_cast<size_t>(n) + 1];
  return tx + tz <= 1 ? h00 + (h10 - h00) * tx + (h01 - h00) * tz : h11 + (h01 - h11) * (1 - tx) + (h10 - h11) * (1 - tz);
}

bool TileManager::waterSurfaceNear(double x, double z, double radius, double& waterY) {
  if (!std::isfinite(x) || !std::isfinite(z) || grid_.size <= 0.0) return false;
  const double minX = grid_.x0, minZ = grid_.z0, tileSize = grid_.size;
  const int ix0 = static_cast<int>(std::floor((x - radius - minX) / tileSize));
  const int ix1 = static_cast<int>(std::floor((x + radius - minX) / tileSize));
  const int iz0 = static_cast<int>(std::floor((z - radius - minZ) / tileSize));
  const int iz1 = static_cast<int>(std::floor((z + radius - minZ) / tileSize));
  const double r2 = radius * radius;
  double bestD2 = r2;
  bool found = false;
  double bestX = 0.0, bestZ = 0.0;
  for (int iz = iz0; iz <= iz1; iz++) {
    for (int ix = ix0; ix <= ix1; ix++) {
      LoadedTile* tile = tileAt(ix, iz);
      if (!tile) continue;
      const int cn = tile->header.coverN;
      if (cn <= 1 || tile->cover.size() < static_cast<size_t>(cn) * static_cast<size_t>(cn)) continue;
      const double tx0 = minX + ix * tileSize;
      const double tz0 = minZ + iz * tileSize;
      const double cell = tileSize / cn;
      // Restrict cell bounds to the search disk bounding box.
      const double bx0 = std::max(tx0, x - radius), bx1 = std::min(tx0 + tileSize, x + radius);
      const double bz0 = std::max(tz0, z - radius), bz1 = std::min(tz0 + tileSize, z + radius);
      if (bx0 > bx1 || bz0 > bz1) continue;
      int cx0 = std::max(0, static_cast<int>(std::floor((bx0 - tx0) / cell)));
      int cx1 = std::min(cn - 1, static_cast<int>(std::floor((bx1 - tx0) / cell)));
      int cz0 = std::max(0, static_cast<int>(std::floor((bz0 - tz0) / cell)));
      int cz1 = std::min(cn - 1, static_cast<int>(std::floor((bz1 - tz0) / cell)));
      // Coarse 4 m stride (2 cover cells) is plenty for a flat water plane and keeps this O(1k) ops.
      const int stride = 2;
      for (int cz = cz0; cz <= cz1; cz += stride) {
        const uint8_t* row = tile->cover.data() + static_cast<size_t>(cz) * static_cast<size_t>(cn);
        for (int cx = cx0; cx <= cx1; cx += stride) {
          if (row[cx] != COVER_WATER) continue;
          const double wx = tx0 + (cx + 0.5) * cell;
          const double wz = tz0 + (cz + 0.5) * cell;
          const double dx = wx - x, dz = wz - z;
          const double d2 = dx * dx + dz * dz;
          if (d2 < bestD2) {
            bestD2 = d2;
            bestX = wx;
            bestZ = wz;
            found = true;
          }
        }
      }
    }
  }
  if (!found) return false;
  const double y = heightAt(bestX, bestZ);
  if (!std::isfinite(y)) return false;
  // Match the rendered water surface: terrain vertex shader drops water cells by WATER_DROP (0.15 m).
  waterY = y - WATER_DROP;
  return true;
}

namespace {

struct WindowAtlasCache {
  bool started = false;
  bool ready = false;
  uint64_t version = 1;
  TexturePtr atlas;
  TexturePtr mask;
};

WindowAtlasCache& windowAtlasCache() {
  static auto* c = new WindowAtlasCache();
  return *c;
}

TexturePtr makeWindowAtlasTex(Image img, bool srgb) {
  if (!img) return nullptr;
  auto t = make<Texture>();
  t->image = img.handle;
  t->ownsImage = true;
  t->releaseSourceAfterUpload = true;
  t->width = img.width;
  t->height = img.height;
  t->srgb = srgb;
  t->flipY = true;
  t->wrapS = Wrapping::ClampToEdge;
  t->wrapT = Wrapping::ClampToEdge;
  t->minFilter = Filter::LinearMipmapLinear;
  t->magFilter = Filter::Linear;
  t->anisotropy = 4;
  t->needsUpdate();
  return t;
}

#ifndef __EMSCRIPTEN__
bool readLocalFile(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) return false;
  const std::streamsize sz = in.tellg();
  if (sz <= 16 || sz > 8 * 1024 * 1024) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}

bool tryLoadLocalWindowAtlas(WindowAtlasCache& cache) {
  std::vector<std::string> dirs;
  if (const char* env = std::getenv("FS_EXPERIMENTAL_ASSETS"); env && *env) {
    dirs.push_back(std::string(env) + "/textures");
  }
  dirs.push_back("web/assets/textures");
  dirs.push_back("assets/textures");
  dirs.push_back("docs/game_assets/textures");
  dirs.push_back("../driving-simulator.blend/docs/game_assets/textures");
  if (const char* home = std::getenv("HOME"); home && *home) {
    dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/docs/game_assets/textures");
  }
  for (const std::string& dir : dirs) {
    Bytes jpgBytes, maskBytes;
    if (!readLocalFile(dir + "/window_atlas_de.jpg", jpgBytes)) continue;
    if (!readLocalFile(dir + "/window_atlas_de_mask.png", maskBytes)) continue;
    Image imgAtlas = canvasNative::decodeNow(jpgBytes);
    Image imgMask = canvasNative::decodeNow(maskBytes);
    if (imgAtlas && imgMask) {
      cache.atlas = makeWindowAtlasTex(imgAtlas, true);
      cache.mask = makeWindowAtlasTex(imgMask, false);
      cache.ready = true;
      cache.version++;
      return true;
    }
    if (imgAtlas) freeImage(imgAtlas);
    if (imgMask) freeImage(imgMask);
  }
  return false;
}
#endif

Task<void> fetchRemoteWindowAtlas() {
  WindowAtlasCache& cache = windowAtlasCache();
  const std::string base = plat::locationBase();
  const std::vector<std::string> prefixes = {
      base + "assets/textures/",
      base + "game_assets/textures/",
  };
  for (const std::string& pfx : prefixes) {
    plat::Response rAtlas = co_await plat::within(plat::fetch(pfx + "window_atlas_de.jpg"), 15000);
    if (!rAtlas.ok() || rAtlas.body.empty()) continue;
    plat::Response rMask = co_await plat::within(plat::fetch(pfx + "window_atlas_de_mask.png"), 15000);
    if (!rMask.ok() || rMask.body.empty()) continue;
    Image imgAtlas = co_await decodeImage(std::move(rAtlas.body), "image/jpeg");
    if (!imgAtlas) continue;
    Image imgMask = co_await decodeImage(std::move(rMask.body), "image/png");
    if (!imgMask) {
      freeImage(imgAtlas);
      continue;
    }
    cache.atlas = makeWindowAtlasTex(imgAtlas, true);
    cache.mask = makeWindowAtlasTex(imgMask, false);
    cache.ready = true;
    cache.version++;
    co_return;
  }
}

}  // namespace

bool TileManager::sharedWindowAtlas(TexturePtr& atlas, TexturePtr& mask) {
  WindowAtlasCache& cache = windowAtlasCache();
  if (!cache.started) {
    cache.started = true;
    bool loaded = false;
#ifndef __EMSCRIPTEN__
    loaded = tryLoadLocalWindowAtlas(cache);
#endif
    if (!loaded) fetchRemoteWindowAtlas().detach();
  }
  if (!cache.ready || !cache.atlas || !cache.mask || cache.atlas->width <= 0 || cache.mask->width <= 0) {
    atlas = nullptr;
    mask = nullptr;
    return false;
  }
  atlas = cache.atlas;
  mask = cache.mask;
  return true;
}

uint64_t TileManager::sharedWindowAtlasVersion() {
  return windowAtlasCache().version;
}

}  // namespace fs
