// SPDX-License-Identifier: AGPL-3.0-only
#include "sim/nvv_live.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>
#include <sstream>

#include "core/js.h"
#include "core/threadpool.h"
#include "geo/utm.h"
#include "platform/json.h"
#ifndef __EMSCRIPTEN__
#include "platform/native/native.h"
#endif
#include "platform/plat.h"

namespace fs {

namespace {

constexpr double PI_VAL = 3.14159265358979323846;

/** Trim ASCII whitespace and collapse internal runs of spaces. */
std::string cleanStr(std::string s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) a++;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
  return s.substr(a, b - a);
}

/** Normalize a line ref for robust comparison (trim spaces, uppercase). */
std::string normRef(const std::string& raw) {
  std::string out;
  for (char c : raw) {
    if (!std::isspace(static_cast<unsigned char>(c))) out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
  }
  return out;
}

/** Normalize a stop/destination name for fuzzy substring matching. */
std::string normName(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  for (unsigned char c : raw) {
    if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
    else if (c >= 0x80) out.push_back(static_cast<char>(c));
  }
  return out;
}

/** Return true if two destination strings share meaningful tokens (helps pick route direction). */
bool destMatches(const std::string& liveDest, const std::string& lineTo) {
  const std::string a = normName(liveDest);
  const std::string b = normName(lineTo);
  if (a.size() < 3 || b.size() < 3) return false;
  return a.find(b) != std::string::npos || b.find(a) != std::string::npos;
}

/** Format `YYYYMMDD` and `HHMMSS` in Europe/Berlin (Kassel) local time for HAFAS requests. */
void formatKasselDateTime(double nowMs, std::string& outDate, std::string& outTime) {
  const BerlinClock bc = berlinClock(nowMs);
  const int sec = std::max(0, static_cast<int>(std::floor(bc.s)));
  const int hh = (sec / 3600) % 24;
  const int mm = (sec / 60) % 60;
  const int ss = sec % 60;
  char dbuf[16], tbuf[16];
  std::snprintf(dbuf, sizeof dbuf, "%04d%02d%02d", bc.y, bc.m, bc.d);
  std::snprintf(tbuf, sizeof tbuf, "%02d%02d%02d", hh, mm, ss);
  outDate = dbuf;
  outTime = tbuf;
}

/** Classify NVV HAFAS product `cls` + line `ref` into `"tram"`, `"bus"`, or `""` (ignored). */
TransitKind classifyNvvProduct(int cls, const std::string& ref) {
  // 32 = Tram, 16 / 8 = RegioTram / S-Bahn light rail, 4 = regional rail (keep RT1/RT4/RT5 only)
  if (cls == 32 || cls == 16 || cls == 8) return "tram";
  if (cls == 4) {
    const std::string r = normRef(ref);
    if (r.size() >= 2 && r[0] == 'R' && r[1] == 'T') return "tram";
    return "";
  }
  // 64 = KVG city bus, 128 = NVV regional/suburban bus (Baunatal 51/52/53/61/62, etc.)
  if (cls == 64 || cls == 128) return "bus";
  return "";
}

std::string jsonStrField(const Json& obj, const char* key) {
  if (!obj.isObject() || !obj.has(key)) return "";
  const Json& v = obj.at(key);
  return v.isString() ? v.str : "";
}

double jsonNumField(const Json& obj, const char* key, double fallback = 0.0) {
  if (!obj.isObject() || !obj.has(key)) return fallback;
  const Json& v = obj.at(key);
  return v.isNumber() ? v.number : fallback;
}

bool jsonBoolField(const Json& obj, const char* key, bool fallback = false) {
  if (!obj.isObject() || !obj.has(key)) return fallback;
  const Json& v = obj.at(key);
  return v.isBool() ? v.boolean : fallback;
}

Bytes utf8Bytes(const std::string& s) {
  return Bytes(s.begin(), s.end());
}

std::string escapeJson(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 4);
  for (char c : s) {
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(c);
    } else if (static_cast<unsigned char>(c) >= 0x20) {
      out.push_back(c);
    }
  }
  return out;
}

/** Extract line reference from a HAFAS `prodL` entry. */
std::string prodRefOf(const Json& prod) {
  if (prod.has("prodCtx") && prod.at("prodCtx").isObject()) {
    const std::string l = cleanStr(jsonStrField(prod.at("prodCtx"), "line"));
    if (!l.empty()) return l;
    const std::string lid = cleanStr(jsonStrField(prod.at("prodCtx"), "matchId"));
    if (!lid.empty()) return lid;
  }
  const std::string ns = cleanStr(jsonStrField(prod, "nameS"));
  if (!ns.empty()) return ns;
  return cleanStr(jsonStrField(prod, "name"));
}

/** Project point `(px, pz)` onto segment `(ax, az) -> (bx, bz)`, returning distance, t in [0,1], foot, tangent. */
struct SegProj {
  double dist = 1e18;
  double t = 0;
  double x = 0;
  double z = 0;
  double tx = 0;
  double tz = -1;
};

SegProj projectSeg(double px, double pz, double ax, double az, double bx, double bz) {
  const double dx = bx - ax;
  const double dz = bz - az;
  const double l2 = dx * dx + dz * dz;
  if (l2 < 1e-9) {
    return SegProj{std::hypot(px - ax, pz - az), 0.0, ax, az, 0.0, -1.0};
  }
  const double t = std::clamp(((px - ax) * dx + (pz - az) * dz) / l2, 0.0, 1.0);
  const double fx = ax + dx * t;
  const double fz = az + dz * t;
  const double len = std::sqrt(l2);
  return SegProj{std::hypot(px - fx, pz - fz), t, fx, fz, dx / len, dz / len};
}

}  // namespace

