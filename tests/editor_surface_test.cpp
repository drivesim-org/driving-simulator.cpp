// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 5): a picture on any surface – "I want asphalt to have a texture from polyhaven" – on the
 * small made-up map of editor_things.h, with a brick picture of tests/fixtures/assets (own work, CC0).
 *
 * What is **drawn** is looked at, not only the lists:
 *  - a road (made anew with a pavement): "Carriageway" → the triangles of the ground's mesh that are carriageway
 *    inside the road's footprint are **no longer in that mesh** and are drawn in a mesh of the picture instead – the
 *    same triangles, none twice, none left of the stock surface –, with u, v along the road in pictures; the
 *    pavements stay as they are, and take a picture of their own; larger pictures; turned; another picture; undo;
 *    away with it: the ground whole again; the road changed afterwards: the picture lies on the new ground by itself;
 *    the tile's lists made anew: it stays;
 *  - the bare ground: a square of the picture laid on the terrain – its area the square's, its height the ground's,
 *    cut at the tiles' rim without a gap or an overlap; an area's own picture, taken away with the area;
 *  - a thing drawn with an imported model: a picture in place of one of its materials, of all of them (its record's
 *    `tex`, the instance's materials), back to its own;
 *  - the screen: the inspector's "Surface" box (rows per part, choose → the library in "pick" mode → "Use here";
 *    − / +, turn, remove), the tool (a card's "Put on a surface": the selection's parts in the bar; a tap on a road, on
 *    the bare ground);
 *  - a patch that puts pictures on the ground is applied by a game that never opened the editor, and **baked**: the
 *    triangles out of the tile's `ground`, into its `skin_*` – proven against the overlay, drawn from the part alone.
 */
#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>

#include "core/geom.h"
#include "editor/bake.h"
#include "editor/tools/area.h"
#include "editor/tools/asset.h"
#include "editor/tools/surface.h"
#include "editor_things.h"
#include "patch/assets.h"
#include "platform/dom.h"
#include "render/assetmodels.h"
#include "ui/editor/assets.h"
#include "ui/editor/surface.h"
#include "ui/editor/texts.h"
#include "world/mappart.h"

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

bool press(const El& where, const char* attr, const std::string& value, const std::string& part = "") {
  for (const El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value && (part.empty() || b.dataset("part") == part) && !b.disabled()) {
      b.click();
      return true;
    }
  return false;
}

/** a picture kept in the library (own work): the brick, or another */
std::string keepPicture(const std::string& file, double tile) {
  Imported im = plat::native::wait(readImport(file, read("tests/fixtures/assets/" + file), false));
  im.meta.licence.spdx = "CC0-1.0";
  im.meta.licence.own = true;
  im.meta.licence.author = "tests";
  im.meta.tile = tile;
  const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(im.meta, im.bytes, false);
  assert(kept);
  return kept->id;
}

/** one triangle as drawn: its corners in world metres, its material (-1: a picture's mesh), its u, v */
struct Tri {
  double x[3], y[3], z[3], u[3], v[3];
  int mat = -1;
  double mx() const { return (x[0] + x[1] + x[2]) / 3; }
  double mz() const { return (z[0] + z[1] + z[2]) / 3; }
  double area() const { return std::abs((x[1] - x[0]) * (z[2] - z[0]) - (x[2] - x[0]) * (z[1] - z[0])) / 2; }
  /** the same triangle by its corners (in the tile's whole numbers), whichever comes first */
  std::string key() const {
    std::vector<std::string> c;
    for (int k = 0; k < 3; k++) c.push_back(std::to_string(std::llround(x[k] * 50)) + "," + std::to_string(std::llround(y[k] * 100)) + "," + std::to_string(std::llround(z[k] * 50)));
    std::sort(c.begin(), c.end());
    return c[0] + ";" + c[1] + ";" + c[2];
  }
};

