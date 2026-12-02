// SPDX-License-Identifier: AGPL-3.0-only
// LINK: patch world core platform geo
/**
 * The player's patches on the device and their way to the server (docs/EDITOR.md 3.7, 4.11; lane C, S5):
 *
 *  - the list keeps whether a patch was sent; a change makes it unsent, keeping it again as it is does not;
 *  - rename (in the list and in the patch), import from a file (JSON, container; what is no patch is refused);
 *  - sending: the server is asked whether it takes patches (GET /info), the upload is multipart with `meta`
 *    and `file` – the file byte for byte what the device keeps –, the answer marks the patch as sent;
 *    a server without the capability, a refusal, no answer;
 *  - the states the server gives the player's patches later;
 *  - a region's entry in regions.json lists patches (world/regions.h).
 */
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "patch/store.h"
#include "patch/store_upload.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "world/regions.h"

using namespace fs;
using namespace fs::patch;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

PatchDoc docOf(const std::string& id, double limit) {
  PatchDoc d;
  d.id = id;
  d.title = "Schulstraße";
  d.created = "2026-12-02T18:30:00Z";
  d.game = "2.2.0";
  d.licence = "CC0-1.0";
  d.base.push_back(Base{"kassel", "2026-11-12T10:00:00Z", ""});
  Op o;
  o.op = "set";
  o.t.k = "edge";
  o.t.n = 12;
  o.t.at = {120, -300, 150, -300, 180, -300};
  o.v = Json::makeObject();
  o.v.set("mf", Json(limit));
  o.was = Json::makeObject();
  o.was.set("mf", Json(50));
  d.ops.push_back(o);
  describe(d);
  return d;
}

void forget() {
  for (const StoredPatch& p : PatchStore().list) plat::localStorage().removeItem(STORE_PATCH_KEY + p.id);
  plat::localStorage().removeItem(STORE_LIST_KEY);
}

size_t find(const Bytes& in, const std::string& what, size_t from = 0) {
  const std::string s(in.begin(), in.end());
  return s.find(what, from);
}

void storeKeeps() {
  forget();
  PatchStore store;
  const PatchDoc d = docOf("p-store0000000001", 30);
  CHECK(store.put(d, "kassel") && store.list.size() == 1 && !store.list[0].sent && store.list[0].state.empty(), "kept, not sent");
  CHECK(store.markSent(d.id, "new") && store.byId(d.id)->sent, "marked as sent");
  CHECK(store.put(d, "kassel") && store.byId(d.id)->sent && store.byId(d.id)->state == "new", "kept again as it is: still sent");
  {
    const PatchStore again;
    CHECK(again.list.size() == 1 && again.list[0].sent && again.list[0].state == "new", "the list on the device says so");
  }
  CHECK(store.rename(d.id, "Schulstraße, Tempo 30") && store.byId(d.id)->title == "Schulstraße, Tempo 30" && store.get(d.id)->title == "Schulstraße, Tempo 30", "renamed in the list and in the patch");
  CHECK(!store.byId(d.id)->sent && store.byId(d.id)->state.empty(), "another title: not what was sent");
  CHECK(store.rename(d.id, "Schulstraße, Tempo 30") && !store.rename("p-nosuchpatch0000", "x"), "the same name again; none of that id");
  store.markSent(d.id, "accepted");
  CHECK(store.put(docOf(d.id, 20), "kassel") && !store.byId(d.id)->sent, "changed: unsent again");
  CHECK(store.setOn(d.id, false) && !store.byId(d.id)->on, "switched off");

  // from a file: JSON text and the container; kept under the map the patch names, switched on
  PatchDoc other = docOf("p-import000000001", 70);
  other.title = "Von Bea";
  std::string why;
  const std::string a = store.import(patchFile(other), "", &why);
  CHECK(a == other.id && store.byId(a) && store.byId(a)->region == "kassel" && store.byId(a)->on && store.byId(a)->title == "Von Bea", "imported: %s", why.c_str());
  other.base.clear();
  other.id = "p-import000000002";
  CHECK(store.import(packPatch(other), "bremen", &why) == other.id && store.byId(other.id)->region == "bremen", "a container without a base: the map one is on");
  const std::string junk = "{\"hello\": 1}";
  CHECK(store.import(Bytes(junk.begin(), junk.end()), "", &why).empty() && !why.empty() && store.list.size() == 3, "what is no patch is not taken: %s", why.c_str());
  PatchDoc empty = docOf("p-import000000003", 10);
  empty.ops.clear();
  CHECK(store.import(patchFile(empty), "", &why).empty(), "a patch that changes nothing is not taken");
  // one of the same id: replaced, and on again
  other.title = "Von Bea, neu";
  CHECK(store.import(patchFile(other), "bremen") == other.id && store.list.size() == 3 && store.byId(other.id)->title == "Von Bea, neu", "imported again: replaced");
}

