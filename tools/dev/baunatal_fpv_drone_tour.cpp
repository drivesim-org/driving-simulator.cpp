// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Baunatal Red-Zone FPV Acrobatic Drone Film - Headless EGL Native Renderer.
 *
 * Boots the full DriveSim 3.0.0 engine without a browser (1800 m tile radius,
 * all 2,450+ landmarks, sky, shadows, PBR textures), follows the 6-DOF
 * fps_drone_script flight path at 60 fps (or any rate), and renders:
 *   - direct raw RGBA frame streaming into ffmpeg via --pipe-cmd (zero
 *     intermediate PNG/raw files on disk, ready for 8K60 NVENC),
 *   - tiled rendering fallback when W/H exceed the GPU texture limit,
 *   - fast 16-shot keyframe storyboard JPGs with optional telemetry HUD,
 *   - telemetry JSON and --print-plan summary.
 */
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "editor/tools/asset.h"
#include "editor/tools/look.h"
#include "editor/tools/phworld.h"
#include "engine/engine.h"
#include "engine/renderer.h"
#include "game/app.h"
#include "game/clock.h"
#include "game/fpv_drone_script.h"
#include "game/game.h"
#include "game/settings.h"
#include "input/input.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/json.h"
#include "platform/native/canvas_fonts.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "platform/pngwrite.h"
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
#include "render/vehiclestream.h"
#include "ui/hud.h"
#include "world/assets.h"
#include "spatial/far.h"

using namespace fs;

