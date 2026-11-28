#!/usr/bin/env python3
"""Compare the retargeted human's pose with the Na'vi's, bone by bone, on the running game.

Usage: tools/live/pose_compare.py <human instance> <navi instance> [samples] [interval ms]
Instances: the agents' animation instances (trace.log "retarget: agent ...'s animation instance").
Reads both local poses (rotations +0x1420 w first, translations +0x1410 pad,x,y,z) and parent lists
(*(instance+0x60)+0x80) through the live console, builds model space (world = parent * local), and
prints, for each bone both skeletons share by name (docs/re/skeletons/*.txt), the angle between its
direction (from its parent) in the two, plus foot and pelvis heights. docs/re/play_as_human.md 11.5.
"""
import re, subprocess, sys, pathlib
import numpy as np

repo = pathlib.Path(__file__).resolve().parents[2]

def console(*commands):
    out = subprocess.run([str(repo / 'tools/live/console.sh'), '-t', '60', *commands], capture_output=True, text=True).stdout
    return out

def blob(text):
    b = bytearray()
    for line in text.splitlines():
        m = re.search(r'\]\s+\+[0-9a-f]+\s+(.*)', line)
        if m:
            for w in m.group(1).split():
                b += bytes.fromhex(w)
    return bytes(b)

def read_bytes(expr, size):
    cmds = []
    for off in range(0, size, 0x1000):
        cmds.append('r %s+0x%x 0x%x' % (expr, off, min(0x1000, size - off)))
    return blob(console(*cmds))[:size]

def names_of(path):
    names = {}
    for line in open(path):
        p = line.split()
        if len(p) >= 2:
            try:
                names[int(p[0]) & 0xFFFF] = p[1]
            except ValueError:
                pass
    return names

def skeleton(instance):
    qwords = re.findall(r'\+[0-9a-f]+\s+([0-9a-f]{16})', console('rq [%s+0x60]+0x80 2' % instance))
    ptr, count = int(qwords[0], 16), int(qwords[1], 16) & 0xFFFFFFFF
    parents = list(np.frombuffer(read_bytes('0x%x' % ptr, count * 2), dtype='<i2'))
    return parents, count

def poses(human, hn, navi, nn):
    """Both local poses in one console batch, so they come from the same moment."""
    cmds = []
    for inst, count in ((human, hn), (navi, nn)):
        for arr in ('0x1420', '0x1410'):
            cmds.append('echo PART')
            size = count * 16
            for off in range(0, size, 0x1000):
                cmds.append('r [%s+%s]+0x%x 0x%x' % (inst, arr, off, min(0x1000, size - off)))
    for attempt in range(4):  # the console log is sometimes read before it is all written
        parts = console(*cmds).split('> echo PART')[1:]
        if len(parts) == 4 and all(len(blob(p)) >= c * 16 for p, c in zip(parts, (hn, hn, nn, nn))):
            break
    out = []
    for part, count in zip(parts, (hn, hn, nn, nn)):
        # Lanes reversed in memory: rotations (w, z, y, x), translations (-, z, y, x).
        out.append(np.frombuffer(blob(part)[:count * 16], dtype='<f4').reshape(count, 4).astype(float)[:, [0, 3, 2, 1]])
    return out

def qmul(a, b):
    w1, x1, y1, z1 = a; w2, x2, y2, z2 = b
    return np.array([w1*w2-x1*x2-y1*y2-z1*z2, w1*x2+x1*w2+y1*z2-z1*y2, w1*y2-x1*z2+y1*w2+z1*x2, w1*z2+x1*y2-y1*x2+z1*w2])

def qrot(q, v):
    return qmul(qmul(q, np.array([0, *v])), q * np.array([1, -1, -1, -1]))[1:]

def world(q, t, par):
    n = len(par); W = [None]*n; P = [None]*n; done = [False]*n
    def solve(i):
        if done[i]: return
        lq = q[i] / np.linalg.norm(q[i]); lt = t[i][1:]
        if par[i] < 0:
            W[i], P[i] = lq, lt
        else:
            solve(par[i]); W[i] = qmul(W[par[i]], lq); P[i] = P[par[i]] + qrot(W[par[i]], lt)
        done[i] = True
    for i in range(n): solve(i)
    return W, P

