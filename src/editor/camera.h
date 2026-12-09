// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's camera (docs/EDITOR.md 4.2): it looks at a place on the ground from a
 * distance – straight down ("top": dragging moves the map, as on a map) or from the side
 * ("orbit": dragging turns round the place).  Two fingers move and zoom in both.
 * Free of the DOM and of the engine: numbers in, a place and a direction out.
 */
#pragma once

#include <functional>

namespace fs::ed {

class EditCamera {
 public:
  /** the place looked at */
  double x = 0;
  double y = 0;
  double z = 0;
  /** how far away the eye is (m), which way it looks (0: north, as a vehicle's yaw) and how steeply down (radians, 0 level … π/2 straight down) */
  double dist = 60;
  double yaw = 0;
  double pitch = 0.9;
  /** looking straight down */
  bool top = false;
  // --- 2.6 lane c: the fly and the walk camera of 4.2 ---
  /**
   * "fly": the eye is what stays – a drag looks round from it, two fingers move it sideways and up, a pinch (the
   * wheel) flies forwards and back the way it looks.  The place looked at is kept `dist` in front of the eye, so
   * that everything that asks where the view looks (the world loads round it, a tool puts something "here") goes
   * on working.  "walk": the same with the eye at a person's height above the ground, moving over it.
   */
  bool fly = false;
  bool walk = false;
  static constexpr double EYE_HEIGHT = 1.7;
  /** 'top' | 'orbit' | 'fly' | 'walk' */
  const char* mode() const { return top ? "top" : walk ? "walk" : fly ? "fly" : "orbit"; }
  /** Another camera; the eye stays where it is where that can be (into fly and walk), else the place looked at. */
  void setMode(const char* name);
  /** The eye put at a place, looking a way (yaw as a vehicle's, pitch down positive) – in any mode. */
  void setEye(double ex, double ey, double ez, double yawTo, double pitchDown);
  // --- end 2.6 lane c ---

  static constexpr double MIN_DIST = 4;
  static constexpr double MAX_DIST = 1500;

  /** Begin at a place, seen from where a camera stood (ex, ey, ez) – or from the south-west above it. */
  void lookAt(double px, double py, double pz, double ex, double ey, double ez);
  void setTop(bool on);
  /** A drag by (dx, dy) of the picture's height: turns round the place (orbit) – in the top view it moves the map. */
  void drag(double dx, double dy, double aspect);
  /** Moves the place over the ground: the picture goes with the fingers (dx, dy in parts of the picture's height). */
  void pan(double dx, double dy);
  /** Nearer (factor < 1) or further away. */
  void zoom(double factor);
  /** Turns round the place (two fingers twisted, the top view's way of turning). */
  void turn(double angle);
  /** The place keeps to the ground (`ground(x, z)`: its height, NaN where nothing is loaded). */
  void settle(const std::function<double(double x, double z)>& ground);

  /** where the eye is, and the vertical field of view (degrees) */
  void eye(double& ex, double& ey, double& ez) const;
  double fov() const { return top ? 30 : fly || walk ? 60 : 50; }

 private:
  double pitchNow() const { return top ? 1.5533 : pitch; }
};

}  // namespace fs::ed
