// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The picture from the air, the snapping sheet and the richer measuring (lane C, S6 second part –
 * src/ui/editor/aerial.*, src/editor/snap.*, src/ui/editor/notes.*; docs/EDITOR.md 4.8, 4.12):
 *
 *  - what is kept of the player's choice; which addresses can be used; a world file read; a picture laid into
 *    the world by it, and fitted by two places;
 *  - the layer: where it puts a place of the world is where the camera sees it, however the view is turned;
 *    the open pictures, the player's own WMS and tiles are asked at the right addresses; over the world with an
 *    opacity, side by side with a divider, alone until the button is held; off when the view is not from above;
 *  - the source of a change made over a picture is in the patch (`sources`, `src`) – and none when no picture
 *    is shown;
 *  - snapping: to a junction, a corner, the middle and the edge of a road, a step of the angle, a grid – in that
 *    order; its sheet; a tapped corner of an area clings to the junction;
 *  - measuring: straight, the height's difference, the slope, the angle, how wide the road is.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/snap.h"
#include "editor_townmap.h"
#include "engine/engine.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/editor/aerial.h"
#include "ui/editor/areas.h"
#include "ui/editor/notes.h"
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

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

/** a small picture as a data address, and as the bytes of a PNG file */
std::string pictureAddress() {
  const Canvas c(8, 4);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#3a7");
  g.fillRect(0, 0, 8, 4);
  return c.toDataURL("image/png");
}