std::vector<Tri> trianglesOf(const LoadedTile& t, const std::shared_ptr<Mesh>& m) {
  std::vector<Tri> out;
  if (!m || !m->geometry || !m->geometry->index || !m->geometry->position()) return out;
  const BufferGeometry& g = *m->geometry;
  const AttrPtr p = g.position(), amat = g.getAttribute("amat"), uv = g.getAttribute("uv");
  for (size_t i = 0; i + 2 < g.index->length(); i += 3) {
    Tri tri;
    for (size_t k = 0; k < 3; k++) {
      const size_t v = static_cast<size_t>(g.index->at(i + k));
      tri.x[k] = t.header.cx + p->at(v * 3) * POS_XZ_SCALE;
      tri.y[k] = t.header.yBase + p->at(v * 3 + 1) * POS_Y_SCALE;
      tri.z[k] = t.header.cz + p->at(v * 3 + 2) * POS_XZ_SCALE;
      tri.u[k] = uv ? uv->at(v * 2) : 0;
      tri.v[k] = uv ? uv->at(v * 2 + 1) : 0;
      if (k == 0 && amat) tri.mat = static_cast<int>(amat->at(v));
    }
    out.push_back(tri);
  }
  return out;
}

/** the ground made anew of a tile, and the mesh of a picture on its surfaces (null: none) */
std::shared_ptr<Mesh> overlayOf(const LoadedTile& t, const std::string& layer) {
  for (const auto& o : t.overlays)
    if (o.first == layer) return o.second;
  return nullptr;
}
std::shared_ptr<Mesh> pictureOf(const LoadedTile& t, const std::string& asset) { return overlayOf(t, "skin:" + asset + "#s"); }
std::vector<Tri> pictureTrianglesOf(const LoadedTile& t, const std::string& asset) {
  std::vector<Tri> out;
  const std::string want = "skin:" + asset;
  for (const auto& o : t.overlays) {
    if (!o.second || o.second->name != want) continue;
    if (o.first.rfind(want + "#", 0) != 0) continue;
    auto tris = trianglesOf(t, o.second);
    out.insert(out.end(), tris.begin(), tris.end());
  }
  return out;
}

bool carriageway(int mat) {
  uint32_t mats = 0;
  bool terrain = false;
  patch::surfacePart("road", mats, terrain);
  return mat >= 0 && mat < 32 && ((mats >> mat) & 1u);
}

/** what the game does every picture: the pictures the patches' areas put on the ground, handed to the tiles */
void follow(Place& p) { p.tiles->setSurfaces(patch::surfacePictures(*p.set)); }

std::string brick, wood;

