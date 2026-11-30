# Whole-repo audit: item detail

Index, totals and method: [ponytail-full-repo.md](ponytail-full-repo.md). All line numbers
are at `d8fa12e648`. "Gate" means `gh_release` and `x4pro` build plus ctest.

## C1 delete: sleep image move cluster

- Files: `src/sleep/SleepImageMove.h` (139), `src/sleep/SdSleepImageFs.h` (19),
  `src/sleep/SdSleepImageFs.cpp` (56), `src/sleep/WallpaperNeighbour.h` (55),
  `test/sleep_favorites/SleepImageMoveTest.cpp` (228),
  `test/sleep_favorites/WallpaperNeighbourTest.cpp` (100), two lines of
  `test/sleep_favorites/CMakeLists.txt`.
- History: the bulk wallpaper moves were removed in `dc49769409`; these helpers stayed.
- Evidence: no production file includes any of the three headers; `moveImagesByFavorite`,
  `countImagesByFavorite`, `neighbourWallpaper` and `SdSleepImageFs` have no caller in
  `src/` or `lib/`; zero matching symbols in the C3 ELF.
- Cut: delete the files. Keep `FavoriteImageNamesTest.cpp`, whose subject is live.
- Lines: 597. Risk: low, nothing links it. Heap and flash: none.
- Prove: gate. Own PR: yes.

## C2 delete: dead and test-only functions

- No caller anywhere (definition and declaration only):
  `OtaUpdater::errorName` `src/network/OtaUpdater.cpp:69` (23 lines),
  `WifiSession::stateName` `lib/WifiSession/WifiSession.cpp:8` (17),
  `I18n::getLanguageName` `lib/I18n/I18n.cpp:37` (7),
  `SdCardFontRegistry::getFamilyIndex` `lib/EpdFont/SdCardFontRegistry.cpp:288` (6),
  the two-argument `Epub::loadMetadata` `lib/Epub/Epub.cpp:430` (5),
  `HalPowerManager::getBatteryMillivolts` `lib/hal/HalPowerManager.cpp:325` (4),
  `EpubReaderActivity::readerOverridePath`
  `src/activities/reader/EpubReaderActivityPrefs.cpp:23` (2).
- Called only by tests: `FsHelpers::finalPathForPartial` `lib/FsHelpers/FsHelpers.cpp:208`
  and `nearby_position::setAnchor` `lib/NearbyPositionSync/NearbyPositionProtocol.cpp:140`.
- Kept: `TransferSession::hasResumablePartialFile`
  (`lib/NearbyFileTransfer/NearbyFileSession.cpp:376`) is also test-only, but
  `NearbyFileResumeTest` uses it to assert that a stopped transfer keeps its partial
  file. That is a data-loss check, so it stays.
- Header with a test and no user: `src/util/RecentWordList.h` (26) and `test/recent_words/` (53).
- Lines: about 190 with declarations and the tests that go with them. Risk: low.
  `getBatteryMillivolts` is a read-out, not a calibration knob.
- Prove: gate; a missed caller is a link error. Own PR: yes.

## C3 shrink: three HTML tokenizers (old P1, still open)

- `src/util/BookSearch.h:274-558` (`HtmlStreamScanner`),
  `lib/Epub/Epub/FootnoteExtractor.cpp:214-597` (`appendTextByte`, `flushEntity`,
  `finishStartTag`, `finishEndTag`, `feed`), `src/util/HtmlToPlainText.cpp` (153).
  Each has its own tag state machine, skip list and entity decoder.
- Cut: one streaming tokenizer that emits text, start tag and end tag events; the three
  users keep only their own rules. `lookupHtmlEntity` is already shared.
- Lines: about 250. Risk: medium. Search hit offsets must still match
  `ChapterHtmlSlimParser`; `test/book_search/BookSearchParserParityTest.cpp` guards that.
- Heap: neutral if the core stays a fixed struct. Flash: a few KB less, not measured.
- Prove: ctest `book_search`, `footnote_popup`, `html_to_plain_text`; sim x4pro search and
  footnote flows. Own PR: yes.

