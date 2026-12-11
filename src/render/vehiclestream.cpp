// SPDX-License-Identifier: AGPL-3.0-only
#include "render/vehiclestream.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>

#include "platform/plat.h"
#include "render/skinmat.h"

namespace fs {

namespace {

std::string toLower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool singleLodModel(std::string_view id) {
  return id.rfind("cutaway_", 0) == 0 || id == "umbrella_3d";
}

#ifndef __EMSCRIPTEN__
bool readFileBytes(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) return false;
  const std::streamsize sz = in.tellg();
  if (sz <= 0 || sz > 64 * 1024 * 1024) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}
#endif

gltf::MaterialMaker makeVehicleMaterialMaker(const std::shared_ptr<const gltf::HierarchyModel>& kept) {
  const auto maps = std::make_shared<std::vector<TexturePtr>>(kept->images.size());
  return [maps, kept](const MaterialParams& plain, const gltf::Material& of) -> MaterialPtr {
    // Keep translucent glass and pure emissive lamps on standard shaded materials so alpha/emissive stay crisp.
    const bool isGlass = of.alphaMode == "BLEND";
    const bool hasEmissive = of.emissive[0] > 0.25 || of.emissive[1] > 0.25 || of.emissive[2] > 0.25 || of.emissiveTex >= 0;
    const bool wantPbr = !isGlass && !hasEmissive && (of.normalTex >= 0 || of.roughTex >= 0 || of.roughness < 0.92 || of.metallic > 0.05);
    if (!wantPbr) return nullptr;

    const int normal = of.normalTex;
    const int rough = of.roughTex;
    const bool occlusion = of.occlusionTex >= 0 && of.occlusionTex == of.roughTex;
    const double roughness = std::clamp(of.roughness, 0.04, 1.0);
    // Blender glTF 2.0 exports metallicFactor=0 explicitly for non-metals and omits it only for metallic=1.0 (chrome/mirrors/alloys).
    const double metallic = std::clamp(of.metallic, 0.0, 1.0);

    MaterialPtr m = skinmat::make(plain, [maps, kept, normal, rough, occlusion, roughness, metallic] {
      const auto tex = [&](int i) -> TexturePtr {
        if (i < 0 || static_cast<size_t>(i) >= kept->images.size()) return nullptr;
        if (!(*maps)[static_cast<size_t>(i)]) (*maps)[static_cast<size_t>(i)] = gltf::mapTexture(kept->images[static_cast<size_t>(i)]);
        return (*maps)[static_cast<size_t>(i)];
      };
      skinmat::Maps out;
      out.normal = tex(normal);
      out.arm = tex(rough);
      out.occlusion = occlusion;
      out.gltf = true;
      out.roughness = roughness;
      out.metallic = metallic;
      out.allowNoMap = true;
      return out;
    });
    if (m && m->name.empty()) m->name = of.name;
    return m;
  };
}

}  // namespace

VehicleStream& VehicleStream::get() {
  static auto* s = new VehicleStream();
  return *s;
}

VehicleStream::VehicleStream() : baseUrl_("https://drivesim-org.github.io/driving-simulator.blend/game_assets") {
#ifndef __EMSCRIPTEN__
  if (const char* url = std::getenv("FS_MODELS_URL"); url && *url) baseUrl_ = url;
  if (const char* dir = std::getenv("FS_MODELS_DIR"); dir && *dir) localDir_ = dir;
#endif
}

void VehicleStream::setBaseUrl(std::string url) {
  while (!url.empty() && url.back() == '/') url.pop_back();
  baseUrl_ = std::move(url);
}

void VehicleStream::setLocalDir(std::string dir) {
  while (!dir.empty() && dir.back() == '/') dir.pop_back();
  localDir_ = std::move(dir);
}

void VehicleStream::clear() {
  cache_.clear();
  loading_.clear();
  failed_.clear();
  queue_.clear();
  version_++;
}

std::string VehicleStream::fileNameFor(const std::string& id, ModelLod lod) const {
  if (singleLodModel(id)) return id + ".glb";
  const int n = static_cast<int>(lod);
  return id + "_lod" + std::to_string(n) + ".glb";
}

bool VehicleStream::failed(const std::string& id, ModelLod lod) const {
  const ModelLod eff = singleLodModel(id) ? ModelLod::Full : lod;
  return failed_.count(Key{id, static_cast<int>(eff)}) > 0;
}

