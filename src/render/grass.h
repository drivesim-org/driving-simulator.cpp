// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/grass.ts @ v1.7.7
/**
 * Vertical grass on the ground ("No mercy" graphics): blades standing up out
 * of the grass cover of a tile, swaying in the wind (render/grass.ts).
 *
 * The map's cover says where grass is (COVER.GRASS, world/cover.h); a tile's
 * `cover` raster and `heights` give a blade a place to stand and how high the
 * ground is there.  Each blade is a small bent quad, instanced over the grass
 * cells of the tile (one InstancedMesh per tile, like the trees in props.h),
 * and a vertex shader bends them by a wind that travels across the world, so a
 * field ripples as the wind moves over it.
 *
 * It is drawn only on the "No mercy" graphics (the same flag as the water on
 * the roads): there are many blades, and only that preset pays for them.  The
 * blades thin out with the distance and the graphics' tree density, so a phone
 * is not asked to draw a whole meadow.
 */
#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"
#include "render/tiles.h"

namespace fs {

/** The world's grass, tile by tile, swaying in the wind. */
class GrassRenderer {
 public:
  /** how much grass is drawn (the graphics' tree density) */
  double density = 1;
  /**
   * 2.6 lane perf (docs/PERF-RESEARCH.md §E.1): how far blades are drawn (m) – in cells of `CELL` metres, each
   * thinned evenly as it nears the edge; 0: as up to 2.6.0, a tile's blades by its middle's distance out to 900 m.
   * Tiles added before a change keep their way until they are added again.
   */
  double reach = 150;
  static constexpr double CELL = 100;

  GrassRenderer();
  GrassRenderer(const GrassRenderer&) = delete;
  GrassRenderer& operator=(const GrassRenderer&) = delete;

  /** The grass on (or off): the "No mercy" graphics turn it on. */
  void setEnabled(bool on);
  bool enabled() const { return enabled_; }
  /** Blades standing up out of a tile's grass cover. */
  void add(LoadedTile& tile);
  void remove(const std::string& key);
  /** Thinning the grass with the distance and the graphics' density, and the wind moving on. */
  void update(double x, double z, double dt);
  /** Update sun, sky, and ground lighting uniforms for physically grounded grass shading. */
  void setLight(const Vector3& sunDir, const Color& sunColor, double sunIntensity,
                const Color& skyColor, const Color& groundColor);
  void dispose();

  /** the grass of a tile (null: none) – for the tests */
  const InstancedMesh* meshOf(const std::string& key) const;

 private:
  /** The grass of one tile: an InstancedMesh over its grass cells (2.6 lane perf: one for each cell of CELL metres). */
  struct Patch {
    std::shared_ptr<InstancedMesh> mesh;
    double cx = 0;
    double cz = 0;
    int total = 0;
  };
  struct TileGrass {
    std::vector<Patch> patches;
    /** (the reach it was made for: 0 – one patch for the whole tile, by 2.6.0's rule) */
    double reach = 0;
  };
  GeometryPtr geo_;
  MaterialPtr mat_;
  UniformPtr uTime_ = uniform(0.0);
  UniformPtr uWind_ = uniform(Vector2(1, 0.3));
  UniformPtr uSunDir_ = uniform(Vector3(0.4, 0.7, 0.3).normalize());
  UniformPtr uSunColor_ = uniform(Color(0xfff2d0));
  UniformPtr uSkyColor_ = uniform(Color(0xbfd6ff));
  UniformPtr uGroundColor_ = uniform(Color(0x555e44));
  UniformPtr uSunIntensity_ = uniform(1.0);
  UniformPtr uReach_ = uniform(150.0);
  std::unordered_map<std::string, TileGrass> perTile_;
  /** whether it is drawn at all */
  bool enabled_ = false;
  double time_ = 0;
  double lastX_ = 1e18;
  double lastZ_ = 1e18;
  double lastDensity_ = -1.0;
  uint64_t tileRev_ = 0;
  uint64_t lastTileRev_ = ~0ull;
};

}  // namespace fs