## C4 shrink: host-test stub headers

- 94 stub files, 2,349 lines, under `test/*/stubs/`. Copies: `Logging.h` 15,
  `HalStorage.h` 11, `Arduino.h` 10, `Epub.h` 5, `Print.h` 4, `GfxRenderer.h` 4.
  Four of the `Logging.h` copies are byte-identical.
- Cut: a shared `test/stubs/` on the include path; a suite keeps a local stub only when
  it needs different behaviour.
- Lines: 600 is the estimate. The ceiling, keeping the largest copy of each of ten
  headers, is 1,179; the `HalStorage.h` copies differ, so not all of that is real.
- Risk: low, tests only. Prove: ctest count unchanged (2,207 at the last gate). Own PR: yes.

## C5 stdlib: small helpers written several times

- UTF-8 encode, 4 times: `lib/Utf8/Utf8.cpp:145` (`utf8EncodeCodepoint`),
  `src/util/BookSearch.h:86`, `lib/Epub/Epub/FootnoteExtractor.cpp:98`,
  `src/util/HtmlToPlainText.cpp:46`.
- Percent decode, 3 times: `lib/FsHelpers/FsHelpers.cpp:24`,
  `lib/Epub/Epub/FootnoteExtractor.cpp:50`, `src/network/FetchUrlPolicy.h:31`.
- Hex digit, 5 times: `FootnoteExtractor.cpp:43`, `lib/Epub/Epub/css/CssParser.cpp:333`,
  `FsHelpers.cpp:17`, `lib/TrustedRoots/TrustedPins.h:27`, `FetchUrlPolicy.h:22`.
- ASCII lower, 4 times, and ASCII space, 6 times, beside `lib/AsciiText/AsciiText.h`,
  which exists for exactly this.
- CRC-32: `CredentialIntegrity.h:12` could call `esp_rom_crc32_le` on device; it is
  `constexpr` for a host test, so leave it unless that test moves.
- Cut: use `Utf8.h`, `FsHelpers` and `AsciiText.h` everywhere.
- Lines: about 120. Risk: low. The copies differ on edge cases (surrogates, `\f` as
  space), so pick the strict one and let the tests say so.
- Prove: ctest. Own PR: yes, or folded into C3.

## C6 delete: fixture generators nothing runs

- `scripts/generate_test_epub.py` (727), `generate_kerning_ligature_epub.py` (1,714),
  `generate_test_bmps.py` (332), `generate_userguide_epub.py` (329),
  `generate_br_section_break_epub.py` (274), `generate_supsub_test_epub.py` (232),
  `generate_dictionary_synonyms_test_epub.py` (145), `generate_publisher_styling_epub.py` (82),
  `generate_inline_images_epub.py` (78), `generate_page_list_epub.py` (58).
- Evidence: no file in the repo names any of them. Eight write into `test/epubs/`, where
  the output is committed, so those fixtures survive. Two do not:
  `generate_test_bmps.py` writes `./test_bmps/` and `generate_userguide_epub.py` writes
  `CrossPoint_User_Guide.epub`; neither output is tracked, so deleting those two removes
  the only way to make them.
- Cut: delete, or keep only the three written for lector (inline images, page list,
  publisher styling, all October 2026). The rest came with CrossPoint.
- Lines: 3,991. Risk: low; the cost is losing the recipe for a fixture.
- Prove: nothing to run. Own PR: yes.

## C7 delete: mockups

- `mockups/`: 16 tracked files, 3,500 lines, 452 KB. Only `.token-limit-ignore` names it.
- Cut: remove from the repo; the standing rule is that mockups stay local.
- Lines: 3,500. Risk: low. Prove: nothing to run. Own PR: yes.

## C8 shrink: the two font converters

- `lib/EpdFont/scripts/fontconvert.py` (1,090) and `fontconvert_sdcard.py` (1,097) share
  eight blocks, 182 lines, for example `fontconvert.py:560` and `fontconvert_sdcard.py:416`.
