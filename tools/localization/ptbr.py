#!/usr/bin/env python3
"""Portuguese (Brazil): the port's own translation of the game's string table. localization/pt-BR/sheets/strings.json
holds one entry per distinct English text, bound to it by SHA-256; src/localization/game_text.cpp serves it in place of
the English table when the game reads DVD_StringTables.pkg and keeps the English of any record whose text differs.

The English is read from the player's own installed game and stays in out/localization/pt-BR, which git ignores.

    ptbr.py extract [--game DIR]          English records of the installed game into out/localization/pt-BR
    ptbr.py batches [--size N]            context batches of the untranslated texts
    ptbr.py check FILE.tsv...             merge checks only (id<TAB>Portuguese, \\n \\t \\s \\\\ escapes)
    ptbr.py merge FILE.tsv...             the checked translations into sheets/strings.json
    ptbr.py validate                      every entry against its English; must end with 0 errors
    ptbr.py coverage [--game DIR]         totals, coverage and integrity, and the overlay built as the runtime builds it
    ptbr.py achievements [--source FILE]  the 50 achievements of achievements.tsv against the game's own data
    ptbr.py export FILE.tsv               English and Portuguese side by side, for review
"""
import argparse
import functools
import hashlib
import json
import re
import struct
import sys
import zlib
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PT_DIR = ROOT / 'localization' / 'pt-BR'
SHEET = PT_DIR / 'sheets' / 'strings.json'
WORK = ROOT / 'out' / 'localization' / 'pt-BR'
ENGLISH = WORK / 'english.json'
ACHIEVEMENTS = PT_DIR / 'achievements.tsv'
IMAGE = ROOT / 'game' / 'analysis' / 'default.image.bin'
PKG_NAME = 'DVD_StringTables.pkg'
XLANGUAGE_ENGLISH = 1
DATA_KIND = 0x00100000
HEADER_KIND = 1
RESOURCE_OFFSET = 0x10
# The header entry: data entry, language ordinal, record count, then the record (GUID, name, offset, size, type, size).
HEADER_SIZE_FIELDS = (0x1C, 0x24)

TOKEN = re.compile(r'\^[A-Za-z0-9_]+\^|%[-+ #0]*\d*(?:\.\d+)?[a-zA-Z]|&#\d+;|<[^<>]+>')
# The Agency FB atlases of DVD_UI_Global.pkg: printable ASCII, the Windows-1252 punctuation, Latin-1 letters and a few signs.
FONT = (set(range(0x20, 0x7F)) | {0x8C, 0x91, 0x92, 0x93, 0x94, 0x96, 0x97, 0x98, 0x99, 0x9C, 0xA0, 0xA1, 0xA9, 0xAE,
                                  0xBA} | set(range(0xBF, 0xFE)) | {0x153})
# Code points the UTF-8 text uses for the font's Windows-1252 positions.
CP1252 = {0x2018: 0x91, 0x2019: 0x92, 0x201C: 0x93, 0x201D: 0x94, 0x2013: 0x96, 0x2014: 0x97, 0x02DC: 0x98,
          0x2122: 0x99, 0x0152: 0x8C}
WORDS_KEPT = re.compile(r'^[A-Z0-9 .\-:/!?\'&()#+%,]*$')


def sha256(text):
    return hashlib.sha256(text.encode('utf-8')).hexdigest()


def short(digest):
    return digest[:12]


def escape(text):
    return text.replace('\\', '\\\\').replace('\t', '\\t').replace('\n', '\\n').replace('\r', '\\r')


def unescape(text):
    out, i = [], 0
    while i < len(text):
        c = text[i]
        if c == '\\' and i + 1 < len(text):
            out.append({'n': '\n', 't': '\t', 'r': '\r', 's': ' ', '\\': '\\'}.get(text[i + 1], '\\' + text[i + 1]))
            i += 2
            continue
        out.append(c)
        i += 1
    return ''.join(out)


def tokens(text):
    return sorted(TOKEN.findall(text))


def drawable(ch):
    code = ord(ch)
    return code in FONT or CP1252.get(code) in FONT


# --- DVD_StringTables.pkg -------------------------------------------------------------------------------------------

