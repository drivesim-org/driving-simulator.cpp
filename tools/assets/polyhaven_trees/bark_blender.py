# SPDX-License-Identifier: AGPL-3.0-only
"""Blender (background) step of the Poly Haven tree bake: decimates the opaque bark meshes of a Poly Haven
glTF (leaves already stripped by bake_trees.py) to the requested triangle targets and writes them as numpy
arrays in glTF space (Y up) for bake_trees.py to compose the game GLB.

  blender -b -P bark_blender.py -- in.gltf out_prefix target_lod0 target_lod1
"""
import sys

import bpy
import numpy as np

argv = sys.argv[sys.argv.index('--') + 1:]
src, prefix = argv[0], argv[1]
targets = [int(argv[2]), int(argv[3])]

bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=src)
# (the importer brings every node of the file; only the chosen scene's are in the view layer)
for o in list(bpy.data.objects):
    if o.name not in bpy.context.view_layer.objects:
        bpy.data.objects.remove(o)
objs = [o for o in bpy.context.view_layer.objects if o.type == 'MESH']
# apply the node transforms (the variant's offset) and join everything per material
for o in objs:
    o.select_set(True)
bpy.context.view_layer.objects.active = objs[0]
bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
if len(objs) > 1:
    bpy.ops.object.join()
obj = bpy.context.view_layer.objects.active
bpy.ops.object.mode_set(mode='EDIT')
bpy.ops.mesh.select_all(action='SELECT')
bpy.ops.mesh.separate(type='MATERIAL')
bpy.ops.object.mode_set(mode='OBJECT')
parts = [o for o in bpy.context.view_layer.objects if o.type == 'MESH']
total = sum(len(o.data.polygons) for o in parts)


def export(o, ratio, lod):
    o2 = o.copy()
    o2.data = o.data.copy()
    bpy.context.scene.collection.objects.link(o2)
    tri = o2.modifiers.new('tri', 'TRIANGULATE')
    if ratio < 1.0:
        dec = o2.modifiers.new('dec', 'DECIMATE')
        dec.decimate_type = 'COLLAPSE'
        dec.ratio = ratio
        dec.use_collapse_triangulate = True
    dg = bpy.context.evaluated_depsgraph_get()
    ev = o2.evaluated_get(dg)
    me = ev.to_mesh()
    me.calc_loop_triangles()
    n = len(me.loop_triangles)
    loops = np.zeros(n * 3, dtype=np.int64)
    me.loop_triangles.foreach_get('loops', loops)
    verts = np.zeros(len(me.loops), dtype=np.int64)
    me.loops.foreach_get('vertex_index', verts)
    co = np.zeros(len(me.vertices) * 3, dtype=np.float32)
    me.vertices.foreach_get('co', co)
    co = co.reshape(-1, 3)
    nor = np.zeros(len(me.loops) * 3, dtype=np.float32)
    me.corner_normals.foreach_get('vector', nor) if hasattr(me, 'corner_normals') else me.loops.foreach_get('normal', nor)
    nor = nor.reshape(-1, 3)
    uvs = []
    for uvl in me.uv_layers:
        uv = np.zeros(len(me.loops) * 2, dtype=np.float32)
        uvl.data.foreach_get('uv', uv)
        uvs.append(uv.reshape(-1, 2))
    # per-corner arrays (Blender Z up -> glTF Y up; glTF V flipped)
    p = co[verts[loops]]
    pos = np.stack([p[:, 0], p[:, 2], -p[:, 1]], axis=1)
    nn = nor[loops]
    nrm = np.stack([nn[:, 0], nn[:, 2], -nn[:, 1]], axis=1)
    out = {}
    for k, uv in enumerate(uvs):
        t = uv[loops].copy()
        t[:, 1] = 1.0 - t[:, 1]
        out[f'uv{k}'] = t
    mat = o.material_slots[0].material.name if o.material_slots and o.material_slots[0].material else 'bark'
    np.savez(f'{prefix}_lod{lod}_{mat}.npz', pos=pos, nor=nrm, mat=mat, **out)
    print(f'BARK {mat} lod{lod}: {len(o.data.polygons)} -> {n} triangles')
    ev.to_mesh_clear()
    bpy.data.objects.remove(o2)


for lod, target in enumerate(targets):
    for o in parts:
        tris = sum(len(p.vertices) - 2 for p in o.data.polygons)
        share = target * tris / max(1, sum(sum(len(p.vertices) - 2 for p in q.data.polygons) for q in parts))
        export(o, min(1.0, max(0.002, share / max(1, tris))), lod)
