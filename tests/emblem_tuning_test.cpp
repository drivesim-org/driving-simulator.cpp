// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render engine sim world game audio core platform geo i18n
/**
 * 3.0.0: Custom 2D/3D Vehicle Emblem Tuning (`render/emblem.h`, `sim/vehicle/tuning.h`,
 * `game/settings.h`) verification suite:
 *  - Every built-in preset (`stock`, `matte_black`, `oversized`, `drivesim`, `brand_audi`,
 *    `brand_bmw`, `brand_mercedes`, `brand_opel`, `brand_porsche`, `brand_skoda`) builds
 *    valid non-empty 3D geometry with all finite vertices/normals and bounded dimensions;
 *  - `custom_2d` builds a textured circular or aspect-matched 3D medallion for PNG & SVG
 *    inputs and gracefully falls back on empty/corrupt image bytes;
 *  - `custom_3d` parses a real minimal in-memory `.glb` buffer (10 m off-center pyramid!),
 *    auto-normalizes and centers it into `~0.068 m * scale` around origin, and rejects
 *    corrupt/truncated `.glb` bytes safely without crashing;
 *  - `EmblemRig` + `TuningKitRig` mount front/rear emblems cleanly on `PlayerCar` and
 *    leave stock vehicles untouched (zero overhead) when stock;
 *  - Settings JSON & `TuningSpec` serialization round-trips preserve all `EmblemTuning` fields.
 */
#include <zlib.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "game/settings.h"
#include "platform/native/native.h"
#include "render/car.h"
#include "render/emblem.h"
#include "render/tuningkit.h"
#include "sim/vehicle/tuning.h"

using namespace fs;

namespace {

struct MeshStats {
  size_t meshes = 0;
  size_t vertices = 0;
  size_t triangles = 0;
  size_t texturedMeshes = 0;
  bool allFinite = true;
  Vector3 bMin{1e30, 1e30, 1e30};
  Vector3 bMax{-1e30, -1e30, -1e30};
};

MeshStats inspectObject(const ObjectPtr& root) {
  MeshStats st;
  if (!root) return st;
  root->updateMatrixWorld(true);
  root->traverse([&](Object3D& obj) {
    if (obj.type != ObjectType::Mesh) return;
    auto& m = static_cast<Mesh&>(obj);
    if (!m.geometry) return;
    const AttrPtr pos = m.geometry->position();
    if (!pos || pos->count() == 0) return;
    st.meshes++;
    if (m.material && m.material->map) st.texturedMeshes++;
    const AttrPtr nrm = m.geometry->normal();
    for (size_t i = 0; i < pos->count(); i++) {
      Vector3 v(pos->getX(i), pos->getY(i), pos->getZ(i));
      v.applyMatrix4(m.matrixWorld);
      if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
        st.allFinite = false;
      } else {
        st.bMin.x = std::min(st.bMin.x, v.x);
        st.bMin.y = std::min(st.bMin.y, v.y);
        st.bMin.z = std::min(st.bMin.z, v.z);
        st.bMax.x = std::max(st.bMax.x, v.x);
        st.bMax.y = std::max(st.bMax.y, v.y);
        st.bMax.z = std::max(st.bMax.z, v.z);
      }
      if (nrm && i < nrm->count()) {
        if (!std::isfinite(nrm->getX(i)) || !std::isfinite(nrm->getY(i)) || !std::isfinite(nrm->getZ(i))) {
          st.allFinite = false;
        }
      }
    }
    st.vertices += pos->count();
    st.triangles += m.geometry->index ? (m.geometry->index->count() / 3) : (pos->count() / 3);
  });
  return st;
}

