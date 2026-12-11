// SPDX-License-Identifier: AGPL-3.0-only
#include "render/damage.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

#include "core/geom.h"
#include "engine/geometries.h"
#include "platform/canvas.h"
#include "render/car.h"
#include "render/expvehicle.h"
#include "render/fleet.h"
#include "render/skinmat.h"

namespace fs {

namespace {

double rand01(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return static_cast<double>(s & 0x00ffffffu) / static_cast<double>(0x01000000u);
}

double randSym(uint32_t& s) { return rand01(s) * 2.0 - 1.0; }

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

std::string lowerStr(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool containsAny(const std::string& lo, std::initializer_list<const char*> keys) {
  for (const char* k : keys)
    if (lo.find(k) != std::string::npos) return true;
  return false;
}

/** Spiderweb cracks on laminated windshield glass (procedural alpha texture). */
TexturePtr shatterTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  Canvas cv(256, 256);
  Ctx2D g = cv.getContext2D();
  g.clearRect(0, 0, 256, 256);
  const double cx = 112.0, cy = 136.0;

  CanvasGradient core = g.createRadialGradient(cx, cy, 2.0, cx, cy, 34.0);
  core.addColorStop(0.0, "rgba(240, 248, 255, 0.78)");
  core.addColorStop(0.45, "rgba(220, 236, 248, 0.32)");
  core.addColorStop(1.0, "rgba(220, 236, 248, 0.0)");
  g.fillStyle(core);
  g.beginPath();
  g.arc(cx, cy, 34.0, 0, PI * 2.0);
  g.fill();

  g.strokeStyle("rgba(238, 247, 255, 0.94)");
  g.lineWidth(2.0);
  for (int i = 0; i < 22; i++) {
    const double a = (static_cast<double>(i) / 22.0) * 2.0 * PI + (i % 3) * 0.05;
    g.beginPath();
    g.moveTo(cx, cy);
    const double r1 = 36.0 + (i % 4) * 14.0;
    const double r2 = 128.0 + (i % 5) * 18.0;
    g.lineTo(cx + std::cos(a + 0.05) * r1, cy + std::sin(a + 0.05) * r1);
    g.lineTo(cx + std::cos(a - 0.04) * r2, cy + std::sin(a - 0.04) * r2);
    g.stroke();
  }
  g.lineWidth(1.35);
  for (const double rad : {18.0, 36.0, 62.0, 92.0, 122.0}) {
    g.beginPath();
    for (int j = 0; j <= 20; j++) {
      const double a = (static_cast<double>(j) / 20.0) * 2.0 * PI;
      const double rr = rad * (0.90 + 0.16 * std::sin(j * 2.3 + rad * 0.1));
      const double px = cx + std::cos(a) * rr;
      const double py = cy + std::sin(a) * rr;
      if (j == 0) g.moveTo(px, py);
      else g.lineTo(px, py);
    }
    g.stroke();
  }
  tex = canvasTexture(cv);
  tex->srgb = true;
  return tex;
}

/** Elongated glowing spark streak texture (white-yellow core + orange halo, smooth fade to 0 at edges). */
TexturePtr sparkStreakTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int W = 64, H = 32;
  std::vector<uint8_t> px(W * H * 4, 0);
  for (int y = 0; y < H; y++) {
    const double v = (y + 0.5) / H * 2.0 - 1.0;
    for (int x = 0; x < W; x++) {
      const double u = (x + 0.5) / W;
      const double along = (u < 0.82) ? std::pow(u / 0.82, 1.35) : std::pow((1.0 - u) / 0.18, 0.75);
      const double across = std::exp(-v * v * 7.5);
      const double halo = std::pow(std::max(0.0, 1.0 - std::abs(v)), 2.4) * 0.55;
      const double core = std::exp(-v * v * 28.0) * std::pow(along, 0.8);
      const double intensity = std::clamp(along * (across + halo), 0.0, 1.0);
      const double r = 1.0;
      const double g = std::clamp(0.45 + 0.55 * core + 0.25 * across, 0.0, 1.0);
      const double b = std::clamp(0.08 + 0.88 * core, 0.0, 1.0);
      const size_t idx = static_cast<size_t>((y * W + x) * 4);
      px[idx + 0] = static_cast<uint8_t>(std::lround(r * 255.0));
      px[idx + 1] = static_cast<uint8_t>(std::lround(g * 255.0));
      px[idx + 2] = static_cast<uint8_t>(std::lround(b * 255.0));
      px[idx + 3] = static_cast<uint8_t>(std::lround(intensity * 255.0));
    }
  }
  tex = dataTexture(std::move(px), W, H);
  tex->srgb = true;
  tex->minFilter = Filter::Linear;
  tex->magFilter = Filter::Linear;
  tex->needsUpdate();
  return tex;
}

/** Soft radial steam/smoke cloud texture for billboard sprites (no hard edges or square borders). */
TexturePtr smokeCloudTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 128;
  std::vector<uint8_t> px(S * S * 4, 0);
  struct Lobe { double x, y, r, w; };
  const Lobe lobes[5] = {
      {0.00, 0.02, 0.56, 0.82},
      {-0.22, -0.10, 0.42, 0.55},
      {0.24, -0.06, 0.40, 0.52},
      {-0.10, 0.22, 0.38, 0.48},
      {0.16, 0.18, 0.36, 0.45},
  };
  for (int y = 0; y < S; y++) {
    const double ny = (y + 0.5) / S * 2.0 - 1.0;
    for (int x = 0; x < S; x++) {
      const double nx = (x + 0.5) / S * 2.0 - 1.0;
      const double rad = std::hypot(nx, ny);
      const double edgeMask = std::clamp(1.0 - std::pow(rad / 0.96, 3.0), 0.0, 1.0);
      double d = 0.0;
      for (const Lobe& lb : lobes) {
        const double lr = std::hypot(nx - lb.x, ny - lb.y) / lb.r;
        if (lr < 1.0) {
          const double t = 1.0 - lr * lr;
          d += lb.w * t * t;
        }
      }
      const double a = std::clamp(d * edgeMask, 0.0, 1.0);
      const double shade = std::clamp(0.84 - ny * 0.14 + d * 0.08, 0.65, 1.0);
      const uint8_t c = static_cast<uint8_t>(std::lround(shade * 255.0));
      const size_t idx = static_cast<size_t>((y * S + x) * 4);
      px[idx + 0] = c;
      px[idx + 1] = c;
      px[idx + 2] = c;
      px[idx + 3] = static_cast<uint8_t>(std::lround(a * 255.0));
    }
  }
  tex = dataTexture(std::move(px), S, S);
  tex->srgb = true;
  tex->minFilter = Filter::Linear;
  tex->magFilter = Filter::Linear;
  tex->needsUpdate();
  return tex;
}

/** Droplet splash texture for bursting barrels or ruptured radiators. */
TexturePtr splashDropTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 64;
  std::vector<uint8_t> px(S * S * 4, 0);
  for (int y = 0; y < S; y++) {
    const double ny = (y + 0.5) / S * 2.0 - 1.0;
    for (int x = 0; x < S; x++) {
      const double nx = (x + 0.5) / S * 2.0 - 1.0;
      const double r = std::hypot(nx, ny);
      const double a = std::clamp(std::pow(std::max(0.0, 1.0 - r), 1.65) * 1.15, 0.0, 1.0);
      const double sheen = std::exp(-std::hypot(nx + 0.25, ny + 0.25) * 4.5) * 0.35;
      const uint8_t c = static_cast<uint8_t>(std::lround(std::clamp(0.85 + sheen, 0.0, 1.0) * 255.0));
      const size_t idx = static_cast<size_t>((y * S + x) * 4);
      px[idx + 0] = c;
      px[idx + 1] = c;
      px[idx + 2] = c;
      px[idx + 3] = static_cast<uint8_t>(std::lround(a * 255.0));
    }
  }
  tex = dataTexture(std::move(px), S, S);
  tex->srgb = true;
  tex->minFilter = Filter::Linear;
  tex->magFilter = Filter::Linear;
  tex->needsUpdate();
  return tex;
}

/** Organic asymmetric glossy fluid puddle texture (4 variants with small edge droplets). */
TexturePtr puddleTexture(int variant) {
  static std::array<TexturePtr, 4> cache;
  const size_t vIdx = static_cast<size_t>(variant & 3);
  if (cache[vIdx]) return cache[vIdx];

  constexpr int S = 128;
  std::vector<uint8_t> px(S * S * 4, 0);
  const double p1 = 0.9 + vIdx * 1.37;
  const double p2 = 2.1 + vIdx * 0.89;
  const double p3 = 0.4 + vIdx * 2.11;
  struct Drop { double x, y, r; };
  const Drop drops[3] = {
      {std::cos(p1) * 0.72, std::sin(p1) * 0.70, 0.11},
      {std::cos(p2 + 2.2) * 0.76, std::sin(p2 + 2.2) * 0.68, 0.085},
      {std::cos(p3 + 4.4) * 0.68, std::sin(p3 + 4.4) * 0.74, 0.075},
  };
  for (int y = 0; y < S; y++) {
    const double ny = (y + 0.5) / S * 2.0 - 1.0;
    for (int x = 0; x < S; x++) {
      const double nx = (x + 0.5) / S * 2.0 - 1.0;
      const double ang = std::atan2(ny, nx);
      const double rad = std::hypot(nx, ny);
      const double edgeR = 0.58 + 0.13 * std::sin(2.0 * ang + p1) + 0.085 * std::cos(3.0 * ang + p2) +
                           0.055 * std::sin(5.0 * ang + p3) + 0.03 * std::cos(7.0 * ang - p1);
      double a = 0.0;
      if (rad < edgeR) {
        a = std::clamp((edgeR - rad) / 0.075, 0.0, 1.0);
        a = a * a * (3.0 - 2.0 * a);
      }
      for (const Drop& dr : drops) {
        const double drd = std::hypot(nx - dr.x, ny - dr.y);
        if (drd < dr.r) {
          double da = std::clamp((dr.r - drd) / 0.032, 0.0, 1.0);
          a = std::max(a, da * da * (3.0 - 2.0 * da));
        }
      }
      const double depth = std::clamp(1.0 - (rad / std::max(0.1, edgeR)), 0.0, 1.0);
      const double rimGlint = (rad > edgeR - 0.08 && rad < edgeR) ? 0.14 : 0.0;
      const double shade = std::clamp(0.70 + (1.0 - depth) * 0.22 + rimGlint, 0.0, 1.0);
      const uint8_t c = static_cast<uint8_t>(std::lround(shade * 255.0));
      const size_t idx = static_cast<size_t>((y * S + x) * 4);
      px[idx + 0] = c;
      px[idx + 1] = c;
      px[idx + 2] = c;
      px[idx + 3] = static_cast<uint8_t>(std::lround(a * 255.0));
    }
  }
  auto tex = dataTexture(std::move(px), S, S);
  tex->srgb = true;
  tex->minFilter = Filter::Linear;
  tex->magFilter = Filter::Linear;
  tex->needsUpdate();
  cache[vIdx] = tex;
  return tex;
}

/** Crossed pair of quads stretched along local +Z for a spark streak (visible from any camera angle). */
GeometryPtr sparkStreakGeometry() {
  static GeometryPtr geo;
  if (geo) return geo;
  constexpr float hw = 0.028f;
  constexpr float z0 = -0.65f, z1 = 0.35f;
  std::vector<float> pos = {
      -hw, 0.0f, z0,  hw, 0.0f, z0,  -hw, 0.0f, z1,  hw, 0.0f, z1,
      0.0f, -hw, z0,  0.0f, hw, z0,  0.0f, -hw, z1,  0.0f, hw, z1,
  };
  std::vector<float> uv = {
      0.0f, 0.0f,  0.0f, 1.0f,  1.0f, 0.0f,  1.0f, 1.0f,
      0.0f, 0.0f,  0.0f, 1.0f,  1.0f, 0.0f,  1.0f, 1.0f,
  };
  std::vector<uint32_t> idx = {
      0, 2, 1,  1, 2, 3,
      4, 6, 5,  5, 6, 7,
  };
  geo = make<BufferGeometry>();
  geo->setAttribute("position", attr(std::move(pos), 3));
  geo->setAttribute("uv", attr(std::move(uv), 2));
  geo->setIndex(idx);
  geo->computeBoundingSphere();
  return geo;
}

/** Crumpled sheet-metal panel for procedural fallback debris. */
GeometryPtr buildCrumpledPanelGeometry(const Vector3& dims, uint32_t& rng) {
  auto geo = boxGeometry(dims.x, dims.y, dims.z, 5, 2, 4);
  AttrPtr pos = geo->getAttribute("position");
  if (pos) {
    const double ph1 = rand01(rng) * 6.28;
    const double ph2 = rand01(rng) * 6.28;
    const double bend = 0.07 + rand01(rng) * 0.06;
    for (size_t i = 0; i < pos->count(); i++) {
      double x = pos->getX(i), y = pos->getY(i), z = pos->getZ(i);
      const double crease = std::sin(x * 8.5 + ph1) * std::cos(z * 7.2 + ph2) * 0.032;
      const double arch = (x * x + z * z) * bend;
      y += crease + arch * 0.45;
      x += std::sin(z * 6.0 + ph2) * 0.018;
      pos->setXYZ(i, x, y, z);
    }
    pos->needsUpdate();
    geo->computeVertexNormals();
    geo->computeBoundingSphere();
  }
  return geo;
}

/** Detailed fallback 5-spoke wheel for procedural vehicles without an active GLB. */
std::shared_ptr<Group> buildDetailedWheelFallback(double radius) {
  auto g = make<Group>();
  static MaterialPtr tyreMat = skinmat::make({.color = Color(0x1b1d21)}, [] {
    skinmat::Maps m;
    m.roughness = 0.88;
    m.metallic = 0.0;
    m.allowNoMap = true;
    return m;
  });
  static MaterialPtr rimMat = skinmat::make({.color = Color(0xbcc4cc)}, [] {
    skinmat::Maps m;
    m.roughness = 0.28;
    m.metallic = 0.85;
    m.allowNoMap = true;
    return m;
  });
  static MaterialPtr hubMat = lambert({.color = Color(0x282c32)});

  const double r = std::clamp(radius, 0.24, 0.56);
  const double w = r * 0.68;
  auto tyre = make<Mesh>(cylinderGeometry(r, r, w, 20)->rotateZ(PI / 2).shared_from_this(), tyreMat);
  tyre->castShadow = true;
  auto barrel = make<Mesh>(cylinderGeometry(r * 0.64, r * 0.64, w * 1.03, 18)->rotateZ(PI / 2).shared_from_this(), hubMat);
  auto rimLip = make<Mesh>(torusGeometry(r * 0.62, r * 0.045, 8, 20)->rotateY(PI / 2).shared_from_this(), rimMat);
  rimLip->position.x = w * 0.44;
  auto rimLipIn = make<Mesh>(torusGeometry(r * 0.62, r * 0.045, 8, 20)->rotateY(PI / 2).shared_from_this(), rimMat);
  rimLipIn->position.x = -w * 0.44;
  auto cap = make<Mesh>(cylinderGeometry(r * 0.16, r * 0.16, w * 1.06, 12)->rotateZ(PI / 2).shared_from_this(), rimMat);
  g->add(tyre, barrel, rimLip, rimLipIn, cap);

  for (int s = 0; s < 5; s++) {
    const double a = (static_cast<double>(s) / 5.0) * 2.0 * PI;
    auto spoke = make<Mesh>(boxGeometry(w * 0.08, r * 0.50, r * 0.11), rimMat);
    spoke->position.set(w * 0.40, std::cos(a) * r * 0.34, std::sin(a) * r * 0.34);
    spoke->rotation.x = a;
    g->add(spoke);
  }
  return g;
}

bool skipMeshForDeform(const Object3D& obj) {
  const std::string lo = lowerStr(obj.name);
  return containsAny(lo, {"wheel", "tyre", "tire", "mirror", "screen", "dial", "gauge", "cluster", "crew",
                          "internals", "crack", "dual:", "steering", "tuning:", "damage:", "lamp_overlay",
                          "exp_lamp_overlays", "hazard_button", "engine_", "clutch_", "synchro_", "spare_wheel",
                          "piston_", "camshaft_", "crankshaft_"});
}

bool materialAllowsScuff(const Material* m) {
  if (!m) return false;
  if (m->transparent || m->opacity < 0.95) return false;
  const std::string lo = lowerStr(m->name);
  return !containsAny(lo, {"glass", "window", "lens", "headlight", "taillight", "brakelight", "blinker",
                           "indicator", "screen", "cluster", "gauge", "mirror", "beacon", "decal", "lamp",
                           "engine_cover", "coolant", "tank_translucent", "cap_", "dipstick", "wire_"});
}

bool isEngineCoreMaterial(const Material* m) {
  if (!m) return false;
  const std::string lo = lowerStr(m->name);
  return containsAny(lo, {"cast_iron_block", "engine_cover", "exhaust_cast_iron", "exhaust_steel", "dipstick",
                          "coolant_g12", "tank_translucent", "cap_yellow", "cap_blue", "cap_green",
                          "synchro_bronze", "wire_red", "heat_shield", "hdpe_tank", "machined_steel", "copper"});
}

/** Compliance scale preserves crisp solid TDI engines while keeping welded chassis/underbody locked to body shell! */
double materialSkinCompliance(const Material* m) {
  if (!m) return 1.0;
  if (isEngineCoreMaterial(m)) return 0.16;
  const std::string lo = lowerStr(m->name);
  if (containsAny(lo, {"chassis_black", "underbody_coating", "forged_steel", "cast_aluminum", "machined_aluminum"})) {
    return 0.98;
  }
  return 1.0;
}

