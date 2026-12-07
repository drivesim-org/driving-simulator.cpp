// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Imported assets in the world editor (slice B4 – docs/EDITOR.md 5.4; lane G), on the small made-up map of
 * editor_things.h with the fixtures of tests/fixtures/assets (own work, CC0-1.0):
 *
 *  - import: a model (.glb) and a picture read as the library's "Import a file" reads them, the import sheet, a
 *    licence chosen, kept (with a small picture of each); a file that is neither refused; a picture larger than
 *    the phone's limit made smaller; a Poly Haven file name recognised;
 *  - a model put down where one taps (the tool of the library): a thing of kind 'model' in the tile's list, met by
 *    a tap, in the box of its model for the collisions; larger; undone;
 *  - the lamp drawn with the model instead of its own shape, and its own shape again; undo, redo;
 *  - a picture on the walls and on the roof of a house made anew: the tile's overlays "skin:<asset>" with uv in
 *    pictures; taken away; undone;
 *  - "Done": the patch's file carries the bytes of the assets it uses (a container), the device keeps the patch
 *    without them; another game that reads the file has the assets and the model in its tile;
 *  - the screens: the library's tabs, a card's buttons, the inspector of a model and of a house, "In this patch";
 *  - Poly Haven through its API (a network made here that answers as api.polyhaven.com does): search, import of a
 *    model at 1k with its licence filled in, kept.
 */
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

#include "editor/pick.h"
#include "editor/tools/asset.h"
#include "editor/tools/building.h"
#include "editor/tools/object.h"
#include "editor/tools/polyhaven.h"
#include "editor_things.h"
#include "platform/canvas.h"
#include "engine/gltf.h"
#include "patch/assets.h"
#include "platform/dom.h"
#include "render/assetmodels.h"
#include "ui/editor/assets.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  assert(f && "a fixture of tests/fixtures/assets");
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/** an object of a tile's list by its kind (-1: none) */
long objectOf(LoadedTile& t, const std::string& kind) {
  for (size_t i = 0; i < t.header.objects.size(); i++)
    if (t.header.objects[i].k == kind) return static_cast<long>(i);
  return -1;
}

const std::shared_ptr<Mesh> skinOf(LoadedTile& t, const std::string& id) {
  for (const auto& o : t.overlays)
    if (o.first == "skin:" + id) return o.second;
  return nullptr;
}

bool press(const El& where, const char* attr, const std::string& value) {
  for (const El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value && !b.disabled()) {
      b.click();
      return true;
    }
  return false;
}

AssetsHost hostOf(Editor& ed, std::string* opened, bool phone = true) {
  AssetsHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.openPanel = [opened](const std::string& name) {
    if (opened) *opened = name;
  };
  h.phone = [phone] { return phone; };
  h.openLink = [opened](const std::string& url) {
    if (opened) *opened = "link:" + url;
  };
  return h;
}

std::string crate, brick;

