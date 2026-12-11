// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/phworld.h"

#include <algorithm>
#include <cmath>

#include "editor/tools/asset.h"
#include "editor/tools/look.h"
#include "editor/tools/polyhaven.h"
#include "engine/gltf.h"
#include "game/settings.h"
#include "patch/assets.h"
#include "render/assetmodels.h"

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
      // Ordered smallest-first so bushes and conifers appear rapidly while larger broadleaf trees finish decimating.
      {"shrub_sorrel_01", "Shrub Sorrel 01", "Rico Cilliers", 2, -1},
      {"pine_sapling_small", "Pine Sapling Small", "Rico Cilliers", 1, -1},
      {"searsia_lucida", "Searsia Lucida", "Rico Cilliers", 0, 3},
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
    if (!variantModelAsset(tr.slug).empty()) st.modelsHave++;
  st.vramMb = static_cast<double>(AssetModels::get().estimatedTextureBytes()) / (1024.0 * 1024.0);
  st.busy = phState().busy;
  st.current = phState().current;
  return st;
}

Task<size_t> phWorldFetch(bool phone, bool maps, std::function<void()> onProgress) {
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

  // Stage 3: Street furniture models (lamps, benches).
  if (maps) {
    notify("Street furniture");
    failed += co_await lookFetchModels(phone);
    notify("Street furniture");
  }

  // Stage 4: Lightweight / auto-decimated 3D tree & bush models (cached as compact GLBs).
  const size_t maxTris = phone ? 6000 : 16000;
  const int maxImgSide = phone ? 512 : 1024;
  for (const PhWorldTree& tr : phWorldTrees()) {
    if (!variantModelAsset(tr.slug).empty()) continue;
    notify(tr.name);
    PolyOptions how;
    how.phone = phone;
    how.res = "1k";
    how.maps = false;  // Keep foliage memory compact: colour + alpha only.
    PolySet set = co_await polyImportSet(tr.slug, "models", how);
    bool kept = false;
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
    if (!kept) failed++;
    notify(tr.name);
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
    const std::string id = variantModelAsset(tr.slug);
    if (id.empty()) continue;
    if (tr.kind >= 0 && tr.kind < 4) out[static_cast<size_t>(tr.kind)] = id;
    if (tr.alsoKind >= 0 && tr.alsoKind < 4) out[static_cast<size_t>(tr.alsoKind)] = id;
  }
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
      const std::string id = variantModelAsset(tr.slug);
      if (!id.empty()) assets.touch(id);
    }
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
