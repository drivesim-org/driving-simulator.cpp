#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""
Bakes game-ready tree GLBs from Poly Haven's CC0 scanned/modelled plants (the "Full Poly Haven World" trees):

  - the opaque bark (trunk, branches) of the Poly Haven model, decimated in Blender (bark_blender.py) with the
    model's own bark textures (512 px);
  - the foliage as leaf cards: the model's real leaves/twigs (its geometry, colour and alpha maps) rendered from
    16 places of the crown into a 4 x 4 sprite atlas, and one crossed pair of cards per occupied cell of the
    crown, where the model's leaves are, each showing one of the sprites (alpha-tested, double sided);
  - shrubs that are leaf cards already (shrub_02) keep their geometry with colour + alpha in one RGBA texture.

Two levels: `<id>_lod0.glb` (desktop) and `<id>_lod1.glb` (phone), written to web/game_assets/ so the page, the
desktop packages and native runs (working directory = the repository) load them without any network.

  python3 tools/assets/polyhaven_trees/bake_trees.py SRC_DIR [OUT_DIR] [--only id,...]

SRC_DIR holds one folder per Poly Haven slug with the 1k glTF as Poly Haven serves it
(`<slug>/<slug>_1k.gltf`, `<slug>/<slug>.bin`, `<slug>/textures/...`) plus the alpha map of the foliage
(`textures/<slug>_<leaves>_alpha_1k.png`).  Blender is run as `blender` (or $BLENDER).
"""
import io
import json
import os
import struct
import subprocess
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from phgltf import Gltf, islands  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..'))

# id -> what is baked from which Poly Haven model
TREES = {
    'ph_tree_broadleaf': {
        'slug': 'tree_small_02', 'name': 'Tree Small 02', 'authors': 'Rico Cilliers',
        'nodes': [0], 'leaves': 'tree_small_02_leaves', 'alpha': 'tree_small_02_leaves_alpha_1k.png',
        'cards': [2600, 700], 'bark': [2600, 700], 'sprite_r': 0.22, 'card_scale': 1.9,
    },
    'ph_tree_conifer': {
        'slug': 'fir_sapling_medium', 'name': 'Fir Sapling Medium', 'authors': 'Rob Tuytel, Rico Cilliers',
        'nodes': [0], 'leaves': 'fir_sapling_medium_twigs', 'alpha': 'fir_sapling_medium_twigs_alpha_1k.png',
        'cards': [2400, 700], 'bark': [1500, 450], 'sprite_r': 0.3, 'card_scale': 1.9, 'sprite_cover': 0.2,
    },
    # (Poly Haven's shrubs are sparse ground cover; a hedge-like garden shrub is the dense crown of Tree Small 02
    #  set on the ground, its leaf cards from the model's own leaves)
    'ph_shrub': {
        'slug': 'tree_small_02', 'name': 'Tree Small 02 (crown as shrub)', 'authors': 'Rico Cilliers',
        'nodes': [0], 'leaves': 'tree_small_02_leaves', 'alpha': 'tree_small_02_leaves_alpha_1k.png',
        'crownOnly': True, 'cards': [1600, 500], 'sprite_r': 0.22, 'card_scale': 2.0,
    },
    # (kept for reference: shrub_02 as Poly Haven ships it, leaf cards already)
    'ph_shrub_02': {
        'slug': 'shrub_02', 'name': 'Shrub 02', 'authors': 'Rico Cilliers',
        'nodes': [0], 'cardsAlready': True, 'alpha': 'shrub_02_alpha_1k.png', 'optional': True,
    },
}

SPRITE = 256
ATLAS = 4


# ---------------------------------------------------------------------------------------------- the glTF in
def node_matrix(n):
    m = np.eye(4)
    if 'matrix' in n:
        return np.array(n['matrix'], dtype=np.float64).reshape(4, 4).T
    if 'scale' in n:
        m = np.diag(list(n['scale']) + [1.0]) @ m
    if 'rotation' in n:
        x, y, z, w = n['rotation']
        r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                      [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                      [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
        rm = np.eye(4)
        rm[:3, :3] = r
        m = rm @ m
    if 'translation' in n:
        t = np.eye(4)
        t[:3, 3] = n['translation']
        m = t @ m
    return m


def prims_of(g, nodes):
    """(material name, positions, normals, uv per texCoord, triangle indices) of the chosen nodes, transformed."""
    out = []
    j = g.j
    for ni in nodes:
        n = j['nodes'][ni]
        m = node_matrix(n)
        for p in j['meshes'][n['mesh']]['primitives']:
            mat = j['materials'][p['material']]['name']
            pos = g.acc(p['attributes']['POSITION']).astype(np.float64)
            nor = g.acc(p['attributes']['NORMAL']).astype(np.float64)
            pos = pos @ m[:3, :3].T + m[:3, 3]
            nor = nor @ m[:3, :3].T
            nor /= np.maximum(1e-9, np.linalg.norm(nor, axis=1, keepdims=True))
            uvs = [g.acc(p['attributes'][k]).astype(np.float64) for k in ('TEXCOORD_0', 'TEXCOORD_1') if k in p['attributes']]
            idx = g.acc(p['indices']).reshape(-1, 3).astype(np.int64)
            out.append((mat, pos, nor, uvs, idx))
    return out


def image_of(src, g, mat_name, slot='baseColorTexture'):
    j = g.j
    mat = next(m for m in j['materials'] if m['name'] == mat_name)
    tex = mat['pbrMetallicRoughness'][slot]
    uri = j['images'][j['textures'][tex['index']]['source']]['uri']
    return os.path.join(src, uri), tex


# ---------------------------------------------------------------------------------------------- the GLB out
class GlbWriter:
    def __init__(self):
        self.bin = bytearray()
        self.j = {'asset': {'version': '2.0', 'generator': 'DriveSim Poly Haven tree bake (tools/assets/polyhaven_trees)'},
                  'scene': 0, 'scenes': [{'nodes': [0]}], 'nodes': [], 'meshes': [], 'materials': [], 'textures': [],
                  'images': [], 'samplers': [{'magFilter': 9729, 'minFilter': 9987, 'wrapS': 10497, 'wrapT': 10497}],
                  'accessors': [], 'bufferViews': [], 'buffers': []}

    def view(self, data, target=None):
        while len(self.bin) % 4:
            self.bin.append(0)
        v = {'buffer': 0, 'byteOffset': len(self.bin), 'byteLength': len(data)}
        if target:
            v['target'] = target
        self.bin += data
        self.j['bufferViews'].append(v)
        return len(self.j['bufferViews']) - 1

    def accessor(self, arr, kind, target, minmax=False):
        arr = np.ascontiguousarray(arr)
        ctype = {np.dtype('float32'): 5126, np.dtype('uint32'): 5125, np.dtype('uint16'): 5123}[arr.dtype]
        a = {'bufferView': self.view(arr.tobytes(), target), 'componentType': ctype, 'count': int(arr.shape[0]), 'type': kind}
        if minmax:
            a['min'] = [float(x) for x in arr.min(0)]
            a['max'] = [float(x) for x in arr.max(0)]
        self.j['accessors'].append(a)
        return len(self.j['accessors']) - 1

    def image(self, data, mime, name):
        self.j['images'].append({'bufferView': self.view(data), 'mimeType': mime, 'name': name})
        self.j['textures'].append({'sampler': 0, 'source': len(self.j['images']) - 1})
        return len(self.j['textures']) - 1

    def material(self, name, tex, mask=False, double=True):
        m = {'name': name, 'doubleSided': double,
             'pbrMetallicRoughness': {'baseColorTexture': {'index': tex}, 'metallicFactor': 0.0, 'roughnessFactor': 0.9}}
        if mask:
            m['alphaMode'] = 'MASK'
            m['alphaCutoff'] = 0.5
        self.j['materials'].append(m)
        return len(self.j['materials']) - 1

    def write(self, path, prims, extras):
        mesh = {'name': 'tree', 'primitives': []}
        for pos, nor, uv, idx, mat in prims:
            pr = {'attributes': {'POSITION': self.accessor(pos.astype(np.float32), 'VEC3', 34962, True),
                                 'NORMAL': self.accessor(nor.astype(np.float32), 'VEC3', 34962),
                                 'TEXCOORD_0': self.accessor(uv.astype(np.float32), 'VEC2', 34962)},
                  'indices': self.accessor(idx.reshape(-1).astype(np.uint32 if len(pos) > 65535 else np.uint16), 'SCALAR', 34963),
                  'material': mat}
            mesh['primitives'].append(pr)
        self.j['meshes'].append(mesh)
        self.j['nodes'].append({'name': extras['id'], 'mesh': 0})
        self.j['asset']['copyright'] = f"{extras['name']} by {extras['authors']} (Poly Haven, CC0 1.0)"
        self.j['asset']['extras'] = extras
        self.j['buffers'].append({'byteLength': len(self.bin)})
        js = json.dumps(self.j, separators=(',', ':')).encode()
        while len(js) % 4:
            js += b' '
        while len(self.bin) % 4:
            self.bin.append(0)
        total = 12 + 8 + len(js) + 8 + len(self.bin)
        with open(path, 'wb') as f:
            f.write(struct.pack('<III', 0x46546C67, 2, total))
            f.write(struct.pack('<II', len(js), 0x4E4F534A) + js)
            f.write(struct.pack('<II', len(self.bin), 0x004E4942) + bytes(self.bin))


def jpeg(path, side, uv_scale=None):
    im = Image.open(path).convert('RGB').resize((side, side), Image.LANCZOS)
    b = io.BytesIO()
    im.save(b, 'JPEG', quality=86, optimize=True)
    return b.getvalue()


def png_rgba(arr):
    im = Image.fromarray(arr, 'RGBA')
    b = io.BytesIO()
    im.save(b, 'PNG', optimize=True)
    return b.getvalue()


def indexed(pos, nor, uv):
    """per-corner arrays -> shared vertices + indices"""
    key = np.concatenate([np.round(pos, 5), np.round(nor, 3), np.round(uv, 5)], axis=1)
    uniq, inv = np.unique(key, axis=0, return_inverse=True)
    inv = inv.reshape(-1)
    first = np.zeros(len(uniq), dtype=np.int64)
    first[inv[::-1]] = np.arange(len(inv))[::-1]
    return pos[first], nor[first], uv[first], inv.reshape(-1, 3)


# ---------------------------------------------------------------------------------------------- the bark
def bake_bark(src, slug, spec, g, work):
    """bark primitives -> Blender -> decimated per-corner arrays per level"""
    j = json.loads(json.dumps(g.j))
    for ni in spec['nodes']:
        mi = j['nodes'][ni]['mesh']
        j['meshes'][mi]['primitives'] = [p for p in j['meshes'][mi]['primitives'] if j['materials'][p['material']]['name'] != spec['leaves']]
    j['scenes'] = [{'nodes': spec['nodes']}]
    j['buffers'][0]['uri'] = os.path.abspath(os.path.join(src, slug + '.bin'))
    for im in j.get('images', []):
        im['uri'] = os.path.abspath(os.path.join(src, im['uri']))
    flt = os.path.join(work, slug + '_bark.gltf')
    json.dump(j, open(flt, 'w'))
    prefix = os.path.join(work, slug)
    blender = os.environ.get('BLENDER', 'blender')
    subprocess.run([blender, '-b', '--factory-startup', '-t', '2', '-P', os.path.join(HERE, 'bark_blender.py'), '--', flt, prefix,
                    str(spec['bark'][0]), str(spec['bark'][1])], check=True)
    levels = []
    for lod in (0, 1):
        parts = []
        for f in sorted(os.listdir(work)):
            if f.startswith(f'{slug}_lod{lod}_') and f.endswith('.npz'):
                d = np.load(os.path.join(work, f))
                parts.append((str(d['mat']), d['pos'].astype(np.float64), d['nor'].astype(np.float64),
                              [d[k].astype(np.float64) for k in ('uv0', 'uv1') if k in d]))
        levels.append(parts)
    return levels


def bark_uv(g, mat_name, uvs):
    """the UV set the material's colour texture reads, with its KHR_texture_transform baked in"""
    mat = next(m for m in g.j['materials'] if m['name'] == mat_name)
    tex = mat['pbrMetallicRoughness']['baseColorTexture']
    uv = uvs[min(tex.get('texCoord', 0), len(uvs) - 1)].copy()
    tt = tex.get('extensions', {}).get('KHR_texture_transform')
    if tt:
        sc = tt.get('scale', [1, 1])
        of = tt.get('offset', [0, 0])
        uv = uv * np.array(sc) + np.array(of)
    return uv


