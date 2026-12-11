// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/surface.h"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "core/js.h"
#include "editor/tools/asset.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/facade.h"
#include "editor/tools/look.h"
#include "editor/tools/object.h"
#include "editor/tools/treemodel.h"  // (2.6.13 lane trees)
#include "patch/arearules.h"
#include "render/skinmat.h"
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
  if (part == "wall") return t("ed.kind.wall");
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
    const dom::El reroll = iconButton("ed-step", "brush", t("ed.t26.surf.reroll"), t("ed.t26.surf.rerollTip"), [this, thing, part] {
      cropSeq = cropSeq * 1664525u + 1013904223u;
      rerollSurfaceCrop(*host.editor, thing, part, cropSeq ? cropSeq : 1u);
      again();
    });
    reroll.dataset("act", "surf-reroll");
    reroll.dataset("part", part);
    ctl.append(less, el("output", "", jsNumberText(metres) + " m · " + jsNumberText(turn) + "°"), more, turned, reroll);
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
  // (2.8.0) Patch piece mode: place 1 or several draped sub-rect texture fragments directly at (x, z) — even on roads/sidewalks!
  if (patchMode) {
    cropSeq = cropSeq * 1664525u + 1013904223u;
    const uint32_t seed = cropSeq ? cropSeq : 1u;
    bool ok = false;
    if (patchCount > 1) {
      const double spread = std::max(square * 1.4, square * std::sqrt(static_cast<double>(patchCount)) * 0.75);
      ok = scatterSurfacePatches(ed, x, z, square, patchCount, spread, id, 0, seed) > 0;
    } else if (randomCrop) {
      uint32_t r = seed;
      const auto next01 = [&]() {
        r ^= r << 13;
        r ^= r >> 17;
        r ^= r << 5;
        return static_cast<double>(r & 0x00ffffffu) / static_cast<double>(0x01000000u);
      };
      ok = addSurfacePatch(ed, surfaceSquare(x, z, square), id, 0, std::round(next01() * 360.0), next01(), next01());
    } else {
      ok = addSurfacePatch(ed, surfaceSquare(x, z, square), id, 0, 0, 0, 0);
    }
    // Keep patch tool armed when scattering/stamping so multiple patches can be placed rapidly (cancel closes it)
    done(ok, "both");
    return true;
  }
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
  // the bare ground: a square of the picture (uses draped patch if < 2 m or random crop is on)
  if (square < 2.0 || randomCrop) {
    cropSeq = cropSeq * 1664525u + 1013904223u;
    uint32_t r = cropSeq ? cropSeq : 1u;
    const auto next01 = [&]() {
      r ^= r << 13;
      r ^= r >> 17;
      r ^= r << 5;
      return static_cast<double>(r & 0x00ffffffu) / static_cast<double>(0x01000000u);
    };
    done(addSurfacePatch(ed, surfaceSquare(x, z, square), id, 0, 0, randomCrop ? next01() : 0.0, randomCrop ? next01() : 0.0), "ground");
  } else {
    done(addSurface(ed, surfaceSquare(x, z, square), "ground", id), "ground");
  }
  return true;
}

