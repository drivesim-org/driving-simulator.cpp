// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The section strip (slice R2 of docs/EDITOR.md, 5.5 (a): editor/tools/section.h, ui/editor/section.h) – on the
 * test town, served in a piece of the map as the real one is:
 *
 *  - the model: a road's record as bands from left to right, and what a change of a band sets of the record (lanes
 *    keep their width when a band beside them comes or goes, the pavement keeps its width when a verge comes), the
 *    presets, the quick fixes, the median of a dual road's carriageway;
 *  - the applier: a member of a side ("xl.c") set and its `was` read as the same key;
 *  - the editor: a change for every road selected – one that runs the other way gets it turned round –, the world's
 *    road and its picture made anew at once (a cycle lane on the asphalt, a verge before the pavement), the
 *    junctions' corners in the same step, undo;
 *  - the screen: the strip at the top of the road's sheet, a band tapped, its width stepped, a band added and taken
 *    away, a preset, "No pavement here"; every text in English.
 *
 * (No "LINK" line: the editor needs every layer.)
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/js.h"

#include "editor/editor.h"
#include "editor/tools/road.h"
#include "editor/tools/roadregen.h"
#include "editor/tools/section.h"
#include "patch/apply.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "townplace.h"
#include "ui/editor/roadnet.h"
#include "ui/editor/section.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "world/tilefmt.h"
#include "world/xsection.h"
#include "worldgen/meshacc.h"

using namespace fs;
using namespace fs::ed;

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

std::string kinds(const std::vector<Band>& bands) {
  std::string out;
  for (const Band& b : bands) out += (out.empty() ? "" : " ") + b.kind + (b.side < 0 ? "<" : ">");
  return out;
}

/** a member: a change names a side's member by a flat dotted key ("xr.c"), a record has it nested */
double num(const Json& j, const char* key) {
  const Json* flat = j.isObject() ? j.object.find(key) : nullptr;
  return flat ? flat->asNum() : patch::memberAt(j, key).asNum();
}

/** a town street's record: 2 × 3 m lanes, pavements of 2.2 m, as roadRecord gives it */
Json street() {
  TownOptions o;
  o.pavement = 2.2;
  Town town = makeTown(o);
  return roadRecord(*town.world->edges[0]);
}

// --- the model ----------------------------------------------------------------------------------------------

