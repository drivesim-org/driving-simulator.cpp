// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/refresh.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "platform/plat.h"

namespace fs::patch {

namespace {

bool sameRef(const Ref& a, const Ref& b) {
  if (a.k != b.k || a.n != b.n || a.tile != b.tile || a.code != b.code || a.p != b.p || a.osm != b.osm || a.cls != b.cls || a.name != b.name) return false;
  if (std::abs(a.len - b.len) > 0.005 || a.at.size() != b.at.size()) return false;
  for (size_t i = 0; i < a.at.size(); i++)
    if (std::abs(a.at[i] - b.at[i]) > 0.005) return false;
  return true;
}

}  // namespace

int refreshRefs(PatchDoc& doc, const std::vector<std::pair<size_t, Ref>>& found, const std::string& region, const std::string& generated, const std::string& patched) {
  int changed = 0;
  for (const auto& [op, now] : found) {
    if (op >= doc.ops.size() || now.empty()) continue;
    Ref& t = doc.ops[op].t;
    // (a thing a patch made is named by that patch – on every build)
    if (t.empty() || !t.p.empty() || t.k != now.k) continue;
    if (sameRef(t, now)) continue;
    t = now;
    changed++;
  }
  doc.base.clear();
  doc.base.push_back(Base{region, generated, patched});
  return changed;
}

std::shared_ptr<PatchDoc> mergePatches(const std::vector<std::shared_ptr<const PatchDoc>>& docs, const std::string& title, std::vector<std::string>* notes) {
  if (docs.empty()) return nullptr;
  auto all = std::make_shared<PatchDoc>();
  all->id = newPatchId();
  all->created = patchTime(plat::dateMs());
  Json merged = Json::makeArray();
  std::string titles;
  // what a patch made is named "<patch id>:<the add's id>": both get new names, and whoever refers to them – in any
  // of the patches – follows
  std::unordered_map<std::string, std::string> prefixOf;
  for (size_t i = 0; i < docs.size(); i++)
    if (docs[i]) prefixOf[docs[i]->id] = "m" + std::to_string(i + 1) + "-";
  for (size_t i = 0; i < docs.size(); i++) {
    if (!docs[i]) continue;
    const PatchDoc& d = *docs[i];
    merged.push(Json(d.id));
    titles += (titles.empty() ? "" : " + ") + (d.title.empty() ? d.id : d.title);
    if (all->game < d.game) all->game = d.game;
    if (all->licence.empty()) all->licence = d.licence;
    else if (!d.licence.empty() && d.licence != all->licence && notes) notes->push_back(d.id + " is under " + d.licence + ", the first patch under " + all->licence + " – the merged one says " + all->licence);
    if (!d.author.empty() && all->author.find(d.author) == std::string::npos) all->author += (all->author.empty() ? "" : ", ") + d.author;
    for (const Base& b : d.base) {
      bool have = false;
      for (const Base& h : all->base) have = have || (h.region == b.region && h.generated == b.generated && h.patched == b.patched);
      if (!have) all->base.push_back(b);
    }
    for (const Json* list : {&d.sources, &d.assets}) {
      Json& into = list == &d.sources ? all->sources : all->assets;
      if (!list->isArray()) continue;
      if (!into.isArray()) into = Json::makeArray();
      for (const Json& e : list->array) {
        // (a source or an asset of the same id is listed once)
        bool have = false;
        for (const Json& h : into.array) have = have || (!e.at("id").asStr().empty() && h.at("id").asStr() == e.at("id").asStr());
        if (!have) into.push(e);
      }
    }
    const std::string& prefix = prefixOf[d.id];
    for (Op o : d.ops) {
      if (!o.id.empty()) o.id = prefix + o.id;
      const size_t colon = o.t.p.rfind(':');
      if (colon != std::string::npos) {
        const auto of = prefixOf.find(o.t.p.substr(0, colon));
        if (of != prefixOf.end()) o.t.p = all->id + ":" + of->second + o.t.p.substr(colon + 1);
      }
      all->ops.push_back(std::move(o));
    }
    for (const auto& s : d.sections) all->sections.push_back(s);
  }
  all->title = !title.empty() ? title : titles.substr(0, 120);
  all->more = Json::makeObject();
  all->more.set("merged", std::move(merged));
  compact(all->ops);
  describe(*all);
  return all;
}

}  // namespace fs::patch
