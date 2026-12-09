// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/store_upload.h"

#include <algorithm>

#include "core/js.h"

namespace fs::patch {

namespace {

const char* const API = "/api/v1";

Task<plat::Response> ask(const PatchFetch& fetch, plat::Request req) { return fetch ? fetch(std::move(req)) : plat::fetch(std::move(req)); }

void append(Bytes& to, const std::string& text) { to.insert(to.end(), text.begin(), text.end()); }

}  // namespace

Task<PatchServer> askPatchServer(std::string server, PatchFetch fetch) {
  PatchServer out;
  if (server.empty()) co_return out;
  plat::Request info;
  info.url = server + API + "/info";
  info.cache = "no-store";
  const plat::Response res = co_await ask(fetch, std::move(info));
  Json j;
  if (!res.ok() || !Json::parse(res.text(), j) || !j.isObject()) co_return out;
  out.reached = true;
  // (features are discovered, never assumed – the server's PROTOCOL.md)
  if (j.at("capabilities").isArray())
    for (const Json& c : j.at("capabilities").array)
      if (c.isString() && c.str == "patches") out.takes = true;
  out.maxBytes = j.at("limits").at("patchBytes").asNum();
  if (j.at("patchLicences").isArray())
    for (const Json& l : j.at("patchLicences").array)
      if (l.isString()) out.licences.push_back(l.str);
  co_return out;
}

plat::Request patchUploadRequest(const PatchDoc& doc, const std::string& region, const std::string& server, const std::string& token) {
  const Bytes file = patchFile(doc);
  Json meta = Json::makeObject();
  meta.set("id", Json(doc.id));
  meta.set("title", Json(doc.title));
  meta.set("region", Json(region));
  meta.set("game", Json(doc.game));
  meta.set("licence", Json(doc.licence));
  meta.set("ops", Json(static_cast<double>(doc.ops.size())));
  meta.set("bytes", Json(static_cast<double>(file.size())));
  // (a line that is in neither part: the id has only letters, digits, '-' and '_', and the file does not begin a line with dashes and it)
  const std::string boundary = "----fahrsim-" + doc.id + "-7MA4YWxkTrZu0gW";
  plat::Request req;
  req.url = server + API + "/patches";
  req.method = "POST";
  req.headers.push_back({"Content-Type", "multipart/form-data; boundary=" + boundary});
  if (!token.empty()) req.headers.push_back({"Authorization", "Bearer " + token});
  req.cache = "no-store";
  append(req.body, "--" + boundary + "\r\nContent-Disposition: form-data; name=\"meta\"\r\nContent-Type: application/json\r\n\r\n" + meta.stringify() + "\r\n");
  append(req.body, "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"" + doc.id + patchFileEnding(doc) +
                       "\"\r\nContent-Type: application/octet-stream\r\n\r\n");
  req.body.insert(req.body.end(), file.begin(), file.end());
  append(req.body, "\r\n--" + boundary + "--\r\n");
  return req;
}

PatchDoc withoutOwnNotes(const PatchDoc& doc) {
  std::vector<std::string> own;
  for (const Op& o : doc.ops)
    if (o.op == "content" && o.k == "note" && o.v.at("own").isBool() && o.v.at("own").boolean) own.push_back(doc.id + ":" + o.id);
  if (own.empty()) return doc;
  PatchDoc out = doc;
  out.ops.clear();
  for (const Op& o : doc.ops) {
    if (o.op == "content" && o.k == "note" && o.v.at("own").isBool() && o.v.at("own").boolean) continue;
    if (o.op == "del" && o.t.k == "note" && std::find(own.begin(), own.end(), o.t.p) != own.end()) continue;
    out.ops.push_back(o);
  }
  describe(out);
  return out;
}

std::vector<std::string> notDerivable(const PatchDoc& doc) {
  std::vector<std::string> out;
  if (!doc.sources.isArray()) return out;
  for (const Json& s : doc.sources.array) {
    if (!s.isObject() || !s.at("derive").isBool() || s.at("derive").boolean) continue;
    const std::string id = s.at("id").asStr();
    bool used = false;
    for (const Op& o : doc.ops) used = used || (!id.empty() && o.src == id);
    if (!used) continue;
    const std::string name = s.at("name").asStr();
    out.push_back(name.empty() ? id : name);
  }
  return out;
}

Task<PatchSent> sendPatch(std::shared_ptr<PatchStore> store, std::string id, std::string server, std::string token, PatchFetch fetch) {
  PatchSent out;
  if (!store || server.empty()) {
    out.unsupported = true;
    co_return out;
  }
  // (2.6 lane x: traced from a source that does not allow deriving map data – it does not leave the device)
  if (const std::shared_ptr<PatchDoc> mine = store->get(id)) {
    const std::vector<std::string> from = notDerivable(*mine);
    if (!from.empty()) {
      out.error = "not_derivable";
      out.detail = from[0];
      co_return out;
    }
  }
  const PatchServer info = co_await askPatchServer(server, fetch);
  if (!info.takes) {
    out.unsupported = true;
    co_return out;
  }
  const std::shared_ptr<PatchDoc> doc = store->get(id);
  const StoredPatch* have = store->byId(id);
  if (!doc || !have) {
    out.error = "gone";
    co_return out;
  }
  const std::string region = have->region;
  if (info.maxBytes > 0 && static_cast<double>(patchFile(withoutOwnNotes(*doc)).size()) > info.maxBytes) {
    out.status = 413;
    out.error = "too_large";
    co_return out;
  }
  // (2.6 lane x: the notes that are to the player alone stay here)
  const plat::Response res = co_await ask(fetch, patchUploadRequest(withoutOwnNotes(*doc), region, server, token));
  out.status = res.status;
  Json j;
  const bool parsed = Json::parse(res.text(), j) && j.isObject();
  if (res.ok() && parsed && j.at("patch").isObject()) {
    out.ok = true;
    out.state = j.at("patch").at("state").asStr();
    // (changed while the answer came: what was sent is not what is kept now)
    const std::shared_ptr<PatchDoc> now = store->get(id);
    if (now && patchText(*now) == patchText(*doc)) store->markSent(id, out.state);
  } else {
    out.error = parsed ? j.at("error").asStr() : std::string();
  }
  co_return out;
}

Task<int> refreshPatchStates(std::shared_ptr<PatchStore> store, std::string server, std::string token, PatchFetch fetch) {
  int changed = 0;
  if (!store || server.empty()) co_return changed;
  bool any = false;
  for (const StoredPatch& p : store->list) any = any || p.sent;
  if (!any) co_return changed;
  const auto take = [&](const Json& list, const char* fixed) {
    if (!list.isArray()) return;
    for (const Json& e : list.array) {
      const std::string id = e.at("id").asStr();
      const std::string state = fixed ? std::string(fixed) : e.at("state").asStr();
      const StoredPatch* p = store->byId(id);
      if (!p || !p->sent || state.empty()) continue;
      // (G4: the own list carries the admin's note as well – the applied list does not)
      const bool hasNote = !fixed && e.at("note").isString();
      const std::string note = hasNote ? e.at("note").str : p->note;
      if (p->state == state && p->note == note) continue;
      store->markSent(id, state, &note);
      changed++;
    }
  };
  if (!token.empty()) {
    plat::Request req;
    req.url = server + API + "/patches?mine=1";
    req.headers.push_back({"Authorization", "Bearer " + token});
    req.cache = "no-store";
    const plat::Response res = co_await ask(fetch, std::move(req));
    Json j;
    if (res.ok() && Json::parse(res.text(), j)) take(j.at("patches"), nullptr);
  }
  plat::Request req;
  req.url = server + API + "/patches/applied";
  req.cache = "no-store";
  const plat::Response res = co_await ask(fetch, std::move(req));
  Json j;
  if (res.ok() && Json::parse(res.text(), j)) take(j.at("patches"), "applied");
  co_return changed;
}

// --- G4: the credits ---

std::vector<AppliedPatch> parseApplied(const Json& j) {
  std::vector<AppliedPatch> out;
  const Json& list = j.at("patches");
  if (!list.isArray()) return out;
  for (const Json& e : list.array) {
    if (!e.isObject() || !validPatchId(e.at("id").asStr())) continue;
    AppliedPatch a;
    a.id = e.at("id").str;
    a.title = e.at("title").asStr();
    a.author = e.at("author").asStr();
    a.accountName = e.at("accountName").asStr();
    a.region = e.at("region").asStr();
    a.updated = e.at("updated").asStr();
    out.push_back(std::move(a));
  }
  return out;
}

Task<std::optional<std::vector<AppliedPatch>>> appliedPatches(std::string server, std::string region, PatchFetch fetch) {
  if (server.empty()) co_return std::nullopt;
  plat::Request req;
  req.url = server + API + "/patches/applied?region=" + encodeURIComponent(region);
  req.cache = "no-store";
  const plat::Response res = co_await ask(fetch, std::move(req));
  Json j;
  if (!res.ok() || !Json::parse(res.text(), j) || !j.isObject()) co_return std::nullopt;
  co_return parseApplied(j);
}

std::string creditName(const AppliedPatch& a) { return !trim(a.author).empty() ? trim(a.author) : trim(a.accountName); }

std::vector<Credit> credits(const std::vector<AppliedPatch>& list) {
  std::vector<Credit> out;
  for (const AppliedPatch& a : list) {
    const std::string who = creditName(a);
    Credit* c = nullptr;
    for (Credit& x : out)
      if (x.name == who) c = &x;
    if (!c) {
      out.push_back(Credit{who, {}});
      c = &out.back();
    }
    c->titles.push_back(a.title.empty() ? a.id : a.title);
  }
  // (named ones first, by how much they gave, then by name; the patches without a name last)
  std::stable_sort(out.begin(), out.end(), [](const Credit& a, const Credit& b) {
    if (a.name.empty() != b.name.empty()) return b.name.empty();
    if (a.titles.size() != b.titles.size()) return a.titles.size() > b.titles.size();
    return a.name < b.name;
  });
  return out;
}

}  // namespace fs::patch