# ---------------------------------------------------------------------------------------------- the foliage
def sample(img, uv):
    h, w = img.shape[:2]
    x = np.clip((np.mod(uv[:, 0], 1.0) * w).astype(np.int64), 0, w - 1)
    y = np.clip((np.mod(uv[:, 1], 1.0) * h).astype(np.int64), 0, h - 1)
    return img[y, x]


def dilate(rgba, passes=24):
    """bleed the colour of covered texels into the transparent ones (no dark fringes in the mipmaps)"""
    rgb = rgba[:, :, :3].astype(np.float32)
    cov = (rgba[:, :, 3] > 0).astype(np.float32)
    acc = rgb * cov[:, :, None]
    for _ in range(passes):
        s = np.zeros_like(acc)
        c = np.zeros_like(cov)
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (1, 1), (-1, 1), (1, -1)):
            s += np.roll(np.roll(acc, dy, 0), dx, 1)
            c += np.roll(np.roll(cov, dy, 0), dx, 1)
        fill = (cov == 0) & (c > 0)
        acc[fill] = s[fill] / c[fill][:, None]
        cov[fill] = 1
    out = rgba.copy()
    hole = rgba[:, :, 3] == 0
    out[:, :, :3][hole] = np.clip(acc[hole], 0, 255).astype(np.uint8)
    return out


