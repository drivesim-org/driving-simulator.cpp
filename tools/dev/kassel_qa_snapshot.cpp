// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Headless EGL Game Engine QA Snapshot Renderer for DriveSim 3.0.0 (Kassel / Baunatal).
 *
 * Boots the REAL full C++ DriveSim 3.0.0 engine (`Game`) off-screen on real `.fsb` terrain tiles,
 * real `landmarks.json` + neighboring PBR `.glb` landmarks, native trees, roads, curbs, signs,
 * sky, shadows, and configurable view radius up to 1800 m. Loads the map + landmarks ONCE and
 * renders a batch of camera shots defined in a JSON file in a single process invocation.
 *
 *   kassel_qa_snapshot --cameras cameras.json [--map-dir DIR] [--assets-dir DIR]
 *                      [--view-radius M] [--quality PRESET] [--summary summary.json]
 *
 * Camera JSON format (either a top-level array or {"cameras": [...]}):
 *   {
 *     "id": "shot_01",
 *     "out": "/path/to/out.jpg",         // .jpg/.jpeg -> baseline SOF0 JPEG, .png -> PNG
 *     "lat": 51.31436, "lon": 9.49770,   // OR "x": 6799.9, "z": -6774.9 (world metres)
 *     "eyeHeight": 2.4,                  // metres above live terrain ground (default 2.4)
 *     // OR "y": 140.0,                  // absolute world Y elevation (metres)
 *     "headingDeg": 0.0,                 // compass heading: 0=N(-Z), 90=E(+X), 180=S(+Z), 270=W(-X)
 *     "pitchDeg": -2.0,                  // negative = look down
 *     "vfovDeg": 65.0,                   // vertical field of view (degrees)
 *     "width": 1280, "height": 800,      // pixel size (default 1280 x 800)
 *     "hour": 11.5                       // world clock hour on 2026-06-15 UTC (default 11.5)
 *   }
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "editor/tools/asset.h"
#include "editor/tools/look.h"
#include "editor/tools/phworld.h"
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "game/clock.h"
#include "game/game.h"
#include "game/outdoors.h"
#include "game/settings.h"
#include "geo/utm.h"
#include "patch/assets.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/json.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/landmarks.h"
#include "render/props.h"
#include "render/skinmat.h"
#include "render/tiles.h"
#include "render/vehiclestream.h"
#include "render/water.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_ASSERT(x) ((void)0)
#include "../../third_party/plutovg/source/plutovg-stb-image-write.h"
#pragma GCC diagnostic pop

using namespace fs;

