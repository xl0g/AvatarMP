"""Cut a part out of a recording (code/server/src/features/recording/recording_service.h format).

trim_rec.py <in.rec> <out.rec> <from_s> [<to_s>]   keep [from, to] seconds; the state in force at
`from` (latest pose, look, weapon, mount and animation state of each part) is put at time 0.
trim_rec.py <in.rec> --list                       list the mount records (time, first bytes)."""
import struct, sys

def read(path):
    d = open(path, 'rb').read()
    p = 4 + 2 * 4
    start = struct.unpack_from('<q', d, p)[0]; p += 8
    p += 8
    name_len = struct.unpack_from('<H', d, p)[0]; p += 2 + name_len
    header, recs = bytearray(d[:p]), []
    while p + 9 <= len(d):
        t, ms, size = struct.unpack_from('<BII', d, p)
        if p + 9 + size > len(d):
            break
        recs.append((t, ms, d[p + 9:p + 9 + size]))
        p += 9 + size
    return header, start, recs

def main():
    header, start, recs = read(sys.argv[1])
    if sys.argv[2] == '--list':
        for t, ms, payload in recs:
            if t == 4:
                print(f'{ms / 1000:8.2f} s  mount {payload[:8].hex()}')
        print(f'{len(recs)} records, {recs[-1][1] / 1000:.1f} s')
        return
    out, frm = sys.argv[2], int(float(sys.argv[3]) * 1000)
    to = int(float(sys.argv[4]) * 1000) if len(sys.argv) > 4 else None
    state = {}
    kept = []
    for t, ms, payload in recs:
        if ms < frm:
            key = (t, payload[0]) if t == 5 and payload else (t, None)
            if t in (1, 2, 3, 4, 5):
                state[key] = payload
            continue
        if to is not None and ms > to:
            break
        kept.append((t, ms - frm, payload))
    struct.pack_into('<q', header, 4 + 2 * 4, start + frm)
    with open(out, 'wb') as f:
        f.write(header)
        for (t, _), payload in sorted(state.items(), key=lambda kv: kv[0][0]):
            f.write(struct.pack('<BII', t, 0, len(payload)) + payload)
        for t, ms, payload in kept:
            f.write(struct.pack('<BII', t, ms, len(payload)) + payload)
    print(f'{out}: {len(state)} state records at 0, {len(kept)} records, {kept[-1][1] / 1000 if kept else 0:.1f} s')

main()
