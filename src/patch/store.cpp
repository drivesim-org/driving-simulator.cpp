// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/store.h"

#include "patch/assets.h"

#include "platform/plat.h"

namespace fs::patch {

PatchStore::PatchStore(bool load) {
  if (!load) return;
  const std::optional<std::string> text = plat::localStorage().getItem(STORE_LIST_KEY);
  Json j;
  if (!text || !Json::parse(*text, j) || !j.isArray()) return;
  for (const Json& e : j.array) {
    StoredPatch p;
    p.id = e.at("id").asStr();
    if (!validPatchId(p.id)) continue;
    p.title = e.at("title").asStr();
    p.created = e.at("created").asStr();
    p.region = e.at("region").asStr();
    p.ops = e.at("ops").isNumber() ? static_cast<int>(e.at("ops").number) : 0;
    p.on = !e.at("on").isBool() || e.at("on").boolean;
    p.sent = e.at("sent").isBool() && e.at("sent").boolean;
    p.state = e.at("state").asStr();
    p.note = e.at("note").asStr();
    p.review = e.at("review").isBool() && e.at("review").boolean;
    list.push_back(std::move(p));
  }
}

bool PatchStore::saveList() const {
  Json a = Json::makeArray();
  for (const StoredPatch& p : list) {
    Json e = Json::makeObject();
    e.set("id", Json(p.id));
    e.set("title", Json(p.title));
    e.set("created", Json(p.created));
    e.set("region", Json(p.region));
    e.set("ops", Json(p.ops));
    e.set("on", Json(p.on));
    if (p.sent) e.set("sent", Json(true));
    if (!p.state.empty()) e.set("state", Json(p.state));
    if (!p.note.empty()) e.set("note", Json(p.note));
    if (p.review) e.set("review", Json(true));
    a.push(std::move(e));
  }
  return plat::localStorage().setItem(STORE_LIST_KEY, a.stringify());
}

bool PatchStore::put(const PatchDoc& doc, const std::string& region) {
  if (!validPatchId(doc.id) || !doc.sections.empty()) return false;
  const std::string text = patchText(doc);
  if (text.size() > STORE_MAX_BYTES) return false;
  // (kept again exactly as it is: what is known of its sending stays true)
  const std::optional<std::string> before = plat::localStorage().getItem(STORE_PATCH_KEY + doc.id);
  const bool same = before && *before == text;
  if (!plat::localStorage().setItem(STORE_PATCH_KEY + doc.id, text)) return false;
  StoredPatch p;
  p.id = doc.id;
  p.title = doc.title;
  p.created = doc.created;
  p.region = region;
  p.ops = static_cast<int>(doc.ops.size());
  bool have = false;
  for (StoredPatch& old : list) {
    if (old.id != doc.id) continue;
    p.on = old.on;
    if (same) {
      p.sent = old.sent;
      p.state = old.state;
      p.note = old.note;
      p.review = old.review;
    }
    old = p;
    have = true;
  }
  if (!have) list.push_back(p);
  return saveList();
}

std::shared_ptr<PatchDoc> PatchStore::get(const std::string& id) const {
  const std::optional<std::string> text = plat::localStorage().getItem(STORE_PATCH_KEY + id);
  if (!text) return nullptr;
  auto doc = std::make_shared<PatchDoc>();
  if (!parsePatch(*text, *doc)) return nullptr;
  return doc;
}

bool PatchStore::remove(const std::string& id) {
  for (size_t i = 0; i < list.size(); i++) {
    if (list[i].id != id) continue;
    list.erase(list.begin() + static_cast<long>(i));
    plat::localStorage().removeItem(STORE_PATCH_KEY + id);
    saveList();
    return true;
  }
  return false;
}

bool PatchStore::setOn(const std::string& id, bool on) {
  for (StoredPatch& p : list) {
    if (p.id != id) continue;
    p.on = on;
    return saveList();
  }
  return false;
}

bool PatchStore::rename(const std::string& id, const std::string& title) {
  std::shared_ptr<PatchDoc> doc = get(id);
  const StoredPatch* have = byId(id);
  if (!doc || !have) return false;
  if (doc->title == title) return true;
  doc->title = title;
  return put(*doc, std::string(have->region));
}

bool PatchStore::markSent(const std::string& id, const std::string& state, const std::string* note) {
  for (StoredPatch& p : list) {
    if (p.id != id) continue;
    p.sent = true;
    p.state = state;
    if (note) p.note = *note;
    return saveList();
  }
  return false;
}

bool PatchStore::markReview(const std::string& id) {
  for (StoredPatch& p : list) {
    if (p.id != id) continue;
    p.review = true;
    return saveList();
  }
  return false;
}

std::string PatchStore::import(const Bytes& file, const std::string& region, std::string* why) {
  PatchDoc doc;
  if (!readPatch(file, doc, why)) return "";
  // (B4: the bytes of its assets go into the device's library – kept once, apart from the patch)
  takeAssets(doc, true, why);
  if (!doc.sections.empty()) {
    if (why) *why = "a patch with binary sections cannot be kept on this device yet";
    return "";
  }
  if (doc.ops.empty()) {
    if (why) *why = "a patch that changes nothing";
    return "";
  }
  describe(doc);
  // (it belongs to the map it was made on, where it says which)
  if (!put(doc, doc.base.empty() ? region : doc.base[0].region)) {
    if (why) *why = "the patch could not be kept on this device (too large, or the store is full)";
    return "";
  }
  setOn(doc.id, true);
  return doc.id;
}

const StoredPatch* PatchStore::byId(const std::string& id) const {
  for (const StoredPatch& p : list)
    if (p.id == id) return &p;
  return nullptr;
}

void PatchStore::addTo(PatchSet& set, const std::string& region) const {
  for (const StoredPatch& p : list) {
    if (!p.on || p.region != region) continue;
    if (std::shared_ptr<PatchDoc> doc = get(p.id)) set.add(std::move(doc), true);
  }
}

}  // namespace fs::patch
