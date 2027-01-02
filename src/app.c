// The application: screens, gestures, page cache and the main loop.
// One thread. Anything slow (preparing the next page, counting pages, indexing covers) is cut into
// small steps that run only while nothing is being touched.
#include "glide.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

typedef enum { SC_LIB, SC_READ, SC_MENU, SC_SHEET, SC_LIGHT, SC_TOC, SC_MARKS, SC_KEYS, SC_RESULTS, SC_SETTINGS, SC_INFO, SC_TAPS, SC_STATS, SC_READS, SC_BAT, SC_SUB, SC_PICK, SC_NOTE, SC_FONTS, SC_TODO, SC_YEAR, SC_GOALS } Screen;
static Screen scr = SC_LIB, light_from, keys_from, goals_from, info_from;
static bool keys_wish;           // the keyboard is asking for a title for the to-read list

static uint8_t *canvas, *panel, *shown;
static int rot;                  // quarter turns
static bool dirty = true, running = true, soft_shown;
static Refresh want_mode = RF_FULL;
static int64_t last_input, soft_at, save_at, page_since;
static int exit_code, turns_since_full, gyro = 0;

static Book *bk; static BookState st; static View cur; static LibBook *cur_lib;
static int own_ix;               // 1: this book has its own look
static Mark anchor;              // where the reader really is; survives changes of layout
static int page_gen;             // bumped when rendered pages become stale
static bool counted, guard_on, sleep_ready, moved;   // moved: `anchor` is older than `cur`
static View hist[16]; static int nhist;
static char query[64], keybuf[64], lib_filter[64];
static int list_page;

static void bat_note(time_t t, char how);
static void redraw(Refresh r) { dirty = true; if (r > want_mode) want_mode = r; }
static float scrub = -1;   // 0..1 while the progress slider is dragged
static bool same(View a, View b) { return a.ch == b.ch && a.pg == b.pg && a.sub == b.sub; }

// ---------------------------------------------------------------- putting the canvas on the panel
static void rotate_out(void)
{
	const uint8_t *s = canvas; const int W = C.w, H = C.h, PW = PANEL_W, PH = PANEL_H;
	if (rot == 0) memcpy(panel, s, (size_t)PW * PH);
	else if (rot == 2) for (size_t i = 0, n = (size_t)PW * PH; i < n; i++) panel[n - 1 - i] = s[i];
	else for (int by = 0; by < H; by += 16) for (int bx = 0; bx < W; bx += 16)      // blocks keep the cache happy
		for (int y = by; y < MINI(by + 16, H); y++) for (int x = bx; x < MINI(bx + 16, W); x++)
			panel[rot == 1 ? (size_t)x * PW + PW - 1 - y : (size_t)(PH - 1 - x) * PW + y] = s[(size_t)y * W + x];
}
static void to_logical(int px, int py, int *x, int *y)
{
	switch (rot) {
	case 0: *x = px; *y = py; break;
	case 1: *x = py; *y = PANEL_W - 1 - px; break;
	case 2: *x = PANEL_W - 1 - px; *y = PANEL_H - 1 - py; break;
	default: *x = PANEL_H - 1 - py; *y = px; break;
	}
}
// The e-ink panel needs a moment to finish a large refresh.  Starting the next one before that blends the two pages, so draw() waits
// until panel_free and then shows only the newest page.  Times are on the long side; the driver's own "finished" signal is unreliable on this model.
static int64_t panel_free;
static int soft_box[4];           // area currently shown in the fast, black-and-white mode
static void push_rect(int x0, int y0, int x1, int y1, Refresh m)   // x1, y1 exclusive
{
	x0 &= ~7; y0 &= ~7; x1 = MINI((x1 + 7) & ~7, PANEL_W); y1 = MINI((y1 + 7) & ~7, PANEL_H);
	plat_update(panel, x0, y0, x1 - x0, y1 - y0, m, S.night);
	static const int ms[] = { 300, 500, 500, 500, 550 };   // by Refresh; a blink took 0.4 s on a real Libra 2
	if ((x1 - x0) * (y1 - y0) > PANEL_W * PANEL_H / 8) panel_free = now_ms() + ms[m];
	if (m == RF_FAST) {
		if (!soft_shown) { soft_box[0] = x0; soft_box[1] = y0; soft_box[2] = x1; soft_box[3] = y1; }
		soft_box[0] = MINI(soft_box[0], x0); soft_box[1] = MINI(soft_box[1], y0); soft_box[2] = MAXI(soft_box[2], x1); soft_box[3] = MAXI(soft_box[3], y1);
		soft_shown = true;
	}
}
static bool row_span(int y, int *a, int *b)
{
	const uint8_t *p = panel + (size_t)y * PANEL_W, *q = shown + (size_t)y * PANEL_W;
	if (!memcmp(p, q, PANEL_W)) return false;
	int i = 0, j = PANEL_W - 1;
	while (p[i] == q[i]) i++;
	while (p[j] == q[j]) j--;
	*a = i; *b = j + 1;
	return true;
}
// Ghosts.  The panel's full refresh (RF_FULL) moves every pixel from its old value to its new one by way of the negative: on a screen with boxes and
// covers that shows the old screen, the new one in negative, and then the new one.  So another screen is drawn in two steps without a negative:
// slate() empties the panel to white in the quick black-and-white mode, then the screen appears on it in the mode made for white paper.
// Each change leaves a faint trace.  `worn` adds up, for each patch of 16 x 16 pixels, how much has changed (1 = black to white once).  When much of
// the panel is worn, slate() goes through black as well, which drives every pixel the same way and removes the traces.  Patches worn by a slider or
// switch are blinked clean on their own.  Turning the pages of a book follows the reader's own settings.
enum { PATCH = 16, PW = PANEL_W / PATCH, PH = PANEL_H / PATCH };
static float worn[PH][PW]; static bool spot[PH][PW], spots, moving; static int64_t worn_at;   // spot: due, and changed while its screen stayed; moving: to another screen
static float worn_max(void) { return S.deghost == 2 ? 1 : S.plain ? 3 : 2; }   // white menus leave less behind
static bool erase;   // empty what is going to change first
static bool fresh;   // the panel is empty, see slate()
static void wear(Refresh m)   // before `shown` is brought up to date
{
	static const float leaves[] = { 1, 1, 0.5f, 0.5f, 0 };   // by Refresh; estimates
	bool any = false;
	for (int j = 0; j < PH; j++) {
		const size_t at = (size_t)j * PATCH * PANEL_W;
		if (!memcmp(panel + at, shown + at, PATCH * PANEL_W)) continue;
		for (int i = 0; i < PW; i++) {
			int sum = 0;
			for (int y = 0; y < PATCH; y++) { const uint8_t *p = panel + at + y * PANEL_W + i * PATCH, *q = shown + at + y * PANEL_W + i * PATCH; for (int x = 0; x < PATCH; x++) sum += abs(p[x] - q[x]); }
			if (sum) { worn[j][i] += leaves[m] * sum / (255.f * PATCH * PATCH); any = true; if (!moving && worn[j][i] >= worn_max()) spot[j][i] = spots = true; }
		}
	}
	if (any) worn_at = now_ms();
}
static bool worn_out(void)   // enough of the panel to be worth a full blink
{
	int n = 0;
	for (int j = 0; j < PH; j++) for (int i = 0; i < PW; i++) n += worn[j][i] >= worn_max();
	return S.deghost && n > PW * PH / (S.plain ? 8 : 16);
}
static void clean_spots(void)
{
	int y0 = -1, y1 = 0, x0 = PW, x1 = 0;
	for (int j = 0; j <= PH; j++) {
		int a = PW, b = 0;
		if (j < PH) for (int i = 0; i < PW; i++) if (spot[j][i]) { a = MINI(a, i); b = i + 1; }
		if (b) { if (y0 < 0) y0 = j; y1 = j + 1; x0 = MINI(x0, a); x1 = MAXI(x1, b); }
		else if (y0 >= 0 && (j == PH || j - y1 >= 3)) {
			if ((x1 - x0) * (y1 - y0) <= PW * PH / 4) {   // a larger blink would startle; it comes with the next change of screen
				push_rect(x0 * PATCH, y0 * PATCH, x1 * PATCH, y1 * PATCH, RF_FULL);
				for (int y = y0; y < y1; y++) memset(&worn[y][x0], 0, (x1 - x0) * sizeof worn[0][0]);
			}
			y0 = -1; x0 = PW; x1 = 0;
		}
	}
	memset(spot, 0, sizeof spot); spots = false;
}
static void wait_panel(void) { int64_t early = panel_free - now_ms(); if (early > 0) usleep((useconds_t)MINI(early, 700) * 1000); }
static void slate(bool deep)   // an empty panel; the next present() draws on it
{
	wait_panel();
	if (deep) { memset(panel, 0, PANEL_W * PANEL_H); push_rect(0, 0, PANEL_W, PANEL_H, RF_FAST); wait_panel(); }
	memset(panel, 255, PANEL_W * PANEL_H);
	if (deep) { memset(worn, 0, sizeof worn); turns_since_full = 0; } else wear(RF_FAST);
	push_rect(0, 0, PANEL_W, PANEL_H, RF_FAST);
	memcpy(shown, panel, PANEL_W * PANEL_H);
	memset(spot, 0, sizeof spot); spots = soft_shown = false; fresh = true;
}
static void present(Refresh m)
{
	wait_panel();   // draw() has already waited, unless it emptied the panel; also for the sleep and exit pictures
	rotate_out();
	if (m == RF_FULL) memset(worn, 0, sizeof worn);
	if (m == RF_FULL || moving) { memset(spot, 0, sizeof spot); spots = false; }
	if (m != RF_FULL) wear(m);
	if (soft_shown && m != RF_FAST) {   // whatever was drawn fast must now be drawn properly
		for (int y = soft_box[1]; y < soft_box[3]; y++) for (int x = soft_box[0]; x < soft_box[2]; x++) shown[(size_t)y * PANEL_W + x] = ~panel[(size_t)y * PANEL_W + x];
		soft_shown = false;
	}
	if (m == RF_FULL) {
		push_rect(0, 0, PANEL_W, PANEL_H, m);
	} else {
		// Refresh only what changed; separate areas are refreshed separately for menus.
		int y0 = -1, y1 = 0, x0 = PANEL_W, x1 = 0, a, b, gap = m == RF_UI || erase ? 48 : PANEL_H, n = 0;
		static int box[PANEL_H / 48 + 2][4];
		for (int y = 0; y <= PANEL_H; y++) {
			bool any = y < PANEL_H && row_span(y, &a, &b);
			if (y0 >= 0 && (y == PANEL_H || (any && y - y1 > gap))) { memcpy(box[n++], (int[4]){ x0, y0, x1, y1 }, sizeof box[0]); y0 = -1; x0 = PANEL_W; x1 = 0; }
			if (any) { if (y0 < 0) y0 = y; y1 = y + 1; x0 = MINI(x0, a); x1 = MAXI(x1, b); }
		}
		if (erase && n) {
			static uint8_t *white;
			if (!white && (white = malloc(PANEL_W * PANEL_H))) memset(white, 255, PANEL_W * PANEL_H);
			for (int i = 0; white && i < n; i++) { int *q = box[i], x = q[0] & ~7, y = q[1] & ~7; plat_update(white, x, y, MINI((q[2] + 7) & ~7, PANEL_W) - x, MINI((q[3] + 7) & ~7, PANEL_H) - y, RF_FAST, S.night); }
			usleep(300000);
		}
		for (int i = 0; i < n; i++) push_rect(box[i][0], box[i][1], box[i][2], box[i][3], m);
	}
	memcpy(shown, panel, PANEL_W * PANEL_H);
	if (m == RF_FULL) turns_since_full = 0;
	fresh = false; soft_at = now_ms();
}

// ---------------------------------------------------------------- touch targets
typedef struct { int x, y, w, h; void (*fn)(int); int arg, slider; } Zone;   // slider: 1 from left to right, 2 from the bottom up
static Zone zones[160]; static int nz;
static int drag = -1;
static void zone(int x, int y, int w, int h, void (*fn)(int), int arg) { if (nz < LEN(zones)) zones[nz++] = (Zone){ x, y, w, h, fn, arg, 0 }; }
static time_t drawn_min;   // the minute on screen
static Screen drawn_scr; static bool drawn_dlg; static int drawn_rot;
static bool zones_stale(void);
static bool renumbered;   // the entries of the list on screen are no longer the ones drawn
static void sort_lib(void) { lib_sort(S.sort); renumbered = true; }
static int zone_at(int x, int y)
{
	if (zones_stale()) return -1;
	for (int i = nz - 1; i >= 0; i--) if (x >= zones[i].x && x < zones[i].x + zones[i].w && y >= zones[i].y && y < zones[i].y + zones[i].h) return i;
	return -1;
}
static void nothing(int a) { }
// The look: white boxes on light grey, black for what matters most.  Every grey is one of the 16 the screen has (multiples of 17), so it comes out even.
// With S.plain everything is white, with outlines instead.
enum { M = 64, TOP = 250, GAP = 32, EDGE = 77, DIM = 85 };   // side margin, where boxes start below a large title, space between boxes, outlines, lesser text
#define G(grey, white) (S.plain ? (white) : (grey))
#define HAIR G(204, 130)
static int pg = 255;   // grey of the page being drawn
static void page_bg(int g) { pg = G(g, 255); draw_fill(0, 0, C.w, C.h, pg); }
static void box(int x, int y, int w, int h, int r, int grey) { draw_round(x, y, w, h, r, G(grey, 255), G(-1, EDGE)); }
static void card(int x, int y, int w, int h, int r) { draw_round(x, y, w, h, r, 255, pg == 255 ? G(187, EDGE) : -1); }
static void round_btn(Icon ic, int cx, int cy, void (*fn)(int), int arg)
{
	if (scr == SC_MENU) draw_round(cx - 52, cy - 52, 104, 104, 52, 255, G(187, EDGE)); else box(cx - 52, cy - 52, 104, 104, 52, pg == 255 ? 238 : 255);
	draw_icon(ic, cx, cy, 50, 0);
	zone(cx - 64, cy - 64, 128, 128, fn, arg);
}
static void segments(int x, int y, int w, int h, const char *const *names, int n, int on, void (*fn)(int), int base)   // fn receives base + 0..n-1
{
	box(x, y, w, h, h / 2, 221);
	for (int i = 0; i < n; i++) {
		int a = x + w * i / n, b = x + w * (i + 1) / n, e = G(5, 0);
		if (i == on) draw_round(a + e, y + e, b - a - 2 * e, h - 2 * e, h / 2 - e, G(255, 0), -1);
		draw_text(a + 8, y + h / 2 + 11, b - a - 16, names[i], 31, i == on, AL_C, i == on ? G(0, 255) : 0);
		zone(a, y - 12, b - a, h + 24, fn, base + i);
	}
}
static void bar(int x, int y, int w, float f)   // how far along
{
	box(x, y, w, 14, 7, 221);
	if (f > 0) draw_round(x, y, MAXI(14, (int)(w * fz_clamp(f, 0, 1))), 14, 7, 0, -1);
}
static void toggle(int x, int y, bool on)   // 104 x 62
{
	if (on) draw_round(x, y, 104, 62, 31, 0, -1); else box(x, y, 104, 62, 31, 204);
	draw_round(x + (on ? 50 : 8), y + 8, 46, 46, 23, 255, on ? -1 : G(-1, EDGE));
}
static void icon_btn(Icon ic, int cx, int cy, void (*fn)(int), int arg) { draw_icon(ic, cx, cy, 54, 0); zone(cx - 60, cy - 60, 120, 120, fn, arg); }
static void button(int x, int y, int w, int h, const char *t, bool solid, void (*fn)(int), int arg)
{
	if (solid) draw_round(x, y, w, h, h / 2, 0, -1); else box(x, y, w, h, h / 2, 221);
	draw_text(x + 24, y + h / 2 + 13, w - 48, t, 36, true, AL_C, solid ? 255 : 0);
	zone(x, y - 8, w, h + 16, fn, arg);
}
static void slider(int x, int cy, int w, float f, void (*fn)(int))   // fn receives 0..1000
{
	int k = x + (int)(fz_clamp(f, 0, 1) * w);
	bar(x, cy - 7, w, f);
	draw_round(k - 27, cy - 27, 54, 54, 27, 0, -1); draw_round(k - 23, cy - 23, 46, 46, 23, 255, -1);
	zone(x - 40, cy - 50, w + 80, 100, fn, 0);
	zones[nz - 1].slider = 1;
}

// ---------------------------------------------------------------- dialogs
static struct { char text[300]; char yes[40]; void (*fn)(int); int arg; bool on, fresh; int64_t seen; } dlg;
// A double tap on the button that opened a dialog must not answer it.
static bool dlg_early(void) { return now_ms() < dlg.seen + 700; }
static void dlg_no(int a) { if (dlg_early()) return; dlg.on = false; redraw(RF_UI); }
static void dlg_yes(int a) { if (dlg_early()) return; dlg.on = false; redraw(RF_UI); if (dlg.fn) dlg.fn(dlg.arg); }
static void ask(const char *text, const char *yes, void (*fn)(int), int arg)   // yes == NULL: just a message
{
	snprintf(dlg.text, sizeof dlg.text, "%s", text); snprintf(dlg.yes, sizeof dlg.yes, "%s", yes ? yes : "");
	dlg.fn = fn; dlg.arg = arg; dlg.on = dlg.fresh = true; dlg.seen = now_ms(); redraw(RF_UI);
}
static void draw_dialog(void)
{
	int w = MINI(C.w - 160, 940), h = 420, x = (C.w - w) / 2, y = (C.h - h) / 2;
	zone(0, 0, C.w, C.h, dlg_no, 0);
	draw_round(x, y, w, h, 60, 255, 0);
	zone(x, y, w, h, nothing, 0);
	draw_text_wrap(x + 50, y + 90, w - 100, 4, dlg.text, 38, false, AL_L, 0, 54);
	int bw = (w - 130) / 2;
	if (dlg.yes[0]) { button(x + 50, y + h - 130, bw, 90, "Cancel", false, dlg_no, 0); button(x + 80 + bw, y + h - 130, bw, 90, dlg.yes, true, dlg_yes, 0); }
	else button(x + 80 + bw, y + h - 130, bw, 90, "OK", true, dlg_no, 0);
}
static void toast(const char *t)   // shown at once, disappears with the next redraw
{
	int w = text_width(t, 40, true) + 120, x = (C.w - w) / 2, y = C.h / 2 - 65;
	draw_round(x, y, w, 130, 65, 255, 0);
	draw_text(x, y + 79, w, t, 40, true, AL_C, 0);
	present(RF_UI);
}

// ---------------------------------------------------------------- page cache
typedef struct { View v; int gen; uint8_t *px; int64_t used; } Cached;
static Cached cache[4];
static Cached *cached(View v) { for (int i = 0; i < LEN(cache); i++) if (cache[i].px && cache[i].gen == page_gen && same(cache[i].v, v)) return &cache[i]; return NULL; }
static uint8_t *page_px(View v)
{
	Cached *c = cached(v);
	if (!c) {
		c = NULL;
		for (int i = 0; i < LEN(cache); i++) if (!c || cache[i].gen != page_gen || cache[i].used < c->used) { c = &cache[i]; if (c->gen != page_gen) break; }
		c->gen = -1;
		if (!c->px && !(c->px = malloc(PANEL_W * PANEL_H))) return NULL;
		book_render(bk, v, c->px, query[0] ? query : NULL);
		c->v = v; c->gen = page_gen;
	}
	c->used = now_ms();
	return c->px;
}