void SurfaceUi::toolBar(const dom::El& into) {
  if (dress && tool != "put") dressBar(into);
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
  const dom::El patchBtn = iconButton(std::string("ed-choice ed-small") + (patchMode ? " on" : ""), "", t("ed.t26.surf.patchMode"), t("ed.t26.surf.patchModeTip"), [this] {
    patchMode = !patchMode;
    if (patchMode && square > 2.0) square = 0.4;
    again();
  });
  patchBtn.dataset("act", "surf-patch-mode");
  const dom::El cropBtn = iconButton(std::string("ed-choice ed-small") + (randomCrop ? " on" : ""), "", t("ed.t26.surf.randomCrop"), "", [this] {
    randomCrop = !randomCrop;
    again();
  });
  cropBtn.dataset("act", "surf-random-crop");
  const dom::El cm40 = iconButton(std::string("ed-choice ed-small") + (std::abs(square - 0.4) < 0.02 ? " on" : ""), "", "40 cm", "", [this] {
    square = 0.4;
    patchMode = true;
    again();
  });
  cm40.dataset("act", "surf-40cm");
  const dom::El cntBtn = iconButton("ed-choice ed-small", "", t("ed.t26.surf.pieces", {{"n", static_cast<double>(patchCount)}}), "", [this] {
    patchCount = patchCount == 1 ? 3 : patchCount == 3 ? 5 : patchCount == 5 ? 8 : 1;
    if (patchCount > 1) patchMode = true;
    again();
  });
  cntBtn.dataset("act", "surf-patch-count");
  const dom::El less = iconButton("ed-step", "", "−", t("ed.t26.surf.squareLess"), [this] {
    square = square <= 0.2 ? 0.1 : square <= 1.0 ? std::round((square - 0.1) * 10.0) / 10.0 : std::max(0.1, std::round((square / 1.5) * 10.0) / 10.0);
    again();
  });
  less.dataset("act", "surf-square-less");
  const dom::El more = iconButton("ed-step", "", "+", t("ed.t26.surf.squareMore"), [this] {
    square = square < 1.0 ? std::round((square + 0.1) * 10.0) / 10.0 : std::min(200.0, std::round((square * 1.5) * 10.0) / 10.0);
    again();
  });
  more.dataset("act", "surf-square-more");
  const dom::El no = iconButton("ed-step", "close", "", t("ed.cancel"), [this] {
    cancel();
    again();
  });
  no.dataset("act", "surf-cancel");
  const std::string szLabel = square < 1.0 ? (std::to_string(static_cast<int>(std::lround(square * 100.0))) + " cm") : (jsNumberText(std::round(square * 10.0) / 10.0) + " m");
  bar.append(patchBtn, cropBtn, cm40, cntBtn, less, el("output", "", szLabel), more, no);
  into.append(bar);
}

// --- 2.6 lane t (request 16): "Quick look" ---

namespace {

inline constexpr const char* RECENT_KEY = "fahrsim2.editor.dress.recent";

// --- 2.6 fix (the look check: a house and a road were offered the same pictures – corrugated iron and roof tiles
// for a road): the library's pictures by what they are for ---

/** what a target of Quick look takes ('road', 'walk', 'kerb', 'ground', 'wall', 'roof'), by the words its offers are asked with */
std::string targetOf(const std::string& words) {
  if (words == "asphalt") return "road";
  if (words == "pavement") return "walk";
  if (words == "concrete") return "kerb";
  if (words == "wall") return "wall";
  if (words == "roof") return "roof";
  return "ground";
}

/** the uses of the Poly Haven look's table that suit a target */
bool useFits(const std::string& use, const std::string& target) {
  static const std::unordered_map<std::string, std::vector<std::string>> USES{
      {"road", {"ground.asphalt", "ground.asphaltOld", "ground.concrete", "ground.paving", "ground.bay", "ground.sett"}},
      {"walk", {"ground.sidewalk", "ground.cycle", "ground.paving", "ground.bay", "ground.sett", "ground.concrete"}},
      {"kerb", {"ground.kerb", "ground.concrete"}},
      {"ground", {"ground.verge", "ground.grass", "ground.dirt", "ground.path", "ground.gravel", "terrain.grass", "terrain.soil"}},
      {"wall", {"buildings.brick", "buildings.plaster", "buildings.concrete"}},
      {"roof", {"buildings.roofTiles", "buildings.roofFlat", "buildings.roofMetal"}},
  };
  const auto it = USES.find(target);
  return it != USES.end() && std::find(it->second.begin(), it->second.end(), use) != it->second.end();
}

/** the words in a picture's name or source that say what it is for */
const std::vector<std::pair<std::string, std::vector<std::string>>>& keywords() {
  static const auto* words = new std::vector<std::pair<std::string, std::vector<std::string>>>{
      {"road", {"asphalt", "tarmac", "road", "cobble", "sett", "paving", "pavers", "brick_pavement", "brick pavement"}},
      {"walk", {"pavement", "paving", "pavers", "sidewalk", "slab", "floor", "tiles", "cobble"}},
      {"kerb", {"kerb", "curb", "granite", "concrete"}},
      {"ground", {"grass", "lawn", "meadow", "soil", "dirt", "mud", "ground", "gravel", "sand", "leaves", "leafy", "moss", "forest", "forrest", "terrain", "trail"}},
      {"wall", {"plaster", "stucco", "render", "brick", "wall", "wood", "plank", "timber", "siding", "cladding", "concrete", "stone"}},
      {"roof", {"roof", "slate", "shingle", "corrugated", "thatch", "reed", "bitumen"}},
  };
  return *words;
}

}  // namespace

