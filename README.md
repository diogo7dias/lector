<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/logo/lector-dark.svg">
  <img src="docs/images/logo/lector.svg" alt="lector crow logo" width="96">
</picture>

# lector

E-reader firmware for the Xteink X3, X4 and X4 Pro, and the X4 Classic (untested on a real device, community feedback welcome).

**Install:** [browser flasher](https://diogo7dias.github.io/lector-web/#flash), or download `firmware.bin` (X3 and X4), `firmware-x4pro.bin` (X4 Pro) or `firmware-x4c.bin` (X4 Classic; the browser flasher does not list it yet) from [Releases](https://github.com/diogo7dias/lector/releases), copy it to the SD card, and use Settings → SD Card Firmware Update.

### Reading

- Per-book reader settings: fonts, size, spacing, margins, indent, all saved per book.
- Reading Themes: save a set of reader looks and apply them per book.
- Steal Look: copy another book's settings.
- Reading position is held by paragraph, so a font change puts you back on the same paragraph.
- Paragraph numbers: off or per chapter, in three sizes.
- Go to Paragraph: jump straight to a number.
- Granular paragraph spacing and first-line indent.
- Paperback Look: heavier ink for reader text.
- Bionic Reading and guide dots.
- ChareInk as the built-in reading font, Cozette for the UI.

### Quotes

- Grab Quote: pick a word range with the buttons and save it to a sidecar file.
- Quotes may run across page boundaries.
- Saved quotes keep a thin underline in the book.
- View Quotes screen, one page per quote.

### Home and library

- Home shows your in-progress books with a progress badge, full wrapped titles, and author.
- Finished books are filed away automatically.
- Search the current folder from the file browser.
- File browser rows carry a reading badge: the saved percentage, or Read once the book is finished.
- File browser order: alphabetical, random, recently added or last read.
- Open Book on Boot: the last book, or a random one.
- Book Info screen with the book description.
- In-book Delete Book, and remove from Recents from inside the book.
- Clean Up Storage: sweeps orphaned cache only.

### Sleep screens and wallpapers

- Browse, favourite, pause and triage sleep wallpapers on the device.
- Hold the current wallpaper instead of rotating it.
- `.pxc` wallpapers accepted.
- [Wallpaper Converter](https://diogo7dias.github.io/lector-web/): turn any image into an X3/X4 wallpaper in your browser, or pick one from the gallery there.

### Elsewhere

- Tabbed in-book reader menu, sectioned, with Menu Hold to open it.
- Status bar customised per item, and per book on or off.
- Firmware version on the home header.

### Removed on purpose

- Tilt page turn (the gyro) is gone entirely.
- The Recent Books screen is gone; the home list replaces it.
- The menus are English only for now; the other 30 UI languages are gone. Books in any language still render.

---

lector is a personal fork of [CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader), and is kept in sync with the upstream repository: upstream fixes and features are pulled in regularly.
