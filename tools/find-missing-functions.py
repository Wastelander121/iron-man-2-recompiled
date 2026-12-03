"""Finds code only reached through data pointers, vtables or lis/addi pairs that
ReXGlue v0.10.0 did not register as functions, classifies each candidate and
writes the HIGH-confidence ones to config/discovered-functions.toml.

  python tools/find-missing-functions.py                   report only
  python tools/find-missing-functions.py --apply-high      also rewrite the TOML file
  python tools/find-missing-functions.py --verify          check generated output
  python tools/find-missing-functions.py --callbacks       check guest callbacks passed to imports
  python tools/find-missing-functions.py --orphans         list code no registered function reaches
  python tools/find-missing-functions.py --self-check      regression checks on known addresses

Adapted from the TMNT, Golden Axe, outpost-kaloki-x and earthworm-jim-hd tools. Needs a codegen
run (generated/default) and the decrypted, decompressed image at game/analysis/default.image.bin
(tools/dump-xex-images.ps1); the section layout is read from the image's own PE headers.
"""
import bisect
import hashlib
import json
import os
import re
import struct
import sys
from collections import defaultdict
from dataclasses import dataclass, field

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
CXX_EH_MAGIC = 0x19930520
MAX_HIGH_BYTES = 0x400

# Per-module paths and image base. Sizes are the sum of the XEX security info's page
# descriptors (page_count * 0x10000), which tools/xex_dump_image.cpp also uses and
# which matches each header's own image_size field exactly.
MODULES = {
    'default': dict(
        image_path=os.path.join(ROOT, 'game', 'analysis', 'default.image.bin'),
        image_size=0xAD0000,
        image_sha256='2977ec7e4abf8654c09deae3d2d38659cf705e8262a183d604ccc995677f1c85',
        base=0x82000000,
        gen=os.path.join(ROOT, 'generated', 'default'),
        overrides=os.path.join(ROOT, 'config', 'overrides.toml'),
        discovered=os.path.join(ROOT, 'config', 'discovered-functions.toml'),
    ),
}
REPORT = os.path.join(ROOT, 'build', 'missing-functions-report.txt')

# Reassigned by run_module() for whichever module is currently being scanned; every
# function below reads these as the active module's state, one module at a time.
IMAGE_PATH = IMAGE_SIZE = GEN = OVERRIDES = DISCOVERED = None
BASE = 0
RDATA = PDATA = TEXT = IMPORTS = CODE = DATA = (0, 0)
CODE_RANGES = []   # .text without its import thunks, plus every other executable PE section
NORETURN_IMPORTS = {'ExTerminateThread', 'KeBugCheck', 'KeBugCheckEx', 'XamLoaderTerminateTitle',
                    'HalReturnToFirmware'}

IMG = b''
REF_TARGETS = set()   # every address a data pointer or lis/addi pair names
BRANCH_ONLY = {}      # target -> direct branch sites, for targets nothing else references
WEAK_DATA = set()     # targets named only by isolated data words and not following a terminator
table_sites = defaultdict(list)   # lis/addi-built .rdata/.data address -> code sites


def u32(a):
    return struct.unpack_from('>I', IMG, a - BASE)[0]


def in_code(a):
    return (a & 3) == 0 and any(lo <= a < hi for lo, hi in CODE_RANGES)


def code_words():
    for lo, hi in CODE_RANGES:
        yield from range(lo, hi, 4)


