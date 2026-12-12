# Belarus, Baltics & Ukraine Map Corridor Builder (`drivesim/world-by-ua`)

Builds real OpenStreetMap playable 500 m `.fsb` tiles, 4 km road network chunks (`w/<cx>_<cz>.json.gz`),
Tier-1 highway routing backbone (`backbone.bbn`), and 16 x 16 km seamless macro-cells (`tiles.mti` + `tiles.tar` + `world.json`)
on the pan-Eurasian WGS84 Lambert Conformal Conic projection (`lcc_eurasia`).

## Flagship Hubs & Macro-Cells

| Hub | Country | Macro-Cells | Highlights |
| --- | --- | --- | --- |
| Brest PL-BY M1/E30 Border & City | `BY` | `72_0`, `73_0` | Warszawski Most border gateway, Bug River, M1/E30 approach |
| Minsk Center & Privokzalnaya Sq | `BY` | `85_-16` | Gates of Minsk (`Vorota Minska`), Prospekt Nezavisimosti, Svislach River |
| Minsk MKAD West & M1 | `BY` | `85_-15` | Minsk Ring Road (MKAD) western motorway interchange |
| Vilnius Via Baltica & Neris | `LT` | `75_-19` | Gediminas Castle Hill, Mindaugas Bridge, Neris River, A2/E67 Via Baltica |
| Lviv M06/E40 Gateway | `UA` | `77_15` | Historic center, High Castle ridge, M06/E40 arterial approaches |
| Kyiv M06/E40 Gateway & Center | `UA` | `104_4` | Beresteiskyi Ave (M06/E40), Maidan, Dnipro right-bank slopes |

## Usage

```bash
# 1. Fetch and cache real OpenStreetMap data via Overpass API
node tools/eurasia/by_baltics_ua/fetch-osm.mjs

# 2. Project via lccEurasiaLatLonToWorld() and pack world-by-ua shard
node tools/eurasia/by_baltics_ua/build-world-by-ua.mjs

# 3. Validate manifest, MTI1 indices, tiles.tar ustar headers, and BBN1 backbone (safe dry-run)
python3 tools/germany/upload-hf.py \
  --dir /home/user/.gemini/antigravity/scratch/eurasia_packs/world-by-ua \
  --repo drivesim/world-by-ua \
  --shard world-by-ua \
  --dry-run
```
