// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/net/netrender.ts @ v1.7.7
/**
 * The other players of a session in the world: each one's vehicle drawn
 * with the models the game has for its kind (the traffic's car body, the
 * bus, the lorries, the tractor, the motorcycles; a person for somebody on
 * foot; a plain block for what has no model to spare – the tram, the
 * aeroplane, the cranes), a name over it, and the boxes they stand in for
 * the player's collider (the player's vehicle stops at them: nothing more
 * is shared – no physics between players).
 */
#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "net/multiplayer.h"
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

class RemotePlayers {
 public:
  const std::shared_ptr<Group> group = make<Group>();
  /** where they stand, for the collider and the traffic */
  std::vector<PlayerBox> boxes;

  RemotePlayers();
  ~RemotePlayers();
  RemotePlayers(const RemotePlayers&) = delete;
  RemotePlayers& operator=(const RemotePlayers&) = delete;

  /** Draw them as they are now (`time`: seconds, for the indicators' blinking). */
  void update(const std::vector<Shown>& list, double time, double dt);
  void clear();
  /**
   * The boxes as lines for the collider (sim/collision.h: x1, z1, x2, z2, y per
   * side): the player's vehicle stops against them like against a wall.
   */
  std::vector<float> segments() const;
  /** how many vehicles are drawn now (tests) */
  size_t drawnCount() const { return drawn_.size(); }

 private:
  struct Drawn {
    std::string key;
    ObjectPtr root;
    std::unique_ptr<VehicleModel> model;
    std::unique_ptr<CarExterior> car;
    std::shared_ptr<Sprite> tag;
    std::string tagText;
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

  void tag(const std::string& id, const std::string& name, double x, double y, double z, std::vector<std::string>& seen);
  void drop(const std::string& id);
};

}  // namespace fs::net