bool textureFits(const patch::AssetMeta& m, const std::string& words) {
  const std::string target = targetOf(words);
  // (one of the look's textures: what its table uses it for)
  if (m.from.rfind("polyhaven:", 0) == 0) {
    // (by the part of the table: "concrete" is a ground's and a wall's)
    const std::string slug = m.from.substr(10);
    const LookData& table = lookTable();
    std::vector<std::string> uses;
    for (const auto& [part, map] : {std::pair<const char*, const std::map<std::string, std::string>*>{"ground.", &table.ground}, {"terrain.", &table.terrain}, {"buildings.", &table.buildings}})
      for (const auto& [use, s] : *map)
        if (s == slug) uses.push_back(part + use);
    if (!uses.empty()) return std::any_of(uses.begin(), uses.end(), [&](const std::string& u) { return useFits(u, target); });
  }
  std::string text = m.name + " " + m.from;
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  // (a brick is a wall's, not a road's – a brick pavement is a road's: the longer words first)
  if (text.find("pavement") != std::string::npos || text.find("paving") != std::string::npos || text.find("pavers") != std::string::npos) return target == "road" || target == "walk";
  bool any = false;
  for (const auto& [t, list] : keywords())
    for (const std::string& k : list)
      if (text.find(k) != std::string::npos) {
        if (t == target) return true;
        any = true;
      }
  // (a picture of the player's own whose name says nothing: offered for anything)
  return !any;
}
// --- 2.6 fix: end ---

void SurfaceUi::setDressLock(bool locked) {
  dressLock = locked;
  if (host.lockView) host.lockView(dress && dressLock);
  again();
}

void SurfaceUi::setDress(bool on) {
  dress = on;
  if (host.lockView) host.lockView(on && dressLock);
  dressStatus.clear();
  dressSteps = 0;
  if (on) cancel();
  again();
}

std::vector<std::string> SurfaceUi::dressRecent() const {
  std::vector<std::string> out;
  const std::optional<std::string> text = plat::localStorage().getItem(RECENT_KEY);
  Json j;
  if (!text || !Json::parse(*text, j) || !j.isArray()) return out;
  for (const Json& e : j.array)
    if (e.isString() && patch::Assets::get().meta(e.str) && out.size() < 12) out.push_back(e.str);
  return out;
}

void SurfaceUi::remember(const std::string& asset) {
  std::vector<std::string> all = dressRecent();
  std::erase(all, asset);
  all.insert(all.begin(), asset);
  if (all.size() > 12) all.resize(12);
  Json j = Json::makeArray();
  for (const std::string& a : all) j.push(Json(a));
  plat::localStorage().setItem(RECENT_KEY, j.stringify());
  dressLast = asset;
}

