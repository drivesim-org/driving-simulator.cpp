// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/netpanels.ts @ v1.7.7
#include "ui/netpanels.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <memory>
#include <optional>

#include "core/js.h"
#include "game/mapreports.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "net/online.h"
#include "platform/dom.h"
#include "platform/frame.h"
#include "platform/intl.h"
#include "platform/plat.h"
#include "ui/closex.h"
#include "ui/hud_parts.h"
#include "ui/photoviewer.h"  // 2.4 (lane p)
#include "geo/utm.h"
#include "net/images.h"

namespace fs::net {

using dom::El;
using dom::el;

namespace {

using Params = std::vector<std::pair<std::string, std::string>>;

El button(const std::string& text, std::function<void()> act, const std::string& cls = "btn") {
  El b = el("button", cls, text);
  b.type("button");
  b.onclick(std::move(act));
  return b;
}

El input(const std::string& value, const std::string& placeholder, const std::string& type = "text") {
  El i = el("input", "net-input");
  i.type(type);
  i.value(value);
  i.placeholder(placeholder);
  i.set("autocomplete", "off");
  i.set("spellcheck", false);
  return i;
}

/** A line of a label and its field(s). */
El row(const std::string& label, std::initializer_list<El> parts) {
  El r = el("div", "row");
  if (!label.empty()) r.append(el("label", "", label));
  for (const El& p : parts) r.append(p);
  return r;
}

/** A checkbox and its label on a line. */
El checkRow(const El& box, const std::string& label) {
  // (2.4 look: the whole line is the label – a tap on its words ticks the box, not only on the 18 px box)
  El r = el("label", "row check-row");
  r.append(box, el("span", "", label));
  return r;
}

El checkbox(bool on) {
  El c = el("input");
  c.type("checkbox");
  c.checked(on);
  return c;
}

/** The text of an error, in the player's language where it is one of the known ones. */
std::string errorText(const Online& on, std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const ServerError& s) {
    static const std::map<std::string, std::string> known = {
        {"offline", "net.errOffline"},        {"timeout", "net.errOffline"},       {"unauthorized", "net.errToken"},
        {"bad_token", "net.errBadToken"},     {"forbidden", "net.errForbidden"},   {"registration_closed", "net.errRegistration"},
        {"not_found", "net.errNotFound"},     {"conflict", "net.errConflict"},     {"too_large", "net.imgTooBig"},
        {"not_a_server", "net.errNotServer"},
    };
    auto it = known.find(s.code);
    return it != known.end() ? on.t(it->second) : on.t("net.errServer") + " (" + s.code + (s.message.empty() ? "" : ": " + s.message) + ")";
  } catch (const PlainError& p) {
    // (a check of the panel's own: its text is already the player's)
    return p.text;
  } catch (const std::exception& x) {
    return on.t("net.errServer") + " (" + x.what() + ")";
  }
}

/** The panels' shared frame: an overlay with a panel, its × and title. */
struct Frame {
  El o;
  El p;
};
Frame frame(const Online& on, const std::string& title, std::function<void()> back) {
  Frame f{el("div", "overlay"), el("div", "panel narrow net-panel")};
  f.p.append(closeX(on.t("back"), std::move(back)), el("h1", "", title));
  f.o.append(f.p);
  return f;
}

std::string statusText(const Online& on) {
  const ServerClient& c = on.client;
  if (c.url.empty()) return on.t("net.statusNone");
  if (c.status == "connecting") return on.t("net.statusConnecting");
  if (c.status == "offline") return c.lastError == "not_a_server" ? on.t("net.errNotServer") : on.t("net.statusOffline");
  return on.t("net.statusOnline", {{"name", c.info && !c.info->name.empty() ? c.info->name : c.url}, {"version", c.info ? c.info->server : ""}});
}

std::string day(const std::string& iso) { return iso.substr(0, 10); }

/** a job of a panel: its error (empty: none) – the panel draws itself anew afterwards */
Task<std::string> attempt(const Online* on, Task<void> job) {
  std::exception_ptr failed;
  try {
    co_await job;
  } catch (...) {
    failed = std::current_exception();
  }
  co_return failed ? errorText(*on, failed) : std::string();
}

/** whose input the player is typing in (not redrawn under their fingers) */
bool typing() {
  const El a = dom::activeElement();
  if (!a) return false;
  const std::string tag = toLowerAscii(a.get("tagName"));
  return tag == "input" || tag == "textarea";
}

// ------------------------------------------------------------------ account / server

struct AccountPanel {
  Online* on = nullptr;
  std::function<void()> back;
  /** what was shown last: a token just made, an error – kept over redraws */
  std::string note;
  std::string fresh;
  bool busy = false;
  /** the account's tokens as the server lists them (nothing: not asked yet, or not listed) */
  std::optional<std::vector<TokenInfo>> tokens;
  std::string tokensOf;
};
using AccountP = std::shared_ptr<AccountPanel>;

void drawAccount(const AccountP& st);

void accountDone(const AccountP& st) {
  st->on->redraw = nullptr;
  st->back();
}

/** run a job of the panel: one at a time, its error shown, drawn anew after it */
void act(const AccountP& st, Task<void> job) {
  if (st->busy) return;
  st->busy = true;
  st->note = "";
  [](AccountP st, Task<void> job) -> Task<void> {
    const std::string err = co_await attempt(st->on, std::move(job));
    st->note = err;
    st->busy = false;
    drawAccount(st);
  }(st, std::move(job))
      .detach();
}

void loadTokens(const AccountP& st) {
  ServerClient& c = st->on->client;
  const std::string who = c.url + "#" + (c.me ? c.me->id : "") + "#" + st->fresh;
  if (!c.me || st->tokensOf == who) return;
  st->tokensOf = who;
  [](AccountP st) -> Task<void> {
    std::optional<std::vector<TokenInfo>> list;
    bool ok = true;
    try {
      list = co_await st->on->client.myTokens();
    } catch (const std::exception&) {
      ok = false;
    }
    if (!ok) co_return;
    st->tokens = list;
    if (!st->busy && st->on->redraw) drawAccount(st);
  }(st)
      .detach();
}

Task<void> registerJob(Online* on, std::string name, AccountP st) {
  if (trim(name).empty()) throw PlainError(on->t("net.errName"));
  co_await on->client.registerAccount(name);
  st->fresh = on->client.token;
}

Task<void> signInJob(Online* on, std::string token) { co_await on->client.signIn(token); }

Task<void> newTokenJob(Online* on, AccountP st) {
  st->fresh = co_await on->client.newToken();
  st->tokensOf = "";
}

Task<void> revokeJob(Online* on, std::string prefix, AccountP st) {
  co_await on->client.revokeToken(prefix);
  st->tokensOf = "";
}

Task<void> revokeTypedJob(Online* on, std::string prefix) {
  const std::string p = trim(prefix);
  if (p.size() < 6) throw PlainError(on->t("net.errPrefix"));
  if (p == tokenPrefix(on->client.token) && !plat::confirm(on->t("net.revokeOwnAsk"))) co_return;
  co_await on->client.revokeToken(p);
}

void signedOut(const AccountP& st, const El& p) {
  Online& on = *st->on;
  ServerClient& c = on.client;
  if (c.lastError == "bad_token" || (!c.token.empty() && !c.lastError.empty())) p.append(el("p", "note warn", on.t("net.errToken")));
  p.append(el("h2", "", on.t("net.signIn")));
  const El tk = input("", on.t("net.tokenPlaceholder"), "password");
  p.append(row(on.t("net.token"), {tk, button(on.t("net.signIn"), [st, tk] { act(st, signInJob(st->on, tk.value())); })}));
  // (a server that says registration is closed: only the admin makes accounts)
  if (c.info && c.info->registration == false) {
    p.append(el("p", "note", on.t("net.errRegistration")));
    return;
  }
  p.append(el("h2", "", on.t("net.register")));
  const El nm = input("", on.t("net.namePlaceholder"));
  nm.set("maxLength", 40);
  p.append(row(on.t("net.name"), {nm, button(on.t("net.register"), [st, nm] { act(st, registerJob(st->on, nm.value(), st)); })}));
  p.append(el("p", "note", on.t("net.registerNote")));
}

void signedIn(const AccountP& st, const El& p) {
  Online& on = *st->on;
  ServerClient& c = on.client;
  const Me& me = *c.me;
  p.append(el("p", "net-me", on.t(me.admin ? "net.signedInAdmin" : "net.signedIn", {{"name", me.name.empty() ? me.id : me.name}})));
  const El nm = input(me.name, on.t("net.namePlaceholder"));
  nm.set("maxLength", 40);
  p.append(row(on.t("net.name"), {nm, button(on.t("net.save"), [st, nm] { act(st, st->on->client.rename(nm.value())); }, "btn ghost")}));
  // tokens: this one, a new one (to sign in on another device: a link with it), one taken back
  p.append(el("h2", "", on.t("net.tokens")));
  p.append(el("p", "note", on.t("net.tokenThis", {{"prefix", tokenPrefix(c.token)}})));
  if (!st->fresh.empty()) {
    const std::string fresh = st->fresh;
    const std::string link = gameLink(plat::locationBase(), c.url, {{"tk", fresh}});
    El box = el("div", "net-secret");
    box.append(el("code", "", fresh));
    box.append(button(on.t("net.copyToken"), [fresh] { plat::copyText(fresh); }, "btn ghost small"), button(on.t("net.copyLink"), [link] { plat::copyText(link); }, "btn ghost small"));
    p.append(box, el("p", "note warn", on.t("net.tokenSecret")));
  }
  p.append(button(on.t("net.newToken"), [st] { act(st, newTokenJob(st->on, st)); }, "btn ghost"));
  const std::optional<std::vector<TokenInfo>>& known = st->tokens ? st->tokens : me.tokens;
  if (known && !known->empty()) {
    El list = el("div", "net-list");
    for (const TokenInfo& k : *known) {
      El r = el("div", "net-item");
      const bool own = k.prefix == tokenPrefix(c.token);
      r.append(el("span", "",
                  k.prefix + "…" + (k.created.empty() ? "" : " · " + day(k.created)) + (k.lastUsed.empty() ? "" : " · " + on.t("net.lastUsed", {{"date", day(k.lastUsed)}})) +
                      (own ? " (" + on.t("net.thisDevice") + ")" : "")));
      if (!own) {
        const std::string prefix = k.prefix;
        r.append(button(on.t("net.revoke"), [st, prefix] { act(st, revokeJob(st->on, prefix, st)); }, "btn ghost small"));
      }
      list.append(r);
    }
    p.append(list);
  }
  const El pre = input("", on.t("net.prefixPlaceholder"));
  pre.set("maxLength", 6);
  p.append(row(on.t("net.revokeToken"), {pre, button(on.t("net.revoke"), [st, pre] { act(st, revokeTypedJob(st->on, pre.value())); }, "btn ghost")}));
  // the progress
  if (c.has("progress")) {
    p.append(el("h2", "", on.t("net.progress")));
    ProgressSync& s = on.sync;
    plat::DateTimeFormat f;
    f.timeStyle = "short";
    const std::string when = s.lastSync ? plat::formatDate(s.lastSync, localeOf(on.host.settings->lang), f) : "–";
    p.append(el("p", s.lastError.empty() ? "note" : "note warn", !s.lastError.empty() ? on.t("net.syncFailed") : on.t("net.synced", {{"time", when}})));
    p.append(el("p", "note", on.t("net.syncNote")));
    p.append(button(on.t("net.syncNow"), [st] { act(st, st->on->sync.sync()); }, "btn ghost"));
  }
  // photos (2.4, lane p)
  if (c.has("images")) {
    p.append(el("h2", "", on.t("net.photos")));
    p.append(button(
        on.t("net.upload"),
        [st] {
          Online* on = st->on;
          on->redraw = nullptr;
          std::function<void()> back = st->back;
          showUpload(*on, [on, back] { showAccount(*on, back); });
        },
        "btn ghost"));
  }
  if (me.admin) {
    p.append(el("h2", "", on.t("net.admin")));
    p.append(button(
        on.t("net.adminOpen"),
        [st] {
          Online* on = st->on;
          on->redraw = nullptr;
          std::function<void()> back = st->back;
          showAdmin(*on, [on, back] { showAccount(*on, back); });
        },
        "btn ghost"));
  }
  El bye = el("div", "buttons");
  bye.append(button(
                 on.t("net.signOut"),
                 [st] {
                   if (!plat::confirm(st->on->t("net.signOutAsk"))) return;
                   st->fresh = "";
                   st->on->client.signOut();
                   drawAccount(st);
                 },
                 "btn ghost"),
             button(
                 on.t("net.deleteMe"),
                 [st] {
                   if (!plat::confirm(st->on->t("net.deleteMeAsk"))) return;
                   st->fresh = "";
                   act(st, st->on->client.deleteMe());
                 },
                 "btn ghost warn"));
  p.append(bye);
}

void drawAccount(const AccountP& st) {
  Online& on = *st->on;
  ServerClient& c = on.client;
  loadTokens(st);
  Frame f = frame(on, on.t("net.account"), [st] { accountDone(st); });
  const El& p = f.p;
  p.append(el("p", "note", on.t("net.accountNote")));
  // the server
  const El addr = input(c.url, "https://…", "url");
  addr.set("inputMode", "url");
  const El connect = button(on.t("net.connect"), [st, addr] {
    const std::optional<std::string> u = normaliseServerUrl(addr.value());
    if (!u) {
      st->note = st->on->t("net.errAddress");
      drawAccount(st);
      return;
    }
    st->note = "";
    st->on->setServer(*u);
    drawAccount(st);
  });
  p.append(row(on.t("net.serverAddress"), {addr, connect}));
  // 3.0.0: one-click official drivesim.org preset alongside any custom server address
  {
    El presets = el("div", "buttons");
    const bool isOfficial = c.url == OFFICIAL_SERVER;
    El official = button(isOfficial ? "drivesim.org (v2.8.0) ✓" : "drivesim.org (v2.8.0)", [st] {
      st->note = "";
      st->on->setServer(OFFICIAL_SERVER);
      drawAccount(st);
    }, isOfficial ? "btn ghost small net-server-official on" : "btn ghost small net-server-official");
    official.title("https://drivesim.org (v2.8.0 / API 1.0.0)");
    presets.append(official);
    p.append(presets);
  }
  p.append(el("p", c.status == "offline" ? "note warn" : "note", statusText(on)));
  if (c.status == "offline" && !c.url.empty()) p.append(button(on.t("net.retry"), [st] { st->on->client.wake(); }, "btn ghost small"));
  if (c.info && !c.info->motd.empty()) p.append(el("p", "net-motd", c.info->motd));
  if (c.status == "online" && c.info) {
    static const std::vector<std::string> knownCaps = {"accounts", "progress", "images", "images360", "multiplayer"};
    std::string caps;
    for (const std::string& k : c.info->capabilities) {
      if (!caps.empty()) caps += ", ";
      caps += std::find(knownCaps.begin(), knownCaps.end(), k) != knownCaps.end() ? on.t("net.cap." + k) : k;
    }
    p.append(el("p", "note", on.t("net.offers") + ": " + caps));
    if (c.has("accounts")) {
      if (!c.me) signedOut(st, p);
      else signedIn(st, p);
    }
  }
  if (!st->note.empty()) p.append(el("p", "note warn", st->note));
  El b = el("div", "buttons");
  b.append(button(on.t("back"), [st] { accountDone(st); }, "btn"));
  p.append(b);
  on.host.show(f.o);
}

// ------------------------------------------------------------------ admin

struct AdminPanel {
  Online* on = nullptr;
  std::function<void()> back;
  std::vector<AdminAccount> accounts;
  std::optional<AdminSettings> settings;
  std::vector<AdminSession> sessions;
  std::string note;
  std::string made;
  /** the account whose tokens are shown, and they */
  std::string open;
  std::vector<TokenInfo> openTokens;
  /** (the port's: what prompt() asked in the original) the account being renamed or given a token of the admin's choice */
  std::string editId;
  std::string editKind;
  // --- 2.6 lane x: the panel was left (for the patch queue, or back) – a list still on its way must not draw it over
  //  what is shown now (it did: the queue opened before the accounts were here was replaced by this panel again) ---
  bool away = false;
};
using AdminP = std::shared_ptr<AdminPanel>;

void drawAdmin(const AdminP& st);

Task<void> loadAdmin(AdminP st) {
  ServerClient& c = st->on->client;
  std::exception_ptr failed;
  try {
    std::vector<AdminAccount> accounts = co_await c.adminAccounts();
    AdminSettings settings = co_await c.adminSettings();
    st->accounts = std::move(accounts);
    st->settings = std::move(settings);
    st->note = "";
  } catch (...) {
    failed = std::current_exception();
  }
  if (failed) st->note = errorText(*st->on, failed);
  else {
    // (the running sessions: server 1.0.0 – an older one has none to list)
    try {
      st->sessions = co_await c.adminSessions();
    } catch (const std::exception&) {
      st->sessions.clear();
    }
    st->openTokens.clear();
    if (!st->open.empty()) {
      try {
        st->openTokens = co_await c.adminTokens(st->open);
      } catch (const std::exception&) {
      }
    }
  }
  drawAdmin(st);
}

void adminAct(const AdminP& st, Task<void> job) {
  [](AdminP st, Task<void> job) -> Task<void> {
    const std::string err = co_await attempt(st->on, std::move(job));
    if (err.empty()) co_await loadAdmin(st);
    else {
      st->note = err;
      drawAdmin(st);
    }
  }(st, std::move(job))
      .detach();
}

Task<void> adminCreateJob(Online* on, std::string name, std::string token, bool admin, AdminP st) {
  const ServerClient::Created r = co_await on->client.adminCreate(name, token, admin);
  st->made = !r.token.empty() ? r.token : token;
}

Task<void> adminTokenJob(Online* on, std::string id, std::string custom, AdminP st) {
  const std::string t = co_await on->client.adminToken(id, custom);
  st->made = !t.empty() ? t : custom;
}

std::string tokenLine(const Online& on, const TokenInfo& k) {
  return k.prefix + "…" + (k.created.empty() ? "" : " · " + day(k.created)) + (k.lastUsed.empty() ? "" : " · " + on.t("net.lastUsed", {{"date", day(k.lastUsed)}}));
}

void drawAdmin(const AdminP& st) {
  if (st->away) return;  // (2.6 lane x: see AdminPanel::away)
  Online& on = *st->on;
  ServerClient& c = on.client;
  const std::function<void()> leave = [st] {
    st->away = true;
    if (st->back) st->back();
  };
  Frame f = frame(on, on.t("net.admin"), leave);
  const El& p = f.p;
  if (!st->note.empty()) p.append(el("p", "note warn", st->note));
  if (!st->made.empty()) {
    const std::string made = st->made;
    const std::string link = gameLink(plat::locationBase(), c.url, {{"tk", made}});
    El box = el("div", "net-secret");
    box.append(el("code", "", made), button(on.t("net.copyToken"), [made] { plat::copyText(made); }, "btn ghost small"),
               button(on.t("net.copyLink"), [link] { plat::copyText(link); }, "btn ghost small"));
    p.append(box, el("p", "note warn", on.t("net.tokenSecret")));
  }
  // the server's settings
  if (st->settings) {
    const AdminSettings& s = *st->settings;
    p.append(el("h2", "", on.t("net.adminSettings")));
    const El reg = checkbox(s.registration);
    p.append(checkRow(reg, on.t("net.adminRegistration")));
    const El gst = checkbox(s.guests);
    p.append(checkRow(gst, on.t("net.adminGuests")));
    const El motd = el("textarea", "net-input");
    motd.set("rows", 2);
    motd.set("maxLength", 500);
    motd.value(s.motd);
    p.append(row(on.t("net.adminMotd"), {motd}));
    const El origins = el("textarea", "net-input");
    origins.set("rows", 3);
    origins.value(join(s.origins, "\n"));
    p.append(row(on.t("net.adminOrigins"), {origins}), el("p", "note", on.t("net.adminOriginsNote")));
    p.append(button(on.t("net.save"), [st, reg, gst, motd, origins] {
      std::vector<std::string> list;
      std::string cur;
      const std::string text = origins.value() + " ";
      for (char ch : text) {
        if (ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r') {
          if (!cur.empty()) list.push_back(cur);
          cur.clear();
        } else cur += ch;
      }
      // (/^https?:\/\/[^\s/]+$/)
      for (const std::string& x : list) {
        const size_t at = startsWith(x, "https://") ? 8 : startsWith(x, "http://") ? 7 : 0;
        if (at == 0 || x.size() == at || x.find('/', at) != std::string::npos) {
          st->note = st->on->t("net.errOrigins");
          drawAdmin(st);
          return;
        }
      }
      AdminSettings ns{reg.checked(), gst.checked(), trim(motd.value()), list};
      adminAct(st, st->on->client.adminSetSettings(ns));
    }));
  }
  // a new account
  p.append(el("h2", "", on.t("net.adminNew")));
  const El nm = input("", on.t("net.namePlaceholder"));
  nm.set("maxLength", 40);
  const El tk = input("", on.t("net.adminCustomToken"));
  const El adm = checkbox(false);
  p.append(row(on.t("net.name"), {nm}), row(on.t("net.token"), {tk}), checkRow(adm, on.t("net.adminIsAdmin")));
  p.append(button(on.t("net.adminCreate"), [st, nm, tk, adm] {
    if (trim(nm.value()).empty()) {
      st->note = st->on->t("net.errName");
      drawAdmin(st);
      return;
    }
    const std::string token = trim(tk.value());
    if (!token.empty() && !validToken(token)) {
      st->note = st->on->t("net.errBadToken");
      drawAdmin(st);
      return;
    }
    adminAct(st, adminCreateJob(st->on, nm.value(), token, adm.checked(), st));
  }));
  // the accounts
  p.append(el("h2", "", on.t("net.adminAccounts", {{"n", std::to_string(st->accounts.size())}})));
  El list = el("div", "net-list");
  for (const AdminAccount& a : st->accounts) {
    El r = el("div", "net-item");
    El who = el("div", "net-who");
    who.append(el("b", "", a.name.empty() ? a.id : a.name),
               el("small", "",
                  (a.admin ? on.t("net.adminBadge") + " · " : "") + (a.disabled ? on.t("net.adminDisabled") + " · " : "") + day(a.created) +
                      (a.tokens ? " · " + on.t("net.adminTokens", {{"n", jsStr(*a.tokens)}}) : "")));
    El acts = el("div", "net-acts");
    const bool self = c.me && a.id == c.me->id;
    const std::string id = a.id;
    acts.append(button(on.t("net.adminRename"), [st, id] {
                  st->editId = st->editId == id && st->editKind == "rename" ? "" : id;
                  st->editKind = "rename";
                  drawAdmin(st);
                }, "btn ghost small"),
                button(on.t("net.adminToken"), [st, id] {
                  st->editId = st->editId == id && st->editKind == "token" ? "" : id;
                  st->editKind = "token";
                  drawAdmin(st);
                }, "btn ghost small"));
    acts.append(button(on.t(st->open == a.id ? "net.adminHideTokens" : "net.adminShowTokens"), [st, id] {
      st->open = st->open == id ? "" : id;
      loadAdmin(st).detach();
    }, "btn ghost small"));
    if (!self) {
      const bool isAdmin = a.admin;
      const bool disabled = a.disabled;
      const std::string name = a.name.empty() ? a.id : a.name;
      acts.append(button(on.t(a.admin ? "net.adminUnmake" : "net.adminMake"), [st, id, isAdmin] {
                    Json patch = Json::makeObject();
                    patch.set("admin", !isAdmin);
                    adminAct(st, st->on->client.adminPatch(id, patch));
                  }, "btn ghost small"),
                  button(on.t(a.disabled ? "net.adminEnable" : "net.adminDisable"), [st, id, disabled] {
                    Json patch = Json::makeObject();
                    patch.set("disabled", !disabled);
                    adminAct(st, st->on->client.adminPatch(id, patch));
                  }, "btn ghost small"),
                  button(on.t("net.adminDelete"), [st, id, name] {
                    if (plat::confirm(st->on->t("net.adminDeleteAsk", {{"name", name}}))) adminAct(st, st->on->client.adminDelete(id));
                  }, "btn ghost small warn"));
    }
    r.append(who, acts);
    list.append(r);
    if (st->editId == a.id) {
      // (the original asks with prompt(): here a field under the account)
      const bool rename = st->editKind == "rename";
      const El field = input(rename ? a.name : "", rename ? on.t("net.name") : on.t("net.adminTokenAsk"));
      if (rename) field.set("maxLength", 40);
      list.append(row(rename ? on.t("net.name") : on.t("net.token"), {field, button(on.t(rename ? "net.save" : "net.adminToken"), [st, id, field, rename] {
        const std::string v = trim(field.value());
        st->editId = "";
        if (rename) {
          if (v.empty()) {
            drawAdmin(st);
            return;
          }
          Json patch = Json::makeObject();
          patch.set("name", v);
          adminAct(st, st->on->client.adminPatch(id, patch));
          return;
        }
        if (!v.empty() && !validToken(v)) {
          st->note = st->on->t("net.errBadToken");
          drawAdmin(st);
          return;
        }
        adminAct(st, adminTokenJob(st->on, id, v, st));
      })}));
    }
    if (st->open == a.id) {
      El tl = el("div", "net-list net-sub");
      for (const TokenInfo& k : st->openTokens) {
        El line = el("div", "net-item");
        line.append(el("span", "", tokenLine(on, k)));
        const std::string prefix = k.prefix;
        line.append(button(on.t("net.revoke"), [st, id, prefix] { adminAct(st, st->on->client.adminRevoke(id, prefix)); }, "btn ghost small"));
        tl.append(line);
      }
      if (st->openTokens.empty()) tl.append(el("p", "note", "–"));
      list.append(tl);
    }
  }
  p.append(list);
  // --- G4 (2.5): the patches players sent with the world editor – the review queue (ui/patchqueue.h) ---
  //  (opened through the host: the queue and the patches it reads are the game's – a program without them has no such button)
  if (on.host.patchQueue && c.info && std::find(c.info->capabilities.begin(), c.info->capabilities.end(), "patches") != c.info->capabilities.end()) {
    p.append(el("h2", "", on.t("net.pq.title")));
    p.append(el("p", "note", on.t("net.pq.intro")));
    p.append(button(on.t("net.pq.open"), [st] {
      st->away = true;
      st->on->host.patchQueue([st] {
        st->away = false;
        drawAdmin(st);
        loadAdmin(st).detach();
      });
    }, "btn pq-open"));
  }
  // --- end G4 ---
  // the sessions running
  if (!st->sessions.empty()) {
    p.append(el("h2", "", on.t("net.adminSessions")));
    El sl = el("div", "net-list");
    for (const AdminSession& s : st->sessions) {
      El r = el("div", "net-item");
      r.append(el("span", "", s.code + (s.title.empty() ? "" : " · " + s.title) + " · " + (s.host.empty() ? "–" : s.host) + " · " + (!s.playerList.empty() ? join(s.playerList, ", ") : jsStr(s.players))));
      const std::string code = s.code;
      r.append(button(on.t("net.adminEnd"), [st, code] {
        if (plat::confirm(st->on->t("net.adminEndAsk", {{"code", code}}))) adminAct(st, st->on->client.adminEndSession(code));
      }, "btn ghost small warn"));
      sl.append(r);
    }
    p.append(sl);
  }
  El b = el("div", "buttons");
  b.append(button(on.t("net.refresh"), [st] { loadAdmin(st).detach(); }, "btn ghost"), button(on.t("back"), leave));
  p.append(b);
  on.host.show(f.o);
}

// ------------------------------------------------------------------ play together

struct TogetherPanel {
  Online* on = nullptr;
  std::function<void()> back;
  std::function<void()> openAccount;
  std::string note;
  std::optional<std::vector<SessionInfo>> sessions;
  std::string typed;
  std::string chatDraft;
  std::function<void()> redraw;
  /** still the panel shown (the list of sessions comes later) */
  bool shown = true;
};
using TogetherP = std::shared_ptr<TogetherPanel>;

void drawTogether(const TogetherP& st);

void togetherDone(const TogetherP& st) {
  st->shown = false;
  st->on->redraw = nullptr;
  st->on->onChat = nullptr;
  st->back();
}

Task<void> joinCode(TogetherP st, std::string code) {
  Online& on = *st->on;
  st->note = "";
  std::exception_ptr failed;
  std::optional<SessionInfo> s;
  try {
    s = co_await getSession(on.client, code);
    if (!s) throw ServerError(404, "not_found", "");
  } catch (...) {
    failed = std::current_exception();
  }
  if (failed) st->note = errorText(on, failed);
  else if (!on.client.signedIn() && trim(on.guestName).empty()) st->note = on.t("net.guestName");
  else on.join(s->code, trim(on.guestName));
  drawTogether(st);
}

Task<void> refreshSessions(TogetherP st) {
  std::exception_ptr failed;
  try {
    st->sessions = co_await listSessions(st->on->client);
  } catch (...) {
    failed = std::current_exception();
  }
  if (failed) {
    st->sessions = std::vector<SessionInfo>();
    st->note = errorText(*st->on, failed);
  }
  if (st->shown) drawTogether(st);
}

Task<void> hostSession(TogetherP st, std::string title, bool pub, bool guests) {
  Online& on = *st->on;
  const std::optional<OnlineHost::Where> at = on.host.where ? on.host.where() : std::nullopt;
  NewSession ns;
  ns.title = title;
  ns.map = on.host.mapStamp ? on.host.mapStamp() : "";
  ns.x = at ? at->x : 0;
  ns.z = at ? at->z : 0;
  ns.isPublic = pub;
  ns.guests = guests;
  std::exception_ptr failed;
  std::optional<SessionInfo> s;
  try {
    s = co_await createSession(on.client, ns);
  } catch (...) {
    failed = std::current_exception();
  }
  if (failed) st->note = errorText(on, failed);
  else on.join(s->code);
  drawTogether(st);
}

void drawTogether(const TogetherP& st) {
  Online& on = *st->on;
  ServerClient& c = on.client;
  Frame f = frame(on, on.t("net.together"), [st] { togetherDone(st); });
  const El& p = f.p;
  MultiplayerSession* ses = on.session.get();
  if (c.url.empty() || c.status != "online" || !c.has("multiplayer")) {
    p.append(el("p", "note", on.t(c.url.empty() ? "net.togetherNoServer" : c.status != "online" ? "net.statusOffline" : "net.togetherNotOffered")));
    // 3.0.0: quick switch to the official drivesim.org server right from the together panel
    El quick = el("div", "buttons");
    quick.append(button("drivesim.org (v2.8.0)", [st] {
      st->on->setServer(OFFICIAL_SERVER);
      drawTogether(st);
    }, "btn ghost small net-server-official"));
    quick.append(button(on.t("net.account"), [st] {
      st->shown = false;
      st->on->redraw = nullptr;
      st->openAccount();
    }, "btn ghost"));
    p.append(quick);
  } else if (ses) {
    // in a session: its code and link, the players, the chat
    const std::string link = gameLink(plat::locationBase(), c.url, {{"join", ses->code}});
    p.append(el("p", "note", on.t(ses->open() ? "net.sessionCode" : "net.connecting")), el("div", "net-code", ses->code));
    El share = el("div", "buttons");
    share.append(button(on.t("net.copyLink"), [link] { plat::copyText(link); }, "btn ghost small"));
    // 3.0.0: one-click Copy Invite (invite message from net.shareText + join link)
    const std::string inviteText = on.t("net.shareText", {{"code", ses->code}});
    const std::string inviteFull = inviteText + "\n" + link;
    El copyInvite = button("📋 Copy Invite", [st, inviteFull, inviteText] {
      plat::copyText(inviteFull);
      st->note = "Invite copied: " + inviteText;
      drawTogether(st);
    }, "btn ghost small net-copy-invite");
    copyInvite.title(inviteFull);
    share.append(copyInvite);
    p.append(share);
    p.append(el("h2", "", on.t("net.players", {{"n", std::to_string(ses->players.size() + 1)}})));
    El list = el("div", "net-list");
    El me = el("div", "net-item");
    const std::string myName = c.me && !c.me->name.empty() ? c.me->name : !on.guestName.empty() ? on.guestName : on.t("net.you");
    me.append(el("span", "", myName + " (" + on.t("net.you") + ")" + (ses->amHost() ? " ★" : "")));
    list.append(me);
    for (const Online::Other& pl : on.others()) {
      El r = el("div", "net-item");
      r.append(el("span", "", pl.name + (pl.host ? " ★" : "")));
      El acts = el("div", "net-acts");
      if (pl.at) {
        const double x = pl.at->x;
        const double z = pl.at->z;
        acts.append(button(on.t("net.goTo"), [st, x, z] {
          if (!st->on->host.goNear || !st->on->host.goNear(x, z)) {
            st->note = st->on->t("net.goToNot");
            drawTogether(st);
          }
        }, "btn ghost small"));
      }
      if (ses->amHost()) {
        const std::string id = pl.id;
        const std::string name = pl.name;
        acts.append(button(on.t("net.kick"), [st, id, name] {
          if (st->on->session && plat::confirm(st->on->t("net.kickAsk", {{"name", name}}))) st->on->session->kick(id);
        }, "btn ghost small warn"));
      }
      r.append(acts);
      list.append(r);
    }
    p.append(list);
    // the chat
    p.append(el("h2", "", on.t("net.chat")));
    El log = el("div", "net-chat");
    const size_t from = ses->chat.size() > 30 ? ses->chat.size() - 30 : 0;
    for (size_t i = from; i < ses->chat.size(); i++) {
      const ChatLine& l = ses->chat[i];
      El line = el("div", l.system ? "sys" : "");
      if (l.system) {
        std::string name = l.name;
        if (name.empty()) {
          auto it = ses->players.find(l.id);
          if (it != ses->players.end()) name = it->second.name;
        }
        line.textContent(on.t(l.text == "join" ? "net.joined" : l.text == "leave" ? "net.left" : "net.newHost", {{"name", name}}));
      } else line.append(el("b", "", (l.id == ses->you ? on.t("net.you") : l.name) + ": "), l.text);
      log.append(line);
    }
    p.append(log);
    const El msg = input(st->chatDraft, on.t("net.chatPlaceholder"));
    msg.set("maxLength", 300);
    msg.oninput([st, msg] { st->chatDraft = msg.value(); });
    const auto send = [st, msg] {
      if (st->on->session && st->on->session->chatSend(msg.value())) st->chatDraft = "";
      drawTogether(st);
    };
    msg.onkeydown([send](dom::Event& e) {
      e.stopPropagation();
      if (e.key == "Enter") send();
    });
    p.append(row("", {msg, button(on.t("net.send"), send)}));
    // 3.0.0: quick emote / reaction chips
    El emotes = el("div", "buttons net-quick-emotes");
    for (const char* emote : {"Hi!", "Follow me!", "Drift!", "Race?", "Nice!", "Wait up!"}) {
      const std::string etext(emote);
      emotes.append(button(etext, [st, etext] {
        st->on->sendEmote(etext);
        drawTogether(st);
      }, "btn ghost small net-quick-emote"));
    }
    p.append(emotes);
    plat::requestAnimationFrame([log](double) { log.scrollTop(1e9); });
    p.append(el("p", "note", on.t("net.togetherNote")));
    p.append(button(on.t("net.leave"), [st] {
      st->on->leave();
      drawTogether(st);
    }, "btn ghost warn"));
  } else {
    p.append(el("p", "note", on.t("net.togetherNote")));
    if (!c.signedIn() && c.info && c.info->guests == false) p.append(el("p", "note", on.t("net.noGuests")));
    else if (!c.signedIn()) {
      p.append(el("p", "note", on.t("net.togetherGuest")));
      const El g = input(on.guestName, on.t("net.namePlaceholder"));
      g.set("maxLength", 40);
      g.oninput([st, g] { st->on->guestName = g.value(); });
      p.append(row(on.t("net.name"), {g}));
    }
    // host
    if (c.signedIn()) {
      p.append(el("h2", "", on.t("net.host")));
      const El title = input("", on.t("net.sessionTitle"));
      title.set("maxLength", 60);
      const El pub = checkbox(false);
      const El gst = checkbox(false);
      p.append(row(on.t("net.sessionTitleLabel"), {title}), checkRow(pub, on.t("net.sessionPublic")));
      if (!(c.info && c.info->guests == false)) p.append(checkRow(gst, on.t("net.sessionGuests")));
      p.append(button(on.t("net.hostGo"), [st, title, pub, gst] { hostSession(st, trim(title.value()), pub.checked(), gst.checked()).detach(); }));
    }
    // join by code or link
    p.append(el("h2", "", on.t("net.join")));
    const El code = input(st->typed, on.t("net.codePlaceholder"));
    code.oninput([st, code] { st->typed = code.value(); });
    code.set("autocapitalize", "characters");
    p.append(row("", {code, button(on.t("net.joinGo"), [st, code] {
                     const std::optional<std::string> k = sessionCode(code.value());
                     if (!k) {
                       st->note = st->on->t("net.errCode");
                       drawTogether(st);
                       return;
                     }
                     joinCode(st, *k).detach();
                   })}));
    // the public sessions
    p.append(el("h2", "", on.t("net.sessions")));
    if (!st->sessions) p.append(el("p", "note", on.t("net.loading")));
    else if (st->sessions->empty()) p.append(el("p", "note", on.t("net.noSessions")));
    else {
      El list = el("div", "net-list");
      for (const SessionInfo& s : *st->sessions) {
        El r = el("div", "net-item");
        std::string summary = s.title.empty() ? s.code : s.title;
        if (s.players) summary += " · " + jsStr(*s.players) + (s.maxPlayers && *s.maxPlayers ? "/" + jsStr(*s.maxPlayers) : "");
        else if (s.maxPlayers && *s.maxPlayers) summary += " · 1/" + jsStr(*s.maxPlayers);
        if (!s.map.empty() && s.map != "0") {
          std::string mapLabel = s.map.size() > 14 ? s.map.substr(0, 14) + "…" : s.map;
          summary += " · " + mapLabel;
        }
        r.append(el("span", "", summary));
        const std::string k = s.code;
        r.append(button(on.t("net.joinGo"), [st, k] { joinCode(st, k).detach(); }, "btn ghost small"));
        list.append(r);
      }
      p.append(list);
    }
    p.append(button(on.t("net.refresh"), [st] {
      st->sessions.reset();
      drawTogether(st);
      refreshSessions(st).detach();
    }, "btn ghost small"));
  }
  if (!st->note.empty()) p.append(el("p", "note warn", st->note));
  El b = el("div", "buttons");
  b.append(button(on.t("back"), [st] { togetherDone(st); }));
  p.append(b);
  on.host.show(f.o);
}

// ------------------------------------------------------------------ uploading a picture (2.4, lane p)

struct UploadPanel {
  Online* on = nullptr;
  std::function<void()> back;
  std::optional<plat::ChosenFile> file;
  Bytes thumb;
  std::string thumbUrl;
  double width = 0, height = 0;
  ImageKind kind = "photo";
  double lat = JS_NAN, lon = JS_NAN;
  /** 'exif' | 'game' | 'map' | '' */
  std::string from;
  std::string heading;
  std::string taken;
  std::string title;
  std::string visibility = "private";
  std::string note;
  bool busy = false;
  bool uploaded = false;
};
using UploadP = std::shared_ptr<UploadPanel>;

void drawUpload(const UploadP& st);

void fromGame(const UploadP& st) {
  const std::optional<OnlineHost::Where> w = st->on->host.where ? st->on->host.where() : std::nullopt;
  if (!w) return;
  const auto [lat, lon] = worldToLatLon(w->x, w->z);
  st->lat = lat;
  st->lon = lon;
  st->from = "game";
  // (yaw 0 = north, positive to the left; a compass counts clockwise)
  st->heading = jsStr(jsRound(std::fmod(std::fmod((-w->yaw * 180) / M_PI, 360.0) + 360, 360.0)));
}

/** an ISO time of milliseconds since 1970 (Date.toISOString) */
std::string isoOf(double ms) {
  const time_t secs = static_cast<time_t>(std::floor(ms / 1000));
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &secs);
#else
  gmtime_r(&secs, &tm);
#endif
  char buf[40];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
                static_cast<int>(ms - std::floor(ms / 1000) * 1000));
  return buf;
}

