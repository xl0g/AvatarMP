#!/usr/bin/env python3
"""Twist (turn about the bone's own axis, the local y) and swing of each main bone against its rest,
from the final pose. Usage: twists.py <instance>"""
import sys, re, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc
src = open(__file__.rsplit('/', 1)[0] + '/match_by_name.py').read()
exec(src.split("TA, TI, SA, SI")[0].split("import pose_compare as pc")[1])
I = sys.argv[1]
par, n = pc.skeleton(I)
names = pc.names_of(pc.repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt')
F = np.frombuffer(pc.read_bytes('[%s+0x2840]' % I, n*0x50), dtype='<f4').reshape(n, 20)
R = np.frombuffer(pc.read_bytes('[%s+0x1490]' % I, n*0x60), dtype='<f4').reshape(n, 24)
rows = []
for i in range(n):
    nm = names.get(i, '?')
    if re.search('twist|bend|expand|driver|pilot|End|target|Pedal|eapon|finger', nm): continue
    rl = R[i][[4, 7, 6, 5]]; rl /= np.linalg.norm(rl)
    d = qmul(cj(rl), from_rows(F[i]))
    if d[0] < 0: d = -d
    tw = np.degrees(2 * np.arctan2(d[2], d[0]))
    sw = np.degrees(2 * np.arccos(min(1, np.sqrt(d[0]**2 + d[2]**2))))
    rows.append((abs(tw), nm, round(tw, 1), round(sw, 1)))
rows.sort(reverse=True)
for r in rows[:16]: print('  %-14s twist %6.1f  swing %6.1f' % r[1:])
