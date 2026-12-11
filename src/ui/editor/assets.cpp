// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/assets.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/tools/building.h"
#include "editor/tools/object.h"
#include "editor/tools/phworld.h"
#include "patch/assets.h"
#include "render/skinmat.h"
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

/** a limit's value as the sheet says it: megabytes, pixels, a count */
std::string limitText(const std::string& name, double v) {
  if (name == "triangles") return jsNumberText(v);
  if (name == "textureSide") return jsNumberText(v) + " px";
  return sizeText(v);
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
  for (const char* k : {"mine", "polyhaven", "patch", "limits"}) {
    const std::string key = k;
    const dom::El b = iconButton(std::string("ed-choice") + (tab == key ? " on" : ""), key == "mine" ? "import" : key == "patch" ? "patches" : key == "limits" ? "rules" : "asset", t(key == "limits" ? std::string("ed.t26.tab.limits") : "ed.asset.tab." + key), "", [this, key] {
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
    row.append(el("p", "ed-muted", t(mode == "pick" ? std::string("ed.t26.mode.pick") : "ed.asset.mode." + mode)));
    const dom::El off = iconButton("ed-step", "close", "", t("ed.cancel"), [this] {
      picked = nullptr;
      mode.clear();
      again();
    });
    off.dataset("act", "modeOff");
    row.append(off);
    into.append(row);
  }
  // (2.6, lane t: a link pasted from polyhaven.com – above everything, whatever the tab)
  linkRow(into);
  tabs(into);
  if (tab == "patch") patchPanel(into);
  else if (tab == "polyhaven") polyPanel(into);
  else if (tab == "limits") limitsPanel(into);
  else minePanel(into);
}

// --- 2.6 lane t: the link field, the limits ---

void AssetsUi::linkRow(const dom::El& into) {
  const dom::El row = el("div", "ed-row ed-t26-link");
  row.dataset("key", "link");
  const dom::El input = textInput(link, t("ed.t26.link.hint"), [this](const std::string& v) {
    link = v;
    // (pasted: a link is opened at once – no second tap, no keyboard)
    if (!busy && parseLink(v).ok()) openLink(v).detach();
  });
  input.setAttribute("maxlength", "2000");
  input.setAttribute("inputmode", "url");
  const dom::El go = iconButton("ed-step", "goto", "", t("ed.t26.link.open"), [this] { openLink(link).detach(); });
  go.dataset("act", "link-go");
  go.disabled(busy);
  // (the clipboard's text put into the field and opened – where the host lets the game read it; one tap, no keyboard)
  const dom::El paste = iconButton("ed-step", "paste", "", t("ed.t26.link.paste"), [this] { pasteLink().detach(); });
  paste.dataset("act", "link-paste");
  paste.disabled(busy);
  row.append(input, paste, go);
  into.append(row);
  if (tab != "polyhaven" && !status.empty()) into.append(el("p", "ed-muted ed-t26-status", status));
}

void AssetsUi::limitsPanel(const dom::El& into) {
  const patch::ImportLimits lim = patch::importLimits(phone());
  into.append(el("h4", "", t("ed.t26.lim.title")));
  into.append(el("p", "ed-muted", t("ed.t26.lim.about")));
  const dom::El presets = el("div", "ed-choices ed-t26-presets");
  for (const std::string& name : patch::limitPresets()) {
    const dom::El b = iconButton(std::string("ed-choice") + (lim.preset == name ? " on" : ""), "", t("ed.t26.lim.preset." + name), "", [this, name] {
      patch::setImportLimits(patch::limitsPreset(name));
      again();
    });
    b.dataset("act", "lim-" + name);
    presets.append(b);
  }
  into.append(presets);
  for (const std::string& name : patch::limitNames()) {
    const double v = patch::limitValue(lim, name);
    const dom::El row = el("div", "ed-row");
    row.dataset("key", name);
    const dom::El ctl = el("div", "ed-ctl");
    const auto by = [this, name](bool up) {
      patch::ImportLimits l = patch::importLimits(phone());
      patch::setLimitValue(l, name, patch::limitStep(name, patch::limitValue(l, name), up));
      patch::setImportLimits(l);
      again();
    };
    const dom::El less = iconButton("ed-step", "", "−", t("ed.t26.lim.less"), [by] { by(false); });
    less.dataset("act", "lim-less");
    less.dataset("key", name);
    const dom::El more = iconButton("ed-step", "", "+", t("ed.t26.lim.more"), [by] { by(true); });
    more.dataset("act", "lim-more");
    more.dataset("key", name);
    ctl.append(less, el("output", "", v > 0 ? limitText(name, v) : t("ed.t26.lim.none")), more);
    row.append(el("label", "", t("ed.t26.lim." + name)), ctl);
    into.append(row);
  }
  // (the server's limit for a patch that is uploaded is not the player's: said, with the way round it)
  into.append(el("p", "ed-muted", t("ed.t26.lim.server", {{"size", sizeText(static_cast<double>(patch::PATCH_BYTES_MAX))}})));
  if (lim.preset == "none" || lim.preset == "large" || lim.preset == "custom") into.append(el("p", "ed-warn", t("ed.t26.lim.memory", {{"size", sizeText(patch::memoryBudget(phone()))}})));
  if (patch::ownImportLimits()) {
    const dom::El reset = iconButton("ed-wide", "back", t("ed.t26.lim.reset"), "", [this] {
      patch::resetImportLimits();
      again();
    });
    reset.dataset("act", "lim-reset");
    into.append(reset);
  }
  // --- request 17: the Poly Haven look ---
  {
    into.append(el("h4", "", t("ed.t26.look.title")));
    const bool on = lookOn();
    const LookData& table = lookTable();
    const size_t have = lookHave(), total = table.textures.size();
    const bool maps = skinmat::detailedChosen() ? skinmat::detailed() : !phone();
    const std::string res = lookRes(phone());
    const dom::El sw = iconButton(std::string("ed-wide") + (on ? " on" : ""), on ? "tickOn" : "tickOff", t("ed.t26.look.toggle"), "", [this, on] { setLook(!on); });
    sw.dataset("act", "look");
    sw.disabled(lookBusy);
    into.append(sw);
    into.append(el("p", "ed-muted", t("ed.t26.look.about")));
    if (have < total) into.append(el("p", on ? "ed-warn" : "ed-muted", t(on ? "ed.t26.look.missing" : "ed.t26.look.size", {{"size", sizeText(lookMissingBytes(res, maps, phone()))}, {"have", static_cast<double>(have)}, {"total", static_cast<double>(total)}})));
    else into.append(el("p", "ed-muted", t("ed.t26.look.here", {{"total", static_cast<double>(total)}})));
    // the resolution of what is fetched from now on
    const dom::El row = el("div", "ed-row ed-t26-res");
    row.dataset("key", "lookRes");
    const dom::El set = el("div", "ed-choices");
    for (const char* k : {"1k", "2k", "4k"}) {
      const std::string key = k;
      const dom::El b = iconButton(std::string("ed-choice ed-small") + (res == key ? " on" : ""), "", key, "", [this, key] {
        setLookRes(key);
        again();
      });
      b.dataset("act", "look-res-" + key);
      set.append(b);
    }
    row.append(el("label", "", t("ed.t26.ph.res")), set);
    into.append(row);
    if (!lookStatus.empty()) into.append(el("p", "ed-muted ed-t26-lookstatus", lookStatus));
    if (on && have < total) {
      const dom::El get = iconButton("ed-wide", "download", t("ed.t26.look.fetch"), "", [this] { fetchLook().detach(); });
      get.dataset("act", "look-fetch");
      get.disabled(lookBusy);
      into.append(get);
    }
    // the credits: whose textures
    const dom::El credits = el("div", "ed-t26-credits");
    for (const LookTexture& e : table.textures) credits.append(el("p", "ed-muted", e.name + " – " + e.authors + (lookAsset(e.slug).empty() ? "" : " ✓")));
    credits.append(el("p", "ed-muted", t("ed.t26.look.credit")));
    into.append(credits);
  }
  phWorldBox(into);
  // the detailed materials
  into.append(el("h4", "", t("ed.t26.detail.title")));
  const bool on = skinmat::detailed();
  const dom::El detail = iconButton(std::string("ed-wide") + (on ? " on" : ""), on ? "tickOn" : "tickOff", t("ed.t26.detail.toggle"), "", [this, on] {
    skinmat::setDetailed(!on);
    again();
  });
  detail.dataset("act", "detail");
  into.append(detail);
  into.append(el("p", "ed-muted", t(phone() ? "ed.t26.detail.aboutPhone" : "ed.t26.detail.about")));
  // the session's sky
  if (!skyName.empty()) {
    into.append(el("h4", "", t("ed.t26.sky.title")));
    into.append(el("p", "ed-muted", t("ed.t26.sky.now", {{"name", skyName}})));
    const dom::El off = iconButton("ed-wide", "back", t("ed.t26.sky.off"), "", [this] {
      if (host.setSky) host.setSky(nullptr);
      skyName.clear();
      again();
    });
    off.dataset("act", "skyOff");
    into.append(off);
  }
}

// --- lane t: end ---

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
  // --- 2.6 lane t: what it costs in the picture's memory; over a limit or over the device's memory: made smaller, or the limit raised – not just refused ---
  {
    double memory = importMemory(im);
    for (const Imported& m : pendingMaps) memory += importMemory(m);
    const bool heavy = memory > patch::memoryBudget(phone()) / 4;
    box.append(el("p", heavy ? "ed-warn ed-t26-memory" : "ed-muted ed-t26-memory", t(heavy ? "ed.t26.memory.heavy" : "ed.t26.memory", {{"size", sizeText(memory)}})));
    if (!pendingMaps.empty()) box.append(el("p", "ed-muted", t("ed.t26.maps.with")));
    const bool over = im.why == "ed.asset.why.big" || im.why == "ed.asset.why.triangles";
    if (over || heavy) {
      const dom::El acts = el("div", "ed-choices");
      if (importSide(im) > 256 && im.why != "ed.asset.why.triangles") {
        const dom::El reduce = iconButton("ed-choice", "sink", t("ed.t26.reduce", {{"side", static_cast<double>(std::max(256, importSide(im) / 2))}}), "", [this] { reducePending().detach(); });
        reduce.dataset("act", "reduce");
        reduce.disabled(busy);
        acts.append(reduce);
      }
      if (over) {
        const dom::El limits = iconButton("ed-choice", "rules", t("ed.t26.lim.change"), "", [this] {
          tab = "limits";
          again();
        });
        limits.dataset("act", "limits");
        acts.append(limits);
      }
      box.append(acts);
    }
  }
  // --- lane t: end ---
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
    pendingMaps.clear();
    afterKeep.clear();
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
    // --- 2.6 lane t: a picture for whoever asked; a picture onto any surface ---
    if (mode == "pick") {
      const dom::El take = iconButton("ed-choice on", "tickOn", t("ed.t26.pick.this"), "", [this, id] { use(id); });
      take.dataset("act", "pickThis");
      acts.append(take);
    } else {
      const dom::El onto = iconButton("ed-choice", "brush", t("ed.t26.surf.put"), "", [this, id] {
        if (host.openPanel) host.openPanel("");
        if (host.putPicture) host.putPicture(id);
        again();
      });
      onto.dataset("act", "surface");
      acts.append(onto);
    }
    // --- lane t: end ---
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
  // (2.6, lane t: the limits are the player's – said as they are now, with the way to them)
  {
    const patch::ImportLimits lim = patch::importLimits(phone());
    const auto text = [&](const char* name) { return patch::limitValue(lim, name) > 0 ? limitText(name, patch::limitValue(lim, name)) : t("ed.t26.lim.none"); };
    into.append(el("p", "ed-muted ed-t26-limits", t("ed.t26.lim.now", {{"bytes", text("modelBytes")}, {"tris", text("triangles")}, {"side", text("textureSide")}})));
    const dom::El change = iconButton("ed-choice ed-small", "rules", t("ed.t26.lim.change"), "", [this] {
      tab = "limits";
      again();
    });
    change.dataset("act", "limits");
    into.append(change);
  }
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
  // (2.6, lane t: the word of warning begins where the player's limits say; the server's limit is the server's)
  const bool warn = patch::ImportLimits::over(static_cast<double>(bytes), patch::importLimits(phone()).patchBytes - 1);
  const char* key = bytes >= patch::PATCH_BYTES_MAX ? "ed.asset.patch.tooBig" : warn ? "ed.asset.patch.big" : "ed.asset.patch.size";
  into.append(el("p", warn || bytes >= patch::PATCH_BYTES_MAX ? "ed-warn" : "ed-muted", t(key, {{"size", sizeText(static_cast<double>(bytes))}})));
  if (bytes >= patch::PATCH_BYTES_MAX) into.append(el("p", "ed-muted", t("ed.t26.lim.server", {{"size", sizeText(static_cast<double>(patch::PATCH_BYTES_MAX))}})));
}

void AssetsUi::phWorldBox(const dom::El& into) {
  if (!host.phWorldOn || !host.setPhWorld) return;
  const bool on = host.phWorldOn();
  const double rad = host.phWorldRadius ? std::clamp(std::round(host.phWorldRadius()), 30.0, 250.0) : 90.0;
  const PhWorldStatus st = phWorldStatus();
  const dom::El box = el("div", "ed-phworld-box");
  box.append(el("h4", "", t("ed.phworld.title")));
  const dom::El sw = iconButton(std::string("ed-wide") + (on ? " on" : ""), on ? "tickOn" : "tickOff", t("ed.phworld.toggle"), "", [this, on, rad] {
    host.setPhWorld(!on, rad);
    again();
  });
  sw.dataset("act", "phworld");
  box.append(sw);
  box.append(el("p", "ed-muted", t("ed.phworld.about")));
  const dom::El row = el("div", "ed-row");
  row.dataset("key", "phWorldRadius");
  const dom::El ctl = el("div", "ed-step-row");
  const dom::El less = iconButton("ed-step", "minus", "", t("ed.phworld.radius"), [this, on, rad] {
    host.setPhWorld(on, std::max(30.0, rad - 20.0));
    again();
  });
  less.dataset("act", "phworld-rad-less");
  const dom::El more = iconButton("ed-step", "plus", "", t("ed.phworld.radius"), [this, on, rad] {
    host.setPhWorld(on, std::min(250.0, rad + 20.0));
    again();
  });
  more.dataset("act", "phworld-rad-more");
  ctl.append(less, el("output", "", std::to_string(static_cast<int>(rad)) + " m"), more);
  row.append(el("label", "", t("ed.phworld.radius")), ctl);
  box.append(row);
  if (st.busy && !st.current.empty()) {
    box.append(el("p", "ed-muted", t("ed.phworld.busy", {{"name", st.current}, {"have", static_cast<double>(st.texturesHave + st.modelsHave)}, {"total", static_cast<double>(st.texturesTotal + st.modelsTotal)}})));
  } else {
    box.append(el("p", "ed-muted", t("ed.phworld.status", {{"th", static_cast<double>(st.texturesHave)}, {"tt", static_cast<double>(st.texturesTotal)}, {"mh", static_cast<double>(st.modelsHave)}, {"mt", static_cast<double>(st.modelsTotal)}, {"mb", std::round(st.vramMb)}})));
  }
  into.append(box);
}

void AssetsUi::polyPanel(const dom::El& into) {
  // "Powered by Poly Haven" with their page, as their API's terms ask; the link to their library works without the API
  const dom::El credit = el("p", "ed-muted ed-ph-credit", t("ed.ph.powered"));
  into.append(credit);
  phWorldBox(into);
  const dom::El kinds = el("div", "ed-choices");
  for (const char* k : {"models", "textures"}) {
    const std::string key = k;
    const dom::El b = iconButton(std::string("ed-choice") + (polyType == key && polyView == "browse" ? " on" : ""), key == "models" ? "kindModel" : "kindBuilding", t("ed.ph." + key), "", [this, key] {
      polyType = key;
      polyView = "browse";
      polyCategory.clear();
      polyPageNo = 0;
      polyTotal = 0;
      hits.clear();
      status.clear();
      again();
      loadCategories().detach();
    });
    b.dataset("act", "ph-" + key);
    kinds.append(b);
  }
  // --- 2.6 lane t: favourites, what this map uses ---
  for (const char* k : {"favs", "used"}) {
    const std::string key = k;
    const dom::El b = iconButton(std::string("ed-choice") + (polyView == key ? " on" : ""), key == "favs" ? "tickOn" : "map", t("ed.t26.ph." + key), "", [this, key] {
      polyView = key;
      status.clear();
      again();
    });
    b.dataset("act", "ph-" + key);
    kinds.append(b);
  }
  into.append(kinds);
  if (!status.empty()) into.append(el("p", "ed-muted", status));
  if (pending) sheet(into);
  const dom::El grid = el("div", "ed-asset-grid");
  /** a card of one of their assets: a tap imports it; its star keeps it among the favourites */
  const auto hitCard = [&](const std::string& type, const std::string& slug, const std::string& name, const std::string& thumb) {
    const dom::El cell = el("div", "ed-t26-hit");
    const dom::El b = el("button", "ed-btn ed-asset-hit");
    b.type("button");
    b.dataset("act", "ph-import");
    b.dataset("slug", slug);
    const dom::El img = el("img", "ed-asset-thumb");
    img.src(thumb);
    img.setAttribute("alt", "");
    img.setAttribute("loading", "lazy");
    b.append(img, el("span", "", name));
    b.disabled(busy);
    b.onclick([this, slug, type] {
      polyType = type;
      importPoly(slug).detach();
    });
    const bool fav = polyFavourite(type, slug);
    const dom::El star = iconButton(std::string("ed-step ed-t26-fav") + (fav ? " on" : ""), fav ? "tickOn" : "tickOff", "", t(fav ? "ed.t26.ph.unfav" : "ed.t26.ph.fav"), [this, type, slug, fav] {
      setPolyFavourite(type, slug, !fav);
      again();
    });
    star.dataset("act", "ph-fav");
    star.dataset("slug", slug);
    cell.append(b, star);
    grid.append(cell);
  };
  if (polyView == "favs") {
    const std::vector<std::string> favs = polyFavourites();
    if (favs.empty()) into.append(el("p", "ed-muted", t("ed.t26.ph.noFavs")));
    for (const std::string& f : favs) {
      const size_t bar = f.find('/');
      const std::string slug = f.substr(bar + 1);
      hitCard(f.substr(0, bar), slug, polyName(slug), "https://cdn.polyhaven.com/asset_img/thumbs/" + slug + ".png?width=128&height=128");
    }
    into.append(grid);
  } else if (polyView == "used") {
    // what the work in progress uses of theirs: the library's cards (with what can be done with each)
    const std::vector<std::string> used = sessionAssets(*host.editor);
    const dom::El list = el("div", "ed-cards");
    size_t n = 0;
    for (const std::string& id : used) {
      const patch::AssetMeta* m = patch::Assets::get().meta(id);
      if (!m || m->from.rfind("polyhaven:", 0) != 0 || !m->role.empty()) continue;
      list.append(card(*m));
      n++;
    }
    if (n == 0) into.append(el("p", "ed-muted", t("ed.t26.ph.noneUsed")));
    into.append(list);
  } else {
    const dom::El row = el("div", "ed-row ed-ph-search");
    row.append(textInput(query, t("ed.ph.search"), [this](const std::string& v) { query = v; }));
    const dom::El go = iconButton("ed-step", "goto", "", t("ed.ph.find"), [this] {
      polyPageNo = 0;
      search().detach();
    });
    go.dataset("act", "ph-find");
    row.append(go);
    into.append(row);
    // words to tap (no keyboard needed)
    const dom::El words = el("div", "ed-choices ed-ph-words");
    for (const char* w : polyType == "models" ? std::vector<const char*>{"bench", "bin", "barrel", "fence", "planter", "bollard", "crate", "street", "window", "door"} : std::vector<const char*>{"asphalt", "brick", "plaster", "concrete", "wood", "stone", "roof", "tiles", "metal", "paving"}) {
      const std::string word = w;
      const dom::El b = iconButton("ed-choice ed-small", "", word, "", [this, word] {
        query = word;
        polyPageNo = 0;
        search().detach();
      });
      b.dataset("act", "ph-word");
      words.append(b);
    }
    into.append(words);
    // --- 2.6 lane t: categories, order, resolution, pages, everything at once ---
    if (polyCatsOf == polyType && !polyCats.empty()) {
      const dom::El cats = el("div", "ed-choices ed-t26-cats");
      const dom::El all = iconButton(std::string("ed-choice ed-small") + (polyCategory.empty() ? " on" : ""), "", t("ed.t26.ph.allCats"), "", [this] {
        polyCategory.clear();
        polyPageNo = 0;
        browse().detach();
      });
      all.dataset("act", "ph-cat");
      all.dataset("cat", "");
      cats.append(all);
      for (size_t i = 0; i < polyCats.size() && i < 14; i++) {
        const std::string cat = polyCats[i].first;
        const dom::El b = iconButton(std::string("ed-choice ed-small") + (polyCategory == cat ? " on" : ""), "", cat + " · " + std::to_string(polyCats[i].second), "", [this, cat] {
          polyCategory = cat;
          polyPageNo = 0;
          browse().detach();
        });
        b.dataset("act", "ph-cat");
        b.dataset("cat", cat);
        cats.append(b);
      }
      into.append(cats);
    } else {
      const dom::El cats = iconButton("ed-choice ed-small", "list", t("ed.t26.ph.cats"), "", [this] { loadCategories().detach(); });
      cats.dataset("act", "ph-cats");
      cats.disabled(busy);
      into.append(cats);
    }
    const dom::El sorts = el("div", "ed-row ed-t26-sorts");
    sorts.dataset("key", "sort");
    const dom::El sortSet = el("div", "ed-choices");
    for (const char* k : {"popular", "new", "name"}) {
      const std::string key = k;
      const dom::El b = iconButton(std::string("ed-choice ed-small") + (polySort == key ? " on" : ""), "", t("ed.t26.ph.sort." + key), "", [this, key] {
        polySort = key;
        polyPageNo = 0;
        browse().detach();
      });
      b.dataset("act", "ph-sort-" + key);
      sortSet.append(b);
    }
    sorts.append(el("label", "", t("ed.t26.ph.sort")), sortSet);
    into.append(sorts);
    const dom::El res = el("div", "ed-row ed-t26-res");
    res.dataset("key", "res");
    const dom::El resSet = el("div", "ed-choices");
    const std::string resNow = polyRes.empty() ? (phone() ? "1k" : "2k") : polyRes;
    for (const char* k : {"1k", "2k", "4k"}) {
      const std::string key = k;
      const dom::El b = iconButton(std::string("ed-choice ed-small") + (resNow == key ? " on" : ""), "", key, "", [this, key] {
        polyRes = key;
        again();
      });
      b.dataset("act", "ph-res-" + key);
      resSet.append(b);
    }
    res.append(el("label", "", t("ed.t26.ph.res")), resSet);
    into.append(res);
    {
      // (a resolution the limits would make smaller again: said, with the way to the limits)
      const double side = patch::importLimits(phone()).textureSide;
      const double want = resNow == "4k" ? 4096 : resNow == "2k" ? 2048 : 1024;
      if (polyType == "textures" && side > 0 && want > side) into.append(el("p", "ed-muted ed-t26-resnote", t("ed.t26.ph.resLimit", {{"side", side}})));
    }
    for (const PolyHit& h : hits) hitCard(polyType, h.slug, h.name, h.thumb);
    into.append(grid);
    if (!hits.empty()) {
      const size_t per = phone() ? 12 : 24;
      const dom::El pages = el("div", "ed-row ed-t26-pages");
      const dom::El prev = iconButton("ed-step", "left", "", t("ed.t26.ph.prev"), [this] {
        if (polyPageNo > 0) polyPageNo--;
        browse().detach();
      });
      prev.dataset("act", "ph-prev");
      prev.disabled(busy || polyPageNo == 0);
      const dom::El next = iconButton("ed-step", "right", "", t("ed.t26.ph.next"), [this] {
        polyPageNo++;
        browse().detach();
      });
      next.dataset("act", "ph-next");
      next.disabled(busy || (polyPageNo + 1) * per >= polyTotal);
      const size_t pagesN = std::max<size_t>(1, (polyTotal + per - 1) / per);
      pages.append(prev, el("output", "", t("ed.t26.ph.page", {{"page", static_cast<double>(polyPageNo + 1)}, {"pages", static_cast<double>(pagesN)}})), next);
      into.append(pages);
      const dom::El allOf = iconButton("ed-wide", "download", t("ed.t26.ph.importAll", {{"n", static_cast<double>(hits.size())}}), "", [this] { importAll().detach(); });
      allOf.dataset("act", "ph-all");
      allOf.disabled(busy);
      into.append(allOf);
    }
    // --- lane t: end ---
  }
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
  // (2.6, lane t: the maps that belong to a picture are kept first – assets of their own, named by the picture)
  for (Imported& m : pendingMaps) {
    if (!m.ok() || m.bytes.empty() || pending->meta.kind != "texture") continue;
    m.meta.licence = pending->meta.licence;
    const std::optional<patch::AssetMeta> map = patch::Assets::get().keep(m.meta, m.bytes, phone());
    if (map) (m.meta.role == "nor" ? pending->meta.nor : pending->meta.arm) = map->id;
  }
  const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(pending->meta, pending->bytes, phone(), &why);
  if (!kept) {
    pending->why = why;
    return "";
  }
  lastKept = kept->id;
  pending.reset();
  pendingMaps.clear();
  if (host.say) host.say(t("ed.asset.kept", {{"name", kept->name}}));
  makeThumb(kept->id).detach();
  afterKept(kept->id);
  return kept->id;
}

// --- 2.6 lane t ---

void AssetsUi::afterKept(const std::string& id) {
  const patch::AssetMeta* m = patch::Assets::get().meta(id);
  if (!m) return;
  // a picture somebody waits for (the Surface row): theirs
  if (mode == "pick" && m->kind == "texture") {
    afterKeep.clear();
    use(id);
    return;
  }
  if (afterKeep != "use") return;
  afterKeep.clear();
  if (m->kind == "model") {
    // (a link's model: armed for placing at once – the next tap on the ground puts it down)
    mode.clear();
    use(id);
  } else if (host.putPicture) {
    if (host.openPanel) host.openPanel("");
    host.putPicture(id);
  }
}

Task<void> AssetsUi::pasteLink() {
  const std::weak_ptr<bool> alive = alive_;
  const std::optional<std::string> text = co_await plat::pasteText();
  if (alive.expired()) co_return;
  if (!text || text->empty()) {
    status = t("ed.t26.link.noClipboard");
    again();
    co_return;
  }
  link = text->substr(0, 2000);
  co_await openLink(link);
}

void AssetsUi::pick(std::function<void(const std::string& asset)> then) {
  picked = std::move(then);
  mode = "pick";
  if (tab != "polyhaven") tab = "mine";
  if (tab == "polyhaven") polyType = "textures";
  if (host.openPanel) host.openPanel("assets");
  again();
}

Task<void> AssetsUi::openLink(std::string text) {
  const std::weak_ptr<bool> alive = alive_;
  const PolyLink l = parseLink(text);
  if (!l.ok()) {
    status = t(text.find("polyhaven.com") != std::string::npos ? "ed.t26.link.notAsset" : "ed.t26.link.unknown");
    again();
    co_return;
  }
  busy = true;
  status = t("ed.t26.link.opening");
  again();
  if (l.kind == "file") {
    Imported im = co_await linkImport(l.url, phone());
    if (alive.expired()) co_return;
    busy = false;
    status.clear();
    link.clear();
    pendingMaps.clear();
    pending = std::move(im);
    afterKeep = "use";
    tab = "mine";
    again();
    co_return;
  }
  const PolyInfo info = co_await polyInfo(l.slug);
  if (alive.expired()) co_return;
  if (!info.ok()) {
    busy = false;
    status = t(info.why);
    again();
    co_return;
  }
  if (info.type == "hdris") {
    // an HDRI: the sky of this editing session (nothing of the map)
    status = t("ed.ph.downloading", {{"name", info.name}});
    again();
    const PolySky sky = co_await polySky(l.slug);
    if (alive.expired()) co_return;
    busy = false;
    link.clear();
    if (!sky.ok()) status = t(sky.why);
    else if (host.setSky && host.setSky(&sky)) {
      skyName = sky.name;
      status = t("ed.t26.sky.set", {{"name", sky.name}});
    } else status = t("ed.t26.sky.cannot");
    again();
    co_return;
  }
  polyType = info.type;
  polyView = "browse";
  tab = "polyhaven";
  link.clear();
  afterKeep = "use";
  co_await importPoly(l.slug);
}

Task<void> AssetsUi::loadCategories() {
  const std::weak_ptr<bool> alive = alive_;
  const std::string type = polyType;
  std::vector<std::pair<std::string, int>> cats = co_await polyCategories(type);
  if (alive.expired()) co_return;
  polyCats = std::move(cats);
  polyCatsOf = type;
  again();
}

Task<void> AssetsUi::browse() {
  const std::weak_ptr<bool> alive = alive_;
  busy = true;
  status = t("ed.ph.searching");
  again();
  PolyQuery q;
  q.type = polyType;
  q.category = polyCategory;
  q.words = query;
  q.sort = polySort;
  q.page = polyPageNo;
  q.per = phone() ? 12 : 24;
  PolyPage page = co_await polyBrowse(q);
  if (alive.expired()) co_return;
  busy = false;
  hits = std::move(page.hits);
  polyTotal = page.total;
  status = hits.empty() ? t(page.why.empty() ? "ed.ph.none" : page.why) : "";
  again();
}

Task<void> AssetsUi::importAll() {
  const std::weak_ptr<bool> alive = alive_;
  const std::vector<PolyHit> all = hits;
  const std::string type = polyType;
  busy = true;
  size_t kept = 0, left = 0;
  // (everything the search shows, each kept with Poly Haven's licence – CC0 –; no more than a quarter of what the
  // device can spend on imported assets in one go, and nothing a limit refuses)
  double spent = 0;
  const double budget = patch::memoryBudget(phone()) / 4;
  for (size_t i = 0; i < all.size(); i++) {
    status = t("ed.t26.ph.bulk", {{"i", static_cast<double>(i + 1)}, {"n", static_cast<double>(all.size())}, {"name", all[i].name}});
    again();
    PolyOptions how;
    how.phone = phone();
    how.res = polyRes;
    how.maps = skinmat::detailedChosen() ? skinmat::detailed() : !phone();
    PolySet set = co_await polyImportSet(all[i].slug, type, how);
    if (alive.expired()) co_return;
    double memory = importMemory(set.main);
    for (const Imported& m : set.maps) memory += importMemory(m);
    if (!set.main.ok() || spent + memory > budget) {
      left++;
      continue;
    }
    for (Imported& m : set.maps) {
      if (!m.ok() || m.bytes.empty()) continue;
      const std::optional<patch::AssetMeta> map = patch::Assets::get().keep(m.meta, m.bytes, phone());
      if (map) (m.meta.role == "nor" ? set.main.meta.nor : set.main.meta.arm) = map->id;
    }
    const std::optional<patch::AssetMeta> done = patch::Assets::get().keep(set.main.meta, set.main.bytes, phone());
    if (!done) {
      left++;
      continue;
    }
    spent += memory;
    kept++;
    lastKept = done->id;
    makeThumb(done->id).detach();
  }
  busy = false;
  status = t(left > 0 ? "ed.t26.ph.bulkLeft" : "ed.t26.ph.bulkDone", {{"n", static_cast<double>(kept)}, {"left", static_cast<double>(left)}});
  again();
}

void AssetsUi::setLook(bool on) {
  setLookOn(on);
  lookStatus.clear();
  again();
  // (switched on: what is missing is fetched at once – the size was said beside the switch)
  if (on && lookHave() < lookTable().textures.size()) fetchLook().detach();
}

Task<void> AssetsUi::fetchLook() {
  const std::weak_ptr<bool> alive = alive_;
  if (lookBusy) co_return;
  lookBusy = true;
  lookStatus = t("ed.t26.look.fetching", {{"i", 0.0}, {"n", static_cast<double>(lookTable().textures.size() - lookHave())}, {"name", ""}});
  again();
  const bool maps = skinmat::detailedChosen() ? skinmat::detailed() : !phone();
  const size_t failed = co_await lookFetch(phone(), maps, [this, alive](size_t done, size_t total, const std::string& name) {
    if (alive.expired()) return;
    lookStatus = t("ed.t26.look.fetching", {{"i", static_cast<double>(done)}, {"n", static_cast<double>(total)}, {"name", name}});
    again();
  });
  if (alive.expired()) co_return;
  lookBusy = false;
  lookStatus = failed > 0 ? t("ed.t26.look.failed", {{"n", static_cast<double>(failed)}}) : t("ed.t26.look.done");
  again();
}

Task<void> AssetsUi::reducePending() {
  const std::weak_ptr<bool> alive = alive_;
  if (!pending) co_return;
  busy = true;
  again();
  Imported im = *pending;
  const int side = std::max(256, importSide(im) / 2);
  Imported smaller = co_await reduceImport(std::move(im), phone(), side);
  std::vector<Imported> maps;
  for (const Imported& m : pendingMaps) maps.push_back(co_await reduceImport(m, phone(), side));
  if (alive.expired()) co_return;
  busy = false;
  if (pending) {
    pending = std::move(smaller);
    pendingMaps = std::move(maps);
  }
  again();
}

// --- lane t: end ---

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
  // (2.6, lane t: in a category, or in another order than their own: the library's list, looked through here)
  if (!polyCategory.empty() || polySort != "popular") {
    busy = false;
    co_await browse();
    co_return;
  }
  std::string why;
  std::vector<PolyHit> found = co_await polySearch(query, polyType, phone() ? 12 : 24, &why);
  if (alive.expired()) co_return;
  busy = false;
  hits = std::move(found);
  polyTotal = hits.size();
  polyPageNo = 0;
  status = hits.empty() ? t(why.empty() ? "ed.ph.none" : why) : "";
  again();
}

