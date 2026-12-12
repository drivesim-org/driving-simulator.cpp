// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/patchpart.ts, src/world/tileversions.ts, the net diff of src/game/app.ts @ v1.7.7
/**
 * Implementation of POSIX ustar packing/unpacking (`writeTar`/`readTar`), zlib level-9 gzip
 * (`gzipBytes`), part selection (`parseParts`/`choosePart`), `MapPart` lazy codec decoding,
 * `PartFiles` overlay with `NetDiff` patching, and `openMapPart()` path-safety checks.
 */
#include "world/mappart.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <utility>

#include "world/netdiff.h"
#include "world/netfile.h"

namespace fs {

namespace {

constexpr size_t BLOCK = 512;
/** the entry of a part that says what it is (patchpart.ts MANIFEST) */
const char* const MANIFEST = "manifest.json";

void octal(uint8_t* at, size_t width, uint64_t v) {
  // (width - 1 digits and a NUL, as ustar writes them)
  std::string digits(width - 1, '0');
  for (size_t i = width - 1; i-- > 0 && v > 0; v >>= 3) digits[i] = static_cast<char>('0' + (v & 7));
  std::memcpy(at, digits.data(), width - 1);
  at[width - 1] = 0;
}

uint64_t readOctal(const uint8_t* at, size_t width) {
  uint64_t v = 0;
  size_t i = 0;
  while (i < width && (at[i] == ' ' || at[i] == 0)) i++;
  for (; i < width && at[i] >= '0' && at[i] <= '7'; i++) v = v * 8 + static_cast<uint64_t>(at[i] - '0');
  return v;
}

std::string field(const uint8_t* at, size_t width) {
  size_t n = 0;
  while (n < width && at[n] != 0) n++;
  return std::string(reinterpret_cast<const char*>(at), n);
}

bool endsWithText(const std::string& s, const char* end) {
  const size_t n = std::strlen(end);
  return s.size() >= n && s.compare(s.size() - n, n, end) == 0;
}

/** a map file a part holds (not a tile): a chunk of the network, the net, any other file of the map folder by its path */
bool isMapPath(const std::string& p) { return p.find('/') != std::string::npos || p.find('.') != std::string::npos; }

std::string choiceStore;

}  // namespace

/**
 * Serialize `files` into an uncompressed POSIX ustar archive (512-byte header blocks,
 * ustar `prefix/name` split for paths > 99 chars, 512-byte payload padding, and two
 * trailing zero EOF blocks).
 */
Bytes writeTar(const std::vector<TarFile>& files) {
  Bytes out;
  for (const TarFile& f : files) {
    uint8_t h[BLOCK] = {};
    std::string name = f.path, prefix;
    if (name.size() > 99) {
      const size_t cut = name.rfind('/', 154);
      if (cut != std::string::npos && name.size() - cut - 1 <= 99) {
        prefix = name.substr(0, cut);
        name = name.substr(cut + 1);
      }
    }
    std::memcpy(h, name.data(), std::min<size_t>(name.size(), 100));
    octal(h + 100, 8, 0644);
    octal(h + 108, 8, 0);
    octal(h + 116, 8, 0);
    octal(h + 124, 12, f.data.size());
    octal(h + 136, 12, 0);
    h[156] = '0';
    std::memcpy(h + 257, "ustar", 6);
    h[263] = '0';
    h[264] = '0';
    std::memcpy(h + 345, prefix.data(), std::min<size_t>(prefix.size(), 155));
    // the checksum: the sum of the header's bytes with its own field as spaces
    std::memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (uint8_t b : h) sum += b;
    octal(h + 148, 7, sum);
    h[155] = ' ';
    out.insert(out.end(), h, h + BLOCK);
    out.insert(out.end(), f.data.begin(), f.data.end());
    out.resize(out.size() + (BLOCK - f.data.size() % BLOCK) % BLOCK, 0);
  }
  out.resize(out.size() + 2 * BLOCK, 0);
  return out;
}

/**
 * Scan an in-memory tar buffer into `TarEntry{path, offset, size}` descriptors without copying
 * payloads. Supports V7/ustar `prefix/name` and GNU `'L'` long-name extensions; stops cleanly
 * on the first all-zero block or any truncated entry running past `tar.size()`.
 */
std::vector<TarEntry> readTar(const Bytes& tar) {
  std::vector<TarEntry> out;
  std::string longName;
  size_t at = 0;
  while (at + BLOCK <= tar.size()) {
    const uint8_t* h = tar.data() + at;
    bool zero = true;
    for (size_t i = 0; i < BLOCK && zero; i++) zero = h[i] == 0;
    if (zero) break;
    const size_t size = static_cast<size_t>(readOctal(h + 124, 12));
    const char type = static_cast<char>(h[156]);
    const size_t body = at + BLOCK;
    if (body + size > tar.size()) break;
    if (type == 'L') {
      // (GNU: the name of the next entry, too long for its header)
      longName = field(tar.data() + body, size);
    } else if (type == '0' || type == 0) {
      std::string name = field(h, 100);
      const std::string prefix = std::memcmp(h + 257, "ustar", 5) == 0 ? field(h + 345, 155) : std::string();
      if (!prefix.empty()) name = prefix + "/" + name;
      if (!longName.empty()) name = longName;
      longName.clear();
      // (a tar made in a folder: "./w/50_49.json.gz")
      while (name.rfind("./", 0) == 0) name.erase(0, 2);
      out.push_back(TarEntry{name, body, size});
    } else {
      longName.clear();
    }
    at = body + (size + BLOCK - 1) / BLOCK * BLOCK;
  }
  return out;
}

Bytes gzipBytes(const Bytes& plain) {
  z_stream zs{};
  if (deflateInit2(&zs, 9, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) return {};
  Bytes out(deflateBound(&zs, static_cast<uLong>(plain.size())) + 32);
  zs.next_in = const_cast<Bytef*>(plain.data());
  zs.avail_in = static_cast<uInt>(plain.size());
  zs.next_out = out.data();
  zs.avail_out = static_cast<uInt>(out.size());
  const int rc = deflate(&zs, Z_FINISH);
  const size_t n = zs.total_out;
  deflateEnd(&zs);
  if (rc != Z_STREAM_END) return {};
  out.resize(n);
  return out;
}

std::string parsePartType(const std::string& type0) {
  std::string t;
  for (char c : type0)
    if (c != ' ' && c != '\t') t += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  if (t == "base" || t == "b" || t == "original") return "base";
  if (t == "unstable" || t == "dev" || t == "test" || t == "experimental") return "unstable";
  // ('modified', 'stable', 'patch', 'release', '' and anything unknown)
  return "modified";
}

std::vector<PartEntry> parseParts(const Json& parts) {
  std::vector<PartEntry> out;
  if (!parts.isArray()) return out;
  const auto strings = [](const Json& a) {
    std::vector<std::string> v;
    if (a.isArray())
      for (const Json& s : a.array)
        if (s.isString()) v.push_back(s.str);
    return v;
  };
  for (const Json& f : parts.array) {
    if (!f.isObject()) continue;
    const double n = f.at("n").isNumber() ? f.at("n").number : f.at("n").asNum();
    if (!(n == n) || !f.at("file").isString() || f.at("file").str.empty()) continue;
    PartEntry e;
    e.n = static_cast<int>(n);
    e.file = f.at("file").str;
    e.type = parsePartType(f.at("type").asStr());
    e.codec = f.at("codec").asStr();
    e.tiles = strings(f.at("tiles"));
    e.maps = strings(f.at("maps"));
    e.title = f.at("title").asStr();
    e.patches = strings(f.at("patches"));
    out.push_back(std::move(e));
  }
  std::stable_sort(out.begin(), out.end(), [](const PartEntry& a, const PartEntry& b) { return a.n < b.n; });
  return out;
}

Json partEntryJson(const PartEntry& e) {
  Json j = Json::makeObject();
  j.set("n", e.n);
  j.set("file", e.file);
  j.set("type", e.type);
  if (!e.codec.empty()) j.set("codec", e.codec);
  if (!e.title.empty()) j.set("title", e.title);
  const auto list = [](const std::vector<std::string>& v) {
    Json a = Json::makeArray();
    for (const std::string& s : v) a.push(s);
    return a;
  };
  j.set("tiles", list(e.tiles));
  j.set("maps", list(e.maps));
  if (!e.patches.empty()) j.set("patches", list(e.patches));
  return j;
}

const PartEntry* choosePart(const std::vector<PartEntry>& parts, const std::string& choice) {
  if (choice == "base") return nullptr;
  if (!choice.empty() && choice != "modified" && choice != "unstable") {
    char* end = nullptr;
    const long n = std::strtol(choice.c_str(), &end, 10);
    if (end && *end == 0)
      for (const PartEntry& p : parts)
        if (p.n == n) return &p;
  }
  const std::string kind = choice == "unstable" ? "unstable" : "modified";
  const PartEntry* best = nullptr;
  for (const PartEntry& p : parts)
    if (p.type == kind) best = &p;
  return best;
}

void setPartChoice(std::string choice) { choiceStore = std::move(choice); }
const std::string& partChoice() { return choiceStore; }

Json bakeInfoJson(const BakeInfo& b) {
  Json j = Json::makeObject();
  j.set("generated", b.generated);
  if (b.over) j.set("over", b.over);
  Json p = Json::makeArray();
  for (const std::string& id : b.patches) p.push(id);
  j.set("patches", std::move(p));
  const auto ints = [](const std::vector<int>& v) {
    Json a = Json::makeArray();
    for (int i : v) a.push(i);
    return a;
  };
  j.set("edges", ints(b.edges));
  j.set("gone", ints(b.gone));
  if (b.nodes > 0) j.set("nodes", b.nodes);
  if (b.edgesCount > 0) j.set("edgeCount", b.edgesCount);
  j.set("structure", b.structure);
  if (b.places > 0) j.set("places", b.places);
  return j;
}

BakeInfo bakeInfoOf(const Json& j) {
  BakeInfo b;
  if (!j.isObject()) return b;
  b.generated = j.at("generated").asStr();
  b.over = static_cast<int>(j.at("over").isNumber() ? j.at("over").number : 0);
  for (const Json& s : j.at("patches").array)
    if (s.isString()) b.patches.push_back(s.str);
  for (const Json& v : j.at("edges").array)
    if (v.isNumber()) b.edges.push_back(static_cast<int>(v.number));
  for (const Json& v : j.at("gone").array)
    if (v.isNumber()) b.gone.push_back(static_cast<int>(v.number));
  if (j.at("nodes").isNumber()) b.nodes = static_cast<int>(j.at("nodes").number);
  if (j.at("edgeCount").isNumber()) b.edgesCount = static_cast<int>(j.at("edgeCount").number);
  b.structure = j.at("structure").isBool() && j.at("structure").boolean;
  if (j.at("places").isNumber()) b.places = static_cast<int>(j.at("places").number);
  return b;
}

std::shared_ptr<MapPart> MapPart::fromBytes(int n, std::string name, Bytes bytes) {
  std::vector<TarEntry> entries = readTar(bytes);
  if (entries.empty()) return nullptr;
  auto part = std::make_shared<MapPart>();
  part->n = n;
  part->name = std::move(name);
  for (TarEntry& e : entries) part->entries_[e.path] = e;
  part->bytes_ = std::move(bytes);
  // the manifest, if it names the codecs (one that is not readable JSON: every entry is sniffed)
  if (const auto m = part->entries_.find(MANIFEST); m != part->entries_.end()) {
    Json j;
    const std::string_view text(reinterpret_cast<const char*>(part->bytes_.data() + m->second.offset), m->second.size);
    if (Json::parse(text, j) && j.isObject()) part->manifest = std::move(j);
  }
  const Json& man = part->manifest;
  part->type = parsePartType(man.at("type").asStr());
  part->bake = bakeInfoOf(man.at("bake"));
  for (const char* list : {"tiles", "maps"})
    if (man.at(list).isObject())
      for (const auto& [path, codec] : man.at(list).object) part->codecs_[std::string(path)] = codec.asStr();
  // the tiles: the manifest's list, or every entry that is not the manifest or a map file
  if (man.at("tiles").isObject() && !man.at("tiles").object.empty()) {
    for (const auto& [key, codec] : man.at("tiles").object)
      if (part->entries_.count(std::string(key))) part->tiles_.emplace_back(key);
  } else {
    for (const auto& [path, e] : part->entries_)
      if (path != MANIFEST && !isMapPath(path)) part->tiles_.push_back(path);
  }
  if (man.at("maps").isObject() && !man.at("maps").object.empty()) {
    for (const auto& [path, codec] : man.at("maps").object)
      if (part->entries_.count(std::string(path))) part->maps_.emplace_back(path);
  } else {
    for (const auto& [path, e] : part->entries_)
      if (path != MANIFEST && isMapPath(path)) part->maps_.push_back(path);
  }
  return part;
}

bool MapPart::hasTile(const std::string& key) const { return std::find(tiles_.begin(), tiles_.end(), key) != tiles_.end(); }
bool MapPart::hasMap(const std::string& path) const { return std::find(maps_.begin(), maps_.end(), path) != maps_.end(); }

std::optional<Bytes> MapPart::stored(const std::string& path, std::string* codec) const {
  const auto it = entries_.find(path);
  if (it == entries_.end()) return std::nullopt;
  if (codec) {
    const auto c = codecs_.find(path);
    *codec = c == codecs_.end() ? std::string() : c->second;
  }
  return Bytes(bytes_.begin() + static_cast<long>(it->second.offset), bytes_.begin() + static_cast<long>(it->second.offset + it->second.size));
}

std::optional<Bytes> MapPart::file(const std::string& path) const {
  std::string codec;
  std::optional<Bytes> raw = stored(path, &codec);
  if (!raw) return std::nullopt;
  // (tarcodecs.ts: the manifest's codec, or sniffed – gzip by its magic number, anything else as it is)
  if (codec == "gzip" || ((codec.empty() || codec == "identity") && plat::isGzip(*raw))) {
    Bytes plain = plat::gunzip(*raw);
    if (plain.empty() && raw->size() > 20) {
      plat::warn("[part] " + name + ": " + path + " is not gzip");
      return std::nullopt;
    }
    return plain;
  }
  if (codec.empty() || codec == "identity" || codec == "none" || codec == "raw") return raw;
  plat::warn("[part] " + name + ": " + path + " is stored as '" + codec + "', which this game cannot decode");
  return std::nullopt;
}

std::string tilePath(const std::string& key) { return "tiles/" + key + ".fsb"; }

std::string tileKeyOfPath(const std::string& path0) {
  std::string path = path0.substr(0, path0.find_first_of("?#"));
  const size_t slash = path.rfind("tiles/");
  if (slash == std::string::npos || !endsWithText(path, ".fsb")) return "";
  return path.substr(slash + 6, path.size() - slash - 6 - 4);
}

/**
 * Overlay lookup for `PartFiles`: serves tiles and map files held by `part_`, delegating
 * misses to `base_`. When `path == "net.bin.gz"` contains a `NetDiff`, fetches the base net,
 * applies the diff after structural fingerprint verification, and returns the repacked `FSB1`
 * net (falling back safely to base if the diff does not match).
 */
Task<std::optional<Bytes>> PartFiles::bytes(std::string path) {
  const std::string key = tileKeyOfPath(path);
  if (!key.empty() && part_->hasTile(key)) co_return part_->file(key);
  if (!part_->hasMap(path)) co_return co_await base_->bytes(std::move(path));
  std::optional<Bytes> mine = part_->file(path);
  if (!mine) co_return co_await base_->bytes(std::move(path));
  // the net of a part is a diff over the map's own (app.ts): read the base, bypassing the part, and apply it
  if (path == "net.bin.gz") {
    if (std::optional<NetDiff> diff = unpackNetDiff(*mine)) {
      std::optional<Bytes> base = co_await base_->bytes(path);
      if (!base) co_return std::nullopt;
      const Bytes kept = *base;
      try {
        co_return packNet(applyNetDiff(unpackNet(std::move(*base)), *diff));
      } catch (const std::exception& e) {
        // (made against another network: the map's own net)
        plat::warn(std::string("[part] the net diff of ") + part_->name + " is not applied: " + e.what());
      }
      co_return kept;
    }
  }
  co_return mine;
}

std::function<Task<plat::Response>(std::string url)> partTileFetch(std::shared_ptr<const MapPart> part, std::function<Task<plat::Response>(std::string url)> next) {
  return [part, next](std::string url) -> Task<plat::Response> {
    const std::string key = tileKeyOfPath(url);
    if (!key.empty() && part->hasTile(key)) {
      if (std::optional<Bytes> b = part->file(key)) {
        plat::Response res;
        res.status = 200;
        res.body = std::move(*b);
        co_await plat::sleep(0);
        co_return res;
      }
    }
    co_return co_await (next ? next(std::move(url)) : plat::fetch(std::move(url)));
  };
}

Task<std::shared_ptr<MapPart>> openMapPart(std::shared_ptr<MapFiles> files, Json index, std::string choice) {
  const std::vector<PartEntry> parts = parseParts(index.at("parts"));
  const PartEntry* chosen = choosePart(parts, choice);
  if (!chosen) co_return nullptr;
  const PartEntry entry = *chosen;
  // (a path that would lead out of the map's folder is none)
  if (entry.file.find("..") != std::string::npos || entry.file.empty() || entry.file[0] == '/') {
    plat::warn("[part] " + entry.file + ": not a file of the map's folder – the map is used without it");
    co_return nullptr;
  }
  std::optional<Bytes> bytes = co_await files->bytes(entry.file);
  if (!bytes) {
    plat::warn("[part] " + entry.file + " is listed in the map's index and is not there – the map is used without it");
    co_return nullptr;
  }
  std::shared_ptr<MapPart> part = MapPart::fromBytes(entry.n, entry.file, std::move(*bytes));
  if (!part) {
    plat::warn("[part] " + entry.file + " is not a tar – the map is used without it");
    co_return nullptr;
  }
  // (the index says what kind it is; the manifest only where the index does not)
  part->type = entry.type;
  plat::log("[part] " + entry.file + " (" + entry.type + " " + std::to_string(entry.n) + "): " + std::to_string(part->tiles().size()) + " tiles, " +
            std::to_string(part->maps().size()) + " map files");
  co_return part;
}

}  // namespace fs
