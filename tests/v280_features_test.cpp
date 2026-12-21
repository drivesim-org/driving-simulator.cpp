// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Comprehensive verification suite for DriveSim 2.8.0 features:
 *  1. Editor algorithmic auto-fix for map problems (floatingProp, modelMissing, signalNeverGreen,
 *     signalConflict, steepSlope, buildingInRoad, trySuggestedAll + 1-step undo + FindingsUi).
 *  2. Sub-rect texture crops & random multi-crop scatter (40 × 40 cm tiles cropped from a 50 × 50 m
 *     texture without squashing, distinct (uo, vo) offsets, reroll, draped mesh over roads/ground).
 *  3. Placeable pedestrians (pose, periodic, circle & rect restricted zones with strict clamping).
 *  4. Full Poly Haven World mode & browser RAM/VRAM optimizations (Settings sparse JSON, AssetModels
 *     LRU eviction & in-place setTextureMaxSide, TileLook 4 building variants <= 13 WebGL2 samplers,
 *     PropRenderer::setLookTrees radius-driven LODs & stock tree hide/restore).
 *  5. Optional headless OpenGL visual renders (pass an output directory as argv[1] to save PNGs).
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "core/geom.h"
#include "editor/editor.h"
#include "editor/tools/area.h"
#include "editor/tools/asset.h"
#include "editor/tools/phworld.h"
#include "editor/tools/placedped.h"
#include "editor/tools/signal.h"
#include "editor/tools/surface.h"
#include "editor/validate.h"
#include "editor_things.h"
#include "editor_townmap.h"
#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "engine/shaders.h"
#include "game/game_placedpeds.h"
#include "game/settings.h"
#include "patch/assets.h"
#include "patch/placedped.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/assetmodels.h"
#include "render/people.h"
#include "render/props.h"
#include "render/tiles.h"
#include "ui/editor/findings.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using dom::El;