def basis(w):
    w = w / np.linalg.norm(w)
    up = np.array([0.0, 1.0, 0.0])
    if abs(w @ up) > 0.95:
        up = np.array([1.0, 0.0, 0.0])
    u = np.cross(up, w)
    u /= np.linalg.norm(u)
    v = np.cross(w, u)
    return u, v, w


def render_sprite(tri_pos, tri_uv, tri_nor, centre, w, radius, diff, alpha, rng):
    """the leaves of one place of the crown seen along w, orthographic, into SPRITE x SPRITE RGBA"""
    u, v, w = basis(w)
    px = 2 * radius / SPRITE
    # (each triangle sampled densely enough for its own size: buckets of the same subdivision)
    edge = np.max(np.linalg.norm(tri_pos[:, [1, 2, 0]] - tri_pos, axis=2), axis=1)
    nt = np.clip(np.ceil(edge / (px * 0.6)), 1, 48).astype(np.int64)
    P, U, NN = [], [], []
    for n in np.unique(nt):
        sel = nt == n
        a, b = np.meshgrid(np.arange(n + 1), np.arange(n + 1))
        keep = a + b <= n
        ba = np.stack([a[keep], b[keep]], 1) / n
        bc = np.concatenate([1 - ba.sum(1, keepdims=True), ba], 1)  # (k, 3)
        P.append(np.einsum('kc,tcd->tkd', bc, tri_pos[sel]).reshape(-1, 3))
        U.append(np.einsum('kc,tcd->tkd', bc, tri_uv[sel]).reshape(-1, 2))
        NN.append(np.repeat(tri_nor[sel], len(bc), axis=0))
    pts, uvs, nor = np.concatenate(P), np.concatenate(U), np.concatenate(NN)
    rel = pts - centre
    x = ((rel @ u) / (2 * radius) + 0.5) * SPRITE
    y = (0.5 - (rel @ v) / (2 * radius)) * SPRITE
    d = rel @ w
    ok = (x >= 0) & (x < SPRITE) & (y >= 0) & (y < SPRITE)
    al = sample(alpha, uvs)
    ok &= al > 200  # (not the leaf's dark rim against the texture's black ground)
    x, y, d, uvs, nor = x[ok].astype(np.int64), y[ok].astype(np.int64), d[ok], uvs[ok], nor[ok]
    col = sample(diff, uvs).astype(np.float32)
    # depth shading (leaves at the back of the cluster darker) and the leaf's turn towards the viewer
    dn = np.clip((d - d.min()) / max(1e-6, d.max() - d.min()), 0, 1) if len(d) else d
    shade = (0.74 + 0.26 * dn) * (0.86 + 0.14 * np.abs(nor @ w))
    col = np.clip(col * shade[:, None] * 1.32, 0, 255)
    order = np.argsort(d)
    out = np.zeros((SPRITE, SPRITE, 4), dtype=np.uint8)
    out[y[order], x[order], :3] = col[order].astype(np.uint8)
    out[y[order], x[order], 3] = 255
    # close single-texel pin holes of the splatting
    a3 = out[:, :, 3] > 0
    nb = sum(np.roll(np.roll(a3, dy, 0), dx, 1).astype(np.int32) for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)))
    hole = (~a3) & (nb >= 3)
    if hole.any():
        rgb = out[:, :, :3].astype(np.int32)
        s = sum(np.roll(np.roll(rgb * a3[:, :, None], dy, 0), dx, 1) for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)))
        out[:, :, :3][hole] = (s[hole] / nb[hole][:, None]).astype(np.uint8)
        out[:, :, 3][hole] = 255
    return out


