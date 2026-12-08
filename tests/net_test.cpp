// LINK: net platform core i18n
// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tests/net/net.test.ts @ v1.7.7 (the client and the session; the progress: net_sync_test)
/**
 * The game's side of the server (net/client.h, net/multiplayer.h) against fakes in the process:
 * a fetch that answers as server/PROTOCOL.md says, a WebSocket that a test speaks the server's
 * part of.  (net_server_test runs the same against the real server, where CI starts one.)
 *
 *   tools/t.sh net_test
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <deque>
#include <string>

#include "net/client.h"
#include "net/multiplayer.h"
#include "platform/native/native.h"
#include "platform/plat.h"

using namespace fs;
using namespace fs::net;

namespace {

/** localStorage as a test's own */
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

/** the fake server's HTTP side: what it was asked and how it answers */
struct FakeHttp {
  std::vector<plat::Request> asked;
  std::function<plat::Response(const plat::Request&)> answer;
  std::function<Task<plat::Response>(plat::Request)> fn() {
    return [this](plat::Request r) -> Task<plat::Response> {
      asked.push_back(r);
      plat::Response res = answer(r);
      co_return res;
    };
  }
};

plat::Response json(int status, const std::string& body) {
  plat::Response r;
  r.status = status;
  r.body.assign(body.begin(), body.end());
  r.contentType = "application/json";
  return r;
}

std::string header(const plat::Request& r, const std::string& name) {
  for (const auto& [k, v] : r.headers)
    if (k == name) return v;
  return "";
}

const char* INFO = R"({"name":"Fahrsim Baunatal server","server":"1.0.0","api":1,"capabilities":["accounts","images","progress","multiplayer"],"limits":{"imageBytes":26214400,"sessionPlayers":16},"registration":true,"guests":true,"motd":"Hallo"})";

/** a WebSocket the test plays the server of */
class FakeSocket : public SocketLike {
 public:
  int state = 0;
  std::vector<std::string> sent;
  int closedWith = 0;
  int readyState() const override { return state; }
  void send(const std::string& d) override {
    assert(state == 1);
    sent.push_back(d);
  }
  void close(int code, const std::string&) override {
    closedWith = code;
    state = 3;
  }
  void open() {
    state = 1;
    if (onopen) onopen();
  }
  void say(const std::string& m) {
    if (onmessage) onmessage(m);
  }
  void drop(int code, const std::string& reason = "") {
    state = 3;
    if (onclose) onclose(code, reason);
  }
};

template <class T>
T run(Task<T> t) {
  return plat::native::wait(std::move(t));
}

}  // namespace

