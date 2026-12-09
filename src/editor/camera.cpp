// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/camera.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace fs::ed {

void EditCamera::lookAt(double px, double py, double pz, double ex, double ey, double ez) {
  x = px;
  y = py;
  z = pz;
  const double dx = px - ex, dy = py - ey, dz = pz - ez;
  const double flat = std::hypot(dx, dz);
  const double d = std::hypot(flat, dy);
  if (d > 2 && d < 600 && dy < -0.5) {
    dist = std::clamp(d, 12.0, 250.0);
    // (the way the camera looked: yaw 0 looks north, towards −z)
    yaw = std::atan2(-dx, -dz);
    pitch = std::clamp(std::atan2(-dy, flat), 0.35, 1.35);
  } else {
    dist = 60;
    yaw = 0.6;
    pitch = 0.9;
  }
}

void EditCamera::setTop(bool on) {
  top = on;
  if (on) fly = walk = false;
}

// --- 2.6 lane c ---
void EditCamera::setEye(double ex, double ey, double ez, double yawTo, double pitchDown) {
  yaw = yawTo;
  if (!top) pitch = fly || walk ? std::clamp(pitchDown, -1.3, 1.5) : std::clamp(pitchDown, 0.12, 1.5);
  const double p = pitchNow();
  const double flat = dist * std::cos(p);
  x = ex - std::sin(yaw) * flat;
  y = ey - dist * std::sin(p);
  z = ez - std::cos(yaw) * flat;
}

void EditCamera::setMode(const char* name) {
  const std::string to = name ? name : "";
  double ex = 0, ey = 0, ez = 0;
  eye(ex, ey, ez);
  const bool wasFree = fly || walk;
  top = to == "top";
  walk = to == "walk";
  fly = to == "fly" || walk;
  if (fly) {
    // (the eye stays; the place looked at a short way ahead, so that moving and loading keep their measure)
    if (!wasFree) dist = std::clamp(dist, 8.0, 30.0);
    setEye(ex, ey, ez, yaw, pitch);
  } else if (wasFree) {
    // (back to a place on the ground: the one looked at, seen from above again)
    pitch = std::clamp(pitch, 0.35, 1.35);
    dist = std::clamp(dist * 3, 12.0, 250.0);
  }
}
// --- end 2.6 lane c ---

void EditCamera::drag(double dx, double dy, double aspect) {
  if (top) {
    pan(dx, dy);
    return;
  }
  // --- 2.6 lane c: looking round from where the eye is (the picture goes with the finger) ---
  if (fly) {
    double ex = 0, ey = 0, ez = 0;
    eye(ex, ey, ez);
    setEye(ex, ey, ez, yaw + dx * 1.8 * aspect, pitch - dy * 1.6);
    return;
  }
  yaw -= dx * 3.2 * aspect;
  pitch = std::clamp(pitch + dy * 2.4, 0.12, 1.5);
}

void EditCamera::pan(double dx, double dy) {
  // --- 2.6 lane c: the flying eye moves sideways and up; the walking one over the ground ---
  if (fly && !top) {
    const double reach = walk ? 14.0 : std::max(6.0, dist);
    const double rx = std::cos(yaw), rz = -std::sin(yaw);
    x -= rx * dx * reach;
    z -= rz * dx * reach;
    if (walk) {
      x += -std::sin(yaw) * dy * reach;
      z += -std::cos(yaw) * dy * reach;
    } else y += dy * reach;
    return;
  }
  // the picture's height shows this many metres at the place looked at
  const double span = 2 * dist * std::tan(fov() * 0.5 * 3.14159265358979 / 180);
  // (seen from above the screen's "up" is the way the camera looks; the flatter the view, the further a drag reaches)
  const double fwd = dy * span / std::max(0.35, std::sin(pitchNow()));
  const double right = -dx * span;
  const double fx = -std::sin(yaw), fz = -std::cos(yaw);
  const double rx = std::cos(yaw), rz = -std::sin(yaw);
  x += fx * fwd + rx * right;
  z += fz * fwd + rz * right;
}

void EditCamera::zoom(double factor) {
  // --- 2.6 lane c: flying (walking) forwards and back, the way the eye looks ---
  if (fly && !top) {
    const double go = std::clamp((1 - factor) * std::max(10.0, dist) * 1.5, -60.0, 60.0);
    const double p = walk ? 0 : pitch;
    x += -std::sin(yaw) * std::cos(p) * go;
    z += -std::cos(yaw) * std::cos(p) * go;
    y += -std::sin(p) * go;
    return;
  }
  dist = std::clamp(dist * factor, MIN_DIST, MAX_DIST);
}

void EditCamera::turn(double angle) {
  if (fly && !top) {
    double ex = 0, ey = 0, ez = 0;
    eye(ex, ey, ez);
    setEye(ex, ey, ez, yaw + angle, pitch);
    return;
  }
  yaw += angle;
}

void EditCamera::settle(const std::function<double(double x, double z)>& ground) {
  if (!ground) return;
  // --- 2.6 lane c: the flying eye keeps above the ground, the walking one at a person's height over it ---
  if (fly && !top) {
    double ex = 0, ey = 0, ez = 0;
    eye(ex, ey, ez);
    const double ge = ground(ex, ez);
    if (ge == ge && (walk || ey < ge + 0.6)) y += (walk ? ge + EYE_HEIGHT : ge + 0.6) - ey;
    return;
  }
  const double g = ground(x, z);
  if (g == g) y = g;
}

void EditCamera::eye(double& ex, double& ey, double& ez) const {
  const double p = pitchNow();
  const double flat = dist * std::cos(p);
  // (behind the place, against the way it looks)
  ex = x + std::sin(yaw) * flat;
  ey = y + dist * std::sin(p);
  ez = z + std::cos(yaw) * flat;
}

}  // namespace fs::ed
