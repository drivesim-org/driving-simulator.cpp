// SPDX-License-Identifier: AGPL-3.0-only
#include "net/patchreview.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "patch/refresh.h"

namespace fs::net {

namespace {

std::string text(const Json& j) { return j.isString() ? j.str : std::string(); }

}  // namespace

std::optional<ServerPatch> parseServerPatch(const Json& j) {
  if (!j.isObject() || !j.at("id").isString() || !patch::validPatchId(j.at("id").str)) return std::nullopt;
  ServerPatch p;
  p.id = j.at("id").str;
  p.title = text(j.at("title"));
  p.author = text(j.at("author"));
  p.accountName = text(j.at("accountName"));
  p.region = text(j.at("region"));
  p.game = text(j.at("game"));
  p.licence = text(j.at("licence"));
  p.ops = j.at("ops").isNumber() ? static_cast<int>(j.at("ops").number) : 0;
  const Json& b = j.at("box");
  if (b.isArray() && b.array.size() == 4 && std::all_of(b.array.begin(), b.array.end(), [](const Json& x) { return x.isNumber() && std::isfinite(x.number); }))
    p.box = std::array<double, 4>{b.array[0].number, b.array[1].number, b.array[2].number, b.array[3].number};
  p.bytes = j.at("bytes").isNumber() ? j.at("bytes").number : 0;
  p.revision = j.at("revision").isNumber() ? static_cast<int>(j.at("revision").number) : 1;
  p.state = text(j.at("state"));
  p.note = text(j.at("note"));
  p.created = text(j.at("created"));
  p.updated = text(j.at("updated"));
  return p;
}

Task<PatchQueue> reviewList(ServerClient& c, std::string state, std::string region, int limit) {
  std::string q = "/patches?limit=" + std::to_string(std::clamp(limit, 1, 1000));
  if (!state.empty()) q += "&state=" + encodeURIComponent(state);
  if (!region.empty()) q += "&region=" + encodeURIComponent(region);
  RequestOptions o;
  o.retries = 2;
  const Json r = co_await c.request("GET", q, Json(), o);
  PatchQueue out;
  if (r.at("patches").isArray())
    for (const Json& e : r.at("patches").array)
      if (std::optional<ServerPatch> p = parseServerPatch(e)) out.patches.push_back(std::move(*p));
  out.total = r.at("total").isNumber() ? static_cast<int>(r.at("total").number) : static_cast<int>(out.patches.size());
  co_return out;
}

Task<Bytes> reviewFile(ServerClient& c, std::string id) {
  RequestOptions o;
  o.blob = true;
  o.retries = 2;
  o.timeout = 60000;
  const Json r = co_await c.request("GET", "/patches/" + encodeURIComponent(id) + "/file", Json(), o);
  co_return Bytes(r.str.begin(), r.str.end());
}

Task<std::optional<ServerReport>> reviewReport(ServerClient& c, std::string id, std::string map) {
  std::optional<ServerReport> out;
  std::optional<ServerError> failed;
  try {
    const Json r = co_await c.request("GET", "/patches/" + encodeURIComponent(id) + "/report" + (map.empty() ? std::string() : "?map=" + encodeURIComponent(map)));
    ServerReport rep;
    rep.text = text(r.at("report"));
    rep.map = text(r.at("map"));
    rep.created = text(r.at("created"));
    out = std::move(rep);
  } catch (const ServerError& e) {
    failed = e;
  }
  // (none stored: the server says 404)
  if (failed && failed->status != 404) throw *failed;
  co_return out;
}

Task<ServerPatch> reviewDecide(ServerClient& c, std::string id, std::optional<std::string> state, std::optional<std::string> note) {
  Json b = Json::makeObject();
  if (state) b.set("state", Json(*state));
  if (note) b.set("note", Json(note->substr(0, PATCH_NOTE_MAX)));
  const Json r = co_await c.request("PATCH", "/patches/" + encodeURIComponent(id), b);
  std::optional<ServerPatch> p = parseServerPatch(r.at("patch"));
  if (!p) throw ServerError(0, "bad_answer", "The server sent no patch");
  co_return std::move(*p);
}

Task<void> reviewDelete(ServerClient& c, std::string id) { co_await c.request("DELETE", "/patches/" + encodeURIComponent(id)); }

std::shared_ptr<patch::PatchDoc> mergeFiles(const std::vector<Bytes>& files, const std::string& title, std::vector<std::string>* notes, std::string* why) {
  std::vector<std::shared_ptr<const patch::PatchDoc>> docs;
  for (const Bytes& f : files) {
    auto d = std::make_shared<patch::PatchDoc>();
    if (!patch::readPatch(f, *d, why)) return nullptr;
    docs.push_back(std::move(d));
  }
  if (docs.size() < 2) {
    if (why) *why = "two patches or more are merged";
    return nullptr;
  }
  return patch::mergePatches(docs, title, notes);
}

std::string reviewFileName(const patch::PatchDoc& doc, const std::string& region) {
  return "fahrsim-" + (region.empty() ? std::string("map") : region) + "-" + doc.id + patch::patchFileEnding(doc);
}

}  // namespace fs::net
