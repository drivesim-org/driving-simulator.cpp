// LINK: world i18n core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Routing reliability & counterfactual failure diagnostics test suite:
 *   1. Synthetic graphs covering every RouteFailReason (OffRoad, DestNoRoad, MotorwayBan,
 *      VehicleRestricted, RoadClosed, PrivateAccess, OneWayDeadEnd, Disconnected) + routeFailKey.
 *   2. Two-phase allowPrivateAccess yard exit/entry and anti-shortcut invariant (+1800 s penalty).
 *   3. NetIndex::nearestMany ordering, deduplication, limit cap, and usability filter.
 *   4. Live Baunatal <-> Kassel map verification (when /home/user/driving-simulator/public/map/net.bin.gz exists):
 *      - way 6724 (Baunatal) -> Kassel (way 411822): fails strict forward search, recovers via here ^ 1.
 *      - Multi-hop RG_NO_ENTRY yards/parking lots in Baunatal -> Kassel: rescued via allowPrivateAccess.
 *      - NetIndex::nearestMany in Kassel finds reachable alternative road when nearest edge is unreachable.
 *      - Real-map tractor MotorwayBan and simulated RoadClosed counterfactual diagnostics.
 */
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/js.h"
#include "i18n/index.h"
#include "platform/plat.h"
#include "world/lanes.h"
#include "world/netfile.h"
#include "world/netindex.h"
#include "world/routegraph.h"
#include "world/types.h"

using namespace fs;
namespace stdfs = std::filesystem;

namespace {

int gFails = 0;

#define CHECK(cond, ...)                               \
  do {                                                 \
    if (!(cond)) {                                     \
      std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      std::printf(__VA_ARGS__);                        \
      std::printf("\n");                               \
      gFails++;                                        \
    }                                                  \
  } while (0)

struct GraphBuilder {
  RouteGraph g;
  std::vector<std::vector<std::tuple<int, uint8_t, float>>> adj;

  int addEdge(float x0, float z0, float x1, float z1, float secsFwd, float secsBack = -1.0f,
              uint8_t cls = RESIDENTIAL, uint8_t kindFwd = 0, uint8_t kindBack = 0, uint8_t noFwd = 0, uint8_t noBack = 0) {
    const int edgeId = g.n / 2;
    const float len = std::max(1.0f, static_cast<float>(std::hypot(x1 - x0, z1 - z0)));
    const auto pushWay = [&](float ax, float az, float bx, float bz, float l, float s, uint8_t k, uint8_t c, uint8_t no) {
      g.len.push_back(l);
      g.secs.push_back(s);
      g.kind.push_back(k);
      g.cls.push_back(c);
      g.x0.push_back(ax);
      g.z0.push_back(az);
      g.x1.push_back(bx);
      g.z1.push_back(bz);
      g.no.push_back(no);
      adj.emplace_back();
      g.n++;
    };
    pushWay(x0, z0, x1, z1, secsFwd > 0 ? len : 0.0f, std::max(0.0f, secsFwd), kindFwd, cls, noFwd);
    pushWay(x1, z1, x0, z0, secsBack > 0 ? len : 0.0f, std::max(0.0f, secsBack), kindBack, cls, noBack);
    return edgeId;
  }

  void connect(int fromWay, int toWay, uint8_t turn = TURN_STRAIGHT, float across = 6.0f) {
    adj[static_cast<size_t>(fromWay)].emplace_back(toWay, turn, across);
  }