bool rigHasModelledEngine(const ExpVehicleRig* rig) {
  if (!rig || !rig->active()) return false;
  if (rig->node("Hood_Pivot") || rig->node("Hood") || rig->node("Bonnet_Pivot") || rig->node("Bonnet")) return true;
  const std::string aid = lowerStr(rig->assetId());
  if (containsAny(aid, {"passat", "golf", "bora", "a3", "a4", "astra", "corsa", "e38", "e39", "lupo", "omega",
                        "polo", "sharan", "t4", "vectra", "w140", "w202", "w210", "zafira", "box_truck",
                        "semi_tractor", "sprinter", "kastenwagen", "em_", "bus_", "tractor", "forklift"})) {
    return true;
  }
  bool found = false;
  rig->holder->traverse([&](Object3D& o) {
    if (found) return;
    const std::string lo = lowerStr(o.name);
    if (lo.find("engine_") != std::string::npos &&
        lo.find("enginehood") == std::string::npos &&
        lo.find("enginelid") == std::string::npos) {
      found = true;
      return;
    }
    if (o.type == ObjectType::Mesh) {
      const auto& m = static_cast<const Mesh&>(o);
      if (m.material && containsAny(lowerStr(m.material->name), {"engine", "tdi", "valve_cover", "alternator"})) {
        found = true;
      }
    }
  });
  return found;
}

std::shared_ptr<Group> findGlbPartNode(const ExpVehicleRig* rig, const std::string& part) {
  if (!rig || !rig->active()) return nullptr;
  const std::string lo = lowerStr(part);
  auto tryNames = [&](std::initializer_list<const char*> names) -> std::shared_ptr<Group> {
    for (const char* n : names) {
      if (auto g = rig->node(n)) return g;
    }
    return nullptr;
  };
  if (lo == "hood") return tryNames({"Hood", "Hood_Pivot", "Bonnet", "Bonnet_Pivot"});
  if (lo == "door_fl") return tryNames({"Door_FL", "Door_FL_Pivot"});
  if (lo == "door_fr") return tryNames({"Door_FR", "Door_FR_Pivot"});
  if (lo == "door_rl") return tryNames({"Door_RL", "Door_RL_Pivot"});
  if (lo == "door_rr") return tryNames({"Door_RR", "Door_RR_Pivot"});
  if (lo == "trunk") return tryNames({"Trunk", "Trunk_Pivot", "Trunk_Lid_Pivot", "TrunkLid_Pivot", "TrunkLid", "Tailgate_Pivot", "Boot_Pivot", "Boot", "Hatch", "Hatch_Pivot"});
  return rig->node(part);
}

ObjectPtr cloneGlbWheel(const ExpVehicleRig* rig, int corner) {
  if (!rig || !rig->active() || corner < 0 || corner >= 4) return nullptr;
  static const std::array<std::initializer_list<const char*>, 4> candidates = {{
      {"Wheel_Spin_FL", "Wheel_SpinPivot_FL", "Wheel_FL_Spin_Pivot", "Wheel_FL_Spin", "Wheel_Ax1_L_Spin", "Wheel_TR_FL_Spin", "Wheel_F_Spin", "Wheel_FL", "Wheel_L1"},
      {"Wheel_Spin_FR", "Wheel_SpinPivot_FR", "Wheel_FR_Spin_Pivot", "Wheel_FR_Spin", "Wheel_Ax1_R_Spin", "Wheel_TR_FR_Spin", "Wheel_FR", "Wheel_R1"},
      {"Wheel_Spin_RL", "Wheel_SpinPivot_RL", "Wheel_RL_Spin_Pivot", "Wheel_RL_Spin", "Wheel_Ax2_L_Spin", "Wheel_TR_RL_Spin", "Wheel_R_Spin", "Wheel_RL", "Wheel_RL1_Spin", "Wheel_L2"},
      {"Wheel_Spin_RR", "Wheel_SpinPivot_RR", "Wheel_RR_Spin_Pivot", "Wheel_RR_Spin", "Wheel_Ax2_R_Spin", "Wheel_TR_RR_Spin", "Wheel_RR", "Wheel_RR1_Spin", "Wheel_R2"},
  }};
  for (const char* name : candidates[static_cast<size_t>(corner)]) {
    if (ObjectPtr cloned = rig->cloneDetachedPart(name)) return cloned;
  }
  return nullptr;
}

bool computeNodeLocalBox(Object3D& obj, const Matrix4& invRoot, Vector3& outCenter, double& outRadius) {
  double x0 = 1e9, y0 = 1e9, z0 = 1e9;
  double x1 = -1e9, y1 = -1e9, z1 = -1e9;
  bool any = false;
  obj.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    auto& mesh = static_cast<Mesh&>(o);
    if (!mesh.geometry) return;
    AttrPtr pos = mesh.geometry->getAttribute("position");
    if (!pos || pos->count() == 0) return;
    Matrix4 rel;
    rel.multiplyMatrices(invRoot, mesh.matrixWorld);
    Vector3 v;
    for (size_t i = 0; i < pos->count(); i++) {
      v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(rel);
      x0 = std::min(x0, v.x);
      y0 = std::min(y0, v.y);
      z0 = std::min(z0, v.z);
      x1 = std::max(x1, v.x);
      y1 = std::max(y1, v.y);
      z1 = std::max(z1, v.z);
      any = true;
    }
  });
  if (!any) return false;
  outCenter.set((x0 + x1) * 0.5, (y0 + y1) * 0.5, (z0 + z1) * 0.5);
  outRadius = std::clamp(std::max({x1 - x0, y1 - y0, z1 - z0}) * 0.32, 0.14, 0.72);
  return true;
}

MaterialPtr cloneMatForScuff(const MaterialPtr& src) {
  if (!src) return nullptr;
  MaterialPtr m = src->clone();
  m->patch = src->patch;
  m->vertexColors = true;
  if (m->type == MaterialType::Phong) {
    m->shininess = std::max(m->shininess, 45.0);
  }
  m->needsUpdate();
  return m;
}

enum class MeshAffinity : uint8_t { General = 0, Hood = 1, Roof = 2, Trunk = 3, FrontBumper = 4, RearBumper = 5 };

MeshAffinity detectMeshAffinity(const Object3D& obj) {
  for (const Object3D* cur = &obj; cur != nullptr; cur = cur->parent) {
    const std::string lo = lowerStr(cur->name);
    if (containsAny(lo, {"hood", "bonnet"})) return MeshAffinity::Hood;
    if (containsAny(lo, {"roof_solid", "roof_interior", "roof_sign", "sunroof"})) return MeshAffinity::Roof;
    if (containsAny(lo, {"trunk_lid", "trunklid", "tailgate", "boot_pivot"})) return MeshAffinity::Trunk;
    if (containsAny(lo, {"front_license_plate", "frontbumper", "front_bumper"})) return MeshAffinity::FrontBumper;
    if (containsAny(lo, {"rearbumper", "rear_bumper"})) return MeshAffinity::RearBumper;
  }
  return MeshAffinity::General;
}

/** Disconnected triangle-island bumper classifier (Union-Find over quantized vertices + triangle edges). */
void classifyBumperIslands(const BufferGeometry& geom, const std::vector<Vector3>& restRoot,
                           double zFront, double zRear, double yMin, double skinScale, MeshAffinity aff,
                           std::vector<uint8_t>& outTag, bool& hasFront, bool& hasRear) {
  const size_t nv = restRoot.size();
  outTag.assign(nv, 0);
  hasFront = false;
  hasRear = false;

  if (aff == MeshAffinity::FrontBumper) {
    outTag.assign(nv, 1);
    hasFront = nv > 0;
    return;
  }
  if (aff == MeshAffinity::RearBumper) {
    outTag.assign(nv, 2);
    hasRear = nv > 0;
    return;
  }
  if (aff != MeshAffinity::General || skinScale < 0.85 || !geom.index || nv < 6) return;

  // Union-Find over mesh vertices merged across 2 mm quantized split-normal seams + triangle connectivity
  std::vector<uint32_t> parent(nv);
  for (size_t i = 0; i < nv; i++) parent[i] = static_cast<uint32_t>(i);
  auto find = [&](uint32_t x) {
    while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
    }
    return x;
  };
  auto unite = [&](uint32_t a, uint32_t b) {
    uint32_t ra = find(a), rb = find(b);
    if (ra != rb) parent[ra] = rb;
  };

  std::unordered_map<uint64_t, uint32_t> qmap;
  qmap.reserve(nv);
  for (size_t i = 0; i < nv; i++) {
    const int64_t qx = static_cast<int64_t>(std::llround(restRoot[i].x * 500.0)) + 500000;
    const int64_t qy = static_cast<int64_t>(std::llround(restRoot[i].y * 500.0)) + 500000;
    const int64_t qz = static_cast<int64_t>(std::llround(restRoot[i].z * 500.0)) + 500000;
    const uint64_t key = (static_cast<uint64_t>(qx & 0x1fffff) << 42) |
                         (static_cast<uint64_t>(qy & 0x1fffff) << 21) |
                         static_cast<uint64_t>(qz & 0x1fffff);
    auto [it, ins] = qmap.emplace(key, static_cast<uint32_t>(i));
    if (!ins) unite(static_cast<uint32_t>(i), it->second);
  }
  const AttrPtr idx = geom.index;
  for (size_t t = 0; t + 2 < idx->count(); t += 3) {
    const uint32_t a = static_cast<uint32_t>(idx->at(t));
    const uint32_t b = static_cast<uint32_t>(idx->at(t + 1));
    const uint32_t c = static_cast<uint32_t>(idx->at(t + 2));
    if (a < nv && b < nv && c < nv) {
      unite(a, b);
      unite(b, c);
    }
  }

  struct IslandBox {
    double x0 = 1e9, y0 = 1e9, z0 = 1e9;
    double x1 = -1e9, y1 = -1e9, z1 = -1e9;
    uint32_t count = 0;
  };
  std::unordered_map<uint32_t, IslandBox> boxes;
  for (size_t i = 0; i < nv; i++) {
    const uint32_t r = find(static_cast<uint32_t>(i));
    IslandBox& b = boxes[r];
    b.x0 = std::min(b.x0, restRoot[i].x);
    b.y0 = std::min(b.y0, restRoot[i].y);
    b.z0 = std::min(b.z0, restRoot[i].z);
    b.x1 = std::max(b.x1, restRoot[i].x);
    b.y1 = std::max(b.y1, restRoot[i].y);
    b.z1 = std::max(b.z1, restRoot[i].z);
    b.count++;
  }

  const double len = std::max(2.0, zRear - zFront);
  std::unordered_map<uint32_t, uint8_t> islandClass;
  for (const auto& [r, b] : boxes) {
    if (b.count < 12) continue;
    // Front bumper & lower grille/spoiler islands (cleanly excludes fenders whose y1 ~= 0.89 and upper grille whose y1 > 0.62)
    if (b.z1 < zFront + len * 0.36 && b.z0 < zFront + len * 0.10 && b.y1 < yMin + 0.59 && b.y0 < yMin + 0.45) {
      islandClass[r] = 1;
      hasFront = true;
    } else if (b.z0 > zRear - len * 0.36 && b.z1 > zRear - len * 0.10 && b.y1 < yMin + 0.61 && b.y0 < yMin + 0.48) {
      islandClass[r] = 2;
      hasRear = true;
    }
  }
  if (!hasFront && !hasRear) return;
  for (size_t i = 0; i < nv; i++) {
    auto it = islandClass.find(find(static_cast<uint32_t>(i)));
    if (it != islandClass.end()) outTag[i] = it->second;
  }
}

}  // namespace

VehicleDamageRig::VehicleDamageRig() { worldGroup->name = "damage:worldFx"; }

VehicleDamageRig::~VehicleDamageRig() { repair(); }

ExpVehicleRig* VehicleDamageRig::resolveExpRig() const {
  if (explicitExpRig_) return explicitExpRig_;
  if (auto* pc = dynamic_cast<PlayerCar*>(target_)) return pc->exterior.expRig();
  return nullptr;
}

PanelStage VehicleDamageRig::panelStage(PanelSlot slot) const {
  const int idx = static_cast<int>(slot);
  if (idx < 0 || idx >= static_cast<int>(PanelSlot::Count)) return PanelStage::Intact;
  return panels_[static_cast<size_t>(idx)].stage;
}

double VehicleDamageRig::panelHingeAngle(PanelSlot slot) const {
  const int idx = static_cast<int>(slot);
  if (idx < 0 || idx >= static_cast<int>(PanelSlot::Count)) return 0.0;
  return panels_[static_cast<size_t>(idx)].angle;
}

void VehicleDamageRig::attachTo(VehicleModel* model, double length, double width, double height) {
  repair();
  if (auto prevRoot = targetRoot_.lock()) {
    if (internals_) prevRoot->remove(internals_);
    if (crackOverlay_) prevRoot->remove(crackOverlay_);
  }
  target_ = model;
  explicitExpRig_ = nullptr;
  targetRoot_ = model ? model->root : std::shared_ptr<Group>();
  length_ = std::clamp(length, 2.8, 12.0);
  width_ = std::clamp(width, 1.3, 2.65);
  height_ = std::clamp(height, 1.1, 3.8);
  yMin_ = 0.0;
  zFront_ = -length_ * 0.5;
  zRear_ = length_ * 0.5;
  clearTracks();
  impactHistory_.clear();

  ExpVehicleRig* rig = resolveExpRig();
  lastExpActive_ = rig && rig->active();
  lastExpBuildId_ = lastExpActive_ ? rig->buildId() : 0;

  auto root = targetRoot_.lock();
  if (!root) return;
  buildInternals();
  root->add(internals_);
  root->add(crackOverlay_);
}

void VehicleDamageRig::attachToGroup(const std::shared_ptr<Group>& rootGroup, ExpVehicleRig* expRig,
                                     double length, double width, double height) {
  repair();
  if (auto prevRoot = targetRoot_.lock()) {
    if (internals_) prevRoot->remove(internals_);
    if (crackOverlay_) prevRoot->remove(crackOverlay_);
  }
  target_ = nullptr;
  explicitExpRig_ = expRig;
  targetRoot_ = rootGroup;
  length_ = std::clamp(length, 2.8, 12.0);
  width_ = std::clamp(width, 1.3, 2.65);
  height_ = std::clamp(height, 1.1, 3.8);
  yMin_ = 0.0;
  zFront_ = -length_ * 0.5;
  zRear_ = length_ * 0.5;
  clearTracks();
  impactHistory_.clear();

  ExpVehicleRig* rig = resolveExpRig();
  lastExpActive_ = rig && rig->active();
  lastExpBuildId_ = lastExpActive_ ? rig->buildId() : 0;

  if (!rootGroup) return;
  buildInternals();
  rootGroup->add(internals_);
  rootGroup->add(crackOverlay_);
}

void VehicleDamageRig::clearTracks() {
  for (MeshTrack& tr : tracks_) {
    auto m = tr.mesh.lock();
    if (tr.geom) {
      if (AttrPtr pos = tr.geom->getAttribute("position"); pos && tr.restPos && pos->length() == tr.restPos->length()) {
        for (size_t i = 0; i < pos->length(); i++) pos->put(i, tr.restPos->at(i));
        pos->needsUpdate();
      }
      if (AttrPtr nor = tr.geom->getAttribute("normal"); nor && tr.restNor && nor->length() == tr.restNor->length()) {
        for (size_t i = 0; i < nor->length(); i++) nor->put(i, tr.restNor->at(i));
        nor->needsUpdate();
      }
      if (tr.scuffReady) {
        if (tr.hadOrigColor && tr.restCol) {
          if (AttrPtr col = tr.geom->getAttribute("color"); col && col->length() == tr.restCol->length()) {
            for (size_t i = 0; i < col->length(); i++) col->put(i, tr.restCol->at(i));
            col->needsUpdate();
          }
        } else {
          tr.geom->deleteAttribute("color");
        }
      }
      tr.geom->computeBoundingSphere();
    }
    if (m && tr.scuffReady) {
      if (tr.origMat) m->material = tr.origMat;
      if (!tr.origMats.empty()) m->materials = tr.origMats;
    }
  }
  tracks_.clear();
  for (const RigidPartTrack& rp : rigidParts_) {
    if (auto o = rp.obj.lock()) {
      o->position.copy(rp.restPos);
      o->rotation.set(rp.restRot.x, rp.restRot.y, rp.restRot.z);
    }
  }
  rigidParts_.clear();
}

void VehicleDamageRig::syncTargetRig() {
  auto root = targetRoot_.lock();
  if (!root) return;
  ExpVehicleRig* rig = resolveExpRig();
  const bool expNow = rig && rig->active();
  const uint64_t bidNow = expNow ? rig->buildId() : 0;
  if (expNow == lastExpActive_ && bidNow == lastExpBuildId_) return;

  lastExpActive_ = expNow;
  lastExpBuildId_ = bidNow;

  // Save prior JBeam plastic state across LOD switch by re-capturing & re-skinning the new LOD
  if (internals_) root->remove(internals_);
  if (crackOverlay_) root->remove(crackOverlay_);
  buildInternals();
  root->add(internals_);
  root->add(crackOverlay_);

  clearTracks();
  captureDeformableMeshes();

  // Reapply any historical impacts cleanly if this LOD arrived after impacts occurred
  if (!impactHistory_.empty() && jbeam_.cascade().maxNodeDisp < 1e-4) {
    for (const LocalImpact& past : impactHistory_) {
      jbeam_.injectImpact(past);
    }
    for (int s = 0; s < 12; s++) jbeam_.step(0.02, 0.0);
  }
  if (jbeam_.cascade().maxNodeDisp > 1e-4) {
    updateDeformedMeshes(true);
    updateInternalsFromJBeam();
  }
  if (expNow && rig) {
    if (panels_[static_cast<size_t>(PanelSlot::Hood)].stage == PanelStage::Detached) rig->setPartDetached("hood", true);
    if (panels_[static_cast<size_t>(PanelSlot::Trunk)].stage == PanelStage::Detached) rig->setPartDetached("trunk", true);
    if (panels_[static_cast<size_t>(PanelSlot::DoorFL)].stage == PanelStage::Detached) rig->setPartDetached("door_fl", true);
    if (panels_[static_cast<size_t>(PanelSlot::DoorFR)].stage == PanelStage::Detached) rig->setPartDetached("door_fr", true);
    if (panels_[static_cast<size_t>(PanelSlot::DoorRL)].stage == PanelStage::Detached) rig->setPartDetached("door_rl", true);
    if (panels_[static_cast<size_t>(PanelSlot::DoorRR)].stage == PanelStage::Detached) rig->setPartDetached("door_rr", true);
  }
}

