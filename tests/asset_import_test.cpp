// SPDX-License-Identifier: AGPL-3.0-only
// LINK: patch render engine world core platform geo
/**
 * Imported assets of the world editor (slice B4 – docs/EDITOR.md 3.1, 3.4, 4.11, 5.4), below the editor:
 *
 *  - SHA-256 against the standard's examples; an asset's id is its hash's;
 *  - the glTF reader on the fixtures of tests/fixtures/assets (own work, CC0-1.0 – make_fixtures.py): a crate as
 *    `.glb` and as `.gltf` with its `.bin` and pictures – the same triangles, the node transforms applied, the
 *    material and its pictures; a `.gltf` made one `.glb`; what is refused and why;
 *  - the engine's meshes of a model, its pictures decoded;
 *  - the store for large files (natively: memory, a folder);
 *  - the device's library: kept, limits, read again at the next start;
 *  - licences: what may go into a patch that leaves the device;
 *  - a patch with assets: listed by what its operations use (once each, by hash), their bytes in the container,
 *    read again by another game – known there, the bytes checked; one not free named but not carried;
 *  - the box a thing drawn with a model stands in.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "core/sha256.h"
#include "engine/gltf.h"
#include "patch/apply.h"
#include "patch/assets.h"
#include "patch/format.h"
#include "patch/store.h"
#include "platform/native/native.h"
#include "render/assetmodels.h"

using namespace fs;
using namespace fs::patch;

namespace {

Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  assert(f && "a fixture of tests/fixtures/assets");
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

bool near(double a, double b, double eps = 1e-4) { return std::abs(a - b) < eps; }

void checkCrate(const gltf::Model& m) {
  // two boxes of 12 triangles: the crate, and its lid – moved up 1 m, turned 90° round y, half as high
  assert(m.prims.size() == 2);
  assert(m.triangles == 24 && m.vertices == 48);
  assert(near(m.box[0], -0.5) && near(m.box[1], 0) && near(m.box[2], -0.5));
  assert(near(m.box[3], 0.5) && near(m.box[4], 1.5) && near(m.box[5], 0.5));
  // (the lid: its corners between 1 and 1.5 m up; its normals of unit length, turned with it)
  const gltf::Primitive& lid = m.prims[1];
  for (size_t i = 0; i < lid.pos.size(); i += 3) assert(lid.pos[i + 1] > 0.99 && lid.pos[i + 1] < 1.51);
  for (size_t i = 0; i < lid.normal.size(); i += 3) assert(near(std::hypot(lid.normal[i], lid.normal[i + 1], lid.normal[i + 2]), 1, 1e-3));
  // the face of +x of the crate is the face of -z of the lid once turned by 90° round y
  assert(near(m.prims[0].normal[0], 1) && near(lid.normal[2], -1, 1e-3));
  assert(m.prims[0].uv.size() == 48 && m.prims[0].index.size() == 36);
  assert(m.materials.size() == 1);
  const gltf::Material& w = m.materials[0];
  assert(w.name == "wood" && near(w.base[1], 0.9) && w.baseTex == 0 && w.normalTex == 1 && w.roughTex == -1);
  assert(near(w.metallic, 0) && near(w.roughness, 0.8) && w.alphaMode == "OPAQUE" && !w.doubleSided);
  assert(m.images.size() == 2 && m.images[0].mime == "image/png" && !m.images[0].bytes.empty());
  assert(m.generator == "DriveSim test fixture");
}

}  // namespace

int main() {
  // --- SHA-256 (FIPS 180-4's examples) ---
  {
    const std::string abc = "abc";
    assert(sha256Hex(reinterpret_cast<const uint8_t*>(abc.data()), abc.size()) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(sha256Hex(nullptr, 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    assert(sha256Hex(reinterpret_cast<const uint8_t*>(two.data()), two.size()) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    Bytes million(1000000, 'a');
    assert(sha256Hex(million.data(), million.size()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    assert(assetId(Bytes{'a', 'b', 'c'}) == "a-ba7816bf8f01cfea414140de");
  }

  // --- the glTF reader ---
  const Bytes glb = read("tests/fixtures/assets/crate.glb");
  const std::string gltfText = [] {
    const Bytes b = read("tests/fixtures/assets/crate.gltf");
    return std::string(b.begin(), b.end());
  }();
  const Bytes bin = read("tests/fixtures/assets/crate.bin"), diff = read("tests/fixtures/assets/textures/crate_diff.png"), nor = read("tests/fixtures/assets/textures/crate_nor.png");
  const auto files = [&](const std::string& uri) -> const Bytes* {
    if (uri == "crate.bin") return &bin;
    if (uri == "textures/crate_diff.png") return &diff;
    if (uri == "textures/crate_nor.png") return &nor;
    return nullptr;
  };
  {
    assert(gltf::isGlb(glb) && !gltf::isGlb(bin));
    gltf::Model m;
    std::string why;
    assert(gltf::parseGlb(glb, m, &why));
    checkCrate(m);
    gltf::Model g;
    assert(gltf::parseGltf(gltfText, files, g, &why));
    checkCrate(g);
    assert(g.images[0].bytes == diff && g.images[0].name == "textures/crate_diff.png");
    // the .gltf and its files made one .glb: the same model
    const Bytes packed = gltf::packGlb(gltfText, files, &why);
    assert(gltf::isGlb(packed));
    gltf::Model p;
    assert(gltf::parseGlb(packed, p, &why));
    checkCrate(p);
    assert(p.images[0].bytes == diff && p.images[1].bytes == nor);
    // … without the pictures a phone does not draw: the normal map left out, its texture names nothing
    const Bytes slim = gltf::packGlb(gltfText, files, &why, [](const std::string& uri) { return uri.find("_nor") == std::string::npos; });
    gltf::Model s;
    assert(gltf::parseGlb(slim, s, &why));
    assert(s.triangles == 24 && s.materials[0].baseTex == 0 && s.materials[0].normalTex == -1 && slim.size() < packed.size());
    // what is refused
    assert(!gltf::parseGltf(gltfText, [&](const std::string& uri) { return uri == "crate.bin" ? nullptr : files(uri); }, g, &why));
    assert(why.find("crate.bin") != std::string::npos);
    assert(!gltf::parseGlb(bin, m, &why));
    std::string draco = gltfText;
    draco.replace(draco.find("\"asset\""), 7, "\"extensionsRequired\": [\"KHR_draco_mesh_compression\"], \"asset\"");
    assert(!gltf::parseGltf(draco, files, g, &why) && why.find("draco") != std::string::npos);
    Bytes cut(glb.begin(), glb.begin() + 200);
    assert(!gltf::parseGlb(cut, m, &why));
    // an index past the vertices
    std::string bad = gltfText;
    bad.replace(bad.find("\"count\": 36"), 11, "\"count\": 37");
    assert(!gltf::parseGltf(bad, files, g, &why));
    // a buffer as a data: address
    std::string inlined = gltfText;
    std::string b64 = "data:application/octet-stream;base64,";
    {
      static const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      for (size_t i = 0; i < bin.size(); i += 3) {
        const uint32_t v = (uint32_t(bin[i]) << 16) | (i + 1 < bin.size() ? uint32_t(bin[i + 1]) << 8 : 0) | (i + 2 < bin.size() ? bin[i + 2] : 0);
        b64 += A[(v >> 18) & 63];
        b64 += A[(v >> 12) & 63];
        b64 += i + 1 < bin.size() ? A[(v >> 6) & 63] : '=';
        b64 += i + 2 < bin.size() ? A[v & 63] : '=';
      }
    }
    inlined.replace(inlined.find("\"crate.bin\""), 11, "\"" + b64 + "\"");
    assert(gltf::parseGltf(inlined, [&](const std::string& uri) { return uri == "crate.bin" ? nullptr : files(uri); }, g, &why));
    checkCrate(g);
    assert(gltf::imageMime(diff) == "image/png" && gltf::imageMime(bin).empty());
  }

  // --- the engine's meshes of a model, its pictures decoded ---
  {
    gltf::Model m;
    assert(gltf::parseGlb(glb, m));
    ObjectPtr o = gltf::buildObject(m);
    assert(o->children.size() == 2);
    const Mesh& mesh = static_cast<const Mesh&>(*o->children[0]);
    assert(mesh.geometry->position()->count() == 24 && mesh.geometry->uv() && mesh.geometry->normal());
    assert(mesh.material->map);
    plat::native::wait(plat::sleep(1));
    assert(mesh.material->map->image != 0 && mesh.material->map->width == 2);
    // (both meshes share the one material and its picture)
    assert(static_cast<const Mesh&>(*o->children[1]).material == mesh.material);
  }

  // --- the store for large files ---
  {
    plat::Blobs& b = plat::blobs();
    assert(plat::native::wait(b.put("ed/assets/x", Bytes{1, 2, 3})));
    assert(plat::native::wait(b.put("ed/other", Bytes{4})));
    assert(*plat::native::wait(b.get("ed/assets/x")) == (Bytes{1, 2, 3}));
    assert(!plat::native::wait(b.get("nothing")));
    assert(plat::native::wait(b.keys("ed/assets/")) == std::vector<std::string>{"ed/assets/x"});
    assert(plat::native::wait(b.remove("ed/assets/x")) && !plat::native::wait(b.get("ed/assets/x")));
    // … in a folder (the SDL app's)
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "fs-asset-blobs-test";
    std::filesystem::remove_all(dir);
    plat::native::keepBlobs(dir.string());
    assert(plat::native::wait(b.put("ed/assets/a b", Bytes{9, 8})));
    assert(plat::native::wait(b.keys("ed/")) == std::vector<std::string>{"ed/assets/a b"});
    assert(*plat::native::wait(b.get("ed/assets/a b")) == (Bytes{9, 8}));
    plat::native::keepBlobs("");
    std::filesystem::remove_all(dir);
  }

  // --- licences ---
  {
    Licence l;
    assert(licenceProblem(l) == "ed.asset.why.licence");
    l.spdx = "CC0-1.0";
    assert(licenceProblem(l) == "ed.asset.why.source");
    l.source = "https://polyhaven.com/a/wooden_crate_01";
    assert(licenceProblem(l).empty());
    l.spdx = "CC-BY-4.0";
    assert(licenceProblem(l) == "ed.asset.why.author");
    l.author = "Someone";
    assert(licenceProblem(l).empty());
    l.spdx = "LicenseRef-not-free";
    assert(licenceProblem(l) == "ed.asset.why.notfree");
    Licence own;
    own.spdx = "CC0-1.0";
    own.own = true;
    assert(licenceProblem(own).empty());
    const Licence back = licenceFrom(licenceJson(l));
    assert(back.spdx == l.spdx && back.author == l.author && back.source == l.source && !back.own);
  }

  // --- the device's library ---
  Assets& lib = Assets::get();
  std::string crateId, brickId, privateId;
  {
    AssetMeta crate;
    crate.kind = "model";
    crate.name = "crate";
    crate.mime = "model/gltf-binary";
    crate.triangles = 24;
    crate.box = {-0.5, 0, -0.5, 0.5, 1.5, 0.5};
    crate.licence.spdx = "CC0-1.0";
    crate.licence.own = true;
    crate.licence.author = "tests";
    std::string why;
    std::optional<AssetMeta> kept = lib.keep(crate, glb, true, &why);
    assert(kept && kept->id == assetId(glb) && kept->bytes == glb.size() && kept->sha256.size() == 64);
    crateId = kept->id;
    // the same file again: the same asset, once
    assert(lib.keep(crate, glb, true)->id == crateId && lib.mine().size() == 1);
    // too large for a phone, too many triangles
    AssetMeta big = crate;
    assert(!lib.keep(big, Bytes(MODEL_BYTES_PHONE + 1, 0), true, &why) && why == "ed.asset.why.big");
    big.triangles = MODEL_TRIANGLES_PHONE + 1;
    assert(!lib.keep(big, glb, true, &why) && why == "ed.asset.why.triangles");
    assert(lib.keep(big, glb, false));  // (a desktop takes it)
    AssetMeta brick;
    brick.kind = "texture";
    brick.name = "brick";
    brick.mime = "image/png";
    brick.w = brick.h = 4;
    brick.tile = 2;
    brick.licence.spdx = "CC-BY-4.0";
    brick.licence.author = "A. Mason";
    brick.licence.source = "https://example.org/brick";
    const Bytes brickBytes = read("tests/fixtures/assets/brick.png");
    brickId = lib.keep(brick, brickBytes, true)->id;
    AssetMeta closed = brick;
    closed.name = "a picture of a shop";
    closed.licence.spdx = "LicenseRef-not-free";
    closed.licence.source = "https://example.org/shop";
    Bytes other = brickBytes;
    other.push_back(0);
    privateId = lib.keep(closed, other, true)->id;
    assert(lib.mine().size() == 3);
    // the device has them: the list in localStorage, the bytes in the store
    assert(plat::localStorage().getItem(ASSETS_KEY)->find(crateId) != std::string::npos);
    plat::native::wait(plat::sleep(1));
    assert(*plat::native::wait(plat::blobs().get(assetBlobKey(lib.meta(crateId)->sha256))) == glb);
    // the next start: read again
    lib.clear();
    assert(!lib.meta(crateId));
    plat::native::wait(lib.loadDevice());
    assert(lib.mine().size() == 3 && lib.bytes(crateId) && *lib.bytes(crateId) == glb);
    assert(lib.meta(brickId)->licence.author == "A. Mason" && lib.meta(brickId)->tile == 2);
    // a licence changed afterwards
    assert(lib.change(brickId, [](AssetMeta& m) { m.name = "red brick"; }));
    assert(lib.meta(brickId)->name == "red brick" && lib.meta(brickId)->id == brickId);
  }

  // --- a patch with assets ---
  {
    PatchDoc d;
    d.id = newPatchId();
    d.title = "crates";
    d.created = patchTime(plat::dateMs());
    const auto add = [&](const std::string& id, double x, const std::string& asset) {
      Op o;
      o.op = "add";
      o.id = id;
      o.k = "object";
      o.v = Json::makeObject();
      o.v.set("k", Json("model"));
      o.v.set("x", Json(x));
      o.v.set("z", Json(5.0));
      o.v.set("a", Json(asset));
      d.ops.push_back(o);
    };
    add("1", 1, crateId);
    add("2", 3, crateId);
    add("3", 5, privateId);
    Op wall;
    wall.op = "set";
    wall.t.k = "building";
    wall.t.tile = "0_0";
    wall.t.n = 3;
    wall.v = Json::makeObject();
    wall.v.set("wt", Json(brickId));
    d.ops.push_back(wall);
    describe(d);
    // listed once each, in the order used; the one not free by its address only
    assert(assetsNamed(d) == (std::vector<std::string>{crateId, privateId, brickId}));
    assert(d.assets.isArray() && d.assets.array.size() == 3);
    assert(d.assets.array[0].at("in").asStr() == "asset:" + crateId);
    assert(d.assets.array[1].at("in").asStr() == "url:https://example.org/shop");
    assert(d.assets.array[2].at("licence").at("author").asStr() == "A. Mason");
    assert(!d.assets.array[0].has("thumb") && !d.assets.array[0].has("from"));
    assert(std::find(d.needs.begin(), d.needs.end(), "assets") != d.needs.end());
    // the file: a container with the bytes of the two that may go
    assert(patchFileEnding(d) == ".fspatch");
    const Bytes file = patchFile(d);
    assert(assetBytes(d) == glb.size() + lib.meta(brickId)->bytes);
    assert(file.size() > assetBytes(d));
    PatchDoc back;
    std::string why;
    assert(readPatch(file, back, &why));
    assert(back.sections.size() == 2 && back.sections[0].first == "asset:" + crateId && back.sections[0].second == glb);
    // another game reads it: the assets known there, the bytes checked
    lib.clear();
    assert(takeAssets(back, false, &why) == 2 && back.sections.empty());
    assert(lib.bytes(crateId) && *lib.bytes(crateId) == glb && lib.mine().empty());
    assert(lib.meta(privateId) && !lib.bytes(privateId) && lib.meta(privateId)->in == "url:https://example.org/shop");
    // a section that is not what the list says is left out
    PatchDoc forged;
    assert(readPatch(file, forged));
    forged.sections[0].second.back() ^= 1;
    lib.clear();
    assert(takeAssets(forged, false, &why) == 1 && !lib.bytes(crateId));
    // the patch kept on the device (imported): the bytes go into the library, the patch is kept as JSON
    lib.clear();
    PatchStore store(false);
    const std::string kept = store.import(file, "", &why);
    assert(kept == d.id);
    assert(lib.mine().size() == 2 && lib.bytes(brickId));
    // (and made into a file again, it carries them as before)
    assert(readPatch(patchFile(*store.get(kept)), back));
    assert(back.sections.size() == 2);
  }

  // --- a thing drawn with a model ---
  {
    TileObject o;
    o.k = "model";
    o.x = 10;
    o.z = 20;
    o.y = 1;
    o.a = crateId;
    o.s = 2;
    o.yaw = M_PI / 2;
    assert(hasModel(o) && near(modelHeight(o), 3));
    CollShape s;
    assert(modelShape(o, s));
    assert(near(s.x, 10) && near(s.z, 20) && near(s.w, 2) && near(s.l, 2) && near(s.h, 3) && near(s.yaw, M_PI / 2) && !s.cyl);
    TileObject lamp;
    lamp.k = "lamp";
    assert(!hasModel(lamp) && !modelShape(lamp, s));
    lamp.a = "a-000000000000000000000000";
    assert(hasModel(lamp) && !modelShape(lamp, s) && near(modelHeight(lamp), 1));
    // the record as a patch writes it
    TileObject r;
    assert(jsonParse(jsonText(o), r) && r.a == o.a && r.s == 2.0);
    // the renderer: the model's meshes, or a stand-in until its bytes come
    ObjectPtr inst = AssetModels::get().instance(crateId);
    assert(inst->children.size() == 2 && inst->children[0]->name == "asset");
    ObjectPtr wait = AssetModels::get().instance(privateId);
    assert(wait->children.size() == 1 && wait->children[0]->name == "asset stand-in");
  }
  std::puts("asset_import_test: ok");
  return 0;
}
