// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 6): the limits for imported files are the player's – "currently hard fixed at 8 MB, want
 * sometimes more / or disable limit".
 *
 *  - the presets (phone, desktop, large, none), each value by itself, the steps of − / +, kept on the device and read
 *    again, the device's own again;
 *  - **a model of 30 MB**: refused with the desktop's limits (the sheet says so and offers the way to the limits – not
 *    just "too large"), imported and kept with the limit "none", and with a model limit raised to 32 MB alone;
 *  - triangles and pictures held to their own limits; a picture made smaller by the limit's side, not at all without one;
 *  - "Reduce": a model's pictures drawn smaller inside its .glb (the file packed anew: smaller, still the same model),
 *    a picture's too; what an import costs in the picture's memory;
 *  - the screen: the tab "Limits" of the library – presets, a value's − / +, "No limit", the server's limit said.
 */
#include <algorithm>
#include <fstream>

#include "editor/tools/asset.h"
#include "editor_things.h"
#include "engine/gltf.h"
#include "patch/assets.h"
#include "platform/canvas.h"
#include "platform/dom.h"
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

bool press(const El& where, const char* attr, const std::string& value, const std::string& key = "") {
  for (const El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value && (key.empty() || b.dataset("key") == key) && !b.disabled()) {
      b.click();
      return true;
    }
  return false;
}

/** the crate as a .glb with `extra` bytes more in its buffer (a model as heavy as one likes) and, if asked, a picture of `side` pixels as its colour picture */
Bytes heavyCrate(size_t extra, int side = 0) {
  std::string doc;
  {
    const Bytes j = read("tests/fixtures/assets/crate.gltf");
    doc.assign(j.begin(), j.end());
  }
  Json d;
  const bool ok = Json::parse(doc, d);
  assert(ok);
  (void)ok;
  static Bytes pad, bin, diff, nor, big;
  bin = read("tests/fixtures/assets/crate.bin");
  diff = read("tests/fixtures/assets/textures/crate_diff.png");
  nor = read("tests/fixtures/assets/textures/crate_nor.png");
  if (extra > 0) {
    pad.assign(extra, 7);
    Json b = Json::makeObject();
    b.set("uri", Json("pad.bin"));
    b.set("byteLength", Json(static_cast<double>(extra)));
    d.object["buffers"].push(std::move(b));
  }
  if (side > 0) {
    // a picture with something in it (a canvas's PNG of flat colour would weigh nothing)
    Canvas c(side, side);
    Ctx2D g = c.getContext2D();
    for (int y = 0; y < side; y += 2)
      for (int x = 0; x < side; x += 2) {
        char colour[8];
        std::snprintf(colour, sizeof colour, "#%02x%02x%02x", (x * 7 + y * 3) % 256, (x * 13 + y) % 256, (x + y * 11) % 256);
        g.fillStyle(colour);
        g.fillRect(x, y, 2, 2);
      }
    const std::string url = c.toDataURL("image/png");
    big = base64Decode(url.substr(url.find(',') + 1));
  }
  std::string why;
  const Bytes glb = gltf::packGlb(d.stringify(), [&](const std::string& uri) -> const Bytes* {
    if (uri == "pad.bin") return &pad;
    if (uri == "crate.bin") return &bin;
    if (uri == "textures/crate_diff.png") return side > 0 ? &big : &diff;
    if (uri == "textures/crate_nor.png") return &nor;
    return nullptr;
  }, &why);
  assert(!glb.empty());
  return glb;
}