/** Build a valid minimal 2x2 RGBA PNG in memory (valid signature, IHDR, zlib IDAT, IEND). */
Bytes makeMinimalPng(uint32_t w, uint32_t h) {
  auto appendU32BE = [](Bytes& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xff));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    b.push_back(static_cast<uint8_t>(v & 0xff));
  };
  auto appendChunk = [&](Bytes& b, const char type[4], const Bytes& data) {
    appendU32BE(b, static_cast<uint32_t>(data.size()));
    const size_t start = b.size();
    b.insert(b.end(), type, type + 4);
    b.insert(b.end(), data.begin(), data.end());
    const uint32_t crc = static_cast<uint32_t>(crc32(0L, b.data() + start, static_cast<uInt>(b.size() - start)));
    appendU32BE(b, crc);
  };

  Bytes png = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
  Bytes ihdr;
  appendU32BE(ihdr, w);
  appendU32BE(ihdr, h);
  ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});  // 8-bit RGBA
  appendChunk(png, "IHDR", ihdr);

  Bytes raw;
  for (uint32_t y = 0; y < h; y++) {
    raw.push_back(0);  // filter type None
    for (uint32_t x = 0; x < w; x++) {
      raw.insert(raw.end(), {0x20, 0x88, 0xff, 0xff});
    }
  }
  uLongf zlen = compressBound(static_cast<uLong>(raw.size()));
  Bytes idat(zlen);
  assert(compress2(idat.data(), &zlen, raw.data(), static_cast<uLong>(raw.size()), 6) == Z_OK);
  idat.resize(zlen);
  appendChunk(png, "IDAT", idat);
  appendChunk(png, "IEND", {});
  return png;
}

/**
 * Build a spec-compliant minimal binary GLB 2.0 in memory containing a 3D pyramid mesh
 * located at huge off-center world coordinates: X in [100..110], Y in [40..50], Z in [-30..-20]
 * (10 m wide, >100 m away from origin) to verify `buildCustom3dEmblem()` auto-normalization!
 */
Bytes makeOffCenter10mPyramidGlb() {
  // 5 vertices of a 10m x 10m x 10m pyramid centered at (105, 45, -25)
  const float verts[15] = {
      100.0f, 40.0f, -30.0f,  // 0: base BL
      110.0f, 40.0f, -30.0f,  // 1: base BR
      110.0f, 40.0f, -20.0f,  // 2: base FR
      100.0f, 40.0f, -20.0f,  // 3: base FL
      105.0f, 50.0f, -25.0f,  // 4: apex
  };
  const uint16_t indices[18] = {
      0, 1, 4,
      1, 2, 4,
      2, 3, 4,
      3, 0, 4,
      0, 2, 1,
      0, 3, 2,
  };

  Bytes bin;
  bin.insert(bin.end(), reinterpret_cast<const uint8_t*>(verts), reinterpret_cast<const uint8_t*>(verts) + sizeof(verts));
  // 60 bytes is already 4-byte aligned
  const size_t idxOffset = bin.size();
  bin.insert(bin.end(), reinterpret_cast<const uint8_t*>(indices), reinterpret_cast<const uint8_t*>(indices) + sizeof(indices));
  while (bin.size() % 4 != 0) bin.push_back(0);

  char jsonBuf[1024];
  std::snprintf(
      jsonBuf, sizeof jsonBuf,
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"name":"GiantPyramid","mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],"buffers":[{"byteLength":%zu}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":60,"target":34962},{"buffer":0,"byteOffset":%zu,"byteLength":36,"target":34963}],"accessors":[{"bufferView":0,"componentType":5126,"count":5,"type":"VEC3","min":[100,40,-30],"max":[110,50,-20]},{"bufferView":1,"componentType":5123,"count":18,"type":"SCALAR"}]})",
      bin.size(), idxOffset);
  std::string json(jsonBuf);
  while (json.size() % 4 != 0) json.push_back(' ');

  const uint32_t totalLen = static_cast<uint32_t>(12 + 8 + json.size() + 8 + bin.size());
  Bytes glb;
  auto pushU32 = [&](uint32_t v) {
    glb.push_back(static_cast<uint8_t>(v & 0xff));
    glb.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    glb.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
    glb.push_back(static_cast<uint8_t>((v >> 24) & 0xff));
  };
  // GLB header: magic "glTF", version 2, total byteLength
  glb.insert(glb.end(), {'g', 'l', 'T', 'F'});
  pushU32(2);
  pushU32(totalLen);
  // JSON chunk
  pushU32(static_cast<uint32_t>(json.size()));
  pushU32(0x4E4F534Au);  // "JSON"
  glb.insert(glb.end(), json.begin(), json.end());
  // BIN chunk
  pushU32(static_cast<uint32_t>(bin.size()));
  pushU32(0x004E4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  return glb;
}

