#!/usr/bin/env python3
"""Target drawn pose against source drawn pose, bones matched by global name id (each skeleton's
name map: *(*(instance+0x60)+0xD8) = {int nameId, int bone (low 16 bits)} pairs, count +0xE0).
Positions relative to each one's marker, target scaled to the source's leg length.
Usage: match_by_name.py <target agent> <target instance> <source agent> <source instance>"""
import sys, re, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc
def qmul(a, b):
    w1, x1, y1, z1 = a; w2, x2, y2, z2 = b
    return np.array([w1*w2-x1*x2-y1*y2-z1*z2, w1*x2+x1*w2+y1*z2-z1*y2, w1*y2-x1*z2+y1*w2+z1*x2, w1*z2+x1*y2-y1*x2+z1*w2])
cj = lambda q: q * np.array([1, -1, -1, -1])
def qrot(q, v): return qmul(qmul(q, np.array([0, *v])), cj(q))[1:]
def from_rows(r):
    m = np.array(r[:12], dtype=float).reshape(3, 4)[:, :3]
    m = (m / np.linalg.norm(m, axis=1, keepdims=True)).T  # rows normalised: scale out
    w = np.sqrt(max(0, 1 + m[0,0] + m[1,1] + m[2,2])) / 2
    x = np.copysign(np.sqrt(max(0, 1 + m[0,0] - m[1,1] - m[2,2])) / 2, m[2,1] - m[1,2])
    y = np.copysign(np.sqrt(max(0, 1 - m[0,0] + m[1,1] - m[2,2])) / 2, m[0,2] - m[2,0])
    z = np.copysign(np.sqrt(max(0, 1 - m[0,0] - m[1,1] + m[2,2])) / 2, m[1,0] - m[0,1])
    q = np.array([w, x, y, z]); return q / np.linalg.norm(q)
def namemap(inst):
    q = re.findall(r'\+[0-9a-f]+\s+([0-9a-f]{16})', pc.console('rq [%s+0x60]+0xD8 2' % inst))
    ptr, cnt = int(q[0], 16), int(q[1], 16) & 0xffffffff
    raw = np.frombuffer(pc.read_bytes('0x%x' % ptr, cnt * 8), dtype='<i4').reshape(cnt, 2)
    return {int(a): int(b) & 0xFFFF for a, b in raw}
def drawn(agent, n):
    for _ in range(4):
        b = pc.blob(pc.console(*['r [[[%s+0x1A8]+0x4F8]]+0x%x 0x%x' % (agent, o, min(0x1000, n*64-o)) for o in range(0, n*64, 0x1000)]))
        if len(b) >= n*64: return np.frombuffer(b[:n*64], dtype='<f4').reshape(n, 16)
TA, TI, SA, SI = sys.argv[1:5]
tpar, tn = pc.skeleton(TI); spar, sn = pc.skeleton(SI)
tm, sm = namemap(TI), namemap(SI)
snames = {}
for line in open(pc.repo / 'docs/re/skeletons/navi_player_adult.txt'):
    p = line.split()
    if len(p) >= 2 and p[0].isdigit() and int(p[0]) < 2048: snames[int(p[0])] = p[1]
Pt, Ps = drawn(TA, tn), drawn(SA, sn)
sid = {v: k for k, v in sm.items()}  # source bone -> name id
def rel(P, i, m):
    return qrot(cj(from_rows(P[m])), P[i][12:15] - P[m][12:15]), qmul(cj(from_rows(P[m])), from_rows(P[i]))
smark = 1
tmark = tm.get(sid[smark])
print('markers: source %d, target %s' % (smark, tmark))
rows = []
for name in ('C_pelvis', 'C_spine_04', 'C_neck_01', 'C_head', 'L_shoulder', 'L_upperArm', 'L_lowerArm', 'L_hand', 'R_shoulder', 'R_upperArm', 'R_lowerArm', 'R_hand', 'L_upperLeg', 'L_lowerLeg', 'L_foot', 'R_upperLeg', 'R_lowerLeg', 'R_foot'):
    sb = {v: k for k, v in snames.items()}[name]
    tb = tm.get(sid.get(sb))
    if tb is None: print(name, 'not in target'); continue
    tp, tq = rel(Pt, tb, tmark); sp, sq = rel(Ps, sb, smark)
    print('%-11s target %s  source %s  rot diff %5.1f' % (name, np.round(tp, 2), np.round(sp, 2), np.degrees(2*np.arccos(min(1, abs(np.dot(tq, sq)))))))
print('--- segment directions (unit vectors, marker frame)')
segs = [('C_pelvis','C_spine_04'),('C_spine_04','C_neck_01'),('C_neck_01','C_head'),('L_shoulder','L_upperArm'),('L_upperArm','L_lowerArm'),('L_lowerArm','L_hand'),
        ('R_shoulder','R_upperArm'),('R_upperArm','R_lowerArm'),('R_lowerArm','R_hand'),('L_upperLeg','L_lowerLeg'),('L_lowerLeg','L_foot'),('R_upperLeg','R_lowerLeg'),('R_lowerLeg','R_foot'),
        ('L_foot','L_toeBase'),('R_foot','R_toeBase'),('L_hand','L_fingerMiddle_01'),('R_hand','R_fingerMiddle_01')]
byname = {v: k for k, v in snames.items()}
for a, b in segs:
    sa, sb_ = byname[a], byname[b]
    ta, tb = tm.get(sid.get(sa)), tm.get(sid.get(sb_))
    if ta is None or tb is None: print(a, b, 'missing'); continue
    d1 = rel(Pt, tb, tmark)[0] - rel(Pt, ta, tmark)[0]; d2 = rel(Ps, sb_, smark)[0] - rel(Ps, sa, smark)[0]
    ang = np.degrees(np.arccos(np.clip(d1 @ d2 / np.linalg.norm(d1) / np.linalg.norm(d2), -1, 1)))
    print('  %-24s %5.1f deg' % (a + '->' + b, ang))
print('--- joint angles (deg), target vs source')
def P_(P, i, m): return rel(P, i, m)[0]
for a, b, c in [('L_upperLeg','L_lowerLeg','L_foot'),('R_upperLeg','R_lowerLeg','R_foot'),('L_upperArm','L_lowerArm','L_hand'),('R_upperArm','R_lowerArm','R_hand'),('C_spine_04','C_neck_01','C_head')]:
    def angle(P, idxs, m):
        pa, pb, pc_ = (P_(P, i, m) for i in idxs)
        u, v = pb - pa, pc_ - pb
        return np.degrees(np.arccos(np.clip(u @ v / np.linalg.norm(u) / np.linalg.norm(v), -1, 1)))
    s_ids = [byname[x] for x in (a, b, c)]; t_ids = [tm.get(sid.get(x)) for x in s_ids]
    print('  %-12s target %5.1f  source %5.1f' % (b, angle(Pt, t_ids, tmark), angle(Ps, s_ids, smark)))