namespace {

double nowMs() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/** 2026-06-15T00:00:00Z in ms since epoch (mid-June so 11.5 UTC gives bright daylight sun in Kassel). */
constexpr double QA_DAY_MS = 1781481600000.0;

struct BoatSpec {
  std::string glb;
  bool hasXZ = false;
  bool hasLatLon = false;
  double x = 0.0, z = 0.0;
  double lat = 0.0, lon = 0.0;
  double headingDeg = 0.0;  // compass heading: 0=N(-Z), 90=E(+X), 180=S(+Z), 270=W(-X)
  double speed = 6.0;       // m/s for wake & spray
  double depth = 1.8;       // m assumed water depth under hull
  double scale = 1.0;
  double yOffset = 0.0;     // vertical offset above live water surface
  double pitchDeg = 0.0;    // positive = bow up
  double rollDeg = 0.0;     // positive = starboard down
  bool wake = true;
  bool spray = true;
};

struct Shot {
  std::string id;
  std::string out;
  bool hasXZ = false;
  bool hasLatLon = false;
  double x = 0.0, z = 0.0;
  double lat = 0.0, lon = 0.0;
  bool hasEyeHeight = false;
  bool hasY = false;
  double eyeHeight = 2.4;
  double y = 0.0;
  double headingDeg = 0.0;
  double pitchDeg = -2.0;
  double vfovDeg = 65.0;
  int width = 1280;
  int height = 800;
  double hour = 11.5;
  bool hasWind = false;
  double windForce = 0.72;
  double windDirX = 0.72, windDirZ = -0.69;
  bool hasClarity = false;
  double clarity = 1.15;
  bool hasBoatsOverride = false;
  std::vector<BoatSpec> boats;
};

std::string lowerExt(const std::filesystem::path& p) {
  std::string ext = p.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext;
}

bool writeJpegTopDown(const std::string& path, int W, int H, const std::vector<uint8_t>& rgbaBottomUp, int quality) {
  std::vector<uint8_t> rgb(static_cast<size_t>(W) * static_cast<size_t>(H) * 3u);
  for (int y = 0; y < H; y++) {
    const uint8_t* src = rgbaBottomUp.data() + static_cast<size_t>(H - 1 - y) * static_cast<size_t>(W) * 4u;
    uint8_t* dst = rgb.data() + static_cast<size_t>(y) * static_cast<size_t>(W) * 3u;
    for (int x = 0; x < W; x++) {
      dst[x * 3 + 0] = src[x * 4 + 0];
      dst[x * 3 + 1] = src[x * 4 + 1];
      dst[x * 3 + 2] = src[x * 4 + 2];
    }
  }
  return stbi_write_jpg(path.c_str(), W, H, 3, rgb.data(), quality) != 0;
}

bool readWholeFile(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return !out.empty();
}

bool readFileBytes(const std::string& path, Bytes& out) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return false;
  const std::streamsize sz = f.tellg();
  if (sz <= 0) return false;
  f.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

void parseBoatsArray(const Json& arr, std::vector<BoatSpec>& out) {
  out.clear();
  if (!arr.isArray()) return;
  for (const Json& item : arr.array) {
    if (!item.isObject()) continue;
    BoatSpec b;
    b.glb = item.at("glb").isString() ? item.at("glb").str : "";
    if (b.glb.empty()) continue;
    if (item.has("x") && item.at("x").isNumber() && item.has("z") && item.at("z").isNumber()) {
      b.hasXZ = true;
      b.x = item.at("x").number;
      b.z = item.at("z").number;
    }
    if (item.has("lat") && item.at("lat").isNumber() && item.has("lon") && item.at("lon").isNumber()) {
      b.hasLatLon = true;
      b.lat = item.at("lat").number;
      b.lon = item.at("lon").number;
    }
    if (!b.hasXZ && !b.hasLatLon) continue;
    if (b.hasLatLon) {
      const auto xz = latLonToWorld(b.lat, b.lon);
      b.x = xz.first;
      b.z = xz.second;
    } else {
      const auto ll = worldToLatLon(b.x, b.z);
      b.lat = ll.first;
      b.lon = ll.second;
    }
    if (item.has("headingDeg") && item.at("headingDeg").isNumber()) b.headingDeg = item.at("headingDeg").number;
    if (item.has("speed") && item.at("speed").isNumber()) b.speed = item.at("speed").number;
    if (item.has("depth") && item.at("depth").isNumber()) b.depth = item.at("depth").number;
    if (item.has("scale") && item.at("scale").isNumber()) b.scale = item.at("scale").number;
    if (item.has("yOffset") && item.at("yOffset").isNumber()) b.yOffset = item.at("yOffset").number;
    if (item.has("pitchDeg") && item.at("pitchDeg").isNumber()) b.pitchDeg = item.at("pitchDeg").number;
    if (item.has("rollDeg") && item.at("rollDeg").isNumber()) b.rollDeg = item.at("rollDeg").number;
    if (item.has("wake") && item.at("wake").isBool()) b.wake = item.at("wake").boolean;
    if (item.has("spray") && item.at("spray").isBool()) b.spray = item.at("spray").boolean;
    out.push_back(std::move(b));
  }
}

bool parseCameras(const std::string& path, std::vector<Shot>& shots, std::vector<BoatSpec>& defaultBoats, std::string& err) {
  std::string text;
  if (!readWholeFile(path, text)) {
    err = "cannot read cameras JSON: " + path;
    return false;
  }
  Json root;
  if (!Json::parse(text, root)) {
    err = "invalid JSON in " + path;
    return false;
  }
  defaultBoats.clear();
  if (root.isObject() && root.at("boats").isArray()) {
    parseBoatsArray(root.at("boats"), defaultBoats);
  }
  const Json* arr = nullptr;
  if (root.isArray()) arr = &root;
  else if (root.isObject() && root.at("cameras").isArray()) arr = &root.at("cameras");
  if (!arr) {
    err = "cameras JSON must be an array or an object with a 'cameras' array";
    return false;
  }
  shots.clear();
  shots.reserve(arr->array.size());
  for (size_t i = 0; i < arr->array.size(); i++) {
    const Json& item = arr->array[i];
    if (!item.isObject()) continue;
    Shot s;
    s.id = (item.at("id").isString() && !item.at("id").str.empty()) ? item.at("id").str : ("shot_" + std::to_string(i));
    s.out = item.at("out").isString() ? item.at("out").str : (s.id + ".png");
    if (item.has("x") && item.at("x").isNumber() && item.has("z") && item.at("z").isNumber()) {
      s.hasXZ = true;
      s.x = item.at("x").number;
      s.z = item.at("z").number;
    }
    if (item.has("lat") && item.at("lat").isNumber() && item.has("lon") && item.at("lon").isNumber()) {
      s.hasLatLon = true;
      s.lat = item.at("lat").number;
      s.lon = item.at("lon").number;
    }
    if (!s.hasXZ && !s.hasLatLon) {
      std::fprintf(stderr, "kassel_qa_snapshot: shot '%s' has neither (x,z) nor (lat,lon); skipping\n", s.id.c_str());
      continue;
    }
    if (s.hasLatLon) {
      const std::pair<double, double> xz = latLonToWorld(s.lat, s.lon);
      s.x = xz.first;
      s.z = xz.second;
    } else {
      const std::pair<double, double> ll = worldToLatLon(s.x, s.z);
      s.lat = ll.first;
      s.lon = ll.second;
    }
    if (item.has("eyeHeight") && item.at("eyeHeight").isNumber()) {
      s.hasEyeHeight = true;
      s.eyeHeight = item.at("eyeHeight").number;
    }
    if (item.has("y") && item.at("y").isNumber()) {
      s.hasY = true;
      s.y = item.at("y").number;
    }
    if (item.has("headingDeg") && item.at("headingDeg").isNumber()) s.headingDeg = item.at("headingDeg").number;
    if (item.has("pitchDeg") && item.at("pitchDeg").isNumber()) s.pitchDeg = item.at("pitchDeg").number;
    if (item.has("vfovDeg") && item.at("vfovDeg").isNumber()) s.vfovDeg = item.at("vfovDeg").number;
    else if (item.has("fov") && item.at("fov").isNumber()) s.vfovDeg = item.at("fov").number;
    if (item.has("width") && item.at("width").isNumber()) s.width = static_cast<int>(std::lround(item.at("width").number));
    if (item.has("height") && item.at("height").isNumber()) s.height = static_cast<int>(std::lround(item.at("height").number));
    if (item.has("hour") && item.at("hour").isNumber()) s.hour = item.at("hour").number;
    if (item.has("windForce") && item.at("windForce").isNumber()) {
      s.hasWind = true;
      s.windForce = item.at("windForce").number;
    }
    if (item.has("windDirX") && item.at("windDirX").isNumber() && item.has("windDirZ") && item.at("windDirZ").isNumber()) {
      s.hasWind = true;
      s.windDirX = item.at("windDirX").number;
      s.windDirZ = item.at("windDirZ").number;
    }
    if (item.has("clarity") && item.at("clarity").isNumber()) {
      s.hasClarity = true;
      s.clarity = item.at("clarity").number;
    }
    if (item.has("boats") && item.at("boats").isArray()) {
      s.hasBoatsOverride = true;
      parseBoatsArray(item.at("boats"), s.boats);
    }
    s.width = std::clamp(s.width, 160, 3840);
    s.height = std::clamp(s.height, 90, 2160);
    shots.push_back(std::move(s));
  }
  if (shots.empty()) {
    err = "no valid camera shots in " + path;
    return false;
  }
  return true;
}

/**
 * Synchronously preload all 17 cached Poly Haven World CC0 PBR textures (diffuse + OpenGL normal)
 * and the 4 bundled CC0 models (ph_tree_broadleaf, ph_tree_conifer, ph_shrub, street_lamp_modern_de)
 * into `patch::Assets` with zero coroutines, zero timers, and zero network calls (~50 ms total).
 */
void preloadLocalPolyHavenWorld(const std::string& cacheDir, const std::string& webDir, const std::string& assetsDir,
                                bool wantNormals, size_t& outTexLoaded, size_t& outModelsLoaded) {
  outTexLoaded = 0;
  outModelsLoaded = 0;
  if (!cacheDir.empty() && std::filesystem::exists(cacheDir)) {
    struct Entry {
      std::string slug;
      std::string name;
      std::string authors;
      double metres = 2.0;
      bool wantsNor = false;
    };
    std::vector<Entry> entries;
    const ed::LookData& table = ed::lookTable();
    for (const ed::LookTexture& t : table.textures) {
      entries.push_back({t.slug, t.name, t.authors, t.metres, table.wantsNormal(t.slug)});
    }
    for (const ed::PhWorldTexture& t : ed::phWorldExtraTextures()) {
      entries.push_back({t.slug, t.name, t.authors, t.metres, true});
    }
    for (const Entry& e : entries) {
      if (!ed::lookAsset(e.slug).empty()) {
        outTexLoaded++;
        continue;
      }
      const std::string diffPath = cacheDir + "/" + e.slug + "_diff_1k.jpg";
      Bytes diffBytes;
      if (!readFileBytes(diffPath, diffBytes)) continue;
      int w = 0, h = 0;
      if (!gltf::imageSize(diffBytes, w, h)) continue;

      patch::AssetMeta diffMeta;
      diffMeta.kind = "texture";
      diffMeta.name = e.name;
      diffMeta.mime = gltf::imageMime(diffBytes);
      if (diffMeta.mime.empty()) diffMeta.mime = "image/jpeg";
      diffMeta.w = w;
      diffMeta.h = h;
      diffMeta.from = "polyhaven:" + e.slug;
      diffMeta.role.clear();
      diffMeta.tile = e.metres;
      diffMeta.licence.spdx = "CC0-1.0";
      diffMeta.licence.author = e.authors;
      diffMeta.licence.source = "https://polyhaven.com/a/" + e.slug;

      if (wantNormals && e.wantsNor) {
        const std::string norPath = cacheDir + "/" + e.slug + "_nor_gl_1k.jpg";
        Bytes norBytes;
        int nw = 0, nh = 0;
        if (readFileBytes(norPath, norBytes) && gltf::imageSize(norBytes, nw, nh)) {
          patch::AssetMeta norMeta;
          norMeta.kind = "texture";
          norMeta.name = e.name + " (normal)";
          norMeta.mime = gltf::imageMime(norBytes);
          if (norMeta.mime.empty()) norMeta.mime = "image/jpeg";
          norMeta.w = nw;
          norMeta.h = nh;
          norMeta.from = "polyhaven:" + e.slug;
          norMeta.role = "nor";
          norMeta.tile = e.metres;
          norMeta.licence = diffMeta.licence;
          if (const std::optional<patch::AssetMeta> keptNor = patch::Assets::get().keep(norMeta, std::move(norBytes), false)) {
            diffMeta.nor = keptNor->id;
          }
        }
      }
      if (patch::Assets::get().keep(diffMeta, std::move(diffBytes), false)) {
        outTexLoaded++;
      }
    }
  }

  // Synchronously preload bundled LOD0 Poly Haven trees/shrub & modern German LED street lamp.
  struct BundledModel {
    const char* gameId;
    const char* file;
    const char* displayName;
    const char* authors;
  };
  const BundledModel models[] = {
      {"ph_tree_broadleaf", "ph_tree_broadleaf_lod0.glb", "Tree Small 02", "Rico Cilliers"},
      {"ph_tree_conifer", "ph_tree_conifer_lod0.glb", "Fir Sapling Medium", "Rob Tuytel, Rico Cilliers"},
      {"ph_shrub", "ph_shrub_lod0.glb", "Tree Small 02 (crown as shrub)", "Rico Cilliers"},
      {"street_lamp_modern_de", "street_lamp_modern_de.glb", "Modern German LED Street Lamp", "DriveSim CC0 Assets"},
  };
  std::vector<std::string> searchDirs;
  if (!webDir.empty()) searchDirs.push_back(webDir + "/game_assets");
  if (!assetsDir.empty()) searchDirs.push_back(assetsDir);
  for (const BundledModel& bm : models) {
    if (!ed::phWorldGameAsset(bm.gameId).empty()) {
      outModelsLoaded++;
      continue;
    }
    Bytes glb;
    for (const std::string& d : searchDirs) {
      if (readFileBytes(d + "/" + bm.file, glb) && gltf::isGlb(glb)) break;
      glb.clear();
    }
    if (glb.empty()) continue;
    ed::Imported im = ed::importModel(std::string(bm.gameId) + ".glb", std::move(glb), false);
    if (!im.ok() || im.bytes.empty()) continue;
    im.meta.name = bm.displayName;
    im.meta.from = std::string("game_assets:") + bm.gameId;
    im.meta.licence.spdx = "CC0-1.0";
    im.meta.licence.author = bm.authors;
    im.meta.licence.source = std::string("game_assets:") + bm.gameId;
    if (patch::Assets::get().keep(im.meta, std::move(im.bytes), false)) {
      outModelsLoaded++;
    }
  }
}

std::shared_ptr<gltf::Model> parseBoatGlb(const std::string& glbPath) {
  Bytes bytes;
  if (!readFileBytes(glbPath, bytes) || !gltf::isGlb(bytes)) {
    std::fprintf(stderr, "kassel_qa_snapshot: failed to read boat GLB: %s\n", glbPath.c_str());
    return nullptr;
  }
  auto model = std::make_shared<gltf::Model>();
  std::string why;
  if (!gltf::parseGlb(bytes, *model, &why)) {
    std::fprintf(stderr, "kassel_qa_snapshot: failed to parse boat GLB %s: %s\n", glbPath.c_str(), why.c_str());
    return nullptr;
  }
  return model;
}

/** Build a scene-graph Object3D from a parsed glTF boat model using full DriveSim skinmat PBR materials. */
ObjectPtr buildBoatInstance(const std::shared_ptr<gltf::Model>& model, const std::string& glbPath) {
  if (!model) return nullptr;
  const auto maps = std::make_shared<std::vector<TexturePtr>>(model->images.size());
  const std::shared_ptr<const gltf::Model> kept = model;
  ObjectPtr obj = gltf::buildObject(*model, [maps, kept](const MaterialParams& plain, const gltf::Material& of) -> MaterialPtr {
    if (of.alphaMode == "BLEND") return nullptr;  // Translucent tinted glass uses standard alpha-blended material cleanly.
    const int normal = of.normalTex, rough = of.roughTex;
    const bool occlusion = of.occlusionTex >= 0 && of.occlusionTex == of.roughTex;
    const double roughness = std::clamp(of.roughness, 0.05, 0.99);
    const double metallic = std::clamp(of.metallic, 0.0, 1.0);
    return skinmat::make(plain, [maps, kept, normal, rough, occlusion, roughness, metallic] {
      const auto texture = [&](int i) -> TexturePtr {
        if (i < 0 || static_cast<size_t>(i) >= kept->images.size()) return nullptr;
        if (!(*maps)[static_cast<size_t>(i)]) (*maps)[static_cast<size_t>(i)] = gltf::mapTexture(kept->images[static_cast<size_t>(i)]);
        return (*maps)[static_cast<size_t>(i)];
      };
      skinmat::Maps out;
      out.normal = texture(normal);
      out.arm = texture(rough);
      out.occlusion = occlusion;
      out.gltf = true;
      out.roughness = roughness;
      out.metallic = metallic;
      out.allowNoMap = true;
      return out;
    });
  });
  if (obj) {
    obj->name = "sierra_boat:" + std::filesystem::path(glbPath).filename().string();
  }
  return obj;
}

std::string findWebDir(const char* argv0, const std::string& explicitDir) {
  if (!explicitDir.empty() && std::filesystem::exists(explicitDir + "/game_assets")) return explicitDir;
  std::vector<std::filesystem::path> candidates;
  if (argv0 && *argv0) {
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::weakly_canonical(argv0, ec);
    if (!ec && exe.has_parent_path()) {
      candidates.push_back(exe.parent_path().parent_path() / "web");
      candidates.push_back(exe.parent_path() / "web");
    }
  }
  candidates.push_back("/home/user/Projects/drivesim/driving-simulator.cpp/web");
  candidates.push_back("web");
  for (const auto& c : candidates) {
    if (std::filesystem::exists(c / "game_assets" / "ph_tree_broadleaf_lod0.glb")) {
      return c.string();
    }
  }
  return "";
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::string camerasPath;
  std::string mapDir = "/home/user/.cache/drivesim-map";
  std::string assetsDir = "/home/user/Projects/drivesim/driving-simulator.blend/docs/game_assets";
  std::string webDir;
  std::string phCacheDir = "/dev/shm/antigravity-ramdisk-1000/cache/drivesim_ph_world";
  std::string summaryPath;
  std::string quality = "high";
  double viewRadius = 1200.0;
  bool usePolyHaven = true;

  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--cameras") camerasPath = next();
    else if (a == "--map-dir") mapDir = next();
    else if (a == "--assets-dir") assetsDir = next();
    else if (a == "--web-dir") webDir = next();
    else if (a == "--ph-cache-dir") phCacheDir = next();
    else if (a == "--no-polyhaven") usePolyHaven = false;
    else if (a == "--view-radius") viewRadius = std::atof(next().c_str());
    else if (a == "--quality") quality = next();
    else if (a == "--summary") summaryPath = next();
    else if (a == "--help" || a == "-h") {
      std::printf(
          "usage: kassel_qa_snapshot --cameras <cameras.json> [--map-dir DIR] [--assets-dir DIR]\n"
          "                          [--web-dir DIR] [--ph-cache-dir DIR] [--no-polyhaven]\n"
          "                          [--view-radius M] [--quality high|ultra|nomercy] [--summary summary.json]\n");
      return 0;
    } else {
      std::fprintf(stderr, "kassel_qa_snapshot: unknown argument '%s'\n", a.c_str());
      return 2;
    }
  }
  if (camerasPath.empty()) {
    std::fprintf(stderr, "kassel_qa_snapshot: --cameras <cameras.json> is required\n");
    return 2;
  }
  if (!mapDir.empty() && mapDir.back() != '/') mapDir += '/';
  if (!assetsDir.empty() && assetsDir.back() != '/') assetsDir += '/';
  viewRadius = std::clamp(viewRadius, 300.0, 1800.0);

