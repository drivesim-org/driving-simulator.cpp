# SPDX-License-Identifier: AGPL-3.0-only
"""Shared glTF helpers for the Poly Haven tree bake (numpy only)."""
import json
import numpy as np


class Gltf:
    def __init__(self, path, binpath):
        self.j = json.load(open(path))
        self.b = open(binpath, 'rb').read()

    def acc(self, i):
        j = self.j
        a = j['accessors'][i]
        bv = j['bufferViews'][a['bufferView']]
        n = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}[a['type']]
        dt = {5126: np.float32, 5125: np.uint32, 5123: np.uint16, 5121: np.uint8}[a['componentType']]
        off = bv.get('byteOffset', 0) + a.get('byteOffset', 0)
        arr = np.frombuffer(self.b, dt, a['count'] * n, off)
        return arr.reshape(-1, n) if n > 1 else arr


def islands(idx, nverts):
    """Connected components of a triangle list by shared vertices: label per vertex."""
    lab = np.arange(nverts, dtype=np.int64)
    e0 = np.concatenate([idx[:, 0], idx[:, 1], idx[:, 2]]).astype(np.int64)
    e1 = np.concatenate([idx[:, 1], idx[:, 2], idx[:, 0]]).astype(np.int64)
    while True:
        m = np.minimum(lab[e0], lab[e1])
        new = lab.copy()
        np.minimum.at(new, e0, m)
        np.minimum.at(new, e1, m)
        new = new[new]  # pointer jumping
        new = new[new]
        if np.array_equal(new, lab):
            break
        lab = new
    _, lab = np.unique(lab, return_inverse=True)
    return lab