std::vector<std::string> SurfaceUi::dressParts(const Thing& thing) const {
  if (!thing.editable()) return {};
  // (a house: all its walls, the one wall that was tapped – lane B's per-wall materials –, its roof)
  if (thing.kind == "building") return {"walls", "wall", "roof"};
  if (thing.kind == "tree") return {"model"};
  if (thing.kind == "object") return {"model"};
  std::vector<std::string> parts = surfaceParts(*host.editor, thing);
  // (the mode's choices: the single surfaces – "everything" is the inspector's)
  std::erase_if(parts, [](const std::string& p) { return p == "all" || p == "both"; });
  return parts;
}

std::pair<std::string, std::string> SurfaceUi::dressQuery(const Thing& thing, const std::string& part) const {
  if (part == "model") {
    if (thing.kind == "tree") return {"models", "tree"};
    const std::string k = thing.record.at("k").asStr();
    return {"models", k == "lamp" ? "lamp" : k == "bench" ? "bench" : k == "bin" ? "bin" : k == "bollard" ? "bollard" : k == "bus_stop" ? "bench" : "street"};
  }
  if (part == "walls" || part == "wall") return {"textures", "wall"};
  if (part == "roof") return {"textures", "roof"};
  if (part == "road") return {"textures", "asphalt"};
  if (part == "walk") return {"textures", "pavement"};
  if (part == "kerb") return {"textures", "concrete"};
  if (part == "verge") return {"textures", "grass"};
  return {"textures", "ground"};
}

bool SurfaceUi::dressApply(const Thing& thing, const std::string& part, const std::string& asset) {
  Editor& ed = *host.editor;
  const patch::AssetMeta* m = patch::Assets::get().meta(asset);
  if (!m) return false;
  bool ok = false;
  int steps = 1;
  if (part == "model") {
    if (m->kind != "model") return false;
    if (thing.kind == "tree" || (thing.kind == "object" && treeInfo(ed, thing))) {
      // a tree becomes a thing drawn with the model, where it stood – (2.6.13 lane trees) one step, its turn and height
      // kept, drawn with the trees and back to the stock tree from its sheet (editor/tools/treemodel.h)
      ok = replaceTree(ed, thing, asset);
    } else ok = setModel(ed, {thing}, asset);
  } else if (m->kind != "texture") {
    return false;
  } else if (part == "wall") {
    // the wall that was tapped (the thing is where the tap met the house): its own material, the others as they are
    ed.select(thing);
    const long wall = wallAt(ed, thing.x, thing.z);
    WallMaterial with;
    with.wt = asset;
    ok = wall >= 0 && paintWall(ed, static_cast<size_t>(wall), "wall", with);
  } else if (part == "walls" || part == "roof") {
    ed.select(thing);
    ok = setBuildingPicture(ed, part == "roof", asset);
  } else {
    ok = setSurface(ed, thing, part, asset);
  }
  if (ok) {
    dressSteps = steps;
    remember(asset);
  }
  return ok;
}

int SurfaceUi::dressAll(const Thing& thing, const std::string& part, const std::string& asset) {
  Editor& ed = *host.editor;
  std::vector<Thing> like;
  if (thing.kind == "edge") {
    // the whole street of its name (to the next junctions where it has none)
    ed.select(thing);
    ed.selectConnected(true);
    like = ed.all();
  } else if (thing.kind == "building" && part == "wall") {
    // every other wall of this house as the wall that was tapped (lane B's "All walls like this one")
    ed.select(thing);
    const long wall = wallAt(ed, thing.x, thing.z);
    if (wall < 0) return 0;
    dressApply(thing, part, asset);
    ed.select(thing);
    const bool all = paintAllWalls(ed, static_cast<size_t>(wall));
    if (all) dressSteps += 1;
    return all ? 1 : 0;
  } else if (thing.kind == "building") {
    // the houses like it: the same kind of wall (for the walls) or of roof (for the roof), within 300 m
    ed.select(thing);
    const std::optional<BuildingSpec> mine = buildingNow(ed);
    const PickWorld w = ed.world();
    if (w.tiles && mine)
      for (const auto& [key, tile] : w.tiles->tiles)
        for (size_t i = 0; i < buildingCount(*tile) && like.size() < 300; i++) {
          double mx = 0, mz = 0;
          const std::vector<double> ring = buildingRing(*tile, i);
          if (ring.size() < 6) continue;
          patch::ringMiddle(ring, mx, mz);
          if (std::hypot(mx - thing.x, mz - thing.z) > 300) continue;
          Thing t = buildingThing(*tile, i, mx, thing.y, mz);
          if (!t.editable()) continue;
          ed.select(t);
          const std::optional<BuildingSpec> its = buildingNow(ed);
          if (!its || (part == "roof" ? its->roof != mine->roof || its->rs != mine->rs : its->st != mine->st)) continue;
          like.push_back(std::move(t));
        }
  } else {
    like = thingsLike(ed.world(), thing);
  }
  int n = 0, steps = 0;
  for (const Thing& t : like) {
    if (!dressApply(t, part, asset)) continue;
    n++;
    steps += dressSteps;
  }
  dressSteps = steps;
  ed.select(thing);
  return n;
}

