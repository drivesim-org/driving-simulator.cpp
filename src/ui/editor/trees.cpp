// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/trees.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "core/js.h"
#include "editor/tools/asset.h"
#include "platform/plat.h"
#include "render/skinmat.h"
#include "ui/editor/icons.h"
#include "world/assets.h"

namespace fs::ed {

using dom::el;

namespace {

constexpr const char* RECENT_KEY = "fahrsim2.editor.trees.recent";
/** Poly Haven's categories with trees and plants in them */
const std::vector<std::pair<std::string, std::string>>& categories() {
  static const auto* c = new std::vector<std::pair<std::string, std::string>>{
      {"trees", "ed.tm.cat.trees"}, {"plants", "ed.tm.cat.plants"}, {"ground cover", "ed.tm.cat.ground"}, {"flowers", "ed.tm.cat.flowers"}};
  return *c;
}

dom::El input(const std::string& value, const std::string& placeholder, std::function<void(const std::string&)> changed) {
  const dom::El in = el("input", "ed-text");
  in.type("text");
  in.setAttribute("maxlength", "2000");
  in.value(value);
  in.placeholder(placeholder);
  in.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  in.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  in.on("input", [in, changed] { changed(in.value()); });
  return in;
}

/** "312 000" / "1.4 M" */
std::string countText(double n) {
  if (n >= 999500) return jsNumberText(std::round(n / 100000) / 10) + " M";
  if (n >= 10000) return jsNumberText(std::round(n / 1000)) + " k";
  return jsNumberText(std::round(n));
}

std::string megabytes(double bytes) {
  if (bytes >= 10e6) return jsNumberText(std::round(bytes / 1e6)) + " MB";
  if (bytes >= 1e6) return jsNumberText(std::round(bytes / 1e5) / 10) + " MB";
  return jsNumberText(std::max(1.0, std::round(bytes / 1e3))) + " kB";
}

}  // namespace

TreesUi::TreesUi(TreesHost h) : host(std::move(h)) {}

std::vector<std::string> TreesUi::recent() const {
  std::vector<std::string> out;
  const std::optional<std::string> text = plat::localStorage().getItem(RECENT_KEY);
  Json j;
  if (!text || !Json::parse(*text, j) || !j.isArray()) return out;
  for (const Json& e : j.array) {
    const patch::AssetMeta* m = e.isString() ? patch::Assets::get().meta(e.str) : nullptr;
    if (m && m->kind == "model" && out.size() < 12) out.push_back(e.str);
  }
  return out;
}

void TreesUi::remember(const std::string& asset) const {
  std::vector<std::string> all = recent();
  std::erase(all, asset);
  all.insert(all.begin(), asset);
  if (all.size() > 12) all.resize(12);
  Json j = Json::makeArray();
  for (const std::string& a : all) j.push(Json(a));
  plat::localStorage().setItem(RECENT_KEY, j.stringify());
}

std::optional<Thing> TreesUi::current() const {
  if (!target) return std::nullopt;
  // (after a replacement the selection is the model where the tree stood: the picker goes on with it)
  const Editor& ed = *host.editor;
  if (ed.selected && treeInfo(ed, *ed.selected) && std::hypot(ed.selected->x - target->x, ed.selected->z - target->z) < 0.5) return ed.selected;
  if (std::optional<Thing> now = findThing(target->ref, ed.world())) return now;
  return target;
}

std::string TreesUi::sizeLine(double triangles, double bytes) const {
  if (bytes > 0) return t("ed.tm.size", {{"tris", countText(triangles)}, {"mb", megabytes(bytes)}});
  return t("ed.tm.sizeTris", {{"tris", countText(triangles)}});
}

void TreesUi::open(const Thing& tree, bool allLike) {
  target = tree;
  all = allLike;
  chosen.clear();
  status.clear();
  // (a tree with a model already: "all like this" starts with that model)
  if (const std::optional<TreeInfo> info = treeInfo(*host.editor, tree); info && !info->asset.empty() && allLike) chosen.push_back(info->asset);
  if (host.openPanel) host.openPanel("trees");
  again();
}

// --- the sheet of a tree ---

void TreesUi::extra(const dom::El& into, const Thing& thing) {
  Editor& ed = *host.editor;
  if (!thing.editable()) return;
  const std::optional<TreeInfo> info = treeInfo(ed, thing);
  if (!info) return;
  const dom::El box = el("div", "ed-box ed-tm-sheet");
  const std::string kind = t(treeKindKey(info->kind));
  const dom::El acts = el("div", "ed-actions ed-tm-acts");
  if (info->stock) {
    box.append(el("p", "ed-muted", t("ed.tm.stock", {{"kind", kind}, {"h", jsNumberText(std::round(info->h * 10) / 10)}})));
    const dom::El replace = iconButton("ed-wide", "swap", t("ed.tm.replace"), "", [this, thing] { open(thing, false); });
    replace.dataset("act", "tm-replace");
    acts.append(replace);
  } else {
    const patch::AssetMeta* m = patch::Assets::get().meta(info->asset);
    box.append(el("p", "", t("ed.tm.model", {{"name", m ? m->name : info->asset}, {"kind", kind}, {"h", jsNumberText(std::round(info->h * 10) / 10)}})));
    if (m) {
      box.append(el("p", "ed-muted", sizeLine(static_cast<double>(m->triangles), static_cast<double>(m->bytes))));
      if (heavyTree(static_cast<double>(m->triangles), static_cast<double>(m->bytes), phone()))
        box.append(el("p", "ed-warn", t("ed.tm.heavy", {{"tris", countText(static_cast<double>(m->triangles))}, {"mb", megabytes(static_cast<double>(m->bytes))}, {"n", static_cast<double>(fullTrees(static_cast<double>(m->triangles), phone()))}})));
    }
    if (!info->rule.empty()) box.append(el("p", "ed-muted", t("ed.tm.byRule")));
    const dom::El other = iconButton("ed-wide", "swap", t("ed.tm.another"), "", [this, thing] { open(thing, false); });
    other.dataset("act", "tm-another");
    const dom::El back = iconButton("ed-wide", "back", t("ed.tm.back"), "", [this, thing] {
      if (backToStock(*host.editor, thing) && host.say) host.say(t("ed.tm.backDone"));
    });
    back.dataset("act", "tm-back");
    acts.append(other, back);
  }
  const dom::El allLike = iconButton("ed-wide", "alike", t("ed.tm.allLike"), "", [this, thing] { open(thing, true); });
  allLike.dataset("act", "tm-all");
  acts.append(allLike);
  if (!info->stock) {
    const dom::El backAll = iconButton("ed-wide", "back", t("ed.tm.backAll"), "", [this, thing] {
      const int n = backAllToStock(*host.editor, thing);
      if (host.say) host.say(n > 0 ? t("ed.tm.backAllDone", {{"n", static_cast<double>(n)}}) : t("ed.tm.not"));
    });
    backAll.dataset("act", "tm-backAll");
    acts.append(backAll);
  }
  box.append(acts);
  into.append(box);
}

// --- the picker ---

std::vector<double> TreesUi::outlineOf(const std::string& where) const {
  const Editor& ed = *host.editor;
  const double x = target ? target->x : 0, z = target ? target->z : 0;
  if (where == "view") return host.view ? host.view() : std::vector<double>();
  if (where == "loaded") return loadedOutline(ed.world());
  if (where == "map") return mapOutline(x, z);
  if (where == "area" && target) {
    const std::string p = ed.areaAt(x, z);
    if (p.empty()) return {};
    for (const patch::AreaRule& a : ed.areas())
      if (a.p == p) return a.ring;
  }
  return {};
}

size_t TreesUi::count(const std::string& where) const {
  if (!target) return 0;
  const std::optional<TreeInfo> info = treeInfo(*host.editor, *target);
  const std::vector<double> outline = outlineOf(where);
  if (!info || outline.size() < 6) return 0;
  return treesLike(host.editor->world(), info->kind, outline);
}

int TreesUi::replaceAll() {
  if (!target || chosen.empty()) return 0;
  const std::optional<TreeInfo> info = treeInfo(*host.editor, *target);
  const std::vector<double> outline = outlineOf(scope);
  if (!info || outline.size() < 6) return 0;
  const size_t n = treesLike(host.editor->world(), info->kind, outline);
  const uint32_t seed = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count() & 0x7fffffff) | 1u;
  const patch::TreeModelRule rule = treeRule(info->kind, chosen, own, spread, turn, seed);
  if (rule.set.empty() || !replaceAllLike(*host.editor, outline, rule)) {
    status = t("ed.tm.not");
    again();
    return 0;
  }
  for (const std::string& a : chosen) remember(a);
  status = t("ed.tm.done", {{"n", static_cast<double>(n)}});
  if (host.say) host.say(status);
  again();
  return static_cast<int>(std::max<size_t>(1, n));
}

