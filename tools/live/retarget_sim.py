#!/usr/bin/env python3
"""Replays the world-space retarget (code/client/src/game/retarget.cpp WorldRetarget) on live data and
compares it with what the target holds. Usage: retarget_sim.py <target instance> <source instance>."""
import sys, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc

def qmul(a, b):
    w1, x1, y1, z1 = a; w2, x2, y2, z2 = b
    return np.array([w1*w2-x1*x2-y1*y2-z1*z2, w1*x2+x1*w2+y1*z2-z1*y2, w1*y2-x1*z2+y1*w2+z1*x2, w1*z2+x1*y2-y1*x2+z1*w2])
cj = lambda q: q * np.array([1, -1, -1, -1])
def qrot(q, v): return qmul(qmul(q, np.array([0, *v])), cj(q))[1:]
def from_rows(r):
    m = np.array(r[:12]).reshape(3, 4)[:, :3].T  # column matrix
    w = np.sqrt(max(0, 1 + m[0,0] + m[1,1] + m[2,2])) / 2
    x = np.copysign(np.sqrt(max(0, 1 + m[0,0] - m[1,1] - m[2,2])) / 2, m[2,1] - m[1,2])
    y = np.copysign(np.sqrt(max(0, 1 - m[0,0] + m[1,1] - m[2,2])) / 2, m[0,2] - m[2,0])
    z = np.copysign(np.sqrt(max(0, 1 - m[0,0] - m[1,1] + m[2,2])) / 2, m[1,0] - m[0,1])
    q = np.array([w, x, y, z]); return q / np.linalg.norm(q)

def worldq(local, par):
    W = [None] * len(par)
    def s(i):
        if W[i] is None:
            W[i] = local[i] if par[i] < 0 else qmul(s(par[i]), local[i])
        return W[i]
    for i in range(len(par)): s(i)
    return W

