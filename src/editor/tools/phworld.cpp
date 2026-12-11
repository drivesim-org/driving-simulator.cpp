// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/phworld.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>

#include "editor/tools/asset.h"
#include "editor/tools/look.h"
#include "editor/tools/polyhaven.h"
#include "engine/gltf.h"
#include "game/settings.h"
#include "patch/assets.h"
#include "platform/plat.h"
#include "render/assetmodels.h"
#include "render/vehiclestream.h"

namespace fs::ed {

namespace {

struct PhWorldState {
  uint64_t version = 1;
  bool busy = false;
  std::string current;
  double lastMaintainSec = -1e9;
  int lastMaxSide = 0;
  bool lastEnabled = false;
};

PhWorldState& phState() {
  static auto* s = new PhWorldState();
  return *s;
}

std::string variantTexAsset(const std::string& slug) { return lookAsset(slug); }

std::string variantModelAsset(const std::string& slug) { return lookModelAsset(slug); }

std::string gameTreeAsset(const char* gameId) {
  if (!gameId || !*gameId) return "";
  const std::string from = std::string("game_assets:") + gameId;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.kind == "model" && m.from == from && patch::Assets::get().bytes(m.id)) return m.id;
  return "";
}

std::string residentTreeAsset(const PhWorldTree& tr) {
  if (std::string local = gameTreeAsset(tr.gameAsset); !local.empty()) return local;
  return variantModelAsset(tr.slug);
}

#ifndef __EMSCRIPTEN__
bool readLocalGlb(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) return false;
  const std::streamsize sz = in.tellg();
  if (sz <= 12 || sz > 32 * 1024 * 1024) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz)) && gltf::isGlb(out);
}
#endif

/**
 * Попытка загрузить предсобранный CC0 GLB дерева/кустарника из локальной папки game_assets
 * или CDN VehicleStream; при отсутствии возвращает false для плавного fallback на Poly Haven API.
 */
Task<bool> tryLoadGameTreeGlb(std::string gameId, std::string displayName, bool phone, size_t maxTris, int maxImgSide) {
  if (gameId.empty()) co_return false;
  if (!gameTreeAsset(gameId.c_str()).empty()) co_return true;

  Bytes bytes;
#ifndef __EMSCRIPTEN__
  {
    std::vector<std::string> dirs;
    const std::string& vdir = VehicleStream::get().localDir();
    if (!vdir.empty()) {
      dirs.push_back(vdir);
    } else {
      if (const char* env = std::getenv("FS_EXPERIMENTAL_ASSETS"); env && *env) dirs.push_back(env);
      dirs.push_back("game_assets");
      dirs.push_back("web/game_assets");
      dirs.push_back("../driving-simulator.blend/docs/game_assets");
      dirs.push_back("../driving-simulator.blend/game_assets");
      if (const char* home = std::getenv("HOME"); home && *home) {
        dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/docs/game_assets");
        dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/game_assets");
      }
    }
    const std::vector<std::string> files = phone
        ? std::vector<std::string>{gameId + "_lod1.glb", gameId + ".glb", gameId + "_lod0.glb"}
        : std::vector<std::string>{gameId + ".glb", gameId + "_lod0.glb", gameId + "_lod1.glb"};
    for (const std::string& d : dirs) {
      for (const std::string& f : files) {
        if (readLocalGlb(d + "/" + f, bytes)) break;
      }
      if (!bytes.empty()) break;
    }
  }
#endif

  const std::string blobKey = "v30/trees/" + gameId + (phone ? "_lod1.glb" : ".glb");
  if (bytes.empty()) {
    if (std::optional<Bytes> cached = co_await plat::blobs().get(blobKey); cached && gltf::isGlb(*cached)) {
      bytes = std::move(*cached);
    }
  }

  if (bytes.empty() && !VehicleStream::get().baseUrl().empty()) {
    const std::string base = VehicleStream::get().baseUrl();
    const std::vector<std::string> candidates = phone
        ? std::vector<std::string>{base + "/" + gameId + "_lod1.glb", base + "/" + gameId + ".glb"}
        : std::vector<std::string>{base + "/" + gameId + "_lod0.glb", base + "/" + gameId + ".glb"};
    for (const std::string& url : candidates) {
      plat::Response r = co_await plat::within(plat::fetch(url), 12000);
      if (r.ok() && !r.body.empty() && gltf::isGlb(r.body)) {
        bytes = std::move(r.body);
        co_await plat::blobs().put(blobKey, bytes);
        break;
      }
    }
  }

  if (bytes.empty()) co_return false;

  Imported im = importModel(gameId + ".glb", std::move(bytes), phone);
  if (im.bytes.empty()) co_return false;
  if (im.meta.triangles > maxTris) {
    std::string why;
    Bytes dec = gltf::decimateGlb(im.bytes, maxTris, &why);
    if (!dec.empty()) {
      Imported re = importModel(gameId + ".glb", std::move(dec), phone);
      if (!re.bytes.empty()) im = std::move(re);
    }
  }
  if (importSide(im) > maxImgSide) im = co_await reduceImport(std::move(im), phone, maxImgSide);
  im.meta.name = displayName;
  im.meta.licence.spdx = "CC0-1.0";
  im.meta.licence.author = "DriveSim CC0 Assets";
  im.meta.licence.source = "game_assets:" + gameId;
  im.meta.from = "game_assets:" + gameId;
  if (!im.ok() || im.bytes.empty()) co_return false;
  const std::optional<patch::AssetMeta> meta = patch::Assets::get().keep(im.meta, im.bytes, phone);
  if (!meta) co_return false;
  co_await ensureThumb(meta->id);
  co_return true;
}

