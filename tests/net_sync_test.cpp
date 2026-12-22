// LINK: net platform core i18n game
// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tests/net/net.test.ts @ v1.7.7 (the merging and the progress tests)
/**
 * The progress kept on the server (net/sync.h) against a fake server in the process that keeps
 * documents with revisions as the real one does: lists merged as unions against the last
 * agreed copy, the newest settings winning (the device's own never sent), a deletion carried
 * over, a 409 merged and sent again – and nothing at all without a server or an account.
 *
 *   tools/t.sh net_sync_test
 */
#include <cassert>
#include <cstdio>
#include <map>
#include <string>

#include "net/client.h"
#include "net/sync.h"
#include "platform/native/native.h"

using namespace fs;
using namespace fs::net;

namespace {

class MemStore : public plat::Storage {
 public:
  std::map<std::string, std::string> m;
  std::optional<std::string> getItem(const std::string& k) override {
    auto it = m.find(k);
    return it == m.end() ? std::nullopt : std::optional<std::string>(it->second);
  }
  bool setItem(const std::string& k, const std::string& v) override {
    m[k] = v;
    return true;
  }
  void removeItem(const std::string& k) override { m.erase(k); }
};

Json parse(const std::string& s) {
  Json j;
  const bool ok = Json::parse(s, j);
  assert(ok);
  return j;
}

plat::Response answer(int status, const Json& body) {
  plat::Response r;
  r.status = status;
  const std::string t = body.isNull() ? "" : body.stringify();
  r.body.assign(t.begin(), t.end());
  return r;
}

struct Call {
  std::string method;
  std::string url;
  std::string auth;
};

/** a server that keeps progress documents with revisions, like the real one */
struct ProgressServer {
  std::map<std::string, std::pair<double, Json>> docs;
  std::vector<Call> calls;
  std::function<Task<plat::Response>(plat::Request)> fn() {
    return [this](plat::Request r) -> Task<plat::Response> {
      std::string auth;
      for (const auto& [k, v] : r.headers)
        if (k == "Authorization") auth = v;
      calls.push_back(Call{r.method, r.url, auth});
      const std::string path = r.url.substr(r.url.find("/api/v1") + 7);
      const std::string body(r.body.begin(), r.body.end());
      co_return handle(r.method, path, body.empty() ? Json() : parse(body));
    };
  }
  plat::Response handle(const std::string& method, const std::string& path, const Json& body) {
    if (method == "GET" && path == "/info")
      return answer(200, parse(R"({"name":"Test","server":"1.0.0","api":1,"capabilities":["accounts","progress","images","multiplayer"],"limits":{"imageBytes":1000},"motd":"hi","registration":true,"guests":true})"));
    if (method == "GET" && path == "/me") return answer(200, parse(R"({"id":"a1","name":"Anna","admin":false,"created":"2026-01-01T00:00:00Z"})"));
    if (method == "GET" && path == "/progress") {
      Json idx = Json::makeObject();
      for (const auto& [k, d] : docs) {
        Json e = Json::makeObject();
        e.set("rev", d.first);
        e.set("updated", "");
        idx.set(k, e);
      }
      return answer(200, idx);
    }
    if (path.starts_with("/progress/")) {
      const std::string kind = path.substr(10);
      auto it = docs.find(kind);
      if (method == "GET") {
        if (it == docs.end()) return answer(404, parse(R"({"error":"not_found"})"));
        Json d = Json::makeObject();
        d.set("rev", it->second.first);
        d.set("data", it->second.second);
        return answer(200, d);
      }
      if (method == "PUT") {
        const double cur = it == docs.end() ? 0 : it->second.first;
        if (body.at("rev").asNum() != cur) {
          Json e = Json::makeObject();
          e.set("error", "conflict");
          e.set("message", "stale");
          e.set("rev", cur);
          e.set("updated", "");
          if (it != docs.end()) e.set("data", it->second.second);
          return answer(409, e);
        }
        docs[kind] = {cur + 1, body.at("data")};
        Json r = Json::makeObject();
        r.set("rev", cur + 1);
        return answer(200, r);
      }
    }
    return answer(404, parse(R"({"error":"not_found","message":"no"})"));
  }
};

const KindDef& kindOf(const char* k) {
  for (const KindDef& d : kinds())
    if (d.kind == k) return d;
  assert(false);
  return kinds()[0];
}

std::vector<std::string> names(const std::string& json) {
  std::vector<std::string> out;
  for (const Json& f : parse(json).array) out.push_back(f.at("name").str);
  std::sort(out.begin(), out.end());
  return out;
}

const char* TOKEN = "abcdefgh12345678";

}  // namespace

