// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/look.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>

#include "editor/tools/polyhaven.h"
#include "world/tilefmt.h"

namespace fs::ed {

namespace {

struct State {
  LookData table;
  bool have = false;
  bool asked = false;
  uint64_t version = 1;
};
State& state() {
  static auto* s = new State();
  if (!s->have) {
    s->have = true;
    lookParse(lookBuiltin(), s->table);
  }
  return *s;
}

bool slugOk(const std::string& slug) {
  return !slug.empty() && slug.size() <= 120 && std::all_of(slug.begin(), slug.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; });
}

double bytesAt(const std::map<std::string, double>& by, const std::string& res, double guess) {
  const auto it = by.find(res);
  if (it != by.end()) return it->second;
  // (a resolution the table does not say: four times the next smaller one, or an estimate)
  if (res == "4k" && by.count("2k")) return by.at("2k") * 4;
  if (res == "2k" && by.count("1k")) return by.at("1k") * 4;
  return guess * (res == "4k" ? 16 : res == "2k" ? 4 : 1);
}

}  // namespace

const char* lookBuiltin() {
  return R"JSON({
  "version": 1,
  "about": "The Poly Haven look of DriveSim (docs/EDITOR.md 5.4): which texture of polyhaven.com (all CC0) each stock material of the game is drawn with when the look is switched on. Change an entry to another texture's name there (polyhaven.com/a/<name>) and add it under \"textures\" with the metres one picture covers; nothing else needs to change. The textures themselves are never part of the game: each player's device fetches them once.",
  "textures": {
    "asphalt_02": {"name": "Asphalt 02", "authors": "Rob Tuytel", "metres": 3.0, "bytes": {"1k": 731707, "2k": 3075676}, "maps": {"1k": 1536892, "2k": 6243136}},
    "asphalt_04": {"name": "Asphalt 04", "authors": "Jenelle van Heerden, Sergej Majboroda", "metres": 4.04, "bytes": {"1k": 880083, "2k": 3999385}, "maps": {"1k": 1540821, "2k": 7129260}},
    "concrete_floor_02": {"name": "Concrete Floor 02", "authors": "Rob Tuytel", "metres": 2.0, "bytes": {"1k": 776097, "2k": 3310792}, "maps": {"1k": 339240, "2k": 1638617}},
    "pavement_02": {"name": "Pavement 02", "authors": "Dario Barresi, Charlotte Baglioni", "metres": 2.12, "bytes": {"1k": 1178347, "2k": 5016531}, "maps": {"1k": 1613226, "2k": 7213201}},
    "cobblestone_floor_08": {"name": "Cobblestone Floor 08", "authors": "Rob Tuytel", "metres": 2.0, "bytes": {"1k": 585727, "2k": 2289909}, "maps": {"1k": 1200680, "2k": 4753745}},
    "concrete_pavement": {"name": "Concrete Pavement", "authors": "Charlotte Baglioni", "metres": 1.8, "bytes": {"1k": 926197, "2k": 3817566}, "maps": {"1k": 1986729, "2k": 8645260}},
    "rocky_trail": {"name": "Rocky Trail", "authors": "Amal Kumar", "metres": 2.0, "bytes": {"1k": 1076180, "2k": 4208713}, "maps": {"1k": 2484275, "2k": 9512852}},
    "forrest_ground_01": {"name": "Forest Ground 01", "authors": "Rob Tuytel", "metres": 2.0, "bytes": {"1k": 833711, "2k": 3077552}, "maps": {"1k": 1725732, "2k": 6711920}},
    "leafy_grass": {"name": "Leafy Grass", "authors": "Charlotte Baglioni", "metres": 2.0, "bytes": {"1k": 1195394, "2k": 4766204}, "maps": {"1k": 2476130, "2k": 10163862}},
    "red_brick_03": {"name": "Red Brick 03", "authors": "Rob Tuytel", "metres": 1.0, "bytes": {"1k": 694500, "2k": 2969950}, "maps": {"1k": 1500000, "2k": 6000000}},
    "white_plaster_02": {"name": "White Plaster 02", "authors": "Rob Tuytel", "metres": 1.0, "bytes": {"1k": 527219, "2k": 2568315}, "maps": {"1k": 1100000, "2k": 5500000}},
    "clay_roof_tiles_02": {"name": "Clay Roof Tiles 02", "authors": "Amal Kumar", "metres": 2.5, "bytes": {"1k": 903929, "2k": 3459427}, "maps": {"1k": 1800000, "2k": 7000000}},
    "corrugated_iron": {"name": "Corrugated Iron", "authors": "Jenelle van Heerden, Dimitrios Savva", "metres": 1.12, "bytes": {"1k": 719557, "2k": 2605861}, "maps": {"1k": 1400000, "2k": 5500000}}
  },
  "ground": {
    "asphalt": "asphalt_02",
    "asphaltOld": "asphalt_04",
    "concrete": "concrete_floor_02",
    "kerb": "concrete_floor_02",
    "paving": "pavement_02",
    "bay": "pavement_02",
    "sett": "cobblestone_floor_08",
    "sidewalk": "concrete_pavement",
    "cycle": "concrete_pavement",
    "gravel": "rocky_trail",
    "dirt": "forrest_ground_01",
    "path": "forrest_ground_01",
    "verge": "leafy_grass",
    "grass": "leafy_grass"
  },
  "groundNormals": ["asphalt", "sidewalk", "paving"],
  "terrain": {
    "grass": "leafy_grass",
    "soil": "forrest_ground_01"
  },
  "buildings": {
    "brick": "red_brick_03",
    "plaster": "white_plaster_02",
    "concrete": "concrete_floor_02",
    "roofTiles": "clay_roof_tiles_02",
    "roofFlat": "concrete_floor_02",
    "roofMetal": "corrugated_iron"
  }
}
)JSON";
}

