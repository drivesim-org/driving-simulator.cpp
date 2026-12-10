// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/mapcutlines.h"

#include <algorithm>
#include <cmath>

namespace fs::patch {

namespace {

/** a list of numbers out of a JSON array (missing: empty) */
std::vector<double> nums(const Json& j) {
  std::vector<double> out;
  for (const Json& v : j.array) out.push_back(v.asNum());
  return out;
}

Json arr(const std::vector<double>& v) {
  Json a = Json::makeArray();
  for (const double x : v) a.push(x);
  return a;
}

Json arrI(const std::vector<int>& v) {
  Json a = Json::makeArray();
  for (const int x : v) a.push(x);
  return a;
}

/** a stretch of a line's ways or tracks: [k0, k1] */
struct Run {
  int k0 = 0;
  int k1 = -1;
};

/** The positions of a pattern that stay (`keep` per position), and what follows from them for pre / post. */
std::vector<size_t> keptPositions(const std::vector<int>& stopsOf, const std::vector<int>& stopOut) {
  std::vector<size_t> out;
  for (size_t q = 0; q < stopsOf.size(); q++) {
    const int s = stopsOf[q];
    if (s >= 0 && static_cast<size_t>(s) < stopOut.size() && stopOut[static_cast<size_t>(s)] >= 0) out.push_back(q);
  }
  return out;
}

}  // namespace

std::vector<int> busWays(const Json& line) {
  std::vector<int> out;
  long w = 0;
  for (const Json& d : line.at("w").array) {
    w += static_cast<long>(d.asNum());
    out.push_back(static_cast<int>(w));
  }
  return out;
}

Json encodeBusWays(const std::vector<int>& ways) {
  Json a = Json::makeArray();
  long prev = 0;
  for (const int w : ways) {
    a.push(static_cast<double>(w - prev));
    prev = w;
  }
  return a;
}

std::optional<std::vector<int>> shortenBusLine(Json& line, const std::function<WayFate(int way)>& fate, const std::function<int(int place)>& place,
                                               const std::function<std::string(int place)>& name) {
  const std::vector<int> ways = busWays(line);
  const int total = static_cast<int>(ways.size());
  const int E = line.has("end") ? std::clamp(static_cast<int>(line.at("end").asNum()), 0, total) : total;
  std::vector<WayFate> F;
  F.reserve(ways.size());
  for (const int w : ways) F.push_back(fate(w));
  // the stretches of the route that stay: a cut way ends a stretch (into the cut) or begins one (out of it)
  std::vector<Run> runs;
  Run cur;
  bool open = false;
  for (int k = 0; k < E; k++) {
    const WayFate& f = F[static_cast<size_t>(k)];
    if (f.out < 0) {
      if (open) runs.push_back(cur);
      open = false;
      continue;
    }
    if (f.cut < 0 && open) {
      runs.push_back(cur);
      open = false;
    }
    if (!open) {
      cur = Run{k, k};
      open = true;
    }
    cur.k1 = k;
    if (f.cut > 0) {
      runs.push_back(cur);
      open = false;
    }
  }
  if (open) runs.push_back(cur);
  // the stops: place, way, metres – each with what it becomes on a stretch
  const std::vector<double> st = nums(line.at("st"));
  const size_t nStops = st.size() / 3;
  const auto stays = [&](size_t q, const Run& r, double* m) {
    const int k = static_cast<int>(st[q * 3 + 1]);
    if (k < r.k0 || k > r.k1 || place(static_cast<int>(st[q * 3])) < 0) return false;
    const WayFate& f = F[static_cast<size_t>(k)];
    double mm = st[q * 3 + 2];
    if (f.cut > 0 && mm > f.keep) return false;
    if (f.cut < 0) {
      mm -= f.drop;
      if (mm < 0) return false;
    }
    if (m) *m = mm;
    return true;
  };
  int best = -1;
  size_t bestCount = 0;
  for (size_t r = 0; r < runs.size(); r++) {
    size_t c = 0;
    for (size_t q = 0; q < nStops; q++) c += stays(q, runs[r], nullptr) ? 1 : 0;
    if (c > bestCount) {
      bestCount = c;
      best = static_cast<int>(r);
    }
  }
  if (best < 0 || bestCount < 2) return std::nullopt;
  const Run r = runs[static_cast<size_t>(best)];
  // the way round from the route's end to where `back` begins: only where the stretch reaches the end and it stays whole
  bool round = r.k1 == E - 1 && E < total;
  for (int k = E; round && k < total; k++) round = F[static_cast<size_t>(k)].out >= 0 && F[static_cast<size_t>(k)].cut == 0;
  const bool toEnd = r.k1 == E - 1;
  std::vector<int> out;
  for (int k = r.k0; k <= r.k1; k++) {
    const int w = ways[static_cast<size_t>(k)];
    out.push_back(F[static_cast<size_t>(k)].out * 2 + (w & 1));
  }
  const int routeLen = static_cast<int>(out.size());
  if (round)
    for (int k = E; k < total; k++) out.push_back(F[static_cast<size_t>(k)].out * 2 + (ways[static_cast<size_t>(k)] & 1));
  line.set("w", encodeBusWays(out));
  if (round) line.set("end", routeLen);
  else line.object.erase("end");
  // (a line cut short does not go on as its `back` where it ended before)
  if (!(round || (toEnd && E == total))) line.object.erase("back");
  std::vector<int> stopOut(nStops, -1);
  Json nst = Json::makeArray();
  int kept = 0, first = -1, last = -1;
  for (size_t q = 0; q < nStops; q++) {
    double m = 0;
    if (!stays(q, r, &m)) continue;
    const int p = place(static_cast<int>(st[q * 3]));
    nst.push(p);
    nst.push(static_cast<int>(st[q * 3 + 1]) - r.k0);
    nst.push(std::round(m * 10) / 10);
    stopOut[q] = kept++;
    if (first < 0) first = p;
    last = p;
  }
  line.set("st", std::move(nst));
  if (name) {
    const std::string a = name(first), b = name(last);
    if (!a.empty()) line.set("from", a);
    if (!b.empty()) line.set("to", b);
  }
  return stopOut;
}

bool shortenBusTimetable(Json& entry, const std::vector<int>& stopOut) {
  // `s`: one place per stop of the line, in the line's order – kept where the stop stays
  const std::vector<double> s = nums(entry.at("s"));
  if (s.size() != stopOut.size()) return false;
  std::vector<double> ns;
  for (size_t q = 0; q < s.size(); q++)
    if (stopOut[q] >= 0) ns.push_back(s[q]);
  Json patterns = Json::makeArray();
  for (const Json& p0 : entry.at("patterns").array) {
    Json p = p0;
    // j: the stops by their place in `s`, the first as it is, each next as the step
    std::vector<int> J;
    long acc = 0;
    for (const Json& v : p.at("j").array) {
      acc += static_cast<long>(v.asNum());
      J.push_back(static_cast<int>(acc));
    }
    const std::vector<size_t> P = keptPositions(J, stopOut);
    if (P.size() < 2) continue;
    const std::vector<double> d = nums(p.at("d"));
    std::vector<double> A(J.size(), 0);
    for (size_t q = 0; q < J.size(); q++) A[q] = (q > 0 ? A[q - 1] : 0) + (q < d.size() ? d[q] : 0);
    std::vector<int> nj;
    std::vector<double> nd;
    int prev = 0;
    for (size_t i = 0; i < P.size(); i++) {
      const int now = stopOut[static_cast<size_t>(J[P[i]])];
      nj.push_back(i == 0 ? now : now - prev);
      prev = now;
      nd.push_back(i == 0 ? 0 : A[P[i]] - A[P[i - 1]]);
    }
    p.set("j", arrI(nj));
    p.set("d", arr(nd));
    if (p.has("w")) {
      const std::vector<double> w = nums(p.at("w"));
      std::vector<double> nw;
      for (const size_t q : P) nw.push_back(q < w.size() ? w[q] : 0);
      p.set("w", arr(nw));
    }
    // to: [k, dest] from stop k on – the one in effect at each stop kept, the same ones merged
    {
      const std::vector<double> to = nums(p.at("to"));
      std::vector<int> nt;
      int was = -1;
      for (size_t i = 0; i < P.size(); i++) {
        int dest = -1;
        for (size_t k = 0; k + 1 < to.size(); k += 2)
          if (to[k] <= static_cast<double>(P[i])) dest = static_cast<int>(to[k + 1]);
        if (dest >= 0 && dest != was) {
          nt.push_back(static_cast<int>(i));
          nt.push_back(dest);
          was = dest;
        }
      }
      p.set("to", arrI(nt));
    }
    if (P.front() > 0) p.set("pre", 1);
    if (P.back() + 1 < J.size()) p.set("post", 1);
    // t: when the trips leave the first stop – now the first kept one, that much later
    const double shift = A[P.front()];
    if (shift != 0 && p.at("t").isArray()) {
      Json t = p.at("t");
      for (Json& day : t.array)
        if (day.isArray() && !day.array.empty()) day.array[0] = Json(day.array[0].asNum() + shift);
      p.set("t", std::move(t));
    }
    patterns.push(std::move(p));
  }
  if (patterns.array.empty()) return false;
  entry.set("s", arr(ns));
  entry.set("patterns", std::move(patterns));
  return true;
}

std::optional<std::vector<int>> shortenTramLine(Json& line, const std::function<int(int rail)>& rail) {
  const std::vector<Json>& paths = line.at("paths").array;
  std::vector<Run> runs;
  Run cur;
  bool open = false;
  for (int k = 0; k < static_cast<int>(paths.size()); k++) {
    const Json& p = paths[static_cast<size_t>(k)];
    const bool ok = !p.array.empty() && rail(static_cast<int>(p.array[0].asNum())) >= 0;
    if (!ok) {
      if (open) runs.push_back(cur);
      open = false;
      continue;
    }
    if (!open) cur = Run{k, k};
    open = true;
    cur.k1 = k;
  }
  if (open) runs.push_back(cur);
  const std::vector<Json>& stops = line.at("stops").array;
  const auto onRun = [&](size_t q, const Run& r) {
    if (stops[q].array.empty()) return false;
    const int t = static_cast<int>(stops[q].array[0].asNum());
    for (int k = r.k0; k <= r.k1; k++)
      if (static_cast<int>(paths[static_cast<size_t>(k)].array[0].asNum()) == t) return true;
    return false;
  };
  int best = -1;
  size_t bestCount = 0;
  for (size_t r = 0; r < runs.size(); r++) {
    size_t c = 0;
    for (size_t q = 0; q < stops.size(); q++) c += onRun(q, runs[r]) ? 1 : 0;
    if (c > bestCount) {
      bestCount = c;
      best = static_cast<int>(r);
    }
  }
  if (best < 0 || bestCount < 2) return std::nullopt;
  const Run r = runs[static_cast<size_t>(best)];
  Json np = Json::makeArray();
  for (int k = r.k0; k <= r.k1; k++) {
    Json p = paths[static_cast<size_t>(k)];
    p.array[0] = Json(rail(static_cast<int>(p.array[0].asNum())));
    np.push(std::move(p));
  }
  std::vector<int> stopOut(stops.size(), -1);
  Json ns = Json::makeArray();
  int kept = 0;
  for (size_t q = 0; q < stops.size(); q++) {
    if (!onRun(q, r)) continue;
    Json s = stops[q];
    s.array[0] = Json(rail(static_cast<int>(s.array[0].asNum())));
    ns.push(std::move(s));
    stopOut[q] = kept++;
  }
  line.set("paths", std::move(np));
  line.set("stops", std::move(ns));
  return stopOut;
}

bool shortenTramTimetable(Json& entry, const std::vector<int>& stopOut) {
  Json patterns = Json::makeArray();
  for (const Json& p0 : entry.at("patterns").array) {
    Json p = p0;
    std::vector<int> J;
    for (const Json& v : p.at("j").array) J.push_back(static_cast<int>(v.asNum()));
    const std::vector<size_t> P = keptPositions(J, stopOut);
    if (P.size() < 2) continue;
    const std::vector<double> s = nums(p.at("s")), d = nums(p.at("d"));
    const double shift = P.front() < d.size() ? d[P.front()] : 0;
    std::vector<double> ns, nd;
    std::vector<int> nj;
    for (const size_t q : P) {
      if (q < s.size()) ns.push_back(s[q]);
      nj.push_back(stopOut[static_cast<size_t>(J[q])]);
      nd.push_back((q < d.size() ? d[q] : 0) - shift);
    }
    p.set("s", arr(ns));
    p.set("j", arrI(nj));
    p.set("d", arr(nd));
    if (p.has("a")) {
      const std::vector<double> a = nums(p.at("a"));
      std::vector<double> na;
      for (const size_t q : P) na.push_back((q < a.size() ? a[q] : 0) - shift);
      p.set("a", arr(na));
    }
    if (P.front() > 0) p.set("pre", 1);
    if (P.back() + 1 < J.size()) p.set("post", 1);
    if (shift != 0 && p.at("t").isArray()) {
      Json t = p.at("t");
      for (Json& day : t.array)
        for (Json& v : day.array) v = Json(v.asNum() + shift);
      p.set("t", std::move(t));
    }
    patterns.push(std::move(p));
  }
  if (patterns.array.empty()) return false;
  entry.set("patterns", std::move(patterns));
  return true;
}

void joinBusLines(Json& a, const Json& b) {
  std::vector<int> wa = busWays(a);
  if (a.has("end")) wa.resize(std::min(wa.size(), static_cast<size_t>(std::max(0.0, a.at("end").asNum()))));
  const int lenA = static_cast<int>(wa.size());
  const std::vector<int> wb = busWays(b);
  std::vector<int> all = wa;
  all.insert(all.end(), wb.begin(), wb.end());
  a.set("w", encodeBusWays(all));
  if (b.has("end")) a.set("end", lenA + static_cast<int>(b.at("end").asNum()));
  else a.object.erase("end");
  Json st = a.at("st").isArray() ? a.at("st") : Json::makeArray();
  const std::vector<double> sb = nums(b.at("st"));
  for (size_t q = 0; q + 2 < sb.size(); q += 3) {
    st.push(sb[q]);
    st.push(sb[q + 1] + lenA);
    st.push(sb[q + 2]);
  }
  a.set("st", std::move(st));
  if (b.has("back")) a.set("back", b.at("back"));
  else a.object.erase("back");
  if (b.has("to")) a.set("to", b.at("to"));
}

void joinBusTimetables(Json& a, const Json& b, const std::vector<int>& aPlaces) {
  if (!a.at("s").isArray()) {
    a.set("s", arrI(aPlaces));
    if (!a.at("patterns").isArray()) a.set("patterns", Json::makeArray());
  }
  const int offset = static_cast<int>(a.at("s").array.size());
  Json s = a.at("s");
  for (const Json& v : b.at("s").array) s.push(v);
  a.set("s", std::move(s));
  Json patterns = a.at("patterns");
  for (const Json& p0 : b.at("patterns").array) {
    Json p = p0;
    if (p.at("j").isArray() && !p.at("j").array.empty()) p.object["j"].array[0] = Json(p.at("j").array[0].asNum() + offset);
    patterns.push(std::move(p));
  }
  a.set("patterns", std::move(patterns));
}

}  // namespace fs::patch
