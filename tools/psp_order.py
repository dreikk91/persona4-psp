"""Which triangles of a static mesh have to keep their drawing order (docs/guard_offline.md, b898).

  python tools/psp_order.py [--path TEXT...] [--meshes]      # the audit: every static mesh of FIELD/PACK

A mesh's states are not in its geometry: the game puts an atomic in a bucket by its materials' per3MatAlpha (sdkClump.c
sdkClumpCollectMaterialFlags, rank table 0x712530) and movieNativeDrawPass1-3 set ALPHA_1, TEST_1 and the depth write for each
bucket (k_clump_inferred_00461560.c; port/world_direct.h wd_pass1-3). The port then draws a mesh as port/guard.h draw_tested
does: with depth write the pixels at or over the test's reference first, all of them with depth, then the ones under it without.

Order matters only for two triangles that some eye can see one through the other:
  - ALPHA_1 0x48 / 0x42 (add, subtract): never, the sums are the same;
  - depth write, reference 254: two see-through triangles; what is opaque is settled by the depth test;
  - depth write, reference 190: also one with pixels from 190 to 253 (blended, yet in the depth buffer) over any other;
  - no depth write: any two (the later one shows);
  - two in one plane that lie on each other: the depth test cannot tell them apart.
For some eye triangle i can lie over j when j has a corner behind i's plane and i has one before j's plane (back faces are
culled); without culling, when they are not in one plane. No box or camera is assumed, so a free pair is free from anywhere.
Left out: the filtered rim, a texel wide, of a cut-out texture over another rim (reference 254). The search itself: order_pairs.c."""
import argparse
import array
from collections import Counter
import ctypes as C
import functools
import struct

from psp_meshopt import load
from psp_skin_pack import material_list, native_textures
from psp_strips import mesh_triangles

RANK = 0, 1, 7, 8, 5, 6, 9, 2, 4, 3  # 0x712530: an atomic takes the last of these its materials have
ADD, SUBTRACT, NORMAL = 0x48, 0x42, 0x44
# per3MatAlpha: (ALPHA_1, TEST_1's reference on the GE's scale, depth write). 2 and 9 are the buckets of what fades: with depth
# write only while a material's alpha is 255 (K_Clump_CheckSentinelFrameCb), so they count as without
STATES = {0: (NORMAL, 254, 1), 1: (NORMAL, 254, 1), 8: (NORMAL, 190, 1), 5: (NORMAL, 190, 1), 6: (NORMAL, 190, 1),
          7: (NORMAL, 254, 0), 9: (NORMAL, 254, 0), 2: (NORMAL, 254, 0), 4: (SUBTRACT, 256, 0), 3: (ADD, 256, 0)}
VISIBLE, SOFT, RIM = 1, 2, 4  # order_pairs.c: a triangle shows; something shows through it; only the rim of a cut-out does
CULL_CLASS = 0x2c, 0x24  # port/rwsky.c bind_depth: lit, textured, not prelit field pieces are drawn with both faces


def category(materials):
    return max((m[2] if m[2] in RANK else 0 for m in materials), key=RANK.index, default=0)


@functools.cache
def native():
    lib = load()
    lib.p4_ordered_pairs.argtypes = [C.c_char_p] * 3 + [C.c_void_p, C.c_int, C.c_double, C.c_void_p, C.c_void_p] + [C.c_int] * 5 + [C.c_char_p, C.c_void_p]
    lib.p4_order_free.argtypes = [C.c_void_p]
    return lib


def texture_alphas(data):
    """texture name -> its alpha images (bytes, width, height), 0-255 as the port makes them (GS alpha x 2)"""
    out = {}
    for name, w, h, depth, texels, palette in native_textures(data):
        image = C.create_string_buffer(w * h)
        native().p4_alpha_image(texels, len(texels), w, h, depth, bytes(palette or ()), image)
        out.setdefault(name.lower(), []).append((image, w, h))
    return out


def mesh_faces(g, k):
    """the triangles of mesh k, numbered as psp_static_pack.py make_entry has them"""
    return [t for t in mesh_triangles(g['meshes'][k], g['strip']) if len(set(t)) == 3]


