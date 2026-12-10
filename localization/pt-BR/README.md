# Portuguese (Brazil)

This port's own Brazilian Portuguese translation of Iron Man 2. The disc has no Portuguese: the game runs in English and its text is replaced at runtime. The voices stay in the original English; there is no dubbing.

## Files

| File | Contents |
| --- | --- |
| `sheets/strings.json` | One entry per distinct English text of `DVD_StringTables.pkg`, keyed by the SHA-256 of that text |
| `achievements.tsv` | The 50 achievements: `id`, SHA-256 of the English name and description, Portuguese name and description |
| `glossary.tsv` | Fixed terms, and names and words kept in English on purpose |

Both translation files are embedded in the launcher executable; packages need no extra files. No English game text is stored here.

## How it is applied

When **Language** is **Português (Brasil)** and the game starts, the launcher reads the installed `DVD_StringTables.pkg`, replaces the English table with the translation, recompresses it within the table's original space and serves it through the runtime's virtual file system. The result is cached in `user_data/cache/localization/pt-BR`. A record whose English text differs from the one translated keeps its English. Achievement names and descriptions are replaced in the runtime's achievement list, so IDs, points, icons and progress do not change. The installed game, `default.xex`, saves and profiles are never modified.

## Workflow

`tools/localization/ptbr.py` works from the English of the player's own installed game, kept in `out/localization/pt-BR`, which git ignores:

```powershell
python tools/localization/ptbr.py extract
python tools/localization/ptbr.py batches
python tools/localization/ptbr.py check new.tsv
python tools/localization/ptbr.py merge new.tsv
python tools/localization/ptbr.py validate
python tools/localization/ptbr.py coverage
python tools/localization/ptbr.py achievements
```

`check` and `validate` refuse missing or extra placeholders, tags and line breaks, letters the game font cannot draw, and leftover English. `coverage` reports totals, coverage, empty and duplicate entries, placeholder mismatches, unsupported characters, texts that may not fit, and builds the translated table the same way the launcher does.

## Current state

- Game text: 1,415 of 1,415 distinct texts translated (1,565 of 1,565 non-empty records). 56 texts stay identical to the English on purpose (names, codes and numbers).
- Achievements: 50 of 50 names and descriptions.
- The game font draws the accented letters used (á à â ã é ê í ó ô õ ú ü ç and their capitals). It has no `ª`, which is not used.

The port's own Gameplay quality-of-life strings are not part of the disc's table and are counted separately. `qol.tsv` holds the Brazilian Portuguese row; `localization/qol/strings.tsv` holds all six languages, and `python tools/localization/ptbr.py qol` validates them. They are served by the menu overlay, not by `DVD_StringTables.pkg`, so the 1,415 and 1,565 figures above are unchanged.

## Limitations

- Text drawn inside textures or videos is not translated.
- 19 short texts are noticeably longer than the English and may not fit their space. Nothing has been validated on screen yet.
- Some wordplay on English acronyms could not be kept.
