// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The admin's tool for the world editor's patches (docs/EDITOR.md 3.4–3.6):
 *
 *   patchtool apply --map DIR file.fspatch[.json] …    "apply a patch" in one command: check, then add – nothing
 *                                                       is added if an operation of any of the files is orphaned or
 *                                                       unsupported (--force: add all the same)
 *   patchtool check --map DIR file.fspatch[.json] …    what would happen to every operation on that map
 *                                                       (reads only the chunks and tiles the patches name;
 *                                                       exit 1 if an operation is orphaned or unsupported)
 *   patchtool add --map DIR file.fspatch[.json]         copies the patch to DIR/patches/ and lists it in
 *                                                       DIR/map.json ("patches": the last one applies last)
 *   patchtool remove --map DIR <patch id>               takes it off the list (the file stays)
 *   patchtool list --map DIR                            the patches the map lists
 *   patchtool merge A B … -o OUT [--title TEXT]        several patches as one (a new id; "merged" names the old ones),
 *                                                       in the order given, compacted
 *   patchtool refresh --map DIR file.fspatch[.json] [-o OUT]
 *                                                       the patch brought up to the map's build: every target that is
 *                                                       found – by its source ids or by where it is – gets the ref this
 *                                                       build has for it, and the patch names this build as its base;
 *                                                       what is not found keeps its ref (exit 1 if anything is orphaned)
 *   patchtool convert IN OUT                            *.json: the readable form; anything else: the container
 *   patchtool describe FILE                             works out box, tiles, chunks and needs, writes it back
 *   patchtool to-observed [--map DIR] FILE… [-o DIR]    2.4 (N6): the patches as the facts lists of the map's build
 *                                                       (observed-roads/-buildings/-facades/-trees/-terrain.json,
 *                                                       editor/observed.h) into DIR (default: here) – merged into the
 *                                                       lists already there; what they cannot say is printed (exit 1
 *                                                       if anything is left).  --map: the map the patches were made on
 *                                                       (the tiles' grids of heights, for the terrain)
 *
 * A region of map-assets instead of a map folder: `--assets DIR --region ID` in place of `--map DIR` (DIR: the folder
 * with regions.json).  The patch is copied to the region's folder (DIR/regions/ID/patches/) and listed in the
 * region's entry of regions.json – the region's own map.json, which a rebuild writes anew, stays as it is.
 *
 *   tools/t.sh patchtool apply --map /home/user/driving-simulator/public/map my.fspatch.json
 *   tools/t.sh patchtool check --map /home/user/driving-simulator/public/map my.fspatch.json
 */
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "editor/observed.h"
#include "patch/apply.h"
#include "patch/format.h"
#include "patch/refresh.h"
#include "world/mappart.h"
#include "world/tilefmt.h"
#include "world/worldjson.h"

using namespace fs;
using namespace fs::patch;

namespace {

bool readFile(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}

/** … gunzipped if it is gzipped */
bool readPlain(const std::string& path, Bytes& out) {
  if (!readFile(path, out)) return false;
  if (plat::isGzip(out)) out = plat::gunzip(out);
  return true;
}

bool writeFile(const std::string& path, const Bytes& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(out);
}

bool endsWith(const std::string& s, const char* end) { return s.size() >= std::strlen(end) && s.compare(s.size() - std::strlen(end), std::string::npos, end) == 0; }

bool load(const std::string& path, PatchDoc& doc) {
  Bytes bytes;
  std::string why;
  if (!readFile(path, bytes)) {
    std::fprintf(stderr, "patchtool: cannot read %s\n", path.c_str());
    return false;
  }
  if (!readPatch(bytes, doc, &why)) {
    std::fprintf(stderr, "patchtool: %s: %s\n", path.c_str(), why.c_str());
    return false;
  }
  return true;
}

/** JSON as JSON.stringify(value, null, 2) writes it (regions.json is kept that way). */
void pretty(const Json& v, std::string& out, const std::string& pad) {
  if (v.isArray()) {
    if (v.array.empty()) {
      out += "[]";
      return;
    }
    out += "[\n";
    for (size_t i = 0; i < v.array.size(); i++) {
      out += pad + "  ";
      pretty(v.array[i], out, pad + "  ");
      out += i + 1 < v.array.size() ? ",\n" : "\n";
    }
    out += pad + "]";
  } else if (v.isObject()) {
    if (v.object.empty()) {
      out += "{}";
      return;
    }
    out += "{\n";
    size_t i = 0;
    for (const auto& m : v.object) {
      out += pad + "  " + Json(m.first).stringify() + ": ";
      pretty(m.second, out, pad + "  ");
      out += ++i < v.object.size() ? ",\n" : "\n";
    }
    out += pad + "}";
  } else {
    out += v.stringify();
  }
}

/**
 * Where patches are listed: a map's own index (map.json of a map folder), or a region's entry in regions.json of
 * map-assets.  Either way the patch files lie in `dir`/patches/ and are named relative to `dir`, the map's folder.
 */
struct Index {
  /** the map's folder (map.json, w/, tiles/, patches/) */
  std::string dir;
  /** the file the list is in, its JSON, and – for regions.json – which region's entry */
  std::string path;
  Json json;
  std::string region;

  Json* holder() {
    if (region.empty()) return &json;
    if (!json.at("regions").isArray()) return nullptr;
    for (Json& e : json.object.find("regions")->array)
      if (e.at("id").asStr() == region) return &e;
    return nullptr;
  }
  bool write() const {
    std::string text;
    if (region.empty()) {
      text = json.stringify();
    } else {
      pretty(json, text, "");
      text += "\n";
    }
    return writeFile(path, Bytes(text.begin(), text.end()));
  }
};

/** The index the options name (false, and said why: it cannot be read). */
bool openIndex(const std::string& map, const std::string& assets, const std::string& region, Index& out) {
  Bytes bytes;
  if (!assets.empty()) {
    out.path = assets + "/regions.json";
    out.region = region;
    if (region.empty() || !readPlain(out.path, bytes) || !Json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), out.json) || !out.json.isObject()) {
      std::fprintf(stderr, "patchtool: %s cannot be read, or --region is missing\n", out.path.c_str());
      return false;
    }
    const Json* e = out.holder();
    if (!e) {
      std::fprintf(stderr, "patchtool: %s lists no region \"%s\"\n", out.path.c_str(), region.c_str());
      return false;
    }
    // (the region's folder: where its map.json is)
    const std::string mapPath = e->at("map").isString() && !e->at("map").str.empty() ? e->at("map").str : "regions/" + region + "/map.json";
    const size_t slash = mapPath.rfind('/');
    out.dir = assets + "/" + (slash == std::string::npos ? std::string() : mapPath.substr(0, slash));
    return true;
  }
  out.dir = map;
  out.path = map + "/map.json";
  if (!readPlain(out.path, bytes) || !Json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), out.json) || !out.json.isObject()) {
    std::fprintf(stderr, "patchtool: %s/map.json cannot be read (a map in pieces is needed)\n", map.c_str());
    return false;
  }
  return true;
}

