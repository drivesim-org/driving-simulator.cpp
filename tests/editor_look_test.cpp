// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, requests 16 and 17) on the small made-up map of editor_things.h; Poly Haven answered from the recorded
 * files of tests/fixtures/polyhaven (no test reaches polyhaven.com – the pictures served are made here).
 *
 * **The Poly Haven look** (editor/tools/look.h): the table is the site's data file and the same built in; a site's
 * own table; off until switched on; what is to download is said before (1k / 2k, with the normal maps the look
 * draws); the textures fetched one after the other and kept in the device's library – one whose download fails
 * stays missing, and **its material stays stock while the others take their textures**; drawn by the stock shaders
 * with another colour (looked at in the shader text the engine builds and in the materials' uniforms: the ground's
 * materials by their ids, the terrain's detail, the walls' and roofs' by their kind) – no mesh made anew; a shader
 * the season gives a material gets the look again; without the network afterwards, and after the library is read
 * from the device again, the look is as it was; a picture a patch puts on a road lies over it; switched off: the
 * materials as the game makes them.  The screen: the switch, the size, the resolution, the progress, the credits.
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
#include "editor/tools/facade.h"
#include "editor/tools/look.h"
#include "editor/tools/polyhaven.h"
#include "editor/tools/surface.h"
#include "editor_things.h"
#include "patch/assets.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "engine/shaders.h"
#include "render/assetmodels.h"
#include "engine/skinmat.h"
#include "ui/editor/assets.h"
#include "ui/editor/surface.h"
#include "ui/editor/texts.h"
#include "world/tilefmt.h"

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
  for (const LookTexture& e : lookTable().textures) {
    (*served)[api + "/info/" + e.slug] = read(F + "info_" + e.slug + ".json");
    (*served)[api + "/files/" + e.slug] = read(F + "files_" + e.slug + ".json");
    const Json files = readJson(F + "files_" + e.slug + ".json");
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

/** the look as the game hands it to the tiles (game_editor.cpp does the same every picture) */
std::shared_ptr<TileLook> tileLook(const LookSpec& spec) {
  auto look = std::make_shared<TileLook>();
  look->key = spec.key;
  const auto slot = [](const LookSpec::Use& u, TileLook::Slot& into) {
    into.colour = AssetModels::get().texture(u.asset);
    into.metres = u.metres;
    into.pattern = u.pattern;
    if (!u.normal.empty()) into.normal = AssetModels::get().map(u.normal);  // (look-1: walls and roofs too)
  };
  for (const LookSpec::Use& u : spec.ground) {
    TileLook::Ground g;
    slot(u, g);
    g.mats = u.mats;
    g.detail = u.detail;
    look->ground.push_back(std::move(g));
  }
  const auto named = [&](const std::map<std::string, LookSpec::Use>& from, const char* name, TileLook::Slot& into) {
    const auto it = from.find(name);
    if (it != from.end()) slot(it->second, into);
  };
  named(spec.terrain, "grass", look->grass);
  named(spec.terrain, "soil", look->soil);
  named(spec.buildings, "brick", look->brick);
  named(spec.buildings, "plaster", look->plaster);
  named(spec.buildings, "concrete", look->concrete);
  named(spec.buildings, "roofTiles", look->roofTiles);
  named(spec.buildings, "roofFlat", look->roofFlat);
  named(spec.buildings, "roofMetal", look->roofMetal);
  return look;
}

/** the material of a tile's terrain */
MaterialPtr terrainOf(const LoadedTile& t) {
  for (const ObjectPtr& child : t.group->children)
    if (const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child); lod && !lod->levels.empty())
      if (const std::shared_ptr<Mesh> mesh = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object)) return mesh->material;
  return nullptr;
}

