// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render worldgen world sim engine core platform geo
/**
 * Verification suite for:
 *  1. Sign post consolidation (`consolidateSignPosts`) and plate/pole clearance:
 *     - opposite-facing & same-facing posts within 1.6 m merge onto 1 pole,
 *       deduplicating codes and capping main plates at 3 + supplementary plates;
 *     - perpendicular posts stay separate;
 *     - front/back plate offsets (0.055 m / 0.048 m) clear the r = 0.03 m pole;
 *     - pole top stops below maxPlateTop.
 *  2. Streetlamp spatial deduplication (`deduplicateLamps` + `PropRenderer::add`):
 *     - deduplicateLamps enforces >= 11.0 m spacing (MIN_LAMP_SPACING_M);
 *     - cross-tile PropRenderer::add deduplicates lamps within < 11.0 m;
 *     - lampSkip callback suppresses lamps in custom landmark clear zones.
 *  3. Road lane/turn/merge arrows (`RoadMesher::markings` + `arrows` + `mergeArrow`):
 *     - arrow triangles are all upward-facing (cross.y > 0);
 *     - lateral vertices stay inside min(0.95, 0.36 * lw) of lane centerline;
 *     - longitudinal extents stay inside edge bounds [cutA, len - cutB].
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "render/props.h"
#include "render/signs.h"
#include "render/tiles.h"
#include "world/tilefmt.h"
#include "spatial/grid.h"
#include "world/types.h"
#include "world/world.h"
#include "world/worldjson.h"
#include "engine/meshacc.h"
#include "worldgen/roadmesh.h"

using namespace fs;

namespace {

int failures = 0;

#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

// ---------------------------------------------------------------------------
// 1. Sign consolidation & standoff

SignPost makePost(double x, double y, double z, double yaw, std::vector<std::string> s, double h = 2.0, int big = 0) {
  SignPost p;
  p.x = x;
  p.y = y;
  p.z = z;
  p.yaw = yaw;
  p.s = std::move(s);
  p.h = h;
  p.big = big;
  return p;
}

void testSignConsolidation() {
  std::printf("  sign post consolidation & standoff\n");

  // --- Opposite-facing posts within 1.6 m merge, moving `p.s` onto A's back board (dedup + cap).
  {
    std::vector<SignPost> posts = {
        makePost(100.0, 200.0, -50.0, 0.0, {"205", "101"}),
        makePost(101.2, 200.0, -50.5, 3.14159265, {"205", "1020-30", "1004-30:150"}),
    };
    consolidateSignPosts(posts);
    CHECK(posts.size() == 1, "opposite-facing posts within 1.6 m merge onto 1 pole (got %zu)", posts.size());
    if (posts.size() == 1) {
      CHECK(posts[0].s == (std::vector<std::string>{"205", "101"}), "front plates preserved");
      CHECK(posts[0].b.has_value(), "back plates created for opposite-facing sign");
      const std::vector<std::string> wantBack = {"205", "1020-30", "1004-30:150"};
      CHECK(posts[0].b && *posts[0].b == wantBack, "opposite plates moved onto back side, deduped and ordered (size=%zu)",
            posts[0].b ? posts[0].b->size() : 0);
    }
  }

  // --- Same-facing posts within 1.6 m merge onto one pole, capping main plates at 3 and keeping supplements.
  {
    std::vector<SignPost> posts = {
        makePost(10.0, 0.0, 10.0, 1.0, {"205", "101"}),
        makePost(11.3, 0.0, 10.4, 1.05, {"205", "206", "274-50", "1020-30", "1020-31"}),
    };
    consolidateSignPosts(posts);
    CHECK(posts.size() == 1, "same-facing posts within 1.6 m merge onto 1 pole (got %zu)", posts.size());
    if (posts.size() == 1) {
      int mains = 0, sups = 0;
      for (const std::string& c : posts[0].s) {
        if (c == "205" || c == "101" || c == "274-50" || c == "206") mains++;
        else sups++;
      }
      CHECK(mains == 3, "main plates capped at 3 (got %d)", mains);
      CHECK(sups == 2, "both unique supplementary plates kept (got %d)", sups);
      CHECK(!posts[0].b.has_value() || posts[0].b->empty(), "same-facing merge does not create back plates");
    }
  }

  // --- Perpendicular posts (cos < 0.70) must never merge.
  {
    std::vector<SignPost> posts = {
        makePost(0.0, 0.0, 0.0, 0.0, {"205"}),
        makePost(0.5, 0.0, 0.5, 1.5707963, {"101"}),
    };
    consolidateSignPosts(posts);
    CHECK(posts.size() == 2, "perpendicular posts remain separate (got %zu)", posts.size());
  }

  // --- Beyond 1.6 m radius stays separate.
  {
    std::vector<SignPost> posts = {
        makePost(0.0, 0.0, 0.0, 0.0, {"205"}),
        makePost(2.0, 0.0, 0.0, 0.0, {"205"}),
    };
    consolidateSignPosts(posts);
    CHECK(posts.size() == 2, "posts beyond 1.6 m stay separate (got %zu)", posts.size());
  }

  // --- SignRenderer::build: front/back plate standoffs clear r=0.03 m pole and poles stop below maxPlateTop.
  {
    SignRenderer signs("signs/", 4);
    const double cx = 1000.0, yBase = 200.0, cz = -500.0;
    const std::shared_ptr<Group> g1 = signs.build({makePost(1000.0, 200.0, -500.0, 0.0, {"205"}, 2.0)}, cx, yBase, cz);
    CHECK(g1->children.size() == 2, "sign group has posts and plates");
    const InstancedMesh& pole = static_cast<InstancedMesh&>(*g1->children[0]);
    const Mesh& plates = static_cast<Mesh&>(*g1->children[1]);
    const BufferAttribute& pos = *plates.geometry->position();

    // For yaw=0, front faces -Z: front boxes at local z=-0.055, back boxes at local z=-0.048.
    double minFrontZ = 1e9, maxFrontZ = -1e9;
    double minBackZ = 1e9, maxBackZ = -1e9;
    for (size_t i = 0; i < 4; i++) {
      minFrontZ = std::min(minFrontZ, pos.getZ(i));
      maxFrontZ = std::max(maxFrontZ, pos.getZ(i));
    }
    for (size_t i = 4; i < 8; i++) {
      minBackZ = std::min(minBackZ, pos.getZ(i));
      maxBackZ = std::max(maxBackZ, pos.getZ(i));
    }
    CHECK(std::fabs(maxFrontZ - (-0.055)) < 1e-4 && std::fabs(minFrontZ - (-0.055)) < 1e-4,
          "front plate standoff is 0.055 m (got %.5f)", maxFrontZ);
    CHECK(std::fabs(maxBackZ - (-0.048)) < 1e-4 && std::fabs(minBackZ - (-0.048)) < 1e-4,
          "back plate standoff is 0.048 m (got %.5f)", maxBackZ);
    CHECK(std::fabs(maxFrontZ) > 0.03f && std::fabs(maxBackZ) > 0.03f,
          "both plate offsets clear r=0.03 m pole cylinder");

    // Pole top vs max plate top (local tile Y relative to yBase=200).
    Matrix4 poleMat;
    pole.getMatrixAt(0, poleMat);
    const double poleTopLocalY = poleMat.elements[13] + poleMat.elements[5];
    double maxPlateLocalY = -1e9;
    for (size_t i = 0; i < 8; i++) maxPlateLocalY = std::max(maxPlateLocalY, pos.getY(i));
    CHECK(poleTopLocalY >= 2.0 && poleTopLocalY <= maxPlateLocalY + 1e-4,
          "pole top (%.4f) stays at/below maxPlateTop (%.4f)", poleTopLocalY, maxPlateLocalY);
  }
}

// ---------------------------------------------------------------------------
// 2. Streetlamp deduplication & lampSkip

void testLampDedup() {
  std::printf("  streetlamp deduplication & lampSkip\n");

  // --- Pure deduplicateLamps helper: enforces >= 11.0 m spacing first-come-first-served.
  {
    const std::vector<std::array<double, 4>> lamps = {
        {0.0, 0.0, 0.0, 0.0},
        {5.0, 0.0, 0.0, 0.0},     // 5 m from #0 -> dropped
        {10.99, 0.0, 0.0, 0.0},   // 10.99 m from #0 -> dropped
        {11.0, 0.0, 0.0, 0.0},    // exactly 11.0 m -> kept
        {16.0, 0.0, 11.0, 0.0},   // > 11 m from kept -> kept
        {8.0, 0.0, 7.0, 0.0},     // ~10.6 m from #0 -> dropped
        {0.0, 0.0, 11.5, 0.0},    // > 11 m from all kept -> kept
    };
    const auto kept = deduplicateLamps(lamps, MIN_LAMP_SPACING_M);
    bool allSpaced = true;
    for (size_t i = 0; i < kept.size(); i++)
      for (size_t j = i + 1; j < kept.size(); j++)
        if (std::hypot(kept[i][0] - kept[j][0], kept[i][2] - kept[j][2]) < MIN_LAMP_SPACING_M - 1e-9) allSpaced = false;
    CHECK(allSpaced, "deduplicateLamps keeps all pairs >= 11.0 m apart");
    CHECK(kept.size() == 4, "deduplicateLamps drops close duplicates and keeps 4 spaced lamps (got %zu)", kept.size());
  }

  // --- PropRenderer cross-tile deduplication & lampSkip integration.
  {
    PropRenderer props;
    auto makeTile = [](const std::string& key, double cx, double cz, std::vector<TileObject> objs) {
      TileHeader h;
      h.v = 2;
      h.ix = 3;
      h.iz = -2;
      h.cx = cx;
      h.cz = cz;
      h.yBase = 200;
      h.size = 500;
      h.terrainN = 2;
      h.terrainMin = 200;
      h.terrainScale = 0.04;
      h.coverN = 1;
      h.objects = std::move(objs);
      auto tile = std::make_unique<LoadedTile>();
      tile->key = key;
      tile->data = unpackTile(packTile(h, {{"hgt", SectionArray(std::vector<uint16_t>(4))},
                                            {"cov", SectionArray(std::vector<uint8_t>(1))}}));
      tile->header = tile->data.header;
      tile->group = make<Group>();
      return tile;
    };
    auto lamp = [](double x, double z) {
      TileObject o;
      o.k = "lamp";
      o.x = x;
      o.y = 201.0;
      o.z = z;
      o.yaw = 0.0;
      return o;
    };

    // Tile 1 has two lamps 40 m apart plus one 6 m from lamp 0 (should dedupe within tile).
    auto t1 = makeTile("t1", 1000, -500, {lamp(1000, -500), lamp(1006, -500), lamp(1040, -500)});
    // Tile 2 has one lamp 5 m from Tile 1's lamp at (1000,-500) (must dedupe across tiles) and one far away (kept).
    auto t2 = makeTile("t2", 1000, -500, {lamp(1005, -500), lamp(1200, -500)});

    props.add(*t1);
    props.add(*t2);

    auto countLamps = [](const std::unique_ptr<LoadedTile>& tile) -> int {
      if (tile->group->children.empty()) return 0;
      for (const ObjectPtr& child : tile->group->children[0]->children) {
        if (child->name == "lamps") return static_cast<InstancedMesh&>(*child).count;
      }
      return 0;
    };
    const int c1 = countLamps(t1);
    const int c2 = countLamps(t2);
    std::printf("    tile1 lamps=%d, tile2 lamps=%d\n", c1, c2);
    CHECK(c1 == 2, "within-tile lamp dedup keeps 2 spaced lamps (got %d)", c1);
    CHECK(c2 == 1, "cross-tile lamp dedup drops lamp 5 m from previous tile and keeps far lamp (got %d)", c2);

    // --- lampSkip suppresses lamps inside a clear zone.
    PropRenderer propsSkipped;
    propsSkipped.lampSkip = [](double x, double z) { return std::hypot(x - 1000.0, z + 500.0) <= 20.0; };
    auto t3 = makeTile("t3", 1000, -500, {lamp(1000, -500), lamp(1040, -500)});
    propsSkipped.add(*t3);
    const int c3 = countLamps(t3);
    CHECK(c3 == 1, "lampSkip suppresses lamp inside clear zone and keeps outside lamp (got %d)", c3);
  }
}

// ---------------------------------------------------------------------------
// 3. Lane/turn/merge arrow geometry invariants

struct ArrowStats {
  size_t tris = 0;
  int downTris = 0;
  double maxAbsOff = 0.0;
  double minS = 1e9;
  double maxS = -1e9;
};

void testLaneArrowGeometry() {
  std::printf("  lane/turn/merge arrow geometry invariants\n");

  auto buildWorld = [](int lf, int lb, double lw, int flags, const std::string& tf, const std::string& tb) {
    WorldJson wj;
    wj.version = 1;
    wj.meta.name = "Arrow test";
    wj.meta.minX = -500;
    wj.meta.maxX = 500;
    wj.meta.minZ = -500;
    wj.meta.maxZ = 500;
    wj.meta.tileSize = 500;

    NodeJson n0, n1, n2, n3;
    n0.x = 0;   n0.y = 100; n0.z = 0;  n0.t = CTRL_NONE;
    n1.x = 100; n1.y = 100; n1.z = 0;  n1.t = CTRL_NONE;
    n2.x = 100; n2.y = 100; n2.z = 20; n2.t = CTRL_NONE;
    n3.x = 0;   n3.y = 100; n3.z = 20; n3.t = CTRL_NONE;
    wj.nodes = {n0, n1, n2, n3};

    auto makeEdge = [](int a, int b, double x0, double z0, double x1, double z1, int lf_, int lb_, double lw_, int fl) {
      EdgeJson e;
      e.a = a; e.b = b; e.c = RESIDENTIAL;
      e.n = "Test edge";
      e.lf = lf_; e.lb = lb_;
      e.lw = lw_;
      e.w = (lf_ + lb_) * lw_;
      e.mf = 50; e.mb = 50;
      e.f = fl;
      e.ca = 0; e.cb = 0;
      for (int k = 0; k <= 5; k++) {
        const double t = static_cast<double>(k) / 5.0;
        e.p.push_back(x0 + (x1 - x0) * t);
        e.p.push_back(100.0);
        e.p.push_back(z0 + (z1 - z0) * t);
      }
      return e;
    };
    EdgeJson e0 = makeEdge(0, 1, 0.0, 0.0, 100.0, 0.0, lf, lb, lw, flags);
    e0.tf = tf;
    e0.tb = tb;
    wj.edges = {e0,
                makeEdge(1, 2, 100.0, 0.0, 100.0, 20.0, 1, 1, 3.0, 0),
                makeEdge(2, 3, 100.0, 20.0, 0.0, 20.0, 1, 1, 3.0, 0),
                makeEdge(3, 0, 0.0, 20.0, 0.0, 0.0, 1, 1, 3.0, 0)};

    auto linkNode = [&](NodeJson& node, int nodeIdx) {
      for (int ei = 0; ei < 4; ei++) {
        const EdgeJson& ej = wj.edges[static_cast<size_t>(ei)];
        if (ej.a == nodeIdx || ej.b == nodeIdx) node.arms.push_back(ArmJson(ei, ROLE_NONE, -1, 0.0));
      }
    };
    for (int i = 0; i < 4; i++) linkNode(wj.nodes[static_cast<size_t>(i)], i);
    computeAllCuts(wj);
    return wj;
  };

  auto inspect = [&](const char* label, int lf, int lb, double lw, int flags, const std::string& tf, const std::string& tb) {
    WorldJson wj = buildWorld(lf, lb, lw, flags, tf, tb);
    World world(wj);
    gen::TileSet ts(-50, -250, 250, 250, TILE);
    gen::RoadMesher mesher(world, ts, {});
    const Edge& e = *world.edges[0];
    mesher.markings(e);

    const double s0 = e.cutA;
    const double s1 = e.len - e.cutB;
    const double uMax = std::min(0.95, 0.36 * lw);
    ArrowStats st;

    // Expected arrow station windows (matches RoadMesher::arrows & mergeArrow).
    std::vector<std::pair<double, double>> windows;
    const bool urban = (flags & EF_URBAN) != 0;
    const double stretch = urban ? 1.0 : 1.5;
    const double backs[2] = {urban ? 7.0 : 9.5, urban ? 32.0 : 40.0};
    for (double back : backs) {
      const double sa = s1 - back;
      const double vEnd = sa + 5.0 * stretch;
      if (std::min(sa, vEnd) >= s0 + 1.5 && std::max(sa, vEnd) <= s1 - 1.5) windows.emplace_back(sa - 0.1, vEnd + 0.3);
    }
    if ((flags & EF_PASSING) != 0 && lf == 2 && lb >= 1) {
      for (double back : {30.0, 80.0, 130.0}) {
        if (s1 - back > s0 + 20) windows.emplace_back(s1 - back - 0.1, s1 - back + 5.0);
      }
    }

    for (const auto& td : ts.tiles) {
      const gen::MeshAcc& m = td->mark;
      for (size_t i = 0; i + 2 < m.idx.size(); i += 3) {
        const uint32_t ids[3] = {m.idx[i], m.idx[i + 1], m.idx[i + 2]};
        double xs[3], zs[3];
        for (int k = 0; k < 3; k++) {
          xs[k] = m.pos[ids[k] * 3];
          zs[k] = m.pos[ids[k] * 3 + 2];
        }
        // Normal Y (XZ cross product) must point upward (+Y).
        const double ny = (zs[1] - zs[0]) * (xs[2] - xs[0]) - (xs[1] - xs[0]) * (zs[2] - zs[0]);
        if (std::fabs(ny) <= 1e-12) continue;

        // Edge runs along +X; left normal (tz,-tx)=(0,-1), so lateral offset = -(z - z0).
        double offs[3] = {-(zs[0] - e.pl.pts[2]), -(zs[1] - e.pl.pts[2]), -(zs[2] - e.pl.pts[2])};
        const double xsMin = std::min({xs[0], xs[1], xs[2]});
        const double xsMax = std::max({xs[0], xs[1], xs[2]});
        const double offsMin = std::min({offs[0], offs[1], offs[2]});
        const double offsMax = std::max({offs[0], offs[1], offs[2]});
        const double sMid = 0.5 * (xsMin + xsMax) - e.pl.pts[0];
        // Skip long thin lane/centre/edge stripes (width ~0.12 m, span >= 1.5 m).
        if ((xsMax - xsMin) >= 1.5 && (offsMax - offsMin) <= 0.16) continue;
        // Restrict to arrow footprint station windows.
        bool inWindow = false;
        for (const auto& w : windows)
          if (sMid >= w.first && sMid <= w.second) inWindow = true;
        if (!inWindow) continue;

        st.tris++;
        if (ny <= 0.0) st.downTris++;
        for (int k = 0; k < 3; k++) {
          const double s = xs[k] - e.pl.pts[0];
          st.minS = std::min(st.minS, s);
          st.maxS = std::max(st.maxS, s);
          st.maxAbsOff = std::max(st.maxAbsOff, std::fabs(offs[k]));
        }
      }
    }
    std::printf("    [%s] tris=%zu down=%d max|off|=%.3f (uMax=%.3f) s=[%.2f, %.2f] edge=[%.2f, %.2f]\n",
                label, st.tris, st.downTris, st.maxAbsOff, uMax, st.minS, st.maxS, s0, s1);
    CHECK(st.tris > 0, "[%s] arrows produce mark triangles", label);
    CHECK(st.downTris == 0, "[%s] every arrow triangle faces upward (down=%d)", label, st.downTris);
    CHECK(st.maxAbsOff <= uMax + 2e-3, "[%s] arrow lateral extent <= min(0.95, 0.36*lw)=%.3f (got %.4f)", label, uMax, st.maxAbsOff);
    CHECK(st.minS >= s0 - 1e-3 && st.maxS <= s1 + 1e-3, "[%s] arrows stay within edge segment bounds", label);
  };

  // Single-lane urban through arrow: Layer::mark contains ONLY the arrow triangles.
  inspect("urban-through-lw3.0", 1, 0, 3.0, EF_MARKED | EF_URBAN, "through", "");
  // Single-lane urban left-turn-only arrow: narrower lane lw=2.5 -> uMax=0.90.
  inspect("urban-left-lw2.5", 1, 0, 2.5, EF_MARKED | EF_URBAN, "left", "");
  // Same lane with through+right combined arrow.
  inspect("urban-through-right-lw2.5", 1, 0, 2.5, EF_MARKED | EF_URBAN, "through;right", "");
  // 2+1 passing lane merge arrow: center double lines stay at |off| ~1.4-1.7, merge arrow clamped to uMax=0.95.
  inspect("urban-merge-passing-lw3.0", 2, 1, 3.0, EF_MARKED | EF_URBAN | EF_PASSING, "", "");
}

}  // namespace

int main() {
  std::printf("props_signs_arrows_test\n");
  testSignConsolidation();
  testLampDedup();
  testLaneArrowGeometry();
  if (failures > 0) {
    std::printf("props_signs_arrows_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("props_signs_arrows_test: ok\n");
  return 0;
}