void import() {
  forgetDevice();
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  std::string opened;
  AssetsUi ui(hostOf(ed, &opened));
  // a model: read, its sheet, a licence, kept
  plat::native::wait(ui.readFile("crate.glb", read("tests/fixtures/assets/crate.glb")));
  CHECK(ui.pending && ui.pending->ok() && ui.pending->meta.kind == "model" && ui.pending->meta.triangles == 24 && ui.pending->meta.name == "crate", "the model read");
  CHECK(ui.pending && ui.pending->meta.licence.spdx.empty() && ui.keepPending().empty(), "not kept without a licence");
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("Import a model") != std::string::npos && into.textContent().find("Triangles: 24") != std::string::npos, "the import sheet: %s", into.textContent().c_str());
    CHECK(press(into, "act", "lic-own"), "own work");
  }
  CHECK(ui.pending && ui.pending->meta.licence.spdx == "CC0-1.0" && ui.pending->meta.licence.own, "own work is CC0");
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(press(into, "act", "keep"), "Keep");
  }
  crate = ui.lastKept;
  CHECK(!crate.empty() && !ui.pending && patch::Assets::get().mine().size() == 1, "kept in the library");
  plat::native::wait(plat::sleep(1));
  CHECK(patch::Assets::get().meta(crate) && patch::Assets::get().meta(crate)->thumb.rfind("data:image/png", 0) == 0, "with a small picture of it");
  // a picture whose name is Poly Haven's: its licence filled in
  plat::native::wait(ui.readFile("brick_wall_02_diff_1k.png", read("tests/fixtures/assets/brick.png")));
  CHECK(ui.pending && ui.pending->ok() && ui.pending->meta.kind == "texture" && ui.pending->meta.w == 4, "the picture read");
  CHECK(ui.pending && ui.pending->meta.licence.spdx == "CC0-1.0" && ui.pending->meta.licence.source == "https://polyhaven.com/a/brick_wall_02" && ui.pending->meta.licence.author == "Poly Haven",
        "recognised as Poly Haven's");
  brick = ui.keepPending();
  CHECK(!brick.empty() && patch::Assets::get().mine().size() == 2, "kept");
  // neither a model nor a picture
  plat::native::wait(ui.readFile("notes.txt", Bytes{'h', 'i'}));
  CHECK(ui.pending && ui.pending->why == "ed.asset.why.kind", "refused: %s", ui.pending ? ui.pending->why.c_str() : "");
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("Not a model or a picture") != std::string::npos && press(into, "act", "dismiss") && !ui.pending, "said, and dismissed");
  }
  // a .gltf with files beside it: refused with the advice; one with everything inside: taken
  {
    const Bytes g = read("tests/fixtures/assets/crate.gltf");
    plat::native::wait(ui.readFile("crate.gltf", g));
    CHECK(ui.pending && ui.pending->why == "ed.asset.why.gltf", "a .gltf without its files");
    ui.pending.reset();
  }
  // a picture larger than a phone takes: made smaller (a JPEG)
  {
    Canvas big(1500, 700);
    Ctx2D g = big.getContext2D();
    g.fillStyle("#884422");
    g.fillRect(0, 0, 1500, 700);
    const std::string url = big.toDataURL("image/png");
    const Bytes png = base64Decode(url.substr(url.find(',') + 1));
    Imported im = plat::native::wait(readImport("big.png", png, true));
    CHECK(im.ok() && im.meta.w == 1024 && im.meta.h == 478 && im.meta.mime == "image/jpeg", "made smaller: %d × %d %s", im.meta.w, im.meta.h, im.meta.mime.c_str());
    Imported desk = plat::native::wait(readImport("big.png", png, false));
    CHECK(desk.ok() && desk.meta.w == 1500 && desk.meta.mime == "image/png", "a desktop keeps it");
  }
  CHECK(licenceOfName("wooden_crate_01_1k.glb") && !licenceOfName("my_house.glb") && !licenceOfName("Wooden Crate_1k.glb"), "Poly Haven's names only");
}