// ---------------------------------------------------------------- opening, closing, moving
static void touch_anchor(void) { if (moved) { anchor = book_mark(bk, cur); moved = false; } }
static int percent(View v) { return CLAMPI((int)(book_progress(bk, v) * 100 + 0.5f), 0, 100); }   // the same on every screen
static char len_path[512]; static int len_pages, len_marks; static float len_pace;
static void book_len(const char *path)   // what is known about a book that is not open: pages, pace and bookmarks
{
	static BookState s;
	if (!strcmp(len_path, path)) return;
	snprintf(len_path, sizeof len_path, "%s", path); len_pages = 0;
	state_load(path, &s);   // pages are known once a book has been read for a while
	for (int k = 0; k < s.ncounts; k++) len_pages += MAXI(0, s.counts[k]);
	len_marks = s.nmarks; len_pace = s.sec_per_page; state_free(&s);
}
static void save_book(void)
{
	if (!bk) return;
	len_path[0] = 0;
	touch_anchor();
	st.pos = anchor;
	if (look_own) look_get(&st.look);
	if (counted && st.layout_key != bk->key && bk->reflow) {
		free(st.counts);
		st.counts = malloc(bk->nch * sizeof(int)); st.ncounts = st.counts ? bk->nch : 0; st.layout_key = bk->key;
		if (st.counts) memcpy(st.counts, bk->pages, bk->nch * sizeof(int));
	}
	state_save(bk->path, &st);
	if (cur_lib) {
		View n = cur;
		cur_lib->progress = percent(cur);
		if (!book_next(bk, &n)) cur_lib->progress = 100; else cur_lib->finished = false;   // jumping to the end does not finish a book, see finish_book
		cur_lib->last_read = (long)time(NULL);
		lib_save();
	}
	hist_save();
	save_at = 0;
}
static void set_rotation(void)
{
	int r = S.rotation < 4 ? S.rotation : S.rotation == 4 ? (gyro & 1 ? rot & 2 : gyro) : gyro;
	rot = r;
	draw_target(canvas, r & 1 ? PANEL_H : PANEL_W, r & 1 ? PANEL_W : PANEL_H);
}
static void search_start(void);
static void relayout(void)   // after any change to fonts, margins, size or rotation
{
	page_gen++; counted = false;
	if (!bk) return;
	if (bk->pages) touch_anchor();   // still the old layout at this point
	book_layout(bk, C.w, C.h);
	if (bk->reflow && st.ncounts == bk->nch && st.layout_key == bk->key) memcpy(bk->pages, st.counts, bk->nch * sizeof(int));
	int sub = bk->reflow ? 0 : cur.sub;
	cur = book_find_mark(bk, &anchor);
	cur.sub = MINI(sub, book_subs(bk, cur) - 1);
	nhist = 0;
	if (scr == SC_RESULTS) search_start();   // the results were for the old layout
	if (scr == SC_NOTE) scr = SC_READ;
}
static void go(View v, bool remember)
{
	if (remember) { if (nhist == LEN(hist)) memmove(hist, hist + 1, sizeof hist[0] * (--nhist)); hist[nhist++] = cur; }
	v.pg = CLAMPI(v.pg, 0, MAXI(0, book_pages(bk, v.ch) - 1));
	cur = v; moved = true;
	if (!save_at) save_at = now_ms() + 30000;
	page_since = now_ms();
}
static void stat_dwell(void);
static void close_book(int a)
{
	stat_dwell();
	save_book();
	if (look_own) { look_set(&look_base); look_own = false; }
	own_ix = 0;
	book_close(bk); bk = NULL; state_free(&st);
	if (guard_on) { guard_clear(); guard_on = false; }
	query[0] = 0; nhist = 0; page_gen++;
	scr = SC_LIB; sort_lib(); list_page = 0;
	redraw(RF_FULL);
}
static void open_book(int i)
{
	char err[160], path[1024];
	LibBook *b = lib[i];
	lib_drop_thumbs();
	toast("Opening\xe2\x80\xa6");
	snprintf(path, sizeof path, "%s", b->path);
	guard_set(path); guard_on = true;
	b->bad = false;
	Book *n = book_open(path, err, sizeof err);
	if (!n) { guard_clear(); guard_on = false; ask(err, NULL, NULL, 0); return; }
	bk = n; cur_lib = b;
	state_load(path, &st);
	if (st.own) { look_get(&look_base); look_own = true; look_set(&st.look); }
	own_ix = look_own;
	anchor = st.pos; moved = false; cur = (View){ 0 }; query[0] = 0;
	relayout();
	scr = SC_READ; page_since = now_ms(); sleep_ready = false;
	redraw(RF_FULL);
}
static LibBook *retry;   // not an index: the list may be sorted again while the question is open
static void open_retry(int a) { for (int i = 0; i < nlib; i++) if (lib[i] == retry) { open_book(i); return; } }
static void open_checked(int i)
{
	retry = lib[i];
	if (lib[i]->bad) ask("Glide stopped unexpectedly with this book last time. Try opening it again?", "Try again", open_retry, 0);
	else open_book(i);
}

// Reading today, for the sleep screen.  Days are counted in local time.
static void stat_add(int secs, int pages)
{
	int d = day_of(time(NULL));
	if (d != S.day) { S.streak = d == S.day + 1 ? S.streak + 1 : 1; S.day = d; S.day_secs = S.day_pages = 0; }
	S.day_secs = MINI(S.day_secs + secs, 86400); S.day_pages += pages;
	hist_add(cur_lib, d, secs, pages);
}
static void stat_dwell(void)   // time on a page that is left without turning it
{
	int64_t dt = (now_ms() - page_since) / 1000;
	if (bk && scr == SC_READ && dt > 4) stat_add(dt < 240 ? (int)dt : (int)st.sec_per_page, 0);
	page_since = now_ms();
}
// The first book on the to-read list that could be opened now.
static LibBook *todo_next(void) { for (int i = 0; i < ntodo; i++) { LibBook *b = todo_book(i); if (b && b != cur_lib && !b->bad) return b; } return NULL; }
static LibBook *next_book;
static void open_next(int a) { close_book(0); for (int i = 0; i < nlib; i++) if (lib[i] == next_book) { open_checked(i); return; } }
static void finish_book(void)   // read to the end
{
	if (!cur_lib) return;
	int i = todo_find(cur_lib);
	if (i >= 0) todo_remove(i);
	cur_lib->finished = true; hist_finish(cur_lib, day_of(time(NULL)), true);
}
static void at_end(void)
{
	char t[300];
	finish_book();
	if ((next_book = todo_next())) { snprintf(t, sizeof t, "You have reached the end of this book. Next on your list: \xe2\x80\x9c%.120s\xe2\x80\x9d.", next_book->title); ask(t, "Open it", open_next, 0); }
	else ask("You have reached the end of this book.", "Library", close_book, 0);
}
static void turn(int dir)
{
	View v = cur;
	if (!(dir > 0 ? book_next(bk, &v) : book_prev(bk, &v))) { if (dir > 0) at_end(); return; }
	if (dir > 0) {   // learn the reader's pace, ignoring flicking through and breaks
		float dt = (now_ms() - page_since) / 1000.f;
		if (dt > 4 && dt < 240 && v.sub == 0) st.sec_per_page = st.sec_per_page * 0.85f + dt * 0.15f;
		if (dt > 4) stat_add((int)(dt < 240 ? dt : st.sec_per_page), v.sub == 0);   // after a break, count a usual page
	}
	bool newch = v.ch != cur.ch;
	go(v, false); turns_since_full++;
	View n = cur;
	if (dir > 0 && !book_next(bk, &n)) finish_book();
	bool full = (S.full_every && turns_since_full >= S.full_every) || (S.full_chapter && newch && bk->reflow && turns_since_full >= 4);
	redraw(full ? RF_FULL : S.refresh == 0 ? RF_FAST : S.refresh == 2 || !bk->reflow ? RF_CRISP : RF_TEXT);
}
static void jump(View v, bool remember) { go(v, remember); redraw(S.refresh == 2 || !bk->reflow ? RF_CRISP : RF_TEXT); }

// ---------------------------------------------------------------- bookmarks
static int mark_index(void)   // bookmark on the current page, or -1
{
	static int gen = -1, n = -1, ch = -1, pg[MAX_MARKS];
	if (gen != page_gen || n != st.nmarks || ch != cur.ch) {
		gen = page_gen; n = st.nmarks; ch = cur.ch;
		for (int i = 0; i < n; i++) pg[i] = st.marks[i].ch == ch ? book_find_mark(bk, &st.marks[i]).pg : -1;
	}
	for (int i = 0; i < n; i++) if (pg[i] == cur.pg) return i;
	return -1;
}
static int mark_cmp(const void *a, const void *b) { const Mark *x = a, *y = b; return x->ch != y->ch ? x->ch - y->ch : x->frac < y->frac ? -1 : x->frac > y->frac; }
static void toggle_mark(int a)
{
	int i = mark_index();
	if (i >= 0) { memmove(&st.marks[i], &st.marks[i + 1], (st.nmarks - i - 1) * sizeof(Mark)); st.nmarks--; }
	else if (st.nmarks < MAX_MARKS) { st.marks[st.nmarks++] = book_mark(bk, cur); qsort(st.marks, st.nmarks, sizeof(Mark), mark_cmp); }
	save_at = now_ms() + 3000;
	redraw(RF_UI);
}

// ---------------------------------------------------------------- navigation between screens
// Automatic light follows the clock (the Libra 2 has no light sensor): 0 by day, rising to 1 in the three hours before bedtime, back to 0 from 6:00 to 7:30.
static float evening(void)
{
	time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm);
	float h = tm.tm_hour + tm.tm_min / 60.f, bed = S.bedtime;
	if (h < 12) h += 24;
	if (h < 30) return CLAMPI((int)((h - bed + 3) / 3 * 1000), 0, 1000) / 1000.f;
	return h < 31.5f ? (31.5f - h) / 1.5f : 0;
}
static void apply_light(void)
{
	float e = S.auto_light ? evening() : 0;
	int b = S.auto_light == 2 ? MAXI(1, (int)(S.brightness * (1 - e / 2) + 0.5f)) : S.brightness;
	plat_light(S.light_on ? b : 0, S.auto_light ? (int)(S.warmth * e + 0.5f) : S.warmth);
}
static void to_screen(int s) { scr = s; redraw(RF_UI); }
static void back_to_page(int a) { scr = SC_READ; redraw(RF_TEXT); }
static void open_list(int s) { scr = s; list_page = 0; redraw(RF_UI); }
static bool is_tab(Screen s) { return s == SC_LIB || s == SC_TODO || s == SC_STATS || s == SC_SETTINGS; }
static void tab(int s) { if ((Screen)s == scr) return; if (scr == SC_SETTINGS) { apply_light(); settings_save(); } scr = s; list_page = 0; redraw(RF_TEXT); }
static void open_settings(int a) { scr = SC_SETTINGS; redraw(RF_TEXT); }
static void back_to_settings(int a) { scr = SC_SETTINGS; apply_light(); settings_save(); redraw(RF_TEXT); }
static void close_settings(int a) { apply_light(); settings_save(); scr = SC_READ; redraw(RF_TEXT); }   // only with a book open; otherwise there are the tabs
static void open_light(int a) { light_from = scr == SC_MENU ? SC_READ : scr; scr = SC_LIGHT; redraw(RF_TEXT); }
static void close_light(int a) { apply_light(); settings_save(); scr = light_from; redraw(RF_TEXT); }
static void open_keys(int a) { keys_wish = false; keys_from = scr == SC_LIB ? SC_LIB : SC_MENU; snprintf(keybuf, sizeof keybuf, "%s", keys_from == SC_LIB ? lib_filter : query); scr = SC_KEYS; redraw(RF_UI); }

static void open_bat(int a);
static void draw_battery(int x, int base, int size);
static int list_count, list_per = 1;
static void flip_list(int d)
{
	int pages = MAXI(1, (list_count + list_per - 1) / list_per), p = CLAMPI(list_page + d, 0, pages - 1);
	if (p != list_page) { list_page = p; redraw(RF_TEXT); }
}
static void pager(int y)
{
	int pages = MAXI(1, (list_count + list_per - 1) / list_per), x = C.w / 2;
	char t[40];
	if (list_page >= pages) list_page = pages - 1;
	if (pages < 2) return;
	if (scr == SC_LIB || scr == SC_TODO) x = C.w - M - 170;   // beside the heading: the tabs are at the bottom
	snprintf(t, sizeof t, "%d / %d", list_page + 1, pages);
	draw_text(x - 120, y + 12, 240, t, 34, false, AL_C, 0);
	if (list_page > 0) icon_btn(IC_LEFT, x - 145, y, flip_list, -1);
	if (list_page < pages - 1) icon_btn(IC_RIGHT, x + 145, y, flip_list, 1);
}
static void header(const char *t, void (*back)(int))
{
	page_bg(scr == SC_TOC || scr == SC_MARKS || scr == SC_RESULTS || scr == SC_READS || scr == SC_FONTS ? 255 : 238);   // long lists are white
	draw_text(200, 92, C.w - 400, t, 46, true, AL_C, 0);
	round_btn(IC_BACK, M + 52, 78, back, SC_MENU);
}
static void status(void)   // clock and battery
{
	char t[16]; time_t now = time(NULL); struct tm tm; strftime(t, sizeof t, "%H:%M", localtime_r(&now, &tm));
	page_bg(scr == SC_LIGHT ? 221 : 238);
	draw_text(M, 62, 200, t, 32, true, AL_L, 0);
	draw_battery(C.w - M, 62, 32); zone(C.w - M - 190, 0, 190 + M, 96, open_bat, 0);
}
static int bar_top(void) { return C.h - 172; }
static void tabs_bar(Screen on)
{
	static const struct { Icon ic; const char *t; Screen s; } tb[] = { { IC_BOOK, "Library", SC_LIB }, { IC_LIST, "To Read", SC_TODO }, { IC_STATS, "Reading", SC_STATS }, { IC_GEAR, "Settings", SC_SETTINGS } };
	int w = MINI(C.w - 2 * M, 1136), x = (C.w - w) / 2, y = bar_top(), tw = (w - 24) / 4;
	draw_round(x, y, w, 136, 68, 255, G(187, EDGE)); zone(x, y, w, 136, nothing, 0);
	for (int i = 0; i < 4; i++) {
		bool sel = tb[i].s == on; int a = x + 12 + i * tw, g = sel ? G(0, 255) : G(DIM, 0);
		if (sel) draw_round(a, y + 12, tw, 112, 56, G(221, 0), -1);
		draw_icon(tb[i].ic, a + tw / 2, y + 50, 50, g);
		draw_text(a, y + 106, tw, tb[i].t, 27, sel, AL_C, g);
		zone(a, y - 10, tw, 156, tab, tb[i].s);
	}
}
static void tab_head(const char *t)
{
	status(); draw_text(M - 4, 192, C.w - 2 * M - 260, t, 88, true, AL_L, 0);
	round_btn(IC_SUN, C.w - M - 52, 162, open_light, 0);
}

// ---------------------------------------------------------------- library
static int *view_ix, view_n;
static bool contains(const char *h, const char *n) { size_t k = strlen(n); for (; *h; h++) if (!strncasecmp(h, n, k)) return true; return !k; }
static void lib_view(void)
{
	free(view_ix); view_ix = malloc((nlib + 1) * sizeof(int)); view_n = 0;
	if (!view_ix) return;
	for (int i = 0; i < nlib; i++) if (!lib_filter[0] || contains(lib[i]->title, lib_filter) || contains(lib[i]->author, lib_filter)) view_ix[view_n++] = i;
}
static void set_sort(int s) { if (S.sort == s) return; S.sort = s; sort_lib(); list_page = 0; settings_save(); redraw(RF_TEXT); }
static void clear_filter(int a) { lib_filter[0] = 0; list_page = 0; redraw(RF_TEXT); }
static LibBook *info_book;
static void draw_cover(LibBook *b, int x, int y, int w, int h, int under)
{
	const uint8_t *t = lib_thumb(b); const int r = 12;
	if (t) draw_scaled(t, THUMB_W, THUMB_W, THUMB_H, x, y, w, h);
	else {
		#define K(v) ((v) * w / THUMB_W)
		draw_fill(x, y, w, h, 255); draw_fill(x + K(20), y + K(36), K(40), MAXI(3, K(5)), 0);
		draw_text_wrap(x + K(20), y + K(86), w - K(36), 5, b->title, K(31), true, AL_L, 0, K(40));
		draw_text(x + K(20), y + h - K(24), w - K(36), b->author, MAXI(18, K(23)), false, AL_L, 60);
	}
	draw_corners(x, y, w, h, r, under); draw_round(x, y, w, h, r, -1, G(153, EDGE));
}
// Battery: picture and number, right-aligned at x.
enum { BATTERY_W = 150 };
static void draw_battery(int x, int base, int size)
{
	char t[12]; bool chg; int b = plat_battery(&chg), h = size * 20 / 27, w = 2 * h, tw, y = base - h;
	if (b < 0) return;
	snprintf(t, sizeof t, "%d%%", b); tw = text_width(t, size, false);
	x -= w;
	draw_fill(x, y, w - 4, h, 0); draw_fill(x + w - 4, y + 6, 4, h - 12, 0);
	draw_fill(x + 2, y + 2, w - 8, h - 4, 255); draw_fill(x + 4, y + 4, (w - 12) * b / 100, h - 8, 0);
	x -= tw + 12;
	draw_text(x, base, tw + 4, t, size, false, AL_L, DIM);
	if (chg) { draw_fill(x - 22, y + h / 2 - 1, 14, 3, 0); draw_fill(x - 16, y + h / 2 - 7, 3, 14, 0); }   // a plus sign: charging
}
// the to-read list
static void todo_open(int i) { LibBook *b = todo_book(i); if (!b) { ask("This book is not on your Kobo yet. When you copy a book with the same title onto it, you can open it here.", NULL, NULL, 0); return; } for (int k = 0; k < nlib; k++) if (lib[k] == b) { open_checked(k); return; } }
static void todo_up2(int i) { todo_up(i); hist_save(); renumbered = true; redraw(RF_UI); }
static void todo_drop(int i) { todo_remove(i); hist_save(); renumbered = true; redraw(RF_UI); }
static void open_wish(int a) { keys_from = SC_TODO; keys_wish = true; keybuf[0] = 0; scr = SC_KEYS; redraw(RF_UI); }
static void draw_todo(void)
{
	const int rh = 176, top = TOP, w = C.w - 2 * M; char t[330];
	tab_head("To Read");
	round_btn(IC_PLUS, C.w - M - 188, 162, open_wish, 0);
	list_count = ntodo; list_per = MAXI(1, (bar_top() - 30 - top - 110) / rh);
	bool more = ntodo > list_per;
	pager(top + 40);
	if (more) { snprintf(t, sizeof t, "%d books", ntodo); draw_text(M, top + 54, 500, t, 40, true, AL_L, 0); }
	if (!ntodo) draw_text_wrap(140, C.h / 2 - 90, C.w - 280, 5, "Nothing here yet. Hold a book in the library and choose To Read, or tap + for a title you don't have yet.", 40, false, AL_C, 60, 58);
	int n = MINI(list_per, ntodo - list_page * list_per), y = more ? top + 110 : top;
	if (n > 0) card(M, y, w, n * rh, 44);
	for (int i = 0; i < n; i++, y += rh) {
		int k = list_page * list_per + i, x = M + 180; LibBook *b = todo_book(k);
		if (i) draw_fill(x, y, w - 180, 1, HAIR);
		if (b) draw_cover(b, M + 40, y + 20, 97, 136, 255); else { box(M + 40, y + 20, 97, 136, 12, 238); draw_icon(IC_BOOK, M + 88, y + 88, 50, DIM); }
		draw_text(x, y + 78, w - 460, b ? b->title : todo[k].title, 40, true, AL_L, 0);
		const char *au = b ? b->author : todo[k].author;
		if (b) snprintf(t, sizeof t, "%s%s", au, *au && b->progress ? "  \xc2\xb7  " : ""); else snprintf(t, sizeof t, "Not on your Kobo yet");
		if (b && b->progress) snprintf(t + strlen(t), sizeof t - strlen(t), "%d%% read", b->progress);
		draw_text(x, y + 126, w - 460, t, 31, false, AL_L, DIM);
		zone(M, y, w - 260, rh, todo_open, k);
		if (k) icon_btn(IC_UP, C.w - M - 200, y + rh / 2, todo_up2, k);
		icon_btn(IC_CLOSE, C.w - M - 76, y + rh / 2, todo_drop, k);
	}
	tabs_bar(SC_TODO);
}
static void duration(char *t, size_t n, int secs) { if (secs < 6000) snprintf(t, n, "%d min", secs / 60); else if (secs < 360000) snprintf(t, n, "%d h %02d", secs / 3600, secs / 60 % 60); else snprintf(t, n, "%d h", secs / 3600); }
static void time_left(char *t, size_t n, int pages, float pace)
{
	int min = (int)(pages * pace / 60 + 0.5f);
	if (min < 1) snprintf(t, n, "Under a minute left"); else if (min < 100) snprintf(t, n, "%d min left", min); else snprintf(t, n, "%d h left", (min + 30) / 60);
}
// "42% read  ·  4 h left", at your pace in this book
static void how_far(const LibBook *b, char *t, size_t n)
{
	char d[40];
	if (b->finished) { snprintf(t, n, "Finished"); return; }
	int k = snprintf(t, n, b->progress ? "%d%% read" : "Just started", b->progress);
	if (b->progress < 1 || b->progress > 99) return;
	book_len(b->path);
	if (len_pages > 0) { time_left(d, sizeof d, (int)((int64_t)len_pages * (100 - b->progress) / 100), len_pace); snprintf(t + k, n - k, "  \xc2\xb7  %s", d); }
}
static LibBook *last_book(void)
{
	LibBook *b = NULL;
	for (int i = 0; i < nlib; i++) if (lib[i]->last_read > 0 && (!b || lib[i]->last_read > b->last_read)) b = lib[i];
	return b;
}
static int lib_index(const LibBook *b) { for (int i = 0; i < nlib; i++) if (lib[i] == b) return i; return 0; }
static LibBook *hero;      // the book to go on with, shown large
static void draw_hero(int x, int y, int w, int h, bool tall)
{
	char t[120]; const int p = 36; int cw = tall ? 290 : 250, ch = cw * THUMB_H / THUMB_W;
	card(x, y, w, h, 44);
	draw_cover(hero, tall ? x + (w - cw) / 2 : x + p, y + p, cw, ch, 255);
	int tx = tall ? x + p : x + p + cw + 44, tw = x + w - p - tx, ty = tall ? y + p + ch + 64 : y + p + 24;
	if (!tall && text_width(hero->title, 54, true) > tw) ty += 16 + draw_text_wrap(tx, ty + 16, tw, 2, hero->title, 48, true, AL_L, 0, 56) * 56 - 4;   // a long title takes the place of the line above it
	else {
	if (!tall) { draw_text(tx, ty, tw, hero->finished ? "Last Read" : "Continue", 30, false, AL_L, DIM); ty += 64; }
	ty += draw_text_wrap(tx, ty, tw, 1, hero->title, tall ? 42 : 54, true, AL_L, 0, 62) * 62 - 12;
	}
	draw_text(tx, ty, tw, hero->author, 36, false, AL_L, DIM);
	int by = y + h - p - 88;
	how_far(hero, t, sizeof t);
	draw_text(tx, by - 62, tw, t, 31, false, AL_L, DIM); bar(tx, by - 42, tw, hero->progress / 100.f);
	draw_round(tx, by, 220, 88, 44, 0, -1); draw_text(tx, by + 57, 220, hero->finished ? "Open" : "Read", 36, true, AL_C, 255);
	zone(x, y, w, h, open_checked, lib_index(hero));
}
static void draw_library(void)
{
	static const char *const by[] = { "Recent", "Title", "Author" };
	char t[80]; const bool wide = C.w > C.h;
	tab_head("Library");
	round_btn(IC_SEARCH, C.w - M - 188, 162, open_keys, 0);
	lib_view();
	hero = lib_filter[0] ? NULL : last_book();
	int x = M, y = TOP, w = C.w - 2 * M, bottom = bar_top() - 14;
	if (hero && S.sort == 0) { int k = 0; for (int i = 0; i < view_n; i++) if (lib[view_ix[i]] != hero) view_ix[k++] = view_ix[i]; view_n = k; }   // not twice
	if (hero && wide) { draw_hero(x, y, 500, bottom - y - 10, true); x += 540; w -= 540; }
	else if (hero) { draw_hero(x, y, w, 423, false); y += 423 + GAP; }
	int hy = y + 35;   // middle of the heading
	if (lib_filter[0]) {
		snprintf(t, sizeof t, "\xe2\x80\x9c%.40s\xe2\x80\x9d", lib_filter);
		int k = draw_text(x, hy + 15, w - 560, t, 44, true, AL_L, 0);
		icon_btn(IC_CLOSE, x + k + 60, hy, clear_filter, 0);
	} else {
		draw_text(x, hy + 15, 200, "Books", 44, true, AL_L, 0);
		segments(x + 180, hy - 35, 450, 70, by, 3, S.sort, set_sort, 0);
	}
	y = hy + 35 + 26;
	int gx = 32, cols = wide && hero ? 4 : wide ? 7 : 5, cw = (w - gx * (cols - 1)) / cols;
	if (wide) { cw = MINI(cw, ((bottom - y) / 2 - 64) * THUMB_W / THUMB_H); gx = (w - cols * cw) / (cols - 1); }   // two rows
	int ch = cw * THUMB_H / THUMB_W, cell = ch + 62, rows = MAXI(1, (bottom - y) / cell);
	cell = MINI(cell + 30, (bottom - y) / rows);
	list_count = view_n; list_per = cols * rows;
	pager(hy);
	if (!view_n) { if (!hero) draw_text_wrap(120, C.h / 2 - 60, C.w - 240, 3, lib_filter[0] ? "No book matches this search." : "No books yet. Connect your Kobo to a computer while in Kobo's own software and copy books onto it.", 40, false, AL_C, 60, 58); }
	for (int i = 0; i < list_per && list_page * list_per + i < view_n; i++) {
		int ix = view_ix[list_page * list_per + i], cx = x + (i % cols) * (w - cw) / (cols - 1), cy = y + (i / cols) * cell;
		LibBook *b = lib[ix];
		draw_cover(b, cx, cy, cw, ch, pg);
		if (b->progress > 0 && !b->finished) draw_fill(cx, cy + ch + 7, MAXI(8, cw * b->progress / 100), 6, 0);
		if (b->finished) { draw_round(cx + cw - 54, cy + 10, 44, 44, 22, 0, 255); draw_icon(IC_CHECK, cx + cw - 32, cy + 32, 28, 255); }
		draw_text(cx, cy + ch + 43, cw, b->title, 25, true, AL_L, 0);
		zone(cx - gx / 2, cy, cw + gx, cell - 4, open_checked, ix);
	}
	tabs_bar(SC_LIB);
}

