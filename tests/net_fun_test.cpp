// LINK: ui reality i18n game sim audio render engine world geo core platform net input patch editor worldgen
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 multiplayer fun & drivesim.org v2.8.0 (API 1.0.0) compatibility test:
 *  - Snapshot JSON round-trip for paint, body, tuning, drift, horn, emote (+ legacy snapshots with no extras);
 *  - RemotePlayers: real paint, car body, 3D tuning accents, rear-tyre drift smoke, chat/emote bubbles
 *    with 5 s expiry, rising-edge horn within 120 m;
 *  - BigMap: remote players drawn with name badges, click opens card with "Teleport to Player" calling host.teleport;
 *  - Hud: remote players on minimap, off-radar border chevrons with distance, live racing leaderboard,
 *    in-drive online quick-emote bar;
 *  - Official drivesim.org server preset and invite link helpers.
 */
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "game/address.h"
#include "game/mapreports.h"
#include "game/nav.h"
#include "game/settings.h"
#include "game/track.h"
#include "i18n/index.h"
#include "net/multiplayer.h"
#include "net/netrender.h"
#include "net/online.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/native/canvas_native.h"
#include "platform/native/dom_native.h"
#include "platform/native/maps_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "tests/town.h"
#include "ui/bigmap.h"
#include "ui/hud.h"
#include "ui/netpanels.h"
#include "ui/maplayers.h"
#include "world/world.h"

using namespace fs;
using dom::El;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
  }
}

bool hasText(const std::vector<std::string>& texts, const std::string& part) {
  for (const std::string& t : texts)
    if (t.find(part) != std::string::npos) return true;
  return false;
}

bool domHas(const El& root, const std::string& part) {
  return root && dom::native::text(root).find(part) != std::string::npos;
}

void settle() {
  for (int i = 0; i < 8; i++) {
    plat::native::drain();
    plat::native::runFrames();
  }
}

void pointer(const El& c, const std::string& type, double x, double y) {
  dom::Event e;
  e.type = type;
  e.clientX = x;
  e.clientY = y;
  e.pointerId = 1;
  e.pointerType = "touch";
  dom::native::dispatch(c, e);
}

}  // namespace