/** the type of a picked file: what the device said, else by its bytes */
std::string typeOf(const plat::ChosenFile& f) {
  if (!f.type.empty()) return f.type;
  return sniffImageType(f.bytes);
}

Task<void> pickUploadFile(UploadP st) {
  std::string accept;
  for (const std::string& t : IMAGE_TYPES) accept += (accept.empty() ? "" : ",") + t;
  std::vector<plat::ChosenFile> files = co_await plat::pickFiles(accept, false, 512 * 1024, R"(\.(jpe?g|png|webp)$)");
  if (files.empty()) co_return;
  plat::ChosenFile f = std::move(files[0]);
  st->note = "";
  st->uploaded = false;
  // (a big one came only in part: the rest of it, for the upload)
  if (static_cast<double>(f.bytes.size()) < f.size && f.size < 512 * 1024 * 1024.0) {
    if (std::optional<Bytes> whole = co_await plat::readChosen(f.url, 0, f.size)) f.bytes = std::move(*whole);
  }
  f.type = typeOf(f);
  st->file = f;
  if (std::find(IMAGE_TYPES.begin(), IMAGE_TYPES.end(), f.type) == IMAGE_TYPES.end()) {
    st->note = st->on->t("net.imgBadType");
    drawUpload(st);
    co_return;
  }
  st->busy = true;
  drawUpload(st);
  const ImageMeta meta = fileMeta(f.bytes);
  const Thumb th = co_await makeThumb(f.url, 384);
  st->thumb = th.thumb;
  st->thumbUrl = th.thumb.empty() ? "" : dataUrl("image/jpeg", th.thumb);
  st->width = th.width ? th.width : meta.width;
  st->height = th.height ? th.height : meta.height;
  ImageMeta shape = meta;
  shape.width = st->width;
  shape.height = st->height;
  st->kind = kindOf(shape);
  if (std::isfinite(meta.lat) && std::isfinite(meta.lon)) {
    st->lat = meta.lat;
    st->lon = meta.lon;
    st->from = "exif";
  } else if (st->from.empty()) fromGame(st);
  if (std::isfinite(meta.heading)) st->heading = jsStr(jsRound(meta.heading));
  st->taken = std::isfinite(meta.time) ? isoOf(meta.time) : "";
  if (st->title.empty()) {
    std::string name = f.name;
    if (const size_t slash = name.find_last_of("/\\"); slash != std::string::npos) name = name.substr(slash + 1);
    if (const size_t dot = name.rfind('.'); dot != std::string::npos && dot > 0) name = name.substr(0, dot);
    st->title = name.substr(0, 120);
  }
  st->busy = false;
  drawUpload(st);
}

