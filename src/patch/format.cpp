// SPDX-License-Identifier: AGPL-3.0-only
/** The editor's patch as a document: read, written, packed, compacted (see format.h). */
#include "patch/format.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <set>

#include "core/date.h"
#include "patch/assets.h"
#include "patch/terrain.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"

namespace fs::patch {

namespace {

const Json& nullJson() {
  static const auto* j = new Json();
  return *j;
}

double round2(double v) { return std::round(v * 100) / 100; }

Json strings(const std::vector<std::string>& v) {
  Json a = Json::makeArray();
  for (const std::string& s : v) a.push(Json(s));
  return a;
}

std::vector<std::string> stringsOf(const Json& j) {
  std::vector<std::string> out;
  if (j.isArray())
    for (const Json& e : j.array)
      if (e.isString()) out.push_back(e.str);
  return out;
}

/** numbers of an array, flat – also when they come as pairs or triples ([[x, z], …]) */
std::vector<double> numbersOf(const Json& j) {
  std::vector<double> out;
  if (!j.isArray()) return out;
  for (const Json& e : j.array) {
    if (e.isNumber()) out.push_back(e.number);
    else if (e.isArray())
      for (const Json& f : e.array)
        if (f.isNumber()) out.push_back(f.number);
  }
  return out;
}

Json numbers(const std::vector<double>& v) {
  Json a = Json::makeArray();
  for (double d : v) a.push(Json(round2(d)));
  return a;
}

bool known(std::string_view key, std::initializer_list<const char*> names) {
  for (const char* n : names)
    if (key == n) return true;
  return false;
}

/** the members of `j` that are none of `names` (null: none) */
Json others(const Json& j, std::initializer_list<const char*> names) {
  Json out;
  if (!j.isObject()) return out;
  for (const auto& m : j.object)
    if (!known(m.first, names)) out.set(m.first, m.second);
  return out;
}

void putOthers(Json& into, const Json& more) {
  if (!more.isObject()) return;
  for (const auto& m : more.object) into.set(m.first, m.second);
}

Op opFromJson(const Json& j) {
  Op o;
  o.op = j.at("op").asStr();
  o.id = j.at("id").asStr();
  if (j.has("t")) o.t = refFromJson(j.at("t"));
  o.k = j.at("k").asStr();
  o.v = j.at("v");
  o.was = j.at("was");
  o.p = numbersOf(j.at("p"));
  o.rule = j.at("rule");
  o.note = j.at("note").asStr();
  o.src = j.at("src").asStr();
  o.more = others(j, {"op", "id", "t", "k", "v", "was", "p", "rule", "note", "src"});
  return o;
}

/** the part of "<patch>:<id>" after the last colon */
std::string_view localId(std::string_view p) {
  const size_t c = p.rfind(':');
  return c == std::string_view::npos ? p : p.substr(c + 1);
}

/** is `r` the thing the `add` operation `o` made? */
bool madeBy(const Ref& r, const Op& o) {
  if (o.id.empty() || r.p.empty() || localId(r.p) != o.id) return false;
  // (lane C, S7: an `area` makes a thing as an `add` does)
  if (o.op == "area") return r.k.empty() || r.k == "area";
  // (lane C, S6: … and so does a `content` – a note, a route)
  if (o.op == "content") return r.k.empty() || r.k == o.k;
  // (lane H, N7: … and so does a world rule)
  if (o.op == "rule") return r.k.empty() || r.k == "rule";
  // --- 2.6 lane g --- (… and a filling: taken away again in the same patch, nothing happened – patch/fillset.h)
  if (o.op == "fill") return r.k == "fill";
  // --- 2.6 lane g: end ---
  return o.op == "add" && (r.k.empty() || r.k == o.k);
}

bool isObjectWithMembers(const Json& j) { return j.isObject() && !j.object.empty(); }

}  // namespace

bool validPatchId(std::string_view id) {
  if (id.size() < 8 || id.size() > 40) return false;
  for (char c : id)
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
  return true;
}

std::string newPatchId() {
  // (std::random_device: the game's own stream – core/random.h – is seeded for tests and must not be disturbed)
  static std::mt19937_64 gen{(static_cast<uint64_t>(std::random_device{}()) << 32) ^ std::random_device{}() ^ static_cast<uint64_t>(plat::dateMs())};
  static const char* const ABC = "abcdefghijklmnopqrstuvwxyz0123456789";
  std::string id = "p-";
  for (int i = 0; i < 16; i++) id += ABC[gen() % 36];
  return id;
}

std::string patchTime(double ms) {
  const DateFields f = utcFields(ms);
  char buf[40];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02dZ", f.year, f.month + 1, f.date, f.hours, f.minutes, f.seconds);
  return buf;
}

Json refToJson(const Ref& r) {
  Json j = Json::makeObject();
  j.set("k", Json(r.k));
  if (!r.p.empty()) j.set("p", Json(r.p));
  if (r.n >= 0) j.set("n", Json(r.n));
  if (!r.tile.empty()) j.set("tile", Json(r.tile));
  if (!r.osm.empty()) {
    Json a = Json::makeArray();
    for (int64_t o : r.osm) a.push(Json(static_cast<double>(o)));
    j.set("osm", std::move(a));
  }
  if (!r.at.empty()) {
    Json a = Json::makeArray();
    for (size_t i = 0; i + 1 < r.at.size(); i += 2) {
      Json p = Json::makeArray();
      p.push(Json(round2(r.at[i])));
      p.push(Json(round2(r.at[i + 1])));
      a.push(std::move(p));
    }
    j.set("at", std::move(a));
  }
  if (r.len > 0) j.set("len", Json(std::round(r.len * 10) / 10));
  if (r.cls >= 0) j.set("cls", Json(r.cls));
  if (!r.name.empty()) j.set("name", Json(r.name));
  if (!r.code.empty()) j.set("code", Json(r.code));
  return j;
}

Ref refFromJson(const Json& j) {
  Ref r;
  r.k = j.at("k").asStr();
  r.p = j.at("p").asStr();
  if (j.at("n").isNumber()) r.n = static_cast<int>(j.at("n").number);
  r.tile = j.at("tile").asStr();
  for (double d : numbersOf(j.at("osm"))) r.osm.push_back(static_cast<int64_t>(d));
  r.at = numbersOf(j.at("at"));
  if (j.at("len").isNumber()) r.len = j.at("len").number;
  if (j.at("cls").isNumber()) r.cls = static_cast<int>(j.at("cls").number);
  r.name = j.at("name").asStr();
  r.code = j.at("code").asStr();
  return r;
}

Json opToJson(const Op& o) {
  Json j = Json::makeObject();
  j.set("op", Json(o.op));
  if (!o.id.empty()) j.set("id", Json(o.id));
  if (!o.k.empty()) j.set("k", Json(o.k));
  if (!o.t.empty()) j.set("t", refToJson(o.t));
  if (!o.v.isNull()) j.set("v", o.v);
  if (!o.was.isNull()) j.set("was", o.was);
  if (!o.p.empty()) j.set("p", numbers(o.p));
  if (!o.rule.isNull()) j.set("rule", o.rule);
  if (!o.note.empty()) j.set("note", Json(o.note));
  if (!o.src.empty()) j.set("src", Json(o.src));
  putOthers(j, o.more);
  return j;
}

bool parsePatch(std::string_view text, PatchDoc& out, std::string* why) {
  const auto fail = [&](const char* reason) {
    if (why) *why = reason;
    return false;
  };
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) text.remove_prefix(3);
  Json j;
  if (!Json::parse(text, j) || !j.isObject()) return fail("not JSON");
  if (!j.at("fspatch").isNumber()) return fail("not a patch (no \"fspatch\")");
  PatchDoc d;
  d.fspatch = static_cast<int>(j.at("fspatch").number);
  if (d.fspatch < 1) return fail("not a patch (\"fspatch\" is no format)");
  if (d.fspatch > FORMAT) return fail("a patch of a newer format");
  d.id = j.at("id").asStr();
  if (!validPatchId(d.id)) return fail("a patch without a usable id");
  d.title = j.at("title").asStr();
  d.author = j.at("author").asStr();
  d.created = j.at("created").asStr();
  d.game = j.at("game").asStr();
  d.licence = j.at("licence").asStr();
  if (j.at("base").isArray())
    for (const Json& b : j.at("base").array) d.base.push_back(Base{b.at("region").asStr(), b.at("generated").asStr(), b.at("patched").asStr()});
  d.box = numbersOf(j.at("box"));
  d.tiles = stringsOf(j.at("tiles"));
  d.chunks = stringsOf(j.at("chunks"));
  d.needs = stringsOf(j.at("needs"));
  d.sources = j.at("sources");
  d.assets = j.at("assets");
  if (!j.at("ops").isArray()) return fail("a patch without \"ops\"");
  if (j.at("ops").array.size() > MAX_OPS) return fail("a patch with too many operations");
  for (const Json& o : j.at("ops").array) {
    if (!o.isObject() || !o.at("op").isString()) return fail("an operation that is none");
    d.ops.push_back(opFromJson(o));
  }
  d.more = others(j, {"fspatch", "id", "title", "author", "created", "game", "licence", "base", "box", "tiles", "chunks", "needs", "sources", "assets", "ops"});
  out = std::move(d);
  return true;
}

