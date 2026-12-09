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

// --- 2.6 lane x ---

std::string reportOf(const patch::Loaded& l) {
  std::string out;
  if (!l.doc) return out;
  int n[6] = {0, 0, 0, 0, 0, 0};
  for (size_t i = 0; i < l.report.size() && i < l.doc->ops.size(); i++) {
    const patch::OpReport& r = l.report[i];
    n[static_cast<int>(r.state)]++;
    if (r.state == patch::OpState::Applied || r.state == patch::OpState::Pending) continue;
    const patch::Op& o = l.doc->ops[i];
    const std::string& kind = !o.t.empty() ? o.t.k : o.k;
    out += l.doc->id + " #" + std::to_string(i) + " " + o.op + " " + kind + ": " + patch::opStateName(r.state) + (r.why.empty() ? "" : " – " + r.why) + "\n";
  }
  out += l.doc->id + " \"" + l.doc->title + "\": " + std::to_string(l.report.size()) + " operations";
  for (const patch::OpState s : {patch::OpState::Applied, patch::OpState::Obsolete, patch::OpState::Conflict, patch::OpState::Orphaned, patch::OpState::Unsupported, patch::OpState::Pending})
    if (n[static_cast<int>(s)]) out += std::string(", ") + std::to_string(n[static_cast<int>(s)]) + " " + patch::opStateName(s);
  out += "\n";
  return out;
}

Task<void> reviewStoreReport(ServerClient& c, std::string id, std::string map, std::string text) {
  RequestOptions o;
  o.raw = Bytes(text.begin(), text.end());
  o.rawType = "text/plain; charset=utf-8";
  co_await c.request("PUT", "/patches/" + encodeURIComponent(id) + "/report?map=" + encodeURIComponent(map), Json(), o);
}

bool patchNear(const ServerPatch& p, double x, double z, double r) {
  if (!p.box) return false;
  const std::array<double, 4>& b = *p.box;
  return x >= b[0] - r && x <= b[2] + r && z >= b[1] - r && z <= b[3] + r;
}

// --- 2.6 lane x: end ---

}  // namespace fs::net
