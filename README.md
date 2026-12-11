# SC1Subtitle

**Chinese (Simplified) localization of *Tom Clancy's Splinter Cell* (2002, Steam) —
subtitle plugin and a worked example of localizing a UE2 game.**

[中文说明](README.zh-CN.md) · English

---

## What this is

The Steam release of *Splinter Cell* can display no Chinese text: its UnrealScript
package text is English-only, the fonts contain no CJK glyphs, and the subtitle
system itself was removed from `Echelon.dll` (`SubTitleBegin`, `SubTitleEnd`,
`DrawSubTitle` are simply absent).

This repository is the **runtime part** of the localization: `SC1Subtitle.asi`,
an ASI plugin that draws subtitles over the game, plus the tables it reads
(in-game dialogue, NPC barks, cutscene SRT).

## Why it is possible — and why it may be useful to others

This repo is meant as a **reference for localizing other games of the same era**,
not just as a patch for one title.

The key observation: **the engine already speaks Unicode**. UE2's `Core.dll` exports
the `PBG` (`wchar_t`) variant of `FString`; widgets, `Localize()` and font objects
all handle UTF-16. Nothing in the engine needs to be patched for Chinese. What is
missing is only:

1. **Glyphs** — the shipped fonts have none, so text renders as blanks;
2. **A renderer** — the release may have dropped the UI feature entirely
   (here: subtitles).

So the localization becomes three reversible layers instead of a binary hack:

- replace text in the localization files;
- **bake the needed glyphs at compile time** into the `.u` packages;
- **re-implement the missing UI at render time** in a plugin.

The same shape applies to many UE1/UE2 titles: check whether the engine is already
wide-char, check which UI elements the release actually ships, then decide between
"recompile the packages" and "overlay at render time". No engine DLL is modified,
so the game stays verifiable and the patch stays removable.

## The technique, step by step

```
original resources (.u / .int / .ls0 / .uax / .bik)
   | unpack / analyse
   v
text   : .int -> spreadsheets -> .chs (UTF-8 for editing, UTF-16LE+BOM for the build)
glyphs : TrueTypeFontFactory bakes the used characters through GDI at compile time
   | UCC.exe make -nobind  (13 packages)
   v
game system\  +  SC1Subtitle.asi (runtime subtitles)
```

1. **Unpack / repack** — UE2 `.u` packages are rebuilt with `UCC`; `.int`/`.chs` are
   plain text; voice data lives in `MAPS.LM0` containers and `*.LS0` streams;
   cutscenes are Bink `.bik`.
2. **Text analysis** — the `.int` section/key layout is used as the skeleton and only
   values are replaced. Subtitle lines are keyed by `id = scene << 16 | row`, the
   sound-event ID taken from the SND sample node.
3. **Font analysis** — coverage is checked from the font's cmap/outlines before
   building (a missing glyph blocks the build). `TrueTypeFontFactory` needs
   `Path=..\System\LOCALIZATION` and `Wildcard=*.chs`, and the font must be really
   installed because UCC bakes through GDI.
4. **Rebuild** — `CompileAll.cmd` produces 13 `.u` packages; the only accepted result
   is `Success - 0 error(s), 0 warnings`.
5. **Runtime overlay** — because the release no longer has a subtitle renderer, the
   ASI hooks `Present` in `D3DDrv.dll`, rasterizes text with GDI into a D3D8 texture
   and draws it before the frame is presented. Three independent channels:
   main dialogue, NPC barks, cutscene SRT.

## What is in the repository

| Path | Contents |
|---|---|
| `SC1Subtitle.cpp` | The plugin: Present hook, three subtitle channels, Bink hooks, dumps |
| `SC1Subtitle.yaml` | Configuration (font, sizes, transparency, linger, sources) |
| `SC1Subtitle.asi` | Built x86 plugin (exports `InitializeASI`) |
| `subtitle_bytes.h` | Generated: audio byte length → subtitle row (group-head lookup) |
| `subtitle_dur.h` | Generated: subtitle ID → measured audio duration (ms) |
| `build_asi.bat` | Build script |
| `CHANGELOG.md` | Per-version notes |

The plugin reads, at runtime, from `<game>\system\SC1Subtitle\`: the YAML, the
subtitle table, the font and `VideoSubs/*.srt`. The `.u` packages and text files
are part of the patch distribution, not of this repository.

## Build

```bat
build_asi.bat
```

Requires MSVC x86, the Windows SDK and [MinHook](https://github.com/TsudaKageyu/minhook).
`subtitle_dur.h` is a committed table (2,636 IDs → measured audio milliseconds), so a
normal build does not need to regenerate it.

## Credits

- **Joshhhuaaa** — complete game UnrealScript sources and technical support,
  via [EnhancedSC](https://github.com/Joshhhuaaa/EnhancedSC) and
  [EnhancedSCCT](https://github.com/Joshhhuaaa/EnhancedSCCT). The ability to rebuild
  the `.u` packages from readable sources comes from this work.
- The **official Korean / Asian release** of the game — it ships the UnrealScript
  subtitle implementation (`EMainHUD.DrawSubTitle`, the `EPlayerController`
  `SubTitle*` fields). It is the proof that the engine can display localized
  subtitles at all, and the reference for how the retail build timed them.
- [Ultimate-ASI-Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader),
  [MinHook](https://github.com/TsudaKageyu/minhook),
  [Ghidra](https://github.com/NationalSecurityAgency/ghidra).

## Versioning

`MAJOR.MINOR.PATCH`, currently **v1.7.0**. Each version has a matching section in
`CHANGELOG.md`; tags are annotated and their message is the patch notes.
No GitHub Releases are published.

> Unofficial, non-commercial fan work, not affiliated with Ubisoft or the publisher.
> Reverse-engineering notes are included for study and interoperability only.
