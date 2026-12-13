# foo_flac2mp3

**[Download foo_flac2mp3.fb2k-component](https://github.com/mienaiyami/foo_flac2mp3/raw/main/foo_flac2mp3/foo_flac2mp3.fb2k-component)**
(foobar2000 2.x, 64-bit). Close foobar2000, double-click the file, and confirm.

A foobar2000 component that converts FLAC to MP3 with `lame.exe`. The MP3 goes next to the FLAC and gets all tags and
cover art, written by foobar2000's own tag writer. You can convert to **test** (FLAC kept, so you can compare
the two) or to **replace** (playlists switch to the MP3 and the FLAC goes to the Recycle Bin). You can also settle an
earlier test without converting again.

## The menu

Select tracks, right-click, then **Convert to MP3**:

| Command | What happens |
|---|---|
| **CBR 320 kbps / VBR V0 / V1 / V2** | **Test.** Writes `song.mp3` next to `song.flac` and keeps the FLAC. In every foobar2000 playlist holding the FLAC, the MP3 is added right after it, so you can A/B them. |
| **Replace FLAC with CBR 320 kbps / V0 / V1 / V2** | **Replace.** Converts every selected track first. Then, in one pass, playlists switch FLAC → MP3, and **last** the FLACs go to the Recycle Bin. Cancel during the conversion and nothing is replaced or deleted. |
| **Keep MP3, remove FLAC** | Settles a test in favour of the MP3, without converting again: playlists switch FLAC → MP3, then the FLAC goes to the Recycle Bin. |
| **Keep FLAC, remove MP3** | Settles a test in favour of the FLAC: playlists switch back to the FLAC, then the MP3 is **deleted permanently** (not to the Recycle Bin). |
| **Settings...** | Opens *Preferences > Tools > FLAC to MP3*. |

- For both **Keep** commands you can select either file of the pair, the FLAC or the MP3, or both.
- "Playlists switch" covers foobar2000 playlists (same position; Ctrl+Z undoes it per playlist) and `.m3u`/`.m3u8`
  files under the main folder you set in Preferences. When the kept file is already in a playlist, as it is after a
  test, the other entry is removed instead, so the track is never listed twice.
- Only FLACs ever go to the Recycle Bin. MP3s are deleted permanently, because they can be made again.
- Every command can be given a keyboard shortcut in *Preferences > Keyboard Shortcuts* (search for the name).

### Typical use

- **Not sure about the quality?** Run *Convert to MP3 ▸ VBR V0* and listen to both files, which sit side by side in
  the playlist. Then select either one and choose *Keep MP3, remove FLAC* or *Keep FLAC, remove MP3*.
- **Already sure?** Run *Convert to MP3 ▸ Replace FLAC with VBR V0*.

## The report

Each command ends with a report. It is shown in a window and also written to *View > Console*:

```
Replace FLAC with VBR V0
12 converted, 1 skipped, 0 failed in 41.3 s

Size:  FLAC 412.3 MB -> MP3 98.1 MB (76% smaller)
Saved 314.2 MB: 12 FLAC (412.3 MB) moved to the Recycle Bin, replaced by 98.1 MB of MP3.
       The space is freed when the Recycle Bin is emptied.

Playlists:
  "Default Playlist": 12 switched to MP3
  D:\Music\mood.m3u8: 3 switched

Tracks in D:\Music\Album:
  OK    01 - Intro.flac   31.2 MB -> 7.9 MB, 75% smaller, 245 kbps
  SKIP  02 - Song.flac: MP3 already exists (Overwrite is off)
```

The kbps value is the audio bitrate, measured before tags and cover art are added. A test run also tells you
how much keeping the MP3s would save.

## Settings — *Preferences > Tools > FLAC to MP3*

| Setting | Default | |
|---|---|---|
| Overwrite existing MP3 files | on | off = skip tracks whose `.mp3` already exists |
| Parallel conversions | 0 | 0 = one per CPU core |
| lame.exe | empty | empty = PATH, then `foobar2000\encoders\lame.exe` |
| **Test conversion:** add the MP3 right after its FLAC in foobar2000 playlists | on | locked playlists and autoplaylists are left alone |
| **Replace / Keep:** ask for confirmation before deleting files | on | the dialog shows how many files and how much data |
| Update foobar2000 playlists | on | locked playlists are skipped and reported |
| Update .m3u / .m3u8 files under: *folder* | on, folder empty | set the folder (e.g. `D:\Music`); empty = playlist files are never touched; dot-folders are skipped |
| Keep a .bak copy of each changed playlist file | off | writes `<playlist>.bak` before changing it |

Version 1.0 had a single "Delete the source FLAC" checkbox. Version 1.1 removed it, because the menu command now decides.

## Install / update / remove

- **Install or update:** close foobar2000, double-click `foo_flac2mp3.fb2k-component` (or *Preferences > Components >
  Install...*), then restart when asked. **FLAC to MP3** appears under *Preferences > Components*.
