// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The tracks' picture as the patches have them (docs/EDITOR.md 4.9 `rail`; N3 – 2.4, lane t).
 *
 * The map's tiles carry the rails as part of their baked "struct" mesh (tools/mapgen/objects.ts
 * addBarriersAndRails: two rails 7 cm wide and 12.5 cm high, 1.435 m apart, on the ground or sunk into the road),
 * and the ballast as a colour of the ground's cover.  A piece a patch made, or moved, is drawn here the same way –
 * with a bed of ballast where it does not run in a road, and where it runs on a bridge of its own the bridge: a
 * slab under it, parapets, piers down to the ground every 20 m – as an overlay of each tile it crosses ("rails",
 * the tiles' material of structures).  A piece of the map's that is gone or moved is taken out of the tiles' own
 * mesh (TileManager::maskAlso: the triangles of its two rails; those of a piece that stays where both lie are kept).
 * The overhead wire, its masts and the signals are TransitScene's (render/transit.h), which follows the tracks by
 * itself.
 */
#pragma once

#include <array>
#include <functional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "patch/transit.h"

namespace fs {
class TileManager;
}

namespace fs::ed {

class RailPicture {
 public:
  /** `heightAt`: the terrain (NaN: not loaded); `onRoad`: does (x, z) at height y lie on a road's carriageway? */
  RailPicture(TileManager& tiles, std::function<double(double x, double z)> heightAt, std::function<bool(double x, double z, double y)> onRoad);
  ~RailPicture();
  RailPicture(const RailPicture&) = delete;
  RailPicture& operator=(const RailPicture&) = delete;

  /** The picture follows the files: what is drawn anew in each tile, what of the tiles' own is taken out. */
  void set(const patch::TransitResult& r);
  /** A tile came (or was made anew): its part of the picture. */
  void tileCame(const std::string& key);

  /** (tests) the tiles drawn into, and the triangles of one */
  std::vector<std::string> tilesDrawn() const;
  size_t triangles(const std::string& key) const;
  /** (tests) is a place of a rail of the tiles' own taken out? */
  bool masked(double x, double y, double z) const;
  /** (tests, 2.5.0 lane z) how many sleepers the picture has */
  int sleepers() const { return sleepers_; }

 private:
  struct Part {
    std::vector<double> pos;
    std::vector<uint32_t> idx;
    std::vector<double> col;
  };
  struct Seg {
    double ax, ay, az, bx, by, bz;
  };
  TileManager& tiles_;
  std::function<double(double, double)> heightAt_;
  std::function<bool(double, double, double)> onRoad_;
  std::unordered_map<std::string, Part> parts_;
  /** the tiles that showed something of this before (an overlay, a mask) */
  std::set<std::string> drawnBefore_, maskedBefore_;
  /** the rails of the tiles' own that go, and those that stay beside them – by 10 m cells */
  std::vector<Seg> gone_, kept_;
  std::unordered_map<int64_t, std::vector<int>> goneCells_, keptCells_;
  std::set<std::string> maskTiles_;
  int sleepers_ = 0;

  void quad(const std::array<double, 3>& a, const std::array<double, 3>& b, const std::array<double, 3>& c, const std::array<double, 3>& d, const std::array<double, 3>& face, const std::array<int, 3>& rgb);
  void box(double x, double z, double y0, double y1, double hw, double hl, double tx, double tz, const std::array<int, 3>& rgb);
  void piece(const RailJson& r, const std::vector<patch::RailDeck>& decks);
  void put(const std::string& key);
  bool inBand(const std::vector<Seg>& segs, const std::unordered_map<int64_t, std::vector<int>>& cells, double x, double y, double z) const;
};

}  // namespace fs::ed