int targetTextureSide(double radius, bool phone) {
  const bool weak = phone || lowDevice();
  if (weak) return radius >= 110.0 ? 1024 : 512;
  if (radius <= 60.0) return 512;
  if (radius <= 145.0) return 1024;
  return 2048;
}

size_t targetVramBytes(bool enabled, double radius, bool phone) {
  if (!enabled) return 32ull * 1024ull * 1024ull;
  const bool weak = phone || lowDevice();
  const double mb = weak ? std::clamp(32.0 + radius * 0.25, 40.0, 64.0) : std::clamp(radius * 1.25, 72.0, 210.0);
  return static_cast<size_t>(std::round(mb)) * 1024ull * 1024ull;
}

}  // namespace

const std::vector<PhWorldTexture>& phWorldExtraTextures() {
  static const auto* list = new std::vector<PhWorldTexture>{
      {"plaster2", "plastered_wall", "Plastered Wall", "Rob Tuytel", 2.0, false},
      {"stone", "stone_wall", "Stone Wall", "Rob Tuytel", 2.0, false},
      {"roofTiles2", "grey_roof_tiles_02", "Grey Roof Tiles 02", "Rob Tuytel", 1.5, true},
      {"roofSlate", "roof_slates_02", "Roof Slates 02", "Rob Tuytel", 3.0, true},
  };
  return *list;
}

const std::vector<PhWorldTree>& phWorldTrees() {
  static const auto* list = new std::vector<PhWorldTree>{
      // Полноразмерные CC0-модели: кустарник, хвойное и лиственное дерево
      // (при наличии предсобранных GLB в game_assets используются они, иначе Poly Haven API).
      {"shrub_02", "Shrub 02", "Rico Cilliers", 2, -1, "shrub_european"},
      {"fir_tree_01", "Fir Tree 01", "Rico Cilliers, Rob Tuytel", 1, -1, "tree_conifer"},
      {"tree_small_02", "Tree Small 02", "Rico Cilliers, Rob Tuytel", 0, 3, "tree_broadleaf"},
  };
  return *list;
}

uint64_t phWorldVersion() { return phState().version; }

bool phWorldBusy() { return phState().busy; }

PhWorldStatus phWorldStatus() {
  PhWorldStatus st;
  const LookData& table = lookTable();
  st.texturesTotal = table.textures.size() + phWorldExtraTextures().size();
  st.texturesHave = lookHave();
  for (const PhWorldTexture& t : phWorldExtraTextures())
    if (!variantTexAsset(t.slug).empty()) st.texturesHave++;
  st.modelsTotal = table.models.size() + phWorldTrees().size();
  st.modelsHave = lookModelsHave();
  for (const PhWorldTree& tr : phWorldTrees())
    if (!residentTreeAsset(tr).empty()) st.modelsHave++;
  st.vramMb = static_cast<double>(AssetModels::get().estimatedTextureBytes()) / (1024.0 * 1024.0);
  st.busy = phState().busy;
  st.current = phState().current;
  return st;
}

