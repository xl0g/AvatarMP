"""Name the game addresses of a crash report or trace: the nearest known function at or before each.

  python3 -I tools/re/symbolize.py AvatarMP/crashes/20261125-201500.txt
  python3 -I tools/re/symbolize.py AvatarMP/trace.log
  python3 -I tools/re/symbolize.py afop.exe+18cdb90 0x1418CDB90
  grep crash: trace.log | python3 -I tools/re/symbolize.py -

Each line holding an address is printed, then one line per address under it. Addresses are
`afop.exe+<hex>` (the client's DescribeAddress), or absolute (0x14xxxxxxx, or 16 digits as %p prints
them), taken against the game's base 0x140000000 unless the input says otherwise ("afop.exe loaded
at ...", a crash report's third line) or --base is given.

The names are the ones the repository already has, best effort:
  tools/re/trace_sets/*.txt   "<va> Name" lines
  code/**/*.{h,cpp}           kSomethingRva = 0x...; gFn = reinterpret_cast<Fn_t>(gBase + 0x...)
  docs/re/**/*.md             a name next to a 0x14xxxxxxx (table rows, "Name 0x14..", "0x14.. (Name)")
Doc names are sometimes of a call site inside a function rather than of its start: a large offset
(over --far, 0x2000) is flagged "far?".
"""
import argparse
import bisect
import os
import re
import sys

GAME_BASE = 0x140000000
GAME_SIZE = 0x20000000  # wide enough for the VMProtect sections
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

IDENT = r'(?<![0-9A-Za-z_])[A-Za-z_][A-Za-z0-9_]*(?:::[A-Za-z_~][A-Za-z0-9_]*)*'
# Words that sit next to addresses in the notes but name nothing.
NOT_NAMES = {'RVA', 'VA', 'Rva', 'AV', 'Vtable', 'vtable', 'High', 'Medium', 'Low', 'Entries', 'Evidence',
             'Address', 'Function', 'Caller', 'Callers', 'Callee', 'Called', 'Note', 'See', 'From', 'The', 'And',
             'Thread', 'Hook', 'MinHook', 'Client', 'Server', 'Writer', 'Reader', 'Global', 'Data', 'String'}
# Names of data, not code: never the function an instruction is in.
DATA_HINT = re.compile(r'vtable|vftable|global|string|table|realm|object|stage|count|_ptr$', re.I)


def name_ok(name, quoted=True):
    if name in NOT_NAMES or len(name) < 4 or re.fullmatch(r'(0x)?[0-9A-Fa-f]+', name):
        return False
    if DATA_HINT.search(name):
        return False
    # A function name has an upper case letter or an underscore (Foo, foo_bar, Class::Foo); out of
    # backticks a plain word of the prose next to an address ("Spawn 0x14..") is not taken: it takes
    # two capitals, an underscore or a scope (RespawnAt, MC_Unlink, Agent::Tick).
    if not quoted:
        return bool(re.search(r'_|::|[A-Z].*[A-Z]', name))
    return bool(re.search(r'[A-Z_]', name))


class Names:
    def __init__(self):
        self.by_va = {}  # va -> (name, source); the first source read wins

    def add(self, va, name, source, quoted=True):
        if GAME_BASE <= va < GAME_BASE + GAME_SIZE and name_ok(name, quoted) and va not in self.by_va:
            self.by_va[va] = (name, source)

    def freeze(self):
        self.vas = sorted(self.by_va)

    def nearest(self, va):
        i = bisect.bisect_right(self.vas, va) - 1
        if i < 0:
            return None
        start = self.vas[i]
        name, source = self.by_va[start]
        return name, va - start, source


def to_va(value):
    return value if value >= GAME_BASE else GAME_BASE + value


def read_trace_sets(names):
    folder = os.path.join(ROOT, 'tools', 're', 'trace_sets')
    for file in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        if not file.endswith('.txt'):
            continue
        for line in open(os.path.join(folder, file), encoding='utf-8', errors='replace'):
            m = re.match(r'\s*(?:0x)?([0-9A-Fa-f]{6,})\s+(' + IDENT + r')', line)
            if m:
                names.add(to_va(int(m.group(1), 16)), m.group(2), 'trace_sets/' + file)


CODE_PATTERNS = [
    # constexpr uintptr_t kMountUpRva = 0xA9B2C0;
    re.compile(r'\b(k' + r'[A-Za-z0-9_]*Rva)\s*=\s*0x([0-9A-Fa-f]+)'),
    # gSetHealth = reinterpret_cast<SetHealth_t>(gBase + 0x...);  gRespawnAt = found == gBase + 0x...
    re.compile(r'\b(g[A-Z][A-Za-z0-9_]*)\s*=\s*(?:reinterpret_cast<[^>]*>\(\s*|\w+\s*==\s*)gBase\s*\+\s*0x([0-9A-Fa-f]+)'),
    # reinterpret_cast<AddNewCharacter_t>(gBase + 0x103B4A0)
    re.compile(r'reinterpret_cast<([A-Za-z][A-Za-z0-9]*)_t>\(\s*gBase\s*\+\s*0x([0-9A-Fa-f]+)'),
]


def read_code(names):
    for folder, _, files in sorted(os.walk(os.path.join(ROOT, 'code'))):
        for file in sorted(files):
            if not file.endswith(('.cpp', '.h')):
                continue
            path = os.path.join(folder, file)
            rel = os.path.relpath(path, ROOT)
            for line in open(path, encoding='utf-8', errors='replace'):
                for pattern in CODE_PATTERNS:
                    for m in pattern.finditer(line):
                        name = m.group(1)
                        if name.startswith('k') and name.endswith('Rva'):
                            name = name[1:-3]
                        elif name.startswith('g') and name[1:2].isupper():
                            name = name[1:]
                        names.add(to_va(int(m.group(2), 16)), name, rel)
                # Comments name game functions as the notes do.
                if '//' in line:
                    read_prose(names, line[line.index('//'):], rel)


