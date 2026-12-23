# The game in a window of its own (SDL3): the desktop and Android apps

`fahrsim-sdl` is the native build of the game (the same code the tests run: `external/progressive-engine/src/platform/native`)
with a real window: SDL3 makes the window, an OpenGL ES 3.0 context, the loudspeakers and the
hands.  It is off by default in the development build (`-DFS_SDL3=ON`); the tests and the browser
build are not touched by it.  Since 2.2.0 CI builds and packages it as apps – Android (APK),
Linux, Windows and macOS – and runs each once to prove that it draws the drive (see "The apps in CI"
below).  `external/progressive-engine/src/platform/sdl` uses only SDL's portable calls.

## Building

Needs SDL3 (3.2 or newer; `pkg-config --modversion sdl3`), EGL and GLES 3 (as the native tests do).

    FS_CMAKE_ARGS=-DFS_SDL3=ON tools/t.sh sdl_smoke_test     # configure once with the option, build and run the smoke test
    tools/t.sh fahrsim-sdl --start=free --vehicle=car         # build and run the game (the option stays in build/)

(by hand, elsewhere: `cmake -B build -G Ninja -DFS_SDL3=ON && cmake --build build -t fahrsim-sdl`)

## Running

The command line is the page's address: every `--name=value` becomes `?name=value`, so
`fahrsim-sdl --start=free --vehicle=car --lang=en` is the page opened with
`?start=free&vehicle=car&lang=en`.  Without `--start` the menu opens, as in the browser (since 2.4:
the page is painted natively, see "The page without a browser").  The program's own options:

| option | |
|---|---|
| `--region=ID` | open that region (from map-assets over the network; settings: region) |
| `--map=DIR` | the site's own map (map.json, tiles …); otherwise `MAP_DIR`, `public/map`, or the original's `public/map` beside the repository |
| `--site=DIR` | the site's other files – signs/, parts/, lang/, data/ (default: the repository's `web/`) |
| `--offline` | nothing from the network |
| `--size=WxH` | the window's size in points (1280x720) |
| `--frames=N`, `--shot=PATH` | stop N pictures after the game is ready (writing the last frame as a PNG) |
| `--mute`, `--novsync` | no sound; do not wait for the screen's refresh |
| `--touch` | the pointer counts as coarse (a touch screen): the touch controls are shown from the start, and work with the mouse too |
| `--editor-save=MODE` | (2.5) what the world editor's Done does – the setting `editorSave` (`download`, `device`, `server`, `download+server`, `ask`), kept; CI's scripted runs say `download`: no test patch goes to the server |
| `--script=STEP;STEP…` | a run through the interface (CI): `wait:MS`, `until:SELECTOR[\|TEXT]` (shown), `tap:SELECTOR[\|TEXT]` (a finger on its middle, through SDL's event path), `state:NAME` (the game's state: menu, drive, pause …), `tapif:SELECTOR[\|TEXT]` (a tap if it is shown within 8 s), `shot:NAME` (NAME.png beside `--shot`; on Android a log line `script: shot NAME` and a 6 s pause for adb's screencap), `key:CODE`, `log:TEXT`, (2.5) `tapat:X,Y` (a finger at X %, Y % of the window), `tapground:M` (a finger on the ground M metres ahead of the vehicle, where the camera of the moment shows it – the 3D view, e.g. the world editor's offer).  Done: the program ends (Android: goes on); a step that times out ends it with 1 |

On Android the same words come from the intent's string extra `args`
(`adb shell "am start -n org.drivesim.app/org.libsdl.nativeapp.NativeActivity --es args '--lang=en --script=…'"`).