std::string patchText(const PatchDoc& d) {
  std::vector<std::pair<std::string, std::string>> head;
  const auto put = [&](const char* name, const Json& v) { head.emplace_back(name, v.stringify()); };
  put("fspatch", Json(d.fspatch));
  put("id", Json(d.id));
  put("title", Json(d.title));
  if (!d.author.empty()) put("author", Json(d.author));
  if (!d.created.empty()) put("created", Json(d.created));
  if (!d.game.empty()) put("game", Json(d.game));
  if (!d.licence.empty()) put("licence", Json(d.licence));
  if (!d.base.empty()) {
    Json a = Json::makeArray();
    for (const Base& b : d.base) {
      Json o = Json::makeObject();
      o.set("region", Json(b.region));
      o.set("generated", Json(b.generated));
      if (!b.patched.empty()) o.set("patched", Json(b.patched));
      a.push(std::move(o));
    }
    put("base", a);
  }
  if (!d.box.empty()) put("box", numbers(d.box));
  if (!d.tiles.empty()) put("tiles", strings(d.tiles));
  if (!d.chunks.empty()) put("chunks", strings(d.chunks));
  if (!d.needs.empty()) put("needs", strings(d.needs));
  if (!d.sources.isNull()) put("sources", d.sources);
  if (!d.assets.isNull()) put("assets", d.assets);
  if (d.more.isObject())
    for (const auto& m : d.more.object) head.emplace_back(m.first, m.second.stringify());
  std::string out = "{\n";
  for (const auto& h : head) out += "  " + Json(h.first).stringify() + ": " + h.second + ",\n";
  out += "  \"ops\": [";
  for (size_t i = 0; i < d.ops.size(); i++) out += std::string(i ? ",\n    " : "\n    ") + opToJson(d.ops[i]).stringify();
  out += d.ops.empty() ? "]\n}\n" : "\n  ]\n}\n";
  return out;
}

