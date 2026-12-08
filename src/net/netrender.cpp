// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/net/netrender.ts @ v1.7.7
#include "net/netrender.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "engine/geometries.h"
#include "game/vehicles.h"
#include "platform/canvas.h"
#include "render/bike.h"
#include "render/semitruck.h"
#include "render/truck.h"
#include "sim/vehicle/fleet.h"

namespace fs::net {

namespace {

/** a fresh visual state for the models' update (lamps, wheels) */
CarVisualState visualState() {
  CarVisualState v;
  v.speedKmh = 0;
  v.rpm = 900;
  v.gear = 1;
  v.indicator = 0;
  v.lowBeam = true;
  v.ignition = true;
  v.engineRunning = true;
  v.seatbelt = true;
  v.fuel = 0.6;
  v.automatic = true;
  v.wheelSteer = {0, 0, 0, 0};
  v.wheelSpin = {0, 0, 0, 0};
  v.wheelY = {0.48, 0.48, 0.48, 0.48};
  return v;
}

/** A label of a name, drawn on a small canvas – a sprite that always faces the camera. */
std::shared_ptr<Sprite> nameTag(const std::string& text) {
  const Canvas c(256, 64);
  const Ctx2D g = c.getContext2D();
  g.font("600 30px system-ui, sans-serif");
  const double w = std::min(248.0, g.measureText(text).width + 28);
  g.fillStyle("rgba(12, 20, 30, 0.72)");
  g.beginPath();
  g.roundRect((256 - w) / 2, 8, w, 48, 22);
  g.fill();
  g.fillStyle("#ffffff");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillText(text, 128, 33, 230);
  TexturePtr tex = canvasTexture(c);
  tex->srgb = true;
  MaterialParams p;
  p.map = tex;
  p.depthTest = true;
  p.transparent = true;
  auto s = make<Sprite>(spriteMaterial(p));
  s->scale.set(2.4, 0.6, 1);
  s->renderOrder = 5;
  return s;
}

void shadows(Object3D& root) {
  root.traverse([](Object3D& o) {
    if (o.type == ObjectType::Mesh) o.castShadow = true;
  });
}

uint32_t hash(const std::string& s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s) h = static_cast<uint32_t>(jsImul(static_cast<int32_t>(h ^ c), 16777619));
  return h;
}

}  // namespace

RemotePlayers::RemotePlayers() : people_(std::make_unique<PeopleRenderer>(16)), vs_(visualState()) {
  group->name = "other players";
  group->add(people_->group);
}

RemotePlayers::~RemotePlayers() = default;

