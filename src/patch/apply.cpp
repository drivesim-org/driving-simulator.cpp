// SPDX-License-Identifier: AGPL-3.0-only
/** The applier (see apply.h). */
#include "patch/fillset.h"  // (2.6 lane g)
#include "patch/treemodel.h"  // (2.6.13 lane trees)
#include "patch/apply.h"
#include "patch/netops.h"
#include "patch/refresh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

#include "core/geom.h"
#include "world/cover.h"
#include "patch/parking.h"  // (lane B, R4)
#include "patch/terrain.h"  // (lane C, R5)
#include "patch/transit.h"  // (2.4, lane t)
#include "patch/busedit.h"  // (2.5.0, lane z)
#include "spatial/grid.h"
#include "world/world.h"
#include "world/worldjson.h"

namespace fs::patch {

namespace {

const double INF = std::numeric_limits<double>::infinity();

template <class T>
Json recordJson(const T& t) {
  Json j;
  Json::parse(jsonText(t), j);
  return j;
}

template <class T>
void recordFrom(const Json& j, T& out) {
  T t{};
  jsonParse(j.stringify(), t);
  out = std::move(t);
}

/** how good a state is to know of an operation: a later look never makes it worse */
/** (lane C, S5: patch/refresh.h) the place a share of the way along a line (x, y, z, …) */
void lineAt(const std::vector<double>& p, double share, double& x, double& z) {
  x = p.size() >= 3 ? p[0] : 0;
  z = p.size() >= 3 ? p[2] : 0;
  double total = 0;
  for (size_t i = 3; i + 2 < p.size(); i += 3) total += std::hypot(p[i] - p[i - 3], p[i + 2] - p[i - 1]);
  double left = total * share;
  for (size_t i = 3; i + 2 < p.size(); i += 3) {
    const double l = std::hypot(p[i] - p[i - 3], p[i + 2] - p[i - 1]);
    if (left <= l && l > 0) {
      x = p[i - 3] + (p[i] - p[i - 3]) * left / l;
      z = p[i - 1] + (p[i + 2] - p[i - 1]) * left / l;
      return;
    }
    left -= l;
    x = p[i];
    z = p[i + 2];
  }
}

double round2(double v) { return std::round(v * 100) / 100; }

/** (lane C, S7) The class of the ground's cover an area's rule `cover` names (world/cover.h; "none": no grass – bare ground); -1: none this game knows. */
int coverClass(const std::string& name) {
  if (name == "none") return COVER_BARE;
  // (lane B, R4: gravel – the grey of a railway's ballast; no class of its own)
  if (name == "gravel") return COVER_RAILWAY;
  for (int i = 0; i < 18; i++)
    if (name == COVER_NAMES[i]) return i;
  return -1;
}

int rank(OpState s) {
  switch (s) {
    case OpState::Pending: return 0;
    case OpState::Orphaned: return 1;
    case OpState::Unsupported: return 2;
    case OpState::Obsolete: return 3;
    case OpState::Applied: return 4;
    case OpState::Conflict: return 5;
  }
  return 0;
}

// --- editor S2: a key "f&256" names one bit of a whole-number member (a flag of a road) – 1: set, 0: not ---
bool bitKey(const std::string& key, std::string& member, int& bit) {
  const size_t amp = key.rfind('&');
  if (amp == std::string::npos || amp == 0) return false;
  member = key.substr(0, amp);
  bit = std::atoi(key.c_str() + amp + 1);
  return bit > 0;
}

Json currentOf(const Json& rec, const std::string& key) {
  std::string member;
  int bit = 0;
  if (!bitKey(key, member, bit)) return memberAt(rec, key);
  return Json((static_cast<int>(memberAt(rec, member).asNum()) & bit) != 0 ? 1 : 0);
}

void putMember(Json& rec, const std::string& key, const Json& value) {
  std::string member;
  int bit = 0;
  if (!bitKey(key, member, bit)) {
    setMemberAt(rec, key, value);
    return;
  }
  const int now = static_cast<int>(memberAt(rec, member).asNum());
  const bool on = value.isBool() ? value.boolean : value.asNum() != 0;
  setMemberAt(rec, member, Json(on ? (now | bit) : (now & ~bit)));
}
// --- editor S2: end ---

/** `set`: the members of `o.v` put into the record; what that was, and (for a conflict) which members */
OpState setMembers(Json& rec, const Op& o, std::string& why) {
  if (!o.v.isObject()) return OpState::Obsolete;
  OpState worst = OpState::Obsolete;
  for (const auto& m : o.v.object) {
    const Json cur = currentOf(rec, m.first);
    if (sameValue(cur, m.second)) continue;
    // (lane A, R2: `was` is keyed as `v` is – "xl.p" is one key there, not a path into it)
    const Json* seen = o.was.isObject() ? o.was.object.find(m.first) : nullptr;
    if (seen && !sameValue(cur, *seen)) {
      worst = OpState::Conflict;
      why += (why.empty() ? "" : ", ") + m.first + ": was " + seen->stringify() + " when edited, is " + cur.stringify();
    } else if (worst != OpState::Conflict) {
      worst = OpState::Applied;
    }
    putMember(rec, m.first, m.second);
  }
  return worst;
}

/** the centre line of a road: x, y, z, … */
std::vector<double> lineOf(const EdgeJson& e) { return e.q ? edgePoints(*e.q) : e.p; }

double lineLength(const std::vector<double>& p) {
  double len = 0;
  for (size_t i = 3; i + 2 < p.size(); i += 3) len += std::hypot(p[i] - p[i - 3], p[i + 1] - p[i - 2], p[i + 2] - p[i - 1]);
  return len;
}

/** how far a place is from a line on the ground */
double lineDistance(const std::vector<double>& p, double x, double z) {
  double best = INF;
  if (p.size() == 3) return std::hypot(p[0] - x, p[2] - z);
  for (size_t i = 3; i + 2 < p.size(); i += 3) {
    const double ax = p[i - 3], az = p[i - 1], bx = p[i], bz = p[i + 2];
    const double dx = bx - ax, dz = bz - az;
    const double l2 = dx * dx + dz * dz;
    const double t = l2 > 0 ? std::clamp(((x - ax) * dx + (z - az) * dz) / l2, 0.0, 1.0) : 0;
    best = std::min(best, std::hypot(ax + dx * t - x, az + dz * t - z));
  }
  return best;
}

/** the place half way along a line (on the ground) */
void lineMiddle(const std::vector<double>& p, double& x, double& z) {
  const double half = lineLength(p) / 2;
  double run = 0;
  x = p.empty() ? 0 : p[0];
  z = p.size() > 2 ? p[2] : 0;
  for (size_t i = 3; i + 2 < p.size(); i += 3) {
    const double seg = std::hypot(p[i] - p[i - 3], p[i + 1] - p[i - 2], p[i + 2] - p[i - 1]);
    if (run + seg >= half && seg > 0) {
      const double t = (half - run) / seg;
      x = p[i - 3] + (p[i] - p[i - 3]) * t;
      z = p[i - 1] + (p[i + 2] - p[i - 1]) * t;
      return;
    }
    run += seg;
  }
}

// --- the things of a tile's lists: one way to look at signs, objects and trees ---------------------

struct Signs {
  std::vector<SignPost>& list;
  static constexpr double NEAR = 2.0;
  size_t size() const { return list.size(); }
  double x(size_t i) const { return list[i].x; }
  double z(size_t i) const { return list[i].z; }
  int32_t ed(size_t i) const { return list[i].ed; }
  std::string code(size_t i) const { return list[i].s.empty() ? std::string() : list[i].s[0]; }
  Json json(size_t i) const { return recordJson(list[i]); }
  void put(size_t i, const Json& j) {
    const int32_t ed = list[i].ed;
    recordFrom(j, list[i]);
    list[i].ed = ed;
  }
  void erase(size_t i) { list.erase(list.begin() + static_cast<long>(i)); }
  void push(const Json& j, int32_t ed) {
    list.emplace_back();
    recordFrom(j, list.back());
    list.back().ed = ed;
  }
};

struct Objects {
  std::vector<TileObject>& list;
  static constexpr double NEAR = 1.5;
  size_t size() const { return list.size(); }
  double x(size_t i) const { return list[i].x; }
  double z(size_t i) const { return list[i].z; }
  int32_t ed(size_t i) const { return list[i].ed; }
  std::string code(size_t i) const { return list[i].k; }
  Json json(size_t i) const { return recordJson(list[i]); }
  void put(size_t i, const Json& j) {
    const int32_t ed = list[i].ed;
    recordFrom(j, list[i]);
    list[i].ed = ed;
  }
  void erase(size_t i) { list.erase(list.begin() + static_cast<long>(i)); }
  void push(const Json& j, int32_t ed) {
    list.emplace_back();
    recordFrom(j, list.back());
    list.back().ed = ed;
  }
};

struct Trees {
  std::vector<float>& list;
  std::vector<int32_t>& ids;
  static constexpr double NEAR = 1.0;
  size_t size() const { return ids.size(); }
  double x(size_t i) const { return list[i * 5]; }
  double z(size_t i) const { return list[i * 5 + 2]; }
  int32_t ed(size_t i) const { return ids[i]; }
  std::string code(size_t) const { return std::string(); }
  Json json(size_t i) const {
    Json j = Json::makeObject();
    j.set("x", Json(std::round(list[i * 5] * 100.0) / 100));
    j.set("y", Json(std::round(list[i * 5 + 1] * 100.0) / 100));
    j.set("z", Json(std::round(list[i * 5 + 2] * 100.0) / 100));
    j.set("h", Json(std::round(list[i * 5 + 3] * 100.0) / 100));
    j.set("kind", Json(list[i * 5 + 4]));
    return j;
  }
  void put(size_t i, const Json& j) {
    static const char* const NAMES[5] = {"x", "y", "z", "h", "kind"};
    for (int k = 0; k < 5; k++)
      if (j.at(NAMES[k]).isNumber()) list[i * 5 + static_cast<size_t>(k)] = static_cast<float>(j.at(NAMES[k]).number);
  }
  void erase(size_t i) {
    list.erase(list.begin() + static_cast<long>(i * 5), list.begin() + static_cast<long>(i * 5 + 5));
    ids.erase(ids.begin() + static_cast<long>(i));
  }
  void push(const Json& j, int32_t ed) {
    // (a tree of ten metres of the first kind, where the patch does not say)
    list.insert(list.end(), {0, 0, 0, 10, 0});
    ids.push_back(ed);
    put(ids.size() - 1, j);
  }
};

/** (lane B) the cars parked in a tile */
struct Cars {
  std::vector<ParkedCar>& list;
  std::vector<int32_t>& ids;
  static constexpr double NEAR = 1.5;
  size_t size() const { return list.size(); }
  double x(size_t i) const { return list[i].x; }
  double z(size_t i) const { return list[i].z; }
  int32_t ed(size_t i) const { return ids[i]; }
  std::string code(size_t) const { return std::string(); }
  Json json(size_t i) const {
    const ParkedCar& c = list[i];
    Json j = Json::makeObject();
    j.set("x", Json(std::round(c.x * 100) / 100));
    j.set("y", Json(std::round(c.y * 100) / 100));
    j.set("z", Json(std::round(c.z * 100) / 100));
    j.set("yaw", Json(std::round(c.yaw * 10000) / 10000));
    j.set("model", Json(c.model));
    j.set("colour", Json(c.colour));
    return j;
  }
  void put(size_t i, const Json& j) {
    ParkedCar& c = list[i];
    if (j.at("x").isNumber()) c.x = j.at("x").number;
    if (j.at("y").isNumber()) c.y = j.at("y").number;
    if (j.at("z").isNumber()) c.z = j.at("z").number;
    if (j.at("yaw").isNumber()) c.yaw = j.at("yaw").number;
    if (j.at("model").isNumber()) c.model = std::clamp(static_cast<int>(j.at("model").number), 0, PARKED_MODEL_COUNT - 1);
    if (j.at("colour").isNumber()) c.colour = std::clamp(static_cast<int>(j.at("colour").number), 0, PARKED_COLOUR_COUNT - 1);
  }
  void erase(size_t i) {
    list.erase(list.begin() + static_cast<long>(i));
    ids.erase(ids.begin() + static_cast<long>(i));
  }
  void push(const Json& j, int32_t ed) {
    list.emplace_back();
    ids.push_back(ed);
    put(ids.size() - 1, j);
  }
};

}  // namespace

// (lane C, S5: patch/refresh.h)
std::function<void(const PatchDoc& doc, size_t op, const Ref& now)>& resolvedHook() {
  static auto* hook = new std::function<void(const PatchDoc& doc, size_t op, const Ref& now)>();
  return *hook;
}

const char* opStateName(OpState s) {
  switch (s) {
    case OpState::Pending: return "pending";
    case OpState::Applied: return "applied";
    case OpState::Obsolete: return "obsolete";
    case OpState::Conflict: return "conflict";
    case OpState::Orphaned: return "orphaned";
    case OpState::Unsupported: return "unsupported";
  }
  return "";
}

void PatchSet::add(std::shared_ptr<const PatchDoc> doc, bool mine) {
  if (!doc) return;
  Loaded l;
  l.report.resize(doc->ops.size());
  l.mine = mine;
  const std::string id = doc->id;
  l.doc = std::move(doc);
  bool put = false;
  for (Loaded& have : patches) {
    if (have.doc->id == id) {
      have = std::move(l);
      put = true;
      break;
    }
  }
  if (!put) patches.push_back(std::move(l));
  version++;
}

bool PatchSet::remove(const std::string& id) {
  for (size_t i = 0; i < patches.size(); i++) {
    if (patches[i].doc->id == id) {
      patches.erase(patches.begin() + static_cast<long>(i));
      version++;
      return true;
    }
  }
  return false;
}

const Loaded* PatchSet::byId(const std::string& id) const {
  for (const Loaded& l : patches)
    if (l.doc->id == id) return &l;
  return nullptr;
}

bool PatchSet::onBase(const PatchDoc& d) const {
  if (generated.empty()) return false;
  for (const Base& b : d.base)
    if (b.generated == generated) return true;
  return false;
}

void PatchSet::mark(const At& a, OpState s, const std::string& why) {
  OpReport& r = patches[static_cast<size_t>(a.patch)].report[static_cast<size_t>(a.op)];
  if (rank(s) < rank(r.state)) return;
  r.state = s;
  r.why = why;
}

int32_t PatchSet::edOf(const std::string& p) {
  auto it = madeEd_.find(p);
  if (it != madeEd_.end()) return it->second;
  made_.push_back(p);
  const int32_t ed = -static_cast<int32_t>(made_.size()) - 1;
  madeEd_[p] = ed;
  return ed;
}

Ref PatchSet::madeBy(int32_t ed) const {
  Ref r;
  const int64_t i = -static_cast<int64_t>(ed) - 2;
  if (ed > -2 || i >= static_cast<int64_t>(made_.size())) return r;
  r.p = made_[static_cast<size_t>(i)];
  // (its kind: the `add` that made it says)
  const size_t colon = r.p.rfind(':');
  const Loaded* l = byId(r.p.substr(0, colon));
  if (l)
    for (const Op& o : l->doc->ops)
      if (o.op == "add" && o.id == r.p.substr(colon + 1)) r.k = o.k;
  // --- 2.6 lane g --- (a thing of a filling, "<patch>:<the fill's id>#<i>": an object – patch/fillset.h)
  if (l && r.k.empty()) {
    const size_t hash = r.p.find('#', colon);
    if (hash != std::string::npos)
      for (const Op& o : l->doc->ops)
        if ((o.op == "fill" || (o.op == "area" && o.rule.at("treeModel").isObject() /* 2.6.13 lane trees */)) && o.id == r.p.substr(colon + 1, hash - colon - 1)) r.k = "object";
  }
  // --- 2.6 lane g: end ---
  return r;
}

void PatchSet::index() {
  if (indexed_ == version) return;
  indexed_ = version;
  byTile_.clear();
  net_.clear();
  areas_.clear();
  raster_.clear();  // (lane C, R5)
  numberNet();  // (lane A, R2: the numbers of the roads and junctions patches make)
  std::vector<std::pair<At, std::string>> goneAreas;
  std::vector<At> rulesAt;  // (lane H)
  // --- 2.6 lane g --- (fillings, and those taken away again: patch/fillset.h)
  std::vector<std::pair<At, std::vector<std::string>>> fills;
  std::vector<std::pair<At, std::string>> goneFills;
  // --- 2.6 lane g: end ---
  rules_ = WorldRules();
  taperSeen_ = TaperSeen();
  taperLate.clear();
  const auto tileOf = [](double x, double z) { return tileKey(gridIndex(x, TILE), gridIndex(z, TILE)); };
  for (size_t pi = 0; pi < patches.size(); pi++) {
    const PatchDoc& d = *patches[pi].doc;
    for (size_t oi = 0; oi < d.ops.size(); oi++) {
      const Op& o = d.ops[oi];
      const At at{static_cast<int>(pi), static_cast<int>(oi)};
      const std::string& kind = !o.t.empty() ? o.t.k : o.k;
      if (o.op == "hide") {
        mark(at, OpState::Applied);
        // (lane B: in the editor a hidden thing of a tile's list is gone, as if deleted)
        const bool placed = kind == "sign" || kind == "object" || kind == "tree" || kind == "parked";
        if (hiding && placed) {
          if (o.t.at.size() >= 2) byTile_[tileOf(o.t.at[0], o.t.at[1])].push_back(at);
          else if (!o.t.tile.empty()) byTile_[o.t.tile].push_back(at);
        }
        continue;
      }
      if (o.op == "content" && o.k == "note") {
        mark(at, OpState::Applied);
        continue;
      }
      // (lane C, R5: a tile's heights – applied when the tile is read: applyHeights)
      if (o.op == "raster") {
        HeightPatch hp;
        std::string why;
        if (!isHeightOp(o)) mark(at, OpState::Unsupported, "this game changes only heights by 'raster'");
        else if (!heightOf(o, hp, &why)) mark(at, OpState::Orphaned, why);
        else raster_[o.t.tile].push_back(at);
        continue;
      }
      // (lane C, S7: game content the game asks for by itself – a station's prices, a set route, a road-works site: patch/content.h)
      // (2.5, G1: and a lesson, a test place)
      if (o.op == "content" && (o.k == "price" || o.k == "route" || o.k == "works" || o.k == "lesson" || o.k == "yard")) {
        if (o.v.isObject()) mark(at, OpState::Applied);
        else mark(at, OpState::Unsupported, "content without its values");
        continue;
      }
      // --- 2.6 lane c: saved views, camera paths and scenes – the editor's and the movie renderer's (editor/tools/views.h,
      //     campath.h, scene.h); a game applies nothing of them ---
      if (o.op == "content" && (o.k == "view" || o.k == "campath" || o.k == "scene")) {
        if (o.v.isObject()) mark(at, OpState::Applied);
        else mark(at, OpState::Unsupported, "content without its values");
        continue;
      }
      if (o.op == "del" && (kind == "view" || kind == "campath" || kind == "scene")) {
        mark(at, o.t.p.empty() ? OpState::Orphaned : OpState::Applied, o.t.p.empty() ? "it is named by the patch that made it" : "");
        continue;
      }
      // --- end 2.6 lane c ---
      if (o.op == "area") {
        areas_.push_back(at);
        continue;
      }
      // --- 2.6 lane g --- (a filling: made into its things in every tile its outline reaches into – applyLists; one taken away)
      if (o.op == "fill") {
        FillSet f;
        if (!fillFrom(o, f)) {
          mark(at, OpState::Unsupported, "a filling without an outline or a set");
          continue;
        }
        double x0 = INF, z0 = INF, x1 = -INF, z1 = -INF;
        for (size_t i = 0; i + 1 < o.p.size(); i += 2) {
          x0 = std::min(x0, o.p[i]);
          x1 = std::max(x1, o.p[i]);
          z0 = std::min(z0, o.p[i + 1]);
          z1 = std::max(z1, o.p[i + 1]);
        }
        std::vector<std::string> keys;
        if ((x1 - x0) / TILE * ((z1 - z0) / TILE) < 64)
          for (int ix = gridIndex(x0, TILE); ix <= gridIndex(x1, TILE); ix++)
            for (int iz = gridIndex(z0, TILE); iz <= gridIndex(z1, TILE); iz++) keys.push_back(tileKey(ix, iz));
        if (keys.empty()) mark(at, OpState::Unsupported, "a filling too large");
        else fills.push_back({at, std::move(keys)});
        continue;
      }
      if (o.op == "del" && kind == "fill") {
        if (o.t.p.empty()) mark(at, OpState::Orphaned, "a filling is named by the patch that made it");
        else goneFills.push_back({at, o.t.p});
        continue;
      }
      // --- 2.6 lane g: end ---
      // (lane H, N7: a world rule – made into the list after all operations are known, below; one taken away again)
      if (o.op == "rule" || (o.op == "del" && kind == "rule")) {
        rulesAt.push_back(at);
        continue;
      }
      // (lane C, S6: a note taken away again – it is none for `notes()`; said to be applied if there is such a note.
      //  S7: the same for a price, a route, a road-works site)
      if (o.op == "del" && (kind == "note" || kind == "price" || kind == "route" || kind == "works" || kind == "lesson" || kind == "yard")) {
        bool found = false;
        const size_t colon = o.t.p.rfind(':');
        if (colon != std::string::npos)
          if (const Loaded* l = byId(o.t.p.substr(0, colon)))
            for (const Op& made : l->doc->ops) found = found || (made.op == "content" && made.k == kind && made.id == o.t.p.substr(colon + 1));
        mark(at, found ? OpState::Applied : OpState::Orphaned, found ? "" : kind == "note" ? "no such note" : "no such " + kind);
        continue;
      }
      // (lane C, S7: an area taken away again – by its own patch or a later one)
      if (o.op == "del" && kind == "area") {
        if (o.t.p.empty()) mark(at, OpState::Orphaned, "an area is named by the patch that made it");
        else goneAreas.push_back({at, o.t.p});
        continue;
      }
      // (2.4, lane t: rails, stops, lines – region files, made anew from all the operations by patch/transit.h applyTransit, which marks them)
      if (transitKind(kind)) continue;
      // (2.5.0, lane z: the buses' lines – made anew by patch/busedit.h applyBusLines, which marks them)
      if (busKind(kind)) continue;
      // (lane B: a building or road paint deleted – baked things, taken out of the tiles' pictures by masks:
      // editor/tools/baked.h says what became of the operation when its tile comes; until then it is pending)
      // (lane B, R4: and a footpath the map's build drew into the ground – editor/tools/footpath.h)
      if (o.op == "del" && (kind == "building" || kind == "paint" || kind == "path")) continue;
      // (lane B, B1: a building made anew – the same: editor/tools/building.h, when its tile comes)
      if ((o.op == "set" || o.op == "add") && kind == "building") continue;
      // (lane F, B3: a collision shape, and the switch of a wall of the tile's own – by where they are, as the things of
      // the lists; a building's switch is the business of the buildings: editor/tools/collision.h)
      if (kind == "collider" || kind == "wall") {
        if (kind == "wall" ? o.op != "set" : (o.op != "add" && o.op != "set" && o.op != "del")) mark(at, OpState::Unsupported, "this game cannot apply '" + o.op + "' to '" + kind + "'");
        else if (o.op == "add" && o.v.at("x").isNumber() && o.v.at("z").isNumber()) byTile_[tileOf(o.v.at("x").number, o.v.at("z").number)].push_back(at);
        else if (o.op == "add") mark(at, OpState::Unsupported, "a new thing without a place");
        else if (kind == "wall" && !o.t.tile.empty()) byTile_[o.t.tile].push_back(at);
        else if (o.t.at.size() >= 2) byTile_[tileOf(o.t.at[0], o.t.at[1])].push_back(at);
        else mark(at, OpState::Orphaned, "its target has no place");
        continue;
      }
      const bool list = kind == "sign" || kind == "object" || kind == "tree" || kind == "parked";
      const bool net = kind == "edge" || kind == "node" || kind == "signal";
      if (list && (o.op == "set" || o.op == "del")) {
        if (o.t.at.size() >= 2) byTile_[tileOf(o.t.at[0], o.t.at[1])].push_back(at);
        else if (!o.t.tile.empty()) byTile_[o.t.tile].push_back(at);
        else mark(at, OpState::Orphaned, "its target has no place");
      } else if (list && o.op == "add") {
        if (o.v.at("x").isNumber() && o.v.at("z").isNumber()) byTile_[tileOf(o.v.at("x").number, o.v.at("z").number)].push_back(at);
        else mark(at, OpState::Unsupported, "a new thing without a place");
      } else if (net && o.op == "set") {
        net_.push_back(at);
      } else if ((kind == "edge" && (o.op == "del" || o.op == "geom" || o.op == "split" || (o.op == "add" && o.t.empty()))) || (kind == "node" && (o.op == "join" || o.op == "weld")) ||
                 (kind == "signal" && o.op == "add" && o.t.empty())) {
        // (lane A, R2: the network's structure – patch/netops.h)
        net_.push_back(at);
      } else {
        mark(at, OpState::Unsupported, "this game cannot apply '" + o.op + "' to '" + kind + "'");
      }
    }
  }
  // --- 2.6 lane g --- (the fillings that were not taken away again go to their tiles, in the order of the operations
  //     – before the later operations of those tiles: a thing of a filling changed afterwards is found)
  for (const auto& [del, p] : goneFills) {
    bool found = false;
    for (auto it = fills.begin(); it != fills.end(); ++it) {
      const PatchDoc& d = *patches[static_cast<size_t>(it->first.patch)].doc;
      const Op& o = d.ops[static_cast<size_t>(it->first.op)];
      if (o.id.empty() || d.id + ":" + o.id != p) continue;
      mark(it->first, OpState::Obsolete, "deleted again");
      fills.erase(it);
      found = true;
      break;
    }
    mark(del, found ? OpState::Applied : OpState::Orphaned, found ? "" : "no such filling");
  }
  for (const auto& [at, keys] : fills)
    for (const std::string& key : keys) {
      std::vector<At>& list = byTile_[key];
      const auto before = std::find_if(list.begin(), list.end(), [&](const At& a) { return a.patch > at.patch || (a.patch == at.patch && a.op > at.op); });
      list.insert(before, at);
    }
  // --- 2.6 lane g: end ---
  // (lane C, S7) the areas that were deleted are out of the list; a `del` that finds its area is applied
  for (const auto& [del, p] : goneAreas) {
    bool found = false;
    for (size_t i = 0; i < areas_.size(); i++) {
      const At& a = areas_[i];
      const PatchDoc& d = *patches[static_cast<size_t>(a.patch)].doc;
      const Op& o = d.ops[static_cast<size_t>(a.op)];
      if (o.id.empty() || d.id + ":" + o.id != p) continue;
      mark(a, OpState::Obsolete, "deleted again");
      areas_.erase(areas_.begin() + static_cast<long>(i));
      found = true;
      break;
    }
    mark(del, found ? OpState::Applied : OpState::Orphaned, found ? "" : "no such area");
  }
  // (lane H, N7) the world rules: in the order of the operations, without those a later `del` takes away; an area named
  // as the place of a rule is looked for among the areas in force
  {
    std::unordered_set<std::string> gone;
    for (const At& at : rulesAt) {
      const PatchDoc& d = *patches[static_cast<size_t>(at.patch)].doc;
      const Op& o = d.ops[static_cast<size_t>(at.op)];
      if (o.op != "del") continue;
      bool found = false;
      for (const At& r : rulesAt) {
        const PatchDoc& rd = *patches[static_cast<size_t>(r.patch)].doc;
        const Op& ro = rd.ops[static_cast<size_t>(r.op)];
        if (ro.op == "rule" && !ro.id.empty() && rd.id + ":" + ro.id == o.t.p && (r.patch < at.patch || (r.patch == at.patch && r.op < at.op))) found = true;
      }
      mark(at, found ? OpState::Applied : OpState::Orphaned, found ? "" : "no such rule");
      if (found) gone.insert(o.t.p);
    }
    for (const At& at : rulesAt) {
      const Loaded& l = patches[static_cast<size_t>(at.patch)];
      const Op& o = l.doc->ops[static_cast<size_t>(at.op)];
      if (o.op != "rule") continue;
      const std::string p = o.id.empty() ? std::string() : l.doc->id + ":" + o.id;
      const RuleDef* def = ruleDef(o.k);
      if (!def) {
        mark(at, OpState::Unsupported, "this game does not know the rule '" + o.k + "'");
        continue;
      }
      if (!o.v.isNumber() || !(o.v.number >= def->min && o.v.number <= def->max)) {
        mark(at, OpState::Unsupported, "a value the rule '" + o.k + "' cannot have");
        continue;
      }
      if (!p.empty() && gone.count(p)) {
        mark(at, OpState::Obsolete, "taken away again");
        continue;
      }
      WorldRule r;
      r.p = p;
      r.key = o.k;
      r.v = o.v.number;
      r.in = scopeFrom(o.more.at("in"));
      r.mine = l.mine;
      if (!r.in.area.empty()) {
        for (const At& a : areas_) {
          const PatchDoc& ad = *patches[static_cast<size_t>(a.patch)].doc;
          const Op& ao = ad.ops[static_cast<size_t>(a.op)];
          if (!ao.id.empty() && ad.id + ":" + ao.id == r.in.area) r.in.ring = ao.p;
        }
        if (r.in.ring.size() < 6) {
          mark(at, OpState::Orphaned, "the area it holds in is not there");
          continue;
        }
      }
      mark(at, OpState::Applied);
      rules_.list.push_back(std::move(r));
    }
  }
  // … and an area all of whose rules are asked for by place (patch/arearules.h) is in force as it stands
  for (const At& a : areas_) {
    const Op& o = patches[static_cast<size_t>(a.patch)].doc->ops[static_cast<size_t>(a.op)];
    if (o.p.size() < 6 || !o.rule.isObject() || o.rule.object.empty()) continue;
    bool byPlace = true;
    for (const auto& m : o.rule.object) byPlace = byPlace && (m.first == "traffic" || m.first == "people");
    if (byPlace) mark(a, OpState::Applied);
  }
}

// --- the tiles' lists ---------------------------------------------------------------------------------

namespace {

/** Where in a list the thing a ref names is (-1: nowhere, -2: it could be more than one). */
template <class List>
long findThing(const List& l, const Ref& t, bool byNumber, int32_t made, const std::string& key) {
  if (!t.p.empty()) {
    for (size_t i = 0; i < l.size(); i++)
      if (l.ed(i) == made) return static_cast<long>(i);
    return -1;
  }
  if (byNumber && t.n >= 0 && t.tile == key) {
    for (size_t i = 0; i < l.size(); i++)
      if (l.ed(i) == t.n) return static_cast<long>(i);
  }
  if (t.at.size() < 2) return -1;
  const auto nearest = [&](double within, bool sameCode, double& second) {
    long best = -1;
    double bestD = INF;
    second = INF;
    for (size_t i = 0; i < l.size(); i++) {
      if (sameCode && !t.code.empty() && l.code(i) != t.code) continue;
      const double d = std::hypot(l.x(i) - t.at[0], l.z(i) - t.at[1]);
      if (d > within) continue;
      if (d < bestD) {
        second = bestD;
        best = static_cast<long>(i);
        bestD = d;
      } else if (d < second) {
        second = d;
      }
    }
    return std::pair<long, double>(best, bestD);
  };
  double second = INF;
  const auto [i, d] = nearest(List::NEAR, true, second);
  if (i >= 0) return second - d < 0.05 ? -2 : i;
  // (a sign whose plates were changed by somebody else: the only post near the place)
  if (t.k == "sign") {
    const auto [j, dj] = nearest(5.0, false, second);
    (void)dj;
    if (j >= 0) return second == INF ? j : -2;
  }
  return -1;
}

}  // namespace

void PatchSet::applyLists(const std::string& key, double cx, double cz, double size, std::vector<SignPost>& signs, std::vector<TileObject>& objects, std::vector<float>& trees,
                          std::vector<int32_t>& treeIds, const std::function<double(double x, double z)>& ground, std::vector<ParkedCar>* cars, std::vector<int32_t>* carIds) {
  index();
  for (size_t i = 0; i < signs.size(); i++) signs[i].ed = static_cast<int32_t>(i);
  for (size_t i = 0; i < objects.size(); i++) objects[i].ed = static_cast<int32_t>(i);
  treeIds.resize(trees.size() / 5);
  for (size_t i = 0; i < treeIds.size(); i++) treeIds[i] = static_cast<int32_t>(i);
  std::vector<ParkedCar> noCars;
  std::vector<int32_t> noCarIds;
  if (!cars || !carIds) {
    cars = &noCars;
    carIds = &noCarIds;
  }
  carIds->resize(cars->size());
  for (size_t i = 0; i < carIds->size(); i++) (*carIds)[i] = static_cast<int32_t>(i);
  // (lane B: the posts the game adds itself come before the operations – they can be changed like the tile's own)
  if (gameSigns) gameSigns(key, signs);
  // (lane H, N7: the street lamps where a world rule says another spacing – before the operations, which may change them)
  if (rulesWorld && !rules_.empty())
    if (const World* w = rulesWorld()) {
      relayLamps(rules_, *w, netBase, cx, cz, size, objects);
      relaySigns(rules_, *w, signs);  // (2.6 lane x: the posts' height where a world rule says one)
    }
  // --- 2.6.x roads --- (the trees at wood edges where a world rule says another share of them)
  if (tileCover_ && !rules_.empty()) relayWoodEdges(rules_, tileCover_, cx, cz, size, trees, treeIds, ground);
  // --- roads: end ---
  // --- 2.6 lane s --- (the cars of the roads' parking strips patches changed: the map's own of such a strip go, the strip's come)
  if (stripCars && (!netBase.empty() || !netGone.empty())) stripCars(cx, cz, size, signs, objects, *cars, *carIds);
  // --- 2.6 lane s: end ---
  // --- 2.6 lane n --- (the lamps of the roads whose "lit" patches changed; the trees of the verges, medians, build-outs and bulbs of the roads they changed)
  if (streetThings && (!netBase.empty() || !streetBase.empty())) streetThings(cx, cz, size, objects, trees, treeIds);
  // --- lane n: end ---
  // (lane F, B3: what the patches say of the tile's collisions is made anew with its lists)
  TileCollision& coll = coll_[key];
  coll = TileCollision();
  // (lane C, S7) "no trees here": the trees of the tile that stand in such an area go (those a patch plants afterwards stay)
  for (const At& at : areas_) {
    const Op& o = patches[static_cast<size_t>(at.patch)].doc->ops[static_cast<size_t>(at.op)];
    // --- 2.6 fix: a parking area is free of the map's trees and bushes too, as a road is (the look check saw a bush in a field) ---
    if (o.p.size() < 6 || !o.rule.isObject() || !((o.rule.at("trees").isNumber() && o.rule.at("trees").number == 0) || isParking(o.rule))) continue;
    double x0 = INF, z0 = INF, x1 = -INF, z1 = -INF;
    for (size_t i = 0; i + 1 < o.p.size(); i += 2) {
      x0 = std::min(x0, o.p[i]);
      x1 = std::max(x1, o.p[i]);
      z0 = std::min(z0, o.p[i + 1]);
      z1 = std::max(z1, o.p[i + 1]);
    }
    if (x1 < cx - size / 2 || x0 > cx + size / 2 || z1 < cz - size / 2 || z0 > cz + size / 2) continue;
    for (size_t i = treeIds.size(); i-- > 0;) {
      const double x = trees[i * 5], z = trees[i * 5 + 2];
      if (x < x0 || x > x1 || z < z0 || z > z1 || !pointInRing(x, z, o.p)) continue;
      trees.erase(trees.begin() + static_cast<long>(i * 5), trees.begin() + static_cast<long>(i * 5 + 5));
      treeIds.erase(treeIds.begin() + static_cast<long>(i));
    }
    mark(at, OpState::Applied);
  }
  const auto found = byTile_.find(key);
  const auto inside = [&](double x, double z) { return x >= cx - size / 2 && x < cx + size / 2 && z >= cz - size / 2 && z < cz + size / 2; };
  Signs signList{signs};
  Objects objectList{objects};
  Trees treeList{trees, treeIds};
  Cars carList{*cars, *carIds};
  // (lane F, B3: `off` – the things of that list without collision)
  const auto one = [&](auto& list, const At& at, const PatchDoc& d, const Op& o, std::unordered_set<int32_t>* off) {
    if (o.op == "add") {
      Json rec = o.v;
      if (!rec.at("y").isNumber() && ground) {
        const double y = ground(rec.at("x").number, rec.at("z").number);
        if (y == y) rec.set("y", Json(std::round(y * 100) / 100));
      }
      // (lane F, B3: a thing made without collision – a copy of one that had none)
      const bool noColl = rec.at("col").isNumber() && rec.at("col").number == 0;
      if (rec.isObject()) rec.object.erase("col");
      const int32_t ed = o.id.empty() ? ED_UNKNOWN : edOf(d.id + ":" + o.id);
      list.push(rec, ed);
      if (off && noColl) off->insert(ed);
      mark(at, OpState::Applied);
      return;
    }
    const long i = findThing(list, o.t, onBase(d), o.t.p.empty() ? ED_UNKNOWN : edOf(o.t.p), key);
    if (i < 0) {
      mark(at, OpState::Orphaned, i == -2 ? "more than one thing there could be meant" : "nothing like it is there");
      return;
    }
    // (lane C, S5: what the target is on this map – for whoever writes the patch's refs anew)
    if (resolvedHook() && o.t.p.empty() && list.ed(static_cast<size_t>(i)) >= 0) {
      Ref now;
      now.k = o.t.k;
      now.tile = key;
      now.n = list.ed(static_cast<size_t>(i));
      now.at = {round2(list.x(static_cast<size_t>(i))), round2(list.z(static_cast<size_t>(i)))};
      now.code = list.code(static_cast<size_t>(i));
      resolvedHook()(d, static_cast<size_t>(at.op), now);
    }
    if (o.op == "del" || o.op == "hide") {
      list.erase(static_cast<size_t>(i));
      mark(at, OpState::Applied);
      return;
    }
    // (lane F, B3: the switch of its collision is no member of its record – kept beside the list)
    Op rest;
    const Op* use = &o;
    if (o.v.isObject() && o.v.at("col").isNumber()) {
      const int32_t ed = list.ed(static_cast<size_t>(i));
      const bool on = o.v.at("col").number != 0;
      const bool was = !(off && off->count(ed));
      if (off) {
        if (on) off->erase(ed);
        else off->insert(ed);
      }
      if (collisionOnly(o.v)) {
        mark(at, !off ? OpState::Unsupported : was == on ? OpState::Obsolete : OpState::Applied, !off ? "no collision of its own" : "");
        return;
      }
      rest = o;
      rest.v.object.erase("col");
      if (rest.was.isObject()) rest.was.object.erase("col");
      use = &rest;
    }
    Json rec = list.json(static_cast<size_t>(i));
    const double x0 = rec.at("x").number, z0 = rec.at("z").number;
    std::string why;
    const OpState s = setMembers(rec, *use, why);
    const double x1 = rec.at("x").number, z1 = rec.at("z").number;
    if (!inside(x1, z1)) {
      // (a thing moved into another tile is a `del` here and an `add` there: the editor writes it so)
      mark(at, OpState::Unsupported, "moved out of its tile – to be written as del + add");
      return;
    }
    if ((x1 != x0 || z1 != z0) && ground && !(use->v.isObject() && use->v.at("y").isNumber())) {
      const double y = ground(x1, z1);
      if (y == y) rec.set("y", Json(std::round(y * 100) / 100));
    }
    if (s != OpState::Obsolete) list.put(static_cast<size_t>(i), rec);
    mark(at, s, why);
  };
  // --- 2.6.13 / 2.7.0 lane trees: a thing an area's rule "treeModel" makes ("<patch>:<area>#…") – the rule makes its
  //     things after the operations below (patch/treemodel.h), so what is done to one of them is done after the rule.
  //     If that area rule was deleted later ("All back to the stock tree"), any earlier per-tree `del <area>#…` or
  //     `add tree (back: <area>)` becomes Obsolete so no duplicate stock tree or Orphaned op is left behind. ---
  std::unordered_set<std::string> activeTreeAreas;
  for (const At& at : areas_) {
    const PatchDoc& d = *patches[static_cast<size_t>(at.patch)].doc;
    const Op& o = d.ops[static_cast<size_t>(at.op)];
    if (o.p.size() >= 6 && o.rule.isObject() && o.rule.at("treeModel").isObject())
      activeTreeAreas.insert(o.id.empty() ? d.id : d.id + ":" + o.id);
  }
  const auto ruleMade = [&](const Ref& t, std::string* areaOut = nullptr) {
    if (t.p.empty() || t.k != "object") return false;
    const size_t colon = t.p.rfind(':');
    const size_t hash = colon == std::string::npos ? std::string::npos : t.p.find('#', colon);
    if (hash == std::string::npos) return false;
    const Loaded* l = byId(t.p.substr(0, colon));
    if (!l) return false;
    const std::string id = t.p.substr(colon + 1, hash - colon - 1);
    for (const Op& a : l->doc->ops)
      if (a.op == "area" && a.id == id && a.rule.at("treeModel").isObject()) {
        if (areaOut) *areaOut = t.p.substr(0, hash);
        return true;
      }
    return false;
  };
  std::vector<At> afterRules;
  // --- lane trees: end ---
  // (a copy of the places: `mark` and `edOf` do not touch the index, but the list is short and this is plain)
  const std::vector<At> ops = found != byTile_.end() ? found->second : std::vector<At>();
  for (const At& at : ops) {
    const PatchDoc& d = *patches[static_cast<size_t>(at.patch)].doc;
    const Op& o = d.ops[static_cast<size_t>(at.op)];
    const std::string& kind = !o.t.empty() ? o.t.k : o.k;
    if (o.op == "add" && kind == "tree" && o.v.at("back").isString()) {
      const std::string& from = o.v.at("back").str;
      if (from != "one" && !activeTreeAreas.count(from)) {
        mark(at, OpState::Obsolete, "the tree rule it undid is gone");
        continue;
      }
    }
    std::string areaId;
    if (o.op != "add" && ruleMade(o.t, &areaId)) {
      if (!activeTreeAreas.count(areaId)) {
        mark(at, OpState::Obsolete, "the tree rule is gone");
        continue;
      }
      afterRules.push_back(at);  // (2.6.13 lane trees)
      continue;
    }
    // --- 2.6 lane g --- (a filling: its things, those of them that stand in this tile – patch/fillset.h)
    if (o.op == "fill") {
      FillSet f;
      if (!fillFrom(o, f)) continue;
      const std::string p = d.id + ":" + o.id;
      const std::vector<TileObject> things = expandFill(f, p, ground);
      for (size_t i = 0; i < things.size(); i++) {
        if (!inside(things[i].x, things[i].z)) continue;
        objects.push_back(things[i]);
        objects.back().ed = o.id.empty() ? ED_UNKNOWN : edOf(p + "#" + std::to_string(i));
      }
      mark(at, things.empty() ? OpState::Obsolete : OpState::Applied, things.empty() ? "nothing of it fits" : "");
      continue;
    }
    // --- 2.6 lane g: end ---
    if (kind == "sign") one(signList, at, d, o, &coll.signs);
    else if (kind == "object") one(objectList, at, d, o, &coll.objects);
    else if (kind == "parked") one(carList, at, d, o, &coll.cars);
    // --- lane F (B3): collision shapes; the tile's walls switched off or on (found where the walls are known) ---
    else if (kind == "collider") {
      if (o.op == "add") {
        CollShape sh;
        sh.p = d.id + ":" + o.id;
        shapeFrom(o.v, sh);
        if (!o.v.at("y").isNumber() && ground) {
          const double y = ground(sh.x, sh.z);
          sh.y = y == y ? std::round(y * 100) / 100 : 0;
        }
        coll.shapes.push_back(std::move(sh));
        mark(at, OpState::Applied);
        continue;
      }
      const auto it = std::find_if(coll.shapes.begin(), coll.shapes.end(), [&](const CollShape& sh) { return !o.t.p.empty() && sh.p == o.t.p; });
      if (it == coll.shapes.end()) {
        mark(at, OpState::Orphaned, "no such collision shape");
        continue;
      }
      if (o.op == "del") {
        coll.shapes.erase(it);
        mark(at, OpState::Applied);
        continue;
      }
      Json rec = shapeRecord(*it);
      std::string why;
      const OpState s = setMembers(rec, o, why);
      CollShape moved = *it;
      shapeFrom(rec, moved);
      if (!inside(moved.x, moved.z)) {
        mark(at, OpState::Unsupported, "moved out of its tile – to be written as del + add");
        continue;
      }
      if ((moved.x != it->x || moved.z != it->z) && ground && !(o.v.isObject() && o.v.at("y").isNumber())) {
        const double y = ground(moved.x, moved.z);
        if (y == y) moved.y = std::round(y * 100) / 100;
      }
      *it = std::move(moved);
      mark(at, s, why);
    } else if (kind == "wall") {
      if (!o.v.isObject() || !o.v.at("col").isNumber()) {
        mark(at, OpState::Unsupported, "a wall has nothing to change but its collision");
        continue;
      }
      coll.walls.push_back(TileCollision::Wall{o.t, o.v.at("col").number != 0, at.patch, at.op});
      mark(at, OpState::Applied);
    }
    // --- lane F (B3): end ---
    else one(treeList, at, d, o, &coll.trees);
  }
  // --- 2.6.13 lane trees --- (areas whose rule "treeModel" makes the map's trees of a kind models – patch/treemodel.h:
  //  after the operations – a tree one deleted (replaced by itself) is gone, one changed is made a model as it is now
  //  –, then what the operations do to those models; a tree a patch planted stays a tree, except one "Back to the
  //  stock tree" put back (its `add` says `back`: "one", or the area whose model it was – not made one by that area))
  {
    std::vector<At> treeRules;
    for (const At& at : areas_) {
      const Op& o = patches[static_cast<size_t>(at.patch)].doc->ops[static_cast<size_t>(at.op)];
      if (o.p.size() >= 6 && o.rule.isObject() && o.rule.at("treeModel").isObject()) treeRules.push_back(at);
    }
    if (!treeRules.empty() && !treeIds.empty()) {
      std::unordered_map<int32_t, std::pair<std::string, std::string>> back;
      for (const At& at : ops) {
        const PatchDoc& d = *patches[static_cast<size_t>(at.patch)].doc;
        const Op& o = d.ops[static_cast<size_t>(at.op)];
        if (o.op == "add" && o.k == "tree" && !o.id.empty() && o.v.at("back").isString()) back[edOf(d.id + ":" + o.id)] = {o.v.at("back").str, d.id + "/" + o.id};
      }
      // (the latest area first: what a later one says of a tree wins)
      for (size_t r = treeRules.size(); r-- > 0;) {
        const At& at = treeRules[r];
        const PatchDoc& d = *patches[static_cast<size_t>(at.patch)].doc;
        const Op& o = d.ops[static_cast<size_t>(at.op)];
        TreeModelRule rule;
        if (!treeRuleFrom(o.rule.at("treeModel"), rule)) {
          mark(at, OpState::Unsupported, "a tree model rule without models");
          continue;
        }
        double x0 = INF, z0 = INF, x1 = -INF, z1 = -INF;
        for (size_t i = 0; i + 1 < o.p.size(); i += 2) {
          x0 = std::min(x0, o.p[i]);
          x1 = std::max(x1, o.p[i]);
          z0 = std::min(z0, o.p[i + 1]);
          z1 = std::max(z1, o.p[i + 1]);
        }
        if (x1 < cx - size / 2 || x0 > cx + size / 2 || z1 < cz - size / 2 || z0 > cz + size / 2) continue;
        const std::string self = o.id.empty() ? d.id : d.id + ":" + o.id;
        const std::string made = self + "#" + key + ".";
        for (size_t i = treeIds.size(); i-- > 0;) {
          const int32_t ed = treeIds[i];
          const auto b = back.find(ed);
          if (ed <= -2 && (b == back.end() || b->second.first == self)) continue;
          const int kind = static_cast<int>(trees[i * 5 + 4]);
          if (kind < 0 || kind >= TREE_KINDS || (rule.kind >= 0 && kind != rule.kind)) continue;
          const double x = trees[i * 5], z = trees[i * 5 + 2];
          if (x < x0 || x > x1 || z < z0 || z > z1 || !pointInRing(x, z, o.p)) continue;
          TileObject t = treeModelObject(rule, x, trees[i * 5 + 1], z, trees[i * 5 + 3], kind, stockTreeYaw(i, kind));
          t.ed = edOf(made + (ed >= 0 ? std::to_string(ed) : ed <= -2 ? b->second.second : "u" + std::to_string(i)));
          objects.push_back(std::move(t));
          trees.erase(trees.begin() + static_cast<long>(i * 5), trees.begin() + static_cast<long>(i * 5 + 5));
          treeIds.erase(treeIds.begin() + static_cast<long>(i));
        }
        mark(at, OpState::Applied);
      }
    }
  }
  for (const At& at : afterRules) {
    const PatchDoc& d = *patches[static_cast<size_t>(at.patch)].doc;
    one(objectList, at, d, d.ops[static_cast<size_t>(at.op)], &coll.objects);
  }
  // --- lane trees: end ---
  // --- 2.6 lane s: a shape put round a thing of this tile's lists follows it – moved and turned as the thing was
  //     since the shape's place was said (CollShape::ofAt); a thing that is not found leaves its shape where it is ---
  for (CollShape& sh : coll.shapes) {
    if (sh.ofAt.size() < 3 || !sh.of.isObject()) continue;
    const Ref r = refFromJson(sh.of);
    const size_t colon = sh.p.rfind(':');
    const Loaded* made = colon == std::string::npos ? nullptr : byId(sh.p.substr(0, colon));
    if (!made) continue;
    const bool byNumber = onBase(*made->doc);
    const int32_t ed = r.p.empty() ? ED_UNKNOWN : edOf(r.p);
    double x = 0, z = 0, yaw = 0;
    bool have = false;
    const auto pose = [&](const auto& list) {
      const long i = findThing(list, r, byNumber, ed, key);
      if (i < 0) return;
      const Json rec = list.json(static_cast<size_t>(i));
      x = rec.at("x").asNum();
      z = rec.at("z").asNum();
      yaw = rec.at("yaw").isNumber() ? rec.at("yaw").number : 0;
      have = true;
    };
    if (r.k == "sign") pose(signList);
    else if (r.k == "object") pose(objectList);
    else if (r.k == "parked") pose(carList);
    else if (r.k == "tree") pose(treeList);
    if (!have) continue;
    const double a = yaw - sh.ofAt[2];
    const double dx = sh.x - sh.ofAt[0], dz = sh.z - sh.ofAt[1];
    // (yaw: 0 north, + to the left – what stood ahead of the thing stands ahead of it still)
    const double nx = x + dx * std::cos(a) + dz * std::sin(a), nz = z - dx * std::sin(a) + dz * std::cos(a);
    if (std::abs(nx - sh.x) < 0.02 && std::abs(nz - sh.z) < 0.02 && std::abs(a) < 1e-3) continue;
    if (!inside(nx, nz)) continue;
    sh.x = round2(nx);
    sh.z = round2(nz);
    sh.yaw += a;
    if (ground) {
      const double y = ground(sh.x, sh.z);
      if (y == y) sh.y = round2(y);
    }
  }
  // --- 2.6 lane s: end ---
}

// --- lane F (B3): collision ---------------------------------------------------------------------------------

Json shapeRecord(const CollShape& s) {
  Json j = Json::makeObject();
  j.set("x", Json(round2(s.x)));
  j.set("y", Json(round2(s.y)));
  j.set("z", Json(round2(s.z)));
  j.set("yaw", Json(std::round(s.yaw * 10000) / 10000));
  j.set("shape", Json(s.cyl ? "cyl" : "box"));
  j.set("w", Json(round2(s.w)));
  j.set("l", Json(round2(s.l)));
  j.set("h", Json(round2(s.h)));
  if (std::abs(s.up) >= 0.005) j.set("up", Json(round2(s.up)));  // (2.6 lane s)
  if (!s.of.isNull()) j.set("of", s.of);
  // (2.6 lane s)
  if (s.ofAt.size() >= 3) {
    Json at = Json::makeArray();
    for (size_t i = 0; i < 3; i++) at.push(Json(s.ofAt[i]));
    j.set("ofAt", at);
  }
  return j;
}

void shapeFrom(const Json& v, CollShape& into) {
  if (!v.isObject()) return;
  const auto num = [&](const char* k, double& to, double lo, double hi) {
    if (v.at(k).isNumber() && v.at(k).number == v.at(k).number) to = std::clamp(v.at(k).number, lo, hi);
  };
  num("x", into.x, -1e7, 1e7);
  num("y", into.y, -1e4, 1e4);
  num("z", into.z, -1e7, 1e7);
  num("yaw", into.yaw, -100, 100);
  // (no smaller than a post, no larger than a house)
  num("w", into.w, 0.05, 100);
  num("l", into.l, 0.05, 100);
  num("h", into.h, 0.1, 50);
  num("up", into.up, 0, 60);  // (2.6 lane s)
  // (2.6 lane s)
  if (const Json& at = v.at("ofAt"); at.isArray() && at.array.size() >= 3 && at.array[0].isNumber() && at.array[1].isNumber() && at.array[2].isNumber())
    into.ofAt = {at.array[0].number, at.array[1].number, at.array[2].number};
  else if (v.object.count("ofAt")) into.ofAt.clear();
  if (v.at("shape").isString()) into.cyl = v.at("shape").str == "cyl";
  if (v.object.count("of")) into.of = v.at("of");
}

bool collisionOnly(const Json& v) { return v.isObject() && v.object.size() == 1 && v.at("col").isNumber(); }

const TileCollision* PatchSet::collision(const std::string& key) const {
  const auto it = coll_.find(key);
  return it == coll_.end() || it->second.empty() ? nullptr : &it->second;
}
// --- lane F (B3): end ---

void PatchSet::applyTile(UnpackedTile& tile) {
  const TileHeader& h = tile.header;
  const std::string key = tileKey(h.ix, h.iz);
  index();
  SectionArray* trees = tile.get("trees");
  // (a tile without trees gets a list of them when a patch plants one)
  if (!trees && byTile_.count(key)) trees = &tile.makeTrees();
  std::vector<float> none;
  const SectionArray* hgt = tile.get("hgt");
  const bool plain = hgt && hgt->type == SectionType::U16 && h.terrainN > 1 && hgt->u16.size() >= static_cast<size_t>(h.terrainN) * static_cast<size_t>(h.terrainN);
  const auto ground = [&](double x, double z) { return plain ? tileGround(h, hgt->u16, x, z) : JS_NAN; };
  applyHeights(tile, key, trees ? &trees->f32 : nullptr);  // (lane C, R5: before the lists – what a patch puts there stands on the new ground)
  // --- 2.6.x roads --- (the tile's cover as its file has it – areas' covers come after the lists – for the wood edges)
  {
    const SectionArray* cv = tile.get("cov");
    const size_t cn = h.coverN > 0 ? static_cast<size_t>(h.coverN) : 0;
    if (cv && cn > 0 && cv->type == SectionType::U8 && cv->u8.size() >= cn * cn) {
      const size_t from = cv->u8.size() >= 2 * cn * cn ? cn * cn : 0;
      const double x0 = h.cx - h.size / 2, z0 = h.cz - h.size / 2, size = h.size;
      tileCover_ = [cv, cn, from, x0, z0, size](double x, double z) -> int {
        const double fx = (x - x0) / size * static_cast<double>(cn), fz = (z - z0) / size * static_cast<double>(cn);
        if (!(fx >= 0 && fz >= 0 && fx < static_cast<double>(cn) && fz < static_cast<double>(cn))) return -1;
        return cv->u8[from + static_cast<size_t>(fz) * cn + static_cast<size_t>(fx)];
      };
    }
  }
  applyLists(key, h.cx, h.cz, h.size, tile.header.signs, tile.header.objects, trees ? trees->f32 : none, tile.treeIds, ground, &tile.parkedCars(), &tile.carIds);
  tileCover_ = nullptr;
  // --- roads: end ---
  // --- lane B (R4): parking areas – the cars in their bays, the signs of disabled and bus bays (patch/parking.h) ---
  for (const At& at : areas_) {
    const PatchDoc& d = *patches[static_cast<size_t>(at.patch)].doc;
    const Op& o = d.ops[static_cast<size_t>(at.op)];
    if (o.p.size() < 6 || !isParking(o.rule)) continue;
    // (2.6 fix: its cars not in the map's cars, trees, bushes or things – nor in each other)
    if (parkingIntoTile(o.id.empty() ? d.id : d.id + ":" + o.id, o.p, o.rule.at("parking"), h.cx, h.cz, h.size, tile.parkedCars(), tile.carIds, tile.header.signs, ground, trees ? &trees->f32 : nullptr,
                        &tile.header.objects))
      mark(at, OpState::Applied);
  }
  // --- lane B (R4): end ---
  // (lane C, S7) the ground's cover in areas that say so ("cover": "bare" – no grass –, "paved", "meadow" …): the
  // cells of the tile's raster whose middle lies in such an area get that class.  The terrain's picture, the blades
  // of grass and whoever asks what the ground is are made from the raster when the tile is built, so nothing else is
  // to be done at load.  The raster as the file has it is kept behind the cells – a second raster in the same
  // section (and the same for the edges' section) –, so that a tile can be made anew when the areas change
  // (TileManager::retile hands the same sections in again).
  SectionArray* cov = tile.get("cov");
  const size_t cells = h.coverN > 0 ? static_cast<size_t>(h.coverN) * static_cast<size_t>(h.coverN) : 0;
  if (cov && cells > 0 && cov->type == SectionType::U8 && cov->u8.size() >= cells) {
    SectionArray* edge = tile.get("cedge");
    if (edge && (edge->type != SectionType::U8 || edge->u8.size() < cells)) edge = nullptr;
    const auto back = [&](std::vector<uint8_t>& c) {
      if (c.size() >= 2 * cells) std::copy(c.begin() + static_cast<long>(cells), c.begin() + static_cast<long>(2 * cells), c.begin());
    };
    const auto keep = [&](std::vector<uint8_t>& c) {
      if (c.size() >= 2 * cells) return;
      const std::vector<uint8_t> file(c.begin(), c.begin() + static_cast<long>(cells));
      c.resize(cells);
      c.insert(c.end(), file.begin(), file.end());
    };
    back(cov->u8);
    if (edge) back(edge->u8);
    bool changed = false;
    const double half = h.size / 2, cell = h.size / h.coverN;
    for (const At& at : areas_) {
      const Op& o = patches[static_cast<size_t>(at.patch)].doc->ops[static_cast<size_t>(at.op)];
      // (lane B, R4: a parking area is asphalt unless it says otherwise)
      if (o.p.size() < 6 || !o.rule.isObject() || !(o.rule.at("cover").isString() || isParking(o.rule))) continue;
      const int cls = coverClass(o.rule.at("cover").isString() ? o.rule.at("cover").str : std::string("asphalt"));
      if (cls < 0) continue;
      double x0 = INF, z0 = INF, x1 = -INF, z1 = -INF;
      for (size_t i = 0; i + 1 < o.p.size(); i += 2) {
        x0 = std::min(x0, o.p[i]);
        x1 = std::max(x1, o.p[i]);
        z0 = std::min(z0, o.p[i + 1]);
        z1 = std::max(z1, o.p[i + 1]);
      }
      if (x1 < h.cx - half || x0 > h.cx + half || z1 < h.cz - half || z0 > h.cz + half) continue;
      const int i0 = std::max(0, static_cast<int>(std::floor((x0 - (h.cx - half)) / cell))), i1 = std::min(h.coverN - 1, static_cast<int>(std::floor((x1 - (h.cx - half)) / cell)));
      const int j0 = std::max(0, static_cast<int>(std::floor((z0 - (h.cz - half)) / cell))), j1 = std::min(h.coverN - 1, static_cast<int>(std::floor((z1 - (h.cz - half)) / cell)));
      for (int j = j0; j <= j1; j++) {
        for (int i = i0; i <= i1; i++) {
          const double x = h.cx - half + (i + 0.5) * cell, z = h.cz - half + (j + 0.5) * cell;
          if (!pointInRing(x, z, o.p)) continue;
          const size_t c = static_cast<size_t>(j) * static_cast<size_t>(h.coverN) + static_cast<size_t>(i);
          if (cov->u8[c] == cls) continue;
          if (!changed) {
            keep(cov->u8);
            if (edge) keep(edge->u8);
            changed = true;
          }
          cov->u8[c] = static_cast<uint8_t>(cls);
          // (no smooth edge is known for a cell that was made another class)
          if (edge) edge->u8[c] = 0;
        }
      }
      mark(at, OpState::Applied);
    }
    if (!changed) {
      // (as the file has it again: the copy behind the cells is not needed)
      if (cov->u8.size() > cells) cov->u8.resize(cells);
      if (edge && edge->u8.size() > cells) edge->u8.resize(cells);
    }
  }
}

// --- lane C (R5): the terrain's heights (patch/terrain.h) ---

void PatchSet::applyHeights(UnpackedTile& tile, const std::string& key, std::vector<float>* trees) {
  SectionArray* hgt = tile.get("hgt");
  TileHeader& h = tile.header;
  const int n = h.terrainN;
  if (!hgt || hgt->type != SectionType::U16 || n < 2 || !(h.terrainScale > 0)) return;
  const size_t cells = static_cast<size_t>(n) * static_cast<size_t>(n);
  if (hgt->u16.size() < cells) return;
  std::vector<uint16_t>& g = hgt->u16;
  // the heights as the file has them back first: they lie behind the grid, and behind them how many steps the
  // grid's lowest height was moved down to hold heights below the file's lowest
  if (g.size() >= 2 * cells + 1) {
    const int down = g[2 * cells];
    std::copy(g.begin() + static_cast<long>(cells), g.begin() + static_cast<long>(2 * cells), g.begin());
    h.terrainMin += down * h.terrainScale;
    g.resize(cells);
  }
  const auto ops = raster_.find(key);
  if (ops == raster_.end()) return;
  std::vector<float> d(cells, 0.0f);
  for (const At& at : ops->second) {
    HeightPatch p;
    if (!heightOf(patches[static_cast<size_t>(at.patch)].doc->ops[static_cast<size_t>(at.op)], p)) continue;
    addHeights(p, n, d);
    mark(at, OpState::Applied);
  }
  bool any = false;
  for (float v : d) any = any || std::abs(v) >= 0.005f;
  if (!any) return;
  // what stands on the terrain goes up or down with it – not what stands on something else (a pavement, a bridge, a
  // roof: a sign on the pavement beside a road whose ground is sunk stays on the pavement)
  const auto file = [&](double x, double z) { return tileGround(h, g, x, z); };
  const auto by = [&](double x, double z) { return patch::gridHeight(d, n, h.cx, h.cz, h.size, x, z); };
  const auto lift = [&](double x, double& y, double z) {
    const double ground = file(x, z);
    if (ground == ground && std::abs(y - ground) < 0.06) y += by(x, z);
  };
  for (SignPost& s : h.signs) lift(s.x, s.y, s.z);
  for (TileObject& o : h.objects) lift(o.x, o.y, o.z);
  if (trees)
    for (size_t i = 0; i + 4 < trees->size(); i += 5) {
      double y = (*trees)[i + 1];
      lift((*trees)[i], y, (*trees)[i + 2]);
      (*trees)[i + 1] = static_cast<float>(y);
    }
  for (ParkedCar& c : tile.parkedCars()) lift(c.x, c.y, c.z);
  // the new heights: the grid's lowest height moved down by whole steps where a height lies below it
  std::vector<double> m(cells);
  double lowest = 0;
  for (size_t i = 0; i < cells; i++) {
    m[i] = h.terrainMin + g[i] * h.terrainScale + d[i];
    lowest = i == 0 ? m[i] : std::min(lowest, m[i]);
  }
  const int down = lowest < h.terrainMin ? std::min(65535, static_cast<int>(std::ceil((h.terrainMin - lowest) / h.terrainScale - 1e-9))) : 0;
  const std::vector<uint16_t> kept(g.begin(), g.end());
  h.terrainMin -= down * h.terrainScale;
  for (size_t i = 0; i < cells; i++) g[i] = static_cast<uint16_t>(std::clamp(std::lround((m[i] - h.terrainMin) / h.terrainScale), 0L, 65535L));
  g.insert(g.end(), kept.begin(), kept.end());
  g.push_back(static_cast<uint16_t>(down));
}

// --- lane C (R5): end ---

// --- the road network -----------------------------------------------------------------------------------

void PatchSet::applyNet(WorldChunkJson& chunk, const std::string& key) {
  index();
  // (lane H, N7: the world rules first – the usual values of the map; what a patch says of a road itself comes after them)
  std::vector<int> late;
  applyRulesNet(rules_, chunk, netBase, netTouched, &taperSeen_, &late);
  applyNetOps(chunk, key);
  // (the roads tapered here whose other chunk may be in the world already: their records as they are now)
  for (int id : late)
    for (const auto& [eid, rec] : chunk.edges)
      if (eid == id) taperLate[id] = rec;
}

void PatchSet::applyNetOps(WorldChunkJson& chunk, const std::string& key) {
  if (net_.empty() && areas_.empty()) return;
  // the chunk's square (known with its key): a target that belongs here and is not here is missing
  double bx0 = -INF, bz0 = -INF, bx1 = INF, bz1 = INF;
  const size_t bar = key.find('_');
  const bool boxed = bar != std::string::npos;
  if (boxed) {
    const int cx = std::atoi(key.substr(0, bar).c_str());
    const int cz = std::atoi(key.substr(bar + 1).c_str());
    bx0 = gridStart(cx, CHUNK);
    bz0 = gridStart(cz, CHUNK);
    bx1 = gridStart(cx + 1, CHUNK);
    bz1 = gridStart(cz + 1, CHUNK);
  }
  const auto here = [&](double x, double z) { return boxed && x >= bx0 && x < bx1 && z >= bz0 && z < bz1; };
  // (lane A, R2: the records as structural operations change them – where each road and junction is in the lists)
  NetEdit ne(chunk, key, &netBase, firstEdge >= 0 ? firstEdge : std::numeric_limits<int>::max());
  // (the centre lines are unpacked only for the roads somebody asks about)
  std::unordered_map<size_t, std::vector<double>> lines;
  const auto line = [&](size_t i) -> const std::vector<double>& {
    auto it = lines.find(i);
    if (it == lines.end()) it = lines.emplace(i, lineOf(chunk.edges[i].second)).first;
    return it->second;
  };
  const auto osmOfNode = [&](int id) -> int64_t {
    const long i = ne.nodeIndex(id);
    return i < 0 ? 0 : chunk.nodes[static_cast<size_t>(i)].second.o;
  };

  const auto findEdge = [&](const Ref& t, bool byNumber) -> long {
    // (lane A, R2: a road a patch made – by the patch's name for it)
    if (!t.p.empty()) {
      const int id = madeNet("edge", t.p);
      return id < 0 ? -1 : ne.edgeIndex(id);
    }
    if (byNumber && t.n >= 0) return ne.edgeIndex(t.n);
    // how well a road fits the anchors (INF: not at all)
    const auto fit = [&](size_t i) {
      if (t.at.size() < 2) return INF;
      const std::vector<double>& p = line(i);
      double sum = 0;
      for (size_t k = 0; k + 1 < t.at.size(); k += 2) {
        const double d = lineDistance(p, t.at[k], t.at[k + 1]);
        if (d > 8) return INF;
        sum += d;
      }
      if (t.len > 0) {
        const double len = lineLength(p);
        if (std::abs(len - t.len) > 0.25 * t.len + 1) return INF;
      }
      return sum;
    };
    if (!t.osm.empty() && t.osm[0] != 0) {
      std::vector<size_t> ways;
      for (size_t i = 0; i < chunk.edges.size(); i++) {
        if (ne.edgeDead(i)) continue;
        const EdgeJson& e = chunk.edges[i].second;
        if (e.o != t.osm[0]) continue;
        // (an end whose junction is in another chunk is not known here: it does not speak against the road)
        const int64_t a = osmOfNode(e.a), b = osmOfNode(e.b);
        if (t.osm.size() >= 3 && ((a && t.osm[1] && a != t.osm[1]) || (b && t.osm[2] && b != t.osm[2]))) continue;
        ways.push_back(i);
      }
      if (ways.size() == 1 && (t.at.size() < 2 || fit(ways[0]) < INF || t.osm.size() < 3 || (osmOfNode(chunk.edges[ways[0]].second.a) && osmOfNode(chunk.edges[ways[0]].second.b))))
        return static_cast<long>(ways[0]);
      if (ways.size() > 1) {
        long best = -1;
        double bestFit = INF;
        for (size_t i : ways) {
          const double f = fit(i);
          if (f < bestFit) {
            bestFit = f;
            best = static_cast<long>(i);
          }
        }
        if (best >= 0) return best;
      }
      // (the way is not here – or was cut differently: by its place)
    }
    if (t.at.size() < 2) return -1;
    long best = -1;
    double bestFit = INF, second = INF;
    for (size_t i = 0; i < chunk.edges.size(); i++) {
      if (ne.edgeDead(i)) continue;
      const EdgeJson& e = chunk.edges[i].second;
      if (t.cls >= 0 && std::abs(e.c - t.cls) > 2) continue;
      // (far from the first anchor: no need to unpack its line – its ends say so; roads are not longer than a chunk)
      const double f = fit(i);
      if (f < bestFit) {
        second = bestFit;
        bestFit = f;
        best = static_cast<long>(i);
      } else if (f < second) {
        second = f;
      }
    }
    // (another road fits nearly as well – within a metre at each anchor: which one is meant cannot be said)
    if (best >= 0 && second - bestFit < 3.0) return -2;
    return best;
  };

  for (const At& at : net_) {
    const PatchDoc& d = *patches[static_cast<size_t>(at.patch)].doc;
    const Op& o = d.ops[static_cast<size_t>(at.op)];
    const Ref& t = o.t;
    const bool byNumber = onBase(d);
    // where the target is, roughly: the middle of its anchors
    double mx = JS_NAN, mz = JS_NAN;
    if (t.at.size() >= 2) {
      const size_t mid = (t.at.size() / 2 / 2) * 2;
      mx = t.at[mid];
      mz = t.at[mid + 1];
    }
    // (not near this chunk at all: its roads reach at most a chunk's side beyond it)
    if (boxed && mx == mx && (mx < bx0 - CHUNK || mx > bx1 + CHUNK || mz < bz0 - CHUNK || mz > bz1 + CHUNK)) continue;
    // --- lane A (R2): a junction by its number – also where its record is not in this chunk, but roads to it are ---
    const auto nodeOf = [&](const Ref& r) -> int {
      if (!r.p.empty()) return madeNet("node", r.p);
      if (onBase(d) && r.n >= 0) return r.n;
      if (!r.osm.empty() && r.osm[0] != 0)
        for (size_t k = 0; k < chunk.nodes.size(); k++)
          if (!ne.nodeDead(k) && chunk.nodes[k].second.o == r.osm[0]) return chunk.nodes[k].first;
      if (r.at.size() >= 2) {
        double best = 6;
        int id = -1;
        for (size_t k = 0; k < chunk.nodes.size(); k++) {
          if (ne.nodeDead(k)) continue;
          const NodeJson& n = chunk.nodes[k].second;
          const double dist = std::hypot(n.x - r.at[0], n.z - r.at[1]);
          if (dist <= best) {
            best = dist;
            id = chunk.nodes[k].first;
          }
        }
        return id;
      }
      return -1;
    };
    if (o.op != "set") {
      const auto edgeOf = [&](const Ref& r) -> int {
        const long i = findEdge(r, byNumber);
        return i >= 0 ? chunk.edges[static_cast<size_t>(i)].first : static_cast<int>(i);
      };
      applyStructure(ne, at, d, o, here(mx, mz), edgeOf, nodeOf);
      lines.clear();
      continue;
    }
    // --- lane A (R2): end ---
    std::string why;
    if (t.k == "edge") {
      const long i = findEdge(t, byNumber);
      if (i < 0) {
        if (here(mx, mz)) mark(at, OpState::Orphaned, i == -2 ? "more than one road there could be meant" : "no such road is there");
        continue;
      }
      EdgeJson& e = chunk.edges[static_cast<size_t>(i)].second;
      // (lane C, S5: the road as this map has it – its number, its way and end nodes, three places along it)
      if (resolvedHook()) {
        Ref now;
        now.k = "edge";
        now.n = chunk.edges[static_cast<size_t>(i)].first;
        now.osm = {e.o, osmOfNode(e.a), osmOfNode(e.b)};
        const std::vector<double>& p = line(static_cast<size_t>(i));
        for (double share : {0.25, 0.5, 0.75}) {
          double px = 0, pz = 0;
          lineAt(p, share, px, pz);
          now.at.push_back(round2(px));
          now.at.push_back(round2(pz));
        }
        now.len = round2(lineLength(p));
        now.cls = e.c;
        now.name = e.n;
        resolvedHook()(d, static_cast<size_t>(at.op), now);
      }
      Json rec = recordJson(e);
      const OpState s = setMembers(rec, o, why);
      if (s != OpState::Obsolete && o.v.isObject() && !netBase.count(chunk.edges[static_cast<size_t>(i)].first)) {
        // (R1: its record as the map has it, before the first change that shows)
        bool shows = false;
        for (const auto& m : o.v.object) shows = shows || roadMemberShows(m.first);
        if (shows) netBase.emplace(chunk.edges[static_cast<size_t>(i)].first, e);
      }
      // --- 2.6 lane n --- (its record as the map has it, before the first change of its lighting: the lamps follow – editor/tools/streetthings.h)
      if (s != OpState::Obsolete && o.v.isObject() && !streetBase.count(chunk.edges[static_cast<size_t>(i)].first) && (!o.v.at("f").isNull() || !o.v.at("f&16").isNull()))
        streetBase.emplace(chunk.edges[static_cast<size_t>(i)].first, e);
      // --- lane n: end ---
      if (s != OpState::Obsolete) {
        recordFrom(rec, e);
        lines.erase(static_cast<size_t>(i));
        netTouched.insert(chunk.edges[static_cast<size_t>(i)].first);
        // (2.4, lane e: a cut set after a structural change of its junction stays when that junction is made whole)
        ne.keepSet("edge", chunk.edges[static_cast<size_t>(i)].first, o.v);
      }
      mark(at, s, why);
    } else if (t.k == "node") {
      long i = -1;
      // (lane A, R2: one a patch made)
      if (!t.p.empty()) {
        const int id = madeNet("node", t.p);
        i = id < 0 ? -1 : ne.nodeIndex(id);
      } else if (byNumber && t.n >= 0) {
        i = ne.nodeIndex(t.n);
      } else {
        if (!t.osm.empty() && t.osm[0] != 0)
          for (size_t k = 0; k < chunk.nodes.size() && i < 0; k++)
            if (!ne.nodeDead(k) && chunk.nodes[k].second.o == t.osm[0]) i = static_cast<long>(k);
        if (i < 0 && mx == mx) {
          double best = 6;
          for (size_t k = 0; k < chunk.nodes.size(); k++) {
            if (ne.nodeDead(k)) continue;
            const NodeJson& n = chunk.nodes[k].second;
            const double dist = std::hypot(n.x - mx, n.z - mz);
            if (dist <= best) {
              best = dist;
              i = static_cast<long>(k);
            }
          }
        }
      }
      // (lane A, R2: a junction moved – the ends of its roads go with it, also in a chunk without its record)
      const bool moves = o.v.isObject() && (o.v.at("x").isNumber() || o.v.at("z").isNumber());
      if (i < 0) {
        const int id = moves ? nodeOf(t) : -1;
        if (id >= 0 && t.at.size() >= 2) {
          const std::string r = ne.move(id, t.at[0], t.at[1], o.v.at("x").isNumber() ? o.v.at("x").number : t.at[0], o.v.at("y").isNumber() ? o.v.at("y").number : JS_NAN,
                                        o.v.at("z").isNumber() ? o.v.at("z").number : t.at[1]);
          if (r.empty()) {
            lines.clear();
            continue;
          }
          if (r != NetEdit::NOT_HERE) {
            mark(at, OpState::Unsupported, r);
            continue;
          }
        }
        if (here(mx, mz)) mark(at, OpState::Orphaned, "no such junction is there");
        continue;
      }
      NodeJson& n = chunk.nodes[static_cast<size_t>(i)].second;
      const double wasX = n.x, wasZ = n.z;
      if (resolvedHook()) {
        Ref now;
        now.k = "node";
        now.n = chunk.nodes[static_cast<size_t>(i)].first;
        if (n.o) now.osm = {n.o};
        now.at = {round2(n.x), round2(n.z)};
        resolvedHook()(d, static_cast<size_t>(at.op), now);
      }
      Json rec = recordJson(n);
      const OpState s = setMembers(rec, o, why);
      // (lane A, R2: moved – into another chunk it may not go; its roads' ends follow it)
      if (moves && s != OpState::Obsolete) {
        NodeJson moved{};
        recordFrom(rec, moved);
        const std::string r = ne.move(chunk.nodes[static_cast<size_t>(i)].first, wasX, wasZ, moved.x, o.v.at("y").isNumber() ? moved.y : JS_NAN, moved.z);
        if (!r.empty()) {
          mark(at, OpState::Unsupported, r);
          continue;
        }
        lines.clear();
      }
      if (s != OpState::Obsolete) {
        recordFrom(rec, chunk.nodes[static_cast<size_t>(i)].second);
        ne.keepSet("node", chunk.nodes[static_cast<size_t>(i)].first, o.v);
      }
      mark(at, s, why);
    } else {
      long i = -1;
      if (byNumber && t.n >= 0) {
        for (size_t k = 0; k < chunk.signals.size() && i < 0; k++)
          if (chunk.signals[k].first == t.n) i = static_cast<long>(k);
      } else if (mx == mx) {
        double best = 15;
        for (size_t k = 0; k < chunk.signals.size(); k++) {
          const SignalControllerJson& c = chunk.signals[k].second;
          const double dist = std::hypot(c.x - mx, c.z - mz);
          if (dist <= best) {
            best = dist;
            i = static_cast<long>(k);
          }
        }
      }
      if (i < 0) {
        if (here(mx, mz)) mark(at, OpState::Orphaned, "no such traffic lights are there");
        continue;
      }
      SignalControllerJson& c = chunk.signals[static_cast<size_t>(i)].second;
      if (resolvedHook()) {
        Ref now;
        now.k = "signal";
        now.n = chunk.signals[static_cast<size_t>(i)].first;
        now.at = {round2(c.x), round2(c.z)};
        resolvedHook()(d, static_cast<size_t>(at.op), now);
      }
      Json rec = recordJson(c);
      const OpState s = setMembers(rec, o, why);
      if (s != OpState::Obsolete) recordFrom(rec, c);
      mark(at, s, why);
    }
  }

  // areas with rules that are attributes of roads: every road whose middle lies in one
  for (const At& at : areas_) {
    const Op& o = patches[static_cast<size_t>(at.patch)].doc->ops[static_cast<size_t>(at.op)];
    if (o.p.size() < 6 || !o.rule.isObject()) {
      mark(at, OpState::Unsupported, "an area without an outline or a rule");
      continue;
    }
    double x0 = INF, z0 = INF, x1 = -INF, z1 = -INF;
    for (size_t i = 0; i + 1 < o.p.size(); i += 2) {
      x0 = std::min(x0, o.p[i]);
      x1 = std::max(x1, o.p[i]);
      z0 = std::min(z0, o.p[i + 1]);
      z1 = std::max(z1, o.p[i + 1]);
    }
    if (boxed && (x1 < bx0 - CHUNK || x0 > bx1 + CHUNK || z1 < bz0 - CHUNK || z0 > bz1 + CHUNK)) continue;
    const Json& r = o.rule;
    bool known = false;
    for (const char* name : {"zone", "limit", "urban", "lit", "access", "no", "roadworks", "out", "trees", "traffic", "people", "cover", "parking", "treeModel"}) known = known || !r.at(name).isNull();
    // --- 2.6 lane t --- (a picture on the ground's surfaces: drawn by the tiles – render/tiles.h setSurfaces; nothing of the roads' records)
    known = known || r.at("tex").isObject();
    // --- lane t: end ---
    if (!known) {
      mark(at, OpState::Unsupported, "this game knows none of the area's rules");
      continue;
    }
    bool any = false;
    for (size_t i = 0; i < chunk.edges.size(); i++) {
      if (ne.edgeDead(i)) continue;
      EdgeJson& e = chunk.edges[i].second;
      double mx = 0, mz = 0;
      const std::vector<double>& p = line(i);
      if (p.size() < 3) continue;
      // (the first point decides whether it is worth looking for the middle)
      if (p[0] < x0 - CHUNK || p[0] > x1 + CHUNK || p[2] < z0 - CHUNK || p[2] > z1 + CHUNK) continue;
      lineMiddle(p, mx, mz);
      if (mx < x0 || mx > x1 || mz < z0 || mz > z1 || !pointInRing(mx, mz, o.p)) continue;
      any = true;
      netTouched.insert(chunk.edges[i].first);
      if (r.at("zone").isNumber()) {
        e.z = static_cast<int>(r.at("zone").number);
        if (e.z > 0) e.mf = e.mb = e.z;
      }
      if (r.at("limit").isNumber()) e.mf = e.mb = r.at("limit").number;
      const auto flag = [&](const char* name, int bit) {
        const Json& v = r.at(name);
        if (v.isNull()) return;
        const bool on = v.isBool() ? v.boolean : v.asNum() != 0;
        e.f = on ? (e.f | bit) : (e.f & ~bit);
      };
      // --- 2.6 lane n --- (the road as the map has it, before an area says whether it is lit: its lamps follow)
      if (!r.at("lit").isNull() && !streetBase.count(chunk.edges[i].first)) streetBase.emplace(chunk.edges[i].first, e);
      // --- lane n: end ---
      flag("urban", EF_URBAN);
      flag("lit", EF_LIT);
      if (r.at("access").isNumber()) e.ac = static_cast<int>(r.at("access").number);
      // (lane C, S7: who may not use the roads of the area – NoUse bits, on top of what a road says itself)
      if (r.at("no").isNumber()) e.no |= static_cast<int>(r.at("no").number);
      // (… and how often they have road works – unless a road says so itself)
      if (r.at("roadworks").isNumber() && e.rw == 1) e.rw = r.at("roadworks").number;
    }
    // (lane C, S7) the lights in the area are out of order as often as the area says – unless a light says so itself
    if (r.at("out").isNumber()) {
      for (auto& entry : chunk.signals) {
        SignalControllerJson& c = entry.second;
        if (c.out || c.x < x0 || c.x > x1 || c.z < z0 || c.z > z1 || !pointInRing(c.x, c.z, o.p)) continue;
        c.out = r.at("out").number;
        any = true;
      }
    }
    if (any) mark(at, OpState::Applied);
    // --- 2.6 lane t --- (a picture on the ground needs nothing of the roads: it is in force wherever its tiles are)
    if (!any && r.at("tex").isObject()) mark(at, OpState::Applied);
    // --- lane t: end ---
    if (!any && r.at("treeModel").isObject()) mark(at, OpState::Applied);  // (2.6.13 lane trees: the tiles' trees, nothing of the roads)
  }
  // (lane A, R2) the junctions whose roads changed made whole again, what is not of this chunk out; what changed told
  ne.finish();
  for (const int id : ne.touchedEdges) netTouched.insert(id);
  for (const auto& [id, rec] : ne.goneBase)
    if (firstEdge < 0 || id < firstEdge) netGone.emplace(id, rec);
}

// --- lane H (N7): the world rules in force ---

// --- 2.6 lane n ---
void PatchSet::eachHeights(const std::function<void(const HeightPatch& p)>& each) {
  index();
  // (in the order of the patches and of their operations)
  for (const Loaded& l : patches) {
    if (!l.doc) continue;
    for (const Op& o : l.doc->ops) {
      HeightPatch p;
      if (o.op == "raster" && isHeightOp(o) && heightOf(o, p) && !p.empty()) each(p);
    }
  }
}
// --- lane n: end ---

const WorldRules& PatchSet::rules() {
  index();
  return rules_;
}

// --- what is known of it all --------------------------------------------------------------------------

std::vector<Note> PatchSet::notes() const {
  std::vector<Note> out;
  // (lane C, S6: without those a later operation deleted)
  std::vector<std::string> gone;
  for (const Loaded& l : patches)
    for (const Op& o : l.doc->ops)
      if (o.op == "del" && o.t.k == "note" && !o.t.p.empty()) gone.push_back(o.t.p);
  for (const Loaded& l : patches) {
    for (const Op& o : l.doc->ops) {
      if (o.op != "content" || o.k != "note") continue;
      if (!o.id.empty() && std::find(gone.begin(), gone.end(), l.doc->id + ":" + o.id) != gone.end()) continue;
      Note n;
      n.patch = l.doc->id;
      n.id = o.id;
      n.x = o.v.at("x").asNum();
      n.z = o.v.at("z").asNum();
      n.text = o.v.at("text").asStr();
      n.done = o.v.at("done").isBool() && o.v.at("done").boolean;
      // --- 2.6 lane x ---
      n.cat = o.v.at("cat").asStr();
      if (o.v.at("of").isObject()) n.of = o.v.at("of");
      n.own = o.v.at("own").isBool() && o.v.at("own").boolean;
      // --- 2.6 lane x: end ---
      out.push_back(std::move(n));
    }
  }
  return out;
}

int PatchSet::count(OpState s) const {
  int n = 0;
  for (const Loaded& l : patches)
    for (const OpReport& r : l.report)
      if (r.state == s) n++;
  return n;
}

void PatchSet::resetReport() {
  for (Loaded& l : patches) l.report.assign(l.doc->ops.size(), OpReport());
  indexed_ = ~0ull;
}

std::string PatchSet::reportText() const {
  std::string out;
  for (const Loaded& l : patches) {
    int n[6] = {0, 0, 0, 0, 0, 0};
    for (size_t i = 0; i < l.report.size(); i++) {
      const OpReport& r = l.report[i];
      n[static_cast<int>(r.state)]++;
      if (r.state == OpState::Applied || r.state == OpState::Pending) continue;
      const Op& o = l.doc->ops[i];
      const std::string& kind = !o.t.empty() ? o.t.k : o.k;
      out += l.doc->id + " #" + std::to_string(i) + " " + o.op + " " + kind + ": " + opStateName(r.state) + (r.why.empty() ? "" : " – " + r.why) + "\n";
    }
    out += l.doc->id + " \"" + l.doc->title + "\": " + std::to_string(l.report.size()) + " operations";
    for (OpState s : {OpState::Applied, OpState::Obsolete, OpState::Conflict, OpState::Orphaned, OpState::Unsupported, OpState::Pending})
      if (n[static_cast<int>(s)]) out += std::string(", ") + std::to_string(n[static_cast<int>(s)]) + " " + opStateName(s);
    out += "\n";
  }
  return out;
}

}  // namespace fs::patch
