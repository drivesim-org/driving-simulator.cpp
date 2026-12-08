// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The structural operations of a patch on the road network (docs/EDITOR.md 3.3, slice R2; lane A): a road
 * taken away (`del`), given another centre line (`geom`), cut in two at a place (`split`), two roads at a plain
 * joint made one (`join`), two junctions made one (`weld`), a junction moved (`set` of its x, z), a new road
 * (`add` of kind `edge`).
 *
 * The network comes in chunks (world/loader.h): a junction is in the chunk its place lies in, a road in the
 * chunk of each of its ends.  An operation is applied to each chunk by itself, when the chunk is read – so it
 * has to give every chunk the same records of what both of them hold.  Each operation therefore does here what
 * it can with the records the chunk has, and with what the operation carries itself (a junction's place in its
 * ref, a new road's whole record); what lands outside the chunk is left out at the end (`finish`), and what
 * would need records of another chunk is refused (unsupported) the same way in every chunk – by places alone:
 * a road cut at a place in a chunk that holds neither of its ends, two roads joined over a junction whose
 * neighbours lie in other chunks, junctions welded across a chunk's edge, a junction moved into another chunk.
 *
 * New roads and junctions get the numbers after the map's own (PatchSet::firstEdge, firstNode) in the order of
 * the operations that make them – the same in every chunk, and the files that name roads by their number stay
 * valid.  Where a junction's roads changed, its arms are put in their order round it again, where the roads end
 * and how round its corners are is worked out anew (computeAllCuts, as the map's build does), and who gives way
 * to whom (the map's build's rules without the signs OpenStreetMap maps: ts:`tools/mapgen/control.ts` step 2).
 */
#pragma once

#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "platform/json.h"
#include "world/types.h"

namespace fs::patch {

/** the key of the chunk of the network a place lies in ("42_50") */
std::string netChunkOf(double x, double z);
/** a road's centre line (x, y, z, …) from its record, and the record given one */
std::vector<double> netLine(const EdgeJson& e);
void netSetLine(EdgeJson& e, std::vector<double> p);
/** a short text that changes with the centre line (to the centimetre) – a `geom`'s `was` */
std::string netLineHash(const std::vector<double>& p);
/** the angle an arm leaves its junction at (8 m along the road – as ts:`tools/mapgen/roads.ts` armAngle) */
double netArmAngle(const EdgeJson& e, bool fromA);
/** the same road, the other way round (its ends, lanes, limits, sides, cuts, the stations of what is on it) */
void netReverse(EdgeJson& e);

class NetEdit {
 public:
  /**
   * `base`: the records of roads as the map's files have them, filled when a road is first changed here
   * (PatchSet::netBase; null: not kept); `firstEdge`: roads from that number on were made by patches.
   */
  NetEdit(WorldChunkJson& chunk, std::string key, std::unordered_map<int, EdgeJson>* base, int firstEdge);

  WorldChunkJson& chunk;
  const std::string key;

  EdgeJson* edge(int id);
  NodeJson* node(int id);
  /** where a road / junction is in the chunk's lists (-1: not there, or taken away) */
  long edgeIndex(int id) const;
  long nodeIndex(int id) const;
  bool edgeDead(size_t i) const { return deadEdges_.count(i) > 0; }
  bool nodeDead(size_t i) const { return deadNodes_.count(i) > 0; }

  // the operations: "" done, NOT_HERE nothing of it is in this chunk, else why it cannot be done
  static constexpr const char* NOT_HERE = "-";
  std::string del(int e);
  std::string geom(int e, std::vector<double> p);
  /** a junction to another place (y NaN: its height stays); the ends of its roads go with it */
  std::string move(int n, double oldX, double oldZ, double x, double y, double z);
  /** cut at `s` metres from its start: the road keeps the part up to there, `newEdge` is the rest, `newNode` the junction between */
  std::string split(int e, double s, int newNode, int newEdge);
  /** the two roads of a junction with two arms made one (the one of the lower number stays) */
  std::string join(int n);
  /** junction `d` made one with `k` (at kx, kz): the roads at `d` end at `k`, a road between the two goes */
  std::string weld(int d, int k, double kx, double kz);
  /** a new road; `a`, `b` its junctions – `newA`/`newB`: made with it, at its ends */
  std::string add(int id, EdgeJson rec, int a, int b, bool newA, bool newB);

  /** The junctions whose roads changed made whole again (order, cuts, corners, who gives way); what is not of this chunk out. */
  void finish();
  // --- 2.4 (lane e): a cut or the corners set by a later operation outlive the junction made whole again ---
  /** road `e`'s record was set (its members `v`) after a structural change: its `ca` / `cb` stay as set (and a junction's `fr`) */
  void keepSet(const std::string& kind, int id, const Json& v);
  // --- lane e: end ---

  /** what changed here: roads (also new ones, and those taken away), junctions; roads taken away */
  std::set<int> touchedEdges;
  std::set<int> touchedNodes;
  std::set<int> goneEdges;
  /** the records of the roads taken away, as the map's files had them (PatchSet::netGone) */
  std::unordered_map<int, EdgeJson> goneBase;

 private:
  std::unordered_map<int, size_t> edgeAt_, nodeAt_;
  std::set<size_t> deadEdges_, deadNodes_;
  /** junctions whose arms changed: their order, cuts and roles are made anew in `finish` */
  std::set<int> rearm_;
  // (2.4, lane e) cuts (edge id, at a) and corners set after the junction was to be made whole again
  std::map<std::pair<int, bool>, double> keptCuts_;
  std::map<int, std::vector<double>> keptCorners_;
  /** junctions whose roads came or went: who gives way there is worked out anew (not where only a line moved) */
  std::set<int> reroles_;
  /** junctions made here (only they may lie outside the chunk – and are left out then) */
  std::set<int> madeNodes_;
  std::unordered_map<int, EdgeJson>* base_;
  int firstEdge_;

  void remember(int id);
  void killEdge(int id);
  void killNode(int id);
  EdgeJson& newEdge(int id, EdgeJson rec);
  NodeJson& newNode(int id, double x, double y, double z);
  /** the ends of the roads of this chunk at junction `n` put at (x, y, z) */
  void endsTo(int n, double x, double y, double z, int newId = -1);
  void sortArms(int n);
  void cutsOf(int n);
  void rolesOf(int n);
};

}  // namespace fs::patch
