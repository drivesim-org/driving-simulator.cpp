DriveSim: Your Streets – the desktop app (experimental)
=======================================================

The game in a window of its own: it starts straight into a free drive with the HUD
(the menus of the web version are not drawn yet).  The map comes over the network
the first time (https://drivesim.org/map/, else the GitHub Pages copy).

Start it:
  Linux    ./drivesim            (needs OpenGL ES 3 through EGL – Mesa – and X11 or Wayland)
  Windows  DriveSim.exe          (OpenGL ES 3 is ANGLE over Direct3D 11, beside it)
  macOS    DriveSim.app          (not signed: the first time, right-click → Open, or
                                  xattr -dr com.apple.quarantine DriveSim.app)

Keys as in the browser (WASD / arrows, Space …), mouse look, a gamepad.  --touch shows the
touch controls, --help lists the options (--start=free --vehicle=car --lang=en --size=1600x900 …).

Source and licence (AGPL-3.0-only): https://github.com/drivesim-org/driving-simulator.cpp
Fonts: SIL Open Font License (fonts/).  ANGLE and SwiftShader (Windows, macOS): their licences
in licences/angle.
