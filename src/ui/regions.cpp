// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/regions.ts @ v1.7.7
#include "ui/regions.h"

#include <memory>
#include <vector>

#include "platform/json.h"
#include "platform/plat.h"
#include "ui/mapstyle.h"
#include "ui/placesearch.h"

namespace fs {

namespace {

using dom::El;
using dom::el;

Task<void> thenDraw(Task<std::optional<RegionIndex>> asked, std::function<void(const RegionIndex*)> draw) {
  const std::optional<RegionIndex> index = co_await std::move(asked);
  draw(index ? &*index : nullptr);
}

}  // namespace

Task<std::optional<RegionIndex>> loadRegionIndex(bool fetchRepo, std::string siteBase, FetchFn fetchFn) {
  std::vector<std::string> urls;
  if (fetchRepo) {
    urls.push_back("https://raw.githubusercontent.com/drivesim-org/driving-simulator.ts/main/map-assets/regions.json");
  }
  urls.push_back(siteBase + "regions.json");
  for (const std::string& url : urls) {
    plat::Request req;
    req.url = url;
    req.cache = "no-cache";
    // (offline, or a repository without regions: try the next)
    // (2.1.2: the request is asked for in a statement of its own – GCC's coroutines lose it when the
    //  question is the ternary inside co_await: every answer was "no answer", the list only the site's map)
    Task<plat::Response> asked = fetchFn ? fetchFn(std::move(req)) : plat::fetch(std::move(req));
    const plat::Response res = co_await std::move(asked);
    if (!res.ok()) continue;
    Json json;
    if (!Json::parse(res.text(), json)) continue;
    std::optional<RegionIndex> index = parseRegions(json);
    if (index) co_return index;
  }
  co_return std::nullopt;
}

const Region* findRegion(const RegionIndex* index, const std::string& id) {
  if (!index || id.empty()) return nullptr;
  for (const Region& r : index->regions)
    if (r.id == id) return &r;
  return nullptr;
}

dom::El regionSettings(Settings& settings, std::function<std::string(const std::string& key, const TrParams& vars)> t) {
  Settings* s = &settings;
  El box = el("div");
  box.append(el("h2", "", t("region.title", {})));
  El row = el("div", "row");
  El sel = el("select");
  sel.style("maxWidth", "100%");
  row.append(sel);
  // 2.1.2: the order of the list – as the index gives it (the default), A–Z, Z–A; kept with the map's preferences
  El sortRow = el("div", "row region-sort");
  sortRow.setAttribute("role", "group");
  sortRow.setAttribute("aria-label", t("region.sort", {}));
  sortRow.append(el("span", "region-sort-label", t("region.sort", {})));
  El status = el("p", "note");
  El reloadRow = el("div", "row");
  El reload = el("button", "btn chip", t("region.reload", {}));
  reload.onclick([] { plat::reload(); });
  reloadRow.append(reload);
  reloadRow.hidden(true);
  El help = el("p", "note");
  help.textContent(t("region.help", {}));
  box.append(sortRow, row, status, reloadRow, help);

  /** the region loaded now (the page was loaded with it) */
  const std::string inUse = s->region;

  /** 2.1.2: the index as it was read (null: not yet, or none), for drawing the list again in another order */
  auto known = std::make_shared<std::optional<RegionIndex>>();
  std::function<void(const RegionIndex*)> draw = [s, t, sel, status, reloadRow, inUse, known](const RegionIndex* index) {
    if (index && !(known->has_value() && &known->value() == index)) *known = *index;
    sel.replaceChildren();
    El site = el("option", "", t("region.site", {}));
    site.value("");
    sel.append(site);
    if (index) {
      // (the site's own map stays first; the regions in the order chosen)
      std::vector<std::string> names;
      for (const Region& r : index->regions) names.push_back(r.name);
      for (const size_t i : regionOrder(names, loadMapPrefs().regionSort)) {
        const Region& r = index->regions[i];
        El o = el("option", "", r.name);
        o.value(r.id);
        sel.append(o);
      }
    }
    // a region chosen that the index no longer names: back to the site's map
    // (keep the stored selection when offline or when it names a built-in seamless continental world)
    const bool builtInSeamless = (s->region == "germany" || s->region == "eurasia");
    if (index && !s->region.empty() && !builtInSeamless && !findRegion(index, s->region)) s->region = "";
    sel.value(s->region);
    if (!index) status.textContent(t("region.none", {}));
    else if (s->region.empty()) status.textContent(t("region.siteNote", {}));
    else {
      const Region* r = findRegion(index, s->region);
      status.textContent(t("region.note", {{"name", r ? r->name : s->region}}));
    }
    reloadRow.hidden(s->region == inUse);
  };

  sel.onchange([s, t, sel, status, reloadRow, inUse] {
    s->region = sel.value();
    s->regionAsked = true;
    saveSettings(*s);
    reloadRow.hidden(s->region == inUse);
    status.textContent(!s->region.empty() ? t("region.note", {{"name", s->region}}) : t("region.siteNote", {}));
  });

  // 2.1.2: the three orders, the one chosen pressed
  const std::pair<const char*, const char*> ORDERS[] = {{"", "region.sortListed"}, {"az", "region.sortAZ"}, {"za", "region.sortZA"}};
  auto chips = std::make_shared<std::vector<std::pair<std::string, El>>>();
  const std::function<void()> mark = [all = chips] {
    const std::string now = loadMapPrefs().regionSort;
    for (const auto& [id, b] : *all) {
      b.toggleClass("on", id == now);
      b.setAttribute("aria-pressed", id == now ? "true" : "false");
    }
  };
  for (const auto& [id, key] : ORDERS) {
    El b = el("button", "btn chip", t(key, {}));
    b.type("button");
    const std::string order = id;
    b.onclick([order, mark, draw, known] {
      MapPrefs prefs = loadMapPrefs();
      prefs.regionSort = order;
      saveMapPrefs(prefs);
      mark();
      if (*known) draw(&**known);
    });
    chips->push_back({id, b});
    sortRow.append(b);
  }
  mark();

  thenDraw(loadRegionIndex(true, "map-assets/"), draw).detach();
  return box;
}

}  // namespace fs