Task<size_t> phWorldFetch(bool phone, bool maps, std::function<void()> onProgress, bool loadProps) {
  PhWorldState& st = phState();
  if (st.busy) co_return 0;
  st.busy = true;
  st.current.clear();
  size_t failed = 0;

  const auto notify = [&](const std::string& label) {
    st.current = label;
    st.version++;
    if (onProgress) onProgress();
  };

  // Stage 1: Core 13 Poly Haven look textures (roads, pavements, terrain, base walls/roofs).
  failed += co_await lookFetch(phone, maps, [&](size_t, size_t, const std::string& name) { notify(name); });

  // Stage 2: Extra building wall & roof variety textures so neighbouring houses look distinct.
  const std::string res = phone ? "1k" : (lookRes(phone) == "4k" ? std::string("2k") : lookRes(phone));
  for (const PhWorldTexture& t : phWorldExtraTextures()) {
    if (!variantTexAsset(t.slug).empty()) continue;
    notify(t.name);
    PolyOptions how;
    how.phone = phone;
    how.res = res;
    how.maps = maps && !phone;
    how.arm = false;
    PolySet set = co_await polyImportSet(t.slug, "textures", how);
    bool kept = false;
    if (!set.main.bytes.empty() && set.main.ok()) {
      for (Imported& m : set.maps) {
        if (!m.ok() || m.bytes.empty()) continue;
        const std::optional<patch::AssetMeta> map = patch::Assets::get().keep(m.meta, m.bytes, phone);
        if (map && m.meta.role == "nor") set.main.meta.nor = map->id;
      }
      set.main.meta.tile = t.metres;
      const std::optional<patch::AssetMeta> meta = patch::Assets::get().keep(set.main.meta, set.main.bytes, phone);
      if (meta) {
        kept = true;
        co_await ensureThumb(meta->id);
      }
    }
    if (!kept) failed++;
    notify(t.name);
  }

  // Stage 3: Уличная мебель (фонари, скамейки) — отделена от карт нормалей (maps),
  // чтобы пресет High (phNormals=false) также загружал 3D-пропы.
  if (loadProps) {
    notify("Street furniture");
    failed += co_await lookFetchModels(phone);
    notify("Street furniture");
  }

  // Stage 4: Облегчённые 3D-модели деревьев и кустарников (сначала game_assets CC0 GLB, иначе Poly Haven API).
  if (loadProps) {
    const size_t maxTris = phone ? 6000 : 16000;
    const int maxImgSide = phone ? 512 : 1024;
    for (const PhWorldTree& tr : phWorldTrees()) {
      if (!residentTreeAsset(tr).empty()) continue;
      notify(tr.name);
      bool kept = false;
      if (tr.gameAsset && *tr.gameAsset) {
        kept = co_await tryLoadGameTreeGlb(tr.gameAsset, tr.name, phone, maxTris, maxImgSide);
      }
      if (!kept) {
        PolyOptions how;
        how.phone = phone;
        how.res = "1k";
        how.maps = false;  // Keep foliage memory compact: colour + alpha only.
        PolySet set = co_await polyImportSet(tr.slug, "models", how);
        if (!set.main.bytes.empty()) {
          Imported im = std::move(set.main);
          // Decimate high-poly foliage models before storing so browser RAM & frame times stay fast.
          if (im.meta.triangles > maxTris) {
            std::string why;
            Bytes dec = gltf::decimateGlb(im.bytes, maxTris, &why);
            if (!dec.empty()) {
              Imported re = importModel(std::string(tr.slug) + ".glb", std::move(dec), phone);
              re.meta.name = im.meta.name;
              re.meta.licence = im.meta.licence;
              re.meta.from = im.meta.from;
              im = std::move(re);
            }
          }
          // Cap embedded texture resolution to avoid bloating IndexedDB or WebGL texture memory.
          if (importSide(im) > maxImgSide) im = co_await reduceImport(std::move(im), phone, maxImgSide);
          if (im.ok() && !im.bytes.empty()) {
            const std::optional<patch::AssetMeta> meta = patch::Assets::get().keep(im.meta, im.bytes, phone);
            if (meta) {
              kept = true;
              co_await ensureThumb(meta->id);
            }
          }
        }
      }
      if (!kept) failed++;
      notify(tr.name);
    }
    // Опциональная берёза из game_assets для плодовых/декоративных деревьев (kind 3) — не считается ошибкой при отсутствии.
    if (gameTreeAsset("tree_birch").empty()) {
      if (co_await tryLoadGameTreeGlb("tree_birch", "European Birch", phone, maxTris, maxImgSide)) {
        notify("European Birch");
      }
    }
  }

  st.busy = false;
  st.current.clear();
  st.version++;
  if (onProgress) onProgress();
  co_return failed;
}

