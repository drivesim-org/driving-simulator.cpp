// SPDX-License-Identifier: AGPL-3.0-only
#include "render/garages.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "patch/object3d.h"
#include "render/assetmodels.h"
#include "world/assets.h"

namespace fs {

namespace {

using patch::GARAGE_FLOOR;
using patch::GARAGE_WALL;
using patch::GarageSpec;

const double HALF_PI = 1.5707963267948966;

/** corners, normals and picture places collected for one material */
struct Buf {
  std::vector<float> pos, nor, uv;
  /** metres one picture covers */
  double tile = 3;

  void corner(const Vector3& p, const Vector3& n, double u, double v) {
    pos.insert(pos.end(), {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
    nor.insert(nor.end(), {static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)});
    uv.insert(uv.end(), {static_cast<float>(u / tile), static_cast<float>(v / tile)});
  }
  /** a flat four-cornered face, its corners counter-clockwise seen from where it faces */
  void quad(const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d) {
    const Vector3 e1(b.x - a.x, b.y - a.y, b.z - a.z), e2(d.x - a.x, d.y - a.y, d.z - a.z);
    Vector3 n(e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x);
    const double len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    if (len < 1e-12) return;
    n.set(n.x / len, n.y / len, n.z / len);
    const double lu = std::sqrt(e1.x * e1.x + e1.y * e1.y + e1.z * e1.z), lv = std::sqrt(e2.x * e2.x + e2.y * e2.y + e2.z * e2.z);
    corner(a, n, 0, 0);
    corner(b, n, lu, 0);
    corner(c, n, lu, lv);
    corner(a, n, 0, 0);
    corner(c, n, lu, lv);
    corner(d, n, 0, lv);
  }
  void tri(const Vector3& a, const Vector3& b, const Vector3& c) {
    const Vector3 e1(b.x - a.x, b.y - a.y, b.z - a.z), e2(c.x - a.x, c.y - a.y, c.z - a.z);
    Vector3 n(e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x);
    const double len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    if (len < 1e-12) return;
    n.set(n.x / len, n.y / len, n.z / len);
    corner(a, n, 0, 0);
    corner(b, n, std::sqrt(e1.x * e1.x + e1.y * e1.y + e1.z * e1.z), 0);
    corner(c, n, (e1.x * e2.x + e1.y * e2.y + e1.z * e2.z) / std::max(1e-9, std::sqrt(e1.x * e1.x + e1.y * e1.y + e1.z * e1.z)), std::sqrt(e2.x * e2.x + e2.y * e2.y + e2.z * e2.z));
  }
  /** a box between two corners, all six faces looking out */
  void box(double x0, double y0, double z0, double x1, double y1, double z1) {
    if (x1 < x0) std::swap(x0, x1);
    if (y1 < y0) std::swap(y0, y1);
    if (z1 < z0) std::swap(z0, z1);
    quad({x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1});
    quad({x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0});
    quad({x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1});
    quad({x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0});
    quad({x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0});
    quad({x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1});
  }
  std::shared_ptr<Mesh> mesh(const MaterialPtr& m, const char* name) {
    if (pos.empty()) return nullptr;
    auto g = make<BufferGeometry>();
    g->setAttribute("position", attr(std::move(pos), 3));
    g->setAttribute("normal", attr(std::move(nor), 3));
    g->setAttribute("uv", attr(std::move(uv), 2));
    g->computeBoundingSphere();
    auto out = make<Mesh>(g, m);
    out->name = name;
    out->castShadow = true;
    out->receiveShadow = true;
    return out;
  }
};

/** a material of a colour (shared by all garages of that colour), or of a picture where one is named and known */
MaterialPtr painted(const std::string& colour, const std::string& asset, double& tile) {
  tile = 3;
  if (!asset.empty()) {
    if (const MaterialPtr skin = AssetModels::get().skin(asset)) {
      const patch::AssetMeta* meta = patch::Assets::get().meta(asset);
      if (meta && meta->tile > 0.05) tile = meta->tile;
      return skin;
    }
  }
  static std::map<std::string, MaterialPtr> made;
  MaterialPtr& m = made[colour];
  if (!m) {
    m = lambert({.color = Color(colour), .side = Side::Double});
    m->name = "garage:" + colour;
  }
  return m;
}

MaterialPtr lampGlass() {
  static const MaterialPtr m = [] {
    MaterialPtr made = lambert({.color = Color(0xfff2d0), .emissive = Color(0xffe9b0), .emissiveIntensity = 0.9});
    made->name = "garage:lamp";
    return made;
  }();
  return m;
}

/** a door's part: a box in its own group, the group's origin where the part hangs or turns */
std::shared_ptr<Group> part(const MaterialPtr& m, double tile, double x0, double y0, double z0, double x1, double y1, double z1) {
  Buf b;
  b.tile = tile;
  b.box(x0, y0, z0, x1, y1, z1);
  auto g = make<Group>();
  g->name = "garage:door";
  if (const std::shared_ptr<Mesh> mesh = b.mesh(m, "garage:door panel")) g->add(mesh);
  return g;
}

}  // namespace

GarageModel::GarageModel(const TileObject& o) : spec(patch::garageFrom(o.p)) {
  const GarageSpec& g = spec;
  root->name = "garage";
  const std::array<double, 3> size = objectScale(o);
  root->position.set(o.x, objectY(o), o.z);
  root->rotation.set(o.pitch.value_or(0), o.yaw.value_or(0), o.roll.value_or(0), Euler::YXZ);
  root->scale.set(size[0], size[1], size[2]);

  double wallTile = 3, doorTile = 3, plain = 3;
  const MaterialPtr wallMat = painted(g.wc, g.wt, wallTile), doorMat = painted(g.dc, g.dt, doorTile), roofMat = painted(g.rc, "", plain), floorMat = painted("#8c8c88", "", plain),
                    trimMat = painted("#2e3034", "", plain), darkMat = painted("#15161a", "", plain);
  Buf walls, roof, floor, trim, dark, lamps;
  walls.tile = wallTile;
  const double W = patch::garageWidth(g), D = patch::garageDepth(g), hw = W / 2, hd = D / 2, zf = patch::garageFrontZ(g);
  const double T = GARAGE_WALL;
  if (g.body) {
    floor.box(-hw, 0, -hd, hw, GARAGE_FLOOR, hd);
    // the back and the sides, the walls between the bays
    walls.box(-hw, 0, hd - T, hw, g.h, hd);
    walls.box(-hw, 0, -hd, -hw + T, g.h, hd - T);
    walls.box(hw - T, 0, -hd, hw, g.h, hd - T);
    for (int b = 1; b < g.n; b++) {
      const double x = patch::garageDoorX(g, b) - g.w / 2 - T;
      walls.box(x, 0, -hd, x + T, g.h, hd - T);
    }
    // the front: beside the doors, above them
    double from = -hw + T;
    for (int b = 0; b < g.n; b++) {
      const double cx = patch::garageDoorX(g, b);
      if (cx - g.dw / 2 - from > 0.005) walls.box(from, 0, -hd, cx - g.dw / 2, g.h, -hd + T);
      walls.box(cx - g.dw / 2, g.dh, -hd, cx + g.dw / 2, g.h, -hd + T);
      from = cx + g.dw / 2;
      if (g.lamp) lamps.box(cx - 0.3, g.h - 0.07, -0.08, cx + 0.3, g.h - 0.01, 0.08);
    }
    if (hw - T - from > 0.005) walls.box(from, 0, -hd, hw - T, g.h, -hd + T);
    // the roof, a hand's width over the walls all round
    const double o2 = 0.12, top = g.h + 0.18, rise = patch::garageTop(g) - top;
    if (g.roof == "mono") {
      // (highest over the doors, falling to the back; the walls go up to it)
      const Vector3 a(-hw - o2, top + rise, -hd - o2), b(hw + o2, top + rise, -hd - o2), c(hw + o2, top, hd + o2), d(-hw - o2, top, hd + o2);
      roof.quad(d, c, b, a);
      roof.quad(Vector3(a.x, a.y - 0.18, a.z), Vector3(b.x, b.y - 0.18, b.z), Vector3(c.x, c.y - 0.18, c.z), Vector3(d.x, d.y - 0.18, d.z));
      roof.quad(Vector3(b.x, b.y - 0.18, b.z), Vector3(a.x, a.y - 0.18, a.z), a, b);
      roof.quad(Vector3(d.x, d.y - 0.18, d.z), Vector3(c.x, c.y - 0.18, c.z), c, d);
      roof.quad(Vector3(c.x, c.y - 0.18, c.z), Vector3(b.x, b.y - 0.18, b.z), b, c);
      roof.quad(Vector3(a.x, a.y - 0.18, a.z), Vector3(d.x, d.y - 0.18, d.z), d, a);
      walls.box(-hw, g.h, -hd, hw, g.h + rise, -hd + T);
      for (const double x : {-hw, hw - T}) {
        walls.tri({x, g.h, -hd}, {x, g.h, hd}, {x, g.h + rise, -hd});
        walls.tri({x + T, g.h, hd}, {x + T, g.h, -hd}, {x + T, g.h + rise, -hd});
      }
    } else if (g.roof == "gable") {
      // (the ridge from the doors to the back, over the middle)
      const double e = top - 0.06;
      roof.quad({-hw - o2, e, hd + o2}, {0, e + rise, hd + o2}, {0, e + rise, -hd - o2}, {-hw - o2, e, -hd - o2});
      roof.quad({0, e + rise, hd + o2}, {hw + o2, e, hd + o2}, {hw + o2, e, -hd - o2}, {0, e + rise, -hd - o2});
      roof.quad({-hw - o2, e - 0.1, -hd - o2}, {0, e + rise - 0.1, -hd - o2}, {0, e + rise - 0.1, hd + o2}, {-hw - o2, e - 0.1, hd + o2});
      roof.quad({0, e + rise - 0.1, -hd - o2}, {hw + o2, e - 0.1, -hd - o2}, {hw + o2, e - 0.1, hd + o2}, {0, e + rise - 0.1, hd + o2});
      const double gr = rise * hw / (hw + o2);
      for (const double z : {-hd, hd - T}) {
        walls.tri({hw, g.h, z}, {-hw, g.h, z}, {0, g.h + gr, z});
        walls.tri({-hw, g.h, z + T}, {hw, g.h, z + T}, {0, g.h + gr, z + T});
      }
    } else {
      roof.box(-hw - o2, g.h, -hd - o2, hw + o2, top, hd + o2);
    }
  } else {
    // only the door in its frame: two posts, a head, and the dark of the garage behind it
    trim.box(-g.dw / 2 - 0.12, 0, zf, -g.dw / 2, g.dh + 0.12, zf + 0.3);
    trim.box(g.dw / 2, 0, zf, g.dw / 2 + 0.12, g.dh + 0.12, zf + 0.3);
    trim.box(-g.dw / 2, g.dh, zf, g.dw / 2, g.dh + 0.12, zf + 0.3);
    dark.box(-g.dw / 2, 0, zf + 0.26, g.dw / 2, g.dh, zf + 0.3);
  }
  const std::vector<std::tuple<Buf*, MaterialPtr, const char*>> meshes = {{&floor, floorMat, "garage:floor"}, {&walls, wallMat, "garage:walls"}, {&roof, roofMat, "garage:roof"},
                                                                          {&trim, trimMat, "garage:frame"}, {&dark, darkMat, "garage:dark"}, {&lamps, lampGlass(), "garage:lamp"}};
  for (const auto& [buf, mat, name] : meshes)
    if (const std::shared_ptr<Mesh> m = buf->mesh(mat, name)) root->add(m);

  // the doors: each in the plane of the front wall's outside, a few centimetres in
  const double zd = zf + 0.05, thick = 0.045;
  for (int b = 0; b < g.n; b++) {
    const double cx = patch::garageDoorX(g, b), half = g.dw / 2;
    Door door;
    if (g.door == "leaves") {
      for (const double side : {-1.0, 1.0}) {
        // (hinged at the opening's side: the leaf reaches from the hinge to the middle)
        auto leaf = side < 0 ? part(doorMat, doorTile, 0, 0, 0, half - 0.005, g.dh, thick) : part(doorMat, doorTile, -half + 0.005, 0, 0, 0, g.dh, thick);
        leaf->position.set(cx + side * half, 0, zd);
        door.parts.push_back(leaf);
      }
    } else if (g.door == "sectional") {
      const int n = 4;
      const double sh = g.dh / n;
      for (int i = 0; i < n; i++) {
        auto sec = part(doorMat, doorTile, -half, -sh / 2 + 0.006, 0, half, sh / 2 - 0.006, thick);
        sec->position.set(cx, sh * (i + 0.5), zd);
        door.parts.push_back(sec);
      }
    } else if (g.door == "roller") {
      // (the curtain hangs from its box above the opening: sized along y as it goes up)
      auto curtain = part(doorMat, doorTile, -half, -g.dh, 0, half, 0, thick * 0.6);
      curtain->position.set(cx, g.dh, zd);
      door.parts.push_back(curtain);
    } else {
      // (one panel, hanging from its upper edge)
      auto panel = part(doorMat, doorTile, -half, -g.dh, 0, half, 0, thick);
      panel->position.set(cx, g.dh, zd);
      door.parts.push_back(panel);
    }
    for (const std::shared_ptr<Group>& p : door.parts) root->add(p);
    doors_.push_back(std::move(door));
  }
  if (g.door == "roller") {
    // the boxes the curtains roll into, inside over each opening
    Buf boxes;
    for (int b = 0; b < g.n; b++) {
      const double cx = patch::garageDoorX(g, b);
      boxes.box(cx - g.dw / 2, g.dh - 0.02, zd + 0.03, cx + g.dw / 2, std::min(g.h, g.dh + 0.24), zd + 0.29);
    }
    if (const std::shared_ptr<Mesh> m = boxes.mesh(trimMat, "garage:roller box")) root->add(m);
  }
  const bool open = o.op && o.op->open;
  for (int b = 0; b < doors(); b++) pose(b, open ? 1 : 0);
}

void GarageModel::pose(int bay, double v) {
  if (bay < 0 || bay >= doors()) return;
  Door& door = doors_[static_cast<size_t>(bay)];
  v = std::clamp(v, 0.0, 1.0);
  if (door.v == v) return;
  door.v = v;
  const GarageSpec& g = spec;
  const double cx = patch::garageDoorX(g, bay), zd = patch::garageFrontZ(g) + 0.05;
  if (g.door == "leaves") {
    // (out of the garage: the leaf at −x turns clockwise seen from above, the other the other way)
    const double a = v * 1.6;
    if (door.parts.size() == 2) {
      door.parts[0]->rotation.set(0, a, 0);
      door.parts[1]->rotation.set(0, -a, 0);
    }
  } else if (g.door == "sectional") {
    // each section runs up the opening and, past its top, back under the ceiling
    const double n = static_cast<double>(door.parts.size()), sh = g.dh / std::max(1.0, n), run = v * g.dh;
    for (size_t i = 0; i < door.parts.size(); i++) {
      const double q = sh * (static_cast<double>(i) + 0.5) + run, bend = g.dh - sh / 2;
      Group& p = *door.parts[i];
      if (q <= bend) {
        p.position.set(cx, q, zd);
        p.rotation.set(0, 0, 0);
      } else {
        const double over = q - bend, turn = std::min(1.0, over / sh) * HALF_PI;
        p.position.set(cx, bend + std::min(over, sh) * 0.5, zd + std::max(0.0, over - sh * 0.5));
        p.rotation.set(turn, 0, 0);
      }
    }
  } else if (g.door == "roller") {
    if (!door.parts.empty()) door.parts[0]->scale.set(1, std::max(0.02, 1 - v), 1);
  } else if (!door.parts.empty()) {
    // up-and-over: the panel tips up round its upper edge, which runs back under the lintel – a third of it stays out
    const double a = v * HALF_PI;
    Group& p = *door.parts[0];
    p.position.set(cx, g.dh - 0.03 * v, zd + g.dh * 0.66 * std::sin(a));
    p.rotation.set(a, 0, 0);
  }
}

Vector3 GarageModel::doorEdge(int bay) {
  Vector3 at;
  if (bay < 0 || bay >= doors() || doors_[static_cast<size_t>(bay)].parts.empty()) return at;
  const GarageSpec& g = spec;
  Group& p = *doors_[static_cast<size_t>(bay)].parts[0];
  root->updateMatrixWorld(true);
  // (the lowest point of the first part's box: of a leaf its free corner at the ground)
  if (g.door == "leaves") at.set(g.dw / 2 - 0.005, 0, 0);
  else if (g.door == "sectional") at.set(0, -g.dh / 8, 0);
  else at.set(0, -g.dh, 0);
  return at.applyMatrix4(p.matrixWorld);
}

TileObject openedObject(const TileObject& o, double v) {
  TileObject out = o;
  if (!o.op) return out;
  v = std::clamp(v, 0.0, 1.0);
  const ObjectOpens& op = *o.op;
  const std::array<double, 3> s = objectScale(o);
  const std::array<patch::Vec3, 3> ax = patch::objectAxes(o.yaw.value_or(0), o.pitch.value_or(0), o.roll.value_or(0));
  const auto world = [&](const patch::Vec3& own) {
    patch::Vec3 p{0, 0, 0};
    for (size_t i = 0; i < 3; i++)
      for (size_t k = 0; k < 3; k++) p[k] += ax[i][k] * own[i] * s[i];
    return p;
  };
  if (op.k == "slide" || op.k == "roll") {
    const double len = std::sqrt(op.ax[0] * op.ax[0] + op.ax[1] * op.ax[1] + op.ax[2] * op.ax[2]);
    if (len < 1e-9) return out;
    const patch::Vec3 d = world({op.ax[0] / len * op.by * v / s[0], op.ax[1] / len * op.by * v / s[1], op.ax[2] / len * op.by * v / s[2]});
    out.x += d[0];
    out.dy = o.dy.value_or(0) + d[1];
    out.z += d[2];
    return out;
  }
  // a turn round an upright axis of its own: its yaw, and its place carried round the hinge
  if (std::abs(op.ax[1]) < 0.9 || objectTipped(o)) return out;
  const double a = op.by * v * (op.ax[1] < 0 ? -1.0 : 1.0);
  const patch::Vec3 hinge = world({op.at[0], op.at[1], op.at[2]});
  out.yaw = o.yaw.value_or(0) + a;
  const std::array<patch::Vec3, 3> turned = patch::objectAxes(*out.yaw, 0, 0);
  patch::Vec3 after{0, 0, 0};
  for (size_t i = 0; i < 3; i++)
    for (size_t k = 0; k < 3; k++) after[k] += turned[i][k] * op.at[i] * s[i];
  out.x = o.x + hinge[0] - after[0];
  out.z = o.z + hinge[2] - after[2];
  return out;
}

void poseOpening(Object3D& node, const TileObject& o, double v) {
  const std::array<double, 3> size = objectScale(o);
  node.scale.set(size[0], size[1], size[2]);
  Quaternion q;
  q.setFromEuler(Euler(o.pitch.value_or(0), o.yaw.value_or(0), o.roll.value_or(0), Euler::YXZ));
  Vector3 pos(o.x, objectY(o), o.z);
  if (o.op) {
    v = std::clamp(v, 0.0, 1.0);
    const ObjectOpens& op = *o.op;
    Vector3 axis(op.ax[0], op.ax[1], op.ax[2]);
    const double len = axis.length();
    if (len > 1e-9) {
      axis.multiplyScalar(1 / len);
      if (op.k == "slide" || op.k == "roll") {
        // (along its own axis, in the world's metres)
        pos.add(axis.clone().applyQuaternion(q).multiplyScalar(op.by * v));
      } else {
        // a turn round the hinge: the hinge stays where it is
        const Vector3 hinge(op.at[0] * size[0], op.at[1] * size[1], op.at[2] * size[2]);
        Quaternion turn;
        turn.setFromAxisAngle(axis, op.by * v);
        Quaternion q2 = q.clone().multiply(turn);
        pos.add(hinge.clone().applyQuaternion(q)).sub(hinge.clone().applyQuaternion(q2));
        q = q2;
      }
    }
  }
  node.position.copy(pos);
  node.quaternion.copy(q);
}

}  // namespace fs
