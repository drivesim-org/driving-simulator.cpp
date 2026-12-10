# Real cars of the late 1990s (issue #9)

The traffic and the player's car of class B can be one of the real cars of issue #9's Tier 1 – replicas in the
game's own procedural geometry, built from the real cars' public data.  2.6.x lane **cars**: part F (cars-1, VW and
Audi), part G (cars-2, BMW, Mercedes, Opel).  The **VW Passat B5** (the default car of issue #9) is not among them:
the user models it.

## 1. As built (2.6.x, lane cars, part F)

| Id | Name in the game | Built | Body | L × W × H, wheelbase (mm) | Mass with driver | Engines (PS), comes with | Traffic share |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `golf4` | VW Golf IV | 1997–2003 | hatchback, 5 doors | 4149 × 1735 × 1444, 2511 | 1280 kg | 75, **100**, 115, 150 | 3 |
| `golf4v` | VW Golf IV Variant | 1999–2006 | estate | 4397 × 1735 × 1485, 2511 | 1345 kg | 75, **100**, 115, 150 | 1.5 |
| `bora` | VW Bora | 1998–2005 | saloon | 4376 × 1735 × 1446, 2513 | 1305 kg | **100**, 115, 150, 170 | 1 |
| `polo3` | VW Polo III | 1994–2001 | hatchback, 5 doors | 3715 × 1655 × 1420, 2407 | 1035 kg | 50, **60**, 75, 100 | 2 |
| `lupo` | VW Lupo | 1998–2005 | hatchback, 3 doors | 3527 × 1639 × 1457, 2323 | 960 kg | **50**, 60, 75, 100 | 1 |
| `t4` | VW T4 | 1996–2003 | van (long nose of the 1996 facelift), short wheelbase | 4789 × 1840 × 1940, 2920 | 1975 kg | 68, 88, **102** (2.5 TDI), 150 | 1 |
| `sharan` | VW Sharan | 1995–2000 | people carrier, original shape | 4620 × 1810 × 1732, 2835 | 1695 kg | 90, 110, **115**, 150, 174 | 1 |
| `a3` | Audi A3 | 1996–2000 | hatchback | 4152 × 1735 × 1423, 2513 | 1235 kg | **101**, 125, 150, 180 | 1.5 |
| `a4` | Audi A4 | 1994–2000 | saloon (B5) | 4479 × 1733 × 1415, 2617 | 1360 kg | 101, **125**, 150, 193 | 2 |
| `a4avant` | Audi A4 Avant | 1996–2001 | estate (B5) | 4488 × 1733 × 1430, 2617 | 1415 kg | 101, **125**, 150, 193 | 1.5 |

The generic bodies of the traffic (compact, estate, saloon) keep a share of 10: about 40 % of the traffic.

**Where it is** – `src/sim/vehicle/carmodels.{h,cpp}`: the measures and the physics (mass, torque curve through
the data sheet's power and torque, five-speed gearing, final drive, turning circle → wheel angle, drag area,
centre of mass; springs, dampers, anti-roll bars, brakes and inertias scaled from the compact so the ride
frequencies stay those of the compact).  `src/render/carshapes.{h,cpp}`: each car's `BodyShape` – where its
windscreen and roof begin and end, belt line, bonnet and boot heights, how upright its flanks are, the width of its
roof, its lamps and grille on the flat nose and tail faces, the lettering strips below them.
`src/render/carBody.h` `BodyShape`: a body without a shape is built exactly as before (the compact, the traffic's
estate and saloon – `tests/render_car_test.cpp` checks them number by number against the original's fixtures).

**Parts** (docs/VEHICLE-PARTS.md): the real cars are built of the same parts as every car – the same meshes, the
same shared materials, lamps of the same five materials –, so they merge by material exactly like the compact:
**19 meshes per car near, 28 before merging** (traffic, lettering on, no plates; `tests/carmodels_test.cpp` prints
the count per car and checks it against the compact's), and with the perf lane's vehicle LOD the same far level.
No badges, no logos: the only lettering is the game's own (DriveSim.org), as on every car.

**Where they are**
- the traffic: `sim/traffic.h` `CAR_MODEL_STYLE + index` (32 …): chosen by the car's number (`trafficModelFor`), so
  the traffic's random numbers are the same as before; drawn by `render/actors.cpp` with the car's body (the pool of
  cars kept by body);
- the player: class B in the menu (all three menus: stage, carousel, rows) – "Model": the driving-school car
  (default) or one of these, each with its own engines (the power chosen is kept per car: `settings.powers["car:<id>"]`);
  `settings.carModel`; the car's own row of the vehicle table (`game/vehicles.h carModelDef`: outline, circles,
  powers, physics), its own model (`PlayerCar(dims)`: its body round the driving-school car's cabin; the finer
  "very high" model stays the compact's);
- a car of the traffic taken over is driven as the car it is;
- the test place ("every model"): a row of their own between the trams and the small vehicles, each with its name;
  getting into one drives it.

**Pictures**: `/home/user/.cache/fahrsim-briefs/cars-pictures/` (from the web build of CI, `window._fsx_car_look(i,
view)` puts the camera at car `i` of the test place: 0 front left, 1 rear right, 2 side).

**Names**: a car's name ("VW Golf IV") is shown only where the game names cars – the menu's chooser and the signs of
the test place – the same in every language.  The What's new texts do not name makes or models (issue #9: no marks
in release notes).

## 2. Sources of the data

The measures, masses, engines, gearing, top speeds and accelerations are those of the manufacturers' published data
sheets of the engine named, as collected in the German Wikipedia articles linked by issue #9 (used for
identification and numbers only – no geometry, pictures or textures are taken from anywhere).  Each car's numbers
are written beside it in `carmodels.cpp`.  The tests hold the physics to them: top speed within 12 %, time to
100 km/h within 0.6 … 1.6 of the data sheet's.

## 3. Not built

- The Passat B5 / B5 GP (the user's own model, to come).
- 3-door bodies of the Golf IV, Polo III and A3; the long-wheelbase T4; Golf IV Cabriolet – each needs only a row in
  both tables.
- A driver's seat of their own: the cabin inside is the driving-school car's in every body (the eye moves with
  the windscreen and, in the T4 and the Sharan, up).

## 4. Register check (issue #9's checklist) – per model

Design protection (§ 27 Abs. 2 DesignG): 25 years from the filing date; for these shapes the filing was before
2001, so it has run out by the arithmetic of issue #9 – an **upper bound, not a proof**.  Marks never expire: no
badge, emblem or lettering of a maker is drawn, the names are used only to identify the original (§ 23 MarkenG).
The lane could not search the registers itself (DPMAregister and DesignView are interactive search pages); each row
below is **to be checked by the user** before a release that names the cars.

| Model | Inhaber to search | Locarno | Design: Anmeldetag / Registernummer / Status | 3D shape mark? | Checked |
| --- | --- | --- | --- | --- | --- |
| VW Golf IV (1J) and Variant (1J5) | Volkswagen AG | 12-08 | to be checked by the user (expected: filed ≤ 1998, expired) | to be checked by the user | – |
| VW Bora (1J2) | Volkswagen AG | 12-08 | to be checked by the user (expected: filed ≤ 1998, expired) | to be checked by the user | – |
| VW Polo III (6N) | Volkswagen AG | 12-08 | to be checked by the user (expected: filed ≤ 1994, expired) | to be checked by the user | – |
| VW Lupo (6X) | Volkswagen AG | 12-08 | to be checked by the user (expected: filed ≤ 1998, expired) | to be checked by the user | – |
| VW T4 (70, facelift 1996) | Volkswagen AG | 12-08 | to be checked by the user (expected: filed ≤ 1996, expired) | to be checked by the user (the Bulli mark DE 30627911 is the T1's shape, not the T4's) | – |
| VW Sharan I (7M), original shape | Volkswagen AG (Ford-VW joint venture AutoEuropa) | 12-08 | to be checked by the user (expected: filed ≤ 1995, expired) | to be checked by the user | – |
| Audi A3 (8L) | Audi AG | 12-08 | to be checked by the user (expected: filed ≤ 1996, expired) | to be checked by the user | – |
| Audi A4 (B5) and Avant | Audi AG | 12-08 | to be checked by the user (expected: filed ≤ 1996, expired) | to be checked by the user | – |

Sources: <https://register.dpma.de/DPMAregister/> (designs filed from 01.07.1988), <https://www.tmdn.org/tmdsview-web/>
(DesignView / EUIPO; no EU design can have expired yet – EU designs exist since 2003, so none can cover these
shapes' first filing).  Log per row: Inhaber, Registernummer, Anmeldetag, Status (*gelöscht / abgelaufen*), date
of the search.