void values() {
  plat::localStorage().removeItem(patch::LIMITS_KEY);
  patch::resetImportLimits();
  const patch::ImportLimits phone = patch::importLimits(true), desk = patch::importLimits(false);
  CHECK(phone.preset == "phone" && phone.modelBytes == 2.0 * (1 << 20) && phone.triangles == 20000 && phone.textureSide == 1024, "a phone's own");
  CHECK(desk.preset == "desktop" && desk.modelBytes == 8.0 * (1 << 20) && desk.triangles == 100000 && desk.textureSide == 2048 && desk.textureBytes == 4.0 * (1 << 20) && !patch::ownImportLimits(), "a desktop's own: 8 MB, as it was fixed before");
  const patch::ImportLimits large = patch::limitsPreset("large"), none = patch::limitsPreset("none");
  CHECK(large.modelBytes == 64.0 * (1 << 20) && large.textureSide == 4096, "large: 64 MB");
  CHECK(none.modelBytes == 0 && none.triangles == 0 && none.textureBytes == 0 && none.textureSide == 0 && none.patchBytes == 0, "none: nothing limited");
  CHECK(!patch::ImportLimits::over(1e12, 0) && patch::ImportLimits::over(9, 8) && !patch::ImportLimits::over(8, 8), "0 allows everything");
  // the steps of − / +
  CHECK(patch::limitStep("modelBytes", 8.0 * (1 << 20), true) == 16.0 * (1 << 20) && patch::limitStep("modelBytes", 8.0 * (1 << 20), false) == 4.0 * (1 << 20), "8 MB: 16 up, 4 down");
  CHECK(patch::limitStep("modelBytes", 1024.0 * (1 << 20), true) == 0 && patch::limitStep("modelBytes", 0, false) == 1024.0 * (1 << 20) && patch::limitStep("modelBytes", 0, true) == 0, "beyond the largest: no limit, and back");
  CHECK(patch::limitStep("modelBytes", 1 << 20, false) == (1 << 20), "not below the smallest");
  CHECK(patch::limitStep("triangles", 100000, true) == 160000 && patch::limitStep("triangles", 100000, false) == 80000, "a value between the steps goes to the next one (%.0f, %.0f)", patch::limitStep("triangles", 100000, true), patch::limitStep("triangles", 100000, false));
  CHECK(patch::limitStep("textureSide", 2048, true) == 4096, "a picture's side");
  // each by itself; kept on the device
  patch::ImportLimits mine = desk;
  patch::setLimitValue(mine, "modelBytes", 32.0 * (1 << 20));
  CHECK(mine.preset == "custom" && mine.triangles == 100000, "one value changed: the others stay");
  patch::setImportLimits(mine);
  CHECK(patch::ownImportLimits() && patch::importLimits(true).modelBytes == 32.0 * (1 << 20) && patch::importLimits(false).preset == "custom", "the player's, on a phone as on a desktop");
  const std::optional<std::string> kept = plat::localStorage().getItem(patch::LIMITS_KEY);
  CHECK(kept && kept->find("\"modelBytes\":33554432") != std::string::npos, "kept on the device: %s", kept ? kept->c_str() : "-");
  patch::setLimitValue(mine, "modelBytes", 8.0 * (1 << 20));
  CHECK(mine.preset == "desktop", "the values of a preset are that preset");
  patch::resetImportLimits();
  CHECK(!patch::ownImportLimits() && patch::importLimits(false).modelBytes == 8.0 * (1 << 20) && !plat::localStorage().getItem(patch::LIMITS_KEY), "the device's own again");
}

void heavy() {
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  patch::resetImportLimits();
  const Bytes glb = heavyCrate(30u << 20);
  CHECK(glb.size() > (30u << 20) && glb.size() < (31u << 20), "a model of 30 MB (%zu)", glb.size());
  // the desktop's limits: refused – and nothing keeps it by another way
  Imported im = importModel("big_crate.glb", glb, false);
  CHECK(im.why == "ed.asset.why.big" && im.meta.triangles == 24 && !im.bytes.empty(), "over 8 MB: %s", im.why.c_str());
  im.meta.licence.spdx = "CC0-1.0";
  im.meta.licence.own = true;
  std::string why;
  CHECK(!patch::Assets::get().keep(im.meta, glb, false, &why) && why == "ed.asset.why.big", "the library does not keep it either");
  // the model's limit alone raised to 32 MB
  patch::ImportLimits l = patch::importLimits(false);
  patch::setLimitValue(l, "modelBytes", 32.0 * (1 << 20));
  patch::setImportLimits(l);
  CHECK(importModel("big_crate.glb", glb, false).ok(), "with 32 MB allowed it is read");
  // no limit
  patch::setImportLimits(patch::limitsPreset("none"));
  im = importModel("big_crate.glb", glb, true);
  CHECK(im.ok(), "no limit – on a phone too: %s", im.why.c_str());
  im.meta.licence.spdx = "CC0-1.0";
  im.meta.licence.own = true;
  const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(im.meta, glb, true, &why);
  CHECK(kept && kept->bytes == glb.size() && patch::Assets::get().bytes(kept->id), "and kept: 30 MB in the library (%s)", why.c_str());
  // triangles have their own limit
  patch::ImportLimits few = patch::limitsPreset("desktop");
  patch::setLimitValue(few, "triangles", 20);
  patch::setImportLimits(few);
  CHECK(importModel("crate.glb", read("tests/fixtures/assets/crate.glb"), false).why == "ed.asset.why.triangles", "24 triangles over a limit of 20");
  patch::setLimitValue(few, "triangles", 0);
  patch::setImportLimits(few);
  CHECK(importModel("crate.glb", read("tests/fixtures/assets/crate.glb"), false).ok(), "and with no limit on them");
  patch::resetImportLimits();
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
}

