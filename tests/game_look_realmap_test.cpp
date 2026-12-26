// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 17) in the game on the real map: the Poly Haven look while driving.
 *
 * The textures are put into the device's library as the look's download leaves them (pictures made here, under the
 * names of the table's textures – no test reaches polyhaven.com) – all but the pavements'.  The game is started and
 * driven, the editor never opened.  Switched **on**: the ground's, the buildings' and every loaded tile's terrain
 * material draw with the textures – the same meshes, the game's own shaders (season, wet, snow) with another colour:
 * the ground's shader has the asphalt's texture for the asphalt and **none for the pavements, whose texture is
 * missing: they are drawn as before** (the fallback, per material) –, and the picture on the screen is another (the
 * road under the car takes the colour of the asphalt's texture).  Switched **off**: the materials and the picture
 * are the game's own again.  Pictures of it go into `out/` (CI's artifact `realmap-logs-N`).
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
#include <variant>
#include <vector>

#include "editor/editor.h"
#include "engine/renderer.h"
#include "engine/shaders.h"
#include "editor/tools/look.h"
#include "game/game.h"
#include "game/outdoors.h"
#include "patch/assets.h"
#include "patch/store.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "engine/skinmat.h"
#include "render/tiles.h"
#include "render/props.h"
#include "editor/tools/asset.h"
#include "physics/vehicle/index.h"
#include "spatial/grid.h"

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

/** the mean colour of a part of the picture on the screen (x0 … x1, y0 … y1 as shares of it, y from the top) */
std::array<double, 3> meanColour(Renderer& r, double x0, double x1, double y0, double y1) {
  const int W = 800, H = 450;
  std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
  r.readPixels(0, 0, W, H, px.data());
  std::array<double, 3> sum{0, 0, 0};
  int n = 0;
  for (int y = static_cast<int>(y0 * H); y < static_cast<int>(y1 * H); y++)
    for (int x = static_cast<int>(x0 * W); x < static_cast<int>(x1 * W); x++) {
      const size_t i = (static_cast<size_t>(H - 1 - y) * W + static_cast<size_t>(x)) * 4;
      for (size_t k = 0; k < 3; k++) sum[k] += px[i + k];
      n++;
    }
  for (double& v : sum) v /= std::max(1, n);
  return sum;
}

/** the material of the ground's mesh of some loaded tile, and how many triangles the ground's meshes have */
MaterialPtr groundMaterial(TileManager& tiles, size_t& triangles) {
  MaterialPtr mat;
  triangles = 0;
  for (auto& [key, tile] : tiles.tiles)
    for (const ObjectPtr& c : tile->group->children) {
      const auto m = std::dynamic_pointer_cast<Mesh>(c);
      if (!m || c->name != "ground" || !m->geometry || !m->geometry->index) continue;
      mat = m->material;
      triangles += m->geometry->index->length() / 3;
    }
  return mat;
}

std::string fragmentOf(const Material& m) {
  ShaderParams sp;
  sp.patch = m.patch.get();
  sp.numDirLights = 1;
  sp.numHemiLights = 1;
  std::string vs, fs;
  buildShader(sp, vs, fs);
  return fs;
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

  // --- the library as the look's download leaves it: every texture of the table, but the pavements' ---
  int n = 1;
  std::string asphalt;
  for (const ed::LookTexture& e : ed::lookTable().textures) {
    if (e.slug == "concrete_pavement") continue;
    // (the asphalt's: a strong blue, to be told on the screen; the others greys of their own)
    const bool isAsphalt = e.slug == "clean_asphalt";
    const std::string nor = ed::lookTable().wantsNormal(e.slug) ? keep(e.slug, "nor", pictureNo(n++, 128, 128, 250), e.metres) : std::string();
    const std::string id = keep(e.slug, "", isAsphalt ? pictureNo(n++, 30, 60, 200) : pictureNo(n++, 90 + n * 7, 90 + n * 5, 80 + n * 6), e.metres, nor, "");
    CHECK(!id.empty() && ed::lookAsset(e.slug) == id, "%s is in the library", e.slug.c_str());
    if (isAsphalt) asphalt = id;
  }
  CHECK(ed::lookHave() == 12 && !ed::lookOn(), "twelve of thirteen textures here, the look off");
  // --- 2.6.x look-2: the street lamps' model as its download leaves it (the crate of the fixtures, under the lamp's name) ---
  {
    ed::Imported im = plat::native::wait(ed::readImport("street_lamp_01.glb", [] {
      std::FILE* f = std::fopen("tests/fixtures/assets/crate.glb", "rb");
      Bytes b;
      if (f) {
        int c;
        while ((c = std::fgetc(f)) != EOF) b.push_back(static_cast<uint8_t>(c));
        std::fclose(f);
      }
      return b;
    }(), false));
    im.meta.from = "polyhaven:street_lamp_01";
    im.meta.licence.spdx = "CC0-1.0";
    CHECK(im.ok() && patch::Assets::get().keep(im.meta, im.bytes, false).has_value() && !ed::lookModelAsset("street_lamp_01").empty() && ed::lookModelsHave() == 1,
          "look-2: the lamps' model in the library (the bench's not)");
  }

  const dom::El canvas = dom::el("canvas");
  const dom::El ui = dom::el("div");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 450});
  dom::native::setRect(ui, {0, 0, 800, 450});
  // 3.0.0: medium/high enable Poly Haven world by default; explicitly opt out before boot
  // so this test can verify the manual stock -> ed::setLookOn(true) -> ed::setLookOn(false) transitions.
  plat::localStorage().setItem("fahrsim-baunatal.settings.v2", R"({"polyhavenWorld":false})");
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

  // --- off: the game's own materials ---
  size_t trianglesStock = 0;
  const MaterialPtr ground = groundMaterial(*game.app.tiles, trianglesStock);
  CHECK(ground && trianglesStock > 1000 && game.app.tiles->looked() == 0, "the stock ground (%zu triangles), no material wears the look", trianglesStock);
  if (!ground) return 1;
  const std::string stockKey = ground->patch ? ground->patch->key : std::string();
  CHECK(fragmentOf(*ground).find("fsPhGround") == std::string::npos, "its shader is the game's own");
  // (the road right before the camera, under and round the car)
  const std::array<double, 3> roadStock = meanColour(game.app.renderer, 0.3, 0.7, 0.8, 0.98);
  std::printf("off: the road before the camera is %.0f %.0f %.0f\n", roadStock[0], roadStock[1], roadStock[2]);
  if (shots) plat::gl::savePng("out/game_look_realmap_test-0-stock.png", 800, 450);

  // --- on ---
  ed::setLookOn(true);
  for (int i = 0; i < 90; i++) picture();
  size_t trianglesLook = 0;
  groundMaterial(*game.app.tiles, trianglesLook);
  const size_t tiles = game.app.tiles->tiles.size();
  std::printf("on: %zu materials wear the look (%zu tiles); the ground's shader: %s\n", game.app.tiles->looked(), tiles, ground->patch ? ground->patch->key.substr(0, 80).c_str() : "-");
  CHECK(game.app.tiles->looked() >= 2 + tiles / 2, "the ground's, the buildings' and the tiles' terrain materials wear it (%zu of %zu tiles)", game.app.tiles->looked(), tiles);
  CHECK(trianglesLook == trianglesStock, "the same meshes – nothing is made anew for it (%zu, %zu)", trianglesLook, trianglesStock);
  const std::string fs = fragmentOf(*ground);
  CHECK(ground->patch && ground->patch->key.find("|fsph:ground:") != std::string::npos && ground->patch->key.rfind(stockKey, 0) == 0, "the ground's own shader (with its season and wetness), and the look on it");
  CHECK(fs.find("if ( abs( m - 0.0 ) < 0.5 ) return fsPhTex( fsPhC0") != std::string::npos, "the asphalt is drawn with its texture (as shifted copies: no repeat seen)");
  CHECK(fs.find("return stock * fsPhDetail(") != std::string::npos, "the verges and cycle paths keep the map's colour and take the texture's detail");
  CHECK(fs.find("abs( m - 7.0 ) < 0.5") == std::string::npos && fs.find("return stock;") != std::string::npos, "the pavements, whose texture is missing, are drawn as before");
  // --- 2.6.x look-1: the look's light, its sky, the map of what shades the ground ---
  CHECK(fs.find("#define RE_Direct RE_Direct_FsPh") != std::string::npos && fs.find("fsPhIndirectSpecular") != std::string::npos && ground->patch->uniforms.count("fsPhSunDir") &&
            std::get<Vector3>(ground->patch->uniforms.at("fsPhSunDir")->value).y > 0.1,
        "look-1: the ground lit as a modern game lights it (specular, the sky reflected), with the game's own sun");
  {
    size_t n = 0;
    for (size_t at = fs.find("uniform sampler2D fsPh"); at != std::string::npos; at = fs.find("uniform sampler2D fsPh", at + 1)) n++;
    CHECK(n <= 14, "look-1: the ground's shader takes at most 14 of the look's textures (WebGL 2's 16 units with the stock picture and the shadow map): %zu", n);
  }
  // --- 2.6.x look-2: the nearest street lamps drawn with the model, their stock instances hidden ---
  {
    size_t parts = 0, drawn = 0;
    for (const ObjectPtr& c : game.props->lookGroup->children)
      if (const auto m = std::dynamic_pointer_cast<InstancedMesh>(c)) {
        parts++;
        drawn += static_cast<size_t>(m->count);
      }
    std::printf("look-2: %zu lamps drawn with the model (%zu parts, %zu instances)\n", game.props->lookShown(), parts, drawn);
    for (const ObjectPtr& c : game.props->lookGroup->children)
      if (const auto m = std::dynamic_pointer_cast<InstancedMesh>(c); m && m->count > 0) {
        Matrix4 at;
        m->getMatrixAt(0, at);
        std::printf("look-2: the nearest at %.1f %.1f %.1f\n", at.elements[12], at.elements[13], at.elements[14]);
        break;
      }
    CHECK(game.props->lookGroup->parent && parts >= 1 && game.props->lookShown() >= 1 && game.props->lookShown() <= 24 && drawn == parts * game.props->lookShown(),
          "look-2: the nearest lamps (at most 24) drawn with the lamps' model (%zu)", game.props->lookShown());
  }
  CHECK(game.app.sky.look() && game.app.sky.dome->material && game.app.sky.dome->material->name == "sky (look)", "look-1: the look's sky");
  {
    const auto at = ground->patch->uniforms.find("fsPhAoAt");
    const Vector4 where = at != ground->patch->uniforms.end() ? std::get<Vector4>(at->second->value) : Vector4(0, 0, 0, 0);
    const TexturePtr ao = ground->patch->uniforms.count("fsPhAoMap") ? std::get<TexturePtr>(ground->patch->uniforms.at("fsPhAoMap")->value) : nullptr;
    size_t shaded = 0;
    if (ao && ao->data)
      for (const uint8_t v : *ao->data) shaded += v > 100 ? 1 : 0;
    const Vector3& cam = game.app.camera->position;
    std::printf("look-1: the shade map at %.0f %.0f (camera %.0f %.0f): %zu cells by houses\n", where.x, where.y, cam.x, cam.z, shaded);
    CHECK(where.w == 1 && cam.x > where.x && cam.x < where.x + 1 / where.z && cam.z > where.y && cam.z < where.y + 1 / where.z && shaded > 100, "look-1: the houses round the camera shade the ground (%zu cells)", shaded);
  }
  const std::array<double, 3> roadLook = meanColour(game.app.renderer, 0.3, 0.7, 0.8, 0.98);
  std::printf("on: the road before the camera is %.0f %.0f %.0f\n", roadLook[0], roadLook[1], roadLook[2]);
  CHECK(roadLook[2] > roadLook[0] + 25 && roadLook[2] - roadLook[0] > (roadStock[2] - roadStock[0]) + 25, "on the screen: the road has the colour of the asphalt's texture (%.0f %.0f %.0f, stock %.0f %.0f %.0f)", roadLook[0], roadLook[1], roadLook[2], roadStock[0], roadStock[1], roadStock[2]);
  if (shots) plat::gl::savePng("out/game_look_realmap_test-1-look.png", 800, 450);

  // --- rain (2.6 fix: the look check saw no wet road with the look on): the look's road darkens as the stock one does ---
  const std::string weatherWas = game.settings.weather;
  game.settings.weather = "rain";
  if (game.outdoors) game.outdoors->view.roadWater = true;
  for (int i = 0; i < 240; i++) picture();
  const auto lum = [](const std::array<double, 3>& c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; };
  const std::array<double, 3> lookWet = meanColour(game.app.renderer, 0.3, 0.7, 0.8, 0.98);
  const auto wetIn = [](const Material& m) -> double {
    if (!m.patch) return -1;
    const auto it = m.patch->uniforms.find("uFsWet");
    return it != m.patch->uniforms.end() && it->second && std::holds_alternative<double>(it->second->value) ? std::get<double>(it->second->value) : -1.0;
  };
  CHECK(ground->patch && ground->patch->key.find("|fs-wet") != std::string::npos && ground->patch->key.find("|fsph:ground:") != std::string::npos && fragmentOf(*ground).find("uFsWet") != std::string::npos && wetIn(*ground) > 0.5,
        "in the rain the look's ground shader is the wet one (wet %.2f)", wetIn(*ground));
  if (shots) plat::gl::savePng("out/game_look_realmap_test-2-look-rain.png", 800, 450);
  ed::setLookOn(false);
  for (int i = 0; i < 90; i++) picture();
  const std::array<double, 3> stockWet = meanColour(game.app.renderer, 0.3, 0.7, 0.8, 0.98);
  if (shots) plat::gl::savePng("out/game_look_realmap_test-3-stock-rain.png", 800, 450);
  const double lookDark = lum(lookWet) / std::max(1.0, lum(roadLook)), stockDark = lum(stockWet) / std::max(1.0, lum(roadStock));
  std::printf("rain: the road %.2f of its dry brightness with the look, %.2f without\n", lookDark, stockDark);
  CHECK(lookDark < 0.92 && std::abs(lookDark - stockDark) < 0.15, "in the rain the look's road darkens as the stock one does (%.2f, stock %.2f)", lookDark, stockDark);
  game.settings.weather = weatherWas;
  for (int i = 0; i < 400; i++) picture();

  // --- off again: the game's own materials and picture ---
  ed::setLookOn(false);
  for (int i = 0; i < 90; i++) picture();
  const std::array<double, 3> roadBack = meanColour(game.app.renderer, 0.3, 0.7, 0.8, 0.98);
  CHECK(game.app.tiles->looked() == 0 && ground->patch && ground->patch->key == stockKey, "switched off: the ground's own shader again");
  CHECK(!game.app.sky.look() && game.app.sky.dome->material && game.app.sky.dome->material->name == "sky", "look-1: and the game's own sky");
  CHECK(game.props->lookShown() == 0, "look-2: and the stock lamps (%zu drawn with the model)", game.props->lookShown());
  CHECK(std::abs(roadBack[0] - roadStock[0]) < 12 && std::abs(roadBack[2] - roadStock[2]) < 12, "and the picture as before (%.0f %.0f %.0f)", roadBack[0], roadBack[1], roadBack[2]);
  if (failures) {
    std::printf("game_look_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_look_realmap_test: ok");
  return 0;
}
