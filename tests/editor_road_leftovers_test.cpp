// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The road editor's leftovers built in 2.4 (lane e; docs/EDITOR.md 5.5 "As built (2.4.0)", slices R2, R3, R4) on the
 * test town, served in a piece of the map as the real one is:
 *
 *  - the presets of a motorway's carriageway, a living street, a pedestrian zone, a track (the section and what else
 *    they set: the zone and its limit, who may not drive there, the surface);
 *  - a road's line moved sideways – its ends stay at their junctions, it eases over past them – and a kerb dragged:
 *    the width and the middle line together, one step ("widen / narrow to the picture"), through the line tool's
 *    buttons and its drags as the screen sends them;
 *  - along the road: a road text (its words, the way it is read), zigzags over a stretch, a driveway – the kerb
 *    lowered there in the world's surface and in the picture made anew –, moved, longer, taken away, a mark dragged;
 *  - the junction: where an arm's road ends (its cut), its mouth over a continuous pavement, the width of a crossing;
 *  - the screen: the rows and buttons of the junction's tabs and of the strip along the road pressed through the
 *    in-memory DOM, the sheet's grip dragged; every new text in English.
 *
 * (No "LINK" line: the editor needs every layer.)
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/junction.h"
#include "editor/tools/roadline.h"
#include "editor/tools/roadregen.h"
#include "editor/tools/section.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "townplace.h"
#include "ui/editor/junction.h"
#include "ui/editor/roadnet.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "world/tilefmt.h"
#include "world/xsection.h"
#include "worldgen/meshacc.h"

using namespace fs;
using namespace fs::ed;
using dom::El;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

double num(const Json& j, const char* key) { return j.at(key).isNumber() ? j.at(key).number : 0; }

/** the middle of a road's line (x, z) and which way it runs there */
std::array<double, 4> middleOf(const Edge& e) {
  PolySample s;
  samplePolyline(e.pl, e.len / 2, s);
  return {s.x, s.z, s.tx, s.tz};
}

// --- the model ---------------------------------------------------------------------------------------------------

void model() {
  Section now;
  now.lf = now.lb = 1;
  now.laneRoom = 6;
  now.l.walk = now.r.walk = 2;
  Section m = presetSection("motorway", now);
  CHECK(m.lf == 3 && m.lb == 0 && std::abs(m.laneRoom - 11.25) < 1e-9 && m.mg > 0 && m.l.walk == 0 && m.r.walk == 0, "a motorway's carriageway: three lanes of 3.75 m, hard strips, no pavements");
  Section back = now;
  back.lf = 0;
  back.lb = 1;
  CHECK(presetSection("motorway", back).lb == 3 && presetSection("motorway", back).lf == 0, "driven the way the road is");
  CHECK(num(presetFlags("motorway"), "f&128") == 1 && num(presetFlags("motorway"), "f&64") == 1, "lines painted");
  Section l = presetSection("living", now);
  CHECK(num(l.l.x, "k") == KERB_FLUSH && num(l.r.x, "k") == KERB_FLUSH && l.l.walk > 0, "a living street: one surface, kerbs flush");
  CHECK(num(presetFlags("living"), "z") == 7 && num(presetFlags("living"), "mf") == 7 && num(presetFlags("living"), "f&64") == 0, "the zone 7 and its limit, no lines");
  CHECK(num(presetFlags("pedestrian"), "no&2") == 1 && num(presetFlags("pedestrian"), "s") == static_cast<double>(SURF_PAVING), "a pedestrian zone: no motor vehicles, paved");
  Section t = presetSection("track", now);
  CHECK(t.lf == 1 && t.lb == 1 && std::abs(t.laneRoom - 3) < 1e-9 && t.l.walk == 0 && num(presetFlags("track"), "s") == static_cast<double>(SURF_GRAVEL), "a track: 3 m of gravel");

  // a line moved sideways
  const std::vector<double> straight = {0, 100, 0, 100, 100, 0};
  const std::vector<double> moved = shiftedLine(straight, 2, 10, 10);
  CHECK(moved.size() == 12, "two points put in where the easing ends (%zu)", moved.size() / 3);
  CHECK(moved[0] == 0 && moved[2] == 0 && moved[9] == 100 && moved[11] == 0, "its ends stay");
  // (a line running +x: its left is −z)
  CHECK(moved.size() == 12 && std::abs(moved[3] - 10) < 1e-9 && std::abs(moved[5] + 2) < 1e-9 && std::abs(moved[8] + 2) < 1e-9, "wholly moved past the easing, to its left");
  CHECK(std::abs(sideOf(straight, 50, -3) - 3) < 1e-9 && std::abs(sideOf(straight, 50, 1) + 1) < 1e-9, "left is +");
  const std::vector<double> kerb = kerbLine(straight, 3);
  CHECK(kerb.size() == 4 && std::abs(kerb[1] + 3) < 1e-9, "a kerb drawn 3 m to the left");
  const KerbMove k = kerbMoved(7, 1, 1, 2.5);
  CHECK(std::abs(k.width - 8) < 1e-9 && std::abs(k.shift - 0.5) < 1e-9, "the left kerb a metre out: 8 m, the middle half a metre left");
  const KerbMove r = kerbMoved(7, -1, -10, 4);
  CHECK(std::abs(r.width - 4) < 1e-9 && std::abs(r.shift - 1.5) < 1e-9, "the right kerb in, no narrower than the lanes need: the middle moves left");
}

