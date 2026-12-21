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
  "version": 2,
  "about": "The Poly Haven look of DriveSim (docs/EDITOR.md 5.4): which texture of polyhaven.com (all CC0) each stock material of the game is drawn with when the look is switched on. Change an entry to another texture's name there (polyhaven.com/a/<name>) and add it under \"textures\" with the metres one picture covers, the bytes of its colour and normal maps (api.polyhaven.com/files/<name>) and why it was chosen; nothing else needs to change. The ground's materials listed under \"detail\" keep the map's own colour and take only the texture's detail (its brightness), as the terrain and the buildings always do. The textures themselves are never part of the game: each player's device fetches them once.",
  "textures": {
    "clean_asphalt": {"name": "Clean Asphalt", "authors": "Dimitrios Savva", "metres": 2.1, "bytes": {"1k": 697630, "2k": 3314999}, "normal": {"1k": 776360, "2k": 3923727}, "why": "the roads: a fine, even grey grain without a crack of its own – Asphalt 02's one long crack came back every 3 m"},
    "asphalt_04": {"name": "Asphalt 04", "authors": "Jenelle van Heerden, Sergej Majboroda", "metres": 4.04, "bytes": {"1k": 880083, "2k": 3999385}, "normal": {"1k": 986045, "2k": 4581129}, "why": "old asphalt: worn, lighter, fine cracks – 4 m a picture, so a repeat is rare"},
    "concrete_floor_02": {"name": "Concrete Floor 02", "authors": "Rob Tuytel", "metres": 2.0, "bytes": {"1k": 776097, "2k": 3310792}, "normal": {"1k": 192757, "2k": 935810}, "why": "concrete slabs, kerbs (as detail) and flat roofs: an even, mottled concrete (on walls it looked like grey stone: concrete walls take White Stucco 02)"},
    "brick_pavement_02": {"name": "Brick Pavement 02", "authors": "Charlotte Baglioni", "metres": 2.0, "pattern": true, "bytes": {"1k": 961154, "2k": 3883116}, "normal": {"1k": 1050532, "2k": 4341100}, "why": "paving and parking bays: grey rectangular concrete pavers as they lie in German streets (Pavement 02 was orange crazy paving)"},
    "cobblestone_floor_08": {"name": "Cobblestone Floor 08", "authors": "Rob Tuytel", "metres": 2.0, "pattern": true, "bytes": {"1k": 585727, "2k": 2289909}, "normal": {"1k": 1002410, "2k": 3948187}, "why": "setts: grey cobbles"},
    "concrete_pavement": {"name": "Concrete Pavement", "authors": "Charlotte Baglioni", "metres": 1.8, "pattern": true, "bytes": {"1k": 926197, "2k": 3817566}, "normal": {"1k": 1184345, "2k": 5179971}, "why": "pavements and their slabs"},
    "rocky_trail": {"name": "Rocky Trail", "authors": "Amal Kumar", "metres": 2.0, "bytes": {"1k": 1076180, "2k": 4208713}, "normal": {"1k": 1398291, "2k": 5525906}, "why": "gravel (as detail over the map's colour)"},
    "dirt": {"name": "Dirt", "authors": "Charlotte Baglioni", "metres": 2.0, "bytes": {"1k": 730425, "2k": 3053062}, "normal": {"1k": 1202783, "2k": 4914156}, "why": "dirt, footpaths and the terrain's soil (as detail): a fine-grained earth without leaves or twigs that repeat (Forest Ground 01 drew twigs and purple specks)"},
    "sparse_grass": {"name": "Sparse Grass", "authors": "Amal Kumar", "metres": 2.0, "bytes": {"1k": 955945, "2k": 3733797}, "normal": {"1k": 1440314, "2k": 5892473}, "why": "verges, grass tracks and the terrain's grass (as detail over the map's green: no autumn-brown strips; Leafy Grass was brown and its leaves repeated)"},
    "red_brick_03": {"name": "Red Brick 03", "authors": "Rob Tuytel", "metres": 1.0, "pattern": true, "bytes": {"1k": 694500, "2k": 2969950}, "normal": {"1k": 955430, "2k": 3684630}, "why": "brick walls (as detail over the house's own colour)"},
    "white_stucco_02": {"name": "White Stucco 02", "authors": "Dimitrios Savva", "metres": 1.8, "bytes": {"1k": 704132, "2k": 2887168}, "normal": {"1k": 1223733, "2k": 4746171}, "why": "plastered and concrete walls (as detail over the house's own colour): a light, fine-grained render as German houses have it – White Plaster 02's specks and Concrete Floor 02's blotches made walls look like grey stone, Beige Wall 001 was so smooth it showed nothing"},
    "clay_roof_tiles_02": {"name": "Clay Roof Tiles 02", "authors": "Amal Kumar", "metres": 2.5, "pattern": true, "bytes": {"1k": 903929, "2k": 3459427}, "normal": {"1k": 990101, "2k": 3526539}, "why": "tiled roofs (as detail over the roof's own colour)"},
    "corrugated_iron": {"name": "Corrugated Iron", "authors": "Jenelle van Heerden, Dimitrios Savva", "metres": 1.12, "pattern": true, "bytes": {"1k": 719557, "2k": 2605861}, "normal": {"1k": 755185, "2k": 3453777}, "why": "metal roofs (as detail)"}
  },
  "ground": {
    "asphalt": "clean_asphalt",
    "asphaltOld": "asphalt_04",
    "concrete": "concrete_floor_02",
    "kerb": "concrete_floor_02",
    "paving": "brick_pavement_02",
    "bay": "brick_pavement_02",
    "sett": "cobblestone_floor_08",
    "sidewalk": "concrete_pavement",
    "cycle": "clean_asphalt",
    "gravel": "rocky_trail",
    "dirt": "dirt",
    "path": "dirt",
    "verge": "sparse_grass",
    "grass": "sparse_grass"
  },
  "models": {
    "lamp": {"slug": "street_lamp_01", "name": "Street Lamp 01", "authors": "Josh Dean", "metres": 7.3, "bytes": {"1k": 2166163, "2k": 5909238}, "why": "street lamps: a lantern on a post with an arm, drawn at the stock lamp's 7.3 m (its own is 3.9 m) – the arm then reaches 1.3 m as the stock one; the nearest lamps only (30 600 triangles each), the others stay stock"},
    "bench": {"slug": "painted_wooden_bench", "name": "Painted Wooden Bench", "authors": "Kirill Sannikov", "metres": 0, "bytes": {"1k": 1989639, "2k": 7994757}, "why": "benches: a plain painted wooden bench at its own size (630 triangles)"}
  },
  "groundNormals": ["asphalt", "sidewalk", "paving", "sett"],
  "buildingNormals": ["plaster", "concrete", "brick", "roofTiles", "roofMetal"],
  "detail": ["kerb", "cycle", "gravel", "dirt", "path", "verge", "grass"],
  "terrain": {
    "grass": "sparse_grass",
    "soil": "dirt"
  },
  "buildings": {
    "brick": "red_brick_03",
    "plaster": "white_stucco_02",
    "concrete": "white_stucco_02",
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
  // --- 2.6.x lane look (look-1) ---
  for (const std::string& use : buildingNormals) {
    const auto it = buildings.find(use);
    if (it != buildings.end() && it->second == slug) return true;
  }
  // --- lane look: end ---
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
    for (const auto& [res, v] : t.at("normal").object)
      if (v.isNumber() && v.number > 0) x.normal[res] = v.number;
    if (t.at("why").isString()) x.why = t.at("why").str.substr(0, 400);
    x.pattern = t.at("pattern").isBool() && t.at("pattern").boolean;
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
    if (n.isString() && d.ground.count(n.str) && d.groundNormals.size() < 6) d.groundNormals.push_back(n.str);
  // --- 2.6.x lane look (look-1) ---
  for (const Json& n : j.at("buildingNormals").array)
    if (n.isString() && d.buildings.count(n.str) && std::find(d.buildingNormals.begin(), d.buildingNormals.end(), n.str) == d.buildingNormals.end()) d.buildingNormals.push_back(n.str);
  // --- lane look: end ---
  // --- 2.6.x lane look (look-2): the street furniture's models ---
  for (const auto& [use, m] : j.at("models").object) {
    if (!m.isObject() || !m.at("slug").isString() || !slugOk(m.at("slug").str) || (use != "lamp" && use != "bench")) continue;
    LookModel x;
    x.use = use;
    x.slug = m.at("slug").str;
    x.name = m.at("name").isString() ? m.at("name").str.substr(0, 80) : polyName(x.slug);
    x.authors = m.at("authors").isString() ? m.at("authors").str.substr(0, 120) : std::string("Poly Haven");
    x.metres = m.at("metres").isNumber() ? std::clamp(m.at("metres").number, 0.0, 40.0) : 0;
    for (const auto& [res, v] : m.at("bytes").object)
      if (v.isNumber() && v.number > 0) x.bytes[res] = v.number;
    if (m.at("why").isString()) x.why = m.at("why").str.substr(0, 400);
    d.models.push_back(std::move(x));
  }
  // --- lane look: end ---
  for (const Json& n : j.at("detail").array)
    if (n.isString() && d.ground.count(n.str) && std::find(d.detail.begin(), d.detail.end(), n.str) == d.detail.end()) d.detail.push_back(n.str);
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
    // (look-1: not one of its maps – a normal map fetched later is newer than its picture, and has the same source)
    if (m.kind == "texture" && m.from == from && m.role.empty() && patch::Assets::get().bytes(m.id)) return m.id;
  return "";
}

