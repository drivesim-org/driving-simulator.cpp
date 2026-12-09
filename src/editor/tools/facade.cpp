// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/facade.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>

#include "editor/editor.h"
#include "editor/tools/building_paint.h"
#include "editor/tools/building_roof.h"
#include "world/tilefmt.h"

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

// --- 2.6.x lane editor: windows after a house is resized ---
namespace {

/** a wall's length and height to its eaves, its storeys */
struct WallSize {
  double length = 0, height = 0;
  int storeys = 1;
};
WallSize wallSize(const BuildingSpec& s, size_t wall) {
  WallSize out;
  const size_t n = s.p.size() / 2;
  if (n < 3 || wall >= n) return out;
  const size_t j = (wall + 1) % n;
  out.length = std::hypot(s.p[j * 2] - s.p[wall * 2], s.p[j * 2 + 1] - s.p[wall * 2 + 1]);
  out.height = wallHeight(s, wall);
  out.storeys = std::max(1, wallLayout(s, wall, out.length, out.height).storeys);
  return out;
}

/** how far the thing of `what` at `k` sticks out of the wall (0: it fits), and whether it would fit somewhere along it */
std::pair<bool, bool> misfit(const WallFacade& f, const std::string& what, size_t k, const WallSize& z) {
  constexpr double E = 0.05;
  const auto along = [&](double u, double w) { return u - w / 2 < -E || u + w / 2 > z.length + E; };
  if (what == "one") {
    const auto& [u, v, w, h] = f.one[k];
    return {along(u, w) || v < -E || v + h > z.height + E, w <= z.length && h <= z.height};
  }
  if (what == "doors") {
    const auto& [u, w, h, st] = f.doors[k];
    (void)st;
    return {along(u, w) || h > z.height + E, w <= z.length && h <= z.height};
  }
  if (what == "balc") {
    const auto& [u, storey, w, d] = f.balc[k];
    (void)d;
    return {along(u, w) || storey >= z.storeys || storey < 1, w <= z.length && z.storeys > 1};
  }
  const auto& [u, w, h] = f.shops[k];
  return {along(u, w) || h > z.height + E, w <= z.length && h <= z.height};
}

}  // namespace

std::vector<WallMisfit> wallMisfits(const BuildingSpec& s) {
  std::vector<WallMisfit> out;
  const size_t n = s.p.size() / 2;
  for (const auto& [wall, f] : s.fw) {
    if (wall >= n) continue;
    const WallSize z = wallSize(s, wall);
    const auto each = [&](const char* what, size_t count) {
      for (size_t k = 0; k < count; k++) {
        const auto [off, movable] = misfit(f, what, k, z);
        if (off) out.push_back(WallMisfit{wall, what, k, movable});
      }
    };
    each("one", f.one.size());
    each("doors", f.doors.size());
    each("balc", f.balc.size());
    each("shops", f.shops.size());
  }
  return out;
}

