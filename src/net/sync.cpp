// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/net/sync.ts @ v1.7.7
#include "net/sync.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "game/exam/learnstore.h"
#include "game/gpstracker.h"
#include "game/routeplanner.h"
#include "net/client.h"

namespace fs::net {

namespace {

std::vector<Json> arr(const Json& v) { return v.isArray() ? v.array : std::vector<Json>(); }
const Json& objOf(const Json& v) {
  static const Json empty = Json::makeObject();
  return v.isObject() ? v : empty;
}
std::string str(const Json& v) { return v.isString() ? v.str : ""; }
double num(const Json& v) { return v.isNumber() && std::isfinite(v.number) ? v.number : 0; }
Json arrJson(std::vector<Json> v) {
  Json j = Json::makeArray();
  j.array = std::move(v);
  return j;
}

Json readJson(plat::Storage& store, const std::string& key) {
  const std::optional<std::string> raw = store.getItem(key);
  Json j;
  if (!raw || raw->empty() || !Json::parse(*raw, j)) return Json();
  return j;
}

void writeJson(plat::Storage& store, const std::string& key, const Json& v) {
  // (full or not allowed: the server keeps it)
  store.setItem(key, v.stringify());
}

using Sort = std::function<bool(const Json& a, const Json& b)>;

/** a list kind kept under one key: merged by item key, sorted, cut to a length */
KindDef listKind(const std::string& kind, const std::string& key, std::function<std::string(const Json&)> itemKey, size_t keep, Sort sort = nullptr) {
  KindDef d;
  d.kind = kind;
  d.read = [key](plat::Storage& s) {
    Json v = readJson(s, key);
    return v.isArray() ? v : Json();
  };
  d.write = [key](plat::Storage& s, const Json& v) { writeJson(s, key, v); };
  d.merge = [itemKey, keep, sort](const Json& base, const Json& local, const Json& remote) {
    const Json b = arrJson(arr(base));
    std::vector<Json> m = mergeLists(base.isNull() ? nullptr : &b, arr(local), arr(remote), itemKey);
    if (sort) std::stable_sort(m.begin(), m.end(), sort);
    if (m.size() > keep) m.resize(keep);
    return arrJson(std::move(m));
  };
  return d;
}

/** (str(obj(b).date).localeCompare(str(obj(a).date)): the newest first) */
bool byDateDesc(const Json& a, const Json& b) { return str(objOf(b).at("date")) < str(objOf(a).at("date")); }

std::string at(const Json& o) { return jsStr(jsRound(num(o.at("x")))) + "|" + jsStr(jsRound(num(o.at("z")))); }

const char* const SETTINGS_KEY = "fahrsim-baunatal.settings.v2";
/** when the settings or the layers were last changed here (ms): the stamps of newest-wins */
const char* const STAMPS_KEY = "fahrsim.sync.stamps";

Json stamps(plat::Storage& s) { return objOf(readJson(s, STAMPS_KEY)); }

/** The newer of two stamped documents ({t: ms, v}); the local one when they are equally old. */
Json newest(const Json& local, const Json& remote) {
  if (remote.isNull()) return local;
  if (local.isNull()) return remote;
  return num(remote.at("t")) > num(local.at("t")) ? remote : local;
}

KindDef newestKind(const std::string& kind, const std::string& key, std::function<Json(const Json& all)> pick, std::function<Json(const Json& local, const Json& remote)> apply) {
  KindDef d;
  d.kind = kind;
  d.read = [kind, key, pick](plat::Storage& s) {
    const Json v = readJson(s, key);
    if (!v.isObject() && !v.isArray()) return Json();
    Json doc = Json::makeObject();
    doc.set("t", num(stamps(s).at(kind)));
    doc.set("v", pick(objOf(v)));
    return doc;
  };
  d.write = [kind, key, apply](plat::Storage& s, const Json& data) {
    const Json& doc = objOf(data);
    writeJson(s, key, apply(objOf(readJson(s, key)), objOf(doc.at("v"))));
    stampLocal(s, kind, num(doc.at("t")));
  };
  d.merge = [](const Json&, const Json& local, const Json& remote) {
    Json l, r;
    if (!local.isNull()) {
      l = Json::makeObject();
      l.set("t", num(objOf(local).at("t")));
      l.set("v", objOf(objOf(local).at("v")));
    }
    if (remote.isObject() || remote.isArray()) {
      r = Json::makeObject();
      r.set("t", num(objOf(remote).at("t")));
      r.set("v", objOf(objOf(remote).at("v")));
    }
    return newest(l, r);
  };
  return d;
}

bool isDevice(const std::string& k) { return std::find(DEVICE_SETTINGS.begin(), DEVICE_SETTINGS.end(), k) != DEVICE_SETTINGS.end(); }

std::vector<KindDef> makeKinds() {
  std::vector<KindDef> out;
  // the tours driven (game/tourlog.h) – by when
  out.push_back(listKind("tours", "fahrsim.tours", [](const Json& t) { return str(objOf(t).at("date")); }, 40, byDateDesc));
  // the places looked for and the ways started (game/history.h)
  {
    KindDef d;
    d.kind = "history";
    d.read = [](plat::Storage& s) {
      const Json p = readJson(s, "fahrsim.places");
      const Json w = readJson(s, "fahrsim.ways");
      if (p.isNull() && w.isNull()) return Json();
      Json doc = Json::makeObject();
      doc.set("places", arrJson(arr(p)));
      doc.set("ways", arrJson(arr(w)));
      return doc;
    };
    d.write = [](plat::Storage& s, const Json& v) {
      writeJson(s, "fahrsim.places", arrJson(arr(objOf(v).at("places"))));
      writeJson(s, "fahrsim.ways", arrJson(arr(objOf(v).at("ways"))));
    };
    d.merge = [](const Json& base, const Json& local, const Json& remote) {
      const auto placeKey = [](const Json& p) { return str(objOf(p).at("name")) + "|" + at(objOf(p)); };
      const auto wayKey = [](const Json& w) {
        std::string k;
        bool first = true;
        for (const Json& p : arr(objOf(w).at("stops"))) {
          k += (first ? "" : ";") + str(objOf(p).at("name")) + "|" + at(objOf(p));
          first = false;
        }
        return k;
      };
      const Json bp = arrJson(arr(objOf(base).at("places")));
      const Json bw = arrJson(arr(objOf(base).at("ways")));
      std::vector<Json> places = mergeLists(base.isNull() ? nullptr : &bp, arr(objOf(local).at("places")), arr(objOf(remote).at("places")), placeKey);
      std::stable_sort(places.begin(), places.end(), byDateDesc);
      if (places.size() > 12) places.resize(12);
      std::vector<Json> ways = mergeLists(base.isNull() ? nullptr : &bw, arr(objOf(local).at("ways")), arr(objOf(remote).at("ways")), wayKey);
      std::stable_sort(ways.begin(), ways.end(), byDateDesc);
      if (ways.size() > 10) ways.resize(10);
      Json doc = Json::makeObject();
      doc.set("places", arrJson(std::move(places)));
      doc.set("ways", arrJson(std::move(ways)));
      return doc;
    };
    out.push_back(std::move(d));
  }
  // the favourite places (game/history.h): one per 20 m – the local order first
  out.push_back(listKind("favourites", "fahrsim.favourites", [](const Json& p) { return at(objOf(p)); }, 50));
  // the theory lessons answered all right (game/theorymode.h): they are never taken back – a plain union
  {
    KindDef d;
    d.kind = "theory";
    d.read = [](plat::Storage& s) {
      const Json v = readJson(s, "fahrsim-baunatal.theory.v1");
      if (v.isNull()) return Json();
      Json done = Json::makeArray();
      for (const Json& x : arr(objOf(v).at("done")))
        if (x.isString()) done.push(x);
      Json doc = Json::makeObject();
      doc.set("done", done);
      return doc;
    };
    d.write = [](plat::Storage& s, const Json& v) {
      Json doc = Json::makeObject();
      doc.set("done", arrJson(arr(objOf(v).at("done"))));
      writeJson(s, "fahrsim-baunatal.theory.v1", doc);
    };
    d.merge = [](const Json&, const Json& local, const Json& remote) {
      std::vector<std::string> all;
      for (const Json* side : {&local, &remote})
        for (const Json& x : arr(objOf(*side).at("done")))
          if (x.isString() && std::find(all.begin(), all.end(), x.str) == all.end()) all.push_back(x.str);
      std::sort(all.begin(), all.end());
      Json done = Json::makeArray();
      for (std::string& x : all) done.push(std::move(x));
      Json doc = Json::makeObject();
      doc.set("done", done);
      return doc;
    };
    out.push_back(std::move(d));
  }
  // the faults of all drives (game/faultlog.h): a union – the log emptied on one device ("cleared") empties it on all
  {
    KindDef d;
    d.kind = "results";
    d.read = [](plat::Storage& s) {
      // (never null: an emptied log – the entry taken out – must reach the merge, which tells it by the base)
      Json doc = Json::makeObject();
      doc.set("cleared", num(objOf(readJson(s, "fahrsim.sync.cleared")).at("results")));
      doc.set("entries", arrJson(arr(readJson(s, "fahrsim-baunatal.faults.v1"))));
      return doc;
    };
    d.write = [](plat::Storage& s, const Json& v) {
      writeJson(s, "fahrsim-baunatal.faults.v1", arrJson(arr(objOf(v).at("entries"))));
      Json c = Json::makeObject();
      c.set("results", num(objOf(v).at("cleared")));
      writeJson(s, "fahrsim.sync.cleared", c);
    };
    d.merge = [](const Json& base, const Json& local, const Json& remote) {
      const Json& l = objOf(local);
      const Json& r = objOf(remote);
      double cleared = std::max(num(l.at("cleared")), num(r.at("cleared")));
      // (gone here although it was there when last synced: the log was emptied on this device)
      const std::vector<Json> be = arr(objOf(base).at("entries"));
      if (!base.isNull() && !be.empty() && arr(l.at("entries")).empty())
        for (const Json& e : be) cleared = std::max(cleared, num(objOf(e).at("t")));
      const auto key = [](const Json& e) { return jsStr(num(objOf(e).at("t"))) + "|" + str(objOf(e).at("id")); };
      std::vector<Json> all;
      for (Json& e : mergeLists(nullptr, arr(l.at("entries")), arr(r.at("entries")), key))
        if (num(objOf(e).at("t")) > cleared) all.push_back(std::move(e));
      std::stable_sort(all.begin(), all.end(), [](const Json& a, const Json& b) { return num(objOf(a).at("t")) < num(objOf(b).at("t")); });
      if (all.size() > 400) all.erase(all.begin(), all.end() - 400);
      Json doc = Json::makeObject();
      doc.set("cleared", cleared);
      doc.set("entries", arrJson(std::move(all)));
      return doc;
    };
    out.push_back(std::move(d));
  }
  // the settings: the newest wins; the device's own stay
  out.push_back(newestKind("settings", SETTINGS_KEY, sharedSettings, [](const Json& local, const Json& remote) {
    Json o = local;
    for (const auto& [k, v] : remote.object)
      if (!isDevice(k)) o.set(k, v);
    return o;
  }));
  // the big map's layers (ui/maplayers.h)
  out.push_back(newestKind("maplayers", "fahrsim.mapLayers", [](const Json& v) { return v; }, [](const Json&, const Json& r) { return r; }));
  // what was learned (game/exam/learnstore.h): the theory exams, the sign trainer, "spot the danger", how the lessons ended – merged item by item
  {
    KindDef d;
    d.kind = "learn";
    d.read = [](plat::Storage& s) {
      const Json v = readJson(s, LEARN_KEY);
      return v.isNull() ? Json() : learnJson(cleanLearn(v));
    };
    d.write = [](plat::Storage& s, const Json& v) { writeJson(s, LEARN_KEY, learnJson(cleanLearn(v))); };
    d.merge = [](const Json&, const Json& local, const Json& remote) { return learnJson(mergeLearn(local, remote)); };
    out.push_back(std::move(d));
  }
  // saved planned routes & multi-day campaigns (game/routeplanner.h), synced only when opted in
  {
    KindDef d;
    d.kind = "planned_routes";
    const auto syncOn = [](plat::Storage& s) {
      const Json cfg = readJson(s, PLANNER_SETTINGS_KEY);
      if (cfg.isObject() && cfg.has("syncToAccount") && cfg.at("syncToAccount").isBool())
        return cfg.at("syncToAccount").boolean;
      return true;
    };
    d.read = [syncOn](plat::Storage& s) {
      if (!syncOn(s)) return Json();
      const Json v = readJson(s, SAVED_PLANS_KEY);
      return v.isArray() ? v : Json();
    };
    d.write = [syncOn](plat::Storage& s, const Json& v) {
      if (!syncOn(s) || !v.isArray()) return;
      writeJson(s, SAVED_PLANS_KEY, v);
    };
    d.merge = [](const Json& base, const Json& local, const Json& remote) {
      const Json b = arrJson(arr(base));
      std::vector<Json> m = mergeLists(
          base.isNull() ? nullptr : &b, arr(local), arr(remote),
          [](const Json& p) { return str(objOf(p).at("id")); });
      std::stable_sort(m.begin(), m.end(), [](const Json& a, const Json& b2) {
        return str(objOf(b2).at("createdIso")) < str(objOf(a).at("createdIso"));
      });
      if (m.size() > 30) m.resize(30);
      return arrJson(std::move(m));
    };
    out.push_back(std::move(d));
  }
  // real-world recorded GPS tracks (game/gpstracker.h): synced compactly (without raw 100Hz imuLog) when opted in
  {
    KindDef d;
    d.kind = "gps_tracks";
    const auto syncOn = [](plat::Storage& s) {
      const Json cfg = readJson(s, GPS_CONFIG_KEY);
      if (cfg.isObject() && cfg.has("syncToAccount") && cfg.at("syncToAccount").isBool())
        return cfg.at("syncToAccount").boolean;
      return true;
    };
    d.read = [syncOn](plat::Storage& s) {
      if (!syncOn(s)) return Json();
      const Json v = readJson(s, GPS_TRACKS_KEY);
      if (!v.isArray()) return Json();
      Json compact = Json::makeArray();
      for (const Json& item : v.array) {
        if (auto rec = gpsTrackFromJson(item)) compact.push(gpsTrackToJson(*rec, true));
      }
      return compact;
    };
    d.write = [syncOn](plat::Storage& s, const Json& v) {
      if (!syncOn(s) || !v.isArray()) return;
      // Preserve full local imuLog for tracks already present on this device
      std::map<std::string, Json> localById;
      const Json existing = readJson(s, GPS_TRACKS_KEY);
      if (existing.isArray()) {
        for (const Json& it : existing.array) {
          const std::string id = str(objOf(it).at("id"));
          if (!id.empty()) localById[id] = it;
        }
      }
      Json merged = Json::makeArray();
      for (const Json& it : v.array) {
        const std::string id = str(objOf(it).at("id"));
        auto found = localById.find(id);
        if (found != localById.end() && found->second.isObject() && found->second.has("imuLog")) {
          Json enriched = it;
          if (enriched.isObject() && !enriched.has("imuLog")) {
            enriched.set("imuLog", found->second.at("imuLog"));
          }
          merged.push(std::move(enriched));
        } else {
          merged.push(it);
        }
      }
      writeJson(s, GPS_TRACKS_KEY, merged);
    };
    d.merge = [](const Json& base, const Json& local, const Json& remote) {
      const Json b = arrJson(arr(base));
      std::vector<Json> m = mergeLists(
          base.isNull() ? nullptr : &b, arr(local), arr(remote),
          [](const Json& t) { return str(objOf(t).at("id")); });
      std::stable_sort(m.begin(), m.end(), [](const Json& a, const Json& b2) {
        return str(objOf(b2).at("startIso")) < str(objOf(a).at("startIso"));
      });
      if (m.size() > 30) m.resize(30);
      return arrJson(std::move(m));
    };
    out.push_back(std::move(d));
  }
  return out;
}

const char* const STATE_KEY = "fahrsim.sync.v1";
/** documents above this are not sent (the protocol's limit is 1 MB) */
const size_t MAX_BYTES = 900000;

/** Two JSON values alike (the same text)? */
bool same(const Json& a, const Json& b) { return a.stringify() == b.stringify(); }

}  // namespace

std::vector<Json> mergeLists(const Json* base, const std::vector<Json>& local, const std::vector<Json>& remote, const std::function<std::string(const Json&)>& key) {
  std::set<std::string> b, lk, rk;
  if (base)
    for (const Json& t : base->array) b.insert(key(t));
  for (const Json& t : local) lk.insert(key(t));
  for (const Json& t : remote) rk.insert(key(t));
  std::vector<Json> out;
  std::set<std::string> seen;
  for (const Json& t : local) {
    const std::string k = key(t);
    if (seen.count(k)) continue;
    // (in the base and gone from the server: taken out on another device)
    if (b.count(k) && !rk.count(k)) continue;
    seen.insert(k);
    out.push_back(t);
  }
  for (const Json& t : remote) {
    const std::string k = key(t);
    if (seen.count(k)) continue;
    if (b.count(k) && !lk.count(k)) continue;
    seen.insert(k);
    out.push_back(t);
  }
  return out;
}

const std::vector<std::string> DEVICE_SETTINGS = {"quality", "graphics", "uiScale", "pixelCap", "render3d", "antialias", "mirrors", "wheel", "touchControls", "touchOpacity", "mapPack", "insideMirror", "wasm", "server", "lastStart", "version", "drawDistance", "speech"};

void stampLocal(plat::Storage& s, const std::string& kind, double t) {
  Json all = stamps(s);
  all.set(kind, t);
  writeJson(s, STAMPS_KEY, all);
}

Json sharedSettings(const Json& all) {
  Json out = Json::makeObject();
  for (const auto& [k, v] : objOf(all).object)
    if (!isDevice(k)) out.set(k, v);
  return out;
}

const std::vector<KindDef>& kinds() {
  static const std::vector<KindDef> k = makeKinds();
  return k;
}

// ---------------------------------------------------------------------------------------------

ProgressSync::ProgressSync(SyncOptions o) : client_(o.client), store_(o.store ? o.store : &plat::localStorage()), kinds_(o.kinds ? o.kinds : &kinds()), now_(o.now) {
  if (!now_) now_ = [] { return plat::dateMs(); };
  pulled = o.pulled ? o.pulled : [](const std::string&, const Json&) {};
  for (const KindDef& k : *kinds_) seen_[k.kind] = k.read(*store_).stringify();
}

ProgressSync::~ProgressSync() { *alive_ = false; }

bool ProgressSync::possible() const { return client_->has("progress") && client_->signedIn(); }

std::string ProgressSync::who() const { return client_->url + "#" + (client_->me ? client_->me->id : ""); }

ProgressSync::SyncState ProgressSync::loadState() {
  SyncState st;
  st.who = who();
  const Json v = readJson(*store_, STATE_KEY);
  // (another server or account: nothing agreed yet – the first round is a union)
  if (!v.isObject() || str(v.at("who")) != st.who || !v.at("kinds").isObject()) return st;
  for (const auto& [k, ks] : v.at("kinds").object) st.kinds[k] = KindState{num(ks.at("rev")), ks.at("base")};
  return st;
}

void ProgressSync::saveState(const SyncState& st) {
  Json j = Json::makeObject();
  j.set("who", st.who);
  Json ks = Json::makeObject();
  // (in the order of the kinds, as the original's object would have them)
  for (const KindDef& k : *kinds_) {
    auto it = st.kinds.find(k.kind);
    if (it == st.kinds.end()) continue;
    Json one = Json::makeObject();
    one.set("rev", it->second.rev);
    one.set("base", it->second.base);
    ks.set(k.kind, one);
  }
  j.set("kinds", ks);
  // (no storage: the next round merges as a union)
  writeJson(*store_, STATE_KEY, j);
}

bool ProgressSync::look() {
  bool any = false;
  for (const KindDef& k : *kinds_) {
    const std::string now = k.read(*store_).stringify();
    if (now == seen_[k.kind]) continue;
    seen_[k.kind] = now;
    // (newest-wins kinds: the moment of the change is their stamp)
    if (k.kind == "settings" || k.kind == "maplayers") {
      stampLocal(*store_, k.kind, now_());
      seen_[k.kind] = k.read(*store_).stringify();
    }
    dirty_.insert(k.kind);
    any = true;
  }
  if (any) changedAt_ = now_();
  return any;
}

bool ProgressSync::due(double quiet) const { return !dirty_.empty() && now_() - changedAt_ >= quiet; }

Task<void> ProgressSync::sync(bool onlyDirty) {
  if (running_ && !running_->done()) {
    again_ = true;
    return *running_;
  }
  running_ = job(onlyDirty);
  return *running_;
}

Task<void> ProgressSync::job(bool onlyDirty) {
  std::shared_ptr<bool> alive = alive_;
  do {
    again_ = false;
    co_await round(onlyDirty);
    if (!*alive) co_return;
  } while (again_);
}

Task<void> ProgressSync::round(bool onlyDirty) {
  if (!possible()) co_return;
  std::shared_ptr<bool> alive = alive_;
  SyncState st = loadState();
  Json index = Json::makeObject();
  std::optional<std::string> failedIndex;
  try {
    RequestOptions o;
    o.retries = 1;
    index = co_await client_->request("GET", "/progress", Json(), o);
  } catch (const ServerError& e) {
    failedIndex = e.code;
  } catch (const std::exception&) {
    failedIndex = "error";
  }
  if (!*alive) co_return;
  if (failedIndex) {
    lastError = *failedIndex;
    co_return;
  }
  const std::set<std::string> dirty = dirty_;
  dirty_.clear();
  std::string failed;
  for (const KindDef& k : *kinds_) {
    const Json& ix = index.at(k.kind).at("rev");
    const double remoteRev = ix.isNumber() ? ix.number : 0;
    auto ks = st.kinds.find(k.kind);
    const bool unchangedThere = ks != st.kinds.end() && ks->second.rev == remoteRev;
    if (onlyDirty && !dirty.count(k.kind) && unchangedThere) continue;
    std::optional<std::string> err;
    try {
      co_await syncKind(k, st, remoteRev, unchangedThere);
    } catch (const ServerError& e) {
      err = e.code;
    } catch (const std::exception&) {
      err = "error";
    }
    if (!*alive) co_return;
    if (err) {
      failed = *err;
      // (tried again with the next round)
      if (dirty.count(k.kind)) dirty_.insert(k.kind);
    }
  }
  saveState(st);
  lastError = failed;
  if (failed.empty()) lastSync = now_();
}

Task<void> ProgressSync::syncKind(const KindDef& k, SyncState& st, double remoteRev, bool unchangedThere) {
  const Json local0 = k.read(*store_);
  auto ksIt = st.kinds.find(k.kind);
  const bool known = ksIt != st.kinds.end();
  double rev = remoteRev;
  Json remote;
  if (unchangedThere) {
    // nobody else changed it: the base is the server's copy
    remote = ksIt->second.base;
    if (same(local0, ksIt->second.base)) co_return;
  } else if (remoteRev > 0) {
    RequestOptions o;
    o.retries = 1;
    const Json r = co_await client_->request("GET", "/progress/" + k.kind, Json(), o);
    rev = r.at("rev").isNumber() ? r.at("rev").number : remoteRev;
    remote = r.at("data");
  }
  // (the copy both last agreed on – none before the first round with this account: a union)
  const Json base = known ? st.kinds[k.kind].base : Json();
  Json local = local0;
  for (int tries = 0; tries < 4; tries++) {
    const Json merged = local.isNull() && remote.isNull() ? Json() : local.isNull() ? remote : remote.isNull() ? k.merge(base, local, local) : k.merge(base, local, remote);
    if (merged.isNull()) co_return;
    if (!same(merged, local)) {
      k.write(*store_, merged);
      // (what is in the browser now is not a change of the player's)
      seen_[k.kind] = k.read(*store_).stringify();
      pulled(k.kind, merged);
      local = merged;
    }
    if (same(merged, remote)) {
      st.kinds[k.kind] = KindState{rev, merged};
      co_return;
    }
    if (merged.stringify().size() > MAX_BYTES) co_return;
    std::optional<ServerError> conflict;
    try {
      Json body = Json::makeObject();
      body.set("rev", rev);
      body.set("data", merged);
      const Json r = co_await client_->request("PUT", "/progress/" + k.kind, body);
      st.kinds[k.kind] = KindState{r.at("rev").isNumber() ? r.at("rev").number : rev + 1, merged};
      co_return;
    } catch (const ServerError& e) {
      if (e.status != 409) throw;
      conflict = e;
    }
    // somebody was quicker: their copy (sent along, or fetched), merged in once more
    const Json& b = conflict->body;
    const Json& cur = b.has("current") ? b.at("current") : b;
    if (cur.at("rev").isNumber() && cur.has("data")) {
      rev = cur.at("rev").number;
      remote = cur.at("data");
    } else {
      const Json r = co_await client_->request("GET", "/progress/" + k.kind);
      rev = r.at("rev").isNumber() ? r.at("rev").number : rev;
      remote = r.at("data");
    }
  }
  throw ServerError(409, "conflict", "Kept changing on the server");
}

}  // namespace fs::net
