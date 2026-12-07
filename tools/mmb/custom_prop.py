"""A prop of our own (docs/re/custom_props.md): a game prop's graph object and extra data with every path of its
made ours (same lengths: the files are binary), our mesh and textures under those paths, and the live console
script that serves them and registers the prop.

    python3 custom_prop.py <game AvatarMP folder> <id, up to 7 letters/digits> <model.mmb> [<textures base>]

Template: the Na'vi cup (NAVI_GEN_Drinking_Cup_B), its files saved in AvatarMP/asset_dump (cup.mgraphobject,
cup.juice, cup.mphys). Writes AvatarMP/models/<id>/ and AvatarMP/console/prop_<id>.txt (run prop_<id>), after which
`s prop AMP_<ID>` spawns it.
"""
import os, shutil, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'stf'))
import stf

TEMPLATE = 'NAVI_GEN_Drinking_Cup_B'
GRAPH_DIR = 'blue/graph objects/prop/'


def unique_id(mmb, slot):
    """The mesh file's id (+0x08) made ours: the game keeps loaded meshes by it, and every prop made from one
    template showed the first one loaded (two cats drawn as the whale)."""
    import struct, zlib
    out = bytearray(mmb)
    struct.pack_into('<I', out, 8, zlib.crc32(slot.encode()) | 0x80000000)
    return bytes(out)


def make(game, ident, mesh, textures=None):
    ident = ident.lower()
    assert ident.isalnum() and 1 <= len(ident) <= 7, 'id: 1 to 7 letters or digits'
    slot = ('amp_' + ident).ljust(11, '0')           # as long as "pr_bbt_0111"
    name = 'AMP_' + ident.upper()
    dump, out = os.path.join(game, 'asset_dump'), os.path.join(game, 'models', ident)
    os.makedirs(out, exist_ok=True)

    def ours(data):
        data = data.replace(b'pr_bbt_0111', slot.encode()).replace(b'PR_BBT_0111', slot.upper().encode())
        # The liquid plane: a path no other prop loads, served empty.
        return data.replace(b'pr_msv_2338/PR_MSV_2338_A.mmb', b'pr_msv_2338/PR_MSV_2338_Z.mmb')
    graph = ours(open(os.path.join(dump, 'cup.mgraphobject'), 'rb').read())
    juice = ours(open(os.path.join(dump, 'cup.juice'), 'rb').read())
    files = {                                         # served name -> our file
        name.lower() + '.mgraphobject': graph,
        name.lower() + '.juice': juice,
        # Mesh names inside follow the graph object's (pr_bbt_0111_b_bowl -> <slot>_b_bowl).
        slot + '_b.mmb': unique_id(ours(open(mesh, 'rb').read()), slot),
        slot + '_b.mphys': ours(open(os.path.join(dump, 'cup.mphys'), 'rb').read()),
    }
    if textures:
        for kind in ('D', 'M', 'N'):
            # One entry holding every mip: the streamer never reads the bigger entries of our paths.
            files['%s_A_%s.dds' % (slot.upper(), kind)] = stf.single_entry(open('%s_%s.dds' % (textures, kind), 'rb').read())
    script = []
    for served, data in files.items():
        open(os.path.join(out, served), 'wb').write(data)
        script.append('assets map %s AvatarMP\\models\\%s\\%s' % (served, ident, served))
    script.append('assets map pr_msv_2338_z.mmb AvatarMP\\models\\_no_liquid.mmb')
    script.append('s propnew %s %s %s%s.mgraphobject' % (name, TEMPLATE, GRAPH_DIR, name))
    os.makedirs(os.path.join(game, 'console'), exist_ok=True)
    open(os.path.join(game, 'console', 'prop_%s.txt' % ident), 'w').write('\n'.join(script) + '\n')
    return name, sorted(files)


if __name__ == '__main__':
    game, ident, mesh = sys.argv[1:4]
    name, files = make(game, ident, mesh, sys.argv[4] if len(sys.argv) > 4 else None)
    print(name, files)
