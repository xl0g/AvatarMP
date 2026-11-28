#!/usr/bin/env python3
"""Per bone: the target's drawn rotation (agent matrices) against its final local pose composed
(instance+0x2840), both relative to the root marker. Shows what runs after the pose (IK, look-at).
Usage: drawn_vs_final.py <agent> <instance>"""
import sys, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc
def qmul(a, b):
    w1, x1, y1, z1 = a; w2, x2, y2, z2 = b
    return np.array([w1*w2-x1*x2-y1*y2-z1*z2, w1*x2+x1*w2+y1*z2-z1*y2, w1*y2-x1*z2+y1*w2+z1*x2, w1*z2+x1*y2-y1*x2+z1*w2])
cj = lambda q: q * np.array([1, -1, -1, -1])
def from_rows(r):
    m = np.array(r[:12], dtype=float).reshape(3, 4)[:, :3]
    m = (m / np.linalg.norm(m, axis=1, keepdims=True)).T  # rows normalised: scale out
    w = np.sqrt(max(0, 1 + m[0,0] + m[1,1] + m[2,2])) / 2
    x = np.copysign(np.sqrt(max(0, 1 + m[0,0] - m[1,1] - m[2,2])) / 2, m[2,1] - m[1,2])
    y = np.copysign(np.sqrt(max(0, 1 - m[0,0] + m[1,1] - m[2,2])) / 2, m[0,2] - m[2,0])
    z = np.copysign(np.sqrt(max(0, 1 - m[0,0] - m[1,1] + m[2,2])) / 2, m[1,0] - m[0,1])
    q = np.array([w, x, y, z]); return q / np.linalg.norm(q)
A, I = sys.argv[1], sys.argv[2]
par, n = pc.skeleton(I)
for _ in range(4):
    out = pc.console('echo A', *['r [[[%s+0x1A8]+0x4F8]]+0x%x 0x%x' % (A, o, min(0x1000, n*64-o)) for o in range(0, n*64, 0x1000)],
                     'echo B', *['r [%s+0x2840]+0x%x 0x%x' % (I, o, min(0x1000, n*0x50-o)) for o in range(0, n*0x50, 0x1000)])
    a, b = out.split('> echo B'); a = pc.blob(a.split('> echo A')[1]); b = pc.blob(b)
    if len(a) >= n*64 and len(b) >= n*0x50: break
P = np.frombuffer(a[:n*64], dtype='<f4').reshape(n, 16); F = np.frombuffer(b[:n*0x50], dtype='<f4').reshape(n, 20)
names = pc.names_of(pc.repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt')
Wd = [from_rows(P[i]) for i in range(n)]
L = [from_rows(F[i]) for i in range(n)]
W = [None]*n
def s(i):
    if W[i] is None: W[i] = L[i] if par[i] < 0 else qmul(s(par[i]), L[i])
    return W[i]
root = 0
rows = []
for i in range(n):
    d = qmul(cj(Wd[root]), Wd[i]); f = qmul(cj(s(root)), s(i))
    rows.append((np.degrees(2*np.arccos(min(1, abs(np.dot(d, f))))), names.get(i, i)))
rows.sort(key=lambda r: -r[0])
print('drawn vs final-local, relative to the root: median %.1f' % np.median([r[0] for r in rows]))
for r in rows[:30]: print('  %6.1f %s' % r)
