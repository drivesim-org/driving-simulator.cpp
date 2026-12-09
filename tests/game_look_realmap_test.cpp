// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 17) in the game on the real map: the Poly Haven look while driving.
 *
 * The textures are put into the device's library as the look's download leaves them (pictures made here, under the
 * names of the table's rows – no test reaches polyhaven.com) – all but the pavements'.  The game is started and
 * driven, the editor never opened.  Switched **on**: in every loaded tile no triangle of asphalt is left in the
 * ground's mesh – they are drawn in the mesh of the asphalt's texture, as many as went, with the detailed material –,
 * while the pavements, whose texture is missing, are **drawn as before** (the stock material: the fallback).  A tile
 * that comes later gets the look too.  Switched **off**: the ground is the game's own again, triangle for triangle.
 * Pictures of it go into `out/` (CI's artifact `realmap-logs-N`).
 *
 * The map is not part of the repository: without it (the original's public/map) the test is skipped.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <string>

#include "editor/editor.h"
#include "editor/tools/look.h"
#include "game/game.h"
#include "patch/assets.h"
#include "patch/store.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/skinmat.h"
#include "render/tiles.h"
#include "sim/vehicle/index.h"
#include "world/grid.h"

using namespace fs;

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

/** a picture of its own: a grainy square in a colour (no two alike) */
Bytes pictureNo(int n, int r, int g, int b) {
  Canvas c(32, 32);
  Ctx2D ctx = c.getContext2D();
  for (int y = 0; y < 32; y += 4)
    for (int x = 0; x < 32; x += 4) {
      const int d = ((x * 7 + y * 13 + n * 5) % 5 - 2) * 9;
      char colour[8];
      std::snprintf(colour, sizeof colour, "#%02x%02x%02x", std::clamp(r + d, 0, 255), std::clamp(g + d, 0, 255), std::clamp(b + d, 0, 255));
      ctx.fillStyle(colour);
      ctx.fillRect(x, y, 4, 4);
    }
  const std::string url = c.toDataURL("image/png");
  return base64Decode(url.substr(url.find(',') + 1));
}

std::string keep(const std::string& slug, const std::string& role, const Bytes& png, double metres, const std::string& nor = "", const std::string& arm = "") {
  patch::AssetMeta m;
  m.kind = "texture";
  m.name = slug + (role.empty() ? "" : " " + role);
  m.mime = "image/png";
  m.w = m.h = 32;
  m.tile = metres;
  m.licence.spdx = "CC0-1.0";
  m.licence.author = "Poly Haven";
  m.licence.source = "https://polyhaven.com/a/" + slug;
  m.from = "polyhaven:" + slug;
  m.role = role;
  m.nor = nor;
  m.arm = arm;
  const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(m, png, false);
  return kept ? kept->id : std::string();
}

/** what is drawn of the ground in the loaded tiles: the triangles of each material still in the ground's meshes, and those of each picture's meshes */
struct Drawn {
  std::map<int, size_t> stock;
  std::map<std::string, size_t> pictures;
  size_t detailed = 0;
  size_t tiles = 0;
};
Drawn drawn(TileManager& tiles) {
  Drawn d;
  for (auto& [key, tile] : tiles.tiles) {
    d.tiles++;
    for (const ObjectPtr& c : tile->group->children) {
      const auto m = std::dynamic_pointer_cast<Mesh>(c);
      if (!m || !m->geometry || !m->geometry->index) continue;
      if (c->name == "ground") {
        const AttrPtr amat = m->geometry->getAttribute("amat");
        if (!amat) continue;
        for (size_t i = 0; i + 2 < m->geometry->index->length(); i += 3) d.stock[static_cast<int>(amat->at(static_cast<size_t>(m->geometry->index->at(i))))]++;
      } else if (c->name.rfind("skin:", 0) == 0) {
        d.pictures[c->name.substr(5)] += m->geometry->index->length() / 3;
        d.detailed += m->material && skinmat::isDetailed(*m->material) ? 1 : 0;
      }
    }
  }
  return d;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_look_realmap_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::localStorage().removeItem(patch::LIMITS_KEY);
  plat::localStorage().removeItem(ed::LOOK_KEY);
  patch::Assets::get().clear();
  skinmat::setDetailed(true);
  const bool shots = std::filesystem::is_directory("out");

  // --- the library as the look's download leaves it: every row's texture with its maps, but the pavements' ---
  const std::map<std::string, std::array<int, 3>> colours = {{"asphalt_02", {58, 58, 62}},        {"asphalt_04", {84, 82, 80}},        {"concrete_floor_02", {150, 150, 146}}, {"pavement_02", {136, 128, 120}},
                                                             {"cobblestone_floor_08", {110, 104, 98}}, {"rocky_trail", {140, 124, 100}}, {"forrest_ground_01", {92, 76, 52}},     {"leafy_grass", {70, 110, 50}}};
  int n = 1;
  std::string asphalt;
  for (const ed::LookEntry& e : ed::lookTable()) {
    const auto c = colours.find(e.slug);
    if (c == colours.end()) continue;
    const std::string nor = keep(e.slug, "nor", pictureNo(n++, 128, 128, 250), e.metres), arm = keep(e.slug, "arm", pictureNo(n++, 255, 200, 0), e.metres);
    const std::string id = keep(e.slug, "", pictureNo(n++, c->second[0], c->second[1], c->second[2]), e.metres, nor, arm);
    CHECK(!id.empty() && ed::lookAsset(e) == id, "%s is in the library", e.slug);
    if (std::string(e.slug) == "asphalt_02") asphalt = id;
  }
  CHECK(ed::lookHave() == 8 && !ed::lookOn(), "eight of nine textures here, the look off");

  const dom::El canvas = dom::el("canvas");
  const dom::El ui = dom::el("div");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 450});
  dom::native::setRect(ui, {0, 0, 800, 450});
  Game game(canvas, ui);
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;
  for (int i = 0; i < 900 && !game.app.tiles->settled(); i++) picture();
  for (int i = 0; i < 60; i++) picture();

  // --- off: the game's own ground ---
  const Drawn stock = drawn(*game.app.tiles);
  const size_t asphaltStock = stock.stock.count(GM_ASPHALT) ? stock.stock.at(GM_ASPHALT) : 0, walkStock = stock.stock.count(GM_SIDEWALK) ? stock.stock.at(GM_SIDEWALK) : 0;
  std::printf("off: %zu tiles; %zu triangles of asphalt, %zu of pavement in the ground's meshes; %zu meshes of pictures\n", stock.tiles, asphaltStock, walkStock, stock.pictures.size());
  CHECK(asphaltStock > 100 && walkStock > 20 && stock.pictures.empty(), "the stock ground: asphalt and pavements, no picture");
  if (shots) plat::gl::savePng("out/game_look_realmap_test-0-stock.png", 800, 450);

  // --- on ---
  ed::setLookOn(true);
  for (int i = 0; i < 60; i++) picture();
  const Drawn look = drawn(*game.app.tiles);
  const size_t asphaltLeft = look.stock.count(GM_ASPHALT) ? look.stock.at(GM_ASPHALT) : 0, walkLeft = look.stock.count(GM_SIDEWALK) ? look.stock.at(GM_SIDEWALK) : 0;
  const size_t asphaltDrawn = look.pictures.count(asphalt) ? look.pictures.at(asphalt) : 0;
  std::printf("on: %zu tiles; %zu triangles of asphalt left in the ground's meshes, %zu drawn with the asphalt's texture; %zu of pavement still stock; %zu textures drawn, %zu meshes detailed\n", look.tiles, asphaltLeft, asphaltDrawn, walkLeft,
              look.pictures.size(), look.detailed);
  CHECK(look.tiles == stock.tiles, "the same tiles (%zu, %zu)", look.tiles, stock.tiles);
  CHECK(asphaltLeft == 0 && asphaltDrawn == asphaltStock, "every triangle of asphalt is drawn with the texture instead of the stock material (%zu of %zu, %zu left)", asphaltDrawn, asphaltStock, asphaltLeft);
  CHECK(walkLeft == walkStock, "the pavements, whose texture is missing, are drawn as before (%zu of %zu)", walkLeft, walkStock);
  CHECK(look.pictures.size() >= 3 && look.detailed > 0, "several materials wear their textures, with the detailed material (%zu, %zu)", look.pictures.size(), look.detailed);
  if (shots) plat::gl::savePng("out/game_look_realmap_test-1-look.png", 800, 450);

  // --- off again: triangle for triangle the stock ground ---
  ed::setLookOn(false);
  for (int i = 0; i < 60; i++) picture();
  const Drawn back = drawn(*game.app.tiles);
  CHECK(back.pictures.empty() && back.stock == stock.stock, "switched off: the game's own ground again");
  if (failures) {
    std::printf("game_look_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_look_realmap_test: ok");
  return 0;
}
