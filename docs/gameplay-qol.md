# Gameplay quality-of-life features

This port adds a Subtitles setting, Exit Game entries, the Mark V XF and Mark 5 suitcase suits, a Frame rate setting without a
parallel menu, overlay or modified game files. The installed game, `default.xex`, saves and profiles are never written.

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
- A guest thread still running when the stop timeout ends is reported with a warning; it is never forced to stop.
- The D3D wait on the GPU's read pointer (`sub_82416DD8`) polls in guest code without a kernel call, so a stop request
  never reached it. The port hooks it and delivers the stop request the way the runtime's own hooks do, so the thread
  leaves the wait at its next poll.

The only new text is the Exit Game label, in `localization/qol/strings.tsv` and `src/localization/qol_text.h`, in
English, Brazilian Portuguese, French, German, Italian and Spanish.

## Mark V XF

Mark V XF (`IronManMark5Walmart`) was a retailer pre-order suit on the Xbox 360. The disc already holds its package,
`DVD_IronManMark5Walmart.pkg`, and the HQ suit list already names it. Every place in `HQMenu` that shows, selects or
pages to the suit reads the gameplay parameter `WalmartSuitUnlocked`. `HQFrontEndMenuFlow` sets that parameter once, in
its `WalmartSuitCheckEnter` state, from `platformFeatures.isWalMartSuitUnlocked`, a console DLC check that never
succeeds on this port, so the suit stays hidden.

- The same patcher that adds Exit Game rewrites that one function to set `WalmartSuitUnlocked` to true and post
  `WalmartSuitCheckDone`, which continues the menu flow as before. The DLC check and its corrupt-content popup are not
  called.
- The new function is padded with spaces to the original length, so no Lua record, header or script directory offset
  moves, and the Exit Game record arithmetic is unchanged. The code is in `src/mark_v_xf.h`.
- The rewrite runs only when the function header is found once and its body still holds the DLC check and
  `WalmartSuitCheckDone`. A different build keeps the original check, the suit stays locked and the link summary in the
  log says so. Exit Game is not affected either way.
- A package that already holds the rewritten check is recognised and left as it is.
- The suit uses the game's own Mark V player package, as on the console. Saves and profiles are not edited; a save
  that selected Mark V XF goes back to the first suit if the patch is ever removed, through the game's own fallback.

## Mark 5 suitcase suit

The Mark 5 suitcase suit (`M5IronManMark5`, player package `DVD_IronManMK5Player.pkg`) is the last entry of the HQ
suit list and has its own loadout in the profile template, and `FeOptions` loads it like any other suit. The shipped
`HQMenu` keeps it out of selection in five places: `isSuitUnlocked` always answers false, `getSuitNumber` never
returns its slot, the paging and previous/next handlers step over it, and `updateSuitSelectionIconSidecarTextures`
never lights its icon.

- The same patcher lifts those five blocks. `getCurrentSuitLoadOut` is left alone, so the suit keeps its own weapon
  slot locks (repulsor only, slots 2 and 4 locked), as in its mission.
- The suit's own body, `M5IronManMark5Body`, carries `M5IronManMark5Holster`, which is built for mission 5. Picked for
  any other mission it leaves the loading screen spinning forever. So `Mission:CreateHeroStep1` is rewritten as well:
  outside the suitcase suit level it creates `IronManMark5WalmartCharacter` (same player package, standard
  `IMHolster_Classic`) and gives its body the suitcase suit's mesh, `ironmanMK5_WEIGHTED_MESH`, from the suit's own
  hero package, which holds the same weapon meshes as the Mark V XF one. In mission 5 the shipped character and holster
  are created as before. The rewritten function is shorter than the shipped one, keeps its other steps in the same
  order, and is padded with spaces.
- The suit's own loadout fills only weapon slots 3 and 4. In mission 5 `MainCharacterMind:Init` arms slot 4 for the
  suitcase suit, but in any other mission it arms slot 2, which is empty, and the level never finishes loading. So
  `FeOptions:FigureOutHeroStuff` gives the suit the Mark V XF loadout (all four slots, the same melees) in the branch
  it takes when the suit is picked outside mission 5. Mission 5 takes an earlier branch and keeps the suit's own
  loadout. Outside mission 5 the suit therefore uses the Mark V XF loadout.