int main() {
  plat::native::manualClock(true);
  dom::native::reset();

  // ---------------------------------------------------------------------------------------------
  // 1. Wire protocol round-trip + RemotePlayers: paint, body, tuning, drift smoke, bubbles & horns
  // ---------------------------------------------------------------------------------------------
  std::printf("  wire compatibility, paint/body/tuning, drift smoke, bubbles & horns\n");
  {
    const std::string wire = R"({"time":1000,"kind":"car","paint":"#ff3300","x":10,"y":0.1,"z":-5,"yaw":0.4,"speed":14.2,"steer":0.1,"lights":1,"signal":0,"brake":false,"horn":true,"body":"e39","drift":0.85,"tuning":"sp=gt_wing;wb=1;lp=1;dif=1;exh=quad_w8;rh=-35;col=ff3300","extraFuture":42})";
    Json doc;
    check(Json::parse(wire, doc), "v2.8.0 snapshot with extra fields parses");
    const std::optional<net::Snapshot> cleaned = net::cleanSnapshot(doc);
    check(cleaned && cleaned->paint == "#ff3300" && cleaned->horn, "cleanSnapshot keeps paint and horn");
    check(cleaned && cleaned->more.at("body").isString() && cleaned->more.at("body").str == "e39", "body survives in more");
    check(cleaned && cleaned->more.at("drift").isNumber() && std::abs(cleaned->more.at("drift").number - 0.85) < 1e-9, "drift survives in more");
    check(cleaned && cleaned->more.at("tuning").isString() && cleaned->more.at("tuning").str.find("gt_wing") != std::string::npos, "tuning survives in more");
    check(cleaned && cleaned->more.at("extraFuture").isNumber() && cleaned->more.at("extraFuture").number == 42, "unknown future fields relay untouched");
    const Json sent = net::snapshotJson(*cleaned);
    check(sent.at("paint").isString() && sent.at("paint").str == "#ff3300", "snapshotJson writes paint");
    check(sent.at("body").isString() && sent.at("body").str == "e39", "snapshotJson relays more.body");
    check(sent.at("drift").isNumber() && std::abs(sent.at("drift").number - 0.85) < 1e-9, "snapshotJson relays more.drift");
    check(sent.at("extraFuture").isNumber() && sent.at("extraFuture").number == 42, "snapshotJson relays unknown fields");

    net::RemotePlayers rp;
    std::vector<net::Shown> list;
    net::Shown sh;
    sh.id = "p2";
    sh.name = "Anna";
    sh.s = *cleaned;
    sh.s.x = 12;
    sh.s.z = 3;
    list.push_back(sh);
    double t = 100.0;
    for (int i = 0; i < 6; i++) {
      rp.update(list, t, 0.1, 0.0, 0.0);
      t += 0.1;
    }
    check(rp.drawnCount() == 1, "remote player drawn");
    check(rp.paintHexOf("p2") == 0xff3300, "real paint #ff3300 applied (not grey)");
    check(rp.bodyOf("p2") == "e39", "real car body e39 selected");
    check(rp.accentCountOf("p2") >= 5, "3D tuning accents attached (wing, widebody, diffuser, quad exhaust, drop)");
    check(rp.smokeEmitted() > 0 && rp.activeSmokeCount() > 0, "tyre smoke emitted when drift > 0.4");

    // Horn: rising edge within 120 m detected once; held does not retrigger.
    std::vector<net::RemoteHorn> horns = rp.takeHorns();
    check(horns.size() == 1 && horns[0].id == "p2" && horns[0].dist > 0 && horns[0].dist <= 120.0, "remote horn rising edge within 120 m detected once");
    rp.update(list, t, 0.1, 0.0, 0.0);
    check(rp.takeHorns().empty(), "held horn does not retrigger");

    // Release and press again far away (> 120 m): ignored.
    sh.s.horn = false;
    list[0] = sh;
    rp.update(list, t += 0.1, 0.1, 500.0, 500.0);
    sh.s.horn = true;
    list[0] = sh;
    rp.update(list, t += 0.1, 0.1, 500.0, 500.0);
    check(rp.takeHorns().empty(), "horn beyond 120 m is silent");

    // Press again within 120 m: detected.
    sh.s.horn = false;
    list[0] = sh;
    rp.update(list, t += 0.1, 0.1, 12.0, 10.0);
    sh.s.horn = true;
    list[0] = sh;
    rp.update(list, t += 0.1, 0.1, 12.0, 10.0);
    horns = rp.takeHorns();
    check(horns.size() == 1 && horns[0].id == "p2", "re-pressed horn near listener detected");

    // Speech bubble: activates via emote in more.emote, emits a HUD toast notice, expires after ~5 s.
    sh.s.more.set("emote", Json("Nice drift!"));
    sh.s.more.set("emoteAt", Json(12345.0));
    list[0] = sh;
    rp.update(list, t += 0.1, 0.1, 12.0, 10.0);
    check(rp.hasBubble("p2", t) && rp.bubbleText("p2") == "Nice drift!", "emote in more activates floating bubble");
    const std::vector<net::EmoteNotice> notices = rp.takeEmoteNotices();
    check(notices.size() == 1 && notices[0].text == "Nice drift!", "emote also emits HUD toast notice once");
    rp.update(list, t += 0.1, 0.1, 12.0, 10.0);
    check(rp.takeEmoteNotices().empty(), "same emote in repeated snapshots does not spam toast");
    rp.update(list, t += 6.0, 0.1, 12.0, 10.0);
    check(!rp.hasBubble("p2", t) && rp.bubbleText("p2").empty(), "speech bubble expires after ~5 seconds");
    rp.showBubble("p2", "Follow me!", t, 5.0);
    check(rp.hasBubble("p2", t + 1.0) && !rp.hasBubble("p2", t + 6.0), "showBubble respects 5 s window");

    // Audio helper is a safe no-op with no WebAudio context (headless).
    net::playRemoteHorn(AudioContext(), AudioNode(), 2.0, 3.0, 5.0);

    // Remove the player: smoke stops emitting, state clears cleanly.
    rp.update({}, t + 0.1, 0.1, 0.0, 0.0);
    check(rp.drawnCount() == 0, "player dropped when leaving");
    rp.clear();

    // Legacy / drivesim.org v2.8.0 snapshot with no paint/body/tuning/drift renders cleanly with defaults.
    const std::string legacyWire = R"({"time":2000,"kind":"car","x":1,"y":0,"z":2,"yaw":0,"speed":3,"horn":false})";
    Json legacyDoc;
    check(Json::parse(legacyWire, legacyDoc), "legacy snapshot parses");
    const std::optional<net::Snapshot> legacy = net::cleanSnapshot(legacyDoc);
    check(legacy && legacy->paint.empty() && legacy->more.isObject(), "legacy snapshot has no paint and empty more");
    net::Shown old;
    old.id = "old";
    old.name = "Legacy";
    old.s = *legacy;
    rp.update({old}, 10.0, 0.1, 0.0, 0.0);
    check(rp.drawnCount() == 1 && rp.bodyOf("old").empty(), "legacy peer renders with safe compact default");
    check(rp.paintHexOf("old") == 0xc8ccd2, "legacy peer gets safe fallback paint");
    check(rp.accentCountOf("old") == 0 && rp.smokeEmitted() == 0, "legacy peer gets no tuning accents and no smoke");
    check(rp.takeHorns().empty(), "legacy peer without horn data is silent");
    // Older peer JSON: unknown fields don't break parsing, missing fields get defaults.
    const std::string unknownWire = R"({"time":3000,"kind":"bus","x":5,"y":0,"z":6,"future":{"a":[1,2,3]},"paint":"invalid"})";
    Json unknownDoc;
    check(Json::parse(unknownWire, unknownDoc), "older peer snapshot parses");
    const std::optional<net::Snapshot> unknown = net::cleanSnapshot(unknownDoc);
    check(unknown && unknown->paint.empty() && unknown->more.at("future").isObject(), "invalid paint rejected, unknown JSON preserved");
    rp.clear();
  }

  // ---------------------------------------------------------------------------------------------
  // 2. BigMap: remote players drawn, clicking opens "Teleport to Player" card & calls host.teleport
  // ---------------------------------------------------------------------------------------------
  std::printf("  BigMap remote players + click-to-teleport\n");
  {
    TownOptions opt;
    Town town = makeTown(opt);
    World& world = *town.world;
    const double carX = 100, carZ = 150;
    DrivenPath path(nullptr);
    for (double z = 0; z <= carZ; z += 10) path.add(carX, z);

    std::vector<SpawnJson> teleported;
    std::vector<BigMapHost::RemotePlayer> remoteList;
    BigMapHost host;
    host.world = &world;
    host.net = []() -> NetIndex* { return nullptr; };
    host.lang = [] { return std::string("en"); };
    host.car = [&] { return BigMapHost::Car{carX, carZ, 0}; };
    host.path = &path;
    host.spotAt = [](double x, double z) -> std::optional<SpawnJson> {
      SpawnJson s;
      s.kind = "street";
      s.name = "Road";
      s.x = x;
      s.z = z;
      return s;
    };
    host.canTeleport = [] { return true; };
    host.teleport = [&teleported](const SpawnJson& s) { teleported.push_back(s); };
    host.loadAddresses = []() -> Task<AddressIndex*> { co_return nullptr; };
    host.spotOf = [](const AddressHit&) -> std::optional<SpawnJson> { return std::nullopt; };
    host.startTrip = [](const std::vector<SpawnJson>&, bool, const TourPreview*) {};
    host.planTour = [](double, std::optional<SpawnJson>, std::function<void(double)>) -> Task<std::optional<TourPreview>> { co_return std::nullopt; };
    host.roadsKnown = [] { return false; };
    host.tourPrefs = [] { return TourPrefs{}; };
    host.setTourPrefs = [](const TourPrefs&) {};
    host.tripActive = [] { return false; };
    host.endTrip = [] {};
    host.latLon = [](double x, double z) { return std::pair<double, double>(51.25 - z * 1e-5, 9.4 + x * 1e-5); };
    host.aerial = [] { return false; };
    host.setAerial = [](bool) {};
    host.close = [] {};
    host.remotePlayers = [&remoteList]() { return remoteList; };

    std::vector<BigMapHost::RemotePlayer> players = {
        BigMapHost::RemotePlayer{"p2", "AnnaOnline", carX + 120.0, carZ, 0.0, "#ff3300", 72.0, "car"},
    };
    remoteList = players;

    BigMap map(host);
    map.open(dom::body());
    El c = dom::body().querySelector(".bigmap canvas");
    dom::native::setRect(c, {0, 0, 400, 600});
    settle();
    Canvas mapCv(c);
    const auto texts = canvasNative::texts(mapCv.getContext2D());
    check(hasText(texts, "AnnaOnline"), "BigMap draws remote player name badge");
    check(hasText(texts, "AnnaO") || hasText(texts, "AnnaOnline"), "BigMap remote label visible");
    // Initial scale is 0.22 centred on the car: remote player at (carX + 120, carZ) is at (200 + 26.4, 300).
    const double sx = 200.0 + 120.0 * 0.22;
    const double sy = 300.0;
    pointer(c, "pointerdown", sx, sy);
    pointer(c, "pointerup", sx, sy);
    settle();
    El bar = dom::body().querySelector(".bm-spot");
    check(bar && !bar.hidden(), "clicking remote player opens spot card");
    check(domHas(bar, "AnnaOnline"), "spot card shows the remote player's name");
    El go = bar.querySelector(".bm-remote-teleport");
    check(static_cast<bool>(go) && dom::native::text(go).find("Teleport to") != std::string::npos, "spot card offers Teleport to Player button");
    if (go) go.click();
    settle();
    check(teleported.size() == 1 && std::fabs(teleported[0].x - (carX + 120.0)) < 0.5 && std::fabs(teleported[0].z - carZ) < 0.5,
          "Teleport to Player calls host.teleport at the player's position");
    map.close();

    // No remote players: map still works (empty provider path)
    remoteList.clear();
    BigMap plain(host);
    plain.open(dom::body());
    El c2 = dom::body().querySelector(".bigmap canvas");
    dom::native::setRect(c2, {0, 0, 400, 600});
    settle();
    check(plain.isOpen(), "map opens with no remote players");
    plain.close();
  }

  // ---------------------------------------------------------------------------------------------
  // 3. HUD: remote players on minimap, off-radar chevron + distance, race leaderboard, quick emotes
  // ---------------------------------------------------------------------------------------------
  std::printf("  HUD remote minimap markers, off-radar chevrons, leaderboard & quick emotes\n");
  {
    WorldJson json;
    json.version = 1;
    json.meta.name = "Baunatal";
    json.meta.minX = -500;
    json.meta.minZ = -500;
    json.meta.maxX = 500;
    json.meta.maxZ = 500;
    json.meta.tileSize = 500;
    SpawnJson spawn;
    spawn.name = "Baunatal";
    spawn.kind = "street";
    json.spawns.push_back(spawn);
    World world(std::move(json));
    Settings settings;
    settings.lang = "en";
    settings.menuStyle = "classic";
    settings.transmission = "manual";
    settings.hudRules = true;
    const dom::El root = dom::el("div");
    dom::body().append(root);
    Hud hud(root, settings, world);

    const std::string ping = tr("net.shareText", "en", TrParams{{"code", "ABCDEF"}});
    check(ping.find("ABCDEF") != std::string::npos, "net.shareText formats invite message with session code");
    check(std::string(OFFICIAL_SERVER) == "https://drivesim.org", "official server is drivesim.org");
    check(net::serverOf("") == OFFICIAL_SERVER && net::serverOf("none").empty(), "serverOf maps '' to drivesim.org and 'none' to none");
    check(net::settingOf(OFFICIAL_SERVER).empty() && net::settingOf("https://custom.test") == "https://custom.test", "settingOf round-trips official vs custom");
    const std::string link = net::gameLink("https://drivesim.org/", OFFICIAL_SERVER, {{"join", "ABCDEF"}});
    check(link.find("server=https%3A%2F%2Fdrivesim.org") != std::string::npos && link.find("join=ABCDEF") != std::string::npos, "invite link contains server and ?join=CODE");

    int painted = 0;
    Canvas mapCanvas(256, 256);
    hud.screen = Hud::Screen{.canvas = mapCanvas, .drawn = [&painted] { painted++; }};
    HudState s;
    s.speedKmh = 42;
    s.limit = 50;
    s.showDash = true;
    s.gear = "3";
    s.rpm = 2000;
    s.x = 100.0;
    s.z = 100.0;
    s.yaw = 0.0;
    s.navText = "Main Street";
    // One nearby player inside the minimap, one far off-radar (1200 m east -> 1.2 km).
    HudState::RemotePlayer nearP;
    nearP.id = "p2";
    nearP.name = "NearPal";
    nearP.x = 100.0 + 12.0;
    nearP.z = 100.0 - 8.0;
    nearP.yaw = 0.5;
    nearP.paint = "#ff3300";
    nearP.speedKmh = 55.0;
    HudState::RemotePlayer farP;
    farP.id = "p3";
    farP.name = "FarPal";
    farP.x = 100.0 + 1200.0;  // east of the player -> right edge in heading-up map
    farP.z = 100.0;
    farP.yaw = 0.0;
    farP.paint = "#38b6ff";
    farP.speedKmh = 110.0;
    s.remotePlayers = {nearP, farP};

    hud.update(s, 1.0);
    check(painted == 1, "minimap painted into HUD screen canvas");
    {
      const auto texts = canvasNative::texts(mapCanvas.getContext2D());
      check(hasText(texts, "NearPal"), "HUD minimap draws nearby player nickname");
      check(hasText(texts, "1.2 km"), "HUD minimap draws off-radar distance chevron label (1.2 km)");
      check(hasText(texts, "FarPal"), "HUD minimap labels the off-radar player");
    }

    // Live racing leaderboard card
    check(root.querySelector(".race-board") && root.querySelector(".race-board").hidden(), "race board hidden when not racing");
    s.raceActive = true;
    s.raceDrift = false;
    s.raceStandings = {
        HudState::RaceStandingItem{"You", true, false, 2, 520.0, "LEAD"},
        HudState::RaceStandingItem{"AnnaBot", false, false, 2, 504.0, "+0.6s"},
        HudState::RaceStandingItem{"BobOnline", false, true, 1, 410.0, "+4.4s"},
    };
    hud.update(s, 1.2);
    const El board = root.querySelector(".race-board");
    check(board && !board.hidden(), "race board visible while racing");
    check(domHas(board, "RACE STANDINGS") && domHas(board, "You") && domHas(board, "AnnaBot") && domHas(board, "LEAD") && domHas(board, "+0.6s"),
          "race board shows standings, lap/delta");
    s.raceActive = false;
    hud.update(s, 1.4);
    check(board.hidden(), "race board hides when race ends");

    // In-drive online quick-emote bar
    const El onlineBar = root.querySelector(".hud .online-quickchat");
    check(onlineBar && onlineBar.hidden(), "online quick-chat bar hidden offline");
    int emoteSent = 0;
    std::string lastEmote;
    hud.onOnlineEmote = [&](const std::string& text) {
      emoteSent++;
      lastEmote = text;
    };
    hud.setOnlineActive(true);
    s.onlineActive = true;
    hud.update(s, 1.6);
    check(onlineBar && !onlineBar.hidden(), "online quick-chat bar shown in session");
    const auto buttons = root.querySelectorAll(".hud .online-quickchat button");
    check(buttons.size() == 6, "six 1-click quick-emote buttons built (Hi!, Follow me!, Drift!, Race?, Nice!, Wait up!)");
    if (!buttons.empty()) buttons[0].click();
    check(emoteSent == 1 && lastEmote == "Hi!", "quick-emote button fires callback");
    bool foundDrift = false;
    for (const El& b : buttons)
      if (dom::native::text(b) == "Drift!") foundDrift = true;
    check(foundDrift, "Drift! quick emote available");
    hud.setOnlineActive(false);
    s.onlineActive = false;
    hud.update(s, 1.8);
    check(onlineBar.hidden(), "online quick-chat bar hides after leaving session");
  }

  // ---------------------------------------------------------------------------------------------
  // 4. Server preset UX: offline together panel offers drivesim.org (v2.8.0) quick chip
  // ---------------------------------------------------------------------------------------------
  std::printf("  drivesim.org (v2.8.0) quick-select preset in net panel\n");
  {
    Settings settings;
    settings.lang = "en";
    settings.server = NO_SERVER;
    net::OnlineHost h;
    h.settings = &settings;
    const dom::El panelRoot = dom::el("div");
    dom::body().append(panelRoot);
    h.show = [panelRoot](const El& node) { panelRoot.append(node); };
    net::Online on(h);
    bool backCalled = false;
    net::showTogether(on, [&] { backCalled = true; }, [] {});
    const std::string panelText = dom::native::text(panelRoot);
    check(panelText.find("drivesim.org (v2.8.0)") != std::string::npos, "together panel offers drivesim.org (v2.8.0) preset chip");
    const El chip = panelRoot.querySelector(".net-server-official");
    check(static_cast<bool>(chip), "official server chip present in panel DOM");
    (void)backCalled;
  }

  if (failures) {
    std::fprintf(stderr, "net_fun_test: %d failed\n", failures);
    return 1;
  }
  std::printf("net_fun_test: ok\n");
  return 0;
}