Task<void> SurfaceUi::dressOffers(std::string type, std::string words) {
  const std::weak_ptr<bool> alive = alive_;
  const std::string key = type + "/" + words;
  if (dressHits.count(key) || dressBusy == key) co_return;
  dressBusy = key;
  PolyQuery q;
  q.type = type;
  q.words = words;
  q.per = 10;
  PolyPage page = co_await polyBrowse(q);
  if (alive.expired()) co_return;
  if (dressBusy == key) dressBusy.clear();
  // (no answer: asked again with the next tap – not kept as "nothing")
  if (page.why != "ed.ph.offline") dressHits[key] = std::move(page.hits);
  else dressStatus = t("ed.ph.offline");
  again();
}

Task<void> SurfaceUi::dressImport(Thing thing, std::string part, std::string type, std::string slug, bool all) {
  const std::weak_ptr<bool> alive = alive_;
  const bool phone = host.phone && host.phone();
  // (one of theirs that is in the library already: no second download)
  std::string asset;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.from == "polyhaven:" + slug && patch::Assets::get().bytes(m.id)) asset = m.id;
  if (asset.empty()) {
    dressBusy = "import";
    dressStatus = t("ed.ph.downloading", {{"name", polyName(slug)}});
    again();
    PolyOptions how;
    how.phone = phone;
    how.res = "1k";
    how.maps = skinmat::detailedChosen() ? skinmat::detailed() : !phone;
    PolySet set = co_await polyImportSet(slug, type, how);
    if (alive.expired()) co_return;
    dressBusy.clear();
    if (!set.main.ok() || set.main.bytes.empty()) {
      dressStatus = t(set.main.why.empty() ? "ed.ph.offline" : set.main.why);
      again();
      co_return;
    }
    for (Imported& m : set.maps) {
      if (!m.ok() || m.bytes.empty()) continue;
      const std::optional<patch::AssetMeta> map = patch::Assets::get().keep(m.meta, m.bytes, phone);
      if (map) (m.meta.role == "nor" ? set.main.meta.nor : set.main.meta.arm) = map->id;
    }
    std::string why;
    const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(set.main.meta, set.main.bytes, phone, &why);
    if (!kept) {
      dressStatus = t(why.empty() ? "ed.asset.why.big" : why);
      again();
      co_return;
    }
    asset = kept->id;
    // (2.6 fix: its small picture, for the strip)
    co_await ensureThumb(asset);
    if (alive.expired()) co_return;
  }
  const int n = all ? dressAll(thing, part, asset) : (dressApply(thing, part, asset) ? 1 : 0);
  dressStatus = n > 0 ? t("ed.t26.dress.done", {{"n", static_cast<double>(n)}}) : t("ed.t26.surf.not");
  dressFor_ = dressKey(host.editor->selected);
  again();
}