// ---------------------------------------------------------------- pure helpers

std::vector<std::pair<double, double>> decodeHafasPolyline(const std::string& enc) {
  std::vector<std::pair<double, double>> out;
  size_t idx = 0;
  int64_t lat = 0;
  int64_t lon = 0;
  while (idx < enc.size()) {
    bool ok = true;
    int64_t delta[2] = {0, 0};
    for (int k = 0; k < 2; k++) {
      int64_t result = 0;
      int shift = 0;
      while (idx < enc.size()) {
        const int b = static_cast<unsigned char>(enc[idx++]) - 63;
        if (b < 0) {
          ok = false;
          break;
        }
        result |= static_cast<int64_t>(b & 0x1f) << shift;
        shift += 5;
        if (b < 0x20 || shift > 50) break;
      }
      if (!ok) break;
      delta[k] = (result & 1) ? ~(result >> 1) : (result >> 1);
    }
    if (!ok) break;
    lat += delta[0];
    lon += delta[1];
    out.emplace_back(static_cast<double>(lat) * 1e-5, static_cast<double>(lon) * 1e-5);
  }
  return out;
}

std::optional<double> parseHafasTimeSec(const std::string& raw) {
  const std::string s = cleanStr(raw);
  if (s.size() != 6 && s.size() != 8) return std::nullopt;
  for (char c : s)
    if (c < '0' || c > '9') return std::nullopt;
  int dayOff = 0;
  size_t off = 0;
  if (s.size() == 8) {
    dayOff = (s[0] - '0') * 10 + (s[1] - '0');
    off = 2;
  }
  const int hh = (s[off] - '0') * 10 + (s[off + 1] - '0');
  const int mm = (s[off + 2] - '0') * 10 + (s[off + 3] - '0');
  const int ss = (s[off + 4] - '0') * 10 + (s[off + 5] - '0');
  return static_cast<double>(dayOff) * 86400.0 + static_cast<double>(hh) * 3600.0 + static_cast<double>(mm) * 60.0 + static_cast<double>(ss);
}

double hafasDirGeoToYaw(int dirGeo) {
  if (dirGeo < 0) return 0.0;
  // HAFAS dirGeo: 0..31 counterclockwise from East (0 = E, 8 = N, 16 = W, 24 = S).
  const double a = (static_cast<double>(dirGeo % 32) * (2.0 * PI_VAL)) / 32.0;
  const double dx = std::cos(a);    // +east
  const double dz = -std::sin(a);   // +south (-north)
  return std::atan2(-dx, -dz);      // DriveSim yaw: 0 = north (0, -1), + = left/west
}

bool worldOverlapsNvv(const WorldMetaJson& meta) {
  if (meta.maxX <= meta.minX || meta.maxZ <= meta.minZ) return false;
  const auto [latA, lonA] = worldToLatLon(meta.minX, meta.minZ);
  const auto [latB, lonB] = worldToLatLon(meta.maxX, meta.maxZ);
  const double minLat = std::min(latA, latB);
  const double maxLat = std::max(latA, latB);
  const double minLon = std::min(lonA, lonB);
  const double maxLon = std::max(lonA, lonB);
  // NVV (Nordhessischer VerkehrsVerbund) coverage: Kassel, Baunatal, North Hesse.
  constexpr double NVV_MIN_LAT = 50.80, NVV_MAX_LAT = 51.80;
  constexpr double NVV_MIN_LON = 8.70, NVV_MAX_LON = 10.30;
  return maxLat >= NVV_MIN_LAT && minLat <= NVV_MAX_LAT && maxLon >= NVV_MIN_LON && minLon <= NVV_MAX_LON;
}

std::string buildNvvJourneyGeoPosRequest(double nowMs, double minLat, double minLon, double maxLat, double maxLon, int maxJny) {
  std::string dateS, timeS;
  formatKasselDateTime(nowMs, dateS, timeS);
  const int llX = static_cast<int>(std::lround(minLon * 1e6));
  const int llY = static_cast<int>(std::lround(minLat * 1e6));
  const int urX = static_cast<int>(std::lround(maxLon * 1e6));
  const int urY = static_cast<int>(std::lround(maxLat * 1e6));
  std::ostringstream os;
  os << R"({"ver":"1.45","lang":"deu","auth":{"type":"AID","aid":"Kt8eNOH7poOUTSUV"},"client":{"id":"NVV","type":"WEB","name":"NVV","l":"vs_nvv"},"formatted":false,"svcReqL":[{"meth":"JourneyGeoPos","req":{"maxJny":)"
     << std::clamp(maxJny, 1, 500) << R"(,"onlyRT":false,"date":")" << dateS << R"(","time":")" << timeS
     << R"(","rect":{"llCrd":{"x":)" << llX << R"(,"y":)" << llY << R"(},"urCrd":{"x":)" << urX << R"(,"y":)" << urY
     << R"(}},"perSize":120000,"perStep":5000,"ageOfReport":true,"jnyFltrL":[{"type":"PROD","mode":"INC","value":"252"}]}}]})";
  return os.str();
}