Without a map on disk (and without `--offline`) the map comes over the network, fetched as the
browser would: from `https://drivesim.org/map/` when its `map.json` answers (one byte of it is asked
for at the start), else from the 1.7.7 site (`https://drivesim-org.github.io/driving-simulator.ts/map/`).
(2026-12-03, morning: drivesim.org's `map/` answered 404 and the apps took the 1.7.7 site's map;
since midday drivesim.org redirects `map/…` (302) to the 1.7.7 site, which the apps follow.  From 2.2.0
on its `map/map.json` may also be a pointer `{"base": "<address>"}` that the game follows – v22/site.)  A package (below) finds `web/` and `fonts/` beside
the program (`SDL_GetBasePath`; in the macOS .app: `Contents/Resources`).
localStorage (settings, progress) is kept in SDL's folder for the app (`SDL_GetPrefPath`:
`~/.local/share/MaurerAnton/fahrsim2/localStorage.txt` on Linux – the folder keeps its name from before the
game was renamed, so that nobody's settings are lost).

Without a display, `SDL_VIDEODRIVER=offscreen` draws without a window (for the smoke test and
for pictures).

## How it fits

* `external/progressive-engine/src/platform/sdl/sdl_host.cpp` – the window, the context (`plat::gl::native::adoptCurrentContext`:
  `gl_native.cpp` makes no EGL context of its own then, only the game's framebuffer), the loop
  (events → host queue `plat::native::pump()` → `plat::native::runFrames()`, which runs what
  `requestAnimationFrame` holds, the game's frame among it → sound → present), the hands.
* The renderer draws unchanged into its framebuffer (the "canvas's drawing buffer", whose size
  the game sets from innerWidth × devicePixelRatio and its pixel-ratio cap); the window shows it
  stretched to the window (`glBlitFramebuffer`), as a browser stretches the canvas.
* Over it, the interface: `external/progressive-engine/src/platform/overlay.h` – `fs::sdlOverlayHook` hands back an RGBA
  picture (premultiplied, top row first, with a version that changes with its pixels); the window
  draws it over the whole frame.  Since 2.4 the picture is the whole page – the menus, the HUD, the
  touch controls and their "⋯" sheet – laid out and painted by `external/progressive-engine/src/platform/native/pageview.*`
  ("The page without a browser" above; 2.2's `src/ui/sdlhud.*`, which painted the HUD and the touch
  controls by hand, is gone).  The window offers every finger and the left mouse button to
  `fs::sdlOverlayPointerHook` first: what lands on the interface is the page's (the touch controls feed
  `Input` through their own pointer handlers, as in the browser); everything else goes to the 3D view.
  The wheel, typed text and keys meant for a field are offered too (`sdlOverlayWheelHook`,
  `sdlOverlayTextHook`, `sdlOverlayKeyHook`; `sdlOverlayWantsText` asks for SDL's text input).
* Keys go to the element that has the focus (else the page's body, and up to window) with the browser's `code` and `key`; the mouse
  as pointer events (`pointerType` 'mouse'), `wheel` (100 a notch), `click`, `dblclick`,
  `contextmenu` at the canvas; fingers as pointer events ('touch') and touchstart/move/end;
  gamepads as `navigator.getGamepads()` in the 'standard' layout (the triggers are buttons 6
  and 7); the window's size as innerWidth/innerHeight, `devicePixelRatio`
  (SDL_GetWindowPixelDensity) and the 'resize' event; focus lost as 'blur'.
* Sound: `audioNative::mix()` (audio_native.cpp) plays the Web Audio graphs the game builds –
  oscillators (also PeriodicWaves), buffer sources, gains, biquad filters, delays, stereo
  panners, a plain compressor, every setting's automation and nodes that move settings – into
  an SDL audio stream (48 kHz stereo, about 0.1 s ahead).

## The page without a browser (2.4)

`external/progressive-engine/src/platform/native/pageview.*` shows the whole page – the menus (the stage, the classic menu and the
carousel), the region and map choice, the settings, the pause menu, "What's new", the full map, the HUD,
the touch controls and their "⋯" sheet – in the window, the same page the browser shows, built by the same
code (`src/ui`).  Nothing is drawn by hand per menu:

* **Style** (`pagecss.*`): the site's own sheets (`web/css/*.css`, in the order `web/index.html` links them)
  over a sheet of the browser's own (Chromium's defaults, dark colour scheme), parsed and cascaded: selectors
  with `:not :is :where :has :nth-child :first/last-child :empty :checked :disabled :focus :focus-within
  :active` and `::before ::after ::placeholder` (`:hover` never holds), `@media` (width, height, aspect ratio,
  orientation, `hover`, `pointer`), `!important`, inheritance, `var()`, the shorthands, `calc() min() max()
  clamp()`, `env(safe-area-inset-*)` (SDL_GetWindowSafeArea: the status bar and the cutout of a phone).
* **Layout** (`pagelayout.*`): block flow, lines of text (wrapping, `white-space`, `text-align`,
  `text-overflow: ellipsis`, `line-clamp`, inline boxes and inline-blocks), flex (direction, wrap, grow and
  shrink, gap, the alignments, auto margins, order), grid (`repeat(auto-fill, minmax())`, `fr`, spans,
  auto placement), absolute and fixed boxes, relative offsets, 2D transforms, boxes that scroll.  The boxes
  are written back to the page (`getBoundingClientRect`, `clientWidth`, `scrollHeight`), so the interface's
  code that measures (the steering bar, the map windows) works as in a browser.
* **Painting**: backgrounds (colours, linear and radial gradients), borders and rounded corners, text with
  its shadow, SVG (innerHTML and elements, `currentColor`), pictures, canvases (the corner map, the full
  map), the form controls (buttons, check boxes, radio buttons, sliders, text fields with the caret,
  selects, progress bars), opacity, z-index, clipping, a thin bar where a box scrolls.  Painted again only
  when the page, the window or a canvas in it changed, at up to 1.5 picture pixels a CSS pixel.  Emoji
  come from the bundled Noto Emoji (outlines), ▲ ▼ ☰ ✕ … from a subset of Noto Sans Symbols 2.
  What it costs is said in the log every 30 s (`pageview: N layouts (… ms each), N pictures (… ms each)`):
  in CI's Android emulator (SwiftShader, software) about 6 ms a layout and 13–20 ms a picture while driving.
* **Touch, mouse, keys**: a finger or the left button that lands on the interface is the page's – the
  `pointerdown/move/up` (and `touch…`, `mouse…`) events go to the element under it, pointer capture as the
  page asks, `click` where it went down and up; `:active` while it is down; a finger that moves more than
  10 px in a box that scrolls scrolls it (the wheel too); fields take the focus and the typing (SDL's text
  input – the phone's keyboard comes up), Backspace, Enter; a `<select>` opens a list of its options (44 px
  and more a row); sliders follow the finger; a label clicks its control; `<details>` opens.  What lands on
  nothing of the interface goes to the 3D view as before.  Keys go to the element that has the focus.

* **Text in every script of the game's languages** (2.5): each piece of text is shaped with HarfBuzz – Arabic,
  Persian and Urdu letters joined (and lam-alef as one), the conjuncts, half forms and vowel signs of Hindi and
  Bengali (ि and ে before their consonant, marks above and below), kerning and ligatures – in the bundled Noto Sans
  Arabic, Devanagari and Bengali (`third_party/fonts`, OFL; Chinese, Japanese and Korean still from the machine's
  fonts).  Right to left: `dir="rtl"` (the game sets it on `#ui` for ar, fa, ur) and `direction: rtl` resolve the
  Unicode Bidirectional Algorithm (SheenBidi, `external/progressive-engine/src/platform/native/bidi.*`) over each paragraph of a block's inline
  content; a line's words, spaces, inline boxes and atoms are put in the order rule L2 gives, each word's own letters
  laid by the canvas in its direction, so a Latin name or "3D" in an Arabic sentence reads left to right in its place,
  and the isolates (LRI … PDI) the texts carry hold.  `text-align: start/end`, flex rows and grids follow the
  direction.  The canvas's `fillText`/`measureText` shape the same way (their `direction`).  Checked by
  `tests/pageview_test.cpp` (the game's words for "Settings" in ar, fa, ur, hi, bn against HarfBuzz's glyphs; the bidi
  order of runs and words; ink of right-to-left lines from the right) and in CI against Chromium: the job "Native
  build and tests" paints the game's titles in the five scripts and compares them line by line with headless
  Chromium's picture of the same page and fonts (`tools/ci/compare-shaping.py`); the desktop and Android runs take
  the menu in Arabic and in Hindi (`menu-ar.png`, `menu-hi.png`).

**The world editor** (2.5, G5 – docs/EDITOR.md 5.9 "As built (G5, 2.5.0)") is offered and used in the apps as in
the browser: a tap on the 3D view offers "Edit"; the editor's layer takes fingers (two fingers pinch, move and twist),
the wheel and – since 2.5 – the right and the middle mouse button (`OverlayPointer::button`).  Files go through the
system (`external/progressive-engine/src/platform/sdl/sdl_files.cpp`): choosing – SDL's open dialog, on Android the documents' picker (a
`content://` address, its name from the ContentResolver); saving – the desktop's save dialog in Downloads (no dialog
possible: into Downloads), Android 10+ straight into `Download/DriveSim` (MediaStore; before 10: "save as");
sharing (Android) – the share sheet with the saved file.  `FS_SAVE_DIR` still writes into a folder without asking.

Not (yet): `:hover`, animations and transitions (their end state is shown), box shadows and blurs, floats (in the
flow), tables (blocks); a canvas's `direction: inherit` is taken as ltr (a browser takes the canvas element's).