void testAllPresetsGeometry() {
  for (const std::string& preset : tuningEmblemPresets()) {
    if (preset == "custom_2d" || preset == "custom_3d") continue;
    for (const std::string& finish : tuningEmblemFinishes()) {
      EmblemTuning t;
      t.preset = preset;
      t.finish = finish;
      t.scale = (preset == "oversized") ? 1.45f : 1.0f;
      t.depth = 1.15f;
      t.yawDeg = 15.0f;
      ObjectPtr obj = buildEmblemObject(t, 0x1b3252, emblem::BASE_EMBLEM_RADIUS);
      assert(obj != nullptr);
      const MeshStats st = inspectObject(obj);
      assert(st.meshes > 0 && st.vertices >= 12 && st.triangles >= 4);
      assert(st.allFinite);
      const double sx = st.bMax.x - st.bMin.x;
      const double sy = st.bMax.y - st.bMin.y;
      const double sz = st.bMax.z - st.bMin.z;
      assert(sx > 0.02 && sx < 0.65);
      assert(sy > 0.02 && sy < 0.45);
      assert(sz > 0.001 && sz < 0.20);
    }
  }
  std::puts("  [PASS] All emblem presets & finishes build valid, finite, bounded 3D geometry");
}

void testCustom2dMedallionAndFallback() {
  // 1) Square PNG -> circular textured medallion
  const Bytes png = makeMinimalPng(16, 16);
  assert(emblem::detectImageMime(png, "logo.png") == "image/png");
  EmblemTuning t;
  t.preset = "custom_2d";
  t.finish = "chrome";
  t.scale = 1.1f;
  ObjectPtr objPng = buildEmblemObject(t, 0x1b3252, emblem::BASE_EMBLEM_RADIUS, &png, "image/png");
  assert(objPng != nullptr);
  const MeshStats stPng = inspectObject(objPng);
  assert(stPng.meshes >= 2 && stPng.texturedMeshes >= 1 && stPng.allFinite);

  // 2) Wide SVG -> aspect-matched rounded-rectangle medallion
  const std::string svgStr = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 240 80"><rect width="240" height="80" fill="#e21c1c"/></svg>)";
  const Bytes svg(svgStr.begin(), svgStr.end());
  assert(emblem::detectImageMime(svg, "wide.svg") == "image/svg+xml");
  ObjectPtr objSvg = buildEmblemObject(t, 0x1b3252, emblem::BASE_EMBLEM_RADIUS, &svg, "image/svg+xml");
  assert(objSvg != nullptr);
  const MeshStats stSvg = inspectObject(objSvg);
  assert(stSvg.meshes >= 2 && stSvg.texturedMeshes >= 1 && stSvg.allFinite);
  assert((stSvg.bMax.x - stSvg.bMin.x) > (stSvg.bMax.y - stSvg.bMin.y) * 1.4);

  // 3) Empty & invalid image bytes -> graceful fallback medallion (zero crash!)
  const Bytes empty;
  const Bytes junk = {'n', 'o', 't', '-', 'a', 'n', '-', 'i', 'm', 'g'};
  std::string diag1, diag2;
  ObjectPtr fb1 = buildEmblemObject(t, 0x1b3252, emblem::BASE_EMBLEM_RADIUS, &empty, "", nullptr, &diag1);
  ObjectPtr fb2 = buildEmblemObject(t, 0x1b3252, emblem::BASE_EMBLEM_RADIUS, &junk, "image/png", nullptr, &diag2);
  assert(fb1 && inspectObject(fb1).meshes > 0 && inspectObject(fb1).allFinite && !diag1.empty());
  assert(fb2 && inspectObject(fb2).meshes > 0 && inspectObject(fb2).allFinite && !diag2.empty());

  // 4) Persistent blob save & reload round-trip
  emblem::clearCustomMemory();
  std::string saveErr;
  assert(plat::native::wait(emblem::saveCustom2d(png, "image/png", &saveErr)));
  assert(emblem::cachedCustom2dBytes() == png);
  emblem::clearCustomMemory();
  assert(emblem::cachedCustom2dBytes().empty());
  plat::native::wait(emblem::loadStoredBlobs());
  assert(emblem::cachedCustom2dBytes() == png);

  std::puts("  [PASS] custom_2d circular/aspect medallions, invalid-byte fallback & blob persistence");
}

