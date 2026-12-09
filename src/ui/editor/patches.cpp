// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/patches.h"

#include <algorithm>

#include "editor/schema.h"
#include "platform/plat.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

/** the day of a time as the patches write it ("2026-12-02T18:30:00Z" → "2026-12-02") */
std::string dayOf(const std::string& created) { return created.substr(0, std::min<size_t>(10, created.size())); }

}  // namespace

bool opPlace(const patch::Op& o, double& x, double& z) {
  if (o.t.at.size() >= 2) {
    // (a road: the middle one of its anchors)
    const size_t mid = (o.t.at.size() / 2 / 2) * 2;
    x = o.t.at[mid];
    z = o.t.at[mid + 1];
    return true;
  }
  if (o.v.isObject() && o.v.at("x").isNumber() && o.v.at("z").isNumber()) {
    x = o.v.at("x").number;
    z = o.v.at("z").number;
    return true;
  }
  if (o.p.size() >= 2 && (o.op == "area" || o.op == "content")) {
    double sx = 0, sz = 0;
    const size_t n = o.p.size() / 2;
    for (size_t i = 0; i < n; i++) {
      sx += o.p[i * 2];
      sz += o.p[i * 2 + 1];
    }
    x = sx / static_cast<double>(n);
    z = sz / static_cast<double>(n);
    return true;
  }
  return false;
}

PatchesPanel::PatchesPanel(PatchesHost host_) : host(std::move(host_)) {
  box = el("div", "ed-box ed-sheet ed-patches");
  box.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
}

PatchesPanel::~PatchesPanel() {
  *alive = false;
  box.remove();
}

std::string PatchesPanel::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void PatchesPanel::open() {
  on = true;
  message.clear();
  details.clear();
  renaming.clear();
  deleting.clear();
  agreeing.clear();
  host.into.replaceChildren();
  host.into.append(box);
  host.into.hidden(false);
  merging = false;
  chosen.clear();
  draw();
  // (S5, second part: what became of the patches that were sent – "part of the map now" is said on their cards)
  if (host.refreshStates && host.hasServer && host.hasServer()) askServer().detach();
}

Task<void> PatchesPanel::askServer() {
  const std::shared_ptr<bool> live = alive;
  const int changed = co_await host.refreshStates();
  if (*live && on && changed > 0) draw();
}

void PatchesPanel::openOn(const std::string& id) {
  if (!on) open();
  details = id;
  draw();
}

bool PatchesPanel::mergeChosen() {
  std::string why;
  const size_t n = chosen.size();
  const std::string id = host.editor->mergePatches(chosen, "", &why);
  merging = false;
  chosen.clear();
  if (id.empty()) {
    message = t("ed.pm.mergeFailed");
    draw();
    return false;
  }
  const patch::StoredPatch* kept = host.editor->host().store ? host.editor->host().store->byId(id) : nullptr;
  message = t("ed.pm.merged", {{"n", static_cast<double>(n)}, {"title", kept && !kept->title.empty() ? kept->title : id}});
  draw();
  return true;
}

void PatchesPanel::close() {
  if (!on) return;
  on = false;
  box.remove();
  host.into.replaceChildren();
  host.into.hidden(true);
}