// --- the line and the width ----------------------------------------------------------------------------------------

void line() {
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  RoadNetHost rh;
  rh.editor = p.ed.get();
  RoadNetTool tool(rh);
  const std::array<double, 4> m0 = middleOf(p.edge(mid));
  const double w0 = p.edge(mid).width;
  const std::array<double, 3> endA = {p.edge(mid).pl.pts[0], p.edge(mid).pl.pts[1], p.edge(mid).pl.pts[2]};
  CHECK(tool.beginReshape() && std::abs(tool.width - w0) < 0.01, "the line in hand, its width known");
  CHECK(tool.shiftBy(0.5) && tool.shiftBy(0.5), "a metre to its left in two steps");
  CHECK(tool.finishReshape(), "finished");
  p.settle();
  const Edge& e = p.edge(mid);
  const std::array<double, 4> m1 = middleOf(e);
  // (left of the way it runs: (tz, −tx))
  const double side = (m1[0] - m0[0]) * m0[3] - (m1[1] - m0[1]) * m0[2];
  CHECK(std::abs(side - 1) < 0.02, "its middle a metre to the left (%.2f)", side);
  CHECK(std::abs(e.pl.pts[0] - endA[0]) < 0.01 && std::abs(e.pl.pts[2] - endA[2]) < 0.01, "its start still at its junction");
  CHECK(p.ed->session.cursor == 1, "one step");
  // a kerb dragged outwards – width and line in one step
  p.select(mid);
  CHECK(tool.beginReshape(), "again");
  CHECK(tool.kerbBy(-1, 1.5), "the right kerb 1.5 m out");
  CHECK(std::abs(tool.width - (w0 + 1.5)) < 0.01, "1.5 m wider in hand");
  CHECK(tool.finishReshape(), "finished");
  p.settle();
  CHECK(std::abs(p.edge(mid).width - (w0 + 1.5)) < 0.02, "the road as wide (%.2f)", p.edge(mid).width);
  const std::array<double, 4> m2 = middleOf(p.edge(mid));
  const double side2 = (m2[0] - m1[0]) * m1[3] - (m2[1] - m1[1]) * m1[2];
  CHECK(std::abs(side2 + 0.75) < 0.03, "its middle 0.75 m to the right (%.2f)", side2);
  CHECK(p.ed->session.cursor == 2, "one step for both");
  CHECK(p.edge(mid).lanesF == 1 && p.edge(mid).lanesB == 1 && std::abs(p.edge(mid).laneW * 2 - (p.edge(mid).width - p.edge(mid).marginL - p.edge(mid).marginR)) < 0.05, "the lanes share it");
  // the drags as the screen sends them: the whole line, then a kerb
  p.select(mid);
  CHECK(tool.beginReshape(), "a third time");
  const std::array<double, 4> at = middleOf(p.edge(mid));
  const double half = tool.width / 2;
  // (on the line, between its points: it moves with the finger, sideways)
  CHECK(tool.dragged(0, at[0], 0, at[1]), "the line taken");
  tool.dragged(1, at[0] + at[3] * 0.5, 0, at[1] - at[2] * 0.5);
  tool.dragged(2, at[0] + at[3] * 0.5, 0, at[1] - at[2] * 0.5);
  CHECK(std::abs(sideOf(tool.line, at[0], at[1]) + 0.5) < 0.06, "half a metre to the left in hand (%.2f)", sideOf(tool.line, at[0], at[1]));
  // (the left kerb, then let go a metre further out)
  const double kx = at[0] + at[3] * (half + 0.5), kz = at[1] - at[2] * (half + 0.5);
  CHECK(tool.dragged(0, kx, 0, kz), "the left kerb taken");
  tool.dragged(2, kx + at[3], 0, kz - at[2]);
  CHECK(std::abs(tool.width - (2 * half + 1)) < 0.06, "a metre wider (%.2f)", tool.width);
  tool.cancelReshape();
  CHECK(p.ed->session.cursor == 2, "cancelled: nothing");
  // undo: the width and the line together
  CHECK(p.ed->undo(), "undone");
  p.settle();
  CHECK(std::abs(p.edge(mid).width - w0) < 0.01, "as wide as it was");
  p.ed->undo();
  p.settle();
  const std::array<double, 4> m3 = middleOf(p.edge(mid));
  CHECK(std::hypot(m3[0] - m0[0], m3[1] - m0[1]) < 0.02, "where it was");
}

