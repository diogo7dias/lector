# Whole-repo over-engineering audit (ponytail)

Scope: lector at `d8fa12e648` (origin/main, 0.66.0). `src/`, `lib/`, the freeink-sdk code
the build links, `scripts/`, `sim/`, `test/`, `src/network/html/`, `platformio.ini`.
Report only: no code changed. Per-item detail is in
[ponytail-full-repo-items.md](ponytail-full-repo-items.md).

Not re-listed: P2-P6 and P8-P10 of the 0.65.0..0.66.0 diff audit, which shipped in 0.66.0.
P1 and P7 of that audit are still open and appear here as C3 and C10.

## Verdict

The firmware code is lean for its size. A copy-paste scan of `src/` and `lib/` (vendored code
excluded, 12-line window) found 633 duplicated lines, and each of the 45 `-D` flags in `platformio.ini` has a consumer (grep over the repo,
the SDK and the fetched libraries).
Most removable lines are inert files (old fixture generators, mockups) and test
scaffolding, not firmware. No cut here frees a meaningful amount of C3 heap; the flash
effect of the safe cuts is zero, because the linker already drops the dead code.

## How it was measured

- `pio run -e gh_release` at `d8fa12e648`: SUCCESS, `firmware.bin` 3,939,136 B of the
  6,553,600 B slot (60.1%). The embedded crash symbol table is 77.4 KB of that
  (`gen_symbol_table.py` build line).
- Dead code: sections under "Discarded input sections" in `firmware.map` whose symbol is
  absent from `firmware.elf` (`nm`), then a caller grep for each. 390 functions, 31,430 B,
  were compiled and dropped; most are SDK drivers for boards lector does not ship.
  A function inlined into its only caller shows up the same way, so each one listed
  below was confirmed by grep. This covers the C3 build only; each item was also grepped
  for X4 Pro guards.
- Flash per library: summed from the same map. Approximate (one bad attribution, to
  `Wire.cpp.o`, was seen and excluded).
- Duplicates: a line-window clone scan over tracked sources, vendored code excluded.
- Orphans: basename grep across the repo for every script.
- cppcheck is not installed on this box, so `unusedFunction` was not run.

## Ranked list

Rank is value: lines and complexity removed against risk. "Own PR" means the item can
ship alone.

| ID | Tag | What | Est. lines | Risk | Own PR |
|----|-----|------|-----------:|------|--------|
| C1 | delete | Sleep image move cluster, no production caller | 597 | low | yes |
| C2 | delete | Dead and test-only functions, `RecentWordList.h` | 190 | low | yes |
| C3 | shrink | Three HTML tokenizers share one core (old P1) | 250 | medium | yes |
| C4 | shrink | 94 host-test stub headers, 15 copies of one | 600 | low | yes |
| C5 | stdlib | Small helpers written 3 to 6 times | 120 | low | yes |
| C6 | delete | Ten fixture generator scripts nothing runs | 3991 | low | yes |
| C7 | delete | `mockups/`, 16 files nothing references | 3500 | low | yes |
| C8 | shrink | `fontconvert.py` and `fontconvert_sdcard.py` share code | 180 | low | yes |
| C9 | shrink | x3 and x4 sim specs are copies | 145 | low | yes |
| C10 | delete | Browser Markdown converter in FilesPage (old P7) | 75 | medium | yes |
| C11 | shrink | Four web pages repeat the same CSS and JS | 130 | medium | yes |
| C12 | shrink | Four C3 envs repeat the same flag lines | 20 | low | yes |
| C13 | shrink | `SectionLookup.cpp` opens the LUT the same way 5 times | 40 | low | yes |
| C14 | native | Two PNG decoders | 300 | high | yes |
| C15 | shrink | `ChapterXPathResolver.cpp` repeats its walk | 60 | medium | yes |
| C16 | shrink | End-of-book menu switch in three readers | 35 | low | yes |
| C17 | shrink | Word select and quote select share a word grid | 35 | medium | yes |
| C18 | delete | Unused `Imu` dependency and three stale lines | 33 | low | yes |
| C19 | delete | Second inflate library (uzlib) | 867 | high | yes |
| C20 | yagni | Second upload path (WebSocket) and its dependency | 435 | high | yes |

Totals are computed from this table by `awk`, not by eye:

- All items: 11,603 lines. That number is not the advice: 7,491 of it is inert files (C6,
  C7), and 1,302 is C19 and C20, which this report recommends keeping. Recommended
  firmware and test cuts (all items but C6, C7, C19, C20): 2,810 lines.
- By risk: low 9,451 lines (12 items), medium 550 (5 items), high 1,602 (3 items).
- Firmware and test code only (without the inert files C6 and C7): 4,112 lines.
- Dependencies removable: 1 with no behaviour change (`Imu`, C18); up to 3 more behind
  the high-risk items (PNGdec or the hand decoder in C14, uzlib in C19, WebSockets in C20).

Counts line (regenerate with the command at the end of this file):
`items=20 total=11603 low=12/9451 medium=5/550 high=3/1602`

## Dead code

- Never linked, no caller: C1, C2 (linker map plus grep). Both are leftovers: `git log -S`
  shows the wallpaper bulk moves were removed in `dc49769409` and dictionary lookup
  history in `7d7c15db07`, and the helpers stayed behind.
