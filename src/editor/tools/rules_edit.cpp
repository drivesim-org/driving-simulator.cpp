// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's side of the world rules (docs/EDITOR.md 5.8 "World-wide rules"; slice N7, lane H): a rule is made
 * as one `rule` operation, changed by writing it anew (`del` of the old one and a new one, one step), taken away
 * with a `del`.  What it reaches in the loaded world is made anew as any road the editor changed – the roads' records
 * through their chunk's file, the applier and MapLoader::edit, their picture by the road mesher (with the verges the
 * rules give), the tiles' lists (lamps) through TileManager::retile.
 */
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <set>

#include "editor/editor.h"
#include "platform/plat.h"
#include "world/grid.h"

namespace fs::ed {

namespace {

patch::Op ruleOp(const std::string& id, const std::string& key, double value, const patch::RuleScope& in) {
  patch::Op o;
  o.op = "rule";
  o.id = id;
  o.k = key;
  const patch::RuleDef* def = patch::ruleDef(key);
  // (to the step of the rule: 0.01 m, 1 km/h …)
  const double step = def && def->step < 1 ? 100 : 1;
  o.v = Json(std::round(value * step) / step);
  const Json scope = patch::scopeJson(in);
  if (!scope.isNull()) o.more.set("in", scope);
  return o;
}

patch::Op ruleGone(const std::string& p) {
  patch::Op o;
  o.op = "del";
  o.t.k = "rule";
  o.t.p = p;
  return o;
}

std::string tileAt(double x, double z) { return tileKey(gridIndex(x, TILE), gridIndex(z, TILE)); }

}  // namespace

const patch::WorldRules& Editor::worldRules() const {
  static const patch::WorldRules* none = new patch::WorldRules();
  return host_.patches ? host_.patches->rules() : *none;
}

bool Editor::addRule(const std::string& key, double value, const patch::RuleScope& in) {
  const patch::RuleDef* def = patch::ruleDef(key);
  if (!def || !(value >= def->min && value <= def->max)) return false;
  if (!in.area.empty()) {
    bool found = false;
    for (const patch::AreaRule& a : areas()) found = found || a.p == in.area;
    if (!found) return false;
  }
  Step s;
  s.label = "ed.step.add";
  s.what = "rule";
  s.ops = {ruleOp(session.newThingId(), key, value, in)};
  commit(std::move(s));
  changed();
  return true;
}

bool Editor::setRule(const std::string& p, double value) {
  for (const patch::WorldRule& r : worldRules().list) {
    if (r.p != p) continue;
    const patch::RuleDef* def = patch::ruleDef(r.key);
    if (!def || !(value >= def->min && value <= def->max) || std::fabs(value - r.v) < 1e-9) return false;
    // written anew in its place among the rules: the old one goes, one with the same key and place comes
    Step s;
    s.label = "ed.step.set";
    s.what = "rule";
    s.ops = {ruleGone(p), ruleOp(session.newThingId(), r.key, value, r.in)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

bool Editor::removeRule(const std::string& p) {
  for (const patch::WorldRule& r : worldRules().list) {
    if (r.p != p) continue;
    Step s;
    s.label = "ed.step.delete";
    s.what = "rule";
    s.ops = {ruleGone(p)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

std::vector<patch::RulePlace> Editor::rulePreview(const std::string& key, double value, const patch::RuleScope& in) const {
  if (!host_.map || !patch::ruleDef(key)) return {};
  patch::WorldRule r;
  r.key = key;
  r.v = value;
  r.in = in;
  if (!r.in.area.empty())
    for (const patch::AreaRule& a : areas())
      if (a.p == r.in.area) r.in.ring = a.ring;
  return patch::ruleEffect(host_.map->world, worldRules(), r);
}

std::array<double, 2> Editor::ruleVerges(const Edge& e) const {
  const patch::WorldRules& rules = worldRules();
  if (rules.empty()) return {1.7, 0.5};
  PolySample at;
  samplePolyline(e.pl, e.len / 2, at);
  const bool urban = (e.flags & EF_URBAN) != 0;
  return {rules.value("gen.verge", e.cls, urban, at.x, at.z), rules.value("gen.vergeWalk", e.cls, urban, at.x, at.z)};
}

void Editor::ruleCameOrWent(const patch::Op& o, std::set<std::string>& tiles) {
  if (!host_.map) return;
  // the rule itself: as the operation says, or (a `del`) as the operation that made it says – still in its patch, or
  // in a step of this session
  const patch::Op* made = o.op == "rule" ? &o : nullptr;
  if (!made) {
    const size_t colon = o.t.p.rfind(':');
    if (colon == std::string::npos) return;
    const std::string pid = o.t.p.substr(0, colon), id = o.t.p.substr(colon + 1);
    if (const patch::Loaded* l = host_.patches ? host_.patches->byId(pid) : nullptr)
      for (const patch::Op& r : l->doc->ops)
        if (r.op == "rule" && r.id == id) made = &r;
    if (!made && pid == session.id)
      for (const Step& s : session.steps)
        for (const patch::Op& r : s.ops)
          if (r.op == "rule" && r.id == id) made = &r;
  }
  if (!made) return;
  const patch::RuleDef* def = patch::ruleDef(made->k);
  if (!def) return;
  patch::WorldRule r;
  r.key = made->k;
  r.v = made->v.asNum();
  r.in = patch::scopeFrom(made->more.at("in"));
  if (!r.in.area.empty()) {
    for (const patch::AreaRule& a : areas())
      if (a.p == r.in.area) r.in.ring = a.ring;
    if (r.in.ring.size() < 6) return;
  }
  // every road it may reach, whatever its value now (the rule may just have gone)
  const std::vector<patch::RulePlace> reach = patch::ruleEffect(host_.map->world, worldRules(), r, true);
  std::set<int> roads;
  for (const patch::RulePlace& p : reach) roads.insert(p.edge);
  if (def->lists) {
    // (the lamps stand in the tiles along the roads: those loaded are told anew)
    const World& w = host_.map->world;
    for (int id : roads)
      if (const Edge* e = w.edges[id])
        for (size_t i = 0; i + 2 < e->pl.pts.size(); i += 3) {
          const double x = e->pl.pts[i], z = e->pl.pts[i + 2];
          for (double dx : {-12.0, 12.0})
            for (double dz : {-12.0, 12.0}) tiles.insert(tileAt(x + dx, z + dz));
        }
    return;
  }
  // (made anew a piece of the map at a time, nearest the viewer first: regenRules)
  std::set<int> queued(ruleQueue_.begin(), ruleQueue_.end());
  for (int id : roads) {
    if (!queued.count(id)) ruleQueue_.push_back(id);
    if (def->shows) ruleShows_.insert(id);
  }
}

// --- what the rules reach, made anew bit by bit -------------------------------------------------------------------

namespace {

/** how many roads of a piece of the map are made anew between two pictures */
const size_t RULE_BATCH = 60;

/** the tiles a road lies in (its centre line, and as far to the side as its picture reaches) */
std::set<std::string> tilesOf(const Edge& e) {
  std::set<std::string> keys;
  const double pad = e.width / 2 + std::max(e.swL, e.swR) + 4;
  const std::vector<double>& p = e.pl.pts;
  for (size_t i = 0; i + 2 < p.size(); i += 3) {
    // (and between the points: a long straight piece crosses tiles)
    const size_t j = i + 3 < p.size() ? i + 3 : i;
    const double len = std::hypot(p[j] - p[i], p[j + 2] - p[i + 2]);
    const int steps = std::max(1, static_cast<int>(std::ceil(len / (TILE / 2))));
    for (int k = 0; k <= steps; k++) {
      const double x = p[i] + (p[j] - p[i]) * k / steps, z = p[i + 2] + (p[j + 2] - p[i + 2]) * k / steps;
      for (double dx : {-pad, pad})
        for (double dz : {-pad, pad}) keys.insert(tileAt(x + dx, z + dz));
    }
  }
  return keys;
}

}  // namespace

bool Editor::inPicture(const Edge& e) const {
  if (!host_.tiles) return false;
  for (const std::string& key : tilesOf(e))
    if (host_.tiles->tiles.count(key)) return true;
  return false;
}

std::array<double, 2> Editor::viewerAt() const {
  if (host_.viewer) return host_.viewer();
  double x = 0, z = 0;
  int n = 0;
  if (host_.tiles)
    for (const auto& entry : host_.tiles->tiles) {
      const std::string& key = entry.first;
      const size_t bar = key.find('_');
      if (bar == std::string::npos) continue;
      x += gridStart(std::atoi(key.substr(0, bar).c_str()), TILE) + TILE / 2;
      z += gridStart(std::atoi(key.substr(bar + 1).c_str()), TILE) + TILE / 2;
      n++;
    }
  return n ? std::array<double, 2>{x / n, z / n} : std::array<double, 2>{0, 0};
}

Task<void> Editor::regenRules() {
  std::shared_ptr<bool> alive = alive_;
  if (!host_.map) {
    ruleQueue_.clear();
    ruleShows_.clear();
    co_return;
  }
  ruleRunning_ = true;
  if (host_.tiles && !roads_) makeRoads();
  // (the picture of what was made anew waits until the roads near the viewer are done: made once for them)
  bool dirty = false;
  const auto picture = [&] {
    if (!dirty || !roads_) return;
    roads_->after();
    maskBakedTiles();
    dirty = false;
  };
  while (*alive && !ruleQueue_.empty()) {
    // (whatever else is being made anew first: one change of the network at a time)
    while (*alive && (netRunning_ || !netQueue_.empty() || netWide_ || netBusy > 0)) co_await plat::sleep(1);
    if (!*alive) co_return;
    const World& w = host_.map->world;
    // (a road that is not loaded any more takes the rules when its piece of the map comes again: PatchSet::applyNet)
    std::erase_if(ruleQueue_, [&](int id) {
      if (w.edges[id]) return false;
      ruleShows_.erase(id);
      return true;
    });
    if (ruleQueue_.empty()) break;
    // the piece of the map of the road nearest the viewer – its roads (as many as one picture's worth)
    const auto [vx, vz] = viewerAt();
    size_t best = 0;
    double bestD = 1e300;
    for (size_t i = 0; i < ruleQueue_.size(); i++) {
      const Node* a = w.edges[ruleQueue_[i]]->a;
      const double d = std::hypot(a->x - vx, a->z - vz);
      if (d < bestD) {
        bestD = d;
        best = i;
      }
    }
    const auto chunkOf = [&](int id) {
      const Node* a = w.edges[id]->a;
      return tileKey(gridIndex(a->x, CHUNK), gridIndex(a->z, CHUNK));
    };
    const std::string key = chunkOf(ruleQueue_[best]);
    std::vector<int> batch;
    for (size_t i = 0; i < ruleQueue_.size() && batch.size() < RULE_BATCH;)
      if (chunkOf(ruleQueue_[i]) == key) {
        batch.push_back(ruleQueue_[i]);
        ruleQueue_.erase(ruleQueue_.begin() + static_cast<long>(i));
      } else {
        i++;
      }
    // the picture: of the roads in a loaded tile now (their footprints taken before they change), of the others
    // when one of their tiles comes
    std::vector<int> now;
    for (int id : batch)
      if (ruleShows_.erase(id)) {
        if (roads_ && inPicture(*w.edges[id])) now.push_back(id);
        else pictureLater_.insert(id);
      }
    if (!now.empty()) {
      roads_->before(now);
      dirty = true;
    }
    for (int id : batch) {
      patch::Ref ref;
      ref.k = "edge";
      ref.n = id;
      netQueue_.push_back(std::move(ref));
    }
    co_await regenNet();
    if (!*alive) co_return;
    ruleDone_ += batch.size();
    // (the roads near are done when what is left shows in no loaded tile)
    bool nearLeft = false;
    for (int id : ruleQueue_)
      if (ruleShows_.count(id) && w.edges[id] && inPicture(*w.edges[id])) {
        nearLeft = true;
        break;
      }
    if (!nearLeft) picture();
    changed();
    // (a picture in between)
    co_await plat::sleep(1);
  }
  if (!*alive) co_return;
  picture();
  ruleRunning_ = false;
  ruleDone_ = 0;
  changed();
}

Task<void> Editor::regenPictureLater() {
  std::shared_ptr<bool> alive = alive_;
  pictureRunning_ = true;
  // (the tiles that come together: made anew once)
  co_await plat::sleep(1);
  while (*alive && !tilesCame_.empty()) {
    while (*alive && (netRunning_ || !netQueue_.empty() || netWide_ || netBusy > 0)) co_await plat::sleep(1);
    if (!*alive) co_return;
    const std::set<std::string> came(tilesCame_.begin(), tilesCame_.end());
    tilesCame_.clear();
    if (!host_.map) {
      pictureLater_.clear();
      break;
    }
    const World& w = host_.map->world;
    const std::set<int> waiting(ruleQueue_.begin(), ruleQueue_.end());
    std::vector<int> ids;
    for (auto it = pictureLater_.begin(); it != pictureLater_.end();) {
      const Edge* e = w.edges[*it];
      // (gone with its piece of the map: it comes again with it – Editor::roadsCame)
      if (!e) {
        it = pictureLater_.erase(it);
        continue;
      }
      // (its record is yet to be made anew: regenRules sees to its picture)
      bool here = false;
      if (!waiting.count(*it))
        for (const std::string& key : tilesOf(*e)) here = here || came.count(key);
      if (here) {
        ids.push_back(*it);
        it = pictureLater_.erase(it);
      } else {
        ++it;
      }
    }
    if (!ids.empty()) {
      pictureOf(ids);
      changed();
    }
    co_await plat::sleep(1);
  }
  pictureRunning_ = false;
}

}  // namespace fs::ed
