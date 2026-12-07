"""A prop of our own (docs/re/custom_props.md): a game prop's graph object and extra data with every path of its
made ours (same lengths: the files are binary), our mesh and textures under those paths, and the live console
script that serves them and registers the prop.

    python3 custom_prop.py <game AvatarMP folder> <id, up to 7 letters/digits> <model.gltf> [template]

Templates (their files saved in AvatarMP/asset_dump with `assets save`): `cup` (NAVI_GEN_Drinking_Cup_B) and
`bowl` (navi_gen_painting_bowl_01). Writes AvatarMP/models/<id>/ and AvatarMP/console/prop_<id>.txt
(`run prop_<id>`), after which `s prop AMP_<ID>` spawns it: registered in the server's and the client's prop
databases with a key of its own, it draws its own mesh and textures beside every other prop.
"""
import os, struct, sys, zlib

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, '..', 'stf'))
import stf
import collision, gltf, mmb, shapes, write_mmb

GRAPH_DIR = 'blue/graph objects/prop/'
TEMPLATES = {
    # prop, its slot (the 11-character folder and file stem its paths share), files in asset_dump, texture names
    'cup': dict(prop='NAVI_GEN_Drinking_Cup_B', slot='pr_bbt_0111', graph='cup.mgraphobject', juice='cup.juice',
                mphys='cup.mphys', mesh='cup.mmb', mesh_name='{s}_b.mmb', mphys_name='{s}_b.mphys',
                textures='{S}_A_{K}.dds', collision='bowl_low_WoodThin_MCOL'),
    'bowl': dict(prop='navi_gen_painting_bowl_01', slot='pr_sha_0021', graph='bowl21/graph.bin',
                 juice='bowl21/juice.bin', mphys='bowl21/coll.mphys', mesh='bowl21/mesh.mmb',
                 mesh_name='{s}.mmb', mphys_name='{s}.mphys', textures='{s}_{k}.dds', collision='{S}_MCOL'),
}


def unique_id(data, slot):
    """The mesh file's id (+0x08) made ours."""
    out = bytearray(data)
    struct.pack_into('<I', out, 8, zlib.crc32(slot.encode()) | 0x80000000)
    return bytes(out)


def make(game, ident, model, template='cup', resource=None):
    t = TEMPLATES[template]
    ident = ident.lower()
    assert ident.isalnum() and 1 <= len(ident) <= 7, 'id: 1 to 7 letters or digits'
    old = t['slot']
    slot = ('amp_' + ident).ljust(len(old), '0')
    name = 'AMP_' + ident.upper()
    dump, out = os.path.join(game, 'asset_dump'), os.path.join(game, 'models', ident)
    os.makedirs(out, exist_ok=True)

    def ours(data):
        data = data.replace(old.encode(), slot.encode()).replace(old.upper().encode(), slot.upper().encode())
        # The cup's liquid plane: a path no other prop loads, served empty.
        return data.replace(b'pr_msv_2338/PR_MSV_2338_A.mmb', b'pr_msv_2338/PR_MSV_2338_Z.mmb')

    def read(f):
        return open(os.path.join(dump, f), 'rb').read()

    full = gltf.load(model)
    geo = [shapes.fix_winding(g) for g in gltf.lods(full)]
    mesh = write_mmb.hide_other_meshes(write_mmb.write_lods(read(t['mesh']), 0, lods_geometry=geo), 0)
    fmt = lambda pattern, k='': pattern.format(s=slot, S=slot.upper(), k=k.lower(), K=k.upper())
    files = {                                         # served name -> our file
        name.lower() + '.mgraphobject': ours(read(t['graph'])),
        name.lower() + '.juice': ours(read(t['juice'])),
        # Mesh names inside follow the graph object's.
        fmt(t['mesh_name']): unique_id(ours(mesh), slot),
        # Collision: a box around our model (tools/mmb/collision.py), named as the graph object asks.
        fmt(t['mphys_name']): collision.box(read('box1.mphys'), *collision.bounds(full[0]),
                                            physics_name=fmt(t['collision']),
                                            query_name=fmt(t['collision'])[:-len('MCOL')] + 'COL'),
    }
    templates = [os.path.join(dump, 'cuptex_%s.dds' % k) for k in 'DMN']
    for kind, path in zip('DMN', gltf.textures(model, templates, os.path.join(out, '_tex'))):
        # One entry holding every mip: the streamer never reads the bigger entries of our paths.
        files[fmt(t['textures'], kind)] = stf.single_entry(open(path, 'rb').read())
        os.remove(path)
    if resource:
        # A server resource's props lane (docs/design/streamed_assets.md): lowercase names, the empty liquid plane
        # beside them, prop.txt with {dir} for the folder the client unpacks them to.
        out = os.path.join(resource, 'props', ident)
        os.makedirs(out, exist_ok=True)
        files = {k.lower(): v for k, v in files.items()}
        files['_no_liquid.mmb'] = read('no_liquid.mmb')
        script = ['assets map %s {dir}\\%s' % ('pr_msv_2338_z.mmb' if k == '_no_liquid.mmb' else k, k) for k in files]
        script.append('s propnew %s %s %s%s.mgraphobject' % (name, t['prop'], GRAPH_DIR, name))
        for served, data in files.items():
            open(os.path.join(out, served), 'wb').write(data)
        open(os.path.join(out, 'prop.txt'), 'w').write('\n'.join(script) + '\n')
        return name, sorted(files)
    script = []
    for served, data in files.items():
        open(os.path.join(out, served), 'wb').write(data)
        script.append('assets map %s AvatarMP\\models\\%s\\%s' % (served, ident, served))
    script.append('assets map pr_msv_2338_z.mmb AvatarMP\\models\\_no_liquid.mmb')
    script.append('s propnew %s %s %s%s.mgraphobject' % (name, t['prop'], GRAPH_DIR, name))
    os.makedirs(os.path.join(game, 'console'), exist_ok=True)
    open(os.path.join(game, 'console', 'prop_%s.txt' % ident), 'w').write('\n'.join(script) + '\n')
    return name, sorted(files)


if __name__ == '__main__':
    args = sys.argv[1:]
    resource = None
    if '--resource' in args:
        i = args.index('--resource')
        resource = args[i + 1]
        del args[i:i + 2]
    game, ident, model = args[:3]
    name, files = make(game, ident, model, args[3] if len(args) > 3 else 'cup', resource)
    print(name, files)
