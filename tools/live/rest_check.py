#!/usr/bin/env python3
"""Check the skeleton rest matrices (*(instance+0x2840), 0x50 bytes a bone: a 4x4 row-major model-space
matrix, then a scale) against the live local translations: which quaternion convention fits."""
import sys, re, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc

def rest(instance, count):
    return np.frombuffer(pc.read_bytes('[%s+0x2840]' % instance, count * 0x50), dtype='<f4').reshape(count, 20).astype(float)

def check(instance):
    par, n = pc.skeleton(instance)
    R = rest(instance, n)
    t = np.frombuffer(pc.read_bytes('[%s+0x1410]' % instance, n * 16), dtype='<f4').reshape(n, 4).astype(float)
    errs = {'rows': [], 'cols': []}
    for b in range(n):
        p = par[b]
        if p < 0: continue
        M = R[p][:16].reshape(4, 4); d = R[b][12:15] - R[p][12:15]
        lt = t[b][1:]
        errs['rows'].append(np.linalg.norm(lt @ M[:3, :3] - d))
        errs['cols'].append(np.linalg.norm(M[:3, :3] @ lt - d))
    for k, v in errs.items():
        print(instance, k, 'median err %.4f  max %.4f' % (np.median(v), np.max(v)))

for inst in sys.argv[1:]:
    check(inst)