- Cut: the SD converter imports the shared functions.
- Lines: about 180. Risk: low. Prove: regenerate the built-in fonts and one SD font,
  `git diff` and `cmp` must show no change. Own PR: yes.

## C9 shrink: x3 and x4 sim specs

- `sim/tests/x3/quick-panel.e2e.ts` and `sim/tests/x4/quick-panel.e2e.ts` (54 shared lines
  from line 8), `toolbar.e2e.ts` (39, 21 and 17), `reading.e2e.ts` (14). Both boards run
  the same C3 binary.
- Cut: one shared spec module that both folders import.
- Lines: about 145. Risk: low. Prove: `test:e2e:x3` and `test:e2e:x4`, same test count.
  Own PR: yes.

## C10 delete: browser Markdown converter (old P7, still open)

- `src/network/html/FilesPage.html:4844-4922`: `detectArticleFormat`,
  `renderInlineMarkdown`, `markdownToXhtml`.
- Why: the firmware reads `.md` itself since 0.66.0, so Send Article can upload pasted
  Markdown as a `.md` file and keep the EPUB path for pasted HTML only.
- Lines: about 75. Risk: medium, a visible change: the article lands as `.md`, not EPUB.
  Needs a `USER_GUIDE.md` line. Flash: under 1 KB, the page is stored compressed.
- Prove: sim x4pro, send a Markdown article, open it in the Markdown reader. Own PR: yes.

## C11 shrink: CSS and JS repeated in the four web pages

- The same base stylesheet block opens `HomePage.html:7`, `FontsPage.html:7`,
  `SettingsPage.html:26` and `FilesPage.html:28` (33, 29, 24 and 18 shared lines by pair),
  with a second block at `HomePage.html:130`. `escapeHtml` and `formatFileSize` are
  defined three times each.
- Cut: one `/app.css` and one `/app.js` route, or one include that `build_html.py` inlines.
  The inline form keeps one request per page and removes only source lines.
- Lines: about 130. Risk: medium for the route form (one more request against a small
  server), low for the build-time include. Flash: under 2 KB.
- Prove: open each page from the device; `docs/webserver-endpoints.md` if a route is
  added. Own PR: yes.

## C12 shrink: repeated env flags

- `platformio.ini:293-299`, `308-313`, `327-332`, `341-346`: `default`, `gh_release`,
  `testkit` and `gh_release_rc` each repeat the two device flags, the SSD1677 flags and
  the C3 Wi-Fi sdkconfig. `x4c` (`:415`) repeats eight `x4pro` flags.
- Cut: a `[c3]` section the four envs extend.
- Lines: about 20. Risk: low if the resolved values are identical; a changed
  `custom_sdkconfig` string rebuilds the framework and wipes the other env's build dir.
- Prove: `pio project config --json-output` before and after must match per env.
  Own PR: yes.

## C13 shrink: section LUT preamble

- `lib/Epub/Epub/SectionLookup.cpp:110`, `149`, `187`, `236`, `284`: each opens the file,
  seeks a header field, reads an offset and range-checks it.
- Cut: one helper returning the opened file and offset.
- Lines: about 40. Risk: low, no format change. Prove: ctest section suites, sim reading.
  Own PR: yes.

## C14 native: two PNG decoders

- `lib/PngToBmpConverter/PngToBmpConverter.cpp:16-294` decodes PNG by hand (chunks,
  filters, Paeth, palette) on `InflateStream`, for covers. Book images use PNGdec
  (`lib/Epub/Epub/converters/PngToFramebufferConverter.cpp:8`).
- Flash in the C3 image: PNGdec 22.8 KB, the hand decoder 4.7 KB.
- Two ways out. Use PNGdec for covers: about 300 lines less, but covers then need the
  42 KB PNGdec state (`PngToFramebufferConverter.cpp:68-73`) where the hand decoder borrows
  the framebuffer. Or use the hand decoder for book images: drops PNGdec, its three
  patches and about 18 KB of flash, but it must first match PNGdec on interlaced and
  16-bit files.