def mesh_order(g, k, materials, textures):
    """each triangle's VISIBLE, SOFT, RIM; the pairs, sorted (pair_list): triangle j of mesh k (mesh_faces' numbering) may not
    be drawn before i"""
    triangles, slot = mesh_faces(g, k), g['mesh_materials'][k]
    colour, name, _ = materials[slot] if slot < len(materials) else (None, None, 0)
    blend, reference, zwrite = STATES[category(materials)]
    alpha = (colour >> 24 if colour is not None and g['flags'] & 0x40 else 255) / 255  # rpGEOMETRYMODULATEMATERIALCOLOR
    images = textures.get(name.lower(), ()) if name is not None and g['uv'] else ()
    known = name is None or not g['uv'] or images  # else: not in this file
    corners = array.array('i', [v for t in triangles for v in t])
    state, pairs = C.create_string_buffer(len(triangles) + 1), C.POINTER(C.c_int)()
    n = native().p4_ordered_pairs(g['verts'], g['uv'] or None, g['prelit'] or None, corners.buffer_info()[0], len(triangles), alpha,
                                  (C.c_void_p * len(images))(*(C.addressof(image) for image, _, _ in images)),
                                  (C.c_int * (2 * len(images)))(*(v for _, w, h in images for v in (w, h))), len(images) if known else -1,
                                  blend == NORMAL, reference, zwrite, g['flags'] & CULL_CLASS[0] != CULL_CLASS[1], state, C.byref(pairs))
    if n < 0:
        raise MemoryError
    packed = C.string_at(pairs, n * 8) if n else b''
    native().p4_order_free(pairs)
    return state.raw[:-1], packed


def pair_list(packed):
    """[(i, j)], i < j, of mesh_order's bytes: as they come from C, the tuples are only made where they are used"""
    return list(struct.iter_unpack('<2i', packed))


def pair_union(a, b):
    return a if a == b else b''.join(struct.pack('<2i', *p) for p in sorted({*pair_list(a), *pair_list(b)}))


def geometry_order(data, g, textures):
    materials = material_list(data, g['offset'], g['offset'] + g['size'])
    return [mesh_order(g, k, materials, textures) for k in range(len(g['meshes']))]


def main():
    from psp_disc import ISO
    from psp_strips import geometries, iso_files
    ap = argparse.ArgumentParser()
    ap.add_argument('--iso', default=ISO)
    ap.add_argument('--path', nargs='*', default=['FIELD/PACK/'])
    ap.add_argument('--meshes', action='store_true', help='a line for each mesh')
    args = ap.parse_args()
    total = {}
    for name, data in iso_files(args.iso):
        if not any(path.upper() in name.upper() for path in args.path):
            continue
        textures = None
        for number, g in enumerate(g for g in geometries(data) if not g['skin']):
            textures = texture_alphas(data) if textures is None else textures
            materials = material_list(data, g['offset'], g['offset'] + g['size'])
            c = category(materials)
            for k, (state, pairs) in enumerate(geometry_order(data, g, textures)):
                if not state:
                    continue
                pairs, soft, rims = pair_list(pairs), sum(t & SOFT > 0 for t in state), sum(t & RIM > 0 for t in state)
                row = Counter(meshes=1, triangles=len(state), ordered=bool(pairs), pairs=len(pairs), bound=len({t for p in pairs for t in p}))
                row['see-through'] = bool(soft or rims)
                total[c] = total.get(c, Counter()) + row
                if args.meshes:
                    print(f'{name.split("/")[-1]} {number}.{k} category {c} triangles {len(state)} see-through {soft} rims {rims} '
                          f'pairs {len(pairs)} texture {materials[g["mesh_materials"][k]][1]}')
    print('per3MatAlpha  ALPHA_1  reference  depth write     meshes  see-through  with ordered pairs   triangles  in such pairs')
    for c in RANK:
        if c in total:
            r, s = total[c], STATES[c]
            print(f'{c:12d}{s[0]:#9x}{s[1] if s[1] < 256 else "-":>11}{"yes" if s[2] else "no":>13}{r["meshes"]:11d}{r["see-through"]:13d}{r["ordered"]:20d}{r["triangles"]:12d}{r["bound"]:15d}')


if __name__ == '__main__':
    main()
