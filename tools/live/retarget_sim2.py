#!/usr/bin/env python3
"""World-space retarget with the skeletons' reference pose (instance+0x1490, 0x60 a bone: local t,q,s
then model t,q,s; lanes (w,z,y,x)/(-,z,y,x)). Source = the source agent's drawn matrices.
Usage: retarget_sim2.py <target instance> <source instance> <source agent>"""
import sys, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc
from retarget_sim import qmul, cj, qrot, from_rows, worldq

T, S, SA = sys.argv[1:4]
tpar, tn = pc.skeleton(T); spar, sn = pc.skeleton(S)
tq, tt, sq, st = pc.poses(T, tn, S, sn)
def ref(inst, n):
    r = np.frombuffer(pc.read_bytes('[%s+0x1490]' % inst, n * 0x60), dtype='<f4').reshape(n, 24).astype(float)
    lt = r[:, [3, 2, 1]]; lq = r[:, [4, 7, 6, 5]]; mt = r[:, [15, 14, 13]]; mq = r[:, [16, 19, 18, 17]]
    return lt, lq, mt, mq
tlt, tlq, tmt, tmq = ref(T, tn); slt, slq, smt, smq = ref(S, sn)
P = np.frombuffer(pc.read_bytes('[[[%s+0x1A8]+0x4F8]]' % SA, sn * 64), dtype='<f4').reshape(sn, 16).astype(float)
tnames = pc.names_of(pc.repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt'); tidx = {v: k for k, v in tnames.items()}
snames = {}
for line in open(pc.repo / 'docs/re/skeletons/navi_player_adult.txt'):
    p = line.split()
    if len(p) >= 2 and p[0].isdigit() and int(p[0]) < 2048: snames[int(p[0])] = p[1]
sidx = {v: k for k, v in snames.items()}
m = sidx['Marker']
Pq = [from_rows(P[b]) for b in range(sn)]
rel = [qmul(cj(Pq[m]), Pq[b]) for b in range(sn)]
relpos = [qrot(cj(Pq[m]), P[b][12:15] - P[m][12:15]) for b in range(sn)]
# check: the model rest composes from the local rest
W = worldq([q / np.linalg.norm(q) for q in tlq], tpar)
print('human: model rest == composed local rest (deg, median):', np.median([np.degrees(2*np.arccos(min(1, abs(np.dot(W[b], tmq[b] / np.linalg.norm(tmq[b])))))) for b in range(tn)]))
for corr in (False, True):
    TW = [None] * tn
    def solve(b):
        if TW[b] is not None: return TW[b]
        p = tpar[b]; parent = solve(p) if p >= 0 else np.array([1., 0, 0, 0])
        name = tnames.get(b)
        if name in sidx and name != 'Marker':
            s_ = sidx[name]
            w = rel[s_]
            if corr: w = qmul(w, qmul(cj(smq[s_]), tmq[b]))
            TW[b] = w / np.linalg.norm(w)
        else:
            TW[b] = qmul(parent, tq[b] / np.linalg.norm(tq[b]))
        return TW[b]
    for b in range(tn): solve(b)
    PP = {}
    def g(b):
        if b in PP: return PP[b]
        p = tpar[b]
        PP[b] = tlt[b] if p < 0 else g(p) + qrot(TW[p], tlt[b])
        return PP[b]
    print('rest correction' if corr else 'no correction')
    for n in ('C_pelvis', 'L_lowerLeg', 'L_foot', 'R_foot', 'C_head', 'L_hand', 'R_hand', 'L_fingerMiddle_End'):
        if n in tidx and n in sidx:
            print('   %-18s target %s   navi*0.62 %s' % (n, np.round(g(tidx[n]), 2), np.round(relpos[sidx[n]] * 0.62, 2)))
    # roll check: angle between target world and navi world (per bone, after removing rest diff)
