// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Test-only dangling-pointer poison harness (`goneUnusable`, `goneAddress`, `goneAway`)
 * verifying that simulation actors release removed `Edge*`/`Node*`/`Lane*`/`Connector*`
 * pointers during `World::remove()`, `World::replaceBegin()`, and `LaneGraph::removeEdge/Node()`.
 *
 * Pipeline role & callers (2 source files + 7 tests):
 * - Linked into `world/world.cpp` (`letGoOf`) and `world/lanes.cpp` (`LaneGraph::letGo`),
 *   enabled by regression tests such as `tests/road_actors_test.cpp`.
 * - When `goneUnusable == true`, evicted objects are intentionally leaked into a static
 *   quarantine vector with all internal pointers overwritten to unmapped sentinel `0xdead0000`
 *   and sub-vectors cleared so any stale dereference fails immediately and deterministically.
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