Task<void> AssetsUi::importPoly(std::string slug) {
  const std::weak_ptr<bool> alive = alive_;
  busy = true;
  status = t("ed.ph.downloading", {{"name", polyName(slug)}});
  again();
  // (2.6, lane t: at the resolution chosen; with the normal and ARM maps where the detailed materials are drawn)
  PolyOptions how;
  how.phone = phone();
  how.res = polyRes;
  how.maps = skinmat::detailedChosen() ? skinmat::detailed() : !phone();
  PolySet set = co_await polyImportSet(slug, polyType, how, [this, alive, slug](double got, double total) {
    if (alive.expired()) return;
    status = t("ed.ph.downloading", {{"name", polyName(slug)}}) + (total > 0 ? " " + jsNumberText(std::round(std::min(1.0, got / total) * 100)) + " %" : "");
  });
  if (alive.expired()) co_return;
  busy = false;
  status.clear();
  pending = std::move(set.main);
  pendingMaps = std::move(set.maps);
  again();
}

bool AssetsUi::use(const std::string& id) {
  Editor& ed = *host.editor;
  const patch::AssetMeta* m = patch::Assets::get().meta(id);
  if (!m) return false;
  bool done = false;
  if (m->kind == "texture" && mode == "pick") {
    // (2.6, lane t: the picture somebody asked for – theirs to put where they asked)
    const std::function<void(const std::string&)> then = std::move(picked);
    picked = nullptr;
    mode.clear();
    if (host.openPanel) host.openPanel("");
    if (then) then(id);
    again();
    return true;
  }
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