- Compiled and dropped, left alone: freeink-sdk drivers for other boards
  (`PaperMonoDriver` 58 functions, `Ed2208M5Driver` 37, `LgfxEpdDriver`, `M5OfficialDriver`,
  `Uc8253MurphyDriver`) and 36 `InputManager` functions. They cost no flash. Cutting them
  makes the fork diverge from Free-Ink for no gain.
- Compiled-out code: no `#if 0`, and no `#ifdef` whose macro is never defined. Two
  switches are constant in every build: `ENABLE_SERIAL_LOG` is set by all six envs, so its
  three `#ifdef` sites (`src/main.cpp:313`, `lib/Logging/Logging.h:51`,
  `lib/hal/HalPowerManager.cpp:252`) are always true; `LECTOR_X4PRO_SWAP_MIDS` is 0
  (`lib/hal/HalDisplay.cpp:250`) and stays as a panel calibration knob. The scan cannot
  see every `#if X` with a constant X, so this is not exhaustive.
- Unreachable settings: none found, partly verified. Of the names declared in
  `CrossPointSettings.h`, all but 21 fields are read directly outside the settings files.
  The 20 button-binding fields are read through `buttonBinding()` (4 callers) and
  `touchSleep` through `touchSleepMs()` (5 callers). `ReaderPrefs.h` and the per-row
  visibility of `SettingsList.h` were not checked.

## Duplicate implementations

- HTML tag stripping, three times: C3.
- PNG decoding, twice: C14.
- Inflate, twice: C19 (deliberate, documented in `lib/miniz/src/InflateStream.h:12-20`).
- File upload, twice in the browser UI plus WebDAV: C20.
- CRC-32, three flavours: `lib/Serialization/CredentialIntegrity.h:12`,
  `freeink::nearby::crc32Update` (`src/network/CrossPointWebServer.cpp:305`) and
  `esp_rom_crc32_le` (`src/activities/settings/FontDownloadActivity.cpp:603`). Part of C5.

## Unused dependencies

- `Imu=symlink://freeink-sdk/libs/hardware/Imu` (`platformio.ini:270`): no include of
  `Imu.h` in `src/`, `lib/` or the SDK, and no `Imu` symbol in the ELF. C18.
- Every other `lib_deps` entry has an include. Python and npm requirement files: every
  package has an importer (grep).

## Checked and kept

- `lib/JsonParser` beside ArduinoJson: the header records a measurement (1,784 B of fixed
  state against 24,466 B peak for ArduinoJson on the release payload). Keep.
- `ReaderPrefs.h` version table (v5 to v32): it is what keeps old sidecars readable. Keep.
- Per-board code and `HalDisplay.cpp:241-250` gray knobs: hardware calibration. Keep.
- `UITheme` over the single `BaseTheme`: already non-virtual, merging is a rename. Keep.
- `lib/hal`: 3,468 lines, wrappers carry the SD mutex and logging. Keep.

## Flash weight that is a product choice, not over-engineering

Measured in the C3 image, listed so the numbers exist: built-in ChareInk 12 pt 173 KB and
16 pt 221 KB beside 14 pt 196 KB (`.skills/SKILL.md:500` says 14 pt is the only built-in
reading font, which is stale); wolfSSL 265 KB; expat 62 KB; KOReader Sync 55 KB;
`FilesPageHtml` 42 KB; `jszip_minJs` 28 KB; `epub_optimizerJs` 17 KB.

## Coverage

| Area | Method | Read in full |
|------|--------|--------------|
| `src/`, `lib/` (own code) | linker map, caller grep, clone scan, helper-name grep | no; only the files cited |
| `lib/` vendored (expat, miniz, uzlib, MiniBidi) | who uses it, flash size | no, by design |
| freeink-sdk (linked libs) | linker map, include grep per library | no |
| `src/network/html/` | function list, clone scan, P7 range read | partly (`FilesPage.html` upload and article code) |
| `scripts/`, `bin/`, `mockups/` | reference grep per file | no |
| `sim/`, `test/` | clone scan, CMake registration, stub count | no |
| `platformio.ini` | read in full, consumer grep per flag | yes |

The "lean" verdict rests on these tool passes. `src/activities/settings`, the web server
C++ and the SDK were not read line by line.

## Not verified

- X4 Pro dead code. The linker pass used the C3 image only. Code that exists only on the
  S3 boards (TTF fonts, touch, frontlight, USB Drive) had no dead-code pass, and a function
  dropped on C3 can be live there: `ZipFile::buildEntryIndex` is dropped on C3 and called
  at `lib/Epub/Epub.cpp:890`. Every function listed in C1 and C2 was grepped across all of
  `src/` and `lib/`, so those hold for every board.

- `std::function` appears 95 times in 36 files against the repo's own rule. The flash cost
  was not measured, so it is not listed as a cut.
- C17 and the realistic share of C4 are estimates from clone lines, not from a trial edit.
- Nothing here was built with the cut applied. Each item names the check that would prove it.
- No sim suite was run: this change is one report file.

Regenerate the counts line:

```bash
awk -F'|' '/^\| C[0-9]+ /{n++; t+=$5; r=$6; gsub(/ /,"",r); c[r]++; s[r]+=$5}
  END{printf "items=%d total=%d low=%d/%d medium=%d/%d high=%d/%d\n",
  n,t,c["low"],s["low"],c["medium"],s["medium"],c["high"],s["high"]}' \
  docs/audit/ponytail-full-repo.md
```