  std::vector<Shot> shots;
  std::vector<BoatSpec> defaultBoats;
  std::string parseErr;
  if (!parseCameras(camerasPath, shots, defaultBoats, parseErr)) {
    std::fprintf(stderr, "kassel_qa_snapshot: %s\n", parseErr.c_str());
    return 1;
  }

  // Locate bundled web/ directory (ph_tree_*_lod0.glb, window_atlas_de.jpg, polyhaven-look.json).
  webDir = findWebDir(argc > 0 ? argv[0] : nullptr, webDir);
  if (!webDir.empty()) {
    while (webDir.size() > 1 && webDir.back() == '/') webDir.pop_back();
    setenv("FS_EXPERIMENTAL_ASSETS", (webDir + "/game_assets").c_str(), 1);
  }

  // Find map metadata file: prefer <mapDir>/regions/he/map.json, else <mapDir>/map.json.
  std::string regionMapDir = mapDir;
  if (std::filesystem::exists(mapDir + "regions/he/map.json")) {
    regionMapDir = mapDir + "regions/he/";
  } else if (!std::filesystem::exists(mapDir + "map.json")) {
    std::fprintf(stderr, "kassel_qa_snapshot: no map.json found under %s (or regions/he/map.json)\n", mapDir.c_str());
    return 1;
  }
  if (regionMapDir.back() != '/') regionMapDir += '/';