std::string buildNvvLocGeoPosRequest(double lat, double lon, int maxDistM, int maxLoc) {
  const int cx = static_cast<int>(std::lround(lon * 1e6));
  const int cy = static_cast<int>(std::lround(lat * 1e6));
  std::ostringstream os;
  os << R"({"ver":"1.45","lang":"deu","auth":{"type":"AID","aid":"Kt8eNOH7poOUTSUV"},"client":{"id":"NVV","type":"WEB","name":"NVV","l":"vs_nvv"},"formatted":false,"svcReqL":[{"meth":"LocGeoPos","req":{"ring":{"cCrd":{"x":)"
     << cx << R"(,"y":)" << cy << R"(},"maxDist":)" << std::clamp(maxDistM, 50, 2000) << R"(},"getStops":true,"maxLoc":)"
     << std::clamp(maxLoc, 1, 20) << R"(}}]})";
  return os.str();
}

std::string buildNvvStationBoardRequest(double nowMs, const std::string& extId, int maxJny) {
  std::string dateS, timeS;
  formatKasselDateTime(nowMs, dateS, timeS);
  std::ostringstream os;
  os << R"({"ver":"1.45","lang":"deu","auth":{"type":"AID","aid":"Kt8eNOH7poOUTSUV"},"client":{"id":"NVV","type":"WEB","name":"NVV","l":"vs_nvv"},"formatted":false,"svcReqL":[{"meth":"StationBoard","req":{"type":"DEP","stbLoc":{"extId":")"
     << escapeJson(extId) << R"("},"date":")" << dateS << R"(","time":")" << timeS << R"(","maxJny":)"
     << std::clamp(maxJny, 1, 30) << R"(}}]})";
  return os.str();
}

NvvLiveKeyframe NvvLiveVehicle::sampleAt(double nowMs) const {
  if (frames.empty()) {
    return NvvLiveKeyframe{nowMs, lat, lon, x, z, yaw, 0, standing};
  }
  if (frames.size() == 1 || nowMs <= frames.front().timeMs) return frames.front();
  if (nowMs >= frames.back().timeMs) return frames.back();
  // Binary search bracketing keyframes [lo, lo + 1]
  size_t lo = 0;
  size_t hi = frames.size() - 1;
  while (lo + 1 < hi) {
    const size_t mid = (lo + hi) >> 1;
    if (frames[mid].timeMs <= nowMs) lo = mid;
    else hi = mid;
  }
  const NvvLiveKeyframe& a = frames[lo];
  const NvvLiveKeyframe& b = frames[lo + 1];
  const double span = b.timeMs - a.timeMs;
  const double t = span > 1e-3 ? std::clamp((nowMs - a.timeMs) / span, 0.0, 1.0) : 0.0;
  NvvLiveKeyframe out;
  out.timeMs = nowMs;
  out.lat = a.lat + (b.lat - a.lat) * t;
  out.lon = a.lon + (b.lon - a.lon) * t;
  out.x = a.x + (b.x - a.x) * t;
  out.z = a.z + (b.z - a.z) * t;
  const double dx = b.x - a.x;
  const double dz = b.z - a.z;
  const double stepD = std::hypot(dx, dz);
  out.standing = stepD < 1.5;
  out.yaw = stepD >= 1.0 ? std::atan2(-dx, -dz) : a.yaw;
  out.proc = static_cast<int>(std::lround(a.proc + (b.proc - a.proc) * t));
  return out;
}