Bytes packPatch(const PatchDoc& d0) {
  // (lane C, R5: the numbers of changes of heights go into sections of their own – patch/terrain.h)
  PatchDoc d = d0;
  heightsToSections(d);
  PatchDoc head = d;
  head.sections.clear();
  Json j;
  Json::parse(patchText(head), j);
  SectionList sections;
  for (const auto& s : d.sections) sections.emplace_back(s.first, SectionData(SectionArray(std::vector<uint8_t>(s.second))));
  return packSections(j, sections);
}

bool readPatch(const Bytes& file, PatchDoc& out, std::string* why) {
  if (plat::isGzip(file)) {
    const Bytes plain = plat::gunzip(file);
    if (plain.empty()) {
      if (why) *why = "a broken gzip file";
      return false;
    }
    return readPatch(plain, out, why);
  }
  if (file.size() >= 8 && file[0] == 'F' && file[1] == 'S' && file[2] == 'B' && file[3] == '1') {
    try {
      UnpackedSections u = unpackSections(file);
      if (!parsePatch(u.headerText(), out, why)) return false;
      // (where the sections lie is the container's own business, not a member of the patch)
      if (out.more.isObject()) out.more.object.erase("sections");
      if (out.more.isObject() && out.more.object.empty()) out.more = Json();
      for (const auto& s : u.sections) {
        const SectionArray* a = u.get(s.first);
        if (a && a->type == SectionType::U8) out.sections.emplace_back(s.first, a->u8);
      }
      // (lane C, R5: the changes of heights take their numbers back)
      heightsFromSections(out);
      return true;
    } catch (const std::exception& err) {
      if (why) *why = err.what();
      return false;
    }
  }
  return parsePatch(std::string_view(reinterpret_cast<const char*>(file.data()), file.size()), out, why);
}

