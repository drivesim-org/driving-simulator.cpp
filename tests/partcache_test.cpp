// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tests/world/partcache.test.ts, tests/world/patchpart.test.ts (the index and the versions) @ v1.7.7
/**
 * 2.4 (lane p): the developer mode's map parts (settings: devMap) – the parts of map-assets in
 * memory (world/partcache.h): the index says what exists, a part is fetched on demand, a tile comes
 * out of it, the parts that no longer fit the budget are dropped; the versions of a tile as the
 * list shows them.  And the HUD's side (ui/hud_devmap.cpp): the settings that switch it on, the
 * corner label on a tile with several versions, its list, the question when to load one, the bar
 * of a download.
 *
 *   tools/t.sh partcache_test
 */
#include <algorithm>
#include <cassert>
#include <map>
#include <set>
#include <tuple>
#include <cstdio>
#include <string>
#include <vector>

#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "ui/hud.h"
#include "world/mappart.h"
#include "world/partcache.h"
#include "world/world.h"

using namespace fs;

namespace {

template <class T>
T run(Task<T> t) {
  plat::native::drain();
  assert(t.done());
  return t.get();
}

Bytes txt(const std::string& s) { return Bytes(s.begin(), s.end()); }
std::string str(const Bytes& b) { return std::string(b.begin(), b.end()); }

/** a part holding tiles, gzipped, with a manifest naming them */
Bytes partBytes(const std::string& type, const std::vector<std::pair<std::string, std::string>>& tiles) {
  Json m = Json::makeObject();
  m.set("type", type);
  Json t = Json::makeObject();
  for (const auto& [k, body] : tiles) t.set(k, "gzip");
  m.set("tiles", t);
  std::vector<TarFile> files = {TarFile{"manifest.json", txt(m.stringify())}};
  for (const auto& [k, body] : tiles) files.push_back(TarFile{k, gzipBytes(txt(body))});
  return writeTar(files);
}

std::string index(int latest, const std::vector<std::tuple<int, std::string, std::vector<std::string>>>& files) {
  Json j = Json::makeObject();
  j.set("latest", latest);
  Json list = Json::makeArray();
  for (const auto& [n, type, tiles] : files) {
    Json f = Json::makeObject();
    f.set("n", n);
    f.set("file", std::to_string(n) + ".tar");
    f.set("type", type);
    Json ts = Json::makeArray();
    for (const std::string& k : tiles) ts.push(k);
    f.set("tiles", ts);
    list.push(f);
  }
  j.set("files", list);
  return j.stringify();
}

struct Source {
  std::map<std::string, Bytes> files;
  std::vector<std::string> asked;
  PartSource fn() {
    return [this](std::string file) -> Task<std::optional<Bytes>> {
      asked.push_back(file);
      auto it = files.find(file);
      if (it == files.end()) co_return std::nullopt;
      co_return it->second;
    };
  }
};

PartCacheOptions opts(double budgetMb) {
  PartCacheOptions o;
  o.budgetMb = budgetMb;
  return o;
}

dom::El buttonWith(const dom::El& root, const std::string& label) {
  for (const dom::El& b : root.querySelectorAll("button"))
    if (dom::native::text(b).find(label) != std::string::npos) return b;
  return {};
}

}  // namespace