bool fitWalls(Editor& ed, bool dropAll) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s) return false;
  const std::vector<WallMisfit> bad = wallMisfits(*s);
  if (bad.empty()) return false;
  std::map<size_t, WallFacade> fw = s->fw;
  // (taken away from the back of each list, so the places of the others stay)
  std::map<std::pair<size_t, std::string>, std::vector<size_t>> drop;
  for (const WallMisfit& m : bad) {
    WallFacade& f = fw[m.wall];
    const WallSize z = wallSize(*s, m.wall);
    if (dropAll || !m.movable) {
      drop[{m.wall, m.what}].push_back(m.k);
      continue;
    }
    const auto onto = [&](double& u, double w) { u = std::clamp(u, w / 2, std::max(w / 2, z.length - w / 2)); };
    if (m.what == "one") {
      auto& [u, v, w, h] = f.one[m.k];
      onto(u, w);
      v = std::clamp(v, 0.0, std::max(0.0, z.height - h));
    } else if (m.what == "doors") {
      onto(f.doors[m.k][0], f.doors[m.k][1]);
    } else if (m.what == "balc") {
      onto(f.balc[m.k][0], f.balc[m.k][2]);
      f.balc[m.k][1] = std::clamp(f.balc[m.k][1], 1.0, static_cast<double>(std::max(1, z.storeys - 1)));
    } else {
      onto(f.shops[m.k][0], f.shops[m.k][1]);
    }
  }
  for (auto& [key, list] : drop) {
    std::sort(list.rbegin(), list.rend());
    WallFacade& f = fw[key.first];
    for (const size_t k : list) {
      if (key.second == "one") eraseAt(f.one, static_cast<long>(k));
      else if (key.second == "doors") eraseAt(f.doors, static_cast<long>(k));
      else if (key.second == "balc") eraseAt(f.balc, static_cast<long>(k));
      else eraseAt(f.shops, static_cast<long>(k));
    }
  }
  for (auto it = fw.begin(); it != fw.end();) it = it->second.empty() ? fw.erase(it) : std::next(it);
  Json members = Json::makeObject();
  members.set("fw", fwMember(fw));
  return changeBuilding(ed, members, "ed.step.facade");
}
// --- 2.6.x lane editor: end ---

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
  // (2.6.0: a kept building's wall from its own foot – on a slope its walls are of different heights)
  v.height = wallHeight(*s, wall);
  v.kept = s->keep;
  v.measured = s->kept && wall < s->kept->measured.size() && s->kept->measured[wall];
  // (a kept building's roof is the map's own: its line along the wall is not known here)
  if (s->keep) v.top = {{0.0, 0.0}, {v.length, 0.0}};
  else
    for (const auto& q : roofLine(s->p, s->roof, s->r, s->dir, wall)) v.top.push_back({q[0] * v.length, q[1]});
  if (const auto it = s->fw.find(wall); it != s->fw.end()) v.facade = it->second;
  v.win = v.facade.win ? *v.facade.win : s->win ? *s->win : defaultWindows();
  v.colour = s->wc;
  // (2.6.0: what each storey band is made of here, and the part beyond the wall's line)
  for (size_t b = 0; b < BAND_COUNT; b++) {
    v.look[b] = wallMaterialAt(*s, wall, 0, b);
    v.lookBeyond[b] = wallMaterialAt(*s, wall, v.length + 1, b);
  }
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
    dropOwnOutline(others, s->p);
    // (2.6.0: blank only where the neighbour stands; nothing is put there – on a kept building's wall neither)
    const std::map<size_t, std::vector<std::array<double, 2>>> against = wallsAgainst(s->p, others);
    if (const auto it = against.find(wall); it != against.end()) {
      v.against = it->second;
      v.party = whollyAgainst(v.against, v.length);
    }
  }
  {
    BuildingSpec laid = *s;
    if (!v.against.empty()) laid.against[wall] = v.against;
    v.layout = wallLayout(laid, wall, v.length, v.height);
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
  } else if (what == "garage") {
    // (2.6.0: a garage's door – a door two and a half metres wide, at the ground)
    f.doors.push_back({u, 2.5, 2.1, 0.0});
    kind = "doors";
  } else if (what == "steps") {
    // (2.6.0: one more step up to the door nearest the place – the wall's own, or the building's one door)
    long best = -1;
    double least = 1e300;
    for (size_t i = 0; i < lay.w.doors.size() && i < lay.doorFrom.size(); i++) {
      if (lay.doorFrom[i] == "balc") continue;
      const double d = std::abs((lay.w.doors[i][0] + lay.w.doors[i][2]) / 2 - u);
      if (d < least) {
        least = d;
        best = static_cast<long>(i);
      }
    }
    if (best < 0) return false;
    const auto [from, k] = fromOf(lay.doorFrom[static_cast<size_t>(best)]);
    Json members = Json::makeObject();
    if (k < 0) {
      if (s->steps >= 6) return false;
      members.set("steps", Json(s->steps + 1));
    } else {
      if (static_cast<size_t>(k) >= f.doors.size() || f.doors[static_cast<size_t>(k)][3] >= 6) return false;
      f.doors[static_cast<size_t>(k)][3] += 1;
    }
    return commit(ed, *s, wall, f, std::move(members));
  } else {
    return false;
  }
  // (only what fits there: kept on the wall, on nothing else that is placed)
  BuildingSpec trial = *s;
  trial.fw[wall] = f;
  if (!view->against.empty()) trial.against[wall] = view->against;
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

