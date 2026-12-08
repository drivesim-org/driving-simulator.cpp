// SPDX-License-Identifier: AGPL-3.0-only
// LINK: ui game i18n core platform
/**
 * Playing an earlier version (game/versions.h, ui/versionpicker.h): 1.7.7's tests/game/versions.test.ts –
 * the list read, the addresses from wherever a version runs, an archive of its own, the settings of the newest
 * kept from an earlier one (its parts about the original's tools/old-versions.ts belong to that tool) – and the
 * port's: the original's versions before 2.0.0 put below the running one, each at its address on the original's
 * site; the settings' choice and "What's new"'s buttons on the native page, a version played.
 */
#include <cassert>
#include <cstdio>
#include <map>
#include <string>

#include "game/releases.h"
#include "game/versions.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "ui/versionpicker.h"

using namespace fs;

namespace {

Json parse(const std::string& s) {
  Json j;
  assert(Json::parse(s, j));
  return j;
}

class MemStore : public plat::Storage {
 public:
  std::map<std::string, std::string> m;
  std::optional<std::string> getItem(const std::string& k) override {
    auto it = m.find(k);
    if (it == m.end()) return std::nullopt;
    return it->second;
  }
  bool setItem(const std::string& k, const std::string& v) override {
    m[k] = v;
    return true;
  }
  void removeItem(const std::string& k) override { m.erase(k); }
};

void original() {
  // versions compare as numbers, not as text
  assert(compareVersions("1.10.0", "1.9.2") == 1);
  assert(compareVersions("1.2.0", "1.2.0") == 0);
  assert(compareVersions("0.9.9", "1.0.0") == -1);

  // the list of the site is read – and nothing else is taken for it
  const std::optional<VersionList> list = parseVersions(parse(
      R"({"latest":"1.6.0","versions":[{"version":"1.0.0","hosted":true,"at":"2026-11-16T10:37:55+01:00"},{"version":"1.5.0","hosted":true},{"version":"1.6.0","hosted":true},{"version":"x","hosted":true},{"version":"1.1.0","hosted":false},{"version":"0.9.0","hosted":true,"map":false}]})"));
  assert(list);
  std::vector<std::string> order;
  for (const HostedVersion& v : list->versions) order.push_back(v.version);
  assert((order == std::vector<std::string>{"1.5.0", "1.1.0", "1.0.0", "0.9.0"}));
  assert(list->versions[2].at == std::string("2026-11-16T10:37:55+01:00"));
  assert(playable(*list, "1.6.0"));
  assert(playable(*list, "1.5.0"));
  assert(!playable(*list, "1.1.0") && "not on the site");
  assert(!playable(*list, "0.9.0") && "cannot read the map");
  assert(!playable(*list, "1.3.0") && "not in the list");
  assert(!parseVersions(Json()));
  assert(!parseVersions(parse(R"({"latest":"new","versions":[]})")));
  assert(!parseVersions(Json("<!doctype html>")));

  // the addresses: the top of the site from the newest and from an earlier version
  const std::string site = "https://example.org/driving-simulator/";
  assert(siteRoot(site) == site);
  assert(siteRoot(site + "index.html?lang=de") == site);
  assert(siteRoot(site + "v/1.2.0/") == site);
  assert(siteRoot(site + "v/1.2.0/index.html") == site);
  assert(versionOfPath(site + "v/1.2.0/") == std::string("1.2.0"));
  assert(!versionOfPath(site));
  assert(versionHref(site, "1.2.0", "1.6.0") == site + "v/1.2.0/");
  assert(versionHref(site, "1.6.0", "1.6.0") == site);
  assert(siteRoot("http://127.0.0.1:4173/v/1.0.0/") == "http://127.0.0.1:4173/");

  // without a list (a development server answers with its page) there are no versions
  forgetVersions();
  const auto page = [](plat::Request) -> Task<plat::Response> {
    plat::Response r;
    r.status = 200;
    r.contentType = "text/html";
    const std::string b = "<!doctype html>";
    r.body.assign(b.begin(), b.end());
    co_return r;
  };
  assert(!plat::native::wait(loadVersions("http://127.0.0.1:5173/", page)));
  forgetVersions();

  // an earlier version does not spoil the settings of the newest
  MemStore store;
  store.m["fahrsim-baunatal.settings.v2"] = R"({"vehicle":"semi"})";
  store.m["fahrsim-baunatal.news"] = "1.6.0";
  keepForReturn("https://example.org/ds/", &store);
  store.m["fahrsim-baunatal.settings.v2"] = R"({"vehicle":"car"})";
  store.m["fahrsim-baunatal.news"] = "1.2.0";
  restoreAfterOldVersion("https://example.org/ds/v/1.2.0/", &store);
  assert(store.m["fahrsim-baunatal.settings.v2"] == R"({"vehicle":"car"})");
  restoreAfterOldVersion("https://example.org/ds/", &store);
  assert(store.m["fahrsim-baunatal.settings.v2"] == R"({"vehicle":"semi"})");
  assert(store.m["fahrsim-baunatal.news"] == "1.6.0");
  store.m["fahrsim-baunatal.settings.v2"] = R"({"vehicle":"bus"})";
  restoreAfterOldVersion("https://example.org/ds/", &store);
  assert(store.m["fahrsim-baunatal.settings.v2"] == R"({"vehicle":"bus"})");

  // an archive of its own holds the earlier versions: they are played from there, on this site's map
  const std::optional<VersionList> a = parseVersions(parse(
      R"({"latest":"1.7.0","archive":"https://example.github.io/archive/","versions":[{"version":"1.6.0","hosted":false,"map":true},{"version":"0.9.0","hosted":false,"map":true},{"version":"0.7.0","hosted":false,"map":false}]})"));
  assert(a && a->archive == std::string("https://example.github.io/archive/"));
  assert(playable(*a, "1.6.0") && playable(*a, "0.9.0") && !playable(*a, "0.7.0"));
  assert(versionHref("https://example.github.io/site/", "1.6.0", "1.7.0", a->archive) == "https://example.github.io/archive/v/1.6.0/");
  assert(versionHref("https://example.github.io/site/", "1.7.0", "1.7.0", a->archive) == "https://example.github.io/site/");
  assert(versionHref("https://example.github.io/site/", "1.6.0", "1.7.0") == "https://example.github.io/site/v/1.6.0/");
  assert(!parseVersions(parse(R"({"latest":"1.7.0","archive":"nope","versions":[]})"))->archive);
}

/** what the two sites answer: the port's has no list, the original's has 1.7.7 and its archive */
Task<plat::Response> sites(plat::Request q) {
  plat::Response r;
  std::string body;
  if (q.url == std::string(ORIGINAL_SITE) + "versions.json") {
    r.status = 200;
    r.contentType = "application/json";
    body = R"({"latest":"1.7.7","archive":"https://example.github.io/archive/","versions":[{"version":"1.7.6","hosted":false,"map":true,"at":"2026-11-22T16:38:30+01:00"},{"version":"1.2.0","hosted":false,"map":true},{"version":"0.7.0","hosted":false,"map":false}]})";
  } else {
    r.status = 404;
  }
  r.body.assign(body.begin(), body.end());
  co_return r;
}

void port() {
  // the port's site has no list: the running version on top, the original's below it, each on its site
  forgetVersions();
  const std::optional<VersionList> list = plat::native::wait(siteVersions("https://drivesim.org/", sites));
  assert(list && list->latest == VERSION);
  std::vector<std::string> order;
  for (const HostedVersion& v : list->versions) order.push_back(v.version);
  assert((order == std::vector<std::string>{"1.7.7", "1.7.6", "1.2.0", "0.7.0"}));
  assert(playable(*list, "1.7.7") && playable(*list, "1.7.6") && playable(*list, "1.2.0") && !playable(*list, "0.7.0"));
  assert(hrefOf(*list, "https://drivesim.org/", "1.7.7") == ORIGINAL_SITE && "the original's newest: the top of its site");
  assert(hrefOf(*list, "https://drivesim.org/", "1.7.6") == "https://example.github.io/archive/v/1.7.6/" && "its earlier ones: its archive");
  assert(hrefOf(*list, "https://drivesim.org/", VERSION) == "https://drivesim.org/");
  // (1.7.7's moment, as the releases have it – none while it is not filled in)
  for (const Release& r : RELEASES)
    if (r.version == "1.7.7") assert(list->versions[0].at.has_value() == !r.at.empty());

  // the settings' part and "What's new"'s buttons on the native page (the page's address is the native one)
  forgetVersions();
  (void)plat::native::wait(siteVersions(siteRoot(plat::locationBase()), sites));
  const auto t = [](const std::string& key, const TrParams& vars) { return tr(key, "en", vars); };
  const dom::El box = versionSettings(t, [](const std::string& iso) { return iso.substr(0, 10); });
  dom::body().append(box);
  plat::native::drain();
  const dom::El sel = box.querySelector("select");
  assert(sel && sel.querySelectorAll("option").size() == 5);
  assert(sel.value() == VERSION && "the running one is chosen");
  assert(sel.querySelectorAll("option")[4].disabled() && "the one that cannot read the map cannot be chosen");
  assert(box.querySelector("p.note").textContent().find(tr("version.original", "en")) != std::string::npos);
  const dom::El go = box.querySelector("button");
  assert(go.disabled());
  sel.value("1.7.6");
  dom::native::dispatch(sel, "change");
  assert(!go.disabled());
  assert(go.get("title").find("1.7.6") != std::string::npos && "the warning: only the game is of that version");
  plat::native::assigned.clear();
  go.click();
  assert(plat::native::assigned.size() == 1 && plat::native::assigned[0] == "https://example.github.io/archive/v/1.7.6/");
  sel.value("1.2.0");
  dom::native::dispatch(sel, "change");
  assert(go.get("title").find(tr("version.noRegions", "en")) != std::string::npos && "before 1.7.4: no regions");

  // "What's new": a button for each version that can be played, none for the running one, a note for the old map
  assert(!playVersionButton(VERSION, t));
  const dom::El b177 = playVersionButton("1.7.7", t);
  const dom::El b070 = playVersionButton("0.7.0", t);
  const dom::El card = dom::el("div");
  card.append(b177, b070);
  dom::body().append(card);
  // (hidden until the list has come – here it is known already)
  plat::native::drain();
  assert(!b177.hidden());
  assert(card.querySelectorAll("button").size() == 1 && card.querySelector("p.note").textContent() == tr("version.oldMap", "en"));
  plat::native::assigned.clear();
  b177.click();
  assert(plat::native::assigned.size() == 1 && plat::native::assigned[0] == ORIGINAL_SITE);
  box.remove();
  card.remove();
}

}  // namespace

int main() {
  original();
  port();
  std::puts("versions_test: ok");
  return 0;
}
