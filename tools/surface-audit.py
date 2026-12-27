#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""
Surface audit: which farm tracks / paths / service roads around a place are paved, which are gravel, which are soft.

 1. OpenStreetMap (Overpass): every way with a surface-like highway tag in a bounding box, with `surface` / `tracktype`.
 2. Orthophotos (Hessen DOP20, CC BY 4.0, the very layer the game's aerial map shows): a strip of colour along each way.
 3. A small nearest-neighbour classifier trained on the ways OSM already labels says what the picture looks like; its
    accuracy is measured on ways it has not seen (hold-out), so the verdict can be trusted - or not - by a number.
 4. Output: a JSON of hints for ways where OSM is silent (or contradicts the picture with high confidence).

   python3 tools/surface-audit.py --bbox 51.20,9.38,51.29,9.50 --out /tmp/surf [--max-tiles 900]

Needs: python3, numpy, Pillow.  Only polite, small requests (one 700x700 JPEG per 280 m tile, 6 in parallel).
"""
import argparse, collections, concurrent.futures as cf, io, json, math, os, random, sys, time, urllib.parse, urllib.request
import numpy as np
from PIL import Image

WMS = "https://www.gds-srv.hessen.de/cgi-bin/lika-services/ogc-free-images.ows"
LAYER = "he_dop20_rgb"
UA = "drivesim-surface-audit/1 (+https://drivesim.org)"
HIGHWAYS = "track|path|footway|cycleway|service|unclassified|living_street|pedestrian|bridleway"
PAVED = {"asphalt", "concrete", "paved", "paving_stones", "sett", "cobblestone", "concrete:plates", "concrete:lanes", "metal", "bricks", "unhewn_cobblestone", "paving_stones:30", "cobblestone:flattened"}
COMPACT = {"gravel", "fine_gravel", "compacted", "pebblestone", "unpaved", "rock"}
SOFT = {"ground", "dirt", "earth", "grass", "sand", "mud", "grass_paver", "woodchips", "clay"}
CLASSES = ["paved", "compact", "soft"]


def osm_class(tags):
    s = tags.get("surface", "").split(";")[0]
    if s in PAVED:
        return "paved"
    if s in COMPACT:
        return "compact"
    if s in SOFT:
        return "soft"
    t = tags.get("tracktype", "")
    if tags.get("highway") == "track" and not s:
        return {"grade1": "paved", "grade2": "compact", "grade3": "compact", "grade4": "soft", "grade5": "soft"}.get(t)
    return None


def fetch_overpass(bbox, path):
    q = f'[out:json][timeout:180];way["highway"~"^({HIGHWAYS})$"]({bbox});out tags geom;'
    req = urllib.request.Request("https://overpass-api.de/api/interpreter", data=urllib.parse.urlencode({"data": q}).encode(), headers={"User-Agent": UA})
    with urllib.request.urlopen(req, timeout=240) as r:
        data = r.read()
    open(path, "wb").write(data)
    return json.loads(data)


class Tiles:
    """700x700 px (0.4 m/px) orthophoto tiles on a lat/lon grid of 0.0025 x 0.004 degrees."""
    DLAT, DLON, PX = 0.0025, 0.004, 700

    def __init__(self, cache):
        self.cache, self.mem = cache, {}
        os.makedirs(cache, exist_ok=True)

    @staticmethod
    def key(lat, lon):
        return (math.floor(lat / Tiles.DLAT), math.floor(lon / Tiles.DLON))

    def path(self, k):
        return os.path.join(self.cache, f"{k[0]}_{k[1]}.jpg")

    def download(self, k):
        p = self.path(k)
        if os.path.exists(p) and os.path.getsize(p) > 2000:
            return True
        s, w = k[0] * self.DLAT, k[1] * self.DLON
        q = dict(SERVICE="WMS", VERSION="1.3.0", REQUEST="GetMap", LAYERS=LAYER, STYLES="", CRS="EPSG:4326",
                 BBOX=f"{s},{w},{s + self.DLAT},{w + self.DLON}", WIDTH=self.PX, HEIGHT=self.PX, FORMAT="image/jpeg")
        req = urllib.request.Request(WMS + "?" + urllib.parse.urlencode(q), headers={"User-Agent": UA})
        for attempt in range(3):
            try:
                with urllib.request.urlopen(req, timeout=60) as r:
                    data = r.read()
                if data[:2] == b"\xff\xd8":
                    open(p, "wb").write(data)
                    return True
            except Exception:
                time.sleep(1.5 * (attempt + 1))
        return False

    def get(self, k):
        if k not in self.mem:
            p = self.path(k)
            self.mem[k] = np.asarray(Image.open(p).convert("RGB"), dtype=np.float32) if os.path.exists(p) else None
        return self.mem[k]

    def pixel(self, lat, lon):
        k = self.key(lat, lon)
        a = self.get(k)
        if a is None:
            return None
        s, w = k[0] * self.DLAT, k[1] * self.DLON
        x = int((lon - w) / self.DLON * self.PX)
        y = int((s + self.DLAT - lat) / self.DLAT * self.PX)
        if 0 <= x < self.PX and 0 <= y < self.PX:
            return a[y, x]
        return None


M_LAT, M_LON = 111200.0, 69500.0


def resample(geom, step):
    pts = [(g["lat"], g["lon"]) for g in geom]
    out, carry = [], 0.0
    for (a, b), (c, d) in zip(pts, pts[1:]):
        dx, dy = (d - b) * M_LON, (c - a) * M_LAT
        L = math.hypot(dx, dy)
        if L < 1e-6:
            continue
        t = carry
        while t < L:
            f = t / L
            out.append((a + (c - a) * f, b + (d - b) * f, dx / L, dy / L))  # lat, lon, east, north unit
            t += step
        carry = t - L
    return out


def band(tiles, lat, lon, ux, uy, lo, hi, n=4):
    """mean colour over lateral offsets lo..hi metres (perpendicular to the way)"""
    px, py = -uy, ux  # perpendicular (east, north)
    cols = []
    for i in range(n):
        o = lo + (hi - lo) * i / max(1, n - 1)
        c = tiles.pixel(lat + py * o / M_LAT, lon + px * o / M_LON)
        if c is not None:
            cols.append(c)
    return np.mean(cols, axis=0) if cols else None


def hsv(c):
    r, g, b = c / 255.0
    mx, mn = max(r, g, b), min(r, g, b)
    v, s = mx, (mx - mn) / mx if mx > 1e-6 else 0.0
    return v, s


def way_features(tiles, geom):
    rows = []
    for lat, lon, ux, uy in resample(geom, 6.0):
        best = None
        # OSM lines are a couple of metres off: take the lateral shift whose strip is least vegetation-like
        for shift in (-2.0, -1.0, 0.0, 1.0, 2.0):
            c = band(tiles, lat, lon, ux, uy, shift - 0.8, shift + 0.8)
            if c is None:
                continue
            green = c[1] - 0.5 * (c[0] + c[2])
            if best is None or green < best[0]:
                best = (green, shift, c)
        if best is None:
            continue
        shift, c = best[1], best[2]
        edge = [band(tiles, lat, lon, ux, uy, shift + 3.0, shift + 4.5), band(tiles, lat, lon, ux, uy, shift - 4.5, shift - 3.0)]
        edge = [e for e in edge if e is not None]
        v, s = hsv(c)
        lum = float(c.mean())
        elum = float(np.mean([e.mean() for e in edge])) if edge else lum
        rows.append([c[0] / 255, c[1] / 255, c[2] / 255, v, s, (c[1] - 0.5 * (c[0] + c[2])) / 255, (c[0] - c[2]) / 255, (lum - elum) / 255])
    if len(rows) < 3:
        return None
    a = np.array(rows)
    return np.concatenate([np.median(a, axis=0), np.percentile(a[:, 3], [20, 80]), [a[:, 5].std()]]), len(rows)


def knn_predict(train_x, train_y, x, k=9):
    d = np.linalg.norm(train_x - x, axis=1)
    idx = np.argsort(d)[:k]
    votes = collections.Counter(train_y[i] for i in idx)
    cls, n = votes.most_common(1)[0]
    return cls, n / k


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bbox", default="51.20,9.38,51.29,9.50")
    ap.add_argument("--out", default="/tmp/surf")
    ap.add_argument("--max-tiles", type=int, default=900)
    ap.add_argument("--highways", default="track,path,footway,cycleway,service,unclassified,living_street")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    ovp = os.path.join(args.out, "overpass.json")
    data = json.load(open(ovp)) if os.path.exists(ovp) else fetch_overpass(args.bbox, ovp)
    want = set(args.highways.split(","))
    ways = [e for e in data["elements"] if e.get("tags", {}).get("highway") in want and len(e.get("geometry", [])) >= 2]
    print("ways", len(ways))
    tiles = Tiles(os.path.join(args.out, "tiles"))
    need = set()
    for e in ways:
        for lat, lon, _, _ in resample(e["geometry"], 20.0):
            need.add(tiles.key(lat, lon))
    print("tiles needed", len(need))
    if len(need) > args.max_tiles:
        sys.exit("too many tiles; raise --max-tiles or shrink the bbox")
    t0 = time.time()
    with cf.ThreadPoolExecutor(6) as ex:
        ok = sum(ex.map(tiles.download, sorted(need)))
    print(f"tiles downloaded {ok}/{len(need)} in {time.time() - t0:.0f}s")

    feats, meta = [], []
    for e in ways:
        r = way_features(tiles, e["geometry"])
        if not r:
            continue
        f, n = r
        t = e["tags"]
        length = sum(math.hypot((b["lon"] - a["lon"]) * M_LON, (b["lat"] - a["lat"]) * M_LAT) for a, b in zip(e["geometry"], e["geometry"][1:]))
        feats.append(f)
        meta.append({"id": e["id"], "highway": t["highway"], "name": t.get("name", ""), "surface": t.get("surface", ""), "tracktype": t.get("tracktype", ""),
                     "osm": osm_class(t), "len": round(length), "samples": n})
    x = np.array(feats)
    mu, sd = x.mean(axis=0), x.std(axis=0) + 1e-6
    xs = (x - mu) / sd
    labelled = [i for i, m in enumerate(meta) if m["osm"] and m["len"] >= 25]
    random.Random(7).shuffle(labelled)
    cut = int(len(labelled) * 0.7)
    train, test = labelled[:cut], labelled[cut:]
    ty = [meta[i]["osm"] for i in train]
    conf = collections.Counter()
    for i in test:
        p, _ = knn_predict(xs[train], ty, xs[i])
        conf[(meta[i]["osm"], p)] += 1
    print("\nhold-out confusion (rows = OSM label, cols = picture verdict), %d ways:" % len(test))
    print("%10s" % "", *["%8s" % c for c in CLASSES])
    tot_ok = 0
    for a in CLASSES:
        print("%10s" % a, *["%8d" % conf[(a, b)] for b in CLASSES], "  recall %.0f%%" % (100 * conf[(a, a)] / max(1, sum(conf[(a, b)] for b in CLASSES))))
        tot_ok += conf[(a, a)]
    print("overall accuracy %.1f%%" % (100 * tot_ok / max(1, len(test))))
    # confidence-gated accuracy
    for gate in (0.7, 0.85):
        n = ok_ = 0
        for i in test:
            p, c = knn_predict(xs[train], ty, xs[i])
            if c >= gate:
                n += 1
                ok_ += p == meta[i]["osm"]
        print("  confident (>=%.0f%% of neighbours): %d of %d ways, accuracy %.1f%%" % (gate * 100, n, len(test), 100 * ok_ / max(1, n)))

    # verdict for every way (train on all labelled ways; ways OSM labels get a cross-check verdict too)
    ally = [meta[i]["osm"] for i in labelled]
    hints = []
    for i, m in enumerate(meta):
        p, c = knn_predict(xs[labelled], ally, xs[i])
        m["img"], m["conf"] = p, round(c, 2)
        if m["osm"] is None and c >= 0.7:
            hints.append({"osmId": m["id"], "surface": p, "conf": m["conf"], "highway": m["highway"], "lenM": m["len"], "src": "image"})
    json.dump(meta, open(os.path.join(args.out, "ways_verdicts.json"), "w"), ensure_ascii=False)
    json.dump({"source": "Hessen DOP20 + OSM training labels", "hints": hints}, open(os.path.join(args.out, "surface_hints.json"), "w"), ensure_ascii=False)
    by = collections.defaultdict(lambda: collections.Counter())
    for m in meta:
        if m["osm"] is None:
            by[m["highway"]][m["img"] + ("*" if m["conf"] >= 0.7 else "")] += m["len"]
    print("\nways with NO usable OSM surface -> picture verdict, metres (* = confident):")
    for h, c in by.items():
        print(" ", h, {k: v for k, v in c.most_common()})
    print("hints written:", len(hints))


if __name__ == "__main__":
    main()
