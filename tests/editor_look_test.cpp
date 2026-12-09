// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, requests 16 and 17) on the small made-up map of editor_things.h; Poly Haven answered from the recorded
 * files of tests/fixtures/polyhaven (no test reaches polyhaven.com – the pictures served are made here).
 *
 * **The Poly Haven look** (editor/tools/look.h): the table (every row a texture and materials of the ground, no
 * material twice); off until switched on; switched on with nothing downloaded the ground is the stock one; what is
 * to download is said before; the textures fetched one after the other and kept in the device's library with their
 * maps – one whose download fails stays missing, and **its material stays stock while the others are drawn with
 * their textures** (looked at in the meshes: the asphalt's triangles out of the ground's mesh and in the mesh of the
 * asphalt's texture, everywhere, without an outline; the pavement's still stock); without the network afterwards,
 * and after the library is read from the device again, the look is as it was; a picture a patch puts on a road lies
 * over the look's; switched off: the stock ground whole.  The screen: the switch, the size, the progress, the credits.
 *
 * **Quick look** (ui/editor/surface.h): the bar of the mode for what is selected – a road's parts, a house's walls
 * and roof, a tree's model –, its strip of choices (the library's, Poly Haven's offers for that kind of surface);
 * a choice of the library put on with one tap; one of Poly Haven's fetched, kept and put on; "the same for the
 * whole street"; "Undo"; a tree made a model and back.
 */
#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>

#include "core/geom.h"
#include "editor/tools/asset.h"
#include "editor/tools/building.h"
#include "editor/tools/look.h"
#include "editor/tools/surface.h"
#include "editor_things.h"
#include "patch/assets.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "render/skinmat.h"
#include "ui/editor/assets.h"
#include "ui/editor/surface.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  assert(f && "a fixture of tests/fixtures");
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

Json readJson(const std::string& path) {
  const Bytes b = read(path);
  Json j;
  const bool ok = Json::parse(std::string(b.begin(), b.end()), j);
  assert(ok);
  (void)ok;
  return j;
}

bool press(const El& where, const char* attr, const std::string& value, const char* attr2 = nullptr, const std::string& value2 = "") {
  for (const El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value && (!attr2 || b.dataset(attr2) == value2) && !b.disabled()) {
      b.click();
      return true;
    }
  return false;
}

/** a picture of its own (no two alike: an asset is named by its bytes) */
Bytes pictureNo(int n) {
  Canvas c(8, 8);
  Ctx2D g = c.getContext2D();
  char colour[8];
  std::snprintf(colour, sizeof colour, "#%02x%02x%02x", (n * 37) % 256, (n * 91 + 40) % 256, (n * 53 + 90) % 256);
  g.fillStyle(colour);
  g.fillRect(0, 0, 8, 8);
  g.fillStyle("#101010");
  g.fillRect(n % 7, n % 5, 1, 1);
  const std::string url = c.toDataURL("image/png");
  return base64Decode(url.substr(url.find(',') + 1));
}

std::map<std::string, Bytes>* served = new std::map<std::string, Bytes>();
std::vector<std::string>* asked = new std::vector<std::string>();
std::mutex lock;
bool offline = false;

void network() {
  const std::string F = "tests/fixtures/polyhaven/", api = "https://api.polyhaven.com";
  int n = 1;
  for (const LookEntry& e : lookTable()) {
    (*served)[api + "/info/" + e.slug] = read(F + "info_" + e.slug + ".json");
    (*served)[api + "/files/" + e.slug] = read(F + "files_" + e.slug + ".json");
    const Json files = readJson(F + "files_" + std::string(e.slug) + ".json");
    for (const char* map : {"Diffuse", "nor_gl", "arm"})
      for (const char* res : {"1k", "2k"}) (*served)[files.at(map).at(res).at("jpg").at("url").asStr()] = pictureNo(n++);
  }
  (*served)[api + "/assets?t=textures"] = read(F + "assets_textures.json");
  (*served)[api + "/assets?t=models"] = read(F + "assets_models_furniture.json");
  plat::native::useNetwork(true);
  plat::native::setNetwork([](const plat::Request& q) {
    plat::Response r;
    std::lock_guard<std::mutex> g(lock);
    asked->push_back(q.url);
    const auto it = served->find(q.url);
    r.status = offline || it == served->end() ? (offline ? 0 : 404) : 200;
    if (!offline && it != served->end()) r.body = it->second;
    return r;
  });
}

