# Transit scenery: the stops and the tram's way

What is missing for trams to *look* like trams: everything that stands beside the rails and beside
the road.  `sim/tramdrive`, `sim/rail`, `sim/timetable`, `ui/transitmap`, the tram bodies
(`render/trams.cpp`) and the layout of a stop's furniture (`render/stopspot.cpp`) are ported; the
scenery itself is not.  Two files of the original 1.7.7 are missing:

| File | Lines | What it holds |
| --- | --- | --- |
| `src/render/stopmodels.ts` | 1852 | every model: the Zeichen 224 stop sign with its name, shelter, bench, bin, platforms, the Sh 7 board, both signal heads, the pantograph signs, the overhead line with its masts, the departure boards, and `mergeStatic` |
| `src/render/transit.ts` | 816 | `TransitScene`: which stops exist near the camera, where each piece of furniture goes, the displays and their rows, the wire and signals along the track, the people waiting and boarding |

Nothing of 2.1.1 comes from this document; 2.2.0 brings all of it (branch `stops/furniture`):
every model of `stopmodels.ts` and `TransitScene`, wired into the game.  See "As built" at the end.

## What is already there

- `src/render/stopspot.{h,cpp}` — `StopSpot`, `clearOf`, `stopSpot`, `inTheWay`: the layout, no meshes.
- Constants that already match: `SEAT_HEIGHT` 0.45 (`render/people.h:70`), `CONTACT_WIRE_HEIGHT` 5.6
  (`render/trams.cpp:47`), the whole `STOP_FLAG` set (`world/types.h:180`).
- `PeopleRenderer` sits already (`PersonPose::sit`) and only waits for seats to be given.
- `sim/stopboards.{h,cpp}` — `servedAt`, `boardRows`, `clockText`, `displayAt`: the content of the
  displays; only their drawing is missing.
- Engine: `mergeGeometries`, `shapeGeometry`, `extrudeGeometry`, `latheGeometry`, `tubeGeometry`
  (`engine/geometries.h`), vertex-colour materials, `canvasTexture` + the full 2D canvas
  (`platform/canvas.h`), shader patches with uniforms (`Material::patch`).
- The hook points in the game are marked already: `game_transit.cpp:49` "later: transit.setTimetable"
  and `:61` "later: transit.setStops"; render modules are updated in `game_frame.cpp:500-560`.

## Behaviour that has to be reproduced

Distances and cadence from `transit.ts` (a test may well check them, so they are not free to choose):

- **1** stop or track piece built per frame (`budget = 1`); stops within **320 m**, track pieces
  within **420 m** of their bounding box; a stop only once the ground under it is known.
- Big departure display awake within **130 m**, the small one within **80 m**; every display
  refreshed every **20 s** of game time, or when the minute changes, or when the clock jumps back.
- Furniture placed about the pole (along, back, in m): sign `(0, 0)`, shelter `(2.6, 1.6)` of width
  3.6, bench `(−1.8, 1.4)`, bin `(0.9, 0.5)`, display `(−0.9, 0.6)`, the five waiting spots
  `(k·1.1, 1.2 + (k&1)·0.5)` for k = −2…2.  The clearance search steps `sh` 0…8 by 0.5 and probes
  `{−2.6, −0.9, 0, 2.6, 4.6}` × `{0.4, 1.6, 2.8}` with `inTheWay`.
- Along the track: masts from `12 + (i%7)·3` m then every **35 m**, 2.6 m to the left of travel,
  skipped where the ground is road (there span wires go); wire `CONTACT_WIRE_HEIGHT` above the rail,
  messenger 0.6 m above it with a dropper every 4.5 m; switch signals at the ends where two ways
  branch, 8 m before the end and 1.75 m to the right; tram signals inside lit junction nodes.
- People: join within 35 m, at most 12 waiting at a place, arrivals every 15–55 s while fewer than 8
  wait, alighting with a chance of 0.35 per door visit, boarding from within 60 m of an open door.

## Order of work

Cheapest first, so that each slice is testable without the next one:

1. ✔ **`stopmodels`: core and the plain models** — `Kit`, `coloured`, `plate`, `face`, the
   shared-geometry cache, `benchSeats`/`shelterSeats`, `bench`, `bin`, `stopBoard` (Sh 7),
   `pantographSign` (St 5/6).  No canvas, no shader, no `mergeStatic`.  (`src/render/stopmodels.*`,
   `tests/stopmodels_test.cpp` — sizes and seat points; `tools/dev/stopmodels_shot.cpp` draws each
   model off screen, `tools/t.sh stopmodels_shot shot.png bench` for one close up and
   `tools/t.sh stopmodels_shot page.html page` for every view in one page of pictures.)