Task<void> uploadJob(UploadP st, UploadMeta meta) {
  Online& on = *st->on;
  std::exception_ptr failed;
  std::optional<ServerImage> img;
  try {
    img = co_await uploadImage(on.client, st->file->bytes, st->file->name, st->file->type, meta, st->thumb);
  } catch (...) {
    failed = std::current_exception();
  }
  if (failed) st->note = errorText(on, failed);
  else {
    if (img) on.images.add(*img);
    st->file.reset();
    st->thumb.clear();
    st->thumbUrl = "";
    st->title = "";
    st->note = on.t("net.uploaded");
    st->uploaded = true;
  }
  st->busy = false;
  drawUpload(st);
}

void drawUpload(const UploadP& st) {
  Online& on = *st->on;
  const auto leave = [st] { st->back(); };
  Frame f = frame(on, on.t("net.upload"), leave);
  const El& p = f.p;
  p.append(el("p", "note", on.t("net.uploadNote")));
  // (the port's: a button that opens the device's file dialog – the original's <input type="file">)
  const El pick = button(on.t("net.pickFile"), [st] {
    if (!st->busy) pickUploadFile(st).detach();
  }, "btn ghost net-file");
  p.append(row(on.t("net.file"), {pick}));
  if (st->file) {
    const plat::ChosenFile& file = *st->file;
    if (!st->thumbUrl.empty()) {
      El img = el("img", "net-thumb");
      img.src(st->thumbUrl);
      img.setAttribute("alt", "");
      p.append(img);
    }
    std::string name = file.name;
    if (const size_t slash = name.find_last_of("/\\"); slash != std::string::npos) name = name.substr(slash + 1);
    p.append(el("p", "note", name + " · " + toFixed(file.size / 1048576, 1) + " MB" + (st->width ? " · " + jsStr(st->width) + "×" + jsStr(st->height) : "")));
    // photo or panorama
    El kind = el("select");
    for (const char* k : {"photo", "pano360"}) {
      El op = el("option", "", on.t(std::string(k) == "photo" ? "net.kindPhoto" : "net.kindPano"));
      op.value(k);
      kind.append(op);
    }
    kind.value(st->kind);
    kind.on("change", [st, kind] {
      st->kind = kind.value();
      drawUpload(st);
    });
    p.append(row(on.t("net.kind"), {kind}));
    // where
    const std::string where = std::isfinite(st->lat) ? toFixed(st->lat, 5) + ", " + toFixed(st->lon, 5) + " (" + on.t("net.from." + (st->from.empty() ? std::string("game") : st->from)) + ")" : on.t("net.noPlace");
    p.append(row(on.t("net.place"), {el("span", "", where)}));
    El places = el("div", "buttons");
    if (on.host.where && on.host.where()) places.append(button(on.t("net.placeGame"), [st] {
      fromGame(st);
      drawUpload(st);
    }, "btn ghost small"));
    if (on.host.pickOnMap)
      places.append(button(on.t("net.placeMap"), [st] {
        st->on->host.pickOnMap([st](double x, double z) {
          const auto [lat, lon] = worldToLatLon(x, z);
          st->lat = lat;
          st->lon = lon;
          st->from = "map";
          drawUpload(st);
        });
      }, "btn ghost small"));
    p.append(places);
    const El hd = input(st->heading, "0 … 359", "number");
    hd.set("min", "0");
    hd.set("max", "359");
    hd.on("input", [st, hd] { st->heading = hd.value(); });
    if (st->kind == "photo") p.append(row(on.t("net.heading"), {hd}));
    const El title = input(st->title, on.t("net.titlePlaceholder"));
    title.set("maxLength", 120);
    title.on("input", [st, title] { st->title = title.value(); });
    p.append(row(on.t("net.title"), {title}));
    El vis = el("select");
    for (const char* v : {"private", "public"}) {
      El op = el("option", "", on.t(std::string(v) == "private" ? "net.private" : "net.public"));
      op.value(v);
      vis.append(op);
    }
    vis.value(st->visibility);
    vis.on("change", [st, vis] { st->visibility = vis.value(); });
    p.append(row(on.t("net.visibility"), {vis}), el("p", "note", on.t("net.visibilityNote")));
    p.append(button(on.t(st->busy ? "net.uploading" : "net.uploadGo"), [st] {
      if (st->busy || !st->file) return;
      Online& on = *st->on;
      ServerClient& c = on.client;
      const std::string hs = trim(st->heading);
      const double h = hs.empty() ? JS_NAN : jsNumber(hs);
      if (!hs.empty() && !(h >= 0 && h < 360)) {
        st->note = on.t("net.errHeading");
        drawUpload(st);
        return;
      }
      UploadMeta meta;
      meta.lat = st->lat;
      meta.lon = st->lon;
      meta.kind = st->kind;
      meta.visibility = st->visibility;
      meta.title = trim(st->title);
      meta.taken = st->taken;
      meta.heading = st->kind == "photo" && std::isfinite(h) ? h : JS_NAN;
      const double maxBytes = c.info && c.info->limits.count("imageBytes") ? c.info->limits.at("imageBytes") : 0;
      const std::string bad = checkUpload(st->file->type, st->file->size, meta, maxBytes, st->width, st->height);
      if (!bad.empty()) {
        st->note = on.t(bad, {{"mb", jsStr(jsRound(maxBytes / 1048576))}});
        drawUpload(st);
        return;
      }
      if (st->kind == "pano360" && !c.has("images360")) {
        st->note = on.t("net.noPanos");
        drawUpload(st);
        return;
      }
      st->busy = true;
      st->note = "";
      drawUpload(st);
      uploadJob(st, meta).detach();
    }));
  }
  if (!st->note.empty()) p.append(el("p", st->uploaded ? "note" : "note warn", st->note));
  El b = el("div", "buttons");
  b.append(button(on.t("back"), leave));
  p.append(b);
  on.host.show(f.o);
}

}  // namespace

