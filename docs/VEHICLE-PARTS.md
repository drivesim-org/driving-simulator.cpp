# A vehicle's parts: merged by material, drawn by distance

How a vehicle model is put together so that it costs few draw calls and little far off – the scheme the traffic
cars follow since 2.6.x (lane perf, docs/PERF-RESEARCH.md §0, issue #8 item 11) and that every new car (issue #9)
is built on.  Code: `src/render/vehicleparts.{h,cpp}`, its use in `src/render/car.cpp` (`CarExterior`,
option `merged`) and `src/render/actors.cpp` (the traffic).  The proof that it changes no pixel:
`tests/perf_bench_realmap_test.cpp`.

## 1. Declaring the parts (as built, 2.6.x lane perf)

A vehicle is a `Group` – its root, moved and turned as a whole by whoever drives it.  Its parts are declared the
plain way, one `Mesh` per part, with the material the part is drawn with:

| What | How it is declared | Merged? |
| --- | --- | --- |
| a fixed part (body, trim, bumpers, lamps, grille, mirror housings, plates, lettering …) | a `Mesh` **directly in the root group**; its place by `position` / `rotation` / `scale` or baked into its geometry | yes – with every other fixed part that draws alike |
| a part that moves (a wheel turning and steering, a door, a wiper, a tipper's body) | its meshes inside a `Group` of its own (the wheel: `steer` → `spin` → tyre, rim) | no – a group's children are left as they are |
| a fixed part the game changes on its own (hides it, finds it by name, gives it an `onBeforeRender`, recolours it apart from the others) | `mesh->userData["dynamic"] = 1` | no |

"Draws alike" is: the **same material object** (not just the same colour), the same `renderOrder`, `castShadow`,
`receiveShadow`, `frustumCulled`, `visible` and `layers`.  So:

- Share material objects between parts that look the same: all of one car's paint is one `MaterialPtr` (body,
  pillars, mirror housings); the trims, tyres, rims and dark glass of all cars are shared (`MAT()` in car.cpp).
- A part that must cast a shadow and one that must not stay apart (the body casts, the mirror housings do not – both
  keep doing what they did).
- A lamp's material is its own (its colour changes with brake / indicator / reverse): the two tail lamps are one
  mesh, the two left indicators another.
- Plates of one car share their material (its number): front and rear are one mesh.  The lettering strips of a
  car share theirs (the ink follows the paint): four strips, one mesh, named `lettering`.
- A part whose material reads a texture (`map`, `alphaMap`, `emissiveMap`) needs `uv` – parts are merged only when
  all of them have every attribute the material needs (a shader of the game's own: all attributes alike).

Then, at the end of the model's constructor:

```cpp
// a key that names the kind of vehicle: the same key always comes with the same parts in the same order
if (opts.merged) mergeParts(g, "car:" + dimsKey(d) + flags);
```

`mergeParts` folds each set of alike parts into one mesh (each part's own matrix baked into its vertices – the
identity left untouched, so those vertices are bit for bit the same) and returns how many meshes there were before
and after.  The merged geometries are made once per key and shared by every vehicle of that kind, as the shell's
geometries already were (`SHELL_CACHE`).  The materials stay the vehicle's own: one car's paint is red, the next
one's blue, and both use the same merged body geometry.

After merging, the meshes that were folded are no longer in the group: code that keeps pointers to them (the
player's car: `solids`, `lampMeshes`, the finer model of `cardetail.cpp`) must not merge – the player's car,
the emergency vehicles, the theory and show scenes do not; the traffic does (`mergeTrafficCars`, on).

What it gives, a traffic car (lettering on, no plates): **28 meshes → 19** – paint + pillars, glass, trim, mirror
housings, grille, 5 lamp materials (10 lamp boxes), lettering (4 strips), and the 8 wheel meshes, which turn.
Measured on the benchmark scene: 36 cars, 300 meshes fewer, the picture the same to the pixel in all three views
(docs/PERF-RESEARCH.md §7).

## 2. A new car (issue #9)

- Build it in the car's own measures (`CarDims`) or its own shell; give it the materials as above.
- Put fixed parts in the root, moving parts in groups, mark the rest `dynamic`.
- Call `mergeParts` with a key that includes everything that changes the set of parts (measures, options: plates,
  lettering, roof sign …).
- Add it to `tests/perf_bench_realmap_test.cpp`'s picture comparison if it is drawn in the traffic (merged against
  not merged: no pixel different).

## 3. Levels of detail (as built, 2.6.x lane perf part B)
As built (2.6.x lane cars, issue #9): the real cars of docs/CARS.md are `CarDims` with a `BodyShape` of their own –
the same parts, the same materials, their lamps and grille placed on the flat end faces instead of the generic
boxes – so each merges into the compact's 19 meshes and has the same far level (11 draws) as every traffic car
(`tests/carmodels_test.cpp` checks every car against the compact).

## 3. Levels of detail
## 3. Levels of detail (as built, 2.6.x lane perf part B)

After `mergeParts`, `addFarLevel(group, key, from)` (render/vehicleparts.h) gives the vehicle two levels in an
`LOD` (the engine's, chosen per camera – a mirror's camera chooses for its own picture):

| Level | Drawn | What is in it |
| --- | --- | --- |
| `near` | closer than `from` metres (10 % hysteresis on the way back) | everything, as built – the merged meshes and the moving groups |
| `far` | from `from` on | the meshes **without** `userData["detail"]` (the same geometry and material as near – nothing new on the GPU), and the groups marked `userData["freeze"]` held still in the pose they had when built, merged by material (the four tyres one mesh, the four rims another) |

How a part says where it is drawn:

- `mesh->userData["detail"] = 1` – near only: small things unreadable at that distance (mirror housings, grille,
  number plates, lettering strips).  Detail parts are merged only with detail parts.
- `group->userData["freeze"] = 1` – a moving group that is still drawn far off, but no longer moves (the wheels: at
  40 m a wheel's turning and steering is a pixel or two).
- a group without `freeze` – near only (a door that opens, a wiper).
- everything else – both levels.

What stays far off on purpose: the body (paint, pillars), the trim, the **glass** (the shell's windows are openings –
without the glass one would see through the car), and the **lamps** (at night they are what one sees of a car far off;
their colours keep following the brake, the indicators, the reverse light).

The traffic: `CarExteriorOptions{.merged = true, .far = trafficCarsFar}` (40 m): a car far off is 2 + 1 + 1 + 5 + 2 =
**11 draws** (body, glass, trim, 5 lamp materials, tyres, rims) instead of 19 near (28 before merging).  On the
benchmark scene's views it changes 0, 0 and 42 pixels of 921 600 (docs/PERF-RESEARCH.md §7.3).

A new car: mark its details and its wheels as above, call `addFarLevel` with its `far` option, and add it to the
benchmark's comparison.
