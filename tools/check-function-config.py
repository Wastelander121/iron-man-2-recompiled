"""Checks config/overrides.toml and config/discovered-functions.toml without running codegen.

  python tools/check-function-config.py

Always: the TOML parses, every [functions] entry is a word-aligned address with the keys
ReXGlue accepts, end/size are exclusive and give a non-empty word-aligned range, no address is
listed twice and no two ranges overlap.
With game/analysis/default.image.bin: each range lies inside an executable section and starts on a
non-zero word.
With generated/default (a codegen run): each start is a registered function.
"""
import os
import re
import struct
import sys
import tomllib

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
FILES = ('config/overrides.toml', 'config/discovered-functions.toml')
KEYS = {'end', 'size', 'parent', 'name', 'share_registers'}
BASE = 0x82000000
IMAGE = os.path.join(ROOT, 'game', 'analysis', 'default.image.bin')
REGISTER = os.path.join(ROOT, 'generated', 'default', 'iron_man_2_register.cpp')


def load(rel):
    with open(os.path.join(ROOT, rel), 'rb') as f:
        data = tomllib.load(f)
    unknown = set(data) - {'functions'}
    if unknown:
        raise ValueError(f'{rel}: unexpected tables {sorted(unknown)}')
    entries = {}
    for key, value in data.get('functions', {}).items():
        if not re.fullmatch(r'0x[0-9A-Fa-f]{8}', key):
            raise ValueError(f'{rel}: bad address {key!r}')
        entries[int(key, 16)] = value
    return entries


def code_sections():
    with open(IMAGE, 'rb') as f:
        img = f.read()
    pe = struct.unpack_from('<I', img, 0x3C)[0]
    count = struct.unpack_from('<H', img, pe + 6)[0]
    table = pe + 24 + struct.unpack_from('<H', img, pe + 20)[0]
    spans = []
    for i in range(count):
        entry = table + i * 40
        size, address = struct.unpack_from('<II', img, entry + 8)
        if struct.unpack_from('<I', img, entry + 36)[0] & 0x20000000:   # IMAGE_SCN_MEM_EXECUTE
            spans.append((BASE + address, BASE + address + size))
    if not spans:
        raise ValueError('image has no executable section')
    return img, spans


def main():
    problems = []
    ranges = []
    seen = {}
    for rel in FILES:
        try:
            entries = load(rel)
        except (OSError, ValueError) as error:
            problems.append(f'{rel}: {error}')
            continue
        for start, body in entries.items():
            where = f'{rel} 0x{start:08X}'
            if not isinstance(body, dict):
                problems.append(f'{where}: not an inline table')
                continue
            if set(body) - KEYS:
                problems.append(f'{where}: unknown keys {sorted(set(body) - KEYS)}')
            if start & 3:
                problems.append(f'{where}: not word aligned')
            if start in seen:
                problems.append(f'{where}: also listed in {seen[start]}')
            seen[start] = rel
            if 'end' in body and 'size' in body:
                problems.append(f'{where}: end and size are mutually exclusive')
            end = body.get('end', start + body['size'] if 'size' in body else start + 4)
            if end <= start or end & 3:
                problems.append(f'{where}: empty or unaligned range ending at 0x{end:08X}')
            ranges.append((start, end, where))
    ranges.sort()
    for (s1, e1, w1), (s2, e2, w2) in zip(ranges, ranges[1:]):
        if s2 < e1:
            problems.append(f'{w2} overlaps {w1} (0x{s1:08X}-0x{e1:08X})')

    notes = []
    if os.path.exists(IMAGE):
        img, spans = code_sections()
        for start, end, where in ranges:
            if not any(lo <= start < end <= hi for lo, hi in spans):
                problems.append(f'{where}: range 0x{start:08X}-0x{end:08X} is outside the executable sections')
            elif struct.unpack_from('>I', img, start - BASE)[0] == 0:
                problems.append(f'{where}: starts on a zero word (padding)')
    else:
        notes.append('image not found: range checks skipped')
    if os.path.exists(REGISTER):
        with open(REGISTER) as f:
            registered = {int(m, 16) for m in re.findall(r'SetFunction\(0x([0-9A-F]{8}),', f.read())}
        for start, _, where in ranges:
            if start not in registered:
                problems.append(f'{where}: not a registered function in the generated sources')
    else:
        notes.append('generated sources not found: registration check skipped')

    for note in notes:
        print(note)
    for problem in problems:
        print('FAIL', problem)
    print(f'{len(ranges)} function entries, {len(problems)} problems')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