int main() {
  plat::native::manualClock(true);

  std::printf("  merging: lists are unions against the last agreed copy, the newest settings win\n");
  {
    const auto k = [](const Json& x) { return x.str; };
    const auto list = [](std::initializer_list<const char*> xs) {
      std::vector<Json> v;
      for (const char* x : xs) v.push_back(Json(x));
      return v;
    };
    const auto text = [](const std::vector<Json>& v) {
      std::string s;
      for (const Json& x : v) s += x.str;
      return s;
    };
    assert(text(mergeLists(nullptr, list({"a", "b"}), list({"b", "c"}), k)) == "abc");
    // b taken out here, d added there, c taken out there
    Json base = Json::makeArray();
    for (const Json& x : list({"a", "b", "c"})) base.push(x);
    assert(text(mergeLists(&base, list({"a", "c"}), list({"a", "b", "d"}), k)) == "ad");
    const KindDef& settings = kindOf("settings");
    assert(settings.merge(Json(), parse(R"({"t":5,"v":{"a":1}})"), parse(R"({"t":9,"v":{"a":2}})")).stringify() == R"({"t":9,"v":{"a":2}})");
    assert(settings.merge(Json(), parse(R"({"t":9,"v":{"a":1}})"), parse(R"({"t":9,"v":{"a":2}})")).stringify() == R"({"t":9,"v":{"a":1}})");
    const KindDef& theory = kindOf("theory");
    assert(theory.merge(Json(), parse(R"({"done":["b","a"]})"), parse(R"({"done":["c","a"]})")).stringify() == R"({"done":["a","b","c"]})");
    const KindDef& results = kindOf("results");
    const auto e = [](int t) { return R"({"t":)" + std::to_string(t) + R"(,"id":"speed","severity":"minor","data":{}})"; };
    const Json m1 = results.merge(Json(), parse(R"({"cleared":0,"entries":[)" + e(1) + "," + e(3) + "]}"), parse(R"({"cleared":0,"entries":[)" + e(2) + "," + e(3) + "]}"));
    assert(m1.at("entries").array.size() == 3 && m1.at("entries").array[1].at("t").number == 2);
    // the log emptied here: the server's old entries go, a newer one stays
    const Json m2 = results.merge(parse(R"({"cleared":0,"entries":[)" + e(1) + "," + e(2) + "]}"), parse(R"({"cleared":0,"entries":[]})"),
                                  parse(R"({"cleared":0,"entries":[)" + e(1) + "," + e(2) + "," + e(5) + "]}"));
    assert(m2.at("cleared").number == 2 && m2.at("entries").array.size() == 1 && m2.at("entries").array[0].at("t").number == 5);
    assert(sharedSettings(parse(R"({"lang":"de","quality":"low","server":"x","voice":true})")).stringify() == R"({"lang":"de","voice":true})");
  }

  std::printf("  progress: pulled into the browser, pushed when changed, a deletion carried over, a 409 merged and sent again\n");
  {
    ProgressServer srv;
    srv.docs["favourites"] = {3, parse(R"([{"name":"There","x":100,"z":100,"yaw":0}])")};
    srv.docs["settings"] = {1, parse(R"({"t":2000,"v":{"lang":"de","voice":true,"quality":"ultra"}})")};
    MemStore store;
    store.setItem("fahrsim.favourites", R"([{"name":"Here","x":0,"z":0,"yaw":0}])");
    store.setItem("fahrsim-baunatal.settings.v2", R"({"lang":"en","voice":false,"quality":"low","graphics":{"shadows":"off"}})");
    store.setItem("fahrsim.sync.stamps", R"({"settings":1000})");
    ClientOptions o;
    o.fetch = srv.fn();
    o.store = &store;
    ServerClient c(o);
    c.setServer("https://s.org");
    c.setToken(TOKEN);
    assert(plat::native::wait(c.connect()));
    double now = 10000;
    std::vector<std::string> pulled;
    ProgressSync sync(SyncOptions{&c, &store, nullptr, [&] { return now; }, [&](const std::string& k, const Json&) { pulled.push_back(k); }});
    plat::native::wait(sync.sync());
    assert(sync.lastError.empty() && sync.lastSync == now);
    // the union of the favourites, here and there
    assert(names(store.m["fahrsim.favourites"]) == (std::vector<std::string>{"Here", "There"}));
    assert(srv.docs["favourites"].second.array.size() == 2);
    // the server's settings are newer: taken over – but not the device's own (quality, graphics)
    const Json st = parse(store.m["fahrsim-baunatal.settings.v2"]);
    assert(st.at("lang").str == "de" && st.at("voice").boolean && st.at("quality").str == "low" && st.at("graphics").stringify() == R"({"shadows":"off"})");
    assert(std::find(pulled.begin(), pulled.end(), "favourites") != pulled.end() && std::find(pulled.begin(), pulled.end(), "settings") != pulled.end());
    // (device settings are never sent)
    assert(srv.docs["settings"].second.at("v").at("quality").str == "ultra");
    // a favourite taken out here: noticed, and taken out on the server too
    store.setItem("fahrsim.favourites", R"([{"name":"There","x":100,"z":100,"yaw":0}])");
    assert(sync.look());
    assert(!sync.due(5000));
    now += 6000;
    assert(sync.due(5000));
    const size_t before = srv.calls.size();
    plat::native::wait(sync.sync(true));
    assert(names(srv.docs["favourites"].second.stringify()) == std::vector<std::string>{"There"});
    for (size_t i = before; i < srv.calls.size(); i++) assert(srv.calls[i].auth == std::string("Bearer ") + TOKEN);
    // meanwhile another device added one (rev went up) and this one adds one too: 409, merged, sent again
    srv.docs["favourites"] = {srv.docs["favourites"].first + 1, parse(R"([{"name":"Elsewhere","x":900,"z":900,"yaw":0},{"name":"There","x":100,"z":100,"yaw":0}])")};
    store.setItem("fahrsim.favourites", R"([{"name":"New","x":500,"z":500,"yaw":0},{"name":"There","x":100,"z":100,"yaw":0}])");
    sync.look();
    now += 6000;
    plat::native::wait(sync.sync(true));
    assert(names(srv.docs["favourites"].second.stringify()) == (std::vector<std::string>{"Elsewhere", "New", "There"}));
    assert(names(store.m["fahrsim.favourites"]) == (std::vector<std::string>{"Elsewhere", "New", "There"}));
  }

  std::printf("  progress: nothing at all without a server, or not signed in\n");
  {
    ProgressServer srv;
    MemStore store;
    ClientOptions o;
    o.fetch = srv.fn();
    o.store = &store;
    ServerClient c(o);
    ProgressSync sync(SyncOptions{&c, &store, nullptr, nullptr, nullptr});
    plat::native::wait(sync.sync());
    assert(srv.calls.empty());
    c.setServer("https://s.org");
    assert(plat::native::wait(c.connect()));
    plat::native::wait(sync.sync());
    for (const Call& x : srv.calls) assert(x.url.find("/progress") == std::string::npos);
  }

  std::printf("  3.0.3 progress: planned_routes and gps_tracks sync when opted in and stay local when opted out\n");
  {
    ProgressServer srv;
    srv.docs["planned_routes"] = {1, parse(R"([{"id":"p_srv","title":"Server Plan","createdIso":"2026-12-22T10:00:00Z","transport":"bicycle","days":[]}])")};
    MemStore store;
    store.setItem("fahrsim.savedPlans.v1", R"([{"id":"p_loc","title":"Local Plan","createdIso":"2026-12-22T11:00:00Z","transport":"car","days":[]}])");
    store.setItem("fahrsim.plannerSettings.v1", R"({"syncToAccount":true})");
    store.setItem("fahrsim.gpsConfig.v1", R"({"syncToAccount":false})");
    store.setItem("fahrsim.gpsTracks.v1", R"([{"id":"g_priv","title":"Private","startIso":"2026-12-22T12:00:00Z","points":[]}])");
    ClientOptions o;
    o.fetch = srv.fn();
    o.store = &store;
    ServerClient c(o);
    c.setServer("https://s.org");
    c.setToken(TOKEN);
    assert(plat::native::wait(c.connect()));
    ProgressSync sync(SyncOptions{&c, &store, nullptr, [] { return 20000.0; }, nullptr});
    plat::native::wait(sync.sync());
    assert(sync.lastError.empty());
    assert(srv.docs["planned_routes"].second.array.size() == 2);
    assert(parse(store.m["fahrsim.savedPlans.v1"]).array.size() == 2);
    // gps_tracks opted out: never uploaded
    assert(srv.docs.find("gps_tracks") == srv.docs.end());
  }

  std::printf("ok\n");
  return 0;
}
