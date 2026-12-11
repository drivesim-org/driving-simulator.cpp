// SPDX-License-Identifier: AGPL-3.0-only
#include "render/damage.h"

#include <algorithm>
#include <cctype>
#include <cmath>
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

/** Паутина трещин на триплексе лобового стекла (процедурная альфа-текстура). */
TexturePtr shatterTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  Canvas cv(256, 256);
  Ctx2D g = cv.getContext2D();
  g.clearRect(0, 0, 256, 256);
  const double cx = 112.0, cy = 136.0;

  // Белёсый очаг удара триплекса в центре паутины
  CanvasGradient core = g.createRadialGradient(cx, cy, 2.0, cx, cy, 34.0);
  core.addColorStop(0.0, "rgba(240, 248, 255, 0.78)");
  core.addColorStop(0.45, "rgba(220, 236, 248, 0.32)");
  core.addColorStop(1.0, "rgba(220, 236, 248, 0.0)");
  g.fillStyle(core);
  g.beginPath();
  g.arc(cx, cy, 34.0, 0, PI * 2.0);
  g.fill();

  // Основные радиальные трещины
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
  // Концентрические кольца разрыва плёнки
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

/** Текстура вытянутого светящегося шлейфа искры (бело-жёлтое ядро + оранжевый ореол, плавный спад в 0 по краям). */
TexturePtr sparkStreakTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int W = 64, H = 32;
  std::vector<uint8_t> px(W * H * 4, 0);
  for (int y = 0; y < H; y++) {
    const double v = (y + 0.5) / H * 2.0 - 1.0;  // поперёк шлейфа [-1..1]
    for (int x = 0; x < W; x++) {
      const double u = (x + 0.5) / W;            // вдоль шлейфа [0..1] (0 = хвост, 1 = горячий кончик)
      // Асимметричный профиль вдоль шлейфа: плавный длинный хвост, яркая головка около u = 0.82
      const double along = (u < 0.82) ? std::pow(u / 0.82, 1.35) : std::pow((1.0 - u) / 0.18, 0.75);
      const double across = std::exp(-v * v * 7.5);
      const double halo = std::pow(std::max(0.0, 1.0 - std::abs(v)), 2.4) * 0.55;
      const double core = std::exp(-v * v * 28.0) * std::pow(along, 0.8);
      const double intensity = std::clamp(along * (across + halo), 0.0, 1.0);
      // От бело-жёлтого в ядре к насыщенно-оранжевому на ореоле
      const double r = std::clamp(1.0, 0.0, 1.0);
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

/** Мягкая радиальная облачная текстура пара/дыма для billboard-спрайтов (без граней и квадратных краёв). */
TexturePtr smokeCloudTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  constexpr int S = 128;
  std::vector<uint8_t> px(S * S * 4, 0);
  // Пять перекрывающихся мягких клубов для органичного объёмного силуэта облака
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
      // Лёгкая подсветка верхней части облака для ощущения объёма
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

/** Текстура всплеска капель жидкости при разрыве бочек или радиатора. */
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

/** Органическая асимметричная текстура глянцевой лужи жидкости (4 варианта с мелкими брызгами по краям). */
TexturePtr puddleTexture(int variant) {
  static std::array<TexturePtr, 4> cache;
  const size_t vIdx = static_cast<size_t>(variant & 3);
  if (cache[vIdx]) return cache[vIdx];

  constexpr int S = 128;
  std::vector<uint8_t> px(S * S * 4, 0);
  const double p1 = 0.9 + vIdx * 1.37;
  const double p2 = 2.1 + vIdx * 0.89;
  const double p3 = 0.4 + vIdx * 2.11;
  // Несколько мелких оторвавшихся капель вокруг основной лужи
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
        // Плавный влажный мениск у кромки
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
      // Плотная более тёмная сердцевина + едва заметный влажный блик вдоль кромки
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

/** Скрещённая пара вытянутых вдоль локальной оси +Z квадов для искры (видна под любым ракурсом камеры). */
GeometryPtr sparkStreakGeometry() {
  static GeometryPtr geo;
  if (geo) return geo;
  constexpr float hw = 0.028f;
  constexpr float z0 = -0.65f, z1 = 0.35f;
  // Плоскость 1 (вдоль X-Z) + плоскость 2 (вдоль Y-Z); UV.u = 0 на хвосте (z0), UV.u = 1 на кончике (z1)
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

/** Смятая листовая панель для процедурного резервного обломка (вместо идеально ровной белой коробки). */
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

/** Детализированное резервное 5-спицевое колесо для процедурных машин без активного GLB. */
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
                          "hazard_button", "decal_drivesim", "engine_"});
}

bool materialAllowsScuff(const Material* m) {
  if (!m) return false;
  if (m->transparent || m->opacity < 0.95) return false;
  const std::string lo = lowerStr(m->name);
  return !containsAny(lo, {"glass", "window", "lens", "headlight", "taillight", "brakelight", "blinker",
                           "indicator", "screen", "cluster", "gauge", "mirror", "beacon", "decal", "lamp"});
}

bool rigHasModelledEngine(const ExpVehicleRig* rig) {
  if (!rig || !rig->active()) return false;
  // 1. Все Blender GLB с открываемым капотом или из линейки авто/грузовиков уже имеют детальный 3D-двигатель
  if (rig->node("Hood_Pivot") || rig->node("Hood") || rig->node("Bonnet_Pivot") || rig->node("Bonnet")) return true;
  const std::string aid = lowerStr(rig->assetId());
  if (containsAny(aid, {"passat", "golf", "bora", "a3", "a4", "astra", "corsa", "e38", "e39", "lupo", "omega",
                        "polo", "sharan", "t4", "vectra", "w140", "w202", "w210", "zafira", "box_truck",
                        "semi_tractor", "sprinter", "kastenwagen", "em_", "bus_", "tractor", "forklift"})) {
    return true;
  }
  // 2. Прямая проверка узлов и материалов `Engine_*` (для нескомпактированных или новых GLB)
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

/** Клонировать реальное 3D-колесо GLB через `ExpVehicleRig::cloneDetachedPart(...)` по имени узла вращения/ступицы. */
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

/** Вычислить ограничивающий шар и локальный центр узла `obj` в СК `root`. */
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

/** Подготовить клонированный материал с поддержкой vertexColors (сохраняя PBR shader patch). */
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

}  // namespace

VehicleDamageRig::VehicleDamageRig() { worldGroup->name = "damage:worldFx"; }

VehicleDamageRig::~VehicleDamageRig() { repair(); }

ExpVehicleRig* VehicleDamageRig::resolveExpRig() const {
  if (explicitExpRig_) return explicitExpRig_;
  if (auto* pc = dynamic_cast<PlayerCar*>(target_)) return pc->exterior.expRig();
  return nullptr;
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
  width_ = std::clamp(width, 1.3, 2.6);
  height_ = std::clamp(height, 1.1, 3.8);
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
  width_ = std::clamp(width, 1.3, 2.6);
  height_ = std::clamp(height, 1.1, 3.8);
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
    }
    if (m && tr.scuffReady) {
      if (tr.origMat) m->material = tr.origMat;
      if (!tr.origMats.empty()) m->materials = tr.origMats;
    }
  }
  tracks_.clear();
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

  // Перестраиваем подкапотные элементы под точные габариты нового GLB / LOD (и скрываем дубль ДВС при наличии Engine_*)
  if (internals_) root->remove(internals_);
  if (crackOverlay_) root->remove(crackOverlay_);
  buildInternals();
  root->add(internals_);
  root->add(crackOverlay_);

  // Очищаем устаревшие ссылки на старую геометрию LOD1/процедурную и перезахватываем актуальный кузов
  clearTracks();
  totalDisp_ = 0.0;
  captureDeformableMeshes();

  // Восстанавливаем все накопленные сминания и оторванные детали на новом LOD без потери повреждений!
  for (const LocalImpact& past : impactHistory_) {
    applyDeformation(past);
  }
  if (expNow && rig) {
    if (detachedFlags_[2]) rig->setPartDetached("hood", true);
    if (detachedFlags_[5]) rig->setPartDetached("door_fl", true);
    if (detachedFlags_[6]) rig->setPartDetached("door_fr", true);
    if (detachedFlags_[7]) rig->setPartDetached("trunk", true);
    if (detachedFlags_[8]) rig->setPartDetached("door_rl", true);
    if (detachedFlags_[9]) rig->setPartDetached("door_rr", true);
  }
}

