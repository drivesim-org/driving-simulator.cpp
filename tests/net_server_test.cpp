// LINK: net reality geo world platform core i18n game
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4 (playing together): the game's side of the server (net/client.h, net/multiplayer.h,
 * net/sync.h) against the real server of driving-simulator.ts – over this machine's own HTTP
 * (curl) and its own WebSocket (platform/native/websocket_native.cpp).  Two players and a guest
 * in one session: each sees where the other drives, the chat, the host sending the guest away,
 * the host leaving; and the progress of one device reaching another.  2.4 (lane p): the players'
 * photos – one uploaded (with its preview), listed round its place, kept from others while it is
 * private, its bytes fetched with the token, shown to all once public, deleted.
 *
 * Needs a server: tools/net-server.mjs starts one and sets FS_TEST_SERVER (CI: the job "Real
 * server").  Without it the test says so and passes.
 *
 *   node tools/net-server.mjs ../driving-simulator/server -- build/net_server_test
 */
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "net/client.h"
#include "net/images.h"
#include "platform/canvas.h"
#include "net/multiplayer.h"
#include "net/sync.h"
#include "platform/native/native.h"
#include "platform/plat.h"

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

/** run the host until `done` or `ms` passed (real time: the server answers in its own) */
bool until(const std::function<bool()>& done, double ms = 10000) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<long>(ms));
  while (!done()) {
    if (std::chrono::steady_clock::now() > end) return false;
    if (plat::native::pump() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(3));
  }
  return true;
}

template <class T>
T run(Task<T> t) {
  const bool ok = until([&] { return t.done(); }, 20000);
  assert(ok);
  if constexpr (!std::is_void_v<T>) return t.get();
  else t.get();
}
void run(Task<void> t) {
  const bool ok = until([&] { return t.done(); }, 20000);
  assert(ok);
}

/** one player: their client and (once joined) their session */
struct Seat {
  MemStore store;
  std::unique_ptr<ServerClient> client;
  std::unique_ptr<MultiplayerSession> session;
  std::vector<std::string> lines;
  std::vector<std::string> ended;
  std::string helloMap;
  explicit Seat(const std::string& server) {
    ClientOptions o;
    o.store = &store;
    client = std::make_unique<ServerClient>(o);
    client->setServer(server);
  }
  void join(const std::string& code, const std::string& guestName = "") {
    SessionOptions o;
    o.url = socketUrl(client->url, code, client->token, guestName);
    o.code = code;
    o.events.line = [this](const ChatLine& l) { lines.push_back((l.system ? "*" : l.name + ":") + l.text); };
    o.events.ended = [this](const std::string& r) { ended.push_back(r); };
    o.events.hello = [this](const std::string& map, const std::string&) { helloMap = map; };
    session = std::make_unique<MultiplayerSession>(o);
  }
};

}  // namespace

