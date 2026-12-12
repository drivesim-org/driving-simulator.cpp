// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/netfile.ts @ v1.7.7
/**
 * Region-wide compact binary road-network file (`net.bin.gz`: `NetData`, `packNet`,
 * `unpackNet`, `routeGraphOfNet`, `netPolyline`).
 *
 * Pipeline role & callers (13 source files + 9 tests):
 * - Built offline (`tools/build-graph.ts` / `editor/bake.cpp` / `patch/mapcut.cpp`), loaded
 *   lazily by `MapLoader::net()` (and patched via `world/netdiff.h` in `world/mappart.cpp`),
 *   indexed spatially by `world/netindex.h`, and rendered by `ui/mapoverview.h` / `ui/pathdraw.cpp`.
 * - Enables global A* routing and overview map rendering across an entire region while only
 *   the nearby 4 km detailed `WorldChunkJson` chunks are loaded into `World`.
 *
 * Binary wire layout (stored inside an `FSB1` section container, `world/tilefmt.h`):
 * - JSON header: `{ "v": 1, "kind": "net", "nodes": N, "edges": E, "sections": { ... } }`.
 * - 14 typed-array sections (omitted when empty, e.g., blank `NewMapSpec` maps):
 *   - Nodes: `nodeX` (f32), `nodeZ` (f32)
 *   - Edges: `edgeA` (u32), `edgeB` (u32), `edgeLen` (f32), `edgeCls` (u8)
 *   - Ways (`2*E`): `wayKind` (u8, `RG` bits), `waySpeed` (u8, km/h; `0` = undrivable)
 *   - Turns (CSR): `first` (u32 `[2E+1]`), `to` (u32), `turn` (u8), `across` (u16, decimetres = m * 10)
 *   - Polylines (CSR): `polyFirst` (u32 `[E+1]`), `poly` (i16 delta pairs in `POLY_UNIT = 0.25 m` steps)
 */
#pragma once

#include <cstdint>
#include <vector>

#include "world/routegraph.h"

namespace fs {

struct NetData {
  /** junctions: where they are */
  std::vector<float> nodeX;
  std::vector<float> nodeZ;
  /** roads: the junctions at their ends, their length (m) and class */
  std::vector<uint32_t> edgeA;
  std::vector<uint32_t> edgeB;
  std::vector<float> edgeLen;
  std::vector<uint8_t> edgeCls;
  /** ways (road * 2 + direction, see routegraph.h): RG bits, and the speed allowed in km/h (0: not to be driven this way) */
  std::vector<uint8_t> wayKind;
  std::vector<uint8_t> waySpeed;
  /** the turns at the end of each way: first[w] … first[w + 1] - 1 index `to`, `turn` (TURN) and `across` (dm through the junction) */
  std::vector<uint32_t> first;
  std::vector<uint32_t> to;
  std::vector<uint8_t> turn;
  std::vector<uint16_t> across;
  /**
   * the course of each road between its ends: polyFirst[e] … polyFirst[e + 1] - 1
   * index pairs in `poly` – steps (east, south) in quarter metres from the
   * point before, starting at junction a
   */
  std::vector<uint32_t> polyFirst;
  std::vector<int16_t> poly;
};

/** quarter metres: the unit of the steps in NetData.poly */
constexpr double POLY_UNIT = 0.25;

std::vector<uint8_t> packNet(const NetData& d);

/** (throws std::runtime_error if the bytes are not a road-network file) */
NetData unpackNet(std::vector<uint8_t> buf);

/** The network as the route planner searches it. */
RouteGraph routeGraphOfNet(const NetData& d);

/** The course of road `e`: x, z, x, z, … from junction a to junction b. */
std::vector<double> netPolyline(const NetData& d, int e);

}  // namespace fs