void testCustom3dAutoNormalizeAndCorruptRejection() {
  const Bytes glb = makeOffCenter10mPyramidGlb();

  // Scale 1.0 -> auto-normalized to ~0.068 m half-extent, centered at X=0, Y=0
  {
    EmblemTuning t;
    t.preset = "custom_3d";
    t.finish = "gold";
    t.scale = 1.0f;
    t.depth = 1.0f;
    std::string why;
    ObjectPtr obj = buildCustom3dEmblem(glb, t, 0x1b3252, emblem::BASE_EMBLEM_RADIUS, &why);
    assert(obj != nullptr && why.empty());
    const MeshStats st = inspectObject(obj);
    assert(st.meshes == 1 && st.triangles == 6 && st.allFinite);
    const double halfX = 0.5 * (st.bMax.x - st.bMin.x);
    const double halfY = 0.5 * (st.bMax.y - st.bMin.y);
    const double halfZ = 0.5 * (st.bMax.z - st.bMin.z);
    const double maxHalf = std::max({halfX, halfY, halfZ});
    assert(std::abs(maxHalf - 0.068) < 0.004);
    const double centerX = 0.5 * (st.bMin.x + st.bMax.x);
    const double centerY = 0.5 * (st.bMin.y + st.bMax.y);
    assert(std::abs(centerX) < 0.002 && std::abs(centerY) < 0.002);
    assert(st.bMin.z >= -0.003);  // sits flush on mounting plane without clipping behind
  }

  // Scale 1.5 -> auto-normalized to ~0.102 m half-extent
  {
    EmblemTuning t;
    t.preset = "custom_3d";
    t.scale = 1.5f;
    ObjectPtr obj = buildCustom3dEmblem(glb, t, 0x1b3252, emblem::BASE_EMBLEM_RADIUS);
    assert(obj != nullptr);
    const MeshStats st = inspectObject(obj);
    const double maxHalf = 0.5 * std::max({st.bMax.x - st.bMin.x, st.bMax.y - st.bMin.y, st.bMax.z - st.bMin.z});
    assert(std::abs(maxHalf - (0.068 * 1.5)) < 0.005);
  }

  // Corrupt / truncated / non-GLB inputs MUST be safely rejected without crashing
  const std::vector<Bytes> badInputs = {
      {},
      {'g', 'l', 'T', 'F', 2, 0, 0, 0, 12, 0, 0, 0},  // truncated header
      Bytes(glb.begin(), glb.begin() + 48),            // truncated mid-JSON
      Bytes{'n', 'o', 't', ' ', 'a', ' ', 'g', 'l', 'b', '!'},
      Bytes{'{', '"', 'a', 's', 's', 'e', 't', '"', ':', '{', '}', '}'},  // empty glTF without meshes
  };
  EmblemTuning t3;
  t3.preset = "custom_3d";
  for (const Bytes& bad : badInputs) {
    std::string why;
    ObjectPtr strict = buildCustom3dEmblem(bad, t3, 0x1b3252, emblem::BASE_EMBLEM_RADIUS, &why);
    assert(strict == nullptr && !why.empty());
    // buildEmblemObject() gracefully falls back to a valid medallion instead of crashing
    std::string diag;
    ObjectPtr safe = buildEmblemObject(t3, 0x1b3252, emblem::BASE_EMBLEM_RADIUS, nullptr, "", &bad, &diag);
    assert(safe != nullptr && inspectObject(safe).meshes > 0 && !diag.empty());
  }

  // Persistent blob save & reload round-trip
  emblem::clearCustomMemory();
  std::string err;
  assert(plat::native::wait(emblem::saveCustom3d(glb, &err)));
  assert(emblem::cachedCustom3dBytes() == glb);
  emblem::clearCustomMemory();
  plat::native::wait(emblem::loadStoredBlobs());
  assert(emblem::cachedCustom3dBytes() == glb);

  std::puts("  [PASS] custom_3d GLB auto-normalization (10 m -> 0.068 m), corrupt rejection & blob persistence");
}