T, S = sys.argv[1], sys.argv[2]
tpar, tn = pc.skeleton(T); spar, sn = pc.skeleton(S)
tq, tt, sq, st = pc.poses(T, tn, S, sn)
trest = np.frombuffer(pc.read_bytes('[%s+0x2840]' % T, tn * 0x50), dtype='<f4').reshape(tn, 20)
srest = np.frombuffer(pc.read_bytes('[%s+0x2840]' % S, sn * 0x50), dtype='<f4').reshape(sn, 20)
tnames = pc.names_of(pc.repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt')
snames = {}
for line in open(pc.repo / 'docs/re/skeletons/navi_player_adult.txt'):
    p = line.split()
    if len(p) >= 2 and p[0].isdigit() and int(p[0]) < 2048: snames[int(p[0])] = p[1]
sidx = {v: k for k, v in snames.items()}
# check the rest decode: rest local quats vs pose for bones the anim leaves at rest
TRL = [from_rows(trest[b]) for b in range(tn)]; SRL = [from_rows(srest[b]) for b in range(sn)]
same = sum(1 for b in range(sn) if abs(abs(np.dot(SRL[b], sq[b] / np.linalg.norm(sq[b]))) - 1) < 1e-4)
print('source bones whose pose equals the decoded rest: %d of %d' % (same, sn))
print('target names file matches this skeleton?', tn == 411)

SA = sys.argv[3] if len(sys.argv) > 3 else None  # source agent: its drawn matrices
if SA:
    P = np.frombuffer(pc.read_bytes('[[[%s+0x1A8]+0x4F8]]' % SA, sn * 64), dtype='<f4').reshape(sn, 16).astype(float)
    m = sidx['Marker']
    Pq = [from_rows(P[b]) for b in range(sn)]
    rel = [qmul(cj(Pq[m]), Pq[b]) for b in range(sn)]
    relpos = [qrot(cj(Pq[m]), P[b][12:15] - P[m][12:15]) for b in range(sn)]
    for n in ('C_pelvis', 'L_upperLeg', 'L_lowerLeg', 'L_foot', 'C_head', 'L_hand'):
        print('navi drawn %-11s pos %s' % (n, np.round(relpos[sidx[n]], 2)))
    # rest worlds
    def rw(local, par):
        return worldq(local, par)
    spar2 = [m if (p < 0 and i != m and snames.get(i) != 'CameraMarker') else p for i, p in enumerate(spar)]
    SRW = rw(SRL, spar2); TRW = rw(TRL, tpar)
    tidx = {v: k for k, v in tnames.items()}
    # simulate target world for paired bones
    TW = [None] * tn; TP = [None] * tn
    tq_sim = tq.copy()
    def solve(b):
        if TW[b] is not None: return TW[b]
        p = tpar[b]; parent = solve(p) if p >= 0 else np.array([1., 0, 0, 0])
        name = tnames.get(b)
        if name in sidx and name not in ('Marker',):
            s_ = sidx[name]
            w = qmul(rel[s_], qmul(cj(SRW[s_]), TRW[b]))
            TW[b] = w / np.linalg.norm(w)
        else:
            TW[b] = qmul(parent, tq[b] / np.linalg.norm(tq[b]))
        return TW[b]
    for b in range(tn): solve(b)
    # positions with target rest translations
    tt_rest = trest[:, 12:15]
    def spos(b):
        if TP[b] is not None: return TP[b]
        p = tpar[b]
        TP[b] = tt_rest[b] if p < 0 else spos(p) + qrot(TW[p], tt_rest[b])
        return TP[b]
    for n in ('C_pelvis', 'L_upperLeg', 'L_lowerLeg', 'L_foot', 'C_head', 'L_hand'):
        print('sim target %-11s pos %s' % (n, np.round(spos(tidx[n]), 2)))
    # what the game holds now
    GW = worldq([q / np.linalg.norm(q) for q in tq], tpar)
    d = [np.degrees(2 * np.arccos(min(1, abs(np.dot(GW[b], TW[b]))))) for b in range(tn) if tnames.get(b) in sidx]
    print('game target vs sim, world rotation diff: median %.1f max %.1f' % (np.median(d), np.max(d)))
    print('--- drawn locals vs decoded rest locals (source)')
    errs = []
    for b in range(sn):
        p = spar[b]
        if p < 0: continue
        loc = qmul(cj(Pq[p]), Pq[b])
        e = np.degrees(2 * np.arccos(min(1, abs(np.dot(loc, SRL[b])))))
        errs.append((e, str(snames.get(b, b))))
    errs.sort()
    print('  drawn local == rest local within 1 deg: %d of %d' % (sum(e < 1 for e, _ in errs), len(errs)))
    print('  examples', [(round(e, 1), n) for e, n in errs if 'End' in str(n)][:8])
    # alternative: drawn uses rows directly (not transposed)
    def from_rows_T(r):
        mm = np.array(r[:12]).reshape(3, 4)[:, :3]
        rr = np.zeros(16); rr[:12] = np.c_[mm.T, np.zeros(3)].reshape(-1); return from_rows(rr)
    PqT = [from_rows_T(P[b]) for b in range(sn)]
    c = sum(1 for b in range(sn) if spar[b] >= 0 and np.degrees(2*np.arccos(min(1, abs(np.dot(qmul(cj(PqT[spar[b]]), PqT[b]), SRL[b]))))) < 1)
    print('  with the drawn rows not transposed: %d' % c)
    print('--- rest poses (model positions)')
    def restpos(RW, rest, par, idx, names_):
        PP = {}
        def g(b):
            if b in PP: return PP[b]
            p = par[b]
            PP[b] = rest[b][12:15] if p < 0 else g(p) + qrot(RW[p], rest[b][12:15])
            return PP[b]
        for n in names_:
            if n in idx: print('   %-11s %s' % (n, np.round(g(idx[n]), 2)))
    print('  human'); restpos(TRW, trest, tpar, tidx, ('C_pelvis', 'L_lowerLeg', 'L_foot', 'C_head', 'L_hand'))
    print('  navi'); restpos(SRW, srest, spar2, sidx, ('C_pelvis', 'L_lowerLeg', 'L_foot', 'C_head', 'L_hand'))
    print('--- world copy, no rest correction')
    TW2 = [None] * tn
    def solve2(b):
        if TW2[b] is not None: return TW2[b]
        p = tpar[b]; parent = solve2(p) if p >= 0 else np.array([1., 0, 0, 0])
        name = tnames.get(b)
        TW2[b] = rel[sidx[name]] if (name in sidx and name != 'Marker') else qmul(parent, tq[b] / np.linalg.norm(tq[b]))
        return TW2[b]
    for b in range(tn): solve2(b)
    lens = {b: np.linalg.norm(tt[b][1:]) for b in range(tn)}
    tt3 = np.array([t[1:] for t in tt])
    PP = {}
    def g2(b):
        if b in PP: return PP[b]
        p = tpar[b]
        PP[b] = tt3[b] if p < 0 else g2(p) + qrot(TW2[p], tt3[b])
        return PP[b]
    for n in ('C_pelvis', 'L_upperLeg', 'L_lowerLeg', 'L_foot', 'R_foot', 'C_head', 'L_hand', 'R_hand'):
        print('   %-11s target %s   navi %s' % (n, np.round(g2(tidx[n]), 2), np.round(relpos[sidx[n]], 2)))
    GW = worldq([q / np.linalg.norm(q) for q in tq], tpar)
    d = sorted(((np.degrees(2 * np.arccos(min(1, abs(np.dot(GW[b], TW2[b]))))), tnames.get(b)) for b in range(tn) if tnames.get(b) in sidx), reverse=True)
    print('game vs world-copy sim: median %.1f' % np.median([x[0] for x in d]), d[:6])
    print('game pelvis local q', np.round(tq[tidx['C_pelvis']], 3), 'marker local', np.round(tq[tidx['Marker']], 3), 'navi marker rel', np.round(rel[sidx['Marker']], 3))
    print('--- target final pose (+0x2840) vs navi drawn')
    FW = worldq(TRL, tpar)
    FP = {}
    def g3(b):
        if b in FP: return FP[b]
        p = tpar[b]
        FP[b] = trest[b][12:15] if p < 0 else g3(p) + qrot(FW[p], trest[b][12:15])
        return FP[b]
    for n in ('C_pelvis', 'L_lowerLeg', 'L_foot', 'R_foot', 'C_head', 'L_hand', 'R_hand'):
        print('   %-11s target %s   navi*0.62 %s' % (n, np.round(g3(tidx[n]), 2), np.round(relpos[sidx[n]] * 0.62, 2)))
    d = sorted(((np.degrees(2 * np.arccos(min(1, abs(np.dot(FW[b], TW2[b]))))), tnames.get(b)) for b in range(tn) if tnames.get(b) in sidx), reverse=True)
    print('final vs world-copy sim: median %.1f' % np.median([x[0] for x in d]), [(round(a, 1), n) for a, n in d[:8]])
