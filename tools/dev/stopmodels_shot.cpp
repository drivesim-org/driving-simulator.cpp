// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render engine platform core
/**
 * What the stop models look like: the stop sign, the shelter, the bench, the litter bin, the
 * Sh 7 board, the two pantograph signs, a mast of the overhead line, the tram and points
 * signals, a platform and a departure board, standing on a ground under the sun, drawn off
 * screen into a PNG — or all of them at once into one page of pictures:
 *
 *   tools/t.sh stopmodels_shot out.png            the whole row, from the side
 *   tools/t.sh stopmodels_shot out.png front      the whole row, from the front
 *   tools/t.sh stopmodels_shot out.png bench      one model, close up (st5 board bin bench st6 sign shelter mast
 *                                                 tramsignal switchsignal platform departures)
 *   tools/t.sh stopmodels_shot page.html page     every view above, in one HTML page
 */
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "probe_scene.h"
#include "render/stopmodels.h"

using namespace fs;

namespace {

const char* BASE64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/** the bytes of a file as base64, for a picture inside an HTML page */
std::string base64Of(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::string out;
  out.reserve(bytes.size() * 4 / 3 + 4);
  for (size_t i = 0; i < bytes.size(); i += 3) {
    const unsigned char b0 = static_cast<unsigned char>(bytes[i]);
    const unsigned char b1 = i + 1 < bytes.size() ? static_cast<unsigned char>(bytes[i + 1]) : 0;
    const unsigned char b2 = i + 2 < bytes.size() ? static_cast<unsigned char>(bytes[i + 2]) : 0;
    const uint32_t triple = (static_cast<uint32_t>(b0) << 16) | (static_cast<uint32_t>(b1) << 8) | b2;
    out += BASE64[(triple >> 18) & 63];
    out += BASE64[(triple >> 12) & 63];
    out += i + 1 < bytes.size() ? BASE64[(triple >> 6) & 63] : '=';
    out += i + 2 < bytes.size() ? BASE64[triple & 63] : '=';
  }
  return out;
}

/** One picture of the page, and what it shows. */
struct Tile {
  const char* mode;
  const char* title;
  const char* note;
  std::vector<const char*> facts;
};

const Tile TILES[] = {
    {"", "all of them in a row, from the side", "Their sizes against each other: everything stands on the ground at its origin and faces −z.", {}},
    {"front", "all of them in a row, from the front", "The side a passenger or a tram driver sees them from.", {}},
    {"sign", "stopSign — Zeichen 224 with the name", "The yellow-green H at 2.3 m, the pictograms of tram and bus, the name of the stop (from a page of 13 names), the timetable in its case.",
     {"wide 0.70 m", "high 2.59 m"}},
    {"shelter", "shelter — glass, a lit poster panel, a bench", "3.6 m wide and 1.55 m deep; the glass is see-through with a frosted band; a network map inside, a landscape outside.",
     {"wide 3.80 m", "high 2.52 m", "deep 1.85 m"}},
    {"mast", "catenaryMast — a mast of the overhead line", "7 m of steel with the bracket arm reaching 2.6 m over the track, the wire clamp at 5.6 m.", {"high 7.04 m", "arm 2.6 m"}},
    {"tramsignal", "TramSignal — F 1 (go)", "The bar upright, white on the black head, on a 3.5 m pole; it glows larger far off (the original's shader).", {"high 3.5 m"}},
    {"switchsignal", "SwitchSignal — W 12", "The angle to the right over the bar: the points set and locked.", {"high 1.6 m"}},
    {"platform", "platform — kerb, tactile strip, slabs", "A raised platform 2.5 m wide and 0.24 m high; its pattern is drawn by the original's shader.", {"high 0.24 m"}},
    {"departures", "DepartureBoard — awake", "Amber rows on black: line, destination, minutes, and the clock.", {"wide 1.0 m", "top 2.72 m"}},
    {"board", "stopBoard — Sh 7, the stop board", "A black H on white, the face 0.50 × 0.60 m at 2.0 m, on a galvanised post: where the front of the tram stops.",
     {"wide 0.50 m", "high 2.34 m", "deep 0.09 m"}},
    {"bench", "bench — the park bench", "Three wooden slats on two cast frames, the seat at SEAT_HEIGHT (0.45 m); three people sit on it (benchSeats).",
     {"wide 1.84 m", "high 0.88 m", "deep 0.57 m"}},
    {"bin", "bin — the litter bin", "A steel drum with a rain cap, its opening at the front.", {"across 0.47 m", "high 0.95 m"}},
    {"st5", "pantographSign(false) — St 5, lower the pantograph", "A blue diamond with a white rim and the white stripe across, 2.95 m above the ground.",
     {"across 0.71 m", "high 3.39 m"}},
    {"st6", "pantographSign(true) — St 6, raise the pantograph", "The same diamond with the white stripe upright.", {"across 0.71 m", "high 3.39 m"}},
};

/** Draws one view ("" = the row from the side, "front" = the row head on, else one model) into `out`. */
void shot(Renderer& renderer, int W, int H, const std::string& mode, const std::string& out, bool quiet) {
  auto scene = make<Scene>();
  scene->fog = std::make_shared<Fog>(Color(0xc4d4e4), 40, 260);
  scene->background = Color(0xc4d4e4);
  auto camera = perspectiveCamera(50, static_cast<double>(W) / H, 0.05, 600);
  camera->position.set(14, 6.5, 26);
  camera->lookAt(2, 1.5, 0);
  if (mode == "front") {
    camera->position.set(2.0, 3.0, -34.0);
    camera->lookAt(2, 2.0, 0);
  }

  LightPtr sun = directionalLight(Color(0xfff4e0), 3.0);
  sun->position.set(40, 90, 30);
  sun->castShadow = true;
  Camera& sc = *sun->shadow.camera;
  sc.left = -30;
  sc.right = 30;
  sc.top = 30;
  sc.bottom = -30;
  sc.near = 10;
  sc.far = 200;
  sc.updateProjectionMatrix();
  sun->shadow.mapSize.set(2048, 2048);
  sun->shadow.bias = -0.0004;
  sun->shadow.normalBias = 0.05;
  sun->shadow.radius = 1.6;
  scene->add(sun, sun->target, hemisphereLight(Color(0xbfd6ff), Color(0x6b6a55), 1.0));

  // the ground: same box as tools/dev/probe_scene.h
  auto ground = make<Mesh>(probe::box(400, 0.2, 400), lambert({.color = Color(0x6f8f55)}));
  ground->position.y = -0.2;
  ground->receiveShadow = true;
  scene->add(ground);

  // one of each, in a row along x, all facing −z as built
  const struct { const char* name; double x; std::shared_ptr<Group> (*make)(); } row[] = {
      {"st5", -5.0, [] { return pantographSign(false); }},
      {"board", -2.5, [] { return stopBoard(); }},
      {"bin", 0.0, [] { return bin(); }},
      {"bench", 2.5, [] { return bench(); }},
      {"st6", 5.0, [] { return pantographSign(true); }},
      {"sign", -7.5, [] { return stopSign(StopKind::Both, "Baunatal Stadtmitte"); }},
      {"shelter", -11.5, [] { return shelter(3.6); }},
      {"mast", 7.5, [] { return catenaryMast(2.6); }},
      {"tramsignal", 11.5,
       [] {
         static TramSignal t;
         t.set(TramAspect::F1);
         return t.group;
       }},
      {"switchsignal", 13.5,
       [] {
         static SwitchSignal w;
         w.set(SwitchAspect::W12);
         return w.group;
       }},
      {"departures", 15.5,
       [] {
         static DepartureBoard b(true, BoardSize::Board, true);
         b.set({{"5", "Baunatal Stadtmitte", 3, std::nullopt}, {"7", "Kassel Hauptbahnhof", 0, std::nullopt}, {"4", "Kaufungen Papierfabrik", 12, std::nullopt}}, "12:34");
         return b.group;
       }},
      {"platform", 18.5,
       [] {
         const std::shared_ptr<Group> g = make<Group>();
         g->add(platform({{0, 0, -6}, {0, 0, 0}, {0.4, 0, 6}}, 2.5, 0.24, 1));
         return g;
       }},
  };
  bool one = false;
  for (const auto& item : row) one = one || (!mode.empty() && mode == item.name);
  Box3 seen;
  for (const auto& item : row) {
    if (one && mode != item.name) continue;
    auto g = item.make();
    g->position.set(item.x, 0, 0);
    scene->add(g);
    Box3 b;
    b.setFromObject(*g);
    seen.expandByPoint(b.min);
    seen.expandByPoint(b.max);
    if (!quiet) std::printf("%-26s %.2f…%.2f x, %.2f…%.2f y, %.2f…%.2f z\n", item.name, b.min.x, b.max.x, b.min.y, b.max.y, b.min.z, b.max.z);
  }
  // a single model: put it in the middle and move the camera close enough to fill the frame
  if (one) {
    const Vector3 size = seen.max - seen.min;
    const Vector3 mid = (seen.min + seen.max) * 0.5;
    const double fov = 45 * PI / 180;
    const double spread = 2 * std::tan(fov / 2);
    const double d = 1.25 * std::max(size.y / spread, size.x / (spread * (static_cast<double>(W) / H)));
    // in front of the model (it faces −z) and a little to the side and above
    camera->position.set(mid.x + 0.28 * d, seen.min.y + 0.62 * size.y + 0.45 * d, mid.z - 0.9 * d);
    camera->lookAt(mid.x, seen.min.y + 0.5 * size.y, mid.z);
  }

  renderer.render(*scene, *camera);
  const Renderer::Info& info = renderer.info;
  if (!quiet) std::printf("%d draw calls, %d triangles, %d programs, %d geometries\n", info.calls, info.triangles, info.programs, info.geometries);
  std::printf("%s: %s\n", out.c_str(), plat::gl::savePng(out, W, H) ? "written" : "NOT written");
}

std::string escaped(const char* s) {
  std::string out;
  for (const char* c = s; *c; c++) {
    if (*c == '<') out += "&lt;";
    else if (*c == '&') out += "&amp;";
    else out += *c;
  }
  return out;
}

/** Every view in one page: the pictures inside it as base64, so that the file travels alone. */
bool page(Renderer& renderer, int W, int H, const std::string& out) {
  std::string figures;
  for (const Tile& tile : TILES) {
    const std::string png = out + "." + (std::strlen(tile.mode) ? tile.mode : "row") + ".png";
    shot(renderer, W, H, tile.mode, png, true);
    figures += "      <figure>\n        <img src=\"data:image/png;base64," + base64Of(png) + "\" alt=\"" + escaped(tile.title) + "\">\n";
    figures += "        <figcaption><h3>" + escaped(tile.title) + "</h3>\n";
    figures += "          <p>" + escaped(tile.note) + "</p>\n";
    if (!tile.facts.empty()) {
      figures += "          <ul>";
      for (const char* f : tile.facts) figures += "<li>" + escaped(f) + "</li>";
      figures += "</ul>\n";
    }
    figures += "        </figcaption>\n      </figure>\n";
    std::remove(png.c_str());
  }
  const std::string html =
      "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
      "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
      "<title>What stands at a stop — the stop models of the port</title>\n<style>\n"
      "  :root { color-scheme: dark; }\n"
      "  body { margin: 0; background: #14161a; color: #e6e8ea; font: 16px/1.5 system-ui, sans-serif; }\n"
      "  header { padding: 28px 32px 8px; }\n"
      "  h1 { margin: 0 0 6px; font-size: 24px; }\n"
      "  header p { margin: 0; color: #9aa3ad; max-width: 62ch; }\n"
      "  main { padding: 16px 32px 48px; display: grid; grid-template-columns: repeat(auto-fit, minmax(420px, 1fr)); gap: 22px; }\n"
      "  figure { margin: 0; background: #1c1f25; border: 1px solid #2a2f37; border-radius: 10px; overflow: hidden; }\n"
      "  figure:first-child, figure:nth-child(2) { grid-column: 1 / -1; }\n"
      "  img { display: block; width: 100%; cursor: zoom-in; }\n"
      "  figcaption { padding: 12px 16px 16px; }\n"
      "  h3 { margin: 0 0 6px; font-size: 16px; }\n"
      "  p { margin: 0 0 10px; color: #b7bec6; }\n"
      "  ul { display: flex; flex-wrap: wrap; gap: 6px; margin: 0; padding: 0; list-style: none; }\n"
      "  li { background: #262b33; border-radius: 4px; padding: 2px 8px; font-size: 13px; color: #cdd4dc; }\n"
      "  #light { display: none; position: fixed; inset: 0; background: rgba(8,9,11,.92); cursor: zoom-out; z-index: 9; }\n"
      "  #light.on { display: block; }\n"
      "  #light img { position: absolute; inset: 0; margin: auto; max-width: 96vw; max-height: 96vh; width: auto; }\n"
      "</style>\n</head>\n<body>\n<header>\n"
      "  <h1>What stands at a stop</h1>\n"
      "  <p>Ported from <code>src/render/stopmodels.ts</code> @ v1.7.7 into <code>src/render/stopmodels.cpp</code> and drawn\n"
      "     off screen by <code>tools/dev/stopmodels_shot.cpp</code> with the port's own renderer, under one sun and with shadows.\n"
      "     Click a picture to see it larger.</p>\n</header>\n<main>\n" +
      figures +
      "</main>\n<div id=\"light\"><img alt=\"\"></div>\n<script>\n"
      "  const light = document.getElementById('light');\n"
      "  const big = light.querySelector('img');\n"
      "  document.querySelectorAll('figure img').forEach(img => img.addEventListener('click', () => {\n"
      "    big.src = img.src; light.classList.add('on');\n  }));\n"
      "  light.addEventListener('click', () => light.classList.remove('on'));\n"
      "  document.addEventListener('keydown', e => { if (e.key === 'Escape') light.classList.remove('on'); });\n"
      "</script>\n</body>\n</html>\n";
  std::ofstream f(out, std::ios::binary);
  f << html;
  const bool ok = f.good();
  std::printf("%s: %s (%zu KiB, %zu pictures)\n", out.c_str(), ok ? "written" : "NOT written", html.size() / 1024, std::size(TILES));
  return ok;
}

}  // namespace

int main(int argc, char** argv) {
  const int W = 960, H = 540;
  if (!plat::gl::createContext("view", W, H)) return 1;
  std::printf("driver: %s\n", plat::gl::rendererName().c_str());
  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  renderer.toneMapping = true;
  renderer.toneMappingExposure = 0.9;
  renderer.shadowMap.enabled = true;

  const std::string mode = argc > 2 ? argv[2] : "";
  const char* out = argc > 1 ? argv[1] : "stopmodels.png";
  return (mode == "page" ? page(renderer, W, H, out) : (shot(renderer, W, H, mode, out, false), true)) ? 0 : 1;
}
