// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Full-world DriveSim 3.0.0 headless EGL QA snapshot tool.
 *
 * Boots the real game engine without a browser, injects the full Poly Haven
 * PBR texture set (plus Baunatal textures) and the deployed landmark/tree
 * models from offline disk, streams the full Baunatal tile world with a wide
 * draw distance (>= 1500 m), renders each requested camera shot with real sky,
 * crisp sun shadows and full PBR materials, and writes a baseline SOF0 JPEG
 * (quality 92) plus a JSON summary of timings and scene statistics.
 *
 * Usage:
 *   baunatal_qa_snapshot --shots shots.json [--summary out.json]
 *       [--data-dir DIR] [--view-radius 1800] [--radius-scale 1.25]
 *       [--max-active 650] [--max-memory-mb 1536] [--settle 90] [--help]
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
#include "platform/plat.h"
#include "plutovg.h"
#include "render/actors.h"
#include "render/assetmodels.h"
#include "render/car.h"
#include "render/expvehicle.h"
#include "render/far.h"
#include "render/landmarks.h"
#include "render/props.h"
#include "render/sky.h"
#include "render/tiles.h"
#include "render/transit.h"
#include "sim/traffic.h"
#include "render/vehiclestream.h"
#include "ui/hud.h"
#include "world/assets.h"
#include "spatial/far.h"

using namespace fs;

namespace {

// ---------------------------------------------------------------------------
// Command line options and shot descriptions
// ---------------------------------------------------------------------------

struct Options {
  std::string shotsPath;
  std::string summaryPath;
  std::string dataDir;
  double viewRadius = 1800.0;
  double radiusScale = 1.25;
  int maxActive = 650;
  int maxMemoryMb = 1536;
  int settle = 90;
  int maxFrames = 1200;
  std::string quality = "ultra";
  bool quiet = false;
};

void printHelp() {
  std::printf(
      "baunatal_qa_snapshot - full-world DriveSim 3.0.0 headless EGL QA snapshot tool\n"
      "\n"
      "Options:\n"
      "  --shots=FILE         JSON shot list (array or {\"shots\":[...]}). Required.\n"
      "  --summary=FILE       Write JSON summary here (default: next to shots file).\n"
      "  --data-dir=DIR       Offline map data root (default: auto-detect).\n"
      "  --view-radius=M      Tile/Landmark world draw radius in metres (default 1800).\n"
      "  --radius-scale=X     Landmark stream radius multiplier (default 1.25).\n"
      "  --max-active=N       Max concurrently loaded landmark slots (default 650).\n"
      "  --max-memory-mb=N    Landmark LRU GPU memory cap in MB (default 1536).\n"
      "  --settle=N           Max settle iterations per shot (default 90).\n"
      "  --max-frames=N       Max concurrent landmark/tile fetch iterations (default 1200).\n"
      "  --quality=PRESET     Graphics quality preset: high or ultra (default ultra).\n"
      "  --quiet              Reduce progress output.\n"
      "  --help               Show this help.\n"
      "\n"
      "Shot fields (each object in the JSON list):\n"
      "  out, pos [wx, wy_or_eye_offset, wz], eye_above_ground, target [tx, ty_or_offset, tz],\n"
      "  target_above_ground, fov, lens, w, h, hour.\n");
}

bool parseCli(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    std::string k = a;
    std::string v;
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
    } else if (k == "--shots") {
      o.shotsPath = v;
    } else if (k == "--summary") {
      o.summaryPath = v;
    } else if (k == "--data-dir") {
      o.dataDir = v;
    } else if (k == "--view-radius") {
      o.viewRadius = std::atof(v.c_str());
    } else if (k == "--radius-scale") {
      o.radiusScale = std::atof(v.c_str());
    } else if (k == "--max-active") {
      o.maxActive = std::max(1, std::atoi(v.c_str()));
    } else if (k == "--max-memory-mb") {
      o.maxMemoryMb = std::max(16, std::atoi(v.c_str()));
    } else if (k == "--settle") {
      o.settle = std::max(1, std::atoi(v.c_str()));
    } else if (k == "--max-frames") {
      o.maxFrames = std::max(10, std::atoi(v.c_str()));
    } else if (k == "--quality") {
      if (!v.empty()) o.quality = v;
    } else if (k == "--quiet") {
      o.quiet = true;
    } else {
      std::fprintf(stderr, "[qa] unknown option: %s\n", k.c_str());
      return false;
    }
  }
  if (o.shotsPath.empty()) {
    std::fprintf(stderr, "[qa] ERROR: --shots=FILE is required (try --help)\n");
    return false;
  }
  return true;
}