def bake_foliage(src, spec, g, prims, rng):
    leaf = [p for p in prims if p[0] == spec['leaves']]
    pos = np.concatenate([p[1] for p in leaf])
    nor = np.concatenate([p[2] for p in leaf])
    uv = np.concatenate([p[3][0] for p in leaf])
    off = np.cumsum([0] + [len(p[1]) for p in leaf])[:-1]
    idx = np.concatenate([p[4] + o for p, o in zip(leaf, off)])
    lab = islands(idx, len(pos))
    k = lab.max() + 1
    tl = lab[idx[:, 0]]
    tri_pos, tri_uv = pos[idx], uv[idx]
    fn = np.cross(tri_pos[:, 1] - tri_pos[:, 0], tri_pos[:, 2] - tri_pos[:, 0])
    area = np.linalg.norm(fn, axis=1)
    fn /= np.maximum(1e-12, area[:, None])
    cnt = np.bincount(lab, minlength=k).astype(np.float64)
    lc = np.zeros((k, 3))
    np.add.at(lc, lab, pos)
    lc /= cnt[:, None]
    ln = np.zeros((k, 3))
    np.add.at(ln, tl, fn * area[:, None])
    ln /= np.maximum(1e-12, np.linalg.norm(ln, axis=1, keepdims=True))
    diff_path, _ = image_of(src, g, spec['leaves'])
    diff = np.asarray(Image.open(diff_path).convert('RGB'))
    alpha = np.asarray(Image.open(os.path.join(src, 'textures', spec['alpha'])).convert('L'))
    # the crown's axis: leaves face outwards from it
    axis = np.array([np.median(lc[:, 0]), 0, np.median(lc[:, 2])])
    out_dir = lc - axis
    out_dir[:, 1] *= 0.35
    out_dir /= np.maximum(1e-9, np.linalg.norm(out_dir, axis=1, keepdims=True))
    ln *= np.sign(np.sum(ln * out_dir, axis=1, keepdims=True) + 1e-9)
    print(f'  foliage: {k} leaves, {len(idx)} triangles')
    # --- 16 sprites from 16 places of the crown (leaves within the sprite's radius) ---
    R = spec['sprite_r']
    atlas = np.zeros((SPRITE * ATLAS, SPRITE * ATLAS, 4), dtype=np.uint8)
    from_cells = {}
    grid = np.floor(lc / R).astype(np.int64)
    for i, gk in enumerate(map(tuple, grid)):
        from_cells.setdefault(gk, []).append(i)
    dens = np.array([len(from_cells[tuple(c)]) for c in grid])
    cand = np.where(dens >= np.percentile(dens, 55))[0]
    picks = rng.choice(cand, size=min(len(cand), ATLAS * ATLAS * 8), replace=False)
    made = 0
    for s in picks:
        if made >= ATLAS * ATLAS:
            break
        c = lc[s]
        near = np.where(np.linalg.norm(lc - c, axis=1) < R * 0.78)[0]
        if len(near) < 4:
            continue
        w = ln[near].sum(0)
        w = 0.6 * w / max(1e-9, np.linalg.norm(w)) + 0.4 * out_dir[s]
        tris = np.isin(tl, near)
        spr = render_sprite(tri_pos[tris], tri_uv[tris], fn[tris], c, w, R, diff, alpha, rng)
        cover = (spr[:, :, 3] > 0).mean()
        if cover < spec.get('sprite_cover', 0.3):
            continue
        r0, c0 = divmod(made, ATLAS)
        atlas[r0 * SPRITE:(r0 + 1) * SPRITE, c0 * SPRITE:(c0 + 1) * SPRITE] = spr
        made += 1
    if made < ATLAS * ATLAS:
        raise SystemExit(f'only {made} sprites')
    atlas = dilate(atlas)
    # --- the cards per level: one crossed pair per occupied cell, the cell chosen so the level's count fits ---
    levels = []
    for target in spec['cards']:
        lo, hi = 0.05, 2.0
        for _ in range(30):
            cs = (lo + hi) / 2
            cells = np.unique(np.floor(lc / cs).astype(np.int64), axis=0)
            if len(cells) * 2 > target:
                lo = cs
            else:
                hi = cs
        cs = hi
        key = np.floor(lc / cs).astype(np.int64)
        uk, inv = np.unique(key, axis=0, return_inverse=True)
        inv = inv.reshape(-1)
        nc = len(uk)
        cc = np.zeros((nc, 3))
        np.add.at(cc, inv, lc)
        n_in = np.bincount(inv, minlength=nc).astype(np.float64)
        cc /= n_in[:, None]
        cn = np.zeros((nc, 3))
        np.add.at(cn, inv, ln)
        cn /= np.maximum(1e-9, np.linalg.norm(cn, axis=1, keepdims=True))
        co = cc - axis
        co[:, 1] *= 0.35
        co /= np.maximum(1e-9, np.linalg.norm(co, axis=1, keepdims=True))
        # sparse cells get smaller cards; the card covers the cell and overlaps its neighbours
        size = cs * spec['card_scale'] * np.clip(np.sqrt(n_in / np.median(n_in)), 0.55, 1.25)
        P, N, T, I = [], [], [], []
        for ci in range(nc):
            w0 = 0.55 * cn[ci] + 0.45 * co[ci]
            u, v, w = basis(w0)
            ang = rng.uniform(-0.6, 0.6)
            u, v = u * np.cos(ang) + v * np.sin(ang), -u * np.sin(ang) + v * np.cos(ang)
            for q in range(2):
                if q == 1:  # the crossing card: turned 90 degrees round the card's up
                    u, w = w, -u
                tile = rng.integers(ATLAS * ATLAS)
                r0, c0 = divmod(int(tile), ATLAS)
                inset = 1.5 / (SPRITE * ATLAS)
                u0, v0 = c0 / ATLAS + inset, r0 / ATLAS + inset
                u1, v1 = (c0 + 1) / ATLAS - inset, (r0 + 1) / ATLAS - inset
                h = size[ci] / 2
                base = len(P)
                for sx, sy, tu, tv in ((-1, 1, u0, v0), (1, 1, u1, v0), (1, -1, u1, v1), (-1, -1, u0, v1)):
                    P.append(cc[ci] + u * sx * h + v * sy * h)
                    nrm = 0.5 * w + 0.5 * co[ci] + np.array([0, 0.25, 0])
                    N.append(nrm / np.linalg.norm(nrm))
                    T.append((tu, tv))
                # both faces with the same (outward) normal, the material single sided: a double sided material
                # would turn the normal round on the back face and the crown's far side would go black
                I += [(base, base + 1, base + 2), (base, base + 2, base + 3), (base, base + 2, base + 1), (base, base + 3, base + 2)]
        levels.append((np.array(P), np.array(N), np.array(T), np.array(I, dtype=np.int64)))
        print(f'  cards: cell {cs:.3f} m, {nc} cells, {len(I)} triangles')
    return atlas, levels


