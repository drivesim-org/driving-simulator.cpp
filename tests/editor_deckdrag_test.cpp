// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.x (maps lane – editor/tools/deckdrag.h): a bridge's deck taken in the picture and pulled up, a tunnel's road
 * pulled down – the ray through the finger near the deck takes it, far from it the drag is the view's; the finger's
 * way up the screen is the lift, in steps of 0.5 m; lifted, the deck is higher by it (one step of the editor, undone
 * by one undo); broken off, nothing changes; with a street selected nothing is taken.
 */
#include <cmath>
#include <cstdio>
#include <string>

#include "editor/editor.h"
#include "editor/tools/deckdrag.h"
#include "town.h"
#include "townplace.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    } else {                           \
      std::printf("ok   ");            \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
    }                                  \
  } while (0)

namespace {

/** the deck's height at its middle */
double midY(const Edge& e) {
  PolySample s;
  samplePolyline(e.pl, e.len / 2, s);
  return s.y;
}

/** a ray from a camera 60 m to the side and 20 m up, through the place (x, y, z) */
void rayTo(double x, double y, double z, double sideX, double sideZ, Vector3& o, Vector3& d) {
  o = Vector3(x + sideX * 60, y + 20, z + sideZ * 60);
  const double dx = x - o.x, dy = y - o.y, dz = z - o.z;
  const double l = std::sqrt(dx * dx + dy * dy + dz * dz);
  d = Vector3(dx / l, dy / l, dz / l);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  Place p;
  World& w = p.world();
  const int street = p.street(1, 1, 2, 1);
  p.select(street);
  std::string why;
  CHECK(p.ed->makeStructure("bridge", 30, 70, &why), "a bridge of 40 m made of a street (%s)", why.c_str());
  p.settle();
  const Edge* deck = p.ed->selected && p.ed->selected->ref.n >= 0 ? w.edges[p.ed->selected->ref.n] : nullptr;
  CHECK(deck && (deck->flags & EF_BRIDGE), "the bridge is selected");
  if (!deck) return 1;
  const int id = deck->id;
  const double y0 = midY(*deck);
  PolySample m;
  samplePolyline(deck->pl, deck->len / 2, m);
  // (the camera off to the side of the deck: across its way)
  const double sx = -m.tz, sz = m.tx;
  Vector3 o, d;

  // ---- the pure parts: taken near the deck, not far from it; the lift by the finger's ray
  {
    ed::DeckDrag g;
    rayTo(m.x, m.y, m.z, sx, sz, o, d);
    CHECK(ed::deckGrab(*deck, o, d, g) && std::abs(g.at[1] - m.y) < 0.5, "a ray through the deck's middle takes it (at %.2f)", g.at[1]);
    ed::DeckDrag far;
    rayTo(m.x + m.tx * 300, m.y, m.z + m.tz * 300, sx, sz, o, d);
    CHECK(!ed::deckGrab(*deck, o, d, far), "a ray 300 m along does not");
    rayTo(m.x, m.y + 2.2, m.z, sx, sz, o, d);
    CHECK(std::abs(ed::deckLift(g, o, d) - 2) < 1e-9, "a ray 2.2 m above the place taken: 2 m (steps of 0.5)");
    rayTo(m.x, m.y - 1.3, m.z, sx, sz, o, d);
    CHECK(std::abs(ed::deckLift(g, o, d) + 1.5) < 1e-9, "1.3 m below: −1.5 m");
  }

  // ---- the whole drag: taken, moved, lifted – the deck 3 m higher, one step
  {
    ed::DeckDrag g;
    double said = 0;
    int says = 0;
    const auto say = [&](double by) {
      said = by;
      says++;
    };
    rayTo(m.x, m.y, m.z, sx, sz, o, d);
    CHECK(ed::deckDragged(*p.ed, g, 0, o, d, say), "the drag begins on the deck: taken");
    rayTo(m.x, m.y + 1.6, m.z, sx, sz, o, d);
    ed::deckDragged(*p.ed, g, 1, o, d, say);
    rayTo(m.x, m.y + 3.1, m.z, sx, sz, o, d);
    ed::deckDragged(*p.ed, g, 1, o, d, say);
    CHECK(says == 2 && std::abs(said - 3) < 1e-9, "the shell is told the lift as it changes (%d times, %+.1f)", says, said);
    const size_t steps = p.ed->session.cursor;
    CHECK(ed::deckDragged(*p.ed, g, 2, o, d, say), "lifted: the deck goes up");
    p.settle();
    const Edge* now = w.edges[id];
    CHECK(now && std::abs(midY(*now) - (y0 + 3)) < 0.1 && p.ed->session.cursor == steps + 1, "3 m higher (%.2f → %.2f), in one step", y0, now ? midY(*now) : 0.0);
    CHECK(p.ed->undo(), "undone");
    p.settle();
    CHECK(w.edges[id] && std::abs(midY(*w.edges[id]) - y0) < 0.1, "the deck where it was");
  }

  // ---- broken off: nothing; a drag far from the deck is not the tool's
  {
    p.select(id);
    ed::DeckDrag g;
    rayTo(m.x, m.y, m.z, sx, sz, o, d);
    ed::deckDragged(*p.ed, g, 0, o, d, nullptr);
    rayTo(m.x, m.y + 4, m.z, sx, sz, o, d);
    ed::deckDragged(*p.ed, g, 1, o, d, nullptr);
    const size_t steps = p.ed->session.cursor;
    ed::deckDragged(*p.ed, g, 3, o, d, nullptr);
    CHECK(p.ed->session.cursor == steps && std::abs(midY(*w.edges[id]) - y0) < 0.1, "broken off: the deck stays");
    rayTo(m.x + m.tx * 300, m.y, m.z + m.tz * 300, sx, sz, o, d);
    CHECK(!ed::deckDragged(*p.ed, g, 0, o, d, nullptr), "a drag far from it moves the view");
    p.select(p.street(0, 0, 1, 0));
    rayTo(m.x, m.y, m.z, sx, sz, o, d);
    CHECK(!ed::deckDragged(*p.ed, g, 0, o, d, nullptr), "with a street selected: not taken");
  }

  // ---- a tunnel's road pulled down
  {
    while (p.ed->undo()) p.settle();
    const int other = p.street(2, 2, 3, 2);
    p.select(other);
    CHECK(p.ed->makeStructure("tunnel", 25, 75, &why), "a tunnel made of another street (%s)", why.c_str());
    p.settle();
    const Edge* tube = p.ed->selected && p.ed->selected->ref.n >= 0 ? w.edges[p.ed->selected->ref.n] : nullptr;
    CHECK(tube && (tube->flags & EF_TUNNEL), "the tunnel is selected");
    if (tube) {
      const int tid = tube->id;
      const double t0 = midY(*tube);
      PolySample tm;
      samplePolyline(tube->pl, tube->len / 2, tm);
      ed::DeckDrag g;
      rayTo(tm.x, tm.y, tm.z, -tm.tz, tm.tx, o, d);
      CHECK(ed::deckDragged(*p.ed, g, 0, o, d, nullptr), "its road taken");
      rayTo(tm.x, tm.y - 2.4, tm.z, -tm.tz, tm.tx, o, d);
      ed::deckDragged(*p.ed, g, 1, o, d, nullptr);
      CHECK(ed::deckDragged(*p.ed, g, 2, o, d, nullptr), "and let go");
      p.settle();
      CHECK(w.edges[tid] && std::abs(midY(*w.edges[tid]) - (t0 - 2.5)) < 0.1, "2.5 m deeper (%.2f → %.2f)", t0, w.edges[tid] ? midY(*w.edges[tid]) : 0.0);
    }
  }

  if (failures) {
    std::printf("editor_deckdrag_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_deckdrag_test: ok");
  return 0;
}
