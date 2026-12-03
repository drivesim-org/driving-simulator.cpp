// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/section.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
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
    band.clear();
    adding = 0;
    presets = false;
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
    const dom::El btn = el("button", std::string("ed-btn ed-sec-band ed-sec-") + b.kind + (on ? " on" : ""));
    btn.type("button");
    // (as wide as it is – a finger's width at least; the kerb a finger's width)
    btn.style("flex", jsNumberText(std::round(b.w * 10)) + " 1 44px");
    const std::string name = t("ed.sec.band." + b.kind);
    btn.title(name);
    btn.setAttribute("aria-label", name);
    if (b.kind == "lane") btn.append(icon(b.side < 0 ? "down" : "up"));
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
    strip.append(btn);
  }
  strip.append(iconButton(std::string("ed-sec-add ed-sec-addR") + (adding > 0 ? " on" : ""), "add", "", t("ed.sec.addRight"), [this] {
    adding = adding > 0 ? 0 : 1;
    again();
  }));
  box.append(strip);
  box.append(el("small", "ed-muted ed-sec-hint", t("ed.sec.hint")));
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
  }
  if (kind == "cycle") choices("ed.sec.marking", {{"ca", 1, "ed.sec.cycle.advisory"}, {"cr", 1, "ed.sec.cycle.red"}}, true);
  if (kind == "track") choices("ed.sec.surface", {{"cs", 1, "ed.sec.track.stones"}}, true);
  if (kind == "verge") choices("ed.sec.surface", {{"vp", 1, "ed.sec.verge.paved"}, {"vt", 1, "ed.sec.verge.trees"}}, true);
  if (kind == "median") choices("ed.sec.median.holds", {{"md", MEDIAN_GRASS, "ed.sec.median.grass"}, {"md", MEDIAN_PAVED, "ed.sec.median.paved"}, {"md", MEDIAN_HEDGE, "ed.sec.median.hedge"}, {"md", MEDIAN_TREES, "ed.sec.verge.trees"}}, true);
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

}  // namespace fs::ed