struct FakeServer {
  bool takes = true;
  int status = 201;
  std::string error;
  std::vector<plat::Request> seen;
  std::string applied = "[]";
  std::string mine = "[]";

  PatchFetch fetch() {
    return [this](plat::Request req) -> Task<plat::Response> {
      seen.push_back(req);
      plat::Response res;
      res.status = 200;
      std::string body;
      if (req.url.find("/api/v1/info") != std::string::npos) {
        body = std::string("{\"capabilities\":[\"accounts\"") + (takes ? ",\"patches\"" : "") + "],\"limits\":{\"patchBytes\":100000},\"patchLicences\":[\"CC0-1.0\"]}";
      } else if (req.url.find("/patches/applied") != std::string::npos) {
        body = "{\"patches\":" + applied + "}";
      } else if (req.url.find("/patches?mine=1") != std::string::npos) {
        body = "{\"patches\":" + mine + "}";
      } else if (req.method == "POST") {
        res.status = status;
        body = status == 0 ? "" : res.ok() ? "{\"patch\":{\"id\":\"x\",\"state\":\"new\",\"revision\":1}}" : "{\"error\":\"" + error + "\",\"message\":\"no\"}";
      }
      res.body.assign(body.begin(), body.end());
      co_await plat::sleep(0);
      co_return res;
    };
  }
};