// A line of settings: a value and its choices, or something to do.
typedef enum { E_NONE, E_LAYOUT, E_PAGE, E_LIGHT, E_ROT, E_OWN } Effect;
typedef struct { const char *label; int *v; int step, lo, hi; const char *const *names; const int *vals; int n; Effect fx; const char *unit; Icon ic; void (*fn)(int); int arg; const char *say; } Row;

// hold a book for details
static void info_done(int a) { scr = info_from; lib_save(); redraw(RF_TEXT); }
static int info_pages, info_marks; static float info_pace;
static void open_info(int i)
{
	info_book = lib[i]; info_from = scr;
	book_len(info_book->path); info_pages = len_pages; info_marks = len_marks; info_pace = len_pace;
	scr = SC_INFO; redraw(RF_TEXT);
}
static void info_finish(int a)
{
	LibBook *b = info_book; int i;
	b->finished = !b->finished; b->progress = b->finished ? 100 : 0;
	hist_finish(b, day_of(time(NULL)), b->finished);
	if (b->finished && (i = todo_find(b)) >= 0) todo_remove(i);
	hist_save(); info_done(0);
}
static void info_todo(int a)
{
	int i = todo_find(info_book);
	if (i >= 0) todo_remove(i); else todo_add(info_book->path, info_book->title, info_book->author);
	hist_save(); redraw(RF_UI);
}
static void short_date(char *t, size_t n, int day)
{
	static const char *mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
	int y, m, d, ty, tm, td; day_split(day, &y, &m, &d); day_split(day_of(time(NULL)), &ty, &tm, &td);
	if (y == ty) snprintf(t, n, "%d %s", d, mon[m]); else snprintf(t, n, "%d %s %d", d, mon[m], y);
}
// Time, pace, start and end of a book, as far as known.
static void read_line(const BookStat *r, char *t, size_t n)
{
	char a[40], b[40]; int end = 0, k;
	for (int i = nfins - 1; i >= 0 && !end; i--) if (fins[i].id == r->id) end = fins[i].day;
	if (!r->secs && end) { short_date(b, sizeof b, end); snprintf(t, n, "Finished %s", b); return; }   // marked by hand
	duration(a, sizeof a, r->secs); k = snprintf(t, n, "%s", a);
	if (r->secs >= 600 && r->pages) k += snprintf(t + k, n - k, "  \xc2\xb7  %d pages an hour", (int)(r->pages * 3600LL / r->secs));
	short_date(a, sizeof a, r->start);
	if (!end) snprintf(t + k, n - k, "  \xc2\xb7  started %s", a);
	else { short_date(b, sizeof b, end); if (r->start >= end) snprintf(t + k, n - k, "  \xc2\xb7  finished %s", b); else snprintf(t + k, n - k, "  \xc2\xb7  %s \xe2\x80\x93 %s", a, b); }
}
static void info_open(int marks)
{
	LibBook *b = info_book;
	for (int i = 0; i < nlib; i++) if (lib[i] == b) { scr = info_from; open_checked(i); if (marks && bk && cur_lib == b) open_list(SC_MARKS); return; }
}
static void info_delete2(int a)
{
	if (unlink(info_book->path)) ask("The file could not be deleted.", NULL, NULL, 0);
	lib_scan(); sort_lib(); info_book = hero = cur_lib = NULL; info_done(0);
}
static void info_delete(int a) { char t[300]; snprintf(t, sizeof t, "Delete \xe2\x80\x9c%.120s\xe2\x80\x9d from your Kobo? This can't be undone.", info_book->title); ask(t, "Delete", info_delete2, 0); }
static void fact(int x, int y, int w, const char *name, const char *v, const char *unit)
{
	draw_text(x, y + 26, w, name, 26, false, AL_C, DIM); draw_text(x, y + 80, w, v, 48, true, AL_C, 0); draw_text(x, y + 120, w, unit, 28, false, AL_C, DIM);
}
static int group(const Row *rows, int n, int x, int y, int w, int rh);
static void draw_info(void)
{
	char t[200], u[80]; LibBook *b = info_book; const bool wide = C.w > C.h;
	header("", info_done);
	int cw = wide ? 400 : 330, ch = cw * THUMB_H / THUMB_W, x = wide ? M + cw + 90 : M, w = C.w - M - x, y = wide ? 100 : 90;
	draw_cover(b, wide ? M : (C.w - cw) / 2, wide ? 180 : y, cw, ch, pg);
	if (!wide) y += ch;
	int al = wide ? AL_L : AL_C;
	y += 80; y += draw_text_wrap(x, y, w, 2, b->title, 54, true, al, 0, 64) * 64 - 8;
	draw_text(x, y, w, b->author, 38, false, al, DIM); y += b->author[0] ? 52 : 8;
	bool on = todo_find(b) >= 0; int bw = (w - 28) / 2;
	button(x, y, bw, 104, "Read", true, info_open, 0);
	button(x + bw + 28, y, bw, 104, on ? "On Your List" : "+ To Read", false, info_todo, 0); y += 104 + 40;
	int fw = w / 3; const char *e = strrchr(b->path, '.');
	if (info_pages > 0) { snprintf(t, sizeof t, "%d", info_pages); fact(x, y, fw, "Length", t, info_pages == 1 ? "page" : "pages"); duration(u, sizeof u, (int)(info_pages * info_pace)); fact(x + fw, y, fw, "Time", u, "at your pace"); }
	else { BookStat *r = read_find(b->path); snprintf(t, sizeof t, "%d%%", b->progress); fact(x, y, fw, "Progress", t, "read"); duration(u, sizeof u, r ? r->secs : 0); fact(x + fw, y, fw, "Time", u, "so far"); }
	snprintf(u, sizeof u, "%s", e ? e + 1 : ""); for (char *c = u; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
	snprintf(t, sizeof t, "%.1f MB", b->size / 1e6); fact(x + 2 * fw, y, fw, "Format", u, t);
	draw_fill(x + fw, y + 8, 1, 112, HAIR); draw_fill(x + 2 * fw, y + 8, 1, 112, HAIR); y += 124;
	BookStat *r = read_find(b->path);
	if (r) { read_line(r, t, sizeof t); const char *s = info_pages > 0 ? NULL : strstr(t, "\xc2\xb7  "); draw_text(x, y + 58, w, s ? s + 4 : t, 31, false, AL_C, DIM); y += 66; }   // the time is already above
	y += 40;
	static Row act[3]; static char mk[16];
	snprintf(mk, sizeof mk, info_marks ? "%d" : "None", info_marks);
	act[0] = (Row){ b->finished ? "Mark as Unread" : "Mark as Finished", .ic = IC_CHECK, .fn = info_finish };
	act[1] = (Row){ "Bookmarks", .ic = IC_MARK, .fn = info_open, .arg = 1, .say = mk };
	act[2] = (Row){ "Delete Book", .ic = IC_TRASH, .fn = info_delete };
	group(act, 3, x, y, w, 104);
}

// ---------------------------------------------------------------- the page
static void minutes(char *t, size_t n, int pages, const char *of)
{
	time_left(t, n, pages, st.sec_per_page);
	if (pages * st.sec_per_page >= 30) snprintf(t + strlen(t), n - strlen(t), " in %s", of);
}
// Pages after this one in the chapter.  A book in one piece uses its table of contents; without one, *of becomes "book".
static int chapter_left(const char **of)
{
	*of = "chapter";
	int end = book_pages(bk, cur.ch);
	if (bk->nch == 1) {
		bool found = false;
		for (int i = 0; i < bk->ntoc; i++) { int pg = bk->toc[i].loc.chapter == 0 ? bk->toc[i].loc.page : -1; if (pg >= 0 && pg <= cur.pg) found = true; if (pg > cur.pg && pg < end) { end = pg; found = true; } }
		if (!found) *of = "book";
	}
	return end - cur.pg - 1;
}
static void foot_text(int what, char *t, size_t n)
{
	int total = book_total(bk), ix = book_index(bk, cur); const char *of = "book", *sec; time_t now = time(NULL); struct tm tm;
	t[0] = 0;
	switch (what) {
	case 1: if (total > 0) { snprintf(t, n, "%d of %d", ix + 1, total); break; }   // still counting: fall through to percent
		/* fall through */
	case 6: snprintf(t, n, "%d%%", percent(cur)); break;
	case 2: case 3: {
		int left = chapter_left(&of);
		if (what == 3) minutes(t, n, left + 1, of); else if (left < 1) snprintf(t, n, "Last page of %s", of); else snprintf(t, n, "%d page%s left in %s", left, left == 1 ? "" : "s", of);
		break;
	}
	case 4: case 5:
		if (total <= 0) break;
		if (what == 5) minutes(t, n, total - ix, of); else snprintf(t, n, "%d page%s left in book", total - ix - 1, total - ix == 2 ? "" : "s");
		break;
	case 7: sec = book_section(bk, cur); snprintf(t, n, "%s", sec ? sec : ""); break;
	case 8: snprintf(t, n, "%s", cur_lib ? cur_lib->title : ""); break;
	case 9: case 11: strftime(t, n, "%H:%M", localtime_r(&now, &tm)); break;
	}
}
static void draw_footer(void)
{
	char t[3][200]; int w[3], y = C.h - 28, m = 60, full = C.w - 2 * m;
	draw_fill(0, C.h - 76, C.w, 76, 255);
	for (int i = 0; i < 3; i++) {
		foot_text(S.foot[i], t[i], sizeof t[i]);
		w[i] = text_width(t[i], 27, false) + (S.foot[i] >= 10 ? BATTERY_W : 0);
	}
	for (int i = 0; i < 3; i += 2) w[i] = MINI(w[i], S.foot[1] ? full / 3 : w[2 - i] ? full / 2 - 15 : full);
	w[1] = MINI(w[1], full - 2 * MAXI(w[0], w[2]) - 60);
	for (int i = 0; i < 3; i++) {
		int x = i == 0 ? m : i == 1 ? (C.w - w[1]) / 2 : C.w - m - w[2], bat = S.foot[i] >= 10 ? BATTERY_W : 0;
		if (w[i] <= 0) continue;
		if (t[i][0]) draw_text(x, y, w[i] - bat + 2, t[i], 27, false, AL_L, 70);
		if (bat) draw_battery(x + w[i], y, 27);
	}
}
static void draw_page(void)
{
	pg = 255;
	uint8_t *px = page_px(cur);
	if (px) memcpy(canvas, px, (size_t)C.w * C.h); else draw_fill(0, 0, C.w, C.h, 255);
	if (bk->reflow && S.footer) draw_footer();
	if (mark_index() >= 0) draw_icon(IC_MARKED, C.w - 70, 34, 72, 0);
}

static const char *where(View v, char *t, size_t n)
{
	int i = book_index(bk, v), tot = book_total(bk);
	if (tot > 0) snprintf(t, n, "Page %d of %d", i + 1, tot);
	else snprintf(t, n, "%d%%", percent(v));
	return t;
}
// While the slider is dragged the page it points to is shown small.  It is drawn once the finger rests, since drawing can take a moment.
enum { PANEL_H2 = 376 };   // height of the reading controls
static uint8_t *peek_px; static int peek_w, peek_h, peek_gen; static View peek_v, scrub_v; static int64_t scrub_at;
static bool peek_ready(void) { return peek_px && peek_gen == page_gen && same(peek_v, scrub_v); }
static void do_scrub(int k)
{
	View v = book_from_progress(bk, k / 1000.f);
	if (drag < 0) { scrub = -1; if (!same(v, cur)) jump(v, true); redraw(RF_UI); return; }
	if (scrub >= 0 && same(v, scrub_v)) { scrub = k / 1000.f; return; }
	scrub = k / 1000.f; scrub_v = v; scrub_at = now_ms(); redraw(RF_UI);
}
static void peek_make(void)
{
	int n = C.h > C.w ? 2 : 3;
	uint8_t *px = page_px(scrub_v);
	free(peek_px); peek_w = C.w / n; peek_h = C.h / n; peek_px = malloc((size_t)peek_w * peek_h);
	if (!px || !peek_px) { free(peek_px); peek_px = NULL; scrub_at = 0; return; }
	for (int y = 0; y < peek_h; y++) for (int x = 0; x < peek_w; x++) {
		int t = 0;
		for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) t += px[(size_t)(y * n + j) * C.w + x * n + i];
		peek_px[(size_t)y * peek_w + x] = t / (n * n);
	}
	peek_v = scrub_v; peek_gen = page_gen; redraw(RF_UI);
}
static void draw_peek(void)
{
	int n = C.h > C.w ? 2 : 3, w = C.w / n, h = C.h / n, x = (C.w - w) / 2, top = 24, y = top + 14 + MAXI(0, (C.h - 36 - PANEL_H2 - top - h - 28) / 2); char t[80];
	draw_round(x - 14, y - 14, w + 28, h + 28, 24, 255, 0);
	if (peek_ready() && peek_w == w && peek_h == h) draw_image(peek_px, w, h, x, y);
	else draw_text(x, y + h / 2, w, where(scrub_v, t, sizeof t), 40, true, AL_C, 0);
}
static void chapter_step(int d)   // previous / next entry in the table of contents
{
	View v = cur;
	if (d > 0) {
		for (int i = 0; i < bk->ntoc; i++) { View t = book_toc_view(bk, &bk->toc[i]); if (t.ch > cur.ch || (t.ch == cur.ch && t.pg > cur.pg)) { jump(t, true); return; } if (i > 400) break; }
		if (cur.ch + 1 < bk->nch) { v.ch++; v.pg = v.sub = 0; jump(v, true); }
	} else {
		for (int i = MINI(bk->ntoc, 400) - 1; i >= 0; i--) { View t = book_toc_view(bk, &bk->toc[i]); if (t.ch < cur.ch || (t.ch == cur.ch && t.pg < cur.pg)) { jump(t, true); return; } }
		v.pg = v.sub = 0; if (!cur.pg && cur.ch) v.ch--;
		jump(v, true);
	}
}
static void go_back(int a) { if (nhist) { View v = hist[--nhist]; jump(v, false); scr = SC_READ; } }
static void to_sheet(int a);
static void clear_query(int a) { query[0] = 0; page_gen++; scr = SC_READ; redraw(RF_TEXT); }

