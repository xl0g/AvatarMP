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

def fromto(a, b):
    a = a / np.linalg.norm(a); b = b / np.linalg.norm(b)
    d = np.dot(a, b)
    if d < -0.9999:
        ax = np.cross(a, [1, 0, 0]);
        if np.linalg.norm(ax) < 1e-3: ax = np.cross(a, [0, 1, 0])
        ax /= np.linalg.norm(ax); return np.array([0, *ax])
    q = np.array([1 + d, *np.cross(a, b)]); return q / np.linalg.norm(q)

main_child = {}
for a, b in [('C_pelvis','C_spine_01'),('C_spine_01','C_spine_02'),('C_spine_02','C_spine_03'),('C_spine_03','C_spine_04'),('C_spine_04','C_neck_01'),('C_neck_01','C_neck_02'),('C_neck_02','C_head'),
             ('L_shoulder','L_upperArm'),('R_shoulder','R_upperArm'),('L_upperArm','L_lowerArm'),('R_upperArm','R_lowerArm'),('L_lowerArm','L_hand'),('R_lowerArm','R_hand'),
             ('L_hand','L_fingerMiddleBase_01'),('R_hand','R_fingerMiddleBase_01'),('L_upperLeg','L_lowerLeg'),('R_upperLeg','R_lowerLeg'),('L_lowerLeg','L_foot'),('R_lowerLeg','R_foot'),
             ('L_foot','L_toeBase'),('R_foot','R_toeBase')]:
    main_child[a] = b
for side in 'LR':
    for f in ('Thumb', 'Index', 'Middle', 'Pinky'):
        chain = ['%s_finger%sBase_01' % (side, f)] + ['%s_finger%s_0%d' % (side, f, j) for j in (1, 2, 3)]
        chain = [c for c in chain if c in tidx and c in sidx]
        for a, b in zip(chain, chain[1:]): main_child[a] = b
TW = [None] * tn
def solve(b):
    if TW[b] is not None: return TW[b]
    p = tpar[b]; parent = solve(p) if p >= 0 else np.array([1., 0, 0, 0])
    name = tnames.get(b)
    if name in sidx and name != 'Marker':
        s_ = sidx[name]
        w = qmul(rel[s_], qmul(cj(smq[s_] / np.linalg.norm(smq[s_])), tmq[b] / np.linalg.norm(tmq[b])))
        c = main_child.get(name)
        if c and c in tidx and c in sidx:
            dt = qrot(w, tlt[tidx[c]]); dn = qrot(rel[s_], slt[sidx[c]])
            if np.linalg.norm(dt) > 1e-3 and np.linalg.norm(dn) > 1e-3:
                w = qmul(fromto(dt, dn), w)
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
print('rest delta + direction')
for n in ('C_pelvis', 'L_lowerLeg', 'L_foot', 'R_foot', 'C_head', 'L_hand', 'R_hand', 'L_fingerMiddle_End'):
    if n in tidx and n in sidx:
        print('   %-18s target %s   navi*0.62 %s' % (n, np.round(g(tidx[n]), 2), np.round(relpos[sidx[n]] * 0.62, 2)))
# roll difference against plain world copy per main bone
for n in ('L_shoulder', 'L_upperArm', 'L_lowerArm', 'L_upperLeg', 'L_lowerLeg', 'C_spine_04', 'C_pelvis'):
    b = tidx[n]; s_ = sidx[n]
    print('   %-12s roll change vs world copy %.1f deg' % (n, np.degrees(2 * np.arccos(min(1, abs(np.dot(TW[b], rel[s_])))))))