// --- along the road --------------------------------------------------------------------------------------------------

void along() {
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  const double len = p.edge(mid).len;
  // a road text
  CHECK(p.ed->addRoadFeature("text", len / 2, -1), "a road text");
  p.settle();
  CHECK(p.edge(mid).roadTexts.size() == 1 && std::get<0>(p.edge(mid).roadTexts[0]) == "BUS" && std::get<2>(p.edge(mid).roadTexts[0]) == 1, "BUS, read going a → b (on the right)");
  CHECK(p.ed->setRoadText(0, "schule!", 1), "its words");
  p.settle();
  CHECK(std::get<0>(p.edge(mid).roadTexts[0]) == "SCHULE", "in capitals, what can be painted (%s)", std::get<0>(p.edge(mid).roadTexts[0]).c_str());
  CHECK(p.ed->setRoadText(0, "SCHULE", -1) && (p.settle(), std::get<2>(p.edge(mid).roadTexts[0]) == -1), "turned round");
  CHECK(!p.ed->setRoadText(0, "!!", -1), "nothing paintable: nothing");
  CHECK(p.ed->moveRoadFeature("text", 0, len / 2 + 6), "moved");
  p.settle();
  CHECK(std::abs(std::get<1>(p.edge(mid).roadTexts[0]) - (len / 2 + 6)) < 0.02, "6 m on");
  // zigzags over a stretch
  CHECK(p.ed->addRoadFeature("zigzag", len / 2, 1), "zigzags");
  p.settle();
  CHECK(p.edge(mid).zigzagRuns.size() == 3 && p.edge(mid).zigzagRuns[2] == 1, "a stretch on the left");
  const double z0 = p.edge(mid).zigzagRuns[0], z1 = p.edge(mid).zigzagRuns[1];
  CHECK(p.ed->resizeRoadFeature("zigzag", 0, (z1 - z0) - 10), "10 m shorter");
  p.settle();
  CHECK(std::abs((p.edge(mid).zigzagRuns[1] - p.edge(mid).zigzagRuns[0]) - (z1 - z0 - 10)) < 0.03, "%.2f m long", p.edge(mid).zigzagRuns[1] - p.edge(mid).zigzagRuns[0]);
  // a driveway on the right: the kerb lowered there
  const double kh = p.edge(mid).kerbR;
  CHECK(kh > 0.1, "a raised kerb on the right (%.2f)", kh);
  const double s = len / 2 - 10;
  CHECK(p.ed->addRoadFeature("driveway", s, -1), "a driveway");
  p.settle();
  const Edge& e = p.edge(mid);
  CHECK(e.xr && e.xr->dw && e.xr->dw->size() == 2 && std::abs((*e.xr->dw)[1] - (*e.xr->dw)[0] - 4) < 0.02, "4 m on the right side");
  CHECK(!p.ed->addRoadFeature("driveway", s + 1, -1), "not over another one");
  CHECK(std::abs(drivewayFactor(e.xr.get(), kh, s) - KERB_HEIGHTS[KERB_LOWERED] / kh) < 1e-9 && drivewayFactor(e.xr.get(), kh, s + 10) == 1, "lowered there, raised elsewhere");
  {
    // the world's surface: just beyond the kerb, the driveway is lower than the pavement beside it
    PolySample at;
    samplePolyline(e.pl, s, at);
    const double off = -(e.width / 2 + 0.1);
    SurfaceHit h;
    const double x = at.x + at.tz * off, z = at.z - at.tx * off;
    CHECK(p.world().surfaceAt(x, z, at.y + 5, h) && h.zone == 1, "on the pavement");
    const double low = h.y - p.world().edgeY(e, s, x, z);
    samplePolyline(e.pl, s + 10, at);
    const double x2 = at.x + at.tz * off, z2 = at.z - at.tx * off;
    p.world().surfaceAt(x2, z2, at.y + 5, h);
    const double high = h.y - p.world().edgeY(e, s + 10, x2, z2);
    CHECK(low < 0.06 && high > kh - 0.01, "a car rolls up a lowered kerb (%.3f) where a raised one stands elsewhere (%.3f)", low, high);
  }
  {
    // the picture made anew: the kerb's top at the driveway is low
    RoadRegen* rr = p.ed->roadRegen();
    CHECK(rr && rr->made(), "made anew");
    double topIn = 0, topOut = 0;
    PolyProjection pr;
    if (rr && rr->made())
      for (const auto& t : rr->made()->tiles) {
        const gen::MeshAcc& m = t->ground;
        for (size_t i = 0; i * 3 + 2 < m.pos.size(); i++) {
          if (static_cast<int>(m.a8[i]) != GM_KERB) continue;
          projectOnPolyline(e.pl, m.pos[i * 3], m.pos[i * 3 + 2], pr);
          if (pr.off > 0 || pr.d2 > 400) continue;
          const double y = m.pos[i * 3 + 1] - p.world().edgeY(e, pr.s, m.pos[i * 3], m.pos[i * 3 + 2]);
          if (std::abs(pr.s - s) < 1.5) topIn = std::max(topIn, y);
          else if (std::abs(pr.s - (s + 10)) < 3) topOut = std::max(topOut, y);
        }
      }
    CHECK(topIn < 0.05 && topOut > kh - 0.02, "the kerb's top: %.3f at the driveway, %.3f beside it", topIn, topOut);
  }
  const std::vector<RoadFeature> fs = roadFeatures(p.edge(mid));
  int texts = 0, zigs = 0, drives = 0;
  for (const RoadFeature& f : fs) {
    texts += f.kind == "text";
    zigs += f.kind == "zigzag";
    drives += f.kind == "driveway";
  }
  CHECK(texts == 1 && zigs == 1 && drives == 1, "the strip lists them");
  CHECK(p.ed->resizeRoadFeature("driveway", 0, 6) && (p.settle(), std::abs((*p.edge(mid).xr->dw)[1] - (*p.edge(mid).xr->dw)[0] - 6) < 0.02), "6 m wide");
  CHECK(p.ed->removeRoadFeature("driveway", 0), "taken away");
  p.settle();
  CHECK(!p.edge(mid).xr || !p.edge(mid).xr->dw, "no driveway left: the member goes");
  CHECK(p.ed->removeRoadFeature("zigzag", 0), "the zigzags too");
  p.settle();
  CHECK(p.ed->removeRoadFeature("text", 0), "and the text");
  p.settle();
  CHECK(p.edge(mid).roadTexts.empty() && p.edge(mid).zigzagRuns.empty(), "nothing along it");
  // no driveway where there is no pavement
  CHECK(p.ed->set("sr", Json(0)), "no pavement on the right");
  p.settle();
  p.select(mid);
  CHECK(!p.ed->addRoadFeature("driveway", s, -1), "no driveway without a pavement");
}