void showUpload(Online& on, std::function<void()> back) {
  auto st = std::make_shared<UploadPanel>();
  st->on = &on;
  st->back = std::move(back);
  drawUpload(st);
}

void showImage(Online& on, const ServerImage& img, std::function<void()> back) {
  [](Online* on, ServerImage img, std::function<void()> back) -> Task<void> {
    std::string url;
    std::exception_ptr failed;
    try {
      url = co_await on->urls.url(img, "file");
    } catch (...) {
      failed = std::current_exception();
    }
    if (failed) {
      // (the port's: the original's alert() – a line in the HUD)
      if (on->host.message) on->host.message(errorText(*on, failed), "");
      co_return;
    }
    ServerClient& c = on->client;
    const bool mine = c.me && (c.me->id == img.owner || c.me->admin);
    std::string when;
    if (!img.taken.empty()) {
      const double ms = parseDateMs(img.taken);
      if (std::isfinite(ms)) {
        plat::DateTimeFormat f;
        f.dateStyle = "medium";
        when = plat::formatDate(ms, localeOf(on->host.settings->lang), f);
      }
    }
    std::string caption;
    for (const std::string& part : {img.title, img.ownerName.empty() ? std::string() : on->t("net.photoBy", {{"name", img.ownerName}}), when,
                                    img.visibility == "private" ? on->t("net.private") : std::string()})
      if (!part.empty()) caption += (caption.empty() ? "" : " · ") + part;
    ViewerOptions o;
    o.url = url;
    o.pano = img.kind == "pano360";
    o.heading = img.heading;
    o.caption = caption;
    o.closeLabel = on->t("back");
    o.gyroLabel = on->t("net.gyro");
    o.deleteLabel = on->t("net.deleteImage");
    o.maxTexture = on->host.maxTexture;
    o.cover = on->host.cover;
    o.onClose = back;
    if (mine) {
      const std::string id = img.id;
      o.onDelete = [on, id, back] {
        if (!plat::confirm(on->t("net.deleteImageAsk"))) return;
        [](Online* on, std::string id, std::function<void()> back) -> Task<void> {
          std::exception_ptr failed;
          try {
            co_await deleteImage(on->client, id);
          } catch (...) {
            failed = std::current_exception();
          }
          if (failed) {
            if (on->host.message) on->host.message(errorText(*on, failed), "");
            co_return;
          }
          on->images.remove(id);
          on->urls.forget(id);
          if (on->viewer) on->viewer->close();
          if (back) back();
        }(on, id, back)
            .detach();
      };
    }
    if (on->viewer) on->viewer->close();
    on->viewer = std::make_unique<PhotoViewer>(std::move(o));
    if (on->host.ui) on->host.ui.append(on->viewer->node);
  }(&on, img, std::move(back))
      .detach();
}