void VehicleDamageRig::buildInternals() {
  internals_ = make<Group>();
  internals_->name = "damage:internals";

  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();
  hasGlbEngine_ = expActive && rigHasModelledEngine(rig);

  Vector3 bMin, bMax;
  const bool hasGlbBounds = expActive && rig->localBounds(bMin, bMax);
  const double xMin = hasGlbBounds ? bMin.x : (-width_ * 0.5);
  const double xMax = hasGlbBounds ? bMax.x : (width_ * 0.5);
  const double zF = hasGlbBounds ? bMin.z : (-length_ * 0.5);
  const double zR = hasGlbBounds ? bMax.z : (length_ * 0.5);
  const double zMid = (zF + zR) * 0.5;
  const double len = hasGlbBounds ? std::clamp(zR - zF, 2.4, 12.0) : length_;
  const double wid = hasGlbBounds ? std::clamp(xMax - xMin, 1.3, 2.65) : width_;
  const double minY = hasGlbBounds ? std::max(0.0, bMin.y) : 0.0;
  const double hgt = hasGlbBounds ? std::clamp(bMax.y - bMin.y, 1.1, 3.8) : height_;
  const double hw = wid * 0.5;

  length_ = len;
  width_ = wid;
  height_ = hgt;
  yMin_ = minY;
  zFront_ = zF;
  zRear_ = zR;

  // Fit the 44-node, ~152-beam JBeam chassis cage cleanly to the exact vehicle local bounds!
  jbeam_.initBounds(xMin, xMax, minY, minY + hgt, zF, zR);

  static MaterialPtr steel = skinmat::make({.color = Color(0x545b64)}, [] {
    skinmat::Maps m;
    m.roughness = 0.45;
    m.metallic = 0.80;
    m.allowNoMap = true;
    return m;
  });
  static MaterialPtr darkMetal = skinmat::make({.color = Color(0x282b30)}, [] {
    skinmat::Maps m;
    m.roughness = 0.58;
    m.metallic = 0.65;
    m.allowNoMap = true;
    return m;
  });
  static MaterialPtr alu = skinmat::make({.color = Color(0xa2aab4)}, [] {
    skinmat::Maps m;
    m.roughness = 0.34;
    m.metallic = 0.88;
    m.allowNoMap = true;
    return m;
  });
  static MaterialPtr radCore = lambert({.color = Color(0x646c74)});
  static MaterialPtr coolantTankMat = lambert({.color = Color(0xd87c8a)});
  static MaterialPtr washerTankMat = lambert({.color = Color(0x4b93d6)});
  static MaterialPtr springMat = lambert({.color = Color(0xba2c2c)});

  // 1. Twin longitudinal frame rails beneath the floorpan (dynamically driven by JBeam nodes)
  const double railX = hw * 0.44;
  const double railY = minY + 0.30;
  const double railLen = std::max(1.6, len - 0.60);
  railLMesh_ = make<Mesh>(boxGeometry(0.08, 0.095, railLen), steel);
  railLMesh_->position.set(-railX, railY, zMid);
  railRMesh_ = make<Mesh>(boxGeometry(0.08, 0.095, railLen), steel);
  railRMesh_->position.set(railX, railY, zMid);
  internals_->add(railLMesh_, railRMesh_);

  // 2. Front aluminum and rear steel bumper crash beams + crash boxes (Pralldaempfer)
  frontBeamMesh_ = make<Mesh>(boxGeometry(wid * 0.68, 0.092, 0.068), alu);
  frontBeamMesh_->position.set(0, minY + 0.39, zF + 0.18);
  crashBoxLMesh_ = make<Mesh>(boxGeometry(0.086, 0.088, 0.18), darkMetal);
  crashBoxLMesh_->position.set(-railX, minY + 0.38, zF + 0.28);
  crashBoxRMesh_ = make<Mesh>(boxGeometry(0.086, 0.088, 0.18), darkMetal);
  crashBoxRMesh_->position.set(railX, minY + 0.38, zF + 0.28);
  rearBeamMesh_ = make<Mesh>(boxGeometry(wid * 0.66, 0.092, 0.065), steel);
  rearBeamMesh_->position.set(0, minY + 0.42, zR - 0.18);
  internals_->add(frontBeamMesh_, crashBoxLMesh_, crashBoxRMesh_, rearBeamMesh_);

  // 3. Cooling radiator + shroud + spinning electric fan (kept tucked cleanly below the hood line)
  const double radH = hasGlbEngine_ ? 0.25 : 0.30;
  const double radY = minY + (hasGlbEngine_ ? 0.43 : 0.48);
  const double radZ = zF + (hasGlbEngine_ ? 0.28 : 0.33);
  radMesh_ = make<Mesh>(boxGeometry(wid * 0.42, radH, 0.044), radCore);
  radMesh_->position.set(0, radY, radZ);
  internals_->add(radMesh_);

  fanBlade_ = make<Group>();
  fanBlade_->name = "internals:fan";
  fanBlade_->position.set(0.06, radY, radZ + 0.04);
  fanBlade_->add(make<Mesh>(cylinderGeometry(0.038, 0.038, 0.022, 10)->rotateX(PI / 2).shared_from_this(), darkMetal));
  for (int b = 0; b < 5; b++) {
    auto blade = make<Mesh>(boxGeometry(0.028, 0.10, 0.010), darkMetal);
    const double a = (static_cast<double>(b) / 5.0) * 2.0 * PI;
    blade->position.set(std::cos(a) * 0.066, std::sin(a) * 0.066, 0.0);
    blade->rotation.z = a;
    fanBlade_->add(blade);
  }
  internals_->add(fanBlade_);

  // 4. Engine block, valve cover, battery & reservoirs — ONLY when GLB lacks its own Engine_*
  if (!hasGlbEngine_) {
    auto block = make<Mesh>(boxGeometry(0.42, 0.36, 0.52), alu);
    block->position.set(0, minY + 0.48, zF + 0.80);
    auto valveCover = make<Mesh>(boxGeometry(0.36, 0.075, 0.46), darkMetal);
    valveCover->position.set(0, minY + 0.69, zF + 0.80);
    auto battery = make<Mesh>(boxGeometry(0.20, 0.17, 0.15), darkMetal);
    battery->position.set(-hw * 0.44, minY + 0.54, zF + 0.92);
    auto coolantTank = make<Mesh>(sphereGeometry(0.085, 10, 8), coolantTankMat);
    coolantTank->position.set(hw * 0.42, minY + 0.58, zF + 0.86);
    auto washerTank = make<Mesh>(boxGeometry(0.12, 0.17, 0.12), washerTankMat);
    washerTank->position.set(hw * 0.38, minY + 0.44, zF + 0.60);
    internals_->add(block, valveCover, battery, coolantTank, washerTank);
  }

  // 5. Four McPherson struts and lower control arms (anchored to GLB wheel hubs when available)
  const double wb = len * 0.58;
  for (int i = 0; i < 4; i++) {
    const double sx = (i % 2 == 0) ? -1.0 : 1.0;
    double sz = zMid + ((i < 2) ? -wb * 0.5 : wb * 0.5);
    double hubX = sx * hw * 0.72;
    double hubY = minY + 0.30;
    Vector3 wPos;
    double wRad = 0.32;
    if (expActive && rig->wheelLocalPos(i, wPos, wRad)) {
      sz = wPos.z;
      hubX = wPos.x * 0.78;
      hubY = std::max(0.24, wPos.y);
    }
    auto arm = make<Mesh>(boxGeometry(std::abs(hubX) * 0.56, 0.042, 0.12), steel);
    arm->position.set(hubX * 0.72, hubY - 0.04, sz);
    auto strut = make<Mesh>(cylinderGeometry(0.028, 0.032, 0.38, 8), springMat);
    strut->position.set(hubX * 0.92, hubY + 0.18, sz);
    strut->rotation.z = sx * 0.12;
    armMeshes_[static_cast<size_t>(i)] = arm;
    strutMeshes_[static_cast<size_t>(i)] = strut;
    armRestPos_[static_cast<size_t>(i)] = arm->position;
    strutRestPos_[static_cast<size_t>(i)] = strut->position;
    internals_->add(arm, strut);
  }

  // 6. Shattered windshield overlay (aligned to actual body bounds; tracks A-pillar collapse live)
  crackMat_ = lambert({.color = Color(0xffffff),
                       .map = shatterTexture(),
                       .transparent = true,
                       .opacity = 0.0,
                       .side = Side::Double,
                       .depthWrite = false,
                       .polygonOffset = true,
                       .polygonOffsetFactor = -2,
                       .polygonOffsetUnits = -4});
  const bool cabOverTruck = hgt > 2.15;
  const double winW = wid * (cabOverTruck ? 0.78 : 0.66);
  const double winH = cabOverTruck ? std::min(0.92, hgt * 0.32) : std::min(0.56, hgt * 0.36);
  crackOverlay_ = make<Mesh>(planeGeometry(winW, winH), crackMat_);
  crackOverlay_->name = "damage:windscreenCrack";
  crackRestPos_.set(0, minY + (cabOverTruck ? hgt * 0.66 : hgt * 0.77),
                    cabOverTruck ? (zF + 0.24) : (zF + len * 0.385));
  crackRestRotX_ = cabOverTruck ? -0.16 : -1.01;
  crackRestH_ = winH;
  crackOverlay_->position.copy(crackRestPos_);
  crackOverlay_->rotation.x = crackRestRotX_;
  crackOverlay_->visible = false;
  crackOverlay_->renderOrder = 5;
}

void VehicleDamageRig::updateInternalsFromJBeam() {
  if (!internals_) return;
  const Vector3 dBumpC = jbeam_.nodeDisplacement(JB_F_BUMP_C);
  const Vector3 dBumpL = jbeam_.nodeDisplacement(JB_F_BUMP_CL);
  const Vector3 dBumpR = jbeam_.nodeDisplacement(JB_F_BUMP_CR);
  const Vector3 dCoreC = jbeam_.nodeDisplacement(JB_F_CORE_C);
  const Vector3 dRailL = jbeam_.nodeDisplacement(JB_F_RAIL_L);
  const Vector3 dRailR = jbeam_.nodeDisplacement(JB_F_RAIL_R);
  const Vector3 dRearC = jbeam_.nodeDisplacement(JB_R_BUMP_C);

  const double hw = width_ * 0.5;
  const double railX = hw * 0.44;
  const double radY = yMin_ + (hasGlbEngine_ ? 0.43 : 0.48);
  const double radZ = zFront_ + (hasGlbEngine_ ? 0.28 : 0.33);

  // Move and yaw/pitch the exposed aluminum front crash bar, crash boxes & radiator with the buckled JBeam nose
  const JBeamChassis::PoleEnvelope& pole = jbeam_.poleEnvelope();
  if (frontBeamMesh_) {
    const double avgZ = (dBumpL.z + dBumpC.z + dBumpR.z) / 3.0;
    const double avgY = (dBumpL.y + dBumpC.y + dBumpR.y) / 3.0;
    const double yawSkew = std::clamp((dBumpR.z - dBumpL.z) * 0.75, -0.55, 0.55);
    // Keep straight internal crash bar cleanly recessed behind a narrow pole so it never clips through the pole cylinder
    const double beamZ = pole.active ? (pole.z + pole.radius + 0.08) : (zFront_ + 0.18 + avgZ + 0.04);
    frontBeamMesh_->position.set(dBumpC.x * 0.5, yMin_ + 0.39 + avgY * 0.6, beamZ);
    frontBeamMesh_->rotation.set(0.0, yawSkew, std::clamp((dBumpR.y - dBumpL.y) * 0.4, -0.35, 0.35));
    const double wrapNarrow = clamp01(std::max(0.0, dBumpC.z - 0.5 * (dBumpL.z + dBumpR.z)) * 0.9);
    frontBeamMesh_->scale.set(pole.active ? 0.55 : (1.0 - wrapNarrow * 0.28), 1.0, 1.0);
  }
  if (crashBoxLMesh_) {
    crashBoxLMesh_->position.set(-railX + dBumpL.x * 0.6, yMin_ + 0.38 + dBumpL.y * 0.6, zFront_ + 0.28 + dBumpL.z * 0.85 + 0.03);
    crashBoxLMesh_->scale.set(1.0, 1.0, std::clamp(1.0 - std::max(0.0, dBumpL.z - dRailL.z) * 1.4, 0.32, 1.0));
  }
  if (crashBoxRMesh_) {
    crashBoxRMesh_->position.set(railX + dBumpR.x * 0.6, yMin_ + 0.38 + dBumpR.y * 0.6, zFront_ + 0.28 + dBumpR.z * 0.85 + 0.03);
    crashBoxRMesh_->scale.set(1.0, 1.0, std::clamp(1.0 - std::max(0.0, dBumpR.z - dRailR.z) * 1.4, 0.32, 1.0));
  }
  if (radMesh_) {
    const double baseRZ = radZ + std::max(dCoreC.z, dBumpC.z * 0.85) + 0.04;
    const double rZ = pole.active ? std::max(baseRZ, pole.z + pole.radius + 0.10) : baseRZ;
    const double rYaw = std::clamp((dBumpR.z - dBumpL.z) * 0.65, -0.50, 0.50);
    radMesh_->position.set(dCoreC.x * 0.5, radY + dCoreC.y * 0.35, rZ);
    radMesh_->rotation.set(std::clamp(dCoreC.z * 0.6, -0.45, 0.45), rYaw, 0.0);
    if (fanBlade_) {
      fanBlade_->position.set(0.06 + dCoreC.x * 0.5, radY + dCoreC.y * 0.35, rZ + 0.04);
      fanBlade_->rotation.y = rYaw;
    }
  }
  if (railLMesh_) {
    const double pushL = std::max(0.0, dRailL.z);
    const double effFrontL = pole.active ? std::max(zFront_ + 0.30 + pushL, pole.z + pole.radius + 0.06) : (zFront_ + 0.30 + pushL);
    const double rearEnd = zRear_ - 0.30;
    const double newLen = std::max(0.45, rearEnd - effFrontL);
    const double restLen = std::max(1.6, length_ - 0.60);
    railLMesh_->position.set(-railX + dRailL.x * 0.35, yMin_ + 0.30 + dRailL.y * 0.25, 0.5 * (effFrontL + rearEnd));
    railLMesh_->scale.set(1.0, 1.0, std::clamp(newLen / restLen, 0.28, 1.0));
  }
  if (railRMesh_) {
    const double pushR = std::max(0.0, dRailR.z);
    const double effFrontR = pole.active ? std::max(zFront_ + 0.30 + pushR, pole.z + pole.radius + 0.06) : (zFront_ + 0.30 + pushR);
    const double rearEnd = zRear_ - 0.30;
    const double newLen = std::max(0.45, rearEnd - effFrontR);
    const double restLen = std::max(1.6, length_ - 0.60);
    railRMesh_->position.set(railX + dRailR.x * 0.35, yMin_ + 0.30 + dRailR.y * 0.25, 0.5 * (effFrontR + rearEnd));
    railRMesh_->scale.set(1.0, 1.0, std::clamp(newLen / restLen, 0.28, 1.0));
  }
  if (rearBeamMesh_) {
    rearBeamMesh_->position.set(dRearC.x * 0.5, yMin_ + 0.42 + dRearC.y * 0.5, zRear_ - 0.18 + dRearC.z - 0.03);
  }

  // Keep McPherson struts & lower control arms anchored inside the crushed wheel wells (never floating ahead of nose!)
  const int strutNodes[4] = {JB_F_STRUT_L, JB_F_STRUT_R, JB_R_STRUT_L, JB_R_STRUT_R};
  const int railNodes[4] = {JB_F_RAIL_L, JB_F_RAIL_R, JB_R_RAIL_L, JB_R_RAIL_R};
  const JBeamCascade& cas = jbeam_.cascade();
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    const double sx = (i % 2 == 0) ? -1.0 : 1.0;
    const Vector3 dS = jbeam_.nodeDisplacement(strutNodes[i]);
    const Vector3 dR = jbeam_.nodeDisplacement(railNodes[i]);
    if (armMeshes_[idx]) {
      armMeshes_[idx]->position.set(armRestPos_[idx].x + dR.x * 0.75,
                                    std::max(0.10, armRestPos_[idx].y + dR.y * 0.55),
                                    armRestPos_[idx].z + dR.z * 0.88);
      armMeshes_[idx]->rotation.set(std::clamp(dR.z * 0.25, -0.45, 0.45), cas.wheelToeRad[idx] * 0.65,
                                    cas.wheelCamberRad[idx] * 0.45);
    }
    if (strutMeshes_[idx]) {
      strutMeshes_[idx]->position.set(strutRestPos_[idx].x + dS.x * 0.75,
                                      std::max(0.18, strutRestPos_[idx].y + dS.y * 0.60),
                                      strutRestPos_[idx].z + (dS.z * 0.55 + dR.z * 0.45));
      strutMeshes_[idx]->rotation.set(std::clamp((dR.z - dS.z) * 0.65, -0.55, 0.55), 0.0,
                                      sx * 0.12 + cas.wheelCamberRad[idx] * 0.85);
    }
  }

  // Translate & pitch solid mechanical GLB subassemblies (1.9 TDI engine, clutch, steering column) rearward into crushed bay!
  for (const RigidPartTrack& rp : rigidParts_) {
    auto o = rp.obj.lock();
    if (!o) continue;
    const Vector3 d = jbeam_.nodeDisplacement(rp.driverNode);
    const double mag = d.length();
    if (mag <= rp.triggerDisp + 1e-5) {
      o->position.copy(rp.restPos);
      o->rotation.set(rp.restRot.x, rp.restRot.y, rp.restRot.z);
      continue;
    }
    const double eff = (mag - rp.triggerDisp) / std::max(1e-4, mag);
    double shiftX = d.x * rp.zScale * 0.65 * eff;
    double shiftY = d.y * rp.zScale * 0.45 * eff + std::max(0.0, d.z) * 0.08 * eff;
    double shiftZ = d.z * rp.zScale * eff;
    if (rp.poleAvoid && pole.active && pole.depth > 0.35) {
      // Push engine block, crankshaft, camshaft & TDI cover cleanly behind the penetrating steel pole shaft!
      const double minShiftZ = std::max(0.0, (pole.z + pole.radius + 0.14) - (zFront_ + 0.34));
      shiftZ = std::max(shiftZ, minShiftZ);
    }
    o->position.set(rp.restPos.x + shiftX, rp.restPos.y + shiftY, rp.restPos.z + shiftZ);
    if (std::abs(rp.restPos.z) > 0.2) {
      o->rotation.set(rp.restRot.x - std::clamp(shiftZ * rp.pitchScale, -0.22, 0.26),
                      rp.restRot.y + std::clamp(shiftX * 0.22, -0.22, 0.22),
                      rp.restRot.z + std::clamp(shiftX * 0.22, -0.20, 0.20));
    } else {
      // Root-pivoted compacted engine/crank meshes (restPos at origin): translate cleanly without lever-arm swing!
      o->rotation.set(rp.restRot.x, rp.restRot.y, rp.restRot.z);
    }
  }

  // Track shattered windshield spiderweb overlay dynamically onto deformed cowl & collapsed A-pillar roof header!
  if (crackOverlay_) {
    const Vector3 cowlRest = jbeam_.nodes()[JB_COWL_C].restPos;
    const Vector3 roofRest = jbeam_.nodes()[JB_ROOF_A_C].restPos;
    const Vector3 cowlPos = jbeam_.nodes()[JB_COWL_C].pos;
    const Vector3 roofPos = jbeam_.nodes()[JB_ROOF_A_C].pos;
    const double winMove = cowlPos.distanceTo(cowlRest) + roofPos.distanceTo(roofRest);
    if (winMove < 0.015) {
      crackOverlay_->position.copy(crackRestPos_);
      crackOverlay_->rotation.set(crackRestRotX_, 0.0, 0.0);
      crackOverlay_->scale.set(1.0, 1.0, 1.0);
    } else {
      const Vector3 dCowl = jbeam_.nodeDisplacement(JB_COWL_C);
      const Vector3 dRoof = jbeam_.nodeDisplacement(JB_ROOF_A_C);
      const double avgX = 0.5 * (dCowl.x + dRoof.x);
      const double avgY = 0.5 * (dCowl.y + dRoof.y);
      const double avgZ = 0.5 * (dCowl.z + dRoof.z);
      const double restSpan = std::max(0.25, roofRest.distanceTo(cowlRest));
      const double curSpan = std::max(0.14, roofPos.distanceTo(cowlPos));
      const double dy = roofPos.y - cowlPos.y;
      const double dz = roofPos.z - cowlPos.z;
      const double restAngle = std::atan2(roofRest.y - cowlRest.y, std::max(0.05, roofRest.z - cowlRest.z));
      const double curAngle = std::atan2(std::max(0.04, dy), std::max(0.05, dz));
      crackOverlay_->position.set(crackRestPos_.x + avgX,
                                  std::max(yMin_ + 0.52, crackRestPos_.y + avgY),
                                  crackRestPos_.z + avgZ);
      crackOverlay_->rotation.set(std::clamp(crackRestRotX_ - (restAngle - curAngle) * 0.85, -1.45, -0.25), 0.0, 0.0);
      crackOverlay_->scale.set(1.0, std::clamp(curSpan / restSpan, 0.42, 1.15), 1.0);
    }
  }
}

