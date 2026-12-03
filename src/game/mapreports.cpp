// SPDX-License-Identifier: AGPL-3.0-only
// 2.1.2 (not in 1.7.7): see game/mapreports.h
#include "game/mapreports.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <optional>
#include <random>

#include "core/date.h"
#include "core/js.h"
#include "i18n/unicode.h"
#include "platform/json.h"

namespace fs {

namespace {

/** the protocol's path prefix (net/client.ts API) */
const char* const API = "/api/v1";
/** where net/client.ts keeps the tokens: { "<server url>": "<token>" } */
const char* const TOKENS_KEY = "fahrsim.server.tokens";

/** At most `n` UTF-16 units of a text (as the server counts a JavaScript string's length), whole characters only. */
std::string upTo(const std::string& s, size_t n) {
  if (i18n::utf16Length(s) <= n) return s;
  std::u16string u = i18n::toUtf16(s);
  u.resize(n);
  // (half of a surrogate pair is no character)
  if (!u.empty() && u.back() >= 0xd800 && u.back() <= 0xdbff) u.pop_back();
  return i18n::fromUtf16(u);
}

/** control characters become spaces, trimmed (as the server cleans what it is sent) */
std::string clean(const std::string& s) {
  std::string out = s;
  for (char& c : out)
    if ((static_cast<unsigned char>(c) < 0x20) || c == 0x7f) c = ' ';
  return trim(out);
}

void writeReport(JsonWriter& w, const MapReport& r, bool forServer) {
  w.beginObject();
  w.key("id");
  w.string(r.id);
  w.key("lat");
  w.number(r.lat);
  w.key("lon");
  w.number(r.lon);
  w.key("x");
  w.number(r.x);
  w.key("y");
  w.number(r.y);
  w.key("z");
  w.number(r.z);
  w.key("region");
  w.string(r.region);
  w.key("category");
  w.string(r.category);
  w.key("note");
  w.string(upTo(clean(r.note), MAP_REPORT_NOTE));
  w.key("version");
  w.string(upTo(r.version, 32));
  w.key("time");
  w.string(mapReportTime(r.time));
  if (!forServer) {
    w.key("hit");
    w.string(r.hit);
    w.key("ms");
    w.number(r.time);
    w.key("sent");
    w.boolean(r.sent);
    w.key("serverId");
    w.string(r.serverId);
  }
  w.endObject();
}

bool isIdChar(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; }

bool validId(const std::string& id) { return id.size() >= 8 && id.size() <= 40 && std::all_of(id.begin(), id.end(), isIdChar); }

}  // namespace

std::string mapReportTime(double ms) {
  const DateFields f = utcFields(ms);
  char buf[40];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", f.year, f.month + 1, f.date, f.hours, f.minutes, f.seconds, f.milliseconds);
  return buf;
}

std::string newMapReportId() {
  // (std::random_device: the game's own stream – core/random.h – is seeded for tests and must not be disturbed)
  static std::mt19937_64 gen{(static_cast<uint64_t>(std::random_device{}()) << 32) ^ std::random_device{}() ^ static_cast<uint64_t>(plat::dateMs())};
  static const char* const ABC = "abcdefghijklmnopqrstuvwxyz0123456789";
  std::string id = "mr-";
  for (int i = 0; i < 16; i++) id += ABC[gen() % 36];
  return id;
}

bool mapReportCategory(std::string_view c) {
  for (const char* k : MAP_REPORT_CATEGORIES)
    if (c == k) return true;
  return false;
}

std::string mapReportsToJson(const std::vector<MapReport>& list) {
  JsonWriter w;
  w.beginArray();
  for (const MapReport& r : list) writeReport(w, r, false);
  w.endArray();
  return w.take();
}

std::vector<MapReport> mapReportsFromJson(std::string_view text) {
  std::vector<MapReport> out;
  Json j;
  if (!Json::parse(text, j) || !j.isArray()) return out;
  for (const Json& e : j.array) {
    if (!e.isObject()) continue;
    MapReport r;
    r.id = e.at("id").isString() ? e.at("id").str : "";
    r.category = e.at("category").isString() ? e.at("category").str : "";
    if (!validId(r.id) || !mapReportCategory(r.category)) continue;
    bool numbers = true;
    for (const auto& [key, to] : {std::pair<const char*, double*>{"x", &r.x}, {"y", &r.y}, {"z", &r.z}, {"lat", &r.lat}, {"lon", &r.lon}, {"ms", &r.time}}) {
      if (!e.at(key).isNumber() || !std::isfinite(e.at(key).number)) numbers = false;
      else *to = e.at(key).number;
    }
    if (!numbers) continue;
    r.hit = e.at("hit").isString() ? e.at("hit").str : "";
    r.region = e.at("region").isString() ? e.at("region").str : "";
    r.note = e.at("note").isString() ? e.at("note").str : "";
    r.version = e.at("version").isString() ? e.at("version").str : "";
    r.sent = e.at("sent").isBool() && e.at("sent").boolean;
    r.serverId = e.at("serverId").isString() ? e.at("serverId").str : "";
    out.push_back(std::move(r));
  }
  return out;
}

std::string mapReportsGeoJson(const std::vector<MapReport>& list) {
  JsonWriter w;
  w.beginObject();
  w.key("type");
  w.string("FeatureCollection");
  w.key("features");
  w.beginArray();
  for (const MapReport& r : list) {
    w.beginObject();
    w.key("type");
    w.string("Feature");
    w.key("geometry");
    w.beginObject();
    w.key("type");
    w.string("Point");
    w.key("coordinates");
    w.beginArray();
    w.number(std::round(r.lon * 1e7) / 1e7);
    w.number(std::round(r.lat * 1e7) / 1e7);
    w.endArray();
    w.endObject();
    w.key("properties");
    writeReport(w, r, false);
    w.endObject();
  }
  w.endArray();
  w.endObject();
  return w.take();
}

std::string mapReportBody(const MapReport& r) {
  JsonWriter w;
  writeReport(w, r, true);
  return w.take();
}

std::string mapReportServer(const std::string& raw) {
  std::string s = trim(raw);
  if (s.empty()) return OFFICIAL_SERVER;
  if (toLowerAscii(s) == NO_SERVER) return "";
  // a scheme? (`/^[a-z][a-z0-9+.-]*:\/\//i`)
  const size_t sep = s.find("://");
  bool scheme = sep != std::string::npos && sep > 0 && std::isalpha(static_cast<unsigned char>(s[0]));
  for (size_t i = 0; scheme && i < sep; i++) {
    const char c = s[i];
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '+' && c != '.' && c != '-') scheme = false;
  }
  if (!scheme) {
    const std::string low = toLowerAscii(s);
    bool ip = true;
    int dots = 0;
    for (size_t i = 0; i < low.size() && low[i] != '/' && low[i] != ':'; i++) {
      if (low[i] == '.') dots++;
      else if (!std::isdigit(static_cast<unsigned char>(low[i]))) ip = false;
    }
    const bool local = startsWith(low, "localhost") || startsWith(low, "127.") || startsWith(low, "[::1]") || (ip && dots == 3);
    s = (local ? "http://" : "https://") + s;
  }
  const size_t at = s.find("://");
  const std::string proto = toLowerAscii(s.substr(0, at));
  if (proto != "http" && proto != "https") return "";
  std::string rest = s.substr(at + 3);
  // no query, no fragment
  const size_t qf = rest.find_first_of("?#");
  if (qf != std::string::npos) rest = rest.substr(0, qf);
  const size_t slash = rest.find('/');
  const std::string host = rest.substr(0, slash);
  std::string path = slash == std::string::npos ? "" : rest.substr(slash);
  if (host.empty() || host.find('@') != std::string::npos || host.find(' ') != std::string::npos) return "";
  while (!path.empty() && path.back() == '/') path.pop_back();
  if (endsWith(path, API)) path.resize(path.size() - std::string(API).size());
  return proto + "://" + toLowerAscii(host) + path;
}

