// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/versions.ts @ v1.7.7
/**
 * The versions of the game one may play: the newest at the top of the site,
 * every earlier one under v/<version>/ beside it – each its own build of the
 * app, all of them reading the one map at the top (the original's
 * tools/old-versions.ts builds them and writes versions.json, the list the
 * game shows).
 *
 * This file: reading that list, and the addresses – where the top of the
 * site is from wherever a version runs, and where each version is.
 *
 * (The port's, 2.4: the versions before 2.0.0 are the original game – TypeScript – and are played on its own
 * site, ORIGINAL_SITE, which keeps their list (its versions.json, the earlier ones in its archive).  The
 * port's own site keeps no earlier versions of its own so far; should it, its versions.json is read first.
 * `siteVersions` puts the two together: the running version at the top, the original's below it, each with
 * the address it is played at.)
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "platform/json.h"
#include "platform/plat.h"

namespace fs {

struct HostedVersion {
  /** "1.2.0" */
  std::string version;
  /** when it was released (ISO), if known */
  std::optional<std::string> at;
  /** it is on the site (there is room for so many versions only: the newest are) */
  bool hosted = false;
  /** it can read the map the site has (false: built for a map of another form – listed, not playable) */
  bool map = true;
  /** an old version played with the map it had (its own, built in: the archive hosts those) */
  bool ownMap = false;
  /** (the port's) the address it is played at, when that is another site's ('' as versionHref says) */
  std::string site;
};

struct VersionList {
  /** the version at the top of the site */
  std::string latest;
  /** the earlier versions, newest first */
  std::vector<HostedVersion> versions;
  /**
   * Where the earlier versions are played from, when they are not on this site
   * (an archive site of its own, sharing this site's map): their address is
   * `<archive>v/<version>/`.  None: they lie under `v/<version>/` here.
   */
  std::optional<std::string> archive;
};

/** where an earlier version lies, below the top of the site */
inline const char* const VERSION_DIR = "v/";
/** (the port's) the original game's site: the versions before 2.0.0 are played there */
inline const char* const ORIGINAL_SITE = "https://drivesim-org.github.io/driving-simulator.ts/";

/** -1, 0, 1: which of two versions ("1.10.0", "1.9.2") is the newer */
int compareVersions(const std::string& a, const std::string& b);

/** versions.json as written by the original's tools/old-versions.ts – none if it is not that */
std::optional<VersionList> parseVersions(const Json& json);

/** The version an address is of, if it is one of the earlier ones (…/v/1.2.0/…) – else none. */
std::optional<std::string> versionOfPath(const std::string& href);

/** (the port's) `new URL(relative, base).href` for the addresses used here ("./", "../../", "v/1.2.0/", "versions.json") */
std::string resolveUrl(const std::string& relative, const std::string& base);

/** The top of the site, from the address of the page (its base) – also from an earlier version under v/<version>/. */
std::string siteRoot(const std::string& baseHref);

/** The address of a version: the top of the site for the latest one, v/<version>/ below it for the others. */
std::string versionHref(const std::string& root, const std::string& version, const std::string& latest, const std::optional<std::string>& archive = std::nullopt);

/** Can this version be played from the list? */
bool playable(const VersionList& list, const std::string& version);

/** (the port's) where a version of the list is played: its own site, or as versionHref says */
std::string hrefOf(const VersionList& list, const std::string& root, const std::string& version);

/**
 * The list of the site (versions.json at its top) – none where there is none (a development server, a copy
 * of the app alone).  Asked once; `fetch` for tests.
 */
Task<std::optional<VersionList>> loadVersions(std::string root, std::function<Task<plat::Response>(plat::Request)> fetch = nullptr);

/**
 * (the port's) The versions a player of this game may play: the site's own list (if it has one; else the running
 * version at the top) with the original's versions before 2.0.0 below it, each at its address on the original's
 * site (where that site can play it).  None only when neither list can be had (offline).  Asked once.
 */
Task<std::optional<VersionList>> siteVersions(std::string root, std::function<Task<plat::Response>(plat::Request)> fetch = nullptr);
/** (for tests: ask again next time) */
void forgetVersions();

/**
 * What an earlier version would spoil: it keeps to its own settings and resets what it does not know – and
 * marks its notes as seen.  So these are put aside when the newest version is left for an earlier one, and
 * put back when the newest runs again.  Put the settings aside: about to go from the newest version to an
 * earlier one (`fromHref`: the page's base).
 */
void keepForReturn(const std::string& fromHref, plat::Storage* store = &plat::localStorage());
/** Back in the newest version (at the top of the site): the settings as they were before the earlier one ran. */
void restoreAfterOldVersion(const std::string& hereHref, plat::Storage* store = &plat::localStorage());

}  // namespace fs
