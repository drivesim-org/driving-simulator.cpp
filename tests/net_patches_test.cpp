// SPDX-License-Identifier: AGPL-3.0-only
/**
 * G4 (docs/EDITOR.md 3.7, 7.3): the server workflow of the world editor's patches – the review queue
 * in the game's admin panel (ui/patchqueue.h, net/patchreview.h), what the player learns of it
 * (patch/store_upload.h refreshPatchStates: the state and the admin's note) and the credits (the
 * applied list, patch::credits).
 *
 * First without a server: what the game reads of the server's answers.  Then against the real server
 * of driving-simulator.ts, branch `server/patches` (tools/net-server.mjs; CI: the job "Real server",
 * step "Real server (patches)"), the whole round trip, the admin pressing the queue's buttons:
 *
 *   a player sends a patch (and a guest another one) → the admin's queue lists them → the admin looks at
 *   one on the map, reads the stored report, downloads one → accepts the player's with a note, rejects the
 *   guest's with one → the player's game says "accepted" and shows the note → two accepted patches merged
 *   into one file → the player's marked "part of the map" → the player's game says so, and the credits
 *   name the account that sent it → the guest's deleted.
 *
 *   node tools/net-server.mjs <driving-simulator.ts at server/patches>/server -- build/net_patches_test
 *
 * Without FS_TEST_SERVER the second part says so and passes; a server without the capability `patches`
 * (the .ts repository's main) is skipped as well – unless FS_TEST_PATCHES=1 says it must have it.
 */
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/js.h"
#include "game/settings.h"
#include "net/client.h"
#include "net/online.h"
#include "net/patchreview.h"
#include "patch/apply.h"
#include "patch/store.h"
#include "patch/store_upload.h"
#include "platform/dom.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "ui/netpanels.h"
#include "ui/patchqueue.h"

using namespace fs;
using namespace fs::net;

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

/** what the rest of a part cannot go on without: said, and the part ends there (2.6 lane x: it went on, clicked a
 *  button that was not there and the test died of it – with all it had printed still in stdout's buffer) */
#define NEED(cond, ...)                                                    \
  do {                                                                     \
    const bool needed = static_cast<bool>(cond);                           \
    CHECK(needed, __VA_ARGS__);                                            \
    if (!needed) {                                                         \
      std::printf("  (%s is needed by what follows: stopped here)\n", #cond); \
      return;                                                              \
    }                                                                      \
  } while (0)

namespace {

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
  (void)ok;
  if constexpr (!std::is_void_v<T>) return t.get();
  else t.get();
}

patch::PatchDoc docOf(const std::string& id, const std::string& title, double limit, double x) {
  patch::PatchDoc d;
  d.id = id;
  d.title = title;
  d.created = "2026-12-09T18:30:00Z";
  d.game = "2.5.0";
  d.licence = "CC0-1.0";
  d.base.push_back(patch::Base{"kassel", "2026-11-12T10:00:00Z", ""});
  patch::Op o;
  o.op = "set";
  o.t.k = "edge";
  o.t.n = static_cast<int>(x);  // (another road each: two patches merged keep both changes)
  o.t.at = {x, -300, x + 30, -300, x + 60, -300};
  o.v = Json::makeObject();
  o.v.set("mf", Json(limit));
  o.was = Json::makeObject();
  o.was.set("mf", Json(50));
  d.ops.push_back(o);
  patch::describe(d);
  return d;
}

void forget() {
  for (const patch::StoredPatch& p : patch::PatchStore().list) plat::localStorage().removeItem(patch::STORE_PATCH_KEY + p.id);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
}

// ------------------------------------------------------------------ without a server

void reading() {
  std::printf("  what the game reads of the server's answers\n");
  Json j;
  assert(Json::parse(R"({"id":"p-aaaaaaaaaaaaaaaa","title":"Schulstraße","author":"","accountName":"Bea","region":"kassel","ops":3,
    "box":[10,-20,30,40],"bytes":812,"revision":2,"state":"accepted","note":"gut","created":"2026-12-09T10:00:00.000Z","updated":"2026-12-09T11:00:00.000Z"})",
                     j));
  const std::optional<ServerPatch> p = parseServerPatch(j);
  CHECK(p && p->id == "p-aaaaaaaaaaaaaaaa" && p->accountName == "Bea" && p->ops == 3 && p->revision == 2 && p->state == "accepted" && p->note == "gut", "a patch of the queue");
  CHECK(p && p->box && (*p->box)[0] == 10 && (*p->box)[3] == 40, "its box");
  Json bad;
  assert(Json::parse(R"({"id":"x y","box":[1,2]})", bad));
  CHECK(!parseServerPatch(bad), "no patch without a usable id");

  // the credits: the patch's author, else the account; named ones first, the most first; nobody named last
  Json a;
  assert(Json::parse(R"({"patches":[
    {"id":"p-c000000000000001","title":"Ampel","author":"","accountName":"Bea"},
    {"id":"p-c000000000000002","title":"Tempo 30","author":"Cem K.","accountName":"Cem"},
    {"id":"p-c000000000000003","title":"","author":"","accountName":null},
    {"id":"p-c000000000000004","title":"Radweg","author":"","accountName":"Bea"},
    {"id":"bad"}]})",
                     a));
  const std::vector<patch::AppliedPatch> list = patch::parseApplied(a);
  CHECK(list.size() == 4, "four applied (%zu)", list.size());
  const std::vector<patch::Credit> c = patch::credits(list);
  CHECK(c.size() == 3 && c[0].name == "Bea" && c[0].titles.size() == 2 && c[0].titles[1] == "Radweg" && c[1].name == "Cem K." && c[2].name.empty() &&
            c[2].titles[0] == "p-c000000000000003",
        "the credits in their order");
}