bool VehicleStream::parseAndStore(const std::string& id, ModelLod lod, const Bytes& bytes, std::string* why) {
  auto model = std::make_shared<gltf::HierarchyModel>();
  if (!gltf::parseGlbHierarchy(bytes, *model, why)) return false;
  auto tpl = std::make_unique<LoadedTemplate>();
  tpl->id = id;
  tpl->lod = lod;
  tpl->box = model->box;
  tpl->triangles = model->triangles;
  tpl->built = gltf::buildHierarchy(*model, makeVehicleMaterialMaker(model));
  if (!tpl->built.root) {
    if (why) *why = "hierarchy root missing";
    return false;
  }
  const Key k{id, static_cast<int>(lod)};
  cache_[k] = std::move(tpl);
  failed_.erase(k);
  version_++;
  return true;
}

bool VehicleStream::registerBytes(const std::string& id, ModelLod lod, const Bytes& glb, std::string* why) {
  const ModelLod eff = singleLodModel(id) ? ModelLod::Full : lod;
  return parseAndStore(id, eff, glb, why);
}

bool VehicleStream::tryLoadLocalSync(const std::string& id, ModelLod lod) {
#ifdef __EMSCRIPTEN__
  (void)id;
  (void)lod;
  return false;
#else
  std::vector<std::string> dirs;
  if (!localDir_.empty()) {
    dirs.push_back(localDir_);
  } else {
    if (const char* env = std::getenv("FS_EXPERIMENTAL_ASSETS"); env && *env) dirs.push_back(env);
    dirs.push_back("game_assets");
    dirs.push_back("../driving-simulator.blend/docs/game_assets");
    dirs.push_back("../driving-simulator.blend/game_assets");
    if (const char* home = std::getenv("HOME"); home && *home) {
      dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/docs/game_assets");
      dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/game_assets");
    }
  }
  const std::string primary = fileNameFor(id, lod);
  const std::string fallback = id + ".glb";
  Bytes bytes;
  for (const std::string& d : dirs) {
    if (readFileBytes(d + "/" + primary, bytes)) {
      std::string why;
      if (parseAndStore(id, lod, bytes, &why)) return true;
      plat::warn("[vstream] local GLB parse failed (" + d + "/" + primary + "): " + why);
      return false;
    }
    if (lod == ModelLod::Full && primary != fallback && readFileBytes(d + "/" + fallback, bytes)) {
      std::string why;
      if (parseAndStore(id, lod, bytes, &why)) return true;
    }
  }
  return false;
#endif
}

const LoadedTemplate* VehicleStream::request(const std::string& id, ModelLod wanted) {
  if (id.empty()) return nullptr;
  const ModelLod effWanted = singleLodModel(id) ? ModelLod::Full : wanted;
  const int wantIdx = static_cast<int>(effWanted);

  // Fast path: exact wanted LOD already cached.
  if (auto it = cache_.find(Key{id, wantIdx}); it != cache_.end()) return it->second.get();

  // On native builds with local game_assets/ present, load synchronously right away.
  if (!failed_.count(Key{id, wantIdx}) && tryLoadLocalSync(id, effWanted)) {
    if (auto it = cache_.find(Key{id, wantIdx}); it != cache_.end()) return it->second.get();
  }

  // 2.7.3: For player / full-detail requests (`ModelLod::Full`), prioritize LOD0 (and pivoted LOD1)
  // ahead of traffic LOD2 silhouettes and skip pivotless LOD2 so cranes, cars, bikes, and trams
  // never freeze on a static pivotless LOD2 mesh while background traffic streams in.
  const bool highPrio = (effWanted == ModelLod::Full);
  if (singleLodModel(id)) {
    enqueueLoad(id, ModelLod::Full, true);
  } else if (highPrio) {
    for (int l = 0; l <= 1; ++l) {
      const Key k{id, l};
      if (cache_.count(k) == 0 && loading_.count(k) == 0 && failed_.count(k) == 0) {
        enqueueLoad(id, static_cast<ModelLod>(l), true);
      }
    }
  } else {
    for (int l = 2; l >= wantIdx; --l) {
      const Key k{id, l};
      if (cache_.count(k) == 0 && loading_.count(k) == 0 && failed_.count(k) == 0) {
        enqueueLoad(id, static_cast<ModelLod>(l), false);
      }
    }
  }

  // Return the best LOD already available in memory (prefer closest finer or coarser cached LOD;
  // for Full player requests, never downgrade to pivotless LOD2 when LOD1/LOD0 is on the way).
  const int maxFallback = highPrio ? 1 : 2;
  for (int l = wantIdx; l <= maxFallback; ++l) {
    if (auto it = cache_.find(Key{id, l}); it != cache_.end()) return it->second.get();
  }
  for (int l = wantIdx - 1; l >= 0; --l) {
    if (auto it = cache_.find(Key{id, l}); it != cache_.end()) return it->second.get();
  }
  return nullptr;
}