size_t askedFor(const std::string& part) {
  std::lock_guard<std::mutex> g(lock);
  return static_cast<size_t>(std::count_if(asked->begin(), asked->end(), [&](const std::string& u) { return u.find(part) != std::string::npos; }));
}

std::shared_ptr<Mesh> overlayOf(const LoadedTile& t, const std::string& layer) {
  for (const auto& o : t.overlays)
    if (o.first == layer) return o.second;
  return nullptr;
}

/** how many triangles of a mesh have a material of the ground (-1: all of them) */
size_t trianglesOf(const std::shared_ptr<Mesh>& m, int mat = -1) {
  if (!m || !m->geometry || !m->geometry->index) return 0;
  const AttrPtr amat = m->geometry->getAttribute("amat");
  size_t n = 0;
  for (size_t i = 0; i + 2 < m->geometry->index->length(); i += 3) n += mat < 0 || (amat && static_cast<int>(amat->at(static_cast<size_t>(m->geometry->index->at(i)))) == mat) ? 1 : 0;
  return n;
}

const LookEntry& rowOf(const std::string& slug) {
  for (const LookEntry& e : lookTable())
    if (slug == e.slug) return e;
  assert(false);
  return lookTable()[0];
}

/** what the game does every picture: the look's pictures first, the patches' over them */
void follow(Place& p) {
  std::vector<patch::SurfacePicture> all = lookPictures();
  for (patch::SurfacePicture& s : patch::surfacePictures(*p.set)) all.push_back(std::move(s));
  p.tiles->setSurfaces(std::move(all));
}