bool readMapIndex(const std::string& dir, Json& index) {
  Bytes bytes;
  if (!readPlain(dir + "/map.json", bytes) || !Json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), index) || !index.isObject()) {
    std::fprintf(stderr, "patchtool: %s/map.json cannot be read (a map in pieces is needed)\n", dir.c_str());
    return false;
  }
  return true;
}

/**
 * What would happen to every operation of the patches on that map – printed.  `refreshed` (one file): the patch
 * with its refs written anew for this build is put there (patch/refresh.h).
 */
int check(const std::string& dir, const std::vector<std::string>& files, std::shared_ptr<PatchDoc>* refreshed = nullptr, const std::string& region = "") {
  Json index;
  if (!readMapIndex(dir, index)) return 2;
  PatchSet set;
  set.generated = index.at("meta").at("generated").asStr();
  std::vector<std::string> tiles, chunks;
  std::shared_ptr<const PatchDoc> first;
  for (const std::string& f : files) {
    auto doc = std::make_shared<PatchDoc>();
    if (!load(f, *doc)) return 2;
    describe(*doc);
    tiles.insert(tiles.end(), doc->tiles.begin(), doc->tiles.end());
    chunks.insert(chunks.end(), doc->chunks.begin(), doc->chunks.end());
    // (what it was traced from: the admin decides whether map data may be derived from that)
    if (doc->sources.isArray())
      for (const Json& s : doc->sources.array)
        std::printf("%s traced from \"%s\"%s%s – deriving map data: %s\n", doc->id.c_str(), s.at("name").asStr().c_str(), s.at("licence").asStr().empty() ? "" : ", licence ", s.at("licence").asStr().c_str(),
                    !s.at("derive").isBool() ? "not said" : s.at("derive").boolean ? "allowed" : "NOT allowed");
    if (!first) first = doc;
    set.add(std::move(doc));
  }
  // (for a refresh: what each operation's target is on this map)
  std::vector<std::pair<size_t, Ref>> found;
  if (refreshed)
    resolvedHook() = [&](const PatchDoc& d, size_t op, const Ref& now) {
      if (&d == first.get()) found.emplace_back(op, now);
    };
  for (const std::string& key : chunks) {
    Bytes bytes;
    WorldChunkJson chunk;
    if (!readPlain(dir + "/w/" + key + ".json.gz", bytes) || !parseWorldChunkJson(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), chunk)) {
      std::printf("chunk %s: not in the map\n", key.c_str());
      // (so that what belongs there is known to be missing)
      WorldChunkJson none;
      set.applyNet(none, key);
      continue;
    }
    set.applyNet(chunk, key);
  }
  for (const std::string& key : tiles) {
    Bytes bytes;
    if (!readPlain(dir + "/tiles/" + key + ".fsb", bytes)) {
      std::printf("tile %s: not in the map\n", key.c_str());
      continue;
    }
    try {
      UnpackedTile tile = unpackTile(std::move(bytes));
      set.applyTile(tile);
    } catch (const std::exception& err) {
      std::printf("tile %s: %s\n", key.c_str(), err.what());
    }
  }
  std::fputs(set.reportText().c_str(), stdout);
  if (refreshed && first) {
    resolvedHook() = nullptr;
    auto doc = std::make_shared<PatchDoc>(*first);
    const int changed = refreshRefs(*doc, found, region, set.generated, index.at("meta").at("patched").asStr());
    int refs = 0;
    for (const Op& o : doc->ops) refs += !o.t.empty() && o.t.p.empty() && o.t.k != "area";
    std::printf("%s: %d of %d refs written anew for the build %s\n", doc->id.c_str(), changed, refs, set.generated.c_str());
    *refreshed = std::move(doc);
  }
  return set.count(OpState::Orphaned) + set.count(OpState::Unsupported) > 0 ? 1 : 0;
}

