// SPDX-License-Identifier: AGPL-3.0-only
// LINK: sim geo world core platform
/**
 * Unit tests for live NVV HAFAS real-time public transport parsing, trajectory
 * interpolation, StationBoard departure prognoses, and track/road snapping.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/date.h"
#include "geo/utm.h"
#include "sim/nvv_live.h"
#include "sim/rail.h"
#include "world/buslines.h"

using namespace fs;

namespace {

/** Encode (lat, lon) pairs using Google/HAFAS 1e-5 polyline encoding (for test fixtures). */
std::string encodePoly(const std::vector<std::pair<double, double>>& pts) {
  auto encVal = [](int64_t v) {
    int64_t s = v < 0 ? ~(v << 1) : (v << 1);
    std::string out;
    while (s >= 0x20) {
      out.push_back(static_cast<char>((0x20 | (s & 0x1f)) + 63));
      s >>= 5;
    }
    out.push_back(static_cast<char>(s + 63));
    return out;
  };
  std::string out;
  int64_t pLat = 0, pLon = 0;
  for (const auto& [lat, lon] : pts) {
    const int64_t iLat = static_cast<int64_t>(std::llround(lat * 1e5));
    const int64_t iLon = static_cast<int64_t>(std::llround(lon * 1e5));
    out += encVal(iLat - pLat);
    out += encVal(iLon - pLon);
    pLat = iLat;
    pLon = iLon;
  }
  return out;
}

}  // namespace