void look() {
  forgetDevice();
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::localStorage().removeItem(LOOK_KEY);
  plat::localStorage().removeItem(LOOK_RES_KEY);
  patch::resetImportLimits();
  skinmat::setDetailed(true);
  // --- the table: the site's data file, and the same built in ---
  LookData file, builtin;
  std::string why;
  {
    const Bytes text = read("web/data/polyhaven-look.json");
    CHECK(lookParse(std::string(text.begin(), text.end()), file, &why), "web/data/polyhaven-look.json is a table: %s", why.c_str());
    CHECK(lookParse(lookBuiltin(), builtin, &why) && std::string(text.begin(), text.end()) == lookBuiltin(), "and the game has the same built in");
  }
  const LookData& table = lookTable();
  CHECK(table.textures.size() == 13 && table.ground.size() == 14 && table.terrain.size() == 2 && table.buildings.size() == 6 && table.groundNormals.size() == 4 && table.buildingNormals.size() == 5, "13 textures for 14 materials of the ground, the terrain's grass and soil, six kinds of wall and roof (%zu, %zu)", table.textures.size(), table.ground.size());
  bool sound = true;
  for (const LookTexture& t : table.textures) sound = sound && t.metres > 0.2 && t.bytes.count("1k") && t.bytes.count("2k") && t.normal.count("1k") && t.normal.count("2k") && !t.authors.empty() && t.why.size() > 10 && !table.uses(t.slug).empty() && parseLink("https://polyhaven.com/a/" + t.slug).ok();
  CHECK(sound, "every texture has a size, the bytes of its colour and normal maps, its authors, why it was chosen and a use");
  CHECK(table.ground.at("asphalt") == "clean_asphalt" && table.ground.at("kerb") == "concrete_floor_02" && table.buildings.at("roofTiles") == "clay_roof_tiles_02" && table.buildings.at("plaster") == "white_stucco_02" && table.terrain.at("grass") == "sparse_grass" && table.ground.at("verge") == "sparse_grass" && table.wantsNormal("clean_asphalt") && !table.wantsNormal("sparse_grass"), "what is drawn with what (2.6 fix: an asphalt without a crack of its own, a light fine render, a grass)");
  CHECK(table.detail.size() == 7 && std::count(table.detail.begin(), table.detail.end(), "verge") == 1 && std::count(table.detail.begin(), table.detail.end(), "cycle") == 1 && std::count(table.detail.begin(), table.detail.end(), "asphalt") == 0, "verges, grass, cycle paths … keep the map's colour (the texture's detail only); asphalt takes the texture's colour");
  CHECK(table.texture("red_brick_03")->pattern && table.texture("brick_pavement_02")->pattern && !table.texture("clean_asphalt")->pattern && !table.texture("sparse_grass")->pattern, "regular patterns are drawn as they are; asphalt and grass as shifted copies");
  CHECK(!lookParse("{}", file, &why) && !lookParse(R"({"textures":{"a_b":{}},"ground":{"asphalt":"other"}})", file, &why) && why.find("not listed") != std::string::npos, "what is no table is refused: %s", why.c_str());
  // (a site changes one entry: the asphalt another texture)
  CHECK(lookUse(R"({"textures":{"asphalt_04":{"metres":4}},"ground":{"asphalt":"asphalt_04","moon":"asphalt_04"}})") && lookTable().ground.size() == 1 && lookTable().ground.at("asphalt") == "asphalt_04" && lookTable().textures[0].name == "Asphalt 04", "another table in force (a use this game does not know passed over)");
  CHECK(lookUse("") && lookTable().textures.size() == 13, "the built-in one again");
  CHECK(!lookOn() && lookSpec(true).empty() && lookHave() == 0, "off, and nothing here");
  CHECK(lookRes(true) == "1k" && lookRes(false) == "2k", "1k on a phone, 2k on a desktop");
  const double c1 = lookMissingBytes("1k", false), c2 = lookMissingBytes("2k", false), n2 = lookMissingBytes("2k", true);
  CHECK(c1 > 9e6 && c1 < 11e6 && c2 > 36e6 && c2 < 44e6 && n2 > c2 + 15e6 && n2 < 75e6, "what is to download is known before: %.1f MB at 1k, %.1f MB at 2k, %.1f MB with the normal maps (look-1: of the ground's four and the walls' and roofs') (no ARM maps, each file at the resolution the limits take)", c1 / (1 << 20), c2 / (1 << 20), n2 / (1 << 20));
  // (2.6 fix: the look fetched three textures at 2k that the limit on a picture's bytes refused, and again at 1k – the limit is asked first)
  {
    const auto sizes = [](const LookTexture* t) { return [t](const std::string& r) { return t && t->bytes.count(r) ? t->bytes.at(r) : 0.0; }; };
    const LookTexture* rocky = table.texture("rocky_trail");
    CHECK(rocky && rocky->bytes.at("2k") > (4 << 20) && polyFitRes(sizes(rocky), "2k", false) == "1k" && polyFitRes(sizes(table.texture("dirt")), "2k", false) == "2k", "a file over the limit on a picture's bytes is fetched at 1k straight away, one within it at 2k");
    CHECK(polyFitRes(sizes(table.texture("dirt")), "2k", true) == "1k" && polyFitRes(nullptr, "4k", false) == "2k", "a phone's longest side (1024) takes 1k; a desktop's (2048) 2k at most");
  }
  CHECK(lookCredits().size() == 13 && lookCredits()[0] == "Clean Asphalt – Dimitrios Savva (Poly Haven, CC0)", "the credits: %s", lookCredits()[0].c_str());
  // --- 2.6.x look-2: the street furniture's models in the table ---
  CHECK(table.models.size() == 2 && table.models[0].use == "lamp" && table.models[0].slug == "street_lamp_01" && std::abs(table.models[0].metres - 7.3) < 1e-9 && table.models[1].use == "bench" && table.models[1].metres == 0 &&
            lookModelCredits().size() == 2 && lookModelCredits()[0] == "Street Lamp 01 – Josh Dean (Poly Haven, CC0)" && lookModelsHave() == 0 && lookFurniture().empty() &&
            lookModelsMissingBytes("1k") > 4e6 && lookModelsMissingBytes("2k") > 13e6,
        "look-2: the lamps' and the benches' model, their credits and size; none here, nothing drawn with them (%.1f MB at 2k)", lookModelsMissingBytes("2k") / (1 << 20));

  // --- a road with a pavement, made anew ---
  patch::PatchStore store;
  built = true;
  Place p;
  Editor ed(p.host(&store));
  const std::string WEST = tileKey(IX, IZ);
  CHECK(ed.tap(above(200, 300.5), DOWN) && ed.set("sl", Json(2.0)), "the road with a pavement");
  plat::native::wait(ed.settled());
  const std::shared_ptr<Mesh> ground = overlayOf(p.west(), "ground");
  const MaterialPtr groundMat = ground ? ground->material : nullptr, terrainMat = terrainOf(p.west());
  MaterialPtr bldgMat;
  for (const ObjectPtr& c : p.west().group->children)
    if (c->name == "bldg")
      if (const auto m = std::dynamic_pointer_cast<Mesh>(c)) bldgMat = m->material;
  CHECK(groundMat && terrainMat && bldgMat, "the tile's materials: ground, terrain, buildings");
  if (!groundMat || !terrainMat || !bldgMat) return;
  const ShaderPatchPtr groundStock = groundMat->patch, terrainStock = terrainMat->patch, bldgStock = bldgMat->patch;
  const size_t all = trianglesOf(ground);
  // switched on with nothing downloaded: nothing to draw with – the stock materials
  setLookOn(true);
  CHECK(lookOn() && lookSpec(true).empty(), "switched on, nothing here yet: nothing to draw with");
  p.tiles->setLook(nullptr);
  CHECK(p.tiles->looked() == 0 && groundMat->patch == groundStock, "the ground as the game draws it");

  // --- fetched at 1k (as a phone does): all but the pavement's texture, whose download fails ---
  const Json walk = readJson("tests/fixtures/polyhaven/files_concrete_pavement.json");
  served->erase(walk.at("Diffuse").at("1k").at("jpg").at("url").asStr());
  setLookRes("1k");
  std::vector<std::string> told;
  const size_t failed = plat::native::wait(lookFetch(false, true, [&](size_t done, size_t total, const std::string& name) { told.push_back(std::to_string(done) + "/" + std::to_string(total) + " " + name); }));
  CHECK(failed == 1 && lookHave() == 12 && told.size() == 13 && told[0] == "1/13 Clean Asphalt", "twelve of thirteen came, each told (%zu failed, %zu here, %s)", failed, lookHave(), told.empty() ? "-" : told[0].c_str());
  CHECK(askedFor("/2k/") == 0 && askedFor("clean_asphalt_nor_gl_1k") == 1 && askedFor("sparse_grass_nor_gl") == 0 && askedFor("_arm_") == 0, "at 1k; a normal map only where the look draws one, no ARM map (the look draws none)");
  const std::string asphaltId = lookAsset("clean_asphalt");
  const patch::AssetMeta* am = patch::Assets::get().meta(asphaltId);
  CHECK(am && am->licence.spdx == "CC0-1.0" && am->licence.source == "https://polyhaven.com/a/clean_asphalt" && !am->nor.empty() && std::abs(am->tile - 2.1) < 1e-9, "kept like any import: its licence, its normal map, its real size");
  CHECK(lookAsset("concrete_pavement").empty(), "the pavement's is still missing");

  // --- what is drawn: the stock shaders, their colours the textures' ---
  const LookSpec spec = lookSpec(true);
  CHECK(spec.ground.size() == 10 && spec.terrain.size() == 2 && spec.buildings.size() == 6 && spec.ground[0].asset == asphaltId && !spec.ground[0].normal.empty() && (spec.ground[0].mats >> GM_ASPHALT & 1), "the look as it can be drawn: ten rows for the ground (a texture by its colour or as detail), two for the terrain, six for the buildings");
  bool pavement = false;
  for (const LookSpec::Use& u : spec.ground) pavement = pavement || (u.mats >> GM_SIDEWALK & 1);
  CHECK(!pavement, "no texture for the pavements: theirs did not come");
  const std::shared_ptr<TileLook> look = tileLook(spec);
  p.tiles->setLook(look);
  CHECK(p.tiles->looked() == 2 + p.tiles->tiles.size() && groundMat->patch != groundStock && terrainMat->patch != terrainStock && bldgMat->patch != bldgStock, "the ground's, the terrain's and the buildings' material wear it (%zu)", p.tiles->looked());
  CHECK(trianglesOf(overlayOf(p.west(), "ground")) == all && p.tiles->surfaced(WEST) == 0, "no mesh is made anew for it: the same triangles, the same shader with another colour");
  // --- 2.6.x look-1: the map of what shades the ground round the camera – the houses' footprints, blurred ---
  {
    double hx = 0, hz = 0;
    bool house = false;
    for (const ObjectPtr& c : p.west().group->children)
      if (c->name == "bldg")
        if (const auto m = std::dynamic_pointer_cast<Mesh>(c); m && m->geometry && m->geometry->position() && m->geometry->position()->count() > 0 && !house) {
          hx = p.west().header.cx + m->geometry->position()->at(0) * POS_XZ_SCALE;
          hz = p.west().header.cz + m->geometry->position()->at(2) * POS_XZ_SCALE;
          house = true;
        }
    p.tiles->lookFollow(hx, hz);
    const UniformPtr at = groundMat->patch->uniforms.count("fsPhAoAt") ? groundMat->patch->uniforms.at("fsPhAoAt") : nullptr;
    const UniformPtr map = groundMat->patch->uniforms.count("fsPhAoMap") ? groundMat->patch->uniforms.at("fsPhAoMap") : nullptr;
    const TexturePtr ao = map ? std::get<TexturePtr>(map->value) : nullptr;
    size_t shaded = 0, half = 0, open = 0;
    if (ao && ao->data)
      for (const uint8_t v : *ao->data) {
        shaded += v > 200 ? 1 : 0;
        half += v > 60 && v < 190 ? 1 : 0;
        open += v == 0 ? 1 : 0;
      }
    const Vector4 where = at ? std::get<Vector4>(at->value) : Vector4(0, 0, 0, 0);
    std::printf("look-1: the shade map round %.0f %.0f: %d x %d, %zu cells under houses, %zu at their walls, %zu open\n", hx, hz, ao ? ao->width : 0, ao ? ao->height : 0, shaded, half, open);
    CHECK(house && ao && ao->width == 512 && where.w == 1 && std::abs(where.x + 128 - hx) < 3 && std::abs(where.y + 128 - hz) < 3 && shaded > 50 && half > 50 && open > 1000,
          "look-1: round the camera a map of the houses' footprints, blurred: under them shaded, at their walls half, open ground not");
    const uint32_t version = ao ? ao->version : 0;
    p.tiles->lookFollow(hx + 10, hz);
    CHECK(ao && ao->version == version, "look-1: made anew only when the camera has gone far (10 m: not)");
    p.tiles->lookFollow(hx + 100, hz);
    CHECK(ao && ao->version != version && std::abs(std::get<Vector4>(at->value).x + 128 - hx - 100) < 3, "look-1: 100 m on: made anew round the camera");
  }
  {
    // the ground's shader as the engine builds it
    ShaderParams sp;
    sp.patch = groundMat->patch.get();
    sp.numDirLights = 1;
    sp.numHemiLights = 1;
    std::string vs, fs;
    buildShader(sp, vs, fs);
    CHECK(vs.find("vFsPhLocal = ( modelMatrix * vec4( position, 0.0 ) ).xz;") != std::string::npos, "the tile's own corners are the picture's place");
    // (look-1: WebGL 2 promises 16 texture units a shader – the browser's build crashed with 17)
    const auto samplers = [](const std::string& text) {
      size_t n = 0;
      for (size_t at = text.find("uniform sampler2D fsPh"); at != std::string::npos; at = text.find("uniform sampler2D fsPh", at + 1)) n++;
      return n;
    };
    std::printf("look-1: samplers in the ground's shader: %zu\n", samplers(fs));
    CHECK(samplers(fs) <= 14, "look-1: the ground's shader takes at most 14 textures of the look – 16 with the stock picture and the shadow map (%zu)", samplers(fs));
    CHECK(fs.find("diffuseColor.rgb = fsPhGround( fsPhStock, vFsMat, vFsPhLocal, vFsWorld, distance(vFsWorld, cameraPosition) );") != std::string::npos && fs.find("vec3 fsPhStock = fsGround(vFsMat, vFsWorld, distance(vFsWorld, cameraPosition));") != std::string::npos, "the ground's colour is the texture's, the stock one where there is none");
    // --- 2.6.x look-1: the look's light – not Lambert's alone ---
    CHECK(fs.find("void RE_Direct_FsPh(") != std::string::npos && fs.find("#define RE_Direct RE_Direct_FsPh") != std::string::npos && fs.find("directSpecular += irradiance * min( f * a2 / ( PI * dd * dd ) * vis, 40.0 )") != std::string::npos,
          "look-1: the sun and the lamps shine on the ground (GGX), not only spread (Lambert)");
    CHECK(fs.find("reflectedLight.indirectSpecular += fsPhIndirectSpecular( geometryNormal, geometryViewDir );") != std::string::npos && fs.find("reflectedLight.directSpecular + reflectedLight.indirectSpecular + totalEmissiveRadiance;") != std::string::npos && fs.find("vec3 outgoingLight = reflectedLight.directDiffuse + reflectedLight.indirectDiffuse + totalEmissiveRadiance;") == std::string::npos,
          "look-1: the sky reflected, and both shines in what leaves the surface");
    CHECK(fs.find("fsPhGroundLight( vFsMat, vFsWorld, 0.0, 0.0 );") != std::string::npos && fs.find("if ( m < 0.5 || fsPhIs( m, 10.0 ) || fsPhIs( m, 13.0 ) ) r = 0.74;") != std::string::npos && fs.find("fsPhAo = fsPhAoGround( wp );") != std::string::npos,
          "look-1: a roughness per material (dry: the stock shader here has no wetness), shaded near houses");
    CHECK(fs.find("float fsPhS = max( dot( normalize( vFsWorld - cameraPosition ), fsPhSunDir ), 0.0 );") != std::string::npos && groundMat->patch->uniforms.count("fsPhSunDir") && groundMat->patch->uniforms.count("fsPhAoMap"), "look-1: a fog that is lighter towards the sun, as the sky is");
    CHECK(fs.find("if ( abs( m - 0.0 ) < 0.5 ) return fsPhTex( fsPhC0") != std::string::npos && fs.find("if ( abs( m - 1.0 ) < 0.5 ) return fsPhTex(") != std::string::npos, "asphalt and concrete their textures' colours, as shifted copies");
    CHECK(fs.find("if ( abs( m - 8.0 ) < 0.5 ) return stock * fsPhDetail(") != std::string::npos && fs.find("abs( m - 6.0 ) < 0.5 || abs( m - 9.0 ) < 0.5 ) return stock * fsPhDetail(") != std::string::npos, "kerbs, verges and grass keep their colour and take the texture's detail");
    CHECK(fs.find("fsPhFlat( fsPhC") != std::string::npos && fs.find("vec4 fsPhPair( sampler2D t") != std::string::npos && fs.find("textureGrad( t, uv + sin(") != std::string::npos && fs.find("smoothstep( 10.0, 60.0, dist )") != std::string::npos, "the setts' and pavers' pattern as it is; the rest without visible repeats (shifted copies, a larger copy farther off)");
    CHECK(fs.find("abs( m - 7.0 ) < 0.5") == std::string::npos, "the pavements (material 7) have none: drawn as the game draws them");
    CHECK(fs.find("normal = fsPhGroundNormal( normal, vFsMat, vFsPhLocal, vFsWorld, distance(vFsWorld, cameraPosition) );") != std::string::npos && fs.find("uniform sampler2D fsPhN0;") != std::string::npos, "with the asphalt's normal map");
    CHECK(groundMat->patch->key.rfind(groundStock->key + "|fsph:ground:", 0) == 0 && groundMat->patch->uniforms.count("fsPhC0") && std::get<TexturePtr>(groundMat->patch->uniforms.at("fsPhC0")->value) == AssetModels::get().texture(asphaltId), "a program of its own, its textures the library's");
    // (a whole number of pictures on a tile's side: 3 m → 167 pictures on 500 m)
    // (a whole number of pictures on a tile's side: 2.1 m → 238 pictures on 500 m; the large copy 72)
    CHECK(fs.find("fsPhTex( fsPhC0, p, 0.476000, 0.144000, wp.xz * 0.214286, far, d )") != std::string::npos, "laid so that it runs on across the tiles' rims, the copies chosen by the world's place");
    sp.patch = terrainMat->patch.get();
    sp.map = true;
    buildShader(sp, vs, fs);
    CHECK(fs.find("diffuseColor.rgb = fsPhTerrain( diffuseColor.rgb, vFsPhLocal, vFsWorld );") != std::string::npos && fs.find("uniform sampler2D fsPhGrass;") != std::string::npos && fs.find("textureLod( t, vec2( 0.5 ), 12.0 )") != std::string::npos, "the terrain's cover colours take the grass's and the soil's detail");
    sp.patch = bldgMat->patch.get();
    sp.map = false;
    buildShader(sp, vs, fs);
    CHECK(fs.find("normal = normalize( mix( fsPhWallNormal( normal, - vViewPosition, vFsStyle.x, vFsUvd, distance( vFsWorld, cameraPosition ) ), normal, fsGlass ) );") != std::string::npos && fs.find("uniform sampler2D fsPhConcreteN;") != std::string::npos && fs.find("uniform sampler2D fsPhPlaster;") == std::string::npos && fs.find("uniform sampler2D fsPhRoofFlatN;") == std::string::npos && bldgMat->patch->uniforms.count("fsPhBrickN"),
          "look-1: walls and roofs with their normal maps (but the flat roofs, the table draws none there); plaster and concrete walls share one sampler (one texture)");
    CHECK(fs.find("fsPhWallLight( vFsStyle.x, vFsUvd, fsGlass, diffuseColor.rgb );") != std::string::npos && fs.find("r = mix( r, 0.05, glass )") == std::string::npos && fs.find("fsPhRough = clamp( mix( r, 0.05, glass )") != std::string::npos && fs.find("ao = mix( 0.45, 1.0, smoothstep( 0.0, 1.8, above ) );") != std::string::npos,
          "look-1: glass smooth, the wall's foot and its eaves shaded");
    CHECK(samplers(fs) <= 14, "look-1: the buildings' shader takes at most 14 textures of the look (%zu)", samplers(fs));
    CHECK(fs.find("vec3 c = fsPhWall( base + grain, style, uvd, wp, dist );") != std::string::npos && fs.find("fsPhWallTint( fsPhBrick") != std::string::npos && fs.find("fsPhWallTint( fsPhRoofTiles") != std::string::npos && fs.find("style > 9.5") != std::string::npos, "walls and roofs take their kind's detail: brick, plaster, concrete; tiles, flat, metal");
  }
  // the season gives the ground another shader: the look is put on that one
  {
    auto season = std::make_shared<ShaderPatch>(*groundStock);
    season->key = groundStock->key + "|fs-season-ground";
    groundMat->patch = season;
    p.tiles->lookFollow();
    CHECK(groundMat->patch != season && groundMat->patch->key.rfind(season->key + "|fsph:ground:", 0) == 0 && p.tiles->looked() == 2 + p.tiles->tiles.size(), "another shader for the ground (the season's): the look follows on it");
    groundMat->patch = groundStock;
    p.tiles->lookFollow();
  }
  // --- without the network, and read from the device again: as it was ---
  offline = true;
  patch::Assets::get().clear();
  plat::native::wait(patch::Assets::get().loadDevice());
  CHECK(lookHave() == 12 && lookSpec(true).key == spec.key, "offline, from the device's library: the look is as it was (%zu)", lookHave());
  CHECK(plat::native::wait(lookFetch(false, true)) == 1 && lookHave() == 12, "the missing one cannot be had now – and nothing is lost");
  offline = false;
  // --- a picture a patch puts on the road is drawn over the look (its own mesh, the look's shader untouched) ---
  Imported im = plat::native::wait(readImport("brick.png", read("tests/fixtures/assets/brick.png"), false));
  im.meta.licence.spdx = "CC0-1.0";
  im.meta.licence.own = true;
  const std::string brick = patch::Assets::get().keep(im.meta, im.bytes, false)->id;
  const Thing street = *ed.selected;
  CHECK(setSurface(ed, street, "road", brick), "the brick on this road's carriageway");
  p.tiles->setSurfaces(patch::surfacePictures(*p.set));
  CHECK(trianglesOf(overlayOf(p.west(), "skin:" + brick + "#s")) >= 2 && trianglesOf(overlayOf(p.west(), "ground")) < all && p.tiles->looked() == 2 + p.tiles->tiles.size(), "the road's own picture wins where it lies; the look has the rest");
  CHECK(setSurface(ed, street, "road", ""), "taken away again");
  p.tiles->setSurfaces(patch::surfacePictures(*p.set));
  // --- switched off: the stock materials ---
  setLookOn(false);
  CHECK(lookSpec(true).empty(), "switched off: nothing to draw with");
  p.tiles->setLook(nullptr);
  CHECK(p.tiles->looked() == 0 && groundMat->patch == groundStock && terrainMat->patch == terrainStock && bldgMat->patch == bldgStock, "the materials as the game makes them");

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
    CHECK(words.find("Poly Haven look") != std::string::npos && words.find("12 of 13 textures are here") != std::string::npos && words.find("Clean Asphalt – Dimitrios Savva ✓") != std::string::npos && words.find("Concrete Pavement – Charlotte Baglioni") != std::string::npos && words.find("Concrete Pavement – Charlotte Baglioni ✓") == std::string::npos,
          "the switch, what is here, the credits: %s", words.substr(words.find("Poly Haven look") == std::string::npos ? 0 : words.find("Poly Haven look"), 900).c_str());
    CHECK(press(into, "act", "look-res-2k") && lookRes(true) == "2k", "the resolution chosen: 2k");
  }
  {
    // (the pavement's texture can be had now – at 2k)
    (*served)[walk.at("Diffuse").at("1k").at("jpg").at("url").asStr()] = pictureNo(99);
    El into = dom::el("div");
    ui.panel(into);
    CHECK(press(into, "act", "look") && lookOn(), "switched on from the screen");
  }
  for (int i = 0; i < 300 && ui.lookBusy; i++) plat::native::wait(plat::sleep(1));
  CHECK(!ui.lookBusy && lookHave() == 13 && ui.lookStatus == "The look is complete." && askedFor("/2k/concrete_pavement/") >= 1 && askedFor("concrete_pavement_nor_gl_2k") == 0 && askedFor("concrete_pavement_nor_gl_1k") >= 1, "and what was missing is fetched, at 2k – its normal map, over the limit at 2k, at 1k: %s (%zu)", ui.lookStatus.c_str(), lookHave());
  bool walks = false;
  for (const LookSpec::Use& u : lookSpec(true).ground) walks = walks || (u.mats >> GM_SIDEWALK & 1);
  CHECK(walks, "the pavements have their texture now");
  {
    El into = dom::el("div");
    ui.panel(into);
    CHECK(into.textContent().find("All 13 textures are on this device.") != std::string::npos && press(into, "act", "look") && !lookOn(), "all here; switched off again");
  }
  plat::localStorage().removeItem(LOOK_RES_KEY);
  built = false;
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
  int locked = -1;
  sh.lockView = [&locked](bool on) { locked = on ? 1 : 0; };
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
  CHECK(locked == 1 && ui.dressLock, "on: the camera is held");
  ed.select(std::nullopt);
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(into.textContent().find("Tap a house, a road, a tree or a thing.") != std::string::npos && into.textContent().find("The camera is held") != std::string::npos, "on: %s", into.textContent().c_str());
    CHECK(press(into, "act", "dress-lock") && locked == 0 && !ui.dressLock, "\"Unlock camera\"");
  }
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(into.textContent().find("The camera is held") == std::string::npos && press(into, "act", "dress-lock") && locked == 1, "and held again");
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
  const std::string asphalt = lookAsset("clean_asphalt");
  // (2.6 fix – the look check: the strip offered a road and a house the same pictures, the look's textures as broken
  //  pictures, and kept its line of words after another tap)
  for (int i = 0; i < 100; i++) plat::native::wait(plat::sleep(1));
  {
    El into = dom::el("div");
    ui.toolBar(into);
    size_t own = 0, theirs = 0, noPicture = 0;
    std::vector<std::string> offered;
    for (const El& b : into.querySelectorAll(".ed-t26-pick")) {
      (b.dataset("act") == "dress-use" ? own : theirs)++;
      if (b.dataset("act") == "dress-use") {
        offered.push_back(b.dataset("asset"));
        const El img = b.querySelector("img");
        noPicture += img && img.get("src").rfind("data:image/", 0) == 0 ? 0 : 1;
      }
    }
    const auto has = [&](const std::string& slug) { return std::find(offered.begin(), offered.end(), lookAsset(slug)) != offered.end(); };
    // (asphalt_04 is in the library already – the look brought it: it is among the library's, not offered again; asphalt_02 is not: offered)
    CHECK(own >= 2 && theirs == 1, "the strip: the library's pictures (%zu), nothing offered that is here already (%zu)", own, theirs);
    CHECK(has("clean_asphalt") && has("asphalt_04") && has("brick_pavement_02") && !has("clay_roof_tiles_02") && !has("corrugated_iron") && !has("white_stucco_02") && !has("sparse_grass") &&
              std::find(offered.begin(), offered.end(), brick) == offered.end(),
          "for a carriageway: asphalt and paving – no roof tiles, corrugated iron, plaster, grass or brick (%zu)", offered.size());
    CHECK(noPicture == 0, "each with its small picture (%zu without)", noPicture);
    CHECK(press(into, "act", "dress-use", "asset", asphalt), "one tap on the asphalt");
  }
  CHECK(surfaceNow(ed, street, "road") && surfaceNow(ed, street, "road")->asset == asphalt && ui.dressSteps == 1 && ui.dressRecent() == std::vector<std::string>{asphalt} && !ui.dressStatus.empty(), "the carriageway wears it; it is the last used; said so");
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(press(into, "act", "dress-part", "part", "walk") && ui.dressPart["edge"] == "walk", "the pavement chosen");
  }
  for (int i = 0; i < 100 && !ui.dressHits.count("textures/pavement"); i++) plat::native::wait(plat::sleep(1));
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(press(into, "act", "dress-all") && surfaceNow(ed, street, "walk") && surfaceNow(ed, street, "walk")->asset == asphalt, "\"the same for the whole street\": its pavement too (%s)", ui.dressStatus.c_str());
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
  (*served)["https://api.polyhaven.com/info/roof_slates_03"] = read(F + "info_asphalt_02.json");
  {
    // (its files' answer: the asphalt's with other addresses)
    std::string files(reinterpret_cast<const char*>(read(F + "files_asphalt_02.json").data()), read(F + "files_asphalt_02.json").size());
    for (size_t at = files.find("asphalt_02"); at != std::string::npos; at = files.find("asphalt_02", at + 1)) files.replace(at, 10, "roof_slates_03");
    (*served)["https://api.polyhaven.com/files/roof_slates_03"] = Bytes(files.begin(), files.end());
    const Json f = readJson(F + "files_asphalt_02.json");
    int n = 200;
    for (const char* map : {"Diffuse", "nor_gl", "arm"}) {
      std::string url = f.at(map).at("1k").at("jpg").at("url").asStr();
      for (size_t at = url.find("asphalt_02"); at != std::string::npos; at = url.find("asphalt_02", at + 1)) url.replace(at, 10, "roof_slates_03");
      (*served)[url] = pictureNo(n++);
    }
  }
  {
    // (words said of the road stay while the road is what was tapped last)
    El into = dom::el("div");
    ui.toolBar(into);
    ui.dressStatus = "Done: 1.";
    El again = dom::el("div");
    ui.toolBar(again);
    CHECK(again.textContent().find("Done: 1.") != std::string::npos, "the line of words, of the road");
  }
  CHECK(ed.tap(above(255, 155), DOWN) && ed.selected && ed.selected->kind == "building", "a house");
  if (!ed.selected || ed.selected->kind != "building") return;
  const Thing house = *ed.selected;
  {
    // (another tap, another thing: the road's line of words goes; the walls are offered walls' pictures)
    El into = dom::el("div");
    ui.toolBar(into);
    std::vector<std::string> offered;
    for (const El& b : into.querySelectorAll(".ed-t26-pick"))
      if (b.dataset("act") == "dress-use") offered.push_back(b.dataset("asset"));
    const auto has = [&](const std::string& id) { return std::find(offered.begin(), offered.end(), id) != offered.end(); };
    CHECK(ui.dressStatus.empty() && into.textContent().find("Done: 1.") == std::string::npos, "a new tap: the old words are gone (%s)", ui.dressStatus.c_str());
    CHECK(has(lookAsset("white_stucco_02")) && has(lookAsset("red_brick_03")) && has(brick) && !has(asphalt) && !has(lookAsset("clay_roof_tiles_02")) && !has(lookAsset("sparse_grass")),
          "for the walls: plaster, brick – no asphalt, roof tiles or grass (%zu)", offered.size());
  }
  CHECK(ui.dressParts(house) == (std::vector<std::string>{"walls", "wall", "roof"}), "a house: its walls, the wall that was tapped, its roof");
  ui.dressPart["building"] = "roof";
  {
    El into = dom::el("div");
    ui.toolBar(into);
  }
  for (int i = 0; i < 100 && !ui.dressHits.count("textures/roof"); i++) plat::native::wait(plat::sleep(1));
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(press(into, "act", "dress-get", "slug", "roof_slates_03"), "Poly Haven's roof slates offered for the roof – tapped");
  }
  for (int i = 0; i < 300 && (!ui.dressBusy.empty() || patch::Assets::get().mine().size() == before); i++) plat::native::wait(plat::sleep(1));
  std::string tiles;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.from == "polyhaven:roof_slates_03") tiles = m.id;
  const std::optional<BuildingSpec> spec = buildingNow(ed);
  CHECK(!tiles.empty() && spec && spec->rt == tiles, "fetched, kept with its licence, and on the roof (%s)", ui.dressStatus.c_str());
  bool skinned = false;
  for (const auto& o : p.west().overlays) skinned = skinned || o.first == "skin:" + tiles;
  CHECK(skinned, "drawn: the roof's mesh of the picture");
  // the walls: the brick, one tap
  if (ed.selected) CHECK(ui.dressApply(*ed.selected, "walls", brick) && buildingNow(ed) && buildingNow(ed)->wt == brick, "the brick on its walls");
  // one wall by itself (lane B's per-wall materials): the wall that was tapped gets the wood, the others keep the brick
  {
    std::string wood;
    for (const patch::AssetMeta& m : patch::Assets::get().mine())
      if (m.from == "polyhaven:sparse_grass") wood = m.id;
    ed.select(house);
    const long wall = wallAt(ed, house.x, house.z);
    CHECK(wall >= 0 && !wood.empty() && ui.dressApply(house, "wall", wood), "another picture on the wall that was tapped");
    const std::optional<BuildingSpec> one = buildingOf(ed, house.ref);
    CHECK(one && one->wt == brick && one->fw.count(static_cast<size_t>(wall)) && wallPart(one->fw.at(static_cast<size_t>(wall)), "wall").wt == wood, "that wall alone wears it; the house's walls keep the brick");
    CHECK(ed.undo(), "undone");
  }
  // "the same for the houses like this": the other house of the map has the same kind of wall
  CHECK(ui.dressAll(house, "walls", brick) == 1, "the houses with the same kind of wall get it too (the one that has it already is no step)");
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected && ed.selected->kind == "building" && buildingNow(ed) && buildingNow(ed)->wt == brick, "the house beside it wears the brick");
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
  CHECK(ui.dressApply(tree, "model", model) && ui.dressSteps == 1 && p.trees(p.west()) == trees - 1, "the tree made the model – one step (2.6.13: editor/tools/treemodel.h replaceTree)");
  bool stands = false;
  for (const TileObject& o : p.west().header.objects) stands = stands || (o.k == "model" && o.a == model && std::abs(o.x - tree.x) < 0.05 && std::abs(o.z - tree.z) < 0.05);
  CHECK(stands, "which stands where the tree stood");
  {
    El into = dom::el("div");
    ui.toolBar(into);
    CHECK(press(into, "act", "dress-undo") && p.trees(p.west()) == trees, "Undo: the tree again");
    CHECK(press(into, "act", "dress-off") && !ui.dress && locked == 0, "the mode left, the camera free");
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
