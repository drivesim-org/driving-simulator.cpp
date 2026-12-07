// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/pattern.h"

#include <algorithm>

#include "editor/tools/pattern.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {
using dom::el;
}  // namespace

PatternsUi::PatternsUi(PatternHost h) : host(std::move(h)) {}

void PatternsUi::stampRow(const dom::El& into, const std::vector<Thing>& things) {
  const std::vector<Clip> clips = stampClips(things);
  if (clips.empty()) return;
  if (!naming) {
    const dom::El b = iconButton("ed-wide", "stamp", t("ed.stamp.keep"), "", [this] {
      naming = true;
      again();
    });
    b.dataset("act", "stampKeep");
    into.append(b);
    return;
  }
  // a name (the only place here that needs the keyboard), then kept
  const dom::El row = el("div", "ed-row ed-stamp-name");
  const dom::El input = el("input", "ed-text");
  input.type("text");
  input.setAttribute("maxlength", "60");
  input.value(t("ed.stamp.name", {{"n", static_cast<double>(stamps().size() + 1)}}));
  input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  const dom::El save = iconButton("ed-wide", "tickOn", t("ed.stamp.save"), "", [this, input, clips] {
    const std::string name = input.value();
    naming = false;
    const bool kept = saveStamp(name, clips);
    if (host.say) host.say(t(kept ? "ed.stamp.saved" : "ed.stamp.notSaved", {{"name", name}}));
    again();
  });
  save.dataset("act", "stampSave");
  const dom::El no = iconButton("ed-step", "close", "", t("ed.cancel"), [this] {
    naming = false;
    again();
  });
  row.append(input, save, no);
  into.append(row);
}

void PatternsUi::many(const dom::El& into, const std::vector<Thing>& things) {
  Editor& ed = *host.editor;
  const dom::El box = el("div", "ed-patterns");
  // mirror: across the road they stand at, or the north–south line through their middle
  {
    bool road = false;
    mirrorAxis(ed, things, road);
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "mirror");
    row.append(el("label", "", t(road ? "ed.mirror.road" : "ed.mirror.line")));
    const dom::El set = el("div", "ed-choices");
    for (const bool copy : {false, true}) {
      const dom::El b = iconButton("ed-choice", "mirror", t(copy ? "ed.mirror.copy" : "ed.mirror.move"), "", [this, copy] {
        Editor& e = *host.editor;
        const std::vector<Thing> all = chosen(e);
        bool onRoad = false;
        const std::array<double, 4> ax = mirrorAxis(e, all, onRoad);
        if (!mirrorThings(e, all, ax[0], ax[1], ax[2], ax[3], copy)) again();
      });
      b.dataset("act", copy ? "mirrorCopy" : "mirror");
      set.append(b);
    }
    row.append(set);
    box.append(row);
  }
  // a building's facade onto the others
  {
    size_t buildings = 0;
    for (const Thing& th : things) buildings += th.kind == "building" ? 1 : 0;
    if (buildings >= 2 && ed.selected && ed.selected->kind == "building") {
      const dom::El b = iconButton("ed-wide", "kindBuilding", t("ed.facade.copy", {{"n", static_cast<double>(buildings - 1)}}), "", [this] {
        Editor& e = *host.editor;
        if (!e.selected) return;
        const Thing from = *e.selected;
        if (!copyFacade(e, from, chosen(e))) {
          if (host.say) host.say(t("ed.facade.none"));
          again();
        }
      });
      b.dataset("act", "facadeCopy");
      box.append(b);
    }
  }
  stampRow(box, things);
  into.append(box);
}

void PatternsUi::one(const dom::El& into) {
  Editor& ed = *host.editor;
  if (!ed.selected) return;
  stampRow(into, {*ed.selected});
}

void PatternsUi::roadExtra(const dom::El& into, const Thing& thing) {
  Editor& ed = *host.editor;
  if (thing.kind != "edge" || ed.others.empty()) return;
  size_t roads = 0;
  for (const Thing& o : ed.others) roads += o.kind == "edge" ? 1 : 0;
  if (!roads) return;
  const dom::El b = iconButton("ed-wide", "section", t("ed.section.copy", {{"n", static_cast<double>(roads)}}), "", [this] {
    if (!copySection(*host.editor)) {
      if (host.say) host.say(t("ed.section.same"));
      again();
    }
  });
  b.dataset("act", "sectionCopy");
  into.append(b);
}

void PatternsUi::addTiles(const dom::El& grid, const std::function<void()>& close) {
  for (const Stamp& s : stamps()) {
    const std::vector<Clip> clips = s.clips;
    const dom::El b = iconButton("ed-kind", "stamp", s.name, t("ed.stamp.put"), [this, clips, close] {
      if (close) close();
      if (host.paste) host.paste(clips);
    });
    b.dataset("kind", "stamp");
    grid.append(b);
  }
}

void PatternsUi::panel(const dom::El& into) {
  into.append(el("h3", "", t("ed.stamp.title")));
  const std::vector<Stamp> all = stamps();
  into.append(el("p", "ed-muted", t(all.empty() ? "ed.stamp.none" : "ed.stamp.hint")));
  const dom::El list = el("div", "ed-list");
  for (const Stamp& s : all) {
    const dom::El row = el("div", "ed-hidden-row ed-stamp-row");
    const std::vector<Clip> clips = s.clips;
    const std::string name = s.name;
    const dom::El put = iconButton("ed-wide ed-list-row", "stamp", s.name + " · " + std::to_string(s.clips.size()), t("ed.stamp.put"), [this, clips] {
      if (host.paste) host.paste(clips);
    });
    put.dataset("act", "stampPut");
    const dom::El del = iconButton("ed-step ed-danger", "delete", "", t("ed.stamp.delete"), [this, name] {
      deleteStamp(name);
      again();
    });
    del.dataset("act", "stampDelete");
    row.append(put, del);
    list.append(row);
  }
  into.append(list);
}

}  // namespace fs::ed