def directory(data):
    count = struct.unpack_from('>I', data, 0x20)[0]
    return [list(struct.unpack_from('>9I', data, 0x24 + i * 0x24)) for i in range(count)]


def string_tables(data):
    """Each language's table: its data entry, header entry, XLanguage, slot capacity and the decompressed resource."""
    entries = directory(data)
    offsets = sorted({e[0] for e in entries if e[0]} | {len(data)})
    tables = []
    for index, entry in enumerate(entries):
        if entry[2] != DATA_KIND or not entry[1]:
            continue
        header = next((i for i, e in enumerate(entries) if e[2] == HEADER_KIND and e[6] == entry[6]), None)
        stream = zlib.decompressobj()
        raw = stream.decompress(data[entry[0]:])
        used = len(data) - entry[0] - len(stream.unused_data)
        capacity = next(o for o in offsets if o > entry[0]) - entry[0]
        tables.append({'entry': index, 'header': header, 'language': entry[6], 'raw': raw, 'compressed': used,
                       'capacity': capacity})
    return tables


def parse_table(raw):
    base = RESOURCE_OFFSET
    zero, four, language, count = struct.unpack_from('>4I', raw, base)
    offsets = struct.unpack_from('>%dI' % count, raw, base + 0x10)
    first = base + 0x10 + 4 * count
    records = []
    for offset in offsets:
        at = first + offset
        a, b, c, ident, length = struct.unpack_from('>5I', raw, at)
        text = raw[at + 20:at + 20 + length]
        if not text.endswith(b'\0'):
            raise ValueError('record %08x is not terminated' % ident)
        records.append({'fields': (a, b, c), 'id': ident, 'text': text[:-1].decode('utf-8')})
    return {'prefix': raw[:base], 'head': (zero, four, language), 'records': records}


def build_table(table):
    body = bytearray()
    offsets = []
    for record in table['records']:
        if offsets:
            body += b'\0' * (-len(body) % 4)
        offsets.append(len(body))
        text = record['text'].encode('utf-8') + b'\0'
        body += struct.pack('>5I', *record['fields'], record['id'], len(text)) + text
    head = struct.pack('>4I', *table['head'], len(table['records']))
    return bytes(table['prefix']) + head + struct.pack('>%dI' % len(offsets), *offsets) + bytes(body)


def english_table(data):
    tables = [t for t in string_tables(data) if t['language'] == XLANGUAGE_ENGLISH]
    if len(tables) != 1:
        raise ValueError('%s has %d English tables' % (PKG_NAME, len(tables)))
    return tables[0]


def translated_overlay(data, entries):
    """The package as the runtime serves it: (bytes, served, kept reasons)."""
    table = english_table(data)
    parsed = parse_table(table['raw'])
    served, kept = 0, Counter()
    for record in parsed['records']:
        if not record['text']:
            continue
        entry = entries.get(sha256(record['text']))
        if not entry:
            kept['not translated'] += 1
            continue
        if tokens(entry['pt_br']) != tokens(record['text']):
            kept['tokens differ'] += 1
            continue
        record['text'] = entry['pt_br']
        served += 1
    raw = build_table(parsed)
    packed = zlib.compress(raw, 6)
    if len(packed) > table['capacity']:
        raise ValueError('the translated table takes %d bytes, the slot holds %d' % (len(packed), table['capacity']))
    out = bytearray(data)
    entry_at = 0x24 + table['entry'] * 0x24
    struct.pack_into('>I', out, entry_at + 4, len(raw))
    start = directory(data)[table['entry']][0]
    out[start:start + table['capacity']] = packed + b'\0' * (table['capacity'] - len(packed))
    header = directory(data)[table['header']][0]
    for field in HEADER_SIZE_FIELDS:
        struct.pack_into('>I', out, header + field, len(raw) - RESOURCE_OFFSET)
    return bytes(out), served, kept, len(packed), table['capacity']


# --- Corpus ---------------------------------------------------------------------------------------------------------

def read_json(path):
    return json.loads(path.read_text(encoding='utf-8'))


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=1) + '\n', encoding='utf-8', newline='\n')


