// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/section.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <tuple>

#include "core/geom.h"
#include "core/js.h"
#include "editor/tools/turns.h"
#include "patch/format.h"
#include "ui/editor/icons.h"
#include "world/xsection.h"

namespace fs::ed {

namespace {

using dom::el;

/** a width as the strip writes it: metres with up to two decimals */
std::string metresText(double v) { return jsNumberText(std::round(v * 100) / 100); }

const double STEP = 0.25;

/** does the road of this record run the other way than (dx, dz)? */
bool against(const Json& record, double dx, double dz) {
  const Json& x = record.at("_dx");
  const Json& z = record.at("_dz");
  return x.isNumber() && z.isNumber() && x.number * dx + z.number * dz < 0;
}

/** the choices of a band: key, value, text */
struct Choice {
  const char* key;
  int value;
  const char* text;
};

}  // namespace

std::string SectionStrip::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void SectionStrip::again() {
  if (host.redraw) host.redraw();
}

bool SectionStrip::change(const std::function<bool(Section&)>& edit, const Json& flags) {
  Editor& ed = *host.editor;
  if (!ed.selected || ed.selected->kind != "edge") return false;
  const double dx = ed.selected->record.at("_dx").isNumber() ? ed.selected->record.at("_dx").number : 1;
  const double dz = ed.selected->record.at("_dz").isNumber() ? ed.selected->record.at("_dz").number : 0;
  // (2.3: a stretch of the one road selected – cut there under the hood, the part between changed)
  if (stretch && ed.others.empty()) {
    const bool done = ed.changeStretch(from, to, [&](const Thing& road) {
      Section s = sectionOf(road.record);
      if (!edit(s)) return Json::makeObject();
      Json c = sectionChange(road.record, s);
      if (flags.isObject())
        for (const auto& m : flags.object)
          if (!patch::sameValue(patch::memberAt(road.record, m.first), m.second)) c.set(m.first, m.second);
      return c;
    });
    if (done) stretch = false;
    return done;
  }
  return ed.changeRoads([&](const Thing& road) {
    // (a road that runs the other way: changed as it is seen from the one shown)
    const bool turn = against(road.record, dx, dz);
    Section s = sectionOf(road.record);
    if (turn) s = turned(s);
    if (!edit(s)) return Json::makeObject();
    Json c = sectionChange(road.record, turn ? turned(s) : s);
    if (flags.isObject())
      for (const auto& m : flags.object)
        if (!patch::sameValue(patch::memberAt(road.record, m.first), m.second)) c.set(m.first, m.second);
    return c;
  });
}

bool SectionStrip::paste() {
  Editor& ed = *host.editor;
  if (!copied) return false;
  const Section from = *copied;
  const double dx = copiedDx, dz = copiedDz;
  return ed.changeRoads([&](const Thing& road) { return sectionChange(road.record, against(road.record, dx, dz) ? turned(from) : from); });
}

void SectionStrip::draw(const dom::El& into, const Thing& thing) {
  if (thing.kind != "edge" || !thing.editable()) return;
  if (road != thing.ref.n) {
    road = thing.ref.n;
    passingNote.clear();
    band.clear();
    adding = 0;
    presets = false;
    // (2.3: a new road – the whole of it; a stretch would begin round where it was tapped)
    stretch = false;
    from = to = 0;
    if (const World* w = host.editor->world().world)
      if (const Edge* e = thing.ref.n >= 0 ? w->edges[thing.ref.n] : nullptr) {
        PolyProjection at;
        projectOnPolyline(e->pl, thing.x, thing.z, at);
        from = std::round(std::max(0.0, at.s - 20));
        to = std::round(std::min(e->len, at.s + 20));
      }
  }
  const Section s = sectionOf(thing.record);
  const std::vector<Band> bands = bandsOf(s);
  const dom::El box = el("div", "ed-section");
  const dom::El head = el("div", "ed-sec-head");
  head.append(el("strong", "", t("ed.sec.title")), el("span", "ed-muted ed-sec-size", t("ed.sec.size", {{"w", metresText(carriagewayOf(s))}, {"t", metresText(totalOf(s))}})));
  box.append(head);
  // the bands, left to right; "+" at either end
  const dom::El strip = el("div", "ed-sec-bands");
  strip.append(iconButton(std::string("ed-sec-add ed-sec-addL") + (adding < 0 ? " on" : ""), "add", "", t("ed.sec.addLeft"), [this] {
    adding = adding < 0 ? 0 : -1;
    again();
  }));
  for (const Band& b : bands) {
    const bool on = b.kind == band && b.side == side && (b.kind != "lane" || b.lane == lane);
    // (2.4, lane u: a bus lane – the lane next to the kerb of a direction with two lanes or more)
    const bool busLane = b.kind == "lane" && b.lane == (b.side < 0 ? s.lb : s.lf) - 1 && (b.side < 0 ? s.lb : s.lf) >= 2 && (s.bl & (b.side < 0 ? BL_BACKWARD : BL_FORWARD)) != 0;
    const dom::El btn = el("button", std::string("ed-btn ed-sec-band ed-sec-") + b.kind + (busLane ? " ed-sec-bus" : "") + (on ? " on" : ""));
    btn.type("button");
    // (as wide as it is – a finger's width at least; the kerb a finger's width)
    btn.style("flex", jsNumberText(std::round(b.w * 10)) + " 1 44px");
    const std::string name = busLane ? t("ed.sec.band.bus") : t("ed.sec.band." + b.kind);
    btn.title(name);
    btn.setAttribute("aria-label", name);
    if (b.kind == "lane") btn.append(icon(b.side < 0 ? "down" : "up"));
    if (busLane) btn.append(el("span", "ed-sec-bustag", "BUS"));
    if (b.w > 0) btn.append(el("span", "ed-sec-w", metresText(b.w)));
    const std::string kind = b.kind;
    const int sd = b.side, ln = b.lane;
    btn.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
    btn.onclick([this, kind, sd, ln](dom::Event& e) {
      e.stopPropagation();
      const bool same = band == kind && side == sd && (kind != "lane" || lane == ln);
      band = same ? std::string() : kind;
      side = sd;
      lane = ln;
      adding = 0;
      again();
    });
    // (2.3: its outer boundary dragged – beside the stepper; the lanes: the one next to the kerb, for all of them)
    if (b.kind != "lane" || b.lane == (b.side < 0 ? s.lb : s.lf) - 1) grip(btn, b);
    strip.append(btn);
  }
  strip.append(iconButton(std::string("ed-sec-add ed-sec-addR") + (adding > 0 ? " on" : ""), "add", "", t("ed.sec.addRight"), [this] {
    adding = adding > 0 ? 0 : 1;
    again();
  }));
  box.append(strip);
  box.append(el("small", "ed-muted ed-sec-hint", t("ed.sec.hint")));
  // (2.3) "Applies to": the whole road, or a stretch of it
  if (host.editor->others.empty()) drawStretch(box, thing);
  // what can be added on a side
  if (adding != 0) {
    const dom::El list = el("div", "ed-choices ed-sec-addlist");
    list.append(el("label", "", t(adding < 0 ? "ed.sec.addLeft" : "ed.sec.addRight")));
    const int sd = adding;
    for (const std::string& kind : addable(s, sd))
      list.append(iconButton("ed-choice ed-sec-add-" + kind, "add", t("ed.sec.band." + kind), "", [this, kind, sd] {
        adding = 0;
        if (change([&](Section& x) { return addBand(x, kind, sd); })) {
          band = kind;
          side = sd;
          lane = 0;
        }
        again();
      }));
    box.append(list);
  }
  // the band selected
  bool still = false;
  for (const Band& b : bands) still = still || (b.kind == band && b.side == side && (b.kind != "lane" || b.lane == lane));
  if (!still) band.clear();
  if (!band.empty()) drawBand(box, s, thing);
  // presets
  const dom::El acts = el("div", "ed-actions ed-sec-acts");
  acts.append(iconButton(std::string("ed-wide ed-sec-presets") + (presets ? " on" : ""), "section", t("ed.sec.presets"), "", [this] {
    presets = !presets;
    again();
  }));
  box.append(acts);
  if (presets) {
    const dom::El list = el("div", "ed-choices ed-sec-presetlist");
    for (const std::string& name : sectionPresets())
      list.append(iconButton("ed-choice ed-sec-preset-" + name, "", t("ed.sec.preset." + name), "", [this, name] {
        presets = false;
        band.clear();
        passingNote.clear();
        // (2.5.0, lane z: 2+1 – the road cut into stretches, the passing lane changing sides; on a stretch of one
        //  already, the passing lane goes over to the other side)
        if (name == "twoPlusOne") {
          Editor& ed = *host.editor;
          if (ed.selected && patch::memberAt(ed.selected->record, "f&8192").asNum() == 1 && ed.others.empty()) {
            change([](Section& x) {
              std::swap(x.lf, x.lb);
              return true;
            });
          } else if (!ed.makeTwoPlusOne(true)) {
            passingNote = t("ed.sec.passingNo", {{"m", jsNumberText(2 * PASSING_MIN)}});
          }
          again();
          return;
        }
        // (what is so already makes no operation: the step is empty)
        change(
            [&](Section& x) {
              x = presetSection(name, x);
              return true;
            },
            presetFlags(name));
        again();
      }));
    box.append(list);
  }
  if (!passingNote.empty()) box.append(el("p", "ed-muted ed-sec-passingNo", passingNote));
  // quick fixes
  {
    const dom::El row = el("div", "ed-row ed-sec-nowalk");
    row.append(el("label", "", t("ed.sec.noWalk")));
    const dom::El set = el("div", "ed-choices");
    for (const auto& [sd, key] : {std::pair<int, const char*>{-1, "ed.sec.left"}, {1, "ed.sec.right"}, {0, "ed.sec.both"}}) {
      const int which = sd;
      set.append(iconButton("ed-choice", "", t(key), "", [this, which] {
        change([&](Section& x) { return removeWalks(x, which); });
        again();
      }));
    }
    row.append(set);
    box.append(row);
  }
  if (s.l.walk > 0.3 || s.r.walk > 0.3) {
    // the pavements of both sides at once (the wider one is what a step starts from)
    const double now = std::max(s.l.walk, s.r.walk);
    const dom::El row = el("div", "ed-row ed-sec-walks");
    row.append(el("label", "", t("ed.sec.walks")));
    const dom::El ctl = el("div", "ed-ctl");
    const auto put = [this](double to) {
      change([&](Section& x) {
        bool any = false;
        for (int sd : {-1, 1})
          if (x.side(sd).walk > 0.3) any = setBandWidth(x, "walk", sd, to) || any;
        return any;
      });
      again();
    };
    ctl.append(iconButton("ed-step", "", "−", "", [put, now] { put(now - STEP); }), el("output", "", metresText(now) + " m"), iconButton("ed-step", "", "+", "", [put, now] { put(now + STEP); }));
    row.append(ctl);
    box.append(row);
  }
  // (2.3) "Pavement only up to the junction" – at its start, at its end (where it meets roads)
  if ((s.l.walk > 0.3 || s.r.walk > 0.3) && host.editor->others.empty()) {
    const World* w = host.editor->world().world;
    const Edge* e = w && thing.ref.n >= 0 ? w->edges[thing.ref.n] : nullptr;
    const dom::El row = el("div", "ed-row ed-sec-trim");
    row.append(el("label", "", t("ed.sec.trim")));
    const dom::El set = el("div", "ed-choices");
    for (const bool atB : {false, true}) {
      const Node* n = e ? (atB ? e->b : e->a) : nullptr;
      if (!n || n->stub || n->arms.size() < 3) continue;
      set.append(iconButton(std::string("ed-choice ed-sec-trim") + (atB ? "B" : "A"), "junction", t(atB ? "ed.sec.atEnd" : "ed.sec.atStart"), "", [this, atB] {
        band.clear();
        host.editor->trimWalksAt(atB);
        again();
      }));
    }
    row.append(set);
    if (set.querySelector(".ed-choice")) box.append(row);
  }
  const dom::El fix = el("div", "ed-actions ed-sec-fixes");
  fix.append(iconButton("ed-wide ed-sec-swap", "swap", t("ed.sec.swap"), "", [this] {
    band.clear();
    change([](Section& x) {
      swapSides(x);
      return true;
    });
    again();
  }));
  for (const auto& [from, key] : {std::pair<int, const char*>{-1, "ed.sec.mirrorL"}, {1, "ed.sec.mirrorR"}}) {
    const int sd = from;
    fix.append(iconButton(std::string("ed-wide ed-sec-mirror") + (sd < 0 ? "L" : "R"), "mirror", t(key), "", [this, sd] {
      change([sd](Section& x) {
        mirrorSide(x, sd);
        return true;
      });
      again();
    }));
  }
  fix.append(iconButton("ed-wide ed-sec-copy", "copy", t("ed.sec.copy"), "", [this, s, thing] {
    copied = s;
    copiedDx = thing.record.at("_dx").isNumber() ? thing.record.at("_dx").number : 1;
    copiedDz = thing.record.at("_dz").isNumber() ? thing.record.at("_dz").number : 0;
    again();
  }));
  if (copied)
    fix.append(iconButton("ed-wide ed-sec-paste", "paste", t("ed.sec.paste"), "", [this] {
      band.clear();
      paste();
      again();
    }));
  box.append(fix);
  into.append(box);
}

void SectionStrip::drawBand(const dom::El& into, const Section& s, const Thing& thing) {
  const dom::El box = el("div", "ed-sec-detail");
  const std::string what = t("ed.sec.band." + band);
  box.append(el("strong", "", band == "strip" ? t("ed.sec.bothSides", {{"what", what}}) : t(side < 0 ? "ed.sec.onLeft" : "ed.sec.onRight", {{"what", what}})));
  const std::string kind = band;
  const int sd = side;
  // its width
  double width = 0;
  for (const Band& b : bandsOf(s))
    if (b.kind == kind && b.side == sd) width = b.w;
  if (kind != "kerb" && kind != "median") {
    const dom::El row = el("div", "ed-row ed-sec-width");
    row.append(el("label", "", t(kind == "lane" ? "ed.sec.laneWidth" : "ed.sec.width")));
    const dom::El ctl = el("div", "ed-ctl");
    const auto put = [this, kind, sd](double to) {
      change([&](Section& x) { return setBandWidth(x, kind, sd, to); });
      again();
    };
    ctl.append(iconButton("ed-step", "", "−", "", [put, width] { put(width - STEP); }), el("output", "", metresText(width) + " m"), iconButton("ed-step", "", "+", "", [put, width] { put(width + STEP); }));
    row.append(ctl);
    box.append(row);
  }
  // its choices
  const auto choices = [&](const char* label, std::initializer_list<Choice> list, bool bits) {
    const dom::El row = el("div", "ed-row ed-sec-opt");
    row.append(el("label", "", t(label)));
    const dom::El set = el("div", "ed-choices");
    for (const Choice& c : list) {
      const int now = bandOption(s, kind, sd, c.key);
      const bool on = bits ? (now & c.value) != 0 : now == c.value;
      const std::string key = c.key;
      // (a tick: switched – the median's bit by its value, the others on or off; a choice: that one)
      const int to = !bits ? c.value : key == "md" ? c.value : on ? 0 : 1;
      set.append(iconButton(std::string("ed-choice") + (on ? " on" : ""), bits ? (on ? "tickOn" : "tickOff") : "", t(c.text), "", [this, kind, sd, key, to] {
        change([&](Section& x) { return setBandOption(x, kind, sd, key, to); });
        again();
      }));
    }
    row.append(set);
    box.append(row);
  };
  if (kind == "kerb") choices("ed.sec.band.kerb", {{"k", KERB_RAISED, "ed.sec.kerb.raised"}, {"k", KERB_LOWERED, "ed.sec.kerb.lowered"}, {"k", KERB_FLUSH, "ed.sec.kerb.flush"}}, false);
  if (kind == "park") {
    choices("ed.sec.park.where", {{"p", PARK_LANE, "ed.sec.park.lane"}, {"p", PARK_HALF_ON_KERB, "ed.sec.park.half"}, {"p", PARK_ON_KERB, "ed.sec.park.kerb"}}, false);
    choices("ed.sec.park.how", {{"po", ORIENT_PARALLEL, "ed.sec.park.parallel"}, {"po", ORIENT_DIAGONAL, "ed.sec.park.diagonal"}, {"po", ORIENT_PERPENDICULAR, "ed.sec.park.perpendicular"}}, false);
    // --- 2.6 lane n --- (its bays painted, how many of them a car stands in, a tree in place of a bay every so many metres)
    if (bandOption(s, kind, sd, "p") != PARK_ON_KERB) choices("ed.n26.park.bays", {{"pm", 1, "ed.n26.park.marked"}}, true);
    const auto stepped = [&](const char* cls, const char* label, const std::string& key, const std::string& shown, int less, int more) {
      const dom::El row = el("div", std::string("ed-row ") + cls);
      row.append(el("label", "", t(label)));
      const dom::El ctl = el("div", "ed-ctl");
      const auto put = [this, kind, sd, key](int to) {
        change([&](Section& x) { return setBandOption(x, kind, sd, key, to); });
        again();
      };
      ctl.append(iconButton("ed-step", "", "−", "", [put, less] { put(less); }), el("output", "", shown), iconButton("ed-step", "", "+", "", [put, more] { put(more); }));
      row.append(ctl);
      box.append(row);
    };
    const int share = bandOption(s, kind, sd, "pq");
    stepped("ed-n26-park-share", "ed.n26.park.cars", "pq", share < 0 ? t("ed.n26.park.usual") : std::to_string(share) + " %", share < 0 ? 50 : share <= 0 ? -1 : share - 10,
            share < 0 ? 90 : std::min(100, share + 10));
    const int every = bandOption(s, kind, sd, "pt");
    stepped("ed-n26-park-trees", "ed.n26.park.trees", "pt", every <= 0 ? t("ed.n26.park.noTrees") : std::to_string(every) + " m", every <= 10 ? 0 : every - 5,
            every <= 0 ? 20 : std::min(80, every + 5));
    // --- lane n: end ---
  }
  if (kind == "cycle") choices("ed.sec.marking", {{"ca", 1, "ed.sec.cycle.advisory"}, {"cr", 1, "ed.sec.cycle.red"}}, true);
  if (kind == "track") choices("ed.sec.surface", {{"cs", 1, "ed.sec.track.stones"}}, true);
  if (kind == "verge") choices("ed.sec.surface", {{"vp", 1, "ed.sec.verge.paved"}, {"vt", 1, "ed.sec.verge.trees"}}, true);
  if (kind == "median") choices("ed.sec.median.holds", {{"md", MEDIAN_GRASS, "ed.sec.median.grass"}, {"md", MEDIAN_PAVED, "ed.sec.median.paved"}, {"md", MEDIAN_HEDGE, "ed.sec.median.hedge"}, {"md", MEDIAN_TREES, "ed.sec.verge.trees"}}, true);
  // (2.4, lane u) the lane next to the kerb of a direction with two lanes: a bus lane – and whom else it lets on
  if (kind == "lane" && lane == (sd < 0 ? s.lb : s.lf) - 1 && (sd < 0 ? s.lb : s.lf) >= 2) {
    choices("ed.sec.bus.title", {{"bus", 1, "ed.sec.bus.lane"}}, true);
    if (s.bl & (BL_FORWARD | BL_BACKWARD)) choices("ed.sec.bus.also", {{"bt", 1, "ed.sec.bus.taxi"}, {"bc", 1, "ed.sec.bus.cycle"}, {"br", 1, "ed.sec.bus.red"}}, true);
    // --- 2.6 lane n --- (when it holds: else everybody drives in it)
    if (s.bl & (BL_FORWARD | BL_BACKWARD)) choices("ed.n26.bus.when", {{"bw", 0, "ed.n26.bus.always"}, {"bw", BL_PEAK, "ed.n26.bus.peak"}, {"bw", BL_DAY, "ed.n26.bus.byDay"}}, false);
    // --- lane n: end ---
  }
  // (2.3) a lane: its arrows and the lines beside it
  if (kind == "lane") drawLane(box, s, thing);
  // what is done to it
  const dom::El acts = el("div", "ed-actions");
  if (kind == "lane")
    acts.append(iconButton("ed-wide ed-sec-morelane", "add", t("ed.sec.addLane"), "", [this, sd] {
      change([sd](Section& x) { return addBand(x, "lane", sd); });
      again();
    }));
  if (kind == "median" && host.editor->carriagewayPartner(thing.ref.n) >= 0)
    acts.append(iconButton("ed-wide ed-sec-merge", "merge", t("ed.road.merge"), "", [this] {
      band.clear();
      host.editor->mergeCarriageways();
      again();
    }));
  if (kind != "kerb" && kind != "median")
    acts.append(iconButton("ed-wide ed-danger ed-sec-remove", "delete", t("ed.sec.remove"), "", [this, kind, sd] {
      if (change([&](Section& x) { return removeBand(x, kind, sd); })) band.clear();
      again();
    }));
  box.append(acts);
  into.append(box);
}

// --- 2.3: a lane's arrows and lines, the boundaries dragged, a stretch -------------------------------------------

void SectionStrip::drawLane(const dom::El& into, const Section& s, const Thing& thing) {
  Editor& ed = *host.editor;
  const bool fwd = side > 0;
  const int count = fwd ? s.lf : s.lb;
  if (lane < 0 || lane >= count) return;
  // (the band's lane counts from the middle outwards – for who drives either way that is from their left)
  const std::vector<int> bits = laneTurns(thing.record.at(fwd ? "tf" : "tb").isString() ? thing.record.at(fwd ? "tf" : "tb").str : std::string(), count);
  const int now = bits[static_cast<size_t>(lane)];
  if (ed.others.empty()) {
    const dom::El row = el("div", "ed-row ed-sec-arrows");
    row.append(el("label", "", t("ed.lanes.arrows")));
    const dom::El set = el("div", "ed-choices");
    const int edge = thing.ref.n, ln = lane;
    for (const auto& [bit, ic, key] : {std::tuple<int, const char*, const char*>{TURN_BIT_LEFT, "turnLeft", "ed.lanes.left"}, {TURN_BIT_STRAIGHT, "turnStraight", "ed.lanes.straight"}, {TURN_BIT_RIGHT, "turnRight", "ed.lanes.right"}}) {
      const bool on = (now & bit) != 0;
      const int to = now ^ bit;
      set.append(iconButton(std::string("ed-choice ed-sec-arrow") + std::to_string(bit) + (on ? " on" : ""), ic, t(key), "", [this, edge, fwd, ln, to] {
        host.editor->setLaneTurns(edge, fwd, ln, to);
        again();
      }));
    }
    row.append(set);
    into.append(row);
  }
  // the line in the middle (beside the lane next to it, on a road driven both ways): none, dashed, solid
  if (lane == 0 && s.lf > 0 && s.lb > 0) {
    const bool marked = thing.record.at("f&64").asNum() != 0, solid = thing.record.at("f&32").asNum() != 0;
    const int kindNow = !marked ? 0 : solid ? 2 : 1;
    const dom::El row = el("div", "ed-row ed-sec-centre");
    row.append(el("label", "", t("ed.lanes.centre")));
    const dom::El set = el("div", "ed-choices");
    for (const auto& [k, key] : {std::pair<int, const char*>{0, "ed.lanes.line.none"}, {1, "ed.lanes.line.dashed"}, {2, "ed.lanes.line.solid"}}) {
      const int kind = k;
      set.append(iconButton(std::string("ed-choice ed-sec-centre") + std::to_string(kind) + (kindNow == kind ? " on" : ""), "", t(key), "", [this, kind] {
        Json f = Json::makeObject();
        f.set("f&64", Json(kind > 0 ? 1 : 0));
        f.set("f&32", Json(kind == 2 ? 1 : 0));
        change([](Section&) { return true; }, f);
        again();
      }));
    }
    row.append(set);
    into.append(row);
  }
  // the edge line beside the lane next to the kerb: painted, not, or as the road's class says
  if (lane == count - 1) {
    const int sd = side;
    const Json& el0 = s.side(sd).x.at("el");
    const int elNow = el0.isNumber() ? static_cast<int>(el0.number) : -1;
    const dom::El row = el("div", "ed-row ed-sec-edgeline");
    row.append(el("label", "", t("ed.lanes.edge")));
    const dom::El set = el("div", "ed-choices");
    for (const auto& [k, key] : {std::pair<int, const char*>{1, "ed.lanes.edge.yes"}, {0, "ed.lanes.edge.no"}, {-1, "ed.lanes.edge.usual"}}) {
      const int v = k;
      set.append(iconButton(std::string("ed-choice ed-sec-edgeline") + std::to_string(v + 1) + (elNow == v ? " on" : ""), "", t(key), "", [this, sd, v] {
        change([sd, v](Section& x) {
          Json& side = x.side(sd).x;
          const Json& was = side.at("el");
          if (v < 0 ? !was.isNumber() : (was.isNumber() && was.number == v)) return false;
          if (v < 0) side.object.erase("el");
          else side.set("el", Json(v));
          return true;
        });
        again();
      }));
    }
    row.append(set);
    into.append(row);
  }
}

void SectionStrip::drawStretch(const dom::El& into, const Thing& thing) {
  const World* w = host.editor->world().world;
  const Edge* e = w && thing.ref.n >= 0 ? w->edges[thing.ref.n] : nullptr;
  if (!e || e->len < 6) return;
  const dom::El row = el("div", "ed-row ed-sec-applies");
  row.append(el("label", "", t("ed.sec.applies")));
  const dom::El set = el("div", "ed-choices");
  set.append(iconButton(std::string("ed-choice ed-sec-whole") + (stretch ? "" : " on"), "road", t("ed.sec.whole"), "", [this] {
    stretch = false;
    again();
  }));
  set.append(iconButton(std::string("ed-choice ed-sec-stretch") + (stretch ? " on" : ""), "stretch", t("ed.sec.stretch"), "", [this] {
    stretch = true;
    again();
  }));
  row.append(set);
  into.append(row);
  if (!stretch) return;
  const double len = e->len;
  const auto stepper = [&](const char* key, const char* cls, double value, std::function<void(double)> put) {
    const dom::El r = el("div", std::string("ed-row ") + cls);
    r.append(el("label", "", t(key)));
    const dom::El ctl = el("div", "ed-ctl");
    ctl.append(iconButton("ed-step ed-less", "", "−", "", [put, value] { put(value - 5); }), el("output", "", metresText(value) + " m"), iconButton("ed-step ed-more", "", "+", "", [put, value] { put(value + 5); }));
    r.append(ctl);
    into.append(r);
  };
  stepper("ed.sec.from", "ed-sec-from", from, [this, len](double v) {
    from = std::max(0.0, std::min(v, to - 2));
    (void)len;
    again();
  });
  stepper("ed.sec.to", "ed-sec-to", to, [this, len](double v) {
    to = std::min(len, std::max(v, from + 2));
    again();
  });
  into.append(el("small", "ed-muted ed-sec-stretchhint", t("ed.sec.stretchHint", {{"from", metresText(from)}, {"to", metresText(to)}, {"len", metresText(std::round(len))}})));
}

void SectionStrip::grip(const dom::El& btn, const Band& b) {
  if (b.kind == "kerb" || b.kind == "median" || !(b.w > 0)) return;
  struct Drag {
    bool on = false;
    double x0 = 0, scale = 0, w = 0;
  };
  const auto d = std::make_shared<Drag>();
  const std::string kind = b.kind;
  const int sd = b.side;
  const double w0 = b.w;
  // (on the left of the road the band's outer edge is its left one: the grip on its left; on the right, on its right)
  const dom::El g = el("span", std::string("ed-sec-grip ") + (sd < 0 ? "ed-sec-gripL" : "ed-sec-gripR"));
  g.title(t("ed.sec.drag"));
  g.setAttribute("aria-label", t("ed.sec.drag"));
  g.setAttribute("role", "slider");
  g.onpointerdown([d, btn, g, w0](dom::Event& e) {
    e.stopPropagation();
    e.preventDefault();
    const dom::Rect r = btn.getBoundingClientRect();
    d->on = true;
    d->x0 = e.clientX;
    d->w = w0;
    // (metres per pixel where the finger is: the band's own scale – a narrow band is drawn a finger wide)
    d->scale = r.width > 1 ? w0 / r.width : 0.05;
    g.setPointerCapture(e.pointerId);
  });
  g.onpointermove([d, btn, sd, w0](dom::Event& e) {
    if (!d->on) return;
    e.stopPropagation();
    // (outwards – away from the middle of the road – wider)
    const double dx = (e.clientX - d->x0) * (sd < 0 ? -1 : 1);
    d->w = std::round(std::max(0.0, w0 + dx * d->scale) * 20) / 20;
    if (const dom::El out = btn.querySelector(".ed-sec-w")) out.textContent(metresText(d->w));
  });
  g.onpointerup([this, d, kind, sd, w0](dom::Event& e) {
    if (!d->on) return;
    d->on = false;
    e.stopPropagation();
    if (std::abs(d->w - w0) >= 0.05) {
      const double to = d->w;
      if (change([&](Section& x) { return setBandWidth(x, kind, sd, to); })) {
        band = kind;
        side = sd;
      }
    }
    again();
  });
  g.onpointercancel([this, d](dom::Event&) {
    if (!d->on) return;
    d->on = false;
    again();
  });
  g.onclick([](dom::Event& e) { e.stopPropagation(); });
  btn.append(g);
}

}  // namespace fs::ed
