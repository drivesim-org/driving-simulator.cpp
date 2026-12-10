// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (the world editor, G3 – docs/MAPCUT.md, docs/EDITOR.md 7.3): maps cut into pieces and put together.
 *
 *   maptool segment  --map DIR (--box X0,Z0,X1,Z1 | --line X,Z,X,Z… [--side left|right] | --tiles K,K…) -o OUT
 *   maptool split    --map DIR --line X,Z,X,Z… -o OUT              (both sides: OUT-a on the left, OUT-b on the right)
 *   maptool combine  --map DIR --map DIR … [--keep first|newer|larger] [--tol M] -o OUT
 *   maptool overlaps --map DIR --map DIR …                          (the tiles each two of them both have)
 *   maptool --plan PLAN.json [--root MAP-ASSETS] [--map DIR …] -o OUT   (a plan of the game's overlap page)
 *
 *   common: [--name NAME] [--id ID] [--shared-tiles] [--assets MAP-ASSETS] [--force]
 *
 * A map is a folder in pieces (map.json, w/, tiles/, net.bin.gz …) – with its newest part over it, as the game opens
 * it.  OUT is a new map folder of the same kind (it must not hold a map.json yet: --force).  The tool prints what it
 * did – the roads cut where they leave their map's tiles, the ends of the maps stitched where two maps meet, the tiles
 * each map gave – and the entry for regions.json.
 *
 * --plan: the maps are named by the plan (`maps`: their id and map.json path – relative to --root, the map-assets
 * folder); `--map` given as often as the plan names maps takes their folders instead, in the plan's order.
 *
 * 2.6.x (maps lane): `--assets DIR` – a checkout of map-assets (index.json and the parts N.tar): the tiles a map's folder
 * does not have (a region's, which lie in the shared parts) are copied out of the parts into the new map
 * (world/sharedparts.h); only those whose part is not there are still listed as shared (with --shared-tiles).
 */
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "patch/mapcut.h"
#include "platform/native/native.h"
#include "world/loader.h"
#include "world/mapfiles.h"
#include "world/sharedparts.h"  // (2.6.x, maps lane)
#include "world/tilefmt.h"
#include "world/worldjson.h"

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

std::vector<double> numbers(const std::string& s) {
  std::vector<double> out;
  const char* p = s.c_str();
  while (*p) {
    char* end = nullptr;
    const double v = std::strtod(p, &end);
    if (end == p) break;
    out.push_back(v);
    p = end;
    while (*p == ',' || *p == ' ') p++;
  }
  return out;
}

std::vector<std::string> words(const std::string& s) {
  std::vector<std::string> out;
  size_t at = 0;
  while (at <= s.size()) {
    const size_t c = s.find(',', at);
    const std::string w = s.substr(at, c == std::string::npos ? std::string::npos : c - at);
    if (!w.empty()) out.push_back(w);
    if (c == std::string::npos) break;
    at = c + 1;
  }
  return out;
}

int usage() {
  std::fprintf(stderr,
               "usage: maptool segment  --map DIR (--box X0,Z0,X1,Z1 | --line X,Z,X,Z... [--side left|right] | --tiles K,K...) -o OUT\n"
               "       maptool split    --map DIR --line X,Z,X,Z... -o OUT       (OUT-a: the left side, OUT-b: the right)\n"
               "       maptool combine  --map DIR --map DIR ... [--keep first|newer|larger] [--tol M] -o OUT\n"
               "       maptool overlaps --map DIR --map DIR ...\n"
               "       maptool --plan PLAN.json [--root MAP-ASSETS] [--map DIR ...] -o OUT\n"
               "  common: [--name NAME] [--id ID] [--shared-tiles] [--assets MAP-ASSETS] [--force]   (docs/MAPCUT.md)\n");
  return 2;
}

std::string folderOf(std::string path) {
  while (path.size() > 1 && path.back() == '/') path.pop_back();
  if (path.size() >= 8 && path.ends_with("map.json")) {
    path.resize(path.size() - 8);
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    if (path.empty()) path = ".";
  }
  return path;
}

/** the map in DIR, with its newest part over it (as the game opens it) */
std::optional<patch::MapInput> open(const std::string& dir, const std::shared_ptr<SharedParts>& assets) {
  try {
    std::shared_ptr<MapLoader> loader = plat::native::wait(MapLoader::open(diskFiles(dir)));
    if (!loader || !loader->pieces) {
      std::fprintf(stderr, "maptool: %s is not a map in pieces (map.json, w/)\n", dir.c_str());
      return std::nullopt;
    }
    // (2.6.x, maps lane: the tiles the folder has not got, out of map-assets' parts)
    if (assets) return patch::MapInput{std::make_shared<SharedPartsFiles>(loader->files(), assets), dir};
    return patch::MapInput{loader->files(), dir};
  } catch (const std::exception& e) {
    std::fprintf(stderr, "maptool: %s: %s\n", dir.c_str(), e.what());
    return std::nullopt;
  }
}

int run(const std::vector<patch::MapInput>& maps, const patch::MapPlan& plan, const std::string& out, bool shared, bool force) {
  if (!force && std::filesystem::exists(out + "/map.json")) {
    std::fprintf(stderr, "maptool: %s/map.json is there already (--force writes over it)\n", out.c_str());
    return 2;
  }
  patch::MapCutOptions o;
  o.sharedTiles = shared;
  std::printf("maptool: %s of %zu map(s) into %s\n", plan.op.c_str(), maps.size(), out.c_str());
  const patch::MapCutResult r = plat::native::wait(patch::cutMaps(maps, plan, o));
  if (!r.ok) {
    std::fprintf(stderr, "maptool: %s\n", r.error.c_str());
    return 2;
  }
  for (size_t i = 0; i < maps.size(); i++) std::printf("  %s: %d tiles\n", maps[i].name.c_str(), i < r.tilesOf.size() ? r.tilesOf[i] : 0);
  std::printf("  %d junctions, %d roads, %d signal controllers in %d chunks; %d tiles%s\n", r.nodes, r.edges, r.signals, r.chunks, r.tiles,
              r.tilesShared ? (" (" + std::to_string(r.tilesShared) + " of them in shared parts)").c_str() : "");
  std::printf("  %d roads cut where they leave their map's tiles; %d ends of maps stitched; %d ends of the map\n", r.cut, r.stitched, r.ends);
  for (const std::string& n : r.notes) std::printf("  note: %s\n", n.c_str());
  for (const auto& [path, bytes] : r.files)
    if (!writeFile(out + "/" + path, bytes)) {
      std::fprintf(stderr, "maptool: cannot write %s/%s\n", out.c_str(), path.c_str());
      return 2;
    }
  std::printf("  wrote %zu files to %s\n", r.files.size(), out.c_str());
  const std::string id = plan.id.empty() ? std::filesystem::path(out).filename().string() : plan.id;
  std::printf("\nregions.json:\n{\"id\":\"%s\",\"name\":\"%s\",\"box\":[%.0f,%.0f,%.0f,%.0f],\"map\":\"regions/%s/map.json\"}\n", id.c_str(), r.index.meta.name.c_str(), r.index.meta.minX,
              r.index.meta.minZ, r.index.meta.maxX, r.index.meta.maxZ, id.c_str());
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) return usage();
  std::string cmd = argv[1];
  int i0 = 2;
  if (cmd == "--plan") {
    cmd = "plan";
    i0 = 1;
  }
  std::vector<std::string> dirs;
  std::string out, name, id, side, root = ".", planFile, keep = "first", assetsDir;
  std::vector<double> box, line;
  std::vector<std::string> tiles;
  double tol = 1.0;
  bool shared = false, force = false;
  for (int i = i0; i < argc; i++) {
    const std::string a = argv[i];
    const auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--map") dirs.push_back(folderOf(next()));
    else if (a == "-o") out = next();
    else if (a == "--name") name = next();
    else if (a == "--id") id = next();
    else if (a == "--box") box = numbers(next());
    else if (a == "--line") line = numbers(next());
    else if (a == "--side") side = next();
    else if (a == "--tiles") tiles = words(next());
    else if (a == "--keep") keep = next();
    else if (a == "--tol") tol = std::atof(next().c_str());
    else if (a == "--root") root = next();
    else if (a == "--plan") planFile = next();
    else if (a == "--shared-tiles") shared = true;
    else if (a == "--force") force = true;
    else if (a == "--assets") assetsDir = next();
    else return usage();
  }
  while (out.size() > 1 && out.back() == '/') out.pop_back();

  if (cmd == "overlaps") {
    if (dirs.size() < 2) return usage();
    std::vector<MapIndexJson> idx;
    for (const std::string& d : dirs) {
      Bytes b;
      MapIndexJson m;
      if (!readFile(d + "/map.json", b) || !jsonParse(jsonTextOf(b), m)) {
        std::fprintf(stderr, "maptool: %s/map.json cannot be read\n", d.c_str());
        return 2;
      }
      idx.push_back(std::move(m));
    }
    for (size_t a = 0; a < idx.size(); a++)
      for (size_t b = a + 1; b < idx.size(); b++) {
        const std::vector<std::string> both = patch::sharedTiles(idx[a].tiles, idx[b].tiles);
        std::printf("%s – %s: %zu tiles both (%s %s, %s %s)\n", dirs[a].c_str(), dirs[b].c_str(), both.size(), idx[a].meta.name.c_str(), idx[a].meta.generated.c_str(),
                    idx[b].meta.name.c_str(), idx[b].meta.generated.c_str());
        for (size_t k = 0; k < both.size() && k < 40; k++) std::printf("  %s\n", both[k].c_str());
        if (both.size() > 40) std::printf("  … %zu more\n", both.size() - 40);
      }
    return 0;
  }

  patch::MapPlan plan;
  if (cmd == "plan") {
    Bytes b;
    Json j;
    std::string why;
    if (planFile.empty() || !readFile(planFile, b) || !Json::parse(jsonTextOf(b), j) || !patch::parsePlan(j, plan, &why)) {
      std::fprintf(stderr, "maptool: %s: %s\n", planFile.c_str(), why.empty() ? "cannot be read" : why.c_str());
      return 2;
    }
    if (dirs.empty())
      for (size_t k = 0; k < plan.inputs.size(); k++) {
        const std::string p = k < plan.paths.size() && !plan.paths[k].empty() ? plan.paths[k] : (plan.inputs[k].empty() ? "map.json" : "regions/" + plan.inputs[k] + "/map.json");
        dirs.push_back(folderOf(p.starts_with("/") ? p : root + "/" + p));
      }
    if (dirs.size() != plan.inputs.size()) {
      std::fprintf(stderr, "maptool: the plan names %zu maps, --map gives %zu\n", plan.inputs.size(), dirs.size());
      return 2;
    }
  } else if (cmd == "segment" || cmd == "split") {
    if (dirs.size() != 1) return usage();
    plan.op = "segment";
    plan.inputs = {""};
    if (box.size() == 4) plan.box = std::array<double, 4>{box[0], box[1], box[2], box[3]};
    plan.tiles = tiles;
    if (line.size() >= 4) {
      patch::PlanLine l;
      l.p = line;
      l.left = side == "right" ? -1 : 0;
      l.right = side == "right" ? 0 : -1;
      plan.lines.push_back(std::move(l));
    }
    if (cmd == "split") {
      if (line.size() < 4) return usage();
      plan.op = "split";
    } else if (!plan.box && plan.tiles.empty() && plan.lines.empty()) {
      return usage();
    }
  } else if (cmd == "combine") {
    if (dirs.size() < 2) return usage();
    plan.op = "combine";
    for (const std::string& d : dirs) plan.inputs.push_back(d);
    plan.keep = keep;
    plan.tol = tol;
  } else {
    return usage();
  }
  if (!name.empty()) plan.name = name;
  if (!id.empty()) plan.id = id;
  if (out.empty()) return usage();

  std::shared_ptr<SharedParts> assets;
  if (!assetsDir.empty()) {
    std::string why;
    assets = sharedPartsOnDisk(assetsDir, &why);
    if (!assets) {
      std::fprintf(stderr, "maptool: %s\n", why.c_str());
      return 2;
    }
  }
  std::vector<patch::MapInput> maps;
  for (const std::string& d : dirs) {
    std::optional<patch::MapInput> m = open(d, assets);
    if (!m) return 2;
    maps.push_back(std::move(*m));
  }
  if (plan.op == "split") {
    for (int s = 0; s < 2; s++) {
      const int rc = run(maps, patch::splitSide(plan, s), out + (s == 0 ? "-a" : "-b"), shared, force);
      if (rc) return rc;
    }
    return 0;
  }
  const int rc = run(maps, plan, out, shared, force);
  if (assets && !rc)
    std::printf("  %d tiles copied out of the parts of %s%s\n", assets->found, assetsDir.c_str(),
                assets->missing ? (" – " + std::to_string(assets->missing) + " whose part is not there").c_str() : "");
  return rc;
}