def default_game():
    for candidate in (ROOT / 'game', *sorted((ROOT / 'out' / 'build').glob('*/game'))):
        if (candidate / PKG_NAME).is_file():
            return candidate
    return None


def game_pkg(args):
    folder = Path(args.game) if args.game else default_game()
    if not folder or not (folder / PKG_NAME).is_file():
        sys.exit('No installed game with %s: pass --game <folder>' % PKG_NAME)
    return (folder / PKG_NAME).read_bytes()


def english():
    if not ENGLISH.is_file():
        sys.exit('Run ptbr.py extract first')
    return read_json(ENGLISH)


def distinct(corpus):
    texts = {}
    for record in corpus['records']:
        if record['text']:
            texts.setdefault(record['sha256'], {'text': record['text'], 'where': []})['where'].append(record['index'])
    return texts


def load_sheet():
    if not SHEET.is_file():
        return {}
    return {e['source_sha256']: e for e in read_json(SHEET)['entries']}


def save_sheet(entries, corpus):
    order = {r['sha256']: r['index'] for r in reversed(corpus['records'])}
    rows = sorted(entries.values(), key=lambda e: order.get(e['source_sha256'], 1 << 30))
    write_json(SHEET, {'kind': 'StringTable', 'language': 'pt-BR', 'entries': rows})


def kept_identical(text):
    """Text that reads the same in Portuguese: button tags, symbols, codes and the glossary's kept names."""
    if WORDS_KEPT.match(text) or text in names():
        return True
    words = re.findall(r'[A-Za-z]+', TOKEN.sub(' ', text))
    kept_words = {w for name in names() for w in re.findall(r'[A-Za-z]+', name)}
    return all(w in kept_words for w in words)


@functools.lru_cache(maxsize=None)
def names():
    path = PT_DIR / 'glossary.tsv'
    kept = set()
    if path.is_file():
        for line in path.read_text(encoding='utf-8').splitlines()[1:]:
            fields = line.split('\t')
            if len(fields) >= 3 and fields[1] == fields[2]:
                kept.add(fields[1])
    return kept


def check_translation(english_text, pt):
    problems = []
    if not pt.strip():
        problems.append('empty')
    if tokens(english_text) != tokens(pt):
        problems.append('tokens %s != %s' % (tokens(english_text), tokens(pt)))
    bad = sorted({c for c in pt if not drawable(c) and c not in english_text})
    if bad:
        problems.append('letters the font cannot draw: ' + ' '.join('%s U+%04X' % (c, ord(c)) for c in bad))
    if re.search(r'\bTODO\b|\?\?\?', pt) or re.search(r'lorem ipsum', pt, re.I):
        problems.append('placeholder text')
    if english_text.startswith(' ') != pt.startswith(' ') or english_text.endswith(' ') != pt.endswith(' '):
        problems.append('surrounding spaces differ')
    if '\n' in pt and '\n' not in english_text:
        problems.append('line break added')
    return problems


def truncation_risk(english_text, pt):
    return len(english_text) <= 32 and len(pt) > max(len(english_text) * 1.6, len(english_text) + 8)


# --- Commands -------------------------------------------------------------------------------------------------------

def cmd_extract(args):
    data = game_pkg(args)
    table = english_table(data)
    parsed = parse_table(table['raw'])
    if build_table(parsed) != table['raw']:
        sys.exit('The English table does not rebuild byte for byte; the format is not the one this tool knows')
    records = [{'index': i, 'id': '%08x' % r['id'], 'sha256': sha256(r['text']), 'text': r['text']}
               for i, r in enumerate(parsed['records'])]
    write_json(ENGLISH, {'pkg_sha256': hashlib.sha256(data).hexdigest(), 'records': records})
    print('%d records, %d distinct texts -> %s' % (len(records), len(distinct({'records': records})), ENGLISH))
    return 0


