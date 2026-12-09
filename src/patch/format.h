// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's patch: a list of operations on the world (docs/EDITOR.md, section 3).
 *
 * One document, two encodings:
 *
 *   *.fspatch.json   the document as JSON text, one operation per line
 *   *.fspatch        "FSB1" | u32 length | the same JSON | sections (world/tilefmt.h packSections) –
 *                    for what is bulky (rasters, textures, models); may be gzipped as a whole
 *
 * A game refuses a document of a higher format number and keeps every member it does not
 * know (`more`), so that a patch read and written again by an older game loses nothing.
 *
 * (New in 2.2: there is no file of the original that this translates.)
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "platform/json.h"
#include "platform/plat.h"

namespace fs::patch {

/** the format this game writes, and the highest it reads */
inline constexpr int FORMAT = 1;
/** the most operations a document may have (the server's limits.patchOps) */
inline constexpr size_t MAX_OPS = 50000;

/**
 * What an operation is about – by every key that is known of it (docs/EDITOR.md 3.2):
 * its number in one build of the map, the ids of its source, where it is.
 */
struct Ref {
  /** 'edge' | 'node' | 'signal' | 'sign' | 'object' | 'tree' | … */
  std::string k;
  /** its number in the build of the map the patch was made on (edge, node, controller); its place in the tile's list (sign, object, tree); -1: not said */
  int n = -1;
  /** edge: OSM way, OSM node at a, OSM node at b (0: not known); node: its OSM node */
  std::vector<int64_t> osm;
  /** where it is: x, z, … (world metres) – an edge's three anchor points, a point thing's place */
  std::vector<double> at;
  /** edge: its length (m) and class, its name */
  double len = 0;
  int cls = -1;
  std::string name;
  /** sign, object, tree: the tile it is listed in ("343_400") */
  std::string tile;
  /** sign: its top plate; object: its kind */
  std::string code;
  /** a thing a patch made: "<patch id>:<the add's id>" */
  std::string p;

  bool empty() const { return k.empty(); }
};

/** One operation.  `v`/`was` are objects of the map's own member names ("mf", "sl", "xl.p" – a dot goes into a member). */
struct Op {
  /** 'set' | 'geom' | 'add' | 'del' | 'hide' | 'split' | 'join' | 'weld' | 'unweld' | 'area' | 'raster' | 'rule' | 'content' | 'fill' (2.6, lane g: patch/fillset.h) */
  std::string op;
  /** unique in its patch (needed where something refers to what it made) */
  std::string id;
  /** the target ('' kind: it has none) */
  Ref t;
  /** add, rule, content: the kind of thing / the rule's name */
  std::string k;
  /** the new values; `was`: the values seen when it was edited */
  Json v;
  Json was;
  /** geom, area: the points (x, z, … or x, y, z, … as the kind has them) */
  std::vector<double> p;
  /** area: its rules */
  Json rule;
  std::string note;
  std::string src;
  /** members this game does not know (kept as they are) */
  Json more;
};

/** A build of a map a patch was made on. */
struct Base {
  std::string region;
  std::string generated;
  std::string patched;
};

struct PatchDoc {
  int fspatch = FORMAT;
  std::string id;
  std::string title;
  std::string author;
  std::string created;
  std::string game;
  std::string licence;
  std::vector<Base> base;
  /** where it acts: [minX, minZ, maxX, maxZ], the tiles and the chunks of the network (worked out by `describe`) */
  std::vector<double> box;
  std::vector<std::string> tiles;
  std::vector<std::string> chunks;
  /** what an applier must be able to do: 'net' | 'tile-attr' | 'regen-road' | … */
  std::vector<std::string> needs;
  /** the sources it was traced from, the assets it brings (arrays; null: none) */
  Json sources;
  Json assets;
  std::vector<Op> ops;
  /** members this game does not know */
  Json more;
  /** the binary sections of the container ("asset:<id>", "hgt:<tile>" …) */
  std::vector<std::pair<std::string, Bytes>> sections;
};

/** Is it an id a patch may have (8–40 of A-Za-z0-9_-)? */
bool validPatchId(std::string_view id);
/** A new id ("p-" and 16 random letters and digits; not from the game's seeded stream). */
std::string newPatchId();
/** A moment as the documents write it (ISO 8601, UTC). */
std::string patchTime(double ms);

Json refToJson(const Ref& r);
Ref refFromJson(const Json& j);
Json opToJson(const Op& o);

/** The document from JSON text.  False (and `why`): it is not one, or of a format this game does not read. */
bool parsePatch(std::string_view text, PatchDoc& out, std::string* why = nullptr);
/** … as JSON text: the head indented, one operation per line. */
std::string patchText(const PatchDoc& doc);

/** The container (FSB1; not gzipped). */
Bytes packPatch(const PatchDoc& doc);
/** A patch file whatever its encoding: JSON text, a container, either of them gzipped. */
bool readPatch(const Bytes& file, PatchDoc& out, std::string* why = nullptr);
/** The file a patch is saved as: JSON text when it has no sections, else the container. */
Bytes patchFile(const PatchDoc& doc);
/** … and the ending of its name (".fspatch.json" / ".fspatch"). */
std::string patchFileEnding(const PatchDoc& doc);

/** Do two refs name the same thing (by the keys both have)? */
bool sameThing(const Ref& a, const Ref& b);

/**
 * The smallest list with the same effect (docs/EDITOR.md 3.3): `set`s of one thing fold into
 * one (the first `was` of each key is kept), a later `geom` replaces an earlier one, `add`
 * followed by `set` folds into the `add`, `add` + `del` vanish, a `set` back to `was` vanishes.
 */
void compact(std::vector<Op>& ops);

/** R1: does a change of this member of a road's record show in its picture (its lanes, widths, pavements, sides, markings)?  Such a patch needs 'regen-road'. */
bool roadMemberShows(std::string_view key);

/** Works out `box`, `tiles`, `chunks` and `needs` from the operations. */
void describe(PatchDoc& doc);

/** A member of a record by its path ("xl.p"): null when it is not there. */
const Json& memberAt(const Json& object, std::string_view path);
/** … set (objects on the way are made); a null value takes the member away. */
void setMemberAt(Json& object, std::string_view path, const Json& value);
/** Are two values the same (numbers within 1e-9)? */
bool sameValue(const Json& a, const Json& b);

}  // namespace fs::patch
