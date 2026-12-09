// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The picture from the air, 2.6.0 (lane x – ui/editor/aerial.h; docs/EDITOR.md 4.12, as built 2.6.0):
 *
 *  - a WMTS's capabilities read: its layers in Web Mercator become addresses of tiles – by its own template (REST) or
 *    by key and value; a layer only in another frame is left out;
 *  - a WMS in another frame (EPSG:3857, EPSG:4326) asked as tiles of Web Mercator, each by its box in that frame – the
 *    numbers of the box checked for two tiles;
 *  - the open services of the neighbouring countries: addresses of tiles, each with a licence; one tapped is the own
 *    service;
 *  - the player's picture file kept on the device: a new panel (the next visit) has it back, where it lay; forgotten;
 *  - the world's outlines over the picture: the kerbs of the town's roads, off by the switch, none while the picture
 *    is off;
 *  - what is kept of the new choices.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor_townmap.h"
#include "engine/engine.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "reality/aerial.h"
#include "ui/editor/aerial.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using dom::El;
using edtest::TownMap;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

const char* const CAPS = R"(<?xml version="1.0" encoding="UTF-8"?>
<Capabilities xmlns="http://www.opengis.net/wmts/1.0" xmlns:ows="http://www.opengis.net/ows/1.1" xmlns:xlink="http://www.w3.org/1999/xlink" version="1.0.0">
  <ows:OperationsMetadata>
    <ows:Operation name="GetTile">
      <ows:DCP><ows:HTTP><ows:Get xlink:href="https://wmts.test/service?"/></ows:HTTP></ows:DCP>
    </ows:Operation>
  </ows:OperationsMetadata>
  <Contents>
    <Layer>
      <ows:Title>Orthophoto 2025</ows:Title>
      <ows:Identifier>dop</ows:Identifier>
      <Style isDefault="true"><ows:Identifier>normal</ows:Identifier></Style>
      <Format>image/jpeg</Format>
      <TileMatrixSetLink><TileMatrixSet>UTM32</TileMatrixSet></TileMatrixSetLink>
      <TileMatrixSetLink><TileMatrixSet>WebMercatorQuad</TileMatrixSet></TileMatrixSetLink>
      <ResourceURL format="image/jpeg" resourceType="tile" template="https://wmts.test/tiles/dop/{Style}/{TileMatrixSet}/{TileMatrix}/{TileRow}/{TileCol}.jpg?a=1&amp;b=2"/>
    </Layer>
    <Layer>
      <ows:Title>Without a template</ows:Title>
      <ows:Identifier>plain</ows:Identifier>
      <Style><ows:Identifier>default</ows:Identifier></Style>
      <Format>image/png</Format>
      <TileMatrixSetLink><TileMatrixSet>google</TileMatrixSet></TileMatrixSetLink>
    </Layer>
    <Layer>
      <ows:Title>Only in UTM</ows:Title>
      <ows:Identifier>utm</ows:Identifier>
      <TileMatrixSetLink><TileMatrixSet>UTM32</TileMatrixSet></TileMatrixSetLink>
      <ResourceURL format="image/png" resourceType="tile" template="https://wmts.test/utm/{TileMatrix}/{TileRow}/{TileCol}.png"/>
    </Layer>
    <TileMatrixSet>
      <ows:Identifier>UTM32</ows:Identifier>
      <ows:SupportedCRS>urn:ogc:def:crs:EPSG::25832</ows:SupportedCRS>
      <TileMatrix><ows:Identifier>0</ows:Identifier><ScaleDenominator>17471320.75</ScaleDenominator></TileMatrix>
    </TileMatrixSet>
    <TileMatrixSet>
      <ows:Identifier>WebMercatorQuad</ows:Identifier>
      <ows:SupportedCRS>urn:ogc:def:crs:EPSG::3857</ows:SupportedCRS>
      <TileMatrix><ows:Identifier>0</ows:Identifier><ScaleDenominator>559082264.0287178</ScaleDenominator></TileMatrix>
      <TileMatrix><ows:Identifier>1</ows:Identifier><ScaleDenominator>279541132.0143589</ScaleDenominator></TileMatrix>
    </TileMatrixSet>
    <TileMatrixSet>
      <ows:Identifier>google</ows:Identifier>
      <ows:SupportedCRS>EPSG:900913</ows:SupportedCRS>
      <TileMatrix><ows:Identifier>google:0</ows:Identifier><ScaleDenominator>559082264.0287178</ScaleDenominator></TileMatrix>
    </TileMatrixSet>
  </Contents>