namespace {
/** (B4) does the file carry the bytes of an asset (listed to go with it, and here)? */
bool carriesAssets(const PatchDoc& doc) {
  if (!doc.assets.isArray()) return false;
  for (const Json& j : doc.assets.array)
    if (j.at("in").asStr() == "asset:" + j.at("id").asStr() && Assets::get().bytes(j.at("id").asStr())) return true;
  return false;
}
}  // namespace

Bytes patchFile(const PatchDoc& doc) {
  // (B4: the bytes of its assets go with it as sections – kept apart on the device)
  if (carriesAssets(doc)) {
    PatchDoc whole = doc;
    bundleAssets(whole);
    return packPatch(whole);
  }
  // (lane C, R5: changes of heights make a container too)
  if (!doc.sections.empty() || hasHeights(doc)) return packPatch(doc);
  const std::string text = patchText(doc);
  return Bytes(text.begin(), text.end());
}

std::string patchFileEnding(const PatchDoc& doc) { return doc.sections.empty() && !hasHeights(doc) && !carriesAssets(doc) ? ".fspatch.json" : ".fspatch"; }

bool sameThing(const Ref& a, const Ref& b) {
  if (a.k != b.k || a.k.empty()) return false;
  if (!a.p.empty() || !b.p.empty()) return a.p == b.p;
  if (a.n >= 0 && b.n >= 0 && a.tile == b.tile) return a.n == b.n;
  if (!a.osm.empty() && !b.osm.empty()) return a.osm == b.osm;
  if (a.at.size() >= 2 && a.at.size() == b.at.size()) {
    for (size_t i = 0; i < a.at.size(); i++)
      if (std::abs(a.at[i] - b.at[i]) > 0.05) return false;
    return true;
  }
  return false;
}

const Json& memberAt(const Json& object, std::string_view path) {
  const Json* j = &object;
  while (!path.empty()) {
    const size_t dot = path.find('.');
    const std::string_view key = path.substr(0, dot);
    if (!j->isObject()) return nullJson();
    const Json* m = j->object.find(key);
    if (!m) return nullJson();
    j = m;
    if (dot == std::string_view::npos) break;
    path.remove_prefix(dot + 1);
  }
  return *j;
}

void setMemberAt(Json& object, std::string_view path, const Json& value) {
  Json* j = &object;
  for (;;) {
    if (!j->isObject()) *j = Json::makeObject();
    const size_t dot = path.find('.');
    const std::string_view key = path.substr(0, dot);
    if (dot == std::string_view::npos) {
      if (value.isNull()) j->object.erase(key);
      else j->object[key] = value;
      return;
    }
    // (nothing to take away where the way to it is not there)
    if (value.isNull() && !j->object.find(key)) return;
    j = &j->object[key];
    path.remove_prefix(dot + 1);
  }
}

bool sameValue(const Json& a, const Json& b) {
  if (a.isNumber() && b.isNumber()) return std::abs(a.number - b.number) < 1e-9;
  if (a.kind != b.kind) return false;
  return a.stringify() == b.stringify();
}

