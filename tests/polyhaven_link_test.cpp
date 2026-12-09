// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 5): a link pasted from polyhaven.com.
 *
 *  - `parseLink`: an asset's page with and without https://, www., a language before /a/, a query, a fragment, white
 *    space round it, a slug with capitals; pages of the site that are no asset, other sites, words: no link; an
 *    address of a .glb / .gltf / picture: a file;
 *  - their API answered **from files** (tests/fixtures/polyhaven: answers recorded once, cut down – no test reaches
 *    polyhaven.com): `/info` says what a slug is (a model, a texture, an HDRI; one that is none); the library by
 *    category, in three orders, in pages; the categories; a texture imported with its normal and ARM maps at the
 *    resolution asked for; a .glb and a .gltf with its files fetched from another address; a Radiance .hdr made a sky;
 *  - the screen: the link field of the library – a model's link pasted: its sheet with the licence filled in; "Keep":
 *    **placing is armed at once**, the next tap on the ground puts the model down (two taps after the paste); a
 *    texture's link: kept with its maps, then asked where it goes (the surface tool armed with it); an HDRI's link:
 *    the session's sky; a link that is none: said; the favourites.
 *
 * The bytes served under the recorded download addresses are the tests' own fixtures (tests/fixtures/assets).
 */
#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>

#include "editor/tools/asset.h"
#include "editor/tools/polyhaven.h"
#include "editor_things.h"
#include "engine/gltf.h"
#include "patch/assets.h"
#include "platform/dom.h"
#include "render/skinmat.h"
#include "ui/editor/assets.h"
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
  assert(ok && "a fixture that is JSON");
  (void)ok;
  return j;
}

bool press(const El& where, const char* attr, const std::string& value) {
  for (const El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value && !b.disabled()) {
      b.click();
      return true;
    }
  return false;
}

std::map<std::string, Bytes>* served = new std::map<std::string, Bytes>();
std::vector<std::string>* asked = new std::vector<std::string>();
std::mutex lock;

/** Poly Haven's API and download servers, answered from the fixtures; every call counted */
void network() {
  const std::string F = "tests/fixtures/polyhaven/", A = "tests/fixtures/assets/";
  const std::string api = "https://api.polyhaven.com";
  for (const char* slug : {"ArmChair_01", "asphalt_02", "kloofendal_48d_partly_cloudy_puresky"}) {
    (*served)[api + "/info/" + slug] = read(F + "info_" + slug + ".json");
    (*served)[api + "/files/" + slug] = read(F + "files_" + slug + ".json");
  }
  (*served)[api + "/assets?t=models&c=furniture"] = read(F + "assets_models_furniture.json");
  (*served)[api + "/categories/models"] = read(F + "categories_models.json");
  // the downloads the recorded answers name: the model's .gltf and its files (the test's crate under their names) …
  const Json chair = readJson(F + "files_ArmChair_01.json");
  for (const char* res : {"1k", "2k", "4k"}) {
    const Json& g = chair.at("gltf").at(res).at("gltf");
    // (the crate's .gltf names its own files: served with the chair's names in their place)
    std::string doc(reinterpret_cast<const char*>(read(A + "crate.gltf").data()), read(A + "crate.gltf").size());
    for (const auto& [uri, f] : g.at("include").object) {
      const std::string url = f.at("url").asStr();
      const bool bin = uri.find(".bin") != std::string::npos, nor = uri.find("_nor_") != std::string::npos, arm = uri.find("_arm_") != std::string::npos;
      (*served)[url] = read(A + (bin ? "crate.bin" : nor || arm ? "textures/crate_nor.png" : "textures/crate_diff.png"));
      const std::string was = bin ? "crate.bin" : nor ? "textures/crate_nor.png" : arm ? "" : "textures/crate_diff.png";
      if (was.empty()) continue;
      const size_t at = doc.find("\"" + was + "\"");
      if (at != std::string::npos) doc.replace(at + 1, was.size(), uri);
    }
    (*served)[g.at("url").asStr()] = Bytes(doc.begin(), doc.end());
  }
  // … the texture's maps (the test's pictures) …
  const Json asphalt = readJson(F + "files_asphalt_02.json");
  for (const char* map : {"Diffuse", "nor_gl", "arm"})
    for (const char* res : {"1k", "2k", "4k"}) (*served)[asphalt.at(map).at(res).at("jpg").at("url").asStr()] = read(std::string(map) == "Diffuse" ? A + "brick.png" : std::string(map) == "arm" ? A + "textures/crate_diff.png" : A + "textures/crate_nor.png");
  // … and files at another address: a .glb, a .gltf with its files beside it
  (*served)["https://example.org/models/crate.glb?download=1"] = read(A + "crate.glb");
  (*served)["https://example.org/kit/crate.gltf"] = read(A + "crate.gltf");
  (*served)["https://example.org/kit/crate.bin"] = read(A + "crate.bin");
  (*served)["https://example.org/kit/textures/crate_diff.png"] = read(A + "textures/crate_diff.png");
  (*served)["https://example.org/kit/textures/crate_nor.png"] = read(A + "textures/crate_nor.png");
  plat::native::useNetwork(true);
  plat::native::setNetwork([](const plat::Request& q) {
    plat::Response r;
    std::lock_guard<std::mutex> g(lock);
    asked->push_back(q.url);
    const auto it = served->find(q.url);
    r.status = it == served->end() ? 404 : 200;
    if (it != served->end()) r.body = it->second;
    return r;
  });
}

