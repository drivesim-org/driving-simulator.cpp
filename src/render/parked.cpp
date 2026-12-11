// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/parked.ts @ v1.7.7
#include "render/parked.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <unordered_set>

#include "engine/geometries.h"
#include "render/expvehicle.h"
#include "render/tiles.h"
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

constexpr size_t MAX_EXP_PARKED = 24;
constexpr double EXP_PARKED_RADIUS = 115.0;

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

ParkedCarRenderer::~ParkedCarRenderer() = default;

size_t ParkedCarRenderer::expShown() const {
  size_t n = 0;
  for (const auto& [k, ep] : expActive_)
    if (ep.rig && ep.rig->active()) n++;
  return n;
}

void ParkedCarRenderer::restoreAllExp() {
  if (expActive_.empty()) return;
  for (auto& [key, ep] : expActive_) {
    if (ep.rig && ep.rig->holder->parent == expGroup.get()) expGroup->remove(ep.rig->holder);
    auto it = perTile_.find(ep.tileKey);
    if (it != perTile_.end() && ep.slotIdx < it->second.slots.size()) {
      ParkedSlot& sl = it->second.slots[ep.slotIdx];
      if (sl.hidden && sl.meshIdx < it->second.meshes.size()) {
        it->second.meshes[sl.meshIdx]->setMatrixAt(sl.instIdx, sl.baseMat);
        it->second.meshes[sl.meshIdx]->instanceMatrix->needsUpdate();
        sl.hidden = false;
      }
    }
  }
  expActive_.clear();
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
      mesh->setColorAt(static_cast<int>(i), col.setHex(PARKED_COLOURS[static_cast<size_t>(c.colour) % std::size(PARKED_COLOURS)]));
      ParkedSlot slot;
      slot.x = c.x;
      slot.y = c.y;
      slot.z = c.z;
      slot.yaw = c.yaw;
      slot.model = c.model;
      slot.colour = c.colour;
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
}

void ParkedCarRenderer::remove(const LoadedTile& tile) {
  for (auto it = expActive_.begin(); it != expActive_.end();) {
    if (it->second.tileKey == tile.key) {
      if (it->second.rig && it->second.rig->holder->parent == expGroup.get()) expGroup->remove(it->second.rig->holder);
      it = expActive_.erase(it);
    } else {
      ++it;
    }
  }
  auto p = perTile_.find(tile.key);
  if (p == perTile_.end()) return;
  for (const auto& m : p->second.meshes) m->dispose();
  perTile_.erase(p);
}

void ParkedCarRenderer::update(double x, double z) {
  for (auto& entry : perTile_) {
    TileCars& p = entry.second;
    const bool near = detail && std::hypot(p.cx - x, p.cz - z) < 380;
    for (size_t i = 0; i < p.meshes.size(); i++) {
      const size_t kind = static_cast<size_t>(p.kinds[i]);
      const GeometryPtr& geo = near ? detailed_[kind] : simple_[kind];
      if (p.meshes[i]->geometry != geo) p.meshes[i]->geometry = geo;
    }
  }
  // 2.7.2: Stream and display real 3D Blender vehicles for nearby parked cars when experimentalModels is enabled
  if (!expvehicle::enabled()) {
    restoreAllExp();
    return;
  }
  struct Cand {
    double dist = 0;
    const std::string* tileKey = nullptr;
    size_t slotIdx = 0;
  };
  std::vector<Cand> cands;
  for (const auto& [tkey, tc] : perTile_) {
    if (std::hypot(tc.cx - x, tc.cz - z) > EXP_PARKED_RADIUS + 420.0) continue;
    for (size_t si = 0; si < tc.slots.size(); si++) {
      const ParkedSlot& sl = tc.slots[si];
      const double d = std::hypot(sl.x - x, sl.z - z);
      if (d <= EXP_PARKED_RADIUS) cands.push_back({d, &tkey, si});
    }
  }
  if (cands.size() > MAX_EXP_PARKED) {
    std::nth_element(cands.begin(), cands.begin() + MAX_EXP_PARKED, cands.end(), [](const Cand& a, const Cand& b) { return a.dist < b.dist; });
    cands.resize(MAX_EXP_PARKED);
  }
  std::unordered_set<std::string> wanted;
  wanted.reserve(cands.size() * 2 + 1);
  const auto slotKey = [](const std::string& tk, size_t si) { return tk + "#" + std::to_string(si); };
  for (const Cand& c : cands) wanted.insert(slotKey(*c.tileKey, c.slotIdx));

  std::unordered_set<InstancedMesh*> dirtyMeshes;
  for (auto it = expActive_.begin(); it != expActive_.end();) {
    if (wanted.count(it->first)) {
      ++it;
      continue;
    }
    if (it->second.rig && it->second.rig->holder->parent == expGroup.get()) expGroup->remove(it->second.rig->holder);
    auto tit = perTile_.find(it->second.tileKey);
    if (tit != perTile_.end() && it->second.slotIdx < tit->second.slots.size()) {
      ParkedSlot& sl = tit->second.slots[it->second.slotIdx];
      if (sl.hidden && sl.meshIdx < tit->second.meshes.size()) {
        InstancedMesh& im = *tit->second.meshes[sl.meshIdx];
        im.setMatrixAt(sl.instIdx, sl.baseMat);
        dirtyMeshes.insert(&im);
        sl.hidden = false;
      }
    }
    it = expActive_.erase(it);
  }

  const Matrix4 zeroMat = Matrix4().makeScale(0, 0, 0);
  for (const Cand& c : cands) {
    const std::string k = slotKey(*c.tileKey, c.slotIdx);
    auto tit = perTile_.find(*c.tileKey);
    if (tit == perTile_.end() || c.slotIdx >= tit->second.slots.size()) continue;
    ParkedSlot& sl = tit->second.slots[c.slotIdx];
    auto it = expActive_.find(k);
    if (it == expActive_.end()) {
      ExpParked ep;
      ep.tileKey = *c.tileKey;
      ep.slotIdx = c.slotIdx;
      ep.assetId = parkedAssetId(sl.model, sl.x, sl.z);
      ep.paintHex = static_cast<int>(PARKED_COLOURS[static_cast<size_t>(sl.colour) % std::size(PARKED_COLOURS)]);
      ep.rig = std::make_unique<ExpVehicleRig>();
      ep.rig->holder->position.set(sl.x, sl.y, sl.z);
      ep.rig->holder->rotation.set(0, sl.yaw, 0);
      it = expActive_.emplace(k, std::move(ep)).first;
    }
    ExpParked& ep = it->second;
    const bool ok = ep.rig->sync(ep.assetId, VehicleStream::pickLod(c.dist, false), ep.paintHex);
    if (ok) {
      if (ep.rig->holder->parent != expGroup.get()) expGroup->add(ep.rig->holder);
      if (!sl.hidden && sl.meshIdx < tit->second.meshes.size()) {
        InstancedMesh& im = *tit->second.meshes[sl.meshIdx];
        im.setMatrixAt(sl.instIdx, zeroMat);
        dirtyMeshes.insert(&im);
        sl.hidden = true;
      }
    }
  }
  for (InstancedMesh* im : dirtyMeshes) im->instanceMatrix->needsUpdate();
}

}  // namespace fs
