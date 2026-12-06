// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2.3, issue #6 item 9: the list of every tram and bus line the map knows (src/ui/transitmap lineList and the
 * panel of TransitLayer): the trams first, by number, one entry for both directions of a line, its colour and its
 * ends; a tap on one shows its way and stops on the big map, fits the map to it and closes the list.
 *
 * 1.7.7 has no such list (a line could only be found by typing its number into the map's search).
 */
// LINK: ui game reality i18n sim audio world geo core platform
#include <cassert>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "sim/timetable.h"
#include "ui/transitmap.h"
#include "world/buslines.h"
#include "world/stops.h"

using namespace fs;

namespace {

/** Three tram lines (line 1 both ways, 10, 2), two bus lines (52 one way, N3), stops where the courses are. */
class FakeSource : public TransitSource {
 public:
  LinesJson lines;
  std::unique_ptr<BusLines> buses;
  std::unique_ptr<Stops> stopsOf;

  FakeSource() {
    lines.v = 1;
    const auto tram = [&](const char* ref, const char* from, const char* to, const char* colour) {
      LineJson l;
      l.ref = ref;
      l.name = ref;
      l.from = from;
      l.to = to;
      l.colour = colour;
      l.stops = {{0, 10}, {0, 500}};
      lines.lines.push_back(l);
    };
    tram("10", "Ihringshäuser Straße", "Wilhelmshöhe", "");
    tram("1", "Holländische Straße", "Wilhelmshöhe", "#00954B");
    tram("2", "Druseltal", "Hessenring", "");
    tram("1", "Wilhelmshöhe", "Holländische Straße", "#00954B");
    tram("1E", "Wilhelmshöhe", "Rathaus", "");
    BusLinesJson bj;
    bj.v = 1;
    bj.places = 3;
    BusLineJson b;
    b.ref = "N3";
    b.name = "N3";
    b.from = "Königsplatz";
    b.to = "Vellmar";
    b.w = {0};
    b.st = {0, 0, 0};
    bj.lines.push_back(b);
    b.ref = "52";
    b.from = "Rathaus";
    b.to = "Parkstadion";
    b.st = {1, 0, 0, 2, 0, 50};
    bj.lines.push_back(b);
    buses = std::make_unique<BusLines>(bj);
    StopsJson sj;
    sj.v = 1;
    sj.towns = {"Kassel"};
    for (int i = 0; i < 3; i++) sj.places.emplace_back("S" + std::to_string(i), 0, STOP_FLAG_BUS, 100.0 * i, 1000 + 10.0 * i);
    stopsOf = std::make_unique<Stops>(sj);
  }
  const Timetable* timetable() override { return nullptr; }
  ServiceTime now() override { return weekTime(3, 8 * 3600); }
  const LineJson* tramLine(int i) override { return i >= 0 && i < static_cast<int>(lines.lines.size()) ? &lines.lines[static_cast<size_t>(i)] : nullptr; }
  int tramLineCount() override { return static_cast<int>(lines.lines.size()); }
  std::optional<Spot> tramSpot(int, const std::pair<int, double>& a, const std::pair<int, double>&, double) override { return Spot{a.second, -5, 0, std::nullopt}; }
  TransitCourse tramCourse(int) override { return std::make_shared<const std::vector<float>>(std::vector<float>{0, -5, 500, -5}); }
  BusLines* busLines() override { return buses.get(); }
  TransitCourse wayCourse(int) override { return nullptr; }
  Stops* stops() override { return stopsOf.get(); }
};

}  // namespace

int main() {
  // ---- the order of numbers
  assert(lineRefLess("2", "10") && !lineRefLess("10", "2"));
  assert(lineRefLess("10", "10E") && lineRefLess("10E", "N3") && lineRefLess("N3", "") && !lineRefLess("", "N3"));
  assert(lineRefLess("1", "1E") && lineRefLess("RT4", "RT5"));

  // ---- the list: trams first, by number, both directions of line 1 in one entry
  FakeSource src;
  const auto colour = [](const TransitKind& kind, int, const std::string& ref, const std::string& own) { return lineColour(kind, ref, {own}); };
  const std::vector<LineListEntry> list = lineList(src, colour);
  std::vector<std::string> refs;
  for (const LineListEntry& e : list) refs.push_back(e.kind + " " + e.ref);
  for (const std::string& r : refs) std::printf("%s\n", r.c_str());
  assert((refs == std::vector<std::string>{"tram 1", "tram 1E", "tram 2", "tram 10", "bus 52", "bus N3"}));
  assert(list[0].variants.size() == 2 && list[0].index == 1 && list[0].from == "Holländische Straße" && list[0].to == "Wilhelmshöhe");
  assert(list[0].colour == "#00954b" || list[0].colour == "#00954B");
  for (const LineListEntry& e : list) assert(!e.colour.empty() && e.colour[0] == '#');
  assert(list[4].kind == "bus" && list[4].index == 1 && list[4].from == "Rathaus" && list[4].to == "Parkstadion");

  // ---- the panel: rows of 44 px to tap, the kinds to choose, a tap shows the line
  dom::native::reset();
  std::vector<float> fitted;
  std::string noted;
  int redraws = 0;
  TransitMapHost h;
  h.lang = [] { return std::string("en"); };
  h.source = [&]() -> TransitSource* { return &src; };
  h.canWatch = [] { return false; };
  h.watch = [](const WatchRequest&) {};
  h.redraw = [&] { redraws++; };
  h.fit = [&](const std::vector<float>& w) { fitted = w; };
  h.note = [&](const std::string& t) { noted = t; };
  TransitLayer layer(h);
  const dom::El ui = dom::el("div", "bm-ui");
  dom::body().append(ui);
  const dom::El bottom = dom::el("div", "bm-bottom");
  ui.append(bottom);
  layer.attach(ui, bottom);
  ui.prepend(layer.linesPanel());
  assert(!layer.linesOpen());
  layer.showLines(true);
  assert(layer.linesOpen());
  std::vector<dom::El> rows = dom::body().querySelectorAll(".bm-lines .bm-lrow");
  assert(rows.size() == 6);
  assert(dom::native::text(rows[0]).find("Holländische Straße – Wilhelmshöhe") != std::string::npos);
  // trams alone
  std::vector<dom::El> kinds = dom::body().querySelectorAll(".bm-lines .bm-lkinds .btn");
  assert(kinds.size() == 3);
  kinds[2].click();   // buses
  rows = dom::body().querySelectorAll(".bm-lines .bm-lrow");
  assert(rows.size() == 2 && dom::native::text(rows[0]).find("52") != std::string::npos);
  // a tap on bus 52: its way (its stops, the road courses being unknown here) fitted, its number and ends noted, the list closed
  rows[0].click();
  assert(!layer.linesOpen());
  assert(layer.lineShown("bus", 1));
  assert(noted.find("52") != std::string::npos && noted.find("Rathaus – Parkstadion") != std::string::npos);
  const std::vector<std::pair<double, double>> stops = layer.shownStops();
  assert(stops.size() == 2 && stops[0].first == 100 && stops[1].first == 200);
  assert(fitted.size() == 4 && fitted[0] == 100 && fitted[2] == 200);
  // open again: the line shown can be hidden from there
  layer.showLines(true);
  const dom::El hide = dom::querySelector(".bm-lines .bm-lhide");
  assert(hide);
  hide.click();
  assert(!layer.lineShown("bus", 1));
  assert(!dom::querySelector(".bm-lines .bm-lhide"));
  // a tram line: its course and stops
  dom::body().querySelectorAll(".bm-lines .bm-lkinds .btn")[1].click();
  rows = dom::body().querySelectorAll(".bm-lines .bm-lrow");
  assert(rows.size() == 4);
  rows[3].click();   // the 10
  assert(layer.lineShown("tram", 0) && layer.shownStops().size() == 2 && fitted.size() == 8);
  layer.detach();
  std::printf("transitlines: all checks passed\n");
  return 0;
}
