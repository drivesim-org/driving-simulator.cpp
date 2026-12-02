// SPDX-License-Identifier: AGPL-3.0-only
// LINK: patch world core platform geo
/**
 * The admin's tool for the world editor's patches (docs/EDITOR.md 3.4–3.6):
 *
 *   patchtool check --map DIR file.fspatch[.json] …    what would happen to every operation on that map
 *                                                       (reads only the chunks and tiles the patches name;
 *                                                       exit 1 if an operation is orphaned or unsupported)
 *   patchtool add --map DIR file.fspatch[.json]         copies the patch to DIR/patches/ and lists it in
 *                                                       DIR/map.json ("patches": the last one applies last)
 *   patchtool remove --map DIR <patch id>               takes it off the list (the file stays)
 *   patchtool list --map DIR                            the patches the map lists
 *   patchtool convert IN OUT                            *.json: the readable form; anything else: the container
 *   patchtool describe FILE                             works out box, tiles, chunks and needs, writes it back
 *
 *   tools/t.sh patchtool check --map /home/user/driving-simulator/public/map my.fspatch.json
 */
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "patch/apply.h"
#include "patch/format.h"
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

bool readMapIndex(const std::string& dir, Json& index) {
  Bytes bytes;
  if (!readPlain(dir + "/map.json", bytes) || !Json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), index) || !index.isObject()) {
    std::fprintf(stderr, "patchtool: %s/map.json cannot be read (a map in pieces is needed)\n", dir.c_str());
    return false;
  }
  return true;
}

bool writeMapIndex(const std::string& dir, const Json& index) {
  const std::string text = index.stringify();
  return writeFile(dir + "/map.json", Bytes(text.begin(), text.end()));
}

int check(const std::string& dir, const std::vector<std::string>& files) {
  Json index;
  if (!readMapIndex(dir, index)) return 2;
  PatchSet set;
  set.generated = index.at("meta").at("generated").asStr();
  std::vector<std::string> tiles, chunks;
  for (const std::string& f : files) {
    auto doc = std::make_shared<PatchDoc>();
    if (!load(f, *doc)) return 2;
    describe(*doc);
    tiles.insert(tiles.end(), doc->tiles.begin(), doc->tiles.end());
    chunks.insert(chunks.end(), doc->chunks.begin(), doc->chunks.end());
    set.add(std::move(doc));
  }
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
  return set.count(OpState::Orphaned) + set.count(OpState::Unsupported) > 0 ? 1 : 0;
}

int add(const std::string& dir, const std::string& file) {
  Json index;
  PatchDoc doc;
  if (!readMapIndex(dir, index) || !load(file, doc)) return 2;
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
  if (!writeMapIndex(dir, index)) return 2;
  std::printf("%s: %zu operations, listed in %s/map.json as %s%s\n", doc.id.c_str(), doc.ops.size(), dir.c_str(), name.c_str(), put ? " (replaced)" : "");
  return 0;
}

int removeOrList(const std::string& dir, const std::string& id) {
  Json index;
  if (!readMapIndex(dir, index)) return 2;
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
  return writeMapIndex(dir, index) ? 0 : 2;
}

int usage() {
  std::fputs("usage: patchtool check --map DIR FILE… | add --map DIR FILE | remove --map DIR ID | list --map DIR | convert IN OUT | describe FILE\n", stderr);
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> args;
  std::string map;
  for (int i = 1; i < argc; i++) {
    if (!std::strcmp(argv[i], "--map") && i + 1 < argc) map = argv[++i];
    else args.emplace_back(argv[i]);
  }
  if (args.empty()) return usage();
  const std::string cmd = args[0];
  args.erase(args.begin());
  if (cmd == "check" && !map.empty() && !args.empty()) return check(map, args);
  if (cmd == "add" && !map.empty() && args.size() == 1) return add(map, args[0]);
  if (cmd == "remove" && !map.empty() && args.size() == 1) return removeOrList(map, args[0]);
  if (cmd == "list" && !map.empty() && args.empty()) return removeOrList(map, "");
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