// --- the junction ------------------------------------------------------------------------------------------------------

int armOf(const Node& n, int edge) {
  for (size_t i = 0; i < n.arms.size(); i++)
    if (n.arms[i]->edge->id == edge) return static_cast<int>(i);
  return -1;
}

void junction() {
  Place p;
  const int id = p.town.node(1, 1);
  const int road = p.street(1, 1, 2, 1);
  // (its line changed first: the junction is made whole again with every patch read – a cut set afterwards stays)
  const double cutMap = p.edge(road).a->id == id ? p.edge(road).cutA : p.edge(road).cutB;
  p.select(road);
  CHECK(p.ed->reshapeRoad(shiftedLine(p.edge(road).pl.pts, 0.5, 14, 14)), "its line moved a little");
  p.settle();
  CHECK(p.ed->selectJunction(id), "the junction");
  const Node& n = *p.world().nodes[id];
  const int arm = armOf(n, road);
  const Arm& a = *n.arms[static_cast<size_t>(arm)];
  const double cut0 = a.out ? a.edge->cutA : a.edge->cutB;
  CHECK(p.ed->setArmCut(arm, cut0 + 2), "its road ends 2 m further out");
  p.settle();
  {
    const Edge& e = p.edge(road);
    const double cut = e.a->id == id ? e.cutA : e.cutB;
    CHECK(std::abs(cut - (cut0 + 2)) < 0.02, "the world's cut (%.2f → %.2f)", cut0, cut);
  }
  CHECK(p.ed->selected && p.ed->selected->kind == "node", "the junction stays selected");
  CHECK(p.ed->setArmMouth(arm, true), "over a continuous pavement");
  p.settle();
  CHECK(p.edge(road).mouth == 1, "the road's mouth");
  CHECK(!p.ed->setArmMouth(arm, true), "the same again: nothing");
  CHECK(!p.ed->setArmCrossingWidth(arm, 6), "no crossing there: no width");
  CHECK(p.ed->setArmCrossing(arm, XING_ZEBRA), "a zebra over it");
  p.settle();
  CHECK(p.ed->setArmCrossingWidth(arm, 6), "6 m wide");
  p.settle();
  {
    const Node& n2 = *p.world().nodes[id];
    const Arm& a2 = *n2.arms[static_cast<size_t>(armOf(n2, road))];
    const int at = armCrossing(a2);
    CHECK(at >= 0 && std::abs(a2.edge->xings[static_cast<size_t>(at)].w - 6) < 0.01, "the crossing is 6 m wide");
  }
  while (p.ed->undo()) p.settle();
  CHECK(p.edge(road).mouth == 0 && std::abs((p.edge(road).a->id == id ? p.edge(road).cutA : p.edge(road).cutB) - cutMap) < 0.01, "undone: as the map has it");
}

