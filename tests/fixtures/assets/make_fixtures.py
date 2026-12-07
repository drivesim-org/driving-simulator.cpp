# SPDX-License-Identifier: CC0-1.0
# (the fixtures it writes are own work, CC0-1.0: python3 tests/fixtures/assets/make_fixtures.py tests/fixtures/assets)
# Writes the editor's asset fixtures (CC0-1.0, own work): a crate as .glb and as .gltf + .bin + .png, and a 4x4 texture.
import json, struct, zlib, sys, os
out = sys.argv[1]
def png(w, h, rgb):
    raw = b''.join(b'\x00' + bytes(rgb(x, y) for x in range(w) for _ in ()) for y in range(h))
    rows = b''
    for y in range(h):
        rows += b'\x00' + b''.join(bytes(rgb(x, y)) for x in range(w))
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b'')
tex = png(2, 2, lambda x, y: (200, 120, 40) if (x + y) % 2 == 0 else (120, 70, 20))
nrm = png(1, 1, lambda x, y: (128, 128, 255))
brick = png(4, 4, lambda x, y: (170, 60, 40) if y % 2 == 0 or x != 1 else (210, 210, 200))
# a box 1 x 1 x 1 from y 0 to 1, 24 vertices (flat faces with uv)
P, N, U, I = [], [], [], []
faces = [((1,0,0),(0,0,-1),(0,1,0)),((-1,0,0),(0,0,1),(0,1,0)),((0,1,0),(1,0,0),(0,0,-1)),((0,-1,0),(1,0,0),(0,0,1)),((0,0,1),(1,0,0),(0,1,0)),((0,0,-1),(-1,0,0),(0,1,0))]
for n, u, v in faces:
    base = len(P) // 3
    for (a, b) in [(-1,-1),(1,-1),(1,1),(-1,1)]:
        p = [n[k]*0.5 + u[k]*0.5*a + v[k]*0.5*b for k in range(3)]
        p[1] += 0.5
        P += p; N += list(n); U += [(a+1)/2, 1-(b+1)/2]
    I += [base, base+1, base+2, base, base+2, base+3]
pos = struct.pack('<%df' % len(P), *P); nor = struct.pack('<%df' % len(N), *N); uv = struct.pack('<%df' % len(U), *U); idx = struct.pack('<%dH' % len(I), *I)
idx += b'\x00\x00' * ((4 - len(idx) % 4) % 4 // 2)
bin_ = pos + nor + uv + idx
o1, o2, o3, o4 = 0, len(pos), len(pos)+len(nor), len(pos)+len(nor)+len(uv)
def doc(images):
    return {
      "asset": {"version": "2.0", "generator": "DriveSim test fixture", "copyright": "CC0-1.0, own work (DriveSim: Your Streets tests)"},
      "scene": 0, "scenes": [{"nodes": [0]}],
      # the crate (0) and a lid on top of it (1): moved up 1 m, turned 90 degrees round y, half as high
      "nodes": [{"name": "crate", "mesh": 0, "children": [1]}, {"name": "lid", "mesh": 0, "translation": [0, 1, 0], "rotation": [0, 0.7071068, 0, 0.7071068], "scale": [1, 0.5, 1]}],
      "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
      "materials": [{"name": "wood", "pbrMetallicRoughness": {"baseColorFactor": [1, 0.9, 0.8, 1], "baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.8}, "normalTexture": {"index": 1}}],
      "textures": [{"source": 0}, {"source": 1}],
      "images": images,
      "accessors": [
        {"bufferView": 0, "componentType": 5126, "count": 24, "type": "VEC3", "min": [-0.5, 0, -0.5], "max": [0.5, 1, 0.5]},
        {"bufferView": 1, "componentType": 5126, "count": 24, "type": "VEC3"},
        {"bufferView": 2, "componentType": 5126, "count": 24, "type": "VEC2"},
        {"bufferView": 3, "componentType": 5123, "count": 36, "type": "SCALAR"}],
      "bufferViews": [{"buffer": 0, "byteOffset": o1, "byteLength": len(pos)}, {"buffer": 0, "byteOffset": o2, "byteLength": len(nor)},
                      {"buffer": 0, "byteOffset": o3, "byteLength": len(uv)}, {"buffer": 0, "byteOffset": o4, "byteLength": len(I)*2}],
    }
# .gltf + files
d = doc([{"uri": "textures/crate_diff.png"}, {"uri": "textures/crate_nor.png"}])
d["buffers"] = [{"uri": "crate.bin", "byteLength": len(bin_)}]
open(os.path.join(out, 'crate.gltf'), 'w').write(json.dumps(d, indent=1))
open(os.path.join(out, 'crate.bin'), 'wb').write(bin_)
os.makedirs(os.path.join(out, 'textures'), exist_ok=True)
open(os.path.join(out, 'textures/crate_diff.png'), 'wb').write(tex)
open(os.path.join(out, 'textures/crate_nor.png'), 'wb').write(nrm)
# .glb
b = bin_
views = []
def add(data):
    global b
    while len(b) % 4: b += b'\x00'
    views.append({"buffer": 0, "byteOffset": len(b), "byteLength": len(data)}); b += data
d = doc([{"bufferView": 4, "mimeType": "image/png", "name": "crate_diff"}, {"bufferView": 5, "mimeType": "image/png", "name": "crate_nor"}])
add(tex); add(nrm)
d["bufferViews"] += views
while len(b) % 4: b += b'\x00'
d["buffers"] = [{"byteLength": len(b)}]
j = json.dumps(d, separators=(',', ':')).encode()
while len(j) % 4: j += b' '
glb = b'glTF' + struct.pack('<II', 2, 12 + 8 + len(j) + 8 + len(b)) + struct.pack('<II', len(j), 0x4E4F534A) + j + struct.pack('<II', len(b), 0x004E4942) + b
open(os.path.join(out, 'crate.glb'), 'wb').write(glb)
open(os.path.join(out, 'brick.png'), 'wb').write(brick)
