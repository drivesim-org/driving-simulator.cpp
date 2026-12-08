// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/facade.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>

#include "editor/editor.h"
#include "editor/tools/building_roof.h"

namespace fs::ed {

namespace {

const double STOREY = 2.9;

/** the member `fw` of a building as a record (none: no wall says anything of its own) */
Json fwMember(const std::map<size_t, WallFacade>& fw) {
  Json j = Json::makeObject();
  for (const auto& [wall, f] : fw)
    if (!f.empty()) j.set(std::to_string(wall), wallFacadeRecord(f));
  return j.object.empty() ? Json() : j;
}

/** "one:3" → ("one", 3); "door" → ("door", -1) */
std::pair<std::string, long> fromOf(const std::string& from) {
  const size_t c = from.find(':');
  if (c == std::string::npos) return {from, -1};
  return {from.substr(0, c), std::atol(from.c_str() + c + 1)};
}

/** is an item of the wall's own of that kind and place in the layout – was it put where it fits? */
bool laidOut(const WallLayout& lay, const std::string& kind, size_t i) {
  const std::string key = kind + ":" + std::to_string(i);
  const std::vector<std::string>* list = kind == "one" ? &lay.winFrom : kind == "doors" ? &lay.doorFrom : kind == "balc" ? &lay.balcFrom : &lay.shopFrom;
  return std::find(list->begin(), list->end(), key) != list->end();
}

/** the building's members that change: its `fw` with this wall's facade, and the others given */
bool commit(Editor& ed, const BuildingSpec& s, size_t wall, const WallFacade& f, Json members) {
  std::map<size_t, WallFacade> fw = s.fw;
  if (f.empty()) fw.erase(wall);
  else fw[wall] = f;
  members.set("fw", fwMember(fw));
  return changeBuilding(ed, members, "ed.step.facade");
}

template <typename T>
void eraseAt(std::vector<T>& v, long i) {
  if (i >= 0 && static_cast<size_t>(i) < v.size()) v.erase(v.begin() + i);
}

}  // namespace

std::optional<WallView> wallView(const Editor& ed, size_t wall) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s) return std::nullopt;
  const size_t n = s->p.size() / 2;
  if (n < 3 || wall >= n) return std::nullopt;
  WallView v;
  v.wall = wall;
  v.walls = n;
  const size_t j = (wall + 1) % n;
  v.length = std::hypot(s->p[j * 2] - s->p[wall * 2], s->p[j * 2 + 1] - s->p[wall * 2 + 1]);
  v.height = s->h;
  for (const auto& q : roofLine(s->p, s->roof, s->r, s->dir, wall)) v.top.push_back({q[0] * v.length, q[1]});
  v.layout = wallLayout(*s, wall, v.length, s->h);
  if (const auto it = s->fw.find(wall); it != s->fw.end()) v.facade = it->second;
  v.win = v.facade.win ? *v.facade.win : s->win ? *s->win : defaultWindows();
  v.colour = s->wc;
  // (a wall against another building has nothing: the building is made so – partyWalls)
  if (ed.host().tiles && ed.host().patches && ed.selected) {
    double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
    for (size_t i = 0; i + 1 < s->p.size(); i += 2) {
      x0 = std::min(x0, s->p[i]);
      x1 = std::max(x1, s->p[i]);
      z0 = std::min(z0, s->p[i + 1]);
      z1 = std::max(z1, s->p[i + 1]);
    }
    std::vector<std::vector<double>> others = standingOutlines(*ed.host().tiles, *ed.host().patches, x0, z0, x1, z1, ed.selected->ref);
    std::erase_if(others, [&](const std::vector<double>& o) { return o == s->p; });
    const std::vector<bool> party = partyWalls(s->p, others);
    v.party = wall < party.size() && party[wall];
  }
  if (v.party) {
    const int storeys = v.layout.storeys;
    v.layout = WallLayout{};
    v.layout.storeys = storeys;
  }
  return v;
}