## What works, what does not (yet)

Works: the 3D world, driving with keys, mouse look, the wheel, gamepads, resizing, the sound
the game makes with Web Audio (engine, tyres, wind, clicks, signals …).

Tried on the development tablet (2026-11-25) only with `SDL_VIDEODRIVER=offscreen` (the agent's
shell reaches neither the Wayland nor the X display): the smoke test passes on the Mali-G52
(Panfrost) – 120 of 120 frames, state "drive", no GL error –, `--shot` writes the expected
picture of the car on the start place, and SDL's `disk` audio driver
(`SDL_AUDIO_DRIVER=disk SDL_AUDIO_DISK_OUTPUT_FILE=…`) records the idling engine.  Keys,
mouse, fingers and gamepads have not been tried by hand yet.  `--touch --shot=…` shows the
touch controls painted over the drive (2026-11-25); pressing them has not been tried by hand.

Not yet:
* Speech (spoken instructions) is silent: the native host has no speech synthesis.
* The network is the `curl` program on Linux and macOS, WinHTTP on Windows (2.4: no console flashing up,
  no curl.exe needed), Java's HttpURLConnection on Android – asked on up to four threads of its own: the
  picture goes on while a region's tiles download.  The WebSocket (playing together, `wss://` to the
  official server) works on every platform since 2.4 – each with the system's TLS
  (`external/progressive-engine/src/platform/native/netstream.h`); `--net-check[=URL]` checks both (HTTPS and `wss://`) and ends.