void model() {
  const Json rec = street();
  const double w = num(rec, "w"), lw = num(rec, "lw"), sl = num(rec, "sl");
  CHECK(rec.at("xl").isObject() && rec.at("mg").isNumber() && rec.at("md").isNumber(), "the record has the sides: %s", rec.stringify().c_str());
  const Section s = sectionOf(rec);
  CHECK(sectionChange(rec, s).object.size() == 0, "a road's own section changes nothing: %s", sectionChange(rec, s).stringify().c_str());
  CHECK(kinds(bandsOf(s)) == "walk< kerb< lane< lane> kerb> walk>", "the bands: %s", kinds(bandsOf(s)).c_str());
  CHECK(std::abs(s.laneWidth() - lw) < 0.011 && std::abs(s.l.walk - sl) < 0.011 && std::abs(totalOf(s) - (w + 2 * sl)) < 0.02, "widths: lane %.2f, pavement %.2f, all %.2f", s.laneWidth(), s.l.walk, totalOf(s));

  // a cycle lane on the right: the carriageway wider, the lanes as they were
  Section c = s;
  CHECK(addBand(c, "cycle", 1) && !addBand(c, "cycle", 1), "a cycle lane on the right, once");
  Json ch = sectionChange(rec, c);
  CHECK(num(ch, "xr.c") == CYCLE_LANE && std::abs(num(ch, "w") - (w + 1.5)) < 0.011 && ch.at("lw").isNull() && ch.at("sr").isNull(), "cycle lane: %s", ch.stringify().c_str());
  CHECK(kinds(bandsOf(c)) == "walk< kerb< lane< lane> cycle> kerb> walk>", "it lies by the kerb: %s", kinds(bandsOf(c)).c_str());
  CHECK(setBandWidth(c, "cycle", 1, 2) && num(sectionChange(rec, c), "xr.cw") == 2 && std::abs(num(sectionChange(rec, c), "w") - (w + 2)) < 0.011, "two metres of it");
  CHECK(!setBandWidth(c, "cycle", -1, 2), "there is none on the left");
  CHECK(removeBand(c, "cycle", 1) && sectionChange(rec, c).object.size() == 0, "taken away: as it was (%s)", sectionChange(rec, c).stringify().c_str());

  // a verge on the left: between kerb and pavement, which keeps its width
  Section v = s;
  CHECK(addBand(v, "verge", -1), "a verge");
  ch = sectionChange(rec, v);
  CHECK(num(ch, "xl.v") == 1 && std::abs(num(ch, "sl") - (sl + 1)) < 0.011 && ch.at("w").isNull(), "verge: %s", ch.stringify().c_str());
  CHECK(kinds(bandsOf(v)).rfind("walk< verge< kerb<", 0) == 0, "outside in: %s", kinds(bandsOf(v)).c_str());
  CHECK(setBandOption(v, "verge", -1, "vt", 1) && num(sectionChange(rec, v), "xl.vt") == 1 && bandOption(v, "verge", -1, "vt") == 1, "trees in it");

  // parking: on the road first, then on the pavement – the carriageway and the side follow
  Section p = s;
  CHECK(addBand(p, "park", 1), "parking on the right");
  ch = sectionChange(rec, p);
  CHECK(num(ch, "xr.p") == PARK_LANE && std::abs(num(ch, "w") - (w + 2)) < 0.011, "on the road: %s", ch.stringify().c_str());
  CHECK(setBandOption(p, "park", 1, "p", PARK_ON_KERB), "onto the pavement");
  ch = sectionChange(rec, p);
  CHECK(ch.at("w").isNull() && std::abs(num(ch, "sr") - (sl + 2)) < 0.011, "beyond the kerb now: %s", ch.stringify().c_str());
  CHECK(setBandOption(p, "park", 1, "po", ORIENT_PERPENDICULAR) && std::abs(num(sectionChange(rec, p), "sr") - (sl + 5)) < 0.011, "side by side: five metres deep");

  // lanes: one more this way keeps their width; each lane wider
  Section l = s;
  CHECK(addBand(l, "lane", -1), "a second lane backwards");
  ch = sectionChange(rec, l);
  CHECK(num(ch, "lb") == 2 && std::abs(num(ch, "w") - (w + lw)) < 0.011 && ch.at("lw").isNull() && (ch.at("tb").isString() || rec.at("tb").asStr().empty()), "a lane more: %s", ch.stringify().c_str());
  CHECK(setBandWidth(l, "lane", 1, 3.5) && std::abs(num(sectionChange(rec, l), "w") - 10.5) < 0.011 && num(sectionChange(rec, l), "lw") == 3.5, "three lanes of 3.5 m");
  Section one = s;
  CHECK(removeBand(one, "lane", -1) && !removeBand(one, "lane", 1), "one way – and not none");
  ch = sectionChange(rec, one);
  CHECK(num(ch, "lb") == 0 && std::abs(num(ch, "w") - (w - lw)) < 0.011, "one way: %s", ch.stringify().c_str());
  CHECK(addBand(one, "lane", -1) && sectionChange(rec, one).object.size() == 0, "both ways again: as it was (%s)", sectionChange(rec, one).stringify().c_str());

  // the kerb, the hard strip
  Section k = s;
  CHECK(setBandOption(k, "kerb", 1, "k", KERB_LOWERED) && num(sectionChange(rec, k), "xr.k") == KERB_LOWERED, "a lowered kerb");
  CHECK(setBandOption(k, "kerb", 1, "k", KERB_RAISED) && sectionChange(rec, k).at("xr.k").isNull() && sectionChange(rec, k).object.size() == 0, "raised again: nothing said");
  CHECK(addBand(k, "strip", -1) && std::abs(num(sectionChange(rec, k), "w") - (w + 1)) < 0.011 && num(sectionChange(rec, k), "mg") == 0.5, "hard strips on both sides");

  // the quick fixes
  Section q = s;
  addBand(q, "verge", 1);
  CHECK(removeWalks(q, 1) && std::abs(q.r.walk) < 1e-9 && num(sectionChange(rec, q), "sr") == 0 && sectionChange(rec, q).at("xr.v").isNull(), "no pavement on the right (and no verge before it)");
  CHECK(!removeWalks(q, 1), "… there is none now");
  CHECK(removeWalks(q, 0) && num(sectionChange(rec, q), "sl") == 0, "none on either side");
  Section m = s;
  addBand(m, "cycle", -1);
  swapSides(m);
  CHECK(num(sectionChange(rec, m), "xr.c") == CYCLE_LANE && sectionChange(rec, m).at("xl.c").isNull(), "sides swapped");
  mirrorSide(m, 1);
  CHECK(num(sectionChange(rec, m), "xl.c") == CYCLE_LANE && num(sectionChange(rec, m), "xr.c") == CYCLE_LANE, "the right onto the left");
  const Section tr = turned(one);
  CHECK(tr.lf == 1 && tr.lb == 1 && turned(l).lf == 2 && turned(l).lb == 1, "turned round: the lanes swap");

  // presets
  Section r = presetSection("rural", s);
  ch = sectionChange(rec, r);
  CHECK(num(ch, "sl") == 0 && num(ch, "sr") == 0 && num(ch, "mg") == 0.25 && num(ch, "w") == 6.5 && num(ch, "lw") == 3, "rural: %s", ch.stringify().c_str());
  CHECK(num(presetFlags("rural"), "f&128") == 1, "with edge lines");
  r = presetSection("twoEach", s);
  CHECK(r.lf == 2 && r.lb == 2 && std::abs(carriagewayOf(r) - 13) < 1e-9 && r.l.walk == 2.5, "two lanes each way");
  r = presetSection("oneWay", one);
  CHECK(r.lf == 1 && r.lb == 0 && r.r.x.at("p").asNum() == PARK_LANE && r.l.x.at("p").isNull(), "one way as the road was, the cars on its right");
  for (const std::string& name : sectionPresets()) CHECK(sectionChange(rec, presetSection(name, s)).object.size() > 0 || name == "town", "preset %s changes something", name.c_str());

  // a carriageway of a dual road: the median on the side of the other
  Json dual = rec;
  dual.set("lb", Json(0));
  dual.set("md", Json(MEDIAN_GRASS));
  dual.set("sl", Json(0));
  const Section d = sectionOf(dual);
  CHECK(kinds(bandsOf(d)).rfind("median<", 0) == 0, "the median on the left: %s", kinds(bandsOf(d)).c_str());
  Section d2 = d;
  CHECK(setBandOption(d2, "median", -1, "md", MEDIAN_TREES) && num(sectionChange(dual, d2), "md") == (MEDIAN_GRASS | MEDIAN_TREES), "trees in it");
  Section d3 = d;
  CHECK(!setBandOption(d3, "median", -1, "md", MEDIAN_GRASS), "the last thing in it stays");
}

