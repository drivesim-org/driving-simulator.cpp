# DriveSim Wiki (`/wiki/`)

Multilingual static wiki encyclopedia and player handbook for **DriveSim: Your Streets**, located in [`web/wiki/`](../web/wiki/) and served at `/wiki/` on the main game site and GitHub Pages.

## Supported Languages (matching `maureranton.com`)

The language is detected automatically in priority order: URL parameter `?lang=en|de|ru|es|fr` -> `localStorage` (`drivesim_wiki_lang`) -> `navigator.language` -> `en` (default).

| Code | Language | Direct link |
| --- | --- | --- |
| `en` | English (default) | `/wiki/?lang=en` |
| `de` | Deutsch | `/wiki/?lang=de` |
| `ru` | Russian (`ru`) | `/wiki/?lang=ru` |
| `es` | Español | `/wiki/?lang=es` |
| `fr` | Français | `/wiki/?lang=fr` |

## File Layout

- [`web/wiki/index.html`](../web/wiki/index.html) — entry point of the responsive static SPA with global search (`/`), sidebar table of contents, language switcher, and vehicle detail modal.
- [`web/wiki/wiki.css`](../web/wiki/wiki.css) — styles in the unified dark `DriveSim.org` theme.
- [`web/wiki/wiki.js`](../web/wiki/wiki.js) — zero-dependency client-side rendering, hash routing (`#overview` ... `#graphics`, `#vehicles/<id>`), fleet filtering/sorting, and language switching.
- [`web/wiki/data/vehicles.json`](../web/wiki/data/vehicles.json) — shared technical specification database (61 vehicles across 8 categories, 7 European 3D pedestrian models, 2 drivetrain cutaways, 7 graphics presets, and 6 engine tuning packages), compiled directly from `src/sim/` and `driving-simulator.blend/docs/game_assets/manifest.json`.
- [`web/wiki/data/en.json`](../web/wiki/data/en.json), [`de.json`](../web/wiki/data/de.json), [`ru.json`](../web/wiki/data/ru.json), [`es.json`](../web/wiki/data/es.json), [`fr.json`](../web/wiki/data/fr.json) — complete idiomatic translations of the UI, all 8 reference articles, and descriptions for every vehicle.

## Wiki Sections

1. **Overview & License Categories (`#overview`)** — classes `B/B197`, `BE`, `AM/A1/A2/A`, `C1/C1E`, `C`, `CE`, `D1/D1E/D/DE`, `L/T`, `BOStrab`, `PPL`, `DGUV 308-001` and cranes, StVO/FeV rules, and quick start.
2. **Fleet Encyclopedia (`#vehicles`)** — search and filters across 8 categories (25 passenger cars, 2 vans, 4 emergency vehicles — VW Passat B5 GP Polizei, RTW ambulance, NEF doctor car, HLF 20 fire engine, 7 trucks and trailers, 5 buses and trams, 3 4x4/6x6/8x8 expedition trucks, 10 cranes, tractors, forklifts, and road machinery, 5 motorcycles, and a trainer aircraft) with direct studio preview renders from `drivesim-org.github.io/driving-simulator.blend`.
3. **Game Modes (`#modes`)** — Free Drive, Driving School & Exam, Bus & Tram Lines, Cranes & Forklift, Crash-Test Proving Ground (7 obstacles), Off-Road Expedition (3 deformable maps), Nürburgring Racing & Drift, and Online Multiplayer.
4. **Mechanics, Wear & Damage (`#mechanics`)** — exact temperature and load thresholds for tires, radiator/fan, oil, clutch, brakes, 9-zone body deformation, instant `T` repair, and 3D `F4`/`F6` cutaway view.
5. **Tuning & VW Passat W8 4.0L (`#tuning`)** — factory `w8_40` swap (275 PS / 370 N·m / 4MOTION), `w8_biturbo` (460 PS / 610 N·m), Stage 1–3, aero, coilovers, exhaust, and widebody.
6. **Autopilot & Semi-Autopilot (`#autopilot`)** — full `AutoDriver`, 5 configurable semi-autopilot assists (`F7`), aviation autopilot, and `FlightAssist`.
7. **Map Editor & Poly Haven World (`#editor`)** — placeable vehicles/doors/tarps/cargo, pedestrians with poses/zones/timelines, Poly Haven PBR textures with VRAM LRU, and the Auto-Fix validator.
8. **Graphics & Controls (`#graphics`)** — preset comparison from `Primitive` to `No Mercy`, FPS tuning tips, and complete keyboard, gamepad, and steering-wheel reference.

## Local Preview

Since the wiki loads JSON via `fetch`, serve the `web/` directory with any local HTTP server:

```bash
python3 -m http.server 8080 --directory web
# Then open http://localhost:8080/wiki/
```