void phWorldFillLook(TileLook& look, bool normals) {
  auto fillSlot = [&](const PhWorldTexture& t, TileLook::Slot& dst) {
    const std::string id = variantTexAsset(t.slug);
    if (id.empty()) return;
    dst.colour = AssetModels::get().texture(id);
    dst.metres = t.metres;
    dst.pattern = t.pattern;
    AssetModels::get().touch(id);
    if (normals) {
      if (const patch::AssetMeta* m = patch::Assets::get().meta(id); m && !m->nor.empty() && patch::Assets::get().meta(m->nor)) {
        dst.normal = AssetModels::get().map(m->nor);
        AssetModels::get().touch(m->nor);
      }
    }
    look.key += std::string("v") + t.slot + id + ";";
  };
  for (const PhWorldTexture& t : phWorldExtraTextures()) {
    const std::string s(t.slot);
    if (s == "plaster2") fillSlot(t, look.plaster2);
    else if (s == "stone") fillSlot(t, look.stone);
    else if (s == "roofTiles2") fillSlot(t, look.roofTiles2);
    else if (s == "roofSlate") fillSlot(t, look.roofSlate);
  }
}

std::array<std::string, 4> phWorldTreeAssets() {
  std::array<std::string, 4> out{};
  for (const PhWorldTree& tr : phWorldTrees()) {
    const std::string id = residentTreeAsset(tr);
    if (id.empty()) continue;
    if (tr.kind >= 0 && tr.kind < 4) out[static_cast<size_t>(tr.kind)] = id;
    if (tr.alsoKind >= 0 && tr.alsoKind < 4) out[static_cast<size_t>(tr.alsoKind)] = id;
  }
  if (const std::string birch = gameTreeAsset("tree_birch"); !birch.empty()) out[3] = birch;
  return out;
}

void phWorldMaintain(bool enabled, double radius, bool phone, double nowSec, bool force) {
  PhWorldState& st = phState();
  const int wantSide = targetTextureSide(radius, phone);
  const bool modeChanged = (enabled != st.lastEnabled) || (enabled && wantSide != st.lastMaxSide);
  if (!force && !modeChanged && (nowSec - st.lastMaintainSec) < 2.0) return;
  st.lastMaintainSec = nowSec;
  st.lastEnabled = enabled;

  AssetModels& assets = AssetModels::get();
  if (enabled) {
    const bool rescale = (wantSide != st.lastMaxSide);
    st.lastMaxSide = wantSide;
    // Keep active Poly Haven world textures hot in LRU and dynamically adjust their decoded resolution tier.
    const auto touchTex = [&](const std::string& slug) {
      const std::string id = lookAsset(slug);
      if (id.empty()) return;
      assets.touch(id);
      if (rescale) assets.setTextureMaxSide(id, wantSide);
      if (const patch::AssetMeta* m = patch::Assets::get().meta(id); m && !m->nor.empty()) {
        assets.touch(m->nor);
        if (rescale) assets.setTextureMaxSide(m->nor, std::min(wantSide, 1024));
      }
    };
    for (const LookTexture& t : lookTable().textures) touchTex(t.slug);
    for (const PhWorldTexture& t : phWorldExtraTextures()) touchTex(t.slug);
    for (const LookModel& m : lookTable().models) {
      const std::string id = lookModelAsset(m.slug);
      if (!id.empty()) assets.touch(id);
    }
    for (const PhWorldTree& tr : phWorldTrees()) {
      const std::string id = residentTreeAsset(tr);
      if (!id.empty()) assets.touch(id);
    }
    if (const std::string birch = gameTreeAsset("tree_birch"); !birch.empty()) assets.touch(birch);
  } else {
    st.lastMaxSide = 0;
  }

  const size_t maxBytes = targetVramBytes(enabled, radius, phone);
  const size_t maxModels = enabled ? ((phone || lowDevice()) ? 8 : 20) : 8;
  assets.trimCache(maxBytes, maxModels);
}

std::vector<std::string> phWorldCredits() {
  std::vector<std::string> out;
  for (const PhWorldTexture& t : phWorldExtraTextures()) out.push_back(std::string(t.name) + " – " + t.authors + " (Poly Haven, CC0)");
  for (const PhWorldTree& tr : phWorldTrees()) out.push_back(std::string(tr.name) + " – " + tr.authors + " (Poly Haven, CC0)");
  return out;
}

}  // namespace fs::ed