// --- the applier: "xl.c" and its `was` ------------------------------------------------------------------------

void applier() {
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  SectionStrip strip(RoadNetHost{p.ed.get(), nullptr, nullptr, nullptr});
  CHECK(strip.change([](Section& s) { return addBand(s, "cycle", 1); }), "a cycle lane by the strip");
  p.settle();
  const Step& step = p.ed->session.steps.back();
  CHECK(step.ops.size() >= 1 && step.ops[0].v.at("xr.c").number == CYCLE_LANE && step.ops[0].was.object.find("xr.c") && step.ops[0].was.at("xr.c").isNull(), "the operation: %s / %s",
        step.ops[0].v.stringify().c_str(), step.ops[0].was.stringify().c_str());
  CHECK(p.set->count(patch::OpState::Conflict) == 0, "applied without a conflict");
  CHECK(strip.change([](Section& s) { return setBandWidth(s, "cycle", 1, 2); }), "two metres");
  p.settle();
  CHECK(p.set->count(patch::OpState::Conflict) == 0, "its width too: `was` 1.5 is what the road had (%d conflicts)", p.set->count(patch::OpState::Conflict));
}

// --- the editor: the roads selected, the world, the picture, undo ------------------------------------------------

std::array<double, 2> reachOf(const gen::TileSet& made, const Edge& e, int mat) {
  std::array<double, 2> out = {0, 0};
  PolyProjection at;
  for (const auto& t : made.tiles) {
    const gen::MeshAcc& m = t->ground;
    for (size_t i = 0; i * 3 + 2 < m.pos.size(); i++) {
      if (static_cast<int>(m.a8[i]) != mat) continue;
      projectOnPolyline(e.pl, m.pos[i * 3], m.pos[i * 3 + 2], at);
      if (at.s < e.cutA + 2 || at.s > e.len - e.cutB - 2 || at.d2 > 400) continue;
      if (at.off > 0) out[0] = std::max(out[0], at.off);
      else out[1] = std::max(out[1], -at.off);
    }
  }
  return out;
}