def cmd_batches(args):
    corpus = english()
    texts = distinct(corpus)
    done = load_sheet()
    records = corpus['records']
    pending = [(h, t) for h, t in texts.items() if h not in done]
    out_dir = WORK / 'batches'
    out_dir.mkdir(parents=True, exist_ok=True)
    for old in out_dir.glob('*.txt'):
        old.unlink()
    batches, current, size = [], [], 0
    for item in pending:
        current.append(item)
        size += len(item[1]['text'])
        if size >= args.size:
            batches.append(current)
            current, size = [], 0
    if current:
        batches.append(current)
    for n, batch in enumerate(batches, 1):
        lines = ['# Batch %03d: %d texts. One line per text: <id><TAB><Portuguese>.' % (n, len(batch)), '']
        for h, t in batch:
            index = t['where'][0]
            lines.append('@@ id=%s record=%s uses=%d' % (short(h), records[index]['id'], len(t['where'])))
            if index > 0 and records[index - 1]['text']:
                lines.append('   before: ' + escape(records[index - 1]['text']))
            lines.append('   EN: ' + escape(t['text']))
            if index + 1 < len(records) and records[index + 1]['text']:
                lines.append('   after: ' + escape(records[index + 1]['text']))
            if tokens(t['text']):
                lines.append('   keep: ' + ' '.join(tokens(t['text'])))
            lines.append('')
        (out_dir / ('%03d.txt' % n)).write_text('\n'.join(lines), encoding='utf-8', newline='\n')
    print('%d texts in %d batches under %s' % (len(pending), len(batches), out_dir))
    return 0


def cmd_merge(args):
    corpus = english()
    texts = distinct(corpus)
    by_short = {}
    for h in texts:
        by_short.setdefault(short(h), []).append(h)
    entries = load_sheet()
    merged = refused = 0
    for path in args.files:
        for number, line in enumerate(Path(path).read_text(encoding='utf-8-sig').splitlines(), 1):
            if not line.strip() or line.startswith('#'):
                continue
            ident, _, text = line.partition('\t')
            ident = ident.strip().removeprefix('id=')
            full = by_short.get(ident)
            if not full or len(full) != 1:
                print('%s:%d: unknown id %s' % (path, number, ident))
                refused += 1
                continue
            h = full[0]
            english_text = texts[h]['text']
            pt = unescape(text.rstrip('\r'))
            problems = check_translation(english_text, pt)
            if problems:
                print('%s:%d: %s\n   EN: %s\n   PT: %s' % (path, number, '; '.join(problems), escape(english_text),
                                                           escape(pt)))
                refused += 1
                continue
            entry = {'source_sha256': h, 'at': 'StringTable#%s' % corpus['records'][texts[h]['where'][0]]['id']}
            if tokens(english_text):
                entry['keep'] = tokens(english_text)
            entry['pt_br'] = pt
            entries[h] = entry
            merged += 1
    if args.command == 'merge':
        save_sheet(entries, corpus)
    print('%s %d, refused %d' % ('merged' if args.command == 'merge' else 'valid', merged, refused))
    return 1 if refused else 0


def cmd_validate(args):
    texts = distinct(english())
    errors = []
    for e in read_json(SHEET)['entries']:
        h = e['source_sha256']
        if h not in texts:
            errors.append('%s: source %s is not an English record' % (e['at'], short(h)))
            continue
        for p in check_translation(texts[h]['text'], e['pt_br']):
            errors.append('%s: %s\n   EN: %s\n   PT: %s' % (e['at'], p, escape(texts[h]['text']), escape(e['pt_br'])))
        if e.get('keep', []) != tokens(texts[h]['text']):
            errors.append('%s: keep does not list the English tokens' % e['at'])
    for e in errors[:args.show]:
        print('error:', e)
    print('%d entries for %d distinct English texts; %d errors' % (len(read_json(SHEET)['entries']), len(texts),
                                                                   len(errors)))
    return 1 if errors else 0