void road() {
  forgetDevice();
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  patch::resetImportLimits();
  brick = keepPicture("brick.png", 2);
  wood = keepPicture("textures/crate_diff.png", 4);
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const std::string WEST = tileKey(IX, IZ);
  CHECK(ed.tap(above(200, 300.5), DOWN) && ed.selected && ed.selected->kind == "edge", "the road");
  if (!ed.selected) return;
  CHECK(surfaceParts(ed, *ed.selected) == (std::vector<std::string>{"road", "verge", "all"}), "a road without pavements: carriageway, verges, everything");
  // the road with a pavement on its left: made anew by the map's mesher (the tile's overlay "ground")
  CHECK(ed.set("sl", Json(2.0)), "a pavement");
  plat::native::wait(ed.settled());
  const Thing street = *ed.selected;
  CHECK(surfaceParts(ed, street) == (std::vector<std::string>{"road", "walk", "kerb", "verge", "all"}), "with a pavement: its parts");
  follow(p);
  const std::vector<Tri> stock = trianglesOf(p.west(), overlayOf(p.west(), "ground"));
  CHECK(stock.size() > 20 && p.tiles->surfaced(WEST) == 0 && !pictureOf(p.west(), brick), "the ground made anew, no picture on it yet (%zu triangles)", stock.size());
  std::vector<double> along;
  const std::vector<double> ring = surfaceOutline(ed, street, "road", &along);
  CHECK(outlineOk(ring) && along.size() >= 4, "the road's footprint as an outline (%zu corners)", ring.size() / 2);
  size_t lanes = 0, walk = 0;
  double lanesArea = 0;
  std::set<std::string> lanesKeys;
  for (const Tri& t : stock) {
    if (carriageway(t.mat) && pointInRing(t.mx(), t.mz(), ring)) {
      lanes++;
      lanesArea += t.area();
      lanesKeys.insert(t.key());
    }
    walk += t.mat == GM_SIDEWALK ? 1 : 0;
  }
  CHECK(lanes >= 2 && walk >= 2 && lanesArea > 800, "it has a carriageway and a pavement (%zu, %zu triangles; %.0f m²)", lanes, walk, lanesArea);

  // --- the carriageway gets the brick ---
  CHECK(setSurface(ed, street, "road", brick), "a picture on the carriageway");
  CHECK(ed.selected && ed.selected->kind == "edge", "the road stays selected");
  follow(p);
  const std::optional<SurfaceNow> now = surfaceNow(ed, street, "road");
  CHECK(now && now->asset == brick && !now->area.empty() && !surfaceNow(ed, street, "walk"), "it is known to lie there");
  {
    const std::vector<Tri> ground = trianglesOf(p.west(), overlayOf(p.west(), "ground"));
    const std::shared_ptr<Mesh> mesh = pictureOf(p.west(), brick);
    const std::vector<Tri> picture = trianglesOf(p.west(), mesh);
    CHECK(mesh && mesh->name == "skin:" + brick && mesh->material && mesh->material->map && mesh->material->name == "skin:" + brick, "a mesh of the picture, with the picture's material");
    CHECK(picture.size() == lanes && p.tiles->surfaced(WEST) == lanes, "every triangle of the carriageway is drawn with the picture (%zu of %zu)", picture.size(), lanes);
    CHECK(ground.size() == stock.size() - lanes, "and no longer with the stock asphalt (%zu left of %zu)", ground.size(), stock.size());
    size_t left = 0, same = 0, strayed = 0, paved = 0;
    for (const Tri& t : ground) {
      left += carriageway(t.mat) && pointInRing(t.mx(), t.mz(), ring) ? 1 : 0;
      paved += t.mat == GM_SIDEWALK ? 1 : 0;
    }
    double area = 0, vmin = 1e9, vmax = -1e9, umin = 1e9, umax = -1e9;
    for (const Tri& t : picture) {
      same += lanesKeys.count(t.key());
      strayed += pointInRing(t.mx(), t.mz(), ring) ? 0 : 1;
      area += t.area();
      for (int k = 0; k < 3; k++) {
        vmin = std::min(vmin, t.v[k]);
        vmax = std::max(vmax, t.v[k]);
        umin = std::min(umin, t.u[k]);
        umax = std::max(umax, t.u[k]);
      }
    }
    CHECK(left == 0, "nothing of the stock surface is left in the footprint (%zu)", left);
    CHECK(same == lanes && strayed == 0 && std::abs(area - lanesArea) < 0.5, "the very same triangles, none beyond the road (%zu the same, %zu strayed, %.1f of %.1f m²)", same, strayed, area, lanesArea);
    CHECK(paved == walk, "the pavement is untouched (%zu of %zu)", paved, walk);
    // u, v in pictures of 2 m: v along the road's length between its ends, u across its 6 m
    const Edge* e = p.map->world.edges[0];
    const double len = e->len - e->cutA - e->cutB;
    CHECK(std::abs((vmax - vmin) - len / 2) < len / 2 * 0.06 + 0.3, "v runs along the road: %.1f pictures on %.1f m", vmax - vmin, len);
    CHECK(umax - umin > 2.5 && umax - umin < 4.5, "u across it: %.2f pictures on its width", umax - umin);
  }
  // the areas' list has it, as an area made for the road
  bool listed = false;
  for (const patch::AreaRule& a : ed.areas()) listed = listed || (a.rule.at("tex").at("of").asStr() == "edge:0:road" && a.rule.at("tex").at("on").asStr() == "road" && a.rule.at("tex").at("a").asStr() == brick);
  CHECK(listed, "an area with the rule `tex`, made for this road");
  CHECK(sessionAssets(ed) == std::vector<std::string>{brick}, "the work in progress uses the picture");
  CHECK(!setSurface(ed, street, "road", brick), "the same again is no step");
  CHECK(!setSurface(ed, street, "road", "a-000000000000000000000000") && !setSurface(ed, street, "roof", brick), "what is no picture, or no part of a road, is refused");

  // --- larger pictures, turned; another picture; the pavement too ---
  const auto vSpan = [&](const std::string& asset) {
    double lo = 1e9, hi = -1e9;
    for (const Tri& t : trianglesOf(p.west(), pictureOf(p.west(), asset)))
      for (int k = 0; k < 3; k++) {
        lo = std::min(lo, t.v[k]);
        hi = std::max(hi, t.v[k]);
      }
    return hi - lo;
  };
  const double v2 = vSpan(brick);
  CHECK(setSurface(ed, street, "road", brick, 4), "pictures of 4 m");
  follow(p);
  CHECK(std::abs(vSpan(brick) - v2 / 2) < v2 * 0.03 + 0.2 && surfaceNow(ed, street, "road")->m == 4, "half as many along the road (%.1f, %.1f)", vSpan(brick), v2);
  CHECK(setSurface(ed, street, "road", brick, 4, 90), "turned by 90°");
  follow(p);
  CHECK(vSpan(brick) < 4 && surfaceNow(ed, street, "road")->r == 90, "the pictures run across now (%.2f)", vSpan(brick));
  CHECK(setSurface(ed, street, "road", wood), "another picture");
  follow(p);
  CHECK(!pictureOf(p.west(), brick) && trianglesOf(p.west(), pictureOf(p.west(), wood)).size() == lanes && std::abs(vSpan(wood) - v2 / 2) < v2 * 0.03 + 0.2, "the wood lies there, in pictures of its own 4 m (%.1f)", vSpan(wood));
  const std::vector<double> walkRing = surfaceOutline(ed, street, "walk");
  size_t walkIn = 0;
  for (const Tri& t : stock) walkIn += t.mat == GM_SIDEWALK && pointInRing(t.mx(), t.mz(), walkRing) ? 1 : 0;
  CHECK(walkIn >= 2, "the pavement along the road (%zu of %zu triangles of paving)", walkIn, walk);
  CHECK(setSurface(ed, street, "walk", brick), "and the pavement its own");
  follow(p);
  CHECK(trianglesOf(p.west(), pictureOf(p.west(), brick)).size() == walkIn && p.tiles->surfaced(WEST) == lanes + walkIn, "the pavement's triangles drawn with the brick (%zu of %zu)", trianglesOf(p.west(), pictureOf(p.west(), brick)).size(), walkIn);
  size_t paved = 0;
  for (const Tri& t : trianglesOf(p.west(), overlayOf(p.west(), "ground"))) paved += t.mat == GM_SIDEWALK && pointInRing(t.mx(), t.mz(), walkRing) ? 1 : 0;
  CHECK(paved == 0, "none of them with the stock paving (%zu)", paved);

  // --- the road changed afterwards: the pictures lie on the new ground without anybody asking ---
  ed.select(street);
  CHECK(ed.tap(above(200, 300.5), DOWN) && ed.set("sl", Json(3.0)), "a wider pavement");
  plat::native::wait(ed.settled());
  CHECK(p.tiles->surfaced(WEST) > lanes && pictureOf(p.west(), wood) && pictureOf(p.west(), brick), "the ground made anew carries them at once (%zu)", p.tiles->surfaced(WEST));
  size_t stockLeft = 0;
  for (const Tri& t : trianglesOf(p.west(), overlayOf(p.west(), "ground"))) stockLeft += carriageway(t.mat) && pointInRing(t.mx(), t.mz(), ring) ? 1 : 0;
  CHECK(stockLeft == 0, "no stock asphalt came back with it (%zu)", stockLeft);
  // the tile's lists made anew (a sign put up): the pictures stay
  CHECK(p.tiles->retile(WEST) && pictureOf(p.west(), wood) && p.tiles->surfaced(WEST) > lanes, "the tile made anew keeps them");

  // --- undo, and away with it ---
  CHECK(ed.undo(), "the wider pavement undone");
  plat::native::wait(ed.settled());
  CHECK(ed.undo(), "the pavement's picture undone");
  follow(p);
  CHECK(!pictureOf(p.west(), brick) && pictureOf(p.west(), wood), "undone: the pavement stock again, the carriageway still wood");
  const Thing again = *ed.selected;
  CHECK(setSurface(ed, again.kind == "edge" ? again : street, "road", ""), "the carriageway's picture taken away");
  follow(p);
  const std::vector<Tri> back = trianglesOf(p.west(), overlayOf(p.west(), "ground"));
  CHECK(!pictureOf(p.west(), wood) && p.tiles->surfaced(WEST) == 0 && back.size() == stock.size(), "the ground whole again (%zu of %zu)", back.size(), stock.size());
  bool any = false;
  for (const patch::AreaRule& a : ed.areas()) any = any || a.rule.at("tex").isObject();
  CHECK(!any, "and no area left of it");
}