void editor() {
  // (the last street of the second row runs the other way: b → a is west to east)
  int turnedRoad = -1;
  Place p([&](Town& town) {
    turnedRoad = town.street(2, 1, 3, 1);
    EdgeJson& e = town.json.edges[static_cast<size_t>(turnedRoad)];
    std::swap(e.a, e.b);
    std::vector<double> back;
    for (size_t k = e.p.size(); k >= 3; k -= 3) back.insert(back.end(), {e.p[k - 3], e.p[k - 2], e.p[k - 1]});
    e.p = back;
  });
  const int a = p.street(0, 1, 1, 1), mid = p.street(1, 1, 2, 1);
  p.select(mid);
  CHECK(p.ed->selectConnected(true) == 2 && p.ed->selectedCount() == 3, "the whole street");
  SectionStrip strip(RoadNetHost{p.ed.get(), nullptr, nullptr, nullptr});
  const double w = p.edge(mid).width, lw = p.edge(mid).laneW;
  CHECK(strip.change([](Section& s) { return addBand(s, "cycle", 1); }), "a cycle lane on the right of all three");
  p.settle();
  CHECK(p.ed->session.cursor == 1, "one step");
  for (int id : {a, mid}) CHECK(p.edge(id).xr && p.edge(id).xr->c == CYCLE_LANE && !p.edge(id).xl && std::abs(p.edge(id).width - (w + 1.5)) < 0.011, "road %d: on its right", id);
  const Edge& t = p.edge(turnedRoad);
  CHECK(t.xl && t.xl->c == CYCLE_LANE && !(t.xr && t.xr->c), "the road that runs the other way: on its left");
  CHECK(std::abs(p.edge(mid).marginR - 1.5) < 0.011 && std::abs(p.edge(mid).laneW - lw) < 0.011, "the lanes keep clear of it, as wide as they were (%.2f, %.2f)", p.edge(mid).laneW, lw);
  RoadRegen* rr = p.ed->roadRegen();
  CHECK(rr && rr->made(), "the picture was made anew");
  if (rr && rr->made()) {
    const std::array<double, 2> asphalt = reachOf(*rr->made(), p.edge(mid), GM_ASPHALT), sett = reachOf(*rr->made(), p.edge(mid), GM_SETT);
    CHECK(std::abs(std::max(asphalt[1], sett[1]) - (w + 1.5) / 2) < 0.05, "the carriageway reaches %.2f m on the right", std::max(asphalt[1], sett[1]));
  }
  // one road alone: a verge on the left
  p.select(mid);
  const double sl = p.edge(mid).swL;
  CHECK(strip.change([](Section& s) { return addBand(s, "verge", -1); }), "a verge");
  p.settle();
  CHECK(p.edge(mid).xl && p.edge(mid).xl->v && *p.edge(mid).xl->v == 1 && std::abs(p.edge(mid).swL - (sl + 1)) < 0.011, "the side one metre wider, the pavement as it was");
  if (rr && rr->made()) CHECK(reachOf(*rr->made(), p.edge(mid), GM_VERGE)[0] > p.edge(mid).width / 2 + 0.5, "grass between kerb and pavement");
  // a preset, and "no pavement here"
  CHECK(strip.change(
            [](Section& s) {
              s = presetSection("twoEach", s);
              return true;
            },
            presetFlags("twoEach")),
        "two lanes each way");
  p.settle();
  CHECK(p.edge(mid).lanesF == 2 && p.edge(mid).lanesB == 2 && std::abs(p.edge(mid).width - 13) < 0.011 && (p.edge(mid).flags & EF_MARKED) != 0, "13 m and marked");
  CHECK(strip.change([](Section& s) { return removeWalks(s, 0); }), "no pavements");
  p.settle();
  CHECK(p.edge(mid).swL == 0 && p.edge(mid).swR == 0, "none");
  // copied onto the street
  strip.copied = sectionOf(p.ed->selected->record);
  strip.copiedDx = p.ed->selected->record.at("_dx").number;
  strip.copiedDz = p.ed->selected->record.at("_dz").number;
  p.ed->selectConnected(true);
  CHECK(strip.paste(), "pasted on the whole street");
  p.settle();
  CHECK(p.edge(a).lanesF == 2 && p.edge(a).swL == 0 && p.edge(turnedRoad).lanesB == 2 && p.edge(turnedRoad).swR == 0, "the street is alike");
  // undone: as the map has it
  while (p.ed->undo()) p.settle();
  p.settle();
  CHECK(!p.edge(mid).xl && !p.edge(mid).xr && std::abs(p.edge(mid).width - w) < 1e-9 && std::abs(p.edge(mid).swL - sl) < 1e-9 && p.edge(mid).lanesF == 1, "undone: as it was");
  CHECK(!p.edge(turnedRoad).xl, "… the one that runs the other way too");
}