/** 2.6 lane x: the report of one patch as a game holds it; a patch by where it acts */
void leftovers() {
  std::printf("  the report of a patch as this game applied it; the queue by place\n");
  patch::Loaded l;
  auto doc = std::make_shared<patch::PatchDoc>(docOf("p-rep0000000000001", "Schulstraße", 30, 100));
  patch::Op gone;
  gone.op = "set";
  gone.t.k = "sign";
  gone.t.at = {5, 5};
  doc->ops.push_back(gone);
  l.doc = doc;
  l.report.resize(2);
  l.report[0].state = patch::OpState::Applied;
  l.report[1].state = patch::OpState::Orphaned;
  l.report[1].why = "no such sign";
  const std::string text = reportOf(l);
  CHECK(text == "p-rep0000000000001 #1 set sign: " + std::string(patch::opStateName(patch::OpState::Orphaned)) + " – no such sign\np-rep0000000000001 \"Schulstraße\": 2 operations, 1 " +
                    patch::opStateName(patch::OpState::Applied) + ", 1 " + patch::opStateName(patch::OpState::Orphaned) + "\n",
        "what is not applied, then the sums: %s", text.c_str());
  ServerPatch p;
  p.box = std::array<double, 4>{100, -300, 160, -300};
  CHECK(patchNear(p, 100, -300, 0) && patchNear(p, 1500, -300, 1500) && !patchNear(p, 1700, -300, 1500) && patchNear(p, 130, 1100, 1500) && !patchNear(p, 130, 1300, 1500), "near: its box reaches there");
  ServerPatch nowhere;
  CHECK(!patchNear(nowhere, 0, 0, 1e9), "a patch that says no box is near nothing");
}

