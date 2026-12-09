// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The 2.5.0 leftovers of tunnels and tracks (lane z – docs/EDITOR.md 5.5 and 5.8 "as built (2.5.0, lane z)"), on the
 * test town:
 *
 *  - a tunnel's lamps: strips of light every 12 m on both sides under the tube's ceiling (worldgen/tunnel, the tile's
 *    `glow`); a cutting has none;
 *  - the sleepers of a track drawn anew (editor/tools/railpicture): every 65 cm on its bed, none where it runs in a
 *    road;
 *  - a point of a track moved (RailEditor::movePoint): the point where asked, the points beside it following less the
 *    further, its ends where they were; one step, undone;
 *  - a track of the map's deleted: its ballast in the ground's cover painted over with the cover beside it (an area
 *    with the rule `cover`, in the same step) – none where there was no ballast, none for a track a patch made.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/rail.h"
#include "editor/tools/railpicture.h"
#include "platform/dom.h"
#include "ui/editor/texts.h"
#include "ui/editor/transit.h"
#include "town.h"
#include "townplace.h"
#include "world/cover.h"
#include "worldgen/meshacc.h"
#include "worldgen/tunnel.h"

using namespace fs;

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

void tunnelLamps() {
  Place p;
  const Edge& e = p.edge(p.street(0, 1, 1, 1));
  Edge& t = const_cast<Edge&>(e);
  const int was = t.flags;
  t.flags |= EF_TUNNEL;
  gen::TileSet ts(0, 0, 4000, 4000, 500);
  gen::TunnelStats st;
  gen::tunnelOf(t, ts, [](double, double) { return 108.0; }, st);
  size_t quads = 0;
  bool high = true;
  for (const auto& d : ts.tiles) {
    quads += d->glow.idx.size() / 6;
    for (size_t i = 1; i < d->glow.pos.size(); i += 3) high = high && std::abs(d->glow.pos[i] - (100 + gen::TUNNEL_CLEAR - 0.06)) < 0.3;
  }
  const int expect = static_cast<int>(std::floor((t.len - 2) / gen::TUNNEL_LAMP_EVERY)) * 2;
  CHECK(st.lamps >= expect - 2 && st.lamps <= expect + 2 && quads == static_cast<size_t>(st.lamps), "lamps every 12 m on both sides of %.0f m: %d (%zu quads)", t.len, st.lamps, quads);
  CHECK(high, "under the ceiling");
  // a cutting: walls, no lamps
  t.flags = was;
  gen::TileSet cut(0, 0, 4000, 4000, 500);
  gen::TunnelStats cs;
  gen::tunnelOf(t, cut, [](double, double) { return 104.0; }, cs);
  CHECK(cs.walls > 0 && cs.lamps == 0, "a cutting: walls (%d), no lamps", cs.walls);
}

/** a straight track of the map's from (x0, z) eastwards, `len` m, a point every 5 m, rails' tops at 100.125 */
RailJson straightTrack(double x0, double z, double len) {
  RailJson r;
  r.k = RAIL_TRAM;
  for (double s = 0; s <= len + 1e-9; s += 5) r.p.insert(r.p.end(), {x0 + s, 100.125, z});
  return r;
}