const std::vector<std::pair<std::string, int>>& lookGroundNames() {
  static const auto* names = new std::vector<std::pair<std::string, int>>{
      {"asphalt", GM_ASPHALT}, {"asphaltOld", GM_ASPHALT_OLD}, {"concrete", GM_CONCRETE}, {"kerb", GM_KERB},  {"paving", GM_PAVING}, {"bay", GM_BAY},     {"sett", GM_SETT},
      {"sidewalk", GM_SIDEWALK}, {"cycle", GM_CYCLE},          {"gravel", GM_GRAVEL},     {"dirt", GM_DIRT},  {"path", GM_PATH},     {"verge", GM_VERGE}, {"grass", GM_GRASS},
  };
  return *names;
}

const LookTexture* LookData::texture(const std::string& slug) const {
  for (const LookTexture& t : textures)
    if (t.slug == slug) return &t;
  return nullptr;
}

bool LookData::wantsNormal(const std::string& slug) const {
  for (const std::string& use : groundNormals) {
    const auto it = ground.find(use);
    if (it != ground.end() && it->second == slug) return true;
  }
  return false;
}

std::vector<std::string> LookData::uses(const std::string& slug) const {
  std::vector<std::string> out;
  for (const auto* m : {&ground, &terrain, &buildings})
    for (const auto& [use, s] : *m)
      if (s == slug) out.push_back(use);
  return out;
}

