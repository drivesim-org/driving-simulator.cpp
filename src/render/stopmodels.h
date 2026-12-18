// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What stands at a stop and along the tram's way: the bench, the litter bin, the Sh 7 board the
 * front of the tram stops at, the St 5 and St 6 signs of the pantograph – one merged geometry
 * each, every colour a vertex colour, made once and shared by every stop that has one.  Models
 * stand on the ground at their origin with their front towards −z, as in the original.
 *
 * (All of the original's models are here: docs/TRANSIT-SCENERY.md, slices 1–8.)
 *
 * What is shared and what is an object's own (the original's `userData.shared`, `.dynamic`,
 * `.release`): geometries and materials are held by shared_ptr and go when the last object using
 * them goes, so nothing is disposed by hand – a shared geometry stays because the cache of this
 * file holds it.  What remains to mark is (a) an object that `mergeStatic` must leave as it is –
 * `userData["dynamic"] = 1` (signals, departure boards) – and (b) what an object holds besides its
 * geometry and must give back – the place of a name on a page of names: kept in a table of this
 * file by the object's id (`userData["release"]` says it has one) and run by `releaseModel`.
 *
 * Origin: src/render/stopmodels.ts @ v1.7.7
 */
#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "platform/canvas.h"

namespace fs {

/** Which pictogram stands under the disc of Zeichen 224 (`stopSign`). */
enum class StopKind { Bus, Tram, Both };

/**
 * Where people sit in a shelter of this width: points (x, z) in its frame for somebody sitting
 * (PersonPose::sit) facing the way the shelter faces.
 */
std::vector<std::array<double, 2>> shelterSeats(double width = 3.6);

/** Where people sit on a bench: points (x, z) in its frame, facing the way the bench faces. */
std::vector<std::array<double, 2>> benchSeats();

/**
 * A shelter for those waiting: posts and a glass roof, glass at the back and
 * on the right, a lit poster panel at the left end (a network map inside, a
 * landscape outside), a bench along the back.  The origin is the middle of
 * its floor; the open side faces −z; it is `width` wide and 1.55 m deep.
 * `shelterSeats(width)` tells where people sit in it.
 */
std::shared_ptr<Group> shelter(double width = 3.6);

/** A park bench of wooden slats on two cast frames, 1.84 m long; the sitter faces −z. */
std::shared_ptr<Group> bench();

/** A litter bin with a rain cap, 0.95 m high, its opening towards −z. */
std::shared_ptr<Group> bin();

// --- 2.6 lane n ---
/** Tactile paving at a stop's kerb: white ribbed slabs, 4 m long (x), 0.3 m deep; the origin its middle on the ground. */
std::shared_ptr<Group> tactilePaving();
/**
 * A stop's own lamp: a 4.2 m post, its arm and housing towards −z (the road); its glass is grey by day and warm white
 * at night, and it throws a pool of light on the ground then (`stopLampsNight`).
 */
std::shared_ptr<Group> stopLamp();
/** How dark it is (0 day … 1 night, game/beams): the stops' lamps come on from dusk, as the street lamps (render/props.h setNight). */
void stopLampsNight(double dark);
/** how bright they are now (0 off … 1) */
double stopLampsLit();
// --- lane n: end ---

/**
 * The stop sign: Zeichen 224 "Haltestelle" on a pole (its middle 2.3 m up),
 * below it a plate with the bus and/or tram and one with the name of the stop
 * – all on both sides –, and a timetable on the front listing the real lines
 * serving this stop (`lines`, e.g. {"2", "5", "51"}; empty: neutral KVG/NVV
 * network legend, never invented times).  Long names are set on two lines and
 * made smaller until they fit.  Call `releaseModel` when the sign is taken
 * away, so that the place of its name can be used again.
 */
std::shared_ptr<Group> stopSign(StopKind kind, const std::string& name, const std::vector<std::string>& lines = {});

/** BOStrab Sh 7, the stop board where the front of the tram stops: a black H on white (0.5 × 0.6 m) on a post. */
std::shared_ptr<Group> stopBoard();

/** BOStrab St 6 "Stromabnehmer heben" (`raise`), else St 5 with the stripe across; on a pole, facing −z. */
std::shared_ptr<Group> pantographSign(bool raise);

/**
 * A raised platform along a polyline (its middle line, points on the ground):
 * a slab `width` wide and `height` high with its sides and ends, paved in light
 * grey, with a light kerb and a white tactile strip along the edge at the
 * track – to the right of the polyline's direction (`edgeSide` 1) or to its
 * left (−1).  The mesh sits at the first point; its sides reach 0.15 m into
 * the ground.
 */
std::shared_ptr<Mesh> platform(const std::vector<std::array<double, 3>>& centreline, double width, double height, int edgeSide);

/** A row of a departure display: the line, where it goes, and the minutes until it leaves (0: "sofort") – or a text of its own. */
struct DepartureRow {
  std::string line;
  std::string destination;
  double minutes = 0;
  /** the text in place of the minutes (the original's `minutes: string`) */
  std::optional<std::string> text;
  /** [2.2.3 issue #6 item 1] how late it is (whole minutes; shown as "+3" beside the minutes – 0: not) */
  int late = 0;
};

/** The sizes of display: the departure board on a post of its own (three rows and the clock), and the small one beside a simple pole (two rows). */
enum class BoardSize { Board, Small };

/**
 * A departure display (both faces) on a post: rows of line, destination and
 * minutes, amber on black – the big board three of them and a clock, the
 * small one two.  Its picture is a canvas of its own only while it is awake
 * (`wake`): asleep – too far from the camera to be read – it shows a dark
 * screen and holds no texture, so that a town full of displays costs a phone
 * little.  Drawn again only when what it shows changes.  `group` faces −z;
 * call `dispose` (or `releaseModel`) when it is taken away.
 */
class DepartureBoard {
 public:
  const std::shared_ptr<Group> group = make<Group>();
  const BoardSize size;