void look() {
  forgetDevice();
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::localStorage().removeItem(LOOK_KEY);
  patch::resetImportLimits();
  skinmat::setDetailed(true);
  // --- the table ---
  uint32_t seen = 0;
  double colour = 0, maps = 0;
  bool sound = true;
  for (const LookEntry& e : lookTable()) {
    sound = sound && e.mats != 0 && (e.mats & seen) == 0 && e.metres > 0.2 && e.colourBytes > 1e5 && e.mapsBytes > 1e5 && parseLink(std::string("https://polyhaven.com/a/") + e.slug).ok() && std::string(text(e.what, "en")) != e.what;
    seen |= e.mats;
    colour += e.colourBytes;
    maps += e.mapsBytes;
  }
  CHECK(sound && lookTable().size() == 9, "nine rows: each a texture for materials of its own, with a size and a name on the screen");
  CHECK((seen >> GM_ASPHALT & 1) && (seen >> GM_SIDEWALK & 1) && (seen >> GM_KERB & 1) && (seen >> GM_VERGE & 1) && !(seen >> GM_RAIL_BALLAST & 1) && !(seen >> GM_PAINT_WHITE & 1), "asphalt, pavements, kerbs, verges – not the ballast, not the paint");
  CHECK(!lookOn() && lookPictures().empty() && lookHave() == 0, "off, and nothing here");
  CHECK(std::abs(lookMissingBytes(false) - colour) < 1 && std::abs(lookMissingBytes(true) - colour - maps) < 1 && colour > 7e6 && colour + maps < 30e6, "what is to download is known before: %.1f MB, with the maps %.1f MB", colour / (1 << 20), (colour + maps) / (1 << 20));
  CHECK(lookCredits().size() == 9 && lookCredits()[0] == "Asphalt 02 – Rob Tuytel (Poly Haven, CC0)", "the credits: %s", lookCredits()[0].c_str());

  // --- a road with a pavement, made anew: asphalt and paving in the ground's mesh ---
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const std::string WEST = tileKey(IX, IZ);
  CHECK(ed.tap(above(200, 300.5), DOWN) && ed.set("sl", Json(2.0)), "the road with a pavement");
  plat::native::wait(ed.settled());
  const Thing street = *ed.selected;
  follow(p);
  const size_t all = trianglesOf(overlayOf(p.west(), "ground")), asphalt = trianglesOf(overlayOf(p.west(), "ground"), GM_ASPHALT), paving = trianglesOf(overlayOf(p.west(), "ground"), GM_SIDEWALK);
  CHECK(asphalt >= 2 && paving >= 2 && p.tiles->surfaced(WEST) == 0, "the stock ground: %zu triangles of asphalt, %zu of paving", asphalt, paving);
  // switched on with nothing downloaded: still the stock ground
  setLookOn(true);
  follow(p);
  CHECK(lookOn() && lookPictures().empty() && trianglesOf(overlayOf(p.west(), "ground")) == all, "switched on, nothing here yet: the ground as the game draws it");

  // --- fetched: all but the pavement's texture, whose download fails ---
  const Json walk = readJson("tests/fixtures/polyhaven/files_concrete_pavement.json");
  served->erase(walk.at("Diffuse").at("1k").at("jpg").at("url").asStr());
  std::vector<std::string> told;
  const size_t failed = plat::native::wait(lookFetch(false, true, [&](size_t done, size_t total, const std::string& name) { told.push_back(std::to_string(done) + "/" + std::to_string(total) + " " + name); }));
  CHECK(failed == 1 && lookHave() == 8 && told.size() == 9 && told[0] == "1/9 Asphalt 02" && told[8].rfind("9/9", 0) == 0, "eight of nine came, each told (%zu failed, %zu here, %s)", failed, lookHave(), told.empty() ? "-" : told[0].c_str());
  CHECK(askedFor("/2k/") == 0 && askedFor("asphalt_02_nor_gl_1k") == 1, "at 1k, with their maps");
  const std::string asphaltId = lookAsset(rowOf("asphalt_02"));
  const patch::AssetMeta* am = patch::Assets::get().meta(asphaltId);
  CHECK(am && am->licence.spdx == "CC0-1.0" && am->licence.source == "https://polyhaven.com/a/asphalt_02" && !am->nor.empty() && !am->arm.empty() && std::abs(am->tile - 3) < 1e-9, "kept like any import: its licence, its maps, its real size");
  CHECK(lookAsset(rowOf("concrete_pavement")).empty() && std::abs(lookMissingBytes(false) - rowOf("concrete_pavement").colourBytes) < 1, "the pavement's is still missing");
  // --- drawn: the asphalt with its texture everywhere, the pavement stock ---
  follow(p);
  {
    const std::vector<patch::SurfacePicture> pictures = lookPictures();
    CHECK(pictures.size() == 8 && pictures[0].everywhere && pictures[0].ring.empty() && pictures[0].asset == asphaltId, "eight pictures without an outline");
    const std::shared_ptr<Mesh> mesh = overlayOf(p.west(), "skin:" + asphaltId + "#s");
    CHECK(mesh && trianglesOf(mesh) == asphalt && trianglesOf(overlayOf(p.west(), "ground"), GM_ASPHALT) == 0, "every triangle of asphalt is drawn with the asphalt's texture, none with the stock material (%zu of %zu)", trianglesOf(mesh), asphalt);
    CHECK(mesh && mesh->material && skinmat::isDetailed(*mesh->material), "with its normal and ARM maps");
    CHECK(trianglesOf(overlayOf(p.west(), "ground"), GM_SIDEWALK) == paving, "the pavement, whose texture did not come, is drawn as before (%zu of %zu)", trianglesOf(overlayOf(p.west(), "ground"), GM_SIDEWALK), paving);
    // (the same picture across the map: u, v a whole number of pictures from the map's origin)
    const AttrPtr uv = mesh ? mesh->geometry->getAttribute("uv") : nullptr;
    const AttrPtr pos = mesh ? mesh->geometry->position() : nullptr;
    bool lies = uv && pos && uv->count() == pos->count() && uv->count() > 0;
    for (size_t i = 0; lies && i < uv->count(); i++) {
      const double x = p.west().header.cx + pos->at(i * 3) * POS_XZ_SCALE, u = uv->at(i * 2);
      const double frac = x / 3 - u;
      lies = std::abs(frac - std::round(frac)) < 0.02;
    }
    CHECK(lies, "laid in pictures of 3 m from the map's origin");
  }
  // --- without the network, and read from the device again: as it was ---
  offline = true;
  patch::Assets::get().clear();
  plat::native::wait(patch::Assets::get().loadDevice());
  CHECK(lookHave() == 8 && lookPictures().size() == 8 && lookAsset(rowOf("asphalt_02")) == asphaltId, "offline, from the device's library: the look is as it was (%zu)", lookHave());
  CHECK(plat::native::wait(lookFetch(false, true)) == 1 && lookHave() == 8, "the missing one cannot be had now – and nothing is lost");
  offline = false;
  // --- a picture a patch puts on the road lies over the look's ---
  Imported im = plat::native::wait(readImport("brick.png", read("tests/fixtures/assets/brick.png"), false));
  im.meta.licence.spdx = "CC0-1.0";
  im.meta.licence.own = true;
  const std::string brick = patch::Assets::get().keep(im.meta, im.bytes, false)->id;
  CHECK(setSurface(ed, street, "road", brick), "the brick on this road's carriageway");
  follow(p);
  CHECK(trianglesOf(overlayOf(p.west(), "skin:" + brick + "#s")) >= 2 && trianglesOf(overlayOf(p.west(), "skin:" + brick + "#s")) + trianglesOf(overlayOf(p.west(), "skin:" + asphaltId + "#s")) == asphalt, "the road's own picture wins where it lies; the look has the rest");
  CHECK(setSurface(ed, street, "road", ""), "taken away again");
  // --- switched off: the stock ground whole ---
  setLookOn(false);
  follow(p);
  CHECK(lookPictures().empty() && p.tiles->surfaced(WEST) == 0 && trianglesOf(overlayOf(p.west(), "ground")) == all && !overlayOf(p.west(), "skin:" + asphaltId + "#s"), "switched off: the ground as the game draws it");

  // --- the screen: the switch in the library's tab "Limits" ---
  AssetsHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.phone = [] { return false; };
  AssetsUi ui(std::move(h));
  ui.tab = "limits";
  {
    El into = dom::el("div");
    ui.panel(into);
    const std::string words = into.textContent();
    CHECK(words.find("Poly Haven look") != std::string::npos && words.find("8 of 9 textures are here") != std::string::npos && words.find("Asphalt: Asphalt 02 – Rob Tuytel ✓") != std::string::npos && words.find("Pavements and cycle tracks: Concrete Pavement – Charlotte Baglioni") != std::string::npos,
          "the switch, what is here, the credits: %s", words.substr(words.find("Poly Haven look") == std::string::npos ? 0 : words.find("Poly Haven look"), 700).c_str());
    // (the pavement's texture can be had now)
    (*served)[walk.at("Diffuse").at("1k").at("jpg").at("url").asStr()] = pictureNo(99);
    CHECK(press(into, "act", "look") && lookOn(), "switched on from the screen");
  }
  for (int i = 0; i < 200 && ui.lookBusy; i++) plat::native::wait(plat::sleep(1));
  CHECK(!ui.lookBusy && lookHave() == 9 && ui.lookStatus == "The look is complete.", "and what was missing is fetched: %s (%zu)", ui.lookStatus.c_str(), lookHave());
  follow(p);
  CHECK(trianglesOf(overlayOf(p.west(), "ground"), GM_SIDEWALK) == 0 && trianglesOf(overlayOf(p.west(), "skin:" + lookAsset(rowOf("concrete_pavement")) + "#s")) == paving, "the pavement wears its texture now");
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("All 9 textures are on this device.") != std::string::npos && press(into, "act", "look") && !lookOn(), "all here; switched off again");
  }
}

