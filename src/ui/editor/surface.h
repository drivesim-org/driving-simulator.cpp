// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 5): the "Surface" rows of the inspector and the tool that puts a picture on what is tapped –
 * the screen of editor/tools/surface.h.
 *
 *  - **Inspector** of a road, a junction, an area, a thing drawn with an imported model: a box "Surface" with one row
 *    per part (carriageway, pavements, kerbs, verges, everything; the ground inside an area; a model's materials) –
 *    the picture that lies there or "Choose a picture" (the library opens: Mine, Poly Haven, or a pasted link; the
 *    picture taken there comes back here), and for a picture that lies there: how many metres one picture covers
 *    (− / +), its turn, away with it.
 *  - **The tool** (a card's "Put on a surface", or a picture that a pasted link brought): with something selected
 *    that has surfaces, a bar offers its parts; else "tap a road, a junction, an area or the ground" – a tap on a
 *    road gives its carriageway the picture, on a building its walls, on the bare ground a square of it (an area that
 *    can be reshaped like any area).
 */
#pragma once

#include <functional>
#include <string>

#include "editor/editor.h"
#include "editor/tools/surface.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

class AssetsUi;

struct SurfaceHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  std::function<void(const std::string& words)> say;
  /** the library, to choose a picture from */
  AssetsUi* assets = nullptr;
};

class SurfaceUi {
 public:
  explicit SurfaceUi(SurfaceHost host);

  /** the tool that takes the next tap: '' none | 'put' (the picture `asset` goes onto what is tapped) */
  std::string tool;
  std::string asset;
  /** the side of the square a tap on the bare ground makes (metres) */
  double square = 12;

  /** under the inspector of one thing: its surfaces */
  void extra(const dom::El& into, const Thing& thing);
  /** a picture is to be put somewhere: the tool armed (the bar offers the selection's parts) */
  void put(const std::string& asset);
  /** a tap while the tool is armed (true: taken) */
  bool tapped(double x, double y, double z);
  void toolBar(const dom::El& into);
  void cancel();
  /** a part's name on the screen ("Carriageway"; a model's material by its own name) */
  std::string partName(const std::string& part) const;

 private:
  SurfaceHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
  void done(bool ok, const std::string& part);
};

}  // namespace fs::ed
