// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/tilefmt.ts @ v1.7.7
/**
 * Binary container format (`FSB1`) for 500 m map tiles (`tiles/<ix>_<iz>.fsb`) and generic
 * section containers (e.g., `net.bin.gz` via `world/netfile.cpp`, asset packs via `world/assets.h`).
 *
 * Pipeline role & callers (64 source files + 44 tests):
 * - Written by offline tile builders (`tools/dev/fs_bake.cpp`, `tools/dev/maptool.cpp`) and
 *   editor/patch rebuilders (`editor/bake.cpp`, `editor/tools/`, `patch/`, `worldgen/`).
 * - Streamed and decoded at runtime by `render/tiles.h`, `render/signs.h`, `render/garages.h`,
 *   `render/landmarks.cpp`, `render/facadedetail.h`, `world/mapsource.cpp`, `sim/clearlanes.h`,
 *   `sim/levelcrossing.h`, and `game/openables.h`.
 *
 * Exact `FSB1` binary wire layout (little-endian throughout):
 * ```
 *   Offset 0..3:              ASCII magic "FSB1" (0x46 0x53 0x42 0x31)
 *   Offset 4..7:              u32 jsonLength (always a multiple of 4)
 *   Offset 8..8+jsonLength-1: UTF-8 JSON header (space-padded ' ' to 4-byte boundary);
 *                             contains `sections: { name -> { off, n, t, c?, s? } }`
 *   Offset 8+jsonLength..EOF: Binary section payloads; each section begins at
 *                             `base + info.off` (4-byte aligned) and spans
 *                             `info.n * sectionBytes(info.t)` bytes.
 * ```
 *
 * Quantization & zero-copy design:
 * - Each `SectionArray` preserves native typed storage (`u8/i8/u16/i16/u32/i32/f32`) so the
 *   renderer can upload 16-bit vertex buffers directly to WebGL/GLES without float expansion.
 * - Positions are quantized relative to `(header.cx, header.yBase, header.cz)` using
 *   `POS_XZ_SCALE = 0.02 m` (2 cm) and `POS_Y_SCALE = 0.01 m` (1 cm), allowing a 500 m tile
 *   (+/-250 m) to fit comfortably in signed `i16` (`+/-655.34 m`).
 */
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/js.h"
#include "platform/json.h"
#include "world/parked.h"

namespace fs {

/** 'u8' | 'i8' | 'u16' | 'i16' | 'u32' | 'i32' | 'f32' */
enum class SectionType { U8, I8, U16, I16, U32, I32, F32 };

/** how many bytes one number of that type takes (BYTES) */
size_t sectionBytes(SectionType t);
/** the type as the header names it ("u16"), and back (what is none of them: f32, as the original reads it) */
const char* sectionTypeName(SectionType t);
SectionType sectionTypeOf(std::string_view name);

/**
 * A typed array (Uint8Array | Int8Array | Uint16Array | Int16Array | Uint32Array |
 * Int32Array | Float32Array): the vector of its `type` holds the numbers, the others are empty.
 */
struct SectionArray {
  SectionType type = SectionType::U8;
  std::vector<uint8_t> u8;
  std::vector<int8_t> i8;
  std::vector<uint16_t> u16;
  std::vector<int16_t> i16;
  std::vector<uint32_t> u32;
  std::vector<int32_t> i32;
  std::vector<float> f32;

  SectionArray() = default;
  SectionArray(std::vector<uint8_t> v) : type(SectionType::U8), u8(std::move(v)) {}
  SectionArray(std::vector<int8_t> v) : type(SectionType::I8), i8(std::move(v)) {}
  SectionArray(std::vector<uint16_t> v) : type(SectionType::U16), u16(std::move(v)) {}
  SectionArray(std::vector<int16_t> v) : type(SectionType::I16), i16(std::move(v)) {}
  SectionArray(std::vector<uint32_t> v) : type(SectionType::U32), u32(std::move(v)) {}
  SectionArray(std::vector<int32_t> v) : type(SectionType::I32), i32(std::move(v)) {}
  SectionArray(std::vector<float> v) : type(SectionType::F32), f32(std::move(v)) {}
  /** an array of `n` zeros of a type */
  SectionArray(SectionType t, size_t n);

