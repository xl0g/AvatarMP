#!/usr/bin/env python3
"""Waits for the player to stand still near heading 0, snapshots everything, then near heading 170,
snapshots again, and prints what differs: the Na'vi's model pose, the human's final and drawn poses,
per bone, plus feet and pelvis positions in each entity's frame.
Usage: heading_diff.py <human agent> <human instance> <navi agent> <navi instance>"""
import sys, re, time, json, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc
src = open(__file__.rsplit('/', 1)[0] + '/match_by_name.py').read()
exec(src.split("TA, TI, SA, SI")[0].split("import pose_compare as pc")[1])
HA, HI, NA, NI = sys.argv[1:5]
hpar, hn = pc.skeleton(HI); npar, nn = pc.skeleton(NI)
def place():
    out = pc.console('rf %s+0x94 4' % NA)
    v = re.findall(r'\+000\s+(.*)', out)[-1].split()
    return [float(x) for x in v]
def snap():
    d = {}
    d['nP'] = drawn(NA, nn); d['hP'] = drawn(HA, hn)
    d['hF'] = np.frombuffer(pc.read_bytes('[%s+0x2840]' % HI, hn * 0x50), dtype='<f4').reshape(hn, 20)
    d['nF'] = np.frombuffer(pc.read_bytes('[%s+0x2840]' % NI, nn * 0x50), dtype='<f4').reshape(nn, 20)
    return d
def wait_for(cond, label):
    prev = None; n = 0
    while True:
        p = place()
        if prev is not None and np.allclose(p, prev, atol=1e-3) and cond(np.degrees(p[3])): n += 1
        else: n = 0
        prev = p
        if n >= 3:
            print('%s: still at heading %.1f' % (label, np.degrees(p[3]))); return snap()
        time.sleep(0.5)
def rel(P, i, m):
    R = from_rows(P[m]); return qrot(cj(R), P[i][12:15] - P[m][12:15]), qmul(cj(R), from_rows(P[i]))
def localq(F, i): return from_rows(F[i])
A = wait_for(lambda h: abs(h) < 25, 'A')
B = wait_for(lambda h: abs(h) > 150, 'B')
hnames = pc.names_of(pc.repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt'); hidx = {v: k for k, v in hnames.items()}
nnames = {}
for line in open(pc.repo / 'docs/re/skeletons/navi_player_adult.txt'):
    p = line.split()
    if len(p) >= 2 and p[0].isdigit() and int(p[0]) < 2048: nnames[int(p[0])] = p[1]
nidx = {v: k for k, v in nnames.items()}
ang = lambda a, b: np.degrees(2 * np.arccos(min(1, abs(np.dot(a, b)))))
print('--- Navi: model pose (drawn, rel marker) A vs B, and final local A vs B')
rows = []
for nm, i in nidx.items():
    if i >= nn: continue
    da = ang(rel(A['nP'], i, 1)[1], rel(B['nP'], i, 1)[1]); fl = ang(localq(A['nF'], i), localq(B['nF'], i))
    rows.append((da, nm, fl))
rows.sort(reverse=True)
for r in rows[:12]: print('  %-22s drawn-model diff %5.1f   local diff %5.1f' % (r[1], r[0], r[2]))
print('--- Human: drawn rel root A vs B, final local A vs B')
rows = []
for nm, i in hidx.items():
    if i >= hn or re.search('pilot|End|target', nm): continue
    da = ang(rel(A['hP'], i, 0)[1], rel(B['hP'], i, 0)[1]); fl = ang(localq(A['hF'], i), localq(B['hF'], i))
    rows.append((da, nm, fl))
rows.sort(reverse=True)
for r in rows[:16]: print('  %-22s drawn diff %5.1f   local diff %5.1f' % (r[1], r[0], r[2]))
print('--- positions in the entity frame (A | B)')
for nm in ('C_pelvis', 'L_foot', 'R_foot', 'L_lowerLeg', 'R_lowerLeg', 'R_hand'):
    print('  human %-10s %s | %s' % (nm, np.round(rel(A['hP'], hidx[nm], 0)[0], 2), np.round(rel(B['hP'], hidx[nm], 0)[0], 2)))
    print('  navi  %-10s %s | %s' % (nm, np.round(rel(A['nP'], nidx[nm], 1)[0], 2), np.round(rel(B['nP'], nidx[nm], 1)[0], 2)))
