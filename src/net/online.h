// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/net/online.ts @ v1.7.7
/**
 * The game's connection to a Fahrsim Baunatal server, all in one place: the
 * client (net/client.h), the progress kept in step (net/sync.h) and playing
 * together (net/multiplayer.h, net/netrender.h) – and the panels for them
 * (ui/netpanels.h).  The game holds one Online and calls a few hooks: each
 * frame, the boxes of the others for its traffic, the panels from the
 * settings and the pause menu.
 *
 * Without a server nothing of this does anything (and costs nothing).
 *
 * (the port's) The server is the one of Settings.server – the address the map reports and the
 * editor's patches use (game/mapreports.h: '' the official server, "none" none).  The players'
 * photos (net/images.ts) come with the reality view's picture viewer: not in this build yet.
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "engine/engine.h"
#include "net/client.h"
#include "net/multiplayer.h"
#include "net/netrender.h"
#include "net/sync.h"
#include "platform/dom.h"
#include "sim/playerstate.h"

namespace fs {
struct Settings;
class SceneryCollider;
}  // namespace fs

namespace fs::net {

/** The one client and sync of the page (made on first use; they live as long as the program). */
struct NetCore {
  ServerClient& client;
  ProgressSync& sync;
};
NetCore netCore();

/** The server address a setting names ('' none): game/mapreports.h mapReportServer. */
std::string serverOf(const std::string& setting);
/** … and the setting for an address ('' the official server; "none" none). */
std::string settingOf(const std::string& url);

/**
 * Before the game is built: the server and token of the address taken over
 * (the token out of the address bar), and – when signed in – the progress
 * pulled, so that the game starts with it.  Waits at most `wait` ms (a
 * server that does not answer delays nothing for longer); without a server,
 * (the port's) or without a token to sign in with, it returns at once.
 */
Task<void> netBeforeStart(double wait = 2500);

/** What Online needs of the game. */
struct OnlineHost {
  Settings* settings = nullptr;
  std::shared_ptr<Object3D> scene;
  SceneryCollider* collider = nullptr;
  /** show a panel over the game (an empty El: none) */
  std::function<void(dom::El node)> show;
  /** a short line in the HUD (chat, joined, left) */
  std::function<void(const std::string& text, const std::string& sub)> message;
  /** where the player is (nothing: no drive) */
  struct Where {
    double x = 0;
    double z = 0;
    double yaw = 0;
  };
  std::function<std::optional<Where>()> where;
  /** the map's build: players of a session should have the same */
  std::function<std::string()> mapStamp;
  /** the settings were changed from the server: apply them */
  std::function<void()> settingsChanged;
  /** the fault log was changed from the server: read it again */
  std::function<void()> faultsChanged;
  /** put the player near (x, z) (from the pause menu: a free drive only) – false: not now */
  std::function<bool(double x, double z)> goNear;
};

class Online {
 public:
  ServerClient& client;
  ProgressSync& sync;
  OnlineHost host;
  std::unique_ptr<MultiplayerSession> session;
  /** the code to join once the game is ready (?join=) */
  std::optional<std::string> joinCode;
  /** the panels redraw on changes while open */
  std::function<void()> redraw;
  /** the player's session panel wants the chat as it comes */
  std::function<void(const ChatLine&)> onChat;
  /** the guest name typed in the session panel (kept over redraws) */
  std::string guestName;

  explicit Online(OnlineHost host);
  ~Online();
  Online(const Online&) = delete;
  Online& operator=(const Online&) = delete;

  /** "Account / server" (from the settings). */
  void account(std::function<void()> back);
  /** "Play together" (from the pause menu). */
  void together(std::function<void()> back);
  /** The server address changed (the account panel): stored in the settings, connected anew. */
  void setServer(const std::string& url);

  /** Each frame: the progress looked at, the own state sent, the others drawn. `me`: the own vehicle (null: none). */
  void frame(double dt, const Snapshot* me);
  /** The others' vehicles for the traffic: it brakes for them as for any other obstacle. */
  void obstacles(std::vector<PlayerState>& into) const;

  struct Other {
    std::string id;
    std::string name;
    bool host = false;
    const Snapshot* at = nullptr;
  };
  /** the players in the session, for the panel (with where they are now) */
  std::vector<Other> others() const;

  /** Join a session by its code (signed in, or as a guest by `guestName`). */
  void join(const std::string& code, const std::string& guestName = "");
  void leave();
  /** the browser's tab is hidden: what changed goes out now, as far as it gets */
  void hidden();

  std::string t(const std::string& key, const std::vector<std::pair<std::string, std::string>>& p = {}) const;

 private:
  RemotePlayers remote_;
  std::vector<Shown> shown_;
  std::vector<float> segments_;
  double lookT_ = 0;
  double syncT_ = 0;
  bool colliderOn_ = false;
  bool guestTold_ = false;
  std::function<void()> unlisten_;
  int onlineListener_ = 0;
  int visibilityListener_ = 0;
  /** a session that ended, kept until the next frame (it may end inside its own handler) */
  std::unique_ptr<MultiplayerSession> ended_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  void tryJoin();
  void pulled(const std::string& kind);
  void clearOthers();
  void chatLine(const ChatLine& l);
};

}  // namespace fs::net