std::vector<NvvLiveVehicle> parseNvvJourneyGeoPos(const std::string& jsonText, double fetchedAtMs) {
  std::vector<NvvLiveVehicle> out;
  Json root;
  if (!Json::parse(jsonText, root)) return out;
  if (!root.isObject() || !root.at("svcResL").isArray() || root.at("svcResL").array.empty()) return out;
  const Json& res0 = root.at("svcResL").array[0];
  if (!res0.isObject() || !res0.at("res").isObject()) return out;
  const Json& res = res0.at("res");
  if (!res.at("common").isObject() || !res.at("jnyL").isArray()) return out;

  const Json& common = res.at("common");
  const std::vector<Json>* prodL = common.at("prodL").isArray() ? &common.at("prodL").array : nullptr;
  const std::vector<Json>* locL = common.at("locL").isArray() ? &common.at("locL").array : nullptr;
  const std::vector<Json>* polyL = common.at("polyL").isArray() ? &common.at("polyL").array : nullptr;
  if (!prodL) return out;

  const double nowSec = berlinClock(fetchedAtMs).s;
  const std::vector<Json>& jnyL = res.at("jnyL").array;
  out.reserve(jnyL.size());

  for (size_t ji = 0; ji < jnyL.size(); ji++) {
    const Json& jny = jnyL[ji];
    if (!jny.isObject()) continue;
    const int prodX = static_cast<int>(jsonNumField(jny, "prodX", -1));
    if (prodX < 0 || static_cast<size_t>(prodX) >= prodL->size()) continue;
    const Json& prod = (*prodL)[static_cast<size_t>(prodX)];
    const int cls = static_cast<int>(jsonNumField(prod, "cls", 0));
    const std::string ref = prodRefOf(prod);
    const TransitKind kind = classifyNvvProduct(cls, ref);
    if (kind.empty() || ref.empty()) continue;

    NvvLiveVehicle v;
    v.jid = jsonStrField(jny, "jid");
    if (v.jid.empty()) v.jid = kind + ":" + ref + ":" + std::to_string(ji);
    v.kind = kind;
    v.ref = ref;
    v.dest = cleanStr(jsonStrField(jny, "dirTxt"));
    const int dirGeo = static_cast<int>(jsonNumField(jny, "dirGeo", -1));
    v.yaw = hafasDirGeoToYaw(dirGeo);

    bool hasPos = false;
    if (jny.at("pos").isObject()) {
      const double px = jsonNumField(jny.at("pos"), "x", 0.0);
      const double py = jsonNumField(jny.at("pos"), "y", 0.0);
      if (px != 0.0 && py != 0.0) {
        v.lon = px * 1e-6;
        v.lat = py * 1e-6;
        const auto [wx, wz] = latLonToWorld(v.lat, v.lon);
        v.x = wx;
        v.z = wz;
        hasPos = true;
      }
    }

    // Parse real-time delay & next stop from stopL
    if (jny.at("stopL").isArray()) {
      const std::vector<Json>& stopL = jny.at("stopL").array;
      bool pickedDelay = false;
      for (size_t si = 0; si < stopL.size(); si++) {
        const Json& st = stopL[si];
        if (!st.isObject()) continue;
        const std::optional<double> dS = parseHafasTimeSec(jsonStrField(st, "dTimeS"));
        const std::optional<double> dR = parseHafasTimeSec(jsonStrField(st, "dTimeR"));
        const std::optional<double> aS = parseHafasTimeSec(jsonStrField(st, "aTimeS"));
        const std::optional<double> aR = parseHafasTimeSec(jsonStrField(st, "aTimeR"));
        const std::optional<double> sched = dS ? dS : aS;
        const std::optional<double> rt = dR ? dR : aR;
        const double refTime = rt ? *rt : (sched ? *sched : -1.0);
        if (rt && sched && (!pickedDelay || refTime >= nowSec - 60.0)) {
          v.delaySec = static_cast<int>(std::lround(*rt - *sched));
          v.hasRealtime = true;
          pickedDelay = true;
        }
        if (jsonBoolField(st, "dCncl", false) || jsonBoolField(st, "aCncl", false)) {
          if (refTime >= nowSec - 60.0 && refTime <= nowSec + 300.0) v.cancelled = true;
        }
        if (v.nextStopSec < 0 && refTime >= nowSec - 30.0) {
          v.nextStopSec = refTime;
          const int lx = static_cast<int>(jsonNumField(st, "locX", -1));
          if (locL && lx >= 0 && static_cast<size_t>(lx) < locL->size()) {
            v.nextStop = cleanStr(jsonStrField((*locL)[static_cast<size_t>(lx)], "name"));
          }
        }
      }
    }

    // Parse 120-second trajectory animation keyframes (`ani`)
    if (jny.at("ani").isObject()) {
      const Json& ani = jny.at("ani");
      const std::vector<Json>* mSec = ani.at("mSec").isArray() ? &ani.at("mSec").array : nullptr;
      const std::vector<Json>* fLocX = ani.at("fLocX").isArray() ? &ani.at("fLocX").array : nullptr;
      const std::vector<Json>* tLocX = ani.at("tLocX").isArray() ? &ani.at("tLocX").array : nullptr;
      const std::vector<Json>* proc = ani.at("proc").isArray() ? &ani.at("proc").array : nullptr;
      const std::vector<Json>* dirArr = ani.at("dirGeo").isArray() ? &ani.at("dirGeo").array : nullptr;

      if (locL && fLocX && !fLocX->empty() && (*fLocX)[0].isNumber()) {
        const int fx = static_cast<int>((*fLocX)[0].number);
        if (fx >= 0 && static_cast<size_t>(fx) < locL->size()) v.fromStop = cleanStr(jsonStrField((*locL)[static_cast<size_t>(fx)], "name"));
      }
      if (locL && tLocX && !tLocX->empty() && (*tLocX)[0].isNumber()) {
        const int tx = static_cast<int>((*tLocX)[0].number);
        if (tx >= 0 && static_cast<size_t>(tx) < locL->size()) {
          const std::string tname = cleanStr(jsonStrField((*locL)[static_cast<size_t>(tx)], "name"));
          if (!tname.empty()) v.nextStop = tname;
        }
      }

      std::vector<std::pair<double, double>> polyPts;
      const Json& polyXL = ani.at("polyG").at("polyXL");
      if (polyL && polyXL.isArray() && !polyXL.array.empty() && polyXL.array[0].isNumber()) {
        const int px = static_cast<int>(polyXL.array[0].number);
        if (px >= 0 && static_cast<size_t>(px) < polyL->size()) {
          const std::string enc = jsonStrField((*polyL)[static_cast<size_t>(px)], "crdEncYX");
          if (!enc.empty()) polyPts = decodeHafasPolyline(enc);
        }
      }

      if (mSec && !mSec->empty()) {
        const size_t n = mSec->size();
        v.frames.reserve(n);
        for (size_t i = 0; i < n; i++) {
          if (!(*mSec)[i].isNumber()) continue;
          double lat = v.lat;
          double lon = v.lon;
          bool okCoord = hasPos;
          if (i < polyPts.size()) {
            lat = polyPts[i].first;
            lon = polyPts[i].second;
            okCoord = true;
          } else if (locL && fLocX && tLocX && proc && i < fLocX->size() && i < tLocX->size() && i < proc->size() &&
                     (*fLocX)[i].isNumber() && (*tLocX)[i].isNumber() && (*proc)[i].isNumber()) {
            const int fx = static_cast<int>((*fLocX)[i].number);
            const int tx = static_cast<int>((*tLocX)[i].number);
            if (fx >= 0 && tx >= 0 && static_cast<size_t>(fx) < locL->size() && static_cast<size_t>(tx) < locL->size()) {
              const Json& fl = (*locL)[static_cast<size_t>(fx)];
              const Json& tl = (*locL)[static_cast<size_t>(tx)];
              if (fl.at("crd").isObject() && tl.at("crd").isObject()) {
                const double fLon = jsonNumField(fl.at("crd"), "x", 0.0) * 1e-6;
                const double fLat = jsonNumField(fl.at("crd"), "y", 0.0) * 1e-6;
                const double tLon = jsonNumField(tl.at("crd"), "x", 0.0) * 1e-6;
                const double tLat = jsonNumField(tl.at("crd"), "y", 0.0) * 1e-6;
                if (fLon != 0.0 && tLon != 0.0) {
                  const double frac = std::clamp((*proc)[i].number / 100.0, 0.0, 1.0);
                  lat = fLat + (tLat - fLat) * frac;
                  lon = fLon + (tLon - fLon) * frac;
                  okCoord = true;
                }
              }
            }
          }
          if (!okCoord) continue;
          const auto [wx, wz] = latLonToWorld(lat, lon);
          NvvLiveKeyframe kf;
          kf.timeMs = fetchedAtMs + (*mSec)[i].number;
          kf.lat = lat;
          kf.lon = lon;
          kf.x = wx;
          kf.z = wz;
          kf.proc = proc && i < proc->size() && (*proc)[i].isNumber() ? static_cast<int>((*proc)[i].number) : 0;
          const int dg = dirArr && i < dirArr->size() && (*dirArr)[i].isNumber() ? static_cast<int>((*dirArr)[i].number) : dirGeo;
          kf.yaw = dg >= 0 ? hafasDirGeoToYaw(dg) : v.yaw;
          v.frames.push_back(kf);
        }
        // Derive smooth tangent headings and standing flags along the decoded keyframes.
        for (size_t i = 0; i < v.frames.size(); i++) {
          double dx = 0.0, dz = 0.0;
          bool moved = false;
          if (i + 1 < v.frames.size()) {
            dx = v.frames[i + 1].x - v.frames[i].x;
            dz = v.frames[i + 1].z - v.frames[i].z;
            if (std::hypot(dx, dz) >= 1.5) moved = true;
          }
          if (!moved && i > 0) {
            const double pdx = v.frames[i].x - v.frames[i - 1].x;
            const double pdz = v.frames[i].z - v.frames[i - 1].z;
            if (std::hypot(pdx, pdz) >= 1.5) {
              dx = pdx;
              dz = pdz;
              moved = true;
            }
          }
          if (moved) {
            v.frames[i].yaw = std::atan2(-dx, -dz);
            v.frames[i].standing = false;
          } else {
            v.frames[i].standing = true;
            // Inherit heading from the first future moving segment if currently standing at a stop.
            for (size_t j = i + 1; j < v.frames.size(); j++) {
              const double fdx = v.frames[j].x - v.frames[i].x;
              const double fdz = v.frames[j].z - v.frames[i].z;
              if (std::hypot(fdx, fdz) >= 3.0) {
                v.frames[i].yaw = std::atan2(-fdx, -fdz);
                break;
              }
            }
          }
        }
        if (!v.frames.empty()) {
          v.lat = v.frames.front().lat;
          v.lon = v.frames.front().lon;
          v.x = v.frames.front().x;
          v.z = v.frames.front().z;
          v.yaw = v.frames.front().yaw;
          v.standing = v.frames.front().standing;
          hasPos = true;
        }
      }
    }
    if (!hasPos) continue;
    out.push_back(std::move(v));
  }
  return out;
}

