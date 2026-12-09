// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/look.h"

#include <optional>

#include "editor/tools/polyhaven.h"
#include "world/tilefmt.h"

namespace fs::ed {

namespace {

constexpr uint32_t bit(int m) { return 1u << m; }

}  // namespace

const std::vector<LookEntry>& lookTable() {
  // (the sizes: the 1k JPEGs as Poly Haven's /files said them on 2026-12-09)
  static const auto* table = new std::vector<LookEntry>{
      {"asphalt_02", "Asphalt 02", "Rob Tuytel", 3.0, 731707, 1536892, bit(GM_ASPHALT), "ed.t26.look.for.asphalt"},
      {"asphalt_04", "Asphalt 04", "Jenelle van Heerden, Sergej Majboroda", 4.04, 880083, 1540821, bit(GM_ASPHALT_OLD), "ed.t26.look.for.asphaltOld"},
      {"concrete_floor_02", "Concrete Floor 02", "Rob Tuytel", 2.0, 776097, 339240, bit(GM_CONCRETE) | bit(GM_KERB), "ed.t26.look.for.concrete"},
      {"pavement_02", "Pavement 02", "Dario Barresi, Charlotte Baglioni", 2.12, 1178347, 1613226, bit(GM_PAVING) | bit(GM_BAY), "ed.t26.look.for.paving"},
      {"cobblestone_floor_08", "Cobblestone Floor 08", "Rob Tuytel", 2.0, 585727, 1200680, bit(GM_SETT), "ed.t26.look.for.sett"},
      {"concrete_pavement", "Concrete Pavement", "Charlotte Baglioni", 1.8, 926197, 1986729, bit(GM_SIDEWALK) | bit(GM_CYCLE), "ed.t26.look.for.walk"},
      {"rocky_trail", "Rocky Trail", "Amal Kumar", 2.0, 1076180, 2484275, bit(GM_GRAVEL), "ed.t26.look.for.gravel"},
      {"forrest_ground_01", "Forest Ground 01", "Rob Tuytel", 2.0, 833711, 1725732, bit(GM_DIRT) | bit(GM_PATH), "ed.t26.look.for.dirt"},
      {"leafy_grass", "Leafy Grass", "Charlotte Baglioni", 2.0, 1195394, 2476130, bit(GM_VERGE) | bit(GM_GRASS), "ed.t26.look.for.verge"},
  };
  return *table;
}

bool lookOn() {
  const std::optional<std::string> v = plat::localStorage().getItem(LOOK_KEY);
  return v && *v == "1";
}

void setLookOn(bool on) {
  if (on) plat::localStorage().setItem(LOOK_KEY, "1");
  else plat::localStorage().removeItem(LOOK_KEY);
  // (whoever draws the pictures looks at the assets' version)
  patch::Assets::get().version++;
}

std::string lookAsset(const LookEntry& e) {
  const std::string from = std::string("polyhaven:") + e.slug;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.kind == "texture" && m.from == from && patch::Assets::get().bytes(m.id)) return m.id;
  return "";
}

size_t lookHave() {
  size_t n = 0;
  for (const LookEntry& e : lookTable()) n += lookAsset(e).empty() ? 0 : 1;
  return n;
}

double lookMissingBytes(bool maps) {
  double bytes = 0;
  for (const LookEntry& e : lookTable())
    if (lookAsset(e).empty()) bytes += e.colourBytes + (maps ? e.mapsBytes : 0);
  return bytes;
}

Task<size_t> lookFetch(bool phone, bool maps, std::function<void(size_t, size_t, const std::string&)> progress) {
  std::vector<const LookEntry*> missing;
  for (const LookEntry& e : lookTable())
    if (lookAsset(e).empty()) missing.push_back(&e);
  size_t failed = 0;
  for (size_t i = 0; i < missing.size(); i++) {
    const LookEntry& e = *missing[i];
    PolyOptions how;
    how.phone = phone;
    how.res = "1k";
    how.maps = maps;
    PolySet set = co_await polyImportSet(e.slug, "textures", how);
    bool kept = false;
    if (set.main.ok() && !set.main.bytes.empty()) {
      for (Imported& m : set.maps) {
        if (!m.ok() || m.bytes.empty()) continue;
        const std::optional<patch::AssetMeta> map = patch::Assets::get().keep(m.meta, m.bytes, phone);
        if (map) (m.meta.role == "nor" ? set.main.meta.nor : set.main.meta.arm) = map->id;
      }
      set.main.meta.tile = e.metres;
      kept = patch::Assets::get().keep(set.main.meta, set.main.bytes, phone).has_value();
    }
    failed += kept ? 0 : 1;
    if (progress) progress(i + 1, missing.size(), e.name);
  }
  co_return failed;
}

std::vector<patch::SurfacePicture> lookPictures() {
  std::vector<patch::SurfacePicture> out;
  if (!lookOn()) return out;
  for (const LookEntry& e : lookTable()) {
    const std::string asset = lookAsset(e);
    if (asset.empty()) continue;
    patch::SurfacePicture s;
    s.id = std::string("look:") + e.slug;
    s.asset = asset;
    s.m = e.metres;
    s.mats = e.mats;
    s.everywhere = true;
    out.push_back(std::move(s));
  }
  return out;
}

std::vector<std::string> lookCredits() {
  std::vector<std::string> out;
  for (const LookEntry& e : lookTable()) out.push_back(std::string(e.name) + " – " + e.authors + " (Poly Haven, CC0)");
  return out;
}

}  // namespace fs::ed