int main() {
  std::printf("  the index: which files exist, which is latest, and which tiles each holds\n");
  {
    Json j;
    assert(Json::parse(R"({"latest":3,"files":[{"n":1,"file":"1.tar","type":"base","codec":"gzip","tiles":["a_1"]},{"n":2,"file":"2.tar","type":"modified","codec":"gzip","tiles":["a_1","b_2"]},{"n":3,"file":"3.tar","type":"unstable","codec":"lzma2","tiles":["b_2"]}]})", j));
    const std::optional<PartIndex> idx = parseIndex(j);
    assert(idx && idx->latest == 3 && idx->files.size() == 3 && idx->files[2].type == "unstable");
    assert(versionedTiles(*idx) == (std::set<std::string>{"a_1", "b_2"}));
    // the version list of a tile, in order, the loaded one marked
    const std::vector<TileVersion> list = versionsOfTile(*idx, "a_1", 2);
    assert(list.size() == 3 && list[0].label == "base" && list[1].label == "modified 2" && list[2].label == "modified-latest-stable");
    assert(list[1].loaded && !list[0].loaded);
    // part 2 holds b_2 and is the newest stable: it is both a version and the latest-stable slot
    const std::vector<TileVersion> u = versionsOfTile(*idx, "b_2", 3);
    std::vector<std::string> labels;
    for (const TileVersion& v : u) labels.push_back(v.label);
    assert(labels == (std::vector<std::string>{"modified 2", "unstable 3", "modified-latest-stable", "unstable-latest"}));
    // a file without a number or name is dropped, not fatal
    Json k;
    assert(Json::parse(R"({"latest":1,"files":[{"n":1,"file":"1.tar"},{"file":"no-number.tar"},"not-an-object",{"n":3,"file":"3.tar","type":"unstable"}]})", k));
    const std::optional<PartIndex> idx2 = parseIndex(k);
    assert(idx2 && idx2->files.size() == 2 && idx2->files[0].n == 1 && idx2->files[1].n == 3 && idx2->latest == 1);
    assert(!parseIndex(Json()) && !parseIndex(Json::makeObject()));
  }

  std::printf("  a part is fetched on demand and a tile comes out of it\n");
  {
    Source src;
    src.files["index.json"] = txt(index(1, {{1, "modified", {"a_1"}}}));
    src.files["1.tar"] = partBytes("modified", {{"a_1", "TILE-A"}});
    PartCache cache(opts(64), src.fn());
    const std::optional<PartCache::Got> got = run(cache.tile("a_1"));
    assert(got && got->part == 1 && str(got->bytes) == "TILE-A");
    assert(cache.heldParts() == std::vector<int>{1});
    // asked again: from memory, no second fetch
    assert(run(cache.tile("a_1"))->part == 1);
    assert(std::count(src.asked.begin(), src.asked.end(), "1.tar") == 1);
  }

  std::printf("  the newest part holds the tile when several do (or the preferred one)\n");
  {
    Source src;
    src.files["index.json"] = txt(index(2, {{1, "base", {"a_1"}}, {2, "modified", {"a_1"}}}));
    src.files["1.tar"] = partBytes("base", {{"a_1", "FROM-1"}});
    src.files["2.tar"] = partBytes("modified", {{"a_1", "FROM-2"}});
    PartCache cache(opts(64), src.fn());
    assert(str(run(cache.tile("a_1"))->bytes) == "FROM-2");
    assert(str(run(cache.tile("a_1", 1))->bytes) == "FROM-1");
    assert(str(run(cache.tile("a_1", 7))->bytes) == "FROM-2" && "a part that does not hold it: the newest");
  }

  std::printf("  a tile no part holds, an index that is not there: none, no throw\n");
  {
    Source src;
    src.files["index.json"] = txt(index(1, {{1, "modified", {"a_1"}}}));
    src.files["1.tar"] = partBytes("modified", {{"a_1", "X"}});
    PartCache cache(opts(64), src.fn());
    assert(!run(cache.tile("never_held")));
    Source none;
    PartCache empty(opts(64), none.fn());
    assert(!run(empty.getIndex()));
    assert(!run(empty.tile("a_1")));
  }

  std::printf("  the parts are kept within the budget: the least recently used goes first\n");
  {
    Source src;
    src.files["index.json"] = txt(index(3, {{1, "modified", {"t1"}}, {2, "modified", {"t2"}}, {3, "modified", {"t3"}}}));
    for (int n = 1; n <= 3; n++) src.files[std::to_string(n) + ".tar"] = partBytes("modified", {{"t" + std::to_string(n), std::string(900, 'x')}});
    const double one = static_cast<double>(src.files["1.tar"].size()) / (1024 * 1024);
    PartCache cache(opts(one * 2.5), src.fn());
    run(cache.tile("t1"));
    run(cache.tile("t2"));
    run(cache.tile("t1"));  // (t1 used again: t2 is the least recently used now)
    run(cache.tile("t3"));
    assert(cache.heldParts() == (std::vector<int>{1, 3}));
    assert(cache.usedMb() <= one * 2.5);
  }

  std::printf("  progress is reported while a part downloads, and its end\n");
  {
    Source src;
    src.files["index.json"] = txt(index(1, {{1, "modified", {"a_1"}}}));
    src.files["1.tar"] = partBytes("modified", {{"a_1", "X"}});
    std::vector<double> seen;
    int done = 0;
    PartCacheOptions o = opts(64);
    o.onProgress = [&](double s) { seen.push_back(s); };
    o.onDone = [&] { done++; };
    PartCache cache(o, src.fn());
    run(cache.tile("a_1"));
    assert(!seen.empty() && seen.front() == 0 && seen.back() == 1 && done == 1);
    src.files.erase("1.tar");
    PartCache failing(o, src.fn());
    assert(!run(failing.tile("a_1")) && done == 2);
  }

  std::printf("  the fetch methods: the repository by raw.githubusercontent, the site beside the map\n");
  {
    std::vector<std::string> urls;
    const auto fake = [&urls](plat::Request q) -> Task<plat::Response> {
      urls.push_back(q.url);
      plat::Response r;
      r.status = 200;
      r.body = txt("{}");
      co_return r;
    };
    run(repoSource("o/r", "main", "map-assets/", nullptr, fake)("index.json"));
    run(siteSource("https://example.org/map/", nullptr, fake)("3.tar"));
    assert(urls == (std::vector<std::string>{"https://raw.githubusercontent.com/o/r/main/map-assets/index.json", "https://example.org/map/map-assets/3.tar"}));
  }

  std::printf("  the HUD: the settings, the corner label, its list, when to load, the bar\n");
  {
    WorldJson json;
    json.version = 1;
    json.meta.name = "Baunatal";
    json.meta.minX = -500;
    json.meta.minZ = -500;
    json.meta.maxX = 500;
    json.meta.maxZ = 500;
    json.meta.tileSize = 500;
    World world(std::move(json));
    Settings settings;
    settings.lang = "en";
    const dom::El root = dom::el("div");
    dom::body().append(root);
    Hud hud(root, settings, world);
    const auto t = [&settings](const std::string& key) { return tr(key, settings.lang); };
    int changed = 0;
    hud.onSettingsChanged = [&] { changed++; };
    // the settings (the map tab): switched on there
    hud.showSettings([] {});
    dom::El devBox;
    for (const dom::El& row : root.querySelectorAll(".row"))
      if (dom::native::text(row).find(t("devMap")) != std::string::npos) devBox = row.querySelector("input");
    assert(devBox && !settings.devMap);
    devBox.checked(true);
    dom::native::dispatch(devBox, "change");
    assert(settings.devMap && changed == 1);
    assert(dom::native::text(root).find(t("devMapRepo")) != std::string::npos);
    hud.hideOverlay();

    // off a versioned tile, or with one version only: no label
    hud.setTileVersions("", {});
    assert(hud.tileLabelFor().empty());
    hud.setTileVersions("412_398", {{"base", false, 1}});
    assert(hud.tileLabelFor().empty());
    // several: the label, its list, the loaded one marked and not offered
    hud.setTileVersions("412_398", {{"base", false, 1}, {"modified 2", true, 2}, {"modified-latest-stable", true, 2}});
    assert(hud.tileLabelFor() == "412_398");
    const dom::El label = root.querySelector(".hud .tile-versions");
    assert(label && label.style("display") != "none" && dom::native::text(label) == t("devMap.label"));
    std::vector<std::tuple<std::string, int, std::string>> chosen;
    hud.onTileVersion = [&](const std::string& tile, int part, const std::string& when) { chosen.emplace_back(tile, part, when); };
    label.click();
    const dom::El list = root.querySelector(".tile-versions-list");
    assert(list && list.querySelectorAll("button").size() == 4);
    assert(buttonWith(list, "modified 2 · " + t("devMap.loaded")) && "the loaded one is marked");
    buttonWith(list, "base").click();
    // when: now or next time
    const dom::El ask = root.querySelector(".tile-versions-list");
    assert(dom::native::text(ask).find(tr("devMap.when", settings.lang, {{"what", "base"}})) != std::string::npos);
    buttonWith(ask, t("devMap.next")).click();
    assert(chosen.size() == 1 && std::get<0>(chosen[0]) == "412_398" && std::get<1>(chosen[0]) == 1 && std::get<2>(chosen[0]) == "next");
    assert(!root.querySelector(".tile-versions-list"));
    label.click();
    buttonWith(root.querySelector(".tile-versions-list"), "base").click();
    buttonWith(root.querySelector(".tile-versions-list"), t("devMap.now")).click();
    assert(chosen.size() == 2 && std::get<2>(chosen[1]) == "now");
    // walked off: the label goes
    hud.setTileVersions("", {});
    assert(hud.tileLabelFor().empty() && label.style("display") == "none");
    // the bar of a download
    hud.showAssetProgress(t("devMap.part"));
    assert(hud.assetBarShown() && root.querySelector(".hud .asset-progress"));
    hud.setAssetProgress(0.42);
    assert(dom::native::text(root.querySelector(".hud .asset-progress .progress-pct")).rfind("42 %", 0) == 0);
    hud.hideAssetProgress();
    assert(!hud.assetBarShown() && !root.querySelector(".hud .asset-progress"));
    settings.devMapProgress = false;
    hud.showAssetProgress(t("devMap.part"));
    assert(!hud.assetBarShown() && "switched off in the settings");
    // the developer mode off: never a label
    settings.devMap = false;
    hud.setTileVersions("412_398", {{"base", false, 1}, {"modified 2", true, 2}});
    assert(hud.tileLabelFor().empty());
  }

  std::printf("ok\n");
  return 0;
}