void place() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  std::string opened;
  AssetsUi ui(hostOf(ed, &opened));
  LoadedTile& w = p.west();
  // the card's "Put down": the tool armed, the panel shut; a tap puts it there
  {
    El into = dom::el("div");
    ui.panel(into);
    El card;
    for (const El& c : into.querySelectorAll(".ed-asset-card"))
      if (c.dataset("asset") == crate) card = c;
    CHECK(card && press(card, "act", "place") && ui.tool == "place" && opened.empty(), "armed");
  }
  {
    El bar = dom::el("div");
    ui.toolBar(bar);
    CHECK(bar.textContent().find("Tap where crate goes") != std::string::npos, "its bar");
  }
  CHECK(ui.tapped(120, 50, 80) && ui.tool.empty(), "put down");
  const long i = objectOf(w, "model");
  CHECK(i >= 0, "a model in the tile's list");
  if (i < 0) return;
  const TileObject& o = w.header.objects[static_cast<size_t>(i)];
  CHECK(o.a == crate && std::abs(o.x - 120) < 0.01 && std::abs(o.z - 80) < 0.01 && std::abs(o.y - 50) < 0.05, "where it was tapped, on the ground");
  CHECK(ed.selected && ed.selected->kind == "object" && ed.selected->record.at("a").asStr() == crate, "and selected");
  patch::CollShape box;
  CHECK(patch::modelShape(o, box) && std::abs(box.w - 1) < 1e-6 && std::abs(box.h - 1.5) < 1e-6, "it stands in its model's box");
  // a tap meets it (its height is its model's)
  ed.select(std::nullopt);
  CHECK(ed.tap(Vector3(120, 51.4, 85), Vector3(0, 0, -1)) && ed.selected && ed.selected->record.at("k").asStr() == "model", "a tap at the height of its lid meets it");
  // larger, by its inspector
  {
    El into = dom::el("div");
    ui.extra(into, *ed.selected);
    CHECK(into.textContent().find("Model: crate") != std::string::npos && press(into, "act", "larger"), "its inspector: %s", into.textContent().c_str());
  }
  {
    const long j = objectOf(w, "model");
    CHECK(j >= 0 && w.header.objects[static_cast<size_t>(j)].s && std::abs(*w.header.objects[static_cast<size_t>(j)].s - 1.1) < 1e-9, "10 % larger");
  }
  CHECK(ed.undo() && !w.header.objects[static_cast<size_t>(objectOf(w, "model"))].s, "undone: as imported");
  CHECK(ed.undo() && objectOf(w, "model") < 0, "undone: not there");
  CHECK(ed.redo() && objectOf(w, "model") >= 0, "redone");
  // the lamp drawn with the model
  const long lamp = objectOf(w, "lamp");
  CHECK(lamp >= 0, "the lamp");
  const Thing lt = objectThing(w, static_cast<size_t>(lamp), p.set.get());
  CHECK(setModel(ed, {lt}, crate), "the lamp's model replaced");
  CHECK(w.header.objects[static_cast<size_t>(objectOf(w, "lamp"))].a == crate && patch::hasModel(w.header.objects[static_cast<size_t>(objectOf(w, "lamp"))]), "the lamp is drawn with it");
  CHECK(!setModel(ed, {lt}, brick), "a picture is no model");
  {
    const Thing now = objectThing(w, static_cast<size_t>(objectOf(w, "lamp")), p.set.get());
    El into = dom::el("div");
    ui.extra(into, now);
    CHECK(press(into, "act", "ownShape") && !w.header.objects[static_cast<size_t>(objectOf(w, "lamp"))].a, "its own shape again");
  }
  CHECK(ed.undo() && w.header.objects[static_cast<size_t>(objectOf(w, "lamp"))].a == crate, "undone");
  CHECK(ed.undo() && !w.header.objects[static_cast<size_t>(objectOf(w, "lamp"))].a, "undone again");
  // a model can be the model of a model only
  {
    const Thing m = objectThing(w, static_cast<size_t>(objectOf(w, "model")), p.set.get());
    CHECK(!setModel(ed, {m}, ""), "a thing of kind 'model' keeps a model");
  }
  // the screens: "In this patch"
  {
    ui.tab = "patch";
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("crate") != std::string::npos && into.textContent().find("Goes with the patch.") != std::string::npos && into.textContent().find("The assets add") != std::string::npos,
          "in this patch: %s", into.textContent().c_str());
    ui.tab = "mine";
  }
  // "Done": the file carries the model's bytes
  const std::optional<Finished> f = ed.finish("crates", false);
  CHECK(f && patch::patchFileEnding(*f->doc) == ".fspatch" && f->fileName.ends_with(".fspatch"), "a container");
  patch::PatchDoc back;
  CHECK(f && patch::readPatch(f->file, back) && back.sections.size() == 1 && back.sections[0].first == "asset:" + crate, "with the model's bytes");
  CHECK(f && store.get(f->doc->id) && store.get(f->doc->id)->sections.empty() && store.get(f->doc->id)->assets.isArray(), "the device keeps the patch without them, the list with it");
  // another game, which has never seen the asset
  patch::Assets::get().clear();
  {
    auto set = std::make_shared<patch::PatchSet>();
    auto doc = std::make_shared<patch::PatchDoc>(back);
    patch::takeAssets(*doc, false);
    set->add(doc, true);
    Place q(set);
    const long k = objectOf(q.west(), "model");
    CHECK(k >= 0 && q.west().header.objects[static_cast<size_t>(k)].a == crate, "the model in its tile");
    CHECK(patch::Assets::get().bytes(crate) && patch::Assets::get().mine().empty(), "its bytes known, not the player's");
    ObjectPtr drawn = AssetModels::get().instance(crate);
    CHECK(drawn->children.size() == 2 && drawn->children[0]->name == "asset", "drawn with its meshes");
  }
  // (the library again, as the next start reads it)
  plat::native::wait(patch::Assets::get().loadDevice());
  CHECK(patch::Assets::get().mine().size() == 2, "the library read from the device");
}