long wallAt(const Editor& ed, double x, double z) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  size_t wall = 0;
  double u = 0;
  if (!s || !nearestWall(*s, x, z, wall, u)) return -1;
  return static_cast<long>(wall);
}

bool changeWall(Editor& ed, size_t wall, const std::function<bool(WallFacade&, const BuildingSpec&)>& edit) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s || wall >= s->p.size() / 2) return false;
  WallFacade f;
  if (const auto it = s->fw.find(wall); it != s->fw.end()) f = it->second;
  if (!edit(f, *s)) return false;
  return commit(ed, *s, wall, f, Json::makeObject());
}

bool tapWall(Editor& ed, size_t wall, const std::string& what, double u, double v) {
  const std::optional<WallView> view = wallView(ed, wall);
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!view || !s || view->party) return false;
  const double L = view->length, H = view->height;
  if (u < -0.5 || u > L + 0.5 || v < -0.5 || v > H + 0.5) return false;
  WallFacade f = view->facade;
  const WallLayout& lay = view->layout;
  if (what == "erase") {
    // what lies at the place: a balcony (with its door) first, then a shop front, a door, a window – the smallest that holds it
    const double M = 0.15;
    Json members = Json::makeObject();
    for (size_t i = 0; i < lay.w.balconies.size() && i < lay.balcFrom.size(); i++) {
      const auto& b = lay.w.balconies[i];
      if (u < b[0] - M || u > b[1] + M || v < b[2] - M || v > b[2] + 2.2 + M) continue;
      const auto [kind, k] = fromOf(lay.balcFrom[i]);
      if (k < 0) members.set("balc", Json());
      else eraseAt(f.balc, k);
      return commit(ed, *s, wall, f, std::move(members));
    }
    for (size_t i = 0; i < lay.w.shopfront.size() && i < lay.shopFrom.size(); i++) {
      const auto& r = lay.w.shopfront[i];
      if (u < r[0] - M || u > r[2] + M || v < r[1] - M || v > r[3] + M) continue;
      const auto [kind, k] = fromOf(lay.shopFrom[i]);
      if (k < 0) members.set("shop", Json());
      else eraseAt(f.shops, k);
      return commit(ed, *s, wall, f, std::move(members));
    }
    for (size_t i = 0; i < lay.w.doors.size() && i < lay.doorFrom.size(); i++) {
      const auto& r = lay.w.doors[i];
      if (u < r[0] - M || u > r[2] + M || v < -M || v > r[3] + M) continue;
      const auto [kind, k] = fromOf(lay.doorFrom[i]);
      if (kind == "balc") continue;
      if (k < 0) {
        members.set("door", Json());
        members.set("steps", Json(0));
      } else eraseAt(f.doors, k);
      return commit(ed, *s, wall, f, std::move(members));
    }
    for (size_t i = 0; i < lay.w.windows.size() && i < lay.winFrom.size(); i++) {
      const auto& r = lay.w.windows[i];
      if (u < r[0] - M || u > r[2] + M || v < r[1] - M || v > r[3] + M) continue;
      const auto [kind, k] = fromOf(lay.winFrom[i]);
      // (a window by rule is one of a grid: fewer columns or storeys take it)
      if (k < 0) return false;
      eraseAt(f.one, k);
      return commit(ed, *s, wall, f, std::move(members));
    }
    return false;
  }
  std::string kind;
  if (what == "window") {
    const std::array<double, 4>& w = view->win;
    f.one.push_back({u, v - w[1] / 2, w[0], w[1]});
    kind = "one";
  } else if (what == "door") {
    // (as many steps as the wall's other doors have)
    int steps = f.doors.empty() ? 0 : static_cast<int>(f.doors[0][3]);
    if (f.doors.empty() && s->door && s->p.size() >= 6 && static_cast<size_t>(std::max(0.0, s->door->at(0))) % (s->p.size() / 2) == wall) steps = s->steps;
    f.doors.push_back({u, 1.0, 2.1, static_cast<double>(steps)});
    kind = "doors";
  } else if (what == "balcony") {
    const int storey = std::clamp(static_cast<int>(std::floor(v / STOREY)), 1, std::max(1, lay.storeys - 1));
    f.balc.push_back({u, static_cast<double>(storey), 2.5, 1.2});
    kind = "balc";
  } else if (what == "shop") {
    f.shops.push_back({u, 4.0, 2.6});
    kind = "shops";
  } else {
    return false;
  }
  // (only what fits there: kept on the wall, on nothing else that is placed)
  BuildingSpec trial = *s;
  trial.fw[wall] = f;
  const size_t last = kind == "one" ? f.one.size() - 1 : kind == "doors" ? f.doors.size() - 1 : kind == "balc" ? f.balc.size() - 1 : f.shops.size() - 1;
  if (!laidOut(wallLayout(trial, wall, L, H), kind, last)) return false;
  return commit(ed, *s, wall, f, Json::makeObject());
}