2. ✔ **`stopmodels`: the stop sign** — the 1024² page, the ref-counted name slots (copy the pattern of
   `render/signs.cpp`), `stopSign`.  Needs an overload of `Ctx2D::roundRect` with four radii, since
   the TS uses per-corner radii for the bus and tram pictograms.
3. ✔ **`stopmodels`: `mergeStatic` / `releaseModel`** — everything above must first agree on how
   "shared" and "release" are marked, because `Object3D::userData` is `std::map<std::string, double>`
   (`engine.h:599`) and cannot hold a flag or a callback.  Plan: a geometry cache that owns shared
   geometries (never disposed), and per-object an ownership list for the rest.
4. ✔ **`stopmodels`: the shelter** — adds the Phong glass (`forceSinglePass` has no counterpart: either
   two back-to-back panes or two passes by `renderOrder`) and the poster page.
5. ✔ **`stopmodels`: the overhead line** — `catenaryMast`, `contactWire`.
6. ✔ **`stopmodels`: both signal heads** — the glow page, a shader patch with the viewport-height
   uniform (`Renderer` has no getter for the current viewport; take the drawing-buffer height once
   per frame), `TramSignal`, `SwitchSignal`.
7. ✔ **`stopmodels`: the platform** — own GLSL for kerb, tactile strip and slabs, custom attributes
   `aPf`/`aSide`.
8. ✔ **`stopmodels`: the departure board** — a canvas per awake board, falling back to a shared dark
   screen material when it sleeps.
9. ✔ **`transit.cpp`: `TransitScene`** — stops and track by distance with the budget of one, the
   furniture placed at the offsets above, the displays fed from `sim/stopboards`, the wire, masts and
   signals, and the waiting people (join, arrive, board, alight).  Wired at the two "later:" marks in
   `game_transit.cpp` and updated next to `railActors->update` in `game_frame.cpp`.

## Two things to decide rather than translate

- **Ownership.** The original hangs `userData.shared`, `userData.dynamic` and `userData.release` on
  objects and geometries.  The port needs a side table (or two fields on `Object3D`), and every
  slice above must use it the same way — so it is decided at step 3 at the latest, but the geometry
  cache of step 1 is already part of the answer.
- **Text.** Names on the stop sign, the timetable case, the network map in the shelter and the two
  displays all draw into canvases.  `Ctx2D` covers everything except per-corner `roundRect`; the
  font list of the original (`FONT`) is German signage, and the port has its own precedents in
  `render/fleet.cpp` and `render/signart.cpp` to follow instead.

## Tests

There is no upstream test for either file (only `tests/world/stopspot.test.ts`), so each slice gets a
new test in `ds2/tests/`: the geometry of the models (bounding boxes against the dimensions they are
drawn at), the seat points, and — once `TransitScene` exists — furniture that stands nowhere on a
carriageway and masts that stand nowhere on a road, which is what `tests/stopspot_test.cpp` does for
the layout today.

## As built (2.2.0)

- **Order.** Slices 2, 3 and 9 came first (so that a stop shows its sign, bench, bin and Sh 7 board in
  the game early), then 5, 4, 6, 7, 8 – each one adding its part to `TransitScene` as its model came.
- **Ownership (decided).** Geometries, materials and textures are `shared_ptr`s: what an object holds
  goes when the last holder goes, so `userData.shared` and `userData.own` of the original have no
  counterpart – nothing is disposed by hand, and the geometry cache (`sharedGeometry`) keeps the shared
  ones.  Two marks remain, both in `userData` (a `double`): `"dynamic"` (signals, departure boards:
  `mergeStatic` keeps them as they are) and `"release"` – the object has a release function, kept in a
  table of `stopmodels.cpp` by the object's id; `releaseModel` runs and removes it, `mergeStatic` moves
  the releases of what it folds onto its result.  Used by the stop sign (the place of its name on a page)
  and the departure board (its canvas).
- **Text.** The original's `FONT` list is kept as it is (as `render/signart.cpp` does); the native host
  draws it with its own fonts.  `Ctx2D::roundRect` got the per-corner overload (`RoundRect4`, in the
  web and the native canvas).