void VehicleDamageRig::captureDeformableMeshes() {
  auto root = targetRoot_.lock();
  if (!root) return;
  root->updateMatrixWorld(true);
  Matrix4 invRoot = root->matrixWorld.clone().invert();

  std::unordered_set<const Mesh*> already;
  for (const MeshTrack& tr : tracks_)
    if (auto sp = tr.mesh.lock()) already.insert(sp.get());
  std::unordered_set<const Object3D*> alreadyRigid;
  for (const RigidPartTrack& rp : rigidParts_)
    if (auto sp = rp.obj.lock()) alreadyRigid.insert(sp.get());

  ExpVehicleRig* rig = resolveExpRig();
  ObjectPtr startNode = (rig && rig->active()) ? ObjectPtr(rig->holder) : ObjectPtr(root);
  const auto& jNodes = jbeam_.nodes();

  std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& obj) {
    if (!obj || !obj->visible) return;
    // Capture rigid mechanical subassemblies (1.9 TDI engine, clutch, synchros, steering column) so they
    // shift cleanly back into the crushed firewall at 150-300 km/h instead of poking through the flattened nose!
    {
      const std::string lo = lowerStr(obj->name);
      const bool isEngineRoot =
          (lo.find("engine_") != std::string::npos && lo.find("enginehood") == std::string::npos &&
           lo.find("enginelid") == std::string::npos) ||
          lo.find("camshaft_") != std::string::npos || lo.find("crankshaft_") != std::string::npos ||
          lo.find("piston_") != std::string::npos;
      const bool isDrivetrainPart =
          (lo.find("clutch_") != std::string::npos || lo.find("synchro_") != std::string::npos);
      const bool isSteeringPart = (lo.find("steeringcolumn") != std::string::npos || lo.find("steeringwheel") != std::string::npos);
      if ((isEngineRoot || isDrivetrainPart || isSteeringPart) && !alreadyRigid.count(obj.get())) {
        RigidPartTrack rp;
        rp.obj = obj;
        rp.restPos.copy(obj->position);
        rp.restRot.set(obj->rotation.x, obj->rotation.y, obj->rotation.z);
        if (isSteeringPart) {
          rp.driverNode = JB_COWL_L;
          rp.zScale = 0.78;
          rp.pitchScale = 0.24;
          rp.triggerDisp = 0.24;
          rp.poleAvoid = false;
        } else {
          rp.driverNode = JB_F_ENG_C;
          rp.zScale = isEngineRoot ? 0.94 : 0.86;
          rp.pitchScale = isEngineRoot ? 0.20 : 0.14;
          rp.triggerDisp = 0.0;
          rp.poleAvoid = isEngineRoot;
        }
        rigidParts_.push_back(std::move(rp));
        alreadyRigid.insert(obj.get());
        return;  // do not traverse/soft-deform children of rigid mechanical subassembly!
      }
    }
    if (skipMeshForDeform(*obj)) return;
    if (obj->type == ObjectType::Mesh) {
      auto m = std::static_pointer_cast<Mesh>(obj);
      if (m && m->geometry && !already.count(m.get())) {
        const AttrPtr pos = m->geometry->getAttribute("position");
        if (pos && pos->count() >= 4 && pos->count() <= 120000) {
          GeometryPtr cloned = m->geometry->clone();
          AttrPtr cpos = cloned->getAttribute("position");
          AttrPtr cnor = cloned->getAttribute("normal");
          AttrPtr ccol = cloned->getAttribute("color");
          if (cpos) cpos->setDynamic();
          if (cnor) cnor->setDynamic();
          m->geometry = cloned;

          MeshTrack tr;
          tr.mesh = m;
          tr.geom = cloned;
          tr.restPos = cpos->clone();
          if (cnor) tr.restNor = cnor->clone();
          if (ccol) {
            tr.hadOrigColor = true;
            tr.restCol = ccol->clone();
          }
          if (m->material) {
            tr.allowScuff = materialAllowsScuff(m->material.get());
            tr.skinScale = materialSkinCompliance(m->material.get());
            tr.rigidEngineCore = isEngineCoreMaterial(m->material.get());
          } else if (!m->materials.empty()) {
            tr.allowScuff = false;
            double sMin = 1.0;
            bool anyCore = false;
            for (const MaterialPtr& gm : m->materials) {
              if (materialAllowsScuff(gm.get())) tr.allowScuff = true;
              if (isEngineCoreMaterial(gm.get())) anyCore = true;
              sMin = std::min(sMin, materialSkinCompliance(gm.get()));
            }
            tr.skinScale = sMin;
            tr.rigidEngineCore = anyCore;
          } else {
            tr.allowScuff = false;
          }
          tr.toRoot.multiplyMatrices(invRoot, m->matrixWorld);
          tr.fromRoot = tr.toRoot.clone().invert();

          const size_t nv = cpos->count();
          tr.restRoot.resize(nv);
          for (size_t i = 0; i < nv; i++) {
            tr.restRoot[i].set(tr.restPos->getX(i), tr.restPos->getY(i), tr.restPos->getZ(i)).applyMatrix4(tr.toRoot);
          }

          // Detect panel affinity & disconnected GLB front/rear bumper islands (zero stretched seams!)
          const MeshAffinity aff = detectMeshAffinity(*m);
          // Keep internal door/hood/fender plates & beams locked to outer sheet-metal compliance so they never poke through on crumple.
          if (containsAny(lowerStr(m->name), {"door_", "hood_", "trunk_", "bonnet_", "fender_"})) {
            tr.skinScale = 1.0;
          }
          classifyBumperIslands(*cloned, tr.restRoot, zFront_, zRear_, yMin_, tr.skinScale, aff,
                                tr.islandTag, tr.hasFrontBumperIsland, tr.hasRearBumperIsland);

          // Precompute smooth K=4 inverse-distance JBeam skinning weights per vertex (done once on capture!)
          tr.binds.resize(nv);
          for (size_t i = 0; i < nv; i++) {
            const Vector3& r = tr.restRoot[i];
            const uint8_t tag = tr.islandTag[i];

            std::array<double, 4> bestD = {1e18, 1e18, 1e18, 1e18};
            std::array<uint8_t, 4> bestN = {0, 0, 0, 0};

            for (int n = 0; n < JB_NODE_COUNT; n++) {
              const JBeamNode& jn = jNodes[static_cast<size_t>(n)];
              const double dx = r.x - jn.restPos.x;
              const double dy = r.y - jn.restPos.y;
              const double dz = r.z - jn.restPos.z;
              double dSq = dx * dx + dy * dy + dz * dz;

              // Structural zone affinity ensures crisp hood V-tent, roof crush & bumper wrap!
              if (aff == MeshAffinity::Hood) {
                if (jn.zone == JBeamZone::Hood) dSq *= 0.28;
                else if (n == JB_F_CORE_L || n == JB_F_CORE_C || n == JB_F_CORE_R ||
                         n == JB_COWL_L || n == JB_COWL_C || n == JB_COWL_R ||
                         n == JB_F_STRUT_L || n == JB_F_STRUT_R) dSq *= 0.55;
                else if (jn.zone == JBeamZone::FrontBumper || n == JB_F_RAIL_L || n == JB_F_RAIL_R || n == JB_F_ENG_C) {
                  dSq *= 4.5;
                }
              } else if (aff == MeshAffinity::Roof) {
                if (jn.zone == JBeamZone::Roof) dSq *= 0.25;
                else dSq *= 3.0;
              } else if (aff == MeshAffinity::Trunk) {
                if (n == JB_TRUNK_L || n == JB_TRUNK_C || n == JB_TRUNK_R || n == JB_R_DECK_C) dSq *= 0.35;
                else if (jn.zone == JBeamZone::RearBumper) dSq *= 2.5;
              } else if (tag == 1) {
                if (jn.zone == JBeamZone::FrontBumper) dSq *= 0.32;
                else if (n == JB_F_CORE_L || n == JB_F_CORE_C || n == JB_F_CORE_R) dSq *= 0.72;
                else dSq *= 2.8;
              } else if (tag == 2) {
                if (jn.zone == JBeamZone::RearBumper) dSq *= 0.32;
                else if (n == JB_TRUNK_L || n == JB_TRUNK_C || n == JB_TRUNK_R) dSq *= 0.75;
                else dSq *= 2.8;
              }

              // Insert into sorted top-4 nearest list
              if (dSq < bestD[3]) {
                int slot = 3;
                while (slot > 0 && dSq < bestD[static_cast<size_t>(slot - 1)]) {
                  bestD[static_cast<size_t>(slot)] = bestD[static_cast<size_t>(slot - 1)];
                  bestN[static_cast<size_t>(slot)] = bestN[static_cast<size_t>(slot - 1)];
                  slot--;
                }
                bestD[static_cast<size_t>(slot)] = dSq;
                bestN[static_cast<size_t>(slot)] = static_cast<uint8_t>(n);
              }
            }

            // Smooth Shepard/Gaussian inverse-distance weights (sigma^2 = 0.068 m^2 -> zero blocky artifacts!)
            double wSum = 0.0;
            std::array<double, 4> ws{};
            for (int k = 0; k < 4; k++) {
              ws[static_cast<size_t>(k)] = 1.0 / std::pow(bestD[static_cast<size_t>(k)] + 0.068, 1.5);
              wSum += ws[static_cast<size_t>(k)];
            }
            const double invSum = (wSum > 1e-12) ? (1.0 / wSum) : 0.25;
            SkinBind sb;
            sb.node = bestN;
            for (int k = 0; k < 4; k++) {
              sb.w[static_cast<size_t>(k)] = static_cast<float>(ws[static_cast<size_t>(k)] * invSum);
            }
            tr.binds[i] = sb;
          }

          tracks_.push_back(std::move(tr));
          already.insert(m.get());
        }
      }
    }
    for (const ObjectPtr& ch : obj->children) walk(ch);
  };
  walk(startNode);
}