// --- the screen ----------------------------------------------------------------------------------------------------

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

void screen() {
  Place p;
  JunctionUiHost h;
  h.editor = p.ed.get();
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  JunctionUi ui(h);
  const El into = dom::el("div");
  dom::body().append(into);
  const auto draw = [&] {
    p.settle();
    into.replaceChildren();
    if (!p.ed->selected) return;
    if (p.ed->selected->kind == "node") ui.inspector(into, *p.ed->selected);
    else ui.roadExtra(into, *p.ed->selected);
  };
  const int id = p.town.node(1, 1);
  p.ed->selectJunction(id);
  draw();
  into.querySelector(".ed-jn-tab-corners").click();
  draw();
  CHECK(into.querySelectorAll(".ed-jn-cut").size() == 4, "where each of four roads ends");
  const Node& n = *p.world().nodes[id];
  const Arm& a0 = *n.arms[0];
  const double c0 = a0.out ? a0.edge->cutA : a0.edge->cutB;
  const int e0 = a0.edge->id;
  into.querySelector(".ed-jn-cut[data-arm=\"0\"] .ed-more").click();
  draw();
  {
    const Edge& e = p.edge(e0);
    const double c = e.a->id == id ? e.cutA : e.cutB;
    CHECK(std::abs(c - (c0 + 0.5)) < 0.02, "half a metre further out (%.2f → %.2f)", c0, c);
  }
  into.querySelector(".ed-jn-tab-crossings").click();
  draw();
  CHECK(into.querySelectorAll(".ed-jn-arm .ed-jn-mouth.ed-choice").size() == 4 && into.querySelectorAll(".ed-jn-xingw").size() == 0, "a mouth each, no crossing yet");
  into.querySelector(".ed-jn-arm[data-arm=\"0\"] .ed-jn-xing2").click();
  draw();
  CHECK(into.querySelectorAll(".ed-jn-xingw").size() == 1, "a zebra: its width");
  into.querySelector(".ed-jn-xingw .ed-more").click();
  draw();
  {
    const Arm& a = *p.world().nodes[id]->arms[0];
    const int at = armCrossing(a);
    CHECK(at >= 0 && std::abs(a.edge->xings[static_cast<size_t>(at)].w - 4.5) < 0.01, "half a metre wider");
  }
  into.querySelector(".ed-jn-arm[data-arm=\"0\"] .ed-jn-mouth.ed-choice").click();
  draw();
  CHECK(p.edge(e0).mouth == 1 && into.querySelector(".ed-jn-arm[data-arm=\"0\"] .ed-jn-mouth.ed-choice.on"), "a continuous pavement – pressed");
  // along a road: text, zigzags, driveway
  const int road = p.street(1, 2, 2, 2);
  p.select(road);
  draw();
  for (const char* k : {"text", "zigzag", "driveway"}) CHECK(static_cast<bool>(into.querySelector(std::string(".ed-along-add-") + k)), "a button to add a %s", k);
  into.querySelector(".ed-along-add-text").click();
  draw();
  const El words = into.querySelector(".ed-along-words");
  CHECK(words && words.value() == "BUS", "its words in a field: %s", words ? words.value().c_str() : "(none)");
  if (words) {
    dom::native::type(words, "taxi");
    dom::native::dispatch(words, "change");
  }
  draw();
  CHECK(!p.edge(road).roadTexts.empty() && std::get<0>(p.edge(road).roadTexts[0]) == "TAXI", "typed: TAXI");
  const int dir = p.edge(road).roadTexts.empty() ? 0 : std::get<2>(p.edge(road).roadTexts[0]);
  if (El turn = into.querySelector(".ed-along-turn")) turn.click();
  draw();
  CHECK(!p.edge(road).roadTexts.empty() && dir != 0 && std::get<2>(p.edge(road).roadTexts[0]) == -dir, "turned round");
  into.querySelector(".ed-along-add-zigzag").click();
  draw();
  CHECK(into.querySelectorAll(".ed-along-len").size() == 1, "zigzags: a length");
  // a mark dragged along the bar (the bar 200 px wide: the road's length)
  const El bar = into.querySelector(".ed-along-line");
  dom::native::setRect(bar, {0, 0, 200, 14});
  const El mark = into.querySelector(".ed-along-mark.ed-along-zigzag");
  CHECK(static_cast<bool>(mark), "its mark");
  const double before = p.edge(road).zigzagRuns.empty() ? 0 : (p.edge(road).zigzagRuns[0] + p.edge(road).zigzagRuns[1]) / 2;
  if (mark) {
    dom::Event e;
    e.type = "pointerdown";
    e.clientX = 100;
    e.pointerId = 7;
    dom::native::dispatch(mark, e);
    // (a fresh event each time: a handler stops the one before from going further)
    e = dom::Event();
    e.type = "pointermove";
    e.clientX = 90;
    e.pointerId = 7;
    dom::native::dispatch(mark, e);
    e = dom::Event();
    e.type = "pointerup";
    e.clientX = 90;
    e.pointerId = 7;
    dom::native::dispatch(mark, e);
  }
  p.settle();
  const double after = p.edge(road).zigzagRuns.empty() ? 0 : (p.edge(road).zigzagRuns[0] + p.edge(road).zigzagRuns[1]) / 2;
  const double want = p.edge(road).len / 200 * 10;
  CHECK(std::abs((before - after) - want) < 1.1, "dragged back by %.1f m (%.1f wanted)", before - after, want);
  draw();
  into.remove();

  // the sheet's grip: dragged up, the sheet is higher
  const El page = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, page);
  dom::native::setRect(canvas, {0, 0, 390, 844});
  ShellHost sh;
  // (a phone held upright)
  sh.ui = page;
  sh.canvas = canvas;
  sh.camera = perspectiveCamera(50, 390.0 / 844, 0.5, 4000);
  sh.editor = p.ed.get();
  sh.lang = [] { return std::string("en"); };
  sh.heightAt = [](double, double) { return 100.0; };
  sh.inspectors["node"] = [&ui](const dom::El& to, const Thing& thing) { ui.inspector(to, thing); };
  Shell shell(std::move(sh));
  shell.open(1150, 100, 1100);
  p.ed->selectJunction(id);
  shell.refresh();
  CHECK(shell.inspector.hasClass("ed-low") && shell.inspector.querySelector(".ed-head .ed-sheet-grip"), "a junction's sheet begins low, with a grip");
  dom::native::setRect(shell.root, {0, 0, 390, 844});
  dom::native::setRect(shell.inspector, {8, 500, 374, 336});
  if (const El grip = shell.inspector.querySelector(".ed-sheet-grip")) {
    dom::Event e;
    e.type = "pointerdown";
    e.clientY = 505;
    e.pointerId = 3;
    dom::native::dispatch(grip, e);
    e = dom::Event();
    e.type = "pointermove";
    e.clientY = 405;
    e.pointerId = 3;
    dom::native::dispatch(grip, e);
    e = dom::Event();
    e.type = "pointerup";
    e.clientY = 405;
    e.pointerId = 3;
    dom::native::dispatch(grip, e);
  }
  // (436 px of 844)
  CHECK(shell.inspector.style("max-height") == "51.7%", "dragged up 100 px: %s", shell.inspector.style("max-height").c_str());
  shell.refresh();
  CHECK(shell.inspector.style("max-height") == "51.7%", "and stays so: %s", shell.inspector.style("max-height").c_str());
  shell.close();
  page.remove();
  canvas.remove();
}