- **Glass.** The engine had no `vertexAlphas` (a colour attribute of four: `USE_COLOR_ALPHA`); it has now
  (renderer + shaders, three.js's rule).  `forceSinglePass` needs nothing: the renderer draws a
  double-sided material in one pass anyway.
- **Shaders.** Captured, not retyped: `tools/glsl/stops.mjs` → `platform` and `signalGlow` in
  `render/glsl_gen.cpp`.  The glow's `uFsViewH` is set in `onBeforeRender` from the new
  `Renderer::getCurrentViewport` (three.js's name).
- **Game.** `Game::transit` (game.h), made in `Game::init` with the crowd's `toStop` / `standing` and its
  own `onAlight` (game.cpp), `departuresFor` (game.cpp), `setTimetable` / `setStops` / `lines`
  (game_transit.cpp), `setRail` and `update` with the player's bus (game_frame.cpp) – all in blocks
  marked `[stops lane]`.  Not wired: `boardNear` (the start on foot at a board, game.ts:5513 – that
  feature is not in the port yet).
- **Tests.** `tests/stopmodels_test.cpp` (every model's size, the name pages, merging and releasing,
  the signals' aspects, the boards' sleep); `tests/game_stops_test.cpp` (real map: the tram drives
  along its line and the stops, wires and signals are built and dropped around it, nothing on a
  carriageway, people waiting).  Pictures: `tools/t.sh stopmodels_shot page.html page`.

### Issue #3 of the 2.1.3 playtest (items 6 and 10)

- **Item 6** ("no stops, shelters or departure boards"): 2.1.3 had none of this document's scenery; 2.2.0 has it in
  every map that has `stops.json.gz` – the site's map (read through the pointer drivesim.org/map/ → GitHub Pages) and
  the regions of map-assets (each region folder carries its own `stops`, `rails`, `lines`, `timetable`).  Bus stops get
  the Zeichen 224 sign, and shelter, bench, bin, departure board where the map's pole says so; the departure displays
  of stops the timetables serve come on top – the regions' timetables are mostly empty, so there only the boards the
  map has stand (as in 1.7.7).  `Game::debugInfo().transit` lists what is built round the camera (for the browser
  checks of `tools/dev/shot.mjs`).
- **Item 10** ("a tram stopped between stops and did not drive any more"): the data are whole (every stop of
  `lines.json` lies on its piece of `rails.json`, every pattern of the timetable finds its stops); what stopped the tram
  was another one coming the other way on a single track (10 km of the Kassel lines are run both ways on one track):
  since 2.1.2 the trams do not run through each other, so they stood nose to nose for good (1.7.7 the same, its trams
  saw each other as circles).  `sim/rail` now holds a stretch of single track for one direction at a time
  (`RailTraffic::singleAhead` / `singleTaken`, `RailVehicle::singlesAhead`): one coming the other way waits before the
  switch where it begins and asks for no crossing from there on.  Where two meet anyway (the timetable puts a trip
  where its clock has it), the one that has stood 30 s nose to nose changes ends and goes back the way it came, or –
  when it cannot and the player is not near – is taken out and its trip put in again by the timetable.
  Tests: `railcollide_test` (single track, nose to nose), `railsoak_realmap_test` (the timetable's trams round many
  stops of the real map).  Also as in 1.7.7: the buses' stops along each lane are looked up anew when the road network
  changes (`laneStops.clear()`, game.ts:6480).
- **2.3.0: trams that stood and turned between stops since 2.2.2** (`railsoak_realmap_test`: 190 s at
  Wilhelmsstraße/Stadtmuseum, trams off their line for 193 s; `game_watchtram_test`: the tram watched hardly ran).
  2.2.2 made a tram of the timetable keep to its line (`RailTraffic::wayTo` over the line's pieces only, and at the
  end of a piece with no way on along its line it stops – then turns back as at the end of a line).  Three things
  made that stop and turn mid-line:
  1. A stop at the very start of a piece (Mark 0, e.g. piece 1584 of line 4) is stood at from the end of the piece
     before; on arrival only the piece it stood on was searched for the stop, so the trip never counted it: its next
     stop stayed the one behind it, its way there stayed the old one, and past that way's end it turned.  Now the
     stop it braked for (`step`: `stopPath`/`stopMark`) is the one it reports to the timetable.
  2. The lines' lists of pieces (`lines.json`, the map's line builder) have gaps: two pieces after each other that no
     switch joins, or a piece listed the wrong way round (line 7 at piece 1450 → 1176; the
     loops at Königsplatz listed three times).  The way along the line found nothing there.  `wayTo` with a line now
     bridges such a gap over other track – each metre off the line counted 50 times, about 300 m at most – so it
     never takes a short cut past part of its line, yet gets over the gap.
  3. A tram off its line (it changed ends to let another by on a single track) found no way along its line and was
     given the line's first piece: it stopped at the next piece end and turned again.  Its way is now worked out
     anew whenever it is off the way it had (`steer`), along the line first, else – off the line only – the
     shortest way to its stop, as before 2.2.2, which brings it back onto the line; back on it, it is worked out
     along the line again.
  Wilhelmsstraße alone (`RAILSOAK_AT=Wilhelms tools/t.sh railsoak_realmap_test`, `RAILSOAK_TRACE=<id>` / `-2`
  for one tram's steps / where trams leave their line): longest stand 169 s → 45 s, off the line at most 304 s →
  103 s, 25 % → 6 % of the looks off the line.
- **2.3.0: a tram stood a minute behind a car on its track** (`game_watchtram_test`, line 7 at piece 38: the side view
  saw it stand).  The car stood in the 4.3 m gap of a dual carriageway (lane 5996) with the tram tracks in it, waiting
  at the far line (right before left) with its body on the rails; the tram waited for the car until the traffic took
  the car out as stuck (45 s).  The level crossings' "no room behind the tracks" (§ 19 Abs. 3 StVO) looked only for
  standing cars beyond the tracks, not for the car's own wait at the line just behind them.  Now
  (`Traffic::drive`, `LevelCrossings::tracksOn`, `Traffic::wayOnFree`): tracks on the car's lane or on the lane after
  its next junction, with less than a car length and a metre between them and that lane's line – the car goes onto
  them only when it may go on at that line too, else it waits before them (or before its own junction).  And a car a
  tram stands before all the same (`RailTraffic::waitsFor` → `Traffic::railWaits` → `TrafficCar::clearTracks`) takes
  the first safe gap at its junction without waiting out its patience.  `RailVehicle::blockedKind` / `blockedId` /
  `blockedX` … say what a rail vehicle stands for (the test logs it, with the car's junction or the person's doings –
  `Crowd::describe`).  Test: `levelcrossing_test` (tracksInTheGap).  Seen once and not explained yet: the tram stood
  four minutes for a person 1.2 m from the middle of its track on piece 52 (before Oberzwehren Mitte), CI run
  47899498892 – found with the log (run 47936689167): somebody chatting (`PAUSE::CHAT`) on the kerb side of a
  pavement the tracks run over (edge 247567).  Now a person a tram stands before (`RailTraffic::waitsFor(…, 3)` →
  `Crowd::railWaits`) ends any pause, chat partner too, and walks on over to the houses' side of the pavement
  (`pedestrians_test`: offTheTracks).
  (2.6, p-tram) Again on main (build run 48460661500): the tram stood 216 s for person 332 waiting at the kerb
  (`MODE::KERB`, a gap: no crossing) at the corner of edge 115332, where the track leaves the road – within the tram's
  clearance, and the tram's nose on their way over, so `Crowd::clearToGo` waited for it (a vehicle standing on the
  line): each waited for the other.  And on p-maps (run 48433419258) 85 s before Oberzwehren Mitte for a queue of
  people standing on the pavement the tracks run over – the tram names only the first it sees.  Now the tram tells
  where its track is (`RailVehicle::blockedTx` …), `RailTraffic::waitsFor` hands on everybody within its clearance
  there, and whoever waits at a kerb (or stands on the way to one) steps off the track across its way, 2.5 m from
  its middle, not onto the carriageway, and waits there (`Crowd::offTrack`); whoever stands on their way along a
  pavement walks on at the houses' side.  Tests: `pedestrians_test` (kerbOnTheTrack), `game_tramkerb_test` (the
  place of the run on the real map: `Crowd::waitToCross` and a tram put 30 m before it).
  Why the first rule did not fire at lane 5996 (found with the test's log, v23-tram3): the lane begins at station
  7.5, the tracks' danger area at 6.5 – and their stop point, 5 m before them, lay behind the line of the narrow
  junction before the gap.  A car that had stopped at that line (right before left there) counted as past the stop
  point already and was let in.  Now the car's own line is where it waits when the tracks' stop point lies behind it
  (`Traffic::drive`, `keepClear`); `levelcrossing_test` (tracksInTheGap with the tracks at the start of the gap and
  the car standing at its line) fails without that.
  (2.4, v24-tram4) Seen again on v24 (CI run 48107307053; the same commit passed in another run – the test is not
  deterministic): cars stood 40–45 s in the gap, at the far line, on the rails.  The gap (edge 6008, Heinrich-Plett-
  Straße, between junctions 7435 and 7436 of one controller, 154) has no light of its own – but the people's crossing
  at its far end, station 13.9 in the mouth of 7436, has one (group 0).  `wayOnFree` looked at the junction's light
  for the approach (none) and at the paths through it, not at that crossing: a car could take the gap while it was
  red (from 247570, group 1 – green while group 0 is red) and stop at it with its tail on the tracks.  Now
  `wayOnFree` counts a crossing's light ahead on that road that is not green as "the way on is not free".  Test:
  `levelcrossing_test` (tracksInTheGap with a red crossing's light at the far end of the gap) fails without it.
  `TrafficCar::held` says what a car's stop point was in its last step ("light", "box", "crossing light", "tracks" …);
  `game_watchtram_test` logs it, and the cars round the one the tram stands for.
  (2.6, p-tram) Again (CI run 48473111598): the tram stood 65 s on lanes 5996/5997 – car 906 had taken the gap
  behind car 842, still at the gap's far line, and stood behind it with its tail on the rails (then at the crossing's
  red; a car from the other side, 980, waited at the box it blocked).  `wayOnFree` asked whether the car could go on
  at the far junction, not whether there was room for it past the tracks.  Now `keepClear` (`Traffic::drive`) also
  wants room beyond them: nobody slower than 3 m/s on the gap within the tracks' end and a car length and a metre, nor
  with the tail still in it on a way out of it (along every way on, as far as it would stand: lane 5997's tracks reach
  past its end) – else it waits before the tracks.  And where a road hardly longer than a car lies between its line and
  the gap (before lane 5996), it checks the gaps after that road already at its own line: once on that road its front
  was past the line where it could still wait (CI run 48478777033).  Test: `levelcrossing_test` (tracksInTheGap with a
  car standing at the far end of the gap) fails without it.

### Issue #6 of the 2.2.2 playtest (items 1, 9 and 11)

- **Item 1** ("the departure boards don't show the real situation"): 1.7.7's boards read the timetable alone
  (game.ts:790, transit.ts:485) – the same fault, fixed here.  A board now shows the trips the trams and buses of the
  game really run where they are: `game/timedtransit` keeps how late each vehicle came to its last stop
  (`TripEntry::late`, set in `wait` / `dwell`) and `liveTrips` reports every trip under way (the first stop it has not
  left, standing or not, how late – at least as late as its time at the next stop has passed);
  `sim/stopboards liveBoardRows` puts those trips at their real time (late ones too, after the timetable has forgotten
  them) and the timetable's other trips where it has them; `TransitScene::liveTrips` (set in game.cpp) feeds the
  displays.  A late row shows "+N" (minutes) between its destination and its minutes.  Stops without vehicles of the
  game keep the timetable.  Not done: lines without a timetable (their trams run, but no board names them – as before),
  and the stop popup of the big map still reads the timetable.  Test: `tests/livedepartures_test.cpp`.
- **Item 9** (a list of all lines): `ui/transitmap lineList` – every line of lines.json.gz and buslines.json.gz (with
  or without a timetable), trams first, by number, both directions between the same ends as one entry.  The button
  "Lines" at the foot of the big map opens the list where the planning panel is (one of the two at a time): kinds to
  choose (where there are both), rows of 44 px with the line's badge in its colour and its ends; a tap shows its way and
  its stops (white dots ringed in its colour – also for a line shown from a vehicle or the search), fits the map to it,
  notes its number and ends.  Test: `tests/transitlines_test.cpp`.
- **Item 11** (roadworks lights, in `render/roadworks` – not this document's scenery, noted here with the rest):
  `sim/roadevents worksChange` – how long a temporary light stays as it is and what comes then; a display under each
  head counts the seconds of red or green (a canvas only within 90 m), and the timers over the traffic lights
  (`ui/signaltimers`, the setting "signalTimers") show the temporary lights' too (a tap does not switch them).
  Test: `tests/roadevents_test.cpp` (the countdown ends exactly when the light changes).