void VehicleDamageRig::updateDeformedMeshes(bool forceUpdate) {
  const bool frontBumperDangling = panels_[static_cast<size_t>(PanelSlot::FrontBumper)].stage == PanelStage::Dangling;
  const bool frontBumperDetached = panels_[static_cast<size_t>(PanelSlot::FrontBumper)].stage == PanelStage::Detached;
  const bool rearBumperDangling = panels_[static_cast<size_t>(PanelSlot::RearBumper)].stage == PanelStage::Dangling;
  const bool rearBumperDetached = panels_[static_cast<size_t>(PanelSlot::RearBumper)].stage == PanelStage::Detached;

  if (!forceUpdate && !jbeam_.dirty() && !frontBumperDangling && !rearBumperDangling) return;

  // Gather current node displacements & strains once for the entire vehicle
  std::array<Vector3, JB_NODE_COUNT> nodeDisp{};
  std::array<double, JB_NODE_COUNT> nodeStrain{};
  const auto& jNodes = jbeam_.nodes();
  double maxJDisp = 0.0;
  for (int n = 0; n < JB_NODE_COUNT; n++) {
    const size_t idx = static_cast<size_t>(n);
    nodeDisp[idx].set(jNodes[idx].pos.x - jNodes[idx].restPos.x,
                      jNodes[idx].pos.y - jNodes[idx].restPos.y,
                      jNodes[idx].pos.z - jNodes[idx].restPos.z);
    nodeStrain[idx] = jNodes[idx].strain;
    maxJDisp = std::max(maxJDisp, nodeDisp[idx].length());
  }

  // Precompute dangling front/rear bumper hinge rotation matrices (around the surviving mount corner!)
  const PanelState& fbPanel = panels_[static_cast<size_t>(PanelSlot::FrontBumper)];
  const PanelState& rbPanel = panels_[static_cast<size_t>(PanelSlot::RearBumper)];
  const double hw = width_ * 0.5;
  const Vector3 fbPivot(-fbPanel.tornSide * hw * 0.82, yMin_ + 0.34, zFront_ + 0.56);
  Quaternion fbQuat;
  if (frontBumperDangling) {
    // Drop the torn corner downward onto the asphalt & swing slightly forward/outward around the surviving mount!
    Quaternion qRoll, qYaw, qPitch;
    qRoll.setFromAxisAngle(Vector3(0, 0, 1), -fbPanel.tornSide * fbPanel.angle);
    qYaw.setFromAxisAngle(Vector3(0, 1, 0), fbPanel.tornSide * fbPanel.angle * 0.42);
    qPitch.setFromAxisAngle(Vector3(1, 0, 0), fbPanel.angle * 0.28);
    fbQuat.copy(qYaw).multiply(qRoll).multiply(qPitch);
  }
  const Vector3 rbPivot(-rbPanel.tornSide * hw * 0.82, yMin_ + 0.36, zRear_ - 0.54);
  Quaternion rbQuat;
  if (rearBumperDangling) {
    Quaternion qRoll, qYaw, qPitch;
    qRoll.setFromAxisAngle(Vector3(0, 0, 1), -rbPanel.tornSide * rbPanel.angle);
    qYaw.setFromAxisAngle(Vector3(0, 1, 0), -rbPanel.tornSide * rbPanel.angle * 0.38);
    qPitch.setFromAxisAngle(Vector3(1, 0, 0), -rbPanel.angle * 0.25);
    rbQuat.copy(qYaw).multiply(qRoll).multiply(qPitch);
  }

  const JBeamChassis::PoleEnvelope& pole = jbeam_.poleEnvelope();
  const double zMid = 0.5 * (zFront_ + zRear_);
  const double maxAllowedDisp = std::max(1.25, length_ * 0.60);
  const double poleMaxRestZ = zFront_ + std::max(length_ * 0.27, pole.depth + 0.35);

  double sumDisp = 0.0;
  double maxVertDisp = 0.0;
  Vector3 pt, localPt;

  for (MeshTrack& tr : tracks_) {
    auto m = tr.mesh.lock();
    if (!m || !tr.geom) continue;
    AttrPtr pos = tr.geom->getAttribute("position");
    if (!pos || !tr.restPos || pos->length() != tr.restPos->length()) continue;
    const size_t n = pos->count();
    if (tr.binds.size() != n || tr.restRoot.size() != n) continue;

    // Skip meshes unaffected when only a dangling bumper moved and JBeam itself is settled
    const bool needsBumperUpdate = (tr.hasFrontBumperIsland && (frontBumperDangling || frontBumperDetached)) ||
                                   (tr.hasRearBumperIsland && (rearBumperDangling || rearBumperDetached));
    if (!forceUpdate && !jbeam_.dirty() && !needsBumperUpdate) continue;

    bool touched = false;
    bool colorTouched = false;
    std::vector<float> vertDisp(n, 0.0f);

    for (size_t i = 0; i < n; i++) {
      const uint8_t tag = tr.islandTag[i];
      if ((tag == 1 && frontBumperDetached) || (tag == 2 && rearBumperDetached)) {
        // Collapse detached bumper island cleanly to hidden point inside chassis (100% restored on KeyT repair!)
        localPt.set(0.0, yMin_ + 0.30, zMid).applyMatrix4(tr.fromRoot);
        pos->setXYZ(i, localPt.x, localPt.y, localPt.z);
        touched = true;
        continue;
      }

      const Vector3& rest = tr.restRoot[i];
      const SkinBind& sb = tr.binds[i];

      double dx = 0.0, dy = 0.0, dz = 0.0, st = 0.0;
      for (int k = 0; k < 4; k++) {
        const double wk = static_cast<double>(sb.w[static_cast<size_t>(k)]);
        const size_t ni = sb.node[static_cast<size_t>(k)];
        dx += wk * nodeDisp[ni].x;
        dy += wk * nodeDisp[ni].y;
        dz += wk * nodeDisp[ni].z;
        st += wk * nodeStrain[ni];
      }
      if (tr.rigidEngineCore && rest.z < zFront_ + length_ * 0.48) {
        // Solid front engine/drivetrain/reservoirs translate rigidly with JB_F_ENG_C so they remain sharp and
        // never poke out ahead of the crushed fenders, concrete wall, or penetrating steel pole!
        const Vector3& dEng = nodeDisp[JB_F_ENG_C];
        const Vector3& dCore = nodeDisp[JB_F_CORE_C];
        const double zPush = std::max(dEng.z * 0.96, dCore.z * 0.62);
        dx = dEng.x * 0.80 + dx * 0.14;
        dy = dEng.y * 0.65 + dy * 0.14;
        dz = zPush + dz * 0.14;
      } else if (tr.rigidEngineCore) {
        // Rear mechanical parts (fuel tank, exhaust tailpipe) track rear cage cleanly
        dx *= 0.90;
        dy *= 0.90;
        dz *= 0.90;
      } else {
        dx *= tr.skinScale;
        dy *= tr.skinScale;
        dz *= tr.skinScale;
      }

      // Subtle deterministic metallic sheet-metal micro-crease along plastically strained folds
      if (st > 0.06 && tr.skinScale > 0.80) {
        const double sAmp = std::min(1.0, (st - 0.06) * 1.4) * 0.015;
        const double wave1 = std::sin(rest.x * 18.0 + rest.z * 15.0) * std::cos(rest.z * 21.0 - rest.y * 12.0);
        const double wave2 = std::cos(rest.x * 29.0 - rest.y * 17.0) * std::sin(rest.z * 25.0);
        dx += wave1 * sAmp * 0.75;
        dy += (wave1 * 0.65 + wave2 * 0.35) * sAmp;
        dz += wave2 * sAmp * 0.75;
      }

      // Clamp cage displacement magnitude cleanly so no vertex ever explodes
      const double dMagSq = dx * dx + dy * dy + dz * dz;
      if (dMagSq > maxAllowedDisp * maxAllowedDisp) {
        const double s = maxAllowedDisp / std::sqrt(dMagSq);
        dx *= s;
        dy *= s;
        dz *= s;
      }

      pt.set(rest.x + dx, rest.y + dy, rest.z + dz);

      // High-resolution narrow rigid-pole V-wrap envelope: guarantees crisp wrap with zero pole clipping
      // Scales longitudinal reach dynamically with pole penetration depth (65 km/h nose -> 250 km/h firewall!)
      if (pole.active && pole.depth > 0.04 && rest.z < poleMaxRestZ) {
        const double px = pt.x - pole.x;
        const double absPx = std::abs(px);
        const double rWrap = pole.radius + 0.028;
        if (tr.rigidEngineCore) {
          // Keep solid engine components cleanly behind the penetrating pole shaft
          const double minEngZ = pole.z + rWrap + 0.03;
          if (pt.z < minEngZ) pt.z = minEngZ;
        } else if (absPx < rWrap && pt.z < pole.z + rWrap) {
          const double zCyl = pole.z + std::sqrt(std::max(0.0, rWrap * rWrap - px * px));
          if (pt.z < zCyl) pt.z = zCyl;
        } else if (absPx < rWrap * 3.8 && rest.z < poleMaxRestZ - 0.12) {
          // Smooth V-valley cheek wrapping right around the pole flanks
          const double t = (absPx - rWrap) / (rWrap * 2.8);
          const double cheek = (1.0 - t) * (1.0 - t);
          const double zCheek = zFront_ + pole.depth * 0.78 * cheek;
          if (pt.z < zCheek) pt.z = pt.z * 0.35 + zCheek * 0.65;
        }
      }

      // Apply hinged dangling rotation cleanly to disconnected front/rear bumper islands
      if (tag == 1 && frontBumperDangling) {
        pt.sub(fbPivot).applyQuaternion(fbQuat).add(fbPivot);
        pt.y -= std::min(0.14, fbPanel.angle * 0.22);
      } else if (tag == 2 && rearBumperDangling) {
        pt.sub(rbPivot).applyQuaternion(rbQuat).add(rbPivot);
        pt.y -= std::min(0.14, rbPanel.angle * 0.22);
      }

      // Ground clearance, roof envelope & finite guard (strictly no NaN or exploding vertices even at 300 km/h!)
      if (!std::isfinite(pt.x) || !std::isfinite(pt.y) || !std::isfinite(pt.z)) {
        pt.copy(rest);
      }
      pt.x = std::clamp(pt.x, -hw * 1.28, hw * 1.28);
      pt.y = std::clamp(pt.y, 0.055, yMin_ + height_ + 0.72);
      pt.z = std::clamp(pt.z, zFront_ - 0.24, zRear_ + 0.24);

      const double cumDisp = pt.distanceTo(rest);
      vertDisp[i] = static_cast<float>(cumDisp);
      if (cumDisp > 1e-4) {
        sumDisp += cumDisp;
        maxVertDisp = std::max(maxVertDisp, cumDisp);
        touched = true;
      }

      localPt.copy(pt).applyMatrix4(tr.fromRoot);
      pos->setXYZ(i, localPt.x, localPt.y, localPt.z);

      // Paint-scrape and brushed bare-steel vertex shading on plastically crumpled folds
      if (cumDisp > 0.035 && tr.allowScuff) {
        if (!tr.scuffReady) {
          AttrPtr colAttr = tr.geom->getAttribute("color");
          if (!colAttr || colAttr->count() != n) {
            std::vector<float> white(n * 3, 1.0f);
            colAttr = attr(std::move(white), 3);
            colAttr->setDynamic();
            tr.geom->setAttribute("color", colAttr);
          } else {
            colAttr->setDynamic();
          }
          if (m->material) {
            tr.origMat = m->material;
            m->material = cloneMatForScuff(m->material);
          } else if (!m->materials.empty()) {
            tr.origMats = m->materials;
            for (MaterialPtr& gm : m->materials) {
              if (materialAllowsScuff(gm.get())) gm = cloneMatForScuff(gm);
            }
          }
          tr.scuffReady = true;
        }
        if (AttrPtr col = tr.geom->getAttribute("color"); col && i < col->count()) {
          const double s = clamp01((cumDisp - 0.035) / 0.25);
          const double deepCrease = clamp01((cumDisp - 0.35) / 0.95);
          const double scratch = 0.5 + 0.5 * std::sin(rest.x * 47.0 + rest.z * 39.0 + rest.y * 61.0);
          const double baseR = tr.hadOrigColor && tr.restCol ? tr.restCol->getX(i) : 1.0;
          const double baseG = tr.hadOrigColor && tr.restCol ? tr.restCol->getY(i) : 1.0;
          const double baseB = tr.hadOrigColor && tr.restCol ? tr.restCol->getZ(i) : 1.0;
          const double creaseMul = 1.0 - s * (0.36 - 0.18 * scratch) - deepCrease * (0.18 - 0.08 * scratch);
          const double bareR = 0.40 + 0.26 * scratch;
          const double bareG = 0.42 + 0.26 * scratch;
          const double bareB = 0.46 + 0.28 * scratch;
          const double blendBare = clamp01(s * (0.30 + 0.34 * scratch) + deepCrease * 0.24);
          const double nr = std::clamp(baseR * creaseMul * (1.0 - blendBare) + bareR * blendBare, 0.22, 1.0);
          const double ng = std::clamp(baseG * creaseMul * (1.0 - blendBare) + bareG * blendBare, 0.23, 1.0);
          const double nb = std::clamp(baseB * creaseMul * (1.0 - blendBare) + bareB * blendBare, 0.25, 1.0);
          col->setXYZ(i, nr, ng, nb);
          colorTouched = true;
        }
      }
    }

    if (touched || forceUpdate) {
      pos->needsUpdate();
      // Recompute geometric crumpled normals and smoothly blend with pristine factory normals on untouched panels!
      tr.geom->computeVertexNormals();
      if (AttrPtr nor = tr.geom->getAttribute("normal"); nor && tr.restNor && nor->count() == n && tr.restNor->count() == n) {
        for (size_t i = 0; i < n; i++) {
          const double d = static_cast<double>(vertDisp[i]);
          if (d < 0.028) {
            const double alpha = clamp01((d - 0.004) / 0.024);
            const double nx = tr.restNor->getX(i) * (1.0 - alpha) + nor->getX(i) * alpha;
            const double ny = tr.restNor->getY(i) * (1.0 - alpha) + nor->getY(i) * alpha;
            const double nz = tr.restNor->getZ(i) * (1.0 - alpha) + nor->getZ(i) * alpha;
            const double nl = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (nl > 1e-5) nor->setXYZ(i, nx / nl, ny / nl, nz / nl);
          }
        }
        nor->needsUpdate();
      }
      tr.geom->computeBoundingSphere();
      if (colorTouched) {
        if (auto col = tr.geom->getAttribute("color")) col->needsUpdate();
      }
    }
  }

  if (maxJDisp > 1e-5 || forceUpdate) {
    totalDisp_ = sumDisp;
    maxDisp_ = maxVertDisp;
  }
  jbeam_.clearDirty();
}

void VehicleDamageRig::onImpact(const LocalImpact& imp, const VehicleHealth& health, const Vector3& carWorldPos,
                                const Quaternion& carWorldQuat, const Vector3& carVel, int paintHex) {
  auto root = targetRoot_.lock();
  if (!root || imp.speed < 2.0) return;

  syncTargetRig();
  captureDeformableMeshes();

  lastPaintHex_ = paintHex;
  lastImpactSpeed_ = std::max(lastImpactSpeed_, imp.speed);
  if (impactHistory_.size() < 64) impactHistory_.push_back(imp);

  // Inject progressive 120-200 ms elastic-plastic crumple wave (ZERO instantaneous 1-frame snap!)
  jbeam_.injectImpact(imp);

  Vector3 dir(imp.nx, imp.ny, imp.nz);
  if (dir.lengthSq() < 1e-6) dir.set(0, 0, imp.lz < 0 ? 1 : -1);
  dir.normalize();
  if (imp.roof) dir.set(0, -1, 0);

  Vector3 worldPt(imp.lx, imp.ly, imp.lz);
  worldPt.applyQuaternion(carWorldQuat).add(carWorldPos);
  Vector3 worldDir = dir.clone().applyQuaternion(carWorldQuat);

  // Immediate metallic collision sparks & glass fracture bursts at contact point (intensified at hyper-velocity!)
  const bool hyperImpact = (imp.speed >= 34.0);
  if (imp.speed > 4.2) {
    const int sparkCnt = hyperImpact ? std::min(68, 34 + static_cast<int>((imp.speed - 30.0) * 0.85))
                                     : std::min(34, 10 + static_cast<int>(imp.speed * 1.1));
    spawnSparks(worldPt, worldDir, sparkCnt);
  }
  if (health.windscreenCrack > 0.22 && imp.speed > 6.0) {
    Vector3 winPt(0, yMin_ + height_ * 0.74, zFront_ + length_ * 0.34);
    winPt.applyQuaternion(carWorldQuat).add(carWorldPos);
    spawnGlassShards(winPt, carVel, hyperImpact ? 32 : 14);
    if (hyperImpact) {
      // Shatter left & right side windows outward during catastrophic firewall/A-pillar collapse
      for (const double sx : {-1.0, 1.0}) {
        Vector3 sideWin(sx * width_ * 0.48, yMin_ + height_ * 0.72, zFront_ + length_ * 0.46);
        sideWin.applyQuaternion(carWorldQuat).add(carWorldPos);
        spawnGlassShards(sideWin, carVel, 12);
      }
      spawnFluidSplash(worldPt, 0x1e8858, 14);
    }
  }
}