// --- the screen ------------------------------------------------------------------------------------------------

void screen() {
  Place p;
  const dom::El ui = dom::el("div");
  const dom::El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 450});
  RoadNetHost rh;
  rh.editor = p.ed.get();
  rh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  std::shared_ptr<Shell> shellPtr;
  rh.redraw = [&] {
    if (shellPtr) shellPtr->refresh();
  };
  RoadNetTool roads(rh);
  ShellHost h;
  h.ui = ui;
  h.canvas = canvas;
  const std::shared_ptr<Camera> camera = perspectiveCamera(50, 16.0 / 9, 0.5, 4000);
  h.camera = camera;
  h.editor = p.ed.get();
  h.lang = [] { return std::string("en"); };
  h.heightAt = [](double, double) { return 100.0; };
  h.inspectorExtra = [&](const dom::El& into, const Thing& thing) { roads.inspector(into, thing); };
  shellPtr = std::make_shared<Shell>(std::move(h));
  Shell& shell = *shellPtr;
  p.ed->onChange = [&] { shell.refresh(); };
  shell.open(1150, 100, 1100);
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  shell.refresh();
  const auto q = [&](const std::string& sel) { return shell.inspector.querySelector(sel); };
  CHECK(static_cast<bool>(q(".ed-section")), "the strip is there");
  {
    const std::vector<dom::El> kids = shell.inspector.children();
    CHECK(kids.size() > 2 && kids[0].hasClass("ed-head") && kids[1].hasClass("ed-sec-wrap"), "at the top, under the head");
  }
  CHECK(shell.inspector.querySelectorAll(".ed-sec-band").size() == 6 && shell.inspector.querySelectorAll(".ed-sec-lane").size() == 2, "six bands, two of them lanes");
  {
    // (the test town's street: its carriageway and both pavements)
    const Edge& e = p.edge(mid);
    const auto m = [](double v) { return jsNumberText(std::round(v * 100) / 100); };
    const std::string want = "Carriageway " + m(e.width) + " m · in all " + m(e.width + e.swL + e.swR) + " m";
    CHECK(q(".ed-sec-size").textContent() == want, "its size: %s (%s)", q(".ed-sec-size").textContent().c_str(), want.c_str());
  }
  // a pavement tapped: its width, one step wider
  shell.inspector.querySelectorAll(".ed-sec-walk")[1].click();
  CHECK(static_cast<bool>(q(".ed-sec-detail")) && q(".ed-sec-detail strong").textContent() == "Pavement on the right", "the band's sheet: %s", q(".ed-sec-detail strong").textContent().c_str());
  q(".ed-sec-detail .ed-sec-width").querySelectorAll(".ed-step")[1].click();
  p.settle();
  CHECK(std::abs(p.edge(mid).swR - 2.45) < 0.011 && std::abs(p.edge(mid).swL - 2.2) < 0.011, "a quarter of a metre wider on the right (%.2f)", p.edge(mid).swR);
  CHECK(q(".ed-sec-detail .ed-sec-width output").textContent() == "2.45 m", "and says so: %s", q(".ed-sec-detail .ed-sec-width output").textContent().c_str());
  // a cycle lane added on the left
  q(".ed-sec-addL").click();
  CHECK(static_cast<bool>(q(".ed-sec-addlist")), "what can be added on the left");
  q(".ed-sec-add-cycle").click();
  p.settle();
  CHECK(p.edge(mid).xl && p.edge(mid).xl->c == CYCLE_LANE && shell.inspector.querySelectorAll(".ed-sec-cycle").size() == 1, "a cycle lane on the left, shown");
  CHECK(q(".ed-sec-cycle").hasClass("on") && static_cast<bool>(q(".ed-sec-detail")), "and selected");
  q(".ed-sec-detail .ed-sec-opt").querySelectorAll(".ed-choice")[1].click();
  p.settle();
  CHECK(p.edge(mid).xl && p.edge(mid).xl->cr && *p.edge(mid).xl->cr == 1, "red");
  q(".ed-sec-remove").click();
  p.settle();
  CHECK(p.edge(mid).xl && !p.edge(mid).xl->c && !q(".ed-sec-detail"), "taken away again");
  // the kerb lowered
  shell.inspector.querySelectorAll(".ed-sec-kerb")[0].click();
  q(".ed-sec-detail .ed-sec-opt").querySelectorAll(".ed-choice")[1].click();
  p.settle();
  CHECK(p.edge(mid).xl && p.edge(mid).xl->k && *p.edge(mid).xl->k == KERB_LOWERED, "a lowered kerb");
  // a preset
  q(".ed-sec-presets").click();
  q(".ed-sec-preset-cycle").click();
  p.settle();
  CHECK(p.edge(mid).xl && p.edge(mid).xl->c == CYCLE_LANE && p.edge(mid).xr && p.edge(mid).xr->c == CYCLE_LANE && std::abs(p.edge(mid).swL - 2.5) < 0.011, "the main road with cycle lanes");
  // no pavement here: both
  q(".ed-sec-nowalk").querySelectorAll(".ed-choice")[2].click();
  p.settle();
  CHECK(p.edge(mid).swL == 0 && p.edge(mid).swR == 0 && shell.inspector.querySelectorAll(".ed-sec-walk").size() == 0, "no pavements");
  const size_t steps = p.ed->session.cursor;
  q(".ed-sec-swap").click();
  p.settle();
  CHECK(p.ed->session.cursor == steps, "swapped what is the same on both sides: nothing to do");
  shell.close();
  ui.remove();
  canvas.remove();
}