bool TreesUi::use(const std::string& asset) {
  const patch::AssetMeta* m = patch::Assets::get().meta(asset);
  if (!m || m->kind != "model") return false;
  if (all) {
    const auto it = std::find(chosen.begin(), chosen.end(), asset);
    if (it == chosen.end()) chosen.push_back(asset);
    else chosen.erase(it);
    again();
    return true;
  }
  const std::optional<Thing> tree = current();
  if (!tree) return false;
  const bool ok = replaceTree(*host.editor, *tree, asset, own);
  if (ok) {
    remember(asset);
    if (host.editor->selected) target = host.editor->selected;
    status = t("ed.tm.done1", {{"name", m->name}});
  } else {
    status = t("ed.tm.not");
  }
  again();
  return ok;
}

Task<void> TreesUi::get(std::string slug, double polycount) {
  const std::weak_ptr<bool> alive = alive_;
  const bool small = phone();
  const bool maps = skinmat::detailedChosen() ? skinmat::detailed() : !small;
  // (one of theirs in the library already: no second download)
  std::string asset;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.from == "polyhaven:" + slug && m.kind == "model" && patch::Assets::get().bytes(m.id)) asset = m.id;
  if (asset.empty()) {
    busy = true;
    status = t("ed.ph.downloading", {{"name", polyName(slug)}});
    again();
    // (what it would cost, before anything is fetched: the device's limits say whether it may come)
    const double bytes = co_await polyModelBytes(slug, "1k", maps);
    if (alive.expired()) co_return;
    const patch::ImportLimits lim = patch::importLimits(small);
    if (patch::ImportLimits::over(bytes, lim.modelBytes) || patch::ImportLimits::over(polycount, lim.triangles)) {
      busy = false;
      status = t("ed.tm.overLimits", {{"name", polyName(slug)}, {"tris", countText(polycount)}, {"mb", megabytes(bytes)}, {"maxTris", countText(lim.triangles)}, {"maxMb", megabytes(lim.modelBytes)}});
      again();
      co_return;
    }
    PolyOptions how;
    how.phone = small;
    how.res = "1k";
    how.maps = maps;
    PolySet set = co_await polyImportSet(slug, "models", how, [this, alive, slug](double got, double total) {
      if (alive.expired()) return;
      status = t("ed.ph.downloading", {{"name", polyName(slug)}}) + (total > 0 ? " " + jsNumberText(std::round(std::min(1.0, got / total) * 100)) + " %" : "");
    });
    if (alive.expired()) co_return;
    busy = false;
    if (!set.main.ok() || set.main.bytes.empty()) {
      status = t(set.main.why.empty() ? "ed.ph.offline" : set.main.why);
      again();
      co_return;
    }
    std::string why;
    const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(set.main.meta, set.main.bytes, small, &why);
    if (!kept) {
      status = t(why.empty() ? "ed.asset.why.big" : why);
      again();
      co_return;
    }
    asset = kept->id;
    co_await ensureThumb(asset);
    if (alive.expired()) co_return;
  }
  use(asset);
}

