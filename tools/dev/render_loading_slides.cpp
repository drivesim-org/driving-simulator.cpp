// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Native DriveSim 3.0.0 headless EGL loading-slides renderer.
 *
 * Boots the real DriveSim 3.0.0 engine offline (full Baunatal tile world,
 * 2462+ PBR landmarks, Poly Haven textures, real KVG trams, real sky and
 * shadows, real VW Passat B5.5 FAHRSCHULE cockpit with best steering wheel,
 * stock 3D Passat instrument cluster, stock bumpers, live mirrors and
 * anatomical driver hands) and writes the five 1920x1080 baseline SOF0 JPEG
 * loading slides (quality 92) into web/assets/loading/.
 *
 * Usage:
 *   render_loading_slides [--only=N] [--out-dir=DIR] [--explore]
 *       [--test-dir=DIR] [--help]
 */
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "editor/tools/asset.h"
#include "editor/tools/look.h"
#include "editor/tools/phworld.h"
#include "engine/engine.h"
#include "engine/renderer.h"
#include "game/app.h"
#include "game/clock.h"
#include "game/game.h"
#include "game/settings.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/json.h"
#include "platform/native/canvas_fonts.h"
#include "platform/native/native.h"
#include "platform/native/dom_native.h"
#include "platform/plat.h"
#include "plutovg.h"
#include "render/actors.h"
#include "render/assetmodels.h"
#include "render/cabincrew.h"
#include "render/car.h"
#include "render/expvehicle.h"
#include "render/far.h"
#include "render/landmarks.h"
#include "engine/mirrors.h"
#include "render/partmodels.h"
#include "render/props.h"
#include "render/signs.h"
#include "render/sky.h"
#include "render/tiles.h"
#include "render/trams.h"
#include "render/vehiclestream.h"
#include "render/levelcrossings.h"
#include "sim/ground.h"
#include "sim/levelcrossing.h"
#include "sim/rail.h"
#include "physics/vehicle/vehicle.h"
#include "ui/hud.h"
#include "world/assets.h"
#include "spatial/far.h"
#include "world/loader.h"
#include "world/types.h"

using namespace fs;

namespace {

constexpr int kWidth = 1920;
constexpr int kHeight = 1080;

double nowMs() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool isFile(const std::string& p) {
  std::error_code ec;
  return std::filesystem::is_regular_file(p, ec);
}

bool isDir(const std::string& p) {
  std::error_code ec;
  return std::filesystem::is_directory(p, ec);
}

std::string slash(std::string p) {
  if (!p.empty() && p.back() != '/') p.push_back('/');
  return p;
}

std::string exeDir() {
  std::error_code ec;
  const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (ec) return ".";
  return exe.parent_path().string();
}

Bytes readFileBytes(const std::string& path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f.is_open()) return {};
  const std::streamsize sz = f.tellg();
  if (sz <= 0) return {};
  f.seekg(0, std::ios::beg);
  Bytes b(static_cast<size_t>(sz));
  if (!f.read(reinterpret_cast<char*>(b.data()), sz)) return {};
  return b;
}