// --- v24-fix3: the editor's panels leave the middle of a phone's screen free --------------------------------------

void folds() {
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  // (a) "New road": its choices folded into one button that says them; opened, they are there; a tap on the ground folds them
  RoadNetHost rh;
  rh.editor = p.ed.get();
  rh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  RoadNetTool tool(rh);
  const El bar = dom::el("div");
  const auto draw = [&] {
    bar.replaceChildren();
    tool.toolBar(bar);
  };
  tool.beginNew();
  draw();
  El opts = bar.querySelector(".ed-road-opts");
  CHECK(opts && wordsOf(opts) == "Street · Junction" && !bar.querySelector(".ed-road-kinds") && !bar.querySelector(".ed-road-crossing"), "folded: one button that says them (%s)", wordsOf(opts).c_str());
  if (opts) opts.click();
  draw();
  CHECK(tool.optsOpen && bar.querySelector(".ed-road-kinds") && bar.querySelector(".ed-road-crossing"), "opened: the kinds and the crossings");
  for (const El& b : bar.querySelectorAll(".ed-road-kinds .ed-choice"))
    if (wordsOf(b) == "Motorway") b.click();
  draw();
  CHECK(tool.kind == "motorway" && bar.querySelector(".ed-road-lanes"), "a motorway: its lanes to choose");
  CHECK(wordsOf(bar.querySelector(".ed-road-opts")) == "Motorway · 2 lanes each way · Bridge over", "what the button says: %s", wordsOf(bar.querySelector(".ed-road-opts")).c_str());
  tool.tapped(1000, 100, 1000);
  draw();
  CHECK(!tool.optsOpen && !bar.querySelector(".ed-road-kinds") && bar.querySelector(".ed-road-opts"), "the first place tapped: folded again");
  tool.cancelNew();

  // (b) "Rails, stops and lines": the sheet of what was chosen from it folds the panel away; closed, the panel is back
  const El page = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, page);
  dom::native::setRect(canvas, {0, 0, 390, 844});
  ShellHost sh;
  sh.ui = page;
  sh.canvas = canvas;
  sh.camera = perspectiveCamera(50, 390.0 / 844, 0.5, 4000);
  sh.editor = p.ed.get();
  sh.lang = [] { return std::string("en"); };
  sh.heightAt = [](double, double) { return 100.0; };
  sh.panels["transit"] = [](const El& into) { into.append(dom::el("h3", "ed-test-transit", "Rails")); };
  Shell shell(std::move(sh));
  shell.open(1150, 100, 1100);
  p.ed->select(std::nullopt);
  shell.openPanel("transit");
  CHECK(!shell.panel.hidden() && shell.panel.querySelector(".ed-test-transit"), "the panel open");
  p.select(mid);
  shell.refresh();
  CHECK(shell.panel.hidden() && !shell.inspector.hidden() && shell.openedPanel().empty(), "a thing chosen: its sheet, the panel folded away");
  p.ed->select(std::nullopt);
  shell.refresh();
  CHECK(!shell.panel.hidden() && shell.openedPanel() == "transit" && shell.panel.querySelector(".ed-test-transit"), "the sheet closed: the panel back");
  // (opened while a thing is selected: it stays – it was asked for over that sheet)
  p.select(mid);
  shell.refresh();
  shell.openPanel("transit");
  CHECK(!shell.panel.hidden() && shell.openedPanel() == "transit", "opened over a sheet: it stays");
  shell.closePanel();
  p.ed->select(std::nullopt);
  shell.refresh();
  CHECK(shell.panel.hidden(), "closed: not back again");
  shell.close();
  page.remove();
  canvas.remove();
}

