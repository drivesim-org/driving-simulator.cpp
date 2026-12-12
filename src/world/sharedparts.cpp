// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Implementation of `SharedParts` lazy tar-index/seek reader (`sharedPartsOnDisk`,
 * `sharedPartsInMemory`), `SharedPartsFiles` fallback `MapFiles` adapter, and `map-assets`
 * index/range-table writers (`assetsIndexEntry`, `partRangeIndex`, `enterRegionPart`).
 */
#include "world/sharedparts.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>

#include "world/mappart.h"
#include "world/tarindex.h"

namespace fs {

namespace {

/** "412_398" (a tile's entry in a base part) */
bool isTileKey(const std::string& s) {
  const size_t u = s.find('_');
  if (u == std::string::npos || u == 0 || u + 1 >= s.size()) return false;
  const auto digits = [&](size_t a, size_t b) {
    if (a < b && s[a] == '-') a++;
    if (a >= b) return false;
    for (size_t i = a; i < b; i++)
      if (s[i] < '0' || s[i] > '9') return false;
    return true;
  };
  return digits(0, u) && digits(u + 1, s.size());
}

}  // namespace

SharedParts::SharedParts(const Json& index, ListFn list, ReadFn read) : list_(std::move(list)), read_(std::move(read)) {
  std::vector<std::pair<int, const Json*>> sorted;
  for (const Json& f : index.at("files").array) {
    if (!f.isObject() || !f.at("file").isString()) continue;
    sorted.emplace_back(static_cast<int>(f.at("n").asNum()), &f);
  }
  std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  for (const auto& [n, f] : sorted) {
    const size_t at = files_.size();
    files_.emplace_back(n, f->at("file").str);
    for (const Json& t : f->at("tiles").array)
      if (t.isString()) holders_[t.str].push_back(at);
    latest_ = std::max(latest_, n);
  }
  if (index.at("latest").isNumber()) latest_ = std::max(latest_, static_cast<int>(index.at("latest").number));
}

std::optional<Bytes> SharedParts::tile(const std::string& key) {
  const auto h = holders_.find(key);
  if (h != holders_.end())
    // (the newest part that holds it and is there – as 1.7.7 takes the newest holder)
    for (auto it = h->second.rbegin(); it != h->second.rend(); ++it) {
      auto e = entries_.find(*it);
      if (e == entries_.end()) e = entries_.emplace(*it, list_(files_[*it].second)).first;
      if (!e->second) continue;
      const auto at = e->second->find(key);
      if (at == e->second->end()) continue;
      std::optional<Bytes> b = read_(files_[*it].second, at->second.offset, at->second.size);
      if (!b) continue;
      found++;
      return b;
    }
  missing++;
  return std::nullopt;
}

std::map<std::string, SharedEntry> tarEntries(const Bytes& tar) {
  std::map<std::string, SharedEntry> out;
  try {
    TarIndexer ix([&](const TarIndexEntry& e) { out[e.path] = SharedEntry{e.offset, e.size}; });
    ix.push(tar);
  } catch (const TarError&) {
    // (what was read before the fault stays)
  }
  return out;
}

#ifndef __EMSCRIPTEN__
std::shared_ptr<SharedParts> sharedPartsOnDisk(const std::string& dir0, std::string* why) {
  std::string dir = dir0;
  while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
  std::ifstream in(dir + "/index.json", std::ios::binary);
  Json index;
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (!in.good() && text.empty()) {
    if (why) *why = dir + "/index.json cannot be read";
    return nullptr;
  }
  if (!Json::parse(text, index) || !index.at("files").isArray()) {
    if (why) *why = dir + "/index.json is not map-assets' index (no files)";
    return nullptr;
  }
  // (a part is walked once, when the first of its tiles is asked for)
  SharedParts::ListFn list = [dir](const std::string& file) -> std::optional<std::map<std::string, SharedEntry>> {
    std::ifstream f(dir + "/" + file, std::ios::binary);
    if (!f) return std::nullopt;
    std::map<std::string, SharedEntry> out;
    // (TarIndexer wants every byte: the part is streamed through it in pieces of 1 MB, nothing of it kept)
    try {
      TarIndexer ix([&](const TarIndexEntry& e) { out[e.path] = SharedEntry{e.offset, e.size}; });
      std::vector<uint8_t> chunk(1 << 20);
      while (!ix.ended) {
        f.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        const std::streamsize got = f.gcount();
        if (got <= 0) break;
        ix.push(chunk.data(), static_cast<size_t>(got));
      }
    } catch (const TarError&) {
    }
    return out;
  };
  SharedParts::ReadFn read = [dir](const std::string& file, double offset, double size) -> std::optional<Bytes> {
    std::ifstream f(dir + "/" + file, std::ios::binary);
    if (!f) return std::nullopt;
    f.seekg(static_cast<std::streamoff>(offset));
    Bytes b(static_cast<size_t>(size));
    if (!f.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(b.size()))) return std::nullopt;
    return b;
  };
  return std::make_shared<SharedParts>(index, std::move(list), std::move(read));
}
#endif