def main():
    human, navi = sys.argv[1], sys.argv[2]
    hpar, hn = skeleton(human); npar, nnc = skeleton(navi)
    hnames = names_of(repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt')
    nnames = {}
    for line in open(repo / 'docs/re/skeletons/navi_player_adult.txt'):
        p = line.split()
        if len(p) >= 2 and p[0].isdigit(): nnames[int(p[0])] = p[1]
    hidx = {v: k for k, v in hnames.items()}; nidx = {v: k for k, v in nnames.items()}
    hq, ht, nq, nt = poses(human, hn, navi, nnc)
    # The Na'vi's marker is drawn over its whole model: its other roots (the pelvis) hang from it here.
    marker = nidx.get('Marker')
    if marker is not None:
        npar = [marker if (p < 0 and i != marker and nnames.get(i) != 'CameraMarker') else p for i, p in enumerate(npar)]
    HW, HP = world(hq, ht, hpar); NW, NP = world(nq, nt, npar)
    rows = []
    for name, hi in hidx.items():
        ni = nidx.get(name)
        if ni is None or hi >= hn or ni >= nnc: continue
        hp, np_ = hpar[hi], npar[ni]
        if hp < 0 or np_ < 0: continue
        vh, vn = HP[hi] - HP[hp], NP[ni] - NP[np_]
        if np.linalg.norm(vh) < 1e-3 or np.linalg.norm(vn) < 1e-3: continue
        a = np.degrees(np.arccos(np.clip(vh @ vn / np.linalg.norm(vh) / np.linalg.norm(vn), -1, 1)))
        rows.append((a, name, hnames.get(hp, '?'), nnames.get(np_, '?')))
    rows.sort(reverse=True)
    print('bone direction, human vs Na\'vi: median %.1f deg over %d bones' % (np.median([r[0] for r in rows]), len(rows)))
    for r in rows[:25]:
        print('  %6.1f  %-26s from %s%s' % (r[0], r[1], r[2], '' if r[2] == r[3] else ' (Na\'vi: from %s)' % r[3]))
    for n in ('C_pelvis', 'L_foot', 'R_foot', 'C_head', 'L_hand', 'R_hand'):
        if n in hidx and n in nidx:
            print('  %-8s human %s  navi %s' % (n, HP[hidx[n]].round(2), NP[nidx[n]].round(2)))

if __name__ == '__main__':
    main()

def legs(human, navi):
    """Knee bend and thigh direction, both legs, both skeletons."""
    hpar, hn = skeleton(human); npar, nnc = skeleton(navi)
    hnames = names_of(repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt')
    nnames = {}
    for line in open(repo / 'docs/re/skeletons/navi_player_adult.txt'):
        p = line.split()
        if len(p) >= 2 and p[0].isdigit(): nnames[int(p[0])] = p[1]
    hidx = {v: k for k, v in hnames.items()}; nidx = {v: k for k, v in nnames.items()}
    hq, ht, nq, nt = poses(human, hn, navi, nnc)
    HW, HP = world(hq, ht, hpar); NW, NP = world(nq, nt, npar)
    ang = lambda u, v: np.degrees(np.arccos(np.clip(u @ v / np.linalg.norm(u) / np.linalg.norm(v), -1, 1)))
    for side in 'LR':
        for P, idx, who in ((HP, hidx, 'human'), (NP, nidx, 'navi ')):
            hip, knee, foot = P[idx[side + '_upperLeg']], P[idx[side + '_lowerLeg']], P[idx[side + '_foot']]
            print('%s %s: knee bend %5.1f  thigh %s  shin %s' % (side, who, ang(knee - hip, foot - knee), ((knee - hip) / np.linalg.norm(knee - hip)).round(2), ((foot - knee) / np.linalg.norm(foot - knee)).round(2)))
