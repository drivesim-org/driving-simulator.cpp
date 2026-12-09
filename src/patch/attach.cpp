// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/attach.h"

#include <cmath>

#include "patch/assets.h"
#include "platform/plat.h"
#include "world/mappart.h"

namespace fs::patch {

Task<void> attach(std::shared_ptr<MapLoader> map, std::shared_ptr<PatchSet> set) {
  set->generated = map->world.json.meta.generated;
  // (lane A, R2: the roads and junctions patches make are numbered after the map's own)
  // (0: a map whose index does not say – nothing is made then, rather than numbers that may be taken; a map made from
  //  nothing – 2.5, lane nm – has none of its own: the first is 0)
  set->firstEdge = map->mapEdges > 0 || map->emptyBase ? map->mapEdges : -1;
  set->firstNode = map->mapNodes > 0 || map->emptyBase ? map->mapNodes : -1;
  // (the player's own, put in before: they apply after the map's)
  std::vector<Loaded> own = std::move(set->patches);
  set->patches.clear();
  const std::vector<MapPatchJson> listed = map->listedPatches();
  for (const MapPatchJson& entry : listed) {
    if (!entry.on || entry.file.empty()) continue;
    std::optional<Bytes> bytes = co_await map->file(entry.file);
    if (!bytes) {
      plat::warn("[patch] " + entry.file + " is listed in the map's index and is not there");
      continue;
    }
    auto doc = std::make_shared<PatchDoc>();
    std::string why;
    if (!readPatch(*bytes, *doc, &why)) {
      plat::warn("[patch] " + entry.file + ": " + why);
      continue;
    }
    // (B4: its assets' bytes are known to the game from now on – the patch keeps its list)
    takeAssets(*doc, false, &why);
    set->add(std::move(doc));
  }
  // (B4: the imported assets a part of the map carries beside its tiles – fs_bake puts them there – known to the game)
  if (map->part && map->part->manifest.at("assets").isArray())
    for (const Json& j : map->part->manifest.at("assets").array) {
      AssetMeta m;
      const std::string in = j.at("in").asStr();
      if (!assetFrom(j, m) || in.rfind("part:", 0) != 0) continue;
      std::optional<Bytes> b = map->part->stored(in.substr(5));
      if (!b || !Assets::get().put(m, std::make_shared<const Bytes>(std::move(*b)))) plat::warn("[patch] the part's asset " + m.id + " is missing or not what it says");
    }
  for (Loaded& l : own)
    if (l.mine) set->add(l.doc, true);
  set->resetReport();
  set->version++;
  map->patchChunk = [set](const std::string& key, WorldChunkJson& chunk) { set->applyNet(chunk, key); };
  watchLateTapers(map, set);
}

namespace {

Task<void> putLateTapers(std::weak_ptr<MapLoader> wm, std::weak_ptr<PatchSet> ws) {
  co_await plat::sleep(0);
  const std::shared_ptr<MapLoader> map = wm.lock();
  const std::shared_ptr<PatchSet> set = ws.lock();
  if (!map || !set) co_return;
  WorldChunkJson put;
  for (auto it = set->taperLate.begin(); it != set->taperLate.end();) {
    const Edge* e = map->world.edges[it->first];
    // (not in the world (yet): its own chunk brings it with the taper – TaperSeen)
    if (!e) {
      it = set->taperLate.erase(it);
      continue;
    }
    const EdgeJson& r = it->second;
    if (std::fabs(e->cutA - r.ca) > 0.005 || std::fabs(e->cutB - r.cb) > 0.005) put.edges.emplace_back(it->first, r);
    it = set->taperLate.erase(it);
  }
  if (!put.edges.empty()) map->edit(put);
}

}  // namespace

void watchLateTapers(const std::shared_ptr<MapLoader>& map, const std::shared_ptr<PatchSet>& set) {
  if (set->tapersWatched) return;
  set->tapersWatched = true;
  std::weak_ptr<MapLoader> wm = map;
  std::weak_ptr<PatchSet> ws = set;
  map->listen(MapListener{[wm, ws](const WorldChange& c) {
                            const std::shared_ptr<PatchSet> set = ws.lock();
                            if (!set || set->taperLate.empty()) return;
                            bool any = false;
                            for (const Node* n : c.nodes)
                              for (const Arm* a : n->arms) any = any || set->taperLate.count(a->edge->id);
                            if (any) putLateTapers(wm, ws).detach();
                          },
                          {}});
}

}  // namespace fs::patch
