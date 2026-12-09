// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A patch sent to the server (docs/EDITOR.md 3.7; the server's PROTOCOL.md "Patches of the
 * world editor"): where a server is set and says it takes patches (`GET /api/v1/info` lists
 * the capability `patches`), the file goes there as it is kept on the device –
 * `POST /api/v1/patches`, multipart with `meta` and `file`.  The server keeps a patch sent
 * again once (by its id and content), so nothing has to be remembered of a sending whose
 * answer was lost: it is simply sent again.
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "patch/store.h"
#include "platform/plat.h"

namespace fs::patch {

/** fetch, or what stands for it in a test */
using PatchFetch = std::function<Task<plat::Response>(plat::Request request)>;

/** What a server says of patches (`GET /api/v1/info`). */
struct PatchServer {
  /** it answered; it takes patches */
  bool reached = false;
  bool takes = false;
  /** the largest file it takes (0: it does not say), the licences edits may be sent under (none named: any) */
  double maxBytes = 0;
  std::vector<std::string> licences;
};

/** Asks a server (`server`: its address without a slash at the end and without /api/v1). */
Task<PatchServer> askPatchServer(std::string server, PatchFetch fetch = nullptr);

/** How a sending went. */
struct PatchSent {
  bool ok = false;
  /** the server takes no patches (or there is none, or it did not answer) */
  bool unsupported = false;
  /** the HTTP status (0: no answer), the server's word for what was wrong ("rate_limited", "id_taken" …) */
  int status = 0;
  std::string error;
  /** what the server says of the patch now ('new' …) */
  std::string state;
  /** (2.6 lane x) `error` "not_derivable": the source that does not allow it (nothing was sent) */
  std::string detail;
};
// --- 2.6 lane x: "May map data be derived from it?" of a picture from the air is read (it was only written) ---
/**
 * The sources of a patch (its `sources`) that say map data may NOT be derived from them and that an operation in
 * force was traced from (its `src`): their names.  Such a patch stays the player's own – it is not sent to a server,
 * whose map goes out under an open licence.
 */
std::vector<std::string> notDerivable(const PatchDoc& doc);
/**
 * A patch without the notes that are "to myself only" (a note's member "own") and without the operations that take
 * such a note away again: what is sent to a server or handed to somebody.  The device keeps the patch whole.
 */
PatchDoc withoutOwnNotes(const PatchDoc& doc);
// --- 2.6 lane x: end ---

/** The request that sends a patch (`token` '': sent without an account). */
plat::Request patchUploadRequest(const PatchDoc& doc, const std::string& region, const std::string& server, const std::string& token);

/**
 * Sends the stored patch of that id (after asking the server whether it takes patches) and marks
 * it as sent.  (`store` is held while the answers come.)
 */
Task<PatchSent> sendPatch(std::shared_ptr<PatchStore> store, std::string id, std::string server, std::string token, PatchFetch fetch = nullptr);

/**
 * Asks the server what became of the player's patches that were sent (`GET /api/v1/patches/applied`
 * – no account needed – and, with a token, `?mine=1`): their states in the list are brought up to
 * date.  Returns how many changed.
 */
Task<int> refreshPatchStates(std::shared_ptr<PatchStore> store, std::string server, std::string token, PatchFetch fetch = nullptr);

// --- G4 (docs/EDITOR.md 3.7): the patches that are part of the map now – for the credits ---

/** One line of `GET /api/v1/patches/applied`. */
struct AppliedPatch {
  std::string id;
  std::string title;
  /** the name the patch gives its author ('' none), the account that sent it ('' none, or an older server) */
  std::string author;
  std::string accountName;
  std::string region;
  std::string updated;
};
std::vector<AppliedPatch> parseApplied(const Json& j);
/** The patches of a region ('' the site's own map) the official map has taken (nullopt: no answer, or no such list). */
Task<std::optional<std::vector<AppliedPatch>>> appliedPatches(std::string server, std::string region, PatchFetch fetch = nullptr);
/** Who is credited for it: its author, else the account that sent it ('' nobody named). */
std::string creditName(const AppliedPatch& a);
/** The credits: one line per name with what they gave (named ones first, most first; nobody named last). */
struct Credit {
  std::string name;
  std::vector<std::string> titles;
};
std::vector<Credit> credits(const std::vector<AppliedPatch>& list);

}  // namespace fs::patch
