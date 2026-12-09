// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/signs.h"

#include <algorithm>

#include "core/geom.h"  // (2.6 lane x)
#include "editor/tools/object.h"
#include "platform/canvas.h"
#include "platform/plat.h"
#include "render/signart.h"
#include "ui/editor/icons.h"
#include "ui/editor/shell.h"

namespace fs::ed {

namespace {

using dom::el;

/** how many signs of the catalogue are shown at once (more: the search is to be narrowed) */
const size_t SHOWN = 48;

}  // namespace

SignUi::SignUi(Shell& shell) : shell_(shell) {}

SignUi::~SignUi() { *alive_ = false; }

Task<void> SignUi::load() {
  const std::shared_ptr<bool> alive = alive_;
  const plat::Response res = co_await plat::fetch(plat::locationBase() + "signs/manifest.json");
  if (!*alive || !res.ok()) co_return;
  Json manifest;
  if (!Json::parse(res.text(), manifest) || !manifest.isObject()) co_return;
  catalogue = SignCatalogue(manifest);
  shell_.refresh();
}

dom::El SignUi::picture(const std::string& code, int px) const {
  const SignEntry* e = catalogue.find(code);
  const auto [base, arg] = splitCode(code);
  // its graphic where it has one and shows nothing of its own; else drawn as the game draws it
  if (e && e->picture && arg.empty()) {
    const dom::El img = el("img", "ed-sign-pic");
    img.setAttribute("src", plat::locationBase() + signPictureUrl(code));
    img.setAttribute("alt", code);
    img.setAttribute("loading", "lazy");
    return img;
  }
  if (const std::optional<double> aspect = artAspect(code)) {
    const double a = std::clamp(*aspect, 0.25, 4.0);
    const int w = a >= 1 ? px : std::max(8, static_cast<int>(px * a));
    const int h = a >= 1 ? std::max(8, static_cast<int>(px / a)) : px;
    const Canvas canvas(w, h);
    if (const Ctx2D g = canvas.getContext2D()) drawSignArt(g, code, 0, 0, w, h);
    canvas.el().className("ed-sign-pic");
    return canvas.el();
  }
  // (a town's sign: black on yellow, as it stands at the road)
  const dom::El words = el("span", "ed-sign-pic ed-sign-words", arg.empty() ? base : arg.substr(0, arg.find('|')));
  return words;
}

void SignUi::chooseFor(const std::string& plate) {
  at_ = -1;
  back_ = false;
  pending_.clear();
  replacing = plate;
  choosing = true;
  if (!asked_) {
    asked_ = true;
    load().detach();
  }
  shell_.refresh();
}

// --- 2.6 lane x: "the signs along the selected roads" as a selection (docs/EDITOR.md 5.5) ---

std::vector<Thing> signsAlongRoads(const Editor& ed, double reach) {
  const PickWorld pw = ed.world();
  std::vector<const Edge*> roads;
  if (!pw.world) return {};
  for (const Thing& t : ed.all())
    if (t.kind == "edge" && t.ref.n >= 0)
      if (const Edge* e = pw.world->edges[t.ref.n]) roads.push_back(e);
  if (roads.empty()) return {};
  PickFilter only;
  only.objects = only.trees = only.roads = only.buildings = only.cars = false;
  return thingsInside(pw, only, [&](double x, double, double z) {
    for (const Edge* e : roads) {
      PolyProjection pr;
      projectOnPolyline(e->pl, x, z, pr);
      const double within = e->width / 2 + reach;
      if (pr.d2 <= within * within) return true;
    }
    return false;
  });
}

// --- 2.6 lane x: end ---

void SignUi::drawRoad(const dom::El& into) {
  // --- 2.6 lane x: the posts beside the selected road(s), selected in their place – to replace a plate on all of them, move or delete them ---
  {
    const size_t n = signsAlongRoads(*shell_.editor()).size();
    if (n > 0) {
      const dom::El pick = iconButton("ed-wide ed-road-signs-select", "kindSign", shell_.phrase("ed.x26.signs.along", {{"n", static_cast<double>(n)}}), "", [this] {
        Editor& e = *shell_.editor();
        std::vector<Thing> posts = signsAlongRoads(e);
        if (!posts.empty()) ::fs::ed::choose(e, std::move(posts));  // (the free function of editor/tools/object.h, not SignUi::choose)
      });
      pick.dataset("act", "signsAlong");
      into.append(pick);
    }
  }
  // --- 2.6 lane x: end ---
  const std::optional<RoadSigns> offer = roadSignOffer(*shell_.editor());
  if (!offer) return;
  const dom::El box = el("div", "ed-rule ed-road-signs");
  const dom::El b = iconButton("ed-wide ed-road-signs-apply", "kindSign", shell_.phrase("ed.road.signs", {{"n", static_cast<double>(offer->ops.size())}}), "", [this] { placeRoadSigns(*shell_.editor()); });
  b.dataset("act", "roadSigns");
  box.append(b, el("small", "ed-muted", shell_.phrase("ed.road.signs.hint")));
  into.append(box);
}

void SignUi::choose(int at, bool back) {
  at_ = at;
  back_ = back;
  replacing.clear();
  pending_.clear();
  // (first look: the catalogue opens whole – the search of the time before stayed and, with another group, found nothing)
  if (!choosing) query.clear();
  choosing = true;
  if (!asked_) {
    asked_ = true;
    load().detach();
  }
  shell_.refresh();
}

void SignUi::close() {
  choosing = false;
  pending_.clear();
  replacing.clear();
}

void SignUi::take(const std::string& code) {
  Editor& ed = *shell_.editor();
  const std::string base = splitCode(code).first;
  recent.erase(std::remove(recent.begin(), recent.end(), base), recent.end());
  recent.insert(recent.begin(), base);
  if (recent.size() > 12) recent.pop_back();
  const std::string from = replacing;
  close();
  // (several posts: the plate replaced on every one that carries it – one step)
  const bool done = !from.empty() ? replacePlate(ed, chosen(ed), from, code) : at_ >= 0 ? signReplacePlate(ed, at_, code, back_) : signAddPlate(ed, code, -1, back_);
  // (the same plate again: nothing changed, the post is shown as it is)
  if (!done) shell_.refresh();
}

void SignUi::drawPost(const dom::El& into) {
  Editor& ed = *shell_.editor();
  // (first look: the catalogue was fetched only when it was first opened – until then a post's plates were yellow
  // boxes named "Zeichen 205"; a post that is shown asks for it)
  if (!asked_) {
    asked_ = true;
    load().detach();
  }
  const bool two = signIsTwoSided(ed);
  const auto side = [&](bool back) {
    const std::vector<std::string> plates = signPlates(ed, back);
    const dom::El box = el("div", "ed-plates");
    box.dataset("side", back ? "back" : "front");
    if (two) box.append(el("small", "ed-muted", shell_.phrase(back ? "ed.signs.back" : "ed.signs.front")));
    for (size_t i = 0; i < plates.size(); i++) {
      const int at = static_cast<int>(i);
      const dom::El row = el("div", "ed-plate");
      const dom::El card = shell_.makeButton("ed-plate-card", "", "ed.signs.replace", [this, at, back] { choose(at, back); });
      card.append(picture(plates[i], 44), el("span", "", catalogue.title(plates[i])));
      const dom::El up = iconButton("ed-step", "up", "", shell_.phrase("ed.signs.up"), [this, at, back] { signMovePlate(*shell_.editor(), at, -1, back); });
      up.disabled(i == 0);
      const dom::El down = iconButton("ed-step", "down", "", shell_.phrase("ed.signs.down"), [this, at, back] { signMovePlate(*shell_.editor(), at, 1, back); });
      down.disabled(i + 1 == plates.size());
      row.append(card, up, down, iconButton("ed-step ed-danger", "delete", "", shell_.phrase("ed.signs.remove"), [this, at, back] { signRemovePlate(*shell_.editor(), at, back); }));
      box.append(row);
    }
    const dom::El more = iconButton("ed-wide ed-plate-add", "add", shell_.phrase("ed.signs.add"), "", [this, back] { choose(-1, back); });
    more.disabled(plates.size() >= 6);
    box.append(more);
    into.append(box);
  };
  side(false);
  if (two) side(true);
  const dom::El twoRow = el("div", "ed-line");
  twoRow.dataset("key", "b");
  twoRow.append(el("label", "", shell_.phrase("ed.signs.twoSided")), shell_.makeButton(std::string("ed-choice ed-tick") + (two ? " on" : ""), two ? "☑" : "☐", "", [this, two] { signTwoSided(*shell_.editor(), !two); }));
  into.append(twoRow);
  // the rule the sign stands for, where its road does not say so yet
  if (const std::optional<SignRule> rule = signRuleOffer(ed)) {
    const std::string road = rule->roadName.empty() ? shell_.phrase("ed.rule.thisRoad") : rule->roadName;
    const dom::El offer = el("div", "ed-rule");
    offer.append(el("small", "ed-muted", shell_.phrase("ed.rule.hint")),
                 shell_.makeButton("ed-wide ed-rule-apply", shell_.phrase("ed.rule." + rule->kind, {{"road", road}, {"n", rule->number}}), "", [this, r = *rule] { signApplyRule(*shell_.editor(), r); }));
    into.append(offer);
  }
}

void SignUi::drawValue(const dom::El& into) {
  const SignEntry* e = catalogue.find(pending_);
  if (!e) return;
  const dom::El head = el("div", "ed-head");
  head.append(picture(pending_, 44), el("strong", "", e->title), iconButton("ed-small", "close", "", shell_.phrase("ed.cancel"), [this] {
                pending_.clear();
                shell_.refresh();
              }));
  into.append(head);
  if (!e->values.empty()) {
    const dom::El chips = el("div", "ed-choices");
    for (const std::string& v : e->values) chips.append(shell_.makeButton("ed-choice", v, "", [this, v] { take(signCode(pending_, v)); }));
    into.append(chips);
  }
  const dom::El row = el("div", "ed-row ed-sign-value");
  const dom::El first = el("input", "ed-text");
  first.type("text");
  first.placeholder(shell_.phrase("ed.signs.value"));
  first.setAttribute("maxlength", "40");
  const dom::El second = el("input", "ed-text");
  second.type("text");
  second.placeholder(shell_.phrase("ed.signs.line2"));
  second.setAttribute("maxlength", "40");
  for (const dom::El& input : {first, second}) {
    input.onpointerdown([](dom::Event& ev) { ev.stopPropagation(); });
    // (keys typed here are words, not the game's keys)
    input.on("keydown", [](dom::Event& ev) { ev.stopPropagation(); });
  }
  row.append(first);
  const bool lines = e->value == SignValue::Text && e->code != "401" && e->code != "405" && e->code != "406" && e->code != "410" && e->code != "437";
  if (lines) row.append(second);
  row.append(shell_.makeButton("ed-done", shell_.phrase("ed.signs.ok"), "", [this, first, second, lines] {
    std::string v = first.value();
    if (lines && !second.value().empty()) v += "|" + second.value();
    take(signCode(pending_, v));
  }));
  into.append(row);
}

void SignUi::drawCatalogue(const dom::El& into) {
  if (!pending_.empty()) {
    drawValue(into);
    return;
  }
  const dom::El head = el("div", "ed-head");
  head.append(el("strong", "", replacing.empty() ? shell_.phrase("ed.signs.title") : shell_.phrase("ed.plates.with", {{"plate", replacing}})), iconButton("ed-small", "close", "", shell_.phrase("ed.cancel"), [this] {
                close();
                shell_.refresh();
              }));
  into.append(head);
  const dom::El search = el("input", "ed-text ed-sign-search");
  search.type("search");
  search.placeholder(shell_.phrase("ed.signs.search"));
  search.value(query);
  search.onpointerdown([](dom::Event& ev) { ev.stopPropagation(); });
  search.on("keydown", [](dom::Event& ev) { ev.stopPropagation(); });
  // (the list follows the words as they are typed; the field itself stays, so the keyboard does)
  const dom::El grid = el("div", "ed-sign-grid");
  const auto fill = [this, grid] {
    grid.replaceChildren();
    std::vector<const SignEntry*> found;
    if (group == "recent" && query.empty()) {
      for (const std::string& code : recent)
        if (const SignEntry* e = catalogue.find(code)) found.push_back(e);
    } else {
      found = catalogue.search(query, group == "recent" ? std::string() : group);
    }
    for (size_t i = 0; i < found.size() && i < SHOWN; i++) {
      const SignEntry* e = found[i];
      const std::string code = e->code;
      const bool asks = e->value != SignValue::None;
      const dom::El b = shell_.makeButton("ed-sign", "", "", [this, code, asks] {
        if (asks) {
          pending_ = code;
          shell_.refresh();
        } else take(code);
      });
      b.title(e->title);
      b.setAttribute("aria-label", e->code + " " + e->title);
      b.dataset("code", e->code);
      b.append(picture(e->code, 56), el("small", "", e->code), el("span", "", e->title));
      grid.append(b);
    }
    if (found.empty()) grid.append(el("p", "ed-muted", shell_.phrase("ed.signs.none")));
    else if (found.size() > SHOWN) grid.append(el("p", "ed-muted", shell_.phrase("ed.signs.more")));
  };
  search.on("input", [this, search, fill](dom::Event&) {
    query = search.value();
    fill();
  });
  into.append(search);
  const dom::El chips = el("div", "ed-choices ed-sign-groups");
  const auto chip = [&](const std::string& id, const std::string& label) {
    const dom::El b = shell_.makeButton(std::string("ed-choice") + (group == id ? " on" : ""), shell_.phrase(label), "", [this, id] {
      group = id;
      shell_.refresh();
    });
    b.dataset("group", id);
    chips.append(b);
  };
  chip("", "ed.signs.all");
  if (!recent.empty()) chip("recent", "ed.signs.recent");
  for (const SignGroup& g : signGroups()) chip(g.id, g.label);
  into.append(chips);
  fill();
  into.append(grid);
}

}  // namespace fs::ed
