// Desktop stand-in for the device: reads a script of touches, writes screenshots.
//   tap X Y | hold X Y | drag X0 Y0 X1 Y1 | next | back | power | wait MS | shot FILE | gyro N | night? | quit
#include "glide.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint8_t *screen;
static FILE *script;
static Event q[64]; static int qh, qn;
static int64_t stamp; static const char *what = "start"; static char whatbuf[200];
static int64_t pause_until;
extern int64_t sim_skew;

const char *plat_books_root(void) { const char *e = getenv("GLIDE_BOOKS"); return e ? e : "."; }
int plat_fbset(int a, int b) { return 0; }
int plat_ntx(int a, int b) { return 0; }
bool plat_init(void)
{
	const char *s = getenv("GLIDE_SCRIPT");
	script = s ? fopen(s, "r") : stdin;
	screen = malloc(PANEL_W * PANEL_H);
	memset(screen, 255, PANEL_W * PANEL_H);
	stamp = now_ms();
	return script && screen;
}
void plat_exit(void) { }
void plat_update(const uint8_t *px, int x, int y, int w, int h, Refresh mode, bool night)
{
	static const char *nm[] = { "FAST", "UI", "TEXT", "CRISP", "FULL" };
	if (x < 0 || y < 0 || w < 2 || h < 2 || x + w > PANEL_W || y + h > PANEL_H) { fprintf(stderr, "BAD RECT %d %d %d %d\n", x, y, w, h); abort(); }
	for (int r = y; r < y + h; r++) for (int c = x; c < x + w; c++) screen[r * PANEL_W + c] = px[r * PANEL_W + c] ^ (night ? 255 : 0);
	// E-ink needs this long to finish drawing; a new large refresh before that blends the two pictures.
	static const int dur[] = { 260, 450, 450, 450, 600 };
	static int64_t ready;
	if (w * h > PANEL_W * PANEL_H / 3) {
		static int lx, ly, lw, lh;
		if (now_ms() < ready && x < lx + lw && lx < x + w && y < ly + lh && ly < y + h) fprintf(stderr, "OVERLAP %s, %d ms too early\n", nm[mode], (int)(ready - now_ms()));
		lx = x; ly = y; lw = w; lh = h;
		ready = MAXI(ready, now_ms() + dur[mode]);
	}
	if (getenv("GLIDE_TRACE")) fprintf(stderr, "[%5lld ms after '%s'] refresh %s %d,%d %dx%d\n", (long long)(now_ms() - stamp), what, nm[mode], x, y, w, h);
}
static void push(EvType t, int x, int y) { if (qn < LEN(q)) q[qn++] = (Event){ t, x, y }; }
static void shot(const char *name)
{
	fz_pixmap *p = NULL;
	fz_var(p);
	fz_try(ctx) { p = fz_new_pixmap_with_data(ctx, fz_device_gray(ctx), PANEL_W, PANEL_H, NULL, 0, PANEL_W, screen); fz_save_pixmap_as_png(ctx, p, name); }
	fz_always(ctx) fz_drop_pixmap(ctx, p);
	fz_catch(ctx) fz_report_error(ctx);
}
static bool usb;
bool plat_wait(Event *ev, int timeout)
{
	static char held_shot[160];
	char line[200]; int x, y, x1, y1;
	for (;;) {
		if (qh < qn) {
			*ev = q[qh++];
			if (ev->type == EV_NONE) { sim_skew += ev->x; if (timeout >= 0) return false; continue; }
			return true;
		}
		qh = qn = 0;
		if (now_ms() < pause_until && timeout >= 0) { sim_skew += MINI(timeout, pause_until - now_ms()); return false; }   // let idle work and timers run
		if (timeout == 0) return false;
		if (held_shot[0]) { shot(held_shot); held_shot[0] = 0; continue; }
		if (!fgets(line, sizeof line, script)) { ev->type = EV_QUIT; return true; }
		line[strcspn(line, "\n")] = 0;
		snprintf(whatbuf, sizeof whatbuf, "%s", line); what = whatbuf; stamp = now_ms();
		if (sscanf(line, "tap %d %d", &x, &y) == 2) { push(EV_DOWN, x, y); push(EV_UP, x, y); }
		else if (sscanf(line, "hold %d %d", &x, &y) == 2) { push(EV_DOWN, x, y); push(EV_NONE, 900, 0); push(EV_UP, x, y); }
		else if (sscanf(line, "drag %d %d %d %d", &x, &y, &x1, &y1) == 4) { push(EV_DOWN, x, y); for (int i = 1; i <= 8; i++) push(EV_MOVE, x + (x1 - x) * i / 8, y + (y1 - y) * i / 8); push(EV_UP, x1, y1); }
		else if (sscanf(line, "down %d %d", &x, &y) == 2) push(EV_DOWN, x, y);
		else if (sscanf(line, "move %d %d", &x, &y) == 2) push(EV_MOVE, x, y);
		else if (sscanf(line, "up %d %d", &x, &y) == 2) push(EV_UP, x, y);
		else if (!strcmp(line, "repeat")) push(EV_BTN_FWD, 2, 0);
		else if (sscanf(line, "usb %d", &x) == 1) usb = x;
		else if (!strcmp(line, "next")) push(EV_BTN_FWD, 1, 0);
		else if (!strcmp(line, "back")) push(EV_BTN_BACK, 1, 0);
		else if (!strcmp(line, "power")) { push(EV_POWER_DOWN, 0, 0); push(EV_POWER_UP, 0, 0); }
		else if (!strcmp(line, "cover close")) push(EV_COVER_CLOSE, 0, 0);
		else if (!strcmp(line, "cover open")) push(EV_COVER_OPEN, 0, 0);
		else if (sscanf(line, "gyro %d", &x) == 1) push(EV_GYRO, x, 0);
		else if (sscanf(line, "wait %d", &x) == 1) pause_until = now_ms() + x;
		else if (sscanf(line, "shot %159s", held_shot) == 1) { if (timeout > 0 && timeout <= 700) { sim_skew += timeout; return false; } }   // a delayed draw comes first
		else if (!strcmp(line, "quit")) { ev->type = EV_QUIT; return true; }
		else if (line[0] && line[0] != '#') { fprintf(stderr, "bad script line: %s\n", line); exit(9); }
	}
}
bool plat_pending(void) { return qh < qn; }
void plat_light(int b, int w) { if (getenv("GLIDE_TRACE")) fprintf(stderr, "light %d warmth %d\n", b, w); }
bool plat_plugged(void) { return usb; }
int plat_battery(bool *c) { if (c) *c = usb; return 76; }
long plat_clock(void) { return now_ms() / 1000; }
long plat_sleep_begin(void) { return plat_clock(); }
bool plat_suspend_prepare(void) { return true; }
bool plat_suspend(int s) { if (getenv("GLIDE_TRACE")) fprintf(stderr, "suspend (alarm %d)\n", s); return true; }
void plat_screen_on(void) { }
void plat_sleep_end(void) { }
void plat_poweroff(void) { fprintf(stderr, "POWER OFF\n"); }