static void draw_menu(void)
{
	static const struct { Icon ic; const char *t; } bt[] = { { IC_LIST, "Contents" }, { IC_TEXT, "Text" }, { IC_SUN, "Light" }, { IC_GEAR, "Settings" } };
	char t[80], s[100]; const char *of;
	const int m = 48, h = PANEL_H2, y = C.h - 36 - h, x = m + 48, w = C.w - 2 * x;
	draw_page();
	zone(0, 0, C.w, C.h, back_to_page, 0);
	int pw = 236, px = C.w - m - pw;
	draw_fill(0, 0, C.w, 24 + 104 + 24, 255); zone(0, 0, C.w, 152, nothing, 0);
	round_btn(IC_CLOSE, m + 52, 76, close_book, 0);
	draw_text(m + 140, 91, px - m - 180, cur_lib ? cur_lib->title : "", 40, true, AL_C, 0);
	draw_round(px, 24, pw, 104, 52, 255, G(187, EDGE));
	icon_btn(IC_SEARCH, px + 64, 76, open_keys, 0); icon_btn(mark_index() >= 0 ? IC_MARKED : IC_MARK, px + pw - 64, 76, toggle_mark, 0);
	int n = !!nhist + !!query[0];
	draw_fill(0, y - 20 - (n ? 108 : 0), C.w, C.h, 255); zone(0, y - 20 - (n ? 108 : 0), C.w, C.h, nothing, 0);
	if (n) {   // above the rest, so that the icons never move
		int bx = m, bw = (C.w - 2 * m - 28 * (n - 1)) / n;
		if (nhist) { snprintf(s, sizeof s, "Return to %s", where(hist[nhist - 1], t, sizeof t)); button(bx, y - 104, bw, 84, s, false, go_back, 0); bx += bw + 28; }
		if (query[0]) button(bx, y - 104, bw, 84, "Clear Search Marks", false, clear_query, 0);
	}
	draw_round(m, y, C.w - 2 * m, h, 64, 255, G(187, EDGE));
	View v = scrub >= 0 ? scrub_v : cur;
	if (scrub >= 0) draw_peek();
	icon_btn(IC_LEFT, x + 4, y + 68, chapter_step, -1); icon_btn(IC_RIGHT, x + w - 4, y + 68, chapter_step, 1);
	slider(x + 88, y + 68, w - 176, scrub >= 0 ? scrub : book_progress(bk, cur), do_scrub);
	const char *sec = scrub >= 0 ? NULL : book_section(bk, v);
	int k = draw_text(x, y + 156, 420, where(v, t, sizeof t), 32, true, AL_L, 0), left = chapter_left(&of);
	if (left < 1) snprintf(s, sizeof s, "Last page of %s", of); else snprintf(s, sizeof s, "%d page%s left in %s", left, left == 1 ? "" : "s", of);
	int r = scrub >= 0 ? 0 : draw_text(x + w - 460, y + 156, 460, s, 32, false, AL_R, DIM);
	if (sec && w - k - r > 260) draw_text(x + k + 30, y + 156, w - k - r - 60, sec, 32, false, AL_C, DIM);
	int bw = w / 4, by = y + 206;
	void (*fn[4])(int) = { open_list, to_sheet, open_light, open_settings }; const int arg[4] = { SC_TOC, 0, 0, 0 };
	for (int i = 0; i < 4; i++) {
		draw_icon(bt[i].ic, x + i * bw + bw / 2, by + 40, 62, 0);
		draw_text(x + i * bw, by + 118, bw, i == 1 && !bk->reflow ? "Page" : bt[i].t, 29, false, AL_C, 0);
		zone(x + i * bw, by - 20, bw, 178, fn[i], arg[i]);
	}
}

// ---------------------------------------------------------------- footnotes, shown over the page
static uint8_t *note_px; static int note_w, note_h; static View note_to; static bool note_more;
static bool open_note(int x, int y)
{
	Strip s[2];
	int maxh = C.h * 6 / 10 - 190, n = book_note_at(bk, cur, x, y, maxh, s, &note_to, &note_more), h = 0;
	if (!n) return false;
	free(note_px); note_px = malloc((size_t)C.w * maxh);
	if (!note_px) return false;
	for (int i = 0; i < n; i++) {
		uint8_t *px = page_px(s[i].v); int k = MINI(s[i].y1 - s[i].y0, maxh - h);
		if (!px || k <= 0) break;
		memcpy(note_px + (size_t)h * C.w, px + (size_t)s[i].y0 * C.w, (size_t)k * C.w); h += k;
	}
	if (!h) return false;
	note_w = C.w; note_h = h; scr = SC_NOTE; redraw(RF_TEXT);
	return true;
}
static void note_go(int a) { scr = SC_READ; jump(note_to, true); }
static void draw_note(void)
{
	int h = note_h + 190, y = C.h - h, bw = (C.w - 150) / 2;
	draw_page();
	zone(0, 0, C.w, y, back_to_page, 0);
	draw_round(0, y - 30, C.w, h + 120, 60, 255, G(187, EDGE)); zone(0, y - 30, C.w, h + 30, nothing, 0);
	if (note_w == C.w) draw_image(note_px, note_w, note_h, 0, y + 34);
	button(60, C.h - 124, bw, 90, note_more ? "Read On There" : "Go to the Note", false, note_go, 0);
	button(90 + bw, C.h - 124, bw, 90, "Close", false, back_to_page, 0);
}

