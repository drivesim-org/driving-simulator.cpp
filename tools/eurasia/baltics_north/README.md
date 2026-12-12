# Northern Baltics Map Corridor Builder (`drivesim/world-baltics-north`)

Builds real OpenStreetMap playable 500 m `.fsb` tiles, 4 km road network chunks (`w/<cx>_<cz>.json.gz`),
Tier-1 highway routing backbone (`backbone.bbn`), and 16 x 16 km macro-cells (`tiles.mti` + `tiles.tar` + `world.json`)
on the pan-Eurasian WGS84 Lambert Conformal Conic projection (`lcc_eurasia`) for Latvia (`LV`) and Estonia (`EE`).

## Flagship Hubs & Macro-Cells

| Hub | Country | Macro-Cells | Highlights |
| --- | --- | --- | --- |
| Riga Daugava, Vansu Bridge & Brivibas iela | `LV` | `67_-33` | Daugava riverfront, Vansu Bridge, House of the Blackheads, St. Peter's Church, Brivibas iela |
| Tallinn Viru Gate, Old Town & Parnu mnt (E67) | `EE` | `66_-50`, `66_-51` | Viru Gate, Old Town ring, Toompea Hill, Parnu mnt / Via Baltica E67 approach |

## Usage

```bash
node tools/eurasia/baltics_north/fetch-osm-baltics-north.mjs
node tools/eurasia/baltics_north/build-world-baltics-north.mjs
python3 tools/germany/upload-hf.py \
  --dir /home/user/.gemini/antigravity/scratch/eurasia_packs/world-baltics-north \
  --repo drivesim/world-baltics-north \
  --shard world-baltics-north \
  --dry-run
```
