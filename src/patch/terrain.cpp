// SPDX-License-Identifier: AGPL-3.0-only
/** The terrain's heights changed by a patch (see terrain.h; lane C, slice R5). */
#include "patch/terrain.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "spatial/grid.h"
#include "world/tilefmt.h"

namespace fs::patch {

namespace {

/** the most points of a rectangle (a whole tile of the real map has 101 × 101) */
constexpr int MAX_SIDE = 1025;

std::vector<uint8_t> codeOf(const HeightPatch& p) {
  const CodedSection c = encodeSection(SectionArray(std::vector<int16_t>(p.cm)), CODING_GRID, p.w);
  return c.bytes;
}

}  // namespace

bool isHeightOp(const Op& o) { return o.op == "raster" && o.k == "hgt"; }

Op heightOp(const HeightPatch& p) {
  Op o;
  o.op = "raster";
  o.k = "hgt";
  o.t.k = "tile";
  o.t.tile = p.tile;
  if (p.empty()) return o;
  o.v = Json::makeObject();
  o.v.set("i", Json(p.i));
  o.v.set("j", Json(p.j));
  o.v.set("w", Json(p.w));
  o.v.set("h", Json(p.h));
  o.v.set("d", Json(base64Encode(codeOf(p))));
  return o;
}

bool heightOf(const Op& o, HeightPatch& out, std::string* why) {
  const auto fail = [&](const char* reason) {
    if (why) *why = reason;
    return false;
  };
  if (!isHeightOp(o)) return fail("not a change of heights");
  if (o.t.tile.empty()) return fail("a change of heights without its tile");
  HeightPatch p;
  p.tile = o.t.tile;
  if (!o.v.isObject()) {
    // (a change of nothing)
    out = std::move(p);
    return true;
  }
  p.i = static_cast<int>(o.v.at("i").asNum());
  p.j = static_cast<int>(o.v.at("j").asNum());
  p.w = static_cast<int>(o.v.at("w").asNum());
  p.h = static_cast<int>(o.v.at("h").asNum());
  if (!(p.w > 0 && p.h > 0 && p.w <= MAX_SIDE && p.h <= MAX_SIDE && p.i >= 0 && p.j >= 0 && p.i < MAX_SIDE && p.j < MAX_SIDE)) return fail("a change of heights of no size");
  if (!o.v.at("d").isString()) return fail(o.v.at("in").isString() ? "its section is missing" : "a change of heights without its numbers");
  const std::vector<uint8_t> bytes = base64Decode(o.v.at("d").str);
  const size_t n = static_cast<size_t>(p.w) * static_cast<size_t>(p.h);
  if (bytes.size() != n * 2) return fail("a change of heights of the wrong length");
  SectionInfo info;
  info.n = n;
  info.t = SectionType::I16;
  info.c = CODING_GRID;
  info.s = p.w;
  SectionArray a = decodeSection(bytes.data(), info);
  if (a.i16.size() != n) return fail("a change of heights that cannot be read");
  p.cm = std::move(a.i16);
  out = std::move(p);
  return true;
}

HeightPatch heightPatchOf(const std::string& tile, int n, const std::vector<float>& metres) {
  HeightPatch p;
  p.tile = tile;
  if (n < 2 || metres.size() < static_cast<size_t>(n) * static_cast<size_t>(n)) return p;
  int i0 = n, j0 = n, i1 = -1, j1 = -1;
  const auto cm = [](float m) { return static_cast<int>(std::lround(std::clamp(static_cast<double>(m) * 100, -32767.0, 32767.0))); };
  for (int j = 0; j < n; j++)
    for (int i = 0; i < n; i++)
      if (cm(metres[static_cast<size_t>(j * n + i)]) != 0) {
        i0 = std::min(i0, i);
        i1 = std::max(i1, i);
        j0 = std::min(j0, j);
        j1 = std::max(j1, j);
      }
  if (i1 < 0) return p;
  p.i = i0;
  p.j = j0;
  p.w = i1 - i0 + 1;
  p.h = j1 - j0 + 1;
  p.cm.reserve(static_cast<size_t>(p.w) * static_cast<size_t>(p.h));
  for (int j = j0; j <= j1; j++)
    for (int i = i0; i <= i1; i++) p.cm.push_back(static_cast<int16_t>(cm(metres[static_cast<size_t>(j * n + i)])));
  return p;
}

void addHeights(const HeightPatch& p, int n, std::vector<float>& metres) {
  if (p.empty() || p.cm.size() < static_cast<size_t>(p.w) * static_cast<size_t>(p.h)) return;
  if (metres.size() < static_cast<size_t>(n) * static_cast<size_t>(n)) metres.resize(static_cast<size_t>(n) * static_cast<size_t>(n), 0.0f);
  for (int r = 0; r < p.h; r++) {
    const int j = p.j + r;
    if (j >= n) break;
    for (int c = 0; c < p.w; c++) {
      const int i = p.i + c;
      if (i >= n) break;
      metres[static_cast<size_t>(j * n + i)] += static_cast<float>(p.cm[static_cast<size_t>(r * p.w + c)] / 100.0);
    }
  }
}

void compactHeights(std::vector<Op>& ops) {
  // per tile: where its first operation is, and the sum (in whole centimetres, on a grid as large as needed)
  struct Sum {
    size_t at = 0;
    int n = 0;
    std::vector<int32_t> cm;
    Op first;
  };
  std::map<std::string, Sum> sums;
  std::vector<bool> drop(ops.size(), false);
  for (size_t k = 0; k < ops.size(); k++) {
    HeightPatch p;
    if (!isHeightOp(ops[k]) || !heightOf(ops[k], p)) continue;
    const bool seen = sums.count(p.tile) > 0;
    Sum& s = sums[p.tile];
    if (!seen) {
      s.at = k;
      s.first = ops[k];
    } else {
      drop[k] = true;
    }
    const int need = std::max(p.i + p.w, p.j + p.h);
    if (need > s.n) {
      std::vector<int32_t> grown(static_cast<size_t>(need) * static_cast<size_t>(need), 0);
      for (int j = 0; j < s.n; j++)
        for (int i = 0; i < s.n; i++) grown[static_cast<size_t>(j * need + i)] = s.cm[static_cast<size_t>(j * s.n + i)];
      s.cm = std::move(grown);
      s.n = need;
    }
    for (int r = 0; r < p.h; r++)
      for (int c = 0; c < p.w; c++) s.cm[static_cast<size_t>((p.j + r) * s.n + p.i + c)] += p.cm[static_cast<size_t>(r * p.w + c)];
  }
  std::vector<bool> gone = drop;
  for (auto& [tile, s] : sums) {
    std::vector<float> m(s.cm.size());
    for (size_t i = 0; i < s.cm.size(); i++) m[i] = static_cast<float>(std::clamp(s.cm[i], -32767, 32767) / 100.0);
    const HeightPatch p = heightPatchOf(tile, s.n, m);
    if (p.empty()) {
      gone[s.at] = true;
      continue;
    }
    Op o = heightOp(p);
    o.id = s.first.id;
    o.note = s.first.note;
    o.src = s.first.src;
    o.more = s.first.more;
    if (o.more.isObject()) o.more.object.erase("in");
    ops[s.at] = std::move(o);
  }
  std::vector<Op> out;
  out.reserve(ops.size());
  for (size_t k = 0; k < ops.size(); k++)
    if (!gone[k]) out.push_back(std::move(ops[k]));
  ops = std::move(out);
}

void heightsToSections(PatchDoc& doc) {
  int n = 0;
  for (Op& o : doc.ops) {
    if (!isHeightOp(o) || !o.v.isObject() || !o.v.at("d").isString()) continue;
    const std::string name = "hgt:" + o.t.tile + ":" + std::to_string(n++);
    doc.sections.emplace_back(name, base64Decode(o.v.at("d").str));
    o.v.object.erase("d");
    o.v.set("in", Json(name));
  }
}

void heightsFromSections(PatchDoc& doc) {
  for (Op& o : doc.ops) {
    if (!isHeightOp(o) || !o.v.isObject() || !o.v.at("in").isString()) continue;
    const std::string name = o.v.at("in").str;
    for (auto it = doc.sections.begin(); it != doc.sections.end(); ++it) {
      if (it->first != name) continue;
      o.v.set("d", Json(base64Encode(it->second)));
      o.v.object.erase("in");
      doc.sections.erase(it);
      break;
    }
  }
}

bool hasHeights(const PatchDoc& doc) {
  for (const Op& o : doc.ops)
    if (isHeightOp(o) && o.v.isObject() && (o.v.at("d").isString() || o.v.at("in").isString())) return true;
  return false;
}

double gridHeight(const std::vector<float>& g, int n, double cx, double cz, double size, double x, double z) {
  if (n < 2 || g.size() < static_cast<size_t>(n) * static_cast<size_t>(n)) return JS_NAN;
  const double step = size / (n - 1);
  const double fx = std::max(0.0, std::min(n - 1.0001, (x - (cx - size / 2)) / step));
  const double fz = std::max(0.0, std::min(n - 1.0001, (z - (cz - size / 2)) / step));
  const int i = static_cast<int>(std::floor(fx)), j = static_cast<int>(std::floor(fz));
  const double tx = fx - i, tz = fz - j;
  const size_t k = static_cast<size_t>(j * n + i);
  const double h00 = g[k], h10 = g[k + 1], h01 = g[k + static_cast<size_t>(n)], h11 = g[k + static_cast<size_t>(n) + 1];
  return tx + tz <= 1 ? h00 + (h10 - h00) * tx + (h01 - h00) * tz : h11 + (h01 - h11) * (1 - tx) + (h10 - h11) * (1 - tz);
}

}  // namespace fs::patch
