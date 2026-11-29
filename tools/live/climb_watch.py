#!/usr/bin/env python3
"""Records, a few times a second, the Na'vi and the human: entity position, and world positions of the
pelvis, hands and feet (drawn matrices). Prints jumps of the human's place and how its ends sit against
the Na'vi's. Usage: climb_watch.py <human agent> <navi agent> <seconds>"""
import sys, re, time, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc
HA, NA, secs = sys.argv[1], sys.argv[2], float(sys.argv[3])
hnames = pc.names_of(pc.repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt'); hidx = {v: k for k, v in hnames.items()}
nnames = {}
for line in open(pc.repo / 'docs/re/skeletons/navi_player_adult.txt'):
    p = line.split()
    if len(p) >= 2 and p[0].isdigit() and int(p[0]) < 192: nnames[int(p[0])] = p[1]
nidx = {v: k for k, v in nnames.items()}
bones = ['C_pelvis', 'L_hand', 'R_hand', 'L_foot', 'R_foot']
def read():
    cmds = ['rf %s+0x94 4' % NA, 'rf %s+0x94 4' % HA]
    for nm in bones:
        cmds.append('rf [[[%s+0x1A8]+0x4F8]]+%d*64+48 3' % (NA, nidx[nm]))
        cmds.append('rf [[[%s+0x1A8]+0x4F8]]+%d*64+48 3' % (HA, hidx[nm]))
    cmds += ['rf [[[%s+0x1A8]+0x4F8]]+48 3' % NA, 'rf [[[%s+0x1A8]+0x4F8]]+48 3' % HA]  # bone 0: entity-ish origin in the drawn space
    out = pc.console(*cmds)
    vals = [list(map(float, m.split())) for m in re.findall(r'\+000\s+(.*)', out)]
    return vals
t0 = time.time(); prev = None
print('   t   navi(x y z h)              human(x y z h)          dPlace  | pelvis dy (h-n) | feet dy L R | hands dy L R')
while time.time() - t0 < secs:
    v = read()
    if len(v) < 2 + 2 * len(bones) + 2: continue
    n, h = v[0], v[1]
    ends = v[2:2 + 2 * len(bones)]; nO, hO = v[-2], v[-1]
    def rel(i, who):  # position relative to own drawn origin (bone 0), so sector offsets cancel
        o = nO if who == 0 else hO
        p = ends[2 * i + who]; return np.array(p) - np.array(o)
    jump = 0 if prev is None else np.linalg.norm(np.array(h[:3]) - np.array(prev[:3]))
    prev = h
    pel = rel(0, 1)[1] - rel(0, 0)[1]
    fl, fr = rel(3, 1)[1] - rel(3, 0)[1], rel(4, 1)[1] - rel(4, 0)[1]
    hl, hr = rel(1, 1)[1] - rel(1, 0)[1], rel(2, 1)[1] - rel(2, 0)[1]
    print('%5.1f  %7.1f %6.2f %7.1f %5.0f   %7.1f %6.2f %7.1f %5.0f  %5.2f  |  %5.2f  | %5.2f %5.2f | %5.2f %5.2f' % (
        time.time() - t0, n[0], n[1], n[2], np.degrees(n[3]), h[0], h[1], h[2], np.degrees(h[3]), jump, pel, fl, fr, hl, hr))
    time.sleep(0.15)