void pictures() {
  patch::resetImportLimits();
  // a picture of 600 pixels: as it is on a desktop (2048), made 256 with that limit, as it is without any
  Canvas c(600, 300);
  Ctx2D g = c.getContext2D();
  g.fillStyle("#804020");
  g.fillRect(0, 0, 600, 300);
  const std::string url = c.toDataURL("image/png");
  const Bytes png = base64Decode(url.substr(url.find(',') + 1));
  Imported im = plat::native::wait(readImport("wall.png", png, false));
  CHECK(im.ok() && im.meta.w == 600 && im.meta.h == 300, "as it is (%d × %d)", im.meta.w, im.meta.h);
  patch::ImportLimits l = patch::importLimits(false);
  patch::setLimitValue(l, "textureSide", 256);
  patch::setImportLimits(l);
  im = plat::native::wait(readImport("wall.png", png, false));
  CHECK(im.ok() && im.meta.w == 256 && im.meta.h == 128 && std::find(im.notes.begin(), im.notes.end(), "smaller") != im.notes.end(), "made smaller by the limit's side (%d × %d)", im.meta.w, im.meta.h);
  patch::setImportLimits(patch::limitsPreset("none"));
  im = plat::native::wait(readImport("wall.png", png, true));
  CHECK(im.ok() && im.meta.w == 600, "no limit: as it is, on a phone too");
  // what it costs when drawn: its pixels × 4 and a third more for the smaller copies
  CHECK(std::abs(importMemory(im) - 600.0 * 300 * 4 * 4 / 3) < 1 && importSide(im) == 600, "its memory (%.0f)", importMemory(im));
  // "Reduce": the picture drawn smaller
  const Imported smaller = plat::native::wait(reduceImport(im, false, 300));
  CHECK(smaller.ok() && smaller.meta.w == 300 && smaller.meta.h == 150 && importMemory(smaller) < importMemory(im) / 3.9, "reduced to 300 (%d × %d)", smaller.meta.w, smaller.meta.h);
  CHECK(plat::native::wait(reduceImport(smaller, false, 300)).meta.w == 300, "nothing to make smaller: as it came");
  patch::resetImportLimits();
}

void reduce() {
  patch::setImportLimits(patch::limitsPreset("none"));
  // a model whose colour picture is 512 pixels
  const Bytes glb = heavyCrate(0, 512);
  const Imported im = importModel("painted_crate.glb", glb, false);
  CHECK(im.ok() && importSide(im) == 512, "a model with a picture of 512 pixels (%d): %s", importSide(im), im.why.c_str());
  int w = 0, h = 0;
  gltf::Model before;
  CHECK(gltf::parseGlb(glb, before) && before.images.size() == 2 && gltf::imageSize(before.images[0].bytes, w, h) && w == 512 && h == 512, "measured from its bytes");
  CHECK(std::abs(importMemory(im) - patch::modelMemory(24, 512.0 * 512 + 1)) < 1, "its memory: the triangles and both pictures (%.0f)", importMemory(im));
  Imported named = im;
  named.meta.name = "Painted crate";
  named.meta.licence.spdx = "CC0-1.0";
  named.meta.from = "polyhaven:painted_crate";
  const Imported smaller = plat::native::wait(reduceImport(named, false, 128));
  gltf::Model after;
  CHECK(smaller.ok() && gltf::parseGlb(smaller.bytes, after) && after.triangles == 24 && after.images.size() == 2 && after.materials[0].baseTex == 0 && after.materials[0].normalTex == 1, "reduced: still the same model");
  CHECK(gltf::imageSize(after.images[0].bytes, w, h) && w == 128 && h == 128 && importSide(smaller) == 128, "its picture 128 pixels now (%d)", w);
  CHECK(smaller.bytes.size() < glb.size() / 2, "the file packed anew: %zu bytes of %zu", smaller.bytes.size(), glb.size());
  CHECK(smaller.meta.name == "Painted crate" && smaller.meta.licence.spdx == "CC0-1.0" && smaller.meta.from == "polyhaven:painted_crate", "its name, licence and origin stay");
  CHECK(after.box == before.box, "its size too");
  // (the pieces: a .glb written again with one picture replaced; one that is none)
  std::string why;
  CHECK(gltf::rebuildGlb(Bytes{'x'}, nullptr, &why).empty() && !why.empty(), "what is no .glb: %s", why.c_str());
  const Bytes same = gltf::rebuildGlb(glb, nullptr);
  gltf::Model again;
  CHECK(gltf::parseGlb(same, again) && again.triangles == 24 && again.images[0].bytes == before.images[0].bytes, "written again as it is: the same model");
  patch::resetImportLimits();
}