namespace {

#undef CHECK
int failures = 0;

#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

Bytes makeGridPng(int w, int h, int seed) {
  Canvas c(w, h);
  Ctx2D g = c.getContext2D();
  g.fillStyle("#c8c6be");
  g.fillRect(0, 0, w, h);
  // Multi-colored distinct tiles across a 50 × 50 m virtual sheet so sub-crops visibly differ
  const int cells = 8;
  const int cw = std::max(1, w / cells), ch = std::max(1, h / cells);
  for (int y = 0; y < cells; y++) {
    for (int x = 0; x < cells; x++) {
      const int idx = y * cells + x + seed * 13;
      char col[16];
      std::snprintf(col, sizeof col, "#%02x%02x%02x", 110 + (idx * 29) % 120, 110 + (idx * 53) % 120, 100 + (idx * 71) % 120);
      g.fillStyle(col);
      g.fillRect(x * cw + 1, y * ch + 1, std::max(1, cw - 2), std::max(1, ch - 2));
    }
  }
  const std::string url = c.toDataURL("image/png");
  return base64Decode(url.substr(url.find(',') + 1));
}

std::string keepTestTexture(const std::string& name, int w, int h, double tileMetres, int seed) {
  Bytes png = makeGridPng(w, h, seed);
  Imported im = plat::native::wait(readImport(name, std::move(png), false));
  im.meta.licence.spdx = "CC0-1.0";
  im.meta.licence.own = true;
  im.meta.tile = tileMetres;
  const auto kept = patch::Assets::get().keep(im.meta, im.bytes, false);
  return kept ? kept->id : std::string();
}

Bytes readFileBytes(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::vector<const Finding*> ofKind(const Validator& v, const std::string& kind) {
  std::vector<const Finding*> out;
  for (const Finding& f : v.all())
    if (f.kind == kind) out.push_back(&f);
  return out;
}

void testAutoFix() {
  std::printf("1. Editor algorithmic auto-fix\n");
  edtest::forgetDevice();
  patch::PatchStore store;
  edtest::TownMap m;
  Editor ed(m.host(&store));
  Validator v(ed);
  v.update();

  // (a) signalNeverGreen & signalConflict -> suggested repairs (preserving empty quick-fix invariant on signalNeverGreen!)
  CHECK(ed.selectSignal(0), "select signal 0");
  {
    std::vector<Phase> p = phasesOf(ed.selected->record);
    // Make group 1 red in all phases -> signalNeverGreen
    for (Phase& ph : p) setPhaseLetter(p, static_cast<size_t>(&ph - &p[0]), 1, 'R', 2);
    CHECK(ed.set("phases", phasesJson(p)), "make group 1 never green");
    plat::native::wait(ed.settled());
    v.update();
    const auto ng = ofKind(v, "signalNeverGreen");
    CHECK(ng.size() == 1 && ng[0]->fixes.empty() && ng[0]->suggested == "signalAddPhase",
          "signalNeverGreen has empty fixes (backward compat) + suggested='signalAddPhase' (got %zu, '%s')",
          ng.size(), ng.empty() ? "" : ng[0]->suggested.c_str());
    if (!ng.empty()) {
      CHECK(fixFinding(ed, *ng[0], ng[0]->suggested), "algorithmic signalAddPhase succeeds");
      plat::native::wait(ed.settled());
      v.update();
      CHECK(ofKind(v, "signalNeverGreen").empty(), "signalNeverGreen resolved after signalAddPhase");
      CHECK(ed.undo(), "signalAddPhase undone cleanly in 1 step");
      plat::native::wait(ed.settled());
      v.update();
      CHECK(ofKind(v, "signalNeverGreen").size() == 1, "undo restores signalNeverGreen");
      CHECK(ed.undo(), "undo signal edit back to clean baseline");
      plat::native::wait(ed.settled());
    }
  }
  {
    // signalConflict where NEITHER group has its own separate green -> signalSplit cannot run -> suggested='signalSeparate'!
    CHECK(ed.selectSignal(0), "re-select signal 0");
    std::vector<Phase> p = {Phase{.d = 12, .s = "GG"}, Phase{.d = 4, .s = "RR"}};
    CHECK(ed.set("phases", phasesJson(p)), "create unfixable shared-only signalConflict");
    plat::native::wait(ed.settled());
    v.update();
    const auto cf = ofKind(v, "signalConflict");
    CHECK(cf.size() == 1 && cf[0]->fixes.empty() && cf[0]->suggested == "signalSeparate", "signalConflict has suggested='signalSeparate'");
    if (!cf.empty()) {
      CHECK(fixFinding(ed, *cf[0], cf[0]->suggested), "signalSeparate succeeds");
      plat::native::wait(ed.settled());
      v.update();
      CHECK(ofKind(v, "signalConflict").empty() && ofKind(v, "signalNeverGreen").empty(),
            "signalSeparate resolves conflict without starving either group");
      CHECK(ed.undo() && ed.undo(), "undo conflict + setup");
      plat::native::wait(ed.settled());
    }
  }

  // (b) floatingProp + modelMissing on real tiled map (tmap::Place) -> trySuggestedAll in 1 step + FindingsUi
  {
    tmap::forgetDevice();
    patch::PatchStore tstore;
    tmap::Place p;
    Editor ted(p.host(&tstore));
    Validator tv(ted);
    Json fl;
    fl.kind = Json::Kind::Object;
    fl.object["k"] = Json("bollard");
    fl.object["dy"] = Json(2.5);
    CHECK(ted.add("object", 210.0, 290.0, std::move(fl)), "place floating bollard (dy = 2.5 m)");
    Json mm;
    mm.kind = Json::Kind::Object;
    mm.object["k"] = Json("model");
    mm.object["a"] = Json("missing_asset_deadbeef");
    CHECK(ted.add("object", 214.0, 290.0, std::move(mm)), "place missing-model object");
    plat::native::wait(ted.settled());
    tv.update();
    const auto flFound = ofKind(tv, "floatingProp");
    const auto mmFound = ofKind(tv, "modelMissing");
    CHECK(flFound.size() == 1 && flFound[0]->suggested == "snapToGround", "floatingProp detected with suggested='snapToGround'");
    CHECK(mmFound.size() == 1 && mmFound[0]->suggested == "replacePlaceholder", "modelMissing detected with suggested='replacePlaceholder'");

    // FindingsUi renders Try button & batch button
    FindingsHost fh;
    fh.editor = &ted;
    fh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
    fh.center = [] { return std::array<double, 2>{212.0, 290.0}; };
    FindingsUi fui(std::move(fh));
    fui.validator.update();
    El panel = dom::el("div");
    fui.panel(panel);
    CHECK(!panel.querySelectorAll(".ed-finding-suggest").empty(), "FindingsUi renders 'Try: ...' button on cards");
    CHECK(panel.textContent().find("Try suggested fixes here") != std::string::npos, "FindingsUi renders batch 'Try suggested fixes here' button");

    std::vector<const Finding*> batch;
    for (const Finding& f : tv.all())
      if (!f.suggested.empty()) batch.push_back(&f);
    const size_t nFixed = trySuggestedAll(ted, batch);
    CHECK(nFixed >= 2, "trySuggestedAll applied >= 2 algorithmic repairs (%zu)", nFixed);
    plat::native::wait(ted.settled());
    tv.update();
    CHECK(ofKind(tv, "floatingProp").empty() && ofKind(tv, "modelMissing").empty(), "both floatingProp and modelMissing resolved");
    CHECK(ted.undo(), "trySuggestedAll undone cleanly in 1 step");
    plat::native::wait(ted.settled());
    tv.update();
    CHECK(ofKind(tv, "floatingProp").size() == 1 && ofKind(tv, "modelMissing").size() == 1, "1-step undo restores both findings");
  }
}

void testSubRectTexturePatches(const std::string& shotDir) {
  std::printf("2. Sub-rect texture patches & random multi-crop scatter\n");
  tmap::forgetDevice();
  patch::Assets::get().clear();
  patch::PatchStore store;
  tmap::Place p;
  Editor ed(p.host(&store));

  const std::string tileTex = keepTestTexture("concrete_sheet_50m.png", 128, 128, 50.0, 1);
  CHECK(!tileTex.empty(), "created 50x50 m concrete sheet test texture");

  // 40 x 40 cm patch outline must be accepted by patchOutlineOk & addSurfacePatch
  const std::vector<double> tile40 = surfaceSquare(200.0, 300.5, 0.40);
  CHECK(patchOutlineOk(tile40), "patchOutlineOk accepts 40 x 40 cm square");
  CHECK(addSurfacePatch(ed, tile40, tileTex, 50.0, 15.0, 0.37, 0.61), "addSurfacePatch places 40 x 40 cm crop from 50 m sheet");
  plat::native::wait(ed.settled());

  auto pics = patch::surfacePictures(*p.set);
  CHECK(pics.size() == 1 && pics[0].patch && std::abs(pics[0].m - 50.0) < 1e-6 &&
            std::abs(pics[0].uo - 0.37) < 1e-4 && std::abs(pics[0].vo - 0.61) < 1e-4,
        "surfacePictures preserves patch=true, m=50, uo=0.37, vo=0.61");

  // Apply to TileManager and verify draped overlay mesh UVs span ~0.008 (40cm / 50m), NOT squashed 0..1!
  p.tiles->setSurfaces(pics);
  std::shared_ptr<Mesh> skinMesh;
  for (const auto& ov : p.west().overlays)
    if (ov.first == "skin:" + tileTex + "#s") skinMesh = ov.second;
  CHECK(skinMesh != nullptr && skinMesh->geometry && skinMesh->geometry->getAttribute("uv"), "draped skin overlay built for 40 cm patch");
  if (skinMesh && skinMesh->geometry) {
    const AttrPtr uv = skinMesh->geometry->getAttribute("uv");
    double uMin = 1e9, uMax = -1e9, vMin = 1e9, vMax = -1e9;
    for (size_t i = 0; i < uv->count(); i++) {
      uMin = std::min(uMin, uv->getX(i));
      uMax = std::max(uMax, uv->getX(i));
      vMin = std::min(vMin, uv->getY(i));
      vMax = std::max(vMax, uv->getY(i));
    }
    const double du = uMax - uMin, dv = vMax - vMin;
    CHECK(du > 0.005 && du < 0.015 && dv > 0.005 && dv < 0.015,
          "40 cm cutout on 50 m texture has exact sub-rect UV span (~0.008..0.011 rotated), got du=%.5f dv=%.5f", du, dv);
    CHECK(uMin > 0.30 && uMax < 0.45 && vMin > 0.55 && vMax < 0.70,
          "UV offset centered near (0.37, 0.61), got u=[%.3f..%.3f] v=[%.3f..%.3f]", uMin, uMax, vMin, vMax);
  }

  // Reroll crop on selected patch
  CHECK(ed.selected && ed.selected->kind == "area", "placed patch is selected");
  if (ed.selected) {
    const auto before = surfaceNow(ed, *ed.selected, "both");
    CHECK(before && rerollSurfaceCrop(ed, *ed.selected, "both", 999), "rerollSurfaceCrop succeeds");
    const auto after = surfaceNow(ed, *ed.selected, "both");
    CHECK(after && (std::abs(after->uo - before->uo) > 0.01 || std::abs(after->vo - before->vo) > 0.01),
          "rerollSurfaceCrop selects a different (uo, vo) crop");
  }

  // Scatter 6 distinct randomly-cropped 40 x 40 cm patches on one spot in 1 undoable step
  const int scattered = scatterSurfacePatches(ed, 205.0, 300.5, 0.40, 6, 1.5, tileTex, 50.0, 77);
  CHECK(scattered == 6, "scatterSurfacePatches placed all 6 patches (%d)", scattered);
  plat::native::wait(ed.settled());
  pics = patch::surfacePictures(*p.set);
  CHECK(pics.size() == 7, "now 7 surface patches total (%zu)", pics.size());
  std::set<std::pair<int, int>> uniqueCrops;
  for (const auto& sp : pics) uniqueCrops.emplace(static_cast<int>(std::round(sp.uo * 1000)), static_cast<int>(std::round(sp.vo * 1000)));
  CHECK(uniqueCrops.size() >= 6, "scattered patches have distinct random sub-crops (%zu unique)", uniqueCrops.size());

  // Single undo removes all 6 scattered patches at once
  CHECK(ed.undo(), "undo removes entire 6-patch scatter in 1 step");
  plat::native::wait(ed.settled());
  CHECK(patch::surfacePictures(*p.set).size() == 1, "back to 1 patch after 1-step undo");
  (void)shotDir;
}

void testPlacedPedestrians(const std::string& shotDir) {
  std::printf("3. Placeable posed, periodic & zone-bounded pedestrians\n");
  tmap::forgetDevice();
  patch::PatchStore store;
  tmap::Place p;
  Editor ed(p.host(&store));

  // (a) Fixed pose
  patch::PlacedPedSpec spec;
  spec.look = 18;  // Police look
  spec.mode = "pose";
  spec.pose = "wave";
  spec.seed = 42;
  CHECK(placePed(ed, 200.0, 302.0, 1.2, spec), "placePed creates fixed-pose police pedestrian");
  plat::native::wait(ed.settled());
  CHECK(ed.selected && ed.selected->kind == "object", "placed ped is selected");
  const auto readBack = ed.selected ? placedPedOf(*ed.selected) : std::nullopt;
  CHECK(readBack && readBack->look == 18 && readBack->mode == "pose" && readBack->pose == "wave",
        "placedPedOf round-trips look=18, mode='pose', pose='wave'");

  PlacedPedRuntime rt;
  rt.homeX = 200.0;
  rt.homeY = 0.0;
  rt.homeZ = 302.0;
  rt.homeYaw = 1.2;
  rt.x = rt.homeX;
  rt.z = rt.homeZ;
  rt.yaw = rt.homeYaw;
  rt.spec = spec;
  const PersonPose pFixed = evaluatePlacedPed(rt, 0.05, 5.0);
  CHECK(std::abs(pFixed.x - 200.0) < 1e-6 && std::abs(pFixed.z - 302.0) < 1e-6 && pFixed.walk < 0 && pFixed.arms.has_value(),
        "fixed pose holds exact position and raised wave arm");

  // (b) Periodic pose
  spec.mode = "periodic";
  spec.pose = "phone";
  spec.interval = 10.0;
  spec.duration = 3.0;
  CHECK(setPlacedPed(ed, *ed.selected, spec), "setPlacedPed updates to periodic phone pose");
  rt.spec = spec;
  bool sawPose = false, sawIdle = false;
  for (int i = 0; i < 40; i++) {
    const PersonPose pp = evaluatePlacedPed(rt, 0.25, i * 0.5);
    if (pp.arms.has_value()) sawPose = true;
    else sawIdle = true;
  }
  CHECK(sawPose && sawIdle, "periodic mode alternates between target pose ('phone' arms) and idle standing");

  // (c) Circle restricted zone — verify movement AND strict clamping over 120 simulated seconds
  spec.mode = "zone";
  spec.shape = "circle";
  spec.radius = 3.5;
  spec.speed = 1.2;
  spec.seed = 17;
  rt.spec = spec;
  rt.x = rt.homeX;
  rt.z = rt.homeZ;
  rt.walking = false;
  rt.pauseTimer = 0;
  double maxR = 0, moved = 0;
  for (int i = 0; i < 480; i++) {
    const double px = rt.x, pz = rt.z;
    const PersonPose zp = evaluatePlacedPed(rt, 0.25, i * 0.25);
    maxR = std::max(maxR, std::hypot(zp.x - rt.homeX, zp.z - rt.homeZ));
    moved += std::hypot(zp.x - px, zp.z - pz);
  }
  CHECK(moved > 5.0 && maxR <= spec.radius + 0.05, "circle zone ped wanders (moved=%.1f m) and stays inside r=%.2f (maxR=%.2f)", moved, spec.radius, maxR);
  CHECK(patch::placedPedZoneOutline(200.0, 302.0, 0.0, spec).size() >= 32, "circle zone outline ring generated");

  // (d) Rotated rectangular restricted zone — verify movement AND strict rotated-box clamping
  spec.shape = "rect";
  spec.width = 6.0;
  spec.depth = 2.6;
  rt.homeYaw = 0.7;
  rt.spec = spec;
  rt.x = rt.homeX;
  rt.z = rt.homeZ;
  rt.walking = false;
  rt.pauseTimer = 0;
  // Transform world delta back to zone-local frame via inverse rotation (-homeYaw)
  const double c = std::cos(-rt.homeYaw), s = std::sin(-rt.homeYaw);
  double maxLx = 0, maxLz = 0, rectMoved = 0;
  for (int i = 0; i < 480; i++) {
    const double px = rt.x, pz = rt.z;
    const PersonPose zp = evaluatePlacedPed(rt, 0.25, i * 0.25);
    const double dx = zp.x - rt.homeX, dz = zp.z - rt.homeZ;
    const double lx = dx * c - dz * s, lz = dx * s + dz * c;
    maxLx = std::max(maxLx, std::abs(lx));
    maxLz = std::max(maxLz, std::abs(lz));
    rectMoved += std::hypot(zp.x - px, zp.z - pz);
  }
  CHECK(rectMoved > 4.0 && maxLx <= spec.width * 0.5 + 0.05 && maxLz <= spec.depth * 0.5 + 0.05,
        "rect zone ped wanders (moved=%.1f m) and stays inside %.1fx%.1f (maxLx=%.2f maxLz=%.2f)",
        rectMoved, spec.width, spec.depth, maxLx, maxLz);
  CHECK(patch::placedPedZoneOutline(200.0, 302.0, 0.7, spec).size() == 8, "rect zone outline has 4 corners");

  // Optional headless OpenGL render of posed pedestrians + scattered concrete tile patches
  if (!shotDir.empty() && plat::gl::createContext("v280_features_test", 640, 360)) {
    Renderer renderer;
    renderer.init();
    renderer.setSize(640, 360);
    auto scene = make<Scene>();
    scene->background = Color(0x9ec0e0);
    scene->add(hemisphereLight(Color(0xdfeeff), Color(0x6a6e60), 1.0));
    LightPtr sun = directionalLight(Color(0xfff6e5), 1.8);
    sun->position.set(12, 20, 10);
    sun->target->position.set(0.8, 0.5, 0.0);
    scene->add(sun);
    scene->add(sun->target);

    // Asphalt ground + 6 scattered 40x40 cm concrete tile cutouts from 50 m texture sheet
    auto roadMat = lambert({.color = Color(0x4b4e54)});
    auto road = make<Mesh>(planeGeometry(16, 16)->rotateX(-PI / 2).shared_from_this(), roadMat);
    scene->add(road);

    const std::string texId = keepTestTexture("visual_tiles_50m.png", 256, 256, 50.0, 3);
    const TexturePtr tex = AssetModels::get().texture(texId);
    for (int k = 0; k < 40 && (!tex || !tex->image); k++) plat::native::wait(plat::sleep(10));
    auto patchMat = lambert({.map = tex});
    for (int i = 0; i < 6; i++) {
      const double ang = i * 2.39996;
      const double rad = 0.65 + 0.35 * i;
      const double px = std::cos(ang) * rad - 1.2, pz = std::sin(ang) * rad;
      const double uo = hash01(i * 19.0 + 3.0) * 0.85, vo = hash01(i * 31.0 + 7.0) * 0.85;
      auto g = planeGeometry(0.45, 0.45);
      g->rotateX(-PI / 2);
      // Sub-rect crop UV (each tile shows a distinct small square from the large texture sheet)
      std::vector<float> uvs = {
          static_cast<float>(uo), static_cast<float>(vo),
          static_cast<float>(uo + 0.11), static_cast<float>(vo),
          static_cast<float>(uo), static_cast<float>(vo + 0.11),
          static_cast<float>(uo + 0.11), static_cast<float>(vo + 0.11),
      };
      g->setAttribute("uv", attr(std::move(uvs), 2));
      auto m = make<Mesh>(g, patchMat);
      m->position.set(px, 0.02, pz);
      m->rotation.y = i * 0.5;
      scene->add(m);
    }

    // Placed pedestrians in distinct poses (wave, umbrella, phone, worker)
    PeopleRenderer pr(16);
    pr.wear(workerLook(17, "yellow"));
    pr.wear(roleLook(18, 7, "police"));
    scene->add(pr.group);
    std::vector<PersonPose> poses;
    const std::pair<const char*, int> demoPeds[] = {{"wave", 0}, {"umbrella", 4}, {"phone", 17}, {"work", 18}};
    for (int i = 0; i < 4; i++) {
      PlacedPedRuntime demo;
      demo.homeX = 0.6 + i * 1.15;
      demo.homeY = 0;
      demo.homeZ = -0.3 + (i % 2) * 0.7;
      demo.homeYaw = -0.35;
      demo.x = demo.homeX;
      demo.z = demo.homeZ;
      demo.yaw = demo.homeYaw;
      demo.spec.mode = "pose";
      demo.spec.pose = demoPeds[i].first;
      demo.spec.look = demoPeds[i].second;
      poses.push_back(evaluatePlacedPed(demo, 0.05, 1.2));
    }
    pr.update(poses, 1.2);

    auto cam = perspectiveCamera(42, 640.0 / 360.0, 0.1, 100);
    cam->position.set(0.8, 2.9, 6.4);
    cam->lookAt(0.8, 0.7, 0.0);
    cam->updateMatrixWorld();
    scene->updateMatrixWorld(true);
    plat::native::drain();
    renderer.render(*scene, *cam);
    const std::string outPng = shotDir + "/v280_patches_and_peds.png";
    plat::gl::savePng(outPng, 640, 360);
    std::printf("  saved visual check: %s\n", outPng.c_str());
  }
}

void testPolyHavenWorldAndMemory() {
  std::printf("4. Full Poly Haven world mode, building variants, tree LODs & LRU memory\n");
  // (a) Settings sparse serialization + radius clamping
  {
    plat::localStorage().removeItem("fahrsim-baunatal.settings.v2");
    plat::localStorage().removeItem("fahrsim-baunatal.settings.v1");
    Settings s = DEFAULT_SETTINGS();
    CHECK(!s.polyhavenWorld && std::abs(s.polyhavenRadius - 90.0) < 1e-6, "defaults: polyhavenWorld=false, radius=90");
    saveSettings(s);
    const std::string rawDefault = plat::localStorage().getItem("fahrsim-baunatal.settings.v2").value_or("");
    CHECK(rawDefault.find("polyhavenWorld") == std::string::npos && rawDefault.find("polyhavenRadius") == std::string::npos,
          "default settings omit polyhavenWorld/polyhavenRadius (sparse backward compat)");

    s.polyhavenWorld = true;
    s.polyhavenRadius = 180.0;
    saveSettings(s);
    Settings loaded = loadSettings();
    CHECK(loaded.polyhavenWorld && std::abs(loaded.polyhavenRadius - 180.0) < 1e-6, "round-trips polyhavenWorld=true, radius=180");

    // Out-of-range clamping
    s.polyhavenRadius = 999.0;
    saveSettings(s);
    CHECK(std::abs(loadSettings().polyhavenRadius - 250.0) < 1e-6, "radius clamped to max 250 m");
    s.polyhavenRadius = 5.0;
    saveSettings(s);
    CHECK(std::abs(loadSettings().polyhavenRadius - 30.0) < 1e-6, "radius clamped to min 30 m");
  }

  // (b) AssetModels LRU eviction + in-place setTextureMaxSide (zero TexturePtr churn / zero shader recompiles!)
  {
    patch::Assets::get().clear();
    std::vector<std::string> ids;
    for (int i = 0; i < 6; i++) ids.push_back(keepTestTexture("lru_" + std::to_string(i) + ".png", 256, 256, 2.0, i + 10));
    std::vector<TexturePtr> ptrs;
    for (const std::string& id : ids) ptrs.push_back(AssetModels::get().texture(id));
    auto allLoaded = [&]() {
      for (const TexturePtr& t : ptrs) {
        if (!t || t->width <= 0) return false;
      }
      return AssetModels::get().estimatedTextureBytes() > 0;
    };
    for (int step = 0; step < 120 && !allLoaded(); step++) plat::native::wait(plat::sleep(10));
    const size_t beforeBytes = AssetModels::get().estimatedTextureBytes();
    CHECK(beforeBytes > 0, "AssetModels tracks estimated GPU texture bytes (%zu)", beforeBytes);

    // In-place downscale to 64px keeps EXACT same TexturePtr!
    const TexturePtr origPtr = ptrs[0];
    CHECK(AssetModels::get().setTextureMaxSide(ids[0], 64), "setTextureMaxSide(64) scheduled cleanly");
    for (int step = 0; step < 60 && origPtr->width != 64; step++) plat::native::wait(plat::sleep(10));
    CHECK(AssetModels::get().texture(ids[0]) == origPtr && origPtr->width == 64,
          "setTextureMaxSide updates Texture in-place (same TexturePtr, width=%d)", origPtr->width);

    // Release local references (simulating unloaded tiles), touch ids[5] most recently, then trim LRU to a tight budget
    ptrs.clear();
    AssetModels::get().touch(ids[5]);
    const size_t evicted = AssetModels::get().trimCache(128 * 1024, 2);
    CHECK(evicted >= 3 && AssetModels::get().estimatedTextureBytes() < beforeBytes,
          "LRU trimCache evicted %zu entries (bytes %zu -> %zu)", evicted, beforeBytes, AssetModels::get().estimatedTextureBytes());
  }

  // (c) TileLook building shader with all 4 new variant slots strictly stays <= 13 samplers (WebGL2 safe!)
  {
    TileLook look;
    look.key = "v280-variants";
    const auto mkSlot = [](int seed, bool pattern) {
      TileLook::Slot s;
      s.colour = dataTexture(std::vector<uint8_t>(16, static_cast<uint8_t>(seed)), 2, 2);
      s.normal = dataTexture(std::vector<uint8_t>(16, static_cast<uint8_t>(seed + 50)), 2, 2);
      s.metres = 2.0;
      s.pattern = pattern;
      return s;
    };
    look.roofMetal = mkSlot(1, true);
    look.roofFlat = mkSlot(2, false);
    look.roofTiles = mkSlot(3, true);
    look.brick = mkSlot(4, true);
    look.concrete = mkSlot(5, false);
    look.plaster = look.concrete;  // shared stucco just like real look
    look.plaster2 = mkSlot(6, false);
    look.stone = mkSlot(7, false);
    look.roofTiles2 = mkSlot(8, true);
    look.roofSlate = mkSlot(9, true);

    const std::string shader = TileManager::lookShader(look, "building");
    size_t samplerCount = 0;
    for (size_t pos = shader.find("uniform sampler2D "); pos != std::string::npos; pos = shader.find("uniform sampler2D ", pos + 1)) samplerCount++;
    CHECK(shader.find("fsPhHash( floor( wp.xz / 14.0 ) )") != std::string::npos, "building shader varies houses by world grid hash");
    CHECK(shader.find("fsPhPlaster2") != std::string::npos && shader.find("fsPhStone") != std::string::npos &&
              shader.find("fsPhRoofTiles2") != std::string::npos && shader.find("fsPhRoofSlate") != std::string::npos,
          "building shader includes all 4 Poly Haven architectural variety slots");
    CHECK(samplerCount <= 13, "building shader strictly respects WebGL2 13-sampler cap (got %zu)", samplerCount);
  }

  // (d) PropRenderer::setLookTrees radius-driven LODs + stock tree hide/restore
  {
    patch::Assets::get().clear();
    const Bytes crateGlb = readFileBytes("tests/fixtures/assets/crate.glb");
    CHECK(!crateGlb.empty(), "loaded crate.glb fixture as synthetic tree model");
    Imported im = importModel("test_tree.glb", crateGlb, false);
    im.meta.licence.spdx = "CC0-1.0";
    im.meta.licence.own = true;
    const auto kept = patch::Assets::get().keep(im.meta, im.bytes, false);
    CHECK(kept.has_value(), "kept synthetic tree model");

    tmap::Place p;
    PropRenderer props;
    props.add(p.west());
    CHECK(props.lookTreesActive() == 0, "stock trees initially not replaced");

    std::array<std::string, 4> treeAssets{};
    treeAssets[0] = kept->id;
    props.setLookTrees(treeAssets, 60.0);
    props.update(200.0, 300.0, 1.0, 0.0);
    const double near60 = props.treeModels.nearReach;
    const size_t activeTrees = props.lookTreesActive();
    CHECK(activeTrees > 0 && props.treeModels.stats().trees >= activeTrees,
          "setLookTrees routes %zu stock trees into TreeModelRenderer (stats=%zu)", activeTrees, props.treeModels.stats().trees);

    props.setLookTrees(treeAssets, 200.0);
    props.update(200.0, 300.0, 1.0, 0.0);
    CHECK(props.treeModels.nearReach > near60 && props.lookRadius == 200.0 && props.lookNear > 30,
          "radius slider scales nearReach (%.1f -> %.1f), lookRadius=%.0f, lookNear=%zu",
          near60, props.treeModels.nearReach, props.lookRadius, props.lookNear);

    // Turning OFF immediately restores stock trees
    props.setLookTrees({}, 90.0);
    props.update(200.0, 300.0, 1.0, 0.0);
    CHECK(props.lookTreesActive() == 0 && props.treeModels.stats().trees == 0,
          "clearing setLookTrees immediately restores stock trees");
  }

  // (e) Curated Poly Haven world catalog sanity
  CHECK(phWorldExtraTextures().size() == 4 && phWorldTrees().size() == 3 && phWorldCredits().size() == 7,
        "Poly Haven world catalog has 4 building variants, 3 tree/bush models, and 7 CC0 credits");
}

}  // namespace

int main(int argc, char** argv) {
  plat::native::wait(loadTexts("en"));
  const std::string shotDir = argc > 1 ? std::string(argv[1]) : std::string();
  testAutoFix();
  testSubRectTexturePatches(shotDir);
  testPlacedPedestrians(shotDir);
  testPolyHavenWorldAndMemory();
  if (failures > 0) {
    std::printf("FAILED: %d check(s)\n", failures);
    return 1;
  }
  std::printf("OK: all DriveSim 2.8.0 feature checks passed!\n");
  return 0;
}