* No region is guessed from the IP address (the first start in the browser does that).
* Pointer lock, fullscreen, vibration, tilt steering, geolocation: not wired.
* The compressor is a simple one (no make-up gain); oscillators are not band-limited.

## Desktop apps (Linux, Windows, macOS)

`.github/workflows/desktop.yml` builds `fahrsim-sdl` on GitHub's runners (every push to `main`), packs
it with what it needs beside it and runs it once from the package (below).  Artifacts, named for the
2.x release: `drivesim-<commit>-linux-x86_64` (a tar.gz), `drivesim-<commit>-windows-x86_64` (a zip),
`drivesim-<commit>-macos-arm64` (DriveSim.app, zipped), and `…-check` beside each (the picture, the log).

| | compiler | SDL3 | OpenGL ES 3.0 | package |
|---|---|---|---|---|
| Linux x86_64 | GCC 14 | 3.4.20, built in CI, static | the system's Mesa (EGL + GLES; llvmpipe without a GPU) | `drivesim`, `web/`, `fonts/`, README, licences – a tar.gz |
| Windows x86_64 | MSYS2 CLANG64 (clang, libc++) | MSYS2's | ANGLE (MSYS2's `angleproject`) over Direct3D 11 | `DriveSim.exe` (a window, no console), its DLLs, `web/`, `fonts/`, `licences/` – a zip |
| macOS arm64 | Homebrew's LLVM clang, libc++ bundled (Apple's clang rejects parts of the C++26 code) | 3.4.20, built in CI, static | ANGLE (vcpkg, `tools/ci/angle.sh`, cached) over Metal | `DriveSim.app` (Frameworks/: libEGL, libGLESv2, libpng; Resources/: web, fonts) – zipped, signed ad hoc only; macOS 15 or newer (Homebrew's libc++, bundled, is built for it) |

Windows and macOS have no OpenGL ES of their own: `cmake -DFS_ANGLE_DIR=DIR` links ANGLE's libEGL and
libGLESv2 (and takes the Khronos headers from `DIR/include`), and `sdl_host.cpp` tells SDL to load
those very libraries (`SDL_HINT_EGL_LIBRARY`, `SDL_HINT_OPENGL_LIBRARY`).  ANGLE's back end can be
chosen with `ANGLE_DEFAULT_PLATFORM` (`d3d11`, `warp`, `metal`, `gl` …).

Installing: Linux – unpack, `./drivesim` (needs Mesa's libEGL/libGLESv2 and X11 or Wayland);
Windows – unpack, `DriveSim.exe`; macOS – unpack, the first start by right-click → Open (the app is
not notarised; or `xattr -dr com.apple.quarantine DriveSim.app`).  No installer, no auto-update.

## The apps in CI: proven to draw

Every build is started once on the runner and its picture checked by `tools/ci/check-shot.py`
(only Python's standard library): it fails unless the picture has many distinct colours (> 150, no
colour on more than 70 %), the sky (top middle) differs from the ground (lower middle), and the HUD's
street block is painted top left (a dark panel with light writing).  The map comes **over the
network**, as on a player's machine: `https://drivesim.org/map/` when it answers, else the 1.7.7
site's (no test map is bundled – a network failure on the runner fails the check).  Each desktop job also runs its package once with `--net-check` (step "Network (HTTPS, wss://)": `GET
https://drivesim.org/api/v1/info`, and a guest at a made-up session of `wss://drivesim.org/api/v1/ws` – the server
opens, says `bye`, closes); the emulator job has the app check the same before the game starts (`NETCHECK=1`:
the property `debug.drivesim.netcheck`) and fails unless logcat says "net-check: passed".

* **Android** (`android.yml`, job "emulator"): the x86_64 APK in an Android 14 emulator (API 34,
  google_apis, pixel_6: 2400 × 1080, KVM, `-gpu swiftshader_indirect` – OpenGL ES 3 in software),
  `tools/ci/android-render-check.sh`: installs and starts the APK, waits for "fahrsim-sdl: ready" in
  logcat, waits 45 s more, takes `adb exec-out screencap -p`; fails on the picture, on a crash in
  logcat (Fatal signal, FATAL EXCEPTION, ANR, "gone: signal") or when the app is no longer running.
  Artifact `drivesim-<commit>-android-emulator-check`: screen.png, logcat.txt, check.json.
  The game's window must hold the input focus.  The emulator's own apps' error dialogs are not the game's: the
  runner's key 82 right after boot, while the launcher has no focused window yet, can end in "Pixel Launcher
  isn't responding" up to 20 s later – over the game, holding the focus (2.4, run 48142587117, both attempts;
  `hide_error_dialogs` only counts after a configuration change).  The check waits for a settled screen before
  it starts the app and, before the start, while it loads and in the focus test, stops any other app whose
  "isn't responding"/"keeps stopping" dialog is shown (its "Wait" tapped if it cannot be stopped).
  The focus is read from the live state (2.5): the window manager's `mCurrentFocus` and the input dispatcher's
  focused window (`dumpsys input`, "FocusedWindows" on the focused display), both must be the game's.  Not
  `dumpsys window | grep -m1 mCurrentFocus`: once any app had an ANR since the boot, `dumpsys window` begins with
  "WINDOW MANAGER LAST ANR" – the window state saved at that ANR, kept for two hours – and that grep read the
  launcher's focus of the ANR, unchanged however often the launcher was stopped (runs 48180979239, 48199472923,
  48220355435); `dumpsys input` likewise ends with its state "at time of last ANR".  The dumps of the focus test
  are kept (`dumpsys-{window,input,activities}-*.txt`).  `android.yml`'s input `provoke_anr` (workflow_dispatch)
  freezes Settings on a key before the start – a foreign app's ANR on purpose, to show the check copes.
