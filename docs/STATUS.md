# Where the port stands

The working list of the 2.0.0 push (started 2026-11-24, target ≈ 2026-11-28). Kept current by the lead;
`README.md` has the short version for readers.

## The goal, in the owner's words

A working game with as many of 1.7.7's features as fit, faster than 1.7.7. What players care about most:

1. **Regions:** one map – opened from the display, the in-car mini map or the M key – that shows every region
   there is and lets them pick a region or a place. No trip to the settings. Regions outside Hesse were never
   tested in 1.7.7: test them here.
2. **The autopilot and everything around it** (drive to a place, tours, watching it drive).
3. The rarely used vehicles (forklift, cranes, aeroplane …) can wait.

## What 2.0.0 contains (released 2026-11-24)

**From 1.7.7:** the map layer (every region), vehicle physics, traffic, signals and rules, the autopilot with trips,
tours, "drive there" and "turn around", lessons, the HUD with menus and settings, the maps (mini map, big map,
search, path drawing, transit-free layers), controls (keys, gamepad, touch stick, tilt), sound and speech, 28
languages; the scenery (trees, parked cars, signs, far terrain, facades, headlights); cars, trucks, buses,
articulated lorries, tractors with their trailers and the CE lessons; motorcycles; the finer car at "very high";
the cranes; the aeroplane with its autopilot; pedestrians on the pavements and crossings.

