"""How smoothly a remote rider's replica moves, from per-frame positions the live console sampled:
   tools/live/console.sh -t 20 'loop 400 1 rf r0+0x94 3' > samples.txt
   python3 tools/live/ride_smoothness.py samples.txt
Speed jitter: the mean change of speed from one frame to the next over the mean speed (0 for a
steady gallop). Prints it with the speed spread, over the frames that moved."""
import math, re, statistics, sys

pts = []
for line in open(sys.argv[1], encoding='utf-8', errors='replace'):
    m = re.match(r'\[(\d+):(\d+):([\d.]+)\]\s+\+000\s+(\S+) (\S+) (\S+)', line)
    if m:
        pts.append((int(m[1]) * 3600 + int(m[2]) * 60 + float(m[3]), float(m[4]), float(m[5]), float(m[6])))
speeds = [math.dist(a[1:], b[1:]) / (b[0] - a[0]) for a, b in zip(pts, pts[1:]) if b[0] > a[0]]
moving = [v for v in speeds if v > 2.0]
if len(moving) < 20:
    sys.exit(f'{len(moving)} moving frames of {len(speeds)}: not enough (was the rider galloping?)')
jitter = statistics.mean(abs(b - a) for a, b in zip(moving, moving[1:])) / statistics.mean(moving)
q = sorted(moving)
print(f'{len(moving)} moving frames: speed median {q[len(q) // 2]:.1f} m/s, p10 {q[len(q) // 10]:.1f}, p90 {q[len(q) * 9 // 10]:.1f}; '
      f'frame-to-frame speed jitter {jitter:.2f}')
