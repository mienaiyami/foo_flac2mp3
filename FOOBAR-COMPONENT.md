# FLAC → MP3 inside foobar2000

Build, install, settings and usage are in [README.md](README.md). This file records why the component exists
and how it behaves.

## Options considered

Context: foobar2000 2.x x64 with its built-in Converter (`foo_converter`). Option 2 needs a scripting component
such as JScript Panel 3. Option 3 needs Visual Studio 2022 with C++ to build.

### 1. foobar's own Converter — zero code
Right-click → Convert → LAME preset (320 / V0 / V1 / V2) with:
- Output folder: *Source track folder*
- Name format: `%filename%`
- If file already exists: *Overwrite*
- *Transfer metadata* on

Tags are written by foobar's own writer, so they match foobar's mapping exactly.
**Gaps:** it doesn't delete the source FLACs, and it doesn't replace FLAC→MP3 in playlists.
"Show output tracks when done" only makes a separate playlist.

### 2. Launch the external tool from foobar — small effort
A JScript Panel 3 button or context menu passes the selected paths to the standalone converter
(`FlacToMp3.ps1`, or a Go TUI). The same script can then replace items in foobar's own playlists
through the `plman` API. **Weak spot:** it has to wait for the external process to finish first.

### 3. Native foobar2000 component (C++, foobar2000 SDK) — chosen
Right-click → **Convert to MP3**:
- decodes with foobar's own decoders and encodes with `lame.exe`
- writes tags and cover art with **foobar's own tag writer**, so the result matches foobar exactly
- test or replace per command (see *Test vs replace* below); replacing switches FLAC→MP3 in **every foobar
  playlist** in the same position (undo with Ctrl+Z) and in `.m3u` / `.m3u8` files under a chosen main folder
- shows foobar's progress dialog with Cancel, and converts several files at once
- has its own settings page: *Preferences > Tools > FLAC to MP3*

**Risks:** a component runs inside foobar, so a crash takes foobar down. It was tested against a
separate portable foobar copy, not a real profile. A future major SDK change may need a rebuild.

### Comparison

| | Converter (1) | JScript + tool (2) | Component (3) |
|---|---|---|---|
| Tags identical to foobar | yes | close (own mapping) | yes |
| Delete source | no | yes | yes |
| foobar playlists updated | no | yes | yes |
| `.m3u8` files updated | no | yes | yes |
| Effort | none | small | largest |

## Test vs replace (1.1)
In 1.0 a global *Delete the source FLAC* checkbox decided whether a conversion was a test or a replacement, so
switching between the two meant a trip to Preferences, and a test could only be settled by converting again.
1.1 lets the menu command decide instead:

```
Convert to MP3 ▸
  CBR 320 kbps / VBR V0 / VBR V1 / VBR V2      test: FLAC kept, MP3 added after it in playlists
  ─────
  Replace FLAC with CBR 320 kbps / ...         convert, then switch playlists, then recycle the FLAC
  ─────
  Keep MP3, remove FLAC                        settle a test: switch playlists, recycle the FLAC
  Keep FLAC, remove MP3                        settle a test: switch playlists back, delete the MP3
  ─────
  Settings...
```
- The test items keep their 1.0 GUIDs, so keyboard shortcuts bound to them still work. A bare name must be unique
  for `/context_command`, which is why the replace items carry "Replace FLAC" in their own name. They sit in
  the same menu as the test items, separated only by a separator line, not in a submenu.
- Settling is one shared step, a list of *swaps* (`remove` → `keep`). *Replace FLAC* builds that list from the
  tracks that converted; the *Keep* commands build it from FLAC/MP3 pairs that already exist on disk.
- Playlist entries are matched by resolved file path, not by `metadb_handle` identity. A portable foobar2000 stores
  entries as `file-relative://`, and such a handle is a different object from the `file://` handle of the same file.
- If the kept file is already in a playlist (the A/B entry from a test), the other entry is removed instead of
  switched, both in foobar playlists and in `.m3u` files (together with its `#EXTINF` line).

## How a track is converted
1. foobar2000's own decoder writes the audio to a temp WAV in `%TEMP%` (16-bit, or 24-bit for hi-res sources).
   Sources with more than 2 channels are rejected, because LAME only encodes mono/stereo.
