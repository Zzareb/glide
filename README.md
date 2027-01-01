# Glide

A small, fast reader for the **Kobo Libra 2**. It runs alongside Kobo's own software, which stays untouched: you start Glide from a menu, and leaving Glide brings Kobo's software back.

## Install

1. Connect the Kobo to a computer and open its `KOBOeReader` drive.
2. Copy `KoboRoot.tgz` into the drive's `.kobo` folder. It is hidden: on a Mac press Cmd+Shift+. in Finder; on Windows choose View > Show > Hidden items. Copy only this one file.
3. Eject the drive and unplug. The Kobo shows its update screen and restarts.
4. Tap the **NickelMenu** tab (bottom right on the home screen), then **Glide**.

The file also contains NickelMenu 0.6.0 by Patrick Gaskin, unmodified, which adds that tab. It needs Kobo software version 4 (More > Settings > Device information). Version 5 is not supported by NickelMenu.

To update Glide, do the same with the new file. Settings and reading positions are kept.

## Use

- **Turn pages:** the buttons, a tap on the right or left side, or a swipe.
- **Menu:** tap the middle or the top of the page. Contents, text, light and settings are there.
- **Bookmark:** tap the top right corner.
- **Brightness:** slide a finger up or down along the left edge.
- **Book details, delete:** hold a cover in the library.
- **Sleep:** the power button or the cover.
- **Tap areas:** Settings > Tap areas. Nine areas; tap one to change what it does.
- **Footer:** Settings > Page footer. Choose what is shown left, middle and right: page number, pages or time left in the chapter or book, percent, chapter, clock, battery.
- **Light:** brightness and warmth by hand, or Auto light, which follows the clock: it gets warmer (and, with Both, dimmer) in the three hours before the bedtime you choose. The Libra 2 has no light sensor.
- **Back to Kobo:** Settings > Exit to Kobo.
- **Books:** anything on the drive, in any folder: EPUB, KEPUB, PDF, MOBI, FB2, CBZ, CBR, CB7, CBT, TXT, Markdown, HTML, DOCX.
- **Your own fonts:** put .ttf or .otf files in a folder named `fonts` on the drive.

Exit to Kobo before copying books: the computer cannot see the drive while Glide is running. Glide offers this when you plug in a cable; if Kobo's software then does not ask to connect, unplug the cable and plug it in again. Wi-Fi and Bluetooth are off while Glide runs.

Copy-protected books, including those bought in the Kobo store, open only in Kobo's own software. Reading positions are not shared between the two. AZW3 files are listed, but have not been tested.

## If something goes wrong

- Glide hangs: hold the power button until the Kobo turns off, then turn it on. It always starts with Kobo's own software.
- The log is `.adds/glide/data/log.txt` on the drive. It contains file names of your books.

## Remove

Exit to Kobo, connect to a computer, and delete `.adds/glide` and `.adds/nm/glide`. To remove NickelMenu too, create an empty file named `uninstall` in `.adds/nm` and restart.

## Build

    tools/build-deps.sh deps arm && ./build.sh kobo && ./package.sh

`./build.sh sim` builds a desktop simulator driven by a script (see `src/plat_sim.c`); tests are in `tests/`.

## Licence

GNU AGPL 3.0 or later, see `LICENSE`. Glide includes MuPDF (AGPL), FBInk (GPL 3 or later) and libarchive (BSD). Its start script is adapted from KOReader (AGPL). Fonts are under the SIL Open Font License; the interface font is Inter, renamed. All notices are in `licenses/`.
