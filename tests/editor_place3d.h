// SPDX-License-Identifier: AGPL-3.0-only
/**
 * For the tests of placing in 3D (2.6, lane p): two models the game is told of without their bytes – what counts
 * for placing is their bounds –, and what the tests ask of the made-up map of editor_things.h.
 */
#pragma once

#include <cmath>
#include <string>

#include "editor/tools/asset.h"
#include "editor/tools/place3d.h"
#include "editor_things.h"
#include "world/assets.h"

namespace p3d {

using namespace fs;

/** a window: 1.2 m wide, 1.4 m high, 10 cm thick, its origin at the middle of its foot */
inline const char* const WINDOW = "a-00000000000000000000aaaa";
/** a crate: a metre each way, its origin at the middle of its foot */
inline const char* const CRATE = "a-00000000000000000000bbbb";

inline void models() {
  patch::AssetMeta w;
  w.id = WINDOW;
  w.kind = "model";
  w.name = "window";
  w.box = {-0.6, 0, -0.05, 0.6, 1.4, 0.05};
  patch::Assets::get().put(w, nullptr, false);
  patch::AssetMeta c;
  c.id = CRATE;
  c.kind = "model";
  c.name = "crate";
  c.box = {-0.5, 0, -0.5, 0.5, 1, 0.5};
  patch::Assets::get().put(c, nullptr, false);
}

/** the object the editor has selected, as its tile lists it now (a default one: none) */
inline TileObject selectedObject(ed::Editor& e) {
  if (!e.selected || e.selected->kind != "object") return TileObject();
  return ed::objectOf(*e.selected);
}

/** every object of the loaded tiles drawn with a model */
inline std::vector<TileObject> modelsIn(tmap::Place& p) {
  std::vector<TileObject> out;
  for (auto& entry : p.tiles->tiles)
    for (const TileObject& o : entry.second->header.objects)
      if (o.k == "model") out.push_back(o);
  return out;
}

inline bool near(double a, double b, double eps = 0.011) { return std::abs(a - b) <= eps; }

}  // namespace p3d