// ---------------------------------------------------------------- settings rows
static const char *const n_onoff[] = { "Off", "On" };
static const char *const n_align[] = { "Book", "Justified", "Left" };
static const char *const n_para[] = { "Book", "Indented", "Spaced" };
static const char *const n_weight[] = { "Light", "Normal", "Medium", "Heavy", "Bold" };
static const char *const n_fit[] = { "Page", "Width", "150%", "200%", "300%" };
static const char *const n_dir[] = { "Left to Right", "Right to Left" };
static const char *const n_refresh[] = { "Fast", "Balanced", "Crisp" };
static const char *const n_ghost[] = { "When Needed", "Every Screen", "Never" };
static const int v_ghost[] = { 1, 2, 0 };
static const char *const n_every[] = { "Never", "Every 5 Pages", "Every 10 Pages", "Every 20 Pages", "Every 50 Pages", "Every Page" };
static const int v_every[] = { 0, 5, 10, 20, 50, 1 };
static const char *const n_foot[] = { "Nothing", "Page Number", "Pages Left in Chapter", "Time Left in Chapter", "Pages Left in Book", "Time Left in Book", "Percent Read", "Chapter Name", "Book Title", "Clock", "Battery", "Clock and Battery" };
static const int v_foot[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
static const char *const n_rot[] = { "Portrait", "Landscape", "Portrait, Flipped", "Landscape, Flipped", "Auto, Portrait Only", "Auto, All Directions" };
static const char *const n_tap[] = { "Next Page", "Previous Page", "Menu", "Light", "Contents", "Bookmark", "Nothing" };
static const char *const n_sleep[] = { "Never", "2 minutes", "5 minutes", "10 minutes", "20 minutes", "60 minutes" };
static const int v_sleep[] = { 0, 2, 5, 10, 20, 60 };
static const char *const n_screen[] = { "Dashboard", "Cover" };
static const char *const n_off[] = { "Never", "12 hours", "1 day", "2 days", "7 days" };
static const int v_off[] = { 0, 12, 24, 48, 168 };
static const char *const n_own[] = { "All Books", "This Book" };
#define SEG(list) .names = list, .n = LEN(list)
static void more_open(int on);
static const Row r_text[] = {
	{ "Margins", &S.margin, 1, 0, 16, .fx = E_LAYOUT, .unit = "mm" },
	{ "Line Spacing", &S.line_height, 5, 100, 220, .fx = E_LAYOUT, .unit = "c" },
	{ "Weight", &S.weight, 1, 0, 4, SEG(n_weight), .fx = E_PAGE, .unit = "s" },
	{ "More", .fn = more_open, .arg = 1 },
};
static const Row r_more[] = {
	{ "Top and Bottom", &S.margin_v, 1, 0, 16, .fx = E_LAYOUT, .unit = "mm" },
	{ "Alignment", &S.align, SEG(n_align), .fx = E_LAYOUT },
	{ "Paragraphs", &S.para_gap, SEG(n_para), .fx = E_LAYOUT },
	{ "Hyphenation", &S.hyphens, SEG(n_onoff), .fx = E_LAYOUT },
	{ "Book's Own Styles", &S.book_css, SEG(n_onoff), .fx = E_LAYOUT },
};
static const Row r_fixed[] = {
	{ "Zoom", &S.fit, SEG(n_fit), .fx = E_PAGE },
	{ "Trim Margins", &S.crop, SEG(n_onoff), .fx = E_PAGE },
	{ "Weight", &S.weight, 1, 0, 4, SEG(n_weight), .fx = E_PAGE, .unit = "s" },
	{ "Direction", &S.rtl, SEG(n_dir), .fx = E_PAGE },
	{ "Rotation", &S.rotation, 1, 0, 5, SEG(n_rot), .fx = E_ROT, .unit = "s" },
};
static const char *const n_open[] = { "Book", "Sleep Screen" };
static const char *const n_auto[] = { "Off", "Warmth", "Both" };
static const char *const n_bed[] = { "20:00", "21:00", "22:00", "23:00", "00:00", "01:00", "02:00" };
static const int v_bed[] = { 20, 21, 22, 23, 24, 25, 26 };
static const Row *act_rows;

static void changed(const Row *r)
{
	Refresh m = RF_UI;
	switch (r->fx) {
	case E_LAYOUT: relayout(); m = RF_TEXT; break;
	case E_PAGE: page_gen++; if (bk) cur.sub = 0; m = RF_TEXT; break;
	case E_LIGHT: if (r->v == &S.auto_light && S.auto_light && S.warmth < 5) S.warmth = 7;   // the slider now sets the night value
		apply_light(); break;
	case E_ROT: set_rotation(); relayout(); m = RF_FULL; break;
	case E_OWN:
		if (!bk) { own_ix = 0; break; }
		if (own_ix) { look_get(&look_base); if (st.has_look) look_set(&st.look); else look_get(&st.look); }   // what it had before, if anything
		else { look_get(&st.look); look_set(&look_base); }
		look_own = st.own = own_ix; st.has_look = true;
		relayout(); m = RF_TEXT; break;
	default: break;
	}
	if (r->v == &S.night || r->v == &S.plain) m = RF_FULL;
	if (bk && (look_own || r->fx == E_OWN)) save_at = now_ms() + 3000;
	redraw(m);
}
static void own_set(int v) { if (v == own_ix) return; own_ix = v; changed(&(Row){ .fx = E_OWN }); }
static void row_seg(int a) { const Row *r = &act_rows[a >> 8]; if (*r->v == (a & 255)) return; *r->v = a & 255; changed(r); }
// The list of fonts, each shown with words from the page being read, in the size in use.
static int fonts_per(void) { return MAXI(1, (C.h - 165 - 100) / 230); }
static void open_fonts(int a)
{
	int i;
	for (i = fonts_count() - 1; i >= 0 && strcmp(fonts_name(i), S.font); i--);
	list_page = (i + 1) / fonts_per(); scr = SC_FONTS; redraw(RF_UI);
}
static void fonts_back(int a) { scr = SC_SHEET; redraw(RF_TEXT); }
static void font_use(int i);
static void pick_font(int k) { scr = SC_SHEET; redraw(RF_TEXT); font_use(k - 1); }
static void font_use(int i)   // -1 is the book's own font, which has no name
{
	if (!strcmp(S.font, fonts_name(i))) return;
	snprintf(S.font, sizeof S.font, "%s", fonts_name(i));
	changed(&(Row){ .fx = E_LAYOUT });
}
static void draw_fonts(void)
{
	const int rh = 230, size = CLAMPI((int)(S.font_size * 300 / 720.f), 32, 50);
	const char *s = anchor.text, *dot = strstr(s, ". "); char say[120];
	if (*s >= 'a' && *s <= 'z') { if (dot && strlen(dot) > 42) s = dot + 2; else if (strchr(s, ' ')) s = strchr(s, ' ') + 1; }   // the page may begin in the middle of a word
	snprintf(say, sizeof say, "%s", s);
	if (strlen(say) > 30 && strrchr(say, ' ')) strcpy(strrchr(say, ' '), "\xe2\x80\xa6"); else strcpy(say, "The quick brown fox jumps over the lazy dog, 1234567890.");
	header("Font", fonts_back);
	list_count = fonts_count() + 1; list_per = fonts_per();
	pager(C.h - 45);
	for (int i = 0; i < list_per && list_page * list_per + i < list_count; i++) {
		int k = list_page * list_per + i, y = 165 + i * rh; bool on = !strcmp(S.font, fonts_name(k - 1));
		fz_font *f = fonts_open(k - 1);
		draw_with(f);
		draw_text(M, y + 56, C.w - 240, k ? fonts_name(k - 1) : "Book's Own", 46, true, AL_L, 0);
		if (k) draw_text_wrap(M, y + 118, C.w - 2 * M, 2, say, size, false, AL_L, 50, 62);
		else draw_text_wrap(M, y + 118, C.w - 2 * M, 2, "The font chosen by the publisher, if the book has one.", 36, false, AL_L, 50, 62);
		draw_with(NULL); fz_drop_font(ctx, f);
		if (on) draw_icon(IC_CHECK, C.w - 90, y + 44, 54, 0);
		draw_fill(M, y + rh - 1, C.w - 2 * M, 1, HAIR);
		zone(0, y, C.w, rh, pick_font, k);
	}
}
static void row_step(int a)
{
	const Row *r = &act_rows[a >> 1];
	int d = a & 1 ? 1 : -1, old = *r->v;
	*r->v = r->v == &S.rotation ? (*r->v + d + 6) % 6 : CLAMPI(*r->v + d * r->step, r->lo, r->hi);
	if (*r->v != old) changed(r);
}
static void step_btn(Icon ic, int cx, int cy, void (*fn)(int), int arg) { box(cx - 37, cy - 37, 74, 74, 37, 238); draw_icon(ic, cx, cy, 40, 0); zone(cx - 65, cy - 46, 130, 92, fn, arg); }
static int draw_rows(const Row *rows, int n, int x, int y, int w, int rh)   // settings changed on the spot, in a box
{
	act_rows = rows;
	const int right = x + w - 32, ctl = MINI(620, w - 400);
	card(x, y, w, n * rh, 44);
	for (int i = 0; i < n; i++, y += rh) {
		const Row *r = &rows[i]; int cy = y + rh / 2; char t[80];
		draw_text(x + 40, cy + 13, w - ctl - 80, r->label, 36, false, AL_L, 0);
		if (i) draw_fill(x + 40, y, w - 40, 1, HAIR);
		if (r->fn) { draw_icon(IC_RIGHT, right - 20, cy, 40, 0); zone(x, y, w, rh, r->fn, r->arg); continue; }
		if (r->names == n_onoff) { toggle(right - 104, cy - 31, *r->v); zone(x, y, w, rh, row_seg, i << 8 | !*r->v); continue; }
		if (r->names && !r->unit) { segments(right - ctl, cy - 35, ctl, 70, r->names, r->n, *r->v, row_seg, i << 8); continue; }
		if (!strcmp(r->unit, "s")) snprintf(t, sizeof t, "%s", r->names[*r->v]);
		else if (!strcmp(r->unit, "c")) snprintf(t, sizeof t, "%.2f", *r->v / 100.f);
		else snprintf(t, sizeof t, "%d mm", *r->v);
		bool cyc = r->v == &S.rotation; int l = right - (cyc ? 520 : 400);
		step_btn(cyc ? IC_LEFT : IC_MINUS, l + 37, cy, row_step, i << 1); step_btn(cyc ? IC_RIGHT : IC_PLUS, right - 37, cy, row_step, i << 1 | 1);
		draw_text(l + 80, cy + 13, right - l - 160, t, 36, true, AL_C, 0);
	}
	return y;
}
static bool sheet_more;
static void to_sheet(int a) { sheet_more = false; scr = SC_SHEET; redraw(RF_TEXT); }
static void more_open(int on) { sheet_more = on; redraw(RF_UI); }
static void sheet_close(int a) { if (bk) { settings_save(); apply_light(); back_to_page(0); } else back_to_settings(0); }
static int sheet(int h, const char *t, void (*back)(int))   // a panel over the lower part of the page
{
	int y = C.h - h;
	zone(0, 0, C.w, C.h, sheet_close, 0);
	pg = G(238, 255); draw_round(0, y, C.w, h + 120, 60, pg, G(187, EDGE)); zone(0, y, C.w, h, nothing, 0);
	draw_round(C.w / 2 - 50, y + 20, 100, 8, 4, G(170, 0), -1);
	if (back) { icon_btn(IC_LEFT, M + 16, y + 92, back, 0); draw_text(M + 60, y + 110, 700, t, 52, true, AL_L, 0); } else draw_text(M, y + 110, 700, t, 52, true, AL_L, 0);
	box(C.w - M - 76, y + 54, 76, 76, 38, 221); draw_icon(IC_CLOSE, C.w - M - 38, y + 92, 42, 0); zone(C.w - M - 110, y + 30, 150, 124, sheet_close, 0);
	return y + 158;
}
static void size_step(int d) { int v = CLAMPI(S.font_size + 5 * d, 60, 320); if (v == S.font_size) return; S.font_size = v; changed(&(Row){ .fx = E_LAYOUT }); }
static void draw_size(int x, int y, int w)
{
	enum { N = 13 }; char t[16]; const int h = 116, a = x + 130, in = w - 260, g = 12, bw = (in - (N - 1) * g) / N;
	card(x, y, w, h, 44);
	draw_text(x, y + 72, 120, "A", 38, true, AL_C, 0); draw_text(x + w - 120, y + 80, 120, "A", 64, true, AL_C, 0);
	for (int i = 0; i < N; i++) { bool on = S.font_size >= 60 + i * 20; if (on) draw_round(a + i * (bw + g), y + 34, bw, 14, 7, 0, -1); else box(a + i * (bw + g), y + 34, bw, 14, 7, 221); }
	snprintf(t, sizeof t, "%.1f pt", S.font_size / 10.f); draw_text(a, y + 92, in, t, 30, true, AL_C, 0);
	zone(x, y, w / 2, h, size_step, -1); zone(x + w / 2, y, w - w / 2, h, size_step, 1);
}
static void draw_font_cards(int x, int y, int w)   // four fonts, and the way to all of them
{
	int n = fonts_count(), at, g = 20, cw = (w - 4 * g) / 5, k = 0;
	for (at = n - 1; at >= 0 && strcmp(fonts_name(at), S.font); at--);
	for (int i = at > 3 || at < 0 ? -1 : 0; k < 4 && i < n; i++) {   // the one in use is always there
		int f = i < 0 ? at : i, cx = x + k++ * (cw + g); bool on = f == at;
		if (on) draw_round(cx, y, cw, 176, 40, 0, -1); else card(cx, y, cw, 176, 40);
		if (on) draw_round(cx + 6, y + 6, cw - 12, 164, 34, 255, -1);
		fz_font *ff = fonts_open(f); draw_with(ff); draw_text(cx, y + 100, cw, "Aa", 80, false, AL_C, 0); draw_with(NULL); fz_drop_font(ctx, ff);
		draw_text(cx + 14, y + 148, cw - 28, f < 0 ? "Book's Own" : fonts_name(f), 26, on, AL_C, 0);
		zone(cx, y, cw, 176, font_use, f);
	}
	int cx = x + 4 * (cw + g); card(cx, y, cw, 176, 40); draw_icon(IC_RIGHT, cx + cw / 2, y + 72, 60, 0); draw_text(cx, y + 148, cw, "All Fonts", 26, false, AL_C, 0); zone(cx, y, cw, 176, open_fonts, 0);
}
static void draw_sample(void)   // no book is open: show what the settings do
{
	pg = 255;
	static const char *s = "Call me Ishmael. Some years ago \xe2\x80\x94 never mind how long precisely \xe2\x80\x94 having little or no money in my purse, and nothing particular to interest me on shore, I thought I would sail about a little and see the watery part of the world. It is a way I have of driving off the spleen and regulating the circulation. Whenever I find myself growing grim about the mouth; whenever it is a damp, drizzly November in my soul, I account it high time to get to sea as soon as I can.";
	int px = S.font_size * DPI / 720, m = MAXI(24, S.margin * DPI * 10 / 254), lh = px * S.line_height / 100, i;
	draw_fill(0, 0, C.w, C.h, 255);
	for (i = fonts_count() - 1; i >= 0 && strcmp(fonts_name(i), S.font); i--);
	fz_font *f = fonts_open(i); draw_with(f);
	draw_text_wrap(m, 60 + px, C.w - 2 * m, 1 + C.h / lh, s, px, S.weight >= 4, AL_L, 0, lh);
	draw_with(NULL); fz_drop_font(ctx, f);
}
static void draw_text_sheet(void)
{
	const bool wide = C.w > C.h, flow = !bk || bk->reflow; const int w = C.w - 2 * M, rh = 100; int y;
	if (bk) draw_page(); else draw_sample();
	if (flow && sheet_more) { y = sheet(158 + LEN(r_more) * rh + 40, "More", more_open); draw_rows(r_more, LEN(r_more), M, y, w, rh); return; }
	int own = bk ? 100 : 0;
	if (!flow) {
		y = sheet(158 + own + LEN(r_fixed) * rh + 40, "Page", NULL);
		segments(M, y, w, 76, n_own, 2, own_ix, own_set, 0); draw_rows(r_fixed, LEN(r_fixed), M, y + own, w, rh); return;
	}
	int lw = wide ? (w - 40) / 2 : w, x = wide ? M + lw + 40 : M;
	y = sheet(158 + own + 140 + 176 + (wide ? 52 + 40 : 24 + 4 * rh + 40), "Text", NULL);
	if (own) segments(M, y, w, 76, n_own, 2, own_ix, own_set, 0);
	y += own; draw_size(M, y, lw); draw_font_cards(M, y + 140, lw);
	if (!wide) y += 140 + 176 + 24;
	draw_rows(r_text, LEN(r_text), x, y, lw, wide ? 92 : rh);
}
static void do_sleep(const char *why);
static void sleep_now(int a) { do_sleep("menu"); }
static void leave2(int a) { running = false; exit_code = 0; }
static void leave(int a) { ask("Leave Glide and return to Kobo's own software?", "Leave", leave2, 0); }
static void off2(int a);
static void power_off(int a) { ask("Turn your Kobo off?", "Turn Off", off2, 0); }
// Tap areas: three rows of three.  The top edge and a swipe up always open the menu, so nobody can lock themselves out.
static const int tap_sets[3][9] = { { 1, 0, 0, 1, 2, 0, 1, 0, 0 }, { 0, 0, 0, 0, 2, 0, 0, 0, 0 }, { 0, 0, 1, 0, 2, 1, 0, 0, 1 } };
static const char *const n_taps[] = { "Standard", "One Hand", "Mirrored", "Custom" };
static int tap_now(void) { int i = 0; while (i < 3 && memcmp(S.tap, tap_sets[i], sizeof S.tap)) i++; return i; }
static void tap_set(int i) { memcpy(S.tap, tap_sets[i], sizeof S.tap); redraw(RF_UI); }
static void tap_cycle(int i) { S.tap[i] = (S.tap[i] + 1) % LEN(n_tap); redraw(RF_UI); }
static void draw_taps(void)
{
	header("Tap Areas", back_to_settings);
	int gy = 420, gh = C.h - gy - 60;
	segments(M, 190, C.w - 2 * M, 84, n_taps, 3, tap_now(), tap_set, 0);
	draw_text_wrap(M, 338, C.w - 2 * M, 2, "Tap an area to change what it does on a page. The top edge always opens the menu.", 32, false, AL_L, 60, 44);
	int gw = C.w - 2 * M;
	card(M, gy, gw, gh, 44);
	for (int i = 0; i < 9; i++) {
		static const float ry[] = { 0, 0.25f, 0.75f, 1 };
		int x0 = M + gw * (i % 3) / 3, x1 = M + gw * (i % 3 + 1) / 3, y0 = gy + gh * ry[i / 3], y1 = gy + gh * ry[i / 3 + 1];
		if (i % 3) draw_fill(x0, y0, 1, y1 - y0, HAIR);
		if (i > 2) draw_fill(x0, y0, x1 - x0, 1, HAIR);
		draw_text(x0 + 10, (y0 + y1) / 2 + 12, x1 - x0 - 20, n_tap[S.tap[i]], 34, S.tap[i] == 2, AL_C, 0);
		zone(x0, y0, x1 - x0, y1 - y0, tap_cycle, i);
	}
}
// ---------------------------------------------------------------- settings
static void open_sub(int i); static void open_screen(int s); static void open_goals(int a);
enum { SUB_LIGHT, SUB_TURN, SUB_SLEEP, SUB_FOOT };
static int sub;
static const Row r_s1[] = { { "Display", .fn = open_sub, .arg = SUB_LIGHT, .ic = IC_SUN }, { "Night Mode", &S.night, SEG(n_onoff), .ic = IC_MOON } };
static const Row r_s2[] = {
	{ "Goals", .fn = open_goals, .ic = IC_GOAL }, { "Text", .fn = to_sheet, .ic = IC_PAGE }, { "Page Turns", .fn = open_sub, .arg = SUB_TURN, .ic = IC_ZAP }, { "Footer", .fn = open_sub, .arg = SUB_FOOT, .ic = IC_FOOT },
	{ "Tap Areas", .fn = open_screen, .arg = SC_TAPS, .ic = IC_GRID }, { "Swap Page Buttons", &S.swap_buttons, SEG(n_onoff), .ic = IC_BTN }, { "Rotation", &S.rotation, SEG(n_rot), .fx = E_ROT, .ic = IC_TURN },
};
static const Row r_s3[] = { { "Sleep", .fn = open_sub, .arg = SUB_SLEEP, .ic = IC_CLOCK }, { "Battery", .fn = open_bat, .ic = IC_BAT } };
static const Row r_light[] = { { "Auto Light", &S.auto_light, SEG(n_auto), .fx = E_LIGHT, .ic = IC_CLOCK }, { "Bedtime", &S.bedtime, SEG(n_bed), .vals = v_bed, .fx = E_LIGHT, .ic = IC_MOON }, { "White Background", &S.plain, SEG(n_onoff), .ic = IC_COVER } };
static const Row r_turn[] = { { "Page Turns", &S.refresh, SEG(n_refresh), .ic = IC_ZAP }, { "Full Refresh", &S.full_every, SEG(n_every), .vals = v_every, .ic = IC_PAGE }, { "Refresh at New Chapter", &S.full_chapter, SEG(n_onoff), .ic = IC_LIST }, { "Black Blink", &S.deghost, SEG(n_ghost), .vals = v_ghost, .ic = IC_GRID } };
static const Row r_sleep[] = {
	{ "Sleep After", &S.sleep_min, SEG(n_sleep), .vals = v_sleep, .ic = IC_CLOCK }, { "Power Off After", &S.poweroff_h, SEG(n_off), .vals = v_off, .ic = IC_POWER }, { "Sleep with Cover", &S.sleep_cover, SEG(n_onoff), .ic = IC_COVER },
	{ "Opening the Cover Shows", &S.cover_open, SEG(n_open), .ic = IC_BOOK }, { "Sleep Screen", &S.sleep_screen, SEG(n_screen), .ic = IC_MOON },
};
static const Row r_foot[] = {
	{ "Footer", &S.footer, SEG(n_onoff), .fx = E_LAYOUT, .ic = IC_FOOT },
	{ "Left", &S.foot[0], SEG(n_foot), .vals = v_foot, .ic = IC_LEFT }, { "Middle", &S.foot[1], SEG(n_foot), .vals = v_foot, .ic = IC_MINUS }, { "Right", &S.foot[2], SEG(n_foot), .vals = v_foot, .ic = IC_RIGHT },
};
static const Row c_night = { "Night", &S.night, SEG(n_onoff), .ic = IC_MOON }, c_auto = { "Auto Light", &S.auto_light, SEG(n_auto), .fx = E_LIGHT, .ic = IC_CLOCK }, c_cover = { "Cover Sleep", &S.sleep_cover, SEG(n_onoff), .ic = IC_COVER };

static const Row *pick_row; static Screen pick_from;
static int row_at(const Row *r) { for (int i = 0; i < r->n; i++) if ((r->vals ? r->vals[i] : i) == *r->v) return i; return 0; }
static void row_use(const Row *r, int i) { int v = r->vals ? r->vals[i] : i; if (v != *r->v) { *r->v = v; changed(r); } }
static void row_next(const Row *r) { row_use(r, (row_at(r) + 1) % r->n); }
static void row_tap(const Row *r)   // a switch, something to open, or a list to pick from
{
	if (r->fn) { r->fn(r->arg); return; }
	if (r->names == n_onoff) { row_next(r); return; }
	pick_row = r; pick_from = scr; scr = SC_PICK; redraw(RF_TEXT);
}
static const Row *grp[40]; static int ngrp;   // the lines on screen
static void grp_tap(int i) { if (i < ngrp) row_tap(grp[i]); }
static void grp_next(int i) { if (i < ngrp) row_next(grp[i]); }
static int grp_add(const Row *r) { if (ngrp < LEN(grp)) grp[ngrp++] = r; return ngrp - 1; }
static const char *row_say(const Row *r, char *t, size_t n)   // what stands at the right
{
	if (r->say) return r->say;
	t[0] = 0;
	if (r->v) return r->names[row_at(r)];
	if (r->fn == open_sub) {
		if (r->arg == SUB_LIGHT) { if (S.light_on) snprintf(t, n, "%d%%", S.brightness); else snprintf(t, n, "Off"); }
		else if (r->arg == SUB_TURN) return n_refresh[S.refresh];
		else if (r->arg == SUB_SLEEP) return n_sleep[row_at(&r_sleep[0])];
		else return n_onoff[S.footer];
	} else if (r->fn == to_sheet) return S.font[0] ? S.font : "Book's Own";
	else if (r->fn == open_goals) { if (S.goal_min) snprintf(t, n, "%d min a day", S.goal_min); }
	else if (r->fn == open_screen) return n_taps[tap_now()];
	else if (r->fn == open_bat) { int p = plat_battery(NULL); if (p >= 0) snprintf(t, n, "%d%%", p); }
	return t;
}
static int group(const Row *rows, int n, int x, int y, int w, int rh)   // returns the y below it
{
	card(x, y, w, n * rh, 44);
	for (int i = 0; i < n; i++, y += rh) {
		const Row *r = &rows[i]; int cy = y + rh / 2, lw = text_width(r->label, 36, false); char t[40];
		if (i) draw_fill(x + 124, y, w - 124, 1, HAIR);
		draw_round(x + 32, cy - 32, 64, 64, 17, 0, -1); draw_icon(r->ic, x + 64, cy, 42, 255);
		draw_text(x + 124, cy + 13, w - 160, r->label, 36, false, AL_L, 0);
		if (r->names == n_onoff) toggle(x + w - 32 - 104, cy - 31, *r->v);
		else { draw_text(x + 140 + lw, cy + 13, w - 140 - lw - 84, row_say(r, t, sizeof t), 34, false, AL_R, DIM); draw_icon(IC_RIGHT, x + w - 48, cy, 36, DIM); }
		zone(x, y, w, rh, grp_tap, grp_add(r));
	}
	return y;
}
static void open_sub(int i) { sub = i; scr = SC_SUB; redraw(RF_TEXT); }
static void open_screen(int s) { scr = s; redraw(RF_TEXT); }
static void draw_settings(void)
{
	const bool wide = C.w > C.h; int rh = 104, w = C.w - 2 * M, y = TOP;
	tab_head("Settings"); ngrp = 0;
	if (wide) { w = (w - GAP) / 2; rh = 112; group(r_s2, LEN(r_s2), M + w + GAP, y, w, rh); y = group(r_s1, LEN(r_s1), M, y, w, rh) + GAP; group(r_s3, LEN(r_s3), M, y, w, rh); }
	else { y = group(r_s1, LEN(r_s1), M, y, w, rh) + GAP; y = group(r_s2, LEN(r_s2), M, y, w, rh) + GAP; group(r_s3, LEN(r_s3), M, y, w, rh); }
	if (bk) button((C.w - 560) / 2, bar_top() + 20, 560, 100, "Back to the Book", true, close_settings, 0); else tabs_bar(SC_SETTINGS);
}
static void set_bright(int k)   // all the way down is off.  The chosen value is shown as is; automatic light takes over again when the screen closes
{
	S.light_on = k >= 10; if (S.light_on) S.brightness = CLAMPI(k / 10, 1, 100);
	plat_light(S.light_on ? S.brightness : 0, S.warmth); redraw(RF_UI);
}
static void set_warm(int k) { S.warmth = CLAMPI((k + 50) / 100, 0, 10); plat_light(S.light_on ? S.brightness : 0, S.warmth); redraw(RF_UI); }
static void light_say(char *b, char *w, size_t n)
{
	if (S.light_on) snprintf(b, n, "%d%%", S.brightness); else snprintf(b, n, "Off");
	snprintf(w, n, "%d", S.warmth);
}
static void draw_sub(void)
{
	static const char *const nm[] = { "Display", "Page Turns", "Sleep", "Footer" };
	static const struct { const Row *r; int n; const char *hint; } list[] = {
		{ r_light, LEN(r_light), "Auto Light warms the screen in the three hours before bedtime. Both also dims it. Warmth is then the evening value. White Background is quick and smooth. Without it menus have softer greys, but changing screens takes longer." },
		{ r_turn, LEN(r_turn), "Fast turns pages quickest. Crisp leaves the least behind. A full refresh blinks once and clears the screen. Black Blink clears traces outside the book: the screen turns black before the next one." },
		{ r_sleep, LEN(r_sleep), "Asleep, the battery lasts for weeks. Powered off, it uses nothing, but starting takes longer." },
		{ r_foot, LEN(r_foot), "PDF and comic pages use the whole screen and have no footer." } };
	int y = 190, w = C.w - 2 * M; char a[16], b[16];
	header(nm[sub], back_to_settings); ngrp = 0;
	if (sub == SUB_LIGHT) {
		light_say(a, b, sizeof a);
		card(M, y, w, 260, 44); draw_fill(M + 124, y + 130, w - 124, 1, HAIR);
		for (int i = 0; i < 2; i++) { int cy = y + 65 + i * 130; draw_icon(i ? IC_DROP : IC_SUN, M + 64, cy, 56, 0); slider(M + 160, cy, w - 340, i ? S.warmth / 10.f : S.light_on ? S.brightness / 100.f : 0, i ? set_warm : set_bright); draw_text(M + w - 150, cy + 13, 114, i ? b : a, 36, true, AL_R, 0); }
		y += 260 + GAP;
	}
	y = group(list[sub].r, list[sub].n, M, y, w, 112);
	draw_text_wrap(M + 32, y + 66, w - 64, 3, list[sub].hint, 32, false, AL_L, DIM, 46);
	if (sub == SUB_FOOT && bk && bk->reflow && S.footer) draw_footer();
}
static void pick_back(int a) { scr = pick_from; redraw(RF_TEXT); }
static void pick_use(int i) { scr = pick_from; redraw(RF_TEXT); row_use(pick_row, i); }
static void draw_pick(void)
{
	int rh = MINI(112, (C.h - 230) / pick_row->n), at = row_at(pick_row), y = 190, w = C.w - 2 * M;
	header(pick_row->label, pick_back);
	card(M, y, w, rh * pick_row->n, 44);
	for (int i = 0; i < pick_row->n; i++, y += rh) {
		if (i) draw_fill(M + 40, y, w - 40, 1, HAIR);
		draw_text(M + 40, y + rh / 2 + 13, w - 160, pick_row->names[i], 36, i == at, AL_L, 0);
		if (i == at) draw_icon(IC_CHECK, M + w - 64, y + rh / 2, 50, 0);
		zone(M, y, w, rh, pick_use, i);
	}
}

// ---------------------------------------------------------------- control centre: light, and what is changed most
static void round_toggle(const Row *r, int cx, int y, int w, void (*fn)(int))
{
	bool on = r->v != &S.rotation && *r->v; char t[40]; const char *s = row_say(r, t, sizeof t);
	if (on) draw_round(cx - 66, y, 132, 132, 66, 0, -1); else box(cx - 66, y, 132, 132, 66, 238);
	draw_icon(r->ic, cx, y + 66, 60, on ? 255 : 0);
	draw_text(cx - w / 2, y + 176, w, r->label, 30, true, AL_C, 0); draw_text(cx - w / 2, y + 212, w, s, 27, false, AL_C, DIM);
	zone(cx - w / 2, y - 10, w, 240, fn, grp_add(r));
}
static void tall_slider(int x, int y, int w, int h, Icon ic, const char *name, const char *v, float f, void (*fn)(int))
{
	const int r = 64, from = y + h - (int)(h * fz_clamp(f, 0, 1));
	draw_round(x, y, w, h, r, 255, -1);
	if (!S.plain) draw_level(x, y, w, h, r, from, 153);
	draw_text(x, y + 72, w, v, 44, true, AL_C, 0);
	draw_icon(ic, x + w / 2, y + h - 110, 68, 0); draw_text(x, y + h - 34, w, name, 28, false, AL_C, 0);
	if (S.plain) { draw_level(x, y, w, h, r, from, -1); draw_round(x, y, w, h, r, -1, EDGE); }
	zone(x, y - 40, w, h + 80, fn, 0); zones[nz - 1].slider = 2;
}
static void round_act(Icon ic, const char *t, int cx, int y, bool solid, void (*fn)(int))
{
	if (solid) draw_round(cx - 66, y, 132, 132, 66, 0, -1); else box(cx - 66, y, 132, 132, 66, 255);
	draw_icon(ic, cx, y + 66, 58, solid ? 255 : 0);
	draw_text(cx - 130, y + 176, 260, t, 30, false, AL_C, 0); zone(cx - 130, y - 10, 260, 204, fn, 0);
}
static void now_open(int a) { if (bk) close_light(0); if (bk) { scr = SC_READ; return; } LibBook *b = last_book(); if (b) { close_light(0); open_checked(lib_index(b)); } }
static void draw_light(void)
{
	const bool wide = C.w > C.h; char t[120], a[16], b[16]; const int W = C.w - 2 * M, g = 32;
	time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm);
	status(); ngrp = 0;
	strftime(t, sizeof t, "%A", &tm); snprintf(t + strlen(t), 20, " %d ", tm.tm_mday); strftime(t + strlen(t), 40, "%B", &tm);
	draw_text(M, 184, W - 140, t, 60, true, AL_L, 0);
	round_btn(IC_CLOSE, C.w - M - 52, 162, close_light, 0);
	int y = TOP, h = wide ? 540 : 660, tw = 500, sw = wide ? 240 : (W - tw - 2 * g) / 2;
	card(M, y, tw, h, 64);
	static const Row c_rot = { "Rotation", &S.rotation, SEG(n_rot), .fx = E_ROT, .ic = IC_TURN };
	const Row *tg[] = { &c_night, &c_auto, &c_rot, &c_cover };
	for (int i = 0; i < 4; i++) round_toggle(tg[i], M + tw / 4 + 6 + i % 2 * (tw / 2 - 12), y + i / 2 * (h / 2 - 14) + (h / 2 - 206) / 2, tw / 2 - 16, tg[i] == &c_rot ? grp_tap : grp_next);
	light_say(a, b, sizeof a);
	tall_slider(M + tw + g, y, sw, h, IC_SUN, "Brightness", a, S.light_on ? S.brightness / 100.f : 0, set_bright);
	tall_slider(M + tw + 2 * g + sw, y, sw, h, IC_DROP, S.auto_light ? "Evening" : "Warmth", b, S.warmth / 10.f, set_warm);
	int x = M, w = W, ry = y + h + g, rh = 220, bh = 150;
	if (wide) { x = M + tw + 2 * sw + 3 * g; w = C.w - M - x; ry = y; bh = (h - rh - 2 * g) / 2; }
	LibBook *lb = bk ? cur_lib : last_book();
	card(x, ry, w, rh, 44);
	if (lb) {
		draw_cover(lb, x + 32, ry + 24, 122, 172, 255);
		draw_text(x + 190, ry + 76, w - 226, lb->title, 40, true, AL_L, 0);
		if (bk) { char s[80]; foot_text(5, s, sizeof s); where(cur, t, sizeof t); if (!wide && s[0]) snprintf(t + strlen(t), sizeof t - strlen(t), "  \xc2\xb7  %s", s); } else how_far(lb, t, sizeof t);
		draw_text(x + 190, ry + 126, w - 226, t, 31, false, AL_L, DIM); bar(x + 190, ry + 156, w - 226, bk ? book_progress(bk, cur) : lb->progress / 100.f);
		zone(x, ry, w, rh, now_open, 0);
	} else draw_text(x, ry + 122, w, "No book yet", 34, false, AL_C, DIM);
	ry += rh + g;
	static const Row *two[] = { &r_turn[0], &r_sleep[0] };
	for (int i = 0; i < 2; i++) {
		int cw = wide ? w : (w - g) / 2, cx = wide ? x : x + i * (cw + g), cy = wide ? ry + i * (bh + g) : ry; char s[40];
		card(cx, cy, cw, bh, 44); draw_icon(two[i]->ic, cx + 72, cy + bh / 2, 56, 0);
		draw_text(cx + 126, cy + bh / 2 - 8, cw - 150, two[i]->label, 34, true, AL_L, 0); draw_text(cx + 126, cy + bh / 2 + 36, cw - 150, row_say(two[i], s, sizeof s), 31, false, AL_L, DIM);
		zone(cx, cy, cw, bh, grp_next, grp_add(two[i]));
	}
	int cy = wide ? y + h + 70 : ry + bh + 56, k = W / 4;
	round_act(IC_MOON, "Sleep", M + k / 2, cy, false, sleep_now); round_act(IC_POWER, "Power Off", M + k + k / 2, cy, false, power_off);
	round_act(IC_GEAR, "Settings", M + 2 * k + k / 2, cy, false, open_settings); round_act(IC_EXIT, "Exit to Kobo", M + 3 * k + k / 2, cy, true, leave);
}