Task<void> TreesUi::openLink(std::string text) {
  const std::weak_ptr<bool> alive = alive_;
  const PolyLink l = parseLink(text);
  if (l.kind != "polyhaven") {
    status = t("ed.t26.link.unknown");
    again();
    co_return;
  }
  busy = true;
  status = t("ed.t26.link.opening");
  again();
  const PolyInfo info = co_await polyInfo(l.slug);
  if (alive.expired()) co_return;
  busy = false;
  if (!info.ok() || info.type != "models") {
    status = t(!info.ok() ? info.why : "ed.tm.notModel");
    again();
    co_return;
  }
  link.clear();
  co_await get(l.slug, info.polycount);
}

Task<void> TreesUi::pasteLink() {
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

Task<void> TreesUi::browse() {
  const std::weak_ptr<bool> alive = alive_;
  const std::string key = category + "|" + query;
  if (busy && hitsOf == key) co_return;
  hitsOf = key;
  PolyQuery q;
  q.type = "models";
  q.category = query.empty() ? category : "";
  q.words = query;
  q.per = 24;
  PolyPage page = co_await polyBrowse(q);
  if (alive.expired() || hitsOf != key) co_return;
  hits = std::move(page.hits);
  if (!page.why.empty()) status = t(page.why);
  again();
}

void TreesUi::card(const dom::El& grid, const std::string& asset) {
  const patch::AssetMeta* m = patch::Assets::get().meta(asset);
  if (!m) return;
  const bool on = all && std::find(chosen.begin(), chosen.end(), asset) != chosen.end();
  const dom::El b = el("button", std::string("ed-btn ed-tm-card") + (on ? " on" : ""));
  b.type("button");
  b.dataset("act", "tm-use");
  b.dataset("asset", asset);
  b.setAttribute("title", m->name);
  const dom::El img = el("img", "");
  if (!m->thumb.empty()) img.src(m->thumb);
  else {
    img.setAttribute("hidden", "");
    const std::weak_ptr<bool> alive = alive_;
    [](std::string id, std::weak_ptr<bool> alive, TreesUi* self) -> Task<void> {
      const bool made = co_await ensureThumb(id);
      if (made && !alive.expired()) self->again();
    }(asset, alive, this).detach();
  }
  img.setAttribute("alt", "");
  b.append(img, el("span", "ed-tm-name", m->name), el("small", "ed-muted", sizeLine(static_cast<double>(m->triangles), static_cast<double>(m->bytes))));
  if (heavyTree(static_cast<double>(m->triangles), static_cast<double>(m->bytes), phone())) b.append(el("small", "ed-warn", t("ed.tm.heavyShort")));
  b.disabled(busy);
  b.onclick([this, asset] { use(asset); });
  grid.append(b);
}

void TreesUi::polyCard(const dom::El& grid, const PolyHit& h) {
  const bool maps = skinmat::detailedChosen() ? skinmat::detailed() : !phone();
  const double bytes = polyModelBytesKnown(h.slug, "1k", maps);
  const std::string askKey = h.slug + (maps ? "|m" : "");
  if (bytes < 0 && askedBytes_.insert(askKey).second) {
    // Ask for each model's download size at most once; redraw only when a positive size arrives.
    const std::weak_ptr<bool> alive = alive_;
    [](std::string slug, bool maps, std::weak_ptr<bool> alive, TreesUi* self) -> Task<void> {
      const double got = co_await polyModelBytes(slug, "1k", maps);
      if (got > 0 && !alive.expired()) self->again();
    }(h.slug, maps, alive, this).detach();
  }
  const patch::ImportLimits lim = patch::importLimits(phone());
  const bool over = patch::ImportLimits::over(bytes, lim.modelBytes) || patch::ImportLimits::over(h.polycount, lim.triangles);
  const dom::El b = el("button", "ed-btn ed-tm-card ed-tm-theirs");
  b.type("button");
  b.dataset("act", "tm-get");
  b.dataset("slug", h.slug);
  b.setAttribute("title", h.name + " – Poly Haven");
  const dom::El img = el("img", "");
  img.src("https://cdn.polyhaven.com/asset_img/thumbs/" + h.slug + ".png?width=96&height=96");
  img.setAttribute("alt", h.name);
  img.setAttribute("loading", "lazy");
  b.append(img, el("span", "ed-tm-name", h.name), el("small", "ed-muted", h.polycount > 0 || bytes > 0 ? sizeLine(h.polycount, std::max(0.0, bytes)) : std::string("…")));
  if (over) b.append(el("small", "ed-warn", t("ed.tm.overShort")));
  else if (heavyTree(h.polycount, std::max(0.0, bytes), phone())) b.append(el("small", "ed-warn", t("ed.tm.heavyShort")));
  b.disabled(busy);
  const std::string slug = h.slug;
  const double polycount = h.polycount;
  b.onclick([this, slug, polycount] { get(slug, polycount).detach(); });
  grid.append(b);
}

void TreesUi::allRows(const dom::El& into) {
  const dom::El where = el("div", "ed-choices ed-tm-where");
  for (const std::string& w : {std::string("view"), std::string("area"), std::string("loaded"), std::string("map")}) {
    if (w == "area" && outlineOf("area").empty()) continue;
    const size_t n = count(w);
    const dom::El b = iconButton(std::string("ed-choice") + (scope == w ? " on" : ""), "", t("ed.tm.where." + w, {{"n", static_cast<double>(n)}}), "", [this, w] {
      scope = w;
      again();
    });
    b.dataset("act", "tm-where");
    b.dataset("where", w);
    where.append(b);
  }
  into.append(where);
  const dom::El opts = el("div", "ed-choices ed-tm-opts");
  const dom::El turnB = iconButton(std::string("ed-choice") + (turn ? " on" : ""), "", t("ed.tm.turn"), "", [this] {
    turn = !turn;
    again();
  });
  turnB.dataset("act", "tm-turn");
  opts.append(turnB);
  for (const double s : {0.0, 0.15, 0.3}) {
    const dom::El b = iconButton(std::string("ed-choice") + (std::abs(spread - s) < 1e-6 ? " on" : ""), "", t("ed.tm.spread", {{"p", jsNumberText(std::round(s * 100))}}), "", [this, s] {
      spread = s;
      again();
    });
    b.dataset("act", "tm-spread");
    opts.append(b);
  }
  into.append(opts);
  into.append(el("p", "ed-muted", t("ed.tm.chosen", {{"n", static_cast<double>(chosen.size())}})));
  const size_t n = count(scope);
  const dom::El go = iconButton("ed-wide", "check", t("ed.tm.go", {{"n", static_cast<double>(n)}}), "", [this] { replaceAll(); });
  go.dataset("act", "tm-go");
  go.disabled(chosen.empty() || busy || (n == 0 && scope != "map"));
  into.append(go);
}

void TreesUi::panel(const dom::El& into) {
  Editor& ed = *host.editor;
  // (opened without a tree: the selected one, if it is one)
  if (!target && ed.selected && treeInfo(ed, *ed.selected)) target = ed.selected;
  const std::optional<Thing> tree = current();
  const std::optional<TreeInfo> info = tree ? treeInfo(ed, *tree) : std::nullopt;
  const dom::El head = el("div", "ed-row ed-tm-head");
  head.append(el("strong", "", t(all ? "ed.tm.titleAll" : "ed.tm.title")));
  const dom::El close = iconButton("ed-step ed-small", "close", "", t("ed.cancel"), [this] {
    if (host.openPanel) host.openPanel("");
  });
  close.dataset("act", "tm-close");
  head.append(close);
  into.append(head);
  if (!info) {
    into.append(el("p", "ed-muted", t("ed.tm.tapTree")));
    return;
  }
  into.append(el("p", "ed-muted", t("ed.tm.stock", {{"kind", t(treeKindKey(info->kind))}, {"h", jsNumberText(std::round(info->h * 10) / 10)}})));
  // one tree, or all like it
  const dom::El modes = el("div", "ed-choices ed-tm-modes");
  for (const bool a : {false, true}) {
    const dom::El b = iconButton(std::string("ed-choice") + (all == a ? " on" : ""), "", t(a ? "ed.tm.all" : "ed.tm.one"), "", [this, a] {
      all = a;
      again();
    });
    b.dataset("act", a ? "tm-mode-all" : "tm-mode-one");
    modes.append(b);
  }
  const dom::El ownB = iconButton(std::string("ed-choice") + (own ? " on" : ""), "", t("ed.tm.own"), "", [this] {
    own = !own;
    again();
  });
  ownB.dataset("act", "tm-own");
  modes.append(ownB);
  into.append(modes);
  if (all) allRows(into);
  if (!status.empty()) into.append(el("p", "ed-muted ed-tm-status", status));
  // a pasted link
  const dom::El row = el("div", "ed-row ed-t26-link");
  row.dataset("key", "link");
  const dom::El field = input(link, t("ed.t26.link.hint"), [this](const std::string& v) {
    link = v;
    if (!busy && parseLink(v).ok()) openLink(v).detach();
  });
  field.setAttribute("inputmode", "url");
  const dom::El paste = iconButton("ed-step", "paste", "", t("ed.t26.link.paste"), [this] { pasteLink().detach(); });
  paste.dataset("act", "tm-paste");
  paste.disabled(busy);
  row.append(field, paste);
  into.append(row);
  // the library: the last used first
  into.append(el("h4", "", t("ed.tm.mine")));
  const dom::El mine = el("div", "ed-tm-grid");
  std::vector<std::string> shown;
  for (const std::string& a : recent())
    if (std::find(shown.begin(), shown.end(), a) == shown.end()) shown.push_back(a);
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.kind == "model" && m.role.empty() && std::find(shown.begin(), shown.end(), m.id) == shown.end() && shown.size() < 40) shown.push_back(m.id);
  for (const std::string& a : shown) card(mine, a);
  if (shown.empty()) into.append(el("p", "ed-muted", t("ed.tm.mineNone")));
  else into.append(mine);
  // Poly Haven: the favourites, a category, words
  into.append(el("h4", "", t("ed.tm.ph")));
  const dom::El cats = el("div", "ed-choices ed-tm-cats");
  for (const auto& [c, key] : categories()) {
    const dom::El b = iconButton(std::string("ed-choice") + (category == c && query.empty() ? " on" : ""), "", t(key), "", [this, c] {
      category = c;
      query.clear();
      browse().detach();
      again();
    });
    b.dataset("act", "tm-cat");
    b.dataset("cat", c);
    cats.append(b);
  }
  into.append(cats);
  const dom::El search = el("div", "ed-row");
  const dom::El words = input(query, t("ed.tm.search"), [this](const std::string& v) { query = v; });
  const dom::El find = iconButton("ed-step", "goto", "", t("ed.ph.find"), [this] { browse().detach(); });
  find.dataset("act", "tm-search");
  search.append(words, find);
  into.append(search);
  const dom::El theirs = el("div", "ed-tm-grid");
  std::vector<std::string> slugs;
  for (const std::string& f : polyFavourites()) {
    if (f.rfind("models/", 0) != 0) continue;
    PolyHit h;
    h.slug = f.substr(7);
    h.name = polyName(h.slug);
    slugs.push_back(h.slug);
    polyCard(theirs, h);
  }
  if (hitsOf != category + "|" + query) browse().detach();
  for (const PolyHit& h : hits)
    if (std::find(slugs.begin(), slugs.end(), h.slug) == slugs.end()) {
      slugs.push_back(h.slug);
      polyCard(theirs, h);
    }
  into.append(theirs);
  if (host.openLimits) {
    const dom::El limits = iconButton("ed-choice", "", t("ed.tm.limits"), "", [this] { host.openLimits(); });
    limits.dataset("act", "tm-limits");
    into.append(limits);
  }
  into.append(el("p", "ed-muted ed-ph-credit", t("ed.ph.powered")));
}

}  // namespace fs::ed