/** the server as far as refreshPatchStates asks it */
void notes() {
  std::printf("  the player's game takes the state and the admin's note\n");
  forget();
  auto store = std::make_shared<patch::PatchStore>();
  const patch::PatchDoc d = docOf("p-note000000000001", "Schulstraße", 30, 100);
  store->put(d, "kassel");
  store->markSent(d.id, "new");
  std::string mine = R"({"patches":[{"id":"p-note000000000001","state":"rejected","note":"Die Straße ist eine Einbahnstraße."}]})";
  const patch::PatchFetch fetch = [&](plat::Request req) -> Task<plat::Response> {
    plat::Response res;
    res.status = 200;
    const std::string body = req.url.find("mine=1") != std::string::npos ? mine : R"({"patches":[]})";
    res.body.assign(body.begin(), body.end());
    co_return res;
  };
  CHECK(run(patch::refreshPatchStates(store, "http://x", "token-0123456789", fetch)) == 1, "one changed");
  CHECK(store->byId(d.id)->state == "rejected" && store->byId(d.id)->note == "Die Straße ist eine Einbahnstraße.", "rejected, with the note");
  CHECK(patch::PatchStore().byId(d.id)->note == "Die Straße ist eine Einbahnstraße.", "the device keeps the note");
  CHECK(run(patch::refreshPatchStates(store, "http://x", "token-0123456789", fetch)) == 0, "asked again: nothing new");
  mine = R"({"patches":[{"id":"p-note000000000001","state":"rejected","note":""}]})";
  CHECK(run(patch::refreshPatchStates(store, "http://x", "token-0123456789", fetch)) == 1 && store->byId(d.id)->note.empty(), "the note taken back");
  // a copy of the review queue is the admin's look, not theirs: kept apart, never asked about
  CHECK(store->markReview(d.id) && patch::PatchStore().byId(d.id)->review, "a review copy, kept as one");
  forget();
}

// ------------------------------------------------------------------ the real server

struct Shown {
  dom::El node;
  int draws = 0;
};

dom::El q(const Shown& s, const std::string& sel) { return s.node ? s.node.querySelector(sel) : dom::El(); }
dom::El cardOf(const Shown& s, const std::string& id) { return q(s, ".pq-item[data-patch=\"" + id + "\"]"); }
/** which panel is shown (for a failure's message): its heading */
std::string shownAs(const Shown& s) {
  const dom::El h = q(s, "h1");
  return !s.node ? "nothing" : h ? "\"" + h.textContent() + "\"" : "a panel without a heading";
}
/** the panel waits for no request (its buttons are not disabled), and the list is there */
bool idle(const Shown& s) {
  return until([&] {
    if (!s.node || s.node.querySelector(".pq-list > p.note:not(.pq-empty)")) return false;
    for (const dom::El& b : s.node.querySelectorAll(".btn"))
      if (b.disabled()) return false;
    return true;
  });
}

