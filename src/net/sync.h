// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/net/sync.ts @ v1.7.7
/**
 * Everything the player did, kept on the server as well (server/PROTOCOL.md,
 * "Progress"): the game keeps its progress in the browser's storage as
 * before – the tours driven, the places looked for and the ways started, the
 * favourite places, the theory lessons passed, the log of faults, the
 * settings, the map's layers – and this copies each kind to the server as a
 * document and back.
 *
 * Offline-first: the browser's copy is the one the game uses; the server's
 * is merged in when it can be reached – pulled when the game starts and
 * after signing in, pushed a few seconds after something changed (seen by
 * looking at the stored entries every few seconds: the game's own code needs
 * no hooks).  Two devices that changed the same kind are merged per kind:
 *  - lists (tours, places, ways, favourites, theory, faults) are unions –
 *    against the copy both last agreed on (the "base"), so that a favourite
 *    taken out on one device is taken out on the other as well;
 *  - the settings and the map's layers: the newest wins (the settings of the
 *    device itself – graphics, resolution, the wheel, the server – stay
 *    apart and are never sent).
 *
 * (the port's) A document is a Json; "nothing stored" is a null Json (the original's null).
 */
#pragma once

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/task.h"
#include "platform/json.h"
#include "platform/plat.h"

namespace fs::net {

class ServerClient;

/** One kind of progress: where it lives in the browser and how two copies are merged. */
struct KindDef {
  std::string kind;
  /** the document as it is in the browser now (null: nothing stored) */
  std::function<Json(plat::Storage& store)> read;
  /** put a merged document into the browser */
  std::function<void(plat::Storage& store, const Json& data)> write;
  /** merge the browser's and the server's copies, given the copy both last agreed on (null: never synced) */
  std::function<Json(const Json& base, const Json& local, const Json& remote)> merge;
};

/**
 * A three-way merge of two lists of items with keys: what one side added is
 * added, what one side took out (it is in the base but not there any more)
 * is taken out; the order is the local one, then what came from the other
 * side.  Without a base (`base` not an array) it is the union.
 */
std::vector<Json> mergeLists(const Json* base, const std::vector<Json>& local, const std::vector<Json>& remote, const std::function<std::string(const Json&)>& key);

/** settings that belong to the device, not to the player: never sent, never taken over */
extern const std::vector<std::string> DEVICE_SETTINGS;

void stampLocal(plat::Storage& s, const std::string& kind, double t);

/** the shared part of the settings */
Json sharedSettings(const Json& all);

/** The kinds of progress the game has (and where each is in the browser). */
const std::vector<KindDef>& kinds();

struct SyncOptions {
  ServerClient* client = nullptr;
  plat::Storage* store = nullptr;
  /** null: kinds() */
  const std::vector<KindDef>* kinds = nullptr;
  std::function<double()> now;
  /** a kind was changed from the server (the game takes over the settings, …) */
  std::function<void(const std::string& kind, const Json& data)> pulled;
};

class ProgressSync {
 public:
  /** a kind was changed from the server (set by the game's side: net/online.h) */
  std::function<void(const std::string& kind, const Json& data)> pulled;
  /** the last round: when it ended, and whether it worked */
  double lastSync = 0;
  std::string lastError;

  explicit ProgressSync(SyncOptions o);
  ~ProgressSync();

  /** can it sync now (a server with progress, signed in)? */
  bool possible() const;
  /**
   * Look whether anything changed in the browser (call every few seconds).
   * True: something did – a push is due once `quiet` ms passed without more.
   */
  bool look();
  /** Something changed and nothing more for `quiet` ms: time to push. */
  bool due(double quiet = 5000) const;
  /** Pull and push all kinds (or those changed only); rounds asked for while one runs are run after it. */
  Task<void> sync(bool onlyDirty = false);

 private:
  struct KindState {
    double rev = 0;
    Json base;
  };
  struct SyncState {
    std::string who;
    std::map<std::string, KindState> kinds;
  };
  ServerClient* client_;
  plat::Storage* store_;
  const std::vector<KindDef>* kinds_;
  std::function<double()> now_;
  /** what each kind was in the browser when last looked at (its JSON) */
  std::map<std::string, std::string> seen_;
  /** changed here since the last push */
  std::set<std::string> dirty_;
  /** when the last change was seen (ms; for the pause before pushing) */
  double changedAt_ = 0;
  std::optional<Task<void>> running_;
  bool again_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  std::string who() const;
  SyncState loadState();
  void saveState(const SyncState& st);
  Task<void> job(bool onlyDirty);
  Task<void> round(bool onlyDirty);
  Task<void> syncKind(const KindDef& k, SyncState& st, double remoteRev, bool unchangedThere);
};

}  // namespace fs::net