// --- 2.6.0: what a wall is made of ---

namespace {

/** the part of a wall's facade a name means (null: no such part) */
WallMaterial* partOf(WallFacade& f, const std::string& part) {
  if (part == "wall") return &f.mat;
  if (part == "beyond") return &f.beyond;
  for (size_t b = 0; b < BAND_COUNT; b++)
    if (part == wallBandName(b)) return &f.band[b];
  return nullptr;
}

}  // namespace

WallMaterial wallPart(const WallFacade& f, const std::string& part) {
  WallFacade copy = f;
  const WallMaterial* m = partOf(copy, part);
  return m ? *m : WallMaterial{};
}

bool paintWall(Editor& ed, size_t wall, const std::string& part, const WallMaterial& with) {
  return changeWall(ed, wall, [&](WallFacade& f, const BuildingSpec&) {
    WallMaterial* m = partOf(f, part);
    // (the part beyond a line: only where the wall has one)
    if (!m || (part == "beyond" && f.split < 0)) return false;
    WallMaterial next = *m;
    if (with.st >= 0) next.st = with.st;
    if (!with.wc.empty()) next.wc = with.wc;
    if (!with.wt.empty()) next.wt = with.wt;
    if (next == *m) return false;
    *m = next;
    return true;
  });
}

bool clearWallPaint(Editor& ed, size_t wall, const std::string& part) {
  return changeWall(ed, wall, [&](WallFacade& f, const BuildingSpec&) {
    if (part.empty()) {
      if (!f.painted() && f.split < 0) return false;
      f.mat = WallMaterial{};
      f.beyond = WallMaterial{};
      for (WallMaterial& b : f.band) b = WallMaterial{};
      f.split = -1;
      return true;
    }
    WallMaterial* m = partOf(f, part);
    if (!m || m->empty()) return false;
    *m = WallMaterial{};
    return true;
  });
}

bool splitWall(Editor& ed, size_t wall, double u) {
  const std::optional<WallView> view = wallView(ed, wall);
  if (!view) return false;
  const double L = view->length;
  return changeWall(ed, wall, [&](WallFacade& f, const BuildingSpec& s) {
    if (u < 0) {
      if (f.split < 0) return false;
      f.split = -1;
      f.beyond = WallMaterial{};
      return true;
    }
    if (L < 1.0) return false;
    const double at = std::round(std::clamp(u, 0.5, L - 0.5) * 100) / 100;
    if (std::abs(at - f.split) < 1e-9) return false;
    f.split = at;
    // (a line alone says nothing: the part beyond it starts as facing brick – or as plain render on a brick wall –
    // so that it is seen at once; any other material is chosen after)
    if (f.beyond.empty()) f.beyond.st = wallMaterialAt(s, wall, 0, BAND_COUNT).st == BS_WALL_BRICK ? BS_WALL_HOUSE : BS_WALL_BRICK;
    return true;
  });
}

bool setPlinth(Editor& ed, size_t wall, double h) {
  return changeWall(ed, wall, [&](WallFacade& f, const BuildingSpec&) {
    const double v = std::round(std::clamp(h, 0.1, 2.0) * 100) / 100;
    if (std::abs(v - f.plinth) < 1e-9 || f.band[BAND_PLINTH].empty()) return false;
    f.plinth = v;
    return true;
  });
}