def cmd_coverage(args):
    data = game_pkg(args)
    corpus_table = parse_table(english_table(data)['raw'])
    records = corpus_table['records']
    sheet = read_json(SHEET)['entries'] if SHEET.is_file() else []
    entries = {e['source_sha256']: e for e in sheet}
    texts = {}
    for r in records:
        if r['text']:
            texts.setdefault(sha256(r['text']), r['text'])
    empty = sum(1 for r in records if not r['text'])
    translated_records = sum(1 for r in records if r['text'] and sha256(r['text']) in entries)
    missing = [t for h, t in texts.items() if h not in entries]
    stale = [e for e in sheet if e['source_sha256'] not in texts]
    duplicate_entries = len(sheet) - len(entries)
    duplicate_ids = len(records) - len({r['id'] for r in records})
    token_problems = [e for e in sheet if e['source_sha256'] in texts and
                      tokens(e['pt_br']) != tokens(texts[e['source_sha256']])]
    letters = Counter(c for e in sheet for c in e['pt_br'] if not drawable(c) and
                      c not in texts.get(e['source_sha256'], ''))
    same = [e for e in sheet if e['pt_br'] == texts.get(e['source_sha256'])]
    same_unexpected = [e for e in same if not kept_identical(e['pt_br'])]
    risky = [e for e in sheet if e['source_sha256'] in texts and
             truncation_risk(texts[e['source_sha256']], e['pt_br'])]
    overlay, served, kept, packed, capacity = translated_overlay(data, entries)
    english_round_trip = all(build_table(parse_table(t['raw'])) == t['raw'] for t in string_tables(data))
    others = [t for t in string_tables(data) if t['language'] != XLANGUAGE_ENGLISH]
    untouched = all(overlay[t['entry'] * 0x24 + 0x24:t['entry'] * 0x24 + 0x48] ==
                    data[t['entry'] * 0x24 + 0x24:t['entry'] * 0x24 + 0x48] for t in others)
    accents = Counter(c for e in sheet for c in e['pt_br'] if ord(c) > 0x7F)
    print('Original records (English table):      %d' % len(records))
    print('  empty in the original:               %d' % empty)
    print('Distinct English texts:                %d' % len(texts))
    print('Translated distinct texts:             %d (%.2f%%)' % (len(texts) - len(missing),
                                                                   100.0 * (len(texts) - len(missing)) / len(texts)))
    print('Translated records:                    %d of %d non-empty (%.2f%%)' % (
        translated_records, len(records) - empty, 100.0 * translated_records / (len(records) - empty)))
    print('Missing translations:                  %d' % len(missing))
    print('Entries with no English record:        %d' % len(stale))
    print('Duplicate entries / record ids:        %d / %d' % (duplicate_entries, duplicate_ids))
    print('Placeholder or button tag mismatches:  %d' % len(token_problems))
    print('Letters the font cannot draw:          %s' % (' '.join('%s U+%04X x%d' % (c, ord(c), n)
                                                              for c, n in letters.items()) or 'none'))
    print('Same as English (names, codes):        %d (%d not recognized as names)' % (len(same),
                                                                                      len(same_unexpected)))
    print('Short texts that grew past 1.6x:       %d' % len(risky))
    print('Accented letters used:                 %s' % ''.join(sorted(accents)))
    print('Overlay: %d records served, kept %s; table %d of %d slot bytes compressed' % (
        served, dict(kept) or 'none', packed, capacity))
    print('English and other tables rebuild byte for byte: %s; other languages untouched: %s' % (
        english_round_trip, untouched))
    for label, items, key in (('missing', missing[:args.show], None), ('not a name', same_unexpected[:args.show], 'pt_br'),
                              ('grew', risky[:args.show], 'pt_br')):
        for item in items:
            print('  %s: %s' % (label, escape(item[key] if key else item)))
    ok = not (missing or stale or duplicate_entries or token_problems or letters or same_unexpected or
              not english_round_trip or not untouched)
    if Path(args.image).is_file():
        ok = achievement_report(args.image, args.show) and ok
    else:
        print('Achievements: not checked, no decrypted XEX image at %s' % args.image)
    return 0 if ok else 1


