// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/versions.ts @ v1.7.7
#include "game/versions.h"

#include <algorithm>
#include <memory>
#include <regex>

#include "core/js.h"
#include "game/releases.h"

namespace fs {

namespace {

bool semver(const std::string& s) {
  static const std::regex re(R"(^\d+\.\d+\.\d+$)");
  return std::regex_match(s, re);
}

/** "https://host" of an address ('' when it has none) and the rest */
std::pair<std::string, std::string> splitOrigin(const std::string& href) {
  const size_t scheme = href.find("://");
  if (scheme == std::string::npos) return {"", href};
  const size_t slash = href.find('/', scheme + 3);
  if (slash == std::string::npos) return {href, "/"};
  return {href.substr(0, slash), href.substr(slash)};
}

/** the path of an address, without its query and fragment */
std::string pathOf(const std::string& href) {
  std::string p = splitOrigin(href).second;
  if (const size_t q = p.find_first_of("?#"); q != std::string::npos) p = p.substr(0, q);
  return p.empty() ? "/" : p;
}

}  // namespace

int compareVersions(const std::string& a, const std::string& b) {
  const std::vector<std::string> pa = split(a, "."), pb = split(b, ".");
  for (size_t i = 0; i < 3; i++) {
    const double x = i < pa.size() ? jsNumber(pa[i]) : 0, y = i < pb.size() ? jsNumber(pb[i]) : 0;
    if (x != y) return x < y ? -1 : 1;
  }
  return 0;
}

std::optional<VersionList> parseVersions(const Json& json) {
  if (!json.isObject()) return std::nullopt;
  const Json& latest = json.at("latest");
  if (!latest.isString() || !semver(latest.str) || !json.at("versions").isArray()) return std::nullopt;
  VersionList list;
  list.latest = latest.str;
  for (const Json& e : json.at("versions").array) {
    if (!e.isObject()) continue;
    if (!e.at("version").isString() || !semver(e.at("version").str) || e.at("version").str == list.latest) continue;
    HostedVersion v;
    v.version = e.at("version").str;
    v.hosted = e.at("hosted").isBool() && e.at("hosted").boolean;
    v.map = !(e.at("map").isBool() && !e.at("map").boolean);
    v.ownMap = e.at("ownMap").isBool() && e.at("ownMap").boolean;
    if (e.at("at").isString()) v.at = e.at("at").str;
    list.versions.push_back(std::move(v));
  }
  std::stable_sort(list.versions.begin(), list.versions.end(), [](const HostedVersion& a, const HostedVersion& b) { return compareVersions(b.version, a.version) < 0; });
  static const std::regex web(R"(^https?://)");
  if (json.at("archive").isString() && std::regex_search(json.at("archive").str, web)) list.archive = json.at("archive").str;
  return list;
}

std::optional<std::string> versionOfPath(const std::string& href) {
  static const std::regex re(R"(/v/(\d+\.\d+\.\d+)/(?:[^/]*)$)");
  const std::string path = pathOf(href);
  std::smatch m;
  if (!std::regex_search(path, m, re)) return std::nullopt;
  return m[1].str();
}

std::string resolveUrl(const std::string& relative, const std::string& base) {
  if (relative.find("://") != std::string::npos) return relative;
  const auto [origin, rest] = splitOrigin(base);
  std::string dir = pathOf(base);
  dir = dir.substr(0, dir.rfind('/') + 1);
  std::string path = startsWith(relative, "/") ? relative : dir + relative;
  // the path's "." and ".." taken away
  std::vector<std::string> out;
  const std::vector<std::string> segs = split(path, "/");
  for (size_t i = 0; i < segs.size(); i++) {
    const std::string& s = segs[i];
    const bool last = i + 1 == segs.size();
    if (s == ".") {
      if (last) out.push_back("");
    } else if (s == "..") {
      if (out.size() > 1) out.pop_back();
      if (last) out.push_back("");
    } else out.push_back(s);
  }
  std::string joined = join(out, "/");
  if (!startsWith(joined, "/")) joined = "/" + joined;
  return origin + joined;
}

std::string siteRoot(const std::string& baseHref) {
  const std::string here = resolveUrl("./", baseHref);
  return versionOfPath(here) ? resolveUrl("../../", here) : here;
}

std::string versionHref(const std::string& root, const std::string& version, const std::string& latest, const std::optional<std::string>& archive) {
  if (version == latest) return root;
  // (an archive of its own holds the earlier versions under v/, as this site does)
  if (archive) return resolveUrl(std::string(VERSION_DIR) + version + "/", endsWith(*archive, "/") ? *archive : *archive + "/");
  return resolveUrl(std::string(VERSION_DIR) + version + "/", root);
}

bool playable(const VersionList& list, const std::string& version) {
  if (version == list.latest) return true;
  auto v = std::find_if(list.versions.begin(), list.versions.end(), [&version](const HostedVersion& e) { return e.version == version; });
  // (an archived version is playable where the archive says so – on this site's map, or on its own)
  if (v == list.versions.end()) return false;
  if (v->ownMap) return true;
  return v->map && (v->hosted || list.archive.has_value());
}

std::string hrefOf(const VersionList& list, const std::string& root, const std::string& version) {
  for (const HostedVersion& v : list.versions)
    if (v.version == version && !v.site.empty()) return v.site;
  return versionHref(root, version, list.latest, list.archive);
}

namespace {

Task<std::optional<VersionList>> fetchList(std::string root, std::function<Task<plat::Response>(plat::Request)> fetch) {
  plat::Request q;
  q.url = resolveUrl("versions.json", root);
  q.cache = "no-cache";
  Task<plat::Response> asked = fetch ? fetch(std::move(q)) : plat::fetch(std::move(q));
  const plat::Response r = co_await std::move(asked);
  if (!r.ok() || r.contentType.find("text/html") != std::string::npos) co_return std::nullopt;
  Json j;
  if (!Json::parse(r.text(), j)) co_return std::nullopt;
  co_return parseVersions(j);
}

std::shared_ptr<Task<std::optional<VersionList>>>& loadedOwn() {
  static std::shared_ptr<Task<std::optional<VersionList>>> t;
  return t;
}
std::shared_ptr<Task<std::optional<VersionList>>>& loadedBoth() {
  static std::shared_ptr<Task<std::optional<VersionList>>> t;
  return t;
}

Task<std::optional<VersionList>> bothLists(std::string root, std::function<Task<plat::Response>(plat::Request)> fetch) {
  std::optional<VersionList> own = co_await loadVersions(root, fetch);
  // (the original's site: a list of its own, when the page is not that site itself)
  std::optional<VersionList> original;
  if (siteRoot(root) != ORIGINAL_SITE) original = co_await fetchList(ORIGINAL_SITE, fetch);
  if (!own && !original) co_return std::nullopt;
  VersionList list;
  if (own) list = *own;
  else list.latest = VERSION;
  if (!original) co_return list;
  // the original's versions (all before 2.0.0): played on its site, where it can play them
  std::vector<HostedVersion> theirs;
  HostedVersion top;
  top.version = original->latest;
  top.hosted = true;
  for (const Release& r : RELEASES)
    if (r.version == top.version && !r.at.empty()) top.at = r.at;
  theirs.push_back(top);
  theirs.insert(theirs.end(), original->versions.begin(), original->versions.end());
  for (HostedVersion v : theirs) {
    if (compareVersions(v.version, "2.0.0") >= 0 || v.version == list.latest) continue;
    if (std::any_of(list.versions.begin(), list.versions.end(), [&v](const HostedVersion& e) { return e.version == v.version; })) continue;
    const bool there = playable(*original, v.version);
    v.site = there ? versionHref(ORIGINAL_SITE, v.version, original->latest, original->archive) : "";
    // (what that site can play counts as hosted here: it is played from there)
    v.hosted = there;
    list.versions.push_back(std::move(v));
  }
  std::stable_sort(list.versions.begin(), list.versions.end(), [](const HostedVersion& a, const HostedVersion& b) { return compareVersions(b.version, a.version) < 0; });
  co_return list;
}

}  // namespace

Task<std::optional<VersionList>> loadVersions(std::string root, std::function<Task<plat::Response>(plat::Request)> fetch) {
  auto& t = loadedOwn();
  if (!t) t = std::make_shared<Task<std::optional<VersionList>>>(fetchList(root, fetch));
  const std::shared_ptr<Task<std::optional<VersionList>>> keep = t;
  co_return co_await *keep;
}

Task<std::optional<VersionList>> siteVersions(std::string root, std::function<Task<plat::Response>(plat::Request)> fetch) {
  auto& t = loadedBoth();
  if (!t) t = std::make_shared<Task<std::optional<VersionList>>>(bothLists(root, fetch));
  const std::shared_ptr<Task<std::optional<VersionList>>> keep = t;
  co_return co_await *keep;
}

void forgetVersions() {
  loadedOwn() = nullptr;
  loadedBoth() = nullptr;
}

namespace {
const std::vector<std::string> KEPT_KEYS = {"fahrsim-baunatal.settings.v2", "fahrsim-baunatal.news"};
const char* const KEPT = "fahrsim-baunatal.beforeOldVersion";
}  // namespace

void keepForReturn(const std::string& fromHref, plat::Storage* store) {
  if (!store || versionOfPath(fromHref)) return;
  Json kept = Json::makeObject();
  for (const std::string& k : KEPT_KEYS)
    if (std::optional<std::string> v = store->getItem(k)) kept.set(k, *v);
  // (nothing kept: nothing to put back)
  store->setItem(KEPT, kept.stringify());
}

void restoreAfterOldVersion(const std::string& hereHref, plat::Storage* store) {
  if (!store || versionOfPath(hereHref)) return;
  const std::optional<std::string> raw = store->getItem(KEPT);
  if (!raw) return;
  store->removeItem(KEPT);
  Json kept;
  // (as it is, then)
  if (!Json::parse(*raw, kept) || !kept.isObject()) return;
  for (const std::string& k : KEPT_KEYS)
    if (kept.at(k).isString()) store->setItem(k, kept.at(k).str);
}

}  // namespace fs