int main() {
  const char* server = std::getenv("FS_TEST_SERVER");
  const char* admin = std::getenv("FS_TEST_ADMIN");
  if (!server || !*server || !admin) {
    std::printf("  no server (FS_TEST_SERVER): skipped – run it with tools/net-server.mjs\n");
    return 0;
  }
  plat::native::useNetwork(true);
  std::printf("  the server %s\n", server);

  std::printf("  the host signs in; the admin makes an account for a second player\n");
  Seat a(server);
  a.client->setToken(admin);
  assert(run(a.client->connect()));
  assert(a.client->status == "online" && a.client->signedIn() && a.client->me->admin);
  assert(a.client->has("multiplayer") && a.client->has("progress") && a.client->info->guests == true);
  const ServerClient::Created made = run(a.client->adminCreate("Bea", "", false));
  assert(validToken(made.token));
  Seat b(server);
  assert(run(b.client->connect()));
  assert(!b.client->signedIn());
  assert(run(b.client->signIn(made.token)).name == "Bea");

  std::printf("  a session: hosted, listed, joined by an account and a guest\n");
  NewSession ns;
  ns.title = "Probefahrt";
  ns.map = "2026-11-01+p";
  ns.x = 100;
  ns.z = -200;
  ns.isPublic = true;
  ns.guests = true;
  const SessionInfo si = run(createSession(*a.client, ns));
  assert(si.code.size() == 6);
  const std::vector<SessionInfo> listed = run(listSessions(*b.client));
  bool found = false;
  for (const SessionInfo& s : listed) found = found || (s.code == si.code && s.title == "Probefahrt" && s.map == "2026-11-01+p");
  assert(found);
  assert(run(getSession(*b.client, si.code))->code == si.code);
  a.join(si.code);
  assert(until([&] { return a.session->open(); }));
  assert(a.session->amHost() && a.helloMap == "2026-11-01+p");
  b.join(si.code);
  assert(until([&] { return b.session->open() && a.session->players.size() == 1; }));
  assert(b.session->players.size() == 1 && b.session->players.begin()->second.name == "Admin" && b.session->players.begin()->second.host);
  Seat c(server);
  assert(run(c.client->connect()));
  c.join(si.code, "Gast Carla");
  assert(until([&] { return c.session->open() && a.session->players.size() == 2 && b.session->players.size() == 2; }));

  std::printf("  the host drives: the others see it move, a little in the past and smoothly\n");
  Snapshot me;
  me.kind = "bus";
  me.paint = "#3366cc";
  me.lights = LIGHT_LOW;
  me.signal = 1;
  const double t0 = plat::nowMs();
  const auto aId = a.session->you;
  assert(until(
      [&] {
        const double t = plat::nowMs() - t0;
        me.time = plat::nowMs();
        me.x = 10 * t / 1000;   // (10 m/s eastwards)
        me.speed = 10;
        a.session->tick(&me);
        b.session->tick(nullptr);
        c.session->tick(nullptr);
        return t > 1500;
      },
      5000));
  const Player& seen = b.session->players.at(aId);
  assert(seen.track.latest() && seen.track.latest()->kind == "bus" && seen.track.latest()->paint == "#3366cc" && seen.track.latest()->signal == 1);
  Snapshot drawn;
  assert(seen.track.sample(plat::nowMs(), drawn));
  // (drawn ~100 ms behind where the host is now: 15 m by now, ~1 m less – the network's delay on top)
  const double now = 10 * (plat::nowMs() - t0) / 1000;
  std::printf("    host at %.2f m, drawn at %.2f m\n", now, drawn.x);
  assert(drawn.x > now - 4 && drawn.x < now + 0.5 && std::abs(drawn.speed - 10) < 1e-9);
  assert(!b.session->stale(seen));

  std::printf("  the chat goes to everybody, the sender too\n");
  assert(b.session->chatSend("Hallo zusammen"));
  assert(until([&] { return !a.lines.empty() && !b.lines.empty() && !c.lines.empty(); }));
  assert(a.lines.back() == "Bea:Hallo zusammen" && b.lines.back() == "Bea:Hallo zusammen");

  std::printf("  the host sends the guest away; then leaves – the session ends for the others\n");
  std::string guestId;
  for (const auto& [id, p] : a.session->players)
    if (p.name == "Gast Carla") guestId = id;
  assert(!guestId.empty() && a.session->kick(guestId));
  assert(until([&] { return !c.ended.empty() && a.session->players.size() == 1; }));
  assert(c.ended[0] == "kicked");
  a.session->leave();
  assert(a.ended == std::vector<std::string>{"left"});
  assert(until([&] { return !b.ended.empty(); }));
  std::printf("    the second player: %s\n", b.ended[0].c_str());
  assert(b.ended[0] == "host_left");

  std::printf("  a guest name the server refuses: the session is refused\n");
  {
    Seat d(server);
    assert(run(d.client->connect()));
    d.join("ZZZZZZ", "Niemand");
    assert(until([&] { return !d.ended.empty(); }));
    std::printf("    %s\n", d.ended[0].c_str());
    assert(d.ended[0] == "not_found" || d.ended[0] == "refused");
  }

  std::printf("  the progress: a favourite of one device reaches the other\n");
  {
    ProgressSync one(SyncOptions{b.client.get(), &b.store, nullptr, nullptr, nullptr});
    b.store.setItem("fahrsim.favourites", R"([{"name":"Rathaus","x":10,"z":20}])");
    run(one.sync());
    assert(one.lastError.empty());
    Seat b2(server);
    assert(run(b2.client->signIn(made.token)).name == "Bea");
    assert(run(b2.client->connect()));
    b2.store.setItem("fahrsim.favourites", R"([{"name":"Bahnhof","x":500,"z":20}])");
    std::vector<std::string> pulled;
    ProgressSync two(SyncOptions{b2.client.get(), &b2.store, nullptr, nullptr, [&](const std::string& k, const Json&) { pulled.push_back(k); }});
    run(two.sync());
    assert(two.lastError.empty());
    assert(b2.store.m["fahrsim.favourites"] == R"([{"name":"Bahnhof","x":500,"z":20},{"name":"Rathaus","x":10,"z":20}])");
    assert(std::find(pulled.begin(), pulled.end(), "favourites") != pulled.end());
    // … and back
    run(one.sync());
    assert(b.store.m["fahrsim.favourites"] == R"([{"name":"Rathaus","x":10,"z":20},{"name":"Bahnhof","x":500,"z":20}])");
  }

  std::printf("  2.4 (lane p) the photos: uploaded, listed round their place, private until public, deleted\n");
  {
    const auto jpeg = [](int w, int h) {
      Canvas c(w, h);
      Ctx2D g = c.getContext2D();
      g.fillStyle("#4a8");
      g.fillRect(0, 0, w, h);
      return dataUrlBytes(c.toDataURL("image/jpeg", 0.9));
    };
    assert(b.client->has("images"));
    UploadMeta meta;
    meta.lat = 51.2903;
    meta.lon = 9.4421;
    meta.heading = 271.04;
    meta.title = "Am Markt";
    meta.taken = "2026-12-01T10:20:30.000Z";
    const std::optional<ServerImage> up = run(uploadImage(*b.client, jpeg(320, 200), "markt.jpg", "image/jpeg", meta, jpeg(64, 40)));
    assert(up && !up->id.empty());
    std::printf("    image %s: %gx%g, %s, by %s\n", up->id.c_str(), up->width, up->height, up->visibility.c_str(), up->ownerName.c_str());
    assert(up->width == 320 && up->height == 200 && up->visibility == "private" && up->ownerName == "Bea" && up->hasThumb);
    assert(std::abs(up->heading - 271) < 1e-9 && up->title == "Am Markt" && up->kind == "photo");
    const std::array<double, 4> box = {9.44, 51.29, 9.45, 51.30};
    const auto has = [&](const std::vector<ServerImage>& list) {
      return std::any_of(list.begin(), list.end(), [&](const ServerImage& i) { return i.id == up->id; });
    };
    assert(has(run(listImages(*b.client, box))));
    assert(!has(run(listImages(*b.client, {9.0, 51.0, 9.01, 51.01}))) && "not elsewhere");
    Seat guest(server);
    assert(run(guest.client->connect()));
    assert(!has(run(listImages(*guest.client, box))) && "a private one is the owner's");
    // its bytes, with the token: a picture
    ImageUrls urls(*b.client);
    const std::string file = run(urls.url(*up, "file"));
    assert(file.rfind("data:image/jpeg;base64,", 0) == 0);
    const std::string thumb = run(urls.url(*up, "thumb"));
    assert(thumb.rfind("data:image/jpeg;base64,", 0) == 0 && thumb != file);
    // public: everybody sees it, by its plain address
    Json p = Json::makeObject();
    p.set("visibility", "public");
    run(patchImage(*b.client, up->id, p));
    const std::vector<ServerImage> seen = run(listImages(*guest.client, box));
    assert(has(seen));
    ImageUrls guestUrls(*guest.client);
    const ServerImage pub = *std::find_if(seen.begin(), seen.end(), [&](const ServerImage& i) { return i.id == up->id; });
    assert(run(guestUrls.url(pub, "file")) == std::string(server) + "/api/v1/images/" + up->id + "/file");
    // a 360° panorama that is not 2:1 is refused by the server as well
    UploadMeta pano = meta;
    pano.kind = "pano360";
    bool refused = false;
    try {
      run(uploadImage(*b.client, jpeg(300, 200), "p.jpg", "image/jpeg", pano, {}));
    } catch (const ServerError& e) {
      refused = true;
      std::printf("    the panorama of 3:2: %d %s\n", e.status, e.code.c_str());
    }
    assert(refused);
    // deleted: gone from the list
    run(deleteImage(*b.client, up->id));
    assert(!has(run(listImages(*b.client, box))));
  }

  std::printf("ok\n");
  return 0;
}