- The HQ loadout screen reads and saves that same Mark V XF loadout when the suitcase suit is selected
  (`HQMenu:getCurrentSuitLoadOut` and the save in `HQMenu:printCurrentState`), so it shows all four slots with the
  usual Iron Man repulsor lock. Editing the suit's own two-slot loadout crashed the screen. The two suits share that
  loadout: a change made on either one shows on both.
- Each replacement is padded to the length of the text it replaces, so no Lua record or offset moves. The code is in
  `src/mark_5_suitcase.h`.
- The rewrite is all or nothing: it runs only when all five places, the hero creation function, the loadout branch and
  the two HQ loadout functions are found exactly as shipped. Otherwise the suit
  stays locked and the link summary in the log says so. Exit Game and Mark V XF are not affected either way.
- A package that already holds the rewritten text is recognised and left as it is.
- The developers disabled this suit for selection on purpose, so it has had less testing outside its mission than
  the other suits. Saves are not edited; a save that selected it goes back to the first suit if the patch is removed.

## Frame rate

The game already runs a variable step: its frame timer measures each frame with the performance counter and every
update divides the time scale by the measured frame rate, with the step capped at 40 ms (25 FPS). One update runs per
rendered frame, so a higher rate draws new frames at the same game speed and needs no interpolation.

The launcher's Gameplay page offers 30 FPS (Original), 60 FPS (Recommended, the default), 90, 120, 144, 165 and 240 FPS.
`NormalizeFrameRate` in `src/frame_rate.h` is the one rule that reads the setting; any other value, including the
removed Unlimited (`0`), is read as 60. The hook on the game's D3D flip callback sets the guest present interval: two
vblanks at 30, one at 60 and immediate above 60. At 90 to 240 the VdSwap hook waits for the next frame time with a high-resolution timer and
a short final spin, re-arming after a stall instead of catching up. Presentation still goes
through the runtime's present thread, which shows only new frames and is limited by the monitor with VSync On.

The frame timer (`sub_823B5318`) was run by the tests as recompiled code at 15 to 1000 FPS, with sub-millisecond and
mixed intervals: game time equals real time, and an animation of a given length takes that long.

The game's time-scale ramps from scripts that give a duration in frames keep that frame count, so they run shorter at
higher rates; ramps given in seconds are converted with the measured rate.

## Localization accounting

The disc string table still has 1,415 distinct English texts, 1,565 non-empty records and 50 achievements translated.
The Exit Game label is an additional resource of this port and is counted separately:

```powershell
python tools/localization/ptbr.py qol
```

The command checks that all six languages are present, that no non-English string is left in English and that the
letters are in the game's supported set.

## Testing

`tools/test.ps1 -Group GameplayQoL` builds and runs the headless tests. They cover the absence of the removed Modern button prompts setting, code and assets (an old saved
value is dropped by the settings migration and the game keeps its original icons), the Subtitles default-on setting, persistence,
the first-read apply and later synchronize rules, the six labels through the real patcher, missing-anchor rollback,
the Mark V and Mark V XF suitcase rewrites (same length, idempotent, untouched when the text differs, and on the
real core package),
the real core package and its script directory, the selection wiring of the three Exit Game rows, the Lua string
argument reader, the per-menu selection action and host request, the single-request gate, the `kInGameQuit`
classification and the fingerprints in the supported image. `Localization`, `LauncherParity`, `InputController`,
`CpuRuntime`, `Runtime` and `SavesProfilesAchievements` cover the surrounding settings, navigation, shutdown and save
behavior.

`tools/test.ps1 -Group DisplayTiming` covers the frame rate choices and their fallback, the present interval for each
rate, the limiter's drift over 60 seconds at 90 to 240 FPS, its re-arm after a rate change, the pacing statistics and
the game's real frame timer at rates from 30 to 1000 FPS and with mixed intervals.

The three menu rows and the frame rates have not been validated on screen yet. For the Mark V and Mark V XF, check that
the suits appear on the HQ suit select page, can be equipped and loads into a mission. The first manual run should check the subtitle text during a
cutscene, the title and pause row orders, that Exit Game closes directly on the first press with a clean exit log and no
minidump, and that keyboard and controller navigation still match the original menus.
