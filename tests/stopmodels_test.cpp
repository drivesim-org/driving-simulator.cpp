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
#include <utility>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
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

  // ---- the stop sign: Zeichen 224 at 2.3 m, the plates with the pictogram and the name below, the timetable in front
  {
    auto g = stopSign(StopKind::Both, "Baunatal Stadtmitte");
    const Box3 b = boxOf(g);
    near(b.min.y, 0.0, "stop sign foot");
    near(b.max.y, 2.585, "stop sign top (the cap of the pole)");
    near(b.max.x, 0.35, "the name plate, 0.7 m wide");
    near(b.min.x, -0.35, "the name plate, 0.7 m wide");
    near(b.min.z, -0.103, "the case of the timetable in front");
    near(b.max.z, 0.052, "the plates behind the pole");
    // the pole, the faces of the signs, the pictures from the page of names
    assert(meshesOf(g) == 3);
    assert(g->userData.contains("release"));
    // the same name again: the same place on the same page
    auto again = stopSign(StopKind::Both, "Baunatal Stadtmitte");
    assert(again->children[2]->as<Mesh>()->geometry == g->children[2]->as<Mesh>()->geometry);
    assert(again->children[2]->as<Mesh>()->material == g->children[2]->as<Mesh>()->material);
    // a page holds 13 names: the 14th goes on a new page
    std::vector<std::shared_ptr<Group>> signs;
    for (int i = 0; i < 12; i++) signs.push_back(stopSign(StopKind::Bus, "Halt " + std::to_string(i)));
    for (const auto& s : signs) assert(s->children[2]->as<Mesh>()->material == g->children[2]->as<Mesh>()->material);
    auto extra = stopSign(StopKind::Tram, "Halt 12");
    assert(extra->children[2]->as<Mesh>()->material != g->children[2]->as<Mesh>()->material);
    // a name given back makes room on the first page again (once nobody shows it)
    releaseModel(*signs[0]);
    assert(!signs[0]->userData.contains("release"));
    auto next = stopSign(StopKind::Bus, "Halt 13");
    assert(next->children[2]->as<Mesh>()->material == g->children[2]->as<Mesh>()->material);
    releaseModel(*again);
    auto another = stopSign(StopKind::Bus, "Halt 14");
    assert(another->children[2]->as<Mesh>()->material != g->children[2]->as<Mesh>()->material);   // "Baunatal Stadtmitte" is still shown by g
    for (const auto& s : signs) releaseModel(*s);
    for (const auto& s : {g, extra, next, another}) releaseModel(*s);
  }

  // ---- a whole stop folded into one mesh a material; what moves is kept as it is
  {
    const std::shared_ptr<Group> statics = make<Group>();
    statics->name = "stop";
    statics->position.set(100, 2, -50);
    auto sign = stopSign(StopKind::Bus, "Rathaus");
    sign->position.set(1, 0, 0);
    statics->add(sign);
    auto b = bench();
    b->position.set(-1.8, 0, 1.4);
    b->rotation.y = 0.3;
    statics->add(b);
    auto c = bin();
    c->position.set(0.9, 0, 0.5);
    statics->add(c);
    auto board = stopBoard();
    statics->add(board);
    const std::shared_ptr<Group> moving = make<Group>();
    moving->userData["dynamic"] = 1;
    moving->position.set(3, 0, 1);
    moving->add(make<Mesh>(boxGeometry(1, 1, 1), basic({})));
    statics->add(moving);
    statics->updateMatrixWorld(true);
    Box3 before;
    before.setFromObject(*statics);
    auto out = mergeStatic(*statics);
    assert(statics->children.empty());
    near(out->position.x, 100, "the merged stop stands where the stop stood");
    // PAINT, FACE, the page of names – and the group that moves
    assert(out->children.size() == 4);
    assert(out->children[3] == moving);
    near(moving->position.x, 3, "kept in its place");
    assert(meshesOf(out) == 4);
    out->updateMatrixWorld(true);
    Box3 after;
    after.setFromObject(*out);
    // (about the same: the box of the turned bench before is the box round its turned box – three.js's
    // setFromObject without `precise` –, after it is the box round its own corners, a little tighter)
    for (const auto& [a, b] : {std::pair{after.min.x, before.min.x}, {after.max.x, before.max.x}, {after.min.z, before.min.z}, {after.max.y, before.max.y}}) {
      if (!(std::abs(a - b) < 0.02)) std::fprintf(stderr, "FAIL merged: the same extent: %.4f, expected %.4f\n", a, b);
      assert(std::abs(a - b) < 0.02);
    }
    // the names it holds go with releaseModel on the merged stop
    assert(out->userData.contains("release"));
    releaseModel(*out);
    assert(!out->userData.contains("release"));
  }

  // ---- the shelter: 3.6 m wide, 1.55 m deep, its roof 2.4 m up; the frame, the posters and the lamp, the glass
  {
    auto g = shelter(3.6);
    const Box3 b = boxOf(g);
    near(b.min.x, -1.9, "the rim of the roof, left");
    near(b.max.x, 1.9, "the rim of the roof, right");
    near(b.min.z, -0.775 - 0.22, "the roof reaches out at the front");
    near(b.max.z, 0.775 + 0.08, "the rim of the roof at the back");
    near(b.max.y, 2.52, "the rim of the roof");
    assert(meshesOf(g) == 3);
    assert(g->children[2]->renderOrder == 1);   // (the glass after what stands behind it)
    assert(g->children[2]->as<Mesh>()->geometry->color()->itemSize == 4);   // (a colour and an opacity a vertex)
    // widths to a tenth of a metre, at least 1.8 m
    assert(shelter(3.61)->children[0]->as<Mesh>()->geometry == g->children[0]->as<Mesh>()->geometry);
    near(boxOf(shelter(1)).max.x, 1.0, "the narrowest shelter, 1.8 m");
  }

  // ---- the overhead line: a 7 m mast with its arm reaching over the track; the wire with its messenger and droppers
  {
    auto m = catenaryMast(2.6);
    const Box3 b = boxOf(m);
    near(b.max.y, 7.04, "the cap of the mast, 7 m high");
    near(b.min.y, -0.02, "the foundation");
    near(b.max.x, 2.72, "the arm reaching over the track");
    assert(meshesOf(m) == 1);
    assert(catenaryMast(2.61)->children[0]->as<Mesh>()->geometry == m->children[0]->as<Mesh>()->geometry);   // (by 5 cm)
    // 9 m of straight wire: the contact wire, the messenger, droppers at 2.25 and 6.75 m
    const std::vector<float> pts = {10, 5.6f, 0, 19, 5.6f, 0};
    auto w = contactWire(pts);
    near(w->position.x, 10, "the wire sits at its first point");
    const auto geo = w->as<Mesh>()->geometry;
    assert(geo->position()->count() == 2 * 4);
    near(geo->position()->getX(4), 2.25, "the first dropper");
    near(geo->position()->getY(5), MESSENGER_ABOVE, "the dropper reaches the messenger");
    assert(contactWire(pts, false)->as<Mesh>()->geometry->position()->count() == 2);
  }

  // ---- a platform: 2.5 m wide, 0.24 m high, its sides 0.15 m into the ground; kerb and strip on the side of the track
  {
    auto m = platform({{10, 1, 0}, {20, 1, 0}, {30, 1, 0}}, 2.5, 0.24, 1);
    near(m->position.x, 10, "the platform sits at its first point");
    m->updateMatrixWorld(true);
    const Box3 b = boxOf(m);
    near(b.min.x, 10, "from the first point");
    near(b.max.x, 30, "to the last");
    near(b.min.z, -1.25, "2.5 m wide");
    near(b.max.z, 1.25, "2.5 m wide");
    near(b.max.y, 1.24, "0.24 m high");
    near(b.min.y, 0.85, "0.15 m into the ground");
    const auto geo = m->geometry;
    assert(geo->hasAttribute("aPf") && geo->hasAttribute("aSide"));
    // 2 pieces × (top, two sides) × 6 + two ends × 6
    assert(geo->position()->count() == 2 * 18 + 12);
    // the top: across it, metres from the edge at the track (on the right of the line: +z, as x runs east)
    near(geo->getAttribute("aPf")->getY(1), 0, "the edge at the track is on the right");
    near(geo->getAttribute("aPf")->getY(0), 2.5, "the far edge");
    // too few points: an empty mesh
    assert(platform({{0, 0, 0}, {0.005, 0, 0}}, 2, 0.2, 1)->geometry->position()->count() == 0);
  }

  // ---- the signals: dark at first; F 1 the bar upright, F 4 the point; a points signal's angle
  {
    TramSignal t;
    assert(t.group->userData.contains("dynamic"));
    assert(t.aspect() == TramAspect::Dark);
    const Box3 b = boxOf(t.group);
    near(b.max.y, 3.5, "the pole 3.5 m, the head's top at its top");
    int lit = 0;
    t.head->traverse([&](Object3D& o) { lit += o.visible && o.renderOrder == 2; });
    assert(lit == 0);
    t.set(TramAspect::F1);
    t.head->traverse([&](Object3D& o) {
      if (o.visible && o.renderOrder == 2) {
        lit++;
        near(o.rotation.z, 3.14159265358979 / 2, "F 1: the bar upright");
      }
    });
    assert(lit == 1);
    t.set(TramAspect::F4);
    assert(t.aspect() == TramAspect::F4);
    SwitchSignal w;
    w.set(SwitchAspect::W2);
    int shown = 0;
    w.head->traverse([&](Object3D& o) { shown += o.visible && o.renderOrder == 2; });
    assert(shown == 1);
    w.set(SwitchAspect::W12);
    shown = 0;
    w.head->traverse([&](Object3D& o) { shown += o.visible && o.renderOrder == 2; });
    assert(shown == 2);
    // the glow's shader is the original's (captured)
    Mesh* glow = nullptr;
    w.head->traverse([&](Object3D& o) {
      if (o.renderOrder == 2) glow = static_cast<Mesh*>(&o);
    });
    assert(glow && glow->material->patch && glow->material->patch->key == "fs-signal-glow");
    assert(glow->material->patch->uniforms.contains("uFsViewH"));
  }

  // ---- the departure board: 1 m wide, its top 2.72 m up; a picture of its own only while awake
  {
    DepartureBoard b(true, BoardSize::Board, false);
    assert(!b.awake());
    assert(b.group->userData.contains("dynamic"));
    const Box3 box = boxOf(b.group);
    near(box.max.y, 2.745, "the little roof on top");
    near(box.max.x, 0.53, "1 m wide, the roof a little wider");
    b.set({{"5", "Baunatal Stadtmitte", 3, std::nullopt}, {"7", "Kassel Hbf", 0, std::nullopt}}, "12:34");
    assert(!b.awake());   // (given, not drawn: asleep)
    b.wake(true);
    assert(b.awake());
    b.wake(false);
    assert(!b.awake());
    DepartureBoard small(true, BoardSize::Small);
    assert(small.awake());
    near(boxOf(small.group).max.y, 2.275, "the small one's top");
    // releaseModel puts it to sleep (the original's userData.release)
    releaseModel(*small.group);
    assert(!small.awake());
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