bool lookParse(const std::string& json, LookData& out, std::string* why) {
  const auto fail = [&](const std::string& w) {
    if (why) *why = w;
    return false;
  };
  Json j;
  if (!Json::parse(json, j) || !j.isObject()) return fail("not JSON");
  LookData d;
  for (const auto& [slug, t] : j.at("textures").object) {
    if (!slugOk(slug) || !t.isObject()) return fail("a texture's name that is none: " + slug);
    LookTexture x;
    x.slug = slug;
    x.name = t.at("name").isString() ? t.at("name").str.substr(0, 80) : polyName(slug);
    x.authors = t.at("authors").isString() ? t.at("authors").str.substr(0, 120) : std::string("Poly Haven");
    x.metres = t.at("metres").isNumber() && t.at("metres").number > 0.05 ? std::min(200.0, t.at("metres").number) : 2;
    for (const auto& [res, v] : t.at("bytes").object)
      if (v.isNumber() && v.number > 0) x.bytes[res] = v.number;
    for (const auto& [res, v] : t.at("maps").object)
      if (v.isNumber() && v.number > 0) x.maps[res] = v.number;
    d.textures.push_back(std::move(x));
  }
  if (d.textures.empty() || d.textures.size() > 64) return fail("no textures (or more than 64)");
  const auto take = [&](const char* part, const std::vector<std::string>& names, std::map<std::string, std::string>& into) {
    for (const auto& [use, slug] : j.at(part).object) {
      if (std::find(names.begin(), names.end(), use) == names.end()) continue;  // (a use of a later version)
      if (!slug.isString() || !d.texture(slug.str)) return fail(std::string(part) + "." + use + " names a texture that is not listed");
      into[use] = slug.str;
    }
    return true;
  };
  std::vector<std::string> groundNames;
  for (const auto& n : lookGroundNames()) groundNames.push_back(n.first);
  if (!take("ground", groundNames, d.ground) || !take("terrain", {"grass", "soil"}, d.terrain) || !take("buildings", {"brick", "plaster", "concrete", "roofTiles", "roofFlat", "roofMetal"}, d.buildings)) return false;
  for (const Json& n : j.at("groundNormals").array)
    if (n.isString() && d.ground.count(n.str) && d.groundNormals.size() < 3) d.groundNormals.push_back(n.str);
  if (d.ground.empty() && d.terrain.empty() && d.buildings.empty()) return fail("nothing is drawn with anything");
  out = std::move(d);
  return true;
}

const LookData& lookTable() { return state().table; }

bool lookUse(const std::string& json) {
  LookData d;
  if (!lookParse(json.empty() ? std::string(lookBuiltin()) : json, d)) return false;
  state().table = std::move(d);
  state().version++;
  return true;
}

Task<void> lookLoad() {
  State& s = state();
  if (s.asked) co_return;
  s.asked = true;
  plat::Response r = co_await plat::within(plat::fetch(plat::locationBase() + "data/polyhaven-look.json"), 20000);
  if (!r.ok()) co_return;
  std::string why;
  LookData d;
  if (!lookParse(r.text(), d, &why)) {
    plat::warn("[look] data/polyhaven-look.json is not a table of the look (" + why + "): the built-in one stays");
    co_return;
  }
  state().table = std::move(d);
  state().version++;
}

bool lookOn() {
  const std::optional<std::string> v = plat::localStorage().getItem(LOOK_KEY);
  return v && *v == "1";
}

void setLookOn(bool on) {
  if (on) plat::localStorage().setItem(LOOK_KEY, "1");
  else plat::localStorage().removeItem(LOOK_KEY);
  state().version++;
}

uint64_t lookVersion() { return state().version; }

std::string lookRes(bool phone) {
  const std::optional<std::string> v = plat::localStorage().getItem(LOOK_RES_KEY);
  if (v && (*v == "1k" || *v == "2k" || *v == "4k")) return *v;
  return phone ? "1k" : "2k";
}

void setLookRes(const std::string& res) {
  if (res == "1k" || res == "2k" || res == "4k") plat::localStorage().setItem(LOOK_RES_KEY, res);
  else plat::localStorage().removeItem(LOOK_RES_KEY);
  state().version++;
}

std::string lookAsset(const std::string& slug) {
  const std::string from = "polyhaven:" + slug;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.kind == "texture" && m.from == from && patch::Assets::get().bytes(m.id)) return m.id;
  return "";
}

size_t lookHave() {
  size_t n = 0;
  for (const LookTexture& t : lookTable().textures) n += lookAsset(t.slug).empty() ? 0 : 1;
  return n;
}