gltf::BuiltHierarchy VehicleStream::instantiate(const std::string& id, ModelLod wanted,
                                                const std::function<bool(const std::string& matName)>& cloneMat,
                                                ModelLod* outLod, std::array<double, 6>* outBox) {
  const LoadedTemplate* tpl = request(id, wanted);
  if (!tpl) return {};
  if (outLod) *outLod = tpl->lod;
  if (outBox) *outBox = tpl->box;
  return gltf::cloneHierarchy(tpl->built, cloneMat);
}

void VehicleStream::enqueueLoad(const std::string& id, ModelLod lod, bool highPriority) {
  const Key k{id, static_cast<int>(lod)};
  if (cache_.count(k) || failed_.count(k)) return;
  if (loading_.count(k)) {
    if (highPriority) {
      for (QueueEntry& e : queue_)
        if (e.key == k) e.highPriority = true;
    }
    return;
  }
  loading_.insert(k);
  queue_.push_back(QueueEntry{k, highPriority});
  pumpQueue();
}

void VehicleStream::pumpQueue() {
  while (inflight_ < MAX_INFLIGHT && !queue_.empty()) {
    // Player / high-priority requests (LOD0/LOD1) always download first; among background traffic,
    // prefer Far (LOD2) silhouettes so streets populate rapidly.
    auto bestIt = queue_.begin();
    for (auto it = queue_.begin(); it != queue_.end(); ++it) {
      if (it->highPriority != bestIt->highPriority) {
        if (it->highPriority) bestIt = it;
      } else if (it->highPriority) {
        if (it->key.lod < bestIt->key.lod) bestIt = it;
      } else {
        if (it->key.lod > bestIt->key.lod) bestIt = it;
      }
    }
    const Key k = bestIt->key;
    queue_.erase(bestIt);
    inflight_++;
    loadAsync(k.id, static_cast<ModelLod>(k.lod)).detach();
  }
}

Task<void> VehicleStream::loadAsync(std::string id, ModelLod lod) {
  const Key k{id, static_cast<int>(lod)};
  const std::string file = fileNameFor(id, lod);
  const std::string blobKey = "v27/models/" + file;
  bool ok = false;

  // 1. Check persistent blob cache (IndexedDB in browser / local store natively).
  if (std::optional<Bytes> cached = co_await plat::blobs().get(blobKey); cached && !cached->empty()) {
    std::string why;
    if (parseAndStore(id, lod, *cached, &why)) ok = true;
  }

  // 2. Fetch remotely from configured game_assets base URL if not in cache.
  if (!ok && !baseUrl_.empty()) {
    const std::string url = baseUrl_ + "/" + file;
    plat::Response r = co_await plat::within(plat::fetch(url), 30000);
    if (r.ok() && !r.body.empty()) {
      std::string why;
      if (parseAndStore(id, lod, r.body, &why)) {
        ok = true;
        co_await plat::blobs().put(blobKey, std::move(r.body));
      } else {
        plat::warn("[vstream] remote GLB parse failed (" + url + "): " + why);
      }
    }
  }

  loading_.erase(k);
  if (!ok && cache_.count(k) == 0) failed_.insert(k);
  inflight_ = std::max(0, inflight_ - 1);
  pumpQueue();
  co_return;
}

namespace {
int gLodBias = 0;
}

void VehicleStream::setLodBias(int bias) { gLodBias = std::clamp(bias, 0, 2); }
int VehicleStream::lodBias() { return gLodBias; }

ModelLod VehicleStream::pickLod(double distanceMetres, bool isPlayer) {
  if (gLodBias >= 1) {
    // 3.0.0 High preset simplification: keep 100% 3D models but drop to Mid/Far at tighter distance
    if (isPlayer) return distanceMetres < 20.0 ? ModelLod::Full : (distanceMetres < 60.0 ? ModelLod::Mid : ModelLod::Far);
    if (distanceMetres < 12.0) return ModelLod::Full;
    if (distanceMetres < 40.0) return ModelLod::Mid;
    return ModelLod::Far;
  }
  if (isPlayer) return distanceMetres < 45.0 ? ModelLod::Full : (distanceMetres < 120.0 ? ModelLod::Mid : ModelLod::Far);
  if (distanceMetres < 28.0) return ModelLod::Full;
  if (distanceMetres < 75.0) return ModelLod::Mid;
  return ModelLod::Far;
}

