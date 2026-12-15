// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/net/netrender.ts @ v1.7.7
/**
 * The other players of a session in the world: each one's vehicle drawn
 * with the models the game has for its kind (the traffic's car body, the
 * bus, the lorries, the tractor, the motorcycles; a person for somebody on
 * foot; a plain block for what has no model to spare – the tram, the
 * aeroplane, the cranes), with their real paint colour, chosen car body and
 * 3D tuning cues, a nameplate, chat/emote speech bubbles, drifting tyre smoke
 * plumes, and the boxes they stand in for the player's collider (the player's
 * vehicle stops at them: nothing more is shared – no physics between players).
 */
#pragma once

#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "net/multiplayer.h"
#include "platform/audio.h"
#include "render/car.h"
#include "render/fleet.h"
#include "render/people.h"

namespace fs {
struct VehicleDef;
}  // namespace fs

namespace fs::net {

/** One of the others, as the game hands it over to be drawn. */
struct Shown {
  std::string id;
  std::string name;
  Snapshot s;
};

/** a box another player's vehicle stands in (for the collider and the traffic) */
struct PlayerBox {
  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
  double length = 0;
  double width = 0;
  double speed = 0;
};

/** A remote player's horn press heard within range (rising edge of Snapshot::horn). */
struct RemoteHorn {
  std::string id;
  std::string name;
  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
  double speed = 0;
  double dist = 0;
};

/** A chat/emote carried in Snapshot::more.emote that should show as a brief HUD toast too. */
struct EmoteNotice {
  std::string id;
  std::string text;
};

/**
 * Synthesise a short procedural two-tone car horn for a nearby remote player on the game's
 * WebAudio graph (a no-op when there is no running context, as in headless tests).
 * `relX`/`relZ`: source relative to listener (for stereo pan); `dist`: metres (attenuation).
 */
void playRemoteHorn(const AudioContext& ctx, const AudioNode& master, double relX, double relZ, double dist);

class RemotePlayers {
 public:
  const std::shared_ptr<Group> group = make<Group>();
  /** where they stand, for the collider and the traffic */
  std::vector<PlayerBox> boxes;

  RemotePlayers();
  ~RemotePlayers();
  RemotePlayers(const RemotePlayers&) = delete;
  RemotePlayers& operator=(const RemotePlayers&) = delete;

  /**
   * Draw them as they are now (`time`: seconds, for indicators, bubbles and smoke).
   * `ownX`/`ownZ`: the local player's world position when known (nameplate distance, horn range).
   */
  void update(const std::vector<Shown>& list, double time, double dt,
              double ownX = std::numeric_limits<double>::quiet_NaN(),
              double ownZ = std::numeric_limits<double>::quiet_NaN());
  void clear();
  /**
   * The boxes as lines for the collider (sim/collision.h: x1, z1, x2, z2, y per
   * side): the player's vehicle stops against them like against a wall.
   */
  std::vector<float> segments() const;
  /** how many vehicles are drawn now (tests) */
  size_t drawnCount() const { return drawn_.size(); }

  // --- 3.0.0 multiplayer fun: bubbles, smoke, horns & test introspection ---
  /** Show a speech bubble above a player's car for `duration` seconds starting at `nowSec`. */
  void showBubble(const std::string& id, const std::string& text, double nowSec, double duration = 5.0);
  bool hasBubble(const std::string& id, double nowSec) const;
  std::string bubbleText(const std::string& id) const;
  /** Rising-edge horn events within 120 m since the last call. */
  std::vector<RemoteHorn> takeHorns();
  /** New chat/emote texts carried in Snapshot::more.emote since the last call. */
  std::vector<EmoteNotice> takeEmoteNotices();
  /** Resolved 0xRRGGBB paint of a drawn vehicle (tests). */
  int paintHexOf(const std::string& id) const;
  /** Resolved real car body id ("" = compact default) of a drawn vehicle (tests). */
  std::string bodyOf(const std::string& id) const;
  /** Number of 3D tuning accent meshes attached to a drawn vehicle (tests). */
  size_t accentCountOf(const std::string& id) const;
  /** Billowing tyre-smoke particle pool (tests). */
  int activeSmokeCount() const { return smokeLive_; }
  long long smokeEmitted() const { return smokeEmitted_; }

 private:
  struct BubbleState {
    std::string text;
    double until = 0;
  };
  struct EmoteSeen {
    std::string text;
    double stamp = 0;
    bool set = false;
  };
  struct SmokeSlot {
    double x = 0, y = 0, z = 0;
    double vx = 0, vy = 0, vz = 0;
    double age = 0;
    double life = 1.6;
    double size0 = 0.65;
    double size1 = 3.2;
    double rot = 0;
    double rotVel = 0;
    double shade = 0.92;
  };
  struct Drawn {
    std::string key;
    ObjectPtr root;
    std::unique_ptr<VehicleModel> model;
    std::unique_ptr<CarExterior> car;
    std::shared_ptr<Group> accentGroup;
    size_t accentCount = 0;
    std::string bodyId;
    std::string tuningKey;
    std::string paintHex;
    std::shared_ptr<Sprite> tag;
    std::string tagText;
    std::string tagSub;
    std::shared_ptr<Sprite> bubble;
    std::string bubbleShown;
    double tagNext = 0;
    const VehicleDef* def = nullptr;
    double spin = 0;
  };
  struct Tag {
    std::shared_ptr<Sprite> tag;
    std::string text;
  };
  std::map<std::string, Drawn> drawn_;
  /** the people on foot among them */
  std::unique_ptr<PeopleRenderer> people_;
  std::vector<PersonPose> poses_;
  std::map<std::string, Tag> tags_;
  CarVisualState vs_;
  std::map<std::string, BubbleState> bubbles_;
  std::map<std::string, EmoteSeen> emoteSeen_;
  std::map<std::string, bool> hornHeld_;
  std::vector<RemoteHorn> pendingHorns_;
  std::vector<EmoteNotice> emoteNotices_;

  // tyre smoke pool (single Points draw call, like the racing track's drift smoke)
  GeometryPtr smokeGeo_;
  std::shared_ptr<Points> smokePoints_;
  AttrPtr smokePos_, smokeSize_, smokeAlpha_, smokeRot_, smokeShade_;
  UniformPtr smokeViewH_;
  std::vector<SmokeSlot> smokePool_;
  int smokeLive_ = 0;
  int smokeNext_ = 0;
  double smokeAccum_ = 0;
  long long smokeEmitted_ = 0;
  uint32_t smokeRng_ = 0x9e3779b9u;

  void tag(const std::string& id, const std::string& name, double x, double y, double z, std::vector<std::string>& seen);
  void drop(const std::string& id);
  void buildSmokePool();
  void spawnSmoke(double wx, double wy, double wz, double vx, double vz, double drift, bool plume);
  void updateSmoke(double dt);
  double rand01();
};

}  // namespace fs::net