bool setWallColumns(Editor& ed, size_t wall, int cols) {
  return changeWall(ed, wall, [cols](WallFacade& f, const BuildingSpec&) {
    const int c = std::clamp(cols, -1, 60);
    if (c == f.cols) return false;
    f.cols = c;
    return true;
  });
}

bool setWallRows(Editor& ed, size_t wall, int first, int last) {
  return changeWall(ed, wall, [first, last](WallFacade& f, const BuildingSpec&) {
    const int a = std::clamp(first, 0, 60), b = last < 0 ? -1 : std::clamp(last, a, 60);
    if (a == f.from && b == f.to) return false;
    f.from = a;
    f.to = b;
    return true;
  });
}

bool setWallWindows(Editor& ed, size_t wall, const std::optional<std::array<double, 4>>& win) {
  return changeWall(ed, wall, [&win](WallFacade& f, const BuildingSpec&) {
    std::optional<std::array<double, 4>> w = win;
    if (w) {
      (*w)[0] = std::clamp((*w)[0], 0.4, 4.0);
      (*w)[1] = std::clamp((*w)[1], 0.4, 2.4);
      (*w)[2] = std::clamp((*w)[2], 0.2, 2.0);
      (*w)[3] = std::clamp((*w)[3], 0.3, 6.0);
    }
    if (w == f.win) return false;
    f.win = w;
    return true;
  });
}

bool setWallSteps(Editor& ed, size_t wall, int steps) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s || wall >= s->p.size() / 2) return false;
  const int n = std::clamp(steps, 0, 6);
  WallFacade f;
  if (const auto it = s->fw.find(wall); it != s->fw.end()) f = it->second;
  bool any = false;
  for (auto& d : f.doors)
    if (static_cast<int>(d[3]) != n) {
      d[3] = n;
      any = true;
    }
  Json members = Json::makeObject();
  // (the building's one door, where it is on this wall)
  if (s->door && static_cast<size_t>(std::max(0.0, s->door->at(0))) % (s->p.size() / 2) == wall && s->steps != n) {
    members.set("steps", Json(n));
    any = true;
  }
  if (!any) return false;
  return commit(ed, *s, wall, f, std::move(members));
}

bool clearWall(Editor& ed, size_t wall) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s || wall >= s->p.size() / 2) return false;
  const size_t n = s->p.size() / 2;
  const auto here = [&](const std::optional<std::array<double, 4>>& q) { return q && static_cast<size_t>(std::max(0.0, q->at(0))) % n == wall; };
  Json members = Json::makeObject();
  if (here(s->door)) {
    members.set("door", Json());
    members.set("steps", Json(0));
  }
  if (here(s->balc)) members.set("balc", Json());
  if (here(s->shop)) members.set("shop", Json());
  if (members.object.empty() && !s->fw.count(wall)) return false;
  return commit(ed, *s, wall, WallFacade{}, std::move(members));
}

}  // namespace fs::ed