void sleepersAndPoints() {
  Place p;
  // a track of the map's beside the town, north of it (z 900), away from its streets
  patch::TransitEdits te;
  te.base.rails = std::make_shared<const std::vector<RailJson>>(std::vector<RailJson>{straightTrack(1000, 900, 200)});
  ed::RailEditor re(*p.ed, te);
  // --- the picture of a track drawn anew: sleepers ---
  {
    patch::TransitResult r;
    auto rails = std::make_shared<std::vector<RailJson>>(std::vector<RailJson>{straightTrack(1000, 900, 100)});
    r.rails = rails;
    r.drawn = {0};
    r.decks = {{}};
    ed::RailPicture pic(*p.tiles, [](double, double) { return 100.0; }, [](double, double, double) { return false; });
    pic.set(r);
    CHECK(pic.sleepers() >= 150 && pic.sleepers() <= 156, "a sleeper every 65 cm over 100 m: %d", pic.sleepers());
    // in a road: none
    ed::RailPicture inRoad(*p.tiles, [](double, double) { return 100.0; }, [](double, double, double) { return true; });
    inRoad.set(r);
    CHECK(inRoad.sleepers() == 0, "rails in a road: no sleepers (%d)", inRoad.sleepers());
  }
  // --- a point moved ---
  const int k = re.pointNear(0, 1101, 901, 5);
  CHECK(k == 20, "the point 100 m along (%d)", k);
  CHECK(re.pointNear(0, 1000, 900, 3) < 0, "not an end");
  const size_t steps = p.ed->session.cursor;
  CHECK(re.movePoint(0, k, 1100, 908), "moved 8 m to the side");
  CHECK(p.ed->session.cursor == steps + 1, "one step");
  {
    const patch::TransitResult& r = re.now();
    CHECK(r.rails && r.rails->size() == 1, "the track");
    if (r.rails && r.rails->size() == 1) {
      const std::vector<double>& q = (*r.rails)[0].p;
      const auto zAt = [&](size_t i) { return q[i * 3 + 2]; };
      CHECK(std::abs(zAt(20) - 908) < 0.01 && std::abs(q[60] - 1100) < 0.01, "the point where asked (%.2f)", zAt(20));
      CHECK(zAt(18) > 900.5 && zAt(18) < 908 && zAt(16) < zAt(18) && std::abs(zAt(10) - 900) < 0.01, "beside it less, 40 m away not at all (%.2f, %.2f, %.2f)", zAt(18), zAt(16), zAt(10));
      CHECK(std::abs(zAt(0) - 900) < 0.01 && std::abs(zAt(40) - 900) < 0.01, "its ends where they were");
    }
  }
  CHECK(p.ed->undo(), "undone");
  CHECK(std::abs((*re.now().rails)[0].p[62] - 900) < 0.01, "straight again");
  // --- deleted: its ballast painted over ---
  re.coverAt = [](double x, double z) { return std::abs(z - 900) < 2 && x > 995 && x < 1205 ? static_cast<int>(COVER_RAILWAY) : static_cast<int>(COVER_FOREST); };
  CHECK(re.deleteTrack(0), "the map's track deleted");
  {
    const ed::Step& last = p.ed->session.steps[p.ed->session.cursor - 1];
    const patch::Op* area = nullptr;
    for (const patch::Op& o : last.ops)
      if (o.op == "area") area = &o;
    CHECK(area && area->rule.at("cover").asStr() == "forest" && area->p.size() >= 8, "its ballast painted over with the forest beside it, in the same step");
    if (area) {
      double minZ = 1e9, maxZ = -1e9;
      for (size_t i = 1; i < area->p.size(); i += 2) {
        minZ = std::min(minZ, area->p[i]);
        maxZ = std::max(maxZ, area->p[i]);
      }
      CHECK(minZ > 897.5 && maxZ < 902.5 && maxZ - minZ > 3.5, "a strip 4 m wide along it (%.1f … %.1f)", minZ, maxZ);
    }
  }
  CHECK(p.ed->undo(), "undone");
  // no ballast under it: nothing painted
  re.coverAt = [](double, double) { return static_cast<int>(COVER_MEADOW); };
  CHECK(re.deleteTrack(0), "deleted again");
  {
    const ed::Step& last = p.ed->session.steps[p.ed->session.cursor - 1];
    bool area = false;
    for (const patch::Op& o : last.ops) area = area || o.op == "area";
    CHECK(!area, "no ballast there: no area");
  }
}

}  // namespace

