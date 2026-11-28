#!/usr/bin/env python3
"""Which composition order turns an agent's local pose into its model-space bone matrices.
Usage: order_check.py <agent> <instance>. Local pose lanes: rotations (w,z,y,x), translations (-,z,y,x).
Model matrices: *(*(agent+0x1A8)+0x4F8) = {float4x4 *; u32 count}, row-major, rows = axes."""
import sys, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc

def qmul(a, b):
    w1, x1, y1, z1 = a; w2, x2, y2, z2 = b
    return np.array([w1*w2-x1*x2-y1*y2-z1*z2, w1*x2+x1*w2+y1*z2-z1*y2, w1*y2-x1*z2+y1*w2+z1*x2, w1*z2+x1*y2-y1*x2+z1*w2])
def qmat(q):
    w, x, y, z = q / np.linalg.norm(q)
    return np.array([[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)], [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)], [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]])

agent, inst = sys.argv[1], sys.argv[2]
par, n = pc.skeleton(inst)
for attempt in range(4):
    out = pc.console('echo A', *['r [%s+0x1420]+0x%x 0x%x' % (inst, o, min(0x1000, n*16-o)) for o in range(0, n*16, 0x1000)],
                     'echo B', *['r [[[%s+0x1A8]+0x4F8]]+0x%x 0x%x' % (agent, o, min(0x1000, n*64-o)) for o in range(0, n*64, 0x1000)])
    parts = out.split('> echo ')
    a = pc.blob(parts[1]); b = pc.blob(parts[2])
    if len(a) >= n*16 and len(b) >= n*64: break
q = np.frombuffer(a[:n*16], dtype='<f4').reshape(n, 4).astype(float)[:, [0, 3, 2, 1]]
M = np.frombuffer(b[:n*64], dtype='<f4').reshape(n, 4, 4).astype(float)
for name, order in (('parent*local', 0), ('local*parent', 1)):
    W = [None]*n
    def solve(i):
        if W[i] is not None: return W[i]
        l = qmat(q[i])
        if par[i] < 0: W[i] = l
        else:
            p = solve(par[i]); W[i] = p @ l if order == 0 else l @ p
        return W[i]
    errs = []
    root = 1
    for i in range(n):
        if par[i] < 0: continue
        # model rotation relative to the pelvis, both sides; drawn: rows are axes -> column matrix = M^T
        drawn = M[root][:3, :3].T.T @ M[i][:3, :3].T if False else (M[root][:3, :3].T).T @ (M[i][:3, :3].T)
        mine = solve(root).T @ solve(i)
        errs.append(np.abs(drawn - mine).max())
    print('%-13s median %.4f  under 0.01: %d of %d' % (name, np.median(errs), sum(e < 0.01 for e in errs), len(errs)))
    if order == 0:
        names = pc.names_of(pc.repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt')
        idxs = [i for i in range(n) if par[i] >= 0]
        worst = sorted(zip(errs, idxs), reverse=True)[:25]
        for e, i in worst: print('    %.3f %s' % (e, names.get(i, i)))