void ground() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const std::string WEST = tileKey(IX, IZ), EAST = tileKey(IX + 1, IZ);
  // a square of 20 m on the bare ground
  CHECK(addSurface(ed, surfaceSquare(180, 150, 20), "ground", brick, 2), "a picture on the bare ground");
  CHECK(ed.selected && ed.selected->kind == "area", "an area like any other, selected");
  follow(p);
  {
    const std::vector<Tri> picture = trianglesOf(p.west(), pictureOf(p.west(), brick));
    double area = 0, lo = 1e9, hi = -1e9, umin = 1e9, umax = -1e9;
    bool inside = true;
    for (const Tri& t : picture) {
      area += t.area();
      inside = inside && t.mx() > 170 && t.mx() < 190 && t.mz() > 140 && t.mz() < 160;
      for (int k = 0; k < 3; k++) {
        lo = std::min(lo, t.y[k]);
        hi = std::max(hi, t.y[k]);
        umin = std::min(umin, t.u[k]);
        umax = std::max(umax, t.u[k]);
      }
    }
    CHECK(!picture.empty() && std::abs(area - 400) < 1 && inside, "the square's 400 m², nothing beyond it (%.1f m², %zu triangles)", area, picture.size());
    CHECK(lo > 50.02 && hi < 50.07, "laid on the ground: a few centimetres over its 50 m (%.2f … %.2f)", lo, hi);
    CHECK(std::abs((umax - umin) - 10) < 0.05, "ten pictures of 2 m across it (%.2f)", umax - umin);
    CHECK(p.tiles->surfaced(WEST) == picture.size() && !pictureOf(p.east(), brick), "in the tile it lies in only");
  }
  // its own inspector: the area's parts; taken away – the area that was only the picture goes
  const Thing area = *ed.selected;
  CHECK(surfaceParts(ed, area) == (std::vector<std::string>{"ground", "all", "both"}) && surfaceNow(ed, area, "ground") && surfaceNow(ed, area, "ground")->m == 2 && !surfaceNow(ed, area, "all"), "an area's parts");
  CHECK(setSurface(ed, area, "ground", wood), "another picture on it");
  follow(p);
  CHECK(!pictureOf(p.west(), brick) && pictureOf(p.west(), wood), "drawn with the other");
  CHECK(ed.selected && setSurface(ed, *ed.selected, "ground", ""), "taken away");
  follow(p);
  CHECK(!pictureOf(p.west(), wood) && ed.areas().empty() && p.tiles->surfaced(WEST) == 0, "the area that was only the picture is gone");
  // across the rim of two tiles (x = 500): each tile its part, together the whole – no gap, nothing twice
  CHECK(addSurface(ed, surfaceSquare(500, 100, 30), "ground", brick, 3), "a square over the tiles' rim");
  follow(p);
  double west = 0, east = 0;
  for (const Tri& t : trianglesOf(p.west(), pictureOf(p.west(), brick))) west += t.area();
  for (const Tri& t : trianglesOf(p.east(), pictureOf(p.east(), brick))) east += t.area();
  CHECK(std::abs(west - 450) < 1 && std::abs(east - 450) < 1, "half in each: %.1f and %.1f m²", west, east);
  // a rule that names a part this game does not know draws nothing, and is no fault
  CHECK(ed.selected && ed.setAreaRule("tex", patch::texRecord(brick, 3, 0, "ceiling")), "a part of a later version");
  follow(p);
  CHECK(!pictureOf(p.west(), brick) && p.tiles->surfaces().empty(), "draws nothing here");
}