namespace {

struct Options {
  int width = 1920;
  int height = 1080;
  bool widthSet = false;
  bool heightSet = false;
  double fps = 60.0;
  std::string pipeCmd;
  std::string outRawDir;
  std::string outPngDir;
  std::string keyframesDir;
  int keyframeCount = 16;
  std::string keyframeTimes;
  std::string waypointsJson;
  std::string telemetryPath;
  std::string dataDir;
  double viewRadius = 1800.0;
  double radiusScale = 1.25;
  int maxActive = 650;
  int maxMemoryMb = 1536;
  int settle = 120;
  int maxFrames = 1200;
  long long frames = 0;       // 0 = full duration
  int frameStride = 1;
  double startTime = 0.0;
  bool printPlan = false;
  bool hud = false;
  bool parkhausInterior = false;
  bool noPbr = false;
  bool watermark = false;
  bool quiet = false;
};

void printHelp() {
  std::printf(
      "baunatal_fpv_drone_tour - 3.5-minute 6-DOF FPV acrobatic drone film renderer\n"
      "\n"
      "Options:\n"
      "  --print-plan          Print 12-act timing, distance, speed and trick table, then exit\n"
      "  --keyframes=DIR       Render keyframe storyboard JPGs + fpv_telemetry.json into DIR\n"
      "  --keyframe-count=N    Number of storyboard frames (default 16)\n"
      "  --keyframe-times=T,T  Explicit comma-separated keyframe times in seconds\n"
      "  --width=W --height=H  Output resolution (default 1920x1080; tiling automatic > maxTex)\n"
      "  --fps=N               Frame rate (default 60)\n"
      "  --pipe-cmd=CMD        Stream raw RGBA frames directly into CMD (e.g. ffmpeg stdin)\n"
      "  --out-raw=DIR         Optional raw RGBA frame dump directory\n"
      "  --out-png=DIR         Optional PNG frame dump directory\n"
      "  --frames=N            Limit emitted frames (0 = full flight)\n"
      "  --frame-stride=K      Emit every K-th frame (advance time by K/fps)\n"
      "  --start-time=SEC      Start flight at SEC seconds (default 0)\n"
      "  --hud                 Draw telemetry HUD overlay on keyframes / emitted frames\n"
      "  --parkhaus-interior   Enable Parkhaus sunken interior deck waypoint hook\n"
      "  --waypoints=FILE      Load external waypoint JSON override\n"
      "  --telemetry=FILE      Write telemetry JSON here\n"
      "  --data-dir=DIR        Offline map data root (default: auto-detect)\n"
      "  --view-radius=M       Tile/landmark world draw radius in metres (default 1800)\n"
      "  --max-active=N        Max concurrently loaded landmark slots (default 650)\n"
      "  --max-memory-mb=N     Landmark LRU GPU memory cap in MB (default 1536)\n"
      "  --settle=N            Settle iterations before keyframes (default 120)\n"
      "  --no-pbr              Skip Poly Haven PBR texture injection\n"
      "  --watermark           Stamp WIP watermark in corner\n"
      "  --quiet               Reduce progress output\n"
      "  --help                Show this help\n");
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
    } else if (k == "--print-plan") {
      o.printPlan = true;
    } else if (k == "--width") {
      o.width = std::max(16, std::atoi(v.c_str()));
      o.widthSet = true;
    } else if (k == "--height") {
      o.height = std::max(16, std::atoi(v.c_str()));
      o.heightSet = true;
    } else if (k == "--fps") {
      o.fps = std::clamp(std::atof(v.c_str()), 1.0, 120.0);
    } else if (k == "--pipe-cmd") {
      o.pipeCmd = v;
    } else if (k == "--out-raw") {
      o.outRawDir = v;
    } else if (k == "--out-png") {
      o.outPngDir = v;
    } else if (k == "--keyframes") {
      o.keyframesDir = v;
    } else if (k == "--keyframe-count") {
      o.keyframeCount = std::max(1, std::atoi(v.c_str()));
    } else if (k == "--keyframe-times") {
      o.keyframeTimes = v;
    } else if (k == "--waypoints") {
      o.waypointsJson = v;
    } else if (k == "--telemetry") {
      o.telemetryPath = v;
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
    } else if (k == "--frames") {
      o.frames = std::max(0LL, std::atoll(v.c_str()));
    } else if (k == "--frame-stride") {
      o.frameStride = std::max(1, std::atoi(v.c_str()));
    } else if (k == "--start-time") {
      o.startTime = std::max(0.0, std::atof(v.c_str()));
    } else if (k == "--hud") {
      o.hud = true;
    } else if (k == "--parkhaus-interior") {
      o.parkhausInterior = true;
    } else if (k == "--no-pbr") {
      o.noPbr = true;
    } else if (k == "--watermark") {
      o.watermark = true;
    } else if (k == "--quiet") {
      o.quiet = true;
    } else {
      std::fprintf(stderr, "[fpv] unknown option: %s\n", k.c_str());
      return false;
    }
  }
  return true;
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
  roots.push_back("/home/user/baunatal_offline_nvidia_tour/data");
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
    std::fprintf(stderr, "[fpv] ERROR: offline map data not found (tried --data-dir, FS_DATA_DIR, ./data, cache)\n");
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
    std::fprintf(stderr, "[fpv] ERROR: offline game_assets (landmarks.json + manifest.json) not found\n");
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
  if (repoRoot.empty()) {
    if (isFile(p.root + "/web/data/polyhaven-look.json"))
      repoRoot = p.root + "/web";
    else
      repoRoot = "/home/user/Documents/driving-simulator.cpp";
  }
  // repoRoot points either at repo root or web/ root; normalize.
  if (isFile(repoRoot + "/data/polyhaven-look.json")) {
    p.webAssetsRoot = repoRoot + "/assets";
    p.dataDir = repoRoot + "/data";
    p.webAssetsDir = repoRoot + "/game_assets";
  } else {
    p.webAssetsRoot = repoRoot + "/web/assets";
    p.dataDir = repoRoot + "/web/data";
    p.webAssetsDir = repoRoot + "/web/game_assets";
  }
  if (!isFile(p.webAssetsDir + "/ph_tree_broadleaf_lod0.glb")) {
    const std::vector<std::string> webCandidates = {
        p.root + "/web_assets",
        p.root + "/game_assets",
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
      repoRoot + "/signs",
  };
  for (const std::string& d : signCandidates) {
    if (isFile(d + "/signs.json") && isFile(d + "/manifest.json")) {
      p.signsDir = d;
      break;
    }
  }
  for (const std::string& d : std::vector<std::string>{p.root + "/lang", repoRoot + "/web/lang", repoRoot + "/lang"}) {
    if (isDir(d) && isFile(d + "/en.json")) {
      p.langDir = d;
      break;
    }
  }
  for (const std::string& d : std::vector<std::string>{p.root + "/fonts", repoRoot + "/external/progressive-engine/third_party/fonts", repoRoot + "/third_party/fonts", repoRoot + "/web/third_party/fonts",
                                                         "/home/user/Documents/driving-simulator.cpp/external/progressive-engine/third_party/fonts"}) {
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

// --- Poly Haven / Baunatal PBR asset injection (same as baunatal_qa_snapshot) ---

std::string registerPolyHavenTex(const std::string& slug, const std::string& role, const std::string& path,
                                 double metres, const std::string& norId, uint8_t salt) {
  Bytes data = readFileBytes(path);
  if (data.empty()) return "";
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
  return kept ? kept->id : std::string();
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
    if (!d.norPath.empty()) norId = registerPolyHavenTex(d.slug, "nor", d.norPath, d.metres, "", static_cast<uint8_t>(d.salt + 10));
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
  look->key = spec.key + "|t" + std::to_string(static_cast<int>(tier)) + "|sqb";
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

// --- JPEG writer (plutovg SOF0 baseline) ---

void jpgWriteCb(void* closure, void* data, int size) {
  auto* out = static_cast<std::vector<unsigned char>*>(closure);
  const unsigned char* p = static_cast<const unsigned char*>(data);
  out->insert(out->end(), p, p + size);
}

void rgbaBottomUpToBgraTopDown(const std::vector<uint8_t>& rgbaBottomUp, int w, int h, std::vector<uint8_t>& bgra) {
  const size_t rowBytes = static_cast<size_t>(w) * 4;
  bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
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
}

void drawHudOverlayBgra(std::vector<uint8_t>& bgra, int w, int h, const FpvSample& sp, int shotIndex, int shotTotal,
                        bool watermark) {
  plutovg_surface_t* surf = plutovg_surface_create_for_data(bgra.data(), w, h, w * 4);
  if (!surf) return;
  plutovg_canvas_t* cv = plutovg_canvas_create(surf);
  if (!cv) {
    plutovg_surface_destroy(surf);
    return;
  }
  plutovg_font_face_t* faceBold = plutovg_font_face_load_from_file("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 0);
  plutovg_font_face_t* faceReg = plutovg_font_face_load_from_file("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 0);
  if (!faceBold) faceBold = plutovg_font_face_load_from_file("/home/user/Documents/driving-simulator.cpp/external/progressive-engine/third_party/fonts/NotoSans-600.ttf", 0);
  if (!faceReg) faceReg = plutovg_font_face_load_from_file("/home/user/Documents/driving-simulator.cpp/external/progressive-engine/third_party/fonts/NotoSans-400.ttf", 0);

  const float scale = static_cast<float>(h) / 720.0f;
  const float fsBig = 22.0f * scale;
  const float fsSmall = 15.0f * scale;
  const float pad = 18.0f * scale;
  // Bottom translucent telemetry bar.
  plutovg_canvas_set_rgba(cv, 0.03f, 0.05f, 0.08f, 0.72f);
  plutovg_canvas_fill_rect(cv, 0, h - 78.0f * scale, static_cast<float>(w), 78.0f * scale);

  char line1[256], line2[256], line3[160];
  std::snprintf(line1, sizeof line1, "SHOT %02d/%02d  |  ACT %d/12  |  %s", shotIndex, shotTotal, sp.act, sp.trickName.c_str());
  std::snprintf(line2, sizeof line2, "SPEED %.0f km/h   AGL %.1f m   ROLL %.0f deg   PITCH %.0f deg   FOV %.1f deg   %.1fG",
                sp.speedKmh, std::max(0.0, sp.agl), sp.rollDeg, sp.pitchDeg, sp.fovDeg, sp.gForce);
  std::snprintf(line3, sizeof line3, "t=%.1fs  dist=%.0fm  pos=(%.1f, %.1f, %.1f)", sp.timeSec, sp.trackDist,
                sp.pos.x, sp.pos.y, sp.pos.z);

  if (faceBold) {
    plutovg_canvas_set_font(cv, faceBold, fsBig);
    plutovg_canvas_set_rgba(cv, 1.0f, 0.96f, 0.86f, 1.0f);
    plutovg_canvas_fill_text(cv, line1, -1, PLUTOVG_TEXT_ENCODING_UTF8, pad, h - 48.0f * scale);
  }
  if (faceReg) {
    plutovg_canvas_set_font(cv, faceReg, fsSmall);
    plutovg_canvas_set_rgba(cv, 0.80f, 0.92f, 1.0f, 1.0f);
    plutovg_canvas_fill_text(cv, line2, -1, PLUTOVG_TEXT_ENCODING_UTF8, pad, h - 25.0f * scale);
    plutovg_canvas_set_rgba(cv, 0.68f, 0.74f, 0.80f, 1.0f);
    plutovg_canvas_fill_text(cv, line3, -1, PLUTOVG_TEXT_ENCODING_UTF8, pad, h - 7.0f * scale);
  }
  // Top act caption.
  if (faceBold) {
    plutovg_canvas_set_rgba(cv, 0.02f, 0.04f, 0.06f, 0.62f);
    plutovg_canvas_fill_rect(cv, 0, 0, static_cast<float>(w), 34.0f * scale);
    plutovg_canvas_set_font(cv, faceBold, 16.0f * scale);
    plutovg_canvas_set_rgba(cv, 0.96f, 0.98f, 1.0f, 1.0f);
    plutovg_canvas_fill_text(cv, sp.actName.c_str(), -1, PLUTOVG_TEXT_ENCODING_UTF8, pad, 23.0f * scale);
  }
  if (watermark && faceBold) {
    plutovg_canvas_set_font(cv, faceBold, 18.0f * scale);
    plutovg_canvas_set_rgba(cv, 1.0f, 1.0f, 1.0f, 0.55f);
    plutovg_canvas_fill_text(cv, "WIP", -1, PLUTOVG_TEXT_ENCODING_UTF8, w - 70.0f * scale, 26.0f * scale);
  }
  plutovg_canvas_destroy(cv);
  if (faceBold) plutovg_font_face_destroy(faceBold);
  if (faceReg) plutovg_font_face_destroy(faceReg);
  plutovg_surface_destroy(surf);
}

bool saveBgraJpeg(const std::string& path, std::vector<uint8_t>& bgra, int w, int h, int quality) {
  plutovg_surface_t* surf = plutovg_surface_create_for_data(bgra.data(), w, h, w * 4);
  if (!surf) return false;
  std::vector<unsigned char> jpg;
  jpg.reserve(static_cast<size_t>(w) * static_cast<size_t>(h) / 4);
  const bool ok = plutovg_surface_write_to_jpg_stream(surf, jpgWriteCb, &jpg, quality);
  plutovg_surface_destroy(surf);
  if (!ok || jpg.size() < 4) return false;
  std::error_code ec;
  const std::filesystem::path outPath(path);
  if (outPath.has_parent_path()) std::filesystem::create_directories(outPath.parent_path(), ec);
  std::ofstream out(path, std::ios::binary);
  if (!out.is_open()) return false;
  out.write(reinterpret_cast<const char*>(jpg.data()), static_cast<std::streamsize>(jpg.size()));
  return static_cast<bool>(out);
}

Json vec3Json(const Vector3& v) {
  Json a = Json::makeArray();
  a.push(Json(v.x));
  a.push(Json(v.y));
  a.push(Json(v.z));
  return a;
}

// --- Tiled frame capture (single pass up to maxTextureSize; automatic tiles for 8K on 4K GPUs) ---

struct FrameCapture {
  int fullW = 1920;
  int fullH = 1080;
  int tileW = 1920;
  int tileH = 1080;
  int nx = 1;
  int ny = 1;
  std::vector<uint8_t> tilePx;
  std::vector<uint8_t> wholePx;  // bottom-up RGBA rows
  std::vector<uint8_t> topPx;    // top-down RGBA rows (pipe / display order)

  void setup(App& app, int w, int h) {
    Renderer& renderer = app.renderer;
    fullW = w;
    fullH = h;
    int maxSide = 8192;
    if (const int dev = renderer.maxTextureSize(); dev > 0) maxSide = std::min(maxSide, dev);
    nx = (w + maxSide - 1) / maxSide;
    ny = (h + maxSide - 1) / maxSide;
    tileW = (w + nx - 1) / nx;
    tileH = (h + ny - 1) / ny;
    plat::native::setViewport(tileW, tileH, 1);
    renderer.setPixelRatio(1.0);
    renderer.setSize(tileW, tileH);
    if (nx > 1 || ny > 1) tilePx.resize(static_cast<size_t>(tileW) * static_cast<size_t>(tileH) * 4);
    wholePx.resize(static_cast<size_t>(fullW) * static_cast<size_t>(fullH) * 4);
    topPx.resize(static_cast<size_t>(fullW) * static_cast<size_t>(fullH) * 4);
    std::printf("[fpv] capture %dx%d (tiles %dx%d of %dx%d, maxTex=%d)\n", fullW, fullH, nx, ny, tileW, tileH,
                renderer.maxTextureSize());
  }

  void copyTile(int x0, int y0, const std::vector<uint8_t>& src, int srcW, int srcH) {
    const int copyW = std::min(srcW, fullW - x0);
    if (copyW <= 0) return;
    for (int r = 0; r < srcH; r++) {
      const int row = fullH - 1 - (y0 + srcH - 1 - r);
      if (row < 0 || row >= fullH) continue;
      std::memcpy(&wholePx[(static_cast<size_t>(row) * static_cast<size_t>(fullW) + static_cast<size_t>(x0)) * 4],
                  &src[static_cast<size_t>(r) * static_cast<size_t>(srcW) * 4],
                  static_cast<size_t>(copyW) * 4);
    }
  }

  // Configure the camera from an FpvSample (6-DOF quaternion + dynamic FOV).
  void applyCamera(App& app, const FpvSample& sp) {
    Camera& cam = *app.camera;
    cam.aspect = static_cast<double>(fullW) / static_cast<double>(fullH);
    cam.fov = sp.fovDeg;
    cam.near = 0.15;
    cam.far = 5000.0;
    cam.position.set(sp.pos.x, sp.pos.y, sp.pos.z);
    cam.quaternion.copy(sp.quat);
    cam.updateMatrixWorld(true);
    cam.updateProjectionMatrix();
  }

  // Render one frame with tiling if required; result is in wholePx (bottom-up RGBA).
  void renderFrame(App& app, const FpvSample& sp, const Vector3& focus) {
    Camera& cam = *app.camera;
    Renderer& r = app.renderer;
    if (nx == 1 && ny == 1) {
      cam.clearViewOffset();
      applyCamera(app, sp);
      r.shadowMap.autoUpdate = true;
      app.render(focus);
      r.readPixels(0, 0, fullW, fullH, wholePx.data());
      return;
    }
    // Tile (0,0): full app.render including shadow map update.
    cam.setViewOffset(fullW, fullH, 0, 0, tileW, tileH);
    applyCamera(app, sp);
    cam.setViewOffset(fullW, fullH, 0, 0, tileW, tileH);
    cam.updateProjectionMatrix();
    r.shadowMap.autoUpdate = true;
    app.render(focus);
    r.readPixels(0, 0, tileW, tileH, tilePx.data());
    copyTile(0, 0, tilePx, tileW, tileH);
    r.shadowMap.autoUpdate = false;
    for (int iy = 0; iy < ny; iy++) {
      for (int ix = 0; ix < nx; ix++) {
        if (ix == 0 && iy == 0) continue;
        const int x0 = ix * tileW;
        const int y0 = iy * tileH;
        cam.setViewOffset(fullW, fullH, x0, y0, tileW, tileH);
        applyCamera(app, sp);
        cam.setViewOffset(fullW, fullH, x0, y0, tileW, tileH);
        cam.updateProjectionMatrix();
        r.render(*app.scene, cam);
        r.readPixels(0, 0, tileW, tileH, tilePx.data());
        copyTile(x0, y0, tilePx, tileW, tileH);
      }
    }
    r.shadowMap.autoUpdate = true;
    cam.clearViewOffset();
    cam.aspect = static_cast<double>(fullW) / static_cast<double>(fullH);
    cam.updateProjectionMatrix();
  }

  const uint8_t* topDown() {
    const size_t rowBytes = static_cast<size_t>(fullW) * 4;
    for (int y = 0; y < fullH; y++) {
      const uint8_t* src = &wholePx[static_cast<size_t>(fullH - 1 - y) * rowBytes];
      uint8_t* dst = &topPx[static_cast<size_t>(y) * rowBytes];
      std::memcpy(dst, src, rowBytes);
    }
    return topPx.data();
  }

  bool savePng(const std::string& path, int level = 2) const {
    const std::vector<uint8_t> bytes = encodePng(wholePx.data(), fullW, fullH, true, level);
    if (bytes.empty()) return false;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
  }
};

Vector3 focusPointAhead(const FpvSample& sp) {
  const Vector3 f = sp.forward;
  const double horiz = std::hypot(f.x, f.z);
  double fx = sp.pos.x + (horiz > 1e-3 ? f.x / horiz : 0.0) * 38.0;
  double fz = sp.pos.z + (horiz > 1e-3 ? f.z / horiz : 0.0) * 38.0;
  const double gy = FpvDroneScript::groundY(fx, fz);
  return Vector3(fx, std::max(1.0, sp.pos.y - 2.0), fz);
  (void)gy;
}

}  // namespace

int main(int argc, char** argv) {
  std::signal(SIGPIPE, SIG_IGN);
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  Options opt;
  if (!parseCli(argc, argv, opt)) return 2;

  FpvDroneScript script = buildBaunatalFpvDroneScript(opt.parkhausInterior);
  if (!opt.waypointsJson.empty()) {
    std::ifstream wf(opt.waypointsJson);
    std::string wtext((std::istreambuf_iterator<char>(wf)), std::istreambuf_iterator<char>());
    if (!applyFpvWaypointJson(script, wtext)) {
      std::fprintf(stderr, "[fpv] ERROR: failed to load waypoints JSON: %s\n", opt.waypointsJson.c_str());
      return 1;
    }
  }

  if (opt.printPlan) {
    std::printf("%s", fpvScriptPlanText(script).c_str());
    return 0;
  }

  // Keyframes default to lightweight 1280x720 when caller did not specify size.
  if (!opt.keyframesDir.empty()) {
    if (!opt.widthSet) opt.width = 1280;
    if (!opt.heightSet) opt.height = 720;
  }

  const double tProgramStart = nowMs();
  DataPaths paths;
  if (!resolvePaths(opt, paths)) return 1;
  std::printf("[fpv] offline data root: %s\n", paths.root.c_str());
  std::printf("[fpv]   map:         %s\n", paths.mapDir.c_str());
  std::printf("[fpv]   game_assets: %s\n", paths.gameAssetsDir.c_str());
  std::printf("[fpv]   web_assets:  %s\n", paths.webAssetsDir.c_str());
  std::printf("[fpv]   signs:       %s\n", paths.signsDir.c_str());

  if (!isFile(paths.mapDir + "/map.json") || !isFile(paths.mapDir + "/net.bin.gz") ||
      !isFile(paths.gameAssetsDir + "/landmarks.json") || !isFile(paths.gameAssetsDir + "/manifest.json")) {
    std::fprintf(stderr, "[fpv] ERROR: required offline map/asset files are missing\n");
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

  const int bootW = 1280, bootH = 720;
  plat::native::setViewport(bootW, bootH, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("baunatal_fpv_drone_tour", bootW, bootH)) {
    std::fprintf(stderr, "[fpv] ERROR: headless OpenGL ES context unavailable\n");
    return 1;
  }
  const std::string driverName = plat::gl::rendererName();
  const char* glVersionC = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  const std::string glVersion = glVersionC ? glVersionC : "?";
  std::printf("[fpv] GL driver: %s | version: %s\n", driverName.c_str(), glVersion.c_str());

  int okTextures = 0;
  if (!opt.noPbr) {
    okTextures = injectPbrTextures(paths);
    plat::native::wait(ed::phWorldFetch(false, true, nullptr, true));
  }
  const ed::PhWorldStatus phSt = ed::phWorldStatus();
  if (!opt.noPbr) {
    std::printf("[fpv] assets: textures=%d/17 lookHave=%zu/%zu phWorldTex=%zu/%zu phWorldModels=%zu/%zu\n",
                okTextures, ed::lookHave(), ed::lookTable().textures.size(), phSt.texturesHave, phSt.texturesTotal,
                phSt.modelsHave, phSt.modelsTotal);
  }

  plat::native::manualClock(true, plat::dateMs());
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&quality=ultra&traffic=0&lang=en&view=chase&at=801,198,-90")));
  if (game.landmarks && game.signs) game.landmarks->attachSignRenderer(*game.signs);
  game.looping = false;
  double now = plat::nowMs();
  const double stepMs = 1000.0 / 30.0;
  auto stepGame = [&]() {
    plat::native::pump();
    plat::native::advance(stepMs);
    now += stepMs;
    game.frame(now);
  };
  for (int i = 0; i < 5000 && game.state != "drive"; i++) stepGame();
  if (game.state != "drive") {
    std::fprintf(stderr, "[fpv] ERROR: game failed to reach drive state (%s)\n", game.state.c_str());
    return 1;
  }
  game.spawnHold = false;
  game.input->c.handbrake = 0;
  game.input->c.brake = 0;
  game.input->c.throttle = 0.05;
  stepGame();
  game.input->c.throttle = 0;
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
  app.sky.setSun(28.0, 225.0);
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
  if (!opt.noPbr) applyWorldLook(game);
  else app.sky.setLook(true, false);

  game.wantNet();
  for (int i = 0; i < 20000 && (!game.routeGraphNow() || !game.netIndex); i++) {
    plat::native::pump();
    plat::native::advance(16.0);
  }
  if (!game.routeGraphNow() || !game.netIndex) {
    std::fprintf(stderr, "[fpv] ERROR: offline road network (net.bin.gz) did not load\n");
    return 1;
  }
  if (app.map) {
    plat::native::wait(app.map->loadAround(812.0, 168.5, 2600.0));
    for (int i = 0; i < 40; i++) {
      plat::native::pump();
      app.map->update(812.0, 168.5, 200.0);
    }
  }

  const double duration = script.duration();
  const double radiusScale = std::clamp(opt.radiusScale, 0.25, 2.0);

  auto updateStreaming = [&](const FpvSample& sp, bool settleMode) {
    const double px = sp.pos.x, pz = sp.pos.z;
    const Vector3 f = sp.forward;
    const double fx = std::fabs(f.x) + std::fabs(f.z) > 1e-3 ? f.x : 0.0;
    const double fz = std::fabs(f.x) + std::fabs(f.z) > 1e-3 ? f.z : -1.0;
    plat::native::pump();
    app.tiles->update(px, pz);
    if (game.props) game.props->update(px, pz, fx, fz);
    if (game.landmarks) game.landmarks->update(px, pz, *app.tiles, true, radiusScale);
    if (game.far) game.far->update(px, pz, settleMode ? 12 : 4);
  };

  auto settleAt = [&](const FpvSample& sp) {
    auto settleTiles = [&](double x, double z, int maxIter) {
      for (int i = 0; i < maxIter; i++) {
        plat::native::pump();
        app.tiles->update(x, z);
        if (app.tiles->settled()) break;
      }
      for (int i = 0; i < 4; i++) plat::native::pump();
    };
    settleTiles(sp.pos.x, sp.pos.z, 600);
    size_t prevLoaded = 0, prevVisible = 0, prevBytes = 0;
    int stable = 0;
    LandmarkRenderer::Stats st;
    for (int i = 0; i < opt.maxFrames; i++) {
      plat::native::pump();
      app.tiles->update(sp.pos.x, sp.pos.z);
      if (game.props) game.props->update(sp.pos.x, sp.pos.z, sp.forward.x, sp.forward.z);
      if (game.landmarks) game.landmarks->update(sp.pos.x, sp.pos.z, *app.tiles, true, radiusScale);
      if (game.far) game.far->update(sp.pos.x, sp.pos.z, 8);
      if (game.landmarks) st = game.landmarks->stats();
      const bool done = app.tiles->settled() && st.inflightFetches == 0;
      if (done && i >= 2) {
        if (st.loadedBuildings == prevLoaded && st.visibleBuildings == prevVisible && st.estimatedBytes == prevBytes) {
          if (++stable >= 3) break;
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
    for (int i = 0; i < 12; i++) {
      plat::native::pump();
      app.tiles->update(sp.pos.x, sp.pos.z);
    }
    if (game.landmarks) game.landmarks->update(sp.pos.x, sp.pos.z, *app.tiles, true, radiusScale);
    if (game.props) game.props->update(sp.pos.x, sp.pos.z, sp.forward.x, sp.forward.z);
    app.tiles->lookFollow(sp.pos.x, sp.pos.z);
    if (game.far)
      for (int i = 0; i < 6; i++) game.far->update(sp.pos.x, sp.pos.z, 24);
  };

  struct StoryboardShot {
    int frame = 0;
    std::string file;
    double t = 0.0;
    int act = 1;
    std::string actName;
    std::string trick;
    std::string label;
    FpvSample sp;
  };

  auto writeTelemetry = [&](const std::string& path, double elapsedMs, int framesRendered, double maxPosStep,
                            double maxAngleStepDeg, bool ok, const std::vector<StoryboardShot>* storyboard = nullptr) {
    const FpvTelemetry tel = script.telemetry();
    Json root = Json::makeObject();
    root.set("tool", Json("baunatal_fpv_drone_tour"));
    root.set("engine", Json("DriveSim 3.0.0"));
    root.set("gl_driver", Json(driverName));
    root.set("resolve_ok", Json(ok));
    root.set("duration_s", Json(tel.durationSec));
    root.set("track_length_m", Json(tel.trackLengthM));
    root.set("avg_speed_kmh", Json(tel.avgSpeedKmh));
    root.set("min_speed_kmh", Json(tel.minSpeedKmh));
    root.set("max_speed_kmh", Json(tel.maxSpeedKmh));
    root.set("act_count", Json(tel.actCount));
    root.set("frames_rendered", Json(framesRendered));
    root.set("wall_ms", Json(elapsedMs));
    root.set("max_pos_step_m", Json(maxPosStep));
    root.set("max_angle_step_deg", Json(maxAngleStepDeg));
    Json acts = Json::makeArray();
    for (int a = 0; a < tel.actCount && a < static_cast<int>(tel.actStart.size()); a++) {
      Json aj = Json::makeObject();
      aj.set("act", Json(a + 1));
      aj.set("name", Json(tel.actNames[a].second));
      aj.set("start_s", Json(tel.actStart[a]));
      aj.set("end_s", Json(tel.actEnd[a]));
      acts.push(aj);
    }
    root.set("acts", acts);
    Json kfs = Json::makeArray();
    for (const FpvKeyMark& m : tel.keyframes) {
      const FpvSample sp = script.sample(m.t);
      Json kj = Json::makeObject();
      kj.set("t_s", Json(m.t));
      kj.set("act", Json(m.act));
      kj.set("trick", Json(fpvTrickName(m.trick)));
      kj.set("label", Json(m.label));
      kj.set("pos", vec3Json(sp.pos));
      kj.set("speed_kmh", Json(sp.speedKmh));
      kj.set("agl_m", Json(sp.agl));
      kj.set("roll_deg", Json(sp.rollDeg));
      kj.set("pitch_deg", Json(sp.pitchDeg));
      kj.set("fov_deg", Json(sp.fovDeg));
      kj.set("g_force", Json(sp.gForce));
      kj.set("quat", Json::makeArray());
      Json q = Json::makeArray();
      q.push(Json(sp.quat.x));
      q.push(Json(sp.quat.y));
      q.push(Json(sp.quat.z));
      q.push(Json(sp.quat.w));
      kj.set("quat", q);
      kfs.push(kj);
    }
    root.set("keyframes", kfs);
    if (storyboard && !storyboard->empty()) {
      Json board = Json::makeArray();
      for (const StoryboardShot& shot : *storyboard) {
        const FpvSample& sp = shot.sp;
        Json sj = Json::makeObject();
        sj.set("frame", Json(shot.frame));
        sj.set("file", Json(shot.file));
        sj.set("t_s", Json(shot.t));
        sj.set("act", Json(shot.act));
        sj.set("act_name", Json(shot.actName));
        sj.set("trick", Json(shot.trick));
        sj.set("label", Json(shot.label));
        sj.set("pos", vec3Json(sp.pos));
        sj.set("speed_kmh", Json(sp.speedKmh));
        sj.set("agl_m", Json(sp.agl));
        sj.set("roll_deg", Json(sp.rollDeg));
        sj.set("pitch_deg", Json(sp.pitchDeg));
        sj.set("fov_deg", Json(sp.fovDeg));
        sj.set("g_force", Json(sp.gForce));
        board.push(sj);
      }
      root.set("storyboard", board);
    }
    std::error_code ec;
    const std::filesystem::path outPath(path);
    if (outPath.has_parent_path()) std::filesystem::create_directories(outPath.parent_path(), ec);
    std::ofstream f(path);
    if (f.is_open()) f << root.stringify() << "\n";
  };

  // ---------------- KEYFRAMES STORYBOARD MODE ----------------
  if (!opt.keyframesDir.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(opt.keyframesDir, ec);
    const FpvTelemetry tel = script.telemetry();
    std::vector<double> times;
    std::vector<std::string> labels;
    if (!opt.keyframeTimes.empty()) {
      std::stringstream ss(opt.keyframeTimes);
      std::string item;
      while (std::getline(ss, item, ',')) {
        const double t = std::atof(item.c_str());
        if (std::isfinite(t)) {
          times.push_back(std::clamp(t, 0.0, duration));
          labels.emplace_back();
        }
      }
    } else {
      // Curated 16 signature storyboard beats in chronological order.
      static const char* const wanted[] = {
          "ZOB South Canopy Thread-the-Needle",
          "Kirche 720 Tower Corkscrew",
          "Split-S Inverted Dive",
          "City-Parkhaus Rooftop Burst",
          "360 Vertical Power Loop Apex",
          "Marktplatz Plaza Low Swoop",
          "East Towers Aileron Barrel Roll",
          "Crimson VW Scirocco Skim",
          "Aral Fuel Canopy Thread-the-Needle",
          "Altenbauna NE Split-S Dive",
          "Musikschule & THS Ridge",
          "AquaPark Dome Knife-Edge Arc",
          "Parkstadion 45m Diving Bowl",
          "VW Beetle Roundabout 360 Orbit",
          "THA 5-7 Canyon Pass & Immelmann",
          "High Reveal Pull-Out over Baunatal",
      };
      std::vector<std::pair<double, std::string>> picked;
      for (const char* w : wanted) {
        for (const FpvKeyMark& m : tel.keyframes) {
          if (m.label == w) {
            picked.emplace_back(m.t, m.label);
            break;
          }
        }
      }
      if (static_cast<int>(picked.size()) != opt.keyframeCount && !tel.keyframes.empty()) {
        picked.clear();
        const int cnt = std::max(1, opt.keyframeCount);
        for (int i = 0; i < cnt; i++) {
          const size_t idx = static_cast<size_t>(std::min<long long>(
              static_cast<long long>(tel.keyframes.size()) - 1,
              static_cast<long long>(i) * static_cast<long long>(tel.keyframes.size()) / cnt));
          picked.emplace_back(tel.keyframes[idx].t, tel.keyframes[idx].label);
        }
      }
      std::sort(picked.begin(), picked.end(),
                [](const std::pair<double, std::string>& a, const std::pair<double, std::string>& b) {
                  return a.first < b.first;
                });
      for (const auto& pr : picked) {
        times.push_back(pr.first);
        labels.push_back(pr.second);
      }
    }
    const int total = static_cast<int>(times.size());
    FrameCapture cap;
    cap.setup(app, opt.width, opt.height);
    std::vector<uint8_t> bgra;
    std::vector<StoryboardShot> storyboard;
    storyboard.reserve(static_cast<size_t>(total));
    double maxPosStep = 0, maxAngleStepDeg = 0;
    bool ok = true;
    for (int i = 0; i < total; i++) {
      const double t = times[i];
      const FpvSample sp = script.sample(t);
      const double t0 = nowMs();
      settleAt(sp);
      const Vector3 focus = focusPointAhead(sp);
      cap.renderFrame(app, sp, focus);
      const double tRender = nowMs() - t0;
      // Keyframe storyboards always carry the compact telemetry overlay.
      rgbaBottomUpToBgraTopDown(cap.wholePx, opt.width, opt.height, bgra);
      drawHudOverlayBgra(bgra, opt.width, opt.height, sp, i + 1, total, opt.watermark);
      char name[64];
      std::snprintf(name, sizeof name, "frame_%02d.jpg", i + 1);
      const std::string outPath = opt.keyframesDir + "/" + name;
      const bool jpgOk = saveBgraJpeg(outPath, bgra, opt.width, opt.height, 92);
      // Quick brightness check on the saved top-down BGRA buffer.
      double sumL = 0;
      const size_t totalPx = static_cast<size_t>(opt.width) * static_cast<size_t>(opt.height);
      for (size_t p = 0; p < totalPx; p += 97) {
        const uint8_t* q = &bgra[p * 4];
        sumL += 0.2126 * q[2] + 0.7152 * q[1] + 0.0722 * q[0];
      }
      const double meanL = sumL / static_cast<double>((totalPx + 96) / 97);
      if (!jpgOk || meanL < 4.0) ok = false;
      std::string label = (i < static_cast<int>(labels.size()) && !labels[i].empty())
                              ? labels[i]
                              : (sp.actName + " / " + sp.trickName);
      StoryboardShot shot;
      shot.frame = i + 1;
      shot.file = name;
      shot.t = t;
      shot.act = sp.act;
      shot.actName = sp.actName;
      shot.trick = sp.trickName;
      shot.label = label;
      shot.sp = sp;
      storyboard.push_back(shot);
      std::printf("[fpv] keyframe %02d/%02d t=%.1fs act=%d %s | %.0f km/h | AGL %.1f | roll %.0f | luma %.0f | %.0f ms | %s | %s\n",
                  i + 1, total, t, sp.act, sp.trickName.c_str(), sp.speedKmh, sp.agl, sp.rollDeg, meanL, tRender,
                  jpgOk ? "ok" : "FAIL", label.c_str());
      (void)maxPosStep;
      (void)maxAngleStepDeg;
    }
    std::string telPath = opt.telemetryPath.empty() ? (opt.keyframesDir + "/fpv_telemetry.json") : opt.telemetryPath;
    writeTelemetry(telPath, nowMs() - tProgramStart, total, 0, 0, ok, &storyboard);
    std::printf("[fpv] storyboard done: %d frames, telemetry %s (%.1f s)\n", total, telPath.c_str(),
                (nowMs() - tProgramStart) / 1000.0);
    return ok ? 0 : 1;
  }

  // ---------------- FULL FLIGHT RENDER MODE ----------------
  if (!opt.outRawDir.empty()) std::filesystem::create_directories(opt.outRawDir);
  if (!opt.outPngDir.empty()) std::filesystem::create_directories(opt.outPngDir);
  FILE* pipe = nullptr;
  if (!opt.pipeCmd.empty()) {
    pipe = popen(opt.pipeCmd.c_str(), "w");
    if (!pipe) {
      std::fprintf(stderr, "[fpv] ERROR: popen failed for --pipe-cmd\n");
      return 1;
    }
  }
  FrameCapture cap;
  cap.setup(app, opt.width, opt.height);
  // Settle the start point once before frame 0.
  {
    FpvSample sp0 = script.sample(opt.startTime);
    settleAt(sp0);
  }
  const double dt = 1.0 / opt.fps;
  const int stride = std::max(1, opt.frameStride);
  const long long totalSteps = static_cast<long long>(std::ceil(std::max(0.0, duration - opt.startTime) * opt.fps));
  long long emitted = 0;
  long long step = 0;
  double prevT = -1e9;
  Vector3 prevPos, prevUp;
  Quaternion prevQ;
  bool havePrev = false;
  double maxPosStep = 0, maxAngleStepDeg = 0;
  int nanCount = 0;
  bool pipeError = false;
  bool checkOk = true;
  std::vector<uint8_t> bgra;
  const size_t rawFrameBytes = static_cast<size_t>(opt.width) * static_cast<size_t>(opt.height) * 4;
  const auto wallStart = std::chrono::steady_clock::now();
  for (step = 0;; step += stride) {
    const double t = opt.startTime + static_cast<double>(step) * dt;
    if (t >= duration - 1e-6 && step > 0) break;
    const FpvSample sp = script.sample(t);
    const double vals[] = {sp.pos.x, sp.pos.y, sp.pos.z, sp.quat.x, sp.quat.y, sp.quat.z, sp.quat.w,
                           sp.fovDeg, sp.speedKmh, sp.gForce};
    for (double v : vals)
      if (!std::isfinite(v)) nanCount++;
    if (havePrev) {
      const double dp = (sp.pos - prevPos).length();
      const double ang = prevQ.angleTo(sp.quat) * 180.0 / 3.14159265358979323846;
      maxPosStep = std::max(maxPosStep, dp);
      maxAngleStepDeg = std::max(maxAngleStepDeg, ang);
      if (sp.up.dot(prevUp) < -0.95) {
        // Continuous flip would be a bug (should pass through 0 smoothly).
        if (t - prevT < dt * stride * 1.5) checkOk = false;
      }
    }
    prevPos = sp.pos;
    prevUp = sp.up;
    prevQ = sp.quat;
    prevT = t;
    havePrev = true;

    updateStreaming(sp, false);
    const Vector3 focus = focusPointAhead(sp);
    cap.renderFrame(app, sp, focus);
    const uint8_t* top = cap.topDown();
    if (opt.hud || opt.watermark) {
      rgbaBottomUpToBgraTopDown(cap.wholePx, opt.width, opt.height, bgra);
      drawHudOverlayBgra(bgra, opt.width, opt.height, sp, static_cast<int>(emitted + 1), 0, opt.watermark);
      // Convert BGRA back to RGBA in topPx.
      for (size_t i = 0; i < rawFrameBytes; i += 4) {
        cap.topPx[i + 0] = bgra[i + 2];
        cap.topPx[i + 1] = bgra[i + 1];
        cap.topPx[i + 2] = bgra[i + 0];
        cap.topPx[i + 3] = 255;
      }
      top = cap.topPx.data();
    }
    if (pipe) {
      if (std::fwrite(top, 1, rawFrameBytes, pipe) != rawFrameBytes) {
        std::fprintf(stderr, "[fpv] ERROR: short write to pipe at frame %lld\n", emitted + 1);
        pipeError = true;
        checkOk = false;
        break;
      }
    }
    if (!opt.outRawDir.empty()) {
      char name[64];
      std::snprintf(name, sizeof name, "frame_%05lld.rgba", emitted + 1);
      std::ofstream f(opt.outRawDir + "/" + name, std::ios::binary);
      f.write(reinterpret_cast<const char*>(top), static_cast<std::streamsize>(rawFrameBytes));
    }
    if (!opt.outPngDir.empty()) {
      char name[64];
      std::snprintf(name, sizeof name, "frame_%05lld.png", emitted + 1);
      cap.savePng(opt.outPngDir + "/" + name, 2);
    }
    emitted++;
    if (!opt.quiet && emitted % 120 == 0) {
      const double wSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - wallStart).count();
      std::printf("[fpv] frame %lld | t=%.1fs/%.1fs | %.0f km/h | act %d | wall %.1fs\n", emitted, t, duration,
                  sp.speedKmh, sp.act, wSec);
    }
    if (opt.frames > 0 && emitted >= opt.frames) break;
    if (step > totalSteps && opt.frameStride <= 1) break;
  }
  if (pipe) {
    const int rc = pclose(pipe);
    if (pipeError || rc != 0) {
      std::fprintf(stderr, "[fpv] ERROR: pipe command exited with %d\n", rc);
      checkOk = false;
    }
  }
  const double elapsed = nowMs() - tProgramStart;
  if (nanCount > 0) checkOk = false;
  if (!opt.telemetryPath.empty()) writeTelemetry(opt.telemetryPath, elapsed, static_cast<int>(emitted), maxPosStep, maxAngleStepDeg, checkOk);
  std::printf("[fpv] done: emitted=%lld frames %dx%d @ %.0f fps | wall=%.1fs | maxStep=%.3fm maxAngleStep=%.2fdeg | nan=%d | %s\n",
              emitted, opt.width, opt.height, opt.fps, elapsed / 1000.0, maxPosStep, maxAngleStepDeg, nanCount,
              checkOk ? "OK" : "FAIL");
  return checkOk ? 0 : 1;
}