  // Mount map files under http://localhost/map/ so Game boots the site map directly from disk,
  // and mount map/tiles/ to <mapDir>/tiles/ (longest-prefix match wins).
  plat::native::useNetwork(false);
  plat::native::mount(plat::locationBase() + "map/", regionMapDir);
  plat::native::mount(plat::locationBase() + "map/tiles/", mapDir + "tiles/");
  plat::native::mount(plat::locationBase() + "game_assets/", assetsDir);
  if (!webDir.empty()) {
    if (std::filesystem::exists(webDir + "/assets/")) {
      plat::native::mount(plat::locationBase() + "assets/", webDir + "/assets/");
    }
    if (std::filesystem::exists(webDir + "/data/")) {
      plat::native::mount(plat::locationBase() + "data/", webDir + "/data/");
    }
  }
  if (std::filesystem::exists(assetsDir + "signs/")) {
    plat::native::mount(plat::locationBase() + "signs/", assetsDir + "signs/");
  }

  // Set VehicleStream local dir (also used by LandmarkRenderer local search).
  VehicleStream::get().setLocalDir(assetsDir);

  // Pick an in-bounds boot shot so east-edge camera lists (x > 10950) never stall boot at state=placing.
  const Shot* bootShot = &shots.front();
  for (const Shot& cand : shots) {
    if (cand.x <= 10950.0 && cand.x >= -15000.0) {
      bootShot = &cand;
      break;
    }
  }
  const int bootW = shots.front().width;
  const int bootH = shots.front().height;
  plat::native::setViewport(bootW, bootH, 1);
  plat::native::setLanguages({"de"});
  if (!plat::gl::createContext("kassel_qa_snapshot", bootW, bootH)) {
    std::fprintf(stderr, "kassel_qa_snapshot: no OpenGL ES / EGL context\n");
    return 1;
  }
  const std::string driver = plat::gl::rendererName();
  std::printf("[kassel_qa_snapshot] driver: %s  webDir: %s\n", driver.c_str(), webDir.empty() ? "(none)" : webDir.c_str());