void screen() {
  forgetDevice();
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  patch::resetImportLimits();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  AssetsHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.phone = [] { return false; };
  AssetsUi ui(std::move(h));
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("model file: 8 MB") != std::string::npos && into.textContent().find("triangles: 100000") != std::string::npos, "the library says the limits as they are: %s", into.textContent().substr(0, 400).c_str());
    CHECK(press(into, "act", "limits") && ui.tab == "limits", "and leads to them");
  }
  // the 30 MB model: its sheet says why and offers the limits
  const Bytes glb = heavyCrate(30u << 20);
  plat::native::wait(ui.readFile("big_crate.glb", glb));
  CHECK(ui.pending && ui.pending->why == "ed.asset.why.big", "the sheet of the model that is too large");
  {
    El into = dom::el("div");
    ui.panel(into);
    bool keep = false;
    for (const El& b : into.querySelectorAll(".ed-btn")) keep = keep || (b.dataset("act") == "keep" && !b.disabled());
    CHECK(!keep && into.textContent().find("too large") != std::string::npos, "not to be kept as it is");
    CHECK(press(into, "act", "limits") && ui.tab == "limits", "\"Change the limits\" from the sheet");
  }
  {
    El into = dom::el("div");
    ui.panel(into);
    const std::string words = into.textContent();
    CHECK(words.find("Limits for imported files") != std::string::npos && words.find("8 MB") != std::string::npos && words.find("2048 px") != std::string::npos && words.find("32 MB") != std::string::npos, "the sheet of the limits, the server's limit said: %s", words.substr(0, 500).c_str());
    CHECK(press(into, "act", "lim-more", "modelBytes") && patch::importLimits(false).modelBytes == 16.0 * (1 << 20), "+ on the model's file: 16 MB");
  }
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("16 MB") != std::string::npos && press(into, "act", "lim-less", "triangles") && patch::importLimits(false).triangles == 80000, "− on the triangles");
    CHECK(press(into, "act", "lim-none") && patch::importLimits(false).preset == "none", "\"No limit\"");
  }
  {
    El into = dom::el("div");
    ui.panel(into);
    const std::string words = into.textContent();
    size_t none = 0;
    for (size_t at = words.find("no limit"); at != std::string::npos; at = words.find("no limit", at + 1)) none++;
    CHECK(none >= 5, "every value says so (%zu)", none);
    CHECK(words.find("need memory") != std::string::npos, "with a word on memory");
  }
  // read again without a limit: kept
  ui.pending.reset();
  plat::native::wait(ui.readFile("big_crate.glb", glb));
  CHECK(ui.pending && ui.pending->ok(), "the model read with no limit");
  if (ui.pending) {
    ui.pending->meta.licence.spdx = "CC0-1.0";
    ui.pending->meta.licence.own = true;
  }
  const std::string id = ui.keepPending();
  CHECK(!id.empty() && patch::Assets::get().meta(id)->bytes == glb.size(), "30 MB kept through the screen");
  {
    ui.tab = "limits";
    El into = dom::el("div");
    ui.panel(into);
    CHECK(press(into, "act", "lim-reset") && !patch::ownImportLimits(), "the device's own limits again");
  }
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
}

}  // namespace

int main() {
  plat::native::wait(loadTexts("en"));
  values();
  heavy();
  pictures();
  reduce();
  screen();
  if (failures) {
    std::printf("asset_limits_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("asset_limits_test: ok");
  return 0;
}
