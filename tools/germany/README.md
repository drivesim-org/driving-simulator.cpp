# Seamless All-Germany Asset Pipeline

Tools in `tools/germany/` pack 500 m DriveSim map tiles and regional road networks into the
seamless 16 x 16 km macro-cell layout streamed by `MacroWorldManager` (`src/world/macroworld.{h,cpp}`),
`MapSource` (`src/world/mapsource.{h,cpp}`), and `BackboneRouter` (`src/world/backbone.{h,cpp}`).

## Asset Layout (Hugging Face Datasets: `drivesim/map-assets`)

```text
world.json                      MacroWorldManifest (cells GridBits, baseUrl, tileIndex, backbone, spawns, majorPlaces)
backbone.bbn                    Tier-1 nationwide highway graph ("BBN1": motorway, trunk, primary, secondary)
m/<mx>_<mz>/tiles.mti           Compact binary tile index ("MTI1", <= 10.25 KB for up to 1,024 tiles)
m/<mx>_<mz>/tiles.tar           Uncompressed POSIX ustar tar archive served via HTTP Range requests
m/<mx>_<mz>/w/<cx>_<cz>.json.gz Optional 4 km road network chunks (4 x 4 = 16 chunks per macro-cell)
```

- Shared coordinate frame: UTM Zone 32N origin `E 528000 / N 5678000`, `GRID_OFFSET = 200,000 m`.
- Tile index `(ix, iz)` belongs to macro-cell `(mx, mz) = (floor(ix / 32), floor(iz / 32))` with
  `localIdx = (iz - mz * 32) * 32 + (ix - mx * 32)` in `[0 .. 1023]`.

## Commands

### 1. Pack 500 m `.fsb` / `.fsb.gz` tiles into macro-cells

```bash
node tools/germany/pack-macro-cell.mjs \
  --in /path/to/tiles \
  --out /tmp/germany-out \
  --map /path/to/map.json \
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

Accepts `net.bin(.gz)` (FSB1 `kind:"net"`) and `routes.json(.gz)`, filters to
`CLS <= 7` (`motorway` through `secondary_link`), deduplicates overlapping regional ways,
and stitches cross-region boundary portals cleanly.

### 3. Verify integrity and upload to Hugging Face Datasets

Dry-run verification (default safe preview, checks `world.json`, every `MTI1` record,
every `tiles.tar` POSIX ustar header + Range byte slice, and `BBN1` header/CSR bounds):

```bash
python3 tools/germany/upload-hf.py --dir /tmp/germany-out --dry-run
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