void VehicleDamageRig::buildInternals() {
  internals_ = make<Group>();
  internals_->name = "damage:internals";

  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();
  hasGlbEngine_ = expActive && rigHasModelledEngine(rig);

  // При наличии активного GLB выравниваем всю силовую структуру строго по `expRig->localBounds()`
  Vector3 bMin, bMax;
  const bool hasGlbBounds = expActive && rig->localBounds(bMin, bMax);
  const double zF = hasGlbBounds ? bMin.z : (-length_ * 0.5);
  const double zR = hasGlbBounds ? bMax.z : (length_ * 0.5);
  const double zMid = (zF + zR) * 0.5;
  const double len = hasGlbBounds ? std::clamp(zR - zF, 2.4, 12.0) : length_;
  const double wid = hasGlbBounds ? std::clamp(bMax.x - bMin.x, 1.3, 2.65) : width_;
  const double minY = hasGlbBounds ? std::max(0.0, bMin.y) : 0.0;
  const double hgt = hasGlbBounds ? std::clamp(bMax.y - bMin.y, 1.1, 3.8) : height_;
  const double hw = wid * 0.5;
  length_ = len;
  width_ = wid;
  height_ = hgt;
  zFront_ = zF;
  zRear_ = zR;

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

  // 1. Два продольных лонжерона под полом кузова (аккуратно утоплены внутрь габаритов)
  const double railX = hw * 0.42;
  const double railY = minY + 0.30;
  const double railLen = std::max(1.6, len - 0.56);
  for (const double sx : {-railX, railX}) {
    auto rail = make<Mesh>(boxGeometry(0.08, 0.095, railLen), steel);
    rail->position.set(sx, railY, zMid);
    internals_->add(rail);
  }

  // 2. Передний алюминиевый и задний стальной усилители бампера + крэш-боксы
  auto frontBeam = make<Mesh>(boxGeometry(wid * 0.70, 0.095, 0.068), alu);
  frontBeam->position.set(0, minY + 0.40, zF + 0.17);
  internals_->add(frontBeam);
  for (const double sx : {-railX, railX}) {
    auto boxF = make<Mesh>(boxGeometry(0.088, 0.09, 0.18), darkMetal);
    boxF->position.set(sx, minY + 0.38, zF + 0.27);
    internals_->add(boxF);
  }
  auto rearBeam = make<Mesh>(boxGeometry(wid * 0.68, 0.095, 0.065), steel);
  rearBeam->position.set(0, minY + 0.42, zR - 0.17);
  internals_->add(rearBeam);

  // 3. Радиатор охлаждения + кожух + вращающийся электровентилятор (аккуратно ниже линии капота)
  const double radH = hasGlbEngine_ ? 0.25 : 0.30;
  const double radY = minY + (hasGlbEngine_ ? 0.43 : 0.48);
  const double radZ = zF + (hasGlbEngine_ ? 0.27 : 0.32);
  auto rad = make<Mesh>(boxGeometry(wid * 0.42, radH, 0.044), radCore);
  rad->position.set(0, radY, radZ);
  internals_->add(rad);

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

  // 4. Блок ДВС, клапанная крышка, АКБ и бачки — ТОЛЬКО если у GLB нет собственного смоделированного Engine_*!
  //    (На Passat B5 GP, Golf 4, Bora, Actros и др. там уже стоит детальный 3D-двигатель без z-fighting!)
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

  // 5. Четыре стойки McPherson и нижние поперечные рычаги подвески (привязаны к ступицам GLB при наличии)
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
    internals_->add(arm, strut);
  }

  // 6. Оверлей разбитого лобового стекла (выровнен по реальным габаритам кузова)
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
  const double winW = wid * (cabOverTruck ? 0.80 : 0.72);
  const double winH = cabOverTruck ? std::min(0.95, hgt * 0.34) : std::min(0.66, hgt * 0.40);
  crackOverlay_ = make<Mesh>(planeGeometry(winW, winH), crackMat_);
  crackOverlay_->name = "damage:windscreenCrack";
  crackOverlay_->position.set(0, minY + (cabOverTruck ? hgt * 0.66 : hgt * 0.74),
                              cabOverTruck ? (zF + 0.24) : (zF + len * 0.34));
  crackOverlay_->rotation.x = cabOverTruck ? -0.16 : -0.84;
  crackOverlay_->visible = false;
  crackOverlay_->renderOrder = 5;
}

