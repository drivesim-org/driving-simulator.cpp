// SPDX-License-Identifier: AGPL-3.0-only
// 2.5 (lane nm – G2): a new map shared, opened, sent, taken away (see newmap.h).
#include "editor/mapshare.h"

#include <algorithm>

#include "editor/session.h"
#include "patch/refresh.h"

namespace fs::ed {

namespace {

Task<plat::Response> ask(const patch::PatchFetch& fetch, plat::Request req) { return fetch ? fetch(std::move(req)) : plat::fetch(std::move(req)); }

}  // namespace

std::string newMapShareId(const NewMapSpec& m) { return "map-" + (m.id.rfind("m-", 0) == 0 ? m.id.substr(2) : m.id); }

std::shared_ptr<patch::PatchDoc> newMapShare(const NewMapSpec& m, const patch::PatchStore& store, std::shared_ptr<const patch::PatchDoc> session, const std::string& game) {
  const std::string region = newMapRegion(m.id);
  std::vector<std::shared_ptr<const patch::PatchDoc>> docs;
  // (the store's list is the newest first: in the order they were made, as they apply)
  for (size_t i = store.list.size(); i-- > 0;) {
    const patch::StoredPatch& p = store.list[i];
    if (p.region != region || !p.on) continue;
    if (std::shared_ptr<patch::PatchDoc> d = store.get(p.id)) docs.push_back(std::move(d));
  }
  if (session && !session->ops.empty()) docs.push_back(std::move(session));
  std::shared_ptr<patch::PatchDoc> doc = docs.size() == 1 ? std::make_shared<patch::PatchDoc>(*docs[0]) : patch::mergePatches(docs, m.name);
  if (!doc) {
    // (nothing built yet: the map alone)
    doc = std::make_shared<patch::PatchDoc>();
    doc->created = patch::patchTime(plat::dateMs());
    doc->licence = "CC0-1.0";
  }
  doc->id = newMapShareId(m);
  doc->title = m.name;
  if (!game.empty()) doc->game = std::max(doc->game, game);
  doc->base.clear();
  doc->base.push_back(patch::Base{.region = region, .generated = m.created, .patched = ""});
  if (!doc->more.isObject()) doc->more = Json::makeObject();
  doc->more.object.erase("merged");
  doc->more.set("map", newMapJson(m));
  patch::describe(*doc);
  return doc;
}

std::optional<NewMapSpec> newMapOf(const patch::PatchDoc& doc) {
  NewMapSpec m;
  if (!doc.more.isObject() || !newMapFromJson(doc.more.at("map"), m)) return std::nullopt;
  return m;
}

std::string newMapFileName(const NewMapSpec& m, const patch::PatchDoc& doc) {
  std::string name;
  for (const char c : m.name) {
    const unsigned char u = static_cast<unsigned char>(c);
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || u >= 0x80) name += c;
    else if (!name.empty() && name.back() != '-') name += '-';
    if (name.size() >= 40) break;
  }
  while (!name.empty() && name.back() == '-') name.pop_back();
  if (name.empty()) name = m.id;
  return "fahrsim-map-" + name + patch::patchFileEnding(doc);
}

Bytes newMapFile(const NewMapSpec& m, const patch::PatchDoc& doc) {
  (void)m;
  return patch::patchFile(doc);
}

std::string importNewMap(const Bytes& file, patch::PatchStore& store, std::string* why) {
  patch::PatchDoc doc;
  if (!patch::readPatch(file, doc)) {
    if (why) *why = "not-patch";
    return "";
  }
  const std::optional<NewMapSpec> m = newMapOf(doc);
  if (!m) {
    if (why) *why = "not-map";
    return "";
  }
  if (!saveNewMap(*m)) {
    if (why) *why = "full";
    return "";
  }
  // (its patch as the patch manager's import keeps one – its assets into the library –, under the map's region; a map
  //  opened again: the patch it came with is replaced, what the player built on it besides stays.  A map with nothing
  //  built on it has no patch to keep.)
  if (!doc.ops.empty() && store.import(file, newMapRegion(m->id)).empty()) {
    if (why) *why = "full";
    return "";
  }
  return m->id;
}

// --- 2.6 lane x: several players' maps made one ---
std::optional<NewMapSpec> mergeNewMapFile(const NewMapSpec& into, const Bytes& file, patch::PatchStore& store, std::string* why) {
  patch::PatchDoc doc;
  if (!patch::readPatch(file, doc)) {
    if (why) *why = "not-patch";
    return std::nullopt;
  }
  const std::optional<NewMapSpec> other = newMapOf(doc);
  if (!other) {
    if (why) *why = "not-map";
    return std::nullopt;
  }
  if (other->id == into.id) {
    if (why) *why = "same";
    return std::nullopt;
  }
  const NewMapSpec merged = mergeNewMaps(into, *other);
  if (!doc.ops.empty()) {
    doc.id = "merged-" + (other->id.rfind("m-", 0) == 0 ? other->id.substr(2) : other->id);
    doc.base.clear();
    doc.base.push_back(patch::Base{newMapRegion(into.id), into.created, ""});
    doc.more.object.erase("map");
    if (store.import(patch::patchFile(doc), newMapRegion(into.id)).empty()) {
      if (why) *why = "full";
      return std::nullopt;
    }
  }
  if (!saveNewMap(merged)) {
    if (why) *why = "full";
    return std::nullopt;
  }
  return merged;
}
// --- 2.6 lane x: end ---

void removeNewMapAll(const std::string& id, patch::PatchStore& store) {
  const std::string region = newMapRegion(id);
  std::vector<std::string> gone;
  for (const patch::StoredPatch& p : store.list)
    if (p.region == region) gone.push_back(p.id);
  for (const std::string& p : gone) store.remove(p);
  // (the work in progress, if it is of this map)
  if (const std::optional<std::string> text = plat::localStorage().getItem(SESSION_KEY)) {
    Json j;
    if (Json::parse(*text, j) && j.isObject() && j.at("region").asStr() == region) Session::forget();
  }
  removeNewMap(id);
}

Task<patch::PatchSent> sendNewMap(std::shared_ptr<const patch::PatchDoc> doc, std::string region, std::string server, std::string token, patch::PatchFetch fetch) {
  patch::PatchSent out;
  if (!doc || server.empty()) {
    out.unsupported = true;
    co_return out;
  }
  const patch::PatchServer info = co_await patch::askPatchServer(server, fetch);
  if (!info.takes) {
    out.unsupported = true;
    co_return out;
  }
  if (info.maxBytes > 0 && static_cast<double>(patch::patchFile(*doc).size()) > info.maxBytes) {
    out.status = 413;
    out.error = "too_large";
    co_return out;
  }
  const plat::Response res = co_await ask(fetch, patch::patchUploadRequest(*doc, region, server, token));
  out.status = res.status;
  Json j;
  const bool parsed = Json::parse(res.text(), j) && j.isObject();
  if (res.ok() && parsed && j.at("patch").isObject()) {
    out.ok = true;
    out.state = j.at("patch").at("state").asStr();
  } else {
    out.error = parsed ? j.at("error").asStr() : std::string();
  }
  co_return out;
}

}  // namespace fs::ed
