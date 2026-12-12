// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/mapfiles.ts @ v1.7.7
/**
 * Local filesystem implementation of `MapFiles` (`diskFiles`, native builds only) for offline
 * tools (`tools/dev/fs_bake.cpp`, `maptool.cpp`, `world_dump.cpp`, `world_jsonbench.cpp`)
 * and unit/integration tests.
 *
 * Asynchronous delivery invariant: resolves every `bytes()` call via `plat::soon()` on the
 * next host event-loop turn (matching browser Promise microtask timing) so callers that set
 * up listeners or state right after calling `bytes()` observe identical ordering on native and web.
 */
#pragma once

#include <memory>
#include <string>

#include "world/loader.h"

namespace fs {

#ifndef __EMSCRIPTEN__
/**
 * The folder `dir` as the files of a map: a file is read when it is asked for (and gunzipped
 * if it is gzipped); the answer comes with the next turn of the host's loop (plat::soon), as
 * the original's comes with the next turn of the promises – whoever asked goes on first.
 */
std::shared_ptr<MapFiles> diskFiles(std::string dir);
#endif

}  // namespace fs
