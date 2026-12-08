// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/versionpicker.ts @ v1.7.7
#include "ui/versionpicker.h"

#include <algorithm>
#include <memory>

#include "core/js.h"
#include "game/releases.h"
#include "platform/plat.h"

namespace fs {

using dom::El;
using dom::el;

namespace {

std::string root() { return siteRoot(plat::locationBase()); }

/** The first version that could load a region of its own (before it, only the site's Nordhessen map). */
const char* const REGIONS_FROM = "1.7.4";

/** (a version older than 1.7.4 knows no regions: it plays the one map of its website) */
bool noRegions(const std::string& v) { return compareVersions(v, REGIONS_FROM) < 0; }

/**
 * The warning on a button that plays an earlier version: only the game is of
 * that version, the map is today's.  As its tooltip and in its label – and,
 * on a touch screen (no tooltip there), as a note under it at the first tap;
 * the second tap goes.  `version()`: the version it plays now (a choice).
 * Returns what describes the button anew (the original's 'fs-describe' event).
 */
std::function<void()> warnOnPlay(El b, std::function<std::string()> version, std::string latest, VersionT t, std::function<void()> go) {
  std::string label = b.textContent();
  if (startsWith(label, "▶")) label = trim(label.substr(std::string("▶").size()));
  struct Note {
    El note;
    std::string shownFor;
  };
  auto n = std::make_shared<Note>();
  const auto text = [t, version]() { return t("version.playNote", {{"v", version()}}) + (noRegions(version()) ? " " + t("version.noRegions", {}) : ""); };
  const std::function<void()> describe = [b, version, latest, label, n, text]() {
    if (version() == latest) {
      // (the newest: its map is its own)
      b.removeAttribute("title");
      b.removeAttribute("aria-label");
    } else {
      b.title(text());
      b.setAttribute("aria-label", label + ". " + text());
    }
    if (n->note && n->shownFor != version()) {
      n->note.remove();
      n->shownFor.clear();
    }
  };
  describe();
  b.onclick([b, version, latest, n, text, go] {
    const bool touch = plat::matchMedia("(hover: none)");
    if (touch && version() != latest && n->shownFor != version()) {
      n->shownFor = version();
      if (!n->note) n->note = el("p", "note");
      n->note.textContent("ⓘ " + text());
      // (in the settings the button sits in a row with the choice: the note goes under the row)
      const El parent = b.parentElement();
      (parent && parent.hasClass("row") ? parent : b).after(n->note);
      return;
    }
    go();
  });
  return describe;
}

Task<void> showButton(El b, std::string version, VersionT t) {
  // (a promise's .then: always later – the button is in its card by then, also when the list is known already)
  co_await plat::sleep(0);
  const std::optional<VersionList> list = co_await siteVersions(root());
  // (one built for a map of another form – the development versions before 0.8.0 – is listed: said so in place of the button)
  if (list) {
    for (const HostedVersion& e : list->versions)
      if (e.version == version && !e.map && !e.ownMap) {
        b.replaceWith(el("p", "note", t("version.oldMap", {})));
        co_return;
      }
  }
  if (!list || !playable(*list, version)) co_return;
  b.hidden(false);
  const VersionList l = *list;
  warnOnPlay(b, [version] { return version; }, l.latest, t, [version, l] { openVersion(version, l); });
}

Task<void> fillSettings(El sel, El go, El row, El note, VersionT t, std::function<std::string(const std::string& iso)> formatTime) {
  const std::optional<VersionList> list = co_await siteVersions(root());
  if (!list) {
    note.textContent(t("version.running", {{"v", VERSION}}) + " " + t("version.none", {}));
    co_return;
  }
  const auto add = [&sel](const std::string& value, const std::string& text, bool ok) {
    El op = el("option", "", text);
    op.value(value);
    op.disabled(!ok);
    sel.append(op);
  };
  add(list->latest, t("version.latest", {{"v", list->latest}}), true);
  for (const HostedVersion& v : list->versions) {
    // (an archived version is played from the archive – the original's from its site: nothing to warn about but its map)
    const bool here = v.hosted || list->archive.has_value() || v.ownMap;
    const std::string why = !v.map && !v.ownMap ? " – " + t("version.oldMap", {}) : !here ? " – " + t("version.notHosted", {}) : "";
    add(v.version, v.version + (v.at ? " (" + formatTime(*v.at) + ")" : "") + why, here && (v.map || v.ownMap));
  }
  sel.value(VERSION);
  if (sel.value() != VERSION) sel.value(list->latest);
  const VersionList l = *list;
  const std::function<void()> describe = warnOnPlay(go, [sel] { return sel.value(); }, l.latest, t, [sel, l] { openVersion(sel.value(), l); });
  const auto refresh = [go, sel, describe] {
    go.disabled(sel.value() == VERSION);
    // (the warning, for the version chosen)
    describe();
  };
  sel.onchange(refresh);
  refresh();
  row.hidden(false);
  std::string text = t("version.running", {{"v", VERSION}}) + " " + t("version.note", {});
  // (the port's: the versions before 2.0.0 are the original game, on its own site)
  if (std::any_of(l.versions.begin(), l.versions.end(), [](const HostedVersion& v) { return !v.site.empty(); })) text += " " + t("version.original", {});
  note.textContent(text);
}

}  // namespace

void openVersion(const std::string& version, const VersionList& list) {
  const std::string href = hrefOf(list, root(), version);
  // (an earlier version of this site would reset what it does not know: the settings are put back on return – game/versions.h;
  //  the original's site keeps settings of its own)
  if (version != list.latest && startsWith(href, root())) keepForReturn(plat::locationBase());
  plat::assign(href);
}

El playVersionButton(const std::string& version, VersionT t) {
  if (version == VERSION) return El();
  El b = el("button", "btn ghost chip", "▶ " + t("version.play", {{"v", version}}));
  b.hidden(true);
  showButton(b, version, t).detach();
  return b;
}

El versionSettings(VersionT t, std::function<std::string(const std::string& iso)> formatTime) {
  const El box = el("div");
  box.append(el("h2", "", t("version.title", {})));
  const El row = el("div", "row");
  const El sel = el("select");
  const El go = el("button", "btn ghost chip", t("version.open", {}));
  go.disabled(true);
  row.append(sel, go);
  const El note = el("p", "note", t("version.running", {{"v", VERSION}}));
  box.append(row, note);
  row.hidden(true);
  fillSettings(sel, go, row, note, t, std::move(formatTime)).detach();
  return box;
}

}  // namespace fs
