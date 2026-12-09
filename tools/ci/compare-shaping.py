#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""
Is the native page's text shaped and ordered as a browser's is?  (2.5, lane y – CI: .github/workflows/build.yml;
docs/SDL.md "The page without a browser".)  tests/pageview_test.cpp, given a folder, paints the game's titles in
Arabic, Persian, Urdu, Hindi and Bengali (white on black, 44 px a line) into shaping.png and writes the same page
for a browser into shaping.html (the same fonts, the bundled Noto, by @font-face).  Headless Chromium's picture of
that page is the reference:

    tools/ci/compare-shaping.py shaping.png chromium.png [--json out.json]

Line by line (10 lines of 44 px), each piece of our writing (a run of columns with ink: a word, a few letters) is
looked for in the reference where it fits best (up to 12 px sideways – a browser rounds its advances, the lines'
ends drift a little – and 6 px up or down: its baseline comes from the font's metrics, here from the size), both
blurred a little (a browser draws text a little heavier), and how alike they are is their normalised
cross-correlation.  Measured on the development tablet (2026-12-09, Chrome for Testing 159, headless shell): the same glyphs
0.93–0.96 a line, no piece below 0.86; the same picture with each piece mirrored (its letters in the wrong order)
0.53–0.69, pieces down to 0.35.  Fails (exit 1) when a line is below 0.85 or a piece below 0.7, or its ink starts or
ends further from the reference's than 4 px and 3 % of its length.

Only the standard library (zlib): read_png of check-shot.py.
"""
import importlib.util
import json
import os
import sys

sys.dont_write_bytecode = True

LINES, LINE_H = 10, 44
MIN_ALIKE, MIN_PIECE, MAX_EDGE = 0.85, 0.7, 4
SHIFT_X, SHIFT_Y = 12, 6


def load(path):
    spec = importlib.util.spec_from_file_location("check_shot", os.path.join(os.path.dirname(os.path.abspath(__file__)), "check-shot.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    w, h, pixel = mod.read_png(path)
    return w, h, [[sum(pixel(x, y)) // 3 for x in range(w)] for y in range(h)]


def ink_edges(g, y0, y1, w):
    left, right = w, -1
    for y in range(max(0, y0), min(len(g), y1)):
        row = g[y]
        for x in range(w):
            if row[x] > 128:
                left = min(left, x)
                right = max(right, x)
    return left, right


def segments(g, y0, y1, w, gap=3):
    """the pieces of writing along a line: runs of columns with ink, gaps narrower than `gap` closed"""
    cols = [any(g[y][x] > 100 for y in range(y0, y1)) for x in range(w)]
    segs, x = [], 0
    while x < w:
        if not cols[x]:
            x += 1
            continue
        a = x
        while x < w and (cols[x] or any(cols[x:x + gap])):
            x += 1
        segs.append((a, x))
    return segs


def blurred(g, w, h):
    """a 3 × 3 box blur: the strokes' weight and antialiasing (a browser's text is drawn a little heavier) matter less"""
    out = [[0] * w for _ in range(h)]
    for y in range(h):
        rows = [g[yy] for yy in (y - 1, y, y + 1) if 0 <= yy < h]
        orow = out[y]
        for x in range(w):
            s = n = 0
            for r in rows:
                for xx in (x - 1, x, x + 1):
                    if 0 <= xx < w:
                        s += r[xx]
                        n += 1
            orow[x] = s / n
    return out


def compare_piece(ours, ref, x0, x1, y0, y1, w, h):
    """how alike our piece [x0, x1) × [y0, y1) and the reference are where it fits best: the normalised cross-correlation
    (1: the same shapes; unjoined letters, another order, a vowel sign elsewhere: far less)"""
    a = [ours[y][x] for y in range(y0, y1) for x in range(x0, x1)]
    n = len(a)
    ma = sum(a) / n
    da = [v - ma for v in a]
    sa = sum(v * v for v in da) ** 0.5 or 1
    best = None
    for dy in range(-SHIFT_Y, SHIFT_Y + 1):
        for dx in range(-SHIFT_X, SHIFT_X + 1):
            b = []
            for y in range(y0, y1):
                ry = y + dy
                if not 0 <= ry < h:
                    b.extend([0] * (x1 - x0))
                    continue
                rrow = ref[ry]
                b.extend(rrow[x + dx] if 0 <= x + dx < w else 0 for x in range(x0, x1))
            mb = sum(b) / n
            sb = sum((v - mb) ** 2 for v in b) ** 0.5 or 1
            c = sum(da[k] * (b[k] - mb) for k in range(n)) / (sa * sb)
            if best is None or c > best[0]:
                best = (c, dx, dy)
    return best[0], best[1], best[2], sum(a)


def main():
    args = sys.argv[1:]
    out_json = None
    if "--json" in args:
        i = args.index("--json")
        out_json = args[i + 1]
        del args[i:i + 2]
    ours_path, ref_path = args
    w, h, ours = load(ours_path)
    rw, rh, ref = load(ref_path)
    w, h = min(w, rw), min(h, rh)
    ours_b, ref_b = blurred(ours, w, h), blurred(ref, w, h)
    results, ok = [], True
    for i in range(LINES):
        y0, y1 = i * LINE_H, (i + 1) * LINE_H
        if y1 > h:
            break
        ol, orr = ink_edges(ours, y0, y1, w)
        rl, rr = ink_edges(ref, y0, y1, w)
        pieces = []
        total_d = total_ink = 0.0
        worst = 0.0
        worst = 1.0
        for a, b in segments(ours, y0 + 2, y1 - 2, w):
            if b - a < 3:
                continue
            alike, dx, dy, ink = compare_piece(ours_b, ref_b, max(0, a - 1), min(w, b + 1), y0 + 2, y1 - 2, w, h)
            pieces.append({"x": [a, b], "alike": round(alike, 3), "shift": [dx, dy]})
            total_d += alike * ink
            total_ink += ink
            worst = min(worst, alike)
        alike = total_d / (total_ink or 1)
        edge = max(abs(ol - rl), abs(orr - rr))
        max_edge = MAX_EDGE + 0.03 * max(0, rr - rl)
        good = bool(pieces) and alike >= MIN_ALIKE and worst >= MIN_PIECE and edge <= max_edge and orr > ol
        ok = ok and good
        results.append({"line": i, "alike": round(alike, 3), "worst": round(worst, 3), "ink": [ol, orr], "reference": [rl, rr], "pieces": pieces, "ok": good})
        print(f"compare-shaping: line {i}: {len(pieces)} pieces alike {alike:.3f} (the least {worst:.3f}), ink {ol}…{orr}, reference {rl}…{rr}"
              + ("" if good else "  – FAILED"))
    if out_json:
        with open(out_json, "w") as f:
            json.dump({"ok": ok, "lines": results}, f, indent=1)
    print("compare-shaping: " + ("passed" if ok else "FAILED"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
