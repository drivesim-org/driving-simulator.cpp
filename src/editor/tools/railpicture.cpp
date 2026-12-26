// SPDX-License-Identifier: AGPL-3.0-only
// The tracks' picture as the patches have them (N3 – 2.4, lane t).  The rails as tools/mapgen/objects.ts
// addBarriersAndRails draws them (strip(side, 0.035, 0, 0.125, [92, 86, 82]) at ±0.7175 m, a point every 4 m).
#include "editor/tools/railpicture.h"

#include <algorithm>
#include <cmath>

#include "render/tiles.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"

namespace fs::ed {

namespace {

constexpr std::array<int, 3> RAIL{92, 86, 82};
constexpr std::array<int, 3> BALLAST{118, 110, 98};
constexpr std::array<int, 3> CONCRETE{152, 150, 144};
// (2.5.0, lane z: the sleepers – concrete, 2.6 m long, 26 cm wide, every 65 cm, their tops at the rails' foot; the bed
//  of ballast and a bridge's slab up to just under their tops)
constexpr std::array<int, 3> SLEEPER{128, 124, 116};
constexpr double SLEEPER_EVERY = 0.65;
constexpr double BED = -0.19;
constexpr double GAUGE_HALF = 0.7175;
constexpr double CELL = 10;

int64_t cellKey(int64_t cx, int64_t cz) { return (cx + (1 << 24)) * (int64_t{1} << 26) + (cz + (1 << 24)); }

std::string keyAt(double x, double z) { return tileKey(gridIndex(x, TILE), gridIndex(z, TILE)); }

/** a point every `step` metres along a piece (x, y, z, …), the ends kept */
std::vector<double> densify(const std::vector<double>& p, double step) {
  std::vector<double> out;
  const size_t n = p.size() / 3;
  if (n == 0) return out;
  out.insert(out.end(), {p[0], p[1], p[2]});
  for (size_t i = 1; i < n; i++) {
    const double l = std::hypot(p[i * 3] - p[i * 3 - 3], p[i * 3 + 2] - p[i * 3 - 1]);
    const int k = std::max(1, static_cast<int>(std::ceil(l / step)));
    for (int j = 1; j <= k; j++) {
      const double t = static_cast<double>(j) / k;
      out.insert(out.end(), {p[i * 3 - 3] + (p[i * 3] - p[i * 3 - 3]) * t, p[i * 3 - 2] + (p[i * 3 + 1] - p[i * 3 - 2]) * t, p[i * 3 - 1] + (p[i * 3 + 2] - p[i * 3 - 1]) * t});
    }
  }
  return out;
}

}  // namespace

RailPicture::RailPicture(TileManager& tiles, std::function<double(double, double)> heightAt, std::function<bool(double, double, double)> onRoad)
    : tiles_(tiles), heightAt_(std::move(heightAt)), onRoad_(std::move(onRoad)) {}

RailPicture::~RailPicture() {
  // (the tiles no longer ask a picture that is gone)
  tiles_.maskAlso = nullptr;
}

void RailPicture::quad(const std::array<double, 3>& a, const std::array<double, 3>& b, const std::array<double, 3>& c, const std::array<double, 3>& d, const std::array<double, 3>& face,
                       const std::array<int, 3>& rgb) {
  const double mx = (a[0] + c[0]) / 2, mz = (a[2] + c[2]) / 2;
  Part& part = parts_[keyAt(mx, mz)];
  const uint32_t base = static_cast<uint32_t>(part.pos.size() / 3);
  for (const auto* v : {&a, &b, &c, &d}) {
    part.pos.insert(part.pos.end(), {(*v)[0], (*v)[1], (*v)[2]});
    part.col.insert(part.col.end(), {static_cast<double>(rgb[0]), static_cast<double>(rgb[1]), static_cast<double>(rgb[2])});
  }
  // (wound so that its front faces `face`)
  const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2], vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
  const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
  if (nx * face[0] + ny * face[1] + nz * face[2] >= 0) part.idx.insert(part.idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
  else part.idx.insert(part.idx.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
}

void RailPicture::box(double x, double z, double y0, double y1, double hw, double hl, double tx, double tz, const std::array<int, 3>& rgb) {
  // (along tx, tz half `hl`, across half `hw`)
  const double nx = tz, nz = -tx;
  const auto at = [&](double a, double c, double y) { return std::array<double, 3>{x + tx * a + nx * c, y, z + tz * a + nz * c}; };
  const std::array<double, 3> up{0, 1, 0}, fwd{tx, 0, tz}, back{-tx, 0, -tz}, left{nx, 0, nz}, right{-nx, 0, -nz};
  quad(at(-hl, -hw, y1), at(hl, -hw, y1), at(hl, hw, y1), at(-hl, hw, y1), up, rgb);
  quad(at(hl, -hw, y0), at(hl, hw, y0), at(hl, hw, y1), at(hl, -hw, y1), fwd, rgb);
  quad(at(-hl, -hw, y0), at(-hl, hw, y0), at(-hl, hw, y1), at(-hl, -hw, y1), back, rgb);
  quad(at(-hl, hw, y0), at(hl, hw, y0), at(hl, hw, y1), at(-hl, hw, y1), left, rgb);
  quad(at(-hl, -hw, y0), at(hl, -hw, y0), at(hl, -hw, y1), at(-hl, -hw, y1), right, rgb);
}

void RailPicture::piece(const RailJson& r, const std::vector<patch::RailDeck>& decks) {
  const std::vector<double> p = densify(r.p, 4);
  const size_t n = p.size() / 3;
  if (n < 2) return;
  std::vector<double> cum(n, 0), tx(n), tz(n);
  for (size_t i = 1; i < n; i++) cum[i] = cum[i - 1] + std::hypot(p[i * 3] - p[i * 3 - 3], p[i * 3 + 2] - p[i * 3 - 1]);
  for (size_t i = 0; i < n; i++) {
    const size_t a = i > 0 ? i - 1 : 0, b = std::min(n - 1, i + 1);
    double dx = p[b * 3] - p[a * 3], dz = p[b * 3 + 2] - p[a * 3 + 2];
    const double l = std::hypot(dx, dz);
    tx[i] = l > 0 ? dx / l : 1;
    tz[i] = l > 0 ? dz / l : 0;
  }
  const auto onDeck = [&](double s) {
    for (const patch::RailDeck& d : decks)
      if (s >= d.s0 && s <= d.s1) return true;
    return false;
  };
  // (left of the way it runs: x east, z south – (tz, −tx))
  const auto side = [&](size_t i, double off, double dy) { return std::array<double, 3>{p[i * 3] + tz[i] * off, p[i * 3 + 1] + dy, p[i * 3 + 2] - tx[i] * off}; };
  for (size_t i = 1; i < n; i++) {
    const std::array<double, 3> up{0, 1, 0};
    // the two rails: their outer and inner faces and their tops, from the foot (top − 0.125) up
    for (const double c : {-GAUGE_HALF, GAUGE_HALF}) {
      const double lo = c - 0.035, hi = c + 0.035;
      const std::array<double, 3> outL{tz[i], 0, -tx[i]}, outR{-tz[i], 0, tx[i]};
      quad(side(i - 1, hi, -0.125), side(i, hi, -0.125), side(i, hi, 0), side(i - 1, hi, 0), outL, RAIL);
      quad(side(i - 1, lo, -0.125), side(i, lo, -0.125), side(i, lo, 0), side(i - 1, lo, 0), outR, RAIL);
      quad(side(i - 1, lo, 0), side(i, lo, 0), side(i, hi, 0), side(i - 1, hi, 0), up, RAIL);
    }
    const double sm = (cum[i] + cum[i - 1]) / 2;
    const double mx = (p[i * 3] + p[i * 3 - 3]) / 2, mz = (p[i * 3 + 2] + p[i * 3 - 1]) / 2, my = (p[i * 3 + 1] + p[i * 3 - 2]) / 2;
    const bool deck = onDeck(sm);
    const bool bed = deck || !onRoad_ || !onRoad_(mx, mz, my - 0.125);
    // (2.5.0, lane z: the sleepers under the rails, on the bed and on a bridge – none where the rails lie in a road)
    if (bed)
      for (double s = std::ceil(cum[i - 1] / SLEEPER_EVERY) * SLEEPER_EVERY; s < cum[i]; s += SLEEPER_EVERY) {
        const double f = (s - cum[i - 1]) / std::max(1e-9, cum[i] - cum[i - 1]);
        const double sx = p[i * 3 - 3] + (p[i * 3] - p[i * 3 - 3]) * f, sz = p[i * 3 - 1] + (p[i * 3 + 2] - p[i * 3 - 1]) * f;
        const double sy = p[i * 3 - 2] + (p[i * 3 + 1] - p[i * 3 - 2]) * f;
        box(sx, sz, sy + BED - 0.02, sy - 0.125, 1.3, 0.13, tx[i], tz[i], SLEEPER);
        sleepers_++;
      }
    if (deck) {
      // the bridge: a slab under the rails, a parapet each side
      const std::array<double, 3> down{0, -1, 0};
      quad(side(i - 1, -2.2, BED), side(i, -2.2, BED), side(i, 2.2, BED), side(i - 1, 2.2, BED), up, CONCRETE);
      quad(side(i - 1, -2.2, -0.95), side(i, -2.2, -0.95), side(i, 2.2, -0.95), side(i - 1, 2.2, -0.95), down, CONCRETE);
      for (const double c : {-2.2, 2.2}) {
        const std::array<double, 3> out{tz[i] * (c > 0 ? 1 : -1), 0, -tx[i] * (c > 0 ? 1 : -1)};
        const std::array<double, 3> in{-out[0], 0, -out[2]};
        quad(side(i - 1, c, -0.95), side(i, c, -0.95), side(i, c, 0.9), side(i - 1, c, 0.9), out, CONCRETE);
        const double ci = c - (c > 0 ? 0.2 : -0.2);
        quad(side(i - 1, ci, BED), side(i, ci, BED), side(i, ci, 0.9), side(i - 1, ci, 0.9), in, CONCRETE);
        quad(side(i - 1, ci, 0.9), side(i, ci, 0.9), side(i, c, 0.9), side(i - 1, c, 0.9), up, CONCRETE);
      }
      // (a pier every 20 m, down to the ground)
      if (std::floor(cum[i] / 20) != std::floor(cum[i - 1] / 20)) {
        const double g = heightAt_ ? heightAt_(mx, mz) : my - 6;
        if (g == g && g < my - 1.2) box(mx, mz, g - 0.5, my - 0.95, 0.6, 0.6, tx[i], tz[i], CONCRETE);
      }
    } else if (bed) {
      // the bed of ballast where it does not run in a road
      quad(side(i - 1, -1.5, BED), side(i, -1.5, BED), side(i, 1.5, BED), side(i - 1, 1.5, BED), up, BALLAST);
      for (const double c : {-1.5, 1.5}) {
        const double e = c + (c > 0 ? 0.35 : -0.35);
        const std::array<double, 3> out{tz[i] * (c > 0 ? 1 : -1), 0.6, -tx[i] * (c > 0 ? 1 : -1)};
        quad(side(i - 1, c, BED), side(i, c, BED), side(i, e, BED - 0.35), side(i - 1, e, BED - 0.35), out, BALLAST);
      }
    }
  }
}

void RailPicture::set(const patch::TransitResult& r) {
  parts_.clear();
  sleepers_ = 0;
  if (r.rails)
    for (size_t k = 0; k < r.drawn.size(); k++) {
      const int i = r.drawn[k];
      if (i >= 0 && i < static_cast<int>(r.rails->size())) piece((*r.rails)[static_cast<size_t>(i)], k < r.decks.size() ? r.decks[k] : std::vector<patch::RailDeck>{});
    }
  // the rails of the tiles' own that go – and those beside them that stay (the pieces not drawn anew)
  gone_.clear();
  kept_.clear();
  goneCells_.clear();
  keptCells_.clear();
  const auto add = [](const std::vector<double>& p, std::vector<Seg>& segs, std::unordered_map<int64_t, std::vector<int>>& cells) {
    const size_t n = p.size() / 3;
    for (size_t i = 1; i < n; i++) {
      const Seg s{p[i * 3 - 3], p[i * 3 - 2], p[i * 3 - 1], p[i * 3], p[i * 3 + 1], p[i * 3 + 2]};
      const int id = static_cast<int>(segs.size());
      segs.push_back(s);
      const int64_t x0 = static_cast<int64_t>(std::floor((std::min(s.ax, s.bx) - 2) / CELL)), x1 = static_cast<int64_t>(std::floor((std::max(s.ax, s.bx) + 2) / CELL));
      const int64_t z0 = static_cast<int64_t>(std::floor((std::min(s.az, s.bz) - 2) / CELL)), z1 = static_cast<int64_t>(std::floor((std::max(s.az, s.bz) + 2) / CELL));
      for (int64_t cx = x0; cx <= x1; cx++)
        for (int64_t cz = z0; cz <= z1; cz++) cells[cellKey(cx, cz)].push_back(id);
    }
  };
  std::set<std::string> maskNow;
  for (const std::vector<double>& p : r.hidden) {
    add(p, gone_, goneCells_);
    for (size_t i = 0; i + 2 < p.size(); i += 3) maskNow.insert(keyAt(p[i], p[i + 2]));
  }
  if (r.rails && !gone_.empty()) {
    std::set<int> drawn(r.drawn.begin(), r.drawn.end());
    for (size_t i = 0; i < r.rails->size(); i++) {
      if (drawn.count(static_cast<int>(i))) continue;
      const std::vector<double>& p = (*r.rails)[i].p;
      bool near = false;
      for (size_t k = 0; k + 2 < p.size() && !near; k += 3) near = goneCells_.count(cellKey(static_cast<int64_t>(std::floor(p[k] / CELL)), static_cast<int64_t>(std::floor(p[k + 2] / CELL)))) > 0;
      if (near) add(p, kept_, keptCells_);
    }
  }
  tiles_.maskAlso = gone_.empty() ? nullptr : std::function<bool(const std::string&, double, double, double)>([this](const std::string& layer, double x, double y, double z) {
    return layer == "struct" && masked(x, y, z);
  });
  // into the loaded tiles: those that show something now, and those that showed something before
  std::set<std::string> all = drawnBefore_;
  for (const auto& [key, part] : parts_) all.insert(key);
  for (const std::string& key : all) put(key);
  drawnBefore_.clear();
  for (const auto& [key, part] : parts_) drawnBefore_.insert(key);
  std::set<std::string> remask = maskedBefore_;
  remask.insert(maskNow.begin(), maskNow.end());
  for (const std::string& key : remask)
    if (tiles_.tiles.count(key)) tiles_.remask(key, "struct");
  maskedBefore_ = maskNow;
  maskTiles_ = std::move(maskNow);
}

void RailPicture::put(const std::string& key) {
  if (!tiles_.tiles.count(key)) return;
  static const std::vector<double> none;
  static const std::vector<uint32_t> noIdx;
  const auto it = parts_.find(key);
  if (it == parts_.end()) tiles_.overlay(key, "rails", none, noIdx, none);
  else tiles_.overlay(key, "rails", it->second.pos, it->second.idx, it->second.col);
}

void RailPicture::tileCame(const std::string& key) {
  if (parts_.count(key)) put(key);
  if (maskTiles_.count(key)) tiles_.remask(key, "struct");
}

std::vector<std::string> RailPicture::tilesDrawn() const {
  std::vector<std::string> out;
  for (const auto& [key, part] : parts_) out.push_back(key);
  std::sort(out.begin(), out.end());
  return out;
}

size_t RailPicture::triangles(const std::string& key) const {
  const auto it = parts_.find(key);
  return it == parts_.end() ? 0 : it->second.idx.size() / 3;
}

bool RailPicture::inBand(const std::vector<Seg>& segs, const std::unordered_map<int64_t, std::vector<int>>& cells, double x, double y, double z) const {
  const auto it = cells.find(cellKey(static_cast<int64_t>(std::floor(x / CELL)), static_cast<int64_t>(std::floor(z / CELL))));
  if (it == cells.end()) return false;
  for (const int id : it->second) {
    const Seg& s = segs[static_cast<size_t>(id)];
    const double dx = s.bx - s.ax, dz = s.bz - s.az;
    const double l2 = dx * dx + dz * dz;
    if (l2 < 1e-9) continue;
    const double u = ((x - s.ax) * dx + (z - s.az) * dz) / l2;
    if (u < -0.05 || u > 1.05) continue;
    const double l = std::sqrt(l2);
    const double off = std::abs(((x - s.ax) * dz - (z - s.az) * dx) / l);
    // (a rail's triangles: their middles 0.68 … 0.75 m off the track's middle; heights from its foot to its top)
    if (off < 0.55 || off > 0.95) continue;
    const double top = s.ay + (s.by - s.ay) * std::clamp(u, 0.0, 1.0);
    if (y < top - 0.6 || y > top + 0.35) continue;
    return true;
  }
  return false;
}

bool RailPicture::masked(double x, double y, double z) const { return inBand(gone_, goneCells_, x, y, z) && !inBand(kept_, keptCells_, x, y, z); }

}  // namespace fs::ed