void VehicleDamageRig::captureDeformableMeshes() {
  auto root = targetRoot_.lock();
  if (!root) return;
  root->updateMatrixWorld(true);
  Matrix4 invRoot = root->matrixWorld.clone().invert();

  std::unordered_set<const Mesh*> already;
  for (const MeshTrack& tr : tracks_)
    if (auto sp = tr.mesh.lock()) already.insert(sp.get());

  // При активном GLB обходим именно `expRig->holder`, чтобы не деформировать скрытую процедурную оболочку
  ExpVehicleRig* rig = resolveExpRig();
  ObjectPtr startNode = (rig && rig->active()) ? ObjectPtr(rig->holder) : ObjectPtr(root);

  std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& obj) {
    if (!obj || !obj->visible) return;
    if (skipMeshForDeform(*obj)) return;
    if (obj->type == ObjectType::Mesh) {
      auto m = std::static_pointer_cast<Mesh>(obj);
      if (m && m->geometry && !already.count(m.get())) {
        const AttrPtr pos = m->geometry->getAttribute("position");
        if (pos && pos->count() >= 4 && pos->count() <= 120000) {
          // Клонируем геометрию строго на экземпляр, чтобы общие шаблоны трафика и пулов оставались нетронутыми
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
          // Проверяем, допустимо ли добавлять царапины/оголённый металл на материал этого меша
          if (m->material) {
            tr.allowScuff = materialAllowsScuff(m->material.get());
          } else if (!m->materials.empty()) {
            tr.allowScuff = false;
            for (const MaterialPtr& gm : m->materials)
              if (materialAllowsScuff(gm.get())) tr.allowScuff = true;
          } else {
            tr.allowScuff = false;
          }
          tr.toRoot.multiplyMatrices(invRoot, m->matrixWorld);
          tr.fromRoot = tr.toRoot.clone().invert();
          tracks_.push_back(std::move(tr));
          already.insert(m.get());
        }
      }
    }
    for (const ObjectPtr& ch : obj->children) walk(ch);
  };
  walk(startNode);
}