size_t askedFor(const std::string& part) {
  std::lock_guard<std::mutex> g(lock);
  return static_cast<size_t>(std::count_if(asked->begin(), asked->end(), [&](const std::string& u) { return u.find(part) != std::string::npos; }));
}

void links() {
  struct Case {
    const char* text;
    const char* kind;
    const char* slug;
  };
  const Case cases[] = {
      {"https://polyhaven.com/a/wooden_crate_01", "polyhaven", "wooden_crate_01"},
      {"polyhaven.com/a/asphalt_02", "polyhaven", "asphalt_02"},
      {"  https://www.polyhaven.com/a/ArmChair_01\n", "polyhaven", "ArmChair_01"},
      {"http://polyhaven.com/de/a/brick_wall_02?utm=x#files", "polyhaven", "brick_wall_02"},
      {"https://polyhaven.com/zh-cn/a/rock_07/", "polyhaven", "rock_07"},
      {"HTTPS://PolyHaven.com/a/sofa_02", "polyhaven", "sofa_02"},
      // pages of theirs that are no asset
      {"https://polyhaven.com/models", "", ""},
      {"https://polyhaven.com/a/", "", ""},
      {"https://polyhaven.com/a/bad slug", "", ""},
      {"https://polyhaven.com/a/x/y/z", "", ""},
      {"https://polyhaven.com/textures/asphalt", "", ""},
      {"https://polyhaven.com/a/..%2Fevil", "", ""},
      // other sites, words
      {"https://polyhaven.com.evil.example/a/crate", "", ""},
      {"https://example.org/a/crate", "", ""},
      {"wooden crate", "", ""},
      {"", "", ""},
      {"javascript:alert(1)", "", ""},
      // files
      {"https://example.org/models/crate.glb?download=1", "file", ""},
      {"https://example.org/kit/Crate.GLTF", "file", ""},
      {"https://example.org/p/wall.jpeg#x", "file", ""},
      {"example.org/models/crate.glb", "", ""},
      {"https://example.org/models/crate.zip", "", ""},
      {"https://user@example.org/crate.glb", "", ""},
  };
  for (const Case& c : cases) {
    const PolyLink l = parseLink(c.text);
    CHECK(l.kind == c.kind && l.slug == c.slug, "'%s' read as '%s' '%s' (wanted '%s' '%s')", c.text, l.kind.c_str(), l.slug.c_str(), c.kind, c.slug);
  }
  CHECK(parseLink("https://polyhaven.com/fr/a/asphalt_02?x=1").url == "https://polyhaven.com/a/asphalt_02", "the page it names");
}