// ---------------------------------------------------------------- contents, bookmarks, search
static void pick_toc(int i) { View v = book_toc_view(bk, &bk->toc[i]); scr = SC_READ; jump(v, true); }
static void pick_mark(int i) { View v = book_find_mark(bk, &st.marks[i]); scr = SC_READ; jump(v, true); }
static void drop_mark(int i) { renumbered = true; memmove(&st.marks[i], &st.marks[i + 1], (st.nmarks - i - 1) * sizeof(Mark)); st.nmarks--; save_at = now_ms() + 3000; redraw(RF_UI); }
static void list_tab(int i) { open_list(i ? SC_MARKS : SC_TOC); }
static void list_tabs(int on)
{
	static const char *const t[] = { "Contents", "Bookmarks" };
	header("", back_to_page);
	segments((C.w - 600) / 2, 40, 600, 76, t, 2, on, list_tab, 0);
}
static void draw_toc(void)
{
	const int rh = 104;
	static int gen = -1; static Book *of; static int here = -1;
	book_load_toc(bk); list_tabs(0);
	list_count = bk->ntoc; list_per = MAXI(1, (C.h - 170 - 100) / rh);
	if (of != bk || gen != page_gen || list_page < 0) { of = bk; gen = page_gen; }
	const char *sec = book_section(bk, cur); here = -1;
	for (int i = 0; i < bk->ntoc; i++) if (bk->toc[i].title == sec) here = i;
	pager(C.h - 50);
	if (!bk->ntoc) draw_text(0, C.h / 2, C.w, "This book has no table of contents.", 38, false, AL_C, 70);
	for (int i = 0; i < list_per && list_page * list_per + i < bk->ntoc; i++) {
		int k = list_page * list_per + i, y = 165 + i * rh; TocItem *t = &bk->toc[k];
		char pn[16] = "";
		int ind = M + MINI(t->level, 5) * 45;
		if (t->loc.chapter >= 0 && t->loc.page >= 0 && counted) snprintf(pn, sizeof pn, "%d", book_index(bk, (View){ t->loc.chapter, t->loc.page, 0 }) + 1);
		if (k == here) draw_round(24, y + rh / 2 - 9, 18, 18, 9, 0, -1);
		draw_text(ind, y + 66, C.w - ind - 200, t->title, 36, k == here, AL_L, 0);
		draw_text(C.w - 180, y + 66, 180 - M, pn, 32, false, AL_R, 70);
		draw_fill(M, y + rh - 1, C.w - 2 * M, 1, HAIR);
		zone(0, y, C.w, rh, pick_toc, k);
	}
}
static void draw_marks(void)
{
	const int rh = 150; char t[60];
	list_tabs(1);
	list_count = st.nmarks; list_per = MAXI(1, (C.h - 170 - 100) / rh);
	pager(C.h - 50);
	if (!st.nmarks) draw_text_wrap(120, C.h / 2, C.w - 240, 3, "No bookmarks yet. Tap the top right corner of a page to add one.", 38, false, AL_C, 70, 54);
	for (int i = 0; i < list_per && list_page * list_per + i < st.nmarks; i++) {
		int k = list_page * list_per + i, y = 165 + i * rh; Mark *m = &st.marks[k];
		View v = { MINI(m->ch, bk->nch - 1), 0, 0 }; 
		if (bk->pages[v.ch] > 0) v.pg = CLAMPI((int)(m->frac * bk->pages[v.ch] + 0.02f), 0, bk->pages[v.ch] - 1);
		draw_text(M, y + 62, C.w - 260, m->text[0] ? m->text : "Picture", 36, false, AL_L, 0);
		draw_text(M, y + 112, C.w - 260, where(v, t, sizeof t), 30, false, AL_L, 70);
		draw_fill(M, y + rh - 1, C.w - 2 * M, 1, HAIR);
		zone(0, y, C.w - 180, rh, pick_mark, k);
		icon_btn(IC_CLOSE, C.w - 100, y + rh / 2, drop_mark, k);
	}
}

static Hit *hits; static int nhits; static View sview; static bool searching; static int drawn_hits; static int64_t hits_at;
enum { MAX_HITS = 300 };
static void search_start(void) { nhits = 0; drawn_hits = 0; hits_at = now_ms(); sview = (View){ 0 }; searching = true; list_page = 0; }
static void pick_hit(int i) { View v = hits[i].v; scr = SC_READ; searching = false; jump(v, true); }
static void stop_search(int a) { searching = false; scr = SC_READ; redraw(RF_UI); }
static void search_step(void)
{
	nhits += book_search_page(bk, sview, query, hits + nhits, MAX_HITS - nhits);
	sview.sub = 1 << 20;   // whole pages only
	if (sview.pg + 1 < book_pages(bk, sview.ch)) sview = (View){ sview.ch, sview.pg + 1, 0 };
	else if (sview.ch + 1 < bk->nch) sview = (View){ sview.ch + 1, 0, 0 };
	else searching = false;
	if (nhits >= MAX_HITS) searching = false;
	// Show results as soon as the first screen is full, then only when finished: fewer refreshes.
	if (!searching || (nhits >= list_per && drawn_hits < list_per) || (nhits > drawn_hits && now_ms() - hits_at > 2000)) redraw(RF_UI);
}
static void draw_results(void)
{
	const int rh = 150; char t[140], p[60];
	snprintf(t, sizeof t, searching ? "Searching for \xe2\x80\x9c%s\xe2\x80\x9d\xe2\x80\xa6" : "\xe2\x80\x9c%s\xe2\x80\x9d: %d found", query, nhits);
	header(t, stop_search);
	list_count = nhits; list_per = MAXI(1, (C.h - 170 - 100) / rh); drawn_hits = nhits; hits_at = now_ms();
	pager(C.h - 50);
	if (!searching && !nhits) draw_text(0, C.h / 2, C.w, "Nothing found.", 38, false, AL_C, 70);
	for (int i = 0; i < list_per && list_page * list_per + i < nhits; i++) {
		int k = list_page * list_per + i, y = 165 + i * rh;
		draw_text(M, y + 62, C.w - 2 * M, hits[k].text, 36, false, AL_L, 0);
		draw_text(M, y + 112, C.w - 2 * M, where(hits[k].v, p, sizeof p), 30, false, AL_L, 70);
		draw_fill(M, y + rh - 1, C.w - 2 * M, 1, HAIR);
		zone(0, y, C.w, rh, pick_hit, k);
	}
}

static void key(int c)
{
	size_t n = strlen(keybuf);
	if (c == '\b') { if (n) keybuf[n - 1] = 0; }
	else if (c == '\n') {
		while (n && keybuf[n - 1] == ' ') keybuf[--n] = 0;
		if (keys_wish) {
			bool word = true;   // the keyboard has no capitals
			for (char *c = keybuf; *c; c++) { if (word && *c >= 'a' && *c <= 'z') *c -= 32; word = *c == ' ' || *c == '-'; }
			if (n) { todo_add("", keybuf, ""); hist_save(); }
			renumbered = true; list_page = 10000; scr = SC_TODO; redraw(RF_UI); return;   // the last page, where it is
		}
		if (keys_from == SC_LIB) { snprintf(lib_filter, sizeof lib_filter, "%s", keybuf); list_page = 0; scr = SC_LIB; redraw(RF_UI); return; }
		if (!n) return;
		if (!hits && !(hits = malloc(MAX_HITS * sizeof *hits))) return;
		snprintf(query, sizeof query, "%s", keybuf); page_gen++;
		search_start();
		scr = SC_RESULTS; redraw(RF_UI); return;
	} else if (n < sizeof keybuf - 1) { keybuf[n] = (char)c; keybuf[n + 1] = 0; }
	redraw(RF_FAST);
}
static void keys_back(int a) { scr = keys_from; redraw(RF_UI); }
static void draw_keys(void)
{
	static const char *rows[] = { "1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.-" };
	header(keys_wish ? "Add a Title" : keys_from == SC_LIB ? "Search Library" : "Search in Book", keys_back);
	int kw = MINI(118, (C.w - 40) / 10), kh = 124, x0 = (C.w - 10 * kw) / 2, y = C.h - 5 * kh - 40;
	box(M, 200, C.w - 2 * M, 116, 58, 255); draw_icon(keys_wish ? IC_PLUS : IC_SEARCH, M + 64, 258, 48, DIM);
	int w = draw_text(M + 116, 274, C.w - 2 * M - 190, keybuf, 46, false, AL_L, 0);
	draw_fill(M + 120 + w, 229, 4, 58, 0);
	for (int r = 0; r < 4; r++) for (int i = 0; rows[r][i]; i++) {
		char t[2] = { rows[r][i], 0 };
		box(x0 + i * kw + 5, y + r * kh + 6, kw - 10, kh - 12, 24, 255);
		draw_text(x0 + i * kw, y + r * kh + kh / 2 + 15, kw, t, 44, false, AL_C, 0);
		zone(x0 + i * kw, y + r * kh, kw, kh, key, t[0]);
	}
	y += 4 * kh;
	draw_round(x0 + 5, y + 6, 3 * kw - 10, kh - 12, 24, G(204, 255), G(-1, EDGE)); draw_text(x0, y + kh / 2 + 13, 3 * kw, "Delete", 36, false, AL_C, 0); zone(x0, y, 3 * kw, kh, key, '\b');
	box(x0 + 3 * kw + 5, y + 6, 4 * kw - 10, kh - 12, 24, 255); draw_text(x0 + 3 * kw, y + kh / 2 + 13, 4 * kw, "Space", 36, false, AL_C, 0); zone(x0 + 3 * kw, y, 4 * kw, kh, key, ' ');
	draw_round(x0 + 7 * kw + 5, y + 6, 3 * kw - 10, kh - 12, 24, 0, -1); draw_text(x0 + 7 * kw, y + kh / 2 + 13, 3 * kw, keys_wish ? "Add" : "Search", 36, true, AL_C, 255); zone(x0 + 7 * kw, y, 3 * kw, kh, key, '\n');
}