std::string mapReportToken(const std::string& server) {
  if (server.empty()) return "";
  const std::optional<std::string> raw = plat::localStorage().getItem(TOKENS_KEY);
  Json j;
  if (!raw || !Json::parse(*raw, j) || !j.isObject()) return "";
  const Json& t = j.at(server);
  // (validToken: at least 8 letters, digits, '-', '_' or '.')
  if (!t.isString() || t.str.size() < 8 || t.str.size() > 200) return "";
  for (const char c : t.str)
    if (!isIdChar(c) && c != '.') return "";
  return t.str;
}

plat::Request mapReportRequest(const MapReport& r, const std::string& server, const std::string& token) {
  plat::Request req;
  req.url = server + API + "/map-reports";
  req.method = "POST";
  req.headers.push_back({"Content-Type", "application/json"});
  if (!token.empty()) req.headers.push_back({"Authorization", "Bearer " + token});
  const std::string body = mapReportBody(r);
  req.body.assign(body.begin(), body.end());
  req.cache = "no-store";
  return req;
}

// ---------------------------------------------------------------------------------------------

MapReports::MapReports(bool load) {
  if (!load) return;
  const std::optional<std::string> raw = plat::localStorage().getItem(MAP_REPORTS_KEY);
  if (raw) list = mapReportsFromJson(*raw);
}

