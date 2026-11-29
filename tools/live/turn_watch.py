#!/usr/bin/env python3
"""While the player turns in place: every bone's rotation (scale removed) and position in each
character's own frame, human and Na'vi, compared with the first sample. Flags bones whose rotation
changes on the human but not on the Na'vi (a heading-dependent fault).
Usage: turn_watch.py <human agent> <navi agent> <seconds>"""
import sys, re, time, numpy as np
sys.path.insert(0, __file__.rsplit('/', 1)[0])
import pose_compare as pc
src = open(__file__.rsplit('/', 1)[0] + '/match_by_name.py').read()
exec(src.split("TA, TI, SA, SI")[0].split("import pose_compare as pc")[1])
HA, NA, secs = sys.argv[1], sys.argv[2], float(sys.argv[3])
hn_, nn_ = 411, 192
hnames = pc.names_of(pc.repo / 'docs/re/skeletons/human_ca_rda_trp_01.txt'); hidx = {v: k for k, v in hnames.items()}
nnames = {}
for line in open(pc.repo / 'docs/re/skeletons/navi_player_adult.txt'):
    p = line.split()
    if len(p) >= 2 and p[0].isdigit() and int(p[0]) < 2048: nnames[int(p[0])] = p[1]
nidx = {v: k for k, v in nnames.items()}
main = ['C_pelvis','C_spine_01','C_spine_02','C_spine_03','C_spine_04','C_neck_01','C_neck_02','C_head','L_shoulder','L_upperArm','L_lowerArm','L_hand',
        'R_shoulder','R_upperArm','R_lowerArm','R_hand','L_upperLeg','L_lowerLeg','L_foot','L_toeBase','R_upperLeg','R_lowerLeg','R_foot','R_toeBase']
def sample():
    for _ in range(3):
        out = pc.console('rf %s+0xA0 1' % NA, 'echo H', *['r [[[%s+0x1A8]+0x4F8]]+0x%x 0x%x' % (HA, o, min(0x1000, hn_*64-o)) for o in range(0, hn_*64, 0x1000)],
                         'echo N', *['r [[[%s+0x1A8]+0x4F8]]+0x%x 0x%x' % (NA, o, min(0x1000, nn_*64-o)) for o in range(0, nn_*64, 0x1000)])
        h = float(re.findall(r'\+000\s+([-\d.e]+)', out.split('> echo H')[0])[-1])
        a = pc.blob(out.split('> echo H')[1].split('> echo N')[0]); b = pc.blob(out.split('> echo N')[1])
        if len(a) >= hn_*64 and len(b) >= nn_*64:
            return np.degrees(h), np.frombuffer(a[:hn_*64], dtype='<f4').reshape(hn_, 16), np.frombuffer(b[:nn_*64], dtype='<f4').reshape(nn_, 16)
    return None
def frame(P, i, m):
    R = from_rows(P[m]); return qmul(cj(R), from_rows(P[i])), qrot(cj(R), P[i][12:15] - P[m][12:15])
ang = lambda a, b: np.degrees(2 * np.arccos(min(1, abs(np.dot(a, b)))))
first = None; t0 = time.time(); worst = {}
while time.time() - t0 < secs:
    s = sample()
    if not s: continue
    h, H, N = s
    cur = {nm: (frame(H, hidx[nm], 0), frame(N, nidx[nm], 1)) for nm in main}
    if first is None:
        first = cur; print('reference at heading %.0f' % h); continue
    line = []
    for nm in main:
        (hq, hp), (nq, np_) = cur[nm]; (hq0, hp0), (nq0, np0) = first[nm]
        dh, dn = ang(hq, hq0), ang(nq, nq0)
        lead = dh - dn
        if lead > worst.get(nm, (0, 0))[0]: worst[nm] = (lead, h)
        if lead > 8: line.append('%s h%.0f/n%.0f' % (nm, dh, dn))
    print('heading %6.0f  %s' % (h, ' '.join(line) if line else 'human follows the Navi'))
print('--- bones changing on the human more than on the Navi (worst, at heading):')
for nm, (lead, h) in sorted(worst.items(), key=lambda kv: -kv[1][0])[:12]:
    print('  %-12s +%.0f deg at heading %.0f' % (nm, lead, h))