void model() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  Imported im = importModel("crate.glb", read("tests/fixtures/assets/crate.glb"), false);
  im.meta.licence.spdx = "CC0-1.0";
  im.meta.licence.own = true;
  const std::optional<patch::AssetMeta> crate = patch::Assets::get().keep(im.meta, im.bytes, false);
  CHECK(crate && placeModel(ed, crate->id, 230, 120), "a crate put down");
  if (!crate || !ed.selected) return;
  const Thing thing = *ed.selected;
  CHECK(surfaceParts(ed, thing) == (std::vector<std::string>{"m:*", "m:wood"}), "its model's materials are its parts");
  const auto record = [&]() -> const TileObject* {
    for (const TileObject& o : p.west().header.objects)
      if (o.k == "model") return &o;
    return nullptr;
  };
  CHECK(setSurface(ed, thing, "m:wood", brick), "the brick in place of its wood");
  const TileObject* o = record();
  CHECK(o && o->tex && o->tex->at("wood").at("a").asStr() == brick, "in its record");
  if (!o || !o->tex) return;
  const auto materialOf = [](const ObjectPtr& g) -> MaterialPtr {
    for (const ObjectPtr& c : g->children)
      if (c->type == ObjectType::Mesh) return static_cast<const Mesh&>(*c).material;
    return nullptr;
  };
  const MaterialPtr plain = materialOf(AssetModels::get().instance(crate->id));
  const MaterialPtr with = materialOf(AssetModels::get().instance(crate->id, &*o->tex));
  CHECK(plain && with && plain != with && with->name == "on:" + brick && with->map && with->map != plain->map, "drawn with the picture in place of that material's own");
  CHECK(materialOf(AssetModels::get().instance(crate->id, &*o->tex)) == with, "one material for every thing that wears it");
  Json other = Json::makeObject();
  other.set("glass", o->tex->at("wood"));
  CHECK(materialOf(AssetModels::get().instance(crate->id, &other)) == plain, "a material it does not have: its own stays");
  CHECK(ed.selected && surfaceNow(ed, *ed.selected, "m:wood") && surfaceNow(ed, *ed.selected, "m:wood")->asset == brick && !surfaceNow(ed, *ed.selected, "m:*"), "known to lie there");
  const Thing now = *ed.selected;
  CHECK(setSurface(ed, now, "m:*", wood), "and another on all of them");
  o = record();
  CHECK(o && o->tex && o->tex->at("*").at("a").asStr() == wood && o->tex->at("wood").at("a").asStr() == brick, "both in its record");
  CHECK(o && o->tex && materialOf(AssetModels::get().instance(crate->id, &*o->tex)) == with, "the material named wins over \"all of them\"");
  CHECK(ed.undo() && ed.undo(), "undone");
  o = record();
  CHECK(o && !o->tex, "its own materials again");
}

