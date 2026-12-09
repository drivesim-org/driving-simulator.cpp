// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.3 (T1): patches of the world editor baked into a **modified part** of the map (docs/BAKE.md, docs/EDITOR.md
 * 3.5, 3.6; the bake itself: src/editor/bake.h).
 *
 *   fs_bake --map DIR [--part N] [--title TEXT] [--type modified|unstable] [--dry] [--no-verify] [-o OUT.tar] patch…
 *
 * The map folder's patches are applied as the game applies them (the same code: the loader, the tiles, the editor's
 * roads made anew), and what the game then has is written: DIR/parts/N.tar (N: one more than the parts the map lists,
 * or --part), listed in DIR/map.json `parts` – the game loads the newest by default.  What stage 1 cannot bake stays
 * an overlay patch beside the part: DIR/patches/<id>-rest.fspatch.json, listed in map.json `patches`; the tool says
 * which operations and why.  The part holds everything of the part it was baked over, so the newest alone is the map.
 *
 * Before anything is written the bake is proven (--no-verify: not): the map with the patches as an overlay and the
 * map with the part (and the rest as the overlay) must be the same world where the patches act – network, lists,
 * triangles, collisions, rasters.  If they are not, nothing is written (exit 1).
 *
 * --dry: the report (and the proof) only; -o: the tar there as well (or only, with --dry).
 *
 * 2.5 (lane nm – G2): `--new-map FILE --map DIR` – a map made in the editor, shared as a file (editor/mapshare.h): DIR
 * (new, or empty) is made the map's folder first – map.json ("base": "empty"), its tiles of bare ground, empty chunks
 * and network (world/newmap.h) – and the file's patch is then baked into it as above: an ordinary map folder with a part.
 *
 *   tools/t.sh fs_bake --map /srv/site/map bea.fspatch.json
 *
 * 2.6.x (maps lane – docs/BAKE.md "A region of map-assets"): `--assets DIR` – a checkout of map-assets (index.json, the
 * parts N.tar, regions.json, regions/<id>/): the region's tiles, which its folder has not got, are read out of the parts
 * (world/sharedparts.h), and after the part is written into the region's folder (regions/<id>/parts/N.tar, listed in its
 * map.json as for any map) it is entered in map-assets: index.json gets its entry (the next number; `tiles` only where
 * the part changes no road – 1.7.7 takes a region's tiles from the newest part that holds them, but its roads from the
 * region's own files, and would show roads that are not driven), regions.json gives the region the part among its
 * `tiles`, and `--parts-out WEB/parts` writes the byte-range index the port reads the part's tiles with
 * (WEB/parts/regions/<id>/parts/N.json).  The region is the folder --map names under DIR/regions/, or --region ID.
 *
 *   tools/t.sh fs_bake --assets map-assets --map map-assets/regions/he --parts-out web/parts bea.fspatch.json
 */
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "editor/bake.h"
#include "editor/mapshare.h"  // (2.5, lane nm)
#include "patch/format.h"
#include "platform/native/native.h"
#include "world/mapfiles.h"
#include "world/mappart.h"
#include "world/sharedparts.h"  // (2.6.x, maps lane)
#include "world/tilefmt.h"

using namespace fs;

namespace {

bool readFile(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}

bool writeFile(const std::string& path, const Bytes& bytes) {
  std::error_code ec;
  const std::filesystem::path p(path);
  if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(out);
}

int usage() {
  std::fprintf(stderr,
               "usage: fs_bake --map DIR [--part N] [--title TEXT] [--type modified|unstable] [--dry] [--no-verify] [-o OUT.tar] patch.fspatch[.json] …\n"
               "       fs_bake --new-map MAP.fspatch[.json] --map DIR …   (a map made in the editor: DIR made its folder first)\n"
               "       fs_bake --assets MAP-ASSETS --map MAP-ASSETS/regions/ID [--region ID] [--parts-out WEB/parts] …   (a region: entered in map-assets)\n"
               "  bakes the patches into DIR/parts/N.tar, lists it in DIR/map.json \"parts\"; what cannot be baked stays a patch\n"
               "  DIR/patches/<id>-rest.fspatch.json, listed in \"patches\" (docs/BAKE.md)\n");
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::string map, title, type = "modified", out, newMap, assetsDir, regionId, partsOut;
  int n = 0;
  bool dry = false, verify = true;
  std::vector<std::string> files;
  for (int i = 1; i < argc; i++) {
    if (!std::strcmp(argv[i], "--map") && i + 1 < argc) map = argv[++i];
    else if (!std::strcmp(argv[i], "--part") && i + 1 < argc) n = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--title") && i + 1 < argc) title = argv[++i];
    else if (!std::strcmp(argv[i], "--type") && i + 1 < argc) type = argv[++i];
    else if (!std::strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
    else if (!std::strcmp(argv[i], "--dry")) dry = true;
    else if (!std::strcmp(argv[i], "--no-verify")) verify = false;
    else if (!std::strcmp(argv[i], "--new-map") && i + 1 < argc) newMap = argv[++i];
    else if (!std::strcmp(argv[i], "--assets") && i + 1 < argc) assetsDir = argv[++i];
    else if (!std::strcmp(argv[i], "--region") && i + 1 < argc) regionId = argv[++i];
    else if (!std::strcmp(argv[i], "--parts-out") && i + 1 < argc) partsOut = argv[++i];
    else if (argv[i][0] == '-') return usage();
    else files.emplace_back(argv[i]);
  }
  if (!newMap.empty()) files.insert(files.begin(), newMap);
  if (map.empty() || files.empty()) return usage();
  while (map.size() > 1 && map.back() == '/') map.pop_back();
  // --- 2.5 (lane nm – G2): the folder of a map made in the editor, from the map its file carries ---
  if (!newMap.empty()) {
    Bytes bytes;
    patch::PatchDoc doc;
    std::string why;
    if (!readFile(newMap, bytes) || !patch::readPatch(bytes, doc, &why)) {
      std::fprintf(stderr, "fs_bake: %s: %s\n", newMap.c_str(), why.empty() ? "cannot be read" : why.c_str());
      return 2;
    }
    const std::optional<NewMapSpec> m = ed::newMapOf(doc);
    if (!m) {
      std::fprintf(stderr, "fs_bake: %s carries no map made in the editor (no \"map\" in it)\n", newMap.c_str());
      return 2;
    }
    std::error_code ec;
    if (std::filesystem::exists(map) && !std::filesystem::is_empty(map, ec)) {
      std::fprintf(stderr, "fs_bake: %s is not empty – a new map's folder is made in an empty one\n", map.c_str());
      return 2;
    }
    const std::string index = newMapIndex(*m).stringify();
    bool ok = writeFile(map + "/map.json", Bytes(index.begin(), index.end())) && writeFile(map + "/net.bin.gz", newMapEmptyNet());
    // (2.5.0, lane z: its far view – the land round the square)
    ok = ok && writeFile(map + "/far.bin.gz", gzipBytes(packFar(newMapFar(*m))));
    for (const auto& [cx, cz] : newMapChunks(*m)) ok = ok && writeFile(map + "/w/" + std::to_string(cx) + "_" + std::to_string(cz) + ".json.gz", newMapEmptyChunk());
    for (const auto& [ix, iz] : newMapTiles(*m)) ok = ok && writeFile(map + "/tiles/" + tileKey(ix, iz) + ".fsb", newMapTile(*m, ix, iz));
    if (!ok) {
      std::fprintf(stderr, "fs_bake: cannot write the map's folder %s\n", map.c_str());
      return 2;
    }
    std::printf("fs_bake: %s – \"%s\", %d km, %s, %s: its folder made in %s (%zu tiles)\n", m->id.c_str(), m->name.c_str(), m->size, m->ground.c_str(), m->cover.c_str(), map.c_str(),
                newMapTiles(*m).size());
    // (nothing built on it yet: the folder is the map)
    if (doc.ops.empty()) {
      files.erase(files.begin());
      if (files.empty()) return 0;
    }
  }
  // --- lane nm: end ---
  Bytes indexBytes;
  Json index;
  if (!readFile(map + "/map.json", indexBytes) || !Json::parse(jsonTextOf(indexBytes), index) || !index.isObject()) {
    std::fprintf(stderr, "fs_bake: %s/map.json cannot be read (a map in pieces is needed)\n", map.c_str());
    return 2;
  }
  std::vector<std::shared_ptr<const patch::PatchDoc>> patches;
  for (const std::string& f : files) {
    Bytes bytes;
    auto doc = std::make_shared<patch::PatchDoc>();
    std::string why;
    if (!readFile(f, bytes) || !patch::readPatch(bytes, *doc, &why)) {
      std::fprintf(stderr, "fs_bake: %s: %s\n", f.c_str(), why.empty() ? "cannot be read" : why.c_str());
      return 2;
    }
    patches.push_back(std::move(doc));
  }
  // the part's number: one more than every part the map lists
  const std::vector<PartEntry> listed = parseParts(index.at("parts"));
  if (n <= 0) {
    n = 1;
    for (const PartEntry& p : listed) n = std::max(n, p.n + 1);
  }
  ed::BakeOptions options;
  options.n = n;
  options.file = "parts/" + std::to_string(n) + ".tar";
  options.type = type;
  if (title.empty())
    for (const auto& p : patches) title += (title.empty() ? "" : "; ") + p->title;
  options.title = title;
  std::shared_ptr<MapFiles> disk = diskFiles(map);
  // --- 2.6.x (maps lane): a region of map-assets – its tiles out of the shared parts ---
  std::shared_ptr<SharedParts> assets;
  if (!assetsDir.empty()) {
    while (assetsDir.size() > 1 && assetsDir.back() == '/') assetsDir.pop_back();
    std::string why;
    assets = sharedPartsOnDisk(assetsDir, &why);
    if (!assets) {
      std::fprintf(stderr, "fs_bake: %s\n", why.c_str());
      return 2;
    }
    if (regionId.empty()) {
      const std::string marker = "/regions/";
      const size_t at = map.rfind(marker);
      if (at != std::string::npos) regionId = map.substr(at + marker.size());
    }
    if (regionId.empty() || regionId.find('/') != std::string::npos) {
      std::fprintf(stderr, "fs_bake: which region of %s is %s? (--region ID)\n", assetsDir.c_str(), map.c_str());
      return 2;
    }
    disk = std::make_shared<SharedPartsFiles>(disk, assets);
  }
  // --- maps lane: end ---
  std::printf("fs_bake: %zu patch(es) into %s/%s (%s)\n", patches.size(), map.c_str(), options.file.c_str(), parsePartType(type).c_str());
  const ed::BakeResult r = plat::native::wait(ed::bake(disk, patches, options));
  if (!r.ok) {
    std::fprintf(stderr, "fs_bake: %s\n", r.error.c_str());
    return 2;
  }
  for (const ed::BakeOp& o : r.baked) std::printf("  baked  %s op %zu: %s%s%s\n", o.patch.c_str(), o.op, o.what.c_str(), o.why.empty() ? "" : " – ", o.why.c_str());
  for (const ed::BakeOp& o : r.left) std::printf("  LEFT   %s op %zu: %s – %s\n", o.patch.c_str(), o.op, o.what.c_str(), o.why.c_str());
  for (const std::string& note : r.notes) std::printf("  note: %s\n", note.c_str());
  // (N6, rails) the region's files the part holds anew
  if (!r.transitWritten.empty()) {
    std::string files;
    for (const std::string& f : r.transitWritten) files += (files.empty() ? "" : ", ") + f;
    std::printf("  tracks, stops, lines: %s written\n", files.c_str());
  }
  std::printf("  %zu tiles and %zu chunks written%s; the part holds %zu tiles and %zu map files%s\n", r.tilesWritten.size(), r.chunksWritten.size(), r.netDiff ? ", a net diff" : "",
              r.entry.tiles.size(), r.entry.maps.size(), r.info.over ? (" (over part " + std::to_string(r.info.over) + ")").c_str() : "");
  if (!r.rest.empty())
    std::printf("  %zu operation(s) are not baked: they stay an overlay patch beside the part (%zu file(s))\n", r.left.size(), r.rest.size());
  if (verify) {
    size_t shots = 0;
    const std::string diff = plat::native::wait(ed::proveBake(disk, patches, r, &shots));
    if (!diff.empty()) {
      std::fprintf(stderr, "fs_bake: the map with the part is not the map with the patches – nothing is written:\n%s", diff.c_str());
      return 1;
    }
    std::printf("  proven: the same world with the part as with the patches (network and %zu tiles compared)\n", shots);
  }
  const Bytes tar = r.tar();
  if (!out.empty()) {
    if (!writeFile(out, tar)) {
      std::fprintf(stderr, "fs_bake: cannot write %s\n", out.c_str());
      return 2;
    }
    std::printf("  wrote %s (%zu bytes)\n", out.c_str(), tar.size());
  }
  if (dry) return 0;
  if (!writeFile(map + "/" + options.file, tar)) {
    std::fprintf(stderr, "fs_bake: cannot write %s/%s\n", map.c_str(), options.file.c_str());
    return 2;
  }
  // the index: the part (one of the same number replaced), the rest as patches (one of the same id replaced in its place)
  Json parts = index.at("parts").isArray() ? index.at("parts") : Json::makeArray();
  std::erase_if(parts.array, [&](const Json& e) { return e.at("n").asNum() == n; });
  parts.push(partEntryJson(r.entry));
  index.set("parts", std::move(parts));
  Json list = index.at("patches").isArray() ? index.at("patches") : Json::makeArray();
  // (a patch the map listed as an overlay and that is in the part now is listed no more: it would apply twice)
  const size_t before = list.array.size();
  std::erase_if(list.array, [&](const Json& e) { return std::any_of(patches.begin(), patches.end(), [&](const auto& p) { return p->id == e.at("id").asStr(); }); });
  if (list.array.size() != before) std::printf("  %zu of the patches were listed as overlays: taken off the list (their files stay)\n", before - list.array.size());
  for (const auto& doc : r.rest) {
    const Bytes file = patch::patchFile(*doc);
    const std::string name = "patches/" + doc->id + patch::patchFileEnding(*doc);
    if (!writeFile(map + "/" + name, file)) {
      std::fprintf(stderr, "fs_bake: cannot write %s/%s\n", map.c_str(), name.c_str());
      return 2;
    }
    Json entry = Json::makeObject();
    entry.set("file", name);
    entry.set("id", doc->id);
    entry.set("bytes", static_cast<double>(file.size()));
    Json box = Json::makeArray();
    for (const double v : doc->box) box.push(v);
    entry.set("box", std::move(box));
    Json needs = Json::makeArray();
    for (const std::string& s : doc->needs) needs.push(s);
    entry.set("needs", std::move(needs));
    entry.set("title", doc->title);
    entry.set("on", true);
    bool replaced = false;
    for (Json& e : list.array)
      if (e.at("id").asStr() == doc->id) {
        e = entry;
        replaced = true;
      }
    if (!replaced) list.push(std::move(entry));
    std::printf("  wrote %s/%s\n", map.c_str(), name.c_str());
  }
  if (!r.rest.empty() || list.array.size() != before) index.set("patches", std::move(list));
  const std::string text = index.stringify();
  if (!writeFile(map + "/map.json", Bytes(text.begin(), text.end()))) {
    std::fprintf(stderr, "fs_bake: cannot write %s/map.json\n", map.c_str());
    return 2;
  }
  std::printf("  wrote %s/%s (%zu bytes) and listed it in %s/map.json\n", map.c_str(), options.file.c_str(), tar.size(), map.c_str());
  // --- 2.6.x (maps lane): the part entered in map-assets ---
  if (assets) {
    Bytes ib, rb;
    Json aIndex, regions;
    if (!readFile(assetsDir + "/index.json", ib) || !Json::parse(jsonTextOf(ib), aIndex) || !readFile(assetsDir + "/regions.json", rb) || !Json::parse(jsonTextOf(rb), regions)) {
      std::fprintf(stderr, "fs_bake: %s/index.json or regions.json cannot be read – the part is not entered\n", assetsDir.c_str());
      return 2;
    }
    const int an = assets->latest() + 1;
    const std::string file = "regions/" + regionId + "/" + options.file;
    // (a part that changes roads holds chunks or a net diff: 1.7.7 would draw its tiles over the region's old roads)
    const bool roads = !r.entry.maps.empty();
    const Json entry = assetsIndexEntry(an, file, type, roads ? std::vector<std::string>{} : r.entry.tiles, regionId);
    std::string why;
    if (!enterRegionPart(aIndex, regions, entry, regionId, &why)) {
      std::fprintf(stderr, "fs_bake: %s – the part is not entered\n", why.c_str());
      return 2;
    }
    const std::string it = aIndex.stringify(), rt = regions.stringify();
    if (!writeFile(assetsDir + "/index.json", Bytes(it.begin(), it.end())) || !writeFile(assetsDir + "/regions.json", Bytes(rt.begin(), rt.end()))) {
      std::fprintf(stderr, "fs_bake: cannot write %s/index.json or regions.json\n", assetsDir.c_str());
      return 2;
    }
    std::printf("  entered as part %d of %s (%s): index.json%s, regions.json (region %s)\n", an, assetsDir.c_str(), file.c_str(),
                roads ? " without its tiles – it changes roads, which 1.7.7 reads from the region's own files" : (" with its " + std::to_string(r.entry.tiles.size()) + " tiles").c_str(),
                regionId.c_str());
    if (!partsOut.empty()) {
      const std::string idx = partRangeIndex(tar, file, type).stringify();
      const std::string path = partsOut + "/" + file.substr(0, file.rfind('.')) + ".json";
      if (!writeFile(path, Bytes(idx.begin(), idx.end()))) {
        std::fprintf(stderr, "fs_bake: cannot write %s\n", path.c_str());
        return 2;
      }
      std::printf("  wrote %s (where its tiles lie in it)\n", path.c_str());
    }
  }
  // --- maps lane: end ---
  return 0;
}
