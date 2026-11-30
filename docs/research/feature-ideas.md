# Feature ideas from other readers (research, 2026-11-30)

Research only. Nothing here is decided. Sources: upstream CrossPoint (releases 2.0.0 and
2.1.0rc, open PRs, issues and discussions ranked by votes), Xteink forks on GitHub, the
stock XT Licorice firmware, KOReader, and Reddit. Reddit was read through the
[Arctic Shift](https://arctic-shift.photon-reddit.com) archive (2,300 posts: r/xteink from
2026-10-05, r/xteinkereader from 2026-11-19, plus top-level comments of the threads cited).
The archive stores scores at ingest time, so Reddit evidence below is comment counts and
quotes, not upvotes. GitHub 👍 and comment counts were pulled with `gh` on 2026-11-30.

Checked against lector `origin/main` at f1dfc94c59 (0.66.0): README, USER_GUIDE.md,
`docs/`, `src/`, release notes 0.52 to 0.66, and the git log for removals. "Fit" lines are
estimates from reading the feature's neighbourhood, not designs.

## What "Crossing" is

No repository called Crossing was found on GitHub, and Product Impossible's
[firmware map](https://productimpossible.com/articles/xteink-firmware-ecosystem/) reports
the same (several review sites describe a "Crossing" firmware that has no repository). The
title of the ereadersforum post "Crossing Firmware v1.2.10 for Xteink X3/X4: Cover Grid,
In-App Fonts, and Better Sync for Large Books" matches
[CrossInk v1.2.10](https://github.com/uxjulia/CrossInk/releases/tag/v1.2.10) (2026-05-12:
cover grid for recents, SD fonts, auto page turn interval). The ereadersforum pages refuse
automated fetches, so the post body was not read. Best match: a garbled **CrossInk**. Worth
asking Diogo where he saw the name.

## The competitor that matters: stock XT Licorice

Xteink's own X4 Pro and X4 Classic firmware, "XT Licorice", now ships every few days and is
pulling users away from CrossInk and CrossPoint on r/xteink: "Hello Licorice, Bye CrossInk?"
(122 comments), "Licorice is better than CrossPoint" (73), "Licorice vs. CrossPoint vs.
CrossInk" (60). What switchers name: near-instant layout with no EPUB optimizer step,
daily/weekly/monthly reading stats, highlights in two taps, hyphenation with justified text,
Bluetooth page turners, KOReader sync, OPDS and Calibre, zero margins, a lock screen. One
user stays on Licorice only for the page turner: "i'm going to stay on licorice even though
i like crossink 1000x better". Complaints: Polish hyphenation leaves gaps, footnotes missed,
Wi-Fi passwords forgotten, KOReader sync and BookOrbit fetch failing.

## Projects worth learning from

- [CrossPoint](https://github.com/crosspoint-reader/crosspoint-reader) (9k★). 2.0.0: SD
  plugins, Bluetooth page turners, highlights and clippings, OPDS 2. 2.1.0rc: immediate
  anti-aliasing on X4 Pro/Classic, bookmark and session sync, Sync On Sleep, vocabulary file.
- [CrossInk](https://github.com/uxjulia/CrossInk) (2k★). Typography, reading stats synced
  between two devices, auto page turn.
- [CPR-vCodex](https://github.com/franssjz/cpr-vcodex) (458★). Stats, highlights anchored to
  visible text so they survive repagination, multiple dictionaries, stable page numbers.
- [Papyrix](https://github.com/bigbag/papyrix-reader) (522★). FB2, Liang hyphenation,
  Knuth-Plass justification, LocalSend.
- [inx](https://github.com/obijuankenobiii/inx) (485★), [CrumBLE](https://github.com/imshentastic/CrumBLE)
  (105★): favorites, tags, collections, Bluetooth quick connect.
- CrossNext (X4 Pro fork, r/xteink release post with 147 comments), [Duet](https://github.com/lauren-alexandra/duet-xteink),
  [YACP](https://github.com/Sichroteph/YACP), [inkMOD](https://github.com/alpzoloto-sudo/inkmod),
  [CrossPet](https://github.com/trilwu/crosspet): stats, battery work, FB2, study apps.
- [KOReader](https://github.com/koreader/koreader): footer items `book_time_to_read` and
  `chapter_time_to_read` (`frontend/apps/reader/modules/readerfooter.lua`), highlight
  export, statistics, vocabulary builder.

## Already in lector (do not re-propose)

Search in book, footnote pop-ups, printed page numbers (EPUB 3 page-list) and Go to Page,
dictionary with long-press and phrase lookup, fallback search across installed dictionaries,
Anki export, quotes with notes, `My Clippings.txt`, quote upload to BookOrbit
(`src/util/QuoteSync.cpp`), Quote of the Day sleep screen, bookmarks with All Bookmarks,
Return/Forward, KOReader sync with Auto Sync on lock, Nearby sync and transfer, OPDS with
Download & Read, Calibre wireless, WebDAV, USB Drive, Send Article, Library with search,
Authors and Series tabs, cover grid, Mark Read, on-device Rename and Move to folder,
per-book settings and Reading Themes, night mode, light schedule, tap zone presets,
chapter marks on the progress bar (`StatusBar.h` `chapterMarks`), queued page turns
(`QueuedTurns.h`), indented TOC, drop caps and small caps, Markdown and TXT readers.

## Ranked candidates

Size: S = days, M = a week or two, L = more. Rank weighs reader value against cost and risk.

1. **Bluetooth page turner.** Pair a remote, map short and long presses.
   Source: upstream [#3785](https://github.com/crosspoint-reader/crosspoint-reader/pull/3785)
   (merged for 2.0, 19 comments), CrumBLE, CrossPet, Licorice. Evidence: r/xteink "I cant
   believe how well my kobo page turner works with the x4 pro" (54 comments); "Page turner
   clickers and everyone's use case" (18): tendonitis, reading propped up in bed, treadmill;
   users stay on stock for it. Lector: none. Fit (estimate): X4 Pro first (PSRAM); on the C3
   the BLE host stack needs tens of KB of internal heap, and upstream added OOM defenses in
   [#2527](https://github.com/crosspoint-reader/crosspoint-reader/pull/2527). Port
   upstream's module, per the match-CrossPoint rule. Size L. Risk medium on S3, high on C3.

2. **Time left and time read.** Status bar slots: minutes left in chapter and book, and
   time read this sitting and today. Source: KOReader footer, Kindle, Kobo, Licorice stats.
   Evidence: r/xteink "I would like to see how much time I spent reading in a sitting (last
   session) or in a day (today)"; upstream [#1416](https://github.com/crosspoint-reader/crosspoint-reader/issues/1416)
   (3👍). Lector: Pages This Session only. Fit (estimate): a rolling pages-per-minute value
   in RAM, seeded per book from one value in the progress file; no journal, so the removed
   stats stay removed. Size S. Risk low (estimate is noisy for the first minutes).

3. **Look up a word inside a definition.** Tap a word in the definition to follow it.
   Evidence: upstream [#2952](https://github.com/crosspoint-reader/crosspoint-reader/issues/2952)
   (8👍, closed as completed upstream); r/xteink "Dictionary feature requests" (18 comments):
   "I get 'of or pertaining to <base word>'. That's not helpful!!!"; "Search within the
   dictionary" in "What new features would you want" (28 comments). Lector: no word select
   in `DictionaryDefinitionActivity`. Fit (estimate): reuse `DictionaryWordSelectActivity`
   over the definition page. Size S-M. Risk low.

4. **Lock controls.** Keys and touch ignored until a chord or a hold unlocks.
   Source: upstream PRs [#4389](https://github.com/crosspoint-reader/crosspoint-reader/pull/4389),
   [#2789](https://github.com/crosspoint-reader/crosspoint-reader/pull/2789); Licorice lock
   screen. Evidence: [#3459](https://github.com/crosspoint-reader/crosspoint-reader/issues/3459)
   (4👍), [#1933](https://github.com/crosspoint-reader/crosspoint-reader/issues/1933) (2👍,
   PIN); r/xteink "A basic lockscreen... I really hate when a curious person loses my page."
   Lector: none. Fit (estimate): one flag checked in `MappedInputManager::update()`. Size S.
   Risk low (needs an obvious way out, or it looks frozen).

5. **Collapsible hierarchical TOC.** Fold sub-chapters, jump to the parent.
   Evidence: [#1442](https://github.com/crosspoint-reader/crosspoint-reader/issues/1442)
   (7👍, 6 comments). Lector: indents by level, no folding
   (`EpubReaderChapterSelectionActivity.cpp:52`). Size S-M. Risk low.

6. **Stable page numbers for books without a page-list.** Synthetic pages (for example one
   per 1,024 characters, as Adobe and KOReader reference pages do) that do not move with
   font size. Source: vCodex "Stable Page Numbers". Evidence:
   [#1833](https://github.com/crosspoint-reader/crosspoint-reader/issues/1833) (6👍);
   r/xteink "Feature Request: Page Number" (13 comments). Lector: printed pages only for
   EPUB 3 books with a page-list. Fit (estimate): character offsets per paragraph in
   section.bin (version bump). Size M. Risk low-medium.

7. **Knuth-Plass line breaking.** Whole-paragraph justification, fewer loose lines.
   Source: upstream [#4522](https://github.com/crosspoint-reader/crosspoint-reader/pull/4522)
   (open, 9 comments), Papyrix. Evidence: Licorice switchers praise its justified spacing.
   Lector: greedy breaking that distributes every justification pixel (section v57). Fit
   (estimate): DP per paragraph at layout time only, cached; measure C3 chapter build time.
   Size M. Risk medium (layout regressions, section version bump). Gains more with item 17.

8. **Collections.** User shelves and favorites. Source: CrumBLE, inx, upstream
   [#4448](https://github.com/crosspoint-reader/crosspoint-reader/pull/4448). Evidence:
   r/xteink "Library Management is my biggest complaint... being able to create collections
   (or shelves)". Lector: Library with search, Authors, Series and filters; no user lists.
   Fit (estimate): one small JSON of paths beside `LibraryIndex`. Size M. Risk low.

9. **Bookmark sync and two-way annotations.** Bookmarks to BookOrbit, and quotes made on
   another device brought back. Source: upstream 2.1.0rc bookmark sync. Evidence:
   [#2612](https://github.com/crosspoint-reader/crosspoint-reader/issues/2612) (5👍, 11
   comments); r/xteink "sync all of the clippings from all books into a spreadsheet".
   Lector: quotes upload only (`QuoteSync.cpp`, `/plugin/annotations`). Size M. Risk medium.

10. **Pick the dictionary per book or from the lookup screen.** Evidence:
    [#3128](https://github.com/crosspoint-reader/crosspoint-reader/issues/3128) (4👍),
    [#3647](https://github.com/crosspoint-reader/crosspoint-reader/issues/3647) (2👍).
    Lector: one primary plus fallback search across folders. Size S. Risk low. Lower value
    now that fallback exists.

11. **Folder upload in File Transfer.** Evidence: [#1382](https://github.com/crosspoint-reader/crosspoint-reader/issues/1382)
    (5👍). Lector: `FontsPage.html:127` already uses a directory input; the files page does
    not. Size S. Risk low (validate names with `FsHelpers::isSafePathComponent`).

12. **Edge and corner touch actions.** Source: upstream [#4560](https://github.com/crosspoint-reader/crosspoint-reader/pull/4560)
    (21 comments), discussions [#4222](https://github.com/crosspoint-reader/crosspoint-reader/discussions/4222),
    [#4402](https://github.com/crosspoint-reader/crosspoint-reader/discussions/4402).
    Lector: tap zone layouts and edge swipes for menu, Home, light. Size S-M. Risk medium
    (conflicts with existing edge gestures).

13. **Night mode on a schedule.** Source: discussion [#4242](https://github.com/crosspoint-reader/crosspoint-reader/discussions/4242)
    (2 votes). Lector: the frontlight has a schedule; night mode is manual. Size S. Risk low.

14. **WPA2-Enterprise (eduroam).** Discussion [#4617](https://github.com/crosspoint-reader/crosspoint-reader/discussions/4617)
    (4 votes). Lector: no enterprise Wi-Fi code in `src/`. Size M. Risk medium; S3 first.

15. **LocalSend receiver.** Upstream [#4378](https://github.com/crosspoint-reader/crosspoint-reader/pull/4378)
    (29 comments), Papyrix. Lector already has web, Calibre, Nearby and Send Article. Fit
    (estimate): LocalSend v2 wants an HTTPS server; heavy on C3. Size M. Risk medium-high.

16. **FB2 books.** [#592](https://github.com/crosspoint-reader/crosspoint-reader/issues/592)
    (8👍), inkMOD, Papyrix. Lector's UI is English only, so the main FB2 audience is not its
    audience. Size M-L. Risk medium.

## Removed on purpose, demand still visible

Lector cut these deliberately. Listed so the decision is made with the evidence.

17. **Hyphenation** (dd69fc2a76 removed 351,458 B of pattern tries). Demand: upstream
    hyphenation manager [#3706](https://github.com/crosspoint-reader/crosspoint-reader/pull/3706)
    (24 comments), Papyrix, Duet, CrossPet; Licorice added it and switchers cite "with
    hyphenation enabled, the reading experience is excellent". Branch commits 4d6aa4ca01 and
    fe4d212bbd (not on main) load packs from the SD card, which costs no flash. Strongest
    case for a reversal. Size M. Risk medium (section bump, lookups across hyphen breaks,
    upstream [#3443](https://github.com/crosspoint-reader/crosspoint-reader/issues/3443)).

18. **Text anti-aliasing on X4 Pro** (c93ec51483: the grey pass was 467 ms of a 1,215 ms
    turn). Upstream 2.1.0rc claims "immediate AA" on X4 Pro and Classic with no second pass.
    Measure that on the UC8279 before deciding. Size M. Risk medium.

19. **Reading statistics** (removed in 388c58bbce, journal in b61a14ae96). Demand:
    [#1600](https://github.com/crosspoint-reader/crosspoint-reader/issues/1600) (11👍), the
    stats-centred forks, and Licorice's daily and weekly stats. Item 2 covers the most-asked
    part without a journal.

20. **Auto page turn** (f77be1e005). Upstream [#1219](https://github.com/crosspoint-reader/crosspoint-reader/pull/1219),
    CrossInk, CrossPet, inx. Few asks on Reddit (9 posts mention it). Size S if wanted.

## Checked and dropped

- Charge limit at 80% ([#2537](https://github.com/crosspoint-reader/crosspoint-reader/issues/2537),
  6👍): depends on a controllable charger; settle the GPIO21 STAT question first.
- Plugins, games, flashcard and study apps, pets, weather screens, Wikipedia and Reddit
  apps: scope, not reading.
- Vertical writing ([#3475](https://github.com/crosspoint-reader/crosspoint-reader/issues/3475)),
  MOBI, Adobe DRM: large or blocked by licensing.
- Text-to-speech: no audio hardware.