void screen() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  std::string opened, said;
  AssetsHost ah;
  ah.editor = &ed;
  ah.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  ah.openPanel = [&opened](const std::string& name) { opened = "panel:" + name; };
  ah.phone = [] { return false; };
  std::shared_ptr<SurfaceUi> surface;
  ah.putPicture = [&surface](const std::string& asset) { surface->put(asset); };
  AssetsUi assets(std::move(ah));
  SurfaceHost sh;
  sh.editor = &ed;
  sh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  sh.say = [&said](const std::string& words) { said = words; };
  sh.assets = &assets;
  surface = std::make_shared<SurfaceUi>(std::move(sh));
  CHECK(ed.tap(above(200, 300.5), DOWN) && ed.set("sl", Json(2.0)), "the road with a pavement");
  plat::native::wait(ed.settled());
  follow(p);
  // --- the inspector's box ---
  {
    El into = dom::el("div");
    surface->extra(into, *ed.selected);
    const std::string words = into.textContent();
    CHECK(words.find("Surface") != std::string::npos && words.find("Carriageway") != std::string::npos && words.find("Pavements and paths") != std::string::npos && words.find("Kerbs") != std::string::npos && words.find("Verges") != std::string::npos && words.find("Choose a picture") != std::string::npos,
          "the Surface box of a road: %s", words.c_str());
    CHECK(press(into, "act", "surf-pick", "road") && assets.mode == "pick" && opened == "panel:assets", "\"Choose a picture\" opens the library to choose from");
  }
  {
    El into = dom::el("div");
    assets.panel(into);
    CHECK(into.textContent().find("Choose the picture") != std::string::npos, "the library says what it is choosing for");
    bool took = false;
    for (const El& card : into.querySelectorAll(".ed-asset-card"))
      if (card.dataset("asset") == brick && !took) took = press(card, "act", "pickThis");
    CHECK(took && assets.mode.empty() && opened == "panel:", "\"Use here\" on the brick");
  }
  follow(p);
  CHECK(pictureOf(p.west(), brick) && said.find("Carriageway") != std::string::npos && ed.selected && ed.selected->kind == "edge", "it lies on the carriageway; said: %s", said.c_str());
  {
    El into = dom::el("div");
    surface->extra(into, *ed.selected);
    CHECK(into.textContent().find("brick") != std::string::npos && into.textContent().find("2 m · 0°") != std::string::npos, "the box names the picture and its size: %s", into.textContent().c_str());
    CHECK(press(into, "act", "surf-more", "road") && std::abs(surfaceNow(ed, *ed.selected, "road")->m - 2.5) < 1e-9, "+: larger pictures");
  }
  {
    El into = dom::el("div");
    surface->extra(into, *ed.selected);
    CHECK(press(into, "act", "surf-turn", "road") && surfaceNow(ed, *ed.selected, "road")->r == 45, "turned");
  }
  {
    El into = dom::el("div");
    surface->extra(into, *ed.selected);
    CHECK(press(into, "act", "surf-off", "road") && !surfaceNow(ed, *ed.selected, "road"), "removed");
  }
  follow(p);
  CHECK(!pictureOf(p.west(), brick), "and no longer drawn");
  // --- the tool: a card's "Put on a surface" ---
  {
    assets.tab = "mine";
    El into = dom::el("div");
    assets.panel(into);
    bool put = false;
    for (const El& card : into.querySelectorAll(".ed-asset-card"))
      if (card.dataset("asset") == wood && !put) put = press(card, "act", "surface");
    CHECK(put && surface->tool == "put" && surface->asset == wood, "armed with the wood");
  }
  {
    // (the road is selected: the bar offers its parts)
    El into = dom::el("div");
    surface->toolBar(into);
    CHECK(into.textContent().find("tap a road") != std::string::npos && press(into, "act", "surf-on", "walk") && surface->tool.empty(), "the bar: onto the selection's pavement");
  }
  follow(p);
  CHECK(pictureOf(p.west(), wood) && surfaceNow(ed, *ed.selected, "walk"), "the pavement wears the wood");
  // a tap on the road: its carriageway
  surface->put(brick);
  ed.select(std::nullopt);
  CHECK(surface->tapped(200, 50, 300.5) && surface->tool.empty(), "a tap on the road");
  follow(p);
  CHECK(pictureOf(p.west(), brick) && ed.selected && ed.selected->kind == "edge" && surfaceNow(ed, *ed.selected, "road"), "its carriageway wears the brick");
  // a tap on the bare ground: a square of it
  surface->put(brick);
  surface->square = 8;
  const size_t before = pictureTrianglesOf(p.west(), brick).size();
  CHECK(surface->tapped(150, 50, 120), "a tap on the bare ground");
  follow(p);
  double added = 0;
  const std::vector<Tri> all = pictureTrianglesOf(p.west(), brick);
  for (const Tri& t : all) added += t.mz() < 200 ? t.area() : 0;
  CHECK(all.size() > before && std::abs(added - 64) < 0.5 && ed.selected && ed.selected->kind == "area", "a square of 8 m of it (%.1f m²), an area that is selected", added);
  // a model is no picture: the tool does not take it
  surface->put("a-000000000000000000000000");
  CHECK(surface->tool.empty(), "what is no picture does not arm the tool");
}