int add(Index& ix, const std::string& file) {
  const std::string& dir = ix.dir;
  PatchDoc doc;
  Json* holder = ix.holder();
  if (!holder || !load(file, doc)) return 2;
  Json& index = *holder;
  describe(doc);
  const Bytes bytes = patchFile(doc);
  const std::string name = "patches/" + doc.id + patchFileEnding(doc);
  std::filesystem::create_directories(dir + "/patches");
  if (!writeFile(dir + "/" + name, bytes)) {
    std::fprintf(stderr, "patchtool: cannot write %s/%s\n", dir.c_str(), name.c_str());
    return 2;
  }
  Json entry = Json::makeObject();
  entry.set("file", Json(name));
  entry.set("id", Json(doc.id));
  entry.set("bytes", Json(static_cast<double>(bytes.size())));
  Json box = Json::makeArray();
  for (double v : doc.box) box.push(Json(v));
  entry.set("box", std::move(box));
  Json needs = Json::makeArray();
  for (const std::string& n : doc.needs) needs.push(Json(n));
  entry.set("needs", std::move(needs));
  entry.set("title", Json(doc.title));
  entry.set("on", Json(true));
  Json list = index.at("patches").isArray() ? index.at("patches") : Json::makeArray();
  bool put = false;
  for (Json& e : list.array) {
    if (e.at("id").asStr() == doc.id) {
      e = entry;
      put = true;
    }
  }
  if (!put) list.push(entry);
  index.set("patches", std::move(list));
  if (!ix.write()) return 2;
  std::printf("%s: %zu operations, listed in %s as %s%s\n", doc.id.c_str(), doc.ops.size(), ix.path.c_str(), name.c_str(), put ? " (replaced)" : "");
  return 0;
}

