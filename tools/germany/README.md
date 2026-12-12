# Seamless Germany & Pan-Eurasia Asset Pipeline

Tools in `tools/germany/` pack 500 m DriveSim map tiles and regional road networks into the
seamless 16 x 16 km macro-cell layout streamed by `MacroWorldManager` (`src/world/macroworld.{h,cpp}`),
`MapSource` (`src/world/mapsource.{h,cpp}`), `WorldProjection` (`src/geo/proj.{h,cpp}`), and
`BackboneRouter` (`src/world/backbone.{h,cpp}`).

## Pan-Eurasian Scaling (Germany -> Eastern Europe -> Russia up to 82.5 deg E)

- **Projections**:
  - `"utm32n"` (legacy Germany): ETRS89 / UTM Zone 32N origin `E 528000 / N 5678000`.
  - `"lcc_eurasia"` (pan-Eurasia): WGS84 Lambert Conformal Conic (2SP) with standard parallels
    `47.0 deg N` / `60.0 deg N` and origin `(51.2535 deg N, 9.4000 deg E)` (Baunatal/Kassel `(0, 0)`),
    keeping scale distortion `< 1.2%` across 5,500+ km from Western Europe through Poland, Belarus,
    Ukraine, Moscow, Kazan, Yekaterinburg, and Omsk up to `82.5 deg E` (excluding Novosibirsk city).
- **Global ID Space**: `MACRO_ID_STRIDE = 512`, `MACRO_ID_BIAS = 256` (`8,192 x 8,192 km`,
  collision-free `[0 .. 2^34)`), backed by 64-bit hash-paged `Sparse<T>` (`< 100 KB` directory overhead,
  safe on both 64-bit native and 32-bit WebAssembly).
- **Multi-Repo Hugging Face Shards**: `world.json` supports an optional `"shards"` array routing each
  macro-cell cleanly to regional HF Dataset repositories (`drivesim/map-assets`, `drivesim/world-pl`,
  `drivesim/world-cz-sk`, `drivesim/world-baltics`, `drivesim/world-by-ua`, `drivesim/world-ru-west`,
  `drivesim/world-ru-ural-siberia`), plus per-cell ISO-2 `"countries"` tags (`DE`, `PL`, `CZ`, `LT`, `LV`,
  `EE`, `BY`, `UA`, `RU`, ...) queried via `MapSource::countryAt(x, z)`.
- **Bounded Streaming & Offline Resilience**: `MacroWorldManager` and `RegionTiles` enforce an O(1) LRU tile
  cache budget (`DEFAULT_STREAMING_CACHE_BYTES = 256 MiB`, strictly `<= 300 MB`), velocity-aware ahead
  prefetching at `200 km/h` across country/shard borders, exponential-backoff offline recovery, and optional
  local tile fallback hooks.
- **Strict Eastern Cutoff (`5 deg E .. 82.5 deg E`)**: `pack-macro-cell.mjs`, `build-backbone.mjs`, and
  `upload-hf.py` enforce `lon <= 82.5 deg E` by default in `lcc_eurasia` mode, covering Germany through
  Western Siberia (Omsk, Barabinsk, Kochenevo western approach) while strictly excluding Novosibirsk city.

## Asset Layout (Hugging Face Datasets)

```text
world.json                      MacroWorldManifest (projection, defaultCountry, cells, shards, countries, baseUrl, tileIndex, backbone, spawns, majorPlaces)
backbone.bbn                    Tier-1 continental highway graph ("BBN1": motorway, trunk, primary, secondary)
m/<mx>_<mz>/tiles.mti           Compact binary tile index ("MTI1", <= 10.25 KB for up to 1,024 tiles)
m/<mx>_<mz>/tiles.tar           Uncompressed POSIX ustar tar archive served via HTTP Range requests
m/<mx>_<mz>/w/<cx>_<cz>.json.gz Optional 4 km road network chunks (4 x 4 = 16 chunks per macro-cell)
```

- Shared `GRID_OFFSET = 200,000 m`.
- Tile index `(ix, iz)` belongs to macro-cell `(mx, mz) = (floor(ix / 32), floor(iz / 32))` with
  `localIdx = (iz - mz * 32) * 32 + (ix - mx * 32)` in `[0 .. 1023]`.

## Commands

### 0. Verify pan-Eurasian LCC projection & inspect Trans-Eurasian highway corridor cells

```bash
node tools/germany/projection.mjs --check
node tools/germany/projection.mjs --corridor
```

### 1. Pack 500 m `.fsb` / `.fsb.gz` tiles into macro-cells (Germany or Eurasian shard)

```bash
node tools/germany/pack-macro-cell.mjs \
  --in /path/to/tiles \
  --out /tmp/eurasia-out \
  --map /path/to/map.json \
  --projection lcc_eurasia \
  --shard world-pl \
  --shard-base-url https://huggingface.co/datasets/drivesim/world-pl/resolve/main/ \
  --country PL \
  --base-url https://huggingface.co/datasets/drivesim/map-assets/resolve/main/
```

Optional `--cells 12_12,12_13` packs a specific subset of macro-cells and merges them into
`out/world.json` without discarding previously listed cells.

### 2. Build Tier-1 nationwide highway backbone (`backbone.bbn`)

```bash
node tools/germany/build-backbone.mjs \
  --in /path/to/hessen/net.bin.gz \
  --in /path/to/bayern/net.bin.gz \
  --out /tmp/germany-out/backbone.bbn
```

Accepts `net.bin(.gz)` (FSB1 `kind:"net"`), `routes.json(.gz)`, and geographic pan-Eurasian corridor JSON
(`{ corridors: [{ name, cls, speed, points: [{ lat, lon }] }] }`) with `--projection lcc_eurasia --max-lon 82.5`,
filters to `CLS <= 7` (`motorway` through `secondary_link`), deduplicates overlapping regional ways, and
stitches cross-region boundary portals cleanly.

### 3. Verify integrity and upload to Hugging Face Datasets

Dry-run verification (default safe preview, checks `world.json`, disjoint shard ownership, `<= 82.5 deg E`
pan-Eurasian bounds, every `MTI1` record, every `tiles.tar` POSIX ustar header + Range byte slice, and `BBN1`
header/CSR bounds):

```bash
python3 tools/germany/upload-hf.py --dir /tmp/germany-out --dry-run
python3 tools/germany/upload-hf.py --dir /tmp/germany-out --shard world-pl --dry-run
```

Push validated assets to Hugging Face (requires `HF_TOKEN` and `huggingface_hub`):

```bash
HF_TOKEN=hf_... python3 tools/germany/upload-hf.py \
  --dir /tmp/germany-out \
  --repo drivesim/map-assets \
  --push
```

### 4. Cloud Runner Workflow (`.github/workflows/germany-world.yml`)

Run any Bundesland or macro-cell batch on GitHub Actions runners (zero local CPU/bandwidth):

```bash
gh workflow run germany-world.yml \
  -f bundesland=hessen \
  -f cells=12_12 \
  -f push_hf=false
```