void VehicleDamageRig::applyDeformation(const LocalImpact& imp) {
  const double energy = std::clamp((imp.speed - 1.8) / 22.0, 0.0, 1.45);
  const double radius = (imp.pole ? 0.68 : 1.08) + energy * 0.56;
  const double maxCrush = std::min(0.60, energy * (imp.pole ? 0.45 : 0.35));
  const double hl = length_ * 0.5;
  const double hw = width_ * 0.5;
  const double zMid = (zFront_ + zRear_) * 0.5;

  Vector3 dir(imp.nx, imp.ny, imp.nz);
  if (dir.lengthSq() < 1e-6) dir.set(0, 0, imp.lz < zMid ? 1 : -1);
  dir.normalize();
  if (imp.roof) dir.set(0, -1, 0);

  Vector3 pt, restPt;
  for (MeshTrack& tr : tracks_) {
    auto m = tr.mesh.lock();
    if (!m || !tr.geom) continue;
    AttrPtr pos = tr.geom->getAttribute("position");
    if (!pos || !tr.restPos || pos->length() != tr.restPos->length()) continue;
    bool touched = false;
    bool colorTouched = false;
    const size_t n = pos->count();
    for (size_t i = 0; i < n; i++) {
      pt.set(pos->getX(i), pos->getY(i), pos->getZ(i));
      pt.applyMatrix4(tr.toRoot);
      const double dx = pt.x - imp.lx;
      const double dy = pt.y - imp.ly;
      const double dz = pt.z - imp.lz;
      const double distSq = dx * dx + dy * dy + dz * dz;
      if (distSq >= radius * radius) continue;
      const double dist = std::sqrt(distSq);

      // Плавный кубический спад + волна металлических заломов
      const double t = 1.0 - dist / radius;
      const double falloff = t * t * (3.0 - 2.0 * t);
      const bool inCabin = !imp.roof && std::abs(pt.z - zMid) < hl * 0.34 && pt.y > 0.55 && pt.y < height_ * 0.85;
      const double zoneStiff = inCabin ? 0.50 : 1.0;
      const double disp = maxCrush * falloff * zoneStiff;
      const double crease = std::sin(pt.x * 16.0 + pt.z * 14.0) * 0.024 * falloff * energy;
      const double hoodBuckle = (!imp.roof && pt.z < zMid - hl * 0.25 && pt.y > 0.62) ? (0.16 * disp) : 0.0;

      pt.x += dir.x * disp + crease * 0.7;
      pt.y += dir.y * disp + hoodBuckle + crease * 0.5;
      pt.z += dir.z * disp + crease * 0.7;

      // Предотвращаем выворачивание вершин на противоположную сторону кузова
      pt.x = std::clamp(pt.x, -hw * 1.12, hw * 1.12);
      pt.y = std::max(0.12, pt.y);
      pt.z = std::clamp(pt.z, zFront_ - 0.14, zRear_ + 0.14);

      // Вычисляем суммарное смещение от заводской геометрии для эффекта содранной краски и оголённого металла
      restPt.set(tr.restPos->getX(i), tr.restPos->getY(i), tr.restPos->getZ(i));
      restPt.applyMatrix4(tr.toRoot);
      const double cumDisp = pt.distanceTo(restPt);

      pt.applyMatrix4(tr.fromRoot);
      pos->setXYZ(i, pt.x, pt.y, pt.z);
      totalDisp_ += disp;
      touched = true;

      if (cumDisp > 0.04 && tr.allowScuff) {
        if (!tr.scuffReady) {
          // Подключаем поэкземплярный атрибут вершинного цвета и клонируем материал с vertexColors = true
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
          const double s = std::clamp((cumDisp - 0.04) / 0.26, 0.0, 1.0);
          // Деликатные потёртости грунта и царапины оголённой стали (в линейном пространстве без провала в черноту)
          const double scratch = 0.5 + 0.5 * std::sin(restPt.x * 47.0 + restPt.z * 39.0 + restPt.y * 61.0);
          const double baseR = tr.hadOrigColor && tr.restCol ? tr.restCol->getX(i) : 1.0;
          const double baseG = tr.hadOrigColor && tr.restCol ? tr.restCol->getY(i) : 1.0;
          const double baseB = tr.hadOrigColor && tr.restCol ? tr.restCol->getZ(i) : 1.0;
          const double creaseMul = 1.0 - s * (0.34 - 0.18 * scratch);
          // Целевой оттенок оголённой шлифованной стали на сильно смятых рёбрах
          const double bareR = 0.46 + 0.24 * scratch;
          const double bareG = 0.48 + 0.24 * scratch;
          const double bareB = 0.52 + 0.25 * scratch;
          const double blendBare = s * (0.28 + 0.30 * scratch);
          const double nr = std::clamp(baseR * creaseMul * (1.0 - blendBare) + bareR * blendBare, 0.30, 1.0);
          const double ng = std::clamp(baseG * creaseMul * (1.0 - blendBare) + bareG * blendBare, 0.31, 1.0);
          const double nb = std::clamp(baseB * creaseMul * (1.0 - blendBare) + bareB * blendBare, 0.33, 1.0);
          col->setXYZ(i, nr, ng, nb);
          colorTouched = true;
        }
      }
    }
    if (touched) {
      pos->needsUpdate();
      tr.geom->computeVertexNormals();
      if (auto nor = tr.geom->getAttribute("normal")) nor->needsUpdate();
      tr.geom->computeBoundingSphere();
      if (colorTouched) {
        if (auto col = tr.geom->getAttribute("color")) col->needsUpdate();
      }
    }
  }
}