void api() {
  // what a slug is
  const PolyInfo chair = plat::native::wait(polyInfo("ArmChair_01"));
  CHECK(chair.ok() && chair.type == "models" && chair.name == "Arm Chair 01" && chair.authors == "Kirill Sannikov" && chair.polycount == 5626, "a model: %s %s", chair.type.c_str(), chair.why.c_str());
  const PolyInfo asphalt = plat::native::wait(polyInfo("asphalt_02"));
  CHECK(asphalt.ok() && asphalt.type == "textures" && std::find(asphalt.categories.begin(), asphalt.categories.end(), "road") != asphalt.categories.end(), "a texture");
  CHECK(plat::native::wait(polyInfo("kloofendal_48d_partly_cloudy_puresky")).type == "hdris", "an HDRI");
  CHECK(plat::native::wait(polyInfo("no_such_asset")).why == "ed.t26.link.unknown", "one they do not have");
  CHECK(plat::native::wait(polyInfo("bad slug")).why == "ed.t26.link.unknown" && askedFor("bad slug") == 0, "a slug that is none is not even asked for");
  // the library: by category, ordered, in pages – asked for once
  PolyQuery q;
  q.type = "models";
  q.category = "furniture";
  q.per = 4;
  const PolyPage popular = plat::native::wait(polyBrowse(q));
  CHECK(popular.total == 6 && popular.hits.size() == 4 && popular.hits[0].slug == "sofa_02" && popular.hits[0].name == "Sofa 02" && popular.hits[0].thumb.find("cdn.polyhaven.com") != std::string::npos, "the most used first (%zu of %zu, %s)", popular.hits.size(), popular.total, popular.hits.empty() ? "-" : popular.hits[0].slug.c_str());
  q.page = 1;
  const PolyPage second = plat::native::wait(polyBrowse(q));
  CHECK(second.hits.size() == 2 && second.hits[1].slug == "ArmChair_01", "the second page");
  q.page = 0;
  q.sort = "new";
  CHECK(plat::native::wait(polyBrowse(q)).hits[0].slug == "modern_arm_chair_01", "the newest first");
  q.sort = "name";
  CHECK(plat::native::wait(polyBrowse(q)).hits[0].slug == "ArmChair_01", "by name");
  q.words = "sofa";
  const PolyPage sofas = plat::native::wait(polyBrowse(q));
  CHECK(sofas.total == 3, "words looked for in what came (%zu)", sofas.total);
  q.words = "locomotive";
  CHECK(plat::native::wait(polyBrowse(q)).why == "ed.ph.none", "nothing found");
  CHECK(askedFor("/assets?") == 1, "the list asked for once (%zu)", askedFor("/assets?"));
  const std::vector<std::pair<std::string, int>> cats = plat::native::wait(polyCategories("models"));
  CHECK(cats.size() > 5 && cats[0].first == "props" && cats[0].second == 176, "the categories, the largest first, without 'all' (%s)", cats.empty() ? "-" : cats[0].first.c_str());
  CHECK(std::none_of(cats.begin(), cats.end(), [](const auto& c) { return c.first == "all" || c.first.rfind("collection", 0) == 0; }), "no collections among them");
  // a texture with its maps at 2k; without them only the colour map is fetched
  PolyOptions how;
  how.res = "2k";
  how.maps = true;
  const PolySet set = plat::native::wait(polyImportSet("asphalt_02", "textures", how));
  CHECK(set.main.ok() && set.main.meta.kind == "texture" && set.main.meta.name == "Asphalt 02" && set.main.meta.licence.spdx == "CC0-1.0" && set.main.meta.licence.author == "Rob Tuytel (Poly Haven)" && set.main.meta.licence.source == "https://polyhaven.com/a/asphalt_02",
        "the colour map with its licence: %s", set.main.why.c_str());
  CHECK(std::abs(set.main.meta.tile - 3) < 1e-3, "its real size: 3 m a picture (%.2f)", set.main.meta.tile);
  CHECK(set.maps.size() == 2 && set.maps[0].meta.role == "nor" && set.maps[1].meta.role == "arm" && set.maps[0].meta.licence.spdx == "CC0-1.0", "its normal and ARM maps (%zu)", set.maps.size());
  // (2.6 fix: each file at the resolution the limits take as it is – the normal map is 4.9 MB at 2k, over the 4 MB a picture may have: at 1k, fetched once)
  CHECK(askedFor("/2k/asphalt_02/asphalt_02_diff_2k.jpg") == 1 && askedFor("/2k/asphalt_02/asphalt_02_arm_2k.jpg") == 1 && askedFor("/2k/asphalt_02/asphalt_02_nor_gl_2k.jpg") == 0 && askedFor("/1k/asphalt_02/asphalt_02_nor_gl_1k.jpg") == 1 && askedFor("/1k/asphalt_02/asphalt_02_diff") == 0, "at the resolution asked for – but the file over the limit, at 1k straight away");
  how.maps = false;
  how.res = "";
  how.phone = true;
  const size_t before = askedFor("_arm_");
  const PolySet plain = plat::native::wait(polyImportSet("asphalt_02", "textures", how));
  CHECK(plain.main.ok() && plain.maps.empty() && askedFor("_arm_") == before && askedFor("/1k/asphalt_02/asphalt_02_diff_1k.jpg") == 1, "without the maps: the colour map alone, 1k on a phone");
  // a model with its maps inside its .glb
  how.maps = true;
  how.phone = false;
  const PolySet model = plat::native::wait(polyImportSet("ArmChair_01", "models", how));
  gltf::Model m;
  CHECK(model.main.ok() && gltf::parseGlb(model.main.bytes, m) && m.materials.size() == 1 && m.materials[0].normalTex >= 0 && model.main.meta.from == "polyhaven:ArmChair_01", "the model with its normal map: %s", model.main.why.c_str());
  CHECK(plat::native::wait(polyImportSet("kloofendal_48d_partly_cloudy_puresky", "hdris", how)).main.why == "ed.t26.link.hdri", "an HDRI is no asset to keep");
  // files at another address
  const Imported glb = plat::native::wait(linkImport("https://example.org/models/crate.glb?download=1", false));
  CHECK(glb.ok() && glb.meta.kind == "model" && glb.meta.triangles == 24 && glb.meta.name == "crate" && glb.meta.licence.spdx.empty() && glb.meta.licence.source == "https://example.org/models/crate.glb", "a .glb at an address: its licence asked, the address its source (%s, %s)", glb.why.c_str(), glb.meta.licence.source.c_str());
  const Imported kit = plat::native::wait(linkImport("https://example.org/kit/crate.gltf", false));
  CHECK(kit.ok() && kit.meta.triangles == 24 && gltf::isGlb(kit.bytes) && askedFor("example.org/kit/crate.bin") == 1, "a .gltf with its files beside it, made one .glb: %s", kit.why.c_str());
  CHECK(plat::native::wait(linkImport("https://example.org/gone/crate.glb", false)).why == "ed.t26.link.unreachable", "a file that is not there");
}