struct Shot {
  std::string out;
  double px = 0.0, py = 0.0, pz = 0.0;
  bool hasPosY = false;
  bool hasEye = false;
  double eyeAbove = 1.75;
  double tx = 0.0, ty = 0.0, tz = 0.0;
  bool hasTargetY = false;
  bool hasTargetAbove = false;
  double targetAbove = 2.5;
  double fov = 58.0;
  double lens = 0.0;
  int w = 1280;
  int h = 800;
  double hour = 14.5;
};

bool readTextFile(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f.is_open()) return false;
  std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  out = std::move(s);
  return true;
}

bool parseShotsJson(const std::string& text, const std::string& baseDir, std::vector<Shot>& out, std::string& err) {
  Json root;
  if (!Json::parse(text, root)) {
    err = "shots JSON is malformed";
    return false;
  }
  const Json* arr = nullptr;
  if (root.isArray()) {
    arr = &root;
  } else if (root.isObject() && root.at("shots").isArray()) {
    arr = &root.at("shots");
  } else {
    err = "shots JSON must be a list or an object with a \"shots\" list";
    return false;
  }
  for (size_t i = 0; i < arr->array.size(); i++) {
    const Json& j = arr->array[i];
    if (!j.isObject()) continue;
    Shot s;
    s.out = j.at("out").isString() ? j.at("out").str : std::string();
    if (s.out.empty()) {
      err = "shot " + std::to_string(i) + " has no \"out\"";
      return false;
    }
    if (!std::filesystem::path(s.out).is_absolute()) s.out = (std::filesystem::path(baseDir) / s.out).lexically_normal().string();
    const Json& p = j.at("pos");
    if (!p.isArray() || p.array.size() < 3) {
      err = "shot " + std::to_string(i) + " has no valid \"pos\" [x,y,z]";
      return false;
    }
    s.px = p.array[0].asNum();
    s.py = p.array[1].asNum();
    s.pz = p.array[2].asNum();
    s.hasPosY = std::isfinite(s.py);
    const Json& tg = j.at("target");
    if (tg.isArray() && tg.array.size() >= 3) {
      s.tx = tg.array[0].asNum();
      s.ty = tg.array[1].asNum();
      s.tz = tg.array[2].asNum();
      s.hasTargetY = std::isfinite(s.ty);
    } else {
      s.tx = s.px;
      s.tz = s.pz - 10.0;
      s.ty = 2.5;
      s.hasTargetY = true;
    }
    if (j.at("eye_above_ground").isNumber()) {
      s.hasEye = true;
      s.eyeAbove = j.at("eye_above_ground").number;
    }
    if (j.at("target_above_ground").isNumber()) {
      s.hasTargetAbove = true;
      s.targetAbove = j.at("target_above_ground").number;
    }
    if (j.at("fov").isNumber()) s.fov = j.at("fov").number;
    if (j.at("lens").isNumber()) s.lens = j.at("lens").number;
    if (j.at("w").isNumber()) s.w = std::max(16, static_cast<int>(std::lround(j.at("w").number)));
    if (j.at("h").isNumber()) s.h = std::max(16, static_cast<int>(std::lround(j.at("h").number)));
    if (j.at("hour").isNumber()) s.hour = j.at("hour").number;
    if (!std::isfinite(s.px) || !std::isfinite(s.pz) || !std::isfinite(s.tx) || !std::isfinite(s.tz)) {
      err = "shot " + std::to_string(i) + " has non-finite coordinates";
      return false;
    }
    out.push_back(std::move(s));
  }
  if (out.empty()) {
    err = "no shots found in shots file";
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Utility helpers
// ---------------------------------------------------------------------------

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

double nowMs() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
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

// ---------------------------------------------------------------------------
// Offline data paths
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
};

bool resolvePaths(const Options& o, DataPaths& p) {
  std::vector<std::string> roots;
  if (!o.dataDir.empty()) roots.push_back(o.dataDir);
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
    std::fprintf(stderr, "[qa] ERROR: offline map data not found (tried --data-dir, FS_DATA_DIR, ./data, cache)\n");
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
    std::fprintf(stderr, "[qa] ERROR: offline game_assets (landmarks.json + manifest.json) not found\n");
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
  return true;
}

// ---------------------------------------------------------------------------
// Poly Haven / Baunatal PBR asset injection
// ---------------------------------------------------------------------------

std::string registerPolyHavenTex(const std::string& slug, const std::string& role, const std::string& path,
                                 double metres, const std::string& norId, uint8_t salt) {
  Bytes data = readFileBytes(path);
  if (data.empty()) {
    std::fprintf(stderr, "[qa] WARN: texture source missing: %s\n", path.c_str());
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
    std::fprintf(stderr, "[qa] WARN: keep texture %s (%s) failed: %s\n", slug.c_str(), role.c_str(), why.c_str());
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

// ---------------------------------------------------------------------------
// Look / trees / props configuration (same as the engine's editorFrame look block)
// ---------------------------------------------------------------------------

void applyWorldLook(Game& game) {
  App& app = game.app;
  const PolyHavenTier tier = effectivePolyHavenTier(game.settings);
  const bool phFull = ed::phWorldTreesFor(tier);
  const bool lookNormals = tier == PolyHavenTier::Full;
  const ed::LookSpec spec = ed::lookSpec(lookNormals);

  TexturePtr winAtlasTex, winMaskTex;
  const bool haveWinAtlas = TileManager::sharedWindowAtlas(winAtlasTex, winMaskTex);

  auto look = std::make_shared<TileLook>();
  look->key = spec.key + "|t" + std::to_string(static_cast<int>(tier)) + "|sqa";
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
// Per-shot statistics and JPEG writing
// ---------------------------------------------------------------------------

struct PixelStats {
  double meanLuma = 0.0;
  double stdLuma = 0.0;
  double minLuma = 255.0;
  double maxLuma = 0.0;
  double nonBlack = 0.0;
  double meanR = 0.0, meanG = 0.0, meanB = 0.0;
};

PixelStats computeStats(const uint8_t* rgba, int w, int h) {
  PixelStats s;
  const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h);
  double sum = 0.0, sum2 = 0.0, sr = 0.0, sg = 0.0, sb = 0.0;
  size_t nonBlackCount = 0;
  for (size_t i = 0; i < total; i++) {
    const uint8_t* p = rgba + i * 4;
    const double luma = 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
    sum += luma;
    sum2 += luma * luma;
    sr += p[0];
    sg += p[1];
    sb += p[2];
    if (luma < s.minLuma) s.minLuma = luma;
    if (luma > s.maxLuma) s.maxLuma = luma;
    if (luma > 10.0) nonBlackCount++;
  }
  if (total > 0) {
    s.meanLuma = sum / static_cast<double>(total);
    s.stdLuma = std::sqrt(std::max(0.0, sum2 / static_cast<double>(total) - s.meanLuma * s.meanLuma));
    s.meanR = sr / static_cast<double>(total);
    s.meanG = sg / static_cast<double>(total);
    s.meanB = sb / static_cast<double>(total);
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

Json vec3Json(double x, double y, double z) {
  Json a = Json::makeArray();
  a.push(Json(x));
  a.push(Json(y));
  a.push(Json(z));
  return a;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  Options opt;
  if (!parseCli(argc, argv, opt)) return 2;

  std::string shotsText;
  if (!readTextFile(opt.shotsPath, shotsText)) {
    std::fprintf(stderr, "[qa] ERROR: cannot read shots file: %s\n", opt.shotsPath.c_str());
    return 1;
  }
  const std::filesystem::path shotsAbs = std::filesystem::absolute(opt.shotsPath);
  std::vector<Shot> shots;
  std::string parseErr;
  if (!parseShotsJson(shotsText, shotsAbs.parent_path().string(), shots, parseErr)) {
    std::fprintf(stderr, "[qa] ERROR: %s\n", parseErr.c_str());
    return 1;
  }
  if (opt.summaryPath.empty()) {
    opt.summaryPath = (shotsAbs.parent_path() / "qa_engine_summary.json").string();
  }

  const double tProgramStart = nowMs();

  DataPaths paths;
  if (!resolvePaths(opt, paths)) return 1;
  std::printf("[qa] offline data root: %s\n", paths.root.c_str());
  std::printf("[qa]   map:         %s\n", paths.mapDir.c_str());
  std::printf("[qa]   game_assets: %s\n", paths.gameAssetsDir.c_str());
  std::printf("[qa]   web_assets:  %s\n", paths.webAssetsDir.c_str());
  std::printf("[qa]   signs:       %s\n", paths.signsDir.c_str());

  if (!isFile(paths.mapDir + "/map.json") || !isFile(paths.mapDir + "/net.bin.gz") ||
      !isFile(paths.gameAssetsDir + "/landmarks.json")) {
    std::fprintf(stderr, "[qa] ERROR: required offline map/asset files are missing\n");
    return 1;
  }

  // Strict offline mode: all files come from mounted local folders.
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

  // Pre-seed settings so boot never attempts weather/region network lookups.
  {
    Settings s = loadSettings();
    s.lang = "en";
    s.vehicle = "car";
    s.carModel = "e39";
    s.transmission = "automatic";
    s.quality = opt.quality;
    if (const Graphics* g = GRAPHICS_PRESETS.find(opt.quality)) s.graphics = *g;
    else s.graphics = GRAPHICS_PRESETS.ultra;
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
    s.mirrors = "off";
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
    s.tuning.clear();
    s.region.clear();
    s.regionAsked = true;
    s.mapPack.clear();
    saveSettings(s);
  }

  int bootW = 1280, bootH = 800;
  for (const Shot& sh : shots) {
    bootW = std::max(bootW, sh.w);
    bootH = std::max(bootH, sh.h);
  }
  plat::native::setViewport(bootW, bootH, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("baunatal_qa_snapshot", bootW, bootH)) {
    std::fprintf(stderr, "[qa] ERROR: headless OpenGL ES context unavailable\n");
    return 1;
  }
  const std::string driverName = plat::gl::rendererName();
  const char* glVersionC = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  const std::string glVersion = glVersionC ? glVersionC : "?";
  std::printf("[qa] GL driver: %s | version: %s\n", driverName.c_str(), glVersion.c_str());

  // Inject real PBR textures + Poly Haven tree/lamp models before booting the game.
  const int okTextures = injectPbrTextures(paths);
  const double tInject0 = nowMs();
  size_t phFetchFailed = 0;
  {
    Task<size_t> fetchTask = ed::phWorldFetch(false, true, nullptr, true);
    phFetchFailed = plat::native::wait(fetchTask);
  }
  const double tInjectMs = nowMs() - tInject0;
  const ed::PhWorldStatus phSt = ed::phWorldStatus();
  std::printf("[qa] assets: textures=%d/17 lookHave=%zu/%zu phWorldTex=%zu/%zu phWorldModels=%zu/%zu fetchMs=%.0f failed=%zu\n",
              okTextures, ed::lookHave(), ed::lookTable().textures.size(), phSt.texturesHave, phSt.texturesTotal,
              phSt.modelsHave, phSt.modelsTotal, tInjectMs, phFetchFailed);

  plat::native::manualClock(true, plat::dateMs());
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&quality=" + opt.quality + "&traffic=0&lang=en&view=chase&at=801,198,-90")));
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
  for (int i = 0; i < 5000 && game.state != "drive"; i++) stepFrame();
  if (game.state != "drive") {
    std::fprintf(stderr, "[qa] ERROR: game failed to reach drive state (%s)\n", game.state.c_str());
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
    s.quality = opt.quality;
    if (const Graphics* g = GRAPHICS_PRESETS.find(opt.quality)) s.graphics = *g;
    else s.graphics = GRAPHICS_PRESETS.ultra;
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
    s.mirrors = "off";
    s.damageMode = "off";
    s.carModel = "e39";
    game.applySettings();
    game.spawnHold = false;
  }
  if (game.hud) {
    game.hud->setHudVisible(false);
    game.hud->hideOverlay();
  }
  game.car.root->visible = false;
  if (game.actors && game.actors->group) game.actors->group->visible = false;

  App& app = game.app;
  Renderer& r = app.renderer;
  r.toneMapping = true;
  r.toneMappingExposure = 1.08;
  r.shadowMap.enabled = true;
  r.shadowMap.every = 1;
  r.shadowMap.autoUpdate = true;
  r.shadowMap.targetsReuse = true;

  app.tiles->viewRadius = std::max(1500.0, opt.viewRadius);
  app.tiles->maxConcurrent = 12;
  app.tiles->setFacades(true);
  app.setShadows(3072, 140.0);
  app.sky.fog->near = 1500.0;
  app.sky.fog->far = 4500.0;
  app.camera->far = 5000.0;
  app.camera->near = 0.15;
  app.camera->updateProjectionMatrix();
  app.sky.setLook(true, false);

  if (game.far) {
    game.far->group->visible = true;
    game.far->radius = 20000.0;
    game.far->inner = std::max(300.0, app.tiles->viewRadius - 200.0);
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
    game.landmarks->setMaxActive(static_cast<size_t>(opt.maxActive));
    game.landmarks->setMaxMemoryBytes(static_cast<size_t>(opt.maxMemoryMb) * 1024ull * 1024ull);
    game.landmarks->setNight(0.0, std::get<Vector3>(app.sky.uSunDir->value),
                             std::get<Color>(app.sky.uZenith->value), std::get<Color>(app.sky.uHorizon->value));
  }

  applyWorldLook(game);

  // Wait for the offline road network (net.bin.gz) to be read.
  game.wantNet();
  for (int i = 0; i < 20000 && (!game.routeGraphNow() || !game.netIndex); i++) {
    plat::native::pump();
    plat::native::advance(16.0);
  }
  const bool netReady = game.routeGraphNow() && game.netIndex;
  std::printf("[qa] net ready: %s | look=%zu/%zu | tiles viewRadius=%.0f | shadow=3072@140m\n",
              netReady ? "yes" : "no", ed::lookHave(), ed::lookTable().textures.size(), app.tiles->viewRadius);

  // Pre-warm the renderer once at the boot pose so shader compilation cost is outside the shot timings.
  plat::native::setViewport(bootW, bootH, 1);
  r.setPixelRatio(1.0);
  r.setSize(bootW, bootH);
  {
    for (int i = 0; i < 12; i++) {
      plat::native::pump();
      app.tiles->update(801.0, 198.0);
    }
    app.tiles->lookFollow(801.0, 198.0);
    Camera& cam = *app.camera;
    cam.aspect = static_cast<double>(bootW) / static_cast<double>(bootH);
    cam.position.set(801.0, 215.0, 198.0);
    cam.rotation.set(0.0, 0.0, 0.0, Euler::YXZ);
    cam.updateMatrixWorld(true);
    cam.updateProjectionMatrix();
    const double tWarm0 = nowMs();
    app.render(Vector3(801.0, 210.0, 180.0));
    std::printf("[qa] renderer warmup: %.0f ms (progs=%d tex=%d)\n", nowMs() - tWarm0, r.info.programs, r.info.textures);
  }

  const double tShotsStart = nowMs();
  Json shotsOut = Json::makeArray();
  const double june21_2026_utc_ms = 1782000000000.0;
  unsigned long long totalDrawCalls = 0;

  for (const Shot& sh : shots) {
    const double tShot0 = nowMs();
    const int w = sh.w, h = sh.h;
    const double aspect = static_cast<double>(w) / static_cast<double>(h);
    double fovDeg = sh.fov;
    if (sh.lens > 0.0) {
      const double halfSensor = 18.0;  // 36 mm full-frame horizontal sensor
      fovDeg = 2.0 * std::atan((halfSensor / sh.lens) / aspect) * 180.0 / M_PI;
    }

    // Set the world clock / sun for this shot (local CEST = UTC+2 in June 2026).
    const double utcMs = june21_2026_utc_ms + (sh.hour - 2.0) * 3600000.0;
    gameClock.set(utcMs);
    game.clockJumped();
    const SunPlace sun = sunAt(utcMs);
    const double nightF = landmarkNightFactor(sun.elevation);
    Vector3 sunDir = std::get<Vector3>(app.sky.uSunDir->value);
    Color zenith = std::get<Color>(app.sky.uZenith->value);
    Color horizon = std::get<Color>(app.sky.uHorizon->value);
    Color sunColor = std::get<Color>(app.sky.uSunColor->value);
    if (game.landmarks) game.landmarks->setNight(nightF, sunDir, zenith, horizon);
    if (game.props) {
      game.props->treeModels.setSky(app.sky.uSunDir, app.sky.uSunColor);
      game.props->setNight(0.0, false, 0);
    }
    if (game.far) game.far->setSky(app.sky.uSunDir, app.sky.uZenith, app.sky.uHorizon, app.sky.uSunColor);

    app.tiles->viewRadius = std::max(1500.0, opt.viewRadius);
    app.tiles->maxConcurrent = 12;

    // Resize drawing buffer to this shot's resolution.
    plat::native::setViewport(w, h, 1);
    r.setPixelRatio(1.0);
    r.setSize(w, h);

    // Step 1: settle tiles around camera and target positions to resolve ground heights.
    const double tSettle0 = nowMs();
    auto settleTiles = [&](double x, double z) {
      for (int i = 0; i < 600; i++) {
        plat::native::pump();
        app.tiles->update(x, z);
        if (app.tiles->settled()) break;
      }
      for (int i = 0; i < 4; i++) plat::native::pump();
    };
    settleTiles(sh.px, sh.pz);
    double gy = game.groundHeight(sh.px, sh.pz);
    if (!std::isfinite(gy)) gy = 0.0;
    double py = 0.0;
    if (sh.hasEye) {
      py = gy + sh.eyeAbove;
    } else if (sh.hasPosY) {
      py = std::abs(sh.py) < 50.0 ? gy + sh.py : sh.py;
    } else {
      py = gy + 1.75;
    }

    settleTiles(sh.tx, sh.tz);
    double tgy = game.groundHeight(sh.tx, sh.tz);
    if (!std::isfinite(tgy)) tgy = gy;
    double ty = 0.0;
    if (sh.hasTargetAbove) {
      ty = tgy + sh.targetAbove;
    } else if (sh.hasTargetY) {
      ty = std::abs(sh.ty) < 50.0 ? tgy + sh.ty : sh.ty;
    } else {
      ty = tgy + 2.5;
    }

    Vector3 pos(sh.px, py, sh.pz);
    Vector3 target(sh.tx, ty, sh.tz);
    Vector3 dir = target - pos;
    const double dirLen = dir.length();
    if (dirLen > 1e-6) dir.multiplyScalar(1.0 / dirLen);
    const double horiz = std::hypot(target.x - pos.x, target.z - pos.z);
    const double yaw = std::atan2(-(target.x - pos.x), -(target.z - pos.z));
    const double pitch = std::atan2(target.y - pos.y, std::max(1e-6, horiz));

    game.cameraMode = "dev";
    game.free.pos.set(pos.x, pos.y, pos.z);
    game.free.yaw = yaw;
    game.free.pitch = pitch;
    game.devFov = fovDeg;

    // Step 2: settle landmarks, trees, props, far terrain around the camera.
    size_t prevLoaded = 0, prevVisible = 0, prevBytes = 0;
    int stable = 0;
    LandmarkRenderer::Stats st;
    const double radiusScale = std::clamp(opt.radiusScale, 0.25, 2.0);
    for (int i = 0; i < opt.maxFrames; i++) {
      plat::native::pump();
      app.tiles->update(sh.px, sh.pz);
      if (game.props) game.props->update(sh.px, sh.pz, dir.x, dir.z);
      if (game.landmarks) game.landmarks->update(sh.px, sh.pz, *app.tiles, true, radiusScale);
      if (game.far) game.far->update(sh.px, sh.pz, 8);
      if (game.landmarks) st = game.landmarks->stats();
      const bool tilesDone = app.tiles->settled();
      const bool fetchDone = st.inflightFetches == 0;
      if (tilesDone && fetchDone && i >= 2) {
        if (st.loadedBuildings == prevLoaded && st.visibleBuildings == prevVisible && st.estimatedBytes == prevBytes) {
          stable++;
          if (stable >= 3) break;
        } else {
          stable = 0;
        }
      } else {
        stable = 0;
      }
      prevLoaded = st.loadedBuildings;
      prevVisible = st.visibleBuildings;
      prevBytes = st.estimatedBytes;
    }
    // Final settle pass for tiles that came in while landmarks were streaming.
    for (int i = 0; i < 12; i++) {
      plat::native::pump();
      app.tiles->update(sh.px, sh.pz);
    }
    if (game.landmarks) {
      game.landmarks->update(sh.px, sh.pz, *app.tiles, true, radiusScale);
      st = game.landmarks->stats();
    }
    if (game.props) game.props->update(sh.px, sh.pz, dir.x, dir.z);
    app.tiles->lookFollow(sh.px, sh.pz);
    if (game.far) {
      for (int i = 0; i < 4; i++) game.far->update(sh.px, sh.pz, 24);
    }
    // Rebuild transit stops and waiting passengers around the shot camera after landmark stopMasks settled.
    if (game.transit && game.signals) {
      if (game.landmarks) game.landmarks->setTransit(game.transit.get());
      const std::vector<const TrafficCar*> noBuses;
      for (int i = 0; i < 160; i++) {
        game.transit->update(sh.px, sh.pz, static_cast<double>(i) / 30.0, 1.0 / 30.0, *game.signals, noBuses);
      }
    }

    // Step 3: configure the camera and render.
    Camera& cam = *app.camera;
    cam.aspect = aspect;
    cam.fov = fovDeg;
    cam.near = 0.15;
    cam.far = 5000.0;
    cam.position.set(pos.x, pos.y, pos.z);
    cam.rotation.set(pitch, yaw, 0.0, Euler::YXZ);
    cam.clearViewOffset();
    cam.updateMatrixWorld(true);
    cam.updateProjectionMatrix();

    // Shadow focus point ahead of the camera at ground level so nearby hero buildings fall inside the shadow box.
    const double focusDist = std::clamp(horiz * 0.5, 20.0, 90.0);
    Vector3 focus(pos.x + dir.x * focusDist, py, pos.z + dir.z * focusDist);
    const double fgy = app.tiles->heightAt(focus.x, focus.z);
    focus.y = std::isfinite(fgy) ? (fgy + 1.0) : (py - 2.0);

    const double tSettleMs = nowMs() - tSettle0;

    r.shadowMap.autoUpdate = true;
    r.info.reset();
    std::map<std::string, std::pair<int, int>> byName;
    r.info.byName = &byName;
    const double prevSmallCull = r.smallCull;
    r.smallCull = (opt.quality == "high") ? 0.0038 : 0.0012;

    const double tRender0 = nowMs();
    app.render(focus);
    r.smallCull = prevSmallCull;
    r.info.byName = nullptr;
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    r.readPixels(0, 0, w, h, rgba.data());
    const double tRenderMs = nowMs() - tRender0;

    const int drawCalls = r.info.frameCalls();
    const int mainCalls = r.info.main.calls;
    const int shadowCalls = r.info.shadow.calls;
    const int triangles = r.info.frameTriangles();
    const int mainTriangles = r.info.main.triangles;
    const int shadowTriangles = r.info.shadow.triangles;
    totalDrawCalls += static_cast<unsigned long long>(drawCalls);

    const PixelStats ps = computeStats(rgba.data(), w, h);

    const double tJpg0 = nowMs();
    bool isSof0 = false, isProg = false;
    const bool jpgOk = saveJpegBaseline(sh.out, rgba, w, h, 92, isSof0, isProg);
    const double tJpgMs = nowMs() - tJpg0;
    if (!jpgOk) {
      std::fprintf(stderr, "[qa] ERROR: failed to write JPEG %s\n", sh.out.c_str());
    }

    const double tShotMs = nowMs() - tShot0;
    std::printf("[qa] %s | %dx%d fov=%.2f hour=%.2f | render=%.0f ms settle=%.0f ms total=%.0f ms | luma=%.1f std=%.1f nonblack=%.3f | lm=%zu/%zu vis=%zu tiles=%zu calls=%d (main=%d shadow=%d) tris=%d | sof0=%d\n",
                sh.out.c_str(), w, h, fovDeg, sh.hour, tRenderMs, tSettleMs, tShotMs, ps.meanLuma, ps.stdLuma,
                ps.nonBlack, st.loadedBuildings, st.manifestBuildings, st.visibleBuildings, app.tiles->tiles.size(),
                drawCalls, mainCalls, shadowCalls, triangles, isSof0 ? 1 : 0);

    Json js = Json::makeObject();
    js.set("out", Json(sh.out));
    js.set("width", Json(w));
    js.set("height", Json(h));
    js.set("aspect", Json(aspect));
    js.set("fov_deg", Json(fovDeg));
    js.set("hour", Json(sh.hour));
    js.set("pos_requested", vec3Json(sh.px, sh.py, sh.pz));
    js.set("target_requested", vec3Json(sh.tx, sh.ty, sh.tz));
    js.set("pos_resolved", vec3Json(pos.x, pos.y, pos.z));
    js.set("target_resolved", vec3Json(target.x, target.y, target.z));
    js.set("ground_y_cam", Json(gy));
    js.set("ground_y_target", Json(tgy));
    js.set("render_ms", Json(tRenderMs));
    js.set("render_time_s", Json(tRenderMs / 1000.0));
    js.set("settle_ms", Json(tSettleMs));
    js.set("jpeg_ms", Json(tJpgMs));
    js.set("total_ms", Json(tShotMs));
    js.set("mean_luma", Json(ps.meanLuma));
    js.set("luma_std", Json(ps.stdLuma));
    js.set("luma_min", Json(ps.minLuma));
    js.set("luma_max", Json(ps.maxLuma));
    js.set("nonblack_frac", Json(ps.nonBlack));
    js.set("mean_rgb", vec3Json(ps.meanR, ps.meanG, ps.meanB));
    js.set("loaded_landmarks", Json(static_cast<double>(st.loadedBuildings)));
    js.set("visible_landmarks", Json(static_cast<double>(st.visibleBuildings)));
    js.set("manifest_buildings", Json(static_cast<double>(st.manifestBuildings)));
    js.set("inflight_fetches", Json(static_cast<double>(st.inflightFetches)));
    js.set("landmark_bytes", Json(static_cast<double>(st.estimatedBytes)));
    js.set("tiles_loaded", Json(static_cast<double>(app.tiles->tiles.size())));
    js.set("draw_calls", Json(drawCalls));
    js.set("main_draw_calls", Json(mainCalls));
    js.set("shadow_draw_calls", Json(shadowCalls));
    js.set("triangles", Json(triangles));
    js.set("main_triangles", Json(mainTriangles));
    js.set("shadow_triangles", Json(shadowTriangles));
    js.set("offscreen_draw_calls", Json(r.info.offscreen.calls));
    js.set("offscreen_triangles", Json(r.info.offscreen.triangles));
    {
      Json bn = Json::makeObject();
      for (const auto& [k, v] : byName) {
        Json pair = Json::makeArray();
        pair.push(Json(v.first));
        pair.push(Json(v.second));
        bn.set(k, pair);
      }
      js.set("by_name", bn);
    }
    js.set("tiles_view_radius", Json(app.tiles->viewRadius));
    js.set("shadow_box_reach", Json(140.0));
    js.set("fog_near", Json(app.sky.fog->near));
    js.set("fog_far", Json(app.sky.fog->far));
    js.set("night_factor", Json(nightF));
    js.set("jpeg_ok", Json(jpgOk));
    js.set("jpeg_sof0", Json(isSof0));
    js.set("jpeg_progressive", Json(isProg));
    shotsOut.push(js);
  }

  const double tShotsMs = nowMs() - tShotsStart;
  const double tTotalMs = nowMs() - tProgramStart;

  Json root = Json::makeObject();
  root.set("tool", Json("baunatal_qa_snapshot"));
  root.set("engine", Json("DriveSim 3.0.0"));
  root.set("gl_driver", Json(driverName));
  root.set("gl_version", Json(glVersion));
  root.set("data_root", Json(paths.root));
  root.set("map_dir", Json(paths.mapDir));
  root.set("game_assets_dir", Json(paths.gameAssetsDir));
  root.set("tiles_view_radius", Json(app.tiles->viewRadius));
  root.set("fog_near", Json(app.sky.fog->near));
  root.set("fog_far", Json(app.sky.fog->far));
  root.set("camera_far", Json(app.camera->far));
  root.set("radius_scale", Json(opt.radiusScale));
  root.set("max_active", Json(opt.maxActive));
  root.set("max_memory_mb", Json(opt.maxMemoryMb));
  root.set("look_textures_have", Json(static_cast<double>(ed::lookHave())));
  root.set("look_textures_total", Json(static_cast<double>(ed::lookTable().textures.size())));
  root.set("ph_world_textures_have", Json(static_cast<double>(phSt.texturesHave)));
  root.set("ph_world_textures_total", Json(static_cast<double>(phSt.texturesTotal)));
  root.set("ph_world_models_have", Json(static_cast<double>(phSt.modelsHave)));
  root.set("ph_world_models_total", Json(static_cast<double>(phSt.modelsTotal)));
  root.set("manifest_buildings", Json(static_cast<double>(game.landmarks ? game.landmarks->stats().manifestBuildings : 0)));
  root.set("net_ready", Json(netReady));
  root.set("inject_ms", Json(tInjectMs));
  root.set("shots_render_ms", Json(tShotsMs));
  root.set("total_time_s", Json(tTotalMs / 1000.0));
  root.set("total_draw_calls", Json(static_cast<double>(totalDrawCalls)));
  root.set("shots", shotsOut);

  {
    std::error_code ec;
    const std::filesystem::path outPath(opt.summaryPath);
    if (outPath.has_parent_path()) std::filesystem::create_directories(outPath.parent_path(), ec);
    std::ofstream f(opt.summaryPath);
    if (f.is_open()) {
      f << root.stringify() << "\n";
    } else {
      std::fprintf(stderr, "[qa] WARN: could not write summary %s\n", opt.summaryPath.c_str());
    }
  }
  std::printf("[qa] done: %zu shots rendered in %.2f s (shots %.2f s); summary: %s\n", shots.size(), tTotalMs / 1000.0,
              tShotsMs / 1000.0, opt.summaryPath.c_str());
  return 0;
}
