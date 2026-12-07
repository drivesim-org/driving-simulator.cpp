// SPDX-License-Identifier: AGPL-3.0-only
#include "world/assets.h"

#include <algorithm>
#include <cmath>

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
  static const char* const KNOWN[] = {"id", "kind", "name", "mime", "bytes", "sha256", "in", "licence", "box", "tris", "w", "h", "tile", "from", "thumb"};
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
    if (e.mine) list.emplace_back(id, e.meta);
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
  const size_t max = meta.kind == "model" ? (phone ? MODEL_BYTES_PHONE : MODEL_BYTES_DESKTOP) : TEXTURE_BYTES_MAX;
  if (bytes.empty() || bytes.size() > max) {
    if (why) *why = bytes.empty() ? "ed.asset.why.empty" : "ed.asset.why.big";
    return std::nullopt;
  }
  if (meta.kind == "model" && meta.triangles > (phone ? MODEL_TRIANGLES_PHONE : MODEL_TRIANGLES_DESKTOP)) {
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

// --- things drawn with a model ---

bool hasModel(const TileObject& o) { return (o.a && !o.a->empty()) || o.k == "model"; }

double modelHeight(const TileObject& o) {
  if (!hasModel(o)) return 0;
  const AssetMeta* m = o.a ? Assets::get().meta(*o.a) : nullptr;
  const double s = o.s && *o.s > 0 ? *o.s : 1;
  // (a model not known here: the stand-in, a metre)
  return (m && m->kind == "model" ? std::max(0.1, m->box[4]) : 1.0) * s;
}

}  // namespace fs::patch
