// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/camera.h"

#include <algorithm>
#include <cmath>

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

void EditCamera::setTop(bool on) { top = on; }

void EditCamera::drag(double dx, double dy, double aspect) {
  if (top) {
    pan(dx, dy);
    return;
  }
  yaw -= dx * 3.2 * aspect;
  pitch = std::clamp(pitch + dy * 2.4, 0.12, 1.5);
}

void EditCamera::pan(double dx, double dy) {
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

void EditCamera::zoom(double factor) { dist = std::clamp(dist * factor, MIN_DIST, MAX_DIST); }

void EditCamera::turn(double angle) { yaw += angle; }

void EditCamera::settle(const std::function<double(double x, double z)>& ground) {
  if (!ground) return;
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