void compact(std::vector<Op>& ops) {
  std::vector<Op> out;
  // (lane A, R2) a change of the network's structure – a road cut, joined, taken away, a new one, junctions made
  // one – changes what the roads and junctions of the operations before it are: nothing of the network after it is
  // folded into an operation before it (a road's change after a cut is of its first part only)
  size_t netFrom = 0;
  const auto netKind = [](const std::string& k) { return k == "edge" || k == "node" || k == "signal"; };
  // the last operation in `out` that is about the thing `t` (-1: none)
  const auto lastOf = [&](const Ref& t) {
    const size_t stop = netKind(t.k) ? netFrom : 0;
    for (size_t i = out.size(); i-- > stop;) {
      if (madeBy(t, out[i]) || (!out[i].t.empty() && sameThing(out[i].t, t))) return static_cast<long>(i);
    }
    return -1L;
  };
  const auto fold = [](Op& into, const Op& o) {
    if (!into.v.isObject()) into.v = Json::makeObject();
    if (o.v.isObject())
      for (const auto& m : o.v.object) into.v.object[m.first] = m.second;
    if (into.op == "set" && o.was.isObject()) {
      if (!into.was.isObject()) into.was = Json::makeObject();
      for (const auto& m : o.was.object)
        if (!into.was.object.find(m.first)) into.was.object[m.first] = m.second;
    }
    if (!o.note.empty()) into.note = o.note;
  };
  for (Op& o : ops) {
    if (o.t.empty()) {
      const bool newRoad = o.op == "add" && netKind(o.k);
      out.push_back(std::move(o));
      if (newRoad) netFrom = out.size();
      continue;
    }
    const long at = lastOf(o.t);
    if (o.op == "set" && at >= 0 && (out[at].op == "set" || out[at].op == "add")) {
      fold(out[at], o);
      Op& s = out[at];
      if (s.op == "set" && s.v.isObject() && s.was.isObject()) {
        // (what was put back to what it was is no change)
        std::vector<std::string> back;
        for (const auto& m : s.v.object) {
          const Json* w = s.was.object.find(m.first);
          if (w && sameValue(*w, m.second)) back.push_back(m.first);
        }
        for (const std::string& k : back) {
          s.v.object.erase(k);
          s.was.object.erase(k);
        }
        if (!isObjectWithMembers(s.v)) out.erase(out.begin() + at);
      }
      continue;
    }
    if (o.op == "geom" && at >= 0 && (out[at].op == "geom" || out[at].op == "add")) {
      out[at].p = std::move(o.p);
      continue;
    }
    if (o.op == "del") {
      bool made = false;
      for (size_t i = out.size(); i-- > (netKind(o.t.k) ? netFrom : 0);) {
        const bool add = madeBy(o.t, out[i]);
        if (add || (!out[i].t.empty() && sameThing(out[i].t, o.t) && (out[i].op == "set" || out[i].op == "geom" || out[i].op == "hide"))) {
          made = made || add;
          out.erase(out.begin() + static_cast<long>(i));
        }
      }
      // (made and deleted in the same patch: nothing happened)
      if (made) continue;
    }
    if (o.op == "hide" && at >= 0 && out[at].op == "hide") continue;
    const bool structural = netKind(o.t.k) && (o.op == "del" || o.op == "split" || o.op == "join" || o.op == "weld" || o.op == "unweld" ||
                                               (o.op == "set" && o.v.isObject() && (o.v.at("x").isNumber() || o.v.at("z").isNumber())));
    out.push_back(std::move(o));
    if (structural) netFrom = out.size();
  }
  // (lane C, R5: the changes of a tile's heights add up – one operation per tile)
  compactHeights(out);
  ops = std::move(out);
}