def sext(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


# ---------------------------------------------------------------------------
# Minimal PowerPC decoder: enough to classify control flow and reject data.
# ---------------------------------------------------------------------------
XO19 = {0, 16, 18, 33, 50, 129, 150, 193, 225, 257, 274, 289, 417, 449, 528}
XO31 = {0, 4, 8, 9, 10, 11, 19, 20, 21, 23, 24, 26, 27, 28, 32, 40, 53, 54, 55, 58, 60, 68, 73, 75,
        83, 84, 86, 87, 104, 119, 124, 136, 138, 144, 146, 149, 150, 151, 178, 181, 183, 200, 202,
        210, 214, 215, 232, 233, 234, 235, 246, 247, 266, 278, 279, 284, 306, 310, 311, 316, 339,
        341, 343, 370, 371, 373, 375, 407, 412, 434, 438, 439, 444, 457, 459, 467, 470, 476, 489,
        491, 498, 512, 533, 534, 535, 536, 539, 566, 567, 595, 597, 598, 599, 631, 659, 661, 662,
        663, 695, 725, 727, 759, 790, 792, 794, 824, 826, 827, 854, 918, 922, 954, 982, 983, 986,
        1014,
        6, 7, 38, 39, 71, 103, 135, 167, 199, 231, 342, 359, 374, 487, 519, 551, 647, 679, 775,
        807, 822, 903, 935}
XO59 = {18, 20, 21, 22, 24, 25, 26, 28, 29, 30, 31}
XO63_A = {18, 20, 21, 22, 23, 24, 25, 26, 28, 29, 30, 31}
XO63_X = {0, 12, 14, 15, 32, 38, 40, 64, 70, 72, 136, 264, 583, 711, 814, 815, 846, 974}
PRIMARY_SIMPLE = {2, 3, 7, 8, 10, 11, 12, 13, 14, 15, 17, 20, 21, 23, 24, 25, 26, 27, 28, 29, 32,
                  33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52,
                  53, 54, 55}


@dataclass
class Insn:
    addr: int
    word: int
    kind: str          # b, bl, bc, bcl, blr, bclr, bctr, bctrl, bcctr, call, other, unknown, null
    target: int = 0


def decode(a):
    w = u32(a)
    if w == 0:
        return Insn(a, w, 'null')
    op = w >> 26
    if op == 18:
        target = sext(w & 0x03FFFFFC, 26)
        target = target if w & 2 else (a + target) & 0xFFFFFFFF
        return Insn(a, w, 'bl' if w & 1 else 'b', target)
    if op == 16:
        bo = (w >> 21) & 31
        target = sext(w & 0xFFFC, 16)
        target = target if w & 2 else (a + target) & 0xFFFFFFFF
        cond = (bo & 0x14) != 0x14
        if w & 1:
            return Insn(a, w, 'bcl', target)
        return Insn(a, w, 'bc' if cond else 'b', target)
    if op == 19:
        xo = (w >> 1) & 0x3FF
        if xo not in XO19:
            return Insn(a, w, 'unknown')
        bo = (w >> 21) & 31
        cond = (bo & 0x14) != 0x14
        if xo == 16:
            if w & 1:
                return Insn(a, w, 'call')
            return Insn(a, w, 'bclr' if cond else 'blr')
        if xo == 528:
            if w & 1:
                return Insn(a, w, 'bctrl')
            return Insn(a, w, 'bcctr' if cond else 'bctr')
        return Insn(a, w, 'other')
    if op in PRIMARY_SIMPLE or op in (4, 5, 6):
        return Insn(a, w, 'other')
    if op == 30:
        return Insn(a, w, 'other' if ((w >> 2) & 7) <= 4 or ((w >> 1) & 15) in (8, 9) else 'unknown')
    if op == 31:
        return Insn(a, w, 'other' if ((w >> 1) & 0x3FF) in XO31 else 'unknown')
    if op == 58:
        return Insn(a, w, 'other' if (w & 3) <= 2 else 'unknown')
    if op == 59:
        return Insn(a, w, 'other' if ((w >> 1) & 0x1F) in XO59 else 'unknown')
    if op == 62:
        return Insn(a, w, 'other' if (w & 3) <= 1 else 'unknown')
    if op == 63:
        xo5 = (w >> 1) & 0x1F
        xo10 = (w >> 1) & 0x3FF
        return Insn(a, w, 'other' if xo5 in XO63_A or xo10 in XO63_X else 'unknown')
    return Insn(a, w, 'unknown')


TERMINATORS = {'b', 'blr', 'bctr'}


def is_terminator_word(a):
    return decode(a).kind in TERMINATORS


# ---------------------------------------------------------------------------
# Inputs from the previous codegen run and the config files
# ---------------------------------------------------------------------------
@dataclass
class Known:
    starts: list                      # sorted registered function starts
    start_set: set
    imports: set
    labels: set                       # loc_ labels inside generated functions
    pdata: dict                       # begin -> (end, exception flag)
    pdata_begins: list
    config: dict                      # start -> end for existing [functions] entries
    branch_sites: dict                # target -> [sites] for direct b/bl/bc in code
    noreturn: set = field(default_factory=set)   # functions and imports that never return to the caller


def parse_config_functions(path):
    entries = {}
    if not os.path.exists(path):
        return entries
    for m in re.finditer(r'^\s*(0x[0-9A-Fa-f]{8})\s*=\s*\{([^}]*)\}', open(path).read(), re.M):
        start = int(m.group(1), 16)
        body = m.group(2)
        end = re.search(r'end\s*=\s*(0x[0-9A-Fa-f]+)', body)
        size = re.search(r'size\s*=\s*(0x[0-9A-Fa-f]+|\d+)', body)
        if end:
            entries[start] = int(end.group(1), 16)
        elif size:
            entries[start] = start + int(size.group(1), 0)
        else:
            entries[start] = start + 4
    return entries


def never_returns(start, bound, noreturn):
    """True when every path from start ends in a noreturn call, a branch to a noreturn target or a loop on itself.
    An unconditional trap is not enough: the guest assert helpers trap and the callers continue after them."""
    work, seen = [start], set()
    while work:
        a = work.pop()
        while True:
            if a >= bound:
                return False
            if a in seen:
                break
            seen.add(a)
            insn = decode(a)
            k = insn.kind
            if k in ('null', 'unknown', 'blr', 'bctr', 'bclr', 'bcctr'):
                return False
            if k == 'b':
                if start <= insn.target < bound:
                    work.append(insn.target)
                    break
                if insn.target in noreturn:
                    break
                return False
            if k == 'bc':
                if start <= insn.target < bound:
                    work.append(insn.target)
                elif insn.target not in noreturn:
                    return False
            elif k in ('bl', 'bcl') and insn.target in noreturn:
                break
            a += 4
    return True


def find_noreturn(starts, imports, names):
    noreturn = {a for a in imports if names.get(a) in NORETURN_IMPORTS}
    candidates = [s for s in starts if in_code(s)]
    bounds = {s: (starts[i + 1] if i + 1 < len(starts) else CODE[1]) for i, s in enumerate(starts)}
    grew = True
    while grew:
        grew = False
        for s in candidates:
            if s not in noreturn and never_returns(s, bounds[s], noreturn):
                noreturn.add(s)
                grew = True
    return noreturn


def import_names():
    register = open(os.path.join(GEN, 'iron_man_2_register.cpp')).read()
    return {int(m.group(1), 16): m.group(2)
            for m in re.finditer(r'SetFunction\(0x([0-9A-F]{8}), __imp__(?!sub_)(\w+)\)', register)}


def load_known(keep_generated=False):
    register = open(os.path.join(GEN, 'iron_man_2_register.cpp')).read()
    starts, imports = set(), set()
    for m in re.finditer(r'SetFunction\(0x([0-9A-F]{8}), (\w+)\)', register):
        a = int(m.group(1), 16)
        starts.add(a)
        if m.group(2).startswith('__imp__'):
            imports.add(a)
    partition_path = os.path.join(GEN, 'codegen.partition.json')
    if os.path.exists(partition_path):
        partition = json.load(open(partition_path))['assignments']
        missing = {int(k, 16) for k in partition} - starts
        if missing:
            sys.exit(f'partition/register mismatch: {len(missing)} functions not registered')

    labels = set()
    for f in sorted(os.listdir(GEN)):
        if '_recomp.' in f and f.endswith('.cpp'):
            labels.update(int(x, 16) for x in re.findall(r'^loc_([0-9A-F]{8}):', open(os.path.join(GEN, f)).read(), re.M))

    pdata = {}
    for a in range(PDATA[0], PDATA[1], 8):
        begin, data = u32(a), u32(a + 4)
        if begin == 0:
            continue
        length = (data >> 8) & 0x3FFFFF
        pdata[begin] = (begin + max(length, 1) * 4, bool(data >> 31))

    # Entries this tool generated earlier are re-derived from the image on every
    # run, so they are scanned as candidates again rather than taken as known.
    generated = {} if keep_generated else parse_config_functions(DISCOVERED)
    starts -= set(generated)
    labels = {l for l in labels if not any(s <= l < e for s, e in generated.items())}
    config = parse_config_functions(OVERRIDES)

    sites = defaultdict(list)
    for a in code_words():
        insn = decode(a)
        if insn.kind in ('b', 'bl', 'bc', 'bcl'):
            sites[insn.target].append(a)

    known = Known(sorted(starts), starts, imports, labels, pdata, sorted(pdata), config, sites)
    known.noreturn = find_noreturn(known.starts, imports, import_names())
    return known


# ---------------------------------------------------------------------------
# Exception-handling tables in .rdata (the SDK registers their funclets itself)
# ---------------------------------------------------------------------------
def eh_table_words(known):
    words = set()

    def mark(start, size):
        words.update(range(start, start + size, 4))

    def in_rdata(a, size=4):
        return RDATA[0] <= a and a + size <= RDATA[1]

    for begin, (_, has_eh) in known.pdata.items():
        if not has_eh or begin - 8 < TEXT[0]:
            continue
        table = u32(begin - 4)
        if not in_rdata(table, 28):
            continue
        if u32(table) == CXX_EH_MAGIC:
            max_state, unwind, n_try, try_map, n_ip, ip_map = (u32(table + o) for o in (4, 8, 12, 16, 20, 24))
            mark(table, 28)
            if unwind and in_rdata(unwind, max_state * 8):
                mark(unwind, max_state * 8)
            if try_map and in_rdata(try_map, n_try * 20):
                mark(try_map, n_try * 20)
                for i in range(n_try):
                    n_catch, handlers = u32(try_map + i * 20 + 12), u32(try_map + i * 20 + 16)
                    if handlers and n_catch <= 20 and in_rdata(handlers, n_catch * 16):
                        mark(handlers, n_catch * 16)
            if ip_map and in_rdata(ip_map, n_ip * 8):
                mark(ip_map, n_ip * 8)
        else:
            count = u32(table)
            if count <= 0x1000 and in_rdata(table, 4 + count * 16):
                mark(table, 4 + count * 16)
    return words


# ---------------------------------------------------------------------------
# References: data pointers and lis/addi pairs that name code addresses
# ---------------------------------------------------------------------------
@dataclass
class Ref:
    site: int
    kind: str      # vtable, dataptr, lisaddi, eh, jumptable
    section: str


def pointer_run(a):
    lo = a
    while in_code(u32(lo - 4)):
        lo -= 4
    hi = a
    while in_code(u32(hi + 4)):
        hi += 4
    return lo, hi


def collect_refs(known, eh_words):
    refs = defaultdict(list)
    for lo, hi, section in ((RDATA[0], RDATA[1], '.rdata'), (DATA[0], DATA[1], '.data')):
        for a in range(lo, hi, 4):
            t = u32(a)
            if not in_code(t):
                continue
            if a in eh_words:
                kind = 'eh'
            else:
                run_lo, run_hi = pointer_run(a)
                entries = [u32(x) for x in range(run_lo, run_hi + 4, 4)]
                if any(e in known.labels for e in entries):
                    kind = 'jumptable'
                elif run_hi > run_lo:
                    kind = 'vtable'
                else:
                    kind = 'dataptr'
            refs[t].append(Ref(a, kind, section))

    lis = [None] * 32
    for a in code_words():
        if any(a == lo for lo, _ in CODE_RANGES):
            lis = [None] * 32
        w = u32(a)
        op, rd, ra = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        if op == 15 and ra == 0:
            lis[rd] = (w & 0xFFFF) << 16
            continue
        if op in (14, 24) and lis[ra] is not None:
            lo = w & 0xFFFF
            t = (lis[ra] + sext(lo, 16)) & 0xFFFFFFFF if op == 14 else lis[ra] | lo
            if in_code(t):
                refs[t].append(Ref(a, 'lisaddi', '.text'))
            elif RDATA[0] <= t < RDATA[1] or DATA[0] <= t < DATA[1]:
                table_sites[t].append(a)
        if is_terminator_word(a):
            lis = [None] * 32

    # A direct branch is as credible a witness as a data pointer: a target GapFill never turned into
    # its own function. classify()'s CFG walk, .pdata and jump-table checks decide whether it is safe.
    WEAK_DATA.clear()
    for target, rs in refs.items():
        prev = decode(target - 4)
        follows_end = prev.kind in TERMINATORS or (prev.kind == 'bl' and prev.target in known.noreturn)
        if not follows_end and all(r.kind == 'dataptr' for r in rs):
            WEAK_DATA.add(target)
    BRANCH_ONLY.clear()
    for target, sites in known.branch_sites.items():
        if target in known.start_set or target in known.labels:
            continue
        if target not in refs:
            BRANCH_ONLY[target] = sites
        for site in sites:
            refs[target].append(Ref(site, 'branch', '.text'))
    return refs


def internal_branch_target(x, t, known):
    """True when x cannot end the body at t: every witness of x is a branch from [t, next registered
    start), or x is named only by isolated data words and does not follow a terminator (a data value
    that happens to look like a code address)."""
    if x in WEAK_DATA:
        return True
    sites = BRANCH_ONLY.get(x)
    if not sites:
        return False
    i = bisect.bisect_right(known.starts, t)
    limit = known.starts[i] if i < len(known.starts) else CODE[1]
    return all(t <= s < limit for s in sites)


def switch_dispatch_follows(site):
    """True when the address built at site feeds an indexed load/add and a bctr soon after."""
    indexed = False
    for a in range(site + 4, site + 36, 4):
        w = u32(a)
        if (w >> 26) == 31 and ((w >> 1) & 0x3FF) in (23, 87, 279, 266):
            indexed = True
        if w == 0x4E800420:
            return indexed
        if decode(a).kind in TERMINATORS:
            return False
    return False


def jump_table_site(t, refs, known):
    """Site in the preceding registered function that uses the referencing table as a switch table."""
    i = bisect.bisect_left(known.starts, t) - 1
    prev = known.starts[i] if i >= 0 else 0
    for r in refs:
        if r.kind not in ('vtable', 'dataptr'):
            continue
        lo, hi = pointer_run(r.site)
        for table in range(lo, hi + 4, 4):
            for site in table_sites.get(table, ()):
                if prev <= site < t and switch_dispatch_follows(site):
                    return site
    return 0


# ---------------------------------------------------------------------------
# Control-flow walk of one candidate function
# ---------------------------------------------------------------------------
@dataclass
class Walk:
    ok: bool = True
    reasons: list = field(default_factory=list)
    visited: set = field(default_factory=set)
    insns: dict = field(default_factory=dict)
    terminators: list = field(default_factory=list)
    has_call: bool = False
    unknown: list = field(default_factory=list)   # branch targets that are neither inside nor callable
    cond_out: set = field(default_factory=set)    # registered starts outside the body that a bc branches to

    @property
    def end(self):
        return max(self.visited) + 4 if self.visited else 0


def walk(start, bound, known, extra_starts=frozenset(), own_labels=False):
    """Linear-sweep CFG walk bounded by [start, bound). A registered function's own
    loc_ labels are extra block starts; for a candidate every label is foreign."""
    callable_ = lambda t: t in known.start_set or t in known.imports or t in extra_starts
    w = Walk()
    worklist, queued = [start], {start}
    if own_labels:
        for l in known.labels:
            if start < l < bound:
                queued.add(l)
                worklist.append(l)

    def fail(reason):
        w.ok = False
        if reason not in w.reasons:
            w.reasons.append(reason)

    def push(t):
        if t not in w.visited and t not in queued:
            queued.add(t)
            worklist.append(t)

    while worklist:
        a = worklist.pop()
        while True:
            if a >= bound:
                fail('falls into next function')
                break
            if a in w.visited:
                break
            if a != start and a in known.labels and not own_labels:
                fail(f'reaches label {a:08X} of another function')
                break
            insn = decode(a)
            w.visited.add(a)
            w.insns[a] = insn
            k = insn.kind
            if k == 'null':
                fail(f'null word at {a:08X}')
                break
            if k == 'unknown':
                fail(f'undecodable word {insn.word:08X} at {a:08X}')
                break
            if k == 'b':
                if start <= insn.target < bound:
                    push(insn.target)
                elif callable_(insn.target):
                    w.terminators.append(insn)
                else:
                    w.unknown.append(insn.target)
                    fail(f'b to unknown {insn.target:08X}')
                break
            if k in ('bl', 'bcl'):
                w.has_call = True
                if insn.target != start and not callable_(insn.target):
                    fail(f'bl to unknown {insn.target:08X}')
                    break
                if insn.target in known.noreturn:
                    w.terminators.append(insn)
                    break
            elif k == 'bc':
                if start <= insn.target < bound:
                    push(insn.target)
                elif not callable_(insn.target):
                    w.unknown.append(insn.target)
                    fail(f'bc to unknown {insn.target:08X}')
                    break
                else:
                    w.cond_out.add(insn.target)
            elif k in ('blr', 'bctr'):
                w.terminators.append(insn)
                break
            elif k in ('bctrl', 'call'):
                w.has_call = True
            a += 4
    if not w.terminators and w.ok:
        fail('no terminator')
    if w.ok and w.visited and (max(w.visited) + 4 > bound):
        fail('falls into next function')
    return w


# ---------------------------------------------------------------------------
# Candidate classification
# ---------------------------------------------------------------------------
@dataclass
class Candidate:
    start: int
    end: int = 0
    absorbs: list = field(default_factory=list)   # registered fragments this body covers entirely
    confidence: str = 'LOW'
    ref: int = 0
    ref_kind: str = ''
    prev: int = 0
    prev_term: str = ''
    final_term: str = ''
    shape: str = ''
    reasons: list = field(default_factory=list)
    tails: dict = field(default_factory=dict)   # shared-tail entry -> end, inside the following fragment


def shared_tail_end(x, fragment, known):
    """End of a short call-free block at x inside the registered fragment, or 0.

    The compiler can place the later blocks of a function after a blr; codegen registers those as separate
    functions, so a branch from the real function into the middle of one needs its own entry."""
    i = bisect.bisect_right(known.starts, fragment)
    fragment_end = known.starts[i] if i < len(known.starts) else CODE[1]
    if not fragment < x < fragment_end or x in known.labels or x in known.start_set:
        return 0
    for n in range(8):
        a = x + 4 * n
        if a >= fragment_end:
            return 0
        insn = decode(a)
        if insn.kind == 'blr' or (insn.kind == 'b' and insn.target in known.start_set):
            return a + 4
        if insn.kind != 'other':
            return 0
    return 0


def absorbable(x, known):
    """A registered start codegen created on its own for a fragment: no .pdata, no override, no direct call
    and no data reference, only branches. A configured function covering it makes it an internal label."""
    if x in known.pdata or x in known.config or x in known.imports or x in REF_TARGETS:
        return False
    return all(decode(site).kind != 'bl' for site in known.branch_sites.get(x, ()))


def covered_fragments(t, end, known):
    """Registered starts inside [t, end) that the body at t can absorb, or None when one cannot be."""
    found = []
    for x in known.starts[bisect.bisect_right(known.starts, t):]:
        if x >= end:
            break
        if not absorbable(x, known):
            return None
        if any(not t <= site < end for site in known.branch_sites.get(x, ())):
            return None
        found.append(x)
    return found


def inline_table_length(t, known):
    """Words at t that are code addresses of labels, when t is the base of a switch table placed in code."""
    n = 0
    while n < 256 and in_code(u32(t + 4 * n)):
        n += 1
    labelled = sum(1 for k in range(n) if u32(t + 4 * k) in known.labels)
    after_bctr = decode(t - 4).kind == 'bctr'
    return n if n >= 2 and (labelled * 2 >= n or after_bctr) else 0


def shape_of(w):
    insns = [w.insns[a] for a in sorted(w.insns)]
    n = len(insns)
    terms = {t.kind for t in w.terminators}
    words = [i.word for i in insns]
    if n == 2 and (words[0] >> 16) == 0x3863 and insns[1].kind == 'b':
        return 'this-adjust-thunk'
    if terms == {'b'} and not w.has_call and n <= 8:
        return 'tailcall-thunk'
    if 'bctr' in terms and not w.has_call and any(x >> 16 == 0x7D69 and x & 0xFFFF == 0x03A6 for x in words) and n <= 12:
        return 'guarded-vcall-thunk' if any(i.kind == 'bc' for i in insns) else 'vcall-thunk'
    if 'bctr' in terms and not w.has_call:
        return 'indirect-tail'
    if not w.has_call and terms == {'blr'}:
        return 'leaf-small' if n <= 8 else 'leaf'
    if not w.has_call:
        return 'leaf-tail'
    return 'normal'


def previous_entity(t, known, accepted):
    """Return (start, kind, end) of the function or accepted candidate before t."""
    i = bisect.bisect_left(known.starts, t) - 1
    prev_known = known.starts[i] if i >= 0 else 0
    prev_acc = max((s for s in accepted if s < t), default=0)
    if prev_acc > prev_known:
        return prev_acc, 'candidate', accepted[prev_acc]
    if prev_known in known.config:
        return prev_known, 'candidate', known.config[prev_known]
    if prev_known in known.pdata:
        return prev_known, 'pdata', known.pdata[prev_known][0]
    return prev_known, 'known', 0


def pdata_extent_containing(t, known):
    i = bisect.bisect_right(known.pdata_begins, t) - 1
    if i >= 0:
        begin = known.pdata_begins[i]
        if begin < t < known.pdata[begin][0]:
            return begin
    return 0


def next_boundary(t, known, all_candidates):
    i = bisect.bisect_right(known.starts, t)
    bound = known.starts[i] if i < len(known.starts) else CODE[1]
    j = bisect.bisect_right(all_candidates, t)
    while j < len(all_candidates) and all_candidates[j] < bound:
        if not internal_branch_target(all_candidates[j], t, known):
            bound = all_candidates[j]
            break
        j += 1
    for s, e in known.config.items():
        if s > t:
            bound = min(bound, s)
    return bound


def classify(t, refs, known, accepted, all_candidates):
    c = Candidate(t)
    kinds = {r.kind for r in refs}
    useful = [r for r in refs if r.kind in ('vtable', 'dataptr', 'lisaddi', 'branch')]
    primary = useful[0] if useful else refs[0]
    c.ref, c.ref_kind = primary.site, primary.kind
    if len(refs) > 1:
        c.ref_kind += f'x{len(refs)}'

    prev_insn = decode(t - 4)
    c.prev_term = prev_insn.kind
    prev, prev_kind, prev_end = previous_entity(t, known, accepted)
    c.prev = prev

    bound = next_boundary(t, known, all_candidates)
    w = walk(t, bound, known, frozenset(accepted))
    while not w.ok and bound in known.start_set and w.unknown and len(c.tails) < 6 and \
            all('to unknown' in r for r in w.reasons):
        end = shared_tail_end(w.unknown[-1], bound, known)
        if not end:
            break
        c.tails[w.unknown[-1]] = end
        w = walk(t, bound, known, frozenset(accepted) | frozenset(c.tails))
    if not w.ok and bound in known.start_set and absorbable(bound, known) and \
            any('falls into next function' in r for r in w.reasons):
        wide_bound = bound
        for _ in range(4):
            i = bisect.bisect_right(known.starts, wide_bound)
            wide_bound = known.starts[i] if i < len(known.starts) else CODE[1]
            wide = walk(t, wide_bound, known, frozenset(accepted))
            fragments = covered_fragments(t, wide.end, known) if wide.ok else None
            pending = [x for x in wide.cond_out if x not in wide.visited and absorbable(x, known)]
            if fragments and not pending:
                w, bound, c.absorbs = wide, wide_bound, fragments
                break
            if not absorbable(wide_bound, known):
                break
    c.end = w.end if w.visited else t + 4
    c.final_term = '/'.join(sorted({x.kind for x in w.terminators})) or '-'
    c.shape = shape_of(w) if w.ok else '-'

    hard, soft = [], []
    table_words = inline_table_length(t, known)
    if table_words:
        hard.append(f'inline switch table of {table_words} entries')
    if prev_insn.kind not in TERMINATORS and not (prev_insn.kind == 'bl' and prev_insn.target in known.noreturn):
        hard.append(f'previous word is {prev_insn.kind}')
    inside = pdata_extent_containing(t, known)
    if inside:
        hard.append(f'inside .pdata extent of {inside:08X}')
    if 'jumptable' in kinds:
        hard.append('referenced from a jump table')
    jt_site = jump_table_site(t, refs, known)
    if jt_site:
        hard.append(f'table used as switch table at {jt_site:08X}')
    if not w.ok:
        hard.extend(w.reasons)
    if not useful:
        hard.append('eh-only' if kinds == {'eh'} else 'no usable reference')
    owner = next((s for s, e in accepted.items() if s < t < e), 0)
    if owner:
        hard.append(f'inside accepted candidate {owner:08X}')

    if w.ok:
        for a in range(t + 4, c.end, 4):
            outside = [s for s in known.branch_sites.get(a, ()) if not t <= s < c.end]
            if outside:
                hard.append(f'branch from {outside[0]:08X} enters {a:08X}')
                break
        # Unreached words between the walked end and the next boundary.
        tail = []
        a = c.end
        while a < bound and u32(a) != 0:
            tail.append(decode(a).kind if u32(a) != 0x60000000 else 'nop')
            a += 4
        if tail and all(k in ('blr', 'nop') for k in tail) and len(tail) <= 2:
            c.end = a
        elif tail:
            soft.append(f'{len(tail)} unreached words after end')
        if c.end - t > MAX_HIGH_BYTES:
            soft.append('large body')

    if prev_kind == 'pdata':
        if prev_end > t:
            hard.append(f'inside .pdata extent of {prev:08X}')
        elif prev_end < t:
            soft.append(f'gap after .pdata end {prev_end:08X}')
    elif prev_kind == 'candidate':
        if prev_end != t:
            soft.append(f'gap after candidate {prev:08X}')
    else:
        pw = walk(prev, bound, known, frozenset(accepted), own_labels=True)
        if pw.visited and max(pw.visited) >= t:
            hard.append(f'inside walked body of {prev:08X}')
        elif not pw.ok or not pw.visited:
            soft.append(f'previous function {prev:08X} not walkable')
        elif pw.end != t:
            soft.append(f'gap after {prev:08X} end {pw.end:08X}')

    for s, e in known.config.items():
        if s < c.end and t < e:
            hard.append(f'overlaps configured {s:08X}')

    if hard:
        c.tails = {}
        if table_words or u32(t) == 0:
            c.confidence = 'JUMPTABLE' if table_words else 'INVALID'
        elif 'eh-only' in hard:
            c.confidence = 'EH'
        elif 'jumptable' in kinds or jt_site:
            c.confidence = 'JUMPTABLE'
        else:
            c.confidence = 'LOW'
        c.reasons = hard
    elif soft:
        c.confidence = 'MEDIUM'
        c.tails = {}
        c.reasons = soft
    else:
        c.confidence = 'HIGH'
        c.reasons = ['clean'] if not c.tails else ['shared tail ' + ' '.join(f'{x:08X}' for x in c.tails)]
        if c.absorbs:
            c.reasons = ['absorbs ' + ' '.join(f'{x:08X}' for x in c.absorbs)]
    return c


# ---------------------------------------------------------------------------
# Output
# ---------------------------------------------------------------------------
def write_report(module, cands, calibration, stats, cross_module, mode):
    os.makedirs(os.path.dirname(REPORT), exist_ok=True)
    lines = [f'# module={module}', '# ' + ' '.join(f'{k}={v}' for k, v in stats.items()),
             '# START END CONFIDENCE REFERENCE REFTYPE PREV PREVTERM FINALTERM SHAPE REASON']
    for c in cands:
        lines.append(f'{c.start:08X} {c.end:08X} {c.confidence} {c.ref:08X} {c.ref_kind} {c.prev:08X} '
                     f'{c.prev_term} {c.final_term} {c.shape} {"; ".join(c.reasons)}')
    lines.append('# calibration: existing config entries re-classified as if unregistered')
    for c, configured_end in calibration:
        match = 'end-match' if c.end == configured_end else f'end-differs(config {configured_end:08X})'
        lines.append(f'{c.start:08X} {c.end:08X} {c.confidence} {c.ref:08X} {c.ref_kind} {c.prev:08X} '
                     f'{c.prev_term} {c.final_term} {c.shape} {match}; {"; ".join(c.reasons)}')
    lines.append(f'# cross-module pointers found in this module\'s .rdata/.data that look like they '
                f'belong to the other module\'s address range: {len(cross_module)}')
    for a, v in cross_module[:50]:
        lines.append(f'  {a:08X}: {v:08X}')
    open(REPORT, mode).write('\n'.join(lines) + '\n\n')


def write_discovered(cands):
    lines = ['# Generated by tools/find-missing-functions.py --apply-high; do not edit by hand.',
             '# Functions reachable only through a vtable, a data pointer, a lis/addi-built address or a',
             '# branch GapFill did not resolve to a function, and the shared-tail entries their branches',
             '# need inside a fragment codegen registered separately; see build/missing-functions-report.txt.',
             '[functions]']
    entries = {c.start: f'{{ end = 0x{c.end:08X} }}  # {c.ref_kind} 0x{c.ref:08X} {c.shape}' for c in cands}
    for c in cands:
        for x, e in c.tails.items():
            entries[x] = f'{{ end = 0x{e:08X} }}  # shared tail of 0x{c.start:08X}'
    for start in sorted(entries):
        lines.append(f'0x{start:08X} = {entries[start]}')
    open(DISCOVERED, 'w', newline='\n').write('\n'.join(lines) + '\n')


def verify(gen, discovered):
    entries = parse_config_functions(discovered)
    register = open(os.path.join(gen, 'iron_man_2_register.cpp')).read()
    registered = defaultdict(int)
    for m in re.finditer(r'SetFunction\(0x([0-9A-F]{8}),', register):
        registered[int(m.group(1), 16)] += 1
    defined = defaultdict(int)
    for f in os.listdir(gen):
        if '_recomp.' in f and f.endswith('.cpp'):
            for m in re.finditer(r'^DEFINE_REX_FUNC\(sub_([0-9A-F]{8})\)', open(os.path.join(gen, f)).read(), re.M):
                defined[int(m.group(1), 16)] += 1
    starts = sorted(registered)
    failures = 0
    for s, e in sorted(entries.items()):
        problems = []
        if registered[s] != 1:
            problems.append(f'registered {registered[s]} times')
        if defined[s] != 1:
            problems.append(f'defined {defined[s]} times')
        i = bisect.bisect_right(starts, s)
        if i < len(starts) and starts[i] < e:
            problems.append(f'function {starts[i]:08X} starts inside')
        if problems:
            failures += 1
            print(f'FAIL 0x{s:08X}-0x{e:08X}: {"; ".join(problems)}')
    print(f'verify: {len(entries)} entries, {failures} failures, {len(registered)} registered functions')
    return failures == 0


def load_layout():
    global RDATA, PDATA, TEXT, IMPORTS, CODE, DATA, CODE_RANGES
    pe = struct.unpack_from('<I', IMG, 0x3C)[0]
    if IMG[:2] != b'MZ' or IMG[pe:pe + 4] != b'PE\0\0':
        sys.exit(f'{IMAGE_PATH}: no PE header')
    count = struct.unpack_from('<H', IMG, pe + 6)[0]
    table = pe + 24 + struct.unpack_from('<H', IMG, pe + 20)[0]
    IMAGE_SCN_MEM_EXECUTE = 0x20000000
    sections = {}
    executable = []
    for i in range(count):
        entry = table + i * 40
        name = IMG[entry:entry + 8].rstrip(b'\0').decode('latin1')
        size, address = struct.unpack_from('<II', IMG, entry + 8)
        characteristics = struct.unpack_from('<I', IMG, entry + 36)[0]
        span = (BASE + address, BASE + address + size)
        sections[name] = span
        if characteristics & IMAGE_SCN_MEM_EXECUTE:
            executable.append((name, span))
    try:
        RDATA, PDATA, TEXT, DATA = (sections[n] for n in ('.rdata', '.pdata', '.text', '.data'))
    except KeyError as missing:
        sys.exit(f'{IMAGE_PATH}: no {missing} section')
    init = open(os.path.join(GEN, 'iron_man_2_init.cpp')).read()
    thunks = [int(a, 16) for a in re.findall(r'\{ 0x([0-9A-F]{8}), __imp__(?!sub_)', init)]
    IMPORTS = (min(thunks), max(thunks) + 16)
    # A statically linked library can have its own executable section (PSFD00 here) whose functions
    # are only reached through pointers built in .text, so it is candidate code like .text itself.
    CODE_RANGES = [r for r in ((TEXT[0], IMPORTS[0]), (IMPORTS[1], TEXT[1])) if r[0] < r[1]]
    CODE_RANGES += sorted(span for name, span in executable if name != '.text')
    CODE = (CODE_RANGES[0][0], max(hi for _, hi in CODE_RANGES))


def cross_module_scan(other_base_hi):
    """Pointer-shaped words in this module's .rdata/.data whose top byte matches the other
    module's base, to confirm no inter-module target is misread as this module's own code."""
    hits = []
    for lo, hi in (RDATA, DATA):
        for a in range(lo, hi, 4):
            v = u32(a)
            if v >> 24 == other_base_hi and not (RDATA[0] <= v < RDATA[1]) and not (DATA[0] <= v < DATA[1]):
                hits.append((a, v))
    return hits


def classify_to_fixed_point(targets, refs, known):
    """A single ascending-address pass only ever lets a candidate call something at a lower
    address or an already-known function: a clean function whose only branch is to a later,
    equally clean sibling (for example a null-check guard tail-branching to a small shared
    'return null' leaf placed right after it) is rejected purely because of visit order, not
    because anything is actually wrong with it. Re-running the still-unresolved candidates after
    each pass lets a newly accepted sibling unblock the ones that depended on it; `accepted` only
    ever grows, so every walk's own bound (capped at the next target regardless of acceptance,
    see next_boundary) still prevents any two candidates from claiming the same bytes.

    A guard and the tiny leaf it alone branches to can depend on each other both ways: the guard
    needs the leaf accepted for its own branch to resolve, and the leaf needs the guard accepted
    so the gap before it (which the guard's own bytes fill) is not flagged. Neither can go first
    from confirmed evidence alone, so once plain passes stall, try the stalled candidates with
    each other tentatively accepted, and keep only the ones that still classify HIGH once that
    trial group itself is the (now confirmed) accepted set — never on a still-unconfirmed peer's
    say-so alone."""
    accepted = {}
    final = {}
    remaining = list(targets)
    while remaining:
        promoted = []
        still_remaining = []
        for t in remaining:
            c = classify(t, refs[t], known, accepted, targets)
            final[t] = c
            if c.confidence == 'HIGH':
                accepted[t] = c.end
                accepted.update(c.tails)
                promoted.append(t)
            else:
                still_remaining.append(t)
        if promoted:
            remaining = still_remaining
            continue
        if not still_remaining:
            break

        # A trial end is only as good as the trial ends it was computed against (the guard's own
        # trial end has to reach the leaf's start before the leaf's own gap check can see it), so
        # settle every trial end against the others before reading off who is optimistically HIGH.
        optimistic = dict(accepted)
        for t in still_remaining:
            optimistic[t] = final[t].end
        trial = {}
        for _ in range(len(still_remaining) + 1):
            settled = True
            for t in still_remaining:
                trial[t] = classify(t, refs[t], known, optimistic, targets)
                if trial[t].end != optimistic[t]:
                    settled = False
                optimistic[t] = trial[t].end
            if settled:
                break
        trial_high = [t for t in still_remaining if trial[t].confidence == 'HIGH']
        if not trial_high:
            break
        confirm = dict(accepted)
        for t in trial_high:
            confirm[t] = trial[t].end
        newly_confirmed = []
        for t in trial_high:
            c = classify(t, refs[t], known, confirm, targets)
            if c.confidence == 'HIGH':
                final[t] = c
                accepted[t] = c.end
                accepted.update(c.tails)
                newly_confirmed.append(t)
        if not newly_confirmed:
            break
        remaining = [t for t in still_remaining if t not in accepted]
    return accepted, final


def select_module(key):
    global IMAGE_PATH, IMAGE_SIZE, GEN, OVERRIDES, DISCOVERED, BASE, IMG, table_sites
    cfg = MODULES[key]
    IMAGE_PATH, IMAGE_SIZE, GEN = cfg['image_path'], cfg['image_size'], cfg['gen']
    OVERRIDES, DISCOVERED, BASE = cfg['overrides'], cfg['discovered'], cfg['base']
    table_sites = defaultdict(list)
    REF_TARGETS.clear()

    IMG = open(IMAGE_PATH, 'rb').read()
    if len(IMG) != IMAGE_SIZE:
        sys.exit(f'{IMAGE_PATH}: unexpected size 0x{len(IMG):X}')
    if cfg['image_sha256'] and hashlib.sha256(IMG).hexdigest() != cfg['image_sha256']:
        sys.exit(f'{IMAGE_PATH}: not the supported image dump')
    load_layout()


# Imports that take a guest code address: name -> [(argument register, indirect through a struct)].
CALLBACK_IMPORTS = {
    'ExCreateThread': [(7, False)],
    'VdSetGraphicsInterruptCallback': [(3, False)],
    'KeInitializeDpc': [(4, False)],
    'KeInitializeApc': [(5, False), (6, False), (7, False)],
    'XamTaskSchedule': [(3, False)],
    'XAudioRegisterRenderDriverClient': [(3, True)],
    'ExRegisterTitleTerminateNotification': [(3, True)],
    'XamNotifyCreateListener': [],
}


def audit_callbacks(known):
    """Statically resolvable guest callbacks passed to imports, and whether each target is registered."""
    watched = {a: n for a, n in import_names().items() if n in CALLBACK_IMPORTS}
    results = []
    consts = {}
    for a in code_words():
        w = u32(a)
        op, rd, ra = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        if op == 15 and ra == 0:
            consts[rd] = (w & 0xFFFF) << 16
        elif op == 14 and ra in consts:
            consts[rd] = (consts[ra] + sext(w & 0xFFFF, 16)) & 0xFFFFFFFF
        elif op == 14 and ra == 0:
            consts[rd] = sext(w & 0xFFFF, 16) & 0xFFFFFFFF
        elif op == 24 and ra in consts:
            consts[rd] = consts[ra] | (w & 0xFFFF)
        insn = decode(a)
        if insn.kind == 'bl' and insn.target in watched:
            name = watched[insn.target]
            for reg, indirect in CALLBACK_IMPORTS[name]:
                value = consts.get(reg)
                if value is None:
                    continue
                if indirect and RDATA[0] <= value < DATA[1]:
                    value = u32(value)
                if in_code(value):
                    results.append((name, a, value))
        if insn.kind in ('bl', 'bctrl', 'call'):
            for r in (0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12):
                consts.pop(r, None)
        if insn.kind in TERMINATORS or insn.kind == 'bc':
            consts = {}
    return results


def report_callbacks(known):
    results = audit_callbacks(known)
    missing = sorted({(n, v) for n, _, v in results if v not in known.start_set})
    print(f'callbacks scanned={len(results)} unique targets={len({v for _, _, v in results})} '
          f'unregistered={len({v for _, v in missing})}')
    for n, _, v in sorted(set(results), key=lambda r: (r[0], r[2])):
        print(f'  {n:40s} {v:08X} {"registered" if v in known.start_set else "UNREGISTERED"}')
    return results, missing


def covered_words(known):
    """Words reached by the control flow of every registered function, with noreturn calls ending a path."""
    covered = set()
    for i, s in enumerate(known.starts):
        if not in_code(s) or s in known.imports:
            continue
        bound = known.starts[i + 1] if i + 1 < len(known.starts) else CODE[1]
        covered.update(walk(s, bound, known, own_labels=True).visited)
    return covered


def report_orphans(known, refs):
    """Runs of code that no registered function reaches. Those with a reference are missing functions or
    glued bodies; unreferenced ones are dead code."""
    covered = covered_words(known)
    table_words = set()
    for t in list(table_sites) + [x for x in refs if in_code(x)]:
        n = inline_table_length(t, known)
        table_words.update(range(t, t + 4 * n, 4))
    runs, run = [], []
    for a in code_words():
        w = u32(a)
        orphan = a not in covered and w != 0 and a not in table_words and decode(a).kind != 'unknown'
        if orphan and run and a == run[-1] + 4:
            run.append(a)
        elif orphan:
            if run:
                runs.append(run)
            run = [a]
        elif run:
            runs.append(run)
            run = []
    if run:
        runs.append(run)
    referenced = []
    for r in runs:
        lo, hi = r[0], r[-1] + 4
        external, handler, internal = [], [], []
        for x in range(lo, hi, 4):
            for ref in refs.get(x, ()):
                if ref.kind != 'branch':
                    (handler if ref.kind == 'eh' else external).append(x)
            outside = [site for site in known.branch_sites.get(x, ()) if not lo <= site < hi]
            internal += [x] if known.branch_sites.get(x) and not outside else []
            external += [x] if outside else []
        verdict = 'UNRESOLVED' if external else 'eh-only' if handler else 'internal' if internal else 'unreferenced'
        referenced.append((r, verdict, external or handler or internal))
    return referenced


def self_check():
    """Regression checks on addresses with a known verdict. Returns the number of failures."""
    failures = 0

    def expect(what, ok):
        nonlocal failures
        print(f'  {"ok  " if ok else "FAIL"} {what}')
        failures += 0 if ok else 1

    expect('PSFD00 is scanned as code', in_code(0x82840768) and in_code(0x8283F600))
    expect('import thunks are not candidate code', not in_code(IMPORTS[0]) and not in_code(IMPORTS[1] - 4))
    known = load_known(keep_generated=True)
    names = import_names()
    expect('ExTerminateThread never returns',
           any(names.get(a) == 'ExTerminateThread' for a in known.noreturn))
    fresh = load_known()
    refs = collect_refs(fresh, eh_table_words(fresh))
    REF_TARGETS.update(refs)
    targets = sorted(t for t in refs if t not in fresh.start_set and t not in fresh.labels and t not in fresh.config)
    expect('0x82840768 (PSFD00 callback built by lis/addi in .text) is a candidate', 0x82840768 in targets)
    accepted, final = classify_to_fixed_point(targets, refs, fresh)
    for start, end, what in ((0x82840768, 0x82840814, 'PSFD00 callback'),
                             (0x82371568, 0x82371588, 'vtable setter whose own bc target is branch-only'),
                             (0x824639A8, 0x82463A1C, 'VMX leaf not split by a stray data word at 0x824639B0')):
        expect(f'0x{start:08X} ({what}) is HIGH and ends at 0x{end:08X}', accepted.get(start) == end)
    expect('0x824639B0 (stray data word) is not a function', 0x824639B0 not in accepted)
    expect('0x82314680 and 0x827D5524 (SEH scope funclets) are never HIGH',
           0x82314680 not in accepted and final[0x827D5524].confidence == 'EH')
    sample = targets[:50]
    expect('the scan is deterministic',
           [c.start for c in (classify(t, refs[t], fresh, {}, targets) for t in sample)] == sample)
    return failures


def run_module(key, apply_high):
    select_module(key)
    cross_module = []

    known = load_known()
    eh_words = eh_table_words(known)
    refs = collect_refs(known, eh_words)
    REF_TARGETS.update(refs)

    configured = set(known.config)
    targets = sorted(t for t in refs if t not in known.start_set and t not in known.labels and t not in configured)
    accepted, cands_by_addr = classify_to_fixed_point(targets, refs, known)
    cands = [cands_by_addr[t] for t in targets]

    calibration = []
    saved_config, saved_labels = dict(known.config), set(known.labels)
    for s, e in sorted(saved_config.items()):
        known.config = {k: v for k, v in saved_config.items() if k != s}
        known.labels = {l for l in saved_labels if not s <= l < e}
        ref_list = refs.get(s) or [Ref(0, 'none', '-')]
        calibration.append((classify(s, ref_list, known, {}, targets), e))
    known.config, known.labels = saved_config, saved_labels

    counts = defaultdict(int)
    for c in cands:
        counts[c.confidence] += 1
    stats = {'references': sum(len(v) for v in refs.values()), 'targets': len(refs),
             'unregistered': len(targets), 'HIGH': counts['HIGH'], 'MEDIUM': counts['MEDIUM'],
             'LOW': counts['LOW'], 'EH': counts['EH'], 'JUMPTABLE': counts['JUMPTABLE'],
             'INVALID': counts['INVALID'], 'noreturn': len(known.noreturn),
             'tails': sum(len(c.tails) for c in cands if c.confidence == 'HIGH'),
             'configured': len(saved_config), 'cross_module': len(cross_module)}

    high = [c for c in cands if c.confidence == 'HIGH']
    if apply_high:
        write_discovered(high)
    return cands, calibration, stats, cross_module, high


def main(argv):
    apply_high = '--apply-high' in argv
    verify_only = '--verify' in argv
    keys = list(MODULES)
    if '--module' in argv:
        keys = [argv[argv.index('--module') + 1]]
        if keys[0] not in MODULES:
            sys.exit(f'unknown module {keys[0]!r}; known modules: {", ".join(MODULES)}')

    if verify_only:
        ok = True
        for key in keys:
            cfg = MODULES[key]
            print(f'[{key}]')
            ok = verify(cfg['gen'], cfg['discovered']) and ok
        return 0 if ok else 1

    if '--callbacks' in argv or '--orphans' in argv or '--self-check' in argv:
        failed = False
        for key in keys:
            print(f'[{key}]')
            select_module(key)
            if '--callbacks' in argv:
                _, missing = report_callbacks(load_known())
                failed |= bool(missing)
            if '--self-check' in argv:
                failed |= bool(self_check())
            if '--orphans' in argv:
                known = load_known(keep_generated=True)
                refs = collect_refs(known, eh_table_words(known))
                found = report_orphans(known, refs)
                counts = defaultdict(int)
                for _, verdict, _ in found:
                    counts[verdict] += 1
                print(f'orphan runs={len(found)} words={sum(len(r) for r, _, _ in found)} ' +
                      ' '.join(f'{k}={v}' for k, v in sorted(counts.items())))
                for r, verdict, at in found:
                    if verdict == 'UNRESOLVED':
                        print(f'  {r[0]:08X}-{r[-1] + 4:08X} referenced from outside at '
                              f'{" ".join(f"{x:08X}" for x in at[:4])}')
                failed |= bool(counts['UNRESOLVED'])
        return 1 if failed else 0

    combined = defaultdict(int)
    for i, key in enumerate(keys):
        cands, calibration, stats, cross_module, high = run_module(key, apply_high)
        write_report(key, cands, calibration, stats, cross_module, 'w' if i == 0 else 'a')
        print(f'[{key}] ' + ' '.join(f'{k}={v}' for k, v in stats.items()))
        if apply_high:
            print(f'[{key}] wrote {len(high)} entries to {DISCOVERED}')
        for k, v in stats.items():
            combined[k] += v
    if len(keys) > 1:
        print('[combined] ' + ' '.join(f'{k}={v}' for k, v in combined.items()))
    print(f'report: {REPORT}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
