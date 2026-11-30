# Feature ideas from other readers (research, 2026-11-30)

Research only. Nothing here is decided. Sources: upstream CrossPoint (releases 2.0.0 and
2.1.0rc, open PRs, issues ranked by 👍), Xteink forks on GitHub, firmware round-ups, and
KOReader, Kindle and Kobo features. Reddit was not readable from this host (403 on
old.reddit JSON, 404/429 on the RSS feeds, and the search tools refuse reddit.com), so user
demand below comes from GitHub 👍 counts, comment counts and fork feature lists instead.

Checked against lector `origin/main` at f1dfc94c59 (0.66.0): README, USER_GUIDE.md,
`docs/`, `src/activities/`, release notes 0.52 to 0.66, and the git log for removals.

## What "Crossing" is

There is no firmware called Crossing. [Product Impossible's ecosystem map](https://productimpossible.com/articles/xteink-firmware-ecosystem/)
says so directly: several review sites "confidently describe a firmware called 'Crossing,'
with version numbers and feature lists. There is no such repository anywhere on GitHub."
The ereadersforum post "Crossing Firmware v1.2.10 for Xteink X3/X4: Cover Grid, In-App
Fonts, and Better Sync" matches [CrossInk v1.2.10](https://github.com/uxjulia/CrossInk/releases/tag/v1.2.10)
(2026-05-12: cover grid for recents, SD fonts from upstream, auto page turn interval). So
"Crossing" is a content-farm garble of **CrossInk**.

## Projects worth learning from

- [CrossPoint](https://github.com/crosspoint-reader/crosspoint-reader) (9k★). 2.0.0 added
  SD plugins, Bluetooth page turners, text highlights and clippings, OPDS 2. 2.1.0rc adds
  immediate anti-aliasing on X4 Pro/Classic, bookmark and session sync, Sync On Sleep,
  vocabulary history, a UI font picker.
- [CrossInk](https://github.com/uxjulia/CrossInk) (2k★). Typography and reading stats,
  stats and position sync between two devices, auto page turn, mark-as-finished.
- [CPR-vCodex](https://github.com/franssjz/cpr-vcodex) (458★). Stats lab, unified
  highlights anchored to visible text (survive repagination), multiple dictionaries,
  stable page numbers.
- [inx](https://github.com/obijuankenobiii/inx) (485★). Tabbed UI, annotations,
  favorites and tags, indexed library.
- [Papyrix](https://github.com/bigbag/papyrix-reader) (522★). FB2, Liang hyphenation,
  Knuth-Plass justification, LocalSend, SD recovery.
- [CrumBLE](https://github.com/imshentastic/CrumBLE) (105★). Collections, Bluetooth
  remote quick connect, cross-page highlights.
- [Duet](https://github.com/lauren-alexandra/duet-xteink), [YACP](https://github.com/Sichroteph/YACP),
  [inkMOD](https://github.com/alpzoloto-sudo/inkmod), [CrossPet](https://github.com/trilwu/crosspet),
  [paperpaw](https://github.com/hthoene/paperpaw): stats, battery work, FB2 and Russian,
  flashcards, plugin-only design.
- [KOReader](https://github.com/koreader/koreader): time-left estimates in the footer,
  book map, highlight export and Readwise sync, reading statistics, vocabulary builder.
- Kindle and Kobo stock: "time left in chapter/book", page-flip preview, recent-books swipe
  ([the-ebook-reader](https://blog.the-ebook-reader.com/2025/03/06/7-things-to-know-before-switching-from-kindle-to-kobo/)).

## Already in lector (do not re-propose)

Search in book, footnote pop-ups, printed page numbers (EPUB 3 page-list) and Go to Page,
dictionary with long-press and phrase lookup, Anki export, quotes with notes and a
My Clippings export, bookmarks with All Bookmarks, Return/Forward jump history, KOReader
sync with BookOrbit and Auto Sync on lock, Nearby sync and transfer, OPDS with Download &
Read, Calibre wireless, WebDAV, USB Drive, Send Article, Library with Authors and Series
tabs and next-in-series, cover grid, Mark Read, per-book settings and Reading Themes,
night mode, light schedule and Candle Fade, tap zone presets, Markdown and TXT readers,
image viewer with zoom, indented TOC, drop caps and small caps via Embedded Style,
`settings.json` on the card (backup is a file copy), queued page turns during a refresh
(`QueuedTurns.h`).

## Ranked candidates

Size: S = days, M = a week or two, L = more. Rank weighs reader value against cost and risk.

1. **Time left in chapter and book.** A status bar slot: "12 min left in chapter".
   Source: Kindle, Kobo, KOReader footer. Evidence: standard on every stock reader;
   upstream [#1416](https://github.com/crosspoint-reader/crosspoint-reader/issues/1416)
   asks for session time in the reader. Lector: has Pages This Session and Pages to
   Paragraph, no time estimate. Fit: a rolling pages-per-minute average in RAM, seeded
   per book from one small value in the progress file; no journal, so it does not bring
   back the removed stats. Size S. Risk low (estimate is noisy for the first minutes).

2. **Collapsible hierarchical TOC.** Fold sub-chapters, jump to parent.
   Source: KOReader, Kobo. Evidence: [#1442](https://github.com/crosspoint-reader/crosspoint-reader/issues/1442)
   (7👍, 6 comments). Lector: indents by level, no folding; long omnibus TOCs are a wall.
   Fit: level is already parsed (`EpubReaderChapterSelectionActivity.cpp:52`). Size S-M.
   Risk low.

3. **Switch dictionary from the lookup screen, and per book.**
   Source: vCodex, inkMOD (multiple dictionaries). Evidence: [#3128](https://github.com/crosspoint-reader/crosspoint-reader/issues/3128)
   (4👍), [#3647](https://github.com/crosspoint-reader/crosspoint-reader/issues/3647).
   Lector: one global dictionary in Settings. Fit: path swap, no new RAM. Size S. Risk low.
   Matters for language learners, who already use the Anki export.

4. **Bluetooth page turner.** Pair a remote, map short and long presses.
   Source: upstream [#3785](https://github.com/crosspoint-reader/crosspoint-reader/pull/3785)
   (merged 2.0), CrumBLE, CrossPet. Evidence: round-ups name "no Bluetooth" as the main
   loss versus stock ([pocketink](https://pocketink.io/blog/xteink-firmware-comparison-crosspoint-crossink-microreader-papyrix));
   CrossPet ships it as a separate build "due to memory constraints". Lector: none.
   Fit: X4 Pro first (PSRAM); on the C3 the BLE host stack costs tens of KB of internal
   heap and upstream needed [#2527](https://github.com/crosspoint-reader/crosspoint-reader/pull/2527)
   for OOM defenses. Port upstream's module (matches the match-CrossPoint rule). Size L.
   Risk high on C3, medium on S3.

5. **Lock controls.** A chord or menu row that ignores keys and touch until unlocked.
   Source: upstream PRs [#4389](https://github.com/crosspoint-reader/crosspoint-reader/pull/4389),
   [#2789](https://github.com/crosspoint-reader/crosspoint-reader/pull/2789). Evidence:
   [#3459](https://github.com/crosspoint-reader/crosspoint-reader/issues/3459) pocket lock (4👍),
   [#1933](https://github.com/crosspoint-reader/crosspoint-reader/issues/1933) (4👍),
   discussion [#4346](https://github.com/crosspoint-reader/crosspoint-reader/discussions/4346).
   Lector: none. Fit: one flag in `MappedInputManager::update()`, touch suppressed. Size S.
   Risk low (needs a clear way out, or users think it froze).

6. **Annotation and bookmark sync with BookOrbit/KOReader.** Push quotes, notes and
   bookmarks, not only position. Source: upstream 2.1.0rc (bookmark and session sync),
   KOReader plus Readwise. Evidence: [#2612](https://github.com/crosspoint-reader/crosspoint-reader/issues/2612)
   (5👍, 11 comments). Lector: quotes, notes and clippings exist; sync carries position
   only; the BookOrbit annotations endpoint is an open question already. Size M. Risk
   medium (xpath anchoring; lector already pins KOReader xpaths in tests).

7. **Stable page numbers for books without a page-list.** Synthetic pages (for example
   one page per 1,024 characters, as Adobe and KOReader reference pages do) that do not
   move with font size. Source: vCodex "Stable Page Numbers", Duet x-locations.
   Evidence: [#1833](https://github.com/crosspoint-reader/crosspoint-reader/issues/1833) (6👍)
   asks for book page numbers. Lector: printed pages only for EPUB 3 with a page-list;
   otherwise chapter pages. Fit: character offsets are known at layout; store per
   paragraph in section.bin (version bump). Size M. Risk low-medium.

8. **Knuth-Plass line breaking.** Whole-paragraph justification, fewer rivers and loose
   lines. Source: upstream [#4522](https://github.com/crosspoint-reader/crosspoint-reader/pull/4522)
   (open, 9 comments), Papyrix ships it. Evidence: typography-focused forks are the most
   starred. Lector: greedy breaking plus "distribute every justification pixel" (v57).
   Fit: DP per paragraph at layout time only, cached in section.bin; measure C3 chapter
   build time. Size M. Risk medium (layout regressions; section version bump). Pairs with
   item 17: without hyphenation it gains less.

9. **Chapter ticks on the book progress bar.** Source: KOReader, Kindle. Evidence:
    discussion [#3861](https://github.com/crosspoint-reader/crosspoint-reader/discussions/3861).
    Lector: Book Bar and Chapter Bar, no ticks. Fit: TOC percentages already computed for
    the chapter list. Size S. Risk low.

10. **Folder upload in File Transfer.** Evidence: [#1382](https://github.com/crosspoint-reader/crosspoint-reader/issues/1382)
    (5👍). Lector: `FontsPage.html` already uses a directory picker; reuse it on the files
    page. Size S. Risk low (path validation with `FsHelpers::isSafePathComponent`).

11. **Edge and corner touch actions.** Bind corners or edge swipes to actions (bookmark,
    night mode, menu). Source: upstream [#4560](https://github.com/crosspoint-reader/crosspoint-reader/pull/4560)
    (21 comments), discussions [#4222](https://github.com/crosspoint-reader/crosspoint-reader/discussions/4222),
    [#4402](https://github.com/crosspoint-reader/crosspoint-reader/discussions/4402).
    Lector: tap zone presets. Size S-M. Risk medium (gesture conflicts with the Home and
    light-panel swipes).

12. **Collections or favorites shelf.** Source: CrumBLE collections, inx favorites and
    tags, upstream [#4448](https://github.com/crosspoint-reader/crosspoint-reader/pull/4448).
    Lector: Library with Authors, Series, filters, Mark Read; no user lists. Fit: one
    small JSON of paths; `LibraryIndex` exists. Size M. Risk low.

13. **Night mode on a schedule.** Source: discussion [#4242](https://github.com/crosspoint-reader/crosspoint-reader/discussions/4242).
    Lector: Light Schedule and clock-following warmth exist; night mode is manual. Fit:
    reuse the light schedule times. Size S. Risk low. Needs a clock chip (X3, X4 Pro).

14. **WPA2-Enterprise (eduroam) Wi-Fi.** Evidence: discussion [#4617](https://github.com/crosspoint-reader/crosspoint-reader/discussions/4617)
    (4 votes, newest Ideas leader). Lector: no WPA2-Enterprise code found in `src/`. Fit: ESP-IDF has the
    supplicant; S3 first. Size M. Risk medium (TLS certs, RAM on C3).

15. **LocalSend receiver.** Send from a phone's LocalSend app with no browser.
    Source: upstream [#4378](https://github.com/crosspoint-reader/crosspoint-reader/pull/4378)
    (29 comments), Papyrix. Lector: web transfer, Calibre, Nearby, Send Article. Fit:
    LocalSend v2 wants an HTTPS server with a self-signed cert; heavy on C3. Size M.
    Risk medium-high. Value overlaps what lector has.

16. **FB2 books.** Evidence: [#592](https://github.com/crosspoint-reader/crosspoint-reader/issues/592)
    (8👍); inkMOD and Papyrix exist for it. Lector: none; UI is English only, so the main
    FB2 audience (Russian speakers) is not lector's audience. Size M-L (convert to the EPUB
    pipeline, as upstream did for TXT/Markdown). Risk medium.

## Removed on purpose, demand still visible

Lector cut these deliberately. Listed so the decision is made with the evidence, not to
argue for them.

17. **Hyphenation** (removed in dd69fc2a76: 351,458 B of pattern tries). Demand: upstream
    hyphenation manager [#3706](https://github.com/crosspoint-reader/crosspoint-reader/pull/3706)
    (24 comments), Greek and Turkish PRs, Papyrix, Duet (ten languages), CrossPet. A path
    that costs no flash already exists: branch commits 4d6aa4ca01 and fe4d212bbd load
    packs from the SD card (not on main). Value is highest with justified text and narrow
    X4 lines. Size M. Risk medium (section version bump, dictionary lookups across
    hyphen breaks, upstream [#3443](https://github.com/crosspoint-reader/crosspoint-reader/issues/3443)).

18. **Text anti-aliasing on X4 Pro** (removed in c93ec51483: the grey pass was 467 ms of
    a 1,215 ms turn). Upstream 2.1.0rc says X4 Pro and X4 Classic now get "immediate AA"
    with "no second pass to wait for". Worth measuring that change on the UC8279 before
    deciding. Size M. Risk medium (speed is the reason it went).

19. **Reading statistics** (removed twice: 388c58bbce, then the journal in b61a14ae96).
    Demand: [#1600](https://github.com/crosspoint-reader/crosspoint-reader/issues/1600)
    (11👍), and vCodex, Duet, CrossInk and CrossPet are built around stats. Item 1 gives
    the most-used part (time left) without a journal. Keep the rest out.

20. **Auto page turn** (removed in f77be1e005). Upstream [#1219](https://github.com/crosspoint-reader/crosspoint-reader/pull/1219),
    CrossInk (5-120 s), CrossPet, inx keep it. Low reader value; Size S if wanted back.

## Checked and dropped

- Charge limit at 80% ([#2537](https://github.com/crosspoint-reader/crosspoint-reader/issues/2537), 6👍):
  depends on whether the charger is controllable; check the X4 Pro charger and the
  GPIO21 STAT question first. Not a feature until the hardware says yes.
- Plugins (upstream 2.0): a platform, not a reading feature; RAM and scope cost.
- Vertical writing (tategaki, [#3475](https://github.com/crosspoint-reader/crosspoint-reader/issues/3475)): large, niche.
- Text-to-speech: no audio hardware.
- Games, flashcard apps, Pomodoro, pets, weather or QR wallet screens, Wikipedia and
  Reddit apps, PalmOS: gimmicks for a dedicated reader.
- Sync on sleep ([#2816](https://github.com/crosspoint-reader/crosspoint-reader/issues/2816),
  9👍), long-press lookup ([#3778](https://github.com/crosspoint-reader/crosspoint-reader/issues/3778)),
  search in book ([#1984](https://github.com/crosspoint-reader/crosspoint-reader/issues/1984)),
  per-book Embedded Style ([#786](https://github.com/crosspoint-reader/crosspoint-reader/issues/786)):
  lector already has them.
