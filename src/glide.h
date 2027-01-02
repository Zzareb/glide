// Glide - a small, fast e-reader for the Kobo Libra 2.   License: AGPL-3.0-or-later
#pragma once
#include <time.h>
#define VERSION "2.0.2"
#include <mupdf/fitz.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define MINI(a, b) ((a) < (b) ? (a) : (b))
#define MAXI(a, b) ((a) > (b) ? (a) : (b))
#define CLAMPI(v, lo, hi) MAXI(lo, MINI(v, hi))
#define LEN(a) ((int)(sizeof(a) / sizeof((a)[0])))

void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int64_t now_ms(void);   // monotonic
extern volatile int stop_flag;
extern fz_context *ctx;
extern char app_dir[512];

// ---------------------------------------------------------------- platform
enum { PANEL_W = 1264, PANEL_H = 1680, DPI = 300 };

typedef enum {
	EV_NONE, EV_DOWN, EV_MOVE, EV_UP, EV_BTN_BACK, EV_BTN_FWD,
	EV_POWER_DOWN, EV_POWER_UP, EV_COVER_CLOSE, EV_COVER_OPEN,
	EV_CANCEL, // forget the gesture in progress
	EV_GYRO,   // x = 0..3 quarter turns clockwise
	EV_QUIT
} EvType;
typedef struct { EvType type; int x, y; } Event;   // panel (upright portrait) coordinates

typedef enum { RF_FAST, RF_UI, RF_TEXT, RF_CRISP, RF_FULL } Refresh;

bool plat_init(void);
void plat_exit(void);
// Push a PANEL_W x PANEL_H 8-bit image; only what changed is refreshed (RF_FULL flashes everything).
void plat_update(const uint8_t *px, int x, int y, int w, int h, Refresh mode, bool night);
bool plat_wait(Event *ev, int timeout_ms);          // timeout < 0: forever
bool plat_pending(void);                            // is input waiting?
void plat_light(int brightness, int warmth);        // 0..100, 0..10
int  plat_battery(bool *charging);                  // percent, or -1
bool plat_plugged(void);                           // on a cable, or not known
long plat_clock(void);                              // seconds, from the hardware clock
long plat_sleep_begin(void);                        // returns plat_clock()
bool plat_suspend_prepare(void);                    // then wait 2 s, then plat_suspend()
bool plat_suspend(int wake_after_s);                // false if the kernel refused
void plat_screen_on(void);                          // asleep, but about to draw
void plat_sleep_end(void);
void plat_poweroff(void);
const char *plat_books_root(void);

// input decoding, shared by the device backend and the tests
enum { SLOTS = 10 };
typedef struct { struct { int x, y; bool down; } f[SLOTS]; int slot, active; bool was_down, moved, fresh, mt, dropped; } TouchState;
bool input_decode(TouchState *t, int type, int code, int value, Event *out);

// ---------------------------------------------------------------- settings
typedef struct {
	char font[64];
	int font_size, line_height, margin, margin_v, align, hyphens, weight, book_css, para_gap;
	int light_on, brightness, warmth, night, auto_light, bedtime;
	int refresh, full_every, full_chapter;
	int swap_buttons, tap[9], rotation, rtl;
	int sleep_min, poweroff_h, sleep_cover, footer, foot[3];
	int fit, crop, sort;
	int plain;                                         // 1: white with outlines in place of greys
	int deghost;                                       // clear traces by way of black: 0 never, 1 once they have built up and before the sleep screen, 2 at every change of screen
	int goal, goal_min, goal_run;                      // books a year, minutes a day, days in a row; 0 = none
	int cover_open;                                    // opening the cover: 0 = back to the book, 1 = the sleep screen stays
	int sleep_screen;                                  // 0 dashboard, 1 cover
	int day, day_secs, day_pages, streak;              // reading on the last day something was read
} Settings;
extern Settings S;
void settings_load(void);
void settings_save(void);
// How pages look.  A book can have its own; S then holds the book's values and look_base the usual ones, which are what settings_save() writes.
typedef struct { int v[12]; char font[64]; } Look;
extern bool look_own; extern Look look_base;
void look_get(Look *l);
void look_set(const Look *l);