const MapReport& MapReports::add(MapReport r) {
  if (!validId(r.id)) r.id = newMapReportId();
  if (r.time == 0) r.time = plat::dateMs();
  if (!mapReportCategory(r.category)) r.category = "other";
  r.note = upTo(clean(r.note), MAP_REPORT_NOTE);
  list.insert(list.begin(), std::move(r));
  if (list.size() > MAP_REPORTS_KEPT) list.resize(MAP_REPORTS_KEPT);
  save();
  if (onChange) onChange();
  return list.front();
}

bool MapReports::remove(const std::string& id) {
  const auto it = std::find_if(list.begin(), list.end(), [&id](const MapReport& r) { return r.id == id; });
  if (it == list.end()) return false;
  list.erase(it);
  save();
  if (onChange) onChange();
  return true;
}

MapReport* MapReports::byId(const std::string& id) {
  for (MapReport& r : list)
    if (r.id == id) return &r;
  return nullptr;
}

size_t MapReports::pending() const {
  return static_cast<size_t>(std::count_if(list.begin(), list.end(), [](const MapReport& r) { return !r.sent; }));
}

bool MapReports::save() const { return plat::localStorage().setItem(MAP_REPORTS_KEY, mapReportsToJson(list)); }

Task<MapReportSend> sendMapReports(std::shared_ptr<MapReports> reports, std::string serverRaw, MapReportFetch fetch) {
  MapReportSend out;
  const std::string server = mapReportServer(serverRaw);
  if (!reports || server.empty()) {
    out.unsupported = true;
    co_return out;
  }
  if (reports->sending) co_return out;
  reports->sending = true;
  const auto ask = [&fetch](plat::Request req) { return fetch ? fetch(std::move(req)) : plat::fetch(std::move(req)); };
  // does it take map reports? (features are discovered, never assumed – server/PROTOCOL.md; asked once per server)
  if (reports->askedServer != server) {
    plat::Request info;
    info.url = server + API + "/info";
    info.cache = "no-store";
    const plat::Response res = co_await ask(std::move(info));
    Json j;
    bool takes = false;
    if (res.ok() && Json::parse(res.text(), j) && j.at("capabilities").isArray())
      for (const Json& c : j.at("capabilities").array)
        if (c.isString() && c.str == "mapReports") takes = true;
    // (no answer at all: asked again next time)
    if (res.status != 0) reports->askedServer = server;
    reports->serverTakes = takes;
    if (!takes) {
      reports->sending = false;
      out.unsupported = true;
      co_return out;
    }
  } else if (!reports->serverTakes) {
    reports->sending = false;
    out.unsupported = true;
    co_return out;
  }
  const std::string token = mapReportToken(server);
  // (by id: the list may change while an answer comes – a report deleted meanwhile is not looked for)
  std::vector<std::string> ids;
  for (const MapReport& r : reports->list)
    if (!r.sent) ids.push_back(r.id);
  // the oldest first
  std::reverse(ids.begin(), ids.end());
  for (const std::string& id : ids) {
    const MapReport* r = reports->byId(id);
    if (!r) continue;
    const plat::Response res = co_await ask(mapReportRequest(*r, server, token));
    MapReport* now = reports->byId(id);
    Json j;
    if (res.ok() && Json::parse(res.text(), j) && j.at("report").isObject()) {
      out.sent++;
      if (now) {
        now->sent = true;
        now->serverId = j.at("report").at("id").asStr();
      }
    } else {
      out.failed++;
      // (no answer: the server is gone for now – the rest waits for the next time)
      if (res.status == 0) break;
    }
  }
  reports->sending = false;
  reports->save();
  if (reports->onChange) reports->onChange();
  co_return out;
}

}  // namespace fs