std::shared_ptr<SharedParts> sharedPartsInMemory(const Json& index, std::map<std::string, Bytes> tars0) {
  auto tars = std::make_shared<std::map<std::string, Bytes>>(std::move(tars0));
  SharedParts::ListFn list = [tars](const std::string& file) -> std::optional<std::map<std::string, SharedEntry>> {
    const auto it = tars->find(file);
    if (it == tars->end()) return std::nullopt;
    return tarEntries(it->second);
  };
  SharedParts::ReadFn read = [tars](const std::string& file, double offset, double size) -> std::optional<Bytes> {
    const auto it = tars->find(file);
    if (it == tars->end() || offset < 0 || offset + size > static_cast<double>(it->second.size())) return std::nullopt;
    return Bytes(it->second.begin() + static_cast<long>(offset), it->second.begin() + static_cast<long>(offset + size));
  };
  return std::make_shared<SharedParts>(index, std::move(list), std::move(read));
}

Task<std::optional<Bytes>> SharedPartsFiles::bytes(std::string path) {
  std::optional<Bytes> own = co_await base_->bytes(path);
  if (own) co_return own;
  const std::string key = tileKeyOfPath(path);
  if (key.empty() || !parts_) co_return std::nullopt;
  std::optional<Bytes> b = parts_->tile(key);
  // (as every MapFiles answers: gunzipped where it is gzipped)
  if (b && plat::isGzip(*b)) b = plat::gunzip(*b);
  co_return b;
}

Json assetsIndexEntry(int n, const std::string& file, const std::string& type, const std::vector<std::string>& tiles, const std::string& region) {
  Json e = Json::makeObject();
  e.set("n", n);
  e.set("file", file);
  e.set("type", type.empty() ? std::string("modified") : type);
  e.set("codec", "gzip");
  Json t = Json::makeArray();
  for (const std::string& k : tiles) t.push(k);
  e.set("tiles", std::move(t));
  // (1.7.7 reads n, file, type, codec, tiles, maps – `region` is the port's, for the admin and the tools)
  if (!region.empty()) e.set("region", region);
  return e;
}

Json partRangeIndex(const Bytes& tar, const std::string& file, const std::string& type) {
  Json tiles = Json::makeObject();
  for (const auto& [path, at] : tarEntries(tar)) {
    if (!isTileKey(path)) continue;
    Json p = Json::makeArray();
    p.push(at.offset);
    p.push(at.size);
    tiles.set(path, std::move(p));
  }
  Json j = Json::makeObject();
  j.set("file", file);
  j.set("bytes", static_cast<double>(tar.size()));
  j.set("type", type.empty() ? std::string("modified") : type);
  j.set("codec", "gzip");
  j.set("tiles", std::move(tiles));
  return j;
}

bool enterRegionPart(Json& index, Json& regions, const Json& entry, const std::string& region, std::string* why) {
  const auto fail = [&](std::string w) {
    if (why) *why = std::move(w);
    return false;
  };
  if (!index.isObject() || !index.at("files").isArray()) return fail("map-assets' index.json has no files");
  if (!regions.isObject() || !regions.at("regions").isArray()) return fail("regions.json has no regions");
  Json* r = nullptr;
  for (Json& e : regions.object["regions"].array)
    if (e.at("id").asStr() == region) r = &e;
  if (!r) return fail("regions.json has no region \"" + region + "\"");
  const double n = entry.at("n").asNum();
  const std::string file = entry.at("file").asStr();
  Json& files = index.object["files"];
  std::erase_if(files.array, [&](const Json& f) { return f.at("n").asNum() == n; });
  files.push(entry);
  index.set("latest", n);
  Json tiles = r->at("tiles").isArray() ? r->at("tiles") : Json::makeArray();
  if (std::none_of(tiles.array.begin(), tiles.array.end(), [&](const Json& t) { return t.asStr() == file; })) tiles.push(file);
  r->set("tiles", std::move(tiles));
  return true;
}

}  // namespace fs
