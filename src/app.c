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

typedef enum { SC_LIB, SC_READ, SC_MENU, SC_SHEET, SC_LIGHT, SC_TOC, SC_MARKS, SC_KEYS, SC_RESULTS, SC_SETTINGS, SC_INFO, SC_FOOT, SC_TAPS, SC_STATS, SC_READS, SC_BAT, SC_ALL, SC_PICK, SC_NOTE, SC_FONTS } Screen;
static Screen scr = SC_LIB, settings_from, keys_from;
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
	static const int ms[] = { 300, 500, 500, 500, 700 };   // by Refresh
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
static void present(Refresh m)
{
	int64_t early = panel_free - now_ms();   // draw() has already waited; this is for the sleep and exit pictures
	if (early > 0) usleep((useconds_t)MINI(early, 700) * 1000);
	rotate_out();
	if (soft_shown && m != RF_FAST) {   // whatever was drawn fast must now be drawn properly
		for (int y = soft_box[1]; y < soft_box[3]; y++) for (int x = soft_box[0]; x < soft_box[2]; x++) shown[(size_t)y * PANEL_W + x] = ~panel[(size_t)y * PANEL_W + x];
		soft_shown = false;
	}
	if (m == RF_FULL) {
		push_rect(0, 0, PANEL_W, PANEL_H, m);
	} else {
		// Refresh only what changed; separate areas are refreshed separately for menus.
		int y0 = -1, y1 = 0, x0 = PANEL_W, x1 = 0, a, b, gap = m == RF_UI ? 48 : PANEL_H;
		for (int y = 0; y < PANEL_H; y++) {
			if (row_span(y, &a, &b)) {
				if (y0 >= 0 && y - y1 > gap) { push_rect(x0, y0, x1, y1, m); y0 = -1; x0 = PANEL_W; x1 = 0; }
				if (y0 < 0) y0 = y;
				y1 = y + 1; x0 = MINI(x0, a); x1 = MAXI(x1, b);
			}
		}
		if (y0 >= 0) push_rect(x0, y0, x1, y1, m);
	}
	memcpy(shown, panel, PANEL_W * PANEL_H);
	if (m == RF_FULL) turns_since_full = 0;
	soft_at = now_ms();
}

