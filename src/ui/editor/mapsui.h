// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (the world editor, G3 – docs/EDITOR.md 7.3 "Maps' segmenter / combiner", docs/MAPCUT.md): the overlap page –
 * "More" → "Maps: overlaps and plans".  The world map (the layer of every region, ui/worldlayer.h) with the regions as
 * boxes; tapped, a region is chosen and its real tile set read (its map.json) and drawn tile by tile in its colour.
 * Where two chosen regions hold the same tiles they are marked; who keeps them is chosen (the newer build, the larger
 * map, the first chosen), or tile by tile by hand, or by a line drawn over the map.  "Combine these maps" and "Split
 * along the line" hand out the **plan** (a file, `<id>.<op>.fsmapplan.json`) and say the command that carries it out
 * on the map's server (`maptool --plan …`) – the work itself is not for a phone.
 *
 * The model is editor/mapplan.h (tested headless); this is its screen.
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "core/task.h"
#include "editor/mapplan.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/plat.h"

namespace fs {
class WorldLayer;
}

namespace fs::ed {

struct MapsHost {
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the panel is to be drawn anew */
  std::function<void()> redraw;
  /** the layer of every region (null: not there – the page asks again when it is drawn) */
  std::function<std::shared_ptr<WorldLayer>()> world;
  /** a region's map.json, read (none: it cannot be) */
  std::function<Task<std::optional<MapIndexJson>>(const PlanRegion& region)> index;
  /** the language (for the countries' names on the map) */
  std::function<std::string()> lang;
  /** a file handed to the player (null: plat::saveFile) */
  std::function<bool(const std::string& name, const Bytes& bytes)> save;
};

class MapsUi {
 public:
  explicit MapsUi(MapsHost host);
  ~MapsUi();
  MapsUi(const MapsUi&) = delete;
  MapsUi& operator=(const MapsUi&) = delete;

  MapPlanner planner;
  /** what the page says under the map (the plan saved, a choice refused) */
  std::string message;

  void panel(const dom::El& into);
  /** a tap on the map at (px, py) of the picture (CSS pixels): by the planner's tool */
  void tapAt(double px, double py);
  /** the plans handed out (the file and its bytes): what "Combine these maps" and "Split along the line" do */
  bool combine();
  bool split();
  /** the view the map is drawn in (width, height in CSS pixels) */
  struct View {
    double cx = 0, cz = 0, scale = 1, width = 0, height = 0;
  };
  View view(double width, double height) const;
  /** the map's size on the page (CSS pixels) */
  double pictureWidth() const { return width_; }
  double pictureHeight() const { return height_; }

 private:
  const MapsHost host;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  double width_ = 360, height_ = 300;
  /** the regions were taken from the layer */
  bool have_ = false;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  void ensureRegions();
  void readChosen();
  void draw(const dom::El& canvas);
  bool hand(const patch::MapPlan& plan);
};

}  // namespace fs::ed