- Risk: high either way, on C3 heap or on image output. A changed image output needs the
  `.tN.pxc` tag bump in `ImageBlock.cpp`.
- Prove: `test/fuzz/image`, `test_png_images.epub` and `test_mixed_images.epub` on the x4
  sim with heap figures, then a device check. Own PR: yes. Not recommended without a
  heap measurement.

## C15 shrink: KOReader XPath walk

- `lib/KOReaderSync/ChapterXPathResolver.cpp:241` and `:381` (23 lines), `:122`, `:258`
  and `:398` (10 each), `:172` and `:474`, `:318` and `:478`.
- Cut: one walk with a visitor.
- Lines: about 60. Risk: medium, a wrong position syncs to the wrong page.
- Prove: ctest `koreader_xpath_resolver`, `progress_comparison`. Own PR: yes.

## C16 shrink: end-of-book menu switch

- `src/activities/reader/TxtReaderActivity.cpp:126-146`,
  `XtcReaderActivity.cpp:115-135`, `EpubReaderActivityLoop.cpp:189`.
- Cut: one function in `EndOfBookOptions` that takes the three callbacks.
- Lines: about 35. Risk: low. Prove: ctest `end_of_book`, sim reading to the last page.
  Own PR: yes.

## C17 shrink: word grid in two selectors

- `DictionaryWordSelectActivity.cpp:98` and `QuoteSelectActivity.cpp:155` (13 lines),
  `:136` and `:177` (9), and the headers at `:29` and `:43` (11).
- Lines: 35 seen by the clone scan; the real overlap is likely larger. Unverified.
- Risk: medium, two touch flows. Prove: sim x4pro `touch-select`. Own PR: yes.

## C18 delete: unused dependency and stale lines

- `platformio.ini:270`: `Imu` is compiled for every build and never used.
- `src/activities/settings/FontDownloadActivity.h:25-27`: the fallback
  `FONT_MANIFEST_REPO` names the CrossPoint font repo; `platformio.ini` always overrides it.
  A build that lost the flag would fetch the wrong library silently. Make it a plain
  constant or an `#error`.
- `.token-limit-ignore`: `lib/picojpeg/` no longer exists.
- `scripts/register_unit_tests_target.py` (28 lines): adds `pio run -t unit-tests`; no
  doc or workflow calls that target (`ci.yml:281` is a job name). Unverified that nobody
  types it.
- Lines: 33. Risk: low. Prove: gate. Own PR: yes.

## C19 delete: uzlib

- `lib/uzlib` (694 lines of `tinflate.c`) and `lib/InflateReader` (173) beside miniz.
  Users: `lib/EpdFont/FontDecompressor.h:51`, `lib/hal/SymbolTable.cpp:41`,
  `src/util/DictZip.cpp:39`. Flash: uzlib 2.1 KB, InflateReader 0.4 KB.
- Risk: high. miniz needs about 11 KB of state where uzlib needs almost none, and the
  font path runs on every page render on the C3. The split is deliberate.
- Lines: 867. Prove: heap trace on the x4 sim while turning pages with a compressed font.
  Own PR: yes. Recommendation: keep.

## C20 yagni: WebSocket upload

- Browser uploads go over WebSocket first and fall back to HTTP
  (`FilesPage.html:4088`, `:4223`, `:4515-4537`). Server:
  `CrossPointWebServer.cpp:2116-2420` beside the HTTP handler at `:1087`. WebDAV
  (`WebDAVHandler.cpp`, 850 lines) is a third way in.
- Cut: drop the WebSocket path and `links2004/WebSockets`. About 300 lines of C++ and 135
  of JavaScript; 9.2 KB of flash and two 240 B client slots.
- Risk: high. It loses resume after a dropped upload and the faster path CrossPoint
  added it for. Upload validation stays in the shared code and must not move.
- Prove: upload a 20 MB file from a browser on a device, time it against today.
  Own PR: yes. Recommendation: keep unless upload speed over HTTP is measured as equal.