**New in 2.0:** one map for all regions (world layer, region cards, the region's schema before it is loaded, "Put the
car here" across maps); a light map style; the whole road network and every town name at every zoom; a search over
every town and loaded street plus online Photon search; aerial photographs for all of Germany (14 states' open DOP,
Sentinel-2 cloudless 2016 for Europe); regions' tiles fetched one by one by byte range; all 308 regions checked
(307 open – Duisburg's tiles are missing from map-assets).

**For 2.1 (not ported yet):** theory lessons and the theory exam (game/theory*, exam/*, ui/learn*), weather and seasons
(game/weather, render/weather, windscreen, season, dirt, snowtracks, grass, wipers), trams and buses by timetable
(sim/timetable, tramdrive, world/stops, buslines, render/trams, transit, stopmodels, ui/transitmap), roadworks,
narrowings, level crossings and signs with times (sim/roadevents, narrowings, levelcrossing, signtime, world/extrasigns),
the forklift and the practice-yard drills (sim/forklift, game/forklift*, drills, beams), replays and watching
(game/replay, spectate, showdrive, pointwatch), the stage and carousel menus, cyclists, emergency vehicles and
wildlife, water, wading, fuel and services, riding trams and buses as a passenger (render/passenger), the finer
trucks (fleetdetail), rear openings, multiplayer, the reality view, map packs, the version picker; people's shadows (needs a custom depth
material in the engine).  For 2.1.0 (on main): the weather and seasons, trams and buses by timetable, roadworks, narrowings, level crossings and
signs with times, the forklift, the class B drills and the headlights, the 3D theory lessons (game/theory*, render/theory*,
ui/learnplan), an experimental SDL3 build with a native canvas painter and HUD (docs/SDL.md); the theory exam, sign trainer, "spot the danger" and lesson log (game/exam, ui/learn; the 3D
theory scenes are hooks in ui/learnplan.h), getting out and walking, the doors, bonnet and boot in play, cars put down on the map
and getting into them (game_foot.cpp, spawncar; game_onfoot_test).  Known-failing tests at 2.0.0: `render_actors_test` (its reference dump of the original was
made without the people renderer; to be made anew), `game_bike_test` (the motorcycle starts in a car park and stands
after ~29 m, so the bend that should show the lean is ridden at walking pace – the scenario needs a street start).
`crane_play_test` (since the crash at exit is fixed – engine/gpu.h – it runs to its end: the keys A and W do not
reach the tower crane's controls – the jib does not slew, the hook does not rise; the crane panel reads the keys
itself, as in 1.7.7: to be found in 2.1).

## What 2.1.1 is to contain (started 2026-11-26)

A small patch: what the player sees first comparing 2.1.0 with 1.7.7, and the three known-failing tests. Nothing
from the 2.2 list comes into it – no replays, no riding as a passenger, no cyclists, emergency vehicles or wildlife,
no water, fuel or services, no finer trucks, no multiplayer, reality view, map packs or version picker.

(The checkout in `/home/user/ds2` stood at Release 2.0.0 and was 87 commits behind; pulled to `1de7455`, 2.1.0
published, before this list was made.)

### The four overlays of the driving frame: translated, never driven – wired since `ee95e3e`

In 1.7.7 they stand in one block of the frame method (`src/game/game.ts:6759-6787`); the port's frame
(`src/game/game_frame.cpp:567`) stops after drawing the vehicle's own glass. At v2.1.0 no file includes the three
headers – `src/ui/hudmirror.h`, `src/ui/queuelabels.h`, `src/ui/signaltimers.h` have no includer at all – and no
test names them. They compile in both builds only because CMake globs `src/*.cpp`.

| Piece | Lines | What the game layer has to call |
| --- | --- | --- |
| `ui/signaltimers.h` (`TimerHead`, `SignalTimers`) | 278 | `update(app.camera, w, h, uiScale, signalHeads->spots, walker ? pedPoles : null, signals)` while driving, no lesson, `settings.signalTimers` – else `hide()` (game.ts:6760) |
| `ui/queuelabels.h` (`QueueLabels`) | 178 | `update(app.camera, w, h, uiScale, traffic->cars, signals, settings.lang)` while driving with traffic, no lesson, `settings.queueLabels` – else `hide()` (game.ts:6766) |
| `ui/hudmirror.h` (`HudMirror`) | 221 | `frame({mirrors, cockpit, eye, eyeLocal, far, refresh, lang})` (game.ts:6769) |
| `ui/mirrorzoom.h` (`MirrorZoomPanel`) with `render/mirrorzoom.h` and `MirrorLook` of `game/cockpit.h` | 281 + 165 | `frame({mirrors, cockpit, eye, far, lang})` whenever there is input (game.ts:6780) |

Everything they need is already in the port: `app.canvas/renderer/scene/camera`, `eyeWorld`, `model.eye`,
`signalHeads->spots` (render/actors.h:128), `pedPoles` (game.h:330), `settings.uiScale`, `Input`.

**Done 27.11.** All four are called from the frame method now (`src/game/game_frame.cpp:620-655`), each made on its
first call and `hide()`n when its setting or the state says so, as in 1.7.7. Two things came back with the wiring and
were dead before:

- **The mirror key `Y` and the round mirror button.** `input.cpp:455` fires `mirror`, `ui/hudlayout.cpp:35` puts the
  button on the screen and `ui/mirrorzoom.cpp:67` answers the action – and now that the panel is built, both go round
  the mirrors (left → right → inside → none) as they do in 1.7.7.
- **Putting the inside mirror where the player wants it.** `Mirror::place()` (the rail shift and the size of
  `insideMirror`) is called again: mode `"hud"` takes the glass out of the car and draws the frame, dragged along the
  top of the picture and resized by its grip (0.6…2.0).

### The known-failing tests of 2.0.0 (checked again at `1de7455` on 26.11.)

All three are gone – two were failures of the November binaries, the third a stale test, not the port:

| Test | State at 2.1.0 | What had to be done |
| --- | --- | --- |
| `game_bike_test` | **passes** (leans 10.8° into the bend at 6.9 km/h) | nothing |
| `crane_play_test` | **passes** (jib slews 0.000 → 0.189, rope 12.00 → 9.23) | nothing |
| `render_actors_test` | **passes** (930 lines bit for bit, 26.11.) | nothing |

`render_actors_test` counted the people's and the emergency vehicles' groups as cars and still asserted a traffic
group without them; `src/render/actors.ts:56` makes both in the constructor. Its dump now filters them the way
`tools/diff/render_cars.ts` does, and the fixture was current all along – the dumper re-run against 1.7.7 gives it
byte for byte.

### Tests for what gets wired – `tests/ui_overlays_test.cpp` (new)

One file for all four (`LINK: ui render engine game input sim world platform core i18n geo audio`): the seconds a
light still shows what it shows and the colour that comes next, nothing over a light that is out of order, and the
pedestrians' light that only counts once somebody has pressed; the wording of a queue's label in English and German
(`120 m · 18 cars · wait about 45 s`) and four cars one after the other on a made-up road; the inside mirror's frame
in the HUD – put by its fractions of the picture, dragged, made larger by its grip, clamped to 0.6…2.0, and the glass
back in the car again; and looking into a mirror large: the round button and the mirror key going round the mirrors,
the × and a second tap putting the panel away, a tap on the glass.  Everything that needs a picture is asked only
when `renderer.available()`, and both mirror parts are left out when no GL context can be made at all.

### Trams (checked 27.11.)

`tests/tram_test.cpp` (origin `tests/game/tram.test.ts @ v1.7.7`) passes at `ee95e3e`: power and brake, the stop with
its doors and passengers, the way at a switch as the indicator asks, and what the instructor says.  Trams drive –
there is no stub left anywhere in `sim/tramdrive.cpp`, `sim/rail.cpp`, `render/trams.cpp` or `render/fleet.cpp`
(`TramCab`), and `game/vehicles.cpp` gives the tram its own kind out of `BUS_DEF`.

### Order

1. ✔ `signalTimers` and `queueLabels`, wired in `game_frame.cpp` (`7cf1ac6`).
2. ✔ `HudMirror` with `Mirror::place()` for shift and size, the glass out of the car for mode `"hud"`, and
   `MirrorZoomPanel` bringing the mirror key and the round button back.
3. ✔ The known-failing tests: `tests/known-failing.txt` is empty again; `render_actors_test` mends its own filter
   (`ee95e3e`), `game_bike_test` and `crane_play_test` passed all along.
4. ✔ The new stage test `tests/ui_overlays_test.cpp` – five checks pass.
5. ✔ The 2.1.1 entry in the release notes: an intro and four items in all 28 languages (`i18n-extra/<code>.json`,
   then `node tools/i18n-export.mjs`), stamp `a6a94bfc9283`.

## Who does what (branches `w/<name>`, worktrees `/home/user/ds2w/<name>`)

| Branch | Part | State |
| --- | --- | --- |
| main (lead) | foundation, renderer, hosts, the App with regions (files from map-assets, tiles by byte range), deploy, the browser's entry page | running |
| w/engine | maths, scene graph, geometries, curves – all matching three.js r187 | ✔ merged |
| w/i18n | 28 languages as JSON (`web/lang`), `tr()`, Intl hooks | ✔ merged |
| w/outline | country outlines for the world map (`web/data/outline.bin`, Natural Earth) | ✔ merged |
| w/world | map layer at v1.7.7 with typed tile sections, loader | ✔ merged · differential test finishing |
| w/sim | vehicle ✔ (matches the original) · signals, traffic, rules, autodriver | adapting to the merged map layer |
| w/audio | Web Audio layer, engine sounds, music, speech | finishing |
| w/game | settings, vehicles, nav, address, tour … | running |
| w/render-scene | props, parked, signs, signart, pedlights, far, facadedetail, headlights | finishing |
| w/render-cars | car, carBody, instruments, mirrors, actors, navscreen | running |
| w/input | `input/*`, touch stick, tilt steering, screen and world taps | started 24.11. |
| w/hud | `ui/hud` and the small pieces of the display (layout, mirrors, notices, lesson start …) | started 24.11. |
| w/maps | mini map, big map, search, path drawing … and **one map for all regions** (`docs/WORLD-MAP.md`) | started 24.11. |
| w/hub-a | `game/game.ts`: the class, boot, menu, driving loop, frame, cameras (`game.h`, `game.cpp`, `game_drive.cpp`, `game_frame.cpp`) | started 24.11. |
| w/hub-b | `game/game.ts`: the map and the autopilot's side – trips, tours, teleport, drive there, turn around (`game_trips.cpp`, `game_map.cpp`) | started 24.11. |

## Order of bringing it to the screen

1. ✔ Renderer and hosts proven (native GPU and headless browser), test site deployed.
2. ✔ The real map drawn natively (`tools/t.sh view out.png`): 36 tiles, 8326 roads; 71 draw calls and 625 000
   triangles at 1280×720 with shadows – 4–7 frames a second on the tablet's graphics chip *while a dozen builds
   ran beside it*; 1.7.7 made 1 in the same place. Looking down (16 calls, 237 000 triangles): 34.
3. ✔ The same in the browser, deployed (https://drivesim-org.github.io/driving-simulator.cpp/ – the test site; the official one is https://drivesim.org): the map under a free
   camera, any region by `?region=<id>` or the list on the page – tiles fetched one by one out of the regions' parts
   (Feldkirch, Austria: open in 0.9 s). `tools/t.sh regions_check` opens every region natively.
4. ✔ 24.11.: every helper branch merged; the whole game builds natively and in the browser, all 66 tests pass in CI, and
   the test site runs the C++ game: menu, free drive with traffic, HUD, mini map.  `autopilot_drive_test` drives
   1 km of a trip to Elgershausen on the real map by itself (30 km/h on average, never off its lane).
5. Traffic, signals, signs, rules; menu and lessons; sound.
6. Autopilot trips, big map, the world layer with all regions; region switching; a tool that opens every region.
7. Speed work on real phones; README progress table; release notes; 2.0.0.

## 2.4: playing together (lane m, branch `v24-m`)

Ported from 1.7.7: `src/net/client` (the server, the token per server, `?server=` `?tk=` `?join=`, accounts and the
admin API), `src/net/multiplayer` (sessions, snapshots drawn 100 ms behind, the chat, kicking), `src/net/sync` (the
progress kept on the server), `src/net/netrender` (the others' vehicles with the game's models, name tags, their boxes for
the collider and the traffic), `src/net/online` and `src/ui/netpanels` ("Account / server" in the settings, "Play
together" in the pause menu, the admin panel); wired in `game_online.cpp`, `game_frame.cpp`, `game_drive.cpp` and
`main_web.cpp` (netBeforeStart).  The server is the one of the setting the map reports use (`Settings.server`: '' the
official https://drivesim.org, `none` none).

How it talks to the server:
- **HTTP**: `plat::fetch` as before – the browser's fetch; natively the `curl` program (Linux, macOS), WinHTTP
  (Windows, since 2.4) or Java (Android).
  (2.4: the native `curl` fetch sends a request's body now – until 2.3 a POST/PUT/PATCH went out empty natively, so the
  server's JSON requests and the map reports failed there.)
- **WebSocket** (`external/progressive-engine/src/platform/websocket.h`): in the browser its own `WebSocket` (`library_websocket.js`) – players see
  each other drive in the browser build.  Natively (the SDL apps, the tests) the protocol is spoken by the game itself
  (`platform/native/websocket_native.cpp`, RFC 6455 on a thread of its own) over a byte stream – plain `ws://` a
  socket of its own; **`wss://` (the official server) with the system's TLS on every platform** (2.4, lane w:
  `platform/native/netstream.h`): Linux the system's OpenSSL 3 (`libssl.so.3`, borrowed at run time), macOS
  Network.framework (`tls_apple.cpp`), Android Java's `SSLSocket` through JNI with the platform's trust store and
  `HostnameVerifier` (`platform/sdl/android_tls.cpp`); Windows speaks the whole WebSocket through WinHTTP
  (`net_windows.cpp`, `ws://` and `wss://`), and its HTTP requests too (`winhttpFetch` in place of curl.exe).
  Certificates are checked everywhere (chain and host name), nothing loosens it.  Proven in CI on each platform:
  `fahrsim-sdl --net-check` (desktop.yml, step "Network (HTTPS, wss://)"; android.yml's emulator with
  `NETCHECK=1`) – `GET https://drivesim.org/api/v1/info` and a guest at a made-up session of the official
  WebSocket (open, `bye` not_found, close 4404).  The frames that came before the stream's end are read before the
  socket ends (macOS's TLS hands the answer, `bye`, the close and the end over at once – it closed 1006 with no
  message before); `tests/websocket_test.cpp` feeds such streams without a network.
- The native apps reach these panels too: since lane n (2.4.0) the whole page is painted natively (docs/SDL.md, "The page without a browser").
- The players' photos (`net/images.ts`: upload, the map layer, the viewer, the reality view's server pictures): lane p,
  below.
- (deviation) `netBeforeStart` waits for the server only when there is a token to sign in with – the official server
  is the default now, and a game without an account need not wait for it.

Tests: `net_test` (client and session against fakes), `net_sync_test` (the progress against a fake server keeping
revisions), `net_server_test` (two players and a guest against the real server of driving-simulator.ts, started by
`tools/net-server.mjs`; CI: the native job's step "Real server" with Node 26 – without a server the test skips).

## 2.4.0, lane r: the reality view, map packs, the version picker (from 1.7.7)

- **The reality view** (key F, the pause menu's 📷 tile, `?reality=1|test`, `?rv=panoramax,kartaview`): real
  photographs of where the car is – src/reality/{types,providers,local,imagemeta,testpano}, render/panorama (the
  360° view drawn with the game's renderer), ui/reality (the panel), wired in game/game_reality.cpp (and onAction,
  backPressed, openMap, the frame).  Free services on opt-in (Panoramax, KartaView; Mapillary with the player's own
  token – a token can be built in with `-DFS_MAPILLARY_TOKEN`), the player's own files (EXIF/XMP, lists beside them,
  file names – read on the device, nothing uploaded; Google Street View downloads included), a self-hosted
  `panos/index.json`, and links to the same place at KartaView, Mapillary, Panoramax, Google Street View / Maps /
  Earth and OpenStreetMap.  The platform's new calls: `plat::pickFiles` (several files or a folder – only their
  first bytes come over, and an address to show them by), `Request::anonymous` (no cookies, no referrer),
  `Renderer::maxTextureSize`/`getClearColor`.  Dropping files onto the panel (desktop browsers): lane p, below.
  Tests: `reality_test` (1.7.7's reality.test.ts without its indexing tool, and the panel on the native page).
- **Map packs** (settings → map): a map stored in the device from a release's files (map.tar or its parts, .tar.gz,
  loose files) – world/tarindex, world/mappack (in `plat::blobs`, pieces of exactly 8 MB), ui/mappacks; the App reads
  the chosen pack in place of the site's map (game/app.cpp `PackFiles`, the tiles through `mapFetch`).  Platform:
  `plat::readChosen` (a slice of a picked file), `plat::storageEstimate`, `plat::persistStorage`, `GunzipStream`
  (gzip inflated as it streams).  The developer mode's part cache (world/partcache.ts, tiles picked from map-assets'
  parts) is not part of it.  Tests: `mappack_test` (1.7.7's tarindex.test.ts and the pack's sorting, a whole pack
  stored and read back), `game_reality_mappack_test` (real map: the game started from a pack with the site's map gone,
  and the reality view with the drawn panorama).
- **The version picker** (settings → map: "Game version"; "What's new": ▶ at every version that can be played):
  game/versions, ui/versionpicker; `plat::assign` (location.assign).  The port's own site keeps no earlier versions
  (no versions.json there); the versions before 2.0.0 are the original game, played on its site (ORIGINAL_SITE,
  drivesim-org.github.io/driving-simulator.ts – 1.7.7 at its top, the earlier ones in its archive, as its
  versions.json says): `siteVersions` puts that list below the running version.  Should drivesim.org keep earlier
  2.x versions under v/ with a versions.json, they are read first.  Test: `versions_test`.

## 2.4.0, lane p: the players' photos, the developer mode's tile versions (from 1.7.7)

- **The players' photos** (a server that offers `images`): src/net/images (1.7.7's net/images.ts – the server's
  objects, the checks, the upload as multipart/form-data written by the game, the pictures round a place fetched by
  squares of 0.05°, a private picture's bytes fetched with the token and shown as a data: address), ui/photoviewer
  (a photo zoomed and moved; a 360° panorama looked round in by dragging, pinching, the wheel or the phone's turning –
  drawn with the game's renderer, render/panorama, as the reality view does: the frame draws it in state "map", the
  big map steps aside meanwhile), ui/netpanels `showUpload` / `showImage`, net/online (the big map's layer of the
  photos – `extraLayers.photos`, a tap opens one –, `realityImages` for the reality view's `extraImages`).
  Where a player meets it: Settings → Account / server → "Upload a photo or 360° panorama" (the file from the
  device's dialog, its place from its EXIF, else where the player is, or picked on the map; its direction; title;
  private or public); the photos on the big map (the layer "Photos"); the server's pictures among the reality
  view's.  (The port's: a file is chosen with a button – `net.pickFile` –, the original's alert() of the viewer
  is a line in the HUD, back/Esc closes an open photo before the map.)
  Tests: `net_images_test` (1.7.7's images test, the multipart body, the squares, the addresses; on the native page
  the upload panel from the account panel to the server, the map's layer and a tap on it, the viewer of a photo and
  of a panorama, the reality view's list), `net_server_test` (against the real server: uploaded with its preview,
  listed round its place, private until made public, its bytes, a 3:2 panorama refused, deleted).
  (v24-fix3, the phone check: "Pick on the map" from the **main menu** crashed the wasm build – the game's pick
  cleared `extraLayers.pick`, i.e. its own closure, before it closed the map and handed the place on; the big map now
  calls the pick on a copy and the game's pick takes what it needs out first.  Tests: `bigmap_test` (a pick that
  clears itself runs on), `game_photopick_test` (real map: the game in the menu, the upload panel, "Pick on the map",
  a tap – the menu again with the form and the place, twice).)

- **The developer mode's tile versions** (settings → map: "Developer: map tile versions"; the settings `devMap*`
  were there already): world/partcache (1.7.7's partcache.ts and the index part of tileversions.ts over the port's
  MapPart of world/mappart.h – a part of map-assets downloaded whole from the repository, the site or a stored map
  pack, held within the memory budget, the least recently used dropped first), game/game_devmap.cpp (applyDevMap:
  the cache made from the settings – anew only when they change –, the tiles it holds served before the site's through
  the TileManager's fetch, the index read once: which tiles ever had a version, "there is a newer part";
  onTileVersion: a version loaded now, or remembered for the next time the tile is loaded; tileVersionsFrame: the
  corner label on such a tile), ui/hud_devmap.cpp (the label – 44 px high, above the touch controls in touch mode –,
  its list with the loaded one marked, "now" or "next time", the bar of a download, the settings).  (The port's: the
  bar shows when a part's download begins – 1.7.7 never called its showAssetProgress; a part's map files other than
  tiles are the map's own parts' business here – world/mappart.h; a region's tiles come by byte range as before.)
  New text: `devMap.part`.  Test: `partcache_test` (1.7.7's partcache.test.ts and the index tests of
  patchpart.test.ts; the HUD's settings, label, list, question and bar on the native page).

- **Pictures dropped onto the reality view** (a desktop browser; a dropped folder brings all in it – 1.7.7's
  importDrop): `plat::dropFiles(element, head, whole)` (the next drop onto an element, the files as pickFiles has
  them; library_fahrsim.js `fsp_drop_files` / `fsp_drop_stop`, its file packing shared with `fsp_pick_files` as
  `FSD.packFiles`; natively `plat::native::dropOn` hands files over), the panel waits for drops while it is open
  (RealityPanel::takeDrops).  Test: `reality_test` (two drops taken over, none on a panel that went).

- **The look on a phone (2.4, branch `v24-look2`)**: 2.4.0's new screens seen at 390×844 and 844×390 in English and
  German; small faults mended in CSS (`web/css/style.css`, `editor.css` – "2.4 look" blocks): the server's fields and
  buttons 44 px high (the address field had 48 px between its label and its button), a checkbox's whole line its label,
  the settings' selects no wider than the panel ("Game version"), the developer's repository field with its words
  above it, the photo viewer's ✕, the reality view's buttons and links, the bridge / tunnel sheet's steppers one per
  line, the rows of "New road", a line's colours shown as coloured dots, long preset names broken into lines.

- **The look on a phone (2.5, branch `v25-phone`)**: 2.5.0's new screens seen at 390×844 and 844×390 in English,
  German and Arabic (CI's site of v25 26328be in headless Chromium; the review queue and the credits against the real
  server of `server/patches` on this machine, with patches sent to it by hand): the lesson editor (list, a lesson's
  sheet, steps, a test place and its kit), "My maps" / "New map" / "This map", the review queue (tabs, deciding with
  a note, the report, merging) and "Map changes by players" in About, "My patches", "Things here" folding away, the
  2+1 preset and its refusal, the bus lines (list, a line's sheet, the new line's bar), the interchange (built at the
  A 49 over Altenbaunaer Straße).  Mended in `web/css/editor.css` ("2.5 look"): the bar's count was cut on an upright
  phone in 19 of 28 languages ("Änderun…", "World edi…") – two lines now; buttons and fields straight in a panel
  stood on each other (lesson, test place, bus lines), the lesson sheet's labels right under the row before; the same in "This map"; "Add"'s
  long words ran into the next tile (German); right to left: a stepper's "+5" read "5+", the "All lessons" arrow
  pointed the wrong way, a bus line's "take out" buttons stood in a ragged column.  Seen and left: "My maps" is only
  in the menu's simple list (not in the default stage menu or the tile rows); a lesson's sheet is some 2000 px of
  full-width switches; the track's "Move a point" was not reached in the browser (no tap found the track).

## 2.5.0, lane y: text shaping and right to left in the native page (branch `v25-y`)

The SDL desktop and Android apps (the page painted natively since 2.4) now write Arabic, Persian and Urdu with joined
letters, right to left, and Hindi and Bengali with their conjuncts and vowel signs – as the browser does:

* shaping: HarfBuzz 14.6.0 (MIT; fetched by CMake and built as one source, or the machine's on Linux), in
  `external/progressive-engine/src/platform/native/canvas_fonts.cpp` – used by the page and by every native canvas's `fillText`/`measureText`;
* bidi: SheenBidi 2.9.0 (Apache-2.0, `third_party/sheenbidi`), `external/progressive-engine/src/platform/native/bidi.*`; the page's lines are
  ordered by rule L2 (`pagelayout.cpp`: `bidiLevels`, `reorderLine`), each word painted in its own direction;
* fonts: Noto Sans Arabic, Devanagari, Bengali 400/700, subset (≈ 800 KB, OFL), preferred over the machine's;
* tests: `pageview_test` (the game's "Settings" in ar, fa, ur, hi, bn = HarfBuzz's glyphs; bidi order of runs and
  words; flex in rtl); CI "Shaping against Chromium" (`tools/ci/compare-shaping.py`); the desktop and Android runs
  take `menu-ar.png` and `menu-hi.png`.

Left: a canvas's `direction: inherit` is taken as ltr (a browser takes the canvas element's direction – matters only
for `textAlign` start/end on canvases inside `#ui` in ar/fa/ur); Chinese, Japanese and Korean still come from the
machine's fonts (none on Android's assets – the system's `/system/fonts` are used there).

## 2.5.0, lane sc: maps cut into pieces and put together – G3 (branch `v25-sc`)

`tools/dev/maptool` cuts a piece out of a map (`segment` – a box, a side of a line, a list of tiles), splits one along a
line (`split`), and puts maps or pieces together (`combine`), also where regions overlap (who keeps a tile: the first,
the newer build, the larger map, by hand, by a drawn line) – roads cut where they leave their map's tiles and stitched
again where two maps meet, everything numbered anew, the planner's network, tiles, far view, places, stops, lines and
timetables carried over (`src/patch/mapcut.*`; docs/MAPCUT.md).  In the game: the editor's "More" → "Maps: overlaps
and plans" – the world map, regions chosen by a tap, their tiles and overlaps drawn, the plan handed out as a file for
`maptool --plan` (`src/editor/mapplan.*`, `src/ui/editor/mapsui.*`; texts in 28 languages).  Tests: `mapcut_test`
(a made-up town over a tile and chunk edge: halves cut, combined, the autopilot and the traffic over the seam, the
page's plans carried out), `mapcut_realmap_test` (Kassel cut at x = 0 into two pieces and combined, CI's real map).
Left: lines over a seam are left out; tiles of map-assets' regions in shared parts are listed, not copied.

## 2.5.0, lane z: the editor's leftovers (branch `v25-z`)

What 2.4.0's lanes left "not built" in docs/EDITOR.md, built (each "as built (2.5.0, lane z)" there):

* "Things here" folds away while the sheet of a thing picked from it is open (`Shell::foldForSheet`) – `editor_things_test`;
* **2+1 roads**: a preset of the section strip cuts the road into stretches of about 1 km, the passing lane changing
  sides (`EF_PASSING`, double centre line, Zeichen 297.1 arrows); the traffic overtakes on it (`Traffic::passing`) –
  `editor_passing_test`, `game_passing_test` (real map);
* **bus lines**: `busline` operations applied by every game (`patch/busedit`), routed over the roads the game has;
  new line (and back), stops out and in, number, colour, headway (the timed buses run it), delete – the panel "Rails,
  stops and lines" – `editor_buslines_test`, `game_buslines_test` (real map);
* **an interchange from one tap**: a diamond where a motorway crosses a road (`planInterchange`, `Editor::makeInterchange`)
  – `editor_interchange_test`, `game_interchange_test` (real map);
* a tunnel's **lamps**, **sleepers** on tracks drawn anew, a deleted track's **ballast** painted over, a track's
  **point moved** – `editor_rail_tunnel_test`;
* the **far view of a new map** (`newMapFar`, far.bin of its files and of `fs_bake --new-map`) – `newmap_far_test`,
  `game_newmap_test`.

Left: the bake of `busline` (fs_bake leaves it in the rest), the lamps in a baked tunnel, other interchange shapes,
the Rechtsfahrgebot on a 2+1 road's passing lane in the rule monitor.

## 2.6.0, lane g: garages, things that open, bulk filling (branch `v26-g`)

- Requests 8 and 9: docs/EDITOR.md 5.8.2 "as built (2.6.0, lane g)".  A garage is a thing ("Add" → Garage; open or
  shut at the start is asked in its bar); in the game a tap, a click or "." opens and shuts any garage door,
  animated, the collisions following the door; a model can be said to open (a gate, a barrier, a door on a wall);
  "Random from a set" fills a garage or an outline with models of the library – one operation `fill`, expanded by
  the applier, the same things everywhere.
- Left: a wall-style garage of the map made into a real one; a garage as a member of the facade record; a Poly
  Haven search as a set without importing it first; ~~doors' states over the network~~ (built: a door moved is sent
  to the others as the session's world event `door`; who joins later is not told what was moved before); traffic
  that uses garages.

## 2.6.0, lane p: placing in 3D (branch `v26-p`)

Built (docs/EDITOR.md 5.8.1): an object's height above the ground, pitch, roll and size per axis – drawn, picked,
colliding and baked; the inspector's "Position" box (typed values and − / +, relative to the ground, the map, the
wall, the thing before; copy / paste); "Attach to" a wall, on top of a thing, a roof, back to the ground – things
fixed to a house follow it; the placing aid (a distance per axis, next free place, red footprints, line up / equal
gaps); several things by a typed offset, turned and sized round their middle, named groups; "Select several" under
every placed thing; a dragged model's ghost where it would land, and attaching by dropping it on a wall. The house's
own window behind a model fixed to its wall is hidden (lane b's blank). Left: snapping to walls' right angles / kerbs / lane edges and welding (EDITOR.md 4.8).

## 2.6.0, lane s: stubs, collision, finding things (branch `v26-s`)

The user's requests 1 and 12 of 2026-12-09 (each "as built (2.6.0, lane s)" in docs/EDITOR.md):

- **The audit** (EDITOR.md 5.11): every control of every panel and every thing the patch format can say, with who
  makes its effect live / at the next start / in the bake – `src/editor/audit_rows.inc`, `node tools/editor-audit.mjs`
  (`--check`, `--open`), `editor_audit_test`. The open rows name the lane that closes them; `FS_AUDIT_STRICT=1`
  fails for any that is left.
- **Parking** (EDITOR.md 5.8): a hand-tapped field gets its bays (the cause of "no cars, no lines"), says so when
  none fits, a road's parking strip has cars. `editor_parking_drawn_test`, `game_parking_drawn_test` (real map,
  pixels and PNGs).
- **Collision** (EDITOR.md 5.8): "Edit collision" in every thing's sheet, a shape's height and its foot above the
  ground honoured by the collider, a model's box drawn and of its height, several shapes per thing, a shape follows
  its thing when that is moved or turned.
  `editor_collision_edit_test`, `game_collision_height_test`.
- **Finding things** (EDITOR.md 5.2): first-use cards, the search of "More". `editor_shell26_test`.
- Not built: shapes as rings / segments / a model's outline, a shape following its thing into another tile or its
  scale, dragged corners and typed sizes; a 3D outline of the selection, per-change revert, the "world runs" toggle; a strip's painted bays.
## 2.6.0, lane t: Poly Haven and pictures everywhere (branch `v26-t`)

Requests 5 and 6 of 2026-12-09 (docs/EDITOR.md 5.4 "As built (2.6.0, lane t)", 4.10 "the limits … are the player's").

- **In:** a pasted `polyhaven.com/a/…` link (or an address of a `.glb` / `.gltf` / picture) imports and arms the
  asset; a picture on a road's carriageway / pavements / kerbs / verges, a junction, an area's ground and paving, the
  bare ground, a model's materials – drawn in place of the stock surface, at once, in a game played with the patch,
  and in a bake; normal / roughness / occlusion maps drawn (models and Poly Haven textures); the limits for imported
  files as presets and value by value, "no limit", "Reduce"; Poly Haven's categories, order, pages, resolution,
  favourites, "in this map", "import all shown"; an HDRI as the sky while editing; traffic and people go round a
  thing drawn with a model.
- **Added the same day (requests 16, 17):** "Quick look" – the camera held, tap one thing after another, a strip of
  choices at the screen's edge, one tap puts it on, "the same for the street / all houses like this / all like
  this"; the "Poly Haven look" – one switch (Settings → graphics, and Assets → Limits): the ground's materials,
  the terrain and the buildings' walls and roofs drawn with textures of Poly Haven named in
  `web/data/polyhaven-look.json`, fetched once (1k / 2k / 4k) and kept on the device, by the game's own shaders
  (season, wet, snow stay), stock per material until its texture is here; credits in About; a Paste button for
  links.
- **Not in:** trees, street furniture, vehicles and the far view in the look (stock); a road's picture following a
  changed centre line; a road's parking strip by itself; the HDRI as light; KTX; played animations; measured (not
  estimated) memory.

## 2.6.0, lane c: cameras, movies, replays, riding a line (branch `v26-c`)

Requests 4, 13, 14, 15 of 2026-12-09 (docs/EDITOR.md 4.2, 3.3, 5.8 "as built (2.6.0, lane c)").

- **Replays show what the wheels did** (13): a frame records each wheel's contact, slide, slip ratio, hub, grip, the
  water it stood in and whether the ground was hard, and the lean, the dirt, the road's wetness, the engine
  (`ReplayFx`, `game/replay.h`; a frame without it – a drive recorded before – plays as it did).  Playing lays the
  skid marks again (gone on a jump of the timeline), throws the splash and the wake, leans the motorcycle, shows the
  dirt of then, and sounds the engine, the squeal and the rough road while it plays.  The look is taken between the
  two frames (the wheels stepped ten times a second).  New in the drive and the replay alike
  (`render/wheelfx.*`): tyre smoke from a locked or spinning wheel on a dry hard road, dust on dry loose ground,
  spray on a wet road – not on the low presets.
- **Saved views and pictures** (4), **camera paths, scenes and movies** (14), **riding a line** (15): docs/EDITOR.md.
- Second pass (after the merge of v26 at 13:20): the corner map draws the course and stops of the line ridden; "Ride
  this line" in a line's sheet of the editor (an edited line ridden end to end, back into the editor after); a
  scene's action "Traffic light: next phase"; the drive-check camera "Drive along the road here" (EDITOR.md 4.2).
- Tests: `replay_format_test`, `editor_views_test`, `campath_test`, `scene_script_test` (native job);
  `game_replay_fx_test`, `movie_frames_test`, `game_lineride_test` (real map); `node tools/dev/webm-check.mjs`.
- `movie_frames_test` also renders the brief's movie: 10 s at 1920 × 1080, 24 pictures a second – a flight, then a
  ride on a bus (a tram where no bus has a timetable) – as 240 PNG files, the camera at the ridden vehicle.
- desktop.yml's check (`tools/ci/desktop-render-check.sh`) renders 20 pictures of the demo scene with the packaged app
  (`--scene=demo --out=DIR --scene-frames=20`).
- Not done: see the "Not built" / "Left for a later release" notes there.

## Regions (checked 24.11. with `tools/t.sh regions_check`, every region opened natively)

307 of 308 regions open and draw.  Köln's entry in 1.7.7's `regions.json` names the wrong part (62, its tiles are in
32) – corrected on the port's side by `web/parts/regions.json` (`node tools/build-region-parts.mjs`, run it again when
map-assets changes).  **Duisburg (`nrw-duisburg`): its tiles are in no part of map-assets at all** – its roads load,
the ground does not; only a new map build can mend it.  (The check tool itself crashes after ~150 regions in one
process – something of the App is not given back; run it in batches with `--from N --count 20`.)

## Notes for whoever continues

- Merge helper branches with `git merge` (never `pull --rebase` over a merge: it replays the branch).
- After merging render branches: `node tools/gen-game-glsl.mjs` and commit the regenerated `src/render/glsl_gen.cpp`.
- `FAHRSIM_LAYERS` in `.github/workflows/build.yml` names the folders of `src/` the browser build takes while the
  port is brought up: add a layer when it compiles as a whole, remove the option when all do.
- The browser test loop: `node tools/dev/serve.mjs` (leave it running) and `node tools/dev/shot.mjs "" out.png`;
  headless Chromium needs about a minute per picture on the tablet.
- Builds take turns on this machine (a lock in `tools/env.sh`); the compiler's results are shared by all
  worktrees (ccache, paths relative to the copy's root – `CMakeLists.txt`).
- New texts of 2.0 (not in 1.7.7's dictionaries) live in `i18n-extra/<code>.json`, all 28 languages.
- The native picture loop is much quicker: `tools/t.sh render_probe out.png`, later `tools/t.sh view out.png`.

## 2.6.0, lane b – buildings (as built)
- Requests 7, 10, 11 and the B1/B2 leftovers: docs/EDITOR.md 4.8 "As built (2.6.0, lane b)". Buildings of the map
  are kept as the tile has them (`keep`), details and materials go onto their own walls; pictures are drawn once;
  party walls are blank only where the neighbour stands; a row of houses.
- Left: the roof's line of a kept house in the wall view; a kept house whose corner is pulled keeps no measured roof;
  `patchtool to-observed` leaves a kept house's operations in the rest patch (the lists would replace the measured
  model by an extrusion; `observed-buildings.json` has one wall colour and material per building and no walls of a
  model by their corners yet) – a house made anew is exported as before, without its walls' own materials; ~~a garage
  door that opens is lane g's~~ (built: "2.6.0, lane g" below).

## 2.6.0, lane n – roads, stops, terrain: the audit's rows (as built)
- docs/EDITOR.md 5.11 "As built (2.6.0, lane n)": the lamps of a road made lit or dark, the trees of verges, medians,
  build-outs and tree bulbs (the tiles' lists follow the roads' records – `editor/tools/streetthings`), a median's
  hedge and a build-out's shrub and beacon drawn and collided with (`RoadRegen`), a parking strip's painted bays,
  share of cars and tree bulbs as controls, a stop's tactile paving and lamp, the far view following terrain edits,
  houses keeping their ground, a bus line drawn along its roads; in the rules: buses and `noBus`, taxis on a bus lane,
  cyclists on cycle lanes and tracks, no stopping on zigzags.
- Of the 3.0.0 list, built: a bus line's and a tram line's timetable per day type (the lines' sheets: "Days");
  a stop of a bus line made with it where no bus stop is; a roundabout taken away (`Editor::removeRoundabout`, the
  junction sheet's "Take the roundabout away") and its central island (grass, made and taken away with the ring);
  a bus lane at times only (Mon–Fri 7–9, 16–19 h / Mon–Sat 6–20 h: `BL_PEAK`, `BL_DAY`, the panel 1042-33; the
  traffic and the rule monitor by the game's clock); a mountain shown in the ground before it is made; a tunnel's
  lamps baked (as structures); what follows a road's record baked (`bake_leftovers_realmap_test`); 2.6.0's
  operations checked against the bake (docs/BAKE.md). Tests: `editor_roundabout26_test`, `game_lanes_test` (real
  map: the posts with 215 and the island's grass in the tiles, the ring taken away), `editor_lines26_test`,
  `editor_rail_tunnel_test`, `buslane_times26_test`, `editor_terrain_test`, `game_terrain_test`.
- Already built before 2.6.0 (the brief named them): a map's own track changed or deleted, a track on its own bridge
  (2.4.0 / 2.5.0, docs/EDITOR.md 5.8).
- Left: `unweld` (named by the format, reported as not applied); buildings following changed ground (needs tile
  format v3's building ids); the traffic has no lorries, so `noHgv` binds the player's only; the navigation's routes
  keep out of a bus lane with times at all times.
- **Not built of lane n's list, and why** (each needs more than could be compiled and proven through CI alone in the
  lane's hours – no local builds on this machine): tile format v3 (G6 – the plan is docs/EDITOR.md 7.3 "G6 – tile
  format v3": a format change proven on baked tiles only would be half a format, and the map build that makes the
  other half cannot run here); splitter islands and two lanes on a ring; R1's islands and frontage; the lane-end
  taper drawn; bus lanes on a stretch only (use "Applies to: a stretch") and on the left; interchange shapes (half /
  full cloverleaf, trumpet); a light per lane and for cyclists, leading / trailing arrows; a bridge's deck dragged in
  3D; the minor ways of the ground (`paths.ts`) changed, steps, a pavement crossing a road; roads' baked meshes
  conformed on a ramp; the bake of `busline` (needs the planner's whole net routed in the bake); a region's entry in
  map-assets' index (the original's base parts by byte range – a pipeline change); terrain conformed to a widened
  road (the bake writes the heights as the applier leaves them).

## 2.6.0, lane x – the rest of the 3.0.0 list in lane C's files, the shell's and the collision's leftovers (branch `v26-x`)
Each "as built (2.6.0, lane x)" in docs/EDITOR.md; compiled and tested in CI only (no local builds on the machine).
- **Shell (F3's leftovers):** one change of "Changes" taken back by itself (`Editor::revertStep`; what builds on it
  goes with it, Redo brings it back); "The world runs" in More (`Game::stepEditWorld`); the selected thing's box in
  three dimensions (`ui/editor/selbox.h`). Tests `editor_changes26_test`, `editor_selbox26_test`.
- **Collision (lane s's leftovers):** typed sizes, a box's corners and a post's rim pulled. `editor_collision_shape26_test`.
- **Audit rows closed:** an area's traffic / people as a density inside it (`Traffic::density`, `Crowd::density`,
  `patch::areaDensity`; `editor_density26_test`, `game_area_test`); "may map data be derived" is read (a patch traced
  from such a source is not sent); the content kind "event" was a name in the bake only – taken out.
- **Validation:** checks of 2.6.0's things with one-tap fixes – `anchorGone`, `stacked`, `thingsOverlap`,
  `modelMissing`, `pictureMissing`, `orphanOp`. `editor_validate26_test`.
- **Notes:** a kind (the pin's colour), about a thing, to myself only (left out of what is sent). `editor_notes26_test`.
- **Server:** this game's report stored beside a patch of the queue, "Only near me". `net_patches_test`.
- **World rules:** `gen.signH`, the height of the map's sign posts. `editor_rules26_test`.
- **Real map:** `game_editor_leftovers26_test` (the world runs; a pulled corner in the game's own collider; a change
  taken back; the 3D box).
- **CI:** "Real server (patches)" failed silently now and then – the admin panel drew itself over the queue when its
  lists arrived late (fixed: `AdminPanel::away`); the test prints line by line and says where it stops.
- **Second pass (each "as built (2.6.0, lane x)" in docs/EDITOR.md):**
  - *Validation:* junction corners that cross, buildings in roads, the lights' programme (crossing ways green at once,
    a group never green), a door that cannot open (`op` of lane p's record, the doors of lane g's garages), routes' and lessons' places, an area's
    missing picture – each with its one-tap fix. `editor_checks26_test`, `editor_validate26_test`.
  - *Dimension lines:* the selected thing's distances to the kerb, the wall and the nearest thing, drawn and typed;
    the tape kept as a line that stays. `editor_dims26_test`.
  - *Aerial:* the world's outlines over the picture, WMTS capabilities, a WMS in Web Mercator or latitude/longitude,
    six neighbouring countries' open services, the picture file kept between visits. `editor_aerial26_test`.
  - *Game data:* a station's offset and what it sells, a route's description / exam kind / other languages, a
    lesson's pass conditions from the rule monitor's fault kinds. `editor_gamedata26_test`.
  - *World rules:* lane widths, traffic by class. `editor_rules26b_test`. *New map:* any size and shape, anywhere;
    another player's map merged. `editor_newmap26_test`.
  - *Server:* the queue's earlier revisions – a PROTOCOL wish in docs/EDITOR.md (nothing changed on the server).
- **Left (not built, and why):** the aerial picture draped onto the terrain (the renderer's tile materials – native
  code of lane t's files); windows after a resize (lane b's facade record); routes drawn by a stroke, a lesson's own
  route, CE tasks on a test place, cones that can be hit, moving a price sign; the rule monitor's disabled bay and
  Rechtsfahrgebot on a 2+1 (rules of the drive that need the parked state / the traffic in the next lane); world
  rules for kerb radius and wood edges (see EDITOR.md); maps' cut / combine: lines over a seam and shared parts copied
  (the offline `maptool`, not started).

## 2.6.x, roads (part H, branch `p-roads`)
Compiled and tested in CI only (no local builds on the machine); each "as built (2.6.x, roads)" in docs/EDITOR.md, the
bake in docs/BAKE.md "The city buses' lines".
- **Roundabouts:** a ring of two lanes, splitter islands on the roads coming in (forks, one-way halves, grass with 222),
  taken away with the ring – `editor_roads26x_test` (both lanes driven, the patch at load, undo / redo, the sheet).
- **Bus lines baked:** `BakeWorld::readBuses` routes the lines as the game does; the part holds `buslines.json.gz`
  and the headways' buses in `timetable.json.gz`; the proof compares them – `bake_roads26x_realmap_test` (real map).
- **World rules:** `gen.kerbR` (junction corners and the roads' cuts, `cutsWithRadii` on the chunk's records) and
  `gen.woodEdge` (the trees at a forest's edge thinned or made denser, from the tile's cover raster); both baked
  inside an area – `editor_rules26x_test`, `bake_roads26x_realmap_test`.
- **Interchanges:** a half cloverleaf and a cloverleaf beside the diamond (loops, no line crossing another) –
  `editor_interchange_shapes_test`.
- **Not built, and why** (docs/EDITOR.md): a light per lane and for cyclists (every reader of a light – lane graph,
  traffic, autopilot, rule monitor, heads, cyclists – changes at once; not provable through CI alone in the lane's
  hours); a bridge's deck dragged in 3D (the shell passes places on the ground only – its file is the editor lane's);
  a trumpet interchange (a road ending at the motorway, which the plan does not look for).
## 2.6.x, lane editor – part I of the 2.6.x plan (branch `p-editor`)
What 2.6.0 left "not built" in the editor's lanes x, g and b; each "as built (2.6.x, editor)" in docs/EDITOR.md.
Compiled and tested in CI only (no local builds on the machine).
- **Aerial picture on the ground:** the mode "On the ground" lays the picture as a grid on the terrain
  (`render/aerialdrape.*` – a mesh of its own in the scene; the tiles' materials are not touched), from any view.
- **Routes drawn as a stroke** (one finger along the roads, laid on them by `matchStroke`); **a lesson's own route**
  (`way` in the lesson's record, driven first as `lesson:<id>`).
- **Cones that can be hit:** a cone met by the car falls over (fault `drillCone`), drawn lying.
- **Rule monitor:** parked in a disabled bay (`disabledBay`, the patches' parking areas); keep right on a 2+1 road
  (`keepRight` in the passing lane with nobody to pass).
- **The price sign moved** (`price.sign`, `svc::signAt`); **windows after a resize** (the inspector's misfits: fitted
  onto the walls or taken away); **a Poly Haven category as the fill set**; **a painted garage of the map made real**;
  **who joins a session later is told the doors' state** (world event `doors` from the host).
- **Not built, and why:** traffic driving into garages – the traffic's cars live on the lane graph only (no driveway
  lane to a door, no parked state); see docs/EDITOR.md 5.8.2.
- Tests: `editor_lane26x_test`, `editor_buildings_test`, `editor_scatter_test`, `openable_test` (native job);
  `game_editor26x_test`, `game_garage_realmap_test` (real map).
- Shared files touched (marked blocks `2.6.x lane editor`): `src/game/game_editor.cpp`, `src/game/game_online.cpp`,
  `src/net/online.{h,cpp}`, `src/sim/rules.{h,cpp}`, `src/render/services.cpp`, `src/render/yard.cpp`, `src/game/ce.h`,
  `src/game/drillplay.*`, `src/game/routeextra.h`, `src/game/lessonextra.h`, `src/game/testplace.cpp`,
  `src/patch/content.*`, `src/world/fixedprices.h`, `src/world/services.cpp`, `src/editor/editor.cpp` (the price's
  retile), `external/progressive-engine/src/i18n/violations.cpp`; new `src/render/aerialdrape.*`.