int removeOrList(Index& ix, const std::string& id) {
  Json* holder = ix.holder();
  if (!holder) return 2;
  Json& index = *holder;
  Json list = index.at("patches").isArray() ? index.at("patches") : Json::makeArray();
  if (id.empty()) {
    for (const Json& e : list.array)
      std::printf("%s  %s  %s  \"%s\"\n", e.at("on").isBool() && !e.at("on").boolean ? "off" : "on ", e.at("id").asStr().c_str(), e.at("file").asStr().c_str(), e.at("title").asStr().c_str());
    std::printf("%zu patch(es)\n", list.array.size());
    return 0;
  }
  const size_t before = list.array.size();
  std::erase_if(list.array, [&](const Json& e) { return e.at("id").asStr() == id; });
  if (list.array.size() == before) {
    std::fprintf(stderr, "patchtool: %s is not listed\n", id.c_str());
    return 1;
  }
  if (list.array.empty()) index.object.erase("patches");
  else index.set("patches", std::move(list));
  return ix.write() ? 0 : 2;
}

/** Several patches as one: the operations in the order given, what each one made keeps a name of its own (patch/refresh.h). */
int merge(const std::vector<std::string>& files, const std::string& out, const std::string& title) {
  std::vector<std::shared_ptr<const PatchDoc>> docs;
  for (const std::string& f : files) {
    auto d = std::make_shared<PatchDoc>();
    if (!load(f, *d)) return 2;
    docs.push_back(std::move(d));
  }
  std::vector<std::string> notes;
  const std::shared_ptr<PatchDoc> all = mergePatches(docs, title, &notes);
  if (!all) return 2;
  for (const std::string& n : notes) std::fprintf(stderr, "patchtool: %s\n", n.c_str());
  if (all->ops.size() > MAX_OPS) {
    std::fprintf(stderr, "patchtool: %zu operations – more than a patch may have (%zu)\n", all->ops.size(), MAX_OPS);
    return 1;
  }
  if (!writeFile(out, patchFile(*all))) return 2;
  std::printf("%s: %zu operations from %zu patches, written to %s\n", all->id.c_str(), all->ops.size(), files.size(), out.c_str());
  return 0;
}

/** (N6) the patches as the facts lists of the map's build, merged into those in `dir` */
int toObserved(const std::vector<std::string>& files, const std::string& map, const std::string& dir) {
  ed::ObservedMap m;
  if (!map.empty())
    m.header = [map](const std::string& key) -> std::optional<TileHeader> {
      Bytes b;
      if (key.empty() || !readPlain(map + "/" + tilePath(key), b)) return std::nullopt;
      try {
        return unpackTile(std::move(b)).header;
      } catch (const std::exception&) {
        return std::nullopt;
      }
    };
  size_t left = 0;
  std::map<std::string, Json> lists;
  for (const std::string& f : files) {
    PatchDoc doc;
    if (!load(f, doc)) return 2;
    const ed::ObservedFiles o = ed::toObserved(doc, m);
    std::printf("%s: %zu operation(s) into the lists\n", doc.id.c_str(), o.exported);
    for (const std::string& l : o.left) std::printf("  LEFT %s\n", l.c_str());
    left += o.left.size();
    for (const auto& [name, j] : o.files) lists[name] = ed::mergeObserved(name, lists[name], j);
  }
  for (const auto& [name, j] : lists) {
    const std::string path = (dir.empty() ? std::string(".") : dir) + "/" + name;
    Bytes had;
    Json old;
    if (readFile(path, had) && !Json::parse(std::string(had.begin(), had.end()), old)) {
      std::fprintf(stderr, "patchtool: %s is not JSON – not written\n", path.c_str());
      return 2;
    }
    const Json now = ed::mergeObserved(name, old, j);
    const std::string text = now.stringify() + "\n";
    if (!writeFile(path, Bytes(text.begin(), text.end()))) {
      std::fprintf(stderr, "patchtool: cannot write %s\n", path.c_str());
      return 2;
    }
    std::printf("written: %s\n", path.c_str());
  }
  return left > 0 ? 1 : 0;
}