int main() {
  plat::native::manualClock(true);

  std::printf("  server addresses, tokens and the page's address\n");
  {
    assert(normaliseServerUrl("") == std::string());
    assert(normaliseServerUrl("  example.org/ ") == std::string("https://example.org"));
    assert(normaliseServerUrl("localhost:8080") == std::string("http://localhost:8080"));
    assert(normaliseServerUrl("192.168.1.5:3000/api/v1/") == std::string("http://192.168.1.5:3000"));
    assert(normaliseServerUrl("https://Example.org/fahrsim/?x=1#y") == std::string("https://example.org/fahrsim"));
    assert(normaliseServerUrl("https://example.org:443") == std::string("https://example.org"));
    assert(!normaliseServerUrl("ftp://example.org"));
    assert(!normaliseServerUrl("https://user:pw@example.org"));
    assert(validToken("abcdefgh") && validToken("A1-_.xyzQ") && !validToken("short") && !validToken("with space!"));
    const UrlParams p = urlParams("?start=free&server=example.org&tk=secret-token-1&join=abcdef");
    assert(p.server == std::string("https://example.org"));
    assert(p.token == std::string("secret-token-1"));
    assert(p.cleaned == std::string("?start=free&server=example.org&join=abcdef"));
    assert(p.join == std::string("ABCDEF"));
    assert(!urlParams("?join=a!").join && !urlParams("?a=b").cleaned);
    assert(backoff(0, 0.5) == 1000 && backoff(3, 0.5) == 8000 && backoff(10, 0.5) == 60000 && backoff(0, 0) == 800);
    assert(cleanName("  Anna \n Maria  ") == "Anna Maria");
    assert(sessionCode(" abcd12 ") == std::string("ABCD12"));
    assert(sessionCode("https://drivesim.org/?server=x&join=QWERTY") == std::string("QWERTY"));
    assert(!sessionCode("ab") && !sessionCode("abc def"));
    assert(socketUrl("https://drivesim.org", "ABCDEF", "tok-12345678") == "wss://drivesim.org/api/v1/ws?session=ABCDEF&token=tok-12345678");
    assert(socketUrl("http://127.0.0.1:3000", "ABCDEF", "", "Anna Maria") == "ws://127.0.0.1:3000/api/v1/ws?session=ABCDEF&name=Anna%20Maria");
  }

  std::printf("  connecting: the info, the account of the stored token\n");
  {
    MemStore store;
    store.m["fahrsim.server.tokens"] = R"({"https://srv.test":"tok-0123456789"})";
    FakeHttp http;
    http.answer = [](const plat::Request& r) {
      if (r.url == "https://srv.test/api/v1/info") return json(200, INFO);
      if (r.url == "https://srv.test/api/v1/me") return header(r, "Authorization") == "Bearer tok-0123456789" ? json(200, R"({"id":7,"name":"Anna","admin":false,"created":"2026-01-01"})") : json(401, R"({"error":"bad_token","message":"Unknown token"})");
      return json(404, R"({"error":"not_found","message":"Not found"})");
    };
    ClientOptions o;
    o.fetch = http.fn();
    o.store = &store;
    ServerClient c(o);
    int changes = 0;
    c.onChange([&] { changes++; });
    c.setServer("srv.test");
    assert(c.url == "https://srv.test" && c.token == "tok-0123456789" && c.status == "connecting");
    assert(run(c.connect()));
    assert(c.status == "online" && c.info && c.info->motd == "Hallo" && c.info->limit("sessionPlayers") == 16);
    assert(c.has("multiplayer") && !c.has("images360"));
    assert(c.signedIn() && c.me->id == "7" && c.me->name == "Anna");
    assert(header(http.asked[0], "Authorization").empty());   // (the info is asked without the token)
    assert(changes >= 2);
    // a token the server does not know: forgotten
    store.m["fahrsim.server.tokens"] = R"({"https://srv.test":"tok-revoked-1"})";
    c.setServer("");
    c.setServer("https://srv.test");
    assert(run(c.connect()));
    assert(!c.signedIn() && c.token.empty() && c.lastError == "bad_token");
    assert(store.m["fahrsim.server.tokens"] == "{}");
  }

  std::printf("  no answer: offline, tried again later; not a server: not again\n");
  {
    FakeHttp http;
    int calls = 0;
    http.answer = [&](const plat::Request&) {
      calls++;
      return calls < 3 ? plat::Response{} : json(200, INFO);
    };
    MemStore store;
    std::vector<std::pair<std::function<void()>, double>> timers;
    ClientOptions o;
    o.fetch = http.fn();
    o.store = &store;
    o.random = [] { return 0.5; };
    o.later = [&](std::function<void()> f, double ms) { timers.push_back({std::move(f), ms}); };
    ServerClient c(o);
    c.setServer("srv.test");
    assert(!run(c.connect()));
    assert(c.status == "offline" && c.lastError == "offline" && timers.size() == 1 && timers[0].second == 1000);
    auto f = timers[0].first;
    timers.clear();
    f();
    plat::native::drain();
    assert(c.status == "offline" && timers.size() == 1 && timers[0].second == 2000);
    f = timers[0].first;
    timers.clear();
    f();
    plat::native::drain();
    assert(c.status == "online" && timers.empty());
    http.answer = [](const plat::Request&) { return json(200, R"({"hello":"world"})"); };
    c.setServer("other.test");
    assert(!run(c.connect()));
    assert(c.lastError == "not_a_server" && timers.empty());
  }

  std::printf("  requests: errors as the server says them, retries, sign in and register\n");
  {
    MemStore store;
    FakeHttp http;
    int fails = 2;
    http.answer = [&](const plat::Request& r) {
      if (r.url.ends_with("/info")) return json(200, INFO);
      if (r.url.ends_with("/flaky")) return fails-- > 0 ? json(503, R"({"error":"busy","message":"Busy"})") : json(200, R"({"ok":true})");
      if (r.url.ends_with("/accounts") && r.method == "POST") {
        const std::string body(r.body.begin(), r.body.end());
        assert(body == R"({"name":"Bert Brecht"})");
        return json(201, R"({"account":{"id":"a1","name":"Bert Brecht","admin":false,"created":"x"},"token":"new-token-123456"})");
      }
      if (r.url.ends_with("/me")) return header(r, "Authorization") == "Bearer good-token-1" ? json(200, R"({"id":"a2","name":"Clara","admin":true})") : json(401, R"({"error":"bad_token","message":"no"})");
      if (r.url.ends_with("/sessions") && r.method == "POST") {
        const std::string body(r.body.begin(), r.body.end());
        assert(body == R"({"world":{"map":"2026-11-01","x":12,"z":-4},"public":true,"title":"Runde"})");
        return json(201, R"({"session":{"id":"s1","code":"abcdef"}})");
      }
      if (r.url.ends_with("/sessions")) return json(200, R"({"sessions":[{"id":"s1","code":"ABCDEF","title":"Runde","players":2,"maxPlayers":16,"world":{"map":"m","x":1,"z":2}},{"bad":1}]})");
      return json(404, "");
    };
    ClientOptions o;
    o.fetch = http.fn();
    o.store = &store;
    o.sleep = [](double) -> Task<void> { co_return; };
    ServerClient c(o);
    c.setServer("srv.test");
    assert(run(c.connect()));
    RequestOptions ro;
    ro.retries = 3;
    assert(run(c.request("GET", "/flaky", Json(), ro)).at("ok").boolean);
    fails = 5;
    bool threw = false;
    try {
      run(c.request("POST", "/flaky", Json::makeObject(), ro));
    } catch (const ServerError& e) {
      threw = e.status == 503 && e.code == "busy" && e.transient();
    }
    assert(threw);
    threw = false;
    try {
      run(c.request("GET", "/nothing"));
    } catch (const ServerError& e) {
      threw = e.status == 404 && e.code == "not_found";
    }
    assert(threw);
    const Me m = run(c.registerAccount("  Bert   Brecht "));
    assert(m.id == "a1" && c.token == "new-token-123456" && store.m["fahrsim.server.tokens"] == R"({"https://srv.test":"new-token-123456"})");
    threw = false;
    try {
      run(c.signIn("wrong-token-9"));
    } catch (const ServerError& e) {
      threw = e.code == "bad_token";
    }
    assert(threw && c.token == "new-token-123456");
    assert(run(c.signIn("good-token-1")).admin && c.me->name == "Clara");
    NewSession ns;
    ns.title = "Runde";
    ns.map = "2026-11-01";
    ns.x = 12.4;
    ns.z = -3.6;
    ns.isPublic = true;
    const SessionInfo si = run(createSession(c, ns));
    assert(si.code == "ABCDEF" && si.id == "s1");
    const std::vector<SessionInfo> list = run(listSessions(c));
    assert(list.size() == 1 && list[0].players == 2.0 && list[0].map == "m" && list[0].title == "Runde");
    c.signOut();
    assert(!c.signedIn() && c.token.empty() && store.m["fahrsim.server.tokens"] == "{}");
  }

  std::printf("  snapshots: cleaned, and drawn between two of them\n");
  {
    Json raw;
    assert(Json::parse(R"({"time":1000,"kind":"bus","paint":"#ABCDEF","x":10,"y":"no","z":-5,"yaw":1,"steer":7,"lights":5.7,"signal":-3,"brake":true,"horn":1,"turbo":42})", raw));
    const std::optional<Snapshot> s = cleanSnapshot(raw);
    assert(s && s->kind == "bus" && s->paint == "#ABCDEF" && s->y == 0 && s->steer == 1 && s->lights == 5 && s->signal == -1 && s->brake && !s->horn);
    assert(s->more.at("turbo").number == 42);
    assert(snapshotJson(*s).stringify() == R"({"time":1000,"kind":"bus","paint":"#ABCDEF","x":10,"y":0,"z":-5,"yaw":1,"pitch":0,"roll":0,"speed":0,"steer":1,"lights":5,"signal":-1,"brake":true,"horn":false,"turbo":42})");
    Json bad;
    assert(Json::parse(R"({"x":"1","z":2})", bad) && !cleanSnapshot(bad));
    assert(std::abs(lerpAngle(3.0, -3.0, 0.5) - (3.0 + (2 * M_PI - 6.0) / 2)) < 1e-9);
    RemoteTrack t;
    Snapshot a, b, out;
    a.time = 5000;
    a.x = 0;
    b.time = 5100;
    b.x = 10;
    // (their clock 5000 is ours 20000: the offset 15000; drawn DELAY behind)
    t.add(a, 20000);
    t.add(b, 20100);
    assert(t.sample(20150, out) && std::abs(out.x - 5) < 1e-9);
    assert(t.sample(20200, out) && std::abs(out.x - 10) < 1e-9);
    // ahead of the newest: carried on for at most 250 ms
    assert(t.sample(20250, out) && std::abs(out.x - 15) < 1e-9);
    assert(t.sample(21000, out) && std::abs(out.x - 35) < 1e-9);
    // out of order: dropped; the clock far back (a reload): anew
    Snapshot old = a;
    old.time = 5050;
    t.add(old, 20120);
    assert(t.latest()->time == 5100);
    Snapshot again;
    again.time = 10;
    again.x = 99;
    t.add(again, 30000);
    assert(t.latest()->time == 10 && t.sample(30000, out) && out.x == 99);
  }

  std::printf("  the session: hello, join, state, chat, host, leave, bye\n");
  {
    std::vector<std::shared_ptr<FakeSocket>> made;
    std::vector<std::string> lines, ended;
    std::vector<std::pair<std::function<void()>, double>> timers;
    double now = 1000;
    int playerChanges = 0;
    std::string helloMap;
    SessionOptions o;
    o.url = "wss://x/api/v1/ws?session=ABCDEF&token=t";
    o.code = "ABCDEF";
    o.socket = [&](const std::string& url) {
      assert(url == "wss://x/api/v1/ws?session=ABCDEF&token=t");
      auto s = std::make_shared<FakeSocket>();
      made.push_back(s);
      return s;
    };
    o.now = [&] { return now; };
    o.later = [&](std::function<void()> f, double ms) { timers.push_back({std::move(f), ms}); };
    o.events.line = [&](const ChatLine& l) { lines.push_back((l.system ? "*" : "") + l.name + ":" + l.text); };
    o.events.players = [&] { playerChanges++; };
    o.events.ended = [&](const std::string& r) { ended.push_back(r); };
    o.events.hello = [&](const std::string& map, const std::string&) { helloMap = map; };
    MultiplayerSession ses(o);
    assert(made.size() == 1 && !ses.open());
    made[0]->open();
    assert(!ses.open());   // (open once the hello came)
    made[0]->say(R"({"t":"hello","you":"p1","host":"p1","map":"2026-11-01","session":{"code":"ABCDEF"},"players":[{"id":"p1","name":"Me","host":true},{"id":"p2","name":"Bob","host":false,"s":{"time":50,"x":3,"z":4}}]})");
    assert(ses.open() && ses.amHost() && helloMap == "2026-11-01" && ses.players.size() == 1 && ses.players["p2"].name == "Bob");
    assert(ses.players["p2"].track.latest()->x == 3);
    made[0]->say(R"({"t":"join","player":{"id":"p3","name":"Cleo","guest":true,"host":false}})");
    assert(ses.players.size() == 2 && lines.back() == "*:join");
    assert(ses.playerList()[0]->id == "p2" && ses.playerList()[1]->id == "p3");
    made[0]->say(R"({"t":"state","id":"p3","s":{"time":60,"kind":"pedestrian","x":1,"z":2,"walker":{"walk":3.5,"moving":true}}})");
    assert(ses.players["p3"].track.latest()->walker && ses.players["p3"].track.latest()->moving);
    made[0]->say(R"({"t":"state","id":"p9","s":{"time":60,"x":1,"z":2}})");
    assert(ses.players.count("p9") && ses.players["p9"].name == "#p9");
    made[0]->say(R"({"t":"state","id":"p1","s":{"time":60,"x":1,"z":2}})");
    assert(!ses.players.count("p1"));
    made[0]->say(R"({"t":"chat","id":"p2","name":"Bobby","text":"Hallo!"})");
    assert(lines.back() == "Bobby:Hallo!" && ses.players["p2"].name == "Bobby");
    made[0]->say(R"({"t":"leave","id":"p3","reason":"left"})");
    assert(!ses.players.count("p3") && lines.back() == "*:leave");
    made[0]->say("not json");
    made[0]->say(R"({"t":"newer-message","x":1})");
    // the own state: at most 12 a second, a ping when there is none
    Snapshot me;
    me.x = 1;
    // (the first after a long pause: the beat catches up once)
    ses.tick(&me);
    ses.tick(&me);
    ses.tick(&me);
    assert(made[0]->sent.size() == 2 && made[0]->sent[0].starts_with(R"({"t":"state","s":{"time":0,"kind":"car","x":1,)"));
    now += 50;
    ses.tick(&me);
    assert(made[0]->sent.size() == 2);
    now += 1000.0 / 12;
    ses.tick(&me);
    assert(made[0]->sent.size() == 3);
    now += 25000;
    ses.tick(nullptr);
    assert(made[0]->sent.back() == R"({"t":"ping"})");
    assert(ses.chatSend("  hi\nthere ") && made[0]->sent.back() == R"({"t":"chat","text":"hi there"})");
    assert(!ses.chatSend("   "));
    assert(ses.kick("p2") && made[0]->sent.back() == R"({"t":"kick","id":"p2"})");
    made[0]->say(R"({"t":"host","id":"p2"})");
    assert(!ses.amHost() && ses.players["p2"].host && !ses.kick("p2"));
    // the connection breaks: again after a pause, the hello anew
    made[0]->drop(1006);
    assert(!ses.open() && timers.size() == 1 && ended.empty());
    timers[0].first();
    timers.clear();
    assert(made.size() == 2);
    made[1]->open();
    made[1]->say(R"({"t":"hello","you":"p1","host":"p2","map":"m","players":[{"id":"p2","name":"Bobby","host":true}]})");
    assert(ses.open() && ses.players.size() == 1);
    // an old connection's last words are not this session's
    made[0]->say(R"({"t":"bye","reason":"replaced"})");
    assert(ended.empty());
    made[1]->say(R"({"t":"bye","reason":"kicked"})");
    assert(ended.size() == 1 && ended[0] == "kicked" && ses.players.empty() && made[1]->closedWith == 1000);
  }

  std::printf("  refused for good: no new attempt; leaving\n");
  {
    std::vector<std::shared_ptr<FakeSocket>> made;
    std::vector<std::string> ended;
    std::vector<std::function<void()>> timers;
    SessionOptions o;
    o.url = "ws://x";
    o.code = "ABCDEF";
    o.socket = [&](const std::string&) {
      auto s = std::make_shared<FakeSocket>();
      made.push_back(s);
      return s;
    };
    o.now = [] { return 0.0; };
    o.later = [&](std::function<void()> f, double) { timers.push_back(std::move(f)); };
    o.events.ended = [&](const std::string& r) { ended.push_back(r); };
    {
      MultiplayerSession ses(o);
      made[0]->open();
      made[0]->drop(4404, "not_found");
      assert(ended == std::vector<std::string>{"refused"} && timers.empty());
    }
    ended.clear();
    {
      MultiplayerSession ses(o);
      // six failures in a row: lost
      for (int i = 0; i < 6; i++) {
        made.back()->drop(1006);
        assert(timers.size() == 1);
        auto f = timers[0];
        timers.clear();
        f();
      }
      made.back()->drop(1006);
      assert(ended == std::vector<std::string>{"lost"});
    }
    ended.clear();
    {
      MultiplayerSession ses(o);
      made.back()->open();
      ses.leave();
      assert(ended == std::vector<std::string>{"left"} && made.back()->closedWith == 1000);
    }
  }

  std::printf("ok\n");
  return 0;
}