void VehicleDamageRig::updatePanelLifecycle(const VehicleHealth& health, const Vector3& carPos,
                                            const Quaternion& carQuat, const Vector3& carVel, double dt,
                                            const std::function<double(double, double)>& heightAt) {
  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();
  const double hw = width_ * 0.5;
  const double carSpeed = carVel.length();
  const double impSpd = std::max(lastImpactSpeed_, 8.0);

  // Compute live structural damage for all 10 panels directly from JBeam node displacements!
  const double dFL = jbeam_.nodeDisplacement(JB_F_BUMP_L).length();
  const double dFCL = jbeam_.nodeDisplacement(JB_F_BUMP_CL).length();
  const double dFC = jbeam_.nodeDisplacement(JB_F_BUMP_C).length();
  const double dFCR = jbeam_.nodeDisplacement(JB_F_BUMP_CR).length();
  const double dFR = jbeam_.nodeDisplacement(JB_F_BUMP_R).length();
  const double dCoreL = jbeam_.nodeDisplacement(JB_F_CORE_L).length();
  const double dCoreC = jbeam_.nodeDisplacement(JB_F_CORE_C).length();
  const double dCoreR = jbeam_.nodeDisplacement(JB_F_CORE_R).length();
  const double dHood = jbeam_.nodeDisplacement(JB_HOOD_MID).length();
  const double dCowlL = jbeam_.nodeDisplacement(JB_COWL_L).length();
  const double dCowlR = jbeam_.nodeDisplacement(JB_COWL_R).length();
  const double dBeltL = jbeam_.nodeDisplacement(JB_MID_BELT_L).length();
  const double dBeltR = jbeam_.nodeDisplacement(JB_MID_BELT_R).length();
  const double dStrutL = jbeam_.nodeDisplacement(JB_F_STRUT_L).length();
  const double dStrutR = jbeam_.nodeDisplacement(JB_F_STRUT_R).length();
  const double dRStrutL = jbeam_.nodeDisplacement(JB_R_STRUT_L).length();
  const double dRStrutR = jbeam_.nodeDisplacement(JB_R_STRUT_R).length();
  const double dRBumpL = jbeam_.nodeDisplacement(JB_R_BUMP_L).length();
  const double dRBumpC = jbeam_.nodeDisplacement(JB_R_BUMP_C).length();
  const double dRBumpR = jbeam_.nodeDisplacement(JB_R_BUMP_R).length();
  const double dTrunkL = jbeam_.nodeDisplacement(JB_TRUNK_L).length();
  const double dTrunkC = jbeam_.nodeDisplacement(JB_TRUNK_C).length();
  const double dTrunkR = jbeam_.nodeDisplacement(JB_TRUNK_R).length();

  const double fBumpMax = std::max({dFL, dFCL, dFC, dFCR, dFR});
  const double fBumpAvg = (dFL + dFCL + dFC + dFCR + dFR) * 0.2;
  const double rBumpMax = std::max({dRBumpL, dRBumpC, dRBumpR});
  const double hoodTent = jbeam_.cascade().hoodTentLift;

  const double hyperLvl = jbeam_.peakHyperLevel();
  const Vector3 dCowlLV = jbeam_.nodeDisplacement(JB_COWL_L);
  const Vector3 dCowlRV = jbeam_.nodeDisplacement(JB_COWL_R);
  const Vector3 dBeltLV = jbeam_.nodeDisplacement(JB_MID_BELT_L);
  const Vector3 dBeltRV = jbeam_.nodeDisplacement(JB_MID_BELT_R);
  const double doorLatTearL = std::max(0.0, std::abs(dBeltLV.x) - 0.08) * 1.95 +
                              std::max(0.0, std::abs(dCowlLV.x) - 0.12) * 1.65;
  const double doorLatTearR = std::max(0.0, std::abs(dBeltRV.x) - 0.08) * 1.95 +
                              std::max(0.0, std::abs(dCowlRV.x) - 0.12) * 1.65;

  std::array<double, 10> dmg{};
  dmg[static_cast<size_t>(PanelSlot::Hood)] =
      clamp01(dCoreC * 0.78 + std::max(dCoreL, dCoreR) * 0.56 + dHood * 0.62 + hoodTent * 0.85 + fBumpMax * 0.20);
  dmg[static_cast<size_t>(PanelSlot::Trunk)] =
      clamp01(dTrunkC * 1.35 + std::max(dTrunkL, dTrunkR) * 0.80 + dRBumpC * 0.75);
  // Frontal cowl intrusion springs & jams front doors ajar (Dangling), while lateral T-bone/offset shear rips them off!
  dmg[static_cast<size_t>(PanelSlot::DoorFL)] =
      clamp01(std::min(0.70, std::max(0.0, dCowlLV.z) * 0.72 + dStrutL * 0.14) + doorLatTearL);
  dmg[static_cast<size_t>(PanelSlot::DoorFR)] =
      clamp01(std::min(0.70, std::max(0.0, dCowlRV.z) * 0.72 + dStrutR * 0.14) + doorLatTearR);
  dmg[static_cast<size_t>(PanelSlot::DoorRL)] =
      clamp01(std::abs(dBeltLV.x) * 1.45 + std::abs(jbeam_.nodeDisplacement(JB_R_STRUT_L).x) * 1.35 + dRStrutL * 0.35);
  dmg[static_cast<size_t>(PanelSlot::DoorRR)] =
      clamp01(std::abs(dBeltRV.x) * 1.45 + std::abs(jbeam_.nodeDisplacement(JB_R_STRUT_R).x) * 1.35 + dRStrutR * 0.35);
  dmg[static_cast<size_t>(PanelSlot::FrontBumper)] = clamp01(fBumpMax * 1.25 + fBumpAvg * 0.75);
  dmg[static_cast<size_t>(PanelSlot::RearBumper)] = clamp01(rBumpMax * 1.45);
  dmg[static_cast<size_t>(PanelSlot::MirrorL)] = clamp01(dCowlL * 1.55 + dBeltL * 1.30 + dStrutL * 0.85);
  dmg[static_cast<size_t>(PanelSlot::MirrorR)] = clamp01(dCowlR * 1.55 + dBeltR * 1.30 + dStrutR * 0.85);

  // Small scatter of chrome/grille trim pieces when front/rear crush crosses moderate threshold (more at hyper-velocity!)
  if (!frontTrimSpawned_ && dmg[static_cast<size_t>(PanelSlot::FrontBumper)] > 0.34) {
    frontTrimSpawned_ = true;
    const int nTrim = (hyperLvl > 0.20) ? 8 : 4;
    spawnTrimFragments("frontTrim", Vector3(0, yMin_ + 0.42, zFront_ - 0.04), lastPaintHex_, nTrim, carPos, carQuat, carVel, impSpd);
  }
  if (!rearTrimSpawned_ && dmg[static_cast<size_t>(PanelSlot::RearBumper)] > 0.36) {
    rearTrimSpawned_ = true;
    const int nTrim = (hyperLvl > 0.20) ? 6 : 3;
    spawnTrimFragments("rearTrim", Vector3(0, yMin_ + 0.44, zRear_ + 0.04), lastPaintHex_, nTrim, carPos, carQuat, carVel, impSpd);
  }

  // Helper to advance a single panel strictly through Intact -> Deformed -> Dangling -> Detached
  auto advancePanel = [&](PanelSlot slot, double deformTh, double dangleTh, double detachTh,
                          double baseOpenAngle, double kickVel) -> bool {
    PanelState& ps = panels_[static_cast<size_t>(slot)];
    ps.damage = std::max(ps.damage, dmg[static_cast<size_t>(slot)]);
    bool justDetached = false;

    if (ps.stage == PanelStage::Intact && ps.damage >= deformTh) {
      ps.stage = PanelStage::Deformed;
    }
    if (ps.stage == PanelStage::Deformed && ps.damage >= dangleTh) {
      ps.stage = PanelStage::Dangling;
      ps.targetAngle = baseOpenAngle;
      ps.angVel += kickVel;
    }
    // Only allow transition to Detached AFTER having entered Dangling (and when damage exceeds detachTh)
    if (ps.stage == PanelStage::Dangling && ps.damage >= detachTh) {
      ps.stage = PanelStage::Detached;
      justDetached = true;
    }

    // Spring-damper hinge oscillation while Dangling
    if (ps.stage == PanelStage::Dangling) {
      const double target = ps.targetAngle * (0.65 + 0.55 * clamp01((ps.damage - dangleTh) / std::max(0.1, detachTh - dangleTh)));
      const double kSpring = 38.0;
      const double cDamp = 4.6;
      const double windDrive = std::min(1.5, carSpeed * 0.08) * std::sin(ps.angle * 3.1 + carSpeed * 0.5);
      const double acc = (target - ps.angle) * kSpring - ps.angVel * cDamp + windDrive * 4.5;
      ps.angVel += acc * dt;
      ps.angle = std::clamp(ps.angle + ps.angVel * dt, 0.04, 1.35);
    }
    return justDetached;
  };

  // --- 1. Hood ---
  {
    PanelState& hp = panels_[static_cast<size_t>(PanelSlot::Hood)];
    hp.twistRoll = std::clamp((dCoreL - dCoreR) * 0.42, -0.18, 0.18);
    // Keep hood folded cleanly in a V-tent around a center pole at Euro NCAP speeds, while detaching violently at hyper-velocity!
    const bool poleWrap = jbeam_.poleEnvelope().active;
    const bool hyperPole = poleWrap && hyperLvl > 0.35;
    const double hoodOpenTarget = (poleWrap && !hyperPole) ? 0.09 : 0.24;
    const double hoodKick = (poleWrap && !hyperPole) ? 0.35 : 1.15;
    const double hoodDetachTh = (poleWrap && !hyperPole) ? 1.15 : (hyperPole ? 0.92 : 0.88);
    const bool detached = advancePanel(PanelSlot::Hood, 0.08, 0.26, hoodDetachTh, hoodOpenTarget, hoodKick);
    if (hp.stage == PanelStage::Dangling) {
      hp.angle = std::clamp(hp.angle, 0.04, poleWrap ? 0.12 : 0.32);
    }
    if (detached) {
      const Vector3 hoodLocal(0, yMin_ + height_ * 0.60, zFront_ + length_ * 0.19);
      if (!expActive || !tryDetachGlbPart("hood", hoodLocal, carPos, carQuat, carVel, impSpd * 1.12)) {
        spawnDebris("hood", hoodLocal, Vector3(width_ * 0.78, 0.055, length_ * 0.26), lastPaintHex_, carPos, carQuat, carVel, impSpd * 1.12);
      }
    } else if (hp.stage == PanelStage::Dangling && expActive) {
      // Unlatched, wobbling crumpled hood propped on rear hinges exposing 1.9 TDI bay!
      rig->setPanelHingeOffset("hood", hp.angle, hp.twistRoll * 0.25, hp.twistRoll, Vector3(0.0, hp.angle * 0.04, 0.0));
    }
  }

  // --- 2. Trunk ---
  {
    PanelState& tp = panels_[static_cast<size_t>(PanelSlot::Trunk)];
    const bool detached = advancePanel(PanelSlot::Trunk, 0.08, 0.36, 0.80, 0.42, 3.0);
    if (detached) {
      const Vector3 posT(0, yMin_ + height_ * 0.62, zRear_ - length_ * 0.14);
      if (!expActive || !tryDetachGlbPart("trunk", posT, carPos, carQuat, carVel, impSpd * 1.05)) {
        spawnDebris("trunk", posT, Vector3(width_ * 0.72, 0.07, length_ * 0.18), lastPaintHex_, carPos, carQuat, carVel, impSpd * 1.05);
      }
    } else if (tp.stage == PanelStage::Dangling && expActive) {
      rig->setPanelHingeOffset("trunk", -tp.angle, 0.0, 0.0, Vector3(0, 0, 0));
    }
  }

  // --- 3. Doors (FL, FR, RL, RR) ---
  struct DoorDef {
    PanelSlot slot;
    const char* glbName;
    double sideSign;
    double zFrac;
  };
  const DoorDef doors[4] = {
      {PanelSlot::DoorFL, "door_fl", -1.0, 0.44},
      {PanelSlot::DoorFR, "door_fr", +1.0, 0.44},
      {PanelSlot::DoorRL, "door_rl", -1.0, 0.66},
      {PanelSlot::DoorRR, "door_rr", +1.0, 0.66},
  };
  for (const DoorDef& dd : doors) {
    PanelState& dp = panels_[static_cast<size_t>(dd.slot)];
    const double openAng = (hyperLvl > 0.25) ? 0.36 : 0.30;
    const bool detached = advancePanel(dd.slot, 0.08, 0.32, 0.78, openAng, 2.4);
    if (dp.stage == PanelStage::Dangling) {
      dp.angle = std::clamp(dp.angle, 0.06, 0.44);
    }
    if (detached) {
      const Vector3 dPos(dd.sideSign * (hw + 0.04), yMin_ + 0.68, zFront_ + length_ * dd.zFrac);
      if (!expActive || !tryDetachGlbPart(dd.glbName, dPos, carPos, carQuat, carVel, impSpd)) {
        spawnDebris(dd.glbName, dPos, Vector3(0.08, 0.66, 0.94), lastPaintHex_, carPos, carQuat, carVel, impSpd);
      }
    } else if (dp.stage == PanelStage::Dangling && expActive) {
      // Door sprung ajar & sagging slightly on bent hinges
      rig->setPanelHingeOffset(dd.glbName, 0.0, dd.sideSign * dp.angle, -dd.sideSign * dp.angle * 0.12,
                               Vector3(0.0, -dp.angle * 0.03, 0.0));
    }
  }

  // --- 4. Front Bumper (torn off one mount -> sagging/dragging/sparking -> detached GLB bumper!) ---
  {
    PanelState& fb = panels_[static_cast<size_t>(PanelSlot::FrontBumper)];
    // Determine which side tore loose from asymmetric left vs right bumper crush
    if (fb.stage < PanelStage::Dangling) {
      const double leftC = dFL + dFCL;
      const double rightC = dFR + dFCR;
      fb.tornSide = (leftC >= rightC) ? -1.0 : +1.0;
    }
    // In a Euro NCAP center rigid-pole hit (<=100 km/h), keep the bumper wrapped in a V around the pole;
    // at hyper-velocity (>150 km/h) tear the shattered front bumper cleanly off into tumbling debris!
    const bool poleWrap = jbeam_.poleEnvelope().active;
    const bool hyperPole = poleWrap && hyperLvl > 0.22;
    const double fbDangleTh = (poleWrap && !hyperPole) ? 1.15 : 0.30;
    const double fbDetachTh = (poleWrap && !hyperPole) ? 1.15 : (hyperPole ? 0.82 : 0.92);
    const bool detached = advancePanel(PanelSlot::FrontBumper, 0.08, fbDangleTh, fbDetachTh, 0.24, 1.8);
    if (fb.stage == PanelStage::Dangling) {
      fb.angle = std::clamp(fb.angle, 0.10, 0.34);
    }
    if (detached) {
      if (!tryDetachBumperIsland(true, carPos, carQuat, carVel, impSpd)) {
        spawnDebris("frontBumper", Vector3(0, yMin_ + 0.36, zFront_ - 0.04),
                    Vector3(width_ * 0.90, 0.24, 0.20), lastPaintHex_, carPos, carQuat, carVel, impSpd);
      }
      updateDeformedMeshes(true);
    } else if (fb.stage == PanelStage::Dangling) {
      // Emit asphalt scraping sparks right underneath the dragging torn bumper corner!
      const double dragActivity = std::max(carSpeed * 0.6, std::abs(fb.angVel) * 2.4 + (jbeam_.isActive() ? 2.5 : 0.6));
      fb.sparkAccum += dt * (8.0 * std::min(3.0, dragActivity));
      if (fb.sparkAccum >= 1.0) {
        const int cnt = std::min(6, static_cast<int>(fb.sparkAccum));
        fb.sparkAccum -= static_cast<double>(cnt);
        Vector3 dragPt(fb.tornSide * hw * 0.78, yMin_ + 0.08, zFront_ + 0.18);
        dragPt.applyQuaternion(carQuat).add(carPos);
        if (heightAt) {
          const double gy = heightAt(dragPt.x, dragPt.z);
          if (std::isfinite(gy)) dragPt.y = gy + 0.04;
        }
        spawnSparks(dragPt, Vector3(0, -1, 0), cnt);
      }
    }
  }

  // --- 5. Rear Bumper ---
  {
    PanelState& rb = panels_[static_cast<size_t>(PanelSlot::RearBumper)];
    if (rb.stage < PanelStage::Dangling) {
      rb.tornSide = (dRBumpL >= dRBumpR) ? -1.0 : +1.0;
    }
    const bool detached = advancePanel(PanelSlot::RearBumper, 0.08, 0.32, 0.80, 0.30, 3.2);
    if (detached) {
      if (!tryDetachBumperIsland(false, carPos, carQuat, carVel, impSpd)) {
        spawnDebris("rearBumper", Vector3(0, yMin_ + 0.38, zRear_ + 0.04),
                    Vector3(width_ * 0.90, 0.26, 0.18), lastPaintHex_, carPos, carQuat, carVel, impSpd);
      }
      updateDeformedMeshes(true);
    } else if (rb.stage == PanelStage::Dangling) {
      const double dragActivity = std::max(carSpeed * 0.5, std::abs(rb.angVel) * 2.0);
      rb.sparkAccum += dt * (6.0 * std::min(2.5, dragActivity));
      if (rb.sparkAccum >= 1.0) {
        const int cnt = std::min(4, static_cast<int>(rb.sparkAccum));
        rb.sparkAccum -= static_cast<double>(cnt);
        Vector3 dragPt(rb.tornSide * hw * 0.78, yMin_ + 0.08, zRear_ - 0.18);
        dragPt.applyQuaternion(carQuat).add(carPos);
        spawnSparks(dragPt, Vector3(0, -1, 0), cnt);
      }
    }
  }

  // --- 6. Side Mirrors (MirrorL / MirrorR) ---
  for (int side = 0; side < 2; side++) {
    const PanelSlot mSlot = (side == 0) ? PanelSlot::MirrorL : PanelSlot::MirrorR;
    const bool isLeft = (side == 0);
    PanelState& mp = panels_[static_cast<size_t>(mSlot)];
    const bool detached = advancePanel(mSlot, 0.08, 0.28, 0.66, 0.38, 4.0);
    if (detached) {
      if (expActive) rig->setMirrorDamage(isLeft, false, true, 0.0);
      const Vector3 mPos((isLeft ? -1.0 : 1.0) * (hw + 0.12), yMin_ + 0.96, zFront_ + length_ * 0.34);
      spawnDebris(isLeft ? "mirrorL" : "mirrorR", mPos, Vector3(0.14, 0.08, 0.09), 0x262a30, carPos, carQuat, carVel, impSpd);
    } else if (mp.stage == PanelStage::Dangling && expActive) {
      rig->setMirrorDamage(isLeft, true, false, mp.angle - mp.targetAngle);
    }
  }

  // --- 7. Wheel detachment (from VehicleHealth OR direct JBeam hyper-velocity strut/hub shear!) ---
  const JBeamCascade& cas = jbeam_.cascade();
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    if ((health.wheelDetached[idx] || cas.wheelSheared[idx]) && !detachedWheels_[idx]) {
      detachedWheels_[idx] = true;
      spawnWheelDebris(i, carPos, carQuat, carVel);
    }
  }
}

void VehicleDamageRig::updateLampAndWheelCascade(const VehicleHealth& health, const Vector3& carPos,
                                                 const Quaternion& carQuat, const Vector3& carVel, double dt) {
  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();
  const JBeamCascade& cas = jbeam_.cascade();
  const double hw = width_ * 0.5;
  const double carSpeed = carVel.length();

  // 1. Sync per-wheel camber, toe, vertical offset & rim-scraping sparks from JBeam strut/rail bend!
  bool heavyRimDrag = false;
  int rimCorner = 0;
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    const double sideSign = (i % 2 == 0) ? -1.0 : 1.0;
    // Combine JBeam physical strut camber/toe with legacy VehicleHealth::suspBend (take larger magnitude)
    const double legCam = sideSign * health.suspBend[idx] * 0.42;
    const double cam = (std::abs(cas.wheelCamberRad[idx]) > std::abs(legCam)) ? cas.wheelCamberRad[idx] : legCam;
    const double toe = cas.wheelToeRad[idx];
    const double offY = cas.wheelOffsetY[idx];

    const bool wDetached = health.wheelDetached[idx] || cas.wheelSheared[idx];
    if (expActive) {
      rig->setWheelDamage(i, wDetached, cam, toe, offY);
    } else if (auto* pc = dynamic_cast<PlayerCar*>(target_)) {
      if (idx < pc->exterior.wheels.size() && pc->exterior.wheels[idx]) {
        pc->exterior.wheels[idx]->visible = !wDetached;
        pc->exterior.wheels[idx]->rotation.z = cam;
        pc->exterior.wheels[idx]->rotation.y = toe;
      }
    }
    if ((cas.wheelDamage[idx] > 0.55 || wDetached) && carSpeed > 1.5) {
      heavyRimDrag = true;
      rimCorner = i;
    }
  }
  if (heavyRimDrag) {
    rimSparkAccum_ += dt * std::min(22.0, carSpeed * 2.5);
    if (rimSparkAccum_ >= 1.0) {
      const int cnt = std::min(5, static_cast<int>(rimSparkAccum_));
      rimSparkAccum_ -= static_cast<double>(cnt);
      const double sx = (rimCorner % 2 == 0) ? -1.0 : 1.0;
      const double sz = (rimCorner < 2) ? (zFront_ + length_ * 0.21) : (zRear_ - length_ * 0.21);
      Vector3 rimPt(sx * hw * 0.84, yMin_ + 0.12, sz);
      rimPt.applyQuaternion(carQuat).add(carPos);
      spawnSparks(rimPt, Vector3(0, -1, 0), cnt);
    }
  }

  // 2. Per-corner headlight / taillight / blinker kill, electrical flicker & deformed glow alignment!
  const int lampNodes[4] = {JB_F_CORE_L, JB_F_CORE_R, JB_TRUNK_L, JB_TRUNK_R};
  for (int c = 0; c < 4; c++) {
    const size_t idx = static_cast<size_t>(c);
    const bool killed = (cas.lampState[idx] == LampDamageState::Killed);
    const double intensity = cas.lampIntensity[idx];
    if (expActive) {
      rig->setCornerLampDamage(c, killed, intensity);
      rig->setCornerLampOffset(c, jbeam_.nodeDisplacement(lampNodes[c]));
    }
    // Spawn a burst of shattered headlamp/taillamp glass shards the moment that bulb dies!
    if (killed && !lampShatterSpawned_[idx]) {
      lampShatterSpawned_[idx] = true;
      const double sx = (c % 2 == 0) ? -1.0 : 1.0;
      const double sz = (c < 2) ? (zFront_ + 0.10) : (zRear_ - 0.10);
      Vector3 lampPt(sx * hw * 0.72, yMin_ + 0.64, sz);
      lampPt.applyQuaternion(carQuat).add(carPos);
      spawnGlassShards(lampPt, carVel, 9);
    }
  }
}

bool VehicleDamageRig::tryDetachGlbPart(const std::string& glbPart, const Vector3& fallbackLocalPos,
                                        const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse) {
  ExpVehicleRig* rig = resolveExpRig();
  auto root = targetRoot_.lock();
  if (!rig || !rig->active() || !root) return false;

  ObjectPtr cloned = rig->cloneDetachedPart(glbPart);
  if (!cloned) return false;

  Vector3 localCenter = fallbackLocalPos;
  double partRadius = 0.22;
  if (auto piv = findGlbPartNode(rig, glbPart)) {
    root->updateMatrixWorld(true);
    Matrix4 invRoot = root->matrixWorld.clone().invert();
    computeNodeLocalBox(*piv, invRoot, localCenter, partRadius);
  }

  rig->setPartDetached(glbPart, true);

  if (debris_.size() >= 32) {
    worldGroup->remove(debris_.front().obj);
    debris_.erase(debris_.begin());
  }

  auto g = make<Group>();
  g->name = "debris:glb_" + glbPart;
  g->add(cloned);
  g->position.copy(localCenter).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  const double hBoost = 1.0 + 0.55 * jbeam_.peakHyperLevel();
  const double upKick = ((glbPart == "hood" || glbPart == "trunk") ? (2.6 + rand01(rng_) * std::min(3.4, impulse * 0.14))
                                                                   : (1.8 + rand01(rng_) * std::min(3.2, impulse * 0.14))) * hBoost;
  // Launch detached hood cleanly off to the flank & slightly back so it tumbles onto the asphalt rather than balancing on a pole!
  const double sideBias = (glbPart == "hood") ? (rand01(rng_) > 0.5 ? 2.8 : -2.8) : (localCenter.x * 1.6);
  Vector3 kick((sideBias + randSym(rng_) * 1.8) * hBoost, upKick,
               ((glbPart == "hood" ? 1.8 : localCenter.z * 0.45) + randSym(rng_) * 1.8) * hBoost);
  kick.applyQuaternion(carQuat);

  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.50 + kick.x, std::max(1.4, kick.y), carVel.z * 0.50 + kick.z);
  p.angVel.set(randSym(rng_) * 5.8 * hBoost, randSym(rng_) * 5.2 * hBoost, randSym(rng_) * 5.8 * hBoost);
  p.radius = std::clamp(partRadius * 0.65, 0.14, 0.42);
  worldGroup->add(g);
  debris_.push_back(std::move(p));
  return true;
}