void texts() {
  for (const char* key :
       {"ed.sec.title", "ed.sec.size", "ed.sec.hint", "ed.sec.addLeft", "ed.sec.addRight", "ed.sec.onLeft", "ed.sec.onRight", "ed.sec.bothSides", "ed.sec.width", "ed.sec.laneWidth", "ed.sec.addLane", "ed.sec.remove", "ed.sec.kerb.raised",
        "ed.sec.kerb.lowered", "ed.sec.kerb.flush", "ed.sec.park.where", "ed.sec.park.lane", "ed.sec.park.half", "ed.sec.park.kerb", "ed.sec.park.how", "ed.sec.park.parallel", "ed.sec.park.diagonal", "ed.sec.park.perpendicular",
        "ed.sec.marking", "ed.sec.cycle.advisory", "ed.sec.cycle.red", "ed.sec.surface", "ed.sec.track.stones", "ed.sec.verge.paved", "ed.sec.verge.trees", "ed.sec.median.holds", "ed.sec.median.grass", "ed.sec.median.paved",
        "ed.sec.median.hedge", "ed.sec.presets", "ed.sec.noWalk", "ed.sec.left", "ed.sec.right", "ed.sec.both", "ed.sec.walks", "ed.sec.swap", "ed.sec.mirrorL", "ed.sec.mirrorR", "ed.sec.copy", "ed.sec.paste"})
    CHECK(text(key, "en") != key, "a text for %s", key);
  for (const char* kind : {"lane", "strip", "cycle", "park", "kerb", "verge", "track", "walk", "median"}) CHECK(text(std::string("ed.sec.band.") + kind, "en") != std::string("ed.sec.band.") + kind, "a name for %s", kind);
  for (const std::string& name : sectionPresets()) CHECK(text("ed.sec.preset." + name, "en") != "ed.sec.preset." + name, "a name for the preset %s", name.c_str());
}

}  // namespace

int main() {
  model();
  texts();
  plat::localStorage().removeItem(SESSION_KEY);
  applier();
  plat::localStorage().removeItem(SESSION_KEY);
  editor();
  plat::localStorage().removeItem(SESSION_KEY);
  screen();
  plat::localStorage().removeItem(SESSION_KEY);
  if (failures) {
    std::printf("road_section_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("road_section_test: ok");
  return 0;
}
