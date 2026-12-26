// SPDX-License-Identifier: AGPL-3.0-only
#include "game/game_openables.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "audio/audio.h"
#include "game/game.h"
#include "game/openplay.h"
#include "game/replay.h"
#include "i18n/index.h"
#include "net/online.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "ui/hud.h"
#include "world/assets.h"

namespace fs {

namespace {

std::string sourceKey(const std::string& tile) { return "open:" + tile; }

/** the collisions of a tile's things that open, as they stand now */
void collide(Game& g, OpenablesState& st, const std::string& key) {
  g.collider->remove(sourceKey(key));
  std::vector<double> walls;
  st.all.walls(key, walls);
  if (walls.empty()) return;
  g.collider->add({.key = sourceKey(key), .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr, .segments = nullptr, .discs = {}, .tallWalls = walls, .tallPosts = {}});
}

/** the picture of one thing as far open as it is */
void show(OpenablesState& st, const Openable& d) {
  const auto it = st.shown.find(d.tile);
  if (it == st.shown.end() || d.thing < 0 || d.thing >= static_cast<int>(it->second.size())) return;
  const OpenablesState::Shown& s = it->second[static_cast<size_t>(d.thing)];
  if (s.garage) s.garage->pose(d.bay, d.v);
  else if (s.node) poseOpening(*s.node, d.o, d.v);
}

/** the objects of a tile's picture drawn for models (render/props.cpp names them "objects:model") */
void modelNodes(const ObjectPtr& in, std::vector<ObjectPtr>& out, int depth = 0) {
  for (const ObjectPtr& c : in->children) {
    if (c->name == "objects:model") out.push_back(c);
    else if (depth < 2 && c->name != "garage") modelNodes(c, out, depth + 1);
  }
}

/** where the player is: on foot, or the vehicle (`standing`: it does not move) */
bool playerAt(Game& g, double& x, double& y, double& z, bool& foot, bool& standing) {
  if (const OnFoot* w = g.walker.get()) {
    x = w->x;
    y = w->y;
    z = w->z;
    foot = true;
    standing = true;
    return true;
  }
  if (!g.vehicle) return false;
  x = g.mpos[0];
  y = g.mpos[1];
  z = g.mpos[2];
  foot = false;
  standing = std::abs(g.vehicle->speed) < 0.4;
  return true;
}

/** the door the key means now (-1: none) */
int doorHere(Game& g, OpenablesState& st) {
  double x = 0, y = 0, z = 0;
  bool foot = false, standing = false;
  if (g.state != "drive" || !playerAt(g, x, y, z, foot, standing) || !standing) return -1;
  return st.all.near(x, y, z, foot ? 3.2 : 8.0);
}

void toggled(Game& g, OpenablesState& st, int i) {
  if (i < 0 || i >= static_cast<int>(st.all.list.size())) return;
  const Openable& d = st.all.list[static_cast<size_t>(i)];
  // (a garage's door runs on its motor or is heaved up: the latch, then the thud when it is home – openablesFrame)
  if (g.audio) g.audio->click(d.open ? "door" : "airShort");
  // (playing together: the others are told)
  if (g.online && g.online->session) g.online->session->event(DOOR_EVENT, doorEvent(d.id, d.open));
}

}  // namespace

OpenablesState& openables(Game& g) {
  if (!g.openables) g.openables = std::make_shared<OpenablesState>();
  return *g.openables;
}

bool openableThing(const TileObject& o) { return Openables::opens(o); }

void openablesTile(Game& g, LoadedTile& tile, bool loaded) {
  OpenablesState& st = openables(g);
  st.shown.erase(tile.key);
  if (!loaded) {
    st.all.remove(tile.key);
    g.collider->remove(sourceKey(tile.key));
    return;
  }
  st.all.tile(tile.key, tile.header.objects);
  bool any = false;
  for (const Openable& d : st.all.list) any = any || d.tile == tile.key;
  if (!any) {
    g.collider->remove(sourceKey(tile.key));
    return;
  }
  // the pictures: a garage is made and hung into the tile's picture; a model that opens is the object the tile drew for it
  std::vector<ObjectPtr> models;
  if (tile.group) modelNodes(tile.group, models);
  std::vector<bool> taken(models.size(), false);
  std::vector<OpenablesState::Shown>& shown = st.shown[tile.key];
  for (const TileObject& o : tile.header.objects) {
    if (!Openables::opens(o)) continue;
    OpenablesState::Shown s;
    if (patch::isGarage(o) && !patch::hasModel(o)) {
      s.garage = std::make_shared<GarageModel>(o);
      if (tile.group) tile.group->add(s.garage->root);
    } else {
      for (size_t i = 0; i < models.size(); i++) {
        if (taken[i]) continue;
        const Vector3& p = models[i]->position;
        if (std::abs(p.x - o.x) > 1e-6 || std::abs(p.z - o.z) > 1e-6 || std::abs(p.y - objectY(o)) > 1e-6) continue;
        taken[i] = true;
        s.node = models[i];
        break;
      }
    }
    shown.push_back(std::move(s));
  }
  for (const Openable& d : st.all.list)
    if (d.tile == tile.key) show(st, d);
  collide(g, st, tile.key);
}

void openablesFrame(Game& g, double dt) {
  if (!g.openables) return;
  OpenablesState& st = *g.openables;
  if (st.all.list.empty()) return;
  // a replay: every door as it was at the replay's clock; back in the drive: as it was left
  const bool replaying = g.state == "replay" && g.replay;
  if (replaying) st.all.showAt(g.replay->t);
  else if (st.replaying) st.all.showAt(std::numeric_limits<double>::infinity());
  st.replaying = replaying;
  // the demonstration drive's own garage: a shut door before the car it drives opens for it
  if (g.state == "drive" && g.demo && g.demo->active && g.vehicle && !g.walker && std::abs(g.vehicle->speed) < 4) {
    const int i = st.all.near(g.mpos[0], g.mpos[1], g.mpos[2], 9);
    if (i >= 0 && st.all.list[static_cast<size_t>(i)].garage() && !st.all.list[static_cast<size_t>(i)].open) {
      const Openable& d = st.all.list[static_cast<size_t>(i)];
      // (only when the car looks at it)
      const double fx = -std::sin(g.vehicle->yaw), fz = -std::cos(g.vehicle->yaw);
      const double tx = d.at[0] - g.mpos[0], tz = d.at[2] - g.mpos[2];
      if (fx * tx + fz * tz > 0.5 * std::hypot(tx, tz) && st.all.set(i, true, g.time)) toggled(g, st, i);
    }
  }
  std::vector<int> arrived;
  const std::vector<int> moved = st.all.step(dt, &arrived);
  if (moved.empty()) return;
  std::vector<std::string> tiles;
  for (const int i : moved) {
    const Openable& d = st.all.list[static_cast<size_t>(i)];
    show(st, d);
    if (std::find(tiles.begin(), tiles.end(), d.tile) == tiles.end()) tiles.push_back(d.tile);
  }
  for (const std::string& key : tiles) collide(g, st, key);
  if (g.audio && !replaying)
    for (const int i : arrived)
      if (!st.all.list[static_cast<size_t>(i)].open) g.audio->click("doorShut");
}

bool openablesTap(Game& g, double ox, double oy, double oz, double dx, double dy, double dz) {
  if (!g.openables || g.state != "drive") return false;
  OpenablesState& st = *g.openables;
  const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (len < 1e-9) return false;
  const int i = st.all.pick({ox, oy, oz}, {dx / len, dy / len, dz / len});
  if (i < 0 || !st.all.toggle(i, g.time)) return false;
  toggled(g, st, i);
  return true;
}

bool openablesKey(Game& g) {
  if (!g.openables) return false;
  OpenablesState& st = *g.openables;
  const int i = doorHere(g, st);
  if (i < 0 || !st.all.toggle(i, g.time)) return false;
  toggled(g, st, i);
  return true;
}

void openablesHud(Game& g, HudState& hs, bool touch) {
  if (!g.openables || g.time < g.tipUntil) return;
  OpenablesState& st = *g.openables;
  const int i = doorHere(g, st);
  if (i < 0) return;
  // (what the tip says already has its own key – getting in, a notice to confirm: a door is offered only on an empty line, or over the hint of how to walk)
  if (!hs.tip.empty() && !hs.tipAction.empty() && hs.tipAction != OPEN_KEY) return;
  const Openable& d = st.all.list[static_cast<size_t>(i)];
  const std::string& lang = g.settings.lang;
  const std::string what = tr(d.garage() ? (d.open ? "open.garageShut" : "open.garage") : (d.open ? "open.thingShut" : "open.thing"), lang);
  hs.tip = tr(touch ? "openTipTouch" : "openTip", lang, {{"what", what}});
  hs.tipAction = OPEN_KEY;
}

bool openablesToggleAt(Game& g, double x, double z, std::optional<bool> open, double reach) {
  if (!g.openables) return false;
  OpenablesState& st = *g.openables;
  int best = -1;
  double bestD = reach;
  for (size_t i = 0; i < st.all.list.size(); i++) {
    const double d = std::hypot(st.all.list[i].at[0] - x, st.all.list[i].at[2] - z);
    if (d < bestD) {
      bestD = d;
      best = static_cast<int>(i);
    }
  }
  if (best < 0) return false;
  const bool to = open ? *open : !st.all.list[static_cast<size_t>(best)].open;
  if (st.all.list[static_cast<size_t>(best)].open == to) return true;
  st.all.set(best, to, g.time);
  toggled(g, st, best);
  return true;
}

Json doorEvent(const std::string& id, bool open) {
  Json j = Json::makeObject();
  j.set("id", Json(id));
  j.set("open", Json(open));
  return j;
}

// --- 2.6.x lane editor: a player who joins later is told the doors' state ---
std::vector<Json> doorsEvents(const Openables& all, size_t most) {
  std::vector<Json> out;
  Json list = Json::makeArray();
  size_t bytes = 0;
  for (const auto& [id, open] : all.chosen()) {
    if (id.size() > 160) continue;
    // (an entry: ["<id>",true], with its comma)
    const size_t b = id.size() + 12;
    if (bytes + b > 7600 && !list.array.empty()) {
      if (out.size() + 1 >= most) break;
      Json e = Json::makeObject();
      e.set("list", std::move(list));
      out.push_back(std::move(e));
      list = Json::makeArray();
      bytes = 0;
    }
    Json pair = Json::makeArray();
    pair.push(Json(id));
    pair.push(Json(open));
    list.push(std::move(pair));
    bytes += b;
  }
  if (!list.array.empty()) {
    Json e = Json::makeObject();
    e.set("list", std::move(list));
    out.push_back(std::move(e));
  }
  return out;
}

bool openablesJoined(Game& g, const std::string& who) {
  if (!g.online || !g.online->session || !g.online->session->amHost() || who == g.online->session->you) return false;
  bool sent = false;
  for (const Json& e : doorsEvents(openables(g).all)) sent = g.online->session->event(DOORS_EVENT, e) || sent;
  return sent;
}
// --- 2.6.x lane editor: end ---

bool openablesHeard(Game& g, const std::string& kind, const Json& data) {
  // --- 2.6.x lane editor: the doors' state told to one who joined later (every door as the host has it) ---
  if (kind == DOORS_EVENT && data.isObject() && data.at("list").isArray()) {
    OpenablesState& st = openables(g);
    size_t n = 0;
    for (const Json& p : data.at("list").array) {
      if (++n > 800) break;
      if (!p.isArray() || p.array.size() != 2 || !p.array[0].isString() || p.array[0].str.size() > 160 || !p.array[1].isBool()) continue;
      st.all.told(p.array[0].str, p.array[1].boolean, g.time);
    }
    return true;
  }
  // --- 2.6.x lane editor: end ---
  if (kind != DOOR_EVENT || !data.isObject() || !data.at("id").isString() || data.at("id").str.size() > 160) return false;
  const bool open = data.at("open").isBool() && data.at("open").boolean;
  OpenablesState& st = openables(g);
  const int i = st.all.find(data.at("id").str);
  const bool was = i >= 0 && st.all.list[static_cast<size_t>(i)].open;
  st.all.told(data.at("id").str, open, g.time);
  // (heard as a door of one's own: the latch – the thud follows when it is home)
  if (i >= 0 && was != open && g.audio && g.state != "replay") g.audio->click(open ? "door" : "airShort");
  return true;
}

}  // namespace fs
