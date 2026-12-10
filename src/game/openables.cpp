// SPDX-License-Identifier: AGPL-3.0-only
#include "game/openables.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "render/garages.h"
#include "world/assets.h"

namespace fs {

namespace {

std::string placeId(const std::string& tile, const TileObject& o, int bay) {
  return tile + ":" + std::to_string(std::lround(o.x * 100)) + "," + std::to_string(std::lround(objectY(o) * 100)) + "," + std::to_string(std::lround(o.z * 100)) + ":" + std::to_string(bay);
}

/** an upright box as four walls with its heights */
void boxWalls(const patch::ObjectBox& b, std::vector<double>& out) {
  double ux = b.axis[0][0], uz = b.axis[0][2];
  const double len = std::hypot(ux, uz);
  if (len < 1e-6) {
    ux = 1;
    uz = 0;
  } else {
    ux /= len;
    uz /= len;
  }
  const double hu = b.reach({ux, 0, uz}), hv = b.reach({-uz, 0, ux});
  std::array<std::array<double, 2>, 4> c{};
  size_t n = 0;
  for (const auto& [su, sv] : std::array<std::array<double, 2>, 4>{{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}}) c[n++] = {b.c[0] + ux * hu * su - uz * hv * sv, b.c[2] + uz * hu * su + ux * hv * sv};
  for (size_t i = 0; i < 4; i++) {
    const size_t j = (i + 1) % 4;
    out.insert(out.end(), {c[i][0], c[i][1], c[j][0], c[j][1], b.lo(), b.hi()});
  }
}

}  // namespace

bool Openables::opens(const TileObject& o) { return (patch::isGarage(o) && !patch::hasModel(o)) || (o.op && patch::hasModel(o)); }

void Openables::tile(const std::string& key, const std::vector<TileObject>& objects) {
  remove(key);
  int thing = 0;
  for (const TileObject& o : objects) {
    if (!opens(o)) continue;
    const bool garage = patch::isGarage(o) && !patch::hasModel(o);
    const patch::GarageSpec spec = garage ? patch::garageFrom(o.p) : patch::GarageSpec();
    const int doors = garage ? spec.n : 1;
    for (int b = 0; b < doors; b++) {
      Openable d;
      d.tile = key;
      d.o = o;
      d.thing = thing;
      d.bay = garage ? b : -1;
      d.spec = spec;
      d.id = placeId(key, o, d.bay);
      d.open = d.usual();
      const auto was = kept_.find(d.id);
      if (was != kept_.end()) {
        if (was->second.usual == d.usual()) d.open = was->second.open;
        else kept_.erase(was);
      }
      if (const auto heard = told_.find(d.id); heard != told_.end()) {
        d.open = heard->second;
        kept_[d.id] = Kept{d.open, d.usual()};
        told_.erase(heard);
      }
      d.v = d.open ? 1 : 0;
      d.t = garage ? patch::garageOpens(spec, false).t : std::clamp(o.op->t, 0.1, 60.0);
      if (garage) d.at = patch::objectPoint(o, {patch::garageDoorX(spec, b), 0, patch::garageFrontZ(spec)});
      else {
        const patch::ObjectBox bx = patch::objectBox(o);
        d.at = {bx.c[0], bx.lo(), bx.c[2]};
      }
      list.push_back(std::move(d));
    }
    thing++;
  }
}

void Openables::remove(const std::string& key) {
  std::erase_if(list, [&](const Openable& d) { return d.tile == key; });
}

int Openables::find(const std::string& id) const {
  for (size_t i = 0; i < list.size(); i++)
    if (list[i].id == id) return static_cast<int>(i);
  return -1;
}

patch::ObjectBox Openables::box(const Openable& d) const {
  if (!d.garage()) return patch::objectBox(openedObject(d.o, d.v));
  const double cx = patch::garageDoorX(d.spec, d.bay), zf = patch::garageFrontZ(d.spec);
  const std::array<double, 6> b{cx - d.spec.dw / 2, 0, zf - 0.15, cx + d.spec.dw / 2, d.spec.dh, zf + 0.25};
  return patch::objectBox(d.o, nullptr, &b);
}

int Openables::pick(const patch::Vec3& origin, const patch::Vec3& dir, double max) const {
  int best = -1;
  double bestT = max;
  for (size_t i = 0; i < list.size(); i++) {
    const double t = patch::rayBox(origin, dir, box(list[i]));
    if (t >= 0 && t < bestT) {
      bestT = t;
      best = static_cast<int>(i);
    }
  }
  // any part of a garage means its door: the one nearest to where the ray meets the garage
  double wholeT = bestT;
  int whole = -1;
  for (size_t i = 0; i < list.size(); i++) {
    const Openable& d = list[i];
    if (!d.garage()) continue;
    const double t = patch::rayBox(origin, dir, patch::objectBox(d.o));
    if (t < 0 || t > wholeT + 1e-9) continue;
    const patch::Vec3 hit{origin[0] + dir[0] * t, origin[1] + dir[1] * t, origin[2] + dir[2] * t};
    const double dist = std::hypot(hit[0] - d.at[0], hit[2] - d.at[2]);
    if (t < wholeT - 1e-9 || whole < 0 || dist < std::hypot(hit[0] - list[static_cast<size_t>(whole)].at[0], hit[2] - list[static_cast<size_t>(whole)].at[2])) {
      wholeT = t;
      whole = static_cast<int>(i);
    }
  }
  return whole >= 0 && wholeT < bestT - 0.6 ? whole : best >= 0 ? best : whole;
}

int Openables::near(double x, double y, double z, double reach) const {
  int best = -1;
  double bestD = reach;
  for (size_t i = 0; i < list.size(); i++) {
    const Openable& d = list[i];
    if (std::abs(d.at[1] - y) > 3.5) continue;
    const double dist = std::hypot(d.at[0] - x, d.at[2] - z);
    if (dist < bestD) {
      bestD = dist;
      best = static_cast<int>(i);
    }
  }
  return best;
}

bool Openables::set(int i, bool open, double time) {
  if (i < 0 || i >= static_cast<int>(list.size())) return false;
  Openable& d = list[static_cast<size_t>(i)];
  d.open = open;
  kept_[d.id] = Kept{open, d.usual()};
  log.push_back(Event{time, d.id, open});
  if (log.size() > 4000) log.erase(log.begin(), log.begin() + 1000);
  return true;
}

bool Openables::told(const std::string& id, bool open, double time) {
  const int i = find(id);
  if (i < 0) {
    if (told_.size() < 4000) told_[id] = open;
    return false;
  }
  if (list[static_cast<size_t>(i)].open == open) return true;
  return set(i, open, time);
}

// --- 2.6.x lane editor: a player who joins later is told the doors' state ---
std::vector<std::pair<std::string, bool>> Openables::chosen() const {
  std::vector<std::pair<std::string, bool>> out;
  for (const auto& [id, k] : kept_)
    if (k.open != k.usual && !told_.count(id)) out.emplace_back(id, k.open);
  // (told of, its tile not here: what the other player said – its usual state is not known here, so it is passed on as it is)
  for (const auto& [id, open] : told_) out.emplace_back(id, open);
  std::sort(out.begin(), out.end());
  return out;
}
// --- 2.6.x lane editor: end ---

bool Openables::toggle(int i, double time) {
  if (i < 0 || i >= static_cast<int>(list.size())) return false;
  return set(i, !list[static_cast<size_t>(i)].open, time);
}

std::vector<int> Openables::step(double dt, std::vector<int>* arrived) {
  std::vector<int> moved;
  for (size_t i = 0; i < list.size(); i++) {
    Openable& d = list[i];
    if (!d.moving()) continue;
    const double by = dt / std::max(0.05, d.t);
    d.v = d.open ? std::min(1.0, d.v + by) : std::max(0.0, d.v - by);
    moved.push_back(static_cast<int>(i));
    if (!d.moving() && arrived) arrived->push_back(static_cast<int>(i));
  }
  return moved;
}

void Openables::walls(const std::string& key, std::vector<double>& out) const {
  int lastThing = -1;
  for (const Openable& d : list) {
    if (d.tile != key) continue;
    if (d.garage()) {
      // (a garage's own walls once, with its first door)
      if (d.thing != lastThing)
        for (const patch::GarageWall& w : patch::garageWalls(d.spec)) patch::garageWallInto(d.o, w, out);
      lastThing = d.thing;
      for (const patch::GarageWall& w : patch::garageDoorWalls(d.spec, d.bay, d.v)) patch::garageWallInto(d.o, w, out);
      continue;
    }
    // a thing: its box where it is now; one that turns up out of the way (a barrier's arm) stops nothing once it is half up
    const ObjectOpens& op = *d.o.op;
    const bool upright = op.k == "slide" || op.k == "roll" || std::abs(op.ax[1]) >= 0.9;
    if (!upright && d.v > 0.5) continue;
    const patch::ObjectBox b = patch::objectBox(openedObject(d.o, d.v));
    if (b.hi() - b.lo() < 0.15) continue;
    boxWalls(b, out);
  }
}

void Openables::showAt(double t) {
  for (Openable& d : list) {
    bool open = d.usual();
    for (const Event& e : log)
      if (e.t <= t && e.id == d.id) open = e.open;
    d.open = open;
  }
}

}  // namespace fs