std::string pickNvvStopExtId(const std::string& jsonText, const std::string& wantName) {
  Json root;
  if (!Json::parse(jsonText, root)) return "";
  if (!root.isObject() || !root.at("svcResL").isArray() || root.at("svcResL").array.empty()) return "";
  const Json& res = root.at("svcResL").array[0].at("res");
  if (!res.isObject() || !res.at("locL").isArray() || res.at("locL").array.empty()) return "";
  const std::string want = normName(wantName);
  std::string bestId;
  double bestScore = 1e18;
  const std::vector<Json>& locL = res.at("locL").array;
  for (size_t i = 0; i < locL.size(); i++) {
    const Json& loc = locL[i];
    if (!loc.isObject()) continue;
    const std::string extId = jsonStrField(loc, "extId");
    if (extId.empty()) continue;
    const std::string name = normName(jsonStrField(loc, "name"));
    const double dist = jsonNumField(loc, "dist", 200.0);
    double score = dist;
    if (!want.empty() && !name.empty()) {
      if (name == want) score -= 500.0;
      else if (name.find(want) != std::string::npos || want.find(name) != std::string::npos) score -= 250.0;
    }
    if (score < bestScore) {
      bestScore = score;
      bestId = extId;
    }
  }
  return bestId;
}

std::vector<NvvLiveDeparture> parseNvvStationBoard(const std::string& jsonText, double nowMs) {
  std::vector<NvvLiveDeparture> out;
  Json root;
  if (!Json::parse(jsonText, root)) return out;
  if (!root.isObject() || !root.at("svcResL").isArray() || root.at("svcResL").array.empty()) return out;
  const Json& res = root.at("svcResL").array[0].at("res");
  if (!res.isObject() || !res.at("common").isObject() || !res.at("jnyL").isArray()) return out;
  const Json& common = res.at("common");
  if (!common.at("prodL").isArray()) return out;
  const std::vector<Json>& prodL = common.at("prodL").array;
  const double nowSec = berlinClock(nowMs).s;

  const std::vector<Json>& jnyL = res.at("jnyL").array;
  for (size_t i = 0; i < jnyL.size(); i++) {
    const Json& j = jnyL[i];
    if (!j.isObject() || !j.at("stbStop").isObject()) continue;
    const int prodX = static_cast<int>(jsonNumField(j, "prodX", -1));
    if (prodX < 0 || static_cast<size_t>(prodX) >= prodL.size()) continue;
    const Json& prod = prodL[static_cast<size_t>(prodX)];
    const int cls = static_cast<int>(jsonNumField(prod, "cls", 0));
    const std::string ref = prodRefOf(prod);
    const TransitKind kind = classifyNvvProduct(cls, ref);
    if (kind.empty() || ref.empty()) continue;

    const Json& st = j.at("stbStop");
    const std::optional<double> dS = parseHafasTimeSec(jsonStrField(st, "dTimeS"));
    const std::optional<double> dR = parseHafasTimeSec(jsonStrField(st, "dTimeR"));
    if (!dS && !dR) continue;
    const double sched = dS ? *dS : *dR;
    const double rt = dR ? *dR : sched;
    double wait = rt - nowSec;
    if (wait < -43200.0) wait += 86400.0;
    if (wait < -90.0) continue;

    NvvLiveDeparture dep;
    dep.kind = kind;
    dep.ref = ref;
    dep.dest = cleanStr(jsonStrField(j, "dirTxt"));
    dep.schedSec = sched;
    dep.rtSec = rt;
    dep.waitSec = std::max(0.0, wait);
    dep.delaySec = static_cast<int>(std::lround(rt - sched));
    dep.realtime = dR.has_value();
    dep.cancelled = jsonBoolField(st, "dCncl", false);
    out.push_back(std::move(dep));
  }
  std::stable_sort(out.begin(), out.end(), [](const NvvLiveDeparture& a, const NvvLiveDeparture& b) { return a.waitSec < b.waitSec; });
  return out;
}