def xdbf_achievements(image):
    """The English achievements of the XEX's XDBF: XACH records and the English string table."""
    base = image.find(b'XDBF')
    if base < 0:
        sys.exit('No XDBF in the image')
    x = image[base:]
    _, _, entry_capacity, entry_count, free_capacity, _ = struct.unpack_from('>4sIIIII', x, 0)
    data_at = 24 + entry_capacity * 18 + free_capacity * 8
    sections = {}
    for i in range(entry_count):
        namespace, ident, offset, _ = struct.unpack_from('>HQII', x, 24 + i * 18)
        sections[(namespace, ident)] = data_at + offset
    at = sections[(3, XLANGUAGE_ENGLISH)]
    count = struct.unpack_from('>H', x, at + 12)[0]
    strings, p = {}, at + 14
    for _ in range(count):
        sid, length = struct.unpack_from('>HH', x, p)
        strings[sid] = x[p + 4:p + 4 + length].decode('utf-8')
        p += 4 + length
    at = sections[(1, 0x58414348)]
    count = struct.unpack_from('>H', x, at + 12)[0]
    rows = []
    for i in range(count):
        ident, label, desc, unachieved = struct.unpack_from('>4H', x, at + 14 + i * 36)
        rows.append({'id': ident, 'label': strings.get(label, ''), 'description': strings.get(desc, ''),
                     'unachieved': strings.get(unachieved, '')})
    return rows


def achievement_sha(row):
    """Odin Sphere's trophies.tsv binding: SHA-256 of the English name + "\n" + description."""
    return sha256(row['label'] + '\n' + row['description'])


ACHIEVEMENT_HEADER = 'id\tsource_sha256\tname_pt\tdetail_pt'


def read_achievements():
    lines = ACHIEVEMENTS.read_text(encoding='utf-8').splitlines()
    if not lines or lines[0] != ACHIEVEMENT_HEADER:
        sys.exit('%s does not start with the header %r' % (ACHIEVEMENTS, ACHIEVEMENT_HEADER))
    rows = []
    for line in lines[1:]:
        if line:
            ident, digest, name, detail = line.split('\t')
            rows.append({'id': int(ident), 'source_sha256': digest, 'name': name, 'detail': detail})
    return rows


def achievement_report(image_path, show):
    english_rows = xdbf_achievements(Path(image_path).read_bytes())
    rows = read_achievements()
    by_id = {r['id']: r for r in rows}
    errors = []
    if len(by_id) != len(rows):
        errors.append('duplicate achievement ids')
    for source in english_rows:
        row = by_id.get(source['id'])
        if not row:
            errors.append('achievement %d is not translated' % source['id'])
            continue
        if row['source_sha256'] != achievement_sha(source):
            errors.append('achievement %d: the English text changed' % source['id'])
        if source['unachieved'] and source['unachieved'] != source['description']:
            errors.append('achievement %d: its locked text differs from the description and stays English' %
                          source['id'])
        for field, english_field in (('name', 'label'), ('detail', 'description')):
            text = row[field]
            if not text.strip():
                errors.append('achievement %d: %s is empty' % (source['id'], field))
            elif text == source[english_field] and not kept_identical(text):
                errors.append('achievement %d: %s is still English' % (source['id'], field))
            bad = sorted({c for c in text if not drawable(c)})
            if bad:
                errors.append('achievement %d: %s has letters outside the supported set: %s' % (
                    source['id'], field, ' '.join(bad)))
    extra = sorted(set(by_id) - {s['id'] for s in english_rows})
    if extra:
        errors.append('ids with no achievement: %s' % extra)
    translated = sum(1 for s in english_rows if s['id'] in by_id)
    print('Achievements: %d in the game, %d translated (%.2f%%), %d errors' % (
        len(english_rows), translated, 100.0 * translated / max(len(english_rows), 1), len(errors)))
    for e in errors[:show]:
        print('  error:', e)
    return not errors


def cmd_achievements(args):
    image = Path(args.image)
    if not image.is_file():
        sys.exit('No decrypted XEX image at %s: pass --image <default.image.bin>' % image)
    if args.source:
        english_rows = {r['id']: r for r in xdbf_achievements(image.read_bytes())}
        lines = [ACHIEVEMENT_HEADER]
        for line in Path(args.source).read_text(encoding='utf-8-sig').splitlines():
            if line.strip():
                ident, name, detail = line.split('\t')
                lines.append('\t'.join((ident, achievement_sha(english_rows[int(ident)]), name, detail)))
        ACHIEVEMENTS.write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')
    return 0 if achievement_report(image, args.show) else 1