int main() {
  // 1. Polyline decoding round-trip
  {
    const std::vector<std::pair<double, double>> pts = {{51.25830, 9.41930}, {51.25880, 9.42010}, {51.25940, 9.42100}};
    const std::string enc = encodePoly(pts);
    const auto dec = decodeHafasPolyline(enc);
    assert(dec.size() == pts.size());
    for (size_t i = 0; i < pts.size(); i++) {
      assert(std::abs(dec[i].first - pts[i].first) < 2e-5);
      assert(std::abs(dec[i].second - pts[i].second) < 2e-5);
    }
  }

  // 2. HAFAS time parsing (standard 6-digit + next-day 8-digit)
  {
    assert(parseHafasTimeSec("174530").value() == 17 * 3600 + 45 * 60 + 30);
    assert(parseHafasTimeSec("01001500").value() == 86400 + 15 * 60);
    assert(!parseHafasTimeSec("bad").has_value());
  }

  // 3. Request payload builders (Kassel CET/CEST conversion)
  {
    // 2026-12-22 16:45:20 UTC = 17:45:20 CET (Kassel)
    const double ms = utcMs(2026, 11, 22, 16, 45, 20, 0);
    const std::string req = buildNvvJourneyGeoPosRequest(ms, 51.18, 9.30, 51.38, 9.62, 200);
    assert(req.find("\"JourneyGeoPos\"") != std::string::npos);
    assert(req.find("\"date\":\"20261222\"") != std::string::npos);
    assert(req.find("\"time\":\"174520\"") != std::string::npos);
    assert(req.find("\"value\":\"252\"") != std::string::npos);
  }

  // 4. World overlap detection (Baunatal/Kassel overlaps NVV; far-away world does not)
  {
    WorldMetaJson m;
    m.minX = -8000;
    m.maxX = 8000;
    m.minZ = -8000;
    m.maxZ = 8000;
    assert(worldOverlapsNvv(m));

    WorldMetaJson far;
    far.minX = 500000;
    far.maxX = 505000;
    far.minZ = 500000;
    far.maxZ = 505000;
    assert(!worldOverlapsNvv(far));
  }

  // 5. Parse NVV JourneyGeoPos (Tram 5 moving along polyline, Bus 52 delayed +180 s, ICE ignored)
  {
    const double t0 = utcMs(2026, 11, 22, 16, 45, 0, 0);  // 17:45:00 CET
    const std::string tramPoly = encodePoly({{51.25830, 9.41930}, {51.25880, 9.41930}, {51.25930, 9.41930}});
    const std::string payload = std::string(R"({
      "svcResL":[{"res":{
        "common":{
          "prodL":[
            {"name":"Tram 5","nameS":"5","cls":32,"prodCtx":{"line":"5","catOutS":"T"}},
            {"name":"Bus 52","nameS":"52","cls":128,"prodCtx":{"line":"52","catOutS":"101"}},
            {"name":"ICE 572","nameS":"ICE","cls":1,"prodCtx":{"line":"ICE","catOutS":"ICE"}},
            {"name":"RT5","nameS":"RT5","cls":4,"prodCtx":{"line":"RT5","catOutS":"RT"}}
          ],
          "locL":[
            {"name":"Baunatal Stadtmitte","extId":"2200101","crd":{"x":9419300,"y":51258300}},
            {"name":"Baunatal Marktplatz","extId":"2200102","crd":{"x":9419300,"y":51259800}}
          ],
          "polyL":[
            {"delta":true,"dim":2,"crdEncYX":")") + tramPoly + R"("}
          ]
        },
        "jnyL":[
          {
            "jid":"tram5-live-1",
            "prodX":0,
            "dirTxt":"Baunatal Großenritte",
            "dirGeo":8,
            "pos":{"x":9419300,"y":51258300},
            "ani":{"mSec":[0,5000,10000],"proc":[0,50,100],"fLocX":[0,0,0],"tLocX":[1,1,1],"polyG":{"polyXL":[0]}},
            "stopL":[{"locX":0,"dTimeS":"174500","dTimeR":"174500"},{"locX":1,"aTimeS":"174700","aTimeR":"174700"}]
          },
          {
            "jid":"bus52-live-1",
            "prodX":1,
            "dirTxt":"Kassel Auestadion",
            "dirGeo":8,
            "pos":{"x":9419300,"y":51258300},
            "stopL":[{"locX":0,"dTimeS":"174400","dTimeR":"174700"}]
          },
          {
            "jid":"ice-skip",
            "prodX":2,
            "dirTxt":"Frankfurt",
            "pos":{"x":9450000,"y":51310000}
          },
          {
            "jid":"rt5-live-1",
            "prodX":3,
            "dirTxt":"Melsungen",
            "pos":{"x":9450000,"y":51310000}
          }
        ]
      }}]
    })";

    const auto list = parseNvvJourneyGeoPos(payload, t0);
    // ICE must be excluded; Tram 5, Bus 52, and RegioTram RT5 must be parsed.
    assert(list.size() == 3);
    const NvvLiveVehicle& t5 = list[0];
    assert(t5.kind == "tram" && t5.ref == "5" && t5.jid == "tram5-live-1");
    assert(t5.hasRealtime && t5.delaySec == 0);
    assert(t5.fromStop == "Baunatal Stadtmitte" && t5.nextStop == "Baunatal Marktplatz");
    assert(t5.frames.size() == 3);

    // Smooth interpolation halfway between t0 and t0 + 5 s (moving due north => yaw ~ 0, z decreases)
    const NvvLiveKeyframe k0 = t5.sampleAt(t0);
    const NvvLiveKeyframe kMid = t5.sampleAt(t0 + 2500.0);
    const NvvLiveKeyframe k1 = t5.sampleAt(t0 + 5000.0);
    assert(std::abs(kMid.z - (k0.z + k1.z) * 0.5) < 0.5);
    assert(k1.z < k0.z - 20.0);
    assert(!kMid.standing);

    const NvvLiveVehicle& b52 = list[1];
    assert(b52.kind == "bus" && b52.ref == "52");
    assert(b52.hasRealtime && b52.delaySec == 180);

    const NvvLiveVehicle& rt5 = list[2];
    assert(rt5.kind == "tram" && rt5.ref == "RT5");

    // 6. Match live Tram 5 onto a RailTraffic track line
    RailJson rj;
    rj.k = RAIL_TRAM;
    rj.p = {k0.x, 0.0, k0.z + 50.0, k1.x, 0.0, k1.z - 100.0};
    RailTraffic rail({rj});
    RailLine rl;
    rl.ref = "5";
    rl.to = "Baunatal Großenritte";
    rl.seq = {PathDir{0, 1}};
    rail.setLines({rl});

    NvvLiveVehicle curT5 = t5;
    curT5.x = kMid.x;
    curT5.z = kMid.z;
    curT5.yaw = kMid.yaw;
    const auto matchedTram = matchNvvTramToRail(curT5, rail, 120.0);
    assert(matchedTram.has_value());
    assert(matchedTram->line == 0 && matchedTram->path == 0 && matchedTram->dir == 1);
    assert(matchedTram->dist < 5.0);

    // 7. Match live Bus 52 onto a BusLines road sequence
    BusLinesJson blj;
    BusLineJson bl;
    bl.ref = "52";
    bl.to = "Kassel Auestadion";
    bl.w = {10};
    blj.lines.push_back(bl);
    BusLines busLines(blj);
    auto course = std::make_shared<std::vector<float>>(std::vector<float>{
        static_cast<float>(b52.x), static_cast<float>(b52.z + 40.0),
        static_cast<float>(b52.x), static_cast<float>(b52.z - 80.0),
    });
    const auto matchedBus = matchNvvBusToLine(b52, busLines, [&](int w) { return w == 10 ? course : nullptr; }, 120.0);
    assert(matchedBus.has_value());
    assert(matchedBus->line == 0 && matchedBus->k == 0 && matchedBus->dist < 5.0);
  }

  // 8. Parse LocGeoPos & StationBoard real-time departures
  {
    const std::string locJson = R"({
      "svcResL":[{"res":{"locL":[
        {"name":"Baunatal-Altenbauna Lärchenweg","extId":"2203122","dist":210},
        {"name":"Baunatal Stadtmitte","extId":"2200999","dist":85}
      ]}}]
    })";
    assert(pickNvvStopExtId(locJson, "Stadtmitte") == "2200999");

    const double nowMs = utcMs(2026, 11, 22, 16, 45, 0, 0);  // 17:45:00 CET
    const std::string sbJson = R"({
      "svcResL":[{"res":{
        "common":{"prodL":[
          {"name":"Tram 5","nameS":"5","cls":32,"prodCtx":{"line":"5"}},
          {"name":"Bus 51","nameS":"51","cls":128,"prodCtx":{"line":"51"}}
        ]},
        "jnyL":[
          {"prodX":0,"dirTxt":"Kassel Holländische Straße","stbStop":{"dTimeS":"174700","dTimeR":"174900"}},
          {"prodX":1,"dirTxt":"Bf. Wilhelmshöhe","stbStop":{"dTimeS":"174600","dTimeR":"174600","dCncl":true}}
        ]
      }}]
    })";
    const auto deps = parseNvvStationBoard(sbJson, nowMs);
    assert(deps.size() == 2);
    assert(deps[0].kind == "bus" && deps[0].ref == "51" && deps[0].cancelled && std::abs(deps[0].waitSec - 60.0) < 1.0);
    assert(deps[1].kind == "tram" && deps[1].ref == "5" && deps[1].realtime && deps[1].delaySec == 120 && std::abs(deps[1].waitSec - 240.0) < 1.0);
  }

  // 9. NvvLiveFeed freshness & findAt
  {
    NvvLiveFeed feed;
    const double t0 = utcMs(2026, 11, 22, 16, 45, 0, 0);
    assert(!feed.fresh(t0));
    NvvLiveVehicle v;
    v.jid = "test-1";
    v.kind = "tram";
    v.ref = "5";
    v.frames = {{t0, 51.258, 9.419, 100.0, 200.0, 0.0, 0, false}, {t0 + 10000.0, 51.259, 9.419, 100.0, 100.0, 0.0, 100, false}};
    feed.injectSnapshot({v}, t0);
    assert(feed.fresh(t0 + 5000.0));
    assert(!feed.fresh(t0 + 120000.0));
    const auto found = feed.findAt("test-1", t0 + 5000.0);
    assert(found.has_value() && std::abs(found->z - 150.0) < 1e-3);
  }

  std::printf("nvv_live_test: ok\n");
  return 0;
}