std::optional<NvvTramMatch> matchNvvTramToRail(const NvvLiveVehicle& lv, const RailTraffic& rail, double maxDistM) {
  if (lv.kind != "tram") return std::nullopt;
  const std::string wantRef = normRef(lv.ref);
  if (wantRef.empty()) return std::nullopt;
  const double lfx = -std::sin(lv.yaw);
  const double lfz = -std::cos(lv.yaw);

  std::optional<NvvTramMatch> best;
  double bestScore = 1e18;

  for (size_t li = 0; li < rail.lines.size(); li++) {
    const RailLine& rl = rail.lines[li];
    if (normRef(rl.ref) != wantRef || rl.seq.empty()) continue;
    const bool destOk = destMatches(lv.dest, rl.to);

    for (size_t k = 0; k < rl.seq.size(); k++) {
      const PathDir& pd = rl.seq[k];
      if (pd.path < 0 || static_cast<size_t>(pd.path) >= rail.net.paths.size()) continue;
      const RailPath& p = rail.net.paths[static_cast<size_t>(pd.path)];
      const size_t nPts = p.pts.size() / 3;
      if (nPts < 2) continue;
      for (size_t i = 0; i + 1 < nPts; i++) {
        const double ax = p.pts[i * 3];
        const double az = p.pts[i * 3 + 2];
        const double bx = p.pts[(i + 1) * 3];
        const double bz = p.pts[(i + 1) * 3 + 2];
        // Fast bounding-box rejection
        if (lv.x < std::min(ax, bx) - maxDistM || lv.x > std::max(ax, bx) + maxDistM ||
            lv.z < std::min(az, bz) - maxDistM || lv.z > std::max(az, bz) + maxDistM)
          continue;
        const SegProj pr = projectSeg(lv.x, lv.z, ax, az, bx, bz);
        if (pr.dist > maxDistM) continue;
        const double tx = pr.tx * pd.dir;
        const double tz = pr.tz * pd.dir;
        const double dot = tx * lfx + tz * lfz;
        // Penalize opposite direction strongly so trams snap to the right-hand track of their travel direction.
        const double headingPen = lv.standing ? (1.0 - dot) * 8.0 : (1.0 - dot) * 35.0;
        const double destBonus = destOk ? -25.0 : 0.0;
        const double score = pr.dist + headingPen + destBonus;
        if (score < bestScore) {
          bestScore = score;
          const double s0 = i < p.cum.size() ? p.cum[i] : 0.0;
          const double s1 = i + 1 < p.cum.size() ? p.cum[i + 1] : p.len;
          const double s = std::clamp(s0 + (s1 - s0) * pr.t, 0.0, p.len);
          best = NvvTramMatch{static_cast<int>(li), pd.path, s, pd.dir, static_cast<int>(k), pr.x, pr.z, std::atan2(-tx, -tz), pr.dist};
        }
      }
    }
  }
  return best;
}