void buildings() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  std::string opened;
  AssetsUi ui(hostOf(ed, &opened));
  LoadedTile& w = p.west();
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected && ed.selected->kind == "building", "the house");
  // its inspector: "Choose" for the walls opens the library for them
  {
    El into = dom::el("div");
    ui.extra(into, *ed.selected);
    CHECK(press(into, "act", "pick-walls") && ui.mode == "walls" && opened == "assets", "choose a picture for the walls");
  }
  {
    El into = dom::el("div");
    ui.panel(into);
    El card;
    for (const El& c : into.querySelectorAll(".ed-asset-card"))
      if (c.dataset("asset") == brick) card = c;
    CHECK(card && press(card, "act", "on-walls"), "the brick on the walls");
  }
  std::shared_ptr<Mesh> skin = skinOf(w, brick);
  CHECK(skin && skin->geometry->uv() && skin->material && skin->material->map, "a mesh of the picture on the house made anew, with uv and the picture");
  CHECK(buildingNow(ed) && buildingNow(ed)->wt == brick && std::abs(buildingNow(ed)->tm - 3) < 1e-9, "the house says its picture");
  if (skin) {
    // (the walls: 6 m high, so the picture repeats twice up a wall at 3 m)
    const BufferAttribute& uv = *skin->geometry->uv();
    double vmax = 0;
    for (size_t i = 1; i < uv.length(); i += 2) vmax = std::max(vmax, static_cast<double>(uv.at(i)));
    CHECK(std::abs(vmax - 2) < 0.05, "its v up to 2 pictures (%.3f)", vmax);
  }
  CHECK(setBuildingPicture(ed, true, brick) && skin && skinOf(w, brick)->geometry->position()->count() > skin->geometry->position()->count(), "and on the roof");
  CHECK(!setBuildingPicture(ed, true, crate), "a model is no picture");
  CHECK(setBuildingPicture(ed, false, "") && setBuildingPicture(ed, true, "") && !skinOf(w, brick), "taken away: no mesh of it");
  CHECK(ed.undo() && skinOf(w, brick), "undone: there again");
  ed.undo();
  CHECK(ed.undo() && ed.undo() && !skinOf(w, brick), "undone to the house of the map");
  tmap::built = false;
}