void texts() {
  for (const char* key : {"ed.along.kind.text", "ed.along.kind.zigzag", "ed.along.kind.driveway", "ed.along.length", "ed.along.words", "ed.along.wordsHint", "ed.along.readAB", "ed.along.readBA", "ed.along.turnText",
                          "ed.along.drag", "ed.jn.cutsHint", "ed.jn.cut", "ed.jn.xingWidth", "ed.jn.mouth", "ed.jn.mouthHint", "ed.road.shiftLeft", "ed.road.shiftRight", "ed.road.widthNow", "ed.sheet.drag"})
    CHECK(text(key, "en") != key, "a text for %s", key);
  for (const std::string& name : sectionPresets()) CHECK(text("ed.sec.preset." + name, "en") != "ed.sec.preset." + name, "a name for the preset %s", name.c_str());
  CHECK(text("ed.jn.cut", "en", {{"road", std::string("Row 1")}}) == "Row 1 ends at", "with the road's name");
}

}  // namespace

int main() {
  model();
  texts();
  plat::localStorage().removeItem(SESSION_KEY);
  line();
  plat::localStorage().removeItem(SESSION_KEY);
  along();
  plat::localStorage().removeItem(SESSION_KEY);
  junction();
  plat::localStorage().removeItem(SESSION_KEY);
  screen();
  plat::localStorage().removeItem(SESSION_KEY);
  folds();
  plat::localStorage().removeItem(SESSION_KEY);
  if (failures) {
    std::printf("editor_road_leftovers_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_road_leftovers_test: ok");
  return 0;
}