void RemotePlayers::update(const std::vector<Shown>& list, double time, double dt) {
  std::vector<std::string> seen;
  std::vector<std::string> seenTags;
  size_t np = 0;
  boxes.clear();
  const bool blink = static_cast<long>(std::floor(time * 3)) % 2 == 0;
  for (const Shown& p : list) {
    const Snapshot& s = p.s;
    const std::string kind = vehicleKind(s.kind).value_or("car");
    const VehicleDef* def = VEHICLES.find(kind);
    if (!def) def = &VEHICLES.at("car");
    if (kind == "pedestrian" || def->model == "walker") {
      if (np >= 16) continue;
      if (poses_.size() <= np) poses_.emplace_back();
      PersonPose& q = poses_[np++];
      q = PersonPose();
      q.x = s.x;
      q.y = s.y;
      q.z = s.z;
      q.yaw = s.yaw;
      q.walk = s.walker && s.moving ? (s.walkKnown ? s.walk : time * 1.4) : -1;
      q.look = static_cast<int>(hash(p.id) % 60) + 1;
      tag(p.id, p.name, s.x, s.y + 2.1, s.z, seenTags);
      boxes.push_back(PlayerBox{s.x, s.y, s.z, s.yaw, 0.6, 0.6, s.speed});
      continue;
    }
    seen.push_back(p.id);
    const std::string paint = s.paint.empty() ? "#c8ccd2" : s.paint;
    auto it = drawn_.find(p.id);
    const bool isCar = def->model == "car";
    if (it != drawn_.end() && (it->second.def != def || (isCar && it->second.key != "car"))) {
      drop(p.id);
      it = drawn_.end();
    }
    if (it == drawn_.end()) {
      Drawn d;
      d.def = def;
      const std::string& m = def->model;
      const auto one = [&](const std::string& key, std::unique_ptr<VehicleModel> model) {
        for (auto& mirror : model->mirrors) mirror->setEnabled(false);
        shadows(*model->root);
        d.key = key;
        d.root = model->root;
        d.model = std::move(model);
      };
      if (m == "car") {
        d.car = std::make_unique<CarExterior>(static_cast<int>(Color(paint).getHex()));
        d.key = "car";
        d.root = d.car->group;
      } else if (m == "bus") one("bus", std::make_unique<PlayerBus>());
      else if (m == "minibus") one("minibus", std::make_unique<PlayerBus>(MINIBUS));
      else if (m == "truck") one("truck", std::make_unique<PlayerTruck>());
      else if (m == "truckLight") one("truckLight", std::make_unique<PlayerTruck>(LIGHT_TRUCK));
      else if (m == "truckHeavy") one("truckHeavy", std::make_unique<PlayerRigid>());
      else if (m == "semi") one("semi", std::make_unique<PlayerSemi>());
      else if (m == "tractor") one("tractor", std::make_unique<PlayerTractor>());
      else if (m == "motorcycle") {
        const std::string v = def->kind == "moped" ? "moped" : def->kind == "motorcycle125" ? "light" : def->kind == "motorcycle35" ? "mid" : "big";
        one("bike:" + v, std::make_unique<PlayerBike>(v));
      } else {
        // a block of the vehicle's size (what has no light model: the tram, the aeroplane, the cranes, the forklift)
        const Outline& o = def->outline;
        const double len = std::max(1.0, o.front + o.rear);
        const double h = m == "tram" ? 3.4 : m == "plane" ? 2.2 : 2.6;
        MaterialParams mp;
        mp.color = Color(paint);
        auto mesh = make<Mesh>(boxGeometry(o.hw * 2, h, len), lambert(mp));
        mesh->position.set(0, h / 2, (o.rear - o.front) / 2);
        mesh->castShadow = true;
        auto g = make<Group>();
        g->add(mesh);
        d.key = "block:" + def->kind;
        d.root = g;
      }
      d.tag = nameTag(p.name);
      d.tagText = p.name;
      group->add(d.root, d.tag);
      it = drawn_.emplace(p.id, std::move(d)).first;
    }
    Drawn& d = it->second;
    if (d.car) d.car->setPaint(static_cast<int>(Color(paint).getHex()));
    if (d.tagText != p.name) {
      group->remove(d.tag);
      d.tag = nameTag(p.name);
      d.tagText = p.name;
      group->add(d.tag);
    }
    d.root->position.set(s.x, s.y, s.z);
    d.root->rotation.set(s.pitch, s.yaw, s.roll, Euler::YXZ);
    const Outline& o = def->outline;
    d.tag->position.set(s.x, s.y + (def->model == "car" || def->model == "motorcycle" ? 2.1 : 4.2), s.z);
    d.spin += (s.speed / 0.33) * dt;
    const bool low = (s.lights & LIGHT_LOW) != 0;
    const bool hazard = (s.lights & LIGHT_HAZARD) != 0;
    if (d.car) {
      const double r = d.car->dims.wheelRadius;
      const double st = s.steer * 0.6;
      d.car->setWheels({st, st, 0, 0}, {d.spin, d.spin, d.spin, d.spin}, {r, r, r, r});
      CarExterior::Lamps l;
      l.low = low;
      l.high = (s.lights & LIGHT_HIGH) != 0;
      l.brake = s.brake;
      l.reverse = (s.lights & LIGHT_REVERSE) != 0;
      l.left = blink && (hazard || s.signal < 0);
      l.right = blink && (hazard || s.signal > 0);
      d.car->setLamps(l);
    } else if (d.model) {
      CarVisualState& v = vs_;
      v.speedKmh = std::abs(s.speed) * 3.6;
      std::fill(v.wheelSpin.begin(), v.wheelSpin.end(), d.spin);
      v.wheelSteer[0] = v.wheelSteer[1] = s.steer * 0.6;
      v.indicator = s.signal;
      v.hazard = hazard;
      v.blinkOn = blink;
      v.lowBeam = low;
      v.highBeam = (s.lights & LIGHT_HIGH) != 0;
      v.braking = s.brake;
      v.reversing = (s.lights & LIGHT_REVERSE) != 0;
      d.model->update(v, dt, time);
    }
    // (the box: the middle of its length, measured from the model's origin)
    const double mid = (o.rear - o.front) / 2;
    boxes.push_back(PlayerBox{s.x + std::sin(s.yaw) * mid, s.y, s.z + std::cos(s.yaw) * mid, s.yaw, o.front + o.rear, o.hw * 2, s.speed});
  }
  poses_.resize(np);
  people_->update(poses_, time);
  std::vector<std::string> gone;
  for (const auto& [id, d] : drawn_)
    if (std::find(seen.begin(), seen.end(), id) == seen.end()) gone.push_back(id);
  for (const std::string& id : gone) drop(id);
  std::vector<std::string> goneTags;
  for (const auto& [id, t] : tags_)
    if (std::find(seenTags.begin(), seenTags.end(), id) == seenTags.end()) goneTags.push_back(id);
  for (const std::string& id : goneTags) {
    group->remove(tags_[id].tag);
    tags_.erase(id);
  }
}