- **Remove:** *Preferences > Components*, right-click **FLAC to MP3**, choose *Remove*, then restart.
- **Needs** `lame.exe` on PATH or in `foobar2000\encoders`. The foobar2000 encoder pack includes it.

Tracks that aren't local `.flac` files, multi-track (cue sheet) FLACs, and sources with more than 2 channels are
skipped. The skips are listed in the report.

### From the command line

Use the bare command name. Paths like `Convert to MP3/VBR V0` are not recognised:
```
foobar2000.exe "/context_command:VBR V0" "D:\music\a.flac"
foobar2000.exe "/context_command:Replace FLAC with VBR V0" "D:\music\a.flac"
foobar2000.exe "/context_command:Keep MP3, remove FLAC" "D:\music\a.mp3"
```

## Build

Needs Windows 10/11 x64 and Visual Studio 2022 with the **Desktop development with C++** workload.
```powershell
# one time: fetch foobar2000 SDK 2026-10-01 and WTL 10.0.10320 into .\sdk
powershell -ExecutionPolicy Bypass -File .\setup-sdk.ps1

# build Release x64 and package it
powershell -ExecutionPolicy Bypass -File .\foo_flac2mp3\build.ps1
```
- The script writes `foo_flac2mp3\x64\Release\foo_flac2mp3.dll` and `foo_flac2mp3\foo_flac2mp3.fb2k-component`
  (a zip containing `x64/foo_flac2mp3.dll`).
- The package is committed, and the download link above points at it, so rebuild and commit it with every source change.
- The first build also compiles the SDK libraries and takes about a minute.
- To build from Visual Studio instead, open `foo_flac2mp3\foo_flac2mp3.vcxproj` and choose **Release | x64**.

### Testing a build without touching your foobar2000 profile
1. Copy the foobar2000 program folder somewhere and create an empty `portable_mode_enabled` file in it. It runs
   as a separate instance next to your normal foobar2000.
2. Put the DLL in `<copy>\profile\user-components-x64\foo_flac2mp3\`.
3. Optional: build with `$env:CL='/DFLAC2MP3_TEST'` and **Rebuild**. This test build:
   - skips the confirmation dialogs;
   - takes the playlist folder from the `FLAC2MP3_TEST_MAIN` environment variable;
   - writes a trace and every report to `%TEMP%\foo_flac2mp3_trace.log`.

   Do a normal Rebuild before packaging. Release builds contain none of this.

### Repository layout
```
Directory.Build.targets   adds the WTL include path to every MSBuild project below this folder
setup-sdk.ps1             downloads the foobar2000 SDK + WTL into sdk\ (git-ignored)
FlacToMp3.ps1             standalone GUI / CLI converter (see below)
FOOBAR-COMPONENT.md       design notes for the component
foo_flac2mp3\
  main.cpp                component info + the Convert to MP3 context menu
  preferences.cpp         Preferences > Tools > FLAC to MP3 (settings storage)
  converter.cpp           convert -> switch playlists -> delete, and the report
  flac2mp3.h              shared declarations (Settings, modes, entry points)
  foo_flac2mp3.rc         preferences dialog layout
  build.ps1               build + package as foo_flac2mp3.fb2k-component
```

## Standalone GUI (`FlacToMp3.ps1`)

A separate WinForms tool that works without foobar2000. It decodes with `flac.exe` and writes its own ID3v2.4
tags, so it needs `flac.exe` and `lame.exe` on PATH (for example, add `C:\Program Files\foobar2000\encoders` to PATH).
It doesn't have the test/keep workflow.

Launch it with a `FlacToMp3.cmd` placed in the music folder, next to this `flac2mp3` folder:
```bat
@echo off
start "" powershell.exe -NoProfile -ExecutionPolicy Bypass -STA -WindowStyle Hidden -File "%~dp0flac2mp3\FlacToMp3.ps1" -MainDir "%CD%."
```
- **Main folder:** the current directory. Only FLACs inside it are converted, and only playlists inside it are updated.
- **Input:** paste paths using a custom delimiter (default: new line), and/or use *Add files* / *Add folder*.
- **Options:** quality (CBR 320 / V0 / V1 / V2), Overwrite (default on), Delete source (Recycle Bin), and Update
  `.m3u`/`.m3u8` playlists (always writes a `.bak`).

CLI mode, used for testing:
```powershell
powershell -File FlacToMp3.ps1 -NoGui -MainDir D:\Music -Files "a.flac|sub\b.flac" -Delimiter "|" `
  -Quality V0 [-NoOverwrite] [-DeleteFlac] [-UpdatePlaylists]
```

## Files created next to your music
- `<name>.mp3.tmp` is written during a conversion and then renamed to `<name>.mp3`. It's only left behind if the
  conversion is interrupted.
- `<playlist>.bak` is a backup of a changed playlist. The component writes it only when that option is on; the
  standalone GUI always writes it.

If the music folder is synced or backed up, you may want to exclude these patterns.