def bake_shrub(src, spec, g, prims):
    """a shrub of leaf cards already: its geometry kept, its colour and alpha maps in one RGBA texture"""
    pos = np.concatenate([p[1] for p in prims])
    nor = np.concatenate([p[2] for p in prims])
    uv = np.concatenate([p[3][0] for p in prims])
    off = np.cumsum([0] + [len(p[1]) for p in prims])[:-1]
    idx = np.concatenate([p[4] + o for p, o in zip(prims, off)])
    # side by side as Poly Haven lays them out: put together round one root, on the ground
    pos -= np.array([np.mean(pos[:, 0]), pos[:, 1].min(), np.mean(pos[:, 2])])
    diff_path, _ = image_of(src, g, prims[0][0])
    rgb = np.asarray(Image.open(diff_path).convert('RGB'))
    al = np.asarray(Image.open(os.path.join(src, 'textures', spec['alpha'])).convert('L'))
    rgba = np.dstack([rgb, al]).astype(np.uint8)
    rgba[:, :, 3] = np.where(rgba[:, :, 3] > 127, 255, 0)
    return pos, nor, uv, idx, dilate(rgba)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    only = None
    if '--only' in sys.argv:
        only = set(sys.argv[sys.argv.index('--only') + 1].split(','))
        args = [a for a in args if a != sys.argv[sys.argv.index('--only') + 1]]
    srcdir = args[0]
    outdir = args[1] if len(args) > 1 else os.path.join(REPO, 'web', 'game_assets')
    os.makedirs(outdir, exist_ok=True)
    work = os.path.join(srcdir, '_work')
    os.makedirs(work, exist_ok=True)
    for tid, spec in TREES.items():
        if (only and tid not in only) or (not only and spec.get('optional')):
            continue
        slug = spec['slug']
        src = os.path.join(srcdir, slug)
        print(f'== {tid} from Poly Haven {slug}')
        g = Gltf(os.path.join(src, f'{slug}_1k.gltf'), os.path.join(src, f'{slug}.bin'))
        prims = prims_of(g, spec['nodes'])
        rng = np.random.default_rng(26)
        extras = {'id': tid, 'source': f'https://polyhaven.com/a/{slug}', 'name': spec['name'], 'authors': spec['authors'],
                  'licence': 'CC0-1.0', 'bake': 'decimated bark + leaf cards rendered from the model (tools/assets/polyhaven_trees)'}
        if spec.get('cardsAlready'):
            pos, nor, uv, idx, rgba = bake_shrub(src, spec, g, prims)
            for lod, side in ((0, 1024), (1, 512)):
                w = GlbWriter()
                im = Image.fromarray(rgba, 'RGBA').resize((side, side), Image.LANCZOS)
                arr = np.asarray(im).copy()
                arr[:, :, 3] = np.where(arr[:, :, 3] > 127, 255, 0)
                mat = w.material('Foliage', w.image(png_rgba(arr), 'image/png', f'{slug}_foliage'), mask=True)
                w.write(os.path.join(outdir, f'{tid}_lod{lod}.glb'), [(pos, nor, uv, idx, mat)], extras)
                print(f'  {tid}_lod{lod}.glb: {len(idx)} triangles, {os.path.getsize(os.path.join(outdir, f"{tid}_lod{lod}.glb")) // 1024} KB')
            continue
        if spec.get('crownOnly'):
            # the crown alone, set down on the ground (a little sunk so no gap shows under it)
            lp = [p for p in prims if p[0] == spec['leaves']]
            y0 = min(p[1][:, 1].min() for p in lp)
            prims = [(m, pos - np.array([0, y0 + 0.15, 0]), nor, uvs, idx) for (m, pos, nor, uvs, idx) in lp]
            bark = [[], []]
        else:
            bark = bake_bark(src, slug, spec, g, work)
        atlas, cards = bake_foliage(src, spec, g, prims, rng)
        for lod in (0, 1):
            w = GlbWriter()
            side = 512 if lod == 0 else 256
            out = []
            tex_of = {}
            for mat_name, pos, nor, uvs in bark[lod]:
                if mat_name not in tex_of:
                    path, _ = image_of(src, g, mat_name)
                    tex_of[mat_name] = w.material(mat_name.replace(slug + '_', 'Bark_'), w.image(jpeg(path, side), 'image/jpeg', os.path.basename(path)))
                p, n, t, i = indexed(pos, nor, bark_uv(g, mat_name, uvs))
                out.append((p, n, t, i, tex_of[mat_name]))
            asz = SPRITE * ATLAS if lod == 0 else SPRITE * ATLAS // 2
            arr = np.asarray(Image.fromarray(atlas, 'RGBA').resize((asz, asz), Image.LANCZOS)).copy()
            arr[:, :, 3] = np.where(arr[:, :, 3] > 110, 255, 0)
            fmat = w.material('Foliage', w.image(png_rgba(arr), 'image/png', f'{slug}_leaf_cards'), mask=True, double=False)
            P, N, T, I = cards[lod]
            out.append((P, N, T, I, fmat))
            path = os.path.join(outdir, f'{tid}_lod{lod}.glb')
            w.write(path, out, extras)
            tris = sum(len(o[3]) for o in out)
            print(f'  {tid}_lod{lod}.glb: {tris} triangles, {os.path.getsize(path) // 1024} KB')
        Image.fromarray(atlas, 'RGBA').save(os.path.join(work, f'{tid}_atlas.png'))


if __name__ == '__main__':
    main()