  /** how many numbers (`length`) */
  size_t size() const;
  /** number `i` (`a[i]`) */
  double at(size_t i) const;
  /** where its numbers lie in memory, and how many bytes they take */
  const uint8_t* bytes() const;
  size_t byteLength() const { return size() * sectionBytes(type); }
};

struct SectionInfo {
  size_t off = 0;
  size_t n = 0;
  SectionType t = SectionType::U8;
  /** how the numbers are stored (CODING; 0: as they are) and, for that, how many belong together */
  int c = 0;
  int s = 1;
};

/**
 * Section compression pre-filter coding (`SectionInfo::c`) applied prior to outer gzip/deflate.
 *
 * Mesh vertices, index buffers, and terrain heightfields vary smoothly across adjacent entries;
 * storing zigzagged deltas or 2D planar residuals with byte-plane transposition (all LSBs
 * grouped, then MSBs) cuts deflated `.fsb` size roughly in half. The map builder evaluates
 * candidate codings per section and picks the smallest deflated result.
 */
enum Coding : int {
  /** Raw interleaved little-endian typed-array bytes (no pre-filter). */
  CODING_RAW = 0,
  /** De-interleaved by `stride` components (`all x, then all y, ...`), byte-plane transposed LSB->MSB. */
  CODING_PLANES = 1,
  /** Per-component running delta (`v - prev`, wrapped to element width), zigzagged and byte-plane transposed. */
  CODING_DELTA = 2,
  /** 2D planar grid predictor (`v - (left + up - ul)`) over row width `stride`, zigzagged and byte-plane transposed. */
  CODING_GRID = 3,
};

/** A section in one of the codings: its bytes, and what it decodes to. */
struct CodedSection {
  std::vector<uint8_t> bytes;
  SectionType t = SectionType::U8;
  size_t n = 0;
  int c = CODING_RAW;
  int s = 1;
};

/** Store a section of whole numbers in a coding (`stride`: how many numbers belong together; for GRID the width of a row). */
CodedSection encodeSection(const SectionArray& a, int coding, int stride);

/** What the bytes of a section stored in a coding decode to. */
SectionArray decodeSection(const uint8_t* bytes, const SectionInfo& info);

/**
 * Quantization scales for tile-local `i16` mesh attributes inside `.fsb` sections:
 * - `POS_XZ_SCALE = 0.02 m` (2 cm step relative to `header.cx`, `header.cz`; covers +/-655 m).
 * - `POS_Y_SCALE  = 0.01 m` (1 cm step relative to `header.yBase`; covers +/-327.67 m).
 * - `UV_SCALE     = 0.02`   (texture coordinate step in `i16` UV buffers).
 */
constexpr double POS_XZ_SCALE = 0.02;  // metres per unit, relative to the tile centre
constexpr double POS_Y_SCALE = 0.01;   // metres per unit, relative to header.yBase
constexpr double UV_SCALE = 0.02;

/** Ground surface material ids (per-vertex attribute of the `ground` mesh) (GM). */
enum GroundMat : int {
  GM_ASPHALT = 0,
  GM_CONCRETE = 1,
  GM_PAVING = 2,
  GM_SETT = 3,
  GM_GRAVEL = 4,
  GM_DIRT = 5,
  GM_GRASS = 6,
  GM_SIDEWALK = 7,
  GM_KERB = 8,
  GM_VERGE = 9,
  GM_ASPHALT_OLD = 10,
  GM_RAIL_BALLAST = 11,
  GM_PATH = 12,
  GM_CYCLE = 13,
  /** parking bays beside the carriageway (lighter paving) */
  /** (not written by the map build: versions before 1.7.0 read the map too and draw 14 and above as paint – bays use PAVING) */
  GM_BAY = 14,
  /** paint (`mark` mesh) */
  GM_PAINT_WHITE = 20,
  GM_PAINT_YELLOW = 21,
  GM_PAINT_RED = 22,
  GM_PAINT_BLUE = 23,
};

/** Building face styles (per-vertex attribute of the `bldg` mesh) (BS). */
enum BuildingStyle : int {
  BS_WALL_HOUSE = 0,
  BS_WALL_GARAGE = 1,
  BS_WALL_COMMERCIAL = 2,
  BS_WALL_PUBLIC = 3,
  BS_WALL_CHURCH = 4,
  BS_WALL_PLAIN = 5,
  /** facing brick (with windows like a house) */
  BS_WALL_BRICK = 6,
  BS_ROOF_TILES = 8,
  BS_ROOF_FLAT = 9,
  BS_ROOF_METAL = 10,
};

/** One sign post with its plates, top to bottom. */
struct SignPost {
  double x = 0;
  double y = 0;
  double z = 0;
  /** direction the plates FACE (radians, same convention as vehicle yaw: 0 = facing north) */
  double yaw = 0;
  /** sign codes, e.g. ["205", "1002-12"]; "310:Name" style codes carry text */
  std::vector<std::string> s;
  /** mounting height of the lowest plate's lower edge above ground */
  double h = 0;
  /** 0 = normal size, 1 = large (motorway) */
  int big = 0;
  /**
   * 2.2 (the world editor; no file of the map build has it): the plates on the back of the post, top to
   * bottom, facing the other way – a sign with two sides on one pole
   */
  std::optional<std::vector<std::string>> b;
  /**
   * 2.2 (not in the files): what the post is for the editor's patches – its place in the tile's list as the
   * file holds it, -1 not known, -2 and below made by a patch (patch/apply.h); from ED_EXTRA_SIGN on: a post
   * the game added from signs.json.gz (world/extrasigns.h), by its place in that file's list for the tile
   */
  int32_t ed = -1;
};
FS_JSON_DECLARE(SignPost)
/** SignPost::ed of the first post signs.json.gz adds to a tile (no tile has a million posts of its own) */
inline constexpr int32_t ED_EXTRA_SIGN = 1000000;

// --- 2.6 lane p: placing in 3D (docs/EDITOR.md 5.8.1) – the parts of a TileObject's record that are records themselves ---
/**
 * What an object is fixed to (TileObject::on).  The object's own place (x, z, dy, yaw) is always written too – a game
 * that cannot find `b` draws it where it was put; the editor moves it when what it is fixed to moves
 * (editor/tools/attach.h).
 */
struct ObjectAnchor {
  /** "wall": on wall `w` of building `b` | "roof": on the roof of building `b` | "top": on top of the thing `b` */
  std::string k;
  /** the ref of the building or thing, as a patch names it (patch/format.h refJson) */
  Json b;
  /** the wall: its first corner's place in the building's outline */
  int w = -1;
  /**
   * on a wall: metres along it from that corner to the object's middle, and up from the wall's foot to the object's
   * lowest point; d: how far its back stands off the wall (m; negative: let into it).  On a roof / on top of a thing:
   * u, v are its place (x, z) from the middle of the building's outline / of the thing's box.
   */
  double u = 0;
  double v = 0;
  double d = 0;
};
FS_JSON_DECLARE(ObjectAnchor)
/**
 * (for lane g) A thing that opens – a garage door, a gate, a barrier, an imported door on a wall: how its model moves
 * between shut and open (game/openables.h plays it with OpenPlay).
 */
struct ObjectOpens {
  /** "swing" (turns round an axis: a door's leaf, a gate, a barrier) | "slide" (moves along `ax`) | "up" (an up-and-over door) | "roll" (a roller door: goes up into itself) */
  std::string k;
  /** the hinge, or where the slide starts: a place in the model's own metres */
  std::array<double, 3> at{0, 0, 0};
  /** the axis it turns round / the way it slides (the model's own axes) */
  std::array<double, 3> ax{0, 1, 0};
  /** how far: radians (swing, up) or metres (slide, roll) */
  double by = 1.5708;
  /** how long it takes (s) */
  double t = 1.5;
  /** open when the game starts */
  bool open = false;
};
FS_JSON_DECLARE(ObjectOpens)
// --- 2.6 lane p: end ---

struct TileObject {
  /** kind: lamp, bus_stop, bollard, bench, … */
  std::string k;
  double x = 0;
  double y = 0;
  double z = 0;
  std::optional<double> yaw;
  /** free-form parameter (e.g. name of the bus stop); '': none */
  std::string p;
  /** 2.2 (not in the files): as SignPost::ed */
  int32_t ed = -1;
  /** 2.3 (world editor B4, not in the map's files): an imported model drawn in its place ("a-…", patch/assets.h), and its size (1 as imported) */
  std::optional<std::string> a;
  std::optional<double> s;
  // --- 2.6 lane p: placing in 3D (docs/EDITOR.md 5.8.1; not in the map's files; every member optional – a patch of 2.5 reads unchanged) ---
  // `y` stays what it was: the ground the thing stands on (a pavement, the roadside, the terrain) – written by the
  // editor, found by the applier where a patch does not say it.  Where the thing is drawn and collides: objectY().
  /** its origin above (below: negative) the ground at its place (m) */
  std::optional<double> dy;
  /** tipped forwards / backwards round its own x axis, and sideways round its own z axis (radians; applied after `yaw`: Euler YXZ) */
  std::optional<double> pitch;
  std::optional<double> roll;
  /** its size along its own x, y (up), z axes, times `s` (1: as `s` alone) */
  std::optional<double> sx;
  std::optional<double> sy;
  std::optional<double> sz;
  /** what it is fixed to (none: it stands free) */
  std::optional<ObjectAnchor> on;
  /** the named group it belongs to (select one → all of them; editor/tools/group.h) */
  std::optional<std::string> g;
  /** (lane t) pictures on the materials of its model: {"<material slot or *>": {"a": asset, "m": metres per picture, "r": turn}} */
  std::optional<Json> tex;
  /** (lane g) it opens: how (none: it does not) */
  std::optional<ObjectOpens> op;
  /** (lane g) the filling it is one of ("<patch id>:<the fill's id>" – made by the applier from one `fill`, patch/fillset.h) */
  std::optional<std::string> f;
  // --- 2.6 lane p: end ---
};
FS_JSON_DECLARE(TileObject)

// --- 2.6 lane p ---
/** The height an object's origin is at: the ground it stands on and its `dy`. */
inline double objectY(const TileObject& o) { return o.y + o.dy.value_or(0); }
/** Its size along its own axes (x, y, z): `s` times `sx` / `sy` / `sz` – what is not said or not above 0 counts 1. */
inline std::array<double, 3> objectScale(const TileObject& o) {
  const auto f = [](const std::optional<double>& v) { return v && *v > 0 ? *v : 1.0; };
  const double s = f(o.s);
  return {s * f(o.sx), s * f(o.sy), s * f(o.sz)};
}
/** Is it tipped (a pitch or a roll that is not 0)? */
inline bool objectTipped(const TileObject& o) { return std::abs(o.pitch.value_or(0)) > 1e-9 || std::abs(o.roll.value_or(0)) > 1e-9; }
// --- 2.6 lane p: end ---

/** `Record<string, SectionInfo>`: the sections of a container by their names, in the order of the file. */
class SectionMap {
 public:
  using value_type = std::pair<std::string, SectionInfo>;
  /** the section of that name, or null */
  const SectionInfo* find(std::string_view name) const;
  bool has(std::string_view name) const { return find(name) != nullptr; }
  /** `sections[name] = info` */
  void set(std::string_view name, const SectionInfo& info);
  size_t size() const { return items_.size(); }
  std::vector<value_type>::const_iterator begin() const { return items_.begin(); }
  std::vector<value_type>::const_iterator end() const { return items_.end(); }