// ---------------------------------------------------------------- saved data
typedef struct { int ch; float frac; char anchor[40]; char text[96]; } Mark;
#define MAX_MARKS 200
typedef struct {
	Mark pos;
	Mark marks[MAX_MARKS];
	int nmarks;
	float sec_per_page;
	uint32_t layout_key;     // page counts below belong to this layout
	int *counts, ncounts;
	bool own, has_look; Look look;   // has_look without own: switched off, but remembered
} BookState;
uint64_t hash64(const char *s);
void state_load(const char *path, BookState *st);
void state_save(const char *path, const BookState *st);
void state_free(BookState *st);

typedef struct {
	char *path, *title, *author;
	long size, mtime, last_read;
	int progress;            // 0..100
	bool indexed, bad, finished;
	uint8_t *thumb;          // lazily loaded; THUMB_W x THUMB_H
	bool thumb_tried;
} LibBook;
enum { THUMB_W = 252, THUMB_H = 354 };
extern LibBook **lib;
extern int nlib;
void lib_scan(void);
void lib_save(void);
void lib_sort(int how);
LibBook *lib_find(const char *path);
bool lib_index_one(LibBook *b);
const uint8_t *lib_thumb(LibBook *b);
void lib_drop_thumbs(void);
bool cover_render(const char *path, uint8_t *px, int w, int h, bool fill);   // false: the book has no cover picture
bool lib_supported(const char *name);
bool file_write_atomic(const char *path, const void *data, size_t n);
char *file_read(const char *path, size_t *n);
void guard_set(const char *path);    // crash guard: remember the book being processed
void guard_clear(void);

// ---------------------------------------------------------------- reading history and to-read list
typedef struct { int day, secs, pages; } DayStat;        // day: local days since 1970
typedef struct { uint64_t id; int secs, pages, start, last; char *title, *author; } BookStat;
typedef struct { int day; uint64_t id; } FinStat;
typedef struct { char *path, *title, *author; } ToRead;   // path "" = a title typed in
typedef struct { int books, secs, pages, month[12]; } Year;
extern DayStat *days; extern int ndays;
extern BookStat *reads; extern int nreads;
extern FinStat *fins; extern int nfins;
extern ToRead *todo; extern int ntodo;
int day_of(time_t t);
void day_split(int day, int *y, int *m, int *d);          // m = 0..11
int day_make(int y, int m, int d);
DayStat *day_find(int day);
BookStat *read_find(const char *path);
void reads_sort(void);
void hist_load(void);
void hist_save(void);                                     // writes only what changed
void hist_add(const LibBook *b, int day, int secs, int pages);
void hist_finish(const LibBook *b, int day, bool on);
int hist_finished(const char *path);                      // day, or 0
int hist_longest(void);
Year hist_year(int y);
int hist_first_year(void);
// Battery level over time.  `how` says what the Kobo did since the point before: r in use, s asleep, c charging, x not in Glide.
typedef struct { long t; int pct; char how; } BatPoint;
extern BatPoint *bat; extern int nbat;
void bat_add(time_t t, int pct, char how);
void bat_save(void);
LibBook *todo_book(int i);
int todo_find(const LibBook *b);
bool todo_add(const char *path, const char *title, const char *author);
void todo_remove(int i);
void todo_up(int i);

// ---------------------------------------------------------------- book
typedef struct { int ch, pg, sub; } View;
typedef struct { char *title; char *uri; int level; fz_location loc; } TocItem;
typedef struct {
	fz_document *doc;
	char *path;
	bool reflow;
	int w, h;                // view size in pixels
	int nch, *pages;         // -1 = not counted yet
	uint32_t key;
	TocItem *toc; int ntoc; bool toc_loaded;
	fz_rect crop; fz_location crop_loc;
} Book;

