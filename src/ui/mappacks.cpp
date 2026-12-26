// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/mappacks.ts @ v1.7.7
#include "ui/mappacks.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "game/netstats.h"
#include "platform/plat.h"
#include "ui/hud_parts.h"
#include "spatial/mappack.h"

namespace fs {

using dom::El;
using dom::el;

namespace {

using T = std::function<std::string(const std::string& key, const TrParams& vars)>;

/** what the part is made of, kept while it is shown */
struct Box {
  Settings* s = nullptr;
  T t;
  std::string locale;
  El row, sel, remove, status, reloadRow, load, cancel, progress;
  /** the map read now (the page was loaded with it) */
  std::string inUse;
  std::shared_ptr<bool> abort;
  std::string size(double n) const { return formatBytes(n, locale); }
};

Task<void> draw(std::shared_ptr<Box> b) {
  const std::vector<PackInfo> packs = co_await listMapPacks();
  Settings& s = *b->s;
  // (no map stored here: the picker would only repeat the region's – hide the choice itself,
  //  keep the way to load one from files; it comes back the moment there is a map)
  b->row.hidden(packs.empty() && s.mapPack.empty());
  b->status.hidden(packs.empty() && s.mapPack.empty());
  b->sel.replaceChildren();
  El op = el("option", "", b->t("mapPack.site", {}));
  op.value("");
  b->sel.append(op);
  for (const PackInfo& p : packs) {
    El o = el("option", "", (p.map ? *p.map : p.name) + " · " + b->size(p.size));
    o.value(p.id);
    b->sel.append(o);
  }
  const PackInfo* chosen = nullptr;
  for (const PackInfo& p : packs)
    if (p.id == s.mapPack) chosen = &p;
  if (!chosen) s.mapPack = "";
  b->sel.value(s.mapPack);
  b->remove.hidden(!chosen);
  const std::optional<plat::StorageRoom> room = co_await storageEstimate();
  std::vector<std::string> parts;
  if (chosen) parts.push_back(b->t("mapPack.info", {{"name", chosen->name}, {"files", chosen->files}, {"size", b->size(chosen->size)}}));
  if (room) parts.push_back(b->t("mapPack.room", {{"used", b->size(room->usage)}, {"quota", b->size(room->quota)}}));
  b->status.textContent(join(parts, " · "));
  b->reloadRow.hidden(s.mapPack == b->inUse);
}

Task<void> removeChosen(std::shared_ptr<Box> b) {
  const std::string id = b->sel.value();
  if (id.empty() || !plat::confirm(b->t("mapPack.removeAsk", {}))) co_return;
  b->remove.disabled(true);
  co_await removeMapPack(id);
  b->remove.disabled(false);
  if (b->s->mapPack == id) {
    b->s->mapPack = "";
    saveSettings(*b->s);
  }
  co_await draw(b);
}

Task<void> loadFiles(std::shared_ptr<Box> b) {
  // (only their addresses and sizes come over: the bytes are read piece by piece as they are stored)
  std::vector<plat::ChosenFile> files = co_await plat::pickFiles("", false, 0, "");
  if (files.empty()) co_return;
  b->abort = std::make_shared<bool>(false);
  b->load.disabled(true);
  b->cancel.hidden(false);
  b->progress.hidden(false);
  b->progress.textContent(b->t("mapPack.storing", {{"pct", 0}}));
  auto shown = std::make_shared<double>(0);
  std::string message;
  try {
    const PackInfo info = co_await importMapPack(
        std::move(files),
        [b, shown](double read, double total) {
          const double pct = std::floor((100 * read) / std::max(1.0, total));
          if (pct != *shown) {
            *shown = pct;
            b->progress.textContent(b->t("mapPack.storing", {{"pct", pct}}));
          }
        },
        b->abort);
    b->s->mapPack = info.id;
    saveSettings(*b->s);
    message = b->t("mapPack.stored", {{"files", info.files}, {"size", b->size(info.size)}});
  } catch (const MapPackError& e) {
    message = b->t(e.key, {{"detail", std::string(e.what()) != e.key ? std::string(e.what()) : std::string()}});
  } catch (const std::exception& e) {
    message = b->t("mapPack.err.other", {{"detail", std::string(e.what())}});
  }
  b->progress.textContent(message);
  b->abort = nullptr;
  b->load.disabled(false);
  b->cancel.hidden(true);
  co_await draw(b);
}

}  // namespace

El mapPackSettings(Settings& s, T t, const std::string& locale) {
  auto b = std::make_shared<Box>();
  b->s = &s;
  b->t = std::move(t);
  b->locale = locale;
  const El box = el("div");
  box.append(el("h2", "", b->t("mapPack.title", {})));
  b->row = el("div", "row");
  b->sel = el("select");
  b->sel.style("maxWidth", "100%");
  b->remove = el("button", "btn ghost chip", b->t("mapPack.remove", {}));
  b->row.append(b->sel, b->remove);
  b->status = el("p", "note");
  b->reloadRow = el("div", "row");
  const El reload = el("button", "btn chip", b->t("mapPack.reload", {}));
  reload.onclick([] { plat::reload(); });
  b->reloadRow.append(reload);
  b->reloadRow.hidden(true);
  // loading a map from files
  const El loadRow = el("div", "row");
  b->load = el("button", "btn ghost chip", b->t("mapPack.load", {}));
  b->load.onclick([b] { loadFiles(b).detach(); });
  b->cancel = el("button", "btn ghost chip", b->t("mapPack.cancel", {}));
  b->cancel.hidden(true);
  loadRow.append(b->load, b->cancel);
  b->progress = el("p", "note");
  b->progress.hidden(true);
  const El help = el("p", "note");
  std::string shown = MAP_RELEASES_URL;
  if (startsWith(shown, "https://")) shown = shown.substr(8);
  const El a = el("a", "", shown);
  a.href(MAP_RELEASES_URL);
  a.setAttribute("target", "_blank");
  a.setAttribute("rel", "noopener");
  help.append(b->t("mapPack.help", {}));
  help.append(" ");
  help.append(a);
  const El exportHint = el("p", "note", b->t("mapPack.exportHint", {}));
  box.append(b->row, b->status, b->reloadRow, loadRow, b->progress, help, exportHint);

  if (std::shared_ptr<MapPack> p = activeMapPack()) b->inUse = p->info.id;

  b->sel.onchange([b] {
    b->s->mapPack = b->sel.value();
    saveSettings(*b->s);
    draw(b).detach();
  });
  b->remove.onclick([b] { removeChosen(b).detach(); });
  b->cancel.onclick([b] {
    if (b->abort) *b->abort = true;
  });
  draw(b).detach();
  return box;
}

}  // namespace fs
