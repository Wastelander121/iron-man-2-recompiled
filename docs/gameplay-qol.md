# Gameplay quality-of-life features

This port adds a Subtitles setting and Exit Game entries without a parallel menu, overlay or modified game files. The
installed game, `default.xex`, saves and profiles are never written.

## Subtitles

The game already has a subtitle preference: the movie/IGC player reads `Preferences\ShowSubtitles` in
`sub_82308150` (guest address `0x82308150`) into byte `557` of the player object. The port exposes the same value as
**Subtitles**, on by default, immediately below **Language** on the Gameplay page.

- On the first read after the profile loads, the launcher value replaces the guest byte. This covers new installs and
  existing installs whose settings file has no Subtitles entry.
- On later reads, the guest value is kept and written back to the launcher setting. The in-game Subtitle Options menus
  therefore keep working and the two sides do not overwrite each other every frame.
- The hook checks a 12-word fingerprint of `sub_82308150` first. A different build keeps the game's own value and logs
  one warning.
- Saves and profiles are not edited to enable subtitles.

## Exit Game

The title menu, the in-game pause menu and the headquarters pause menu are Lua scripts in
`DVD_CoreGameCode_ReleaseFinal.pkg`. The port reads the package, verifies the menu anchors, replaces the Lua resource
with the extended menus inside its existing slot and serves the patched copy from
`user_data/cache/gameplay_qol/im2-qol-b8e521` through the runtime's virtual file system. The patched copy differs from
the installed package only in the Lua slot, its uncompressed size and the script directory offsets. A missing anchor,
a compression that no longer fits the slot or a refused link leaves the original menus in place and logs the reason.

Each Lua script record in the bundle starts with a 20-byte header, followed by the source text and the NUL-terminated
script path. In the packer's layout the next header follows the padded path at `align16(name_end + 4)`; the patcher
shifts the following records by the inserted sizes. The header's last two words are the record span plus four bytes and
the source length. The package also has a separate script directory that stores the offset of every record header, and
the game's Lua loader uses that directory to resolve a script by name. Inserting the new menu code grows two records,
so every later header and path moves; the patcher updates the inline words for `FinalPauseMenu.lua` and
`FrontEndMenu.lua` and rewrites the directory offsets and lengths for all records. A regression test parses every record
and validates every directory entry against the patched bundle. The patcher validates every record and directory entry
before writing, and Exit Game is enabled only after the package is linked and the VFS readback matches; a rejected
package keeps the original menus and never forwards an exit request.

- The title menu gains a third row, Exit Game, after Campaign and Options.
- The in-game pause menu gains Exit Game after Melee Moves. The game has six authored rows, so the port creates the
  seventh row from the same `UI_PauseMenu_BoxDesign` widget and positions it one row below the sixth. The extra row is
  shown only while the in-game main pause menu is the focused menu.
- The headquarters pause menu reuses its hidden sixth row for Exit Game, so its five original options are unchanged.
- Activating Exit Game requests the exit immediately. There is no popup, no Yes/No step, no second press and no
  unsaved-progress warning. No confirmation strings or intermediate menu state remain.
- Each added row binds its own `Fire` action to a dedicated event (`QoLExitGameTitle`, `QoLExitGamePause`,
  `QoLExitGameHeadquarters`) whose receiver is the row itself. The game's existing `MenuItem:OnButtonEvent` posts that
  event only when the row is the current selection and the accept button is pressed; hovering, cancelling, backing out,
  changing menus or selecting any original row never posts it.
- The port hooks the game's Lua `Entity:postEvent` binding (`sub_82229538`) and reads the event name from the second
  Lua argument. A matching name is the real selection action of that row: the hook consumes the event before the
  generic dispatch, logs the menu, and forwards a single `kInGameQuit` request to `rex::app::RequestShutdown(0)`.
  Original rows keep their own events and behavior. A 12-word fingerprint of `sub_82229538` is checked first; on a
  different build the rows stay inert and one warning is logged.
- The request uses the same lifecycle as closing the window: graphics interrupts, guest threads, saves, achievements,
  shader and pipeline caches and audio follow the runtime's official shutdown path. The callback returns before the
  runtime stops the title.

The only new text is the Exit Game label, in `localization/qol/strings.tsv` and `src/localization/qol_text.h`, in
English, Brazilian Portuguese, French, German, Italian and Spanish.

## Localization accounting

The disc string table still has 1,415 distinct English texts, 1,565 non-empty records and 50 achievements translated.
The Exit Game label is an additional resource of this port and is counted separately:

```powershell
python tools/localization/ptbr.py qol
```

The command checks that all six languages are present, that no non-English string is left in English and that the
letters are in the game's supported set.

## Testing

`tools/test.ps1 -Group GameplayQoL` builds and runs the headless tests. They cover the default-on setting, persistence,
the first-read apply and later synchronize rules, the six labels through the real patcher, missing-anchor rollback,
the real core package and its script directory, the selection wiring of the three Exit Game rows, the Lua string
argument reader, the per-menu selection action and host request, the single-request gate, the `kInGameQuit`
classification and the fingerprints in the supported image. `Localization`, `LauncherParity`, `InputController`,
`CpuRuntime`, `Runtime` and `SavesProfilesAchievements` cover the surrounding settings, navigation, shutdown and save
behavior.

The three menu rows have not been validated on screen yet. The first manual run should check the subtitle text during a
cutscene, the title and pause row orders, that Exit Game closes directly on the first press with a clean exit log and no
minidump, and that keyboard and controller navigation still match the original menus.