bool VehicleDamageRig::tryDetachBumperIsland(bool front, const Vector3& carPos, const Quaternion& carQuat,
                                             const Vector3& carVel, double impulse) {
  const uint8_t targetTag = front ? 1 : 2;
  // First compute the centroid of all deformed bumper-island vertices across all tracks
  double x0 = 1e9, y0 = 1e9, z0 = 1e9;
  double x1 = -1e9, y1 = -1e9, z1 = -1e9;
  bool any = false;
  Vector3 v;

  for (const MeshTrack& tr : tracks_) {
    if (front ? !tr.hasFrontBumperIsland : !tr.hasRearBumperIsland) continue;
    if (!tr.geom) continue;
    const AttrPtr pos = tr.geom->getAttribute("position");
    if (!pos || pos->count() != tr.islandTag.size()) continue;
    for (size_t i = 0; i < pos->count(); i++) {
      if (tr.islandTag[i] != targetTag) continue;
      v.set(pos->getX(i), pos->getY(i), pos->getZ(i)).applyMatrix4(tr.toRoot);
      x0 = std::min(x0, v.x);
      y0 = std::min(y0, v.y);
      z0 = std::min(z0, v.z);
      x1 = std::max(x1, v.x);
      y1 = std::max(y1, v.y);
      z1 = std::max(z1, v.z);
      any = true;
    }
  }
  if (!any) return false;

  const Vector3 center((x0 + x1) * 0.5, (y0 + y1) * 0.5, (z0 + z1) * 0.5);
  auto g = make<Group>();
  g->name = front ? "debris:glb_frontBumper" : "debris:glb_rearBumper";
  int partMeshes = 0;

  for (const MeshTrack& tr : tracks_) {
    if (front ? !tr.hasFrontBumperIsland : !tr.hasRearBumperIsland) continue;
    auto m = tr.mesh.lock();
    if (!m || !tr.geom || !tr.geom->index || !m->material) continue;
    const AttrPtr pos = tr.geom->getAttribute("position");
    const AttrPtr nor = tr.geom->getAttribute("normal");
    const AttrPtr uv = tr.geom->getAttribute("uv");
    const AttrPtr idx = tr.geom->index;
    if (!pos || pos->count() != tr.islandTag.size()) continue;

    std::vector<float> outPos, outNor, outUv;
    std::vector<uint32_t> outIdx;
    std::unordered_map<uint32_t, uint32_t> remap;
    for (size_t t = 0; t + 2 < idx->count(); t += 3) {
      const uint32_t tri[3] = {static_cast<uint32_t>(idx->at(t)),
                               static_cast<uint32_t>(idx->at(t + 1)),
                               static_cast<uint32_t>(idx->at(t + 2))};
      if (tri[0] >= pos->count() || tri[1] >= pos->count() || tri[2] >= pos->count()) continue;
      if (tr.islandTag[tri[0]] != targetTag || tr.islandTag[tri[1]] != targetTag || tr.islandTag[tri[2]] != targetTag) continue;
      for (uint32_t vi : tri) {
        auto [it, ins] = remap.emplace(vi, static_cast<uint32_t>(outPos.size() / 3));
        if (ins) {
          v.set(pos->getX(vi), pos->getY(vi), pos->getZ(vi)).applyMatrix4(tr.toRoot);
          outPos.push_back(static_cast<float>(v.x - center.x));
          outPos.push_back(static_cast<float>(v.y - center.y));
          outPos.push_back(static_cast<float>(v.z - center.z));
          if (nor && vi < nor->count()) {
            outNor.push_back(static_cast<float>(nor->getX(vi)));
            outNor.push_back(static_cast<float>(nor->getY(vi)));
            outNor.push_back(static_cast<float>(nor->getZ(vi)));
          }
          if (uv && vi < uv->count()) {
            outUv.push_back(static_cast<float>(uv->getX(vi)));
            outUv.push_back(static_cast<float>(uv->getY(vi)));
          }
        }
        outIdx.push_back(it->second);
      }
    }
    if (outIdx.empty()) continue;

    auto geo = make<BufferGeometry>();
    geo->setAttribute("position", attr(std::move(outPos), 3));
    if (!outUv.empty()) geo->setAttribute("uv", attr(std::move(outUv), 2));
    geo->setIndex(outIdx);
    geo->computeVertexNormals();
    geo->computeBoundingSphere();
    MaterialPtr mat = tr.origMat ? tr.origMat : m->material;
    auto nm = make<Mesh>(geo, mat);
    nm->castShadow = !mat->transparent;
    g->add(nm);
    partMeshes++;
  }
  if (partMeshes == 0) return false;

  if (debris_.size() >= 32) {
    worldGroup->remove(debris_.front().obj);
    debris_.erase(debris_.begin());
  }

  g->position.copy(center).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  const double hBoost = 1.0 + 0.75 * jbeam_.peakHyperLevel();
  const double zKick = (front ? -1.0 : 1.0) * (1.8 + rand01(rng_) * std::min(4.5, impulse * 0.18)) * hBoost;
  Vector3 kick(randSym(rng_) * 2.8 * hBoost, (2.2 + rand01(rng_) * std::min(4.2, impulse * 0.20)) * hBoost, zKick);
  kick.applyQuaternion(carQuat);

  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.45 + kick.x, std::max(1.2, kick.y), carVel.z * 0.45 + kick.z);
  p.angVel.set(randSym(rng_) * 6.2 * hBoost, randSym(rng_) * 5.8 * hBoost, randSym(rng_) * 6.4 * hBoost);
  p.radius = std::clamp(std::max(y1 - y0, z1 - z0) * 0.36, 0.14, 0.34);
  worldGroup->add(g);
  debris_.push_back(std::move(p));
  return true;
}

void VehicleDamageRig::spawnDebris(const std::string& partName, const Vector3& localPos, const Vector3& dims, int colorHex,
                                   const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse) {
  if (debris_.size() >= 32) {
    worldGroup->remove(debris_.front().obj);
    debris_.erase(debris_.begin());
  }
  auto g = make<Group>();
  g->name = "debris:" + partName;
  MaterialPtr mat = skinmat::make({.color = Color(colorHex)}, [] {
    skinmat::Maps m;
    m.roughness = 0.34;
    m.metallic = 0.28;
    m.allowNoMap = true;
    return m;
  });
  auto mesh = make<Mesh>(buildCrumpledPanelGeometry(dims, rng_), mat);
  mesh->castShadow = true;
  g->add(mesh);
  g->position.copy(localPos).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  Vector3 kick(localPos.x * 1.4 + randSym(rng_) * 2.2, 2.2 + rand01(rng_) * std::min(5.0, impulse * 0.22),
               localPos.z * 0.55 + randSym(rng_) * 2.2);
  kick.applyQuaternion(carQuat);
  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.55 + kick.x, std::max(1.2, kick.y), carVel.z * 0.55 + kick.z);
  p.angVel.set(randSym(rng_) * 6.5, randSym(rng_) * 6.5, randSym(rng_) * 6.5);
  p.radius = std::max(0.12, std::min({dims.x, dims.y, dims.z}) * 0.65);
  worldGroup->add(g);
  debris_.push_back(std::move(p));
}

