// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render engine core platform
/**
 * The furniture of a stop: how big every model is, where people sit, and how many draw calls
 * they cost (src/render/stopmodels.cpp).  The sizes are the ones a player meets: a bench you
 * can sit on at knee height, a bin you can throw into, a board and a sign you can read.
 *
 * Origin: src/render/stopmodels.ts @ v1.7.7
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "engine/engine.h"
#include "engine/math/shapes.h"
#include "render/people.h"
#include "render/stopmodels.h"

using namespace fs;

namespace {

constexpr double EPS = 0.002;

Box3 boxOf(const std::shared_ptr<Object3D>& o) {
  Box3 b;
  b.setFromObject(*o);
  return b;
}

void near(double got, double want, const char* what) {
  if (!(std::abs(got - want) < EPS)) {
    std::fprintf(stderr, "FAIL %s: %.4f, expected %.4f\n", what, got, want);
    assert(std::abs(got - want) < EPS);
  }
}

/** every mesh under the object – the models merge their pieces into a handful of them */
int meshesOf(const std::shared_ptr<Object3D>& o) {
  int n = 0;
  o->traverse([&n](Object3D& child) {
    if (dynamic_cast<Mesh*>(&child)) n++;
  });
  return n;
}

}  // namespace

int main() {
  // ---- the bench: 1.84 m long, SEAT_HEIGHT high, a backrest you lean against
  {
    auto g = bench();
    const Box3 b = boxOf(g);
    near(b.min.x, -0.92, "bench left");
    near(b.max.x, 0.92, "bench right");
    near(b.min.y, 0.0, "bench foot");
    near(b.max.y, 0.877, "bench top");
    near(b.min.z, -0.21, "bench back edge");
    near(b.max.z, 0.353, "bench front edge");
    assert(meshesOf(g) == 1);
    // three sit along it, facing the way the bench faces (−z), their backsides on the slats
    const std::vector<std::array<double, 2>> seats = benchSeats();
    assert(seats.size() == 3);
    const double xs[3] = {-0.55, 0.0, 0.55};
    for (size_t i = 0; i < seats.size(); i++) {
      near(seats[i][0], xs[i], "bench seat x");
      near(seats[i][1], 0.11, "bench seat z");
    }
    assert(std::abs(SEAT_HEIGHT - 0.45) < EPS);
  }

  // ---- the bin: 0.95 m high, its opening towards −z above the middle
  {
    auto g = bin();
    const Box3 b = boxOf(g);
    near(b.max.y, 0.945, "bin top");
    near(b.min.y, 0.0, "bin foot");
    near(b.max.x, 0.235, "bin side");
    assert(meshesOf(g) == 1);
  }

  // ---- Sh 7: a black H on white, 0.5 × 0.6 m, on a post; its face towards −z
  {
    auto g = stopBoard();
    const Box3 b = boxOf(g);
    near(b.min.x, -0.25, "board left");
    near(b.max.x, 0.25, "board right");
    near(b.max.y, 2.34, "board top");
    near(b.min.z, -0.049, "board face");
    assert(meshesOf(g) == 2);   // the post with the plate, the face on it
  }

  // ---- St 5 and St 6: a diamond 0.708 m across, high enough to read over a tram (2.95 m)
  {
    auto g = pantographSign(false);
    const Box3 b = boxOf(g);
    near(b.max.x, 0.354, "sign right");
    near(b.min.x, -0.354, "sign left");
    near(b.max.y, 3.39, "sign top");
    near(b.min.y, 0.0, "sign foot");
    assert(meshesOf(g) == 2);
    // St 6 has the stripe upright and St 5 across: two different faces
    auto raise = pantographSign(true);
    const Box3 br = boxOf(raise);
    near(br.max.y, 3.39, "sign top");
    assert(raise->children[1]->as<Mesh>()->geometry != g->children[1]->as<Mesh>()->geometry);
  }

  // ---- the seats in a shelter of a given width: 0.75 m from the wall, 0.6 m apart, at the back
  {
    const std::vector<std::array<double, 2>> seats = shelterSeats(3.6);
    assert(seats.size() == 5);
    near(seats[0][0], -1.05, "first seat x");
    near(seats.back()[0], 1.4, "last seat x");
    for (size_t i = 0; i < seats.size(); i++) near(seats[i][1], 1.55 / 2 - 0.24, "seat z");
    assert(shelterSeats(1.6).size() == 1);   // a narrow shelter still seats one
    assert(shelterSeats(6.0).size() > 5);
  }

  // ---- made once, shared by every stop that has one
  {
    auto a = bench();
    auto b = bench();
    assert(a->children[0]->as<Mesh>()->geometry == b->children[0]->as<Mesh>()->geometry);
    assert(a.get() != b.get());
  }

  std::printf("stopmodels: all checks passed\n");
  return 0;
}