void PatchesPanel::draw() {
  if (!on) return;
  box.replaceChildren();
  const dom::El head = el("div", "ed-head");
  head.append(el("h3", "", t("ed.pm.title")), iconButton("ed-small", "close", "", t("ed.closePanel"), [this] { close(); }));
  box.append(head);
  if (!message.empty()) box.append(el("p", "ed-message", message));
  const patch::PatchStore* store = host.editor->host().store;
  const dom::El top = el("div", "ed-actions");
  top.append(iconButton("ed-wide ed-import", "import", t("ed.pm.import"), "", [this] { importFile().detach(); }));
  // (S5, second part) several patches of this map made one
  {
    int here = 0;
    if (store)
      for (const patch::StoredPatch& p : store->list) here += p.region == host.editor->host().region && !host.editor->editing(p.id);
    if (here >= 2 && !merging)
      top.append(iconButton("ed-wide ed-merge", "duplicate", t("ed.pm.merge"), "", [this] {
        merging = true;
        chosen.clear();
        message.clear();
        draw();
      }));
  }
  box.append(top);
  if (merging) {
    box.append(el("p", "ed-muted ed-merge-hint", t("ed.pm.mergeHint")));
    const dom::El acts = el("div", "ed-actions");
    const dom::El go = iconButton("ed-wide ed-done ed-merge-do", "check", t("ed.pm.mergeDo", {{"n", static_cast<double>(chosen.size())}}), "", [this] { mergeChosen(); });
    go.disabled(chosen.size() < 2);
    acts.append(go, iconButton("ed-wide ed-merge-cancel", "close", t("ed.cancel"), "", [this] {
                  merging = false;
                  chosen.clear();
                  draw();
                }));
    box.append(acts);
  }
  if (!store || store->list.empty()) box.append(el("p", "ed-muted", t("ed.pm.none")));
  if (store) {
    const dom::El list = el("div", "ed-cards");
    // (the newest first: the list is kept in the order they were made)
    for (size_t i = store->list.size(); i-- > 0;) list.append(card(store->list[i]));
    box.append(list);
  }
  box.append(settings());
}