std::optional<NvvBusMatch> matchNvvBusToLine(
    const NvvLiveVehicle& lv,
    const BusLines& busLines,
    const std::function<std::shared_ptr<const std::vector<float>>(int way)>& wayCourse,
    double maxDistM) {
  if (lv.kind != "bus" || !wayCourse) return std::nullopt;
  const std::string wantRef = normRef(lv.ref);
  if (wantRef.empty()) return std::nullopt;
  const double lfx = -std::sin(lv.yaw);
  const double lfz = -std::cos(lv.yaw);

  std::optional<NvvBusMatch> best;
  double bestScore = 1e18;

  for (size_t li = 0; li < busLines.lines.size(); li++) {
    const BusLine* bl = busLines.lines[li];
    if (!bl || normRef(bl->ref) != wantRef || bl->ways.empty()) continue;
    const bool destOk = destMatches(lv.dest, bl->to);
    const int limit = std::min(static_cast<int>(bl->ways.size()), std::max(bl->end, static_cast<int>(bl->ways.size())));
    for (int k = 0; k < limit; k++) {
      const int w = bl->ways[static_cast<size_t>(k)];
      if (w < 0) continue;
      const auto course = wayCourse(w);
      if (!course || course->size() < 4) continue;
      const std::vector<float>& c = *course;
      double cum = 0.0;
      for (size_t i = 0; i + 3 < c.size(); i += 2) {
        const double ax = c[i], az = c[i + 1];
        const double bx = c[i + 2], bz = c[i + 3];
        const double segLen = std::hypot(bx - ax, bz - az);
        if (lv.x >= std::min(ax, bx) - maxDistM && lv.x <= std::max(ax, bx) + maxDistM &&
            lv.z >= std::min(az, bz) - maxDistM && lv.z <= std::max(az, bz) + maxDistM) {
          const SegProj pr = projectSeg(lv.x, lv.z, ax, az, bx, bz);
          if (pr.dist <= maxDistM) {
            const double dot = pr.tx * lfx + pr.tz * lfz;
            const double headingPen = lv.standing ? (1.0 - dot) * 8.0 : (1.0 - dot) * 35.0;
            const double destBonus = destOk ? -25.0 : 0.0;
            const double score = pr.dist + headingPen + destBonus;
            if (score < bestScore) {
              bestScore = score;
              best = NvvBusMatch{static_cast<int>(li), k, cum + segLen * pr.t, pr.x, pr.z, std::atan2(-pr.tx, -pr.tz), pr.dist};
            }
          }
        }
        cum += segLen;
      }
    }
  }
  return best;
}

// ---------------------------------------------------------------- NvvLiveFeed controller

void NvvLiveFeed::tick(double nowMs, bool realClock, const WorldMetaJson& meta) {
  if (!realClock || !worldOverlapsNvv(meta)) return;
  if (polling_) return;
  const double mono = plat::nowMs();
  if (mono - lastPollStartMs_ < POLL_MS) return;
  lastPollStartMs_ = mono;
  polling_ = true;

  // Cover Kassel + Baunatal core plus loaded map bounds (clamped within NVV North Hesse).
  const auto [latA, lonA] = worldToLatLon(meta.minX, meta.minZ);
  const auto [latB, lonB] = worldToLatLon(meta.maxX, meta.maxZ);
  const double minLat = std::clamp(std::min({51.18, latA, latB}) - 0.03, 50.80, 51.75);
  const double maxLat = std::clamp(std::max({51.38, latA, latB}) + 0.03, 50.85, 51.80);
  const double minLon = std::clamp(std::min({9.30, lonA, lonB}) - 0.03, 8.70, 10.25);
  const double maxLon = std::clamp(std::max({9.62, lonA, lonB}) + 0.03, 8.75, 10.30);

  poll(nowMs, minLat, minLon, maxLat, maxLon).detach();
}

Task<void> NvvLiveFeed::poll(double reqMs, double minLat, double minLon, double maxLat, double maxLon) {
  const std::shared_ptr<bool> guard = alive_;
  plat::Request req;
  req.url = ENDPOINT;
  req.method = "POST";
  req.headers.emplace_back("Content-Type", "text/plain");
  req.cache = "no-store";
  // 3.1.3: Raise maxJny from 250 to 500 so regional buses never crowd out trams in the Kassel/Baunatal bounding box.
  req.body = utf8Bytes(buildNvvJourneyGeoPosRequest(reqMs, minLat, minLon, maxLat, maxLon, 500));
  try {
    const plat::Response res = co_await plat::fetch(req);
    if (!*guard) co_return;
    polling_ = false;
    if (res.ok() && !res.body.empty()) {
      std::string text(res.body.begin(), res.body.end());
      const double recvMs = plat::dateMs();
      std::vector<NvvLiveVehicle> parsed;
#ifndef __EMSCRIPTEN__
      // 3.0.9 perf: Parse large NVV HAFAS JSON payloads on a worker thread so 20s polls never stall mobile UI/map frames.
      if (threadsAvailable() && !ThreadPool::inWorkerThread()) {
        Resolver<std::vector<NvvLiveVehicle>> parseJob;
        const long page = plat::native::beginBackground();
        ThreadPool::get().submit([text = std::move(text), recvMs, parseJob, page]() mutable {
          std::vector<NvvLiveVehicle> out = parseNvvJourneyGeoPos(text, recvMs);
          plat::native::finishBackground(page, [parseJob, out = std::move(out)]() mutable { parseJob.resolve(std::move(out)); });
        });
        parsed = co_await parseJob.task();
        if (!*guard) co_return;
      } else {
        parsed = parseNvvJourneyGeoPos(text, recvMs);
      }
#else
      parsed = parseNvvJourneyGeoPos(text, recvMs);
#endif
      if (!parsed.empty()) {
        vehicles_ = std::move(parsed);
        fetchedAtMs_ = recvMs;
        generation_++;
        if (onUpdate) {
          const std::function<void()> cb = onUpdate;
          cb();
        }
      }
    }
  } catch (...) {
    if (*guard) polling_ = false;
  }
}