</Capabilities>
)";

void services() {
  std::printf("  other services\n");
  const std::vector<WmtsLayer> layers = parseWmtsCapabilities(CAPS);
  CHECK(layers.size() == 2, "two layers in Web Mercator (%zu)", layers.size());
  if (layers.size() == 2) {
    CHECK(layers[0].id == "dop" && layers[0].title == "Orthophoto 2025" && layers[0].tiles == "https://wmts.test/tiles/dop/normal/WebMercatorQuad/{z}/{y}/{x}.jpg?a=1&b=2", "its own template: %s", layers[0].tiles.c_str());
    CHECK(layers[1].id == "plain" &&
              layers[1].tiles == "https://wmts.test/service?SERVICE=WMTS&REQUEST=GetTile&VERSION=1.0.0&LAYER=plain&STYLE=default&FORMAT=image/png&TILEMATRIXSET=google&TILEMATRIX=google:{z}&TILEROW={y}&TILECOL={x}",
          "by key and value, the matrix's prefix kept: %s", layers[1].tiles.c_str());
    for (const WmtsLayer& l : layers) CHECK(aerialAddressOk(l.tiles) && aerialAddressTiles(l.tiles), "an address of tiles: %s", l.tiles.c_str());
  }
  CHECK(parseWmtsCapabilities("<html>no</html>").empty() && wmtsAddress("https://x.test/1.0.0/WMTSCapabilities.xml") && wmtsAddress("https://x.test/wmts?service=WMTS&request=GetCapabilities") && !wmtsAddress("https://x.test/wms"),
        "what is no capabilities has no layer; which addresses are of a WMTS");

  // a WMS in Web Mercator, in latitude and longitude
  AerialSource src;
  src.wms = wmsTiles("https://wms.test/ows?map=a", "ortho", "EPSG:3857");
  CHECK(aerialAddressOk(src.wms) && aerialAddressTiles(src.wms) && src.wms.find("CRS=EPSG:3857") != std::string::npos && src.wms.find("&LAYERS=ortho") != std::string::npos, "asked as tiles: %s", src.wms.c_str());
  AerialTile whole;
  whole.src = &src;
  whole.level = 0;
  const std::string all = aerialUrl(whole);
  CHECK(all.find("BBOX=-20037508.34,-20037508.34,20037508.34,20037508.34") != std::string::npos, "zoom 0: the whole of Web Mercator (%s)", all.c_str());
  AerialSource lat;
  lat.wms = wmsTiles("https://wms.test/ows", "ortho", "EPSG:4326");
  AerialTile ne;
  ne.src = &lat;
  ne.level = 1;
  ne.col = 1;
  ne.row = 0;
  const std::string q = aerialUrl(ne);
  CHECK(q.find("CRS=EPSG:4326") != std::string::npos && q.find("BBOX=0,0,85.0511288,180") != std::string::npos, "the north-east quarter in latitude and longitude, south first (%s)", q.c_str());

  // the neighbours' open pictures
  CHECK(AERIAL_ABROAD().size() >= 5, "the neighbours' services");
  for (const AerialAbroad& a : AERIAL_ABROAD())
    CHECK(aerialAddressOk(a.address) && aerialAddressTiles(a.address) && !a.licence.empty() && a.country.size() == 2, "%s: an address of tiles with a licence", a.country.c_str());

  // what is kept
  AerialPrefs p;
  p.crs = "EPSG:4326";
  p.outlines = false;
  p.file = "plan.png";
  p.fileFit = std::array<double, 6>{0.5, 0, 10, 0, 0.5, 20};
  p.fileDerive = 1;
  const AerialPrefs back = AerialPrefs::fromText(p.toText());
  CHECK(back.crs == "EPSG:4326" && !back.outlines && back.file == "plan.png" && back.fileFit && (*back.fileFit)[2] == 10 && back.fileDerive == 1, "kept and read back");
  CHECK(AerialPrefs::fromText("{}").crs == "EPSG:25832" && AerialPrefs::fromText("{}").outlines && AerialPrefs::fromText("{\"crs\":\"EPSG:9999\"}").crs == "EPSG:25832", "the usual where nothing is said");
}

