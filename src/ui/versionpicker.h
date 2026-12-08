// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/versionpicker.ts @ v1.7.7
/**
 * Playing an earlier version of the game: a choice in the settings, and a
 * button at every version in "What's new".  Each version is a page of its
 * own (game/versions.h): choosing one goes there – the newest is the top of
 * the site; (the port's) the versions before 2.0.0 are the original game's,
 * on its own site.  Where no list of versions can be had (offline, a copy of
 * the app on its own) there is nothing to choose, and the settings say so.
 */
#pragma once

#include <functional>
#include <string>

#include "game/versions.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs {

using VersionT = std::function<std::string(const std::string& key, const TrParams& vars)>;

/** Go to (play) a version of the list. */
void openVersion(const std::string& version, const VersionList& list);

/**
 * A button to play `version` (for "What's new"): hidden until the list says that version can be
 * played; none (an empty El) for the version running.  For a version the list has as unable to
 * read today's map: a note saying so.
 */
dom::El playVersionButton(const std::string& version, VersionT t);

/** The settings' part: which version of the game to play (`formatTime`: a moment given as ISO text, for the reader). */
dom::El versionSettings(VersionT t, std::function<std::string(const std::string& iso)> formatTime);

}  // namespace fs