double lookMissingBytes(const std::string& res, bool maps) {
  double bytes = 0;
  const LookData& d = lookTable();
  for (const LookTexture& t : d.textures)
    if (lookAsset(t.slug).empty()) bytes += bytesAt(t.bytes, res, 900000) + (maps && d.wantsNormal(t.slug) ? bytesAt(t.maps, res, 1600000) : 0);
  return bytes;
}

Task<size_t> lookFetch(bool phone, bool maps, std::function<void(size_t, size_t, const std::string&)> progress) {
  const LookData table = lookTable();
  std::vector<LookTexture> missing;
  for (const LookTexture& t : table.textures)
    if (lookAsset(t.slug).empty()) missing.push_back(t);
  const std::string res = lookRes(phone);
  size_t failed = 0;
  for (size_t i = 0; i < missing.size(); i++) {
    const LookTexture& e = missing[i];
    bool kept = false;
    // (at the resolution wanted; what a limit for imported files refuses there: at 1k)
    for (const std::string& r : res == "1k" ? std::vector<std::string>{"1k"} : std::vector<std::string>{res, "1k"}) {
      PolyOptions how;
      how.phone = phone;
      how.res = r;
      how.maps = maps && table.wantsNormal(e.slug);
      PolySet set = co_await polyImportSet(e.slug, "textures", how);
      if (set.main.bytes.empty()) break;  // (it did not come at all: no second try now)
      if (!set.main.ok()) continue;
      for (Imported& m : set.maps) {
        if (!m.ok() || m.bytes.empty()) continue;
        const std::optional<patch::AssetMeta> map = patch::Assets::get().keep(m.meta, m.bytes, phone);
        if (map) (m.meta.role == "nor" ? set.main.meta.nor : set.main.meta.arm) = map->id;
      }
      set.main.meta.tile = e.metres;
      kept = patch::Assets::get().keep(set.main.meta, set.main.bytes, phone).has_value();
      if (kept) break;
    }
    failed += kept ? 0 : 1;
    if (progress) progress(i + 1, missing.size(), e.name);
  }
  state().version++;
  co_return failed;
}

LookSpec lookSpec(bool normals) {
  LookSpec spec;
  if (!lookOn()) return spec;
  const LookData& d = lookTable();
  const auto use = [&](const std::string& slug, bool normal) {
    LookSpec::Use u;
    const LookTexture* t = d.texture(slug);
    u.asset = lookAsset(slug);
    if (t) u.metres = t->metres;
    if (normal && !u.asset.empty())
      if (const patch::AssetMeta* m = patch::Assets::get().meta(u.asset); m && !m->nor.empty() && patch::Assets::get().meta(m->nor)) u.normal = m->nor;
    return u;
  };
  // the ground: one row per texture, with all the materials it is for
  for (const LookTexture& t : d.textures) {
    uint32_t mats = 0;
    for (const auto& [name, mat] : lookGroundNames()) {
      const auto it = d.ground.find(name);
      if (it != d.ground.end() && it->second == t.slug) mats |= 1u << mat;
    }
    if (!mats) continue;
    LookSpec::Use u = use(t.slug, normals && d.wantsNormal(t.slug));
    if (u.asset.empty()) continue;
    u.mats = mats;
    spec.key += "g" + u.asset + (u.normal.empty() ? "" : "n") + ";";
    spec.ground.push_back(std::move(u));
  }
  for (const auto& [name, slug] : d.terrain) {
    LookSpec::Use u = use(slug, false);
    if (u.asset.empty()) continue;
    spec.key += "t" + name + u.asset + ";";
    spec.terrain[name] = std::move(u);
  }
  for (const auto& [name, slug] : d.buildings) {
    LookSpec::Use u = use(slug, false);
    if (u.asset.empty()) continue;
    spec.key += "b" + name + u.asset + ";";
    spec.buildings[name] = std::move(u);
  }
  return spec;
}

std::vector<std::string> lookCredits() {
  std::vector<std::string> out;
  for (const LookTexture& t : lookTable().textures) out.push_back(t.name + " – " + t.authors + " (Poly Haven, CC0)");
  return out;
}

}  // namespace fs::ed