void testPlayerCarMountingAndSettingsRoundTrip() {
  // 1) PlayerCar + TuningKitRig mounting & stock zero-overhead fast path
  PlayerCar car;
  TuningKitRig rig;
  TuningSpec stock;
  rig.apply(&car, stock);
  assert(rig.emblemRig().mountedCount() == 0);

  TuningSpec audi;
  audi.emblem.preset = "brand_audi";
  audi.emblem.finish = "matte_black";
  audi.emblem.scale = 1.25f;
  rig.apply(&car, audi);
  assert(rig.emblemRig().mountedCount() == 2);

  // Rear-only toggle
  audi.emblem.applyFront = false;
  rig.apply(&car, audi);
  assert(rig.emblemRig().mountedCount() == 1);

  // Back to stock restores cleanly to 0 overhead
  rig.apply(&car, stock);
  assert(rig.emblemRig().mountedCount() == 0);

  // 2) Preset helper ergonomics
  EmblemTuning ep;
  ep.selectPreset("oversized");
  assert(ep.preset == "oversized" && std::abs(ep.scale - 1.45f) < 0.01f);
  ep.selectPreset("matte_black");
  assert(ep.preset == "matte_black" && ep.finish == "matte_black");

  // 3) TuningSpec compact string round-trip
  TuningSpec ts;
  ts.engine = "w8_40";
  ts.emblem.preset = "brand_porsche";
  ts.emblem.finish = "gold";
  ts.emblem.scale = 1.35f;
  ts.emblem.depth = 1.20f;
  ts.emblem.yawDeg = -15.0f;
  ts.emblem.offsetY = 0.04f;
  ts.emblem.applyFront = true;
  ts.emblem.applyRear = false;
  const std::string encoded = ts.serialize();
  const TuningSpec decoded = TuningSpec::parse(encoded);
  assert(decoded.engine == "w8_40");
  assert(decoded.emblem.preset == "brand_porsche");
  assert(decoded.emblem.finish == "gold");
  assert(std::abs(decoded.emblem.scale - 1.35f) < 0.01f);
  assert(std::abs(decoded.emblem.depth - 1.20f) < 0.01f);
  assert(std::abs(decoded.emblem.yawDeg - (-15.0f)) < 0.5f);
  assert(std::abs(decoded.emblem.offsetY - 0.04f) < 0.002f);
  assert(decoded.emblem.applyFront && !decoded.emblem.applyRear);

  // 4) Full Settings JSON persistence round-trip (including custom2d/3d metadata)
  Settings s;
  s.emblem.preset = "custom_3d";
  s.emblem.finish = "body_color";
  s.emblem.scale = 1.65f;
  s.emblem.depth = 1.30f;
  s.emblem.yawDeg = 30.0f;
  s.emblem.offsetY = -0.05f;
  s.emblem.applyFront = false;
  s.emblem.applyRear = true;
  s.emblem.custom2dName = "my_club_logo.svg";
  s.emblem.custom2dMime = "image/svg+xml";
  s.emblem.custom3dName = "hood_dragon.glb";
  assert(saveSettings(s));

  const Settings loaded = loadSettings();
  assert(loaded.emblem.preset == "custom_3d");
  assert(loaded.emblem.finish == "body_color");
  assert(std::abs(loaded.emblem.scale - 1.65f) < 1e-4f);
  assert(std::abs(loaded.emblem.depth - 1.30f) < 1e-4f);
  assert(std::abs(loaded.emblem.yawDeg - 30.0f) < 1e-4f);
  assert(std::abs(loaded.emblem.offsetY - (-0.05f)) < 1e-4f);
  assert(!loaded.emblem.applyFront && loaded.emblem.applyRear);
  assert(loaded.emblem.custom2dName == "my_club_logo.svg");
  assert(loaded.emblem.custom2dMime == "image/svg+xml");
  assert(loaded.emblem.custom3dName == "hood_dragon.glb");

  std::puts("  [PASS] PlayerCar/TuningKitRig emblem mounting & Settings JSON round-trip");
}

}  // namespace

int main() {
  testAllPresetsGeometry();
  testCustom2dMedallionAndFallback();
  testCustom3dAutoNormalizeAndCorruptRejection();
  testPlayerCarMountingAndSettingsRoundTrip();
  std::puts("emblem_tuning_test: ok");
  return 0;
}