  // Deterministic manual clock so map chunk retries and world simulation advance without wall sleeps.
  plat::native::manualClock(true, QA_DAY_MS + 11.5 * 3600000.0);

  Game game(dom::el("canvas"), dom::el("div"));
  char query[256];
  std::snprintf(query, sizeof query, "?start=free&vehicle=car&quality=low&traffic=0&region=local&at=%.3f,%.3f,0", bootShot->x, bootShot->z);
  const double tBoot0 = nowMs();
  plat::native::wait(game.boot(URLSearchParams(query)));
  game.looping = false;
  double now = plat::nowMs();

  const auto step = [&](double dtMs) {
    plat::native::pump();
    plat::native::advance(dtMs);
    now += dtMs;
    game.frame(now);
  };

  // Boot places the vehicle; missing 4 km road-network chunks fail locally and give up after 4 retries
  // (we advance the manual clock quickly), after which `tryPlace()` finishes and state becomes "drive".
  for (int i = 0; i < 20000 && game.state != "drive"; i++) step(1000.0 / 30.0);
  if (game.state != "drive") {
    std::fprintf(stderr, "kassel_qa_snapshot: game did not reach drive state (state=%s)\n", game.state.c_str());
    return 1;
  }
  std::printf("[kassel_qa_snapshot] boot -> drive in %.0f ms (state=%s)\n", nowMs() - tBoot0, game.state.c_str());