/** a Radiance picture of 16 × 8: dark, with one bright place – run-length coded as the format has it */
Bytes hdrPicture(bool rle) {
  const int w = 16, h = 8;
  std::string head = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 8 +X 16\n";
  Bytes out(head.begin(), head.end());
  for (int y = 0; y < h; y++) {
    std::vector<std::array<uint8_t, 4>> row(static_cast<size_t>(w), {60, 90, 160, 128});
    if (y == 2) row[12] = {255, 250, 240, 140};
    if (!rle) {
      for (const auto& p : row) out.insert(out.end(), p.begin(), p.end());
      continue;
    }
    out.insert(out.end(), {2, 2, 0, static_cast<uint8_t>(w)});
    for (size_t c = 0; c < 4; c++) {
      // a run where the whole row has one value, else the values as they are
      bool same = true;
      for (const auto& p : row) same = same && p[c] == row[0][c];
      if (same) out.insert(out.end(), {static_cast<uint8_t>(128 + w), row[0][c]});
      else {
        out.push_back(static_cast<uint8_t>(w));
        for (const auto& p : row) out.push_back(p[c]);
      }
    }
  }
  return out;
}

void sky() {
  for (const bool rle : {false, true}) {
    const PolySky s = skyOfHdr(hdrPicture(rle));
    CHECK(s.ok() && s.w == 16 && s.h == 8 && s.rgba && s.rgba->size() == 16 * 8 * 4, "read (%s): %s", rle ? "runs" : "flat", s.why.c_str());
    if (!s.ok()) continue;
    const auto px = [&](int x, int y) { return &(*s.rgba)[static_cast<size_t>(y * 16 + x) * 4]; };
    CHECK(px(12, 2)[0] > px(3, 5)[0] + 60 && px(3, 5)[2] > px(3, 5)[0] && px(3, 5)[3] == 255, "the bright place bright, the sky blue (%d, %d %d %d)", px(12, 2)[0], px(3, 5)[0], px(3, 5)[1], px(3, 5)[2]);
    CHECK(std::abs(s.sunTurn - (12.5 / 16) * 2 * 3.14159265358979) < 1e-6 && s.sunUp > 0.5, "the sun where it is brightest (%.2f, %.2f)", s.sunTurn, s.sunUp);
  }
  CHECK(!skyOfHdr(Bytes{'n', 'o'}).ok() && skyOfHdr(Bytes{'n', 'o'}).why == "ed.t26.sky.unreadable", "what is none is refused");
  Bytes cut = hdrPicture(true);
  cut.resize(cut.size() - 9);
  CHECK(!skyOfHdr(cut).ok(), "one cut short is refused");
}

