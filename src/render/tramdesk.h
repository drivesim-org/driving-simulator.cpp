// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The instruments on the desk of the tram's cab, drawn into a canvas texture: the controller's position,
 * the speedometer, the speed and the controller's notch in the middle, and the tram's telltales – the way
 * asked for at the next switch, the pantograph, the doors, the emergency brake.
 *
 * The port's own (issue #1 of driving-simulator.cpp, item 9): 1.7.7 puts the car's cluster on the tram's desk
 * (render/fleet.ts TramCab: an InstrumentPanel) – a rev counter, the fuel and the mileage, and its gear display
 * always at 'P', since the car under the tram stands parked.  An electric tram has none of these: this panel shows
 * what its driver reads instead, in the same size and place (768 × 256, render/instruments.h).
 */
#pragma once

#include "engine/engine.h"
#include "platform/canvas.h"

namespace fs {

/** What the desk shows (game/game_frame.cpp updateVisuals, from the TramDriver). */
struct TramDeskState {
  double speedKmh = 0;
  /** the controller: −1 full brake … 1 full power */
  double lever = 0;
  bool emergency = false;
  /** the way asked for at the next switch: 1 left, −1 right, 0 straight on (TramDriver::wish) */
  int wish = 0;
  bool doorsOpen = false;
  /** the pantograph: 0 down … 1 at the wire, and whether it is on its way up */
  double panto = 1;
  bool pantoUp = true;
  /** under the wire (else the pantograph has nothing to touch), and the regional tram with its own engine */
  bool wired = true;
  bool hybrid = false;
  /** 3.1.5: reverse shunting gear, active door traction interlock warning, door side (-1/0/+1), and cycle phase (0..4) */
  bool reverseGear = false;
  bool doorInterlock = false;
  int doorSide = 1;
  int doorPhase = 0;
};

/** The controller's notch as the HUD's strip shows it in the gear's place (game.ts: "+50", "−30", "0", "!", or "R"/"R+50" in reverse). */
std::string tramNotch(double lever, bool emergency, bool reverseGear = false);

class TramDesk {
 public:
  /** the speedometer's end (km/h): a little above the tram's top speed (sim/tramdrive.h TRAM.vmax: 70 km/h) */
  static constexpr double SPEED_MAX = 80;

  const Canvas canvas;
  /** the dials, drawn once */
  const Canvas face;
  TexturePtr texture;

  TramDesk();
  TramDesk(const TramDesk&) = delete;
  TramDesk& operator=(const TramDesk&) = delete;

  /** Redraw at most ~20 times a second. */
  void update(const TramDeskState& s, double now);

 private:
  Ctx2D ctx_;
  double last_ = 0;

  void drawFace();
};

}  // namespace fs
