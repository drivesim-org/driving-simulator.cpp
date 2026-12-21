// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/parked.ts @ v1.7.7
#include "render/parked.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>
#include <string_view>

#include "engine/geometries.h"
#include "render/expvehicle.h"
#include "render/tiles.h"
#include "render/vehiclestream.h"
#include "world/parked.h"

namespace fs {

namespace {

/** A geometry with one colour on all its vertices (multiplied by the car's colour, or – near black, light – not much changed by it). */
GeometryPtr tint(const GeometryPtr& g, uint32_t rgb) {
  GeometryPtr geo = g->index ? g->toNonIndexed() : g;
  const Color c(rgb);
  const size_t n = geo->getAttribute("position")->count();
  std::vector<float> arr(n * 3);
  for (size_t i = 0; i < n; i++) {
    arr[i * 3] = static_cast<float>(c.r);
    arr[i * 3 + 1] = static_cast<float>(c.g);
    arr[i * 3 + 2] = static_cast<float>(c.b);
  }
  geo->setAttribute("color", attr(std::move(arr), 3));
  geo->deleteAttribute("uv");
  return geo;
}

/** Two boxes: the body and the cabin. Faces −z (forward), standing on y = 0. */
GeometryPtr simpleCar(double len, double wid, double hgt, bool van) {
  const GeometryPtr body = tint(boxGeometry(wid, hgt * 0.5, len)->translate(0, 0.18 + hgt * 0.25, 0).shared_from_this(), 0xffffff);
  const double cabLen = van ? len * 0.78 : len * 0.5;
  const GeometryPtr cab =
      tint(boxGeometry(wid * 0.9, hgt * 0.38, cabLen)->translate(0, 0.18 + hgt * 0.5 + hgt * 0.16, van ? len * 0.08 : len * 0.04).shared_from_this(), 0x9aa0a8);
  GeometryPtr g = mergeGeometries({body, cab}, false);
  g->computeVertexNormals();
  return g;
}

/** A shaped body with glass, wheels and lights. */
GeometryPtr detailedCar(double len, double wid, double hgt, bool van) {
  std::vector<GeometryPtr> parts;
  const double sill = 0.3;
  const double belt = hgt * (van ? 0.52 : 0.58);
  // lower body with a sloped bonnet: an extruded side profile (z along the car, y up), −z = front
  const double h = len / 2;
  Shape prof;
  prof.moveTo(-h, sill);
  prof.lineTo(h, sill);
  prof.lineTo(h, belt - 0.05);
  prof.lineTo(h - 0.25, belt);
  prof.lineTo(-h + (van ? 0.35 : 0.85), belt);
  prof.lineTo(-h, belt - 0.12);
  prof.closePath();
  const GeometryPtr lower = extrudeGeometry(prof, {.depth = wid, .bevelEnabled = false});
  // (the shape's x is the car's length: turned so that it runs along z, front at −z, centred across)
  lower->rotateY(-PI / 2).translate(wid / 2, 0, 0);
  parts.push_back(tint(lower, 0xffffff));
  // the glasshouse: tapered, darker
  Shape gl;
  const double g0 = -h + (van ? 0.45 : 1.15);
  const double g1 = h - (van ? 0.15 : 0.45);
  gl.moveTo(g0, belt);
  gl.lineTo(g1, belt);
  gl.lineTo(g1 - (van ? 0.05 : 0.25), hgt - 0.02);
  gl.lineTo(g0 + (van ? 0.2 : 0.55), hgt - 0.02);
  gl.closePath();
  const GeometryPtr glass = extrudeGeometry(gl, {.depth = wid * 0.86, .bevelEnabled = false});
  glass->rotateY(-PI / 2).translate(wid * 0.43, 0, 0);
  parts.push_back(tint(glass, 0x2a3036));
  // roof panel in the body colour
  const double r0 = g0 + (van ? 0.2 : 0.55);
  const double r1 = g1 - (van ? 0.05 : 0.25);
  parts.push_back(tint(boxGeometry(wid * 0.84, 0.05, r1 - r0 - 0.1)->translate(0, hgt - 0.01, (r0 + r1) / 2).shared_from_this(), 0xffffff));
  // wheels
  const double r = 0.31;
  for (const double zf : {-h + 0.75, h - 0.7}) {
    for (const double xs : {-1.0, 1.0}) {
      parts.push_back(tint(cylinderGeometry(r, r, 0.2, 10)->rotateZ(PI / 2).translate(xs * (wid / 2 - 0.08), r, zf).shared_from_this(), 0x161616));
    }
  }
  // lights: front white, back red
  for (const double xs : {-1.0, 1.0}) {
    parts.push_back(tint(boxGeometry(0.32, 0.1, 0.04)->translate(xs * (wid / 2 - 0.25), belt - 0.18, -h - 0.01).shared_from_this(), 0xf4f4ea));
    parts.push_back(tint(boxGeometry(0.3, 0.12, 0.04)->translate(xs * (wid / 2 - 0.22), belt - 0.12, h + 0.01).shared_from_this(), 0xb01010));
  }
  for (GeometryPtr& p : parts)
    if (p->index) p = p->toNonIndexed();
  GeometryPtr g = mergeGeometries(parts, false);
  g->computeVertexNormals();
  return g;
}

constexpr size_t MAX_EXP_PARKED = 72;
constexpr double EXP_PARKED_RADIUS = 150.0;
constexpr double EXP_PARKED_SHADOW_RADIUS = 65.0;
constexpr double REBUILD_MOVE_DIST = 8.0;

std::string lowerStr(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool isSchoolOrBrandNode(const std::string& lo) {
  return lo.find("decal_drivesim") != std::string::npos || lo.find("roofsign") != std::string::npos ||
         lo.find("roof_sign") != std::string::npos || lo.find("drivingschool") != std::string::npos ||
         lo.find("driving_school") != std::string::npos;
}

struct ParkedMergeBuf {
  std::vector<float> pos;
  std::vector<float> nor;
  std::vector<float> uv;
  std::vector<float> col;
  std::vector<uint32_t> idx;
  bool wantUv = false;
  bool wantCol = false;
  bool castShadow = false;

  void append(const BufferGeometry& g, const Matrix4& xf, const Color* mulColor) {
    const AttrPtr p = g.position();
    if (!p || p->count() == 0) return;
    const AttrPtr n = g.normal();
    const AttrPtr u = g.uv();
    const AttrPtr c = g.color();
    const bool flipWind = xf.determinant() < 0.0;
    Matrix3 nmat;
    nmat.getNormalMatrix(xf);
    const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
    const size_t vc = p->count();
    pos.reserve(pos.size() + vc * 3);
    nor.reserve(nor.size() + vc * 3);
    if (wantUv) uv.reserve(uv.size() + vc * 2);
    if (wantCol) col.reserve(col.size() + vc * 3);
    Vector3 v;
    for (size_t i = 0; i < vc; i++) {
      v.set(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(xf);
      pos.push_back(static_cast<float>(v.x));
      pos.push_back(static_cast<float>(v.y));
      pos.push_back(static_cast<float>(v.z));
      if (n && i < n->count()) {
        v.set(n->getX(i), n->getY(i), n->getZ(i)).applyMatrix3(nmat);
        if (v.lengthSq() > 1e-10) v.normalize();
        else v.set(0, 1, 0);
      } else {
        v.set(0, 1, 0);
      }
      nor.push_back(static_cast<float>(v.x));
      nor.push_back(static_cast<float>(v.y));
      nor.push_back(static_cast<float>(v.z));
      if (wantUv) {
        if (u && i < u->count()) {
          uv.push_back(static_cast<float>(u->getX(i)));
          uv.push_back(static_cast<float>(u->getY(i)));
        } else {
          uv.push_back(0.0f);
          uv.push_back(0.0f);
        }
      }
      if (wantCol) {
        double cr = mulColor ? mulColor->r : 1.0;
        double cg = mulColor ? mulColor->g : 1.0;
        double cb = mulColor ? mulColor->b : 1.0;
        if (c && i < c->count()) {
          cr *= c->getX(i);
          cg *= c->getY(i);
          cb *= c->getZ(i);
        }
        col.push_back(static_cast<float>(cr));
        col.push_back(static_cast<float>(cg));
        col.push_back(static_cast<float>(cb));
      }
    }
    if (g.index) {
      const size_t ic = g.index->count();
      idx.reserve(idx.size() + ic);
      for (size_t i = 0; i + 2 < ic; i += 3) {
        const uint32_t i0 = base + static_cast<uint32_t>(g.index->at(i));
        const uint32_t i1 = base + static_cast<uint32_t>(g.index->at(i + 1));
        const uint32_t i2 = base + static_cast<uint32_t>(g.index->at(i + 2));
        idx.push_back(i0);
        idx.push_back(flipWind ? i2 : i1);
        idx.push_back(flipWind ? i1 : i2);
      }
    } else {
      idx.reserve(idx.size() + vc);
      for (size_t i = 0; i + 2 < vc; i += 3) {
        const uint32_t i0 = base + static_cast<uint32_t>(i);
        const uint32_t i1 = base + static_cast<uint32_t>(i + 1);
        const uint32_t i2 = base + static_cast<uint32_t>(i + 2);
        idx.push_back(i0);
        idx.push_back(flipWind ? i2 : i1);
        idx.push_back(flipWind ? i1 : i2);
      }
    }
  }

  GeometryPtr finish() {
    auto g = make<BufferGeometry>();
    g->setAttribute("position", attr(std::move(pos), 3));
    g->setAttribute("normal", attr(std::move(nor), 3));
    if (wantUv && !uv.empty()) g->setAttribute("uv", attr(std::move(uv), 2));
    if (wantCol && !col.empty()) g->setAttribute("color", attr(std::move(col), 3));
    g->setIndex(idx);
    g->computeBoundingSphere();
    return g;
  }
};

std::string parkedAssetId(int model, double x, double z) {
  static const char* const SMALL[] = {"polo3", "lupo", "corsab", "golf4", "a3", "astrag"};
  static const char* const SALOON[] = {"passat3bg", "passat3b", "bora", "a4", "e39", "w202", "w210", "vectrab", "omegab"};
  static const char* const ESTATE[] = {"golf4v", "a4avant", "e39t", "astragc", "omegabc", "sharan", "zafira"};
  static const char* const VAN[] = {"t4", "minibus_sprinter"};
  const uint64_t hx = static_cast<uint64_t>(std::llround(x * 10.0)) * 2654435761ull;
  const uint64_t hz = static_cast<uint64_t>(std::llround(z * 10.0)) * 2246822519ull;
  const size_t h = static_cast<size_t>((hx ^ (hz >> 13) ^ (hz << 7)) & 0xffffffffu);
  if (model == 0) return SMALL[h % std::size(SMALL)];
  if (model == 2) return ESTATE[h % std::size(ESTATE)];
  if (model == 3) return VAN[h % std::size(VAN)];
  return SALOON[h % std::size(SALOON)];
}

}  // namespace

ParkedCarRenderer::ParkedCarRenderer() : material_(lambert({.vertexColors = true})) {
  expGroup->name = "parkedCarsExp";
  size_t i = 0;
  for (const auto& m : PARKED_MODELS) simple_.push_back(simpleCar(m.len, m.wid, m.hgt, i++ == 3));
  i = 0;
  for (const auto& m : PARKED_MODELS) detailed_.push_back(detailedCar(m.len, m.wid, m.hgt, i++ == 3));
}

ParkedCarRenderer::~ParkedCarRenderer() {
  for (auto& [id, pool] : pools_) {
    for (const auto& m : pool.meshes)
      if (m) m->dispose();
  }
}

size_t ParkedCarRenderer::expShown() const { return expShownCount_; }

void ParkedCarRenderer::restoreAllExp() {
  for (auto& [id, pool] : pools_) {
    for (const auto& m : pool.meshes) {
      if (!m) continue;
      m->count = 0;
      m->visible = false;
    }
  }
  dirtyProc_.clear();
  for (const HiddenSlot& h : hiddenSlots_) {
    auto it = perTile_.find(h.tileKey);
    if (it != perTile_.end() && h.slotIdx < it->second.slots.size()) {
      ParkedSlot& sl = it->second.slots[h.slotIdx];
      if (sl.hidden && sl.meshIdx < it->second.meshes.size()) {
        InstancedMesh& im = *it->second.meshes[sl.meshIdx];
        im.setMatrixAt(sl.instIdx, sl.baseMat);
        dirtyProc_.push_back(&im);
        sl.hidden = false;
      }
    }
  }
  hiddenSlots_.clear();
  std::sort(dirtyProc_.begin(), dirtyProc_.end());
  dirtyProc_.erase(std::unique(dirtyProc_.begin(), dirtyProc_.end()), dirtyProc_.end());
  for (InstancedMesh* im : dirtyProc_) im->instanceMatrix->needsUpdate();
  dirtyProc_.clear();
  expShownCount_ = 0;
  builtX_ = 1e18;
  builtZ_ = 1e18;
}

void ParkedCarRenderer::buildAssetTemplate(const std::string& assetId, const LoadedTemplate& tpl, AssetPool& pool) {
  (void)assetId;
  for (const auto& m : pool.meshes) {
    if (!m) continue;
    expGroup->remove(m);
    m->dispose();
  }
  pool.meshes.clear();
  pool.tplParts.clear();
  pool.capacity = 0;
  pool.builtLod = static_cast<int>(tpl.lod);
  pool.tplPtr = &tpl;
  if (!tpl.built.root) return;

  // Align the model to Y = 0 just like ExpVehicleRig::sync
  const double minY = tpl.box[1];
  const double rootOffsetY = (std::abs(minY) > 0.004 && std::abs(minY) < 1.5) ? -minY : 0.0;
  Matrix4 rootOffset;
  rootOffset.makeTranslation(0.0, rootOffsetY, 0.0);

  // Collect template meshes: (1) Paint with instanceColor, (2) static untextured opaques into 1 vertex-colored batch, (3) glass/special materials
  ParkedMergeBuf paintBuf;
  MaterialPtr paintSrcMat;
  std::unordered_map<int, ParkedMergeBuf> vcBatches;
  std::vector<const Material*> extraOrder;
  std::unordered_map<const Material*, std::pair<MaterialPtr, ParkedMergeBuf>> extraBatches;

  tpl.built.root->traverse([&](Object3D& o) {
    if (!o.visible || o.type != ObjectType::Mesh) return;
    if (isSchoolOrBrandNode(lowerStr(o.name))) return;
    auto& mesh = static_cast<Mesh&>(o);
    if (!mesh.geometry || !mesh.material) return;
    const Material& mat = *mesh.material;
    if (isSchoolOrBrandNode(lowerStr(mat.name))) return;
    Matrix4 xf;
    xf.multiplyMatrices(rootOffset, mesh.matrixWorld);

    if (VehicleStream::isVehicleRecolorMaterial(mat.name)) {
      if (!paintSrcMat) {
        paintSrcMat = mesh.material;
        paintBuf.wantUv = (mat.map != nullptr || mat.alphaMap != nullptr || mat.emissiveMap != nullptr || mat.patch != nullptr);
      }
      paintBuf.castShadow = true;
      paintBuf.append(*mesh.geometry, xf, nullptr);
      return;
    }

    const bool simpleOpaque = !mat.transparent && mat.alphaTest <= 0.0 && !mat.map && !mat.alphaMap && !mat.emissiveMap &&
                              mat.emissive.r <= 0.05 && mat.emissive.g <= 0.05 && mat.emissive.b <= 0.05;
    if (simpleOpaque) {
      const int sideKey = static_cast<int>(mat.side);
      ParkedMergeBuf& b = vcBatches[sideKey];
      b.wantCol = true;
      b.castShadow = true;
      b.append(*mesh.geometry, xf, &mat.color);
      return;
    }

    auto it = extraBatches.find(&mat);
    if (it == extraBatches.end()) {
      extraOrder.push_back(&mat);
      ParkedMergeBuf b;
      b.wantUv = (mat.map != nullptr || mat.alphaMap != nullptr || mat.emissiveMap != nullptr || mat.patch != nullptr);
      b.wantCol = mat.vertexColors;
      // Glass, chrome, lights and decals skip the shadow map; opaque body paint & shell cast shadows.
      b.castShadow = false;
      it = extraBatches.emplace(&mat, std::make_pair(mesh.material, std::move(b))).first;
    }
    it->second.second.append(*mesh.geometry, xf, nullptr);
  });

  if (paintSrcMat && !paintBuf.idx.empty()) {
    // Clone the Paint material with a white base color and preserve the PBR patch (skinmat) so instanceColor sets the exact body paint
    MaterialPtr pm = paintSrcMat->clone();
    pm->patch = paintSrcMat->patch;
    pm->color.setRGB(1.0, 1.0, 1.0);
    pm->vertexColors = false;
    pool.tplParts.push_back(TemplatePart{paintBuf.finish(), std::move(pm), true, true});
  }
  for (auto& [sideKey, buf] : vcBatches) {
    if (buf.idx.empty()) continue;
    MaterialPtr vm = (static_cast<Side>(sideKey) == Side::Front)
                         ? material_
                         : lambert({.color = Color(0xffffff), .vertexColors = true, .side = static_cast<Side>(sideKey), .name = "parked_vc"});
    pool.tplParts.push_back(TemplatePart{buf.finish(), std::move(vm), false, true});
  }
  for (const Material* key : extraOrder) {
    auto& pair = extraBatches[key];
    if (pair.second.idx.empty()) continue;
    pool.tplParts.push_back(TemplatePart{pair.second.finish(), pair.first, false, pair.second.castShadow});
  }
}

void ParkedCarRenderer::ensurePoolCapacity(const std::string& assetId, AssetPool& pool, int needed) {
  if (pool.capacity >= needed && pool.meshes.size() == pool.tplParts.size()) return;
  for (const auto& m : pool.meshes) {
    if (!m) continue;
    expGroup->remove(m);
    m->dispose();
  }
  pool.meshes.clear();
  const int nextCap = std::max(needed, std::max(8, pool.capacity * 2));
  pool.capacity = nextCap;
  pool.meshes.reserve(pool.tplParts.size());
  for (const TemplatePart& tp : pool.tplParts) {
    auto im = make<InstancedMesh>(tp.geo, tp.mat, nextCap);
    im->count = 0;
    im->visible = false;
    im->castShadow = tp.castShadow;
    im->receiveShadow = false;
    im->frustumCulled = true;
    im->boundingSphere = Sphere(Vector3(0, 0, 0), 0);
    im->name = "parkedExp:" + assetId;
    if (tp.isPaint) im->setColorAt(0, Color(1, 1, 1));
    expGroup->add(im);
    pool.meshes.push_back(std::move(im));
  }
}

void ParkedCarRenderer::add(LoadedTile& tile, const std::shared_ptr<Group>& group) {
  const TileHeader& h = tile.header;
  // (2.2: the tile's list of them – its sections `parked` and `parkedK`, as the world editor's patches left them)
  const std::vector<ParkedCar>& cars = tile.data.parkedCars();
  if (cars.empty()) return;
  TileCars entry;
  entry.cx = h.cx;
  entry.cz = h.cz;
  Matrix4 m4;
  Quaternion q;
  const Vector3 up(0, 1, 0);
  const Vector3 one(1, 1, 1);
  Vector3 pos;
  Color col;
  const int kinds = static_cast<int>(std::size(PARKED_MODELS));
  for (int kind = 0; kind < kinds; kind++) {
    std::vector<const ParkedCar*> mine;
    for (const ParkedCar& c : cars)
      if (c.model == kind) mine.push_back(&c);
    if (mine.empty()) continue;
    const size_t meshIdx = entry.meshes.size();
    auto mesh = make<InstancedMesh>(simple_[static_cast<size_t>(kind)], material_, static_cast<int>(mine.size()));
    for (size_t i = 0; i < mine.size(); i++) {
      const ParkedCar& c = *mine[i];
      q.setFromAxisAngle(up, c.yaw);
      m4.compose(pos.set(c.x, c.y, c.z), q, one);
      mesh->setMatrixAt(static_cast<int>(i), m4);
      const uint32_t hex = PARKED_COLOURS[static_cast<size_t>(c.colour) % std::size(PARKED_COLOURS)];
      mesh->setColorAt(static_cast<int>(i), col.setHex(hex));
      ParkedSlot slot;
      slot.x = c.x;
      slot.y = c.y;
      slot.z = c.z;
      slot.yaw = c.yaw;
      slot.model = c.model;
      slot.colour = c.colour;
      slot.paintHex = hex;
      slot.assetId = parkedAssetId(c.model, c.x, c.z);
      slot.meshIdx = meshIdx;
      slot.instIdx = static_cast<int>(i);
      slot.baseMat.copy(m4);
      entry.slots.push_back(std::move(slot));
    }
    mesh->instanceMatrix->needsUpdate();
    if (mesh->instanceColor) mesh->instanceColor->needsUpdate();
    mesh->computeBoundingSphere();
    mesh->name = "parkedCars";
    group->add(mesh);
    entry.meshes.push_back(mesh);
    entry.kinds.push_back(kind);
  }
  perTile_[tile.key] = std::move(entry);
  tileRev_++;
}

void ParkedCarRenderer::remove(const LoadedTile& tile) {
  std::erase_if(hiddenSlots_, [&tile](const HiddenSlot& h) { return h.tileKey == tile.key; });
  auto p = perTile_.find(tile.key);
  if (p == perTile_.end()) return;
  for (const auto& m : p->second.meshes) m->dispose();
  perTile_.erase(p);
  tileRev_++;
}

void ParkedCarRenderer::update(double x, double z) {
  const double pdx = x - procX_;
  const double pdz = z - procZ_;
  if (procTileRev_ != tileRev_ || procDetail_ != detail || (pdx * pdx + pdz * pdz) > 16.0) {
    procTileRev_ = tileRev_;
    procDetail_ = detail;
    procX_ = x;
    procZ_ = z;
    for (auto& entry : perTile_) {
      TileCars& p = entry.second;
      const bool near = detail && std::hypot(p.cx - x, p.cz - z) < 380;
      for (size_t i = 0; i < p.meshes.size(); i++) {
        const size_t kind = static_cast<size_t>(p.kinds[i]);
        const GeometryPtr& geo = near ? detailed_[kind] : simple_[kind];
        if (p.meshes[i]->geometry != geo) p.meshes[i]->geometry = geo;
      }
    }
  }
  // 3.0.0: GPU-instanced 3D GLB parked cars (only when detail && experimentalModels)
  const bool wantExp = detail && expvehicle::enabled();
  if (!wantExp) {
    if (expWasEnabled_ || expShownCount_ > 0) restoreAllExp();
    expWasEnabled_ = false;
    return;
  }

  // O(1) allocation-free check: rebuild instances only on camera shift > 8 m, tile change, or VehicleStream version bump
  const uint64_t streamVer = VehicleStream::get().version();
  const double mdx = x - builtX_;
  const double mdz = z - builtZ_;
  if (expWasEnabled_ && builtTileRev_ == tileRev_ && builtStreamVer_ == streamVer &&
      (mdx * mdx + mdz * mdz) <= REBUILD_MOVE_DIST * REBUILD_MOVE_DIST) {
    return;
  }

  dirtyProc_.clear();
  for (const HiddenSlot& h : hiddenSlots_) {
    auto it = perTile_.find(h.tileKey);
    if (it != perTile_.end() && h.slotIdx < it->second.slots.size()) {
      ParkedSlot& sl = it->second.slots[h.slotIdx];
      if (sl.hidden && sl.meshIdx < it->second.meshes.size()) {
        InstancedMesh& im = *it->second.meshes[sl.meshIdx];
        im.setMatrixAt(sl.instIdx, sl.baseMat);
        dirtyProc_.push_back(&im);
        sl.hidden = false;
      }
    }
  }
  hiddenSlots_.clear();

  cands_.clear();
  const double r2 = EXP_PARKED_RADIUS * EXP_PARKED_RADIUS;
  for (const auto& [tkey, tc] : perTile_) {
    if (std::hypot(tc.cx - x, tc.cz - z) > EXP_PARKED_RADIUS + 420.0) continue;
    for (size_t si = 0; si < tc.slots.size(); si++) {
      const ParkedSlot& sl = tc.slots[si];
      const double dx = sl.x - x;
      const double dz = sl.z - z;
      const double d2 = dx * dx + dz * dz;
      if (d2 <= r2) cands_.push_back({d2, &tkey, si});
    }
  }
  if (cands_.size() > MAX_EXP_PARKED) {
    std::nth_element(cands_.begin(), cands_.begin() + MAX_EXP_PARKED, cands_.end(),
                     [](const Cand& a, const Cand& b) { return a.dist2 < b.dist2; });
    cands_.resize(MAX_EXP_PARKED);
  }

  // Hide all pools before populating the active set
  for (auto& [id, pool] : pools_) {
    for (const auto& m : pool.meshes) {
      if (!m) continue;
      m->count = 0;
      m->visible = false;
    }
  }

  // Group selected slots by assetId (avoiding unnecessary string copies)
  std::unordered_map<std::string_view, std::vector<const Cand*>> byAsset;
  byAsset.reserve(32);
  for (const Cand& c : cands_) {
    const auto tit = perTile_.find(*c.tileKey);
    if (tit == perTile_.end() || c.slotIdx >= tit->second.slots.size()) continue;
    byAsset[tit->second.slots[c.slotIdx].assetId].push_back(&c);
  }

  const Matrix4 zeroMat = Matrix4().makeScale(0, 0, 0);
  Color paintCol;
  size_t shown = 0;
  VehicleStream& stream = VehicleStream::get();
  for (const auto& [assetView, list] : byAsset) {
    const std::string assetId(assetView);
    const LoadedTemplate* tpl = stream.request(assetId, ModelLod::Far);
    if (!tpl || !tpl->built.root) continue;

    AssetPool& pool = pools_[assetId];
    if (pool.tplPtr != tpl || pool.builtLod != static_cast<int>(tpl->lod) || pool.tplParts.empty()) {
      buildAssetTemplate(assetId, *tpl, pool);
    }
    if (pool.tplParts.empty()) continue;

    const int n = static_cast<int>(list.size());
    ensurePoolCapacity(assetId, pool, n);

    int instIdx = 0;
    double nearestDist2 = 1e18;
    for (const Cand* c : list) {
      auto tit = perTile_.find(*c->tileKey);
      if (tit == perTile_.end() || c->slotIdx >= tit->second.slots.size()) continue;
      if (c->dist2 < nearestDist2) nearestDist2 = c->dist2;
      ParkedSlot& sl = tit->second.slots[c->slotIdx];
      paintCol.setHex(sl.paintHex);
      for (size_t pi = 0; pi < pool.meshes.size(); pi++) {
        InstancedMesh& pm = *pool.meshes[pi];
        pm.setMatrixAt(instIdx, sl.baseMat);
        if (pool.tplParts[pi].isPaint) pm.setColorAt(instIdx, paintCol);
      }
      if (!sl.hidden && sl.meshIdx < tit->second.meshes.size()) {
        InstancedMesh& proc = *tit->second.meshes[sl.meshIdx];
        proc.setMatrixAt(sl.instIdx, zeroMat);
        dirtyProc_.push_back(&proc);
        sl.hidden = true;
        hiddenSlots_.push_back({*c->tileKey, c->slotIdx});
      }
      instIdx++;
    }
    const bool nearShadow = nearestDist2 <= EXP_PARKED_SHADOW_RADIUS * EXP_PARKED_SHADOW_RADIUS;
    for (size_t pi = 0; pi < pool.meshes.size(); pi++) {
      InstancedMesh& pm = *pool.meshes[pi];
      pm.count = instIdx;
      pm.visible = instIdx > 0;
      pm.castShadow = pool.tplParts[pi].castShadow && nearShadow;
      if (instIdx > 0) {
        pm.instanceMatrix->needsUpdate();
        if (pool.tplParts[pi].isPaint && pm.instanceColor) pm.instanceColor->needsUpdate();
        pm.computeBoundingSphere();
      }
    }
    shown += static_cast<size_t>(instIdx);
  }

  std::sort(dirtyProc_.begin(), dirtyProc_.end());
  dirtyProc_.erase(std::unique(dirtyProc_.begin(), dirtyProc_.end()), dirtyProc_.end());
  for (InstancedMesh* im : dirtyProc_) im->instanceMatrix->needsUpdate();
  dirtyProc_.clear();

  expShownCount_ = shown;
  expWasEnabled_ = true;
  builtTileRev_ = tileRev_;
  builtStreamVer_ = stream.version();
  builtX_ = x;
  builtZ_ = z;
}

}  // namespace fs