void screen() {
  forgetDevice();
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::localStorage().removeItem(POLY_FAVS_KEY);
  patch::resetImportLimits();
  skinmat::setDetailed(true);
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  std::string opened, put, said;
  int skies = 0;
  AssetsHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.openPanel = [&opened](const std::string& name) { opened = "panel:" + name; };
  h.phone = [] { return false; };
  h.say = [&said](const std::string& words) { said = words; };
  h.putPicture = [&put](const std::string& asset) { put = asset; };
  h.setSky = [&skies](const PolySky* sky) {
    skies += sky ? 1 : -1;
    return true;
  };
  AssetsUi ui(std::move(h));
  // the field is there, whatever the tab
  {
    El into = dom::el("div");
    ui.panel(into);
    const std::vector<El> rows = into.querySelectorAll(".ed-t26-link");
    CHECK(rows.size() == 1 && rows[0].querySelectorAll("input").size() == 1, "the link field at the top of the library");
  }
  // what is no link: said, nothing asked
  const size_t calls = askedFor("api.polyhaven.com");
  plat::native::wait(ui.openLink("wooden crate"));
  CHECK(!ui.pending && ui.status.find("not a link") != std::string::npos && askedFor("api.polyhaven.com") == calls, "words are no link: %s", ui.status.c_str());
  plat::native::wait(ui.openLink("https://polyhaven.com/models/furniture"));
  CHECK(!ui.pending && ui.status.find("not an asset") != std::string::npos, "a page that is no asset: %s", ui.status.c_str());
  plat::native::wait(ui.openLink("https://polyhaven.com/a/no_such_asset"));
  CHECK(!ui.pending && !ui.busy && !ui.status.empty(), "an asset they do not have: %s", ui.status.c_str());

  // --- a model's link: pasted (1) – here with the button that reads the clipboard –, "Keep" (2), then the tap that puts it down ---
  plat::native::clipboard.reset();
  plat::native::wait(ui.pasteLink());
  CHECK(!ui.pending && ui.status.find("clipboard") != std::string::npos, "an empty clipboard is said: %s", ui.status.c_str());
  {
    El into = dom::el("div");
    ui.panel(into);
    bool button = false;
    for (const El& b : into.querySelectorAll(".ed-btn")) button = button || b.dataset("act") == "link-paste";
    CHECK(button, "the field has its Paste button");
  }
  plat::native::clipboard = " https://polyhaven.com/a/ArmChair_01 ";
  plat::native::wait(ui.pasteLink());
  CHECK(ui.pending && ui.pending->ok() && ui.pending->meta.kind == "model" && ui.pending->meta.name == "Arm Chair 01" && ui.pending->meta.licence.spdx == "CC0-1.0" && ui.link.empty(), "the sheet with its licence filled in: %s", ui.pending ? ui.pending->why.c_str() : ui.status.c_str());
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("Memory when drawn") != std::string::npos, "what it costs is said: %s", into.textContent().substr(0, 200).c_str());
    CHECK(press(into, "act", "keep"), "Keep");
  }
  const std::string chair = ui.lastKept;
  CHECK(!chair.empty() && ui.tool == "place" && ui.placing == chair && opened == "panel:", "placing armed at once, the picture free (%s, %s)", ui.tool.c_str(), opened.c_str());
  CHECK(ui.tapped(230, 50, 120) && ui.tool.empty(), "the tap");
  bool stands = false;
  for (const TileObject& o : p.west().header.objects) stands = stands || (o.k == "model" && o.a == chair && std::abs(o.x - 230) < 0.01 && std::abs(o.z - 120) < 0.01);
  CHECK(stands, "the model stands in the world");
  CHECK(patch::Assets::get().meta(chair) && patch::Assets::get().meta(chair)->from == "polyhaven:ArmChair_01", "where it came from is kept");

  // --- a texture's link: kept with its maps, then asked where it goes ---
  plat::native::wait(ui.openLink(" https://polyhaven.com/de/a/asphalt_02?ref=x "));
  CHECK(ui.pending && ui.pending->meta.kind == "texture" && ui.pendingMaps.size() == 2 && ui.tab == "polyhaven", "the texture's sheet, its maps with it (%zu)", ui.pendingMaps.size());
  const std::string asphalt = ui.keepPending();
  const patch::AssetMeta* am = patch::Assets::get().meta(asphalt);
  CHECK(am && !am->nor.empty() && !am->arm.empty() && patch::Assets::get().meta(am->nor) && patch::Assets::get().meta(am->nor)->role == "nor" && patch::Assets::get().meta(am->arm)->role == "arm", "kept: the picture names its normal and ARM maps");
  CHECK(put == asphalt && opened == "panel:", "and it is asked where it goes (the surface tool gets it)");
  CHECK(patch::Assets::get().mine().size() == 2, "the library lists the chair and the asphalt, not the maps by themselves (%zu)", patch::Assets::get().mine().size());
  {
    // a patch that uses the picture carries its maps
    patch::PatchDoc doc;
    patch::Op o;
    o.op = "area";
    o.id = "a1";
    o.p = {0, 0, 10, 0, 10, 10};
    o.rule = Json::makeObject();
    o.rule.set("tex", patch::texRecord(asphalt, 3, 0, "ground"));
    doc.ops.push_back(o);
    const std::vector<std::string> named = patch::assetsNamed(doc);
    CHECK(named.size() == 3 && named[0] == asphalt && std::find(named.begin(), named.end(), am->nor) != named.end() && std::find(named.begin(), named.end(), am->arm) != named.end(), "a patch names the picture and its maps (%zu)", named.size());
  }

  // --- an HDRI's link: the sky of the session ---
  (*served)[readJson("tests/fixtures/polyhaven/files_kloofendal_48d_partly_cloudy_puresky.json").at("hdri").at("1k").at("hdr").at("url").asStr()] = hdrPicture(true);
  plat::native::wait(ui.openLink("https://polyhaven.com/a/kloofendal_48d_partly_cloudy_puresky"));
  CHECK(skies == 1 && ui.skyName.find("Kloofendal") == 0 && !ui.pending && askedFor("Tonemapped") == 0, "the sky set, from the small .hdr (%d, %s, %s)", skies, ui.skyName.c_str(), ui.status.c_str());
  {
    ui.tab = "limits";
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("Sky while editing") != std::string::npos && press(into, "act", "skyOff") && skies == 0 && ui.skyName.empty(), "and the game's own sky again");
  }

  // --- a file's link ---
  plat::native::wait(ui.openLink("https://example.org/models/crate.glb?download=1"));
  CHECK(ui.pending && ui.pending->ok() && ui.pending->meta.licence.spdx.empty() && ui.tab == "mine", "a file at an address: its sheet asks the licence");
  CHECK(ui.keepPending().empty(), "not kept without one");
  ui.pending->meta.licence.spdx = "CC0-1.0";
  const std::string crate = ui.keepPending();
  CHECK(!crate.empty() && ui.tool == "place" && ui.placing == crate, "kept: armed for placing");
  ui.cancel();

  // --- the favourites; the library's pages on the screen ---
  ui.tab = "polyhaven";
  ui.polyType = "models";
  ui.polyCategory = "furniture";
  plat::native::wait(ui.browse());
  CHECK(ui.hits.size() == 6 && ui.polyTotal == 6, "the category on the screen (%zu)", ui.hits.size());
  plat::native::wait(ui.loadCategories());
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.querySelectorAll(".ed-asset-hit").size() == 6 && into.textContent().find("Page 1 of 1") != std::string::npos && into.textContent().find("Import all shown (6)") != std::string::npos, "its cards, the page, everything at once");
    CHECK(into.textContent().find("props · 176") != std::string::npos, "the categories to tap");
    bool starred = false;
    for (const El& b : into.querySelectorAll(".ed-btn"))
      if (b.dataset("act") == "ph-fav" && b.dataset("slug") == "sofa_02" && !starred) {
        b.click();
        starred = true;
      }
    CHECK(starred && polyFavourite("models", "sofa_02") && polyFavourites().size() == 1, "a favourite kept");
    CHECK(press(into, "act", "ph-favs") && ui.polyView == "favs", "the favourites' view");
  }
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.querySelectorAll(".ed-asset-hit").size() == 1, "shows it");
    CHECK(press(into, "act", "ph-used") && ui.polyView == "used", "what this map uses");
  }
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("Arm Chair 01") != std::string::npos && into.textContent().find("Asphalt 02") == std::string::npos, "the chair that was put down, not the asphalt that lies nowhere yet");
  }
  setPolyFavourite("models", "sofa_02", false);
  CHECK(polyFavourites().empty(), "a favourite forgotten");
  skinmat::forgetDetailed();
}

}  // namespace

int main() {
  plat::native::wait(loadTexts("en"));
  network();
  links();
  api();
  sky();
  screen();
  plat::native::useNetwork(false);
  if (failures) {
    std::printf("polyhaven_link_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("polyhaven_link_test: ok");
  return 0;
}