/** a network that answers as Poly Haven's API and download servers do, from the fixtures */
void poly() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  std::string opened;
  AssetsUi ui(hostOf(ed, &opened));
  static std::map<std::string, Bytes>* served = new std::map<std::string, Bytes>();
  static std::vector<std::string>* asked = new std::vector<std::string>();
  static std::mutex lock;
  const auto text = [](const std::string& s) { return Bytes(s.begin(), s.end()); };
  const std::string dl = "https://dl.polyhaven.org/file/ph-assets/Models/";
  (*served)["https://api.polyhaven.com/search?q=wooden%20crate&t=models"] = text(R"({"query":"wooden crate","results":[{"slug":"wooden_crate_01","score":0.9},{"slug":"bad slug!","score":0.5}]})");
  (*served)["https://api.polyhaven.com/info/wooden_crate_01"] = text(R"({"name":"Wooden Crate 01","type":2,"authors":{"James Ray Cock":"All"}})");
  (*served)["https://api.polyhaven.com/files/wooden_crate_01"] = text(R"({"gltf":{"1k":{"gltf":{"url":")" + dl + R"(gltf/1k/crate.gltf","size":2000,"include":{
     "crate.bin":{"url":")" + dl + R"(gltf/crate.bin","size":840},
     "textures/crate_diff.png":{"url":")" + dl + R"(png/1k/crate_diff.png","size":76},
     "textures/crate_nor.png":{"url":")" + dl + R"(png/1k/crate_nor_gl_1k.png","size":69}}}},"2k":{}}})");
  (*served)[dl + "gltf/1k/crate.gltf"] = read("tests/fixtures/assets/crate.gltf");
  (*served)[dl + "gltf/crate.bin"] = read("tests/fixtures/assets/crate.bin");
  (*served)[dl + "png/1k/crate_diff.png"] = read("tests/fixtures/assets/textures/crate_diff.png");
  (*served)[dl + "png/1k/crate_nor_gl_1k.png"] = read("tests/fixtures/assets/textures/crate_nor.png");
  plat::native::useNetwork(true);
  plat::native::setNetwork([](const plat::Request& q) {
    plat::Response r;
    std::lock_guard<std::mutex> g(lock);
    asked->push_back(q.url);
    // (their terms: every call names the software)
    bool named = false;
    for (const auto& [k, v] : q.headers) named = named || (k == "User-Agent" && v.find("DriveSim") != std::string::npos);
    const auto it = served->find(q.url);
    r.status = it == served->end() || !named ? 404 : 200;
    if (it != served->end()) r.body = it->second;
    return r;
  });
  ui.tab = "polyhaven";
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("Powered by Poly Haven") != std::string::npos, "the credit their terms ask for");
    CHECK(press(into, "act", "ph-open") && opened == "link:https://polyhaven.com/models", "the link to their site");
  }
  ui.query = "wooden crate";
  plat::native::wait(ui.search());
  CHECK(ui.hits.size() == 1 && ui.hits[0].slug == "wooden_crate_01" && ui.hits[0].name == "Wooden crate 01" && ui.hits[0].thumb.find("cdn.polyhaven.com") != std::string::npos, "found (a slug that is none left out)");
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.querySelectorAll(".ed-asset-hit").size() == 1, "its card");
  }
  plat::native::wait(ui.importPoly("wooden_crate_01"));
  CHECK(ui.pending && ui.pending->ok() && ui.pending->meta.kind == "model" && ui.pending->meta.triangles == 24, "imported: %s", ui.pending ? ui.pending->why.c_str() : "nothing");
  if (ui.pending) {
    const patch::Licence& l = ui.pending->meta.licence;
    CHECK(l.spdx == "CC0-1.0" && l.author == "James Ray Cock (Poly Haven)" && l.source == "https://polyhaven.com/a/wooden_crate_01" && ui.pending->meta.name == "Wooden Crate 01", "its licence filled in");
    gltf::Model m;
    CHECK(gltf::parseGlb(ui.pending->bytes, m) && m.materials[0].baseTex == 0 && m.materials[0].normalTex == -1, "one .glb, on a phone without the normal map");
  }
  {
    std::lock_guard<std::mutex> g(lock);
    CHECK(std::find(asked->begin(), asked->end(), dl + "png/1k/crate_nor_gl_1k.png") == asked->end(), "the normal map not even downloaded");
  }
  const std::string id = ui.keepPending();
  CHECK(!id.empty() && patch::Assets::get().meta(id)->from == "polyhaven:wooden_crate_01", "kept");
  // no answer: said
  plat::native::setNetwork([](const plat::Request&) { return plat::Response{}; });
  std::string why;
  CHECK(plat::native::wait(polySearch("bench", "models", 10, &why)).empty() && why == "ed.ph.offline", "offline");
  plat::native::useNetwork(false);
}

}  // namespace

int main() {
  plat::native::wait(loadTexts("en"));
  import();
  place();
  buildings();
  poly();
  if (failures) {
    std::printf("editor_assets_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_assets_test: ok");
  return 0;
}