int usage() {
  std::fputs("usage: patchtool apply [--force] WHERE FILE… | check WHERE FILE… | add WHERE FILE | remove WHERE ID | list WHERE |\n"
             "                 refresh WHERE FILE [-o OUT] | merge A B … -o OUT [--title TEXT] | convert IN OUT | describe FILE |\n"
             "                 to-observed [--map DIR] FILE… [-o DIR]\n"
             "       WHERE: --map DIR (a map folder with map.json)  or  --assets DIR --region ID (regions.json of map-assets)\n",
             stderr);
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> args;
  std::string map, assets, region, out, title;
  bool force = false;
  for (int i = 1; i < argc; i++) {
    if (!std::strcmp(argv[i], "--map") && i + 1 < argc) map = argv[++i];
    else if (!std::strcmp(argv[i], "--assets") && i + 1 < argc) assets = argv[++i];
    else if (!std::strcmp(argv[i], "--region") && i + 1 < argc) region = argv[++i];
    else if (!std::strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
    else if (!std::strcmp(argv[i], "--title") && i + 1 < argc) title = argv[++i];
    else if (!std::strcmp(argv[i], "--force")) force = true;
    else args.emplace_back(argv[i]);
  }
  if (args.empty()) return usage();
  const std::string cmd = args[0];
  args.erase(args.begin());
  if (cmd == "merge" && !out.empty() && !args.empty()) return merge(args, out, title);
  if (cmd == "to-observed" && !args.empty()) return toObserved(args, map, out);
  const bool where = !map.empty() || (!assets.empty() && !region.empty());
  if (where && (cmd == "check" || cmd == "apply" || cmd == "add" || cmd == "remove" || cmd == "list" || cmd == "refresh")) {
    Index ix;
    if (!openIndex(map, assets, region, ix)) return 2;
    if (cmd == "refresh" && args.size() == 1) {
      // the patch's refs written anew for this build of the map (what is found; the report says what is not)
      std::shared_ptr<PatchDoc> fresh;
      const int checked = check(ix.dir, args, &fresh, region);
      if (checked == 2 || !fresh) return 2;
      describe(*fresh);
      const std::string to = out.empty() ? args[0] : out;
      if (!writeFile(to, patchFile(*fresh))) {
        std::fprintf(stderr, "patchtool: cannot write %s\n", to.c_str());
        return 2;
      }
      std::printf("written to %s\n", to.c_str());
      return checked;
    }
    if (cmd == "check" && !args.empty()) return check(ix.dir, args);
    if (cmd == "apply" && !args.empty()) {
      // "apply a patch": what the applier would do with it is printed – and only what applies cleanly is listed
      const int checked = check(ix.dir, args);
      if (checked == 2) return 2;
      if (checked != 0 && !force) {
        std::fputs("patchtool: not added – operations are orphaned or unsupported (see above; --force adds all the same)\n", stderr);
        return 1;
      }
      for (const std::string& f : args) {
        const int r = add(ix, f);
        if (r != 0) return r;
      }
      return 0;
    }
    if (cmd == "add" && args.size() == 1) return add(ix, args[0]);
    if (cmd == "remove" && args.size() == 1) return removeOrList(ix, args[0]);
    if (cmd == "list" && args.empty()) return removeOrList(ix, "");
    return usage();
  }
  if ((cmd == "convert" && args.size() == 2) || (cmd == "describe" && args.size() == 1)) {
    PatchDoc doc;
    if (!load(args[0], doc)) return 2;
    if (cmd == "describe") describe(doc);
    const std::string& out = args.back();
    Bytes bytes;
    if (cmd == "describe" ? doc.sections.empty() : endsWith(out, ".json")) {
      if (!doc.sections.empty()) {
        std::fprintf(stderr, "patchtool: %s has binary sections – it cannot be written as JSON alone\n", args[0].c_str());
        return 1;
      }
      const std::string text = patchText(doc);
      bytes.assign(text.begin(), text.end());
    } else {
      bytes = packPatch(doc);
    }
    return writeFile(out, bytes) ? 0 : 2;
  }
  return usage();
}