  // Configure full DriveSim 3.0.0 quality preset, Poly Haven World PBR + LOD0 branched trees,
  // clear summer weather, exact pixel ratio, and requested view radius.
  game.settings.quality = quality;
  if (const Graphics* gx = GRAPHICS_PRESETS.find(quality)) {
    game.settings.graphics = *gx;
  } else {
    game.settings.graphics = GRAPHICS_PRESETS.high;
    game.settings.quality = "high";
  }
  game.settings.graphics.viewDistance = viewRadius;
  game.settings.experimentalModels = true;
  game.settings.experimentalModelsSet = true;
  game.settings.polyhavenWorld = usePolyHaven;
  game.settings.polyhavenWorldSet = true;
  game.settings.polyhavenRadius = (game.settings.quality == "ultra" || game.settings.quality == "nomercy") ? 130.0 : 90.0;
  game.settings.drivetrainView = "never";
  game.settings.weather = "off";
  game.settings.season = "summer";
  game.settings.daylight = "clock";
  game.settings.mirrors = "off";
  game.settings.traffic = 0.0;
  game.settings.pixelCap = 1.0;
  game.settings.render3d = 1.0;
  skinmat::setPhone(false);
  skinmat::setDetailed(true);
  game.applySettings();
  game.app.tiles->maxConcurrent = 12;

  // Synchronously preload cached local Poly Haven World CC0 PBR textures + bundled LOD0 trees & street lamps offline.
  if (usePolyHaven) {
    const double tPh0 = nowMs();
    ed::setLookOn(true);
    size_t preloadedTex = 0, preloadedModels = 0;
    preloadLocalPolyHavenWorld(phCacheDir, webDir, assetsDir, true, preloadedTex, preloadedModels);
    // Let window atlas + Poly Haven look & 3D trees bind and decode asynchronously across a few steps.
    for (int i = 0; i < 3; i++) step(1000.0 / 30.0);
    const ed::PhWorldStatus phSt = ed::phWorldStatus();
    std::printf("[kassel_qa_snapshot] phworld: localTex=%zu localModels=%zu status=%zu/%zu models=%zu/%zu in %.0f ms\n",
                preloadedTex, preloadedModels, phSt.texturesHave, phSt.texturesTotal, phSt.modelsHave, phSt.modelsTotal, nowMs() - tPh0);
  }

  // Ensure landmarks manifest is loaded from --assets-dir and allow many active PBR landmarks.
  if (std::filesystem::exists(assetsDir + "landmarks.json")) {
    std::string manifestText;
    if (readWholeFile(assetsDir + "landmarks.json", manifestText) && game.landmarks) {
      game.landmarks->setManifestJson(manifestText, plat::locationBase() + "game_assets/");
      game.landmarks->setMaxActive(256);
      game.landmarks->setMaxMemoryBytes(1024ull * 1024ull * 1024ull);
      game.landmarks->setLayerVisible(true);
    }
  }
  std::printf("[kassel_qa_snapshot] config: quality=%s viewRadius=%.0f manifest=%s\n", game.settings.quality.c_str(), viewRadius,
              game.landmarks ? (game.landmarks->isManifestLoaded() ? "loaded" : "missing") : "none");

  // Optional showcase boat container & live bow-spray emitter (zero cost when no boats are configured).
  auto boatGroup = make<Group>();
  boatGroup->name = "sierra_boats_root";
  game.app.scene->add(boatGroup);
  std::unique_ptr<WaterSpray> boatSpray;
  std::unordered_map<std::string, std::shared_ptr<gltf::Model>> boatModelCache;

  Json summary = Json::makeObject();
  summary.set("driver", driver);
  summary.set("quality", game.settings.quality);
  summary.set("viewRadius", viewRadius);
  summary.set("mapDir", mapDir);
  summary.set("assetsDir", assetsDir);
  Json shotsJson = Json::makeArray();

