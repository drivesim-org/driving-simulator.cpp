// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/net/online.ts @ v1.7.7
#include "net/online.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "game/mapreports.h"
#include "geo/utm.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "platform/plat.h"
#include "physics/collision.h"
#include "ui/bigmap.h"
#include "ui/maplayers.h"
#include "ui/netpanels.h"
#include "ui/photoviewer.h"

namespace fs::net {

namespace {
/** the Online that currently feeds the big map with remote players (weak lifetime guard) */
std::shared_ptr<bool> bigMapRemoteOwner;
}  // namespace

// ------------------------------------------------------------------ before the game starts

NetCore netCore() {
  // (never destroyed: the page's, as the original's module-level one)
  static ServerClient* client = new ServerClient();
  static ProgressSync* sync = new ProgressSync(SyncOptions{client, nullptr, nullptr, nullptr, nullptr});
  return NetCore{*client, *sync};
}

std::string serverOf(const std::string& setting) { return mapReportServer(setting); }

std::string settingOf(const std::string& url) {
  if (url.empty()) return NO_SERVER;
  return url == OFFICIAL_SERVER ? "" : url;
}

Task<void> netBeforeStart(double wait) {
  NetCore core = netCore();
  const UrlParams q = urlParams(plat::locationSearch());
  Settings s = loadSettings();
  if (q.server && !q.server->empty() && settingOf(*q.server) != s.server) {
    s.server = settingOf(*q.server);
    saveSettings(s);
  }
  // (some embedded views refuse: the token stays, nothing breaks)
  if (q.cleaned) plat::replaceSearch(*q.cleaned);
  core.client.setServer(serverOf(s.server));
  if (q.token) core.client.setToken(*q.token);
  if (core.client.url.empty()) co_return;
  const auto job = [](NetCore core) -> Task<void> {
    if (co_await core.client.connect()) co_await core.sync.sync();
  };
  Task<void> j = job(core);
  // (the port's: nobody to sign in – nothing to pull: the game does not wait for the server)
  if (core.client.token.empty()) co_return;
  Resolver<void> first;
  const auto pass = [](Task<void> t, Resolver<void> r) -> Task<void> {
    try {
      co_await t;
    } catch (const std::exception&) {
    }
    r.resolve();
  };
  pass(j, first).detach();
  plat::setTimeout([first] { first.resolve(); }, wait);
  co_await first.task();
}

// ------------------------------------------------------------------ in the game

Online::Online(OnlineHost h) : client(netCore().client), sync(netCore().sync), host(std::move(h)), images(client), urls(client) {
  const UrlParams q = urlParams(plat::locationSearch());
  joinCode = q.join;
  if (host.scene) host.scene->add(remote_.group);
  // (the progress from the server: what the game holds in memory is taken over)
  std::weak_ptr<bool> alive = alive_;
  sync.pulled = [this, alive](const std::string& kind, const Json&) {
    if (alive.lock()) pulled(kind);
  };
  unlisten_ = client.onChange([this] {
    if (redraw) redraw();
    // (signed in just now, or the server is back: the progress at once)
    if (sync.possible()) sync.sync().detach();
    tryJoin();
  });
  // (the network back: at once; going away: what changed goes out now, as far as it gets)
  onlineListener_ = dom::window().on("online", [this] { client.wake(); });
  visibilityListener_ = dom::document().on("visibilitychange", [this] {
    if (dom::document().get("visibilityState") == "hidden") hidden();
  });
  // 2.4 (lane p): the photos as a layer of the big map
  images.onChange = [this] {
    if (host.photosChanged) host.photosChanged();
  };
  photoLayer_ = std::make_unique<ExtraLayer>();
  photoLayer_->draw = [this](const Ctx2D& g, double W, double H, double scale, const MapScale& sx, const MapScale& sy) { drawPhotos(g, W, H, scale, sx, sy); };
  photoLayer_->at = [this](double px, double py, double scale, const MapScale& sx, const MapScale& sy) { return photoAt(px, py, scale, sx, sy); };
  extraLayers.photos = photoLayer_.get();
  // 3.0.0: remote players on the big map (game.cpp builds BigMapHost without this callback)
  std::weak_ptr<bool> aliveForMap = alive_;
  bigMapRemoteOwner = alive_;
  setBigMapRemoteProvider([this, aliveForMap]() -> std::vector<BigMapHost::RemotePlayer> {
    std::vector<BigMapHost::RemotePlayer> out;
    if (!aliveForMap.lock()) return out;
    for (const RemoteMarker& m : remoteMarkers()) out.push_back(BigMapHost::RemotePlayer{m.id, m.name, m.x, m.z, m.yaw, m.paint, m.speedKmh, m.vehicleKind});
    return out;
  });
  // (the server of the settings: the one this game talks to – netBeforeStart may have set it already)
  client.setServer(serverOf(host.settings->server));
  if (!client.url.empty() && (client.status == "none" || client.status == "connecting") && !client.info) client.connect().detach();
  // (the server may have answered before the game was built: netBeforeStart)
  tryJoin();
}

Online::~Online() {
  *alive_ = false;
  if (bigMapRemoteOwner == alive_) {
    setBigMapRemoteProvider(nullptr);
    bigMapRemoteOwner.reset();
  }
  if (host.onlineActive) host.onlineActive(false);
  // 2.4 (lane p)
  if (extraLayers.photos == photoLayer_.get()) extraLayers.photos = nullptr;
  if (viewer) viewer->close();
  viewer.reset();
  if (unlisten_) unlisten_();
  dom::window().off("online", onlineListener_);
  dom::document().off("visibilitychange", visibilityListener_);
  sync.pulled = [](const std::string&, const Json&) {};
  if (session) session->leave();
  if (host.collider) host.collider->remove("netplayers");
  if (host.scene) host.scene->remove(remote_.group);
}

std::string Online::t(const std::string& key, const std::vector<std::pair<std::string, std::string>>& p) const { return tr(key, host.settings->lang, TrParams(p)); }

void Online::tryJoin() {
  if (!joinCode || !client.has("multiplayer") || session) return;
  if (client.signedIn()) {
    const std::string code = *joinCode;
    joinCode.reset();
    join(code);
  } else if (client.info && client.token.empty() && !guestTold_) {
    guestTold_ = true;
    host.message(t("net.joinAsGuest", {{"code", *joinCode}}), "");
  }
}

void Online::account(std::function<void()> back) { showAccount(*this, std::move(back)); }

void Online::together(std::function<void()> back) {
  showTogether(*this, back, [this, back] { showAccount(*this, [this, back] { together(back); }); });
}

void Online::pulled(const std::string& kind) {
  if (kind == "settings") {
    // (the stored settings are the merged ones now – the device's own kept as they were)
    *host.settings = loadSettings();
    if (host.settingsChanged) host.settingsChanged();
  } else if (kind == "results") {
    if (host.faultsChanged) host.faultsChanged();
  }
}

void Online::setServer(const std::string& url) {
  leave();
  images.clear();  // 2.4 (lane p)
  client.setServer(url);
  host.settings->server = settingOf(client.url);
  saveSettings(*host.settings);
  client.connect().detach();
}

// ---------------------------------------------------------------- photos (2.4, lane p)

namespace {

/** (back from screen to world: the scale and the offset of the two functions) – west, south, east, north */
std::array<double, 4> visibleBox(const MapScale& sx, const MapScale& sy, double W, double H) {
  double k = sx(1) - sx(0);
  if (k == 0) k = 1;
  const double x0 = (0 - sx(0)) / k;
  const double x1 = (W - sx(0)) / k;
  const double z0 = (0 - sy(0)) / k;
  const double z1 = (H - sy(0)) / k;
  const auto [n, w] = worldToLatLon(x0, z0);
  const auto [s, e] = worldToLatLon(x1, z1);
  return {std::min(w, e), std::min(s, n), std::max(w, e), std::max(s, n)};
}

}  // namespace

void Online::drawPhotos(const Ctx2D& g, double W, double H, double scale, const MapScale& sx, const MapScale& sy) {
  if (!client.has("images") || scale < 0.03) return;
  const auto [w, s, e, n] = visibleBox(sx, sy, W, H);
  images.want(w, s, e, n);
  g.save();
  g.textAlign("center");
  g.textBaseline("middle");
  for (const auto& [id, img] : images.all()) {
    const auto [x, z] = latLonToWorld(img.lat, img.lon);
    const double px = sx(x);
    const double py = sy(z);
    if (px < -12 || py < -12 || px > W + 12 || py > H + 12) continue;
    const bool pano = img.kind == "pano360";
    g.fillStyle(pano ? "#7a3fd1" : "#d9822b");
    g.strokeStyle("#ffffff");
    g.lineWidth(1.5);
    g.beginPath();
    g.arc(px, py, 9, 0, M_PI * 2);
    g.fill();
    g.stroke();
    // (which way it looks: a small wedge)
    if (std::isfinite(img.heading) && !pano) {
      const double a = img.heading * M_PI / 180;
      g.beginPath();
      g.moveTo(px + std::sin(a) * 15, py - std::cos(a) * 15);
      g.lineTo(px + std::sin(a + 0.5) * 9, py - std::cos(a + 0.5) * 9);
      g.lineTo(px + std::sin(a - 0.5) * 9, py - std::cos(a - 0.5) * 9);
      g.closePath();
      g.fill();
    }
    g.fillStyle("#ffffff");
    g.font("700 10px system-ui, sans-serif");
    g.fillText(pano ? "360" : "📷", px, py + 1);
  }
  g.restore();
}

std::function<void()> Online::photoAt(double px, double py, double scale, const MapScale& sx, const MapScale& sy) {
  if (!client.has("images") || scale < 0.03) return nullptr;
  const ServerImage* best = nullptr;
  double bd = 16;
  for (const auto& [id, img] : images.all()) {
    const auto [x, z] = latLonToWorld(img.lat, img.lon);
    const double d = std::hypot(sx(x) - px, sy(z) - py);
    if (d < bd) {
      bd = d;
      best = &img;
    }
  }
  if (!best) return nullptr;
  const ServerImage pick = *best;
  return [this, pick] { openImage(pick); };
}

Task<std::vector<StreetImage>> Online::realityImages(double lat, double lon) {
  std::vector<StreetImage> out;
  if (!client.has("images")) co_return out;
  const std::shared_ptr<bool> alive = alive_;
  const double d = 0.004;
  images.want(lon - d, lat - d, lon + d, lat + d);
  // (what is known already, and a moment for the rest to come)
  co_await plat::sleep(900);
  if (!*alive) co_return out;
  // (a private picture is fetched with the token, whole – only the nearest few of those)
  int privates = 0;
  const double k = std::cos(lat * M_PI / 180);
  std::vector<ServerImage> near = images.near(lat, lon, 400);
  std::stable_sort(near.begin(), near.end(), [&](const ServerImage& a, const ServerImage& b) {
    return std::hypot(a.lat - lat, (a.lon - lon) * k) < std::hypot(b.lat - lat, (b.lon - lon) * k);
  });
  if (near.size() > 40) near.resize(40);
  for (const ServerImage& img : near) {
    if (img.visibility == "private" && ++privates > 6) continue;
    std::string thumb, url;
    bool ok = true;
    try {
      thumb = co_await urls.url(img, "thumb");
      url = co_await urls.url(img, "file");
    } catch (const std::exception&) {
      ok = false;  // (that one could not be fetched)
    }
    if (!*alive) co_return out;
    if (!ok) continue;
    StreetImage s;
    s.source = "local";
    s.id = "server:" + img.id;
    s.lat = img.lat;
    s.lon = img.lon;
    s.heading = img.heading;
    s.pano = img.kind == "pano360";
    s.time = img.taken.empty() ? JS_NAN : parseDateMs(img.taken);
    s.author = img.ownerName;
    s.thumb = thumb;
    s.url = url;
    s.full = url;
    s.title = !img.title.empty() ? img.title : t("net.photoBy", {{"name", img.ownerName.empty() ? "?" : img.ownerName}});
    s.located = true;
    out.push_back(std::move(s));
  }
  co_return out;
}

void Online::openImage(const ServerImage& img, std::function<void()> back) {
  showImage(*this, img, back ? std::move(back) : [] {});
}

void Online::renderViewer(Renderer& renderer, const dom::El& canvas) {
  if (viewer && viewer->closed()) viewer.reset();
  if (viewer) viewer->render(renderer, canvas);
}

// ---------------------------------------------------------------- each frame

void Online::frame(double dt, const Snapshot* me) {
  ended_.reset();
  if (!client.url.empty()) {
    lookT_ += dt;
    if (lookT_ >= 3) {
      lookT_ = 0;
      if (sync.possible()) {
        sync.look();
        if (sync.due()) sync.sync(true).detach();
      }
    }
    // (now and then all of it: another device may have changed something)
    syncT_ += dt;
    if (syncT_ >= 300) {
      syncT_ = 0;
      if (sync.possible()) sync.sync().detach();
    }
  }
  MultiplayerSession* ses = session.get();
  if (!ses) {
    if (colliderOn_) clearOthers();
    return;
  }
  ses->tick(me);
  if (!session) return;
  const double now = plat::nowMs();
  shown_.clear();
  for (const Player* p : ses->playerList()) {
    if (ses->stale(*p, now)) continue;
    Shown s;
    s.id = p->id;
    s.name = p->name;
    if (p->track.sample(now, s.s)) shown_.push_back(std::move(s));
  }
  remote_.update(shown_, now / 1000, dt, me ? me->x : std::numeric_limits<double>::quiet_NaN(), me ? me->z : std::numeric_limits<double>::quiet_NaN());
  // 3.0.0: emote carried in Snapshot::more.emote by remote peers -> HUD toast (the bubble is already shown)
  for (const EmoteNotice& en : remote_.takeEmoteNotices()) {
    std::string name;
    if (ses) {
      auto it = ses->players.find(en.id);
      if (it != ses->players.end()) name = it->second.name;
    }
    if (host.message) host.message(name.empty() ? std::string("Player") : name, en.text);
  }
  remoteTickT_ += dt;
  if (remoteTickT_ >= 0.25) {
    remoteTickT_ = 0;
    if (host.remoteChanged) host.remoteChanged();
  }
  // the others' boxes: the player's vehicle stops at them (nothing more – no physics between players)
  if (host.collider) {
    host.collider->remove("netplayers");
    segments_ = remote_.segments();
    CollisionSource src;
    src.key = "netplayers";
    src.segments = &segments_;
    host.collider->add(src);
  }
  colliderOn_ = true;
}

void Online::clearOthers() {
  remote_.clear();
  if (host.collider) host.collider->remove("netplayers");
  colliderOn_ = false;
}

void Online::obstacles(std::vector<PlayerState>& into) const {
  if (!session) return;
  for (const PlayerBox& b : remote_.boxes) {
    PlayerState s;
    s.x = b.x;
    s.y = b.y;
    s.z = b.z;
    s.yaw = b.yaw;
    s.speed = b.speed;
    s.length = b.length;
    s.width = b.width;
    into.push_back(s);
  }
}

std::vector<Online::Other> Online::others() const {
  std::vector<Other> out;
  if (!session) return out;
  for (const Player* p : session->playerList()) out.push_back(Other{p->id, p->name, p->host, p->track.latest()});
  return out;
}

std::vector<Online::RemoteMarker> Online::remoteMarkers() const {
  std::vector<RemoteMarker> out;
  if (!session) return out;
  const double now = plat::nowMs();
  for (const Player* p : session->playerList()) {
    if (!p || !p->track.latest() || session->stale(*p, now)) continue;
    Snapshot sampled;
    const Snapshot& s = p->track.sample(now, sampled) ? sampled : *p->track.latest();
    RemoteMarker m;
    m.id = p->id;
    m.name = p->name;
    m.x = s.x;
    m.z = s.z;
    m.yaw = s.yaw;
    m.paint = std::string(s.paint);
    m.speedKmh = std::abs(s.speed) * 3.6;
    m.vehicleKind = s.kind;
    out.push_back(std::move(m));
  }
  return out;
}

bool Online::sendEmote(const std::string& text) {
  std::string clean;
  for (const char ch : text)
    if (static_cast<unsigned char>(ch) >= 0x20) clean.push_back(ch);
  while (!clean.empty() && clean.front() == ' ') clean.erase(clean.begin());
  while (!clean.empty() && clean.back() == ' ') clean.pop_back();
  if (clean.empty() || clean.size() > 70) clean.resize(70);
  if (clean.empty()) return false;
  const double nowSec = plat::nowMs() / 1000.0;
  if (session && !session->you.empty()) remote_.showBubble(session->you, clean, nowSec, 5.0);
  if (!session || !session->open()) return false;
  Json data = Json::makeObject();
  data.set("text", Json(clean));
  data.set("t", Json(plat::nowMs()));
  return session->event("emote", data);
}

void Online::receiveEmote(const std::string& id, const std::string& text) {
  if (text.empty()) return;
  std::string name;
  if (session) {
    auto it = session->players.find(id);
    if (it != session->players.end()) name = it->second.name;
  }
  if (name.empty()) name = "Player";
  remote_.showBubble(id, text, plat::nowMs() / 1000.0, 5.0);
  if (host.message) host.message(name, text);
}

std::vector<RemoteHorn> Online::takeRemoteHorns() {
  std::vector<RemoteHorn> out = remote_.takeHorns();
  for (RemoteHorn& h : out) {
    if (session) {
      auto it = session->players.find(h.id);
      if (it != session->players.end() && !it->second.name.empty()) h.name = it->second.name;
    }
  }
  return out;
}

// ---------------------------------------------------------------- playing together

void Online::join(const std::string& code, const std::string& guest) {
  leave();
  SessionOptions o;
  o.url = socketUrl(client.url, code, client.token, guest);
  o.code = code;
  o.events.line = [this](const ChatLine& l) { chatLine(l); };
  o.events.players = [this] {
    if (redraw) redraw();
  };
  o.events.hello = [this](const std::string& map, const std::string&) {
    if (!map.empty() && host.mapStamp && map != host.mapStamp()) host.message(t("net.mapDiffers"), "");
    if (redraw) redraw();
  };
  o.events.ended = [this](const std::string& reason) {
    // (kept until the next frame: this runs inside the session)
    if (session) ended_ = std::move(session);
    clearOthers();
    if (host.onlineActive) host.onlineActive(false);
    static const std::map<std::string, std::string> why = {{"kicked", "net.kicked"},       {"refused", "net.refused"},     {"lost", "net.lost"},
                                                           {"full", "net.full"},           {"not_found", "net.errNotFound"}, {"guests_not_allowed", "net.noGuests"},
                                                           {"bad_token", "net.errToken"},  {"unauthorized", "net.errToken"}, {"host_left", "net.hostLeft"},
                                                           {"replaced", "net.replaced"}};
    if (reason != "left") {
      auto it = why.find(reason);
      host.message(t(it != why.end() ? it->second : "net.sessionEnded"), "");
    }
    if (redraw) redraw();
  };
  // --- 2.6 lane g: other players' world events go to the game (its doors) ---
  o.events.event = [this](const std::string& id, const std::string& kind, const Json& data) {
    if (kind == "emote" || kind == "chat") {
      std::string text;
      if (data.isString()) text = data.str;
      else if (data.isObject()) {
        if (data.at("text").isString()) text = data.at("text").str;
        else if (data.at("msg").isString()) text = data.at("msg").str;
        else if (data.at("emote").isString()) text = data.at("emote").str;
      }
      if (!text.empty() && (!session || id != session->you)) receiveEmote(id, text);
    }
    if (onEvent) onEvent(id, kind, data);
  };
  // --- 2.6 lane g: end ---
  o.events.error = [this](const std::string& c) {
    if (c == "rate_limited") host.message(t("net.slowDown"), "");
  };
  session = std::make_unique<MultiplayerSession>(std::move(o));
  if (host.onlineActive) host.onlineActive(true);
  if (redraw) redraw();
}

void Online::leave() {
  std::unique_ptr<MultiplayerSession> s = std::move(session);
  if (s) {
    s->leave();
    ended_ = std::move(s);
  }
  clearOthers();
  if (host.onlineActive) host.onlineActive(false);
}

void Online::hidden() {
  if (sync.possible()) {
    sync.look();
    sync.sync(true).detach();
  }
}

void Online::chatLine(const ChatLine& l) {
  MultiplayerSession* ses = session.get();
  if (l.system) {
    std::string name = l.name;
    if (name.empty() && ses) {
      auto it = ses->players.find(l.id);
      if (it != ses->players.end()) name = it->second.name;
    }
    const std::string key = l.text == "join" ? "net.joined" : l.text == "leave" ? "net.left" : "net.newHost";
    host.message(t(key, {{"name", name}}), "");
    // --- 2.6.x lane editor: a newcomer is told the doors' state ---
    if (l.text == "join" && onJoin) onJoin(l.id);
    // --- 2.6.x lane editor: end ---
  } else if (!ses || l.id != ses->you) {
    host.message(l.name, l.text);
    remote_.showBubble(l.id, l.text, plat::nowMs() / 1000.0, 5.0);
  }
  if (onChat) onChat(l);
  if (redraw) redraw();
}

}  // namespace fs::net
