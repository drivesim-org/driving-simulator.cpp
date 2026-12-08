// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Along a road, 2.4 (docs/EDITOR.md 5.5 (d), the leftovers of slices R3 and R4; lane e): road texts (`rt`), zigzag
 * lines over a stretch (`zs`, a bus stop's – Zeichen 299) and driveways – the kerb of a side lowered over a stretch
 * (`xl.dw` / `xr.dw`, read by the mesher and by the world's surface: worldgen/roadmesh.cpp, world/world.cpp).  Each
 * change writes the road's list whole, in the order of its stations, as the strip's other things do
 * (editor/tools/junction_edit.cpp).
 */
#include <algorithm>
#include <cmath>
#include <tuple>

#include "editor/tools/junction.h"
#include "patch/format.h"
#include "world/xsection.h"

namespace fs::ed {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }

/** the room along a road for a stretch `len` long round `s`: not in its junctions' areas (its middle) */
double alongStation(const Edge& e, double s, double half) {
  const double lo = e.cutA + half + 0.5, hi = e.len - e.cutB - half - 0.5;
  if (lo > hi) return round2(e.len / 2);
  return round2(std::max(lo, std::min(hi, s)));
}

/** the longest a stretch can be on this road */
double alongRoom(const Edge& e) { return std::max(0.0, e.len - e.cutA - e.cutB - 1); }

Json numberList(const std::vector<double>& v) {
  Json out = Json::makeArray();
  for (double x : v) out.push(Json(round2(x)));
  return out;
}

/** entries of `stride` numbers sorted by their first */
void sortRows(std::vector<double>& v, size_t stride) {
  std::vector<std::vector<double>> rows;
  for (size_t i = 0; i + stride <= v.size(); i += stride) rows.emplace_back(v.begin() + static_cast<long>(i), v.begin() + static_cast<long>(i + stride));
  std::stable_sort(rows.begin(), rows.end(), [](const std::vector<double>& a, const std::vector<double>& b) { return a[0] < b[0]; });
  v.clear();
  for (const auto& r : rows) v.insert(v.end(), r.begin(), r.end());
}

Json textsJson(const std::vector<std::tuple<std::string, double, int>>& list) {
  Json out = Json::makeArray();
  for (const auto& [text, s, dir] : list) {
    Json row = Json::makeArray();
    row.push(Json(text));
    row.push(Json(round2(s)));
    row.push(Json(dir < 0 ? -1 : 1));
    out.push(std::move(row));
  }
  return out;
}

void sortTexts(std::vector<std::tuple<std::string, double, int>>& list) {
  std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return std::get<1>(a) < std::get<1>(b); });
}

/** a side's member key and its driveways */
const char* sideKey(int side) { return side > 0 ? "xl.dw" : "xr.dw"; }
std::vector<double> drivewaysOf(const Edge& e, int side) {
  const RoadSideJson* xs = side > 0 ? e.xl.get() : e.xr.get();
  return xs && xs->dw ? *xs->dw : std::vector<double>();
}

/** a stretch [from, to] of `len` round `mid`, kept off the junctions */
std::pair<double, double> stretchAt(const Edge& e, double mid, double len) {
  len = std::max(1.0, std::min(len, alongRoom(e)));
  const double m = alongStation(e, mid, len / 2);
  return {round2(m - len / 2), round2(m + len / 2)};
}

}  // namespace

Json roadTextsJson(const Edge& e) { return textsJson(e.roadTexts); }

Json zigzagsJson(const Edge& e) { return numberList(e.zigzagRuns); }

Json drivewaysJson(const Edge& e, int side) {
  const std::vector<double> d = drivewaysOf(e, side);
  return d.empty() ? Json() : numberList(d);
}

const std::vector<std::string>& roadTextChoices() {
  static const std::vector<std::string> list = {"BUS", "SCHULE", "STOP", "TAXI", "30", "P", "FEUERWEHR"};
  return list;
}