 private:
  std::vector<value_type> items_;
};
void fromJson(JsonReader& r, SectionMap& v);
void toJson(JsonWriter& w, const SectionMap& v);

struct TileHeader {
  int v = 0;
  int ix = 0;
  int iz = 0;
  /** world coordinates of the tile centre and the height reference */
  double cx = 0;
  double cz = 0;
  double yBase = 0;
  double size = 0;
  /** terrain grid: (n × n) samples covering the tile, spacing = size / (n - 1) */
  int terrainN = 0;
  double terrainMin = 0;
  double terrainScale = 0;
  int coverN = 0;
  std::vector<SignPost> signs;
  std::vector<TileObject> objects;
  /** 1: nothing of this tile stands in a lane – the map build saw to it (src/sim/clearlanes.ts); missing: not said */
  std::optional<int> clr;
  /**
   * 2.4 (N6, editor/bake.h – not in the map build's tiles): the imported pictures baked onto the tile's buildings, by
   * their assets' ids (patch/assets.h); the section `skin_run` says which of the triangles of `skin_idx` each one has
   * (first index, number of indices – a pair per id, in this order).  1.7.7 does not read them (it draws the
   * buildings without the pictures).
   */
  std::optional<std::vector<std::string>> skins;
  /**
   * (3.0.0, editor/bake.h "the triangles … as they are drawn now"): the layers whose meshes the bake wrote into this
   * tile.  A tile of the map does not have it; one of a part does – and for such a layer the load's own work on the
   * mesh (the kerb caps `enhanceGroundKerbs` adds, the T-junctions `weldRoadTJunctions` welds, the spikes
   * `sanitizeGroundVergeSpikes` takes out: render/tiles.cpp) is in the mesh already and is not done a second time.
   */
  std::optional<std::vector<std::string>> meshes;
  SectionMap sections;
};
FS_JSON_DECLARE(TileHeader)

/** What goes into a container under a name: a typed array as it is, or a section in a coding. */
struct SectionData {
  CodedSection coded;
  SectionData(const SectionArray& a);
  SectionData(CodedSection c) : coded(std::move(c)) {}
};
using SectionList = std::vector<std::pair<std::string, SectionData>>;

/** (the header without its `sections`: they are worked out here) */
std::vector<uint8_t> packTile(const TileHeader& header, const SectionList& sections);

/** The container with any header: named typed arrays behind a JSON object (which gets their places as `sections`). */
std::vector<uint8_t> packSections(const Json& header, const SectionList& sections);

/**
 * A container that was read: its header and its sections.  A section is made
 * into a typed array when it is first asked for (one copy of its bytes, or
 * decoded from its coding) and then stays – whoever asks again gets the same
 * array, also after somebody has moved the numbers out of it.
 */
class UnpackedSections {
 public:
  /** the header as it stands in the file (JSON) – `header<H>()` reads it into a struct */
  std::string_view headerText() const { return std::string_view(reinterpret_cast<const char*>(buf_.data()) + 8, jsonLen_); }
  /** header.sections */
  SectionMap sections;