void VehicleDamageRig::onImpact(const LocalImpact& imp, const VehicleHealth& health, const Vector3& carWorldPos,
                                const Quaternion& carWorldQuat, const Vector3& carVel, int paintHex) {
  auto root = targetRoot_.lock();
  if (!root || imp.speed < 2.0) return;

  syncTargetRig();
  captureDeformableMeshes();

  if (impactHistory_.size() < 64) impactHistory_.push_back(imp);

  // Сначала сминаем сетку (включая капот, двери и крышку багажника), чтобы оторванные GLB-панели отлетали уже помятыми!
  applyDeformation(imp);

  Vector3 dir(imp.nx, imp.ny, imp.nz);
  if (dir.lengthSq() < 1e-6) dir.set(0, 0, imp.lz < 0 ? 1 : -1);
  dir.normalize();
  if (imp.roof) dir.set(0, -1, 0);

  Vector3 worldPt(imp.lx, imp.ly, imp.lz);
  worldPt.applyQuaternion(carWorldQuat).add(carWorldPos);
  Vector3 worldDir = dir.clone().applyQuaternion(carWorldQuat);

  // Искры при умеренных и сильных ударах металла
  if (imp.speed > 4.2) {
    spawnSparks(worldPt, worldDir, std::min(30, 8 + static_cast<int>(imp.speed * 0.95)));
  }
  // Осколки стекла при растрескивании лобового
  if (health.windscreenCrack > 0.22 && imp.speed > 6.0) {
    Vector3 winPt(0, height_ * 0.74, zFront_ + length_ * 0.34);
    winPt.applyQuaternion(carWorldQuat).add(carWorldPos);
    spawnGlassShards(winPt, carVel, 12);
  }

  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();
  const double hw = width_ * 0.5;
  const double frontAvg = (health.zoneCrush[0] + health.zoneCrush[1] + health.zoneCrush[2]) / 3.0;
  const double rearAvg = (health.zoneCrush[5] + health.zoneCrush[6] + health.zoneCrush[7]) / 3.0;

  // Передний бампер / решётка радиатора: на GLB вместо плоской белой доски отлетают фрагменты решётки/облицовки
  if (!detachedFlags_[0] && (health.zoneCrush[1] > 0.45 || frontAvg > 0.40)) {
    detachedFlags_[0] = true;
    if (expActive) {
      spawnTrimFragments("frontTrim", Vector3(0, 0.38, zFront_ - 0.04), paintHex, 4, carWorldPos, carWorldQuat, carVel, imp.speed);
    } else {
      spawnDebris("frontBumper", Vector3(0, 0.36, zFront_ - 0.04), Vector3(width_ * 0.90, 0.24, 0.20), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
    }
  }
  // Задний бампер
  if (!detachedFlags_[1] && (health.zoneCrush[6] > 0.45 || rearAvg > 0.40)) {
    detachedFlags_[1] = true;
    if (expActive) {
      spawnTrimFragments("rearTrim", Vector3(0, 0.40, zRear_ + 0.04), paintHex, 3, carWorldPos, carWorldQuat, carVel, imp.speed);
    } else {
      spawnDebris("rearBumper", Vector3(0, 0.38, zRear_ + 0.04), Vector3(width_ * 0.90, 0.26, 0.18), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
    }
  }
  // Капот: настоящий смятый GLB-капот срывается с петель и исчезает с кузова, открывая подкапотное пространство!
  if (!detachedFlags_[2] && (health.zoneCrush[1] > 0.65 || frontAvg > 0.56)) {
    detachedFlags_[2] = true;
    const Vector3 hoodLocal(0, height_ * 0.60, zFront_ + length_ * 0.19);
    if (!expActive || !tryDetachGlbPart("hood", hoodLocal, carWorldPos, carWorldQuat, carVel, imp.speed * 1.15)) {
      spawnDebris("hood", hoodLocal, Vector3(width_ * 0.78, 0.055, length_ * 0.26), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed * 1.15);
    }
  }
  // Передние крылья (на GLB — мелкие осколки подкрылка/поворотника, на процедурной — смятая панель)
  if (!detachedFlags_[3] && health.zoneCrush[0] > 0.68) {
    detachedFlags_[3] = true;
    if (expActive) {
      spawnTrimFragments("fenderTrimL", Vector3(-hw, 0.56, zFront_ + length_ * 0.20), paintHex, 2, carWorldPos, carWorldQuat, carVel, imp.speed);
    } else {
      spawnDebris("fenderL", Vector3(-hw, 0.58, zFront_ + length_ * 0.22), Vector3(0.09, 0.36, 0.84), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
    }
  }
  if (!detachedFlags_[4] && health.zoneCrush[2] > 0.68) {
    detachedFlags_[4] = true;
    if (expActive) {
      spawnTrimFragments("fenderTrimR", Vector3(hw, 0.56, zFront_ + length_ * 0.20), paintHex, 2, carWorldPos, carWorldQuat, carVel, imp.speed);
    } else {
      spawnDebris("fenderR", Vector3(hw, 0.58, zFront_ + length_ * 0.22), Vector3(0.09, 0.36, 0.84), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
    }
  }
  // Передние двери: реальное клонирование и скрытие Door_FL / Door_FR на GLB!
  if (!detachedFlags_[5] && health.zoneCrush[3] > 0.62) {
    detachedFlags_[5] = true;
    const Vector3 posL(-hw - 0.04, 0.68, zFront_ + length_ * 0.45);
    if (!expActive || !tryDetachGlbPart("door_fl", posL, carWorldPos, carWorldQuat, carVel, imp.speed)) {
      spawnDebris("doorL", posL, Vector3(0.08, 0.66, 0.96), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
    }
  }
  if (!detachedFlags_[6] && health.zoneCrush[4] > 0.62) {
    detachedFlags_[6] = true;
    const Vector3 posR(hw + 0.04, 0.68, zFront_ + length_ * 0.45);
    if (!expActive || !tryDetachGlbPart("door_fr", posR, carWorldPos, carWorldQuat, carVel, imp.speed)) {
      spawnDebris("doorR", posR, Vector3(0.08, 0.66, 0.96), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
    }
  }
  // Крышка багажника / пятая дверь: реальное клонирование и скрытие Trunk на GLB!
  if (!detachedFlags_[7] && (health.zoneCrush[6] > 0.62 || rearAvg > 0.54)) {
    detachedFlags_[7] = true;
    const Vector3 posT(0, height_ * 0.62, zRear_ - length_ * 0.14);
    if (!expActive || !tryDetachGlbPart("trunk", posT, carWorldPos, carWorldQuat, carVel, imp.speed * 1.05)) {
      spawnDebris("trunk", posT, Vector3(width_ * 0.72, 0.07, length_ * 0.18), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed * 1.05);
    }
  }
  // Задние двери при сильных боковых/заднебоковых ударах
  if (!detachedFlags_[8] && expActive && (health.zoneCrush[3] > 0.80 || health.zoneCrush[5] > 0.74)) {
    detachedFlags_[8] = true;
    tryDetachGlbPart("door_rl", Vector3(-hw - 0.04, 0.68, zRear_ - length_ * 0.34), carWorldPos, carWorldQuat, carVel, imp.speed);
  }
  if (!detachedFlags_[9] && expActive && (health.zoneCrush[4] > 0.80 || health.zoneCrush[7] > 0.74)) {
    detachedFlags_[9] = true;
    tryDetachGlbPart("door_rr", Vector3(hw + 0.04, 0.68, zRear_ - length_ * 0.34), carWorldPos, carWorldQuat, carVel, imp.speed);
  }

  // Отрыв колёс: клонируем реальный 3D-меш колеса GLB и мгновенно скрываем его на ступице!
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    if (health.wheelDetached[idx] && !detachedWheels_[idx]) {
      detachedWheels_[idx] = true;
      spawnWheelDebris(i, carWorldPos, carWorldQuat, carVel);
      if (expActive) {
        const double sideSign = (i % 2 == 0) ? -1.0 : 1.0;
        rig->setWheelDamage(i, true, sideSign * health.suspBend[idx] * 0.42);
      }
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

  // Скрываем оригинальную деталь на самом GLB-автомобиле
  rig->setPartDetached(glbPart, true);

  if (debris_.size() >= 18) {
    worldGroup->remove(debris_.front().obj);
    debris_.erase(debris_.begin());
  }

  auto g = make<Group>();
  g->name = "debris:glb_" + glbPart;
  g->add(cloned);
  g->position.copy(localCenter).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  const double upKick = (glbPart == "hood" || glbPart == "trunk") ? (2.8 + rand01(rng_) * std::min(5.2, impulse * 0.24))
                                                                  : (1.8 + rand01(rng_) * std::min(3.8, impulse * 0.18));
  Vector3 kick(localCenter.x * 1.6 + randSym(rng_) * 2.0, upKick, localCenter.z * 0.45 + randSym(rng_) * 2.2);
  kick.applyQuaternion(carQuat);

  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.50 + kick.x, std::max(1.4, kick.y), carVel.z * 0.50 + kick.z);
  p.angVel.set(randSym(rng_) * 5.8, randSym(rng_) * 5.2, randSym(rng_) * 5.8);
  p.radius = std::clamp(partRadius * 0.65, 0.14, 0.42);
  worldGroup->add(g);
  debris_.push_back(std::move(p));
  return true;
}

void VehicleDamageRig::spawnDebris(const std::string& partName, const Vector3& localPos, const Vector3& dims, int colorHex,
                                   const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse) {
  if (debris_.size() >= 18) {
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
    if (debris_.size() >= 18) {
      worldGroup->remove(debris_.front().obj);
      debris_.erase(debris_.begin());
    }
    auto g = make<Group>();
    g->name = "debris:" + tag + "_" + std::to_string(i);
    const double sx = 0.10 + rand01(rng_) * 0.16;
    const double sy = 0.03 + rand01(rng_) * 0.05;
    const double sz = 0.08 + rand01(rng_) * 0.14;
    MaterialPtr mat = (i == 0) ? darkPlastic : (i == 1 ? chromeTrim : paintMat);
    auto mesh = make<Mesh>(boxGeometry(sx, sy, sz), mat);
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
  if (debris_.size() >= 18) {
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

  // Пытаемся клонировать реальный 3D-меш колеса GLB; если его нет — строим детализированное 5-спицевое колесо
  ObjectPtr glbWheel = expActive ? cloneGlbWheel(rig, corner) : nullptr;
  if (glbWheel) {
    g->add(glbWheel);
  } else {
    g->add(buildDetailedWheelFallback(wheelRad));
  }

  g->position.copy(localHub).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  const double sideSign = (corner % 2 == 0) ? -1.0 : 1.0;
  Vector3 out(sideSign * (2.8 + rand01(rng_) * 2.0), 2.4, (corner < 2 ? -1.0 : 1.0) * 1.4);
  out.applyQuaternion(carQuat);

  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.65 + out.x, 2.2 + rand01(rng_) * 2.2, carVel.z * 0.65 + out.z);
  p.angVel.set(randSym(rng_) * 10.0, randSym(rng_) * 5.0, randSym(rng_) * 8.0);
  p.radius = std::clamp(wheelRad, 0.24, 0.56);
  worldGroup->add(g);
  debris_.push_back(std::move(p));
}

void VehicleDamageRig::spawnSparks(const Vector3& worldPt, const Vector3& worldNormal, int count) {
  GeometryPtr geo = sparkStreakGeometry();
  TexturePtr tex = sparkStreakTexture();
  for (int i = 0; i < count && particles_.size() < 120; i++) {
    // Лёгкая вариация оттенка от ярко-бело-золотого до раскалённо-оранжевого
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
    p.vel.set(-worldNormal.x * (4.0 + rand01(rng_) * 5.0) + randSym(rng_) * 7.5,
              2.2 + rand01(rng_) * 6.5,
              -worldNormal.z * (4.0 + rand01(rng_) * 5.0) + randSym(rng_) * 7.5);
    p.life = 0.22 + rand01(rng_) * 0.42;
    p.maxLife = p.life;
    p.baseOpacity = 0.98;
    p.baseScale = 0.8 + rand01(rng_) * 0.6;
    p.gravity = true;

    // Сразу ориентируем шлейф вдоль вектора скорости
    const double spd = p.vel.length();
    const double len = std::clamp(spd * 0.048 * p.baseScale, 0.18, 0.72);
    m->scale.set(0.85, 0.85, len);
    if (spd > 0.1) m->lookAt(m->position.x + p.vel.x, m->position.y + p.vel.y, m->position.z + p.vel.z);

    worldGroup->add(m);
    particles_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnGlassShards(const Vector3& worldPt, const Vector3& carVel, int count) {
  static GeometryPtr shardGeo = boxGeometry(0.052, 0.008, 0.048);
  static MaterialPtr shardMat = phong({.color = Color(0xd2ecfa),
                                       .transparent = true,
                                       .opacity = 0.72,
                                       .specular = Color(0xffffff),
                                       .shininess = 90});
  for (int i = 0; i < count && particles_.size() < 120; i++) {
    auto m = make<Mesh>(shardGeo, shardMat);
    m->position.set(worldPt.x + randSym(rng_) * 0.45, worldPt.y + randSym(rng_) * 0.15, worldPt.z + randSym(rng_) * 0.25);
    m->rotation.set(rand01(rng_) * 6.28, rand01(rng_) * 6.28, rand01(rng_) * 6.28);
    Particle p;
    p.obj = m;
    p.kind = ParticleKind::Glass;
    p.vel.set(carVel.x * 0.4 + randSym(rng_) * 3.8, 1.5 + rand01(rng_) * 3.2, carVel.z * 0.4 + randSym(rng_) * 3.8);
    p.life = 0.9 + rand01(rng_) * 0.9;
    p.maxLife = p.life;
    p.spin = randSym(rng_) * 10.0;
    p.gravity = true;
    worldGroup->add(m);
    particles_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnFluidSplash(const Vector3& worldPt, int colorHex, int count) {
  TexturePtr tex = splashDropTexture();
  for (int i = 0; i < count && particles_.size() < 120; i++) {
    MaterialPtr mat = spriteMaterial({.color = Color(colorHex),
                                      .map = tex,
                                      .transparent = true,
                                      .opacity = 0.82,
                                      .depthWrite = false});
    mat->rotation = rand01(rng_) * 6.28;
    auto sp = make<Sprite>(mat);
    sp->position.set(worldPt.x + randSym(rng_) * 0.18, worldPt.y + 0.15 + rand01(rng_) * 0.35, worldPt.z + randSym(rng_) * 0.18);
    const double sc = 0.16 + rand01(rng_) * 0.22;
    sp->scale.set(sc, sc, 1.0);
    sp->renderOrder = 5;

    Particle p;
    p.obj = sp;
    p.mat = mat;
    p.kind = ParticleKind::Splash;
    p.vel.set(randSym(rng_) * 4.8, 2.6 + rand01(rng_) * 4.2, randSym(rng_) * 4.8);
    p.life = 0.45 + rand01(rng_) * 0.45;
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
  if (puddles_.size() >= 24) {
    worldGroup->remove(puddles_.front());
    puddles_.erase(puddles_.begin());
  }
  const int variant = static_cast<int>(rng_ & 3u);
  (void)rand01(rng_);
  TexturePtr tex = puddleTexture(variant);

  // Органическая тёмно-глянцевая лужа с влажным бликом (PBR clearcoat через skinmat::make)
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
  // Добавляем перекрывающееся пятно разлива со смещением для натуральной формы лужи
  Vector3 offPt(worldPt.x + randSym(rng_) * r * 0.55, gy, worldPt.z + randSym(rng_) * r * 0.55);
  spawnFluidPuddle(offPt, colorHex, r * 0.65, gy);
  // Мгновенный выброс капель и водяной взвеси
  spawnFluidSplash(Vector3(worldPt.x, gy + 0.35, worldPt.z), colorHex, 10);
}

void VehicleDamageRig::step(const VehicleHealth& health, const Vector3& carWorldPos, const Quaternion& carWorldQuat,
                            double dt, double now, const std::function<double(double, double)>& heightAt) {
  (void)now;
  const double h = std::clamp(dt, 0.0, 0.1);
  if (h <= 0.0) return;

  // Отслеживаем смену LOD или модели GLB (`expRig->buildId()`) и сохраняем все повреждения
  syncTargetRig();

  // 1. Вращение вентилятора радиатора и прозрачность трещин на лобовом стекле
  if (fanBlade_) fanBlade_->rotation.z = health.fanAngle;
  if (crackOverlay_ && crackMat_) {
    const bool show = health.windscreenCrack > 0.08;
    crackOverlay_->visible = show;
    if (show) crackMat_->opacity = std::clamp(health.windscreenCrack * 0.92, 0.0, 0.92);
  }

  // 2. Реальный развал погнутой подвески и скрытие оторванных колёс на GLB (и процедурном резерве)
  ExpVehicleRig* rig = resolveExpRig();
  const bool expActive = rig && rig->active();
  if (expActive) {
    for (int i = 0; i < 4; i++) {
      const size_t idx = static_cast<size_t>(i);
      const double sideSign = (i % 2 == 0) ? -1.0 : 1.0;
      const double camberRad = sideSign * health.suspBend[idx] * 0.42;
      rig->setWheelDamage(i, health.wheelDetached[idx], camberRad);
    }
  } else if (auto* pc = dynamic_cast<PlayerCar*>(target_)) {
    for (int i = 0; i < 4 && i < static_cast<int>(pc->exterior.wheels.size()); i++) {
      const size_t idx = static_cast<size_t>(i);
      const auto& wg = pc->exterior.wheels[idx];
      if (!wg) continue;
      wg->visible = !health.wheelDetached[idx];
      const double sideSign = (i % 2 == 0) ? -1.0 : 1.0;
      wg->rotation.z = sideSign * health.suspBend[idx] * 0.38;
    }
  }

  // 3. Пар при перегреве ОЖ (> 103 °C) или густой тёмный дым при повреждении двигателя (мягкие billboard-облака)
  const bool steaming = health.coolantTemp > 103.0 || health.engineHealth < 0.45;
  if (steaming && !targetRoot_.expired()) {
    const double rate = health.coolantTemp > 112.0 ? 11.0 : 5.5;
    steamAccum_ += h * rate;
    TexturePtr cloudTex = smokeCloudTexture();
    while (steamAccum_ >= 1.0 && particles_.size() < 120) {
      steamAccum_ -= 1.0;
      const bool darkSmoke = health.engineHealth < 0.42 && health.coolantTemp < 110.0;
      const int colHex = darkSmoke ? (rand01(rng_) > 0.45 ? 0x2a2d33 : 0x3f434a) : 0xeef3f8;
      const double baseOp = darkSmoke ? 0.64 : 0.56;
      MaterialPtr mat = spriteMaterial({.color = Color(colHex),
                                        .map = cloudTex,
                                        .transparent = true,
                                        .opacity = 0.0,
                                        .depthWrite = false});
      mat->rotation = rand01(rng_) * 2.0 * PI;
      auto sp = make<Sprite>(mat);
      Vector3 hoodPt(randSym(rng_) * (width_ * 0.22), std::min(1.15, height_ * 0.58),
                     zFront_ + length_ * 0.16 + randSym(rng_) * 0.22);
      hoodPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      sp->position.copy(hoodPt);
      const double initSc = 0.28 + rand01(rng_) * 0.14;
      sp->scale.set(initSc, initSc, 1.0);
      sp->renderOrder = 6;

      Particle p;
      p.obj = sp;
      p.mat = mat;
      p.kind = ParticleKind::Smoke;
      p.vel.set(randSym(rng_) * 0.50, 1.25 + rand01(rng_) * 0.95, randSym(rng_) * 0.50);
      p.life = 1.6 + rand01(rng_) * 0.9;
      p.maxLife = p.life;
      p.baseScale = initSc;
      p.grow = 3.2;
      p.baseOpacity = baseOp;
      p.spin = randSym(rng_) * 0.65;
      p.gravity = false;
      worldGroup->add(sp);
      particles_.push_back(std::move(p));
    }
  }

  // 4. Подтёки антифриза и моторного масла под пробитым передком (органичные глянцевые лужи)
  if ((health.fluidLeakCoolant && health.coolantLevel > 0.02) || (health.fluidLeakOil && health.oilLevel > 0.02)) {
    puddleAccum_ += h;
    if (puddleAccum_ > 1.25) {
      puddleAccum_ = 0.0;
      Vector3 leakPt(randSym(rng_) * 0.24, 0.2, zFront_ + length_ * 0.16);
      leakPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      double gy = carWorldPos.y;
      if (heightAt) {
        const double s = heightAt(leakPt.x, leakPt.z);
        if (std::isfinite(s)) gy = s;
      }
      if (health.fluidLeakCoolant && health.coolantLevel > 0.02)
        spawnFluidPuddle(leakPt, 0x1e7a52, 0.38 + rand01(rng_) * 0.24, gy);
      if (health.fluidLeakOil && health.oilLevel > 0.02)
        spawnFluidPuddle(leakPt, 0x12100e, 0.34 + rand01(rng_) * 0.22, gy);
    }
  }

  // 5. Физика кувыркающихся оторванных деталей (гравитация, отскок от дороги, трение)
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
      if (it->vel.y < -0.6) it->vel.y = -it->vel.y * 0.36;
      else it->vel.y = 0.0;
      const double damp = std::max(0.0, 1.0 - 4.2 * h);
      it->vel.x *= damp;
      it->vel.z *= damp;
      it->angVel.multiplyScalar(damp);
    }
    it->obj->rotation.x += it->angVel.x * h;
    it->obj->rotation.y += it->angVel.y * h;
    it->obj->rotation.z += it->angVel.z * h;
    ++it;
  }

  // 6. Обновление искр, осколков стекла, облаков пара/дыма и брызг жидкости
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

    const double age = std::clamp(1.0 - it->life / std::max(0.05, it->maxLife), 0.0, 1.0);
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
      // Мягкое расширение, закручивание и плавное появление/растворение клуба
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
      it->obj->rotation.x += it->spin * h;
      it->obj->rotation.y += it->spin * 0.7 * h;
    }
    ++it;
  }
}

void VehicleDamageRig::repair() {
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
  detachedFlags_.fill(false);
  detachedWheels_.fill(false);
  totalDisp_ = 0.0;
  steamAccum_ = 0.0;
  puddleAccum_ = 0.0;

  if (crackOverlay_) crackOverlay_->visible = false;

  // Восстанавливаем все скрытые детали и погнутые/оторванные колёса на GLB
  if (ExpVehicleRig* rig = resolveExpRig()) {
    rig->clearDamage();
  }
  if (auto* pc = dynamic_cast<PlayerCar*>(target_)) {
    for (const auto& wg : pc->exterior.wheels) {
      if (!wg) continue;
      wg->visible = !pc->exterior.experimentalActive() && !pc->exterior.primitive();
      wg->rotation.z = 0.0;
    }
  }
}

}  // namespace fs