Book *book_open(const char *path, char *err, int errlen);
void book_close(Book *b);
void book_layout(Book *b, int w, int h);
int  book_pages(Book *b, int ch);               // counts on demand
bool book_count_step(Book *b);                  // one chapter; true while more remain
int  book_total(Book *b);                       // -1 until known
int  book_index(Book *b, View v);               // pages before v, or -1
View book_from_index(Book *b, int idx);
float book_progress(Book *b, View v);           // 0..1, estimated until counted
View book_from_progress(Book *b, float f);
int  book_subs(Book *b, View v);
bool book_next(Book *b, View *v);
bool book_prev(Book *b, View *v);
bool book_render(Book *b, View v, uint8_t *px, const char *highlight);
Mark book_mark(Book *b, View v);
View book_find_mark(Book *b, const Mark *m);
void book_load_toc(Book *b);
View book_toc_view(Book *b, TocItem *t);
const char *book_section(Book *b, View v);
bool book_link_at(Book *b, View v, int x, int y, View *dest);
typedef struct { View v; int y0, y1; } Strip;    // part of a page, full width, in pixels
// The note a short reference such as a raised 3 or [3] points to: number of strips, 0 = no such link here.  *more: it did not fit in maxh.
int  book_note_at(Book *b, View v, int x, int y, int maxh, Strip s[2], View *dest, bool *more);
typedef struct { View v; char text[140]; } Hit;
int  book_search_page(Book *b, View v, const char *needle, Hit *hits, int max);

int fonts_scan(void);
int fonts_count(void);
const char *fonts_name(int i);
fz_font *fonts_open(int i);          // the regular style, or NULL
void fonts_install(void);

// ---------------------------------------------------------------- drawing
typedef struct { int w, h; uint8_t *px; } Canvas;
extern Canvas C;                                // logical (rotated) screen
typedef enum { IC_BACK, IC_SEARCH, IC_MARK, IC_MARKED, IC_LIST, IC_TEXT, IC_SUN, IC_GEAR,
	IC_LEFT, IC_RIGHT, IC_CLOSE, IC_MOON, IC_POWER, IC_MINUS, IC_PLUS, IC_RETURN, IC_BOLT, IC_CHECK, IC_STATS, IC_UP,
	IC_DROP, IC_CLOCK, IC_TURN, IC_ZAP, IC_FOOT, IC_BTN, IC_COVER, IC_DASH, IC_EXIT, IC_GRID, IC_PAGE, IC_BAT, IC_BOOK, IC_CAL, IC_GOAL, IC_TRASH } Icon;
void draw_init(void);
void draw_target(uint8_t *px, int w, int h);
void draw_fill(int x, int y, int w, int h, int g);
void draw_round(int x, int y, int w, int h, int r, int fill, int stroke);   // -1 = none
enum { AL_L, AL_C, AL_R };
int  draw_text(int x, int y, int w, const char *s, int size, bool bold, int align, int g); // y = baseline; ellipsised
int  draw_text_wrap(int x, int y, int w, int maxlines, const char *s, int size, bool bold, int align, int g, int lh);
void draw_with(fz_font *f);          // text is drawn and measured in this font until draw_with(NULL)
int  text_width(const char *s, int size, bool bold);
void draw_icon(Icon ic, int cx, int cy, int size, int g);
void draw_image(const uint8_t *src, int sw, int sh, int x, int y);
void draw_scaled(const uint8_t *src, int stride, int sw, int sh, int x, int y, int w, int h);
void draw_corners(int x, int y, int w, int h, int r, int g);                 // rounds the corners of a picture on a page of grey g
void draw_ring(int cx, int cy, int r, int lw, float f, int g, int track);    // f of the circle, clockwise from the top; track -1 = outlined
void draw_level(int x, int y, int w, int h, int r, int from, int g);         // fills a rounded box below `from`; -1 swaps black and white there