  /** The section of that name, or null if the container has none. */
  SectionArray* get(std::string_view name);

  /** Decode every stored section now, in parallel across the ThreadPool (no-op for single-thread builds). */
  void prewarm();

  /** The header read into a struct that fromJson knows (false: it does not fit). */
  template <class H>
  bool header(H& out) const {
    return jsonParse(headerText(), out);
  }

 private:
  friend UnpackedSections unpackSections(std::vector<uint8_t> buf);
  std::vector<uint8_t> buf_;
  size_t jsonLen_ = 0;
  size_t base_ = 0;
  /** the sections that were asked for */
  std::vector<std::pair<std::string, std::unique_ptr<SectionArray>>> made_;
};

/** Read a container (throws std::runtime_error if it is not one). */
UnpackedSections unpackSections(std::vector<uint8_t> buf);

/**
 * Trees and the outlines of buildings are stored as whole numbers around the
 * tile's middle.  A tree: where it stands to a hand's breadth (section
 * treeXZ – it stands on the tile's ground, so its height above sea level is
 * not stored), how tall it is and of which kind (treeHK: all the heights,
 * then all the kinds).
 */
constexpr double TREE_SCALE = 0.1;
constexpr double TREE_HEIGHT_SCALE = 0.2;
constexpr double RING_SCALE = 0.02;

/**
 * Evaluate exact terrain elevation (metres ASL) at world `(x, z)` from a tile's `hgt` heightfield.
 *
 * Surface topology & physics-render parity invariant:
 * - The `terrainN x terrainN` samples span `[cx - size/2, cx + size/2] x [cz - size/2, cz + size/2]`
 *   with uniform cell spacing `step = size / (terrainN - 1)`.
 * - Each grid cell `(i, j)` is triangulated along the anti-diagonal `tx + tz = 1` connecting
 *   corners `(1, 0)` and `(0, 1)` (NOT bilinear interpolation), matching the exact triangle
 *   split emitted by the terrain mesh renderer (`render/tiles.cpp`) so tyre ground contact
 *   never floats or clips across diagonal creases.
 * - Fractional coordinates are clamped to `[0, n - 1.0001]` so `i + 1 < n` and `j + 1 < n`
 *   always remain in bounds; NaN coordinates return `JS_NAN` via the `!(j * n + i >= 0)` guard.
 *
 * `h`:   any header providing `cx, cz, size, terrainN, terrainMin, terrainScale` (`TileHeader`).
 * `hgt`: any indexable height array (`u16` section values scaled by `terrainMin + v * terrainScale`).
 */
template <class Header, class Heights>
double tileGround(const Header& h, const Heights& hgt, double x, double z) {
  const double n = h.terrainN;
  const double step = h.size / (n - 1);
  const double fx = jsMax(0, jsMin(n - 1.0001, (x - (h.cx - h.size / 2)) / step));
  const double fz = jsMax(0, jsMin(n - 1.0001, (z - (h.cz - h.size / 2)) / step));
  const double i = std::floor(fx);
  const double j = std::floor(fz);
  const double tx = fx - i;
  const double tz = fz - j;
  // (a place that is no number has no height)
  if (!(j * n + i >= 0)) return JS_NAN;
  const size_t k = static_cast<size_t>(j * n + i);
  const double h00 = hgt[k];
  const double h10 = hgt[k + 1];
  const double h01 = hgt[k + static_cast<size_t>(n)];
  const double h11 = hgt[k + static_cast<size_t>(n) + 1];
  const double v = tx + tz <= 1 ? h00 + (h10 - h00) * tx + (h01 - h00) * tz : h11 + (h01 - h11) * (1 - tx) + (h10 - h11) * (1 - tz);
  return h.terrainMin + v * h.terrainScale;
}

/**
 * A tile that was read.  Besides what the file holds, `get` answers for what
 * follows from it: `bldg_a16` (the facades' numbers, from the faces' runs –
 * world/facade.h), `trees` (x, y, z, height, kind per tree, from treeXZ or
 * treeQ and treeHK) and `collPts` (x, z per corner, from collQ).
 */
class UnpackedTile {
 public:
  TileHeader header;
  SectionArray* get(std::string_view name);
  /** 2.2: one number per tree of `trees`, as SignPost::ed (empty: nobody asked – patch/apply.h fills it) */
  std::vector<int32_t> treeIds;
  /** 2.2: the list `trees` of a tile that has none (empty; a patch plants into it) – or the one it has */
  SectionArray& makeTrees();
  /**
   * 2.2 (lane B): the cars parked in the tile as a list – taken from the sections `parked` and `parkedK` when
   * first asked for; the world editor's patches change it (a car put there for good, one taken away), and it
   * is what is drawn (render/parked).  `carIds`: one number per car, as SignPost::ed.
   */
  std::vector<ParkedCar>& parkedCars();
  std::vector<int32_t> carIds;

 private:
  friend UnpackedTile unpackTile(std::vector<uint8_t> buf);
  UnpackedSections u_;
  /** what follows from other sections: worked out (or found missing) once */
  std::unique_ptr<SectionArray> trees_;
  std::unique_ptr<SectionArray> rings_;
  std::unique_ptr<SectionArray> faces_;
  std::vector<ParkedCar> cars_;
  bool carsDone_ = false;
  bool treesDone_ = false;
  bool ringsDone_ = false;
  bool facesDone_ = false;
};

UnpackedTile unpackTile(std::vector<uint8_t> buf);

/** Tile index of a world coordinate. */
inline int tileIndex(double v, double min, double size) {
  const double i = std::floor((v - min) / size);
  // (a place that is no number lies in no tile: an index no map has)
  if (!(i > -2e9 && i < 2e9)) return std::numeric_limits<int>::min();
  return static_cast<int>(i);
}

std::string tileKey(int ix, int iz);

}  // namespace fs