bool roadMemberShows(std::string_view key) {
  for (const char* k : {"lf", "lb", "lw", "w", "mg", "sl", "sr", "tf", "tb", "s", "md", "xl", "xr", "x", "gl", "ca", "cb", "f&32", "f&64", "f&128", "f&256", "f&4096", "f&8192",
                        // (lane C, R3: calming, build-outs, mouths, zigzags, road texts – drawn by the mesher's street detail)
                        "cm", "bo", "mk", "zz", "zs", "rt",
                        // (2.4, lane u: bus lanes – their lines, "BUS" and red)
                        "bl"})
    if (key == k) return true;
  // (a member of a side: "xl.p")
  return key.rfind("xl.", 0) == 0 || key.rfind("xr.", 0) == 0;
}

void describe(PatchDoc& d) {
  double minX = 1e300, minZ = 1e300, maxX = -1e300, maxZ = -1e300;
  std::set<std::string> tiles, chunks, needs;
  const auto point = [&](double x, double z, bool net, bool tile) {
    if (!(x == x) || !(z == z)) return;
    minX = std::min(minX, x);
    maxX = std::max(maxX, x);
    minZ = std::min(minZ, z);
    maxZ = std::max(maxZ, z);
    if (net) chunks.insert(tileKey(gridIndex(x, CHUNK), gridIndex(z, CHUNK)));
    if (tile) tiles.insert(tileKey(gridIndex(x, TILE), gridIndex(z, TILE)));
  };
  for (const Op& o : d.ops) {
    const std::string& kind = !o.t.empty() ? o.t.k : o.k;
    const bool net = kind == "edge" || kind == "node" || kind == "signal";
    const bool tile = kind == "sign" || kind == "object" || kind == "tree" || kind == "parked";
    if (o.op == "hide") continue;
    // --- lane C (R5): a tile's heights changed ---
    if (isHeightOp(o)) {
      needs.insert("terrain");
      if (!o.t.tile.empty()) {
        tiles.insert(o.t.tile);
        const size_t bar = o.t.tile.find('_');
        if (bar != std::string::npos) {
          const double x0 = gridStart(std::atoi(o.t.tile.substr(0, bar).c_str()), TILE), z0 = gridStart(std::atoi(o.t.tile.substr(bar + 1).c_str()), TILE);
          point(x0, z0, false, false);
          point(x0 + TILE - 0.01, z0 + TILE - 0.01, false, false);
        }
      }
      continue;
    }
    // --- lane C (R5): end ---
    if (net) needs.insert("net");
    if (tile) needs.insert("tile-attr");
    // (R1: a road whose picture changes – a game that cannot make it anew still has the data)
    if (kind == "edge" && o.op == "set" && o.v.isObject())
      for (const auto& m : o.v.object)
        if (roadMemberShows(m.first)) needs.insert("regen-road");
    // (lane B: baked things – a building deleted is masked, one changed or new is made anew by the mesher; their tiles:
    // the one that lists the building's outline, the ones a patch of paint reaches into)
    const bool baked = kind == "building" || kind == "paint";
    // (lane F, B3: a collision shape, a thing's or a wall's collision switched – nothing of the picture changes)
    const bool coll = kind == "collider" || kind == "wall" || (o.op == "set" && o.v.isObject() && o.v.object.size() == 1 && o.v.at("col").isNumber());
    if (coll) needs.insert("collision");
    if (kind == "collider" || kind == "wall") {
      const std::string key = !o.t.tile.empty() ? o.t.tile : o.op == "add" && o.v.at("x").isNumber() && o.v.at("z").isNumber() ? tileKey(gridIndex(o.v.at("x").number, TILE), gridIndex(o.v.at("z").number, TILE)) : o.t.at.size() >= 2 ? tileKey(gridIndex(o.t.at[0], TILE), gridIndex(o.t.at[1], TILE)) : std::string();
      if (!key.empty()) tiles.insert(key);
    }
    if (baked && !(coll && kind == "building")) needs.insert(kind == "building" && (o.op == "set" || o.op == "add") ? "regen-bldg" : "mask-bldg");
    if (baked && !o.t.tile.empty()) tiles.insert(o.t.tile);
    if (kind == "building" && o.op == "add" && o.v.isObject() && o.v.at("tile").isString()) tiles.insert(o.v.at("tile").str);
    if (kind == "paint" && o.t.at.size() >= 2) {
      const double r = std::clamp(o.t.len, 0.0, 100.0);
      for (int ix = gridIndex(o.t.at[0] - r, TILE); ix <= gridIndex(o.t.at[0] + r, TILE); ix++)
        for (int iz = gridIndex(o.t.at[1] - r, TILE); iz <= gridIndex(o.t.at[1] + r, TILE); iz++) tiles.insert(tileKey(ix, iz));
    }
    // (lane A, R2: the network's structure changes the roads' picture; a new road and a new line reach where they lie)
    if (net && (o.op == "del" || o.op == "geom" || o.op == "split" || o.op == "join" || o.op == "weld" || o.op == "add")) needs.insert("regen-road");
    if (net && o.op == "add" && o.v.isObject() && o.v.at("p").isArray())
      for (size_t i = 0; i + 2 < o.v.at("p").array.size(); i += 3) point(o.v.at("p").array[i].asNum(), o.v.at("p").array[i + 2].asNum(), true, false);
    if (net && o.op == "geom")
      for (size_t i = 0; i + 2 < o.p.size(); i += 3) point(o.p[i], o.p[i + 2], true, false);
    if (kind == "building" && o.v.isObject() && o.v.at("p").isArray())
      for (size_t i = 0; i + 1 < o.v.at("p").array.size(); i += 2) point(o.v.at("p").array[i].asNum(), o.v.at("p").array[i + 1].asNum(), false, false);
    for (size_t i = 0; i + 1 < o.t.at.size(); i += 2) point(o.t.at[i], o.t.at[i + 1], net, tile || (baked && o.t.tile.empty()));
    if (o.v.isObject() && o.v.at("x").isNumber() && o.v.at("z").isNumber()) point(o.v.at("x").number, o.v.at("z").number, net, tile);
    // (lane H, N7: a world rule changes the roads' records; one of their picture needs them made anew)
    if (o.op == "rule") {
      needs.insert("net");
      if (o.k.rfind("gen.", 0) == 0 && o.k != "gen.lamps") needs.insert("regen-road");
      if (o.k == "gen.lamps") needs.insert("tile-attr");
    }
    // --- 2.6 lane g --- (a filling reaches every tile its outline does)
    if (o.op == "fill") {
      needs.insert("fill");
      for (size_t i = 0; i + 1 < o.p.size(); i += 2) point(o.p[i], o.p[i + 1], false, true);
    }
    // --- 2.6 lane g: end ---
    if (o.op == "area" && o.p.size() >= 6) {
      needs.insert("net");
      double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
      for (size_t i = 0; i + 1 < o.p.size(); i += 2) {
        point(o.p[i], o.p[i + 1], false, false);
        x0 = std::min(x0, o.p[i]);
        x1 = std::max(x1, o.p[i]);
        z0 = std::min(z0, o.p[i + 1]);
        z1 = std::max(z1, o.p[i + 1]);
      }
      // (every chunk the area reaches into – up to a few hundred; a larger one is found by its box)
      if ((x1 - x0) / CHUNK * ((z1 - z0) / CHUNK) < 400)
        for (int cx = gridIndex(x0, CHUNK); cx <= gridIndex(x1, CHUNK); cx++)
          for (int cz = gridIndex(z0, CHUNK); cz <= gridIndex(z1, CHUNK); cz++) chunks.insert(tileKey(cx, cz));
    }
  }
  d.box.clear();
  if (minX <= maxX) d.box = {std::floor(minX), std::floor(minZ), std::ceil(maxX), std::ceil(maxZ)};
  d.tiles.assign(tiles.begin(), tiles.end());
  d.chunks.assign(chunks.begin(), chunks.end());
  // (what the patch asked for beyond what is worked out here stays)
  for (const std::string& n : d.needs) needs.insert(n);
  // (B4: the assets its operations use – listed, and needed: an older game draws nothing for them)
  listAssets(d);
  if (d.assets.isArray() && !d.assets.array.empty()) needs.insert("assets");
  d.needs.assign(needs.begin(), needs.end());
}

}  // namespace fs::patch