bool VehicleStream::isVehicleRecolorMaterial(const std::string& name) {
  const std::string lo = toLower(name);
  if (lo == "paint" || lo == "bodypaint" || lo == "carpaint" || lo == "body_paint") return true;
  if (lo.find("unpainted") != std::string::npos || lo.find("glass") != std::string::npos || lo.find("chrome") != std::string::npos ||
      lo.find("rubber") != std::string::npos || lo.find("trim") != std::string::npos || lo.find("tire") != std::string::npos ||
      lo.find("tyre") != std::string::npos || lo.find("wheel") != std::string::npos || lo.find("interior") != std::string::npos ||
      lo.find("stripe") != std::string::npos || lo.find("police") != std::string::npos || lo.find("livery") != std::string::npos)
    return false;
  return lo.find("paint") != std::string::npos || lo.find("car_body") != std::string::npos || lo.find("mat_body") != std::string::npos;
}

bool VehicleStream::isHumanRecolorMaterial(const std::string& name) {
  const std::string lo = toLower(name);
  return lo == "skin" || lo == "hair" || lo == "top" || lo == "bottom" || lo == "shoes" || lo == "accessory" || lo == "umbrellacanopy" ||
         lo.rfind("skin", 0) == 0 || lo.rfind("hair", 0) == 0 || lo.rfind("top", 0) == 0 || lo.rfind("bottom", 0) == 0 ||
         lo.rfind("shoes", 0) == 0 || lo.rfind("umbrella", 0) == 0;
}

bool VehicleStream::isDrivetrainHighlightMaterial(const std::string& name) {
  const std::string lo = toLower(name);
  return lo.find("glow") != std::string::npos || lo.find("synchro") != std::string::npos || lo.find("clutch") != std::string::npos ||
         lo.find("band") != std::string::npos || lo.find("active") != std::string::npos || lo.find("gear") != std::string::npos;
}

std::string VehicleStream::carAssetId(std::string_view carModelId) {
  if (carModelId.empty()) return "passat3bg";
  if (carModelId == "passat3bg") return "passat3bg";
  if (carModelId == "passat3b") return "passat3b";
  if (carModelId == "golf4") return "golf4";
  if (carModelId == "golf4v") return "golf4v";
  if (carModelId == "bora") return "bora";
  if (carModelId == "polo3") return "polo3";
  if (carModelId == "lupo") return "lupo";
  if (carModelId == "t4") return "t4";
  if (carModelId == "kastenwagen") return "kastenwagen";
  if (carModelId == "sharan") return "sharan";
  if (carModelId == "a3") return "a3";
  if (carModelId == "a4") return "a4";
  if (carModelId == "a4avant") return "a4avant";
  if (carModelId == "e39") return "e39";
  if (carModelId == "e39t") return "e39t";
  if (carModelId == "e38") return "e38";
  if (carModelId == "w202") return "w202";
  if (carModelId == "w210") return "w210";
  if (carModelId == "w140") return "w140";
  if (carModelId == "astrag") return "astrag";
  if (carModelId == "astragc") return "astragc";
  if (carModelId == "zafira") return "zafira";
  if (carModelId == "vectrab") return "vectrab";
  if (carModelId == "corsab") return "corsab";
  if (carModelId == "omegab") return "omegab";
  if (carModelId == "omegabc") return "omegabc";
  return std::string(carModelId);
}

std::string VehicleStream::fleetAssetId(std::string_view modelKind, std::string_view carBody) {
  if (modelKind == "car") return carAssetId(carBody);
  if (modelKind == "truckLight") return "box_truck_7t5";
  if (modelKind == "truck") return "box_truck_12t";
  if (modelKind == "truckHeavy") return "box_truck_26t";
  if (modelKind == "semi") return "semi_tractor";
  if (modelKind == "bus") return "bus_citaro";
  if (modelKind == "minibus") return "minibus_sprinter";
  if (modelKind == "tractor") return "tractor_fendt";
  if (modelKind == "motorcycle") return "motorcycle_650";
  if (modelKind == "tram") return "tram_ngt6c";
  if (modelKind == "plane") return "plane_c172";
  if (modelKind == "mobileCrane") return "mobile_crane";
  if (modelKind == "loaderCrane") return "loader_crane_truck";
  if (modelKind == "towerCrane") return "tower_crane";
  if (modelKind == "forklift") return "forklift_25";
  return "";
}

}  // namespace fs
