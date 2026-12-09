// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/surface.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/tools/asset.h"
#include "ui/editor/assets.h"
#include "ui/editor/icons.h"

namespace fs::ed {

using dom::el;

SurfaceUi::SurfaceUi(SurfaceHost h) : host(std::move(h)) {}

void SurfaceUi::cancel() {
  tool.clear();
  asset.clear();
}

std::string SurfaceUi::partName(const std::string& part) const {
  if (part == "m:*") return t("ed.t26.part.model");
  if (part.rfind("m:", 0) == 0) return part.substr(2);
  return t("ed.t26.part." + part);
}

void SurfaceUi::extra(const dom::El& into, const Thing& thing) {
  Editor& ed = *host.editor;
  const std::vector<std::string> parts = surfaceParts(ed, thing);
  if (parts.empty()) return;
  const dom::El box = el("div", "ed-box ed-t26-surface");
  box.append(el("h4", "", t("ed.t26.surf.title")));
  box.append(el("p", "ed-muted", t(thing.kind == "object" ? "ed.t26.surf.aboutModel" : thing.kind == "area" ? "ed.t26.surf.aboutArea" : "ed.t26.surf.about")));
  for (const std::string& part : parts) {
    const std::optional<SurfaceNow> now = surfaceNow(ed, thing, part);
    const patch::AssetMeta* m = now ? patch::Assets::get().meta(now->asset) : nullptr;
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "tex-" + part);
    row.append(el("label", "", partName(part)));
    const dom::El set = el("div", "ed-choices");
    const dom::El pick = iconButton(std::string("ed-choice") + (now ? " on" : ""), "brush", now ? (m ? m->name : now->asset) : t("ed.t26.surf.choose"), now ? t("ed.t26.surf.other") : "", [this, thing, part, now] {
      if (!host.assets) return;
      const double metres = now ? now->m : 0, turn = now ? now->r : 0;
      host.assets->pick([this, thing, part, metres, turn](const std::string& id) {
        const bool ok = setSurface(*host.editor, thing, part, id, metres, turn);
        done(ok, part);
      });
    });
    pick.dataset("act", "surf-pick");
    pick.dataset("part", part);
    set.append(pick);
    if (now) {
      const dom::El off = iconButton("ed-step", "delete", "", t("ed.t26.surf.off"), [this, thing, part] {
        setSurface(*host.editor, thing, part, "");
        again();
      });
      off.dataset("act", "surf-off");
      off.dataset("part", part);
      set.append(off);
    }
    row.append(set);
    box.append(row);
    if (!now || thing.kind == "object") continue;
    // how large the picture lies, and how it is turned
    const double metres = now->m > 0 ? now->m : m && m->tile > 0 ? m->tile : 3;
    const std::string id = now->asset;
    const double turn = now->r;
    const dom::El size = el("div", "ed-row");
    size.dataset("key", "texm-" + part);
    const dom::El ctl = el("div", "ed-ctl");
    const auto by = [this, thing, part, id, metres, turn](double f) {
      setSurface(*host.editor, thing, part, id, std::clamp(std::round(metres * f * 100) / 100, 0.1, 200.0), turn);
      again();
    };
    const dom::El less = iconButton("ed-step", "", "−", t("ed.asset.tileLess"), [by] { by(1 / 1.25); });
    less.dataset("act", "surf-less");
    less.dataset("part", part);
    const dom::El more = iconButton("ed-step", "", "+", t("ed.asset.tileMore"), [by] { by(1.25); });
    more.dataset("act", "surf-more");
    more.dataset("part", part);
    const dom::El turned = iconButton("ed-step", "rotate", "", t("ed.t26.surf.turn"), [this, thing, part, id, metres, turn] {
      setSurface(*host.editor, thing, part, id, metres, std::fmod(turn + 45, 360));
      again();
    });
    turned.dataset("act", "surf-turn");
    turned.dataset("part", part);
    ctl.append(less, el("output", "", jsNumberText(metres) + " m · " + jsNumberText(turn) + "°"), more, turned);
    size.append(el("label", "", t("ed.asset.tile")), ctl);
    box.append(size);
  }
  into.append(box);
}

void SurfaceUi::done(bool ok, const std::string& part) {
  if (host.say) host.say(ok ? t("ed.t26.surf.done", {{"part", partName(part)}}) : t("ed.t26.surf.not"));
  again();
}

