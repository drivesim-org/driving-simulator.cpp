#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""
Does a screenshot of the game show the drive?  (CI: the desktop apps' --shot, the Android emulator's
screencap – docs/SDL.md.)  Fails (exit 1) unless the picture

  * has many distinct colours (a 3D world, not a black, empty or one-colour window),
  * differs between the sky (the top) and the ground (the lower middle),
  * has the HUD painted over it: the street-name block top left – a dark panel with light writing,
    or the instructor's notice in its place (a yellow or red panel with dark writing), which neither
    the sky nor the ground there have – and the speed's white figures in the strip at the bottom.

With --menu (2.4, the native menus) it asks instead whether a menu is painted: the picture is not
empty, and it holds the interface – light writing on dark panels (> 3 % dark, > 0.1 % light pixels);
--differs OTHER.png: and it is not the other picture (the menu is over the drive, not the drive alone).
With --editor (2.5, the world editor in the apps): as --menu, and the 3D world is seen beside the panels (many colours).

Only the standard library (zlib): PNGs of 8 bits a channel, grey/RGB/RGBA, not interlaced – what
libpng (fahrsim-sdl --shot) and Android's screencap write.

    tools/ci/check-shot.py shot.png [--menu | --editor] [--differs other.png] [--json out.json]
"""
import json
import struct
import sys
import zlib


def read_png(path):
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos, idat, width = 8, b"", 0
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if kind == b"IHDR":
            width, height, depth, colour, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or interlace or colour not in (0, 2, 4, 6):
                raise ValueError(f"PNG kind not read here (depth {depth}, colour {colour}, interlace {interlace})")
            channels = {0: 1, 2: 3, 4: 2, 6: 4}[colour]
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break
    raw = zlib.decompress(idat)
    stride = width * channels
    rows, prev = [], bytearray(stride)
    i = 0
    for _ in range(height):
        f = raw[i]
        line = bytearray(raw[i + 1:i + 1 + stride])
        i += 1 + stride
        if f == 1:
            for x in range(channels, stride):
                line[x] = (line[x] + line[x - channels]) & 255
        elif f == 2:
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 255
        elif f == 3:
            for x in range(stride):
                left = line[x - channels] if x >= channels else 0
                line[x] = (line[x] + ((left + prev[x]) >> 1)) & 255
        elif f == 4:
            for x in range(stride):
                a = line[x - channels] if x >= channels else 0
                b = prev[x]
                c = prev[x - channels] if x >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        rows.append(line)
        prev = line

    def pixel(x, y):
        r = rows[y]
        o = x * channels
        if channels < 3:
            return (r[o], r[o], r[o])
        return (r[o], r[o + 1], r[o + 2])

    return width, height, pixel


def main():
    path = sys.argv[1]
    out = sys.argv[sys.argv.index("--json") + 1] if "--json" in sys.argv else None
    w, h, px = read_png(path)
    step = max(1, min(w, h) // 360)   # (about 360 samples across the short side)

    def region(x0, y0, x1, y1):
        return [px(x, y) for y in range(int(y0 * h), int(y1 * h), step) for x in range(int(x0 * w), int(x1 * w), step)]

    def mean(ps):
        return tuple(sum(p[i] for p in ps) / max(1, len(ps)) for i in range(3))

    every = region(0, 0, 1, 1)
    colours = {}
    for p in every:
        q = (p[0] >> 3, p[1] >> 3, p[2] >> 3)
        colours[q] = colours.get(q, 0) + 1
    distinct = len(colours)
    commonest = max(colours.values()) / len(every)
    # the sky: the top band beside the HUD's blocks; the ground: the lower middle (above the bottom strip)
    sky = mean(region(0.40, 0.02, 0.60, 0.15))
    ground = mean(region(0.30, 0.62, 0.70, 0.78))
    apart = sum(abs(sky[i] - ground[i]) for i in range(3))
    # a horizon: the sharpest change from one row to the next between the two bands.  The sky and the ground
    # may be nearly the same colour – a grey winter's sky over snow, what the real weather of December brings
    # (render/season.h: the season follows the clock) – so the world counts as drawn also where the picture
    # changes sharply where it meets the sky.  A black, empty or one-colour window has no such row.
    xs = list(range(int(0.10 * w), max(int(0.10 * w) + 1, int(0.90 * w)), max(1, w // 120)))
    horizon, prev = 0.0, None
    for y in range(int(0.15 * h), int(0.62 * h)):
        cur = [px(x, y) for x in xs]
        if prev is not None:
            horizon = max(horizon, sum(abs(a - b) for p, q in zip(cur, prev) for a, b in zip(p, q)) / (len(cur) * 3))
        prev = cur
    # the street-name block top left: dark panel pixels and light writing in it
    corner = region(0.0, 0.0, 0.30, 0.22)
    dark = sum(1 for p in corner if max(p) < 90) / len(corner)
    light = sum(1 for p in corner if min(p) > 200) / len(corner)
    # (the notice: yellow, or red)
    notice = sum(1 for p in corner if (p[0] > 190 and p[1] > 140 and p[2] < 90) or (p[0] > 170 and p[1] < 90 and p[2] < 90)) / len(corner)
    strip = region(0.25, 0.84, 0.75, 0.99)
    figures = sum(1 for p in strip if min(p) > 200) / len(strip)
    street_block = (dark > 0.03 and light > 0.002) or (notice > 0.03 and dark > 0.003)

    if "--menu" in sys.argv or "--editor" in sys.argv:
        dark_all = sum(1 for p in every if max(p) < 90) / len(every)
        light_all = sum(1 for p in every if min(p) > 200) / len(every)
        checks = {
            "not empty (> 40 distinct colours, the commonest < 90 %)": distinct > 40 and commonest < 0.90,
            "the interface: light writing on dark panels": dark_all > 0.03 and light_all > 0.001,
        }
        if "--editor" in sys.argv:
            # (2.5, G5: the world editor's panels over the 3D world – the world still seen)
            checks["the 3D world beside the panels (> 150 distinct colours)"] = distinct > 150
        facts = {"picture": path, "size": [w, h], "distinct colours": distinct, "commonest colour share": round(commonest, 3),
                 "dark share": round(dark_all, 4), "light share": round(light_all, 4)}
        if "--differs" in sys.argv:
            ow, oh, opx = read_png(sys.argv[sys.argv.index("--differs") + 1])
            diff, n = 0.0, 0
            for y in range(0, min(h, oh), step * 2):
                for x in range(0, min(w, ow), step * 2):
                    a, b = px(x, y), opx(x, y)
                    diff += sum(abs(a[i] - b[i]) for i in range(3)) / 3
                    n += 1
            diff /= max(1, n)
            facts["mean difference to " + sys.argv[sys.argv.index("--differs") + 1]] = round(diff, 2)
            checks["not the other picture (mean difference > 6)"] = diff > 6
        facts["checks"] = checks
        print(json.dumps(facts, indent=1, ensure_ascii=False))
        if out:
            with open(out, "w") as f:
                json.dump(facts, f, indent=1, ensure_ascii=False)
        failed = [name for name, ok in checks.items() if not ok]
        for name in failed:
            print(f"check-shot: FAILED – {name}", file=sys.stderr)
        return 1 if failed else 0

    checks = {
        "many colours (> 150 distinct, the commonest < 70 %)": distinct > 150 and commonest < 0.70,
        "sky and ground differ (> 60) or a horizon between them": apart > 60 or horizon > 15,
        "the HUD: the street block (or the notice) top left, the speed's figures at the bottom": street_block and figures > 0.001,
    }
    facts = {
        "picture": path, "size": [w, h], "distinct colours": distinct, "commonest colour share": round(commonest, 3),
        "sky": [round(v) for v in sky], "ground": [round(v) for v in ground], "sky-ground difference": round(apart),
        "horizon": round(horizon, 1),
        "corner dark share": round(dark, 4), "corner light share": round(light, 4), "corner notice share": round(notice, 4),
        "bottom strip white share": round(figures, 4),
        "checks": checks,
    }
    print(json.dumps(facts, indent=1, ensure_ascii=False))
    if out:
        with open(out, "w") as f:
            json.dump(facts, f, indent=1, ensure_ascii=False)
    failed = [name for name, ok in checks.items() if not ok]
    for name in failed:
        print(f"check-shot: FAILED – {name}", file=sys.stderr)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