def qol_report(show=20):
    """The port's own Exit Game label: one row per language and no English fallback."""
    path = ROOT / 'localization' / 'qol' / 'strings.tsv'
    expected = ['en', 'pt-BR', 'fr', 'de', 'it', 'es']
    errors = []
    rows = {}
    try:
        lines = path.read_text(encoding='utf-8-sig').splitlines()
    except OSError as exc:
        print('QoL strings: cannot read %s: %s' % (path, exc))
        return False
    for number, line in enumerate(lines, 1):
        if not line.strip():
            continue
        columns = line.split('\t')
        if number == 1:
            if columns != ['key', 'exit_game']:
                errors.append('header: expected key, exit_game')
            continue
        if len(columns) != 2:
            errors.append('row %d: expected two tab-separated columns' % number)
            continue
        key, exit_game = columns
        if key in rows:
            errors.append('row %d: duplicate language %s' % (number, key))
        rows[key] = (exit_game,)
    for key in expected:
        if key not in rows:
            errors.append('missing language %s' % key)
    pt_path = ROOT / 'localization' / 'pt-BR' / 'qol.tsv'
    try:
        pt_lines = [line.split('\t') for line in pt_path.read_text(encoding='utf-8-sig').splitlines() if line.strip()]
    except OSError as exc:
        errors.append('cannot read %s: %s' % (pt_path, exc))
        pt_lines = []
    if pt_lines:
        if pt_lines[0] != ['key', 'exit_game'] or len(pt_lines) != 2:
            errors.append('pt-BR/qol.tsv: expected the header and one pt-BR row')
        elif pt_lines[1][0] != 'pt-BR':
            errors.append('pt-BR/qol.tsv: expected the pt-BR key')
        elif tuple(pt_lines[1][1:]) != rows.get('pt-BR'):
            errors.append('pt-BR/qol.tsv differs from localization/qol/strings.tsv')
    english = rows.get('en')
    for key, texts in rows.items():
        if any(not text.strip() for text in texts):
            errors.append('%s: an empty string' % key)
        if english and key != 'en' and texts == english:
            errors.append('%s: the label is still English' % key)
        for text in texts:
            if not all(drawable(c) for c in text):
                errors.append('%s: letters outside the supported set' % key)
    print('QoL strings: %d languages, 1 string each, %d errors' % (len(rows), len(errors)))
    for error in errors[:show]:
        print('  error:', error)
    return not errors


def cmd_qol(args):
    return 0 if qol_report(args.show) else 1


def cmd_export(args):
    texts = distinct(english())
    entries = load_sheet()
    lines = ['id\tenglish\tpt_br']
    for h, t in texts.items():
        lines.append('%s\t%s\t%s' % (short(h), escape(t['text']), escape(entries[h]['pt_br']) if h in entries else ''))
    Path(args.file).write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')
    print('%d rows -> %s' % (len(lines) - 1, args.file))
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command', required=True)
    p = sub.add_parser('extract')
    p.add_argument('--game')
    p = sub.add_parser('batches')
    p.add_argument('--size', type=int, default=12000, help='English characters per batch')
    for name in ('check', 'merge'):
        p = sub.add_parser(name)
        p.add_argument('files', nargs='+')
    p = sub.add_parser('validate')
    p.add_argument('--show', type=int, default=40)
    p = sub.add_parser('coverage')
    p.add_argument('--game')
    p.add_argument('--show', type=int, default=20)
    p.add_argument('--image', default=str(IMAGE))
    p = sub.add_parser('achievements')
    p.add_argument('--image', default=str(IMAGE))
    p.add_argument('--source', help='id<TAB>name<TAB>description rows to write achievements.tsv from')
    p.add_argument('--show', type=int, default=20)
    p = sub.add_parser('export')
    p.add_argument('file')
    p = sub.add_parser('qol')
    p.add_argument('--show', type=int, default=20)
    args = parser.parse_args()
    commands = {'extract': cmd_extract, 'batches': cmd_batches, 'check': cmd_merge, 'merge': cmd_merge,
                'validate': cmd_validate, 'coverage': cmd_coverage, 'achievements': cmd_achievements,
                'export': cmd_export, 'qol': cmd_qol}
    return commands[args.command](args)


if __name__ == '__main__':
    sys.exit(main())
