For the **Kobo Libra 2** with Kobo software version 4.

**Install or update:** copy `KoboRoot.tgz` into the hidden `.kobo` folder of the Kobo's drive, eject, and let it restart. Settings, reading positions and bookmarks are kept. Full instructions, including how to remove it, are in the [README](https://github.com/Zzareb/glide#install).

## New in 2.0.2

- Opening and closing a book and waking up are about 0.3 seconds faster: they no longer turn the screen black each time.
- Settings > Page Turns > Black Blink (it was Clear Ghosts in Menus) now covers everything outside the pages of a book. When Needed: once traces have built up, and before the sleep screen. Every Screen: always. Never: no black at all.

## New in 2.0.1

- White with thin outlines is now the standard look. On a real Libra 2 the light greys made every change of screen slow and restless; white changes directly, like turning a page. The greys are still there: Settings > Display > White Background. Choose again after this update if you want them.
- With greys, the old screen is first wiped to white. In both looks the screen is wiped through black once traces have built up: Settings > Page Turns > Clear Ghosts in Menus: When Needed, Every Screen or Never.
- Going to sleep, waking up, and opening and closing a book work the same way, so the cover and the page no longer shine through each other.
- Fixed: the moon icon had a stray line at its tip.

## New in 2.0

- A new look for every screen: large titles, white boxes on light grey, and a bar at the bottom for Library, To Read, Reading and Settings.
- Goals: minutes a day, books a year and days in a row, shown as rings on the Reading page and the sleep screen. Tap the rings to change them. They start at 30 minutes, 12 books and 7 days; a yearly goal you had already set is kept.
- Control centre: light, warmth, night mode, rotation, page turns, sleep, power off and Exit to Kobo in one place. Tap the sun button, or Light while reading.
- Text settings with the fonts side by side. They can now also be changed with no book open.
- The library shows the book you are reading at the top, with the time left. Book details show length, time and bookmarks.
- This week's reading day by day, and a calendar where each day fills its own ring.
- Less ghosting in menus: changing screens uses the cleaner e-ink refresh, and worn parts of the screen are cleared with a short blink.
- The time left in a book is now the same in the library, the control centre and on the sleep screen.
- Settings > Display > White Background replaces the greys with thin outlines, in case they look grainy on your screen.

## New in 1.6

- New settings page: brightness, warmth and the most used settings as tiles, with switches. Everything else is under All settings, in groups.
- Footnotes open over the page: tap a raised number, a star or a number in brackets. Other links still jump.
- Page preview: drag the progress slider and let your finger rest to see the page it points to.
- A book can have its own font, size and other text settings: Text > These settings for > This book.
- Font list with a preview: tap the font's name under Text. Each font is shown with words from your page, in your text size.
- Fixed: the letters à, Š and the Russian Р were missing from EPUB titles and authors in the library.
- Fixed: bold italic text in Atkinson Hyperlegible now uses its real bold italic.

## New in 1.5

- Settings > Opening the cover shows: "Book" goes straight back to your page, as before. "Sleep screen" keeps the sleep screen, so you can read the dashboard; tap the screen or press a page button to go to your book. After 15 seconds it sleeps again, and then the power button wakes it.

## New in 1.4

- The clock in the footer and the library changes every minute, redrawing only the digits that changed.
- Safer battery use in unusual cases: if the Kobo cannot stay asleep for 30 minutes, for example because something keeps waking it, Glide powers it off (never while it is on the cable). A button held down or something resting on the screen, as in a bag, no longer keeps it awake.

## New in 1.3

- Reading stats (the bars icon in the library): books, hours and pages a year, a yearly goal, hours by month, a calendar of reading days, and time and pace for each book.
- To-read list: a tab in the library. Hold a book to add it, or type a title you don't have yet. At the end of a book Glide offers the next one.
- Battery graph: tap the battery in the library. It shows the level over 1, 7 or 30 days, and the use while reading and while asleep.
- The dashboard can show the yearly goal and the next book.

The history starts with version 1.3. Everything stays in `.adds/glide/data` on your Kobo.

## New in 1.2

- Dashboard sleep screen: date, battery, current book with chapter and progress, and minutes and pages read today with days in a row. The plain cover is still available under Settings > Sleep screen.
- The settings screen fits better in landscape.

## Since 1.0

- Fast page turns no longer blend several pages.
- Sleep with a closed cover is more reliable, and the log shows whether the Kobo really slept.
- Deleting a book cannot be confirmed by an accidental double tap.
- Taps while the screen is changing, a thumb resting on the glass and rotating during a search are handled properly.
- After repeated hangs or a failed power-off, Kobo's own software comes back.

Tested in a simulator and on imitated hardware. Version 1.4 has run on a real Libra 2: after the first night asleep, the battery meter showed 0% used. Versions 2.0 and 2.0.1 were tried on one too, which is how the white look was chosen; 2.0.2 has not been yet.
