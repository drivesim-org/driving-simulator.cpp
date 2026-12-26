// SPDX-License-Identifier: AGPL-3.0-only
// LINK: world core platform
/**
 * Map packs (world/mappack.h, world/tarindex.h): where the files of a map.tar lie while it streams
 * past (tests/world/tarindex.test.ts of 1.7.7: every file found at its place in pieces of any size,
 * long names and pax headers, a broken archive told apart), the picked files put in order, and a
 * whole map stored from files (a split archive, a gzipped one, a loose file) – read back file by file,
 * as the game reads it, from the device's store.
 */
#include <zlib.h>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "core/js.h"
#include "platform/native/native.h"
#include "spatial/mappack.h"
#include "world/mappart.h"
#include "core/tarindex.h"

using namespace fs;

namespace {

using V = std::vector<uint8_t>;

V bytesOf(const std::string& s) { return V(s.begin(), s.end()); }

/** One header block of a ustar archive. */
V header(const std::string& name, size_t size, char type = '0', const std::string& prefix = "") {
  V h(512, 0);
  const auto put = [&h](const std::string& s, size_t at) { std::copy(s.begin(), s.end(), h.begin() + static_cast<long>(at)); };
  put(name, 0);
  put(std::string("0000644\0", 8), 100);
  put(std::string("0000000\0", 8), 108);
  put(std::string("0000000\0", 8), 116);
  put(padStart(toRadix(static_cast<int64_t>(size), 8), 11, '0') + std::string(1, '\0'), 124);
  put(std::string("00000000000\0", 12), 136);
  put(std::string(1, type), 156);
  put(std::string("ustar\0", 6), 257);
  put("00", 263);
  put(prefix, 345);
  int sum = 0;
  for (size_t i = 0; i < 512; i++) sum += i >= 148 && i < 156 ? 32 : h[i];
  put(padStart(toRadix(sum, 8), 6, '0') + std::string("\0 ", 2), 148);
  return h;
}

V pad(const V& b) {
  V out((b.size() + 511) / 512 * 512, 0);
  std::copy(b.begin(), b.end(), out.begin());
  return out;
}

void append(V& to, const V& b) { to.insert(to.end(), b.begin(), b.end()); }

struct Sample {
  V tar;
  std::map<std::string, V> files;
};

/** An archive of these files (with a long name and a pax header among them) – and the contents. */
Sample sample() {
  Sample s;
  append(s.tar, header("map/", 0, '5'));
  const auto add = [&s](const std::string& name, const V& data, const V& h) {
    append(s.tar, h);
    append(s.tar, pad(data));
    s.files[mapPath(name)] = data;
  };
  add("map/map.json", bytesOf("{\"meta\":{}}"), header("map/map.json", 11));
  V tile(1300);
  for (size_t i = 0; i < tile.size(); i++) tile[i] = static_cast<uint8_t>(i & 255);
  add("./map/tiles/270_458.fsb", tile, header("./map/tiles/270_458.fsb", tile.size()));
  add("map/empty.txt", {}, header("map/empty.txt", 0));
  // a name longer than 100 bytes: the GNU way …
  const std::string longName = "map/w/" + std::string(120, 'x') + ".json.gz";
  const V longData = bytesOf("long one");
  append(s.tar, header("././@LongLink", longName.size() + 1, 'L'));
  append(s.tar, pad(bytesOf(longName + std::string(1, '\0'))));
  add("map/w/cut-off-name", longData, header("map/w/cut-off-name", longData.size()));
  s.files.erase("w/cut-off-name");
  s.files[mapPath(longName)] = longData;
  // … and the pax way (with a size in the pax header)
  std::string paxName = "map/w/";
  for (int i = 0; i < 70; i++) paxName += "ü";
  paxName += ".bin";
  const auto rec = [](const std::string& k, const std::string& v) {
    const std::string body = " " + k + "=" + v + "\n";
    const size_t len = body.size();
    size_t n = len + 1;
    while (n != len + std::to_string(n).size()) n = len + std::to_string(n).size();
    return std::to_string(n) + body;
  };
  const V paxData(777, 7);
  const V pax = bytesOf(rec("path", paxName) + rec("size", std::to_string(paxData.size())));
  append(s.tar, header("PaxHeader", pax.size(), 'x'));
  append(s.tar, pad(pax));
  add("ignored-name", paxData, header("ignored-name", paxData.size()));
  s.files.erase("ignored-name");
  s.files[mapPath(paxName)] = paxData;
  // a ustar prefix
  add("tiles/1_2.fsb", bytesOf("prefixed"), header("1_2.fsb", 8, '0', "map/tiles"));
  append(s.tar, V(1024, 0));
  return s;
}

std::vector<TarIndexEntry> index(const V& tar, const std::function<size_t(size_t)>& piece, double base = 0) {
  std::vector<TarIndexEntry> found;
  TarIndexer ix([&found](const TarIndexEntry& e) { found.push_back(e); }, base);
  for (size_t i = 0; i < tar.size();) {
    const size_t n = std::min(std::max<size_t>(1, piece(i)), tar.size() - i);
    ix.push(tar.data() + i, n);
    i += n;
  }
  ix.finish();
  assert(ix.pos == base + static_cast<double>(tar.size()) && "every byte counted");
  return found;
}

void tarIndex() {
  assert(mapPath("./map/tiles/a.fsb") == "tiles/a.fsb");
  assert(mapPath("/map/map.json") == "map.json");
  assert(mapPath("map.json") == "map.json");

  const Sample s = sample();
  uint64_t seed = 7;
  const auto random = [&seed] {
    seed = (seed * 1103515245 + 12345) % 2147483648ULL;
    return static_cast<double>(seed) / 2147483648.0;
  };
  const std::vector<std::function<size_t(size_t)>> pieces = {
      [&s](size_t) { return s.tar.size(); }, [](size_t) { return size_t(1); }, [](size_t) { return size_t(511); }, [](size_t) { return size_t(513); },
      [&random](size_t) { return size_t(1 + static_cast<size_t>(random() * 3000)); }};
  for (const auto& piece : pieces) {
    const double base = 1000;
    const std::vector<TarIndexEntry> found = index(s.tar, piece, base);
    assert(found.size() == s.files.size());
    for (const TarIndexEntry& e : found) {
      auto want = s.files.find(e.path);
      assert(want != s.files.end() && "an unexpected file");
      assert(e.size == static_cast<double>(want->second.size()));
      const size_t at = static_cast<size_t>(e.offset - base);
      assert(V(s.tar.begin() + static_cast<long>(at), s.tar.begin() + static_cast<long>(at + want->second.size())) == want->second);
    }
  }
  // an archive cut short, or something that is no archive, is told apart
  bool threw = false;
  try {
    index(V(s.tar.begin(), s.tar.begin() + 2000), [](size_t) { return size_t(300); });
  } catch (const TarError&) {
    threw = true;
  }
  assert(threw);
  threw = false;
  std::string junk;
  for (int i = 0; i < 100; i++) junk += "<!doctype html>";
  try {
    index(bytesOf(junk), [](size_t) { return size_t(64); });
  } catch (const TarError&) {
    threw = true;
  }
  assert(threw);
}

V gzip(const V& in) {
  z_stream zs{};
  assert(deflateInit2(&zs, 6, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
  V out(deflateBound(&zs, in.size()) + 64);
  zs.next_in = const_cast<Bytef*>(in.data());
  zs.avail_in = static_cast<uInt>(in.size());
  zs.next_out = out.data();
  zs.avail_out = static_cast<uInt>(out.size());
  assert(deflate(&zs, Z_FINISH) == Z_STREAM_END);
  out.resize(zs.total_out);
  deflateEnd(&zs);
  return out;
}

plat::ChosenFile chosen(const std::string& name, double size) {
  plat::ChosenFile f;
  f.name = name;
  f.size = size;
  f.url = "blob:" + name;
  return f;
}

void sources() {
  // the map first (its parts in the order of their numbers), other archives after it, loose files last
  const std::vector<PackSource> s = packSources({chosen("timetable (2).json.gz", 1), chosen("tiles-patch.tar", 1), chosen("map.tar.01", 1), chosen("map.tar.00 (1)", 1),
                                                 chosen("extra.tgz", 1)});
  assert(s.size() == 4);
  assert(s[0].kind == "tar" && s[0].files.size() == 2 && s[0].files[0].name == "map.tar.00 (1)" && s[0].files[1].name == "map.tar.01" && !s[0].gzip);
  assert(s[1].kind == "tar" && s[1].files[0].name == "extra.tgz" && s[1].gzip);
  assert(s[2].kind == "tar" && s[2].files[0].name == "tiles-patch.tar" && !s[2].gzip);
  assert(s[3].kind == "file" && s[3].path == "timetable.json.gz");
  assert(!missingPart(s));
  assert(missingPart(packSources({chosen("map.tar.00", 1), chosen("map.tar.02", 1)})) == std::string("map.tar.01"));
  assert(missingPart(packSources({chosen("map.tar.01", 1)})) == std::string("map.tar.00"));
}

/** a whole map stored from files, and read back */
void storing() {
  // the map: a split archive (map.tar.00, .01), a gzipped patch archive that wins where it holds the same file, a loose file
  std::vector<TarFile> mapFiles = {{"map/map.json", bytesOf(R"({"meta":{"name":"Testkarte","generated":"2026-12-01T10:00:00Z"}})")},
                                   {"map/tiles/1_1.fsb", V(20000, 1)},
                                   {"map/tiles/1_2.fsb", V(9000000, 2)},
                                   {"map/net.bin.gz", gzip(V(3000, 9))}};
  const V tar = writeTar(mapFiles);
  const size_t half = tar.size() / 2 + 77;
  const V patch = gzip(writeTar({{"tiles/1_1.fsb", V(500, 5)}}));
  const V loose = bytesOf("[1,2,3]");
  plat::native::filesToPick = {{"map.tar.01", V(tar.begin() + static_cast<long>(half), tar.end())},
                               {"map.tar.00", V(tar.begin(), tar.begin() + static_cast<long>(half))},
                               {"tiles-patch.tar.gz", patch},
                               {"timetable.json", loose}};
  std::vector<plat::ChosenFile> files = plat::native::wait(plat::pickFiles("", false, 0, ""));
  assert(files.size() == 4 && files[0].bytes.empty() && files[1].size == static_cast<double>(half));
  std::vector<double> seen;
  const PackInfo info = plat::native::wait(importMapPack(files, [&seen](double read, double) { seen.push_back(read); }));
  assert(info.map == std::string("Testkarte (2026-12-01)"));
  assert(info.files == 5);
  assert(info.pieces == static_cast<int>(std::ceil(info.size / PACK_PIECE)) && info.pieces >= 2 && "more than one piece: files are read across them");
  assert(info.name == "map.tar (2), tiles-patch.tar.gz, timetable.json");
  assert(!seen.empty() && seen.back() == static_cast<double>(tar.size() + patch.size() + loose.size()));
  // listed, and read back file by file
  const std::vector<PackInfo> packs = plat::native::wait(listMapPacks());
  assert(packs.size() == 1 && packs[0].id == info.id);
  assert(plat::native::wait(useMapPack(info.id, "https://example.org/map/")));
  const std::shared_ptr<MapPack> pack = activeMapPack();
  assert(pack && pack->info.id == info.id);
  assert(*plat::native::wait(pack->file("tiles/1_1.fsb")) == V(500, 5) && "the patch archive wins");
  assert(*plat::native::wait(pack->file("tiles/1_2.fsb")) == V(9000000, 2) && "a file across two pieces");
  assert(*plat::native::wait(pack->file("timetable.json")) == loose);
  assert(*plat::native::wait(pack->file("net.bin.gz")) == mapFiles[3].data && "gzip stays gzip");
  // through mapFetch, as the game asks: the map's addresses from the pack (404 for what it has not), others from the network
  plat::Request q;
  q.url = "https://example.org/map/tiles/1_2.fsb?v=3";
  const plat::Response r = plat::native::wait(mapFetch(q));
  assert(r.status == 200 && r.body.size() == 9000000);
  q.url = "https://example.org/map/tiles/9_9.fsb";
  assert(plat::native::wait(mapFetch(q)).status == 404);
  // removed: gone, and the map comes from the site again
  plat::native::wait(removeMapPack(info.id));
  assert(plat::native::wait(listMapPacks()).empty());
  assert(!plat::native::wait(useMapPack(info.id, "https://example.org/map/")) && !activeMapPack());

  // what cannot be stored says why – and leaves nothing behind
  const auto fails = [](std::vector<std::pair<std::string, Bytes>> given, const std::string& key) {
    plat::native::filesToPick = std::move(given);
    std::vector<plat::ChosenFile> chosenNow = plat::native::wait(plat::pickFiles("", false, 0, ""));
    std::string got;
    try {
      plat::native::wait(importMapPack(chosenNow, nullptr));
    } catch (const MapPackError& e) {
      got = e.key;
    }
    assert(got == key);
    assert(plat::native::wait(listMapPacks()).empty());
    assert(plat::native::wait(plat::blobs().keys("maps/")).empty());
  };
  fails({{"timetable.json", loose}}, "mapPack.err.noTar");
  fails({{"map.tar.01", tar}}, "mapPack.err.part");
  fails({{"map.tar", bytesOf(std::string(4000, 'x'))}}, "mapPack.err.notTar");
  fails({{"map.tar", writeTar({{"tiles/1_1.fsb", V(10, 1)}})}}, "mapPack.err.notMap");
  fails({{"map.tar", V(tar.begin(), tar.begin() + 3000)}}, "mapPack.err.notTar");
  plat::native::storageRoom = plat::StorageRoom{1000, 2000};
  fails({{"map.tar", tar}}, "mapPack.err.space");
  plat::native::storageRoom.reset();
  // cancelled on the way
  plat::native::filesToPick = {{"map.tar", tar}};
  std::vector<plat::ChosenFile> picked = plat::native::wait(plat::pickFiles("", false, 0, ""));
  auto cancelled = std::make_shared<bool>(false);
  std::string got;
  try {
    plat::native::wait(importMapPack(picked, [cancelled](double, double) { *cancelled = true; }, cancelled));
  } catch (const MapPackError& e) {
    got = e.key;
  }
  assert(got == "mapPack.err.cancelled");
  assert(plat::native::wait(plat::blobs().keys("maps/")).empty());
}

}  // namespace

int main() {
  tarIndex();
  sources();
  storing();
  std::puts("mappack_test: ok");
  return 0;
}