  for (Shot& s : shots) {
    const int W = s.width;
    const int H = s.height;
    plat::native::setViewport(W, H, 1);
    game.app.resize();
    // Guarantee 1:1 pixel buffer matching requested W x H.
    if (game.app.renderer.bufferWidth() != W || game.app.renderer.bufferHeight() != H) {
      game.app.renderer.setPixelRatio(1.0);
      game.app.renderer.setSize(W, H);
    }
    game.app.camera->aspect = static_cast<double>(W) / static_cast<double>(H);
    game.app.camera->updateProjectionMatrix();

    // Daylight / hour for this shot (clear sky).
    game.settings.weather = "off";
    game.settings.daylight = "clock";
    gameClock.set(QA_DAY_MS + s.hour * 3600000.0);
    game.clockJumped();

    const bool absolute = s.hasY && !s.hasEyeHeight;
    const double h = absolute ? s.y : (s.hasEyeHeight ? s.eyeHeight : 2.4);

    const double tSettle0 = nowMs();
    // Initial camera placement triggers tile streaming + landmarks around (x, z).
    game.devView(s.x, h, s.z, s.headingDeg, s.pitchDeg, s.vfovDeg, absolute);

    int settledFrames = 0;
    for (int i = 0; i < 2400; i++) {
      step(1000.0 / 30.0);
      const double gy = game.app.tiles->heightAt(s.x, s.z);
      const bool fin = std::isfinite(gy);
      if (fin && game.app.tiles->settled()) {
        settledFrames++;
        // Wait several frames so masks, landmarks, and shadows settle around the final camera.
        if (settledFrames >= 6) break;
      } else {
        settledFrames = 0;
      }
      if (i > 300 && std::isfinite(gy) && game.app.tiles->settled()) break;
    }

    // Snap camera to live terrain ground + height (for eyeHeight relative shots) now that the tile is loaded.
    const double groundY = game.devView(s.x, h, s.z, s.headingDeg, s.pitchDeg, s.vfovDeg, absolute);

    // Let landmarks, Poly Haven trees, and shadows build for a few more frames.
    int prevLoaded = -1;
    for (int i = 0; i < 90; i++) {
      step(1000.0 / 30.0);
      const auto st = game.landmarks ? game.landmarks->stats() : LandmarkRenderer::Stats{};
      if (i >= 10 && st.inflightFetches == 0 && static_cast<int>(st.loadedBuildings) == prevLoaded) break;
      prevLoaded = static_cast<int>(st.loadedBuildings);
    }

    // Optional per-shot water weather/clarity tuning & live Sierra Water boat placement + Kelvin V-wake!
    const std::vector<BoatSpec>& activeBoats = s.hasBoatsOverride ? s.boats : defaultBoats;
    while (!boatGroup->children.empty()) boatGroup->remove(boatGroup->children.back());
    if (game.outdoors) {
      game.outdoors->water.clearWakes();
      if (s.hasWind || s.hasClarity) {
        game.outdoors->water.setEnvironment(s.hasWind ? s.windForce : 0.72, s.hasClarity ? s.clarity : 1.15,
                                            s.hasWind ? s.windDirX : 0.72, s.hasWind ? s.windDirZ : -0.69);
      }
    }
    if (!activeBoats.empty()) {
      constexpr double kDeg = 3.14159265358979323846 / 180.0;
      if (!boatSpray) {
        boatSpray = std::make_unique<WaterSpray>(256);
        game.app.scene->add(boatSpray->points);
      }
      boatSpray->clear();
      for (const BoatSpec& b : activeBoats) {
        auto it = boatModelCache.find(b.glb);
        if (it == boatModelCache.end()) {
          it = boatModelCache.emplace(b.glb, parseBoatGlb(b.glb)).first;
        }
        ObjectPtr inst = buildBoatInstance(it->second, b.glb);
        if (!inst) continue;
        // Resolve live water surface elevation right under the hull.
        double wy = 0.0;
        if (!game.app.tiles->waterSurfaceNear(b.x, b.z, 80.0, wy)) {
          wy = game.app.tiles->heightAt(b.x, b.z);
        }
        if (!std::isfinite(wy)) wy = std::isfinite(groundY) ? groundY : 0.0;
        const double hdgRad = b.headingDeg * kDeg;
        const double fwdX = std::sin(hdgRad);
        const double fwdZ = -std::cos(hdgRad);
        const double rightX = std::cos(hdgRad);
        const double rightZ = std::sin(hdgRad);

        auto holder = make<Group>();
        holder->position.set(b.x, wy + b.yOffset, b.z);
        holder->rotation.set(-b.pitchDeg * kDeg, 3.14159265358979323846 - hdgRad, b.rollDeg * kDeg, Euler::Order::YXZ);
        holder->scale.set(b.scale, b.scale, b.scale);
        holder->add(inst);
        boatGroup->add(holder);

        // Emit crisp Kelvin V-wake stamp right at hull center.
        if (b.wake && b.speed > 0.15 && game.outdoors) {
          game.outdoors->water.pushWake(b.x, b.z, fwdX, fwdZ, b.speed, b.depth);
        }
        // Emit subtle sunlit bow/chine spray droplets arching off both sides of the slicing bow.
        if (b.spray && b.speed > 2.0 && boatSpray) {
          for (int k = 0; k < 44; k++) {
            const double side = (k & 1) ? 1.0 : -1.0;
            const double u = static_cast<double>(k) / 44.0;
            const double along = 1.65 - 2.35 * u;  // bow shoulder to midship chine
            const double outM = 0.52 + 0.52 * u;
            const double lift = 0.05 + 0.34 * std::sin(u * 3.14159) + 0.10 * std::fmod(k * 0.618, 1.0);
            SprayParticle p;
            p.x = b.x + fwdX * along + rightX * (side * outM);
            p.y = wy + lift;
            p.z = b.z + fwdZ * along + rightZ * (side * outM);
            p.vx = rightX * (side * (1.2 + 0.8 * u)) - fwdX * (0.4 * b.speed);
            p.vy = 0.8 + 0.9 * u;
            p.vz = rightZ * (side * (1.2 + 0.8 * u)) - fwdZ * (0.4 * b.speed);
            p.size0 = 0.14 + 0.18 * std::fmod(k * 0.37, 1.0);
            p.size1 = p.size0 * 1.9;
            p.floor = wy;
            p.age = 0.05;
            p.life = 0.65;
            p.foam = (k % 3 == 0);
            boatSpray->emit(p);
          }
        }
      }
      if (boatSpray) {
        const Vector3 sunDir = std::get<Vector3>(game.app.sky.uSunDir->value);
        boatSpray->light = std::clamp(0.42 + 0.65 * std::max(0.0, sunDir.y), 0.35, 1.0);
        boatSpray->update(0.02);
      }
      // Step several frames so boat GLB textures finish async decode & planar reflections capture the boat!
      for (int i = 0; i < 4; i++) {
        step(1000.0 / 30.0);
        if (s.hasWind || s.hasClarity) {
          if (game.outdoors) {
            game.outdoors->water.setEnvironment(s.hasWind ? s.windForce : 0.72, s.hasClarity ? s.clarity : 1.15,
                                                s.hasWind ? s.windDirX : 0.72, s.hasWind ? s.windDirZ : -0.69);
          }
        }
      }
    }
    const double settleMs = nowMs() - tSettle0;

    // Timed final frame (includes scene update + full render, forced GPU/llvmpipe completion).
    const double tRender0 = nowMs();
    plat::native::pump();
    plat::native::advance(1000.0 / 30.0);
    now += 1000.0 / 30.0;
    if (game.outdoors && (s.hasWind || s.hasClarity)) {
      game.outdoors->water.setEnvironment(s.hasWind ? s.windForce : 0.72, s.hasClarity ? s.clarity : 1.15,
                                          s.hasWind ? s.windDirX : 0.72, s.hasWind ? s.windDirZ : -0.69);
    }
    game.frame(now);
    {
      uint8_t px[4];
      game.app.renderer.readPixels(0, 0, 1, 1, px);
    }
    const double renderMs = nowMs() - tRender0;

    // Write output image.
    const std::filesystem::path outPath(s.out);
    if (outPath.has_parent_path()) {
      std::error_code ec;
      std::filesystem::create_directories(outPath.parent_path(), ec);
    }
    const std::string ext = lowerExt(outPath);
    const bool isJpeg = (ext == ".jpg" || ext == ".jpeg");
    bool written = false;
    const int trueW = game.app.renderer.bufferWidth();
    const int trueH = game.app.renderer.bufferHeight();
    if (isJpeg) {
      std::vector<uint8_t> rgba(static_cast<size_t>(trueW) * static_cast<size_t>(trueH) * 4u);
      game.app.renderer.readPixels(0, 0, trueW, trueH, rgba.data());
      written = writeJpegTopDown(s.out, trueW, trueH, rgba, 92);
    } else {
      written = plat::gl::savePng(s.out, trueW, trueH);
      if (!written) {
        std::vector<uint8_t> rgba(static_cast<size_t>(trueW) * static_cast<size_t>(trueH) * 4u);
        game.app.renderer.readPixels(0, 0, trueW, trueH, rgba.data());
        written = writeJpegTopDown(s.out, trueW, trueH, rgba, 95);
      }
    }

    const Renderer::Info& info = game.app.renderer.info;
    const LandmarkRenderer::Stats lst = game.landmarks ? game.landmarks->stats() : LandmarkRenderer::Stats{};
    const size_t tilesLoaded = game.app.tiles ? game.app.tiles->tiles.size() : 0;
    const size_t phTrees = game.props ? game.props->treeModels.stats().trees : 0;
    std::printf("[kassel_qa_snapshot] %-20s (%.1f, %.1f) groundY=%.2f camY=%.2f hdg=%.1f pitch=%.1f vfov=%.1f %dx%d  tiles=%zu lm=%zu/%zu phTrees=%zu tris=%d calls=%d  settle=%.0fms render=%.0fms -> %s (%s)\n",
                s.id.c_str(), s.x, s.z, std::isfinite(groundY) ? groundY : 0.0, game.free.pos.y, s.headingDeg, s.pitchDeg, s.vfovDeg, W, H,
                tilesLoaded, lst.visibleBuildings, lst.loadedBuildings, phTrees, info.frameTriangles(), info.frameCalls(), settleMs, renderMs, s.out.c_str(),
                written ? "ok" : "FAILED");

    Json sj = Json::makeObject();
    sj.set("id", s.id);
    sj.set("out", s.out);
    sj.set("x", s.x);
    sj.set("z", s.z);
    sj.set("lat", s.lat);
    sj.set("lon", s.lon);
    sj.set("groundY", std::isfinite(groundY) ? groundY : 0.0);
    sj.set("eyeHeight", h);
    sj.set("absoluteY", absolute);
    sj.set("cameraY", game.free.pos.y);
    sj.set("headingDeg", s.headingDeg);
    sj.set("pitchDeg", s.pitchDeg);
    sj.set("vfovDeg", s.vfovDeg);
    sj.set("width", W);
    sj.set("height", H);
    sj.set("hour", s.hour);
    sj.set("tilesLoaded", static_cast<double>(tilesLoaded));
    sj.set("manifestBuildings", static_cast<double>(lst.manifestBuildings));
    sj.set("landmarksLoaded", static_cast<double>(lst.loadedBuildings));
    sj.set("landmarksVisible", static_cast<double>(lst.visibleBuildings));
    sj.set("triangles", static_cast<double>(info.frameTriangles()));
    sj.set("drawCalls", static_cast<double>(info.frameCalls()));
    sj.set("settleMs", settleMs);
    sj.set("renderMs", renderMs);
    sj.set("waterReflectionReady", game.waterReflectionReady());
    sj.set("waterReflectionPasses", static_cast<double>(game.waterReflectionPasses()));
    sj.set("ok", written);
    shotsJson.push(std::move(sj));
  }

  summary.set("shots", std::move(shotsJson));
  if (!summaryPath.empty()) {
    const std::filesystem::path sp(summaryPath);
    if (sp.has_parent_path()) {
      std::error_code ec;
      std::filesystem::create_directories(sp.parent_path(), ec);
    }
    std::ofstream f(summaryPath, std::ios::binary);
    if (f) {
      const std::string txt = summary.stringify();
      f.write(txt.data(), static_cast<std::streamsize>(txt.size()));
      std::printf("[kassel_qa_snapshot] summary written: %s\n", summaryPath.c_str());
    } else {
      std::fprintf(stderr, "kassel_qa_snapshot: cannot write summary %s\n", summaryPath.c_str());
    }
  }
  return 0;
}
