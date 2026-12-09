// SPDX-License-Identifier: AGPL-3.0-only
// 2.5 (lane nm – G2): the maps made in the editor, on the menu (see newmap.h).
#include "ui/newmap.h"

#include <memory>
#include <vector>

#include "core/js.h"
#include "editor/mapshare.h"
#include "editor/session.h"
#include "patch/store.h"
#include "platform/plat.h"
#include "ui/hud_parts.h"
#include "world/newmap.h"

namespace fs {

using dom::El;
using dom::el;

namespace {

/** what the sheet "New map" has chosen so far (kept while its page is drawn anew) */
struct Draft {
  std::string name;
  int size = 2;
  std::string ground = "flat";
  std::string cover = "meadow";
  std::string start = "middle";
};

void reloadWith(const NewMapMenu& m) {
  if (m.reload) m.reload();
  else plat::reload();
}

std::string summary(const NewMapMenu& m, const NewMapSpec& s) {
  return m.t("newMap.sizeKm", {{"n", s.size}}) + " · " + m.t("newMap.ground." + s.ground, {}) + " · " + m.t("newMap.cover." + s.cover, {});
}

/** a row of choices, one of them on */
El choices(const std::string& cls, const std::vector<std::pair<std::string, std::string>>& options, const std::string& on, std::function<void(const std::string&)> pick) {
  El row = el("div", "row newmap-choice " + cls);
  for (const auto& [value, words] : options) {
    El b = el("button", std::string("btn ghost chip") + (value == on ? " on" : ""), words);
    b.type("button");
    b.setAttribute("aria-pressed", value == on ? "true" : "false");
    b.dataset("value", value);
    b.onclick([pick, v = value] { pick(v); });
    row.append(b);
  }
  return row;
}

void drawSheet(NewMapMenu m, std::shared_ptr<Draft> d) {
  El o = el("div", "overlay");
  El p = el("div", "panel newmap-sheet");
  p.append(el("h1", "", m.t("newMap.new", {})));
  p.append(el("p", "note", m.t("newMap.newText", {})));
  const auto again = [m, d] { drawSheet(m, d); };
  // its name
  El nameRow = el("div", "row");
  El name = el("input", "newmap-name");
  name.type("text");
  name.value(d->name);
  name.setAttribute("maxlength", "60");
  name.setAttribute("aria-label", m.t("newMap.name", {}));
  name.oninput([d, name] { d->name = name.value(); });
  nameRow.append(el("label", "", m.t("newMap.name", {})), name);
  p.append(nameRow);
  // its size, ground, cover, start
  std::vector<std::pair<std::string, std::string>> sizes;
  for (const int s : NEW_MAP_SIZES) sizes.emplace_back(std::to_string(s), m.t("newMap.sizeKm", {{"n", s}}));
  p.append(el("h2", "", m.t("newMap.size", {})));
  p.append(choices("newmap-size", sizes, std::to_string(d->size), [d, again](const std::string& v) {
    d->size = static_cast<int>(jsNumber(v));
    again();
  }));
  p.append(el("h2", "", m.t("newMap.ground", {})));
  p.append(choices("newmap-ground", {{"flat", m.t("newMap.ground.flat", {})}, {"hills", m.t("newMap.ground.hills", {})}}, d->ground, [d, again](const std::string& v) {
    d->ground = v;
    again();
  }));
  p.append(el("h2", "", m.t("newMap.cover", {})));
  p.append(choices("newmap-cover", {{"meadow", m.t("newMap.cover.meadow", {})}, {"farmland", m.t("newMap.cover.farmland", {})}, {"grass", m.t("newMap.cover.grass", {})}}, d->cover,
                   [d, again](const std::string& v) {
                     d->cover = v;
                     again();
                   }));
  p.append(el("h2", "", m.t("newMap.start", {})));
  p.append(choices("newmap-start", {{"middle", m.t("newMap.start.middle", {})}, {"edge", m.t("newMap.start.edge", {})}}, d->start, [d, again](const std::string& v) {
    d->start = v;
    again();
  }));
  El msg = el("p", "note newmap-message");
  msg.hidden(true);
  El b = el("div", "buttons");
  El make = el("button", "btn newmap-make", m.t("newMap.make", {}));
  make.onclick([m, d, msg] {
    std::string title = trim(d->name);
    if (title.empty()) title = m.t("newMap.unnamed", {{"n", static_cast<double>(listNewMaps().size() + 1)}});
    const NewMapSpec spec = makeNewMap(title, d->size, d->ground, d->cover, d->start);
    if (!saveNewMap(spec)) {
      msg.textContent(m.t("newMap.full", {}));
      msg.hidden(false);
      return;
    }
    setActiveNewMap(spec.id);
    setEditAfterLoad(true);
    reloadWith(m);
  });
  El back = el("button", "btn ghost", m.t("back", {}));
  back.onclick([m] {
    if (m.back) m.back();
  });
  b.append(make, back);
  p.append(msg, b);
  o.append(p);
  if (m.show) m.show(o);
}

}  // namespace

El newMapSection(NewMapMenu m) {
  El box = el("div", "newmap-section");
  box.append(el("h2", "", m.t("newMap.title", {})));
  El cards = el("div", "cards");
  const auto card = [&](const std::string& cls, const std::string& title, const std::string& desc, std::function<void()> run) {
    El c = el("button", "card " + cls);
    El b = el("b");
    b.textContent(title);
    El s = el("small");
    s.textContent(desc);
    c.append(b, s);
    c.onclick(std::move(run));
    cards.append(c);
  };
  card("newmap-new", m.t("newMap.new", {}), m.t("newMap.newDesc", {}), [m] { showNewMapSheet(m); });
  const std::string active = activeNewMap();
  for (const NewMapSpec& s : listNewMaps()) {
    const std::string id = s.id;
    card("newmap-map", s.name, (id == active ? m.t("newMap.played", {}) + " · " : std::string()) + summary(m, s), [m, id] { showNewMapPage(m, id); });
  }
  card("newmap-file", m.t("newMap.file", {}), m.t("newMap.fileDesc", {}), [m] {
    openNewMapFile(m, [m](const std::string& message) {
      if (message.empty()) return;
      // (it could not be opened: why, and back)
      El o = el("div", "overlay");
      El p = el("div", "panel newmap-failed");
      p.append(el("h1", "", m.t("newMap.file", {})), el("p", "note newmap-message", message));
      El b = el("div", "buttons");
      El back = el("button", "btn", m.t("back", {}));
      back.onclick([m] {
        if (m.back) m.back();
      });
      b.append(back);
      p.append(b);
      o.append(p);
      if (m.show) m.show(o);
    });
  });
  if (!active.empty())
    card("newmap-site", m.t("newMap.site", {}), m.t("newMap.siteDesc", {}), [m] {
      setActiveNewMap("");
      reloadWith(m);
    });
  box.append(cards);
  return box;
}

void showNewMapSheet(NewMapMenu m) {
  auto d = std::make_shared<Draft>();
  d->name = m.t("newMap.unnamed", {{"n", static_cast<double>(listNewMaps().size() + 1)}});
  drawSheet(std::move(m), std::move(d));
}

void showNewMapPage(NewMapMenu m, const std::string& id) {
  const std::optional<NewMapSpec> spec = newMapById(id);
  if (!spec) {
    if (m.back) m.back();
    return;
  }
  const NewMapSpec s = *spec;
  const bool played = activeNewMap() == id;
  El o = el("div", "overlay");
  El p = el("div", "panel newmap-page");
  p.append(el("h1", "", s.name));
  p.append(el("p", "note", (played ? m.t("newMap.played", {}) + " · " : std::string()) + summary(m, s)));
  {
    const patch::PatchStore store;
    int ops = 0;
    for (const patch::StoredPatch& sp : store.list)
      if (sp.region == newMapRegion(id)) ops += sp.ops;
    p.append(el("p", "note newmap-built", m.t("newMap.built", {{"n", ops}})));
  }
  El msg = el("p", "note newmap-message");
  msg.hidden(true);
  El b = el("div", "buttons");
  El play = el("button", "btn newmap-play", m.t("newMap.play", {}));
  play.onclick([m, id, played] {
    if (played) {
      if (m.back) m.back();
      return;
    }
    setActiveNewMap(id);
    reloadWith(m);
  });
  El edit = el("button", "btn ghost newmap-edit", m.t("newMap.edit", {}));
  edit.onclick([m, id] {
    setActiveNewMap(id);
    setEditAfterLoad(true);
    reloadWith(m);
  });
  El save = el("button", "btn ghost newmap-save", m.t("newMap.save", {}));
  save.onclick([m, s, msg] {
    const patch::PatchStore store;
    ed::Session session(newMapRegion(s.id), s.created, "");
    std::shared_ptr<const patch::PatchDoc> work;
    if (session.restore() && !session.empty()) work = session.doc(true, m.game);
    const std::shared_ptr<patch::PatchDoc> doc = ed::newMapShare(s, store, work, m.game);
    const Bytes file = ed::newMapFile(s, *doc);
    const bool json = !file.empty() && file[0] == '{';
    plat::saveFile(ed::newMapFileName(s, *doc), json ? "application/json" : "application/octet-stream", file);
    msg.textContent(m.t("newMap.saved", {{"n", static_cast<double>(doc->ops.size())}}));
    msg.hidden(false);
  });
  El del = el("button", "btn ghost newmap-delete", m.t("newMap.delete", {}));
  del.onclick([m, id, s, played] {
    if (!plat::confirm(m.t("newMap.deleteAsk", {{"name", s.name}}))) return;
    patch::PatchStore store;
    ed::removeNewMapAll(id, store);
    if (played) reloadWith(m);
    else if (m.back) m.back();
  });
  El back = el("button", "btn ghost", m.t("back", {}));
  back.onclick([m] {
    if (m.back) m.back();
  });
  b.append(play, edit, save, del, back);
  p.append(msg, b);
  o.append(p);
  if (m.show) m.show(o);
}

void openNewMapFile(NewMapMenu m, std::function<void(const std::string& message)> done) {
  [](NewMapMenu m, std::function<void(const std::string&)> done) -> Task<void> {
    const std::optional<plat::PickedFile> file = co_await plat::pickFile(".fspatch,.json,.gz");
    if (!file) co_return;
    patch::PatchStore store;
    std::string why;
    const std::string id = ed::importNewMap(file->bytes, store, &why);
    if (id.empty()) {
      if (done) done(m.t(why == "full" ? "newMap.full" : "newMap.notMap", {}));
      co_return;
    }
    setActiveNewMap(id);
    if (done) done("");
    reloadWith(m);
  }(std::move(m), std::move(done)).detach();
}

}  // namespace fs
