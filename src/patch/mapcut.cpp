// SPDX-License-Identifier: AGPL-3.0-only
// 2.5 (the world editor, G3): maps cut into pieces and put together – see mapcut.h and docs/MAPCUT.md.
#include "patch/mapcut.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iterator>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "core/geom.h"
#include "patch/mapcutlines.h"  // (2.6.x, maps lane: lines over a seam)
#include "patch/netops.h"
#include "spatial/far.h"
#include "world/lanes.h"
#include "world/loader.h"
#include "world/mappart.h"
#include "world/netfile.h"
#include "world/routegraph.h"
#include "world/tilefmt.h"
#include "world/worldjson.h"

namespace fs::patch {

namespace {

// ------------------------------------------------------------------------------------------------ small things

double cutR2(double v) { return std::round(v * 100) / 100; }

int64_t cellKey(int ix, int iz) { return (static_cast<int64_t>(ix) << 32) ^ static_cast<int64_t>(static_cast<uint32_t>(iz)); }

std::string isoNow() {
  const auto now = std::chrono::system_clock::now();
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  const long ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  char buf[96];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
  return buf;
}

/** the centre line in the chunks' short form: whole centimetres, each point as the step from the one before */
void encodeLine(EdgeJson& e, const std::vector<double>& p) {
  std::vector<double> q;
  q.reserve(p.size());
  int64_t px = 0, py = 0, pz = 0;
  for (size_t i = 0; i + 2 < p.size(); i += 3) {
    const int64_t x = std::llround(p[i] * 100), y = std::llround(p[i + 1] * 100), z = std::llround(p[i + 2] * 100);
    q.push_back(static_cast<double>(x - px));
    q.push_back(static_cast<double>(y - py));
    q.push_back(static_cast<double>(z - pz));
    px = x;
    py = y;
    pz = z;
  }
  e.p.clear();
  e.q = std::move(q);
}

Bytes bytesOf(const std::string& s) { return Bytes(s.begin(), s.end()); }

/** the turn from a way arriving in direction (ax, az) into one leaving in (bx, bz) – x east, z south */
int turnOf(double ax, double az, double bx, double bz) {
  const double cross = ax * bz - az * bx;
  const double dot = ax * bx + az * bz;
  const double ang = std::atan2(cross, dot);
  if (std::fabs(ang) < 0.6) return TURN_STRAIGHT;
  if (std::fabs(ang) > 2.8) return TURN_UTURN;
  return ang < 0 ? TURN_LEFT : TURN_RIGHT;
}

// ------------------------------------------------------------------------------------------------ the maps put in

struct CutInfo {
  /** which end went: true – b (the road was kept from a), false – a */
  bool fromA = true;
  /** the share of the road's length that stayed */
  double frac = 1;
};

struct In {
  MapInput in;
  MapIndexJson index;
  GridSet tiles, chunks;
  std::shared_ptr<const NetData> net;
  bool netUsable = false;
  /** what was read of its network: the chunks round the tiles it keeps */
  std::map<int, NodeJson> nodes;
  std::map<int, EdgeJson> edges;
  std::map<int, SignalControllerJson> signals;
  std::unordered_set<int> inside;
  /** what it gives the result (its own numbers; ends of the map made here numbered after its own) */
  std::map<int, NodeJson> keptNodes;
  std::map<int, EdgeJson> keptEdges;
  std::map<int, CutInfo> cuts;
  int nextNode = 0;
  int nextEdge = 0;
  /** its numbers → the result's */
  std::unordered_map<int, int> nodeOut, edgeOut, sigOut;
  int tileCount = 0;
};

// ------------------------------------------------------------------------------------------------ the result's network

struct Turn {
  uint32_t to = 0;
  uint8_t turn = 0;
  uint16_t across = 0;
};

struct OutEdge {
  EdgeJson rec;
  int input = 0;
  /** the planner's values (net.bin.gz) */
  float len = 0;
  uint8_t cls = 0;
  std::array<uint8_t, 2> kind{0, 0};
  std::array<uint8_t, 2> speed{0, 0};
  std::array<std::vector<Turn>, 2> turns;
  /** the course between its ends (x, z, …), absolute */
  std::vector<double> poly;
  bool fromNet = false;
};

struct OutNode {
  NodeJson rec;
  int input = 0;
  bool dead = false;
  bool stitched = false;
};

/** the planner's kind of a way from the road's record (tools/build-graph.ts, as editor/bake.cpp works it out) */
uint8_t kindOfRecord(const EdgeJson& e) {
  int kind = 0;
  if (e.ac == ACCESS_PRIVATE || e.ac == ACCESS_AGRICULTURAL || (e.no & NO_ALL) != 0) kind |= RG_NO_ENTRY;
  if (e.ac == ACCESS_DESTINATION || (e.f & EF_MINOR_SERVICE) != 0) kind |= RG_ACCESS_ONLY;
  const double tier = e.c >= 0 && e.c < 15 ? CLASS_TIER[e.c] : 0;
  if (tier < 2) kind |= RG_MINOR;
  if (e.lw < 2.4) kind |= RG_NARROW;
  if (e.f & EF_URBAN) kind |= RG_URBAN;
  if (e.f & EF_ROUNDABOUT) kind |= RG_ROUNDABOUT;
  return static_cast<uint8_t>(kind);
}

/** a few points of a road's course between its ends (one every 10 m or so), for the planner's drawing */
std::vector<double> coarseInterior(const std::vector<double>& pts) {
  std::vector<double> out;
  const size_t n = pts.size() / 3;
  if (n < 3) return out;
  double lx = pts[0], lz = pts[2];
  for (size_t i = 1; i + 1 < n; i++) {
    const double x = pts[i * 3], z = pts[i * 3 + 2];
    if (std::hypot(x - lx, z - lz) < 10) continue;
    out.push_back(x);
    out.push_back(z);
    lx = x;
    lz = z;
  }
  return out;
}

/** the direction a road leaves junction `n` in (its first metres), x and z */
std::array<double, 2> leaving(const EdgeJson& e, bool atA) {
  const std::vector<double> p = netLine(e);
  const size_t n = p.size() / 3;
  if (n < 2) return {1, 0};
  const size_t i0 = atA ? 0 : n - 1;
  size_t i1 = atA ? 1 : n - 2;
  // (a point some metres away: the first one may lie within the junction)
  for (size_t k = 1; k < n; k++) {
    const size_t j = atA ? k : n - 1 - k;
    i1 = j;
    if (std::hypot(p[j * 3] - p[i0 * 3], p[j * 3 + 2] - p[i0 * 3 + 2]) > 8) break;
  }
  const double dx = p[i1 * 3] - p[i0 * 3], dz = p[i1 * 3 + 2] - p[i0 * 3 + 2];
  const double l = std::hypot(dx, dz);
  return l > 1e-6 ? std::array<double, 2>{dx / l, dz / l} : std::array<double, 2>{1, 0};
}

/** a JSON file of a map (gunzipped), as a document; null value when it is not there or no JSON */
Task<Json> readDoc(std::shared_ptr<MapFiles> files, std::string path) {
  std::optional<Bytes> b = co_await files->bytes(path);
  Json j;
  if (!b || !Json::parse(jsonTextOf(*b), j)) co_return Json();
  co_return j;
}

std::array<double, 2> pointOf(const Json& j) { return {j.at("x").asNum(), j.at("z").asNum()}; }

}  // namespace

// ================================================================================================== the plan

int sideOfLine(const std::vector<double>& line, double x, double z) {
  if (line.size() < 4) return 0;
  double best = 1e300;
  int side = 0;
  for (size_t i = 0; i + 3 < line.size(); i += 2) {
    const double ax = line[i], az = line[i + 1], bx = line[i + 2], bz = line[i + 3];
    const double dx = bx - ax, dz = bz - az;
    const double l2 = dx * dx + dz * dz;
    double t = l2 > 0 ? ((x - ax) * dx + (z - az) * dz) / l2 : 0;
    // (beyond the line's ends it goes on straight: a short line still splits the whole map)
    if (i > 0) t = std::max(t, 0.0);
    if (i + 4 < line.size()) t = std::min(t, 1.0);
    const double px = ax + dx * t, pz = az + dz * t;
    const double d = std::hypot(x - px, z - pz);
    if (d < best) {
      best = d;
      // x east, z south: (dx, dz) turned to its left is (dz, -dx)
      const double c = (x - ax) * dz - (z - az) * dx;
      side = c > 0 ? 1 : c < 0 ? -1 : 0;
    }
  }
  return side;
}

Json planJson(const MapPlan& plan) {
  Json j = Json::makeObject();
  j.set("fsmapplan", 1);
  j.set("op", plan.op);
  if (!plan.name.empty()) j.set("name", plan.name);
  if (!plan.id.empty()) j.set("id", plan.id);
  Json maps = Json::makeArray();
  for (size_t i = 0; i < plan.inputs.size(); i++) {
    Json m = Json::makeObject();
    m.set("id", plan.inputs[i]);
    if (i < plan.paths.size() && !plan.paths[i].empty()) m.set("map", plan.paths[i]);
    maps.push(std::move(m));
  }
  j.set("maps", std::move(maps));
  if (plan.box) {
    Json b = Json::makeArray();
    for (const double v : *plan.box) b.push(v);
    j.set("box", std::move(b));
  }
  if (!plan.tiles.empty()) {
    Json t = Json::makeArray();
    for (const std::string& k : plan.tiles) t.push(k);
    j.set("tiles", std::move(t));
  }
  j.set("keep", plan.keep);
  if (!plan.byHand.empty()) {
    Json h = Json::makeObject();
    for (const auto& [k, v] : plan.byHand) h.set(k, v);
    j.set("byHand", std::move(h));
  }
  if (!plan.lines.empty()) {
    Json ls = Json::makeArray();
    for (const PlanLine& l : plan.lines) {
      Json o = Json::makeObject();
      Json p = Json::makeArray();
      for (const double v : l.p) p.push(cutR2(v));
      o.set("p", std::move(p));
      if (l.left >= 0) o.set("left", l.left);
      if (l.right >= 0) o.set("right", l.right);
      ls.push(std::move(o));
    }
    j.set("lines", std::move(ls));
  }
  if (plan.tol != 1.0) j.set("tol", plan.tol);
  return j;
}

bool parsePlan(const Json& j, MapPlan& out, std::string* why) {
  const auto fail = [&](const char* w) {
    if (why) *why = w;
    return false;
  };
  if (!j.isObject() || j.at("fsmapplan").asNum() != 1) return fail("not a plan of maps (\"fsmapplan\": 1)");
  MapPlan p;
  p.op = j.at("op").asStr();
  if (p.op != "segment" && p.op != "split" && p.op != "combine") return fail("\"op\" is none of segment, split, combine");
  p.name = j.at("name").asStr();
  p.id = j.at("id").asStr();
  for (const Json& m : j.at("maps").array) {
    p.inputs.push_back(m.isString() ? m.str : m.at("id").asStr());
    p.paths.push_back(m.isString() ? std::string() : m.at("map").asStr());
  }
  if (p.inputs.empty()) return fail("no maps");
  if ((p.op == "segment" || p.op == "split") && p.inputs.size() != 1) return fail("a segment or a split is made of one map");
  if (p.op == "combine" && p.inputs.size() < 2) return fail("a combination needs two maps or more");
  const Json& box = j.at("box");
  if (box.isArray() && box.array.size() == 4) p.box = std::array<double, 4>{box.array[0].asNum(), box.array[1].asNum(), box.array[2].asNum(), box.array[3].asNum()};
  for (const Json& t : j.at("tiles").array) p.tiles.push_back(t.asStr());
  if (j.has("keep")) p.keep = j.at("keep").asStr();
  if (p.keep != "first" && p.keep != "newer" && p.keep != "larger") return fail("\"keep\" is none of first, newer, larger");
  for (const auto& [k, v] : j.at("byHand").object) {
    const int i = static_cast<int>(v.asNum());
    if (i >= 0 && static_cast<size_t>(i) < p.inputs.size()) p.byHand[k] = i;
  }
  for (const Json& l : j.at("lines").array) {
    PlanLine pl;
    for (const Json& v : l.at("p").array) pl.p.push_back(v.asNum());
    if (pl.p.size() < 4 || pl.p.size() % 2) return fail("a line of fewer than two points");
    pl.left = l.has("left") ? static_cast<int>(l.at("left").asNum()) : -1;
    pl.right = l.has("right") ? static_cast<int>(l.at("right").asNum()) : -1;
    p.lines.push_back(std::move(pl));
  }
  if (p.op == "split" && (p.lines.empty() || p.lines[0].p.size() < 4)) return fail("a split needs a line");
  if (j.has("tol")) p.tol = std::clamp(j.at("tol").asNum(), 0.01, 20.0);
  out = std::move(p);
  return true;
}

MapPlan splitSide(const MapPlan& plan, int side) {
  MapPlan p = plan;
  p.op = "segment";
  for (PlanLine& l : p.lines) {
    l.left = side == 0 ? 0 : -1;
    l.right = side == 0 ? -1 : 0;
  }
  if (!p.id.empty()) p.id += side == 0 ? "-a" : "-b";
  if (!p.name.empty()) p.name += side == 0 ? " (1)" : " (2)";
  return p;
}

std::vector<std::string> sharedTiles(const GridBits& a, const GridBits& b) {
  const GridSet sa = GridSet::from(a), sb = GridSet::from(b);
  std::vector<std::string> out;
  const int x0 = std::max(sa.x0, sb.x0), x1 = std::min(sa.x0 + sa.w, sb.x0 + sb.w);
  const int z0 = std::max(sa.z0, sb.z0), z1 = std::min(sa.z0 + sa.h, sb.z0 + sb.h);
  for (int z = z0; z < z1; z++)
    for (int x = x0; x < x1; x++)
      if (sa.has(x, z) && sb.has(x, z)) out.push_back(tileKey(x, z));
  return out;
}

// ================================================================================================== the work

Task<MapCutResult> cutMaps(std::vector<MapInput> inputsIn, MapPlan plan, MapCutOptions options) {
  MapCutResult r;
  if (inputsIn.empty()) {
    r.error = "no maps";
    co_return r;
  }
  if (plan.op == "split") {
    r.error = "a split is made one side at a time (splitSide)";
    co_return r;
  }
  const bool segment = plan.op == "segment";
  const std::string generated = options.generated.empty() ? isoNow() : options.generated;
  const size_t N = inputsIn.size();
  std::vector<In> in(N);
  for (size_t i = 0; i < N; i++) {
    in[i].in = inputsIn[i];
    std::optional<MapIndexJson> idx = co_await readJson<MapIndexJson>(inputsIn[i].files, "map.json");
    if (!idx) {
      r.error = inputsIn[i].name + ": no map.json (a map in pieces is needed)";
      co_return r;
    }
    in[i].index = std::move(*idx);
    in[i].tiles = GridSet::from(in[i].index.tiles);
    in[i].chunks = GridSet::from(in[i].index.chunks);
    in[i].tileCount = in[i].tiles.count();
    if (!in[i].index.patches.empty())
      r.notes.push_back(inputsIn[i].name + ": its overlay patches are not carried over – bake them first (fs_bake), then cut the map");
    if (i > 0 && (in[i].index.meta.originE != in[0].index.meta.originE || in[i].index.meta.originN != in[0].index.meta.originN)) {
      r.error = inputsIn[i].name + ": another world frame than " + inputsIn[0].name + " – maps of one frame only";
      co_return r;
    }
  }

  // ---------------------------------------------------------------------------------------------- who owns each tile
  std::unordered_map<int64_t, int> owner;
  std::vector<std::pair<int, int>> ownedTiles;
  {
    std::set<std::pair<int, int>> all;
    for (const In& m : in) {
      for (int z = m.tiles.z0; z < m.tiles.z0 + m.tiles.h; z++)
        for (int x = m.tiles.x0; x < m.tiles.x0 + m.tiles.w; x++)
          if (m.tiles.has(x, z)) all.insert({x, z});
      // (the network may reach where a map has no tile: its chunks count there, within its box)
      const int per = static_cast<int>(CHUNK / TILE);
      for (int cz = m.chunks.z0; cz < m.chunks.z0 + m.chunks.h; cz++)
        for (int cx = m.chunks.x0; cx < m.chunks.x0 + m.chunks.w; cx++)
          if (m.chunks.has(cx, cz))
            for (int k = 0; k < per * per; k++) all.insert({cx * per + k % per, cz * per + k / per});
    }
    const std::set<std::string> listed(plan.tiles.begin(), plan.tiles.end());
    std::vector<int> cands;
    for (const auto& [x, z] : all) {
      const double cx = gridStart(x, TILE) + TILE / 2, cz = gridStart(z, TILE) + TILE / 2;
      cands.clear();
      for (size_t i = 0; i < N; i++) {
        const In& m = in[i];
        const bool covers = m.tiles.has(x, z) || (m.chunks.has(gridIndex(cx, CHUNK), gridIndex(cz, CHUNK)) && cx >= m.index.meta.minX && cx <= m.index.meta.maxX &&
                                                   cz >= m.index.meta.minZ && cz <= m.index.meta.maxZ);
        if (covers) cands.push_back(static_cast<int>(i));
      }
      if (cands.empty()) continue;
      const std::string key = tileKey(x, z);
      if (plan.box && !(cx >= (*plan.box)[0] && cx <= (*plan.box)[2] && cz >= (*plan.box)[1] && cz <= (*plan.box)[3])) continue;
      if (!listed.empty() && !listed.count(key)) continue;
      int o = -1;
      const auto has = [&](int i) { return std::find(cands.begin(), cands.end(), i) != cands.end(); };
      if (const auto h = plan.byHand.find(key); h != plan.byHand.end() && has(h->second)) o = h->second;
      bool lineSaid = false;
      for (const PlanLine& l : plan.lines) {
        if (o >= 0) break;
        const int s = sideOfLine(l.p, cx, cz);
        if (segment) {
          // (a segment's line: the side taken – the other side is not)
          if (l.left >= 0 || l.right >= 0) {
            lineSaid = true;
            if ((s > 0 && l.left >= 0) || (s < 0 && l.right >= 0)) o = 0;
          }
          continue;
        }
        if (s > 0 && l.left >= 0 && has(l.left)) o = l.left;
        if (s < 0 && l.right >= 0 && has(l.right)) o = l.right;
      }
      if (o < 0 && segment) {
        if (lineSaid) continue;
        o = 0;
      }
      if (o < 0) {
        o = cands[0];
        for (const int c : cands) {
          if (plan.keep == "newer" && in[c].index.meta.generated > in[o].index.meta.generated) o = c;
          if (plan.keep == "larger" && in[c].tileCount > in[o].tileCount) o = c;
        }
      }
      owner[cellKey(x, z)] = o;
      ownedTiles.emplace_back(x, z);
    }
  }
  if (ownedTiles.empty()) {
    r.error = "the plan leaves no tile to any map";
    co_return r;
  }
  const auto ownerAt = [&](double x, double z) -> int {
    const auto it = owner.find(cellKey(gridIndex(x, TILE), gridIndex(z, TILE)));
    return it == owner.end() ? -1 : it->second;
  };

  // ---------------------------------------------------------------------------------------------- each map's roads
  for (size_t i = 0; i < N; i++) {
    In& m = in[i];
    const int me = static_cast<int>(i);
    std::set<std::string> keys;
    for (const auto& [x, z] : ownedTiles) {
      if (owner[cellKey(x, z)] != me) continue;
      const int cx = gridIndex(gridStart(x, TILE) + 1, CHUNK), cz = gridIndex(gridStart(z, TILE) + 1, CHUNK);
      if (m.chunks.has(cx, cz)) keys.insert(tileKey(cx, cz));
    }
    int maxNode = -1, maxEdge = -1;
    for (const std::string& key : keys) {
      std::optional<WorldChunkJson> c = co_await readJson<WorldChunkJson>(m.in.files, "w/" + key + ".json.gz");
      if (!c) {
        r.notes.push_back(m.in.name + ": the chunk " + key + " is listed but not there");
        continue;
      }
      for (auto& [id, n] : c->nodes) {
        maxNode = std::max(maxNode, id);
        m.nodes.emplace(id, std::move(n));
      }
      for (auto& [id, e] : c->edges) {
        maxEdge = std::max(maxEdge, id);
        m.edges.emplace(id, std::move(e));
      }
      for (auto& [id, s] : c->signals) m.signals.emplace(id, std::move(s));
    }
    for (const auto& [id, n] : m.nodes)
      if (ownerAt(n.x, n.z) == me) m.inside.insert(id);
    // (the ends made here are numbered after every junction this map has)
    m.nextNode = std::max({maxNode + 1, m.index.nodes, 0});
    m.nextEdge = std::max({maxEdge + 1, m.index.edges, 0});
    // the planner's network: used where it is of these roads (else made from the records)
    if (std::optional<Bytes> nb = co_await m.in.files->bytes("net.bin.gz")) {
      try {
        m.net = std::make_shared<const NetData>(unpackNet(std::move(*nb)));
      } catch (const std::exception& e) {
        r.notes.push_back(m.in.name + ": its net.bin.gz cannot be read (" + e.what() + ") – the planner's network is made from the roads");
      }
    }
  }

  // ---------------------------------------------------------------------------------------------- kept, cut, gone
  for (size_t i = 0; i < N; i++) {
    In& m = in[i];
    const int me = static_cast<int>(i);
    for (const int id : m.inside) m.keptNodes.emplace(id, m.nodes.at(id));
    for (auto& [id, e] : m.edges) {
      const bool inA = m.inside.count(e.a) > 0, inB = m.inside.count(e.b) > 0;
      if (!inA && !inB) continue;
      if (inA && inB) {
        m.keptEdges.emplace(id, e);
        continue;
      }
      // cut where it leaves the tiles of its map: found between two samples, to the millimetre
      const std::vector<double> pts = netLine(e);
      if (pts.size() < 6) continue;
      const Polyline3 pl = makePolyline(pts);
      const double L = pl.len;
      PolySample ps;
      const auto ownedAt = [&](double s) {
        samplePolyline(pl, s, ps);
        return ownerAt(ps.x, ps.z) == me;
      };
      double sb = -1;
      {
        const double step = 5;
        const int n = std::max(1, static_cast<int>(std::ceil(L / step)));
        double prev = inA ? 0 : L;
        for (int k = 1; k <= n; k++) {
          const double s = inA ? std::min(L, k * L / n) : std::max(0.0, L - k * L / n);
          if (!ownedAt(s)) {
            double lo = prev, hi = s;
            for (int it = 0; it < 40; it++) {
              const double mid = (lo + hi) / 2;
              (ownedAt(mid) ? lo : hi) = mid;
            }
            sb = lo;
            break;
          }
          prev = s;
        }
      }
      double s = sb < 0 ? (inA ? L : 0) : inA ? sb - 0.02 : sb + 0.02;
      const int endId = m.nextNode++;
      EdgeJson kept = e;
      NodeJson end;
      end.t = CTRL_MAP_END;
      end.arms = {ArmJson{id, ROLE_NONE, -1, 0}};
      end.fr = {0};
      if (L > 1.6 && s > 0.6 && s < L - 0.6) {
        s = std::clamp(s, 0.6, L - 0.6);
        WorldChunkJson tmp;
        tmp.edges.emplace_back(id, e);
        NetEdit ed(tmp, "", nullptr, INT_MAX);
        const int midId = INT_MAX - 1, otherId = INT_MAX - 2;
        if (!ed.split(id, s, midId, otherId).empty()) continue;
        const NodeJson* mid = ed.node(midId);
        if (!mid) continue;
        end.x = mid->x;
        end.y = mid->y;
        end.z = mid->z;
        kept = inA ? *ed.edge(id) : *ed.edge(otherId);
        m.cuts[id] = CutInfo{inA, L > 0 ? (inA ? s / L : (L - s) / L) : 1};
      } else {
        // (it leaves the map at its very end, or is too short to cut: it is kept whole and ends at its own end)
        const size_t last = pts.size() - 3;
        end.x = cutR2(inA ? pts[last] : pts[0]);
        end.y = cutR2(inA ? pts[last + 1] : pts[1]);
        end.z = cutR2(inA ? pts[last + 2] : pts[2]);
        m.cuts[id] = CutInfo{inA, 1};
      }
      if (inA) {
        kept.b = endId;
        kept.cb = 0;
      } else {
        kept.a = endId;
        kept.ca = 0;
      }
      m.keptEdges.emplace(id, std::move(kept));
      m.keptNodes.emplace(endId, std::move(end));
      r.cut++;
    }
    // the planner's net fits when every road kept is in it with the same ends
    if (m.net) {
      const NetData& net = *m.net;
      bool fits = net.edgeA.size() == net.edgeB.size() && net.edgeLen.size() == net.edgeA.size() && net.wayKind.size() == net.edgeA.size() * 2 &&
                  net.first.size() == net.edgeA.size() * 2 + 1 && net.polyFirst.size() == net.edgeA.size() + 1;
      for (auto it = m.keptEdges.begin(); fits && it != m.keptEdges.end(); ++it) {
        const auto& [id, e] = *it;
        const EdgeJson& orig = m.edges.at(id);
        fits = id >= 0 && static_cast<size_t>(id) < net.edgeA.size() && net.edgeA[static_cast<size_t>(id)] == static_cast<uint32_t>(orig.a) &&
               net.edgeB[static_cast<size_t>(id)] == static_cast<uint32_t>(orig.b);
      }
      m.netUsable = fits;
      if (!fits) r.notes.push_back(m.in.name + ": its net.bin.gz is not of these roads – the planner's network is made from the roads");
    }
  }

  // ---------------------------------------------------------------------------------------------- numbered anew
  std::vector<OutNode> nodes;
  std::vector<OutEdge> edges;
  std::vector<SignalControllerJson> signals;
  for (size_t i = 0; i < N; i++) {
    In& m = in[i];
    for (const auto& [id, n] : m.keptNodes) {
      m.nodeOut[id] = static_cast<int>(nodes.size());
      nodes.push_back(OutNode{n, static_cast<int>(i)});
    }
    for (const auto& [id, e] : m.keptEdges) {
      m.edgeOut[id] = static_cast<int>(edges.size());
      OutEdge oe;
      oe.rec = e;
      oe.input = static_cast<int>(i);
      edges.push_back(std::move(oe));
    }
    std::set<int> used;
    for (const auto& [id, n] : m.keptNodes)
      if (n.sc >= 0) used.insert(n.sc);
    for (const auto& [id, e] : m.keptEdges)
      for (const EdgeCrossingJson& x : e.x)
        if (x.sc) used.insert(*x.sc);
    for (const int s : used) {
      const auto it = m.signals.find(s);
      if (it == m.signals.end()) continue;
      m.sigOut[s] = static_cast<int>(signals.size());
      signals.push_back(it->second);
    }
  }
  const auto mapNode = [&](const In& m, int id) -> int {
    const auto it = m.nodeOut.find(id);
    return it == m.nodeOut.end() ? -1 : it->second;
  };
  const auto mapEdge = [&](const In& m, int id) -> int {
    const auto it = m.edgeOut.find(id);
    return it == m.edgeOut.end() ? -1 : it->second;
  };
  for (OutNode& on : nodes) {
    const In& m = in[static_cast<size_t>(on.input)];
    std::vector<ArmJson> arms;
    std::vector<double> fr;
    for (size_t k = 0; k < on.rec.arms.size(); k++) {
      ArmJson a = on.rec.arms[k];
      a.e = mapEdge(m, a.e);
      if (a.e < 0) continue;
      arms.push_back(std::move(a));
      if (k < on.rec.fr.size()) fr.push_back(on.rec.fr[k]);
    }
    if (arms.size() != on.rec.arms.size()) fr.assign(arms.size(), 0);
    on.rec.arms = std::move(arms);
    on.rec.fr = std::move(fr);
    if (on.rec.sc >= 0) {
      const auto it = m.sigOut.find(on.rec.sc);
      on.rec.sc = it == m.sigOut.end() ? -1 : it->second;
    }
  }
  for (OutEdge& oe : edges) {
    const In& m = in[static_cast<size_t>(oe.input)];
    EdgeJson& e = oe.rec;
    e.a = mapNode(m, e.a);
    e.b = mapNode(m, e.b);
    std::vector<int> bn;
    for (size_t k = 0; k + 1 < e.bn.size(); k += 2) {
      const int via = mapNode(m, e.bn[k]), to = mapEdge(m, e.bn[k + 1]);
      if (via >= 0 && to >= 0) bn.insert(bn.end(), {via, to});
    }
    e.bn = std::move(bn);
    for (EdgeCrossingJson& x : e.x)
      if (x.sc) {
        const auto it = m.sigOut.find(*x.sc);
        if (it == m.sigOut.end()) {
          x.sc.reset();
          x.g.reset();
        } else {
          x.sc = it->second;
        }
      }
  }

  // ---------------------------------------------------------------------------------------------- the planner's values
  for (size_t i = 0; i < N; i++) {
    In& m = in[i];
    if (!m.netUsable) continue;
    const NetData& net = *m.net;
    for (const auto& [id, rec] : m.keptEdges) {
      OutEdge& oe = edges[static_cast<size_t>(m.edgeOut.at(id))];
      const size_t e = static_cast<size_t>(id);
      oe.fromNet = true;
      oe.cls = net.edgeCls[e];
      const auto cut = m.cuts.find(id);
      const double frac = cut == m.cuts.end() ? 1 : cut->second.frac;
      oe.len = static_cast<float>(net.edgeLen[e] * frac);
      // the course: the net's, cut at the same share of its length
      std::vector<double> line = netPolyline(net, id);
      if (cut != m.cuts.end() && line.size() >= 4) {
        std::vector<double> cum{0};
        for (size_t k = 2; k + 1 < line.size(); k += 2) cum.push_back(cum.back() + std::hypot(line[k] - line[k - 2], line[k + 1] - line[k - 1]));
        const double total = cum.back();
        const double at = cut->second.fromA ? total * frac : total * (1 - frac);
        std::vector<double> kept;
        for (size_t k = 0; k < cum.size(); k++) {
          const bool keep = cut->second.fromA ? cum[k] < at - 0.5 : cum[k] > at + 0.5;
          if (keep) kept.insert(kept.end(), {line[k * 2], line[k * 2 + 1]});
        }
        line = std::move(kept);
        // (the ends: the junctions' places, put in when the net is written – only the points between stay)
        if (cut->second.fromA && line.size() >= 2) line.erase(line.begin(), line.begin() + 2);
        else if (!cut->second.fromA && line.size() >= 2) line.resize(line.size() - 2);
        oe.poly = std::move(line);
      } else if (line.size() >= 4) {
        oe.poly.assign(line.begin() + 2, line.end() - 2);
      }
      for (int dir = 0; dir < 2; dir++) {
        const size_t w = e * 2 + static_cast<size_t>(dir);
        oe.kind[static_cast<size_t>(dir)] = net.wayKind[w];
        oe.speed[static_cast<size_t>(dir)] = net.waySpeed[w];
        const bool toCut = cut != m.cuts.end() && (dir == 0) == cut->second.fromA;
        if (toCut) {
          oe.kind[static_cast<size_t>(dir)] |= RG_TO_MAP_END;
          continue;
        }
        for (uint32_t k = net.first[w]; k < net.first[w + 1]; k++) {
          const uint32_t tw = net.to[k];
          const int te = mapEdge(m, static_cast<int>(tw / 2));
          if (te < 0) continue;
          Turn t;
          t.to = static_cast<uint32_t>(te) * 2 + (tw & 1);
          t.turn = k < net.turn.size() ? net.turn[k] : 0;
          t.across = k < net.across.size() ? net.across[k] : 0;
          oe.turns[static_cast<size_t>(dir)].push_back(t);
        }
      }
    }
  }

  // ---------------------------------------------------------------------------------------------- stitched where maps meet
  {
    std::vector<int> ends;
    for (size_t k = 0; k < nodes.size(); k++)
      if (nodes[k].rec.t == CTRL_MAP_END && nodes[k].rec.arms.size() == 1) ends.push_back(static_cast<int>(k));
    const double cell = std::max(plan.tol, 0.5) * 2;
    std::unordered_map<int64_t, std::vector<int>> grid;
    for (const int k : ends) grid[cellKey(static_cast<int>(std::floor(nodes[static_cast<size_t>(k)].rec.x / cell)), static_cast<int>(std::floor(nodes[static_cast<size_t>(k)].rec.z / cell)))].push_back(k);
    struct Pair {
      double d;
      int a, b;
    };
    std::vector<Pair> pairs;
    for (const int a : ends) {
      const OutNode& na = nodes[static_cast<size_t>(a)];
      const EdgeJson& ea = edges[static_cast<size_t>(na.rec.arms[0].e)].rec;
      const int gx = static_cast<int>(std::floor(na.rec.x / cell)), gz = static_cast<int>(std::floor(na.rec.z / cell));
      for (int dz = -1; dz <= 1; dz++)
        for (int dx = -1; dx <= 1; dx++) {
          const auto it = grid.find(cellKey(gx + dx, gz + dz));
          if (it == grid.end()) continue;
          for (const int b : it->second) {
            if (b <= a) continue;
            const OutNode& nb = nodes[static_cast<size_t>(b)];
            if (nb.input == na.input) continue;
            const EdgeJson& eb = edges[static_cast<size_t>(nb.rec.arms[0].e)].rec;
            if (ea.c != eb.c || (ea.o && eb.o && ea.o != eb.o) || ea.ly != eb.ly) continue;
            const double d = std::hypot(na.rec.x - nb.rec.x, na.rec.z - nb.rec.z);
            if (d <= plan.tol) pairs.push_back({d, a, b});
          }
        }
    }
    std::sort(pairs.begin(), pairs.end(), [](const Pair& p, const Pair& q) { return p.d < q.d || (p.d == q.d && (p.a < q.a || (p.a == q.a && p.b < q.b))); });
    std::unordered_set<int> taken;
    for (const Pair& p : pairs) {
      if (taken.count(p.a) || taken.count(p.b)) continue;
      taken.insert(p.a);
      taken.insert(p.b);
      OutNode& na = nodes[static_cast<size_t>(p.a)];
      OutNode& nb = nodes[static_cast<size_t>(p.b)];
      const int eaId = na.rec.arms[0].e, ebId = nb.rec.arms[0].e;
      const double x = cutR2((na.rec.x + nb.rec.x) / 2), y = cutR2((na.rec.y + nb.rec.y) / 2), z = cutR2((na.rec.z + nb.rec.z) / 2);
      // the ends of both roads to the one place, the second road to the first junction
      for (const int eid : {eaId, ebId}) {
        EdgeJson& e = edges[static_cast<size_t>(eid)].rec;
        std::vector<double> pts = netLine(e);
        const bool atA = eid == eaId ? e.a == p.a : e.a == p.b;
        if (pts.size() >= 3) {
          const size_t k = atA ? 0 : pts.size() - 3;
          pts[k] = x;
          pts[k + 1] = y;
          pts[k + 2] = z;
          encodeLine(e, pts);
        }
        if (atA) {
          e.a = p.a;
          e.ca = 0;
        } else {
          e.b = p.a;
          e.cb = 0;
        }
      }
      na.rec.x = x;
      na.rec.y = y;
      na.rec.z = z;
      na.rec.t = CTRL_NONE;
      na.rec.gx = (na.rec.gx + nb.rec.gx) / 2;
      na.rec.gz = (na.rec.gz + nb.rec.gz) / 2;
      na.rec.arms = {ArmJson{eaId, ROLE_NONE, -1, 0}, ArmJson{ebId, ROLE_NONE, -1, 0}};
      na.rec.fr = {0, 0};
      na.rec.o = 0;
      na.stitched = true;
      nb.dead = true;
      // the planner goes on from one into the other
      for (const auto& [from, into] : {std::pair<int, int>{eaId, ebId}, std::pair<int, int>{ebId, eaId}}) {
        OutEdge& f = edges[static_cast<size_t>(from)];
        OutEdge& t = edges[static_cast<size_t>(into)];
        const int fdir = f.rec.b == p.a ? 0 : 1;  // the way of `from` that arrives here
        const int tdir = t.rec.a == p.a ? 0 : 1;  // the way of `into` that leaves here
        f.kind[static_cast<size_t>(fdir)] &= static_cast<uint8_t>(~RG_TO_MAP_END);
        f.turns[static_cast<size_t>(fdir)].clear();
        f.turns[static_cast<size_t>(fdir)].push_back(Turn{static_cast<uint32_t>(into) * 2 + static_cast<uint32_t>(tdir), TURN_STRAIGHT, 0});
      }
      r.stitches.push_back({x, z});
      r.stitched++;
    }
  }

  // ---------------------------------------------------------------------------------------------- made from the roads where no net fits
  for (OutEdge& oe : edges) {
    if (oe.fromNet) continue;
    const EdgeJson& e = oe.rec;
    const Polyline3 pl = makePolyline(netLine(e));
    oe.len = static_cast<float>(pl.len);
    oe.cls = static_cast<uint8_t>(std::clamp(e.c, 0, 255));
    oe.poly = coarseInterior(pl.pts);
    const uint8_t kind = kindOfRecord(e);
    for (int dir = 0; dir < 2; dir++) {
      const int lanes = dir == 0 ? e.lf : e.lb;
      const double max = dir == 0 ? e.mf : e.mb;
      oe.speed[static_cast<size_t>(dir)] = static_cast<uint8_t>(lanes > 0 ? std::min(250.0, max > 0 ? max : 130.0) : 0);
      const int at = dir == 0 ? e.b : e.a;
      const bool end = at >= 0 && nodes[static_cast<size_t>(at)].rec.t == CTRL_MAP_END;
      oe.kind[static_cast<size_t>(dir)] = static_cast<uint8_t>(kind | (end ? RG_TO_MAP_END : 0));
    }
  }
  for (size_t ei = 0; ei < edges.size(); ei++) {
    OutEdge& oe = edges[ei];
    if (oe.fromNet) continue;
    for (int dir = 0; dir < 2; dir++) {
      const int at = dir == 0 ? oe.rec.b : oe.rec.a;
      if (at < 0 || nodes[static_cast<size_t>(at)].stitched || nodes[static_cast<size_t>(at)].rec.t == CTRL_MAP_END) continue;
      const NodeJson& n = nodes[static_cast<size_t>(at)].rec;
      // arriving: the direction the road comes in
      const std::array<double, 2> back = leaving(oe.rec, dir != 0);
      for (const ArmJson& arm : n.arms) {
        const int te = arm.e;
        if (te < 0) continue;
        const EdgeJson& t = edges[static_cast<size_t>(te)].rec;
        const int tdir = t.a == at ? 0 : 1;
        if (static_cast<size_t>(te) == ei && t.a != t.b) {
          // (a U-turn at a junction: only at a dead end)
          if (n.arms.size() > 1) continue;
        }
        if ((tdir == 0 ? t.lf : t.lb) <= 0) continue;
        bool banned = false;
        for (size_t k = 0; k + 1 < oe.rec.bn.size(); k += 2)
          if (oe.rec.bn[k] == at && oe.rec.bn[k + 1] == te) banned = true;
        if (banned) continue;
        const std::array<double, 2> out = leaving(t, tdir == 0);
        oe.turns[static_cast<size_t>(dir)].push_back(Turn{static_cast<uint32_t>(te) * 2 + static_cast<uint32_t>(tdir), static_cast<uint8_t>(turnOf(-back[0], -back[1], out[0], out[1])), 0});
      }
    }
  }

  // ---------------------------------------------------------------------------------------------- the junctions that went taken out
  {
    std::vector<int> renum(nodes.size(), -1);
    std::vector<OutNode> live;
    for (size_t k = 0; k < nodes.size(); k++)
      if (!nodes[k].dead) {
        renum[k] = static_cast<int>(live.size());
        live.push_back(std::move(nodes[k]));
      }
    nodes = std::move(live);
    for (OutEdge& oe : edges) {
      oe.rec.a = renum[static_cast<size_t>(oe.rec.a)];
      oe.rec.b = renum[static_cast<size_t>(oe.rec.b)];
      for (size_t k = 0; k + 1 < oe.rec.bn.size(); k += 2) oe.rec.bn[k] = renum[static_cast<size_t>(oe.rec.bn[k])];
    }
  }
  for (const OutNode& n : nodes)
    if (n.rec.t == CTRL_MAP_END) r.ends++;
  // (every record in the chunks' short form)
  for (OutEdge& oe : edges)
    if (oe.rec.p.size() >= 3) {
      const std::vector<double> p = oe.rec.p;
      encodeLine(oe.rec, p);
    }

  // ---------------------------------------------------------------------------------------------- the chunks
  std::map<std::string, WorldChunkJson> chunks;
  std::vector<std::pair<int, int>> chunkCells;
  {
    std::vector<std::string> keyOfNode(nodes.size());
    for (size_t k = 0; k < nodes.size(); k++) {
      const int cx = gridIndex(nodes[k].rec.x, CHUNK), cz = gridIndex(nodes[k].rec.z, CHUNK);
      keyOfNode[k] = tileKey(cx, cz);
      WorldChunkJson& c = chunks[keyOfNode[k]];
      if (c.nodes.empty()) chunkCells.emplace_back(cx, cz);
      c.nodes.emplace_back(static_cast<int>(k), nodes[k].rec);
    }
    for (size_t k = 0; k < edges.size(); k++) {
      const EdgeJson& e = edges[k].rec;
      const std::string& ka = keyOfNode[static_cast<size_t>(e.a)];
      const std::string& kb = keyOfNode[static_cast<size_t>(e.b)];
      chunks[ka].edges.emplace_back(static_cast<int>(k), e);
      if (kb != ka) chunks[kb].edges.emplace_back(static_cast<int>(k), e);
    }
    for (auto& [key, c] : chunks) {
      std::set<int> sigs;
      for (const auto& [id, n] : c.nodes)
        if (n.sc >= 0) sigs.insert(n.sc);
      for (const auto& [id, e] : c.edges)
        for (const EdgeCrossingJson& x : e.x)
          if (x.sc) sigs.insert(*x.sc);
      for (const int s : sigs)
        if (s >= 0 && static_cast<size_t>(s) < signals.size()) c.signals.emplace_back(s, signals[static_cast<size_t>(s)]);
      r.files["w/" + key + ".json.gz"] = gzipBytes(bytesOf(jsonText(c)));
    }
  }

  // ---------------------------------------------------------------------------------------------- net.bin.gz
  {
    NetData d;
    for (const OutNode& n : nodes) {
      d.nodeX.push_back(static_cast<float>(n.rec.x));
      d.nodeZ.push_back(static_cast<float>(n.rec.z));
    }
    d.first.push_back(0);
    d.polyFirst.push_back(0);
    for (const OutEdge& oe : edges) {
      d.edgeA.push_back(static_cast<uint32_t>(oe.rec.a));
      d.edgeB.push_back(static_cast<uint32_t>(oe.rec.b));
      d.edgeLen.push_back(oe.len);
      d.edgeCls.push_back(oe.cls);
      for (int dir = 0; dir < 2; dir++) {
        d.wayKind.push_back(oe.kind[static_cast<size_t>(dir)]);
        d.waySpeed.push_back(oe.speed[static_cast<size_t>(dir)]);
        for (const Turn& t : oe.turns[static_cast<size_t>(dir)]) {
          d.to.push_back(t.to);
          d.turn.push_back(t.turn);
          d.across.push_back(t.across);
        }
        d.first.push_back(static_cast<uint32_t>(d.to.size()));
      }
      // (steps in quarter metres from the point before, counted from the junction's place as the net holds it; a step
      // too long for 16 bits goes in pieces)
      double qx = static_cast<float>(nodes[static_cast<size_t>(oe.rec.a)].rec.x), qz = static_cast<float>(nodes[static_cast<size_t>(oe.rec.a)].rec.z);
      for (size_t k = 0; k + 1 < oe.poly.size(); k += 2) {
        double dx = std::round((oe.poly[k] - qx) / POLY_UNIT), dz = std::round((oe.poly[k + 1] - qz) / POLY_UNIT);
        while (dx != 0 || dz != 0) {
          const double sx = std::clamp(dx, -32767.0, 32767.0), sz = std::clamp(dz, -32767.0, 32767.0);
          d.poly.push_back(static_cast<int16_t>(sx));
          d.poly.push_back(static_cast<int16_t>(sz));
          qx += sx * POLY_UNIT;
          qz += sz * POLY_UNIT;
          dx -= sx;
          dz -= sz;
        }
      }
      d.polyFirst.push_back(static_cast<uint32_t>(d.poly.size() / 2));
    }
    r.files["net.bin.gz"] = gzipBytes(packNet(d));
  }

  // ---------------------------------------------------------------------------------------------- the tiles
  r.tilesOf.assign(N, 0);
  std::vector<std::pair<int, int>> tilesOut;
  for (const auto& [x, z] : ownedTiles) {
    const int o = owner[cellKey(x, z)];
    In& m = in[static_cast<size_t>(o)];
    if (!m.tiles.has(x, z)) continue;
    const std::string key = tileKey(x, z);
    std::optional<Bytes> b = co_await m.in.files->bytes(tilePath(key));
    if (b) {
      r.files[tilePath(key)] = gzipBytes(*b);
    } else if (options.sharedTiles) {
      r.tilesShared++;
    } else {
      continue;
    }
    tilesOut.emplace_back(x, z);
    r.tilesOf[static_cast<size_t>(o)]++;
  }
  r.tiles = static_cast<int>(tilesOut.size());
  if (!options.sharedTiles && r.tiles == 0) r.notes.push_back("no tile file was found (a region of map-assets? --shared-tiles lists them)");

  // ---------------------------------------------------------------------------------------------- the far view
  {
    std::vector<std::optional<FarGround>> fars(N);
    int cell = 0;
    bool buildings = true, any = false, same = true;
    for (size_t i = 0; i < N; i++) {
      std::optional<Bytes> b = co_await in[i].in.files->bytes("far.bin.gz");
      if (b) fars[i] = parseFar(*b);
      if (!fars[i]) continue;
      if (any && fars[i]->cell != cell) same = false;
      cell = fars[i]->cell;
      any = true;
      if (!fars[i]->buildings) buildings = false;
    }
    if (any && same && cell > 0) {
      double minX = 1e300, minZ = 1e300, maxX = -1e300, maxZ = -1e300, base = 1e300, step = 1e300;
      for (const auto& f : fars) {
        if (!f) continue;
        minX = std::min(minX, static_cast<double>(f->minX));
        minZ = std::min(minZ, static_cast<double>(f->minZ));
        maxX = std::max(maxX, f->minX + static_cast<double>(f->w - 1) * f->cell);
        maxZ = std::max(maxZ, f->minZ + static_cast<double>(f->h - 1) * f->cell);
        base = std::min(base, f->base);
        if (f->step > 0) step = std::min(step, f->step);
      }
      FarGround o;
      o.minX = static_cast<int>(minX);
      o.minZ = static_cast<int>(minZ);
      o.cell = cell;
      o.w = static_cast<int>(std::round((maxX - minX) / cell)) + 1;
      o.h = static_cast<int>(std::round((maxZ - minZ) / cell)) + 1;
      o.base = base;
      o.step = step < 1e300 ? step : 0.1;
      const size_t count = static_cast<size_t>(o.w) * static_cast<size_t>(o.h);
      o.heights.assign(count, static_cast<uint16_t>(FAR_NONE));
      o.cover.assign(count, 0);
      if (buildings) o.buildings = std::vector<uint8_t>(count, 0);
      const auto valueOf = [&](size_t i, double x, double z, double& m, uint8_t& cov, uint8_t& b) {
        const FarGround& f = *fars[i];
        const long ix = std::lround((x - f.minX) / f.cell), iz = std::lround((z - f.minZ) / f.cell);
        if (ix < 0 || iz < 0 || ix >= f.w || iz >= f.h) return false;
        const size_t k = static_cast<size_t>(iz) * static_cast<size_t>(f.w) + static_cast<size_t>(ix);
        if (k >= f.heights.size() || f.heights[k] == FAR_NONE) return false;
        m = f.base + f.heights[k] * f.step;
        cov = k < f.cover.size() ? f.cover[k] : 0;
        b = f.buildings && k < f.buildings->size() ? (*f.buildings)[k] : 0;
        return true;
      };
      for (int iz = 0; iz < o.h; iz++)
        for (int ix = 0; ix < o.w; ix++) {
          const double x = o.minX + static_cast<double>(ix) * cell, z = o.minZ + static_cast<double>(iz) * cell;
          const int own = ownerAt(x, z);
          double m = 0;
          uint8_t cov = 0, b = 0;
          bool got = own >= 0 && fars[static_cast<size_t>(own)] && valueOf(static_cast<size_t>(own), x, z, m, cov, b);
          for (size_t i = 0; !got && i < N; i++)
            if (fars[i]) got = valueOf(i, x, z, m, cov, b);
          if (!got) continue;
          const size_t k = static_cast<size_t>(iz) * static_cast<size_t>(o.w) + static_cast<size_t>(ix);
          o.heights[k] = static_cast<uint16_t>(std::clamp(std::lround((m - o.base) / o.step), 0L, static_cast<long>(FAR_NONE - 1)));
          o.cover[k] = cov;
          if (o.buildings) (*o.buildings)[k] = b;
        }
      r.files["far.bin.gz"] = gzipBytes(packFar(o));
    } else if (any) {
      r.notes.push_back("the far views have different grids: none written");
    }
  }

  // ---------------------------------------------------------------------------------------------- places, start places, the yard
  MapIndexJson index;
  index.version = 2;
  index.meta = in[0].index.meta;
  index.meta.name = !plan.name.empty() ? plan.name : in[0].index.meta.name;
  index.meta.generated = generated;
  index.meta.patched.clear();
  {
    std::set<std::string> attr;
    index.meta.attribution.clear();
    for (const In& m : in)
      for (const std::string& a : m.index.meta.attribution)
        if (attr.insert(a).second) index.meta.attribution.push_back(a);
  }
  for (size_t i = 0; i < N; i++) {
    const int me = static_cast<int>(i);
    for (const PlaceJson& p : in[i].index.places)
      if (ownerAt(p.x, p.z) == me) index.places.push_back(p);
    for (const SpawnJson& s : in[i].index.spawns)
      if (ownerAt(s.x, s.z) == me) index.spawns.push_back(s);
    if (!index.yard && in[i].index.yard && ownerAt(in[i].index.yard->x, in[i].index.yard->z) == me) index.yard = in[i].index.yard;
  }
  {
    double minX = 1e300, minZ = 1e300, maxX = -1e300, maxZ = -1e300;
    for (const auto& [x, z] : ownedTiles) {
      minX = std::min(minX, gridStart(x, TILE));
      minZ = std::min(minZ, gridStart(z, TILE));
      maxX = std::max(maxX, gridStart(x + 1, TILE));
      maxZ = std::max(maxZ, gridStart(z + 1, TILE));
    }
    index.meta.minX = minX;
    index.meta.minZ = minZ;
    index.meta.maxX = maxX;
    index.meta.maxZ = maxZ;
  }
  index.tiles = GridSet::of(tilesOut).toJSON();
  index.chunks = GridSet::of(chunkCells).toJSON();
  index.nodes = static_cast<int>(nodes.size());
  index.edges = static_cast<int>(edges.size());

  // ---------------------------------------------------------------------------------------------- the small files of the region
  const auto filterByPlace = [&](const char* file, const char* list) -> Task<Json> {
    Json out;
    for (size_t i = 0; i < N; i++) {
      Json doc = co_await readDoc(in[i].in.files, file);
      if (!doc.isObject()) continue;
      if (out.isNull()) {
        out = doc;
        out.set(list, Json::makeArray());
      }
      for (Json& e : doc.object[list].array) {
        const auto [x, z] = pointOf(e);
        if (ownerAt(x, z) == static_cast<int>(i)) out.object[list].push(std::move(e));
      }
    }
    co_return out;
  };
  {
    Json a = co_await filterByPlace("addresses.json.gz", "streets");
    if (a.isObject()) r.files["addresses.json.gz"] = gzipBytes(bytesOf(a.stringify()));
    Json air = co_await filterByPlace("air.json.gz", "airfields");
    if (air.isObject()) r.files["air.json.gz"] = gzipBytes(bytesOf(air.stringify()));
    Json sv = co_await filterByPlace("services.json.gz", "sites");
    if (sv.isObject()) {
      sv.set("map", generated);
      r.files["services.json.gz"] = gzipBytes(bytesOf(sv.stringify()));
    }
  }
  // signs with times: the posts by tile, the rules by road
  {
    Json out;
    for (size_t i = 0; i < N; i++) {
      Json doc = co_await readDoc(in[i].in.files, "signs.json.gz");
      if (!doc.isObject()) continue;
      if (doc.at("map").asStr() != in[i].index.meta.generated) {
        r.notes.push_back(in[i].in.name + ": its signs.json.gz is of another build – left out");
        continue;
      }
      if (out.isNull()) {
        out = Json::makeObject();
        out.set("v", 1);
        out.set("map", generated);
        out.set("tiles", Json::makeObject());
        out.set("rules", Json::makeArray());
      }
      for (auto& [key, posts] : doc.object["tiles"].object) {
        const size_t us = key.find('_');
        if (us == std::string::npos) continue;
        const int ix = std::atoi(key.c_str()), iz = std::atoi(key.c_str() + us + 1);
        const auto it = owner.find(cellKey(ix, iz));
        if (it != owner.end() && it->second == static_cast<int>(i)) out.object["tiles"].set(key, std::move(posts));
      }
      for (Json& rule : doc.object["rules"].array) {
        const auto e = in[i].edgeOut.find(static_cast<int>(rule.at("e").asNum()));
        if (e == in[i].edgeOut.end()) continue;
        rule.set("e", e->second);
        out.object["rules"].push(std::move(rule));
      }
    }
    if (out.isObject()) r.files["signs.json.gz"] = gzipBytes(bytesOf(out.stringify()));
  }

  // ---------------------------------------------------------------------------------------------- stops, tracks, lines, timetables
  {
    // stop places: each map's own, where it owns them – numbered anew
    std::vector<std::unordered_map<int, int>> placeOut(N), railOut(N), lineOut(N), busOut(N);
    // --- 2.6.x (maps lane): lines over a seam – the lines shortened to what stays (their stops: old → new), the bus lines
    // put together from two maps' halves (patch/mapcutlines.h) ---
    std::vector<std::unordered_map<int, std::vector<int>>> tramStops(N), busStops(N);
    int tramShort = 0, busShort = 0, busJoined = 0;
    // --- maps lane: end ---
    Json stops;
    std::unordered_map<std::string, int> townAt;
    bool anyStops = false;
    for (size_t i = 0; i < N; i++) {
      Json doc = co_await readDoc(in[i].in.files, "stops.json.gz");
      if (!doc.isObject()) continue;
      if (!anyStops) {
        stops = doc;
        stops.set("towns", Json::makeArray());
        stops.set("places", Json::makeArray());
        stops.set("poles", Json::makeArray());
        stops.set("platforms", Json::makeArray());
        anyStops = true;
      }
      const std::vector<Json>& towns = doc.at("towns").array;
      std::vector<Json>& places = doc.object["places"].array;
      for (size_t k = 0; k < places.size(); k++) {
        Json& p = places[k];
        if (p.array.size() < 5 || ownerAt(p.array[3].asNum(), p.array[4].asNum()) != static_cast<int>(i)) continue;
        const int t = static_cast<int>(p.array[1].asNum());
        const std::string town = t >= 0 && static_cast<size_t>(t) < towns.size() ? towns[static_cast<size_t>(t)].asStr() : std::string();
        auto ti = townAt.find(town);
        if (ti == townAt.end()) {
          ti = townAt.emplace(town, static_cast<int>(stops.at("towns").array.size())).first;
          stops.object["towns"].push(town);
        }
        p.array[1] = Json(ti->second);
        placeOut[i][static_cast<int>(k)] = static_cast<int>(stops.at("places").array.size());
        stops.object["places"].push(std::move(p));
      }
      for (const char* list : {"poles", "platforms"})
        for (Json& p : doc.object[list].array) {
          if (p.array.empty()) continue;
          const auto it = placeOut[i].find(static_cast<int>(p.array[0].asNum()));
          if (it == placeOut[i].end()) continue;
          p.array[0] = Json(it->second);
          stops.object[list].push(std::move(p));
        }
    }
    const int placeCount = anyStops ? static_cast<int>(stops.at("places").array.size()) : 0;
    if (anyStops) r.files["stops.json.gz"] = gzipBytes(bytesOf(stops.stringify()));

    // tracks: each by the map that owns its middle
    Json rails;
    bool anyRails = false;
    for (size_t i = 0; i < N; i++) {
      Json doc = co_await readDoc(in[i].in.files, "rails.json.gz");
      if (!doc.isObject()) continue;
      if (!anyRails) {
        rails = doc;
        rails.set("rails", Json::makeArray());
        anyRails = true;
      }
      std::vector<Json>& list = doc.object["rails"].array;
      for (size_t k = 0; k < list.size(); k++) {
        const std::vector<Json>& p = list[k].at("p").array;
        if (p.size() < 3) continue;
        const size_t mid = (p.size() / 3 / 2) * 3;
        if (ownerAt(p[mid].asNum(), p[mid + 2].asNum()) != static_cast<int>(i)) continue;
        railOut[i][static_cast<int>(k)] = static_cast<int>(rails.at("rails").array.size());
        rails.object["rails"].push(list[k]);
      }
      // (renumbered after all of this map's are in: the joints at their ends)
      std::vector<Json>& outList = rails.object["rails"].array;
      for (const auto& [old, now] : railOut[i]) {
        Json& rj = outList[static_cast<size_t>(now)];
        for (const char* end : {"a", "b"}) {
          Json joints = Json::makeArray();
          for (const Json& v : rj.at(end).array) {
            const int x = static_cast<int>(v.asNum());
            const auto it = railOut[i].find(x / 2);
            if (it != railOut[i].end()) joints.push(it->second * 2 + (x & 1));
          }
          rj.set(end, std::move(joints));
        }
      }
    }
    if (anyRails) r.files["rails.json.gz"] = gzipBytes(bytesOf(rails.stringify()));

    // the trams' lines: those whose every track is kept from one map
    Json lines;
    bool anyLines = false;
    int dropped = 0;
    for (size_t i = 0; i < N; i++) {
      Json doc = co_await readDoc(in[i].in.files, "lines.json.gz");
      if (!doc.isObject()) continue;
      if (!anyLines) {
        lines = doc;
        lines.set("lines", Json::makeArray());
        anyLines = true;
      }
      std::vector<Json>& list = doc.object["lines"].array;
      for (size_t k = 0; k < list.size(); k++) {
        Json& l = list[k];
        const Json whole = l;  // (2.6.x, maps lane: as it was – shortened below if it does not stay whole)
        bool ok = true;
        for (Json& p : l.object["paths"].array) {
          const auto it = p.array.empty() ? railOut[i].end() : railOut[i].find(static_cast<int>(p.array[0].asNum()));
          if (it == railOut[i].end()) {
            ok = false;
            break;
          }
          p.array[0] = Json(it->second);
        }
        for (Json& s : l.object["stops"].array) {
          const auto it = s.array.empty() ? railOut[i].end() : railOut[i].find(static_cast<int>(s.array[0].asNum()));
          if (it == railOut[i].end()) {
            ok = false;
            break;
          }
          s.array[0] = Json(it->second);
        }
        if (!ok) {
          // --- 2.6.x (maps lane): the stretch of it that stays, with two stops or more ---
          l = whole;
          const auto& rails = railOut[i];
          std::optional<std::vector<int>> stopOut = shortenTramLine(l, [&rails](int r) {
            const auto it = rails.find(r);
            return it == rails.end() ? -1 : it->second;
          });
          if (!stopOut) {
            dropped++;
            continue;
          }
          tramStops[i][static_cast<int>(k)] = std::move(*stopOut);
          tramShort++;
          // --- maps lane: end ---
        }
        lineOut[i][static_cast<int>(k)] = static_cast<int>(lines.at("lines").array.size());
        lines.object["lines"].push(std::move(l));
      }
    }
    if (anyLines) r.files["lines.json.gz"] = gzipBytes(bytesOf(lines.stringify()));
    if (dropped) r.notes.push_back(std::to_string(dropped) + " tram line(s) left out: fewer than two of their stops are on tracks kept from one map");
    if (tramShort) r.notes.push_back(std::to_string(tramShort) + " tram line(s) shortened to the stretch of them that stays");

    // the buses' lines: those whose every road is kept from one map (the roads by their new numbers)
    Json buses;
    bool anyBuses = false;
    int busDropped = 0;
    for (size_t i = 0; i < N; i++) {
      Json doc = co_await readDoc(in[i].in.files, "buslines.json.gz");
      if (!doc.isObject()) continue;
      if (doc.at("map").asStr() != in[i].index.meta.generated) {
        r.notes.push_back(in[i].in.name + ": its buslines.json.gz is of another build – left out");
        continue;
      }
      if (!anyBuses) {
        buses = doc;
        buses.set("lines", Json::makeArray());
        anyBuses = true;
      }
      std::vector<Json>& list = doc.object["lines"].array;
      std::vector<int> backOf(list.size(), -1);
      for (size_t k = 0; k < list.size(); k++) {
        Json& l = list[k];
        const Json whole = l;  // (2.6.x, maps lane: as it was)
        std::vector<int> ways;
        bool ok = true;
        long w = 0;
        std::vector<double> neu;
        long prev = 0;
        for (const Json& d : l.at("w").array) {
          w += static_cast<long>(d.asNum());
          const auto it = in[i].edgeOut.find(static_cast<int>(w / 2));
          // (a road that was cut is no longer the whole way the line drives)
          if (it == in[i].edgeOut.end() || in[i].cuts.count(static_cast<int>(w / 2))) {
            ok = false;
            break;
          }
          const long now = static_cast<long>(it->second) * 2 + (w & 1);
          neu.push_back(static_cast<double>(now - prev));
          prev = now;
        }
        std::vector<Json>& st = l.object["st"].array;
        for (size_t s = 0; ok && s + 2 < st.size(); s += 3) {
          const auto it = placeOut[i].find(static_cast<int>(st[s].asNum()));
          if (it == placeOut[i].end()) ok = false;
          else st[s] = Json(it->second);
        }
        if (ok) {
          Json wj = Json::makeArray();
          for (const double v : neu) wj.push(v);
          l.set("w", std::move(wj));
        } else {
          // --- 2.6.x (maps lane): the stretch of it that stays – whole roads, a road cut at the seam at its ends ---
          l = whole;
          In& m = in[i];
          const auto fate = [&m](int w) {
            WayFate f;
            const int road = w / 2;
            const auto it = m.edgeOut.find(road);
            if (it == m.edgeOut.end()) return f;
            f.out = it->second;
            const auto c = m.cuts.find(road);
            const auto orig = m.edges.find(road);
            if (c == m.cuts.end() || orig == m.edges.end()) return f;
            const double L = makePolyline(netLine(orig->second)).len, K = L * c->second.frac;
            if (((w & 1) == 0) == c->second.fromA) {
              f.cut = 1;
              f.keep = K;
            } else {
              f.cut = -1;
              f.drop = L - K;
            }
            return f;
          };
          const auto& places = placeOut[i];
          const auto placeOf = [&places](int pl) {
            const auto it = places.find(pl);
            return it == places.end() ? -1 : it->second;
          };
          const auto nameOf = [&stops](int pl) -> std::string {
            const std::vector<Json>& ps = stops.at("places").array;
            return pl >= 0 && static_cast<size_t>(pl) < ps.size() && !ps[static_cast<size_t>(pl)].array.empty() ? ps[static_cast<size_t>(pl)].array[0].asStr() : std::string();
          };
          std::optional<std::vector<int>> stopOut = shortenBusLine(l, fate, placeOf, nameOf);
          if (!stopOut) {
            busDropped++;
            continue;
          }
          busStops[i][static_cast<int>(k)] = std::move(*stopOut);
          busShort++;
          // --- maps lane: end ---
        }
        if (l.has("back")) backOf[k] = static_cast<int>(l.at("back").asNum());
        busOut[i][static_cast<int>(k)] = static_cast<int>(buses.at("lines").array.size());
        buses.object["lines"].push(std::move(l));
      }
      for (const auto& [old, now] : busOut[i]) {
        Json& l = buses.object["lines"].array[static_cast<size_t>(now)];
        if (!l.has("back")) continue;
        const auto it = busOut[i].find(backOf[static_cast<size_t>(old)]);
        if (it == busOut[i].end()) l.object.erase("back");
        else l.set("back", it->second);
      }
    }
    // --- 2.6.x (maps lane): two halves of one line (its route relation) from two maps, meeting where the maps were stitched ---
    // (joinedPlaces: per line made of halves, the places of its first half's stops – its timetable's are put after them)
    std::unordered_map<int, std::vector<int>> joinedPlaces;
    std::unordered_map<int, int> joinedFirst;  // line → the input its first half came from
    if (anyBuses && N > 1) {
      std::vector<int> inputOf(buses.at("lines").array.size(), -1);
      for (size_t i = 0; i < N; i++)
        for (const auto& [old, now] : busOut[i]) inputOf[static_cast<size_t>(now)] = static_cast<int>(i);
      bool again = true;
      while (again) {
        again = false;
        std::vector<Json>& ls = buses.object["lines"].array;
        for (size_t a = 0; a < ls.size() && !again; a++)
          for (size_t b = 0; b < ls.size() && !again; b++) {
            if (a == b || inputOf[a] == inputOf[b] || ls[a].at("osm").asNum() == 0 || ls[a].at("osm").asNum() != ls[b].at("osm").asNum()) continue;
            std::vector<int> wa = busWays(ls[a]);
            const std::vector<int> wb = busWays(ls[b]);
            if (ls[a].has("end")) wa.resize(std::min(wa.size(), static_cast<size_t>(std::max(0.0, ls[a].at("end").asNum()))));
            if (wa.empty() || wb.empty()) continue;
            const EdgeJson& ea = edges[static_cast<size_t>(wa.back() / 2)].rec;
            const EdgeJson& eb = edges[static_cast<size_t>(wb.front() / 2)].rec;
            const int arrive = (wa.back() & 1) ? ea.a : ea.b, leave = (wb.front() & 1) ? eb.b : eb.a;
            if (arrive < 0 || arrive != leave || !nodes[static_cast<size_t>(arrive)].stitched) continue;
            // a's stops' places (for the timetable), then b put after a, b's number gone
            std::vector<int> aPlaces;
            const std::vector<Json>& sta = ls[a].at("st").array;
            for (size_t q = 0; q + 2 < sta.size(); q += 3) aPlaces.push_back(static_cast<int>(sta[q].asNum()));
            if (const auto jp = joinedPlaces.find(static_cast<int>(a)); jp != joinedPlaces.end()) aPlaces = jp->second;
            joinBusLines(ls[a], ls[b]);
            const int gone = static_cast<int>(b), into = static_cast<int>(a);
            const auto moved = [&](int v) { return v == gone ? (into > gone ? into - 1 : into) : v > gone ? v - 1 : v; };
            ls.erase(ls.begin() + gone);
            inputOf.erase(inputOf.begin() + gone);
            // (a line that went on as b goes on as the line b is part of now)
            for (Json& l : ls)
              if (l.has("back")) l.set("back", moved(static_cast<int>(l.at("back").asNum())));
            for (size_t i = 0; i < N; i++)
              for (auto& [old, now] : busOut[i]) now = moved(now);
            std::unordered_map<int, std::vector<int>> jp2;
            std::unordered_map<int, int> jf2;
            for (auto& [line, pl] : joinedPlaces)
              if (line != gone) jp2[moved(line)] = std::move(pl);
            for (const auto& [line, inp] : joinedFirst)
              if (line != gone) jf2[moved(line)] = inp;
            jp2[moved(into)] = std::move(aPlaces);
            if (!jf2.count(moved(into))) jf2[moved(into)] = inputOf[static_cast<size_t>(moved(into))];
            joinedPlaces = std::move(jp2);
            joinedFirst = std::move(jf2);
            busJoined++;
            again = true;
          }
      }
    }
    if (busShort) r.notes.push_back(std::to_string(busShort) + " bus line(s) shortened to the stretch of them that stays");
    if (busJoined) r.notes.push_back(std::to_string(busJoined) + " bus line(s) put together from their halves over a seam");
    r.linesShortened = busShort + tramShort;
    r.linesJoined = busJoined;
    // --- maps lane: end ---
    if (anyBuses) {
      buses.set("map", generated);
      buses.set("places", placeCount);
      r.files["buslines.json.gz"] = gzipBytes(bytesOf(buses.stringify()));
    }
    if (busDropped) r.notes.push_back(std::to_string(busDropped) + " bus line(s) left out: fewer than two of their stops are on roads kept from one map");

    // the timetables: of the lines that went along
    Json tt;
    bool anyTt = false;
    for (size_t i = 0; i < N; i++) {
      Json doc = co_await readDoc(in[i].in.files, "timetable.json.gz");
      if (!doc.isObject()) continue;
      if (!anyTt) {
        tt = doc;
        tt.set("stops", Json::makeArray());
        tt.set("lines", Json::makeArray());
        if (tt.has("stopPlaces")) tt.set("stopPlaces", Json::makeArray());
        if (tt.has("bus")) {
          Json& b = tt.object["bus"];
          b.set("map", generated);
          b.set("places", placeCount);
          b.set("stops", Json::makeArray());
          b.set("dests", Json::makeArray());
          b.set("lines", Json::makeArray());
        }
        anyTt = true;
      }
      // the trams' stops by name: appended, the patterns' numbers moved by as many as were there before
      const int stopBase = static_cast<int>(tt.at("stops").array.size());
      for (const Json& s : doc.at("stops").array) tt.object["stops"].push(s);
      if (tt.has("stopPlaces")) {
        const std::vector<Json>& sp = doc.at("stopPlaces").array;
        for (size_t k = 0; k < doc.at("stops").array.size(); k++) {
          Json places = Json::makeArray();
          if (k < sp.size())
            for (const Json& p : sp[k].array) {
              const auto it = placeOut[i].find(static_cast<int>(p.asNum()));
              if (it != placeOut[i].end()) places.push(it->second);
            }
          tt.object["stopPlaces"].push(std::move(places));
        }
      }
      for (Json& l : doc.object["lines"].array) {
        const auto it = lineOut[i].find(static_cast<int>(l.at("line").asNum()));
        if (it == lineOut[i].end()) continue;
        // (2.6.x, maps lane: a line shortened calls at the stops it kept)
        if (const auto sh = tramStops[i].find(static_cast<int>(l.at("line").asNum())); sh != tramStops[i].end() && !shortenTramTimetable(l, sh->second)) continue;
        l.set("line", it->second);
        for (Json& p : l.object["patterns"].array)
          for (Json& s : p.object["s"].array) s = Json(s.asNum() + stopBase);
        tt.object["lines"].push(std::move(l));
      }
      if (tt.has("bus") && doc.has("bus")) {
        Json& from = doc.object["bus"];
        Json& to = tt.object["bus"];
        const int destBase = static_cast<int>(to.at("dests").array.size());
        for (const Json& d : from.at("dests").array) to.object["dests"].push(d);
        std::set<int> named;
        for (const Json& s : to.at("stops").array)
          if (!s.array.empty()) named.insert(static_cast<int>(s.array[0].asNum()));
        for (const Json& s : from.at("stops").array) {
          if (s.array.size() < 2) continue;
          const auto it = placeOut[i].find(static_cast<int>(s.array[0].asNum()));
          if (it == placeOut[i].end() || !named.insert(it->second).second) continue;
          Json e = Json::makeArray();
          e.push(it->second);
          e.push(s.array[1]);
          to.object["stops"].push(std::move(e));
        }
        for (Json& l : from.object["lines"].array) {
          const auto it = busOut[i].find(static_cast<int>(l.at("line").asNum()));
          if (it == busOut[i].end()) continue;
          // (2.6.x, maps lane: a line shortened calls at the stops it kept)
          if (const auto sh = busStops[i].find(static_cast<int>(l.at("line").asNum())); sh != busStops[i].end() && !shortenBusTimetable(l, sh->second)) continue;
          bool ok = true;
          for (Json& s : l.object["s"].array) {
            const auto p = placeOut[i].find(static_cast<int>(s.asNum()));
            if (p == placeOut[i].end()) ok = false;
            else s = Json(p->second);
          }
          if (!ok) continue;
          l.set("line", it->second);
          for (Json& p : l.object["patterns"].array) {
            std::vector<Json>& tos = p.object["to"].array;
            for (size_t k = 1; k < tos.size(); k += 2) tos[k] = Json(tos[k].asNum() + destBase);
          }
          // --- 2.6.x (maps lane): a line made of two halves – one timetable, the first half's stops first ---
          if (const auto jp = joinedPlaces.find(it->second); jp != joinedPlaces.end()) {
            Json* have = nullptr;
            for (Json& e : to.object["lines"].array)
              if (static_cast<int>(e.at("line").asNum()) == it->second) have = &e;
            const bool first = joinedFirst[it->second] == static_cast<int>(i);
            if (first && have) {
              // (the second half's came first: its stops are after these – this half's patterns go in as they are)
              Json pats = have->at("patterns");
              for (const Json& p : l.at("patterns").array) pats.push(p);
              have->set("patterns", std::move(pats));
            } else if (!first) {
              if (!have) {
                Json e = Json::makeObject();
                e.set("line", it->second);
                e.set("ref", l.at("ref"));
                e.set("osm", l.at("osm"));
                if (l.has("colour")) e.set("colour", l.at("colour"));
                to.object["lines"].push(std::move(e));
                have = &to.object["lines"].array.back();
              }
              joinBusTimetables(*have, l, jp->second);
            } else {
              to.object["lines"].push(std::move(l));
            }
            continue;
          }
          // --- maps lane: end ---
          to.object["lines"].push(std::move(l));
        }
      }
    }
    if (anyTt) r.files["timetable.json.gz"] = gzipBytes(bytesOf(tt.stringify()));
  }

  // ---------------------------------------------------------------------------------------------- the index
  r.files["map.json"] = bytesOf(jsonText(index));
  r.index = std::move(index);
  r.nodes = static_cast<int>(nodes.size());
  r.edges = static_cast<int>(edges.size());
  r.signals = static_cast<int>(signals.size());
  r.chunks = static_cast<int>(chunks.size());
  r.ok = true;
  co_return r;
}

}  // namespace fs::patch