dom::El PatchesPanel::card(const patch::StoredPatch& p) {
  Editor& ed = *host.editor;
  const std::string id = p.id;
  const bool here = p.region == ed.host().region;
  const bool editing = ed.editing(id);
  const dom::El c = el("div", "ed-card");
  c.dataset("patch", id);

  // its name (or the field to give it another), and what it is
  if (renaming == id) {
    const dom::El row = el("div", "ed-row");
    const dom::El input = el("input", "ed-text");
    input.type("text");
    input.value(p.title);
    input.setAttribute("maxlength", "80");
    input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
    input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
    row.append(input, iconButton("ed-ok", "check", t("ed.ok"), "", [this, id, input] {
                 const std::string title = input.value();
                 if (!title.empty()) host.editor->renamePatch(id, title);
                 renaming.clear();
                 draw();
               }),
               iconButton("", "close", "", t("ed.cancel"), [this] {
                 renaming.clear();
                 draw();
               }));
    c.append(row);
  } else {
    c.append(el("strong", "ed-card-title", p.title.empty() ? id : p.title));
  }
  std::string facts = t("ed.count", {{"n", static_cast<double>(p.ops)}}) + " · " + dayOf(p.created);
  if (!here) facts += " · " + t("ed.pm.otherMap");
  if (editing) facts += " · " + t("ed.pm.editing");
  if (p.review) {
    // (G4: an admin's copy of a patch of the review queue – not the player's own, never sent from here)
    facts += " · " + t("ed.pm.review");
  } else if (host.hasServer && host.hasServer()) {
    if (!p.sent) facts += " · " + t("ed.pm.notSent");
    else facts += " · " + t(p.state.empty() ? std::string("ed.pm.sent") : "ed.pm.server." + p.state);
  } else if (p.sent) {
    facts += " · " + t("ed.pm.sent");
  }
  c.append(el("span", "ed-muted ed-card-facts", facts));
  // (G4: what the server's admin wrote about it)
  if (p.sent && !p.note.empty()) c.append(el("p", "ed-card-note", t("ed.pm.note", {{"note", p.note}})));

  // what the applier said, in sums (a patch in use on this map)
  const patch::Loaded* loaded = here && ed.host().patches ? ed.host().patches->byId(id) : nullptr;
  if (loaded && !editing) {
    int n[6] = {0, 0, 0, 0, 0, 0};
    for (const patch::OpReport& r : loaded->report) n[static_cast<int>(r.state)]++;
    const dom::El sums = el("div", "ed-sums");
    const auto sum = [&](patch::OpState s, const char* key, const char* cls) {
      const int count = n[static_cast<int>(s)];
      if (!count) return;
      const dom::El chip = el("span", std::string("ed-chip ") + cls, t(key, {{"n", static_cast<double>(count)}}));
      chip.dataset("state", patch::opStateName(s));
      sums.append(chip);
    };
    sum(patch::OpState::Applied, "ed.pm.n.applied", "ok");
    sum(patch::OpState::Obsolete, "ed.pm.n.obsolete", "");
    sum(patch::OpState::Conflict, "ed.pm.n.conflict", "warn");
    sum(patch::OpState::Orphaned, "ed.pm.n.orphaned", "bad");
    sum(patch::OpState::Unsupported, "ed.pm.n.unsupported", "bad");
    sum(patch::OpState::Pending, "ed.pm.n.pending", "");
    c.append(sums);
  }

  // asked first: delete; the licence before the first sending
  if (deleting == id) {
    c.append(el("p", "", t("ed.pm.deleteAsk")));
    const dom::El ask = el("div", "ed-actions");
    ask.append(iconButton("ed-wide", "", t("ed.cancel"), "", [this] {
                 deleting.clear();
                 draw();
               }),
               iconButton("ed-wide ed-danger ed-yes", "delete", t("ed.delete"), "", [this, id] {
                 deleting.clear();
                 if (details == id) details.clear();
                 host.editor->deletePatch(id);
                 draw();
               }));
    c.append(ask);
    return c;
  }
  if (agreeing == id) {
    c.append(el("p", "", t("ed.save.licence")));
    const dom::El ask = el("div", "ed-actions");
    ask.append(iconButton("ed-wide", "", t("ed.cancel"), "", [this] {
                 agreeing.clear();
                 draw();
               }),
               iconButton("ed-wide ed-done ed-yes", "upload", t("ed.save.agree"), "", [this, id] {
                 agreeing.clear();
                 if (host.prefs && host.setPrefs) {
                   SavePrefs prefs = host.prefs();
                   prefs.licenceOk = true;
                   host.setPrefs(prefs);
                 }
                 sendNow(id).detach();
               }));
    c.append(ask);
    return c;
  }

  // (S5, second part) the server says it is part of the map: the copy on the device is not needed any more
  if (p.sent && p.state == "applied") c.append(el("p", "ed-muted ed-card-applied", t("ed.pm.appliedHint")));
  const dom::El acts = el("div", "ed-actions ed-wrap");
  if (merging) {
    // while patches are chosen to become one, a card has that one switch
    if (here && !editing) {
      const bool taken = std::find(chosen.begin(), chosen.end(), id) != chosen.end();
      const dom::El take = iconButton(std::string("ed-switch ed-merge-take") + (taken ? " on" : ""), taken ? "check" : "", t("ed.pm.mergeTake"), "", [this, id, taken] {
        if (taken) std::erase(chosen, id);
        else chosen.push_back(id);
        draw();
      });
      take.setAttribute("role", "switch");
      take.setAttribute("aria-checked", taken ? "true" : "false");
      acts.append(take);
    }
    c.append(acts);
    return c;
  }
  if (here) {
    const bool isOn = p.on;
    const dom::El sw = iconButton(std::string("ed-switch") + (isOn ? " on" : ""), isOn ? "check" : "", t(isOn ? "ed.pm.on" : "ed.pm.off"), "", [this, id, isOn] {
      host.editor->setPatchOn(id, !isOn);
      draw();
    });
    sw.setAttribute("role", "switch");
    sw.setAttribute("aria-checked", isOn ? "true" : "false");
    acts.append(sw);
    const dom::El open = iconButton("ed-open", "edit", t("ed.pm.open"), ed.session.empty() ? std::string() : t("ed.pm.openBusy"), [this, id] {
      if (host.editor->openPatch(id)) {
        close();
      } else {
        message = t("ed.pm.openBusy");
        draw();
      }
    });
    open.disabled(editing);
    acts.append(open);
  }
  acts.append(iconButton("ed-rename", "rename", t("ed.pm.rename"), "", [this, id] {
    renaming = id;
    draw();
  }));
  acts.append(iconButton("ed-export", "download", t("ed.pm.export"), "", [this, id] {
    const std::string file = host.editor->exportPatch(id);
    message = file.empty() ? t("ed.done.failed") : t("ed.done.saved", {{"file", file}});
    draw();
  }));
  // (2.5, G5: where the device can hand a file to another app – a phone's browser, the Android app)
  if (plat::canShareFiles())
    acts.append(iconButton("ed-share", "share", t("ed.pm.share"), "", [this, id] {
      const std::string file = host.editor->exportPatch(id, true);
      if (file.empty()) message = t("ed.done.failed");
      draw();
    }));
  if (host.hasServer && host.hasServer() && host.send && !p.review) {
    const dom::El send = iconButton("ed-send", "upload", sending == id ? t("ed.pm.sending") : t("ed.pm.send"), "", [this, id] {
      if (host.prefs && !host.prefs().licenceOk) {
        agreeing = id;
        draw();
      } else {
        sendNow(id).detach();
      }
    });
    send.disabled(!sending.empty() || (p.sent && !editing));
    acts.append(send);
  }
  if (loaded && !editing) {
    acts.append(iconButton(std::string("ed-report") + (details == id ? " on" : ""), "changes", t("ed.pm.report"), "", [this, id] {
      details = details == id ? std::string() : id;
      draw();
    }));
  }
  const dom::El del = iconButton("ed-danger ed-delete", "delete", t("ed.delete"), "", [this, id] {
    deleting = id;
    draw();
  });
  del.disabled(editing);
  acts.append(del);
  c.append(acts);
  if (details == id && loaded && !editing) c.append(report(p));
  return c;
}