void SurfaceUi::put(const std::string& id) {
  const patch::AssetMeta* m = patch::Assets::get().meta(id);
  if (!m || m->kind != "texture") return;
  tool = "put";
  asset = id;
  again();
}

bool SurfaceUi::tapped(double x, double y, double z) {
  if (tool != "put" || asset.empty()) return false;
  Editor& ed = *host.editor;
  const std::string id = asset;
  cancel();
  // what lies there: looked at straight from above
  ed.tap(Vector3(x, y + 60, z), Vector3(0, -1, 0));
  if (ed.selected && ed.selected->kind == "building") {
    done(setBuildingPicture(ed, false, id), "walls");
    return true;
  }
  if (ed.selected) {
    const Thing thing = *ed.selected;
    const std::vector<std::string> parts = surfaceParts(ed, thing);
    if (!parts.empty()) {
      // (a road: its carriageway; an area: every paved surface in it and the ground; a model: all its materials)
      const std::string part = thing.kind == "area" ? "both" : parts[0];
      done(setSurface(ed, thing, part, id), part);
      return true;
    }
  }
  // an area the player drew round the place (the smallest; not one a road's picture made): its ground and what is paved in it
  for (const patch::AreaRule& a : ed.areas()) {
    if (a.p != ed.areaAt(x, z) || !a.mine || !a.rule.at("tex").at("of").asStr().empty()) continue;
    if (!ed.selectArea(a.p) || !ed.selected) break;
    const Thing thing = *ed.selected;
    done(setSurface(ed, thing, "both", id), "both");
    return true;
  }
  // the bare ground: a square of the picture, an area like any other
  done(addSurface(ed, surfaceSquare(x, z, square), "ground", id), "ground");
  return true;
}

void SurfaceUi::toolBar(const dom::El& into) {
  if (tool != "put") return;
  Editor& ed = *host.editor;
  const patch::AssetMeta* m = patch::Assets::get().meta(asset);
  const dom::El bar = el("div", "ed-row ed-toolbar ed-t26-surftool");
  bar.append(el("span", "", t("ed.t26.surf.tap", {{"name", m ? m->name : asset}})));
  // the selection's parts, one tap each
  if (ed.selected) {
    const Thing thing = *ed.selected;
    const std::vector<std::string> parts = surfaceParts(ed, thing);
    const dom::El set = el("div", "ed-choices");
    for (size_t i = 0; i < parts.size() && i < 6; i++) {
      const std::string part = parts[i];
      const dom::El b = iconButton("ed-choice ed-small", "", partName(part), t("ed.t26.surf.onSelection"), [this, thing, part] {
        const std::string id = asset;
        cancel();
        done(setSurface(*host.editor, thing, part, id), part);
      });
      b.dataset("act", "surf-on");
      b.dataset("part", part);
      set.append(b);
    }
    if (thing.kind == "building")
      for (const char* where : {"walls", "roof"}) {
        const bool roof = std::string(where) == "roof";
        const dom::El b = iconButton("ed-choice ed-small", "", t(std::string("ed.asset.on.") + where), t("ed.t26.surf.onSelection"), [this, roof] {
          const std::string id = asset;
          cancel();
          done(setBuildingPicture(*host.editor, roof, id), roof ? "roof" : "walls");
        });
        b.dataset("act", std::string("surf-on-") + where);
        set.append(b);
      }
    bar.append(set);
  }
  const dom::El less = iconButton("ed-step", "", "−", t("ed.t26.surf.squareLess"), [this] {
    square = std::max(2.0, square / 1.5);
    again();
  });
  less.dataset("act", "surf-square-less");
  const dom::El more = iconButton("ed-step", "", "+", t("ed.t26.surf.squareMore"), [this] {
    square = std::min(200.0, square * 1.5);
    again();
  });
  more.dataset("act", "surf-square-more");
  const dom::El no = iconButton("ed-step", "close", "", t("ed.cancel"), [this] {
    cancel();
    again();
  });
  no.dataset("act", "surf-cancel");
  bar.append(less, el("output", "", jsNumberText(std::round(square)) + " m"), more, no);
  into.append(bar);
}

}  // namespace fs::ed