/** a small picture as the bytes of a PNG file */
Bytes pictureBytes() {
  const Canvas c(8, 4);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#3a7");
  g.fillRect(0, 0, 8, 4);
  const std::string url = c.toDataURL("image/png");
  const std::string b64 = url.substr(url.find(',') + 1);
  Bytes out;
  int bits = 0, have = 0;
  for (char ch : b64) {
    int v = -1;
    if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
    else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
    else if (ch >= '0' && ch <= '9') v = ch - '0' + 52;
    else if (ch == '+') v = 62;
    else if (ch == '/') v = 63;
    if (v < 0) continue;
    bits = (bits << 6) | v;
    have += 6;
    if (have >= 8) {
      have -= 8;
      out.push_back(static_cast<uint8_t>((bits >> have) & 255));
    }
  }
  return out;
}

void panel() {
  std::printf("  the panel\n");
  edtest::forgetDevice();
  plat::localStorage().removeItem(AERIAL_KEY);
  plat::native::wait(plat::blobs().remove(AERIAL_PICTURE_BLOB));
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  const El ui = dom::el("div"), canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 2, 0.1, 3000);
  std::unique_ptr<Shell> shell;
  std::unique_ptr<AerialPanel> aerial;
  const auto t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [](double, double) { return 100.0; };
  host.panels["aerial"] = [&](const El& into) { aerial->panel(into); };
  host.outlines = [&] { return aerial->outlines(); };
  shell = std::make_unique<Shell>(host);
  Bytes file = pictureBytes();
  const auto hostFor = [&]() {
    AerialHost ah;
    ah.editor = &ed;
    ah.t = t;
    ah.redraw = [&] { shell->refresh(); };
    ah.root = shell->root;
    ah.ui = ui;
    ah.canvas = canvas;
    ah.view = [&]() -> const EditCamera* { return &shell->view; };
    ah.setTop = [&](bool top) { shell->view.setTop(top); };
    ah.metresPerPixel = [&] { return shell->metresPerPixel(); };
    ah.origin = [] { return std::array<double, 2>{528000, 5678000}; };
    ah.load = [](std::string) -> Task<Image> { co_return Image(); };
    ah.pick = [&](std::string accept) -> Task<std::optional<plat::PickedFile>> {
      co_await plat::sleep(0);
      if (accept.find(".jgw") != std::string::npos) {
        const std::string world = "2\n0\n0\n-2\n528101\n5677999\n";
        co_return plat::PickedFile{"plan.pgw", Bytes(world.begin(), world.end())};
      }
      co_return plat::PickedFile{"plan.png", file};
    };
    return ah;
  };
  aerial = std::make_unique<AerialPanel>(hostFor());
  shell->open(100, 100, 100);
  shell->frame(*camera);

  // the picture file, kept for the next visit
  CHECK(plat::native::wait(aerial->takePicture(plat::PickedFile{"plan.png", file})) && aerial->takeWorldFile("2\n0\n0\n-2\n528101\n5677999\n"), "a picture and its world file");
  CHECK(plat::native::wait(plat::blobs().get(AERIAL_PICTURE_BLOB)).has_value(), "its bytes are kept on the device");
  const std::optional<PictureFit> fit = aerial->fit;
  aerial.reset();
  aerial = std::make_unique<AerialPanel>(hostFor());
  for (int i = 0; i < 20 && !aerial->fit; i++) plat::native::wait(plat::sleep(1));
  CHECK(aerial->prefs.source == "file" && aerial->fileName == "plan.png" && aerial->fit && fit && std::abs((*aerial->fit)[2] - (*fit)[2]) < 1e-9 && std::abs((*aerial->fit)[0] - 2) < 1e-9, "the next visit has it back, where it lay");
  {
    const El into = dom::el("div");
    aerial->panel(into);
    El forget = into.querySelector(".ed-aerial-forget");
    CHECK(forget && into.querySelector(".ed-aerial-kept"), "the panel says it is kept, and offers to forget it");
    if (forget) forget.click();
    plat::native::wait(plat::sleep(1));
    CHECK(!aerial->fit && !plat::native::wait(plat::blobs().get(AERIAL_PICTURE_BLOB)).has_value(), "forgotten: gone from the device");
  }
  aerial.reset();
  aerial = std::make_unique<AerialPanel>(hostFor());
  plat::native::wait(plat::sleep(1));
  CHECK(aerial->prefs.source == "open" && !aerial->fit, "the next visit: the open pictures");

  // the outlines of the world over the picture
  CHECK(aerial->outlines().empty(), "none while the picture is off");
  aerial->setOn(true);
  shell->frame(*camera);
  std::vector<ShellOutline> lines = aerial->outlines();
  size_t kerbs = 0;
  for (const ShellOutline& o : lines) kerbs += o.cls == "aerial-ol kerb" && !o.closed ? 1 : 0;
  CHECK(shell->view.top && kerbs >= 4, "on, from above: the kerbs of the town's roads (%zu)", kerbs);
  {
    const El into = dom::el("div");
    aerial->panel(into);
    El sw = into.querySelector(".ed-aerial-outlines");
    CHECK(sw && sw.getAttribute("aria-checked") == "true", "the switch is on");
    if (sw) sw.click();
    CHECK(aerial->outlines().empty() && !AerialPrefs::fromText(*plat::localStorage().getItem(AERIAL_KEY)).outlines, "off: none, and kept so");
  }

  // a neighbour's service tapped; a WMTS read
  {
    El into = dom::el("div");
    aerial->prefs.source = "own";
    aerial->panel(into);
    const std::vector<El> abroad = into.querySelectorAll(".ed-aerial-abroad");
    CHECK(abroad.size() == AERIAL_ABROAD().size(), "the neighbours' services listed (%zu)", abroad.size());
    for (const El& b : abroad)
      if (b.dataset("country") == "AT") b.click();
    CHECK(aerial->prefs.address == AERIAL_ABROAD()[0].address && aerial->prefs.derive == 1 && aerial->prefs.licence.find("CC BY") == 0 && aerial->tracing().size() == 1, "Austria's: the own service, traced with its licence");
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "fahrsim-aerial26";
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "WMTSCapabilities.xml") << CAPS;
    plat::native::mount("https://caps.test/", dir.string());
    aerial->prefs.address = "https://caps.test/WMTSCapabilities.xml";
    into = dom::el("div");
    aerial->panel(into);
    El read = into.querySelector(".ed-aerial-wmts");
    CHECK(read && !into.querySelector(".ed-aerial-crs"), "an address of capabilities: \"Read the service's layers\"");
    CHECK(plat::native::wait(aerial->readWmts()) && aerial->wmtsLayers.size() == 2, "read: two layers");
    into = dom::el("div");
    aerial->panel(into);
    const std::vector<El> layers = into.querySelectorAll(".ed-aerial-wmts-layer");
    CHECK(layers.size() == 2, "listed");
    if (!layers.empty()) layers[0].click();
    CHECK(aerial->prefs.address == "https://wmts.test/tiles/dop/normal/WebMercatorQuad/{z}/{y}/{x}.jpg?a=1&b=2" && aerialAddressTiles(aerial->prefs.address), "the layer chosen is the own service's tiles");
    plat::native::unmount("https://caps.test/");
    std::filesystem::remove_all(dir);
    // a WMS: its frame chosen
    aerial->prefs.address = "https://wms.test/ows";
    into = dom::el("div");
    aerial->panel(into);
    El merc;
    for (const El& b : into.querySelectorAll(".ed-aerial-crs .ed-choice"))
      if (b.dataset("crs") == "EPSG:3857") merc = b;
    CHECK(merc, "a WMS: its frame can be chosen");
    if (merc) merc.click();
    CHECK(aerial->prefs.crs == "EPSG:3857", "Web Mercator chosen");
  }
  aerial.reset();
  shell.reset();
  plat::localStorage().removeItem(AERIAL_KEY);
  edtest::forgetDevice();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  services();
  panel();
  if (failures) {
    std::printf("editor_aerial26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_aerial26_test: ok\n");
  return 0;
}