dom::El PatchesPanel::report(const patch::StoredPatch& p) {
  Editor& ed = *host.editor;
  const dom::El out = el("div", "ed-report-lines");
  const patch::Loaded* loaded = ed.host().patches ? ed.host().patches->byId(p.id) : nullptr;
  if (!loaded) return out;
  size_t shown = 0, more = 0;
  for (size_t i = 0; i < loaded->report.size() && i < loaded->doc->ops.size(); i++) {
    const patch::OpReport& r = loaded->report[i];
    if (r.state == patch::OpState::Applied || r.state == patch::OpState::Pending) continue;
    // (a long list stays a list one can read on a phone)
    if (shown >= 60) {
      more++;
      continue;
    }
    shown++;
    const patch::Op& o = loaded->doc->ops[i];
    const std::string& kind = !o.t.empty() ? o.t.k : o.k;
    std::string what = t(kindLabel(kind));
    if (what == kindLabel(kind)) what = kind;
    const std::string& name = !o.t.name.empty() ? o.t.name : o.t.code;
    if (!name.empty()) what += " “" + name + "”";
    const dom::El line = el("div", "ed-report-line");
    line.dataset("state", patch::opStateName(r.state));
    const dom::El words = el("div", "ed-report-words");
    words.append(el("strong", "", what), el("span", "ed-muted", t(std::string("ed.pm.is.") + patch::opStateName(r.state))));
    line.append(words);
    double x = 0, z = 0;
    if (opPlace(o, x, z) && host.goTo) {
      line.append(iconButton("ed-goto", "goto", t("ed.pm.goto"), "", [this, x, z] {
        close();
        host.goTo(x, z);
      }));
    }
    out.append(line);
  }
  // (first look: "Every change was applied" stood under "Not loaded here: 10" – changes that wait are said as waiting)
  size_t waiting = 0;
  for (const patch::OpReport& r : loaded->report)
    if (r.state == patch::OpState::Pending) waiting++;
  if (shown == 0) out.append(el("p", "ed-muted", waiting > 0 ? t("ed.pm.n.pending", {{"n", static_cast<double>(waiting)}}) : t("ed.pm.allApplied")));
  if (more > 0) out.append(el("p", "ed-muted", "+ " + std::to_string(more)));
  return out;
}