void dress() {
  forgetDevice();
  plat::localStorage().removeItem("fahrsim2.editor.dress.recent");
  plat::localStorage().removeItem(POLY_FAVS_KEY);
  built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  std::string said;
  SurfaceHost sh;
  sh.editor = &ed;
  sh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  sh.say = [&said](const std::string& words) { said = words; };
  SurfaceUi ui(std::move(sh));
  std::string brick;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.name == "brick") brick = m.id;
  CHECK(!brick.empty(), "the brick of the library");
  // nothing of the mode while it is off; on: asks for a tap
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(into.querySelectorAll(".ed-t26-dress").empty(), "off: no bar");
  }
  ui.setDress(true);
  ed.select(std::nullopt);
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(into.textContent().find("Tap a house, a road, a tree or a thing.") != std::string::npos, "on: %s", into.textContent().c_str());
  }
  // --- a road ---
  CHECK(ed.tap(above(200, 300.5), DOWN) && ed.set("sl", Json(2.0)), "the road with a pavement");
  plat::native::wait(ed.settled());
  const Thing street = *ed.selected;
  CHECK(ui.dressParts(street) == (std::vector<std::string>{"road", "walk", "kerb", "verge"}) && ui.dressQuery(street, "road") == (std::pair<std::string, std::string>{"textures", "asphalt"}), "a road's parts, and what Poly Haven is asked for its carriageway");
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(into.textContent().find("Carriageway") != std::string::npos && into.textContent().find("Kerbs") != std::string::npos, "the bar offers its parts: %s", into.textContent().substr(0, 200).c_str());
  }
  // (the offers came: the bar drawn again has them)
  for (int i = 0; i < 100 && !ui.dressHits.count("textures/asphalt"); i++) plat::native::wait(plat::sleep(1));
  CHECK(ui.dressHits.count("textures/asphalt") == 1 && ui.dressHits["textures/asphalt"].size() == 2, "Poly Haven's offers for asphalt");
  {
    El into = dom::el("div");
    ui.toolBar(into);
    size_t own = 0, theirs = 0;
    for (const El& b : into.querySelectorAll(".ed-t26-pick")) (b.dataset("act") == "dress-use" ? own : theirs)++;
    // (asphalt_02 is in the library already – the look brought it: it is among the library's, not offered again)
    CHECK(own >= 2 && theirs == 0, "the strip: the library's pictures (%zu), nothing offered that is here already (%zu)", own, theirs);
    CHECK(press(into, "act", "dress-use", "asset", brick), "one tap on the brick");
  }
  CHECK(surfaceNow(ed, street, "road") && surfaceNow(ed, street, "road")->asset == brick && ui.dressSteps == 1 && ui.dressRecent() == std::vector<std::string>{brick}, "the carriageway wears it; it is the last used");
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(press(into, "act", "dress-part", "part", "walk") && ui.dressPart["edge"] == "walk", "the pavement chosen");
  }
  for (int i = 0; i < 100 && !ui.dressHits.count("textures/pavement"); i++) plat::native::wait(plat::sleep(1));
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(press(into, "act", "dress-all") && surfaceNow(ed, street, "walk") && surfaceNow(ed, street, "walk")->asset == brick, "\"the same for the whole street\": its pavement too (%s)", ui.dressStatus.c_str());
  }
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(press(into, "act", "dress-undo") && !surfaceNow(ed, street, "walk") && surfaceNow(ed, street, "road"), "Undo takes the last look back");
  }
  // --- one of Poly Haven's: fetched, kept, put on ---
  const size_t before = patch::Assets::get().mine().size();
  // (a texture that is not in the library: the roof tiles, offered for a house's roof)
  const std::string F = "tests/fixtures/polyhaven/";
  (*served)["https://api.polyhaven.com/info/clay_roof_tiles_02"] = read(F + "info_asphalt_02.json");
  {
    // (its files' answer: the asphalt's with other addresses)
    std::string files(reinterpret_cast<const char*>(read(F + "files_asphalt_02.json").data()), read(F + "files_asphalt_02.json").size());
    for (size_t at = files.find("asphalt_02"); at != std::string::npos; at = files.find("asphalt_02", at + 1)) files.replace(at, 10, "clay_roof_tiles_02");
    (*served)["https://api.polyhaven.com/files/clay_roof_tiles_02"] = Bytes(files.begin(), files.end());
    const Json f = readJson(F + "files_asphalt_02.json");
    int n = 200;
    for (const char* map : {"Diffuse", "nor_gl", "arm"}) {
      std::string url = f.at(map).at("1k").at("jpg").at("url").asStr();
      for (size_t at = url.find("asphalt_02"); at != std::string::npos; at = url.find("asphalt_02", at + 1)) url.replace(at, 10, "clay_roof_tiles_02");
      (*served)[url] = pictureNo(n++);
    }
  }
  CHECK(ed.tap(above(255, 155), DOWN) && ed.selected && ed.selected->kind == "building", "a house");
  if (!ed.selected || ed.selected->kind != "building") return;
  const Thing house = *ed.selected;
  CHECK(ui.dressParts(house) == (std::vector<std::string>{"walls", "roof"}), "a house: walls and roof");
  ui.dressPart["building"] = "roof";
  {
    El into = dom::el("div");
    ui.toolBar(into);
  }
  for (int i = 0; i < 100 && !ui.dressHits.count("textures/roof"); i++) plat::native::wait(plat::sleep(1));
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(press(into, "act", "dress-get", "slug", "clay_roof_tiles_02"), "Poly Haven's roof tiles offered for the roof – tapped");
  }
  for (int i = 0; i < 300 && (!ui.dressBusy.empty() || patch::Assets::get().mine().size() == before); i++) plat::native::wait(plat::sleep(1));
  std::string tiles;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.from == "polyhaven:clay_roof_tiles_02") tiles = m.id;
  const std::optional<BuildingSpec> spec = buildingNow(ed);
  CHECK(!tiles.empty() && spec && spec->rt == tiles, "fetched, kept with its licence, and on the roof (%s)", ui.dressStatus.c_str());
  bool skinned = false;
  for (const auto& o : p.west().overlays) skinned = skinned || o.first == "skin:" + tiles;
  CHECK(skinned, "drawn: the roof's mesh of the picture");
  // the walls: the brick, one tap
  if (ed.selected) CHECK(ui.dressApply(*ed.selected, "walls", brick) && buildingNow(ed) && buildingNow(ed)->wt == brick, "the brick on its walls");
  // --- a tree becomes a model, and back ---
  Imported crate = importModel("crate.glb", read("tests/fixtures/assets/crate.glb"), false);
  crate.meta.licence.spdx = "CC0-1.0";
  crate.meta.licence.own = true;
  const std::string model = patch::Assets::get().keep(crate.meta, crate.bytes, false)->id;
  const size_t trees = p.trees(p.west());
  CHECK(ed.tap(above(180, 100), DOWN) && ed.selected && ed.selected->kind == "tree", "a tree");
  if (!ed.selected || ed.selected->kind != "tree") return;
  const Thing tree = *ed.selected;
  CHECK(ui.dressParts(tree) == std::vector<std::string>{"model"} && ui.dressQuery(tree, "model").second == "tree", "a tree: its model");
  CHECK(!ui.dressApply(tree, "model", brick), "a picture is no model");
  CHECK(ui.dressApply(tree, "model", model) && ui.dressSteps == 2 && p.trees(p.west()) == trees - 1, "the tree made the model");
  bool stands = false;
  for (const TileObject& o : p.west().header.objects) stands = stands || (o.k == "model" && o.a == model && std::abs(o.x - tree.x) < 0.05 && std::abs(o.z - tree.z) < 0.05);
  CHECK(stands, "which stands where the tree stood");
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(press(into, "act", "dress-undo") && p.trees(p.west()) == trees, "Undo: the tree again");
    CHECK(press(into, "act", "dress-off") && !ui.dress, "the mode left");
  }
  built = false;
}

}  // namespace

int main() {
  plat::native::wait(loadTexts("en"));
  network();
  look();
  dress();
  plat::native::useNetwork(false);
  skinmat::forgetDetailed();
  if (failures) {
    std::printf("editor_look_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_look_test: ok");
  return 0;
}
