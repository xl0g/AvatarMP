#!/usr/bin/env python3
"""Which component order the pose arrays (+0x1420 rotations, +0x1410 translations) use, against the
rest local matrices (*(instance+0x2840), 0x50 a bone, rows = axes, then translation): for bones whose
pose equals their rest, find the quaternion lane order and matrix convention that reproduce it."""
import sys, itertools, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc

def quat_to_rows(q):  # q = (w, x, y, z), returns matrix whose ROWS are the rotated axes (row-vector convention)
    w, x, y, z = q
    m = np.array([[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)],
                  [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)],
                  [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]])  # column-vector matrix
    return m

inst = sys.argv[1]
par, n = pc.skeleton(inst)
R = np.frombuffer(pc.read_bytes('[%s+0x2840]' % inst, n * 0x50), dtype='<f4').reshape(n, 20).astype(float)
q = np.frombuffer(pc.read_bytes('[%s+0x1420]' % inst, n * 16), dtype='<f4').reshape(n, 4).astype(float)
t = np.frombuffer(pc.read_bytes('[%s+0x1410]' % inst, n * 16), dtype='<f4').reshape(n, 4).astype(float)
# translations: which lane permutation of t matches rest row 3
best = {}
for perm in itertools.permutations(range(4), 3):
    e = np.median([np.linalg.norm(t[b][list(perm)] - R[b][12:15]) for b in range(n)])
    best[perm] = e
print('translation lanes (x,y,z of rest) <- pose lanes:', sorted(best.items(), key=lambda kv: kv[1])[:3])
res = []
for perm in itertools.permutations(range(4)):
    for signs in itertools.product([1, -1], repeat=3):
        for transpose in (False, True):
            errs = []
            for b in range(n):
                qq = q[b][list(perm)] * np.array([1, *signs])
                if abs(np.linalg.norm(qq) - 1) > 0.01: continue
                m = quat_to_rows(qq / np.linalg.norm(qq))
                if transpose: m = m.T
                errs.append(np.abs(m - R[b][:12].reshape(3, 4)[:, :3]).max())
            if errs:
                res.append((np.sum(np.array(errs) < 1e-3), perm, signs, transpose))
res.sort(reverse=True)
print('bones at rest matched, best conventions (count, lanes (w,x,y,z) <- pose, signs, transposed):')
for r in res[:6]: print('  ', r)