Bytes pictureBytes() {
  const std::string url = pictureAddress();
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

void numbers() {
  AerialPrefs p;
  p.source = "own";
  p.address = "https://example.org/wms?key=abc";
  p.layer = "dop20";
  p.name = "My survey";
  p.licence = "CC BY 4.0";
  p.derive = 1;
  p.mode = "swipe";
  p.opacity = 0.35;
  p.swipe = 0.7;
  const AerialPrefs q = AerialPrefs::fromText(p.toText());
  CHECK(q.source == "own" && q.address == p.address && q.layer == "dop20" && q.name == "My survey" && q.licence == "CC BY 4.0" && q.derive == 1 && q.mode == "swipe" && q.opacity == 0.35 && q.swipe == 0.7, "what is kept comes back");
  const AerialPrefs none = AerialPrefs::fromText("{\"source\":\"moon\",\"opacity\":7,\"derive\":3}");
  CHECK(none.source == "open" && none.opacity == 1 && none.derive == -1 && none.mode == "over" && AerialPrefs::fromText("no json").source == "open", "what is not understood is the usual");
  CHECK(aerialAddressOk("https://example.org/wms") && aerialAddressOk("https://t.example.org/{z}/{x}/{y}.jpg") && !aerialAddressOk("ftp://example.org/x") && !aerialAddressOk("example.org/wms") && !aerialAddressOk("https://t.example.org/{z}/{x}.jpg") &&
            !aerialAddressOk("https://exa mple.org/wms"),
        "which addresses can be used");
  CHECK(aerialAddressTiles("https://t.example.org/{z}/{x}/{y}.jpg") && !aerialAddressTiles("https://example.org/wms"), "tiles or a WMS");
  // a world file: 0.2 m a pixel, north up, the first pixel's middle at E 528100.1 / N 5677999.9
  const std::optional<std::array<double, 6>> w = parseWorldFile("0.2\r\n0\r\n0\r\n-0.2\r\n528100.1\r\n5677999.9\r\n");
  CHECK(w && (*w)[0] == 0.2 && (*w)[3] == -0.2 && (*w)[4] == 528100.1 && (*w)[5] == 5677999.9, "a world file read");
  CHECK(parseWorldFile("0,2\n0\n0\n-0,2\n528100,1\n5677999,9") && !parseWorldFile("0.2\n0\n0\n") && !parseWorldFile("a\nb\nc\nd\ne\nf") && !parseWorldFile("0\n0\n0\n0\n1\n2"), "a decimal comma is read; too few numbers, words, a picture without a size are none");
  const PictureFit fit = fitFromWorldFile(*w, 528000, 5678000);
  const auto at = [](const PictureFit& m, double px, double py) { return std::array<double, 2>{m[0] * px + m[1] * py + m[2], m[3] * px + m[4] * py + m[5]}; };
  // (the middle of the first pixel is where the file says; a pixel is 0.2 m; down the picture is south)
  CHECK(std::abs(at(fit, 0.5, 0.5)[0] - 100.1) < 1e-6 && std::abs(at(fit, 0.5, 0.5)[1] - 0.1) < 1e-6 && std::abs(at(fit, 10.5, 0.5)[0] - 102.1) < 1e-6 && std::abs(at(fit, 0.5, 10.5)[1] - 2.1) < 1e-6, "the picture in the world by its world file: %.3f %.3f",
        at(fit, 0.5, 0.5)[0], at(fit, 0.5, 0.5)[1]);
  // fitted by two places: (100, 0) is really at (200, 50), (110, 0) at (200, 70) – moved, turned a quarter and twice as large
  const std::optional<PictureFit> again = refit(fit, {100, 0}, {200, 50}, {110, 0}, {200, 70});
  const auto through = [&](double x, double z) {
    // the pixel that lay at (x, z), where it lies now
    const double px = (x - fit[2]) / fit[0], py = (z - fit[5]) / fit[4];
    return at(*again, px, py);
  };
  CHECK(again && std::abs(through(100, 0)[0] - 200) < 1e-6 && std::abs(through(100, 0)[1] - 50) < 1e-6 && std::abs(through(110, 0)[0] - 200) < 1e-6 && std::abs(through(110, 0)[1] - 70) < 1e-6 && std::abs(through(100, 5)[0] - 190) < 1e-6 &&
            std::abs(through(100, 5)[1] - 50) < 1e-6,
        "fitted by two places: both lie where they were put, the rest follows");
  CHECK(!refit(fit, {100, 0}, {200, 50}, {100, 0}, {200, 70}), "one place twice fits nothing");
}

void snapping() {
  TownMap m;
  const World* w = &m.map->world;
  SnapSettings s;
  CHECK(!s.any() && snapPlace(w, s, 101.2, 99.1, 5).x == 101.2 && *snapPlace(w, s, 101.2, 99.1, 5).to == 0, "nothing on: where the finger is");
  s.nodes = s.lines = s.edges = s.corners = true;
  s.grid = 1;
  s.angle = 90;
  // (the junction at (100, 100); the street along z = 100)
  Snapped to = snapPlace(w, s, 102, 98.5, 5);
  CHECK(std::string(to.to) == "node" && to.x == 100 && to.z == 100, "a junction first: %s %.1f %.1f", to.to, to.x, to.z);
  to = snapPlace(w, s, 141, 102, 5, {143, 104, 300, 300});
  CHECK(std::string(to.to) == "corner" && to.x == 143 && to.z == 104, "then a corner of an outline: %s", to.to);
  to = snapPlace(w, s, 141, 102, 5, {141, 102});
  CHECK(std::string(to.to) == "line" && to.x == 141 && std::abs(to.z - 100) < 1e-6, "(not the place itself) then the middle of a road: %s %.2f", to.to, to.z);
  s.lines = false;
  const double half = m.map->world.edges[0]->width / 2;
  to = snapPlace(w, s, 141, 100 + half + 0.8, 5);
  CHECK(std::string(to.to) == "edge" && to.x == 141 && std::abs(to.z - (100 + half)) < 1e-6, "the edge of its carriageway: %s %.2f (half %.2f)", to.to, to.z, half);
  s.edges = s.nodes = false;
  // the angle: after a piece that runs east, the next runs on, or turns by quarters
  to = snapPlace(w, s, 60, 41, 5, {}, {30, 30, 50, 30});
  CHECK(std::string(to.to) == "angle" && std::abs(to.x - 50) < 1e-6 && std::abs(to.z - (30 + std::hypot(10, 11))) < 1e-6, "a quarter turn from the piece before: %.2f %.2f", to.x, to.z);
  s.angle = 15;
  to = snapPlace(w, s, 60, 41, 5, {}, {30, 30, 50, 30});
  CHECK(std::string(to.to) == "angle" && std::abs(std::atan2(to.z - 30, to.x - 50) * 180 / 3.14159265358979 - 45) < 1e-6, "steps of 15°: 45°");
  to = snapPlace(w, s, 61.3, 41.7, 5, {}, {});
  CHECK(std::string(to.to) == "grid" && to.x == 61 && to.z == 42, "with no piece before: the grid");
  s.grid = 0.5;
  to = snapPlace(w, s, 61.3, 41.7, 5);
  CHECK(to.x == 61.5 && to.z == 41.5, "half metres");
  // kept
  const SnapSettings back = SnapSettings::fromText(s.toText());
  CHECK(back.grid == 0.5 && back.angle == 15 && back.corners && !back.lines && !back.nodes && !SnapSettings::fromText("[]").any() && SnapSettings::fromText("{\"grid\":0.3,\"angle\":7}").grid == 0, "the settings as text and back; steps that are none are off");
}

void measuring() {
  // east 30 m and 3 m up, then north 40 m and level
  const std::vector<double> tape = {0, 10, 0, 30, 13, 0, 30, 13, -40};
  CHECK(std::abs(tapeStraight(tape) - std::hypot(30, 3, 40)) < 1e-9 && tapeRise(tape) == 3 && std::abs(tapeSlope(tape) - 6) < 1e-9 && std::abs(tapeAngle(tape) - 90) < 1e-9, "straight %.2f, rise %.1f, slope %.2f %%, angle %.1f°", tapeStraight(tape), tapeRise(tape),
        tapeSlope(tape), tapeAngle(tape));
  CHECK(tapeStraight({1, 2, 3}) == 0 && tapeRise({1, 2, 3}) != tapeRise({1, 2, 3}) && tapeAngle({0, 0, 0, 1, 0, 0}) != tapeAngle({0, 0, 0, 1, 0, 0}) && tapeSlope({0, 0, 0, 0, 5, 0}) != tapeSlope({0, 0, 0, 0, 5, 0}), "one point, two points, straight up: not known");
  CHECK(std::abs(tapeAngle({0, 0, 0, 10, 0, 0, 20, 0, 0}) - 180) < 1e-6 && std::abs(tapeAngle({0, 0, 0, 10, 0, 0, 0, 0, 0.0001}) - 0) < 0.01 && std::abs(tapeSlope({0, 5, 0, 100, 0, 0}) + 5) < 1e-9, "straight on is 180°, back is 0°; downhill is less than nought");
}

void screen() {
  edtest::forgetDevice();
  plat::localStorage().removeItem(AERIAL_KEY);
  plat::localStorage().removeItem(SNAP_KEY);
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
  std::unique_ptr<NotesPanel> notes;
  std::unique_ptr<AreasPanel> areas;
  const auto t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  NotesHost nh;
  nh.editor = &ed;
  nh.t = t;
  nh.redraw = [&] {
    if (notes->measuring) shell->openPanel("");
    else shell->refresh();
  };
  nh.roadWidth = [&](double, double z) { return std::abs(z - 100) < 3 ? 6.5 : JS_NAN; };
  notes = std::make_unique<NotesPanel>(nh);
  AreasHost arh;
  arh.editor = &ed;
  arh.t = t;
  arh.redraw = [&] {
    if (areas->drawing) shell->openPanel("");
    else shell->refresh();
  };
  areas = std::make_unique<AreasPanel>(arh);
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [](double, double) { return 100.0; };
  host.more.push_back(ShellMore{"aerial", "ed.aerial.title", [&] { shell->openPanel("aerial"); }});
  host.more.push_back(ShellMore{"snap", "ed.snap.title", [&] { shell->openPanel("snap"); }});
  host.panels["aerial"] = [&](const El& into) { aerial->panel(into); };
  host.panels["snap"] = [&](const El& into) { notes->snapPanel(into); };
  host.placeTap = [&](double x, double y, double z) { return aerial->tapped(x, y, z) || notes->tapped(x, y, z) || areas->tapped(x, y, z); };
  host.toolBar = [&](const El& into) {
    areas->toolBar(into);
    notes->toolBar(into);
    aerial->toolBar(into);
  };
  host.outlines = [&] { return areas->outlines(); };
  host.snap = [&](double x, double z) -> std::array<double, 2> {
    const Snapped to = snapPlace(&m.map->world, notes->snap, x, z, shell->metresPerPixel() * 16, {}, areas->drawing ? areas->points : std::vector<double>());
    return {to.x, to.z};
  };
  shell = std::make_unique<Shell>(host);
  std::vector<std::string> asked;
  const std::string tiny = pictureAddress();
  AerialHost ah;
  ah.editor = &ed;
  ah.t = t;
  ah.redraw = [&] {
    if (aerial->fitting) shell->openPanel("");
    else shell->refresh();
  };
  ah.root = shell->root;
  ah.above = shell->outlineLayer;
  ah.ui = ui;
  ah.canvas = canvas;
  ah.view = [&]() -> const EditCamera* { return &shell->view; };
  ah.setTop = [&](bool top) { shell->view.setTop(top); };
  ah.metresPerPixel = [&] { return shell->metresPerPixel(); };
  // (the town lies at the map's origin near Kassel: in Hesse)
  ah.origin = [] { return std::array<double, 2>{528000, 5678000}; };
  ah.load = [&](std::string url) -> Task<Image> {
    asked.push_back(url);
    co_return co_await loadImage(tiny);
  };
  Bytes file = pictureBytes();
  ah.pick = [&](std::string accept) -> Task<std::optional<plat::PickedFile>> {
    co_await plat::sleep(0);
    if (accept.find(".jgw") != std::string::npos) {
      const std::string world = "2\n0\n0\n-2\n528101\n5677999\n";
      co_return plat::PickedFile{"plan.pgw", Bytes(world.begin(), world.end())};
    }
    co_return plat::PickedFile{"plan.png", file};
  };
  aerial = std::make_unique<AerialPanel>(ah);
  shell->onFrame = [&](Camera& cam) { aerial->frame(cam); };
  ed.tracing = [&] { return aerial->tracing(); };
  shell->open(100, 100, 100);
  shell->frame(*camera);
  const auto frames = [&](int n) {
    for (int i = 0; i < n; i++) {
      plat::native::wait(plat::sleep(1));
      shell->frame(*camera);
    }
  };
  const auto more = [&](const char* key) {
    shell->moreBtn.click();
    const El entry = shell->panel.querySelector(std::string(".ed-more-entry[data-more=\"") + key + "\"]");
    if (entry) entry.click();
    return static_cast<bool>(entry);
  };
  const auto pageOf = [&](double x, double z) {
    Vector3 p(x, shell->view.y, z);
    p.project(*camera);
    return std::array<double, 2>{(p.x + 1) / 2 * 800, (1 - p.y) / 2 * 400};
  };

  // --- nothing is shown, nothing is traced, until the player switches it on ---
  CHECK(aerial->layer.hidden() && !aerial->on && aerial->tracing().empty() && asked.empty(), "off: no layer, no service asked");
  ed.addNote(100, 100, "before");
  CHECK(ed.session.steps.back().ops[0].src.empty() && ed.session.sources.isNull(), "a change made without a picture names no source");
  CHECK(more("ed.aerial.title") && wordsOf(shell->panel.querySelector("h3")) == "Picture from the air" && shell->panel.querySelector(".ed-aerial-on").getAttribute("aria-checked") == "false" &&
            wordsOf(shell->panel.querySelector(".ed-aerial-note")).find("IP address") != std::string::npos,
        "More → Picture from the air: off, with the note on what the services learn");
  CHECK(shell->panel.querySelectorAll(".ed-aerial-source .ed-choice").size() == 3 && shell->panel.querySelector(".ed-aerial-source .ed-choice.on").dataset("source") == "open" && wordsOf(shell->panel.querySelector(".ed-aerial-none")).find("DE-HH") != std::string::npos,
        "the sources: the open pictures chosen; where none are open is said");
  {
    const std::vector<El> links = shell->panel.querySelectorAll(".ed-aerial-else a");
    CHECK(links.size() == 2 && links[0].getAttribute("href").find("https://www.openstreetmap.org/#map=18/51.") == 0 && links[1].getAttribute("href").find("openaerialmap.org") != std::string::npos && links[0].getAttribute("target") == "_blank",
          "the same place elsewhere: two links (%s)", links.empty() ? "" : links[0].getAttribute("href").c_str());
  }
  CHECK(!shell->view.top, "(the view is not from above yet)");
  shell->panel.querySelector(".ed-aerial-on").click();
  CHECK(aerial->on && shell->view.top && wordsOf(shell->panel.querySelector(".ed-message")).find("seen from above") != std::string::npos, "switched on: the view goes above, and says so");
  frames(3);
  CHECK(!aerial->layer.hidden() && aerial->layer.style("opacity") == "0.6" && aerial->layer.style("clip-path") == "none" && aerial->divider.hidden(), "the layer lies over the picture, at six tenths");
  CHECK(!asked.empty() && asked[0].find("http") == 0, "pictures were asked for: %zu", asked.size());
  bool hesse = false, sentinel = false;
  for (const std::string& url : asked) {
    hesse = hesse || (url.find("gds-srv.hessen.de") != std::string::npos && url.find("25832") != std::string::npos && url.find("LAYERS=he_dop_rgb") != std::string::npos);
    sentinel = sentinel || url.find("s2cloudless") != std::string::npos;
  }
  CHECK(hesse, "… of Hesse's survey, in the map's frame (%s)", asked.empty() ? "" : asked.back().c_str());
  frames(20);
  CHECK(aerial->credits().find("Hessische Verwaltung") != std::string::npos && wordsOf(aerial->creditEl) == aerial->credits() && !aerial->creditEl.hidden(), "its credit is on the screen: %s", aerial->credits().c_str());
  (void)sentinel;

  // --- where the layer puts a place is where the camera sees it – also turned and zoomed ---
  double worst = 0;
  for (const double yaw : {0.0, 0.7, -2.1}) {
    shell->view.yaw = yaw;
    shell->view.dist = yaw == 0.7 ? 420 : 160;
    shell->frame(*camera);
    for (const auto& [dx, dz] : {std::pair<double, double>{0, 0}, {30, 0}, {0, 30}, {-25, 18}, {40, -35}}) {
      const std::array<double, 2> a = aerial->pageOf(100 + dx, 100 + dz), b = pageOf(100 + dx, 100 + dz);
      worst = std::max(worst, std::hypot(a[0] - b[0], a[1] - b[1]));
    }
  }
  CHECK(worst < 1.5, "the picture lies on the world to a pixel and a half: %.2f px", worst);
  const std::string turned = aerial->picture.style("transform");
  CHECK(turned.find("matrix(") == 0 && turned != "matrix(1,0,0,1,0,0)", "the picture is turned with the view: %s", turned.c_str());
  shell->view.yaw = 0;
  shell->view.dist = 160;
  shell->frame(*camera);

  // --- what is made now is traced from Hesse's pictures: the patch says so ---
  const std::vector<TraceSource> from = aerial->tracing();
  CHECK(from.size() == 1 && from[0].id == "he" && from[0].derive == 1 && from[0].licence.find("HVGG") != std::string::npos, "traced from: %s (%s)", from.empty() ? "" : from[0].name.c_str(), from.empty() ? "" : from[0].licence.c_str());
  ed.addNote(110, 100, "over the picture");
  CHECK(ed.session.steps.back().ops[0].src == "he" && ed.session.sources.isArray() && ed.session.sources.array.size() == 1 && ed.session.sources.array[0].at("derive").boolean, "the change names its source");
  {
    const std::shared_ptr<patch::PatchDoc> doc = ed.session.doc(true);
    CHECK(doc->sources.isArray() && doc->sources.array.size() == 1 && doc->sources.array[0].at("id").str == "he" && doc->sources.array[0].at("name").str == from[0].name && doc->sources.array[0].at("licence").str == from[0].licence,
          "the patch lists the source with its licence");
    patch::PatchDoc read;
    CHECK(patch::parsePatch(patch::patchText(*doc), read) && read.sources.isArray() && read.ops.size() == 2 && read.ops[0].src.empty() && read.ops[1].src == "he", "… and keeps it when written and read");
    ed.undo();
    CHECK(ed.session.doc(true)->sources.isNull(), "the change undone: no source is listed");
    ed.redo();
  }

  // --- side by side: a divider; alone: until the button is held ---
  more("ed.aerial.title");
  shell->panel.querySelector(".ed-aerial-mode .ed-choice[data-mode=\"swipe\"]").click();
  frames(1);
  CHECK(aerial->layer.style("opacity") == "1" && aerial->layer.style("clip-path") == "inset(0 50% 0 0)" && !aerial->divider.hidden() && aerial->divider.style("left") == "400px", "side by side: the picture left of the divider in the middle (%s)",
        aerial->layer.style("clip-path").c_str());
  // the divider goes with a finger
  for (const auto& [type, x] : {std::pair<const char*, double>{"pointerdown", 400}, {"pointermove", 600}, {"pointerup", 600}}) {
    dom::Event e;
    e.type = type;
    e.clientX = x;
    e.clientY = 250;
    e.pointerId = 3;
    e.pointerType = "touch";
    dom::native::dispatch(std::string(type) == "pointerdown" ? aerial->divider : dom::window(), e);
  }
  frames(1);
  CHECK(aerial->prefs.swipe == 0.75 && aerial->divider.style("left") == "600px" && aerial->layer.style("clip-path") == "inset(0 25% 0 0)" && shell->view.x == 100, "the divider dragged to three quarters – the view stays");
  shell->refresh();
  El range = shell->panel.querySelector(".ed-aerial-slide .ed-range");
  CHECK(range && range.value() == "75", "the slider says the same: %s", range ? range.value().c_str() : "");
  shell->panel.querySelector(".ed-aerial-mode .ed-choice[data-mode=\"blink\"]").click();
  frames(1);
  const El hold = shell->panel.querySelector(".ed-aerial-hold");
  CHECK(hold && aerial->layer.style("opacity") == "1" && aerial->layer.style("clip-path") == "none" && aerial->divider.hidden(), "alone: the whole picture");
  {
    dom::Event e;
    e.type = "pointerdown";
    dom::native::dispatch(hold, e);
    frames(1);
    CHECK(aerial->held && aerial->layer.style("opacity") == "0", "held: the world alone");
    dom::Event up;
    up.type = "pointerup";
    dom::native::dispatch(hold, up);
    frames(1);
    CHECK(!aerial->held && aerial->layer.style("opacity") == "1", "let go: the picture again");
  }
  shell->panel.querySelector(".ed-aerial-mode .ed-choice[data-mode=\"over\"]").click();
  range = shell->panel.querySelector(".ed-aerial-slide .ed-range");
  range.value("30");
  {
    dom::Event e;
    e.type = "input";
    dom::native::dispatch(range, e);
  }
  frames(1);
  CHECK(aerial->prefs.opacity == 0.3 && aerial->layer.style("opacity") == "0.3", "over the world at three tenths");
  CHECK(AerialPrefs::fromText(*plat::localStorage().getItem(AERIAL_KEY)).opacity == 0.3, "kept on the device");
  // seen from the side there is no picture, and nothing is traced
  shell->view.setTop(false);
  frames(1);
  CHECK(aerial->layer.hidden() && aerial->creditEl.hidden() && aerial->tracing().empty(), "not from above: no picture");
  shell->view.setTop(true);
  frames(1);
  CHECK(!aerial->layer.hidden(), "from above again: it is back");

  // --- the player's own service: a WMS, then tiles ---
  shell->panel.querySelector(".ed-aerial-source .ed-choice[data-source=\"own\"]").click();
  const auto type = [&](const char* cls, const char* value) {
    const El input = shell->panel.querySelector(std::string(".") + cls);
    if (!input) return false;
    input.value(value);
    dom::Event e;
    e.type = "change";
    dom::native::dispatch(input, e);
    return true;
  };
  CHECK(type("ed-aerial-address", "example.org/wms") && wordsOf(shell->panel.querySelector(".ed-aerial-bad")) == "This address cannot be used" && aerial->tracing().empty(), "an address that is none: said, nothing asked, nothing traced");
  asked.clear();
  frames(3);
  CHECK(asked.empty(), "no service is asked at a bad address");
  CHECK(type("ed-aerial-address", "https://example.org/wms?key=secret1") && type("ed-aerial-layer", "dop") && type("ed-aerial-name", "County survey") && type("ed-aerial-licence", "CC BY 4.0") && !shell->panel.querySelector(".ed-aerial-bad"), "a WMS typed");
  frames(3);
  CHECK(!asked.empty() && asked[0].find("https://example.org/wms?key=secret1&SERVICE=WMS") == 0 && asked[0].find("LAYERS=dop") != std::string::npos && asked[0].find("BBOX=") != std::string::npos, "the WMS is asked in the map's frame: %s",
        asked.empty() ? "" : asked[0].c_str());
  frames(20);
  CHECK(aerial->credits() == "County survey (CC BY 4.0)", "its credit: %s", aerial->credits().c_str());
  CHECK(aerial->tracing().size() == 1 && aerial->tracing()[0].id == "own" && aerial->tracing()[0].derive == -1, "traced from it – whether data may be derived is not said yet");
  const std::vector<El> derive = shell->panel.querySelectorAll(".ed-aerial-derive .ed-choice");
  CHECK(derive.size() == 2 && wordsOf(shell->panel.querySelector(".ed-aerial-derive label")) == "May map data be derived from it?", "the question");
  derive[1].click();
  ed.addNote(120, 100, "over my service");
  {
    const std::shared_ptr<patch::PatchDoc> doc = ed.session.doc(true);
    std::string text = patch::patchText(*doc);
    bool own = false;
    for (const Json& s : doc->sources.array) own = own || (s.at("id").str == "own" && s.at("name").str == "County survey" && s.at("derive").isBool() && !s.at("derive").boolean);
    CHECK(own && doc->ops.back().src == "own" && text.find("secret1") == std::string::npos && text.find("example.org") == std::string::npos, "the patch names the source and that data may not be derived – never the address or its key");
  }
  asked.clear();
  CHECK(type("ed-aerial-address", "https://tiles.example.org/{z}/{x}/{y}.jpg") && !shell->panel.querySelector(".ed-aerial-layer"), "tiles typed: no layer to name");
  frames(3);
  CHECK(!asked.empty() && asked[0].find("https://tiles.example.org/") == 0 && asked[0].find('{') == std::string::npos && asked[0].rfind(".jpg") == asked[0].size() - 4, "the tiles are asked by zoom, column and row: %s", asked.empty() ? "" : asked[0].c_str());
  {
    const AerialPrefs kept = AerialPrefs::fromText(*plat::localStorage().getItem(AERIAL_KEY));
    CHECK(kept.source == "own" && kept.address == "https://tiles.example.org/{z}/{x}/{y}.jpg" && kept.derive == 0, "the service is kept on the device");
  }

  // --- the player's own picture: by its world file, then fitted by two places ---
  shell->panel.querySelector(".ed-aerial-source .ed-choice[data-source=\"file\"]").click();
  CHECK(shell->panel.querySelector(".ed-aerial-pick") && !shell->panel.querySelector(".ed-aerial-fit") && aerial->tracing().empty(), "no picture yet: one can be chosen");
  shell->panel.querySelector(".ed-aerial-pick").click();
  for (int i = 0; i < 50 && !aerial->fit; i++) plat::native::wait(plat::sleep(1));
  CHECK(aerial->fit && aerial->fileName == "plan.png" && wordsOf(shell->panel.querySelector(".ed-aerial-pick")) == "plan.png" && shell->panel.querySelector(".ed-aerial-fit") && shell->panel.querySelector(".ed-aerial-world"), "a picture chosen: it lies in the view for now");
  {
    // (in the middle of the view, six tenths of the picture wide)
    const PictureFit& f = *aerial->fit;
    CHECK(std::abs(f[0] * 4 + f[2] - shell->view.x) < 1e-6 && std::abs(f[0] * 8 - 800 * shell->metresPerPixel() * 0.6) < 1e-6, "… in its middle");
  }
  shell->panel.querySelector(".ed-aerial-world").click();
  for (int i = 0; i < 50 && std::abs((*aerial->fit)[0] - 2) > 1e-9; i++) plat::native::wait(plat::sleep(1));
  {
    const PictureFit& f = *aerial->fit;
    // (2 m a pixel; the first pixel's middle at 101 m east, 1 m south of the origin)
    CHECK(f[0] == 2 && f[4] == 2 && std::abs(f[2] - 100) < 1e-9 && std::abs(f[5] - 0) < 1e-9, "placed by its world file: %.2f %.2f %.2f %.2f", f[0], f[4], f[2], f[5]);
  }
  CHECK(aerial->tracing().size() == 1 && aerial->tracing()[0].id == "file" && aerial->tracing()[0].name == "plan.png", "traced from the picture file");
  shell->panel.querySelector(".ed-aerial-fit").click();
  CHECK(aerial->fitting && shell->panel.hidden() && wordsOf(shell->tool).find("1/4 · Tap a place in the picture") == 0, "fit by two points: the tool says what to tap");
  aerial->tapped(100, 100, 0);
  CHECK(wordsOf(shell->tool).find("2/4 · Tap where that place is in the world") == 0, "… then where it is in the world");
  aerial->tapped(90, 100, 95);
  aerial->tapped(116, 100, 0);
  aerial->tapped(106, 100, 95);
  {
    const PictureFit& f = *aerial->fit;
    CHECK(!aerial->fitting && shell->tool.hidden() && f[0] == 2 && std::abs(f[2] - 90) < 1e-9 && std::abs(f[5] - 95) < 1e-9, "fitted: moved 10 m west and 95 m south, as large as before (%.2f %.2f)", f[2], f[5]);
  }
  aerial->close();
  CHECK(!aerial->on && aerial->layer.hidden() && aerial->tracing().empty(), "the editor left: the picture is off");

  // --- the snapping sheet; a corner of an area clings to the junction ---
  CHECK(more("ed.snap.title") && wordsOf(shell->panel.querySelector("h3")) == "Snapping" && shell->panel.querySelectorAll(".ed-snap-flag").size() == 4 && shell->panel.querySelectorAll(".ed-snap-steps").size() == 2, "More → Snapping: four switches, two rows of steps");
  shell->panel.querySelector(".ed-snap-flag[data-snap=\"nodes\"]").click();
  CHECK(notes->snap.nodes && shell->panel.querySelector(".ed-snap-flag[data-snap=\"nodes\"]").getAttribute("aria-checked") == "true" && SnapSettings::fromText(*plat::localStorage().getItem(SNAP_KEY)).nodes, "junctions on – kept on the device");
  shell->panel.querySelectorAll(".ed-snap-steps[data-snap=\"grid\"] .ed-choice")[3].click();
  CHECK(notes->snap.grid == 1 && shell->panel.querySelectorAll(".ed-snap-steps[data-snap=\"grid\"] .ed-choice")[3].matches(".on"), "a grid of a metre");
  shell->openPanel("");
  areas->begin();
  shell->frame(*camera);
  const auto tapAt = [&](double x, double z) {
    const std::array<double, 2> at = pageOf(x, z);
    for (const char* kind : {"pointerdown", "pointerup"}) {
      dom::Event e;
      e.type = kind;
      e.clientX = at[0];
      e.clientY = at[1];
      e.pointerId = 1;
      e.pointerType = "touch";
      dom::native::dispatch(std::string(kind) == "pointerdown" ? shell->touch : dom::window(), e);
    }
  };
  tapAt(101.6, 98.9);
  tapAt(130.4, 70.3);
  CHECK(areas->points.size() == 4 && areas->points[0] == 100 && areas->points[1] == 100 && areas->points[2] == 130 && areas->points[3] == 70, "a corner tapped near the junction is the junction; one elsewhere is on the grid: %.2f %.2f, %.2f %.2f", areas->points.empty() ? 0 : areas->points[0],
        areas->points.size() > 1 ? areas->points[1] : 0, areas->points.size() > 2 ? areas->points[2] : 0, areas->points.size() > 3 ? areas->points[3] : 0);
  areas->cancel();

  // --- measuring: more than the length ---
  notes->beginMeasure();
  notes->tapped(0, 10, 100);
  CHECK(wordsOf(shell->tool.querySelector(".ed-tool-words")) == "Road here: 6.5 m wide", "a point on a road: how wide it is (%s)", wordsOf(shell->tool.querySelector(".ed-tool-words")).c_str());
  notes->tapped(30, 13, 100);
  CHECK(wordsOf(shell->tool.querySelector(".ed-tool-words")) == "Length: 30.1 m · Height difference: 3 m · Slope: 10 % · Road here: 6.5 m wide", "two points: %s", wordsOf(shell->tool.querySelector(".ed-tool-words")).c_str());
  notes->tapped(30, 13, 60);
  CHECK(wordsOf(shell->tool.querySelector(".ed-tool-words")) == "Length: 70.1 m · Straight: 50.1 m · Height difference: 3 m · Slope: 6 % · Angle: 90° · Area: 600 m²", "three points: %s", wordsOf(shell->tool.querySelector(".ed-tool-words")).c_str());
  notes->endMeasure();

  aerial.reset();
  areas.reset();
  notes.reset();
  shell.reset();
  ui.remove();
  canvas.remove();
  plat::localStorage().removeItem(AERIAL_KEY);
  plat::localStorage().removeItem(SNAP_KEY);
  edtest::forgetDevice();
}

}  // namespace

int main() {
  numbers();
  snapping();
  measuring();
  screen();
  if (failures) {
    std::printf("editor_aerial_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_aerial_test: ok\n");
  return 0;
}