// ---------------------------------------------------------------- touch targets
typedef struct { int x, y, w, h; void (*fn)(int); int arg; bool slider; } Zone;
static Zone zones[160]; static int nz;
static int drag = -1;
static void zone(int x, int y, int w, int h, void (*fn)(int), int arg) { if (nz < LEN(zones)) zones[nz++] = (Zone){ x, y, w, h, fn, arg, false }; }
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
static void icon_btn(Icon ic, int cx, int cy, void (*fn)(int), int arg) { draw_icon(ic, cx, cy, 54, 0); zone(cx - 60, cy - 60, 120, 120, fn, arg); }
static void button(int x, int y, int w, int h, const char *t, bool solid, void (*fn)(int), int arg)
{
	draw_round(x, y, w, h, 20, solid ? 0 : 255, 0);
	draw_text(x + 12, y + h / 2 + 13, w - 24, t, 36, true, AL_C, solid ? 255 : 0);
	zone(x, y - 8, w, h + 16, fn, arg);
}
static void slider(int x, int cy, int w, float f, void (*fn)(int))   // fn receives 0..1000
{
	int k = x + (int)(fz_clamp(f, 0, 1) * w);
	draw_round(x, cy - 5, w, 10, 5, 190, -1);
	draw_round(x, cy - 5, MAXI(10, k - x), 10, 5, 0, -1);
	draw_round(k - 24, cy - 24, 48, 48, 24, 255, 0);
	draw_round(k - 12, cy - 12, 24, 24, 12, 0, -1);
	zone(x - 40, cy - 50, w + 80, 100, fn, 0);
	zones[nz - 1].slider = true;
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
	draw_round(x, y, w, h, 28, 255, 0);
	zone(x, y, w, h, nothing, 0);
	draw_text_wrap(x + 50, y + 90, w - 100, 4, dlg.text, 38, false, AL_L, 0, 54);
	int bw = (w - 130) / 2;
	if (dlg.yes[0]) { button(x + 50, y + h - 130, bw, 90, "Cancel", false, dlg_no, 0); button(x + 80 + bw, y + h - 130, bw, 90, dlg.yes, true, dlg_yes, 0); }
	else button(x + 80 + bw, y + h - 130, bw, 90, "OK", true, dlg_no, 0);
}
static void toast(const char *t)   // shown at once, disappears with the next redraw
{
	int w = text_width(t, 40, true) + 120, x = (C.w - w) / 2, y = C.h / 2 - 65;
	draw_round(x, y, w, 130, 28, 255, 0);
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
static void save_book(void)
{
	if (!bk) return;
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
		cur_lib->progress = CLAMPI((int)(book_progress(bk, cur) * 100 + 0.5f), 0, 100);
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
static void jump(View v, bool remember) { go(v, remember); redraw(RF_CRISP); }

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
static void open_settings(int a) { settings_from = scr; scr = SC_SETTINGS; redraw(RF_UI); }
static void open_sub_settings(int a) { scr = SC_ALL; settings_save(); redraw(RF_UI); }
static void close_settings(int a) { apply_light(); scr = settings_from == SC_LIB ? SC_LIB : SC_READ; settings_save(); redraw(RF_UI); }
static void open_keys(int a) { keys_wish = false; keys_from = scr == SC_LIB ? SC_LIB : SC_MENU; snprintf(keybuf, sizeof keybuf, "%s", keys_from == SC_LIB ? lib_filter : query); scr = SC_KEYS; redraw(RF_UI); }

static void open_bat(int a);
static int list_count, list_per = 1;
static void flip_list(int d)
{
	int pages = MAXI(1, (list_count + list_per - 1) / list_per), p = CLAMPI(list_page + d, 0, pages - 1);
	if (p != list_page) { list_page = p; redraw(RF_TEXT); }
}
static void pager(int y)
{
	int pages = MAXI(1, (list_count + list_per - 1) / list_per);
	char t[40];
	if (list_page >= pages) list_page = pages - 1;
	if (pages < 2) return;
	snprintf(t, sizeof t, "%d / %d", list_page + 1, pages);
	draw_text(0, y + 12, C.w, t, 34, false, AL_C, 0);
	if (list_page > 0) icon_btn(IC_LEFT, C.w / 2 - 170, y, flip_list, -1);
	if (list_page < pages - 1) icon_btn(IC_RIGHT, C.w / 2 + 170, y, flip_list, 1);
}
static void header(const char *t, void (*back)(int))
{
	draw_fill(0, 0, C.w, C.h, 255);
	icon_btn(IC_BACK, 80, 75, back, SC_MENU);
	draw_text(160, 92, C.w - 320, t, 48, true, AL_L, 0);
	draw_fill(0, 146, C.w, 2, 0);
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
static void set_sort(int s) { S.sort = s; sort_lib(); list_page = 0; settings_save(); redraw(RF_TEXT); }
static void clear_filter(int a) { lib_filter[0] = 0; list_page = 0; redraw(RF_TEXT); }
static LibBook *info_book;
static void draw_cover(LibBook *b, int x, int y)
{
	const uint8_t *t = lib_thumb(b);
	if (t) draw_image(t, THUMB_W, THUMB_H, x, y);
	else {
		draw_fill(x, y, THUMB_W, THUMB_H, 238);
		draw_fill(x + 18, y + 40, 40, 5, 0);
		draw_text_wrap(x + 18, y + 90, THUMB_W - 36, 5, b->title, 31, true, AL_L, 0, 40);
		draw_text(x + 18, y + THUMB_H - 28, THUMB_W - 36, b->author, 22, false, AL_L, 60);
	}
	draw_fill(x, y, THUMB_W, 2, 120); draw_fill(x, y + THUMB_H - 2, THUMB_W, 2, 120); draw_fill(x, y, 2, THUMB_H, 120); draw_fill(x + THUMB_W - 2, y, 2, THUMB_H, 120);
}
// Battery: picture and number, right-aligned at x.
enum { BATTERY_W = 150 };
static void draw_battery(int x, int base, int size)
{
	char t[12]; bool chg; int b = plat_battery(&chg), h = size * 20 / 27, w = 2 * h, tw, y = base - h;
	if (b < 0) return;
	snprintf(t, sizeof t, "%d%%", b); tw = text_width(t, size, false);
	draw_text(x - tw - 2, base, tw + 4, t, size, false, AL_L, 70);
	x -= tw + 14 + w;
	draw_fill(x, y, w - 4, h, 70); draw_fill(x + w - 4, y + 6, 4, h - 12, 70);
	draw_fill(x + 2, y + 2, w - 8, h - 4, 255); draw_fill(x + 4, y + 4, (w - 12) * b / 100, h - 8, b <= 15 ? 0 : 70);
	if (chg) { draw_fill(x - 22, y + h / 2 - 1, 14, 3, 0); draw_fill(x - 16, y + h / 2 - 7, 3, 14, 0); }   // a plus sign: charging
}
// the to-read list, a tab of the library
static void todo_open(int i) { LibBook *b = todo_book(i); if (!b) { ask("This book is not on your Kobo yet. When you copy a book with the same title onto it, you can open it here.", NULL, NULL, 0); return; } for (int k = 0; k < nlib; k++) if (lib[k] == b) { open_checked(k); return; } }
static void todo_up2(int i) { todo_up(i); hist_save(); renumbered = true; redraw(RF_UI); }
static void todo_drop(int i) { todo_remove(i); hist_save(); renumbered = true; redraw(RF_UI); }
static void open_wish(int a) { keys_from = SC_LIB; keys_wish = true; keybuf[0] = 0; scr = SC_KEYS; redraw(RF_UI); }
static void draw_todo(int top)
{
	const int rh = 142, bw = 420;
	list_count = ntodo; list_per = MAXI(1, (C.h - top - 210) / rh);
	pager(C.h - 50);
	if (!ntodo) draw_text_wrap(120, C.h / 2 - 60, C.w - 240, 4, "Nothing here yet. Hold a book in the library and choose Add to To read, or add a title you don't have yet.", 40, false, AL_C, 60, 58);
	for (int i = 0; i < list_per && list_page * list_per + i < ntodo; i++) {
		int k = list_page * list_per + i, y = top + i * rh; char t[330]; LibBook *b = todo_book(k);
		snprintf(t, sizeof t, "%d", k + 1); draw_text(52, y + 78, 70, t, 40, true, AL_L, 90);
		draw_text(130, y + 62, C.w - 480, b ? b->title : todo[k].title, 40, true, AL_L, b ? 0 : 60);
		const char *au = b ? b->author : todo[k].author;
		if (b) snprintf(t, sizeof t, "%s%s%s", au, *au && b->progress ? "  \xc2\xb7  " : "", ""); else snprintf(t, sizeof t, "Not on your Kobo yet");
		if (b && b->progress) snprintf(t + strlen(t), sizeof t - strlen(t), "%d%% read", b->progress);
		draw_text(130, y + 110, C.w - 480, t, 30, false, AL_L, 70);
		draw_fill(52, y + rh - 1, C.w - 104, 1, 190);
		zone(0, y, C.w - 330, rh, todo_open, k);
		if (k) icon_btn(IC_UP, C.w - 240, y + rh / 2, todo_up2, k);
		icon_btn(IC_CLOSE, C.w - 100, y + rh / 2, todo_drop, k);
	}
	button((C.w - bw) / 2, C.h - 190, bw, 90, "Add a title", false, open_wish, 0);
}
static void open_stats(int a);
static void open_bat(int a);
static void draw_library(void)
{
	static const char *tab[] = { "Recent", "Title", "Author", "To read" };
	char t[64];
	int m = 52, x = m;
	draw_fill(0, 0, C.w, C.h, 255);
	draw_text(m, 100, 500, "Library", 62, true, AL_L, 0);
	icon_btn(IC_GEAR, C.w - 80, 78, open_settings, 0);
	icon_btn(IC_SUN, C.w - 200, 78, to_screen, SC_LIGHT);
	icon_btn(IC_SEARCH, C.w - 320, 78, open_keys, 0);
	icon_btn(IC_STATS, C.w - 440, 78, open_stats, 0);
	time_t now = time(NULL); struct tm tm; strftime(t, sizeof t, "%H:%M", localtime_r(&now, &tm));
	draw_battery(C.w - 530, 91, 30); zone(C.w - 690, 30, 180, 100, open_bat, 0); draw_text(C.w - 840, 91, 150, t, 30, false, AL_R, 70);
	if (lib_filter[0]) {
		snprintf(t, sizeof t, "\xe2\x80\x9c%.40s\xe2\x80\x9d", lib_filter);
		draw_text(m, 190, C.w - 300, t, 38, true, AL_L, 0);
		icon_btn(IC_CLOSE, C.w - 80, 178, clear_filter, 0);
	} else for (int i = 0; i < 4; i++) {
		int w = text_width(tab[i], 38, true);
		draw_text(x, 190, 0, tab[i], 38, S.sort == i, AL_L, S.sort == i ? 0 : 90);
		if (S.sort == i) draw_fill(x, 207, w, 5, 0);
		zone(x - 25, 130, w + 50, 100, set_sort, i);
		x += w + 64;
	}
	lib_view();
	if (S.sort == 3 && !lib_filter[0]) { draw_todo(250); return; }
	int cols = C.w > C.h ? 5 : 4, top = 250, cell = THUMB_H + 97, rows = MAXI(1, (C.h - top - 70) / cell), gx = (C.w - 2 * m - cols * THUMB_W) / (cols - 1);
	list_count = view_n; list_per = cols * rows;
	pager(C.h - 50);
	if (!view_n) draw_text_wrap(120, C.h / 2 - 60, C.w - 240, 3, lib_filter[0] ? "No book matches this search." : "No books yet. Connect your Kobo to a computer while in Kobo's own software and copy books onto it.", 40, false, AL_C, 60, 58);
	for (int i = 0; i < list_per && list_page * list_per + i < view_n; i++) {
		int ix = view_ix[list_page * list_per + i], cx = m + (i % cols) * (THUMB_W + gx), cy = top + (i / cols) * cell;
		LibBook *b = lib[ix];
		draw_cover(b, cx, cy);
		if (b->progress > 0 && !b->finished) { draw_fill(cx, cy + THUMB_H + 6, THUMB_W, 5, 200); draw_fill(cx, cy + THUMB_H + 6, THUMB_W * b->progress / 100, 5, 0); }
		if (b->finished) { draw_round(cx + THUMB_W - 58, cy + 10, 48, 48, 24, 0, 255); draw_icon(IC_CHECK, cx + THUMB_W - 34, cy + 34, 30, 255); }
		draw_text(cx, cy + THUMB_H + 43, THUMB_W, b->title, 27, true, AL_L, 0);
		draw_text(cx, cy + THUMB_H + 76, THUMB_W, b->author, 25, false, AL_L, 70);
		zone(cx - 12, cy, THUMB_W + 24, cell - 8, open_checked, ix);
	}
}

// hold a book for details
static void info_done(int a) { scr = SC_LIB; lib_save(); redraw(RF_UI); }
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
static void duration(char *t, size_t n, int secs) { if (secs < 6000) snprintf(t, n, "%d min", secs / 60); else if (secs < 360000) snprintf(t, n, "%d h %02d", secs / 3600, secs / 60 % 60); else snprintf(t, n, "%d h", secs / 3600); }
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
static void info_open(int a) { for (int i = 0; i < nlib; i++) if (lib[i] == info_book) { scr = SC_LIB; open_checked(i); return; } }
static void info_delete2(int a)
{
	if (unlink(info_book->path)) ask("The file could not be deleted.", NULL, NULL, 0);
	lib_scan(); sort_lib(); info_book = NULL; cur_lib = NULL; info_done(0);
}
static void info_delete(int a) { char t[300]; snprintf(t, sizeof t, "Delete \xe2\x80\x9c%.120s\xe2\x80\x9d from your Kobo? This can't be undone.", info_book->title); ask(t, "Delete", info_delete2, 0); }
static void draw_info(void)
{
	char t[200];
	header("Book", info_done);
	draw_cover(info_book, 80, 220);
	int x = 80 + THUMB_W + 60, w = C.w - x - 80;
	int n = draw_text_wrap(x, 270, w, 4, info_book->title, 50, true, AL_L, 0, 62);
	draw_text(x, 270 + n * 62 + 6, w, info_book->author, 36, false, AL_L, 60);
	const char *e = strrchr(info_book->path, '.');
	snprintf(t, sizeof t, "%s  \xc2\xb7  %.1f MB  \xc2\xb7  %d%% read", e ? e + 1 : "", info_book->size / 1e6, info_book->progress);
	draw_text(x, 270 + n * 62 + 66, w, t, 32, false, AL_L, 60);
	BookStat *r = read_find(info_book->path);
	if (r) { read_line(r, t, sizeof t); draw_text(80, 638, C.w - 160, t, 32, false, AL_L, 60); }
	int y = 680;
	button(80, y, C.w - 160, 110, "Read", true, info_open, 0);
	button(80, y + 140, C.w - 160, 110, info_book->finished ? "Mark as unread" : "Mark as finished", false, info_finish, 0);
	button(80, y + 280, C.w - 160, 110, "Delete from Kobo", false, info_delete, 0);
	button(80, y + 420, C.w - 160, 110, todo_find(info_book) >= 0 ? "Remove from To read" : "Add to To read", false, info_todo, 0);
}

// ---------------------------------------------------------------- the page
static void minutes(char *t, size_t n, int pages, const char *of)
{
	int min = (int)(pages * st.sec_per_page / 60 + 0.5f);
	if (min < 1) snprintf(t, n, "Under a minute left"); else if (min < 100) snprintf(t, n, "%d min left in %s", min, of); else snprintf(t, n, "%d h left in %s", (min + 30) / 60, of);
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
	case 6: snprintf(t, n, "%d%%", (int)(book_progress(bk, cur) * 100)); break;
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
	uint8_t *px = page_px(cur);
	if (px) memcpy(canvas, px, (size_t)C.w * C.h); else draw_fill(0, 0, C.w, C.h, 255);
	if (bk->reflow && S.footer) draw_footer();
	if (mark_index() >= 0) draw_icon(IC_MARKED, C.w - 70, 34, 72, 0);
}

static const char *where(View v, char *t, size_t n)
{
	int i = book_index(bk, v), tot = book_total(bk);
	if (tot > 0) snprintf(t, n, "Page %d of %d", i + 1, tot);
	else snprintf(t, n, "%d%%", (int)(book_progress(bk, v) * 100));
	return t;
}
// While the slider is dragged the page it points to is shown small.  It is drawn once the finger rests, since drawing can take a moment.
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
	int n = C.h > C.w ? 2 : 3, w = C.w / n, h = C.h / n, x = (C.w - w) / 2, y = 150 + MAXI(8, (C.h - 420 - 150 - h) / 2); char t[80];
	draw_round(x - 14, y - 14, w + 28, h + 28, 18, 255, 0);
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
static void clear_query(int a) { query[0] = 0; page_gen++; scr = SC_READ; redraw(RF_TEXT); }

static void draw_menu(void)
{
	static const struct { Icon ic; const char *t; } bt[] = { { IC_LIST, "Contents" }, { IC_TEXT, "Text" }, { IC_SUN, "Light" }, { IC_GEAR, "Settings" } };
	char t[80];
	draw_page();
	zone(0, 0, C.w, C.h, back_to_page, 0);
	draw_fill(0, 0, C.w, 150, 255); draw_fill(0, 148, C.w, 2, 0); zone(0, 0, C.w, 150, nothing, 0);
	icon_btn(IC_BACK, 80, 75, close_book, 0);
	draw_text(160, 89, C.w - 480, cur_lib ? cur_lib->title : "", 40, true, AL_L, 0);
	icon_btn(mark_index() >= 0 ? IC_MARKED : IC_MARK, C.w - 80, 75, toggle_mark, 0);
	icon_btn(IC_SEARCH, C.w - 200, 75, open_keys, 0);
	int extra = nhist || query[0] ? 110 : 0, h = 420 + extra, y = C.h - h;
	draw_fill(0, y, C.w, h, 255); draw_fill(0, y, C.w, 2, 0); zone(0, y, C.w, h, nothing, 0);
	if (extra) {   // above the rest, so that the icons never move
		int x = 60, n = !!nhist + !!query[0], w = (C.w - 120 - 30 * (n - 1)) / n;
		if (nhist) { char s[100]; snprintf(s, sizeof s, "Return to %s", where(hist[nhist - 1], t, sizeof t)); button(x, y + 30, w, 84, s, false, go_back, 0); x += w + 30; }
		if (query[0]) button(x, y + 30, w, 84, "Clear search marks", false, clear_query, 0);
	}
	y += extra;
	View v = scrub >= 0 ? scrub_v : cur;
	if (scrub >= 0) draw_peek();
	const char *sec = scrub >= 0 ? NULL : book_section(bk, v);
	draw_text(60, y + 62, C.w - 460, sec ? sec : cur_lib ? cur_lib->title : "", 34, true, AL_L, 0);
	draw_text(C.w - 380, y + 62, 320, where(v, t, sizeof t), 34, false, AL_R, 0);
	icon_btn(IC_LEFT, 70, y + 140, chapter_step, -1); icon_btn(IC_RIGHT, C.w - 70, y + 140, chapter_step, 1);
	slider(170, y + 140, C.w - 340, scrub >= 0 ? scrub : book_progress(bk, cur), do_scrub);
	int bw = C.w / 4, by = y + 225;
	void (*fn[4])(int) = { open_list, to_screen, to_screen, open_settings }; int arg[4] = { SC_TOC, SC_SHEET, SC_LIGHT, 0 };
	for (int i = 0; i < 4; i++) {
		draw_icon(bt[i].ic, i * bw + bw / 2, by + 45, 64, 0);
		draw_text(i * bw, by + 130, bw, i == 1 && !bk->reflow ? "Page" : bt[i].t, 32, false, AL_C, 0);
		zone(i * bw, by - 20, bw, 190, fn[i], arg[i]);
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
	draw_fill(0, y, C.w, h, 255); draw_fill(0, y, C.w, 4, 0);
	if (note_w == C.w) draw_image(note_px, note_w, note_h, 0, y + 34);
	button(60, C.h - 124, bw, 90, note_more ? "Read on there" : "Go to the note", false, note_go, 0);
	button(90 + bw, C.h - 124, bw, 90, "Close", false, back_to_page, 0);
}

// ---------------------------------------------------------------- settings rows
typedef enum { E_NONE, E_LAYOUT, E_PAGE, E_LIGHT, E_ROT, E_OWN } Effect;
typedef struct { const char *label; int *v; int step, lo, hi; const char *const *names; const int *vals; int n; Effect fx; const char *unit; Screen open; Icon ic; const char *title; } Row;
static const char *const n_onoff[] = { "Off", "On" };
static const char *const n_align[] = { "Book", "Justified", "Left" };
static const char *const n_para[] = { "Book", "Indented", "Spaced" };
static const char *const n_weight[] = { "Light", "Normal", "Medium", "Heavy", "Bold" };
static const char *const n_fit[] = { "Page", "Width", "150%", "200%", "300%" };
static const char *const n_dir[] = { "Left to right", "Right to left" };
static const char *const n_refresh[] = { "Fast", "Balanced", "Crisp" };
static const char *const n_every[] = { "Never", "Every 5 pages", "Every 10 pages", "Every 20 pages", "Every 50 pages", "Every page" };
static const int v_every[] = { 0, 5, 10, 20, 50, 1 };
static const char *const n_foot[] = { "Nothing", "Page number", "Pages left in chapter", "Time left in chapter", "Pages left in book", "Time left in book", "Percent read", "Chapter name", "Book title", "Clock", "Battery", "Clock and battery" };
static const int v_foot[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
static const char *const n_rot[] = { "Portrait", "Landscape", "Portrait, flipped", "Landscape, flipped", "Auto, portrait only", "Auto, all directions" };
static const char *const n_tap[] = { "Next page", "Previous page", "Menu", "Light", "Contents", "Bookmark", "Nothing" };
static const char *const n_btn[] = { "Normal", "Swapped" };
static const char *const n_sleep[] = { "Never", "2 minutes", "5 minutes", "10 minutes", "20 minutes", "60 minutes" };
static const int v_sleep[] = { 0, 2, 5, 10, 20, 60 };
static const char *const n_screen[] = { "Dashboard", "Cover" };
static const char *const n_off[] = { "Never", "12 hours", "1 day", "2 days", "7 days" };
static const int v_off[] = { 0, 12, 24, 48, 168 };
static int font_ix;
static const char *const n_own[] = { "All books", "This book" };
#define SEG(list) .names = list, .n = LEN(list)
static const Row r_text[] = {
	{ "These settings for", &own_ix, SEG(n_own), .fx = E_OWN },
	{ "Font", &font_ix, .fx = E_LAYOUT },
	{ "Size", &S.font_size, 5, 60, 320, .fx = E_LAYOUT, .unit = "d" },
	{ "Weight", &S.weight, 1, 0, 4, SEG(n_weight), .fx = E_PAGE, .unit = "s" },
	{ "Line spacing", &S.line_height, 5, 100, 220, .fx = E_LAYOUT, .unit = "c" },
	{ "Side margins", &S.margin, 1, 0, 16, .fx = E_LAYOUT, .unit = "mm" },
	{ "Top and bottom", &S.margin_v, 1, 0, 16, .fx = E_LAYOUT, .unit = "mm" },
	{ "Alignment", &S.align, SEG(n_align), .fx = E_LAYOUT },
	{ "Paragraphs", &S.para_gap, SEG(n_para), .fx = E_LAYOUT },
	{ "Hyphenation", &S.hyphens, SEG(n_onoff), .fx = E_LAYOUT },
	{ "Book's own styles", &S.book_css, SEG(n_onoff), .fx = E_LAYOUT },
};
static const Row r_fixed[] = {
	{ "These settings for", &own_ix, SEG(n_own), .fx = E_OWN },
	{ "Zoom", &S.fit, SEG(n_fit), .fx = E_PAGE },
	{ "Trim margins", &S.crop, SEG(n_onoff), .fx = E_PAGE },
	{ "Weight", &S.weight, 1, 0, 4, SEG(n_weight), .fx = E_PAGE, .unit = "s" },
	{ "Direction", &S.rtl, SEG(n_dir), .fx = E_PAGE },
	{ "Rotation", &S.rotation, 1, 0, 5, SEG(n_rot), .fx = E_ROT, .unit = "s" },
};
static const char *const n_open[] = { "Book", "Sleep screen" };
static const char *const n_auto[] = { "Off", "Warmth", "Both" };
static const char *const n_bed[] = { "20:00", "21:00", "22:00", "23:00", "00:00", "01:00", "02:00" };
static const int v_bed[] = { 20, 21, 22, 23, 24, 25, 26 };
static const Row r_night[] = { { "Auto light", &S.auto_light, SEG(n_auto), .fx = E_LIGHT }, { "Bedtime", &S.bedtime, 1, SEG(n_bed), .vals = v_bed, .fx = E_LIGHT }, { "Light", &S.light_on, SEG(n_onoff), .fx = E_LIGHT }, { "Night mode", &S.night, SEG(n_onoff), .fx = E_NONE } };
static const Row *act_rows; static int act_n;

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
	if (r->v == &S.night) m = RF_FULL;
	if (bk && (look_own || r->fx == E_OWN)) save_at = now_ms() + 3000;
	redraw(m);
}
static void row_seg(int a) { const Row *r = &act_rows[a >> 8]; if (*r->v == (a & 255)) return; *r->v = a & 255; changed(r); }
// The list of fonts, each shown with words from the page being read, in the size in use.
static int fonts_per(void) { return MAXI(1, (C.h - 165 - 90) / 230); }
static void open_fonts(int a)
{
	int i;
	for (i = fonts_count() - 1; i >= 0 && strcmp(fonts_name(i), S.font); i--);
	list_page = (i + 1) / fonts_per(); scr = SC_FONTS; redraw(RF_UI);
}
static void fonts_back(int a) { scr = SC_SHEET; redraw(RF_TEXT); }
static void pick_font(int k)
{
	scr = SC_SHEET; redraw(RF_TEXT);
	if (!strcmp(S.font, fonts_name(k - 1))) return;
	snprintf(S.font, sizeof S.font, "%s", fonts_name(k - 1));   // 0 is the book's own font, which has no name
	changed(&(Row){ .v = &font_ix, .fx = E_LAYOUT });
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
		draw_text(60, y + 56, C.w - 240, k ? fonts_name(k - 1) : "Book's own", 46, true, AL_L, 0);
		if (k) draw_text_wrap(60, y + 118, C.w - 120, 2, say, size, false, AL_L, 50, 62);
		else draw_text_wrap(60, y + 118, C.w - 120, 2, "The font chosen by the publisher, if the book has one.", 36, false, AL_L, 50, 62);
		draw_with(NULL); fz_drop_font(ctx, f);
		if (on) draw_icon(IC_CHECK, C.w - 90, y + 44, 54, 0);
		draw_fill(60, y + rh - 1, C.w - 120, 1, 190);
		zone(0, y, C.w, rh, pick_font, k);
	}
}
static void open_sub(int s) { scr = s; redraw(RF_UI); }
static void row_step(int a)
{
	const Row *r = &act_rows[a >> 1];
	int d = a & 1 ? 1 : -1, old = *r->v;
	if (r->v == &font_ix) {
		int n = fonts_count(), i;   // -1 is the book's own font
		for (i = n - 1; i >= 0 && strcmp(fonts_name(i), S.font); i--);
		i += d; if (i < -1) i = n - 1; if (i >= n) i = -1;
		snprintf(S.font, sizeof S.font, "%s", i < 0 ? "" : fonts_name(i));
		changed(r); return;
	}
	if (r->vals) {
		int i; for (i = 0; i < r->n - 1 && r->vals[i] != *r->v; i++);
		*r->v = r->vals[(i + d + r->n) % r->n];
	} else if (r->v == &S.rotation) *r->v = (*r->v + d + 6) % 6;
	else *r->v = CLAMPI(*r->v + d * r->step, r->lo, r->hi);
	if (*r->v != old) changed(r);
}
static int draw_rows(const Row *rows, int n, int y, int rh)
{
	act_rows = rows; act_n = n;
	int m = 60, right = C.w - m, ctl = MINI(680, C.w - 2 * m - 360), x = right - ctl;
	for (int i = 0; i < n; i++, y += rh) {
		const Row *r = &rows[i];
		char t[80] = "";
		int cy = y + rh / 2;
		draw_text(m, cy + 13, x - m - 20, r->label, 36, false, AL_L, 0);
		if (i) draw_fill(m, y, C.w - 2 * m, 1, 190);
		if (r->open) { draw_text(x, cy + 13, ctl - 70, "Customise", 36, false, AL_R, 0); draw_icon(IC_RIGHT, right - 24, cy, 42, 0); zone(0, y, C.w, rh, open_sub, r->open); continue; }
		if (r->names && !r->unit && !r->vals) {   // segmented choice
			int w = ctl / r->n;
			draw_round(x, cy - 37, w * r->n, 74, 18, 255, 0);
			for (int k = 0; k < r->n; k++) {
				bool on = *r->v == k;
				if (on) draw_round(x + k * w, cy - 37, w, 74, 18, 0, -1);
				draw_text(x + k * w + 6, cy + 11, w - 12, r->names[k], 31, on, AL_C, on ? 255 : 0);
				zone(x + k * w, y, w, rh, row_seg, i << 8 | k);
			}
			continue;
		}
		if (r->v == &font_ix) snprintf(t, sizeof t, "%s", S.font[0] ? S.font : "Book's own");
		else if (r->vals) { for (int k = 0; k < r->n; k++) if (r->vals[k] == *r->v) snprintf(t, sizeof t, "%s", r->names[k]); }
		else if (!strcmp(r->unit, "s")) snprintf(t, sizeof t, "%s", r->names[*r->v]);
		else if (!strcmp(r->unit, "d")) snprintf(t, sizeof t, "%.1f", *r->v / 10.f);
		else if (!strcmp(r->unit, "c")) snprintf(t, sizeof t, "%.2f", *r->v / 100.f);
		else snprintf(t, sizeof t, "%d mm", *r->v);
		bool cyc = r->vals || r->v == &font_ix || r->v == &S.rotation;
		draw_round(x, cy - 37, 110, 74, 18, 255, 0); draw_icon(cyc ? IC_LEFT : IC_MINUS, x + 55, cy, 42, 0);
		draw_round(right - 110, cy - 37, 110, 74, 18, 255, 0); draw_icon(cyc ? IC_RIGHT : IC_PLUS, right - 55, cy, 42, 0);
		if (r->v == &font_ix) { draw_round(x + 122, cy - 37, ctl - 244, 74, 18, 255, 0); zone(x + 130, y, ctl - 260, rh, open_fonts, 0); }
		draw_text(x + 130, cy + 13, ctl - 260, t, 36, true, AL_C, 0);
		zone(x - 20, y, 150, rh, row_step, i << 1); zone(right - 130, y, 150, rh, row_step, i << 1 | 1);
	}
	return y;
}
static void sheet_close(int a) { settings_save(); apply_light(); if (bk) back_to_page(0); else to_screen(SC_LIB); }
static int sheet(int h)
{
	int y = C.h - h;
	zone(0, 0, C.w, C.h, sheet_close, 0);
	draw_fill(0, y, C.w, h, 255); draw_fill(0, y, C.w, 3, 0); zone(0, y, C.w, h, nothing, 0);
	return y;
}
static void draw_text_sheet(void)
{
	const Row *r = bk->reflow ? r_text : r_fixed; int n = bk->reflow ? LEN(r_text) : LEN(r_fixed), rh = C.h > C.w ? 96 : 92;
	draw_page();
	draw_rows(r, n, sheet(n * rh + 40) + 20, rh);
}
static void set_bright(int k) { S.brightness = CLAMPI(k / 10, 1, 100); S.light_on = 1; plat_light(S.brightness, S.warmth); redraw(RF_UI); }   // the chosen value is shown as is; automatic light takes over again when the sheet closes
static void set_warm(int k) { S.warmth = CLAMPI((k + 50) / 100, 0, 10); plat_light(S.light_on ? S.brightness : 0, S.warmth); redraw(RF_UI); }
static void draw_light_sheet(void)
{
	char t[16];
	if (bk) draw_page(); else { draw_library(); nz = 0; }
	int y = sheet(730), x = 330, w = C.w - x - 190;
	draw_text(60, y + 93, 260, "Brightness", 36, false, AL_L, 0);
	slider(x, y + 80, w, S.brightness / 100.f, set_bright);
	snprintf(t, sizeof t, "%d%%", S.brightness); draw_text(C.w - 160, y + 93, 100, t, 36, true, AL_R, 0);
	draw_text(60, y + 213, 260, S.auto_light ? "Night warmth" : "Warmth", 36, false, AL_L, 0);
	slider(x, y + 200, w, S.warmth / 10.f, set_warm);
	snprintf(t, sizeof t, "%d", S.warmth); draw_text(C.w - 160, y + 213, 100, t, 36, true, AL_R, 0);
	draw_rows(r_night, LEN(r_night), y + 270, 110);
}

static void do_sleep(const char *why);
static void sleep_now(int a) { do_sleep("menu"); }
static void leave2(int a) { running = false; exit_code = 0; }
static void leave(int a) { ask("Leave Glide and return to Kobo's own software?", "Leave", leave2, 0); }
static void off2(int a);
static void power_off(int a) { ask("Turn your Kobo off?", "Turn off", off2, 0); }
static const Row r_foot[] = {
	{ "Footer", &S.footer, SEG(n_onoff), .fx = E_LAYOUT },
	{ "Left", &S.foot[0], 1, SEG(n_foot), .vals = v_foot }, { "Middle", &S.foot[1], 1, SEG(n_foot), .vals = v_foot }, { "Right", &S.foot[2], 1, SEG(n_foot), .vals = v_foot },
};
static void draw_foot_screen(void)
{
	header("Page footer", open_sub_settings);
	int y = draw_rows(r_foot, LEN(r_foot), 165, 112);
	draw_text_wrap(60, y + 80, C.w - 120, 3, bk && bk->reflow && S.footer ? "Your footer is shown below." : "PDF and comic pages use the whole screen and have no footer.", 32, false, AL_L, 70, 46);
	if (bk && bk->reflow && S.footer) draw_footer();
}
// Tap areas: three rows of three.  The top edge and a swipe up always open the menu, so nobody can lock themselves out.
static const int tap_sets[3][9] = { { 1, 0, 0, 1, 2, 0, 1, 0, 0 }, { 0, 0, 0, 0, 2, 0, 0, 0, 0 }, { 0, 0, 1, 0, 2, 1, 0, 0, 1 } };
static void tap_set(int i) { memcpy(S.tap, tap_sets[i], sizeof S.tap); redraw(RF_UI); }
static void tap_cycle(int i) { S.tap[i] = (S.tap[i] + 1) % LEN(n_tap); redraw(RF_UI); }
static void draw_taps(void)
{
	static const char *const nm[] = { "Standard", "One hand", "Mirrored" };
	header("Tap areas", open_sub_settings);
	int w = (C.w - 180) / 3, gy = 440, gh = C.h - gy - 60;
	for (int i = 0; i < 3; i++) button(60 + i * (w + 30), 190, w, 90, nm[i], !memcmp(S.tap, tap_sets[i], sizeof S.tap), tap_set, i);
	draw_text_wrap(60, 345, C.w - 120, 2, "Tap an area to change what it does on a page. The top edge always opens the menu.", 32, false, AL_L, 60, 44);
	int gw = C.w - 120;
	for (int i = 0; i < 9; i++) {
		static const float ry[] = { 0, 0.25f, 0.75f, 1 };
		int x0 = 60 + gw * (i % 3) / 3, x1 = 60 + gw * (i % 3 + 1) / 3, y0 = gy + gh * ry[i / 3], y1 = gy + gh * ry[i / 3 + 1];
		draw_fill(x0, y0, x1 - x0, y1 - y0, 0); draw_fill(x0 + 2, y0 + 2, x1 - x0 - 4, y1 - y0 - 4, S.tap[i] == 2 ? 225 : 255);
		draw_text(x0 + 10, (y0 + y1) / 2 + 12, x1 - x0 - 20, n_tap[S.tap[i]], 34, true, AL_C, 0);
		zone(x0, y0, x1 - x0, y1 - y0, tap_cycle, i);
	}
}
// The settings page: what is used most, as tiles.  Everything else is one tap further, under All settings.
enum { EDGE = 77 };   // outlines
static const Row r_tile[] = {
	{ "Night mode", &S.night, SEG(n_onoff), .ic = IC_MOON }, { "Auto light", &S.auto_light, SEG(n_auto), .fx = E_LIGHT, .ic = IC_CLOCK }, { "Rotation", &S.rotation, SEG(n_rot), .fx = E_ROT, .ic = IC_TURN },
	{ "Page turns", &S.refresh, SEG(n_refresh), .ic = IC_ZAP }, { "Page footer", &S.footer, SEG(n_onoff), .fx = E_LAYOUT, .ic = IC_FOOT }, { "Page buttons", &S.swap_buttons, SEG(n_btn), .ic = IC_BTN },
	{ "Sleep with cover", &S.sleep_cover, SEG(n_onoff), .ic = IC_COVER }, { "Cover opens to", &S.cover_open, SEG(n_open), .ic = IC_DASH }, { "Sleep after", &S.sleep_min, SEG(n_sleep), .vals = v_sleep, .ic = IC_CLOCK },
};
static const Row r_all[] = {
	{ "Page turns", &S.refresh, SEG(n_refresh), .ic = IC_ZAP, .title = "Reading" }, { "Full refresh", &S.full_every, SEG(n_every), .vals = v_every, .ic = IC_PAGE }, { "Refresh at new chapter", &S.full_chapter, SEG(n_onoff), .ic = IC_LIST },
	{ "Page footer", .open = SC_FOOT, .ic = IC_FOOT }, { "Rotation", &S.rotation, SEG(n_rot), .fx = E_ROT, .ic = IC_TURN },
	{ "Tap areas", .open = SC_TAPS, .ic = IC_GRID, .title = "Controls" }, { "Page buttons", &S.swap_buttons, SEG(n_btn), .ic = IC_BTN },
	{ "Sleep after", &S.sleep_min, SEG(n_sleep), .vals = v_sleep, .ic = IC_CLOCK, .title = "Sleep and battery" }, { "Power off after", &S.poweroff_h, SEG(n_off), .vals = v_off, .ic = IC_POWER },
	{ "Sleep with cover", &S.sleep_cover, SEG(n_onoff), .ic = IC_COVER }, { "Opening the cover shows", &S.cover_open, SEG(n_open), .ic = IC_DASH }, { "Sleep screen", &S.sleep_screen, SEG(n_screen), .ic = IC_MOON }, { "Battery", .open = SC_BAT, .ic = IC_BAT },
};
static const Row *pick_row; static Screen pick_from;
static int row_at(const Row *r) { for (int i = 0; i < r->n; i++) if ((r->vals ? r->vals[i] : i) == *r->v) return i; return 0; }
static void row_use(const Row *r, int i) { int v = r->vals ? r->vals[i] : i; if (v != *r->v) { *r->v = v; changed(r); } }
static void row_tap(const Row *r)   // up to three choices: the next one.  More: a list to pick from
{
	if (r->open == SC_BAT) { open_bat(0); return; }
	if (r->open) { open_sub(r->open); return; }
	if (r->n <= 3) { row_use(r, (row_at(r) + 1) % r->n); return; }
	pick_row = r; pick_from = scr; scr = SC_PICK; redraw(RF_UI);
}
static void tile_tap(int i) { row_tap(&r_tile[i]); }
static void all_tap(int i) { row_tap(&r_all[i]); }
static void pick_back(int a) { scr = pick_from; redraw(RF_UI); }
static void pick_use(int i) { scr = pick_from; redraw(RF_UI); row_use(pick_row, i); }
static void draw_pick(void)
{
	int rh = MINI(116, (C.h - 200) / pick_row->n), at = row_at(pick_row);
	header(pick_row->label, pick_back);
	for (int i = 0; i < pick_row->n; i++) {
		int y = 165 + i * rh;
		draw_text(70, y + rh / 2 + 13, C.w - 240, pick_row->names[i], 38, i == at, AL_L, 0);
		if (i == at) draw_icon(IC_CHECK, C.w - 90, y + rh / 2, 54, 0);
		draw_fill(60, y + rh - 1, C.w - 120, 1, 190);
		zone(0, y, C.w, rh, pick_use, i);
	}
}
static void toggle(int x, int y, bool on)   // 92 x 52
{
	draw_round(x, y, 92, 52, 26, on ? 0 : 255, 0);
	draw_round(x + (on ? 50 : 10), y + 10, 32, 32, 16, on ? 255 : 0, -1);
}
static void light_bar(int x, int y, int w, int h, Icon ic, const char *name, float f, const char *val, void (*fn)(int))
{
	const int r = 34; int k = x + CLAMPI((int)(f * w), 0, w);
	if (k > x) {
		draw_round(x, y, w, h, r, 204, -1);
		if (k < x + w - r) { k = MAXI(k, x + r); draw_round(k, y, x + w - k, h, r, 255, -1); draw_fill(k, y, r, h, 255); }
		int end = x + 112 + text_width(name, 38, true);
		if (k < x + w - 3 && (k > end + 12 || k < x + 24)) draw_fill(k - 1, y, 3, h, EDGE);   // not through the name
	}
	draw_round(x, y, w, h, r, -1, EDGE);
	draw_icon(ic, x + 62, y + h / 2, 54, 0);
	draw_text(x + 112, y + h / 2 + 14, w - 280, name, 38, true, AL_L, 0);
	draw_text(x + w - 180, y + h / 2 + 14, 144, val, 38, true, AL_R, 0);
	zone(x - 40, y, w + 80, h, fn, 0); zones[nz - 1].slider = true;
}
static void big_button(int x, int y, int w, int h, Icon ic, const char *t, bool solid, void (*fn)(int), int arg)
{
	int tw = text_width(t, 34, true), x0 = x + (w - tw - 64) / 2, g = solid ? 255 : 0;
	draw_round(x, y, w, h, 34, solid ? 0 : 255, solid ? 0 : EDGE);
	draw_icon(ic, x0 + 23, y + h / 2, 46, g); draw_text(x0 + 64, y + h / 2 + 12, 0, t, 34, true, AL_L, g);
	zone(x, y, w, h, fn, arg);
}
static void draw_settings(void)
{
	char t[24]; time_t now = time(NULL); struct tm tm;
	bool wide = C.w > C.h; const int m = 56, gap = 24, W = C.w - 2 * m, tw = (W - 2 * gap) / 3, th = wide ? 210 : 246, bh = wide ? 110 : 128;
	header("Settings", close_settings);
	strftime(t, sizeof t, "%H:%M", localtime_r(&now, &tm));
	draw_battery(C.w - m, 88, 30); draw_text(C.w - m - 310, 88, 150, t, 30, false, AL_R, 70);
	int y = 172, bw = wide ? (W - gap) / 2 : W;
	if (S.light_on) snprintf(t, sizeof t, "%d%%", S.brightness); else snprintf(t, sizeof t, "Off");
	light_bar(m, y, bw, bh, IC_SUN, "Brightness", S.light_on ? S.brightness / 100.f : 0, t, set_bright);
	if (!wide) y += bh + gap;
	snprintf(t, sizeof t, "%d", S.warmth); light_bar(wide ? m + bw + gap : m, y, bw, bh, IC_DROP, S.auto_light ? "Night warmth" : "Warmth", S.warmth / 10.f, t, set_warm);
	y += bh + gap;
	for (int i = 0; i < LEN(r_tile); i++) {
		const Row *r = &r_tile[i]; int x = m + i % 3 * (tw + gap), ty = y + i / 3 * (th + gap);
		draw_round(x, ty, tw, th, 38, 255, EDGE);
		draw_icon(r->ic, x + 60, ty + 60, 60, 0);
		if (r->names == n_onoff || r->names == n_auto) toggle(x + tw - 118, ty + 32, *r->v != 0);
		draw_text(x + 30, ty + th - 74, tw - 50, r->label, 34, true, AL_L, 0);
		draw_text(x + 30, ty + th - 30, tw - 50, r->names[row_at(r)], 30, false, AL_L, 70);
		zone(x, ty, tw, th, tile_tap, i);
	}
	y += 3 * (th + gap);
	int n = wide ? 4 : 3, aw = (W - (n - 1) * gap) / n, ax = m;
	if (wide) { big_button(m, y, aw, 112, IC_GEAR, "All settings", false, open_sub, SC_ALL); ax += aw + gap; }
	else {
		draw_round(m, y, W, 112, 34, 255, EDGE); draw_icon(IC_GEAR, m + 62, y + 56, 54, 0); draw_text(m + 112, y + 70, W - 220, "All settings", 38, true, AL_L, 0); draw_icon(IC_RIGHT, m + W - 50, y + 56, 42, 0);
		zone(m, y, W, 112, open_sub, SC_ALL); y += 112 + gap;
	}
	big_button(ax, y, aw, 112, IC_MOON, "Sleep", false, sleep_now, 0);
	big_button(ax + aw + gap, y, aw, 112, IC_POWER, "Power off", false, power_off, 0);
	big_button(ax + 2 * (aw + gap), y, aw, 112, IC_EXIT, "Exit to Kobo", true, leave, 0);
}
static void all_back(int a) { scr = SC_SETTINGS; settings_save(); redraw(RF_UI); }
static void draw_all(void)
{
	bool wide = C.w > C.h; const int m = 56, w = wide ? (C.w - 2 * m - 40) / 2 : C.w - 2 * m, rh = wide ? 110 : 95;
	int x = m, y = 150; char t[24];
	header("All settings", all_back);
	for (int i = 0; i < LEN(r_all); i++, y += rh) {
		const Row *r = &r_all[i];
		if (r->title) {   // a new group
			int k = i + 1;
			while (k < LEN(r_all) && !r_all[k].title) k++;
			if (wide && i && r->v == &S.sleep_min) { x += w + 40; y = 150; }
			draw_text(x + 8, y + 52, w, r->title, 32, true, AL_L, 50); y += 70;
			draw_round(x, y, w, (k - i) * rh, 30, 255, EDGE);
		} else draw_fill(x + 24, y, w - 48, 1, 190);
		const char *v = r->open == SC_BAT ? t : r->open ? "Customise" : r->names[row_at(r)]; bool sw = !r->open && r->names == n_onoff; int cy = y + rh / 2, lw = text_width(r->label, 35, true);
		if (r->open == SC_BAT) { int p = plat_battery(NULL); if (p >= 0) snprintf(t, sizeof t, "%d%%", p); else t[0] = 0; }
		draw_icon(r->ic, x + 54, cy, 48, 0); draw_text(x + 100, cy + 12, w - 200, r->label, 35, true, AL_L, 0);
		if (sw) toggle(x + w - 122, cy - 26, *r->v != 0);
		else { draw_text(x + 120 + lw, cy + 12, w - 120 - lw - 74, v, 33, false, AL_R, 70); draw_icon(IC_RIGHT, x + w - 42, cy, 38, 0); }
		zone(x, y, w, rh, all_tap, i);
	}
}

// ---------------------------------------------------------------- contents, bookmarks, search
static void pick_toc(int i) { View v = book_toc_view(bk, &bk->toc[i]); scr = SC_READ; jump(v, true); }
static void pick_mark(int i) { View v = book_find_mark(bk, &st.marks[i]); scr = SC_READ; jump(v, true); }
static void drop_mark(int i) { renumbered = true; memmove(&st.marks[i], &st.marks[i + 1], (st.nmarks - i - 1) * sizeof(Mark)); st.nmarks--; save_at = now_ms() + 3000; redraw(RF_UI); }
static void list_tabs(int on)
{
	static const char *t[] = { "Contents", "Bookmarks" };
	draw_fill(0, 0, C.w, C.h, 255);
	icon_btn(IC_BACK, 80, 75, to_screen, SC_MENU);
	for (int i = 0, x = 170; i < 2; i++) {
		int w = text_width(t[i], 44, true);
		draw_text(x, 90, 0, t[i], 44, i == on, AL_L, i == on ? 0 : 90);
		if (i == on) draw_fill(x, 140, w, 8, 0);
		zone(x - 20, 10, w + 40, 130, open_list, i ? SC_MARKS : SC_TOC);
		x += w + 70;
	}
	draw_fill(0, 146, C.w, 2, 0);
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
		int ind = 60 + MINI(t->level, 5) * 45;
		if (t->loc.chapter >= 0 && t->loc.page >= 0 && counted) snprintf(pn, sizeof pn, "%d", book_index(bk, (View){ t->loc.chapter, t->loc.page, 0 }) + 1);
		if (k == here) draw_fill(0, y + 8, 12, rh - 16, 0);
		draw_text(ind, y + 66, C.w - ind - 200, t->title, 36, k == here, AL_L, 0);
		draw_text(C.w - 180, y + 66, 120, pn, 32, false, AL_R, 70);
		draw_fill(60, y + rh - 1, C.w - 120, 1, 190);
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
		draw_text(60, y + 62, C.w - 260, m->text[0] ? m->text : "Picture", 36, false, AL_L, 0);
		draw_text(60, y + 112, C.w - 260, where(v, t, sizeof t), 30, false, AL_L, 70);
		draw_fill(60, y + rh - 1, C.w - 120, 1, 190);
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
		draw_text(60, y + 62, C.w - 120, hits[k].text, 36, false, AL_L, 0);
		draw_text(60, y + 112, C.w - 120, where(hits[k].v, p, sizeof p), 30, false, AL_L, 70);
		draw_fill(60, y + rh - 1, C.w - 120, 1, 190);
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
			renumbered = true; list_page = MAXI(0, ntodo - 1) / MAXI(1, list_per); scr = SC_LIB; redraw(RF_UI); return;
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
	header(keys_wish ? "Add a title" : keys_from == SC_LIB ? "Search library" : "Search in book", keys_back);
	int kw = MINI(118, (C.w - 40) / 10), kh = 124, x0 = (C.w - 10 * kw) / 2, y = C.h - 5 * kh - 40;
	draw_round(60, 210, C.w - 120, 110, 20, 255, 0);
	int w = draw_text(90, 281, C.w - 200, keybuf, 46, false, AL_L, 0);
	draw_fill(94 + w, 236, 4, 58, 0);
	for (int r = 0; r < 4; r++) for (int i = 0; rows[r][i]; i++) {
		char t[2] = { rows[r][i], 0 };
		draw_round(x0 + i * kw + 5, y + r * kh + 6, kw - 10, kh - 12, 16, 255, 120);
		draw_text(x0 + i * kw, y + r * kh + kh / 2 + 15, kw, t, 44, false, AL_C, 0);
		zone(x0 + i * kw, y + r * kh, kw, kh, key, t[0]);
	}
	y += 4 * kh;
	draw_round(x0 + 5, y + 6, 3 * kw - 10, kh - 12, 16, 255, 120); draw_text(x0, y + kh / 2 + 13, 3 * kw, "Delete", 36, false, AL_C, 0); zone(x0, y, 3 * kw, kh, key, '\b');
	draw_round(x0 + 3 * kw + 5, y + 6, 4 * kw - 10, kh - 12, 16, 255, 120); draw_text(x0 + 3 * kw, y + kh / 2 + 13, 4 * kw, "Space", 36, false, AL_C, 0); zone(x0 + 3 * kw, y, 4 * kw, kh, key, ' ');
	draw_round(x0 + 7 * kw + 5, y + 6, 3 * kw - 10, kh - 12, 16, 0, -1); draw_text(x0 + 7 * kw, y + kh / 2 + 13, 3 * kw, keys_wish ? "Add" : "Search", 36, true, AL_C, 255); zone(x0 + 7 * kw, y, 3 * kw, kh, key, '\n');
}

// ---------------------------------------------------------------- reading stats
static int stat_year, stat_month;   // shown
static void open_stats(int a) { int d; day_split(day_of(time(NULL)), &stat_year, &stat_month, &d); scr = SC_STATS; redraw(RF_TEXT); }
static void back_to_stats(int a) { scr = SC_STATS; redraw(RF_TEXT); }
static void open_reads(int a) { reads_sort(); list_page = 0; scr = SC_READS; redraw(RF_TEXT); }
static void stats_back(int a) { scr = SC_LIB; list_page = 0; settings_save(); redraw(RF_TEXT); }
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
static void goal_step(int dir)
{
	static const int v[] = { 0, 5, 10, 12, 15, 20, 25, 30, 40, 50, 75, 100 };
	int i = 0;
	while (i < LEN(v) - 1 && v[i] < S.goal) i++;
	S.goal = v[CLAMPI(i + dir, 0, LEN(v) - 1)]; redraw(RF_UI);
}
static void draw_stats(void)
{
	static const char *mon[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
	char t[80]; int ty, tm, td, today = day_of(time(NULL)); day_split(today, &ty, &tm, &td);
	Year yr = hist_year(stat_year);
	bool wide = C.w > C.h; const int m = 60, lw = wide ? C.w / 2 - m - 40 : C.w - 2 * m;   // in landscape the calendar goes to the right
	header("Reading", stats_back);
	button(C.w - m - 260, 28, 260, 90, "Books", false, open_reads, 0);
	button(C.w - m - 540, 28, 260, 90, "Battery", false, open_bat, 0);
	int y = 225;
	snprintf(t, sizeof t, "%d", stat_year); draw_text(m, y + 18, lw, t, 54, true, AL_C, 0);
	if (stat_year > hist_first_year()) icon_btn(IC_LEFT, m + lw / 2 - 150, y, stats_year, -1);
	if (stat_year < ty) icon_btn(IC_RIGHT, m + lw / 2 + 150, y, stats_year, 1);
	int cw = (lw - 40) / 3; y += 60;
	for (int i = 0; i < 3; i++) {
		int x = m + i * (cw + 20); const char *what;
		if (i == 0) { if (S.goal) snprintf(t, sizeof t, "%d of %d", yr.books, S.goal); else snprintf(t, sizeof t, "%d", yr.books); what = yr.books == 1 && !S.goal ? "book finished" : "books finished"; }
		else if (i == 1) { duration(t, sizeof t, yr.secs); what = "reading"; }
		else { snprintf(t, sizeof t, "%d", yr.pages); what = yr.pages == 1 ? "page" : "pages"; }
		draw_round(x, y, cw, 170, 26, 255, 0);
		draw_text(x + 8, y + 88, cw - 16, t, wide ? 44 : 56, true, AL_C, 0); draw_text(x + 8, y + 138, cw - 16, what, 30, false, AL_C, 70);
	}
	y += 235;
	draw_text(m, y + 13, lw - 480, "Yearly goal", 36, false, AL_L, 0);
	int gx = m + lw - 460;
	if (S.goal) snprintf(t, sizeof t, "%d books", S.goal); else snprintf(t, sizeof t, "None");
	icon_btn(IC_LEFT, gx + 40, y, goal_step, -1); draw_text(gx + 100, y + 13, 260, t, 36, true, AL_C, 0); icon_btn(IC_RIGHT, gx + 420, y, goal_step, 1);
	y += 95;
	int ch = wide ? C.h - y - 190 : 190, top = 0;
	draw_text(m, y, lw, "Hours by month", 32, true, AL_L, 0); y += 50;
	for (int i = 0; i < 12; i++) top = MAXI(top, yr.month[i]);
	for (int i = 0; i < 12; i++) {
		int bw = lw / 12, x = m + i * bw, h = top ? (int)((int64_t)yr.month[i] * ch / top) : 0; char l[2] = { mon[i][0], 0 };
		if (yr.month[i]) {
			h = MAXI(h, 4); draw_fill(x + bw / 6, y + 20 + ch - h, bw * 2 / 3, h, stat_year == ty && i == tm ? 0 : 110);
			if (yr.month[i] >= 35640) snprintf(t, sizeof t, "%d", (yr.month[i] + 1800) / 3600); else snprintf(t, sizeof t, "%.1f", yr.month[i] / 3600.f);
			draw_text(x, y + 10 + ch - h, bw, t, 26, false, AL_C, 60);
		}
		draw_text(x, y + 58 + ch, bw, l, 28, i == stat_month, AL_C, i == stat_month ? 0 : 80);
	}
	draw_fill(m, y + 20 + ch, lw, 2, 0);
	// calendar
	int x = m, w = lw;
	if (wide) { x = C.w / 2 + 40; y = 225; } else y += ch + 130;
	snprintf(t, sizeof t, "%s %d", mon[stat_month], stat_year); draw_text(x, y + 14, w, t, 38, true, AL_C, 0);
	int k = stat_year * 12 + stat_month;
	if (k > hist_first_year() * 12) icon_btn(IC_LEFT, x + 50, y, stats_month, -1);
	if (k < ty * 12 + tm) icon_btn(IC_RIGHT, x + w - 50, y, stats_month, 1);
	int first = day_make(stat_year, stat_month, 1), next = stat_month == 11 ? day_make(stat_year + 1, 0, 1) : day_make(stat_year, stat_month + 1, 1), lead = (first + 3) % 7, cx = w / 7;   // day 0 was a Thursday; weeks start on Monday
	y += 75;
	int cy = MINI(wide ? 130 : 92, (C.h - 95 - y - 20) / 6);
	for (int i = 0; i < 7; i++) { char l[2] = { "MTWTFSS"[i], 0 }; draw_text(x + i * cx, y, cx, l, 26, false, AL_C, 90); }
	y += 18;
	for (int d = first; d < next; d++) {
		int p = lead + d - first, px = x + p % 7 * cx, py = y + p / 7 * cy; DayStat *q = day_find(d); int min = q ? (q->secs + 30) / 60 : 0;
		bool on = q && (q->secs || q->pages); int g = !on ? 255 : min < 15 ? 205 : min < 45 ? 120 : 0;
		if (on || d == today) draw_round(px + 5, py + 4, cx - 10, cy - 8, 14, g, d == today ? 0 : -1);
		snprintf(t, sizeof t, "%d", d - first + 1); draw_text(px, py + cy / 2 + 11, cx, t, 30, d == today, AL_C, g <= 120 ? 255 : d > today ? 170 : 0);
	}
	int run = today <= S.day + 1 ? S.streak : 0, best = hist_longest();
	snprintf(t, sizeof t, "%d day%s in a row  \xc2\xb7  longest %d", run, run == 1 ? "" : "s", best);
	draw_text(x, C.h - 40, w, t, 32, false, AL_C, 60);
}
static void draw_reads(void)
{
	const int rh = 150; char t[200];
	header("Books read", back_to_stats);
	list_count = nreads; list_per = MAXI(1, (C.h - 170 - 100) / rh);
	pager(C.h - 50);
	if (!nreads) draw_text_wrap(120, C.h / 2 - 40, C.w - 240, 3, "Nothing yet. Books appear here once you have read a few pages.", 40, false, AL_C, 60, 58);
	for (int i = 0; i < list_per && list_page * list_per + i < nreads; i++) {
		const BookStat *r = &reads[list_page * list_per + i]; int y = 165 + i * rh, done = 0;
		for (int k = 0; k < nfins; k++) done |= fins[k].id == r->id;
		if (done) draw_icon(IC_CHECK, C.w - 90, y + 50, 48, 0);
		int w = draw_text(60, y + 62, C.w - 220, r->title ? r->title : "", 40, true, AL_L, 0);
		if (r->author && r->author[0] && w < C.w - 420) draw_text(60 + w + 24, y + 62, C.w - 220 - w - 24, r->author, 30, false, AL_L, 80);
		read_line(r, t, sizeof t); draw_text(60, y + 112, C.w - 220, t, 30, false, AL_L, 70);
		draw_fill(60, y + rh - 1, C.w - 120, 1, 190);
	}
}

// ---------------------------------------------------------------- battery
static Screen bat_from; static int bat_span = 7;   // days shown
static void open_bat(int a) { bat_from = scr; scr = SC_BAT; redraw(RF_TEXT); }
static void bat_back(int a) { scr = bat_from; redraw(RF_TEXT); }
static void bat_days(int n) { bat_span = n; redraw(RF_UI); }
static void bat_fact(int *y, const char *name, const char *value)
{
	draw_text(60, *y, C.w - 520, name, 36, false, AL_L, 0); draw_text(C.w - 560, *y, 500, value, 36, true, AL_R, 0);
	draw_fill(60, *y + 28, C.w - 120, 1, 190); *y += 82;
}
static void draw_bat(void)
{
	static const int span[] = { 1, 7, 30 }; static const char *name[] = { "1 day", "7 days", "30 days" };
	char t[120]; bool chg = false; const long now = (long)time(NULL), from = now - bat_span * 86400L; int p = plat_battery(&chg);
	header("Battery", bat_back);
	if (p >= 0) snprintf(t, sizeof t, "%d%%%s", p, chg ? ", charging" : ""); else snprintf(t, sizeof t, "Level unknown");
	draw_text(60, 250, 500, t, 62, true, AL_L, 0);
	for (int i = 0; i < 3; i++) button(C.w - 60 - (3 - i) * 210, 190, 200, 84, name[i], bat_span == span[i], bat_days, span[i]);
	const int x0 = 130, w = C.w - 60 - x0, y0 = 330, h = MINI(620, C.h - y0 - 590);
	for (int i = 0; i <= 4; i++) {
		int y = y0 + h * i / 4; draw_fill(x0, y, w, 1, i == 4 ? 0 : 190);
		snprintf(t, sizeof t, "%d", 100 - 25 * i); draw_text(50, y + 9, 66, t, 26, false, AL_R, 80);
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
			if (b->how != 'x') draw_fill(x, y, 1, y0 + h - y, 225);
			draw_fill(x, top - 3, 1, bot - top + 6, b->how == 'x' ? 170 : 0);
			last = y;
		}
		if (b->how != 'x') draw_fill(xa, y0 + h + 12, MAXI(1, xb - xa), 22, b->how == 'r' ? 0 : b->how == 'c' ? 120 : 205);
	}
	for (int i = 0; i <= (bat_span == 1 ? 24 : bat_span); i++) {   // day or hour marks
		struct tm tm; time_t u = now; localtime_r(&u, &tm); char l[24];
		tm.tm_min = tm.tm_sec = 0; tm.tm_isdst = -1;
		if (bat_span == 1) { tm.tm_hour -= i; u = mktime(&tm); if (tm.tm_hour % 6) continue; } else { tm.tm_hour = 0; tm.tm_mday -= i; u = mktime(&tm); if (bat_span == 30 && i % 7) continue; }
		if ((long)u < from) continue;
		strftime(l, sizeof l, bat_span == 1 ? "%H:%M" : bat_span == 7 ? "%a" : "%d %b", &tm);
		int x = x0 + (int)(((long)u - from) * w / (now - from)); draw_fill(x, y0 + h + 36, 2, 12, 0); draw_text(MINI(x - 60, C.w - 130), y0 + h + 78, 120, l, 26, false, AL_C, 80);
	}
	int y = y0 + h + 132, x = x0;
	static const char *key[] = { "In use", "Asleep", "Charging" }; static const int kg[] = { 0, 205, 120 };
	for (int i = 0; i < 3; i++) { draw_fill(x, y - 20, 34, 22, kg[i]); draw_text(x + 48, y, 0, key[i], 28, false, AL_L, 60); x += 48 + text_width(key[i], 28, false) + 50; }
	y += 88;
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
	draw_fill(ox - 2, oy - 2, dw + 4, dh + 4, 90);
	for (int j = 0; j < dh; j++) for (int i = 0; i < dw; i++) {
		int a = x0 + (int)(i * k), b = MINI(x1 + 1, MAXI(a + 1, x0 + (int)((i + 1) * k))), c = y0 + (int)(j * k), d = MINI(y1 + 1, MAXI(c + 1, y0 + (int)((j + 1) * k))), sum = 0, n = 0;
		for (int v = c; v < d; v++) for (int u = a; u < b; u++) { sum += px[(size_t)v * PANEL_W + u]; n++; }
		canvas[(size_t)(oy + j) * C.w + ox + i] = (uint8_t)(n ? sum / n : 255);
	}
	return true;
}
static void dashboard(const uint8_t *px, time_t now, time_t since)
{
	const int m = 90, in = C.w - 2 * m;
	struct tm tm; char t[220], u[80];
	localtime_r(&now, &tm);
	strftime(t, sizeof t, "%A", &tm); draw_text(m - 4, 210, 800, t, 120, true, AL_L, 0);
	strftime(u, sizeof u, "%B %Y", &tm); snprintf(t, sizeof t, "%d %s", tm.tm_mday, u); draw_text(m, 300, 800, t, 56, false, AL_L, 60);
	draw_battery(C.w - m, 196, 46);
	LibBook *b = cur_lib;
	if (!b) for (int i = 0; i < nlib; i++) if (lib[i]->last_read > 0 && (!b || lib[i]->last_read > b->last_read)) b = lib[i];
	int y = 390;
	if (b) {
		int x = m + 440, w = C.w - m - 50 - x;
		draw_round(m, y, in, 610, 30, 255, 0);
		if (!px || !small_cover(px, m + 50, y + 65, 340, 480)) draw_cover(b, m + 50 + (340 - THUMB_W) / 2, y + 65 + (480 - THUMB_H) / 2);
		int n = draw_text_wrap(x, y + 125, w, 3, b->title, 58, true, AL_L, 0, 68);
		draw_text(x, y + 125 + n * 68 - 8, w, b->author, 36, false, AL_L, 60);
		float f = bk ? book_progress(bk, cur) : b->progress / 100.f;
		if (bk) {
			foot_text(7, t, sizeof t); draw_text(x, y + 400, w, t, 34, false, AL_L, 0);
			foot_text(2, t, sizeof t); draw_text(x, y + 450, w, t, 34, false, AL_L, 60);
			foot_text(5, t, sizeof t); draw_text(x + 130, y + 552, w - 130, t, 34, false, AL_R, 60);
		}
		draw_round(x, y + 486, w, 14, 7, 205, -1);
		if (f > 0) draw_round(x, y + 486, MAXI(14, (int)(w * fz_clamp(f, 0, 1))), 14, 7, 0, -1);
		snprintf(t, sizeof t, "%d%%", (int)(f * 100)); draw_text(x, y + 552, 130, t, 38, true, AL_L, 0);
		y += 660;
	}
	int d = day_of(now), cw = (in - 60) / 3, secs = d == S.day ? S.day_secs : 0, days = d <= S.day + 1 ? S.streak : 0;
	for (int i = 0; i < 3; i++) {
		int x = m + i * (cw + 30);
		const char *what = "read today";
		if (i == 0) { if (secs < 6000) snprintf(t, sizeof t, "%d min", secs / 60); else snprintf(t, sizeof t, "%d h %02d", secs / 3600, secs / 60 % 60); }
		else if (i == 1 && S.goal) { int yy, mm, dd; day_split(d, &yy, &mm, &dd); snprintf(t, sizeof t, "%d of %d", hist_year(yy).books, S.goal); what = "books this year"; }
		else if (i == 1) { int p = d == S.day ? S.day_pages : 0; snprintf(t, sizeof t, "%d", p); what = p == 1 ? "page today" : "pages today"; }
		else { snprintf(t, sizeof t, "%d day%s", days, days == 1 ? "" : "s"); what = "in a row"; }
		draw_round(x, y, cw, 210, 30, 255, 0);
		draw_text(x + 10, y + 102, cw - 20, t, 62, true, AL_C, 0);
		draw_text(x + 10, y + 162, cw - 20, what, 32, false, AL_C, 70);
	}
	LibBook *nx = NULL;
	for (int i = 0; i < ntodo && !nx; i++) { LibBook *q = todo_book(i); if (q && q != b) nx = q; }
	if (nx) { draw_text(m, y + 300, in, "Next to read", 30, false, AL_L, 80); draw_text(m, y + 350, in, nx->title, 40, true, AL_L, 0); }
	strftime(t, sizeof t, day_of(since) == d ? "Asleep since %H:%M" : "Asleep since %A %H:%M", localtime_r(&since, &tm));
	draw_text(0, C.h - 120, C.w, t, 34, false, AL_C, 80);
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
		draw_round((C.w - w) / 2, C.h - 120, w, 76, 38, 255, 0);
		draw_text(0, C.h - 71, C.w, line, 32, true, AL_C, 0);
	}
	bool night = S.night; S.night = 0;
	present(RF_FULL);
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
	bat_note(time(NULL), 's');   // the clock has just been put right
	logmsg("awake after %ld min, battery %d%%, suspended %d times, refused %d", slept / 60, plat_battery(NULL), naps, refused);
	apply_light();
	drop_gesture();
	last_input = page_since = now_ms();
	nap_at = cover_shut && S.sleep_cover ? last_input + 30000 : 0;
	redraw(RF_FULL);
}

// ---------------------------------------------------------------- drawing and idle work
static void draw(void)
{
	Refresh m = want_mode;
	dirty = false; want_mode = RF_FAST; nz = 0;
	switch (scr) {
	case SC_LIB: draw_library(); break;
	case SC_READ: draw_page(); break;
	case SC_MENU: draw_menu(); break;
	case SC_SHEET: draw_text_sheet(); break;
	case SC_LIGHT: draw_light_sheet(); break;
	case SC_TOC: draw_toc(); break;
	case SC_MARKS: draw_marks(); break;
	case SC_KEYS: draw_keys(); break;
	case SC_RESULTS: draw_results(); break;
	case SC_SETTINGS: draw_settings(); break;
	case SC_INFO: draw_info(); break;
	case SC_FOOT: draw_foot_screen(); break;
	case SC_TAPS: draw_taps(); break;
	case SC_STATS: draw_stats(); break;
	case SC_READS: draw_reads(); break;
	case SC_BAT: draw_bat(); break;
	case SC_ALL: draw_all(); break;
	case SC_PICK: draw_pick(); break;
	case SC_NOTE: draw_note(); break;
	case SC_FONTS: draw_fonts(); break;
	}
	if (dlg.on) draw_dialog();
	drawn_min = time(NULL) / 60;
	renumbered = false; drawn_scr = scr; drawn_dlg = dlg.on; drawn_rot = rot;
	present(m);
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
	if (scr == SC_READ || scr == SC_MENU || scr == SC_SHEET || (scr == SC_LIGHT && bk)) turn(dir);
	else if (scr == SC_NOTE) back_to_page(0);
	else if (scr == SC_LIB || scr == SC_TOC || scr == SC_MARKS || scr == SC_RESULTS || scr == SC_READS || scr == SC_FONTS) flip_list(dir);
	else if (scr == SC_STATS) stats_month(dir);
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
	case 3: to_screen(SC_LIGHT); break;
	case 4: open_list(SC_TOC); break;
	case 5: toggle_mark(0); break;
	}
}
// The touch areas belong to the screen last drawn.  While a new one is waiting for the panel they must not be used: what they refer to may be gone.
static bool zones_stale(void) { return dirty && (scr != drawn_scr || dlg.on != drawn_dlg || rot != drawn_rot || renumbered); }
static void slide(int x) { Zone z = zones[drag]; int k = (int)(1000.f * (x - z.x - 40) / MAXI(1, z.w - 80)); z.fn(CLAMPI(k, 0, 1000)); }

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
		if (drag >= 0) { slide(x); slid = now_ms(); }
		return;
	}
	if (!down) return;
	if (drag >= 0 && zones_stale()) { drag = -1; scrub = -1; down = false; return; }   // the slider has gone
	lx = x; ly = y;
	if (e->type == EV_MOVE) {
		if (drag >= 0) { if (now_ms() - slid > 130) { slide(x); slid = now_ms(); } return; }
		if (scr == SC_READ && !dlg.on && dx < C.w / 9 && (edge || (abs(y - dy) > 60 && abs(x - dx) < 60))) {   // slide along the left edge: brightness, no redraw needed
			edge = true;
			int b = CLAMPI(bright0 + (dy - y) * 130 / C.h, 0, 100);
			S.light_on = b > 0; if (b) S.brightness = b;
			apply_light();
		}
		return;
	}
	down = false;
	if (drag >= 0) { int d = drag; slide(x); drag = -1; if (zones[d].fn == do_scrub) do_scrub((int)(scrub * 1000)); return; }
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
	if (scr != SC_LIB || dlg.on) return;
	int z = zone_at(dx, dy);
	if (z >= 0 && zones[z].fn == open_checked) { info_book = lib[zones[z].arg]; scr = SC_INFO; redraw(RF_UI); }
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
	if (scr == SC_LIB || scr == SC_SETTINGS) return true;
	if (scr != SC_READ || !bk->reflow || !S.footer) return false;
	for (int i = 0; i < 3; i++) if (S.foot[i] == 9 || S.foot[i] == 11) return true;
	return false;
}
static void tick(void)   // every 20 seconds while awake
{
	bat_tick();
	if (time(NULL) / 60 != drawn_min && clock_shown() && !dlg.on && !down && !dirty && !soft_shown) redraw(RF_TEXT);   // refreshes only the digits that changed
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