// --- 2.6 fix ---
std::string SurfaceUi::dressKey(const std::optional<Thing>& thing) {
  if (!thing) return "";
  return thing->kind + "|" + thing->ref.k + "|" + std::to_string(thing->ref.n) + "|" + thing->tile + "|" + std::to_string(thing->ed) + "|" + std::to_string(std::lround(thing->x)) + "|" + std::to_string(std::lround(thing->z));
}

Task<void> SurfaceUi::thumbThen(std::string id) {
  const std::weak_ptr<bool> alive = alive_;
  if (std::find(thumbing_.begin(), thumbing_.end(), id) != thumbing_.end()) co_return;
  thumbing_.push_back(id);
  const bool made = co_await ensureThumb(id);
  if (alive.expired() || !made) co_return;
  again();
}
// --- 2.6 fix: end ---

void SurfaceUi::dressBar(const dom::El& into) {
  Editor& ed = *host.editor;
  const dom::El bar = el("div", "ed-toolbar ed-t26-dress");
  const dom::El head = el("div", "ed-row ed-t26-dress-head");
  const std::optional<Thing> thing = ed.selected;
  // (2.6 fix: what the line said is of the thing it was said of – another tap, another thing: it goes)
  if (const std::string now = dressKey(thing); now != dressFor_) {
    dressFor_ = now;
    dressStatus.clear();
  }
  const std::vector<std::string> parts = thing ? dressParts(*thing) : std::vector<std::string>();
  head.append(el("span", "ed-t26-dress-what", parts.empty() ? t("ed.t26.dress.tap") : thing->label.empty() ? t("ed.t26.dress.this") : thing->label));
  const dom::El undo = iconButton("ed-step", "undo", "", t("ed.t26.dress.undo"), [this] {
    for (int i = 0; i < std::max(1, dressSteps); i++) host.editor->undo();
    dressSteps = 0;
    dressStatus.clear();
    again();
  });
  undo.dataset("act", "dress-undo");
  undo.disabled(dressSteps <= 0);
  const dom::El lock = iconButton(std::string("ed-step") + (dressLock ? " on" : ""), "viewTop", "", t(dressLock ? "ed.t26.dress.unlock" : "ed.t26.dress.lock"), [this] { setDressLock(!dressLock); });
  lock.dataset("act", "dress-lock");
  const dom::El off = iconButton("ed-step", "close", "", t("ed.t26.dress.off"), [this] { setDress(false); });
  off.dataset("act", "dress-off");
  head.append(undo, lock, off);
  bar.append(head);
  if (!dressStatus.empty()) bar.append(el("p", "ed-muted ed-t26-dress-status", dressStatus));
  if (dressLock) bar.append(el("p", "ed-muted ed-t26-dress-status", t("ed.t26.dress.locked")));
  if (parts.empty()) {
    into.append(bar);
    return;
  }
  // what of it
  std::string& chosen = dressPart[thing->kind];
  if (std::find(parts.begin(), parts.end(), chosen) == parts.end()) chosen = parts[0];
  const std::string part = chosen;
  if (parts.size() > 1) {
    const dom::El chips = el("div", "ed-choices ed-t26-dress-parts");
    for (const std::string& p : parts) {
      const dom::El b = iconButton(std::string("ed-choice ed-small") + (p == part ? " on" : ""), "", partName(p), "", [this, p, kind = thing->kind] {
        dressPart[kind] = p;
        again();
      });
      b.dataset("act", "dress-part");
      b.dataset("part", p);
      chips.append(b);
    }
    bar.append(chips);
  }
  // the choices: the last used, the library's, the favourites and offers of Poly Haven for this kind of surface
  const auto [type, words] = dressQuery(*thing, part);
  const std::string want = type == "models" ? "model" : "texture";
  const dom::El strip = el("div", "ed-t26-strip");
  std::vector<std::string> shown;
  const Thing target = *thing;
  const auto own = [&](const std::string& id) {
    const patch::AssetMeta* m = patch::Assets::get().meta(id);
    if (!m || m->kind != want || !m->role.empty() || std::find(shown.begin(), shown.end(), id) != shown.end() || shown.size() >= 16) return;
    // (2.6 fix: only the pictures for this kind of surface – a road no roof tiles, a house no asphalt)
    if (want == "texture" && !textureFits(*m, words)) return;
    shown.push_back(id);
    // (2.6 fix: one without its small picture gets it – the look's textures showed as broken pictures)
    if (m->thumb.empty()) thumbThen(id).detach();
    const dom::El b = el("button", "ed-btn ed-t26-pick");
    b.type("button");
    b.dataset("act", "dress-use");
    b.dataset("asset", id);
    b.setAttribute("title", m->name);
    const dom::El img = el("img", "");
    if (!m->thumb.empty()) img.src(m->thumb);
    else img.setAttribute("hidden", "");
    img.setAttribute("alt", "");
    b.append(img, el("span", "", m->name));
    b.disabled(!dressBusy.empty());
    b.onclick([this, target, part, id] {
      const bool ok = dressApply(target, part, id);
      dressStatus = ok ? t("ed.t26.dress.done", {{"n", 1.0}}) : t("ed.t26.surf.not");
      dressFor_ = dressKey(host.editor->selected);
      again();
    });
    strip.append(b);
  };
  for (const std::string& id : dressRecent()) own(id);
  for (const patch::AssetMeta& m : patch::Assets::get().mine()) own(m.id);
  std::vector<std::string> slugs;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.from.rfind("polyhaven:", 0) == 0) slugs.push_back(m.from.substr(10));
  const auto theirs = [&](const std::string& slug, const std::string& name) {
    if (std::find(slugs.begin(), slugs.end(), slug) != slugs.end() || slugs.size() >= 40) return;
    slugs.push_back(slug);
    const dom::El b = el("button", "ed-btn ed-t26-pick ed-t26-theirs");
    b.type("button");
    b.dataset("act", "dress-get");
    b.dataset("slug", slug);
    b.setAttribute("title", name + " – Poly Haven");
    const dom::El img = el("img", "");
    img.src("https://cdn.polyhaven.com/asset_img/thumbs/" + slug + ".png?width=96&height=96");
    img.setAttribute("alt", name);
    img.setAttribute("loading", "lazy");
    b.append(img, el("span", "", name));
    b.disabled(!dressBusy.empty());
    b.onclick([this, target, part, type, slug] { dressImport(target, part, type, slug, false).detach(); });
    strip.append(b);
  };
  for (const std::string& f : polyFavourites())
    if (f.rfind(type + "/", 0) == 0) theirs(f.substr(type.size() + 1), polyName(f.substr(type.size() + 1)));
  const auto offers = dressHits.find(type + "/" + words);
  if (offers != dressHits.end())
    for (const PolyHit& h : offers->second) theirs(h.slug, h.name);
  else dressOffers(type, words).detach();
  bar.append(strip);
  bar.append(el("p", "ed-muted ed-ph-credit", t("ed.t26.dress.credit")));
  // the same for all like this
  if (!dressLast.empty() && patch::Assets::get().meta(dressLast) && patch::Assets::get().meta(dressLast)->kind == want) {
    const std::string last = dressLast;
    const dom::El all = iconButton("ed-wide", "alike", t(target.kind == "edge" ? "ed.t26.dress.allStreet" : target.kind == "building" && part != "wall" ? "ed.t26.dress.allHouses" : "ed.t26.dress.allLike"), "", [this, target, part, last] {
      const int n = dressAll(target, part, last);
      dressStatus = n > 0 ? t("ed.t26.dress.done", {{"n", static_cast<double>(n)}}) : t("ed.t26.surf.not");
      again();
    });
    all.dataset("act", "dress-all");
    bar.append(all);
  }
  into.append(bar);
}

// --- lane t: end ---

}  // namespace fs::ed