// --- 2.6 lane n: a tram line's timetable per day type (RailEditor::setHeadway with a day; the line's sheet) ---
void tramDays() {
  Place p;
  patch::TransitEdits te;
  te.base.rails = std::make_shared<const std::vector<RailJson>>(std::vector<RailJson>{straightTrack(1000, 900, 200)});
  ed::RailEditor re(*p.ed, te);
  std::string why;
  CHECK(re.addStop(1020, 903, "A", STOP_FLAG_TRAM, 0, &why) && re.addStop(1170, 903, "B", STOP_FLAG_TRAM, 0, &why), "two stops by the track (%s)", why.c_str());
  const patch::TransitResult* r = &re.now();
  const int places = r->stops ? static_cast<int>(r->stops->places.size()) : 0;
  CHECK(places >= 2, "the stops are places (%d)", places);
  if (places < 2) return;
  CHECK(re.addLine({places - 2, places - 1}, "E9", "#0069b4", patch::Headway{6 * 3600, 22 * 3600, 15}, false, &why), "a line A – B (%s)", why.c_str());
  r = &re.now();
  const int line = r->lines ? static_cast<int>(r->lines->lines.size()) - 1 : -1;
  CHECK(line >= 0 && r->headways[static_cast<size_t>(line)].size() == 3, "the line with its three day types");
  if (line < 0) return;
  CHECK(re.setHeadway(line, patch::Headway{8 * 3600, 20 * 3600, 30}, 1), "Saturday: every 30 minutes from 8 to 20");
  r = &re.now();
  const std::vector<patch::Headway>& h = r->headways[static_cast<size_t>(line)];
  CHECK(h.size() == 3 && h[0].every == 15 && h[1].every == 30 && h[1].from == 8 * 3600 && h[2].every == 15, "Monday to Friday and Sunday stay at 15, Saturday has 30");
  // the trams' timetable has the days' own departures
  if (r->timetable) {
    bool sat = false, week = false;
    for (const TimetableLineJson& tl : r->timetable->lines)
      if (tl.ref == "E9")
        for (const TimetablePatternJson& pat : tl.patterns) {
          week = week || pat.t[0].size() == 65;
          sat = sat || (pat.t[1].size() == 25 && pat.t[1][0] == 8 * 3600);
        }
    CHECK(week && sat, "the timetable: every 15 minutes on working days, every 30 on Saturday");
  }
  // the sheet: the row of days through the in-memory DOM
  ed::TransitUiHost h2;
  h2.editor = p.ed.get();
  h2.rails = [&re] { return &re; };
  h2.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
  ed::TransitUi ui(h2);
  const dom::El into = dom::el("div");
  dom::body().append(into);
  const auto sheet = [&] {
    into.replaceChildren();
    if (const std::optional<ed::Thing> t = re.lineThing(line)) ui.lineInspector(into, *t);
  };
  sheet();
  CHECK(into.querySelectorAll(".ed-tr-day .ed-choice").size() == 4 && into.querySelector(".ed-tr-differ"), "four day types; the days differ, said so");
  const std::vector<dom::El> days = into.querySelectorAll(".ed-tr-day .ed-choice");
  if (days.size() == 4) days[3].click();
  sheet();
  const std::vector<dom::El> every = into.querySelectorAll(".ed-tr-every .ed-choice");
  CHECK(ui.day == 2 && every.size() >= 4, "Sundays chosen, their timetable shown (%zu)", every.size());
  // (5, 7, 10, 15, 20, 30, 60 minutes: Sunday's 15 is on)
  CHECK(every.size() == 7 && every[3].className().find(" on") != std::string::npos, "Sunday's timetable shown: every 15 minutes");
  if (every.size() == 7) every[0].click();
  r = &re.now();
  const std::vector<patch::Headway>& h3 = r->headways[static_cast<size_t>(line)];
  CHECK(h3.size() == 3 && h3[2].every == 5 && h3[0].every == 15 && h3[1].every == 30, "pressed: Sundays every 5, the others as they were");
  CHECK(p.ed->undo() && re.now().headways[static_cast<size_t>(line)][2].every == 15, "undone: Sunday's 15 again");
  into.remove();
}
// --- lane n: end ---

int main() {
  tunnelLamps();
  sleepersAndPoints();
  tramDays();
  if (failures) {
    std::printf("editor_rail_tunnel_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_rail_tunnel_test: ok\n");
  return 0;
}
