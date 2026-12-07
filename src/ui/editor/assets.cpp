// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/assets.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/tools/building.h"
#include "editor/tools/object.h"
#include "patch/assets.h"
#include "ui/editor/icons.h"

namespace fs::ed {

using dom::el;

namespace {

std::string sizeText(double bytes) {
  if (bytes >= 1 << 20) return jsNumberText(std::round(bytes / (1 << 20) * 10) / 10) + " MB";
  return jsNumberText(std::max(1.0, std::round(bytes / 1024))) + " kB";
}

/** a text input that keeps the keys and fingers to itself (the editor's keys and the picture do not get them) */
dom::El textInput(const std::string& value, const std::string& placeholder, std::function<void(const std::string&)> changed) {
  const dom::El input = el("input", "ed-text");
  input.type("text");
  input.setAttribute("maxlength", "200");
  input.value(value);
  input.placeholder(placeholder);
  input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  input.on("input", [input, changed] { changed(input.value()); });
  return input;
}

/** the objects among things */
std::vector<Thing> objectsOf(const std::vector<Thing>& things) {
  std::vector<Thing> out;
  for (const Thing& t : things)
    if (t.kind == "object" && t.editable()) out.push_back(t);
  return out;
}

}  // namespace

AssetsUi::AssetsUi(AssetsHost h) : host(std::move(h)) {}

void AssetsUi::cancel() {
  tool.clear();
  placing.clear();
}

std::string AssetsUi::licenceLabel(const patch::Licence& l) const {
  if (l.spdx.empty()) return t("ed.asset.lic.none");
  if (l.spdx == "LicenseRef-not-free") return t("ed.asset.lic.notfree");
  std::string s = l.own ? t("ed.asset.lic.ownShort", {{"spdx", l.spdx}}) : l.spdx;
  if (!l.author.empty()) s += " · " + l.author;
  return s;
}

// --- the panel ---

void AssetsUi::tabs(const dom::El& into) {
  const dom::El row = el("div", "ed-choices ed-asset-tabs");
  for (const char* k : {"mine", "patch", "polyhaven"}) {
    const std::string key = k;
    const dom::El b = iconButton(std::string("ed-choice") + (tab == key ? " on" : ""), key == "mine" ? "import" : key == "patch" ? "patches" : "asset", t("ed.asset.tab." + key), "", [this, key] {
      tab = key;
      again();
    });
    b.dataset("act", "tab-" + key);
    row.append(b);
  }
  into.append(row);
}

void AssetsUi::panel(const dom::El& into) {
  into.append(el("h3", "", t("ed.asset.title")));
  // (what a card's button does now)
  if (!mode.empty()) {
    const dom::El row = el("div", "ed-row ed-asset-mode");
    row.append(el("p", "ed-muted", t("ed.asset.mode." + mode)));
    const dom::El off = iconButton("ed-step", "close", "", t("ed.cancel"), [this] {
      mode.clear();
      again();
    });
    off.dataset("act", "modeOff");
    row.append(off);
    into.append(row);
  }
  tabs(into);
  if (tab == "patch") patchPanel(into);
  else if (tab == "polyhaven") polyPanel(into);
  else minePanel(into);
}

void AssetsUi::licenceRows(const dom::El& into, patch::Licence& l, const std::function<void()>& changed) {
  // the kinds, as big buttons; "own work" is CC0 by its author
  const dom::El kinds = el("div", "ed-choices ed-asset-lic");
  struct Choice {
    const char* key;
    const char* spdx;
    bool own;
  };
  static const Choice CHOICES[] = {{"cc0", "CC0-1.0", false}, {"ccby", "CC-BY-4.0", false}, {"ccbysa", "CC-BY-SA-4.0", false}, {"own", "CC0-1.0", true}, {"notfree", "LicenseRef-not-free", false}};
  for (const Choice& c : CHOICES) {
    const bool on = !l.spdx.empty() && l.spdx == c.spdx && l.own == c.own;
    const dom::El b = iconButton(std::string("ed-choice") + (on ? " on" : ""), "", t(std::string("ed.asset.lic.") + c.key), "", [&l, c, changed] {
      l.spdx = c.spdx;
      l.own = c.own;
      changed();
    });
    b.dataset("act", std::string("lic-") + c.key);
    kinds.append(b);
  }
  into.append(kinds);
  const dom::El author = el("div", "ed-row");
  author.dataset("key", "author");
  author.append(el("label", "", t("ed.asset.author")), textInput(l.author, t("ed.asset.authorHint"), [&l](const std::string& v) { l.author = v; }));
  into.append(author);
  if (!l.own) {
    const dom::El source = el("div", "ed-row");
    source.dataset("key", "source");
    source.append(el("label", "", t("ed.asset.source")), textInput(l.source, "https://…", [&l](const std::string& v) { l.source = v; }));
    into.append(source);
  }
  const std::string problem = patch::licenceProblem(l);
  into.append(el("p", problem.empty() ? "ed-muted" : "ed-warn", t(problem.empty() ? "ed.asset.lic.ok" : problem)));
}

void AssetsUi::sheet(const dom::El& into) {
  Imported& im = *pending;
  const dom::El box = el("div", "ed-card ed-asset-sheet");
  box.append(el("div", "ed-card-title", t(im.meta.kind == "texture" ? "ed.asset.sheet.texture" : "ed.asset.sheet.model")));
  if (!im.ok() && im.bytes.empty()) {
    // (it cannot be imported at all: why, and away with it)
    box.append(el("p", "ed-warn", t(im.why)));
    for (const std::string& n : im.notes) box.append(el("p", "ed-muted", n));
    const dom::El ok = iconButton("ed-wide", "close", t("ed.asset.dismiss"), "", [this] {
      pending.reset();
      again();
    });
    ok.dataset("act", "dismiss");
    box.append(ok);
    into.append(box);
    return;
  }
  const dom::El name = el("div", "ed-row");
  name.dataset("key", "name");
  name.append(el("label", "", t("ed.asset.name")), textInput(im.meta.name, "", [this](const std::string& v) {
    if (pending) pending->meta.name = v.substr(0, 80);
  }));
  box.append(name);
  // what it is
  if (im.meta.kind == "model") {
    const auto& b = im.meta.box;
    box.append(el("p", "ed-muted",
                  t("ed.asset.modelInfo", {{"tris", static_cast<double>(im.meta.triangles)},
                                           {"size", jsNumberText(std::round((b[3] - b[0]) * 100) / 100) + " × " + jsNumberText(std::round((b[5] - b[2]) * 100) / 100) + " × " + jsNumberText(std::round((b[4] - b[1]) * 100) / 100) + " m"},
                                           {"bytes", sizeText(static_cast<double>(im.bytes.size()))}})));
  } else {
    box.append(el("p", "ed-muted", t("ed.asset.textureInfo", {{"w", static_cast<double>(im.meta.w)}, {"h", static_cast<double>(im.meta.h)}, {"bytes", sizeText(static_cast<double>(im.bytes.size()))}})));
    const dom::El tile = el("div", "ed-row");
    tile.dataset("key", "tile");
    const dom::El ctl = el("div", "ed-ctl");
    const auto by = [this](double f) {
      if (pending) pending->meta.tile = std::clamp(std::round(pending->meta.tile * f * 100) / 100, 0.25, 50.0);
      again();
    };
    ctl.append(iconButton("ed-step", "", "−", t("ed.asset.tileLess"), [by] { by(1 / 1.25); }), el("output", "", jsNumberText(im.meta.tile) + " m"), iconButton("ed-step", "", "+", t("ed.asset.tileMore"), [by] { by(1.25); }));
    tile.append(el("label", "", t("ed.asset.tile")), ctl);
    box.append(tile);
  }
  for (const std::string& n : im.notes)
    if (n == "smaller" || n == "large" || n == "small" || n == "animations" || n == "skins") box.append(el("p", "ed-muted", t("ed.asset.note." + n)));
  if (!im.ok()) box.append(el("p", "ed-warn", t(im.why)));
  box.append(el("h4", "", t("ed.asset.licence")));
  licenceRows(box, im.meta.licence, [this] { again(); });
  const dom::El row = el("div", "ed-row");
  const dom::El keep = iconButton("ed-wide", "tickOn", t("ed.asset.keep"), "", [this] {
    keepPending();
    again();
  });
  keep.dataset("act", "keep");
  keep.disabled(!im.ok() || im.meta.licence.spdx.empty());
  const dom::El no = iconButton("ed-step", "close", "", t("ed.cancel"), [this] {
    pending.reset();
    again();
  });
  no.dataset("act", "importCancel");
  row.append(keep, no);
  box.append(row);
  into.append(box);
}

dom::El AssetsUi::card(const patch::AssetMeta& m) {
  Editor& ed = *host.editor;
  const dom::El c = el("div", "ed-card ed-asset-card");
  c.dataset("asset", m.id);
  const dom::El head = el("div", "ed-row ed-asset-head");
  const dom::El img = el("img", "ed-asset-thumb");
  if (!m.thumb.empty()) img.src(m.thumb);
  img.setAttribute("alt", "");
  const dom::El words = el("div", "ed-asset-words");
  words.append(el("div", "ed-card-title", m.name), el("div", "ed-muted", t(m.kind == "model" ? "ed.asset.kind.model" : "ed.asset.kind.texture") + " · " + licenceLabel(m.licence)));
  const std::string problem = patch::licenceProblem(m.licence);
  if (!problem.empty()) words.append(el("div", "ed-warn", t(problem == "ed.asset.why.notfree" ? "ed.asset.staysHere" : problem)));
  head.append(img, words);
  c.append(head);
  const dom::El acts = el("div", "ed-choices");
  const std::string id = m.id;
  // what can be done with it now
  if (m.kind == "model") {
    const bool replace = mode == "model";
    const dom::El put = iconButton("ed-choice", replace ? "swap" : "kindModel", t(replace ? "ed.asset.useModel" : "ed.asset.place"), "", [this, id] { use(id); });
    put.dataset("act", replace ? "useModel" : "place");
    acts.append(put);
    if (!replace && !objectsOf(ed.all()).empty()) {
      const dom::El rep = iconButton("ed-choice", "swap", t("ed.asset.useModel"), "", [this, id] {
        mode = "model";
        use(id);
      });
      rep.dataset("act", "useModel");
      acts.append(rep);
    }
  } else {
    const bool building = ed.selected && ed.selected->kind == "building";
    for (const char* where : {"walls", "roof"}) {
      const std::string w = where;
      const dom::El b = iconButton("ed-choice", "kindBuilding", t("ed.asset.on." + w), "", [this, id, w] {
        mode = w;
        use(id);
      });
      b.dataset("act", "on-" + w);
      b.disabled(!building);
      acts.append(b);
    }
  }
  const dom::El lic = iconButton("ed-step", "edit", "", t("ed.asset.changeLicence"), [this, id] {
    relicence = relicence == id ? "" : id;
    again();
  });
  lic.dataset("act", "licence");
  const dom::El del = iconButton("ed-step ed-danger", "delete", "", t("ed.asset.delete"), [this, id] {
    patch::Assets::get().forget(id);
    again();
  });
  del.dataset("act", "delete");
  acts.append(lic, del);
  c.append(acts);
  if (relicence == id) {
    // the licence changed afterwards: on a copy, kept with "Keep"
    static patch::Licence draft;
    static std::string draftOf;
    if (draftOf != id) {
      draft = m.licence;
      draftOf = id;
    }
    licenceRows(c, draft, [this] { again(); });
    const dom::El save = iconButton("ed-wide", "tickOn", t("ed.asset.saveLicence"), "", [this, id] {
      patch::Assets::get().change(id, [](patch::AssetMeta& a) { a.licence = draft; });
      relicence.clear();
      draftOf.clear();
      again();
    });
    save.dataset("act", "saveLicence");
    c.append(save);
  }
  return c;
}

void AssetsUi::minePanel(const dom::El& into) {
  if (pending) {
    sheet(into);
    return;
  }
  const dom::El imp = iconButton("ed-wide", "import", t(busy ? "ed.asset.reading" : "ed.asset.import"), "", [this] { importFile().detach(); });
  imp.dataset("act", "import");
  imp.disabled(busy);
  into.append(imp);
  into.append(el("p", "ed-muted", t(phone() ? "ed.asset.limitsPhone" : "ed.asset.limitsDesktop")));
  const std::vector<patch::AssetMeta> mine = patch::Assets::get().mine();
  if (mine.empty()) into.append(el("p", "ed-muted", t("ed.asset.none")));
  const dom::El list = el("div", "ed-cards");
  for (const patch::AssetMeta& m : mine) list.append(card(m));
  into.append(list);
  // (lane F's stamps: kept on the device beside the assets)
  const dom::El st = iconButton("ed-wide", "stamp", t("ed.asset.stamps"), "", [this] {
    if (host.openPanel) host.openPanel("stamps");
  });
  st.dataset("act", "stamps");
  into.append(st);
}

void AssetsUi::patchPanel(const dom::El& into) {
  Editor& ed = *host.editor;
  const std::vector<std::string> used = sessionAssets(ed);
  if (used.empty()) {
    into.append(el("p", "ed-muted", t("ed.asset.patch.none")));
    return;
  }
  // as the file will carry them
  std::shared_ptr<patch::PatchDoc> doc = ed.session.doc(true, "");
  const size_t bytes = patch::assetBytes(*doc);
  const dom::El list = el("div", "ed-cards");
  for (const std::string& id : used) {
    const patch::AssetMeta* m = patch::Assets::get().meta(id);
    const dom::El row = el("div", "ed-card");
    row.dataset("asset", id);
    if (!m) {
      row.append(el("div", "ed-card-title", id), el("p", "ed-warn", t("ed.asset.missing")));
      list.append(row);
      continue;
    }
    const std::string problem = patch::licenceProblem(m->licence);
    row.append(el("div", "ed-card-title", m->name), el("p", "ed-muted", licenceLabel(m->licence) + " · " + sizeText(static_cast<double>(m->bytes))));
    row.append(el("p", problem.empty() ? "ed-muted" : "ed-warn", t(problem.empty() ? "ed.asset.goesWith" : problem == "ed.asset.why.notfree" ? "ed.asset.staysHere" : problem)));
    list.append(row);
  }
  into.append(list);
  const char* key = bytes >= patch::PATCH_BYTES_MAX ? "ed.asset.patch.tooBig" : bytes >= patch::PATCH_BYTES_WARN ? "ed.asset.patch.big" : "ed.asset.patch.size";
  into.append(el("p", bytes >= patch::PATCH_BYTES_WARN ? "ed-warn" : "ed-muted", t(key, {{"size", sizeText(static_cast<double>(bytes))}})));
}

void AssetsUi::polyPanel(const dom::El& into) {
  // "Powered by Poly Haven" with their page, as their API's terms ask; the link to their library works without the API
  const dom::El credit = el("p", "ed-muted ed-ph-credit", t("ed.ph.powered"));
  into.append(credit);
  const dom::El kinds = el("div", "ed-choices");
  for (const char* k : {"models", "textures"}) {
    const std::string key = k;
    const dom::El b = iconButton(std::string("ed-choice") + (polyType == key ? " on" : ""), key == "models" ? "kindModel" : "kindBuilding", t("ed.ph." + key), "", [this, key] {
      polyType = key;
      hits.clear();
      status.clear();
      again();
    });
    b.dataset("act", "ph-" + key);
    kinds.append(b);
  }
  into.append(kinds);
  const dom::El row = el("div", "ed-row ed-ph-search");
  row.append(textInput(query, t("ed.ph.search"), [this](const std::string& v) { query = v; }));
  const dom::El go = iconButton("ed-step", "goto", "", t("ed.ph.find"), [this] { search().detach(); });
  go.dataset("act", "ph-find");
  row.append(go);
  into.append(row);
  // words to tap (no keyboard needed)
  const dom::El words = el("div", "ed-choices ed-ph-words");
  for (const char* w : polyType == "models" ? std::vector<const char*>{"bench", "bin", "barrel", "fence", "planter", "bollard", "crate", "street"} : std::vector<const char*>{"brick", "plaster", "concrete", "wood", "stone", "roof", "tiles", "metal"}) {
    const std::string word = w;
    const dom::El b = iconButton("ed-choice ed-small", "", word, "", [this, word] {
      query = word;
      search().detach();
    });
    b.dataset("act", "ph-word");
    words.append(b);
  }
  into.append(words);
  if (!status.empty()) into.append(el("p", "ed-muted", status));
  if (pending) sheet(into);
  const dom::El grid = el("div", "ed-asset-grid");
  for (const PolyHit& h : hits) {
    const std::string slug = h.slug;
    const dom::El b = el("button", "ed-btn ed-asset-hit");
    b.type("button");
    b.dataset("act", "ph-import");
    b.dataset("slug", slug);
    const dom::El img = el("img", "ed-asset-thumb");
    img.src(h.thumb);
    img.setAttribute("alt", "");
    img.setAttribute("loading", "lazy");
    b.append(img, el("span", "", h.name));
    b.disabled(busy);
    b.onclick([this, slug] { importPoly(slug).detach(); });
    grid.append(b);
  }
  into.append(grid);
  // always: their site, and a file downloaded there imported as any file
  const dom::El link = iconButton("ed-wide", "goto", t("ed.ph.open"), "", [this] {
    if (host.openLink) host.openLink(polyLibrary(polyType));
  });
  link.dataset("act", "ph-open");
  into.append(link);
  into.append(el("p", "ed-muted", t("ed.ph.orFile")));
}

// --- what is done ---

Task<void> AssetsUi::importFile() {
  const std::weak_ptr<bool> alive = alive_;
  busy = true;
  again();
  std::optional<plat::PickedFile> f = co_await plat::pickFile(IMPORT_ACCEPT);
  if (alive.expired()) co_return;
  busy = false;
  if (!f) {
    again();
    co_return;
  }
  co_await readFile(f->name, std::move(f->bytes));
}

Task<void> AssetsUi::readFile(std::string name, Bytes bytes) {
  const std::weak_ptr<bool> alive = alive_;
  busy = true;
  again();
  Imported im = co_await readImport(name, std::move(bytes), phone());
  if (alive.expired()) co_return;
  busy = false;
  tab = "mine";
  pending = std::move(im);
  again();
}

std::string AssetsUi::keepPending() {
  if (!pending || !pending->ok() || pending->meta.licence.spdx.empty()) return "";
  std::string why;
  const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(pending->meta, pending->bytes, phone(), &why);
  if (!kept) {
    pending->why = why;
    return "";
  }
  lastKept = kept->id;
  pending.reset();
  if (host.say) host.say(t("ed.asset.kept", {{"name", kept->name}}));
  makeThumb(kept->id).detach();
  return kept->id;
}

Task<void> AssetsUi::makeThumb(std::string id) {
  const std::weak_ptr<bool> alive = alive_;
  const patch::AssetMeta* m = patch::Assets::get().meta(id);
  std::shared_ptr<const Bytes> b = patch::Assets::get().bytes(id);
  if (!m || !b) co_return;
  const std::string thumb = co_await thumbnail(*m, *b);
  patch::Assets::get().change(id, [&](patch::AssetMeta& a) { a.thumb = thumb; });
  if (!alive.expired()) again();
}

Task<void> AssetsUi::search() {
  const std::weak_ptr<bool> alive = alive_;
  if (query.empty()) co_return;
  busy = true;
  status = t("ed.ph.searching");
  again();
  std::string why;
  std::vector<PolyHit> found = co_await polySearch(query, polyType, phone() ? 12 : 24, &why);
  if (alive.expired()) co_return;
  busy = false;
  hits = std::move(found);
  status = hits.empty() ? t(why.empty() ? "ed.ph.none" : why) : "";
  again();
}

Task<void> AssetsUi::importPoly(std::string slug) {
  const std::weak_ptr<bool> alive = alive_;
  busy = true;
  status = t("ed.ph.downloading", {{"name", polyName(slug)}});
  again();
  Imported im = co_await polyImport(slug, polyType, phone(), [this, alive, slug](double got, double total) {
    if (alive.expired()) return;
    status = t("ed.ph.downloading", {{"name", polyName(slug)}}) + (total > 0 ? " " + jsNumberText(std::round(std::min(1.0, got / total) * 100)) + " %" : "");
  });
  if (alive.expired()) co_return;
  busy = false;
  status.clear();
  pending = std::move(im);
  again();
}

bool AssetsUi::use(const std::string& id) {
  Editor& ed = *host.editor;
  const patch::AssetMeta* m = patch::Assets::get().meta(id);
  if (!m) return false;
  bool done = false;
  if (m->kind == "texture") {
    if (mode != "walls" && mode != "roof") return false;
    done = setBuildingPicture(ed, mode == "roof", id);
  } else if (mode == "model") {
    done = setModel(ed, objectsOf(ed.all()), id);
  } else {
    // put down where one taps next: the panel shuts, the picture is free
    tool = "place";
    placing = id;
    if (host.openPanel) host.openPanel("");
    again();
    return true;
  }
  if (done) {
    mode.clear();
    if (host.openPanel) host.openPanel("");
  }
  again();
  return done;
}

bool AssetsUi::tapped(double x, double, double z) {
  if (tool != "place" || placing.empty()) return false;
  const bool ok = placeModel(*host.editor, placing, x, z, placeTurn * M_PI / 180, placeSize);
  tool.clear();
  if (host.say && !ok) host.say(t("ed.asset.notPlaced"));
  again();
  return true;
}

void AssetsUi::toolBar(const dom::El& into) {
  if (tool != "place") return;
  const patch::AssetMeta* m = patch::Assets::get().meta(placing);
  const dom::El bar = el("div", "ed-row ed-toolbar ed-asset-tool");
  bar.append(el("span", "", t("ed.asset.tapToPlace", {{"name", m ? m->name : placing}})));
  const dom::El turn = iconButton("ed-step", "rotate", "", t("ed.asset.turn"), [this] {
    placeTurn = std::fmod(placeTurn + 45, 360);
    again();
  });
  turn.dataset("act", "placeTurn");
  const dom::El no = iconButton("ed-step", "close", "", t("ed.cancel"), [this] {
    cancel();
    again();
  });
  no.dataset("act", "placeCancel");
  bar.append(turn, no);
  into.append(bar);
}

void AssetsUi::extra(const dom::El& into, const Thing& thing) {
  Editor& ed = *host.editor;
  if (!thing.editable()) return;
  if (thing.kind == "object") {
    const std::string a = thing.record.at("a").asStr();
    const bool isModel = thing.record.at("k").asStr() == "model";
    const dom::El box = el("div", "ed-box ed-asset-extra");
    if (!a.empty() || isModel) {
      const patch::AssetMeta* m = patch::Assets::get().meta(a);
      box.append(el("p", "ed-muted", t("ed.asset.thisModel", {{"name", m ? m->name : a}}) + (m ? " · " + licenceLabel(m->licence) : "")));
      if (m && !m->licence.source.empty() && m->licence.source.rfind("http", 0) == 0) {
        const std::string url = m->licence.source;
        const dom::El src = iconButton("ed-choice ed-small", "goto", t("ed.asset.sourcePage"), "", [this, url] {
          if (host.openLink) host.openLink(url);
        });
        src.dataset("act", "sourcePage");
        box.append(src);
      }
      const double s = thing.record.at("s").isNumber() ? thing.record.at("s").number : 1;
      const dom::El row = el("div", "ed-row");
      row.dataset("key", "s");
      const dom::El ctl = el("div", "ed-ctl");
      const auto by = [this, thing, s](double f) { setModelSize(*host.editor, {thing}, s * f); };
      const dom::El less = iconButton("ed-step", "", "−", t("ed.asset.smaller"), [by] { by(1 / 1.1); });
      less.dataset("act", "smaller");
      const dom::El more = iconButton("ed-step", "", "+", t("ed.asset.larger"), [by] { by(1.1); });
      more.dataset("act", "larger");
      ctl.append(less, el("output", "", jsNumberText(std::round(s * 100)) + " %"), more);
      row.append(el("label", "", t("ed.asset.size")), ctl);
      box.append(row);
    }
    const dom::El acts = el("div", "ed-choices");
    const dom::El other = iconButton("ed-choice", "swap", t(a.empty() && !isModel ? "ed.asset.replaceModel" : "ed.asset.otherModel"), "", [this] {
      mode = "model";
      tab = "mine";
      if (host.openPanel) host.openPanel("assets");
    });
    other.dataset("act", "otherModel");
    acts.append(other);
    if (!a.empty() && !isModel) {
      const dom::El own = iconButton("ed-choice", "back", t("ed.asset.ownShape"), "", [this, thing] { setModel(*host.editor, {thing}, ""); });
      own.dataset("act", "ownShape");
      acts.append(own);
    }
    box.append(acts);
    into.append(box);
    return;
  }
  if (thing.kind == "building") {
    const std::optional<BuildingSpec> spec = buildingNow(ed);
    if (!spec) return;
    const dom::El box = el("div", "ed-box ed-asset-extra");
    box.append(el("h4", "", t("ed.asset.pictures")));
    for (const char* where : {"walls", "roof"}) {
      const std::string w = where;
      const std::string& now = w == "roof" ? spec->rt : spec->wt;
      const patch::AssetMeta* m = now.empty() ? nullptr : patch::Assets::get().meta(now);
      const dom::El row = el("div", "ed-row");
      row.dataset("key", w == "roof" ? "rt" : "wt");
      row.append(el("label", "", t("ed.asset.on." + w)));
      const dom::El set = el("div", "ed-choices");
      const dom::El pick = iconButton("ed-choice", "kindBuilding", now.empty() ? t("ed.asset.choose") : (m ? m->name : now), "", [this, w] {
        mode = w;
        tab = "mine";
        if (host.openPanel) host.openPanel("assets");
      });
      pick.dataset("act", "pick-" + w);
      set.append(pick);
      if (!now.empty()) {
        const bool roof = w == "roof";
        const dom::El off = iconButton("ed-step", "delete", "", t("ed.asset.noPicture"), [this, roof] { setBuildingPicture(*host.editor, roof, ""); });
        off.dataset("act", "off-" + w);
        set.append(off);
      }
      row.append(set);
      box.append(row);
    }
    if (!spec->wt.empty() || !spec->rt.empty()) {
      const double tm = spec->tm;
      const dom::El row = el("div", "ed-row");
      row.dataset("key", "tm");
      const dom::El ctl = el("div", "ed-ctl");
      const auto by = [this, tm](double f) {
        Json members = Json::makeObject();
        members.set("tm", Json(std::clamp(std::round(tm * f * 100) / 100, 0.25, 50.0)));
        changeBuilding(*host.editor, members, "ed.step.wallPicture");
      };
      ctl.append(iconButton("ed-step", "", "−", t("ed.asset.tileLess"), [by] { by(1 / 1.25); }), el("output", "", jsNumberText(tm) + " m"), iconButton("ed-step", "", "+", t("ed.asset.tileMore"), [by] { by(1.25); }));
      row.append(el("label", "", t("ed.asset.tile")), ctl);
      box.append(row);
    }
    into.append(box);
  }
}

void AssetsUi::many(const dom::El& into, const std::vector<Thing>& things) {
  if (objectsOf(things).empty()) return;
  const dom::El b = iconButton("ed-wide", "swap", t("ed.asset.replaceModels"), "", [this] {
    mode = "model";
    tab = "mine";
    if (host.openPanel) host.openPanel("assets");
  });
  b.dataset("act", "replaceModels");
  into.append(b);
}

void AssetsUi::addTiles(const dom::El& grid, const std::function<void()>& close) {
  const dom::El b = iconButton("ed-tile", "kindModel", t("ed.asset.addModel"), "", [this, close] {
    if (close) close();
    mode.clear();
    tab = "mine";
    if (host.openPanel) host.openPanel("assets");
  });
  b.dataset("act", "addModel");
  grid.append(b);
}

}  // namespace fs::ed
