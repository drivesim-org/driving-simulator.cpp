// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2, for tests: what the world and the lanes let go of (`World::remove`, `replaceBegin`,
 * `LaneGraph::removeEdge`, `removeNode`) is given back to the memory when the next piece goes.  Whoever still
 * points to it then reads what happens to be there – most of the time the old values, so that nothing is seen
 * of the fault.  With `goneUnusable` set, what is let go of is kept instead and made unusable: every pointer
 * in it points to `goneAddress`, where nothing can be read, its lists are empty – whoever still follows it
 * stops there, at once and every time (tests/road_actors_test.cpp).
 */
#pragma once

#include <cstdint>

namespace fs {

extern bool goneUnusable;

inline constexpr std::uintptr_t goneAddress = 0xdead0000;

template <class T>
inline void goneAway(T*& p) {
  p = reinterpret_cast<T*>(goneAddress);
}

}  // namespace fs
