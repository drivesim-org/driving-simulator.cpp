# old/ – what is kept of the first draft, and why

The first draft of the port (before "A new foundation: layers, a host interface, the page, tasks", 2026-11-24) lay
here whole.  In 2.2.0 everything that today's code has replaced was taken out (it stays in git's history:
`git log -- old/`).  Kept – not compiled – is what is still worth reading:

## The reality view (not ported yet – STATUS.md lists it as missing; the HUD already offers "tap the map: real photos")
- `src/reality/` – street-level photos around a place: Panoramax, Mapillary and KartaView (`providers.*`), the
  player's own photos and their EXIF/XMP place and direction (`imagemeta.*`, `local.*`), ranking by distance and
  heading (`types.*`), a test panorama (`testpano.*`); `aerial.*` is the draft of what is now `src/reality/aerial.*`.
- `src/render/panorama.*` – the 360° view; `src/ui/reality.*` – its panel.
- `src/game/game.{h,cpp}` – how the draft's game wired the reality view in (`openReality`, `RealityHostImpl`, …)
  and its demo drive (`startDemo`).
- `tests/reality_test.cpp`.

## Carried over in 2.3.0 (branch v23-old) and taken out of here
- The translation checker (`src/i18n/check.*`): its rules run strictly – hints too – on the game's texts and the
  world editor's in `tests/i18n_test.cpp` (`theTextsAreCleanThroughout`), the form rules also in
  `tools/editor-texts.mjs --check`.
- The tests that had no counterpart: their checks are now in `tests/` – app_test, sky_test, tiles_test,
  bigmap_test, address_test, nav_test, hud_test (new), and render_car_test (car, carBody, mirrors, instruments),
  render_props_test, game_playtest_test (engine power), ce_test (CE lessons, texts, citations) extended.  actors,
  signs, yardtask and the touch part of input were already covered (render_actors_test, render_signs_test,
  semitrailer_test, input_test/touch_test).  What was the draft's own interface (its HUD host, renderer lists,
  sign source) was not carried over.  `git log -- old/tests` has them.