ADDRESS = r'`?0x(14[0-9A-Fa-f]{7})`?'
PROSE_PATTERNS = [
    # `Name` 0x14..., Name(args) `0x14...`, Name = 0x14..., Name at 0x14...
    re.compile(r'(`?)(' + IDENT + r')`?(?:\s*\([^()`]{0,80}\))?`?\s*(?:=|:|at|is|->)?\s*\(?' + ADDRESS),
    # 0x14... (Name) or `0x14...` `Name`
    re.compile(ADDRESS + r'\s*\(?(`)(' + IDENT + r')'),
    re.compile(ADDRESS + r'\s*\(()(' + IDENT + r')[),]'),
]


def read_prose(names, text, source):
    for i, pattern in enumerate(PROSE_PATTERNS):
        for m in pattern.finditer(text):
            if i == 0:
                quote, name, address = m.group(1), m.group(2), m.group(3)
            else:
                address, quote, name = m.group(1), m.group(2), m.group(3)
            names.add(int(address, 16), name, source, quoted=bool(quote))


def read_table_row(names, line, source):
    cells = [c.strip() for c in line.strip().strip('|').split('|')]
    addresses = [re.findall(r'0x(14[0-9A-Fa-f]{7})\b', c) for c in cells]
    for i, found in enumerate(addresses):
        if len(found) != 1 or i == 0:
            continue
        # The row's name: the first identifier of the first cell holding no address.
        for cell, there in zip(cells[:i], addresses[:i]):
            if there:
                continue
            m = re.search(r'(`?)(' + IDENT + ')', cell.replace('*', ' '))
            if m and name_ok(m.group(2), bool(m.group(1))):
                names.add(int(found[0], 16), m.group(2), source, quoted=bool(m.group(1)))
                break


def read_docs(names):
    for folder, _, files in sorted(os.walk(os.path.join(ROOT, 'docs', 're'))):
        for file in sorted(files):
            if not file.endswith('.md'):
                continue
            path = os.path.join(folder, file)
            rel = os.path.relpath(path, ROOT)
            for line in open(path, encoding='utf-8', errors='replace'):
                if '0x14' not in line:
                    continue
                if line.lstrip().startswith('|'):
                    read_table_row(names, line, rel)
                read_prose(names, line, rel)


MODULE_ADDRESS = re.compile(r'afop\.exe\+(?:0x)?([0-9A-Fa-f]+)\b')
ABSOLUTE_ADDRESS = re.compile(r'\b(?:0x)?([0-9A-Fa-f]{9,16})\b')
LOADED_AT = re.compile(r'afop\.exe loaded at (?:0x)?([0-9A-Fa-f]+)')


def addresses_in(line, base):
    """(text, rva) of each game address in a line."""
    found, taken, seen = [], [], set()
    for m in MODULE_ADDRESS.finditer(line):
        taken.append(m.span())
        rva = int(m.group(1), 16)
        if rva not in seen:
            seen.add(rva)
            found.append((m.group(0), rva))
    for m in ABSOLUTE_ADDRESS.finditer(line):
        if any(a <= m.start() < b for a, b in taken):
            continue
        value = int(m.group(1), 16)
        if base <= value < base + GAME_SIZE and value - base not in seen:
            seen.add(value - base)
            found.append((m.group(0), value - base))
    return found


def describe(names, rva, far):
    va = GAME_BASE + rva
    hit = names.nearest(va)
    if not hit:
        return '0x%X  (no known name before it)' % va
    name, offset, source = hit
    return '0x%X  %s+0x%X%s  [%s]' % (va, name, offset, '  far?' if offset > far else '', source)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('inputs', nargs='*', help="files (a trace.log, a crash .txt), '-' for stdin, or addresses")
    parser.add_argument('--base', type=lambda s: int(s, 16), help='where afop.exe was loaded (hex; default 0x140000000)')
    parser.add_argument('--far', type=lambda s: int(s, 16), default=0x2000, help='offset (hex) past which a name is flagged far?')
    parser.add_argument('--stats', action='store_true', help='how many names each source gave')
    args = parser.parse_args()

    names = Names()
    read_trace_sets(names)
    read_code(names)
    read_docs(names)
    names.freeze()
    if args.stats or not args.inputs:
        counts = {}
        for _, source in names.by_va.values():
            key = source.split('/')[0] if not source.startswith('trace_sets') else 'trace_sets'
            counts[key] = counts.get(key, 0) + 1
        print('%d names: %s' % (len(names.vas), ', '.join('%s %d' % kv for kv in sorted(counts.items()))))
        if not args.inputs:
            return

    base = args.base if args.base is not None else GAME_BASE
    for item in args.inputs:
        if item == '-' or os.path.isfile(item):
            stream = sys.stdin if item == '-' else open(item, encoding='utf-8', errors='replace')
            for line in stream:
                line = line.rstrip('\r\n')
                loaded = LOADED_AT.search(line)
                if loaded and args.base is None:
                    base = int(loaded.group(1), 16)
                    continue
                found = addresses_in(line, base)
                if not found:
                    continue
                print(line)
                for text, rva in found:
                    print('    %-22s %s' % (text, describe(names, rva, args.far)))
        else:
            found = addresses_in(item, base)
            if not found:
                # A bare RVA (no prefix, under the base).
                try:
                    found = [(item, int(item, 16))]
                except ValueError:
                    print('%s: not an address' % item)
                    continue
            for text, rva in found:
                print('%-26s %s' % (text, describe(names, rva, args.far)))


if __name__ == '__main__':
    main()