std::string toLowerStr(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool endsWith(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

struct Options {
  int only = 0;
  std::string outDir;
  std::string testDir = "/tmp/loading_slides_test";
  bool explore = false;
  bool exploreOnly = false;
  bool skip4 = false;
  std::string match;
};

void printHelp() {
  std::printf(
      "render_loading_slides - DriveSim 3.0.0 live-engine loading slide renderer\n"
      "\n"
      "Options:\n"
      "  --only=N        Render only primary slide N (1..5)\n"
      "  --out-dir=DIR   Output directory (default: web/assets/loading)\n"
      "  --explore       Also render exploratory candidate shots into --test-dir\n"
      "  --test-dir=DIR  Directory for exploratory shots (default: /tmp/loading_slides_test)\n"
      "  --explore-only  Render only exploratory shots (skip primary slides)\n"
      "  --skip4         Skip slide 4 (preserve accepted slide_04_cockpit_lesson.jpg)\n"
      "  --match=SUBSTR  With --explore, render only shots whose name contains SUBSTR\n"
      "  --help          Show this help\n");
}

bool parseCli(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    std::string k = a, v;
    const size_t eq = a.find('=');
    if (eq != std::string::npos) {
      k = a.substr(0, eq);
      v = a.substr(eq + 1);
    } else if (i + 1 < argc && argv[i + 1][0] != '-') {
      v = argv[++i];
    }
    if (k == "--help" || k == "-h") {
      printHelp();
      std::exit(0);
    } else if (k == "--only") {
      o.only = std::max(0, std::atoi(v.c_str()));
    } else if (k == "--out-dir") {
      o.outDir = v;
    } else if (k == "--explore") {
      o.explore = true;
    } else if (k == "--test-dir") {
      o.testDir = v;
    } else if (k == "--explore-only") {
      o.exploreOnly = true;
    } else if (k == "--skip4") {
      o.skip4 = true;
    } else if (k == "--match") {
      o.match = v;
    } else {
      std::fprintf(stderr, "[slides] unknown option: %s\n", k.c_str());
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Offline data paths (same layout as baunatal_qa_snapshot)
// ---------------------------------------------------------------------------

struct DataPaths {
  std::string root;
  std::string mapDir;
  std::string gameAssetsDir;
  std::string webAssetsDir;
  std::string webAssetsRoot;
  std::string dataDir;
  std::string signsDir;
  std::string langDir;
  std::string fontsDir;
  std::string phDir;
  std::string texDir;
  std::string loadingDir;
};

bool resolvePaths(const Options& o, DataPaths& p) {
  std::vector<std::string> roots;
  if (const char* env = std::getenv("FS_DATA_DIR"); env && *env) roots.push_back(env);
  roots.push_back("./data");
  roots.push_back(exeDir() + "/../data");
  roots.push_back("/home/user/.cache/drivesim-map");
  for (const std::string& r : roots) {
    if (isFile(r + "/map/map.json")) {
      p.root = r;
      break;
    }
    if (isFile(r + "/map.json") && isFile(r + "/net.bin.gz")) {
      p.root = r;
      break;
    }
  }
  if (p.root.empty()) {
    std::fprintf(stderr, "[slides] ERROR: offline map data not found\n");
    return false;
  }
  p.mapDir = isDir(p.root + "/map") && isFile(p.root + "/map/map.json") ? p.root + "/map" : p.root;

  const std::vector<std::string> assetCandidates = {
      p.root + "/game_assets",
      "/home/user/Documents/driving-simulator.blend/docs/game_assets",
  };
  for (const std::string& d : assetCandidates) {
    if (isFile(d + "/landmarks.json") && isFile(d + "/manifest.json")) {
      p.gameAssetsDir = d;
      break;
    }
  }
  if (p.gameAssetsDir.empty()) {
    std::fprintf(stderr, "[slides] ERROR: offline game_assets not found\n");
    return false;
  }

  const std::vector<std::string> repoCandidates = {
      exeDir() + "/..",
      "/home/user/Documents/driving-simulator.cpp",
  };
  std::string repoRoot;
  for (const std::string& d : repoCandidates) {
    if (isFile(d + "/web/data/polyhaven-look.json")) {
      repoRoot = d;
      break;
    }
  }
  if (repoRoot.empty()) repoRoot = "/home/user/Documents/driving-simulator.cpp";

  p.webAssetsRoot = repoRoot + "/web/assets";
  p.dataDir = repoRoot + "/web/data";
  p.webAssetsDir = repoRoot + "/web/game_assets";
  if (!isFile(p.webAssetsDir + "/ph_tree_broadleaf_lod0.glb")) {
    const std::vector<std::string> webCandidates = {
        p.root + "/web_assets",
        "/home/user/Documents/driving-simulator.cpp/web/game_assets",
    };
    for (const std::string& d : webCandidates) {
      if (isFile(d + "/ph_tree_broadleaf_lod0.glb")) {
        p.webAssetsDir = d;
        break;
      }
    }
  }

  const std::vector<std::string> signCandidates = {
      p.root + "/signs",
      repoRoot + "/web/signs",
  };
  for (const std::string& d : signCandidates) {
    if (isFile(d + "/signs.json") && isFile(d + "/manifest.json")) {
      p.signsDir = d;
      break;
    }
  }
  for (const std::string& d : std::vector<std::string>{p.root + "/lang", repoRoot + "/web/lang"}) {
    if (isDir(d)) {
      p.langDir = d;
      break;
    }
  }
  for (const std::string& d : std::vector<std::string>{p.root + "/fonts", repoRoot + "/external/progressive-engine/third_party/fonts", repoRoot + "/third_party/fonts"}) {
    if (isFile(d + "/NotoSans-400.ttf")) {
      p.fontsDir = d;
      break;
    }
  }

  const std::string backupRoot = "/home/user/antigravity_chats_backup_20261213/brain/a335e82f-a63b-413f-8d08-755240a84020";
  p.phDir = backupRoot + "/polyhaven_cache/";
  p.texDir = backupRoot + "/baunatal_textures/";
  if (const char* env = std::getenv("BAUNATAL_QA_PH_DIR"); env && *env) p.phDir = slash(env);
  if (const char* env = std::getenv("BAUNATAL_QA_TEX_DIR"); env && *env) p.texDir = slash(env);
  p.loadingDir = o.outDir.empty() ? (repoRoot + "/web/assets/loading") : o.outDir;
  return true;
}

// ---------------------------------------------------------------------------
// Poly Haven / Baunatal PBR texture injection (same as baunatal_qa_snapshot)
// ---------------------------------------------------------------------------

std::string registerPolyHavenTex(const std::string& slug, const std::string& role, const std::string& path,
                                 double metres, const std::string& norId, uint8_t salt) {
  Bytes data = readFileBytes(path);
  if (data.empty()) {
    std::fprintf(stderr, "[slides] WARN: texture source missing: %s\n", path.c_str());
    return "";
  }
  if (salt != 0) data.push_back(salt);
  const bool isPng = endsWith(toLowerStr(path), ".png");

  patch::AssetMeta m;
  m.kind = "texture";
  m.name = slug + (role.empty() ? "" : " " + role);
  m.mime = isPng ? "image/png" : "image/jpeg";
  m.w = 1024;
  m.h = 1024;
  m.tile = metres;
  m.licence.spdx = "CC0-1.0";
  m.licence.author = "Poly Haven";
  m.licence.source = "https://polyhaven.com/a/" + slug;
  m.from = "polyhaven:" + slug;
  m.role = role;
  m.nor = norId;
  std::string why;
  const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(m, std::move(data), false, &why);
  if (!kept) {
    std::fprintf(stderr, "[slides] WARN: keep texture %s (%s) failed: %s\n", slug.c_str(), role.c_str(), why.c_str());
    return "";
  }
  return kept->id;
}

struct TexDef {
  const char* slug;
  std::string diffPath;
  std::string norPath;
  double metres;
  uint8_t salt;
};

int injectPbrTextures(const DataPaths& p) {
  patch::setImportLimits(patch::limitsPreset("none"));
  const std::string& ph = p.phDir;
  const std::string& tx = p.texDir;
  const std::vector<TexDef> defs = {
      {"clean_asphalt",        ph + "clean_asphalt_diffuse_1k.jpg",        ph + "clean_asphalt_nor_gl_1k.jpg",               2.1, 0},
      {"asphalt_04",           ph + "asphalt_04_diffuse_1k.jpg",           ph + "asphalt_04_nor_gl_1k.jpg",                  4.0, 0},
      {"concrete_floor_02",    ph + "concrete_floor_02_diffuse_1k.jpg",    ph + "concrete_floor_02_nor_gl_1k.jpg",           2.0, 0},
      {"brick_pavement_02",    ph + "brick_pavement_02_diffuse_1k.jpg",    ph + "brick_pavement_02_nor_gl_1k.jpg",           2.0, 0},
      {"cobblestone_floor_08", ph + "cobblestone_pavement_diffuse_1k.jpg", ph + "cobblestone_pavement_nor_gl_1k.jpg",        2.0, 0},
      {"concrete_pavement",    tx + "baunatal_paving_dark.png",            ph + "brick_pavement_02_nor_gl_1k.jpg",           1.8, 1},
      {"rocky_trail",          ph + "gravel_road_diffuse_1k.jpg",          ph + "gravel_road_nor_gl_1k.jpg",                 2.0, 0},
      {"dirt",                 ph + "forrest_ground_01_diffuse_1k.jpg",    ph + "forrest_ground_01_nor_gl_1k.jpg",           2.0, 0},
      {"sparse_grass",         ph + "grass_ground_diffuse_1k.jpg",         ph + "grass_ground_nor_gl_1k.jpg",                2.2, 0},
      {"red_brick_03",         tx + "baunatal_klinker_brick.png",          ph + "brick_pavement_02_nor_gl_1k.jpg",           1.5, 0},
      {"white_stucco_02",      tx + "baunatal_plaster_cream.png",          ph + "concrete_floor_02_nor_gl_1k.jpg",           2.4, 0},
      {"clay_roof_tiles_02",   tx + "baunatal_roof_tiles.png",             ph + "brick_pavement_02_nor_gl_1k.jpg",           2.5, 0},
      {"corrugated_iron",      ph + "concrete_floor_02_diffuse_1k.jpg",    ph + "concrete_floor_02_nor_gl_1k.jpg",           1.4, 2},
      {"plastered_wall",       tx + "baunatal_plaster_cream.png",          ph + "concrete_floor_02_nor_gl_1k.jpg",           2.2, 3},
      {"stone_wall",           ph + "coast_land_rocks_01_diffuse_1k.jpg",  ph + "coast_land_rocks_01_nor_gl_1k.jpg",         2.0, 0},
      {"grey_roof_tiles_02",   tx + "baunatal_roof_tiles.png",             ph + "brick_pavement_02_nor_gl_1k.jpg",           1.8, 4},
      {"roof_slates_02",       ph + "asphalt_04_diffuse_1k.jpg",           ph + "asphalt_04_nor_gl_1k.jpg",                  3.0, 5},
  };
  int okTex = 0;
  for (const TexDef& d : defs) {
    std::string norId;
    if (!d.norPath.empty()) {
      norId = registerPolyHavenTex(d.slug, "nor", d.norPath, d.metres, "", static_cast<uint8_t>(d.salt + 10));
    }
    const std::string colId = registerPolyHavenTex(d.slug, "", d.diffPath, d.metres, norId, d.salt);
    if (!colId.empty()) okTex++;
  }
  ed::setLookOn(true);
  return okTex;
}

void applyWorldLook(Game& game) {
  App& app = game.app;
  const PolyHavenTier tier = effectivePolyHavenTier(game.settings);
  const bool phFull = ed::phWorldTreesFor(tier);
  const bool lookNormals = tier == PolyHavenTier::Full;
  const ed::LookSpec spec = ed::lookSpec(lookNormals);

  TexturePtr winAtlasTex, winMaskTex;
  const bool haveWinAtlas = TileManager::sharedWindowAtlas(winAtlasTex, winMaskTex);

  auto look = std::make_shared<TileLook>();
  look->key = spec.key + "|t" + std::to_string(static_cast<int>(tier)) + "|sld";
  look->seed = 1.0;
  look->selectiveCourtyard = false;
  look->courtyardRadius = 26.0;
  if (haveWinAtlas) {
    look->winAtlas = winAtlasTex;
    look->winMask = winMaskTex;
    look->key += "|win4x2";
  }
  const auto slot = [](const ed::LookSpec::Use& u, TileLook::Slot& into) {
    into.colour = AssetModels::get().texture(u.asset);
    into.metres = u.metres;
    into.pattern = u.pattern;
    if (!u.normal.empty()) into.normal = AssetModels::get().map(u.normal);
  };
  for (const ed::LookSpec::Use& u : spec.ground) {
    TileLook::Ground g;
    slot(u, g);
    g.mats = u.mats;
    g.detail = u.detail;
    look->ground.push_back(std::move(g));
  }
  const auto named = [&](const std::map<std::string, ed::LookSpec::Use>& from, const char* name, TileLook::Slot& into) {
    const auto it = from.find(name);
    if (it != from.end()) slot(it->second, into);
  };
  named(spec.terrain, "grass", look->grass);
  named(spec.terrain, "soil", look->soil);
  named(spec.buildings, "brick", look->brick);
  named(spec.buildings, "plaster", look->plaster);
  named(spec.buildings, "concrete", look->concrete);
  named(spec.buildings, "roofTiles", look->roofTiles);
  named(spec.buildings, "roofFlat", look->roofFlat);
  named(spec.buildings, "roofMetal", look->roofMetal);
  if (phFull) ed::phWorldFillLook(*look, lookNormals);
  look->sunDir = app.sky.uSunDir;
  look->zenith = app.sky.uZenith;
  look->horizon = app.sky.uHorizon;
  look->sunColor = app.sky.uSunColor;
  look->cheap = !lookNormals;
  app.tiles->setLook(std::move(look));
  app.sky.setLook(true, false);

  if (game.props) {
    std::vector<PropRenderer::LookModel> furniture;
    if (phFull) {
      for (const ed::LookFurniture& f : ed::phWorldFurniture()) furniture.push_back({f.use, f.asset, f.metres});
    }
    game.props->lookNear = 48;
    game.props->lookRadius = 250.0;
    game.props->setLookModels(std::move(furniture));
    if (!game.props->lookGroup->parent) app.scene->add(game.props->lookGroup);
    game.props->lookTreeSeed = 2166136261u;
    game.props->treeModels.simplified = (tier == PolyHavenTier::Simplified || tier == PolyHavenTier::Selective);
    game.props->treeModels.setSky(app.sky.uSunDir, app.sky.uSunColor);
    game.props->setLookBroadleafVariants(phFull ? ed::phWorldBroadleafVariants() : std::vector<std::string>{});
    game.props->setLookTrees(phFull ? ed::phWorldTreeAssets() : std::array<std::string, 4>{}, 250.0);
    if (!game.props->treeModels.group->parent) app.scene->add(game.props->treeModels.group);
    game.props->setShadows(true);
    game.props->density = 1.0;
    game.props->primitive = false;
    game.props->setNight(0.0, false, 0);
  }
}

// ---------------------------------------------------------------------------
// Pixel statistics + baseline SOF0 JPEG writer
// ---------------------------------------------------------------------------

struct PixelStats {
  double meanLuma = 0.0;
  double stdLuma = 0.0;
  double minLuma = 255.0;
  double maxLuma = 0.0;
  double nonBlack = 0.0;
};

PixelStats computeStats(const uint8_t* rgba, int w, int h) {
  PixelStats s;
  const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h);
  double sum = 0.0, sum2 = 0.0;
  size_t nonBlackCount = 0;
  for (size_t i = 0; i < total; i++) {
    const uint8_t* p = rgba + i * 4;
    const double luma = 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
    sum += luma;
    sum2 += luma * luma;
    if (luma < s.minLuma) s.minLuma = luma;
    if (luma > s.maxLuma) s.maxLuma = luma;
    if (luma > 10.0) nonBlackCount++;
  }
  if (total > 0) {
    s.meanLuma = sum / static_cast<double>(total);
    s.stdLuma = std::sqrt(std::max(0.0, sum2 / static_cast<double>(total) - s.meanLuma * s.meanLuma));
    s.nonBlack = static_cast<double>(nonBlackCount) / static_cast<double>(total);
  }
  return s;
}

void jpgWriteCb(void* closure, void* data, int size) {
  auto* out = static_cast<std::vector<unsigned char>*>(closure);
  const unsigned char* p = static_cast<const unsigned char*>(data);
  out->insert(out->end(), p, p + size);
}

bool saveJpegBaseline(const std::string& path, const std::vector<uint8_t>& rgbaBottomUp, int w, int h, int quality,
                      bool& isSof0, bool& isProgressive) {
  std::vector<uint8_t> bgra(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
  const size_t rowBytes = static_cast<size_t>(w) * 4;
  for (int y = 0; y < h; y++) {
    const uint8_t* src = &rgbaBottomUp[static_cast<size_t>(h - 1 - y) * rowBytes];
    uint8_t* dst = &bgra[static_cast<size_t>(y) * rowBytes];
    for (int x = 0; x < w; x++) {
      dst[x * 4 + 0] = src[x * 4 + 2];
      dst[x * 4 + 1] = src[x * 4 + 1];
      dst[x * 4 + 2] = src[x * 4 + 0];
      dst[x * 4 + 3] = 255;
    }
  }
  plutovg_surface_t* surf = plutovg_surface_create_for_data(bgra.data(), w, h, w * 4);
  if (!surf) return false;
  std::vector<unsigned char> jpg;
  jpg.reserve(static_cast<size_t>(w) * static_cast<size_t>(h) / 4);
  const bool ok = plutovg_surface_write_to_jpg_stream(surf, jpgWriteCb, &jpg, quality);
  plutovg_surface_destroy(surf);
  if (!ok || jpg.size() < 4) return false;

  isSof0 = false;
  isProgressive = false;
  for (size_t i = 0; i + 1 < jpg.size();) {
    if (jpg[i] != 0xFF) {
      i++;
      continue;
    }
    const uint8_t marker = jpg[i + 1];
    if (marker == 0xFF) {
      i++;
      continue;
    }
    if (marker == 0xC0) isSof0 = true;
    if (marker == 0xC2) isProgressive = true;
    if (marker == 0xD8 || marker == 0xD9 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
      i += 2;
      continue;
    }
    if (i + 4 > jpg.size()) break;
    const size_t len = (static_cast<size_t>(jpg[i + 2]) << 8) | static_cast<size_t>(jpg[i + 3]);
    if (len < 2) break;
    i += 2 + len;
  }

  std::error_code ec;
  const std::filesystem::path outPath(path);
  if (outPath.has_parent_path()) std::filesystem::create_directories(outPath.parent_path(), ec);
  std::ofstream out(path, std::ios::binary);
  if (!out.is_open()) return false;
  out.write(reinterpret_cast<const char*>(jpg.data()), static_cast<std::streamsize>(jpg.size()));
  return static_cast<bool>(out);
}

// ---------------------------------------------------------------------------
// Shot descriptions
// ---------------------------------------------------------------------------

struct ShotCfg {
  std::string name;       // file stem
  bool cockpit = false;
  double hour = 15.0;

  // Vehicle placement (world XZ, heading yaw in radians, + = toward -X from north).
  double carX = 0.0, carZ = 0.0, carYaw = 0.0;
  double steerWheel = 0.0;  // rad, + = right
  double steerRoad = 0.0;   // rad front wheel, + = right
  double mockSpeedKmh = 0.0;
  double mockRpm = 900.0;
  int mockGear = 1;
  bool lowBeam = true;
  bool brake = false;
  int indicator = 0;        // -1 left, +1 right
  double handbrake = 0.0;

  // Exterior camera (h above ground at XZ; targetH above ground at target XZ).
  double camX = 0.0, camZ = 0.0, camH = 2.3;
  double tgtX = 0.0, tgtZ = 0.0, tgtH = 1.0;
  double fov = 48.0;

  // Cockpit camera.
  double lookYaw = 0.0, lookPitch = -0.27;
  double zoom = 1.20;
  int driveFrames = 0;
  double autoDrive = 0.0;

  // Optional tram.
  int tramKind = 0;  // 0 none, 1 = tram_n8c, 2 = tram_ngt6c
  int tramPath = 1962;
  double tramS = 70.0;
  int tramDir = 1;
  double crossingTime = 0.0;  // >0: step LevelCrossings for this many seconds so signals/barriers activate

  // Optional test render skip car placement (for diagnostic layout views).
  bool placeCar = true;
  double camFixedH = 0.0;  // >0: absolute world Y instead of ground + camH
  double exposure = 1.08;
};

std::vector<std::pair<std::string, ShotCfg>> primaryShots() {
  const double deg = M_PI / 180.0;
  std::vector<std::pair<std::string, ShotCfg>> v;

  // Slide 1: Hero low 3/4 street-level shot of white Passat FAHRSCHULE on Theodor-Heuss-Allee 5-7.
  {
    ShotCfg s;
    s.name = "slide_01_tha_fahrschule.jpg";
    s.hour = 15.5;
    s.exposure = 1.18;
    s.carX = 789.8;
    s.carZ = 196.5;
    s.carYaw = 3.93 * deg;
    s.mockSpeedKmh = 26.0;
    s.mockRpm = 1550.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 783.2;
    s.camZ = 189.5;
    s.camH = 1.55;
    s.tgtX = 789.8;
    s.tgtZ = 196.8;
    s.tgtH = 0.75;
    s.fov = 44.0;
    v.push_back({"1", s});
  }

  // Slide 2: White Passat yielding on real asphalt road at Baunatal ZOB-west tram crossing while blue KVG tram crosses.
  {
    ShotCfg s;
    s.name = "slide_02_zob_tram_crossing.jpg";
    s.hour = 16.5;
    s.exposure = 1.34;
    s.carX = 560.56;
    s.carZ = 0.32;
    s.carYaw = -0.0568;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;  // tram_n8c blue KVG livery
    s.tramPath = 47;
    s.tramS = 4.5;
    s.tramDir = -1;
    s.crossingTime = 16.0;
    s.camX = 549.8;
    s.camZ = 8.8;
    s.camH = 1.85;
    s.tgtX = 565.0;
    s.tgtZ = -4.5;
    s.tgtH = 1.0;
    s.fov = 45.0;
    v.push_back({"2", s});
  }

  // Slide 3: Dynamic 3/4 shot at Eastern Roundabout / Hotel Scirocco Baunatal (raised camera clears grass mound).
  {
    ShotCfg s;
    s.name = "slide_03_roundabout_exam.jpg";
    s.hour = 15.5;
    s.exposure = 1.32;
    s.carX = 1083.5;
    s.carZ = -335.8;
    s.carYaw = -32.0 * deg;
    s.steerWheel = 0.25;
    s.steerRoad = 0.08;
    s.mockSpeedKmh = 20.0;
    s.mockRpm = 1350.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 1072.0;
    s.camZ = -344.0;
    s.camH = 2.75;
    s.tgtX = 1085.5;
    s.tgtZ = -333.5;
    s.tgtH = 0.85;
    s.fov = 44.0;
    v.push_back({"3", s});
  }

  // Slide 4: True first-person in-engine cockpit lesson along Friedrich-Ebert-Allee.
  {
    ShotCfg s;
    s.name = "slide_04_cockpit_lesson.jpg";
    s.cockpit = true;
    s.hour = 15.0;
    s.exposure = 1.52;
    s.carX = 440.0;
    s.carZ = -302.6;
    s.carYaw = -85.80 * deg;
    s.lookYaw = 0.0;
    s.lookPitch = -0.19;
    s.zoom = 1.14;
    s.driveFrames = 75;
    s.autoDrive = 0.55;
    s.mockSpeedKmh = 28.0;
    s.mockRpm = 1720.0;
    s.mockGear = 2;
    s.steerWheel = 0.02;
    s.steerRoad = 0.0;
    s.lowBeam = true;
    v.push_back({"4", s});
  }

  // Slide 5: Distinct Fahrschule bay parking maneuver on Europaplatz/Cineplex/Aral parking apron.
  {
    ShotCfg s;
    s.name = "slide_05_parking_maneuver.jpg";
    s.hour = 15.5;
    s.exposure = 1.04;
    s.carX = 801.65;
    s.carZ = -332.6;
    s.carYaw = 0.0;
    s.steerWheel = 1.08;
    s.steerRoad = 0.42;
    s.mockSpeedKmh = 5.0;
    s.mockRpm = 900.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 807.4;
    s.camZ = -334.6;
    s.camH = 1.62;
    s.tgtX = 801.8;
    s.tgtZ = -332.8;
    s.tgtH = 0.78;
    s.fov = 42.0;
    v.push_back({"5", s});
  }
  return v;
}

std::vector<ShotCfg> exploreShots() {
  const double deg = M_PI / 180.0;
  std::vector<ShotCfg> v;

  // --- Parking maneuver candidates (batch 4): front-right 3/4 views showing turned front wheels + right indicator. ---
  {
    ShotCfg s;
    s.name = "xg1_p3_turn_34.jpg";
    s.hour = 15.5;
    s.exposure = 1.10;
    s.carX = 801.65;
    s.carZ = -332.6;
    s.carYaw = 0.0;
    s.steerWheel = 1.08;
    s.steerRoad = 0.42;
    s.mockSpeedKmh = 5.0;
    s.mockRpm = 900.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 807.4;
    s.camZ = -334.6;
    s.camH = 1.62;
    s.tgtX = 801.8;
    s.tgtZ = -332.8;
    s.tgtH = 0.78;
    s.fov = 42.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xg2_p3_turn_fr.jpg";
    s.hour = 15.5;
    s.exposure = 1.08;
    s.carX = 801.65;
    s.carZ = -332.6;
    s.carYaw = 0.0;
    s.steerWheel = 1.08;
    s.steerRoad = 0.42;
    s.mockSpeedKmh = 5.0;
    s.mockRpm = 900.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 806.6;
    s.camZ = -337.3;
    s.camH = 1.68;
    s.tgtX = 801.7;
    s.tgtZ = -332.6;
    s.tgtH = 0.78;
    s.fov = 42.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xg3_p3_turn_wide.jpg";
    s.hour = 15.5;
    s.exposure = 1.10;
    s.carX = 801.65;
    s.carZ = -332.6;
    s.carYaw = 0.0;
    s.steerWheel = 1.08;
    s.steerRoad = 0.42;
    s.mockSpeedKmh = 5.0;
    s.mockRpm = 900.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 805.2;
    s.camZ = -339.0;
    s.camH = 1.78;
    s.tgtX = 801.7;
    s.tgtZ = -332.4;
    s.tgtH = 0.82;
    s.fov = 46.0;
    v.push_back(s);
  }

  // --- Parking maneuver candidates (batch 3): Klingmann wheel-stop bays + P3 Europaplatz bays. ---
  {
    ShotCfg s;
    s.name = "xe1_kling_bay.jpg";
    s.hour = 15.5;
    s.exposure = 1.15;
    s.carX = 977.9;
    s.carZ = 180.35;
    s.carYaw = 0.0;
    s.steerWheel = 0.65;
    s.steerRoad = 0.24;
    s.mockSpeedKmh = 5.0;
    s.mockRpm = 900.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 972.6;
    s.camZ = 186.6;
    s.camH = 1.72;
    s.tgtX = 978.2;
    s.tgtZ = 180.4;
    s.tgtH = 0.78;
    s.fov = 44.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xe2_kling_bay_ft.jpg";
    s.hour = 15.5;
    s.exposure = 1.15;
    s.carX = 977.9;
    s.carZ = 180.35;
    s.carYaw = 0.0;
    s.steerWheel = 0.65;
    s.steerRoad = 0.24;
    s.mockSpeedKmh = 5.0;
    s.mockRpm = 900.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 970.2;
    s.camZ = 175.8;
    s.camH = 1.58;
    s.tgtX = 978.0;
    s.tgtZ = 180.5;
    s.tgtH = 0.78;
    s.fov = 44.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xe3_kling_bay_side.jpg";
    s.hour = 15.5;
    s.exposure = 1.15;
    s.carX = 980.5;
    s.carZ = 180.35;
    s.carYaw = 0.0;
    s.steerWheel = 0.65;
    s.steerRoad = 0.24;
    s.mockSpeedKmh = 5.0;
    s.mockRpm = 900.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 974.8;
    s.camZ = 185.9;
    s.camH = 1.85;
    s.tgtX = 980.8;
    s.tgtZ = 180.5;
    s.tgtH = 0.80;
    s.fov = 46.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xf1_p3_bay.jpg";
    s.hour = 15.5;
    s.exposure = 1.18;
    s.carX = 801.65;
    s.carZ = -332.6;
    s.carYaw = 0.0;
    s.steerWheel = 0.65;
    s.steerRoad = 0.24;
    s.mockSpeedKmh = 5.0;
    s.mockRpm = 900.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 797.2;
    s.camZ = -326.2;
    s.camH = 1.72;
    s.tgtX = 801.9;
    s.tgtZ = -332.8;
    s.tgtH = 0.78;
    s.fov = 44.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xf2_p3_bay_wide.jpg";
    s.hour = 15.5;
    s.exposure = 1.18;
    s.carX = 801.65;
    s.carZ = -332.6;
    s.carYaw = 0.0;
    s.steerWheel = 0.65;
    s.steerRoad = 0.24;
    s.mockSpeedKmh = 5.0;
    s.mockRpm = 900.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 796.2;
    s.camZ = -324.6;
    s.camH = 1.95;
    s.tgtX = 801.9;
    s.tgtZ = -332.8;
    s.tgtH = 0.90;
    s.fov = 48.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xf3_p3_bay_front.jpg";
    s.hour = 15.5;
    s.exposure = 1.18;
    s.carX = 801.65;
    s.carZ = -332.6;
    s.carYaw = 0.0;
    s.steerWheel = 0.65;
    s.steerRoad = 0.24;
    s.mockSpeedKmh = 5.0;
    s.mockRpm = 900.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 806.8;
    s.camZ = -339.2;
    s.camH = 1.72;
    s.tgtX = 801.4;
    s.tgtZ = -332.4;
    s.tgtH = 0.78;
    s.fov = 44.0;
    v.push_back(s);
  }

  // --- True north-up overhead diagnostics and crossing/parking candidates (batch 2). ---
  auto addOver = [&](const char* nm, double x, double z, double h, double fov) {
    ShotCfg s;
    s.name = nm;
    s.placeCar = false;
    s.hour = 15.5;
    s.exposure = 1.20;
    s.camX = x;
    s.camZ = z + 1.5;
    s.camH = h;
    s.tgtX = x;
    s.tgtZ = z;
    s.tgtH = 0.0;
    s.fov = fov;
    v.push_back(s);
  };
  addOver("xa1_tha_court_over.jpg", 848.0, 210.0, 42.0, 55.0);
  addOver("xa2_tha_street_over.jpg", 800.0, 190.0, 40.0, 55.0);
  addOver("xa3_kling_over.jpg", 946.0, 198.0, 46.0, 55.0);
  addOver("xa4_aral_p3_over.jpg", 842.0, -316.0, 46.0, 55.0);
  addOver("xa5_aral_fc_over.jpg", 842.0, -422.0, 36.0, 55.0);
  addOver("xa6_crossB_over.jpg", 572.0, -5.0, 55.0, 55.0);
  addOver("xa7_crossA_over.jpg", 988.0, -27.0, 55.0, 55.0);

  // CrossB brighter / reframed variants (Rudolf-Diesel-Str at ZOB west; crossing id 1).
  {
    ShotCfg s;
    s.name = "xb1_crossB_165.jpg";
    s.hour = 16.5;
    s.exposure = 1.32;
    s.carX = 560.56;
    s.carZ = 0.32;
    s.carYaw = -0.0568;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 47;
    s.tramS = 4.5;
    s.tramDir = -1;
    s.crossingTime = 16.0;
    s.camX = 549.8;
    s.camZ = 8.8;
    s.camH = 1.85;
    s.tgtX = 565.0;
    s.tgtZ = -4.5;
    s.tgtH = 1.0;
    s.fov = 45.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xb2_crossB_170.jpg";
    s.hour = 17.0;
    s.exposure = 1.38;
    s.carX = 560.56;
    s.carZ = 0.32;
    s.carYaw = -0.0568;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 47;
    s.tramS = 4.5;
    s.tramDir = -1;
    s.crossingTime = 16.0;
    s.camX = 548.2;
    s.camZ = -1.2;
    s.camH = 1.75;
    s.tgtX = 566.0;
    s.tgtZ = -4.5;
    s.tgtH = 0.95;
    s.fov = 46.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xb3_crossB_165b.jpg";
    s.hour = 16.5;
    s.exposure = 1.34;
    s.carX = 560.56;
    s.carZ = 0.32;
    s.carYaw = -0.0568;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 47;
    s.tramS = 4.5;
    s.tramDir = -1;
    s.crossingTime = 16.0;
    s.camX = 554.5;
    s.camZ = 9.5;
    s.camH = 2.25;
    s.tgtX = 567.0;
    s.tgtZ = -5.0;
    s.tgtH = 1.05;
    s.fov = 48.0;
    v.push_back(s);
  }

  // CrossA (Kirchbaunaer Str K22 full-barrier crossing, crossing ids at 983/993 -28).
  {
    ShotCfg s;
    s.name = "xc1_crossA_front.jpg";
    s.hour = 15.5;
    s.exposure = 1.25;
    s.carX = 995.0;
    s.carZ = -20.4;
    s.carYaw = -13.0 * deg;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 1837;
    s.tramS = 186.0;
    s.tramDir = +1;
    s.crossingTime = 16.0;
    s.camX = 978.8;
    s.camZ = -36.5;
    s.camH = 1.80;
    s.tgtX = 993.0;
    s.tgtZ = -23.5;
    s.tgtH = 0.95;
    s.fov = 44.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xc2_crossA_wide.jpg";
    s.hour = 15.5;
    s.exposure = 1.25;
    s.carX = 995.0;
    s.carZ = -20.4;
    s.carYaw = -13.0 * deg;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 1837;
    s.tramS = 186.0;
    s.tramDir = +1;
    s.crossingTime = 16.0;
    s.camX = 979.0;
    s.camZ = -42.0;
    s.camH = 2.20;
    s.tgtX = 993.5;
    s.tgtZ = -24.0;
    s.tgtH = 1.05;
    s.fov = 48.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xc3_crossA_rear.jpg";
    s.hour = 15.5;
    s.exposure = 1.25;
    s.carX = 995.0;
    s.carZ = -20.4;
    s.carYaw = -13.0 * deg;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 1837;
    s.tramS = 186.0;
    s.tramDir = +1;
    s.crossingTime = 16.0;
    s.camX = 985.0;
    s.camZ = -8.0;
    s.camH = 1.85;
    s.tgtX = 992.5;
    s.tgtZ = -24.0;
    s.tgtH = 1.0;
    s.fov = 44.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xc4_crossA_rearR.jpg";
    s.hour = 15.5;
    s.exposure = 1.25;
    s.carX = 995.0;
    s.carZ = -20.4;
    s.carYaw = -13.0 * deg;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 1837;
    s.tramS = 186.0;
    s.tramDir = +1;
    s.crossingTime = 16.0;
    s.camX = 1004.0;
    s.camZ = -9.5;
    s.camH = 2.05;
    s.tgtX = 992.0;
    s.tgtZ = -24.5;
    s.tgtH = 1.05;
    s.fov = 48.0;
    v.push_back(s);
  }

  // Scirocco closer low-angle refinements.
  {
    ShotCfg s;
    s.name = "xd1_scirocco.jpg";
    s.hour = 15.5;
    s.exposure = 1.30;
    s.carX = 1083.5;
    s.carZ = -335.8;
    s.carYaw = -32.0 * deg;
    s.steerWheel = 0.25;
    s.steerRoad = 0.08;
    s.mockSpeedKmh = 20.0;
    s.mockRpm = 1350.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 1078.2;
    s.camZ = -349.5;
    s.camH = 2.10;
    s.tgtX = 1084.6;
    s.tgtZ = -335.4;
    s.tgtH = 0.88;
    s.fov = 42.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "xd2_scirocco.jpg";
    s.hour = 15.5;
    s.exposure = 1.30;
    s.carX = 1083.5;
    s.carZ = -335.8;
    s.carYaw = -32.0 * deg;
    s.steerWheel = 0.25;
    s.steerRoad = 0.08;
    s.mockSpeedKmh = 20.0;
    s.mockRpm = 1350.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 1081.5;
    s.camZ = -351.0;
    s.camH = 2.25;
    s.tgtX = 1084.2;
    s.tgtZ = -335.2;
    s.tgtH = 0.85;
    s.fov = 43.0;
    v.push_back(s);
  }

  // --- North-up diagnostic top-down views of parking lots (dt = 30 m south of target). ---
  auto addTop = [&](const char* nm, double x, double z, double h, double fov) {
    ShotCfg s;
    s.name = nm;
    s.placeCar = false;
    s.hour = 15.5;
    s.exposure = 1.15;
    s.camX = x;
    s.camZ = z + 30.0;
    s.camH = h;
    s.tgtX = x;
    s.tgtZ = z;
    s.tgtH = 0.0;
    s.fov = fov;
    v.push_back(s);
  };
  addTop("x96_tha_bays_top.jpg", 980.0, 196.0, 16.0, 60.0);
  addTop("x97_aral_p3_top.jpg", 840.0, -310.0, 16.0, 60.0);
  addTop("x98_aral_fc_top.jpg", 835.0, -410.0, 14.0, 60.0);
  addTop("x99_tha_apt_top.jpg", 815.0, 196.0, 14.0, 60.0);

  // --- Second-pass exploratory shots (ground fix, crossing B, roundabout, parking overviews). ---
  {
    ShotCfg s;
    s.name = "x90_tha_lot_top.jpg";
    s.placeCar = false;
    s.hour = 15.5;
    s.exposure = 1.15;
    s.camX = 848.0;
    s.camZ = 212.0;
    s.camH = 18.0;
    s.tgtX = 848.6;
    s.tgtZ = 212.4;
    s.tgtH = 0.0;
    s.fov = 60.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x91_aral_top.jpg";
    s.placeCar = false;
    s.hour = 15.5;
    s.exposure = 1.15;
    s.camX = 843.0;
    s.camZ = -420.0;
    s.camH = 16.0;
    s.tgtX = 843.6;
    s.tgtZ = -419.4;
    s.tgtH = 0.0;
    s.fov = 60.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x92_markt_top.jpg";
    s.placeCar = false;
    s.hour = 15.5;
    s.exposure = 1.15;
    s.camX = 835.0;
    s.camZ = -140.0;
    s.camH = 18.0;
    s.tgtX = 835.6;
    s.tgtZ = -139.4;
    s.tgtH = 0.0;
    s.fov = 60.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x01_groundcheck_tha.jpg";
    s.hour = 15.5;
    s.exposure = 1.18;
    s.carX = 789.8;
    s.carZ = 196.5;
    s.carYaw = 3.93 * deg;
    s.mockSpeedKmh = 26.0;
    s.mockRpm = 1550.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 783.2;
    s.camZ = 189.5;
    s.camH = 1.55;
    s.tgtX = 789.8;
    s.tgtZ = 196.8;
    s.tgtH = 0.75;
    s.fov = 44.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x93a_crossB.jpg";
    s.hour = 15.5;
    s.exposure = 1.24;
    s.carX = 560.56;
    s.carZ = 1.70;
    s.carYaw = -0.0568;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 47;
    s.tramS = 5.0;
    s.tramDir = -1;
    s.crossingTime = 16.0;
    s.camX = 556.2;
    s.camZ = 8.5;
    s.camH = 1.75;
    s.tgtX = 562.0;
    s.tgtZ = -0.5;
    s.tgtH = 0.85;
    s.fov = 42.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x93b_crossB.jpg";
    s.hour = 15.5;
    s.exposure = 1.24;
    s.carX = 560.56;
    s.carZ = 1.70;
    s.carYaw = -0.0568;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 47;
    s.tramS = 5.0;
    s.tramDir = -1;
    s.crossingTime = 16.0;
    s.camX = 553.8;
    s.camZ = 11.8;
    s.camH = 2.05;
    s.tgtX = 567.0;
    s.tgtZ = -4.5;
    s.tgtH = 1.0;
    s.fov = 46.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x93c_crossB.jpg";
    s.hour = 15.5;
    s.exposure = 1.24;
    s.carX = 560.56;
    s.carZ = 1.70;
    s.carYaw = -0.0568;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 47;
    s.tramS = 5.0;
    s.tramDir = -1;
    s.crossingTime = 16.0;
    s.camX = 550.5;
    s.camZ = 10.0;
    s.camH = 2.15;
    s.tgtX = 568.0;
    s.tgtZ = -5.5;
    s.tgtH = 1.1;
    s.fov = 50.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x93d_crossB.jpg";
    s.hour = 15.5;
    s.exposure = 1.24;
    s.carX = 560.56;
    s.carZ = 1.70;
    s.carYaw = -0.0568;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.mockGear = 1;
    s.tramKind = 1;
    s.tramPath = 47;
    s.tramS = 5.0;
    s.tramDir = -1;
    s.crossingTime = 16.0;
    s.camX = 555.0;
    s.camZ = 13.5;
    s.camH = 2.0;
    s.tgtX = 570.0;
    s.tgtZ = -6.0;
    s.tgtH = 1.15;
    s.fov = 44.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x95a_scirocco.jpg";
    s.hour = 15.5;
    s.exposure = 1.30;
    s.carX = 1083.5;
    s.carZ = -335.8;
    s.carYaw = -32.0 * deg;
    s.steerWheel = 0.25;
    s.steerRoad = 0.08;
    s.mockSpeedKmh = 20.0;
    s.mockRpm = 1350.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 1084.5;
    s.camZ = -356.0;
    s.camH = 1.45;
    s.tgtX = 1084.0;
    s.tgtZ = -334.5;
    s.tgtH = 0.80;
    s.fov = 44.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x95b_scirocco.jpg";
    s.hour = 15.5;
    s.exposure = 1.30;
    s.carX = 1083.5;
    s.carZ = -335.8;
    s.carYaw = -32.0 * deg;
    s.steerWheel = 0.25;
    s.steerRoad = 0.08;
    s.mockSpeedKmh = 20.0;
    s.mockRpm = 1350.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 1068.5;
    s.camZ = -353.0;
    s.camH = 1.55;
    s.tgtX = 1084.0;
    s.tgtZ = -334.2;
    s.tgtH = 0.82;
    s.fov = 46.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x95c_scirocco.jpg";
    s.hour = 15.5;
    s.exposure = 1.30;
    s.carX = 1083.5;
    s.carZ = -335.8;
    s.carYaw = -32.0 * deg;
    s.steerWheel = 0.25;
    s.steerRoad = 0.08;
    s.mockSpeedKmh = 20.0;
    s.mockRpm = 1350.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 1079.0;
    s.camZ = -351.0;
    s.camH = 2.35;
    s.tgtX = 1084.5;
    s.tgtZ = -334.5;
    s.tgtH = 0.85;
    s.fov = 46.0;
    v.push_back(s);
  }

  // Slide 1 candidates: closer, lower 3/4 street shots of white FAHRSCHULE at THA 5-7.
  {
    ShotCfg s;
    s.name = "x01a_tha_hero.jpg";
    s.hour = 15.5;
    s.carX = 789.8;
    s.carZ = 196.5;
    s.carYaw = 3.93 * deg;
    s.mockSpeedKmh = 26.0;
    s.mockRpm = 1550.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 783.2;
    s.camZ = 189.5;
    s.camH = 1.55;
    s.tgtX = 789.8;
    s.tgtZ = 196.8;
    s.tgtH = 0.75;
    s.fov = 44.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x01b_tha_wide.jpg";
    s.hour = 15.5;
    s.carX = 789.8;
    s.carZ = 196.5;
    s.carYaw = 3.93 * deg;
    s.mockSpeedKmh = 26.0;
    s.mockRpm = 1550.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 780.8;
    s.camZ = 186.5;
    s.camH = 1.80;
    s.tgtX = 790.5;
    s.tgtZ = 197.2;
    s.tgtH = 0.85;
    s.fov = 48.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x01c_tha_low.jpg";
    s.hour = 15.5;
    s.carX = 789.8;
    s.carZ = 196.5;
    s.carYaw = 3.93 * deg;
    s.mockSpeedKmh = 26.0;
    s.mockRpm = 1550.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 782.5;
    s.camZ = 191.0;
    s.camH = 1.45;
    s.tgtX = 789.8;
    s.tgtZ = 196.8;
    s.tgtH = 0.70;
    s.fov = 42.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x01d_tha_exposure.jpg";
    s.hour = 15.5;
    s.exposure = 1.22;
    s.carX = 789.8;
    s.carZ = 196.5;
    s.carYaw = 3.93 * deg;
    s.mockSpeedKmh = 26.0;
    s.mockRpm = 1550.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 783.2;
    s.camZ = 189.5;
    s.camH = 1.55;
    s.tgtX = 789.8;
    s.tgtZ = 196.8;
    s.tgtH = 0.75;
    s.fov = 44.0;
    v.push_back(s);
  }

  // Slide 2 candidates around ZOB.
  {
    ShotCfg s;
    s.name = "x11_zob_arch.jpg";
    s.hour = 15.5;
    s.exposure = 1.28;
    s.carX = 766.0;
    s.carZ = -22.2;
    s.carYaw = 180.0 * deg;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.tramKind = 2;  // tram_ngt6c
    s.tramPath = 1961;
    s.tramS = 40.0;
    s.tramDir = -1;
    s.camX = 753.5;
    s.camZ = -29.0;
    s.camH = 2.4;
    s.tgtX = 765.5;
    s.tgtZ = -18.5;
    s.tgtH = 1.3;
    s.fov = 46.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x12_zob_arch_exp.jpg";
    s.hour = 15.5;
    s.exposure = 1.42;
    s.carX = 766.0;
    s.carZ = -22.2;
    s.carYaw = 180.0 * deg;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.tramKind = 1;  // tram_n8c
    s.tramPath = 1961;
    s.tramS = 40.0;
    s.tramDir = -1;
    s.camX = 753.5;
    s.camZ = -29.0;
    s.camH = 2.4;
    s.tgtX = 765.5;
    s.tgtZ = -18.5;
    s.tgtH = 1.3;
    s.fov = 46.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x13_zob_south_plaza.jpg";
    s.hour = 15.5;
    s.exposure = 1.30;
    s.carX = 697.2;
    s.carZ = -9.2;
    s.carYaw = 0.0;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.tramKind = 1;
    s.tramPath = 1962;
    s.tramS = 68.0;
    s.tramDir = +1;
    s.camX = 709.0;
    s.camZ = -2.5;
    s.camH = 1.8;
    s.tgtX = 692.0;
    s.tgtZ = -14.0;
    s.tgtH = 1.2;
    s.fov = 50.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x14_zob_crossing_north.jpg";
    s.hour = 15.5;
    s.exposure = 1.32;
    s.carX = 712.0;
    s.carZ = -27.4;
    s.carYaw = 95.0 * deg;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.tramKind = 1;
    s.tramPath = 1962;
    s.tramS = 68.0;
    s.tramDir = +1;
    s.camX = 722.0;
    s.camZ = -34.0;
    s.camH = 2.2;
    s.tgtX = 700.0;
    s.tgtZ = -18.0;
    s.tgtH = 1.3;
    s.fov = 46.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x15_zob_east_tram.jpg";
    s.hour = 15.5;
    s.exposure = 1.30;
    s.carX = 772.0;
    s.carZ = -24.0;
    s.carYaw = 160.0 * deg;
    s.brake = true;
    s.lowBeam = true;
    s.mockRpm = 850.0;
    s.tramKind = 2;
    s.tramPath = 1961;
    s.tramS = 50.0;
    s.tramDir = -1;
    s.camX = 742.0;
    s.camZ = -3.0;
    s.camH = 1.95;
    s.tgtX = 756.0;
    s.tgtZ = -17.5;
    s.tgtH = 1.2;
    s.fov = 46.0;
    v.push_back(s);
  }

  // Slide 3 candidates around Scirocco roundabout, low 3/4 hero framing.
  {
    ShotCfg s;
    s.name = "x31_scirocco_hero.jpg";
    s.hour = 15.5;
    s.exposure = 1.10;
    s.carX = 1082.0;
    s.carZ = -336.5;
    s.carYaw = -28.0 * deg;
    s.steerWheel = 0.22;
    s.steerRoad = 0.07;
    s.mockSpeedKmh = 20.0;
    s.mockRpm = 1350.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 1069.5;
    s.camZ = -347.5;
    s.camH = 1.45;
    s.tgtX = 1084.0;
    s.tgtZ = -334.0;
    s.tgtH = 0.95;
    s.fov = 46.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x32_scirocco_low.jpg";
    s.hour = 15.5;
    s.exposure = 1.10;
    s.carX = 1083.5;
    s.carZ = -335.8;
    s.carYaw = -32.0 * deg;
    s.steerWheel = 0.25;
    s.steerRoad = 0.08;
    s.mockSpeedKmh = 20.0;
    s.mockRpm = 1350.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 1072.0;
    s.camZ = -344.0;
    s.camH = 1.40;
    s.tgtX = 1085.5;
    s.tgtZ = -333.5;
    s.tgtH = 0.95;
    s.fov = 44.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x33_scirocco_ring.jpg";
    s.hour = 15.5;
    s.exposure = 1.10;
    s.carX = 1078.5;
    s.carZ = -344.0;
    s.carYaw = -65.0 * deg;
    s.steerWheel = 0.30;
    s.steerRoad = 0.10;
    s.mockSpeedKmh = 18.0;
    s.mockRpm = 1300.0;
    s.mockGear = 2;
    s.lowBeam = true;
    s.camX = 1066.5;
    s.camZ = -354.0;
    s.camH = 1.40;
    s.tgtX = 1080.0;
    s.tgtZ = -340.0;
    s.tgtH = 0.95;
    s.fov = 46.0;
    v.push_back(s);
  }

  // Slide 4 cockpit variants: brightness, pitch and zoom sweep.
  for (double pitch : {-0.14, -0.19, -0.24}) {
    for (double zoom : {1.14, 1.24}) {
      ShotCfg s;
      char nm[96];
      std::snprintf(nm, sizeof nm, "x4p_p%02d_z%02d.jpg", static_cast<int>(std::lround(-pitch * 100)),
                    static_cast<int>(std::lround(zoom * 100)));
      s.name = nm;
      s.cockpit = true;
      s.hour = 15.0;
      s.exposure = 1.52;
      s.carX = 440.0;
      s.carZ = -302.6;
      s.carYaw = -85.80 * deg;
      s.lookYaw = 0.0;
      s.lookPitch = pitch;
      s.zoom = zoom;
      s.driveFrames = 75;
      s.autoDrive = 0.55;
      s.mockSpeedKmh = 28.0;
      s.mockRpm = 1720.0;
      s.mockGear = 2;
      s.steerWheel = 0.02;
      s.lowBeam = true;
      v.push_back(s);
    }
  }

  // Slide 5 candidates.
  {
    ShotCfg s;
    s.name = "x51_park_cobble_low.jpg";
    s.hour = 15.5;
    s.exposure = 1.10;
    s.carX = 805.5;
    s.carZ = 159.9;
    s.carYaw = -82.0 * deg;
    s.steerWheel = -1.15;
    s.steerRoad = -0.35;
    s.mockSpeedKmh = 0.0;
    s.mockRpm = 860.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.camX = 801.5;
    s.camZ = 154.3;
    s.camH = 2.0;
    s.tgtX = 807.0;
    s.tgtZ = 160.8;
    s.tgtH = 0.8;
    s.fov = 42.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x52_park_curb_threeq.jpg";
    s.hour = 15.5;
    s.exposure = 1.10;
    s.carX = 790.9;
    s.carZ = 196.2;
    s.carYaw = 3.93 * deg;
    s.steerWheel = 0.0;
    s.steerRoad = 0.0;
    s.mockSpeedKmh = 0.0;
    s.mockRpm = 860.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.handbrake = 1.0;
    s.indicator = 1;
    s.camX = 783.5;
    s.camZ = 189.0;
    s.camH = 1.85;
    s.tgtX = 791.0;
    s.tgtZ = 196.0;
    s.tgtH = 0.72;
    s.fov = 46.0;
    v.push_back(s);
  }
  {
    ShotCfg s;
    s.name = "x53_park_curb_side.jpg";
    s.hour = 15.5;
    s.exposure = 1.10;
    s.carX = 790.2;
    s.carZ = 197.2;
    s.carYaw = 4.5 * deg;
    s.steerWheel = 0.85;
    s.steerRoad = 0.28;
    s.mockSpeedKmh = 0.0;
    s.mockRpm = 860.0;
    s.mockGear = 1;
    s.lowBeam = true;
    s.indicator = 1;
    s.camX = 795.8;
    s.camZ = 201.5;
    s.camH = 1.55;
    s.tgtX = 789.8;
    s.tgtZ = 194.5;
    s.tgtH = 0.75;
    s.fov = 46.0;
    v.push_back(s);
  }
  return v;
}

// ---------------------------------------------------------------------------
// Engine helpers
// ---------------------------------------------------------------------------

struct WorldRig {
  DataPaths paths;
};

void updateVehicleRoot(Game& game) {
  Vehicle& v = *game.vehicle;
  std::array<double, 3> mp{};
  v.getModelPosition(mp.data());
  auto root = game.model().root;
  root->position.set(mp[0], mp[1], mp[2]);
  root->quaternion.set(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
  root->updateMatrixWorld(true);
}

void setupRenderer(Game& game) {
  App& app = game.app;
  Renderer& r = app.renderer;
  r.toneMapping = true;
  r.toneMappingExposure = 1.08;
  r.shadowMap.enabled = true;
  r.shadowMap.every = 1;
  r.shadowMap.autoUpdate = true;
  r.shadowMap.targetsReuse = true;
  app.tiles->viewRadius = 1800.0;
  app.tiles->maxConcurrent = 12;
  app.tiles->setFacades(true);
  app.setShadows(3072, 140.0);
  app.sky.fog->near = 1500.0;
  app.sky.fog->far = 4500.0;
  app.camera->far = 5000.0;
  app.camera->near = 0.15;
  app.camera->aspect = static_cast<double>(kWidth) / static_cast<double>(kHeight);
  app.camera->updateProjectionMatrix();
  app.sky.setLook(true, false);
  if (game.far) {
    game.far->group->visible = true;
    game.far->radius = 20000.0;
    game.far->inner = 1600.0;
    game.far->setSky(app.sky.uSunDir, app.sky.uZenith, app.sky.uHorizon, app.sky.uSunColor);
    if (!game.far->ready() && app.map) {
      std::shared_ptr<const Bytes> buf = plat::native::wait(app.map->far());
      if (buf) {
        std::optional<FarGround> fg = parseFar(*buf);
        if (fg) game.far->set(std::move(*fg));
      }
    }
  }
  if (game.landmarks) {
    game.landmarks->setMaxActive(800);
    game.landmarks->setMaxMemoryBytes(1536ull * 1024ull * 1024ull);
    game.landmarks->setNight(0.0, std::get<Vector3>(app.sky.uSunDir->value),
                             std::get<Color>(app.sky.uZenith->value), std::get<Color>(app.sky.uHorizon->value));
  }
  applyWorldLook(game);
}

void applyClock(Game& game, double hour, double& outNightF) {
  const double june21_2026_utc_ms = 1782000000000.0;
  const double utcMs = june21_2026_utc_ms + (hour - 2.0) * 3600000.0;
  gameClock.set(utcMs);
  game.clockJumped();
  App& app = game.app;
  const SunPlace sun = sunAt(utcMs);
  outNightF = landmarkNightFactor(sun.elevation);
  const Vector3 sunDir = std::get<Vector3>(app.sky.uSunDir->value);
  const Color zenith = std::get<Color>(app.sky.uZenith->value);
  const Color horizon = std::get<Color>(app.sky.uHorizon->value);
  if (game.landmarks) game.landmarks->setNight(outNightF, sunDir, zenith, horizon);
  if (game.props) {
    game.props->treeModels.setSky(app.sky.uSunDir, app.sky.uSunColor);
    game.props->setNight(0.0, false, 0);
  }
  if (game.far) game.far->setSky(app.sky.uSunDir, app.sky.uZenith, app.sky.uHorizon, app.sky.uSunColor);
}

void settleWorld(Game& game, double cx, double cz, double dirX, double dirZ, int maxFrames = 900, bool quiet = false) {
  App& app = game.app;
  app.tiles->viewRadius = 1800.0;
  app.tiles->maxConcurrent = 12;
  if (game.landmarks) game.landmarks->setMaxActive(800);
  LandmarkRenderer::Stats st;
  size_t prevLoaded = static_cast<size_t>(-1), prevVis = static_cast<size_t>(-1), prevBytes = static_cast<size_t>(-1);
  int stable = 0;
  for (int i = 0; i < maxFrames; i++) {
    plat::native::pump();
    app.tiles->update(cx, cz);
    if (game.props) game.props->update(cx, cz, dirX, dirZ);
    if (game.landmarks) game.landmarks->update(cx, cz, *app.tiles, true, 1.25);
    if (game.far) game.far->update(cx, cz, 8);
    if (game.landmarks) st = game.landmarks->stats();
    const bool tilesDone = app.tiles->settled();
    const bool fetchDone = st.inflightFetches == 0;
    if (tilesDone && fetchDone && i >= 2) {
      if (st.loadedBuildings == prevLoaded && st.visibleBuildings == prevVis && st.estimatedBytes == prevBytes) {
        if (++stable >= 3) break;
      } else {
        stable = 0;
      }
    } else {
      stable = 0;
    }
    prevLoaded = st.loadedBuildings;
    prevVis = st.visibleBuildings;
    prevBytes = st.estimatedBytes;
  }
  for (int i = 0; i < 10; i++) {
    plat::native::pump();
    app.tiles->update(cx, cz);
  }
  if (game.landmarks) {
    game.landmarks->update(cx, cz, *app.tiles, true, 1.25);
    st = game.landmarks->stats();
  }
  // Wait for asynchronous glTF image decodes on worker threads (landmarks, trams, vehicles) before rendering.
  for (int w = 0; w < 200; w++) {
    size_t pendingTex = 0;
    if (app.scene) {
      app.scene->traverse([&pendingTex](Object3D& o) {
        if (o.type != ObjectType::Mesh) return;
        const auto& m = static_cast<const Mesh&>(o);
        if (!m.material) return;
        for (const TexturePtr& t : {m.material->map, m.material->emissiveMap, m.material->alphaMap}) {
          if (t && !t->image && !t->canvas && (!t->data || t->data->empty()) && t->width == 0) pendingTex++;
        }
      });
    }
    if (pendingTex == 0) break;
    plat::native::wait(plat::sleep(15));
  }
  if (game.props) game.props->update(cx, cz, dirX, dirZ);
  app.tiles->lookFollow(cx, cz);
  if (game.far) {
    for (int i = 0; i < 4; i++) game.far->update(cx, cz, 24);
  }
  if (game.signs) game.signs->flush();
  if (!quiet) {
    std::printf("[slides] settle (%.1f, %.1f): tiles=%zu lm=%zu/%zu inflight=%zu bytes=%.0fMB\n", cx, cz,
                app.tiles->tiles.size(), st.loadedBuildings, st.manifestBuildings, st.inflightFetches,
                static_cast<double>(st.estimatedBytes) / (1024.0 * 1024.0));
  }
}

double sampleGroundOrZero(Game& game, double x, double z) {
  const double tile = game.app.tiles ? game.app.tiles->heightAt(x, z) : NAN;
  if (game.ground) {
    GroundSample gs;
    const double yRef = std::isfinite(tile) ? tile + 3.0 : NAN;
    game.ground->sample(x, z, yRef, gs);
    if (std::isfinite(gs.y)) return gs.y;
  }
  const double y = game.groundHeight(x, z);
  if (std::isfinite(y)) return y;
  return std::isfinite(tile) ? tile : 0.0;
}

void placeCarOnSettledGround(Game& game, const ShotCfg& cfg) {
  Vehicle& v = *game.vehicle;
  const double tile = game.app.tiles ? game.app.tiles->heightAt(cfg.carX, cfg.carZ) : NAN;
  const double gyCar = sampleGroundOrZero(game, cfg.carX, cfg.carZ);
  v.teleport(cfg.carX, gyCar + 0.01, cfg.carZ, cfg.carYaw);
  DriverInput d;
  d.brake = 1.0;
  d.handbrake = cfg.handbrake > 0.5 ? 1.0 : 0.0;
  d.gear = 1;
  d.ignition = true;
  for (int i = 0; i < 60; i++) v.step(1.0 / 240.0, d);
  std::array<double, 3> mp{};
  v.getModelPosition(mp.data());
  double wy[4]{};
  v.getWheelHeights(wy);
  std::printf("[slides] car ground: tile=%.3f road=%.3f settledY=%.3f dxz=%.3f yaw=%.1f wheelY=(%.3f,%.3f,%.3f,%.3f) contact=(%d,%d,%d,%d)\n",
              tile, gyCar, mp[1], std::hypot(mp[0] - cfg.carX, mp[2] - cfg.carZ), v.yaw * 180.0 / M_PI,
              wy[0], wy[1], wy[2], wy[3], v.wheels[0].contact ? 1 : 0, v.wheels[1].contact ? 1 : 0,
              v.wheels[2].contact ? 1 : 0, v.wheels[3].contact ? 1 : 0);
}

void updateCrossingState(Game& game, const ShotCfg& cfg) {
  if (cfg.crossingTime <= 0.0 || !game.levelCrossings || !game.crossingView) return;
  const int steps = std::max(1, static_cast<int>(std::lround(cfg.crossingTime / 0.1)));
  for (int i = 0; i < steps; i++) game.levelCrossings->update(0.1, cfg.carX, cfg.carZ);
  if (game.signs && game.app.tiles) {
    for (auto& [key, tilePtr] : game.app.tiles->tiles) {
      (void)key;
      if (!tilePtr || tilePtr->header.signs.empty()) continue;
      const TileHeader& th = tilePtr->header;
      const double reach = th.size * 0.5 + 32.0;
      for (const auto& cp : game.levelCrossings->list) {
        if (!cp || passive(*cp)) continue;
        if (std::abs(cp->x - th.cx) <= reach && std::abs(cp->z - th.cz) <= reach) {
          game.signs->rebuildTile(*tilePtr);
          break;
        }
      }
    }
  }
  for (const auto& cp : game.levelCrossings->list) {
    if (!cp) continue;
    const double dd = std::hypot(cp->x - cfg.carX, cp->z - cfg.carZ);
    if (dd < 45.0) {
      std::printf("[slides] crossing id=%d at=(%.1f,%.1f) d=%.1f eq=%s/%s/%d hits=%zu phase=%s lower=%.2f eta=%.1f occ=%d\n",
                  cp->id, cp->x, cp->z, dd, cp->eq.barrier.c_str(), cp->eq.light.c_str(), cp->eq.bell ? 1 : 0,
                  cp->hits.size(), cp->phase.c_str(), cp->lower, cp->eta, cp->occupied ? 1 : 0);
    }
  }
  game.crossingView->update(*game.levelCrossings, game.signs.get(), cfg.camX, cfg.camZ, game.time);
}

void configureVehicleVisual(Game& game, const ShotCfg& cfg) {
  Vehicle& v = *game.vehicle;
  const bool autoBox = v.spec.transmission == "automatic";
  v.speed = cfg.mockSpeedKmh / 3.6;
  v.rpm = cfg.mockRpm;
  v.engineRunning = true;
  v.engineLoad = 0.15;
  v.gear = cfg.mockGear;
  v.steerWheelAngle = cfg.steerWheel;
  v.wheels[0].steer = cfg.steerRoad;
  v.wheels[1].steer = cfg.steerRoad;
  v.wheels[2].steer = 0.0;
  v.wheels[3].steer = 0.0;
  Controls& c = game.input->c;
  c.throttle = 0.0;
  c.brake = 0.0;
  c.handbrake = cfg.handbrake;
  c.gear = autoBox ? 1 : cfg.mockGear;
  c.ignition = true;
  c.lowBeam = cfg.lowBeam;
  c.highBeam = false;
  c.indicator = cfg.indicator;
  c.hazard = false;
  c.seatbelt = true;
  game.driver.throttle = 0.0;
  game.driver.brake = cfg.brake ? 0.85 : 0.0;
  game.driver.handbrake = cfg.handbrake;
  game.driver.gear = c.gear;
  game.driver.ignition = true;
  game.visual.braking = cfg.brake;
  updateVehicleRoot(game);
  game.updateVisuals(0.0);
  if (cfg.indicator != 0) {
    game.visual.indicator = cfg.indicator;
    game.visual.blinkOn = true;
    if (PlayerCar* pc = game.playerCar()) pc->update(game.visual, 0.0, game.time);
  }
  if (cfg.brake) {
    game.visual.braking = true;
    game.visual.brake = game.driver.brake;
    if (PlayerCar* pc = game.playerCar()) pc->update(game.visual, 0.0, game.time);
  }
  // Boost the active-side amber turn bulb slightly so the lit indicator reads clearly in bright daylight promo shots.
  if (cfg.indicator != 0) {
    if (PlayerCar* pc = game.playerCar()) {
      if (ExpVehicleRig* rig = pc->exterior.expRig()) {
        if (rig->holder) {
          const std::string suffix = cfg.indicator > 0 ? "_r" : "_l";
          rig->holder->traverse([&](Object3D& o) {
            if (o.type != ObjectType::Mesh) return;
            auto& m = static_cast<Mesh&>(o);
            if (!m.material) return;
            const std::string mn = toLowerStr(m.material->name);
            const std::string on = toLowerStr(o.name);
            if (mn.find("amber_bulb") != std::string::npos && on.size() >= 2 &&
                on.compare(on.size() - 2, 2, suffix) == 0) {
              m.material->emissiveIntensity = 8.0;
            }
          });
        }
      }
    }
  }
}

void spawnTramIfNeeded(Game& game, const ShotCfg& cfg) {
  if (cfg.tramKind <= 0 || !game.rail) return;
  RailTraffic& rt = *game.rail;
  // The Baunatal ZOB rail pieces are tagged RAIL_TRAIN in the map cache; retag as
  // city tram so the 3D DUEWAG tram consist (3 x 9.4 m) and KVG livery are used.
  for (const int pi : {1839, 1962, 1961, 47, 1837}) {
    if (pi >= 0 && pi < static_cast<int>(rt.net.paths.size())) rt.net.paths[static_cast<size_t>(pi)].kind = RAIL_TRAM;
  }
  rt.target = 0;
  rt.far = 3000.0;
  rt.clear();
  RailVehicle* rv = rt.spawnAt(cfg.tramPath, cfg.tramS, cfg.tramDir, 0.0, "single");
  if (!rv) {
    std::fprintf(stderr, "[slides] WARN: tram spawnAt failed (path=%d s=%.1f)\n", cfg.tramPath, cfg.tramS);
    return;
  }
  if (cfg.tramKind == 2) rv->id = 2;  // even id selects tram_ngt6c; odd selects tram_n8c
  rv->kind = RAIL_TRAM;
  rv->speed = 0.0;
  rv->dwell = 180.0;
  rv->panto = 1.0;
  rv->doors = 0.0;
  rv->doorSide = 0;
  rv->player = false;
  std::printf("[slides] tram spawned: id=%d kind=%d consLen=%.1f cars=%zu front=(%.1f,%.1f)\n", rv->id, rv->kind,
              consistLength(*rv->consist), rv->cars.size(), rv->cars.empty() ? 0.0 : rv->cars[0].x,
              rv->cars.empty() ? 0.0 : rv->cars[0].z);
}

void renderMirrorsForCockpit(Game& game, Vector3 focus, double farDist) {
  App& app = game.app;
  VehicleModel& model = game.model();
  model.root->updateMatrixWorld(true);
  app.sky.follow(*app.camera, focus);
  app.scene->updateMatrixWorld();
  app.renderer.skipMatrixUpdate = true;
  int rendered = 0;
  for (const std::unique_ptr<Mirror>& m : model.mirrors) {
    if (!m) continue;
    if (!m->enabled) continue;
    if (!(m->externalGlass || (m->mesh && m->mesh->visible))) continue;
    Object3D* parent = m->mesh ? m->mesh->parent : nullptr;
    m->render(app.renderer, *app.scene, (parent ? parent : model.root.get())->matrixWorld, game.eyeWorld, farDist);
    rendered++;
  }
  Mirror* im = model.dualControlsVisible() ? model.instructorMirror() : nullptr;
  if (im && im->enabled) {
    const Vector3 instEye = model.instructorEyeLocal().applyMatrix4(model.root->matrixWorld);
    Object3D* parent = im->mesh ? im->mesh->parent : nullptr;
    im->render(app.renderer, *app.scene, (parent ? parent : model.root.get())->matrixWorld, instEye, farDist);
    rendered++;
  }
  app.renderer.skipMatrixUpdate = false;
  std::printf("[slides] cockpit mirrors rendered: %d\n", rendered);
}

bool renderAndSave(Game& game, const std::string& outPath, bool cockpit, Vector3 focus, double nightF,
                   double exposure = 1.08) {
  App& app = game.app;
  Renderer& r = app.renderer;
  app.renderer.skipMatrixUpdate = false;
  app.renderer.toneMapping = true;
  app.renderer.toneMappingExposure = exposure;
  app.renderer.shadowMap.enabled = true;
  app.renderer.shadowMap.every = 1;
  app.renderer.shadowMap.autoUpdate = true;
  app.renderer.shadowMap.targetsReuse = true;
  app.setShadows(3072, 140.0);
  app.tiles->viewRadius = 1800.0;
  app.sky.fog->near = 1500.0;
  app.sky.fog->far = 4500.0;
  app.camera->far = 5000.0;
  const Vector3 sunDir = std::get<Vector3>(app.sky.uSunDir->value);
  const Color zenith = std::get<Color>(app.sky.uZenith->value);
  const Color horizon = std::get<Color>(app.sky.uHorizon->value);
  if (game.landmarks) game.landmarks->setNight(nightF, sunDir, zenith, horizon);
  if (game.props) {
    game.props->treeModels.setSky(app.sky.uSunDir, app.sky.uSunColor);
    game.props->setNight(0.0, false, 0);
  }
  if (game.far) {
    game.far->setSky(app.sky.uSunDir, app.sky.uZenith, app.sky.uHorizon, app.sky.uSunColor);
    for (int i = 0; i < 3; i++) game.far->update(app.camera->position.x, app.camera->position.z, 24);
  }
  if (game.railActors && game.rail) {
    game.railActors->detail(true);
    game.railActors->view = app.camera.get();
    game.railActors->update(game.rail->vehicles, game.rail->lines);
    game.railActors->group->visible = true;
  }
  if (game.signs) game.signs->flush();

  const double t0 = nowMs();
  if (cockpit) {
    renderMirrorsForCockpit(game, focus, 450.0);
  }
  r.info.reset();
  app.render(focus);
  std::vector<uint8_t> rgba(static_cast<size_t>(kWidth) * static_cast<size_t>(kHeight) * 4);
  r.readPixels(0, 0, kWidth, kHeight, rgba.data());
  const double renderMs = nowMs() - t0;
  const int drawCalls = r.info.frameCalls();
  const int mainCalls = r.info.main.calls;
  const int shadowCalls = r.info.shadow.calls;
  const int triangles = r.info.frameTriangles();
  const PixelStats ps = computeStats(rgba.data(), kWidth, kHeight);
  bool isSof0 = false, isProg = false;
  const bool jpgOk = saveJpegBaseline(outPath, rgba, kWidth, kHeight, 92, isSof0, isProg);
  const LandmarkRenderer::Stats st = game.landmarks ? game.landmarks->stats() : LandmarkRenderer::Stats{};
  std::printf("[slides] %s | 1920x1080 | render=%.0f ms | luma=%.1f std=%.1f nonblack=%.3f | lm=%zu/%zu vis=%zu tiles=%zu | calls=%d (main=%d shadow=%d) tris=%d | sof0=%d ok=%d\n",
              outPath.c_str(), renderMs, ps.meanLuma, ps.stdLuma, ps.nonBlack, st.loadedBuildings, st.manifestBuildings,
              st.visibleBuildings, app.tiles->tiles.size(), drawCalls, mainCalls, shadowCalls, triangles, isSof0 ? 1 : 0,
              jpgOk ? 1 : 0);
  return jpgOk && isSof0 && !isProg;
}

void setupPassat(Game& game) {
  PlayerCar* pc = game.playerCar();
  if (!pc) {
    std::fprintf(stderr, "[slides] ERROR: playerCar() is not a PlayerCar\n");
    return;
  }
  std::printf("[slides] vehicle def: model=%s body=%s transmission=%s\n", game.def->model.c_str(), game.def->body.c_str(),
              pc->exterior.dims.length > 4.6 ? "passat-dims" : "other-dims");
  game.visual.wheelSteer = {0, 0, 0, 0};
  game.visual.wheelSpin = {0, 0, 0, 0};
  game.visual.wheelY = {0.317, 0.317, 0.317, 0.317};
  game.visual.fuel = 0.82;
  game.visual.engineRunning = true;
  game.visual.speedKmh = 0.0;
  game.visual.rpm = 900.0;

  // White FAHRSCHULE school paint.
  const int kWhite = 0xf4f4f0;
  pc->exterior.setPaint(kWhite);
  pc->update(game.visual, 0.0, game.time);
  ExpVehicleRig* rig = pc->exterior.expRig();
  if (!rig) {
    pc->update(game.visual, 0.0, game.time);
    rig = pc->exterior.expRig();
  }
  if (rig) {
    rig->setShowSchoolBranding(true);
    rig->setPaint(kWhite);
    rig->clear();
    pc->update(game.visual, 0.0, game.time);
    rig = pc->exterior.expRig();
  }
  std::printf("[slides] Passat rig: active=%d asset=%s paint=0x%06x build=%llu\n", rig && rig->active() ? 1 : 0,
              rig ? rig->assetId().c_str() : "-", rig ? rig->paintHex() : -1,
              static_cast<unsigned long long>(rig ? rig->buildId() : 0));

  // Mount stock parts: best steering wheel, stock 3D cluster, stock bumpers.
  if (!game.tuningKit) game.tuningKit = std::make_unique<TuningKitRig>();
  game.tuningKit->apply(pc, TuningSpec{});
  for (int i = 0; i < 12; i++) {
    pc->update(game.visual, 0.0, game.time);
    game.tuningKit->update(game.visual);
    plat::native::pump();
    const bool cluster = game.tuningKit->cluster3dMounted();
    const bool bf = game.tuningKit->bumperMounted(true);
    const bool br = game.tuningKit->bumperMounted(false);
    bool wheel = false;
    if (rig) {
      if (const std::shared_ptr<Group> pivot = rig->node("SteeringWheel_Pivot")) {
        for (const ObjectPtr& ch : pivot->children) {
          if (ch && ch->name.rfind("tuning:steering_wheel_", 0) == 0) wheel = true;
        }
      }
    }
    if (cluster && bf && br && wheel) break;
  }
  if (rig) {
    Vector3 swC;
    double swR = 0.0;
    const bool hasSw = rig->steeringWheelLocal(swC, swR);
    bool wheelNode = false;
    bool roofSign = false;
    int decalVisible = 0;
    if (const std::shared_ptr<Group> pivot = rig->node("SteeringWheel_Pivot")) {
      for (const ObjectPtr& ch : pivot->children) {
        if (ch && ch->name.rfind("tuning:steering_wheel_", 0) == 0) wheelNode = true;
      }
    }
    rig->holder->traverse([&](Object3D& o) {
      const std::string lo = toLowerStr(o.name);
      if (lo.find("roof_sign") != std::string::npos || lo.find("roofsign") != std::string::npos ||
          lo.find("driving_school") != std::string::npos) {
        if (o.visible) roofSign = true;
      }
      if (o.type == ObjectType::Mesh) {
        auto& m = static_cast<Mesh&>(o);
        if (m.material) {
          const std::string mn = toLowerStr(m.material->name);
          if ((mn.find("driving_school") != std::string::npos || mn.find("decal_drivesim") != std::string::npos) &&
              o.visible) {
            decalVisible++;
          }
        }
      }
    });
    std::printf("[slides] parts: tuningWheel=%d cluster3d=%d(%s) bumperF=%d bumperR=%d | swLocal=%d center=(%.3f,%.3f,%.3f) r=%.3f tilt=%.3f | roofSignVis=%d decalsVis=%d\n",
                wheelNode ? 1 : 0, game.tuningKit->cluster3dMounted() ? 1 : 0,
                game.tuningKit->mountedClusterId().c_str(), game.tuningKit->bumperMounted(true) ? 1 : 0,
                game.tuningKit->bumperMounted(false) ? 1 : 0, hasSw ? 1 : 0, swC.x, swC.y, swC.z, swR,
                rig->steeringWheelTilt(), roofSign ? 1 : 0, decalVisible);
  }
  game.applySettings();
  game.settings.mirrors = "full";
  game.settings.showDriver = true;
  game.settings.cabinOpacity = 1.0;
  game.settings.zoomRelease = "never";
  for (const std::unique_ptr<Mirror>& m : pc->mirrors) m->setEnabled(true);
  if (Mirror* im = pc->instructorMirror()) im->setEnabled(true);
  if (game.hud) {
    game.hud->setHudVisible(false);
    game.hud->hideOverlay();
  }
  setupRenderer(game);
  // Pose once so crew (including anatomical hands) builds & IK solves.
  updateVehicleRoot(game);
  game.updateVisuals(0.0);
  game.updateVisuals(0.0);
  if (const CabinCrew* crew = pc->cabinCrew()) {
    int hands = 0;
    crew->root->traverse([&](Object3D& o) {
      if (o.name == "anatomicalDriverHand") hands++;
    });
    std::printf("[slides] crew: using3dHumans=%d dualControls=%d anatomicalHands=%d\n", crew->using3dHumans() ? 1 : 0,
                crew->dualControlsVisible() ? 1 : 0, hands);
  }
}

void renderJob(Game& game, const ShotCfg& cfg, const std::string& outPath) {
  const double t0 = nowMs();
  App& app = game.app;
  double nightF = 0.0;
  applyClock(game, cfg.hour, nightF);

  // Provisional camera direction for pre-settling.
  double dirX = 0.0, dirZ = -1.0;
  if (!cfg.cockpit) {
    const double dx = cfg.tgtX - cfg.camX;
    const double dz = cfg.tgtZ - cfg.camZ;
    const double l = std::hypot(dx, dz);
    if (l > 1e-6) {
      dirX = dx / l;
      dirZ = dz / l;
    }
  } else {
    dirX = -std::sin(cfg.carYaw);
    dirZ = -std::cos(cfg.carYaw);
  }
  const double preX = cfg.cockpit ? cfg.carX : cfg.camX;
  const double preZ = cfg.cockpit ? cfg.carZ : cfg.camZ;
  if (app.map && app.map->pieces) {
    plat::native::wait(app.map->loadAround(preX, preZ, 2600.0));
    for (int i = 0; i < 80; i++) {
      plat::native::pump();
      app.map->update(preX, preZ, 200.0);
    }
  }
  settleWorld(game, preX, preZ, dirX, dirZ, 900);

  // Vehicle placement / driving.
  Vehicle& v = *game.vehicle;
  if (cfg.placeCar) {
    if (!cfg.cockpit) {
      placeCarOnSettledGround(game, cfg);
      configureVehicleVisual(game, cfg);
    } else {
      const double gyCar = sampleGroundOrZero(game, cfg.carX, cfg.carZ);
      v.teleport(cfg.carX, gyCar + 0.005, cfg.carZ, cfg.carYaw);
      game.spawnHold = false;
      Controls& c = game.input->c;
      c.throttle = 0.0;
      c.brake = 0.0;
      c.handbrake = 0.0;
      c.gear = 1;
      c.ignition = true;
      c.seatbelt = true;
      c.lowBeam = cfg.lowBeam;
      c.highBeam = false;
      c.indicator = 0;
      c.hazard = false;
      c.lookYaw = cfg.lookYaw;
      c.lookPitch = cfg.lookPitch;
      game.debugLook = std::array<double, 2>{cfg.lookYaw, cfg.lookPitch};
      const double dt = 1.0 / 30.0;
      updateVehicleRoot(game);
      for (int i = 0; i < cfg.driveFrames; i++) {
        game.time += dt;
        game.autoDrive = cfg.autoDrive;
        game.stepDrive(dt);
        updateVehicleRoot(game);
        game.updateVisuals(dt);
      }
      game.autoDrive = 0.0;
      std::array<double, 3> mp{};
      v.getModelPosition(mp.data());
      std::printf("[slides] drove %d frames: speed=%.1f km/h rpm=%.0f gear=%d pos=(%.1f,%.1f) yaw=%.1f deg\n",
                  cfg.driveFrames, v.speed * 3.6, v.rpm, v.gear, mp[0], mp[2], v.yaw * 180.0 / M_PI);
      if (cfg.mockSpeedKmh > 0.0) {
        configureVehicleVisual(game, cfg);
      }
    }
  }

  // Tram spawn must happen after clockJumped (which resyncs rail traffic).
  spawnTramIfNeeded(game, cfg);
  updateCrossingState(game, cfg);

  // Re-settle around final camera / car location.
  const double finalX = cfg.cockpit ? cfg.carX : cfg.camX;
  const double finalZ = cfg.cockpit ? cfg.carZ : cfg.camZ;
  settleWorld(game, finalX, finalZ, dirX, dirZ, 400, true);

  Vector3 focus;
  if (!cfg.cockpit) {
    const double gyCam = sampleGroundOrZero(game, cfg.camX, cfg.camZ);
    const double gyTgt = sampleGroundOrZero(game, cfg.tgtX, cfg.tgtZ);
    const double camY = cfg.camFixedH > 0.0 ? cfg.camFixedH : gyCam + cfg.camH;
    const double tgtY = gyTgt + cfg.tgtH;
    const double dx = cfg.tgtX - cfg.camX;
    const double dz = cfg.tgtZ - cfg.camZ;
    const double horiz = std::hypot(dx, dz);
    const double yaw = std::atan2(-dx, -dz);
    const double pitch = std::atan2(tgtY - camY, std::max(1e-6, horiz));
    game.cameraMode = "dev";
    game.free.pos.set(cfg.camX, camY, cfg.camZ);
    game.free.yaw = yaw;
    game.free.pitch = pitch;
    game.free.useQuaternion = false;
    game.free.hasFocus = false;
    game.devFov = cfg.fov;
    app.camera->aspect = static_cast<double>(kWidth) / static_cast<double>(kHeight);
    game.updateCamera(0.0);
    const double gyCar = cfg.placeCar ? sampleGroundOrZero(game, cfg.carX, cfg.carZ) : gyTgt;
    const double fx = cfg.placeCar ? cfg.carX : cfg.tgtX;
    const double fz = cfg.placeCar ? cfg.carZ : cfg.tgtZ;
    focus.set(fx, gyCar, fz);
    // Re-apply vehicle visual against current ground/lighting and rebuild crew pose.
    if (cfg.placeCar) configureVehicleVisual(game, cfg);
    else game.updateVisuals(0.0);
    if (std::getenv("SLIDES_DEBUG") && cfg.placeCar) {
      if (PlayerCar* pc = game.playerCar()) {
        ExpVehicleRig* rig = pc->exterior.expRig();
        if (rig && rig->holder) {
          if (auto pivot = rig->node("Wheel_SteerPivot_FL")) {
            std::printf("[slides] DEBUG pivot FL quat=(%.3f,%.3f,%.3f,%.3f)\n", pivot->quaternion.x, pivot->quaternion.y,
                        pivot->quaternion.z, pivot->quaternion.w);
          }
          int amberMeshes = 0;
          rig->holder->traverse([&](Object3D& o) {
            if (o.type != ObjectType::Mesh) return;
            auto& m = static_cast<Mesh&>(o);
            if (!m.material) return;
            const std::string mn = toLowerStr(m.material->name);
            if (mn.find("amber") != std::string::npos || mn.find("blink") != std::string::npos) {
              amberMeshes++;
              std::printf("[slides] DEBUG amber mesh='%s' mat='%s' emi=0x%06x int=%.2f vis=%d\n", o.name.c_str(),
                          m.material->name.c_str(), m.material->emissive.getHex(), m.material->emissiveIntensity,
                          o.visible ? 1 : 0);
            }
          });
          std::printf("[slides] DEBUG amberMeshes=%d wheelSteer=(%.2f,%.2f) visual.indicator=%d blinkOn=%d\n", amberMeshes,
                      game.visual.wheelSteer.size() > 1 ? game.visual.wheelSteer[0] : -9.0,
                      game.visual.wheelSteer.size() > 1 ? game.visual.wheelSteer[1] : -9.0, game.visual.indicator,
                      game.visual.blinkOn ? 1 : 0);
        }
      }
    }
    std::printf("[slides] %s: cam=(%.2f,%.2f,%.2f) tgt=(%.2f,%.2f,%.2f) yaw=%.1f pitch=%.1f fov=%.1f hour=%.2f\n",
                cfg.name.c_str(), cfg.camX, camY, cfg.camZ, cfg.tgtX, tgtY, cfg.tgtZ, yaw * 180.0 / M_PI,
                pitch * 180.0 / M_PI, cfg.fov, cfg.hour);
  } else {
    // True cockpit camera.
    game.cameraMode = "cockpit";
    game.settings.zoomRelease = "never";
    game.debugLook = std::array<double, 2>{cfg.lookYaw, cfg.lookPitch};
    game.input->c.lookYaw = cfg.lookYaw;
    game.input->c.lookPitch = cfg.lookPitch;
    game.input->zoom.factor = cfg.zoom;
    game.input->zoom.target = cfg.zoom;
    app.camera->aspect = static_cast<double>(kWidth) / static_cast<double>(kHeight);
    updateVehicleRoot(game);
    game.updateVisuals(0.0);
    game.updateCamera(0.0);
    focus = game.model().root->position;
    std::printf("[slides] %s: cockpit eye=(%.3f,%.3f,%.3f) fov=%.1f lookYaw=%.3f lookPitch=%.3f zoom=%.2f hour=%.2f\n",
                cfg.name.c_str(), game.eyeWorld.x, game.eyeWorld.y, game.eyeWorld.z, app.camera->fov, cfg.lookYaw,
                cfg.lookPitch, cfg.zoom, cfg.hour);
  }

  renderAndSave(game, outPath, cfg.cockpit, focus, nightF, cfg.exposure);
  std::printf("[slides] job done: %s in %.1f s\n", cfg.name.c_str(), (nowMs() - t0) / 1000.0);
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  Options opt;
  if (!parseCli(argc, argv, opt)) return 2;

  const double tProgramStart = nowMs();
  DataPaths paths;
  if (!resolvePaths(opt, paths)) return 1;
  std::printf("[slides] offline data root: %s\n", paths.root.c_str());
  std::printf("[slides]   map:         %s\n", paths.mapDir.c_str());
  std::printf("[slides]   game_assets: %s\n", paths.gameAssetsDir.c_str());
  std::printf("[slides]   web_assets:  %s\n", paths.webAssetsDir.c_str());
  std::printf("[slides]   loading_dir: %s\n", paths.loadingDir.c_str());

  if (!isFile(paths.mapDir + "/map.json") || !isFile(paths.mapDir + "/net.bin.gz") ||
      !isFile(paths.gameAssetsDir + "/landmarks.json")) {
    std::fprintf(stderr, "[slides] ERROR: required offline map/asset files are missing\n");
    return 1;
  }

  plat::native::useNetwork(false);
  plat::native::mount(plat::locationBase() + "map/", slash(paths.mapDir));
  if (!paths.signsDir.empty()) plat::native::mount(plat::locationBase() + "signs/", slash(paths.signsDir));
  plat::native::mount(plat::locationBase() + "game_assets/", slash(paths.gameAssetsDir));
  if (!paths.dataDir.empty() && isDir(paths.dataDir)) plat::native::mount(plat::locationBase() + "data/", slash(paths.dataDir));
  if (!paths.webAssetsRoot.empty() && isDir(paths.webAssetsRoot)) plat::native::mount(plat::locationBase() + "assets/", slash(paths.webAssetsRoot));
  if (!paths.langDir.empty()) plat::native::mount(plat::locationBase() + "lang/", slash(paths.langDir));
  if (!paths.fontsDir.empty()) canvasFonts::useFontDir(paths.fontsDir);
  setenv("FS_EXPERIMENTAL_ASSETS", paths.webAssetsDir.c_str(), 1);
  setenv("FS_MODELS_DIR", paths.gameAssetsDir.c_str(), 1);
  VehicleStream::get().setLocalDir(paths.gameAssetsDir);
  VehicleStream::setLodBias(0);
  expvehicle::setEnabled(true);

  {
    Settings s = loadSettings();
    s.lang = "en";
    s.vehicle = "car";
    s.carModel = "passat3bg";
    s.transmission = "automatic";
    s.quality = "ultra";
    s.graphics = GRAPHICS_PRESETS.ultra;
    s.pixelCap = 1.0;
    s.render3d = 1.0;
    s.traffic = 0.0;
    s.experimentalModels = true;
    s.experimentalModelsSet = true;
    s.polyhavenWorld = true;
    s.polyhavenWorldSet = true;
    s.polyhavenRadius = 250.0;
    s.weather = "off";
    s.season = "summer";
    s.daylight = "clock";
    s.damageMode = "off";
    s.drivetrainView = "never";
    s.mirrors = "full";
    s.antialias = false;
    s.limiter = false;
    s.evenRoads = true;
    s.evenTerrain = true;
    s.arcadeDrive = false;
    s.freeMouseLook = false;
    s.invertLookY = false;
    s.startOutside = false;
    s.teleportTap = false;
    s.editor = false;
    s.mapOnScreen = false;
    s.hudRules = false;
    s.signalTimers = false;
    s.queueLabels = false;
    s.keyHints = false;
    s.showFps = false;
    s.uiScale = 1.0;
    s.cabinOpacity = 1.0;
    s.showDriver = true;
    s.zoomRelease = "never";
    s.insideMirror.mode = "car";
    s.semiAutopilot = false;
    s.autopilotAssist = false;
    s.tuning.clear();
    s.region.clear();
    s.regionAsked = true;
    s.mapPack.clear();
    saveSettings(s);
  }

  plat::native::setViewport(kWidth, kHeight, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("render_loading_slides", kWidth, kHeight)) {
    std::fprintf(stderr, "[slides] ERROR: headless OpenGL ES context unavailable\n");
    return 1;
  }
  std::printf("[slides] GL driver: %s\n", plat::gl::rendererName().c_str());

  const int okTextures = injectPbrTextures(paths);
  const double tInject0 = nowMs();
  size_t phFetchFailed = 0;
  {
    Task<size_t> fetchTask = ed::phWorldFetch(false, true, nullptr, true);
    phFetchFailed = plat::native::wait(fetchTask);
  }
  const ed::PhWorldStatus phSt = ed::phWorldStatus();
  std::printf("[slides] assets: textures=%d/17 lookHave=%zu/%zu phWorldTex=%zu/%zu phWorldModels=%zu/%zu fetchMs=%.0f failed=%zu\n",
              okTextures, ed::lookHave(), ed::lookTable().textures.size(), phSt.texturesHave, phSt.texturesTotal,
              phSt.modelsHave, phSt.modelsTotal, nowMs() - tInject0, phFetchFailed);

  plat::native::manualClock(true, plat::dateMs());
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&quality=ultra&traffic=0&lang=en&view=chase&at=801,198,-90")));
  if (game.landmarks && game.signs) game.landmarks->attachSignRenderer(*game.signs);
  game.looping = false;
  double now = plat::nowMs();
  const double frameMs = 1000.0 / 30.0;
  auto stepFrame = [&]() {
    plat::native::pump();
    plat::native::advance(frameMs);
    now += frameMs;
    game.frame(now);
  };
  for (int i = 0; i < 6000 && game.state != "drive"; i++) stepFrame();
  if (game.state != "drive") {
    std::fprintf(stderr, "[slides] ERROR: game failed to reach drive state (%s)\n", game.state.c_str());
    return 1;
  }
  game.spawnHold = false;
  game.input->c.handbrake = 0;
  game.input->c.brake = 0;
  game.input->c.throttle = 0.05;
  stepFrame();
  game.input->c.throttle = 0;

  // Enforce full-fidelity settings after boot.
  {
    Settings& s = game.settings;
    s.quality = "ultra";
    s.graphics = GRAPHICS_PRESETS.ultra;
    s.pixelCap = 1.0;
    s.render3d = 1.0;
    s.traffic = 0.0;
    s.weather = "off";
    s.season = "summer";
    s.daylight = "clock";
    s.experimentalModels = true;
    s.experimentalModelsSet = true;
    s.polyhavenWorld = true;
    s.polyhavenWorldSet = true;
    s.polyhavenRadius = 250.0;
    s.drivetrainView = "never";
    s.mirrors = "full";
    s.damageMode = "off";
    s.carModel = "passat3bg";
    s.transmission = "automatic";
    s.tuning.clear();
    s.showDriver = true;
    s.cabinOpacity = 1.0;
    s.zoomRelease = "never";
    s.insideMirror.mode = "car";
    game.applySettings();
    game.spawnHold = false;
  }
  if (game.hud) {
    game.hud->setHudVisible(false);
    game.hud->hideOverlay();
  }
  if (game.actors && game.actors->group) game.actors->group->visible = false;
  if (game.showRail && game.showRail->group) game.showRail->group->visible = false;
  game.car.root->visible = false;

  // Wait for full offline rail network + lines (net.bin.gz + rails.json.gz + lines.json.gz).
  for (int i = 0; i < 8000; i++) {
    if (game.rail && game.rail->net.paths.size() > 2000 && game.lines) break;
    plat::native::pump();
    plat::native::advance(16.0);
  }
  if ((!game.rail || game.rail->net.paths.size() <= 2000) && game.app.map) {
    auto railsJson = plat::native::wait(game.app.map->rails());
    if (railsJson) game.railsRead(railsJson);
  }
  if (!game.lines && game.app.map) {
    auto linesJson = plat::native::wait(game.app.map->lines());
    if (linesJson) game.linesRead(linesJson);
  }
  std::printf("[slides] net ready: paths=%zu lines=%zu\n", game.rail ? game.rail->net.paths.size() : 0,
              game.lines ? game.lines->lines.size() : 0);

  setupPassat(game);

  // Render jobs.
  std::vector<std::pair<std::string, ShotCfg>> jobs;
  if (!opt.exploreOnly) {
    const auto prim = primaryShots();
    for (const auto& [num, cfg] : prim) {
      if (opt.only > 0 && std::atoi(num.c_str()) != opt.only) continue;
      if (opt.skip4 && num == "4") continue;
      if (!opt.match.empty() && cfg.name.find(opt.match) == std::string::npos) continue;
      jobs.push_back({(std::filesystem::path(paths.loadingDir) / cfg.name).string(), cfg});
    }
  }
  if (opt.explore || opt.exploreOnly) {
    for (const ShotCfg& cfg : exploreShots()) {
      if (!opt.match.empty() && cfg.name.find(opt.match) == std::string::npos) continue;
      jobs.push_back({(std::filesystem::path(opt.testDir) / cfg.name).string(), cfg});
    }
  }
  int okCount = 0;
  for (const auto& [outPath, cfg] : jobs) {
    renderJob(game, cfg, outPath);
    if (isFile(outPath)) okCount++;
  }
  std::printf("[slides] done: %d/%zu jobs written in %.1f s\n", okCount, jobs.size(), (nowMs() - tProgramStart) / 1000.0);
  return okCount == static_cast<int>(jobs.size()) ? 0 : 1;
}