2. `lame.exe -S --noreplaygain <-b 320 | -V n>` encodes it to a temp MP3, which gets the LAME/Xing header for correct seeking.
   The process runs hidden, below normal priority, and is terminated on Cancel.
3. foobar2000's MP3 tag writer copies every tag plus ReplayGain (`input_info_writer`). Embedded pictures are then
   copied through `album_art_editor`.
4. The file is copied next to the FLAC as `song.mp3.tmp`, then renamed over `song.mp3`.
   Its modified time is set to the FLAC's.
5. Nothing is deleted per track. Settling (replace mode, or a Keep command) starts only after **every** track is done:
   - `.m3u`/`.m3u8` files under the main folder are rewritten on the worker thread. Dot-folders are skipped, and BOM,
     encoding, line endings and relative/absolute entry forms are kept.
   - Then, on the main thread, foobar playlists get `playlist_replace_item` / `playlist_remove_items`, with one undo
     backup per playlist.
   - **Last**, the removed files are deleted. FLACs go to the Recycle Bin in one `SHFileOperation` batch
     (`FOF_ALLOWUNDO`); files the batch couldn't remove are retried one by one. MP3s are deleted permanently with `DeleteFileW`.
   - Cancel skips settling entirely, so nothing is switched or deleted. `.m3u` files already rewritten when Cancel
     came stay valid, because both files still exist.
6. Test mode instead inserts each MP3 after its FLAC in foobar playlists (`playlist_insert_items`, one undo per playlist).
7. The report sums the sizes (FLAC vs MP3, space saved) and lists each track with its size change and its
   audio bitrate. The bitrate is measured on lame's output before tags and art are added.

## Tag behaviour (identical to foobar2000's built-in Converter)
- MP3s get **ID3v2.3 (UTF-16)** by default. Multi-value fields are joined (`Artist A / Artist B`, `Pop;Rock`),
  DATE → `TYER`, and non-standard fields (LABEL, LYRICS, MUSICBRAINZ_*, custom ones) → `TXXX`.
  To get ID3v2.4 with separate values, change foobar2000's MP3 tag-writing options (*Preferences > Advanced > Tagging*).
- Pictures are copied **by type**: front, back, disc, icon and artist. Picture descriptions and other picture types aren't
  carried over, because foobar2000's art API only knows those five types.

## Testing that was done
Tests ran against a **portable copy** of foobar2000 2.25 in a temp folder, never the real profile, using the
test build described in the README:
- **Input:** FLACs including one heavily tagged with Unicode, multi-value fields, totals, MusicBrainz IDs,
  custom fields, lyrics and two pictures; one real library track; and one 24-bit track. Plus a playlist with a
  BOM and CRLF line endings, and a copy of it inside a dot-folder.
- **V0 with delete:**
  - Files converted and the FLACs went to the Recycle Bin.
  - foobar's "Default Playlist" was updated to the MP3s.
  - `list.m3u8` was updated with BOM and CRLF kept; the dot-folder copy was untouched.
  - All tags and both pictures were present, the Xing header was there, and no temp files were left.
- **V2 with delete, `.bak` option off:** the same, and no `.bak` was written.
- **Release build, CBR 320, default settings:** converted with the FLAC kept and no confirmation; all 44 fields and the cover were present.
- **1.1 (portable copy, test build, real library tracks):**
  - Test V2 on two FLACs: both kept, MP3s written, each MP3 inserted after its FLAC in "Default Playlist".
    No `.m3u8` touched.
  - *Keep MP3* with the MP3 selected: the FLAC entry was removed from "Default Playlist" (the MP3 was already there).
    `list.m3u8` got `a.flac → a.mp3` with BOM and CRLF kept. In `dup.m3u8`, the `a.flac` entry and its `#EXTINF`
    were dropped because `a.mp3` was already listed. The dot-folder copy was untouched, and the FLAC was in the Recycle Bin.
  - *Keep FLAC* with the FLAC selected: the MP3 entry was removed from the playlist and the MP3 file was deleted (not recycled).
  - *Replace FLAC with VBR V0* on a FLAC in a subfolder, an absolute-path entry and a non-FLAC: both were converted,
    switched in the playlist and in `list.m3u8` (relative and absolute forms kept), and recycled. The non-FLAC was reported as skipped.
- **Preferences page (1.0):**
  - Appears under *Tools* and follows foobar's dark mode.
  - The playlist options are greyed out while *Delete* is off.
  - *Settings...* in the context menu opens it.
