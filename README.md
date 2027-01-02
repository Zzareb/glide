# Glide

A small, fast reader for the **Kobo Libra 2**. It runs alongside Kobo's own software, which stays untouched: you start Glide from a menu, and leaving Glide brings Kobo's software back.

![The library, reading stats with goals, the control centre and the sleep screen](screenshots/glide.png)

**[Download the latest version](https://github.com/Zzareb/glide/releases/latest)**: `KoboRoot.tgz`

- **Quick:** the next page is prepared while you read. Three refresh modes, from fast to crisp.
- **Your text:** five fonts or your own, with size, weight, spacing, margins and hyphenation, for all books or just one.
- **Footnotes** open over the page, and dragging the slider shows a small picture of where you would land.
- **Light:** brightness and warmth, by hand or following the clock, and a night mode.
- **Your controls:** nine tap areas, swipes, page buttons, portrait or landscape.
- **Your reading:** goals for minutes a day, books a year and days in a row, a calendar, a to-read list, and a sleep screen that shows your day.
- **Private:** everything stays on the Kobo. Wi-Fi and Bluetooth are off while Glide runs.
- **Many formats:** EPUB, KEPUB, PDF, MOBI, FB2, comics, text and more.

![A page, the reading controls, text settings and the page preview](screenshots/reading.png)

![Goals, the settings, the calendar and night mode](screenshots/more.png)

The pictures come from the simulator, with example books and an invented reading history.

## Before you start

- It is for the **Kobo Libra 2 only**. On any other model it refuses to start.
- It needs **Kobo software version 4** (More > Settings > Device information). NickelMenu, which adds the menu entry, does not support version 5.
- It is a young project, provided without warranty. Keep a copy of your books on a computer.

## Install

1. Download `KoboRoot.tgz`. Do not unpack it. If your browser unpacked or renamed it, download it again with another browser: the name must be exactly `KoboRoot.tgz`.
2. Connect the Kobo to a computer, tap **Connect** on its screen, and open the `KOBOeReader` drive.
3. Copy the file into the drive's `.kobo` folder, and nothing else. The folder is hidden:
   - Mac: press Cmd+Shift+. in Finder.
   - Windows: View > Show > Hidden items.
   - Linux: Ctrl+H in most file managers.
4. Eject the drive and unplug. The Kobo shows its update screen and restarts.
5. Tap the **NickelMenu** tab (bottom right on the home screen), then **Glide**. The first start takes longer, while it reads your books.

The file also contains NickelMenu 0.6.0 by Patrick Gaskin, unmodified.

## Update

Leave Glide (the sun button > Exit to Kobo), then install the new `KoboRoot.tgz` in the same way. Settings, reading positions and bookmarks are kept. To go back to an older version, install that one's file.

If a Kobo software update makes the NickelMenu tab disappear, install `KoboRoot.tgz` again, provided the version still starts with 4.

## Remove

1. The sun button > Exit to Kobo, and connect the Kobo to a computer.
2. Delete the folder `.adds/glide` and the file `.adds/nm/glide` on the drive. Reading positions and bookmarks made in Glide go with them; your books stay.
3. To remove NickelMenu too, create an empty file named `uninstall` in `.adds/nm`, eject, and restart the Kobo.

## Use

### Reading

- **Turn pages:** the buttons, a tap on the right or left side, or a swipe.
- **Reading controls:** tap the middle or the top of the page. Contents, text, light and settings are at the bottom; X at the top left goes back to the library.
- **Jump in the book:** drag the slider in the reading controls. The arrows beside it go to the next or previous chapter. Rest your finger to see a small picture of the page.
- **Footnotes:** tap the number or star. The note opens over the page; tap outside it to close it.
- **Bookmark:** tap the top right corner.
- **Text:** tap Text in the reading controls. "All Books" and "This Book" choose what the settings apply to. All Fonts shows every font with words from your page; More has paragraphs, hyphenation and the book's own styles.
- **Your own fonts:** put .ttf or .otf files in a folder named `fonts` on the drive.

### Library, To Read, Reading

The bar at the bottom switches between the library, your to-read list, your reading stats and the settings.

- **Books:** anything on the drive, in any folder: EPUB, KEPUB, PDF, MOBI, FB2, CBZ, CBR, CB7, CBT, TXT, Markdown, HTML, DOCX. The book you read last is at the top. Swipe or press a page button for more books.
- **Book details, delete:** hold a cover.
- **To-read list:** hold a cover and tap "+ To Read", or tap + on the To Read page to type a title you don't have yet.
- **Goals:** the three rings on the Reading page are minutes read today, books finished this year and days in a row. Tap them to set the goals, or to have none.
- **Stats:** tap This Week for the year, hours by month and a calendar where each day fills its own ring. Tap Finished for time and pace of every book. A book counts as finished when you turn to its last page, or with Mark as Finished (hold its cover).
- **Battery graph:** tap the battery.

### Control centre

The sun button, or Light while reading. Brightness, warmth, night mode, automatic light, rotation, page turns, and the buttons to sleep, power off and go back to Kobo's own software.

- **Brightness and warmth:** slide up and down. All the way down switches the light off. While reading you can also slide a finger along the left edge of the page.
- **Auto Light** follows the clock: it gets warmer (and, with Both, dimmer) in the three hours before bedtime, which you choose under Settings > Display. The Libra 2 has no light sensor.

### Settings

- **White Background:** under Display. If the light greys look grainy on your screen, this draws thin outlines on white instead.
- **Traces of earlier screens (ghosts):** a new screen in the menus starts from an empty white one, and a switch or slider is cleaned on its own after use. Once traces have built up, the screen turns black for a moment first; Page Turns > Clear Ghosts in Menus can do that every time. Full Refresh clears book pages.
- **Footer:** choose what is shown left, middle and right: page number, pages or time left in the chapter or book, percent, chapter, clock, battery.
- **Tap Areas:** nine areas; tap one to change what it does.
- **Sleep:** the power button or the cover. The sleep screen shows the date, your book, your goals and the battery; Sleep Screen changes it to the book cover.
- **Opening the Cover Shows:** "Book" goes straight to your page. "Sleep Screen" stays when you open the cover: tap or press a page button to read. After 15 seconds the Kobo sleeps again, and then the power button wakes it.

### Good to know

Exit to Kobo before copying books: the computer cannot see the drive while Glide is running. Glide offers this when you plug in a cable; if Kobo's software then does not ask to connect, unplug the cable and plug it in again.

Copy-protected books, including those bought in the Kobo store, open only in Kobo's own software. Reading positions are not shared between the two. AZW3 files are listed, but have not been tested.

## If something goes wrong

- **Glide hangs:** hold the power button until the Kobo turns off, then turn it on. It always starts with Kobo's own software. If Glide keeps failing, it returns there by itself.
- **No NickelMenu tab:** check that the Kobo software version starts with 4, and that the file was named exactly `KoboRoot.tgz`.
- **Glide does not start:** the reason is in the log.
- **The battery drains while asleep:** the log says how often the Kobo really went to sleep ("suspended ... times").
- **"Powered off to save the battery":** the Kobo could not stay asleep for 30 minutes, so Glide turned it off. Press the power button to start it. If it happens again, please report it with the log.
- **Reporting a problem:** open an [issue](https://github.com/Zzareb/glide/issues) and describe what you did. The log is `.adds/glide/data/log.txt` on the drive. It contains the file names of your books, so look through it before posting it.

## Build

On Linux, with git, make, cmake, gcc, g++ and python3 (with venv):

    tools/build-deps.sh deps arm          # fetches and builds the libraries, once
    ./build.sh kobo && ./package.sh       # makes out/KoboRoot.tgz

Simulator and tests (also needs qemu-user-static, busybox-static and root):

    tools/build-deps.sh deps both
    SAN="-fsanitize=address,undefined" ./build.sh sim && mv out/glide-sim out/glide-asan
    ./build.sh fake && tests/run-all.sh /tmp/glide-test

GitHub builds and tests every change to `main` and every pull request. To publish a version: set `VERSION` in `src/glide.h`, describe it in `RELEASE.md`, and push a tag such as `v2.0`, or create a release with that tag on GitHub. The file is added when the build has passed.

The tests use a simulator and an imitation of the Libra 2's hardware. They cannot judge how the real screen looks or how long the battery lasts.

## Licence

GNU AGPL 3.0 or later, see `LICENSE`. Glide includes MuPDF (AGPL), FBInk (GPL 3 or later) and libarchive (BSD). Its start script is adapted from KOReader (AGPL). Fonts are under the SIL Open Font License; the interface font is Inter, renamed. All notices are in `licenses/`.