void sending() {
  forget();
  auto store = std::make_shared<PatchStore>();
  const PatchDoc d = docOf("p-send00000000001", 30);
  store->put(d, "kassel");

  // the request: multipart, the parts by their names, the file as the device keeps it
  const plat::Request req = patchUploadRequest(d, "kassel", "https://example.org", "tok-12345678");
  std::string type, auth;
  for (const auto& h : req.headers) {
    if (h.first == "Content-Type") type = h.second;
    if (h.first == "Authorization") auth = h.second;
  }
  const std::string marker = "boundary=";
  const std::string boundary = type.substr(type.find(marker) + marker.size());
  CHECK(req.method == "POST" && req.url == "https://example.org/api/v1/patches" && type.rfind("multipart/form-data; boundary=", 0) == 0 && auth == "Bearer tok-12345678", "the request: %s", type.c_str());
  const Bytes file = patchFile(d);
  const std::string fileText(file.begin(), file.end());
  const size_t metaAt = find(req.body, "name=\"meta\"");
  const size_t fileAt = find(req.body, "name=\"file\"; filename=\"p-send00000000001.fspatch.json\"");
  CHECK(metaAt != std::string::npos && fileAt != std::string::npos && metaAt < fileAt, "the two parts");
  const size_t bodyAt = find(req.body, "\r\n\r\n", fileAt) + 4;
  const std::string tail = "\r\n--" + boundary + "--\r\n";
  CHECK(std::string(req.body.begin() + static_cast<long>(bodyAt), req.body.end()) == fileText + tail, "the file, byte for byte, and the closing line");
  CHECK(fileText.find("--" + boundary) == std::string::npos, "the boundary is not in the file");
  {
    const size_t jsonAt = find(req.body, "\r\n\r\n", metaAt) + 4;
    const size_t jsonEnd = find(req.body, "\r\n--" + boundary, jsonAt);
    Json meta;
    CHECK(Json::parse(std::string(req.body.begin() + static_cast<long>(jsonAt), req.body.begin() + static_cast<long>(jsonEnd)), meta), "meta is JSON");
    CHECK(meta.at("id").asStr() == d.id && meta.at("region").asStr() == "kassel" && meta.at("licence").asStr() == "CC0-1.0" && meta.at("ops").asNum() == 1 &&
              meta.at("bytes").asNum() == static_cast<double>(file.size()) && meta.at("game").asStr() == "2.2.0" && meta.at("title").asStr() == "Schulstraße",
          "meta says what the file is");
  }
  CHECK(patchUploadRequest(d, "", "https://example.org", "").headers.size() == 1, "without a token: no Authorization");

  // a server that takes none; none at all
  FakeServer server;
  server.takes = false;
  PatchSent s = plat::native::wait(sendPatch(store, d.id, "https://example.org", "", server.fetch()));
  CHECK(s.unsupported && !s.ok && server.seen.size() == 1 && !store->byId(d.id)->sent, "the server takes no patches: nothing is sent");
  s = plat::native::wait(sendPatch(store, d.id, "", "", server.fetch()));
  CHECK(s.unsupported && server.seen.size() == 1, "no server: nothing asked");
  // it takes them
  server.takes = true;
  server.seen.clear();
  s = plat::native::wait(sendPatch(store, d.id, "https://example.org", "tok-12345678", server.fetch()));
  CHECK(s.ok && s.status == 201 && s.state == "new" && server.seen.size() == 2 && server.seen[1].method == "POST", "sent");
  CHECK(store->byId(d.id)->sent && store->byId(d.id)->state == "new" && PatchStore().byId(d.id)->sent, "marked as sent, kept so");
  // refused; no answer
  store->put(docOf(d.id, 20), "kassel");
  server.status = 429;
  server.error = "rate_limited";
  s = plat::native::wait(sendPatch(store, d.id, "https://example.org", "", server.fetch()));
  CHECK(!s.ok && !s.unsupported && s.status == 429 && s.error == "rate_limited" && !store->byId(d.id)->sent, "refused: said, and still unsent");
  server.status = 0;
  s = plat::native::wait(sendPatch(store, d.id, "https://example.org", "", server.fetch()));
  CHECK(!s.ok && s.status == 0 && !store->byId(d.id)->sent, "no answer: unsent");
  // too large for this server: not even tried
  PatchDoc big = docOf("p-send00000000002", 30);
  big.title = std::string(600, 'x');
  for (int i = 0; i < 2000; i++) big.ops.push_back(big.ops[0]);
  store->put(big, "kassel");
  server.seen.clear();
  s = plat::native::wait(sendPatch(store, big.id, "https://example.org", "", server.fetch()));
  CHECK(!s.ok && s.error == "too_large" && server.seen.size() == 1, "larger than the server takes: %zu requests", server.seen.size());
  s = plat::native::wait(sendPatch(store, "p-nosuchpatch0000", "https://example.org", "", server.fetch()));
  CHECK(!s.ok && s.error == "gone", "a patch that is not kept");

  // what became of them
  server.status = 200;
  s = plat::native::wait(sendPatch(store, d.id, "https://example.org", "", server.fetch()));
  CHECK(s.ok && store->byId(d.id)->sent, "sent (a revision: 200)");
  server.mine = "[{\"id\":\"p-send00000000001\",\"state\":\"accepted\"},{\"id\":\"p-send00000000002\",\"state\":\"rejected\"}]";
  int n = plat::native::wait(refreshPatchStates(store, "https://example.org", "tok-12345678", server.fetch()));
  CHECK(n == 1 && store->byId(d.id)->state == "accepted" && store->byId(big.id)->state.empty(), "the state of the one that was sent: %d", n);
  server.applied = "[{\"id\":\"p-send00000000001\",\"title\":\"x\"}]";
  server.seen.clear();
  n = plat::native::wait(refreshPatchStates(store, "https://example.org", "", server.fetch()));
  CHECK(n == 1 && store->byId(d.id)->state == "applied" && server.seen.size() == 1, "applied – asked without an account, too");
}

void regions() {
  Json j;
  Json::parse("{\"latest\":\"a\",\"regions\":[{\"id\":\"a\",\"name\":\"A\",\"box\":[0,0,1,1],\"map\":\"regions/a/map.json\",\"tiles\":[\"1.tar\"],"
              "\"patches\":[{\"file\":\"patches/p-1.fspatch.json\",\"id\":\"p-100000000\",\"title\":\"T\",\"on\":true},{\"file\":\"patches/p-2.fspatch.json\",\"id\":\"p-200000000\",\"on\":false},"
              "{\"file\":\"../../x.json\",\"id\":\"p-300000000\"},{\"file\":\"https://example.org/x.json\"},{\"id\":\"p-400000000\"}]},"
              "{\"id\":\"b\",\"box\":[0,0,1,1]}]}",
              j);
  const std::optional<RegionIndex> index = parseRegions(j);
  CHECK(index && index->regions.size() == 2, "the index");
  if (!index || index->regions.size() != 2) return;
  const Region& a = index->regions[0];
  CHECK(a.patches.size() == 2 && a.patches[0].file == "patches/p-1.fspatch.json" && a.patches[0].on && a.patches[0].title == "T" && !a.patches[1].on, "the region's patches: %zu", a.patches.size());
  CHECK(index->regions[1].patches.empty(), "a region without");
}

}  // namespace

int main() {
  storeKeeps();
  sending();
  regions();
  forget();
  if (failures) {
    std::printf("patch_store_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("patch_store_test: ok\n");
  return 0;
}