  RouteGraph build(bool buildReverse = true) const {
    RouteGraph out = g;
    const size_t n = static_cast<size_t>(out.n);
    out.first.assign(n + 1, 0);
    for (size_t w = 0; w < n; w++) {
      out.first[w] = static_cast<uint32_t>(out.to.size());
      for (const auto& [dst, t, ac] : adj[w]) {
        out.to.push_back(static_cast<uint32_t>(dst));
        out.turn.push_back(t);
        out.across.push_back(ac);
      }
    }
    out.first[n] = static_cast<uint32_t>(out.to.size());
    if (buildReverse) {
      std::vector<uint32_t> count(n + 1, 0);
      for (uint32_t t : out.to) count[t + 1]++;
      for (size_t w = 0; w < n; w++) count[w + 1] += count[w];
      out.firstIn = count;
      out.from.assign(out.to.size(), 0);
      out.inTurn.assign(out.to.size(), 0);
      std::vector<uint32_t> fill(count.begin(), count.begin() + static_cast<ptrdiff_t>(n));
      for (size_t w = 0; w < n; w++) {
        for (uint32_t k = out.first[w]; k < out.first[w + 1]; k++) {
          const uint32_t at = fill[out.to[k]]++;
          out.from[at] = static_cast<uint32_t>(w);
          out.inTurn[at] = k;
        }
      }
    }
    return out;
  }
};

void testFailKeysAndTranslations() {
  CHECK(std::string(routeFailKey(RouteFailReason::None)).empty(), "None -> empty key");
  const std::pair<RouteFailReason, const char*> expected[] = {
      {RouteFailReason::OffRoad, "routeWhy.offRoad"},
      {RouteFailReason::NetLoading, "routeWhy.netLoading"},
      {RouteFailReason::NetFailed, "routeWhy.netFailed"},
      {RouteFailReason::DestNoRoad, "routeWhy.destNoRoad"},
      {RouteFailReason::MotorwayBan, "routeWhy.motorway"},
      {RouteFailReason::VehicleRestricted, "routeWhy.restricted"},
      {RouteFailReason::RoadClosed, "routeWhy.closed"},
      {RouteFailReason::PrivateAccess, "routeWhy.private"},
      {RouteFailReason::OneWayDeadEnd, "routeWhy.oneWay"},
      {RouteFailReason::Disconnected, "routeWhy.disconnected"},
  };
  for (const auto& [reason, key] : expected) {
    CHECK(std::string(routeFailKey(reason)) == key, "routeFailKey mismatch for %s", key);
    const std::string en = tr(key, "en");
    const std::string de = tr(key, "de");
    CHECK(en != key && !en.empty(), "en text missing for %s", key);
    CHECK(de != key && !de.empty() && de != en, "de text missing for %s", key);
  }
  std::printf("[1/5] routeFailKey & builtin EN/DE texts: OK\n");
}

void testSyntheticDiagnostics() {
  // 1a. DestNoRoad & OffRoad
  {
    GraphBuilder gb;
    const int e0 = gb.addEdge(0, 0, 100, 0, 10.0f, 10.0f);
    const RouteGraph g = gb.build();
    CHECK(diagnoseNoRoute(g, e0 * 2, {}, RouteFor{}) == RouteFailReason::DestNoRoad, "empty goalEdges -> DestNoRoad");
    CHECK(diagnoseNoRoute(g, e0 * 2, {999}, RouteFor{}) == RouteFailReason::DestNoRoad, "out-of-range goalEdge -> DestNoRoad");
    CHECK(diagnoseNoRoute(g, -1, {e0}, RouteFor{}) == RouteFailReason::OffRoad, "invalid startWay -> OffRoad");
  }

  // 1b. MotorwayBan
  {
    GraphBuilder gb;
    const int eStart = gb.addEdge(0, 0, 100, 0, 10.0f, 10.0f, RESIDENTIAL);
    const int eMw = gb.addEdge(100, 0, 1100, 0, 30.0f, 30.0f, MOTORWAY);
    const int eGoal = gb.addEdge(1100, 0, 1200, 0, 10.0f, 10.0f, RESIDENTIAL);
    gb.connect(eStart * 2, eMw * 2);
    gb.connect(eMw * 2, eGoal * 2);
    const RouteGraph g = gb.build();
    RouteFor tractor;
    tractor.noMotorway = true;
    CHECK(!quickestToEdgeOpt(g, eStart * 2, eGoal, RouteOptions{}, &tractor).has_value(), "tractor blocked on motorway");
    CHECK(diagnoseNoRoute(g, eStart * 2, {eGoal}, tractor) == RouteFailReason::MotorwayBan, "diagnose -> MotorwayBan");
  }

  // 1c. VehicleRestricted
  {
    GraphBuilder gb;
    const int eStart = gb.addEdge(0, 0, 100, 0, 10.0f, 10.0f, RESIDENTIAL);
    const int eBan = gb.addEdge(100, 0, 200, 0, 10.0f, 10.0f, RESIDENTIAL, 0, 0, 2, 2);
    const int eGoal = gb.addEdge(200, 0, 300, 0, 10.0f, 10.0f, RESIDENTIAL);
    gb.connect(eStart * 2, eBan * 2);
    gb.connect(eBan * 2, eGoal * 2);
    const RouteGraph g = gb.build();
    RouteFor truck;
    truck.noUse = 2;
    CHECK(!quickestToEdgeOpt(g, eStart * 2, eGoal, RouteOptions{}, &truck).has_value(), "truck blocked by NoUse");
    CHECK(diagnoseNoRoute(g, eStart * 2, {eGoal}, truck) == RouteFailReason::VehicleRestricted, "diagnose -> VehicleRestricted");
  }

  // 1d. RoadClosed
  {
    GraphBuilder gb;
    const int eStart = gb.addEdge(0, 0, 100, 0, 10.0f, 10.0f, RESIDENTIAL);
    const int eClosed = gb.addEdge(100, 0, 200, 0, 10.0f, 10.0f, RESIDENTIAL);
    const int eGoal = gb.addEdge(200, 0, 300, 0, 10.0f, 10.0f, RESIDENTIAL);
    gb.connect(eStart * 2, eClosed * 2);
    gb.connect(eClosed * 2, eGoal * 2);
    const RouteGraph g = gb.build();
    RouteFor closed;
    closed.wayCost = [eClosed](int w) { return (w >> 1) == eClosed ? JS_INF : 0.0; };
    CHECK(!quickestToEdgeOpt(g, eStart * 2, eGoal, RouteOptions{}, &closed).has_value(), "road closure blocks route");
    CHECK(diagnoseNoRoute(g, eStart * 2, {eGoal}, closed) == RouteFailReason::RoadClosed, "diagnose -> RoadClosed");
  }

  // 1e. PrivateAccess (multi-hop RG_NO_ENTRY)
  {
    GraphBuilder gb;
    const int eStart = gb.addEdge(0, 0, 50, 0, 10.0f, 10.0f, SERVICE, RG_NO_ENTRY, RG_NO_ENTRY);
    const int eYard1 = gb.addEdge(50, 0, 100, 0, 10.0f, 10.0f, SERVICE, RG_NO_ENTRY, RG_NO_ENTRY);
    const int eYard2 = gb.addEdge(100, 0, 150, 0, 10.0f, 10.0f, SERVICE, RG_NO_ENTRY, RG_NO_ENTRY);
    const int eGoal = gb.addEdge(150, 0, 300, 0, 15.0f, 15.0f, RESIDENTIAL);
    gb.connect(eStart * 2, eYard1 * 2);
    gb.connect(eYard1 * 2, eYard2 * 2);
    gb.connect(eYard2 * 2, eGoal * 2);
    const RouteGraph g = gb.build();
    CHECK(!quickestToEdge(g, eStart * 2, eGoal).has_value(), "strict search rejects intermediate RG_NO_ENTRY");
    CHECK(diagnoseNoRoute(g, eStart * 2, {eGoal}, RouteFor{}) == RouteFailReason::PrivateAccess, "diagnose -> PrivateAccess");
  }

  // 1f. OneWayDeadEnd (both cul-de-sac without TURN_UTURN and one-way street backwards, including missing firstIn)
  {
    // Cul-de-sac facing private stub: here has no public exit, here ^ 1 reaches goal
    GraphBuilder gb;
    const int eStreet = gb.addEdge(0, 0, 100, 0, 10.0f, 10.0f, RESIDENTIAL);
    const int eStub = gb.addEdge(100, 0, 150, 0, 10.0f, 10.0f, TRACK, RG_NO_ENTRY, RG_NO_ENTRY);
    const int eGoal = gb.addEdge(0, 0, -200, 0, 20.0f, 20.0f, RESIDENTIAL);
    gb.connect(eStreet * 2, eStub * 2);         // forward leads into dead-end private stub
    gb.connect(eStreet * 2 + 1, eGoal * 2);     // opposite direction leads out to goal
    const RouteGraph g = gb.build();
    CHECK(!quickestToEdge(g, eStreet * 2, eGoal).has_value(), "dead-end forward fails");
    CHECK(quickestToEdge(g, eStreet * 2 + 1, eGoal).has_value(), "opposite lane reaches goal");
    CHECK(diagnoseNoRoute(g, eStreet * 2, {eGoal}, RouteFor{}) == RouteFailReason::OneWayDeadEnd, "cul-de-sac -> OneWayDeadEnd");

    // One-way chain A -> B -> C: start on B->C (len[opp]==0), goal on A->B, with no reverse index prebuilt
    GraphBuilder gb2;
    const int eA = gb2.addEdge(0, 0, 100, 0, 10.0f, -1.0f, RESIDENTIAL);
    const int eB = gb2.addEdge(100, 0, 200, 0, 10.0f, -1.0f, RESIDENTIAL);
    const int eC = gb2.addEdge(200, 0, 300, 0, 10.0f, -1.0f, RESIDENTIAL);
    gb2.connect(eA * 2, eB * 2);
    gb2.connect(eB * 2, eC * 2);
    const RouteGraph g2 = gb2.build(false);
    CHECK(!quickestToEdge(g2, eC * 2, eA).has_value(), "backwards on one-way fails");
    CHECK(diagnoseNoRoute(g2, eC * 2, {eA}, RouteFor{}) == RouteFailReason::OneWayDeadEnd, "one-way backwards -> OneWayDeadEnd");
  }

  // 1g. Disconnected
  {
    GraphBuilder gb;
    const int eIslandA = gb.addEdge(0, 0, 100, 0, 10.0f, 10.0f, RESIDENTIAL);
    const int eIslandB = gb.addEdge(500, 0, 600, 0, 10.0f, 10.0f, RESIDENTIAL);
    const RouteGraph g = gb.build();
    CHECK(!quickestToEdge(g, eIslandA * 2, eIslandB).has_value(), "disconnected islands fail");
    CHECK(diagnoseNoRoute(g, eIslandA * 2, {eIslandB}, RouteFor{}) == RouteFailReason::Disconnected, "diagnose -> Disconnected");
  }

  std::printf("[2/5] All 7 synthetic RouteFailReason cases: OK\n");
}

void testPrivateAccessAndNoShortcut() {
  // Anti-shortcut diamond: 300 s public detour vs 5 s private shortcut
  {
    GraphBuilder gb;
    const int eStart = gb.addEdge(0, 0, 100, 0, 10.0f, 10.0f, RESIDENTIAL);
    const int ePub1 = gb.addEdge(100, 0, 100, 500, 150.0f, 150.0f, RESIDENTIAL);
    const int ePub2 = gb.addEdge(100, 500, 200, 0, 150.0f, 150.0f, RESIDENTIAL);
    const int ePriv = gb.addEdge(100, 0, 200, 0, 5.0f, 5.0f, SERVICE, RG_NO_ENTRY, RG_NO_ENTRY);
    const int eGoal = gb.addEdge(200, 0, 300, 0, 10.0f, 10.0f, RESIDENTIAL);
    gb.connect(eStart * 2, ePub1 * 2);
    gb.connect(ePub1 * 2, ePub2 * 2);
    gb.connect(ePub2 * 2, eGoal * 2);
    gb.connect(eStart * 2, ePriv * 2);
    gb.connect(ePriv * 2, eGoal * 2);
    const RouteGraph g = gb.build();

    const auto strictR = quickestTimed(g, eStart * 2, eGoal * 2);
    const auto optR = quickestTimedOpt(g, eStart * 2, eGoal * 2, RouteOptions{.allowPrivateAccess = true});
    CHECK(strictR.has_value() && optR.has_value(), "both strict and allowPrivateAccess find public route");
    if (optR) {
      const bool usedPriv = std::find(optR->ways.begin(), optR->ways.end(), ePriv * 2) != optR->ways.end();
      CHECK(!usedPriv, "allowPrivateAccess MUST NEVER use RG_NO_ENTRY as a shortcut over public detour");
      CHECK(optR->ways == strictR->ways, "allowPrivateAccess chooses identical public route");
    }
  }

  // Multi-hop private start yard -> public road -> multi-hop private parking lot
  {
    GraphBuilder gb;
    const int y0 = gb.addEdge(0, 0, 30, 0, 8.0f, 8.0f, SERVICE, RG_NO_ENTRY, RG_NO_ENTRY);
    const int y1 = gb.addEdge(30, 0, 60, 0, 8.0f, 8.0f, SERVICE, RG_NO_ENTRY, RG_NO_ENTRY);
    const int y2 = gb.addEdge(60, 0, 90, 0, 8.0f, 8.0f, SERVICE, RG_NO_ENTRY, RG_NO_ENTRY);
    const int pub = gb.addEdge(90, 0, 590, 0, 40.0f, 40.0f, RESIDENTIAL);
    const int lot0 = gb.addEdge(590, 0, 620, 0, 8.0f, 8.0f, SERVICE, RG_NO_ENTRY, RG_NO_ENTRY);
    const int lot1 = gb.addEdge(620, 0, 650, 0, 8.0f, 8.0f, SERVICE, RG_NO_ENTRY, RG_NO_ENTRY);
    const int lot2 = gb.addEdge(650, 0, 680, 0, 8.0f, 8.0f, SERVICE, RG_NO_ENTRY, RG_NO_ENTRY);
    gb.connect(y0 * 2, y1 * 2);
    gb.connect(y1 * 2, y2 * 2);
    gb.connect(y2 * 2, pub * 2);
    gb.connect(pub * 2, lot0 * 2);
    gb.connect(lot0 * 2, lot1 * 2);
    gb.connect(lot1 * 2, lot2 * 2);
    const RouteGraph g = gb.build();

    CHECK(!quickestToEdge(g, y0 * 2, lot2).has_value(), "strict routing cannot exit 3-hop private yard into 3-hop private lot");
    const auto rescued = quickestToEdgeOpt(g, y0 * 2, lot2, RouteOptions{.allowPrivateAccess = true});
    CHECK(rescued.has_value() && rescued->size() == 6, "allowPrivateAccess rescues multi-hop yard exit & entry (got %zu ways)",
          rescued ? rescued->size() : 0u);
  }

  std::printf("[3/5] Two-phase allowPrivateAccess yard exit/entry & anti-shortcut invariant: OK\n");
}

void testNetIndexNearestMany() {
  auto net = std::make_shared<NetData>();
  // 5 horizontal segments at z = 5, 15, 30, 60, 200 m from (0, 0)
  const float zs[5] = {5.0f, 15.0f, 30.0f, 60.0f, 200.0f};
  for (int i = 0; i < 5; i++) {
    const uint32_t a = static_cast<uint32_t>(net->nodeX.size());
    net->nodeX.push_back(-50.0f);
    net->nodeZ.push_back(zs[i]);
    const uint32_t b = static_cast<uint32_t>(net->nodeX.size());
    net->nodeX.push_back(50.0f);
    net->nodeZ.push_back(zs[i]);
    net->edgeA.push_back(a);
    net->edgeB.push_back(b);
    net->edgeLen.push_back(100.0f);
    net->edgeCls.push_back(RESIDENTIAL);
    net->wayKind.push_back(i == 0 ? RG_NO_ENTRY : 0);
    net->wayKind.push_back(i == 0 ? RG_NO_ENTRY : 0);
    net->waySpeed.push_back(50);
    net->waySpeed.push_back(50);
    net->polyFirst.push_back(0);
  }
  net->polyFirst.push_back(0);
  net->first.assign(11, 0);

  RouteGraph g = routeGraphOfNet(*net);
  std::vector<uint8_t> main(10, 1);
  main[0] = 0;
  main[1] = 0;
  NetIndex idx(net, std::move(g), std::move(main));

  const auto all = idx.nearestMany(0.0, 0.0, 150.0, 8);
  CHECK(all.size() == 4, "nearestMany within 150 m returns 4 edges (got %zu)", all.size());
  if (all.size() == 4) {
    CHECK(all[0].edge == 0 && all[1].edge == 1 && all[2].edge == 2 && all[3].edge == 3, "ascending distance order");
    CHECK(std::fabs(all[0].d - 5.0) < 1e-6 && std::fabs(all[1].d - 15.0) < 1e-6, "exact distances");
  }
  const auto capped = idx.nearestMany(0.0, 0.0, 150.0, 2);
  CHECK(capped.size() == 2 && capped[0].edge == 0 && capped[1].edge == 1, "limit=2 caps output");
  const auto mainOnly = idx.nearestMany(0.0, 0.0, 150.0, 8, [&idx](int e) {
    return idx.main[static_cast<size_t>(e) * 2] == 1 || idx.main[static_cast<size_t>(e) * 2 + 1] == 1;
  });
  CHECK(mainOnly.size() == 3 && mainOnly[0].edge == 1 && mainOnly[1].edge == 2 && mainOnly[2].edge == 3,
        "usable filter skips non-main edge 0");

  std::printf("[4/5] NetIndex::nearestMany ordering, limit, and filtering: OK\n");
}

void testLiveBaunatalKasselMap() {
  const stdfs::path netPath = "/home/user/driving-simulator/public/map/net.bin.gz";
  if (!stdfs::exists(netPath)) {
    std::printf("[5/5] Live Baunatal <-> Kassel map skipped (%s not found)\n", netPath.c_str());
    return;
  }

  std::ifstream f(netPath, std::ios::binary);
  CHECK(static_cast<bool>(f), "open live net.bin.gz");
  Bytes gz((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  Bytes raw = plat::gunzip(gz);
  CHECK(!raw.empty(), "gunzip net.bin.gz");
  auto net = std::make_shared<NetData>(unpackNet(std::move(raw)));
  NetIndex index(net);
  const RouteGraph& g = index.graph;
  CHECK(g.n > 420000, "loaded live Baunatal/Kassel RouteGraph (%d ways)", g.n);

  // 5a. Way 6724 (Baunatal) -> Kassel (way 411822): fails strict forward, succeeds via here ^ 1
  const int way6724 = 6724;
  const int kasselWay = 411822;
  const int kasselEdge = kasselWay >> 1;
  CHECK(way6724 < g.n && kasselWay < g.n, "ways 6724 and 411822 exist in live map");
  const auto strict6724 = quickestToEdge(g, way6724, kasselEdge);
  CHECK(!strict6724.has_value(), "way 6724 -> Kassel strictly fails forward search as audited");
  const auto opp6724 = quickestToEdge(g, way6724 ^ 1, kasselEdge);
  CHECK(opp6724.has_value() && !opp6724->empty(), "way 6724 ^ 1 (%d) -> Kassel SUCCEEDS (%zu ways)",
        way6724 ^ 1, opp6724 ? opp6724->size() : 0u);
  const RouteFailReason diag6724 = diagnoseNoRoute(g, way6724, {kasselEdge}, RouteFor{});
  CHECK(diag6724 == RouteFailReason::OneWayDeadEnd || diag6724 == RouteFailReason::PrivateAccess,
        "way 6724 diagnosed accurately as OneWayDeadEnd or PrivateAccess (got %s)", routeFailKey(diag6724));

  // 5b. Multi-hop RG_NO_ENTRY yard/parking-lot ways in Baunatal -> Kassel rescued by allowPrivateAccess
  int strictFailedNoEntry = 0;
  int rescuedNoEntry = 0;
  int diagPrivateCount = 0;
  for (int w = 0; w < g.n; w++) {
    if (g.len[static_cast<size_t>(w)] <= 0.0f) continue;
    if ((g.kind[static_cast<size_t>(w)] & RG_NO_ENTRY) == 0) continue;
    const float x = g.x0[static_cast<size_t>(w)];
    const float z = g.z0[static_cast<size_t>(w)];
    if (x < -2500.0f || x > 2500.0f || z < -2000.0f || z > 2000.0f) continue;
    if (quickestToEdge(g, w, kasselEdge).has_value()) continue;
    strictFailedNoEntry++;
    const auto rescued = quickestToEdgeOpt(g, w, kasselEdge, RouteOptions{.allowPrivateAccess = true});
    if (rescued.has_value()) {
      rescuedNoEntry++;
      if (diagPrivateCount < 5) {
        CHECK(diagnoseNoRoute(g, w, {kasselEdge}, RouteFor{}) == RouteFailReason::PrivateAccess,
              "multi-hop RG_NO_ENTRY way %d diagnoses as PrivateAccess", w);
        diagPrivateCount++;
      }
    }
    if (rescuedNoEntry >= 40) break;
  }
  CHECK(strictFailedNoEntry > 0 && rescuedNoEntry >= 20,
        "multi-hop RG_NO_ENTRY Baunatal -> Kassel rescued (rescued=%d / strictFailed=%d)",
        rescuedNoEntry, strictFailedNoEntry);

  // Pick a reliable public Baunatal start way for 5c & 5d
  int baunatalStart = -1;
  {
    const auto hits = index.nearestMany(744.0, -272.0, 150.0, 8, [&index](int e) {
      return index.main[static_cast<size_t>(e) * 2] == 1;
    });
    CHECK(!hits.empty(), "found main Baunatal start edge");
    if (!hits.empty()) baunatalStart = hits[0].edge * 2;
  }

  // 5c. NetIndex::nearestMany in Kassel finds reachable alternative when nearest edge is unreachable
  bool foundNearestManyRecovery = false;
  for (size_t e = 0; e < net->edgeA.size(); e++) {
    const size_t w0 = e * 2;
    if (index.main[w0] != 0 || index.main[w0 + 1] != 0) continue;
    const double mx = 0.5 * (net->nodeX[net->edgeA[e]] + net->nodeX[net->edgeB[e]]);
    const double mz = 0.5 * (net->nodeZ[net->edgeA[e]] + net->nodeZ[net->edgeB[e]]);
    if (mx < 3000.0 || mx > 8500.0 || mz < -8500.0 || mz > -3000.0) continue;
    if (quickestToEdge(g, baunatalStart, static_cast<int>(e)).has_value()) continue;
    const auto many = index.nearestMany(mx, mz, 150.0, 8);
    if (many.size() < 2 || many[0].edge != static_cast<int>(e)) continue;
    for (size_t i = 1; i < many.size(); i++) {
      if (quickestToEdge(g, baunatalStart, many[i].edge).has_value()) {
        foundNearestManyRecovery = true;
        break;
      }
    }
    if (foundNearestManyRecovery) break;
  }
  CHECK(foundNearestManyRecovery, "NetIndex::nearestMany finds reachable Kassel street when nearest edge is unreachable");

  // 5d. Real-map MotorwayBan (tractor to A 49 motorway edge) and simulated RoadClosed
  int motorwayEdge = -1;
  for (size_t e = 0; e < net->edgeA.size(); e++) {
    if (net->edgeCls[e] != MOTORWAY) continue;
    if (index.main[e * 2] == 0 && index.main[e * 2 + 1] == 0) continue;
    const double mx = net->nodeX[net->edgeA[e]];
    const double mz = net->nodeZ[net->edgeA[e]];
    if (mx < 1500.0 || mx > 6000.0 || mz < -5000.0 || mz > -500.0) continue;
    RouteFor tractor;
    tractor.noMotorway = true;
    if (quickestToEdge(g, baunatalStart, static_cast<int>(e)).has_value() &&
        !quickestToEdgeOpt(g, baunatalStart, static_cast<int>(e), RouteOptions{}, &tractor).has_value()) {
      motorwayEdge = static_cast<int>(e);
      break;
    }
  }
  CHECK(motorwayEdge >= 0, "found real A 49 motorway edge reachable by car but blocked for tractor");
  if (motorwayEdge >= 0) {
    RouteFor tractor;
    tractor.noMotorway = true;
    CHECK(diagnoseNoRoute(g, baunatalStart, {motorwayEdge}, tractor) == RouteFailReason::MotorwayBan,
          "real-map tractor to A 49 diagnoses as MotorwayBan");
  }

  // Simulated RoadClosed: block all outgoing turns from baunatalStart so any forward path is closed by roadworks
  {
    std::unordered_set<int> closedWays;
    for (uint32_t k = g.first[static_cast<size_t>(baunatalStart)]; k < g.first[static_cast<size_t>(baunatalStart) + 1]; k++) {
      closedWays.insert(static_cast<int>(g.to[k]));
    }
    RouteFor closedRf;
    closedRf.wayCost = [&closedWays](int w) { return closedWays.count(w) ? JS_INF : 0.0; };
    CHECK(quickestToEdge(g, baunatalStart, kasselEdge).has_value(), "baseline Baunatal -> Kassel succeeds");
    CHECK(!quickestToEdgeOpt(g, baunatalStart, kasselEdge, RouteOptions{}, &closedRf).has_value(), "roadworks closure blocks Baunatal -> Kassel");
    CHECK(diagnoseNoRoute(g, baunatalStart, {kasselEdge}, closedRf) == RouteFailReason::RoadClosed,
          "real-map simulated roadworks closure diagnoses as RoadClosed");
  }

  std::printf("[5/5] Live Baunatal <-> Kassel map verification: OK (way 6724->%d, rescued %d multi-hop RG_NO_ENTRY yards, nearestMany, MotorwayBan & RoadClosed)\n",
              way6724 ^ 1, rescuedNoEntry);
}

}  // namespace

int main() {
  testFailKeysAndTranslations();
  testSyntheticDiagnostics();
  testPrivateAccessAndNoShortcut();
  testNetIndexNearestMany();
  testLiveBaunatalKasselMap();
  if (gFails > 0) {
    std::printf("routing_diagnostics_test: FAILED (%d failure(s))\n", gFails);
    return 1;
  }
  std::printf("routing_diagnostics_test: ALL PASSED\n");
  return 0;
}