void RemotePlayers::tag(const std::string& id, const std::string& name, double x, double y, double z, std::vector<std::string>& seen) {
  auto it = tags_.find(id);
  if (it != tags_.end() && it->second.text != name) {
    group->remove(it->second.tag);
    tags_.erase(it);
    it = tags_.end();
  }
  if (it == tags_.end()) {
    it = tags_.emplace(id, Tag{nameTag(name), name}).first;
    group->add(it->second.tag);
  }
  it->second.tag->position.set(x, y, z);
  seen.push_back(id);
}

void RemotePlayers::drop(const std::string& id) {
  auto it = drawn_.find(id);
  if (it == drawn_.end()) return;
  // (the models are small to keep: let them go – a player who comes back gets a new one)
  group->remove(it->second.root);
  group->remove(it->second.tag);
  drawn_.erase(it);
}

void RemotePlayers::clear() { update({}, 0, 0); }

std::vector<float> RemotePlayers::segments() const {
  std::vector<float> out;
  out.reserve(boxes.size() * 20);
  for (const PlayerBox& b : boxes) {
    const double s = std::sin(b.yaw);
    const double c = std::cos(b.yaw);
    // (forward = (−sin, −cos); right = (cos, −sin))
    const double hl = b.length / 2;
    const double hw = b.width / 2;
    const auto corner = [&](double f, double r) { return std::array<double, 2>{b.x - s * f + c * r, b.z - c * f - s * r}; };
    const std::array<std::array<double, 2>, 4> pts = {corner(hl, -hw), corner(hl, hw), corner(-hl, hw), corner(-hl, -hw)};
    for (int k = 0; k < 4; k++) {
      const auto& a = pts[k];
      const auto& e = pts[(k + 1) % 4];
      out.push_back(static_cast<float>(a[0]));
      out.push_back(static_cast<float>(a[1]));
      out.push_back(static_cast<float>(e[0]));
      out.push_back(static_cast<float>(e[1]));
      out.push_back(static_cast<float>(b.y));
    }
  }
  return out;
}

}  // namespace fs::net