  explicit DepartureBoard(bool pole = true, BoardSize size = BoardSize::Board, bool awake = true);
  ~DepartureBoard();
  DepartureBoard(const DepartureBoard&) = delete;
  DepartureBoard& operator=(const DepartureBoard&) = delete;

  /** Whether it has its picture (it is near enough to be read). */
  bool awake() const { return material != nullptr; }
  /** Give it its picture (near the camera), or take it away (far: a dark screen then). */
  void wake(bool on);
  /** What it shows: the next departures (as many as it has rows for) and the time of day ("12:34" – the small one has no clock). */
  void set(const std::vector<DepartureRow>& rows, const std::string& clock = "");
  void dispose();

 private:
  void draw(const std::vector<DepartureRow>& rows, const std::string& clock);
  std::shared_ptr<Mesh> screen;
  Canvas canvas;
  Ctx2D ctx;
  TexturePtr texture;
  MaterialPtr material;
  std::vector<DepartureRow> rows;
  std::string clock;
  std::string shown;
  /** (the release hung on `group` calls dispose only while this board is there) */
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

/** What a tram signal shows (BOStrab Fahrsignale F 0 … F 5), or nothing. */
enum class TramAspect { F0, F1, F2, F3, F4, F5, Dark };

/**
 * A BOStrab tram signal (Fahrsignal): a black head with three lamps – the bar
 * (F 0 to F 3) and the triangle (F 5) above, the point (F 4) in the middle,
 * the "A" (request accepted) below – on a pole 3.5 m high, facing −z.  With
 * `pole` false the head alone: `head` has its origin in the middle of the back
 * of its plate (fix it to a mast or a span wire there).  Switching costs
 * nothing but a visibility and a rotation.
 */
class TramSignal {
 public:
  const std::shared_ptr<Group> group = make<Group>();
  const std::shared_ptr<Group> head = make<Group>();

  explicit TramSignal(bool pole = true);
  TramAspect aspect() const { return current; }
  /** Show a Fahrsignal (or nothing). */
  void set(TramAspect a);
  /** The "A" lamp: the request of the tram has been accepted. */
  void setRequest(bool on);

 private:
  std::shared_ptr<Mesh> bar, triangle, point, request;
  TramAspect current = TramAspect::Dark;
};

/** What a points signal shows (BOStrab W 1 … W 13), or nothing. */
enum class SwitchAspect { W1, W2, W3, W11, W12, W13, Dark };

/**
 * A BOStrab points signal (Weichensignal) in a small black box on a post
 * beside the track, facing −z: a white angle with its tip up (W 1, straight
 * on), to the right (W 2) or to the left (W 3); W 11 to W 13 the same over a
 * bar (the points locked).  `head` has its origin in the middle of the back
 * of the box.
 */
class SwitchSignal {
 public:
  const std::shared_ptr<Group> group = make<Group>();
  const std::shared_ptr<Group> head = make<Group>();

  explicit SwitchSignal(bool pole = true);
  SwitchAspect aspect() const { return current; }
  void set(SwitchAspect a);

 private:
  std::shared_ptr<Mesh> angle, bar;
  SwitchAspect current = SwitchAspect::Dark;
};

/** The height of the contact wire above the rail (m), and of the messenger wire above it. */
inline constexpr double CONTACT_WIRE_HEIGHT = 5.6;
inline constexpr double MESSENGER_ABOVE = 0.6;

/**
 * A steel mast of the overhead line, 7 m high, with a bracket arm reaching
 * `arm` metres to +x: at its end the messenger wire hangs MESSENGER_ABOVE
 * over the contact wire, whose clamp is at (arm, CONTACT_WIRE_HEIGHT, 0) –
 * on the rail's level, as the mast's foot.
 */
std::shared_ptr<Group> catenaryMast(double arm);

/**
 * The overhead line along a polyline (x, y, z, … – the contact wire's own
 * points, world coordinates): the contact wire, and with `messenger` the
 * messenger wire MESSENGER_ABOVE over it with a dropper every 4.5 m.  Lines a
 * pixel wide: thin and dark against the sky, and steady far off.  The object
 * sits at the first point (for the precision of the numbers).
 */
ObjectPtr contactWire(const std::vector<float>& points, bool messenger = true);

/**
 * Append world-space overhead line segment pairs (contact wire + optional messenger/droppers)
 * relative to `(ox, oy, oz)` into `outSegs` for cross-track batching into one LineSegments draw call.
 */
void appendContactWireSegments(const std::vector<float>& points, bool messenger, double ox, double oy, double oz, std::vector<float>& outSegs);

/** Shared overhead wire material used by `contactWire` and batched track wires. */
MaterialPtr contactWireMaterial();

/**
 * Folds everything static under `root` (a stop with its sign, shelter,
 * benches, boards, platforms, masts and wires) into one mesh per material: a
 * handful of draw calls for the whole stop.  Signals and departure boards
 * (`userData["dynamic"]`) are kept as they are and moved along.  The result
 * takes the place of `root` (same transform); `root` is left empty of what
 * was folded.  Call `releaseModel` on the result when it is taken away.
 */
std::shared_ptr<Group> mergeStatic(Object3D& root);

/**
 * Gives back what an object built here holds for itself alone – the place of
 * a stop's name (and, once they are here, the picture of a departure board).
 * What is shared stays; geometries go with the last object that holds them.
 */
void releaseModel(Object3D& object);

}  // namespace fs
