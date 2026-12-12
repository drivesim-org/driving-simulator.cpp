// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Implementation of the content-addressed asset registry (`Assets`), SPDX license validation
 * (`licenceProblem`), persistent `ImportLimits` presets and power-of-two steppers, GPU VRAM
 * estimators (`pictureMemory`, `modelMemory`, `memoryBudget`), `SurfacePicture` material
 * bitmask mapping (`surfacePart`), and stock-tree model tag helpers (`world/assets.h`).
 */
#include "world/assets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

#include "core/geom.h"
#include "core/sha256.h"

namespace fs::patch {

namespace {

/** an id an asset may have: "a-" and 24 lower-case hex digits */
bool validAssetId(const std::string& id) {
  if (id.size() != 26 || id.rfind("a-", 0) != 0) return false;
  return std::all_of(id.begin() + 2, id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

double r3(double v) { return std::round(v * 1000) / 1000; }

/** the bytes of an asset kept on the device, written in the background */
Task<void> storeBytes(std::string key, std::shared_ptr<const Bytes> bytes) {
  const bool ok = co_await plat::blobs().put(key, *bytes);
  if (!ok) plat::warn("[assets] could not keep " + key + " on the device");
}

}  // namespace

std::string assetBlobKey(const std::string& sha256) { return "ed/assets/" + sha256; }

const std::vector<LicenceKind>& licenceKinds() {
  static const auto* kinds = new std::vector<LicenceKind>{
      {"CC0-1.0", true, false},      {"CC-BY-4.0", true, true}, {"CC-BY-SA-4.0", true, true}, {"CC-BY-3.0", true, true},
      {"CC-BY-SA-3.0", true, true}, {"MIT", true, true},       {"LicenseRef-not-free", false, false},
  };
  return *kinds;
}

std::string licenceProblem(const Licence& l) {
  if (l.spdx.empty()) return "ed.asset.why.licence";
  const auto& kinds = licenceKinds();
  const auto k = std::find_if(kinds.begin(), kinds.end(), [&](const LicenceKind& x) { return x.spdx == l.spdx; });
  if (k == kinds.end() || !k->free) return "ed.asset.why.notfree";
  if (k->needsAuthor && l.author.empty()) return "ed.asset.why.author";
  if (!l.own && l.source.empty()) return "ed.asset.why.source";
  return "";
}

Json licenceJson(const Licence& l) {
  Json j = Json::makeObject();
  j.set("spdx", Json(l.spdx));
  if (!l.author.empty()) j.set("author", Json(l.author));
  if (!l.source.empty()) j.set("source", Json(l.source));
  if (l.own) j.set("own", Json(true));
  return j;
}

Licence licenceFrom(const Json& j) {
  Licence l;
  l.spdx = j.at("spdx").asStr();
  l.author = j.at("author").asStr();
  l.source = j.at("source").asStr();
  l.own = j.at("own").isBool() && j.at("own").boolean;
  return l;
}

std::string assetIdOfHash(const std::string& sha) { return "a-" + sha.substr(0, 24); }
std::string assetId(const Bytes& bytes) { return assetIdOfHash(sha256Hex(bytes.data(), bytes.size())); }

Json assetJson(const AssetMeta& a, bool device) {
  Json j = a.more.isObject() ? a.more : Json::makeObject();
  j.set("id", Json(a.id));
  j.set("kind", Json(a.kind));
  j.set("name", Json(a.name));
  j.set("mime", Json(a.mime));
  j.set("bytes", Json(static_cast<double>(a.bytes)));
  j.set("sha256", Json(a.sha256));
  j.set("in", Json(a.in.empty() ? "asset:" + a.id : a.in));
  j.set("licence", licenceJson(a.licence));
  if (a.kind == "model") {
    Json box = Json::makeArray();
    for (double v : a.box) box.push(Json(r3(v)));
    j.set("box", std::move(box));
    j.set("tris", Json(static_cast<double>(a.triangles)));
  } else {
    j.set("w", Json(a.w));
    j.set("h", Json(a.h));
    j.set("tile", Json(r3(a.tile)));
    // (2.6, lane t: the maps that belong to it)
    if (!a.nor.empty()) j.set("nor", Json(a.nor));
    if (!a.arm.empty()) j.set("arm", Json(a.arm));
    if (!a.role.empty()) j.set("role", Json(a.role));
  }
  if (device) {
    if (!a.from.empty()) j.set("from", Json(a.from));
    if (!a.thumb.empty()) j.set("thumb", Json(a.thumb));
  }
  return j;
}

bool assetFrom(const Json& j, AssetMeta& a) {
  if (!j.isObject()) return false;
  a = AssetMeta();
  a.more = Json::makeObject();
  static const char* const KNOWN[] = {"id", "kind", "name", "mime", "bytes", "sha256", "in", "licence", "box", "tris", "w", "h", "tile", "from", "thumb", "nor", "arm", "role"};
  for (const auto& [k, v] : j.object)
    if (std::find(std::begin(KNOWN), std::end(KNOWN), k) == std::end(KNOWN)) a.more.set(k, v);
  a.id = j.at("id").asStr();
  a.kind = j.at("kind").asStr();
  a.name = j.at("name").asStr();
  a.mime = j.at("mime").asStr();
  a.bytes = static_cast<size_t>(std::max(0.0, j.at("bytes").asNum()));
  a.sha256 = j.at("sha256").asStr();
  a.in = j.at("in").asStr();
  a.licence = licenceFrom(j.at("licence"));
  if (j.at("box").isArray() && j.at("box").array.size() == 6)
    for (size_t i = 0; i < 6; i++) a.box[i] = j.at("box").array[i].asNum();
  a.triangles = static_cast<size_t>(std::max(0.0, j.at("tris").asNum()));
  a.w = j.at("w").isNumber() ? static_cast<int>(j.at("w").number) : 0;
  a.h = j.at("h").isNumber() ? static_cast<int>(j.at("h").number) : 0;
  if (j.at("tile").isNumber() && j.at("tile").number > 0) a.tile = j.at("tile").number;
  a.nor = validAssetId(j.at("nor").asStr()) ? j.at("nor").asStr() : std::string();
  a.arm = validAssetId(j.at("arm").asStr()) ? j.at("arm").asStr() : std::string();
  a.role = j.at("role").asStr();
  a.from = j.at("from").asStr();
  a.thumb = j.at("thumb").asStr();
  if (a.kind != "model" && a.kind != "texture") return false;
  // (the id is the hash's: a document that says otherwise is not believed)
  if (a.sha256.size() != 64 || a.id != assetIdOfHash(a.sha256)) return false;
  return validAssetId(a.id);
}

// --- the registry ---

Assets& Assets::get() {
  static auto* a = new Assets();
  return *a;
}

const Assets::Entry* Assets::find(const std::string& id) const {
  const auto it = all_.find(id);
  return it == all_.end() ? nullptr : &it->second;
}

const AssetMeta* Assets::meta(const std::string& id) const {
  const Entry* e = find(id);
  return e ? &e->meta : nullptr;
}

std::shared_ptr<const Bytes> Assets::bytes(const std::string& id) const {
  const Entry* e = find(id);
  return e ? e->bytes : nullptr;
}

/**
 * Register or update an asset entry in the global `Assets` singleton.
 * Enforces ID syntax (`"a-" + 24 lower-hex`) and full SHA-256 verification when `bytes` is
 * non-null; fires all `arrived` renderer callbacks on the transition from metadata-only to
 * bytes-present so GPU textures/meshes upload immediately.
 */
bool Assets::put(const AssetMeta& meta, std::shared_ptr<const Bytes> bytes, bool mine) {
  if (!validAssetId(meta.id)) return false;
  if (bytes && (bytes->size() != meta.bytes || sha256Hex(bytes->data(), bytes->size()) != meta.sha256)) return false;
  auto it = all_.find(meta.id);
  bool came = false;
  if (it == all_.end()) {
    Entry e;
    e.meta = meta;
    e.bytes = bytes;
    e.mine = mine;
    came = static_cast<bool>(bytes);
    all_.emplace(meta.id, std::move(e));
  } else {
    Entry& e = it->second;
    if (!e.bytes && bytes) {
      e.bytes = bytes;
      came = true;
    }
    if (mine && !e.mine) {
      // (the player's import of an asset a patch brought: theirs now, with what they said of it)
      e.mine = true;
      const std::string thumb = e.meta.thumb.empty() ? meta.thumb : e.meta.thumb;
      e.meta = meta;
      e.meta.thumb = thumb;
    }
    if (e.meta.thumb.empty() && !meta.thumb.empty()) e.meta.thumb = meta.thumb;
  }
  version++;
  if (came)
    for (const auto& f : arrived)
      if (f) f(meta.id);
  return true;
}

std::vector<AssetMeta> Assets::mine() const {
  std::vector<std::pair<std::string, AssetMeta>> list;
  for (const auto& [id, e] : all_)
    if (e.mine && e.meta.role.empty()) list.emplace_back(id, e.meta);  // (2.6: a picture's normal / ARM maps go with it)
  // (newest first: by when it was added – a number of milliseconds –, then by id)
  const auto when = [](const AssetMeta& m) { return m.more.at("added").isNumber() ? m.more.at("added").number : 0.0; };
  std::sort(list.begin(), list.end(), [&](const auto& a, const auto& b) { return when(a.second) != when(b.second) ? when(a.second) > when(b.second) : a.first > b.first; });
  std::vector<AssetMeta> out;
  for (auto& p : list) out.push_back(std::move(p.second));
  return out;
}

void Assets::saveList() const {
  Json list = Json::makeArray();
  for (const auto& [id, e] : all_)
    if (e.mine) list.push(assetJson(e.meta, true));
  if (!plat::localStorage().setItem(ASSETS_KEY, list.stringify())) plat::warn("[assets] the list of imported assets could not be kept");
}

Task<void> Assets::loadDevice() {
  if (loaded_) co_return;
  loaded_ = true;
  const std::optional<std::string> text = plat::localStorage().getItem(ASSETS_KEY);
  Json list;
  if (!text || !Json::parse(*text, list) || !list.isArray()) co_return;
  std::vector<AssetMeta> metas;
  for (const Json& j : list.array) {
    AssetMeta m;
    if (assetFrom(j, m)) metas.push_back(std::move(m));
  }
  // (known at once – the library lists them; the bytes as the store gives them)
  for (const AssetMeta& m : metas) put(m, nullptr, true);
  for (const AssetMeta& m : metas) {
    std::optional<Bytes> b = co_await plat::blobs().get(assetBlobKey(m.sha256));
    if (!b) {
      plat::warn("[assets] the bytes of " + m.name + " (" + m.id + ") are not on the device any more");
      continue;
    }
    put(m, std::make_shared<const Bytes>(std::move(*b)), true);
  }
}

std::optional<AssetMeta> Assets::keep(AssetMeta meta, Bytes bytes, bool phone, std::string* why) {
  // (2.6, lane t: the limits are the player's – world/assets.h ImportLimits; 0: none)
  const ImportLimits lim = importLimits(phone);
  if (bytes.empty() || ImportLimits::over(static_cast<double>(bytes.size()), meta.kind == "model" ? lim.modelBytes : lim.textureBytes)) {
    if (why) *why = bytes.empty() ? "ed.asset.why.empty" : "ed.asset.why.big";
    return std::nullopt;
  }
  if (meta.kind == "model" && ImportLimits::over(static_cast<double>(meta.triangles), lim.triangles)) {
    if (why) *why = "ed.asset.why.triangles";
    return std::nullopt;
  }
  meta.sha256 = sha256Hex(bytes.data(), bytes.size());
  meta.id = assetIdOfHash(meta.sha256);
  meta.bytes = bytes.size();
  meta.in.clear();
  if (!meta.more.isObject()) meta.more = Json::makeObject();
  if (!meta.more.has("added")) meta.more.set("added", Json(plat::dateMs()));
  auto shared = std::make_shared<const Bytes>(std::move(bytes));
  if (!put(meta, shared, true)) {
    if (why) *why = "ed.asset.why.empty";
    return std::nullopt;
  }
  saveList();
  storeBytes(assetBlobKey(meta.sha256), shared).detach();
  return *this->meta(meta.id);
}

bool Assets::adopt(const std::string& id, const std::string& from) {
  auto it = all_.find(id);
  if (it == all_.end() || !it->second.bytes) return false;
  if (it->second.mine) return true;
  Entry& e = it->second;
  e.mine = true;
  if (!e.meta.more.isObject()) e.meta.more = Json::makeObject();
  e.meta.more.set("added", Json(plat::dateMs()));
  e.meta.from = from;
  e.meta.in.clear();
  version++;
  saveList();
  storeBytes(assetBlobKey(e.meta.sha256), e.bytes).detach();
  return true;
}

bool Assets::change(const std::string& id, const std::function<void(AssetMeta&)>& how) {
  auto it = all_.find(id);
  if (it == all_.end() || !it->second.mine) return false;
  const std::string sha = it->second.meta.sha256;
  how(it->second.meta);
  // (what names it stays: the bytes are the same)
  it->second.meta.id = id;
  it->second.meta.sha256 = sha;
  version++;
  saveList();
  return true;
}

bool Assets::forget(const std::string& id) {
  auto it = all_.find(id);
  if (it == all_.end() || !it->second.mine) return false;
  const std::string key = assetBlobKey(it->second.meta.sha256);
  all_.erase(it);
  version++;
  saveList();
  plat::blobs().remove(key).detach();
  return true;
}

Task<bool> Assets::fetch(std::string id) {
  auto it = all_.find(id);
  if (it == all_.end() || it->second.bytes || it->second.asked) co_return it != all_.end() && it->second.bytes;
  it->second.asked = true;
  const AssetMeta m = it->second.meta;
  if (m.in.rfind("url:", 0) != 0) co_return false;
  plat::Response r = co_await plat::within(plat::fetch(m.in.substr(4)), 60000);
  if (!r.ok()) co_return false;
  co_return put(m, std::make_shared<const Bytes>(std::move(r.body)));
}

void Assets::clear() {
  all_.clear();
  loaded_ = false;
  version++;
}

// --- 2.6 lane t: the limits ---

namespace {

struct LimitKind {
  const char* name;
  /** the smallest value a tap gives, and the largest */
  double least, most;
};
const LimitKind LIMIT_KINDS[] = {
    {"modelBytes", 1 << 20, 1024.0 * (1 << 20)}, {"triangles", 5000, 5120000}, {"textureBytes", 1 << 20, 256.0 * (1 << 20)}, {"textureSide", 256, 16384}, {"patchBytes", 1 << 20, 1024.0 * (1 << 20)},
};
const LimitKind* limitKind(const std::string& name) {
  for (const LimitKind& k : LIMIT_KINDS)
    if (name == k.name) return &k;
  return nullptr;
}
double* limitMember(ImportLimits& l, const std::string& name) {
  return name == "modelBytes" ? &l.modelBytes : name == "triangles" ? &l.triangles : name == "textureBytes" ? &l.textureBytes : name == "textureSide" ? &l.textureSide : name == "patchBytes" ? &l.patchBytes : nullptr;
}
bool sameValues(const ImportLimits& a, const ImportLimits& b) {
  return a.modelBytes == b.modelBytes && a.triangles == b.triangles && a.textureBytes == b.textureBytes && a.textureSide == b.textureSide && a.patchBytes == b.patchBytes;
}
/** the player's limits as read from the device (made once; `setImportLimits` changes them) */
struct OwnLimits {
  bool read = false;
  bool set = false;
  ImportLimits l;
};
OwnLimits& ownLimits() {
  static auto* o = new OwnLimits();
  if (!o->read) {
    o->read = true;
    const std::optional<std::string> text = plat::localStorage().getItem(LIMITS_KEY);
    Json j;
    if (text && Json::parse(*text, j) && j.isObject()) {
      ImportLimits l = limitsPreset(j.at("preset").asStr());
      for (const LimitKind& k : LIMIT_KINDS)
        if (j.at(k.name).isNumber() && j.at(k.name).number >= 0) *limitMember(l, k.name) = j.at(k.name).number;
      l.preset = "custom";
      for (const std::string& p : limitPresets())
        if (sameValues(l, limitsPreset(p))) l.preset = p;
      o->l = l;
      o->set = true;
    }
  }
  return *o;
}

}  // namespace

const std::vector<std::string>& limitPresets() {
  static const auto* names = new std::vector<std::string>{"phone", "desktop", "large", "none"};
  return *names;
}

const std::vector<std::string>& limitNames() {
  static const auto* names = new std::vector<std::string>{"modelBytes", "triangles", "textureBytes", "textureSide", "patchBytes"};
  return *names;
}

ImportLimits limitsPreset(const std::string& name) {
  ImportLimits l;
  l.preset = "desktop";
  if (name == "phone") {
    l.preset = name;
    l.modelBytes = static_cast<double>(MODEL_BYTES_PHONE);
    l.triangles = static_cast<double>(MODEL_TRIANGLES_PHONE);
    l.textureSide = TEXTURE_SIDE_PHONE;
  } else if (name == "large") {
    l.preset = name;
    l.modelBytes = 64.0 * (1 << 20);
    l.triangles = 500000;
    l.textureBytes = 16.0 * (1 << 20);
    l.textureSide = 4096;
    l.patchBytes = 32.0 * (1 << 20);
  } else if (name == "none") {
    l.preset = name;
    l.modelBytes = l.triangles = l.textureBytes = l.textureSide = l.patchBytes = 0;
  }
  return l;
}

ImportLimits importLimits(bool phone) {
  const OwnLimits& o = ownLimits();
  return o.set ? o.l : limitsPreset(phone ? "phone" : "desktop");
}

bool ownImportLimits() { return ownLimits().set; }

void setImportLimits(const ImportLimits& l) {
  OwnLimits& o = ownLimits();
  o.l = l;
  o.l.preset = "custom";
  for (const std::string& p : limitPresets())
    if (sameValues(l, limitsPreset(p))) o.l.preset = p;
  o.set = true;
  Json j = Json::makeObject();
  j.set("preset", Json(o.l.preset));
  for (const LimitKind& k : LIMIT_KINDS) j.set(k.name, Json(*limitMember(o.l, k.name)));
  if (!plat::localStorage().setItem(LIMITS_KEY, j.stringify())) plat::warn("[assets] the limits for imported files could not be kept");
}

void resetImportLimits() {
  OwnLimits& o = ownLimits();
  o.set = false;
  o.l = ImportLimits();
  plat::localStorage().removeItem(LIMITS_KEY);
}

double limitValue(const ImportLimits& l, const std::string& name) {
  ImportLimits copy = l;
  const double* v = limitMember(copy, name);
  return v ? *v : 0;
}

void setLimitValue(ImportLimits& l, const std::string& name, double value) {
  double* v = limitMember(l, name);
  if (!v) return;
  *v = value > 0 && value == value ? value : 0;
  l.preset = "custom";
  for (const std::string& p : limitPresets())
    if (sameValues(l, limitsPreset(p))) l.preset = p;
}

double limitStep(const std::string& name, double value, bool up) {
  const LimitKind* k = limitKind(name);
  if (!k) return value;
  // (no limit lies beyond the largest step: … 512 MB, 1 GB, none – and below the smallest there is none to go to)
  if (!(value > 0)) return up ? 0 : k->most;
  if (up) {
    if (value >= k->most) return 0;
    double next = k->least;
    while (next <= value * (1 + 1e-9)) next *= 2;
    return std::min(next, k->most);
  }
  if (value <= k->least) return k->least;
  double prev = k->least;
  while (prev * 2 < value * (1 - 1e-9)) prev *= 2;
  return prev;
}

double pictureMemory(double w, double h) { return std::max(0.0, w) * std::max(0.0, h) * 4 * 4 / 3; }
double modelMemory(double triangles, double picturePixels) {
  // (three corners a triangle at worst, each with its place, normal and uv: 32 bytes, and the index)
  return std::max(0.0, triangles) * (3 * 32 + 12) + std::max(0.0, picturePixels) * 4 * 4 / 3;
}
double memoryBudget(bool phone) { return (phone ? 96.0 : 768.0) * (1 << 20); }

const std::vector<std::string>& surfaceParts() {
  static const auto* parts = new std::vector<std::string>{"road", "walk", "kerb", "verge", "all", "ground", "both"};
  return *parts;
}

/**
 * Map a symbolic surface target (`"road"`, `"walk"`, `"kerb"`, `"verge"`, `"all"`, `"ground"`,
 * `"both"`) onto a `GroundMat` bitmask (`mats`) and terrain overlay flag (`terrain`) used by
 * `TileManager::setSurfaces()` to selectively re-skin ground triangles inside a `SurfacePicture`.
 */
bool surfacePart(const std::string& on, uint32_t& mats, bool& terrain) {
  const auto bits = [](std::initializer_list<int> ids) {
    uint32_t b = 0;
    for (int id : ids) b |= 1u << id;
    return b;
  };
  mats = 0;
  terrain = false;
  if (on == "road") mats = bits({GM_ASPHALT, GM_CONCRETE, GM_PAVING, GM_SETT, GM_GRAVEL, GM_DIRT, GM_ASPHALT_OLD, GM_BAY});
  else if (on == "walk") mats = bits({GM_SIDEWALK, GM_PATH, GM_CYCLE});
  else if (on == "kerb") mats = bits({GM_KERB});
  else if (on == "verge") mats = bits({GM_VERGE, GM_GRASS});
  else if (on == "all" || on.empty()) mats = 0xffffffffu;
  else if (on == "ground") terrain = true;
  else if (on == "both") {
    mats = 0xffffffffu;
    terrain = true;
  } else return false;
  return true;
}

// --- lane t: end ---

// --- things drawn with a model ---

bool hasModel(const TileObject& o) { return (o.a && !o.a->empty()) || o.k == "model"; }

double modelHeight(const TileObject& o) {
  if (!hasModel(o)) return 0;
  const AssetMeta* m = o.a ? Assets::get().meta(*o.a) : nullptr;
  const double s = o.s && *o.s > 0 ? *o.s : 1;
  // (a model not known here: the stand-in, a metre)
  return (m && m->kind == "model" ? std::max(0.1, m->box[4]) : 1.0) * s;
}

// --- 2.6.13 lane trees ---
std::string treeTag(int kind, double h) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%s%d:%g", TREE_TAG, std::clamp(kind, 0, TREE_KINDS - 1), std::round(std::clamp(h, 0.5, 80.0) * 100) / 100);
  return buf;
}

bool treeOfTag(const std::string& p, int& kind, double& h) {
  if (p.rfind(TREE_TAG, 0) != 0) return false;
  const size_t colon = p.find(':', 5);
  if (colon == std::string::npos) return false;
  char* end = nullptr;
  const long k = std::strtol(p.c_str() + 5, &end, 10);
  if (end != p.c_str() + colon || k < 0 || k >= TREE_KINDS) return false;
  const double height = std::strtod(p.c_str() + colon + 1, &end);
  if (!(height > 0) || height > 200) return false;
  kind = static_cast<int>(k);
  h = height;
  return true;
}

bool treeOf(const TileObject& o, int& kind, double& h) { return o.k == "model" && treeOfTag(o.p, kind, h); }

bool isTreeModel(const TileObject& o) {
  int k = 0;
  double h = 0;
  return treeOf(o, k, h);
}

double stockTreeYaw(size_t index, int kind) { return hash01(static_cast<double>(index) * 13 + kind) * 6.283; }
// --- lane trees: end ---

}  // namespace fs::patch
