// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The cross-section of a road as the section strip shows it (docs/EDITOR.md 5.5 (a), slice R2; lane A): the road
 * from left to right, looking along a → b, as bands – pavement, cycle track, verge, parking, kerb, cycle lane, hard
 * strip, lanes … and the same mirrored on the right; on a carriageway of a dual road the median on the side of the
 * other one.  Everything is the map's own record of the road (world/xsection.h): the carriageway `w` holds the
 * lanes, the hard strips `mg` and what of each side lies on the road (cycle lane, parked cars); `sl` / `sr` hold
 * what lies beyond the kerb (cars on the pavement, verge, cycle track) and the pavement proper.
 *
 * A change of the strip is made on a `Section` – lanes keep their width when a band beside them comes or goes, the
 * pavement keeps its width when a verge comes – and `sectionChange` says which of the record's members it sets
 * (`w`, `lw`, `sl`, `sr`, `lf`, `lb`, `mg`, `md`, "xl.p", "xr.cw" …).
 */
#pragma once

#include <string>
#include <vector>

#include "platform/json.h"

namespace fs::ed {

/** One side of the road beyond its lanes: its members as the record has them ("p", "cw", "v" …), and the pavement. */
struct SectionSide {
  Json x = Json::makeObject();
  /** the pavement proper (m; 0: none) */
  double walk = 0;
};

struct Section {
  /** lanes forwards (a → b) and backwards */
  int lf = 1, lb = 1;
  /** what of the carriageway the lanes have, together (m) */
  double laneRoom = 6;
  /** the hard strip on each side (m) */
  double mg = 0;
  /** left and right of a → b */
  SectionSide l, r;
  /** a carriageway of a dual road: what lies between it and the other (MEDIAN bits; 0: none) */
  int md = 0;
  /** 2.4 (lane u): the bus lanes (BusLaneBits: which direction's lane next to the kerb, who else, red) */
  int bl = 0;
  /** the width of one lane */
  double laneWidth() const { return lf + lb > 0 ? laneRoom / (lf + lb) : laneRoom; }
  SectionSide& side(int s) { return s < 0 ? l : r; }
  const SectionSide& side(int s) const { return s < 0 ? l : r; }
};

/** The section of a road's record (editor/tools/road.h roadRecord). */
Section sectionOf(const Json& record);

/** The members of the record to set for the road to have that section (empty: it has it). */
Json sectionChange(const Json& record, const Section& to);

/**
 * The bands' kinds, in the order they lie from the outside of the left side inwards (the right side the other way
 * round): "walk" pavement, "track" cycle track, "verge", "park" parking strip, "kerb", "cycle" cycle lane, "strip" hard
 * strip, "lane" (a lane of the side's direction: on the left the lanes backwards, on the right forwards), "median".
 */
struct Band {
  std::string kind;
  /** -1 left, 1 right of a → b */
  int side = 0;
  /** its width across the road (m; the kerb and the median: 0) */
  double w = 0;
  /** a lane: which of its side's lanes (from the middle outwards) */
  int lane = 0;
};
std::vector<Band> bandsOf(const Section& s);

/** The carriageway from kerb to kerb, and everything (m). */
double carriagewayOf(const Section& s);
double totalOf(const Section& s);

/** A band's width (the lanes: each of them) – false: it has none, or cannot be that wide. */
bool setBandWidth(Section& s, const std::string& kind, int side, double w);
/** A band added on a side (the lanes: one more of that side's direction) at its usual width – false: it is there already. */
bool addBand(Section& s, const std::string& kind, int side);
/** A band taken away (the lanes: one of that side's direction) – false: it is not there, or the road would have no lane. */
bool removeBand(Section& s, const std::string& kind, int side);
/** The kinds that could be added on a side, in the order they are offered. */
std::vector<std::string> addable(const Section& s, int side);
/**
 * One of a band's choices: the kerb's "k" (KERB), the parking's "p" (PARK) and "po" (ORIENT), the cycle lane's "ca"
 * (advisory) and "cr" (red), the verge's "vp" (paved) and "vt" (trees), the median's bits ("md": the value is a bit
 * that is switched); 2.4 (lane u) a lane's "bus" (the lane next to the kerb of its side's direction is a bus lane –
 * where that direction has two lanes or more) and, of a road with a bus lane, "bt" (taxis too), "bc" (cyclists too),
 * "br" (red).  False: nothing changes.
 */
bool setBandOption(Section& s, const std::string& kind, int side, const std::string& key, int value);
/** The value of such a choice now. */
int bandOption(const Section& s, const std::string& kind, int side, const std::string& key);

/**
 * The presets, in the order they are offered ("town", "parking", "cycle", "rural", "twoEach", "oneWay", … 2.4: "busLanes",
 * "busStreet"; 2.5.0: "twoPlusOne" – one stretch of a 2+1 road: two lanes forwards, one backwards, as the road is now
 * turned; the whole road is made 2+1 by Editor::makeTwoPlusOne, which cuts it into such stretches).
 */
const std::vector<std::string>& sectionPresets();
/** 2.5.0 (lane z): the length a 2+1 road's stretches are made (m), and the least one may have */
inline constexpr double PASSING_STRETCH = 1000, PASSING_MIN = 100;
/** A preset's section for a road that has `now` (what a preset does not say – a hedge behind the pavement – stays). */
Section presetSection(const std::string& name, const Section& now);
/** What else a preset sets of the record: its markings (the centre line, edge lines). */
Json presetFlags(const std::string& name);

/** Quick fixes: no pavement on a side (0: both) – false: there is none; the sides swapped; one side copied onto the other. */
bool removeWalks(Section& s, int side);
void swapSides(Section& s);
void mirrorSide(Section& s, int from);
/** The section turned round (a → b becomes b → a): sides and lanes swapped – for a road that runs the other way. */
Section turned(const Section& s);

}  // namespace fs::ed
