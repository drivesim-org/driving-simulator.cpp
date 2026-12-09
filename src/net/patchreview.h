// SPDX-License-Identifier: AGPL-3.0-only
/**
 * G4 (docs/EDITOR.md 3.7, 7.3): the server's side of the world editor's patches as an admin sees it –
 * the review queue.  The patches players sent (`GET /api/v1/patches?state=…`), one of them fetched
 * to be looked at on the map (`…/<id>/file`), the applier's report the admin's tools stored beside it
 * (`…/<id>/report`), the decision with a note (`PATCH …/<id>` `{state, note}`: accepted, rejected, and
 * "part of the map now" once the official map has taken it), and several accepted ones merged into one
 * file for `patchtool apply` (patch/refresh.h mergePatches – the very function of the game's own patch
 * manager and of `patchtool merge`).  The panel is ui/patchqueue.h; the player's side (what became of
 * the patches sent, the credits) is patch/store_upload.h.
 *
 * All of it through the game's one ServerClient (net/client.h): its token, its errors (ServerError).
 */
#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "net/client.h"
#include "patch/apply.h"  // (2.6 lane x: Loaded)
#include "patch/format.h"

namespace fs::net {

/** A patch as the server keeps it (PROTOCOL.md "Patches": the patch object). */
struct ServerPatch {
  std::string id;
  std::string title;
  /** the name the patch gives its author; the account that sent it ('' none) */
  std::string author;
  std::string accountName;
  /** the region of map-assets ('' the site's own map) */
  std::string region;
  std::string game;
  std::string licence;
  int ops = 0;
  /** where it acts: min x, min z, max x, max z (world metres) */
  std::optional<std::array<double, 4>> box;
  double bytes = 0;
  int revision = 1;
  /** 'new' | 'accepted' | 'rejected' | 'applied' */
  std::string state;
  /** the admin's word on it */
  std::string note;
  std::string created;
  std::string updated;
};
std::optional<ServerPatch> parseServerPatch(const Json& j);

/** The states of a patch on the server, in the order of the queue's tabs. */
inline constexpr std::array<const char*, 4> PATCH_STATES = {"new", "accepted", "rejected", "applied"};
/** The longest note the server keeps (characters). */
inline constexpr size_t PATCH_NOTE_MAX = 1000;

struct PatchQueue {
  std::vector<ServerPatch> patches;
  /** the server's `total`: how many patches it keeps in all, whatever the filter (server/patches counts them all) */
  int total = 0;
};

/** The patches in a state ('' all), of a region ('' all), newest first (admin). */
Task<PatchQueue> reviewList(ServerClient& c, std::string state, std::string region = "", int limit = 200);
/** One patch's bytes as they were sent (admin, or the one who sent it). */
Task<Bytes> reviewFile(ServerClient& c, std::string id);

/** What the admin's tools stored of the patch on a build of the map (`patchtool check`'s text). */
struct ServerReport {
  std::string text;
  std::string map;
  std::string created;
};
/** The report on that build of the map ('' the newest); nullopt: none stored. */
Task<std::optional<ServerReport>> reviewReport(ServerClient& c, std::string id, std::string map = "");

/** The decision: a state and/or the note (nullopt: left as it is).  Returns the patch as it is now. */
Task<ServerPatch> reviewDecide(ServerClient& c, std::string id, std::optional<std::string> state, std::optional<std::string> note);
/** Gone from the server (admin). */
Task<void> reviewDelete(ServerClient& c, std::string id);

/**
 * Several patch files as one (in the order given): the merged document, ready to be saved as a file for
 * `patchtool apply` – null and `why` where one of them is no patch.  `notes`: what the merge says (two licences).
 */
std::shared_ptr<patch::PatchDoc> mergeFiles(const std::vector<Bytes>& files, const std::string& title = "", std::vector<std::string>* notes = nullptr,
                                            std::string* why = nullptr);

// --- 2.6 lane x (docs/EDITOR.md 3.7, the server's leftovers): the report stored from the game, the queue by place ---
/**
 * The applier's report of one patch as this game holds it, in the words of `patchtool check` (PatchSet::reportText):
 * a line per operation that is not simply applied, then the sums.
 */
std::string reportOf(const patch::Loaded& l);
/** The report stored beside the patch on the server, for a build of the map (admin; `PUT …/<id>/report?map=`). */
Task<void> reviewStoreReport(ServerClient& c, std::string id, std::string map, std::string text);
/** Does a patch act within `r` metres of a place – its box reaches there (one that says no box: no)? */
bool patchNear(const ServerPatch& p, double x, double z, double r);
// --- 2.6 lane x: end ---
/** The name a patch's file is saved under (`fahrsim-<region>-<id>.fspatch[.json]`). */
std::string reviewFileName(const patch::PatchDoc& doc, const std::string& region);

}  // namespace fs::net