/** the made-up map as files of a folder (as tests/bake_test.cpp has it) */
std::shared_ptr<MemoryFiles> folder() {
  built = true;
  std::shared_ptr<MemoryFiles> files = mapFiles();
  MapIndexJson index;
  jsonParse(files->files["map.json"], index);
  index.tiles = GridSet::of({{IX, IZ}, {IX + 1, IZ}}).toJSON();
  files->files["map.json"] = jsonText(index);
  for (const bool west : {true, false}) {
    const Bytes b = tileBytes(west);
    files->files[tilePath(tileKey(west ? IX : IX + 1, IZ))] = std::string(b.begin(), b.end());
  }
  return files;
}

void baked() {
  const std::string WEST = tileKey(IX, IZ);
  std::shared_ptr<MemoryFiles> files = folder();
  // a patch as the editor writes it: the road with a pavement, the brick on its carriageway, the wood on a piece of ground
  auto doc = std::make_shared<patch::PatchDoc>();
  {
    forgetDevice();
    patch::PatchStore store;
    Place p;
    Editor ed(p.host(&store));
    CHECK(ed.tap(above(200, 300.5), DOWN) && ed.set("sl", Json(2.0)), "the road with a pavement");
    plat::native::wait(ed.settled());
    const Thing street = *ed.selected;
    CHECK(setSurface(ed, street, "road", brick) && addSurface(ed, surfaceSquare(150, 150, 20), "ground", wood, 4), "the pictures");
    const std::optional<Finished> f = ed.finish("pictures", false);
    CHECK(f && f->doc, "Done");
    if (!f || !f->doc) return;
    *doc = *f->doc;
  }
  patch::describe(*doc);
  patch::bundleAssets(*doc);
  CHECK(doc->sections.size() == 2 && doc->assets.isArray() && doc->assets.array.size() == 2, "the patch carries both pictures (%zu)", doc->sections.size());
  // --- a game that never opened the editor: the patch applied, the pictures drawn ---
  {
    auto set = std::make_shared<patch::PatchSet>();
    set->add(doc, true);
    Place p(set);
    CHECK(set->count(patch::OpState::Unsupported) == 0 && set->count(patch::OpState::Orphaned) == 0, "the applier knows the rule: %s", set->reportText().c_str());
    follow(p);
    CHECK(pictureOf(p.west(), wood) && trianglesOf(p.west(), pictureOf(p.west(), wood)).size() > 0, "the wood on the ground without the editor");
  }
  // --- the bake ---
  patch::Assets::get().clear();
  BakeOptions o;
  o.n = 1;
  const BakeResult r = plat::native::wait(bake(files, {doc}, o));
  CHECK(r.ok, "baked (%s)", r.error.c_str());
  if (!r.ok) return;
  bool left = false;
  for (const BakeOp& op : r.left) left = left || op.why.find("area") != std::string::npos;
  CHECK(!left && r.rest.empty() && std::find(r.tilesWritten.begin(), r.tilesWritten.end(), WEST) != r.tilesWritten.end(), "the pictures are in the part, nothing of them left as an overlay (%zu left)", r.left.size());
  const std::string diff = plat::native::wait(proveBake(files, {doc}, r));
  CHECK(diff.empty(), "proven against the overlay:\n%s", diff.c_str());
  // (a game that opens the map with the part: the part's assets made known – patch::attach)
  {
    auto set = std::make_shared<patch::PatchSet>();
    auto loader = plat::native::wait(MapLoader::open(filesWithPart(files, r)));
    plat::native::wait(patch::attach(loader, set));
  }
  std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(filesWithPart(files, r), {}));
  plat::native::wait(w->loadAround(200, 300, 500));
  LoadedTile* t = plat::native::wait(w->loadTile(WEST));
  CHECK(t && t->header.skins && t->header.skins->size() == 2, "the baked tile names both pictures (%zu)", t && t->header.skins ? t->header.skins->size() : 0);
  if (!t) return;
  size_t withBrick = 0, withWood = 0, stock = 0;
  for (const ObjectPtr& c : t->group->children) {
    const auto m = std::dynamic_pointer_cast<Mesh>(c);
    if (!m) continue;
    if (c->name == "skin:" + brick) withBrick += trianglesOf(*t, m).size();
    if (c->name == "skin:" + wood) withWood += trianglesOf(*t, m).size();
    if (c->name == "ground")
      for (const Tri& tri : trianglesOf(*t, m)) stock += carriageway(tri.mat) && std::abs(tri.mz() - 300) < 2.9 && tri.mx() > 110 && tri.mx() < 290 ? 1 : 0;
  }
  CHECK(withBrick >= 2 && withWood >= 2, "drawn from the part alone: the brick on the road, the wood on the ground (%zu, %zu triangles)", withBrick, withWood);
  CHECK(stock == 0, "and no stock asphalt under the brick (%zu)", stock);
  CHECK(patch::Assets::get().meta(brick) && patch::Assets::get().bytes(brick), "the part brought the picture's bytes");
}

}  // namespace

int main() {
  plat::native::wait(loadTexts("en"));
  road();
  ground();
  model();
  screen();
  baked();
  if (failures) {
    std::printf("editor_surface_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_surface_test: ok");
  return 0;
}