void VehicleDamageRig::spawnTrimFragments(const std::string& tag, const Vector3& localPos, int colorHex, int count,
                                          const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse) {
  static MaterialPtr darkPlastic = lambert({.color = Color(0x1f2226)});
  static MaterialPtr chromeTrim = skinmat::make({.color = Color(0xbcc4ce)}, [] {
    skinmat::Maps m;
    m.roughness = 0.22;
    m.metallic = 0.90;
    m.allowNoMap = true;
    return m;
  });
  MaterialPtr paintMat = skinmat::make({.color = Color(colorHex)}, [] {
    skinmat::Maps m;
    m.roughness = 0.35;
    m.metallic = 0.25;
    m.allowNoMap = true;
    return m;
  });

  for (int i = 0; i < count; i++) {
    if (debris_.size() >= 32) {
      worldGroup->remove(debris_.front().obj);
      debris_.erase(debris_.begin());
    }
    auto g = make<Group>();
    g->name = "debris:" + tag + "_" + std::to_string(i);
    const double sx = 0.09 + rand01(rng_) * 0.11;
    const double sy = 0.018 + rand01(rng_) * 0.025;
    const double sz = 0.06 + rand01(rng_) * 0.09;
    MaterialPtr mat = (i == 0) ? darkPlastic : (i == 1 ? chromeTrim : paintMat);
    auto mesh = make<Mesh>(buildCrumpledPanelGeometry(Vector3(sx, sy, sz), rng_), mat);
    mesh->castShadow = true;
    g->add(mesh);

    Vector3 lp(localPos.x + randSym(rng_) * 0.45, localPos.y + randSym(rng_) * 0.14, localPos.z + randSym(rng_) * 0.10);
    g->position.copy(lp).applyQuaternion(carQuat).add(carPos);
    g->quaternion.copy(carQuat);

    Vector3 kick(randSym(rng_) * 3.8, 1.8 + rand01(rng_) * std::min(4.8, impulse * 0.22),
                 (localPos.z < 0 ? -1.0 : 1.0) * (1.2 + rand01(rng_) * 2.6) + randSym(rng_) * 1.5);
    kick.applyQuaternion(carQuat);
    DebrisPiece p;
    p.obj = g;
    p.vel.set(carVel.x * 0.45 + kick.x, std::max(1.0, kick.y), carVel.z * 0.45 + kick.z);
    p.angVel.set(randSym(rng_) * 9.5, randSym(rng_) * 9.5, randSym(rng_) * 9.5);
    p.radius = 0.07;
    p.life = 14.0;
    worldGroup->add(g);
    debris_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnWheelDebris(int corner, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel) {
  if (debris_.size() >= 32) {
    worldGroup->remove(debris_.front().obj);
    debris_.erase(debris_.begin());
  }

  auto g = make<Group>();
  g->name = "debris:wheel_" + std::to_string(corner);

  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();

  Vector3 localHub((corner % 2 == 0) ? -width_ * 0.46 : width_ * 0.46, 0.34,
                   (corner < 2) ? (zFront_ + length_ * 0.20) : (zRear_ - length_ * 0.20));
  double wheelRad = 0.32;
  if (expActive) {
    rig->wheelLocalPos(corner, localHub, wheelRad);
  }

  ObjectPtr glbWheel = expActive ? cloneGlbWheel(rig, corner) : nullptr;
  if (glbWheel) g->add(glbWheel);
  else g->add(buildDetailedWheelFallback(wheelRad));

  g->position.copy(localHub).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  const double sideSign = (corner % 2 == 0) ? -1.0 : 1.0;
  const double hBoost = 1.0 + 0.50 * jbeam_.peakHyperLevel();
  Vector3 out(sideSign * (2.6 + rand01(rng_) * 1.8) * hBoost, (2.2 + rand01(rng_) * 1.2) * hBoost,
              ((corner < 2 ? 1.4 : -0.5) * (1.0 + rand01(rng_) * 1.4)) * hBoost);
  out.applyQuaternion(carQuat);

  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.45 + out.x, (2.0 + rand01(rng_) * 1.8) * hBoost, carVel.z * 0.45 + out.z);
  p.angVel.set(randSym(rng_) * 11.0 * hBoost, randSym(rng_) * 6.0 * hBoost, randSym(rng_) * 9.5 * hBoost);
  p.radius = std::clamp(wheelRad, 0.24, 0.56);
  worldGroup->add(g);
  debris_.push_back(std::move(p));
}

void VehicleDamageRig::spawnSparks(const Vector3& worldPt, const Vector3& worldNormal, int count) {
  GeometryPtr geo = sparkStreakGeometry();
  TexturePtr tex = sparkStreakTexture();
  for (int i = 0; i < count && particles_.size() < 260; i++) {
    const int hex = (i % 3 == 0) ? 0xfff0b0 : ((i % 3 == 1) ? 0xffcc48 : 0xff9228);
    MaterialPtr mat = basic({.color = Color(hex),
                             .map = tex,
                             .transparent = true,
                             .opacity = 0.96,
                             .side = Side::Double,
                             .depthWrite = false,
                             .toneMapped = false,
                             .blending = Blending::Additive});
    auto m = make<Mesh>(geo, mat);
    m->position.set(worldPt.x + randSym(rng_) * 0.12, worldPt.y + randSym(rng_) * 0.12, worldPt.z + randSym(rng_) * 0.12);
    m->renderOrder = 6;

    Particle p;
    p.obj = m;
    p.mat = mat;
    p.kind = ParticleKind::Spark;
    p.vel.set(-worldNormal.x * (3.8 + rand01(rng_) * 5.2) + randSym(rng_) * 7.5,
              1.8 + rand01(rng_) * 6.0,
              -worldNormal.z * (3.8 + rand01(rng_) * 5.2) + randSym(rng_) * 7.5);
    p.life = 0.22 + rand01(rng_) * 0.44;
    p.maxLife = p.life;
    p.baseOpacity = 0.98;
    p.baseScale = 0.8 + rand01(rng_) * 0.6;
    p.gravity = true;

    const double spd = p.vel.length();
    const double len = std::clamp(spd * 0.048 * p.baseScale, 0.18, 0.72);
    m->scale.set(0.85, 0.85, len);
    if (spd > 0.1) m->lookAt(m->position.x + p.vel.x, m->position.y + p.vel.y, m->position.z + p.vel.z);

    worldGroup->add(m);
    particles_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnGlassShards(const Vector3& worldPt, const Vector3& carVel, int count) {
  static GeometryPtr shardGeo = boxGeometry(0.036, 0.005, 0.026);
  static MaterialPtr shardMat = phong({.color = Color(0xd8f0ff),
                                       .transparent = true,
                                       .opacity = 0.62,
                                       .specular = Color(0xffffff),
                                       .shininess = 110});
  for (int i = 0; i < count && particles_.size() < 260; i++) {
    auto m = make<Mesh>(shardGeo, shardMat);
    m->position.set(worldPt.x + randSym(rng_) * 0.45, worldPt.y + randSym(rng_) * 0.15, worldPt.z + randSym(rng_) * 0.25);
    m->rotation.set(rand01(rng_) * 6.28, rand01(rng_) * 6.28, rand01(rng_) * 6.28);
    Particle p;
    p.obj = m;
    p.kind = ParticleKind::Glass;
    p.vel.set(carVel.x * 0.35 + randSym(rng_) * 3.4, 1.4 + rand01(rng_) * 2.4, carVel.z * 0.35 + randSym(rng_) * 3.4);
    p.life = 1.6 + rand01(rng_) * 1.2;
    p.maxLife = p.life;
    p.spin = randSym(rng_) * 10.0;
    p.gravity = true;
    worldGroup->add(m);
    particles_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnFluidSplash(const Vector3& worldPt, int colorHex, int count) {
  TexturePtr tex = splashDropTexture();
  for (int i = 0; i < count && particles_.size() < 260; i++) {
    MaterialPtr mat = spriteMaterial({.color = Color(colorHex),
                                      .map = tex,
                                      .transparent = true,
                                      .opacity = 0.82,
                                      .depthWrite = false});
    mat->rotation = rand01(rng_) * 6.28;
    auto sp = make<Sprite>(mat);
    sp->position.set(worldPt.x + randSym(rng_) * 0.18, worldPt.y + 0.15 + rand01(rng_) * 0.35, worldPt.z + randSym(rng_) * 0.18);
    const double sc = 0.09 + rand01(rng_) * 0.11;
    sp->scale.set(sc, sc, 1.0);
    sp->renderOrder = 5;

    Particle p;
    p.obj = sp;
    p.mat = mat;
    p.kind = ParticleKind::Splash;
    p.vel.set(randSym(rng_) * 3.2, 1.4 + rand01(rng_) * 2.2, randSym(rng_) * 3.2);
    p.life = 0.25 + rand01(rng_) * 0.20;
    p.maxLife = p.life;
    p.baseScale = sc;
    p.grow = 1.1;
    p.baseOpacity = 0.80;
    p.spin = randSym(rng_) * 3.0;
    p.gravity = true;
    worldGroup->add(sp);
    particles_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnFluidPuddle(const Vector3& worldPt, int colorHex, double radius, double groundY) {
  if (puddles_.size() >= 36) {
    worldGroup->remove(puddles_.front());
    puddles_.erase(puddles_.begin());
  }
  const int variant = static_cast<int>(rng_ & 3u);
  (void)rand01(rng_);
  TexturePtr tex = puddleTexture(variant);

  MaterialParams mp;
  mp.color = Color(colorHex);
  mp.map = tex;
  mp.transparent = true;
  mp.opacity = 0.86;
  mp.depthWrite = false;
  mp.alphaTest = 0.02;
  mp.polygonOffset = true;
  mp.polygonOffsetFactor = -2;
  mp.polygonOffsetUnits = -4;
  MaterialPtr mat = skinmat::make(mp, [] {
    skinmat::Maps m;
    m.roughness = 0.09;
    m.metallic = 0.04;
    m.allowNoMap = false;
    return m;
  });

  const double diam = std::clamp(radius * 2.25, 0.45, 2.6);
  auto decal = make<Mesh>(planeGeometry(diam, diam * (0.86 + rand01(rng_) * 0.28)), mat);
  decal->rotation.set(-PI * 0.5, 0.0, rand01(rng_) * 2.0 * PI);
  decal->position.set(worldPt.x, groundY + 0.015, worldPt.z);
  decal->receiveShadow = true;
  decal->renderOrder = 2;
  worldGroup->add(decal);
  puddles_.push_back(decal);
}

void VehicleDamageRig::addFluidSpill(const Vector3& worldPt, int colorHex, double radius, double groundY) {
  const double gy = (groundY > -1e8) ? groundY : worldPt.y;
  const double r = (radius > 0.05) ? radius : (0.58 + rand01(rng_) * 0.34);
  spawnFluidPuddle(worldPt, colorHex, r, gy);
  Vector3 offPt(worldPt.x + randSym(rng_) * r * 0.55, gy, worldPt.z + randSym(rng_) * r * 0.55);
  spawnFluidPuddle(offPt, colorHex, r * 0.65, gy);
  spawnFluidSplash(Vector3(worldPt.x, gy + 0.35, worldPt.z), colorHex, 10);
}

void VehicleDamageRig::step(const VehicleHealth& health, const Vector3& carWorldPos, const Quaternion& carWorldQuat,
                            double dt, double now, const std::function<double(double, double)>& heightAt) {
  const double h = std::clamp(dt, 0.0, 0.1);
  if (h <= 0.0) return;

  // Estimate live vehicle velocity for panel inertia & wheel/bumper scraping sparks
  if (hasPrevCarPos_) {
    estCarVel_.set((carWorldPos.x - prevCarPos_.x) / h,
                   (carWorldPos.y - prevCarPos_.y) / h,
                   (carWorldPos.z - prevCarPos_.z) / h);
  } else {
    estCarVel_.set(0, 0, 0);
    hasPrevCarPos_ = true;
  }
  prevCarPos_.copy(carWorldPos);

  syncTargetRig();

  // 1. Advance the sub-stepped (1/240 s) 3D JBeam elastoplastic buckling solver (scales naturally with F8 slow-mo!)
  const bool cageMoved = jbeam_.step(h, now);

  // 2. Advance 4-stage panel damage lifecycle (Intact -> Deformed -> Dangling -> Detached)
  updatePanelLifecycle(health, carWorldPos, carWorldQuat, estCarVel_, h, heightAt);

  // 3. Smoothly skin captured GLB/procedural meshes + under-hood internals whenever cage or dangling bumpers moved
  if (cageMoved || jbeam_.dirty() ||
      panels_[static_cast<size_t>(PanelSlot::FrontBumper)].stage == PanelStage::Dangling ||
      panels_[static_cast<size_t>(PanelSlot::RearBumper)].stage == PanelStage::Dangling) {
    updateDeformedMeshes(false);
    updateInternalsFromJBeam();
  }

  // 4. Sync wheel camber/toe/offset, rim sparks & per-corner headlight/taillight kill/flicker
  updateLampAndWheelCascade(health, carWorldPos, carWorldQuat, estCarVel_, h);

  // 5. Radiator fan spin & windshield crack overlay
  if (fanBlade_) fanBlade_->rotation.z = health.fanAngle;
  if (crackOverlay_ && crackMat_) {
    const double crackLvl = std::max(health.windscreenCrack, clamp01(jbeam_.cascade().maxNodeDisp * 1.15 - 0.15));
    const bool show = crackLvl > 0.08;
    crackOverlay_->visible = show;
    if (show) crackMat_->opacity = std::clamp(crackLvl * 0.92, 0.0, 0.92);
  }

  // 6. Pressurized radiator rupture steam plume + dark engine smoke (anchored to LIVE crushed engine bay!)
  const JBeamCascade& cas = jbeam_.cascade();
  const double hyperLvl = jbeam_.peakHyperLevel();
  const Vector3 bayCorePos = jbeam_.nodes()[JB_F_CORE_C].pos;
  const Vector3 bayEngPos = jbeam_.nodes()[JB_F_ENG_C].pos;
  const bool radBurst = cas.radiatorRuptured;
  const bool steaming = radBurst || health.coolantTemp > 103.0 || health.engineHealth < 0.45;
  if (steaming && !targetRoot_.expired()) {
    // Immediate pressurized white steam jet burst + large coolant/oil spills when radiator/sump ruptures!
    if (radBurst && !radiatorBurstSpawned_) {
      radiatorBurstSpawned_ = true;
      double gy = carWorldPos.y;
      Vector3 spillPt(bayCorePos.x, 0.2, bayCorePos.z);
      spillPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      if (heightAt) {
        const double s = heightAt(spillPt.x, spillPt.z);
        if (std::isfinite(s)) gy = s;
      }
      const double coolRad = (hyperLvl > 0.18) ? 0.92 : 0.56;
      spawnFluidPuddle(spillPt, 0x1e7a52, coolRad, gy);
      if (hyperLvl > 0.18) {
        Vector3 spill2(bayCorePos.x - 0.55, 0.2, bayCorePos.z + 0.35);
        spill2.applyQuaternion(carWorldQuat).add(carWorldPos);
        spawnFluidPuddle(spill2, 0x1a724d, 0.68, gy);
      }
      steamAccum_ += (hyperLvl > 0.18) ? 9.0 : 5.0;  // immediate visible pressurized plume!
    }
    if (cas.oilPanRuptured && !oilBurstSpawned_) {
      oilBurstSpawned_ = true;
      double gy = carWorldPos.y;
      Vector3 spillPt(bayEngPos.x + 0.22, 0.2, bayEngPos.z);
      spillPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      if (heightAt) {
        const double s = heightAt(spillPt.x, spillPt.z);
        if (std::isfinite(s)) gy = s;
      }
      const double oilRad = (hyperLvl > 0.18) ? 0.86 : 0.48;
      spawnFluidPuddle(spillPt, 0x12100e, oilRad, gy);
      if (hyperLvl > 0.18) {
        Vector3 spill2(bayEngPos.x + 0.58, 0.2, bayEngPos.z + 0.30);
        spill2.applyQuaternion(carWorldQuat).add(carWorldPos);
        spawnFluidPuddle(spill2, 0x161412, 0.62, gy);
      }
    }

    const double rate = radBurst ? (22.0 + 14.0 * hyperLvl) : (health.coolantTemp > 112.0 ? 11.0 : 5.5);
    steamAccum_ += h * rate;
    TexturePtr cloudTex = smokeCloudTexture();
    while (steamAccum_ >= 1.0 && particles_.size() < 260) {
      steamAccum_ -= 1.0;
      // Mix dense dark engine/oil smoke into white radiator steam on catastrophic hyper-velocity engine-bay crushes!
      const bool catastrophicSmoke = (hyperLvl > 0.15 || health.engineHealth < 0.35) && (rand01(rng_) < (0.28 + 0.20 * hyperLvl));
      const bool darkSmoke = catastrophicSmoke || (!radBurst && health.engineHealth < 0.42 && health.coolantTemp < 110.0);
      const int colHex = darkSmoke ? (rand01(rng_) > 0.45 ? 0x22252b : 0x363a42) : 0xf4f8fc;
      const double baseOp = darkSmoke ? (0.70 + 0.12 * hyperLvl) : (radBurst ? 0.84 : 0.60);
      MaterialPtr mat = spriteMaterial({.color = Color(colHex),
                                        .map = cloudTex,
                                        .transparent = true,
                                        .opacity = 0.0,
                                        .depthWrite = false});
      mat->rotation = rand01(rng_) * 2.0 * PI;
      auto sp = make<Sprite>(mat);
      Vector3 hoodPt(bayCorePos.x + randSym(rng_) * (width_ * 0.26),
                     std::min(yMin_ + 1.25, std::max(bayCorePos.y + 0.22, yMin_ + height_ * 0.56)),
                     0.5 * (bayCorePos.z + bayEngPos.z) + randSym(rng_) * 0.24);
      hoodPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      sp->position.copy(hoodPt);
      const double initSc = (radBurst ? (0.46 + 0.16 * hyperLvl) : 0.30) + rand01(rng_) * 0.22;
      sp->scale.set(initSc, initSc, 1.0);
      sp->renderOrder = 6;

      Particle p;
      p.obj = sp;
      p.mat = mat;
      p.kind = ParticleKind::Smoke;
      p.vel.set(randSym(rng_) * (0.55 + 0.45 * hyperLvl), (radBurst ? 2.25 : 1.35) + rand01(rng_) * 1.25,
                randSym(rng_) * (0.55 + 0.45 * hyperLvl));
      p.life = 1.8 + rand01(rng_) * 0.9;
      p.maxLife = p.life;
      p.baseScale = initSc;
      p.grow = radBurst ? (3.6 + 0.8 * hyperLvl) : 3.2;
      p.baseOpacity = baseOp;
      p.spin = randSym(rng_) * 0.65;
      p.gravity = false;
      worldGroup->add(sp);
      particles_.push_back(std::move(p));
    }
  }

  // 7. Ongoing coolant and engine-oil leak trail beneath damaged engine bay
  const bool coolantLeak = (cas.radiatorRuptured || health.fluidLeakCoolant) && health.coolantLevel > 0.02;
  const bool oilLeak = (cas.oilPanRuptured || health.fluidLeakOil) && health.oilLevel > 0.02;
  if (coolantLeak || oilLeak) {
    puddleAccum_ += h;
    if (puddleAccum_ > 1.05) {
      puddleAccum_ = 0.0;
      Vector3 leakPt(bayEngPos.x + randSym(rng_) * 0.34, 0.2, bayEngPos.z + randSym(rng_) * 0.24);
      leakPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      double gy = carWorldPos.y;
      if (heightAt) {
        const double s = heightAt(leakPt.x, leakPt.z);
        if (std::isfinite(s)) gy = s;
      }
      if (coolantLeak) spawnFluidPuddle(leakPt, 0x1e7a52, 0.46 + 0.28 * hyperLvl + rand01(rng_) * 0.24, gy);
      if (oilLeak) spawnFluidPuddle(leakPt, 0x12100e, 0.40 + 0.26 * hyperLvl + rand01(rng_) * 0.22, gy);
    }
  }

  // 8. Multi-bounce tumbling 3D rigid-body debris physics with ground restitution, friction & metallic contact sparks!
  for (auto it = debris_.begin(); it != debris_.end();) {
    it->life -= h;
    if (it->life <= 0.0) {
      worldGroup->remove(it->obj);
      it = debris_.erase(it);
      continue;
    }
    it->vel.y -= 9.81 * h;
    it->obj->position.x += it->vel.x * h;
    it->obj->position.y += it->vel.y * h;
    it->obj->position.z += it->vel.z * h;
    double gy = carWorldPos.y;
    if (heightAt) {
      const double s = heightAt(it->obj->position.x, it->obj->position.z);
      if (std::isfinite(s)) gy = s;
    }
    if (it->obj->position.y < gy + it->radius) {
      it->obj->position.y = gy + it->radius;
      if (it->vel.y < -0.55) {
        // Emit metallic impact sparks on hard asphalt bounce!
        if (it->vel.y < -1.15 && it->bounces < 4) {
          spawnSparks(Vector3(it->obj->position.x, gy + 0.03, it->obj->position.z), Vector3(0, -1, 0), 4);
        }
        it->vel.y = -it->vel.y * 0.38;
        it->bounces++;
        // Tangential spin kick on ground strike
        it->angVel.x += randSym(rng_) * 1.8;
        it->angVel.z += randSym(rng_) * 1.8;
      } else {
        it->vel.y = 0.0;
      }
      const double damp = std::max(0.0, 1.0 - 4.0 * h);
      it->vel.x *= damp;
      it->vel.z *= damp;
      it->angVel.multiplyScalar(damp);
    }
    it->obj->rotation.x += it->angVel.x * h;
    it->obj->rotation.y += it->angVel.y * h;
    it->obj->rotation.z += it->angVel.z * h;
    ++it;
  }

  // 9. Update sparks, glass shards, steam/smoke clouds, and fluid splashes
  for (auto it = particles_.begin(); it != particles_.end();) {
    it->life -= h;
    if (it->life <= 0.0) {
      worldGroup->remove(it->obj);
      it = particles_.erase(it);
      continue;
    }
    if (it->gravity) it->vel.y -= 9.81 * h;
    it->obj->position.x += it->vel.x * h;
    it->obj->position.y += it->vel.y * h;
    it->obj->position.z += it->vel.z * h;

    const double age = clamp01(1.0 - it->life / std::max(0.05, it->maxLife));
    if (it->kind == ParticleKind::Spark) {
      double gy = carWorldPos.y;
      if (heightAt) {
        const double s = heightAt(it->obj->position.x, it->obj->position.z);
        if (std::isfinite(s)) gy = s;
      }
      if (it->obj->position.y < gy + 0.025) {
        it->obj->position.y = gy + 0.025;
        if (it->vel.y < -0.4) it->vel.y = -it->vel.y * 0.42;
        else it->vel.y = 0.0;
        it->vel.x *= std::max(0.0, 1.0 - 2.2 * h);
        it->vel.z *= std::max(0.0, 1.0 - 2.2 * h);
      }
      const double spd = it->vel.length();
      const double streakLen = std::clamp(spd * 0.048 * it->baseScale * (1.0 - age * 0.45), 0.10, 0.72);
      const double thick = std::max(0.35, 1.0 - age * 0.55);
      it->obj->scale.set(thick, thick, streakLen);
      if (spd > 0.15) {
        it->obj->lookAt(it->obj->position.x + it->vel.x, it->obj->position.y + it->vel.y, it->obj->position.z + it->vel.z);
      }
      if (it->mat) it->mat->opacity = it->baseOpacity * std::pow(1.0 - age, 0.85);
    } else if (it->kind == ParticleKind::Smoke) {
      it->vel.x *= std::max(0.0, 1.0 - 0.55 * h);
      it->vel.z *= std::max(0.0, 1.0 - 0.55 * h);
      const double sc = it->baseScale * (1.0 + age * it->grow);
      it->obj->scale.set(sc, sc, 1.0);
      if (it->mat) {
        it->mat->rotation += it->spin * h;
        const double fadeIn = std::min(1.0, age / 0.14);
        const double fadeOut = std::pow(1.0 - age, 1.35);
        it->mat->opacity = it->baseOpacity * fadeIn * fadeOut;
      }
    } else if (it->kind == ParticleKind::Splash) {
      const double sc = it->baseScale * (1.0 + age * it->grow);
      it->obj->scale.set(sc, sc, 1.0);
      if (it->mat) {
        it->mat->rotation += it->spin * h;
        it->mat->opacity = it->baseOpacity * (1.0 - age);
      }
    } else if (it->kind == ParticleKind::Glass) {
      double gy = carWorldPos.y;
      if (heightAt) {
        const double s = heightAt(it->obj->position.x, it->obj->position.z);
        if (std::isfinite(s)) gy = s;
      }
      if (it->obj->position.y < gy + 0.012) {
        it->obj->position.y = gy + 0.012;
        it->vel.set(it->vel.x * 0.4, 0.0, it->vel.z * 0.4);
        it->spin *= 0.2;
      } else {
        it->obj->rotation.x += it->spin * h;
        it->obj->rotation.y += it->spin * 0.7 * h;
      }
    }
    ++it;
  }
}

void VehicleDamageRig::repair() {
  // 1. Restore exact factory JBeam chassis cage
  jbeam_.reset();

  // 2. Restore exact bitwise original GLB/procedural vertex positions, normals & materials
  for (MeshTrack& tr : tracks_) {
    auto m = tr.mesh.lock();
    if (tr.geom) {
      if (AttrPtr pos = tr.geom->getAttribute("position"); pos && tr.restPos && pos->length() == tr.restPos->length()) {
        for (size_t i = 0; i < pos->length(); i++) pos->put(i, tr.restPos->at(i));
        pos->needsUpdate();
      }
      if (AttrPtr nor = tr.geom->getAttribute("normal"); nor && tr.restNor && nor->length() == tr.restNor->length()) {
        for (size_t i = 0; i < nor->length(); i++) nor->put(i, tr.restNor->at(i));
        nor->needsUpdate();
      }
      if (tr.scuffReady) {
        if (tr.hadOrigColor && tr.restCol) {
          if (AttrPtr col = tr.geom->getAttribute("color"); col && col->length() == tr.restCol->length()) {
            for (size_t i = 0; i < col->length(); i++) col->put(i, tr.restCol->at(i));
            col->needsUpdate();
          }
        } else {
          tr.geom->deleteAttribute("color");
        }
      }
      tr.geom->computeBoundingSphere();
    }
    if (m && tr.scuffReady) {
      if (tr.origMat) m->material = tr.origMat;
      if (!tr.origMats.empty()) m->materials = tr.origMats;
    }
    tr.scuffReady = false;
  }
  for (const RigidPartTrack& rp : rigidParts_) {
    if (auto o = rp.obj.lock()) {
      o->position.copy(rp.restPos);
      o->rotation.set(rp.restRot.x, rp.restRot.y, rp.restRot.z);
    }
  }

  // 3. Clear all tumbling debris, sparks, steam, glass & fluid puddles
  for (const auto& d : debris_)
    if (d.obj) worldGroup->remove(d.obj);
  debris_.clear();
  for (const auto& p : particles_)
    if (p.obj) worldGroup->remove(p.obj);
  particles_.clear();
  for (const auto& pd : puddles_)
    if (pd) worldGroup->remove(pd);
  puddles_.clear();

  impactHistory_.clear();
  for (PanelState& ps : panels_) ps = PanelState{};
  detachedWheels_.fill(false);
  lampShatterSpawned_.fill(false);
  radiatorBurstSpawned_ = false;
  oilBurstSpawned_ = false;
  frontTrimSpawned_ = false;
  rearTrimSpawned_ = false;
  lastImpactSpeed_ = 0.0;
  hasPrevCarPos_ = false;
  estCarVel_.set(0, 0, 0);
  totalDisp_ = 0.0;
  maxDisp_ = 0.0;
  steamAccum_ = 0.0;
  puddleAccum_ = 0.0;
  rimSparkAccum_ = 0.0;

  if (crackOverlay_) crackOverlay_->visible = false;
  updateInternalsFromJBeam();

  // 4. Restore all hidden/dangling panels, bent/detached wheels, mirrors & killed corner lamps on GLB
  if (ExpVehicleRig* rig = resolveExpRig()) {
    rig->clearDamage();
  }
  if (auto* pc = dynamic_cast<PlayerCar*>(target_)) {
    for (const auto& wg : pc->exterior.wheels) {
      if (!wg) continue;
      wg->visible = !pc->exterior.experimentalActive() && !pc->exterior.primitive();
      wg->rotation.z = 0.0;
      wg->rotation.y = 0.0;
    }
  }
}

}  // namespace fs