void roundTrip(const std::string& server, const std::string& admin) {
  plat::native::useNetwork(true);
  std::printf("  the server %s\n", server.c_str());
  forget();

  // the admin's game: its Online, the panels shown into `shown`
  Settings settings;
  settings.lang = "en";
  settings.server = server;
  Shown shown;
  std::vector<std::string> looked, done;
  std::vector<Bytes> lookedFiles;
  OnlineHost host;
  host.settings = &settings;
  host.show = [&](dom::El node) {
    shown.node = node;
    shown.draws++;
  };
  host.message = [](const std::string&, const std::string&) {};
  host.reviewPatch = [&](const std::string& region, const Bytes& file, bool hasBox, double x, double z) -> std::string {
    patch::PatchDoc d;
    if (!patch::readPatch(file, d)) return "net.pq.notPatch";
    looked.push_back(d.id + "@" + region + (hasBox ? "+box" : ""));
    lookedFiles.push_back(file);
    (void)x;
    (void)z;
    return region == "kassel" ? std::string() : std::string("net.pq.lookOtherMap");
  };
  host.reviewDone = [&](const std::string& id) { done.push_back(id); };
  // 2.6 lane x: what this game's applier says of the patch it looks at (the player's first one), and where the player is
  std::string reportsOf;
  const std::string gameMap = "2026-11-30T08:00:00Z", gameReport = "p-g4mine0000000001 \"Schulstraße Tempo 30\": 1 operations, 1 applied (said by the game)\n";
  host.reviewReportOf = [&](const std::string& id) -> std::optional<OnlineHost::ReviewReport> {
    if (id != reportsOf) return std::nullopt;
    return OnlineHost::ReviewReport{gameMap, gameReport};
  };
  std::optional<OnlineHost::ReviewPlace> place;
  host.reviewPlace = [&] { return place; };
  Online* self = nullptr;
  host.patchQueue = [&](std::function<void()> back) { showPatchQueue(*self, std::move(back)); };
  Online on(host);
  self = &on;
  on.client.setToken(admin);
  NEED(run(on.client.connect()) && on.client.signedIn() && on.client.me && on.client.me->admin, "the admin is signed in");
  if (!on.client.has("patches")) {
    const char* must = std::getenv("FS_TEST_PATCHES");
    if (must && std::string(must) == "1") {
      CHECK(false, "the server takes no patches (FS_TEST_PATCHES=1: it must – the branch server/patches)");
    } else {
      std::printf("  the server takes no patches (not the branch server/patches): the round trip is skipped\n");
    }
    return;
  }

  std::printf("  a player sends a patch, a guest another one\n");
  const ServerClient::Created bea = run(on.client.adminCreate("Bea", "", false));
  CHECK(validToken(bea.token), "an account for the player");
  auto store = std::make_shared<patch::PatchStore>();
  const patch::PatchDoc mine = docOf("p-g4mine0000000001", "Schulstraße Tempo 30", 30, 100);
  const patch::PatchDoc guests = docOf("p-g4guest000000001", "Kreisel", 20, 400);
  const patch::PatchDoc more = docOf("p-g4more0000000001", "Ampel am Markt", 40, 700);
  store->put(mine, "kassel");
  store->put(guests, "kassel");
  store->put(more, "kassel");
  patch::PatchSent sent = run(patch::sendPatch(store, mine.id, server, bea.token));
  CHECK(sent.ok && sent.state == "new" && store->byId(mine.id)->sent, "sent by the player: %d %s", sent.status, sent.error.c_str());
  sent = run(patch::sendPatch(store, guests.id, server, ""));
  CHECK(sent.ok, "sent by a guest: %d %s", sent.status, sent.error.c_str());
  sent = run(patch::sendPatch(store, more.id, server, bea.token));
  CHECK(sent.ok, "a second one by the player: %d %s", sent.status, sent.error.c_str());

  std::printf("  the admin's panel: the queue lists them\n");
  CHECK(run(reviewList(on.client, "new")).patches.size() == 3, "three waiting");
  showAdmin(on, [] {});
  NEED(until([&] { return static_cast<bool>(q(shown, ".pq-open")); }), "the admin panel offers the queue");
  q(shown, ".pq-open").click();
  NEED(until([&] { return static_cast<bool>(cardOf(shown, mine.id)); }), "the queue shows the player's patch (shown now: %s)", shownAs(shown).c_str());
  // 2.6 lane x: the queue was opened while the admin panel's own lists were still on their way (the button is there
  // at once) – when they arrive they must not draw the admin panel over the queue.  (That was the step's silent
  // failure in CI: about one run in ten the accounts came after the queue's list.)
  until([] { return false; }, 400);
  NEED(cardOf(shown, mine.id) && !q(shown, ".pq-open"), "the queue stays when the admin panel's lists arrive (shown now: %s)", shownAs(shown).c_str());
  {
    const dom::El c = cardOf(shown, mine.id);
    const std::string words = c ? c.textContent() : "";
    CHECK(words.find("Schulstraße Tempo 30") != std::string::npos && words.find("Sent by: Bea") != std::string::npos && words.find("kassel") != std::string::npos &&
              words.find("Changes: 1") != std::string::npos,
          "who, where, how much: %s", words.c_str());
    const dom::El g = cardOf(shown, guests.id);
    CHECK(g && g.textContent().find("Sent by: guest") != std::string::npos, "the guest's");
    const dom::El tab = q(shown, ".pq-tab[data-state=\"new\"]");
    CHECK(tab && tab.textContent() == "Waiting (3)" && tab.getAttribute("aria-pressed") == "true", "the tab says how many: %s", tab ? tab.textContent().c_str() : "-");
  }

  std::printf("  … looked at on the map, its stored report, downloaded\n");
  cardOf(shown, mine.id).querySelector(".pq-look").click();
  CHECK(until([&] { return !looked.empty(); }) && looked[0] == mine.id + "@kassel+box", "the game is asked to show it (%s)", looked.empty() ? "-" : looked[0].c_str());
  CHECK(!lookedFiles.empty() && lookedFiles[0] == patch::patchFile(*store->get(mine.id)), "the bytes the player's device keeps");
  // (the game showed it: the panel is gone – the admin comes back to it)
  showPatchQueue(on, [] {});
  NEED(until([&] { return static_cast<bool>(cardOf(shown, mine.id)); }) && idle(shown), "the queue again (shown now: %s)", shownAs(shown).c_str());
  CHECK(!run(reviewReport(on.client, mine.id)), "no report stored yet");
  cardOf(shown, mine.id).querySelectorAll(".btn")[1].click();
  CHECK(until([&] { return q(shown, "p.pq-report") && q(shown, "p.pq-report").textContent().find("No report stored") != std::string::npos; }), "the panel says so");
  {
    const std::string map = "2026-11-12T10:00:00Z";
    RequestOptions o;
    const std::string text = mine.id + " \"Schulstraße Tempo 30\": 1 operations, 1 applied\n";
    o.raw = Bytes(text.begin(), text.end());
    o.rawType = "text/plain; charset=utf-8";
    run(on.client.request("PUT", "/patches/" + mine.id + "/report?map=" + encodeURIComponent(map), Json(), o));
    const std::optional<ServerReport> r = run(reviewReport(on.client, mine.id));
    CHECK(r && r->map == map && r->text.find("1 applied") != std::string::npos, "the report the admin's tool stored");
    // (closed and opened again: read anew)
    cardOf(shown, mine.id).querySelectorAll(".btn")[1].click();
    cardOf(shown, mine.id).querySelectorAll(".btn")[1].click();
    CHECK(until([&] { return static_cast<bool>(q(shown, "pre.pq-report")); }) && q(shown, "pre.pq-report").textContent() == text, "shown in the panel");
  }
  // --- 2.6 lane x: the report of this game stored beside the patch from the panel (it was the CLI's alone) ---
  std::printf("  … this game's report stored from the panel\n");
  CHECK(!cardOf(shown, mine.id).querySelector(".pq-store"), "no such button for a patch this game has not applied");
  reportsOf = mine.id;
  showPatchQueue(on, [] {});
  NEED(until([&] { return static_cast<bool>(cardOf(shown, mine.id)); }) && idle(shown), "the queue again (shown now: %s)", shownAs(shown).c_str());
  NEED(cardOf(shown, mine.id).querySelector(".pq-store") && !cardOf(shown, guests.id).querySelector(".pq-store"), "the patch looked at here offers \"Store this game's report\", the others do not");
  CHECK(cardOf(shown, mine.id).querySelector(".pq-store").textContent() == "Store this game’s report", "its words: %s", cardOf(shown, mine.id).querySelector(".pq-store").textContent().c_str());
  cardOf(shown, mine.id).querySelector(".pq-store").click();
  CHECK(until([&] { return q(shown, ".pq-said") && q(shown, ".pq-said").textContent().find("Report stored") == 0; }) && idle(shown), "stored, and said: %s", q(shown, ".pq-said") ? q(shown, ".pq-said").textContent().c_str() : "-");
  {
    const std::optional<ServerReport> r = run(reviewReport(on.client, mine.id, gameMap));
    CHECK(r && r->map == gameMap && r->text == gameReport, "the server keeps the game's report for the game's build of the map (%s)", r ? r->map.c_str() : "-");
    CHECK(q(shown, "pre.pq-report") && q(shown, "pre.pq-report").textContent() == gameReport, "and the panel shows it");
    CHECK(q(shown, ".pq-said") && q(shown, ".pq-said").textContent().find("2026-11-30") != std::string::npos, "the day of the map is said");
  }
  // --- 2.6 lane x: only the patches near the player ---
  std::printf("  … only the patches that act near the player\n");
  CHECK(!q(shown, ".pq-near"), "on no map: no such choice");
  place = OnlineHost::ReviewPlace{"kassel", 2100, -300};
  showPatchQueue(on, [] {});
  NEED(until([&] { return static_cast<bool>(cardOf(shown, mine.id)); }) && idle(shown), "the queue again (shown now: %s)", shownAs(shown).c_str());
  NEED(q(shown, ".pq-near") && q(shown, ".pq-near").getAttribute("aria-pressed") == "false" && q(shown, ".pq-near").textContent() == "Only near me", "\"Only near me\" is offered, off");
  q(shown, ".pq-near").click();
  CHECK(!cardOf(shown, mine.id) && !cardOf(shown, guests.id) && cardOf(shown, more.id) && q(shown, ".pq-near").getAttribute("aria-pressed") == "true", "2.1 km east: only the patch that acts within 1.5 km of there");
  CHECK(q(shown, ".pq-tab[data-state=\"new\"]") && q(shown, ".pq-tab[data-state=\"new\"]").textContent() == "Waiting (1)", "the tab counts what is listed");
  place = OnlineHost::ReviewPlace{"kassel", 9000, 9000};
  q(shown, ".pq-near").click();
  q(shown, ".pq-near").click();
  CHECK(q(shown, ".pq-none-near") && q(shown, ".pq-none-near").textContent() == "None of the 3 acts near you." && !cardOf(shown, more.id), "far from all of them: said so");
  place = OnlineHost::ReviewPlace{"bremen", 100, -300};
  q(shown, ".pq-near").click();
  q(shown, ".pq-near").click();
  CHECK(q(shown, ".pq-none-near"), "on another map: none of them is near");
  q(shown, ".pq-near").click();
  CHECK(cardOf(shown, mine.id) && cardOf(shown, guests.id) && cardOf(shown, more.id), "switched off: all three again");
  place.reset();
  reportsOf.clear();
  showPatchQueue(on, [] {});
  NEED(until([&] { return static_cast<bool>(cardOf(shown, mine.id)); }) && idle(shown), "the queue again (shown now: %s)", shownAs(shown).c_str());
  plat::native::savedFiles.clear();
  cardOf(shown, guests.id).querySelectorAll(".btn")[2].click();
  CHECK(until([&] { return !plat::native::savedFiles.empty(); }) && idle(shown), "downloaded");
  if (!plat::native::savedFiles.empty()) {
    patch::PatchDoc got;
    CHECK(patch::readPatch(plat::native::savedFiles[0].bytes, got) && got.id == guests.id && plat::native::savedFiles[0].name == "fahrsim-kassel-" + guests.id + ".fspatch.json",
          "the guest's patch as a file: %s", plat::native::savedFiles[0].name.c_str());
  }

  std::printf("  the admin accepts the player's patch with a note and rejects the guest's\n");
  const auto decide = [&](const std::string& id, const std::string& d, const std::string& note) {
    const dom::El c = cardOf(shown, id);
    const dom::El b = c ? c.querySelector(".pq-do-" + d) : dom::El();
    CHECK(b, "%s: the button %s", id.c_str(), d.c_str());
    if (!b) return;
    b.click();
    const dom::El field = q(shown, ".pq-note-field");
    CHECK(field, "a note field");
    if (!field) return;
    field.value(note);
    const int before = static_cast<int>(done.size());
    q(shown, ".pq-confirm").click();
    CHECK(until([&] { return static_cast<int>(done.size()) > before && static_cast<bool>(q(shown, ".pq-said")); }) && idle(shown), "decided");
  };
  decide(mine.id, "accepted", "Danke, kommt mit dem nächsten Kartenstand.");
  CHECK(q(shown, ".pq-said") && q(shown, ".pq-said").textContent() == "Decided – “Schulstraße Tempo 30”: Accepted", "the panel says so: %s",
        q(shown, ".pq-said") ? q(shown, ".pq-said").textContent().c_str() : "-");
  CHECK(!cardOf(shown, mine.id) && cardOf(shown, guests.id), "it left the waiting list");
  decide(guests.id, "rejected", "Der Kreisel ist dort zu klein.");
  CHECK(!done.empty() && done[0] == mine.id, "the copy taken to look at goes once decided");

  std::printf("  the player's game: accepted, with the note\n");
  CHECK(run(patch::refreshPatchStates(store, server, bea.token)) >= 1, "asked");
  CHECK(store->byId(mine.id)->state == "accepted" && store->byId(mine.id)->note == "Danke, kommt mit dem nächsten Kartenstand.", "accepted: %s / %s",
        store->byId(mine.id)->state.c_str(), store->byId(mine.id)->note.c_str());

  std::printf("  two accepted patches merged into one file, then the player's marked part of the map\n");
  run(reviewDecide(on.client, more.id, std::string("accepted"), std::nullopt));
  q(shown, ".pq-tab[data-state=\"accepted\"]").click();
  NEED(until([&] { return cardOf(shown, mine.id) && cardOf(shown, more.id); }) && idle(shown), "the accepted tab lists both (shown now: %s)", shownAs(shown).c_str());
  cardOf(shown, mine.id).querySelector(".pq-take").click();
  cardOf(shown, more.id).querySelector(".pq-take").click();
  CHECK(q(shown, ".pq-merge") && q(shown, ".pq-merge").textContent() == "Merge the chosen into one file (2)", "the merge offered");
  plat::native::savedFiles.clear();
  if (q(shown, ".pq-merge")) q(shown, ".pq-merge").click();
  CHECK(until([&] { return !plat::native::savedFiles.empty(); }) && idle(shown), "merged and saved");
  if (!plat::native::savedFiles.empty()) {
    patch::PatchDoc m;
    CHECK(patch::readPatch(plat::native::savedFiles[0].bytes, m) && m.ops.size() == 2 && m.more.at("merged").array.size() == 2, "one patch of both: %zu ops", m.ops.size());
  }
  decide(mine.id, "applied", "");
  CHECK(run(reviewList(on.client, "applied")).patches.size() == 1, "one part of the map");

  std::printf("  the player's game: part of the map, and credited\n");
  run(patch::refreshPatchStates(store, server, bea.token));
  CHECK(store->byId(mine.id)->state == "applied", "part of the map now (%s)", store->byId(mine.id)->state.c_str());
  const std::optional<std::vector<patch::AppliedPatch>> applied = run(patch::appliedPatches(server, "kassel"));
  CHECK(applied && applied->size() == 1 && (*applied)[0].id == mine.id, "the applied list");
  if (applied) {
    const std::vector<patch::Credit> c = patch::credits(*applied);
    CHECK(c.size() == 1 && c[0].name == "Bea" && c[0].titles == std::vector<std::string>{"Schulstraße Tempo 30"}, "credited to the account that sent it: %s",
          c.empty() ? "-" : c[0].name.c_str());
  }
  CHECK(run(patch::appliedPatches(server, "bremen"))->empty(), "nothing of another map");

  std::printf("  the guest's rejected patch deleted\n");
  q(shown, ".pq-tab[data-state=\"rejected\"]").click();
  NEED(until([&] { return static_cast<bool>(cardOf(shown, guests.id)); }) && idle(shown), "the rejected tab (shown now: %s)", shownAs(shown).c_str());
  {
    const dom::El c = cardOf(shown, guests.id);
    CHECK(c && c.textContent().find("Note: Der Kreisel ist dort zu klein.") != std::string::npos, "with its note");
  }
  plat::native::confirmAnswer = true;
  cardOf(shown, guests.id).querySelector(".pq-delete").click();
  CHECK(until([&] { return static_cast<bool>(q(shown, ".pq-empty")); }), "gone");
  CHECK(run(reviewList(on.client, "")).patches.size() == 2, "two left on the server");
  forget();
}

}  // namespace

int main() {
  // (2.6 lane x) every line at once: in CI stdout is a pipe, and a test that dies keeps nothing it had only buffered
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  reading();
  leftovers();
  notes();
  const char* server = std::getenv("FS_TEST_SERVER");
  const char* admin = std::getenv("FS_TEST_ADMIN");
  if (!server || !*server || !admin) {
    std::printf("  no server (FS_TEST_SERVER): the round trip is skipped – run it with tools/net-server.mjs\n");
  } else {
    roundTrip(server, admin);
  }
  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("net_patches_test: ok\n");
  return 0;
}
