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
 * editor's patches use (game/mapreports.h: '' the official server, "none" none).
 * 2.4 (lane p): the players' photos (net/images.h) – a layer of the big map, the viewer of one
 * (ui/photoviewer.h), the server's pictures for the reality view, the upload in the account panel.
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
#include "net/images.h"  // 2.4 (lane p)
#include "net/multiplayer.h"
#include "net/netrender.h"
#include "net/sync.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "reality/types.h"  // 2.4 (lane p)
#include "sim/playerstate.h"

namespace fs {
struct Settings;
class SceneryCollider;
class PhotoViewer;  // 2.4 (lane p)
struct ExtraLayer;
class Renderer;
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
  /** 3.0.0: a multiplayer session started (true) or ended (false) – HUD quick-chat bar visibility */
  std::function<void(bool active)> onlineActive;
  /** 3.0.0: while in a session, a periodic nudge (~4 Hz) so the big map can refresh remote markers */
  std::function<void()> remoteChanged;
  // --- 2.4 (lane p): the players' photos ---
  /** the game's layer of panels (the viewer goes over everything there) */
  dom::El ui;
  /** let the player pick a place on the big map; `done` gets it (world x, z) – the map closes again */
  std::function<void(std::function<void(double x, double z)> done)> pickOnMap;
  /** (the port's) a panorama of the viewer is showing: what covers the 3D canvas steps aside (false: back) */
  std::function<void(bool on)> cover;
  /** (the port's) new pictures came: the big map draws them, if it is open */
  std::function<void()> photosChanged;
  /** widest texture the graphics chip takes */
  int maxTexture = 4096;
  // --- end lane p ---
  // --- G4 (2.5): the review queue of the world editor's patches (ui/patchqueue.h) ---
  /**
   * Look at a patch of the queue on the map: the game goes into the editor where it acts (`hasBox`: x, z is
   * its middle), the patch applied as a copy of the queue.  '' it is shown (the panels are gone); else the key
   * of the text that says why not (no map open, another map, not now).
   */
  std::function<std::string(const std::string& region, const Bytes& file, bool hasBox, double x, double z)> reviewPatch;
  /** open the review queue (ui/patchqueue.h showPatchQueue; null: the admin panel offers none) */
  std::function<void(std::function<void()> back)> patchQueue;
  /** the admin decided on a patch (or deleted it): the copy taken to look at it goes */
  std::function<void(const std::string& id)> reviewDone;
  // --- end G4 ---
  // --- 2.6 lane x: the queue's leftovers (docs/EDITOR.md 3.7) ---
  /** what this game's applier says of a patch of the queue that is looked at here now, and the build of the map it is on (nullopt: it is not applied here) */
  struct ReviewReport {
    std::string map;
    std::string text;
  };
  std::function<std::optional<ReviewReport>(const std::string& id)> reviewReportOf;
  /** where the player is, on which map: the queue's "only near me" (nullopt: on no map) */
  struct ReviewPlace {
    std::string region;
    double x = 0;
    double z = 0;
  };
  std::function<std::optional<ReviewPlace>()> reviewPlace;
  // --- 2.6 lane x: end ---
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
  // --- 2.6 lane g ---
  /** another player's world event (the player's id, its kind, its data) – the game's doors listen ("door") */
  std::function<void(const std::string& id, const std::string& kind, const Json& data)> onEvent;
  // --- 2.6 lane g: end ---
  // --- 2.6.x lane editor ---
  /** another player joined the session (their id) – the host tells them the doors' state */
  std::function<void(const std::string& id)> onJoin;
  // --- 2.6.x lane editor: end ---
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

  /** 3.0.0: a remote player marker for the HUD minimap and the 2D big map. */
  struct RemoteMarker {
    std::string id;
    std::string name;
    double x = 0;
    double z = 0;
    double yaw = 0;
    std::string paint;
    double speedKmh = 0;
    std::string vehicleKind;
  };
  std::vector<RemoteMarker> remoteMarkers() const;

  /** 3.0.0: send a quick emote / chat reaction ("Hi!", "Follow me!", "Drift!", "Race?", "Nice!", "Wait up!"). */
  bool sendEmote(const std::string& text);
  /** 3.0.0: show a chat/emote from a remote player as a 3D speech bubble and brief HUD toast. */
  void receiveEmote(const std::string& id, const std::string& text);
  /** 3.0.0: remote player horn presses (rising edge, within 120 m) since the last call. */
  std::vector<RemoteHorn> takeRemoteHorns();

  /** Join a session by its code (signed in, or as a guest by `guestName`). */
  void join(const std::string& code, const std::string& guestName = "");
  void leave();
  /** the browser's tab is hidden: what changed goes out now, as far as it gets */
  void hidden();

  std::string t(const std::string& key, const std::vector<std::pair<std::string, std::string>>& p = {}) const;

  // --- 2.4 (lane p): the players' photos (net/images.h) ---
  ImageCache images;
  ImageUrls urls;
  /** the viewer, while one is open (ui/photoviewer.h) */
  std::unique_ptr<PhotoViewer> viewer;
  /** Open a picture in its viewer (over the game); `back`: what was there before. */
  void openImage(const ServerImage& img, std::function<void()> back = nullptr);
  /** The viewer's panorama, drawn by the game's frame while it shows one. */
  void renderViewer(Renderer& renderer, const dom::El& canvas);
  /** The server's pictures near a place, for the reality view (public ones and the player's own). */
  Task<std::vector<StreetImage>> realityImages(double lat, double lon);
  /** the big map's layer (ui/maplayers.h extraLayers.photos) – for the tests */
  void drawPhotos(const Ctx2D& g, double W, double H, double scale, const std::function<double(double)>& sx, const std::function<double(double)>& sy);
  std::function<void()> photoAt(double px, double py, double scale, const std::function<double(double)>& sx, const std::function<double(double)>& sy);
  // --- end lane p ---

 private:
  RemotePlayers remote_;
  std::vector<Shown> shown_;
  std::vector<float> segments_;
  double lookT_ = 0;
  double syncT_ = 0;
  double remoteTickT_ = 0;
  bool colliderOn_ = false;
  bool guestTold_ = false;
  std::function<void()> unlisten_;
  int onlineListener_ = 0;
  int visibilityListener_ = 0;
  /** a session that ended, kept until the next frame (it may end inside its own handler) */
  std::unique_ptr<MultiplayerSession> ended_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  /** 2.4 (lane p): the map's layer of the photos, as handed to ui/maplayers.h */
  std::unique_ptr<fs::ExtraLayer> photoLayer_;

  void tryJoin();
  void pulled(const std::string& kind);
  void clearOthers();
  void chatLine(const ChatLine& l);
};

}  // namespace fs::net