// ---------------------------------------------------------------- reading stats
static int stat_year, stat_month;   // shown
static void open_year(int a) { int d; day_split(day_of(time(NULL)), &stat_year, &stat_month, &d); scr = SC_YEAR; redraw(RF_TEXT); }
static void back_to_stats(int a) { scr = SC_STATS; redraw(RF_TEXT); }
static void open_reads(int a) { reads_sort(); list_page = 0; scr = SC_READS; redraw(RF_TEXT); }
static void stats_month(int dir)
{
	int y, m, d, k = stat_year * 12 + stat_month + dir; day_split(day_of(time(NULL)), &y, &m, &d);
	if (k < hist_first_year() * 12 || k > y * 12 + m) return;
	stat_year = k / 12; stat_month = k % 12; redraw(RF_UI);
}
static void stats_year(int dir)
{
	int y, m, d; day_split(day_of(time(NULL)), &y, &m, &d);
	if (stat_year + dir < hist_first_year() || stat_year + dir > y) return;
	stat_year += dir; if (stat_year == y && stat_month > m) stat_month = m;
	redraw(RF_UI);
}
// Goals: how far along each is, and how to say it.
typedef struct { float f; char v[32], what[48]; Icon ic; } Goal;
static void goals_now(Goal g[3], time_t now)
{
	int d = day_of(now), y, m, dd, secs = d == S.day ? S.day_secs : 0, run = d <= S.day + 1 ? S.streak : 0; day_split(d, &y, &m, &dd);
	int books = hist_year(y).books;
	duration(g[0].v, sizeof g[0].v, secs); g[0].f = S.goal_min ? secs / 60 / (float)S.goal_min : 0; g[0].ic = IC_CLOCK;
	if (S.goal_min) snprintf(g[0].what, sizeof g[0].what, "of %d today", S.goal_min); else snprintf(g[0].what, sizeof g[0].what, "today");
	snprintf(g[1].v, sizeof g[1].v, "%d book%s", books, books == 1 ? "" : "s"); g[1].f = S.goal ? books / (float)S.goal : 0; g[1].ic = IC_BOOK;
	if (S.goal) snprintf(g[1].what, sizeof g[1].what, "of %d this year", S.goal); else snprintf(g[1].what, sizeof g[1].what, "this year");
	snprintf(g[2].v, sizeof g[2].v, "%d day%s", run, run == 1 ? "" : "s"); g[2].f = S.goal_run ? run / (float)S.goal_run : 0; g[2].ic = IC_CAL;
	if (S.goal_run) snprintf(g[2].what, sizeof g[2].what, "of %d in a row", S.goal_run); else snprintf(g[2].what, sizeof g[2].what, "in a row");
}
static void ring(int cx, int cy, int r, int lw, const Goal *g, int shade) { draw_ring(cx, cy, r, lw, g->f, G(shade, 0), G(221, -1)); draw_icon(g->ic, cx, cy - r, lw * 2 / 3, g->f > 0 ? 255 : 0); }   // the sign stands where the circle starts
static void open_goals(int a) { goals_from = scr; scr = SC_GOALS; redraw(RF_TEXT); }
static void goals_back(int a) { settings_save(); scr = goals_from; redraw(RF_TEXT); }
static void goal_step(int a)
{
	static const int v[3][12] = { { 0, 5, 10, 15, 20, 30, 45, 60, 90, 120, 180, 240 }, { 0, 3, 6, 9, 12, 15, 20, 25, 30, 40, 52, 100 }, { 0, 3, 5, 7, 10, 14, 21, 30, 50, 100, 200, 365 } };
	int k = a >> 1, *p = k == 0 ? &S.goal_min : k == 1 ? &S.goal : &S.goal_run, i = 0;
	if (a & 1) { while (i < 11 && v[k][i] <= *p) i++; } else { i = 11; while (i > 0 && v[k][i] >= *p) i--; }
	if (v[k][i] == *p) return;
	*p = v[k][i]; redraw(RF_UI);
}
static void draw_goals(void)
{
	static const char *const nm[] = { "Minutes a Day", "Books a Year", "Days in a Row" };
	const bool wide = C.w > C.h; Goal g[3]; char t[40];
	header("Goals", goals_back); goals_now(g, time(NULL));
	int w = C.w - 2 * M, h = wide ? 300 : 380;
	for (int i = 0; i < 3; i++) {
		int y = 180 + i * (h + 32), cy = y + h / 2, *p = i == 0 ? &S.goal_min : i == 1 ? &S.goal : &S.goal_run, r = wide ? 92 : 112, x = M + 2 * r + 130;
		card(M, y, w, h, 44); ring(M + r + 66, cy, r, 44, &g[i], 0);
		draw_text(x, wide ? cy - 30 : cy - 92, 500, nm[i], 44, true, AL_L, 0);
		snprintf(t, sizeof t, "%s %s", g[i].v, g[i].what); draw_text(x, wide ? cy + 24 : cy - 40, wide ? 480 : M + w - x - 30, t, 33, false, AL_L, DIM);
		int sx = wide ? C.w - M - 560 : x, sy = wide ? cy : cy + 62, sw = wide ? 500 : M + w - x - 50;
		step_btn(IC_MINUS, sx + 37, sy, goal_step, i << 1); step_btn(IC_PLUS, sx + sw - 37, sy, goal_step, i << 1 | 1);
		if (*p) snprintf(t, sizeof t, i == 0 ? "%d min" : i == 1 ? "%d books" : "%d days", *p); else snprintf(t, sizeof t, "No Goal");
		draw_text(sx + 80, sy + 15, sw - 160, t, 44, true, AL_C, 0);
	}
}
static void fin_info(int i) { open_info(i); }
static void draw_stats(void)   // today, this week, this year
{
	const bool wide = C.w > C.h; Goal g[3]; char t[80], u[40]; const int today = day_of(time(NULL)), W = C.w - 2 * M;
	tab_head("Reading"); goals_now(g, time(NULL));
	int y = TOP, w = wide ? 740 : W, h = 420, cx = M + 210, cy = y + h / 2;
	card(M, y, w, h, 44);
	for (int i = 0; i < 3; i++) {
		int ly = y + 82 + i * 118, x = M + 430;
		ring(cx, cy, 158 - i * 52, 44, &g[i], i * 68);
		draw_icon(g[i].ic, x + 24, ly + 10, 48, 0); draw_text(x + 76, ly + 4, w - 540, g[i].v, 46, true, AL_L, 0); draw_text(x + 76, ly + 46, w - 540, g[i].what, 30, false, AL_L, DIM);
	}
	if (!wide) { draw_text(M + w - 230, y + 64, 150, "Goals", 32, false, AL_R, DIM); draw_icon(IC_RIGHT, M + w - 54, y + 53, 34, DIM); }
	zone(M, y, w, h, open_goals, 0);
	// the last seven days
	int x = M, sum = 0, top = S.goal_min * 60; if (wide) { x = M + w + GAP; w = W - w - GAP; } else y += h;
	int ch = wide ? h - 80 : 320;
	for (int i = 0; i < 7; i++) { DayStat *q = day_find(today - 6 + i); if (q) { sum += q->secs; top = MAXI(top, q->secs); } }
	duration(t, sizeof t, sum);
	draw_text(x, y + (wide ? 44 : 72), 300, "This Week", 44, true, AL_L, 0); draw_text(x + 300, y + (wide ? 44 : 72), w - 340, t, 34, false, AL_R, DIM); draw_icon(IC_RIGHT, x + w - 8, y + (wide ? 32 : 60), 34, DIM);
	int y0 = y; y += wide ? 80 : 104; card(x, y, w, ch, 44);
	int bh = ch - 136, base = y + ch - 62, cw = (w - 60) / 7, bw = MINI(76, cw - 24);
	if (S.goal_min && top) { int gy = base - (int)((int64_t)S.goal_min * 60 * bh / top); for (int a = x + 30; a < x + w - 30; a += 16) draw_fill(a, gy, 6, 2, EDGE); }   // the goal
	for (int i = 0; i < 7; i++) {
		DayStat *q = day_find(today - 6 + i); int s = q ? q->secs : 0, bx = x + 30 + i * cw + (cw - bw) / 2, k = top ? (int)((int64_t)s * bh / top) : 0; char l[2] = { "MTWTFSS"[(today - 6 + i + 3) % 7], 0 };
		if (s >= 60) { k = MAXI(k, 20); if (i == 6) draw_round(bx, base - k, bw, k, 14, 0, -1); else box(bx, base - k, bw, k, 14, 170); snprintf(u, sizeof u, "%d", s / 60); draw_fill(bx + 10, base - k - 38, bw - 20, 36, 255); draw_text(bx - 20, base - k - 12, bw + 40, u, 26, false, AL_C, DIM); }
		draw_text(bx, base + 42, bw, l, 28, i == 6, AL_C, i == 6 ? 0 : DIM);
	}
	draw_fill(x + 30, base, w - 60, 1, HAIR);
	zone(x, y0, w, y + ch - y0, open_year, 0);
	// finished
	int cols = wide ? 7 : 5, gx = 32, kw = (W - (cols - 1) * gx) / cols, kh, n = 0, year, mm, dd; day_split(today, &year, &mm, &dd);
	y += ch; kh = MINI(kw * THUMB_H / THUMB_W, bar_top() - 20 - (y + 98)); kw = kh * THUMB_W / THUMB_H; if (cols > 1) gx = (W - kw) / (cols - 1);
	draw_text(M, y + 66, 400, "Finished", 44, true, AL_L, 0); draw_text(M + 400, y + 66, W - 440, "All Books", 34, false, AL_R, DIM); draw_icon(IC_RIGHT, M + W - 8, y + 54, 34, DIM);
	zone(M, y + 10, W, 84, open_reads, 0); y += 98;
	for (int i = nfins - 1; i >= 0 && n < cols; i--) {
		int k = 0, again = 0; while (k < nlib && hash64(lib[k]->path) != fins[i].id) k++;
		for (int j = nfins - 1; j > i; j--) again |= fins[j].id == fins[i].id;
		if (k == nlib || again) continue;
		draw_cover(lib[k], M + n * gx, y, kw, kh, pg); zone(M + n * gx, y, kw, kh, fin_info, k); n++;
	}
	if (!n) draw_text(M, y + 90, W, "Books you finish are shown here.", 34, false, AL_C, DIM);
	tabs_bar(SC_STATS);
}
static void draw_year(void)   // a year, and a calendar
{
	static const char *mon[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
	char t[80]; int ty, tm, td, today = day_of(time(NULL)); day_split(today, &ty, &tm, &td);
	Year yr = hist_year(stat_year);
	const bool wide = C.w > C.h; const int lw = wide ? (C.w - 2 * M - GAP) / 2 : C.w - 2 * M;   // in landscape the calendar goes to the right
	snprintf(t, sizeof t, "%d", stat_year); header(t, back_to_stats);
	if (stat_year > hist_first_year()) icon_btn(IC_LEFT, C.w / 2 - 150, 76, stats_year, -1);
	if (stat_year < ty) icon_btn(IC_RIGHT, C.w / 2 + 150, 76, stats_year, 1);
	int y = 180, cw = lw / 3;
	card(M, y, lw, 170, 44);
	for (int i = 0; i < 3; i++) {
		int x = M + i * cw; const char *what;
		if (i == 0) { snprintf(t, sizeof t, "%d", yr.books); what = yr.books == 1 ? "book finished" : "books finished"; }
		else if (i == 1) { duration(t, sizeof t, yr.secs); what = "reading"; }
		else { snprintf(t, sizeof t, "%d", yr.pages); what = yr.pages == 1 ? "page" : "pages"; }
		draw_text(x + 8, y + 88, cw - 16, t, wide ? 46 : 56, true, AL_C, 0); draw_text(x + 8, y + 136, cw - 16, what, 30, false, AL_C, DIM);
		if (i) draw_fill(x, y + 34, 1, 102, HAIR);
	}
	y += 170 + GAP;
	int ch = wide ? C.h - 40 - y - 200 : 170, top = 0;
	card(M, y, lw, ch + 200, 44); draw_text(M + 40, y + 62, lw, "Hours by Month", 36, true, AL_L, 0); y += 114; const int ix = M + 24, iw = lw - 48;
	for (int i = 0; i < 12; i++) top = MAXI(top, yr.month[i]);
	for (int i = 0; i < 12; i++) {
		int bw = iw / 12, x = ix + i * bw, h = top ? (int)((int64_t)yr.month[i] * ch / top) : 0; char l[2] = { mon[i][0], 0 }; bool now = stat_year == ty && i == tm;
		if (yr.month[i]) {
			h = MAXI(h, 6); draw_round(x + bw / 6, y + 20 + ch - h, bw * 2 / 3, h, 10, now ? 0 : G(170, 255), now ? -1 : G(-1, EDGE));
			if (yr.month[i] >= 35640) snprintf(t, sizeof t, "%d", (yr.month[i] + 1800) / 3600); else snprintf(t, sizeof t, "%.1f", yr.month[i] / 3600.f);
			draw_text(x, y + 10 + ch - h, bw, t, 26, false, AL_C, DIM);
		}
		draw_text(x, y + 58 + ch, bw, l, 28, i == stat_month, AL_C, i == stat_month ? 0 : DIM);
	}
	draw_fill(ix, y + 20 + ch, iw, 1, HAIR);
	// calendar: each day has its own circle
	int x = M, w = lw;
	if (wide) { x = M + lw + GAP; y = 180; } else y += ch + 86 + GAP;
	const int end = C.h - 40; card(x, y, w, end - y, 44); x += 24; w -= 48; y += 54;
	snprintf(t, sizeof t, "%s %d", mon[stat_month], stat_year); draw_text(x, y + 14, w, t, 40, true, AL_C, 0);
	int k = stat_year * 12 + stat_month;
	if (k > hist_first_year() * 12) icon_btn(IC_LEFT, x + 50, y, stats_month, -1);
	if (k < ty * 12 + tm) icon_btn(IC_RIGHT, x + w - 50, y, stats_month, 1);
	int first = day_make(stat_year, stat_month, 1), next = stat_month == 11 ? day_make(stat_year + 1, 0, 1) : day_make(stat_year, stat_month + 1, 1), lead = (first + 3) % 7, cx = w / 7;   // day 0 was a Thursday; weeks start on Monday
	y += 84;
	int cy = MINI(122, (end - 82 - y - 16) / 6), r = MINI(cx, cy) / 2 - 11;
	for (int i = 0; i < 7; i++) { char l[2] = { "MTWTFSS"[i], 0 }; draw_text(x + i * cx, y, cx, l, 28, false, AL_C, DIM); }
	y += 16;
	for (int d = first; d < next; d++) {
		int p = lead + d - first, px = x + p % 7 * cx, py = y + p / 7 * cy; DayStat *q = day_find(d); float f = q ? q->secs / 60.f / (S.goal_min ? S.goal_min : 30) : 0; bool full = f >= 1;
		if (full) draw_round(px + cx / 2 - r - 4, py + cy / 2 - r - 4, 2 * r + 8, 2 * r + 8, r + 4, 0, -1);
		else if (q && (q->secs || q->pages)) draw_ring(px + cx / 2, py + cy / 2, r, 9, fz_max(f, 0.02f), 0, G(221, -1));
		snprintf(t, sizeof t, "%d", d - first + 1); draw_text(px, py + cy / 2 + 10, cx, t, 29, d == today, AL_C, full ? 255 : d > today ? G(153, HAIR) : 0);
		if (d == today) draw_fill(px + cx / 2 - 14, py + cy / 2 + 17, 28, 3, full ? 255 : 0);
	}
	int run = today <= S.day + 1 ? S.streak : 0, best = hist_longest();
	snprintf(t, sizeof t, "%d day%s in a row  \xc2\xb7  longest %d", run, run == 1 ? "" : "s", best);
	draw_text(x, end - 34, w, t, 32, false, AL_C, DIM);
}
static void draw_reads(void)
{
	const int rh = 150; char t[200];
	header("Books Read", back_to_stats);
	list_count = nreads; list_per = MAXI(1, (C.h - 170 - 100) / rh);
	pager(C.h - 50);
	if (!nreads) draw_text_wrap(120, C.h / 2 - 40, C.w - 240, 3, "Nothing yet. Books appear here once you have read a few pages.", 40, false, AL_C, 60, 58);
	for (int i = 0; i < list_per && list_page * list_per + i < nreads; i++) {
		const BookStat *r = &reads[list_page * list_per + i]; int y = 165 + i * rh, done = 0;
		for (int k = 0; k < nfins; k++) done |= fins[k].id == r->id;
		if (done) draw_icon(IC_CHECK, C.w - 90, y + 50, 48, 0);
		int w = draw_text(M, y + 62, C.w - 220, r->title ? r->title : "", 40, true, AL_L, 0);
		if (r->author && r->author[0] && w < C.w - 420) draw_text(M + w + 24, y + 62, C.w - 220 - w - 24, r->author, 30, false, AL_L, 80);
		read_line(r, t, sizeof t); draw_text(M, y + 112, C.w - 220, t, 30, false, AL_L, 70);
		draw_fill(M, y + rh - 1, C.w - 2 * M, 1, HAIR);
	}
}

// ---------------------------------------------------------------- battery
static Screen bat_from; static int bat_span = 7;   // days shown
static void open_bat(int a) { bat_from = scr; scr = SC_BAT; redraw(RF_TEXT); }
static void bat_back(int a) { scr = bat_from; redraw(RF_TEXT); }
static void bat_days(int i) { bat_span = i == 0 ? 1 : i == 1 ? 7 : 30; redraw(RF_UI); }
static void bat_fact(int *y, const char *name, const char *value)
{
	draw_text(M + 40, *y + 56, C.w - 520, name, 35, false, AL_L, 0); draw_text(C.w - 620, *y + 56, 620 - M - 40, value, 35, true, AL_R, 0);
	*y += 88;
}
static void bat_strip(int x, int y, int w, char how)   // in use, asleep, charging; without greys a line and stripes
{
	if (how == 'x') return;
	if (how == 'r' || !S.plain) draw_fill(x, y, w, 22, how == 'r' ? 0 : how == 's' ? 204 : 136);
	else if (how == 's') draw_fill(x, y + 10, w, 2, 0);
	else for (int i = x; i < x + w; i++) if (i / 4 % 3 == 0) draw_fill(i, y, 1, 22, 0);
}
static void draw_bat(void)
{
	static const char *const name[] = { "1 Day", "7 Days", "30 Days" };
	char t[120]; bool chg = false; const long now = (long)time(NULL), from = now - bat_span * 86400L; int p = plat_battery(&chg);
	header("Battery", bat_back);
	if (p >= 0) snprintf(t, sizeof t, "%d%%%s", p, chg ? ", charging" : ""); else snprintf(t, sizeof t, "Level unknown");
	draw_text(M, 242, 500, t, 62, true, AL_L, 0);
	segments(C.w - M - 570, 184, 570, 76, name, 3, bat_span == 1 ? 0 : bat_span == 7 ? 1 : 2, bat_days, 0);
	const int x0 = M + 112, w = C.w - M - 40 - x0, y0 = 340, h = MINI(600, C.h - y0 - 626);
	card(M, y0 - 50, C.w - 2 * M, h + 222, 44);
	for (int i = 0; i <= 4; i++) {
		int y = y0 + h * i / 4; draw_fill(x0, y, w, 1, i == 4 ? 0 : 204);
		snprintf(t, sizeof t, "%d", 100 - 25 * i); draw_text(M + 26, y + 9, 66, t, 26, false, AL_R, 80);
	}
	// use over the time shown; what it did between two points is known from the second
	long tr = 0, ts = 0, nt = 0; int dr = 0, ds = 0, nd = 0;
	for (int i = 1; i < nbat; i++) {
		const BatPoint *a = &bat[i - 1], *b = &bat[i];
		if (b->t <= from || b->t <= a->t) continue;
		long d = b->t - a->t;
		if (b->how == 'r') { tr += d; dr += a->pct - b->pct; }
		if (b->how == 's') { ts += d; ds += a->pct - b->pct; if (d >= 4 * 3600) { nt = d; nd = a->pct - b->pct; } }
		int xa = x0 + (int)(MAXI(0, a->t - from) * w / (now - from)), xb = x0 + (int)((b->t - from) * w / (now - from)), last = -1;
		for (int x = xa; x <= MINI(xb, x0 + w - 1); x++) {
			double at = from + (double)(x - x0) * (now - from) / w, f = CLAMPI((int)((at - a->t) * 1000 / d), 0, 1000) / 1000.0;
			int y = y0 + h - (int)((a->pct + (b->pct - a->pct) * f) * h / 100), top = last < 0 ? y : MINI(y, last), bot = last < 0 ? y : MAXI(y, last);
			if (b->how != 'x' && !S.plain) draw_fill(x, y, 1, y0 + h - y, 238);
			draw_fill(x, top - 3, 1, bot - top + 6, b->how == 'x' ? 170 : 0);
			last = y;
		}
		bat_strip(xa, y0 + h + 12, MAXI(1, xb - xa), b->how);
	}
	for (int i = 0; i <= (bat_span == 1 ? 24 : bat_span); i++) {   // day or hour marks
		struct tm tm; time_t u = now; localtime_r(&u, &tm); char l[24];
		tm.tm_min = tm.tm_sec = 0; tm.tm_isdst = -1;
		if (bat_span == 1) { tm.tm_hour -= i; u = mktime(&tm); if (tm.tm_hour % 6) continue; } else { tm.tm_hour = 0; tm.tm_mday -= i; u = mktime(&tm); if (bat_span == 30 && i % 7) continue; }
		if ((long)u < from) continue;
		strftime(l, sizeof l, bat_span == 1 ? "%H:%M" : bat_span == 7 ? "%a" : "%d %b", &tm);
		int x = x0 + (int)(((long)u - from) * w / (now - from)); draw_fill(x, y0 + h + 36, 2, 12, 0); draw_text(CLAMPI(x - 60, x0 - 20, x0 + w - 100), y0 + h + 78, 120, l, 26, false, AL_C, 80);
	}
	int y = y0 + h + 132, x = x0;
	static const char *key[] = { "In use", "Asleep", "Charging" }; 
	for (int i = 0; i < 3; i++) { bat_strip(x, y - 20, 34, "rsc"[i]); draw_text(x + 48, y, 0, key[i], 28, false, AL_L, 60); x += 48 + text_width(key[i], 28, false) + 50; }
	y += 40 + GAP; card(M, y, C.w - 2 * M, 4 * 88, 44);
	for (int i = 1; i < 4; i++) draw_fill(M + 40, y + i * 88, C.w - 2 * M - 40, 1, HAIR);
	const char *wait = "Not enough data yet";
	// The level comes in whole percents, so short times would give nonsense.
	if (tr >= 3600 && dr >= 2) snprintf(t, sizeof t, "%.1f%% an hour", dr * 3600.0 / tr); else snprintf(t, sizeof t, "%s", wait);
	bat_fact(&y, "While in use", t);
	if (ts >= 12 * 3600) snprintf(t, sizeof t, "%.1f%% a day", MAXI(0, ds) * 86400.0 / ts); else snprintf(t, sizeof t, "%s", wait);
	bat_fact(&y, "While asleep", t);
	if (nt) snprintf(t, sizeof t, "%d%% in %ld h %02ld", MAXI(0, nd), nt / 3600, nt / 60 % 60); else snprintf(t, sizeof t, "%s", wait);
	bat_fact(&y, "Last long sleep", t);
	if (p >= 0 && tr + ts >= 86400 && dr + ds >= 5) { double left = p / ((dr + ds) * 86400.0 / (tr + ts)); if (left < 1.5) snprintf(t, sizeof t, "About a day"); else snprintf(t, sizeof t, "About %d days", (int)(left + 0.5)); } else snprintf(t, sizeof t, "%s", wait);
	bat_fact(&y, "Left at this pace", t);
}

// ---------------------------------------------------------------- sleep
static void sleep_image_path(char *p, size_t n, const char *ext) { snprintf(p, n, "%s/data/sleep.%s", app_dir, ext); }
static void prepare_sleep_image(void)   // done ahead of time so that sleeping is instant
{
	char p[600], *k; uint8_t *px;
	sleep_ready = true;
	sleep_image_path(p, sizeof p, "key");
	if ((k = file_read(p, NULL))) { bool ok = !strcmp(k, bk->path); free(k); if (ok) return; }
	unlink(p);
	if (!(px = malloc(PANEL_W * PANEL_H))) return;
	bool ok = cover_render(bk->path, px, PANEL_W, PANEL_H, false);
	char q[600]; sleep_image_path(q, sizeof q, "raw");
	if (ok) ok = file_write_atomic(q, px, PANEL_W * PANEL_H); else unlink(q);
	file_write_atomic(p, bk->path, strlen(bk->path));
	free(px);
}
// The cover, without the white around it, scaled down to fit a box.  Returns false if there is none.
static bool small_cover(const uint8_t *px, int x, int y, int w, int h)
{
	int x0 = PANEL_W, x1 = -1, y0 = -1, y1 = -1;
	for (int j = 0; j < PANEL_H; j++) {
		const uint8_t *r = px + (size_t)j * PANEL_W; int a = 0, b = PANEL_W - 1;
		while (a < PANEL_W && r[a] > 250) a++;
		if (a == PANEL_W) continue;
		while (r[b] > 250) b--;
		if (y0 < 0) y0 = j;
		y1 = j; x0 = MINI(x0, a); x1 = MAXI(x1, b);
	}
	int sw = x1 - x0 + 1, sh = y1 - y0 + 1;
	if (x1 < 0 || sw < 100 || sh < 100) return false;
	float k = MAXI(1, fz_max((float)sw / w, (float)sh / h));
	int dw = MAXI(1, (int)(sw / k)), dh = MAXI(1, (int)(sh / k)), ox = x + (w - dw) / 2, oy = y + (h - dh) / 2;
	draw_scaled(px + (size_t)y0 * PANEL_W + x0, PANEL_W, sw, sh, ox, oy, dw, dh);
	draw_corners(ox, oy, dw, dh, 16, 255); draw_round(ox, oy, dw, dh, 16, -1, G(153, EDGE));
	return true;
}
static void dashboard(const uint8_t *px, time_t now, time_t since)
{
	struct tm tm; char t[220], u[80], v[80]; Goal g[3];
	localtime_r(&now, &tm);
	strftime(t, sizeof t, "%A", &tm); strftime(u, sizeof u, "%B", &tm); snprintf(t + strlen(t), sizeof t - strlen(t), ", %d %s", tm.tm_mday, u);
	draw_text(0, 150, C.w, t, 46, false, AL_C, DIM);
	LibBook *b = cur_lib ? cur_lib : last_book();
	if (b) {
		int big = text_width(b->title, 116, true) <= C.w - 2 * M ? 116 : 76, y = big == 116 ? 276 : 246;
		y += draw_text_wrap(M, y, C.w - 2 * M, 2, b->title, big, true, AL_C, 0, 88) * 88 - 22;
		if (bk) {
			foot_text(7, u, sizeof u); foot_text(5, v, sizeof v); char *e = strstr(v, " in book"); if (e) *e = 0;
			if (text_width(u, 40, false) > 560) u[0] = 0;
			snprintf(t, sizeof t, "%s%s%d%%%s%s", u, *u ? "  \xc2\xb7  " : "", percent(cur), *v ? "  \xc2\xb7  " : "", v);
		} else how_far(b, t, sizeof t);
		draw_text(M, y, C.w - 2 * M, t, 40, false, AL_C, DIM);
		int cy = y + 56, ch = 1290 - cy, cw = ch * THUMB_W / THUMB_H;
		if (!px || !small_cover(px, M, cy, C.w - 2 * M, ch)) { cw = MINI(cw, 504); ch = cw * THUMB_H / THUMB_W; draw_cover(b, (C.w - cw) / 2, cy + (1290 - cy - ch) / 2, cw, ch, 255); }
	}
	goals_now(g, now);
	int tw[3], x = M, room = C.w - 2 * M;
	for (int i = 0; i < 3; i++) { tw[i] = MAXI(text_width(g[i].v, 42, true), text_width(g[i].what, 30, false)); room -= 138 + 24 + tw[i]; }
	if (room < 0) { room = 0; for (int i = 0; i < 3; i++) tw[i] = (C.w - 2 * M) / 3 - 170; }
	for (int i = 0; i < 3; x += 138 + 24 + tw[i++] + room / 2) {   // as much space between them
		ring(x + 69, 1430, 54, 30, &g[i], 0);
		draw_text(x + 162, 1424, tw[i] + 4, g[i].v, 42, true, AL_L, 0); draw_text(x + 162, 1468, tw[i] + 4, g[i].what, 30, false, AL_L, DIM);
	}
	int p = plat_battery(NULL);
	strftime(u, sizeof u, day_of(since) == day_of(now) ? "Asleep since %H:%M" : "Asleep since %A %H:%M", localtime_r(&since, &tm));
	if (p >= 0) snprintf(t, sizeof t, "Battery %d%%  \xc2\xb7  %s", p, u); else snprintf(t, sizeof t, "%s", u);
	draw_text(0, C.h - 90, C.w, t, 34, false, AL_C, DIM);
}
static void draw_sleep(const char *line, time_t now, time_t since)   // now == 0: powered off, so nothing that goes out of date
{
	int keep = rot; uint8_t *px = NULL; size_t n = 0; char p[600], *k = NULL;
	const char *path = bk ? bk->path : nlib && cur_lib ? cur_lib->path : NULL;
	if (rot & 1) { rot = 0; draw_target(canvas, PANEL_W, PANEL_H); }
	draw_fill(0, 0, C.w, C.h, 255);
	sleep_image_path(p, sizeof p, "key");
	if (path && (k = file_read(p, NULL)) && !strcmp(k, path)) { sleep_image_path(p, sizeof p, "raw"); px = (uint8_t *)file_read(p, &n); }
	bool dash = now && S.sleep_screen == 0;
	if (dash) dashboard(px && n == PANEL_W * PANEL_H ? px : NULL, now, since);
	else if (px && n == PANEL_W * PANEL_H) memcpy(canvas, px, n);
	else if (cur_lib && path) {
		draw_fill(120, 480, 120, 8, 0);
		int l = draw_text_wrap(120, 600, C.w - 240, 5, cur_lib->title, 86, true, AL_L, 0, 104);
		draw_text(120, 600 + l * 104 + 20, C.w - 240, cur_lib->author, 46, false, AL_L, 60);
	}
	free(px); free(k);
	int w = text_width(line, 32, true) + 80;
	if (!dash) {
		draw_round((C.w - w) / 2, C.h - 120, w, 76, 38, 255, EDGE);
		draw_text(0, C.h - 71, C.w, line, 32, true, AL_C, 0);
	}
	bool night = S.night; S.night = 0;
	bool empty = now == since;   // not for the new date at midnight
	if (empty) slate(S.deghost);   // by way of black: this picture stays for hours, and nobody is waiting
	present(empty ? RF_TEXT : RF_FULL);
	S.night = night;
	rot = keep; set_rotation();
}
static void off2(int a)
{
	stat_dwell();
	save_book(); settings_save(); lib_save(); hist_save(); bat_note(time(NULL), 0); bat_save();
	draw_sleep(a == 1 ? "Powered off to save the battery" : "Powered off", 0, 0);
	plat_light(0, S.warmth);
	usleep(900000);
	plat_poweroff();
	running = false; exit_code = 88;
}
static void bat_note(time_t t, char how)   // 0: awake
{
	bool chg = false; int p = plat_battery(&chg);
	bat_add(t, p, how ? how : chg ? 'c' : 'r');
}
static void bat_tick(void)   // called now and then while awake
{
	static bool was; bool chg = false; int p = plat_battery(&chg); time_t t = time(NULL);
	if (!nbat || p != bat[nbat - 1].pct || chg != was || t - bat[nbat - 1].t > 1800) bat_add(t, p, was || chg ? 'c' : 'r');
	was = chg;
}
static bool cover_shut;
static int64_t nap_at;      // woken with the cover shut, perhaps in a bag: sleep again unless used
static void drop_gesture(void);
static bool peek;          // the cover was opened and the sleep screen is to stay for now
static bool wakes(Event *e)
{
	switch (e->type) {
	case EV_QUIT: running = false; return true;
	case EV_COVER_CLOSE: cover_shut = true; return false;
	case EV_COVER_OPEN: cover_shut = false; peek = S.cover_open; return true;
	case EV_POWER_UP: return true;
	case EV_POWER_DOWN: while (plat_wait(e, 2500) && e->type != EV_POWER_UP) if (e->type == EV_QUIT) { running = false; break; } return true;
	default: return false;
	}
}
static bool wait_wake(int ms)   // true if the reader wants the device back within this time
{
	Event e; int64_t until = now_ms() + ms, t;
	while ((t = now_ms()) < until) if (plat_wait(&e, (int)(until - t)) && wakes(&e)) return true;
	return false;
}
// The cover is open on the sleep screen, with the light on.  True: a tap or a button asks for the book.  After 15 seconds it sleeps again.
static bool peek_wait(void)
{
	Event e; int64_t t0 = now_ms(), t; bool tap = false, on = false;
	peek = false;
	plat_screen_on(); apply_light();
	while (!on && (t = now_ms()) < t0 + 15000) {
		if (!plat_wait(&e, (int)(t0 + 15000 - t))) continue;
		if (e.type == EV_COVER_CLOSE) { cover_shut = true; break; }
		if (e.type == EV_DOWN) tap = now_ms() - t0 > 500;   // not the hand that opens the cover
		else if (e.type == EV_CANCEL) tap = false;
		else if (e.type == EV_UP) on = tap;
		else if (e.type == EV_BTN_FWD || e.type == EV_BTN_BACK) on = true;
		else if (e.type == EV_POWER_DOWN || e.type == EV_POWER_UP || e.type == EV_QUIT) on = wakes(&e);
	}
	if (!on) plat_light(0, S.warmth);
	return on;
}
static void do_sleep(const char *why)
{
	logmsg("sleep (%s), battery %d%%", why, plat_battery(NULL));
	bat_note(time(NULL), 0); bat_save();
	stat_dwell();
	save_book(); settings_save(); hist_save();
	const time_t since = time(NULL); int shown_day = day_of(since);
	draw_sleep("Sleeping", since, since);
	plat_light(0, S.warmth);
	alarm(0);
	usleep(900000);   // let the panel finish before the power goes
	long t0 = plat_sleep_begin(), left = 0;
	int naps = 0, refused = 0;
	int64_t awake0 = now_ms();   // since when it has not really slept
	peek = false;
	for (;;) {
		if (peek && peek_wait()) break;
		if (plat_plugged()) awake0 = now_ms();
		else if (now_ms() - awake0 > 30 * 60000) {
			logmsg("could not stay asleep for 30 minutes (suspended %d times, refused %d): powering off", naps, refused);
			plat_sleep_end(); bat_note(time(NULL), 's'); off2(1); return;
		}
		if (S.poweroff_h && (left = S.poweroff_h * 3600L - (plat_clock() - t0)) <= 30) { plat_sleep_end(); bat_note(time(NULL), 's'); off2(0); return; }
		long wake = left;
		if (S.sleep_screen == 0) {   // the dashboard shows the date: wake just after midnight to change it
			time_t now = since + (plat_clock() - t0); struct tm tm;   // Linux's own clock may have stood still
			if (day_of(now) != shown_day) {
				shown_day = day_of(now);
				plat_screen_on(); draw_sleep("Sleeping", now, since);
				if (wait_wake(900)) { if (peek) continue; break; }
			}
			localtime_r(&now, &tm);
			long night = 86400 - (tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec) + 5;
			if (!wake || night < wake) wake = night;
		}
		bool ok = plat_suspend_prepare();
		if (ok) {
			if (wait_wake(2000)) { if (peek) continue; break; }   // the kernel needs this pause before the next step
			long c = plat_clock();
			ok = plat_suspend((int)wake);
			if (plat_clock() - c >= 60) awake0 = now_ms();
		}
		if (ok) naps++; else refused++;
		if (wait_wake(ok ? 3000 : plat_plugged() ? 60000 : 15000) && !peek) break;   // otherwise awake for a reason we don't know: sleep again
	}
	long slept = plat_clock() - t0;
	plat_sleep_end();
	slate(S.deghost == 2 || worn_out());   // the panel works on this while the page is prepared
	bat_note(time(NULL), 's');   // the clock has just been put right
	logmsg("awake after %ld min, battery %d%%, suspended %d times, refused %d", slept / 60, plat_battery(NULL), naps, refused);
	apply_light();
	drop_gesture();
	last_input = page_since = now_ms();
	nap_at = cover_shut && S.sleep_cover ? last_input + 30000 : 0;
	redraw(RF_TEXT);
}

// ---------------------------------------------------------------- drawing and idle work
static bool on_page(Screen s) { return s == SC_READ || s == SC_MENU || s == SC_SHEET || s == SC_NOTE; }   // the page, or something in front of it
static void draw(void)
{
	Refresh m = want_mode;
	dirty = false; want_mode = RF_FAST; nz = 0;
	moving = scr != drawn_scr || dlg.on != drawn_dlg || (m == RF_TEXT && scr != SC_READ);   // the last: another page of a list
	bool whole = m == RF_FULL ? scr != SC_READ || drawn_scr != SC_READ : scr != drawn_scr && !(on_page(scr) && on_page(drawn_scr));
	bool deep = S.deghost == 2 || worn_out();
	if (whole && !fresh && (deep || m == RF_FULL || (S.deghost && !S.plain))) slate(deep);   // the panel works on this while the screen is drawn.  RF_FULL: opening or closing a book.  Otherwise white on white needs no emptying, as when turning a page
	switch (scr) {
	case SC_LIB: draw_library(); break;
	case SC_READ: draw_page(); break;
	case SC_MENU: draw_menu(); break;
	case SC_SHEET: draw_text_sheet(); break;
	case SC_LIGHT: draw_light(); break;
	case SC_TODO: draw_todo(); break;
	case SC_YEAR: draw_year(); break;
	case SC_GOALS: draw_goals(); break;
	case SC_TOC: draw_toc(); break;
	case SC_MARKS: draw_marks(); break;
	case SC_KEYS: draw_keys(); break;
	case SC_RESULTS: draw_results(); break;
	case SC_SETTINGS: draw_settings(); break;
	case SC_INFO: draw_info(); break;
	case SC_TAPS: draw_taps(); break;
	case SC_STATS: draw_stats(); break;
	case SC_READS: draw_reads(); break;
	case SC_BAT: draw_bat(); break;
	case SC_SUB: draw_sub(); break;
	case SC_PICK: draw_pick(); break;
	case SC_NOTE: draw_note(); break;
	case SC_FONTS: draw_fonts(); break;
	}
	if (dlg.on) draw_dialog();
	drawn_min = time(NULL) / 60;
	if (fresh) m = RF_TEXT;
	else if ((S.deghost || S.plain) && moving && m != RF_FAST && m != RF_FULL) {
		bool paper = scr != SC_SHEET && drawn_scr != SC_SHEET && on_page(scr) && on_page(drawn_scr) && dlg.on == drawn_dlg;   // black on white before and after: like turning a page
		erase = !S.plain && !paper && !(scr == SC_SHEET && drawn_scr == SC_SHEET);   // nor at every step of the text size
		if (m == RF_UI) m = RF_TEXT;
	}
	renumbered = false; drawn_scr = scr; drawn_dlg = dlg.on; drawn_rot = rot;
	present(m); moving = erase = false;
	if (dlg.fresh) { dlg.fresh = false; dlg.seen = now_ms(); }
}

// One small step of background work. Returns false when there is nothing left to do.
static bool idle_step(void)
{
	if (bk && scr == SC_RESULTS && searching) { search_step(); return true; }
	if (bk) {
		View v = cur;
		if (moved) { touch_anchor(); return true; }
		if (book_next(bk, &v) && !cached(v)) return page_px(v) != NULL;   // out of memory: stop, do not try for ever
		v = cur;
		if (book_prev(bk, &v) && !cached(v)) return page_px(v) != NULL;
		if (guard_on) { guard_clear(); guard_on = false; return true; }
		if (!counted) {
			if (book_count_step(bk)) return true;
			counted = true; if (scr == SC_READ || scr == SC_MENU || scr == SC_TOC) redraw(RF_UI);
			save_at = now_ms() + 2000;
			return true;
		}
		if (!sleep_ready) { prepare_sleep_image(); return true; }
		return false;
	}
	if (scr == SC_LIB) {
		static int64_t at;
		static bool any;
		// visible books first, then the rest
		for (int pass = 0; pass < 2; pass++) for (int i = pass ? 0 : list_page * list_per; i < (pass ? nlib : MINI(view_n, (list_page + 1) * list_per)); i++) {
			LibBook *b = pass ? lib[i] : lib[view_ix[i]];
			if (b->indexed) continue;
			if (!any) at = now_ms();
			any = true;
			lib_index_one(b);
			if (!pass && now_ms() - at > 1500) { at = now_ms(); redraw(RF_UI); }
			return true;
		}
		if (any) { any = false; sort_lib(); lib_save(); redraw(RF_UI); return true; }
	}
	return false;
}

// ---------------------------------------------------------------- input
static int dx, dy, lx, ly, bright0; static bool down, held, edge, blind, unseen; static int64_t down_at, power_at;
static void drop_gesture(void) { down = held = edge = false; drag = -1; scrub = -1; power_at = 0; }

static void page_button(int dir)
{
	if (dlg.on) return;
	if (bk && (scr == SC_READ || scr == SC_MENU || scr == SC_SHEET)) turn(dir);
	else if (scr == SC_NOTE) back_to_page(0);
	else if (scr == SC_LIB || scr == SC_TODO || scr == SC_TOC || scr == SC_MARKS || scr == SC_RESULTS || scr == SC_READS || scr == SC_FONTS) flip_list(dir);
	else if (scr == SC_YEAR) stats_month(dir);
}
static void tap_page(int x, int y)
{
	View v;
	float fx = (float)x / C.w, fy = (float)y / C.h;
	if (fx > 0.86f && fy < 0.08f) { toggle_mark(0); return; }
	if (fy >= 0.1f && !unseen && open_note(x, y)) return;
	if (fy >= 0.1f && !unseen && book_link_at(bk, cur, x, y, &v)) { jump(v, true); return; }
	bool rtl = S.rtl && !bk->reflow;
	if (fy < 0.1f) { to_screen(SC_MENU); return; }
	switch (S.tap[(fy < 0.25f ? 0 : fy < 0.75f ? 3 : 6) + CLAMPI((int)(fx * 3), 0, 2)]) {
	case 0: turn(rtl ? -1 : 1); break;
	case 1: turn(rtl ? 1 : -1); break;
	case 2: to_screen(SC_MENU); break;
	case 3: open_light(0); break;
	case 4: open_list(SC_TOC); break;
	case 5: toggle_mark(0); break;
	}
}
// The touch areas belong to the screen last drawn.  While a new one is waiting for the panel they must not be used: what they refer to may be gone.
static bool zones_stale(void) { return dirty && (scr != drawn_scr || dlg.on != drawn_dlg || rot != drawn_rot || renumbered); }
static void slide(int x, int y) { Zone z = zones[drag]; int k = z.slider == 2 ? (int)(1000.f * (z.y + z.h - 40 - y) / MAXI(1, z.h - 80)) : (int)(1000.f * (x - z.x - 40) / MAXI(1, z.w - 80)); z.fn(CLAMPI(k, 0, 1000)); }

static void on_touch(Event *e)
{
	static int64_t slid;
	int x, y;
	to_logical(e->x, e->y, &x, &y);
	if (e->type == EV_DOWN) {
		down = true; held = edge = false; dx = lx = x; dy = ly = y; down_at = now_ms(); bright0 = S.light_on ? S.brightness : 0;
		blind = zones_stale();   // the screen being touched is not the one Glide is about to show
		unseen = dirty;          // right screen, but perhaps not this page yet
		int z = zone_at(x, y);
		drag = z >= 0 && zones[z].slider ? z : -1;
		if (drag >= 0) { slide(x, y); slid = now_ms(); }
		return;
	}
	if (!down) return;
	if (drag >= 0 && zones_stale()) { drag = -1; scrub = -1; down = false; return; }   // the slider has gone
	lx = x; ly = y;
	if (e->type == EV_MOVE) {
		if (drag >= 0) { if (now_ms() - slid > 130) { slide(x, y); slid = now_ms(); } return; }
		if (scr == SC_READ && !dlg.on && dx < C.w / 9 && (edge || (abs(y - dy) > 60 && abs(x - dx) < 60))) {   // slide along the left edge: brightness, no redraw needed
			edge = true;
			int b = CLAMPI(bright0 + (dy - y) * 130 / C.h, 0, 100);
			S.light_on = b > 0; if (b) S.brightness = b;
			apply_light();
		}
		return;
	}
	down = false;
	if (drag >= 0) { int d = drag; slide(x, y); drag = -1; if (zones[d].fn == do_scrub) do_scrub((int)(scrub * 1000)); return; }
	if (held) return;
	if (edge) { settings_save(); return; }
	int mx = x - dx, my = y - dy;
	if (abs(mx) > 90 && abs(mx) > 2 * abs(my)) {
		if (dlg.on) return;
		int dir = mx < 0 ? 1 : -1;
		if (bk && S.rtl && !bk->reflow) dir = -dir;
		page_button(dir); return;
	}
	if (abs(my) > 140 && abs(my) > 2 * abs(mx)) { if (scr == SC_READ && !dlg.on) to_screen(SC_MENU); return; }
	if (abs(mx) > 60 || abs(my) > 60 || blind) return;
	int z = zone_at(dx, dy);
	if (z >= 0) { Zone q = zones[z]; if (!q.slider) q.fn(q.arg); }
	else if (scr == SC_READ && !dlg.on) tap_page(dx, dy);
}
static void on_hold(void)
{
	held = true;
	if ((scr != SC_LIB && scr != SC_TODO) || dlg.on) return;
	int z = zone_at(dx, dy);
	if (z < 0) return;
	LibBook *b = zones[z].fn == todo_open ? todo_book(zones[z].arg) : NULL;
	if (zones[z].fn == open_checked) open_info(zones[z].arg); else if (b) open_info(lib_index(b));
}

static void handle(Event *e)
{
	// A button held down or something resting on the glass, as in a bag, must not keep the Kobo awake: only the start and the end count.
	bool held_on = e->type == EV_MOVE || ((e->type == EV_BTN_FWD || e->type == EV_BTN_BACK) && e->x == 2);
	if (e->type != EV_GYRO && !held_on) last_input = now_ms();
	if (e->type == EV_DOWN || ((e->type == EV_BTN_FWD || e->type == EV_BTN_BACK) && !held_on)) nap_at = 0;
	switch (e->type) {
	case EV_DOWN: case EV_MOVE: case EV_UP: on_touch(e); break;
	case EV_BTN_FWD: case EV_BTN_BACK: {
		if (e->x == 2 && dirty) break;   // button held down: one page per refresh
		int dir = e->type == EV_BTN_FWD ? 1 : -1;
		if (S.swap_buttons) dir = -dir;
		if (rot == 1 || rot == 2) dir = -dir;   // the lower button always means "next"
		page_button(dir); break;
	}
	case EV_POWER_DOWN: power_at = now_ms(); break;
	case EV_POWER_UP: if (power_at) { power_at = 0; do_sleep("button"); } break;
	case EV_CANCEL: drop_gesture(); break;
	case EV_COVER_OPEN: cover_shut = false; nap_at = 0; break;
	case EV_COVER_CLOSE: cover_shut = true; if (S.sleep_cover) do_sleep("cover"); break;
	case EV_GYRO:
		gyro = e->x;
		if (S.rotation >= 4) { int old = rot; set_rotation(); if (rot != old) { relayout(); down = false; drag = -1; scrub = -1; redraw(RF_FULL); } }
		break;
	case EV_QUIT: running = false; break;
	default: break;
	}
}

static int64_t tick_at;
static bool clock_shown(void)
{
	if (is_tab(scr) || scr == SC_LIGHT) return true;
	if (scr != SC_READ || !bk->reflow || !S.footer) return false;
	for (int i = 0; i < 3; i++) if (S.foot[i] == 9 || S.foot[i] == 11) return true;
	return false;
}
static void tick(void)   // every 20 seconds while awake
{
	bat_tick();
	if (time(NULL) / 60 != drawn_min && clock_shown() && !dlg.on && !down && !dirty && !soft_shown) redraw(scr == SC_READ ? RF_TEXT : RF_UI);   // refreshes only the digits that changed
	static int was = -1;
	bool chg; plat_battery(&chg);
	if (S.auto_light && scr != SC_LIGHT) apply_light();
	if (chg && was == 0 && !dlg.on) ask("Charging. To copy books from a computer, return to Kobo's own software first. Return now?", "Return", leave2, 0);
	was = chg;
}
int app_run(void)
{
	size_t n = PANEL_W * PANEL_H;
	canvas = malloc(n); panel = malloc(n); shown = malloc(n);
	if (!canvas || !panel || !shown) return 2;
	alarm(180);   // see the watchdog below
	memset(shown, 0x55, n); memset(panel, 255, n);
	set_rotation(); apply_light();
	draw_fill(0, 0, C.w, C.h, 255);
	draw_text(0, C.h / 2, C.w, "Glide", 96, true, AL_C, 0);
	present(RF_FULL);
	logmsg("fonts: %d", fonts_scan()); lib_scan(); sort_lib(); hist_load(); bat_note(time(NULL), 'x');
	last_input = now_ms(); redraw(RF_TEXT);
	bool busy = true;
	while (running) {
		Event e;
		bool hold = dirty && now_ms() < panel_free;
		if (dirty && !hold && !plat_pending()) { alarm(180); draw(); busy = true; }
		// Work out how long we may wait.
		int64_t t = now_ms(), next = t + 3600000;
#define AT(x) next = MINI(next, (x))
		AT(tick_at);
		if (S.sleep_min) AT(last_input + S.sleep_min * 60000LL);
		bool still = down && !held && drag < 0 && !edge && abs(lx - dx) <= 60 && abs(ly - dy) <= 60;
		if (still) AT(down_at + 700);
		if (power_at) AT(power_at + 2500);
		if (nap_at) AT(nap_at);
		bool rest = bk && scr == SC_MENU && scrub >= 0 && drag >= 0 && scrub_at && !dirty && !peek_ready();
		if (rest) AT(scrub_at + 250);
		if (soft_shown) AT(soft_at + 600);
		bool tidy = spots && S.deghost && !down && !dirty && !soft_shown && scr != SC_READ;
		if (tidy) AT(worn_at + 1500);
		if (save_at) AT(save_at);
		if (hold && bk && scr == SC_READ && !plat_pending()) page_px(cur);   // have the page ready when the panel is
		int64_t left = panel_free - now_ms();
		int wait = hold ? (int)MAXI(1, left) : dirty || busy ? 0 : (int)MAXI(1, next - t);
		if (!wait) alarm(180); else alarm(0);   // watchdog: if a book ever hangs us, the launcher restarts Glide
		bool got = plat_wait(&e, wait);
		alarm(180);
		if (got) { handle(&e); busy = true; continue; }
		t = now_ms();
		if (still && t >= down_at + 700) { on_hold(); continue; }
		if (rest && t >= scrub_at + 250) { peek_make(); continue; }
		if (power_at && t >= power_at + 2500) { power_at = 0; off2(0); continue; }
		if (soft_shown && !dirty && t >= soft_at + 600) { present(scr == SC_READ ? RF_TEXT : RF_UI); continue; }   // settle a fast, black-and-white draw
		if (tidy && t >= worn_at + 1500) { clean_spots(); continue; }
		if (S.sleep_min && t >= last_input + S.sleep_min * 60000LL) { do_sleep("idle"); continue; }
		if (nap_at && t >= nap_at) { nap_at = 0; do_sleep("cover still shut"); continue; }
		if (save_at && t >= save_at) { save_book(); continue; }
		if (t >= tick_at) {
			struct timespec w; clock_gettime(CLOCK_REALTIME, &w);
			tick_at = t + MINI(20000, 60020 - (w.tv_sec % 60 * 1000 + w.tv_nsec / 1000000));   // one of them just after the minute changes
			tick(); continue;
		}
		if (busy && !dirty) busy = idle_step();
	}
	if (exit_code != 88) {
		stat_dwell(); save_book(); settings_save(); hist_save(); bat_note(time(NULL), 0); bat_save();
		bool night = S.night; S.night = 0;
		draw_fill(0, 0, C.w, C.h, 255);
		draw_text(0, C.h / 2, C.w, "Returning to Kobo\xe2\x80\xa6", 48, true, AL_C, 0);
		present(RF_FULL); S.night = night;
	}
	if (guard_on) guard_clear();
#ifdef __SANITIZE_ADDRESS__
	// Leak checks only: MuPDF keeps some pointers unaligned, where the checker does not look, so what an open book holds would be reported as lost.
	if (bk) { book_close(bk); bk = NULL; state_free(&st); }
	fz_empty_store(ctx);
#endif
	return exit_code;
}