bool alongChange(const Edge& e, const std::string& op, const std::string& kind, int index, double s, int side, Json& v, Json& was) {
  v = Json::makeObject();
  was = Json::makeObject();
  if (kind == "text") {
    std::vector<std::tuple<std::string, double, int>> list = e.roadTexts;
    if (op == "add") {
      if (e.lanesF + e.lanesB == 0) return false;
      // (on the right of a → b – where who drives a → b is – read going a → b)
      list.emplace_back(roadTextChoices()[0], alongStation(e, s, 2), side < 0 ? 1 : -1);
    } else {
      if (index < 0 || static_cast<size_t>(index) >= list.size()) return false;
      if (op == "del") list.erase(list.begin() + index);
      else if (op == "move") {
        const double to = alongStation(e, s, 2);
        if (std::abs(to - std::get<1>(list[static_cast<size_t>(index)])) < 0.005) return false;
        std::get<1>(list[static_cast<size_t>(index)]) = to;
      } else return false;
    }
    sortTexts(list);
    v.set("rt", textsJson(list));
    was.set("rt", textsJson(e.roadTexts));
    return true;
  }
  if (kind == "zigzag") {
    std::vector<double> list = e.zigzagRuns;
    if (op == "add") {
      if (e.lanesF + e.lanesB == 0) return false;
      // (a bus stop's: 15 m before it and after it, the stop between – 30 m in all, on the side tapped)
      const auto [a, b] = stretchAt(e, s, 30);
      list.insert(list.end(), {a, b, static_cast<double>(side > 0 ? 1 : side < 0 ? 2 : 3)});
    } else {
      const size_t i = static_cast<size_t>(std::max(0, index)) * 3;
      if (index < 0 || i + 3 > list.size()) return false;
      if (op == "del") list.erase(list.begin() + static_cast<long>(i), list.begin() + static_cast<long>(i + 3));
      else {
        const double len = op == "size" ? s : list[i + 1] - list[i];
        const double mid = op == "move" ? s : (list[i] + list[i + 1]) / 2;
        if (op != "move" && op != "size") return false;
        const auto [a, b] = stretchAt(e, mid, len);
        if (std::abs(a - list[i]) < 0.005 && std::abs(b - list[i + 1]) < 0.005) return false;
        list[i] = a;
        list[i + 1] = b;
      }
    }
    sortRows(list, 3);
    v.set("zs", numberList(list));
    was.set("zs", zigzagsJson(e));
    return true;
  }
  if (kind == "driveway") {
    int sd = side;
    size_t i = 0;
    if (op != "add") {
      // (the left side's driveways are counted first, then the right side's)
      const size_t left = drivewaysOf(e, 1).size() / 2;
      if (index < 0) return false;
      sd = static_cast<size_t>(index) < left ? 1 : -1;
      i = (static_cast<size_t>(index) < left ? static_cast<size_t>(index) : static_cast<size_t>(index) - left) * 2;
    }
    if (sd == 0) return false;
    std::vector<double> list = drivewaysOf(e, sd);
    const double kh = sd > 0 ? e.kerbL : e.kerbR;
    const double sw = sd > 0 ? e.swL : e.swR;
    if (op == "add") {
      // (a kerb to lower and a pavement behind it; a car's width and a bit)
      if (!(kh > KERB_HEIGHTS[KERB_LOWERED] + 0.005) || !(sw > 0.3)) return false;
      const auto [a, b] = stretchAt(e, s, 4);
      // (not over another one)
      for (size_t k = 0; k + 1 < list.size(); k += 2)
        if (a < list[k + 1] + DRIVEWAY_RAMP && b > list[k] - DRIVEWAY_RAMP) return false;
      list.insert(list.end(), {a, b});
    } else {
      if (i + 2 > list.size()) return false;
      if (op == "del") list.erase(list.begin() + static_cast<long>(i), list.begin() + static_cast<long>(i + 2));
      else {
        if (op != "move" && op != "size") return false;
        const double len = op == "size" ? std::max(2.0, std::min(s, 15.0)) : list[i + 1] - list[i];
        const double mid = op == "move" ? s : (list[i] + list[i + 1]) / 2;
        const auto [a, b] = stretchAt(e, mid, len);
        if (std::abs(a - list[i]) < 0.005 && std::abs(b - list[i + 1]) < 0.005) return false;
        list[i] = a;
        list[i + 1] = b;
      }
    }
    sortRows(list, 2);
    // (none left: the member goes)
    v.set(sideKey(sd), list.empty() ? Json() : numberList(list));
    was.set(sideKey(sd), drivewaysJson(e, sd));
    return true;
  }
  return false;
}

bool roadTextChange(const Edge& e, int index, const std::string& text, int dir, Json& v, Json& was) {
  if (index < 0 || static_cast<size_t>(index) >= e.roadTexts.size()) return false;
  // (painted in capitals, a few letters: what fits across a lane – the mesher has block letters for A–Z and 0–9 only)
  std::string words;
  for (const char c : text) {
    const char u = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    const bool drawn = (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == ' ';
    if (drawn && words.size() < 12) words += u;
  }
  while (!words.empty() && words.back() == ' ') words.pop_back();
  while (!words.empty() && words.front() == ' ') words.erase(words.begin());
  if (words.empty()) return false;
  std::vector<std::tuple<std::string, double, int>> list = e.roadTexts;
  auto& row = list[static_cast<size_t>(index)];
  const int d = dir < 0 ? -1 : 1;
  if (std::get<0>(row) == words && (std::get<2>(row) < 0 ? -1 : 1) == d) return false;
  std::get<0>(row) = words;
  std::get<2>(row) = d;
  v = Json::makeObject();
  was = Json::makeObject();
  v.set("rt", textsJson(list));
  was.set("rt", textsJson(e.roadTexts));
  return true;
}

}  // namespace fs::ed