dom::El PatchesPanel::settings() {
  const dom::El out = el("div", "ed-save-settings");
  if (!host.prefs || !host.setPrefs) return out;
  const SavePrefs now = host.prefs();
  out.append(el("h3", "", t("ed.save.title")));
  const dom::El modes = el("div", "ed-choices");
  const std::pair<const char*, const char*> MODES[] = {
      {"download+server", "ed.save.both"}, {"download", "ed.save.download"}, {"server", "ed.save.server"}, {"ask", "ed.save.ask"}, {"device", "ed.save.device"}};
  for (const auto& [mode, key] : MODES) {
    const std::string m = mode;
    const dom::El b = iconButton(std::string("ed-choice") + (now.mode == m ? " on" : ""), "", t(key), "", [this, m] {
      SavePrefs prefs = host.prefs();
      prefs.mode = m;
      host.setPrefs(prefs);
      draw();
    });
    b.dataset("mode", m);
    b.setAttribute("aria-pressed", now.mode == m ? "true" : "false");
    modes.append(b);
  }
  out.append(modes);
  if (!(host.hasServer && host.hasServer()) && (now.mode == "download+server" || now.mode == "server")) out.append(el("p", "ed-muted", t("ed.save.noServer")));
  const dom::El mine = iconButton(std::string("ed-wide ed-check ed-use-mine") + (now.useMine ? " on" : ""), now.useMine ? "check" : "", t("ed.save.useMine"), "", [this] {
    SavePrefs prefs = host.prefs();
    prefs.useMine = !prefs.useMine;
    host.setPrefs(prefs);
    draw();
  });
  mine.setAttribute("role", "switch");
  mine.setAttribute("aria-checked", now.useMine ? "true" : "false");
  out.append(mine);
  const dom::El author = el("input", "ed-text");
  author.type("text");
  author.value(now.author);
  author.setAttribute("maxlength", "80");
  author.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  author.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  author.onchange([this, author] {
    SavePrefs prefs = host.prefs();
    prefs.author = author.value();
    host.setPrefs(prefs);
  });
  const dom::El label = el("label", "ed-name", t("ed.save.author"));
  label.append(author);
  out.append(label);
  return out;
}

Task<void> PatchesPanel::importFile() {
  const std::shared_ptr<bool> live = alive;
  std::optional<plat::PickedFile> file = host.pick ? co_await host.pick() : co_await plat::pickFile(".fspatch,.json,application/json");
  if (!*live || !file) co_return;
  const std::string id = host.editor->importPatch(file->bytes);
  const patch::PatchStore* store = host.editor->host().store;
  const patch::StoredPatch* kept = store && !id.empty() ? store->byId(id) : nullptr;
  message = kept ? t("ed.pm.imported", {{"title", kept->title.empty() ? id : kept->title}}) : t("ed.pm.importFailed");
  draw();
}

Task<void> PatchesPanel::sendNow(std::string id) {
  if (!host.send || !sending.empty()) co_return;
  const std::shared_ptr<bool> live = alive;
  sending = id;
  draw();
  const patch::PatchSent sent = co_await host.send(id);
  if (!*live) co_return;
  sending.clear();
  message = sent.ok ? t("ed.pm.sent") : sent.unsupported ? t("ed.pm.noServer") : sent.error == "not_derivable" ? t("ed.x26.derive.noSend", {{"name", sent.detail}}) /* 2.6 lane x */ : t("ed.pm.sendFailed");
  draw();
}

}  // namespace fs::ed