bool NvvLiveFeed::fresh(double nowMs) const {
  if (vehicles_.empty() || fetchedAtMs_ <= 0) return false;
  const double age = nowMs - fetchedAtMs_;
  return age >= -15000.0 && age <= MAX_AGE_MS;
}

std::vector<NvvLiveVehicle> NvvLiveFeed::vehiclesAt(double nowMs) const {
  std::vector<NvvLiveVehicle> out;
  out.reserve(vehicles_.size());
  for (const NvvLiveVehicle& v : vehicles_) {
    NvvLiveVehicle cur = v;
    const NvvLiveKeyframe kf = v.sampleAt(nowMs);
    cur.lat = kf.lat;
    cur.lon = kf.lon;
    cur.x = kf.x;
    cur.z = kf.z;
    cur.yaw = kf.yaw;
    cur.standing = kf.standing;
    out.push_back(std::move(cur));
  }
  return out;
}

std::optional<NvvLiveVehicle> NvvLiveFeed::findAt(const std::string& jid, double nowMs) const {
  for (const NvvLiveVehicle& v : vehicles_) {
    if (v.jid == jid) {
      NvvLiveVehicle cur = v;
      const NvvLiveKeyframe kf = v.sampleAt(nowMs);
      cur.lat = kf.lat;
      cur.lon = kf.lon;
      cur.x = kf.x;
      cur.z = kf.z;
      cur.yaw = kf.yaw;
      cur.standing = kf.standing;
      return cur;
    }
  }
  return std::nullopt;
}

std::optional<std::vector<NvvLiveDeparture>> NvvLiveFeed::cachedStopDepartures(int placeId, double nowMs) const {
  auto it = stopCache_.find(placeId);
  if (it == stopCache_.end()) return std::nullopt;
  if (nowMs - it->second.fetchedAtMs > STOP_CACHE_MS) return std::nullopt;
  // Re-adjust waitSec relative to nowMs
  const double elapsedSec = std::max(0.0, (nowMs - it->second.fetchedAtMs) / 1000.0);
  std::vector<NvvLiveDeparture> out;
  for (NvvLiveDeparture d : it->second.list) {
    d.waitSec = std::max(0.0, d.waitSec - elapsedSec);
    out.push_back(std::move(d));
  }
  return out;
}

Task<std::vector<NvvLiveDeparture>> NvvLiveFeed::fetchStopDepartures(int placeId, double lat, double lon, const std::string& stopName, double nowMs) {
  if (const auto cached = cachedStopDepartures(placeId, nowMs)) co_return *cached;
  const std::shared_ptr<bool> guard = alive_;
  std::string extId;
  if (auto it = stopExtIds_.find(placeId); it != stopExtIds_.end()) extId = it->second;

  try {
    if (extId.empty()) {
      plat::Request locReq;
      locReq.url = ENDPOINT;
      locReq.method = "POST";
      locReq.headers.emplace_back("Content-Type", "text/plain");
      locReq.cache = "no-store";
      locReq.body = utf8Bytes(buildNvvLocGeoPosRequest(lat, lon, 300, 6));
      const plat::Response locRes = co_await plat::fetch(locReq);
      if (!*guard) co_return std::vector<NvvLiveDeparture>{};
      if (locRes.ok() && !locRes.body.empty()) {
        extId = pickNvvStopExtId(std::string(locRes.body.begin(), locRes.body.end()), stopName);
        if (!extId.empty()) stopExtIds_[placeId] = extId;
      }
    }
    if (extId.empty()) co_return std::vector<NvvLiveDeparture>{};

    plat::Request sbReq;
    sbReq.url = ENDPOINT;
    sbReq.method = "POST";
    sbReq.headers.emplace_back("Content-Type", "text/plain");
    sbReq.cache = "no-store";
    sbReq.body = utf8Bytes(buildNvvStationBoardRequest(nowMs, extId, 8));
    const plat::Response sbRes = co_await plat::fetch(sbReq);
    if (!*guard) co_return std::vector<NvvLiveDeparture>{};
    if (sbRes.ok() && !sbRes.body.empty()) {
      const double recvMs = plat::dateMs();
      std::vector<NvvLiveDeparture> deps = parseNvvStationBoard(std::string(sbRes.body.begin(), sbRes.body.end()), recvMs);
      stopCache_[placeId] = StopCacheEntry{recvMs, deps};
      co_return deps;
    }
  } catch (...) {
  }
  co_return std::vector<NvvLiveDeparture>{};
}

void NvvLiveFeed::injectSnapshot(std::vector<NvvLiveVehicle> vehicles, double fetchedAtMs) {
  vehicles_ = std::move(vehicles);
  fetchedAtMs_ = fetchedAtMs;
  generation_++;
  if (onUpdate) {
    const std::function<void()> cb = onUpdate;
    cb();
  }
}

}  // namespace fs
