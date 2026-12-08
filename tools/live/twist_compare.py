#!/usr/bin/env python3
"""Full rotation of each shared bone, retargeted human vs Na'vi, rest difference taken out.

Usage: tools/live/twist_compare.py <human instance> <navi instance>
For each bone both skeletons share by name: the human's model rotation against the Na'vi's times the
rest correction C = inverse(Na'vi rest) * human rest (model rest rotations, reference pose
*(instance+0x1490), 0x60 bytes a bone, model rotation at +0x40, lanes w z y x). Prints the error and
its twist part (about the human bone's own direction), largest first: a limb "turned on itself" shows
as a large twist. Uses pose_compare.py's readers.
"""
import sys, pathlib, re
import numpy as np
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import pose_compare as pc

def rest_model(instance, count):
    qwords = re.findall(r'\+[0-9a-f]+\s+([0-9a-f]{16})', pc.console('rq %s+0x1490 2' % instance))
    ptr = int(qwords[0], 16)
    raw = np.frombuffer(pc.read_bytes('0x%x' % ptr, count * 0x60), dtype='<f4').reshape(count, 24).astype(float)
    return raw[:, [16, 19, 18, 17]]  # model rotation, w z y x -> w x y z

def qconj(q): return q * np.array([1, -1, -1, -1])
def qnorm(q): return q / np.linalg.norm(q)

def main():
    human, navi = sys.argv[1], sys.argv[2]
    hpar, hn = pc.skeleton(human); npar, nnc = pc.skeleton(navi)
    hnames = pc.names_of(pc.repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt')
    nnames = {}
    for line in open(pc.repo / 'docs/re/skeletons/navi_player_adult.txt'):
        p = line.split()
        if len(p) >= 2 and p[0].isdigit(): nnames[int(p[0])] = p[1]
    hidx = {v: k for k, v in hnames.items()}; nidx = {v: k for k, v in nnames.items()}
    hrest, nrest = rest_model(human, hn), rest_model(navi, nnc)
    hq, ht, nq, nt = pc.poses(human, hn, navi, nnc)
    marker = nidx.get('Marker')
    if marker is not None:
        npar = [marker if (p < 0 and i != marker and nnames.get(i) != 'CameraMarker') else p for i, p in enumerate(npar)]
    HW, HP = pc.world(hq, ht, hpar); NW, NP = pc.world(nq, nt, npar)
    # the human's first child of each bone, for its direction
    child = {}
    for i, p in enumerate(hpar):
        if p >= 0 and p not in child and np.linalg.norm(HP[i] - HP[p]) > 1e-3: child[p] = i
    rows = []
    for name, hi in hidx.items():
        ni = nidx.get(name)
        if ni is None or hi >= hn or ni >= nnc or hi not in child: continue
        c = pc.qmul(qconj(qnorm(nrest[ni])), qnorm(hrest[hi]))
        want = qnorm(pc.qmul(NW[ni], c))
        d = qnorm(pc.qmul(HW[hi], qconj(want)))
        if d[0] < 0: d = -d
        total = np.degrees(2 * np.arccos(np.clip(d[0], -1, 1)))
        axis = HP[child[hi]] - HP[hi]; axis /= np.linalg.norm(axis)
        tw = d[1:] @ axis
        twist = np.degrees(2 * np.arctan2(tw, d[0]))
        rows.append((abs(twist), total, twist, name))
    rows.sort(reverse=True)
    print('twist (about the bone) and total error, human vs Na\'vi with the rest difference out:')
    for r in rows[:30]:
        print('  twist %7.1f  total %6.1f  %s' % (r[2], r[1], r[3]))

if __name__ == '__main__':
    main()