size_t lookHave() {
  size_t n = 0;
  for (const LookTexture& t : lookTable().textures) n += lookAsset(t.slug).empty() ? 0 : 1;
  return n;
}

namespace {

/** the resolution a file of the table is fetched at (as polyImportSet chooses it: what the limits take as it is) */
std::string fitted(const std::map<std::string, double>& by, const std::string& res, double guess, bool phone) {
  return polyFitRes([&](const std::string& r) { return bytesAt(by, r, guess); }, res, phone);
}

}  // namespace

// --- 2.6.x lane look (look-1) ---
bool lookNeedsNormal(const LookData& d, const std::string& slug) {
  if (!d.wantsNormal(slug)) return false;
  const std::string id = lookAsset(slug);
  if (id.empty()) return false;
  const patch::AssetMeta* m = patch::Assets::get().meta(id);
  // (one never fetched – not one whose bytes are still being read from the device after a start)
  return m && m->nor.empty();
}
// --- lane look: end ---

double lookMissingBytes(const std::string& res, bool maps, bool phone) {
  double bytes = 0;
  const LookData& d = lookTable();
  for (const LookTexture& t : d.textures)
    if (lookAsset(t.slug).empty())
      bytes += bytesAt(t.bytes, fitted(t.bytes, res, 900000, phone), 900000) + (maps && d.wantsNormal(t.slug) ? bytesAt(t.normal, fitted(t.normal, res, 1000000, phone), 1000000) : 0);
    else if (maps && lookNeedsNormal(d, t.slug))  // (look-1: a picture here whose normal map the look draws now)
      bytes += bytesAt(t.normal, fitted(t.normal, res, 1000000, phone), 1000000);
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
    // (at the resolution wanted – each file at the one the limits for imported files take as it is: polyImportSet
    //  asks the API for the files' sizes first; the normal map only, the look draws no ARM map.  A second try at 1k
    //  only for a file larger than the API said)
    const std::string first = fitted(e.bytes, res, 900000, phone);
    std::vector<std::string> tries;
    if (first == "1k") tries.push_back("1k");
    else { tries.push_back(first); tries.push_back("1k"); }
    for (size_t ri = 0; ri < tries.size(); ri++) {
      const std::string& r = tries[ri];
      PolyOptions how;
      how.phone = phone;
      how.res = r;
      how.maps = maps && table.wantsNormal(e.slug);
      how.arm = false;
      PolySet set = co_await polyImportSet(e.slug, "textures", how);
      if (set.main.bytes.empty()) break;  // (it did not come at all: no second try now)
      if (!set.main.ok()) continue;
      for (Imported& m : set.maps) {
        if (!m.ok() || m.bytes.empty()) continue;
        const std::optional<patch::AssetMeta> map = patch::Assets::get().keep(m.meta, m.bytes, phone);
        if (map) (m.meta.role == "nor" ? set.main.meta.nor : set.main.meta.arm) = map->id;
      }
      set.main.meta.tile = e.metres;
      const std::optional<patch::AssetMeta> keptMeta = patch::Assets::get().keep(set.main.meta, set.main.bytes, phone);
      kept = keptMeta.has_value();
      // (2.6 fix: its small picture for the library and Quick look – the look's textures showed as broken pictures)
      if (kept) co_await ensureThumb(keptMeta->id);
      if (kept) break;
    }
    failed += kept ? 0 : 1;
    if (progress) progress(i + 1, missing.size(), e.name);
  }
  // --- 2.6.x lane look (look-1): the normal maps the look draws now of pictures that are here already (only those) ---
  if (maps)
    for (const LookTexture& e : table.textures) {
      if (!lookNeedsNormal(table, e.slug)) continue;
      PolyOptions how;
      how.phone = phone;
      how.res = fitted(e.normal, res, 1000000, phone);
      how.maps = true;
      how.arm = false;
      how.colour = false;
      PolySet set = co_await polyImportSet(e.slug, "textures", how);
      bool kept = false;
      for (Imported& m : set.maps) {
        if (m.meta.role != "nor" || !m.ok() || m.bytes.empty()) continue;
        const std::optional<patch::AssetMeta> map = patch::Assets::get().keep(m.meta, m.bytes, phone);
        const std::string id = lookAsset(e.slug);
        if (map && !id.empty()) kept = patch::Assets::get().change(id, [&](patch::AssetMeta& meta) { meta.nor = map->id; });
      }
      failed += kept ? 0 : 1;
      if (progress) progress(missing.size(), missing.size(), e.name);
    }
  // --- lane look: end ---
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
    if (t) {
      u.metres = t->metres;
      u.pattern = t->pattern;
    }
    if (normal && !u.asset.empty())
      if (const patch::AssetMeta* m = patch::Assets::get().meta(u.asset); m && !m->nor.empty() && patch::Assets::get().meta(m->nor)) u.normal = m->nor;
    return u;
  };
  // the ground: one row per texture and way of drawing it (its colour, or its detail over the map's colour), with all the materials it is for
  for (const LookTexture& t : d.textures)
    for (const bool detail : {false, true}) {
      uint32_t mats = 0;
      for (const auto& [name, mat] : lookGroundNames()) {
        const auto it = d.ground.find(name);
        const bool isDetail = std::find(d.detail.begin(), d.detail.end(), name) != d.detail.end();
        if (it != d.ground.end() && it->second == t.slug && isDetail == detail) mats |= 1u << mat;
      }
      if (!mats) continue;
      LookSpec::Use u = use(t.slug, normals && d.wantsNormal(t.slug) && !detail);
      if (u.asset.empty()) continue;
      u.mats = mats;
      u.detail = detail;
      spec.key += std::string(detail ? "d" : "g") + u.asset + (u.normal.empty() ? "" : "n") + ";";
      spec.ground.push_back(std::move(u));
    }
  for (const auto& [name, slug] : d.terrain) {
    LookSpec::Use u = use(slug, false);
    if (u.asset.empty()) continue;
    spec.key += "t" + name + u.asset + ";";
    spec.terrain[name] = std::move(u);
  }
  for (const auto& [name, slug] : d.buildings) {
    // (look-1: with its normal map where the table says so and the detailed materials are on)
    LookSpec::Use u = use(slug, normals && std::find(d.buildingNormals.begin(), d.buildingNormals.end(), name) != d.buildingNormals.end());
    if (u.asset.empty()) continue;
    spec.key += "b" + name + u.asset + (u.normal.empty() ? "" : "n") + ";";
    spec.buildings[name] = std::move(u);
  }
  return spec;
}

