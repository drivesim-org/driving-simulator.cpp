// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/patchqueue.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/js.h"
#include "net/online.h"
#include "net/patchreview.h"
#include "platform/dom.h"
#include "platform/plat.h"
#include "game/settings.h"  // (2.6 lane x)
#include "ui/closex.h"
#include "ui/editor/texts.h"  // (2.6 lane x)
#include "ui/hud_parts.h"

namespace fs::net {

namespace {

using dom::El;
using dom::el;

El qButton(const std::string& text, std::function<void()> act, const std::string& cls = "btn ghost small") {
  El b = el("button", cls, text);
  b.type("button");
  b.onclick(std::move(act));
  return b;
}

struct Queue {
  Online* on = nullptr;
  std::function<void()> back;
  /** the tab: a state of the server */
  std::string tab = "new";
  PatchQueue list;
  bool loaded = false;
  /** what the last action said (an error, or what was done) */
  std::string note;
  bool warn = false;
  /** the patch being decided on and the state it is to get (the note field under it) */
  std::string deciding;
  std::string decision;
  /** the patch whose stored report is shown, and it (nullopt: none stored) */
  std::string reportOf;
  std::optional<ServerReport> report;
  bool reportLoaded = false;
  /** the accepted patches chosen to be merged */
  std::vector<std::string> chosen;
  /** a request on its way: the buttons wait */
  bool busy = false;
  bool shown = true;
  /** (2.6 lane x) only the patches that act near where the player is */
  bool nearMe = false;
};
using QueueP = std::shared_ptr<Queue>;

void drawQueue(const QueueP& st);

std::string errText(const Online& on, std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const ServerError& s) {
    if (s.code == "offline" || s.code == "timeout") return on.t("net.errOffline");
    if (s.code == "forbidden" || s.code == "not_admin") return on.t("net.errForbidden");
    if (s.code == "not_found") return on.t("net.errNotFound");
    return on.t("net.errServer") + " (" + s.code + (s.message.empty() ? "" : ": " + s.message) + ")";
  } catch (const PlainError& p) {
    return p.text;
  } catch (const std::exception& x) {
    return on.t("net.errServer") + " (" + x.what() + ")";
  }
}

const ServerPatch* find(const Queue& q, const std::string& id) {
  for (const ServerPatch& p : q.list.patches)
    if (p.id == id) return &p;
  return nullptr;
}

std::string titleOf(const ServerPatch& p) { return p.title.empty() ? p.id : p.title; }

Task<void> loadQueue(QueueP st) {
  std::exception_ptr failed;
  try {
    PatchQueue q = co_await reviewList(st->on->client, st->tab);
    st->list = std::move(q);
    st->loaded = true;
  } catch (...) {
    failed = std::current_exception();
  }
  if (failed) {
    st->note = errText(*st->on, failed);
    st->warn = true;
  }
  // (what was chosen and is no longer listed is not chosen)
  std::erase_if(st->chosen, [&](const std::string& id) { return !find(*st, id); });
  if (st->shown) drawQueue(st);
}

/** a request of the panel – it puts what it did into `note`; on a failure the error goes there – the list comes anew afterwards */
Task<void> queueRun(QueueP st, Task<void> job) {
  std::exception_ptr failed;
  try {
    co_await job;
  } catch (...) {
    failed = std::current_exception();
  }
  st->busy = false;
  if (failed) {
    st->note = errText(*st->on, failed);
    st->warn = true;
  }
  co_await loadQueue(st);
}

void queueAct(const QueueP& st, Task<void> job) {
  st->busy = true;
  st->note.clear();
  st->warn = false;
  drawQueue(st);
  queueRun(st, std::move(job)).detach();
}

Task<void> decideJob(QueueP st, std::string id, std::string state, std::string note) {
  const ServerPatch p = co_await reviewDecide(st->on->client, id, state, note);
  // (decided: the copy taken to look at it is not needed any more)
  if (st->on->host.reviewDone) st->on->host.reviewDone(id);
  st->note = st->on->t("net.pq.decided", {{"title", titleOf(p)}, {"state", st->on->t("net.pq.state." + p.state)}});
}

Task<void> deleteJob(QueueP st, std::string id, std::string title) {
  co_await reviewDelete(st->on->client, id);
  if (st->on->host.reviewDone) st->on->host.reviewDone(id);
  st->note = st->on->t("net.pq.deleted", {{"title", title}});
}

bool save(const patch::PatchDoc& doc, const std::string& region, std::string& name) {
  name = reviewFileName(doc, region);
  const std::string mime = patch::patchFileEnding(doc) == ".fspatch.json" ? "application/json" : "application/octet-stream";
  return plat::saveFile(name, mime, patch::patchFile(doc));
}

// --- 2.6 lane x: the queue's leftovers – its words are the editor's (web/lang/editor, key prefix ed.x26.pq.) ---

/** how far "near me" reaches (m) */
constexpr double QUEUE_NEAR = 1500;

std::string qt(const Online& on, const std::string& key, const TrParams& params = {}) { return ed::text(key, on.host.settings ? on.host.settings->lang : std::string("en"), params); }

/** the patches of the list as the panel shows them: all, or those near the player on the map they are on */
std::vector<const ServerPatch*> listed(const Queue& q) {
  std::vector<const ServerPatch*> out;
  const std::optional<OnlineHost::ReviewPlace> at = q.nearMe && q.on->host.reviewPlace ? q.on->host.reviewPlace() : std::nullopt;
  for (const ServerPatch& p : q.list.patches)
    if (!at || (p.region == at->region && patchNear(p, at->x, at->z, QUEUE_NEAR))) out.push_back(&p);
  return out;
}

/** this game's report of the patch stored beside it on the server; then the stored report is shown */
Task<void> storeReportJob(QueueP st, std::string id) {
  const std::optional<OnlineHost::ReviewReport> r = st->on->host.reviewReportOf ? st->on->host.reviewReportOf(id) : std::nullopt;
  if (!r) throw PlainError(qt(*st->on, "ed.x26.pq.notHere"));
  co_await reviewStoreReport(st->on->client, id, r->map, r->text);
  st->note = qt(*st->on, "ed.x26.pq.stored", {{"map", r->map.substr(0, std::min<size_t>(10, r->map.size()))}});
  // (shown anew: what the server keeps now)
  st->reportOf = id;
  st->report.reset();
  st->reportLoaded = false;
  // (the one for this build of the map – the newest is the same but for two stored in one millisecond)
  std::optional<ServerReport> now = co_await reviewReport(st->on->client, id, r->map);
  st->report = std::move(now);
  st->reportLoaded = true;
}

// --- 2.6 lane x: end ---

Task<void> downloadJob(QueueP st, std::string id, std::string region) {
  const Bytes file = co_await reviewFile(st->on->client, id);
  patch::PatchDoc doc;
  std::string why, name;
  if (!patch::readPatch(file, doc, &why)) throw PlainError(st->on->t("net.pq.notPatch"));
  if (!save(doc, region, name)) throw PlainError(st->on->t("net.pq.saveFailed"));
  st->note = st->on->t("net.pq.saved", {{"file", name}});
}

Task<void> mergeJob(QueueP st, std::vector<std::string> ids) {
  std::vector<Bytes> files;
  std::string region;
  for (const std::string& id : ids) {
    if (const ServerPatch* p = find(*st, id); p && region.empty()) region = p->region;
    files.push_back(co_await reviewFile(st->on->client, id));
  }
  std::string why, name;
  const std::shared_ptr<patch::PatchDoc> merged = mergeFiles(files, "", nullptr, &why);
  if (!merged) throw PlainError(st->on->t("net.pq.notPatch"));
  if (!save(*merged, region, name)) throw PlainError(st->on->t("net.pq.saveFailed"));
  st->chosen.clear();
  st->note = st->on->t("net.pq.merged", {{"n", jsStr(static_cast<double>(ids.size()))}, {"file", name}});
}

Task<void> lookJob(QueueP st, std::string id) {
  const ServerPatch* p = find(*st, id);
  if (!p || !st->on->host.reviewPatch) co_return;
  const std::string region = p->region;
  double x = 0, z = 0;
  if (p->box) {
    x = ((*p->box)[0] + (*p->box)[2]) / 2;
    z = ((*p->box)[1] + (*p->box)[3]) / 2;
  }
  const bool hasBox = p->box.has_value();
  st->busy = true;
  drawQueue(st);
  std::exception_ptr failed;
  Bytes file;
  try {
    file = co_await reviewFile(st->on->client, id);
  } catch (...) {
    failed = std::current_exception();
  }
  st->busy = false;
  if (failed) {
    st->note = errText(*st->on, failed);
    st->warn = true;
    if (st->shown) drawQueue(st);
    co_return;
  }
  // (the game goes into the editor: the panels are gone; else it says why not)
  const std::string why = st->on->host.reviewPatch(region, file, hasBox, x, z);
  if (why.empty()) {
    st->shown = false;
    co_return;
  }
  st->note = st->on->t(why);
  st->warn = true;
  if (st->shown) drawQueue(st);
}

Task<void> reportJob(QueueP st, std::string id) {
  st->reportOf = id;
  st->report.reset();
  st->reportLoaded = false;
  drawQueue(st);
  std::exception_ptr failed;
  try {
    std::optional<ServerReport> r = co_await reviewReport(st->on->client, id);
    if (st->reportOf == id) st->report = std::move(r);
  } catch (...) {
    failed = std::current_exception();
  }
  if (st->reportOf != id) co_return;
  st->reportLoaded = true;
  if (failed) {
    st->reportOf.clear();
    st->note = errText(*st->on, failed);
    st->warn = true;
  }
  if (st->shown) drawQueue(st);
}

/** the buttons of a decision a patch in that state can get */
std::vector<std::string> decisions(const std::string& state) {
  if (state == "new") return {"accepted", "rejected"};
  if (state == "accepted") return {"applied", "rejected"};
  if (state == "rejected") return {"accepted"};
  if (state == "applied") return {"accepted"};
  return {"accepted", "rejected"};
}

El card(const QueueP& st, const ServerPatch& p) {
  Online& on = *st->on;
  const std::string id = p.id;
  El c = el("div", "net-item pq-item");
  c.dataset("patch", id);
  El who = el("div", "net-who");
  const std::string by = !p.author.empty() ? p.author : !p.accountName.empty() ? p.accountName : on.t("net.pq.guest");
  std::string facts = on.t("net.pq.by", {{"name", by}}) + " · " + (p.region.empty() ? on.t("net.pq.siteMap") : p.region) + " · " +
                      on.t("net.pq.ops", {{"n", jsStr(static_cast<double>(p.ops))}}) + " · " + p.updated.substr(0, std::min<size_t>(10, p.updated.size()));
  if (p.revision > 1) facts += " · " + on.t("net.pq.revision", {{"n", jsStr(static_cast<double>(p.revision))}});
  who.append(el("b", "", titleOf(p)), el("small", "", facts));
  if (!p.note.empty()) who.append(el("small", "pq-note", on.t("net.pq.noteIs", {{"note", p.note}})));
  c.append(who);

  El acts = el("div", "net-acts");
  const auto add = [&](El b) {
    b.disabled(st->busy);
    acts.append(b);
  };
  if (on.host.reviewPatch) add(qButton(on.t("net.pq.look"), [st, id] { lookJob(st, id).detach(); }, "btn small pq-look"));
  add(qButton(on.t(st->reportOf == id ? "net.pq.reportHide" : "net.pq.report"), [st, id] {
    if (st->reportOf == id) {
      st->reportOf.clear();
      drawQueue(st);
    } else {
      reportJob(st, id).detach();
    }
  }));
  // (2.6 lane x: the patch is applied in this game now – looked at on the map –: what its applier says can be stored beside it)
  if (on.host.reviewReportOf && on.host.reviewReportOf(id)) add(qButton(qt(on, "ed.x26.pq.store"), [st, id] { queueAct(st, storeReportJob(st, id)); }, "btn ghost small pq-store"));
  const std::string region = p.region;
  add(qButton(on.t("net.pq.download"), [st, id, region] { queueAct(st, downloadJob(st, id, region)); }));
  for (const std::string& d : decisions(p.state)) {
    add(qButton(on.t("net.pq.do." + d), [st, id, d] {
      const bool same = st->deciding == id && st->decision == d;
      st->deciding = same ? "" : id;
      st->decision = d;
      drawQueue(st);
    }, std::string("btn small pq-do-") + d + (d == "rejected" ? " ghost warn" : "")));
  }
  if (p.state == "accepted") {
    const bool taken = std::find(st->chosen.begin(), st->chosen.end(), id) != st->chosen.end();
    add(qButton(on.t(taken ? "net.pq.mergeTaken" : "net.pq.mergeTake"), [st, id, taken] {
      if (taken) std::erase(st->chosen, id);
      else st->chosen.push_back(id);
      drawQueue(st);
    }, std::string("btn ghost small pq-take") + (taken ? " on" : "")));
  }
  const std::string title = titleOf(p);
  add(qButton(on.t("net.adminDelete"), [st, id, title] {
    if (plat::confirm(st->on->t("net.pq.deleteAsk", {{"title", title}}))) queueAct(st, deleteJob(st, id, title));
  }, "btn ghost small warn pq-delete"));
  c.append(acts);

  // the decision: a note to the player, then the same word once more
  if (st->deciding == id) {
    El box = el("div", "pq-decide");
    const El field = el("textarea", "net-input pq-note-field");
    field.set("rows", 2);
    field.set("maxLength", static_cast<int>(PATCH_NOTE_MAX));
    field.placeholder(on.t("net.pq.notePlaceholder"));
    field.value(p.note);
    const std::string d = st->decision;
    El row = el("div", "buttons");
    row.append(qButton(on.t("net.pq.do." + d), [st, id, d, field] {
                 st->deciding.clear();
                 queueAct(st, decideJob(st, id, d, trim(field.value())));
               }, "btn pq-confirm"),
               qButton(on.t("back"), [st] {
                 st->deciding.clear();
                 drawQueue(st);
               }));
    box.append(el("label", "", on.t("net.pq.noteLabel")), field, row);
    if (d == "applied") box.append(el("p", "note", on.t("net.pq.appliedHint")));
    c.append(box);
  }
  // the report the admin's tools stored
  if (st->reportOf == id) {
    if (!st->reportLoaded) c.append(el("p", "note pq-report", on.t("net.pq.loading")));
    else if (!st->report) c.append(el("p", "note pq-report", on.t("net.pq.noReport")));
    else {
      c.append(el("p", "note", on.t("net.pq.reportOf", {{"map", st->report->map}, {"date", st->report->created.substr(0, std::min<size_t>(10, st->report->created.size()))}})));
      c.append(el("pre", "pq-report", st->report->text));
    }
  }
  return c;
}

void drawQueue(const QueueP& st) {
  if (!st->shown) return;
  Online& on = *st->on;
  El o = el("div", "overlay");
  El p = el("div", "panel narrow net-panel pq-panel");
  o.append(p);
  p.append(closeX(on.t("back"), [st] {
             st->shown = false;
             st->back();
           }),
           el("h1", "", on.t("net.pq.title")));
  // the states as tabs
  El tabs = el("div", "pq-tabs");
  for (const char* s : PATCH_STATES) {
    const std::string state = s;
    const bool here = st->tab == state;
    std::string label = on.t("net.pq.state." + state);
    if (here && st->loaded) label += " (" + jsStr(static_cast<double>(listed(*st).size())) + ")";  // (2.6 lane x: as listed)
    El b = qButton(label, [st, state] {
      if (st->tab == state) return;
      st->tab = state;
      st->loaded = false;
      st->deciding.clear();
      st->reportOf.clear();
      st->note.clear();
      loadQueue(st).detach();
      drawQueue(st);
    }, std::string("btn small pq-tab") + (here ? " on" : " ghost"));
    b.dataset("state", state);
    b.setAttribute("aria-pressed", here ? "true" : "false");
    tabs.append(b);
  }
  p.append(tabs);
  if (!st->note.empty()) p.append(el("p", st->warn ? "note warn pq-said" : "note pq-said", st->note));
  if (st->tab == "accepted") {
    p.append(el("p", "note", on.t("net.pq.mergeHint")));
    if (st->chosen.size() >= 2) {
      const std::vector<std::string> ids = st->chosen;
      El m = qButton(on.t("net.pq.mergeDo", {{"n", jsStr(static_cast<double>(ids.size()))}}), [st, ids] { queueAct(st, mergeJob(st, ids)); }, "btn pq-merge");
      m.disabled(st->busy);
      p.append(m);
    }
  }
  // --- 2.6 lane x: "only near me" – the patches that act within 1.5 km of the player, on the map the player is on ---
  if (on.host.reviewPlace && on.host.reviewPlace()) {
    El nearBtn = qButton(qt(on, "ed.x26.pq.near"), [st] {
      st->nearMe = !st->nearMe;
      drawQueue(st);
    }, std::string("btn small pq-near") + (st->nearMe ? " on" : " ghost"));
    nearBtn.setAttribute("aria-pressed", st->nearMe ? "true" : "false");
    p.append(nearBtn);
  }
  const std::vector<const ServerPatch*> shownNow = listed(*st);
  El list = el("div", "net-list pq-list");
  if (!st->loaded) list.append(el("p", "note", on.t("net.pq.loading")));
  else if (st->list.patches.empty()) list.append(el("p", "note pq-empty", on.t("net.pq.none")));
  else if (shownNow.empty()) list.append(el("p", "note pq-empty pq-none-near", qt(on, "ed.x26.pq.noneNear", {{"n", jsStr(static_cast<double>(st->list.patches.size()))}})));
  for (const ServerPatch* sp : shownNow) list.append(card(st, *sp));
  // --- 2.6 lane x: end ---
  p.append(list);
  El b = el("div", "buttons");
  b.append(qButton(on.t("net.refresh"), [st] { loadQueue(st).detach(); }, "btn ghost"), qButton(on.t("back"), [st] {
             st->shown = false;
             st->back();
           }, "btn"));
  p.append(b);
  on.host.show(o);
}

}  // namespace

void showPatchQueue(Online& on, std::function<void()> back) {
  auto st = std::make_shared<Queue>();
  st->on = &on;
  st->back = std::move(back);
  drawQueue(st);
  loadQueue(st).detach();
  // (2.6 lane x: the queue's newer words are the editor's – fetched for the language in use, the panel drawn with them)
  const std::string lang = on.host.settings ? on.host.settings->lang : std::string("en");
  if (!ed::haveTexts(lang)) {
    [](QueueP st, std::string lang) -> Task<void> {
      const bool ok = co_await ed::loadTexts(lang);
      if (ok && st->shown) drawQueue(st);
    }(st, lang)
        .detach();
  }
}

}  // namespace fs::net
