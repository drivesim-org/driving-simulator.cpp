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

## The translation checker
- `src/i18n/check.*` – rules over all 28 languages (bidi marks, foreign digits, sentence ends, long words, Latin
  words in other scripts …); today's `i18n_test` checks less.  Worth carrying over.

## Tests that today's tree has no counterpart for (a checklist of what still lacks a test)
- `tests/*_test.cpp` – actors, address, app, bigmap, car, carBody, hud, instruments, mirrors, nav, playtest, props,
  signs, sky, tiles, yardtask; `ce_test.cpp` and `input_test.cpp` also check things today's tests of the same
  name do not (CE lessons and citations, touch input).  They are written against the draft's interfaces: port the
  checks, not the code.