namespace {
}  // namespace

std::string gameLink(const std::string& base, const std::string& server, const std::vector<std::pair<std::string, std::string>>& extra) {
  std::string u = base;
  const size_t cut = u.find_first_of("?#");
  if (cut != std::string::npos) u.resize(cut);
  u += "?server=" + encodeURIComponent(server);
  for (const auto& [k, v] : extra) u += "&" + encodeURIComponent(k) + "=" + encodeURIComponent(v);
  return u;
}

void showAccount(Online& on, std::function<void()> back) {
  auto st = std::make_shared<AccountPanel>();
  st->on = &on;
  st->back = std::move(back);
  std::weak_ptr<AccountPanel> w = st;
  on.redraw = [w] {
    if (AccountP st = w.lock(); st && !st->busy) drawAccount(st);
  };
  drawAccount(st);
}

void showAdmin(Online& on, std::function<void()> back) {
  auto st = std::make_shared<AdminPanel>();
  st->on = &on;
  st->back = std::move(back);
  drawAdmin(st);
  loadAdmin(st).detach();
}

void showTogether(Online& on, std::function<void()> back, std::function<void()> openAccount) {
  auto st = std::make_shared<TogetherPanel>();
  st->on = &on;
  st->back = std::move(back);
  st->openAccount = std::move(openAccount);
  st->typed = on.joinCode.value_or("");
  // (redrawn on changes – but not under the player's fingers while typing)
  std::weak_ptr<TogetherPanel> w = st;
  st->redraw = [w] {
    if (typing()) return;
    if (TogetherP st = w.lock()) drawTogether(st);
  };
  on.redraw = st->redraw;
  drawTogether(st);
  if (on.client.has("multiplayer") && !on.session) refreshSessions(st).detach();
}

}  // namespace fs::net