// --- 2.6.x lane look (look-2) ---
std::string lookModelAsset(const std::string& slug) {
  const std::string from = "polyhaven:" + slug;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.kind == "model" && m.from == from && patch::Assets::get().bytes(m.id)) return m.id;
  return "";
}

size_t lookModelsHave() {
  size_t n = 0;
  for (const LookModel& m : lookTable().models) n += lookModelAsset(m.slug).empty() ? 0 : 1;
  return n;
}

double lookModelsMissingBytes(const std::string& res, bool phone) {
  double bytes = 0;
  for (const LookModel& m : lookTable().models)
    if (lookModelAsset(m.slug).empty()) bytes += bytesAt(m.bytes, phone ? std::string("1k") : res == "4k" ? std::string("2k") : res, 2500000);
  return bytes;
}

Task<size_t> lookFetchModels(bool phone) {
  const LookData table = lookTable();
  const std::string res = lookRes(phone) == "4k" ? std::string("2k") : lookRes(phone);
  size_t failed = 0;
  for (const LookModel& m : table.models) {
    if (!lookModelAsset(m.slug).empty()) continue;
    PolyOptions how;
    how.phone = phone;
    how.res = phone ? "1k" : res;
    how.maps = !phone;
    PolySet set = co_await polyImportSet(m.slug, "models", how);
    const bool kept = set.main.ok() && !set.main.bytes.empty() && patch::Assets::get().keep(set.main.meta, set.main.bytes, phone).has_value();
    failed += kept ? 0 : 1;
  }
  state().version++;
  co_return failed;
}

std::vector<LookFurniture> lookFurniture() {
  std::vector<LookFurniture> out;
  if (!lookOn()) return out;
  for (const LookModel& m : lookTable().models) {
    const std::string asset = lookModelAsset(m.slug);
    if (!asset.empty()) out.push_back({m.use, asset, m.metres});
  }
  return out;
}

std::vector<std::string> lookModelCredits() {
  std::vector<std::string> out;
  for (const LookModel& m : lookTable().models) out.push_back(m.name + " – " + m.authors + " (Poly Haven, CC0)");
  return out;
}
// --- lane look: end ---

std::vector<std::string> lookCredits() {
  std::vector<std::string> out;
  for (const LookTexture& t : lookTable().textures) out.push_back(t.name + " – " + t.authors + " (Poly Haven, CC0)");
  return out;
}

}  // namespace fs::ed