* **The menus, used** (2.4): both checks start the app with a scripted run (`--script`, above): the
  start menu ("What's new" first, closed, where it shows) → a tap on its start button → the drive → a tap on the street block (the pause menu) → its
  settings → back → resume → the drive again → (2.5) the world editor: a finger on the road ahead (`tapground:12`),
  "Edit", the road's speed limit a step up ("+" in its inspector), Done → the drive → the menu.  Pictures `menu`,
  `screen`/`shot` (the drive), `pause`, `settings`, `back`, `offer`, `editor`, `editor-changed`, `editor-done`,
  `after-editor` (`offer` on the desktop only: Android's 6 s pause for a picture outlasts the offer), `menu-again`; the drives are checked as before, the menus with `check-shot.py --menu --differs`
  (light writing on dark panels, not the drive's picture), the editor's with `--editor` (the same, and the 3D world
  beside the panels).  The patch Done saved must be there: on the desktop in `OUT_DIR/saved` (`FS_SAVE_DIR`, holding
  the limit `mf`), on Android in the device's Downloads (logcat: `fahrsim-sdl: saved …`).
* **Desktop** (`desktop.yml`): `tools/ci/desktop-render-check.sh` runs the unpacked package with
  `--script=… --shot=… --mute --novsync --size=1280x720` (Linux under Xvfb with Mesa's llvmpipe;
  Windows on the runner's desktop, ANGLE on the "Microsoft Basic Render Driver" – WARP; macOS on the
  runner's desktop, ANGLE on Metal – the "Apple Paravirtual device"; when it falls, lldb's backtrace and
  macOS's crash report are printed and kept).  The macOS runner's screen is 1024 × 768: the window, and
  so the picture, is smaller than asked for.

## Android (experimental)

An APK of the same program: `src/app/main_android.cpp` is the entry
(`ANativeActivity_onCreate` → `SDL_AndroidNativeActivity` → main_sdl.cpp's main), built as
`libmain.so` by `cmake/android.cmake` with the SDL3 fork **j4niwzis/SDL** (commit `91c08de8`,
NativeActivity profile: `SDL_ANDROID_NATIVE_ACTIVITY`, static, no Vulkan, no camera, the NDK's
`native_app_glue`) – the setup progressive-chat uses, without its self-made NDK: the game is
C++26 without modules, so the runner's NDK builds it.  No Java is compiled: the activity's classes
(`org.libsdl.nativeapp.NativeActivity`) are written as a `classes.dex` by the fork's own dex
writer (`build-scripts/native-activity/dex`, C++23 with `import std` – built in CI with clang 23
and CMake 4).  `tools/android/apk.sh` links `android/AndroidManifest.xml` (the app `org.drivesim.app`), the icon and the
app's name in the phone's language – "DriveSim: Your Streets", `tools/android/strings.mjs` writes it from the game's texts –
(`android/res`) against the SDK's `android.jar` with aapt2, puts in the dex, the stripped
library and the assets, lines the archive up and signs it (see "Signing").

**Building** happens in GitHub Actions only (`.github/workflows/android.yml`; this machine has
no room for an NDK): every push to `main`, or by hand (`gh workflow run android.yml --ref <branch>`).
The APKs are the run's artifacts `drivesim-<commit>-android-arm64-v8a` (phones today),
`…-android-armeabi-v7a` (32-bit phones) and `…-android-x86_64` (the emulator, Chromebooks):

    gh run download <run id> -n drivesim-<commit>-android-arm64-v8a
    adb install -r drivesim-<commit>-android-arm64-v8a.apk   # or open the file on the phone
    adb logcat -s fahrsim                                     # what it says (stdout and stderr go there)

**Signing.**  When the repository has the secrets `ANDROID_DEV_KEYSTORE` (a PKCS12 keystore, base64)
and `ANDROID_DEV_KEYSTORE_PASS` (its password, the key's too; alias `drivesim-dev`), every APK is
signed with that development key: a newer build installs over an older one and keeps its settings.
Without them (forks, or before the secrets are set) each build makes a key of its own, and an APK
of another build is installed only after the old one is removed (`adb uninstall org.drivesim.app`;
builds before the game was renamed were `io.github.maureranton.fahrsim2`, another app to the phone).
`tools/android/apk.sh --keystore F --ks-alias A` (password in `APK_KS_PASS`) signs by hand.  It is a
development key, not a release key for a store.

**What it is:** arm64-v8a, armeabi-v7a or x86_64, Android 8.0 (API 26) or newer, OpenGL ES 3.0, held sideways.  The
site's files (`web/`) and the fonts are the APK's assets, read through SDL (`SDL_LoadFile`: a
relative path is an asset there); localStorage is kept in the app's own folder; the map comes
over the network (drivesim.org's, else the 1.7.7 site's – see "Running"; Java's `HttpURLConnection` through JNI –
`external/progressive-engine/src/platform/sdl/android_net.cpp`), so the first drive needs the internet and waits for the map.
The game starts straight into a free drive, with the touch controls; the window is laid out in
CSS pixels of the display's scale, as a phone's browser does.  stdout and stderr go to logcat
(tag `fahrsim`), and a crash says its signal there before Android's tombstone.

**Tried in an emulator, not on a phone yet:** every build runs in CI's Android 14 emulator (x86_64,
SwiftShader) and draws the drive with the HUD and the touch controls (2026-12-03, see above).  Seen
there: Android's status bar (the clock, the battery) is drawn over the top of the picture – the
street block lies under the clock – and a black band is left on the display cutout's side
(the dex writer's activity knows no immersive mode yet; since 2.4 the page keeps out of SDL's safe area).
Since 2.4 the menus, the region chooser, the pause menu and the "⋯" sheet are the page's, painted natively
(above) and used by the CI check's scripted run.  Not there: speech, vibration, tilt steering, geolocation; a release key for a store.
Going to the background stops the pictures and writes localStorage; whether the GL context
survives that on every phone is not known.

**The activity made anew** (the screen turned at the start, a theme or a package changed): Android
ends the game's thread – main returns – and starts main again in the same process.  Since 2.2.3
main_sdl.cpp then empties the page and the host's queues (`plat::native::forgetPage()`,
`dom::native::reset()`), `sdl::close()` resets the host (its `quit` flag, the overlay's GL objects)
and the adopted framebuffer, and `gpu::forgetContext()` makes objects that outlive a game (static
geometries and materials) take new GL handles in the new context.  Before, the second start fell
(signal 11, the CI emulator check of 57eeab1) or ended at once (`quit` still set); `tests/pagereset_test.cpp`.
The emulator check forces this path every run: it sets the app's language twice (`cmd locale
set-app-locales`, a change the activity does not take itself), once while it drives and once while it
loads, and the game must get ready and draw again.  A crash logs its pc and its offset in
libmain.so (`gone: pc …`) and hands the signal on to debuggerd (the tombstone in logcat); the
emulator job names those addresses with the build's unstripped library (artifact
`…-android-x86_64-symbols`, `crash-symbolized.txt` in the check's artifact).