bool paintAllWalls(Editor& ed, size_t wall) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s || wall >= s->p.size() / 2) return false;
  const size_t n = s->p.size() / 2;
  WallFacade from;
  if (const auto it = s->fw.find(wall); it != s->fw.end()) from = it->second;
  const size_t j = (wall + 1) % n;
  const double fromL = std::hypot(s->p[j * 2] - s->p[wall * 2], s->p[j * 2 + 1] - s->p[wall * 2 + 1]);
  std::map<size_t, WallFacade> fw = s->fw;
  bool any = false;
  for (size_t w = 0; w < n; w++) {
    if (w == wall) continue;
    WallFacade f;
    if (const auto it = fw.find(w); it != fw.end()) f = it->second;
    WallFacade next = f;
    next.mat = from.mat;
    next.band = from.band;
    next.plinth = from.plinth;
    next.beyond = from.beyond;
    // (its line at the same share of each wall's length)
    const size_t k = (w + 1) % n;
    const double L = std::hypot(s->p[k * 2] - s->p[w * 2], s->p[k * 2 + 1] - s->p[w * 2 + 1]);
    next.split = from.split >= 0 && fromL > 0.1 && L >= 1.0 ? std::round(std::clamp(from.split / fromL * L, 0.5, L - 0.5) * 100) / 100 : -1;
    if (next.split < 0) next.beyond = WallMaterial{};
    if (next.mat == f.mat && next.band == f.band && next.beyond == f.beyond && std::abs(next.split - f.split) < 1e-9 && std::abs(next.plinth - f.plinth) < 1e-9) continue;
    any = true;
    if (next.empty()) fw.erase(w);
    else fw[w] = next;
  }
  if (!any) return false;
  Json members = Json::makeObject();
  members.set("fw", fwMember(fw));
  return changeBuilding(ed, members, "ed.b26.stepPaint");
}

// --- 2.6.0: the wall plain where a model is attached to it ---

namespace {

std::optional<patch::Op> blankOp(const Editor& ed, const patch::Ref& building, size_t wall, double u0, double u1, double v0, double v1, bool on) {
  const std::optional<BuildingSpec> s = buildingOf(ed, building);
  if (!s || wall >= s->p.size() / 2) return std::nullopt;
  const auto r = [](double v) { return std::round(v * 100) / 100; };
  const std::array<double, 4> rect{r(std::min(u0, u1)), r(std::min(v0, v1)), r(std::max(u0, u1)), r(std::max(v0, v1))};
  if (rect[2] - rect[0] < 0.05 || rect[3] - rect[1] < 0.05) return std::nullopt;
  std::map<size_t, WallFacade> fw = s->fw;
  WallFacade& f = fw[wall];
  const auto same = [&](const std::array<double, 4>& b) { return std::abs(b[0] - rect[0]) < 0.06 && std::abs(b[1] - rect[1]) < 0.06 && std::abs(b[2] - rect[2]) < 0.06 && std::abs(b[3] - rect[3]) < 0.06; };
  const auto had = std::find_if(f.blank.begin(), f.blank.end(), same);
  if (on) {
    if (had != f.blank.end() || f.blank.size() >= 64) return std::nullopt;
    f.blank.push_back(rect);
  } else {
    if (had == f.blank.end()) return std::nullopt;
    f.blank.erase(had);
  }
  if (f.empty()) fw.erase(wall);
  Json members = Json::makeObject();
  members.set("fw", fwMember(fw));
  return buildingChangeOp(ed, building, members);
}

}  // namespace

std::optional<patch::Op> blankFacadeOp(const Editor& ed, const patch::Ref& building, size_t wall, double u0, double u1, double v0, double v1) { return blankOp(ed, building, wall, u0, u1, v0, v1, true); }

std::optional<patch::Op> unblankFacadeOp(const Editor& ed, const patch::Ref& building, size_t wall, double u0, double u1, double v0, double v1) { return blankOp(ed, building, wall, u0, u1, v0, v1, false); }

bool blankFacadeAt(Editor& ed, const patch::Ref& building, size_t wall, double u0, double u1, double v0, double v1) {
  const std::optional<patch::Op> o = blankFacadeOp(ed, building, wall, u0, u1, v0, v1);
  if (!o) return false;
  Step step;
  step.label = "ed.step.facade";
  step.what = "building";
  step.ops = {*o};
  return ed.apply(std::move(step));
}

}  // namespace fs::ed
